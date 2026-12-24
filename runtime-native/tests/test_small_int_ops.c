/* t3 SI contract tests: the SI-O operator/promotion matrix (contract
 * section 7.2) over all four representation combinations I-I / I-B / B-I /
 * B-B, plus a fixed-seed differential fuzz that requires every combination
 * of the same values to agree exactly.
 *
 * I = JV_INT immediate, B = the same value forced into a canonical
 * JV_BIGINT object, BB = a value outside int64.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "jadeer_rt.h"
#include "../src/runtime_internal.h"

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

static JValue force_bigint_obj(JState* s, int64_t v) {
    JBigInt* obj;
    int32_t sign = (v < 0) ? 1 : 0;
    uint64_t mag = j_int_i64_magnitude(v);
    size_t nl = (mag >> 32) ? 2u : 1u;
    uint32_t* limbs;
    JValue r;
    limbs = (uint32_t*)malloc(nl * sizeof(uint32_t));
    CHECK(limbs != NULL);
    limbs[0] = (uint32_t)mag;
    if (nl > 1) limbs[1] = (uint32_t)(mag >> 32);
    j_gc_account(s, nl * sizeof(uint32_t));
    obj = (JBigInt*)gc_alloc_object(s, OBJ_BIGINT, sizeof(JBigInt));
    obj->sign = (mag == 0) ? 0 : sign;
    obj->nlimbs = nl;
    obj->limbs = limbs;
    r.tag = JV_BIGINT;
    r.as.ptr = obj;
    return r;
}

static JValue parse_ok(JState* s, const char* text) {
    JValue v = j_value_null();
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return v;
}

/* The int64 edge value set (contract appendix C, i64 slice). */
static const int64_t V[] = {
    INT64_MIN, INT64_MIN + 1, INT64_MIN + 2,
    -9223372036854775807LL,
    INT64_MAX - 1, INT64_MAX,
    -2, -1, 0, 1, 2, -7, 7, -63, 63, -64, 64, -99, 99, -100, 100,
    -255, 255, -256, 256, -65535, 65535, -65536, 65536,
    INT32_MIN, INT32_MIN - INT64_C(1), INT32_MAX, INT64_C(2147483648),
    INT64_C(4294967295), INT64_C(4294967296), INT64_C(4294967297),
    INT64_C(9007199254740991), INT64_C(9007199254740992),
    INT64_C(9007199254740993),
    -INT64_C(4294967296), INT64_C(4611686018427387904),   /* 2^62 */
    -(INT64_C(1) << 62), INT64_C(4611686018427387903),    /* 2^62 - 1 */
    -(INT64_C(1) << 62) - 1,
};
static const size_t NV = sizeof V / sizeof V[0];

/* Sign helper for value checks (either representation). */
static int rnh_sign_val(JState* s, JValue v) {
    (void)s;
    if (v.tag == JV_INT) return (v.as.i > 0) - (v.as.i < 0);
    if (((const JBigInt*)v.as.ptr)->nlimbs == 1 &&
        ((const JBigInt*)v.as.ptr)->limbs[0] == 0) {
        return 0;
    }
    return ((const JBigInt*)v.as.ptr)->sign ? -1 : 1;
}

static JValue bmin_of(JState* s, int64_t v) {
    return force_bigint_obj(s, v);
}

static JResult j_lang_value_eq2(JState* s, JValue a, JValue b, bool* out) {
    return j_lang_value_eq(s, a, b, 0, out);
}

/* Value equality of a result against an int64 expectation: the tag must be
 * JV_INT exactly when the value fits (normal-form assertion N1). */
static void expect_i64(JState* s, JValue v, int64_t want) {
    CHECK(j_value_is_int(v));
    if (v.tag == JV_INT) {
        if (v.as.i != want) {
            fprintf(stderr,
                    "expect_i64 mismatch: got %lld want %lld\n",
                    (long long)v.as.i, (long long)want);
            exit(1);
        }
        CHECK(v.as.i == want);
    } else {
        int64_t got = 0;
        CHECK(j_bigint_to_i64(s, v, &got) == JR_OK);
        CHECK(got == want);
    }
}

static void expect_cmp_i64(JState* s, JValue v, int64_t want) {
    CHECK(j_value_is_int(v));
    CHECK(j_bigint_cmp(s, v, j_value_int(want)) == 0);
    if (v.tag == JV_BIGINT) {
        CHECK(!j_bigint_fits_i64(s, v));
    }
}

static void expect_big_text(JState* s, JValue v, const char* text) {
    CHECK(v.tag == JV_BIGINT);
    {
        size_t need = j_bigint_to_str_size(s, v);
        char* buf = (char*)malloc(need);
        CHECK(buf != NULL);
        CHECK(j_bigint_to_str(s, v, buf, need) == JR_OK);
        if (strcmp(buf, text) != 0) {
            fprintf(stderr, "big text mismatch: expected %s got %s\n", text,
                    buf);
            exit(1);
        }
        free(buf);
    }
}

/* ---- add / sub / mul: four combinations, overflow promotion ------------- */

/* Normal-form expectation: the exact result of an add/sub computed
 * independently on sign/magnitude u64 arithmetic.  `carry` is the u64
 * magnitude-add overflow (a value above 2^64 - 1 -> two limbs). */
static void expect_exact(JState* s, JValue v, int32_t sign, uint64_t mag,
                         int carry) {
    if (!carry && j_int_magnitude_fits_i64(sign, mag)) {
        CHECK(v.tag == JV_INT);
        CHECK(v.as.i == j_int_i64_from_magnitude(sign, mag));
        return;
    }
    if (v.tag != JV_BIGINT) {
        fprintf(stderr,
                "expect_exact mismatch: expected BigInt (sign=%d mag=%llu "
                "carry=%d) got tag=%d val=%lld\n",
                (int)sign, (unsigned long long)mag, carry, (int)v.tag,
                (v.tag == JV_INT) ? (long long)v.as.i : (long long)-999);
        exit(1);
    }
    CHECK(v.tag == JV_BIGINT);
    {
        uint64_t lo = mag;
        uint64_t hi = (uint64_t)carry;
        /* Compare against a forced BigInt object of the same magnitude. */
        JBigInt* obj;
        size_t nl = hi ? 3u : ((mag >> 32) ? 2u : 1u);
        uint32_t* limbs = (uint32_t*)malloc(nl * sizeof(uint32_t));
        CHECK(limbs != NULL);
        limbs[0] = (uint32_t)lo;
        limbs[1] = (uint32_t)(lo >> 32);
        if (nl > 2) limbs[2] = (uint32_t)hi;
        j_gc_account(s, nl * sizeof(uint32_t));
        obj = (JBigInt*)gc_alloc_object(s, OBJ_BIGINT, sizeof(JBigInt));
        obj->sign = (lo == 0 && hi == 0) ? 0 : sign;
        obj->nlimbs = nl;
        obj->limbs = limbs;
        {
            JValue e;
            e.tag = JV_BIGINT;
            e.as.ptr = obj;
            CHECK(j_bigint_cmp(s, v, e) == 0);
        }
    }
}

static void test_add_sub_mul_matrix(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    for (size_t i = 0; i < NV; ++i) {
        for (size_t k = 0; k < NV; ++k) {
            int64_t a = V[i];
            int64_t b = V[k];
            JValue av = j_value_int(a);
            JValue bv = j_value_int(b);
            JValue ab = force_bigint_obj(s, a);
            JValue bb = force_bigint_obj(s, b);
            JValue combo[4][2];
            combo[0][0] = av; combo[0][1] = bv;   /* I-I */
            combo[1][0] = av; combo[1][1] = bb;   /* I-B */
            combo[2][0] = ab; combo[2][1] = bv;   /* B-I */
            combo[3][0] = ab; combo[3][1] = bb;   /* B-B */
            for (int c = 0; c < 4; ++c) {
                /* Exact add/sub expectation on independent u64 magnitude
                 * arithmetic (no wraparound tricks: handles values above
                 * int64 via the carry limb). */
                int sa = (a < 0) ? 1 : 0;
                int sb = (b < 0) ? 1 : 0;
                uint64_t ma = j_int_i64_magnitude(a);
                uint64_t mb = j_int_i64_magnitude(b);
                uint64_t mag;
                int32_t rs;
                int carry = 0;
                JValue r;
                /* add */
                if (sa == sb) {
                    mag = ma + mb;
                    carry = (mag < ma) ? 1 : 0; /* u64 overflow -> 2^64+ */
                    rs = (int32_t)sa;
                } else if (ma >= mb) {
                    mag = ma - mb;
                    rs = (int32_t)sa;
                } else {
                    mag = mb - ma;
                    rs = (int32_t)sb;
                }
                r = j_bigint_add(s, combo[c][0], combo[c][1]);
                expect_exact(s, r, rs, mag, carry);
                /* sub = add with the sign of b flipped (zero keeps +). */
                carry = 0;
                if (b != 0) sb = !sb;
                if (sa == sb) {
                    mag = ma + mb;
                    carry = (mag < ma) ? 1 : 0;
                    rs = (int32_t)sa;
                } else if (ma >= mb) {
                    mag = ma - mb;
                    rs = (int32_t)sa;
                } else {
                    mag = mb - ma;
                    rs = (int32_t)sb;
                }
                r = j_bigint_sub(s, combo[c][0], combo[c][1]);
                expect_exact(s, r, rs, mag, carry);
                /* mul: only assert on the no-UB pairs via i64 math where the
                 * exact product fits; the promotion cases use magnitude
                 * checks below. */
                r = j_bigint_mul(s, combo[c][0], combo[c][1]);
                {
                    /* Independent exact expectation via magnitude split:
                     * compute the product of magnitudes and compare via cmp
                     * with a parsed literal when the product overflows. */
                    int msa = (a < 0), msb = (b < 0);
                    uint64_t mma = j_int_i64_magnitude(a);
                    uint64_t mmb = j_int_i64_magnitude(b);
                    uint64_t lo = mma * mmb;
                    int ovf = (mma != 0 && lo / mma != mmb);
                    if (!ovf) {
                        int32_t rs = (int32_t)(msa ^ msb);
                        if (j_int_magnitude_fits_i64(rs, lo)) {
                            expect_i64(s, r,
                                       j_int_i64_from_magnitude(rs, lo));
                        } else {
                            /* magnitude fits u64 but not i64: exact decimal
                             * via u64 -> string. */
                            char dec[32];
                            char* p = dec + sizeof dec - 1;
                            uint64_t m = lo;
                            *p = '\0';
                            do {
                                *--p = (char)('0' + (m % 10u));
                                m /= 10u;
                            } while (m);
                            if (rs) *--p = '-';
                            expect_big_text(s, r, p);
                        }
                    } else {
                        /* verify by divmod identity: r == a*b via
                         * (a*b)/b == a and sign consistency, using the
                         * runtime's own big division (semantics anchored by
                         * the anchor tests). */
                        JValue q = j_value_null();
                        CHECK(j_bigint_div(s, r, combo[c][1], &q) == JR_OK);
                        expect_cmp_i64(s, q, a);
                        if (a != 0 && b != 0) {
                            int neg = (a < 0) != (b < 0);
                            CHECK(rnh_sign_val(s, r) == (neg ? -1 : 1));
                        }
                    }
                }
            }
        }
    }
    /* Named promotion anchors from the contract. */
    {
        JValue imax = j_value_int(INT64_MAX);
        JValue imin = j_value_int(INT64_MIN);
        JValue one = j_value_int(1);
        JValue mone = j_value_int(-1);
        JValue two = j_value_int(2);
        JValue zero = j_value_int(0);
        JValue r;
        r = j_bigint_add(s, imax, one);
        expect_big_text(s, r, "9223372036854775808");
        r = j_bigint_sub(s, imin, one);
        expect_big_text(s, r, "-9223372036854775809");
        r = j_bigint_mul(s, imax, two);
        expect_big_text(s, r, "18446744073709551614");
        r = j_bigint_mul(s, imin, mone);
        expect_big_text(s, r, "9223372036854775808");
        r = j_bigint_add(s, imin, imin);
        expect_big_text(s, r, "-18446744073709551616");
        /* x + (-x) == 0 including INT64_MIN. */
        r = j_bigint_add(s, imax, j_bigint_sub(s, zero, imax));
        expect_i64(s, r, 0);
        r = j_bigint_add(s, imin, j_bigint_sub(s, zero, imin));
        expect_i64(s, r, 0);
        /* B(2^62) * I(2) -> B(2^63); B(2^63) // I(2) -> I(2^62);
         * B(2^63) * I(0) -> I 0. */
        JValue b62 = parse_ok(s, "4611686018427387904");
        JValue b63 = parse_ok(s, "9223372036854775808");
        r = j_bigint_mul(s, b62, two);
        CHECK(r.tag == JV_BIGINT);
        CHECK(j_bigint_cmp(s, r, parse_ok(s, "9223372036854775808")) == 0);
        {
            JValue q = j_value_null();
            CHECK(j_bigint_div(s, b63, two, &q) == JR_OK);
            expect_i64(s, q, (int64_t)(INT64_C(1) << 62));
            r = j_bigint_mul(s, b63, zero);
            expect_i64(s, r, 0);
        }
        /* BB - BB == 0 -> I 0. */
        {
            JValue big1 = parse_ok(s, "123456789012345678901234567890");
            JValue big2 = parse_ok(s, "123456789012345678901234567890");
            r = j_bigint_sub(s, big1, big2);
            expect_i64(s, r, 0);
        }
        /* INT64_MIN - 1 + 1 -> I(INT64_MIN) (demotion). */
        {
            JValue m1 = parse_ok(s, "-9223372036854775809");
            r = j_bigint_add(s, m1, one);
            expect_i64(s, r, INT64_MIN);
        }
    }
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* ---- floordiv / mod / pow anchors ---------------------------------------- */

static void test_divmod_pow(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        static const struct { int64_t a, b, q, r; } rows[] = {
            {7, 3, 2, 1}, {-7, 3, -3, 2}, {7, -3, -3, -2}, {-7, -3, 2, -1},
            {6, 3, 2, 0}, {-6, 3, -2, 0}, {3, 5, 0, 3}, {-3, 5, -1, 2},
            {3, -5, -1, -2}, {-3, -5, 0, -3}, {0, 5, 0, 0}, {0, -5, 0, 0},
            {1, 1, 1, 0}, {-1, 1, -1, 0}, {-1, -1, 1, 0},
            {INT64_MIN, 3, -3074457345618258603, 1},
            {INT64_MIN, 2, -4611686018427387904, 0},
        };
        size_t i;
        for (i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
            JValue combos[4][2];
            combos[0][0] = j_value_int(rows[i].a);
            combos[0][1] = j_value_int(rows[i].b);
            combos[1][0] = j_value_int(rows[i].a);
            combos[1][1] = force_bigint_obj(s, rows[i].b);
            combos[2][0] = force_bigint_obj(s, rows[i].a);
            combos[2][1] = j_value_int(rows[i].b);
            combos[3][0] = force_bigint_obj(s, rows[i].a);
            combos[3][1] = force_bigint_obj(s, rows[i].b);
            for (int c = 0; c < 4; ++c) {
                JValue q = j_value_float(1.0);
                JValue r = j_value_float(1.0);
                CHECK(j_bigint_divmod(s, combos[c][0], combos[c][1], &q,
                                      &r) == JR_OK);
                expect_i64(s, q, rows[i].q);
                expect_i64(s, r, rows[i].r);
                CHECK(j_bigint_div(s, combos[c][0], combos[c][1], &q) == JR_OK);
                expect_i64(s, q, rows[i].q);
                CHECK(j_bigint_mod(s, combos[c][0], combos[c][1], &r) == JR_OK);
                expect_i64(s, r, rows[i].r);
            }
        }
    }
    /* INT64_MIN // -1 and % -1 in all four combinations. */
    {
        JValue imin = j_value_int(INT64_MIN);
        JValue bmin = force_bigint_obj(s, INT64_MIN);
        JValue mone = j_value_int(-1);
        JValue bmone = force_bigint_obj(s, -1);
        JValue pairs[4][2];
        pairs[0][0] = imin; pairs[0][1] = mone;
        pairs[1][0] = imin; pairs[1][1] = bmone;
        pairs[2][0] = bmin; pairs[2][1] = mone;
        pairs[3][0] = bmin; pairs[3][1] = bmone;
        for (int c = 0; c < 4; ++c) {
            JValue q = j_value_null();
            JValue r = j_value_null();
            CHECK(j_bigint_div(s, pairs[c][0], pairs[c][1], &q) == JR_OK);
            expect_big_text(s, q, "9223372036854775808");
            CHECK(j_bigint_mod(s, pairs[c][0], pairs[c][1], &r) == JR_OK);
            expect_i64(s, r, 0);
        }
    }
    /* pow anchors (contract 7.2 item 4). */
    {
        static const struct { int64_t base; int64_t exp; const char* res;
                              bool fits; } rows[] = {
            {2, 62, "4611686018427387904", true},
            {2, 63, "9223372036854775808", false},
            {2, 64, "18446744073709551616", false},
            {-2, 63, "-9223372036854775808", true},
            {-2, 62, "4611686018427387904", true},
            {0, 0, "1", true},
            {0, 5, "0", true},
            {1, INT64_MAX, "1", true},
            {-1, INT64_MAX, "-1", true},
            {-1, INT64_MAX - 1, "1", true},
            {3, 40, "12157665459056928801", false},
        };
        size_t i;
        for (i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
            JValue r = j_value_null();
            CHECK(j_bigint_pow(s, j_value_int(rows[i].base),
                               j_value_int(rows[i].exp), &r) == JR_OK);
            {
                size_t need = j_bigint_to_str_size(s, r);
                char* buf = (char*)malloc(need);
                CHECK(buf != NULL);
                CHECK(j_bigint_to_str(s, r, buf, need) == JR_OK);
                CHECK(strcmp(buf, rows[i].res) == 0);
                free(buf);
            }
            /* Normal form: the representation follows the value range. */
            CHECK(j_value_is_int(r));
            CHECK((r.tag == JV_INT) == rows[i].fits);
        }
        /* |base| == 1 with a huge exponent short-circuits (no RANGE). */
        {
            JValue huge_even = parse_ok(s, "1000000000000000000000000000000");
            JValue huge_odd = parse_ok(s, "1000000000000000000000000000001");
            JValue r = j_value_null();
            CHECK(j_bigint_pow(s, j_value_int(1), huge_even, &r) == JR_OK);
            expect_i64(s, r, 1);
            CHECK(j_bigint_pow(s, j_value_int(1), huge_odd, &r) == JR_OK);
            expect_i64(s, r, 1);
            CHECK(j_bigint_pow(s, j_value_int(-1), huge_even, &r) == JR_OK);
            expect_i64(s, r, 1);
            CHECK(j_bigint_pow(s, j_value_int(-1), huge_odd, &r) == JR_OK);
            expect_i64(s, r, -1);
        }
        /* errors: negative exponent -> BAD_VALUE; over-limit -> RANGE. */
        {
            JValue r = j_value_float(3.25);
            CHECK(j_bigint_pow(s, j_value_int(2), j_value_int(-1), &r) ==
                  JR_ERR_BAD_VALUE);
            CHECK(r.tag == JV_FLOAT && r.as.f == 3.25);
            CHECK(j_bigint_pow(s, j_value_int(-2),
                               parse_ok(s, "-3"), &r) == JR_ERR_BAD_VALUE);
            CHECK(r.tag == JV_FLOAT && r.as.f == 3.25);
        }
        /* 2**1000000000 -> RANGE: the frozen a-priori pre-check fires
         * (6.25e7 limbs > J_BIGINT_MAX_LIMBS) before any computation. */
        {
            JValue sink = j_value_float(1.0);
            CHECK(j_bigint_pow(s, j_value_int(2), parse_ok(s, "1000000000"),
                               &sink) == JR_ERR_RANGE);
        }
    }
    j_rt_free(s);
}

/* ---- shifts / bit ops anchors --------------------------------------------- */

static void test_shifts_bits(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        JValue r = j_value_null();
        JValue imin = j_value_int(INT64_MIN);
        JValue imax = j_value_int(INT64_MAX);
        JValue mone = j_value_int(-1);
        JValue one = j_value_int(1);
        JValue zero = j_value_int(0);
        /* inv */
        expect_cmp_i64(s, j_bigint_inv(s, imin), INT64_MAX);
        expect_cmp_i64(s, j_bigint_inv(s, imax), INT64_MIN);
        expect_cmp_i64(s, j_bigint_inv(s, zero), -1);
        /* and/or/xor immediates */
        expect_cmp_i64(s, j_bigint_and(s, imin, mone), INT64_MIN);
        expect_cmp_i64(s, j_bigint_or(s, imin, one), INT64_MIN + 1);
        expect_cmp_i64(s, j_bigint_xor(s, mone, imax), INT64_MIN);
        /* mixed BigInt operand */
        {
            JValue b70 = parse_ok(s, "1180591620717411303424"); /* 2^70 */
            JValue r2 = j_bigint_and(s, b70, mone);
            CHECK(r2.tag == JV_BIGINT);
            CHECK(j_bigint_cmp(s, r2, b70) == 0);
            r2 = j_bigint_or(s, b70, one);
            expect_big_text(s, r2, "1180591620717411303425");
            r2 = j_bigint_xor(s, b70, b70);
            expect_i64(s, r2, 0);
        }
        /* shl anchors */
        CHECK(j_bigint_shl(s, one, j_value_int(62), &r) == JR_OK);
        expect_cmp_i64(s, r, (INT64_C(1) << 62));
        CHECK(j_bigint_shl(s, one, j_value_int(63), &r) == JR_OK);
        expect_big_text(s, r, "9223372036854775808");
        CHECK(j_bigint_shl(s, mone, j_value_int(63), &r) == JR_OK);
        expect_cmp_i64(s, r, INT64_MIN);
        CHECK(j_bigint_shl(s, j_value_int(-2), j_value_int(62), &r) == JR_OK);
        expect_cmp_i64(s, r, INT64_MIN);
        CHECK(j_bigint_shl(s, j_value_int(3), j_value_int(62), &r) == JR_OK);
        expect_big_text(s, r, "13835058055282163712");
        CHECK(j_bigint_shl(s, one, j_value_int(64), &r) == JR_OK);
        expect_big_text(s, r, "18446744073709551616");
        /* 0 << huge -> immediate 0; 1 << huge -> RANGE */
        {
            JValue huge = parse_ok(s, "1000000000");
            CHECK(j_bigint_shl(s, zero, huge, &r) == JR_OK);
            expect_i64(s, r, 0);
            CHECK(j_bigint_shl(s, one, huge, &r) == JR_ERR_RANGE);
            /* shr: huge counts succeed */
            CHECK(j_bigint_shr(s, mone, huge, &r) == JR_OK);
            expect_cmp_i64(s, r, -1);
            CHECK(j_bigint_shr(s, j_value_int(8), huge, &r) == JR_OK);
            expect_cmp_i64(s, r, 0);
        }
        /* shr immediates */
        CHECK(j_bigint_shr(s, mone, one, &r) == JR_OK);
        expect_cmp_i64(s, r, -1);
        CHECK(j_bigint_shr(s, imin, one, &r) == JR_OK);
        expect_cmp_i64(s, r, -(INT64_C(1) << 62));
        CHECK(j_bigint_shr(s, imin, j_value_int(63), &r) == JR_OK);
        expect_cmp_i64(s, r, -1);
        CHECK(j_bigint_shr(s, j_value_int(-8), one, &r) == JR_OK);
        expect_cmp_i64(s, r, -4);
        CHECK(j_bigint_shr(s, j_value_int(8), j_value_int(100), &r) == JR_OK);
        expect_cmp_i64(s, r, 0);
        CHECK(j_bigint_shr(s, j_value_int(-8), j_value_int(100), &r) == JR_OK);
        expect_cmp_i64(s, r, -1);
        /* negative counts -> BAD_VALUE in both representations */
        {
            JValue sink = j_value_float(1.5);
            CHECK(j_bigint_shl(s, one, j_value_int(-1), &sink) ==
                  JR_ERR_BAD_VALUE);
            CHECK(j_bigint_shl(s, one, force_bigint_obj(s, -1), &sink) ==
                  JR_ERR_BAD_VALUE);
            CHECK(j_bigint_shr(s, imin, bmin_of(s, -2), &sink) ==
                  JR_ERR_BAD_VALUE);
        }
    }
    j_rt_free(s);
}

/* ---- comparisons / equality / conversions -------------------------------- */

static void test_compare_convert(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    /* comparisons across representations and vs BB */
    {
        JValue bb = parse_ok(s, "123456789012345678901234567890");
        CHECK(j_bigint_cmp(s, j_value_int(5), force_bigint_obj(s, 5)) == 0);
        CHECK(j_bigint_cmp(s, j_value_int(-5), force_bigint_obj(s, 5)) == -1);
        CHECK(j_bigint_cmp(s, bb, j_value_int(0)) == 1);
        CHECK(j_bigint_cmp(s, j_value_int(0), bb) == -1);
        CHECK(j_bigint_cmp(s, force_bigint_obj(s, INT64_MIN),
                           j_value_int(INT64_MIN)) == 0);
    }
    /* JO_EQ channel (j_value_equal): int vs float false in both reps. */
    CHECK(!j_value_equal(s, j_value_int(1), j_value_float(1.0)));
    CHECK(!j_value_equal(s, force_bigint_obj(s, 1), j_value_float(1.0)));
    CHECK(j_value_equal(s, j_value_int(1), force_bigint_obj(s, 1)));
    /* JO_VALUE_EQ channel (j_lang_value_eq): numeric with float. */
    {
        bool eq = false;
        CHECK(j_lang_value_eq2(s, j_value_int(1), j_value_float(1.0), &eq) ==
              JR_OK);
        CHECK(eq);
        CHECK(j_lang_value_eq2(s, j_value_int(9007199254740993LL),
                               j_value_float(9007199254740992.0), &eq) == JR_OK);
        CHECK(eq);
        {
            /* NaN without a compile-time 0.0/0.0 (MSVC C2124). */
            uint64_t nan_bits = UINT64_C(0x7FF8000000000000);
            double nan_d;
            memcpy(&nan_d, &nan_bits, sizeof nan_d);
            CHECK(j_lang_value_eq2(s, j_value_int(1), j_value_float(nan_d),
                                   &eq) == JR_OK);
            CHECK(!eq);
        }
    }
    /* conversions / rendering */
    {
        char buf[64];
        JValue v = j_value_int(INT64_MIN);
        size_t need = j_bigint_to_str_size(s, v);
        CHECK(need == 21);
        CHECK(j_bigint_to_str(s, v, buf, need) == JR_OK);
        CHECK(strcmp(buf, "-9223372036854775808") == 0);
        v = j_value_int(0);
        CHECK(j_bigint_to_str_size(s, v) == 2);
        CHECK(j_bigint_to_str(s, v, buf, 2) == JR_OK && strcmp(buf, "0") == 0);
        /* num.abs / min / max mixed-domain anchors. */
        {
            JValue r = j_bigint_sub(s, j_value_int(0), j_value_int(INT64_MIN));
            expect_big_text(s, r, "9223372036854775808");
            CHECK(j_bigint_cmp(s,
                               j_bigint_sub(s, j_value_int(0),
                                            force_bigint_obj(s, -5)),
                               j_value_int(5)) == 0);
        }
    }
    j_rt_free(s);
}

/* ---- fixed-seed differential fuzz (representation combinations) ---------- */

static uint64_t fuzz_state = UINT64_C(0x9E3779B97F4A7C15);

static uint64_t fuzz_next(void) {
    uint64_t x = fuzz_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    fuzz_state = x;
    return x * UINT64_C(2685821657736338717);
}

static int64_t fuzz_i64(void) {
    /* Mix interesting edges into the random stream. */
    uint64_t r = fuzz_next();
    switch (r % 16u) {
    case 0: return INT64_MAX;
    case 1: return INT64_MIN;
    case 2: return (int64_t)(fuzz_next() >> 33);
    case 3: return -(int64_t)(fuzz_next() >> 33);
    case 4: return (int64_t)(fuzz_next() & 0xFFu);
    default: return (int64_t)fuzz_next();
    }
}

static void test_fuzz_cross_representation(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    for (int iter = 0; iter < 5000; ++iter) {
        int64_t a = fuzz_i64();
        int64_t b = fuzz_i64();
        JValue ai = j_value_int(a);
        JValue bi = j_value_int(b);
        JValue ab = force_bigint_obj(s, a);
        JValue bb2 = force_bigint_obj(s, b);
        JValue pair[4][2];
        pair[0][0] = ai; pair[0][1] = bi;
        pair[1][0] = ai; pair[1][1] = bb2;
        pair[2][0] = ab; pair[2][1] = bi;
        pair[3][0] = ab; pair[3][1] = bb2;
        /* All four combinations must produce the identical value AND the
         * identical representation tag (normal form). */
        JValue r0 = j_bigint_add(s, pair[0][0], pair[0][1]);
        JValue r1 = j_bigint_add(s, pair[1][0], pair[1][1]);
        JValue r2 = j_bigint_add(s, pair[2][0], pair[2][1]);
        JValue r3 = j_bigint_add(s, pair[3][0], pair[3][1]);
        CHECK(r0.tag == r1.tag && r1.tag == r2.tag && r2.tag == r3.tag);
        CHECK(j_bigint_cmp(s, r0, r1) == 0 && j_bigint_cmp(s, r0, r2) == 0 &&
              j_bigint_cmp(s, r0, r3) == 0);
        r0 = j_bigint_sub(s, pair[0][0], pair[0][1]);
        r1 = j_bigint_sub(s, pair[1][0], pair[1][1]);
        r2 = j_bigint_sub(s, pair[2][0], pair[2][1]);
        r3 = j_bigint_sub(s, pair[3][0], pair[3][1]);
        CHECK(r0.tag == r1.tag && j_bigint_cmp(s, r0, r1) == 0 &&
              j_bigint_cmp(s, r0, r2) == 0 && j_bigint_cmp(s, r0, r3) == 0);
        r0 = j_bigint_mul(s, pair[0][0], pair[0][1]);
        r1 = j_bigint_mul(s, pair[1][0], pair[1][1]);
        r2 = j_bigint_mul(s, pair[2][0], pair[2][1]);
        r3 = j_bigint_mul(s, pair[3][0], pair[3][1]);
        CHECK(r0.tag == r1.tag && r1.tag == r2.tag && r2.tag == r3.tag);
        CHECK(j_bigint_cmp(s, r0, r1) == 0 && j_bigint_cmp(s, r0, r2) == 0 &&
              j_bigint_cmp(s, r0, r3) == 0);
        /* cmp agrees across representations. */
        CHECK(j_bigint_cmp(s, ai, bi) == j_bigint_cmp(s, ab, bb2));
        CHECK(j_bigint_cmp(s, ai, bb2) == j_bigint_cmp(s, ab, bi));
        /* hash/equal agree across representations. */
        CHECK(j_value_equal(s, ai, ab));
        CHECK(j_value_equal(s, bi, bb2));
    }
    j_rt_free(s);
}

int main(void) {
    fprintf(stderr, "ENTER add_sub_mul\n");
    test_add_sub_mul_matrix();
    fprintf(stderr, "ENTER divmod_pow\n");
    test_divmod_pow();
    fprintf(stderr, "ENTER shifts_bits\n");
    test_shifts_bits();
    fprintf(stderr, "ENTER compare_convert\n");
    test_compare_convert();
    fprintf(stderr, "ENTER fuzz\n");
    test_fuzz_cross_representation();
    printf("all SI operator-matrix tests passed\n");
    return 0;
}
