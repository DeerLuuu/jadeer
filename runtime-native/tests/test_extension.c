/* test_extension.c — core generic Native Extension ABI v1 acceptance test.
 *
 * Exercises a real, non-product smoke DLL (tests/ext_fixture/ext_smoke.c):
 *   - discovery / validation / soft failures / duplicate modules
 *   - LoadLibraryExW -> jadeer_extension_v1 -> descriptor validation -> init
 *   - canonical-name binding + typed dispatch through JV_FUNCTION thunks
 *   - argument tag validation, return validation, JExtStatus -> Host* mapping
 *   - GC stress survival of cached handles, shutdown called exactly once
 *   - JR_ERR_MISSING_EXTENSION vs JR_ERR_MISSING_BUILTIN classification
 *
 * argv[1] = path of the built ext-smoke.dll fixture.  Windows only (the ABI
 * v1 loader is Windows x64); on other platforms the test reports a skip.
 */
#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS 1
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "host_builtins.h"

static int g_checks = 0;

static void failf(const char* fmt, ...) {
    va_list ap;
    fprintf(stderr, "FAIL: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) failf("%s:%d: %s", __FILE__, __LINE__, #cond);          \
    } while (0)

#if !defined(_WIN32)

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    printf("test_extension: SKIP (JExt ABI v1 is Windows x64 only)\n");
    return 0;
}

#else

/* ======================================================================== */
/* file-system helpers                                                       */
/* ======================================================================== */

static bool file_exists(const char* path) {
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static void write_text(const char* path, const char* text) {
    FILE* f = fopen(path, "wb");
    size_t n = strlen(text);
    if (f == NULL) failf("cannot create %s", path);
    if (n > 0 && fwrite(text, 1, n, f) != n) {
        fclose(f);
        failf("short write to %s", path);
    }
    fclose(f);
}

static char* slurp(const char* path) {
    FILE* f = fopen(path, "rb");
    long n;
    char* buf;
    if (f == NULL) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    if (n < 0) {
        fclose(f);
        return NULL;
    }
    buf = (char*)malloc((size_t)n + 1u);
    if (buf == NULL) failf("oom");
    if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static void make_dir(const char* path) {
    if (!CreateDirectoryA(path, NULL)) {
        DWORD e = GetLastError();
        if (e != ERROR_ALREADY_EXISTS) failf("CreateDirectory(%s) failed: %lu",
                                             path, (unsigned long)e);
    }
}

static void copy_file(const char* from, const char* to) {
    if (!CopyFileA(from, to, FALSE)) {
        failf("CopyFile(%s -> %s) failed: %lu", from, to,
              (unsigned long)GetLastError());
    }
}

static void remove_tree(const char* dir) {
    char pattern[1024];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(pattern, sizeof(pattern), "%s\\*", dir);
    h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char child[1024];
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
                continue;
            snprintf(child, sizeof(child), "%s\\%s", dir, fd.cFileName);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                remove_tree(child);
            } else {
                (void)SetFileAttributesA(child, FILE_ATTRIBUTE_NORMAL);
                (void)DeleteFileA(child);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    (void)RemoveDirectoryA(dir);
}

static void set_env(const char* name, const char* value) {
    if (_putenv_s(name, value) != 0) failf("_putenv_s(%s) failed", name);
}

static JState* new_core_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    /* Most assertions below hold unrooted C locals across calls; disable the
     * automatic policy except in the dedicated GC stress test. */
    j_gc_set_auto(s, false);
    return s;
}

/* ======================================================================== */
/* tiny v3 image builder referencing one HOST_BUILTIN name                   */
/* ======================================================================== */

typedef struct TBuf {
    unsigned char* p;
    size_t len;
    size_t cap;
} TBuf;

static void tb_reserve(TBuf* b, size_t extra) {
    size_t need = b->len + extra;
    if (need <= b->cap) return;
    {
        size_t cap = b->cap == 0 ? 128 : b->cap;
        while (cap < need) cap *= 2;
        b->p = (unsigned char*)realloc(b->p, cap);
        if (b->p == NULL) failf("oom");
        b->cap = cap;
    }
}

static void tb_u8(TBuf* b, unsigned v) {
    tb_reserve(b, 1);
    b->p[b->len++] = (unsigned char)v;
}

static void tb_u32(TBuf* b, uint32_t v) {
    tb_reserve(b, 4);
    b->p[b->len++] = (unsigned char)(v & 0xFFu);
    b->p[b->len++] = (unsigned char)((v >> 8) & 0xFFu);
    b->p[b->len++] = (unsigned char)((v >> 16) & 0xFFu);
    b->p[b->len++] = (unsigned char)((v >> 24) & 0xFFu);
}

static void tb_put(TBuf* b, const void* src, size_t n) {
    tb_reserve(b, n);
    memcpy(b->p + b->len, src, n);
    b->len += n;
}

static size_t tb_rec_begin(TBuf* b, unsigned char tag) {
    size_t len_pos;
    tb_u8(b, tag);
    len_pos = b->len;
    tb_u32(b, 0);
    return len_pos;
}

static void tb_rec_end(TBuf* b, size_t len_pos) {
    uint32_t bl = (uint32_t)(b->len - (len_pos + 4u));
    b->p[len_pos] = (unsigned char)(bl & 0xFFu);
    b->p[len_pos + 1] = (unsigned char)((bl >> 8) & 0xFFu);
    b->p[len_pos + 2] = (unsigned char)((bl >> 16) & 0xFFu);
    b->p[len_pos + 3] = (unsigned char)((bl >> 24) & 0xFFu);
}

static void tb_string(TBuf* b, const char* text) {
    size_t lp = tb_rec_begin(b, 0x04);
    tb_u32(b, (uint32_t)strlen(text));
    tb_put(b, text, strlen(text));
    tb_rec_end(b, lp);
}

/* v3 image: module "m", function main() -> LOAD_CONST 0 ; RET.
 * Constant record 0 is a HOST_BUILTIN (0x0C) naming `name`; the module loads
 * only if the name is bound (core table first, then loaded extensions). */
static void make_builtin_image(TBuf* b, const char* name) {
    unsigned char hdr[32];
    size_t lp;
    memset(b, 0, sizeof(*b));
    memset(hdr, 0, sizeof hdr);
    memcpy(hdr, "JADEERBC", 8);
    hdr[8] = 3u; /* version 3, rest of the version word stays 0 */
    hdr[16] = 6u; /* pool_count = 6 */
    hdr[20] = 5u; /* root module index = 5 */
    tb_put(b, hdr, 32);
    tb_string(b, "m");     /* 0 */
    tb_string(b, "main");  /* 1 */
    tb_string(b, name);    /* 2 */
    lp = tb_rec_begin(b, 0x0Cu); /* 3: HOST_BUILTIN -> name_ref 2 */
    tb_u32(b, 2u);
    tb_rec_end(b, lp);
    lp = tb_rec_begin(b, 0x0Au); /* 4: function "main" */
    tb_u32(b, 1u);               /* name_ref */
    tb_u32(b, 0u);               /* arity */
    tb_u32(b, 0u);               /* local_count */
    tb_u8(b, 0u);                /* flags */
    tb_u32(b, 1u);               /* const_count */
    tb_u32(b, 3u);               /* const 0 = HOST_BUILTIN record */
    tb_u32(b, 2u);               /* code_len */
    tb_u32(b, j_vm_encode_op(JO_LOAD_CONST, 0u));
    tb_u32(b, j_vm_encode_op(JO_RET, 0u));
    tb_u32(b, 0u);               /* ex_count */
    tb_rec_end(b, lp);
    lp = tb_rec_begin(b, 0x09u); /* 5: module "m" */
    tb_u8(b, 0x03u);
    tb_u32(b, 0u);               /* name_ref */
    tb_u32(b, 1u);               /* function_count */
    tb_u32(b, 4u);               /* function index */
    tb_u32(b, 0u);               /* global_count */
    tb_rec_end(b, lp);
}

static JResult load_name(JState* s, const char* name, JValue* out_module) {
    TBuf img;
    JValue mod = j_value_null();
    JResult rc;
    make_builtin_image(&img, name);
    rc = j_bc_load(s, (const char*)img.p, img.len, &mod);
    free(img.p);
    if (out_module != NULL) *out_module = mod;
    return rc;
}

/* ======================================================================== */
/* fixture DLL test-control surface                                          */
/* ======================================================================== */

typedef struct ExtSmokeTestState {
    int init_count;
    int shutdown_count;
    int dispatch_count;
    int ping_count;
    int fail_init;
} ExtSmokeTestState;

static ExtSmokeTestState* g_fixture_state = NULL;

static ExtSmokeTestState* fixture_state(const char* dll_abs) {
    wchar_t wpath[1024];
    HMODULE h;
    if (MultiByteToWideChar(CP_ACP, 0, dll_abs, -1, wpath, 1024) == 0)
        return NULL;
    h = GetModuleHandleW(wpath);
    if (h == NULL) {
        /* keep one reference so the fixture stays inspectable after j_rt_free
         * (the loader itself never calls FreeLibrary) */
        h = LoadLibraryW(wpath);
    }
    if (h == NULL) return NULL;
    {
        typedef ExtSmokeTestState* (*GetStateFn)(void);
        GetStateFn fn = (GetStateFn)(void*)GetProcAddress(h, "jadeer_ext_test_state");
        if (fn == NULL) return NULL;
        return fn();
    }
}

/* ======================================================================== */
/* paths                                                                     */
/* ======================================================================== */

static char g_base[1024];       /* absolute temp base */
static char g_extroot[1200];    /* <base>\extensions */
static char g_fixture_dll[1200]; /* <extroot>\extsmoke\ext-smoke.dll */
static char g_fixture_json[1200];
static char g_orig_cwd[1024];

static const char* k_manifest =
    "{\n"
    "  \"manifest_version\": 1,\n"
    "  \"abi_version\": 1,\n"
    "  \"name\": \"jadeer-ext-smoke\",\n"
    "  \"version\": \"0.1.0\",\n"
    "  \"module\": \"std.extsmoke\",\n"
    "  \"library\": \"ext-smoke.dll\",\n"
    "  \"functions\": [\n"
    "    {\"name\": \"add\", \"signature\": \"i64(i64,i64)\"},\n"
    "    {\"name\": \"greet\", \"signature\": \"String(String)\"},\n"
    "    {\"name\": \"is_even\", \"signature\": \"bool(i64)\"},\n"
    "    {\"name\": \"half\", \"signature\": \"f64(f64)\"},\n"
    "    {\"name\": \"ping\", \"signature\": \"void()\"},\n"
    "    {\"name\": \"fail_bad_arg\", \"signature\": \"void()\"},\n"
    "    {\"name\": \"fail_bad_state\", \"signature\": \"void()\"},\n"
    "    {\"name\": \"fail_unsupported\", \"signature\": \"void()\"},\n"
    "    {\"name\": \"fail_engine\", \"signature\": \"void()\"},\n"
    "    {\"name\": \"fail_oom\", \"signature\": \"void()\"},\n"
    "    {\"name\": \"fail_internal\", \"signature\": \"void()\"},\n"
    "    {\"name\": \"bad_return_tag\", \"signature\": \"i64()\"},\n"
    "    {\"name\": \"bad_return_reserved\", \"signature\": \"i64()\"},\n"
    "    {\"name\": \"bad_return_string\", \"signature\": \"String()\"},\n"
    "    {\"name\": \"bad_return_utf8\", \"signature\": \"String()\"},\n"
    "    {\"name\": \"echo_string\", \"signature\": \"String(String)\"},\n"
    "    {\"name\": \"concat3\", \"signature\": \"String(String,String,String)\"},\n"
    "    {\"name\": \"sum_to\", \"signature\": \"i64(i64)\"}\n"
    "  ]\n"
    "}\n";

static void make_subdir(const char* parent, const char* name, char* out,
                        size_t cap) {
    snprintf(out, cap, "%s\\%s", parent, name);
    make_dir(out);
}

/* ======================================================================== */
/* helpers to call bound extension functions                                 */
/* ======================================================================== */

static JValue bind_ext(JState* s, const char* canonical) {
    JValue fn = j_ext_bind_function(s, canonical, strlen(canonical));
    CHECK(fn.tag == JV_FUNCTION);
    return fn;
}

static const char* throwable_class_text(JState* s, JValue thr) {
    JValue cls = j_throwable_class(s, thr);
    JValue name = j_class_name(s, cls);
    CHECK(name.tag == JV_STRING);
    return j_string_data(s, name);
}

static const char* throwable_message_text(JState* s, JValue thr) {
    JValue msg = j_throwable_message(s, thr);
    CHECK(msg.tag == JV_STRING);
    return j_string_data(s, msg);
}

/* ======================================================================== */
/* tests                                                                     */
/* ======================================================================== */

static void test_discover_and_call(void) {
    JState* s = new_core_state();
    JValue fn, out;
    JValue args[3];
    JValue name_str;
    char embedded[3];
    char* dll_copy_for_state;
    size_t len;

    CHECK(j_ext_loaded_count(s) == 0);
    CHECK(j_ext_discover(s) == JR_OK);
    CHECK(j_ext_loaded_count(s) == 0);
    CHECK(!j_ext_function_exists(s, "std.extsmoke.add", 16));
    CHECK(j_ext_load_all(s) == JR_OK);
    CHECK(j_ext_loaded_count(s) == 1);
    CHECK(j_ext_function_exists(s, "std.extsmoke.add", 16));
    CHECK(!j_ext_function_exists(s, "std.extsmoke.nope", 16));
    /* idempotent: no second init */
    CHECK(j_ext_load_all(s) == JR_OK);
    CHECK(j_ext_loaded_count(s) == 1);
    CHECK(g_fixture_state->init_count == 1);
    CHECK(g_fixture_state->shutdown_count == 0);

    /* add(40, 2) = 42 */
    fn = bind_ext(s, "std.extsmoke.add");
    CHECK(j_function_arity(s, fn) == 2);
    CHECK(!j_function_is_variadic(s, fn));
    args[0] = j_value_int(40);
    args[1] = j_value_int(2);
    out = j_value_null();
    CHECK(j_function_call(s, fn, args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 42);
    /* int64 extremes */
    args[0] = j_value_int(INT64_MAX - 1);
    args[1] = j_value_int(1);
    CHECK(j_function_call(s, fn, args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == INT64_MAX);
    /* same canonical name binds to the same handle */
    {
        JValue fn2 = j_ext_bind_function(s, "std.extsmoke.add", 16);
        CHECK(fn2.tag == JV_FUNCTION && fn2.as.ptr == fn.as.ptr);
    }

    /* greet("Ada") = "hello, Ada" */
    fn = bind_ext(s, "std.extsmoke.greet");
    CHECK(j_function_arity(s, fn) == 1);
    CHECK(j_string_new(s, "Ada", 3, &name_str) == JR_OK);
    args[0] = name_str;
    out = j_value_null();
    CHECK(j_function_call(s, fn, args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    CHECK(j_string_len(s, out) == 10);
    CHECK(memcmp(j_string_data(s, out), "hello, Ada", 10) == 0);

    /* embedded NUL in the input string is preserved (len-based, not C-string) */
    embedded[0] = 'A';
    embedded[1] = '\0';
    embedded[2] = 'B';
    CHECK(j_string_new(s, embedded, 3, &name_str) == JR_OK);
    args[0] = name_str;
    out = j_value_null();
    CHECK(j_function_call(s, fn, args, 1, &out) == JR_OK);
    len = j_string_len(s, out);
    CHECK(len == 10);
    CHECK(memcmp(j_string_data(s, out), "hello, A\0B", 10) == 0);

    /* echo_string: UTF-8 round trip (2/3/4-byte sequences) */
    fn = bind_ext(s, "std.extsmoke.echo_string");
    {
        const char* u = "h\xC3\xA9llo \xE4\xB8\xAD\xE6\x96\x87 \xF0\x9F\x98\x80";
        size_t ul = strlen(u);
        CHECK(j_string_new(s, u, ul, &name_str) == JR_OK);
        args[0] = name_str;
        out = j_value_null();
        CHECK(j_function_call(s, fn, args, 1, &out) == JR_OK);
        CHECK(out.tag == JV_STRING);
        CHECK(j_string_len(s, out) == ul);
        CHECK(memcmp(j_string_data(s, out), u, ul) == 0);
    }

    /* concat3: 3 String arguments */
    fn = bind_ext(s, "std.extsmoke.concat3");
    CHECK(j_function_arity(s, fn) == 3);
    {
        JValue a, b, c;
        CHECK(j_string_new(s, "x", 1, &a) == JR_OK);
        CHECK(j_string_new(s, "\xE4\xB8\xAD", 3, &b) == JR_OK);
        CHECK(j_string_new(s, "", 0, &c) == JR_OK);
        args[0] = a;
        args[1] = b;
        args[2] = c;
        out = j_value_null();
        CHECK(j_function_call(s, fn, args, 3, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && j_string_len(s, out) == 4);
        CHECK(memcmp(j_string_data(s, out), "x\xE4\xB8\xAD", 4) == 0);
        /* empty result: zero-length String */
        args[0] = c;
        args[1] = c;
        args[2] = c;
        out = j_value_null();
        CHECK(j_function_call(s, fn, args, 3, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && j_string_len(s, out) == 0);
    }

    /* bool */
    fn = bind_ext(s, "std.extsmoke.is_even");
    args[0] = j_value_int(4);
    out = j_value_null();
    CHECK(j_function_call(s, fn, args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    args[0] = j_value_int(5);
    CHECK(j_function_call(s, fn, args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);

    /* f64 */
    fn = bind_ext(s, "std.extsmoke.half");
    args[0] = j_value_float(7.0);
    out = j_value_null();
    CHECK(j_function_call(s, fn, args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT && out.as.f == 3.5);

    /* void: out becomes JV_NULL, ping counter advanced */
    fn = bind_ext(s, "std.extsmoke.ping");
    CHECK(j_function_arity(s, fn) == 0);
    {
        int before = g_fixture_state->ping_count;
        out = j_value_int(123);
        CHECK(j_function_call(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        CHECK(g_fixture_state->ping_count == before + 1);
    }

    /* sum_to(100) = 5050 (i64 loop) */
    fn = bind_ext(s, "std.extsmoke.sum_to");
    args[0] = j_value_int(100);
    out = j_value_null();
    CHECK(j_function_call(s, fn, args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 5050);

    dll_copy_for_state = g_fixture_dll;
    CHECK(fixture_state(dll_copy_for_state) == g_fixture_state);
    j_rt_free(s);
    CHECK(g_fixture_state->shutdown_count == 1);
    printf("ok: discover/load/bind/call (typed dispatch, strings, int64, GC handles)\n");
}

static void test_error_mapping(void) {
    JState* s = new_core_state();
    struct {
        const char* name;
        const char* cls;
        const char* token;
        const char* detail;
    } cases[] = {
        {"std.extsmoke.fail_bad_arg", "HostBadArg", "bad-arg", "synthetic bad-arg from ext"},
        {"std.extsmoke.fail_bad_state", "HostBadState", "bad-state", "synthetic bad-state from ext"},
        {"std.extsmoke.fail_unsupported", "HostBadArg", "unsupported", "synthetic unsupported from ext"},
        {"std.extsmoke.fail_engine", "HostError", "engine", "synthetic engine failure (code 4)"},
        {"std.extsmoke.fail_oom", "HostError", "out-of-memory", "synthetic out-of-memory"},
        {"std.extsmoke.fail_internal", "HostError", "internal", "synthetic internal error"}
    };
    size_t i;
    CHECK(j_ext_load_all(s) == JR_OK);
    CHECK(j_ext_loaded_count(s) == 1);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        JValue fn = bind_ext(s, cases[i].name);
        JValue out = j_value_null();
        JResult rc = j_function_call(s, fn, NULL, 0, &out);
        char prefix[256];
        CHECK(rc == JR_ERR_THROWN);
        CHECK(j_value_is_throwable(out));
        CHECK(strcmp(throwable_class_text(s, out), cases[i].cls) == 0);
        snprintf(prefix, sizeof(prefix), "%s: %s: %s", cases[i].name,
                 cases[i].token, cases[i].detail);
        CHECK(strcmp(throwable_message_text(s, out), prefix) == 0);
        /* the reported Host class handle matches the Host class table */
        {
            JValue cls = j_host_bind_class(s, cases[i].cls,
                                           strlen(cases[i].cls));
            CHECK(cls.tag == JV_OBJECT);
            CHECK(j_throwable_matches(s, out, cls));
        }
    }
    j_rt_free(s);
    printf("ok: JExtStatus -> Host* exception mapping (6 statuses + class identity)\n");
}

static void test_bad_args_and_returns(void) {
    JState* s = new_core_state();
    JValue fn, out, args[2];
    int before;
    CHECK(j_ext_load_all(s) == JR_OK);

    /* wrong argument tag -> HostBadArg BEFORE dispatch (no extension call) */
    fn = bind_ext(s, "std.extsmoke.add");
    before = g_fixture_state->dispatch_count;
    args[0] = j_value_bool(true);
    args[1] = j_value_int(1);
    out = j_value_null();
    CHECK(j_function_call(s, fn, args, 2, &out) == JR_ERR_THROWN);
    CHECK(g_fixture_state->dispatch_count == before);
    CHECK(strcmp(throwable_class_text(s, out), "HostBadArg") == 0);
    CHECK(strstr(throwable_message_text(s, out),
                 "std.extsmoke.add: bad-arg: argument 1: expected i64, got bool") != NULL);
    /* the extension is still usable afterwards */
    args[0] = j_value_int(1);
    args[1] = j_value_int(2);
    out = j_value_null();
    CHECK(j_function_call(s, fn, args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 3);
    CHECK(g_fixture_state->dispatch_count == before + 1);

    /* float for i64, string for f64, int for String */
    fn = bind_ext(s, "std.extsmoke.half");
    args[0] = j_value_int(1);
    out = j_value_null();
    CHECK(j_function_call(s, fn, args, 1, &out) == JR_ERR_THROWN);
    CHECK(strstr(throwable_message_text(s, out),
                 "std.extsmoke.half: bad-arg: argument 1: expected f64, got i64") != NULL);
    CHECK(strcmp(throwable_class_text(s, out), "HostBadArg") == 0);

    fn = bind_ext(s, "std.extsmoke.echo_string");
    args[0] = j_value_int(7);
    out = j_value_null();
    CHECK(j_function_call(s, fn, args, 1, &out) == JR_ERR_THROWN);
    CHECK(strstr(throwable_message_text(s, out),
                 "std.extsmoke.echo_string: bad-arg: argument 1: expected String, got i64") != NULL);

    /* extension contract violations -> HostError "bad-return" */
    {
        const char* names[] = {"std.extsmoke.bad_return_tag",
                               "std.extsmoke.bad_return_reserved",
                               "std.extsmoke.bad_return_string",
                               "std.extsmoke.bad_return_utf8"};
        size_t i;
        for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
            fn = bind_ext(s, names[i]);
            out = j_value_null();
            CHECK(j_function_call(s, fn, NULL, 0, &out) == JR_ERR_THROWN);
            CHECK(strcmp(throwable_class_text(s, out), "HostError") == 0);
            CHECK(strstr(throwable_message_text(s, out), "bad-return") != NULL);
            CHECK(strncmp(throwable_message_text(s, out), names[i], strlen(names[i])) == 0);
        }
    }
    j_rt_free(s);
    printf("ok: argument tag guard, bad-return guard, extension usable after errors\n");
}

static void test_gc_stress(void) {
    JState* s = j_rt_new();
    JValue fn, out;
    JValue args[2];
    size_t i;
    size_t mark;
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    CHECK(j_ext_load_all(s) == JR_OK);
    fn = bind_ext(s, "std.extsmoke.echo_string");
    j_gc_set_stress(s, true);
    mark = j_root_mark(s);
    j_root_push(s, &fn);
    for (i = 0; i < 200; ++i) {
        char buf[32];
        JValue str;
        snprintf(buf, sizeof(buf), "gc-%lu", (unsigned long)i);
        CHECK(j_string_new(s, buf, strlen(buf), &str) == JR_OK);
        args[0] = str;
        out = j_value_null();
        j_root_push(s, &args[0]);
        CHECK(j_function_call(s, fn, args, 1, &out) == JR_OK);
        j_root_push(s, &out);
        CHECK(out.tag == JV_STRING);
        CHECK(j_string_len(s, out) == strlen(buf));
        CHECK(memcmp(j_string_data(s, out), buf, strlen(buf)) == 0);
    }
    j_root_restore(s, mark);
    j_gc_collect(s);
    /* cached handle survives explicit collection and is still callable */
    CHECK(j_ext_function_exists(s, "std.extsmoke.add", 16));
    {
        JValue add = bind_ext(s, "std.extsmoke.add");
        JValue a = j_value_int(2), b = j_value_int(3);
        JValue sum = j_value_null();
        size_t m2 = j_root_mark(s);
        j_root_push(s, &add);
        args[0] = a;
        args[1] = b;
        CHECK(j_function_call(s, add, args, 2, &sum) == JR_OK);
        CHECK(sum.tag == JV_INT && sum.as.i == 5);
        j_root_restore(s, m2);
    }
    j_gc_set_stress(s, false);
    j_rt_free(s);
    printf("ok: GC stress (stress collections + explicit collection) keeps handles/call intact\n");
}

static void test_missing_extension(void) {
    JState* s;
    JValue mod;
    JValue fn, out, args[2];
    TBuf img;

    set_env("JADEER_EXTENSION_PATH", "");
    /* cwd = base, which has extensions/ (fixture present) */
    s = new_core_state();
    /* no discovery unless the host asks */
    CHECK(j_ext_loaded_count(s) == 0);
    CHECK(load_name(s, "std.extsmoke.add", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(strcmp(j_ext_missing_name(s), "std.extsmoke.add") == 0);
    CHECK(strstr(j_ext_missing_detail(s), "no manifest declares") != NULL);
    CHECK(strstr(j_ext_missing_detail(s), "std.extsmoke.add") != NULL);
    /* any std.*-shaped unknown canonical name is also a missing extension */
    CHECK(load_name(s, "std.unknown.thing", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(strcmp(j_ext_missing_name(s), "std.unknown.thing") == 0);
    /* other unknown names keep the frozen missing-builtin classification */
    CHECK(load_name(s, "no.such.builtin", NULL) == JR_ERR_MISSING_BUILTIN);
    /* core names still bind normally */
    CHECK(load_name(s, "fs.read_text", &mod) == JR_OK);
    j_rt_free(s);

    /* now the same state loads the extension and the image binds */
    s = new_core_state();
    CHECK(j_ext_load_all(s) == JR_OK);
    CHECK(j_ext_loaded_count(s) == 1);
    CHECK(load_name(s, "std.extsmoke.add", &mod) == JR_OK);
    {
        JValue fnv = j_vm_module_function_at(s, mod, 0);
        CHECK(fnv.tag == JV_BYTECODE_FN);
        fn = j_vm_function_const_at(s, fnv, 0);
        CHECK(fn.tag == JV_FUNCTION);
        CHECK(j_function_arity(s, fn) == 2);
        args[0] = j_value_int(20);
        args[1] = j_value_int(22);
        out = j_value_null();
        CHECK(j_function_call(s, fn, args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 42);
    }
    j_rt_free(s);

    /* --no-builtins analogue: empty registry, no discovery -> extension name
     * is MISSING_EXTENSION while a core name stays MISSING_BUILTIN */
    s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_auto(s, false);
    j_host_builtins_set(s, J_HOST_SET_NONE);
    CHECK(load_name(s, "std.extsmoke.add", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(load_name(s, "fs.read_text", NULL) == JR_ERR_MISSING_BUILTIN);
    j_rt_free(s);

    (void)img;
    printf("ok: missing extension classification (no manifest, no-builtins) and later binding\n");
}

static void test_manifest_failures(void) {
    char sub[1200];
    char d[1200];
    char f[1200];
    char body[4096];
    JState* s;
    JValue mod;

    /* (a) library missing: manifest valid, DLL absent */
    make_subdir(g_extroot, "missingdll", sub, sizeof(sub));
    snprintf(body, sizeof(body),
             "{\"manifest_version\":1,\"abi_version\":1,"
             "\"name\":\"jadeer-missing-dll\",\"version\":\"1.0.0\","
             "\"module\":\"std.missingmod\",\"library\":\"absent.dll\","
             "\"functions\":[{\"name\":\"f\",\"signature\":\"void()\"}]}");
    snprintf(f, sizeof(f), "%s\\jadeer-extension.json", sub);
    write_text(f, body);

    /* (b) invalid JSON */
    make_subdir(g_extroot, "badjson", sub, sizeof(sub));
    snprintf(f, sizeof(f), "%s\\jadeer-extension.json", sub);
    write_text(f, "{\"manifest_version\": 1, \"name\": ");

    /* (c) invalid field: bad signature */
    make_subdir(g_extroot, "badsig", sub, sizeof(sub));
    snprintf(body, sizeof(body),
             "{\"manifest_version\":1,\"abi_version\":1,"
             "\"name\":\"jadeer-bad-sig\",\"version\":\"1.0.0\","
             "\"module\":\"std.badsig\",\"library\":\"x.dll\","
             "\"functions\":[{\"name\":\"f\",\"signature\":\"void( )\"}]}");
    snprintf(f, sizeof(f), "%s\\jadeer-extension.json", sub);
    write_text(f, body);

    /* (d) descriptor name mismatch: valid manifest + the real smoke DLL */
    make_subdir(g_extroot, "wrongname", sub, sizeof(sub));
    snprintf(d, sizeof(d), "%s\\ext-smoke.dll", sub);
    copy_file(g_fixture_dll, d);
    snprintf(body, sizeof(body),
             "{\"manifest_version\":1,\"abi_version\":1,"
             "\"name\":\"other-name\",\"version\":\"0.1.0\","
             "\"module\":\"std.wrongname\",\"library\":\"ext-smoke.dll\","
             "\"functions\":");
    /* reuse the real function list by rewriting the manifest's name/module */
    {
        const char* p = strstr(k_manifest, "\"functions\": [");
        CHECK(p != NULL);
        p = strchr(p, '[');
        CHECK(p != NULL);
        snprintf(body + strlen(body), sizeof(body) - strlen(body), "%s", p);
    }
    snprintf(f, sizeof(f), "%s\\jadeer-extension.json", sub);
    write_text(f, body);

    s = new_core_state();
    CHECK(j_ext_load_all(s) == JR_OK); /* soft failures never abort */
    CHECK(j_ext_loaded_count(s) == 1); /* only the good smoke extension */
    CHECK(load_name(s, "std.extsmoke.add", NULL) == JR_OK);

    /* declared by the missing-dll manifest -> missing extension with reason */
    CHECK(load_name(s, "std.missingmod.f", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(strcmp(j_ext_missing_name(s), "std.missingmod.f") == 0);
    CHECK(strstr(j_ext_missing_detail(s), "declared by extension 'jadeer-missing-dll'") != NULL);
    CHECK(strstr(j_ext_missing_detail(s), "library not found:") != NULL);
    CHECK(strstr(j_ext_missing_detail(s), "absent.dll") != NULL);

    /* declared by the ABI-mismatching manifest */
    CHECK(load_name(s, "std.wrongname.add", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(strcmp(j_ext_missing_name(s), "std.wrongname.add") == 0);
    CHECK(strstr(j_ext_missing_detail(s), "declared by extension 'other-name'") != NULL);
    CHECK(strstr(j_ext_missing_detail(s), "ABI mismatch:") != NULL);

    /* invalid manifests are recorded; std.* name nobody validly declares */
    CHECK(load_name(s, "std.badjson.x", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(strstr(j_ext_missing_detail(s), "no manifest declares") != NULL);
    CHECK(strstr(j_ext_missing_detail(s), "invalid manifest") != NULL);
    j_rt_free(s);

    /* explicit loader return codes */
    s = new_core_state();
    /* cwd-relative-ish explicit load of the good manifest (absolute path) */
    snprintf(f, sizeof(f), "%s\\extsmoke\\jadeer-extension.json", g_extroot);
    CHECK(j_ext_load_manifest(s, f) == JR_OK);
    CHECK(j_ext_loaded_count(s) == 1);
    j_rt_free(s);
    printf("ok: manifest failures are soft; missing-dll/ABI reasons surface via diagnostics\n");
}

static void test_init_failure_and_explicit_loader(void) {
    JState* s;
    char path[1200];
    int shutdown_before;

    /* init failure: env flag makes the fixture's init return JEXT_ERR_ENGINE */
    set_env("JADEER_EXT_SMOKE_INIT_FAIL", "1");
    shutdown_before = g_fixture_state->shutdown_count;
    s = new_core_state();
    CHECK(j_ext_load_all(s) == JR_OK);
    CHECK(j_ext_loaded_count(s) == 0);
    CHECK(load_name(s, "std.extsmoke.add", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(strstr(j_ext_missing_detail(s), "declared by extension 'jadeer-ext-smoke'") != NULL);
    CHECK(strstr(j_ext_missing_detail(s), "init failed:") != NULL);
    j_rt_free(s);
    /* a failed init must NOT be followed by shutdown */
    CHECK(g_fixture_state->shutdown_count == shutdown_before);
    set_env("JADEER_EXT_SMOKE_INIT_FAIL", "");

    /* explicit j_ext_load_manifest on a clean cwd with no automatic discovery */
    set_env("JADEER_EXTENSION_PATH", "");
    {
        char save[1024];
        char empty[1024];
        GetCurrentDirectoryA(sizeof(save), save);
        snprintf(empty, sizeof(empty), "%s\\noext", g_base);
        make_dir(empty);
        CHECK(SetCurrentDirectoryA(empty) != 0);
        s = new_core_state();
        CHECK(j_ext_loaded_count(s) == 0);
        snprintf(path, sizeof(path), "%s\\extsmoke\\jadeer-extension.json",
                 g_extroot);
        CHECK(j_ext_load_manifest(s, path) == JR_OK);
        CHECK(j_ext_loaded_count(s) == 1);
        CHECK(j_ext_function_exists(s, "std.extsmoke.add", 16));
        /* explicit loader is idempotent for the same manifest */
        CHECK(j_ext_load_manifest(s, path) == JR_OK);
        CHECK(j_ext_loaded_count(s) == 1);
        j_rt_free(s);
        CHECK(SetCurrentDirectoryA(save) != 0);
    }
    /* explicit loader error codes */
    {
        char sub[1200];
        char f[1200];
        make_subdir(g_extroot, "explicitbad", sub, sizeof(sub));
        snprintf(f, sizeof(f), "%s\\jadeer-extension.json", sub);
        write_text(f, "{not json");
        s = new_core_state();
        CHECK(j_ext_load_manifest(s, f) == JR_ERR_EXTENSION_ABI);
        snprintf(f, sizeof(f), "%s\\extsmoke\\absent-manifest.json", g_extroot);
        CHECK(j_ext_load_manifest(s, f) == JR_ERR_EXTENSION_ABI);
        j_rt_free(s);
    }
    set_env("JADEER_EXTENSION_PATH", g_extroot);
    printf("ok: init failure (no shutdown), explicit loader path and error codes\n");
}

static void test_shutdown_once_per_state(void) {
    JState* s = new_core_state();
    int init0 = g_fixture_state->init_count;
    int shut0 = g_fixture_state->shutdown_count;
    CHECK(j_ext_load_all(s) == JR_OK);
    CHECK(g_fixture_state->init_count == init0 + 1);
    CHECK(j_ext_loaded_count(s) == 1);
    j_rt_free(s);
    CHECK(g_fixture_state->shutdown_count == shut0 + 1);
    /* a second JState gets its own init/shutdown pair */
    s = new_core_state();
    CHECK(j_ext_load_all(s) == JR_OK);
    CHECK(g_fixture_state->init_count == init0 + 2);
    j_rt_free(s);
    CHECK(g_fixture_state->shutdown_count == shut0 + 2);
    /* a state that never loaded extensions never calls shutdown */
    s = new_core_state();
    j_rt_free(s);
    CHECK(g_fixture_state->shutdown_count == shut0 + 2);
    printf("ok: init once per state, shutdown exactly once at j_rt_free\n");
}

static void test_duplicate_module(void) {
    char sub[1200], f[1200];
    JState* s;
    /* add a second valid manifest for module std.extsmoke (different name,
     * different library file name -> must be a duplicate-module config error) */
    make_subdir(g_extroot, "extsmoke2", sub, sizeof(sub));
    snprintf(f, sizeof(f), "%s\\jadeer-extension.json", sub);
    write_text(f,
               "{\"manifest_version\":1,\"abi_version\":1,"
               "\"name\":\"jadeer-ext-smoke2\",\"version\":\"0.1.0\","
               "\"module\":\"std.extsmoke\",\"library\":\"ext-smoke.dll\","
               "\"functions\":[{\"name\":\"add\",\"signature\":\"i64(i64,i64)\"}]}");
    s = new_core_state();
    CHECK(j_ext_load_all(s) == JR_OK);
    /* both declarations are unavailable; the module no longer resolves */
    CHECK(j_ext_loaded_count(s) == 0);
    CHECK(load_name(s, "std.extsmoke.add", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(strstr(j_ext_missing_detail(s), "duplicate module") != NULL);
    j_rt_free(s);
    /* remove the conflicting manifest again for later tests */
    remove_tree(sub);
    printf("ok: duplicate module declaration marks the module unavailable\n");
}

/* Build a manifest with `count` distinct functions named f0..f{count-1}.
 * The library does not exist: the manifest is still validated (and a valid
 * one becomes a "declared by extension ... library not found" lookup result),
 * which is exactly what the loader-level function-count boundary needs. */
static void write_limit_manifest(const char* root, const char* subdir, int count) {
    char sub[1200];
    char f[1200];
    size_t cap;
    char* text;
    size_t len = 0;
    int i;

    make_subdir(root, subdir, sub, sizeof(sub));
    snprintf(f, sizeof(f), "%s\\jadeer-extension.json", sub);
    cap = 256u + (size_t)count * 64u;
    text = (char*)malloc(cap);
    if (text == NULL) failf("oom");
    len += (size_t)snprintf(text + len, cap - len,
                            "{\"manifest_version\":1,\"abi_version\":1,"
                            "\"name\":\"jadeer-biglimit\",\"version\":\"1.0.0\","
                            "\"module\":\"std.biglimit\",\"library\":\"absent.dll\","
                            "\"functions\":[");
    for (i = 0; i < count; ++i) {
        len += (size_t)snprintf(text + len, cap - len,
                                "%s{\"name\":\"f%d\",\"signature\":\"i64(i64)\"}",
                                i == 0 ? "" : ",", i);
    }
    snprintf(text + len, cap - len, "]}");
    write_text(f, text);
    free(text);
}

/* 0.5.0 (Batch 1): the runtime loader's function-count limit went 1..64 ->
 * 1..256, matching the compiler registry.  Both sides of the new boundary are
 * asserted here: 256 functions validate (and the last index, 255, is
 * resolvable), 257 functions are rejected with the new reason text. */
static void test_function_count_limit(void) {
    char root[1200];
    JState* s;

    snprintf(root, sizeof(root), "%s\\limit256", g_base);
    make_dir(root);
    write_limit_manifest(root, "biglimit", 256);
    /* cwd=root with JADEER_EXTENSION_PATH=root: only the limit manifest is
     * discovered (not the ext-smoke fixture under g_extroot). */
    CHECK(SetCurrentDirectoryA(root) != 0);
    set_env("JADEER_EXTENSION_PATH", root);
    s = new_core_state();
    CHECK(j_ext_load_all(s) == JR_OK); /* soft failure: library absent */
    CHECK(j_ext_loaded_count(s) == 0);
    CHECK(load_name(s, "std.biglimit.f0", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(strstr(j_ext_missing_detail(s), "declared by extension 'jadeer-biglimit'") != NULL);
    CHECK(strstr(j_ext_missing_detail(s), "library not found") != NULL);
    CHECK(load_name(s, "std.biglimit.f255", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(strstr(j_ext_missing_detail(s), "declared by extension 'jadeer-biglimit'") != NULL);
    CHECK(strstr(j_ext_missing_detail(s), "library not found") != NULL);
    j_rt_free(s);

    snprintf(root, sizeof(root), "%s\\limit257", g_base);
    make_dir(root);
    write_limit_manifest(root, "biglimit", 257);
    CHECK(SetCurrentDirectoryA(root) != 0);
    set_env("JADEER_EXTENSION_PATH", root);
    s = new_core_state();
    CHECK(j_ext_load_all(s) == JR_OK); /* the 257-function manifest is invalid */
    CHECK(j_ext_loaded_count(s) == 0);
    CHECK(load_name(s, "std.biglimit.f0", NULL) == JR_ERR_MISSING_EXTENSION);
    CHECK(strstr(j_ext_missing_detail(s), "no manifest declares 'std.biglimit.f0'") != NULL);
    CHECK(strstr(j_ext_missing_detail(s), "invalid manifest") != NULL);
    CHECK(strstr(j_ext_missing_detail(s), "1..256 entries") != NULL);
    j_rt_free(s);

    CHECK(SetCurrentDirectoryA(g_base) != 0);
    set_env("JADEER_EXTENSION_PATH", g_extroot);
    printf("ok: extension function-count limit is 1..256 (256 accepted, 257 rejected)\n");
}

/* ======================================================================== */
/* main                                                                      */
/* ======================================================================== */

int main(int argc, char** argv) {
    const char* fixture_dll;
    char extsub[1200];
    int i;

    if (argc < 2) {
        fprintf(stderr, "usage: test_extension <ext-smoke.dll>\n");
        return 2;
    }
    fixture_dll = argv[1];
    CHECK(file_exists(fixture_dll));
    CHECK(GetCurrentDirectoryA(sizeof(g_orig_cwd), g_orig_cwd) != 0);
    snprintf(g_base, sizeof(g_base), "%s\\_t3_ext_test_%lu", g_orig_cwd,
             (unsigned long)GetCurrentProcessId());
    remove_tree(g_base);
    make_dir(g_base);
    snprintf(g_extroot, sizeof(g_extroot), "%s\\extensions", g_base);
    make_dir(g_extroot);
    make_subdir(g_extroot, "extsmoke", extsub, sizeof(extsub));
    snprintf(g_fixture_dll, sizeof(g_fixture_dll), "%s\\ext-smoke.dll", extsub);
    snprintf(g_fixture_json, sizeof(g_fixture_json),
             "%s\\jadeer-extension.json", extsub);
    copy_file(fixture_dll, g_fixture_dll);
    write_text(g_fixture_json, k_manifest);
    CHECK(SetCurrentDirectoryA(g_base) != 0);
    set_env("JADEER_EXTENSION_PATH", g_extroot);
    set_env("JADEER_EXT_SMOKE_INIT_FAIL", "");
    g_fixture_state = fixture_state(g_fixture_dll);
    CHECK(g_fixture_state != NULL);

    test_discover_and_call();
    test_error_mapping();
    test_bad_args_and_returns();
    test_gc_stress();
    test_missing_extension();
    test_manifest_failures();
    test_init_failure_and_explicit_loader();
    test_shutdown_once_per_state();
    test_duplicate_module();
    test_function_count_limit();

    set_env("JADEER_EXTENSION_PATH", "");
    CHECK(SetCurrentDirectoryA(g_orig_cwd) != 0);
    remove_tree(g_base);
    (void)i;
    printf("test_extension: PASS (%d checks)\n", g_checks);
    return 0;
}

#endif /* _WIN32 */
