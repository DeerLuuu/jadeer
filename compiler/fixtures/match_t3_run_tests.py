#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t3 emitter/runtime fixtures for match / case (batch 4).

Usage:
    python compiler/fixtures/match_t3_run_tests.py \
        --native runtime-native/out/build/x64-Debug/jadeer.exe \
        --stage1 <candidate.jbc> [--jbc <jadeer-jbc.exe>] [--oracle <oracle.exe>] [--verbose]

What it checks per fixture (all expected stdout strings were measured from the Rust oracle;
`--oracle` re-runs the oracle on a temporary copy and cross-checks them):
  * `jadeer run` exits 0 and stdout is byte-identical to the oracle output;
  * `jadeer build` exits 0, writes an image, and `jadeer-jbc validate` accepts it;
  * `jadeer-jbc info` accepts the image;
  * for the `any`-dispatch container fixture, `jadeer-jbc dump` names the new
    `JO_IS_TAG` opcode (all three selectors are exercised there by runtime paths).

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

# (fixture relative path, kind, expected stdout measured from the Rust oracle)
FIXTURES = [
    ("match_t3_runtime_semantics.jde", "single",
     "zero\n1\nguard\nmid\n2\ntwo\n3\none-no-guard\nzero\nnegative\npositive\n16\n8\n7\n100\n"
     "finally\ncaught\nValueError: guard-boom\n"),
    ("match_t3_runtime_literals.jde", "single",
     "int-hit\nhex-hit\nunderscore-hit\nbin-hit\nfloat-hit\nstr-hit\nbool-hit\n"
     "null-hit\nstrict-int\nstrict-float\nstrict-bool\nstrict-string\nstrict-null\n"
     "first\n9\n1\na\n7\nnested-lit\n"),
    ("match_t3_runtime_containers.jde", "single",
     "[99, 3, 4]\n[1, 2, 3, 4]\n[]\n[5]\n5\nempty-hit\n1\na\ntuple-hit\n1\n"
     "{'b': 2, 'c': 3}\n{'a': 1, 'b': 2, 'c': 3}\n{'b': 2, 'c': 3, 'z': 9}\n"
     "{'a': 1, 'b': 2, 'c': 3}\nmap-subset\n7\n8\nany-not-seq\n4\n5\n"
     "any-map-miss2\n5\n4\nany-dict\n"),
    ("match_t3_runtime_classes.jde", "single",
     "square\ncircle\n7\n3\n2\n4\nimplements-named\nnull-miss\n8\nnot-class\n"),
    ("match_t3_runtime_enums.jde", "single",
     "a\nc\nab\nnull\nc\nany-b\nany-other2\nac\n"),
    ("match_t3_runtime_generics.jde", "single",
     "empty\nsome\n9\ncaptured\n3\ncaptured\nhi\n5\n"),
    ("match_t3_runtime_exceptions.jde", "single",
     "Exception: boom\nnot-my-error\nMyError: mine\nmy-error\n"
     "MyError: caught-as-base\nsubclass-pattern\nValueError\nfinally-one\n1\nfin\n"
     "caught-arm\nValueError: from-arm\nValueError: guard-boom\n"
     "MyError: outer\nMyError: inner\nMyError: outer\n"),
    ("match_t3_runtime_gc.jde", "single", "11703\n1500\n"),
    ("match_t3_project_runtime", "project",
     "sub-one\nbase\nsub\nnamed-thing\nnamed-iface\nlib-b\n"
     "LibError: lib-boom\nlib-error\nten\nnull-kind\n"),
]

# Fixtures whose built image must mention the appended JO_IS_TAG opcode in its dump.
JO_IS_TAG_DUMP = set(["match_t3_runtime_containers.jde"])

# (fixture, expected native sema code): build must fail and write no image.
NEGATIVES = [
    ("match_t3_neg_nonexhaustive_guard.jde", "MatchNotExhaustive"),
    ("match_t3_neg_wrong_enum.jde", "PatternTypeMismatch"),
    ("match_t3_neg_assign_binding.jde", "AssignToConst"),
]


def run(cmd, env=None, cwd=None):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, cwd=cwd)
    return (p.returncode, p.stdout.decode("utf-8", "replace"),
            p.stderr.decode("utf-8", "replace"))


def entry_and_extra(rel, kind):
    if kind == "project":
        root = os.path.join(HERE, rel)
        return os.path.join(root, "main.jde"), ["--sema-root", root]
    return os.path.join(HERE, rel), []


def oracle_run(oracle, rel, kind, tmp):
    """Run the Rust oracle on a temp copy; returns (rc, stdout, stderr)."""
    dst = os.path.join(tmp, "oracle_" + rel.replace(os.sep, "_"))
    if os.path.isdir(dst):
        shutil.rmtree(dst)
    os.makedirs(dst)
    if kind == "project":
        src = os.path.join(HERE, rel)
        for name in os.listdir(src):
            if name.endswith(".jde"):
                shutil.copyfile(os.path.join(src, name), os.path.join(dst, name))
    else:
        shutil.copyfile(os.path.join(HERE, rel), os.path.join(dst, "main.jde"))
    return run([oracle, "run", dst])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", default=os.path.join("runtime-native", "out", "build", "x64-Debug", "jadeer.exe"))
    ap.add_argument("--stage1", default=os.environ.get("JADEER_STAGE1", ""))
    ap.add_argument("--jbc", default="")
    ap.add_argument("--oracle", default="")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    if not args.stage1 or not os.path.isfile(args.stage1):
        print("--stage1 <candidate.jbc> is required (or set JADEER_STAGE1)")
        return 2
    native = os.path.abspath(args.native)
    stage1 = os.path.abspath(args.stage1)
    jbc = args.jbc or os.path.join(os.path.dirname(native), "jadeer-jbc.exe")
    if not os.path.isfile(jbc):
        print("jadeer-jbc not found: " + jbc)
        return 2
    oracle = os.path.abspath(args.oracle) if args.oracle else ""
    env = dict(os.environ)
    env["JADEER_STAGE1"] = stage1
    tmp = tempfile.mkdtemp(prefix="match_t3_fixtures_")
    passed = 0
    failed = []
    try:
        for rel, kind, expected in FIXTURES:
            entry, extra = entry_and_extra(rel, kind)
            problems = []
            rc, out, err = run([native, "run", entry] + extra, env)
            if rc != 0:
                problems.append("run exit %d (expected 0): %s" % (rc, err[-400:]))
            if out != expected:
                problems.append("stdout differs:\n--- expected\n%r\n--- got\n%r" % (expected, out))
            if oracle:
                orc, oout, oerr = oracle_run(oracle, rel, kind, tmp)
                if orc != 0:
                    problems.append("oracle run exit %d: %s" % (orc, oerr[-300:]))
                if oout != expected:
                    problems.append("oracle stdout differs from the embedded expectation: %r" % (oout,))
                if out != oout:
                    problems.append("native stdout differs from oracle: %r vs %r" % (out, oout))
            img = os.path.join(tmp, rel.replace(os.sep, "_") + ".jbc")
            if os.path.exists(img):
                os.remove(img)
            brc, bout, berr = run([native, "build", entry, "-o", img] + extra, env)
            if brc != 0 or not os.path.isfile(img):
                problems.append("build failed (exit %d, image=%r): %s" % (brc, os.path.isfile(img), berr[-400:]))
            else:
                vrc, vout, verr = run([jbc, "validate", img])
                if vrc != 0:
                    problems.append("jadeer-jbc validate exit %d: %s%s" % (vrc, vout[-200:], verr[-200:]))
                irc, iout, ierr = run([jbc, "info", img])
                if irc != 0:
                    problems.append("jadeer-jbc info exit %d: %s%s" % (irc, iout[-200:], ierr[-200:]))
                if rel in JO_IS_TAG_DUMP:
                    drc, dout, derr = run([jbc, "dump", img])
                    if drc != 0:
                        problems.append("jadeer-jbc dump exit %d" % drc)
                    if "JO_IS_TAG" not in dout:
                        problems.append("dump of %s does not name JO_IS_TAG" % rel)
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
        for rel, code in NEGATIVES:
            entry = os.path.join(HERE, rel)
            problems = []
            img = os.path.join(tmp, rel + ".jbc")
            if os.path.exists(img):
                os.remove(img)
            rc, out, err = run([native, "build", entry, "-o", img], env)
            if rc == 0:
                problems.append("negative fixture was accepted by build (exit 0)")
            if os.path.exists(img):
                problems.append("negative fixture wrote an image")
            crc, cout, cerr = run([native, "check", entry, "--json"], env)
            doc = None
            for text in (cout.strip(), cerr.strip()):
                if not text:
                    continue
                try:
                    d = json.loads(text)
                    if isinstance(d, dict) and "diagnostics" in d:
                        doc = d
                        break
                except Exception:
                    pass
            if doc is None:
                problems.append("no JSON diagnostics document from check --json (exit=%d)" % crc)
            else:
                if doc.get("ok", True):
                    problems.append("check --json reported ok=true for a negative fixture")
                codes = [d.get("code") for d in doc.get("diagnostics", []) if d.get("phase") == "sema"]
                if code not in codes:
                    problems.append("expected sema code %r, got %r" % (code, codes[:8]))
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    total = passed + len(failed)
    print("match t3 fixtures: %d selected, %d passed, %d failed" % (total, passed, len(failed)))
    for rel, problems in failed:
        print("FAIL " + rel)
        for p in problems:
            print("   - " + p)
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
