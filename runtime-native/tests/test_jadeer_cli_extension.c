/* test_jadeer_cli_extension.c - process-level tests for the generic
 * jadeer-cli-extension.json discovery / help / dispatch mechanism.
 *
 * Usage: test_jadeer_cli_extension <path-to-jadeer> <path-to-fake-extension-exe>
 *
 * All fixtures are temporary and use only the fake extension "foo"; nothing
 * here depends on a real user profile or on the host environment variable
 * JADEER_EXTENSION_PATH (it is saved, neutralised per run and restored).
 * The test prints a PASS/FAIL/SKIP summary and exits 0 only when no check
 * failed. */
#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <io.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

/* ---- test harness -------------------------------------------------------- */

static int g_checks = 0;
static int g_failures = 0;
static int g_skips = 0;

static void check_true(bool ok, const char* what, const char* file, int line) {
    g_checks++;
    if (!ok) {
        g_failures++;
        fprintf(stderr, "FAIL %s:%d: %s\n", file, line, what);
    }
}

#define CHECK(cond) check_true((cond) != 0, #cond, __FILE__, __LINE__)

static void check_u64(const char* label, uint64_t got, uint64_t want, const char* file, int line) {
    g_checks++;
    if (got != want) {
        g_failures++;
        fprintf(stderr, "FAIL %s:%d: %s: got %llu, want %llu\n", file, line, label,
                (unsigned long long)got, (unsigned long long)want);
    }
}

#define CHECK_U64(label, got, want) \
    check_u64(label, (uint64_t)(got), (uint64_t)(want), __FILE__, __LINE__)

static const unsigned char* bytes_find(const unsigned char* hay, size_t hay_len,
                                       const char* needle) {
    size_t n = strlen(needle);
    size_t i;
    if (n == 0) {
        return hay;
    }
    if (hay == NULL || hay_len < n) {
        return NULL;
    }
    for (i = 0; i + n <= hay_len; ++i) {
        if (memcmp(hay + i, needle, n) == 0) {
            return hay + i;
        }
    }
    return NULL;
}

static void check_contains(const char* label, const unsigned char* data, size_t len,
                           const char* needle, const char* file, int line) {
    g_checks++;
    if (bytes_find(data, len, needle) == NULL) {
        g_failures++;
        fprintf(stderr, "FAIL %s:%d: %s: missing [%s] in %lu bytes: %.*s\n", file, line, label,
                needle, (unsigned long)len, (int)(len > 600 ? 600 : len),
                data != NULL ? (const char*)data : "");
    }
}

#define CHECK_CONTAINS(label, data, len, needle) \
    check_contains(label, data, len, needle, __FILE__, __LINE__)

static void check_bytes_equal(const char* label, const unsigned char* got, size_t got_len,
                              const unsigned char* want, size_t want_len, const char* file,
                              int line) {
    size_t i;
    g_checks++;
    if (got != NULL && want != NULL && got_len == want_len &&
        (got_len == 0 || memcmp(got, want, got_len) == 0)) {
        return;
    }
    g_failures++;
    fprintf(stderr, "FAIL %s:%d: %s: got %lu bytes, want %lu bytes\n", file, line, label,
            (unsigned long)got_len, (unsigned long)want_len);
    if (got != NULL && want != NULL) {
        size_t lim = got_len < want_len ? got_len : want_len;
        for (i = 0; i < lim; ++i) {
            if (got[i] != want[i]) {
                fprintf(stderr, "  first difference at byte %lu: got 0x%02x, want 0x%02x\n",
                        (unsigned long)i, got[i], want[i]);
                break;
            }
        }
    }
}

#define CHECK_BYTES(label, got, got_len, want, want_len) \
    check_bytes_equal(label, got, got_len, want, want_len, __FILE__, __LINE__)

static void check_str_equal(const char* label, const unsigned char* got, size_t got_len,
                            const char* want, const char* file, int line) {
    check_bytes_equal(label, got, got_len, (const unsigned char*)want, strlen(want), file, line);
}

#define CHECK_STR(label, got, got_len, want) \
    check_str_equal(label, got, got_len, want, __FILE__, __LINE__)

/* ---- small utilities ----------------------------------------------------- */

static char* xfmt(const char* pattern, ...) {
    va_list ap;
    va_list ap2;
    int n;
    char* s;
    va_start(ap, pattern);
    va_copy(ap2, ap);
    n = vsnprintf(NULL, 0, pattern, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return NULL;
    }
    s = (char*)malloc((size_t)n + 1u);
    if (s != NULL) {
        (void)vsnprintf(s, (size_t)n + 1u, pattern, ap2);
    }
    va_end(ap2);
    return s;
}

static uint64_t fnv1a64(const unsigned char* p, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static char* path_join2(const char* a, const char* b) {
#if defined(_WIN32)
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    size_t la = strlen(a);
    size_t lb = strlen(b);
    char* out = (char*)malloc(la + lb + 2u);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, a, la);
    out[la] = sep;
    memcpy(out + la + 1u, b, lb + 1u);
    return out;
}

typedef struct TBuf {
    char* data;
    size_t len;
    size_t cap;
    bool oom;
} TBuf;

static void tb_puts(TBuf* b, const char* s) {
    size_t n = strlen(s);
    if (b->oom) {
        return;
    }
    if (b->len + n + 1u > b->cap) {
        size_t nc = b->cap ? b->cap : 256u;
        char* grown;
        while (nc < b->len + n + 1u) {
            nc *= 2u;
        }
        grown = (char*)realloc(b->data, nc);
        if (grown == NULL) {
            b->oom = true;
            return;
        }
        b->data = grown;
        b->cap = nc;
    }
    memcpy(b->data + b->len, s, n + 1u);
    b->len += n;
}

/* ---- filesystem helpers -------------------------------------------------- */

#if defined(_WIN32)

static wchar_t* t_wide(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t* w;
    if (n <= 0) {
        return NULL;
    }
    w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (w == NULL) {
        return NULL;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) != n) {
        free(w);
        return NULL;
    }
    return w;
}

static char* t_utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char* s;
    if (n <= 0) {
        return NULL;
    }
    s = (char*)malloc((size_t)n);
    if (s == NULL) {
        return NULL;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL) != n) {
        free(s);
        return NULL;
    }
    return s;
}

static char* t_abs_path(const char* path) {
    wchar_t* wp = t_wide(path);
    DWORD n;
    wchar_t* buf;
    char* out;
    if (wp == NULL) {
        return NULL;
    }
    n = GetFullPathNameW(wp, 0, NULL, NULL);
    if (n == 0) {
        free(wp);
        return NULL;
    }
    buf = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (buf == NULL) {
        free(wp);
        return NULL;
    }
    if (GetFullPathNameW(wp, n, buf, NULL) == 0) {
        free(buf);
        free(wp);
        return NULL;
    }
    free(wp);
    out = t_utf8(buf);
    free(buf);
    return out;
}

static bool t_mkdir_one(const char* path) {
    wchar_t* w;
    BOOL ok;
    size_t n = strlen(path);
    if (n == 2 && path[1] == ':') {
        return true;
    }
    w = t_wide(path);
    if (w == NULL) {
        return false;
    }
    ok = CreateDirectoryW(w, NULL);
    if (!ok && GetLastError() == ERROR_ALREADY_EXISTS) {
        DWORD attrs = GetFileAttributesW(w);
        ok = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    free(w);
    return ok != 0;
}

static bool t_write_file(const char* path, const void* data, size_t len) {
    wchar_t* w = t_wide(path);
    HANDLE h;
    size_t off = 0;
    bool ok;
    if (w == NULL) {
        return false;
    }
    h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    while (off < len) {
        DWORD chunk = (DWORD)((len - off) > 0x40000000u ? 0x40000000u : (len - off));
        DWORD wrote = 0;
        if (!WriteFile(h, (const unsigned char*)data + off, chunk, &wrote, NULL) || wrote == 0) {
            break;
        }
        off += (size_t)wrote;
    }
    ok = off == len;
    (void)CloseHandle(h);
    return ok;
}

static unsigned char* t_read_file(const char* path, size_t* out_len) {
    wchar_t* w = t_wide(path);
    HANDLE h;
    LARGE_INTEGER sz;
    unsigned char* buf;
    size_t total;
    size_t off = 0;
    *out_len = 0;
    if (w == NULL) {
        return NULL;
    }
    h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) {
        (void)CloseHandle(h);
        return NULL;
    }
    total = (size_t)sz.QuadPart;
    buf = (unsigned char*)malloc(total + 1u);
    if (buf == NULL) {
        (void)CloseHandle(h);
        return NULL;
    }
    while (off < total) {
        DWORD chunk = (DWORD)((total - off) > 0x40000000u ? 0x40000000u : (total - off));
        DWORD got = 0;
        if (!ReadFile(h, buf + off, chunk, &got, NULL) || got == 0) {
            break;
        }
        off += (size_t)got;
    }
    (void)CloseHandle(h);
    if (off != total) {
        free(buf);
        return NULL;
    }
    buf[total] = 0;
    *out_len = total;
    return buf;
}

static bool t_path_exists(const char* path) {
    wchar_t* w = t_wide(path);
    DWORD attrs;
    if (w == NULL) {
        return false;
    }
    attrs = GetFileAttributesW(w);
    free(w);
    return attrs != INVALID_FILE_ATTRIBUTES;
}

static void t_remove_tree(const char* path) {
    wchar_t* w = t_wide(path);
    DWORD attrs;
    if (w == NULL) {
        return;
    }
    attrs = GetFileAttributesW(w);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        free(w);
        return;
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        (void)DeleteFileW(w);
        free(w);
        return;
    }
    {
        size_t wl = wcslen(w);
        wchar_t* pat = (wchar_t*)malloc((wl + 3u) * sizeof(wchar_t));
        if (pat != NULL) {
            WIN32_FIND_DATAW fd;
            HANDLE h;
            memcpy(pat, w, wl * sizeof(wchar_t));
            pat[wl] = L'\\';
            pat[wl + 1u] = L'*';
            pat[wl + 2u] = L'\0';
            h = FindFirstFileW(pat, &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    wchar_t* child;
                    char* u;
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                        continue;
                    }
                    child = (wchar_t*)malloc((wl + 1u + wcslen(fd.cFileName) + 1u) *
                                             sizeof(wchar_t));
                    if (child == NULL) {
                        continue;
                    }
                    wcscpy(child, w);
                    wcscat(child, L"\\");
                    wcscat(child, fd.cFileName);
                    u = t_utf8(child);
                    if (u != NULL) {
                        t_remove_tree(u);
                        free(u);
                    }
                    free(child);
                } while (FindNextFileW(h, &fd));
                (void)FindClose(h);
            }
            free(pat);
        }
    }
    (void)RemoveDirectoryW(w);
    free(w);
}

static char* t_get_temp_dir(void) {
    DWORD n = GetTempPathW(0, NULL);
    wchar_t* buf;
    char* out;
    if (n == 0) {
        return NULL;
    }
    buf = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (buf == NULL) {
        return NULL;
    }
    if (GetTempPathW(n, buf) == 0) {
        free(buf);
        return NULL;
    }
    out = t_utf8(buf);
    free(buf);
    return out;
}

static unsigned long t_pid(void) {
    return (unsigned long)GetCurrentProcessId();
}

#else /* POSIX */

static char* t_abs_path(const char* path) {
    char buf[8192];
    if (realpath(path, buf) == NULL) {
        return NULL;
    }
    return xfmt("%s", buf);
}

static bool t_mkdir_one(const char* path) {
    if (mkdir(path, 0700) == 0) {
        return true;
    }
    return errno == EEXIST;
}

static bool t_write_file(const char* path, const void* data, size_t len) {
    FILE* f = fopen(path, "wb");
    size_t wrote;
    if (f == NULL) {
        return false;
    }
    wrote = fwrite(data, 1, len, f);
    fclose(f);
    return wrote == len;
}

static unsigned char* t_read_file(const char* path, size_t* out_len) {
    FILE* f = fopen(path, "rb");
    long sz;
    unsigned char* buf;
    *out_len = 0;
    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    buf = (unsigned char*)malloc((size_t)sz + 1u);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    buf[sz] = 0;
    *out_len = (size_t)sz;
    return buf;
}

static bool t_path_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static void t_remove_tree(const char* path) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR* d = opendir(path);
        if (d != NULL) {
            struct dirent* e;
            while ((e = readdir(d)) != NULL) {
                char* child;
                if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
                    continue;
                }
                child = path_join2(path, e->d_name);
                if (child != NULL) {
                    t_remove_tree(child);
                    free(child);
                }
            }
            closedir(d);
        }
        (void)rmdir(path);
    } else {
        (void)unlink(path);
    }
}

static char* t_get_temp_dir(void) {
    const char* t = getenv("TMPDIR");
    if (t == NULL || t[0] == '\0') {
        t = "/tmp";
    }
    return xfmt("%s", t);
}

static unsigned long t_pid(void) {
    return (unsigned long)getpid();
}

#endif

static bool t_mkdirs(const char* path) {
    char* copy;
    size_t i;
    size_t n;
#if defined(_WIN32)
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    copy = xfmt("%s", path);
    if (copy == NULL) {
        return false;
    }
    n = strlen(copy);
    for (i = 1; i <= n; ++i) {
        if (copy[i] == sep || copy[i] == '\0' || copy[i] == '/' || copy[i] == '\\') {
            char saved = copy[i];
            copy[i] = '\0';
            if (copy[0] != '\0') {
                (void)t_mkdir_one(copy);
            }
            copy[i] = saved;
        }
    }
    free(copy);
    return true;
}

static bool t_copy_file(const char* src, const char* dst) {
    size_t len = 0;
    unsigned char* data = t_read_file(src, &len);
    bool ok;
    if (data == NULL) {
        return false;
    }
    ok = t_write_file(dst, data, len);
    free(data);
    return ok;
}

/* ---- child process execution with captured stdio -------------------------- */

typedef struct EnvSpec {
    const char* name;
    const char* value; /* NULL = unset */
} EnvSpec;

typedef struct RunResult {
    bool started;
    int exit_code;
    unsigned char* out;
    size_t out_len;
    unsigned char* err;
    size_t err_len;
} RunResult;

static char* g_jadeer = NULL;
static char* g_foo = NULL;
static char* g_root = NULL;
static char* g_io = NULL;

static void run_result_free(RunResult* r) {
    free(r->out);
    free(r->err);
    memset(r, 0, sizeof(*r));
}

#if defined(_WIN32)

typedef struct SavedEnv {
    wchar_t* name;
    wchar_t* old_value;
    bool had_old;
} SavedEnv;

static wchar_t* win_env_get(const wchar_t* name, bool* had) {
    DWORD n;
    wchar_t* buf;
    DWORD got;
    *had = false;
    SetLastError(ERROR_SUCCESS);
    n = GetEnvironmentVariableW(name, NULL, 0);
    if (n == 0) {
        if (GetLastError() == ERROR_SUCCESS) {
            *had = true;
            buf = (wchar_t*)calloc(1, sizeof(wchar_t));
            return buf;
        }
        return NULL;
    }
    buf = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (buf == NULL) {
        return NULL;
    }
    got = GetEnvironmentVariableW(name, buf, n);
    if (got != n - 1u) {
        free(buf);
        return NULL;
    }
    *had = true;
    return buf;
}

static void wbuf_putc(wchar_t** data, size_t* len, size_t* cap, wchar_t c) {
    if (*len + 2u > *cap) {
        size_t nc = *cap ? *cap * 2u : 64u;
        wchar_t* grown = (wchar_t*)realloc(*data, nc * sizeof(wchar_t));
        if (grown == NULL) {
            return;
        }
        *data = grown;
        *cap = nc;
    }
    (*data)[(*len)++] = c;
    (*data)[*len] = L'\0';
}

/* Standard MSVC argv quoting: surround with quotes and double backslashes
 * that precede a quote (or the closing quote). */
static void wbuf_quote_arg(wchar_t** data, size_t* len, size_t* cap, const wchar_t* arg) {
    const wchar_t* p = arg;
    size_t backslashes = 0;
    wbuf_putc(data, len, cap, L'"');
    while (*p != L'\0') {
        if (*p == L'\\') {
            backslashes++;
            p++;
            continue;
        }
        if (*p == L'"') {
            size_t k;
            for (k = 0; k < backslashes * 2u + 1u; ++k) {
                wbuf_putc(data, len, cap, L'\\');
            }
            wbuf_putc(data, len, cap, L'"');
            backslashes = 0;
            p++;
            continue;
        }
        while (backslashes > 0) {
            wbuf_putc(data, len, cap, L'\\');
            backslashes--;
        }
        wbuf_putc(data, len, cap, *p);
        p++;
    }
    while (backslashes > 0) {
        wbuf_putc(data, len, cap, L'\\');
        wbuf_putc(data, len, cap, L'\\');
        backslashes--;
    }
    wbuf_putc(data, len, cap, L'"');
}

static wchar_t* win_build_cmdline(const char* exe, const char* const* args, size_t nargs) {
    wchar_t* out = NULL;
    size_t len = 0;
    size_t cap = 0;
    size_t i;
    wchar_t* w;
    wbuf_putc(&out, &len, &cap, L'\0');
    if (out == NULL) {
        return NULL;
    }
    len = 0;
    out[0] = L'\0';
    w = t_wide(exe);
    if (w == NULL) {
        free(out);
        return NULL;
    }
    wbuf_quote_arg(&out, &len, &cap, w);
    free(w);
    for (i = 0; i < nargs; ++i) {
        wbuf_putc(&out, &len, &cap, L' ');
        w = t_wide(args[i]);
        if (w == NULL) {
            free(out);
            return NULL;
        }
        wbuf_quote_arg(&out, &len, &cap, w);
        free(w);
    }
    return out;
}

static bool run_exe(const char* exe, const char* cwd, const EnvSpec* envs, size_t nenv,
                    const char* const* args, size_t nargs, const void* stdin_data,
                    size_t stdin_len, RunResult* r) {
    wchar_t* wexe = NULL;
    wchar_t* wcwd = NULL;
    wchar_t* wcmd = NULL;
    wchar_t* win_path = NULL;
    wchar_t* wout_path = NULL;
    wchar_t* werr_path = NULL;
    HANDLE hin = INVALID_HANDLE_VALUE;
    HANDLE hout = INVALID_HANDLE_VALUE;
    HANDLE herr = INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    SavedEnv saved[40];
    size_t nsaved = 0;
    size_t i;
    bool ok = false;
    DWORD code = 0;

    memset(r, 0, sizeof(*r));
    memset(saved, 0, sizeof(saved));
    memset(&pi, 0, sizeof(pi));

    wexe = t_wide(exe);
    wcwd = t_wide(cwd);
    wcmd = win_build_cmdline(exe, args, nargs);
    if (wexe == NULL || wcwd == NULL || wcmd == NULL) {
        goto cleanup;
    }
    {
        char* p = path_join2(g_io, "stdin.bin");
        win_path = p != NULL ? t_wide(p) : NULL;
        free(p);
    }
    {
        char* p = path_join2(g_io, "stdout.bin");
        wout_path = p != NULL ? t_wide(p) : NULL;
        free(p);
    }
    {
        char* p = path_join2(g_io, "stderr.bin");
        werr_path = p != NULL ? t_wide(p) : NULL;
        free(p);
    }
    if (win_path == NULL || wout_path == NULL || werr_path == NULL) {
        goto cleanup;
    }

    memset(&sa, 0, sizeof(sa));
    sa.nLength = (DWORD)sizeof(sa);
    sa.bInheritHandle = TRUE;
    hin = CreateFileW(win_path, GENERIC_READ | GENERIC_WRITE,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, CREATE_ALWAYS,
                      FILE_ATTRIBUTE_NORMAL, NULL);
    hout = CreateFileW(wout_path, GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    herr = CreateFileW(werr_path, GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (hin == INVALID_HANDLE_VALUE || hout == INVALID_HANDLE_VALUE ||
        herr == INVALID_HANDLE_VALUE) {
        goto cleanup;
    }
    if (stdin_len > 0) {
        DWORD wrote = 0;
        if (!WriteFile(hin, stdin_data, (DWORD)stdin_len, &wrote, NULL) ||
            wrote != (DWORD)stdin_len) {
            goto cleanup;
        }
    }
    {
        LARGE_INTEGER zero;
        zero.QuadPart = 0;
        if (!SetFilePointerEx(hin, zero, NULL, FILE_BEGIN)) {
            goto cleanup;
        }
    }

    for (i = 0; i < nenv && nsaved < 40u; ++i) {
        wchar_t* wn = t_wide(envs[i].name);
        bool had = false;
        wchar_t* old;
        wchar_t* wv;
        if (wn == NULL) {
            goto cleanup;
        }
        old = win_env_get(wn, &had);
        saved[nsaved].name = wn;
        saved[nsaved].old_value = had ? old : NULL;
        saved[nsaved].had_old = had;
        nsaved++;
        if (!had) {
            free(old);
        }
        if (envs[i].value != NULL) {
            wv = t_wide(envs[i].value);
            if (wv == NULL) {
                goto cleanup;
            }
            if (!SetEnvironmentVariableW(wn, wv)) {
                free(wv);
                goto cleanup;
            }
            free(wv);
        } else {
            if (!SetEnvironmentVariableW(wn, NULL) && GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
                goto cleanup;
            }
        }
    }

    memset(&si, 0, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hin;
    si.hStdOutput = hout;
    si.hStdError = herr;
    if (!CreateProcessW(wexe, wcmd, NULL, NULL, TRUE, 0, NULL, wcwd, &si, &pi)) {
        goto cleanup;
    }

    (void)CloseHandle(hin);
    hin = INVALID_HANDLE_VALUE;
    (void)CloseHandle(hout);
    hout = INVALID_HANDLE_VALUE;
    (void)CloseHandle(herr);
    herr = INVALID_HANDLE_VALUE;

    if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0) {
        (void)TerminateProcess(pi.hProcess, 1);
        (void)WaitForSingleObject(pi.hProcess, 5000);
    }
    if (GetExitCodeProcess(pi.hProcess, &code)) {
        r->exit_code = (int)code;
        r->started = true;
        ok = true;
    }
    (void)CloseHandle(pi.hThread);
    (void)CloseHandle(pi.hProcess);
    pi.hThread = NULL;
    pi.hProcess = NULL;

cleanup:
    if (pi.hThread != NULL) {
        (void)CloseHandle(pi.hThread);
    }
    if (pi.hProcess != NULL) {
        (void)CloseHandle(pi.hProcess);
    }
    for (i = nsaved; i > 0; --i) {
        SavedEnv* s = &saved[i - 1u];
        if (s->had_old && s->old_value != NULL) {
            (void)SetEnvironmentVariableW(s->name, s->old_value);
        } else {
            (void)SetEnvironmentVariableW(s->name, NULL);
        }
        free(s->old_value);
        free(s->name);
    }
    if (hin != INVALID_HANDLE_VALUE) {
        (void)CloseHandle(hin);
    }
    if (hout != INVALID_HANDLE_VALUE) {
        (void)CloseHandle(hout);
    }
    if (herr != INVALID_HANDLE_VALUE) {
        (void)CloseHandle(herr);
    }
    free(wexe);
    free(wcwd);
    free(wcmd);
    free(win_path);
    free(wout_path);
    free(werr_path);
    if (ok) {
        char* p = path_join2(g_io, "stdout.bin");
        r->out = p != NULL ? t_read_file(p, &r->out_len) : NULL;
        free(p);
        p = path_join2(g_io, "stderr.bin");
        r->err = p != NULL ? t_read_file(p, &r->err_len) : NULL;
        free(p);
    }
    return ok;
}

#else /* POSIX */

static bool run_exe(const char* exe, const char* cwd, const EnvSpec* envs, size_t nenv,
                    const char* const* args, size_t nargs, const void* stdin_data,
                    size_t stdin_len, RunResult* r) {
    char* in_path = path_join2(g_io, "stdin.bin");
    char* out_path = path_join2(g_io, "stdout.bin");
    char* err_path = path_join2(g_io, "stderr.bin");
    char** argv = NULL;
    char* old_values[40];
    bool had[40];
    size_t i;
    pid_t pid;
    int status = 0;
    bool ok = false;

    memset(r, 0, sizeof(*r));
    if (in_path == NULL || out_path == NULL || err_path == NULL) {
        goto cleanup;
    }
    if (!t_write_file(in_path, stdin_data, stdin_len)) {
        goto cleanup;
    }
    argv = (char**)calloc(nargs + 2u, sizeof(char*));
    if (argv == NULL) {
        goto cleanup;
    }
    argv[0] = (char*)exe;
    for (i = 0; i < nargs; ++i) {
        argv[i + 1u] = (char*)args[i];
    }
    for (i = 0; i < nenv && i < 40u; ++i) {
        const char* old = getenv(envs[i].name);
        had[i] = old != NULL;
        old_values[i] = old != NULL ? xfmt("%s", old) : NULL;
    }
    for (i = 0; i < nenv && i < 40u; ++i) {
        if (envs[i].value != NULL) {
            (void)setenv(envs[i].name, envs[i].value, 1);
        } else {
            (void)unsetenv(envs[i].name);
        }
    }
    pid = fork();
    if (pid == 0) {
        int fd_in = open(in_path, O_RDONLY);
        int fd_out = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        int fd_err = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd_in < 0 || fd_out < 0 || fd_err < 0) {
            _exit(125);
        }
        (void)dup2(fd_in, 0);
        (void)dup2(fd_out, 1);
        (void)dup2(fd_err, 2);
        if (fd_in > 2) {
            (void)close(fd_in);
        }
        if (fd_out > 2) {
            (void)close(fd_out);
        }
        if (fd_err > 2) {
            (void)close(fd_err);
        }
        if (chdir(cwd) != 0) {
            _exit(125);
        }
        execv(exe, argv);
        _exit(126);
    }
    for (i = 0; i < nenv && i < 40u; ++i) {
        if (had[i] && old_values[i] != NULL) {
            (void)setenv(envs[i].name, old_values[i], 1);
        } else {
            (void)unsetenv(envs[i].name);
        }
        free(old_values[i]);
    }
    if (pid > 0) {
        for (;;) {
            pid_t w = waitpid(pid, &status, 0);
            if (w == pid) {
                break;
            }
            if (w < 0 && errno == EINTR) {
                continue;
            }
            break;
        }
        if (WIFEXITED(status)) {
            r->exit_code = WEXITSTATUS(status);
        } else if (WIFSIGNALED(status)) {
            r->exit_code = 128 + WTERMSIG(status);
        }
        r->started = true;
        ok = true;
    }

cleanup:
    free(argv);
    if (ok) {
        r->out = t_read_file(out_path, &r->out_len);
        r->err = t_read_file(err_path, &r->err_len);
    }
    free(in_path);
    free(out_path);
    free(err_path);
    return ok;
}

#endif

static bool run_jadeer(RunResult* r, const char* cwd, const EnvSpec* extra, size_t nextra,
                       const char* const* args, size_t nargs, const void* stdin_data,
                       size_t stdin_len) {
    static const char* const names[8] = {
        "JADEER_EXTENSION_PATH",      "FOO_MARKER",
        "FOO_ENV",                    "FOO_EXIT_CODE",
        "FOO_STDERR",                 "JADEER_CLI_EXTENSION_ROOT",
        "JADEER_CLI_EXTENSION_MANIFEST", "JADEER_CLI_EXTENSION_COMMAND"};
    EnvSpec merged[40];
    size_t n = 0;
    size_t i;
    size_t j;
    for (i = 0; i < 8u; ++i) {
        merged[n].name = names[i];
        merged[n].value = NULL;
        n++;
    }
    for (i = 0; i < nextra; ++i) {
        bool replaced = false;
        for (j = 0; j < n; ++j) {
            if (strcmp(merged[j].name, extra[i].name) == 0) {
                merged[j].value = extra[i].value;
                replaced = true;
                break;
            }
        }
        if (!replaced && n < 40u) {
            merged[n++] = extra[i];
        }
    }
    return run_exe(g_jadeer, cwd, merged, n, args, nargs, stdin_data, stdin_len, r);
}

static bool run_jadeer1(RunResult* r, const char* cwd, const EnvSpec* extra, size_t nextra,
                        const char* a1, const void* in, size_t inlen) {
    const char* args[1];
    args[0] = a1;
    return run_jadeer(r, cwd, extra, nextra, args, 1, in, inlen);
}

/* ---- parsing the fake extension's report --------------------------------- */

#define FOO_MAX_ARGS 64

typedef struct FooReport {
    int argc;
    char* args[FOO_MAX_ARGS];
    char* cwd;
    char* foo_env;
    char* ext_root;
    char* ext_manifest;
    char* ext_command;
    size_t stdin_len;
    bool has_stdin_marker;
    const unsigned char* stdin_data;
    size_t stdin_data_len;
} FooReport;

static void foo_report_free(FooReport* rep) {
    int i;
    for (i = 0; i < FOO_MAX_ARGS; ++i) {
        free(rep->args[i]);
    }
    free(rep->cwd);
    free(rep->foo_env);
    free(rep->ext_root);
    free(rep->ext_manifest);
    free(rep->ext_command);
    memset(rep, 0, sizeof(*rep));
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* Decode a hex string ("-" means unset) into a freshly allocated C string. */
static char* decode_hex_or_unset(const char* s, size_t n, bool* was_unset) {
    char* out;
    size_t i;
    *was_unset = false;
    if (n == 1u && s[0] == '-') {
        *was_unset = true;
        return NULL;
    }
    if ((n & 1u) != 0u) {
        return NULL;
    }
    out = (char*)malloc(n / 2u + 1u);
    if (out == NULL) {
        return NULL;
    }
    for (i = 0; i < n; i += 2u) {
        int hi = hexval((unsigned char)s[i]);
        int lo = hexval((unsigned char)s[i + 1u]);
        if (hi < 0 || lo < 0) {
            free(out);
            return NULL;
        }
        out[i / 2u] = (char)((hi << 4) | lo);
    }
    out[n / 2u] = '\0';
    return out;
}

#define FOO_NEXT_LINE()                                                                          \
    do {                                                                                         \
        nl = (const unsigned char*)memchr(p, '\n', left);                                        \
        if (nl == NULL) {                                                                        \
            goto fail;                                                                           \
        }                                                                                        \
        line_len = (size_t)(nl - p);                                                             \
        line = (char*)malloc(line_len + 1u);                                                     \
        if (line == NULL) {                                                                      \
            goto fail;                                                                           \
        }                                                                                        \
        memcpy(line, p, line_len);                                                               \
        line[line_len] = '\0';                                                                   \
        p += line_len + 1u;                                                                      \
        left -= line_len + 1u;                                                                   \
    } while (0)

static bool parse_foo_output(const unsigned char* out, size_t len, FooReport* rep) {
    const unsigned char* p = out;
    size_t left = len;
    size_t line_len;
    const unsigned char* nl;
    char* line;
    int got_argc = 0;
    int i;
    bool unset = false;

    memset(rep, 0, sizeof(*rep));
    FOO_NEXT_LINE();
    if (sscanf(line, "argc=%d", &got_argc) != 1 || got_argc < 0 || got_argc > FOO_MAX_ARGS) {
        free(line);
        goto fail;
    }
    rep->argc = got_argc;
    free(line);
    for (i = 0; i < got_argc; ++i) {
        const char* hex;
        FOO_NEXT_LINE();
        if (strncmp(line, "arg=", 4u) != 0) {
            free(line);
            goto fail;
        }
        hex = strchr(line + 4, ':');
        if (hex == NULL) {
            free(line);
            goto fail;
        }
        rep->args[i] = decode_hex_or_unset(hex + 1, strlen(hex + 1), &unset);
        free(line);
        if (rep->args[i] == NULL) {
            goto fail;
        }
    }
    FOO_NEXT_LINE();
    if (strncmp(line, "cwd=", 4u) != 0) {
        free(line);
        goto fail;
    }
    rep->cwd = decode_hex_or_unset(line + 4, strlen(line + 4), &unset);
    free(line);
    FOO_NEXT_LINE();
    if (strncmp(line, "FOO_ENV=", 8u) != 0) {
        free(line);
        goto fail;
    }
    rep->foo_env = decode_hex_or_unset(line + 8, strlen(line + 8), &unset);
    free(line);
    FOO_NEXT_LINE();
    if (strncmp(line, "JADEER_CLI_EXTENSION_ROOT=", 26u) != 0) {
        free(line);
        goto fail;
    }
    rep->ext_root = decode_hex_or_unset(line + 26, strlen(line + 26), &unset);
    free(line);
    FOO_NEXT_LINE();
    if (strncmp(line, "JADEER_CLI_EXTENSION_MANIFEST=", 30u) != 0) {
        free(line);
        goto fail;
    }
    rep->ext_manifest = decode_hex_or_unset(line + 30, strlen(line + 30), &unset);
    free(line);
    FOO_NEXT_LINE();
    if (strncmp(line, "JADEER_CLI_EXTENSION_COMMAND=", 29u) != 0) {
        free(line);
        goto fail;
    }
    rep->ext_command = decode_hex_or_unset(line + 29, strlen(line + 29), &unset);
    free(line);
    FOO_NEXT_LINE();
    {
        unsigned long sl = 0;
        if (strncmp(line, "stdin-bytes=", 12u) != 0 || sscanf(line + 12, "%lu", &sl) != 1) {
            free(line);
            goto fail;
        }
        rep->stdin_len = (size_t)sl;
    }
    free(line);
    FOO_NEXT_LINE();
    if (strcmp(line, "--stdin--") != 0) {
        free(line);
        goto fail;
    }
    free(line);
    rep->has_stdin_marker = true;
    rep->stdin_data = p;
    rep->stdin_data_len = left;
    if (rep->stdin_data_len != rep->stdin_len) {
        goto fail;
    }
    return true;

fail:
    foo_report_free(rep);
    return false;
}

#undef FOO_NEXT_LINE

/* ---- fixture helpers ----------------------------------------------------- */

static char* g_clean_help = NULL;
static size_t g_clean_help_len = 0;

static char* manifest_one(const char* extname, const char* version, const char* cmd,
                          const char* summary, const char* usage, const char* exe_rel) {
    return xfmt("{\n"
                "  \"manifest_version\": 1,\n"
                "  \"name\": \"%s\",\n"
                "  \"version\": \"%s\",\n"
                "  \"description\": \"fake extension used by generic CLI tests\",\n"
                "  \"commands\": [\n"
                "    {\n"
                "      \"name\": \"%s\",\n"
                "      \"summary\": \"%s\",\n"
                "      \"usage\": \"%s\",\n"
                "      \"executable\": \"%s\"\n"
                "    }\n"
                "  ]\n"
                "}\n",
                extname, version, cmd, summary, usage, exe_rel);
}

/* Manifest with n plain commands using the default summary/usage wording. */
static char* manifest_commands(const char* extname, const char* version,
                               const char* const* cmds, size_t n) {
    TBuf b;
    size_t i;
    memset(&b, 0, sizeof(b));
    tb_puts(&b, "{\n  \"manifest_version\": 1,\n");
    tb_puts(&b, "  \"name\": \"");
    tb_puts(&b, extname);
    tb_puts(&b, "\",\n  \"version\": \"");
    tb_puts(&b, version);
    tb_puts(&b, "\",\n  \"description\": \"fake extension used by generic CLI tests\",\n");
    tb_puts(&b, "  \"commands\": [\n");
    for (i = 0; i < n; ++i) {
        tb_puts(&b, "    {\"name\": \"");
        tb_puts(&b, cmds[i]);
        tb_puts(&b, "\", \"summary\": \"");
        tb_puts(&b, cmds[i]);
        tb_puts(&b, " fake summary\", \"usage\": \"jadeer ");
        tb_puts(&b, cmds[i]);
        tb_puts(&b, " [args...]\", \"executable\": \"bin/foo.exe\"}");
        tb_puts(&b, (i + 1u < n) ? ",\n" : "\n");
    }
    tb_puts(&b, "  ]\n}\n");
    if (b.oom) {
        free(b.data);
        return NULL;
    }
    return b.data;
}

/* Create <root>/<dir>/bin/foo.exe (when with_exe) and its manifest. */
static char* make_ext(const char* root, const char* dir, const char* manifest_json, bool with_exe) {
    char* ext = path_join2(root, dir);
    char* bin = path_join2(ext, "bin");
    char* exe = path_join2(bin, "foo.exe");
    char* mp = path_join2(ext, "jadeer-cli-extension.json");
    if (bin != NULL) {
        (void)t_mkdirs(bin);
    }
    if (with_exe && exe != NULL) {
        (void)t_copy_file(g_foo, exe);
    }
    if (mp != NULL && manifest_json != NULL) {
        (void)t_write_file(mp, manifest_json, strlen(manifest_json));
    }
    free(bin);
    free(exe);
    free(mp);
    return ext;
}

static char* make_ext_cmd(const char* root, const char* dir, const char* extname,
                          const char* cmd, bool with_exe) {
    char* usage = xfmt("jadeer %s [args...]", cmd);
    char* json = manifest_one(extname, "9.9.9", cmd, "fake command summary", usage, "bin/foo.exe");
    char* ext;
    free(usage);
    ext = make_ext(root, dir, json, with_exe);
    free(json);
    return ext;
}

static char* abs_exe_in_ext(const char* ext_dir) {
    char* bin = path_join2(ext_dir, "bin");
    char* exe = path_join2(bin, "foo.exe");
    free(bin);
    return exe;
}

static void run_with_baseline_check(const char* label, RunResult* r) {
    CHECK_U64(label, r->out_len, g_clean_help_len);
    CHECK_BYTES(label, r->out, r->out_len, (const unsigned char*)g_clean_help, g_clean_help_len);
}

static size_t count_newlines(const unsigned char* p, size_t n) {
    size_t i;
    size_t c = 0;
    for (i = 0; i < n; ++i) {
        if (p[i] == '\n') {
            c++;
        }
    }
    return c;
}

/* ---- G-01 / G-17 / G-19: clean cwd help, unknown, extra tokens ----------- */

static void test_g01_clean_help(void) {
    char* cwd = path_join2(g_root, "g01");
    RunResult r;
    CHECK(t_mkdirs(cwd));

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"--help"}, 1, "", 0));
    CHECK(r.started);
    CHECK_U64("clean --help exit", r.exit_code, 0);
    CHECK_U64("clean --help stderr len", r.err_len, 0);
    /* 0.5.0 (B1-13): the top-level help gained the `--max-steps` option line.
     * JSON symbol export: it also gained the `jadeer symbols ...` usage line and
     * the `symbols` command line (all pre-existing lines unchanged); the
     * length/FNV baseline was refreshed, not relaxed. */
    CHECK_U64("clean --help stdout len", r.out_len, 2598);
    CHECK_U64("clean --help FNV-1a", fnv1a64(r.out, r.out_len), 15556371585307385324ULL);
    CHECK(bytes_find(r.out, r.out_len, "Extension commands:") == NULL);
    run_result_free(&r);

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"-h"}, 1, "", 0));
    CHECK_U64("-h exit", r.exit_code, 0);
    CHECK_U64("-h stderr empty", r.err_len, 0);
    CHECK_U64("-h equals --help", r.out_len, g_clean_help_len);
    CHECK_BYTES("-h bytes", r.out, r.out_len, (const unsigned char*)g_clean_help,
                g_clean_help_len);
    run_result_free(&r);

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"--help", "extra", "--bogus"}, 3,
                     "", 0));
    CHECK_U64("--help extra exit", r.exit_code, 0);
    CHECK_U64("--help extra stderr len", r.err_len, 0);
    CHECK_BYTES("--help extra equals --help", r.out, r.out_len,
                (const unsigned char*)g_clean_help, g_clean_help_len);
    run_result_free(&r);

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"--version", "extra", "tokens"}, 3,
                     "", 0));
    CHECK_U64("--version extra exit", r.exit_code, 0);
    CHECK_U64("--version extra stderr len", r.err_len, 0);
    CHECK_STR("--version extra text", r.out, r.out_len, "jadeer 1.0.0\nVM 0.3.0\n");
    run_result_free(&r);

    free(cwd);
}

static void test_g17_unknown(void) {
    char* cwd = path_join2(g_root, "g17");
    RunResult r;
    const char* usage =
        "jadeer: usage error: unknown subcommand (expected build, run, check, new or init)\n"
        "Try 'jadeer --help' for more information.\n";
    const char* missing =
        "jadeer: usage error: missing subcommand (expected build, run, check, new or init)\n"
        "Try 'jadeer --help' for more information.\n";
    CHECK(t_mkdirs(cwd));

    CHECK(run_jadeer1(&r, cwd, NULL, 0, "frobnicate", "", 0));
    CHECK_U64("frobnicate exit", r.exit_code, 2);
    CHECK_U64("frobnicate stdout len", r.out_len, 0);
    CHECK_STR("frobnicate stderr", r.err, r.err_len, usage);
    run_result_free(&r);

    CHECK(run_jadeer1(&r, cwd, NULL, 0, "--bogus", "", 0));
    CHECK_U64("--bogus exit", r.exit_code, 2);
    CHECK_U64("--bogus stdout len", r.out_len, 0);
    CHECK_STR("--bogus stderr", r.err, r.err_len, usage);
    run_result_free(&r);

    CHECK(run_jadeer(&r, cwd, NULL, 0, NULL, 0, "", 0));
    CHECK_U64("no args exit", r.exit_code, 2);
    CHECK_U64("no args stdout len", r.out_len, 0);
    CHECK_STR("no args stderr", r.err, r.err_len, missing);
    run_result_free(&r);

    free(cwd);
}

/* ---- G-02: valid manifest + exact help section --------------------------- */

static void test_g02_help_section(void) {
    char* cwd = path_join2(g_root, "g02");
    char* extroot = path_join2(cwd, "extensions");
    char* extdir = path_join2(extroot, "foo");
    char* mp = path_join2(extdir, "jadeer-cli-extension.json");
    char* json;
    char* expected;
    char* block;
    RunResult r;
    const char* args_help[] = {"--help"};
    const char* args_extra[] = {"--help", "extra", "--bogus"};
    const char* args_h[] = {"-h"};

    CHECK(t_mkdirs(extroot));
    json = xfmt("{\n"
                "  \"manifest_version\": 1,\n"
                "  \"name\": \"foo-ext\",\n"
                "  \"version\": \"1.2.3\",\n"
                "  \"description\": \"Fake generic test extension.\",\n"
                "  \"commands\": [\n"
                "    {\n"
                "      \"name\": \"foo\",\n"
                "      \"summary\": \"Fake foo extension\",\n"
                "      \"usage\": \"jadeer foo [args...]\",\n"
                "      \"executable\": \"bin/foo.exe\",\n"
                "      \"subcommands\": [\n"
                "        {\"name\": \"alpha\", \"summary\": \"First fake subcommand\"},\n"
                "        {\"name\": \"beta\", \"summary\": \"Second fake subcommand\", "
                "\"usage\": \"jadeer foo beta\"}\n"
                "      ]\n"
                "    }\n"
                "  ]\n"
                "}\n");
    (void)make_ext(extroot, "foo", json, true);
    free(json);

    block = xfmt("\nExtension commands:\n"
                 "  foo - Fake foo extension\n"
                 "      usage: jadeer foo [args...]\n"
                 "      source: %s (foo-ext 1.2.3)\n"
                 "      subcommands:\n"
                 "        alpha - First fake subcommand\n"
                 "        beta - Second fake subcommand\n",
                 mp);
    expected = xfmt("%s%s", g_clean_help, block);
    {
        size_t elen = strlen(expected);
        CHECK(run_jadeer(&r, cwd, NULL, 0, args_help, 1, "", 0));
        CHECK_U64("g02 help exit", r.exit_code, 0);
        CHECK_U64("g02 help stderr len", r.err_len, 0);
        CHECK_U64("g02 help stdout len", r.out_len, elen);
        CHECK_BYTES("g02 help exact text", r.out, r.out_len, (const unsigned char*)expected,
                    elen);
        run_result_free(&r);

        CHECK(run_jadeer(&r, cwd, NULL, 0, args_extra, 3, "", 0));
        CHECK_U64("g02 help extra exit", r.exit_code, 0);
        CHECK_U64("g02 help extra stderr len", r.err_len, 0);
        CHECK_BYTES("g02 help extra equals help", r.out, r.out_len,
                    (const unsigned char*)expected, elen);
        run_result_free(&r);

        CHECK(run_jadeer(&r, cwd, NULL, 0, args_h, 1, "", 0));
        CHECK_U64("g02 -h exit", r.exit_code, 0);
        CHECK_U64("g02 -h stderr len", r.err_len, 0);
        CHECK_BYTES("g02 -h equals help", r.out, r.out_len, (const unsigned char*)expected,
                    elen);
        run_result_free(&r);
    }
    free(expected);
    free(block);
    free(mp);
    free(extdir);
    free(extroot);
    free(cwd);
}

/* ---- G-03 / G-04: environment roots, dedupe, ordering, warnings ---------- */

static void test_g03_g04_env_roots(void) {
    char* work = path_join2(g_root, "g03work");
    char* envroot = path_join2(work, "envroot");
    char* cwdroot = path_join2(work, "extensions");
    char* ext_a;
    char* ext_b;
    char* json;
    char* env_mp;
    char* cwd_mp;
    char* full;
    char* sec;
    char* want_warn;
    EnvSpec envs[1];
    RunResult r;
    const char* args_help[] = {"--help"};
    const char* args_alpha[] = {"alpha", "--exit", "3"};
    const char* env_cmds[] = {"zulu", "alpha"};

    CHECK(t_mkdirs(work));
    CHECK(t_mkdirs(envroot));
    CHECK(t_mkdirs(cwdroot));

    json = manifest_commands("env-ext", "2.0.0", env_cmds, 2u);
    ext_a = make_ext(envroot, "avenv", json, true);
    free(json);

    /* an invalid manifest beside it: exactly one warning (root deduped) */
    ext_b = make_ext(envroot, "bbroken", "{\"manifest_version\": 1,", false);

    json = manifest_commands("cwd-ext", "3.0.0", (const char* const[]){"beta"}, 1);
    (void)make_ext(cwdroot, "cwd", json, true);
    free(json);

    envs[0].name = "JADEER_EXTENSION_PATH";
    envs[0].value = "envroot;;envroot;";

    CHECK(run_jadeer(&r, work, envs, 1, args_help, 1, "", 0));
    CHECK_U64("g03 help exit", r.exit_code, 0);
    want_warn = xfmt(
        "jadeer: warning: ignoring CLI extension manifest '%s\\bbroken\\jadeer-cli-extension.json': invalid JSON: ",
        envroot);
    CHECK_CONTAINS("g03 warning prefix", r.err, r.err_len, want_warn);
    CHECK_CONTAINS("g03 warning path separator", r.err, r.err_len,
                   path_join2(path_join2(envroot, "bbroken"), "jadeer-cli-extension.json"));
    CHECK_U64("g03 one warning line", count_newlines(r.err, r.err_len), 1);
    free(want_warn);

    /* stdout: global byte order alpha, beta, zulu; exact expected text */
    env_mp = path_join2(ext_a, "jadeer-cli-extension.json");
    cwd_mp = path_join2(path_join2(cwdroot, "cwd"), "jadeer-cli-extension.json");
    sec = xfmt("\nExtension commands:\n"
               "  alpha - alpha fake summary\n"
               "      usage: jadeer alpha [args...]\n"
               "      source: %s (env-ext 2.0.0)\n"
               "  beta - beta fake summary\n"
               "      usage: jadeer beta [args...]\n"
               "      source: %s (cwd-ext 3.0.0)\n"
               "  zulu - zulu fake summary\n"
               "      usage: jadeer zulu [args...]\n"
               "      source: %s (env-ext 2.0.0)\n",
               env_mp, cwd_mp, env_mp);
    full = xfmt("%s%s", g_clean_help, sec);
    CHECK_U64("g04 stdout len", r.out_len, strlen(full));
    CHECK_BYTES("g04 exact section", r.out, r.out_len, (const unsigned char*)full,
                strlen(full));
    free(full);
    free(sec);
    free(env_mp);
    free(cwd_mp);
    run_result_free(&r);

    /* env root relative to cwd works for dispatch too */
    CHECK(run_jadeer(&r, work, envs, 1, args_alpha, 3, "", 0));
    CHECK_U64("g03 alpha --exit 3 exit code", r.exit_code, 3);
    CHECK_U64("g03 alpha stderr (silent foo)", r.err_len, 0);
    {
        FooReport rep;
        CHECK(parse_foo_output(r.out, r.out_len, &rep));
        CHECK_STR("g03 alpha command env",
                  (const unsigned char*)rep.ext_command,
                  rep.ext_command != NULL ? strlen(rep.ext_command) : 0, "alpha");
        foo_report_free(&rep);
    }
    run_result_free(&r);

    free(ext_a);
    free(ext_b);
    free(envroot);
    free(cwdroot);
    free(work);
}

/* ---- G-05 / G-06: no upward search, no accidental discovery -------------- */

static void test_g05_g06_scope(void) {
    char* parent = path_join2(g_root, "g05");
    char* parent_ext = path_join2(parent, "extensions");
    char* child = path_join2(parent, "child");
    char* json;
    RunResult r;

    CHECK(t_mkdirs(parent_ext));
    CHECK(t_mkdirs(child));
    json = manifest_one("up-ext", "1.0.0", "foo", "Upward foo", "jadeer foo", "bin/foo.exe");
    (void)make_ext(parent_ext, "foo", json, true);
    free(json);

    CHECK(run_jadeer1(&r, child, NULL, 0, "foo", "", 0));
    CHECK_U64("g05 no upward search: exit", r.exit_code, 2);
    CHECK_U64("g05 no upward search: stdout len", r.out_len, 0);
    CHECK_STR("g05 usage error", r.err, r.err_len,
              "jadeer: usage error: unknown subcommand (expected build, run, check, new or init)\n"
              "Try 'jadeer --help' for more information.\n");
    run_result_free(&r);

    CHECK(run_jadeer(&r, child, NULL, 0, (const char* const[]){"--help"}, 1, "", 0));
    run_with_baseline_check("g05 help unchanged", &r);
    CHECK_U64("g05 help stderr len", r.err_len, 0);
    run_result_free(&r);

    /* G-06: runtime-only manifest, plain files, deep manifests, root files */
    {
        char* cwd = path_join2(g_root, "g06");
        char* er = path_join2(cwd, "extensions");
        char* onlyrt = path_join2(er, "onlyrt");
        char* deeproot = path_join2(er, "deep");
        char* deepsub = path_join2(deeproot, "sub");
        char* plain = path_join2(er, "plainfile");
        char* rootfile = path_join2(er, "jadeer-cli-extension.json");
        char* rt = path_join2(onlyrt, "jadeer-extension.json");
        char* mpjson = manifest_one("deep-ext", "1.0.0", "foo", "Deep", "jadeer foo",
                                    "bin/foo.exe");
        char* mp = path_join2(deepsub, "jadeer-cli-extension.json");
        (void)t_mkdirs(deepsub);
        (void)t_mkdirs(onlyrt);
        (void)t_write_file(rt, "{\"manifest_version\":1}", strlen("{\"manifest_version\":1}"));
        (void)t_write_file(plain, "not a directory", strlen("not a directory"));
        (void)t_write_file(rootfile, mpjson, strlen(mpjson));
        (void)t_write_file(mp, mpjson, strlen(mpjson));
        free(mpjson);
        CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"--help"}, 1, "", 0));
        run_with_baseline_check("g06 help unchanged", &r);
        CHECK_U64("g06 no warnings", r.err_len, 0);
        run_result_free(&r);
        CHECK(run_jadeer1(&r, cwd, NULL, 0, "foo", "", 0));
        CHECK_U64("g06 foo not found", r.exit_code, 2);
        CHECK_U64("g06 foo stdout empty", r.out_len, 0);
        run_result_free(&r);
        free(cwd);
        free(er);
        free(onlyrt);
        free(deeproot);
        free(deepsub);
        free(plain);
        free(rootfile);
        free(rt);
        free(mp);
    }

    free(child);
    free(parent_ext);
    free(parent);
}

/* ---- G-07: argv forwarding ------------------------------------------------ */

static void test_g07_argv(void) {
    char* cwd = path_join2(g_root, "g07");
    char* er = path_join2(cwd, "extensions");
    char* ext;
    char* exe_abs;
    char* json;
    RunResult r;
    const char* tokens[] = {"foo",         "a",     "b c",       "",        "--help",
                            "-h",          "--",    "--name",    "x",       "中文🙂",
                            "q\"r",        "tail\\", "with space\\", "semi;colon&"};
    size_t ntok = sizeof(tokens) / sizeof(tokens[0]);

    CHECK(t_mkdirs(er));
    json = manifest_one("argv-ext", "1.0.0", "foo", "Argv foo", "jadeer foo [args...]",
                        "bin/foo.exe");
    ext = make_ext(er, "foo", json, true);
    free(json);
    exe_abs = abs_exe_in_ext(ext);

    CHECK(run_jadeer(&r, cwd, NULL, 0, tokens, ntok, "", 0));
    CHECK_U64("g07 exit", r.exit_code, 0);
    CHECK_U64("g07 stderr len", r.err_len, 0);
    {
        FooReport rep;
        size_t i;
        CHECK(parse_foo_output(r.out, r.out_len, &rep));
        CHECK_U64("g07 argc", rep.argc, (int)ntok);
        CHECK_STR("g07 argv0", (const unsigned char*)rep.args[0],
                  rep.args[0] != NULL ? strlen(rep.args[0]) : 0, exe_abs);
        for (i = 1; i < ntok; ++i) {
            CHECK(rep.args[i] != NULL && strcmp(rep.args[i], tokens[i]) == 0);
        }
        CHECK_STR("g07 cwd", (const unsigned char*)rep.cwd,
                  rep.cwd != NULL ? strlen(rep.cwd) : 0, cwd);
        CHECK_STR("g07 ext root", (const unsigned char*)rep.ext_root,
                  rep.ext_root != NULL ? strlen(rep.ext_root) : 0, ext);
        CHECK_STR("g07 ext command", (const unsigned char*)rep.ext_command,
                  rep.ext_command != NULL ? strlen(rep.ext_command) : 0, "foo");
        foo_report_free(&rep);
    }
    run_result_free(&r);

    free(exe_abs);
    free(ext);
    free(er);
    free(cwd);
}

/* ---- G-08: exit code pass-through and byte-identical direct comparison --- */

static void test_g08_exit_codes(void) {
    char* cwd = path_join2(g_root, "g08");
    char* er = path_join2(cwd, "extensions");
    char* ext;
    char* exe_abs;
    char* mp;
    char* json;
    static const int codes[] = {0, 1, 2, 3, 7, 42, 125};
    size_t ci;
    RunResult r;

    CHECK(t_mkdirs(er));
    json = manifest_commands("exit-ext", "1.0.0", (const char* const[]){"foo"}, 1);
    ext = make_ext(er, "foo", json, true);
    free(json);
    exe_abs = abs_exe_in_ext(ext);
    mp = path_join2(ext, "jadeer-cli-extension.json");

    for (ci = 0; ci < sizeof(codes) / sizeof(codes[0]); ++ci) {
        char code_s[16];
        const char* args[3] = {"foo", "--exit", code_s};
        const char* direct_args[2] = {"--exit", code_s};
        EnvSpec direct_env[3];
        RunResult d;
        (void)snprintf(code_s, sizeof(code_s), "%d", codes[ci]);
        CHECK(run_jadeer(&r, cwd, NULL, 0, args, 3, "", 0));
        CHECK_U64("g08 exit code", r.exit_code, codes[ci]);
        CHECK_U64("g08 stderr len (silent foo)", r.err_len, 0);
        direct_env[0].name = "JADEER_CLI_EXTENSION_ROOT";
        direct_env[0].value = ext;
        direct_env[1].name = "JADEER_CLI_EXTENSION_MANIFEST";
        direct_env[1].value = mp;
        direct_env[2].name = "JADEER_CLI_EXTENSION_COMMAND";
        direct_env[2].value = "foo";
        CHECK(run_exe(exe_abs, cwd, direct_env, 3, direct_args, 2, "", 0, &d));
        CHECK_U64("g08 direct exit code", d.exit_code, codes[ci]);
        CHECK_BYTES("g08 stdout equals direct foo", r.out, r.out_len, d.out, d.out_len);
        CHECK_BYTES("g08 stderr equals direct foo", r.err, r.err_len, d.err, d.err_len);
        run_result_free(&d);
        run_result_free(&r);
    }

    {
        EnvSpec envs[1];
        const char* args[1] = {"foo"};
        envs[0].name = "FOO_EXIT_CODE";
        envs[0].value = "42";
        CHECK(run_jadeer(&r, cwd, envs, 1, args, 1, "", 0));
        CHECK_U64("g08 FOO_EXIT_CODE", r.exit_code, 42);
        run_result_free(&r);
    }

    free(mp);
    free(exe_abs);
    free(ext);
    free(er);
    free(cwd);
}

/* ---- G-09: stdio transparency (stdin echo, stderr, binary) --------------- */

static void test_g09_stdio(void) {
    char* cwd = path_join2(g_root, "g09");
    char* er = path_join2(cwd, "extensions");
    char* ext;
    char* exe_abs;
    char* mp;
    char* json;
    RunResult r;
    static const char text[] = "h\xC3\xA9llo \xE4\xB8\xAD\xE6\x96\x87 \xF0\x9F\x99\x82\nsecond line\n";
    unsigned char* long_input;
    size_t long_len = 200000u;
    size_t i;
    EnvSpec envs[1];

    CHECK(t_mkdirs(er));
    json = manifest_commands("stdio-ext", "1.0.0", (const char* const[]){"foo"}, 1);
    ext = make_ext(er, "foo", json, true);
    free(json);
    exe_abs = abs_exe_in_ext(ext);
    mp = path_join2(ext, "jadeer-cli-extension.json");
    envs[0].name = "FOO_STDERR";
    envs[0].value = "1";

    long_input = (unsigned char*)malloc(long_len);
    CHECK(long_input != NULL);
    if (long_input != NULL) {
        for (i = 0; i < long_len; ++i) {
            long_input[i] = (unsigned char)((i * 37u + 11u) & 0xFFu);
        }
        long_input[0] = 0;
    }

    {
        struct {
            const char* label;
            const void* data;
            size_t len;
        } inputs[3];
        size_t ii;
        inputs[0].label = "empty stdin";
        inputs[0].data = "";
        inputs[0].len = 0;
        inputs[1].label = "utf8 stdin";
        inputs[1].data = text;
        inputs[1].len = sizeof(text) - 1u;
        inputs[2].label = "binary long stdin";
        inputs[2].data = long_input;
        inputs[2].len = long_len;

        for (ii = 0; ii < 3u; ++ii) {
            const char* args[1] = {"foo"};
            EnvSpec direct_env[4];
            RunResult d;
            FooReport rep;
            CHECK(run_jadeer(&r, cwd, envs, 1, args, 1, inputs[ii].data, inputs[ii].len));
            CHECK_U64(inputs[ii].label, r.exit_code, 0);
            CHECK_STR(inputs[ii].label, r.err, r.err_len, "foo: stderr marker\n");
            CHECK(parse_foo_output(r.out, r.out_len, &rep));
            CHECK_U64(inputs[ii].label, rep.stdin_len, inputs[ii].len);
            CHECK_U64(inputs[ii].label, rep.stdin_data_len, inputs[ii].len);
            CHECK(rep.stdin_data_len == inputs[ii].len &&
                      (inputs[ii].len == 0 ||
                       memcmp(rep.stdin_data, inputs[ii].data, inputs[ii].len) == 0));
            foo_report_free(&rep);

            direct_env[0].name = "FOO_STDERR";
            direct_env[0].value = "1";
            direct_env[1].name = "JADEER_CLI_EXTENSION_ROOT";
            direct_env[1].value = ext;
            direct_env[2].name = "JADEER_CLI_EXTENSION_MANIFEST";
            direct_env[2].value = mp;
            direct_env[3].name = "JADEER_CLI_EXTENSION_COMMAND";
            direct_env[3].value = "foo";
            CHECK(run_exe(exe_abs, cwd, direct_env, 4, NULL, 0, inputs[ii].data,
                          inputs[ii].len, &d));
            CHECK_BYTES("g09 stdout equals direct foo", r.out, r.out_len, d.out, d.out_len);
            CHECK_BYTES("g09 stderr equals direct foo", r.err, r.err_len, d.err, d.err_len);
            run_result_free(&d);
            run_result_free(&r);
        }
    }

    /* default (no FOO_STDERR) keeps stderr silent */
    {
        const char* args[1] = {"foo"};
        CHECK(run_jadeer(&r, cwd, NULL, 0, args, 1, "", 0));
        CHECK_U64("g09 default stderr silent", r.err_len, 0);
        run_result_free(&r);
    }

    free(long_input);
    free(mp);
    free(exe_abs);
    free(ext);
    free(er);
    free(cwd);
}

/* ---- G-10: cwd and environment inheritance/override ---------------------- */

static void test_g10_cwd_env(void) {
    char* base = path_join2(g_root, "g10");
    char* cwd = path_join2(path_join2(base, "sub"), "dir");
    char* envroot = path_join2(base, "envroot");
    char* ext;
    char* mp;
    char* json;
    EnvSpec envs[3];
    RunResult r;
    FooReport rep;

    CHECK(t_mkdirs(cwd));
    CHECK(t_mkdirs(envroot));
    json = manifest_commands("env-ext", "1.0.0", (const char* const[]){"foo"}, 1);
    ext = make_ext(envroot, "foo", json, true);
    free(json);
    mp = path_join2(ext, "jadeer-cli-extension.json");

    envs[0].name = "JADEER_EXTENSION_PATH";
    envs[0].value = envroot;
    envs[1].name = "JADEER_CLI_EXTENSION_ROOT";
    envs[1].value = "WRONG";
    envs[2].name = "FOO_ENV";
    envs[2].value = "bar";

    CHECK(run_jadeer(&r, cwd, envs, 3, (const char* const[]){"foo"}, 1, "", 0));
    CHECK_U64("g10 exit", r.exit_code, 0);
    CHECK_U64("g10 stderr len", r.err_len, 0);
    CHECK(parse_foo_output(r.out, r.out_len, &rep));
    CHECK_STR("g10 cwd inherited", (const unsigned char*)rep.cwd,
              rep.cwd != NULL ? strlen(rep.cwd) : 0, cwd);
    CHECK_STR("g10 FOO_ENV inherited", (const unsigned char*)rep.foo_env,
              rep.foo_env != NULL ? strlen(rep.foo_env) : 0, "bar");
    CHECK_STR("g10 extension root override", (const unsigned char*)rep.ext_root,
              rep.ext_root != NULL ? strlen(rep.ext_root) : 0, ext);
    CHECK_STR("g10 extension manifest override", (const unsigned char*)rep.ext_manifest,
              rep.ext_manifest != NULL ? strlen(rep.ext_manifest) : 0, mp);
    CHECK_STR("g10 extension command override", (const unsigned char*)rep.ext_command,
              rep.ext_command != NULL ? strlen(rep.ext_command) : 0, "foo");
    foo_report_free(&rep);
    run_result_free(&r);

    free(mp);
    free(ext);
    free(envroot);
    free(cwd);
    free(base);
}

/* ---- G-11: discovery/help/error paths never execute extensions ----------- */

static void test_g11_marker(void) {
    char* base = path_join2(g_root, "g11");
    char* work = path_join2(base, "work");
    char* root_a = path_join2(base, "rootA");
    char* root_b = path_join2(base, "rootB");
    char* marker = path_join2(base, "marker.txt");
    char* json;
    char* mpath;
    size_t mlen = 0;
    unsigned char* mdata;
    EnvSpec envs[2];
    RunResult r;

    CHECK(t_mkdirs(work));
    CHECK(t_mkdirs(root_a));
    CHECK(t_mkdirs(root_b));
    json = manifest_commands("root-a", "1.0.0", (const char* const[]){"foo", "onlya"}, 2);
    (void)make_ext(root_a, "a", json, true);
    free(json);
    json = manifest_commands("root-b", "1.0.0", (const char* const[]){"foo", "onlyb"}, 2);
    (void)make_ext(root_b, "b", json, true);
    free(json);

    envs[0].name = "JADEER_EXTENSION_PATH";
    envs[0].value = xfmt("%s;%s", root_a, root_b);
    envs[1].name = "FOO_MARKER";
    envs[1].value = marker;

    CHECK(!t_path_exists(marker));
    CHECK(run_jadeer(&r, work, envs, 2, (const char* const[]){"--help"}, 1, "", 0));
    CHECK_U64("g11 help exit", r.exit_code, 0);
    CHECK(!t_path_exists(marker));
    run_result_free(&r);

    CHECK(run_jadeer1(&r, work, envs, 2, "nope", "", 0));
    CHECK_U64("g11 unknown exit", r.exit_code, 2);
    CHECK(!t_path_exists(marker));
    run_result_free(&r);

    CHECK(run_jadeer1(&r, work, envs, 2, "foo", "", 0));
    CHECK_U64("g11 conflict exit", r.exit_code, 3);
    CHECK(!t_path_exists(marker));
    run_result_free(&r);

    CHECK(run_jadeer1(&r, work, envs, 2, "onlya", "", 0));
    CHECK_U64("g11 onlya exit", r.exit_code, 0);
    CHECK(t_path_exists(marker));
    mdata = t_read_file(marker, &mlen);
    CHECK_STR("g11 marker content", mdata, mlen, "started\n");
    free(mdata);
    run_result_free(&r);

    CHECK(run_jadeer1(&r, work, envs, 2, "onlyb", "", 0));
    CHECK_U64("g11 onlyb exit", r.exit_code, 0);
    run_result_free(&r);

    (void)mpath;
    free(marker);
    free(work);
    free(root_a);
    free(root_b);
    free(base);
}

/* ---- G-12: built-in commands always win (silent shadowing) --------------- */

static void test_g12_builtin_shadow(void) {
    char* cwd = path_join2(g_root, "g12");
    char* er = path_join2(cwd, "extensions");
    char* json;
    RunResult r;

    CHECK(t_mkdirs(er));
    json = manifest_commands("shadow-ext", "1.0.0", (const char* const[]){"build", "bar"}, 2);
    (void)make_ext(er, "shadow", json, true);
    free(json);

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"build", "--help"}, 2, "", 0));
    CHECK_U64("g12 build --help exit", r.exit_code, 0);
    CHECK_U64("g12 build --help stderr len", r.err_len, 0);
    CHECK_U64("g12 build --help len", r.out_len, 1377);
    CHECK_U64("g12 build --help FNV", fnv1a64(r.out, r.out_len), 12046998708140877837ULL);
    CHECK(bytes_find(r.out, r.out_len, "Extension commands:") == NULL);
    run_result_free(&r);

    CHECK(run_jadeer1(&r, cwd, NULL, 0, "bar", "", 0));
    CHECK_U64("g12 bar exit", r.exit_code, 0);
    CHECK_U64("g12 bar stderr len", r.err_len, 0);
    {
        FooReport rep;
        CHECK(parse_foo_output(r.out, r.out_len, &rep));
        CHECK_STR("g12 bar command", (const unsigned char*)rep.ext_command,
                  rep.ext_command != NULL ? strlen(rep.ext_command) : 0, "bar");
        foo_report_free(&rep);
    }
    run_result_free(&r);

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"--help"}, 1, "", 0));
    CHECK_U64("g12 help exit", r.exit_code, 0);
    CHECK_U64("g12 help stderr len", r.err_len, 0);
    CHECK(bytes_find(r.out, r.out_len, "\n  bar - bar fake summary\n") != NULL);
    CHECK(bytes_find(r.out, r.out_len, "\n  build - ") == NULL);
    {
        size_t tail_len = r.out_len - g_clean_help_len;
        CHECK(tail_len > 0);
        CHECK_BYTES("g12 help body unchanged", r.out, g_clean_help_len,
                    (const unsigned char*)g_clean_help, g_clean_help_len);
    }
    run_result_free(&r);

    /* a manifest with only a shadowed command contributes nothing */
    {
        char* cwd2 = path_join2(g_root, "g12b");
        char* er2 = path_join2(cwd2, "extensions");
        CHECK(t_mkdirs(er2));
        json = manifest_commands("shadow-only", "1.0.0", (const char* const[]){"run"}, 1);
        (void)make_ext(er2, "shadow", json, true);
        free(json);
        CHECK(run_jadeer(&r, cwd2, NULL, 0, (const char* const[]){"--help"}, 1, "", 0));
        CHECK_U64("g12b help exit", r.exit_code, 0);
        CHECK_U64("g12b help stderr len", r.err_len, 0);
        run_with_baseline_check("g12b help unchanged", &r);
        run_result_free(&r);
        free(er2);
        free(cwd2);
    }

    free(er);
    free(cwd);
}

/* ---- G-13 / G-20: executable validation and start failures --------------- */

static void test_g13_exec_problems(void) {
    char* base = path_join2(g_root, "g13");
    char* marker = path_join2(base, "marker.txt");
    EnvSpec envs[1];
    envs[0].name = "FOO_MARKER";
    envs[0].value = marker;
    CHECK(t_mkdirs(base));

    /* (a) valid manifest, executable missing */
    {
        char* cwd = path_join2(base, "a");
        char* er = path_join2(cwd, "extensions");
        char* ext;
        char* json = manifest_one("miss-ext", "1.0.0", "foo", "Missing foo",
                                  "jadeer foo [args...]", "bin/missing.exe");
        char* mp;
        char* expected;
        RunResult r;
        CHECK(t_mkdirs(er));
        ext = make_ext(er, "foo", json, true);
        free(json);
        mp = path_join2(ext, "jadeer-cli-extension.json");
        expected = xfmt(
            "jadeer: error: cannot run CLI extension command 'foo': executable not found: %s\\bin\\missing.exe (manifest %s)\n",
            ext, mp);

        CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"--help"}, 1, "", 0));
        CHECK_U64("g13a help exit", r.exit_code, 0);
        CHECK_U64("g13a help stderr len", r.err_len, 0);
        CHECK(bytes_find(r.out, r.out_len, "\n  foo - Missing foo\n") != NULL);
        run_result_free(&r);

        CHECK(run_jadeer(&r, cwd, envs, 1, (const char* const[]){"foo", "x"}, 2, "", 0));
        CHECK_U64("g13a exit", r.exit_code, 3);
        CHECK_U64("g13a stdout len", r.out_len, 0);
        CHECK_STR("g13a exact error", r.err, r.err_len, expected);
        CHECK(!t_path_exists(marker));
        run_result_free(&r);

        free(expected);
        free(mp);
        free(ext);
        free(er);
        free(cwd);
    }

    /* (b) executable path is a directory */
    {
        char* cwd = path_join2(base, "b");
        char* er = path_join2(cwd, "extensions");
        char* ext;
        char* json = manifest_one("dir-ext", "1.0.0", "foo", "Directory foo",
                                  "jadeer foo [args...]", "bin/foo.exe");
        char* mp;
        char* expected;
        RunResult r;
        CHECK(t_mkdirs(er));
        ext = make_ext(er, "foo", json, true);
        free(json);
        {
            char* dirpath = abs_exe_in_ext(ext);
            (void)t_remove_tree(dirpath); /* replace the copied file with a directory */
            (void)t_mkdirs(dirpath);
            free(dirpath);
        }
        mp = path_join2(ext, "jadeer-cli-extension.json");
        expected = xfmt(
            "jadeer: error: cannot run CLI extension command 'foo': executable is not a regular file: %s\\bin\\foo.exe (manifest %s)\n",
            ext, mp);
        CHECK(run_jadeer1(&r, cwd, envs, 1, "foo", "", 0));
        CHECK_U64("g13b exit", r.exit_code, 3);
        CHECK_U64("g13b stdout len", r.out_len, 0);
        CHECK_STR("g13b exact error", r.err, r.err_len, expected);
        CHECK(!t_path_exists(marker));
        run_result_free(&r);
        free(expected);
        free(mp);
        free(ext);
        free(er);
        free(cwd);
    }

    /* (c) existing regular file that is not a valid executable (G-20) */
    {
        char* cwd = path_join2(base, "c");
        char* er = path_join2(cwd, "extensions");
        char* ext;
        char* exe_path;
        char* mp;
        char* json = manifest_one("badpe-ext", "1.0.0", "foo", "Bad PE foo",
                                  "jadeer foo [args...]", "bin/foo.exe");
        RunResult r;
        CHECK(t_mkdirs(er));
        ext = make_ext(er, "foo", json, true);
        free(json);
        exe_path = abs_exe_in_ext(ext);
        CHECK(t_write_file(exe_path, "not a portable executable\n",
                           strlen("not a portable executable\n")));
        mp = path_join2(ext, "jadeer-cli-extension.json");

        CHECK(run_jadeer1(&r, cwd, envs, 1, "foo", "", 0));
        CHECK_U64("g20 exit", r.exit_code, 3);
        CHECK_U64("g20 stdout len", r.out_len, 0);
        CHECK_CONTAINS("g20 error prefix", r.err, r.err_len,
                       "jadeer: error: cannot run CLI extension command 'foo': ");
        CHECK_CONTAINS("g20 error failed to start", r.err, r.err_len, "failed to start: ");
        CHECK_CONTAINS("g20 error exe path", r.err, r.err_len, exe_path);
        CHECK_CONTAINS("g20 error manifest", r.err, r.err_len, mp);
        CHECK_U64("g20 one line", count_newlines(r.err, r.err_len), 1);
        CHECK(!t_path_exists(marker));
        run_result_free(&r);
        free(exe_path);
        free(mp);
        free(ext);
        free(er);
        free(cwd);
    }

    free(marker);
    free(base);
}

/* ---- G-14: invalid executable strings make the whole manifest invalid ---- */

static void test_g14_invalid_executables(void) {
    char* base = path_join2(g_root, "g14");
    static const char* const raws[] = {
        "../x.exe",
        "C:\\\\x.exe",
        "/x",
        "\\\\\\\\srv\\\\share\\\\x",
        "a/../../x",
        "",
        "a\\u0001x",
        "-",
        "."
    };
    size_t n = sizeof(raws) / sizeof(raws[0]);
    size_t i;
    CHECK(t_mkdirs(base));

    for (i = 0; i < n; ++i) {
        char* cwd;
        char* er;
        char* ext;
        char* mp;
        char* json;
        char* raw;
        char* want_prefix;
        RunResult r;
        if (strcmp(raws[i], "-") == 0) {
            /* 261 characters: executable too long */
            TBuf b;
            size_t k;
            memset(&b, 0, sizeof(b));
            for (k = 0; k < 261u; ++k) {
                tb_puts(&b, "a");
            }
            raw = b.data;
        } else {
            raw = xfmt("%s", raws[i]);
        }
        cwd = xfmt("%s\\case%lu", base, (unsigned long)i);
        er = path_join2(cwd, "extensions");
        CHECK(t_mkdirs(er));
        json = xfmt("{\"manifest_version\":1,\"name\":\"bad-exe\",\"version\":\"1.0.0\","
                    "\"description\":\"invalid executable fixture\",\"commands\":["
                    "{\"name\":\"foo\",\"summary\":\"Bad foo\",\"usage\":\"jadeer foo\","
                    "\"executable\":\"%s\"}]}",
                    raw);
        ext = make_ext(er, "bad", json, false);
        free(json);
        free(raw);
        mp = path_join2(ext, "jadeer-cli-extension.json");
        want_prefix = xfmt("jadeer: warning: ignoring CLI extension manifest '%s': ", mp);

        CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"--help"}, 1, "", 0));
        CHECK_U64("g14 help exit", r.exit_code, 0);
        run_with_baseline_check("g14 help has no invalid command", &r);
        CHECK_CONTAINS("g14 warning prefix", r.err, r.err_len, want_prefix);
        CHECK_CONTAINS("g14 warning reason mentions executable", r.err, r.err_len,
                       ".executable");
        CHECK_U64("g14 one warning line", count_newlines(r.err, r.err_len), 1);
        run_result_free(&r);

        CHECK(run_jadeer1(&r, cwd, NULL, 0, "foo", "", 0));
        CHECK_U64("g14 call exit", r.exit_code, 2);
        CHECK_U64("g14 call stdout len", r.out_len, 0);
        CHECK_CONTAINS("g14 call warning", r.err, r.err_len, want_prefix);
        CHECK_CONTAINS("g14 call usage", r.err, r.err_len,
                       "jadeer: usage error: unknown subcommand (expected build, run, check, new or init)\n");
        run_result_free(&r);

        free(want_prefix);
        free(mp);
        free(ext);
        free(er);
        free(cwd);
    }
    free(base);
}

/* ---- G-15: broken manifest family ---------------------------------------- */

static void test_one_bad_manifest(const char* tag, const void* data, size_t len,
                                  const char* reason_needle) {
    char* base = path_join2(g_root, "g15");
    char* cwd = path_join2(base, tag);
    char* er = path_join2(cwd, "extensions");
    char* ext;
    char* mp;
    char* want_prefix;
    char* json;
    RunResult r;

    CHECK(t_mkdirs(er));
    ext = make_ext(er, "bad", "", false);
    mp = path_join2(ext, "jadeer-cli-extension.json");
    CHECK(t_write_file(mp, data, len));
    want_prefix = xfmt("jadeer: warning: ignoring CLI extension manifest '%s': ", mp);

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"--help"}, 1, "", 0));
    CHECK_U64("g15 help exit", r.exit_code, 0);
    run_with_baseline_check("g15 help unchanged", &r);
    CHECK_CONTAINS("g15 warning prefix", r.err, r.err_len, want_prefix);
    if (reason_needle != NULL) {
        CHECK_CONTAINS("g15 warning reason", r.err, r.err_len, reason_needle);
    }
    CHECK_U64("g15 one warning line", count_newlines(r.err, r.err_len), 1);
    run_result_free(&r);

    /* add a valid extension beside the invalid one */
    json = manifest_commands("good-ext", "1.0.0", (const char* const[]){"goodcmd"}, 1);
    (void)make_ext(er, "good", json, true);
    free(json);

    CHECK(run_jadeer1(&r, cwd, NULL, 0, "goodcmd", "", 0));
    CHECK_U64("g15 goodcmd exit", r.exit_code, 0);
    CHECK_U64("g15 success path suppresses warnings", r.err_len, 0);
    {
        FooReport rep;
        CHECK(parse_foo_output(r.out, r.out_len, &rep));
        CHECK_STR("g15 goodcmd command", (const unsigned char*)rep.ext_command,
                  rep.ext_command != NULL ? strlen(rep.ext_command) : 0, "goodcmd");
        foo_report_free(&rep);
    }
    run_result_free(&r);

    CHECK(run_jadeer1(&r, cwd, NULL, 0, "nosuchcmd", "", 0));
    CHECK_U64("g15 unknown exit", r.exit_code, 2);
    CHECK_U64("g15 unknown stdout len", r.out_len, 0);
    CHECK_CONTAINS("g15 unknown warnings first", r.err, r.err_len, want_prefix);
    CHECK_CONTAINS("g15 unknown usage last", r.err, r.err_len,
                   "Try 'jadeer --help' for more information.\n");
    run_result_free(&r);

    free(want_prefix);
    free(mp);
    free(ext);
    free(er);
    free(cwd);
    free(base);
}

#define BAD_LIT(tag, lit, needle) test_one_bad_manifest(tag, lit, strlen(lit), needle)

static void test_g15_broken_manifests(void) {
    const char* good_tail =
        "\"commands\":[{\"name\":\"foo\",\"summary\":\"Foo\",\"usage\":\"jadeer foo\","
        "\"executable\":\"bin/foo.exe\"}]}";
    char* valid;
    char* s;
    size_t valid_len;
    unsigned char* bom;
    unsigned char* badutf8;
    size_t badutf8_len;
    unsigned char* big;
    size_t big_len = 270000u;

    valid = xfmt("{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
                 "\"description\":\"valid fixture\",%s",
                 good_tail);
    valid_len = strlen(valid);

    test_one_bad_manifest("empty", "", 0, "invalid JSON");
    BAD_LIT("truncated",
            "{\"manifest_version\":1,\"name\":\"x\",\"version\":\"1\","
            "\"description\":\"d\",\"commands\":[",
            "invalid JSON");
    s = xfmt("%sxyz", valid);
    test_one_bad_manifest("trailing", s, strlen(s), "invalid JSON");
    free(s);
    BAD_LIT("dupkey",
            "{\"manifest_version\":1,\"name\":\"x\",\"name\":\"y\","
            "\"version\":\"1.0.0\",\"description\":\"d\",\"commands\":["
            "{\"name\":\"foo\",\"summary\":\"Foo\",\"usage\":\"jadeer foo\","
            "\"executable\":\"bin/foo.exe\"}]}",
            "duplicate object key");
    bom = (unsigned char*)malloc(valid_len + 3u);
    CHECK(bom != NULL);
    if (bom != NULL) {
        bom[0] = 0xEF;
        bom[1] = 0xBB;
        bom[2] = 0xBF;
        memcpy(bom + 3, valid, valid_len);
        test_one_bad_manifest("bom", bom, valid_len + 3u, "BOM");
        free(bom);
    }
    s = xfmt("{\"manifest_version\":2,\"name\":\"x-ext\",\"version\":\"1.0.0\","
             "\"description\":\"d\",%s",
             good_tail);
    test_one_bad_manifest("ver2", s, strlen(s), "manifest_version");
    free(s);
    s = xfmt("{\"manifest_version\":\"1\",\"name\":\"x-ext\",\"version\":\"1.0.0\","
             "\"description\":\"d\",%s",
             good_tail);
    test_one_bad_manifest("verstr", s, strlen(s), "manifest_version");
    free(s);
    s = xfmt("{\"manifest_version\":1.0,\"name\":\"x-ext\",\"version\":\"1.0.0\","
             "\"description\":\"d\",%s",
             good_tail);
    test_one_bad_manifest("verfloat", s, strlen(s), "manifest_version");
    free(s);
    s = xfmt("{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
             "\"description\":\"d\",\"bogus\":1,%s",
             good_tail);
    test_one_bad_manifest("unknown_top", s, strlen(s), "unknown field");
    free(s);
    BAD_LIT("missing_summary",
            "{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
            "\"description\":\"d\",\"commands\":[{\"name\":\"foo\","
            "\"usage\":\"jadeer foo\",\"executable\":\"bin/foo.exe\"}]}",
            "summary");
    BAD_LIT("empty_commands",
            "{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
            "\"description\":\"d\",\"commands\":[]}",
            "commands");
    BAD_LIT("name_upper",
            "{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
            "\"description\":\"d\",\"commands\":[{\"name\":\"Foo\","
            "\"summary\":\"Foo\",\"usage\":\"jadeer foo\","
            "\"executable\":\"bin/foo.exe\"}]}",
            ".name");
    BAD_LIT("name_dash",
            "{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
            "\"description\":\"d\",\"commands\":[{\"name\":\"-x\","
            "\"summary\":\"Foo\",\"usage\":\"jadeer foo\","
            "\"executable\":\"bin/foo.exe\"}]}",
            ".name");
    BAD_LIT("name_underscore",
            "{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
            "\"description\":\"d\",\"commands\":[{\"name\":\"a_b\","
            "\"summary\":\"Foo\",\"usage\":\"jadeer foo\","
            "\"executable\":\"bin/foo.exe\"}]}",
            ".name");
    s = xfmt("{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
             "\"description\":\"d\",\"commands\":["
             "{\"name\":\"foo\",\"summary\":\"Foo\",\"usage\":\"jadeer foo\","
             "\"executable\":\"bin/foo.exe\"},"
             "{\"name\":\"foo\",\"summary\":\"Foo2\",\"usage\":\"jadeer foo\","
             "\"executable\":\"bin/foo.exe\"}]}");
    test_one_bad_manifest("dup_cmd", s, strlen(s), "duplicate command name");
    free(s);
    s = xfmt("{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
             "\"description\":\"d\",\"commands\":["
             "{\"name\":\"foo\",\"summary\":\"Foo\",\"usage\":\"jadeer foo\","
             "\"executable\":\"bin/foo.exe\",\"subcommands\":["
             "{\"name\":\"sub\",\"summary\":\"A\"},{\"name\":\"sub\",\"summary\":\"B\"}]}]}");
    test_one_bad_manifest("dup_sub", s, strlen(s), "duplicate subcommand name");
    free(s);

    big = (unsigned char*)malloc(big_len);
    CHECK(big != NULL);
    if (big != NULL) {
        memset(big, ' ', big_len);
        memcpy(big, valid, valid_len);
        test_one_bad_manifest("too_large", big, big_len, "256 KiB");
        free(big);
    }

    {
        const char* prefix =
            "{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
            "\"description\":\"bad ";
        const char* suffix =
            "\",\"commands\":[{\"name\":\"foo\",\"summary\":\"Foo\","
            "\"usage\":\"jadeer foo\",\"executable\":\"bin/foo.exe\"}]}";
        size_t plen = strlen(prefix);
        size_t slen = strlen(suffix);
        badutf8_len = plen + 1u + slen;
        badutf8 = (unsigned char*)malloc(badutf8_len);
        CHECK(badutf8 != NULL);
        if (badutf8 != NULL) {
            memcpy(badutf8, prefix, plen);
            badutf8[plen] = 0xFFu;
            memcpy(badutf8 + plen + 1u, suffix, slen);
            test_one_bad_manifest("bad_utf8", badutf8, badutf8_len, "invalid JSON");
            free(badutf8);
        }
    }

    /* extra schema probes beyond the G-15 list */
    s = xfmt("{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
             "\"description\":\"d\",\"commands\":[{\"name\":\"foo\",\"summary\":\"Foo\","
             "\"usage\":\"jadeer foo\",\"executable\":\"bin/foo.exe\",\"bogus\":1}]}");
    test_one_bad_manifest("unknown_cmd_field", s, strlen(s), "unknown field");
    free(s);
    s = xfmt("{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
             "\"description\":\"d\",\"commands\":[{\"name\":\"foo\",\"summary\":\"Foo\","
             "\"usage\":\"jadeer foo\",\"executable\":\"bin/foo.exe\",\"subcommands\":["
             "{\"name\":\"sub\",\"summary\":\"A\",\"bogus\":1}]}]}");
    test_one_bad_manifest("unknown_sub_field", s, strlen(s), "unknown field");
    free(s);
    BAD_LIT("missing_description",
            "{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
            "\"commands\":[{\"name\":\"foo\",\"summary\":\"Foo\","
            "\"usage\":\"jadeer foo\",\"executable\":\"bin/foo.exe\"}]}",
            "description");
    BAD_LIT("commands_not_array",
            "{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
            "\"description\":\"d\",\"commands\":{}}",
            "commands");
    BAD_LIT("command_not_object",
            "{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
            "\"description\":\"d\",\"commands\":[42]}",
            "commands[0]");
    BAD_LIT("sub_missing_summary",
            "{\"manifest_version\":1,\"name\":\"x-ext\",\"version\":\"1.0.0\","
            "\"description\":\"d\",\"commands\":[{\"name\":\"foo\","
            "\"summary\":\"Foo\",\"usage\":\"jadeer foo\","
            "\"executable\":\"bin/foo.exe\",\"subcommands\":[{\"name\":\"sub\"}]}]}",
            "summary");

    free(valid);
}

/* ---- G-16: cross-manifest conflicts -------------------------------------- */

static void test_g16_conflicts(void) {
    char* base = path_join2(g_root, "g16");
    char* work = path_join2(base, "work");
    char* root_a = path_join2(base, "rootA");
    char* root_b = path_join2(base, "rootB");
    char* ext_a;
    char* ext_b;
    char* m_a;
    char* m_b;
    char* json;
    char* env_value;
    char* err_line;
    char* warn_line;
    char* usage_text;
    char* expected_err;
    char* sec;
    char* full;
    EnvSpec envs[1];
    RunResult r;

    CHECK(t_mkdirs(work));
    CHECK(t_mkdirs(root_a));
    CHECK(t_mkdirs(root_b));
    json = manifest_commands("multi-a", "1.0.0", (const char* const[]){"foo", "onlya"}, 2);
    ext_a = make_ext(root_a, "a", json, true);
    free(json);
    json = manifest_commands("multi-b", "1.0.0", (const char* const[]){"foo", "onlyb"}, 2);
    ext_b = make_ext(root_b, "b", json, true);
    free(json);
    m_a = path_join2(ext_a, "jadeer-cli-extension.json");
    m_b = path_join2(ext_b, "jadeer-cli-extension.json");
    env_value = xfmt("%s;%s", root_a, root_b);
    envs[0].name = "JADEER_EXTENSION_PATH";
    envs[0].value = env_value;

    err_line = xfmt(
        "jadeer: error: CLI extension command 'foo' is declared by multiple manifests: %s, %s\n",
        m_a, m_b);
    warn_line = xfmt(
        "jadeer: warning: CLI extension command 'foo' is disabled because it is declared by multiple manifests: %s, %s\n",
        m_a, m_b);
    usage_text =
        "jadeer: usage error: unknown subcommand (expected build, run, check, new or init)\n"
        "Try 'jadeer --help' for more information.\n";
    expected_err = xfmt("%s%s", warn_line, usage_text);

    /* calling the conflicted name: one error, no warnings */
    CHECK(run_jadeer1(&r, work, envs, 1, "foo", "", 0));
    CHECK_U64("g16 foo exit", r.exit_code, 3);
    CHECK_U64("g16 foo stdout len", r.out_len, 0);
    CHECK_STR("g16 foo exact conflict error", r.err, r.err_len, err_line);
    run_result_free(&r);

    /* help: conflict warning on stderr, command omitted from stdout */
    sec = xfmt("\nExtension commands:\n"
               "  onlya - onlya fake summary\n"
               "      usage: jadeer onlya [args...]\n"
               "      source: %s (multi-a 1.0.0)\n"
               "  onlyb - onlyb fake summary\n"
               "      usage: jadeer onlyb [args...]\n"
               "      source: %s (multi-b 1.0.0)\n",
               m_a, m_b);
    full = xfmt("%s%s", g_clean_help, sec);
    CHECK(run_jadeer(&r, work, envs, 1, (const char* const[]){"--help"}, 1, "", 0));
    CHECK_U64("g16 help exit", r.exit_code, 0);
    CHECK_STR("g16 help exact conflict warning", r.err, r.err_len, warn_line);
    CHECK_U64("g16 help stdout len", r.out_len, strlen(full));
    CHECK_BYTES("g16 help stdout exact", r.out, r.out_len, (const unsigned char*)full,
                strlen(full));
    CHECK(bytes_find(r.out, r.out_len, "\n  foo - ") == NULL);
    run_result_free(&r);

    /* a non-conflicted command in the same manifests still runs, silently */
    CHECK(run_jadeer(&r, work, envs, 1, (const char* const[]){"onlya", "--exit", "7"}, 3, "", 0));
    CHECK_U64("g16 onlya exit", r.exit_code, 7);
    CHECK_U64("g16 onlya stderr len", r.err_len, 0);
    {
        FooReport rep;
        CHECK(parse_foo_output(r.out, r.out_len, &rep));
        CHECK_STR("g16 onlya command", (const unsigned char*)rep.ext_command,
                  rep.ext_command != NULL ? strlen(rep.ext_command) : 0, "onlya");
        foo_report_free(&rep);
    }
    run_result_free(&r);

    CHECK(run_jadeer1(&r, work, envs, 1, "onlyb", "", 0));
    CHECK_U64("g16 onlyb exit", r.exit_code, 0);
    CHECK_U64("g16 onlyb stderr len", r.err_len, 0);
    run_result_free(&r);

    /* unknown command: conflict warning first, then the two-line usage error */
    CHECK(run_jadeer1(&r, work, envs, 1, "nope", "", 0));
    CHECK_U64("g16 nope exit", r.exit_code, 2);
    CHECK_U64("g16 nope stdout len", r.out_len, 0);
    CHECK_STR("g16 nope exact stderr", r.err, r.err_len, expected_err);
    run_result_free(&r);

    /* extension arguments such as --help are forwarded untouched */
    CHECK(run_jadeer(&r, work, envs, 1, (const char* const[]){"onlya", "--help", "-h"}, 3, "", 0));
    CHECK_U64("g16 onlya --help exit", r.exit_code, 0);
    CHECK_U64("g16 onlya --help stderr len", r.err_len, 0);
    {
        FooReport rep;
        CHECK(parse_foo_output(r.out, r.out_len, &rep));
        CHECK(rep.argc == 3 && rep.args[1] != NULL && strcmp(rep.args[1], "--help") == 0 &&
              rep.args[2] != NULL && strcmp(rep.args[2], "-h") == 0);
        foo_report_free(&rep);
    }
    run_result_free(&r);

    free(sec);
    free(full);
    free(err_line);
    free(warn_line);
    free(expected_err);
    free(env_value);
    free(m_a);
    free(m_b);
    free(ext_a);
    free(ext_b);
    free(root_a);
    free(root_b);
    free(work);
    free(base);
}

/* ---- G-18: built-ins and --version do no discovery ----------------------- */

static void test_g18_builtins_skip_discovery(void) {
    char* cwd = path_join2(g_root, "g18");
    char* er = path_join2(cwd, "extensions");
    char* json;
    RunResult r;

    CHECK(t_mkdirs(er));
    json = xfmt("{\"manifest_version\":1,\"name\":\"broken\"");
    (void)make_ext(er, "broken", json, false);
    free(json);

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"--version"}, 1, "", 0));
    CHECK_U64("g18 --version exit", r.exit_code, 0);
    CHECK_U64("g18 --version stderr len", r.err_len, 0);
    CHECK_STR("g18 --version text", r.out, r.out_len, "jadeer 1.0.0\nVM 0.3.0\n");
    run_result_free(&r);

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"build", "--help"}, 2, "", 0));
    CHECK_U64("g18 build --help exit", r.exit_code, 0);
    CHECK_U64("g18 build --help stderr len", r.err_len, 0);
    CHECK_U64("g18 build --help len", r.out_len, 1377);
    CHECK_U64("g18 build --help FNV", fnv1a64(r.out, r.out_len), 12046998708140877837ULL);
    run_result_free(&r);

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"check", "--help"}, 2, "", 0));
    CHECK_U64("g18 check --help exit", r.exit_code, 0);
    CHECK_U64("g18 check --help stderr len", r.err_len, 0);
    CHECK_U64("g18 check --help len", r.out_len, 1108);
    CHECK_U64("g18 check --help FNV", fnv1a64(r.out, r.out_len), 5946272406778073073ULL);
    run_result_free(&r);

    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"run", "--help"}, 2, "", 0));
    CHECK_U64("g18 run --help exit", r.exit_code, 0);
    CHECK_U64("g18 run --help stderr len", r.err_len, 0);
    /* 0.5.0 (B1-13): run --help now documents --max-steps and the unlimited default. */
    CHECK_U64("g18 run --help len", r.out_len, 1920);
    CHECK_U64("g18 run --help FNV", fnv1a64(r.out, r.out_len), 3226678507690348181ULL);
    run_result_free(&r);

    /* help DOES discover, so the broken manifest produces a warning */
    CHECK(run_jadeer(&r, cwd, NULL, 0, (const char* const[]){"--help"}, 1, "", 0));
    CHECK_U64("g18 help exit", r.exit_code, 0);
    run_with_baseline_check("g18 help unchanged", &r);
    CHECK_CONTAINS("g18 help warning", r.err, r.err_len,
                   "jadeer: warning: ignoring CLI extension manifest '");
    run_result_free(&r);

    free(er);
    free(cwd);
}

/* ---- G-21: Unicode and separator round trips ----------------------------- */

static void test_g21_unicode(void) {
    char* base = path_join2(g_root, "g21");
    char* cwd = path_join2(base, "工作 目录 & semicolon;");
    char* er = path_join2(cwd, "extensions");
    char* ext;
    char* exe_abs;
    char* json;
    char* usage;
    char* envroot = path_join2(base, "根 目录");
    char* ext2;
    char* env_value;
    EnvSpec envs[1];
    RunResult r;
    const char* tokens[] = {"foo", "参数 空格", "emoji🙂", "引号\"q\"", "tail\\",
                            "分号;与&符号", "a b\\", "trailing\\\\"};

    CHECK(t_mkdirs(er));
    CHECK(t_mkdirs(envroot));
    usage = xfmt("jadeer foo [args...]");
    json = manifest_one("unicode-ext", "1.0.0", "foo", "Unicode foo", usage, "bin/foo.exe");
    ext = make_ext(er, "扩展 foo", json, true);
    free(json);
    free(usage);
    exe_abs = abs_exe_in_ext(ext);

    CHECK(run_jadeer(&r, cwd, NULL, 0, tokens, sizeof(tokens) / sizeof(tokens[0]), "", 0));
    CHECK_U64("g21 exit", r.exit_code, 0);
    CHECK_U64("g21 stderr len", r.err_len, 0);
    {
        FooReport rep;
        size_t i;
        CHECK(parse_foo_output(r.out, r.out_len, &rep));
        CHECK_U64("g21 argc", rep.argc, (int)(sizeof(tokens) / sizeof(tokens[0])));
        CHECK_STR("g21 argv0", (const unsigned char*)rep.args[0],
                  rep.args[0] != NULL ? strlen(rep.args[0]) : 0, exe_abs);
        for (i = 1; i < sizeof(tokens) / sizeof(tokens[0]); ++i) {
            CHECK(rep.args[i] != NULL && strcmp(rep.args[i], tokens[i]) == 0);
        }
        CHECK_STR("g21 cwd", (const unsigned char*)rep.cwd,
                  rep.cwd != NULL ? strlen(rep.cwd) : 0, cwd);
        CHECK_STR("g21 ext root", (const unsigned char*)rep.ext_root,
                  rep.ext_root != NULL ? strlen(rep.ext_root) : 0, ext);
        foo_report_free(&rep);
    }
    run_result_free(&r);

    /* environment root whose path contains spaces and non-ASCII characters */
    json = manifest_commands("unicode-root", "1.0.0", (const char* const[]){"uenv"}, 1);
    ext2 = make_ext(envroot, "扩展 env", json, true);
    free(json);
    env_value = xfmt("%s\\", envroot); /* trailing separator must be tolerated */
    envs[0].name = "JADEER_EXTENSION_PATH";
    envs[0].value = env_value;
    {
        char* work = path_join2(base, "另一个 工作");
        CHECK(t_mkdirs(work));
        CHECK(run_jadeer1(&r, work, envs, 1, "uenv", "", 0));
        CHECK_U64("g21 env root exit", r.exit_code, 0);
        CHECK_U64("g21 env root stderr len", r.err_len, 0);
        {
            FooReport rep;
            CHECK(parse_foo_output(r.out, r.out_len, &rep));
            CHECK_STR("g21 env root command", (const unsigned char*)rep.ext_command,
                      rep.ext_command != NULL ? strlen(rep.ext_command) : 0, "uenv");
            CHECK_STR("g21 env root", (const unsigned char*)rep.ext_root,
                      rep.ext_root != NULL ? strlen(rep.ext_root) : 0, ext2);
            foo_report_free(&rep);
        }
        run_result_free(&r);
        free(work);
    }
    free(env_value);
    free(ext2);
    free(exe_abs);
    free(ext);
    free(er);
    free(cwd);
    free(envroot);
    free(base);
}

/* ---- main ---------------------------------------------------------------- */

int main(int argc, char** argv) {
    char* temp;
    char* clean_dir;
    RunResult r;
    int i;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <jadeer.exe> <fake-extension-exe>\n", argv[0]);
        return 2;
    }
    g_jadeer = t_abs_path(argv[1]);
    g_foo = t_abs_path(argv[2]);
    if (g_jadeer == NULL || g_foo == NULL || !t_path_exists(g_jadeer) ||
        !t_path_exists(g_foo)) {
        fprintf(stderr, "error: cannot find jadeer or the fake extension executable\n");
        return 2;
    }
    temp = t_get_temp_dir();
    if (temp == NULL) {
        fprintf(stderr, "error: cannot locate the temporary directory\n");
        return 2;
    }
    g_root = xfmt("%sjadeer-cli-ext-test-%lu", temp, t_pid());
    free(temp);
    if (g_root == NULL) {
        return 2;
    }
    t_remove_tree(g_root);
    if (!t_mkdirs(g_root)) {
        fprintf(stderr, "error: cannot create temporary root %s\n", g_root);
        return 2;
    }
    g_io = path_join2(g_root, "_io");
    if (g_io == NULL || !t_mkdirs(g_io)) {
        fprintf(stderr, "error: cannot create temporary io directory\n");
        return 2;
    }

    /* Baseline: top-level help with no discoverable extension. */
    clean_dir = path_join2(g_root, "_clean");
    CHECK(t_mkdirs(clean_dir));
    if (run_jadeer(&r, clean_dir, NULL, 0, (const char* const[]){"--help"}, 1, "", 0)) {
        if (r.exit_code == 0 && r.err_len == 0 && r.out_len > 0) {
            g_clean_help = (char*)malloc(r.out_len + 1u);
            if (g_clean_help != NULL) {
                memcpy(g_clean_help, r.out, r.out_len);
                g_clean_help[r.out_len] = '\0';
                g_clean_help_len = r.out_len;
            }
        }
        run_result_free(&r);
    }
    CHECK(g_clean_help != NULL && g_clean_help_len == 2598);

    test_g01_clean_help();
    test_g17_unknown();
    test_g02_help_section();
    test_g03_g04_env_roots();
    test_g05_g06_scope();
    test_g07_argv();
    test_g08_exit_codes();
    test_g09_stdio();
    test_g10_cwd_env();
    test_g11_marker();
    test_g12_builtin_shadow();
    test_g13_exec_problems();
    test_g14_invalid_executables();
    test_g15_broken_manifests();
    test_g16_conflicts();
    test_g18_builtins_skip_discovery();
    test_g21_unicode();

    /* G-22 (Ctrl+C): a Windows console control event cannot be injected
     * reliably from an unattended test; the signal/CTRL_C handling is
     * exercised manually and the POSIX path is code-reviewed. */
    g_skips++;
    printf("SKIP G-22 Ctrl+C: Windows console control events are not injected unattended\n");

    printf("jadeer CLI extension tests: %d checks, %d failures, %d skipped\n", g_checks,
           g_failures, g_skips);
    fflush(stdout);

    if (getenv("JADEER_CLI_EXT_TEST_KEEP") == NULL) {
        t_remove_tree(g_root);
    }
    free(g_io);
    free(g_root);
    free(g_jadeer);
    free(g_foo);
    free(g_clean_help);
    (void)i;
    return g_failures == 0 ? 0 : 1;
}
