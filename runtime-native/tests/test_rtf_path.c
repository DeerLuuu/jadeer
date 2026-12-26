/* Runtime Foundations std.path — C-layer white-box tests for the nine
 * append-only host rows ids 115..123 (path.join .. path.separator),
 * contract docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md section 5:
 *
 *   - registry anchors (append-only rows, counts 148/9/157, ABI 1,
 *     J_HOST_CAP_PATH == 1u<<10, no new tag/kind/opcode)
 *   - the frozen POSIX and Windows tables of contract 5.4 through the
 *     family-parameterized internal layer (rtf_path.h); the host rows
 *     always run the host family (Windows here / POSIX on POSIX hosts)
 *   - join rules (5.1: empty parts, concat + normalize, no absolute
 *     reset), relative (5.3.6), unsupported shapes (5.2/5.3.5), the NUL
 *     rule, long inputs (1 MiB, no 4096 limit), GC stress
 *
 * Style follows test_rtf_json.c: CHECK exits 1 on the first failure. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "host_builtins.h"
#include "platform.h"
#include "rtf_path.h"

/* ---- compile-time anchors (append-only std.path batch) ---- */

_Static_assert(J_HOST_ABI_VERSION == 1u, "host ABI version stays 1");
_Static_assert(J_HOST_BUILTIN_COUNT == 148u,
               "Runtime Foundations t4: 100 frozen + 12 json + 2 process + "
               "9 path + 6 fs rows + 10 log + 9 random rows");
_Static_assert(J_HOST_CLASS_COUNT == 9u, "no new Host class");
_Static_assert(J_HOST_REGISTRY_SLOTS == 157u, "148 builtins + 9 classes");
_Static_assert(J_HOST_CAP_JSON == (1u << 9), "earlier cap bit unchanged");
_Static_assert(J_HOST_CAP_PATH == (1u << 10), "J_HOST_CAP_PATH bit");
_Static_assert(J_FS_WALK_MAX_ENTRIES == 200000, "walk entry cap");
_Static_assert(J_FS_WALK_MAX_DEPTH == 256, "walk depth cap");
_Static_assert(JV_RANGE == 15 && OBJ_RANGE == 17, "no new JTag/JObjKind");
_Static_assert(JO_BIND_METHOD == 0x4E, "no new opcode");

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!!!(cond)) {                                                     \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,         \
                    __LINE__, #cond);                                        \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

static int g_checks = 0;
#define OK(cond)                                                             \
    do {                                                                     \
        CHECK(cond);                                                         \
        g_checks++;                                                          \
    } while (0)

/* ---- state / value helpers ---- */

static JState* new_core_state(bool auto_gc) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_gc_set_auto(s, auto_gc);
    return s;
}

static JValue js(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue jsn(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static JValue jfn(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

static JResult call1(JState* s, const char* name, JValue a, JValue* out) {
    JValue args[1];
    JValue fn = jfn(s, name);
    args[0] = a;
    return j_function_call(s, fn, args, 1, out);
}

static JResult call2(JState* s, const char* name, JValue a, JValue b,
                     JValue* out) {
    JValue args[2];
    JValue fn = jfn(s, name);
    args[0] = a;
    args[1] = b;
    return j_function_call(s, fn, args, 2, out);
}

static JResult call0(JState* s, const char* name, JValue* out) {
    JValue fn = jfn(s, name);
    return j_function_call(s, fn, NULL, 0, out);
}

static bool str_is(JState* s, JValue v, const char* want) {
    size_t wlen = strlen(want);
    return v.tag == JV_STRING && j_string_len(s, v) == wlen &&
           (wlen == 0 || memcmp(j_string_data(s, v), want, wlen) == 0);
}

/* Expects JR_OK + exact text for a one-argument host row. */
static void expect_str1(JState* s, const char* name, const char* arg,
                        const char* want) {
    size_t mark = j_root_mark(s);
    JValue a = js(s, arg);
    JValue out = j_value_null();
    j_root_push(s, &a);
    CHECK(call1(s, name, a, &out) == JR_OK);
    OK(str_is(s, out, want));
    j_root_restore(s, mark);
}

/* Expects JR_OK + exact bool for a one-argument host row. */
static void expect_bool1(JState* s, const char* name, const char* arg,
                         bool want) {
    size_t mark = j_root_mark(s);
    JValue a = js(s, arg);
    JValue out = j_value_null();
    j_root_push(s, &a);
    CHECK(call1(s, name, a, &out) == JR_OK);
    OK(out.tag == JV_BOOL && out.as.b == want);
    j_root_restore(s, mark);
}

/* Expects JR_OK + exact text for path.separator (no arguments). */
static void expect_separator(JState* s, const char* want) {
    size_t mark = j_root_mark(s);
    JValue out = j_value_null();
    j_root_push(s, &out);
    CHECK(call0(s, "path.separator", &out) == JR_OK);
    OK(str_is(s, out, want));
    j_root_restore(s, mark);
}

/* Expects JR_OK + exact text for path.relative (two arguments). */
static void expect_str2(JState* s, const char* name, const char* a_text,
                        const char* b_text, const char* want) {
    size_t mark = j_root_mark(s);
    JValue a = js(s, a_text);
    JValue b = js(s, b_text);
    JValue out = j_value_null();
    j_root_push(s, &a);
    j_root_push(s, &b);
    CHECK(call2(s, name, a, b, &out) == JR_OK);
    OK(str_is(s, out, want));
    j_root_restore(s, mark);
}

/* Expects JR_ERR_THROWN with the exact class/message for one argument. */
static void expect_throw_str1(JState* s, const char* name, const char* arg,
                              const char* cls_name, const char* msg) {
    size_t mark = j_root_mark(s);
    JValue a = js(s, arg);
    JValue out = j_value_float(-12345.0);
    j_root_push(s, &a);
    CHECK(call1(s, name, a, &out) == JR_ERR_THROWN);
    CHECK(j_value_is_throwable(out));
    {
        JValue cn = j_class_name(s, j_throwable_class(s, out));
        JValue m = j_throwable_message(s, out);
        OK(j_string_len(s, cn) == strlen(cls_name) &&
           memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) == 0);
        OK(j_string_len(s, m) == strlen(msg) &&
           memcmp(j_string_data(s, m), msg, strlen(msg)) == 0);
    }
    j_root_restore(s, mark);
}

/* Same, with an already-built JValue argument (NUL bytes, arrays, ...). */
static void expect_throw_val1(JState* s, const char* name, JValue a,
                              const char* cls_name, const char* msg) {
    size_t mark = j_root_mark(s);
    JValue out = j_value_float(-12345.0);
    j_root_push(s, &a);
    CHECK(call1(s, name, a, &out) == JR_ERR_THROWN);
    CHECK(j_value_is_throwable(out));
    {
        JValue cn = j_class_name(s, j_throwable_class(s, out));
        JValue m = j_throwable_message(s, out);
        OK(j_string_len(s, cn) == strlen(cls_name) &&
           memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) == 0);
        OK(j_string_len(s, m) == strlen(msg) &&
           memcmp(j_string_data(s, m), msg, strlen(msg)) == 0);
    }
    j_root_restore(s, mark);
}

static void expect_throw2(JState* s, const char* name, const char* a_text,
                          const char* b_text, const char* cls_name,
                          const char* msg) {
    size_t mark = j_root_mark(s);
    JValue a = js(s, a_text);
    JValue b = js(s, b_text);
    JValue out = j_value_float(-12345.0);
    j_root_push(s, &a);
    j_root_push(s, &b);
    CHECK(call2(s, name, a, b, &out) == JR_ERR_THROWN);
    CHECK(j_value_is_throwable(out));
    {
        JValue cn = j_class_name(s, j_throwable_class(s, out));
        JValue m = j_throwable_message(s, out);
        OK(j_string_len(s, cn) == strlen(cls_name) &&
           memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) == 0);
        OK(j_string_len(s, m) == strlen(msg) &&
           memcmp(j_string_data(s, m), msg, strlen(msg)) == 0);
    }
    j_root_restore(s, mark);
}

/* ---- group 1: registry anchors ---- */

static void test_registry_anchors(void) {
    static const struct {
        const char* name;
        uint32_t id;
        size_t arity;
        uint32_t caps;
    } want[15] = {
        {"path.join", 115u, 1u, J_HOST_CAP_PATH},
        {"path.normalize", 116u, 1u, J_HOST_CAP_PATH},
        {"path.basename", 117u, 1u, J_HOST_CAP_PATH},
        {"path.dirname", 118u, 1u, J_HOST_CAP_PATH},
        {"path.extname", 119u, 1u, J_HOST_CAP_PATH},
        {"path.stem", 120u, 1u, J_HOST_CAP_PATH},
        {"path.is_absolute", 121u, 1u, J_HOST_CAP_PATH},
        {"path.relative", 122u, 2u, J_HOST_CAP_PATH},
        {"path.separator", 123u, 0u, J_HOST_CAP_PATH},
        {"fs.temp_dir", 124u, 0u, J_HOST_CAP_FS},
        {"fs.temp_file", 125u, 1u, J_HOST_CAP_FS},
        {"fs.temp_directory", 126u, 1u, J_HOST_CAP_FS},
        {"fs.walk", 127u, 2u, J_HOST_CAP_FS},
        {"fs.copy_file", 128u, 3u, J_HOST_CAP_FS},
        {"fs.copy_tree", 129u, 3u, J_HOST_CAP_FS}
    };
    JState* s = new_core_state(false);
    size_t i;
    /* the frozen prefix keeps ids 1..114 unchanged (spot anchors) */
    CHECK(j_host_core_table[0].id == 1u);
    CHECK(strcmp(j_host_core_table[0].name, "fs.read_text") == 0);
    CHECK(j_host_core_table[99].id == 100u);
    CHECK(strcmp(j_host_core_table[99].name, "signal.snapshot") == 0);
    CHECK(j_host_core_table[111].id == 112u);
    CHECK(strcmp(j_host_core_table[111].name, "json.as_object") == 0);
    CHECK(j_host_core_table[112].id == 113u);
    CHECK(strcmp(j_host_core_table[112].name, "proc.run") == 0);
    CHECK(j_host_core_table[113].id == 114u);
    CHECK(strcmp(j_host_core_table[113].name, "proc.run_bytes") == 0);
    /* the append-only rows, in frozen order (9 path + 6 fs) */
    for (i = 0; i < 15; ++i) {
        const JHostBuiltinDesc* d = &j_host_core_table[114u + i];
        JValue h;
        CHECK(d->id == want[i].id);
        CHECK(strcmp(d->name, want[i].name) == 0);
        CHECK(d->arity == want[i].arity);
        CHECK(d->variadic == false);
        CHECK(d->caps == want[i].caps);
        h = jfn(s, want[i].name);
        CHECK(j_function_arity(s, h) == want[i].arity);
        CHECK(!j_function_is_variadic(s, h));
    }
    j_rt_free(s);
    printf("rtf_path registry anchors: OK\n");
}

/* ---- group 2/3: the frozen POSIX and Windows tables (contract 5.4) ----
 * Runs through the family-parameterized internal layer, so both rule
 * sets are verified on every platform. */

static void check_lex(int family, const char* in, const char* norm,
                      const char* base, const char* dir, const char* ext,
                      const char* stem, int absolute) {
    char* out = NULL;
    size_t out_len = 0;
    bool is_abs = false;
    CHECK(rtf_path_normalize(family, in, strlen(in), &out, &out_len) ==
          JR_OK);
    CHECK(out_len == strlen(norm));
    CHECK(memcmp(out, norm, out_len) == 0);
    rtf_path_free(out);
    CHECK(rtf_path_basename(family, in, strlen(in), &out, &out_len) == JR_OK);
    CHECK(out_len == strlen(base));
    CHECK(memcmp(out, base, out_len) == 0);
    rtf_path_free(out);
    CHECK(rtf_path_dirname(family, in, strlen(in), &out, &out_len) == JR_OK);
    CHECK(out_len == strlen(dir));
    CHECK(memcmp(out, dir, out_len) == 0);
    rtf_path_free(out);
    CHECK(rtf_path_extname(family, in, strlen(in), &out, &out_len) == JR_OK);
    CHECK(out_len == strlen(ext));
    CHECK(memcmp(out, ext, out_len) == 0);
    rtf_path_free(out);
    CHECK(rtf_path_stem(family, in, strlen(in), &out, &out_len) == JR_OK);
    CHECK(out_len == strlen(stem));
    CHECK(memcmp(out, stem, out_len) == 0);
    rtf_path_free(out);
    CHECK(rtf_path_is_absolute(family, in, strlen(in), &is_abs) == JR_OK);
    CHECK((is_abs ? 1 : 0) == absolute);
    g_checks++;
}

static void test_posix_table(void) {
    /* contract 5.4 POSIX table (normalize / basename / dirname / extname /
     * stem / is_absolute), in row order. */
    check_lex(RTP_FAMILY_POSIX, "", ".", "", ".", "", "", 0);
    check_lex(RTP_FAMILY_POSIX, ".", ".", ".", ".", "", ".", 0);
    check_lex(RTP_FAMILY_POSIX, "a/b/", "a/b", "b", "a", "", "b", 0);
    check_lex(RTP_FAMILY_POSIX, "a//b/../c", "a/c", "c", "a/b/..", "", "c", 0);
    check_lex(RTP_FAMILY_POSIX, "/", "/", "", "/", "", "", 1);
    check_lex(RTP_FAMILY_POSIX, "/a/b/../c", "/a/c", "c", "/a/b/..", "", "c",
              1);
    check_lex(RTP_FAMILY_POSIX, "../a", "../a", "a", "..", "", "a", 0);
    check_lex(RTP_FAMILY_POSIX, "a/../../b", "../b", "b", "a/../..", "", "b",
              0);
    check_lex(RTP_FAMILY_POSIX, "a", "a", "a", ".", "", "a", 0);
    check_lex(RTP_FAMILY_POSIX, ".bashrc", ".bashrc", ".bashrc", ".", "",
              ".bashrc", 0);
    check_lex(RTP_FAMILY_POSIX, "a.b.c", "a.b.c", "a.b.c", ".", ".c", "a.b",
              0);
    check_lex(RTP_FAMILY_POSIX, "a.", "a.", "a.", ".", ".", "a", 0);
    check_lex(RTP_FAMILY_POSIX, "..", "..", "..", ".", "", "..", 0);
    /* "/..": the contract 5.4 table cell says basename "" but 5.3.2's raw
     * rule (and its own "a/.." example, and this row's dirname "/") give
     * ".." -- the raw-component reading is implemented and the table cell
     * reported to the captain as an errata candidate (deviation note). */
    check_lex(RTP_FAMILY_POSIX, "/..", "/", "..", "/", "", "..", 1);
    /* POSIX-only details (contract 5.2): "//" collapses, backslash is an
     * ordinary character, "~" is not expanded, no 4096 limit applies. */
    check_lex(RTP_FAMILY_POSIX, "//a", "/a", "a", "/", "", "a", 1);
    check_lex(RTP_FAMILY_POSIX, "a\\b", "a\\b", "a\\b", ".", "", "a\\b", 0);
    check_lex(RTP_FAMILY_POSIX, "~/x", "~/x", "x", "~", "", "x", 0);
    check_lex(RTP_FAMILY_POSIX, "a/./b", "a/b", "b", "a/.", "", "b", 0);
    check_lex(RTP_FAMILY_POSIX, "...", "...", "...", ".", "", "...", 0);
    printf("rtf_path POSIX table: OK\n");
}

static void test_windows_table(void) {
    /* contract 5.4 Windows table (results with single backslashes). */
    check_lex(RTP_FAMILY_WINDOWS, "C:\\a\\..\\b", "C:\\b", "b", "C:\\a\\..",
              "", "b", 1);
    check_lex(RTP_FAMILY_WINDOWS, "C:/a/b/", "C:\\a\\b", "b", "C:\\a", "", "b",
              1);
    check_lex(RTP_FAMILY_WINDOWS, "C:\\", "C:\\", "", "C:\\", "", "", 1);
    check_lex(RTP_FAMILY_WINDOWS, "\\a\\b", "\\a\\b", "b", "\\a", "", "b", 0);
    check_lex(RTP_FAMILY_WINDOWS, "\\\\server\\share\\a\\..\\b",
              "\\\\server\\share\\b", "b", "\\\\server\\share\\a\\..", "",
              "b", 1);
    check_lex(RTP_FAMILY_WINDOWS, "\\\\server\\share", "\\\\server\\share",
              "", "\\\\server\\share", "", "", 1);
    check_lex(RTP_FAMILY_WINDOWS, "a\\b.tar.gz", "a\\b.tar.gz", "b.tar.gz",
              "a", ".gz", "b.tar", 0);
    check_lex(RTP_FAMILY_WINDOWS, "..", "..", "..", ".", "", "..", 0);
    check_lex(RTP_FAMILY_WINDOWS, "a/./b", "a\\b", "b", "a\\.", "", "b", 0);
    check_lex(RTP_FAMILY_WINDOWS, "c:/x", "c:\\x", "x", "c:\\", "", "x", 1);
    printf("rtf_path Windows table: OK\n");
}

/* ---- group 4: unsupported shapes (contract 5.2 / 5.3.5) ---- */

static void check_unsupported(int family, const char* in, int absolute) {
    char* out = NULL;
    size_t out_len = 0;
    bool is_abs = false;
    CHECK(rtf_path_is_absolute(family, in, strlen(in), &is_abs) == JR_OK);
    CHECK((is_abs ? 1 : 0) == absolute);
    CHECK(rtf_path_normalize(family, in, strlen(in), &out, &out_len) ==
          JR_ERR_BAD_ARG);
    CHECK(rtf_path_basename(family, in, strlen(in), &out, &out_len) ==
          JR_ERR_BAD_ARG);
    CHECK(rtf_path_dirname(family, in, strlen(in), &out, &out_len) ==
          JR_ERR_BAD_ARG);
    CHECK(rtf_path_extname(family, in, strlen(in), &out, &out_len) ==
          JR_ERR_BAD_ARG);
    CHECK(rtf_path_stem(family, in, strlen(in), &out, &out_len) ==
          JR_ERR_BAD_ARG);
    CHECK(rtf_path_relative(family, in, strlen(in), "/", 1u, &out,
                            &out_len) == JR_ERR_BAD_ARG);
    CHECK(rtf_path_relative(family, "/", 1u, in, strlen(in), &out,
                            &out_len) == JR_ERR_BAD_ARG);
    g_checks++;
}

static void test_unsupported_shapes(void) {
    /* Windows family: drive-relative, device namespace, malformed UNC. */
    check_unsupported(RTP_FAMILY_WINDOWS, "C:foo", 0);
    check_unsupported(RTP_FAMILY_WINDOWS, "C:", 0);
    check_unsupported(RTP_FAMILY_WINDOWS, "C:foo\\bar", 0);
    check_unsupported(RTP_FAMILY_WINDOWS, "\\\\?\\C:\\a", 1);
    check_unsupported(RTP_FAMILY_WINDOWS, "\\\\.\\C:\\x", 1);
    check_unsupported(RTP_FAMILY_WINDOWS, "//?/C:/a", 1);
    check_unsupported(RTP_FAMILY_WINDOWS, "\\\\server", 0);
    check_unsupported(RTP_FAMILY_WINDOWS, "\\\\", 0);
    check_unsupported(RTP_FAMILY_WINDOWS, "\\\\\\", 0);
    check_unsupported(RTP_FAMILY_WINDOWS, "\\\\\\a", 0);
    check_unsupported(RTP_FAMILY_WINDOWS, "\\\\server\\", 0);
    /* a doubled separator after a valid share is a supported shape */
    {
        char* out = NULL;
        size_t ol = 0;
        bool b = false;
        CHECK(rtf_path_is_absolute(RTP_FAMILY_WINDOWS,
                                   "\\\\server\\share\\\\a", 17u, &b) ==
              JR_OK);
        CHECK(b);
        CHECK(rtf_path_normalize(RTP_FAMILY_WINDOWS, "\\\\server\\share\\\\a",
                                 17u, &out, &ol) == JR_OK);
        CHECK(ol == 16u && memcmp(out, "\\\\server\\share\\a", 16u) == 0);
        rtf_path_free(out);
        g_checks++;
    }
    /* '?' without a following separator is contract rule 6 "other ->
     * relative": ordinary components, leading separators collapse. */
    {
        char* out = NULL;
        size_t out_len = 0;
        bool b = true;
        CHECK(rtf_path_is_absolute(RTP_FAMILY_WINDOWS, "\\\\?x", 4, &b) ==
              JR_OK);
        CHECK(!b);
        CHECK(rtf_path_normalize(RTP_FAMILY_WINDOWS, "\\\\?x", 4, &out,
                                 &out_len) == JR_OK);
        CHECK(out_len == 2 && memcmp(out, "?x", 2) == 0);
        rtf_path_free(out);
        g_checks++;
    }
    /* is_absolute boundaries: mixed separators, drive case, non-letter. */
    {
        bool b = true;
        CHECK(rtf_path_is_absolute(RTP_FAMILY_WINDOWS, "c:/a", 4, &b) ==
              JR_OK);
        CHECK(b);
        CHECK(rtf_path_is_absolute(RTP_FAMILY_WINDOWS, "X:", 2, &b) == JR_OK);
        CHECK(!b);
        CHECK(rtf_path_is_absolute(RTP_FAMILY_WINDOWS, "1:/a", 4, &b) ==
              JR_OK);
        CHECK(!b);
        CHECK(rtf_path_is_absolute(RTP_FAMILY_WINDOWS, "", 0, &b) == JR_OK);
        CHECK(!b);
        CHECK(rtf_path_is_absolute(RTP_FAMILY_WINDOWS, "/", 1u, &b) == JR_OK);
        CHECK(!b);
        CHECK(rtf_path_is_absolute(RTP_FAMILY_POSIX, "/", 1u, &b) == JR_OK);
        CHECK(b);
        CHECK(rtf_path_is_absolute(RTP_FAMILY_POSIX, "//a", 3u, &b) == JR_OK);
        CHECK(b);
        g_checks++;
    }
    printf("rtf_path unsupported shapes: OK\n");
}

/* ---- group 5: join / relative / separator via host rows ---- */

static void expect_join(JState* s, const char** parts, size_t n,
                        const char* want) {
    size_t mark = j_root_mark(s);
    JValue arr = j_array_new(s);
    JValue out = j_value_null();
    size_t i;
    j_root_push(s, &arr);
    for (i = 0; i < n; ++i) {
        JValue p = js(s, parts[i]);
        j_root_push(s, &p);
        j_array_push(s, arr, p);
        j_root_restore(s, mark);
    }
    CHECK(call1(s, "path.join", arr, &out) == JR_OK);
    OK(str_is(s, out, want));
    j_root_restore(s, mark);
}

static void test_join_rules(void) {
    JState* s = new_core_state(false);
    /* family-independent semantics of the empty parts (contract 5.1) */
    {
        const char* p[1] = {""};
        expect_join(s, p, 0, "");
        expect_join(s, p, 1, "");
    }
    {
        const char* p[2] = {"", ""};
        expect_join(s, p, 2, "");
    }
    {
        const char* p[2] = {"", "a"};
        expect_join(s, p, 2, "a");
    }
    {
        const char* p[2] = {"a", ""};
        expect_join(s, p, 2, "a");
    }
    {
        const char* p[2] = {"a", ".."};
        expect_join(s, p, 2, ".");
    }
    if (jpl_platform() == JPL_PLATFORM_POSIX) {
        const char* p1[2] = {"a/", "/b"};
        const char* p2[2] = {"a", "/b"};
        expect_join(s, p1, 2, "a/b");
        expect_join(s, p2, 2, "a/b"); /* no absolute reset */
    } else {
        const char* p1[2] = {"a/", "\\b"};
        expect_join(s, p1, 2, "a\\b");
        /* the Windows join keeps a mid-string drive letter verbatim
         * (no special semantics, no error; contract 5.1) */
        {
            const char* p2[2] = {"a", "C:\\b"};
            expect_join(s, p2, 2, "a\\C:\\b");
        }
    }
    /* join([x]) normalizes the single element */
    if (jpl_platform() == JPL_PLATFORM_WINDOWS) {
        const char* p[1] = {"C:/a/b/"};
        expect_join(s, p, 1, "C:\\a\\b");
    } else {
        const char* p[1] = {"a//b/../c"};
        expect_join(s, p, 1, "a/c");
    }
    /* join rejects NUL inside any element (PA-08) */
    {
        size_t mark = j_root_mark(s);
        JValue arr = j_array_new(s);
        char nul_str[4];
        j_root_push(s, &arr);
        memcpy(nul_str, "a\0b", 4);
        j_array_push(s, arr, jsn(s, nul_str, 3));
        expect_throw_val1(s, "path.join", arr, "HostBadArg",
                          "path.join: bad-arg");
        j_root_restore(s, mark);
    }
    /* non-Array arg -> internal BAD_TAG, *out untouched */
    {
        JValue out = j_value_float(-12345.0);
        CHECK(call1(s, "path.join", j_value_int(7), &out) == JR_ERR_BAD_TAG);
        OK(out.tag == JV_FLOAT && out.as.f == -12345.0);
    }
    /* non-String element -> internal BAD_TAG */
    {
        size_t mark = j_root_mark(s);
        JValue arr = j_array_new(s);
        JValue out = j_value_float(-12345.0);
        j_root_push(s, &arr);
        j_array_push(s, arr, j_value_int(1));
        {
            JValue fn = jfn(s, "path.join");
            JValue args[1];
            args[0] = arr;
            CHECK(j_function_call(s, fn, args, 1, &out) == JR_ERR_BAD_TAG);
            OK(out.tag == JV_FLOAT && out.as.f == -12345.0);
        }
        j_root_restore(s, mark);
    }
    j_rt_free(s);
    printf("rtf_path join rules: OK\n");
}

static void test_relative_rules(void) {
    JState* s = new_core_state(false);
    if (jpl_platform() == JPL_PLATFORM_POSIX) {
        expect_str2(s, "path.relative", "/a/b", "/a/b/c", "c");
        expect_str2(s, "path.relative", "/a/b", "/a", "..");
        expect_str2(s, "path.relative", "/a", "/", "..");
        expect_str2(s, "path.relative", "/", "/a/b", "a/b");
        expect_str2(s, "path.relative", "/a/b", "/a/b", ".");
        expect_str2(s, "path.relative", "/a/b/../c", "/a/c/d", "d");
        expect_str2(s, "path.relative", "/a", "/b", "../b");
        expect_str2(s, "path.relative", "/a/b/c/..", "/a/b/x", "x");
        expect_throw2(s, "path.relative", "a", "/a", "HostBadArg",
                      "path.relative: bad-arg");
        expect_throw2(s, "path.relative", "", "", "HostBadArg",
                      "path.relative: bad-arg");
    } else {
        expect_str2(s, "path.relative", "C:\\a\\b", "C:\\a\\c", "..\\c");
        expect_str2(s, "path.relative", "C:\\a", "c:\\a\\b", "b");
        expect_str2(s, "path.relative", "C:\\a\\b", "C:\\a\\b", ".");
        expect_str2(s, "path.relative", "C:\\x\\..\\y", "C:\\y\\z", "z");
        expect_str2(s, "path.relative", "\\\\server\\share\\a",
                    "\\\\SERVER\\share\\b", "..\\b");
        expect_str2(s, "path.relative", "\\\\srv\\sh\\a", "\\\\srv\\sh\\a",
                    ".");
        expect_throw2(s, "path.relative", "C:\\a", "D:\\a", "HostBadArg",
                      "path.relative: bad-arg");
        expect_throw2(s, "path.relative", "/a", "/b", "HostBadArg",
                      "path.relative: bad-arg");
        expect_throw2(s, "path.relative", "\\a", "\\b", "HostBadArg",
                      "path.relative: bad-arg");
        expect_throw2(s, "path.relative", "a", "b", "HostBadArg",
                      "path.relative: bad-arg");
        expect_throw2(s, "path.relative", "C:foo", "C:\\a", "HostBadArg",
                      "path.relative: bad-arg");
    }
    /* internal layer: both families regardless of the host platform */
    {
        char* out = NULL;
        size_t ol = 0;
        CHECK(rtf_path_relative(RTP_FAMILY_POSIX, "/a", 2u, "/a/b", 4u, &out,
                                &ol) == JR_OK);
        CHECK(ol == 1 && out[0] == 'b');
        rtf_path_free(out);
        CHECK(rtf_path_relative(RTP_FAMILY_WINDOWS, "C:\\a\\b", 6u, "C:\\a",
                                4u, &out, &ol) == JR_OK);
        CHECK(ol == 2 && memcmp(out, "..", 2) == 0);
        rtf_path_free(out);
        g_checks++;
    }
    j_rt_free(s);
    printf("rtf_path relative rules: OK\n");
}

static void test_host_rows_basic(void) {
    JState* s = new_core_state(false);
    if (jpl_platform() == JPL_PLATFORM_POSIX) {
        expect_str1(s, "path.normalize", "", ".");
        expect_str1(s, "path.normalize", "a/b/", "a/b");
        expect_str1(s, "path.normalize", "a//b/../c", "a/c");
        expect_str1(s, "path.normalize", "/", "/");
        expect_str1(s, "path.normalize", "/a/b/../c", "/a/c");
        expect_str1(s, "path.normalize", "../a", "../a");
        expect_str1(s, "path.normalize", "a/../../b", "../b");
        expect_str1(s, "path.basename", "a/b/", "b");
        expect_str1(s, "path.basename", "/", "");
        expect_str1(s, "path.basename", "", "");
        expect_str1(s, "path.basename", ".", ".");
        expect_str1(s, "path.basename", "..", "..");
        expect_str1(s, "path.basename", "a/..", "..");
        expect_str1(s, "path.dirname", "a/b", "a");
        expect_str1(s, "path.dirname", "a", ".");
        expect_str1(s, "path.dirname", "", ".");
        expect_str1(s, "path.dirname", ".", ".");
        expect_str1(s, "path.dirname", "..", ".");
        expect_str1(s, "path.dirname", "a/..", "a");
        expect_str1(s, "path.dirname", "a//b", "a");
        expect_str1(s, "path.dirname", "a/./b", "a/.");
        expect_str1(s, "path.dirname", "/a/b", "/a");
        expect_str1(s, "path.dirname", "/a", "/");
        expect_str1(s, "path.dirname", "/", "/");
        expect_str1(s, "path.extname", "a.b.c", ".c");
        expect_str1(s, "path.extname", ".bashrc", "");
        expect_str1(s, "path.extname", "a..b", ".b");
        expect_str1(s, "path.extname", "a.", ".");
        expect_str1(s, "path.extname", "..", "");
        expect_str1(s, "path.extname", "a/b.tar.gz", ".gz");
        expect_str1(s, "path.extname", "", "");
        expect_str1(s, "path.stem", "a.b.c", "a.b");
        expect_str1(s, "path.stem", ".bashrc", ".bashrc");
        expect_str1(s, "path.stem", "a..b", "a.");
        expect_str1(s, "path.stem", "a.", "a");
        expect_str1(s, "path.stem", "..", "..");
        expect_str1(s, "path.stem", "a/b.tar.gz", "b.tar");
        expect_str1(s, "path.stem", "", "");
        expect_separator(s, "/");
        expect_bool1(s, "path.is_absolute", "/a/b", true);
        expect_bool1(s, "path.is_absolute", "a/b", false);
        expect_bool1(s, "path.is_absolute", "", false);
    } else {
        expect_str1(s, "path.normalize", "C:\\a\\..\\b", "C:\\b");
        expect_str1(s, "path.normalize", "C:/a/b/", "C:\\a\\b");
        expect_str1(s, "path.normalize", "C:\\", "C:\\");
        expect_str1(s, "path.normalize", "\\a\\b", "\\a\\b");
        expect_str1(s, "path.normalize", "\\\\server\\share\\a\\..\\b",
                    "\\\\server\\share\\b");
        expect_str1(s, "path.normalize", "\\\\server\\share",
                    "\\\\server\\share");
        expect_str1(s, "path.basename", "C:\\", "");
        expect_str1(s, "path.basename", "\\\\server\\share\\", "");
        expect_str1(s, "path.basename", "\\\\server\\share\\a", "a");
        expect_str1(s, "path.dirname", "C:\\a\\b", "C:\\a");
        expect_str1(s, "path.dirname", "C:/a", "C:\\");
        expect_str1(s, "path.dirname", "C:\\", "C:\\");
        expect_str1(s, "path.dirname", "\\\\server\\share\\a",
                    "\\\\server\\share");
        expect_str1(s, "path.dirname", "\\\\server\\share",
                    "\\\\server\\share");
        expect_str1(s, "path.dirname", "\\a", "\\");
        expect_str1(s, "path.extname", "a\\b.tar.gz", ".gz");
        expect_str1(s, "path.stem", "a\\b.tar.gz", "b.tar");
        expect_separator(s, "\\");
        expect_bool1(s, "path.is_absolute", "C:\\a", true);
        expect_bool1(s, "path.is_absolute", "\\\\s\\h\\x", true);
        expect_bool1(s, "path.is_absolute", "\\a\\b", false);
        expect_bool1(s, "path.is_absolute", "C:foo", false);
        expect_bool1(s, "path.is_absolute", "", false);
    }
    /* NUL -> bad-arg on every row that accepts a path (PA-08), including
     * is_absolute (which never maps NUL to a bool answer). */
    {
        size_t mark = j_root_mark(s);
        char nul[4];
        JValue a;
        memcpy(nul, "a\0b", 4);
        a = jsn(s, nul, 3);
        j_root_push(s, &a);
        expect_throw_val1(s, "path.normalize", a, "HostBadArg",
                          "path.normalize: bad-arg");
        expect_throw_val1(s, "path.basename", a, "HostBadArg",
                          "path.basename: bad-arg");
        expect_throw_val1(s, "path.dirname", a, "HostBadArg",
                          "path.dirname: bad-arg");
        expect_throw_val1(s, "path.extname", a, "HostBadArg",
                          "path.extname: bad-arg");
        expect_throw_val1(s, "path.stem", a, "HostBadArg",
                          "path.stem: bad-arg");
        expect_throw_val1(s, "path.is_absolute", a, "HostBadArg",
                          "path.is_absolute: bad-arg");
        j_root_restore(s, mark);
    }
    /* non-String argument on a typed row -> internal BAD_TAG */
    {
        JValue out = j_value_float(-12345.0);
        CHECK(call1(s, "path.normalize", j_value_int(1), &out) ==
              JR_ERR_BAD_TAG);
        OK(out.tag == JV_FLOAT && out.as.f == -12345.0);
    }
    /* Windows-host rows: unsupported shapes throw bad-arg (PA-07) */
    if (jpl_platform() == JPL_PLATFORM_WINDOWS) {
        expect_throw_str1(s, "path.normalize", "C:foo", "HostBadArg",
                          "path.normalize: bad-arg");
        expect_throw_str1(s, "path.basename", "\\\\?\\C:\\a", "HostBadArg",
                          "path.basename: bad-arg");
        expect_throw_str1(s, "path.dirname", "\\\\server", "HostBadArg",
                          "path.dirname: bad-arg");
        expect_throw_str1(s, "path.stem", "\\\\\\a", "HostBadArg",
                          "path.stem: bad-arg");
        expect_throw2(s, "path.relative", "C:", "C:\\a", "HostBadArg",
                      "path.relative: bad-arg");
    }
    j_rt_free(s);
    printf("rtf_path host rows: OK\n");
}

/* ---- group 6: long input + GC stress (PA-09 / PA-11) ---- */

static void test_long_and_gc(void) {
    JState* s = new_core_state(false);
    size_t i;
    size_t n = 1024u * 1024u;
    char* big = (char*)malloc(n + 1u);
    CHECK(big != NULL);
    for (i = 0; i < n; ++i) {
        big[i] = (i % 64u == 63u) ? '/' : 'a';
    }
    big[n] = '\0';
    {
        char* out = NULL;
        size_t ol = 0;
        CHECK(rtf_path_normalize(RTP_FAMILY_POSIX, big, n, &out, &ol) ==
          JR_OK);
        /* isolated separators survive; only the trailing one is stripped */
        CHECK(ol == n - 1u);
        CHECK(out[0] == 'a' && out[ol - 1] == 'a');
        rtf_path_free(out);
    }
    free(big);
    /* host rows with a ~1 MiB String under GC stress */
    {
        size_t mark = j_root_mark(s);
        char* big2 = (char*)malloc(n + 1u);
        JValue strv;
        JValue out = j_value_null();
        CHECK(big2 != NULL);
        /* valid UTF-8: "z/z/...z/" pairs */
        for (i = 0; i < n; ++i) {
            big2[i] = (i % 2u == 1u) ? '/' : 'z';
        }
        big2[n] = '\0';
        strv = jsn(s, big2, n);
        j_root_push(s, &strv);
        j_gc_set_stress(s, true);
        CHECK(call1(s, "path.normalize", strv, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && j_string_len(s, out) == n - 1u);
        CHECK(call1(s, "path.basename", strv, &out) == JR_OK);
        OK(str_is(s, out, "z"));
        CHECK(call1(s, "path.is_absolute", strv, &out) == JR_OK);
        OK(out.tag == JV_BOOL && out.as.b == false);
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        free(big2);
    }
    /* join + relative under stress */
    {
        size_t mark = j_root_mark(s);
        const char* parts[3] = {"/tmp", "x", ".."};
        JValue arr = j_array_new(s);
        JValue out = j_value_null();
        j_root_push(s, &arr);
        j_root_push(s, &out);
        for (i = 0; i < 3; ++i) {
            size_t m2 = j_root_mark(s);
            JValue p = js(s, parts[i]);
            j_root_push(s, &p);
            j_array_push(s, arr, p);
            j_root_restore(s, m2);
        }
        j_gc_set_stress(s, true);
        CHECK(call1(s, "path.join", arr, &out) == JR_OK);
        /* /tmp/x/.. -> /tmp (POSIX) or \tmp (Windows root-relative) */
        OK(str_is(s, out, "/tmp") || str_is(s, out, "\\tmp") ||
           str_is(s, out, "."));
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
    }
    j_rt_free(s);
    printf("rtf_path long+gc: OK\n");
}

/* two-JState isolation for the registry bindings */
static void test_two_states(void) {
    JState* a = new_core_state(false);
    JState* b = new_core_state(false);
    JValue ha = jfn(a, "path.normalize");
    JValue hb = jfn(b, "path.normalize");
    CHECK(ha.as.ptr != hb.as.ptr);
    j_rt_free(a);
    j_rt_free(b);
    g_checks++;
    printf("rtf_path two states: OK\n");
}

int main(void) {
    test_registry_anchors();
    test_posix_table();
    test_windows_table();
    test_unsupported_shapes();
    test_join_rules();
    test_relative_rules();
    test_host_rows_basic();
    test_long_and_gc();
    test_two_states();
    printf("test_rtf_path: %d checks passed\n", g_checks);
    return 0;
}
