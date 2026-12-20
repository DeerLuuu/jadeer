/* Independent RN-H verification: left and arithmetic-right shifts.
 *
 * Contract: docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md (frozen
 * round 1). Criteria covered here: RN-H-P-13 (shl anchors, shl(a,0) fresh
 * object, shl(0,n) == 0 for arbitrary n), RN-H-P-14 (floor shr anchors,
 * n >= bitlen -> 0 / -1, shr never fails for n >= 0), RN-H-P-15
 * (shift/div/mul cross-reference identities), RN-H-N-04 (negative count ->
 * JR_ERR_BAD_VALUE with zero side effects; the frozen pre-check boundary
 * pair shl(1, 536870879) succeeds with 16777215 limbs vs
 * shl(1, 536870880) -> JR_ERR_RANGE with zero side effects).
 *
 * The frozen boundary success vector allocates a 64 MiB magnitude buffer
 * (contract 13: acceptable on MSVC Debug; O(result limbs) work). No to_str
 * is performed on it (the decimal form has ~1.6e8 digits; to_str is not a
 * criterion there). Long exact-value anchors come from the CPython corpus
 * in rnh_python_anchors.h (rnh_anchor_gen.py, CPython 3.11.9, seed
 * 20261218); short anchors are asserted inline with python: comments.
 *
 * Public API only, plus the frozen internal layout (contract 2.1) for
 * white-box canonical-form and nlimbs assertions. */
#include "rnh_check.h"

/* RN-H-P-13: left-shift anchors and zero-shift freshness. */
static void test_shl_anchors(void) {
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    {
        static const struct { int a; int n; const char* r; } t[] = {
            { 1, 10, "1024" },    /* python: 1 << 10 == 1024 */
            { 3, 4,  "48"   },    /* python: 3 << 4 == 48 */
            { -3, 4, "-48"  },    /* python: -3 << 4 == -48 (sign kept) */
        };
        for (i = 0; i < sizeof t / sizeof t[0]; i++) {
            JValue a = rnh_from_i64(s, t[i].a);
            JValue n = rnh_from_i64(s, t[i].n);
            JValue r;
            j_root_push(s, &a);
            j_root_push(s, &n);
            CHECK_RESULT(j_bigint_shl(s, a, n, &r), JR_OK);
            j_root_push(s, &r);
            rnh_check_value_str(s, r, t[i].r);
            rnh_check_fresh(r, a, n);
            j_root_restore(s, mark);
        }
    }
    {
        /* Whole-limb shifts of 0xDEADBEEF (3735928559): the exact values
         * are cross-checked against mul with the RN-A primitives
         * (shl(x,n) == mul(x, pow(2,n)), contract 6.2/12.0.3); the final
         * <<96 limb pattern is asserted white-box. */
        JValue x = rnh_from_i64(s, 3735928559LL);
        JValue n32 = rnh_from_i64(s, 32);
        JValue p32 = rnh_parse(s, "4294967296");       /* python: 2 ** 32 */
        JValue cur;
        int step;
        j_root_push(s, &x);
        j_root_push(s, &n32);
        j_root_push(s, &p32);
        cur = x;
        j_root_push(s, &cur);
        for (step = 1; step <= 3; step++) {
            JValue next, mulr, prev;
            prev = cur;
            j_root_push(s, &prev);
            CHECK_RESULT(j_bigint_shl(s, prev, n32, &next), JR_OK);
            j_root_push(s, &next);
            mulr = j_bigint_mul(s, prev, p32);
            j_root_push(s, &mulr);
            CHECK_C(j_bigint_cmp(s, next, mulr) == 0);
            CHECK_C(rnh_sign_of(next) == rnh_sign_of(x));
            CHECK_C(j_bigint_cmp(s, next, cur) > 0);   /* growing */
            cur = next;
        }
        /* python: 0xDEADBEEF << 96 has limbs [0, 0, 0, 0xDEADBEEF] */
        {
            const JBigInt* bi = (const JBigInt*)cur.as.ptr;
            CHECK_C(bi->nlimbs == 4);
            CHECK_C(bi->limbs[0] == 0 && bi->limbs[1] == 0 &&
                    bi->limbs[2] == 0);
            CHECK_C(bi->limbs[3] == 0xDEADBEEFu);
        }
        j_root_restore(s, mark);
    }
    {
        /* shl(a, 0) == a in value but always a fresh object (9.4). */
        JValue a = rnh_parse(s, "123456789012345678901234567890123456789");
        JValue zero = rnh_from_i64(s, 0);
        JValue r;
        j_root_push(s, &a);
        j_root_push(s, &zero);
        CHECK_RESULT(j_bigint_shl(s, a, zero, &r), JR_OK);
        j_root_push(s, &r);
        CHECK_C(j_bigint_cmp(s, r, a) == 0);
        rnh_check_fresh(r, a, zero);
        j_root_restore(s, mark);
    }
    {
        /* shl(0, n) == 0 for arbitrary n >= 0 (contract 6.2: zero path does
         * no pre-check; includes 2^64-1 and the pre-check boundary count). */
        static const char* ns[] = {
            "0", "1", "31", "32", "100", "1000000",
            "18446744073709551615",              /* 2^64 - 1 */
            "536870879", "536870880",            /* pre-check boundary */
            "123456789012345678901234567890123456789012345678901234567890",
        };
        for (i = 0; i < sizeof ns / sizeof ns[0]; i++) {
            JValue zero = rnh_from_i64(s, 0);
            JValue n = rnh_parse(s, ns[i]);
            JValue r;
            j_root_push(s, &zero);
            j_root_push(s, &n);
            CHECK_RESULT(j_bigint_shl(s, zero, n, &r), JR_OK);
            j_root_push(s, &r);
            rnh_check_value_str(s, r, "0");
            j_root_restore(s, mark);
        }
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-14: floor right-shift anchors; n >= bitlen -> 0 / -1; arbitrarily
 * large counts always succeed (contract 6.1: shr never RANGE). */
static void test_shr_anchors(void) {
    static const struct { const char* a; const char* n; const char* r; } t[] = {
        { "7",  "1",  "3"  },   /* python: 7 >> 1 == 3 */
        { "-7", "1",  "-4" },   /* python: -7 >> 1 == -4 (floor) */
        { "6",  "1",  "3"  },   /* python: 6 >> 1 == 3 */
        { "-6", "1",  "-3" },   /* python: -6 >> 1 == -3 */
        { "-2", "63", "-1" },   /* python: -2 >> 63 == -1 */
        { "3735928559", "32", "0" },               /* python: x >> 32 == 0 */
        { "18446744073709551616", "32", "4294967296" }, /* python: 2**64 >> 32 */
        { "-18446744073709551616", "32", "-4294967296" }, /* python: -2**64 >> 32 */
        { "7",  "100", "0"  },  /* python: 7 >> 100 == 0 (n >= bitlen) */
        { "-7", "100", "-1" },  /* python: -7 >> 100 == -1 */
        { "-1", "31",  "-1" },  /* python: -1 >> 31 == -1 */
        { "-1", "32",  "-1" },  /* python: -1 >> 32 == -1 */
        { "-1", "33",  "-1" },  /* python: -1 >> 33 == -1 */
        { "-1", "100", "-1" },  /* python: -1 >> 100 == -1 */
    };
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        JValue a = rnh_parse(s, t[i].a);
        JValue n = rnh_parse(s, t[i].n);
        JValue r;
        j_root_push(s, &a);
        j_root_push(s, &n);
        CHECK_RESULT(j_bigint_shr(s, a, n, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, t[i].r);
        rnh_check_fresh(r, a, n);
        j_root_restore(s, mark);
    }
    {
        /* shr(a, 0) == a in value, fresh object; astronomically large and
         * multi-hundred-digit counts still succeed (0 / -1). */
        JValue a = rnh_parse(s, "123456789012345678901234567890123456789");
        JValue zero = rnh_from_i64(s, 0);
        JValue r;
        j_root_push(s, &a);
        j_root_push(s, &zero);
        CHECK_RESULT(j_bigint_shr(s, a, zero, &r), JR_OK);
        j_root_push(s, &r);
        CHECK_C(j_bigint_cmp(s, r, a) == 0);
        rnh_check_fresh(r, a, zero);
        j_root_restore(s, mark);
        {
            static const char* big_n[] = {
                "18446744073709551615",                  /* 2^64 - 1 */
                "10000000000000000000000000000000000000000",      /* 10^40 */
                "12345678901234567890123456789012345678901234567890"
                "1234567890123456789012345678901234567890123456789",
            };
            JValue pos = rnh_from_i64(s, 7);
            JValue neg = rnh_from_i64(s, -7);
            for (i = 0; i < sizeof big_n / sizeof big_n[0]; i++) {
                JValue n = rnh_parse(s, big_n[i]);
                JValue rp, rn;
                j_root_push(s, &pos);
                j_root_push(s, &neg);
                j_root_push(s, &n);
                CHECK_RESULT(j_bigint_shr(s, pos, n, &rp), JR_OK);
                CHECK_RESULT(j_bigint_shr(s, neg, n, &rn), JR_OK);
                j_root_push(s, &rp);
                j_root_push(s, &rn);
                rnh_check_value_str(s, rp, "0");
                rnh_check_value_str(s, rn, "-1");
                j_root_restore(s, mark);
            }
        }
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-13/14: full CPython-generated shift corpus (frozen rows included). */
static void test_python_differential(void) {
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    for (i = 0; i < RNH_PY_SHIFT_LEN; i++) {
        const RnhPyShift* row = &RNH_PY_SHIFT[i];
        JValue a = rnh_parse(s, row->a);
        JValue n = rnh_parse(s, row->n);
        JValue r;
        j_root_push(s, &a);
        j_root_push(s, &n);
        if (row->op == 0) {
            CHECK_RESULT(j_bigint_shl(s, a, n, &r), JR_OK);
        } else {
            CHECK_RESULT(j_bigint_shr(s, a, n, &r), JR_OK);
        }
        j_root_push(s, &r);
        rnh_check_value_str(s, r, row->res);
        rnh_check_fresh(r, a, n);
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-15: combination identities (contract 6.2): (a<<n)>>n == a;
 * shr(a,n) == div(a, pow(2,n)); shl(a,n) == mul(a, pow(2,n));
 * a<<m<<n == a<<(m+n). Fixed-seed random groups + big values. */
static void test_combination_properties(void) {
    JState* s = j_rt_new();
    size_t mark;
    uint64_t st = UINT64_C(0x2545F4914F6CDD1D) ^ UINT64_C(20261218);
    char abuf[64];
    int iter;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    for (iter = 0; iter < 1000; iter++) {
        JValue a, n, m, l1, r1, d, mu, l2, lmn;
        size_t imark;
        int64_t nv = (int64_t)rnh_prng_below(&st, 121);
        int64_t mv = (int64_t)rnh_prng_below(&st, 121);
        rnh_rand_decimal(&st, abuf, 20, true);
        a = rnh_parse(s, abuf);
        n = rnh_from_i64(s, nv);
        m = rnh_from_i64(s, mv);
        j_root_push(s, &a);
        j_root_push(s, &n);
        j_root_push(s, &m);
        imark = j_root_mark(s);

        CHECK_RESULT(j_bigint_shl(s, a, n, &l1), JR_OK);
        j_root_push(s, &l1);
        CHECK_RESULT(j_bigint_shr(s, l1, n, &r1), JR_OK);
        j_root_push(s, &r1);
        CHECK_C(j_bigint_cmp(s, r1, a) == 0);          /* (a<<n)>>n == a */

        {
            JValue two = rnh_from_i64(s, 2);
            JValue pn;
            j_root_push(s, &two);
            CHECK_RESULT(j_bigint_pow(s, two, n, &pn), JR_OK);
            j_root_push(s, &pn);
            CHECK_RESULT(j_bigint_shr(s, a, n, &d), JR_OK);
            j_root_push(s, &d);
            CHECK_RESULT(j_bigint_div(s, a, pn, &d), JR_OK);
            j_root_push(s, &d);
            /* recompute shr and compare (d overwritten by div result) */
            {
                JValue sh2;
                CHECK_RESULT(j_bigint_shr(s, a, n, &sh2), JR_OK);
                j_root_push(s, &sh2);
                CHECK_C(j_bigint_cmp(s, sh2, d) == 0); /* shr == div(2^n) */
            }
            CHECK_RESULT(j_bigint_shl(s, a, n, &mu), JR_OK);
            j_root_push(s, &mu);
            {
                JValue m2;
                m2 = j_bigint_mul(s, a, pn);
                j_root_push(s, &m2);
                CHECK_C(j_bigint_cmp(s, mu, m2) == 0); /* shl == mul(2^n) */
            }
        }

        CHECK_RESULT(j_bigint_shl(s, a, n, &l2), JR_OK);
        j_root_push(s, &l2);
        CHECK_RESULT(j_bigint_shl(s, l2, m, &lmn), JR_OK);
        j_root_push(s, &lmn);
        {
            JValue mn = j_bigint_add(s, n, m);
            JValue both;
            j_root_push(s, &mn);
            CHECK_RESULT(j_bigint_shl(s, a, mn, &both), JR_OK);
            j_root_push(s, &both);
            CHECK_C(j_bigint_cmp(s, lmn, both) == 0);  /* a<<m<<n == a<<(m+n) */
        }

        j_root_restore(s, imark);
        j_root_restore(s, mark);
    }
    /* Big-value spot check (contract 6.2): (2^500 << 130) >> 130 == 2^500;
     * 2^500 >> 130 == floor(2^500 / 2^130) == 2^370. */
    {
        JValue one = rnh_from_i64(s, 1);
        JValue k5 = rnh_from_i64(s, 500);
        JValue k3 = rnh_from_i64(s, 130);
        JValue big, shl5, back, shr3;
        j_root_push(s, &one);
        j_root_push(s, &k5);
        j_root_push(s, &k3);
        CHECK_RESULT(j_bigint_shl(s, one, k5, &big), JR_OK);   /* 2^500 */
        j_root_push(s, &big);
        CHECK_RESULT(j_bigint_shl(s, big, k3, &shl5), JR_OK);
        j_root_push(s, &shl5);
        CHECK_RESULT(j_bigint_shr(s, shl5, k3, &back), JR_OK);
        j_root_push(s, &back);
        CHECK_C(j_bigint_cmp(s, back, big) == 0);
        CHECK_RESULT(j_bigint_shr(s, big, k3, &shr3), JR_OK);
        j_root_push(s, &shr3);
        {
            JValue k37 = rnh_from_i64(s, 370);
            JValue expect;
            j_root_push(s, &k37);
            CHECK_RESULT(j_bigint_shl(s, one, k37, &expect), JR_OK);
            j_root_push(s, &expect);
            CHECK_C(j_bigint_cmp(s, shr3, expect) == 0);   /* == 2^370 */
        }
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-N-04: negative count -> JR_ERR_BAD_VALUE (both directions) with zero
 * side effects; the frozen pre-check boundary pair (contract 6.2/9.2):
 * shl(1, 536870879) succeeds with nlimbs == 16777215 and top limb
 * 0x80000000; shl(1, 536870880) -> JR_ERR_RANGE, zero allocation; the
 * size_t-est guard rejects 2^64-1 counts (no overflow). */
static void test_negative_count_and_precheck(void) {
    JState* s = j_rt_new();
    size_t mark;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    {
        JValue a = rnh_parse(s, "123456789012345678901234567890123456789");
        JValue neg = rnh_parse(s, "-1");
        JValue negbig = rnh_parse(s, "-9223372036854775808");   /* INT64_MIN */
        JValue neghuge = rnh_parse(s,
            "-12345678901234567890123456789012345678901234567890");
        RnhSnap sa, sn, snbig, snhuge;
        int k;
        j_root_push(s, &a);
        j_root_push(s, &neg);
        j_root_push(s, &negbig);
        j_root_push(s, &neghuge);
        rnh_snap(a, &sa);
        rnh_snap(neg, &sn);
        rnh_snap(negbig, &snbig);
        rnh_snap(neghuge, &snhuge);
        for (k = 0; k < 4; k++) {
            JValue n = (k == 0) ? neg : (k == 1) ? negbig
                      : (k == 2) ? neghuge : neg;
            RnhSnap* snp = (k == 1) ? &snbig
                         : (k == 2) ? &snhuge : &sn;
            JValue out = rnh_sentinel();
            size_t c0 = j_gc_object_count(s);
            CHECK_RESULT(j_bigint_shl(s, a, n, &out), JR_ERR_BAD_VALUE);
            rnh_expect_untouched(out);
            CHECK_C(j_gc_object_count(s) == c0);
            out = rnh_sentinel();
            CHECK_RESULT(j_bigint_shr(s, a, n, &out), JR_ERR_BAD_VALUE);
            rnh_expect_untouched(out);
            CHECK_C(j_gc_object_count(s) == c0);
            CHECK_C(rnh_snap_eq(&sa, a) && rnh_snap_eq(snp, n));
            g_checks++;
        }
        rnh_snap_free(&sa);
        rnh_snap_free(&sn);
        rnh_snap_free(&snbig);
        rnh_snap_free(&snhuge);
        j_root_restore(s, mark);
    }
    {
        /* Frozen success boundary: shl(1, 536870879) == 2^536870879;
         * white-box nlimbs == 16777215 (== J_BIGINT_MAX_LIMBS - 1) and the
         * top limb is 0x80000000. 64 MiB magnitude buffer (contract 13).
         * No to_str on this object. */
        JValue one = rnh_from_i64(s, 1);
        JValue n = rnh_parse(s, "536870879");
        JValue r;
        const JBigInt* bi;
        j_root_push(s, &one);
        j_root_push(s, &n);
        CHECK_RESULT(j_bigint_shl(s, one, n, &r), JR_OK);
        j_root_push(s, &r);
        rnh_canonical(r);
        bi = (const JBigInt*)r.as.ptr;
        CHECK_C(bi->nlimbs == (J_BIGINT_MAX_LIMBS - 1));
        CHECK_C(bi->nlimbs == (size_t)16777215);
        CHECK_C(bi->limbs[bi->nlimbs - 1] == 0x80000000u);
        CHECK_C(bi->limbs[0] == 0);              /* only the top bit is set */
        j_root_restore(s, mark);                 /* free the 64 MiB buffer */
        j_gc_collect(s);
    }
    {
        /* Frozen failure boundary: shl(1, 536870880) -> JR_ERR_RANGE with
         * zero allocation and zero side effects (contract 9.2/9.3). */
        JValue one = rnh_from_i64(s, 1);
        JValue n = rnh_parse(s, "536870880");
        JValue out = rnh_sentinel();
        RnhSnap sn;
        size_t c0;
        j_root_push(s, &one);
        j_root_push(s, &n);
        rnh_snap(n, &sn);
        c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_shl(s, one, n, &out), JR_ERR_RANGE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        CHECK_C(rnh_snap_eq(&sn, n));
        rnh_snap_free(&sn);
        j_root_restore(s, mark);
    }
    {
        /* est guard without size_t overflow: shl(1, 2^64-1) -> RANGE. */
        JValue one = rnh_from_i64(s, 1);
        JValue n = rnh_parse(s, "18446744073709551615");
        JValue out = rnh_sentinel();
        size_t c0;
        j_root_push(s, &one);
        j_root_push(s, &n);
        c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_shl(s, one, n, &out), JR_ERR_RANGE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        j_root_restore(s, mark);
    }
    {
        /* Zero dividend skips the pre-check entirely: shl(0, 536870880)
         * succeeds with canonical zero (contract 6.2/9.2 step 2). */
        JValue zero = rnh_from_i64(s, 0);
        JValue n = rnh_parse(s, "536870880");
        JValue r;
        j_root_push(s, &zero);
        j_root_push(s, &n);
        CHECK_RESULT(j_bigint_shl(s, zero, n, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "0");
        j_root_restore(s, mark);
    }
    {
        /* shr never RANGE: negative-a near-limit shift with 2^64-1 count
         * keeps the sign floor (-1) and stays cheap. */
        JValue m7 = rnh_from_i64(s, -7);
        JValue n = rnh_parse(s, "18446744073709551615");
        JValue r;
        j_root_push(s, &m7);
        j_root_push(s, &n);
        CHECK_RESULT(j_bigint_shr(s, m7, n, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "-1");
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

int main(void) {
    rnh_quiet_abort();
    test_shl_anchors();
    test_shr_anchors();
    test_python_differential();
    test_combination_properties();
    test_negative_count_and_precheck();
    return rnh_report("test_rnh_shift");
}
