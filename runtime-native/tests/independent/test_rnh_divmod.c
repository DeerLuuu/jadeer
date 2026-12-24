/* Independent RN-H verification: floor division and modulo.
 *
 * Contract: docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md (frozen
 * round 1). Criteria covered here: RN-H-P-01 (frozen sign table, divmod ==
 * div/mod), RN-H-P-02 (large multi-sign anchors), RN-H-P-03 (INT64
 * boundaries, identity boundaries), RN-H-P-04 (random property bundle with
 * a fixed-seed PRNG), RN-H-N-01 (division by zero: JR_ERR_DIV_ZERO with
 * zero side effects, also under GC stress).
 *
 * Anchor strategy (contract 12.0): the frozen 3.2 table is asserted inline
 * below with python: comments; the CPython-generated differential corpus in
 * rnh_python_anchors.h (rnh_anchor_gen.py, CPython 3.11.9, seed 20261218)
 * adds large mixed-sign anchors and 700 random rows checked byte-exactly
 * against to_str plus the property bundle. Tests never run Python.
 *
 * Public API only, plus the frozen internal layout (contract 2.1) for
 * canonical-form white-box assertions. */
#include "rnh_check.h"

/* RN-H-P-01: the frozen contract 3.2 table: every sign combination, exact
 * division (canonical +0 remainder), |b| > |a|, floor rounding away from
 * zero, zero dividend. Each row: div, mod, and divmod cross-consistency. */
static void test_frozen_sign_table(void) {
    static const struct {
        const char* a;
        const char* b;
        const char* q;
        const char* r;
    } t[] = {
        { "7",   "3",  "2",  "1"  },  /* python: 7 // 3 == 2; 7 % 3 == 1 */
        { "-7",  "3",  "-3", "2"  },  /* python: -7 // 3 == -3; -7 % 3 == 2 */
        { "7",   "-3", "-3", "-2" },  /* python: 7 // -3 == -3; 7 % -3 == -2 */
        { "-7",  "-3", "2",  "-1" },  /* python: -7 // -3 == 2; -7 % -3 == -1 */
        { "6",   "3",  "2",  "0"  },  /* python: 6 // 3 == 2; 6 % 3 == 0 (exact) */
        { "-6",  "3",  "-2", "0"  },  /* python: -6 // 3 == -2; -6 % 3 == 0 */
        { "3",   "5",  "0",  "3"  },  /* python: 3 // 5 == 0; 3 % 5 == 3 */
        { "-3",  "5",  "-1", "2"  },  /* python: -3 // 5 == -1 (floor(-0.6)) */
        { "3",   "-5", "-1", "-2" },  /* python: 3 // -5 == -1; 3 % -5 == -2 */
        { "-3",  "-5", "0",  "-3" },  /* python: -3 // -5 == 0; -3 % -5 == -3 */
    };
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        JValue a = rnh_parse(s, t[i].a);
        j_root_push(s, &a);
        JValue b = rnh_parse(s, t[i].b);
        JValue q, r, q2, r2;
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_div(s, a, b, &q), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        rnh_check_value_str(s, q, t[i].q);
        rnh_check_value_str(s, r, t[i].r);
        rnh_check_fresh(q, a, b);
        rnh_check_fresh(r, a, b);
        /* divmod(a,b) == (div(a,b), mod(a,b)) exactly (contract 3.1). */
        CHECK_RESULT(j_bigint_divmod(s, a, b, &q2, &r2), JR_OK);
        j_root_push(s, &q2);
        j_root_push(s, &r2);
        CHECK_C(j_bigint_cmp(s, q, q2) == 0);
        CHECK_C(j_bigint_cmp(s, r, r2) == 0);
        rnh_check_divmod_props(s, a, b, q, r);
        if (strcmp(t[i].r, "0") == 0) {
            const JBigInt* ri = (const JBigInt*)r.as.ptr;
            CHECK_C(ri->sign == 0 && ri->nlimbs == 1 &&
                    ri->limbs[0] == 0);       /* zero remainder is +0 */
        }
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-01/03: zero dividend and identity boundaries (contract 3.2):
 * div(a,1)==a, div(a,-1)==-a, mod(a,+-1)==0, div(a,a)==1, mod(a,a)==0,
 * div(0,b)==mod(0,b)==0. */
static void test_identity_boundaries(void) {
    static const char* a_values[] = {
        "0",
        "1",
        "-1",
        "9223372036854775807",             /* INT64_MAX */
        "-9223372036854775808",            /* INT64_MIN */
        "9223372036854775808",             /* 2^63 */
        "-9223372036854775809",            /* INT64_MIN - 1 */
        "18446744073709551616",            /* 2^64 */
        "-18446744073709551616",
        "10000000000000000000000000000000000000000",   /* 10^40 */
        "-99999999999999999999999999999999999999",
        "340282366920938463463374607431768211455",     /* 2^128 - 1 */
    };
    static const char* zero_b[] = { "3", "-3", "5", "-5",
                                    "100000000000000000000",
                                    "-100000000000000000000" };
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    JValue zero;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    zero = rnh_from_i64(s, 0);
    j_root_push(s, &zero);

    for (i = 0; i < sizeof zero_b / sizeof zero_b[0]; i++) {
        JValue b = rnh_parse(s, zero_b[i]);
        JValue q, r, q2, r2;
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_div(s, zero, b, &q), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, zero, b, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        rnh_check_value_str(s, q, "0");
        rnh_check_value_str(s, r, "0");
        CHECK_RESULT(j_bigint_divmod(s, zero, b, &q2, &r2), JR_OK);
        j_root_push(s, &q2);
        j_root_push(s, &r2);
        CHECK_C(j_bigint_cmp(s, q2, q) == 0 && j_bigint_cmp(s, r2, r) == 0);
        j_root_restore(s, mark);
    }

    for (i = 0; i < sizeof a_values / sizeof a_values[0]; i++) {
        JValue a = rnh_parse(s, a_values[i]);
        j_root_push(s, &a);
        JValue one = rnh_from_i64(s, 1);
        j_root_push(s, &one);
        JValue mone = rnh_from_i64(s, -1);
        j_root_push(s, &mone);
        JValue zero = rnh_from_i64(s, 0);
        JValue q, r;
        j_root_push(s, &zero);
        if (strcmp(a_values[i], "0") != 0) {
            /* div(a,a) == 1; mod(a,a) == 0 */
            CHECK_RESULT(j_bigint_div(s, a, a, &q), JR_OK);
            CHECK_RESULT(j_bigint_mod(s, a, a, &r), JR_OK);
            j_root_push(s, &q);
            j_root_push(s, &r);
            rnh_check_value_str(s, q, "1");
            rnh_check_value_str(s, r, "0");
            j_root_restore(s, mark);
            j_root_push(s, &a);            /* re-root after restore */
            j_root_push(s, &one);
            j_root_push(s, &mone);
            j_root_push(s, &zero);
        }
        /* div(a,1) == a (fresh object, same value) */
        CHECK_RESULT(j_bigint_div(s, a, one, &q), JR_OK);
        j_root_push(s, &q);
        rnh_check_fresh(q, a, one);
        CHECK_C(j_bigint_cmp(s, q, a) == 0);
        /* div(a,-1) == -a (exact negation) */
        CHECK_RESULT(j_bigint_div(s, a, mone, &q), JR_OK);
        j_root_push(s, &q);
        CHECK_C(j_bigint_cmp(s, q, j_bigint_sub(s, zero, a)) == 0);
        /* mod(a,1) == 0; mod(a,-1) == 0 */
        CHECK_RESULT(j_bigint_mod(s, a, one, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "0");
        CHECK_RESULT(j_bigint_mod(s, a, mone, &r), JR_OK);
        j_root_push(s, &r);
        rnh_check_value_str(s, r, "0");
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-03: the INT64_MIN // -1 trap: the result 2^63 is outside int64 and
 * must be produced exactly through the unsigned-magnitude path (no int64
 * negation anywhere), both for the parsed and the from_i64 operand. */
static void test_int64_min_trap(void) {
    JState* s = j_rt_new();
    size_t mark;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    {
        size_t bmark = j_root_mark(s);
        JValue ap = rnh_parse(s, "-9223372036854775808");
        j_root_push(s, &ap);
        JValue af = rnh_from_i64(s, INT64_MIN);
        j_root_push(s, &af);
        JValue mone = rnh_from_i64(s, -1);
        JValue qp, rp, qf, rf;
        j_root_push(s, &mone);
        CHECK_RESULT(j_bigint_div(s, ap, mone, &qp), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, ap, mone, &rp), JR_OK);
        CHECK_RESULT(j_bigint_div(s, af, mone, &qf), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, af, mone, &rf), JR_OK);
        j_root_push(s, &qp);
        j_root_push(s, &rp);
        j_root_push(s, &qf);
        j_root_push(s, &rf);
        /* python: -9223372036854775808 // -1 == 9223372036854775808 */
        rnh_check_value_str(s, qp, "9223372036854775808");
        rnh_check_value_str(s, qf, "9223372036854775808");
        CHECK_C(j_bigint_cmp(s, qp, qf) == 0);
        /* python: -9223372036854775808 % -1 == 0 */
        rnh_check_value_str(s, rp, "0");
        rnh_check_value_str(s, rf, "0");
        /* divmod agrees */
        {
            JValue q, r;
            CHECK_RESULT(j_bigint_divmod(s, af, mone, &q, &r), JR_OK);
            j_root_push(s, &q);
            j_root_push(s, &r);
            CHECK_C(j_bigint_cmp(s, q, qp) == 0);
            CHECK_C(j_bigint_cmp(s, r, rp) == 0);
        }
        /* floor division by 2^63-1 / 2^63 boundaries from the frozen table */
        {
            JValue mx = rnh_parse(s, "9223372036854775807");
            JValue q, r;
            j_root_push(s, &mx);
            CHECK_RESULT(j_bigint_div(s, af, mx, &q), JR_OK);
            CHECK_RESULT(j_bigint_mod(s, af, mx, &r), JR_OK);
            j_root_push(s, &q);
            j_root_push(s, &r);
            /* python: -2**63 // (2**63-1) == -2; -2**63 % (2**63-1)
             * == 9223372036854775806 */
            rnh_check_value_str(s, q, "-2");
            rnh_check_value_str(s, r, "9223372036854775806");
        }
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-02: cross-limb and large multi-sign anchors (contract 3.2). */
static void test_large_anchors(void) {
    JState* s = j_rt_new();
    size_t mark;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    {
        JValue a = rnh_parse(s, "18446744073709551615");       /* 2^64 - 1 */
        j_root_push(s, &a);
        JValue b = rnh_parse(s, "4294967296");                 /* 2^32 */
        JValue q, r;
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_div(s, a, b, &q), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        /* python: (2**64-1) // 2**32 == 4294967295 */
        rnh_check_value_str(s, q, "4294967295");
        /* python: (2**64-1) % 2**32 == 4294967295 */
        rnh_check_value_str(s, r, "4294967295");
        j_root_restore(s, mark);
    }
    {
        JValue a = rnh_parse(s, "10000000000000000000000000000000000000000");
        j_root_push(s, &a);
        JValue b = rnh_parse(s, "100000000000000000000");
        JValue q, r;
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_div(s, a, b, &q), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        /* python: 10**40 // 10**20 == 10**20; 10**40 % 10**20 == 0 */
        rnh_check_value_str(s, q, "100000000000000000000");
        rnh_check_value_str(s, r, "0");
        j_root_restore(s, mark);
    }
    {
        /* python: 2**130 + 12345 == 1361129467683753853853498429727072858169
         * python: (2**130 + 12345) // (2**64 - 1) == 73786976294838206468
         * python: (2**130 + 12345) % (2**64 - 1) == 12349
         * (cross-checked with CPython 3.11.9) */
        JValue a = rnh_parse(s, "1361129467683753853853498429727072858169");
        j_root_push(s, &a);
        JValue b = rnh_parse(s, "18446744073709551615");
        JValue q, r;
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_div(s, a, b, &q), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        rnh_check_value_str(s, q, "73786976294838206468");
        rnh_check_value_str(s, r, "12349");
        rnh_check_divmod_props(s, a, b, q, r);
        j_root_restore(s, mark);
    }
    {
        /* python: -(2**130 + 12345) // -(2**64 - 1) and remainder */
        JValue a = rnh_parse(s, "-1361129467683753853853498429727072858169");
        j_root_push(s, &a);
        JValue b = rnh_parse(s, "-18446744073709551615");
        JValue q, r;
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_div(s, a, b, &q), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        rnh_check_value_str(s, q, "73786976294838206468");
        rnh_check_value_str(s, r, "-12349");
        rnh_check_divmod_props(s, a, b, q, r);
        j_root_restore(s, mark);
    }
    {
        /* python: 123456789 * 10**30 + 987654321
         *       == 123456789000000000000000000000987654321
         * python: ... // 123456789 == 1000000000000000000000000000008
         * python: ... % 123456789 == 9 (cross-checked with CPython 3.11.9) */
        JValue a = rnh_parse(s, "123456789000000000000000000000987654321");
        j_root_push(s, &a);
        JValue b = rnh_parse(s, "123456789");
        JValue q, r;
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_div(s, a, b, &q), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        rnh_check_value_str(s, q, "1000000000000000000000000000008");
        rnh_check_value_str(s, r, "9");
        rnh_check_divmod_props(s, a, b, q, r);
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-01..03 + 12.0.1: full CPython-generated differential corpus
 * (frozen table rows included). Every row: exact to_str equality of q and r,
 * divmod cross-consistency, and the floor-division property bundle. */
static void test_python_differential(void) {
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    for (i = 0; i < RNH_PY_DIV_LEN; i++) {
        const RnhPyDiv* row = &RNH_PY_DIV[i];
        JValue a = rnh_parse(s, row->a);
        j_root_push(s, &a);
        JValue b = rnh_parse(s, row->b);
        JValue q, r, q2, r2;
        j_root_push(s, &b);
        CHECK_RESULT(j_bigint_div(s, a, b, &q), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        rnh_check_value_str(s, q, row->q);
        rnh_check_value_str(s, r, row->r);
        rnh_check_fresh(q, a, b);
        rnh_check_fresh(r, a, b);
        CHECK_RESULT(j_bigint_divmod(s, a, b, &q2, &r2), JR_OK);
        j_root_push(s, &q2);
        j_root_push(s, &r2);
        CHECK_C(j_bigint_cmp(s, q, q2) == 0);
        CHECK_C(j_bigint_cmp(s, r, r2) == 0);
        rnh_check_divmod_props(s, a, b, q, r);
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-04: random property bundle (>= 1000 groups, fixed seed): operand
 * families 0 / +-1 / +-2^k / 2^k+-1 / near-int64 / random decimals, all
 * four sign combinations. Only the universal invariants are asserted
 * (no external expected values needed). */
static void test_random_properties(void) {
    JState* s = j_rt_new();
    size_t mark;
    uint64_t st = UINT64_C(0x9E3779B97F4A7C15) ^ UINT64_C(20261218);
    char abuf[80];
    char bbuf[40];
    int iter;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    for (iter = 0; iter < 1200; iter++) {
        /* Iteration-scope slots: root-stack entries pushed inside the
         * operand-family case blocks must stay valid until the loop-end
         * restore (block-scoped addresses would dangle after the block). */
        JValue a_one = j_value_null();
        JValue a_kk = j_value_null();
        JValue a_sh = j_value_null();
        JValue a_d = j_value_null();
        JValue b_one = j_value_null();
        JValue b_kk = j_value_null();
        JValue b_sh = j_value_null();
        JValue b_d = j_value_null();
        JValue a, b, q, r, q2, r2;
        RnhSnap snap_a, snap_b;
        size_t imark;
        int family = (int)rnh_prng_below(&st, 10);
        /* --- operand a --- */
        if (family == 0) {
            a = rnh_from_i64(s, 0);
        } else if (family == 1) {
            a = rnh_from_i64(s, (int64_t)rnh_prng_below(&st, 2) ? -1 : 1);
        } else if (family == 2) {
            a = rnh_from_i64(s, INT64_MAX);
        } else if (family == 3) {
            a = rnh_from_i64(s, INT64_MIN);
        } else if (family == 4) {
            /* 2^k for k in 32..96 (cross-limb) */
            int64_t k = 32 + (int64_t)rnh_prng_below(&st, 65);
            a_one = rnh_from_i64(s, 1);
            j_root_push(s, &a_one);
            a_kk = rnh_from_i64(s, k);
            j_root_push(s, &a_kk);
            CHECK_RESULT(j_bigint_shl(s, a_one, a_kk, &a_sh), JR_OK);
            j_root_push(s, &a_sh);
            if (rnh_prng_below(&st, 4) == 0) {
                a_d = rnh_from_i64(s, 1);
                j_root_push(s, &a_d);
                a = rnh_prng_below(&st, 2) ? j_bigint_add(s, a_sh, a_d)
                                           : j_bigint_sub(s, a_sh, a_d);
            } else {
                a = a_sh;
            }
        } else {
            rnh_rand_decimal(&st, abuf, 36, true);
            a = rnh_parse(s, abuf);
        }
        j_root_push(s, &a);
        /* --- operand b (never zero; interesting divisors) --- */
        switch (rnh_prng_below(&st, 6)) {
        case 0: b = rnh_from_i64(s, 1); break;
        case 1: b = rnh_from_i64(s, -1); break;
        case 2: b = rnh_from_i64(s, INT64_MAX); break;
        case 3: b = rnh_from_i64(s, INT64_MIN); break;
        case 4: {
            int64_t k = 1 + (int64_t)rnh_prng_below(&st, 64);
            b_one = rnh_from_i64(s, 1);
            j_root_push(s, &b_one);
            b_kk = rnh_from_i64(s, k);
            j_root_push(s, &b_kk);
            CHECK_RESULT(j_bigint_shl(s, b_one, b_kk, &b_sh), JR_OK);
            j_root_push(s, &b_sh);
            if (rnh_prng_below(&st, 2)) {
                b_d = rnh_from_i64(s, 1);
                j_root_push(s, &b_d);
                b = j_bigint_sub(s, b_sh, b_d);  /* 2^k - 1 */
            } else {
                b = b_sh;
            }
            break;
        }
        default:
            rnh_rand_decimal(&st, bbuf, 12, true);
            b = rnh_parse(s, bbuf);
            break;
        }
        j_root_push(s, &b);
        rnh_snap(a, &snap_a);
        rnh_snap(b, &snap_b);
        imark = j_root_mark(s);
        CHECK_RESULT(j_bigint_div(s, a, b, &q), JR_OK);
        CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_OK);
        j_root_push(s, &q);
        j_root_push(s, &r);
        rnh_canonical(q);
        rnh_canonical(r);
        rnh_check_fresh(q, a, b);
        rnh_check_fresh(r, a, b);
        CHECK_RESULT(j_bigint_divmod(s, a, b, &q2, &r2), JR_OK);
        j_root_push(s, &q2);
        j_root_push(s, &r2);
        CHECK_C(j_bigint_cmp(s, q, q2) == 0);
        CHECK_C(j_bigint_cmp(s, r, r2) == 0);
        rnh_check_divmod_props(s, a, b, q, r);
        /* operands unchanged (bitwise limb snapshots) */
        CHECK_C(rnh_snap_eq(&snap_a, a));
        CHECK_C(rnh_snap_eq(&snap_b, b));
        rnh_snap_free(&snap_a);
        rnh_snap_free(&snap_b);
        j_root_restore(s, imark);
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-N-01: b == 0 -> JR_ERR_DIV_ZERO for div/mod/divmod with zero side
 * effects (contract 9.3): no GC object created, out sentinels untouched,
 * operands bitwise unchanged; repeated under GC stress (contract 9.3.4:
 * zero allocation means the stress collection never even triggers). */
static void test_div_by_zero_side_effects(void) {
    JState* s = j_rt_new();
    size_t mark;
    RnhSnap sa, sb;
    JValue a, b;
    int stress;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    a = rnh_parse(s, "123456789012345678901234567890123456789");
    j_root_push(s, &a);
    b = rnh_parse(s, "0");
    j_root_push(s, &b);
    rnh_snap(a, &sa);
    rnh_snap(b, &sb);
    for (stress = 0; stress <= 1; stress++) {
        JValue q = rnh_sentinel();
        JValue r = rnh_sentinel();
        JValue q2 = rnh_sentinel();
        JValue r2 = rnh_sentinel();
        size_t c0;
        j_gc_set_stress(s, stress != 0);
        c0 = j_gc_object_count(s);
        CHECK_RESULT(j_bigint_div(s, a, b, &q), JR_ERR_DIV_ZERO);
        CHECK_RESULT(j_bigint_mod(s, a, b, &r), JR_ERR_DIV_ZERO);
        CHECK_RESULT(j_bigint_divmod(s, a, b, &q2, &r2), JR_ERR_DIV_ZERO);
        CHECK_C(j_gc_object_count(s) == c0);       /* no object created */
        rnh_expect_untouched(q);
        rnh_expect_untouched(r);
        rnh_expect_untouched(q2);
        rnh_expect_untouched(r2);
        CHECK_C(rnh_snap_eq(&sa, a) && rnh_snap_eq(&sb, b));
        /* the zero dividend works too (a == 0 is not an error) */
        {
            JValue zero = rnh_from_i64(s, 0);
            JValue zq;
            j_root_push(s, &zero);
            CHECK_RESULT(j_bigint_div(s, zero, a, &zq), JR_OK);
            j_root_push(s, &zq);
            rnh_check_value_str(s, zq, "0");
            j_root_restore(s, mark);
            j_root_push(s, &a);
            j_root_push(s, &b);
        }
        j_gc_set_stress(s, false);
        g_checks++;
    }
    rnh_snap_free(&sa);
    rnh_snap_free(&sb);
    j_root_restore(s, mark);
    j_rt_free(s);
}

int main(void) {
    rnh_quiet_abort();
    test_frozen_sign_table();
    test_identity_boundaries();
    test_int64_min_trap();
    test_large_anchors();
    test_python_differential();
    test_random_properties();
    test_div_by_zero_side_effects();
    return rnh_report("test_rnh_divmod");
}
