#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t3 emitter/runtime fixtures: call syntax (default params, keywords, varargs, out, * / ** spread).

Usage:
    python compiler/fixtures/call_t3_run_tests.py \
        --native runtime-native/out/build/x64-Debug/jadeer.exe \
        --stage1 C:/temp/call-candidate.jbc [--verbose]

The runner drives the *native* toolchain (jadeer / jadeer-vm / jadeer-jbc) with the
candidate self-hosted compiler image as JADEER_STAGE1.  For every positive fixture it
  * builds a .jbc image (exit 0, diagnostics doc ok=true),
  * validates the image with `jadeer-jbc validate` (exit 0),
  * runs the image on `jadeer-vm` (exit 0 + stdout == EXPECTED),
  * compiles+runs through the unified `jadeer run` CLI and compares stdout again,
  * checks `jadeer-jbc info` / `dump` succeed; the spread fixture's dump must show the
    new opcode mnemonic `JO_TUPLE_FROM_ARRAY 0`.
Negative fixtures must fail `build` without writing an image and `check --json` must
report the expected code.  Additional checks:
  * operand != 0 on the 0x48 instruction unit is rejected by the image validator and by
    the VM loader (checksum recomputed);
  * the old self-host seed image (if present) still validates/dumps/infos.
Standard library only.  Expected outputs were measured with the Rust oracle where the
oracle accepts the fixture; the two `*_native_only_*` fixtures cover the documented
native-only positives (D-02 interface spread without *args, cross-module inheritance +
abstract defaults) and carry hand-computed expectations.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))

EXPECT_VARARGS = (
    "1\n11\n221\n5\n0\n3\n2\n45\n121\n2\n(7, 8)\n7\n8\n0\n()\n(2, 3)\n"
    "{'k': 'v', 'm': 'w'}\n()\n{}\n7\n31\n3\n322\n10\n3\n50\n53\n0\n5\n25\n0\n21\n1\n24\n"
)

EXPECT_OUT = (
    "10\n5\n12\n6\n14\n7\n30\n4\n5\n4\n3\n10\n11\n33\n21\n24\n3\n9\n0\n1\n2\n12\n11\n22\n"
    "22\n1\ncaught\n5\nfinally\ncaught2\n5\n42\n6\n13\n15\n7\n7\n4\nhi\nhi\n5\n6\n9\n"
)

EXPECT_SPREAD = (
    "423\n453\n456\n783\n123\n923\n1300\n1201\n1102\n1200\n653\n783\n123\n123\n243\n143\n"
    "126\nABD\n126\naD\n926\nDQ\n56\n69\n68\n75\n14\n30\n16\n9\n8\n98\n99\n21\n2\n18\n12\n"
    "21\ndropped-default\ntoo-many\nunexpected\nmultiple\ndup\nmissing\n"
)

EXPECT_D02_NATIVE_ONLY = "45\n25\n23\n27\ntoo-many\nunexpected\n"

EXPECT_PROJECT = (
    "8\n3\n203\n103\n6\n10\n15\n12\n44\n34\n52\n6\n11\n6\n14\n6\n55\n52\n8\n4\n21\n0\n7\n"
    "true\n1\n0\n"
)

EXPECT_PROJECT_NATIVE_ONLY = "104\n205\ndropped-default\n"

# (relative path, kind, expected stdout, extra flags)
POSITIVE = [
    ("call_t3_varargs_kwargs_pos.jde", "single", EXPECT_VARARGS, []),
    ("call_t3_out_pos.jde", "single", EXPECT_OUT, []),
    ("call_t3_spread_pos.jde", "single", EXPECT_SPREAD, ["spread_dump"]),
    ("call_t3_spread_native_only_pos.jde", "single", EXPECT_D02_NATIVE_ONLY, []),
    ("call_t3_project", "project", EXPECT_PROJECT, []),
    ("call_t3_project_native_only", "project", EXPECT_PROJECT_NATIVE_ONLY, []),
]

# (relative path, expected sema diagnostic code)
NEGATIVE = [
    ("call_t3_neg_keyword.jde", "UnknownKeywordArgument"),
    ("call_t3_neg_out.jde", "InvalidOutArgument"),
    ("call_t3_neg_spread.jde", "InvalidSpreadArgument"),
]


def run(cmd, env=None):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
    return (p.returncode, p.stdout.decode("utf-8", "replace"),
            p.stderr.decode("utf-8", "replace"))


def norm(text):
    return text.replace("\r\n", "\n").replace("\r", "\n")


def fnv1a64(data):
    h = 0xCBF29CE484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def parse_doc(stdout, stderr):
    for text in (stdout.strip(), stderr.strip()):
        if not text:
            continue
        try:
            doc = json.loads(text)
        except Exception:
            continue
        if isinstance(doc, dict) and "diagnostics" in doc:
            return doc
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", default=os.path.join(ROOT, "runtime-native", "out", "build", "x64-Debug", "jadeer.exe"))
    ap.add_argument("--stage1", default=os.environ.get("JADEER_STAGE1", ""))
    ap.add_argument("--jbc", default="")
    ap.add_argument("--vm", default="")
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--skip-old-mirror", action="store_true")
    args = ap.parse_args()
    if not args.stage1 or not os.path.isfile(args.stage1):
        print("--stage1 <candidate.jbc> is required (or set JADEER_STAGE1)")
        return 2
    native = os.path.abspath(args.native)
    native_dir = os.path.dirname(native)
    jbc = os.path.abspath(args.jbc) if args.jbc else os.path.join(native_dir, "jadeer-jbc.exe")
    vm = os.path.abspath(args.vm) if args.vm else os.path.join(native_dir, "jadeer-vm.exe")
    for exe in (native, jbc, vm):
        if not os.path.isfile(exe):
            print("missing tool: %s" % exe)
            return 2
    stage1 = os.path.abspath(args.stage1)
    env = dict(os.environ)
    env["JADEER_STAGE1"] = stage1
    tmp = tempfile.mkdtemp(prefix="call_t3_fixtures_")
    passed = 0
    failed = []
    checked = [0]

    def record(rel, problems):
        nonlocal passed
        if problems:
            failed.append((rel, problems))
            print("FAIL " + rel)
            for p in problems:
                print("   - " + p)
        else:
            passed += 1
            if args.verbose:
                print("PASS " + rel)

    try:
        for rel, kind, expected, flags in POSITIVE:
            problems = []
            entry = os.path.join(HERE, rel)
            extra = []
            if kind == "project":
                entry = os.path.join(HERE, rel, "main.jde")
                extra = ["--sema-root", os.path.join(HERE, rel)]
            tag = rel.replace(os.sep, "_")
            img = os.path.join(tmp, tag + ".jbc")
            diag = os.path.join(tmp, tag + ".json")
            rc, out, err = run([native, "build", entry, "-o", img,
                                "--diagnostics-json", diag] + extra, env)
            if rc != 0:
                problems.append("build exit=%d: %s" % (rc, norm(out + err).strip().split("\n")[-1][:400]))
            if not os.path.isfile(img):
                problems.append("build did not write an image")
            if os.path.isfile(diag):
                try:
                    doc = json.load(open(diag, encoding="utf-8"))
                    if not doc.get("ok", False):
                        problems.append("diagnostics-json ok=false")
                except Exception as exc:
                    problems.append("bad diagnostics-json: %r" % (exc,))
            else:
                problems.append("build did not write diagnostics-json")

            if os.path.isfile(img):
                rc, out, err = run([jbc, "validate", img])
                if rc != 0:
                    problems.append("jadeer-jbc validate exit=%d: %s" % (rc, norm(out + err).strip()[:300]))
                rc, out, err = run([jbc, "info", img])
                if rc != 0:
                    problems.append("jadeer-jbc info exit=%d" % rc)
                rc, out, err = run([jbc, "dump", img])
                if rc != 0:
                    problems.append("jadeer-jbc dump exit=%d" % rc)
                if "spread_dump" in flags and "JO_TUPLE_FROM_ARRAY 0" not in out:
                    problems.append("dump does not show 'JO_TUPLE_FROM_ARRAY 0'")
                rc, out, err = run([vm, img])
                if rc != 0:
                    problems.append("jadeer-vm exit=%d: %s" % (rc, norm(out + err).strip().split("\n")[-1][:300]))
                elif norm(out) != expected:
                    problems.append("VM stdout differs from expected: got %r" % (out[:400],))

            rc, out, err = run([native, "run", entry] + extra, env)
            if rc != 0:
                problems.append("jadeer run exit=%d: %s" % (rc, norm(out + err).strip().split("\n")[-1][:300]))
            elif norm(out) != expected:
                problems.append("jadeer run stdout differs from expected: got %r" % (out[:400],))

            # operand != 0 on 0x48 must be rejected by the validator and the VM loader.
            if "spread_dump" in flags and os.path.isfile(img):
                data = bytearray(open(img, "rb").read())
                hits = 0
                for i in range(0, len(data) - 3):
                    if data[i:i + 4] == b"\x00\x00\x00\x48":
                        data[i] = 1
                        hits += 1
                if hits < 1:
                    problems.append("no 0x48 instruction unit found in spread image")
                else:
                    payload = bytes(data[:-8])
                    chk = fnv1a64(payload)
                    data[-8:] = chk.to_bytes(8, "little")
                    bad_img = os.path.join(tmp, "bad_operand.jbc")
                    with open(bad_img, "wb") as handle:
                        handle.write(data)
                    rc, out, err = run([jbc, "validate", bad_img])
                    if rc != 4:
                        problems.append("operand!=0 image: validate expected exit 4, got %d" % rc)
                    rc, out, err = run([vm, bad_img])
                    if rc == 0:
                        problems.append("operand!=0 image: VM unexpectedly ran successfully")
                    checked[0] += 2
            record(rel, problems)

        for rel, code in NEGATIVE:
            problems = []
            entry = os.path.join(HERE, rel)
            img = os.path.join(tmp, rel.replace(".", "_") + ".jbc")
            if os.path.exists(img):
                os.remove(img)
            rc, out, err = run([native, "build", entry, "-o", img], env)
            if rc == 0:
                problems.append("negative fixture: build exit 0")
            if os.path.exists(img):
                problems.append("negative fixture wrote a .jbc image")
            rc2, out2, err2 = run([native, "check", entry, "--json"], env)
            doc = parse_doc(out2, err2)
            if doc is None:
                problems.append("negative fixture: no JSON diagnostics document")
            else:
                if doc.get("ok", True):
                    problems.append("negative fixture: check --json ok=true")
                codes = set(d.get("code") for d in doc.get("diagnostics", []) if d.get("phase") == "sema")
                if code not in codes:
                    problems.append("expected sema code %s, got %r" % (code, sorted(str(c) for c in codes)))
            record(rel, problems)

        # The old self-host seed still validates / dumps / infos with the new tool.
        if not args.skip_old_mirror:
            old = os.path.join(ROOT, "build", "selfhost", "stage1.jbc")
            if os.path.isfile(old):
                problems = []
                for sub in ("validate", "info", "dump"):
                    rc, out, err = run([jbc, sub, old])
                    if rc != 0:
                        problems.append("old stage1.jbc: jadeer-jbc %s exit=%d" % (sub, rc))
                    checked[0] += 1
                record("old-mirror:build/selfhost/stage1.jbc", problems)
            else:
                print("SKIP old mirror (missing %s)" % old)

        # The candidate compiler image itself must validate.
        rc, out, err = run([jbc, "validate", stage1])
        record("candidate-stage1", [] if rc == 0 else ["jadeer-jbc validate exit=%d" % rc])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    total = passed + len(failed)
    print("call t3 fixtures: %d selected, %d passed, %d failed (extra checks: %d)" % (
        total, passed, len(failed), checked[0]))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
