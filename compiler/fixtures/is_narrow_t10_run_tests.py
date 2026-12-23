#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t10 regression tests: project-mode `x is T` / `!= null` flow narrowing must keep
the canonical (`module::Class`) type name so Lower can resolve members.

Fixtures:
  * is_narrow_project/  (lib.jde + main.jde): Base/Sub/Box across modules;
    `if b is Sub: return b.y` (imported, non-alias), `if b is S: return b.y`
    (alias import), `var b: Base? = ...; if b != null: return b.x` (nullable).
  * is_narrow_single.jde: single-file counterpart (output/bytecode behavior must
    stay identical; handled by gen_t3_legacy_regression via the is_narrow_ prefix).

Usage:
    python compiler/fixtures/is_narrow_t10_run_tests.py \
        --native <jadeer.exe> --stage1 <candidate.jbc> \
        [--oracle runtime/target/release/jadeer.exe] [--jbc <jadeer-jbc.exe>] [--verbose]

The native toolchain must be a stage1-capable unified CLI (it reads JADEER_STAGE1).
For fresh Release tools built outside the repo (e.g. in %TEMP%) the script exports
JADEER_SOURCE_ROOT to the repo root when it is not already set.
Standard library only.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
PROJECT_DIR = os.path.join(HERE, "is_narrow_project")
SINGLE_FILE = os.path.join(HERE, "is_narrow_single.jde")


def run(cmd, env, cwd=None):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, cwd=cwd)
    return p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace")


def parse_doc(text):
    for t in (text.strip(),):
        try:
            d = json.loads(t)
            if isinstance(d, dict) and "diagnostics" in d:
                return d
        except Exception:
            pass
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", default=os.path.join(REPO_ROOT, "runtime-native", "out", "build", "x64-Debug", "jadeer.exe"))
    ap.add_argument("--stage1", default=os.environ.get("JADEER_STAGE1", ""))
    ap.add_argument("--oracle", default=os.path.join(REPO_ROOT, "runtime", "target", "release", "jadeer.exe"))
    ap.add_argument("--jbc", default="")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    if not args.stage1 or not os.path.isfile(args.stage1):
        print("--stage1 <candidate.jbc> is required (or set JADEER_STAGE1)")
        return 2
    native = os.path.abspath(args.native)
    stage1 = os.path.abspath(args.stage1)
    oracle = os.path.abspath(args.oracle)
    env = dict(os.environ)
    env["JADEER_STAGE1"] = stage1
    if "JADEER_SOURCE_ROOT" not in env:
        env["JADEER_SOURCE_ROOT"] = REPO_ROOT
    tmp = tempfile.mkdtemp(prefix="is_narrow_t10_")
    passed = 0
    failed = []

    def record(name, problems):
        nonlocal passed
        if args.verbose:
            print(("PASS " if not problems else "FAIL ") + name)
        if problems:
            failed.append((name, problems))
        else:
            passed += 1

    try:
        # 1) project mode: oracle vs native stage1 (run stdout), check --json, build+validate
        orc, oout, oerr = run([oracle, "run", PROJECT_DIR], env)
        nrc, nout, nerr = run([native, "run", os.path.join(PROJECT_DIR, "main.jde"), "--sema-root", PROJECT_DIR], env)
        probs = []
        if orc != 0:
            probs.append("oracle run failed exit=%d stderr=%s" % (orc, oerr[:300]))
        if nrc != 0:
            probs.append("native run exit=%d stderr=%s" % (nrc, nerr[:300]))
        if nout != oout:
            probs.append("stdout differs: oracle=%r native=%r" % (oout, nout))
        if not oout.strip():
            probs.append("oracle produced empty stdout")
        record("is_narrow_project/ (run -%s->)" % ("oracle parity"), probs)

        crc, cout, cerr = run([native, "check", os.path.join(PROJECT_DIR, "main.jde"), "--sema-root", PROJECT_DIR, "--json"], env)
        doc = parse_doc(cout) or parse_doc(cerr)
        probs = []
        if doc is None:
            probs.append("no JSON diagnostics document (exit=%d)" % crc)
        else:
            if not doc.get("ok", False):
                probs.append("check --json ok=false: %r" % ([d.get("code") for d in doc.get("diagnostics", [])[:5]],))
            if doc.get("diagnostics"):
                probs.append("frontend/emit diagnostics: %r" % ([d.get("code") for d in doc.get("diagnostics", [])[:5]],))
        if crc != 0:
            probs.append("check exit=%d" % crc)
        record("is_narrow_project/ (check --json clean)", probs)

        img = os.path.join(tmp, "is_narrow_project.jbc")
        brc, bout, berr = run([native, "build", os.path.join(PROJECT_DIR, "main.jde"), "--sema-root", PROJECT_DIR, "-o", img], env)
        probs = []
        if brc != 0 or not os.path.isfile(img):
            probs.append("build exit=%d exists=%r stderr=%s" % (brc, os.path.isfile(img), berr[:300]))
        if os.path.isfile(img) and args.jbc:
            vrc, vout, verr = run([args.jbc, "validate", img], env)
            if vrc != 0:
                probs.append("jadeer-jbc validate exit=%d out=%s err=%s" % (vrc, vout[:200], verr[:200]))
        record("is_narrow_project/ (build + validate)", probs)

        # 2) single-file counterpart: oracle vs native run stdout
        sdir = os.path.join(tmp, "single")
        os.makedirs(sdir)
        shutil.copyfile(SINGLE_FILE, os.path.join(sdir, "main.jde"))
        orc2, oout2, oerr2 = run([oracle, "run", sdir], env)
        nrc2, nout2, nerr2 = run([native, "run", SINGLE_FILE], env)
        probs = []
        if orc2 != 0 or nrc2 != 0:
            probs.append("exit oracle=%d native=%d stderr=%s" % (orc2, nrc2, nerr2[:300]))
        if nout2 != oout2:
            probs.append("stdout differs: oracle=%r native=%r" % (oout2, nout2))
        if not oout2.strip():
            probs.append("oracle produced empty stdout")
        record("is_narrow_single.jde (run - oracle parity)", probs)

        # 3) project run output must equal the single-file output for the shared functions
        probs = []
        # project prints 5 lines (f x2, g x2, h), single prints the first 2 of them
        lines = [ln for ln in nout.replace("\r\n", "\n").split("\n") if ln != ""]
        if lines[:2] != [ln for ln in nout2.replace("\r\n", "\n").split("\n") if ln != ""]:
            probs.append("project prefix != single-file output (%r vs %r)" % (lines[:2], nout2))
        record("project vs single-file output consistency", probs)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    total = passed + len(failed)
    print("is_narrow t10 fixtures: %d selected, %d passed, %d failed" % (total, passed, len(failed)))
    for name, problems in failed:
        print("FAIL " + name)
        for p in problems:
            print("   - " + p)
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
