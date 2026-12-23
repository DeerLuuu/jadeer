#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t8 repair-round-2 probes: out-lvalue root DA/narrowing, kwargs source-order
evaluation, nullable-base/any-base InvalidOutArgument, single parse diagnostic.

Usage:
    python compiler/fixtures/call_t8_run_tests.py \
        --native runtime-native/out/build/x64-Debug/jadeer.exe \
        --stage1 <candidate.jbc> [--oracle runtime/target/release/jadeer.exe] [--verbose]

Expected results were measured with the Rust oracle (check/run) on the same sources:
  * F-1 negatives: oracle reports exactly the codes asserted below (native spans for
    the UnassignedLocal of an unassigned *index* differ: native reports the index
    identifier span, the oracle reports the whole bracket span - a pre-existing
    native DA span difference for ordinary `arr[i] = v` assignments as well; codes and
    messages are equal, and both diagnostics are present).
  * run-mode positives: stdout byte-identical to the oracle.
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

# (fixture, expected sema diagnostic codes in native JSON order)
CHECK_CASES = [
    ("call_t8_out_da_index_neg.jde", ["InvalidOutArgument", "UnassignedLocal"]),
    ("call_t8_out_da_field_neg.jde", ["UnassignedLocal"]),
    ("call_t8_out_nullable_base_neg.jde", ["NullableAccess", "InvalidOutArgument"]),
    ("call_t8_out_badexpr_neg.jde", ["UnassignedLocal"]),
    ("call_t8_out_anybase_neg.jde", ["InvalidOutArgument"]),
    # F-3（可选固化）：旧形状用户调用现在使用 oracle 的 code/message（errata 由 captain 登记）。
    ("call_t8_old_user_call_count_neg.jde", ["CallArgumentCount"]),
    ("call_t8_old_user_call_type_neg.jde", ["CallArgumentType"]),
]

# (fixture, expected stdout) - compared byte-for-byte with CRLF normalised.
RUN_CASES = [
    ("call_t8_kw_eval_order_pos.jde", "1\n2\n3\n131\n"),
    ("call_t8_varargs_eval_order_pos.jde", "1\n2\n3\n4\n1120\n"),
    ("call_t8_out_narrow_pos.jde", "1\n"),
    ("call_t8_out_narrow_key_pos.jde", "1\n"),
]

# F-6: exactly one parse PositionalArgumentAfterKeyword diagnostic, compile fails.
PARSE_CASES = [
    ("call_t8_parse_dup_neg.jde", "PositionalArgumentAfterKeyword", 1),
]


def run(cmd, env):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
    return p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace")


def parse_doc(out, err):
    for text in (out.strip(), err.strip()):
        if not text:
            continue
        try:
            d = json.loads(text)
            if isinstance(d, dict) and "diagnostics" in d:
                return d
        except Exception:
            pass
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", default=os.path.join("runtime-native", "out", "build", "x64-Debug", "jadeer.exe"))
    ap.add_argument("--stage1", default=os.environ.get("JADEER_STAGE1", ""))
    ap.add_argument("--oracle", default="")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    if not args.stage1 or not os.path.isfile(args.stage1):
        print("--stage1 <candidate.jbc> is required (or set JADEER_STAGE1)")
        return 2
    env = dict(os.environ)
    env["JADEER_STAGE1"] = os.path.abspath(args.stage1)
    tmp = tempfile.mkdtemp(prefix="call_t8_")
    passed = 0
    failed = []
    try:
        for rel, codes in CHECK_CASES:
            entry = os.path.join(HERE, rel)
            rc, out, err = run([args.native, "check", entry, "--json"], env)
            doc = parse_doc(out, err)
            problems = []
            if doc is None:
                problems.append("no JSON diagnostics document (exit=%d)" % rc)
            else:
                if doc.get("ok", True):
                    problems.append("check --json has ok=true")
                got = [d.get("code") for d in doc.get("diagnostics", []) if d.get("phase") == "sema"]
                if got != codes:
                    problems.append("sema codes: want %r got %r" % (codes, got))
            if rc == 0:
                problems.append("expected compile failure, got exit 0")
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
        for rel, expected in RUN_CASES:
            entry = os.path.join(HERE, rel)
            rc, out, err = run([args.native, "run", entry], env)
            problems = []
            if rc != 0:
                problems.append("run exit=%d stderr=%r" % (rc, err[-300:]))
            if out.replace("\r\n", "\n") != expected:
                problems.append("stdout mismatch: want %r got %r" % (expected, out.replace("\r\n", "\n")))
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
        for rel, code, count in PARSE_CASES:
            entry = os.path.join(HERE, rel)
            rc, out, err = run([args.native, "check", entry, "--json"], env)
            doc = parse_doc(out, err)
            problems = []
            if doc is None:
                problems.append("no JSON diagnostics document (exit=%d)" % rc)
            else:
                n = len([d for d in doc.get("diagnostics", []) if d.get("code") == code])
                if n != count:
                    problems.append("expected %d %s diagnostic(s), got %d" % (count, code, n))
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    total = passed + len(failed)
    print("call t8 probes: %d selected, %d passed, %d failed" % (total, passed, len(failed)))
    for rel, problems in failed:
        print("FAIL " + rel)
        for p in problems:
            print("   - " + p)
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
