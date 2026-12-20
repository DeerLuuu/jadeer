#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""rnh_fresh_diff.py -- dev-only verifier tooling (contract RN-H 12.0.4).

Generates a fresh-seed random differential corpus, runs it through the
compiled rnh_diff_driver.exe (dev-only, not registered in ctest), and
compares every result against exact CPython int semantics. Unlike the
baked-in rnh_python_anchors.h corpus, this cross-check exercises the live
implementation on operands that were never generated before.

Usage:  python rnh_fresh_diff.py <path-to-rnh_diff_driver.exe> [seed]
"""

import random
import subprocess
import sys
import tempfile
import os

DEFAULT_SEED = 1712487269
CASES = 3000

OPS_BALANCED = ["div", "mod", "divmod", "and", "or", "xor", "shl", "shr", "inv"]


def rnd(min_digits, max_digits):
    n = rng.randrange(min_digits, max_digits + 1)
    digits = [str(rng.randrange(1, 10))]
    digits += [str(rng.randrange(0, 10)) for _ in range(n - 1)]
    value = int("".join(digits))
    return -value if rng.random() < 0.5 else value


def gen_cases(rng):
    cases = []
    while len(cases) < CASES:
        op = rng.choice(OPS_BALANCED)
        if op in ("div", "mod", "divmod"):
            u = rng.random()
            if u < 0.03:
                a, b = 0, rnd(1, 12)
            elif u < 0.08:
                a, b = rnd(1, 60), rng.choice([-1, 1])
            elif u < 0.14:
                b = rnd(1, 9)
                a = b * rng.randrange(1, 10 ** rng.randrange(1, 14))
            elif u < 0.20:
                edge = rng.choice([2**63, -2**63, 2**63 - 1,
                                   -2**63 + 1, 2**63 + 1, -2**63 - 1])
                a = edge + rng.randrange(-100, 101)
                b = rnd(1, 9)
            else:
                a = rnd(1, 60)
                b = rnd(1, 24)
            cases.append((op, a, b))
        elif op == "pow":
            if rng.random() < 0.15:
                base = rng.randrange(-12, 13)
                exp = rng.randrange(0, 121)
            else:
                base = rnd(1, 8)
                exp = rng.randrange(0, 61)
            cases.append((op, base, exp))
        elif op in ("and", "or", "xor"):
            u = rng.random()
            if u < 0.15:
                a = rng.choice([-1, 0, 2**32 - 1, 2**64 - 1, 2**96 - 1,
                                -(2**32 - 1)])
                b = rnd(1, 40)
            else:
                a, b = rnd(1, 40), rnd(1, 40)
            cases.append((op, a, b))
        elif op == "shl":
            cases.append((op, rnd(1, 40), rng.randrange(0, 400)))
        elif op == "shr":
            a = 0 if rng.random() < 0.05 else rnd(1, 40)
            n = rng.randrange(90, 131) if rng.random() < 0.15 \
                else rng.randrange(0, 401)
            cases.append((op, a, n))
        else:  # inv
            cases.append((op, rnd(1, 40), 0))
    return cases[:CASES]


def main():
    global rng
    if len(sys.argv) < 2:
        print("usage: python rnh_fresh_diff.py <driver.exe> [seed]")
        return 2
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else DEFAULT_SEED
    rng = random.Random(seed)
    cases = gen_cases(rng)

    with tempfile.TemporaryDirectory() as tmp:
        vec_path = os.path.join(tmp, "vectors.txt")
        with open(vec_path, "w", encoding="ascii", newline="\n") as f:
            for op, a, b in cases:
                f.write("%s %d %d\n" % (op, a, b))
        proc = subprocess.run([sys.argv[1], vec_path], capture_output=True,
                              text=True, timeout=300)
        if proc.returncode != 0:
            print("driver failed rc=%d stderr=%s"
                  % (proc.returncode, proc.stderr[:400]))
            return 2
        got_lines = proc.stdout.splitlines()

    if len(got_lines) != len(cases):
        print("line count mismatch: %d got vs %d cases"
              % (len(got_lines), len(cases)))
        return 2

    mismatches = 0
    for i, ((op, a, b), got) in enumerate(zip(cases, got_lines)):
        if op == "div":
            want = str(a // b)
        elif op == "mod":
            want = str(a % b)
        elif op == "divmod":
            want = "%d %d" % (a // b, a % b)
        elif op == "pow":
            want = str(a ** b)
        elif op == "and":
            want = str(a & b)
        elif op == "or":
            want = str(a | b)
        elif op == "xor":
            want = str(a ^ b)
        elif op == "shl":
            want = str(a << b)
        elif op == "shr":
            want = str(a >> b)
        else:
            want = str(~a)
        if got.strip() != want:
            mismatches += 1
            if mismatches <= 5:
                print("MISMATCH #%d: %s %d %d\n  want %r\n  got  %r"
                      % (i + 1, op, a, b, want[:100], got[:100]))
    print("seed=%d cases=%d mismatches=%d" % (seed, len(cases), mismatches))
    return 1 if mismatches else 0


if __name__ == "__main__":
    sys.exit(main())
