/* Runtime Foundations std.process — C-layer white-box tests for the two
 * append-only host rows ids 113..114 (proc.run / proc.run_bytes), contract
 * docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md section 4 and the P group of
 * section 12.3.
 *
 * The child process is the small helper built next to this binary
 * (rtf_proc_helper.c, see its mode list).  No system tool is required.
 *
 * Groups:
 *   registry anchors (append-only rows, counts 114/9/123, ABI 1, limits)
 *   argv byte-exact echo (spaces, quotes, backslashes, empty, Unicode/CJK,
 *   emoji, tabs/newlines, shell metacharacters), argv[0] text preserved
 *   exit codes 0/1/7/42/255, non-zero is not an error
 *   stdin text (NUL/CJK/emoji/CRLF), null and empty, echo-stdin round trip
 *   run_bytes binary stdin 0..255 and arbitrary binary output (invalid UTF-8)
 *   run text strict UTF-8 (truncated / lone 0xFF / invalid on stderr with exit
 *   code 0 / partial invalid on timeout)
 *   cwd: inherit, absolute, relative, file -> bad-arg, missing -> not-found,
 *   parent cwd unchanged
 *   env: inherit, {} empty, exact replacement, dump-env byte listing,
 *   invalid keys/values, case-duplicate on Windows, >1 MiB -> range
 *   PATH / program resolution: bare name via child PATH, missing PATH,
 *   quoted PATH entries, absolute and relative path forms, directory ->
 *   io, .cmd/.bat -> io (Windows), non-executable -> io (POSIX),
 *   extension-less ".exe" probe (Windows), POSIX empty PATH entry = cwd
 *   timeout: sleep 5000 + 150 ms -> timed_out/-1; 0 = unlimited; 1 legal;
 *   negative / > max -> range; partial output preserved; invalid partial
 *   UTF-8 on timeout -> invalid-utf8; fast exit never mis-reported
 *   large output: 8 MiB + 8 MiB alternating; 16 MiB + 16 MiB boundary ok;
 *   16 MiB + 1 on either stream -> range; duplex (stdin 8 MiB echoed while
 *   writing 8 MiB stdout + 8 MiB stderr) without deadlock; stdin 16 MiB
 *   ok / 16 MiB + 1 -> range (not started)
 *   early stdin close (EPIPE tolerated), interleaved streams separated
 *   grandchild holding the pipe: timeout path bounded; normal path drains
 *   argument errors (empty argv, NUL, 4097 args, >1 MiB argv, timeout
 *   range, stdin byte domain, stdin non-integer tag) with exact Host class
 *   and message, and *out untouched on internal failure channels
 *   GC stress over success/error/timeout with auto GC + stress collection
 *   repeated calls (100 rounds) without handle/fd growth
 *
 * Non-stress groups run with the automatic GC disabled (like
 * test_rtf_json.c); the stress group re-checks full rooting. */

#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS
#endif

#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "host_builtins.h"

/* ---- compile-time anchors (append-only std.process batch) ---- */

_Static_assert(J_HOST_ABI_VERSION == 1u, "host ABI version stays 1");
_Static_assert(J_HOST_BUILTIN_COUNT == 148u,
               "Runtime Foundations t3: 100 frozen + 12 json + 2 std.process"
               " rows + 9 std.path rows + 6 std.fs rows + 10 std.log rows"
               " + 9 std.random rows");
_Static_assert(J_HOST_CLASS_COUNT == 9u, "no new Host class");
_Static_assert(J_HOST_REGISTRY_SLOTS == 157u, "148 builtins + 9 classes");
_Static_assert(J_HOST_CAP_PROC == (1u << 2), "existing J_HOST_CAP_PROC bit");
_Static_assert(J_HOST_CAP_JSON == (1u << 9), "earlier cap bit unchanged");
_Static_assert(J_PROC_MAX_ARGS == 4096, "J_PROC_MAX_ARGS");
_Static_assert(J_PROC_MAX_ARGV_BYTES == ((size_t)1 << 20), "argv cap 1 MiB");
_Static_assert(J_PROC_MAX_ENV_BYTES == ((size_t)1 << 20), "env cap 1 MiB");
_Static_assert(J_PROC_MAX_STDIN_BYTES == ((size_t)1 << 24), "stdin cap 16 MiB");
_Static_assert(J_PROC_MAX_CAPTURE_BYTES == ((size_t)1 << 24), "capture cap 16 MiB");
_Static_assert(J_PROC_TIMEOUT_MAX_MS == 2147483647, "timeout max");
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

/* Build an Array[String] from C strings.  The array is rooted while the
 * element strings are allocated (safe under GC stress). */
static JValue sarr(JState* s, size_t n, ...) {
    va_list ap;
    size_t i;
    size_t mark = j_root_mark(s);
    JValue a = j_array_new(s);
    j_root_push(s, &a);
    va_start(ap, n);
    for (i = 0; i < n; ++i) {
        const char* t = va_arg(ap, const char*);
        JValue v;
        CHECK(j_string_new(s, t, strlen(t), &v) == JR_OK);
        j_array_push(s, a, v);
    }
    va_end(ap);
    j_root_restore(s, mark);
    return a;
}

/* Call proc.run / proc.run_bytes with five already-built args. */
static JResult proc_call5(JState* s, const char* builtin, const JValue* args,
                          JValue* out) {
    JValue fn = jfn(s, builtin);
    return j_function_call(s, fn, args, 5, out);
}

static JResult call_text(JState* s, JValue argv, JValue cwd, JValue env,
                         JValue in, int64_t timeout, JValue* out) {
    JValue args[5];
    args[0] = argv;
    args[1] = cwd;
    args[2] = env;
    args[3] = in;
    args[4] = j_value_int(timeout);
    return proc_call5(s, "proc.run", args, out);
}

static JResult call_bytes(JState* s, JValue argv, JValue cwd, JValue env,
                          JValue in, int64_t timeout, JValue* out) {
    JValue args[5];
    args[0] = argv;
    args[1] = cwd;
    args[2] = env;
    args[3] = in;
    args[4] = j_value_int(timeout);
    return proc_call5(s, "proc.run_bytes", args, out);
}

static bool throwable_is(JState* s, JValue thr, const char* cls_name,
                         const char* msg) {
    JValue cls;
    JValue cn;
    JValue m;
    if (!j_value_is_throwable(thr)) return false;
    cls = j_throwable_class(s, thr);
    cn = j_class_name(s, cls);
    if (j_string_len(s, cn) != strlen(cls_name) ||
        memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) != 0) {
        return false;
    }
    m = j_throwable_message(s, thr);
    if (j_string_len(s, m) != strlen(msg) ||
        memcmp(j_string_data(s, m), msg, strlen(msg)) != 0) {
        return false;
    }
    return true;
}

/* Call `builtin` with args; require JR_ERR_THROWN with exact class+message. */
static void expect_throw(JState* s, const char* builtin, JValue argv,
                         JValue cwd, JValue env, JValue in, int64_t timeout,
                         const char* cls_name, const char* msg) {
    JValue args[5];
    JValue out;
    JResult rc;
    args[0] = argv;
    args[1] = cwd;
    args[2] = env;
    args[3] = in;
    args[4] = j_value_int(timeout);
    out = j_value_float(-7.5);
    rc = proc_call5(s, builtin, args, &out);
    if (rc != JR_ERR_THROWN) {
        fprintf(stderr, "expected throw %s / %s, got rc=%d\n", cls_name, msg,
                (int)rc);
        exit(1);
    }
    CHECK(j_value_is_throwable(out));
    if (!throwable_is(s, out, cls_name, msg)) {
        JValue m = j_throwable_message(s, out);
        fprintf(stderr, "wrong throwable: want %s: %s; got: %.*s\n", cls_name,
                msg, (int)j_string_len(s, m), j_string_data(s, m));
        exit(1);
    }
    g_checks++;
}

/* ---- helper process path ---- */

static char* g_helper = NULL;

#if defined(_WIN32)
static wchar_t* u8_to_w(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t* w;
    if (n <= 0) return NULL;
    w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (w == NULL) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) != n) {
        free(w);
        return NULL;
    }
    return w;
}

static char* w_to_u8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char* out;
    if (n <= 0) return NULL;
    out = (char*)malloc((size_t)n);
    if (out == NULL) return NULL;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL) != n) {
        free(out);
        return NULL;
    }
    return out;
}
#endif

static void init_helper(const char* argv0) {
    const char* env = getenv("RTF_PROC_HELPER");
    char buf[4096];
    if (env != NULL && env[0] != '\0') {
        g_helper = (char*)malloc(strlen(env) + 1);
        CHECK(g_helper != NULL);
        strcpy(g_helper, env);
        return;
    }
    {
        const char* slash = strrchr(argv0, '/');
        const char* bslash = strrchr(argv0, '\\');
        const char* cut = slash;
        size_t dirlen;
        if (bslash != NULL && (cut == NULL || bslash > cut)) cut = bslash;
        CHECK(cut != NULL);
        dirlen = (size_t)(cut - argv0);
        CHECK(dirlen + 64 < sizeof(buf));
        memcpy(buf, argv0, dirlen);
        buf[dirlen] = '\0';
#if defined(_WIN32)
        strcat(buf, "\\rtf_proc_helper.exe");
#else
        strcat(buf, "/rtf_proc_helper");
#endif
        g_helper = (char*)malloc(strlen(buf) + 1);
        CHECK(g_helper != NULL);
        strcpy(g_helper, buf);
    }
}

static uint64_t now_ms(void) {
#if defined(_WIN32)
    return (uint64_t)GetTickCount64();
#else
    {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
    }
#endif
}

/* Extract stdout/stderr text of a successful proc.run tuple; returns the
 * tuple element (the tuple must stay rooted / GC disabled around this). */
static void check_text_tuple(JState* s, JValue out, int64_t want_code,
                             bool want_timed_out, const char* want_out,
                             size_t want_out_len, const char* want_err,
                             size_t want_err_len) {
    JValue so;
    JValue se;
    CHECK(out.tag == JV_TUPLE);
    CHECK(j_tuple_len(s, out) == 4u);
    CHECK(j_tuple_get(s, out, 0).tag == JV_INT);
    CHECK(j_tuple_get(s, out, 1).tag == JV_BOOL);
    so = j_tuple_get(s, out, 2);
    se = j_tuple_get(s, out, 3);
    CHECK(so.tag == JV_STRING);
    CHECK(se.tag == JV_STRING);
    CHECK(j_tuple_get(s, out, 0).as.i == want_code);
    CHECK(j_tuple_get(s, out, 1).as.b == want_timed_out);
    CHECK(j_string_len(s, so) == want_out_len);
    CHECK(j_string_len(s, se) == want_err_len);
    if (want_out_len != 0) {
        CHECK(memcmp(j_string_data(s, so), want_out, want_out_len) == 0);
    }
    if (want_err_len != 0) {
        CHECK(memcmp(j_string_data(s, se), want_err, want_err_len) == 0);
    }
}

static void check_bytes_tuple(JState* s, JValue out, int64_t want_code,
                              bool want_timed_out, const unsigned char* want_out,
                              size_t want_out_len,
                              const unsigned char* want_err,
                              size_t want_err_len) {
    JValue ao;
    JValue ae;
    JArray* a;
    JArray* e;
    size_t i;
    CHECK(out.tag == JV_TUPLE);
    CHECK(j_tuple_len(s, out) == 4u);
    CHECK(j_tuple_get(s, out, 0).tag == JV_INT);
    CHECK(j_tuple_get(s, out, 1).tag == JV_BOOL);
    ao = j_tuple_get(s, out, 2);
    ae = j_tuple_get(s, out, 3);
    CHECK(ao.tag == JV_ARRAY);
    CHECK(ae.tag == JV_ARRAY);
    CHECK(j_tuple_get(s, out, 0).as.i == want_code);
    CHECK(j_tuple_get(s, out, 1).as.b == want_timed_out);
    a = (JArray*)ao.as.ptr;
    e = (JArray*)ae.as.ptr;
    CHECK(a->len == want_out_len);
    CHECK(e->len == want_err_len);
    for (i = 0; i < want_out_len; ++i) {
        CHECK(a->items[i].tag == JV_INT);
        CHECK(a->items[i].as.i == (int64_t)want_out[i]);
    }
    for (i = 0; i < want_err_len; ++i) {
        CHECK(e->items[i].tag == JV_INT);
        CHECK(e->items[i].as.i == (int64_t)want_err[i]);
    }
    g_checks++;
}

/* ======================================================================== */
/* group 1: registry anchors                                                 */
/* ======================================================================== */

static void test_registry_anchors(void) {
    static const struct {
        const char* name;
        uint32_t id;
        size_t arity;
        uint32_t caps;
    } want[2] = {
        {"proc.run", 113u, 5u, J_HOST_CAP_PROC},
        {"proc.run_bytes", 114u, 5u, J_HOST_CAP_PROC}
    };
    JState* s = new_core_state(false);
    size_t i;
    /* frozen prefix spot anchors across earlier batches */
    CHECK(j_host_core_table[0].id == 1u);
    CHECK(strcmp(j_host_core_table[0].name, "fs.read_text") == 0);
    CHECK(j_host_core_table[99].id == 100u);
    CHECK(strcmp(j_host_core_table[99].name, "signal.snapshot") == 0);
    CHECK(j_host_core_table[100].id == 101u);
    CHECK(strcmp(j_host_core_table[100].name, "json.parse") == 0);
    CHECK(j_host_core_table[111].id == 112u);
    CHECK(strcmp(j_host_core_table[111].name, "json.as_object") == 0);
    /* the two append-only rows, in frozen order */
    for (i = 0; i < 2; ++i) {
        const JHostBuiltinDesc* d = &j_host_core_table[112u + i];
        CHECK(d->id == want[i].id);
        CHECK(strcmp(d->name, want[i].name) == 0);
        CHECK(d->arity == want[i].arity);
        CHECK(d->variadic == false);
        CHECK(d->caps == want[i].caps);
        CHECK(jfn(s, want[i].name).tag == JV_FUNCTION);
        CHECK(j_function_arity(s, jfn(s, want[i].name)) == 5u);
        CHECK(!j_function_is_variadic(s, jfn(s, want[i].name)));
    }
    /* no spawn / Process / cancel / shell API was exported */
    CHECK(j_host_builtin(s, "proc.spawn", 10).tag == JV_NULL);
    CHECK(j_host_builtin(s, "proc.cancel", 11).tag == JV_NULL);
    CHECK(j_host_builtin(s, "proc.which", 10).tag == JV_NULL);
    CHECK(j_host_builtin(s, "proc.shell", 10).tag == JV_NULL);
    j_rt_free(s);
    printf("rtf_process registry anchors: OK\n");
}

/* ======================================================================== */
/* group 2: argv byte-exact echo (P-01 / P-09)                               */
/* ======================================================================== */

static void put_hex(char* dst, const unsigned char* p, size_t n) {
    static const char hx[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; ++i) {
        dst[2 * i] = hx[(p[i] >> 4) & 0xF];
        dst[2 * i + 1] = hx[p[i] & 0xF];
    }
    dst[2 * n] = '\0';
}

static void expect_echo_argv(const char* const* argv, size_t n) {
    JState* s = new_core_state(false);
    size_t mark = j_root_mark(s);
    size_t cap = 64;
    size_t len = 0;
    char* expected;
    size_t i;
    JValue a;
    JValue out = j_value_null();
    JResult rc;

    expected = (char*)malloc(cap);
    CHECK(expected != NULL);
#define APPEND(str)                                                          \
    do {                                                                     \
        size_t l = strlen(str);                                              \
        while (len + l + 1 > cap) {                                          \
            cap *= 2;                                                        \
            expected = (char*)realloc(expected, cap);                        \
            CHECK(expected != NULL);                                         \
        }                                                                    \
        memcpy(expected + len, str, l);                                      \
        len += l;                                                            \
        expected[len] = '\0';                                                \
    } while (0)
    {
        char num[32];
        snprintf(num, sizeof(num), "argc=%lu\n", (unsigned long)n);
        APPEND(num);
    }
    for (i = 0; i < n; ++i) {
        char num[32];
        char* hex;
        size_t al = strlen(argv[i]);
        hex = (char*)malloc(2 * al + 1);
        CHECK(hex != NULL);
        put_hex(hex, (const unsigned char*)argv[i], al);
        snprintf(num, sizeof(num), "%lu %lu ", (unsigned long)i,
                 (unsigned long)al);
        APPEND(num);
        APPEND(hex);
        APPEND("\n");
        free(hex);
    }
#undef APPEND

    a = j_array_new(s);
    j_root_push(s, &a);
    for (i = 0; i < n; ++i) {
        JValue v;
        CHECK(j_string_new(s, argv[i], strlen(argv[i]), &v) == JR_OK);
        j_array_push(s, a, v);
    }
    rc = call_text(s, a, j_value_null(), j_value_null(), j_value_null(), 0,
                   &out);
    j_root_push(s, &out);
    CHECK(rc == JR_OK);
    check_text_tuple(s, out, 0, false, expected, len, "", 0);
    j_root_restore(s, mark);
    free(expected);
    j_rt_free(s);
}

static void test_echo_argv(void) {
    const char* args_plain[6];
    const char* args_hard[16];
    args_plain[0] = g_helper;
    args_plain[1] = "echo-argv";
    args_plain[2] = "plain";
    args_plain[3] = "";
    args_plain[4] = "a b";
    args_plain[5] = "last";
    expect_echo_argv(args_plain, 6);

    args_hard[0] = g_helper;
    args_hard[1] = "echo-argv";
    args_hard[2] = "a b";
    args_hard[3] = "a\"b";
    args_hard[4] = "a\\";
    args_hard[5] = "a\\\"b";
    args_hard[6] = "";
    args_hard[7] = "C:\\Program Files\\x";
    args_hard[8] = "tab\there";
    args_hard[9] = "line\nbreak";
    args_hard[10] = "\xe4\xb8\xad\xe6\x96\x87\xe6\xb5\x8b\xe8\xaf\x95";
    args_hard[11] = "\xf0\x9f\x98\x80 emoji";
    args_hard[12] = "x&y|z>w<q^r%s$t`u`";
    args_hard[13] = "(paren);semi*star?q";
    args_hard[14] = "  leading and trailing  ";
    args_hard[15] = "\\\\(())&&||;;>>";
    expect_echo_argv(args_hard, 16);

    /* many repeated backslashes before a closing quote (frozen rule 4.4) */
    {
        const char* args_bs[7];
        args_bs[0] = g_helper;
        args_bs[1] = "echo-argv";
        args_bs[2] = "\\\\\\\"";
        args_bs[3] = "\\\\\\\\";
        args_bs[4] = "a\\\\\"b\\\\";
        args_bs[5] = "\"";
        args_bs[6] = "\\\"\\";
        expect_echo_argv(args_bs, 7);
    }
    printf("rtf_process echo-argv (15 + 5 hard args): OK\n");
}

/* ======================================================================== */
/* group 3: exit codes (P-02)                                                */
/* ======================================================================== */

static void test_exit_codes(void) {
    static const int codes[5] = {0, 1, 7, 42, 255};
    size_t i;
    for (i = 0; i < 5; ++i) {
        JState* s = new_core_state(false);
        size_t mark = j_root_mark(s);
        char cs[16];
        JValue a;
        JValue out = j_value_null();
        snprintf(cs, sizeof(cs), "%d", codes[i]);
        a = sarr(s, 3, g_helper, "exit", cs);
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        5000, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, codes[i], false, "", 0, "", 0);
        j_root_restore(s, mark);
        j_rt_free(s);
    }
    printf("rtf_process exit codes 0/1/7/42/255: OK\n");
}

/* ======================================================================== */
/* group 4: stdin text + echo-stdin (P-03)                                   */
/* ======================================================================== */

static void test_text_stdin(void) {
    JState* s = new_core_state(false);
    static const char with_nul[] = "a\0b\xe4\xb8\xad\xf0\x9f\x98\x80\r\n";
    const size_t with_nul_len = sizeof(with_nul) - 1;
    {
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "echo-stdin");
        JValue in = js(s, "hello\nworld \xe4\xb8\xad\xe6\x96\x87");
        JValue out = j_value_null();
        const char* want = "hello\nworld \xe4\xb8\xad\xe6\x96\x87";
        j_root_push(s, &a);
        j_root_push(s, &in);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), in, 0, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, want, strlen(want), "", 0);
        j_root_restore(s, mark);
    }
    {
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "echo-stdin");
        JValue in = jsn(s, with_nul, with_nul_len);
        JValue out = j_value_null();
        j_root_push(s, &a);
        j_root_push(s, &in);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), in, 0, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, with_nul, with_nul_len, "", 0);
        j_root_restore(s, mark);
    }
    {
        /* null stdin: helper sees immediate EOF -> empty stdout */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "echo-stdin");
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        0, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, "", 0, "", 0);
        j_root_restore(s, mark);
    }
    {
        /* empty-string stdin: also immediate EOF */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "echo-stdin");
        JValue in = js(s, "");
        JValue out = j_value_null();
        j_root_push(s, &a);
        j_root_push(s, &in);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), in, 0, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, "", 0, "", 0);
        j_root_restore(s, mark);
    }
    j_rt_free(s);
    printf("rtf_process text stdin (NUL/CJK/emoji/null/empty): OK\n");
}

/* ======================================================================== */
/* group 5: run_bytes binary (P-04)                                          */
/* ======================================================================== */

static unsigned char hexval(char c) {
    if (c >= '0' && c <= '9') return (unsigned char)(c - '0');
    if (c >= 'a' && c <= 'f') return (unsigned char)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (unsigned char)(c - 'A' + 10);
    return 0;
}

static size_t unhex(const char* hex, unsigned char* out) {
    size_t n = strlen(hex);
    size_t i;
    CHECK(n % 2 == 0);
    for (i = 0; i < n; i += 2) {
        out[i / 2] = (unsigned char)((hexval(hex[i]) << 4) | hexval(hex[i + 1]));
    }
    return n / 2;
}

static void test_run_bytes(void) {
    JState* s = new_core_state(false);
    {
        /* stdin array 0..255, echo-stdin -> stdout bytes 0..255 */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "echo-stdin");
        JValue in = j_array_new(s);
        JValue out = j_value_null();
        unsigned char want[256];
        size_t i;
        j_root_push(s, &a);
        j_root_push(s, &in);
        for (i = 0; i < 256; ++i) {
            want[i] = (unsigned char)i;
            j_array_push(s, in, j_value_int((int64_t)i));
        }
        CHECK(call_bytes(s, a, j_value_null(), j_value_null(), in, 0, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_bytes_tuple(s, out, 0, false, want, 256, NULL, 0);
        /* input array untouched */
        {
            JArray* ia = (JArray*)in.as.ptr;
            CHECK(ia->len == 256);
            for (i = 0; i < 256; ++i) {
                CHECK(ia->items[i].tag == JV_INT &&
                      ia->items[i].as.i == (int64_t)i);
            }
        }
        j_root_restore(s, mark);
    }
    {
        /* arbitrary binary output including NUL / 0xFF / invalid UTF-8 */
        size_t mark = j_root_mark(s);
        const char* hx = "00fffe8041e4b8ad00c0afeda0807f0d0a";
        unsigned char want[64];
        size_t want_len = unhex(hx, want);
        JValue a = sarr(s, 3, g_helper, "emit-bytes", hx);
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_bytes(s, a, j_value_null(), j_value_null(), j_value_null(),
                         0, &out) == JR_OK);
        j_root_push(s, &out);
        check_bytes_tuple(s, out, 0, false, want, want_len, NULL, 0);
        j_root_restore(s, mark);
    }
    {
        /* emit-bytes-err goes to the stderr field only */
        size_t mark = j_root_mark(s);
        unsigned char want[8];
        size_t want_len = unhex("ff00fe01", want);
        JValue a = sarr(s, 3, g_helper, "emit-bytes-err", "ff00fe01");
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_bytes(s, a, j_value_null(), j_value_null(), j_value_null(),
                         0, &out) == JR_OK);
        j_root_push(s, &out);
        check_bytes_tuple(s, out, 0, false, NULL, 0, want, want_len);
        j_root_restore(s, mark);
    }
    j_rt_free(s);
    printf("rtf_process run_bytes (0..255 stdin, binary stdout/stderr): OK\n");
}

/* ======================================================================== */
/* group 6: strict UTF-8 for proc.run (P-05)                                 */
/* ======================================================================== */

static void test_text_decode(void) {
    JState* s = new_core_state(false);
    {
        /* valid UTF-8 incl NUL and CRLF is returned byte-exact, untrimmed */
        size_t mark = j_root_mark(s);
        const char* hx = "6100e4b8adf09f98800d0a";
        unsigned char want[32];
        size_t want_len = unhex(hx, want);
        JValue a = sarr(s, 3, g_helper, "emit-bytes", hx);
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(), 0,
                        &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, (const char*)want, want_len, "", 0);
        j_root_restore(s, mark);
    }
    {
        /* truncated sequence on stdout -> HostInvalidUtf8 proc.run: invalid-utf8 */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "emit-bytes", "e4b8");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostInvalidUtf8",
                     "proc.run: invalid-utf8");
        j_root_restore(s, mark);
    }
    {
        /* lone 0xFF on stderr with exit code 0 still fails */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "emit-bytes-err", "ff");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostInvalidUtf8",
                     "proc.run: invalid-utf8");
        j_root_restore(s, mark);
    }
    {
        /* overlong encoding C0 AF (invalid) on stdout */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "emit-bytes", "c0af");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostInvalidUtf8",
                     "proc.run: invalid-utf8");
        j_root_restore(s, mark);
    }
    {
        /* surrogate encoding ED A0 80 is invalid UTF-8 */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "emit-bytes", "eda080");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostInvalidUtf8",
                     "proc.run: invalid-utf8");
        j_root_restore(s, mark);
    }
    {
        /* run_bytes does NOT validate UTF-8 */
        size_t mark = j_root_mark(s);
        unsigned char want[8];
        size_t want_len = unhex("e4b8ff", want);
        JValue a = sarr(s, 3, g_helper, "emit-bytes", "e4b8ff");
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_bytes(s, a, j_value_null(), j_value_null(), j_value_null(),
                         0, &out) == JR_OK);
        j_root_push(s, &out);
        check_bytes_tuple(s, out, 0, false, want, want_len, NULL, 0);
        j_root_restore(s, mark);
    }
    {
        /* timeout path: partially captured valid bytes are returned */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 4, g_helper, "emit-bytes-then-sleep", "6162", "5000");
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        150, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, -1, true, "ab", 2, "", 0);
        j_root_restore(s, mark);
    }
    {
        /* timeout path with a truncated UTF-8 tail: error, not timed_out */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 4, g_helper, "emit-bytes-then-sleep", "e4b8", "5000");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 150, "HostInvalidUtf8",
                     "proc.run: invalid-utf8");
        j_root_restore(s, mark);
    }
    j_rt_free(s);
    printf("rtf_process run text decode (strict UTF-8, timeout partial): OK\n");
}

/* ======================================================================== */
/* filesystem helpers for the cwd / PATH / env groups                        */
/* ======================================================================== */

#if defined(_WIN32)
static int t_mkdir(const char* p) {
    wchar_t* w = u8_to_w(p);
    int r;
    if (w == NULL) return -1;
    r = CreateDirectoryW(w, NULL) ? 0 : -1;
    free(w);
    return r;
}
static int t_rmdir(const char* p) {
    wchar_t* w = u8_to_w(p);
    int r;
    if (w == NULL) return -1;
    r = RemoveDirectoryW(w) ? 0 : -1;
    free(w);
    return r;
}
static int t_unlink(const char* p) {
    wchar_t* w = u8_to_w(p);
    int r;
    if (w == NULL) return -1;
    r = DeleteFileW(w) ? 0 : -1;
    free(w);
    return r;
}
static int t_write_file(const char* p, const char* data) {
    wchar_t* w = u8_to_w(p);
    HANDLE h;
    DWORD written = 0;
    if (w == NULL) return -1;
    h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return -1;
    if (!WriteFile(h, data, (DWORD)strlen(data), &written, NULL)) {
        CloseHandle(h);
        return -1;
    }
    CloseHandle(h);
    return 0;
}
static int t_copy_file(const char* from, const char* to) {
    wchar_t* wf = u8_to_w(from);
    wchar_t* wt = u8_to_w(to);
    int r;
    if (wf == NULL || wt == NULL) {
        free(wf);
        free(wt);
        return -1;
    }
    r = CopyFileW(wf, wt, FALSE) ? 0 : -1;
    free(wf);
    free(wt);
    return r;
}
static int t_make_exec(const char* p) {
    (void)p;
    return 0;
}
static char* t_getcwd(void) {
    DWORD n = GetCurrentDirectoryW(0, NULL);
    wchar_t* buf;
    char* out;
    DWORD got;
    if (n == 0) return NULL;
    buf = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (buf == NULL) return NULL;
    got = GetCurrentDirectoryW(n, buf);
    if (got == 0 || got >= n) {
        free(buf);
        return NULL;
    }
    out = w_to_u8(buf);
    free(buf);
    return out;
}
static int t_chdir(const char* p) {
    wchar_t* w = u8_to_w(p);
    int r;
    if (w == NULL) return -1;
    r = SetCurrentDirectoryW(w) ? 0 : -1;
    free(w);
    return r;
}
#else
static int t_mkdir(const char* p) { return mkdir(p, 0700); }
static int t_rmdir(const char* p) { return rmdir(p); }
static int t_unlink(const char* p) { return unlink(p); }
static int t_write_file(const char* p, const char* data) {
    FILE* f = fopen(p, "wb");
    if (f == NULL) return -1;
    if (fwrite(data, 1, strlen(data), f) != strlen(data)) {
        fclose(f);
        return -1;
    }
    return fclose(f);
}
static int t_make_exec(const char* p) { return chmod(p, 0755); }
static char* t_getcwd(void) {
    size_t cap = 4096;
    for (;;) {
        char* b = (char*)malloc(cap);
        if (b == NULL) return NULL;
        if (getcwd(b, cap) != NULL) return b;
        free(b);
        if (cap > ((size_t)1 << 22)) return NULL;
        cap *= 2;
    }
}
static int t_chdir(const char* p) { return chdir(p); }
#endif

static char* t_path_join(const char* a, const char* b) {
    size_t an = strlen(a);
    size_t bn = strlen(b);
    char* d = (char*)malloc(an + bn + 2);
    CHECK(d != NULL);
    memcpy(d, a, an);
    if (an != 0 && a[an - 1] != '/' && a[an - 1] != '\\') {
#if defined(_WIN32)
        d[an++] = '\\';
#else
        d[an++] = '/';
#endif
    }
    memcpy(d + an, b, bn + 1);
    return d;
}

static char* t_temp_base(const char* tag) {
#if defined(_WIN32)
    DWORD n = GetTempPathW(0, NULL);
    wchar_t* wb;
    char* ub;
    char* out;
    char nm[160];
    DWORD got;
    if (n == 0) return NULL;
    wb = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (wb == NULL) return NULL;
    got = GetTempPathW(n, wb);
    if (got == 0) {
        free(wb);
        return NULL;
    }
    ub = w_to_u8(wb);
    free(wb);
    if (ub == NULL) return NULL;
    snprintf(nm, sizeof(nm), "jadeer_rtf_proc_%s_%lu", tag,
             (unsigned long)GetCurrentProcessId());
    out = t_path_join(ub, nm);
    free(ub);
    return out;
#else
    const char* tmp = getenv("TMPDIR");
    char nm[160];
    if (tmp == NULL || tmp[0] == '\0') tmp = "/tmp";
    snprintf(nm, sizeof(nm), "jadeer_rtf_proc_%s_%ld", tag, (long)getpid());
    return t_path_join(tmp, nm);
#endif
}


/* Build an env dictionary from alternating key/value C strings. */
static JValue mkdict(JState* s, size_t npairs, ...) {
    va_list ap;
    size_t i;
    size_t mark = j_root_mark(s);
    JValue d = j_dict_new(s);
    j_root_push(s, &d);
    va_start(ap, npairs);
    for (i = 0; i < npairs; ++i) {
        const char* k = va_arg(ap, const char*);
        const char* v = va_arg(ap, const char*);
        JValue kv;
        JValue vv;
        bool inserted = false;
        CHECK(j_string_new(s, k, strlen(k), &kv) == JR_OK);
        CHECK(j_string_new(s, v, strlen(v), &vv) == JR_OK);
        CHECK(j_dict_put(s, d, kv, vv, &inserted) == JR_OK);
    }
    va_end(ap);
    j_root_restore(s, mark);
    return d;
}

/* ======================================================================== */
/* group 7: cwd (P-06)                                                       */
/* ======================================================================== */

static void test_cwd(void) {
    JState* s = new_core_state(false);
    char* before = t_getcwd();
    char* base = t_temp_base("cwd");
    char* sub;
    CHECK(before != NULL && base != NULL);
    t_rmdir(base);
    CHECK(t_mkdir(base) == 0);
    sub = t_path_join(base, "sub");
    CHECK(t_mkdir(sub) == 0);
    {
        /* cwd = absolute directory */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "cwd");
        JValue c = js(s, sub);
        JValue out = j_value_null();
        char* want = (char*)malloc(strlen(sub) + 2);
        CHECK(want != NULL);
        strcpy(want, sub);
        strcat(want, "\n");
        j_root_push(s, &a);
        j_root_push(s, &c);
        CHECK(call_text(s, a, c, j_value_null(), j_value_null(), 0, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, want, strlen(want), "", 0);
        j_root_restore(s, mark);
        free(want);
    }
    {
        /* cwd = null inherits the parent's current directory */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "cwd");
        JValue out = j_value_null();
        char* want = (char*)malloc(strlen(before) + 2);
        CHECK(want != NULL);
        strcpy(want, before);
        strcat(want, "\n");
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        0, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, want, strlen(want), "", 0);
        j_root_restore(s, mark);
        free(want);
    }
    {
        /* cwd = relative directory resolved against the parent's cwd; the
         * parent cwd itself is restored by the test and never changed by run */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "cwd");
        JValue c = js(s, "sub");
        JValue out = j_value_null();
        char* want = (char*)malloc(strlen(sub) + 2);
        CHECK(want != NULL);
        strcpy(want, sub);
        strcat(want, "\n");
        j_root_push(s, &a);
        j_root_push(s, &c);
        CHECK(t_chdir(base) == 0);
        CHECK(call_text(s, a, c, j_value_null(), j_value_null(), 0, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, want, strlen(want), "", 0);
        j_root_restore(s, mark);
        CHECK(t_chdir(before) == 0);
        free(want);
    }
    {
        /* missing cwd -> HostNotFound proc.run: not-found */
        size_t mark = j_root_mark(s);
        char* missing = t_path_join(base, "does_not_exist_zz");
        JValue a = sarr(s, 2, g_helper, "cwd");
        JValue c = js(s, missing);
        j_root_push(s, &a);
        j_root_push(s, &c);
        expect_throw(s, "proc.run", a, c, j_value_null(), j_value_null(), 0,
                     "HostNotFound", "proc.run: not-found");
        j_root_restore(s, mark);
        free(missing);
    }
    {
        /* a regular file as cwd -> HostBadArg proc.run: bad-arg */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "cwd");
        JValue c = js(s, g_helper);
        j_root_push(s, &a);
        j_root_push(s, &c);
        expect_throw(s, "proc.run", a, c, j_value_null(), j_value_null(), 0,
                     "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
    }
    {
        /* empty cwd and cwd with an embedded NUL -> HostBadArg */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "cwd");
        JValue c = js(s, "");
        j_root_push(s, &a);
        j_root_push(s, &c);
        expect_throw(s, "proc.run", a, c, j_value_null(), j_value_null(), 0,
                     "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
    }
    {
        const char nulcwd[] = "a\0b";
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "cwd");
        JValue c = jsn(s, nulcwd, sizeof(nulcwd) - 1);
        j_root_push(s, &a);
        j_root_push(s, &c);
        expect_throw(s, "proc.run", a, c, j_value_null(), j_value_null(), 0,
                     "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
    }
    {
        /* parent cwd unchanged */
        char* after = t_getcwd();
        CHECK(after != NULL);
        CHECK(strcmp(before, after) == 0);
        free(after);
    }
    t_rmdir(sub);
    t_rmdir(base);
    free(sub);
    free(base);
    free(before);
    j_rt_free(s);
    printf("rtf_process cwd (absolute/relative/null/missing/file/parent): OK\n");
}

/* ======================================================================== */
/* group 8: env (P-07)                                                       */
/* ======================================================================== */

static void test_env(void) {
    JState* s = new_core_state(false);
    {
        /* env = exact dictionary; helper dump-env lists exactly these */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "dump-env");
        JValue e = mkdict(s, 3, "A", "1", "Z", "\xe4\xb8\xad\xe6\x96\x87", "EMPTY", "");
        JValue out = j_value_null();
        const char* want =
            "count 3\n"
            "1 41 1 31\n"
            "5 454d505459 0 \n"
            "1 5a 6 e4b8ade69687\n";
        j_root_push(s, &a);
        j_root_push(s, &e);
        CHECK(call_text(s, a, j_value_null(), e, j_value_null(), 0, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, want, strlen(want), "", 0);
        j_root_restore(s, mark);
    }
    {
        /* helper env NAME returns the exact value bytes */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 4, g_helper, "env", "Z", "");
        JValue e = mkdict(s, 1, "Z", "\xe4\xb8\xad\xe6\x96\x87");
        JValue out = j_value_null();
        const char* want = "ENV 6 e4b8ade69687\n";
        j_root_push(s, &a);
        j_root_push(s, &e);
        CHECK(call_text(s, a, j_value_null(), e, j_value_null(), 0, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, want, strlen(want), "", 0);
        j_root_restore(s, mark);
    }
    {
        /* env = {} -> exactly an empty environment (no SYSTEMROOT/PATH leak) */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "dump-env");
        JValue e = j_dict_new(s);
        JValue out = j_value_null();
        const char* want = "count 0\n";
        j_root_push(s, &a);
        j_root_push(s, &e);
        CHECK(call_text(s, a, j_value_null(), e, j_value_null(), 0, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, want, strlen(want), "", 0);
        j_root_restore(s, mark);
    }
    {
        /* env = null inherits the parent environment */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 4, g_helper, "env", "JADEER_RTF_PARENT", "");
        JValue out = j_value_null();
        const char* want = "ENV 2 7076\n";
#if defined(_WIN32)
        CHECK(SetEnvironmentVariableW(L"JADEER_RTF_PARENT", L"pv") != 0);
#else
        CHECK(setenv("JADEER_RTF_PARENT", "pv", 1) == 0);
#endif
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        0, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, want, strlen(want), "", 0);
        j_root_restore(s, mark);
#if defined(_WIN32)
        (void)SetEnvironmentVariableW(L"JADEER_RTF_PARENT", NULL);
#else
        (void)unsetenv("JADEER_RTF_PARENT");
#endif
    }
    {
        /* invalid env names / values -> HostBadArg proc.run: bad-arg */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "dump-env");
        JValue e;
        j_root_push(s, &a);
        e = mkdict(s, 1, "", "v");
        j_root_push(s, &e);
        expect_throw(s, "proc.run", a, j_value_null(), e, j_value_null(), 0,
                     "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
        mark = j_root_mark(s);
        a = sarr(s, 2, g_helper, "dump-env");
        j_root_push(s, &a);
        e = mkdict(s, 1, "A=B", "v");
        j_root_push(s, &e);
        expect_throw(s, "proc.run", a, j_value_null(), e, j_value_null(), 0,
                     "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
    }
    {
        const char nkey[] = "A\0B";
        const char nval[] = "v\0x";
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "dump-env");
        JValue e = j_dict_new(s);
        JValue kv = jsn(s, nkey, sizeof(nkey) - 1);
        JValue vv = js(s, "1");
        bool inserted = false;
        j_root_push(s, &a);
        j_root_push(s, &e);
        CHECK(j_dict_put(s, e, kv, vv, &inserted) == JR_OK);
        expect_throw(s, "proc.run", a, j_value_null(), e, j_value_null(), 0,
                     "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);

        mark = j_root_mark(s);
        a = sarr(s, 2, g_helper, "dump-env");
        e = j_dict_new(s);
        kv = js(s, "A");
        vv = jsn(s, nval, sizeof(nval) - 1);
        j_root_push(s, &a);
        j_root_push(s, &e);
        CHECK(j_dict_put(s, e, kv, vv, &inserted) == JR_OK);
        expect_throw(s, "proc.run", a, j_value_null(), e, j_value_null(), 0,
                     "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
    }
    {
        /* Windows: names differing only in ASCII case are ambiguous. */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "dump-env");
        JValue e = mkdict(s, 2, "Path", "one", "PATH", "two");
        j_root_push(s, &a);
        j_root_push(s, &e);
#if defined(_WIN32)
        expect_throw(s, "proc.run", a, j_value_null(), e, j_value_null(), 0,
                     "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
#else
        {
            /* POSIX: Path and PATH are two distinct legal variables; the
             * helper's `env NAME` prints "ENV <len> <hex>" (one=6f6e65,
             * two=74776f). */
            JValue a2 = sarr(s, 4, g_helper, "env", "Path", "");
            JValue out = j_value_null();
            const char* want_p = "ENV 3 6f6e65\n";
            const char* want_P = "ENV 3 74776f\n";
            j_root_push(s, &a2);
            CHECK(call_text(s, a2, j_value_null(), e, j_value_null(), 0, &out) ==
                  JR_OK);
            j_root_push(s, &out);
            {
                size_t rtf_root_mark_1293 = j_root_mark(s);
                JValue so = j_tuple_get(s, out, 2);
                CHECK(j_string_len(s, so) == strlen(want_p));
                CHECK(memcmp(j_string_data(s, so), want_p, strlen(want_p)) == 0);
                j_root_restore(s, rtf_root_mark_1293);
            }
            j_root_restore(s, mark);
            mark = j_root_mark(s);
            a2 = sarr(s, 4, g_helper, "env", "PATH", "");
            out = j_value_null();
            j_root_push(s, &a2);
            CHECK(call_text(s, a2, j_value_null(), e, j_value_null(), 0, &out) ==
                  JR_OK);
            j_root_push(s, &out);
            {
                JValue so = j_tuple_get(s, out, 2);
                CHECK(j_string_len(s, so) == strlen(want_P));
                CHECK(memcmp(j_string_data(s, so), want_P, strlen(want_P)) == 0);
            }
            j_root_restore(s, mark);
        }
#endif
    }
    {
        /* env total > 1 MiB -> HostRange proc.run: range (before starting) */
        size_t mark = j_root_mark(s);
        size_t vlen = (size_t)J_PROC_MAX_ENV_BYTES; /* key+value+1 exceeds */
        char* big = (char*)malloc(vlen + 1);
        JValue a;
        JValue e;
        JValue kv;
        JValue vv;
        bool inserted = false;
        CHECK(big != NULL);
        memset(big, 'v', vlen);
        big[vlen] = '\0';
        a = sarr(s, 2, g_helper, "dump-env");
        kv = js(s, "K");
        CHECK(j_string_new(s, big, vlen, &vv) == JR_OK);
        j_root_push(s, &a);
        e = j_dict_new(s);
        j_root_push(s, &e);
        j_root_push(s, &vv);
        CHECK(j_dict_put(s, e, kv, vv, &inserted) == JR_OK);
        expect_throw(s, "proc.run", a, j_value_null(), e, j_value_null(), 0,
                     "HostRange", "proc.run: range");
        j_root_restore(s, mark);
        free(big);
    }
    j_rt_free(s);
    printf("rtf_process env (exact/empty/inherit/invalid/case/size): OK\n");
}

/* ======================================================================== */
/* group 9: PATH / program resolution (P-08 / P-18 / P-21)                   */
/* ======================================================================== */

static char* helper_dir(void) {
    const char* s1 = strrchr(g_helper, '/');
    const char* s2 = strrchr(g_helper, '\\');
    const char* cut = s1;
    size_t n;
    char* d;
    if (s2 != NULL && (cut == NULL || s2 > cut)) cut = s2;
    CHECK(cut != NULL);
    n = (size_t)(cut - g_helper);
    d = (char*)malloc(n + 1);
    CHECK(d != NULL);
    memcpy(d, g_helper, n);
    d[n] = '\0';
    return d;
}

static const char* helper_base(void) {
    const char* s1 = strrchr(g_helper, '/');
    const char* s2 = strrchr(g_helper, '\\');
    const char* cut = s1;
    if (s2 != NULL && (cut == NULL || s2 > cut)) cut = s2;
    return cut != NULL ? cut + 1 : g_helper;
}

static void test_path_resolution(void) {
    JState* s = new_core_state(false);
    char* hdir = helper_dir();
    const char* hbase = helper_base();
    char stem[512];
    strncpy(stem, hbase, sizeof(stem) - 1);
    stem[sizeof(stem) - 1] = '\0';
#if defined(_WIN32)
    {
        size_t n = strlen(stem);
        if (n > 4 && strcmp(stem + n - 4, ".exe") == 0) stem[n - 4] = '\0';
    }
#endif

    {
        /* bare name via the child's PATH (extension-less on Windows tests
         * the frozen ".exe" append rule) */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, stem, "exit", "3");
        JValue e = mkdict(s, 1, "PATH", hdir);
        JValue out = j_value_null();
        j_root_push(s, &a);
        j_root_push(s, &e);
        CHECK(call_text(s, a, j_value_null(), e, j_value_null(), 5000, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 3, false, "", 0, "", 0);
        j_root_restore(s, mark);
    }
    {
        /* explicit ".exe" name (Windows only difference) works too */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, hbase, "exit", "4");
        JValue e = mkdict(s, 1, "PATH", hdir);
        JValue out = j_value_null();
        j_root_push(s, &a);
        j_root_push(s, &e);
        CHECK(call_text(s, a, j_value_null(), e, j_value_null(), 5000, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 4, false, "", 0, "", 0);
        j_root_restore(s, mark);
    }
#if defined(_WIN32)
    {
        /* PATH entries may carry paired double quotes (common on Windows) */
        size_t mark = j_root_mark(s);
        size_t l = strlen(hdir) + 3;
        char* quoted = (char*)malloc(l);
        JValue a;
        JValue e;
        JValue out = j_value_null();
        CHECK(quoted != NULL);
        quoted[0] = '"';
        strcpy(quoted + 1, hdir);
        quoted[strlen(hdir) + 1] = '"';
        quoted[strlen(hdir) + 2] = '\0';
        a = sarr(s, 3, stem, "exit", "6");
        e = mkdict(s, 1, "PATH", quoted);
        j_root_push(s, &a);
        j_root_push(s, &e);
        CHECK(call_text(s, a, j_value_null(), e, j_value_null(), 5000, &out) ==
              JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 6, false, "", 0, "", 0);
        j_root_restore(s, mark);
        free(quoted);
    }
#endif
    {
        /* PATH not set -> HostNotFound (no implicit search) */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, stem, "exit", "9");
        JValue e = mkdict(s, 1, "X", "1");
        j_root_push(s, &a);
        j_root_push(s, &e);
        expect_throw(s, "proc.run", a, j_value_null(), e, j_value_null(), 5000,
                     "HostNotFound", "proc.run: not-found");
        j_root_restore(s, mark);
    }
    {
        /* empty PATH string is treated as unset -> HostNotFound */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, stem, "exit", "9");
        JValue e = mkdict(s, 1, "PATH", "");
        j_root_push(s, &a);
        j_root_push(s, &e);
        expect_throw(s, "proc.run", a, j_value_null(), e, j_value_null(), 5000,
                     "HostNotFound", "proc.run: not-found");
        j_root_restore(s, mark);
    }
    {
        /* unknown bare name in an existing PATH -> HostNotFound */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, "jadeer_no_such_program_zz", "exit", "0");
        JValue e = mkdict(s, 1, "PATH", hdir);
        j_root_push(s, &a);
        j_root_push(s, &e);
        expect_throw(s, "proc.run", a, j_value_null(), e, j_value_null(), 5000,
                     "HostNotFound", "proc.run: not-found");
        j_root_restore(s, mark);
    }
    {
        /* absolute path form: original argv[0] text is preserved in the child
         * (echo-argv already relies on it; here we just prove it runs) */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "exit", "11");
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        5000, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 11, false, "", 0, "", 0);
        j_root_restore(s, mark);
    }
    {
        /* missing path-form program -> HostNotFound */
        size_t mark = j_root_mark(s);
        char* missing = t_path_join(hdir, "no_such_helper_zz_12345");
        JValue a = sarr(s, 3, missing, "exit", "0");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 5000, "HostNotFound",
                     "proc.run: not-found");
        j_root_restore(s, mark);
        free(missing);
    }
    {
        /* a directory in path form is not executable -> HostIO */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, hdir, "exit", "0");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 5000, "HostIO", "proc.run: io");
        j_root_restore(s, mark);
    }
    {
        /* relative path form resolves against the effective cwd */
        char rel[600];
        char* saved = t_getcwd();
        size_t mark;
        JValue a;
        JValue out = j_value_null();
        CHECK(saved != NULL);
#if defined(_WIN32)
        snprintf(rel, sizeof(rel), ".\\%s", hbase);
#else
        snprintf(rel, sizeof(rel), "./%s", hbase);
#endif
        CHECK(t_chdir(hdir) == 0);
        mark = j_root_mark(s);
        a = sarr(s, 3, rel, "exit", "12");
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        5000, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 12, false, "", 0, "", 0);
        j_root_restore(s, mark);
        CHECK(t_chdir(saved) == 0);
        free(saved);
    }
#if defined(_WIN32)
    {
        /* unsupported forms: drive-relative and device namespaces -> bad-arg */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, "C:foo", "exit");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
        mark = j_root_mark(s);
        a = sarr(s, 2, "\\\\?\\C:\\x", "exit");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
        mark = j_root_mark(s);
        a = sarr(s, 2, "\\\\.\\x", "exit");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
    }
    {
        /* ".bat" / ".cmd" is never run through a shell -> HostIO */
        char* base = t_temp_base("cmd");
        char* bat;
        size_t mark;
        JValue a;
        t_rmdir(base);
        CHECK(t_mkdir(base) == 0);
        bat = t_path_join(base, "fake.cmd");
        CHECK(t_write_file(bat, "@echo off\r\nexit 0\r\n") == 0);
        mark = j_root_mark(s);
        a = sarr(s, 2, bat, "x");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostIO", "proc.run: io");
        j_root_restore(s, mark);
        t_unlink(bat);
        t_rmdir(base);
        free(bat);
        free(base);
    }
    {
        /* extension-less path form: exact missing -> append ".exe" */
        char* base = t_temp_base("probe");
        char* tool = t_path_join(base, "rtftool.exe");
        char* toolstem = t_path_join(base, "rtftool");
        size_t mark;
        JValue a;
        JValue out = j_value_null();
        t_rmdir(base);
        CHECK(t_mkdir(base) == 0);
        CHECK(t_copy_file(g_helper, tool) == 0);
        mark = j_root_mark(s);
        a = sarr(s, 3, toolstem, "exit", "13");
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        5000, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 13, false, "", 0, "", 0);
        j_root_restore(s, mark);
        /* explicit ".exe" -> exact only */
        mark = j_root_mark(s);
        a = sarr(s, 3, tool, "exit", "14");
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        5000, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 14, false, "", 0, "", 0);
        j_root_restore(s, mark);
        t_unlink(tool);
        t_rmdir(base);
        free(tool);
        free(toolstem);
        free(base);
    }
#else
    {
        /* POSIX: a non-executable regular file -> HostIO (no shell, no 127) */
        char* base = t_temp_base("noexec");
        char* f;
        size_t mark;
        JValue a;
        t_rmdir(base);
        CHECK(t_mkdir(base) == 0);
        f = t_path_join(base, "noexec");
        CHECK(t_write_file(f, "exit 0\n") == 0);
        mark = j_root_mark(s);
        a = sarr(s, 2, f, "x");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostIO", "proc.run: io");
        j_root_restore(s, mark);
        /* an executably-marked non-format file fails execve(ENOEXEC) -> IO */
        CHECK(t_make_exec(f) == 0);
        mark = j_root_mark(s);
        a = sarr(s, 2, f, "x");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostIO", "proc.run: io");
        j_root_restore(s, mark);
        t_unlink(f);
        t_rmdir(base);
        free(f);
        free(base);
    }
    {
        /* POSIX: an empty PATH entry means the effective cwd */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, stem, "exit", "15");
        JValue e = mkdict(s, 1, "PATH", ":");
        JValue c = js(s, hdir);
        JValue out = j_value_null();
        j_root_push(s, &a);
        j_root_push(s, &e);
        j_root_push(s, &c);
        CHECK(call_text(s, a, c, e, j_value_null(), 5000, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 15, false, "", 0, "", 0);
        j_root_restore(s, mark);
    }
    {
        /* POSIX: a relative PATH entry is relative to the effective cwd */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, stem, "exit", "16");
        JValue e = mkdict(s, 1, "PATH", ".");
        JValue c = js(s, hdir);
        JValue out = j_value_null();
        j_root_push(s, &a);
        j_root_push(s, &e);
        j_root_push(s, &c);
        CHECK(call_text(s, a, c, e, j_value_null(), 5000, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 16, false, "", 0, "", 0);
        j_root_restore(s, mark);
    }
#endif
    free(hdir);
    j_rt_free(s);
    printf("rtf_process PATH / program resolution: OK\n");
}

/* ======================================================================== */
/* group 10: timeout (P-10 / P-11)                                           */
/* ======================================================================== */

static void test_timeout(void) {
    JState* s = new_core_state(false);
    {
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "sleep", "5000");
        JValue out = j_value_null();
        uint64_t t0 = now_ms();
        uint64_t t1;
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        150, &out) == JR_OK);
        t1 = now_ms();
        j_root_push(s, &out);
        check_text_tuple(s, out, -1, true, "", 0, "", 0);
        CHECK((t1 - t0) < 3000);
        j_root_restore(s, mark);
    }
    {
        /* timeout_ms = 0: no deadline; a short sleep exits normally */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "sleep", "30");
        JValue out = j_value_null();
        uint64_t t0 = now_ms();
        uint64_t t1;
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        0, &out) == JR_OK);
        t1 = now_ms();
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, "", 0, "", 0);
        CHECK((t1 - t0) < 3000);
        j_root_restore(s, mark);
    }
    {
        /* 1 ms is a legal timeout (sleep 500 -> killed) */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "sleep", "5000");
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(), 1,
                        &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, -1, true, "", 0, "", 0);
        j_root_restore(s, mark);
    }
    {
        /* a fast exit is never reported as timed out (large timeout) */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "exit", "0");
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        60000, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, "", 0, "", 0);
        j_root_restore(s, mark);
    }
    {
        /* max legal timeout value is accepted */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "exit", "0");
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        2147483647LL, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, "", 0, "", 0);
        j_root_restore(s, mark);
    }
    {
        /* negative / too large timeout -> HostRange, before starting */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "exit", "0");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), -1, "HostRange", "proc.run: range");
        j_root_restore(s, mark);
        mark = j_root_mark(s);
        a = sarr(s, 3, g_helper, "exit", "0");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 2147483648LL, "HostRange",
                     "proc.run: range");
        j_root_restore(s, mark);
        mark = j_root_mark(s);
        a = sarr(s, 3, g_helper, "exit", "0");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), -2147483648LL, "HostRange",
                     "proc.run: range");
        j_root_restore(s, mark);
    }
    {
        /* partial stdout is preserved on timeout: "xxx" then sleep */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 4, g_helper, "out-then-sleep", "5000", "3");
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        150, &out) == JR_OK);
        j_root_push(s, &out);
        check_text_tuple(s, out, -1, true, "xxx", 3, "", 0);
        j_root_restore(s, mark);
    }
    j_rt_free(s);
    printf("rtf_process timeout (kill/reap/partial/limits): OK\n");
}

/* ======================================================================== */
/* group 11: large output, duplex I/O, capture limits (P-12 / P-13)          */
/* ======================================================================== */

static void verify_fill(JState* s, JValue str, const char* want,
                        size_t want_len) {
    const char* p;
    size_t i;
    CHECK(str.tag == JV_STRING);
    CHECK(j_string_len(s, str) == want_len);
    p = j_string_data(s, str);
    for (i = 0; i < want_len; ++i) {
        if (p[i] != want[i]) {
            fprintf(stderr, "verify_fill mismatch at %lu: got %d want %d\n",
                    (unsigned long)i, (int)(unsigned char)p[i],
                    (int)(unsigned char)want[i]);
            exit(1);
        }
    }
    g_checks++;
}

static void test_large_output(void) {
    JState* s = new_core_state(false);
    {
        /* alternating 8 MiB stdout + 8 MiB stderr, no deadlock */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 4, g_helper, "out-err", "8388608", "8388608");
        JValue out = j_value_null();
        char* want = (char*)malloc(8388608);
        CHECK(want != NULL);
        memset(want, 'x', 8388608);
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        60000, &out) == JR_OK);
        j_root_push(s, &out);
        CHECK(j_tuple_get(s, out, 0).as.i == 0);
        CHECK(j_tuple_get(s, out, 1).as.b == false);
        verify_fill(s, j_tuple_get(s, out, 2), want, 8388608);
        memset(want, 'y', 8388608);
        verify_fill(s, j_tuple_get(s, out, 3), want, 8388608);
        j_root_restore(s, mark);
        free(want);
    }
    {
        /* exact 16 MiB + 16 MiB boundary is allowed */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 4, g_helper, "out-err", "16777216", "16777216");
        JValue out = j_value_null();
        char* want = (char*)malloc(16777216);
        CHECK(want != NULL);
        memset(want, 'x', 16777216);
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        120000, &out) == JR_OK);
        j_root_push(s, &out);
        verify_fill(s, j_tuple_get(s, out, 2), want, 16777216);
        memset(want, 'y', 16777216);
        verify_fill(s, j_tuple_get(s, out, 3), want, 16777216);
        j_root_restore(s, mark);
        free(want);
    }
    {
        /* 16 MiB + 1 on stdout -> HostRange proc.run: range (killed/reaped) */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "out", "16777217");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 60000, "HostRange", "proc.run: range");
        j_root_restore(s, mark);
    }
    {
        /* 16 MiB + 1 on stderr -> HostRange too */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "err", "16777217");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 60000, "HostRange", "proc.run: range");
        j_root_restore(s, mark);
    }
    {
        /* run_bytes shares the per-stream capture cap -> HostRange with the
         * proc.run_bytes code name */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "out", "16777217");
        j_root_push(s, &a);
        expect_throw(s, "proc.run_bytes", a, j_value_null(), j_value_null(),
                     j_value_null(), 60000, "HostRange",
                     "proc.run_bytes: range");
        j_root_restore(s, mark);
    }
    {
        /* duplex: helper writes 8 MiB stdout + 8 MiB stderr alternately,
         * then echoes 8 MiB stdin to stdout (stdout total = 16 MiB) */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 4, g_helper, "write-then-echo", "8388608", "8388608");
        size_t inlen = 8388608;
        char* inbuf = (char*)malloc(inlen);
        JValue in;
        JValue out = j_value_null();
        char* want;
        CHECK(inbuf != NULL);
        memset(inbuf, 'a', inlen);
        in = jsn(s, inbuf, inlen);
        j_root_push(s, &a);
        j_root_push(s, &in);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), in, 60000,
                        &out) == JR_OK);
        j_root_push(s, &out);
        want = (char*)malloc(16777216);
        CHECK(want != NULL);
        memset(want, 'x', 8388608);
        memcpy(want + 8388608, inbuf, 8388608);
        verify_fill(s, j_tuple_get(s, out, 2), want, 16777216);
        memset(want, 'y', 8388608);
        verify_fill(s, j_tuple_get(s, out, 3), want, 8388608);
        j_root_restore(s, mark);
        free(want);
        free(inbuf);
    }
    {
        /* stdin 16 MiB echoed back (text) */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "echo-stdin");
        size_t inlen = 16777216;
        char* inbuf = (char*)malloc(inlen);
        JValue in;
        JValue out = j_value_null();
        CHECK(inbuf != NULL);
        memset(inbuf, 's', inlen);
        in = jsn(s, inbuf, inlen);
        j_root_push(s, &a);
        j_root_push(s, &in);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), in, 60000,
                        &out) == JR_OK);
        j_root_push(s, &out);
        verify_fill(s, j_tuple_get(s, out, 2), inbuf, inlen);
        CHECK(j_string_len(s, j_tuple_get(s, out, 3)) == 0);
        j_root_restore(s, mark);
        free(inbuf);
    }
    {
        /* stdin 16 MiB + 1 -> HostRange, before starting the child */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "echo-stdin");
        size_t inlen = 16777217;
        char* inbuf = (char*)malloc(inlen);
        JValue in;
        CHECK(inbuf != NULL);
        memset(inbuf, 's', inlen);
        in = jsn(s, inbuf, inlen);
        j_root_push(s, &a);
        j_root_push(s, &in);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(), in, 0,
                     "HostRange", "proc.run: range");
        j_root_restore(s, mark);
        free(inbuf);
    }
    {
        /* child closes stdin early: EPIPE/ERROR_BROKEN_PIPE is tolerated */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "close-stdin-early", "250");
        size_t inlen = 4194304;
        char* inbuf = (char*)malloc(inlen);
        JValue in;
        JValue out = j_value_null();
        uint64_t t0;
        uint64_t t1;
        CHECK(inbuf != NULL);
        memset(inbuf, 'q', inlen);
        in = jsn(s, inbuf, inlen);
        j_root_push(s, &a);
        j_root_push(s, &in);
        t0 = now_ms();
        CHECK(call_text(s, a, j_value_null(), j_value_null(), in, 30000,
                        &out) == JR_OK);
        t1 = now_ms();
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, "", 0, "", 0);
        CHECK((t1 - t0) < 5000);
        j_root_restore(s, mark);
        free(inbuf);
    }
    j_rt_free(s);
    printf("rtf_process large output / duplex / capture limits: OK\n");
}

/* ======================================================================== */
/* group 12: grandchild holding the pipe (P-16)                              */
/* ======================================================================== */

static void test_grandchild(void) {
    JState* s = new_core_state(false);
    {
        /* timeout path: the direct child stays alive past the deadline
         * while its grandchild holds the stdout write end for 10 s; the
         * runtime kills the direct child, reaps it and returns within a
         * bounded grace (never waits for the grandchild's EOF). */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 4, g_helper, "spawn-grandchild-sleep", "10000", "10000");
        JValue out = j_value_null();
        uint64_t t0 = now_ms();
        uint64_t t1;
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        250, &out) == JR_OK);
        t1 = now_ms();
        j_root_push(s, &out);
        check_text_tuple(s, out, -1, true, "", 0, "", 0);
        CHECK((t1 - t0) < 3000);
        j_root_restore(s, mark);
    }
    {
        /* normal path waits for EOF (the grandchild closes the pipe after
         * ~400 ms); the direct child already exited 0 */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "spawn-grandchild", "400");
        JValue out = j_value_null();
        uint64_t t0 = now_ms();
        uint64_t t1;
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(),
                        0, &out) == JR_OK);
        t1 = now_ms();
        j_root_push(s, &out);
        check_text_tuple(s, out, 0, false, "", 0, "", 0);
        CHECK((t1 - t0) >= 250);
        CHECK((t1 - t0) < 5000);
        j_root_restore(s, mark);
    }
    j_rt_free(s);
    printf("rtf_process grandchild pipe holder (timeout bounded / normal drains): OK\n");
}

/* ======================================================================== */
/* group 13: parameter / limit errors (P-17)                                 */
/* ======================================================================== */

static void test_param_errors(void) {
    JState* s = new_core_state(false);
    {
        /* argv empty -> HostBadArg, for both builtin names */
        size_t mark = j_root_mark(s);
        JValue a = j_array_new(s);
        JValue out = j_value_null();
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostBadArg", "proc.run: bad-arg");
        expect_throw(s, "proc.run_bytes", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostBadArg",
                     "proc.run_bytes: bad-arg");
        j_root_restore(s, mark);
        (void)out;
    }
    {
        /* argv[0] empty -> HostBadArg */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 1, "");
        j_root_push(s, &a);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
    }
    {
        /* embedded NUL in any argv element -> HostBadArg */
        size_t mark = j_root_mark(s);
        JValue a = j_array_new(s);
        j_root_push(s, &a);
        j_array_push(s, a, js(s, g_helper));
        j_array_push(s, a, js(s, "exit"));
        j_array_push(s, a, jsn(s, "0\0x", 3));
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostBadArg", "proc.run: bad-arg");
        j_root_restore(s, mark);
    }
    {
        /* 4096 args is within the count limit (reaches program lookup);
         * 4097 -> HostRange */
        size_t mark = j_root_mark(s);
        JValue a = j_array_new(s);
        JValue one = js(s, "a");
        size_t i;
        j_root_push(s, &a);
        for (i = 0; i < 4097; ++i) j_array_push(s, a, one);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostRange", "proc.run: range");
        j_root_restore(s, mark);

        mark = j_root_mark(s);
        a = j_array_new(s);
        one = js(s, "a");
        j_root_push(s, &a);
        for (i = 0; i < 4096; ++i) j_array_push(s, a, one);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostNotFound", "proc.run: not-found");
        j_root_restore(s, mark);
    }
    {
        /* argv total bytes > 1 MiB -> HostRange */
        size_t mark = j_root_mark(s);
        size_t blen = (size_t)J_PROC_MAX_ARGV_BYTES;
        char* big = (char*)malloc(blen + 1);
        JValue a;
        JValue bv;
        CHECK(big != NULL);
        memset(big, 'b', blen);
        big[blen] = '\0';
        a = sarr(s, 2, g_helper, "exit");
        CHECK(j_string_new(s, big, blen, &bv) == JR_OK);
        j_root_push(s, &a);
        j_array_push(s, a, bv);
        expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                     j_value_null(), 0, "HostRange", "proc.run: range");
        j_root_restore(s, mark);
        free(big);
    }
    {
        /* run_bytes stdin byte elements: 0..255 legal, out of range -> RANGE,
         * non-integer tag -> BAD_ARG */
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 2, g_helper, "echo-stdin");
        JValue in = j_array_new(s);
        j_root_push(s, &a);
        j_root_push(s, &in);
        j_array_push(s, in, j_value_int(256));
        expect_throw(s, "proc.run_bytes", a, j_value_null(), j_value_null(),
                     in, 0, "HostRange", "proc.run_bytes: range");
        j_root_restore(s, mark);

        mark = j_root_mark(s);
        a = sarr(s, 2, g_helper, "echo-stdin");
        in = j_array_new(s);
        j_root_push(s, &a);
        j_root_push(s, &in);
        j_array_push(s, in, j_value_int(-1));
        expect_throw(s, "proc.run_bytes", a, j_value_null(), j_value_null(),
                     in, 0, "HostRange", "proc.run_bytes: range");
        j_root_restore(s, mark);

        mark = j_root_mark(s);
        a = sarr(s, 2, g_helper, "echo-stdin");
        in = j_array_new(s);
        j_root_push(s, &a);
        j_root_push(s, &in);
        j_array_push(s, in, j_bigint_from_i64(s, 300));
        expect_throw(s, "proc.run_bytes", a, j_value_null(), j_value_null(),
                     in, 0, "HostRange", "proc.run_bytes: range");
        j_root_restore(s, mark);

        mark = j_root_mark(s);
        a = sarr(s, 2, g_helper, "echo-stdin");
        in = j_array_new(s);
        j_root_push(s, &a);
        j_root_push(s, &in);
        j_array_push(s, in, js(s, "x"));
        expect_throw(s, "proc.run_bytes", a, j_value_null(), j_value_null(),
                     in, 0, "HostBadArg", "proc.run_bytes: bad-arg");
        j_root_restore(s, mark);
    }
    {
        /* invalid UTF-8 in run bytes-mode? run_bytes accepts bytes 0..255 */
        /* stdin String for proc.run is fine; a non-String tag is internal */
    }
    j_rt_free(s);
    printf("rtf_process argument/limit errors (bad-arg/range): OK\n");
}

/* ======================================================================== */
/* group 14: repeated calls, no handle / fd growth (P-19)                    */
/* ======================================================================== */

#if defined(_WIN32)
static long open_handle_count(void) {
    DWORD c = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &c) == 0) return -1;
    return (long)c;
}
#else
static long open_handle_count(void) {
    DIR* d = opendir("/proc/self/fd");
    struct dirent* e;
    long n = 0;
    if (d == NULL) return -1;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] != '.') n++;
    }
    closedir(d);
    return n;
}
#endif

static void test_repeat_cleanup(void) {
    JState* s = new_core_state(false);
    char* cwd_before = t_getcwd();
    long h0;
    long h1;
    int i;
    CHECK(cwd_before != NULL);
#if defined(_WIN32)
    CHECK(SetEnvironmentVariableW(L"JADEER_RTF_KEEP", L"same") != 0);
#else
    CHECK(setenv("JADEER_RTF_KEEP", "same", 1) == 0);
#endif
    /* warm-up round so lazy CRT/runtime handles are not counted as growth */
    {
        size_t mark = j_root_mark(s);
        JValue a = sarr(s, 3, g_helper, "exit", "0");
        JValue out = j_value_null();
        j_root_push(s, &a);
        CHECK(call_text(s, a, j_value_null(), j_value_null(), j_value_null(), 0,
                        &out) == JR_OK);
        j_root_restore(s, mark);
    }
    h0 = open_handle_count();
    for (i = 0; i < 100; ++i) {
        size_t mark = j_root_mark(s);
        int kind = i % 4;
        if (kind == 0) {
            JValue a = sarr(s, 3, g_helper, "exit", "0");
            JValue out = j_value_null();
            j_root_push(s, &a);
            CHECK(call_text(s, a, j_value_null(), j_value_null(),
                            j_value_null(), 0, &out) == JR_OK);
            j_root_push(s, &out);
            check_text_tuple(s, out, 0, false, "", 0, "", 0);
        } else if (kind == 1) {
            JValue a = sarr(s, 2, "jadeer_no_such_probe_zz_9876", "x");
            j_root_push(s, &a);
            expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                         j_value_null(), 0, "HostNotFound",
                         "proc.run: not-found");
        } else if (kind == 2) {
            JValue a = sarr(s, 3, g_helper, "sleep", "3000");
            JValue out = j_value_null();
            j_root_push(s, &a);
            CHECK(call_text(s, a, j_value_null(), j_value_null(),
                            j_value_null(), 20, &out) == JR_OK);
            j_root_push(s, &out);
            check_text_tuple(s, out, -1, true, "", 0, "", 0);
        } else {
            size_t rtf_root_mark_2228 = j_root_mark(s);
            JValue a = sarr(s, 3, g_helper, "emit-bytes", "ff");
            j_root_push(s, &a);
            expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                         j_value_null(), 0, "HostInvalidUtf8",
                         "proc.run: invalid-utf8");
            j_root_restore(s, rtf_root_mark_2228);
        }
        j_root_restore(s, mark);
    }
    h1 = open_handle_count();
    if (h0 >= 0 && h1 >= 0) {
        CHECK(h1 <= h0 + 4);
    }
    {
        char* cwd_after = t_getcwd();
        CHECK(cwd_after != NULL);
        CHECK(strcmp(cwd_before, cwd_after) == 0);
        free(cwd_after);
    }
#if defined(_WIN32)
    {
        wchar_t buf[32];
        CHECK(GetEnvironmentVariableW(L"JADEER_RTF_KEEP", buf, 32) == 4);
        CHECK(wcscmp(buf, L"same") == 0);
        (void)SetEnvironmentVariableW(L"JADEER_RTF_KEEP", NULL);
    }
#else
    {
        const char* v = getenv("JADEER_RTF_KEEP");
        CHECK(v != NULL && strcmp(v, "same") == 0);
        (void)unsetenv("JADEER_RTF_KEEP");
    }
#endif
    free(cwd_before);
    j_rt_free(s);
    printf("rtf_process 100 repeated calls (handles %ld -> %ld, cwd/env kept): OK\n",
           h0, h1);
}

/* ======================================================================== */
/* group 15: GC stress (P-20 / G-02)                                         */
/* ======================================================================== */

static void test_gc_stress(void) {
    JState* s = new_core_state(true);
    int round;
    j_gc_set_stress(s, true);
    for (round = 0; round < 3; ++round) {
        {
            /* text success tuple: root the tuple, verify types/values */
            size_t mark = j_root_mark(s);
            JValue a = sarr(s, 3, g_helper, "emit-bytes", "6162");
            JValue out = j_value_null();
            j_root_push(s, &a);
            CHECK(call_text(s, a, j_value_null(), j_value_null(),
                            j_value_null(), 0, &out) == JR_OK);
            j_root_push(s, &out);
            CHECK(out.tag == JV_TUPLE && j_tuple_len(s, out) == 4u);
            CHECK(j_tuple_get(s, out, 0).tag == JV_INT &&
                  j_tuple_get(s, out, 0).as.i == 0);
            CHECK(j_tuple_get(s, out, 1).tag == JV_BOOL &&
                  j_tuple_get(s, out, 1).as.b == false);
            CHECK(j_tuple_get(s, out, 2).tag == JV_STRING &&
                  j_string_len(s, j_tuple_get(s, out, 2)) == 2u &&
                  memcmp(j_string_data(s, j_tuple_get(s, out, 2)), "ab",
                         2u) == 0);
            CHECK(j_tuple_get(s, out, 3).tag == JV_STRING &&
                  j_string_len(s, j_tuple_get(s, out, 3)) == 0u);
            g_checks++;
            j_root_restore(s, mark);
        }
        {
            /* run_bytes success tuple */
            size_t mark = j_root_mark(s);
            JValue a = sarr(s, 3, g_helper, "emit-bytes", "00ff80");
            JValue out = j_value_null();
            j_root_push(s, &a);
            CHECK(call_bytes(s, a, j_value_null(), j_value_null(),
                             j_value_null(), 0, &out) == JR_OK);
            j_root_push(s, &out);
            CHECK(out.tag == JV_TUPLE && j_tuple_len(s, out) == 4u);
            CHECK(j_tuple_get(s, out, 0).tag == JV_INT &&
                  j_tuple_get(s, out, 0).as.i == 0);
            CHECK(j_tuple_get(s, out, 1).tag == JV_BOOL &&
                  j_tuple_get(s, out, 1).as.b == false);
            CHECK(j_tuple_get(s, out, 2).tag == JV_ARRAY);
            CHECK(j_tuple_get(s, out, 3).tag == JV_ARRAY);
            {
                JArray* ao = (JArray*)j_tuple_get(s, out, 2).as.ptr;
                JArray* ae = (JArray*)j_tuple_get(s, out, 3).as.ptr;
                CHECK(ao->len == 3u && ae->len == 0u);
                CHECK(ao->items[0].tag == JV_INT && ao->items[0].as.i == 0);
                CHECK(ao->items[1].tag == JV_INT && ao->items[1].as.i == 255);
                CHECK(ao->items[2].tag == JV_INT && ao->items[2].as.i == 128);
            }
            g_checks++;
            j_root_restore(s, mark);
        }
        {
            /* not-found error path under stress */
            size_t mark = j_root_mark(s);
            JValue a = sarr(s, 2, "jadeer_no_such_probe_gc_zz", "x");
            j_root_push(s, &a);
            expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                         j_value_null(), 0, "HostNotFound",
                         "proc.run: not-found");
            j_root_restore(s, mark);
        }
        {
            /* invalid UTF-8 error path under stress */
            size_t mark = j_root_mark(s);
            JValue a = sarr(s, 3, g_helper, "emit-bytes", "ff");
            j_root_push(s, &a);
            expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                         j_value_null(), 0, "HostInvalidUtf8",
                         "proc.run: invalid-utf8");
            j_root_restore(s, mark);
        }
        {
            /* timeout tuple under stress */
            size_t mark = j_root_mark(s);
            JValue a = sarr(s, 3, g_helper, "sleep", "5000");
            JValue out = j_value_null();
            j_root_push(s, &a);
            CHECK(call_text(s, a, j_value_null(), j_value_null(),
                            j_value_null(), 80, &out) == JR_OK);
            j_root_push(s, &out);
            CHECK(out.tag == JV_TUPLE && j_tuple_len(s, out) == 4u);
            CHECK(j_tuple_get(s, out, 0).tag == JV_INT &&
                  j_tuple_get(s, out, 0).as.i == -1);
            CHECK(j_tuple_get(s, out, 1).tag == JV_BOOL &&
                  j_tuple_get(s, out, 1).as.b == true);
            g_checks++;
            j_root_restore(s, mark);
        }
        {
            /* range error path under stress (timeout too large; no start) */
            size_t mark = j_root_mark(s);
            JValue a = sarr(s, 3, g_helper, "exit", "0");
            j_root_push(s, &a);
            expect_throw(s, "proc.run", a, j_value_null(), j_value_null(),
                         j_value_null(), 2147483648LL, "HostRange",
                         "proc.run: range");
            j_root_restore(s, mark);
        }
    }
    j_gc_set_stress(s, false);
    j_rt_free(s);
    printf("rtf_process GC stress (success/bytes/error/timeout): OK\n");
}

/* ======================================================================== */
/* group 16: two JState instances do not share process state                  */
/* ======================================================================== */

static void test_two_states(void) {
    JState* s1 = new_core_state(false);
    JState* s2 = new_core_state(false);
    {
        size_t mark = j_root_mark(s1);
        JValue a = sarr(s1, 3, g_helper, "exit", "5");
        JValue out = j_value_null();
        j_root_push(s1, &a);
        CHECK(call_text(s1, a, j_value_null(), j_value_null(), j_value_null(),
                        0, &out) == JR_OK);
        CHECK(j_tuple_get(s1, out, 0).as.i == 5);
        j_root_restore(s1, mark);
    }
    {
        size_t mark = j_root_mark(s2);
        JValue a = sarr(s2, 3, g_helper, "exit", "6");
        JValue out = j_value_null();
        j_root_push(s2, &a);
        CHECK(call_text(s2, a, j_value_null(), j_value_null(), j_value_null(),
                        0, &out) == JR_OK);
        CHECK(j_tuple_get(s2, out, 0).as.i == 6);
        j_root_restore(s2, mark);
    }
    j_rt_free(s1);
    j_rt_free(s2);
    printf("rtf_process two-JState isolation: OK\n");
}

/* ======================================================================== */
/* main                                                                      */
/* ======================================================================== */

int main(int argc, char** argv) {
    (void)argc;
    setvbuf(stdout, NULL, _IONBF, 0);
    init_helper(argv[0]);
    test_registry_anchors();
    test_echo_argv();
    test_exit_codes();
    test_text_stdin();
    test_run_bytes();
    test_text_decode();
    test_cwd();
    test_env();
    test_path_resolution();
    test_timeout();
    test_large_output();
    test_grandchild();
    test_param_errors();
    test_repeat_cleanup();
    test_gc_stress();
    test_two_states();
    printf("rtf_process: PASS (%d checks)\n", g_checks);
    free(g_helper);
    return 0;
}
