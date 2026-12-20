#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""rnh_anchor_gen.py -- dev-only verifier tooling for the RN-H independent tests.

Regenerates rnh_python_anchors.h: the frozen contract anchors (sections 3.2,
4.1, 5.1, 6.2 of docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md) plus a
fixed-seed random differential corpus computed with exact CPython int
semantics. The C test executables consume the generated header as baked-in
decimal string literals; running the tests never requires Python
(contract 12.0: runtime core has zero CPython dependency).

Regeneration (from this directory):

    python rnh_anchor_gen.py

Deterministic: fixed seed, no environment input.
"""

import random
import sys
from datetime import datetime, timezone

SEED = 20261218
OUT_NAME = "rnh_python_anchors.h"

rng = random.Random(SEED)
cp_ver = sys.version.split()[0]
stamp = datetime.now(timezone.utc).strftime("%Y-%m-%d")

rows_div = []    # (a, b, q, r, comment)
rows_pow = []    # (base, exp, res, comment)
rows_bit = []    # (a, b, op 0=and 1=or 2=xor, res, comment)
rows_inv = []    # (a, res, comment)
rows_shift = []  # (a, n, op 0=shl 1=shr, res, comment)


def rnd(min_digits, max_digits):
    """Random signed integer with min_digits..max_digits decimal digits.

    The first digit is 1..9, so the value is never zero.
    """
    n = rng.randrange(min_digits, max_digits + 1)
    digits = [str(rng.randrange(1, 10))]
    digits += [str(rng.randrange(0, 10)) for _ in range(n - 1)]
    value = int("".join(digits))
    return -value if rng.random() < 0.5 else value


def add_div(a, b, comment=None):
    q = a // b
    r = a % b
    assert b != 0
    assert a == b * q + r
    assert abs(r) < abs(b)
    assert r == 0 or (r < 0) == (b < 0)
    rows_div.append((a, b, q, r, comment or f"python: {a} // {b} == {q}; {a} % {b} == {r}"))


def add_pow(base, exp, comment=None):
    assert exp >= 0
    res = base ** exp
    rows_pow.append((base, exp, res, comment or f"python: {base} ** {exp} == {res}"))


BIT_SYM = {0: "&", 1: "|", 2: "^"}


def add_bit(a, b, op, comment=None):
    res = {0: a & b, 1: a | b, 2: a ^ b}[op]
    rows_bit.append((a, b, op, res, comment or f"python: {a} {BIT_SYM[op]} {b} == {res}"))


def add_inv(a, comment=None):
    res = ~a
    rows_inv.append((a, res, comment or f"python: ~{a} == {res}"))


def add_shift(a, n, op, comment=None):
    assert n >= 0
    sym = "<<" if op == 0 else ">>"
    res = (a << n) if op == 0 else (a >> n)
    rows_shift.append((a, n, op, res, comment or f"python: {a} {sym} {n} == {res}"))


MN = -(2 ** 63)
MX = 2 ** 63 - 1
BIG_X = 123456789012345678901234567890

# ------------------------------------------------------------------
# Frozen contract anchors
# ------------------------------------------------------------------

# contract 3.2: floor div / mod sign table
for a, b in [(7, 3), (-7, 3), (7, -3), (-7, -3), (6, 3), (-6, 3),
             (3, 5), (-3, 5), (3, -5), (-3, -5)]:
    add_div(a, b, f"contract 3.2: python: {a} // {b} == {a // b}; {a} % {b} == {a % b}")
# contract 3.2: zero dividend
for b in (3, -3, 5, -5, 10 ** 20, -(10 ** 20)):
    add_div(0, b, f"contract 3.2: python: 0 // ({b}) == 0; 0 % ({b}) == 0")
# contract 3.2: INT64 trap and boundary identities
add_div(MN, -1, "contract 3.2: python: -2**63 // -1 == 2**63; -2**63 % -1 == 0")
add_div(MX, 1)
add_div(MN, 1)
add_div(MX, -1)
add_div(MN, MX)
add_div(MX, MN)
# contract 3.2: cross-limb and large anchors
add_div(2 ** 64 - 1, 2 ** 32, "contract 3.2: python: (2**64-1) // 2**32 == 2**32-1")
add_div(10 ** 40, 10 ** 20, "contract 3.2: python: 10**40 // 10**20 == 10**20")
big_a = 2 ** 130 + 12345
big_b = 2 ** 64 - 1
for sa in (1, -1):
    for sb in (1, -1):
        add_div(sa * big_a, sb * big_b,
                f"contract 3.2: python: ({sa}*2**130+{sa*12345 if sa>0 else -12345}) // ({sb}*(2**64-1)) sign combo")
mix = 123456789 * 10 ** 30 + 987654321
add_div(mix, 123456789)
add_div(-mix, 123456789)
add_div(mix, -123456789)
add_div(-mix, -123456789)
add_div(mix, 10 ** 15)
add_div(-mix, -(10 ** 15))

# contract 4.1: pow anchors
add_pow(0, 0, "contract 4.1: python: 0 ** 0 == 1")
for e in (1, 2, 7, 100, 1000):
    add_pow(0, e, f"contract 4.1: python: 0 ** {e} == 0")
for b in (1, -1, 2, -2, 10 ** 30, -(10 ** 30), MN, BIG_X, -BIG_X):
    add_pow(b, 0, f"contract 4.1: python: ({b}) ** 0 == 1")
for e in (0, 1, 5, 999):
    add_pow(1, e, f"contract 4.1: python: 1 ** {e} == 1")
for e in range(0, 9):
    add_pow(-1, e, f"contract 4.1: python: (-1) ** {e} == {(-1) ** e}")
add_pow(-1, 2 ** 64 - 1, "contract 4.1: python: (-1) ** (2**64-1) == -1 (odd)")
add_pow(-1, 2 ** 64, "contract 4.1: python: (-1) ** (2**64) == 1 (even)")
add_pow(2, 10, "contract 4.1 anchor: python: 2 ** 10 == 1024")
add_pow(-2, 10, "contract 4.1 anchor: python: (-2) ** 10 == 1024")
add_pow(-2, 101, "contract 4.1 anchor: python: (-2) ** 101 == -(2**101)")
add_pow(3, 50, "contract 4.1 anchor: python: 3 ** 50")
add_pow(10, 30, "contract 4.1 anchor: python: 10 ** 30")
add_pow(2, 1000, "contract 4.1 anchor: python: 2 ** 1000 (302 decimal digits)")
add_pow(7, 200, "contract 4.1 anchor: python: 7 ** 200")
add_pow(123456789, 3, "contract 4.1 anchor: python: 123456789 ** 3")

# contract 5.1: bitwise anchors
add_bit(5, 3, 0, "contract 5.1: python: 5 & 3 == 1")
add_bit(5, 3, 1, "contract 5.1: python: 5 | 3 == 7")
add_bit(5, 3, 2, "contract 5.1: python: 5 ^ 3 == 6")
add_bit(2 ** 128 - 1, 0xFFFF, 0, "contract 5.1: python: (2**128-1) & 0xFFFF == 0xFFFF")
add_bit(2 ** 32 - 1, 2 ** 32 - 1, 2, "contract 5.1: python: (2**32-1) ^ (2**32-1) == 0")
add_bit(-5, -3, 0, "contract 5.1: python: -5 & -3 == -7")
add_bit(-5, -3, 1, "contract 5.1: python: -5 | -3 == -1")
add_bit(-5, -3, 2, "contract 5.1: python: -5 ^ -3 == 6")
add_bit(-5, 3, 0, "contract 5.1: python: -5 & 3 == 3")
add_bit(-5, 3, 1, "contract 5.1: python: -5 | 3 == -5")
add_bit(-5, 3, 2, "contract 5.1: python: -5 ^ 3 == -8")
add_bit(-4, 3, 0, "contract 5.1: python: -4 & 3 == 0")
add_bit(-4, 7, 0, "contract 5.1: python: -4 & 7 == 4")
add_bit(-4, 3, 1, "contract 5.1: python: -4 | 3 == -1")
add_bit(-1, BIG_X, 0, "contract 5.1: python: -1 & x == x")
add_bit(-1, BIG_X, 1, "contract 5.1: python: -1 | x == -1")
add_bit(-1, BIG_X, 2, "contract 5.1: python: -1 ^ x == ~x")
add_bit(-1, 98765432109876543210987654321, 0)
add_bit(-1, -(2 ** 64 - 1), 0)
add_bit(-1, 2 ** 96 - 1, 0)
for a in (0, 1, -1, 5, -6, 2 ** 100, -(2 ** 100), BIG_X):
    add_inv(a, f"contract 5.1: python: ~{a} == {~a}")

# contract 6.2: shift anchors
DB = 0xDEADBEEF
add_shift(1, 10, 0, "contract 6.2: python: 1 << 10 == 1024")
add_shift(3, 4, 0, "contract 6.2: python: 3 << 4 == 48")
add_shift(-3, 4, 0, "contract 6.2: python: -3 << 4 == -48")
add_shift(DB, 32, 0, f"contract 6.2: python: {DB} << 32 (whole-limb up)")
add_shift(DB, 64, 0, f"contract 6.2: python: {DB} << 64 (two limbs up)")
add_shift(DB, 96, 0, f"contract 6.2: python: {DB} << 96 (three limbs up)")
add_shift(-DB, 32, 0, "contract 6.2: python: -{0} << 32 (sign kept)".format(DB))
add_shift(0, 0, 0, "contract 6.2: python: 0 << 0 == 0")
add_shift(0, 10 ** 6, 0, "contract 6.2: python: 0 << 10**6 == 0 (unconditional)")
add_shift(7, 1, 1, "contract 6.2: python: 7 >> 1 == 3")
add_shift(-7, 1, 1, "contract 6.2: python: -7 >> 1 == -4 (floor)")
add_shift(6, 1, 1, "contract 6.2: python: 6 >> 1 == 3")
add_shift(-6, 1, 1, "contract 6.2: python: -6 >> 1 == -3")
add_shift(-(2 ** 64), 32, 1, "contract 6.2: python: -2**64 >> 32 == -2**32")
add_shift(7, 100, 1, "contract 6.2: python: 7 >> 100 == 0 (n >= bitlen)")
add_shift(-7, 100, 1, "contract 6.2: python: -7 >> 100 == -1 (n >= bitlen)")
add_shift(DB, 32, 1, f"contract 6.2: python: {DB} >> 32 == 0 (whole-limb down)")
add_shift(BIG_X, 32, 1)
add_shift(BIG_X, 64, 1)
add_shift(BIG_X, 0, 0, "contract 6.2: python: x << 0 == x")
add_shift(BIG_X, 0, 1, "contract 6.2: python: x >> 0 == x")
for k in (0, 1, 31, 32, 33, 100, 1000):
    add_shift(-1, k, 1, f"contract 6.2: python: -1 >> {k} == -1")
add_shift(0, 10 ** 6, 1, "contract 6.2: python: 0 >> 10**6 == 0")

# ------------------------------------------------------------------
# Fixed-seed random differential corpus
# ------------------------------------------------------------------

# div/mod: 700 random rows
for _ in range(700):
    u = rng.random()
    if u < 0.04:
        a, b = 0, rnd(1, 12)
    elif u < 0.10:
        a, b = rnd(1, 40), rng.choice([-1, 1])
    elif u < 0.16:
        b = rnd(1, 9)
        k = rng.randrange(1, 10 ** rng.randrange(1, 13))
        a = b * k                       # exact division, r == 0
    elif u < 0.24:
        base = rng.choice([MN, MX, MN + 1, MX - 1, 2 ** 63, MN - 1, MX + 1])
        a = base + rng.randrange(-100, 101)
        b = rnd(1, 9)
    elif u < 0.34:
        a, b = rnd(30, 45), rnd(30, 45)  # similar magnitudes
    else:
        a, b = rnd(1, 40), rnd(1, 18)
    add_div(a, b)

# pow: 400 random rows
for _ in range(400):
    u = rng.random()
    if u < 0.08:
        base = rng.randrange(-12, 13)
    elif u < 0.30:
        base = rng.choice([-2, 2, -3, 3, -7, 7, -10, 10])
        cap = {2: 1000, 3: 400, 7: 200, 10: 120}[abs(base)]
        add_pow(base, rng.randrange(0, cap + 1))
        continue
    else:
        base = rnd(1, 10)
    add_pow(base, rng.randrange(0, 61))

# bits: 550 random binary + 60 width-mismatch + 120 random inv
for _ in range(550):
    a, b = rnd(1, 30), rnd(1, 30)
    add_bit(a, b, rng.randrange(0, 3))
WIDE = [-1, 0, 2 ** 32 - 1, 2 ** 64 - 1, 2 ** 96 - 1, -(2 ** 32 - 1)]
for _ in range(60):
    a = rng.choice(WIDE)
    add_bit(a, rnd(1, 40), rng.randrange(0, 3))
for _ in range(120):
    add_inv(rnd(1, 30))

# shift: 450 random rows
for _ in range(450):
    u = rng.random()
    if u < 0.03:
        a = 0
    elif u < 0.08:
        a = rng.choice([-1, 1])
    else:
        a = rnd(1, 30)
    if rng.random() < 0.15:
        n = rng.randrange(90, 131)      # often >= bitlen(a): shr -> 0 / -1
    else:
        n = rng.randrange(0, 401)
    add_shift(a, n, rng.randrange(0, 2))

# ------------------------------------------------------------------
# Emission
# ------------------------------------------------------------------

def cstr(x):
    return '"' + str(x) + '"'


def emit_div(f):
    f.write("/* Frozen 3.2 anchors + random differential corpus. */\n")
    f.write("static const RnhPyDiv RNH_PY_DIV[] = {\n")
    for a, b, q, r, c in rows_div:
        f.write("    { %s, %s, %s, %s }, /* %s */\n" % (cstr(a), cstr(b), cstr(q), cstr(r), c))
    f.write("};\n#define RNH_PY_DIV_LEN (sizeof(RNH_PY_DIV) / sizeof(RNH_PY_DIV[0]))\n\n")


def emit_pow(f):
    f.write("/* Frozen 4.1 anchors + random differential corpus. */\n")
    f.write("static const RnhPyPow RNH_PY_POW[] = {\n")
    for base, exp, res, c in rows_pow:
        f.write("    { %s, %s, %s }, /* %s */\n" % (cstr(base), cstr(exp), cstr(res), c))
    f.write("};\n#define RNH_PY_POW_LEN (sizeof(RNH_PY_POW) / sizeof(RNH_PY_POW[0]))\n\n")


def emit_bits(f):
    f.write("/* Frozen 5.1 anchors + random differential corpus. op: 0=and 1=or 2=xor. */\n")
    f.write("static const RnhPyBit RNH_PY_BIT[] = {\n")
    for a, b, op, res, c in rows_bit:
        f.write("    { %s, %s, %d, %s }, /* %s */\n" % (cstr(a), cstr(b), op, cstr(res), c))
    f.write("};\n#define RNH_PY_BIT_LEN (sizeof(RNH_PY_BIT) / sizeof(RNH_PY_BIT[0]))\n\n")
    f.write("/* Frozen inv anchors + random corpus: res == ~a. */\n")
    f.write("static const RnhPyInv RNH_PY_INV[] = {\n")
    for a, res, c in rows_inv:
        f.write("    { %s, %s }, /* %s */\n" % (cstr(a), cstr(res), c))
    f.write("};\n#define RNH_PY_INV_LEN (sizeof(RNH_PY_INV) / sizeof(RNH_PY_INV[0]))\n\n")


def emit_shift(f):
    f.write("/* Frozen 6.2 anchors + random differential corpus. op: 0=shl 1=shr. */\n")
    f.write("static const RnhPyShift RNH_PY_SHIFT[] = {\n")
    for a, n, op, res, c in rows_shift:
        f.write("    { %s, %s, %d, %s }, /* %s */\n" % (cstr(a), cstr(n), op, cstr(res), c))
    f.write("};\n#define RNH_PY_SHIFT_LEN (sizeof(RNH_PY_SHIFT) / sizeof(RNH_PY_SHIFT[0]))\n")


with open(OUT_NAME, "w", encoding="ascii", newline="\n") as f:
    f.write("""/* rnh_python_anchors.h -- GENERATED FILE, DO NOT EDIT BY HAND.
 *
 * Generated by rnh_anchor_gen.py (dev-only verifier tooling) with
 * CPython %s on %s UTC; random seed %d.
 *
 * Contents: the frozen RN-H contract anchors (sections 3.2/4.1/5.1/6.2 of
 * docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md) and a fixed-seed random
 * differential corpus computed with exact CPython int semantics. Each row
 * carries the Python expression in a comment. The independent test
 * executables bake these expectations in as decimal string literals and run
 * without Python (contract 12.0).
 *
 * Counts: div=%d pow=%d bit=%d inv=%d shift=%d (total %d rows).
 */
#ifndef RNH_PYTHON_ANCHORS_H
#define RNH_PYTHON_ANCHORS_H

typedef struct RnhPyDiv   { const char* a; const char* b; const char* q; const char* r; } RnhPyDiv;
typedef struct RnhPyPow   { const char* base; const char* exp; const char* res; } RnhPyPow;
typedef struct RnhPyBit   { const char* a; const char* b; int op; const char* res; } RnhPyBit;
typedef struct RnhPyInv   { const char* a; const char* res; } RnhPyInv;
typedef struct RnhPyShift { const char* a; const char* n; int op; const char* res; } RnhPyShift;

""" % (cp_ver, stamp, SEED, len(rows_div), len(rows_pow), len(rows_bit),
       len(rows_inv), len(rows_shift),
       len(rows_div) + len(rows_pow) + len(rows_bit) + len(rows_inv) + len(rows_shift)))
    emit_div(f)
    emit_pow(f)
    emit_bits(f)
    emit_shift(f)
    f.write("#endif /* RNH_PYTHON_ANCHORS_H */\n")

print("wrote %s" % OUT_NAME)
print("CPython %s, seed %d, UTC %s" % (cp_ver, SEED, stamp))
print("rows: div=%d pow=%d bit=%d inv=%d shift=%d total=%d"
      % (len(rows_div), len(rows_pow), len(rows_bit), len(rows_inv),
         len(rows_shift),
         len(rows_div) + len(rows_pow) + len(rows_bit) + len(rows_inv) + len(rows_shift)))
