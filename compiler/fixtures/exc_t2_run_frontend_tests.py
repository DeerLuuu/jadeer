#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Exceptions v1 / t2 frontend self-check (standard library only).

Runs the self-hosted compiler candidate (a stage1 .jbc produced from compiler/src
by the previous stage1 seed) through jadeer-vm:

  * fixtures: every compiler/fixtures/exc_t2_*_pos.jde and the exc_t2_project*
    projects must pass --sema (diagnostics 0); every exc_t2_neg_*.jde must be
    rejected by parse or Sema.
  * probes (optional --probes): all native=match cases of
    docs/probes/exceptions/cases.json are checked at the FRONTEND level:
      - oracle-accepted cases: --sema must accept;
      - oracle-rejected cases: the frontend must reject (no .jbc is written);
      - L1 probes: native phase=sema diagnostics must match the oracle
        (code/message/startLine/startColumn/endColumn; same L1 filter as
        docs/probes/exceptions/compare_native.py);
      - reject_ok cases: rejected with UnsupportedExceptionClass.
    Emitter/runtime semantics of the positive probes are NOT tested here
    (that is t3's emitter + t4's full compare_native run).

This is a t2 development check, not a replacement for independent t4.

Usage (from the repository root; PowerShell):
    # build the candidate first: see exc_t2_README.md section 4
    $env:EXC_T2_STAGE1 = "$env:TEMP\\ex-candidate.jbc"
    python compiler\\fixtures\\exc_t2_run_frontend_tests.py
    python compiler\\fixtures\\exc_t2_run_frontend_tests.py --probes
    python compiler\\fixtures\\exc_t2_run_frontend_tests.py --vm <jadeer-vm.exe> --stage1 <candidate.jbc>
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
DEFAULT_VM = os.path.join(ROOT, "runtime-native", "out", "build", "x64-Release", "jadeer-vm.exe")
CASES = os.path.join(ROOT, "docs", "probes", "exceptions", "cases.json")
SEM_RE = re.compile(r"^(.*?):(\d+):(\d+): semantic\[([A-Za-z0-9_]+)\]: (.*)$")


def norm(t):
    return t.replace("\r\n", "\n").replace("\r", "\n")


def parse_oracle_semantic(stderr):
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
        out.append((code, msg, ln, col, end_col))
    return sorted(out)


class Runner:
    def __init__(self, vm, stage1):
        self.vm = vm
        self.stage1 = stage1

    def vm_run(self, args, timeout=180):
        p = subprocess.run([self.vm, self.stage1, "--"] + args, capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=timeout)
        return p.returncode, (p.stdout or ""), (p.stderr or "")

    def sema_ok(self, path, root=""):
        args = [path] + (["--sema-root", root] if root else []) + ["--sema"]
        rc, out, err = self.vm_run(args)
        text = out + "\n" + err
        if rc != 0 or "runtime error" in text or "runtime[" in text:
            return False, "vm failure rc=%s: %s" % (rc, text[-300:])
        if "PARSE ERROR:" in text or "LEX ERROR:" in text or "skipped due to lex/parse" in text:
            return False, "syntax error: " + (text.strip().splitlines()[-1] if text.strip() else "")
        m = re.search(r"SEMA: diagnostics (\d+)", text)
        if not m:
            return False, "no SEMA diagnostics line: " + text[-300:]
        if int(m.group(1)) != 0:
            return False, "Sema diagnostics: " + "; ".join(
                l.strip() for l in text.splitlines() if "SEMA ERROR:" in l)[:400]
        return True, "diagnostics 0"


def check_fixtures(runner, max_show):
    fails = []
    passed = 0
    names = sorted(n for n in os.listdir(HERE) if n.startswith("exc_t2_") and n.endswith("_pos.jde"))
    for name in names:
        ok, why = runner.sema_ok(os.path.join(HERE, name))
        if ok:
            passed += 1
        else:
            fails.append((name, why))
    for proj in ("exc_t2_project", "exc_t2_project_same_name"):
        d = os.path.join(HERE, proj)
        ok, why = runner.sema_ok(os.path.join(d, "main.jde"), d)
        if ok:
            passed += 1
        else:
            fails.append((proj, why))
    neg_names = sorted(n for n in os.listdir(HERE) if n.startswith("exc_t2_neg_") and n.endswith(".jde"))
    for name in neg_names:
        ok, why = runner.sema_ok(os.path.join(HERE, name))
        if ok:
            fails.append((name, "negative fixture was accepted by the frontend"))
        elif why.startswith("vm failure"):
            fails.append((name, why))
        else:
            passed += 1
    print("fixtures: %d passed, %d failed (positive=%d, negative=%d)" % (
        passed, len(fails), len(names) + 2, len(neg_names)))
    for name, why in fails[:max_show]:
        print("  FAIL", name, ":", why[:600])
    return fails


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


def check_probes(runner, max_show):
    cases = json.load(io.open(CASES, encoding="utf-8"))["cases"]
    fails = []
    passed = 0
    l1_checked = 0
    for case in cases:
        cls = case.get("native")
        if cls not in ("match", "reject_ok"):
            continue
        wd = tempfile.mkdtemp(prefix="exc_t2_probe_")
        try:
            entry, root = materialise(case, wd)
            proj = ["--sema-root", root] if root else []
            reasons = []
            if cls == "reject_ok":
                diag_path = os.path.join(wd, "diag.json")
                jbc_path = os.path.join(wd, "out.jbc")
                rc, out, err = runner.vm_run([entry] + proj + ["--emit-jbc", jbc_path, "--diagnostics-json", diag_path])
                text = out + "\n" + err
                if "runtime error" in text or rc != 0:
                    reasons.append("vm failure: " + text[-200:])
                doc = None
                if os.path.exists(diag_path):
                    doc = json.load(io.open(diag_path, encoding="utf-8"))
                codes = [d.get("code") for d in (doc or {}).get("diagnostics", [])]
                if "UnsupportedExceptionClass" not in codes:
                    reasons.append("reject_ok without UnsupportedExceptionClass: %r" % codes[:5])
                if os.path.exists(jbc_path):
                    reasons.append("reject_ok wrote a .jbc")
            else:
                stderr = norm(case["expect"].get("stderr", ""))
                oracle_compile_fail = ("semantic[" in stderr or "parse[" in stderr or "lexical[" in stderr
                                       or (case["expect"].get("exit") == 1 and "runtime[" not in stderr))
                ok, why = runner.sema_ok(entry, root)
                if oracle_compile_fail and ok:
                    reasons.append("expected frontend rejection but --sema accepted")
                elif not oracle_compile_fail and not ok:
                    reasons.append("expected frontend acceptance: " + why)
                if not ok and case.get("level") == "L1":
                    # collect structured diagnostics for the exact L1 comparison
                    diag_path = os.path.join(wd, "diag.json")
                    jbc_path = os.path.join(wd, "out.jbc")
                    rc, out, err = runner.vm_run([entry] + proj + ["--emit-jbc", jbc_path, "--diagnostics-json", diag_path])
                    doc = None
                    if os.path.exists(diag_path):
                        doc = json.load(io.open(diag_path, encoding="utf-8"))
                    got = []
                    for d in (doc or {}).get("diagnostics", []):
                        if d.get("phase") != "sema":
                            continue
                        sp = d.get("span") or {}
                        got.append((d.get("code"), d.get("message"), sp.get("startLine"),
                                    sp.get("startColumn"), sp.get("endColumn")))
                    want = parse_oracle_semantic(stderr)
                    codes = {w[0] for w in want}
                    got_cmp = sorted(g for g in got if g[0] in codes)
                    l1_checked += 1
                    if want != got_cmp:
                        reasons.append("L1 mismatch oracle=%r native=%r" % (want, got_cmp))
                    if os.path.exists(jbc_path):
                        reasons.append("L1 rejection wrote a .jbc")
            if reasons:
                fails.append((case["id"], "; ".join(reasons)))
            else:
                passed += 1
        finally:
            shutil.rmtree(wd, ignore_errors=True)
    print("probes (frontend only, match+reject_ok): %d passed, %d failed; L1 compared=%d" % (
        passed, len(fails), l1_checked))
    for cid, why in fails[:max_show]:
        print("  FAIL", cid, ":", why[:800])
    return fails


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vm", default=os.environ.get("EXC_T2_VM") or DEFAULT_VM)
    ap.add_argument("--stage1", default=os.environ.get("EXC_T2_STAGE1")
                    or os.path.join(tempfile.gettempdir(), "ex-candidate.jbc"))
    ap.add_argument("--probes", action="store_true", help="also run the 189 match + reject_ok probe frontend check")
    ap.add_argument("--fixtures-only", action="store_true")
    ap.add_argument("--max-show", type=int, default=15)
    args = ap.parse_args()
    if not os.path.isfile(args.vm):
        print("jadeer-vm not found:", args.vm)
        return 2
    if not os.path.isfile(args.stage1):
        print("candidate stage1 not found:", args.stage1)
        print("build it first: see exc_t2_README.md section 4 (single-stage candidate into %TEMP%).")
        return 2
    runner = Runner(args.vm, args.stage1)
    fails = check_fixtures(runner, args.max_show)
    if args.probes and not args.fixtures_only:
        fails += check_probes(runner, args.max_show)
    print("RESULT:", "PASS" if not fails else "FAIL")
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
