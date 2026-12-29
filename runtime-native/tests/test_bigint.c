/* Self-tests for RN-A JBigInt (plus GC integration). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>

#include "jadeer_rt.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}
#include "../src/runtime_internal.h"


#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

#define BIG_A "123456789012345678901234567890"
#define NEG_BIG_A "-123456789012345678901234567890"
#define BIG_B "987654321098765432109876543210"
#define NEG_BIG_B "-987654321098765432109876543210"
#define BIG_SUM "1111111110111111111011111111100"
#define NEG_BIG_SUM "-1111111110111111111011111111100"
#define BIG_DIFF_NEG "-864197532086419753208641975320"
#define BIG_DIFF_POS "864197532086419753208641975320"
#define BIG_PRODUCT "121932631137021795226185032733622923332237463801111263526900"

#define M64 "18446744073709551615"
#define M64_P1 "18446744073709551616"
#define M128 "340282366920938463463374607431768211455"
#define M128_M1 "340282366920938463463374607431768211454"
#define M128_P1 "340282366920938463463374607431768211456"
#define M128_P2 "340282366920938463463374607431768211457"
#define M128_TIMES_2_128 "115792089237316195423570985008687907852929702298719625575994209400481361428480"
#define NEG_M128 "-340282366920938463463374607431768211455"
#define NEG_M128_P1 "-340282366920938463463374607431768211456"
#define NEG_M128_M1 "-340282366920938463463374607431768211454"
#define M128_SQ "115792089237316195423570985008687907852589419931798687112530834793049593217025"
#define M64_SQ "340282366920938463426481119284349108225"

#define P2_100 "1267650600228229401496703205376"
#define P2_100_M1 "1267650600228229401496703205375"
#define P2_256 "115792089237316195423570985008687907853269984665640564039457584007913129639936"
#define P2_256_M1 "115792089237316195423570985008687907853269984665640564039457584007913129639935"

#define BIG60 "123456789012345678901234567890123456789012345678901234567890"
#define BIG60_P1 "123456789012345678901234567890123456789012345678901234567891"
#define BIG60_SQ "15241578753238836750495351562566681945008382873376009755225087639153757049236500533455762536198787501905199875019052100"

#define P2_1024 "179769313486231590772930519078902473361797697894230657273430081157732675805500963132708477322407536021120113879871393357658789768814416622492847430639474124377767893424865485276302219601246094119453082952085005768838150682342462881473913110540827237163350510684586298239947245938479716304835356329624224137216"

static JValue parse_ok(JState* s, const char* text) {
    JValue v = j_value_float(7.25);
    JResult r = j_bigint_parse(s, text, strlen(text), &v);
    CHECK(r == JR_OK);
    CHECK(j_value_is_int(v));
    return v;
}

/* White-box check of the frozen canonical-layout rules (contract 2.1) plus
 * the SI normal-form rule N1: an i64-range value is the JV_INT immediate,
 * and a BigInt result never fits int64. */
static void check_canonical(JState* s, JValue v) {
    if (v.tag == JV_INT) {
        return;
    }
    CHECK(v.tag == JV_BIGINT);
    CHECK(v.as.ptr != NULL);
    const JBigInt* b = (const JBigInt*)v.as.ptr;
    CHECK(b->header.kind == OBJ_BIGINT);
    CHECK(b->nlimbs >= 1);
    CHECK(b->limbs != NULL);
    CHECK(b->sign == 0 || b->sign == 1);
    /* Rule 1: the most significant limb is non-zero (or there is just one). */
    CHECK(b->nlimbs == 1 || b->limbs[b->nlimbs - 1] != 0);
    /* Rule 2: zero is exactly sign 0, nlimbs 1, limbs[0] 0. */
    if (b->nlimbs == 1 && b->limbs[0] == 0) {
        CHECK(b->sign == 0);
    }
    CHECK(!j_bigint_fits_i64(s, v));
}

static void expect_str(JState* s, JValue v, const char* expected) {
    check_canonical(s, v);
    size_t expected_len = strlen(expected);
    size_t needed = j_bigint_to_str_size(s, v);
    if (needed != expected_len + 1) {
        fprintf(stderr, "bigint size mismatch for '%s': expected %zu, got %zu\n",
                expected, expected_len + 1, needed);
    }
    CHECK(needed == expected_len + 1);

    size_t cap = needed + 8;
    char* buf = (char*)malloc(cap);
    CHECK(buf != NULL);
    memset(buf, 0x5A, cap);
    CHECK(j_bigint_to_str(s, v, buf, cap) == JR_OK);
    if (strcmp(buf, expected) != 0) {
        fprintf(stderr, "bigint text mismatch: expected '%s', got '%s'\n",
                expected, buf);
    }
    CHECK(strcmp(buf, expected) == 0);
    CHECK(strlen(buf) + 1 == needed);

    /* Exactly-sized buffer works too. */
    memset(buf, 0x5A, cap);
    CHECK(j_bigint_to_str(s, v, buf, needed) == JR_OK);
    CHECK(strcmp(buf, expected) == 0);
    CHECK(strlen(buf) + 1 == needed);
    free(buf);
}

static JValue i64(JState* s, int64_t value) {
    JValue v = j_bigint_from_i64(s, value);
    /* Normal form: every int64 value is the JV_INT immediate. */
    CHECK(j_value_is_int(v));
    CHECK(j_value_tag(v) == JV_INT);
    CHECK(v.as.i == value);
    return v;
}

/* ------------------------------------------------------------------ */
/* from_i64                                                            */
/* ------------------------------------------------------------------ */

static void test_from_i64_roundtrip(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    static const int64_t values[] = {
        0, 1, -1, 2, -2, 7, -7, 42, -42,
        2147483647LL, -2147483648LL, 2147483648LL, -2147483649LL,
        4294967295LL, -4294967295LL, 4294967296LL, -4294967296LL,
        4294967297LL, -4294967297LL,
        1000000000000LL, -1000000000000LL,
        INT64_MAX, INT64_MAX - 1, INT64_MIN, INT64_MIN + 1
    };

    for (size_t i = 0; i < sizeof values / sizeof values[0]; ++i) {
        int64_t value = values[i];
        size_t mark = j_root_mark(s);
        JValue v = j_bigint_from_i64(s, value);
        j_root_push(s, &v);
        CHECK(v.tag == JV_INT);
        CHECK(v.as.i == value);
        CHECK(j_value_is_int(v));
        CHECK(!j_value_is_bigint(v));
        CHECK(!j_value_is_string(v));
        check_canonical(s, v);

        char expected[32];
        int wrote = snprintf(expected, sizeof expected, "%" PRId64, value);
        CHECK(wrote > 0);
        expect_str(s, v, expected);

        JValue round = parse_ok(s, expected);
        CHECK(j_bigint_cmp(s, v, round) == 0);
        expect_str(s, round, expected);
        j_root_restore(s, mark);
    }

    /* Explicit INT64_MIN / INT64_MAX assertions. */
    expect_str(s, j_bigint_from_i64(s, INT64_MIN), "-9223372036854775808");
    expect_str(s, j_bigint_from_i64(s, INT64_MAX), "9223372036854775807");
    JValue min_parse = parse_ok(s, "-9223372036854775808");
    CHECK(j_bigint_cmp(s, j_bigint_from_i64(s, INT64_MIN), min_parse) == 0);

    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* parse                                                               */
/* ------------------------------------------------------------------ */

static void test_parse_valid(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    expect_str(s, parse_ok(s, "0"), "0");
    expect_str(s, parse_ok(s, "-0"), "0");
    expect_str(s, parse_ok(s, "007"), "7");
    expect_str(s, parse_ok(s, "-007"), "-7");
    expect_str(s, parse_ok(s, "-000"), "0");
    expect_str(s, parse_ok(s, "0000000000000000000000000000000000000000000000000000000000000000000000000000"), "0");
    expect_str(s, parse_ok(s, "123456789"), "123456789");
    expect_str(s, parse_ok(s, "000123456789"), "123456789");
    expect_str(s, parse_ok(s, BIG_A), BIG_A);
    expect_str(s, parse_ok(s, NEG_BIG_A), NEG_BIG_A);
    expect_str(s, parse_ok(s, "000" BIG_A), BIG_A);
    expect_str(s, parse_ok(s, "-000" BIG_A), NEG_BIG_A);
    expect_str(s, parse_ok(s, M128), M128);
    expect_str(s, parse_ok(s, P2_100), P2_100);

    /* "-0" and all-zero strings are the canonical non-negative zero. */
    JValue nz = parse_ok(s, "-0000");
    /* Normal form: the zero value is the JV_INT immediate (the canonical
     * zero *object* layout stays frozen but no public API produces it). */
    CHECK(nz.tag == JV_INT);
    CHECK(nz.as.i == 0);

    j_rt_free(s);
}

static void test_parse_invalid(void) {
    static const char* bad[] = {
        "", " ", "  ", "-", "+", "+1", "--1", "-1-", "- 1", " 1", "1 ",
        "1 2", "12a3", "1.5", "1,000", "1_000", "0x10", "123-", "000-1",
        "-00a", "\n1", "1\n", "\t1", "1\t", "9 9",
        "\xEF\xBC\x91\xEF\xBC\x92\xEF\xBC\x93" /* full-width digits */
    };

    JState* s = j_rt_new();
    CHECK(s != NULL);

    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        JValue out = j_value_float(3.5);
        size_t before = j_gc_object_count(s);
        JResult r = j_bigint_parse(s, bad[i], strlen(bad[i]), &out);
        CHECK(r == JR_ERR_BAD_NUMBER);
        CHECK(j_gc_object_count(s) == before);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.5);
    }

    /* Empty input, NULL text, and embedded NUL bytes. */
    JValue out = j_value_float(1.25);
    CHECK(j_bigint_parse(s, "", 0, &out) == JR_ERR_BAD_NUMBER);
    CHECK(out.tag == JV_FLOAT && out.as.f == 1.25);
    CHECK(j_bigint_parse(s, NULL, 0, &out) == JR_ERR_BAD_NUMBER);
    CHECK(out.tag == JV_FLOAT && out.as.f == 1.25);
    static const char with_nul[] = { '1', '2', '\0', '3' };
    CHECK(j_bigint_parse(s, with_nul, sizeof with_nul, &out) == JR_ERR_BAD_NUMBER);
    CHECK(out.tag == JV_FLOAT && out.as.f == 1.25);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    /* len bounds the input: only the prefix is inspected. */
    JValue ok = j_value_float(2.5);
    CHECK(j_bigint_parse(s, "123abc", 3, &ok) == JR_OK);
    expect_str(s, ok, "123");
    ok = j_value_float(2.5);
    CHECK(j_bigint_parse(s, "123", 2, &ok) == JR_OK);
    expect_str(s, ok, "12");

    /* The input is copied; mutating it afterwards does not affect the value. */
    char local[16];
    memcpy(local, "-987654321012345", 16);
    JValue held = j_value_null();
    CHECK(j_bigint_parse(s, local, 16, &held) == JR_OK);
    memset(local, '9', sizeof local);
    expect_str(s, held, "-987654321012345");

    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* add / sub                                                           */
/* ------------------------------------------------------------------ */

static void test_add_sub_combinations(void) {
    struct AddSubCase {
        const char* a;
        const char* b;
        const char* sum;
        const char* diff;
    };
    static const struct AddSubCase cases[] = {
        { "5", "3", "8", "2" },
        { "5", "-3", "2", "8" },
        { "-5", "3", "-2", "-8" },
        { "-5", "-3", "-8", "-2" },
        { "0", "0", "0", "0" },
        { "0", "5", "5", "-5" },
        { "5", "0", "5", "5" },
        { "0", "-5", "-5", "5" },
        { "-5", "0", "-5", "-5" },
        { BIG_A, BIG_B, BIG_SUM, BIG_DIFF_NEG },
        { NEG_BIG_A, BIG_B, BIG_DIFF_POS, NEG_BIG_SUM },
        { NEG_BIG_A, NEG_BIG_B, NEG_BIG_SUM, BIG_DIFF_POS },
        { BIG_A, NEG_BIG_B, BIG_DIFF_NEG, BIG_SUM },
        { M128, "1", M128_P1, M128_M1 },
        { "1", M128, M128_P1, NEG_M128_M1 },
        { NEG_M128, NEG_M128_P1, "-680564733841876926926749214863536422911",
          "1" },
        { M128_P1, "1", "340282366920938463463374607431768211457", M128 },
    };

    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue zero = i64(s, 0);
    j_root_push(s, &zero);

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const struct AddSubCase* c = &cases[i];
        size_t mark = j_root_mark(s);
        JValue a = parse_ok(s, c->a);
        j_root_push(s, &a);
        JValue b = parse_ok(s, c->b);
        j_root_push(s, &b);

        JValue sum = j_bigint_add(s, a, b);
        j_root_push(s, &sum);
        expect_str(s, sum, c->sum);
        JValue diff = j_bigint_sub(s, a, b);
        j_root_push(s, &diff);
        expect_str(s, diff, c->diff);

        /* Operands are not modified. */
        expect_str(s, a, c->a);
        expect_str(s, b, c->b);

        /* Addition is commutative and matches the parsed expected sum. */
        JValue sum2 = j_bigint_add(s, b, a);
        j_root_push(s, &sum2);
        CHECK(j_bigint_cmp(s, sum, sum2) == 0);
        CHECK(j_bigint_cmp(s, sum, parse_ok(s, c->sum)) == 0);
        CHECK(j_bigint_cmp(s, diff, parse_ok(s, c->diff)) == 0);

        /* sub(a, b) == add(a, -b) where -b = sub(0, b). */
        JValue neg_b = j_bigint_sub(s, zero, b);
        j_root_push(s, &neg_b);
        JValue alt = j_bigint_add(s, a, neg_b);
        j_root_push(s, &alt);
        expect_str(s, alt, c->diff);
        CHECK(j_bigint_cmp(s, alt, diff) == 0);

        /* Zero identities. */
        CHECK(j_bigint_cmp(s, j_bigint_add(s, a, zero), a) == 0);
        CHECK(j_bigint_cmp(s, j_bigint_add(s, zero, b), b) == 0);
        CHECK(j_bigint_cmp(s, j_bigint_sub(s, a, zero), a) == 0);
        CHECK(j_bigint_cmp(s, j_bigint_sub(s, zero, b), neg_b) == 0);

        /* a + (-a) and a - a both produce canonical +0. */
        expect_str(s, j_bigint_sub(s, a, a), "0");
        JValue neg_a = j_bigint_sub(s, zero, a);
        j_root_push(s, &neg_a);
        expect_str(s, j_bigint_add(s, a, neg_a), "0");
        expect_str(s, j_bigint_sub(s, b, b), "0");
        j_root_restore(s, mark);
    }

    j_rt_free(s);
}

/* Rooted operand wrapper for the big add/sub tables: the automatic policy
 * may collect at every allocation safe point, so operands and the result
 * stay rooted until the expectation has run.  a/b are the caller's local
 * copies; rooting their addresses here is valid until restore. */
static void rooted_binary_str(JState* s, JValue a, JValue b, bool add,
                              const char* want) {
    size_t mark = j_root_mark(s);
    JValue r;
    j_root_push(s, &a);
    j_root_push(s, &b);
    r = add ? j_bigint_add(s, a, b) : j_bigint_sub(s, a, b);
    j_root_push(s, &r);
    expect_str(s, r, want);
    j_root_restore(s, mark);
}

static void test_add_sub_carry_borrow(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue one = i64(s, 1);
    j_root_push(s, &one);

    /* Carries. */
    {
        JValue x = parse_ok(s, "999999999");
        rooted_binary_str(s, x, one, true, "1000000000");
    }
    {
        JValue x = parse_ok(s, "4294967295");
        rooted_binary_str(s, x, one, true, "4294967296");
    }
    {
        JValue x = parse_ok(s, M64);
        rooted_binary_str(s, x, one, true, M64_P1);
    }
    {
        JValue x = parse_ok(s, M128);
        rooted_binary_str(s, x, one, true, M128_P1);
    }
    {
        JValue x = parse_ok(s, P2_100_M1);
        rooted_binary_str(s, x, one, true, P2_100);
    }
    {
        JValue x = parse_ok(s, P2_256_M1);
        rooted_binary_str(s, x, one, true, P2_256);
    }
    {
        size_t m = j_root_mark(s);
        JValue x = parse_ok(s, "999999999999999999");
        j_root_push(s, &x);
        JValue y = parse_ok(s, "1");
        rooted_binary_str(s, x, y, true, "1000000000000000000");
        j_root_restore(s, m);
    }

    /* Borrows, including multi-limb borrow chains through zero limbs. */
    {
        JValue x = parse_ok(s, "1000000000");
        rooted_binary_str(s, x, one, false, "999999999");
    }
    {
        JValue x = parse_ok(s, "100000000000000000000");
        rooted_binary_str(s, x, one, false, "99999999999999999999");
    }
    {
        JValue x = parse_ok(s, "4294967296");
        rooted_binary_str(s, x, one, false, "4294967295");
    }
    {
        JValue x = parse_ok(s, M64_P1);
        rooted_binary_str(s, x, one, false, M64);
    }
    {
        JValue x = parse_ok(s, M128_P1);
        rooted_binary_str(s, x, one, false, M128);
    }
    {
        JValue x = parse_ok(s, P2_100);
        rooted_binary_str(s, x, one, false, P2_100_M1);
    }
    {
        JValue x = parse_ok(s, P2_256);
        rooted_binary_str(s, x, one, false, P2_256_M1);
    }
    {
        JValue x = parse_ok(s, BIG60_P1);
        rooted_binary_str(s, x, one, false, BIG60);
    }

    /* Negative carry/borrow cases. */
    {
        size_t m = j_root_mark(s);
        JValue x = parse_ok(s, NEG_M128);
        j_root_push(s, &x);
        JValue y = parse_ok(s, "-1");
        rooted_binary_str(s, x, y, true, NEG_M128_P1);
        j_root_restore(s, m);
    }
    {
        size_t m = j_root_mark(s);
        JValue x = parse_ok(s, NEG_M128);
        j_root_push(s, &x);
        JValue y = parse_ok(s, "1");
        rooted_binary_str(s, x, y, false, NEG_M128_P1);
        j_root_restore(s, m);
    }
    {
        size_t m = j_root_mark(s);
        JValue x = parse_ok(s, NEG_M128_P1);
        j_root_push(s, &x);
        JValue y = parse_ok(s, "-1");
        rooted_binary_str(s, x, y, false, NEG_M128);
        j_root_restore(s, m);
    }
    {
        size_t m = j_root_mark(s);
        JValue x = parse_ok(s, NEG_M128_P1);
        j_root_push(s, &x);
        JValue y = parse_ok(s, "1");
        rooted_binary_str(s, x, y, true, NEG_M128);
        j_root_restore(s, m);
    }

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* mul                                                                 */
/* ------------------------------------------------------------------ */

static void test_mul_cases(void) {
    struct MulCase {
        const char* a;
        const char* b;
        const char* product;
    };
    static const struct MulCase cases[] = {
        { "6", "7", "42" },
        { "-6", "7", "-42" },
        { "6", "-7", "-42" },
        { "-6", "-7", "42" },
        { "0", "0", "0" },
        { "0", BIG_A, "0" },
        { BIG_A, "0", "0" },
        { "-12345", "0", "0" },
        { "0", "-12345", "0" },
        { BIG_A, BIG_B, BIG_PRODUCT },
        { NEG_BIG_A, BIG_B, "-" BIG_PRODUCT },
        { BIG_A, NEG_BIG_B, "-" BIG_PRODUCT },
        { NEG_BIG_A, NEG_BIG_B, BIG_PRODUCT },
        { M64, M64, M64_SQ },
        { M128, M128, M128_SQ },
        { BIG60, BIG60, BIG60_SQ },
        { M64_P1, M64_P1, M128_P1 },
        /* (2^128 - 1) * 2^128 and (2^128 - 1) * (2^128 + 1) = 2^256 - 1. */
        { M128, M128_P1, M128_TIMES_2_128 },
        { M128, M128_P2, P2_256_M1 },
        { M128_P1, M128_P1, P2_256 },
        { M128_P1, NEG_M128_P1, "-" P2_256 },
        { "-" BIG_A, BIG_B, "-" BIG_PRODUCT },
        { "4294967296", "4294967296", "18446744073709551616" },
        { "-4294967296", "4294967296", "-18446744073709551616" },
        { "4294967297", "4294967295", M64 },
        { "4294967295", "4294967297", M64 },
        { "999999999", "999999999", "999999998000000001" },
        { "-999999999", "999999999", "-999999998000000001" },
    };

    JState* s = j_rt_new();
    CHECK(s != NULL);

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const struct MulCase* c = &cases[i];
        size_t mark = j_root_mark(s);
        JValue a = parse_ok(s, c->a);
        j_root_push(s, &a);
        JValue b = parse_ok(s, c->b);
        j_root_push(s, &b);

        JValue product = j_bigint_mul(s, a, b);
        j_root_push(s, &product);
        expect_str(s, product, c->product);

        /* Operands are unchanged and multiplication commutes. */
        expect_str(s, a, c->a);
        expect_str(s, b, c->b);
        JValue swapped = j_bigint_mul(s, b, a);
        j_root_push(s, &swapped);
        CHECK(j_bigint_cmp(s, product, swapped) == 0);
        CHECK(j_bigint_cmp(s, product, parse_ok(s, c->product)) == 0);
        j_root_restore(s, mark);
    }

    /* A zero product is canonical positive zero even when operands are signed. */
    {
        size_t mark = j_root_mark(s);
        JValue x = parse_ok(s, NEG_BIG_A);
        j_root_push(s, &x);
        JValue z = i64(s, 0);
        j_root_push(s, &z);
        JValue zero_product = j_bigint_mul(s, x, z);
        j_root_push(s, &zero_product);
        expect_str(s, zero_product, "0");
        {
            /* NF: the zero product is the JV_INT immediate. */
            CHECK(zero_product.tag == JV_INT);
            CHECK(zero_product.as.i == 0);
        }
        j_root_restore(s, mark);
    }

    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* cmp                                                                 */
/* ------------------------------------------------------------------ */

static void test_cmp_cases(void) {
    struct CmpCase {
        const char* a;
        const char* b;
        int expected;
    };
    static const struct CmpCase cases[] = {
        { "0", "0", 0 },
        { "1", "0", 1 },
        { "0", "1", -1 },
        { "-1", "0", -1 },
        { "0", "-1", 1 },
        { "-1", "1", -1 },
        { "1", "-1", 1 },
        { "-2", "-1", -1 },
        { "-1", "-2", 1 },
        { "2", "10", -1 },
        { "-2", "-10", 1 },
        { "4294967295", "4294967296", -1 },
        { "4294967296", "4294967295", 1 },
        { "12884901888", "12884901889", -1 },
        { "12884901889", "12884901888", 1 },
        { "-12884901888", "-12884901889", 1 },
        { "-12884901889", "-12884901888", -1 },
        { M64, M64_P1, -1 },
        { M64_P1, M64, 1 },
        { M128_M1, M128, -1 },
        { M128, M128_M1, 1 },
        { M128, M128_P1, -1 },
        { M128_P1, M128, 1 },
        { NEG_M128_P1, NEG_M128, -1 },
        { NEG_M128, NEG_M128_P1, 1 },
        { BIG_A, BIG_B, -1 },
        { BIG_B, BIG_A, 1 },
        { BIG60, BIG60, 0 },
        { BIG60, BIG60_P1, -1 },
        { NEG_BIG_A, NEG_BIG_B, 1 },
        { P2_1024, P2_256, 1 },
    };

    JState* s = j_rt_new();
    CHECK(s != NULL);

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const struct CmpCase* c = &cases[i];
        size_t mark = j_root_mark(s);
        JValue a = parse_ok(s, c->a);
        j_root_push(s, &a);
        JValue b = parse_ok(s, c->b);
        j_root_push(s, &b);
        int ab = j_bigint_cmp(s, a, b);
        CHECK(ab == c->expected);
        int ba = j_bigint_cmp(s, b, a);
        CHECK(ba == -c->expected);
        int aa = j_bigint_cmp(s, a, a);
        CHECK(aa == 0);
        expect_str(s, a, c->a);
        expect_str(s, b, c->b);
        j_root_restore(s, mark);
    }

    /* Comparison is unaffected by how the values were produced. */
    {
        size_t mark = j_root_mark(s);
        JValue a = parse_ok(s, M128);
        j_root_push(s, &a);
        JValue zero = i64(s, 0);
        j_root_push(s, &zero);
        JValue one = i64(s, 1);
        j_root_push(s, &one);
        JValue via_add = j_bigint_add(s, a, zero);
        j_root_push(s, &via_add);
        JValue via_sub = j_bigint_sub(s, a, zero);
        j_root_push(s, &via_sub);
        JValue via_mul = j_bigint_mul(s, a, one);
        j_root_push(s, &via_mul);
        CHECK(j_bigint_cmp(s, a, via_add) == 0);
        CHECK(j_bigint_cmp(s, a, via_sub) == 0);
        CHECK(j_bigint_cmp(s, a, via_mul) == 0);
        CHECK(j_bigint_cmp(s, via_add, via_sub) == 0);
        CHECK(j_bigint_cmp(s, via_sub, via_mul) == 0);
        expect_str(s, via_add, M128);
        expect_str(s, via_sub, M128);
        expect_str(s, via_mul, M128);

        /* a - a is canonical +0 and compares equal to literal zero. */
        {
            JValue zero_a = j_bigint_sub(s, a, a);
            j_root_push(s, &zero_a);
            expect_str(s, zero_a, "0");
            CHECK(j_bigint_cmp(s, zero_a, zero) == 0);
            {
                CHECK(zero_a.tag == JV_INT);
                CHECK(zero_a.as.i == 0);
            }
        }

        {
            JValue neg_a = j_bigint_sub(s, zero, a);
            j_root_push(s, &neg_a);
            expect_str(s, neg_a, NEG_M128);
            CHECK(j_bigint_cmp(s, neg_a, zero) == -1);
            {
                JValue plus = j_bigint_add(s, a, neg_a);
                expect_str(s, plus, "0");
            }
        }
        j_root_restore(s, mark);
    }

    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* to_str                                                              */
/* ------------------------------------------------------------------ */

static void check_too_small(JState* s, JValue v) {
    size_t needed = j_bigint_to_str_size(s, v);
    CHECK(needed >= 2);
    CHECK(needed + 32 <= 512);

    unsigned char storage[512];
    memset(storage, 0xA5, sizeof storage);
    char* buf = (char*)storage + 16;

    size_t cap = needed - 1;
    CHECK(j_bigint_to_str(s, v, buf, cap) == JR_ERR_RANGE);
    /* Nothing may be written before the caller's buffer or beyond cap. */
    for (size_t i = 0; i < 16; ++i) {
        CHECK(storage[i] == 0xA5);
    }
    for (size_t i = 16 + cap; i < sizeof storage; ++i) {
        CHECK(storage[i] == 0xA5);
    }

    CHECK(j_bigint_to_str(s, v, NULL, 0) == JR_ERR_RANGE);
    CHECK(j_bigint_to_str(s, v, buf, 0) == JR_ERR_RANGE);
}

static void test_to_str_sizes_and_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    struct StrCase {
        const char* text;
        size_t size;
    };
    static const struct StrCase cases[] = {
        { "0", 2 },
        { "7", 2 },
        { "-1", 3 },
        { "10", 3 },
        { "-10", 4 },
        { "123456789", 10 },
        { BIG_A, 31 },
        { NEG_BIG_A, 32 },
        { M128, 40 },
        { NEG_M128_P1, 41 },
        { P2_1024, 310 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        JValue v = parse_ok(s, cases[i].text);
        CHECK(j_bigint_to_str_size(s, v) == cases[i].size);
        expect_str(s, v, cases[i].text);
        check_too_small(s, v);
    }

    /* Every single prefix length below the required size is rejected. */
    JValue v = parse_ok(s, "-123456789012345");
    size_t needed = j_bigint_to_str_size(s, v);
    CHECK(needed == 17);
    unsigned char storage[64];
    for (size_t cap = 0; cap < needed; ++cap) {
        memset(storage, 0xA5, sizeof storage);
        CHECK(j_bigint_to_str(s, v, (char*)storage + 8, cap) == JR_ERR_RANGE);
        for (size_t i = 8 + cap; i < sizeof storage; ++i) {
            CHECK(storage[i] == 0xA5);
        }
    }
    memset(storage, 0xA5, sizeof storage);
    CHECK(j_bigint_to_str(s, v, (char*)storage + 8, needed) == JR_OK);
    CHECK(strcmp((char*)storage + 8, "-123456789012345") == 0);

    j_rt_free(s);
}

static void test_parse_to_str_large_roundtrip(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue big = parse_ok(s, P2_1024);
    j_root_push(s, &big);
    CHECK(j_bigint_to_str_size(s, big) == 310);
    expect_str(s, big, P2_1024);

    JValue neg = parse_ok(s, "-" P2_1024);
    j_root_push(s, &neg);
    expect_str(s, neg, "-" P2_1024);

    /* Leading zeros before an arbitrarily long number are allowed. */
    char padded[400];
    int wrote = snprintf(padded, sizeof padded, "000000000000%s", P2_1024);
    CHECK(wrote > 0 && (size_t)wrote < sizeof padded);
    JValue padded_v = parse_ok(s, padded);
    j_root_push(s, &padded_v);
    CHECK(j_bigint_cmp(s, padded_v, big) == 0);
    expect_str(s, padded_v, P2_1024);

    wrote = snprintf(padded, sizeof padded, "-000000%s", P2_1024);
    CHECK(wrote > 0 && (size_t)wrote < sizeof padded);
    JValue padded_neg = parse_ok(s, padded);
    j_root_push(s, &padded_neg);
    CHECK(j_bigint_cmp(s, padded_neg, neg) == 0);
    expect_str(s, padded_neg, "-" P2_1024);

    /* Arithmetic around 2^1024 keeps the decimal output exact. */
    JValue one = i64(s, 1);
    j_root_push(s, &one);
    JValue minus_one = j_bigint_sub(s, big, one);
    j_root_push(s, &minus_one);
    JValue round = j_bigint_add(s, minus_one, one);
    j_root_push(s, &round);
    expect_str(s, round, P2_1024);
    CHECK(j_bigint_cmp(s, round, big) == 0);
    JValue back = j_bigint_sub(s, round, one);
    j_root_push(s, &back);
    CHECK(j_bigint_cmp(s, back, minus_one) == 0);
    {
        JValue plus = j_bigint_add(s, back, one);
        expect_str(s, plus, P2_1024);
    }

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* GC integration                                                      */
/* ------------------------------------------------------------------ */

static void test_gc_unrooted_and_rooted(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue a = parse_ok(s, BIG_A);
    JValue b = parse_ok(s, BIG_B);
    CHECK(j_gc_object_count(s) == 2);
    expect_str(s, a, BIG_A);
    expect_str(s, b, BIG_B);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    size_t mark = j_root_mark(s);
    JValue held = j_bigint_from_i64(s, INT64_MIN);
    j_root_push(s, &held);
    JValue doubled = j_bigint_add(s, held, held);
    j_root_push(s, &doubled);
    /* Normal form: the immediate operand needs no object; only the
     * promoted result (-2^64) is a BigInt object. */
    CHECK(j_gc_object_count(s) == 1);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 1);
    expect_str(s, held, "-9223372036854775808");
    expect_str(s, doubled, "-18446744073709551616");
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_gc_bigint_in_array_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_stress(s, true);
    size_t mark = j_root_mark(s);

    JValue outer = j_array_new(s);
    j_root_push(s, &outer);
    JValue child = parse_ok(s, M128);
    j_array_push(s, outer, child);
    CHECK(j_gc_object_count(s) == 2);

    /* Only the array is rooted: its JV_BIGINT child must still be marked. */
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 2);
    JValue got = j_array_get(s, outer, 0);
    CHECK(got.tag == JV_BIGINT);
    expect_str(s, got, M128);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_gc_stress_bigint(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_stress(s, true);
    size_t mark = j_root_mark(s);

    JValue a = j_bigint_from_i64(s, 1234567890123456789LL);
    j_root_push(s, &a);
    JValue b = j_value_null();
    j_root_push(s, &b);
    JValue c = j_value_null();
    j_root_push(s, &c);

    for (int i = 0; i < 400; ++i) {
        CHECK(j_bigint_parse(s, BIG_B, strlen(BIG_B), &b) == JR_OK);
        check_canonical(s, b);
        c = j_bigint_mul(s, a, b);
        check_canonical(s, c);
        c = j_bigint_add(s, a, c);
        check_canonical(s, c);

        /* Decimal round trip under stress. */
        char buf[128];
        size_t needed = j_bigint_to_str_size(s, c);
        CHECK(needed <= sizeof buf);
        CHECK(j_bigint_to_str(s, c, buf, sizeof buf) == JR_OK);
        JValue round;
        round.tag = JV_NULL;
        round.as.ptr = NULL;
        CHECK(j_bigint_parse(s, buf, strlen(buf), &round) == JR_OK);
        check_canonical(s, round);
        CHECK(j_bigint_cmp(s, c, round) == 0);
    }
    j_gc_collect(s);
    /* a is the JV_INT immediate: only b and c are live objects. */
    CHECK(j_gc_object_count(s) == 2);
    expect_str(s, b, BIG_B);

    /* Unrooted parse results are reclaimed by the next stress allocation. */
    for (int i = 0; i < 400; ++i) {
        JValue tmp;
        tmp.tag = JV_NULL;
        tmp.as.ptr = NULL;
        CHECK(j_bigint_parse(s, BIG_A, strlen(BIG_A), &tmp) == JR_OK);
        check_canonical(s, tmp);
        CHECK(j_bigint_to_str_size(s, tmp) == 31);
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 2);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);

    /* j_rt_free destroys any live BigInt objects (and frees their limbs). */
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    j_gc_set_stress(s2, true);
    for (int i = 0; i < 2000; ++i) {
        JValue tmp = j_bigint_from_i64(s2, (int64_t)i * 1000003 - 500000);
        check_canonical(s2, tmp);
    }
    j_rt_free(s2);
}

int main(void) {
    test_from_i64_roundtrip();
    test_parse_valid();
    test_parse_invalid();
    test_add_sub_combinations();
    test_add_sub_carry_borrow();
    test_mul_cases();
    test_cmp_cases();
    test_to_str_sizes_and_errors();
    test_parse_to_str_large_roundtrip();
    test_gc_unrooted_and_rooted();
    test_gc_bigint_in_array_stress();
    test_gc_stress_bigint();

    printf("all JBigInt tests passed\n");
    return 0;
}
