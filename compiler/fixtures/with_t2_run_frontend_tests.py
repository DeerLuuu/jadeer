#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""with / t2 frontend self-check (standard library only).

Runs the self-hosted compiler frontend (Parser/AST/dump/view/Sema/HIR/lowering/link)
against the t2 fixtures and (optionally) all `with` probes at the FRONTEND level:

  * fixtures: every compiler/fixtures/with_t2_*_pos.jde and the with_t2_*_project_pos
    projects must pass --sema (diagnostics 0); every with_t2_neg_*.jde must be
    rejected by parse or Sema.  --hir on a positive fixture additionally checks the
    HIR/lowering/link path produces a With node with `kind="with"` locals.
  * probes (--probes): all cases of docs/probes/with/cases.json except native=info:
      - oracle-accepted cases: --sema must accept (diagnostics 0);
      - oracle-rejected cases (L1/L2/L3): the frontend must reject;
      - L1 probes: native phase=sema diagnostics (filtered to the 3 new protocol
        codes) must equal the oracle stderr semantic diagnostics in order
        (code/message/startLine/startColumn/endLine/endColumn);
      - L2 probes: at least one native diagnostic code is one of the oracle's
        primary semantic codes;
      - reject_ok (D-01/D-02): rejected at the frontend.
    Runtime semantics of the positive probes are NOT tested here (that is t3's
    emitter + t4's compare_native run).

Two drivers are supported:

  --via oracle (default when --stage1 is not given): executes `compiler/src`
      directly with the Rust oracle (`jadeer run compiler/src -- <args>`), i.e.
      the modified frontend source itself.  Fast and needs no candidate build.
  --vm <jadeer-vm.exe> --stage1 <candidate.jbc>: executes the single-stage
      candidate built from the previous seed (see with_t2_README.md).

Usage (from the repository root; PowerShell):
    python compiler\\fixtures\\with_t2_run_frontend_tests.py --via oracle
    python compiler\\fixtures\\with_t2_run_frontend_tests.py --via oracle --probes
    python compiler\\fixtures\\with_t2_run_frontend_tests.py --vm <jadeer-vm.exe> --stage1 <candidate.jbc> --probes
"""
import argparse
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
DEFAULT_VM = os.path.join(ROOT, "runtime-native", "out", "build", "x64-Debug", "jadeer-vm.exe")
DEFAULT_ORACLE = os.path.join(ROOT, "runtime", "target", "release", "jadeer.exe")
COMPILER_SRC = os.path.join(ROOT, "compiler", "src")
CASES = os.path.join(ROOT, "docs", "probes", "with", "cases.json")
SEM_RE = re.compile(r"^(.*?):(\d+):(\d+): semantic\[([A-Za-z0-9_]+)\]: (.*)$")
SEMA_LINE_RE = re.compile(r"SEMA ERROR: ([A-Za-z0-9_()]+)")
NEW_CODES = ("InvalidContextManager", "InvalidEnterHook", "InvalidExitHook")


def norm(t):
    return t.replace("\r\n", "\n").replace("\r", "\n")


def parse_oracle_semantic(stderr):
    """[(code, message, startLine, startColumn, endLine, endColumn)] in stderr order."""
    lines = norm(stderr).split("\n")
    out = []
    for i, line in enumerate(lines):
        m = SEM_RE.match(line)
        if not m:
            continue
        ln, col, code, msg = int(m.group(2)), int(m.group(3)), m.group(4), m.group(5)
        end_col = None
        if i + 2 < len(lines):
            caret = lines[i + 2].rstrip()
            n = 0
            while n < len(caret) and caret[-1 - n] == "^":
                n += 1
            if n:
                end_col = col + n
        out.append({"code": code, "message": msg, "startLine": ln, "startColumn": col,
                    "endLine": ln, "endColumn": end_col})
    return out


class Runner:
    def __init__(self, prefix, cwd=None):
        self.prefix = prefix
        self.cwd = cwd

    def run(self, args, timeout=600):
        p = subprocess.run(self.prefix + args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           cwd=self.cwd, timeout=timeout)
        return (p.returncode, p.stdout.decode("utf-8", "replace"),
                p.stderr.decode("utf-8", "replace"))

    def sema(self, entry, root):
        args = [entry] + (["--sema-root", root] if root else []) + ["--sema"]
        rc, out, err = self.run(args)
        text = out + "\n" + err
        if rc != 0 or "runtime error" in text or "runtime[" in text or "uncaught" in text:
            return None, "driver failure rc=%s: %s" % (rc, text[-400:])
        if "PARSE ERROR:" in text or "LEX ERROR:" in text or "skipped due to lex/parse" in text:
            return False, "syntax reject"
        m = re.search(r"SEMA: diagnostics (\d+)", text)
        if not m:
            return None, "no SEMA diagnostics line: " + text[-300:]
        n = int(m.group(1))
        if n == 0:
            return True, "diagnostics 0"
        codes = SEMA_LINE_RE.findall(text)
        return False, "sema reject: " + ",".join(codes[:8])

    def structured(self, entry, root, tag):
        wd = tempfile.mkdtemp(prefix="with_t2_diag_")
        jbc = os.path.join(wd, "out.jbc")
        dj = os.path.join(wd, "diag.json")
        try:
            args = [entry] + (["--sema-root", root] if root else []) + \
                   ["--emit-jbc", jbc, "--diagnostics-json", dj]
            rc, out, err = self.run(args)
            doc = None
            if os.path.exists(dj):
                doc = json.load(io.open(dj, encoding="utf-8"))
            return rc, out + "\n" + err, doc, os.path.exists(jbc)
        finally:
            shutil.rmtree(wd, ignore_errors=True)


def materialise(case, wd):
    if "files" in case:
        for rel, text in case["files"].items():
            p = os.path.join(wd, *rel.split("/"))
            os.makedirs(os.path.dirname(p), exist_ok=True)
            io.open(p, "w", encoding="utf-8", newline="\n").write(text)
        return os.path.join(wd, "main.jde"), wd
    p = os.path.join(wd, "main.jde")
    io.open(p, "w", encoding="utf-8", newline="\n").write(case["source"])
    return p, ""


def fixture_entries():
    pos = sorted(n for n in os.listdir(HERE) if n.startswith("with_t2_") and n.endswith("_pos.jde"))
    neg = sorted(n for n in os.listdir(HERE) if n.startswith("with_t2_neg_") and n.endswith(".jde"))
    projs = sorted(n for n in os.listdir(HERE)
                   if n.startswith("with_t2_") and n.endswith("_pos") and os.path.isdir(os.path.join(HERE, n)))
    negprojs = sorted(n for n in os.listdir(HERE)
                      if n.startswith("with_t2_neg_") and os.path.isdir(os.path.join(HERE, n)))
    return pos, neg, projs, negprojs


def check_fixtures(runner, max_show, check_hir):
    pos, neg, projs, negprojs = fixture_entries()
    fails = []
    passed = 0
    for name in pos:
        ok, why = runner.sema(os.path.join(HERE, name), "")
        if ok:
            passed += 1
        else:
            fails.append((name, why))
    for proj in projs:
        d = os.path.join(HERE, proj)
        ok, why = runner.sema(os.path.join(d, "main.jde"), d)
        if ok:
            passed += 1
        else:
            fails.append((proj, why))
    for name in neg:
        ok, why = runner.sema(os.path.join(HERE, name), "")
        if ok is True:
            fails.append((name, "negative fixture was accepted by the frontend"))
        elif ok is None:
            fails.append((name, why))
        else:
            passed += 1
    for proj in negprojs:
        d = os.path.join(HERE, proj)
        ok, why = runner.sema(os.path.join(d, "main.jde"), d)
        if ok is True:
            fails.append((proj, "negative project fixture was accepted by the frontend"))
        elif ok is None:
            fails.append((proj, why))
        else:
            passed += 1
    print("fixtures: %d passed, %d failed (positive=%d, negative=%d)" % (
        passed, len(fails), len(pos) + len(projs), len(neg) + len(negprojs)))
    for name, why in fails[:max_show]:
        print("  FAIL", name, ":", why[:600])
    if check_hir:
        # HIR path smoke: the first positive fixture must dump a With node and a
        # `kind="with"` local through --hir (lowering only; emitter is t3's).
        if pos:
            rc, out, err = runner.run([os.path.join(HERE, pos[0]), "--hir"])
            text = out + "\n" + err
            have_with = "With(entries=" in text
            have_kind = 'kind="with"' in text
            print("hir smoke (%s): With=%s kind_with=%s" % (pos[0], have_with, have_kind))
            if rc != 0 or not have_with or not have_kind:
                fails.append((pos[0], "HIR dump lacks With node / kind=with local"))
    return fails


def check_probes(runner, max_show, ids=None, groups=None):
    cases = json.load(io.open(CASES, encoding="utf-8"))["cases"]
    if ids:
        cases = [c for c in cases if any(n == c["id"] or n in c["id"] for n in ids)]
    if groups:
        cases = [c for c in cases if c.get("group") in set(groups)]
    fails = []
    passed = 0
    l1_checked = 0
    for case in cases:
        cls = case.get("native", "with")
        if cls == "info":
            continue
        wd = tempfile.mkdtemp(prefix="with_t2_probe_")
        reasons = []
        try:
            entry, root = materialise(case, wd)
            ok, why = runner.sema(entry, root)
            if ok is None:
                reasons.append(why)
            elif cls == "reject_ok":
                if ok is True:
                    reasons.append("reject_ok case was accepted by the frontend")
            elif case.get("level") in ("L1", "L2", "L3"):
                if ok is True:
                    reasons.append("expected frontend rejection but --sema accepted")
                if case.get("level") == "L1":
                    rc, text, doc, wrote = runner.structured(entry, root, case["id"])
                    if doc is None:
                        reasons.append("no diagnostics JSON (rc=%s): %s" % (rc, text[-200:]))
                    else:
                        want = parse_oracle_semantic(case["expect"]["stderr"])
                        want_codes = set(w["code"] for w in want)
                        got = []
                        for d in doc.get("diagnostics", []):
                            if d.get("phase") != "sema" or d.get("code") not in want_codes:
                                continue
                            sp = d.get("span") or {}
                            got.append({"code": d.get("code"), "message": d.get("message"),
                                        "startLine": sp.get("startLine"), "startColumn": sp.get("startColumn"),
                                        "endLine": sp.get("endLine"), "endColumn": sp.get("endColumn")})
                        l1_checked += 1
                        if got != want:
                            reasons.append("L1 mismatch oracle=%r native=%r" % (want, got))
                    if wrote:
                        reasons.append("L1 rejection wrote a .jbc")
                elif case.get("level") == "L2":
                    want_codes = set(w["code"] for w in parse_oracle_semantic(case["expect"]["stderr"]))
                    diag_codes = set()
                    if why and why.startswith("sema reject: "):
                        diag_codes = set(why[len("sema reject: "):].split(",") if why[len("sema reject: "):] else [])
                    if want_codes and not (want_codes & diag_codes):
                        reasons.append("L2 codes: want any of %r got %r" % (sorted(want_codes), sorted(diag_codes)))
            else:
                # oracle accepted case (mode run): frontend must accept
                if ok is False:
                    reasons.append("oracle-accepted case rejected at frontend: " + why)
            if reasons:
                fails.append((case["id"], "; ".join(reasons)))
            else:
                passed += 1
        finally:
            shutil.rmtree(wd, ignore_errors=True)
    print("probes (frontend only, with + reject_ok): %d passed, %d failed; L1 compared=%d" % (
        passed, len(fails), l1_checked))
    for cid, why in fails[:max_show]:
        print("  FAIL", cid, ":", why[:1200])
    return fails


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--via", choices=["oracle", "vm"], default=None)
    ap.add_argument("--vm", default=os.environ.get("WITH_T2_VM") or DEFAULT_VM)
    ap.add_argument("--stage1", default=os.environ.get("WITH_T2_STAGE1") or "")
    ap.add_argument("--oracle", default=os.environ.get("WITH_T2_ORACLE") or DEFAULT_ORACLE)
    ap.add_argument("--probes", action="store_true", help="also replay all 224 with probes at the frontend level")
    ap.add_argument("--fixtures-only", action="store_true")
    ap.add_argument("--id", action="append", default=[], help="only probe ids containing this text (repeatable)")
    ap.add_argument("--group", action="append", default=[], help="only probe groups (repeatable)")
    ap.add_argument("--hir", action="store_true", help="also smoke-test the --hir dump of the first positive fixture")
    ap.add_argument("--max-show", type=int, default=15)
    args = ap.parse_args()
    via = args.via
    if via is None:
        via = "vm" if args.stage1 else "oracle"
    if via == "vm":
        if not os.path.isfile(args.vm):
            print("jadeer-vm not found:", args.vm)
            return 2
        if not args.stage1 or not os.path.isfile(args.stage1):
            print("candidate stage1 not found:", args.stage1)
            print("build it first: see with_t2_README.md (single-stage candidate into %TEMP%).")
            return 2
        runner = Runner([os.path.abspath(args.vm), os.path.abspath(args.stage1), "--"])
    else:
        if not os.path.isfile(args.oracle):
            print("oracle not found:", args.oracle)
            return 2
        runner = Runner([os.path.abspath(args.oracle), "run", COMPILER_SRC, "--"], cwd=ROOT)
    fails = check_fixtures(runner, args.max_show, args.hir)
    if args.probes and not args.fixtures_only:
        fails += check_probes(runner, args.max_show, args.id, args.group)
    print("RESULT:", "PASS" if not fails else "FAIL")
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
