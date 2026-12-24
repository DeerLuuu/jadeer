/* t5 String-method runtime tests (append-only): the 19 str.* host builtins
 * (split/trim/trim_start/trim_end/trim_chars/trim_start_chars/
 * trim_end_chars/strip_edges/contains/find/rfind/replace/to_upper/to_lower/
 * substr/left/right/repeat/join) against the frozen stdlib contract section
 * 5: scalar (code point) index units, the six ASCII whitespace bytes, the
 * 16 MiB amplification cap, BAD_TAG dynamic type errors and GC-stress
 * safety.  End-to-end language behaviour (lowering, defaults, diagnostics)
 * is covered by compiler/fixtures/str_methods_t5_* and str_methods_t5_check.ps1.
 *
 * These tests use only the public C API plus the internal helpers visible
 * through runtime_internal.h. */

#include "runtime_internal.h"
#include "host_builtins.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_fail = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_fail++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

static JValue bind_name(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

static JResult call_b(JState* s, const char* name, const JValue* args,
                      size_t argc, JValue* out) {
    JValue h = bind_name(s, name);
    return j_function_call(s, h, args, argc, out);
}

/* String from explicit bytes (may contain NUL); bytes must be valid UTF-8. */
static JValue str_bytes(JState* s, const char* bytes, size_t len) {
    JValue v = j_value_null();
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static JValue str_of(JState* s, const char* text) {
    return str_bytes(s, text, strlen(text));
}

static bool text_is(JState* s, JValue v, const char* want) {
    size_t wlen = strlen(want);
    return v.tag == JV_STRING && j_string_len(s, v) == wlen &&
           (wlen == 0 || memcmp(j_string_data(s, v), want, wlen) == 0);
}

/* Byte-exact comparison for payloads with embedded NUL / non-ASCII bytes
 * (text_is compares strlen(want) bytes and cannot express a NUL). */
static bool mem_is(JState* s, JValue v, const char* bytes, size_t len) {
    return v.tag == JV_STRING && j_string_len(s, v) == len &&
           (len == 0 || memcmp(j_string_data(s, v), bytes, len) == 0);
}

static bool int_is(JState* s, JValue v, int64_t want) {
    return j_value_is_int(v) && j_bigint_cmp(s, v, j_value_int(want)) == 0;
}

static bool bool_is(JValue v, bool want) {
    return v.tag == JV_BOOL && v.as.b == want;
}

/* UTF-8 byte strings for non-ASCII scalars (quoted per byte to stay
 * compiler-agnostic about char signedness). */
static const char k_nbsp[2] = {(char)0xC2, (char)0xA0};        /* U+00A0 */
static const char k_ideographic_space[3] = {(char)0xE3, (char)0x80,
                                            (char)0x80};       /* U+3000 */
static const char k_ellipsis[3] = {(char)0xE2, (char)0x80,
                                   (char)0xA6};                /* U+2026 */
static const char k_cjk[3] = {(char)0xE4, (char)0xBD, (char)0xA0}; /* 你 */
static const char k_emoji[4] = {(char)0xF0, (char)0x9F, (char)0x98,
                                (char)0x80};                     /* U+1F600 */
static const char k_combining[2] = {(char)0xCC, (char)0x81}; /* U+0301 */

static void test_split(void) {
    JState* s = j_rt_new();
    JValue a[2];
    JValue out;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    /* empty delimiter: one single-scalar String per scalar; "" -> [] */
    a[0] = str_of(s, "ab");
    a[1] = str_of(s, "");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 2);
    CHECK(text_is(s, j_array_get(s, out, 0), "a"));
    CHECK(text_is(s, j_array_get(s, out, 1), "b"));

    a[0] = str_bytes(s, "a\0b", 3);
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 3);
    CHECK(mem_is(s, j_array_get(s, out, 1), "\0", 1));
    CHECK(text_is(s, j_array_get(s, out, 2), "b"));

    {
        char crlf[2] = {'\r', '\n'};
        a[0] = str_bytes(s, crlf, 2);
        CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
        CHECK(j_array_len(s, out) == 2);
        CHECK(text_is(s, j_array_get(s, out, 0), "\r"));
        CHECK(text_is(s, j_array_get(s, out, 1), "\n"));
    }

    a[0] = str_of(s, "");
    a[1] = str_of(s, "");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0);

    /* non-empty delimiter: empty segments kept */
    a[0] = str_of(s, "a,,b");
    a[1] = str_of(s, ",");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 3);
    CHECK(text_is(s, j_array_get(s, out, 0), "a"));
    CHECK(text_is(s, j_array_get(s, out, 1), ""));
    CHECK(text_is(s, j_array_get(s, out, 2), "b"));

    a[0] = str_of(s, ",a,");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 3);
    CHECK(text_is(s, j_array_get(s, out, 0), ""));
    CHECK(text_is(s, j_array_get(s, out, 2), ""));

    a[0] = str_of(s, ",,");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 3);
    CHECK(text_is(s, j_array_get(s, out, 1), ""));

    /* overlapping matches are not reused */
    a[0] = str_of(s, "aaa");
    a[1] = str_of(s, "aa");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 2);
    CHECK(text_is(s, j_array_get(s, out, 0), ""));
    CHECK(text_is(s, j_array_get(s, out, 1), "a"));

    a[0] = str_of(s, "aaaa");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 3);

    /* no match -> [s]; s == "" -> [""]; delimiter longer than s */
    a[0] = str_of(s, "abc");
    a[1] = str_of(s, "zz");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 1 && text_is(s, j_array_get(s, out, 0), "abc"));

    a[0] = str_of(s, "");
    a[1] = str_of(s, ",");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 1 && text_is(s, j_array_get(s, out, 0), ""));

    a[0] = str_of(s, "a");
    a[1] = str_of(s, "abc");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 1 && text_is(s, j_array_get(s, out, 0), "a"));

    /* multi-scalar / non-ASCII delimiter */
    a[0] = str_of(s, "a<->b<->c");
    a[1] = str_of(s, "<->");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 3 && text_is(s, j_array_get(s, out, 1), "b"));

    {
        char arrow[4] = {(char)0xE2, (char)0x86, (char)0x92, 0x00}; /* → */
        a[0] = str_bytes(s, "a", 1);
        a[0] = str_bytes(s, "x", 1); /* placeholder overwritten below */
        (void)a[0];
        {
            char hay[16];
            size_t n = 0;
            hay[n++] = 'a';
            memcpy(hay + n, arrow, 3); n += 3;
            hay[n++] = 'b';
            memcpy(hay + n, arrow, 3); n += 3;
            hay[n++] = 'c';
            a[0] = str_bytes(s, hay, n);
            a[1] = str_bytes(s, arrow, 3);
            CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
            CHECK(j_array_len(s, out) == 3);
            CHECK(text_is(s, j_array_get(s, out, 0), "a"));
            CHECK(text_is(s, j_array_get(s, out, 1), "b"));
            CHECK(text_is(s, j_array_get(s, out, 2), "c"));
        }
    }

    /* dynamic type errors -> BAD_TAG */
    a[0] = j_value_int(1);
    a[1] = str_of(s, ",");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_ERR_BAD_TAG);
    a[0] = str_of(s, "a");
    a[1] = j_value_int(1);
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_ERR_BAD_TAG);

    j_rt_free(s);
    printf("t5 split: OK\n");
}

/* ASCII whitespace set: exactly the six bytes ' ', \t, \n, \r, \v, \f. */
static void test_trim_ws(void) {
    JState* s = j_rt_new();
    JValue a[3];
    JValue out;
    static const char* cases[8][2] = {
        {"  x  ", "x"},
        {"\tx\t", "x"},
        {"\nx\n", "x"},
        {"\rx\r", "x"},
        {"\x0Bx\x0B", "x"},
        {"\x0Cx\x0C", "x"},
        {"\t \r\n\x0B\x0C", ""},
        {" \tmid dle \n", "mid dle"}
    };
    int i;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    for (i = 0; i < 8; ++i) {
        a[0] = str_of(s, cases[i][0]);
        CHECK(call_b(s, "str.trim", a, 1, &out) == JR_OK);
        CHECK(text_is(s, out, cases[i][1]));
    }
    /* empty and unchanged inputs return equal content */
    a[0] = str_of(s, "");
    CHECK(call_b(s, "str.trim", a, 1, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    a[0] = str_of(s, "clean");
    CHECK(call_b(s, "str.trim", a, 1, &out) == JR_OK);
    CHECK(text_is(s, out, "clean"));

    /* trim_start / trim_end */
    a[0] = str_of(s, " a ");
    CHECK(call_b(s, "str.trim_start", a, 1, &out) == JR_OK);
    CHECK(text_is(s, out, "a "));
    CHECK(call_b(s, "str.trim_end", a, 1, &out) == JR_OK);
    CHECK(text_is(s, out, " a"));
    a[0] = str_of(s, "  ");
    CHECK(call_b(s, "str.trim_start", a, 1, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    CHECK(call_b(s, "str.trim_end", a, 1, &out) == JR_OK);
    CHECK(text_is(s, out, ""));

    /* NBSP / fullwidth space are ordinary scalars, not trimmed */
    a[0] = str_bytes(s, k_nbsp, 2);
    CHECK(call_b(s, "str.trim", a, 1, &out) == JR_OK);
    CHECK(j_string_len(s, out) == 2 &&
          memcmp(j_string_data(s, out), k_nbsp, 2) == 0);
    {
        char mixed[8];
        size_t n = 0;
        mixed[n++] = ' ';
        memcpy(mixed + n, k_nbsp, 2); n += 2;
        mixed[n++] = 'x';
        memcpy(mixed + n, k_nbsp, 2); n += 2;
        mixed[n++] = ' ';
        a[0] = str_bytes(s, mixed, n);
        CHECK(call_b(s, "str.trim", a, 1, &out) == JR_OK);
        /* only the two ASCII spaces go; len 5 -> 3 bytes = NBSP x NBSP */
        CHECK(j_string_len(s, out) == 5);
        CHECK(memcmp(j_string_data(s, out), mixed + 1, 5) == 0);
        (void)k_ideographic_space;
    }

    /* strip_edges (left, right) with both bools */
    a[0] = str_of(s, "  x  ");
    a[1] = j_value_bool(true);
    a[2] = j_value_bool(true);
    CHECK(call_b(s, "str.strip_edges", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "x"));
    a[1] = j_value_bool(false);
    a[2] = j_value_bool(false);
    CHECK(call_b(s, "str.strip_edges", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "  x  "));
    a[1] = j_value_bool(true);
    a[2] = j_value_bool(false);
    CHECK(call_b(s, "str.strip_edges", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "x  "));
    a[1] = j_value_bool(false);
    a[2] = j_value_bool(true);
    CHECK(call_b(s, "str.strip_edges", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "  x"));

    /* dynamic type errors */
    a[0] = j_value_int(0);
    CHECK(call_b(s, "str.trim", a, 1, &out) == JR_ERR_BAD_TAG);
    a[0] = str_of(s, "x");
    a[1] = j_value_int(1);
    a[2] = j_value_bool(true);
    CHECK(call_b(s, "str.strip_edges", a, 3, &out) == JR_ERR_BAD_TAG);
    a[1] = j_value_bool(true);
    a[2] = j_value_int(2);
    CHECK(call_b(s, "str.strip_edges", a, 3, &out) == JR_ERR_BAD_TAG);

    j_rt_free(s);
    printf("t5 trim ws: OK\n");
}

static void test_trim_chars(void) {
    JState* s = j_rt_new();
    JValue a[2];
    JValue out;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    /* ASCII set, both ends; middle untouched; empty set no-op */
    a[0] = str_of(s, "xyzaaxy");
    a[1] = str_of(s, "xy");
    CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "zaa"));
    CHECK(call_b(s, "str.trim_start_chars", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "zaaxy"));
    CHECK(call_b(s, "str.trim_end_chars", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "xyzaa"));

    a[0] = str_of(s, "abc");
    a[1] = str_of(s, "");
    CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "abc"));

    a[0] = str_of(s, "aaa");
    a[1] = str_of(s, "a");
    CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));

    a[0] = str_of(s, "ababa");
    a[1] = str_of(s, "ba");
    CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));

    /* duplicates / order in the set are irrelevant */
    a[0] = str_of(s, "zzqxzz");
    a[1] = str_of(s, "qzq");
    CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "x")); /* zz/q boundary scalars all in the set */

    /* multi-byte scalar sets */
    {
        char hay[16];
        size_t n = 0;
        memcpy(hay + n, k_ellipsis, 3); n += 3;
        hay[n++] = 'a';
        hay[n++] = 'b';
        hay[n++] = 'c';
        memcpy(hay + n, k_ellipsis, 3); n += 3;
        a[0] = str_bytes(s, hay, n);
        a[1] = str_bytes(s, k_ellipsis, 3);
        CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_OK);
        CHECK(text_is(s, out, "abc"));
        CHECK(call_b(s, "str.trim_start_chars", a, 2, &out) == JR_OK);
        CHECK(mem_is(s, out, "abc\xE2\x80\xA6", 6));
        CHECK(call_b(s, "str.trim_end_chars", a, 2, &out) == JR_OK);
        CHECK(mem_is(s, out, "\xE2\x80\xA6" "abc", 6));
    }
    {
        char hay[16];
        size_t n = 0;
        memcpy(hay + n, k_emoji, 4); n += 4;
        hay[n++] = 'a';
        memcpy(hay + n, k_emoji, 4); n += 4;
        a[0] = str_bytes(s, hay, n);
        a[1] = str_bytes(s, k_emoji, 4);
        CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_OK);
        CHECK(text_is(s, out, "a"));
    }

    /* non-boundary set members do nothing */
    a[0] = str_of(s, "axa");
    a[1] = str_of(s, "x");
    CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "axa"));

    /* whole-string consumption from one side only */
    a[0] = str_of(s, "aaX");
    a[1] = str_of(s, "a");
    CHECK(call_b(s, "str.trim_start_chars", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "X"));
    a[0] = str_of(s, "Xaa");
    CHECK(call_b(s, "str.trim_end_chars", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "X"));

    /* dynamic type errors */
    a[0] = str_of(s, "a");
    a[1] = j_value_int(1);
    CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_ERR_BAD_TAG);
    a[0] = j_value_null();
    a[1] = str_of(s, "a");
    CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_ERR_BAD_TAG);

    j_rt_free(s);
    printf("t5 trim_chars: OK\n");
}

static void test_find_family(void) {
    JState* s = j_rt_new();
    JValue a[2];
    JValue out;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    /* contains */
    a[0] = str_of(s, "hello");
    a[1] = str_of(s, "ell");
    CHECK(call_b(s, "str.contains", a, 2, &out) == JR_OK);
    CHECK(bool_is(out, true));
    a[1] = str_of(s, "");
    CHECK(call_b(s, "str.contains", a, 2, &out) == JR_OK);
    CHECK(bool_is(out, true));
    a[0] = str_of(s, "");
    CHECK(call_b(s, "str.contains", a, 2, &out) == JR_OK);
    CHECK(bool_is(out, true));
    a[1] = str_of(s, "a");
    CHECK(call_b(s, "str.contains", a, 2, &out) == JR_OK);
    CHECK(bool_is(out, false));

    /* begins_with / ends_with */
    a[0] = str_of(s, "hello");
    a[1] = str_of(s, "he");
    CHECK(call_b(s, "str.starts_with", a, 2, &out) == JR_OK);
    CHECK(bool_is(out, true));
    a[1] = str_of(s, "hellox");
    CHECK(call_b(s, "str.starts_with", a, 2, &out) == JR_OK);
    CHECK(bool_is(out, false));
    a[1] = str_of(s, "");
    CHECK(call_b(s, "str.starts_with", a, 2, &out) == JR_OK);
    CHECK(bool_is(out, true));
    a[1] = str_of(s, "lo");
    CHECK(call_b(s, "str.ends_with", a, 2, &out) == JR_OK);
    CHECK(bool_is(out, true));
    a[1] = str_of(s, "");
    CHECK(call_b(s, "str.ends_with", a, 2, &out) == JR_OK);
    CHECK(bool_is(out, true));

    /* find / rfind scalar indices */
    a[0] = str_of(s, "hello");
    a[1] = str_of(s, "l");
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 2));
    CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 3));

    a[1] = str_of(s, "z");
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, -1));
    CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, -1));

    /* empty needle: find -> 0, rfind -> len(s) */
    a[1] = str_of(s, "");
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 0));
    CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 5));
    a[0] = str_of(s, "");
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 0));
    CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 0));

    /* overlapping candidates */
    a[0] = str_of(s, "aaa");
    a[1] = str_of(s, "aa");
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 0));
    CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 1));
    a[0] = str_of(s, "aaaa");
    CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 2));

    /* scalar (not byte) indices across multi-byte scalars */
    {
        char hay[32];
        size_t n = 0;
        hay[n++] = 'a';
        memcpy(hay + n, k_cjk, 3); n += 3;
        hay[n++] = 'b';
        memcpy(hay + n, k_emoji, 4); n += 4;
        hay[n++] = 'b';
        a[0] = str_bytes(s, hay, n);
        a[1] = str_of(s, "b");
        CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 2));
        CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 4));
        a[1] = str_bytes(s, k_emoji, 4);
        CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 3));
    }

    /* embedded NUL needle */
    a[0] = str_bytes(s, "a\0b", 3);
    a[1] = str_bytes(s, "\0", 1);
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 1));

    /* combining scalars are single units */
    {
        char src3[4];
        src3[0] = 'e';
        memcpy(src3 + 1, k_combining, 2);
        src3[3] = 'x';
        a[0] = str_bytes(s, src3, 4);
        a[1] = str_bytes(s, k_combining, 2);
        CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 1));
    }

    /* dynamic type errors */
    a[0] = str_of(s, "a");
    a[1] = j_value_bool(true);
    CHECK(call_b(s, "str.contains", a, 2, &out) == JR_ERR_BAD_TAG);
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_ERR_BAD_TAG);
    a[0] = j_value_int(3);
    a[1] = str_of(s, "a");
    CHECK(call_b(s, "str.starts_with", a, 2, &out) == JR_ERR_BAD_TAG);
    CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_ERR_BAD_TAG);

    j_rt_free(s);
    printf("t5 find family: OK\n");
}

static void test_replace(void) {
    JState* s = j_rt_new();
    JValue a[3];
    JValue out;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    a[0] = str_of(s, "a-b-c");
    a[1] = str_of(s, "-");
    a[2] = str_of(s, "::");
    CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "a::b::c"));

    /* non-overlapping left-to-right */
    a[0] = str_of(s, "aaa");
    a[1] = str_of(s, "aa");
    a[2] = str_of(s, "b");
    CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "ba"));

    /* what == "" -> unchanged */
    a[0] = str_of(s, "abc");
    a[1] = str_of(s, "");
    a[2] = str_of(s, "x");
    CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "abc"));

    /* with == "" -> deletion */
    a[1] = str_of(s, "b");
    a[2] = str_of(s, "");
    CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "ac"));

    /* no match */
    a[1] = str_of(s, "z");
    a[2] = str_of(s, "q");
    CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "abc"));

    /* multibyte / NUL payloads */
    {
        char dash[1] = {'-'};
        a[0] = str_bytes(s, "a\0b", 3);
        a[1] = str_bytes(s, "\0", 1);
        a[2] = str_bytes(s, dash, 1);
        CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
        CHECK(mem_is(s, out, "a-b", 3));
    }
    {
        char hay[32];
        char rep[12];
        size_t n = 0;
        memcpy(hay + n, k_cjk, 3); n += 3;
        hay[n++] = 'x';
        memcpy(hay + n, k_cjk, 3); n += 3;
        a[0] = str_bytes(s, hay, n);
        a[1] = str_bytes(s, k_cjk, 3);
        a[2] = str_of(s, "Y");
        CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
        CHECK(text_is(s, out, "YxY"));
        /* replacement longer than what, with scalars */
        memcpy(rep, k_emoji, 4);
        rep[4] = '!';
        a[2] = str_bytes(s, rep, 5);
        CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 5 + 1 + 5);
    }

    /* cap: exactly 16 MiB is fine, one byte over is HostRange (JR_ERR_RANGE) */
    {
        JValue big = j_value_null();
        JValue one = str_of(s, "a");
        JValue two[2];
        two[0] = one;
        two[1] = j_value_int(8 * 1024 * 1024);
        CHECK(call_b(s, "str.repeat", two, 2, &big) == JR_OK);
        a[0] = big;
        a[1] = str_of(s, "a");
        a[2] = str_of(s, "aa");
        CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 16 * 1024 * 1024);
        two[1] = j_value_int(8 * 1024 * 1024 + 1);
        CHECK(call_b(s, "str.repeat", two, 2, &big) == JR_OK);
        a[0] = big;
        CHECK(call_b(s, "str.replace", a, 3, &out) == JR_ERR_THROWN &&
              j_value_is_throwable(out));
    }

    /* dynamic type errors */
    a[0] = str_of(s, "a");
    a[1] = j_value_int(1);
    a[2] = str_of(s, "b");
    CHECK(call_b(s, "str.replace", a, 3, &out) == JR_ERR_BAD_TAG);

    j_rt_free(s);
    printf("t5 replace: OK\n");
}

static void test_case(void) {
    JState* s = j_rt_new();
    JValue a[1];
    JValue out;
    int c;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    /* full ASCII mapping */
    {
        char lo[96];
        char up[96];
        for (c = 0; c < 95; ++c) {
            unsigned char b = (unsigned char)(c + 1); /* 0x01..0x5F */
            lo[c] = (char)b;
            up[c] = (b >= 'a' && b <= 'z') ? (char)(b - 'a' + 'A') : (char)b;
        }
        lo[95] = 'a'; /* keep length fixed: 96 bytes */
        up[95] = 'A';
        a[0] = str_bytes(s, lo, 96);
        CHECK(call_b(s, "str.to_upper", a, 1, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 96 &&
              memcmp(j_string_data(s, out), up, 96) == 0);
        /* the lowercase tail letters */
        a[0] = str_of(s, "abcdefghijklmnopqrstuvwxyz");
        CHECK(call_b(s, "str.to_upper", a, 1, &out) == JR_OK);
        CHECK(text_is(s, out, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"));
        CHECK(call_b(s, "str.to_lower", a, 1, &out) == JR_OK);
        CHECK(text_is(s, out, "abcdefghijklmnopqrstuvwxyz"));
    }

    /* non-ASCII untouched (bytes identical) */
    {
        char mix[64];
        char mix_lower[64];
        size_t n = 0;
        mix[n++] = 'A';
        mix[n++] = (char)0xC3; /* é */
        mix[n++] = (char)0xA9;
        memcpy(mix + n, k_ideographic_space, 3); n += 3;
        memcpy(mix + n, k_emoji, 4); n += 4;
        mix[n++] = (char)0xC3; /* ß */
        mix[n++] = (char)0x9F;
        memcpy(mix_lower, mix, n);
        mix_lower[0] = 'a'; /* only the leading ASCII 'A' lowercases */
        a[0] = str_bytes(s, mix, n);
        CHECK(call_b(s, "str.to_upper", a, 1, &out) == JR_OK);
        CHECK(j_string_len(s, out) == n &&
              memcmp(j_string_data(s, out), mix, n) == 0);
        CHECK(call_b(s, "str.to_lower", a, 1, &out) == JR_OK);
        CHECK(j_string_len(s, out) == n &&
              memcmp(j_string_data(s, out), mix_lower, n) == 0);
    }

    a[0] = str_of(s, "");
    CHECK(call_b(s, "str.to_upper", a, 1, &out) == JR_OK);
    CHECK(text_is(s, out, ""));

    /* embedded NUL preserved */
    a[0] = str_bytes(s, "a\0b", 3);
    CHECK(call_b(s, "str.to_upper", a, 1, &out) == JR_OK);
    CHECK(j_string_len(s, out) == 3 &&
        memcmp(j_string_data(s, out), "A\0B", 3) == 0);

    /* dynamic type error */
    a[0] = j_value_int(1);
    CHECK(call_b(s, "str.to_upper", a, 1, &out) == JR_ERR_BAD_TAG);

    j_rt_free(s);
    printf("t5 case: OK\n");
}

static void test_substr_sides(void) {
    JState* s = j_rt_new();
    JValue a[3];
    JValue out;
    JValue big;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    a[0] = str_of(s, "abcdef");
    a[1] = j_value_int(2);
    a[2] = j_value_int(-1);
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "cdef"));
    a[2] = j_value_int(3);
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "cde"));
    a[2] = j_value_int(999);
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "cdef"));
    a[2] = j_value_int(0);
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    a[1] = j_value_int(-1);
    a[2] = j_value_int(2);
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    a[1] = j_value_int(6);
    a[2] = j_value_int(-1);
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    a[1] = j_value_int(10);
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, ""));

    /* scalar slicing across multi-byte scalars */
    {
        char src[16];
        size_t n = 0;
        memcpy(src + n, k_cjk, 3); n += 3;
        memcpy(src + n, k_cjk, 3); n += 3;
        memcpy(src + n, k_emoji, 4); n += 4;
        a[0] = str_bytes(s, src, n);
        a[1] = j_value_int(1);
        a[2] = j_value_int(2);
        CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 7);
        CHECK(memcmp(j_string_data(s, out), src + 3, 7) == 0);
        a[1] = j_value_int(3);
        a[2] = j_value_int(-1);
        CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 0);
        a[1] = j_value_int(2); /* from == 2: the trailing emoji */
        CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 4);
        CHECK(memcmp(j_string_data(s, out), src + 6, 4) == 0);
    }

    /* huge BigInt from/len behave as out-of-range / through-the-end */
    CHECK(j_bigint_parse(s, "99999999999999999999999", 23, &big) == JR_OK);
    a[0] = str_of(s, "abcdef");
    a[1] = big;
    a[2] = j_value_int(-1);
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    a[1] = j_value_int(1);
    a[2] = big;
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, "bcdef"));
    CHECK(j_bigint_parse(s, "-99999999999999999999999", 24, &big) == JR_OK);
    a[1] = big;
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(text_is(s, out, ""));

    /* left / right */
    a[0] = str_of(s, "abcdef");
    a[1] = j_value_int(2);
    CHECK(call_b(s, "str.left", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "ab"));
    CHECK(call_b(s, "str.right", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "ef"));
    a[1] = j_value_int(0);
    CHECK(call_b(s, "str.left", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    a[1] = j_value_int(-3);
    CHECK(call_b(s, "str.right", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    a[1] = j_value_int(99);
    CHECK(call_b(s, "str.left", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "abcdef"));
    CHECK(call_b(s, "str.right", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "abcdef"));
    {
        char src[16];
        size_t n = 0;
        memcpy(src + n, k_cjk, 3); n += 3;
        memcpy(src + n, k_cjk, 3); n += 3;
        memcpy(src + n, k_emoji, 4); n += 4;
        a[0] = str_bytes(s, src, n);
        a[1] = j_value_int(2);
        CHECK(call_b(s, "str.right", a, 2, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 7);
        CHECK(memcmp(j_string_data(s, out), src + 3, 7) == 0);
        CHECK(call_b(s, "str.left", a, 2, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 6);
        CHECK(memcmp(j_string_data(s, out), src, 6) == 0);
    }
    /* huge BigInt lengths */
    CHECK(j_bigint_parse(s, "99999999999999999999999", 23, &big) == JR_OK);
    a[0] = str_of(s, "abc");
    a[1] = big;
    CHECK(call_b(s, "str.left", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "abc"));
    CHECK(call_b(s, "str.right", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "abc"));
    CHECK(j_bigint_parse(s, "-99999999999999999999999", 24, &big) == JR_OK);
    a[1] = big;
    CHECK(call_b(s, "str.left", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    CHECK(call_b(s, "str.right", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));

    /* dynamic type errors */
    a[0] = str_of(s, "a");
    a[1] = str_of(s, "1");
    CHECK(call_b(s, "str.left", a, 2, &out) == JR_ERR_BAD_TAG);
    a[1] = j_value_null();
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_ERR_BAD_TAG);

    j_rt_free(s);
    printf("t5 substr/left/right: OK\n");
}

static void test_repeat_join(void) {
    JState* s = j_rt_new();
    JValue a[2];
    JValue out;
    JValue big;
    const size_t cap = (size_t)1 << 24;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    /* repeat */
    a[0] = str_of(s, "ab");
    a[1] = j_value_int(3);
    CHECK(call_b(s, "str.repeat", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "ababab"));
    a[1] = j_value_int(0);
    CHECK(call_b(s, "str.repeat", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    a[1] = j_value_int(-1);
    CHECK(call_b(s, "str.repeat", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    a[0] = str_of(s, "");
    a[1] = j_value_int(1000000);
    CHECK(call_b(s, "str.repeat", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    {
        char src[16];
        size_t n = 0;
        memcpy(src + n, k_emoji, 4); n += 4;
        a[0] = str_bytes(s, src, n);
        a[1] = j_value_int(2);
        CHECK(call_b(s, "str.repeat", a, 2, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 8);
        CHECK(memcmp(j_string_data(s, out), src, 4) == 0 &&
              memcmp(j_string_data(s, out) + 4, src, 4) == 0);
    }
    /* cap boundary: exactly 16 MiB ok; +1 -> RANGE */
    a[0] = str_of(s, "a");
    a[1] = j_value_int((int64_t)cap);
    CHECK(call_b(s, "str.repeat", a, 2, &out) == JR_OK);
    CHECK(j_string_len(s, out) == cap);
    a[1] = j_value_int((int64_t)cap + 1);
    CHECK(call_b(s, "str.repeat", a, 2, &out) == JR_ERR_THROWN &&
          j_value_is_throwable(out));
    /* huge BigInt count: negative -> "", positive -> RANGE */
    CHECK(j_bigint_parse(s, "-100000000000000000000", 22, &big) == JR_OK);
    a[1] = big;
    CHECK(call_b(s, "str.repeat", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    CHECK(j_bigint_parse(s, "100000000000000000000", 21, &big) == JR_OK);
    a[0] = str_of(s, "ab");
    a[1] = big;
    CHECK(call_b(s, "str.repeat", a, 2, &out) == JR_ERR_THROWN &&
          j_value_is_throwable(out));

    /* join */
    a[0] = str_of(s, ",");
    a[1] = j_array_new(s);
    CHECK(call_b(s, "str.join", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    j_array_push(s, a[1], str_of(s, "a"));
    CHECK(call_b(s, "str.join", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "a"));
    j_array_push(s, a[1], str_of(s, "b"));
    j_array_push(s, a[1], str_of(s, "c"));
    CHECK(call_b(s, "str.join", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "a,b,c"));

    a[0] = str_of(s, "");
    a[1] = j_array_new(s);
    j_array_push(s, a[1], str_of(s, "a"));
    j_array_push(s, a[1], str_of(s, "b"));
    CHECK(call_b(s, "str.join", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "ab"));

    a[0] = str_of(s, "-");
    a[1] = j_array_new(s);
    j_array_push(s, a[1], str_of(s, ""));
    CHECK(call_b(s, "str.join", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, ""));
    j_array_push(s, a[1], str_of(s, ""));
    j_array_push(s, a[1], str_of(s, ""));
    CHECK(call_b(s, "str.join", a, 2, &out) == JR_OK);
    CHECK(text_is(s, out, "--"));

    /* dynamic type errors: non-array, non-string element */
    a[0] = str_of(s, ",");
    a[1] = str_of(s, "a");
    CHECK(call_b(s, "str.join", a, 2, &out) == JR_ERR_BAD_TAG);
    a[1] = j_array_new(s);
    j_array_push(s, a[1], str_of(s, "a"));
    j_array_push(s, a[1], j_value_int(1));
    CHECK(call_b(s, "str.join", a, 2, &out) == JR_ERR_BAD_TAG);

    /* join cap: 16 x 1MiB elements == 16 MiB ok; 17 -> RANGE */
    {
        JValue part = j_value_null();
        JValue rargs[2];
        int i;
        rargs[0] = str_of(s, "a");
        rargs[1] = j_value_int(1024 * 1024);
        CHECK(call_b(s, "str.repeat", rargs, 2, &part) == JR_OK);
        a[0] = str_of(s, "");
        a[1] = j_array_new(s);
        for (i = 0; i < 16; ++i) j_array_push(s, a[1], part);
        CHECK(call_b(s, "str.join", a, 2, &out) == JR_OK);
        CHECK(j_string_len(s, out) == cap);
        j_array_push(s, a[1], part);
        CHECK(call_b(s, "str.join", a, 2, &out) == JR_ERR_THROWN &&
              j_value_is_throwable(out));
    }

    j_rt_free(s);
    printf("t5 repeat/join: OK\n");
}

/* cp_offsets cache reuse: repeated calls over the same receiver stay exact
 * (the lazy offset table is idempotent and never mutates the bytes). */
static void test_cache_reuse(void) {
    JState* s = j_rt_new();
    char src[64];
    size_t n = 0;
    JValue recv;
    JValue a[3];
    JValue out;
    JValue out2;
    int i;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    memcpy(src + n, k_cjk, 3); n += 3;
    src[n++] = 'x';
    memcpy(src + n, k_ellipsis, 3); n += 3;
    src[n++] = 'y';
    memcpy(src + n, k_emoji, 4); n += 4;
    src[n++] = 'z';
    memcpy(src + n, k_combining, 2); n += 2;
    recv = str_bytes(s, src, n);
    a[0] = recv;

    for (i = 0; i < 5; ++i) {
        /* warm and reuse the offset cache via str.at first */
        a[0] = recv;
        a[1] = j_value_int(2);
        CHECK(call_b(s, "str.at", a, 2, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 3 &&
              memcmp(j_string_data(s, out), k_ellipsis, 3) == 0);
        a[1] = j_value_int(1);
        a[2] = j_value_int(2);
        CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 4);
        CHECK(memcmp(j_string_data(s, out), src + 3, 4) == 0);
        a[1] = str_bytes(s, k_ellipsis, 3);
        CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 2));
        CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 2));
        a[1] = j_value_int(3);
        CHECK(call_b(s, "str.left", a, 2, &out2) == JR_OK);
        CHECK(j_string_len(s, out2) == 7 &&
              memcmp(j_string_data(s, out2), src, 7) == 0);
        /* the receiver bytes never change */
        CHECK(j_string_len(s, recv) == n &&
              memcmp(j_string_data(s, recv), src, n) == 0);
    }

    j_rt_free(s);
    printf("t5 cache reuse: OK\n");
}

static void test_gc_stress(void) {
    JState* s = j_rt_new();
    JValue a[3];
    JValue out;
    JValue parts;
    JValue recv;
    size_t mark;
    int i;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_gc_set_stress(s, true);

    recv = j_value_null();
    parts = j_value_null();
    out = j_value_null();
    a[0] = j_value_null();
    a[1] = j_value_null();
    a[2] = j_value_null();
    mark = j_root_mark(s);
    j_root_push(s, &recv);
    j_root_push(s, &parts);
    j_root_push(s, &out);
    j_root_push(s, &a[0]);
    j_root_push(s, &a[1]);
    j_root_push(s, &a[2]);

    recv = str_of(s, "  a,bb,ccc  ");
    /* split under stress: receiver rooted, every piece pushed into the
     * (rooted) result array */
    a[0] = recv;
    a[1] = str_of(s, ",");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 3);
    CHECK(text_is(s, j_array_get(s, out, 0), "  a"));
    CHECK(text_is(s, j_array_get(s, out, 1), "bb"));
    CHECK(text_is(s, j_array_get(s, out, 2), "ccc  "));

    /* join under stress with many elements */
    parts = j_array_new(s);
    for (i = 0; i < 50; ++i) {
        j_array_push(s, parts, str_of(s, "x"));
    }
    a[0] = str_of(s, "-");
    a[1] = parts;
    CHECK(call_b(s, "str.join", a, 2, &out) == JR_OK);
    CHECK(j_string_len(s, out) == 50 + 49);

    /* replace + trim chains under stress */
    a[0] = recv;
    a[1] = str_of(s, "c");
    a[2] = str_of(s, "CC");
    CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
    a[0] = out;
    CHECK(call_b(s, "str.trim", a, 1, &out) == JR_OK);
    CHECK(text_is(s, out, "a,bb,CCCCCC"));
    /* receiver bytes unchanged through everything */
    CHECK(text_is(s, recv, "  a,bb,ccc  "));

    /* per-scalar split of a multibyte string under stress */
    {
        char src[32];
        size_t n = 0;
        memcpy(src + n, k_cjk, 3); n += 3;
        memcpy(src + n, k_emoji, 4); n += 4;
        src[n++] = 'a';
        recv = str_bytes(s, src, n);
        a[0] = recv;
        a[1] = str_of(s, "");
        CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
        CHECK(j_array_len(s, out) == 3);
    }

    j_root_restore(s, mark);
    j_gc_set_stress(s, false);
    j_rt_free(s);
    printf("t5 GC stress: OK\n");
}

static void test_registry_names(void) {
    JState* s = j_rt_new();
    static const char* const names[19] = {
        "str.split", "str.trim", "str.trim_start", "str.trim_end",
        "str.trim_chars", "str.trim_start_chars", "str.trim_end_chars",
        "str.strip_edges", "str.contains", "str.find", "str.rfind",
        "str.replace", "str.to_upper", "str.to_lower", "str.substr",
        "str.left", "str.right", "str.repeat", "str.join"
    };
    static const size_t arities[19] = {2, 1, 1, 1, 2, 2, 2, 3, 2, 2, 2,
                                       3, 1, 1, 3, 2, 2, 2, 2};
    int i;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    for (i = 0; i < 19; ++i) {
        JValue h = j_host_builtin(s, names[i], strlen(names[i]));
        CHECK(h.tag == JV_FUNCTION);
        CHECK(j_function_arity(s, h) == arities[i]);
        CHECK(!j_function_is_variadic(s, h));
        CHECK(j_host_builtin_exists(s, names[i], strlen(names[i])));
    }
    /* begins_with binds to the existing starts_with row (arity 2, shared) */
    {
        JValue bw = j_host_builtin(s, "str.starts_with", 15);
        CHECK(bw.tag == JV_FUNCTION);
        CHECK(j_function_arity(s, bw) == 2);
    }
    j_rt_free(s);
    printf("t5 registry names: OK\n");
}

/* STR-UTF: one representative scalar from every UTF-8 length class plus the
 * 2/3/4-byte boundaries, a combining sequence and embedded NUL.  The methods
 * must count/address scalars (never UTF-16 units or bytes) and every result
 * must be re-validated by j_string_new (noncharacters/planes are legal). */
static void test_utf8_boundaries(void) {
    JState* s = j_rt_new();
    JValue a[3];
    JValue out;
    JValue recv;
    char buf[64];
    size_t n = 0;
    /* UTF-8 boundary scalars */
    static const unsigned char b_007f[1] = {0x7Fu};
    static const unsigned char b_0080[2] = {0xC2u, 0x80u};
    static const unsigned char b_07ff[2] = {0xDFu, 0xBFu};
    static const unsigned char b_0800[3] = {0xE0u, 0xA0u, 0x80u};
    static const unsigned char b_ffff[3] = {0xEFu, 0xBFu, 0xBFu};
    static const unsigned char b_10000[4] = {0xF0u, 0x90u, 0x80u, 0x80u};
    static const unsigned char b_10ffff[4] = {0xF4u, 0x8Fu, 0xBFu, 0xBFu};
    static const unsigned char bad_surrogate[3] = {0xEDu, 0xA0u, 0x80u};
    static const unsigned char bad_overlong[2] = {0xC0u, 0xAFu};
    static const unsigned char bad_truncated[2] = {0xE4u, 0xB8u}; /* 你 cut */
    JValue bad;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    memcpy(buf + n, b_007f, 1); n += 1;
    memcpy(buf + n, b_0080, 2); n += 2;
    memcpy(buf + n, b_07ff, 2); n += 2;
    memcpy(buf + n, b_0800, 3); n += 3;
    memcpy(buf + n, b_ffff, 3); n += 3;
    memcpy(buf + n, b_10000, 4); n += 4;
    memcpy(buf + n, b_10ffff, 4); n += 4;
    buf[n++] = 'e';               /* index 7 */
    memcpy(buf + n, k_combining, 2); n += 2; /* index 8: e + U+0301 */
    buf[n++] = '\0';              /* index 9: embedded NUL */
    buf[n++] = '!';               /* index 10 */
    recv = str_bytes(s, buf, n);
    a[0] = recv;

    /* split("") -> 11 single-scalar strings, exact bytes per scalar */
    a[1] = str_of(s, "");
    CHECK(call_b(s, "str.split", a, 2, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 11);
    CHECK(mem_is(s, j_array_get(s, out, 0), (const char*)b_007f, 1));
    CHECK(mem_is(s, j_array_get(s, out, 1), (const char*)b_0080, 2));
    CHECK(mem_is(s, j_array_get(s, out, 2), (const char*)b_07ff, 2));
    CHECK(mem_is(s, j_array_get(s, out, 3), (const char*)b_0800, 3));
    CHECK(mem_is(s, j_array_get(s, out, 4), (const char*)b_ffff, 3));
    CHECK(mem_is(s, j_array_get(s, out, 5), (const char*)b_10000, 4));
    CHECK(mem_is(s, j_array_get(s, out, 6), (const char*)b_10ffff, 4));
    CHECK(text_is(s, j_array_get(s, out, 7), "e"));
    CHECK(mem_is(s, j_array_get(s, out, 8), k_combining, 2));
    CHECK(mem_is(s, j_array_get(s, out, 9), "\0", 1));
    CHECK(text_is(s, j_array_get(s, out, 10), "!"));
    /* scalar count, not bytes */
    a[1] = j_value_int(0);
    CHECK(call_b(s, "str.len", a, 1, &out) == JR_OK);
    CHECK(int_is(s, out, 11));
    CHECK(j_string_len(s, recv) == n);

    /* find/rfind return scalar indices of boundary scalars */
    a[1] = str_bytes(s, (const char*)b_0800, 3);
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK && int_is(s, out, 3));
    CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_OK && int_is(s, out, 3));
    a[1] = str_bytes(s, (const char*)b_10ffff, 4);
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK && int_is(s, out, 6));
    CHECK(call_b(s, "str.rfind", a, 2, &out) == JR_OK && int_is(s, out, 6));
    a[1] = str_bytes(s, (const char*)b_0080, 2);
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK && int_is(s, out, 1));
    /* a needle that is not on a scalar boundary never matches */
    a[1] = str_bytes(s, (const char*)b_0800, 3);
    a[0] = str_bytes(s, (const char*)b_07ff, 2);
    CHECK(call_b(s, "str.find", a, 2, &out) == JR_OK && int_is(s, out, -1));

    /* substr / left / right slice whole scalars */
    a[0] = recv;
    a[1] = j_value_int(2);
    a[2] = j_value_int(2);
    CHECK(call_b(s, "str.substr", a, 3, &out) == JR_OK);
    CHECK(j_string_len(s, out) == 2 + 3);
    CHECK(memcmp(j_string_data(s, out), b_07ff, 2) == 0);
    CHECK(memcmp(j_string_data(s, out) + 2, b_0800, 3) == 0);
    a[1] = j_value_int(5);
    CHECK(call_b(s, "str.left", a, 2, &out) == JR_OK);
    CHECK(j_string_len(s, out) == 1 + 2 + 2 + 3 + 3);
    a[1] = j_value_int(4);
    CHECK(call_b(s, "str.right", a, 2, &out) == JR_OK);
    /* right(4) = index 7 'e', index 8 combining, index 9 NUL, index 10 '!' */
    CHECK(j_string_len(s, out) == 1 + 2 + 1 + 1);
    CHECK(memcmp(j_string_data(s, out), "e", 1) == 0);
    CHECK(memcmp(j_string_data(s, out) + 1, k_combining, 2) == 0);
    CHECK(memcmp(j_string_data(s, out) + 3, "\0", 1) == 0);
    CHECK(memcmp(j_string_data(s, out) + 4, "!", 1) == 0);

    /* trim_chars / replace with 4-byte boundary scalars */
    {
        char tbuf[32];
        size_t tn = 0;
        memcpy(tbuf + tn, b_10ffff, 4); tn += 4;
        memcpy(tbuf + tn, b_10000, 4); tn += 4;
        tbuf[tn++] = 'x';
        memcpy(tbuf + tn, b_10ffff, 4); tn += 4;
        a[0] = str_bytes(s, tbuf, tn);
        a[1] = str_bytes(s, (const char*)b_10ffff, 4);
        CHECK(call_b(s, "str.trim_chars", a, 2, &out) == JR_OK);
        CHECK(mem_is(s, out, tbuf + 4, tn - 8));
        a[0] = recv;
        a[2] = str_bytes(s, (const char*)b_10ffff, 4);
        /* replace U+10FFFF by itself -> identical bytes */
        a[1] = str_bytes(s, (const char*)b_10ffff, 4);
        CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
        CHECK(mem_is(s, out, buf, n));
        /* replace U+10000 with the 2-byte U+0080 */
        a[1] = str_bytes(s, (const char*)b_10000, 4);
        a[2] = str_bytes(s, (const char*)b_0080, 2);
        CHECK(call_b(s, "str.replace", a, 3, &out) == JR_OK);
        CHECK(j_string_len(s, out) == n - 4 + 2);
        CHECK(memcmp(j_string_data(s, out), buf, 11) == 0);
        CHECK(memcmp(j_string_data(s, out) + 11, b_0080, 2) == 0);
        CHECK(memcmp(j_string_data(s, out) + 13, buf + 15, n - 15) == 0);
    }

    /* to_upper/to_lower leave every non-ASCII scalar byte-identical; only the
     * lone ASCII 'e' at scalar 7 (byte offset 19) flips for to_upper. */
    {
        char buf_upper[64];
        memcpy(buf_upper, buf, n);
        buf_upper[19] = 'E';
        a[0] = recv;
        CHECK(call_b(s, "str.to_upper", a, 1, &out) == JR_OK);
        CHECK(mem_is(s, out, buf_upper, n));
        CHECK(call_b(s, "str.to_lower", a, 1, &out) == JR_OK);
        CHECK(mem_is(s, out, buf, n));
    }

    /* repeat keeps valid 4-byte scalars */
    a[0] = str_bytes(s, (const char*)b_10ffff, 4);
    a[1] = j_value_int(3);
    CHECK(call_b(s, "str.repeat", a, 2, &out) == JR_OK);
    CHECK(j_string_len(s, out) == 12);
    CHECK(memcmp(j_string_data(s, out), b_10ffff, 4) == 0);
    CHECK(memcmp(j_string_data(s, out) + 4, b_10ffff, 4) == 0);
    CHECK(memcmp(j_string_data(s, out) + 8, b_10ffff, 4) == 0);

    /* invalid UTF-8 never becomes a String (surrogate/overlong/truncated) */
    bad = j_value_null();
    CHECK(j_string_new(s, (const char*)bad_surrogate, 3, &bad) ==
          JR_ERR_INVALID_UTF8);
    CHECK(j_string_new(s, (const char*)bad_overlong, 2, &bad) ==
          JR_ERR_INVALID_UTF8);
    CHECK(j_string_new(s, (const char*)bad_truncated, 2, &bad) ==
          JR_ERR_INVALID_UTF8);

    j_rt_free(s);
    printf("t5 utf8 boundaries: OK\n");
}

int main(void) {
    test_registry_names();
    test_split();
    test_trim_ws();
    test_trim_chars();
    test_find_family();
    test_replace();
    test_case();
    test_substr_sides();
    test_repeat_join();
    test_cache_reuse();
    test_gc_stress();
    test_utf8_boundaries();
    if (g_fail != 0) {
        fprintf(stderr, "t5 string methods: %d/%d checks FAILED\n", g_fail,
                g_checks);
        return 1;
    }
    printf("t5 string methods: all %d checks passed\n", g_checks);
    return 0;
}
