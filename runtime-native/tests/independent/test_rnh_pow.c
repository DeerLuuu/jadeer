/* Independent RN-H verification: integer power.
 *
 * Contract: docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md (frozen
 * round 1). Criteria covered here: RN-H-P-05 (0**0 == 1, 0**n == 0,
 * x**0 == 1, 1**n, (-1)**n parity), RN-H-P-06 (frozen anchors and sign
 * rule), RN-H-P-07 (mul-chain cross-check and power identities), RN-H-N-02
 * (negative exponent -> JR_ERR_BAD_VALUE, zero side effects), RN-H-N-03
 * (frozen a-priori pre-check -> JR_ERR_RANGE, zero allocation; exp == 0
 * always succeeds regardless of base size).
 *
 * Anchor strategy (contract 12.0): short frozen anchors asserted inline
 * with python: comments; long anchors (2**1000, 7**200, ...) and a 438-row
 * CPython-generated corpus live in rnh_python_anchors.h (rnh_anchor_gen.py,
 * CPython 3.11.9, seed 20261218) and are checked byte-exactly via to_str.
 *
 * Public API only, plus the frozen internal layout (contract 2.1) for
 * canonical-form white-box assertions. */
#include "rnh_check.h"

/* RN-H-P-05: special bases and exponents (contract 4.1 steps 1-4 of the
 * frozen decision order). */
static void test_special_bases(void) {
    static const char* bases_x0[] = {
        "0", "1", "-1", "2", "-2", "7", "-7",
        "1000000000000000000000000000000",              /* 10^30 */
        "-1000000000000000000000000000000",
        "-9223372036854775808",                          /* INT64_MIN */
        "123456789012345678901234567890123456789",
        "-123456789012345678901234567890123456789",
    };
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);

    /* 0**0 == 1 (CPython semantics, frozen; succeeds unconditionally). */
    {
        JValue zero = rnh_from_i64(s, 0);
        j_root_push(s, &zero);
        JValue zero2 = rnh_from_i64(s, 0);
        JValue r;
        j_root_push(s, &zero2);
        CHECK_RESULT(j_bigint_pow(s, zero, zero2, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "1");
        rnh_check_fresh(r, zero, zero2);
        j_root_restore(s, mark);
    }
    /* 0**n == 0 for n >= 1. */
    {
        static const char* exps[] = { "1", "2", "7", "100", "1000" };
        for (i = 0; i < sizeof exps / sizeof exps[0]; i++) {
            JValue zero = rnh_from_i64(s, 0);
            j_root_push(s, &zero);
            JValue e = rnh_parse(s, exps[i]);
            JValue r;
            j_root_push(s, &e);
            CHECK_RESULT(j_bigint_pow(s, zero, e, &r), JR_OK);
            j_root_push(s, &r);
            rnh_check_value_str(s, r, "0");   /* python: 0 ** n == 0 */
            j_root_restore(s, mark);
        }
    }
    /* x**0 == 1 for every base (contract 4.1 step 2, before all limits). */
    for (i = 0; i < sizeof bases_x0 / sizeof bases_x0[0]; i++) {
        JValue b = rnh_parse(s, bases_x0[i]);
        j_root_push(s, &b);
        JValue zero = rnh_from_i64(s, 0);
        JValue r;
        j_root_push(s, &zero);
        CHECK_RESULT(j_bigint_pow(s, b, zero, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "1");       /* python: x ** 0 == 1 */
        j_root_restore(s, mark);
    }
    /* 1**n == 1; (-1)**n parity including astronomically large exponents. */
    {
        static const char* ones_exp[] = { "0", "1", "5", "999",
                                          "18446744073709551616" };  /* 2^64 */
        for (i = 0; i < sizeof ones_exp / sizeof ones_exp[0]; i++) {
            JValue one = rnh_from_i64(s, 1);
            j_root_push(s, &one);
            JValue e = rnh_parse(s, ones_exp[i]);
            JValue r;
            j_root_push(s, &e);
            CHECK_RESULT(j_bigint_pow(s, one, e, &r), JR_OK);
            j_root_push(s, &r);
            rnh_check_value_str(s, r, "1");   /* python: 1 ** n == 1 */
            j_root_restore(s, mark);
        }
        for (i = 0; i < 9; i++) {
            JValue mone = rnh_from_i64(s, -1);
            j_root_push(s, &mone);
            JValue e = rnh_from_i64(s, (int64_t)i);
            JValue r;
            j_root_push(s, &e);
            CHECK_RESULT(j_bigint_pow(s, mone, e, &r), JR_OK);
            j_root_push(s, &r);
            /* python: (-1) ** i == 1 if i even else -1 */
            rnh_check_value_str(s, r, (i % 2 == 0) ? "1" : "-1");
            j_root_restore(s, mark);
        }
        {
            JValue mone = rnh_from_i64(s, -1);
            j_root_push(s, &mone);
            JValue odd = rnh_parse(s, "18446744073709551615");  /* 2^64-1 */
            JValue r;
            j_root_push(s, &odd);
            CHECK_RESULT(j_bigint_pow(s, mone, odd, &r), JR_OK);
            j_root_push(s, &r);
            rnh_check_value_str(s, r, "-1");  /* python: (-1) ** (2**64-1) */
            j_root_restore(s, mark);
        }
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-06: frozen anchors (contract 4.1) asserted inline, then the full
 * CPython-generated pow corpus (frozen rows + 400 random rows). */
static void test_anchors_and_differential(void) {
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);

    {
        JValue two = rnh_from_i64(s, 2);
        j_root_push(s, &two);
        JValue ten = rnh_from_i64(s, 10);
        j_root_push(s, &ten);
        JValue mtwo = rnh_from_i64(s, -2);
        JValue r;
        j_root_push(s, &mtwo);
        CHECK_RESULT(j_bigint_pow(s, two, ten, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "1024");    /* python: 2 ** 10 == 1024 */
        CHECK_RESULT(j_bigint_pow(s, mtwo, ten, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "1024");    /* python: (-2) ** 10 == 1024 */
        j_root_restore(s, mark);
    }
    {
        /* python: (-2) ** 101 == -2535301200456458802993406410752 */
        JValue base = rnh_from_i64(s, -2);
        j_root_push(s, &base);
        JValue e = rnh_from_i64(s, 101);
        JValue r;
        j_root_push(s, &e);
        CHECK_RESULT(j_bigint_pow(s, base, e, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "-2535301200456458802993406410752");
        j_root_restore(s, mark);
    }
    {
        /* python: 10 ** 30 == "1" + 30 zeros */
        JValue base = rnh_from_i64(s, 10);
        j_root_push(s, &base);
        JValue e = rnh_from_i64(s, 30);
        JValue r;
        j_root_push(s, &e);
        CHECK_RESULT(j_bigint_pow(s, base, e, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "1000000000000000000000000000000");
        j_root_restore(s, mark);
    }
    {
        /* python: 3 ** 50 == 717897987691852588770249 */
        JValue base = rnh_from_i64(s, 3);
        j_root_push(s, &base);
        JValue e = rnh_from_i64(s, 50);
        JValue r;
        j_root_push(s, &e);
        CHECK_RESULT(j_bigint_pow(s, base, e, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "717897987691852588770249");
        j_root_restore(s, mark);
    }
    {
        /* python: 123456789 ** 3 == 1881676371789154860897069 */
        JValue base = rnh_parse(s, "123456789");
        j_root_push(s, &base);
        JValue e = rnh_from_i64(s, 3);
        JValue r;
        j_root_push(s, &e);
        CHECK_RESULT(j_bigint_pow(s, base, e, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "1881676371789154860897069");
        j_root_restore(s, mark);
    }
    /* Long anchors (302-digit 2**1000, 7**200, ...) come from the corpus. */
    for (i = 0; i < RNH_PY_POW_LEN; i++) {
        const RnhPyPow* row = &RNH_PY_POW[i];
        JValue base = rnh_parse(s, row->base);
        j_root_push(s, &base);
        JValue e = rnh_parse(s, row->exp);
        JValue r;
        j_root_push(s, &e);
        CHECK_RESULT(j_bigint_pow(s, base, e, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, row->res);
        rnh_check_fresh(r, base, e);
        /* sign rule (contract 4.1.5): negative iff base < 0 and exp odd */
        {
            int bs = rnh_sign_of(base);
            int rs = rnh_sign_of(r);
            if (rnh_is_zero(r)) {
                CHECK_C(bs >= 0 || !rnh_is_zero(base)); /* 0**n == 0 */
            } else if (bs < 0) {
                /* Exponent parity: canonical magnitude's low bit (either
                 * representation; BigInt objects expose limbs directly). */
                bool exp_odd;
                if (e.tag == JV_INT) {
                    exp_odd = (e.as.i & 1) != 0;
                } else {
                    const JBigInt* ei = (const JBigInt*)e.as.ptr;
                    exp_odd = (ei->limbs[0] & 1u) != 0;
                }
                CHECK_C(exp_odd ? rs < 0 : rs > 0);
            } else {
                CHECK_C(rs > 0);
            }
        }
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-07: cross-reference with the RN-A multiplication primitive
 * (contract 12.0.3): pow(x, n) equals the explicit mul chain for every
 * n <= 8, and the power identities x**(a+b) == x**a * x**b,
 * (x**a)**b == x**(a*b), (x*y)**n == x**n * y**n on >= 1000 fixed-seed
 * random groups plus large values (all within limits). */
static void test_mul_chain_and_identities(void) {
    static const struct { const char* x; } xs[] = {
        { "2" }, { "-3" }, { "7" }, { "10" }, { "-10" },
        { "12345" }, { "-99991" },
    };
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    uint64_t st = UINT64_C(0xA24BAED4963EE407) ^ UINT64_C(20261218);
    char xbuf[40];
    int iter;
    CHECK(s != NULL);
    mark = j_root_mark(s);

    for (i = 0; i < sizeof xs / sizeof xs[0]; i++) {
        int n;
        for (n = 0; n <= 8; n++) {
            JValue x = rnh_parse(s, xs[i].x);
            j_root_push(s, &x);
            JValue e = rnh_from_i64(s, n);
            JValue pw;
            JValue chain;
            int k;
            j_root_push(s, &e);
            CHECK_RESULT(j_bigint_pow(s, x, e, &pw), JR_OK);
            j_root_push(s, &pw);
            chain = rnh_from_i64(s, 1);
            j_root_push(s, &chain);
            for (k = 0; k < n; k++) {
                JValue next = j_bigint_mul(s, chain, x);
                j_root_push(s, &next);
                chain = next;
            }
            CHECK_C(j_bigint_cmp(s, pw, chain) == 0);
            j_root_restore(s, mark);
        }
    }

    /* Identity 1: x**(a+b) == x**a * x**b. */
    for (iter = 0; iter < 400; iter++) {
        JValue x, a, b, xa, xb, xab, prod;
        size_t imark;
        rnh_rand_decimal(&st, xbuf, 3, true);
        x = rnh_parse(s, xbuf);
        j_root_push(s, &x);
        a = rnh_from_i64(s, (int64_t)rnh_prng_below(&st, 31));
        j_root_push(s, &a);
        b = rnh_from_i64(s, (int64_t)rnh_prng_below(&st, 31));
        j_root_push(s, &b);
        imark = j_root_mark(s);
        CHECK_RESULT(j_bigint_pow(s, x, a, &xa), JR_OK);
        j_root_push(s, &xa);
        CHECK_RESULT(j_bigint_pow(s, x, b, &xb), JR_OK);
        j_root_push(s, &xb);
        {
            JValue ab = j_bigint_add(s, a, b);
            j_root_push(s, &ab);
            CHECK_RESULT(j_bigint_pow(s, x, ab, &xab), JR_OK);
            j_root_push(s, &xab);
            prod = j_bigint_mul(s, xa, xb);
            j_root_push(s, &prod);
            CHECK_C(j_bigint_cmp(s, xab, prod) == 0);
        }
        j_root_restore(s, imark);
        j_root_restore(s, mark);
    }

    /* Identity 2: (x**a)**b == x**(a*b). */
    for (iter = 0; iter < 300; iter++) {
        JValue x, a, b, xa, xab, pw2, ab;
        size_t imark;
        rnh_rand_decimal(&st, xbuf, 2, true);
        x = rnh_parse(s, xbuf);
        j_root_push(s, &x);
        a = rnh_from_i64(s, 1 + (int64_t)rnh_prng_below(&st, 9));
        j_root_push(s, &a);
        b = rnh_from_i64(s, 1 + (int64_t)rnh_prng_below(&st, 9));
        j_root_push(s, &b);
        imark = j_root_mark(s);
        CHECK_RESULT(j_bigint_pow(s, x, a, &xa), JR_OK);
        j_root_push(s, &xa);
        CHECK_RESULT(j_bigint_pow(s, xa, b, &pw2), JR_OK);
        j_root_push(s, &pw2);
        ab = j_bigint_mul(s, a, b);
        j_root_push(s, &ab);
        CHECK_RESULT(j_bigint_pow(s, x, ab, &xab), JR_OK);
        j_root_push(s, &xab);
        CHECK_C(j_bigint_cmp(s, pw2, xab) == 0);
        j_root_restore(s, imark);
        j_root_restore(s, mark);
    }

    /* Identity 3: (x*y)**n == x**n * y**n. */
    for (iter = 0; iter < 300; iter++) {
        JValue x, y, n, xy, xyn, xn, yn, prod;
        size_t imark;
        rnh_rand_decimal(&st, xbuf, 3, true);
        x = rnh_parse(s, xbuf);
        j_root_push(s, &x);
        rnh_rand_decimal(&st, xbuf, 3, true);
        y = rnh_parse(s, xbuf);
        j_root_push(s, &y);
        n = rnh_from_i64(s, (int64_t)rnh_prng_below(&st, 13));
        j_root_push(s, &n);
        imark = j_root_mark(s);
        xy = j_bigint_mul(s, x, y);
        j_root_push(s, &xy);
        CHECK_RESULT(j_bigint_pow(s, xy, n, &xyn), JR_OK);
        j_root_push(s, &xyn);
        CHECK_RESULT(j_bigint_pow(s, x, n, &xn), JR_OK);
        j_root_push(s, &xn);
        CHECK_RESULT(j_bigint_pow(s, y, n, &yn), JR_OK);
        j_root_push(s, &yn);
        prod = j_bigint_mul(s, xn, yn);
        j_root_push(s, &prod);
        CHECK_C(j_bigint_cmp(s, xyn, prod) == 0);
        j_root_restore(s, imark);
        j_root_restore(s, mark);
    }

    /* Large-value spot checks of identity 1 (contract 4.1 anchors). */
    {
        JValue x = rnh_parse(s, "100000000000000000000");   /* 10^20 */
        j_root_push(s, &x);
        JValue a = rnh_from_i64(s, 3);
        j_root_push(s, &a);
        JValue b = rnh_from_i64(s, 2);
        JValue xa, xb, ab, xab, prod;
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_pow(s, x, a, &xa), JR_OK);
        j_root_push(s, &xa);
        CHECK_RESULT(j_bigint_pow(s, x, b, &xb), JR_OK);
        j_root_push(s, &xb);
        ab = j_bigint_add(s, a, b);
        j_root_push(s, &ab);
        CHECK_RESULT(j_bigint_pow(s, x, ab, &xab), JR_OK);
        j_root_push(s, &xab);
        prod = j_bigint_mul(s, xa, xb);
        j_root_push(s, &prod);
        CHECK_C(j_bigint_cmp(s, xab, prod) == 0);
        /* python: (10**20) ** 5 == 10**100 == "1" + 100 zeros
         * (expected string built in place to avoid transcription risk) */
        {
            char expect[102];
            expect[0] = '1';
            memset(expect + 1, '0', 100);
            expect[101] = '\0';
            rnh_check_value_str(s, xab, expect);
        }
    }

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-N-02: exp < 0 -> JR_ERR_BAD_VALUE with zero side effects (contract
 * 9.3): no GC object, out sentinel untouched, operands bitwise unchanged. */
static void test_negative_exponent(void) {
    static const char* neg_exps[] = {
        "-1",
        "-2",
        "-9223372036854775808",                       /* INT64_MIN */
        "-123456789012345678901234567890123456789",   /* large negative */
    };
    JState* s = j_rt_new();
    size_t mark;
    RnhSnap sb;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    for (i = 0; i < sizeof neg_exps / sizeof neg_exps[0]; i++) {
        JValue base = rnh_parse(s, "98765432109876543210987654321");
        j_root_push(s, &base);
        JValue e = rnh_parse(s, neg_exps[i]);
        JValue out = rnh_sentinel();
        size_t c0;
        j_root_push(s, &e);
        rnh_snap(base, &sb);
        c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_pow(s, base, e, &out), JR_ERR_BAD_VALUE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        CHECK_C(rnh_snap_eq(&sb, base));
        rnh_snap_free(&sb);
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-N-03: the frozen a-priori pre-check (contract 9.2): results whose
 * magnitude estimate exceeds J_BIGINT_MAX_LIMBS -> JR_ERR_RANGE with zero
 * allocation; exponents overflowing the size_t product test -> RANGE via
 * step 5; exp == 0 always succeeds (even near the magnitude ceiling). */
static void test_precheck_range(void) {
    JState* s = j_rt_new();
    size_t mark;
    RnhSnap sb, se;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    {
        /* Frozen anchor: pow(2, 268435457) -> RANGE
         * (est = (2*268435457 + 31) / 32 = 16777217 > 2^24). */
        JValue two = rnh_from_i64(s, 2);
        j_root_push(s, &two);
        JValue e = rnh_parse(s, "268435457");
        JValue out = rnh_sentinel();
        size_t c0;
        j_root_push(s, &e);
        rnh_snap(two, &sb);
        rnh_snap(e, &se);
        c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_pow(s, two, e, &out), JR_ERR_RANGE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        CHECK_C(rnh_snap_eq(&sb, two) && rnh_snap_eq(&se, e));
        rnh_snap_free(&sb);
        rnh_snap_free(&se);
        j_root_restore(s, mark);
    }
    {
        /* Step 5 (exp > SIZE_MAX / bitlen(|base|)) fires before step 6:
         * exp = 2^64-1 with base 2. */
        JValue two = rnh_from_i64(s, 2);
        j_root_push(s, &two);
        JValue e = rnh_parse(s, "18446744073709551615");
        JValue out = rnh_sentinel();
        size_t c0;
        j_root_push(s, &e);
        c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_pow(s, two, e, &out), JR_ERR_RANGE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        j_root_restore(s, mark);
    }
    {
        /* Huge decimal exponent: RANGE from the size_t overflow guard. */
        JValue five = rnh_from_i64(s, 5);
        j_root_push(s, &five);
        JValue e = rnh_parse(s, "123456789012345678901234567890123456789"
                                "012345678901234567890123456789");
        JValue out = rnh_sentinel();
        size_t c0;
        j_root_push(s, &e);
        c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_pow(s, five, e, &out), JR_ERR_RANGE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        j_root_restore(s, mark);
    }
    {
        /* exp == 0 succeeds unconditionally, even for a near-ceiling base
         * (2^500000 has 15625 limbs; constructing it stays well in range). */
        JValue one = rnh_from_i64(s, 1);
        j_root_push(s, &one);
        JValue kk = rnh_from_i64(s, 500000);
        j_root_push(s, &kk);
        JValue base;
        JValue zero = rnh_from_i64(s, 0);
        j_root_push(s, &zero);
        JValue r;
        CHECK_RESULT(j_bigint_shl(s, one, kk, &base), JR_OK);
        j_root_push(s, &base);
        CHECK_RESULT(j_bigint_pow(s, base, zero, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "1");
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

int main(void) {
    rnh_quiet_abort();
    test_special_bases();
    test_anchors_and_differential();
    test_mul_chain_and_identities();
    test_negative_exponent();
    test_precheck_range();
    return rnh_report("test_rnh_pow");
}
