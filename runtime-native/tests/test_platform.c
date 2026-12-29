/* Self-tests for RN-G: the runtime-native OS/platform port layer.
 *
 * Contract: docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md (frozen round 1).
 * Main-repository suite (RN-G-P-00 smoke + white-box): exercises the RN-G
 * P/N/GC matrices on a temporary directory: file write/read round trips,
 * UTF-8 and raw bytes, limits and error mapping, directory listing, stdio
 * injection, argv/env, clocks, abort classes, GC roots and stress/churn. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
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
#include "../src/runtime_internal.h"
#include "../src/platform.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <direct.h>
#include <process.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#endif

/* ---- Test macro ---- */

static int g_checks = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,      \
                    __LINE__, #cond);                                     \
            exit(1);                                                      \
        }                                                                 \
    } while (0)

#define CHECK_RESULT(expr, expected)                                      \
    do {                                                                  \
        JResult check_r = (expr);                                         \
        ++g_checks;                                                       \
        if (check_r != (expected)) {                                      \
            fprintf(stderr,                                               \
                    "CHECK failed at %s:%d: %s returned %d, expected %d\n", \
                    __FILE__, __LINE__, #expr, (int)check_r,              \
                    (int)(expected));                                     \
            exit(1);                                                      \
        }                                                                 \
    } while (0)

/* ---- White-box assertions for the frozen RN-G layouts ---- */

_Static_assert(JR_ERR_DEADLOCK == 14, "RN-F last code unchanged");
_Static_assert(JR_ERR_NOT_FOUND == 15 && JR_ERR_IO == 16 &&
                   JR_ERR_BAD_ARG == 17,
               "RN-G JResult values appended");
_Static_assert(JV_BIGINT == 13 && JV_BYTECODE_FN == 14,
               "RN-G adds no new JTag value");
_Static_assert(OBJ_BIGINT == 1 && OBJ_BYTECODE_FN == 12 &&
                   OBJ_MODULE == 13 && OBJ_THROWABLE == 14,
               "RN-G adds no new JObjKind value");
_Static_assert(J_PLATFORM_MAX_TEXT_BYTES == 4096,
               "RN-G text key limit");
_Static_assert(J_FS_MAX_FILE_BYTES == ((size_t)1 << 24),
               "RN-G whole-file read cap");
_Static_assert(sizeof(JPlatform) == 40, "JPlatform size on x64");
_Static_assert(offsetof(JPlatform, stdout_fn) == 0 &&
                   offsetof(JPlatform, stdout_ctx) == 8 &&
                   offsetof(JPlatform, stderr_fn) == 16 &&
                   offsetof(JPlatform, stderr_ctx) == 24,
               "JPlatform frozen offsets");
_Static_assert(offsetof(JState, platform) >=
                   offsetof(JState, tasks) + sizeof(JTaskQueue),
               "JPlatform appended at the tail of JState");
_Static_assert(sizeof(JValue) == 16 && sizeof(JTask) == 200 &&
                   sizeof(JTaskQueue) == 32 && sizeof(JVm) == 240,
               "RN-A..RN-F layouts unchanged; JTask 176 -> 200 by async v1");
#if defined(_WIN32)
_Static_assert(JPL_PLATFORM_FAMILY == JPL_PLATFORM_WINDOWS,
               "RN-G validation platform family");
#else
_Static_assert(JPL_PLATFORM_FAMILY == JPL_PLATFORM_POSIX,
               "RN-G POSIX family");
#endif

#if defined(_WIN32)
#define TEST_PATH_SEP "\\"
#else
#define TEST_PATH_SEP "/"
#endif

/* ---- Small helpers ---- */

static void copy_cstr(char* dest, size_t cap, const char* src) {
    size_t n = strlen(src);
    CHECK(n + 1 <= cap);
    memcpy(dest, src, n + 1);
}

static void scribble(char* buf, size_t cap) {
    memset(buf, 'Z', cap);
    buf[cap - 1] = '\0';
}

static void check_jstring(JState* s, JValue v, const char* expect,
                          size_t expect_len) {
    CHECK(v.tag == JV_STRING);
    CHECK(v.as.ptr != NULL);
    CHECK(j_string_len(s, v) == expect_len);
    if (expect_len > 0) {
        CHECK(memcmp(j_string_data(s, v), expect, expect_len) == 0);
    }
}

static bool array_has_name(JState* s, JValue arr, const char* name) {
    size_t n = strlen(name);
    size_t seen = 0;
    size_t len = j_array_len(s, arr);
    for (size_t i = 0; i < len; ++i) {
        JValue v = j_array_get(s, arr, i);
        if (v.tag == JV_STRING && j_string_len(s, v) == n &&
            (n == 0 || memcmp(j_string_data(s, v), name, n) == 0)) {
            seen++;
        }
    }
    return seen == 1;
}

/* ---- Injected sinks ---- */

#define TEST_SINK_MAGIC 0x51A7

typedef struct TestSink {
    int magic;
    char data[1024];
    size_t len;
    int calls;
    int fail_code;
} TestSink;

static void sink_init(TestSink* sink) {
    memset(sink, 0, sizeof(*sink));
    sink->magic = TEST_SINK_MAGIC;
}

static JResult capture_sink(void* ctx, const char* bytes, size_t len) {
    TestSink* sink = (TestSink*)ctx;
    if (sink == NULL || sink->magic != TEST_SINK_MAGIC) {
        return JR_ERR_BAD_ARG; /* proves ctx passed through unchanged */
    }
    sink->calls++;
    if (sink->fail_code != 0) {
        return (JResult)sink->fail_code;
    }
    if (len > sizeof(sink->data) - sink->len) {
        return JR_ERR_RANGE;
    }
    if (len > 0) {
        memcpy(sink->data + sink->len, bytes, len);
    }
    sink->len += len;
    return JR_OK;
}

/* ---- Temporary directory (OS calls belong to the test harness) ---- */

static char g_tmpdir[2048];
#if defined(_WIN32)
static wchar_t g_tmpdir_w[1024];
#endif
static unsigned long g_tmp_seq = 0;
static bool g_tmp_created = false;

static unsigned long test_pid(void) {
#if defined(_WIN32)
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

#if defined(_WIN32)
static char* test_wide_to_utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char* out;
    CHECK(n > 0);
    out = (char*)malloc((size_t)n);
    CHECK(out != NULL);
    CHECK(WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL) == n);
    return out;
}

static wchar_t* test_utf8_to_wide(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t* out;
    CHECK(n > 0);
    out = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    CHECK(out != NULL);
    CHECK(MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n) == n);
    return out;
}
#endif

static void make_tmp_path(char* out, size_t cap, const char* name) {
    int n = snprintf(out, cap, "%s" TEST_PATH_SEP "%s", g_tmpdir, name);
    CHECK(n > 0 && (size_t)n < cap);
}

static void make_tmp_path2(char* out, size_t cap, const char* a,
                           const char* b) {
    int n = snprintf(out, cap, "%s" TEST_PATH_SEP "%s" TEST_PATH_SEP "%s",
                     g_tmpdir, a, b);
    CHECK(n > 0 && (size_t)n < cap);
}

static void os_mkdir(const char* path) {
#if defined(_WIN32)
    wchar_t* w = test_utf8_to_wide(path);
    BOOL ok = CreateDirectoryW(w, NULL);
    DWORD err = ok ? 0 : GetLastError();
    free(w);
    CHECK(ok || err == ERROR_ALREADY_EXISTS);
#else
    if (mkdir(path, 0700) != 0) {
        CHECK(errno == EEXIST);
    }
#endif
}

#if defined(_WIN32)
static void win_remove_tree(const wchar_t* wdir) {
    wchar_t pattern[2048];
    size_t len = wcslen(wdir);
    WIN32_FIND_DATAW fd;
    HANDLE h;
    CHECK(len + 3 < sizeof(pattern) / sizeof(pattern[0]));
    memcpy(pattern, wdir, (len + 1) * sizeof(wchar_t));
    pattern[len] = L'\\';
    pattern[len + 1] = L'*';
    pattern[len + 2] = L'\0';
    h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        wchar_t child[2048];
        size_t cl;
        size_t fl;
        if (wcscmp(fd.cFileName, L".") == 0 ||
            wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        cl = wcslen(wdir);
        fl = wcslen(fd.cFileName);
        CHECK(cl + fl + 2 < sizeof(child) / sizeof(child[0]));
        memcpy(child, wdir, cl * sizeof(wchar_t));
        child[cl] = L'\\';
        memcpy(child + cl + 1, fd.cFileName, (fl + 1) * sizeof(wchar_t));
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            win_remove_tree(child);
            (void)RemoveDirectoryW(child);
        } else {
            (void)SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
            (void)DeleteFileW(child);
        }
    } while (FindNextFileW(h, &fd));
    (void)FindClose(h);
}
#else
static void posix_remove_tree(const char* dir) {
    DIR* d = opendir(dir);
    struct dirent* ent;
    if (d == NULL) {
        return;
    }
    while ((ent = readdir(d)) != NULL) {
        char child[4096];
        struct stat st;
        int n;
        if (strcmp(ent->d_name, ".") == 0 ||
            strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        n = snprintf(child, sizeof(child), "%s/%s", dir, ent->d_name);
        CHECK(n > 0 && (size_t)n < sizeof(child));
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            posix_remove_tree(child);
            (void)rmdir(child);
        } else {
            (void)unlink(child);
        }
    }
    (void)closedir(d);
}
#endif

static void tmp_root_create(void) {
#if defined(_WIN32)
    wchar_t base[600];
    char name8[64];
    wchar_t* namew;
    size_t bl;
    size_t nl;
    DWORD n = GetTempPathW((DWORD)(sizeof(base) / sizeof(base[0])), base);
    int m;
    char* utf8;
    CHECK(n > 0 && n < (DWORD)(sizeof(base) / sizeof(base[0])));
    bl = wcslen(base);
    g_tmp_seq++;
    m = snprintf(name8, sizeof(name8), "jadeer_rng_%lu_%lu", test_pid(),
                 g_tmp_seq);
    CHECK(m > 0 && (size_t)m < sizeof(name8));
    namew = test_utf8_to_wide(name8);
    nl = wcslen(namew);
    CHECK(bl + nl + 1 < sizeof(g_tmpdir_w) / sizeof(g_tmpdir_w[0]));
    memcpy(g_tmpdir_w, base, bl * sizeof(wchar_t));
    memcpy(g_tmpdir_w + bl, namew, (nl + 1) * sizeof(wchar_t));
    free(namew);
    CHECK(CreateDirectoryW(g_tmpdir_w, NULL) != 0);
    utf8 = test_wide_to_utf8(g_tmpdir_w);
    CHECK(strlen(utf8) < sizeof(g_tmpdir));
    copy_cstr(g_tmpdir, sizeof(g_tmpdir), utf8);
    free(utf8);
#else
    const char* base = getenv("TMPDIR");
    int n;
    if (base == NULL || base[0] == '\0') {
        base = "/tmp";
    }
    g_tmp_seq++;
    n = snprintf(g_tmpdir, sizeof(g_tmpdir), "%s/jadeer_rng_%lu_%lu", base,
                 test_pid(), g_tmp_seq);
    CHECK(n > 0 && (size_t)n < sizeof(g_tmpdir));
    CHECK(mkdir(g_tmpdir, 0700) == 0);
#endif
    g_tmp_created = true;
}

static void tmp_root_cleanup(void) {
    if (!g_tmp_created) {
        return;
    }
#if defined(_WIN32)
    win_remove_tree(g_tmpdir_w);
    (void)RemoveDirectoryW(g_tmpdir_w);
#else
    posix_remove_tree(g_tmpdir);
    (void)rmdir(g_tmpdir);
#endif
    g_tmp_created = false;
}

/* ---- OS environment helpers (test-side platform use is permitted) ---- */

static void os_env_set(const char* name, const char* value) {
#if defined(_WIN32)
    wchar_t* wn = test_utf8_to_wide(name);
    wchar_t* wv = test_utf8_to_wide(value);
    BOOL ok = SetEnvironmentVariableW(wn, wv);
    free(wn);
    free(wv);
    CHECK(ok != 0);
#else
    CHECK(setenv(name, value, 1) == 0);
#endif
}

static void os_env_unset(const char* name) {
#if defined(_WIN32)
    wchar_t* wn = test_utf8_to_wide(name);
    (void)SetEnvironmentVariableW(wn, NULL);
    free(wn);
#else
    (void)unsetenv(name);
#endif
}

/* ---- Layout / ABI ---- */

static void test_layout(void) {
    JState* s;
    CHECK(JPL_PLATFORM_FAMILY == jpl_platform());
    s = j_rt_new();
    CHECK(s != NULL);
    CHECK(s->platform.stdout_fn == NULL);
    CHECK(s->platform.stdout_ctx == NULL);
    CHECK(s->platform.stderr_fn == NULL);
    CHECK(s->platform.stderr_ctx == NULL);
    CHECK(j_root_mark(s) == 0);
    j_rt_free(s);
    printf("layout_and_abi: OK\n");
}

/* ---- Files: round trip, UTF-8, raw bytes, exists/is_dir ---- */

static void test_file_roundtrip(void) {
    JState* s = j_rt_new();
    char path[2048];
    char sub[2048];
    char missing[2048];
    char no_parent[2048];
    size_t plen;
    size_t mlen;
    size_t before;
    bool ex = false;
    bool dir = true;
    JValue out;
    JValue out2;
    JValue empty;
    JValue u;
    JValue bin;
    JValue sent;
    JValue sent2;
    JValue sent3;

    CHECK(s != NULL);
    make_tmp_path(path, sizeof(path), "file_basic.bin");
    plen = strlen(path);

    {
        static const char ascii[] = "hello ASCII";
        size_t alen = sizeof(ascii) - 1;
        CHECK_RESULT(j_fs_write_file(s, path, plen, ascii, alen), JR_OK);
        ex = false;
        dir = true;
        CHECK_RESULT(j_fs_exists(s, path, plen, &ex), JR_OK);
        CHECK(ex);
        CHECK_RESULT(j_fs_is_dir(s, path, plen, &dir), JR_OK);
        CHECK(!dir);

        before = j_gc_object_count(s);
        CHECK_RESULT(j_fs_read_string(s, path, plen, &out), JR_OK);
        CHECK(j_gc_object_count(s) == before + 1);
        check_jstring(s, out, ascii, alen);
    }

    /* Overwrite truncates: long write then short write reads the short one. */
    {
        static const char longer[] = "a much longer original content";
        static const char shorter[] = "short";
        CHECK_RESULT(j_fs_write_file(s, path, plen, longer,
                                     sizeof(longer) - 1), JR_OK);
        CHECK_RESULT(j_fs_write_file(s, path, plen, shorter,
                                     sizeof(shorter) - 1), JR_OK);
        CHECK_RESULT(j_fs_read_string(s, path, plen, &out2), JR_OK);
        check_jstring(s, out2, shorter, sizeof(shorter) - 1);
    }

    /* Empty file: NULL bytes allowed iff len == 0. */
    CHECK_RESULT(j_fs_write_file(s, path, plen, NULL, 0), JR_OK);
    CHECK_RESULT(j_fs_read_string(s, path, plen, &empty), JR_OK);
    CHECK(empty.tag == JV_STRING);
    CHECK(j_string_len(s, empty) == 0);

    /* UTF-8 content round trip. */
    {
        static const char utf8_content[] =
            "h\xC3\xA9llo-\xE4\xB8\x96\xE7\x95\x8C-\xF0\x9F\x98\x80";
        CHECK_RESULT(j_fs_write_file(s, path, plen, utf8_content,
                                     sizeof(utf8_content) - 1), JR_OK);
        CHECK_RESULT(j_fs_read_string(s, path, plen, &u), JR_OK);
        check_jstring(s, u, utf8_content, sizeof(utf8_content) - 1);
    }

    /* Raw bytes with embedded NULs: write side is byte-transparent. */
    {
        static const char raw[] = {'a', '\0', 'b', '\0', 'c'};
        CHECK_RESULT(j_fs_write_file(s, path, plen, raw, sizeof(raw)), JR_OK);
        CHECK_RESULT(j_fs_read_string(s, path, plen, &bin), JR_OK);
        check_jstring(s, bin, raw, sizeof(raw));
    }

    /* Keys are explicit-length: a non-NUL-terminated slice of a larger buffer
     * must not be read past path_len. */
    {
        char slice[2200];
        CHECK(plen + 8 < sizeof(slice));
        memcpy(slice, path, plen);
        memcpy(slice + plen, "TRAILING", 8);
        ex = false;
        CHECK_RESULT(j_fs_exists(s, slice, plen, &ex), JR_OK);
        CHECK(ex);
    }

    /* exists/is_dir: missing is JR_OK + false (not NOT_FOUND). */
    char sub_name[64];
    snprintf(sub_name, sizeof(sub_name), "file_subdir_%lu", test_pid());
    make_tmp_path(sub, sizeof(sub), sub_name);
    os_mkdir(sub);
    ex = false;
    CHECK_RESULT(j_fs_exists(s, sub, strlen(sub), &ex), JR_OK);
    CHECK(ex);
    dir = false;
    CHECK_RESULT(j_fs_is_dir(s, sub, strlen(sub), &dir), JR_OK);
    CHECK(dir);

    make_tmp_path(missing, sizeof(missing), "rn_g_definitely_missing_xyz");
    mlen = strlen(missing);
    ex = true;
    dir = true;
    CHECK_RESULT(j_fs_exists(s, missing, mlen, &ex), JR_OK);
    CHECK(!ex);
    CHECK_RESULT(j_fs_is_dir(s, missing, mlen, &dir), JR_OK);
    CHECK(!dir);

    /* Missing parent for write -> NOT_FOUND; zero objects. */
    make_tmp_path(no_parent, sizeof(no_parent),
                  "rn_g_no_such_dir_xyz" TEST_PATH_SEP "child.txt");
    before = j_gc_object_count(s);
    CHECK_RESULT(j_fs_write_file(s, no_parent, strlen(no_parent), "x", 1),
                 JR_ERR_NOT_FOUND);
    CHECK(j_gc_object_count(s) == before);

    /* Write/read a directory -> JR_ERR_IO with zero side effects. */
    before = j_gc_object_count(s);
    CHECK_RESULT(j_fs_write_file(s, sub, strlen(sub), "x", 1), JR_ERR_IO);
    CHECK(j_gc_object_count(s) == before);
    sent = j_value_float(2.5);
    CHECK_RESULT(j_fs_read_string(s, sub, strlen(sub), &sent), JR_ERR_IO);
    CHECK(sent.tag == JV_FLOAT && sent.as.f == 2.5);
    CHECK(j_gc_object_count(s) == before);

    /* Reading a missing file -> NOT_FOUND, *out untouched, zero objects. */
    sent2 = j_value_bool(true);
    CHECK_RESULT(j_fs_read_string(s, missing, mlen, &sent2), JR_ERR_NOT_FOUND);
    CHECK(sent2.tag == JV_BOOL && sent2.as.b == true);
    CHECK(j_gc_object_count(s) == before);

    /* Invalid UTF-8 file content -> INVALID_UTF8, zero side effects. */
    {
        static const char bad_utf8[] = "\xFF\xFE" "a";
        CHECK_RESULT(j_fs_write_file(s, path, plen, bad_utf8,
                                     sizeof(bad_utf8) - 1), JR_OK);
        sent3 = j_value_float(-1.0);
        before = j_gc_object_count(s);
        CHECK_RESULT(j_fs_read_string(s, path, plen, &sent3),
                     JR_ERR_INVALID_UTF8);
        CHECK(sent3.tag == JV_FLOAT && sent3.as.f == -1.0);
        CHECK(j_gc_object_count(s) == before);
    }

    j_rt_free(s);
    printf("file_roundtrip: OK\n");
}

/* ---- File limits (P-05): 16 MiB cap and 4096-byte key boundary ---- */

static void test_file_limits(void) {
    JState* s = j_rt_new();
    char path[2048];
    size_t plen;
    size_t big = J_FS_MAX_FILE_BYTES;
    char* data;
    char* path4096;
    JValue out;
    JValue sent;
    size_t before;
    bool exv;
    JResult rex;
    JResult rread;

    CHECK(s != NULL);
    make_tmp_path(path, sizeof(path), "file_limits.bin");
    plen = strlen(path);

    data = (char*)malloc(big + 1);
    CHECK(data != NULL);
    memset(data, 'a', big + 1);

    /* Exactly the cap succeeds. */
    CHECK_RESULT(j_fs_write_file(s, path, plen, data, big), JR_OK);
    CHECK_RESULT(j_fs_read_string(s, path, plen, &out), JR_OK);
    check_jstring(s, out, data, big);

    /* One byte over -> JR_ERR_RANGE with zero objects and untouched *out. */
    CHECK_RESULT(j_fs_write_file(s, path, plen, data, big + 1), JR_OK);
    before = j_gc_object_count(s);
    sent = j_value_bool(true);
    CHECK_RESULT(j_fs_read_string(s, path, plen, &sent), JR_ERR_RANGE);
    CHECK(sent.tag == JV_BOOL && sent.as.b == true);
    CHECK(j_gc_object_count(s) == before);

    /* A 4096-byte key passes text validation; only an OS-level outcome is
     * allowed (never JR_ERR_BAD_ARG). */
    path4096 = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 2);
    CHECK(path4096 != NULL);
    memset(path4096, 'a', J_PLATFORM_MAX_TEXT_BYTES + 1);

    exv = true;
    rex = j_fs_exists(s, path4096, J_PLATFORM_MAX_TEXT_BYTES, &exv);
    CHECK(rex == JR_OK || rex == JR_ERR_IO);
    if (rex == JR_OK) {
        CHECK(!exv);
    } else {
        CHECK(exv);
    }
    exv = false;
    rex = j_fs_is_dir(s, path4096, J_PLATFORM_MAX_TEXT_BYTES, &exv);
    CHECK(rex == JR_OK || rex == JR_ERR_IO);
    if (rex == JR_OK) {
        CHECK(!exv);
    } else {
        CHECK(!exv);
    }

    before = j_gc_object_count(s);
    sent = j_value_float(3.0);
    rread = j_fs_read_string(s, path4096, J_PLATFORM_MAX_TEXT_BYTES, &sent);
    CHECK(rread == JR_ERR_NOT_FOUND || rread == JR_ERR_IO);
    CHECK(sent.tag == JV_FLOAT && sent.as.f == 3.0);
    CHECK(j_gc_object_count(s) == before);

    {
        JResult rlist;
        JValue out2 = j_value_bool(true);
        rlist = j_fs_list_dir(s, path4096, J_PLATFORM_MAX_TEXT_BYTES, &out2);
        CHECK(rlist == JR_ERR_NOT_FOUND || rlist == JR_ERR_IO);
        CHECK(out2.tag == JV_BOOL && out2.as.b == true);
        CHECK(j_gc_object_count(s) == before);
    }

    /* One byte over the key limit is rejected before any OS call. */
    CHECK_RESULT(j_fs_exists(s, path4096, J_PLATFORM_MAX_TEXT_BYTES + 1, &exv),
                 JR_ERR_BAD_ARG);

    free(path4096);
    free(data);
    j_rt_free(s);
    printf("file_limits: OK\n");
}

/* ---- BAD_ARG matrix (N-05) and embedded-NUL non-truncation ---- */

static void test_bad_args(void) {
    JState* s = j_rt_new();
    char bad_nul[3];
    static char bad_utf8[] = "\xFF" "a";
    char over[J_PLATFORM_MAX_TEXT_BYTES + 2];
    char* bads[4];
    size_t badlens[4];
    char probe[2048];
    char nulprobe[2048];
    size_t base;
    size_t nul_len;

    CHECK(s != NULL);
    bad_nul[0] = 'a';
    bad_nul[1] = '\0';
    bad_nul[2] = 'b';
    memset(over, 'a', sizeof(over));

    bads[0] = (char*)"";
    badlens[0] = 0;
    bads[1] = bad_nul;
    badlens[1] = 3;
    bads[2] = bad_utf8;
    badlens[2] = 2;
    bads[3] = over;
    badlens[3] = J_PLATFORM_MAX_TEXT_BYTES + 1;

    for (size_t k = 0; k < 4; ++k) {
        const char* key = bads[k];
        size_t klen = badlens[k];
        size_t before = j_gc_object_count(s);
        JValue sent = j_value_float(1.25);
        bool flag = true;

        CHECK_RESULT(j_fs_read_string(s, key, klen, &sent), JR_ERR_BAD_ARG);
        CHECK(sent.tag == JV_FLOAT && sent.as.f == 1.25);
        CHECK(j_gc_object_count(s) == before);

        CHECK_RESULT(j_fs_write_file(s, key, klen, "x", 1), JR_ERR_BAD_ARG);
        CHECK(j_gc_object_count(s) == before);

        flag = true;
        CHECK_RESULT(j_fs_exists(s, key, klen, &flag), JR_ERR_BAD_ARG);
        CHECK(flag == true);
        CHECK_RESULT(j_fs_is_dir(s, key, klen, &flag), JR_ERR_BAD_ARG);
        CHECK(flag == true);

        sent = j_value_float(1.5);
        CHECK_RESULT(j_fs_list_dir(s, key, klen, &sent), JR_ERR_BAD_ARG);
        CHECK(sent.tag == JV_FLOAT && sent.as.f == 1.5);
        CHECK(j_gc_object_count(s) == before);
    }

    /* Embedded NUL must not truncate the key to a real path prefix. */
    base = strlen(g_tmpdir);
    CHECK(base + 5 < sizeof(nulprobe));
    memcpy(nulprobe, g_tmpdir, base);
    nulprobe[base] = TEST_PATH_SEP[0];
    nulprobe[base + 1] = 'a';
    nulprobe[base + 2] = '\0';
    nulprobe[base + 3] = 'b';
    nulprobe[base + 4] = '\0';
    nul_len = base + 4;
    CHECK_RESULT(j_fs_write_file(s, nulprobe, nul_len, "x", 1),
                 JR_ERR_BAD_ARG);
    CHECK(base + 3 < sizeof(probe));
    memcpy(probe, g_tmpdir, base);
    probe[base] = TEST_PATH_SEP[0];
    probe[base + 1] = 'a';
    probe[base + 2] = '\0';
    {
        bool ex = true;
        CHECK_RESULT(j_fs_exists(s, probe, strlen(probe), &ex), JR_OK);
        CHECK(!ex);
    }

    /* Environment name: the same four classes plus '='. */
    {
        char over_name[J_PLATFORM_MAX_TEXT_BYTES + 2];
        char bad_name_nul[3];
        static char bad_name_utf8[] = "\xFF" "E";
        char* names[6];
        size_t namelens[6];
        memset(over_name, 'E', sizeof(over_name));
        bad_name_nul[0] = 'A';
        bad_name_nul[1] = '\0';
        bad_name_nul[2] = 'B';
        names[0] = (char*)"";
        namelens[0] = 0;
        names[1] = bad_name_nul;
        namelens[1] = 3;
        names[2] = bad_name_utf8;
        namelens[2] = 2;
        names[3] = over_name;
        namelens[3] = J_PLATFORM_MAX_TEXT_BYTES + 1;
        names[4] = (char*)"A=B";
        namelens[4] = 3;
        names[5] = (char*)"=A";
        namelens[5] = 2;
        for (size_t k = 0; k < 6; ++k) {
            size_t before = j_gc_object_count(s);
            JValue sent = j_value_float(6.5);
            CHECK_RESULT(j_process_env(s, names[k], namelens[k], &sent),
                         JR_ERR_BAD_ARG);
            CHECK(sent.tag == JV_FLOAT && sent.as.f == 6.5);
            CHECK(j_gc_object_count(s) == before);
        }
    }

    j_rt_free(s);
    printf("bad_arg_matrix: OK\n");
}

/* ---- Directory listing ---- */

static const char g_utf8_name[] =
    "caf\xC3\xA9_\xE6\x97\xA5\xE6\x9C\xAC_\xF0\x9F\x98\x80.txt";

static void test_directory(void) {
    JState* s = j_rt_new();
    char listdir[2048];
    char emptydir[2048];
    char sub[2048];
    char p[2048];
    char p2[2048];
    size_t before;
    size_t mark;
    size_t buflen;
    JValue arr;
    JValue arr2;
    JValue arr3;
    JValue sent;

    CHECK(s != NULL);
    make_tmp_path(listdir, sizeof(listdir), "listdir");
    make_tmp_path(emptydir, sizeof(emptydir), "emptydir");
    os_mkdir(listdir);
    os_mkdir(emptydir);
    make_tmp_path2(sub, sizeof(sub), "listdir", "sub");
    os_mkdir(sub);

    make_tmp_path2(p, sizeof(p), "listdir", "alpha.txt");
    CHECK_RESULT(j_fs_write_file(s, p, strlen(p), "a", 1), JR_OK);
    make_tmp_path2(p, sizeof(p), "listdir", "beta.txt");
    CHECK_RESULT(j_fs_write_file(s, p, strlen(p), "b", 1), JR_OK);
    make_tmp_path2(p, sizeof(p), "listdir", g_utf8_name);
    CHECK_RESULT(j_fs_write_file(s, p, strlen(p), "u", 1), JR_OK);
    make_tmp_path2(p2, sizeof(p2), "listdir" TEST_PATH_SEP "sub",
                   "nested.txt");
    CHECK_RESULT(j_fs_write_file(s, p2, strlen(p2), "n", 1), JR_OK);

    mark = j_root_mark(s);
    buflen = s->buffer_len;
    before = j_gc_object_count(s);

    /* Empty directory -> empty Array. */
    CHECK_RESULT(j_fs_list_dir(s, emptydir, strlen(emptydir), &arr), JR_OK);
    CHECK(arr.tag == JV_ARRAY);
    CHECK(j_array_len(s, arr) == 0);
    CHECK(j_gc_object_count(s) == before + 1);
    CHECK(j_root_mark(s) == mark);
    CHECK(s->buffer_len == buflen);

    /* Exact member set: ASCII names, UTF-8 name, a subdirectory. */
    CHECK_RESULT(j_fs_list_dir(s, listdir, strlen(listdir), &arr2), JR_OK);
    CHECK(arr2.tag == JV_ARRAY);
    CHECK(j_array_len(s, arr2) == 4);
    CHECK(j_gc_object_count(s) == before + 1 + 5);
    CHECK(j_root_mark(s) == mark);
    CHECK(s->buffer_len == buflen);
    CHECK(array_has_name(s, arr2, "alpha.txt"));
    CHECK(array_has_name(s, arr2, "beta.txt"));
    CHECK(array_has_name(s, arr2, "sub"));
    CHECK(array_has_name(s, arr2, g_utf8_name));
    CHECK(!array_has_name(s, arr2, "."));
    CHECK(!array_has_name(s, arr2, ".."));
    for (size_t i = 0; i < j_array_len(s, arr2); ++i) {
        JValue item = j_array_get(s, arr2, i);
        const char* data;
        size_t n;
        CHECK(item.tag == JV_STRING);
        data = j_string_data(s, item);
        n = j_string_len(s, item);
        CHECK(n > 0);
        for (size_t j = 0; j < n; ++j) {
            CHECK(data[j] != '/' && data[j] != '\\');
        }
    }

    /* Order is OS-defined but stable across adjacent calls on NTFS/Windows. */
    CHECK_RESULT(j_fs_list_dir(s, listdir, strlen(listdir), &arr3), JR_OK);
    CHECK(j_array_len(s, arr3) == 4);
#if defined(_WIN32)
    for (size_t i = 0; i < 4; ++i) {
        JValue x = j_array_get(s, arr2, i);
        JValue y = j_array_get(s, arr3, i);
        CHECK(j_string_len(s, x) == j_string_len(s, y));
        CHECK(memcmp(j_string_data(s, x), j_string_data(s, y),
                     j_string_len(s, x)) == 0);
    }
#endif

    /* list missing -> NOT_FOUND; list a regular file -> NOT_FOUND. */
    make_tmp_path(p, sizeof(p), "rn_g_missing_listdir_xyz");
    sent = j_value_float(7.25);
    before = j_gc_object_count(s);
    CHECK_RESULT(j_fs_list_dir(s, p, strlen(p), &sent), JR_ERR_NOT_FOUND);
    CHECK(sent.tag == JV_FLOAT && sent.as.f == 7.25);
    CHECK(j_gc_object_count(s) == before);

    make_tmp_path2(p, sizeof(p), "listdir", "alpha.txt");
    sent = j_value_bool(true);
    CHECK_RESULT(j_fs_list_dir(s, p, strlen(p), &sent), JR_ERR_NOT_FOUND);
    CHECK(sent.tag == JV_BOOL && sent.as.b == true);
    CHECK(j_gc_object_count(s) == before);
    CHECK(j_root_mark(s) == mark);

#if !defined(_WIN32)
    /* POSIX-only: an invalid UTF-8 entry name fails the whole call. */
    {
        char baddir[2048];
        char badpath[2048];
        int fd;
        int n;
        JValue badsent;
        make_tmp_path(baddir, sizeof(baddir), "badlistdir");
        os_mkdir(baddir);
        n = snprintf(badpath, sizeof(badpath), "%s/bad_\xFF", baddir);
        CHECK(n > 0 && (size_t)n < sizeof(badpath));
        fd = open(badpath, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        CHECK(fd >= 0);
        (void)close(fd);
        badsent = j_value_float(8.5);
        before = j_gc_object_count(s);
        CHECK_RESULT(j_fs_list_dir(s, baddir, strlen(baddir), &badsent),
                     JR_ERR_INVALID_UTF8);
        CHECK(badsent.tag == JV_FLOAT && badsent.as.f == 8.5);
        CHECK(j_gc_object_count(s) == before);
    }
#endif

    j_rt_free(s);
    printf("directory_listing: OK\n");
}

/* ---- stdio sinks ---- */

static void test_stdio(void) {
    JState* s = j_rt_new();
    TestSink out_sink;
    TestSink err_sink;
    TestSink sink_b;
    size_t before;
    static const char nulseg[3] = {'x', '\0', 'y'};

    CHECK(s != NULL);
    before = j_gc_object_count(s);

    /* Default sinks: write/flush JR_OK and never allocate. */
    CHECK_RESULT(j_io_write_stdout(s, "P", 1), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, "E", 1), JR_OK);
    CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
    CHECK_RESULT(j_io_flush_stderr(s), JR_OK);
    CHECK(j_gc_object_count(s) == before);

    sink_init(&out_sink);
    sink_init(&err_sink);
    sink_init(&sink_b);
    j_io_set_stdout_sink(s, capture_sink, &out_sink);
    j_io_set_stderr_sink(s, capture_sink, &err_sink);
    CHECK(s->platform.stdout_fn == capture_sink);
    CHECK(s->platform.stdout_ctx == &out_sink);
    CHECK(s->platform.stderr_fn == capture_sink);
    CHECK(s->platform.stderr_ctx == &err_sink);

    /* Zero-length writes never call a sink. */
    CHECK_RESULT(j_io_write_stdout(s, NULL, 0), JR_OK);
    CHECK_RESULT(j_io_write_stdout(s, "ignored", 0), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, NULL, 0), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, "ignored", 0), JR_OK);
    CHECK(out_sink.calls == 0 && err_sink.calls == 0);

    /* Multiple writes concatenate in call order; raw bytes incl. NUL. */
    CHECK_RESULT(j_io_write_stdout(s, "ab", 2), JR_OK);
    CHECK_RESULT(j_io_write_stdout(s, "c", 1), JR_OK);
    CHECK_RESULT(j_io_write_stdout(s, nulseg, 3), JR_OK);
    CHECK(out_sink.calls == 3);
    CHECK(out_sink.len == 6);
    CHECK(memcmp(out_sink.data, "abcx\0y", 6) == 0);
    CHECK(err_sink.calls == 0);

    /* stderr is an independent sink. */
    CHECK_RESULT(j_io_write_stderr(s, "err", 3), JR_OK);
    CHECK(err_sink.calls == 1 && err_sink.len == 3);
    CHECK(memcmp(err_sink.data, "err", 3) == 0);
    CHECK(out_sink.len == 6);

    /* Injected flush is a no-op: JR_OK and no sink call. */
    CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
    CHECK_RESULT(j_io_flush_stderr(s), JR_OK);
    CHECK(out_sink.calls == 3 && err_sink.calls == 1);

    /* Sink return codes are propagated verbatim. */
    out_sink.fail_code = (int)JR_ERR_IO;
    CHECK_RESULT(j_io_write_stdout(s, "z", 1), JR_ERR_IO);
    out_sink.fail_code = (int)JR_ERR_RANGE;
    CHECK_RESULT(j_io_write_stdout(s, "z", 1), JR_ERR_RANGE);
    out_sink.fail_code = 0;

    /* Rebinding takes effect immediately. */
    j_io_set_stdout_sink(s, capture_sink, &sink_b);
    CHECK(s->platform.stdout_ctx == &sink_b);
    CHECK_RESULT(j_io_write_stdout(s, "B", 1), JR_OK);
    CHECK(sink_b.calls == 1 && sink_b.len == 1 && sink_b.data[0] == 'B');
    CHECK(out_sink.len == 6);

    /* Restoring default clears fn and ctx (even a non-NULL ctx). */
    j_io_set_stdout_sink(s, NULL, &out_sink);
    CHECK(s->platform.stdout_fn == NULL);
    CHECK(s->platform.stdout_ctx == NULL);
    j_io_set_stderr_sink(s, NULL, &err_sink);
    CHECK(s->platform.stderr_fn == NULL);
    CHECK(s->platform.stderr_ctx == NULL);
    CHECK_RESULT(j_io_write_stdout(s, "D", 1), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, "F", 1), JR_OK);
    CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
    CHECK_RESULT(j_io_flush_stderr(s), JR_OK);
    CHECK(j_gc_object_count(s) == before);

    j_rt_free(s);
    printf("stdio_sinks: OK\n");
}

/* ---- Process: argv registry and environment ---- */

static char g_env_utf8_name[64];
static char g_env_empty_name[64];
static char g_env_missing_name[64];
static char g_env_bad_name[64];
static const char g_utf8_arg[] = "caf\xC3\xA9-\xF0\x9F\x98\x80";

static void test_process(void) {
    JState* s = j_rt_new();
    char host0[32];
    char host1[32];
    char host2[64];
    const char* av[3];
    char* longname;
    size_t before;
    unsigned long pid = test_pid();
    int n;
    JValue a1;
    JValue a2;
    JValue args;
    JValue second;
    JValue third;
    JValue ev;
    static char bad_arg[] = "ok\xFF";

    CHECK(s != NULL);

    n = snprintf(g_env_utf8_name, sizeof(g_env_utf8_name),
                 "JADEER_RNG_U8_%lu", pid);
    CHECK(n > 0 && (size_t)n < sizeof(g_env_utf8_name));
    n = snprintf(g_env_empty_name, sizeof(g_env_empty_name),
                 "JADEER_RNG_EMPTY_%lu", pid);
    CHECK(n > 0 && (size_t)n < sizeof(g_env_empty_name));
    n = snprintf(g_env_missing_name, sizeof(g_env_missing_name),
                 "JADEER_RNG_MISSING_%lu", pid);
    CHECK(n > 0 && (size_t)n < sizeof(g_env_missing_name));
    n = snprintf(g_env_bad_name, sizeof(g_env_bad_name),
                 "JADEER_RNG_BAD_%lu", pid);
    CHECK(n > 0 && (size_t)n < sizeof(g_env_bad_name));

    /* ---- argv before registration: fresh empty Array each call ---- */
    before = j_gc_object_count(s);
    a1 = j_process_args(s);
    CHECK(a1.tag == JV_ARRAY);
    CHECK(j_array_len(s, a1) == 0);
    CHECK(j_gc_object_count(s) == before + 1);
    a2 = j_process_args(s);
    CHECK(a2.tag == JV_ARRAY);
    CHECK(j_array_len(s, a2) == 0);
    CHECK(a2.as.ptr != a1.as.ptr);
    CHECK(j_gc_object_count(s) == before + 2);

    /* Invalid entry -> INVALID_UTF8, zero side effects, and the single
     * registration opportunity is not consumed. */
    {
        const char* bad_argv[2];
        bad_argv[0] = "ok";
        bad_argv[1] = bad_arg;
        before = j_gc_object_count(s);
        CHECK_RESULT(j_process_set_args(2, bad_argv), JR_ERR_INVALID_UTF8);
        CHECK(j_gc_object_count(s) == before);
        ev = j_process_args(s);
        CHECK(ev.tag == JV_ARRAY && j_array_len(s, ev) == 0);
    }

    /* Successful registration deep-copies the host buffers. */
    copy_cstr(host0, sizeof(host0), "prog");
    copy_cstr(host1, sizeof(host1), "arg-one");
    copy_cstr(host2, sizeof(host2), g_utf8_arg);
    av[0] = host0;
    av[1] = host1;
    av[2] = host2;
    CHECK_RESULT(j_process_set_args(3, av), JR_OK);
    scribble(host0, sizeof(host0));
    scribble(host1, sizeof(host1));
    scribble(host2, sizeof(host2));

    args = j_process_args(s);
    CHECK(args.tag == JV_ARRAY);
    CHECK(j_array_len(s, args) == 3);
    check_jstring(s, j_array_get(s, args, 0), "prog", 4);
    check_jstring(s, j_array_get(s, args, 1), "arg-one", 7);
    check_jstring(s, j_array_get(s, args, 2), g_utf8_arg,
                  sizeof(g_utf8_arg) - 1);

    /* Every call returns a new Array; mutating one does not affect later
     * calls (deep-copy semantics extend to the returned array). */
    second = j_process_args(s);
    CHECK(second.tag == JV_ARRAY);
    CHECK(second.as.ptr != args.as.ptr);
    j_array_push(s, args, j_value_null());
    CHECK(j_array_len(s, args) == 4);
    third = j_process_args(s);
    CHECK(j_array_len(s, third) == 3);
    check_jstring(s, j_array_get(s, third, 2), g_utf8_arg,
                  sizeof(g_utf8_arg) - 1);

    /* ---- environment ---- */
    os_env_set(g_env_utf8_name, g_utf8_arg);
    CHECK_RESULT(j_process_env(s, g_env_utf8_name,
                               strlen(g_env_utf8_name), &ev), JR_OK);
    check_jstring(s, ev, g_utf8_arg, sizeof(g_utf8_arg) - 1);

    os_env_set(g_env_empty_name, "");
    ev = j_value_null();
    CHECK_RESULT(j_process_env(s, g_env_empty_name,
                               strlen(g_env_empty_name), &ev), JR_OK);
    CHECK(ev.tag == JV_STRING);
    CHECK(j_string_len(s, ev) == 0);

    ev = j_value_bool(true);
    before = j_gc_object_count(s);
    CHECK_RESULT(j_process_env(s, g_env_missing_name,
                               strlen(g_env_missing_name), &ev), JR_OK);
    CHECK(ev.tag == JV_NULL);
    CHECK(j_gc_object_count(s) == before);

    /* Env values with invalid UTF-8 -> INVALID_UTF8, zero side effects. */
#if defined(_WIN32)
    {
        wchar_t* wn = test_utf8_to_wide(g_env_bad_name);
        wchar_t badw[2];
        badw[0] = (wchar_t)0xD800;
        badw[1] = L'\0';
        CHECK(SetEnvironmentVariableW(wn, badw) != 0);
        free(wn);
    }
#else
    os_env_set(g_env_bad_name, "\xFF\xFE");
#endif
    {
        JValue badout = j_value_bool(true);
        before = j_gc_object_count(s);
        CHECK_RESULT(j_process_env(s, g_env_bad_name,
                                   strlen(g_env_bad_name), &badout),
                     JR_ERR_INVALID_UTF8);
        CHECK(badout.tag == JV_BOOL && badout.as.b == true);
        CHECK(j_gc_object_count(s) == before);
    }

    /* A 4096-byte env name passes text validation; 4097 -> BAD_ARG. */
    longname = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 2);
    CHECK(longname != NULL);
    memset(longname, 'J', J_PLATFORM_MAX_TEXT_BYTES + 1);
    ev = j_value_bool(true);
    CHECK_RESULT(j_process_env(s, longname, J_PLATFORM_MAX_TEXT_BYTES, &ev),
                 JR_OK);
    CHECK(ev.tag == JV_NULL);
    ev = j_value_bool(true);
    CHECK_RESULT(j_process_env(s, longname,
                               J_PLATFORM_MAX_TEXT_BYTES + 1, &ev),
                 JR_ERR_BAD_ARG);
    CHECK(ev.tag == JV_BOOL && ev.as.b == true);
    free(longname);

    j_rt_free(s);
    printf("process_args_env: OK\n");
}

/* ---- Clocks ---- */

static void test_time(void) {
    uint64_t prev = j_time_monotonic_ms();
    int64_t wall = j_time_unix_ms();
    for (int i = 0; i < 16; ++i) {
        uint64_t now = j_time_monotonic_ms();
        CHECK(now >= prev);
        prev = now;
    }
    CHECK(wall >= 1767225600000LL); /* 2026-01-01 UTC */
    CHECK(wall <= 4102444800000LL); /* 2100-01-01 UTC */
    printf("time_properties: OK\n");
}

/* ---- Relative paths follow the OS process CWD (P-06) ---- */

static void test_relative_cwd(void) {
    JState* s = j_rt_new();
    char dir_a[2048];
    char dir_b[2048];
    char file_a[2048];
    char file_b[2048];
    static const char relname[] = "rn_g_relative_probe.txt";
    static const char text_a[] = "from-cwd-a";
    static const char text_b[] = "from-cwd-b";
    JValue v;

    CHECK(s != NULL);
    make_tmp_path(dir_a, sizeof(dir_a), "cwd_a");
    make_tmp_path(dir_b, sizeof(dir_b), "cwd_b");
    os_mkdir(dir_a);
    os_mkdir(dir_b);
    make_tmp_path2(file_a, sizeof(file_a), "cwd_a", relname);
    make_tmp_path2(file_b, sizeof(file_b), "cwd_b", relname);

#if defined(_WIN32)
    {
        wchar_t saved[2048];
        wchar_t* w;
        DWORD n = GetCurrentDirectoryW(
            (DWORD)(sizeof(saved) / sizeof(saved[0])), saved);
        CHECK(n > 0 && n < (DWORD)(sizeof(saved) / sizeof(saved[0])));
        w = test_utf8_to_wide(dir_a);
        CHECK(SetCurrentDirectoryW(w) != 0);
        free(w);
        CHECK_RESULT(j_fs_write_file(s, relname, sizeof(relname) - 1,
                                     text_a, sizeof(text_a) - 1), JR_OK);
        CHECK_RESULT(j_fs_read_string(s, relname, sizeof(relname) - 1, &v),
                     JR_OK);
        check_jstring(s, v, text_a, sizeof(text_a) - 1);
        w = test_utf8_to_wide(dir_b);
        CHECK(SetCurrentDirectoryW(w) != 0);
        free(w);
        CHECK_RESULT(j_fs_write_file(s, relname, sizeof(relname) - 1,
                                     text_b, sizeof(text_b) - 1), JR_OK);
        v = j_value_null();
        CHECK_RESULT(j_fs_read_string(s, relname, sizeof(relname) - 1, &v),
                     JR_OK);
        check_jstring(s, v, text_b, sizeof(text_b) - 1);
        CHECK(SetCurrentDirectoryW(saved) != 0);
    }
#else
    {
        char saved[4096];
        CHECK(getcwd(saved, sizeof(saved)) != NULL);
        CHECK(chdir(dir_a) == 0);
        CHECK_RESULT(j_fs_write_file(s, relname, sizeof(relname) - 1,
                                     text_a, sizeof(text_a) - 1), JR_OK);
        CHECK_RESULT(j_fs_read_string(s, relname, sizeof(relname) - 1, &v),
                     JR_OK);
        check_jstring(s, v, text_a, sizeof(text_a) - 1);
        CHECK(chdir(dir_b) == 0);
        CHECK_RESULT(j_fs_write_file(s, relname, sizeof(relname) - 1,
                                     text_b, sizeof(text_b) - 1), JR_OK);
        v = j_value_null();
        CHECK_RESULT(j_fs_read_string(s, relname, sizeof(relname) - 1, &v),
                     JR_OK);
        check_jstring(s, v, text_b, sizeof(text_b) - 1);
        CHECK(chdir(saved) == 0);
    }
#endif

    /* The same relative name resolved to a distinct file in each directory. */
    CHECK_RESULT(j_fs_read_string(s, file_a, strlen(file_a), &v), JR_OK);
    check_jstring(s, v, text_a, sizeof(text_a) - 1);
    CHECK_RESULT(j_fs_read_string(s, file_b, strlen(file_b), &v), JR_OK);
    check_jstring(s, v, text_b, sizeof(text_b) - 1);

    j_rt_free(s);
    printf("relative_cwd: OK\n");
}

/* ---- Error mapping and the VM last-error boundary (N-06/07/08) ---- */

static void test_error_mapping(void) {
    JState* s = j_rt_new();
    char path[2048];
    size_t plen;
    size_t before;
    JValue sent;
    TestSink cap;

    CHECK(s != NULL);

    /* Write to an existing read-only file -> JR_ERR_IO. */
    make_tmp_path(path, sizeof(path), "readonly.txt");
    plen = strlen(path);
    CHECK_RESULT(j_fs_write_file(s, path, plen, "ro", 2), JR_OK);
#if defined(_WIN32)
    {
        wchar_t* wp = test_utf8_to_wide(path);
        CHECK(SetFileAttributesW(wp, FILE_ATTRIBUTE_READONLY) != 0);
        before = j_gc_object_count(s);
        CHECK_RESULT(j_fs_write_file(s, path, plen, "x", 1), JR_ERR_IO);
        CHECK(j_gc_object_count(s) == before);
        /* Metadata queries still work on the read-only file. */
        {
            bool ex = false;
            bool dir = true;
            CHECK_RESULT(j_fs_exists(s, path, plen, &ex), JR_OK);
            CHECK(ex);
            CHECK_RESULT(j_fs_is_dir(s, path, plen, &dir), JR_OK);
            CHECK(!dir);
        }
        CHECK(SetFileAttributesW(wp, FILE_ATTRIBUTE_NORMAL) != 0);
        free(wp);
    }
#else
    if (geteuid() != 0) {
        CHECK(chmod(path, 0444) == 0);
        before = j_gc_object_count(s);
        CHECK_RESULT(j_fs_write_file(s, path, plen, "x", 1), JR_ERR_IO);
        CHECK(j_gc_object_count(s) == before);
        CHECK(chmod(path, 0644) == 0);
    }
#endif

    /* Existing-sink / argv registry state must survive recoverable errors. */
    sink_init(&cap);
    j_io_set_stdout_sink(s, capture_sink, &cap);
    sent = j_value_float(9.5);
    CHECK_RESULT(j_fs_read_string(s, path, 0, &sent), JR_ERR_BAD_ARG);
    CHECK(sent.tag == JV_FLOAT && sent.as.f == 9.5);
    CHECK(s->platform.stdout_fn == capture_sink);
    CHECK(s->platform.stdout_ctx == &cap);
    {
        JValue args = j_process_args(s);
        CHECK(args.tag == JV_ARRAY && j_array_len(s, args) == 3);
        check_jstring(s, j_array_get(s, args, 0), "prog", 4);
    }
    j_io_set_stdout_sink(s, NULL, NULL);

    /* Platform calls never write the VM's last-error diagnostics. */
    {
        static const char vm_name[] = "rn_g_spin";
        uint32_t code[1];
        JValue name;
        JValue fn;
        JValue dummy;
        JVmErrorInfo e1;
        JVmErrorInfo e2;
        size_t mark;

        CHECK_RESULT(j_string_new(s, vm_name, sizeof(vm_name) - 1, &name),
                     JR_OK);
        code[0] = j_vm_encode_op(JO_JUMP, 0);
        CHECK_RESULT(j_vm_function_new(s, name, 0, 0, NULL, 0, code, 1, &fn),
                     JR_OK);
        mark = j_root_mark(s);
        j_root_push(s, &fn);
        j_vm_set_limits(s, 8, 0, 0);
        CHECK_RESULT(j_vm_run(s, fn, NULL, 0, &dummy), JR_ERR_STEP_LIMIT);
        j_vm_last_error(s, &e1);
        CHECK(e1.code == JR_ERR_STEP_LIMIT);
        CHECK(e1.fn.tag == JV_BYTECODE_FN && e1.fn.as.ptr == fn.as.ptr);

        /* Success and failure platform calls of every family. */
        CHECK_RESULT(j_fs_write_file(s, path, plen, "ok", 2), JR_OK);
        sent = j_value_float(0.0);
        CHECK_RESULT(j_fs_read_string(s, path, plen, &sent), JR_OK);
        check_jstring(s, sent, "ok", 2);
        {
            JValue arr;
            CHECK_RESULT(j_fs_list_dir(s, g_tmpdir, strlen(g_tmpdir), &arr),
                         JR_OK);
            CHECK(arr.tag == JV_ARRAY);
        }
        {
            bool flag = true;
            CHECK_RESULT(j_fs_exists(s, path, plen, &flag), JR_OK);
            CHECK(flag);
            CHECK_RESULT(j_fs_is_dir(s, path, plen, &flag), JR_OK);
            CHECK(!flag);
        }
        {
            JValue ev;
            CHECK_RESULT(j_process_env(s, g_env_utf8_name,
                                       strlen(g_env_utf8_name), &ev), JR_OK);
            check_jstring(s, ev, g_utf8_arg, sizeof(g_utf8_arg) - 1);
        }
        CHECK_RESULT(j_io_write_stdout(s, NULL, 0), JR_OK);
        CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
        (void)j_time_monotonic_ms();
        (void)j_time_unix_ms();
        CHECK(j_gc_object_count(s) > 0);
        /* Recoverable failures: bad key, missing file, bad UTF-8 content. */
        sent = j_value_bool(true);
        CHECK_RESULT(j_fs_read_string(s, "bad\0x", 5, &sent), JR_ERR_BAD_ARG);
        CHECK(sent.tag == JV_BOOL);
        make_tmp_path(path, sizeof(path), "rn_g_vm_missing.txt");
        plen = strlen(path);
        CHECK_RESULT(j_fs_read_string(s, path, plen, &sent), JR_ERR_NOT_FOUND);
        CHECK(sent.tag == JV_BOOL);

        j_vm_last_error(s, &e2);
        CHECK(e2.code == e1.code);
        CHECK(e2.fn.tag == e1.fn.tag);
        CHECK(e2.fn.as.ptr == e1.fn.as.ptr);
        CHECK(e2.ip == e1.ip);
        CHECK(e2.line == e1.line);
        j_root_restore(s, mark);
    }

    j_rt_free(s);
    printf("error_mapping_last_error: OK\n");
}

/* ---- Abort-class boundary checks (child processes) ---- */

static bool self_aborts(const char* argv0, const char* mode) {
#if defined(_WIN32)
    char exe[1024];
    const char* use = argv0;
    intptr_t rc;
    if (_fullpath(exe, argv0, sizeof(exe)) != NULL) {
        use = exe;
    }
    rc = _spawnl(_P_WAIT, use, use, mode, (char*)NULL);
    return rc != 0 && rc != 1;
#else
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        execl(argv0, argv0, mode, (char*)NULL);
        _exit(127);
    }
    {
        int status = 0;
        if (waitpid(pid, &status, 0) < 0) return false;
        return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
    }
#endif
}

static bool self_succeeds(const char* argv0, const char* mode) {
#if defined(_WIN32)
    char exe[1024];
    const char* use = argv0;
    intptr_t rc;
    if (_fullpath(exe, argv0, sizeof(exe)) != NULL) {
        use = exe;
    }
    rc = _spawnl(_P_WAIT, use, use, mode, (char*)NULL);
    return rc == 0;
#else
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        execl(argv0, argv0, mode, (char*)NULL);
        _exit(127);
    }
    {
        int status = 0;
        if (waitpid(pid, &status, 0) < 0) return false;
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
#endif
}

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    if (strcmp(mode, "stdout-null-state") == 0) {
        (void)j_io_write_stdout(NULL, "x", 1);
    } else if (strcmp(mode, "stderr-null-state") == 0) {
        (void)j_io_write_stderr(NULL, "x", 1);
    } else if (strcmp(mode, "flush-null-state") == 0) {
        (void)j_io_flush_stdout(NULL);
    } else if (strcmp(mode, "stdout-null-bytes") == 0) {
        (void)j_io_write_stdout(s, NULL, 1);
    } else if (strcmp(mode, "stderr-null-bytes") == 0) {
        (void)j_io_write_stderr(s, NULL, 1);
    } else if (strcmp(mode, "fs-write-null-bytes") == 0) {
        (void)j_fs_write_file(s, "p", 1, NULL, 1);
    } else if (strcmp(mode, "read-out-null") == 0) {
        (void)j_fs_read_string(s, "p", 1, NULL);
    } else if (strcmp(mode, "exists-out-null") == 0) {
        (void)j_fs_exists(s, "p", 1, NULL);
    } else if (strcmp(mode, "isdir-out-null") == 0) {
        (void)j_fs_is_dir(s, "p", 1, NULL);
    } else if (strcmp(mode, "list-out-null") == 0) {
        (void)j_fs_list_dir(s, "p", 1, NULL);
    } else if (strcmp(mode, "env-out-null") == 0) {
        (void)j_process_env(s, "p", 1, NULL);
    } else if (strcmp(mode, "set-args-twice") == 0) {
        const char* av[1];
        av[0] = "x";
        CHECK(j_process_set_args(1, av) == JR_OK);
        (void)j_process_set_args(1, av);
    } else if (strcmp(mode, "set-args-negative") == 0) {
        (void)j_process_set_args(-1, NULL);
    } else if (strcmp(mode, "sink-null-state") == 0) {
        j_io_set_stdout_sink(NULL, NULL, NULL);
    } else if (strcmp(mode, "args-null-state") == 0) {
        (void)j_process_args(NULL);
    } else if (strcmp(mode, "read-null-state") == 0) {
        JValue out = j_value_null();
        (void)j_fs_read_string(NULL, "p", 1, &out);
    } else if (strcmp(mode, "args-empty-ok") == 0) {
        JValue a;
        CHECK(j_process_set_args(0, NULL) == JR_OK);
        a = j_process_args(s);
        CHECK(a.tag == JV_ARRAY);
        CHECK(j_array_len(s, a) == 0);
        j_rt_free(s);
        exit(0);
    }
    j_rt_free(s);
    exit(0);
}

static void test_abort_cases(const char* argv0) {
    static const char* const modes[] = {
        "stdout-null-state",  "stderr-null-state", "flush-null-state",
        "stdout-null-bytes",  "stderr-null-bytes", "fs-write-null-bytes",
        "read-out-null",      "exists-out-null",   "isdir-out-null",
        "list-out-null",      "env-out-null",      "set-args-twice",
        "set-args-negative",  "sink-null-state",   "args-null-state",
        "read-null-state"};
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
        if (!self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for mode '%s'\n", modes[i]);
            CHECK(false);
        }
    }
    CHECK(self_succeeds(argv0, "args-empty-ok"));
    printf("abort_classes: OK\n");
}

/* ---- GC: read_string under stress (P-GC1) ---- */

static void test_gc_read_stress(void) {
    JState* s = j_rt_new();
    char path[2048];
    size_t plen;
    static const char payload[] = "stress-payload-\xE4\xB8\x96\xE7\x95\x8C";
    JValue out;
    size_t mark;

    CHECK(s != NULL);
    j_gc_set_stress(s, true);
    make_tmp_path(path, sizeof(path), "gc_read.txt");
    plen = strlen(path);
    CHECK_RESULT(j_fs_write_file(s, path, plen, payload,
                                 sizeof(payload) - 1), JR_OK);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    CHECK_RESULT(j_fs_read_string(s, path, plen, &out), JR_OK);
    CHECK(j_gc_object_count(s) == 1);
    mark = j_root_mark(s);
    j_root_push(s, &out);
    for (int i = 0; i < 4; ++i) {
        JValue tmp;
        CHECK_RESULT(j_fs_read_string(s, path, plen, &tmp), JR_OK);
        check_jstring(s, tmp, payload, sizeof(payload) - 1);
    }
    /* The rooted result survived every stress collection and keeps content. */
    check_jstring(s, out, payload, sizeof(payload) - 1);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("gc_read_stress: OK\n");
}

/* ---- GC: list_dir under stress (P-GC2) ---- */

static void test_gc_list_stress(void) {
    JState* s = j_rt_new();
    char listdir[2048];
    size_t mark;
    size_t buflen;
    JValue arr;

    CHECK(s != NULL);
    j_gc_set_stress(s, true);
    make_tmp_path(listdir, sizeof(listdir), "listdir");
    mark = j_root_mark(s);
    buflen = s->buffer_len;

    CHECK_RESULT(j_fs_list_dir(s, listdir, strlen(listdir), &arr), JR_OK);
    CHECK(arr.tag == JV_ARRAY);
    CHECK(j_array_len(s, arr) == 4);
    CHECK(j_gc_object_count(s) == 1 + 4);
    /* Construction-time roots are restored in pairs. */
    CHECK(j_root_mark(s) == mark);
    CHECK(s->buffer_len == buflen);

    j_root_push(s, &arr);
    for (int i = 0; i < 3; ++i) {
        JValue tmp;
        CHECK_RESULT(j_fs_list_dir(s, listdir, strlen(listdir), &tmp), JR_OK);
        CHECK(tmp.tag == JV_ARRAY && j_array_len(s, tmp) == 4);
    }
    CHECK(array_has_name(s, arr, "alpha.txt"));
    CHECK(array_has_name(s, arr, "beta.txt"));
    CHECK(array_has_name(s, arr, "sub"));
    CHECK(array_has_name(s, arr, g_utf8_name));
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("gc_list_stress: OK\n");
}

/* ---- GC: mixed stress incl. a native callback (P-GC4) ---- */

static char g_cb_path[2048];
static size_t g_cb_path_len = 0;
static const char g_cb_payload[] = "callback-payload";

static JResult gc_native_callback(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    JResult r;
    (void)args;
    (void)argc;
    r = j_io_write_stdout(s, "cb:", 3);
    if (r != JR_OK) {
        return r;
    }
    return j_fs_read_string(s, g_cb_path, g_cb_path_len, out);
}

static void test_gc_mixed_stress(void) {
    JState* s = j_rt_new();
    char listdir[2048];
    TestSink sink_a;
    TestSink sink_b;
    size_t mark;
    size_t buflen;
    JValue name;
    JValue fn;
    JValue cb_out;
    JValue file_str;
    JValue list;
    JValue envv;
    JValue args;
    JValue cb_again;
    JValue cb_out2;

    CHECK(s != NULL);
    j_gc_set_stress(s, true);
    make_tmp_path(g_cb_path, sizeof(g_cb_path), "gc_cb.txt");
    g_cb_path_len = strlen(g_cb_path);
    make_tmp_path(listdir, sizeof(listdir), "listdir");
    CHECK_RESULT(j_fs_write_file(s, g_cb_path, g_cb_path_len, g_cb_payload,
                                 sizeof(g_cb_payload) - 1), JR_OK);

    sink_init(&sink_a);
    sink_init(&sink_b);
    j_io_set_stdout_sink(s, capture_sink, &sink_a);
    mark = j_root_mark(s);
    buflen = s->buffer_len;

    CHECK_RESULT(j_string_new(s, "cb", 2, &name), JR_OK);
    fn = j_function_new(s, name, 0, false, gc_native_callback);
    CHECK(fn.tag == JV_FUNCTION);
    j_root_push(s, &fn);

    /* Native callback: j_io_write_* + j_fs_read_string while stress is on. */
    CHECK_RESULT(j_function_call(s, fn, NULL, 0, &cb_out), JR_OK);
    CHECK(cb_out.tag == JV_STRING);
    check_jstring(s, cb_out, g_cb_payload, sizeof(g_cb_payload) - 1);
    CHECK(sink_a.calls == 1 && sink_a.len == 3);
    CHECK(memcmp(sink_a.data, "cb:", 3) == 0);
    j_root_push(s, &cb_out);

    /* Interleave every family while rooted handles must survive. */
    CHECK_RESULT(j_fs_read_string(s, g_cb_path, g_cb_path_len, &file_str),
                 JR_OK);
    j_root_push(s, &file_str);
    CHECK_RESULT(j_fs_list_dir(s, listdir, strlen(listdir), &list), JR_OK);
    j_root_push(s, &list);
    CHECK_RESULT(j_process_env(s, g_env_utf8_name, strlen(g_env_utf8_name),
                               &envv), JR_OK);
    j_root_push(s, &envv);
    args = j_process_args(s);
    CHECK(args.tag == JV_ARRAY);
    j_root_push(s, &args);

    for (int i = 0; i < 8; ++i) {
        uint64_t t = j_time_monotonic_ms();
        (void)t;
        CHECK_RESULT(j_function_call(s, fn, NULL, 0, &cb_again), JR_OK);
        check_jstring(s, cb_again, g_cb_payload,
                      sizeof(g_cb_payload) - 1);
        {
            JValue tmp;
            CHECK_RESULT(j_fs_read_string(s, g_cb_path, g_cb_path_len, &tmp),
                         JR_OK);
            check_jstring(s, tmp, g_cb_payload, sizeof(g_cb_payload) - 1);
        }
        CHECK_RESULT(j_fs_write_file(s, g_cb_path, g_cb_path_len,
                                     g_cb_payload,
                                     sizeof(g_cb_payload) - 1), JR_OK);
    }
    CHECK(sink_a.calls == 9);
    check_jstring(s, cb_out, g_cb_payload, sizeof(g_cb_payload) - 1);
    check_jstring(s, file_str, g_cb_payload, sizeof(g_cb_payload) - 1);
    check_jstring(s, envv, g_utf8_arg, sizeof(g_utf8_arg) - 1);
    CHECK(args.tag == JV_ARRAY && j_array_len(s, args) == 3);
    CHECK(list.tag == JV_ARRAY && j_array_len(s, list) == 4);
    CHECK(array_has_name(s, list, "alpha.txt"));

    /* Sink rebinding takes effect immediately and flushes are no-ops. */
    j_io_set_stdout_sink(s, capture_sink, &sink_b);
    CHECK_RESULT(j_function_call(s, fn, NULL, 0, &cb_out2), JR_OK);
    CHECK(cb_out2.tag == JV_STRING);
    CHECK(sink_b.calls == 1 && sink_b.len == 3);
    CHECK(memcmp(sink_b.data, "cb:", 3) == 0);
    CHECK(sink_a.calls == 9);
    CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
    CHECK(sink_b.calls == 1);
    j_io_set_stdout_sink(s, NULL, NULL);
    CHECK(s->platform.stdout_fn == NULL && s->platform.stdout_ctx == NULL);

    check_jstring(s, cb_out, g_cb_payload, sizeof(g_cb_payload) - 1);
    check_jstring(s, envv, g_utf8_arg, sizeof(g_utf8_arg) - 1);
    j_root_restore(s, mark);
    CHECK(j_root_mark(s) == mark);
    CHECK(s->buffer_len == buflen);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("gc_mixed_stress: OK\n");
}

/* ---- GC: churn (P-GC3), >= 5000 rounds with alternating JStates ---- */

static void test_gc_churn(void) {
    char file[2048];
    char listdir[2048];
    size_t flen;
    size_t dlen;
    JState* states[2];
    static const char payload[] = "churn";

    make_tmp_path(file, sizeof(file), "churn_file.txt");
    flen = strlen(file);
    make_tmp_path(listdir, sizeof(listdir), "listdir");
    dlen = strlen(listdir);

    states[0] = j_rt_new();
    states[1] = j_rt_new();
    CHECK(states[0] != NULL && states[1] != NULL);
    j_gc_set_stress(states[0], true);
    j_gc_set_stress(states[1], true);

    for (int i = 0; i < 5000; ++i) {
        int idx = i & 1;
        JState* s = states[idx];
        TestSink sink;
        JValue str;
        JValue arr;
        JValue ev;
        JValue av;

        sink_init(&sink);
        CHECK_RESULT(j_fs_write_file(s, file, flen, payload,
                                     sizeof(payload) - 1), JR_OK);
        CHECK_RESULT(j_fs_read_string(s, file, flen, &str), JR_OK);
        check_jstring(s, str, payload, sizeof(payload) - 1);
        CHECK_RESULT(j_fs_list_dir(s, listdir, dlen, &arr), JR_OK);
        CHECK(arr.tag == JV_ARRAY && j_array_len(s, arr) == 4);
        CHECK(array_has_name(s, arr, "alpha.txt"));
        CHECK(array_has_name(s, arr, "beta.txt"));
        CHECK(array_has_name(s, arr, "sub"));
        CHECK(array_has_name(s, arr, g_utf8_name));

        j_io_set_stdout_sink(s, capture_sink, &sink);
        CHECK_RESULT(j_io_write_stdout(s, payload, sizeof(payload) - 1),
                     JR_OK);
        CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
        CHECK(sink.calls == 1 && sink.len == sizeof(payload) - 1);
        CHECK(memcmp(sink.data, payload, sizeof(payload) - 1) == 0);
        j_io_set_stdout_sink(s, NULL, NULL);
        CHECK(s->platform.stdout_fn == NULL);
        CHECK(s->platform.stdout_ctx == NULL);

        CHECK_RESULT(j_process_env(s, g_env_utf8_name,
                                   strlen(g_env_utf8_name), &ev), JR_OK);
        check_jstring(s, ev, g_utf8_arg, sizeof(g_utf8_arg) - 1);
        av = j_process_args(s);
        CHECK(av.tag == JV_ARRAY && j_array_len(s, av) == 3);
        check_jstring(s, j_array_get(s, av, 0), "prog", 4);

        CHECK(s->roots.len == 0);
        CHECK(s->buffer_len == 0);
        j_rt_free(s);
        states[idx] = j_rt_new();
        CHECK(states[idx] != NULL);
        j_gc_set_stress(states[idx], true);
    }

    j_rt_free(states[0]);
    j_rt_free(states[1]);
    printf("gc_churn_5000: OK\n");
}

/* ---- main ---- */

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1) {
        abort_child_mode(argv[1]);
        return 0;
    }

    tmp_root_create();

    test_layout();
    test_file_roundtrip();
    test_file_limits();
    test_bad_args();
    test_directory();
    test_stdio();
    test_process();
    test_time();
    test_relative_cwd();
    test_error_mapping();
    test_abort_cases(argv[0]);
    test_gc_read_stress();
    test_gc_list_stress();
    test_gc_mixed_stress();
    test_gc_churn();

    os_env_unset(g_env_utf8_name);
    os_env_unset(g_env_empty_name);
    os_env_unset(g_env_bad_name);
    tmp_root_cleanup();

    printf("all RN-G platform tests passed (%d checks)\n", g_checks);
    return 0;
}
