/* Independent RN-H verification: GC integration, stress correctness, root
 * discipline, churn and immutability.
 *
 * Contract: docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md (frozen
 * round 1). Criteria covered here: RN-H-P-GC1 (every RN-H API under stress:
 * rooted operands/results survive with unchanged values; unrooted results
 * are swept and object counts fall back), RN-H-P-GC2 (multi-allocation
 * sequences: pow square chains, large divmod, the over-limit shl; error
 * paths create zero objects under stress), RN-H-P-GC3 (>= 5000 mixed
 * div/mod/pow/bits/shift/i64 churn rounds with alias-style calls and
 * alternating multi-JState j_rt_free recycling; no leaks, crashes or
 * double-frees), RN-H-P-GC4 (immutability / fresh objects: results never
 * alias operands, operands keep bitwise identical limbs, equal-value
 * results are still fresh and canonical).
 *
 * Public API only, plus the frozen internal layout (contract 2.1) for
 * canonical-form and limb-snapshot white-box assertions.
 */
#include "rnh_check.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* RN-H-P-GC1: stress GC across all RN-H result-producing APIs. With stress
 * enabled every allocation triggers a collection, so any operand/result
 * that is not rooted at the right moment would be swept. */
static void test_all_apis_under_stress(void) {
    JState* s = j_rt_new();
    size_t mark;
    size_t operands_mark;
    size_t base_count;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    j_gc_set_stress(s, true);
    {
        /* Under stress every allocation collects first, so each handle is
         * rooted immediately after its own creation. */
        JValue a = rnh_parse(s, "123456789012345678901234567890123456789");
        j_root_push(s, &a);
        JValue b = rnh_parse(s, "-98765432109876543210987654321");
        j_root_push(s, &b);
        JValue two = rnh_from_i64(s, 2);
        j_root_push(s, &two);
        JValue e5 = rnh_from_i64(s, 5);
        j_root_push(s, &e5);
        JValue n9 = rnh_from_i64(s, 9);
        j_root_push(s, &n9);
        base_count = j_gc_object_count(s);
        operands_mark = j_root_mark(s);
        {
            JValue q, r, q2, r2, pw, sh, sr, andr, orr, xorv, invr;
            JValue mone;
            int64_t iout = 0;
            CHECK_RESULT(j_bigint_div(s, a, b, &q), JR_OK);
            j_root_push(s, &q);
            CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_OK);
            j_root_push(s, &r);
            CHECK_RESULT(j_bigint_divmod(s, a, b, &q2, &r2), JR_OK);
            j_root_push(s, &q2);
            j_root_push(s, &r2);
            CHECK_RESULT(j_bigint_pow(s, two, e5, &pw), JR_OK);
            j_root_push(s, &pw);
            CHECK_RESULT(j_bigint_shl(s, a, n9, &sh), JR_OK);
            j_root_push(s, &sh);
            CHECK_RESULT(j_bigint_shr(s, a, n9, &sr), JR_OK);
            j_root_push(s, &sr);
            andr = j_bigint_and(s, a, b);
            j_root_push(s, &andr);
            orr = j_bigint_or(s, a, b);
            j_root_push(s, &orr);
            xorv = j_bigint_xor(s, a, b);
            j_root_push(s, &xorv);
            mone = rnh_from_i64(s, -1);
            j_root_push(s, &mone);
            invr = j_bigint_inv(s, b);
            j_root_push(s, &invr);
            CHECK_C(j_bigint_fits_i64(s, e5));           /* no allocation */
            CHECK_C(!j_bigint_fits_i64(s, b));           /* |b| > int64 */
            CHECK_RESULT(j_bigint_to_i64(s, e5, &iout), JR_OK);
            CHECK_C(iout == 5);

            /* values verified after the allocation-heavy sequence */
            rnh_check_value_str(s, pw, "32");            /* python: 2**5 */
            CHECK_C(j_bigint_cmp(s, q, q2) == 0);        /* divmod == div */
            CHECK_C(j_bigint_cmp(s, r, r2) == 0);
            CHECK_C(rnh_sign_of(sh) > 0);
            CHECK_C(rnh_sign_of(sr) > 0);
            CHECK_C(rnh_sign_of(invr) > 0);              /* inv(-|b|) > 0 */
            CHECK_C(rnh_sign_of(andr) >= 0);         /* not both negative */
            CHECK_C(rnh_sign_of(orr) < 0);           /* either negative */
            CHECK_C(rnh_sign_of(xorv) < 0);          /* exactly one negative */
            rnh_check_divmod_props(s, a, b, q, r);

            /* rooted values survive repeated explicit collections */
            j_gc_collect(s);
            j_gc_collect(s);
            rnh_check_value_str(s, a,
                "123456789012345678901234567890123456789");
            rnh_check_value_str(s, b, "-98765432109876543210987654321");
            rnh_check_value_str(s, pw, "32");
            CHECK_C(j_bigint_cmp(s, q, q2) == 0);
        }
        /* unrooted results are swept: counts fall back stepwise */
        j_root_restore(s, operands_mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == base_count);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }
    j_gc_set_stress(s, false);
    j_rt_free(s);
}

/* RN-H-P-GC2: multi-allocation sequences under stress. */
static void test_multi_allocation_sequences(void) {
    JState* s = j_rt_new();
    size_t mark;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    j_gc_set_stress(s, true);
    {
        /* pow(2, 33): the square-chain intermediates must stay reachable
         * through the implementation's own discipline; the result must be
         * exact and equal to shl(1, 33) (cross-reference 12.0.3). */
        JValue two = rnh_from_i64(s, 2);
        j_root_push(s, &two);
        JValue e33 = rnh_from_i64(s, 33);
        JValue pw;
        j_root_push(s, &e33);
        CHECK_RESULT(j_bigint_pow(s, two, e33, &pw), JR_OK);
        j_root_push(s, &pw);
        rnh_check_value_str(s, pw, "8589934592");        /* python: 2**33 */
        {
            JValue one = rnh_from_i64(s, 1);
            JValue sh;
            j_root_push(s, &one);
            CHECK_RESULT(j_bigint_shl(s, one, e33, &sh), JR_OK);
            j_root_push(s, &sh);
            CHECK_C(j_bigint_cmp(s, pw, sh) == 0);
        }
        j_root_restore(s, mark);
    }
    {
        /* large divmod under stress with the full property bundle */
        JValue a = rnh_parse(s, "10000000000000000000000000000000000000000");
        j_root_push(s, &a);
        JValue b = rnh_parse(s, "7");
        JValue q, r;
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_divmod(s, a, b, &q, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        rnh_check_divmod_props(s, a, b, q, r);
        rnh_check_value_str(s, r, "4");     /* python: 10**40 % 7 == 4 */
        j_root_restore(s, mark);
    }
    {
        /* the over-limit shl under stress: refused before any allocation */
        JValue one = rnh_from_i64(s, 1);
        j_root_push(s, &one);
        JValue n = rnh_parse(s, "536870880");
        JValue out = rnh_sentinel();
        size_t c0;
        j_root_push(s, &n);
        c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_shl(s, one, n, &out), JR_ERR_RANGE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        j_root_restore(s, mark);
    }
    {
        /* error paths under stress allocate nothing (contract 9.3.4) */
        JValue a = rnh_parse(s, "42");
        j_root_push(s, &a);
        JValue zero = rnh_from_i64(s, 0);
        j_root_push(s, &zero);
        JValue negexp = rnh_parse(s, "-3");
        JValue out = rnh_sentinel();
        size_t c0;
        j_root_push(s, &negexp);
        c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_div(s, a, zero, &out), JR_ERR_DIV_ZERO);
        CHECK_C(j_gc_object_count(s) == c0);
        CHECK_RESULT(j_bigint_pow(s, a, negexp, &out), JR_ERR_BAD_VALUE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        j_root_restore(s, mark);
    }
    j_gc_set_stress(s, false);
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-GC3: 6000 rounds of mixed operations with alias-style calls,
 * alternating between two JStates, recycling state 2 twice via
 * j_rt_free/j_rt_new. Seeds stay rooted for the whole run; per-iteration
 * temporaries are rooted between their allocation and use. */
static void test_churn_multi_state(void) {
    JState* s1 = j_rt_new();
    JState* s2 = j_rt_new();
    size_t m1, m2, loop1, loop2;
    JValue seed1, seed2;
    uint64_t st = UINT64_C(0x9E3779B97F4A7C15) ^ UINT64_C(777);
    int i;
    CHECK(s1 != NULL);
    CHECK(s2 != NULL);
    j_gc_set_stress(s1, true);
    j_gc_set_stress(s2, true);

    m1 = j_root_mark(s1);
    seed1 = rnh_from_i64(s1, 1000000007);
    j_root_push(s1, &seed1);
    m2 = j_root_mark(s2);
    seed2 = rnh_parse(s2,
        "12345678901234567890123456789012345678901234567890");
    j_root_push(s2, &seed2);
    loop1 = j_root_mark(s1);
    loop2 = j_root_mark(s2);

    for (i = 0; i < 6000; i++) {
        JState* s = (i & 1) ? s1 : s2;
        size_t loop_mark = (s == s1) ? loop1 : loop2;
        JValue base;
        size_t imark;
        int op;
        base = (s == s1) ? seed1 : seed2;
        j_root_push(s, &base);
        imark = j_root_mark(s);
        op = (int)rnh_prng_below(&st, 7);
        switch (op) {
        case 0: {   /* div(base, 1) == base; alias: div(base, base) == 1 */
            JValue one = j_bigint_from_i64(s, 1);
            JValue q;
            j_root_push(s, &one);
            CHECK_RESULT(j_bigint_div(s, base, one, &q), JR_OK);
            j_root_push(s, &q);
            CHECK_C(j_bigint_cmp(s, q, base) == 0);
            CHECK_RESULT(j_bigint_div(s, base, base, &q), JR_OK);
            rnh_check_value_str(s, q, "1");
            break;
        }
        case 1: {   /* mod(base, 3): |r| < 3, sign follows 3 */
            JValue three = j_bigint_from_i64(s, 3);
            JValue r;
            j_root_push(s, &three);
            CHECK_RESULT(j_bigint_mod(s, base, three, &r), JR_OK);
            j_root_push(s, &r);
            CHECK_C(rnh_mag_cmp(r, three) < 0);
            CHECK_C(rnh_sign_of(r) == 0 || rnh_sign_of(r) > 0);
            break;
        }
        case 2: {   /* pow(base, e <= 3) equals the explicit mul chain */
            JValue e = j_bigint_from_i64(s,
                (int64_t)rnh_prng_below(&st, 4));
            JValue pw;
            j_root_push(s, &e);
            CHECK_RESULT(j_bigint_pow(s, base, e, &pw), JR_OK);
            j_root_push(s, &pw);
            {
                JValue chain = j_bigint_from_i64(s, 1);
                JValue k;
                j_root_push(s, &chain);          /* stress: root at once */
                k = j_bigint_from_i64(s, 0);
                j_root_push(s, &k);
                while (j_bigint_cmp(s, k, e) < 0) {
                    JValue next = j_bigint_mul(s, chain, base);
                    JValue nk;
                    j_root_push(s, &next);
                    chain = next;
                    nk = j_bigint_add(s, k, j_bigint_from_i64(s, 1));
                    j_root_push(s, &nk);
                    k = nk;
                }
                CHECK_C(j_bigint_cmp(s, pw, chain) == 0);
            }
            break;
        }
        case 3: {   /* bits: and(x,x)==x; inv(inv(x))==x; xor(x,x)==0 */
            JValue andv = j_bigint_and(s, base, base);
            JValue inv1, inv2, xorv;
            j_root_push(s, &andv);
            CHECK_C(j_bigint_cmp(s, andv, base) == 0);
            inv1 = j_bigint_inv(s, base);
            j_root_push(s, &inv1);
            inv2 = j_bigint_inv(s, inv1);
            j_root_push(s, &inv2);
            CHECK_C(j_bigint_cmp(s, inv2, base) == 0);
            xorv = j_bigint_xor(s, base, base);
            j_root_push(s, &xorv);
            rnh_check_value_str(s, xorv, "0");
            break;
        }
        case 4: {   /* (base << k) >> k == base for k <= 20 */
            JValue k = j_bigint_from_i64(s,
                (int64_t)rnh_prng_below(&st, 21));
            JValue up, down;
            j_root_push(s, &k);
            CHECK_RESULT(j_bigint_shl(s, base, k, &up), JR_OK);
            j_root_push(s, &up);
            CHECK_RESULT(j_bigint_shr(s, up, k, &down), JR_OK);
            j_root_push(s, &down);
            CHECK_C(j_bigint_cmp(s, down, base) == 0);
            break;
        }
        case 5: {   /* i64 accessors: no allocation, exact on the seed */
            int64_t out = INT64_C(-5);
            if (s == s1) {
                CHECK_C(j_bigint_fits_i64(s, base));
                CHECK_RESULT(j_bigint_to_i64(s, base, &out), JR_OK);
                CHECK_C(out == INT64_C(1000000007));
            } else {
                CHECK_C(!j_bigint_fits_i64(s, base));
                CHECK_RESULT(j_bigint_to_i64(s, base, &out), JR_ERR_RANGE);
                CHECK_C(out == INT64_C(-5));
            }
            break;
        }
        default: {  /* alias divmod(base, base) == (1, 0) */
            JValue q, r;
            CHECK_RESULT(j_bigint_divmod(s, base, base, &q, &r), JR_OK);
            j_root_push(s, &q);
            j_root_push(s, &r);
            rnh_check_value_str(s, q, "1");
            rnh_check_value_str(s, r, "0");
            break;
        }
        }
        j_root_restore(s, imark);      /* drop per-iteration roots */
        j_root_restore(s, loop_mark);  /* drop base */
        /* recycle state 2 twice during the run (multi-JState j_rt_free) */
        if (s == s2 && (i == 2499 || i == 4999)) {
            j_root_restore(s2, m2);    /* drop the seed root */
            j_gc_collect(s2);
            CHECK_C(j_gc_object_count(s2) == jadeer_v3_interned_count(s2));
            j_rt_free(s2);
            s2 = j_rt_new();
            CHECK(s2 != NULL);
            j_gc_set_stress(s2, true);
            m2 = j_root_mark(s2);
            seed2 = rnh_parse(s2,
                "12345678901234567890123456789012345678901234567890");
            j_root_push(s2, &seed2);
            loop2 = j_root_mark(s2);
        }
    }

    /* the long-lived seeds survived the entire churn run */
    j_gc_collect(s1);
    j_gc_collect(s2);
    rnh_check_value_str(s1, seed1, "1000000007");
    rnh_check_value_str(s2, seed2,
        "12345678901234567890123456789012345678901234567890");
    j_root_restore(s1, m1);
    j_root_restore(s2, m2);
    j_gc_collect(s1);
    j_gc_collect(s2);
    CHECK_C(j_gc_object_count(s1) == jadeer_v3_interned_count(s1));
    CHECK_C(j_gc_object_count(s2) == jadeer_v3_interned_count(s2));
    j_rt_free(s1);
    j_rt_free(s2);
}

/* RN-H-P-GC4: immutability and fresh objects: every RN-H result handle
 * differs from both operand handles even when the value is equal; operand
 * limbs are bitwise identical before/after; equal-value results
 * (shl(a,0), and(a,-1), div(a,1), mul(a,1)) are still fresh and canonical. */
static void test_immutability_fresh_objects(void) {
    JState* s = j_rt_new();
    size_t mark;
    RnhSnap sa, sb;
    JValue a, b, r, zero, one, mone;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    a = rnh_parse(s, "123456789012345678901234567890123456789");
    b = rnh_parse(s, "-98765432109876543210987654321");
    j_root_push(s, &a);
    j_root_push(s, &b);
    rnh_snap(a, &sa);
    rnh_snap(b, &sb);
    zero = rnh_from_i64(s, 0);
    one = rnh_from_i64(s, 1);
    mone = rnh_from_i64(s, -1);
    j_root_push(s, &zero);
    j_root_push(s, &one);
    j_root_push(s, &mone);

    CHECK_RESULT(j_bigint_div(s, a, b, &r), JR_OK);
    j_root_push(s, &r);
    rnh_check_fresh(r, a, b);
    rnh_canonical(r);
    CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_OK);
    j_root_push(s, &r);
    rnh_check_fresh(r, a, b);
    CHECK_RESULT(j_bigint_pow(s, a, one, &r), JR_OK);
    j_root_push(s, &r);
    rnh_check_fresh(r, a, b);
    CHECK_C(j_bigint_cmp(s, r, a) == 0);          /* a**1 == a */
    CHECK_RESULT(j_bigint_shl(s, a, zero, &r), JR_OK);
    j_root_push(s, &r);
    rnh_check_fresh(r, a, b);
    CHECK_C(j_bigint_cmp(s, r, a) == 0);          /* shl(a,0) == a */
    CHECK_RESULT(j_bigint_shr(s, a, zero, &r), JR_OK);
    j_root_push(s, &r);
    rnh_check_fresh(r, a, b);
    CHECK_C(j_bigint_cmp(s, r, a) == 0);
    r = j_bigint_and(s, a, mone);
    j_root_push(s, &r);
    rnh_check_fresh(r, a, b);
    CHECK_C(j_bigint_cmp(s, r, a) == 0);          /* and(a,-1) == a */
    r = j_bigint_inv(s, j_bigint_inv(s, a));
    j_root_push(s, &r);
    rnh_check_fresh(r, a, b);
    CHECK_C(j_bigint_cmp(s, r, a) == 0);
    r = j_bigint_mul(s, a, one);
    j_root_push(s, &r);
    rnh_check_fresh(r, a, b);
    CHECK_C(j_bigint_cmp(s, r, a) == 0);          /* mul(a,1) == a */
    {
        int64_t scratch = INT64_C(-313131);
        CHECK_RESULT(j_bigint_to_i64(s, b, &scratch), JR_ERR_RANGE);
        CHECK_C(scratch == INT64_C(-313131));     /* sentinel untouched */
    }

    /* operands bitwise unchanged through all of it */
    CHECK_C(rnh_snap_eq(&sa, a));
    CHECK_C(rnh_snap_eq(&sb, b));
    rnh_snap_free(&sa);
    rnh_snap_free(&sb);
    j_root_restore(s, mark);
    j_rt_free(s);
}

int main(void) {
    rnh_quiet_abort();
    test_all_apis_under_stress();
    test_multi_allocation_sequences();
    test_churn_multi_state();
    test_immutability_fresh_objects();
    return rnh_report("test_rnh_gc");
}
