/* Independent RN-H verification: error codes, zero side effects, limits,
 * aliasing discipline, and the frozen abort-class boundary.
 *
 * Contract: docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md (frozen
 * round 1). Criteria covered here: RN-H-N-06 (compile-time criteria in
 * rnh_check.h, compiled into every RN-H translation unit), RN-H-N-07 (the
 * zero-side-effect total table: every recoverable error of every RN-H
 * JResult API, with object counts, out sentinels, operand immutability --
 * repeated under GC stress), RN-H-N-08 (the abort-class boundary of
 * contract 10.3 exercised through a child-process harness), plus the
 * contract 9.4 aliasing rules (aliased out slots and alias-safe operands)
 * and the error-code exclusivity checks (RN-A codes unchanged).
 *
 * Public API only, plus the frozen internal layout (contract 2.1) for
 * operand immutability snapshots.
 */
#include "rnh_check.h"

/* RN-H-N-07: the zero-side-effect total table (contract 9.3). For each
 * recoverable error case: no GC object created, out sentinels untouched,
 * operands bitwise unchanged. Runs twice: normal and GC stress (contract
 * 9.3.4: zero allocation means a stress collection never triggers). */
static void run_error_sweep(JState* s) {
    size_t mark = j_root_mark(s);
    /* Stress-safe: each handle is rooted before the next allocation. */
    JValue a = rnh_parse(s, "123456789012345678901234567890123456789");
    j_root_push(s, &a);
    JValue b = rnh_parse(s, "98765432109876543210987654321");
    j_root_push(s, &b);
    JValue zero = rnh_parse(s, "0");
    j_root_push(s, &zero);
    JValue negexp = rnh_parse(s, "-5");
    j_root_push(s, &negexp);
    JValue bigexp = rnh_parse(s, "268435457");            /* pow(2, e) RANGE */
    j_root_push(s, &bigexp);
    JValue negn = rnh_parse(s, "-9");
    j_root_push(s, &negn);
    JValue bign = rnh_parse(s, "536870880");              /* shl(1, n) RANGE */
    j_root_push(s, &bign);
    JValue one = rnh_from_i64(s, 1);
    j_root_push(s, &one);
    RnhSnap sa, sb, sz, sbign;
    rnh_snap(a, &sa);
    rnh_snap(b, &sb);
    rnh_snap(zero, &sz);
    rnh_snap(bign, &sbign);
    {
        /* div / mod / divmod with b == 0 -> JR_ERR_DIV_ZERO */
        JValue q = rnh_sentinel();
        JValue r = rnh_sentinel();
        JValue q2 = rnh_sentinel();
        JValue r2 = rnh_sentinel();
        size_t c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_div(s, a, zero, &q), JR_ERR_DIV_ZERO);
        CHECK_RESULT(j_bigint_mod(s, a, zero, &r), JR_ERR_DIV_ZERO);
        CHECK_RESULT(j_bigint_divmod(s, a, zero, &q2, &r2), JR_ERR_DIV_ZERO);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(q);
        rnh_expect_untouched(r);
        rnh_expect_untouched(q2);
        rnh_expect_untouched(r2);
        CHECK_C(rnh_snap_eq(&sa, a) && rnh_snap_eq(&sz, zero));
        /* every input operand stayed unchanged (incl. b) */
        CHECK_C(rnh_snap_eq(&sb, b));
        CHECK_C(rnh_is_zero(zero));
    }
    {
        /* pow with exp < 0 -> JR_ERR_BAD_VALUE */
        JValue out = rnh_sentinel();
        size_t c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_pow(s, a, negexp, &out), JR_ERR_BAD_VALUE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        CHECK_C(rnh_snap_eq(&sa, a));
    }
    {
        /* pow pre-check (contract 9.2 step 6): 2^268435457 -> RANGE */
        JValue two = rnh_from_i64(s, 2);
        JValue out = rnh_sentinel();
        size_t c0 = j_gc_object_count(s);
        j_root_push(s, &two);
        CHECK_RESULT(j_bigint_pow(s, two, bigexp, &out), JR_ERR_RANGE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        j_root_restore(s, mark);
        j_root_push(s, &a);
        j_root_push(s, &b);
        j_root_push(s, &zero);
        j_root_push(s, &negexp);
        j_root_push(s, &bigexp);
        j_root_push(s, &negn);
        j_root_push(s, &bign);
        j_root_push(s, &one);
    }
    {
        /* shl with n < 0 -> JR_ERR_BAD_VALUE */
        JValue out = rnh_sentinel();
        size_t c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_shl(s, a, negn, &out), JR_ERR_BAD_VALUE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        CHECK_C(rnh_snap_eq(&sa, a));
        /* shr with n < 0 -> JR_ERR_BAD_VALUE (shr never RANGE) */
        out = rnh_sentinel();
        CHECK_RESULT(j_bigint_shr(s, a, negn, &out), JR_ERR_BAD_VALUE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        CHECK_C(rnh_snap_eq(&sa, a));
    }
    {
        /* shl pre-check boundary: 2^536870880 -> RANGE (contract 9.2) */
        JValue out = rnh_sentinel();
        size_t c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_shl(s, one, bign, &out), JR_ERR_RANGE);
        CHECK_C(j_gc_object_count(s) == c0);
        rnh_expect_untouched(out);
        CHECK_C(rnh_snap_eq(&sbign, bign));
    }
    {
        /* to_i64 out of range -> JR_ERR_RANGE with *out untouched */
        JValue big = rnh_parse(s, "1267650600228229401496703205376");
        int64_t out = INT64_C(-919191919);
        size_t c0 = j_gc_object_count(s);
        j_root_push(s, &big);
        CHECK_C(!j_bigint_fits_i64(s, big));
        CHECK_RESULT(j_bigint_to_i64(s, big, &out), JR_ERR_RANGE);
        CHECK_C(j_gc_object_count(s) == c0);
        CHECK_C(out == INT64_C(-919191919));
        j_root_restore(s, mark);
        j_root_push(s, &a);
        j_root_push(s, &b);
        j_root_push(s, &zero);
        j_root_push(s, &negexp);
        j_root_push(s, &bigexp);
        j_root_push(s, &negn);
        j_root_push(s, &bign);
        j_root_push(s, &one);
    }
    CHECK_C(rnh_snap_eq(&sa, a) && rnh_snap_eq(&sb, b));
    rnh_snap_free(&sa);
    rnh_snap_free(&sb);
    rnh_snap_free(&sz);
    rnh_snap_free(&sbign);
    j_root_restore(s, mark);
}

static void test_zero_side_effects_total(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    run_error_sweep(s);                       /* normal mode */
    j_gc_set_stress(s, true);
    run_error_sweep(s);                       /* stress mode (9.3.4) */
    j_gc_set_stress(s, false);
    j_rt_free(s);
}

/* Contract 9.4: out slots may alias operand slots (VM-style POP discipline)
 * -- the implementation must produce correct results; and any handle may be
 * passed for several parameters (alias safety). */
static void test_aliasing_rules(void) {
    JState* s = j_rt_new();
    size_t mark;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    {
        /* div(s, a, b, &a_slot): the slot is rewritten with q. */
        JValue a = rnh_parse(s, "100000000000000000000000000000000");
        JValue b = rnh_parse(s, "7");
        j_root_push(s, &a);
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_div(s, a, b, &a), JR_OK);
        rnh_check_value_str(s, a, "14285714285714285714285714285714");
        /* python: 10**32 // 7 == 14285714285714285714285714285714 */
        j_root_restore(s, mark);
    }
    {
        /* divmod(s, a, b, &a, &b): both slots rewritten with (q, r). */
        JValue a = rnh_parse(s, "-100000000000000000000000000000000");
        JValue b = rnh_parse(s, "7");
        j_root_push(s, &a);
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_divmod(s, a, b, &a, &b), JR_OK);
        /* python: -(10**32) // 7 == -14285714285714285714285714285715 */
        rnh_check_value_str(s, a, "-14285714285714285714285714285715");
        /* python: -(10**32) % 7 == 5 (sign follows the positive divisor) */
        rnh_check_value_str(s, b, "5");
        j_root_restore(s, mark);
    }
    {
        /* to_i64 out aliasing a host slot holding an operand is not
         * applicable (int64 slot), but repeated use of one scratch out
         * variable must behave like a fresh slot each call. */
        JValue v = rnh_parse(s, "4294967296");
        int64_t out = 0;
        j_root_push(s, &v);
        CHECK_RESULT(j_bigint_to_i64(s, v, &out), JR_OK);
        CHECK_C(out == INT64_C(4294967296));
        CHECK_RESULT(j_bigint_to_i64(s, v, &out), JR_OK);
        CHECK_C(out == INT64_C(4294967296));
        j_root_restore(s, mark);
    }
    {
        /* Alias safety: the same handle for several parameters
         * (contract 9.4) -- pow(x,x), div(a,a), mod(a,a), divmod(a,a),
         * and(x,x), shl(x,x), shr(x,x) for x >= 0. */
        JValue x = rnh_parse(s, "10");
        JValue q, r;
        JValue pw;
        j_root_push(s, &x);
        pw = j_bigint_and(s, x, x);
        j_root_push(s, &pw);
        CHECK_C(j_bigint_cmp(s, pw, x) == 0);         /* 10 & 10 == 10 */
        pw = j_bigint_or(s, x, x);
        j_root_push(s, &pw);
        CHECK_C(j_bigint_cmp(s, pw, x) == 0);
        CHECK_RESULT(j_bigint_pow(s, x, x, &pw), JR_OK);
        j_root_push(s, &pw);
        rnh_check_value_str(s, pw, "10000000000");    /* python: 10 ** 10 */
        CHECK_RESULT(j_bigint_div(s, x, x, &q), JR_OK);
        j_root_push(s, &q);
        rnh_check_value_str(s, q, "1");
        CHECK_RESULT(j_bigint_mod(s, x, x, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "0");
        CHECK_RESULT(j_bigint_divmod(s, x, x, &q, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        rnh_check_value_str(s, q, "1");
        rnh_check_value_str(s, r, "0");
        CHECK_RESULT(j_bigint_shr(s, x, x, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "0");               /* python: 10 >> 10 */
        {
            JValue pow2, mu;
            CHECK_RESULT(j_bigint_shl(s, x, x, &r), JR_OK);
            j_root_push(s, &r);
            CHECK_RESULT(j_bigint_pow(s, x, j_bigint_from_i64(s, 1), &q), JR_OK);
            j_root_push(s, &q);
            CHECK_RESULT(j_bigint_pow(s, j_bigint_from_i64(s, 2), x, &pow2), JR_OK);
            j_root_push(s, &pow2);
            mu = j_bigint_mul(s, x, pow2);
            j_root_push(s, &mu);
            /* python: 10 << 10 == 10 * 2**10 == 10240 */
            rnh_check_value_str(s, r, "10240");
            CHECK_C(j_bigint_cmp(s, r, mu) == 0);
        }
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* Error-code exclusivity (contract 10.3): RN-A APIs keep their frozen
 * codes on their own error paths; the RN-H codes 18/19 only come from RN-H
 * recoverable paths (the sweep above). */
static void test_error_code_exclusivity(void) {
    JState* s = j_rt_new();
    size_t mark;
    JValue v;
    char small[8];
    JValue out;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    v = rnh_parse(s, "-123456789012345678901234567890");
    j_root_push(s, &v);
    /* parse keeps JR_ERR_BAD_NUMBER == 3 (RN-A), not an RN-H code. */
    CHECK_RESULT(j_bigint_parse(s, "1_000", 5, &out), JR_ERR_BAD_NUMBER);
    CHECK_RESULT(j_bigint_parse(s, "", 0, &out), JR_ERR_BAD_NUMBER);
    CHECK_RESULT(j_bigint_parse(s, "+1", 2, &out), JR_ERR_BAD_NUMBER);
    /* to_str keeps JR_ERR_RANGE == 4 for undersized caps. */
    memset(small, 'Z', sizeof small);
    CHECK_RESULT(j_bigint_to_str(s, v, small, sizeof small), JR_ERR_RANGE);
    CHECK_C(small[0] == 'Z' && small[7] == 'Z');   /* nothing written */
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-N-08: the abort-class boundary (contract 10.3). Frozen programming
 * errors: s == NULL, any JValue argument with a non-BIGINT tag, and NULL
 * out pointers. The child modes below invoke exactly one violating call;
 * the parent asserts abnormal termination. (Optional per contract 12 --
 * executed here as stronger evidence.) */
static void run_abort_mode(const char* mode) {
    JState* s = j_rt_new();
    JValue a;
    JValue b;
    JValue flt;
    JValue out;
    CHECK(s != NULL);
    a = j_bigint_from_i64(s, 12345);
    b = j_bigint_from_i64(s, 7);
    flt = j_value_float(3.5);
    if (strcmp(mode, "nullstate") == 0) {
        (void)j_bigint_div(NULL, a, b, &out);
    } else if (strcmp(mode, "badtag-and") == 0) {
        (void)j_bigint_and(s, flt, b);
    } else if (strcmp(mode, "badtag-pow-exp") == 0) {
        (void)j_bigint_pow(s, a, flt, &out);
    } else if (strcmp(mode, "badtag-shl-n") == 0) {
        (void)j_bigint_shl(s, a, flt, &out);
    } else if (strcmp(mode, "badtag-fits") == 0) {
        (void)j_bigint_fits_i64(s, flt);
    } else if (strcmp(mode, "badtag-inv") == 0) {
        (void)j_bigint_inv(s, flt);
    } else if (strcmp(mode, "nullout-div") == 0) {
        (void)j_bigint_div(s, a, b, NULL);
    } else if (strcmp(mode, "nullout-divmod-q") == 0) {
        (void)j_bigint_divmod(s, a, b, NULL, &out);
    } else if (strcmp(mode, "nullout-divmod-r") == 0) {
        (void)j_bigint_divmod(s, a, b, &out, NULL);
    } else if (strcmp(mode, "nullout-toi64") == 0) {
        (void)j_bigint_to_i64(s, a, NULL);
    } else {
        fprintf(stderr, "unknown abort mode '%s'\n", mode);
        exit(1);
    }
    /* Frozen discipline says the calls above abort; reaching this line in
     * a child means the boundary is broken (exit code 1 = did not abort). */
    fprintf(stderr, "mode '%s' did not abort\n", mode);
    exit(1);
}

static void test_abort_boundary(int argc, char** argv) {
    static const char* modes[] = {
        "nullstate",
        "badtag-and",
        "badtag-pow-exp",
        "badtag-shl-n",
        "badtag-fits",
        "badtag-inv",
        "nullout-div",
        "nullout-divmod-q",
        "nullout-divmod-r",
        "nullout-toi64",
    };
    (void)argc;
    rnh_expect_aborts(argv[0], modes, sizeof modes / sizeof modes[0],
                      "RN-H abort boundary (contract 10.3)");
}

int main(int argc, char** argv) {
    rnh_quiet_abort();
    if (argc >= 2) {
        run_abort_mode(argv[1]);
        return 1;                        /* not reached when it aborts */
    }
    test_zero_side_effects_total();
    test_aliasing_rules();
    test_error_code_exclusivity();
    test_abort_boundary(argc, argv);
    return rnh_report("test_rnh_errors");
}
