/* Self-tests for RN-B: j_value_equal / j_value_hash and the complete
 * JArray / JTuple / JDict / JSet containers, including GC integration. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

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

_Static_assert(JR_OK == 0 && JR_ERR_BAD_TAG == 1 &&
                   JR_ERR_INVALID_UTF8 == 2 && JR_ERR_BAD_NUMBER == 3 &&
                   JR_ERR_RANGE == 4 && JR_ERR_UNHASHABLE == 5,
               "RN-B JResult values");
_Static_assert(offsetof(JTuple, items) == 32, "JTuple items offset");
_Static_assert(sizeof(JTuple) == 32, "JTuple size on x64");
_Static_assert(sizeof(JDict) == 64, "JDict size on x64");
_Static_assert(sizeof(JSet) == 64, "JSet size on x64");

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static JValue make_string(JState* s, const void* bytes, size_t len) {
    JValue out;
    out.tag = JV_NULL;
    out.as.ptr = NULL;
    CHECK(j_string_new(s, (const char*)bytes, len, &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    return out;
}

static JValue make_bigint(JState* s, const char* text) {
    JValue out;
    out.tag = JV_NULL;
    out.as.ptr = NULL;
    CHECK(j_bigint_parse(s, text, strlen(text), &out) == JR_OK);
    /* Normal form: i64-range parse results are JV_INT immediates. */
    CHECK(j_value_is_int(out));
    return out;
}

static double double_from_bits(uint64_t bits) {
    double d = 0.0;
    memcpy(&d, &bits, sizeof d);
    return d;
}

static JValue make_nan(void) {
    return j_value_float(double_from_bits(UINT64_C(0x7FF8000000000000)));
}

static void check_string_text(JState* s, JValue v, const char* expected) {
    CHECK(v.tag == JV_STRING);
    size_t len = strlen(expected);
    CHECK(j_string_len(s, v) == len);
    if (len > 0) {
        CHECK(memcmp(j_string_data(s, v), expected, len) == 0);
    }
}

static void check_bigint_text(JState* s, JValue v, const char* expected) {
    CHECK(j_value_is_int(v));
    size_t len = strlen(expected);
    CHECK(j_bigint_to_str_size(s, v) == len + 1);
    char buf[128];
    CHECK(len + 1 <= sizeof buf);
    CHECK(j_bigint_to_str(s, v, buf, sizeof buf) == JR_OK);
    CHECK(strcmp(buf, expected) == 0);
}

/* Independent FNV-1a 64 reference. */
static uint64_t ref_fnv1a(const unsigned char* bytes, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < n; ++i) {
        h ^= (uint64_t)bytes[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

static void ref_put_u64le(unsigned char* out, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out[i] = (unsigned char)((value >> (8 * i)) & UINT64_C(0xFF));
    }
}

static void ref_float_bytes(double d, unsigned char out[8]) {
    uint64_t bits;
    if (d == 0.0) {
        bits = 0;
    } else {
        memcpy(&bits, &d, sizeof bits);
    }
    ref_put_u64le(out, bits);
}

static uint64_t ref_string_hash(const unsigned char* data, size_t len) {
    unsigned char buf[600];
    CHECK(len + 8 <= sizeof buf);
    ref_put_u64le(buf, (uint64_t)len);
    if (len > 0) {
        memcpy(buf + 8, data, len);
    }
    return ref_fnv1a(buf, len + 8);
}

static uint64_t ref_bigint_hash(const JBigInt* b) {
    unsigned char buf[200];
    CHECK(b->nlimbs * 4 + 1 <= sizeof buf);
    buf[0] = (unsigned char)(b->sign ? 1 : 0);
    for (size_t i = 0; i < b->nlimbs; ++i) {
        uint32_t limb = b->limbs[i];
        buf[1 + i * 4 + 0] = (unsigned char)(limb & 0xFFu);
        buf[1 + i * 4 + 1] = (unsigned char)((limb >> 8) & 0xFFu);
        buf[1 + i * 4 + 2] = (unsigned char)((limb >> 16) & 0xFFu);
        buf[1 + i * 4 + 3] = (unsigned char)((limb >> 24) & 0xFFu);
    }
    return ref_fnv1a(buf, 1 + b->nlimbs * 4);
}

/* State factory for the non-GC sections: they predate the automatic GC
 * and hold value handles across allocations by design, so the automatic
 * policy stays off for them (GC-T-E1 equivalence; explicit collections and
 * stress keep working).  The GC sections below and test_value_hash_contract
 * run with the policy on and root everything they hold. */
static JState* new_test_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_auto(s, false);
    return s;
}

/* ------------------------------------------------------------------ */
/* Value equality                                                      */
/* ------------------------------------------------------------------ */

static void test_value_equal_matrix(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);

    JValue n1 = j_value_null();
    JValue n2 = j_value_null();
    CHECK(j_value_equal(s, n1, n2));
    CHECK(!j_value_equal(s, n1, j_value_bool(false)));
    CHECK(!j_value_equal(s, n1, j_value_float(0.0)));

    CHECK(j_value_equal(s, j_value_bool(true), j_value_bool(true)));
    CHECK(j_value_equal(s, j_value_bool(false), j_value_bool(false)));
    CHECK(!j_value_equal(s, j_value_bool(true), j_value_bool(false)));
    CHECK(!j_value_equal(s, j_value_bool(true), j_value_float(1.0)));

    CHECK(j_value_equal(s, j_value_float(1.5), j_value_float(1.5)));
    CHECK(!j_value_equal(s, j_value_float(1.5), j_value_float(2.5)));
    CHECK(j_value_equal(s, j_value_float(0.0), j_value_float(-0.0)));
    double pos_inf = double_from_bits(UINT64_C(0x7FF0000000000000));
    double neg_inf = double_from_bits(UINT64_C(0xFFF0000000000000));
    CHECK(j_value_equal(s, j_value_float(pos_inf), j_value_float(pos_inf)));
    CHECK(!j_value_equal(s, j_value_float(pos_inf), j_value_float(neg_inf)));
    JValue nan1 = make_nan();
    CHECK(!j_value_equal(s, nan1, nan1));
    CHECK(!j_value_equal(s, nan1, j_value_float(0.0)));

    /* BIGINT: numeric equality, no cross-type comparison with FLOAT. */
    JValue b1 = make_bigint(s, "123456789012345678901234567890");
    JValue b2 = make_bigint(s, "000123456789012345678901234567890");
    JValue bn = make_bigint(s, "-123456789012345678901234567890");
    CHECK(j_value_equal(s, b1, b2));
    CHECK(!j_value_equal(s, b1, bn));
    CHECK(j_value_equal(s, j_bigint_from_i64(s, 0), make_bigint(s, "-0")));
    CHECK(!j_value_equal(s, j_bigint_from_i64(s, 5), j_value_float(5.0)));
    CHECK(!j_value_equal(s, j_value_float(5.0), j_bigint_from_i64(s, 5)));
    CHECK(!j_value_equal(s, j_bigint_from_i64(s, 5), make_string(s, "5", 1)));
    CHECK(!j_value_equal(s, make_string(s, "5", 1), j_bigint_from_i64(s, 5)));

    /* STRING: byte-wise equality; embedded NUL and equal different objects. */
    static const char nul_ab[] = { 'a', '\0', 'b' };
    static const char nul_ac[] = { 'a', '\0', 'c' };
    JValue sa = make_string(s, "abc", 3);
    JValue sb = make_string(s, "abc", 3);
    JValue sc = make_string(s, "abd", 3);
    JValue sp = make_string(s, "ab", 2);
    CHECK(j_value_equal(s, sa, sa));
    CHECK(j_value_equal(s, sa, sb));
    CHECK(!j_value_equal(s, sa, sc));
    CHECK(!j_value_equal(s, sa, sp));
    CHECK(!j_value_equal(s, sa, make_string(s, "abc\0", 4)));
    CHECK(j_value_equal(s, make_string(s, nul_ab, 3),
                        make_string(s, nul_ab, 3)));
    CHECK(!j_value_equal(s, make_string(s, nul_ab, 3),
                         make_string(s, nul_ac, 3)));

    /* Containers compare by identity only. */
    JValue a1 = j_array_new(s);
    JValue a2 = j_array_new(s);
    j_array_push(s, a1, j_value_float(1.0));
    j_array_push(s, a2, j_value_float(1.0));
    CHECK(j_value_equal(s, a1, a1));
    CHECK(!j_value_equal(s, a1, a2));
    CHECK(!j_value_equal(s, j_array_new(s), j_array_new(s)));

    JValue empty_a = j_tuple_new(s, NULL, 0);
    JValue empty_b = j_tuple_new(s, NULL, 0);
    JValue one_item[1];
    one_item[0] = j_value_float(1.0);
    JValue t1 = j_tuple_new(s, one_item, 1);
    CHECK(j_value_equal(s, empty_a, empty_a));
    CHECK(!j_value_equal(s, empty_a, empty_b));
    CHECK(j_value_equal(s, t1, t1));
    CHECK(!j_value_equal(s, t1, empty_a));

    JValue d1 = j_dict_new(s);
    JValue d2 = j_dict_new(s);
    JValue set1 = j_set_new(s);
    JValue set2 = j_set_new(s);
    bool ins = false;
    CHECK(j_dict_put(s, d1, j_value_float(1.0), j_value_float(2.0), &ins) ==
          JR_OK && ins);
    CHECK(j_dict_put(s, d2, j_value_float(1.0), j_value_float(2.0), &ins) ==
          JR_OK && ins);
    CHECK(j_value_equal(s, d1, d1));
    CHECK(!j_value_equal(s, d1, d2));
    CHECK(j_set_add(s, set1, j_value_float(1.0), &ins) == JR_OK && ins);
    CHECK(j_set_add(s, set2, j_value_float(1.0), &ins) == JR_OK && ins);
    CHECK(j_value_equal(s, set1, set1));
    CHECK(!j_value_equal(s, set1, set2));

    /* Cross-tag equality is always false, even for the same pointer. */
    JValue fake_dict = a1;
    fake_dict.tag = JV_DICT;
    CHECK(!j_value_equal(s, a1, fake_dict));
    CHECK(!j_value_equal(s, d1, a1));
    CHECK(!j_value_equal(s, set1, d1));
    CHECK(!j_value_equal(s, t1, a1));

    /* JV_INT is a language int: two immediates compare by VALUE (and a
     * JV_INT equals the JV_BIGINT of the same value). */
    JValue i1 = j_value_int((int64_t)(uintptr_t)0x100);
    JValue i2 = j_value_int((int64_t)(uintptr_t)0x100);
    JValue i3 = j_value_int((int64_t)(uintptr_t)0x200);
    CHECK(j_value_equal(s, i1, i2));
    CHECK(!j_value_equal(s, i1, i3));
    CHECK(!j_value_equal(s, i1, j_value_float(256.0)));
    {
        /* Same value in the other representation is the same key/value. */
        JValue bi = make_bigint(s, "512"); /* 0x200 == i3 */
        CHECK(j_value_equal(s, i3, bi));
        CHECK(j_bigint_cmp(s, i3, bi) == 0);
    }

    JValue o1;
    o1.tag = JV_OBJECT;
    o1.as.ptr = (void*)(uintptr_t)0x300;
    JValue o2 = o1;
    CHECK(j_value_equal(s, o1, o2));
    o2.as.ptr = (void*)(uintptr_t)0x400;
    CHECK(!j_value_equal(s, o1, o2));
    JValue f1;
    f1.tag = JV_FUNCTION;
    f1.as.ptr = (void*)(uintptr_t)0x500;
    JValue f2 = f1;
    CHECK(j_value_equal(s, f1, f2));
    f2.tag = JV_CALLABLE;
    CHECK(!j_value_equal(s, f1, f2));
    JValue task1;
    task1.tag = JV_TASK;
    task1.as.ptr = (void*)(uintptr_t)0x600;
    JValue task2 = task1;
    CHECK(j_value_equal(s, task1, task2));
    task2.as.ptr = NULL;
    CHECK(!j_value_equal(s, task1, task2));

    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* Value hashing                                                       */
/* ------------------------------------------------------------------ */

static void test_value_hash_contract(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    unsigned char buf[600];
    uint64_t h = 0;
    uint64_t h2 = 0;

    /* NULL: the single byte 0x00. */
    buf[0] = 0x00;
    CHECK(j_value_hash(s, j_value_null(), &h));
    CHECK(h == ref_fnv1a(buf, 1));

    /* BOOL: the single byte 0x00 or 0x01. */
    buf[0] = 0x00;
    CHECK(j_value_hash(s, j_value_bool(false), &h));
    CHECK(h == ref_fnv1a(buf, 1));
    buf[0] = 0x01;
    CHECK(j_value_hash(s, j_value_bool(true), &h));
    CHECK(h == ref_fnv1a(buf, 1));

    /* FLOAT: normalized +0.0 is eight zero bytes; others are the little-endian
     * IEEE bit pattern. */
    memset(buf, 0, 8);
    CHECK(j_value_hash(s, j_value_float(0.0), &h));
    CHECK(h == ref_fnv1a(buf, 8));
    CHECK(j_value_hash(s, j_value_float(-0.0), &h2));
    CHECK(h2 == h);
    CHECK(j_value_hash(s, j_value_float(1.5), &h));
    CHECK(j_value_hash(s, j_value_float(1.5), &h2));
    CHECK(h == h2);

    const double floats[] = {
        1.5, -2.25, 1.0, -1.0, 1234.5, 0.1, -0.1, 3.141592653589793,
        double_from_bits(UINT64_C(0x7FF0000000000000)),  /* +inf */
        double_from_bits(UINT64_C(0xFFF0000000000000))   /* -inf */
    };
    for (size_t i = 0; i < sizeof floats / sizeof floats[0]; ++i) {
        ref_float_bytes(floats[i], buf);
        CHECK(j_value_hash(s, j_value_float(floats[i]), &h));
        CHECK(h == ref_fnv1a(buf, 8));
    }

    /* BIGINT: sign byte + little-endian limbs. */
    struct BigCase {
        int64_t value;
        unsigned char bytes[9];
        size_t nbytes;
    };
    static const struct BigCase big_cases[] = {
        { 0, { 0x00, 0x00, 0x00, 0x00, 0x00 }, 5 },
        { 1, { 0x00, 0x01, 0x00, 0x00, 0x00 }, 5 },
        { -1, { 0x01, 0x01, 0x00, 0x00, 0x00 }, 5 },
        { 4294967295LL, { 0x00, 0xFF, 0xFF, 0xFF, 0xFF }, 5 },
        { 4294967296LL, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00 }, 9 },
        { -4294967296LL, { 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00 }, 9 },
    };
    for (size_t i = 0; i < sizeof big_cases / sizeof big_cases[0]; ++i) {
        JValue bv = j_bigint_from_i64(s, big_cases[i].value);
        CHECK(j_value_hash(s, bv, &h));
        CHECK(h == ref_fnv1a(big_cases[i].bytes, big_cases[i].nbytes));
        if (bv.tag == JV_BIGINT) {
            /* Object-level reference only exists for BigInt results. */
            const JBigInt* bb = (const JBigInt*)bv.as.ptr;
            CHECK(ref_bigint_hash(bb) == h);
        }
    }
    /* Root every value that is held across later allocations: the
     * automatic policy may collect at any allocation safe point once the
     * state crosses the configured threshold (aggressive test config). */
    size_t mark = j_root_mark(s);
    JValue big = make_bigint(s, "123456789012345678901234567890");
    j_root_push(s, &big);
    JValue big_copy = make_bigint(s, "000123456789012345678901234567890");
    j_root_push(s, &big_copy);
    CHECK(j_value_equal(s, big, big_copy));
    CHECK(j_value_hash(s, big, &h));
    CHECK(j_value_hash(s, big_copy, &h2));
    CHECK(h == h2);
    CHECK(h == ref_bigint_hash((const JBigInt*)big.as.ptr));

    /* STRING: 8-byte little-endian length prefix + data bytes. */
    JValue empty = make_string(s, "", 0);
    j_root_push(s, &empty);
    CHECK(j_value_hash(s, empty, &h));
    CHECK(h == ref_string_hash((const unsigned char*)"", 0));
    JValue hello = make_string(s, "hello", 5);
    j_root_push(s, &hello);
    CHECK(j_value_hash(s, hello, &h));
    CHECK(h == ref_string_hash((const unsigned char*)"hello", 5));
    static const unsigned char nul_bytes[] = { 'a', 0x00, 'b' };
    JValue nul_s = make_string(s, nul_bytes, sizeof nul_bytes);
    j_root_push(s, &nul_s);
    CHECK(j_value_hash(s, nul_s, &h));
    CHECK(h == ref_string_hash(nul_bytes, sizeof nul_bytes));
    static const unsigned char utf8_bytes[] = { 0xE4, 0xB8, 0xAD, 0xC3, 0xA9 };
    JValue utf8 = make_string(s, utf8_bytes, sizeof utf8_bytes);
    j_root_push(s, &utf8);
    CHECK(j_value_hash(s, utf8, &h));
    CHECK(h == ref_string_hash(utf8_bytes, sizeof utf8_bytes));
    JValue hello2 = make_string(s, "hello", 5);
    j_root_push(s, &hello2);
    CHECK(j_value_hash(s, hello2, &h2));
    CHECK(h2 == ref_string_hash((const unsigned char*)"hello", 5));
    CHECK(j_value_equal(s, hello, hello2));
    CHECK(j_value_hash(s, hello, &h));
    CHECK(h == h2);

    /* equal => equal hash across independently produced equal values. */
    for (int i = -20; i <= 20; ++i) {
        JValue x = j_bigint_from_i64(s, i);
        j_root_push(s, &x);
        JValue y = j_bigint_from_i64(s, i);
        j_root_push(s, &y);
        CHECK(j_value_equal(s, x, y));
        CHECK(j_value_hash(s, x, &h));
        CHECK(j_value_hash(s, y, &h2));
        CHECK(h == h2);
        j_root_restore(s, mark);
    }
    for (int i = 0; i < 20; ++i) {
        char text[16];
        int wrote = snprintf(text, sizeof text, "s%d", i);
        CHECK(wrote > 0);
        JValue x = make_string(s, text, strlen(text));
        j_root_push(s, &x);
        JValue y = make_string(s, text, strlen(text));
        j_root_push(s, &y);
        CHECK(j_value_equal(s, x, y));
        CHECK(j_value_hash(s, x, &h));
        CHECK(j_value_hash(s, y, &h2));
        CHECK(h == h2);
        j_root_restore(s, mark);
    }

    /* Unhashable: NaN, every container tag, and the opaque tags. The out
     * parameter must not be written on failure.  (JV_INT is hashable since
     * the SI contract: it hashes exactly like the equal BigInt value.) */
    const uint64_t sentinel = UINT64_C(0xDEADBEEFCAFEBABE);
    JValue unhashable[9];
    size_t nunhashable = 0;
    unhashable[nunhashable++] = make_nan();
    {
        /* Distinct rooted slots: pushing the same local address twice would
         * alias (both slots would observe the newest value). */
        JValue conts[4];
        j_root_push(s, &conts[0]);
        j_root_push(s, &conts[1]);
        j_root_push(s, &conts[2]);
        j_root_push(s, &conts[3]);
        conts[0] = j_array_new(s);
        unhashable[nunhashable++] = conts[0];
        conts[1] = j_tuple_new(s, NULL, 0);
        unhashable[nunhashable++] = conts[1];
        conts[2] = j_dict_new(s);
        unhashable[nunhashable++] = conts[2];
        conts[3] = j_set_new(s);
        unhashable[nunhashable++] = conts[3];
    }
    JTag opaque_tags[4] = { JV_OBJECT, JV_FUNCTION, JV_CALLABLE, JV_TASK };
    for (size_t i = 0; i < 4; ++i) {
        JValue fake;
        fake.tag = opaque_tags[i];
        fake.as.ptr = (void*)(uintptr_t)0x1234;
        unhashable[nunhashable++] = fake;
    }
    for (size_t i = 0; i < nunhashable; ++i) {
        uint64_t out = sentinel;
        CHECK(!j_value_hash(s, unhashable[i], &out));
        CHECK(out == sentinel);
    }
    /* JV_INT hashes with the frozen BigInt formula and equals the hash of
     * the equal BigInt value. */
    {
        JValue im = j_value_int((int64_t)0x1234);
        uint64_t hi = sentinel;
        CHECK(j_value_hash(s, im, &hi));
        JValue big = make_bigint(s, "4660"); /* 0x1234 */
        uint64_t hb = sentinel;
        CHECK(j_value_hash(s, big, &hb));
        CHECK(hi == hb);
        CHECK(j_value_equal(s, im, big));
    }
    /* A NaN carrying a different payload/sign is unhashable too. */
    uint64_t out = sentinel;
    CHECK(!j_value_hash(s, j_value_float(double_from_bits(
                            UINT64_C(0xFFF8000000000001))), &out));
    CHECK(out == sentinel);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* Complete JArray                                                     */
/* ------------------------------------------------------------------ */

static void test_array_basics(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue a = j_array_new(s);
    CHECK(a.tag == JV_ARRAY);
    JArray* arr = (JArray*)a.as.ptr;
    CHECK(arr->header.kind == OBJ_ARRAY);
#if J_ARRAY_INLINE_SLOTS > 0
    CHECK(arr->len == 0 && arr->cap == (size_t)J_ARRAY_INLINE_SLOTS &&
          arr->items == arr->inline_items);
#else
    CHECK(arr->len == 0 && arr->cap == 0 && arr->items == NULL);
#endif
    CHECK(j_array_len(s, a) == 0);
    CHECK(!j_array_contains(s, a, j_value_null()));
    CHECK(!j_array_contains(s, a, j_value_float(0.0)));

    /* Grow across 4, 8 and 16 boundaries in place. */
    for (int i = 0; i < 20; ++i) {
        j_array_push(s, a, j_value_float((double)i));
        CHECK(j_array_len(s, a) == (size_t)i + 1);
        CHECK(j_array_get(s, a, (size_t)i).tag == JV_FLOAT);
        CHECK(j_array_get(s, a, (size_t)i).as.f == (double)i);
#if J_ARRAY_INLINE_SLOTS > 0
        /* Inline C1: 2 inline slots, then heap doubling 4 -> 8 -> 16 -> 32. */
        if (i == 0) CHECK(arr->cap == 2);
        if (i == 1) CHECK(arr->cap == 2);
        if (i == 2) CHECK(arr->cap == 4);
        if (i == 4) CHECK(arr->cap == 8);
        if (i == 8) CHECK(arr->cap == 16);
        if (i == 16) CHECK(arr->cap == 32);
        if (i == 0) CHECK(arr->items == arr->inline_items);
        if (i == 1) CHECK(arr->items == arr->inline_items);
        if (i == 2) CHECK(arr->items != arr->inline_items);
#else
        if (i == 0) CHECK(arr->cap == 1);
        if (i == 1) CHECK(arr->cap == 2);
        if (i == 2) CHECK(arr->cap == 4);
        if (i == 3) CHECK(arr->cap == 4);
        if (i == 4) CHECK(arr->cap == 8);
        if (i == 8) CHECK(arr->cap == 16);
        if (i == 16) CHECK(arr->cap == 32);
#endif
    }
    CHECK(arr->len == 20 && arr->cap == 32 && arr->items != NULL);
    for (int i = 0; i < 20; ++i) {
        CHECK(j_array_get(s, a, (size_t)i).as.f == (double)i);
        CHECK(j_array_contains(s, a, j_value_float((double)i)));
    }
    CHECK(!j_array_contains(s, a, j_value_float(100.0)));
    CHECK(!j_array_contains(s, a, j_value_bool(false)));

    /* A second handle sees mutations of the same object. */
    JValue alias = a;
    j_array_push(s, alias, j_value_float(99.5));
    CHECK(j_array_len(s, a) == 21);
    CHECK(j_array_get(s, a, 20).as.f == 99.5);
    CHECK(j_array_len(s, alias) == 21);

    /* set overwrites one slot and leaves the rest alone. */
    j_array_set(s, a, 5, j_value_float(-5.0));
    CHECK(j_array_get(s, a, 5).as.f == -5.0);
    CHECK(j_array_get(s, a, 4).as.f == 4.0);
    CHECK(j_array_get(s, a, 6).as.f == 6.0);
    j_array_set(s, a, 20, j_value_float(7.5));
    CHECK(j_array_get(s, a, 20).as.f == 7.5);

    /* pop is LIFO. */
    JValue popped = j_array_pop(s, a);
    CHECK(popped.tag == JV_FLOAT && popped.as.f == 7.5);
    CHECK(j_array_len(s, a) == 20);
    CHECK(arr->items[20].tag == JV_NULL); /* A1: popped slot is cleared */
    for (int i = 19; i >= 6; --i) {
        JValue v = j_array_pop(s, a);
        CHECK(v.tag == JV_FLOAT && v.as.f == (double)i);
        CHECK(j_array_len(s, a) == (size_t)i);
    }
    popped = j_array_pop(s, a);
    CHECK(popped.as.f == -5.0);
    for (int i = 4; i >= 0; --i) {
        JValue v = j_array_pop(s, a);
        CHECK(v.as.f == (double)i);
    }
    CHECK(j_array_len(s, a) == 0);
    CHECK(arr->cap == 32 && arr->items != NULL); /* pop does not shrink */
    for (int i = 0; i < 21; ++i) {
        CHECK(arr->items[i].tag == JV_NULL); /* A1: every popped slot cleared */
    }

    /* contains: empty, miss, hit, NaN (never equal), embedded NUL strings. */
    CHECK(!j_array_contains(s, a, j_value_null()));
    JValue nan = make_nan();
    j_array_push(s, a, nan);
    CHECK(j_array_len(s, a) == 1);
    CHECK(!j_array_contains(s, a, nan));
    CHECK(!j_array_contains(s, a, make_nan()));
    j_array_push(s, a, j_value_float(1.0));
    CHECK(j_array_contains(s, a, j_value_float(1.0)));
    CHECK(!j_array_contains(s, a, j_value_float(2.0)));
    static const char nul_ab[] = { 'a', '\0', 'b' };
    static const char nul_ac[] = { 'a', '\0', 'c' };
    j_array_push(s, a, make_string(s, nul_ab, 3));
    CHECK(j_array_contains(s, a, make_string(s, nul_ab, 3)));
    CHECK(!j_array_contains(s, a, make_string(s, nul_ac, 3)));
    j_array_push(s, a, j_bigint_from_i64(s, 12345));
    CHECK(j_array_contains(s, a, j_bigint_from_i64(s, 12345)));
    CHECK(!j_array_contains(s, a, j_value_float(12345.0)));

    /* clear: len becomes zero, buffers stay allocated, array is reusable. */
    size_t cap_before = arr->cap;
    JValue* items_before = arr->items;
    j_array_clear(s, a);
    CHECK(j_array_len(s, a) == 0);
    CHECK(arr->cap == cap_before && arr->cap == 32);
    CHECK(arr->items == items_before && arr->items != NULL);
    CHECK(!j_array_contains(s, a, j_value_float(1.0)));
    j_array_push(s, a, j_value_bool(true));
    CHECK(j_array_len(s, a) == 1);
    CHECK(arr->cap == cap_before); /* no reallocation needed */
    CHECK(j_array_get(s, a, 0).tag == JV_BOOL &&
          j_array_get(s, a, 0).as.b == true);

    j_rt_free(s);
}

static void test_array_clone(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue a = j_array_new(s);
    j_root_push(s, &a);
    JValue child = make_string(s, "shared", 6);
    j_array_push(s, a, child);
    j_array_push(s, a, j_value_float(2.0));
    j_array_push(s, a, j_value_null());
    CHECK(j_array_len(s, a) == 3);

    JValue c = j_array_clone(s, a);
    j_root_push(s, &c);
    CHECK(c.tag == JV_ARRAY);
    CHECK(c.as.ptr != a.as.ptr);
    CHECK(!j_value_equal(s, a, c));
    CHECK(j_array_len(s, c) == 3);
    const JArray* carr = (const JArray*)c.as.ptr;
    CHECK(carr->header.kind == OBJ_ARRAY);
    CHECK(carr->len == 3 && carr->cap == 3);
    for (size_t i = 0; i < 3; ++i) {
        JValue va = j_array_get(s, a, i);
        JValue vc = j_array_get(s, c, i);
        CHECK(j_value_equal(s, va, vc));
    }
    /* Elements are copied by handle, so the string child is the same object. */
    CHECK(j_array_get(s, c, 0).as.ptr == child.as.ptr);

    /* Mutating the clone does not change the original (shallow copy). */
    j_array_set(s, c, 1, j_value_float(77.0));
    j_array_push(s, c, j_value_bool(true));
    CHECK(j_array_len(s, a) == 3);
    CHECK(j_array_len(s, c) == 4);
    CHECK(j_array_get(s, a, 1).as.f == 2.0);
    CHECK(j_array_get(s, c, 1).as.f == 77.0);
    CHECK(j_array_get(s, a, 2).tag == JV_NULL);
    CHECK(j_array_get(s, c, 0).as.ptr == child.as.ptr);

    /* Cloning an empty array gives a distinct empty array. */
    JValue e1 = j_array_new(s);
    j_root_push(s, &e1);
    JValue e2 = j_array_clone(s, e1);
    j_root_push(s, &e2);
    CHECK(e2.as.ptr != e1.as.ptr);
    CHECK(j_array_len(s, e2) == 0);
    CHECK(!j_value_equal(s, e1, e2));

    j_gc_collect(s);
    CHECK(j_gc_object_count(s) >= 5);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_array_stress(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    JValue a = j_array_new(s);
    j_root_push(s, &a);
    for (int i = 1; i <= 200; ++i) {
        JValue child = j_bigint_from_i64(s, i);
        j_array_push(s, a, child);
        CHECK(j_array_len(s, a) == (size_t)i);
        /* The newest child is reachable through the rooted array, and the
         * older children survived every intervening stress collection. */
        JValue got = j_array_get(s, a, (size_t)i - 1);
        char expected[32];
        int wrote = snprintf(expected, sizeof expected, "%d", i);
        CHECK(wrote > 0);
        check_bigint_text(s, got, expected);
        /* from_i64 results are the JV_INT immediate normal form. */
        CHECK(j_array_get(s, a, 0).tag == JV_INT);
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 1); /* array only: int children are immediates */

    /* Cloning a rooted array under stress keeps every child alive, and the
     * clone shares the child handles with the source. */
    JValue c = j_array_clone(s, a);
    j_root_push(s, &c);
    CHECK(j_gc_object_count(s) == 2);
    CHECK(j_array_len(s, c) == 200);
    for (int i = 0; i < 200; ++i) {
        /* Children are immediates: compare by value, not identity. */
        CHECK(j_bigint_cmp(s, j_array_get(s, c, (size_t)i),
                           j_array_get(s, a, (size_t)i)) == 0);
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 2);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* JTuple                                                              */
/* ------------------------------------------------------------------ */

static void test_tuple_basics(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue empty = j_tuple_new(s, NULL, 0);
    CHECK(empty.tag == JV_TUPLE);
    const JTuple* et = (const JTuple*)empty.as.ptr;
    CHECK(et->header.kind == OBJ_TUPLE);
    CHECK(et->len == 0);
    CHECK(j_tuple_len(s, empty) == 0);

    JValue one = j_tuple_new(s, &empty, 1);
    j_root_push(s, &empty);
    j_root_push(s, &one);
    CHECK(one.as.ptr != empty.as.ptr);
    CHECK(j_tuple_len(s, one) == 1);
    CHECK(j_tuple_get(s, one, 0).tag == JV_TUPLE);
    CHECK(j_tuple_get(s, one, 0).as.ptr == empty.as.ptr);

    /* Several element kinds: containers, BIGINT, embedded-NUL STRING, NULL. */
    JValue arr = j_array_new(s);
    JValue big = make_bigint(s, "123456789012345678901234567890");
    static const char nul_bytes[] = { 'a', '\0', 'b' };
    JValue str = make_string(s, nul_bytes, sizeof nul_bytes);
    JValue dict = j_dict_new(s);
    JValue set = j_set_new(s);
    JValue items[6];
    items[0] = arr;
    items[1] = big;
    items[2] = str;
    items[3] = dict;
    items[4] = set;
    items[5] = j_value_null();

    JValue t = j_tuple_new(s, items, 6);
    j_root_push(s, &t);
    CHECK(j_tuple_len(s, t) == 6);
    for (size_t i = 0; i < 6; ++i) {
        JValue got = j_tuple_get(s, t, i);
        CHECK(got.tag == items[i].tag);
        if (items[i].tag != JV_NULL) {
            CHECK(got.as.ptr == items[i].as.ptr);
        }
    }
    CHECK(j_tuple_get(s, t, 1).tag == JV_BIGINT);
    check_bigint_text(s, j_tuple_get(s, t, 1), "123456789012345678901234567890");
    CHECK(j_tuple_get(s, t, 2).tag == JV_STRING);
    CHECK(j_string_len(s, j_tuple_get(s, t, 2)) == 3);
    CHECK(memcmp(j_string_data(s, j_tuple_get(s, t, 2)), nul_bytes, 3) == 0);
    CHECK(j_tuple_get(s, t, 3).tag == JV_DICT);
    CHECK(j_tuple_get(s, t, 4).tag == JV_SET);
    CHECK(j_tuple_get(s, t, 5).tag == JV_NULL);

    /* The input buffer is only copied handles: scribble over it and collect.
     * Every child must remain reachable through the rooted tuple. */
    memset(items, 0, sizeof items);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) >= 7);
    CHECK(j_tuple_len(s, t) == 6);
    CHECK(j_tuple_get(s, t, 0).tag == JV_ARRAY);
    CHECK(j_tuple_get(s, t, 0).as.ptr == arr.as.ptr);
    CHECK(j_tuple_get(s, t, 1).as.ptr == big.as.ptr);
    CHECK(j_tuple_get(s, t, 2).as.ptr == str.as.ptr);
    CHECK(j_tuple_get(s, t, 3).as.ptr == dict.as.ptr);
    CHECK(j_tuple_get(s, t, 4).as.ptr == set.as.ptr);
    check_bigint_text(s, j_tuple_get(s, t, 1), "123456789012345678901234567890");
    CHECK(j_string_len(s, j_tuple_get(s, t, 2)) == 3);
    CHECK(memcmp(j_string_data(s, j_tuple_get(s, t, 2)), nul_bytes, 3) == 0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);

    /* An empty tuple is still a real GC object that can be collected. */
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue e = j_tuple_new(s2, NULL, 0);
    CHECK(e.tag == JV_TUPLE);
    CHECK(j_gc_object_count(s2) == 1);
    j_gc_collect(s2);
    CHECK(j_gc_object_count(s2) == jadeer_v3_interned_count(s2));
    j_rt_free(s2);
}

static void test_tuple_gc_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_stress(s, true);
    size_t mark = j_root_mark(s);

    JValue t = j_tuple_new(s, NULL, 0);
    j_root_push(s, &t);
    for (int i = 0; i < 300; ++i) {
        JValue child = j_bigint_from_i64(s, i); /* unrooted; becomes reachable via tuple */
        JValue one[1];
        one[0] = child;
        JValue next = j_tuple_new(s, one, 1); /* internal rooting protects child */
        t = next; /* the root slot now points at the new tuple */
        CHECK(j_tuple_len(s, t) == 1);
        CHECK(j_tuple_get(s, t, 0).tag == JV_INT);
        JValue got = j_tuple_get(s, t, 0);
        char expected[32];
        int wrote = snprintf(expected, sizeof expected, "%d", i);
        CHECK(wrote > 0);
        check_bigint_text(s, got, expected);
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 1); /* the last tuple; the child is immediate */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* JDict                                                               */
/* ------------------------------------------------------------------ */

static void test_dict_put_get_order(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue d = j_dict_new(s);
    j_root_push(s, &d);
    CHECK(d.tag == JV_DICT);
    JDict* dd = (JDict*)d.as.ptr;
    CHECK(dd->header.kind == OBJ_DICT);
    CHECK(dd->len == 0 && dd->cap == 0 && dd->entries == NULL);
    CHECK(dd->index_cap == 4 && dd->index != NULL);
    for (size_t i = 0; i < dd->index_cap; ++i) {
        CHECK(dd->index[i] == J_INDEX_EMPTY);
    }
    CHECK(j_dict_len(s, d) == 0);

    JValue k1 = make_string(s, "k1", 2);
    JValue k2 = make_string(s, "k2", 2);
    JValue k3 = make_string(s, "k3", 2);
    bool inserted = false;
    CHECK(j_dict_put(s, d, k1, j_value_float(1.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_put(s, d, k2, j_value_float(2.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_put(s, d, k3, j_value_float(3.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_len(s, d) == 3);
    CHECK(dd->len == 3 && dd->entries != NULL && dd->cap == 4);

    /* Duplicate key: update in place by value equality, keeping order and key. */
    JValue k2copy = make_string(s, "k2", 2);
    CHECK(k2copy.as.ptr != k2.as.ptr);
    CHECK(j_dict_put(s, d, k2copy, j_value_float(22.0), &inserted) == JR_OK &&
          !inserted);
    CHECK(j_dict_len(s, d) == 3);
    CHECK(dd->entries[1].key.as.ptr == k2.as.ptr);
    CHECK(dd->entries[1].value.as.f == 22.0);

    JValue out = j_value_float(-1.0);
    bool found = false;
    CHECK(j_dict_get(s, d, k2, &out, &found) == JR_OK);
    CHECK(found && out.tag == JV_FLOAT && out.as.f == 22.0);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, k2copy, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 22.0);

    /* Missing key: found=false, *out untouched. */
    JValue miss = make_string(s, "nope", 4);
    out = j_value_float(-7.5);
    found = true;
    CHECK(j_dict_get(s, d, miss, &out, &found) == JR_OK);
    CHECK(!found);
    CHECK(out.tag == JV_FLOAT && out.as.f == -7.5);
    found = false;
    CHECK(j_dict_contains(s, d, k2, &found) == JR_OK && found);
    found = true;
    CHECK(j_dict_contains(s, d, miss, &found) == JR_OK && !found);

    /* keys/values snapshots are in insertion order. */
    JValue keys = j_dict_keys(s, d);
    JValue values = j_dict_values(s, d);
    CHECK(keys.tag == JV_ARRAY && values.tag == JV_ARRAY);
    CHECK(j_array_len(s, keys) == 3 && j_array_len(s, values) == 3);
    CHECK(j_array_get(s, keys, 0).as.ptr == k1.as.ptr);
    CHECK(j_array_get(s, keys, 1).as.ptr == k2.as.ptr);
    CHECK(j_array_get(s, keys, 2).as.ptr == k3.as.ptr);
    CHECK(j_array_get(s, values, 0).as.f == 1.0);
    CHECK(j_array_get(s, values, 1).as.f == 22.0);
    CHECK(j_array_get(s, values, 2).as.f == 3.0);

    /* Snapshots are isolated from later dict changes. */
    JValue k4 = make_string(s, "k4", 2);
    CHECK(j_dict_put(s, d, k4, j_value_float(4.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_put(s, d, k3, j_value_float(33.0), &inserted) == JR_OK && !inserted);
    bool removed = false;
    CHECK(j_dict_remove(s, d, k1, &removed) == JR_OK && removed);
    CHECK(j_dict_len(s, d) == 3);
    CHECK(j_array_len(s, keys) == 3);
    CHECK(j_array_get(s, keys, 0).as.ptr == k1.as.ptr);
    CHECK(j_array_get(s, keys, 1).as.ptr == k2.as.ptr);
    CHECK(j_array_get(s, keys, 2).as.ptr == k3.as.ptr);
    CHECK(j_array_get(s, values, 0).as.f == 1.0);
    CHECK(j_array_get(s, values, 1).as.f == 22.0);
    CHECK(j_array_get(s, values, 2).as.f == 3.0);

    /* Current order after remove k1 and update k3: k2, k3, k4. */
    JValue keys2 = j_dict_keys(s, d);
    JValue values2 = j_dict_values(s, d);
    CHECK(j_array_len(s, keys2) == 3 && j_array_len(s, values2) == 3);
    CHECK(j_array_get(s, keys2, 0).as.ptr == k2.as.ptr);
    CHECK(j_array_get(s, keys2, 1).as.ptr == k3.as.ptr);
    CHECK(j_array_get(s, keys2, 2).as.ptr == k4.as.ptr);
    CHECK(j_array_get(s, values2, 0).as.f == 22.0);
    CHECK(j_array_get(s, values2, 1).as.f == 33.0);
    CHECK(j_array_get(s, values2, 2).as.f == 4.0);

    /* clear: len=0, index emptied, buffers retained, can be reused. */
    size_t cap_before = dd->cap;
    size_t index_cap_before = dd->index_cap;
    JDictEntry* entries_before = dd->entries;
    uint32_t* index_before = dd->index;
    j_dict_clear(s, d);
    CHECK(j_dict_len(s, d) == 0);
    CHECK(dd->len == 0);
    CHECK(dd->cap == cap_before && dd->entries == entries_before &&
          dd->entries != NULL);
    CHECK(dd->index_cap == index_cap_before && dd->index == index_before &&
          dd->index != NULL);
    for (size_t i = 0; i < dd->index_cap; ++i) {
        CHECK(dd->index[i] == J_INDEX_EMPTY);
    }
    out = j_value_float(55.0);
    found = true;
    CHECK(j_dict_get(s, d, k2, &out, &found) == JR_OK);
    CHECK(!found && out.as.f == 55.0);
    found = false;
    CHECK(j_dict_contains(s, d, k2, &found) == JR_OK && !found);
    CHECK(j_dict_put(s, d, k2, j_value_float(9.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_put(s, d, k1, j_value_float(8.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_len(s, d) == 2);
    JValue keys3 = j_dict_keys(s, d);
    CHECK(j_array_get(s, keys3, 0).as.ptr == k2.as.ptr);
    CHECK(j_array_get(s, keys3, 1).as.ptr == k1.as.ptr);

    /* An empty dict's keys/values snapshots are empty arrays. */
    JValue empty_d = j_dict_new(s);
    j_root_push(s, &empty_d);
    JValue ek = j_dict_keys(s, empty_d);
    JValue ev = j_dict_values(s, empty_d);
    CHECK(ek.tag == JV_ARRAY && ev.tag == JV_ARRAY);
    CHECK(j_array_len(s, ek) == 0 && j_array_len(s, ev) == 0);

    j_gc_collect(s);
    CHECK(j_gc_object_count(s) > 0);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_dict_remove_order(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue d = j_dict_new(s);
    j_root_push(s, &d);

    JValue keys[4];
    for (int i = 0; i < 4; ++i) {
        char text[8];
        int wrote = snprintf(text, sizeof text, "k%d", i);
        CHECK(wrote > 0);
        keys[i] = make_string(s, text, strlen(text));
        bool inserted = false;
        CHECK(j_dict_put(s, d, keys[i], j_value_float((double)(i + 1)), &inserted) ==
              JR_OK && inserted);
    }
    CHECK(j_dict_len(s, d) == 4);

    JValue missing = make_string(s, "zz", 2);
    bool removed = true;
    CHECK(j_dict_remove(s, d, missing, &removed) == JR_OK);
    CHECK(!removed);
    CHECK(j_dict_len(s, d) == 4);

    /* Remove k2 (index 1): remaining order is k1, k3, k4. */
    removed = false;
    CHECK(j_dict_remove(s, d, keys[1], &removed) == JR_OK);
    CHECK(removed);
    CHECK(j_dict_len(s, d) == 3);
    JValue keys_snap = j_dict_keys(s, d);
    CHECK(j_array_len(s, keys_snap) == 3);
    CHECK(j_array_get(s, keys_snap, 0).as.ptr == keys[0].as.ptr);
    CHECK(j_array_get(s, keys_snap, 1).as.ptr == keys[2].as.ptr);
    CHECK(j_array_get(s, keys_snap, 2).as.ptr == keys[3].as.ptr);

    /* All remaining keys resolve correctly after the index rebuild. */
    for (int i = 0; i < 4; ++i) {
        JValue out = j_value_float(-1.0);
        bool found = false;
        CHECK(j_dict_get(s, d, keys[i], &out, &found) == JR_OK);
        if (i == 1) {
            CHECK(!found);
        } else {
            CHECK(found && out.as.f == (double)(i + 1));
        }
        bool has = false;
        CHECK(j_dict_contains(s, d, keys[i], &has) == JR_OK);
        CHECK(has == (i != 1));
    }

    /* Removing a missing key again reports false. */
    removed = true;
    CHECK(j_dict_remove(s, d, keys[1], &removed) == JR_OK);
    CHECK(!removed);

    /* Remove first (k1), then last (k4), then k3. */
    removed = false;
    CHECK(j_dict_remove(s, d, keys[0], &removed) == JR_OK && removed);
    JValue keys_snap2 = j_dict_keys(s, d);
    CHECK(j_array_len(s, keys_snap2) == 2);
    CHECK(j_array_get(s, keys_snap2, 0).as.ptr == keys[2].as.ptr);
    CHECK(j_array_get(s, keys_snap2, 1).as.ptr == keys[3].as.ptr);
    removed = false;
    CHECK(j_dict_remove(s, d, keys[3], &removed) == JR_OK && removed);
    CHECK(j_dict_len(s, d) == 1);
    JValue k3out = j_value_float(-1.0);
    bool k3found = false;
    CHECK(j_dict_get(s, d, keys[2], &k3out, &k3found) == JR_OK && k3found &&
          k3out.as.f == 3.0);
    removed = false;
    CHECK(j_dict_remove(s, d, keys[2], &removed) == JR_OK && removed);
    CHECK(j_dict_len(s, d) == 0);
    for (int i = 0; i < 4; ++i) {
        bool found = true;
        CHECK(j_dict_contains(s, d, keys[i], &found) == JR_OK && !found);
    }

    /* A dict emptied by removes can be reused. */
    bool inserted = false;
    CHECK(j_dict_put(s, d, keys[1], j_value_float(9.0), &inserted) == JR_OK &&
          inserted);
    CHECK(j_dict_len(s, d) == 1);
    JValue out2 = j_value_float(-1.0);
    bool found2 = false;
    CHECK(j_dict_get(s, d, keys[1], &out2, &found2) == JR_OK && found2 &&
          out2.as.f == 9.0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static size_t expected_entries_cap(size_t n) {
    size_t cap = 0;
    while (cap < n) {
        cap = (cap == 0) ? 1 : cap * 2;
    }
    return cap;
}

static size_t expected_index_cap(size_t n) {
    size_t cap = 4;
    while (n > (cap / 4) * 3) {
        cap *= 2;
    }
    return cap;
}

static void test_dict_growth_threshold(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue d = j_dict_new(s);
    j_root_push(s, &d);
    JDict* dd = (JDict*)d.as.ptr;
    CHECK(dd->len == 0 && dd->cap == 0 && dd->index_cap == 4);

    enum { N = 30 };
    JValue keys[N];
    for (int i = 0; i < N; ++i) {
        char text[16];
        int wrote = snprintf(text, sizeof text, "key%d", i);
        CHECK(wrote > 0);
        keys[i] = make_string(s, text, strlen(text));
        bool inserted = false;
        CHECK(j_dict_put(s, d, keys[i], j_value_float((double)i), &inserted) ==
              JR_OK && inserted);
        size_t n = (size_t)i + 1;
        CHECK(j_dict_len(s, d) == n);
        CHECK(dd->len == n);
        CHECK(dd->cap == expected_entries_cap(n));
        CHECK(dd->index_cap == expected_index_cap(n));
        if (n == 3) {
            CHECK(dd->index_cap == 4); /* 3 items still fit in the cap-4 table */
            CHECK(dd->cap == 4);
        }
        if (n == 4) {
            CHECK(dd->index_cap == 8); /* the 4th grows 4 -> 8 */
            CHECK(dd->cap == 4);
        }
        if (n == 5) CHECK(dd->cap == 8);
        if (n == 7) CHECK(dd->index_cap == 16);
        if (n == 9) CHECK(dd->cap == 16);
        if (n == 13) CHECK(dd->index_cap == 32);
        if (n == 17) CHECK(dd->cap == 32);
        if (n == 25) CHECK(dd->index_cap == 64);
    }
    CHECK(dd->len == 30 && dd->index_cap == 64 && dd->cap == 32);

    /* Everything is still findable and in insertion order after all growth. */
    JValue keys_snap = j_dict_keys(s, d);
    JValue values_snap = j_dict_values(s, d);
    CHECK(j_array_len(s, keys_snap) == N);
    CHECK(j_array_len(s, values_snap) == N);
    for (int i = 0; i < N; ++i) {
        CHECK(j_array_get(s, keys_snap, (size_t)i).as.ptr == keys[i].as.ptr);
        CHECK(j_array_get(s, values_snap, (size_t)i).as.f == (double)i);
        JValue out = j_value_float(-1.0);
        bool found = false;
        CHECK(j_dict_get(s, d, keys[i], &out, &found) == JR_OK);
        CHECK(found && out.as.f == (double)i);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_dict_collision_probe(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue d = j_dict_new(s);
    JDict* dd = (JDict*)d.as.ptr;

    /* Find two distinct float keys that share the low 3 hash bits. */
    int first[8];
    for (int i = 0; i < 8; ++i) {
        first[i] = -1;
    }
    int ka = -1;
    int kb = -1;
    for (int i = 0; i < 1000 && kb < 0; ++i) {
        JValue kv = j_value_float((double)i);
        uint64_t h = 0;
        CHECK(j_value_hash(s, kv, &h));
        size_t bucket = (size_t)(h & 7u);
        if (first[bucket] < 0) {
            first[bucket] = i;
        } else if (ka < 0) {
            ka = first[bucket];
            kb = i;
        }
    }
    CHECK(ka >= 0 && kb >= 0);
    JValue vka = j_value_float((double)ka);
    JValue vkb = j_value_float((double)kb);
    uint64_t ha = 0;
    uint64_t hb = 0;
    CHECK(j_value_hash(s, vka, &ha));
    CHECK(j_value_hash(s, vkb, &hb));
    CHECK((ha & 3u) == (hb & 3u));
    size_t slot = (size_t)(ha & 3u);

    bool inserted = false;
    CHECK(j_dict_put(s, d, vka, j_value_float(10.0), &inserted) == JR_OK && inserted);
    CHECK(dd->len == 1 && dd->index_cap == 4);
    CHECK(dd->index[slot] == 0);
    CHECK(j_dict_put(s, d, vkb, j_value_float(20.0), &inserted) == JR_OK && inserted);
    CHECK(dd->len == 2 && dd->index_cap == 4);
    /* White-box: the colliding second key sits in the adjacent probed slot. */
    CHECK(dd->index[slot] == 0);
    CHECK(dd->index[(slot + 1) & 3u] == 1);

    JValue out = j_value_float(-1.0);
    bool found = false;
    CHECK(j_dict_get(s, d, vkb, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 20.0);
    CHECK(j_dict_get(s, d, vka, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 10.0);

    /* Remove the entry at the head of the probe chain: the other must remain
     * reachable after the index rebuild. */
    bool removed = false;
    CHECK(j_dict_remove(s, d, vka, &removed) == JR_OK && removed);
    CHECK(dd->len == 1);
    CHECK(dd->index[slot] == 0);
    CHECK(dd->index[(slot + 1) & 7u] == J_INDEX_EMPTY);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, vkb, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 20.0);
    found = true;
    CHECK(j_dict_get(s, d, vka, &out, &found) == JR_OK);
    CHECK(!found);

    /* Re-insert the removed key; it lands behind the remaining collider. */
    CHECK(j_dict_put(s, d, vka, j_value_float(30.0), &inserted) == JR_OK &&
          inserted);
    CHECK(dd->len == 2);
    CHECK(dd->index[slot] == 0);
    CHECK(dd->index[(slot + 1) & 7u] == 1);
    CHECK(j_dict_get(s, d, vka, &out, &found) == JR_OK && found &&
          out.as.f == 30.0);
    CHECK(j_dict_get(s, d, vkb, &out, &found) == JR_OK && found &&
          out.as.f == 20.0);

    /* Removing the middle entry still leaves the tail reachable. */
    CHECK(j_dict_remove(s, d, vkb, &removed) == JR_OK && removed);
    CHECK(dd->len == 1);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, vka, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 30.0);
    found = true;
    CHECK(j_dict_get(s, d, vkb, &out, &found) == JR_OK);
    CHECK(!found);
    CHECK(j_dict_remove(s, d, vka, &removed) == JR_OK && removed);
    CHECK(dd->len == 0);
    for (size_t i = 0; i < dd->index_cap; ++i) {
        CHECK(dd->index[i] == J_INDEX_EMPTY);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_dict_key_semantics(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue d = j_dict_new(s);
    bool inserted = false;

    /* -0.0 and +0.0 are the same key. */
    CHECK(j_dict_put(s, d, j_value_float(-0.0), j_value_float(1.0), &inserted) ==
          JR_OK && inserted);
    CHECK(j_dict_put(s, d, j_value_float(0.0), j_value_float(2.0), &inserted) ==
          JR_OK && !inserted);
    CHECK(j_dict_len(s, d) == 1);
    JValue out = j_value_float(-1.0);
    bool found = false;
    CHECK(j_dict_get(s, d, j_value_float(0.0), &out, &found) == JR_OK);
    CHECK(found && out.as.f == 2.0);

    /* Two independent strings with identical bytes are the same key; the
     * originally inserted key object stays in the entry. */
    JValue s1 = make_string(s, "key", 3);
    JValue s2 = make_string(s, "key", 3);
    CHECK(j_dict_put(s, d, s1, j_value_float(3.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_put(s, d, s2, j_value_float(4.0), &inserted) == JR_OK && !inserted);
    CHECK(j_dict_len(s, d) == 2);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, s1, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 4.0);
    JValue keys = j_dict_keys(s, d);
    CHECK(j_array_len(s, keys) == 2);
    CHECK(j_array_get(s, keys, 1).as.ptr == s1.as.ptr);

    /* Equal BIGINT values from different objects are the same key. */
    JValue b1 = make_bigint(s, "123456789012345678901234567890");
    JValue b2 = make_bigint(s, "00123456789012345678901234567890");
    CHECK(b1.as.ptr != b2.as.ptr);
    CHECK(j_dict_put(s, d, b1, j_value_float(5.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_put(s, d, b2, j_value_float(6.0), &inserted) == JR_OK && !inserted);
    CHECK(j_dict_len(s, d) == 3);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, b1, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 6.0);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, b2, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 6.0);

    /* No cross-type equality: BIGINT 5 and STRING "5" are distinct keys. */
    JValue b5 = make_bigint(s, "5");
    JValue s5 = make_string(s, "5", 1);
    CHECK(j_dict_put(s, d, b5, j_value_float(50.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_put(s, d, s5, j_value_float(60.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_len(s, d) == 5);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, b5, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 50.0);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, s5, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 60.0);

    /* BOOL true and FLOAT 1.0 are distinct; NULL and BOOL false are distinct
     * (and happen to hash to the same first FNV byte, exercising collisions). */
    CHECK(j_dict_put(s, d, j_value_bool(true), j_value_float(70.0), &inserted) ==
          JR_OK && inserted);
    CHECK(j_dict_put(s, d, j_value_float(1.0), j_value_float(80.0), &inserted) ==
          JR_OK && inserted);
    CHECK(j_dict_put(s, d, j_value_null(), j_value_float(90.0), &inserted) ==
          JR_OK && inserted);
    CHECK(j_dict_put(s, d, j_value_bool(false), j_value_float(100.0), &inserted) ==
          JR_OK && inserted);
    CHECK(j_dict_len(s, d) == 9);
    uint64_t hn = 0;
    uint64_t hf = 0;
    CHECK(j_value_hash(s, j_value_null(), &hn));
    CHECK(j_value_hash(s, j_value_bool(false), &hf));
    CHECK(hn == hf); /* same hash, still distinct keys */
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, j_value_null(), &out, &found) == JR_OK);
    CHECK(found && out.as.f == 90.0);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, j_value_bool(false), &out, &found) == JR_OK);
    CHECK(found && out.as.f == 100.0);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, j_value_bool(true), &out, &found) == JR_OK);
    CHECK(found && out.as.f == 70.0);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, d, j_value_float(1.0), &out, &found) == JR_OK);
    CHECK(found && out.as.f == 80.0);

    j_rt_free(s);
}

static void test_dict_unhashable(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue d = j_dict_new(s);
    j_root_push(s, &d);

    JValue seed = make_string(s, "seed", 4);
    bool inserted = false;
    CHECK(j_dict_put(s, d, seed, j_value_float(1.0), &inserted) == JR_OK && inserted);
    CHECK(j_dict_len(s, d) == 1);

    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    JValue tup = j_tuple_new(s, NULL, 0);
    j_root_push(s, &tup);
    JValue other_dict = j_dict_new(s);
    j_root_push(s, &other_dict);
    JValue other_set = j_set_new(s);
    j_root_push(s, &other_set);
    JValue nan = make_nan();
    /* JV_INT is a hashable scalar now; keep the unhashable family covered
     * with a NaN and the opaque/opaque-pointer tags. */
    JValue opaque;
    opaque.tag = JV_OBJECT;
    opaque.as.ptr = NULL;
    JValue opaque_fn;
    opaque_fn.tag = JV_FUNCTION;
    opaque_fn.as.ptr = NULL;

    JValue unhashable[6];
    unhashable[0] = arr;
    unhashable[1] = tup;
    unhashable[2] = other_dict;
    unhashable[3] = other_set;
    unhashable[4] = nan;
    unhashable[5] = opaque_fn;

    for (int i = 0; i < 6; ++i) {
        JValue key = unhashable[i];
        size_t len_before = j_dict_len(s, d);
        size_t objects_before = j_gc_object_count(s);

        bool ins_sentinel = true;
        CHECK(j_dict_put(s, d, key, j_value_float(9.0), &ins_sentinel) ==
              JR_ERR_UNHASHABLE);
        CHECK(ins_sentinel == true);
        CHECK(j_dict_len(s, d) == len_before);
        CHECK(j_gc_object_count(s) == objects_before);

        JValue out_sentinel = j_value_float(123.0);
        bool found_sentinel = true;
        CHECK(j_dict_get(s, d, key, &out_sentinel, &found_sentinel) ==
              JR_ERR_UNHASHABLE);
        CHECK(found_sentinel == true);
        CHECK(out_sentinel.tag == JV_FLOAT && out_sentinel.as.f == 123.0);
        CHECK(j_dict_len(s, d) == len_before);
        CHECK(j_gc_object_count(s) == objects_before);

        bool rem_sentinel = true;
        CHECK(j_dict_remove(s, d, key, &rem_sentinel) == JR_ERR_UNHASHABLE);
        CHECK(rem_sentinel == true);
        CHECK(j_dict_len(s, d) == len_before);
        CHECK(j_gc_object_count(s) == objects_before);

        bool has_sentinel = true;
        CHECK(j_dict_contains(s, d, key, &has_sentinel) == JR_ERR_UNHASHABLE);
        CHECK(has_sentinel == true);
        CHECK(j_dict_len(s, d) == len_before);
        CHECK(j_gc_object_count(s) == objects_before);
    }

    /* The unhashable attempt did not disturb the existing entry. */
    JValue out = j_value_float(-1.0);
    bool found = false;
    CHECK(j_dict_get(s, d, seed, &out, &found) == JR_OK);
    CHECK(found && out.as.f == 1.0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static int model_find(JState* s, JValue* keys, int n, JValue key) {
    for (int i = 0; i < n; ++i) {
        if (j_value_equal(s, keys[i], key)) {
            return i;
        }
    }
    return -1;
}

static void test_dict_random_model(void) {
    enum { KEY_COUNT = 24, MAX_ENTRIES = 24 };
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);

    JValue keys[KEY_COUNT];
    for (int i = 0; i < KEY_COUNT; ++i) {
        keys[i] = j_value_float((double)i * 0.5 + 1.0);
    }
    JValue model_keys[MAX_ENTRIES];
    int model_values[MAX_ENTRIES];
    int mlen = 0;

    uint32_t state = 0x9E3779B9u;
    for (int step = 0; step < 5000; ++step) {
        state = state * 1664525u + 1013904223u;
        unsigned action = (state >> 24) % 3u;
        int k = (int)((state >> 8) % (uint32_t)KEY_COUNT);
        int v = (int)((state >> 16) % 100u);
        JValue value = j_value_float((double)v + 0.25);

        if (action == 0) {
            bool inserted = false;
            CHECK(j_dict_put(s, dict, keys[k], value, &inserted) == JR_OK);
            int at = model_find(s, model_keys, mlen, keys[k]);
            if (at >= 0) {
                CHECK(!inserted);
                model_values[at] = v;
            } else {
                CHECK(inserted);
                CHECK(mlen < MAX_ENTRIES);
                model_keys[mlen] = keys[k];
                model_values[mlen] = v;
                ++mlen;
            }
        } else if (action == 1) {
            bool removed = false;
            CHECK(j_dict_remove(s, dict, keys[k], &removed) == JR_OK);
            int at = model_find(s, model_keys, mlen, keys[k]);
            if (at >= 0) {
                CHECK(removed);
                for (int j = at; j < mlen - 1; ++j) {
                    model_keys[j] = model_keys[j + 1];
                    model_values[j] = model_values[j + 1];
                }
                --mlen;
            } else {
                CHECK(!removed);
            }
        } else {
            JValue out = j_value_float(-999.0);
            bool found = false;
            CHECK(j_dict_get(s, dict, keys[k], &out, &found) == JR_OK);
            int at = model_find(s, model_keys, mlen, keys[k]);
            if (at >= 0) {
                CHECK(found);
                CHECK(j_value_equal(s, out,
                                    j_value_float((double)model_values[at] + 0.25)));
            } else {
                CHECK(!found);
                CHECK(out.tag == JV_FLOAT && out.as.f == -999.0);
            }
            bool has = false;
            CHECK(j_dict_contains(s, dict, keys[k], &has) == JR_OK);
            CHECK(has == (at >= 0));
        }
        CHECK(j_dict_len(s, dict) == (size_t)mlen);

        if (step % 97 == 0) {
            JValue ks = j_dict_keys(s, dict);
            JValue vs = j_dict_values(s, dict);
            CHECK(j_array_len(s, ks) == (size_t)mlen);
            CHECK(j_array_len(s, vs) == (size_t)mlen);
            for (int j = 0; j < mlen; ++j) {
                CHECK(j_value_equal(s, j_array_get(s, ks, (size_t)j),
                                    model_keys[j]));
                CHECK(j_value_equal(s, j_array_get(s, vs, (size_t)j),
                                    j_value_float((double)model_values[j] + 0.25)));
            }
        }
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* JSet                                                                */
/* ------------------------------------------------------------------ */

static void test_set_basic(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue set = j_set_new(s);
    j_root_push(s, &set);
    CHECK(set.tag == JV_SET);
    JSet* ss = (JSet*)set.as.ptr;
    CHECK(ss->header.kind == OBJ_SET);
    CHECK(ss->len == 0 && ss->cap == 0 && ss->entries == NULL);
    CHECK(ss->index_cap == 8 && ss->index != NULL);
    for (size_t i = 0; i < ss->index_cap; ++i) {
        CHECK(ss->index[i] == J_INDEX_EMPTY);
    }
    CHECK(j_set_len(s, set) == 0);

    JValue k1 = make_string(s, "k1", 2);
    JValue k2 = make_string(s, "k2", 2);
    JValue k3 = make_bigint(s, "123456789012345678901234567890");
    bool inserted = false;
    CHECK(j_set_add(s, set, k1, &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, k2, &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, k3, &inserted) == JR_OK && inserted);
    CHECK(j_set_len(s, set) == 3);
    CHECK(ss->len == 3 && ss->cap == 4 && ss->entries != NULL);

    /* Duplicate: inserted=false, set contents and order unchanged. */
    JValue k2copy = make_string(s, "k2", 2);
    CHECK(j_set_add(s, set, k2copy, &inserted) == JR_OK && !inserted);
    CHECK(j_set_len(s, set) == 3);
    CHECK(ss->entries[1].key.as.ptr == k2.as.ptr);
    CHECK(j_set_add(s, set, k3, &inserted) == JR_OK && !inserted);
    CHECK(j_set_len(s, set) == 3);

    bool found = false;
    CHECK(j_set_contains(s, set, k1, &found) == JR_OK && found);
    found = false;
    CHECK(j_set_contains(s, set, k2copy, &found) == JR_OK && found);
    found = false;
    CHECK(j_set_contains(s, set, k3, &found) == JR_OK && found);
    JValue missing = make_string(s, "missing", 7);
    found = true;
    CHECK(j_set_contains(s, set, missing, &found) == JR_OK && !found);

    JValue items = j_set_items(s, set);
    CHECK(items.tag == JV_ARRAY);
    CHECK(j_array_len(s, items) == 3);
    CHECK(j_array_get(s, items, 0).as.ptr == k1.as.ptr);
    CHECK(j_array_get(s, items, 1).as.ptr == k2.as.ptr);
    CHECK(j_array_get(s, items, 2).as.ptr == k3.as.ptr);

    /* Removal: missing is false; removing the middle preserves order. */
    bool removed = true;
    CHECK(j_set_remove(s, set, missing, &removed) == JR_OK && !removed);
    CHECK(j_set_len(s, set) == 3);
    removed = false;
    CHECK(j_set_remove(s, set, k2copy, &removed) == JR_OK && removed);
    CHECK(j_set_len(s, set) == 2);
    JValue items2 = j_set_items(s, set);
    CHECK(j_array_len(s, items2) == 2);
    CHECK(j_array_get(s, items2, 0).as.ptr == k1.as.ptr);
    CHECK(j_array_get(s, items2, 1).as.ptr == k3.as.ptr);
    found = true;
    CHECK(j_set_contains(s, set, k2, &found) == JR_OK && !found);
    found = false;
    CHECK(j_set_contains(s, set, k1, &found) == JR_OK && found);
    found = false;
    CHECK(j_set_contains(s, set, k3, &found) == JR_OK && found);

    /* The earlier snapshot is unaffected by the removal. */
    CHECK(j_array_len(s, items) == 3);
    CHECK(j_array_get(s, items, 1).as.ptr == k2.as.ptr);

    /* clear: len=0, index emptied, buffers retained, reusable. */
    size_t cap_before = ss->cap;
    size_t index_cap_before = ss->index_cap;
    JSetEntry* entries_before = ss->entries;
    uint32_t* index_before = ss->index;
    j_set_clear(s, set);
    CHECK(j_set_len(s, set) == 0);
    CHECK(ss->len == 0);
    CHECK(ss->cap == cap_before && ss->entries == entries_before &&
          ss->entries != NULL);
    CHECK(ss->index_cap == index_cap_before && ss->index == index_before &&
          ss->index != NULL);
    for (size_t i = 0; i < ss->index_cap; ++i) {
        CHECK(ss->index[i] == J_INDEX_EMPTY);
    }
    found = true;
    CHECK(j_set_contains(s, set, k1, &found) == JR_OK && !found);
    removed = true;
    CHECK(j_set_remove(s, set, k1, &removed) == JR_OK && !removed);
    CHECK(j_set_add(s, set, k3, &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, k1, &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, k1, &inserted) == JR_OK && !inserted);
    CHECK(j_set_len(s, set) == 2);
    JValue items3 = j_set_items(s, set);
    CHECK(j_array_len(s, items3) == 2);
    CHECK(j_array_get(s, items3, 0).as.ptr == k3.as.ptr);
    CHECK(j_array_get(s, items3, 1).as.ptr == k1.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* Set entries growth keeps the original first-growth capacity of 4
 * (t11 shrank only the dict/array initial caps). */
static size_t expected_set_entries_cap(size_t n) {
    size_t cap = 0;
    while (cap < n) {
        cap = (cap == 0) ? 4 : cap * 2;
    }
    return cap;
}

/* Set index growth keeps the original initial cap of 8 buckets (t11
 * shrank only the dict index / dict+array initial payloads). */
static size_t expected_set_index_cap(size_t n) {
    size_t cap = 8;
    while (n > (cap / 4) * 3) {
        cap *= 2;
    }
    return cap;
}

static void test_set_growth_threshold(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue set = j_set_new(s);
    JSet* ss = (JSet*)set.as.ptr;
    CHECK(ss->len == 0 && ss->cap == 0 && ss->index_cap == 8);

    enum { N = 30 };
    for (int i = 0; i < N; ++i) {
        bool inserted = false;
        JValue key = j_value_float((double)i + 0.25);
        CHECK(j_set_add(s, set, key, &inserted) == JR_OK && inserted);
        size_t n = (size_t)i + 1;
        CHECK(j_set_len(s, set) == n);
        CHECK(ss->len == n);
        CHECK(ss->cap == expected_set_entries_cap(n));
        CHECK(ss->index_cap == expected_set_index_cap(n));
        if (n == 6) {
            CHECK(ss->index_cap == 8);
            CHECK(ss->cap == 8);
        }
        if (n == 7) {
            CHECK(ss->index_cap == 16);
            CHECK(ss->cap == 8);
        }
        if (n == 25) CHECK(ss->index_cap == 64);
    }
    CHECK(ss->len == 30 && ss->index_cap == 64 && ss->cap == 32);

    JValue items = j_set_items(s, set);
    CHECK(j_array_len(s, items) == N);
    for (int i = 0; i < N; ++i) {
        CHECK(j_array_get(s, items, (size_t)i).as.f == (double)i + 0.25);
        bool found = false;
        CHECK(j_set_contains(s, set, j_value_float((double)i + 0.25), &found) ==
              JR_OK && found);
    }

    j_gc_collect(s);
    j_rt_free(s);
}

static void test_set_collision_probe(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue set = j_set_new(s);
    JSet* ss = (JSet*)set.as.ptr;

    int first[8];
    for (int i = 0; i < 8; ++i) {
        first[i] = -1;
    }
    int ka = -1;
    int kb = -1;
    for (int i = 0; i < 1000 && kb < 0; ++i) {
        JValue kv = j_value_float((double)i);
        uint64_t h = 0;
        CHECK(j_value_hash(s, kv, &h));
        size_t bucket = (size_t)(h & 7u);
        if (first[bucket] < 0) {
            first[bucket] = i;
        } else if (ka < 0) {
            ka = first[bucket];
            kb = i;
        }
    }
    CHECK(ka >= 0 && kb >= 0);
    JValue vka = j_value_float((double)ka);
    JValue vkb = j_value_float((double)kb);
    uint64_t ha = 0;
    uint64_t hb = 0;
    CHECK(j_value_hash(s, vka, &ha));
    CHECK(j_value_hash(s, vkb, &hb));
    CHECK((ha & 7u) == (hb & 7u));
    size_t slot = (size_t)(ha & 7u);

    bool inserted = false;
    CHECK(j_set_add(s, set, vka, &inserted) == JR_OK && inserted);
    CHECK(ss->index[slot] == 0);
    CHECK(j_set_add(s, set, vkb, &inserted) == JR_OK && inserted);
    CHECK(ss->len == 2 && ss->index_cap == 8);
    CHECK(ss->index[slot] == 0);
    CHECK(ss->index[(slot + 1) & 7u] == 1);

    bool found = false;
    CHECK(j_set_contains(s, set, vkb, &found) == JR_OK && found);
    bool removed = false;
    CHECK(j_set_remove(s, set, vka, &removed) == JR_OK && removed);
    CHECK(ss->len == 1);
    CHECK(ss->index[slot] == 0);
    CHECK(ss->index[(slot + 1) & 7u] == J_INDEX_EMPTY);
    found = false;
    CHECK(j_set_contains(s, set, vkb, &found) == JR_OK && found);
    found = true;
    CHECK(j_set_contains(s, set, vka, &found) == JR_OK && !found);
    CHECK(j_set_add(s, set, vka, &inserted) == JR_OK && inserted);
    CHECK(ss->len == 2);
    CHECK(ss->index[slot] == 0);
    CHECK(ss->index[(slot + 1) & 7u] == 1);
    JValue items = j_set_items(s, set);
    CHECK(j_array_len(s, items) == 2);
    CHECK(j_array_get(s, items, 0).as.f == (double)kb);
    CHECK(j_array_get(s, items, 1).as.f == (double)ka);
    CHECK(j_set_remove(s, set, vkb, &removed) == JR_OK && removed);
    found = false;
    CHECK(j_set_contains(s, set, vka, &found) == JR_OK && found);
    found = true;
    CHECK(j_set_contains(s, set, vkb, &found) == JR_OK && !found);
    CHECK(j_set_remove(s, set, vka, &removed) == JR_OK && removed);
    CHECK(j_set_len(s, set) == 0);
    for (int i = 0; i < 8; ++i) {
        CHECK(ss->index[i] == J_INDEX_EMPTY);
    }

    j_gc_collect(s);
    j_rt_free(s);
}

static void test_set_key_semantics(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    JValue set = j_set_new(s);
    bool inserted = false;

    /* -0.0 and +0.0 are the same member. */
    CHECK(j_set_add(s, set, j_value_float(-0.0), &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, j_value_float(0.0), &inserted) == JR_OK && !inserted);
    CHECK(j_set_len(s, set) == 1);

    /* Equal strings from different objects are the same member. */
    JValue s1 = make_string(s, "key", 3);
    JValue s2 = make_string(s, "key", 3);
    CHECK(j_set_add(s, set, s1, &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, s2, &inserted) == JR_OK && !inserted);
    CHECK(j_set_len(s, set) == 2);
    JValue items = j_set_items(s, set);
    CHECK(j_array_len(s, items) == 2);
    CHECK(j_array_get(s, items, 1).as.ptr == s1.as.ptr);

    /* Equal BIGINT values from different objects are the same member. */
    JValue b1 = make_bigint(s, "123456789012345678901234567890");
    JValue b2 = make_bigint(s, "00123456789012345678901234567890");
    CHECK(j_set_add(s, set, b1, &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, b2, &inserted) == JR_OK && !inserted);
    CHECK(j_set_len(s, set) == 3);

    /* BIGINT and STRING never share a member slot. */
    JValue b5 = make_bigint(s, "5");
    JValue s5 = make_string(s, "5", 1);
    CHECK(j_set_add(s, set, b5, &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, s5, &inserted) == JR_OK && inserted);
    CHECK(j_set_len(s, set) == 5);

    /* NULL and BOOL false collide on the hash value but remain distinct. */
    CHECK(j_set_add(s, set, j_value_null(), &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, j_value_bool(false), &inserted) == JR_OK && inserted);
    CHECK(j_set_len(s, set) == 7);
    bool found = false;
    CHECK(j_set_contains(s, set, j_value_null(), &found) == JR_OK && found);
    found = false;
    CHECK(j_set_contains(s, set, j_value_bool(false), &found) == JR_OK && found);
    found = false;
    CHECK(j_set_contains(s, set, j_value_bool(true), &found) == JR_OK && !found);

    j_rt_free(s);
}

static void test_set_unhashable(void) {
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue set = j_set_new(s);
    j_root_push(s, &set);

    JValue seed = make_string(s, "seed", 4);
    bool inserted = false;
    CHECK(j_set_add(s, set, seed, &inserted) == JR_OK && inserted);
    CHECK(j_set_len(s, set) == 1);

    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    JValue tup = j_tuple_new(s, NULL, 0);
    j_root_push(s, &tup);
    JValue other_dict = j_dict_new(s);
    j_root_push(s, &other_dict);
    JValue other_set = j_set_new(s);
    j_root_push(s, &other_set);
    JValue nan = make_nan();
    /* JV_INT is hashable now; the loop below keeps NaN, containers and the
     * opaque tag family as the unhashable coverage. */
    JValue opaque;
    opaque.tag = JV_OBJECT;
    opaque.as.ptr = NULL;

    JValue unhashable[5];
    unhashable[0] = arr;
    unhashable[1] = tup;
    unhashable[2] = other_dict;
    unhashable[3] = other_set;
    unhashable[4] = nan;

    for (int i = 0; i < 6; ++i) {
        JValue key = (i < 5) ? unhashable[i] : opaque;
        size_t len_before = j_set_len(s, set);
        size_t objects_before = j_gc_object_count(s);

        bool ins_sentinel = true;
        CHECK(j_set_add(s, set, key, &ins_sentinel) == JR_ERR_UNHASHABLE);
        CHECK(ins_sentinel == true);
        CHECK(j_set_len(s, set) == len_before);
        CHECK(j_gc_object_count(s) == objects_before);

        bool rem_sentinel = true;
        CHECK(j_set_remove(s, set, key, &rem_sentinel) == JR_ERR_UNHASHABLE);
        CHECK(rem_sentinel == true);
        CHECK(j_set_len(s, set) == len_before);
        CHECK(j_gc_object_count(s) == objects_before);

        bool has_sentinel = true;
        CHECK(j_set_contains(s, set, key, &has_sentinel) == JR_ERR_UNHASHABLE);
        CHECK(has_sentinel == true);
        CHECK(j_set_len(s, set) == len_before);
        CHECK(j_gc_object_count(s) == objects_before);
    }

    bool found = false;
    CHECK(j_set_contains(s, set, seed, &found) == JR_OK && found);
    CHECK(j_set_len(s, set) == 1);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_set_random_model(void) {
    enum { KEY_COUNT = 24, MAX_ENTRIES = 24 };
    JState* s = new_test_state();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue set = j_set_new(s);
    j_root_push(s, &set);

    JValue keys[KEY_COUNT];
    for (int i = 0; i < KEY_COUNT; ++i) {
        keys[i] = j_value_float((double)i * 0.5 + 1.0);
    }
    JValue model[MAX_ENTRIES];
    int mlen = 0;

    uint32_t state = 0x12345678u;
    for (int step = 0; step < 5000; ++step) {
        state = state * 1664525u + 1013904223u;
        unsigned action = (state >> 24) % 3u;
        int k = (int)((state >> 8) % (uint32_t)KEY_COUNT);

        if (action == 0) {
            bool inserted = false;
            CHECK(j_set_add(s, set, keys[k], &inserted) == JR_OK);
            int at = model_find(s, model, mlen, keys[k]);
            if (at >= 0) {
                CHECK(!inserted);
            } else {
                CHECK(inserted);
                CHECK(mlen < MAX_ENTRIES);
                model[mlen++] = keys[k];
            }
        } else if (action == 1) {
            bool removed = false;
            CHECK(j_set_remove(s, set, keys[k], &removed) == JR_OK);
            int at = model_find(s, model, mlen, keys[k]);
            if (at >= 0) {
                CHECK(removed);
                for (int j = at; j < mlen - 1; ++j) {
                    model[j] = model[j + 1];
                }
                --mlen;
            } else {
                CHECK(!removed);
            }
        } else {
            bool found = false;
            CHECK(j_set_contains(s, set, keys[k], &found) == JR_OK);
            int at = model_find(s, model, mlen, keys[k]);
            CHECK(found == (at >= 0));
        }
        CHECK(j_set_len(s, set) == (size_t)mlen);

        if (step % 89 == 0) {
            JValue items = j_set_items(s, set);
            CHECK(j_array_len(s, items) == (size_t)mlen);
            for (int j = 0; j < mlen; ++j) {
                CHECK(j_value_equal(s, j_array_get(s, items, (size_t)j), model[j]));
            }
        }
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* GC integration                                                      */
/* ------------------------------------------------------------------ */

static void test_gc_family_survives_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Build a family with stress off; children are never rooted on their own. */
    JValue str = make_string(s, "child", 5);
    JValue bi = make_bigint(s, "123456789012345678901234567890");
    JValue inner_arr = j_array_new(s);
    j_array_push(s, inner_arr, str);
    j_array_push(s, inner_arr, bi);
    JValue tuple = j_tuple_new(s, &inner_arr, 1);
    JValue dict = j_dict_new(s);
    bool inserted = false;
    CHECK(j_dict_put(s, dict, str, bi, &inserted) == JR_OK && inserted);
    CHECK(j_dict_put(s, dict, bi, tuple, &inserted) == JR_OK && inserted);
    JValue set = j_set_new(s);
    CHECK(j_set_add(s, set, str, &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, bi, &inserted) == JR_OK && inserted);
    JValue arr = j_array_new(s);
    j_array_push(s, arr, dict);
    j_array_push(s, arr, set);
    j_array_push(s, arr, tuple);
    j_array_push(s, arr, bi);
    j_array_push(s, arr, str);

    /* Only the outer array is rooted now. */
    j_root_push(s, &arr);
    j_gc_set_stress(s, true);

    for (int i = 0; i < 100; ++i) {
        JValue tmp = j_bigint_from_i64(s, i); /* unrooted churn */
        CHECK(tmp.tag == JV_INT); /* immediates never enter the GC list */
        JValue tmp2 = make_string(s, "churn", 5);
        CHECK(j_string_len(s, tmp2) == 5);
    }
    j_gc_collect(s);
    /* 7 original objects: arr, dict, set, tuple, inner_arr, str, bi. */
    CHECK(j_gc_object_count(s) == 7);
    CHECK(j_array_len(s, arr) == 5);
    CHECK(j_array_get(s, arr, 0).as.ptr == dict.as.ptr);
    CHECK(j_array_get(s, arr, 1).as.ptr == set.as.ptr);
    CHECK(j_array_get(s, arr, 2).as.ptr == tuple.as.ptr);
    CHECK(j_array_get(s, arr, 3).as.ptr == bi.as.ptr);
    CHECK(j_array_get(s, arr, 4).as.ptr == str.as.ptr);
    JValue out = j_value_float(-1.0);
    bool found = false;
    CHECK(j_dict_get(s, dict, str, &out, &found) == JR_OK);
    CHECK(found && out.as.ptr == bi.as.ptr);
    out = j_value_float(-1.0);
    found = false;
    CHECK(j_dict_get(s, dict, bi, &out, &found) == JR_OK);
    CHECK(found && out.as.ptr == tuple.as.ptr);
    found = false;
    CHECK(j_dict_contains(s, dict, str, &found) == JR_OK && found);
    found = false;
    CHECK(j_set_contains(s, set, str, &found) == JR_OK && found);
    found = false;
    CHECK(j_set_contains(s, set, bi, &found) == JR_OK && found);
    CHECK(j_tuple_len(s, tuple) == 1);
    CHECK(j_tuple_get(s, tuple, 0).as.ptr == inner_arr.as.ptr);
    CHECK(j_array_len(s, inner_arr) == 2);
    CHECK(j_array_get(s, inner_arr, 0).as.ptr == str.as.ptr);
    CHECK(j_array_get(s, inner_arr, 1).as.ptr == bi.as.ptr);
    check_string_text(s, str, "child");
    check_bigint_text(s, bi, "123456789012345678901234567890");

    /* Drop the only root: the whole family is reclaimed. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_gc_cleared_entries_not_marked(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue str = make_string(s, "stale", 5);
    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, str);
    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    bool inserted = false;
    CHECK(j_dict_put(s, dict, str, str, &inserted) == JR_OK && inserted);
    JValue set = j_set_new(s);
    j_root_push(s, &set);
    bool inserted_set = false;
    CHECK(j_set_add(s, set, str, &inserted_set) == JR_OK && inserted_set);

    CHECK(j_gc_object_count(s) == 4);
    j_array_clear(s, arr);
    j_dict_clear(s, dict);
    j_set_clear(s, set);
    CHECK(j_array_len(s, arr) == 0);
    CHECK(j_dict_len(s, dict) == 0);
    CHECK(j_set_len(s, set) == 0);

    /* The stale entries/items beyond len are not GC references any more. */
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 3);
    CHECK(j_array_len(s, arr) == 0);
    CHECK(j_dict_len(s, dict) == 0);
    CHECK(j_set_len(s, set) == 0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);

    /* A dict/set whose last element was removed must also release it. */
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    size_t mark2 = j_root_mark(s2);
    JValue d2 = j_dict_new(s2);
    j_root_push(s2, &d2);
    JValue st2 = j_set_new(s2);
    j_root_push(s2, &st2);
    JValue key2 = make_string(s2, "gone", 4);
    JValue val2 = make_bigint(s2, "99999999999999999999999999999999999999");
    bool ins2 = false;
    CHECK(j_dict_put(s2, d2, key2, val2, &ins2) == JR_OK && ins2);
    bool ins3 = false;
    CHECK(j_set_add(s2, st2, key2, &ins3) == JR_OK && ins3);
    CHECK(j_gc_object_count(s2) == 4);
    bool rem = false;
    CHECK(j_dict_remove(s2, d2, key2, &rem) == JR_OK && rem);
    rem = false;
    CHECK(j_set_remove(s2, st2, key2, &rem) == JR_OK && rem);
    j_gc_collect(s2);
    CHECK(j_gc_object_count(s2) == 2); /* only d2 and st2 remain */
    j_root_restore(s2, mark2);
    j_gc_collect(s2);
    CHECK(j_gc_object_count(s2) == jadeer_v3_interned_count(s2));
    j_rt_free(s2);
}

static void test_gc_cycle_and_rooted_cycle(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    JValue set = j_set_new(s);
    j_root_push(s, &set);
    JValue key = make_string(s, "k", 1);
    bool inserted = false;
    CHECK(j_dict_put(s, dict, key, j_value_null(), &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s, set, key, &inserted) == JR_OK && inserted);
    JValue tup_items[2];
    tup_items[0] = arr;
    tup_items[1] = dict;
    JValue tup = j_tuple_new(s, tup_items, 2);
    j_root_push(s, &tup);
    CHECK(j_dict_put(s, dict, key, tup, &inserted) == JR_OK && !inserted);
    j_array_push(s, arr, dict);
    j_array_push(s, arr, set);

    /* arr -> dict -> tuple -> arr, with set reachable from arr. */
    CHECK(j_gc_object_count(s) == 5);
    j_gc_collect(s); /* rooted: the recursive mark must terminate */
    CHECK(j_gc_object_count(s) == 5);
    JValue got = j_array_get(s, arr, 0);
    CHECK(got.tag == JV_DICT && got.as.ptr == dict.as.ptr);
    JValue out = j_value_float(-1.0);
    bool found = false;
    CHECK(j_dict_get(s, dict, key, &out, &found) == JR_OK);
    CHECK(found && out.tag == JV_TUPLE && out.as.ptr == tup.as.ptr);
    CHECK(j_tuple_get(s, tup, 0).as.ptr == arr.as.ptr);
    CHECK(j_tuple_get(s, tup, 1).as.ptr == dict.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s); /* the whole unreachable cycle is swept */
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_gc_churn_5000(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_stress(s, true);

    for (int i = 0; i < 5000; ++i) {
        size_t mark = j_root_mark(s);
        JValue arr = j_array_new(s);
        j_root_push(s, &arr);
        JValue str = make_string(s, "v", 1);
        j_array_push(s, arr, str);
        JValue big = j_bigint_from_i64(s, i);
        j_array_push(s, arr, big);

        JValue dict = j_dict_new(s);
        j_root_push(s, &dict);
        JValue tup_items[2];
        tup_items[0] = arr;
        tup_items[1] = big;
        JValue tup = j_tuple_new(s, tup_items, 2);
        bool inserted = false;
        CHECK(j_dict_put(s, dict, big, tup, &inserted) == JR_OK && inserted);
        CHECK(j_dict_put(s, dict, str, arr, &inserted) == JR_OK && inserted);

        JValue set = j_set_new(s);
        j_root_push(s, &set);
        CHECK(j_set_add(s, set, big, &inserted) == JR_OK && inserted);
        CHECK(j_set_add(s, set, str, &inserted) == JR_OK && inserted);

        CHECK(j_dict_len(s, dict) == 2);
        CHECK(j_set_len(s, set) == 2);
        CHECK(j_array_len(s, arr) == 2);
        CHECK(j_tuple_len(s, tup) == 2);

        j_root_restore(s, mark);
        if ((i & 63) == 0) {
            j_gc_collect(s);
            CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        }
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);

    /* j_rt_free with live containers must free their entries/index buffers. */
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue d2 = j_dict_new(s2);
    JValue set2 = j_set_new(s2);
    JValue key2 = make_string(s2, "live", 4);
    bool inserted = false;
    CHECK(j_dict_put(s2, d2, key2, key2, &inserted) == JR_OK && inserted);
    CHECK(j_set_add(s2, set2, key2, &inserted) == JR_OK && inserted);
    JValue arr2 = j_array_new(s2);
    j_array_push(s2, arr2, d2);
    j_array_push(s2, arr2, set2);
    JValue t_items[2];
    t_items[0] = d2;
    t_items[1] = set2;
    JValue t2 = j_tuple_new(s2, t_items, 2);
    CHECK(j_tuple_len(s2, t2) == 2);
    CHECK(j_array_len(s2, arr2) == 2);
    j_rt_free(s2);
}

/* A1 (contract section 12.3): the popped slot is cleared, so an object that
 * was only reachable from that slot becomes collectable while the array
 * itself stays rooted (no stale reference kept through the capacity area). */
static void test_array_pop_clears_slot_gc(void) {
    JState* s = j_rt_new();
    size_t mark;
    JValue arr;
    JValue str;
    size_t before;

    CHECK(s != NULL);
    mark = j_root_mark(s);
    arr = j_array_new(s);
    j_root_push(s, &arr);
    CHECK(j_string_new(s, "popped-only-here", 16, &str) == JR_OK);
    j_array_push(s, arr, str);
    CHECK(j_array_pop(s, arr).tag == JV_STRING);
    CHECK(((JArray*)arr.as.ptr)->len == 0);
    CHECK(((JArray*)arr.as.ptr)->items[0].tag == JV_NULL);
    before = j_gc_object_count(s);
    j_gc_collect(s);
    CHECK(before == 2);
    CHECK(j_gc_object_count(s) == 1); /* only the rooted array survives */
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* D1 deletion-chain regression: three keys whose hashes share the low two
 * bits form one linear-probing chain.  Removing the head must shift both
 * survivors back (backward-shift repair) so no lookup is cut short by a
 * hole; the dense entries array keeps insertion order. */
static void test_dict_delete_chain_colliders(void) {
    JState* s = new_test_state();
    size_t mark = j_root_mark(s);
    JValue d = j_dict_new(s);
    JDict* dd = (JDict*)d.as.ptr;
    int picks[4][3];
    int count[4];
    int slot = -1;
    int i;

    CHECK(s != NULL);
    j_root_push(s, &d);
    memset(picks, 0, sizeof picks);
    memset(count, 0, sizeof count);
    for (i = 0; i < 10000 && slot < 0; ++i) {
        JValue kv = j_value_float((double)i);
        uint64_t h = 0;
        size_t b;
        CHECK(j_value_hash(s, kv, &h));
        b = (size_t)(h & 3u);
        if (count[b] < 3) {
            picks[b][count[b]++] = i;
            if (count[b] == 3) {
                slot = (int)b;
            }
        }
    }
    CHECK(slot >= 0);

    for (i = 0; i < 3; ++i) {
        bool inserted = false;
        CHECK(j_dict_put(s, d, j_value_float((double)picks[slot][i]),
                          j_value_float((double)i), &inserted) == JR_OK &&
              inserted);
    }
    CHECK(dd->len == 3 && dd->index_cap == 4);
    for (i = 0; i < 3; ++i) {
        CHECK(dd->index[((size_t)slot + (size_t)i) & 3u] == (uint32_t)i);
    }

    /* Remove the chain head: the two survivors shift back one bucket. */
    {
        bool removed = false;
        CHECK(j_dict_remove(s, d, j_value_float((double)picks[slot][0]),
                            &removed) == JR_OK && removed);
    }
    CHECK(dd->len == 2);
    CHECK(dd->index[slot] == 0);
    CHECK(dd->index[((size_t)slot + 1u) & 3u] == 1);
    CHECK(dd->index[((size_t)slot + 2u) & 3u] == J_INDEX_EMPTY);
    for (i = 1; i < 3; ++i) {
        JValue out = j_value_float(-1.0);
        bool found = false;
        CHECK(j_dict_get(s, d, j_value_float((double)picks[slot][i]), &out,
                         &found) == JR_OK && found);
        CHECK(out.as.f == (double)i);
    }
    {
        JValue keys_arr = j_dict_keys(s, d);
        JArray* ka = (JArray*)keys_arr.as.ptr;
        CHECK(ka->len == 2);
        CHECK(ka->items[0].as.f == (double)picks[slot][1]);
        CHECK(ka->items[1].as.f == (double)picks[slot][2]);
    }

    /* Remove the new head as well: the last survivor shifts back again. */
    {
        bool removed = false;
        CHECK(j_dict_remove(s, d, j_value_float((double)picks[slot][1]),
                            &removed) == JR_OK && removed);
    }
    CHECK(dd->len == 1);
    CHECK(dd->index[slot] == 0);
    CHECK(dd->index[((size_t)slot + 1u) & 3u] == J_INDEX_EMPTY);
    {
        JValue out = j_value_float(-1.0);
        bool found = false;
        CHECK(j_dict_get(s, d, j_value_float((double)picks[slot][2]), &out,
                         &found) == JR_OK && found);
        CHECK(out.as.f == 2.0);
    }

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* D1: randomized insert/update/remove/lookup model over String keys
 * (cached j_string_hash + content equality), checked against a dense
 * insertion-order reference model including periodic key order. */
static void test_dict_string_key_model(void) {
    enum { KEY_COUNT = 20, MAX_ENTRIES = 20 };
    JState* s = new_test_state();
    size_t mark = j_root_mark(s);
    JValue dict = j_dict_new(s);
    JValue keys[KEY_COUNT];
    int model[MAX_ENTRIES];
    int mlen = 0;
    uint32_t rng = 0xC0FFEE11u;
    int i;

    CHECK(s != NULL);
    j_root_push(s, &dict);
    for (i = 0; i < KEY_COUNT; ++i) {
        char buf[24];
        snprintf(buf, sizeof buf, "skey-%d", i);
        keys[i] = make_string(s, buf, strlen(buf));
        j_root_push(s, &keys[i]);
    }
    for (i = 0; i < 6000; ++i) {
        unsigned action;
        int k;
        int at = -1;
        int j;
        rng = rng * 1664525u + 1013904223u;
        action = (rng >> 24) % 3u;
        k = (int)((rng >> 8) % (uint32_t)KEY_COUNT);
        for (j = 0; j < mlen; ++j) {
            if (model[j] == k) {
                at = j;
                break;
            }
        }
        if (action == 0) {
            bool inserted = false;
            CHECK(j_dict_put(s, dict, keys[k], j_value_int(k + 1),
                              &inserted) == JR_OK);
            if (at >= 0) {
                CHECK(!inserted);
            } else {
                CHECK(inserted);
                CHECK(mlen < MAX_ENTRIES);
                model[mlen++] = k;
            }
        } else if (action == 1) {
            bool removed = false;
            CHECK(j_dict_remove(s, dict, keys[k], &removed) == JR_OK);
            if (at >= 0) {
                CHECK(removed);
                for (j = at; j < mlen - 1; ++j) {
                    model[j] = model[j + 1];
                }
                mlen--;
            } else {
                CHECK(!removed);
            }
        } else {
            JValue out = j_value_null();
            bool found = false;
            CHECK(j_dict_get(s, dict, keys[k], &out, &found) == JR_OK);
            CHECK(found == (at >= 0));
            if (found) {
                CHECK(out.tag == JV_INT && out.as.i == (int64_t)k + 1);
            }
        }
        CHECK(j_dict_len(s, dict) == (size_t)mlen);
        if ((i % 101) == 0) {
            JValue ks = j_dict_keys(s, dict);
            JArray* ka = (JArray*)ks.as.ptr;
            CHECK(ka->len == (size_t)mlen);
            for (j = 0; j < mlen; ++j) {
                CHECK(j_string_equal(s, ka->items[j], keys[model[j]]));
            }
        }
    }

    j_root_restore(s, mark);
    j_rt_free(s);
}

int main(void) {
    test_value_equal_matrix();
    test_value_hash_contract();

    test_array_basics();
    test_array_pop_clears_slot_gc();
    test_array_clone();
    test_array_stress();

    test_tuple_basics();
    test_tuple_gc_stress();

    test_dict_put_get_order();
    test_dict_remove_order();
    test_dict_growth_threshold();
    test_dict_collision_probe();
    test_dict_delete_chain_colliders();
    test_dict_string_key_model();
    test_dict_key_semantics();
    test_dict_unhashable();
    test_dict_random_model();

    test_set_basic();
    test_set_growth_threshold();
    test_set_collision_probe();
    test_set_key_semantics();
    test_set_unhashable();
    test_set_random_model();

    test_gc_family_survives_stress();
    test_gc_cleared_entries_not_marked();
    test_gc_cycle_and_rooted_cycle();
    test_gc_churn_5000();

    printf("all JValue hash / JArray / JTuple / JDict / JSet tests passed\n");
    return 0;
}
