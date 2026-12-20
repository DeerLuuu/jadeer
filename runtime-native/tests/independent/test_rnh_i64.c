/* Independent RN-H verification: i64 range conversion (fits_i64 / to_i64).
 *
 * Contract: docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md (frozen
 * round 1). Criteria covered here: RN-H-P-16 (boundary table and random
 * int64 full-domain sampling: fits_i64 iff to_i64 == JR_OK; round-trips),
 * RN-H-P-17 (exact boundary values, INT64_MIN via the unsigned magnitude
 * path, zero-allocation accessor behavior), RN-H-N-05 (out-of-range ->
 * JR_ERR_RANGE, *out sentinel untouched, zero objects). Also regresses the
 * RN-A constructor pair: from_i64 stays the exact inverse of to_i64.
 *
 * Public API only, plus the frozen internal layout (contract 2.1) for
 * canonical-form white-box assertions.
 */
#include "rnh_check.h"

/* RN-H-P-16/17/N-05: the frozen boundary table (contract 7.1). */
static void test_boundary_table(void) {
    static const struct {
        const char* text;
        bool fits;
        const char* exact;      /* decimal form of the expected int64 */
    } t[] = {
        { "0", true, "0" },
        { "1", true, "1" },
        { "-1", true, "-1" },
        { "9223372036854775807", true, "9223372036854775807" },
        { "-9223372036854775808", true, "-9223372036854775808" },
        { "9223372036854775808", false, NULL },       /* 2^63 / INT64_MAX+1 */
        { "-9223372036854775809", false, NULL },      /* INT64_MIN - 1 */
        { "1267650600228229401496703205376", false, NULL },   /* 2^100 */
        { "-1267650600228229401496703205376", false, NULL },  /* -2^100 */
        { "18446744073709551615", false, NULL },      /* 2^64 - 1 */
        { "340282366920938463463374607431768211455", false, NULL },
    };
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        JValue v = rnh_parse(s, t[i].text);
        int64_t out = INT64_C(-424242424242);
        size_t c0;
        j_root_push(s, &v);
        c0 = j_gc_object_count(s);
        /* fits_i64 <=> to_i64 == JR_OK (contract 7.1) */
        CHECK_C(j_bigint_fits_i64(s, v) == t[i].fits);
        CHECK_C(j_gc_object_count(s) == c0);          /* no allocation */
        if (t[i].fits) {
            CHECK_RESULT(j_bigint_to_i64(s, v, &out), JR_OK);
            CHECK_C(j_gc_object_count(s) == c0);      /* no allocation */
            /* exact decimal agreement both directions */
            {
                char buf[32];
                CHECK_C(snprintf(buf, sizeof buf, "%lld",
                                 (long long)out) > 0);
                CHECK_C(strcmp(buf, t[i].exact) == 0);
            }
            {
                JValue back = rnh_from_i64(s, out);
                j_root_push(s, &back);
                CHECK_C(j_bigint_cmp(s, back, v) == 0);
                j_root_restore(s, mark);
                j_root_push(s, &v);                   /* re-root after pop */
            }
        } else {
            JResult rr = j_bigint_to_i64(s, v, &out);
            CHECK_C(rr == JR_ERR_RANGE);
            CHECK_C(j_gc_object_count(s) == c0);
            CHECK_C(out == INT64_C(-424242424242));   /* sentinel untouched */
        }
        j_root_restore(s, mark);
    }
    /* INT64_MIN bit pattern exactness (contract 7.1: 0x8000000000000000,
     * produced via the unsigned magnitude path, no int64 negation). */
    {
        JValue v = rnh_from_i64(s, INT64_MIN);
        int64_t out = 0;
        j_root_push(s, &v);
        CHECK_RESULT(j_bigint_to_i64(s, v, &out), JR_OK);
        CHECK_C(out == INT64_MIN);
        CHECK_C((uint64_t)out == UINT64_C(0x8000000000000000));
        rnh_check_value_str(s, v, "-9223372036854775808");
        j_root_restore(s, mark);
    }
    {
        JValue v = rnh_from_i64(s, INT64_MAX);
        int64_t out = 0;
        j_root_push(s, &v);
        CHECK_RESULT(j_bigint_to_i64(s, v, &out), JR_OK);
        CHECK_C(out == INT64_MAX);
        CHECK_C((uint64_t)out == UINT64_C(0x7FFFFFFFFFFFFFFF));
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-16/17: random int64 full-domain sampling (fixed seed). Every
 * sampled v: from_i64(v) fits, to_i64 exact, parse(decimal(v)) agrees by
 * cmp, and the from_i64(to_i64(x)) round-trip is exact. */
static int64_t rnh_rand_i64(uint64_t* st) {
    uint64_t u = rnh_prng_next(st);
    uint64_t m = ~(uint64_t)0 * (u & 1u);   /* all-ones when u is odd */
    return (int64_t)((u >> 1) ^ m);         /* bijective onto int64 */
}

static void test_random_sampling(void) {
    JState* s = j_rt_new();
    size_t mark;
    uint64_t st = UINT64_C(0x1D872B7A1B56F4DA) ^ UINT64_C(20261218);
    int iter;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    for (iter = 0; iter < 2000; iter++) {
        int64_t v = rnh_rand_i64(&st);
        char buf[32];
        JValue x1, x2;
        int64_t out = 0;
        size_t imark;
        CHECK_C(snprintf(buf, sizeof buf, "%lld", (long long)v) > 0);
        x1 = rnh_from_i64(s, v);
        j_root_push(s, &x1);
        imark = j_root_mark(s);
        x2 = rnh_parse(s, buf);
        j_root_push(s, &x2);
        CHECK_C(j_bigint_fits_i64(s, x1));
        CHECK_C(j_bigint_fits_i64(s, x2));
        CHECK_RESULT(j_bigint_to_i64(s, x1, &out), JR_OK);
        CHECK_C(out == v);
        out = 0;
        CHECK_RESULT(j_bigint_to_i64(s, x2, &out), JR_OK);
        CHECK_C(out == v);
        CHECK_C(j_bigint_cmp(s, x1, x2) == 0);
        {
            JValue back = rnh_from_i64(s, out);
            j_root_push(s, &back);
            CHECK_C(j_bigint_cmp(s, back, x2) == 0);  /* round trip */
        }
        j_root_restore(s, imark);
        j_root_restore(s, mark);
    }
    /* Adjacent out-of-range sweeps: 2^63 + k and -(2^63) - k. */
    {
        JValue edge = rnh_parse(s, "9223372036854775808");    /* 2^63 */
        JValue negedge = rnh_parse(s, "-9223372036854775808"); /* -2^63 */
        int64_t k;
        j_root_push(s, &edge);
        j_root_push(s, &negedge);
        for (k = 1; k <= 200; k++) {
            JValue d = rnh_from_i64(s, k);
            JValue hi, lo;
            int64_t out = INT64_C(-777);
            j_root_push(s, &d);
            hi = j_bigint_add(s, edge, d);
            j_root_push(s, &hi);
            lo = j_bigint_sub(s, negedge, d);
            j_root_push(s, &lo);
            CHECK_C(!j_bigint_fits_i64(s, hi));
            CHECK_RESULT(j_bigint_to_i64(s, hi, &out), JR_ERR_RANGE);
            CHECK_C(out == INT64_C(-777));
            CHECK_C(!j_bigint_fits_i64(s, lo));
            out = INT64_C(-777);
            CHECK_RESULT(j_bigint_to_i64(s, lo, &out), JR_ERR_RANGE);
            CHECK_C(out == INT64_C(-777));
            j_root_restore(s, mark);
            j_root_push(s, &edge);
            j_root_push(s, &negedge);
        }
        j_root_restore(s, mark);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-H-P-17: fits_i64 / to_i64 never allocate (contract 7.1) -- verified by
 * object counts across thousands of calls on pre-existing values. */
static void test_zero_allocation(void) {
    JState* s = j_rt_new();
    size_t mark;
    size_t i;
    CHECK(s != NULL);
    mark = j_root_mark(s);
    {
        static const char* texts[] = {
            "0", "1", "-1", "9223372036854775807", "-9223372036854775808",
            "9223372036854775808", "-1267650600228229401496703205376",
        };
        JValue vals[7];
        size_t c0;
        int64_t out;
        for (i = 0; i < sizeof texts / sizeof texts[0]; i++) {
            vals[i] = rnh_parse(s, texts[i]);
            j_root_push(s, &vals[i]);
        }
        c0 = j_gc_object_count(s);
        for (i = 0; i < 2000; i++) {
            for (size_t k = 0; k < sizeof texts / sizeof texts[0]; k++) {
                (void)j_bigint_fits_i64(s, vals[k]);
                (void)j_bigint_to_i64(s, vals[k], &out);
            }
        }
        CHECK_C(j_gc_object_count(s) == c0);   /* 14000 calls, no objects */
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

int main(void) {
    rnh_quiet_abort();
    test_boundary_table();
    test_random_sampling();
    test_zero_allocation();
    return rnh_report("test_rnh_i64");
}
