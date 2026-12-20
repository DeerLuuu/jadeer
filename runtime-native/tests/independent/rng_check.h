/* Shared helpers for the independent RN-G verification tests (OS/platform
 * port layer: UTF-8 files, directory listing, stdout/stderr sinks, argv/env,
 * clocks, error mapping, GC roots/stress).
 *
 * Contract: docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md (frozen round 1).
 * Style follows rnf_check.h: CHECK/CHECK_C macros, main returns 0 on pass,
 * abort-class programming errors are exercised in child processes by the
 * files that need them (rng_self_aborts follows rnf_self_aborts).
 *
 * RN-G-N-09 compile-time criteria live here as _Static_asserts. Independent
 * tests may use platform headers directly (contract 0/12/13): this harness
 * needs OS calls for temp directories, environment setup, chdir and the
 * abort-child mechanism, and runtime_internal.h/platform.h for the frozen
 * white-box layout assertions.
 *
 * Shared helpers are `static inline` so that each translation unit only
 * keeps the ones it actually calls (no unused-function diagnostics at
 * /W4 or -Wall). */
#ifndef RNG_CHECK_H
#define RNG_CHECK_H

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
#include "runtime_internal.h"
#include "platform.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#include <process.h>
#include <wchar.h>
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

/* ---- RN-G-N-09: frozen compile-time criteria ---- */

_Static_assert(JR_ERR_NOT_FOUND == 15 && JR_ERR_IO == 16 &&
                   JR_ERR_BAD_ARG == 17,
               "RN-G JResult codes appended at 15/16/17");
_Static_assert(JR_ERR_DEADLOCK == 14,
               "JR_ERR_DEADLOCK is still the last pre-RN-G code");
_Static_assert(JR_ERR_INVALID_UTF8 == 2 && JR_ERR_RANGE == 4 &&
                   JR_ERR_CANCELLED == 12 && JR_ERR_BAD_STATE == 13,
               "pre-RN-G JResult codes unchanged");
_Static_assert(JV_NULL == 0 && JV_STRING == 4 && JV_ARRAY == 5 &&
                   JV_TASK == 12 && JV_BIGINT == 13 && JV_BYTECODE_FN == 14,
               "JTag sample values unchanged (no new tags)");
_Static_assert(OBJ_STRING == 2 && OBJ_ARRAY == 3 && OBJ_TASK == 10 &&
                   OBJ_CLASS == 11 && OBJ_THROWABLE == 14,
               "JObjKind sample values unchanged (no new kinds)");
_Static_assert(J_PLATFORM_MAX_TEXT_BYTES == ((size_t)4096),
               "frozen textual-key byte limit");
_Static_assert(J_FS_MAX_FILE_BYTES == ((size_t)1 << 24),
               "frozen whole-file read cap (16 MiB)");
/* x64 white-box layout (contract 6.3; the four named fields keep the frozen
 * offsets and the frozen total size; see the reserved-slot note in
 * runtime_internal.h). */
_Static_assert(sizeof(JPlatform) == 40, "JPlatform frozen x64 size");
_Static_assert(offsetof(JPlatform, stdout_fn) == 0 &&
                   offsetof(JPlatform, stdout_ctx) == 8 &&
                   offsetof(JPlatform, stderr_fn) == 16 &&
                   offsetof(JPlatform, stderr_ctx) == 24,
               "JPlatform frozen field offsets");
_Static_assert(offsetof(JState, platform) >=
                   offsetof(JState, tasks) + sizeof(JTaskQueue),
               "JPlatform appended at the tail of JState");
#if defined(_WIN32)
_Static_assert(JPL_PLATFORM_FAMILY == JPL_PLATFORM_WINDOWS,
               "RN-G validation platform family is Windows");
#else
_Static_assert(JPL_PLATFORM_FAMILY == JPL_PLATFORM_POSIX,
               "POSIX family selected on POSIX hosts");
#endif

/* ---- CHECK / CHECK_C macros (rnf_check.h style) ---- */

#define CHECK(cond)                                                     \
    do {                                                                \
        int check_ok_ = !!(cond);                                       \
        if (!check_ok_) {                                               \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",              \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                    \
        }                                                               \
    } while (0)

static int g_checks = 0;
#define CHECK_C(cond) do { CHECK(cond); g_checks++; } while (0)

#define CHECK_RESULT(expr, expected)                                    \
    do {                                                                \
        JResult check_r_ = (expr);                                      \
        ++g_checks;                                                     \
        if (check_r_ != (expected)) {                                   \
            fprintf(stderr, "CHECK failed at %s:%d: %s returned %d, "   \
                    "expected %d\n", __FILE__, __LINE__, #expr,         \
                    (int)check_r_, (int)(expected));                    \
            exit(1);                                                    \
        }                                                               \
    } while (0)

static inline int rng_report(const char* name) {
    printf("%-24s OK (%d checks)\n", name, g_checks);
    return 0;
}

/* ---- Value helpers ---- */

static inline JValue rng_sentinel(void) {
    return j_value_float(-12345.75);
}

/* *out must keep exactly the sentinel value after a recoverable failure. */
static inline void rng_expect_untouched(JValue out) {
    CHECK_C(out.tag == JV_FLOAT);
    CHECK_C(out.as.f == -12345.75);
}

static inline void rng_check_jstring(JState* s, JValue v,
                                     const char* expect,
                                     size_t expect_len) {
    CHECK_C(v.tag == JV_STRING);
    CHECK_C(v.as.ptr != NULL);
    CHECK_C(j_string_len(s, v) == expect_len);
    if (expect_len > 0) {
        CHECK_C(memcmp(j_string_data(s, v), expect, expect_len) == 0);
    }
}

static inline void rng_check_jstring_eq(JState* s, JValue a, JValue b) {
    CHECK_C(a.tag == JV_STRING && b.tag == JV_STRING);
    CHECK_C(j_string_len(s, a) == j_string_len(s, b));
    if (j_string_len(s, a) > 0) {
        CHECK_C(memcmp(j_string_data(s, a), j_string_data(s, b),
                       j_string_len(s, a)) == 0);
    }
}

/* `name` occurs exactly once as a String item of `arr`. */
static inline bool rng_array_has_name(JState* s, JValue arr,
                                      const char* name) {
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

/* Number of live buffer-root registry slots (contract 11.2: construction
 * roots must be restored in pairs). */
static inline size_t rng_used_buffers(JState* s) {
    size_t n = 0;
    for (size_t i = 0; i < s->buffer_len; ++i) {
        if (s->buffers[i].used) n++;
    }
    return n;
}

/* ---- Injected capture sink (contract 6.3 test design) ---- */

#define RNG_SINK_MAGIC 0x51B7

typedef struct RngSink {
    int magic;
    char data[1024];
    size_t len;
    int calls;
    int fail_code; /* when non-zero, returned verbatim instead of capturing */
} RngSink;

static inline void rng_sink_init(RngSink* sink) {
    memset(sink, 0, sizeof(*sink));
    sink->magic = RNG_SINK_MAGIC;
}

static inline JResult rng_capture_sink(void* ctx, const char* bytes,
                                       size_t len) {
    RngSink* sink = (RngSink*)ctx;
    if (sink == NULL || sink->magic != RNG_SINK_MAGIC) {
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

/* ---- OS helpers for the test harness itself ---- */

static inline unsigned long rng_pid(void) {
#if defined(_WIN32)
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

#if defined(_WIN32)
static inline wchar_t* rng_utf8_to_wide(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t* out;
    CHECK(n > 0);
    out = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    CHECK(out != NULL);
    CHECK(MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n) == n);
    return out;
}

static inline char* rng_wide_to_utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char* out;
    CHECK(n > 0);
    out = (char*)malloc((size_t)n);
    CHECK(out != NULL);
    CHECK(WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL) == n);
    return out;
}
#endif

/* Process-unique temporary root directory (pid + counter, contract 12). */
static char g_tmpdir[2048];
#if defined(_WIN32)
static wchar_t g_tmpdir_w[1024];
#endif
static unsigned long g_tmp_seq = 0;
static bool g_tmp_created = false;

static inline void rng_tmp_path(char* out, size_t cap, const char* name) {
#if defined(_WIN32)
    int n = snprintf(out, cap, "%s\\%s", g_tmpdir, name);
#else
    int n = snprintf(out, cap, "%s/%s", g_tmpdir, name);
#endif
    CHECK(n > 0 && (size_t)n < cap);
}

static inline void rng_tmp_path2(char* out, size_t cap, const char* a,
                                 const char* b) {
#if defined(_WIN32)
    int n = snprintf(out, cap, "%s\\%s\\%s", g_tmpdir, a, b);
#else
    int n = snprintf(out, cap, "%s/%s/%s", g_tmpdir, a, b);
#endif
    CHECK(n > 0 && (size_t)n < cap);
}

static inline void rng_mkdir(const char* path) {
#if defined(_WIN32)
    wchar_t* w = rng_utf8_to_wide(path);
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
static inline void rng_remove_tree(const wchar_t* wdir) {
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
        size_t cl = wcslen(wdir);
        size_t fl = wcslen(fd.cFileName);
        if (wcscmp(fd.cFileName, L".") == 0 ||
            wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        CHECK(cl + fl + 2 < sizeof(child) / sizeof(child[0]));
        memcpy(child, wdir, cl * sizeof(wchar_t));
        child[cl] = L'\\';
        memcpy(child + cl + 1, fd.cFileName, (fl + 1) * sizeof(wchar_t));
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            rng_remove_tree(child);
            (void)RemoveDirectoryW(child);
        } else {
            (void)SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
            (void)DeleteFileW(child);
        }
    } while (FindNextFileW(h, &fd));
    (void)FindClose(h);
}
#else
static inline void rng_remove_tree(const char* dir) {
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
            rng_remove_tree(child);
            (void)rmdir(child);
        } else {
            (void)unlink(child);
        }
    }
    (void)closedir(d);
}
#endif

static inline void rng_tmp_root_create(void) {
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
    if (bl > 0 && (base[bl - 1] == L'\\' || base[bl - 1] == L'/')) {
        base[bl - 1] = L'\0';
        bl--;
    }
    g_tmp_seq++;
    m = snprintf(name8, sizeof(name8), "jadeer_rnv_%lu_%lu", rng_pid(),
                 g_tmp_seq);
    CHECK(m > 0 && (size_t)m < sizeof(name8));
    namew = rng_utf8_to_wide(name8);
    nl = wcslen(namew);
    CHECK(bl + nl + 1 < sizeof(g_tmpdir_w) / sizeof(g_tmpdir_w[0]));
    memcpy(g_tmpdir_w, base, bl * sizeof(wchar_t));
    memcpy(g_tmpdir_w + bl, namew, (nl + 1) * sizeof(wchar_t));
    free(namew);
    CHECK(CreateDirectoryW(g_tmpdir_w, NULL) != 0);
    utf8 = rng_wide_to_utf8(g_tmpdir_w);
    CHECK(strlen(utf8) < sizeof(g_tmpdir));
    memcpy(g_tmpdir, utf8, strlen(utf8) + 1);
    free(utf8);
#else
    const char* base = getenv("TMPDIR");
    int n;
    if (base == NULL || base[0] == '\0') {
        base = "/tmp";
    }
    g_tmp_seq++;
    n = snprintf(g_tmpdir, sizeof(g_tmpdir), "%s/jadeer_rnv_%lu_%lu", base,
                 rng_pid(), g_tmp_seq);
    CHECK(n > 0 && (size_t)n < sizeof(g_tmpdir));
    CHECK(mkdir(g_tmpdir, 0700) == 0);
#endif
    g_tmp_created = true;
}

static inline void rng_tmp_root_cleanup(void) {
    if (!g_tmp_created) {
        return;
    }
#if defined(_WIN32)
    rng_remove_tree(g_tmpdir_w);
    (void)RemoveDirectoryW(g_tmpdir_w);
#else
    rng_remove_tree(g_tmpdir);
    (void)rmdir(g_tmpdir);
#endif
    g_tmp_created = false;
}

/* Environment setup (read-only runtime; the test may arrange the process
 * environment itself, contract 8.2/13). */
static inline void rng_env_set(const char* name, const char* value) {
#if defined(_WIN32)
    wchar_t* wn = rng_utf8_to_wide(name);
    wchar_t* wv = rng_utf8_to_wide(value);
    BOOL ok = SetEnvironmentVariableW(wn, wv);
    free(wn);
    free(wv);
    CHECK(ok != 0);
#else
    CHECK(setenv(name, value, 1) == 0);
#endif
}

static inline void rng_env_unset(const char* name) {
#if defined(_WIN32)
    wchar_t* wn = rng_utf8_to_wide(name);
    (void)SetEnvironmentVariableW(wn, NULL);
    free(wn);
#else
    (void)unsetenv(name);
#endif
}

/* ---- Abort-in-child-process harness (rng_* follows rnf_self_aborts) ----
 * Windows: the child exits with a code != 0/1 when it aborts (3); the
 * parent maps 0 = clean exit and 1 = CHECK failure to "did not abort".
 * POSIX: SIGABRT delivery is observed directly. */

static inline bool rng_self_aborts(const char* argv0, const char* mode) {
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

static inline bool rng_self_succeeds(const char* argv0, const char* mode) {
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

static inline void rng_expect_aborts(const char* argv0,
                                     const char* const* modes,
                                     size_t nmodes, const char* what) {
    for (size_t i = 0; i < nmodes; ++i) {
        if (!rng_self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for %s mode '%s'\n", what,
                    modes[i]);
            CHECK(false);
        }
        g_checks++;
    }
}

#endif /* RNG_CHECK_H */
