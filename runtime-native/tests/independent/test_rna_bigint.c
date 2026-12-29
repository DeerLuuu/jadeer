/* Independent verification: JBigInt (contract RN-A-P-03..10, RN-A-N-02,
 * RN-A-P-GC1). Public API plus the frozen internal layout (contract 2.1)
 * for canonical-form white-box assertions. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}
#include "runtime_internal.h"


#define CHECK(cond)                                                    \
    do {                                                               \
        int check_ok_ = !!(cond);                                      \
        if (!check_ok_) {                                              \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

static int g_checks = 0;
#define CHECK_C(cond) do { CHECK(cond); g_checks++; } while (0)

/* White-box: the frozen ABI of contract 2.1 闁?header first, then
 * sign/nlimbs/limbs, nothing else (no extra buffer fields).  SI normal
 * form: an i64-range value is the JV_INT immediate; a BigInt result never
 * fits int64. */
static void check_canonical(JState* s, JValue v) {
    if (v.tag == JV_INT) {
        g_checks++;
        return;
    }
    CHECK_C(j_value_is_bigint(v));
    const JBigInt* x = (const JBigInt*)v.as.ptr;
    CHECK_C(x->header.kind == (uint32_t)OBJ_BIGINT);
    CHECK_C(offsetof(JBigInt, sign) == sizeof(JGcObject));
    CHECK_C(offsetof(JBigInt, nlimbs) == sizeof(JGcObject) + sizeof(int32_t) + 4);
    CHECK_C(offsetof(JBigInt, limbs) == sizeof(JGcObject) + 16);
    CHECK_C(sizeof(JBigInt) == sizeof(JGcObject) + 24);
    CHECK_C(x->nlimbs >= 1);
    CHECK_C(x->limbs != NULL);
    if (x->nlimbs > 1) CHECK_C(x->limbs[x->nlimbs - 1] != 0);
    if (x->nlimbs == 1 && x->limbs[0] == 0) {
        CHECK_C(x->sign == 0);                    /* zero: +0, single limb */
    } else {
        CHECK_C(x->sign == 0 || x->sign == 1);
    }
    CHECK_C(!j_bigint_fits_i64(s, v));
    g_checks++;
}

static void check_str(JState* s, JValue v, const char* expected, int line) {
    check_canonical(s, v);
    size_t need = j_bigint_to_str_size(s, v);
    char buf[512];
    CHECK(need < sizeof buf);
    JResult r = j_bigint_to_str(s, v, buf, need);
    if (r != JR_OK || strcmp(buf, expected) != 0) {
        fprintf(stderr, "line %d: expected \"%s\", got \"%s\" (r=%d)\n",
                line, expected, r == JR_OK ? buf : "<err>", (int)r);
        exit(1);
    }
    g_checks++;
}
#define CHECK_STR(s, v, expected) check_str((s), (v), (expected), __LINE__)

static JValue parse_ok(JState* s, const char* text) {
    JValue v;
    size_t before = j_gc_object_count(s);
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    /* NF: an i64-range parse result is the immediate (no object). */
    if (v.tag == JV_BIGINT) {
        CHECK(j_gc_object_count(s) == before + 1);
    } else {
        CHECK(j_gc_object_count(s) == before);
    }
    check_canonical(s, v);
    return v;
}

/* RN-A-P-03: from_i64 0, +/-1, INT64_MAX, INT64_MIN round-trips. */
static void test_from_i64(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue z = j_bigint_from_i64(s, 0);
    j_root_push(s, &z);
    CHECK_STR(s, z, "0");
    /* NF: zero from_i64 is the JV_INT immediate. */
    CHECK_C(z.tag == JV_INT && z.as.i == 0);

    JValue p1 = j_bigint_from_i64(s, 1);
    JValue m1 = j_bigint_from_i64(s, -1);
    JValue mx = j_bigint_from_i64(s, INT64_MAX);
    JValue mn = j_bigint_from_i64(s, INT64_MIN);
    j_root_push(s, &p1);
    j_root_push(s, &m1);
    j_root_push(s, &mx);
    j_root_push(s, &mn);
    CHECK_STR(s, p1, "1");
    CHECK_STR(s, m1, "-1");
    CHECK_STR(s, mx, "9223372036854775807");
    CHECK_STR(s, mn, "-9223372036854775808");   /* no UB negation path */

    /* INT64_MIN parse -> to_str round-trip must equal from_i64 output. */
    JValue mn2;
    CHECK_C(j_bigint_parse(s, "-9223372036854775808", 20, &mn2) == JR_OK);
    j_root_push(s, &mn2);
    CHECK_C(j_bigint_cmp(s, mn, mn2) == 0);
    CHECK_STR(s, mn2, "-9223372036854775808");

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-A-P-04: parse rules; invalid input must create no object. */
static void test_parse(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue v = parse_ok(s, "007");
    j_root_push(s, &v);
    CHECK_STR(s, v, "7");

    JValue zero = parse_ok(s, "000");
    j_root_push(s, &zero);
    CHECK_STR(s, zero, "0");
    JValue zero2 = parse_ok(s, "0");
    j_root_push(s, &zero2);
    CHECK_C(j_bigint_cmp(s, zero, zero2) == 0);

    /* > 64-bit value round-trip. */
    JValue big = parse_ok(s, "340282366920938463463374607431768211455");
    j_root_push(s, &big);
    CHECK_STR(s, big, "340282366920938463463374607431768211455");

    JValue neg = parse_ok(s, "-123456789012345678901234567890");
    j_root_push(s, &neg);
    CHECK_STR(s, neg, "-123456789012345678901234567890");

    /* Invalid inputs: JR_ERR_BAD_NUMBER, no object, *out untouched. */
    static const char* bad[] = {
        "", "-", "+", "+1", "1a", "a1", "1 2", " 1", "1 ", "12-3", "0x10",
        "--1", "1,000"
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        JValue out;
        size_t before = j_gc_object_count(s);
        out.as.ptr = (void*)&before;            /* sentinel */
        void* sent = out.as.ptr;
        JResult r = j_bigint_parse(s, bad[i], strlen(bad[i]), &out);
        CHECK_C(r == JR_ERR_BAD_NUMBER);
        CHECK_C(out.as.ptr == sent);            /* *out not written */
        CHECK_C(j_gc_object_count(s) == before);
    }

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-A-P-05: carry and borrow chains. */
static void test_carry_borrow(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue a = parse_ok(s, "999999999");
    JValue one = j_bigint_from_i64(s, 1);
    j_root_push(s, &a);
    j_root_push(s, &one);
    JValue sum = j_bigint_add(s, a, one);
    j_root_push(s, &sum);
    CHECK_STR(s, sum, "1000000000");            /* limb carry chain */

    /* 32 hex F's = 2^128 - 1; +1 crosses three limbs. */
    JValue ff = parse_ok(s, "340282366920938463463374607431768211455");
    j_root_push(s, &ff);
    JValue ff1 = j_bigint_add(s, ff, one);
    j_root_push(s, &ff1);
    CHECK_STR(s, ff1, "340282366920938463463374607431768211456");

    /* Borrow across multiple limbs: 10^20 - 1. */
    JValue e20 = parse_ok(s, "100000000000000000000");
    j_root_push(s, &e20);
    JValue e20m1 = j_bigint_sub(s, e20, one);
    j_root_push(s, &e20m1);
    CHECK_STR(s, e20m1, "99999999999999999999");

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-A-P-06: sign combinations; sub(a,b) == add(a, neg b) for large values. */
static void test_sign_combinations(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue a = parse_ok(s, "123456789012345678901234567890");
    j_root_push(s, &a);
    JValue b = parse_ok(s, "98765432109876543210987654321");
    j_root_push(s, &b);
    JValue na = parse_ok(s, "-123456789012345678901234567890");
    JValue nb = parse_ok(s, "-98765432109876543210987654321");
    j_root_push(s, &na);
    j_root_push(s, &nb);

    /* a + b (30-digit expected, multi-limb carries). */
    JValue ab = j_bigint_add(s, a, b);
    j_root_push(s, &ab);
    CHECK_STR(s, ab, "222222221122222222112222222211");

    /* a - b (29-digit expected, multi-limb borrows). */
    JValue amb = j_bigint_sub(s, a, b);
    j_root_push(s, &amb);
    CHECK_STR(s, amb, "24691356902469135690246913569");

    /* Property: sub(a,b) == add(a, -b) across all four sign pairs. */
    JValue pairs[4][2] = { {a, b}, {a, nb}, {na, b}, {na, nb} };
    for (int i = 0; i < 4; i++) {
        JValue zero = j_bigint_from_i64(s, 0);
        j_root_push(s, &zero);
        JValue neg_b = j_bigint_sub(s, zero, pairs[i][1]);
        j_root_push(s, &neg_b);
        JValue sub_r = j_bigint_sub(s, pairs[i][0], pairs[i][1]);
        j_root_push(s, &sub_r);
        JValue add_r = j_bigint_add(s, pairs[i][0], neg_b);
        j_root_push(s, &add_r);
        CHECK_C(j_bigint_cmp(s, sub_r, add_r) == 0);
        CHECK_C(j_bigint_cmp(s, sub_r, sub_r) == 0);
    }

    /* a + (-a) is canonical zero. */
    JValue z = j_bigint_add(s, a, na);
    j_root_push(s, &z);
    CHECK_STR(s, z, "0");

    CHECK_C(z.tag == JV_INT && z.as.i == 0);  /* NF: zero is the immediate */

    /* Operands unchanged by arithmetic. */
    CHECK_STR(s, a, "123456789012345678901234567890");
    CHECK_STR(s, b, "98765432109876543210987654321");

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-A-P-07: multiplication, >= 128-bit results, zero times anything, xor sign. */
static void test_mul(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* 2^64 * 2^64 = 2^128 (128-bit result). */
    JValue e64 = parse_ok(s, "18446744073709551616");
    j_root_push(s, &e64);
    JValue e128 = j_bigint_mul(s, e64, e64);
    j_root_push(s, &e128);
    CHECK_STR(s, e128, "340282366920938463463374607431768211456");

    /* Big x power of ten (pure carry propagation over 5 limbs). */
    JValue base = parse_ok(s, "123456789012345678901234567890");
    j_root_push(s, &base);
    JValue e30 = parse_ok(s, "1000000000000000000000000000000");
    j_root_push(s, &e30);
    JValue shifted = j_bigint_mul(s, base, e30);
    j_root_push(s, &shifted);
    CHECK_STR(s, shifted,
              "123456789012345678901234567890000000000000000000000000000000");

    /* Small operands and sign = xor. */
    JValue p7 = j_bigint_from_i64(s, 7);
    JValue m3 = j_bigint_from_i64(s, -3);
    j_root_push(s, &p7);
    j_root_push(s, &m3);
    JValue r_pp = j_bigint_mul(s, p7, p7);
    JValue r_pm = j_bigint_mul(s, p7, m3);
    JValue r_mp = j_bigint_mul(s, m3, p7);
    JValue r_mm = j_bigint_mul(s, m3, m3);
    j_root_push(s, &r_pp);
    j_root_push(s, &r_pm);
    j_root_push(s, &r_mp);
    j_root_push(s, &r_mm);
    CHECK_STR(s, r_pp, "49");
    CHECK_STR(s, r_pm, "-21");
    CHECK_STR(s, r_mp, "-21");
    CHECK_STR(s, r_mm, "9");
    CHECK_C(j_bigint_cmp(s, r_pm, r_mp) == 0);

    /* Zero times anything is canonical zero; operands unchanged. */
    JValue zero = j_bigint_from_i64(s, 0);
    j_root_push(s, &zero);
    JValue z0 = j_bigint_mul(s, zero, e128);
    JValue z1 = j_bigint_mul(s, e128, zero);
    j_root_push(s, &z0);
    j_root_push(s, &z1);
    CHECK_STR(s, z0, "0");
    CHECK_STR(s, z1, "0");

    CHECK_C(z0.tag == JV_INT && z0.as.i == 0);  /* NF: zero is the immediate */
    CHECK_STR(s, e128, "340282366920938463463374607431768211456");

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-A-P-08: comparisons; no negative zero. */
static void test_cmp(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue small = parse_ok(s, "99999999999999999999");
    JValue big = parse_ok(s, "100000000000000000000");
    j_root_push(s, &small);
    j_root_push(s, &big);
    CHECK_C(j_bigint_cmp(s, small, big) == -1);
    CHECK_C(j_bigint_cmp(s, big, small) == 1);
    CHECK_C(j_bigint_cmp(s, big, big) == 0);

    /* Same limb count, limb-by-limb compare. */
    JValue x = parse_ok(s, "4294967296");           /* 2^32: two limbs */
    JValue y = parse_ok(s, "4294967297");
    j_root_push(s, &x);
    j_root_push(s, &y);
    CHECK_C(j_bigint_cmp(s, x, y) == -1);
    CHECK_C(j_bigint_cmp(s, y, x) == 1);
    CHECK_C(j_bigint_cmp(s, y, small) == -1);       /* 2 limbs vs 3 limbs */
    CHECK_C(j_bigint_cmp(s, big, y) == 1);          /* 3 limbs vs 2 limbs */

    /* Sign dominates magnitude. */
    JValue zero = j_bigint_from_i64(s, 0);
    j_root_push(s, &zero);
    JValue ny = j_bigint_sub(s, zero, y);
    j_root_push(s, &ny);
    CHECK_C(j_bigint_cmp(s, ny, x) == -1);
    CHECK_C(j_bigint_cmp(s, ny, y) == -1);
    CHECK_C(j_bigint_cmp(s, ny, ny) == 0);
    CHECK_C(j_bigint_cmp(s, ny, small) == -1);

    /* Same value reached via different operation paths stays equal. */
    JValue sum = j_bigint_add(s, y, zero);
    j_root_push(s, &sum);
    CHECK_C(j_bigint_cmp(s, y, sum) == 0);

    /* a - a is canonical +0. */
    JValue zz = j_bigint_sub(s, y, y);
    j_root_push(s, &zz);
    CHECK_STR(s, zz, "0");
    CHECK_C(j_bigint_cmp(s, zz, zero) == 0);
    CHECK_C(rnh_abs_nonneg(zz));

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* True iff the language int value is non-negative (either representation). */
static int rnh_abs_nonneg(JValue v) {
    if (v.tag == JV_INT) return v.as.i >= 0;
    return ((const JBigInt*)v.as.ptr)->sign == 0;
}

/* RN-A-P-10: to_str sizing; RN-A-N-02 documented abort path (comment only). */
static void test_to_str_size(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue v = parse_ok(s, "-123456789012345678901234567890");
    j_root_push(s, &v);
    const char* expected = "-123456789012345678901234567890";
    size_t need = j_bigint_to_str_size(s, v);
    CHECK_C(need == strlen(expected) + 1);          /* includes NUL */

    char buf[64];
    memset(buf, 'Z', sizeof buf);
    CHECK_C(j_bigint_to_str(s, v, buf, need) == JR_OK);
    CHECK_C(strcmp(buf, expected) == 0);
    CHECK_C(buf[need - 1] == '\0');
    CHECK_C(buf[need] == 'Z');                      /* nothing written past cap */

    /* cap - 1 and tiny caps -> JR_ERR_RANGE without out-of-bounds writes. */
    char small[8];
    memset(small, 'Z', sizeof small);
    CHECK_C(j_bigint_to_str(s, v, small, need - 1) == JR_ERR_RANGE);
    CHECK_C(j_bigint_to_str(s, v, small, sizeof small) == JR_ERR_RANGE);
    for (size_t i = 0; i < sizeof small; i++) CHECK_C(small[i] == 'Z');

    /* Zero needs exactly 2 bytes ("0" + NUL). */
    JValue z = j_bigint_from_i64(s, 0);
    j_root_push(s, &z);
    CHECK_C(j_bigint_to_str_size(s, z) == 2);
    char zb[2];
    CHECK_C(j_bigint_to_str(s, z, zb, 2) == JR_OK && strcmp(zb, "0") == 0);
    CHECK_C(j_bigint_to_str(s, z, zb, 1) == JR_ERR_RANGE);

    /* RN-A-N-02 (documentation, not executed): passing a non-bigint tag or
     * s == NULL to any j_bigint_* function is a frozen programming error and
     * must abort() per contract 2.2/5.2. This test intentionally does not
     * construct that path because the process would terminate. */

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-A-P-GC1: rooted results survive stress collection while allocating. */
static void test_bigint_gc_rooted(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    JValue a = parse_ok(s, "123456789012345678901234567890");
    j_root_push(s, &a);
    JValue b = parse_ok(s, "-98765432109876543210987654321");
    j_root_push(s, &b);

    /* Each call below allocates; with stress on, every allocation may collect,
     * so a and b survive only because they are rooted. */
    JValue sum = j_bigint_add(s, a, b);
    j_root_push(s, &sum);
    JValue prod = j_bigint_mul(s, a, b);
    j_root_push(s, &prod);
    check_canonical(s, sum);
    check_canonical(s, prod);

    /* a + (-|b|) = a - |b| = 24691356902469135690246913569 (computed above). */
    CHECK_STR(s, sum, "24691356902469135690246913569");
    /* prod is negative and |prod| > sum. */
    const JBigInt* pi = (const JBigInt*)prod.as.ptr;
    CHECK_C(pi->sign == 1);
    CHECK_C(j_bigint_cmp(s, prod, sum) == -1);
    CHECK_C(j_bigint_cmp(s, prod, j_bigint_from_i64(s, 0)) == -1);

    /* Rooted values survive an explicit collection. */
    j_gc_collect(s);
    CHECK_STR(s, a, "123456789012345678901234567890");
    CHECK_STR(s, b, "-98765432109876543210987654321");
    CHECK_STR(s, sum, "24691356902469135690246913569");
    check_canonical(s, prod);

    j_root_restore(s, mark);
    j_rt_free(s);                                    /* live objects destroyed */
}

/* RN-A-P-GC1 supplement: unrooted objects are swept exactly once and the
 * buffer-copy contract (6) holds across a collection. */
static void test_unrooted_swept(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue kept = parse_ok(s, "42424242424242424242424242424242");
    j_root_push(s, &kept);

    JValue doomed[8];
    for (int i = 0; i < 8; i++) {
        /* Large operands keep every product a BigInt GC object. */
        char mul_text[40];
        snprintf(mul_text, sizeof mul_text, "%d000000000000000000000", i + 1);
        JValue f = parse_ok(s, mul_text);
        doomed[i] = j_bigint_mul(s, kept, f);
        /* deliberately not rooted */
    }
    CHECK_C(j_gc_object_count(s) > 1);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == 1);              /* only `kept` survives */
    j_gc_collect(s);                                 /* repeated collect: no-op */
    CHECK_C(j_gc_object_count(s) == 1);
    CHECK_STR(s, kept, "42424242424242424242424242424242");

    /* Stack-buffer copy contract: the parse text is long gone by now. */
    JValue later;
    {
        char stack_text[32];
        memcpy(stack_text, "77777777777777777777", 21);
        CHECK_C(j_bigint_parse(s, stack_text, 20, &later) == JR_OK);
    }                                                    /* buffer out of scope */
    j_root_push(s, &later);
    j_gc_collect(s);
    CHECK_STR(s, later, "77777777777777777777");

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));              /* all destroyed incl. limbs */
    j_rt_free(s);
}

/* RN-A-P-GC1 supplement: thousands of BigInts destroyed via stress GC. */
static void test_mass_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    JValue seed = parse_ok(s, "123456789012345678901234567890");
    j_root_push(s, &seed);
    for (int i = 0; i < 5000; i++) {
        JValue t = j_bigint_mul(s, seed, seed);
        j_root_push(s, &t);
        check_canonical(s, t);
        CHECK_C(j_bigint_cmp(s, t, seed) == 1);
        j_root_restore(s, mark);                     /* drop t; next alloc sweeps */
        j_root_push(s, &seed);                       /* re-root seed */
    }
    j_gc_collect(s);                                 /* sweep last unrooted t */
    CHECK_C(j_gc_object_count(s) == 1);              /* only seed remains */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_from_i64();
    test_parse();
    test_carry_borrow();
    test_sign_combinations();
    test_mul();
    test_cmp();
    test_to_str_size();
    test_bigint_gc_rooted();
    test_unrooted_swept();
    test_mass_churn();
    printf("test_rna_bigint: %d checks passed\n", g_checks);
    return 0;
}
