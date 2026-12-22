#!/usr/bin/env python3
"""t3 exception emitter / native VM runtime fixture runner.

Runs the `exc_t3_*` runtime fixtures through the native unified CLI using a
candidate compiler image (JADEER_STAGE1) and, when available, the frozen Rust
oracle.  It also validates each emitted image with jadeer-jbc and checks that
dump output exposes the new JO_CLEAR_PENDING mnemonic for a finally fixture.

Example (repository root):
    python compiler\\fixtures\\exc_t3_run_runtime_tests.py ^
        --native runtime-native\\out\\build\\x64-Debug\\jadeer.exe ^
        --stage1 %TEMP%\\ex-candidate.jbc
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FIX = Path(__file__).resolve().parent

# (fixture file, expected exit class 0 or 1, required native stderr substrings)
SINGLE_RUNS = [
    ("exc_t3_finally_matrix_pos.jde", 0, []),
    ("exc_t3_raise_assert_pos.jde", 0, []),
    ("exc_t10_finally_nested_try_pos.jde", 0, []),
    ("exc_t10_finally_loop_return_pos.jde", 0, []),
    ("exc_t3_uncaught_builtin.jde", 1, ["Uncaught ValueError: boom"]),
    (
        "exc_t3_uncaught_from.jde",
        1,
        ["Uncaught TypeError: outer", "Caused by: ValueError: inner"],
    ),
]

# (project directory, expected exit class 0 or 1, required native stderr substrings)
PROJECT_RUNS = [
    ("exc_t3_project", 0, []),
    ("exc_t3_project_uncaught", 1, ["Uncaught LibCrash: escaped"]),
]

# (negative fixture file, required diagnostic code)
NEGATIVE_CHECKS = [
    ("exc_t3_neg_raise_operand.jde", "InvalidRaiseOperand"),
]


def run(cmd, cwd, env=None, timeout=300):
    return subprocess.run(
        cmd,
        cwd=str(cwd),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
    )


def decode(data):
    return data.decode("utf-8", "replace")


def make_env(stage1):
    env = dict(os.environ)
    env["JADEER_STAGE1"] = str(stage1)
    return env


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", required=True, help="path to jadeer.exe")
    ap.add_argument("--stage1", default=os.environ.get("JADEER_STAGE1"))
    ap.add_argument("--jbc", default=None, help="path to jadeer-jbc.exe")
    ap.add_argument(
        "--oracle",
        default=str(ROOT / "runtime" / "target" / "release" / "jadeer.exe"),
    )
    ap.add_argument("--keep", action="store_true", help="keep temp dirs")
    args = ap.parse_args()
    if not args.stage1:
        sys.exit("--stage1 (or JADEER_STAGE1) is required")

    native = Path(args.native).resolve()
    stage1 = Path(args.stage1).resolve()
    jbc = Path(args.jbc).resolve() if args.jbc else native.parent / "jadeer-jbc.exe"
    if not jbc.is_file():
        alt = native.parent / "jadeer-jbc"
        if alt.is_file():
            jbc = alt
    oracle = Path(args.oracle)
    if not oracle.is_file():
        print("WARN: oracle not found at %s; oracle comparison is skipped" % oracle)
        oracle = None
    env = make_env(stage1)
    failures = []
    passed = 0
    tmp_root = Path(tempfile.mkdtemp(prefix="exc_t3_runtime_"))

    def check(cond, name, detail=""):
        nonlocal passed
        if cond:
            passed += 1
            print("PASS %s" % name)
        else:
            failures.append("%s: %s" % (name, detail))
            print("FAIL %s: %s" % (name, detail))

    def copy_single(fname):
        d = Path(tempfile.mkdtemp(dir=tmp_root))
        shutil.copyfile(FIX / fname, d / "main.jde")
        return d

    def copy_project(name):
        d = Path(tempfile.mkdtemp(dir=tmp_root))
        src = FIX / name
        for child in src.iterdir():
            if child.is_file():
                shutil.copyfile(child, d / child.name)
        return d

    def native_cmd(work, is_project, mode):
        cmd = [str(native), mode, str(work / "main.jde")]
        if is_project:
            cmd += ["--sema-root", str(work)]
        return cmd

    def oracle_cmd(work, mode):
        return [str(oracle), mode, str(work)]

    def validate_image(work, is_project, name):
        out = work / ("%s.jbc" % name)
        cmd = [
            str(native),
            "build",
            str(work / "main.jde"),
        ]
        if is_project:
            cmd += ["--sema-root", str(work)]
        cmd += ["-o", str(out)]
        r = run(cmd, work, env)
        check(
            r.returncode == 0 and out.is_file(),
            "build/%s" % name,
            "rc=%d stderr=%s" % (r.returncode, decode(r.stderr)[-300:]),
        )
        if not out.is_file():
            return
        if jbc.is_file():
            v = run([str(jbc), "validate", str(out)], work)
            check(
                v.returncode == 0,
                "validate/%s" % name,
                "rc=%d stdout=%s" % (v.returncode, decode(v.stdout)[-200:]),
            )
            if name.startswith("exc_t3_finally_matrix_pos"):
                dump = run([str(jbc), "dump", str(out)], work)
                text = decode(dump.stdout)
                check(
                    dump.returncode == 0
                    and "JO_CLEAR_PENDING" in text
                    and "kind=finally" in text
                    and "kind=except" in text,
                    "dump/%s" % name,
                    "rc=%d missing mnemonic or ex_table lines" % dump.returncode,
                )

    for fname, want_exit, stderr_needles in SINGLE_RUNS:
        work = copy_single(fname)
        name = fname
        r = run(native_cmd(work, False, "run"), work, env)
        check(
            r.returncode == want_exit,
            "run/%s" % name,
            "native rc=%d want=%d stderr=%s"
            % (r.returncode, want_exit, decode(r.stderr)[-400:]),
        )
        if want_exit == 0:
            check(r.stderr == b"", "stderr-empty/%s" % name, decode(r.stderr)[-200:])
        for needle in stderr_needles:
            check(
                needle in decode(r.stderr),
                "stderr/%s/%s" % (name, needle),
                decode(r.stderr)[-400:],
            )
        if oracle is not None:
            o = run(oracle_cmd(work, "run"), work)
            check(
                o.returncode == want_exit and o.stdout == r.stdout,
                "oracle-stdout/%s" % name,
                "oracle_rc=%d native_rc=%d" % (o.returncode, r.returncode),
            )
            if want_exit == 1:
                check(
                    b"runtime[UncaughtException]" in o.stderr,
                    "oracle-uncaught/%s" % name,
                    decode(o.stderr)[-300:],
                )
        validate_image(work, False, name)

    for pname, want_exit, stderr_needles in PROJECT_RUNS:
        work = copy_project(pname)
        r = run(native_cmd(work, True, "run"), work, env)
        check(
            r.returncode == want_exit,
            "run/%s" % pname,
            "native rc=%d want=%d stderr=%s"
            % (r.returncode, want_exit, decode(r.stderr)[-400:]),
        )
        for needle in stderr_needles:
            check(
                needle in decode(r.stderr),
                "stderr/%s/%s" % (pname, needle),
                decode(r.stderr)[-400:],
            )
        if oracle is not None:
            o = run(oracle_cmd(work, "run"), work)
            check(
                o.returncode == want_exit and o.stdout == r.stdout,
                "oracle-stdout/%s" % pname,
                "oracle_rc=%d native_rc=%d" % (o.returncode, r.returncode),
            )
        validate_image(work, True, pname)

    for fname, code in NEGATIVE_CHECKS:
        work = copy_single(fname)
        out = work / "must_not_exist.jbc"
        r = run(
            [str(native), "build", str(work / "main.jde"), "-o", str(out)],
            work,
            env,
        )
        text = decode(r.stderr)
        check(
            r.returncode == 4 and not out.exists() and code in text,
            "reject/%s" % fname,
            "rc=%d out_exists=%s stderr=%s"
            % (r.returncode, out.exists(), text[-400:]),
        )
        if oracle is not None:
            o = run(oracle_cmd(work, "check"), work)
            check(
                o.returncode != 0 and code in decode(o.stderr),
                "oracle-reject/%s" % fname,
                "rc=%d stderr=%s" % (o.returncode, decode(o.stderr)[-300:]),
            )

    if not args.keep:
        shutil.rmtree(tmp_root, ignore_errors=True)
    else:
        print("kept temp dir: %s" % tmp_root)
    print("exc_t3 runtime fixtures: %d checks passed, %d failed" % (passed, len(failures)))
    if failures:
        for item in failures:
            print("FAILED: " + item)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
