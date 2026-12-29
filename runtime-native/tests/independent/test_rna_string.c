/* Independent verification: JString UTF-8 (contract RN-A-P-11..13,
 * RN-A-N-03, RN-A-P-GC2, RN-A-N-04 comment). Public API only. */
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

static JValue str_ok(JState* s, const char* bytes, size_t len) {
    JValue v;
    size_t before = j_gc_object_count(s);
    JResult r_dbg = j_string_new(s, bytes, len, &v);
    if (r_dbg != JR_OK) {
        fprintf(stderr, "str_ok failed: r=%d before=%zu len=%zu first=%02X\n",
                (int)r_dbg, before, len,
                bytes ? (unsigned char)bytes[0] : 0u);
        exit(2);
    }
    CHECK(r_dbg == JR_OK);
    if (j_gc_object_count(s) != before + 1) {
        fprintf(stderr, "count mismatch: before=%zu after=%zu len=%zu first=%02X\n",
                before, j_gc_object_count(s), len,
                bytes ? (unsigned char)bytes[0] : 0u);
        exit(2);
    }
    CHECK_C(j_value_is_string(v));
    CHECK_C(j_string_len(s, v) == len);
    g_checks++;
    return v;
}

static void check_data(JState* s, JValue v, const char* bytes, size_t len) {
    CHECK_C(j_string_len(s, v) == len);
    CHECK_C(memcmp(j_string_data(s, v), bytes, len) == 0);
    g_checks++;
}

/* RN-A-P-11: valid UTF-8 forms, byte vs codepoint lengths, embedded NUL. */
static void test_valid_utf8(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* ASCII. */
    JValue a = str_ok(s, "hello", 5);
    j_root_push(s, &a);
    check_data(s, a, "hello", 5);
    CHECK_C(j_string_codepoint_count(s, a) == 5);

    /* Empty string: bytes == NULL only when len == 0. */
    JValue e;
    CHECK_C(j_string_new(s, NULL, 0, &e) == JR_OK);
    j_root_push(s, &e);
    CHECK_C(j_string_len(s, e) == 0);
    CHECK_C(j_string_codepoint_count(s, e) == 0);
    JValue e2 = str_ok(s, "", 0);
    j_root_push(s, &e2);
    CHECK_C(j_string_equal(s, e, e2));

    /* 2-byte: U+00E9 (C3 A9). */
    static const char two[] = "\xC3\xA9";
    JValue t2 = str_ok(s, two, 2);
    j_root_push(s, &t2);
    CHECK_C(j_string_codepoint_count(s, t2) == 1);

    /* 3-byte: U+4E2D (E4 B8 AD). */
    static const char three[] = "\xE4\xB8\xAD";
    JValue t3 = str_ok(s, three, 3);
    j_root_push(s, &t3);
    CHECK_C(j_string_codepoint_count(s, t3) == 1);

    /* 4-byte: U+10FFFF (F4 8F BF BF). */
    static const char four[] = "\xF4\x8F\xBF\xBF";
    JValue t4 = str_ok(s, four, 4);
    j_root_push(s, &t4);
    CHECK_C(j_string_codepoint_count(s, t4) == 1);

    /* Boundary code points U+0000 (embedded NUL), U+007F, U+0080, U+07FF,
     * U+0800, U+FFFF, U+10000, U+D7FF, U+E000. */
    static const char edges[] =
        "\x00"                 /* U+0000 embedded NUL is legal        */
        "\x7F"                 /* U+007F  1-byte max                  */
        "\xC2\x80"             /* U+0080  2-byte min                  */
        "\xDF\xBF"             /* U+07FF  2-byte max                  */
        "\xE0\xA0\x80"         /* U+0800  3-byte min                  */
        "\xEF\xBF\xBF"         /* U+FFFF  3-byte max (non-surrogate)  */
        "\xED\x9F\xBF"         /* U+D7FF  last before surrogates      */
        "\xEE\x80\x80"         /* U+E000  first after surrogates      */
        "\xF0\x90\x80\x80";    /* U+10000 4-byte min                  */
    static const size_t edges_cp = 9;
    JValue ed = str_ok(s, edges, sizeof edges - 1);
    j_root_push(s, &ed);
    CHECK_C(j_string_len(s, ed) == sizeof edges - 1);
    CHECK_C(j_string_codepoint_count(s, ed) == edges_cp);
    check_data(s, ed, edges, sizeof edges - 1);
    /* data must be readable without a NUL terminator promise. */
    CHECK_C(j_string_data(s, ed) != NULL);

    /* Mixed ASCII + multibyte count: "a" + 茅 + 涓?+ U+10FFFF = 4 code points,
     * 1+2+3+4 = 10 bytes. */
    static const char mixed[] = "a\xC3\xA9\xE4\xB8\xAD\xF4\x8F\xBF\xBF";
    JValue m = str_ok(s, mixed, sizeof mixed - 1);
    j_root_push(s, &m);
    CHECK_C(j_string_len(s, m) == 10);
    CHECK_C(j_string_codepoint_count(s, m) == 4);

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-A-N-03: every invalid UTF-8 class rejected with no side effects. */
static void test_invalid_utf8(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    static const struct { const char* bytes; size_t len; const char* why; } bad[] = {
        { "\xC0\x80", 2, "overlong 2-byte encoding of U+0000" },
        { "\xC1\xBF", 2, "overlong (C1 leading byte)" },
        { "\xE0\x80\x80", 3, "overlong 3-byte encoding" },
        { "\xED\xA0\x80", 3, "surrogate U+D800" },
        { "\xED\xBF\xBF", 3, "surrogate U+DFFF" },
        { "\xF0\x8F\xBF\xBF", 4, "overlong 4-byte encoding" },
        { "\xF5\x80\x80\x80", 4, "F5 leading byte (above U+10FFFF)" },
        { "\xF8\x80\x80\x80\x80", 5, "F8 leading byte" },
        { "\xFE", 1, "FE leading byte" },
        { "\xFF", 1, "FF leading byte" },
        { "\x80", 1, "lone continuation byte" },
        { "\xBF", 1, "lone continuation byte" },
        { "\xE2\x82", 2, "truncated 3-byte sequence" },
        { "\xF0\x9F\x98", 3, "truncated 4-byte sequence" },
        { "\xC3", 1, "truncated 2-byte sequence" },
        { "\xC3\x28", 2, "invalid continuation byte" },
        { "\xE4\xB8\x28", 3, "invalid continuation byte" },
        { "\xF4\x90\x80\x80", 4, "U+110000 (above U+10FFFF)" },
    };

    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        JValue out;
        size_t before = j_gc_object_count(s);
        out.as.ptr = (void*)&before;             /* sentinel */
        void* sent = out.as.ptr;
        JResult r = j_string_new(s, bad[i].bytes, bad[i].len, &out);
        CHECK_C(r == JR_ERR_INVALID_UTF8);
        CHECK_C(out.as.ptr == sent);             /* *out not written */
        CHECK_C(j_gc_object_count(s) == before); /* no GC object created */
    }

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-A-P-12: byte equality and unsigned byte lexicographic order. */
static void test_equal_cmp(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue a = str_ok(s, "abc", 3);
    JValue b = str_ok(s, "abc", 3);
    JValue c = str_ok(s, "abcd", 4);
    JValue d = str_ok(s, "abd", 3);
    j_root_push(s, &a);
    j_root_push(s, &b);
    j_root_push(s, &c);
    j_root_push(s, &d);

    CHECK_C(j_string_equal(s, a, b));
    CHECK_C(!j_string_equal(s, a, c));
    CHECK_C(j_string_cmp(s, a, b) == 0);
    CHECK_C(j_string_cmp(s, a, c) == -1);            /* prefix < longer */
    CHECK_C(j_string_cmp(s, c, a) == 1);
    CHECK_C(j_string_cmp(s, a, d) == -1);            /* 'c' < 'd' */
    CHECK_C(j_string_cmp(s, d, a) == 1);

    /* Unsigned byte order with high bytes: only valid UTF-8 can be
     * constructed, so use sequences whose leading bytes are 0x80..0xFF.
     * 0xC2 > 0x7F unsigned (signed char compare would invert this). */
    JValue hi = str_ok(s, "\xC2\x80", 2);            /* U+0080 */
    JValue lo = str_ok(s, "\x7F", 1);
    JValue hi2 = str_ok(s, "\xDF\xBF", 2);           /* U+07FF */
    j_root_push(s, &hi);
    j_root_push(s, &lo);
    j_root_push(s, &hi2);
    CHECK_C(j_string_cmp(s, hi, lo) == 1);
    CHECK_C(j_string_cmp(s, lo, hi) == -1);
    CHECK_C(j_string_cmp(s, hi, hi2) == -1);
    /* Trailing continuation bytes compare unsigned: 0xBF > 0x80. */
    JValue ca = str_ok(s, "\xC3\x80", 2);            /* U+00C0 */
    JValue cb = str_ok(s, "\xC3\xBF", 2);            /* U+00FF */
    j_root_push(s, &ca);
    j_root_push(s, &cb);
    CHECK_C(j_string_cmp(s, ca, cb) == -1);
    CHECK_C(j_string_cmp(s, cb, ca) == 1);

    /* Empty string is a prefix of everything. */
    JValue e;
    CHECK_C(j_string_new(s, NULL, 0, &e) == JR_OK);
    j_root_push(s, &e);
    CHECK_C(j_string_cmp(s, e, a) == -1);
    CHECK_C(j_string_cmp(s, a, e) == 1);
    CHECK_C(j_string_equal(s, e, e));

    /* Equal byte content built from different buffers is equal (copy, no
     * pointer identity). */
    static const char buf1[] = "\xE4\xB8\xAD";
    char buf2[3];
    memcpy(buf2, buf1, 3);
    JValue s1 = str_ok(s, buf1, 3);
    JValue s2 = str_ok(s, buf2, 3);
    j_root_push(s, &s1);
    j_root_push(s, &s2);
    CHECK_C(j_string_equal(s, s1, s2));

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-A-P-13: concatenation creates a new object, operands unchanged,
 * embedded NUL preserved. */
static void test_concat(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue a = str_ok(s, "ab", 2);
    j_root_push(s, &a);
    JValue b = str_ok(s, "cd", 2);
    j_root_push(s, &b);
    JValue c = j_string_concat(s, a, b);
    j_root_push(s, &c);
    CHECK_C(j_value_is_string(c));
    CHECK_C(j_string_len(s, c) == 4);
    check_data(s, c, "abcd", 4);
    CHECK_C(c.as.ptr != a.as.ptr && c.as.ptr != b.as.ptr);

    /* Operands unchanged. */
    check_data(s, a, "ab", 2);
    check_data(s, b, "cd", 2);

    /* Embedded NUL preserved through concat. */
    static const char n1[] = "x\x00y";
    static const char n2[] = "\x00z";
    JValue p = str_ok(s, n1, 3);
    JValue q = str_ok(s, n2, 2);
    j_root_push(s, &p);
    j_root_push(s, &q);
    JValue pq = j_string_concat(s, p, q);
    j_root_push(s, &pq);
    static const char expected[] = "x\x00y\x00z";
    CHECK_C(j_string_len(s, pq) == 5);
    check_data(s, pq, expected, 5);
    CHECK_C(j_string_codepoint_count(s, pq) == 5);

    /* Concat with empty strings. */
    JValue e;
    CHECK_C(j_string_new(s, NULL, 0, &e) == JR_OK);
    j_root_push(s, &e);
    JValue ae = j_string_concat(s, a, e);
    JValue ea = j_string_concat(s, e, a);
    j_root_push(s, &ae);
    j_root_push(s, &ea);
    check_data(s, ae, "ab", 2);
    check_data(s, ea, "ab", 2);
    JValue ee = j_string_concat(s, e, e);
    j_root_push(s, &ee);
    CHECK_C(j_string_len(s, ee) == 0);

    /* Concat result equals manual concatenation, byte compare via cmp. */
    JValue ab2 = str_ok(s, "abcd", 4);
    j_root_push(s, &ab2);
    CHECK_C(j_string_equal(s, c, ab2));
    CHECK_C(j_string_cmp(s, c, ab2) == 0);

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-A-P-GC2: strings under stress collection; RN-A-N-04 documented. */
static void test_string_gc(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark0 = j_root_mark(s);
    j_gc_set_stress(s, true);

    static const char t1[] = "hello \xE4\xB8\xAD";
    static const char t2[] = "\xF4\x8F\xBF\xBF!";
    JValue a = str_ok(s, t1, sizeof t1 - 1);
    j_root_push(s, &a);
    JValue b = str_ok(s, t2, sizeof t2 - 1);
    j_root_push(s, &b);
    size_t mark_ab = j_root_mark(s);                 /* a and b stay rooted */

    /* concat allocates; stress collection may run while a and b are only
     * kept alive by their roots (contract 4.3: caller must root parameters). */
    JValue c = j_string_concat(s, a, b);
    j_root_push(s, &c);
    j_gc_collect(s);

    CHECK_C(j_string_len(s, c) == (sizeof t1 - 1) + (sizeof t2 - 1));
    CHECK_C(j_string_equal(s, a, a));
    CHECK_C(j_string_codepoint_count(s, c) == 9);    /* 7 + 2 */

    /* Unroot c only: a and b survive, c is swept. */
    j_root_restore(s, mark_ab);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == 2);
    check_data(s, a, t1, sizeof t1 - 1);
    check_data(s, b, t2, sizeof t2 - 1);

    /* Unroot everything. */
    j_root_restore(s, mark0);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);                                    /* data buffers destroyed */
}

/* RN-A-P-GC2 supplement: buffer-copy contract 鈥?source buffer out of scope,
 * string survives collections and repeated collects. */
static void test_string_buffer_copy(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue v;
    {
        char stack_buf[16];
        memcpy(stack_buf, "\xE6\xB5\x8B\xE8\xAF\x95", 6); /* "娴嬭瘯" */
        CHECK_C(j_string_new(s, stack_buf, 6, &v) == JR_OK);
    }                                                    /* buffer out of scope */
    j_root_push(s, &v);

    static const char expect[] = "\xE6\xB5\x8B\xE8\xAF\x95";
    j_gc_collect(s);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK_C(j_string_len(s, v) == 6);
    CHECK_C(j_string_codepoint_count(s, v) == 2);
    check_data(s, v, expect, 6);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* Mass churn: many strings created and dropped under stress collection. */
static void test_string_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    JValue seed = str_ok(s, "seed", 4);
    j_root_push(s, &seed);
    for (int i = 0; i < 5000; i++) {
        JValue t = j_string_concat(s, seed, seed);
        j_root_push(s, &t);
        CHECK_C(j_string_len(s, t) == 8);
        j_root_restore(s, mark);
        j_root_push(s, &seed);
    }
    j_gc_collect(s);                                 /* sweep last unrooted concat */
    CHECK_C(j_gc_object_count(s) == 1);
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
    test_valid_utf8();
    test_invalid_utf8();
    test_equal_cmp();
    test_concat();
    test_string_gc();
    test_string_buffer_copy();
    test_string_churn();
    printf("test_rna_string: %d checks passed\n", g_checks);
    return 0;
}
