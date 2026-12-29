/* Self-tests for RN-A JValue helpers and JString (plus GC integration). */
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

/* ------------------------------------------------------------------ */
/* JValue                                                              */
/* ------------------------------------------------------------------ */

static void test_value_layout_and_tags(void) {
    _Static_assert(sizeof(JValue) == 16, "JValue must be 16 bytes on x64");
    _Static_assert(JV_NULL == 0, "JV_NULL value");
    _Static_assert(JV_BOOL == 1, "JV_BOOL value");
    _Static_assert(JV_FLOAT == 2, "JV_FLOAT value");
    _Static_assert(JV_INT == 3, "JV_INT value");
    _Static_assert(JV_STRING == 4, "JV_STRING value");
    _Static_assert(JV_ARRAY == 5, "JV_ARRAY value");
    _Static_assert(JV_TUPLE == 6, "JV_TUPLE value");
    _Static_assert(JV_DICT == 7, "JV_DICT value");
    _Static_assert(JV_SET == 8, "JV_SET value");
    _Static_assert(JV_OBJECT == 9, "JV_OBJECT value");
    _Static_assert(JV_FUNCTION == 10, "JV_FUNCTION value");
    _Static_assert(JV_CALLABLE == 11, "JV_CALLABLE value");
    _Static_assert(JV_TASK == 12, "JV_TASK value");
    _Static_assert(JV_BIGINT == 13, "JV_BIGINT value");

    _Static_assert(JR_OK == 0, "JR_OK value");
    _Static_assert(JR_ERR_BAD_TAG == 1, "JR_ERR_BAD_TAG value");
    _Static_assert(JR_ERR_INVALID_UTF8 == 2, "JR_ERR_INVALID_UTF8 value");
    _Static_assert(JR_ERR_BAD_NUMBER == 3, "JR_ERR_BAD_NUMBER value");
    _Static_assert(JR_ERR_RANGE == 4, "JR_ERR_RANGE value");
}

static void test_value_constructors_and_accessors(void) {
    JValue n = j_value_null();
    CHECK(n.tag == JV_NULL);
    CHECK(n.as.ptr == NULL);
    CHECK(j_value_is_null(n));
    CHECK(!j_value_is_bool(n));
    CHECK(!j_value_is_float(n));
    CHECK(!j_value_is_bigint(n));
    CHECK(!j_value_is_string(n));
    CHECK(j_value_tag(n) == JV_NULL);

    JValue bt = j_value_bool(true);
    JValue bf = j_value_bool(false);
    CHECK(bt.tag == JV_BOOL && bt.as.b == true);
    CHECK(bf.tag == JV_BOOL && bf.as.b == false);
    CHECK(j_value_is_bool(bt) && j_value_is_bool(bf));
    CHECK(!j_value_is_null(bt) && !j_value_is_float(bt));
    CHECK(j_value_tag(bt) == JV_BOOL);

    bool out_bool = false;
    CHECK(j_value_as_bool(bt, &out_bool) == JR_OK && out_bool == true);
    out_bool = true;
    CHECK(j_value_as_bool(bf, &out_bool) == JR_OK && out_bool == false);

    JValue f = j_value_float(1.5);
    CHECK(f.tag == JV_FLOAT && f.as.f == 1.5);
    CHECK(j_value_is_float(f) && !j_value_is_bool(f));
    CHECK(j_value_tag(f) == JV_FLOAT);
    double out_float = 0.0;
    CHECK(j_value_as_float(f, &out_float) == JR_OK && out_float == 1.5);

    JValue z = j_value_float(0.0);
    out_float = 7.5;
    CHECK(j_value_as_float(z, &out_float) == JR_OK && out_float == 0.0);

    /* Cross-tag accessors must fail without touching *out. */
    bool sentinel_bool = true;
    CHECK(j_value_as_bool(n, &sentinel_bool) == JR_ERR_BAD_TAG);
    CHECK(sentinel_bool == true);
    CHECK(j_value_as_bool(f, &sentinel_bool) == JR_ERR_BAD_TAG);
    CHECK(sentinel_bool == true);

    double sentinel_float = 42.25;
    CHECK(j_value_as_float(n, &sentinel_float) == JR_ERR_BAD_TAG);
    CHECK(sentinel_float == 42.25);
    CHECK(j_value_as_float(bt, &sentinel_float) == JR_ERR_BAD_TAG);
    CHECK(sentinel_float == 42.25);
}

static void test_value_float_bits_roundtrip(void) {
    /* NaN must be stored and returned bit-for-bit (including the payload). */
    uint64_t nan_bits = UINT64_C(0x7FF8000000000123);
    double nan_value = 0.0;
    memcpy(&nan_value, &nan_bits, sizeof nan_value);
    JValue v = j_value_float(nan_value);
    double out = 0.0;
    CHECK(j_value_as_float(v, &out) == JR_OK);
    uint64_t out_bits = 0;
    memcpy(&out_bits, &out, sizeof out_bits);
    CHECK(out_bits == nan_bits);

    uint64_t inf_bits = UINT64_C(0x7FF0000000000000);
    double inf_value = 0.0;
    memcpy(&inf_value, &inf_bits, sizeof inf_value);
    JValue vi = j_value_float(inf_value);
    CHECK(j_value_as_float(vi, &out) == JR_OK);
    memcpy(&out_bits, &out, sizeof out_bits);
    CHECK(out_bits == inf_bits);

    uint64_t nzero_bits = UINT64_C(0x8000000000000000);
    double nzero = 0.0;
    memcpy(&nzero, &nzero_bits, sizeof nzero);
    JValue vn = j_value_float(nzero);
    CHECK(j_value_as_float(vn, &out) == JR_OK);
    memcpy(&out_bits, &out, sizeof out_bits);
    CHECK(out_bits == nzero_bits);

    /* +0.0 stays +0.0. */
    out_bits = 0xFFFFFFFFFFFFFFFFULL;
    CHECK(j_value_as_float(j_value_float(0.0), &out) == JR_OK);
    memcpy(&out_bits, &out, sizeof out_bits);
    CHECK(out_bits == 0);
}

static void test_value_constructors_do_not_allocate(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t before = j_gc_object_count(s);

    JValue n = j_value_null();
    JValue b = j_value_bool(true);
    JValue f = j_value_float(-2.5);
    bool ob = false;
    double of = 0.0;
    CHECK(j_value_as_bool(b, &ob) == JR_OK && ob == true);
    CHECK(j_value_as_float(f, &of) == JR_OK && of == -2.5);
    CHECK(j_value_is_null(n));

    CHECK(j_gc_object_count(s) == before);
    j_rt_free(s);
}

/* ------------------------------------------------------------------ */
/* JString                                                             */
/* ------------------------------------------------------------------ */

static const unsigned char U8_E_ACUTE[] = { 0xC3, 0xA9 };
static const unsigned char U8_EURO[] = { 0xE2, 0x82, 0xAC };
static const unsigned char U8_GRIN[] = { 0xF0, 0x9F, 0x98, 0x80 };
static const unsigned char U8_MAX[] = { 0xF4, 0x8F, 0xBF, 0xBF };
static const unsigned char U8_MIXED[] = {
    'A', 0xC3, 0xA9, 0xE2, 0x82, 0xAC, 0xF0, 0x9F, 0x98, 0x80
};
static const unsigned char U8_EMBEDDED_NUL[] = { 'a', 0x00, 'b' };

static JValue new_string(JState* s, const void* bytes, size_t len) {
    JValue out = j_value_float(9.5);
    JResult r = j_string_new(s, (const char*)bytes, len, &out);
    CHECK(r == JR_OK);
    CHECK(out.tag == JV_STRING);
    return out;
}

static void check_string(JState* s, JValue v, const void* bytes, size_t len,
                         size_t codepoints) {
    CHECK(v.tag == JV_STRING);
    CHECK(j_value_tag(v) == JV_STRING);
    CHECK(j_value_is_string(v));
    CHECK(!j_value_is_bigint(v));
    CHECK(!j_value_is_bool(v));
    const JString* str = (const JString*)v.as.ptr;
    CHECK(str != NULL);
    CHECK(str->header.kind == OBJ_STRING);
    CHECK(j_string_len(s, v) == len);
    CHECK(j_string_codepoint_count(s, v) == codepoints);
    const char* data = j_string_data(s, v);
    if (len > 0) {
        CHECK(data != NULL);
        CHECK(memcmp(data, bytes, len) == 0);
    }
    if (len == 0) {
        /* An empty string is not allowed to pretend to have bytes. */
        CHECK(j_string_len(s, v) == 0);
    }
}

static void test_string_valid_utf8(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    static const unsigned char ascii_del[] = { 0x7F };
    static const unsigned char u8_0080[] = { 0xC2, 0x80 };
    static const unsigned char u8_07FF[] = { 0xDF, 0xBF };
    static const unsigned char u8_0800[] = { 0xE0, 0xA0, 0x80 };
    static const unsigned char u8_D7FF[] = { 0xED, 0x9F, 0xBF };
    static const unsigned char u8_E000[] = { 0xEE, 0x80, 0x80 };
    static const unsigned char u8_FFFF[] = { 0xEF, 0xBF, 0xBF };
    static const unsigned char u8_10000[] = { 0xF0, 0x90, 0x80, 0x80 };
    static const unsigned char empty[] = { 0 };

    struct ValidCase {
        const unsigned char* bytes;
        size_t len;
        size_t codepoints;
    };
    static const struct ValidCase cases[] = {
        { empty, 0, 0 },
        { (const unsigned char*)"hello", 5, 5 },
        { ascii_del, 1, 1 },
        { u8_0080, 2, 1 },
        { U8_E_ACUTE, 2, 1 },
        { u8_07FF, 2, 1 },
        { u8_0800, 3, 1 },
        { U8_EURO, 3, 1 },
        { u8_D7FF, 3, 1 },
        { u8_E000, 3, 1 },
        { u8_FFFF, 3, 1 },
        { u8_10000, 4, 1 },
        { U8_GRIN, 4, 1 },
        { U8_MAX, 4, 1 },
        { U8_MIXED, sizeof U8_MIXED, 4 },
        { U8_EMBEDDED_NUL, sizeof U8_EMBEDDED_NUL, 3 },
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        JValue v = new_string(s, cases[i].bytes, cases[i].len);
        check_string(s, v, cases[i].bytes, cases[i].len, cases[i].codepoints);
    }

    /* NULL bytes is allowed only for the empty string. */
    JValue empty_v = new_string(s, NULL, 0);
    check_string(s, empty_v, NULL, 0, 0);

    /* Input buffers are copied: scribbling over the caller's buffer and
     * collecting while the value is rooted must not change the string. */
    size_t mark = j_root_mark(s);
    char local[16];
    memcpy(local, "hello", 5);
    JValue held = new_string(s, local, 5);
    j_root_push(s, &held);
    memset(local, 'X', sizeof local);
    j_gc_collect(s);
    CHECK(j_string_len(s, held) == 5);
    CHECK(memcmp(j_string_data(s, held), "hello", 5) == 0);
    CHECK(j_string_codepoint_count(s, held) == 5);

    /* Also keep the scratch buffer from interfering with the embedded-NUL
     * case: construct from a stack buffer and then poison it. */
    unsigned char nul_buf[] = { 'a', 0x00, 'b' };
    JValue nul_held = new_string(s, nul_buf, sizeof nul_buf);
    j_root_push(s, &nul_held);
    memset(nul_buf, 0xEE, sizeof nul_buf);
    j_gc_collect(s);
    CHECK(j_string_len(s, nul_held) == 3);
    CHECK(memcmp(j_string_data(s, nul_held), U8_EMBEDDED_NUL, 3) == 0);
    CHECK(j_string_codepoint_count(s, nul_held) == 3);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_string_equal_and_cmp(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    static const unsigned char u8_0080[] = { 0xC2, 0x80 };
    static const unsigned char u8_00BF[] = { 0xC2, 0xBF };
    static const unsigned char u8_07FF[] = { 0xDF, 0xBF };
    static const unsigned char u8_0800[] = { 0xE0, 0xA0, 0x80 };
    static const unsigned char u8_D7FF[] = { 0xED, 0x9F, 0xBF };
    static const unsigned char u8_E000[] = { 0xEE, 0x80, 0x80 };
    static const unsigned char u8_FFFF[] = { 0xEF, 0xBF, 0xBF };
    static const unsigned char u8_10000[] = { 0xF0, 0x90, 0x80, 0x80 };
    static const unsigned char u8_10FFFF[] = { 0xF4, 0x8F, 0xBF, 0xBF };
    static const unsigned char nul_a_b[] = { 'a', 0x00, 'b' };
    static const unsigned char nul_a_c[] = { 'a', 0x00, 'c' };
    static const unsigned char nul_a[] = { 'a', 0x00 };

    JValue abc = new_string(s, "abc", 3);
    JValue abc2 = new_string(s, "abc", 3);
    JValue abcd = new_string(s, "abcd", 4);
    JValue ab = new_string(s, "ab", 2);
    JValue a = new_string(s, "a", 1);
    JValue empty1 = new_string(s, NULL, 0);
    JValue empty2 = new_string(s, "", 0);
    JValue del = new_string(s, "\x7F", 1);
    JValue eacute = new_string(s, U8_E_ACUTE, sizeof U8_E_ACUTE);

    CHECK(j_string_equal(s, abc, abc));
    CHECK(j_string_equal(s, abc, abc2));
    CHECK(!j_string_equal(s, abc, abcd));
    CHECK(!j_string_equal(s, abc, ab));
    CHECK(j_string_equal(s, empty1, empty2));
    CHECK(!j_string_equal(s, empty1, a));
    CHECK(j_string_cmp(s, abc, abc2) == 0);
    CHECK(j_string_cmp(s, abc, abc) == 0);
    CHECK(j_string_cmp(s, abc, abcd) == -1);
    CHECK(j_string_cmp(s, abcd, abc) == 1);
    CHECK(j_string_cmp(s, a, ab) == -1);
    CHECK(j_string_cmp(s, ab, a) == 1);
    CHECK(j_string_cmp(s, ab, abc) == -1);
    CHECK(j_string_cmp(s, abc, ab) == 1);
    CHECK(j_string_cmp(s, empty1, empty2) == 0);
    CHECK(j_string_cmp(s, empty1, a) == -1);
    CHECK(j_string_cmp(s, a, empty1) == 1);

    /* Byte order is unsigned: 'A' (0x41) < 0xC3 and 0x7F < 0xC2. */
    CHECK(j_string_cmp(s, a, eacute) == -1);
    CHECK(j_string_cmp(s, eacute, a) == 1);
    CHECK(j_string_cmp(s, del, eacute) == -1);
    CHECK(j_string_cmp(s, del, new_string(s, u8_0080, 2)) == -1);

    /* High bytes are compared as unsigned values. */
    JValue bf = new_string(s, "b", 1);
    CHECK(j_string_cmp(s, a, bf) == -1);
    CHECK(j_string_cmp(s, bf, a) == 1);

    /* Embedded NUL bytes participate in comparison; a proper prefix is
     * smaller even when the difference is a NUL. */
    JValue nab = new_string(s, nul_a_b, sizeof nul_a_b);
    JValue nac = new_string(s, nul_a_c, sizeof nul_a_c);
    JValue na = new_string(s, nul_a, sizeof nul_a);
    CHECK(j_string_cmp(s, nab, nac) == -1);
    CHECK(j_string_cmp(s, nac, nab) == 1);
    CHECK(j_string_cmp(s, na, nab) == -1);
    CHECK(j_string_cmp(s, nab, na) == 1);
    CHECK(!j_string_equal(s, nab, nac));
    CHECK(j_string_equal(s, na, new_string(s, nul_a, sizeof nul_a)));

    /* Boundary code points are distinct and ordered by their UTF-8 bytes. */
    struct OrderCase {
        const unsigned char* lo;
        size_t lo_len;
        const unsigned char* hi;
        size_t hi_len;
    };
    static const struct OrderCase order[] = {
        { u8_0080, 2, u8_00BF, 2 },
        { u8_00BF, 2, u8_07FF, 2 },
        { u8_07FF, 2, u8_0800, 3 },
        { u8_0800, 3, u8_D7FF, 3 },
        { u8_D7FF, 3, u8_E000, 3 },
        { u8_E000, 3, u8_FFFF, 3 },
        { u8_FFFF, 3, u8_10000, 4 },
        { u8_10000, 4, u8_10FFFF, 4 },
    };
    for (size_t i = 0; i < sizeof order / sizeof order[0]; ++i) {
        JValue lo = new_string(s, order[i].lo, order[i].lo_len);
        JValue hi = new_string(s, order[i].hi, order[i].hi_len);
        CHECK(j_string_cmp(s, lo, hi) == -1);
        CHECK(j_string_cmp(s, hi, lo) == 1);
        CHECK(!j_string_equal(s, lo, hi));
        CHECK(j_string_equal(s, lo, new_string(s, order[i].lo, order[i].lo_len)));
    }

    j_rt_free(s);
}

static void test_string_concat(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue foo = new_string(s, "foo", 3);
    j_root_push(s, &foo);
    JValue bar = new_string(s, "bar", 3);
    j_root_push(s, &bar);
    JValue foobar = j_string_concat(s, foo, bar);
    j_root_push(s, &foobar);

    check_string(s, foobar, "foobar", 6, 6);
    CHECK(foobar.as.ptr != foo.as.ptr);
    CHECK(foobar.as.ptr != bar.as.ptr);
    /* Operands are unchanged. */
    check_string(s, foo, "foo", 3, 3);
    check_string(s, bar, "bar", 3, 3);

    /* Empty strings on either side. */
    JValue empty = new_string(s, NULL, 0);
    j_root_push(s, &empty);
    JValue e_foo = j_string_concat(s, empty, foo);
    j_root_push(s, &e_foo);
    check_string(s, e_foo, "foo", 3, 3);
    JValue foo_e = j_string_concat(s, foo, empty);
    j_root_push(s, &foo_e);
    check_string(s, foo_e, "foo", 3, 3);
    JValue e_e = j_string_concat(s, empty, empty);
    j_root_push(s, &e_e);
    CHECK(j_string_len(s, e_e) == 0);
    CHECK(j_string_codepoint_count(s, e_e) == 0);

    /* Embedded NUL bytes survive concatenation. */
    static const unsigned char left[] = { 'a', 0x00, 'b' };
    static const unsigned char right[] = { 0x00, 'c' };
    static const unsigned char joined[] = { 'a', 0x00, 'b', 0x00, 'c' };
    JValue l = new_string(s, left, sizeof left);
    j_root_push(s, &l);
    JValue r = new_string(s, right, sizeof right);
    j_root_push(s, &r);
    JValue lr = j_string_concat(s, l, r);
    j_root_push(s, &lr);
    check_string(s, lr, joined, sizeof joined, 5);
    check_string(s, l, left, sizeof left, 3);
    check_string(s, r, right, sizeof right, 2);

    /* Multi-byte sequences stay intact. */
    JValue grin = new_string(s, U8_GRIN, sizeof U8_GRIN);
    j_root_push(s, &grin);
    JValue combined = j_string_concat(s, foo, grin);
    j_root_push(s, &combined);
    static const unsigned char foo_grin[] = { 'f', 'o', 'o', 0xF0, 0x9F, 0x98, 0x80 };
    check_string(s, combined, foo_grin, sizeof foo_grin, 4);
    JValue euro = new_string(s, U8_EURO, sizeof U8_EURO);
    j_root_push(s, &euro);
    JValue eacute = new_string(s, U8_E_ACUTE, sizeof U8_E_ACUTE);
    j_root_push(s, &eacute);
    JValue all = j_string_concat(s, euro, eacute);
    j_root_push(s, &all);
    static const unsigned char euro_eacute[] = { 0xE2, 0x82, 0xAC, 0xC3, 0xA9 };
    check_string(s, all, euro_eacute, sizeof euro_eacute, 2);

    /* Force a collection while every value above is rooted. */
    j_gc_collect(s);
    check_string(s, foobar, "foobar", 6, 6);
    check_string(s, lr, joined, sizeof joined, 5);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_string_invalid_utf8(void) {
    /* Every entry is an invalid UTF-8 sequence that must be rejected without
     * creating an object or touching *out. */
    static const unsigned char inv_surrogate_d800[] = { 0xED, 0xA0, 0x80 };
    static const unsigned char inv_surrogate_dfff[] = { 0xED, 0xBF, 0xBF };
    static const unsigned char inv_c0_80[] = { 0xC0, 0x80 };
    static const unsigned char inv_c1_bf[] = { 0xC1, 0xBF };
    static const unsigned char inv_c0_af[] = { 0xC0, 0xAF };
    static const unsigned char inv_e0_8080[] = { 0xE0, 0x80, 0x80 };
    static const unsigned char inv_e0_9fbf[] = { 0xE0, 0x9F, 0xBF };
    static const unsigned char inv_f0_808080[] = { 0xF0, 0x80, 0x80, 0x80 };
    static const unsigned char inv_f0_8fbfbf[] = { 0xF0, 0x8F, 0xBF, 0xBF };
    static const unsigned char inv_trunc_c3[] = { 0xC3 };
    static const unsigned char inv_trunc_e2_82[] = { 0xE2, 0x82 };
    static const unsigned char inv_trunc_f0_9f98[] = { 0xF0, 0x9F, 0x98 };
    static const unsigned char inv_f8[] = { 0xF8, 0x88, 0x80, 0x80, 0x80 };
    static const unsigned char inv_fc[] = { 0xFC, 0x84, 0x80, 0x80, 0x80, 0x80 };
    static const unsigned char inv_fe[] = { 0xFE };
    static const unsigned char inv_ff[] = { 0xFF };
    static const unsigned char inv_f5[] = { 0xF5, 0x80, 0x80, 0x80 };
    static const unsigned char inv_f4_90[] = { 0xF4, 0x90, 0x80, 0x80 };
    static const unsigned char inv_lone_80[] = { 0x80 };
    static const unsigned char inv_lone_bf[] = { 0xBF };
    static const unsigned char inv_c2_41[] = { 0xC2, 0x41 };
    static const unsigned char inv_e2_28a1[] = { 0xE2, 0x28, 0xA1 };
    static const unsigned char inv_f0_90_28[] = { 0xF0, 0x90, 0x28, 0xBC };
    static const unsigned char inv_a_ff[] = { 'a', 0xFF };
    static const unsigned char inv_trailing_80[] = { 0xE2, 0x82, 0xAC, 0x80 };
    static const unsigned char inv_surrogate_then_ascii[] = { 0xED, 0xA0, 0x80, 'x' };
    static const unsigned char inv_modern_5byte[] = { 0xF8, 0x88, 0x80, 0x80, 0x80 };

    struct InvalidCase {
        const unsigned char* bytes;
        size_t len;
    };
    static const struct InvalidCase cases[] = {
        { inv_surrogate_d800, sizeof inv_surrogate_d800 },
        { inv_surrogate_dfff, sizeof inv_surrogate_dfff },
        { inv_c0_80, sizeof inv_c0_80 },
        { inv_c1_bf, sizeof inv_c1_bf },
        { inv_c0_af, sizeof inv_c0_af },
        { inv_e0_8080, sizeof inv_e0_8080 },
        { inv_e0_9fbf, sizeof inv_e0_9fbf },
        { inv_f0_808080, sizeof inv_f0_808080 },
        { inv_f0_8fbfbf, sizeof inv_f0_8fbfbf },
        { inv_trunc_c3, sizeof inv_trunc_c3 },
        { inv_trunc_e2_82, sizeof inv_trunc_e2_82 },
        { inv_trunc_f0_9f98, sizeof inv_trunc_f0_9f98 },
        { inv_f8, sizeof inv_f8 },
        { inv_fc, sizeof inv_fc },
        { inv_fe, sizeof inv_fe },
        { inv_ff, sizeof inv_ff },
        { inv_f5, sizeof inv_f5 },
        { inv_f4_90, sizeof inv_f4_90 },
        { inv_lone_80, sizeof inv_lone_80 },
        { inv_lone_bf, sizeof inv_lone_bf },
        { inv_c2_41, sizeof inv_c2_41 },
        { inv_e2_28a1, sizeof inv_e2_28a1 },
        { inv_f0_90_28, sizeof inv_f0_90_28 },
        { inv_a_ff, sizeof inv_a_ff },
        { inv_trailing_80, sizeof inv_trailing_80 },
        { inv_surrogate_then_ascii, sizeof inv_surrogate_then_ascii },
        { inv_modern_5byte, sizeof inv_modern_5byte },
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        JState* s = j_rt_new();
        CHECK(s != NULL);

        /* With no objects yet the count must stay zero. */
        JValue out = j_value_float(3.25);
        JResult r = j_string_new(s, (const char*)cases[i].bytes,
                                 cases[i].len, &out);
        CHECK(r == JR_ERR_INVALID_UTF8);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        CHECK(out.tag == JV_FLOAT && out.as.f == 3.25);

        /* With an existing object the count must not grow. */
        JValue kept = new_string(s, "keep", 4);
        size_t before = j_gc_object_count(s);
        CHECK(before == 1);
        out = j_value_float(1.5);
        r = j_string_new(s, (const char*)cases[i].bytes, cases[i].len, &out);
        CHECK(r == JR_ERR_INVALID_UTF8);
        CHECK(j_gc_object_count(s) == before);
        CHECK(out.tag == JV_FLOAT && out.as.f == 1.5);
        CHECK(j_string_len(s, kept) == 4);

        j_rt_free(s);
    }

    /* A valid prefix followed by an invalid byte is rejected as a whole. */
    JState* s = j_rt_new();
    CHECK(s != NULL);
    static const unsigned char good_then_bad[] = { 'o', 'k', 0xC3, 0x28 };
    JValue out = j_value_bool(true);
    CHECK(j_string_new(s, (const char*)good_then_bad, sizeof good_then_bad,
                       &out) == JR_ERR_INVALID_UTF8);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_string_gc_stress_and_sweep(void) {
    /* Rooted strings survive stress collections; unrooted values are swept. */
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_stress(s, true);
    size_t mark = j_root_mark(s);

    JValue hello = new_string(s, "hello", 5);
    j_root_push(s, &hello);
    JValue accent = new_string(s, U8_E_ACUTE, sizeof U8_E_ACUTE);
    j_root_push(s, &accent);
    JValue result = j_value_null();
    j_root_push(s, &result);

    for (int i = 0; i < 2000; ++i) {
        result = j_string_concat(s, hello, accent);
        CHECK(j_string_len(s, result) == 7);
        CHECK(j_string_codepoint_count(s, result) == 6);
        CHECK(memcmp(j_string_data(s, result), "hello\xC3\xA9", 7) == 0);
    }
    CHECK(j_gc_object_count(s) >= 3);
    j_gc_collect(s);
    /* hello, accent, and the last result are rooted; everything else is gone. */
    CHECK(j_gc_object_count(s) == 3);
    check_string(s, result, "hello\xC3\xA9", 7, 6);
    check_string(s, hello, "hello", 5, 5);
    check_string(s, accent, U8_E_ACUTE, sizeof U8_E_ACUTE, 1);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    /* Unrooted results are reclaimed on the next stress allocation. */
    for (int i = 0; i < 2000; ++i) {
        JValue tmp = new_string(s, U8_MIXED, sizeof U8_MIXED);
        CHECK(j_string_len(s, tmp) == sizeof U8_MIXED);
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);

    /* Sweep without stress: rooted survives, then unrooted is destroyed. */
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    size_t mark2 = j_root_mark(s2);
    JValue v = new_string(s2, "sweep me", 8);
    j_root_push(s2, &v);
    j_gc_collect(s2);
    CHECK(j_gc_object_count(s2) == 1);
    check_string(s2, v, "sweep me", 8, 8);
    j_root_restore(s2, mark2);
    j_gc_collect(s2);
    CHECK(j_gc_object_count(s2) == jadeer_v3_interned_count(s2));
    j_rt_free(s2);

    /* j_rt_free must destroy live string objects (freeing their data). */
    JState* s3 = j_rt_new();
    CHECK(s3 != NULL);
    j_gc_set_stress(s3, true);
    for (int i = 0; i < 2000; ++i) {
        JValue tmp = new_string(s3, U8_MIXED, sizeof U8_MIXED);
        CHECK(j_string_len(s3, tmp) == sizeof U8_MIXED);
    }
    j_rt_free(s3);
}

static void test_string_array_child_marked(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue outer = j_array_new(s);
    j_root_push(s, &outer);
    JValue child = new_string(s, "child", 5);

    j_array_push(s, outer, child);
    CHECK(j_array_len(s, outer) == 1);
    CHECK(j_gc_object_count(s) == 2);

    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 2);
    JValue got = j_array_get(s, outer, 0);
    CHECK(got.tag == JV_STRING);
    CHECK(j_string_len(s, got) == 5);
    CHECK(memcmp(j_string_data(s, got), "child", 5) == 0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

int main(void) {
    test_value_layout_and_tags();
    test_value_constructors_and_accessors();
    test_value_float_bits_roundtrip();
    test_value_constructors_do_not_allocate();

    test_string_valid_utf8();
    test_string_equal_and_cmp();
    test_string_concat();
    test_string_invalid_utf8();
    test_string_gc_stress_and_sweep();
    test_string_array_child_marked();

    printf("all JValue/JString tests passed\n");
    return 0;
}
