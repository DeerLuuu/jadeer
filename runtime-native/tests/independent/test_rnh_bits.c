/* Independent RN-H verification: bitwise and/or/xor/inv over the infinite
 * two's-complement representations.
 *
 * Contract: docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md (frozen
 * round 1). Criteria covered here: RN-H-P-08 (non-negative anchors, zero
 * results canonical), RN-H-P-09 (negative anchor table, sign rules),
 * RN-H-P-10 (inv anchors, inv == -x-1), RN-H-P-11 (identity bundle of
 * contract 5.2 on >= 1000 random all-sign groups), RN-H-P-12 (width
 * independence / sign extension, no truncation).
 *
 * Anchor strategy (contract 12.0): the frozen 5.1 tables are asserted
 * inline with python: comments; the CPython-generated corpus in
 * rnh_python_anchors.h (rnh_anchor_gen.py, CPython 3.11.9, seed 20261218)
 * adds 630 and/or/xor rows and 128 inv rows checked byte-exactly via
 * to_str. Tests never run Python.
 *
 * Public API only, plus the frozen internal layout (contract 2.1) for
 * canonical-form white-box assertions. */
#include "rnh_check.h"

static void check_bit_result(JState* s, JValue r, const char* expected) {
    rnh_check_value_str(s, r, expected);
}

/* RN-H-P-08/09: frozen contract 5.1 anchors inline, then the full
 * CPython-generated and/or/xor corpus. */
static void test_frozen_anchors_and_differential(void) {
    static const struct {
        const char* a;
        const char* b;
        const char* r;
        int op;                       /* 0 = and, 1 = or, 2 = xor */
    } t[] = {
        { "5",  "3",  "1",  0 },      /* python: 5 & 3 == 1 */
        { "5",  "3",  "7",  1 },      /* python: 5 | 3 == 7 */
        { "5",  "3",  "6",  2 },      /* python: 5 ^ 3 == 6 */
        /* python: (2**128-1) & 0xFFFF == 0xFFFF */
        { "340282366920938463463374607431768211455", "65535", "65535", 0 },
        { "4294967295", "4294967295", "0", 2 },   /* python: (2^32-1)^(2^32-1) */
        { "-5", "-3", "-7", 0 },      /* python: -5 & -3 == -7 */
        { "-5", "-3", "-1", 1 },      /* python: -5 | -3 == -1 */
        { "-5", "-3", "6",  2 },      /* python: -5 ^ -3 == 6 */
        { "-5", "3",  "3",  0 },      /* python: -5 & 3 == 3 */
        { "-5", "3",  "-5", 1 },      /* python: -5 | 3 == -5 */
        { "-5", "3",  "-8", 2 },      /* python: -5 ^ 3 == -8 */
        { "-4", "3",  "0",  0 },      /* python: -4 & 3 == 0 */
        { "-4", "7",  "4",  0 },      /* python: -4 & 7 == 4 */
        { "-4", "3",  "-1", 1 },      /* python: -4 | 3 == -1 */
    };
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);

    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        JValue a = rnh_parse(s, t[i].a);
        JValue b = rnh_parse(s, t[i].b);
        JValue r;
        j_root_push(s, &a);
        j_root_push(s, &b);
        switch (t[i].op) {
        case 0: r = j_bigint_and(s, a, b); break;
        case 1: r = j_bigint_or(s, a, b); break;
        default: r = j_bigint_xor(s, a, b); break;
        }
        j_root_push(s, &r);
        check_bit_result(s, r, t[i].r);
        rnh_check_fresh(r, a, b);
        if (strcmp(t[i].r, "0") == 0) {
            const JBigInt* ri = (const JBigInt*)r.as.ptr;
            CHECK_C(ri->sign == 0 && ri->nlimbs == 1 &&
                    ri->limbs[0] == 0);          /* canonical zero result */
        }
        /* sign rules (contract 5.1) on every anchor row */
        CHECK_C((rnh_sign_of(r) < 0) ==
                ((t[i].op == 0 && rnh_sign_of(a) < 0 && rnh_sign_of(b) < 0) ||
                 (t[i].op == 1 && (rnh_sign_of(a) < 0 || rnh_sign_of(b) < 0)) ||
                 (t[i].op == 2 && (rnh_sign_of(a) < 0) != (rnh_sign_of(b) < 0))));
        j_root_restore(s, mark);
    }

    for (i = 0; i < RNH_PY_BIT_LEN; i++) {
        const RnhPyBit* row = &RNH_PY_BIT[i];
        JValue a = rnh_parse(s, row->a);
        JValue b = rnh_parse(s, row->b);
        JValue r;
        j_root_push(s, &a);
        j_root_push(s, &b);
        switch (row->op) {
        case 0: r = j_bigint_and(s, a, b); break;
        case 1: r = j_bigint_or(s, a, b); break;
        default: r = j_bigint_xor(s, a, b); break;
        }
        j_root_push(s, &r);
        check_bit_result(s, r, row->res);
        rnh_check_fresh(r, a, b);
        /* universal sign rules (contract 5.1) */
        CHECK_C((rnh_sign_of(r) < 0) ==
                ((row->op == 0 && rnh_sign_of(a) < 0 && rnh_sign_of(b) < 0) ||
                 (row->op == 1 && (rnh_sign_of(a) < 0 || rnh_sign_of(b) < 0)) ||
                 (row->op == 2 && (rnh_sign_of(a) < 0) != (rnh_sign_of(b) < 0))));
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-10: inv anchors and inv == -x - 1 cross-checked against the RN-A
 * add/sub primitives (contract 12.0.3); inv(inv(x)) == x; full CPython
 * inv corpus. */
static void test_inv(void) {
    static const struct { const char* x; const char* r; } t[] = {
        { "0",  "-1" },   /* python: ~0 == -1 */
        { "1",  "-2" },   /* python: ~1 == -2 */
        { "-1", "0"  },   /* python: ~-1 == 0 */
        { "5",  "-6" },   /* python: ~5 == -6 */
        { "-6", "5"  },   /* python: ~-6 == 5 */
    };
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);

    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        JValue x = rnh_parse(s, t[i].x);
        JValue r;
        j_root_push(s, &x);
        r = j_bigint_inv(s, x);
        j_root_push(s, &r);
        check_bit_result(s, r, t[i].r);
        rnh_check_fresh(r, x, x);
        j_root_restore(s, mark);
    }

    /* CPython inv corpus + inv(inv(x)) == x + inv(x) == -(x + 1). */
    for (i = 0; i < RNH_PY_INV_LEN; i++) {
        const RnhPyInv* row = &RNH_PY_INV[i];
        JValue x = rnh_parse(s, row->a);
        JValue r, r2, x1, neg, zero;
        size_t imark;
        j_root_push(s, &x);
        imark = j_root_mark(s);
        r = j_bigint_inv(s, x);
        j_root_push(s, &r);
        check_bit_result(s, r, row->res);
        r2 = j_bigint_inv(s, r);
        j_root_push(s, &r2);
        CHECK_C(j_bigint_cmp(s, r2, x) == 0);       /* inv(inv(x)) == x */
        zero = rnh_from_i64(s, 0);
        j_root_push(s, &zero);
        x1 = j_bigint_add(s, x, rnh_from_i64(s, 1));
        j_root_push(s, &x1);
        neg = j_bigint_sub(s, zero, x1);
        j_root_push(s, &neg);
        CHECK_C(j_bigint_cmp(s, r, neg) == 0);      /* inv(x) == -x-1 */
        j_root_restore(s, imark);
        j_root_restore(s, mark);
    }

    /* inv on wide values built by shifting (cross-layer operand shape). */
    {
        static const int64_t ks[] = { 31, 32, 63, 64, 96 };
        for (i = 0; i < sizeof ks / sizeof ks[0]; i++) {
            JValue one = rnh_from_i64(s, 1);
            JValue kk = rnh_from_i64(s, ks[i]);
            JValue x, r;
            j_root_push(s, &one);
            j_root_push(s, &kk);
            CHECK_RESULT(j_bigint_shl(s, one, kk, &x), JR_OK);  /* 2^k */
            j_root_push(s, &x);
            r = j_bigint_inv(s, x);
            j_root_push(s, &r);
            CHECK_C(rnh_sign_of(r) < 0);
            j_root_restore(s, mark);
        }
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-11: the contract 5.2 identity bundle on 1000 fixed-seed random
 * all-sign groups (decimals 1..30 digits) plus specials 0 / +-1 / +-2^k+-1
 * / near-INT64 / 128-bit values; algebraic cross-checks with add/sub/mul
 * double as the implementation cross-reference (contract 12.0.2/3). */
static void test_identity_properties(void) {
    JState* s = j_rt_new();
    size_t mark;
    uint64_t st = UINT64_C(0xDEADC0DEBA5EBA) ^ UINT64_C(20261218);
    char abuf[80];
    char bbuf[80];
    int iter;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    for (iter = 0; iter < 1000; iter++) {
        JValue x, y, z, zero, mone, andr, orr, xorv, t1, t2;
        size_t imark;
        switch (rnh_prng_below(&st, 8)) {
        case 0: x = rnh_from_i64(s, 0); break;
        case 1: x = rnh_from_i64(s, 1); break;
        case 2: x = rnh_from_i64(s, -1); break;
        case 3: x = rnh_from_i64(s, INT64_MAX); break;
        case 4: x = rnh_from_i64(s, INT64_MIN); break;
        case 5: {
            /* +-2^63 .. +-2^96, sometimes +-1 */
            JValue one = rnh_from_i64(s, 1);
            JValue kk = rnh_from_i64(s, 63 + (int64_t)rnh_prng_below(&st, 34));
            JValue sh;
            j_root_push(s, &one);
            j_root_push(s, &kk);
            CHECK_RESULT(j_bigint_shl(s, one, kk, &sh), JR_OK);
            j_root_push(s, &sh);
            if (rnh_prng_below(&st, 3) == 0) {
                JValue d = rnh_from_i64(s, 1);
                j_root_push(s, &d);
                x = j_bigint_sub(s, sh, d);        /* 2^k - 1 */
            } else if (rnh_prng_below(&st, 2)) {
                x = j_bigint_sub(s, rnh_from_i64(s, 0), sh);  /* -2^k */
            } else {
                x = sh;
            }
            break;
        }
        case 6: {
            /* 2^128 - 1 and its negation */
            JValue big = rnh_parse(s, "340282366920938463463374607431768211455");
            j_root_push(s, &big);
            x = rnh_prng_below(&st, 2) ? big
                                       : j_bigint_sub(s, rnh_from_i64(s, 0), big);
            break;
        }
        default:
            rnh_rand_decimal(&st, abuf, 30, true);
            x = rnh_parse(s, abuf);
            break;
        }
        switch (rnh_prng_below(&st, 6)) {
        case 0: y = rnh_from_i64(s, 0); break;
        case 1: y = rnh_from_i64(s, 1); break;
        case 2: y = rnh_from_i64(s, -1); break;
        case 3: y = rnh_from_i64(s, INT64_MIN); break;
        default:
            rnh_rand_decimal(&st, bbuf, 30, true);
            y = rnh_parse(s, bbuf);
            break;
        }
        {
            rnh_rand_decimal(&st, bbuf, 24, true);
            z = rnh_parse(s, bbuf);
        }
        j_root_push(s, &x);
        j_root_push(s, &y);
        j_root_push(s, &z);
        imark = j_root_mark(s);
        zero = rnh_from_i64(s, 0);
        mone = rnh_from_i64(s, -1);
        j_root_push(s, &zero);
        j_root_push(s, &mone);

        /* idempotent / self-inverse */
        andr = j_bigint_and(s, x, x);
        j_root_push(s, &andr);
        CHECK_C(j_bigint_cmp(s, andr, x) == 0);            /* x&x == x */
        orr = j_bigint_or(s, x, x);
        j_root_push(s, &orr);
        CHECK_C(j_bigint_cmp(s, orr, x) == 0);             /* x|x == x */
        xorv = j_bigint_xor(s, x, x);
        j_root_push(s, &xorv);
        rnh_check_value_str(s, xorv, "0");                 /* x^x == 0 */
        t1 = j_bigint_inv(s, x);
        j_root_push(s, &t1);
        t2 = j_bigint_inv(s, t1);
        j_root_push(s, &t2);
        CHECK_C(j_bigint_cmp(s, t2, x) == 0);              /* inv(inv(x)) */

        /* identity / absorption */
        rnh_check_value_str(s, j_bigint_and(s, x, zero), "0");   /* x&0 */
        t1 = j_bigint_or(s, x, zero);
        j_root_push(s, &t1);
        CHECK_C(j_bigint_cmp(s, t1, x) == 0);                    /* x|0 */
        t1 = j_bigint_xor(s, x, zero);
        j_root_push(s, &t1);
        CHECK_C(j_bigint_cmp(s, t1, x) == 0);                    /* x^0 */
        t1 = j_bigint_and(s, x, mone);
        j_root_push(s, &t1);
        CHECK_C(j_bigint_cmp(s, t1, x) == 0);                    /* x&-1 */
        t1 = j_bigint_or(s, x, mone);
        j_root_push(s, &t1);
        CHECK_C(j_bigint_cmp(s, t1, mone) == 0);                 /* x|-1 */
        t1 = j_bigint_xor(s, x, mone);
        j_root_push(s, &t1);
        t2 = j_bigint_inv(s, x);
        j_root_push(s, &t2);
        CHECK_C(j_bigint_cmp(s, t1, t2) == 0);                   /* x^-1 */

        /* De Morgan (contract 5.2) */
        {
            JValue ix = j_bigint_inv(s, x);
            JValue iy = j_bigint_inv(s, y);
            JValue ixy, ior, ia;
            j_root_push(s, &ix);
            j_root_push(s, &iy);
            imark = j_root_mark(s);
            ixy = j_bigint_and(s, ix, iy);
            j_root_push(s, &ixy);
            t1 = j_bigint_inv(s, ixy);
            j_root_push(s, &t1);
            t2 = j_bigint_or(s, x, y);
            j_root_push(s, &t2);
            CHECK_C(j_bigint_cmp(s, t1, t2) == 0);  /* x|y == inv(inv(x)&inv(y)) */
            ior = j_bigint_or(s, ix, iy);
            j_root_push(s, &ior);
            t1 = j_bigint_inv(s, ior);
            j_root_push(s, &t1);
            t2 = j_bigint_and(s, x, y);
            j_root_push(s, &t2);
            CHECK_C(j_bigint_cmp(s, t1, t2) == 0);  /* x&y == inv(inv(x)|inv(y)) */
            t1 = j_bigint_inv(s, t2);
            j_root_push(s, &t1);
            t2 = j_bigint_or(s, ix, iy);
            CHECK_C(j_bigint_cmp(s, t1, t2) == 0);  /* inv(x&y) == inv(x)|inv(y) */
            ia = j_bigint_and(s, x, y);
            j_root_push(s, &ia);
            t1 = j_bigint_inv(s, ia);
            j_root_push(s, &t1);
            t2 = j_bigint_or(s, ix, iy);
            CHECK_C(j_bigint_cmp(s, t1, t2) == 0);  /* inv(x|y) == inv(x)&inv(y) */
            j_root_restore(s, imark);
        }

        /* xor group */
        {
            JValue xry = j_bigint_xor(s, x, y);
            JValue back, comm, assoc_l, assoc_r;
            j_root_push(s, &xry);
            imark = j_root_mark(s);
            back = j_bigint_xor(s, xry, y);
            j_root_push(s, &back);
            CHECK_C(j_bigint_cmp(s, back, x) == 0);      /* (x^y)^y == x */
            comm = j_bigint_xor(s, y, x);
            j_root_push(s, &comm);
            CHECK_C(j_bigint_cmp(s, comm, xry) == 0);    /* commutative */
            assoc_l = j_bigint_xor(s, j_bigint_xor(s, x, y), z);
            j_root_push(s, &assoc_l);
            assoc_r = j_bigint_xor(s, x, j_bigint_xor(s, y, z));
            j_root_push(s, &assoc_r);
            CHECK_C(j_bigint_cmp(s, assoc_l, assoc_r) == 0);  /* associative */
            {
                JValue o = j_bigint_or(s, x, y);
                JValue a = j_bigint_and(s, x, y);
                JValue ia;
                j_root_push(s, &o);
                j_root_push(s, &a);
                ia = j_bigint_inv(s, a);
                j_root_push(s, &ia);
                t1 = j_bigint_and(s, o, ia);
                j_root_push(s, &t1);
                CHECK_C(j_bigint_cmp(s, t1, xry) == 0);  /* x^y==(x|y)&~(x&y) */
            }
            t1 = j_bigint_xor(s, j_bigint_inv(s, x), y);
            j_root_push(s, &t1);
            t2 = j_bigint_inv(s, xry);
            j_root_push(s, &t2);
            CHECK_C(j_bigint_cmp(s, t1, t2) == 0);       /* inv(x)^y == inv(x^y) */
            j_root_restore(s, imark);
        }

        /* arithmetic crossover: x+y == (x^y) + 2*(x&y);
         * x-y == (x^y) - 2*(inv(x)&y) (contract 5.2, all signs). */
        {
            JValue xry = j_bigint_xor(s, x, y);
            JValue xay = j_bigint_and(s, x, y);
            JValue two_ay, sum, ix, ixay, two_iy, diff;
            JValue xpy, xmy;
            j_root_push(s, &xry);
            j_root_push(s, &xay);
            imark = j_root_mark(s);
            two_ay = j_bigint_add(s, xay, xay);
            j_root_push(s, &two_ay);
            sum = j_bigint_add(s, xry, two_ay);
            j_root_push(s, &sum);
            xpy = j_bigint_add(s, x, y);
            j_root_push(s, &xpy);
            CHECK_C(j_bigint_cmp(s, sum, xpy) == 0);
            ix = j_bigint_inv(s, x);
            j_root_push(s, &ix);
            ixay = j_bigint_and(s, ix, y);
            j_root_push(s, &ixay);
            two_iy = j_bigint_add(s, ixay, ixay);
            j_root_push(s, &two_iy);
            diff = j_bigint_sub(s, xry, two_iy);
            j_root_push(s, &diff);
            xmy = j_bigint_sub(s, x, y);
            j_root_push(s, &xmy);
            CHECK_C(j_bigint_cmp(s, diff, xmy) == 0);
            j_root_restore(s, imark);
        }

        j_root_restore(s, imark);     /* drop zero/mone/x/y/z specials */
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-12: width independence and sign extension: -1 & x == x for 1..6
 * limb operands; -4&3 == 0, -4&7 == 4, -4|3 == -1; different limb counts
 * are aligned by sign extension, never truncated. */
static void test_width_independence(void) {
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    /* Build 2^k - 1 operands directly by shifting to avoid any doubt about
     * literal transcription; the decimal anchor literals stay in the corpus. */
    {
        static const int64_t ks[] = { 32, 64, 96, 128, 160, 191 };
        for (i = 0; i < sizeof ks / sizeof ks[0]; i++) {
            JValue one = rnh_from_i64(s, 1);
            JValue kk = rnh_from_i64(s, ks[i]);
            JValue sh, x, r;
            j_root_push(s, &one);
            j_root_push(s, &kk);
            CHECK_RESULT(j_bigint_shl(s, one, kk, &sh), JR_OK);   /* 2^k */
            j_root_push(s, &sh);
            x = j_bigint_sub(s, sh, rnh_from_i64(s, 1));          /* 2^k - 1 */
            j_root_push(s, &x);
            r = j_bigint_and(s, rnh_from_i64(s, -1), x);
            j_root_push(s, &r);
            CHECK_C(j_bigint_cmp(s, r, x) == 0);      /* python: -1 & x == x */
            CHECK_C(rnh_sign_of(r) >= 0);
            /* or with 0 keeps the wide value; xor with itself is zero */
            r = j_bigint_or(s, rnh_from_i64(s, 0), x);
            j_root_push(s, &r);
            CHECK_C(j_bigint_cmp(s, r, x) == 0);
            r = j_bigint_xor(s, x, x);
            j_root_push(s, &r);
            rnh_check_value_str(s, r, "0");
            /* python: -4 & (2^k - 1) == 2^k - 4 (the mask keeps the low
             * bits; computed via sub and compared, no hand-transcription) */
            {
                JValue m4 = rnh_from_i64(s, -4);
                JValue four = rnh_from_i64(s, 4);
                JValue expect, a;
                j_root_push(s, &m4);
                j_root_push(s, &four);
                expect = j_bigint_sub(s, sh, four);   /* 2^k - 4 */
                j_root_push(s, &expect);
                a = j_bigint_and(s, m4, x);
                j_root_push(s, &a);
                rnh_check_fresh(a, m4, x);
                CHECK_C(j_bigint_cmp(s, a, expect) == 0);
                CHECK_C(j_bigint_cmp(s, a, j_bigint_and(s, x, m4)) == 0);
            }
            j_root_restore(s, mark);
        }
    }
    /* Frozen narrow negative anchors on wide-positive partners. */
    {
        JValue m4 = rnh_from_i64(s, -4);
        JValue m1 = rnh_from_i64(s, -1);
        JValue p3 = rnh_from_i64(s, 3);
        JValue p7 = rnh_from_i64(s, 7);
        JValue wide = rnh_parse(s, "18446744073709551615");   /* 2^64 - 1 */
        JValue r;
        j_root_push(s, &m4);
        j_root_push(s, &m1);
        j_root_push(s, &p3);
        j_root_push(s, &p7);
        j_root_push(s, &wide);
        r = j_bigint_and(s, m4, p3);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "0");           /* python: -4 & 3 == 0 */
        r = j_bigint_and(s, m4, p7);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "4");           /* python: -4 & 7 == 4 */
        r = j_bigint_or(s, m4, p3);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "-1");          /* python: -4 | 3 == -1 */
        r = j_bigint_and(s, m1, wide);
        j_root_push(s, &r);
        CHECK_C(j_bigint_cmp(s, r, wide) == 0);   /* python: -1 & x == x */
        r = j_bigint_or(s, m1, wide);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "-1");          /* python: -1 | x == -1 */
        r = j_bigint_xor(s, m1, wide);
        j_root_push(s, &r);
        CHECK_C(j_bigint_cmp(s, r, j_bigint_inv(s, wide)) == 0);
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

int main(void) {
    rnh_quiet_abort();
    test_frozen_anchors_and_differential();
    test_inv();
    test_identity_properties();
    test_width_independence();
    return rnh_report("test_rnh_bits");
}
