/* Self-tests for RN-H JBigInt arithmetic.
 *
 * Anchor vectors in this file were generated with CPython 3.11:
 *   python -c "print(divmod(a, b))"  etc.
 * The test itself never invokes Python; expected values are embedded as
 * decimal string literals.  Random properties use a fixed-seed PRNG.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdbool.h>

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

/* ---- Compile-time contract checks (RN-H-N-06) ---- */
_Static_assert(JR_ERR_DIV_ZERO == 18, "JR_ERR_DIV_ZERO must be 18");
_Static_assert(JR_ERR_BAD_VALUE == 19, "JR_ERR_BAD_VALUE must be 19");
_Static_assert(JR_ERR_BAD_ARG == 17, "JR_ERR_BAD_ARG must remain 17");
_Static_assert(J_BIGINT_MAX_LIMBS == ((size_t)1 << 24),
               "J_BIGINT_MAX_LIMBS must be 2^24");
_Static_assert(sizeof(JBigInt) == sizeof(JGcObject) + 24,
               "JBigInt frozen ABI size");
_Static_assert(offsetof(JBigInt, sign) == sizeof(JGcObject),
               "JBigInt.sign offset");
_Static_assert(offsetof(JBigInt, nlimbs) == sizeof(JGcObject) + 8,
               "JBigInt.nlimbs offset");
_Static_assert(offsetof(JBigInt, limbs) == sizeof(JGcObject) + 16,
               "JBigInt.limbs offset");

#define BIG_A "12345678901234567890123456789012345678901234567890123456789012345678901234567890"
#define BIG_B "98765432109876543210987654321098765432109"
#define NEG_BIG_A "-" BIG_A
#define NEG_BIG_B "-" BIG_B

#define P2_1000 "10715086071862673209484250490600018105614048117055336074437503883703510511249361224931983788156958581275946729175531468251871452856923140435984577574698574803934567774824230985421074605062371141877954182153046474983581941267398767559165543946077062914571196477686542167660429831652624386837205668069376"
#define P7_200 "10461838291314357175018899611816813659819188550170233659950140084035125767424262251774382614909364050293065248252546314174063180343683591188150754267339816534637456120001"
#define A2_POS "1606938044258990275541962092341162602522202993782792958758165"
#define A2_NEG "-1606938044258990275541962092341162602522202993782792958758165"
#define B2_POS "36893488147419103231"
#define A2B2_Q "43556142965880123324492541371983742369824"
#define A2B2_R "123456821"
#define M2B2_Q "-43556142965880123324492541371983742369825"
#define M2B2_R "36893488147295646410"
#define M2B2_NEG_R "-36893488147295646410"
#define M2NB2_Q "43556142965880123324492541371983742369824"
#define M2NB2_R "-123456821"

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static JValue parse_ok(JState* s, const char* text) {
    JValue v = j_value_float(7.25);
    JResult r = j_bigint_parse(s, text, strlen(text), &v);
    CHECK(r == JR_OK);
    CHECK(j_value_is_int(v));
    return v;
}

/* White-box check of the frozen canonical-layout rules (RN-A 2.1) plus the
 * SI normal-form rule: an i64-range value is the immediate and a BigInt
 * result never fits int64. */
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
    CHECK(b->nlimbs == 1 || b->limbs[b->nlimbs - 1] != 0);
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
        char* actual = (char*)malloc(needed);
        CHECK(actual != NULL);
        CHECK(j_bigint_to_str(s, v, actual, needed) == JR_OK);
        fprintf(stderr, "bigint size mismatch: expected %zu for '%s', got %zu ('%s')\n",
                expected_len + 1, expected, needed, actual);
        free(actual);
    }
    CHECK(needed == expected_len + 1);
    char* buf = (char*)malloc(needed + 8);
    CHECK(buf != NULL);
    memset(buf, 0x5A, needed + 8);
    CHECK(j_bigint_to_str(s, v, buf, needed) == JR_OK);
    if (strcmp(buf, expected) != 0) {
        fprintf(stderr, "bigint text mismatch: expected '%s', got '%s'\n",
                expected, buf);
    }
    CHECK(strcmp(buf, expected) == 0);
    free(buf);
}

static JValue i64v(JState* s, int64_t v) {
    return j_bigint_from_i64(s, v);
}

static bool value_is_zero(JValue v) {
    if (v.tag == JV_INT) {
        return v.as.i == 0;
    }
    CHECK(v.tag == JV_BIGINT);
    const JBigInt* b = (const JBigInt*)v.as.ptr;
    return b->nlimbs == 1 && b->limbs[0] == 0;
}

static int value_sign(JValue v) {
    if (v.tag == JV_INT) {
        return (v.as.i < 0) ? -1 : ((v.as.i == 0) ? 0 : 1);
    }
    CHECK(v.tag == JV_BIGINT);
    const JBigInt* b = (const JBigInt*)v.as.ptr;
    if (b->sign) {
        return -1;
    }
    return (b->nlimbs == 1 && b->limbs[0] == 0) ? 0 : 1;
}

/* Fresh non-negative magnitude copy of a BigInt (new object when negative). */
static JValue abs_value(JState* s, JValue v) {
    if (v.tag == JV_INT) {
        if (v.as.i >= 0) {
            return v;
        }
        return j_bigint_sub(s, i64v(s, 0), v);
    }
    CHECK(v.tag == JV_BIGINT);
    const JBigInt* b = (const JBigInt*)v.as.ptr;
    if (b->sign) {
        return j_bigint_sub(s, i64v(s, 0), v);
    }
    return v;
}

static void check_eq(JState* s, JValue a, JValue b) {
    CHECK(j_bigint_cmp(s, a, b) == 0);
}

/* Object-identity freshness only applies between two BigInt objects:
 * JV_INT immediates carry no identity at all, so any pair involving an
 * immediate is trivially "distinct". */
static bool si_distinct_objects(JValue x, JValue y) {
    if (x.tag != JV_BIGINT || y.tag != JV_BIGINT) {
        return true;
    }
    return x.as.ptr != y.as.ptr;
}

/* Failure side-effect snapshots: capture the operand's decimal VALUE (both
 * int representations render identically) and require it to be unchanged
 * after a failed or pure operation. */
typedef struct Snapshot {
    char* text;
} Snapshot;

static void snap_take(JState* s, JValue v, Snapshot* sn) {
    size_t needed = j_bigint_to_str_size(s, v);
    sn->text = (char*)malloc(needed);
    CHECK(sn->text != NULL);
    CHECK(j_bigint_to_str(s, v, sn->text, needed) == JR_OK);
}

static void snap_expect(JState* s, JValue v, const Snapshot* sn) {
    size_t needed = j_bigint_to_str_size(s, v);
    char* buf = (char*)malloc(needed);
    CHECK(buf != NULL);
    CHECK(j_bigint_to_str(s, v, buf, needed) == JR_OK);
    if (strcmp(buf, sn->text) != 0) {
        fprintf(stderr, "operand changed: was '%s', now '%s'\n", sn->text, buf);
    }
    CHECK(strcmp(buf, sn->text) == 0);
    free(buf);
}

static void snap_free(Snapshot* sn) {
    free(sn->text);
    sn->text = NULL;
}

/* ---- Deterministic PRNG (xorshift64*) ---- */
static uint64_t rng_state = 0x243F6A8885A308D3ull;

static uint64_t rng_next(void) {
    uint64_t x = rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng_state = x;
    return x * 0x2545F4914F6CDD1Dull;
}

static void random_decimal(char* buf, int max_digits) {
    int digits = (int)(rng_next() % (uint64_t)max_digits) + 1;
    size_t pos = 0;
    if ((rng_next() & 1u) != 0) {
        buf[pos++] = '-';
    }
    buf[pos++] = (char)('1' + (int)(rng_next() % 9));
    for (int i = 1; i < digits; ++i) {
        buf[pos++] = (char)('0' + (int)(rng_next() % 10));
    }
    buf[pos] = '\0';
}

static const char* const special_texts[] = {
    "0", "1", "-1", "2", "-2", "3", "-3", "7", "-7", "10", "-10",
    "4294967295", "-4294967295", "4294967296", "-4294967296",
    "4294967297", "-4294967297",
    "18446744073709551615", "-18446744073709551616",
    "9223372036854775807", "-9223372036854775808", "9223372036854775808",
    "340282366920938463463374607431768211455",
    "-340282366920938463463374607431768211456",
    "1267650600228229401496703205376",
    "-115792089237316195423570985008687907853269984665640564039457584007913129639936"
};

static JValue random_operand(JState* s) {
    uint64_t r = rng_next();
    if ((r & 7u) == 0) {
        size_t count = sizeof special_texts / sizeof special_texts[0];
        return parse_ok(s, special_texts[(r >> 3) % count]);
    }
    char buf[100];
    random_decimal(buf, 50);
    return parse_ok(s, buf);
}

/* Verify all frozen floor-division invariants for a given (a,b,q,r). */
static void verify_divmod(JState* s, JValue a, JValue b, JValue q, JValue r) {
    check_canonical(s, q);
    check_canonical(s, r);
    CHECK(!value_is_zero(b));

    /* a == b*q + r */
    JValue bq = j_bigint_mul(s, b, q);
    JValue sum = j_bigint_add(s, bq, r);
    CHECK(j_bigint_cmp(s, sum, a) == 0);

    /* |r| < |b| */
    JValue abs_r = abs_value(s, r);
    JValue abs_b = abs_value(s, b);
    CHECK(j_bigint_cmp(s, abs_r, abs_b) < 0);

    /* r == 0 or sign(r) == sign(b) */
    if (!value_is_zero(r)) {
        CHECK(value_sign(r) == value_sign(b));
    }

    /* |q| <= |a| */
    JValue abs_q = abs_value(s, q);
    JValue abs_a = abs_value(s, a);
    CHECK(j_bigint_cmp(s, abs_q, abs_a) <= 0);

    /* div / mod agree with divmod exactly. */
    JValue q2 = j_value_float(1.5);
    JValue r2 = j_value_float(1.5);
    CHECK(j_bigint_div(s, a, b, &q2) == JR_OK);
    CHECK(j_bigint_mod(s, a, b, &r2) == JR_OK);
    CHECK(j_bigint_cmp(s, q, q2) == 0);
    CHECK(j_bigint_cmp(s, r, r2) == 0);
}

/* ------------------------------------------------------------------ */
/* Compile-time / runtime contract checks                              */
/* ------------------------------------------------------------------ */


/* State factory for the non-GC sections: they hold value handles across
 * allocations by design (they predate the automatic GC), so the automatic
 * policy stays off for them (GC-T-E1 equivalence; explicit collections
 * and stress keep working).  The GC sections run with the policy on.
 */
static JState* new_test_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_auto(s, false);
    return s;
}

static void test_contract_constants(void) {
    /* All of these are checked at compile time by the _Static_assert block
     * at the top of this file.  Runtime checks would raise C4127 on MSVC at
     * /W4 because the conditions are integer constant expressions. */
}

/* ------------------------------------------------------------------ */
/* Division / modulo anchors                                           */
/* ------------------------------------------------------------------ */

struct DivCase {
    const char* a;
    const char* b;
    const char* q;
    const char* r;
};

static const struct DivCase div_anchor_cases[] = {
    /* python: 7 // 3 == 2, 7 % 3 == 1 */
    { "7", "3", "2", "1" },
    /* python: -7 // 3 == -3, -7 % 3 == 2 */
    { "-7", "3", "-3", "2" },
    /* python: 7 // -3 == -3, 7 % -3 == -2 */
    { "7", "-3", "-3", "-2" },
    /* python: -7 // -3 == 2, -7 % -3 == -1 */
    { "-7", "-3", "2", "-1" },
    { "6", "3", "2", "0" },
    { "-6", "3", "-2", "0" },
    { "3", "5", "0", "3" },
    { "-3", "5", "-1", "2" },
    { "3", "-5", "-1", "-2" },
    { "-3", "-5", "0", "-3" },
    { "0", "5", "0", "0" },
    { "0", "-5", "0", "0" },
    { "-6", "-3", "2", "0" },
    { "6", "-3", "-2", "0" },
    { "1", "1", "1", "0" },
    { "-1", "1", "-1", "0" },
    { "-1", "-1", "1", "0" }
};

static void test_divmod_anchors(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    for (size_t i = 0; i < sizeof div_anchor_cases / sizeof div_anchor_cases[0]; ++i) {
        const struct DivCase* c = &div_anchor_cases[i];
        JValue a = parse_ok(s, c->a);
        JValue b = parse_ok(s, c->b);
        JValue q = j_value_float(1.5);
        JValue r = j_value_float(1.5);
        Snapshot sa;
        Snapshot sb;
        snap_take(s, a, &sa);
        snap_take(s, b, &sb);

        CHECK(j_bigint_divmod(s, a, b, &q, &r) == JR_OK);
        expect_str(s, q, c->q);
        expect_str(s, r, c->r);
        /* Freshness is only an object-level property: an i64-range result
         * is the JV_INT immediate (no object identity at all). */
        if (q.tag == JV_BIGINT) {
            CHECK(si_distinct_objects(q, a) && si_distinct_objects(q, b));
            CHECK(si_distinct_objects(q, r));
        }
        if (r.tag == JV_BIGINT) {
            CHECK(si_distinct_objects(r, a) && si_distinct_objects(r, b));
        }
        verify_divmod(s, a, b, q, r);

        JValue q1 = j_value_float(1.5);
        JValue r1 = j_value_float(1.5);
        CHECK(j_bigint_div(s, a, b, &q1) == JR_OK);
        CHECK(j_bigint_mod(s, a, b, &r1) == JR_OK);
        expect_str(s, q1, c->q);
        expect_str(s, r1, c->r);
        if (q1.tag == JV_BIGINT) {
            CHECK(si_distinct_objects(q1, a) && si_distinct_objects(q1, b));
        }
        if (r1.tag == JV_BIGINT) {
            CHECK(si_distinct_objects(r1, a) && si_distinct_objects(r1, b));
        }
        CHECK(j_bigint_cmp(s, q1, q) == 0);
        CHECK(j_bigint_cmp(s, r1, r) == 0);

        /* Operands are unchanged (white-box). */
        snap_expect(s, a, &sa);
        snap_expect(s, b, &sb);
        snap_free(&sa);
        snap_free(&sb);
    }
    j_rt_free(s);
}

static const struct DivCase div_large_cases[] = {
    /* python: divmod(BIG_A, BIG_B) */
    { BIG_A, BIG_B,
      "124999998860937500014238281249822021484",
      "37366331504100695649256768783690093138134" },
    /* python: divmod(BIG_A, -BIG_B) */
    { BIG_A, NEG_BIG_B,
      "-124999998860937500014238281249822021485",
      "-61399100605775847561730885537408672293975" },
    /* python: divmod(-BIG_A, BIG_B) */
    { NEG_BIG_A, BIG_B,
      "-124999998860937500014238281249822021485",
      "61399100605775847561730885537408672293975" },
    /* python: divmod(-BIG_A, -BIG_B) */
    { NEG_BIG_A, NEG_BIG_B,
      "124999998860937500014238281249822021484",
      "-37366331504100695649256768783690093138134" },
    /* python: divmod(10**40, 10**20) */
    { "10000000000000000000000000000000000000000",
      "100000000000000000000",
      "100000000000000000000", "0" },
    /* python: divmod(2**200 + 123456789, 2**65 - 1) */
    { A2_POS, B2_POS, A2B2_Q, A2B2_R },
    /* python: divmod(-(2**200 + 123456789), 2**65 - 1) */
    { A2_NEG, B2_POS, M2B2_Q, M2B2_R },
    /* python: divmod(-(2**200 + 123456789), -(2**65 - 1)) */
    { A2_NEG, "-" B2_POS, M2NB2_Q, M2NB2_R },
    /* python: divmod(2**200 + 123456789, -(2**65 - 1)) */
    { A2_POS, "-" B2_POS, M2B2_Q, M2B2_NEG_R },
    /* python: divmod(2**64 - 1, 2**32) == (2**32 - 1, 2**32 - 1) */
    { "18446744073709551615", "4294967296", "4294967295", "4294967295" },
    /* python: divmod(2**64, 2**32 - 1) */
    { "18446744073709551616", "4294967295", "4294967297", "1" },
    /* python: divmod(2**128 - 1, 2**64 + 1) */
    { "340282366920938463463374607431768211455", "18446744073709551617",
      "18446744073709551615", "0" },
    /* python: divmod(-(2**128), 2**64 + 1) */
    { "-340282366920938463463374607431768211456", "18446744073709551617",
      "-18446744073709551616", "18446744073709551616" }
};

static void test_divmod_large_anchors(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    for (size_t i = 0; i < sizeof div_large_cases / sizeof div_large_cases[0]; ++i) {
        const struct DivCase* c = &div_large_cases[i];
        JValue a = parse_ok(s, c->a);
        JValue b = parse_ok(s, c->b);
        JValue q = j_value_float(1.5);
        JValue r = j_value_float(1.5);
        CHECK(j_bigint_divmod(s, a, b, &q, &r) == JR_OK);
        expect_str(s, q, c->q);
        expect_str(s, r, c->r);
        verify_divmod(s, a, b, q, r);
        expect_str(s, a, c->a);
        expect_str(s, b, c->b);
    }
    j_rt_free(s);
}

/* Identities div(a,1)==a, div(a,-1)==-a, mod(a,+-1)==0, div(a,a)==1,
 * mod(a,a)==0 for non-zero a. */
static void check_div_identities(JState* s, JValue a) {
    JValue one = i64v(s, 1);
    JValue minus_one = i64v(s, -1);
    JValue zero = i64v(s, 0);
    JValue q = j_value_float(1.5);
    JValue r = j_value_float(1.5);

    CHECK(j_bigint_div(s, a, one, &q) == JR_OK);
    check_canonical(s, q);
    CHECK(j_bigint_cmp(s, q, a) == 0);
    if (q.tag == JV_BIGINT && a.tag == JV_BIGINT) {
        CHECK(si_distinct_objects(q, a));
    }

    CHECK(j_bigint_div(s, a, minus_one, &q) == JR_OK);
    JValue neg = j_bigint_sub(s, zero, a);
    CHECK(j_bigint_cmp(s, q, neg) == 0);
    check_canonical(s, q);

    CHECK(j_bigint_mod(s, a, one, &r) == JR_OK);
    CHECK(value_is_zero(r));
    check_canonical(s, r);
    CHECK(j_bigint_mod(s, a, minus_one, &r) == JR_OK);
    CHECK(value_is_zero(r));
    check_canonical(s, r);

    if (!value_is_zero(a)) {
        CHECK(j_bigint_div(s, a, a, &q) == JR_OK);
        expect_str(s, q, "1");
        CHECK(j_bigint_mod(s, a, a, &r) == JR_OK);
        CHECK(value_is_zero(r));
        check_canonical(s, r);
        JValue q2 = j_value_float(1.5);
        JValue r2 = j_value_float(1.5);
        CHECK(j_bigint_divmod(s, a, a, &q2, &r2) == JR_OK);
        expect_str(s, q2, "1");
        CHECK(value_is_zero(r2));
        verify_divmod(s, a, a, q2, r2);
    }
    /* div(0, b) == 0 and mod(0, b) == 0 */
    CHECK(j_bigint_div(s, zero, a, &q) == (value_is_zero(a) ? JR_ERR_DIV_ZERO : JR_OK));
    if (!value_is_zero(a)) {
        CHECK(value_is_zero(q));
        check_canonical(s, q);
        CHECK(j_bigint_mod(s, zero, a, &r) == JR_OK);
        CHECK(value_is_zero(r));
        check_canonical(s, r);
    }
}

static void test_divmod_int64_traps(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);

    JValue min = j_bigint_from_i64(s, INT64_MIN);
    JValue minus_one = j_bigint_from_i64(s, -1);
    JValue q = j_value_float(1.5);
    JValue r = j_value_float(1.5);
    /* python: divmod(-2**63, -1) == (2**63, 0) */
    CHECK(j_bigint_div(s, min, minus_one, &q) == JR_OK);
    expect_str(s, q, "9223372036854775808");
    CHECK(j_bigint_cmp(s, q, parse_ok(s, "9223372036854775808")) == 0);
    CHECK(j_bigint_mod(s, min, minus_one, &r) == JR_OK);
    expect_str(s, r, "0");
    JValue q2 = j_value_float(1.5);
    JValue r2 = j_value_float(1.5);
    CHECK(j_bigint_divmod(s, min, minus_one, &q2, &r2) == JR_OK);
    expect_str(s, q2, "9223372036854775808");
    expect_str(s, r2, "0");
    verify_divmod(s, min, minus_one, q2, r2);
    expect_str(s, min, "-9223372036854775808");
    expect_str(s, minus_one, "-1");

    /* Identity boundaries for several operands. */
    check_div_identities(s, j_bigint_from_i64(s, INT64_MIN));
    check_div_identities(s, j_bigint_from_i64(s, INT64_MAX));
    check_div_identities(s, parse_ok(s, BIG_A));
    check_div_identities(s, parse_ok(s, NEG_BIG_A));
    check_div_identities(s, parse_ok(s, A2_POS));
    check_div_identities(s, j_bigint_from_i64(s, 1));
    check_div_identities(s, j_bigint_from_i64(s, -1));
    check_div_identities(s, j_bigint_from_i64(s, 0));

    j_rt_free(s);
}

static void test_divmod_random(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    for (int i = 0; i < 1500; ++i) {
        JValue a = random_operand(s);
        JValue b = random_operand(s);
        if (value_is_zero(b)) {
            b = j_bigint_from_i64(s, -7);
        }
        JValue q = j_value_float(1.5);
        JValue r = j_value_float(1.5);
        CHECK(j_bigint_divmod(s, a, b, &q, &r) == JR_OK);
        verify_divmod(s, a, b, q, r);
        if ((i % 150) == 149) {
            /* Keep each state's object list bounded. */
            j_rt_free(s);
            s = new_test_state();
            CHECK(s != NULL);
        }
    }
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* Power                                                               */
/* ------------------------------------------------------------------ */

struct PowCase {
    const char* base;
    const char* exp;
    const char* expected;
};

static const struct PowCase pow_anchor_cases[] = {
    { "2", "10", "1024" },
    { "-2", "10", "1024" },
    { "-2", "101",
      "-2535301200456458802993406410752" },
    { "3", "50", "717897987691852588770249" },
    { "10", "30", "1000000000000000000000000000000" },
    { "2", "1000", P2_1000 },
    { "7", "200", P7_200 },
    { "123456789", "3", "1881676371789154860897069" },
    /* python: 0**0 == 1 */
    { "0", "0", "1" },
    { "0", "1", "0" },
    { "0", "7", "0" },
    { "5", "0", "1" },
    { "-5", "0", "1" },
    { "1", "0", "1" },
    { "1", "123456789012345678901234567890", "1" },
    { "-1", "0", "1" },
    { "-1", "1", "-1" },
    { "-1", "2", "1" },
    { "-1", "100000000000000000000", "1" },
    { "-1", "100000000000000000001", "-1" },
    { "-2", "0", "1" },
    { "-2", "1", "-2" },
    { "-3", "17", "-129140163" },
    { "-7", "9", "-40353607" },
    { "2", "32", "4294967296" },
    { "4294967296", "2", "18446744073709551616" },
    { "4294967295", "2", "18446744065119617025" },
    { "-4294967296", "3", "-79228162514264337593543950336" }
};

static void test_pow_anchors(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    for (size_t i = 0; i < sizeof pow_anchor_cases / sizeof pow_anchor_cases[0]; ++i) {
        const struct PowCase* c = &pow_anchor_cases[i];
        JValue b = parse_ok(s, c->base);
        JValue e = parse_ok(s, c->exp);
        JValue out = j_value_float(1.5);
        CHECK(j_bigint_pow(s, b, e, &out) == JR_OK);
        expect_str(s, out, c->expected);
        CHECK(si_distinct_objects(out, b) && si_distinct_objects(out, e));
        expect_str(s, b, c->base);
        expect_str(s, e, c->exp);
    }
    j_rt_free(s);
}

static void test_pow_cross_and_identities(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);

    /* pow(base, n) == base multiplied n times (n <= 8). */
    static const char* bases[] = {
        "-7", "-2", "-1", "0", "1", "2", "3", "5", "10",
        "123456789012345678901234567890",
        "-999999999999999999999999999999"
    };
    for (size_t bi = 0; bi < sizeof bases / sizeof bases[0]; ++bi) {
        JValue base = parse_ok(s, bases[bi]);
        JValue chain = i64v(s, 1);
        for (int n = 0; n <= 8; ++n) {
            if (n > 0) {
                chain = j_bigint_mul(s, chain, base);
            }
            JValue p = j_value_float(1.5);
            CHECK(j_bigint_pow(s, base, j_bigint_from_i64(s, n), &p) == JR_OK);
            check_canonical(s, p);
            CHECK(j_bigint_cmp(s, p, chain) == 0);
        }
    }

    /* Power identities: x^(a+b), (x^a)^b, (x*y)^n for small exponents. */
    for (int i = 0; i < 400; ++i) {
        int64_t x = (int64_t)(rng_next() % 41u) - 20;
        int64_t y = (int64_t)(rng_next() % 41u) - 20;
        int a = (int)(rng_next() % 5u);
        int b = (int)(rng_next() % 5u);
        JValue xv = j_bigint_from_i64(s, x);
        JValue yv = j_bigint_from_i64(s, y);
        JValue pa = j_value_float(1.5);
        JValue pb = j_value_float(1.5);
        JValue pab = j_value_float(1.5);
        CHECK(j_bigint_pow(s, xv, j_bigint_from_i64(s, a), &pa) == JR_OK);
        CHECK(j_bigint_pow(s, xv, j_bigint_from_i64(s, b), &pb) == JR_OK);
        CHECK(j_bigint_pow(s, xv, j_bigint_from_i64(s, a + b), &pab) == JR_OK);
        check_eq(s, pab, j_bigint_mul(s, pa, pb));

        JValue nested = j_value_float(1.5);
        CHECK(j_bigint_pow(s, pa, j_bigint_from_i64(s, b), &nested) == JR_OK);
        JValue flat = j_value_float(1.5);
        CHECK(j_bigint_pow(s, xv, j_bigint_from_i64(s, a * b), &flat) == JR_OK);
        check_eq(s, nested, flat);

        JValue prod = j_bigint_mul(s, xv, yv);
        JValue pprod = j_value_float(1.5);
        CHECK(j_bigint_pow(s, prod, j_bigint_from_i64(s, a), &pprod) == JR_OK);
        JValue pa_b = j_value_float(1.5);
        JValue pb_b = j_value_float(1.5);
        CHECK(j_bigint_pow(s, xv, j_bigint_from_i64(s, a), &pa_b) == JR_OK);
        CHECK(j_bigint_pow(s, yv, j_bigint_from_i64(s, a), &pb_b) == JR_OK);
        check_eq(s, pprod, j_bigint_mul(s, pa_b, pb_b));

        if ((i % 100) == 99) {
            j_rt_free(s);
            s = new_test_state();
            CHECK(s != NULL);
        }
    }
    j_rt_free(s);
}

static void test_pow_errors(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue base = parse_ok(s, "123456789012345678901234567890");
    JValue zero = i64v(s, 0);
    JValue one = i64v(s, 1);
    JValue neg_one = i64v(s, -1);
    JValue neg_min = j_bigint_from_i64(s, INT64_MIN);
    JValue neg_big = parse_ok(s, "-1267650600228229401496703205376");
    JValue two = i64v(s, 2);
    JValue neg_two = i64v(s, -2);
    JValue erange = j_bigint_from_i64(s, 268435457);

    /* exp < 0 -> JR_ERR_BAD_VALUE, zero side effects (incl. INT64_MIN and
     * a negative BigInt exponent). */
    {
        JValue exps[3] = { neg_one, neg_min, neg_big };
        for (int i = 0; i < 3; ++i) {
            size_t before = j_gc_object_count(s);
            JValue out = j_value_float(3.25);
            Snapshot sb;
            Snapshot se;
            snap_take(s, base, &sb);
            snap_take(s, exps[i], &se);
            CHECK(j_bigint_pow(s, base, exps[i], &out) == JR_ERR_BAD_VALUE);
            CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
            CHECK(j_gc_object_count(s) == before);
            snap_expect(s, base, &sb);
            snap_expect(s, exps[i], &se);
            snap_free(&sb);
            snap_free(&se);
        }
    }
    /* Step ordering: negative exponent wins for 0, 1 and -1 bases. */
    {
        JValue out = j_value_float(3.25);
        size_t before = j_gc_object_count(s);
        CHECK(j_bigint_pow(s, zero, neg_one, &out) == JR_ERR_BAD_VALUE);
        CHECK(j_bigint_pow(s, one, neg_one, &out) == JR_ERR_BAD_VALUE);
        CHECK(j_bigint_pow(s, neg_one, neg_big, &out) == JR_ERR_BAD_VALUE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
    }
    /* RANGE pre-checks, zero allocation / zero side effects. */
    {
        size_t before = j_gc_object_count(s);
        JValue out = j_value_float(3.25);
        CHECK(j_bigint_pow(s, two, erange, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_pow(s, neg_two, erange, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
        CHECK(j_bigint_pow(s, base, erange, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);

        /* exp > SIZE_MAX / L path (2^64 as exponent). */
        JValue e_huge = parse_ok(s, "18446744073709551616");
        JValue ten = i64v(s, 10);
        JValue e_bigexp = parse_ok(s, "1000000000");
        Snapshot s10;
        Snapshot seh;
        snap_take(s, ten, &s10);
        snap_take(s, e_huge, &seh);
        before = j_gc_object_count(s);
        CHECK(j_bigint_pow(s, two, e_huge, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
        CHECK(j_bigint_pow(s, ten, e_bigexp, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
        snap_expect(s, ten, &s10);
        snap_expect(s, e_huge, &seh);
        snap_free(&s10);
        snap_free(&seh);
    }
    /* exp == 0 succeeds unconditionally, even for near-limit bases. */
    {
        JValue bigbase = parse_ok(s, BIG_A);
        size_t before = j_gc_object_count(s);
        JValue out = j_value_float(3.25);
        CHECK(j_bigint_pow(s, bigbase, zero, &out) == JR_OK);
        expect_str(s, out, "1");
        CHECK(si_distinct_objects(out, bigbase) && si_distinct_objects(out, zero));
        /* Normal form: 1 is the JV_INT immediate -> no new object. */
        CHECK(j_gc_object_count(s) == before);
        CHECK(j_bigint_pow(s, zero, zero, &out) == JR_OK);
        expect_str(s, out, "1");
        CHECK(j_bigint_pow(s, two, zero, &out) == JR_OK);
        expect_str(s, out, "1");
    }
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* Bit operations                                                      */
/* ------------------------------------------------------------------ */

struct BitCase {
    const char* a;
    const char* b;
    const char* anded;
    const char* ored;
    const char* xored;
};

static const struct BitCase bit_anchor_cases[] = {
    /* python: -5 & -3 == -7, -5 | -3 == -1, -5 ^ -3 == 6 */
    { "-5", "-3", "-7", "-1", "6" },
    /* python: -5 & 3 == 3, -5 | 3 == -5, -5 ^ 3 == -8 */
    { "-5", "3", "3", "-5", "-8" },
    { "5", "3", "1", "7", "6" },
    /* python: -4 & 3 == 0, -4 | 3 == -1, -4 ^ 3 == -1 */
    { "-4", "3", "0", "-1", "-1" },
    /* python: -4 & 7 == 4, -4 | 7 == -1, -4 ^ 7 == -5 */
    { "-4", "7", "4", "-1", "-5" },
    { "-1", BIG_A, BIG_A, "-1",
      "-12345678901234567890123456789012345678901234567890123456789012345678901234567891" },
    { BIG_A, BIG_B,
      "87171156214599985890256781370703478784000",
      "12345678901234567890123456789012345678912828843785400014109743218629296521215999",
      "12345678901234567890123456789012345678825657687570800028219486437258593042431999" },
    { NEG_BIG_A, BIG_B,
      "11594275895276557320730872950395286648108",
      "-12345678901234567890123456789012345678814063411675523470898755564308197755783889",
      "-12345678901234567890123456789012345678825657687570800028219486437258593042431997" },
    { NEG_BIG_A, NEG_BIG_B,
      "-12345678901234567890123456789012345678912828843785400014109743218629296521215998",
      "-87171156214599985890256781370703478784001",
      "12345678901234567890123456789012345678825657687570800028219486437258593042431997" },
    /* python: (2**96 - 1) & (2**32 + 7) */
    { "79228162514264337593543950335", "4294967303",
      "4294967303", "79228162514264337593543950335",
      "79228162514264337589248983032" },
    { "-79228162514264337593543950336", "18446744073709551615",
      "0", "-79228162495817593519834398721",
      "-79228162495817593519834398721" },
    /* python: (2**128 - 1) & 0xFFFF == 0xFFFF */
    { "340282366920938463463374607431768211455", "65535",
      "65535", "340282366920938463463374607431768211455",
      "340282366920938463463374607431768145920" },
    /* python: (2**32 - 1) ^ (2**32 - 1) == 0 */
    { "4294967295", "4294967295", "4294967295", "4294967295", "0" }
};

static void test_bits_anchors(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    for (size_t i = 0; i < sizeof bit_anchor_cases / sizeof bit_anchor_cases[0]; ++i) {
        const struct BitCase* c = &bit_anchor_cases[i];
        JValue a = parse_ok(s, c->a);
        JValue b = parse_ok(s, c->b);
        Snapshot sa;
        Snapshot sb;
        snap_take(s, a, &sa);
        snap_take(s, b, &sb);

        JValue av = j_bigint_and(s, a, b);
        JValue ov = j_bigint_or(s, a, b);
        JValue xv = j_bigint_xor(s, a, b);
        expect_str(s, av, c->anded);
        expect_str(s, ov, c->ored);
        expect_str(s, xv, c->xored);
        CHECK(si_distinct_objects(av, a) && si_distinct_objects(av, b));
        CHECK(si_distinct_objects(ov, a) && si_distinct_objects(ov, b));
        CHECK(si_distinct_objects(xv, a) && si_distinct_objects(xv, b));
        CHECK(si_distinct_objects(av, ov) && si_distinct_objects(av, xv) && si_distinct_objects(ov, xv));

        /* Symbol rules. */
        int sx = value_sign(a);
        int sy = value_sign(b);
        CHECK((value_sign(av) < 0) == (sx < 0 && sy < 0));
        CHECK((value_sign(ov) < 0) == (sx < 0 || sy < 0));
        CHECK((value_sign(xv) < 0) == ((sx < 0) != (sy < 0)));

        /* -1 is the identity for AND and absorbing for OR. */
        JValue neg_one = i64v(s, -1);
        check_eq(s, j_bigint_and(s, a, neg_one), a);
        check_eq(s, j_bigint_or(s, a, neg_one), neg_one);
        check_eq(s, j_bigint_xor(s, a, neg_one), j_bigint_inv(s, a));

        snap_expect(s, a, &sa);
        snap_expect(s, b, &sb);
        snap_free(&sa);
        snap_free(&sb);
    }
    j_rt_free(s);
}

struct InvCase {
    const char* x;
    const char* expected;
};

static const struct InvCase inv_anchor_cases[] = {
    { "0", "-1" },
    { "1", "-2" },
    { "-1", "0" },
    { "5", "-6" },
    { "-6", "5" },
    { BIG_A,
      "-12345678901234567890123456789012345678901234567890123456789012345678901234567891" },
    { NEG_BIG_A,
      "12345678901234567890123456789012345678901234567890123456789012345678901234567889" },
    { "79228162514264337593543950335", "-79228162514264337593543950336" },
    { "-79228162514264337593543950336", "79228162514264337593543950335" }
};

static void test_inv_anchors(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue zero = i64v(s, 0);
    JValue one = i64v(s, 1);
    for (size_t i = 0; i < sizeof inv_anchor_cases / sizeof inv_anchor_cases[0]; ++i) {
        JValue x = parse_ok(s, inv_anchor_cases[i].x);
        JValue r = j_bigint_inv(s, x);
        expect_str(s, r, inv_anchor_cases[i].expected);
        CHECK(si_distinct_objects(r, x));
        check_eq(s, j_bigint_inv(s, r), x);
        /* inv(x) == -(x + 1) = 0 - (x + 1) */
        JValue by_arith = j_bigint_sub(s, zero, j_bigint_add(s, x, one));
        check_eq(s, r, by_arith);
        expect_str(s, x, inv_anchor_cases[i].x);
    }
    j_rt_free(s);
}

static void test_bits_properties(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue zero = i64v(s, 0);
    JValue minus_one = i64v(s, -1);
    JValue two = i64v(s, 2);

    for (int i = 0; i < 1000; ++i) {
        JValue x = random_operand(s);
        JValue y = random_operand(s);
        JValue z = random_operand(s);

        JValue x_and_y = j_bigint_and(s, x, y);
        JValue x_or_y = j_bigint_or(s, x, y);
        JValue x_xor_y = j_bigint_xor(s, x, y);
        JValue inv_x = j_bigint_inv(s, x);
        JValue inv_y = j_bigint_inv(s, y);

        /* Idempotence / self-inverse. */
        check_eq(s, j_bigint_and(s, x, x), x);
        check_eq(s, j_bigint_or(s, x, x), x);
        JValue xx = j_bigint_xor(s, x, x);
        CHECK(value_is_zero(xx));
        check_canonical(s, xx);
        check_eq(s, j_bigint_inv(s, inv_x), x);

        /* Units / absorbs. */
        check_eq(s, j_bigint_and(s, x, zero), zero);
        check_eq(s, j_bigint_or(s, x, zero), x);
        check_eq(s, j_bigint_xor(s, x, zero), x);
        check_eq(s, j_bigint_and(s, x, minus_one), x);
        check_eq(s, j_bigint_or(s, x, minus_one), minus_one);
        check_eq(s, j_bigint_xor(s, x, minus_one), inv_x);

        /* De Morgan. */
        check_eq(s, x_or_y,
                 j_bigint_inv(s, j_bigint_and(s, inv_x, inv_y)));
        check_eq(s, x_and_y,
                 j_bigint_inv(s, j_bigint_or(s, inv_x, inv_y)));
        check_eq(s, j_bigint_inv(s, x_and_y),
                 j_bigint_or(s, inv_x, inv_y));
        check_eq(s, j_bigint_inv(s, x_or_y),
                 j_bigint_and(s, inv_x, inv_y));

        /* XOR group: commutativity, associativity, cancellation. */
        check_eq(s, x_xor_y, j_bigint_xor(s, y, x));
        check_eq(s, j_bigint_and(s, x, y), j_bigint_and(s, y, x));
        check_eq(s, j_bigint_or(s, x, y), j_bigint_or(s, y, x));
        check_eq(s, j_bigint_xor(s, x_xor_y, y), x);
        check_eq(s, j_bigint_xor(s, j_bigint_xor(s, x, y), z),
                 j_bigint_xor(s, x, j_bigint_xor(s, y, z)));
        check_eq(s, x_xor_y,
                 j_bigint_and(s, x_or_y, j_bigint_inv(s, x_and_y)));
        check_eq(s, j_bigint_xor(s, inv_x, y),
                 j_bigint_inv(s, x_xor_y));

        /* Cross-checks with arithmetic. */
        JValue lhs_add = j_bigint_add(s, x, y);
        JValue rhs_add = j_bigint_add(
            s, x_xor_y,
            j_bigint_mul(s, two, j_bigint_and(s, x, y)));
        check_eq(s, lhs_add, rhs_add);

        JValue lhs_sub = j_bigint_sub(s, x, y);
        JValue rhs_sub = j_bigint_sub(
            s, x_xor_y,
            j_bigint_mul(s, two, j_bigint_and(s, inv_x, y)));
        check_eq(s, lhs_sub, rhs_sub);

        /* Sign rules. */
        int sx = value_sign(x);
        int sy = value_sign(y);
        CHECK((value_sign(x_and_y) < 0) == (sx < 0 && sy < 0));
        CHECK((value_sign(x_or_y) < 0) == (sx < 0 || sy < 0));
        CHECK((value_sign(x_xor_y) < 0) == ((sx < 0) != (sy < 0)));

        if ((i % 100) == 99) {
            j_rt_free(s);
            s = new_test_state();
            CHECK(s != NULL);
            zero = i64v(s, 0);
            minus_one = i64v(s, -1);
            two = i64v(s, 2);
        }
    }
    j_rt_free(s);
}

static void test_bits_width_independence(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue neg_one = i64v(s, -1);
    JValue minus_four = i64v(s, -4);
    static const char* widths[] = {
        "4294967295", "4294967296", "18446744073709551615",
        "340282366920938463463374607431768211455",
        "-340282366920938463463374607431768211456",
        "-115792089237316195423570985008687907853269984665640564039457584007913129639936",
        BIG_A, NEG_BIG_A
    };
    for (size_t i = 0; i < sizeof widths / sizeof widths[0]; ++i) {
        JValue x = parse_ok(s, widths[i]);
        check_eq(s, j_bigint_and(s, neg_one, x), x);
        check_eq(s, j_bigint_and(s, x, neg_one), x);
        check_eq(s, j_bigint_or(s, neg_one, x), neg_one);
        check_eq(s, j_bigint_or(s, x, neg_one), neg_one);
        JValue inv = j_bigint_inv(s, x);
        check_eq(s, j_bigint_xor(s, neg_one, x), inv);
        check_eq(s, j_bigint_xor(s, x, neg_one), inv);
        /* The shorter -1 operand must not truncate the wider x.  The
         * object-level limb-width check only applies to BigInt operands;
         * i64-range values are JV_INT immediates and were verified by
         * value above. */
        JValue r = j_bigint_and(s, neg_one, x);
        if (r.tag == JV_BIGINT && x.tag == JV_BIGINT) {
            CHECK(((const JBigInt*)r.as.ptr)->nlimbs ==
                  ((const JBigInt*)x.as.ptr)->nlimbs);
        }
        CHECK(j_bigint_cmp(s, r, x) == 0);
    }
    /* -4 & 3 == 0, -4 & 7 == 4, -4 | 3 == -1 (mixed widths). */
    JValue three = i64v(s, 3);
    JValue seven = i64v(s, 7);
    expect_str(s, j_bigint_and(s, minus_four, three), "0");
    expect_str(s, j_bigint_and(s, minus_four, seven), "4");
    expect_str(s, j_bigint_or(s, minus_four, three), "-1");
    /* Short operand against a long one must not truncate the long side. */
    JValue wide = parse_ok(s, "79228162514264337593543950335"); /* 2^96 - 1 */
    check_eq(s, j_bigint_and(s, wide, i64v(s, 65535)), i64v(s, 65535));
    JValue wide_plus = parse_ok(s, "79228162514264337593543954432"); /* 2^96 + 4096 */
    expect_str(s, j_bigint_and(s, wide_plus, i64v(s, 65535)), "4096");
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* Shifts                                                              */
/* ------------------------------------------------------------------ */

struct ShiftCase {
    const char* a;
    const char* n;
    const char* expected;
};

static const struct ShiftCase shl_anchor_cases[] = {
    /* python: 1 << 10 == 1024 */
    { "1", "10", "1024" },
    /* python: 3 << 4 == 48 */
    { "3", "4", "48" },
    /* python: -3 << 4 == -48 */
    { "-3", "4", "-48" },
    /* python: 12345678901234567890 << 32 */
    { "12345678901234567890", "32", "53024287127719683112241725440" },
    /* python: -7 << 1 == -14 */
    { "-7", "1", "-14" },
    { "4294967295", "32", "18446744069414584320" },
    { "-1", "100", "-1267650600228229401496703205376" },
    { "0", "100", "0" },
    { "1", "0", "1" },
    { "12345678901234567890", "0", "12345678901234567890" },
    { "-12345678901234567890", "33",
      "-106048574255439366224483450880" },
    { "255", "24", "4278190080" }
};

static const struct ShiftCase shr_anchor_cases[] = {
    /* python: 7 >> 1 == 3 */
    { "7", "1", "3" },
    /* python: -7 >> 1 == -4 */
    { "-7", "1", "-4" },
    { "6", "1", "3" },
    { "-6", "1", "-3" },
    /* python: 7 >> 100 == 0 */
    { "7", "100", "0" },
    /* python: -7 >> 100 == -1 */
    { "-7", "100", "-1" },
    { "-1", "0", "-1" },
    { "-1", "1000000", "-1" },
    { "53024287127719683112241725440", "32", "12345678901234567890" },
    /* python: -2**64 >> 32 == -2**32 */
    { "-18446744073709551616", "32", "-4294967296" },
    { "12345678901234567890", "0", "12345678901234567890" },
    { "12345678901234567890", "64", "0" },
    { "-12345678901234567890", "64", "-1" },
    { "18446744073709551615", "63", "1" },
    { "-18446744073709551616", "63", "-2" },
    { "-18446744073709551616", "64", "-1" }
};

static void test_shift_anchors(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    for (size_t i = 0; i < sizeof shl_anchor_cases / sizeof shl_anchor_cases[0]; ++i) {
        const struct ShiftCase* c = &shl_anchor_cases[i];
        JValue a = parse_ok(s, c->a);
        JValue n = parse_ok(s, c->n);
        JValue out = j_value_float(1.5);
        CHECK(j_bigint_shl(s, a, n, &out) == JR_OK);
        expect_str(s, out, c->expected);
        CHECK(si_distinct_objects(out, a) && si_distinct_objects(out, n));
        expect_str(s, a, c->a);
        expect_str(s, n, c->n);
    }
    for (size_t i = 0; i < sizeof shr_anchor_cases / sizeof shr_anchor_cases[0]; ++i) {
        const struct ShiftCase* c = &shr_anchor_cases[i];
        JValue a = parse_ok(s, c->a);
        JValue n = parse_ok(s, c->n);
        JValue out = j_value_float(1.5);
        CHECK(j_bigint_shr(s, a, n, &out) == JR_OK);
        expect_str(s, out, c->expected);
        CHECK(si_distinct_objects(out, a) && si_distinct_objects(out, n));
    }
    /* shl(a, 0) and shr(a, 0) return fresh objects equal to a. */
    {
        JValue a = parse_ok(s, BIG_A);
        JValue zero_n = i64v(s, 0);
        JValue l = j_value_float(1.5);
        JValue r = j_value_float(1.5);
        CHECK(j_bigint_shl(s, a, zero_n, &l) == JR_OK);
        CHECK(j_bigint_shr(s, a, zero_n, &r) == JR_OK);
        CHECK(si_distinct_objects(l, a));
        CHECK(si_distinct_objects(r, a));
        CHECK(si_distinct_objects(l, r));
        expect_str(s, l, BIG_A);
        expect_str(s, r, BIG_A);
    }
    j_rt_free(s);
}

static void test_shift_zero_and_huge_counts(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    /* a == 0 succeeds for any non-negative n, including huge counts. */
    JValue zero = i64v(s, 0);
    static const char* huge_counts[] = {
        "0", "1", "18446744073709551615",
        "340282366920938463463374607431768211455",
        "100000000000000000000000000000000000000000000000000000000000"
    };
    for (size_t i = 0; i < sizeof huge_counts / sizeof huge_counts[0]; ++i) {
        JValue n = parse_ok(s, huge_counts[i]);
        JValue out = j_value_float(1.5);
        CHECK(j_bigint_shl(s, zero, n, &out) == JR_OK);
        expect_str(s, out, "0");
        CHECK(si_distinct_objects(out, zero) && si_distinct_objects(out, n));
        CHECK(j_bigint_shr(s, zero, n, &out) == JR_OK);
        expect_str(s, out, "0");
        CHECK(si_distinct_objects(out, zero) && si_distinct_objects(out, n));
    }
    /* Negative a: shr by >= bitlen is -1 for arbitrarily large counts. */
    JValue pos7 = i64v(s, 7);
    JValue neg7 = i64v(s, -7);
    for (size_t i = 2; i < sizeof huge_counts / sizeof huge_counts[0]; ++i) {
        JValue n = parse_ok(s, huge_counts[i]);
        JValue out = j_value_float(1.5);
        CHECK(j_bigint_shr(s, pos7, n, &out) == JR_OK);
        expect_str(s, out, "0");
        CHECK(j_bigint_shr(s, neg7, n, &out) == JR_OK);
        expect_str(s, out, "-1");
    }
    JValue huge_big = parse_ok(s, BIG_A);
    JValue out = j_value_float(1.5);
    CHECK(j_bigint_shr(s, pos7, huge_big, &out) == JR_OK);
    expect_str(s, out, "0");
    CHECK(j_bigint_shr(s, neg7, huge_big, &out) == JR_OK);
    expect_str(s, out, "-1");
    j_rt_free(s);
}

static void test_shift_properties(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue two = i64v(s, 2);
    for (int i = 0; i < 1000; ++i) {
        JValue a = random_operand(s);
        int n = (int)(rng_next() % 200u);
        int m = (int)(rng_next() % 60u);
        JValue nv = j_bigint_from_i64(s, n);
        JValue mv = j_bigint_from_i64(s, m);
        JValue shl_a = j_value_float(1.5);
        JValue shr_a = j_value_float(1.5);
        CHECK(j_bigint_shl(s, a, nv, &shl_a) == JR_OK);
        CHECK(j_bigint_shr(s, a, nv, &shr_a) == JR_OK);
        check_canonical(s, shl_a);
        check_canonical(s, shr_a);

        /* (a << n) >> n == a */
        JValue back = j_value_float(1.5);
        CHECK(j_bigint_shr(s, shl_a, nv, &back) == JR_OK);
        check_eq(s, back, a);

        /* shr(a,n) == div(a, 2**n); shl(a,n) == mul(a, 2**n). */
        JValue p2n = j_value_float(1.5);
        CHECK(j_bigint_pow(s, two, nv, &p2n) == JR_OK);
        JValue q = j_value_float(1.5);
        CHECK(j_bigint_div(s, a, p2n, &q) == JR_OK);
        check_eq(s, shr_a, q);
        check_eq(s, shl_a, j_bigint_mul(s, a, p2n));

        /* a << m << n == a << (m+n) */
        JValue shl_m = j_value_float(1.5);
        CHECK(j_bigint_shl(s, a, mv, &shl_m) == JR_OK);
        JValue left = j_value_float(1.5);
        CHECK(j_bigint_shl(s, shl_m, nv, &left) == JR_OK);
        JValue right = j_value_float(1.5);
        CHECK(j_bigint_shl(s, a, j_bigint_from_i64(s, m + n), &right) == JR_OK);
        check_eq(s, left, right);

        if ((i % 100) == 99) {
            j_rt_free(s);
            s = new_test_state();
            CHECK(s != NULL);
            two = i64v(s, 2);
        }
    }
    j_rt_free(s);
}

static void test_shift_errors_and_limit(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue a = parse_ok(s, BIG_A);
    JValue zero = i64v(s, 0);
    JValue one = i64v(s, 1);
    JValue neg_one = i64v(s, -1);
    JValue neg_min = j_bigint_from_i64(s, INT64_MIN);
    JValue neg_big = parse_ok(s, "-1267650600228229401496703205376");
    JValue n_limit = j_bigint_from_i64(s, 536870880);
    JValue n_ok = j_bigint_from_i64(s, 536870879);
    JValue n_huge = parse_ok(s, "18446744073709551615");

    /* n < 0 -> JR_ERR_BAD_VALUE for both shifts, zero side effects. */
    {
        JValue negs[3] = { neg_one, neg_min, neg_big };
        for (int i = 0; i < 3; ++i) {
            size_t before = j_gc_object_count(s);
            JValue out = j_value_float(3.25);
            Snapshot sa;
            Snapshot sn;
            snap_take(s, a, &sa);
            snap_take(s, negs[i], &sn);
            CHECK(j_bigint_shl(s, a, negs[i], &out) == JR_ERR_BAD_VALUE);
            CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
            CHECK(j_bigint_shr(s, a, negs[i], &out) == JR_ERR_BAD_VALUE);
            CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
            /* 0 with a negative count is still BAD_VALUE. */
            CHECK(j_bigint_shl(s, zero, negs[i], &out) == JR_ERR_BAD_VALUE);
            CHECK(j_bigint_shr(s, zero, negs[i], &out) == JR_ERR_BAD_VALUE);
            CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
            CHECK(j_gc_object_count(s) == before);
            snap_expect(s, a, &sa);
            snap_expect(s, negs[i], &sn);
            snap_free(&sa);
            snap_free(&sn);
        }
    }

    /* shl pre-check over the limit -> JR_ERR_RANGE, zero side effects. */
    {
        size_t before = j_gc_object_count(s);
        JValue out = j_value_float(3.25);
        CHECK(j_bigint_shl(s, one, n_limit, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
        CHECK(j_bigint_shl(s, neg_one, n_limit, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
        CHECK(j_bigint_shl(s, a, n_limit, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
        CHECK(j_bigint_shl(s, one, n_huge, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
    }

    /* shl(1, 536870879): success at the exact frozen boundary.  The result
     * is 2^536870879 -> bit 536870879 lives in limb 16777214 bit 31 and
     * the canonical limb count is 16777215. */
    {
        size_t before = j_gc_object_count(s);
        JValue out = j_value_float(3.25);
        CHECK(j_bigint_shl(s, one, n_ok, &out) == JR_OK);
        CHECK(j_gc_object_count(s) == before + 1);
        check_canonical(s, out);
        const JBigInt* r = (const JBigInt*)out.as.ptr;
        CHECK(r->sign == 0);
        CHECK(r->nlimbs == (size_t)16777215);
        CHECK(r->limbs[0] == 0);
        CHECK(r->limbs[16777213] == 0);
        CHECK(r->limbs[16777214] == 0x80000000u);
        CHECK(si_distinct_objects(out, one) && si_distinct_objects(out, n_ok));
        /* Shifting back recovers 1 and must be cheap. */
        JValue back = j_value_float(3.25);
        CHECK(j_bigint_shr(s, out, n_ok, &back) == JR_OK);
        expect_str(s, back, "1");
    }
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* i64 conversions                                                     */
/* ------------------------------------------------------------------ */

struct FitsCase {
    const char* text;
    bool fits;
    int64_t value;
};

static const struct FitsCase fits_cases[] = {
    { "0", true, 0 },
    { "1", true, 1 },
    { "-1", true, -1 },
    { "9223372036854775806", true, INT64_MAX - 1 },
    { "9223372036854775807", true, INT64_MAX },
    { "9223372036854775808", false, 0 },
    { "-9223372036854775807", true, INT64_MIN + 1 },
    { "-9223372036854775808", true, INT64_MIN },
    { "-9223372036854775809", false, 0 },
    { "18446744073709551615", false, 0 },
    { "18446744073709551616", false, 0 },
    { "-18446744073709551616", false, 0 },
    { "1267650600228229401496703205376", false, 0 },
    { "-1267650600228229401496703205376", false, 0 },
    { BIG_A, false, 0 },
    { NEG_BIG_A, false, 0 }
};

static void test_i64_conversion(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    const int64_t sentinel = (int64_t)0x1122334455667788LL;

    for (size_t i = 0; i < sizeof fits_cases / sizeof fits_cases[0]; ++i) {
        JValue v = parse_ok(s, fits_cases[i].text);
        size_t before = j_gc_object_count(s);
        bool fits = j_bigint_fits_i64(s, v);
        CHECK(fits == fits_cases[i].fits);
        CHECK(j_gc_object_count(s) == before); /* no allocation */
        int64_t out = sentinel;
        JResult r = j_bigint_to_i64(s, v, &out);
        CHECK(j_gc_object_count(s) == before);
        if (fits_cases[i].fits) {
            CHECK(r == JR_OK);
            CHECK(out == fits_cases[i].value);
        } else {
            CHECK(r == JR_ERR_RANGE);
            CHECK(out == sentinel); /* out untouched on error */
        }
    }

    /* to_i64(from_i64(v)) round trip over int64 edge values. */
    static const int64_t edge_values[] = {
        0, 1, -1, 2, -2, 42, -42, INT64_MAX, INT64_MAX - 1,
        INT64_MIN, INT64_MIN + 1
    };
    for (size_t i = 0; i < sizeof edge_values / sizeof edge_values[0]; ++i) {
        int64_t v = edge_values[i];
        JValue bv = j_bigint_from_i64(s, v);
        bool fits = j_bigint_fits_i64(s, bv);
        CHECK(fits);
        int64_t out = sentinel;
        CHECK(j_bigint_to_i64(s, bv, &out) == JR_OK);
        CHECK(out == v);
    }

    /* Random full-range int64 sampling: fits == true and round trip exact. */
    for (int i = 0; i < 1000; ++i) {
        uint64_t bits = rng_next();
        int64_t v;
        memcpy(&v, &bits, sizeof v);
        if ((i % 17) == 0) {
            v = edge_values[i % (sizeof edge_values / sizeof edge_values[0])];
        }
        JValue bv = j_bigint_from_i64(s, v);
        CHECK(j_bigint_fits_i64(s, bv));
        int64_t out = sentinel;
        size_t before = j_gc_object_count(s);
        CHECK(j_bigint_to_i64(s, bv, &out) == JR_OK);
        CHECK(j_gc_object_count(s) == before);
        CHECK(out == v);
        /* from_i64(to_i64(x)) compares equal to x. */
        JValue again = j_bigint_from_i64(s, out);
        CHECK(j_bigint_cmp(s, again, bv) == 0);
    }

    /* Out-of-range values leave a sentinel untouched and allocate nothing. */
    {
        JValue big_pos = j_bigint_from_i64(s, INT64_MAX);
        JValue inc = parse_ok(s, "9223372036854775808");
        JValue sum = j_bigint_add(s, big_pos, i64v(s, 1));
        check_eq(s, sum, inc);
        JValue dec = parse_ok(s, "-9223372036854775809");
        JValue below = j_bigint_sub(s, j_bigint_from_i64(s, INT64_MIN), i64v(s, 1));
        check_eq(s, below, dec);
        JValue outs[2] = { inc, dec };
        for (int i = 0; i < 2; ++i) {
            CHECK(!j_bigint_fits_i64(s, outs[i]));
            size_t before = j_gc_object_count(s);
            int64_t out = sentinel;
            CHECK(j_bigint_to_i64(s, outs[i], &out) == JR_ERR_RANGE);
            CHECK(out == sentinel);
            CHECK(j_gc_object_count(s) == before);
        }
    }
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* Error codes and zero side effects                                   */
/* ------------------------------------------------------------------ */

/* Runs the whole recoverable-error matrix against s.  All operands are
 * rooted while the matrix runs so the same routine is valid in stress mode
 * (where any successful allocation would trigger a collection). */
static void run_error_matrix(JState* s) {
    size_t mark = j_root_mark(s);
    JValue a = parse_ok(s, "-12345678901234567890123456789012345678901234567890");
    j_root_push(s, &a);
    JValue zero = i64v(s, 0);
    j_root_push(s, &zero);
    JValue neg = i64v(s, -5);
    j_root_push(s, &neg);
    JValue one = i64v(s, 1);
    j_root_push(s, &one);
    JValue base = parse_ok(s, "123456789012345678901234567890");
    j_root_push(s, &base);
    JValue nbig = j_bigint_from_i64(s, 536870880);
    j_root_push(s, &nbig);
    JValue eneg_big = parse_ok(s, "-1267650600228229401496703205376");
    j_root_push(s, &eneg_big);
    JValue erange = j_bigint_from_i64(s, 268435457);
    j_root_push(s, &erange);

    Snapshot sa;
    Snapshot sbase;
    Snapshot snbig;
    Snapshot seneg;
    snap_take(s, a, &sa);
    snap_take(s, base, &sbase);
    snap_take(s, nbig, &snbig);
    snap_take(s, eneg_big, &seneg);

    /* DIV_ZERO: div, mod, divmod with b == 0. */
    {
        size_t before = j_gc_object_count(s);
        JValue out = j_value_float(3.25);
        JValue q = j_value_float(3.25);
        JValue r = j_value_float(3.25);
        CHECK(j_bigint_div(s, a, zero, &out) == JR_ERR_DIV_ZERO);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_mod(s, a, zero, &out) == JR_ERR_DIV_ZERO);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_divmod(s, a, zero, &q, &r) == JR_ERR_DIV_ZERO);
        CHECK(q.tag == JV_FLOAT && q.as.f == 3.25);
        CHECK(r.tag == JV_FLOAT && r.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
        CHECK(j_bigint_div(s, zero, zero, &out) == JR_ERR_DIV_ZERO);
        CHECK(j_bigint_mod(s, zero, zero, &out) == JR_ERR_DIV_ZERO);
        CHECK(j_bigint_divmod(s, zero, zero, &q, &r) == JR_ERR_DIV_ZERO);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(q.tag == JV_FLOAT && q.as.f == 3.25);
        CHECK(r.tag == JV_FLOAT && r.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
    }

    /* BAD_VALUE: negative pow exponent and negative shift count. */
    {
        size_t before = j_gc_object_count(s);
        JValue out = j_value_float(3.25);
        CHECK(j_bigint_pow(s, base, neg, &out) == JR_ERR_BAD_VALUE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_pow(s, base, eneg_big, &out) == JR_ERR_BAD_VALUE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_shl(s, a, neg, &out) == JR_ERR_BAD_VALUE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_shl(s, a, eneg_big, &out) == JR_ERR_BAD_VALUE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_shr(s, a, neg, &out) == JR_ERR_BAD_VALUE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_shr(s, a, eneg_big, &out) == JR_ERR_BAD_VALUE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_shr(s, zero, neg, &out) == JR_ERR_BAD_VALUE);
        CHECK(j_bigint_shl(s, zero, neg, &out) == JR_ERR_BAD_VALUE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
    }

    /* RANGE: pow and shl magnitude pre-checks. */
    {
        size_t before = j_gc_object_count(s);
        JValue out = j_value_float(3.25);
        CHECK(j_bigint_pow(s, base, erange, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_pow(s, a, erange, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_shl(s, one, nbig, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_bigint_shl(s, a, nbig, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
    }

    /* RANGE: to_i64 for an out-of-int64 value. */
    {
        size_t before = j_gc_object_count(s);
        int64_t out = (int64_t)0x1122334455667788LL;
        CHECK(j_bigint_to_i64(s, a, &out) == JR_ERR_RANGE);
        CHECK(out == (int64_t)0x1122334455667788LL);
        CHECK(j_bigint_to_i64(s, base, &out) == JR_ERR_RANGE);
        CHECK(out == (int64_t)0x1122334455667788LL);
        CHECK(j_gc_object_count(s) == before);
        CHECK(!j_bigint_fits_i64(s, a));
        CHECK(j_gc_object_count(s) == before);
    }

    snap_expect(s, a, &sa);
    snap_expect(s, base, &sbase);
    snap_expect(s, nbig, &snbig);
    snap_expect(s, eneg_big, &seneg);
    snap_free(&sa);
    snap_free(&sbase);
    snap_free(&snbig);
    snap_free(&seneg);
    j_root_restore(s, mark);
}

static void test_error_zero_side_effects(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    run_error_matrix(s);
    j_gc_set_stress(s, true);
    run_error_matrix(s);
    j_gc_set_stress(s, false);
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* Alias, fresh objects, immutability                                  */
/* ------------------------------------------------------------------ */

static void test_alias_fresh_and_immutability(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue a = parse_ok(s, NEG_BIG_A);
    JValue b = parse_ok(s, BIG_B);
    JValue three = i64v(s, 3);
    JValue one = i64v(s, 1);
    JValue zero = i64v(s, 0);
    JValue minus_one = i64v(s, -1);
    Snapshot sa;
    Snapshot sb;
    snap_take(s, a, &sa);
    snap_take(s, b, &sb);

    JValue q = j_value_float(1.5);
    JValue r = j_value_float(1.5);
    CHECK(j_bigint_div(s, a, b, &q) == JR_OK);
    CHECK(si_distinct_objects(q, a) && si_distinct_objects(q, b));
    CHECK(j_bigint_mod(s, a, b, &r) == JR_OK);
    CHECK(si_distinct_objects(r, a) && si_distinct_objects(r, b));
    JValue q2 = j_value_float(1.5);
    JValue r2 = j_value_float(1.5);
    CHECK(j_bigint_divmod(s, a, b, &q2, &r2) == JR_OK);
    CHECK(si_distinct_objects(q2, a) && si_distinct_objects(q2, b));
    CHECK(si_distinct_objects(r2, a) && si_distinct_objects(r2, b));
    CHECK(si_distinct_objects(q2, r2));

    JValue out = j_value_float(1.5);
    CHECK(j_bigint_pow(s, a, three, &out) == JR_OK);
    CHECK(si_distinct_objects(out, a) && si_distinct_objects(out, three));
    CHECK(j_bigint_shl(s, a, three, &out) == JR_OK);
    CHECK(si_distinct_objects(out, a) && si_distinct_objects(out, three));
    CHECK(j_bigint_shr(s, a, three, &out) == JR_OK);
    CHECK(si_distinct_objects(out, a) && si_distinct_objects(out, three));

    JValue av = j_bigint_and(s, a, b);
    JValue ov = j_bigint_or(s, a, b);
    JValue xv = j_bigint_xor(s, a, b);
    JValue iv = j_bigint_inv(s, a);
    CHECK(si_distinct_objects(av, a) && si_distinct_objects(av, b));
    CHECK(si_distinct_objects(ov, a) && si_distinct_objects(ov, b));
    CHECK(si_distinct_objects(xv, a) && si_distinct_objects(xv, b));
    CHECK(si_distinct_objects(iv, a));

    /* Same-value results are still fresh objects. */
    CHECK(j_bigint_div(s, a, one, &out) == JR_OK);
    CHECK(si_distinct_objects(out, a) && si_distinct_objects(out, one));
    check_eq(s, out, a);
    CHECK(j_bigint_shl(s, a, zero, &out) == JR_OK);
    CHECK(si_distinct_objects(out, a) && si_distinct_objects(out, zero));
    check_eq(s, out, a);
    CHECK(j_bigint_shr(s, a, zero, &out) == JR_OK);
    CHECK(si_distinct_objects(out, a) && si_distinct_objects(out, zero));
    check_eq(s, out, a);
    CHECK(si_distinct_objects(j_bigint_and(s, a, minus_one), a));
    check_eq(s, j_bigint_and(s, a, minus_one), a);
    CHECK(si_distinct_objects(j_bigint_or(s, a, zero), a));
    CHECK(j_bigint_pow(s, a, one, &out) == JR_OK);
    CHECK(si_distinct_objects(out, a) && si_distinct_objects(out, one));
    check_eq(s, out, a);
    CHECK(j_bigint_pow(s, three, one, &out) == JR_OK);
    JValue three_again = j_value_float(1.5);
    CHECK(j_bigint_pow(s, three, one, &three_again) == JR_OK);
    CHECK(si_distinct_objects(out, three_again));
    check_eq(s, out, three_again);

    /* Same handle passed for several parameters. */
    CHECK(j_bigint_divmod(s, a, a, &q, &r) == JR_OK);
    expect_str(s, q, "1");
    CHECK(value_is_zero(r));
    CHECK(si_distinct_objects(q, a) && si_distinct_objects(r, a) && si_distinct_objects(q, r));
    CHECK(j_bigint_div(s, a, a, &q) == JR_OK);
    expect_str(s, q, "1");
    CHECK(j_bigint_mod(s, a, a, &r) == JR_OK);
    CHECK(j_bigint_pow(s, three, three, &out) == JR_OK);
    expect_str(s, out, "27");
    CHECK(j_bigint_shl(s, three, three, &out) == JR_OK);
    expect_str(s, out, "24");
    CHECK(si_distinct_objects(j_bigint_and(s, a, a), a));
    check_eq(s, j_bigint_and(s, a, a), a);
    check_eq(s, j_bigint_or(s, a, a), a);
    JValue same_xor = j_bigint_xor(s, a, a);
    CHECK(value_is_zero(same_xor));
    check_canonical(s, same_xor);
    CHECK(si_distinct_objects(same_xor, a));

    /* Operands are immutable. */
    snap_expect(s, a, &sa);
    snap_expect(s, b, &sb);
    snap_free(&sa);
    snap_free(&sb);
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* GC: stress, churn                                                   */
/* ------------------------------------------------------------------ */

static void test_gc_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_stress(s, true);
    size_t mark = j_root_mark(s);

    JValue a = parse_ok(s, "-123456789012345678901234567890123456789");
    j_root_push(s, &a);
    JValue b = parse_ok(s, "987654321098765432109876543210");
    j_root_push(s, &b);
    JValue q = j_value_null();
    j_root_push(s, &q);
    JValue r = j_value_null();
    j_root_push(s, &r);
    JValue x = j_value_null();
    j_root_push(s, &x);
    JValue e = j_value_null();
    j_root_push(s, &e);

    /* RN-H-P-GC2: large-ish divmod under stress. */
    CHECK(j_bigint_divmod(s, a, b, &q, &r) == JR_OK);
    expect_str(s, q, "-124999999");
    expect_str(s, r, "137345679013734567901250000001");
    check_canonical(s, q);
    check_canonical(s, r);

    /* pow(2, 33) uses many squarings; 2^33 = 8589934592. */
    x = j_bigint_from_i64(s, 2);
    e = j_bigint_from_i64(s, 33);
    CHECK(j_bigint_pow(s, x, e, &q) == JR_OK);
    expect_str(s, q, "8589934592");
    check_canonical(s, q);

    /* Bit operations and inv under stress. */
    q = j_bigint_and(s, a, b);
    expect_str(s, q, "641030503170240138428891430634");
    q = j_bigint_or(s, a, b);
    expect_str(s, q, "-123456788665721860972709274209138344213");
    q = j_bigint_xor(s, a, b);
    expect_str(s, q, "-123456789306752364142949412638029774847");
    q = j_bigint_inv(s, a);
    expect_str(s, q, "123456789012345678901234567890123456788");

    /* Shifts under stress (small counts). */
    x = j_bigint_from_i64(s, -7);
    e = j_bigint_from_i64(s, 5);
    CHECK(j_bigint_pow(s, x, e, &q) == JR_OK);
    expect_str(s, q, "-16807");
    CHECK(j_bigint_shl(s, x, e, &q) == JR_OK);
    expect_str(s, q, "-224");
    CHECK(j_bigint_shr(s, x, e, &q) == JR_OK);
    expect_str(s, q, "-1");
    e = j_bigint_from_i64(s, 1);
    CHECK(j_bigint_shr(s, x, e, &q) == JR_OK);
    expect_str(s, q, "-4");
    e = j_bigint_from_i64(s, 0);
    CHECK(j_bigint_shl(s, x, e, &q) == JR_OK);
    expect_str(s, q, "-7");

    /* div by -1 under stress. */
    e = j_bigint_from_i64(s, -1);
    CHECK(j_bigint_div(s, a, e, &q) == JR_OK);
    expect_str(s, q, "123456789012345678901234567890123456789");

    /* i64 conversions under stress: no allocation. */
    e = j_bigint_from_i64(s, 5);
    {
        int64_t out64 = 0;
        size_t before = j_gc_object_count(s);
        CHECK(j_bigint_fits_i64(s, e));
        CHECK(j_bigint_to_i64(s, e, &out64) == JR_OK);
        CHECK(out64 == 5);
        CHECK(j_gc_object_count(s) == before);
    }

    /* Error paths under stress: no object is created, so no collection can
     * run; the object count is therefore unchanged. */
    {
        x = j_bigint_from_i64(s, 0);
        e = j_bigint_from_i64(s, -1);
        q = j_value_float(3.25); /* rooted sentinel slot */
        size_t before = j_gc_object_count(s);
        CHECK(j_bigint_div(s, a, x, &q) == JR_ERR_DIV_ZERO);
        CHECK(j_bigint_pow(s, a, e, &q) == JR_ERR_BAD_VALUE);
        CHECK(j_bigint_shl(s, a, e, &q) == JR_ERR_BAD_VALUE);
        CHECK(j_bigint_shr(s, a, e, &q) == JR_ERR_BAD_VALUE);
        CHECK(j_gc_object_count(s) == before);
        CHECK(q.tag == JV_FLOAT && q.as.f == 3.25); /* out untouched */
    }
    {
        /* Over-limit shl with stress: zero objects allocated. */
        x = j_bigint_from_i64(s, 536870880);
        e = j_bigint_from_i64(s, 1);
        JValue out = j_value_float(3.25);
        size_t before = j_gc_object_count(s);
        CHECK(j_bigint_shl(s, e, x, &out) == JR_ERR_RANGE);
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);
        CHECK(j_gc_object_count(s) == before);
    }

    /* RN-H-P-GC1: unrooting results lets sweep reclaim them. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_gc_set_stress(s, false);
    j_rt_free(s);
}

/* One mixed churn round.  Every temporary is rooted at creation so the
 * round is also correct when the automatic policy collects mid-round
 * (aggressive JADEER_GC_THRESHOLD configurations, GC-C-1). */
static void churn_round(JState* s, int i) {
    size_t mark = j_root_mark(s);
    uint64_t raw = (uint64_t)(uint32_t)((uint32_t)i * 2654435761u + 12345u);
    int64_t va = (int64_t)raw - 2147483648LL;
    if (va == 0) {
        va = 7;
    }
    int64_t vb = (int64_t)(i % 23) - 11;
    if (vb == 0) {
        vb = -3;
    }
    JValue a = j_bigint_from_i64(s, va);
    j_root_push(s, &a);
    JValue b = j_bigint_from_i64(s, vb);
    j_root_push(s, &b);
    JValue q = j_value_float(1.5);
    JValue r = j_value_float(1.5);
    CHECK(j_bigint_divmod(s, a, b, &q, &r) == JR_OK);
    j_root_push(s, &q);
    j_root_push(s, &r);
    {
        JValue bq = j_bigint_mul(s, b, q);
        j_root_push(s, &bq);
        JValue sum = j_bigint_add(s, bq, r);
        j_root_push(s, &sum);
        CHECK(j_bigint_cmp(s, sum, a) == 0);
    }

    JValue m = j_bigint_from_i64(s, i % 9);
    j_root_push(s, &m);
    JValue p = j_value_float(1.5);
    CHECK(j_bigint_pow(s, a, m, &p) == JR_OK);
    j_root_push(s, &p);
    check_canonical(s, p);

    JValue andv = j_bigint_and(s, a, b);
    j_root_push(s, &andv);
    JValue orv = j_bigint_or(s, a, b);
    j_root_push(s, &orv);
    JValue xorv = j_bigint_xor(s, a, b);
    j_root_push(s, &xorv);
    {
        JValue x2 = j_bigint_xor(s, xorv, b);
        check_eq(s, x2, a);
    }
    {
        JValue and2 = j_bigint_and(s, a, b);
        check_eq(s, andv, and2);
    }
    {
        JValue or2 = j_bigint_or(s, b, a);
        check_eq(s, orv, or2);
    }
    JValue inv = j_bigint_inv(s, a);
    j_root_push(s, &inv);
    {
        JValue inv2 = j_bigint_inv(s, inv);
        check_eq(s, inv2, a);
    }

    JValue n = j_bigint_from_i64(s, i % 37);
    j_root_push(s, &n);
    JValue l = j_value_float(1.5);
    JValue rr = j_value_float(1.5);
    CHECK(j_bigint_shl(s, b, n, &l) == JR_OK);
    j_root_push(s, &l);
    CHECK(j_bigint_shr(s, a, n, &rr) == JR_OK);
    j_root_push(s, &rr);
    CHECK(j_bigint_shr(s, l, n, &rr) == JR_OK);
    CHECK(j_bigint_cmp(s, rr, b) == 0);

    int64_t ti = 0;
    CHECK(j_bigint_fits_i64(s, a));
    CHECK(j_bigint_to_i64(s, a, &ti) == JR_OK);
    CHECK(ti == va);

    /* Alias call: both operands are the same handle. */
    JValue aq = j_value_float(1.5);
    JValue ar = j_value_float(1.5);
    CHECK(j_bigint_divmod(s, b, b, &aq, &ar) == JR_OK);
    j_root_push(s, &aq);
    j_root_push(s, &ar);
    expect_str(s, aq, "1");
    CHECK(value_is_zero(ar));

    j_root_restore(s, mark);
}

static void test_gc_churn(void) {
    for (int cycle = 0; cycle < 10; ++cycle) {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        for (int i = 0; i < 500; ++i) {
            churn_round(s, cycle * 500 + i);
        }
        /* No roots are held here: a full collection must reclaim all of it. */
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
}

/* ------------------------------------------------------------------ */

int main(void) {
    test_contract_constants();
    test_divmod_anchors();
    test_divmod_large_anchors();
    test_divmod_int64_traps();
    test_divmod_random();
    test_pow_anchors();
    test_pow_cross_and_identities();
    test_pow_errors();
    test_bits_anchors();
    test_inv_anchors();
    test_bits_properties();
    test_bits_width_independence();
    test_shift_anchors();
    test_shift_zero_and_huge_counts();
    test_shift_properties();
    test_shift_errors_and_limit();
    test_i64_conversion();
    test_error_zero_side_effects();
    test_alias_fresh_and_immutability();
    test_gc_stress();
    test_gc_churn();

    printf("all JBigInt arithmetic tests passed\n");
    return 0;
}
