/* jadeer - unified native command line front-end for the Jadeer toolchain.
 *
 * Contracts: docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md (v1.0, schemaVersion 1) and
 *            docs/JADEER_PROJECT_COMMANDS_CONTRACT.md (v1.0, frozen).
 *
 *   jadeer new <path>
 *   jadeer init [path]
 *   jadeer build <entry.jde> [-o <out.jbc>] [--sema-root <dir>] [--diagnostics-json <path>]
 *   jadeer check <entry.jde> [--sema-root <dir>] [--json] [--diagnostics-json <path>]
 *   jadeer run   <entry.jde> [--sema-root <dir>] [--diagnostics-json <path>] [-- <program args>...]
 *   jadeer --help | -h
 *   jadeer --version
 *
 * The tool is self-contained C11.  It never links the runtime library, never
 * imports a runtime header and never starts a Rust/Node process: it drives the
 * existing native jadeer-vm with the self-hosted stage1.jbc compiler image and
 * decides success/failure exclusively from the compiler's structured
 * --diagnostics-json document (schemaVersion 1).
 *
 * Exit codes: 0 success, 1 uncaught throwable (run), 2 usage error,
 *             3 environment/toolchain/input/internal error, 4 compilation
 *             failed, 5 runtime failure (run).
 */
#if !defined(_WIN32)
/* Strict C11 (no GNU extensions) on POSIX: ask for the POSIX/XSI interfaces. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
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

#if defined(_WIN32)
#define JADEER_VM_NAME "jadeer-vm.exe"
#else
#define JADEER_VM_NAME "jadeer-vm"
#endif

#if !defined(_WIN32)
static const char* g_argv0 = "jadeer";
#endif

/* Output streams.  The real entry point leaves them NULL (stdout/stderr are
 * picked up in jcli_main); the white-box unit test points them at tmpfile(). */
static FILE* g_out = NULL;
static FILE* g_err = NULL;

/* Last OS error captured right after a failing platform call. */
static unsigned long g_os_error = 0;

/* ==========================================================================
 * Small allocation / buffer helpers
 * ========================================================================== */

static char* xstrndup(const char* s, size_t n) {
    char* p = (char*)malloc(n + 1u);
    if (p == NULL) {
        return NULL;
    }
    if (n > 0) {
        memcpy(p, s, n);
    }
    p[n] = '\0';
    return p;
}

static char* xstrdup(const char* s) {
    return xstrndup(s, strlen(s));
}

typedef struct Buf {
    char* data;
    size_t len;
    size_t cap;
    int oom;
} Buf;

static void buf_init(Buf* b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    b->oom = 0;
}

static int buf_reserve(Buf* b, size_t extra) {
    size_t need;
    size_t cap;
    char* p;
    if (b->oom) {
        return 0;
    }
    if (extra > SIZE_MAX - b->len - 2u) {
        b->oom = 1;
        return 0;
    }
    need = b->len + extra + 1u;
    if (need <= b->cap) {
        return 1;
    }
    cap = b->cap ? b->cap : 64u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    p = (char*)realloc(b->data, cap);
    if (p == NULL) {
        b->oom = 1;
        return 0;
    }
    b->data = p;
    b->cap = cap;
    return 1;
}

static void buf_append(Buf* b, const char* s, size_t n) {
    if (n == 0 || b->oom) {
        return;
    }
    if (!buf_reserve(b, n)) {
        return;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void buf_puts(Buf* b, const char* s) {
    buf_append(b, s, strlen(s));
}

static void buf_putc(Buf* b, char c) {
    buf_append(b, &c, 1u);
}

static void buf_u64(Buf* b, uint64_t v) {
    char tmp[24];
    size_t n = 0;
    do {
        tmp[n++] = (char)('0' + (unsigned)(v % 10u));
        v /= 10u;
    } while (v != 0 && n < sizeof(tmp));
    while (n > 0) {
        buf_putc(b, tmp[--n]);
    }
}

static void buf_free(Buf* b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

/* Give ownership of the buffer contents to the caller (stays NUL terminated). */
static char* buf_take(Buf* b) {
    char* p = b->data;
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    return p;
}

typedef struct StrList {
    char** items;
    size_t count;
    size_t cap;
    int oom;
} StrList;

static void sl_init(StrList* l) {
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
    l->oom = 0;
}

static void sl_push(StrList* l, char* s) {
    if (s == NULL) {
        l->oom = 1;
        return;
    }
    if (l->count == l->cap) {
        size_t nc = l->cap ? l->cap * 2u : 16u;
        char** p = (char**)realloc(l->items, nc * sizeof(char*));
        if (p == NULL) {
            free(s);
            l->oom = 1;
            return;
        }
        l->items = p;
        l->cap = nc;
    }
    l->items[l->count++] = s;
}

static void sl_free(StrList* l) {
    size_t i;
    for (i = 0; i < l->count; ++i) {
        free(l->items[i]);
    }
    free(l->items);
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

/* ==========================================================================
 * Output helpers (all diagnostics are UTF-8 bytes)
 * ========================================================================== */

static void out_write(const char* s, size_t n) {
    if (n > 0) {
        (void)fwrite(s, 1, n, g_out);
    }
}

static void out_puts(const char* s) {
    out_write(s, strlen(s));
}

static void err_printf(const char* fmt, ...) {
    char stack_buf[1024];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(stack_buf, sizeof(stack_buf), fmt, ap);
    va_end(ap);
    fputs("jadeer: error: ", g_err);
    if (n > 0 && (size_t)n < sizeof(stack_buf)) {
        (void)fwrite(stack_buf, 1, (size_t)n, g_err);
    } else if (n >= (int)sizeof(stack_buf)) {
        char* big = (char*)malloc((size_t)n + 1u);
        if (big != NULL) {
            va_start(ap, fmt);
            (void)vsnprintf(big, (size_t)n + 1u, fmt, ap);
            va_end(ap);
            (void)fwrite(big, 1, (size_t)n, g_err);
            free(big);
        }
    }
    fputc('\n', g_err);
    (void)fflush(g_err);
}

static void print_usage_error(const char* detail) {
    const char* d = (detail != NULL && detail[0] != '\0') ? detail : "invalid arguments";
    fputs("jadeer: usage error: ", g_err);
    fputs(d, g_err);
    fputc('\n', g_err);
    fputs("Try 'jadeer --help' for more information.\n", g_err);
    (void)fflush(g_err);
}

/* ==========================================================================
 * Platform abstraction (paths are UTF-8, absolute, lexically normalized,
 * using the host's native separator)
 * ========================================================================== */

static void capture_os_error(void) {
#if defined(_WIN32)
    g_os_error = (unsigned long)GetLastError();
#else
    g_os_error = (unsigned long)errno;
#endif
}

static const char* os_error_text(void) {
    static char buf[640];
#if defined(_WIN32)
    wchar_t wbuf[512];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, (DWORD)g_os_error, 0, wbuf, 512, NULL);
    if (n > 0) {
        while (n > 0 && (wbuf[n - 1] == L'\r' || wbuf[n - 1] == L'\n' || wbuf[n - 1] == L' ')) {
            n--;
        }
        wbuf[n] = L'\0';
        {
            int needed = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, NULL, 0, NULL, NULL);
            if (needed > 0 && (size_t)needed <= sizeof(buf) - 32u) {
                (void)WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, buf, needed, NULL, NULL);
                {
                    size_t l = strlen(buf);
                    (void)snprintf(buf + l, sizeof(buf) - l, " (os error %lu)", g_os_error);
                }
                return buf;
            }
        }
    }
    (void)snprintf(buf, sizeof(buf), "os error %lu", g_os_error);
#else
    (void)snprintf(buf, sizeof(buf), "%s (os error %lu)", strerror((int)g_os_error), g_os_error);
#endif
    return buf;
}

static uint64_t plat_pid(void) {
#if defined(_WIN32)
    return (uint64_t)GetCurrentProcessId();
#else
    return (uint64_t)getpid();
#endif
}

#if defined(_WIN32)
/* ---- UTF-8 <-> UTF-16 ---------------------------------------------------- */

static wchar_t* win_from_utf8(const char* s) {
    int n;
    wchar_t* w;
    if (s == NULL) {
        return NULL;
    }
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0) {
        return NULL;
    }
    w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (w == NULL) {
        return NULL;
    }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) != n) {
        free(w);
        return NULL;
    }
    return w;
}

static char* win_to_utf8(const wchar_t* w) {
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
#endif

static char* plat_get_cwd(void) {
#if defined(_WIN32)
    wchar_t* w = _wgetcwd(NULL, 0);
    char* s;
    if (w == NULL) {
        return NULL;
    }
    s = win_to_utf8(w);
    free(w);
    return s;
#else
    {
        size_t cap = 256u;
        char* buf = (char*)malloc(cap);
        if (buf == NULL) {
            return NULL;
        }
        for (;;) {
            if (getcwd(buf, cap) != NULL) {
                return buf;
            }
            if (errno != ERANGE || cap > (size_t)1u << 20) {
                free(buf);
                return NULL;
            }
            cap *= 2u;
            {
                char* grown = (char*)realloc(buf, cap);
                if (grown == NULL) {
                    free(buf);
                    return NULL;
                }
                buf = grown;
            }
        }
    }
#endif
}

static char* plat_get_exe_path(void) {
#if defined(_WIN32)
    DWORD cap = 512;
    for (;;) {
        wchar_t* w = (wchar_t*)malloc((size_t)cap * sizeof(wchar_t));
        DWORD n;
        if (w == NULL) {
            return NULL;
        }
        SetLastError(0);
        n = GetModuleFileNameW(NULL, w, cap);
        if (n == 0) {
            free(w);
            return NULL;
        }
        if (n >= cap - 1u && GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
            free(w);
            if (cap > 32768u) {
                return NULL;
            }
            cap *= 2u;
            continue;
        }
        {
            char* s = win_to_utf8(w);
            free(w);
            return s;
        }
    }
#else
    char buf[4096];
#if defined(__linux__)
    {
        ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1u);
        if (n > 0) {
            buf[n] = '\0';
            return xstrdup(buf);
        }
    }
#endif
    {
        const char* slash = (g_argv0 != NULL) ? strchr(g_argv0, '/') : NULL;
        if (slash != NULL) {
#ifdef PATH_MAX
            char resolved[PATH_MAX];
#else
            char resolved[4096];
#endif
            if (realpath(g_argv0, resolved) != NULL) {
                return xstrdup(resolved);
            }
        }
    }
    {
        const char* path_env = getenv("PATH");
        const char* base = (g_argv0 != NULL) ? g_argv0 : "jadeer";
        if (path_env != NULL) {
            const char* p = path_env;
            while (*p != '\0') {
                const char* q = p;
                while (*q != '\0' && *q != ':') {
                    q++;
                }
                if (q > p) {
                    char* cand = (char*)malloc((size_t)(q - p) + 1u + strlen(base) + 1u);
                    if (cand != NULL) {
                        memcpy(cand, p, (size_t)(q - p));
                        cand[q - p] = '/';
                        strcpy(cand + (q - p) + 1, base);
                        if (access(cand, X_OK) == 0) {
                            return cand;
                        }
                        free(cand);
                    }
                }
                if (*q == '\0') {
                    break;
                }
                p = q + 1;
            }
        }
    }
    return NULL;
#endif
}

static char* plat_get_temp_dir(void) {
#if defined(_WIN32)
    wchar_t tmp[32768];
    DWORD n = GetTempPathW(32768u, tmp);
    if (n == 0 || n >= 32768u) {
        return NULL;
    }
    return win_to_utf8(tmp);
#else
    const char* t = getenv("TMPDIR");
    if (t == NULL || t[0] == '\0') {
        t = "/tmp";
    }
    return xstrdup(t);
#endif
}

static char* plat_getenv_utf8(const char* name) {
#if defined(_WIN32)
    wchar_t* wn = win_from_utf8(name);
    DWORD n;
    wchar_t* wb;
    char* r;
    if (wn == NULL) {
        return NULL;
    }
    n = GetEnvironmentVariableW(wn, NULL, 0);
    if (n == 0) {
        free(wn);
        return NULL;
    }
    wb = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (wb == NULL) {
        free(wn);
        return NULL;
    }
    if (GetEnvironmentVariableW(wn, wb, n) != n - 1u) {
        free(wb);
        free(wn);
        return NULL;
    }
    r = win_to_utf8(wb);
    free(wb);
    free(wn);
    return r;
#else
    const char* v = getenv(name);
    if (v == NULL) {
        return NULL;
    }
    return xstrdup(v);
#endif
}

static bool plat_path_exists(const char* path) {
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    DWORD a;
    if (w == NULL) {
        return false;
    }
    a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return stat(path, &st) == 0;
#endif
}

static bool plat_is_regular_file(const char* path) {
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    DWORD a;
    if (w == NULL) {
        return false;
    }
    a = GetFileAttributesW(w);
    free(w);
    if (a == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    return (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

static bool plat_is_directory(const char* path) {
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    DWORD a;
    if (w == NULL) {
        return false;
    }
    a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static bool plat_file_readable(const char* path) {
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    HANDLE h;
    if (w == NULL) {
        return false;
    }
    h = CreateFileW(w, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    CloseHandle(h);
    return true;
#else
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    (void)close(fd);
    return true;
#endif
}

static bool plat_dir_readable(const char* dir) {
#if defined(_WIN32)
    Buf b;
    wchar_t* w;
    HANDLE h;
    WIN32_FIND_DATAW fd;
    buf_init(&b);
    buf_puts(&b, dir);
    if (b.len > 0 && b.data[b.len - 1] != '\\') {
        buf_putc(&b, '\\');
    }
    buf_puts(&b, "*");
    if (b.oom) {
        buf_free(&b);
        return false;
    }
    w = win_from_utf8(b.data);
    buf_free(&b);
    if (w == NULL) {
        return false;
    }
    h = FindFirstFileW(w, &fd);
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    (void)FindClose(h);
    return true;
#else
    DIR* d = opendir(dir);
    if (d == NULL) {
        return false;
    }
    (void)closedir(d);
    return true;
#endif
}

static bool plat_startable_file(const char* path) {
    if (!plat_is_regular_file(path)) {
        return false;
    }
#if defined(_WIN32)
    return true;
#else
    return access(path, X_OK) == 0;
#endif
}

static bool plat_file_has_bytes(const char* path) {
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    HANDLE h;
    LARGE_INTEGER sz;
    if (w == NULL) {
        return false;
    }
    h = CreateFileW(w, FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    if (!GetFileSizeEx(h, &sz)) {
        (void)CloseHandle(h);
        return false;
    }
    (void)CloseHandle(h);
    return sz.QuadPart > 0;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
#endif
}

static bool plat_mkdir(const char* path) {
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    BOOL ok;
    if (w == NULL) {
        return false;
    }
    ok = CreateDirectoryW(w, NULL);
    if (!ok) {
        capture_os_error();
    }
    free(w);
    return ok != 0;
#else
    if (mkdir(path, 0700) != 0) {
        capture_os_error();
        return false;
    }
    return true;
#endif
}

static void plat_remove_file(const char* path) {
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    if (w != NULL) {
        (void)DeleteFileW(w);
        free(w);
    }
#else
    (void)unlink(path);
#endif
}

static void plat_remove_dir(const char* path) {
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    if (w != NULL) {
        (void)RemoveDirectoryW(w);
        free(w);
    }
#else
    (void)rmdir(path);
#endif
}

static bool plat_move_replace(const char* src, const char* dst) {
#if defined(_WIN32)
    wchar_t* ws = win_from_utf8(src);
    wchar_t* wd = win_from_utf8(dst);
    BOOL ok = 0;
    if (ws != NULL && wd != NULL) {
        ok = MoveFileExW(ws, wd, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!ok) {
            capture_os_error();
        }
    }
    free(ws);
    free(wd);
    return ok != 0;
#else
    if (rename(src, dst) != 0) {
        capture_os_error();
        return false;
    }
    return true;
#endif
}

/* Create a NEW file (fails when the path already exists) and write all bytes. */
static bool plat_write_new_file(const char* path, const unsigned char* data, size_t len) {
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    HANDLE h;
    size_t off = 0;
    bool ok = true;
    if (w == NULL) {
        return false;
    }
    h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        capture_os_error();
        free(w);
        return false;
    }
    free(w);
    while (off < len) {
        size_t left = len - off;
        DWORD chunk = (DWORD)(left > 0x40000000u ? 0x40000000u : left);
        DWORD wrote = 0;
        if (!WriteFile(h, data + off, chunk, &wrote, NULL) || wrote == 0) {
            if (ok) {
                capture_os_error();
            }
            ok = false;
            break;
        }
        off += (size_t)wrote;
    }
    if (ok) {
        if (!FlushFileBuffers(h)) {
            capture_os_error();
            ok = false;
        }
    }
    (void)CloseHandle(h);
    if (!ok) {
        plat_remove_file(path);
    }
    return ok;
#else
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
    size_t off = 0;
    if (fd < 0) {
        capture_os_error();
        return false;
    }
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            capture_os_error();
            (void)close(fd);
            (void)unlink(path);
            return false;
        }
        if (n == 0) {
            g_os_error = 0;
            (void)close(fd);
            (void)unlink(path);
            return false;
        }
        off += (size_t)n;
    }
    if (close(fd) != 0) {
        capture_os_error();
        (void)unlink(path);
        return false;
    }
    return true;
#endif
}

/* Read a whole regular file into a NUL terminated buffer. */
static bool plat_read_file(const char* path, unsigned char** out_data, size_t* out_len) {
    *out_data = NULL;
    *out_len = 0;
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    HANDLE h;
    LARGE_INTEGER sz;
    unsigned char* buf;
    size_t total;
    size_t off = 0;
    if (w == NULL) {
        return false;
    }
    h = CreateFileW(w, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        capture_os_error();
        free(w);
        return false;
    }
    free(w);
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 ||
        (uint64_t)sz.QuadPart > (uint64_t)SIZE_MAX - 2u) {
        (void)CloseHandle(h);
        return false;
    }
    total = (size_t)sz.QuadPart;
    buf = (unsigned char*)malloc(total + 1u);
    if (buf == NULL) {
        (void)CloseHandle(h);
        return false;
    }
    while (off < total) {
        size_t left = total - off;
        DWORD chunk = (DWORD)(left > 0x40000000u ? 0x40000000u : left);
        DWORD got = 0;
        if (!ReadFile(h, buf + off, chunk, &got, NULL) || got == 0) {
            free(buf);
            (void)CloseHandle(h);
            return false;
        }
        off += (size_t)got;
    }
    (void)CloseHandle(h);
    buf[total] = 0;
    *out_data = buf;
    *out_len = total;
    return true;
#else
    int fd = open(path, O_RDONLY);
    struct stat st;
    unsigned char* buf;
    size_t total;
    size_t off = 0;
    if (fd < 0) {
        capture_os_error();
        return false;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        capture_os_error();
        (void)close(fd);
        return false;
    }
    total = (size_t)st.st_size;
    buf = (unsigned char*)malloc(total + 1u);
    if (buf == NULL) {
        (void)close(fd);
        return false;
    }
    while (off < total) {
        ssize_t n = read(fd, buf + off, total - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            (void)close(fd);
            return false;
        }
        if (n == 0) {
            break;
        }
        off += (size_t)n;
    }
    (void)close(fd);
    buf[off] = 0;
    *out_data = buf;
    *out_len = off;
    return true;
#endif
}

/* ---- Lexical path normalization ----------------------------------------- */

#if defined(_WIN32)

static bool win_alpha(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/* Length of the root prefix of a normalized absolute Windows path:
 *   "C:\..."           -> 3
 *   "\\server\share..."-> index of the '\' after the share (or the full length
 *                         when the buffer is the bare UNC root). */
static size_t win_root_len(const char* p) {
    if (win_alpha(p[0]) && p[1] == ':' && p[2] == '\\') {
        return 3u;
    }
    if (p[0] == '\\' && p[1] == '\\') {
        const char* q = p + 2;
        const char* s = strchr(q, '\\');
        const char* t;
        if (s == NULL || s == q) {
            return strlen(p);
        }
        t = strchr(s + 1, '\\');
        if (t == NULL || t == s + 1) {
            return strlen(p);
        }
        return (size_t)(t - p);
    }
    return 0u;
}

static void win_pop_component(Buf* b) {
    size_t rl = win_root_len(b->data);
    size_t i;
    if (b->len <= rl) {
        return;
    }
    i = b->len;
    while (i > rl && b->data[i - 1] != '\\') {
        i--;
    }
    if (i == rl) {
        b->len = rl;
        b->data[rl] = '\0';
    } else {
        b->len = i - 1u;
        b->data[i - 1u] = '\0';
    }
}

static char* win_normalize(const char* cwd, const char* path) {
    Buf out;
    const char* p = path;
    const char* comps;
    buf_init(&out);
    if (win_alpha(p[0]) && p[1] == ':') {
        buf_putc(&out, p[0]);
        buf_putc(&out, ':');
        buf_putc(&out, '\\');
        comps = p + 2;
        if (*comps == '\\' || *comps == '/') {
            comps++;
        }
    } else if (p[0] == '\\' && p[1] == '\\') {
        const char* q = p + 2;
        const char* s = strchr(q, '\\');
        if (s == NULL || s == q) {
            buf_puts(&out, "\\\\");
            buf_puts(&out, q);
            comps = "";
        } else {
            const char* t = strchr(s + 1, '\\');
            const char* share_end = (t != NULL) ? t : s + 1 + strlen(s + 1);
            buf_puts(&out, "\\\\");
            buf_append(&out, q, (size_t)(share_end - q));
            comps = (t != NULL) ? t + 1 : share_end;
        }
    } else if (p[0] == '\\' || p[0] == '/') {
        /* Root-relative: the root of the current drive (or of the current UNC share). */
        if (cwd[0] == '\\' && cwd[1] == '\\') {
            buf_append(&out, cwd, win_root_len(cwd));
        } else {
            buf_putc(&out, cwd[0]);
            buf_putc(&out, ':');
            buf_putc(&out, '\\');
        }
        comps = p + 1;
        if (*comps == '\\' || *comps == '/') {
            comps++;
        }
    } else {
        buf_puts(&out, cwd);
        comps = p;
    }
    while (*comps != '\0') {
        const char* s = comps;
        size_t n;
        while (*comps != '\0' && *comps != '\\' && *comps != '/') {
            comps++;
        }
        n = (size_t)(comps - s);
        if (*comps != '\0') {
            comps++;
        }
        if (n == 0 || (n == 1 && s[0] == '.')) {
            continue;
        }
        if (n == 2 && s[0] == '.' && s[1] == '.') {
            win_pop_component(&out);
            continue;
        }
        if (out.len > 0 && out.data[out.len - 1] != '\\') {
            buf_putc(&out, '\\');
        }
        buf_append(&out, s, n);
    }
    if (out.oom || out.data == NULL) {
        buf_free(&out);
        return NULL;
    }
    return buf_take(&out);
}

static bool win_parent(char* p) {
    size_t rl = win_root_len(p);
    size_t len = strlen(p);
    size_t i;
    if (len <= rl) {
        return false;
    }
    i = len;
    while (i > 0 && p[i - 1] != '\\') {
        i--;
    }
    if (i - 1u < rl) {
        p[rl] = '\0';
        return true;
    }
    p[i - 1u] = '\0';
    return true;
}

static char* win_dirname(const char* p) {
    size_t rl = win_root_len(p);
    size_t len = strlen(p);
    size_t i;
    if (len <= rl) {
        return xstrdup(p);
    }
    i = len;
    while (i > 0 && p[i - 1] != '\\') {
        i--;
    }
    if (i == 0) {
        return xstrdup(p);
    }
    if (i - 1u < rl) {
        return xstrndup(p, rl);
    }
    return xstrndup(p, i - 1u);
}

#else

static char* posix_normalize(const char* cwd, const char* path) {
    Buf out;
    const char* p = path;
    const char* comps;
    buf_init(&out);
    if (p[0] == '/') {
        buf_putc(&out, '/');
        comps = p + 1;
    } else {
        buf_puts(&out, cwd);
        comps = p;
    }
    while (*comps != '\0') {
        const char* s = comps;
        size_t n;
        while (*comps != '\0' && *comps != '/') {
            comps++;
        }
        n = (size_t)(comps - s);
        if (*comps == '/') {
            comps++;
        }
        if (n == 0 || (n == 1 && s[0] == '.')) {
            continue;
        }
        if (n == 2 && s[0] == '.' && s[1] == '.') {
            if (out.len > 1) {
                while (out.len > 1 && out.data[out.len - 1] != '/') {
                    out.len--;
                }
                if (out.len > 1) {
                    out.len--;
                }
                out.data[out.len] = '\0';
            }
            continue;
        }
        if (out.len > 0 && out.data[out.len - 1] != '/') {
            buf_putc(&out, '/');
        }
        buf_append(&out, s, n);
    }
    if (out.len == 0) {
        buf_putc(&out, '/');
    }
    if (out.oom || out.data == NULL) {
        buf_free(&out);
        return NULL;
    }
    return buf_take(&out);
}

static bool posix_parent(char* p) {
    size_t len = strlen(p);
    size_t i;
    if (len <= 1) {
        return false;
    }
    i = len;
    while (i > 0 && p[i - 1] != '/') {
        i--;
    }
    if (i <= 1) {
        p[1] = '\0';
        return true;
    }
    p[i - 1u] = '\0';
    return true;
}

static char* posix_dirname(const char* p) {
    size_t len = strlen(p);
    size_t i;
    if (len <= 1) {
        return xstrdup("/");
    }
    i = len;
    while (i > 0 && p[i - 1] != '/') {
        i--;
    }
    if (i <= 1) {
        return xstrdup("/");
    }
    return xstrndup(p, i - 1u);
}

#endif

/* Lexically normalize `path` (relative to cwd) into an absolute native path. */
static char* normalize_abs(const char* cwd, const char* path) {
#if defined(_WIN32)
    return win_normalize(cwd, path);
#else
    return posix_normalize(cwd, path);
#endif
}

static bool path_parent_inplace(char* p) {
#if defined(_WIN32)
    return win_parent(p);
#else
    return posix_parent(p);
#endif
}

static char* path_dirname(const char* p) {
#if defined(_WIN32)
    return win_dirname(p);
#else
    return posix_dirname(p);
#endif
}

static char* path_parent_new(const char* p) {
    char* q = xstrdup(p);
    if (q == NULL) {
        return NULL;
    }
    if (!path_parent_inplace(q)) {
        free(q);
        return NULL;
    }
    return q;
}

static char* path_join(const char* dir, const char* name) {
    Buf out;
    buf_init(&out);
    buf_puts(&out, dir);
    if (out.len > 0) {
#if defined(_WIN32)
        if (out.data[out.len - 1] != '\\' && out.data[out.len - 1] != '/') {
            buf_putc(&out, '\\');
        }
#else
        if (out.data[out.len - 1] != '/') {
            buf_putc(&out, '/');
        }
#endif
    }
    buf_puts(&out, name);
    if (out.oom) {
        buf_free(&out);
        return NULL;
    }
    return buf_take(&out);
}

/* Host filesystem path equality: case-insensitive on Windows. */
static bool path_equal(const char* a, const char* b) {
#if defined(_WIN32)
    wchar_t* wa = win_from_utf8(a);
    wchar_t* wb = win_from_utf8(b);
    int r;
    if (wa == NULL || wb == NULL) {
        free(wa);
        free(wb);
        return strcmp(a, b) == 0;
    }
    r = CompareStringOrdinal(wa, -1, wb, -1, TRUE);
    free(wa);
    free(wb);
    return r == CSTR_EQUAL;
#else
    return strcmp(a, b) == 0;
#endif
}

/* ==========================================================================
 * Strict JSON (RFC 8259) parser producing a small DOM
 * ========================================================================== */

typedef struct JStr {
    char* data;
    size_t len;
} JStr;

typedef enum JsonType {
    JSON_NULL = 0,
    JSON_TRUE,
    JSON_FALSE,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT
} JsonType;

typedef struct JsonValue JsonValue;
struct JsonValue {
    JsonType type;
    union {
        struct {
            bool is_int;
            long long integer;
        } number;
        JStr string;
        struct {
            JsonValue** items;
            size_t count;
        } array;
        struct {
            JStr* keys;
            JsonValue** values;
            size_t count;
        } object;
    } as;
};

typedef struct JsonParser {
    const unsigned char* src;
    size_t len;
    size_t pos;
    int depth;
    char* err;
    size_t err_cap;
    int failed;
} JsonParser;

static void jp_fail(JsonParser* p, const char* msg) {
    if (!p->failed) {
        p->failed = 1;
        if (p->err != NULL && p->err_cap > 0) {
            (void)snprintf(p->err, p->err_cap, "%s (at byte %lu)", msg, (unsigned long)p->pos);
        }
    }
}

static void jp_skip_ws(JsonParser* p) {
    while (p->pos < p->len) {
        unsigned char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            p->pos++;
        } else {
            break;
        }
    }
}

static int hex_digit(unsigned char c) {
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

/* Length of a valid UTF-8 sequence at s (avail bytes), or 0 when invalid. */
static size_t utf8_seq_len(const unsigned char* s, size_t avail) {
    unsigned char c = s[0];
    size_t n;
    unsigned int cp;
    size_t i;
    if (c < 0x80u) {
        return 1u;
    }
    if ((c & 0xE0u) == 0xC0u) {
        n = 2u;
        cp = (unsigned int)(c & 0x1Fu);
        if (cp < 2u) {
            return 0u;
        }
    } else if ((c & 0xF0u) == 0xE0u) {
        n = 3u;
        cp = (unsigned int)(c & 0x0Fu);
    } else if ((c & 0xF8u) == 0xF0u) {
        n = 4u;
        cp = (unsigned int)(c & 0x07u);
        if (cp > 4u) {
            return 0u;
        }
    } else {
        return 0u;
    }
    if (avail < n) {
        return 0u;
    }
    for (i = 1u; i < n; ++i) {
        if ((s[i] & 0xC0u) != 0x80u) {
            return 0u;
        }
        cp = (cp << 6) | (unsigned int)(s[i] & 0x3Fu);
    }
    if (n == 3u && cp < 0x800u) {
        return 0u;
    }
    if (n == 4u && cp < 0x10000u) {
        return 0u;
    }
    if (cp > 0x10FFFFu) {
        return 0u;
    }
    if (cp >= 0xD800u && cp <= 0xDFFFu) {
        return 0u;
    }
    return n;
}

static void buf_append_codepoint(Buf* b, unsigned int cp) {
    char t[4];
    size_t n;
    if (cp < 0x80u) {
        t[0] = (char)cp;
        n = 1u;
    } else if (cp < 0x800u) {
        t[0] = (char)(0xC0u | (cp >> 6));
        t[1] = (char)(0x80u | (cp & 0x3Fu));
        n = 2u;
    } else if (cp < 0x10000u) {
        t[0] = (char)(0xE0u | (cp >> 12));
        t[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        t[2] = (char)(0x80u | (cp & 0x3Fu));
        n = 3u;
    } else {
        t[0] = (char)(0xF0u | (cp >> 18));
        t[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        t[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        t[3] = (char)(0x80u | (cp & 0x3Fu));
        n = 4u;
    }
    buf_append(b, t, n);
}

static bool jp_hex4(JsonParser* p, unsigned int* out) {
    unsigned int v = 0;
    int i;
    if (p->len - p->pos < 4u) {
        jp_fail(p, "truncated \\u escape");
        return false;
    }
    for (i = 0; i < 4; ++i) {
        int h = hex_digit(p->src[p->pos + (size_t)i]);
        if (h < 0) {
            jp_fail(p, "invalid \\u escape");
            return false;
        }
        v = (v << 4) | (unsigned int)h;
    }
    p->pos += 4u;
    *out = v;
    return true;
}

static bool jp_parse_string(JsonParser* p, JStr* out) {
    Buf b;
    out->data = NULL;
    out->len = 0;
    if (p->pos >= p->len || p->src[p->pos] != '"') {
        jp_fail(p, "expected string");
        return false;
    }
    p->pos++;
    buf_init(&b);
    for (;;) {
        unsigned char c;
        if (p->pos >= p->len) {
            jp_fail(p, "unterminated string");
            buf_free(&b);
            return false;
        }
        c = p->src[p->pos];
        if (c == '"') {
            p->pos++;
            break;
        }
        if (c == '\\') {
            p->pos++;
            if (p->pos >= p->len) {
                jp_fail(p, "unterminated escape");
                buf_free(&b);
                return false;
            }
            c = p->src[p->pos++];
            switch (c) {
                case '"':
                    buf_putc(&b, '"');
                    break;
                case '\\':
                    buf_putc(&b, '\\');
                    break;
                case '/':
                    buf_putc(&b, '/');
                    break;
                case 'b':
                    buf_putc(&b, '\b');
                    break;
                case 'f':
                    buf_putc(&b, '\f');
                    break;
                case 'n':
                    buf_putc(&b, '\n');
                    break;
                case 'r':
                    buf_putc(&b, '\r');
                    break;
                case 't':
                    buf_putc(&b, '\t');
                    break;
                case 'u': {
                    unsigned int cp = 0;
                    if (!jp_hex4(p, &cp)) {
                        buf_free(&b);
                        return false;
                    }
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        unsigned int lo = 0;
                        if (p->pos + 1u >= p->len || p->src[p->pos] != '\\' ||
                            p->src[p->pos + 1u] != 'u') {
                            jp_fail(p, "unpaired high surrogate");
                            buf_free(&b);
                            return false;
                        }
                        p->pos += 2u;
                        if (!jp_hex4(p, &lo)) {
                            buf_free(&b);
                            return false;
                        }
                        if (lo < 0xDC00u || lo > 0xDFFFu) {
                            jp_fail(p, "invalid low surrogate");
                            buf_free(&b);
                            return false;
                        }
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        jp_fail(p, "unpaired low surrogate");
                        buf_free(&b);
                        return false;
                    }
                    buf_append_codepoint(&b, cp);
                    break;
                }
                default:
                    jp_fail(p, "invalid escape sequence");
                    buf_free(&b);
                    return false;
            }
        } else if (c < 0x20u) {
            jp_fail(p, "unescaped control character in string");
            buf_free(&b);
            return false;
        } else if (c < 0x80u) {
            buf_putc(&b, (char)c);
            p->pos++;
        } else {
            size_t n = utf8_seq_len(p->src + p->pos, p->len - p->pos);
            if (n == 0u) {
                jp_fail(p, "invalid UTF-8 in string");
                buf_free(&b);
                return false;
            }
            buf_append(&b, (const char*)(p->src + p->pos), n);
            p->pos += n;
        }
        if (b.oom) {
            jp_fail(p, "out of memory");
            buf_free(&b);
            return false;
        }
    }
    if (b.data == NULL) {
        b.data = (char*)malloc(1u);
        if (b.data == NULL) {
            jp_fail(p, "out of memory");
            return false;
        }
        b.data[0] = '\0';
    }
    out->len = b.len;
    out->data = buf_take(&b);
    return true;
}

static bool jp_is_digit(unsigned char c) {
    return c >= '0' && c <= '9';
}

static bool jp_parse_number(JsonParser* p, JsonValue* v) {
    size_t int_start;
    size_t int_end;
    bool is_int = true;
    bool neg = false;
    v->type = JSON_NUMBER;
    v->as.number.is_int = false;
    v->as.number.integer = 0;
    if (p->pos >= p->len) {
        jp_fail(p, "invalid number");
        return false;
    }
    if (p->src[p->pos] == '-') {
        neg = true;
        p->pos++;
    }
    int_start = p->pos;
    if (p->pos >= p->len) {
        jp_fail(p, "invalid number");
        return false;
    }
    if (p->src[p->pos] == '0') {
        p->pos++;
    } else if (p->src[p->pos] >= '1' && p->src[p->pos] <= '9') {
        p->pos++;
        while (p->pos < p->len && jp_is_digit(p->src[p->pos])) {
            p->pos++;
        }
    } else {
        jp_fail(p, "invalid number");
        return false;
    }
    int_end = p->pos;
    if (int_end - int_start > 1u && p->src[int_start] == '0') {
        jp_fail(p, "leading zero in number");
        return false;
    }
    if (p->pos < p->len && p->src[p->pos] == '.') {
        is_int = false;
        p->pos++;
        if (p->pos >= p->len || !jp_is_digit(p->src[p->pos])) {
            jp_fail(p, "invalid fraction in number");
            return false;
        }
        while (p->pos < p->len && jp_is_digit(p->src[p->pos])) {
            p->pos++;
        }
    }
    if (p->pos < p->len && (p->src[p->pos] == 'e' || p->src[p->pos] == 'E')) {
        is_int = false;
        p->pos++;
        if (p->pos < p->len && (p->src[p->pos] == '+' || p->src[p->pos] == '-')) {
            p->pos++;
        }
        if (p->pos >= p->len || !jp_is_digit(p->src[p->pos])) {
            jp_fail(p, "invalid exponent in number");
            return false;
        }
        while (p->pos < p->len && jp_is_digit(p->src[p->pos])) {
            p->pos++;
        }
    }
    if (is_int) {
        uint64_t mag = 0;
        bool overflow = false;
        size_t i;
        for (i = int_start; i < int_end; ++i) {
            unsigned int d = (unsigned int)(p->src[i] - '0');
            if (mag > (UINT64_MAX - d) / 10u) {
                overflow = true;
                break;
            }
            mag = mag * 10u + d;
        }
        if (!overflow) {
            if (neg) {
                if (mag <= (uint64_t)INT64_MAX + 1u) {
                    v->as.number.is_int = true;
                    v->as.number.integer =
                        (mag == (uint64_t)INT64_MAX + 1u) ? INT64_MIN : -(long long)mag;
                }
            } else if (mag <= (uint64_t)INT64_MAX) {
                v->as.number.is_int = true;
                v->as.number.integer = (long long)mag;
            }
        }
    }
    return true;
}

static void json_free(JsonValue* v) {
    size_t i;
    if (v == NULL) {
        return;
    }
    switch (v->type) {
        case JSON_STRING:
            free(v->as.string.data);
            break;
        case JSON_ARRAY:
            for (i = 0; i < v->as.array.count; ++i) {
                json_free(v->as.array.items[i]);
            }
            free(v->as.array.items);
            break;
        case JSON_OBJECT:
            for (i = 0; i < v->as.object.count; ++i) {
                free(v->as.object.keys[i].data);
                json_free(v->as.object.values[i]);
            }
            free(v->as.object.keys);
            free(v->as.object.values);
            break;
        default:
            break;
    }
    free(v);
}

static bool jp_parse_value(JsonParser* p, JsonValue** out);

static bool jp_parse_array(JsonParser* p, JsonValue* v) {
    JsonValue** items = NULL;
    size_t count = 0;
    size_t cap = 0;
    v->type = JSON_ARRAY;
    v->as.array.items = NULL;
    v->as.array.count = 0;
    p->pos++; /* '[' */
    jp_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == ']') {
        p->pos++;
        return true;
    }
    for (;;) {
        JsonValue* item = NULL;
        jp_skip_ws(p);
        if (!jp_parse_value(p, &item)) {
            goto fail;
        }
        if (count == cap) {
            size_t nc = cap ? cap * 2u : 8u;
            JsonValue** grown = (JsonValue**)realloc(items, nc * sizeof(JsonValue*));
            if (grown == NULL) {
                json_free(item);
                jp_fail(p, "out of memory");
                goto fail;
            }
            items = grown;
            cap = nc;
        }
        items[count++] = item;
        jp_skip_ws(p);
        if (p->pos >= p->len) {
            jp_fail(p, "unterminated array");
            goto fail;
        }
        if (p->src[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->src[p->pos] == ']') {
            p->pos++;
            break;
        }
        jp_fail(p, "expected ',' or ']' in array");
        goto fail;
    }
    v->as.array.items = items;
    v->as.array.count = count;
    return true;
fail:
    {
        size_t i;
        for (i = 0; i < count; ++i) {
            json_free(items[i]);
        }
        free(items);
    }
    return false;
}

static bool jp_parse_object(JsonParser* p, JsonValue* v) {
    JStr* keys = NULL;
    JsonValue** values = NULL;
    size_t count = 0;
    size_t cap = 0;
    v->type = JSON_OBJECT;
    v->as.object.keys = NULL;
    v->as.object.values = NULL;
    v->as.object.count = 0;
    p->pos++; /* '{' */
    jp_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == '}') {
        p->pos++;
        return true;
    }
    for (;;) {
        JStr key;
        JsonValue* val = NULL;
        size_t i;
        key.data = NULL;
        key.len = 0;
        jp_skip_ws(p);
        if (!jp_parse_string(p, &key)) {
            goto fail;
        }
        for (i = 0; i < count; ++i) {
            if (keys[i].len == key.len &&
                (key.len == 0 || memcmp(keys[i].data, key.data, key.len) == 0)) {
                free(key.data);
                jp_fail(p, "duplicate object key");
                goto fail;
            }
        }
        jp_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ':') {
            free(key.data);
            jp_fail(p, "expected ':' after object key");
            goto fail;
        }
        p->pos++;
        jp_skip_ws(p);
        if (!jp_parse_value(p, &val)) {
            free(key.data);
            goto fail;
        }
        if (count == cap) {
            size_t nc = cap ? cap * 2u : 8u;
            JStr* gk = (JStr*)realloc(keys, nc * sizeof(JStr));
            JsonValue** gv;
            if (gk == NULL) {
                free(key.data);
                json_free(val);
                jp_fail(p, "out of memory");
                goto fail;
            }
            keys = gk;
            gv = (JsonValue**)realloc(values, nc * sizeof(JsonValue*));
            if (gv == NULL) {
                free(key.data);
                json_free(val);
                jp_fail(p, "out of memory");
                goto fail;
            }
            values = gv;
            cap = nc;
        }
        keys[count] = key;
        values[count] = val;
        count++;
        jp_skip_ws(p);
        if (p->pos >= p->len) {
            jp_fail(p, "unterminated object");
            goto fail;
        }
        if (p->src[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->src[p->pos] == '}') {
            p->pos++;
            break;
        }
        jp_fail(p, "expected ',' or '}' in object");
        goto fail;
    }
    v->as.object.keys = keys;
    v->as.object.values = values;
    v->as.object.count = count;
    return true;
fail:
    {
        size_t i;
        for (i = 0; i < count; ++i) {
            free(keys[i].data);
            json_free(values[i]);
        }
        free(keys);
        free(values);
    }
    return false;
}

static bool jp_parse_value(JsonParser* p, JsonValue** out) {
    JsonValue* v;
    *out = NULL;
    jp_skip_ws(p);
    if (p->pos >= p->len) {
        jp_fail(p, "unexpected end of JSON input");
        return false;
    }
    if (p->depth >= 256) {
        jp_fail(p, "JSON nesting too deep");
        return false;
    }
    v = (JsonValue*)calloc(1, sizeof(JsonValue));
    if (v == NULL) {
        jp_fail(p, "out of memory");
        return false;
    }
    switch (p->src[p->pos]) {
        case '{':
            p->depth++;
            if (!jp_parse_object(p, v)) {
                p->depth--;
                free(v);
                return false;
            }
            p->depth--;
            break;
        case '[':
            p->depth++;
            if (!jp_parse_array(p, v)) {
                p->depth--;
                free(v);
                return false;
            }
            p->depth--;
            break;
        case '"':
            v->type = JSON_STRING;
            if (!jp_parse_string(p, &v->as.string)) {
                free(v);
                return false;
            }
            break;
        case 't':
            if (p->len - p->pos >= 4u && memcmp(p->src + p->pos, "true", 4u) == 0) {
                p->pos += 4u;
                v->type = JSON_TRUE;
            } else {
                jp_fail(p, "invalid literal");
                free(v);
                return false;
            }
            break;
        case 'f':
            if (p->len - p->pos >= 5u && memcmp(p->src + p->pos, "false", 5u) == 0) {
                p->pos += 5u;
                v->type = JSON_FALSE;
            } else {
                jp_fail(p, "invalid literal");
                free(v);
                return false;
            }
            break;
        case 'n':
            if (p->len - p->pos >= 4u && memcmp(p->src + p->pos, "null", 4u) == 0) {
                p->pos += 4u;
                v->type = JSON_NULL;
            } else {
                jp_fail(p, "invalid literal");
                free(v);
                return false;
            }
            break;
        default:
            if (p->src[p->pos] == '-' || jp_is_digit(p->src[p->pos])) {
                if (!jp_parse_number(p, v)) {
                    free(v);
                    return false;
                }
            } else {
                jp_fail(p, "unexpected character in JSON value");
                free(v);
                return false;
            }
            break;
    }
    *out = v;
    return true;
}

static bool json_parse(const unsigned char* data, size_t len, JsonValue** out_root,
                       char* err, size_t err_cap) {
    JsonParser p;
    JsonValue* root = NULL;
    if (err != NULL && err_cap > 0) {
        err[0] = '\0';
    }
    if (len >= 3u && data[0] == 0xEFu && data[1] == 0xBBu && data[2] == 0xBFu) {
        if (err != NULL && err_cap > 0) {
            (void)snprintf(err, err_cap, "unexpected UTF-8 BOM");
        }
        return false;
    }
    p.src = data;
    p.len = len;
    p.pos = 0;
    p.depth = 0;
    p.err = err;
    p.err_cap = err_cap;
    p.failed = 0;
    jp_skip_ws(&p);
    if (!jp_parse_value(&p, &root)) {
        return false;
    }
    jp_skip_ws(&p);
    if (p.pos != p.len) {
        jp_fail(&p, "trailing data after JSON document");
        json_free(root);
        return false;
    }
    *out_root = root;
    return true;
}

/* ---- DOM accessors ------------------------------------------------------- */

static const JsonValue* obj_get(const JsonValue* obj, const char* key) {
    size_t i;
    size_t n;
    if (obj == NULL || obj->type != JSON_OBJECT) {
        return NULL;
    }
    n = strlen(key);
    for (i = 0; i < obj->as.object.count; ++i) {
        const JStr* k = &obj->as.object.keys[i];
        if (k->len == n && (n == 0 || memcmp(k->data, key, n) == 0)) {
            return obj->as.object.values[i];
        }
    }
    return NULL;
}

static bool jstr_is(const JStr* s, const char* lit) {
    size_t n = strlen(lit);
    return s->len == n && (n == 0 || memcmp(s->data, lit, n) == 0);
}

static bool jv_is_string(const JsonValue* v) {
    return v != NULL && v->type == JSON_STRING;
}

/* Parsed project manifest (`jadeer.json`).  The nearest manifest at or above
 * a starting directory wins.  Optional fields:
 *   $schema, name, description, semaRoot, entry,
 *   build.outDir, build.artifactName, run.maxSteps
 * Unknown fields are ignored for forward compatibility. */
typedef struct ProjectManifest {
    bool found;
    char* dir;                   /* manifest directory, absolute */
    char* sema_abs;              /* resolved semaRoot (default: dir) */
    char* entry_raw;             /* raw entry string, NULL when absent */
    char* entry_abs;             /* resolved entry path, NULL when absent */
    char* build_out_dir_abs;     /* resolved build.outDir, or NULL */
    char* build_artifact_name;   /* build.artifactName, or NULL */
    char* run_max_steps;         /* canonical run.maxSteps, or NULL */
} ProjectManifest;

static void manifest_init(ProjectManifest* m) {
    memset(m, 0, sizeof(*m));
}

static void manifest_free(ProjectManifest* m) {
    free(m->dir);
    free(m->sema_abs);
    free(m->entry_raw);
    free(m->entry_abs);
    free(m->build_out_dir_abs);
    free(m->build_artifact_name);
    free(m->run_max_steps);
    memset(m, 0, sizeof(*m));
}

/* Copy a JSON string (no embedded NULs) to a fresh C string.  NULL on wrong
 * type, embedded NUL or allocation failure. */
static char* jv_string_copy(const JsonValue* v) {
    const JStr* s;
    char* p;
    if (v == NULL || v->type != JSON_STRING) {
        return NULL;
    }
    s = &v->as.string;
    if (memchr(s->data, '\0', s->len) != NULL) {
        return NULL;
    }
    p = (char*)malloc(s->len + 1u);
    if (p == NULL) {
        return NULL;
    }
    if (s->len > 0) {
        memcpy(p, s->data, s->len);
    }
    p[s->len] = '\0';
    return p;
}

static int load_project_manifest(const char* start_dir, ProjectManifest* out) {
    char* dir = NULL;
    char* manifest = NULL;
    char* manifest_dir = NULL;
    unsigned char* data = NULL;
    size_t data_len = 0;
    JsonValue* root = NULL;
    char jerr[256];
    int status = 0;
    const JsonValue* v;
    char* parsed = NULL;

    manifest_init(out);
    dir = xstrdup(start_dir);
    if (dir == NULL) {
        err_printf("out of memory");
        return -1;
    }
    for (;;) {
        char* candidate = path_join(dir, "jadeer.json");
        if (candidate == NULL) {
            err_printf("out of memory");
            free(dir);
            return -1;
        }
        if (plat_is_regular_file(candidate)) {
            manifest = candidate;
            manifest_dir = dir;
            dir = NULL;
            break;
        }
        free(candidate);
        {
            char* parent = path_parent_new(dir);
            if (parent == NULL) {
                break;
            }
            free(dir);
            dir = parent;
        }
    }
    free(dir);
    if (manifest == NULL) {
        return 0;
    }

    if (!plat_read_file(manifest, &data, &data_len)) {
        err_printf("cannot read jadeer.json: %s: %s", manifest, os_error_text());
        status = -1;
        goto done;
    }
    jerr[0] = '\0';
    {
        /* Accept a UTF-8 BOM: Windows editors/PowerShell commonly write one. */
        const unsigned char* json_data = data;
        size_t json_len = data_len;
        if (json_len >= 3u && json_data[0] == 0xEFu && json_data[1] == 0xBBu && json_data[2] == 0xBFu) {
            json_data += 3u;
            json_len -= 3u;
        }
        if (!json_parse(json_data, json_len, &root, jerr, sizeof(jerr))) {
            err_printf("invalid jadeer.json: %s: %s", manifest, jerr);
            status = -1;
            goto done;
        }
    }
    if (root == NULL || root->type != JSON_OBJECT) {
        err_printf("invalid jadeer.json: %s: top-level value must be an object", manifest);
        status = -1;
        goto done;
    }
    out->dir = manifest_dir;
    manifest_dir = NULL;

    /* $schema / name / description: accepted and type-checked.  They are
     * metadata/tooling hints; the native CLI does not otherwise consume them. */
    v = obj_get(root, "$schema");
    if (v != NULL) {
        parsed = (v->type == JSON_STRING && v->as.string.len > 0 && memchr(v->as.string.data, '\0', v->as.string.len) == NULL)
                     ? jv_string_copy(v) : NULL;
        if (parsed == NULL) {
            err_printf("invalid jadeer.json: %s: $schema must be a non-empty string", manifest);
            status = -1;
            goto done;
        }
        free(parsed);
        parsed = NULL;
    }
    v = obj_get(root, "name");
    if (v != NULL) {
        parsed = (v->type == JSON_STRING && v->as.string.len > 0 && memchr(v->as.string.data, '\0', v->as.string.len) == NULL)
                     ? jv_string_copy(v) : NULL;
        if (parsed == NULL) {
            err_printf("invalid jadeer.json: %s: name must be a non-empty string", manifest);
            status = -1;
            goto done;
        }
        free(parsed);
        parsed = NULL;
    }
    v = obj_get(root, "description");
    if (v != NULL) {
        parsed = jv_string_copy(v);
        if (v->type != JSON_STRING || parsed == NULL) {
            err_printf("invalid jadeer.json: %s: description must be a string", manifest);
            status = -1;
            goto done;
        }
        free(parsed);
        parsed = NULL;
    }

    /* semaRoot: omitted/null means the manifest directory itself. */
    v = obj_get(root, "semaRoot");
    if (v == NULL || v->type == JSON_NULL) {
        out->sema_abs = xstrdup(out->dir);
        if (out->sema_abs == NULL) {
            err_printf("out of memory");
            status = -1;
            goto done;
        }
    } else {
        parsed = jv_string_copy(v);
        if (parsed == NULL || parsed[0] == '\0') {
            err_printf("invalid jadeer.json: %s: semaRoot must be a non-empty string", manifest);
            free(parsed);
            parsed = NULL;
            status = -1;
            goto done;
        }
        out->sema_abs = normalize_abs(out->dir, parsed);
        free(parsed);
        parsed = NULL;
        if (out->sema_abs == NULL) {
            err_printf("out of memory");
            status = -1;
            goto done;
        }
    }

    /* entry: optional default entry, relative to the manifest directory. */
    v = obj_get(root, "entry");
    if (v != NULL) {
        parsed = jv_string_copy(v);
        if (parsed == NULL || parsed[0] == '\0') {
            err_printf("invalid jadeer.json: %s: entry must be a non-empty string", manifest);
            free(parsed);
            parsed = NULL;
            status = -1;
            goto done;
        }
        out->entry_raw = parsed;
        parsed = NULL;
        out->entry_abs = normalize_abs(out->dir, out->entry_raw);
        if (out->entry_abs == NULL) {
            err_printf("out of memory");
            status = -1;
            goto done;
        }
    }

    /* build: optional object with outDir and artifactName. */
    v = obj_get(root, "build");
    if (v != NULL) {
        if (v->type != JSON_OBJECT) {
            err_printf("invalid jadeer.json: %s: build must be an object", manifest);
            status = -1;
            goto done;
        }
        {
            const JsonValue* od = obj_get(v, "outDir");
            if (od != NULL) {
                parsed = jv_string_copy(od);
                if (parsed == NULL || parsed[0] == '\0') {
                    err_printf("invalid jadeer.json: %s: build.outDir must be a non-empty string", manifest);
                    free(parsed);
                    parsed = NULL;
                    status = -1;
                    goto done;
                }
                out->build_out_dir_abs = normalize_abs(out->dir, parsed);
                free(parsed);
                parsed = NULL;
                if (out->build_out_dir_abs == NULL) {
                    err_printf("out of memory");
                    status = -1;
                    goto done;
                }
            }
            {
                const JsonValue* an = obj_get(v, "artifactName");
                if (an != NULL) {
                    parsed = jv_string_copy(an);
                    if (parsed == NULL || parsed[0] == '\0' ||
                        strchr(parsed, '/') != NULL || strchr(parsed, '\\') != NULL ||
                        strcmp(parsed, ".") == 0 || strcmp(parsed, "..") == 0) {
                        err_printf("invalid jadeer.json: %s: build.artifactName must be a non-empty file name without path separators", manifest);
                        free(parsed);
                        parsed = NULL;
                        status = -1;
                        goto done;
                    }
                    out->build_artifact_name = parsed;
                    parsed = NULL;
                }
            }
        }
    }

    /* run: optional object with maxSteps ("unlimited" or a non-negative integer). */
    v = obj_get(root, "run");
    if (v != NULL) {
        if (v->type != JSON_OBJECT) {
            err_printf("invalid jadeer.json: %s: run must be an object", manifest);
            status = -1;
            goto done;
        }
        {
            const JsonValue* ms = obj_get(v, "maxSteps");
            if (ms != NULL) {
                if (ms->type == JSON_STRING) {
                    parsed = jv_string_copy(ms);
                    if (parsed == NULL || strcmp(parsed, "unlimited") != 0) {
                        err_printf("invalid jadeer.json: %s: run.maxSteps must be 'unlimited' or a non-negative integer", manifest);
                        free(parsed);
                        parsed = NULL;
                        status = -1;
                        goto done;
                    }
                    out->run_max_steps = parsed;
                    parsed = NULL;
                } else if (ms->type == JSON_NUMBER && ms->as.number.is_int && ms->as.number.integer >= 0) {
                    char buf[64];
                    (void)snprintf(buf, sizeof(buf), "%lld", ms->as.number.integer);
                    out->run_max_steps = xstrdup(buf);
                    if (out->run_max_steps == NULL) {
                        err_printf("out of memory");
                        status = -1;
                        goto done;
                    }
                } else {
                    err_printf("invalid jadeer.json: %s: run.maxSteps must be 'unlimited' or a non-negative integer", manifest);
                    status = -1;
                    goto done;
                }
            }
        }
    }

    out->found = true;
    status = 1;

done:
    free(parsed);
    if (status != 1) {
        manifest_free(out);
    }
    if (root != NULL) {
        json_free(root);
    }
    free(data);
    free(manifest);
    free(manifest_dir);
    return status;
}

/* Make sure an absolute directory exists, creating missing ancestors.  Used
 * only for manifest-provided build.outDir.  Returns false and sets g_os_error
 * (or a reason string via the caller) on failure. */
static bool ensure_project_directory(const char* abs_dir) {
    StrList missing;
    char* cur = NULL;
    size_t i;
    bool ok = true;
    sl_init(&missing);
    if (plat_is_directory(abs_dir)) {
        sl_free(&missing);
        return true;
    }
    cur = xstrdup(abs_dir);
    if (cur == NULL) {
        sl_free(&missing);
        g_os_error = 5u;
        return false;
    }
    while (cur != NULL && !plat_is_directory(cur)) {
        if (plat_path_exists(cur)) {
            free(cur);
            cur = NULL;
            ok = false;
            break;
        }
        sl_push(&missing, cur);
        if (missing.oom) {
            cur = NULL;
            ok = false;
            break;
        }
        cur = path_parent_new(cur);
    }
    free(cur);
    if (ok) {
        i = missing.count;
        while (i > 0) {
            i--;
            if (!plat_mkdir(missing.items[i]) && !plat_is_directory(missing.items[i])) {
                ok = false;
                break;
            }
        }
    }
    sl_free(&missing);
    if (!ok) {
        g_os_error = 5u;
    }
    return ok;
}

static bool jv_is_int(const JsonValue* v, long long* out) {
    if (v != NULL && v->type == JSON_NUMBER && v->as.number.is_int) {
        if (out != NULL) {
            *out = v->as.number.integer;
        }
        return true;
    }
    return false;
}

static bool obj_has_only_keys(const JsonValue* obj, const char* const* allowed, size_t nallowed) {
    size_t i;
    size_t j;
    for (i = 0; i < obj->as.object.count; ++i) {
        bool found = false;
        for (j = 0; j < nallowed; ++j) {
            if (jstr_is(&obj->as.object.keys[i], allowed[j])) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

static bool code_is_valid(const JStr* s) {
    size_t i;
    if (s->len == 0) {
        return false;
    }
    if (!((s->data[0] >= 'A' && s->data[0] <= 'Z') ||
          (s->data[0] >= 'a' && s->data[0] <= 'z'))) {
        return false;
    }
    for (i = 1; i < s->len; ++i) {
        char c = s->data[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '(' || c == ')')) {
            return false;
        }
    }
    return true;
}

static bool jstr_is_one_of(const JStr* s, const char* const* choices, size_t n) {
    size_t i;
    for (i = 0; i < n; ++i) {
        if (jstr_is(s, choices[i])) {
            return true;
        }
    }
    return false;
}

/* Validate a parsed diagnostics document against the schemaVersion 1 contract
 * (structure + the invariants that the CLI relies on).  On failure returns
 * false and writes a short reason into err. */
static bool validate_document(const JsonValue* root, char* err, size_t err_cap) {
    static const char* const top_keys[] = {
        "schemaVersion", "ok", "entry", "mode", "semaRoot", "module", "summary", "diagnostics"
    };
    static const char* const sum_keys[] = {"errors", "warnings", "notes", "total"};
    static const char* const diag_keys[] = {
        "severity", "phase", "code", "message", "module", "file", "span"
    };
    static const char* const span_keys[] = {"startLine", "startColumn", "endLine", "endColumn"};
    static const char* const phases[] = {"lex", "parse", "sema", "hir", "lower", "link", "emit"};
    static const char* const severities[] = {"error", "warning", "note"};
    const JsonValue *v;
    const JsonValue* mode;
    const JsonValue* sema_root;
    const JsonValue* summary;
    const JsonValue* diagnostics;
    const JsonValue* okv;
    long long errors = 0;
    long long warnings = 0;
    long long notes = 0;
    long long total = 0;
    long long ver = 0;
    bool ok = false;
    bool mode_single;
    size_t i;

    if (root == NULL || root->type != JSON_OBJECT) {
        (void)snprintf(err, err_cap, "document is not a JSON object");
        return false;
    }
    if (!obj_has_only_keys(root, top_keys, 8u)) {
        (void)snprintf(err, err_cap, "unknown top-level field");
        return false;
    }
    v = obj_get(root, "schemaVersion");
    if (!jv_is_int(v, &ver) || ver != 1) {
        (void)snprintf(err, err_cap, "schemaVersion is not the integer 1");
        return false;
    }
    okv = obj_get(root, "ok");
    if (okv == NULL || (okv->type != JSON_TRUE && okv->type != JSON_FALSE)) {
        (void)snprintf(err, err_cap, "ok is not a boolean");
        return false;
    }
    ok = (okv->type == JSON_TRUE);
    if (!jv_is_string(obj_get(root, "entry"))) {
        (void)snprintf(err, err_cap, "entry is not a string");
        return false;
    }
    mode = obj_get(root, "mode");
    if (!jv_is_string(mode) || !(jstr_is(&mode->as.string, "single") || jstr_is(&mode->as.string, "project"))) {
        (void)snprintf(err, err_cap, "mode is not \"single\" or \"project\"");
        return false;
    }
    mode_single = jstr_is(&mode->as.string, "single");
    sema_root = obj_get(root, "semaRoot");
    if (sema_root == NULL || (sema_root->type != JSON_NULL && sema_root->type != JSON_STRING)) {
        (void)snprintf(err, err_cap, "semaRoot is neither a string nor null");
        return false;
    }
    if (mode_single != (sema_root->type == JSON_NULL)) {
        (void)snprintf(err, err_cap, "mode and semaRoot disagree");
        return false;
    }
    if (!jv_is_string(obj_get(root, "module"))) {
        (void)snprintf(err, err_cap, "module is not a string");
        return false;
    }
    summary = obj_get(root, "summary");
    if (summary == NULL || summary->type != JSON_OBJECT) {
        (void)snprintf(err, err_cap, "summary is not an object");
        return false;
    }
    if (!obj_has_only_keys(summary, sum_keys, 4u)) {
        (void)snprintf(err, err_cap, "unknown field in summary");
        return false;
    }
    v = obj_get(summary, "errors");
    if (!jv_is_int(v, &errors) || errors < 0) {
        (void)snprintf(err, err_cap, "summary.errors is not a non-negative integer");
        return false;
    }
    v = obj_get(summary, "warnings");
    if (!jv_is_int(v, &warnings) || warnings < 0) {
        (void)snprintf(err, err_cap, "summary.warnings is not a non-negative integer");
        return false;
    }
    v = obj_get(summary, "notes");
    if (!jv_is_int(v, &notes) || notes < 0) {
        (void)snprintf(err, err_cap, "summary.notes is not a non-negative integer");
        return false;
    }
    v = obj_get(summary, "total");
    if (!jv_is_int(v, &total) || total < 0) {
        (void)snprintf(err, err_cap, "summary.total is not a non-negative integer");
        return false;
    }
    diagnostics = obj_get(root, "diagnostics");
    if (diagnostics == NULL || diagnostics->type != JSON_ARRAY) {
        (void)snprintf(err, err_cap, "diagnostics is not an array");
        return false;
    }
    if ((long long)diagnostics->as.array.count != total) {
        (void)snprintf(err, err_cap, "summary.total does not match the diagnostics array length");
        return false;
    }
    if (errors + warnings + notes != total) {
        (void)snprintf(err, err_cap, "summary counts do not add up to summary.total");
        return false;
    }
    if (ok != (errors == 0)) {
        (void)snprintf(err, err_cap, "ok disagrees with summary.errors");
        return false;
    }
    if (!ok && errors < 1) {
        (void)snprintf(err, err_cap, "ok is false but summary.errors is zero");
        return false;
    }
    for (i = 0; i < diagnostics->as.array.count; ++i) {
        const JsonValue* d = diagnostics->as.array.items[i];
        const JsonValue* sev;
        const JsonValue* ph;
        const JsonValue* code;
        const JsonValue* msg;
        const JsonValue* mod;
        const JsonValue* file;
        const JsonValue* span;
        if (d == NULL || d->type != JSON_OBJECT) {
            (void)snprintf(err, err_cap, "diagnostics[%lu] is not an object", (unsigned long)i);
            return false;
        }
        if (!obj_has_only_keys(d, diag_keys, 7u)) {
            (void)snprintf(err, err_cap, "diagnostics[%lu] has an unknown field", (unsigned long)i);
            return false;
        }
        sev = obj_get(d, "severity");
        if (!jv_is_string(sev) || !jstr_is_one_of(&sev->as.string, severities, 3u)) {
            (void)snprintf(err, err_cap, "diagnostics[%lu].severity is invalid", (unsigned long)i);
            return false;
        }
        ph = obj_get(d, "phase");
        if (!jv_is_string(ph) || !jstr_is_one_of(&ph->as.string, phases, 7u)) {
            (void)snprintf(err, err_cap, "diagnostics[%lu].phase is invalid", (unsigned long)i);
            return false;
        }
        code = obj_get(d, "code");
        if (!jv_is_string(code) || !code_is_valid(&code->as.string)) {
            (void)snprintf(err, err_cap, "diagnostics[%lu].code is invalid", (unsigned long)i);
            return false;
        }
        msg = obj_get(d, "message");
        if (!jv_is_string(msg) || msg->as.string.len == 0) {
            (void)snprintf(err, err_cap, "diagnostics[%lu].message is invalid", (unsigned long)i);
            return false;
        }
        mod = obj_get(d, "module");
        if (!jv_is_string(mod)) {
            (void)snprintf(err, err_cap, "diagnostics[%lu].module is not a string", (unsigned long)i);
            return false;
        }
        file = obj_get(d, "file");
        if (file != NULL && file->type != JSON_STRING) {
            (void)snprintf(err, err_cap, "diagnostics[%lu].file is not a string", (unsigned long)i);
            return false;
        }
        span = obj_get(d, "span");
        if (span != NULL) {
            long long sl = 0;
            long long sc = 0;
            long long el = 0;
            long long ec = 0;
            if (file == NULL) {
                (void)snprintf(err, err_cap, "diagnostics[%lu].span has no file", (unsigned long)i);
                return false;
            }
            if (span->type != JSON_OBJECT || !obj_has_only_keys(span, span_keys, 4u)) {
                (void)snprintf(err, err_cap, "diagnostics[%lu].span is not a valid span object", (unsigned long)i);
                return false;
            }
            if (!jv_is_int(obj_get(span, "startLine"), &sl) || sl < 1 ||
                !jv_is_int(obj_get(span, "startColumn"), &sc) || sc < 1 ||
                !jv_is_int(obj_get(span, "endLine"), &el) || el < 1 ||
                !jv_is_int(obj_get(span, "endColumn"), &ec) || ec < 1) {
                (void)snprintf(err, err_cap, "diagnostics[%lu].span has an invalid coordinate", (unsigned long)i);
                return false;
            }
            if (sl > el || (sl == el && sc > ec)) {
                (void)snprintf(err, err_cap, "diagnostics[%lu].span is not ordered", (unsigned long)i);
                return false;
            }
        }
    }
    return true;
}

static bool doc_is_ok(const JsonValue* root) {
    const JsonValue* v = obj_get(root, "ok");
    return v != NULL && v->type == JSON_TRUE;
}

/* Light structural validation of a symbols document (docs/JSON_SYMBOL_EXPORT_CONTRACT.md
 * section 6.1): object root, fixed format, schemaVersion 1, mode/entry strings and the
 * five array fields.  A compiler that cannot produce this shape is an internal failure
 * (exit 3), never a successful export. */
static bool validate_symbols_document(const JsonValue* root, char* err, size_t err_cap) {
    const JsonValue* v;
    long long ver = 0;
    if (root == NULL || root->type != JSON_OBJECT) {
        (void)snprintf(err, err_cap, "document is not a JSON object");
        return false;
    }
    v = obj_get(root, "format");
    if (!jv_is_string(v) || !jstr_is(&v->as.string, "jadeer-symbols")) {
        (void)snprintf(err, err_cap, "format is not \"jadeer-symbols\"");
        return false;
    }
    v = obj_get(root, "schemaVersion");
    if (!jv_is_int(v, &ver) || ver != 1) {
        (void)snprintf(err, err_cap, "schemaVersion is not the integer 1");
        return false;
    }
    v = obj_get(root, "mode");
    if (!jv_is_string(v) || !(jstr_is(&v->as.string, "single") || jstr_is(&v->as.string, "project"))) {
        (void)snprintf(err, err_cap, "mode is not \"single\" or \"project\"");
        return false;
    }
    if (!jv_is_string(obj_get(root, "entry"))) {
        (void)snprintf(err, err_cap, "entry is not a string");
        return false;
    }
    v = obj_get(root, "files");
    if (v == NULL || v->type != JSON_ARRAY) {
        (void)snprintf(err, err_cap, "files is not an array");
        return false;
    }
    v = obj_get(root, "modules");
    if (v == NULL || v->type != JSON_ARRAY) {
        (void)snprintf(err, err_cap, "modules is not an array");
        return false;
    }
    v = obj_get(root, "symbols");
    if (v == NULL || v->type != JSON_ARRAY) {
        (void)snprintf(err, err_cap, "symbols is not an array");
        return false;
    }
    v = obj_get(root, "edges");
    if (v == NULL || v->type != JSON_ARRAY) {
        (void)snprintf(err, err_cap, "edges is not an array");
        return false;
    }
    return true;
}

/* ==========================================================================
 * Human-readable rendering of the structured document (contract section 8)
 * ========================================================================== */

static void write_jstr(FILE* f, const JStr* s) {
    if (s->len > 0) {
        (void)fwrite(s->data, 1, s->len, f);
    }
}

static void write_ll(FILE* f, long long v) {
    char t[32];
    (void)snprintf(t, sizeof(t), "%lld", v);
    fputs(t, f);
}

static void render_all_diagnostics(const JsonValue* root) {
    const JsonValue* diags = obj_get(root, "diagnostics");
    size_t i;
    if (diags == NULL || diags->type != JSON_ARRAY) {
        return;
    }
    for (i = 0; i < diags->as.array.count; ++i) {
        const JsonValue* d = diags->as.array.items[i];
        const JsonValue* file;
        const JsonValue* span;
        const JsonValue* sev;
        const JsonValue* ph;
        const JsonValue* code;
        const JsonValue* msg;
        if (d == NULL || d->type != JSON_OBJECT) {
            continue;
        }
        file = obj_get(d, "file");
        span = obj_get(d, "span");
        if (file != NULL && file->type == JSON_STRING) {
            write_jstr(g_err, &file->as.string);
            if (span != NULL && span->type == JSON_OBJECT) {
                long long sl = 0;
                long long sc = 0;
                (void)jv_is_int(obj_get(span, "startLine"), &sl);
                (void)jv_is_int(obj_get(span, "startColumn"), &sc);
                fputc(':', g_err);
                write_ll(g_err, sl);
                fputc(':', g_err);
                write_ll(g_err, sc);
            }
            fputs(": ", g_err);
        }
        sev = obj_get(d, "severity");
        ph = obj_get(d, "phase");
        code = obj_get(d, "code");
        msg = obj_get(d, "message");
        if (jv_is_string(sev) && jv_is_string(ph) && jv_is_string(code) && jv_is_string(msg)) {
            write_jstr(g_err, &sev->as.string);
            fputc('[', g_err);
            write_jstr(g_err, &ph->as.string);
            fputc(':', g_err);
            write_jstr(g_err, &code->as.string);
            fputs("]: ", g_err);
            write_jstr(g_err, &msg->as.string);
        }
        fputc('\n', g_err);
    }
}

static void render_summary(const JsonValue* root) {
    const JsonValue* summary = obj_get(root, "summary");
    long long e = 0;
    long long w = 0;
    (void)jv_is_int(obj_get(summary, "errors"), &e);
    (void)jv_is_int(obj_get(summary, "warnings"), &w);
    fputs("jadeer: compilation failed: ", g_err);
    write_ll(g_err, e);
    fputs(" error(s), ", g_err);
    write_ll(g_err, w);
    fputs(" warning(s)\n", g_err);
}

/* ==========================================================================
 * CLI parsing
 * ========================================================================== */

typedef enum Command {
    CMD_NONE = 0,
    CMD_BUILD,
    CMD_CHECK,
    CMD_RUN,
    CMD_NEW,
    CMD_INIT,
    CMD_SYMBOLS
} Command;

typedef struct CliOptions {
    Command cmd;
    const char* entry;          /* raw entry argument */
    const char* out;            /* raw -o value, NULL when not given */
    bool out_seen;
    const char* sema_root;      /* raw --sema-root value */
    bool sema_seen;
    const char* diag_json;      /* raw --diagnostics-json value */
    bool diag_seen;
    bool json_mode;
    bool json_seen;
    bool stdout_seen;           /* --stdout seen (only for 'jadeer symbols') */
    const char* const* prog_args;
    int prog_argc;
    const char* max_steps;      /* raw --max-steps value for run, NULL = unlimited */
    bool max_steps_seen;
    bool help;                  /* --help/-h seen at an unconsumed position */
    bool usage_error;
    char usage[512];            /* first usage error detail */
} CliOptions;

static void set_usage_error(CliOptions* o, const char* fmt, ...) {
    va_list ap;
    if (o->usage_error) {
        return;
    }
    o->usage_error = true;
    va_start(ap, fmt);
    (void)vsnprintf(o->usage, sizeof(o->usage), fmt, ap);
    va_end(ap);
    if (o->usage[0] == '\0') {
        (void)snprintf(o->usage, sizeof(o->usage), "invalid arguments");
    }
}

static bool token_is(const char* t, const char* lit) {
    return strcmp(t, lit) == 0;
}

/* 'unlimited' or a non-negative decimal integer that fits in uint64_t
 * (same value grammar as jadeer-vm's --max-steps). */
static bool step_budget_value_valid(const char* v) {
    uint64_t accum = 0;
    size_t i;
    if (v == NULL || v[0] == '\0') {
        return false;
    }
    if (strcmp(v, "unlimited") == 0) {
        return true;
    }
    for (i = 0; v[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)v[i];
        uint64_t digit;
        if (c < (unsigned char)'0' || c > (unsigned char)'9') {
            return false;
        }
        digit = (uint64_t)(c - (unsigned char)'0');
        if (accum > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        accum = accum * 10u + digit;
    }
    return true;
}

static void parse_sub(Command cmd, char* const* toks, int n, CliOptions* o) {
    int i;
    memset(o, 0, sizeof(*o));
    o->cmd = cmd;
    o->entry = NULL;
    o->prog_args = NULL;
    o->prog_argc = 0;
    for (i = 0; i < n; ++i) {
        char* t = toks[i];
        if (cmd == CMD_RUN && token_is(t, "--")) {
            o->prog_args = (const char* const*)(toks + i + 1);
            o->prog_argc = n - i - 1;
            break;
        }
        if (token_is(t, "--help") || token_is(t, "-h")) {
            /* Help always wins over usage errors already discovered. */
            o->help = true;
            return;
        }
        if (t[0] == '-') {
            if (token_is(t, "--max-steps")) {
                if (cmd != CMD_RUN) {
                    set_usage_error(o, "option '--max-steps' is only valid for 'jadeer run'");
                } else if (o->max_steps_seen) {
                    set_usage_error(o, "option '--max-steps' may be given only once");
                } else if (i + 1 >= n) {
                    set_usage_error(o, "option '--max-steps' requires a value");
                } else if (!step_budget_value_valid(toks[i + 1])) {
                    ++i;
                    set_usage_error(o,
                            "option '--max-steps' requires 'unlimited' or a non-negative decimal step count");
                } else {
                    o->max_steps_seen = true;
                    o->max_steps = toks[++i];
                }
                continue;
            }
            if (token_is(t, "--sema-root") || token_is(t, "--diagnostics-json") || token_is(t, "-o")) {
                const char* v = NULL;
                const char* what = token_is(t, "-o") ? "output path"
                                                   : (token_is(t, "--sema-root") ? "sema root" : "diagnostics path");
                (void)what;
                if (i + 1 >= n) {
                    set_usage_error(o, "option '%s' requires a value", t);
                    continue;
                }
                v = toks[++i];
                if (token_is(t, "-o")) {
                    if (cmd != CMD_BUILD && cmd != CMD_SYMBOLS) {
                        set_usage_error(o, "option '-o' is only valid for 'jadeer build'");
                    } else if (o->out_seen) {
                        set_usage_error(o, "option '-o' may be given only once");
                    } else if (v[0] == '\0') {
                        set_usage_error(o, "option '-o' requires a non-empty value");
                    } else {
                        o->out_seen = true;
                        o->out = v;
                    }
                } else if (token_is(t, "--sema-root")) {
                    if (o->sema_seen) {
                        set_usage_error(o, "option '--sema-root' may be given only once");
                    } else if (v[0] == '\0') {
                        set_usage_error(o, "option '--sema-root' requires a non-empty value");
                    } else {
                        o->sema_seen = true;
                        o->sema_root = v;
                    }
                } else {
                    if (cmd == CMD_SYMBOLS) {
                        set_usage_error(o, "option '--diagnostics-json' is not valid for 'jadeer symbols'");
                        continue;
                    }
                    if (o->diag_seen) {
                        set_usage_error(o, "option '--diagnostics-json' may be given only once");
                    } else if (v[0] == '\0') {
                        set_usage_error(o, "option '--diagnostics-json' requires a non-empty value");
                    } else {
                        o->diag_seen = true;
                        o->diag_json = v;
                    }
                }
                continue;
            }
            if (token_is(t, "--json")) {
                if (cmd != CMD_CHECK) {
                    set_usage_error(o, "option '--json' is only valid for 'jadeer check'");
                } else if (o->json_seen) {
                    set_usage_error(o, "option '--json' may be given only once");
                } else {
                    o->json_seen = true;
                    o->json_mode = true;
                }
                continue;
            }
            if (token_is(t, "--stdout")) {
                if (cmd != CMD_SYMBOLS) {
                    set_usage_error(o, "option '--stdout' is only valid for 'jadeer symbols'");
                } else if (o->stdout_seen) {
                    set_usage_error(o, "option '--stdout' may be given only once");
                } else {
                    o->stdout_seen = true;
                }
                continue;
            }
            if (token_is(t, "--")) {
                set_usage_error(o, "'--' is only supported by 'jadeer run'");
                continue;
            }
            set_usage_error(o, "unknown option '%s'", t);
            continue;
        }
        if (o->entry == NULL) {
            o->entry = t;
        } else {
            set_usage_error(o, "unexpected argument '%s': only one entry file may be given", t);
        }
    }
    if (o->usage_error) {
        return;
    }
    if (cmd == CMD_SYMBOLS && !o->usage_error) {
        if (o->out_seen == o->stdout_seen) {
            set_usage_error(o, "exactly one of '-o <path>' or '--stdout' is required");
        }
    }
}

/* Parse `jadeer new` / `jadeer init`.  v1 knows only -h/--help: there are no
 * value-taking options and no '--' terminator.  Help is decided while
 * scanning left to right and always wins; otherwise only the first usage
 * error discovered is reported. */
static void parse_project_sub(Command cmd, char* const* toks, int n, CliOptions* o) {
    int i;
    memset(o, 0, sizeof(*o));
    o->cmd = cmd;
    for (i = 0; i < n; ++i) {
        char* t = toks[i];
        if (token_is(t, "--help") || token_is(t, "-h")) {
            o->help = true;
            return;
        }
        if (t[0] == '-') {
            if (token_is(t, "--")) {
                set_usage_error(o, "'--' is only supported by 'jadeer run'");
            } else {
                set_usage_error(o, "unknown option '%s'", t);
            }
            continue;
        }
        if (o->entry == NULL) {
            o->entry = t;
        } else {
            set_usage_error(o, "unexpected argument '%s': only one project path may be given", t);
        }
    }
    if (o->usage_error) {
        return;
    }
    if (o->entry == NULL) {
        if (cmd == CMD_NEW) {
            set_usage_error(o, "missing project path");
            return;
        }
        o->entry = ".";
    }
    if (o->entry[0] == '\0') {
        set_usage_error(o, "project path must not be empty");
    }
}

static const char* k_top_help =
    "jadeer - unified native command for the Jadeer toolchain\n"
    "\n"
    "Usage:\n"
    "  jadeer new <path>\n"
    "  jadeer init [path]\n"
    "  jadeer build [<entry.jde>] [-o <out.jbc>] [--sema-root <dir>] [--diagnostics-json <path>]\n"
    "  jadeer check [<entry.jde>] [--sema-root <dir>] [--json] [--diagnostics-json <path>]\n"
    "  jadeer run   [<entry.jde>] [--sema-root <dir>] [--diagnostics-json <path>]\n"
    "               [--max-steps <n|unlimited>] [-- <program args>...]\n"
    "  jadeer symbols [<entry.jde>] [--sema-root <dir>] (-o <out.json> | --stdout)\n"
    "  jadeer deps <install|check|tree|list|why> [--project <dir>]\n"
    "  jadeer --help | -h\n"
    "  jadeer --version\n"
    "\n"
    "Commands:\n"
    "  new     Create a new project directory with main.jde and jadeer.json templates\n"
    "  init    Add main.jde and jadeer.json templates to an existing directory\n"
    "  build   Compile an entry file (or a project in project mode) and atomically publish a .jbc image\n"
    "  run     Compile, then run the program on jadeer-vm; tokens after -- are program arguments\n"
    "  check   Run the complete compile pipeline (through bytecode emission) without publishing a .jbc\n"
    "  symbols Export structured symbols JSON (schemaVersion 1) for an entry file or project\n"
    "  deps    Resolve vendored packages and manage jadeer.lock.json / .jadeer/modules.json (offline)\n"
    "\n"
    "Top-level options:\n"
    "  -h, --help   Show this help and exit (use 'jadeer <command> --help' for command help)\n"
    "  --version    Print 'jadeer 1.0.0' and exit\n"
    "\n"
    "Run 'jadeer new --help', 'jadeer init --help', 'jadeer build --help',\n"
    "'jadeer check --help', 'jadeer run --help', 'jadeer symbols --help' or\n"
    "'jadeer deps --help' for the\n"
    "options of a command.\n"
    "\n"
    "Project mode:\n"
    "  build/check/run use project mode when --sema-root is given, or automatically\n"
    "  when a jadeer.json manifest is found in the entry directory or an ancestor.\n"
    "  The manifest is a JSON object; optional string field semaRoot is resolved\n"
    "  relative to the manifest directory and defaults to that directory.\n"
    "  An explicit --sema-root overrides jadeer.json.\n"
    "  Optional manifest fields: name, description, $schema, entry; build.outDir,\n"
    "  build.artifactName; run.maxSteps. entry supplies the default when no entry\n"
    "  argument is given; build.outDir/artifactName choose the default build\n"
    "  output; run.maxSteps sets the default run budget (--max-steps overrides).\n"
    "  Local packages live under vendor/<name>/ with their own jadeer.json;\n"
    "  `jadeer deps install` writes jadeer.lock.json and .jadeer/modules.json.\n"
    "\n"
    "Toolchain discovery:\n"
    "  jadeer drives the native jadeer-vm with the self-hosted compiler image stage1.jbc.\n"
    "  By default both are located relative to the jadeer executable and its ancestor\n"
    "  directories. JADEER_STAGE1 and JADEER_VM override these locations. The compiler's\n"
    "  Unicode scalar resource is provided by jadeer-vm, so no compiler source tree is\n"
    "  required. For the legacy layout, JADEER_SOURCE_ROOT (or the first ancestor\n"
    "  directory that contains compiler/src/lexer/unicode_scalars.txt) is used as the\n"
    "  compiler working directory and the real table file there takes precedence.\n"
    "\n"
    "Exit codes:\n"
    "  0  success\n"
    "  1  uncaught throwable while running the program (run only)\n"
    "  2  usage error\n"
    "  3  environment, toolchain, input or internal error\n"
    "  4  compilation failed\n"
    "  5  runtime failure while running the program (run only)\n";

static const char* k_build_help =
    "Usage: jadeer build [<entry.jde>] [-o <out.jbc>] [--sema-root <dir>] [--diagnostics-json <path>]\n"
    "\n"
    "Compile one entry file (single-file mode), or the import graph rooted at the\n"
    "entry (project mode: --sema-root, or automatic jadeer.json discovery), through\n"
    "bytecode emission, then\n"
    "atomically publish the resulting .jbc image.\n"
    "\n"
    "Options:\n"
    "  -o <out.jbc>               Output image path. Default: the entry path with a trailing\n"
    "                             '.jde' replaced by '.jbc' (otherwise '.jbc' appended).\n"
    "  --sema-root <dir>          Project mode: the source root that contains the entry.\n"
    "                             Without it, jadeer searches upward from the entry for\n"
    "                             jadeer.json and uses its semaRoot or its directory.\n"
    "  --diagnostics-json <path>  Write the schemaVersion 1 diagnostics document to <path>\n"
    "                             (published for both successful and failed compilations).\n"
    "  -h, --help                 Show this help and exit.\n"
    "\n"
    "Options may appear before or after the entry file. Option values must be passed\n"
    "as a separate argument ('--opt value'; '--opt=value' is not supported).\n"
    "With --diagnostics-json the document is published before the image; on any\n"
    "failure a previously existing output image is left untouched.\n"
    "When jadeer.json is discovered, its optional entry field supplies the entry\n"
    "if none is given; build.outDir and build.artifactName choose the default\n"
    "output when -o is absent (outDir is created if missing). An explicit -o\n"
    "overrides manifest build defaults. An explicit --sema-root with an entry\n"
    "bypasses manifest discovery.\n"
    "\n"
    "Exit codes: 0 success, 2 usage error, 3 environment/toolchain/input error,\n"
    "            4 compilation failed.\n";

static const char* k_check_help =
    "Usage: jadeer check [<entry.jde>] [--sema-root <dir>] [--json] [--diagnostics-json <path>]\n"
    "\n"
    "Run the complete compile pipeline (lex, parse, sema, HIR lowering, link and\n"
    "bytecode emission) and report its diagnostics. No .jbc image is published.\n"
    "\n"
    "Options:\n"
    "  --sema-root <dir>          Project mode: the source root that contains the entry.\n"
    "                             Without it, jadeer searches upward from the entry for\n"
    "                             jadeer.json and uses its semaRoot or its directory.\n"
    "  --json                     Write the compiler's raw diagnostics JSON document to stdout\n"
    "                             (exit 0 when ok=true, 4 when ok=false; nothing else is printed).\n"
    "  --diagnostics-json <path>  Also publish the schemaVersion 1 diagnostics document to <path>.\n"
    "  -h, --help                 Show this help and exit.\n"
    "\n"
    "Options may appear before or after the entry file. Option values must be passed\n"
    "as a separate argument ('--opt value'; '--opt=value' is not supported).\n"
    "When no entry is given, the nearest jadeer.json entry field is used.\n"
    "\n"
    "Exit codes: 0 compilation succeeded, 2 usage error,\n"
    "            3 environment/toolchain/input error, 4 compilation failed.\n";

static const char* k_run_help =
    "Usage: jadeer run [<entry.jde>] [--sema-root <dir>] [--diagnostics-json <path>]\n"
    "                  [--max-steps <n|unlimited>] [-- <program args>...]\n"
    "\n"
    "Compile the entry to a private temporary .jbc image and, when compilation\n"
    "succeeds, run it on jadeer-vm from the caller's current directory. All tokens\n"
    "after '--' are passed verbatim, in order, to the program as its arguments.\n"
    "The program runs with an unlimited VM step budget by default.\n"
    "\n"
    "Options:\n"
    "  --sema-root <dir>          Project mode: the source root that contains the entry.\n"
    "                             Without it, jadeer searches upward from the entry for\n"
    "                             jadeer.json and uses its semaRoot or its directory.\n"
    "  --diagnostics-json <path>  Publish the schemaVersion 1 diagnostics document of the\n"
    "                             compilation to <path> (also when the program then fails).\n"
    "  --max-steps <n|unlimited>  Override the VM step budget of the program run. The\n"
    "                             default is 'unlimited' (the compile stage also runs\n"
    "                             unlimited). A non-negative decimal count sets a finite\n"
    "                             budget; exceeding it is reported as a step-limit runtime\n"
    "                             failure (exit 5). Direct jadeer-vm invocations keep\n"
    "                             their own 10,000,000 default.\n"
    "  -- <program args>...       Everything after '--' belongs to the program (never to jadeer).\n"
    "  -h, --help                 Show this help and exit (only before '--').\n"
    "\n"
    "Options may appear before or after the entry file. Option values must be passed\n"
    "as a separate argument ('--opt value'; '--opt=value' is not supported).\n"
    "The program's stdout/stderr are passed through byte for byte; jadeer adds no text.\n"
    "When no entry is given, the nearest jadeer.json entry field is used. Its\n"
    "optional run.maxSteps ('unlimited' or a non-negative integer) is the default\n"
    "step budget; an explicit --max-steps overrides it.\n"
    "\n"
    "Exit codes: 0 program exited normally, 1 uncaught throwable, 2 usage error,\n"
    "            3 environment/toolchain/input error, 4 compilation failed,\n"
    "            5 runtime failure.\n";

static const char* k_symbols_help =
    "Usage: jadeer symbols [<entry.jde>] [--sema-root <dir>] (-o <out.json> | --stdout)\n"
    "\n"
    "Run the compiler front end (lex, parse, sema, HIR lowering) for one entry file or a\n"
    "project and export a deterministic structured symbols JSON document (schemaVersion 1,\n"
    "format \"jadeer-symbols\"). No .jbc image is written and no user program is run.\n"
    "\n"
    "Options:\n"
    "  -o <out.json>              Atomically publish the symbols document to <out.json>.\n"
    "                             Exactly one of -o and --stdout must be given. stdout stays\n"
    "                             empty on success and on every failure.\n"
    "  --stdout                   Write the symbols document bytes to stdout. Nothing else is\n"
    "                             written to stdout; diagnostics go to stderr.\n"
    "  --sema-root <dir>          Project mode: the source root that contains the entry.\n"
    "                             Without it, jadeer searches upward from the entry for\n"
    "                             jadeer.json and uses its semaRoot or its directory. With\n"
    "                             no manifest the entry is exported in single-file mode.\n"
    "  -h, --help                 Show this help and exit.\n"
    "\n"
    "Options may appear before or after the entry file. Option values must be passed\n"
    "as a separate argument ('--opt value'; '--opt=value' is not supported).\n"
    "On failure the -o target is left untouched and no temporary file is left behind.\n"
    "When no entry is given, the nearest jadeer.json entry field is used; explicit\n"
    "--sema-root with an explicit entry bypasses manifest discovery.\n"
    "\n"
    "Exit codes: 0 export succeeded, 2 usage error,\n"
    "            3 environment/toolchain/input/output error, 4 compilation failed.\n";

static const char* k_new_help =
    "Usage: jadeer new <path>\n"
    "\n"
    "Create a new Jadeer project at <path> and write minimal main.jde and\n"
    "jadeer.json templates.\n"
    "<path> may be relative or absolute. Missing parent directories are created.\n"
    "The target directory must either not exist or be an existing empty directory;\n"
    "an existing non-directory, a non-empty directory, or a filesystem root is\n"
    "rejected. No version control repository is created. The project manifest\n"
    "jadeer.json is created with name, semaRoot, entry, build and run defaults.\n"
    "\n"
    "Options:\n"
    "  -h, --help   Show this help and exit.\n"
    "\n"
    "Exit codes: 0 project created, 2 usage error, 3 path/conflict/I/O error.\n";

static const char* k_init_help =
    "Usage: jadeer init [path]\n"
    "\n"
    "Initialize an existing directory (default: the current directory) by writing\n"
    "the same main.jde and jadeer.json templates as 'jadeer new'. init never\n"
    "creates the directory and never modifies existing files. An existing main.jde\n"
    "is left untouched: init succeeds when its bytes already match the template\n"
    "and fails otherwise. A missing jadeer.json is added; an existing one is kept.\n"
    "\n"
    "Options:\n"
    "  -h, --help   Show this help and exit.\n"
    "\n"
    "Exit codes: 0 project initialized or already initialized, 2 usage error,\n"
    "            3 path/conflict/I/O error.\n";

static const char* help_for_command(Command cmd) {
    switch (cmd) {
        case CMD_BUILD:
            return k_build_help;
        case CMD_CHECK:
            return k_check_help;
        case CMD_RUN:
            return k_run_help;
        case CMD_SYMBOLS:
            return k_symbols_help;
        case CMD_NEW:
            return k_new_help;
        case CMD_INIT:
            return k_init_help;
        default:
            return k_top_help;
    }
}

/* ==========================================================================
 * Project creation commands: `jadeer new <path>` / `jadeer init [path]`
 * Contract: docs/JADEER_PROJECT_COMMANDS_CONTRACT.md v1.0 (frozen).
 * These commands touch only the local filesystem: they never look up the
 * toolchain, never read JADEER_* variables and never start a child process.
 * ========================================================================== */

/* The frozen 90-byte project template (LF line endings, 4-space indent). */
static const char k_project_template[] =
    "# Jadeer project created by jadeer new.\n"
    "\n"
    "func main() -> void:\n"
    "    print(\"Hello, Jadeer!\")\n";

#define PROJECT_TEMPLATE_LEN (sizeof(k_project_template) - 1u)

#if defined(_WIN32)
#define PROJECT_NATIVE_SEP '\\'
#else
#define PROJECT_NATIVE_SEP '/'
#endif

#if defined(JADEER_CLI_TESTING)
/* White-box fault injection, used only by
 * tests/test_jadeer_project_commands.c.  The production build compiles it out. */
static int g_project_test_fail_mkdir_at = -1; /* 1-based mkdir attempt that fails */
static int g_project_test_mkdir_attempts = 0;
static int g_project_test_fail_write = 0;
static int g_project_test_fail_json_write = 0;
#endif

/* A short, non-empty OS reason for the last failed platform call. */
static void project_os_reason(char* dst, size_t cap) {
    if (g_os_error != 0) {
        (void)snprintf(dst, cap, "%s", os_error_text());
    } else {
        (void)snprintf(dst, cap, "I/O error");
    }
}

/* <D> followed (unless it already ends in a separator) by the native
 * separator and "main.jde".  Pure display text; never used for file access. */
static char* project_main_display(const char* display) {
    Buf b;
    buf_init(&b);
    buf_puts(&b, display);
    if (b.len > 0 && b.data[b.len - 1u] != '/' && b.data[b.len - 1u] != '\\') {
        buf_putc(&b, PROJECT_NATIVE_SEP);
    }
    buf_puts(&b, "main.jde");
    if (b.oom || b.data == NULL) {
        buf_free(&b);
        return NULL;
    }
    return buf_take(&b);
}

/* The same <D> + native separator + leaf spelling for jadeer.json. */
static char* project_json_display(const char* display) {
    Buf b;
    buf_init(&b);
    buf_puts(&b, display);
    if (b.len > 0 && b.data[b.len - 1u] != '/' && b.data[b.len - 1u] != '\\') {
        buf_putc(&b, PROJECT_NATIVE_SEP);
    }
    buf_puts(&b, "jadeer.json");
    if (b.oom || b.data == NULL) {
        buf_free(&b);
        return NULL;
    }
    return buf_take(&b);
}

/* Basename of an absolute normalized directory path. */
static char* project_dir_name(const char* abs) {
    const char* base = abs;
    const char* p;
    for (p = abs; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return xstrdup(base);
}

static void project_json_put_string(Buf* b, const char* s) {
    buf_putc(b, '"');
    for (; *s != '\0'; ++s) {
        unsigned char c = (unsigned char)*s;
        switch (c) {
            case '"': buf_puts(b, "\\\""); break;
            case '\\': buf_puts(b, "\\\\"); break;
            case '\b': buf_puts(b, "\\b"); break;
            case '\f': buf_puts(b, "\\f"); break;
            case '\n': buf_puts(b, "\\n"); break;
            case '\r': buf_puts(b, "\\r"); break;
            case '\t': buf_puts(b, "\\t"); break;
            default:
                if (c < 0x20u) {
                    static const char hex[] = "0123456789abcdef";
                    buf_puts(b, "\\u00");
                    buf_putc(b, hex[(c >> 4) & 0x0fu]);
                    buf_putc(b, hex[c & 0x0fu]);
                } else {
                    buf_putc(b, (char)c);
                }
                break;
        }
    }
    buf_putc(b, '"');
}

/* Full default manifest template for a project directory name. */
static char* project_json_template_for_name(const char* name) {
    Buf b;
    buf_init(&b);
    buf_puts(&b, "{\n  \"name\": ");
    project_json_put_string(&b, name);
    buf_puts(&b,
             ",\n"
             "  \"description\": \"\",\n"
             "  \"semaRoot\": \".\",\n"
             "  \"entry\": \"main.jde\",\n"
             "  \"build\": {\n"
             "    \"outDir\": \"build\",\n"
             "    \"artifactName\": \"main.jbc\"\n"
             "  },\n"
             "  \"run\": {\n"
             "    \"maxSteps\": \"unlimited\"\n"
             "  }\n"
             "}\n");
    if (b.oom || b.data == NULL) {
        buf_free(&b);
        return NULL;
    }
    return buf_take(&b);
}

/* True when the lexically normalized absolute path is a filesystem root
 * (a drive root or UNC share root on Windows, "/" on POSIX). */
static bool project_path_is_root(const char* abs) {
#if defined(_WIN32)
    size_t rl = win_root_len(abs);
    return rl > 0 && strlen(abs) == rl;
#else
    return strcmp(abs, "/") == 0;
#endif
}

/* Does the directory entry itself exist?  Windows GetFileAttributesW reports
 * the link (so a dangling link still "exists"); POSIX uses lstat for the same
 * reason.  Used only for the main.jde probe of `init`. */
static bool project_entry_exists(const char* path) {
#if defined(_WIN32)
    return plat_path_exists(path);
#else
    struct stat st;
    return lstat(path, &st) == 0;
#endif
}

/* Enumerate the direct children of abs_dir, ignoring "." and "..".
 * Returns 1 for an empty directory, 2 when at least one child exists and 0
 * when enumeration failed (g_os_error holds the reason). */
static int project_scan_dir(const char* abs_dir) {
#if defined(_WIN32)
    Buf b;
    wchar_t* w;
    HANDLE h;
    WIN32_FIND_DATAW fd;
    int result = 1;
    buf_init(&b);
    buf_puts(&b, abs_dir);
    if (b.len > 0 && b.data[b.len - 1u] != '\\') {
        buf_putc(&b, '\\');
    }
    buf_puts(&b, "*");
    if (b.oom) {
        buf_free(&b);
        g_os_error = ERROR_NOT_ENOUGH_MEMORY;
        return 0;
    }
    w = win_from_utf8(b.data);
    buf_free(&b);
    if (w == NULL) {
        g_os_error = ERROR_NOT_ENOUGH_MEMORY;
        return 0;
    }
    h = FindFirstFileW(w, &fd);
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND) {
            return 1; /* the directory exists and has no entries */
        }
        g_os_error = (unsigned long)e;
        return 0;
    }
    for (;;) {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
            result = 2;
            break;
        }
        if (!FindNextFileW(h, &fd)) {
            DWORD e = GetLastError();
            if (e != ERROR_NO_MORE_FILES) {
                g_os_error = (unsigned long)e;
                result = 0;
            }
            break;
        }
    }
    (void)FindClose(h);
    return result;
#else
    DIR* d;
    struct dirent* ent;
    int result = 1;
    d = opendir(abs_dir);
    if (d == NULL) {
        capture_os_error();
        return 0;
    }
    for (;;) {
        errno = 0;
        ent = readdir(d);
        if (ent == NULL) {
            if (errno != 0) {
                capture_os_error();
                result = 0;
            }
            break;
        }
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        result = 2;
        break;
    }
    (void)closedir(d);
    return result;
#endif
}

/* Exclusive creation of main.jde with the frozen template.  Never overwrites;
 * plat_write_new_file removes a partial file it created when writing fails. */
static bool project_write_main(const char* main_abs) {
#if defined(JADEER_CLI_TESTING)
    if (g_project_test_fail_write) {
        g_os_error = 5u;
        return false;
    }
#endif
    g_os_error = 0;
    return plat_write_new_file(main_abs, (const unsigned char*)k_project_template,
                               PROJECT_TEMPLATE_LEN);
}

/* Exclusive creation of jadeer.json with the full default manifest for the
 * project directory name.  Never overwrites; plat_write_new_file removes a
 * partial file it created when writing fails. */
static bool project_write_json(const char* json_abs, const char* project_name) {
    char* text;
    size_t text_len;
    bool ok;
#if defined(JADEER_CLI_TESTING)
    if (g_project_test_fail_json_write) {
        g_os_error = 5u;
        return false;
    }
#endif
    text = project_json_template_for_name(project_name);
    if (text == NULL) {
        g_os_error = 5u;
        return false;
    }
    text_len = strlen(text);
    g_os_error = 0;
    ok = plat_write_new_file(json_abs, (const unsigned char*)text, text_len);
    free(text);
    return ok;
}

/* stdout success block shared by `new` and a first-time `init`. */
static void project_print_created(const char* lead, const char* display) {
    out_puts("jadeer: ");
    out_puts(lead);
    out_puts(display);
    out_puts("\n\nNext steps:\n  cd \"");
    out_puts(display);
    out_puts("\"\n  jadeer run main.jde\n");
    (void)fflush(g_out);
}

/* jadeer new <path>: create the missing directory chain (or accept an existing
 * empty directory) and write main.jde exclusively.  Exit codes: 0, 3. */
static int project_command_new(const char* display) {
    char* cwd = NULL;
    char* abs = NULL;
    char* main_abs = NULL;
    char* main_display = NULL;
    char* json_abs = NULL;
    char* json_display = NULL;
    char* project_name = NULL;
    StrList missing; /* directories to create, deepest first */
    size_t i;
    int rc = 3;

    sl_init(&missing);
    cwd = plat_get_cwd();
    if (cwd == NULL) {
        err_printf("cannot determine the current directory");
        return 3;
    }
    abs = normalize_abs(cwd, display);
    free(cwd);
    if (abs == NULL) {
        err_printf("out of memory while resolving the project path");
        return 3;
    }
    if (project_path_is_root(abs)) {
        err_printf("refusing to initialize a filesystem root: %s", display);
        goto done;
    }
    main_display = project_main_display(display);
    if (main_display == NULL) {
        err_printf("out of memory while resolving the project path");
        goto done;
    }
    json_display = project_json_display(display);
    if (json_display == NULL) {
        err_printf("out of memory while resolving the project path");
        goto done;
    }
    project_name = project_dir_name(abs);
    if (project_name == NULL) {
        err_printf("out of memory while resolving the project path");
        goto done;
    }
    if (plat_is_directory(abs)) {
        int scan = project_scan_dir(abs);
        if (scan == 0) {
            char reason[640];
            project_os_reason(reason, sizeof(reason));
            err_printf("cannot read project directory: %s: %s", display, reason);
            goto done;
        }
        if (scan == 2) {
            err_printf("project directory is not empty: %s", display);
            goto done;
        }
        /* Existing empty directory: accepted, but not owned by this call. */
    } else if (plat_path_exists(abs)) {
        err_printf("project path exists and is not a directory: %s", display);
        goto done;
    } else {
        char* cur = xstrdup(abs);
        if (cur == NULL) {
            err_printf("out of memory while resolving the project path");
            goto done;
        }
        while (!plat_path_exists(cur)) {
            char* parent = NULL;
            if (!project_path_is_root(cur)) {
                parent = path_parent_new(cur);
                if (parent == NULL) {
                    free(cur);
                    cur = NULL;
                    err_printf("out of memory while resolving the project path");
                    goto done;
                }
            }
            sl_push(&missing, cur);
            if (missing.oom) {
                free(parent);
                cur = NULL;
                err_printf("out of memory while resolving the project path");
                goto done;
            }
            if (parent == NULL) {
                /* The walk reached a root that does not exist (for example a
                 * drive that is not ready).  Let mkdir report the OS reason. */
                cur = NULL;
                break;
            }
            cur = parent;
        }
        free(cur);
        /* Create from the outermost missing directory inwards. */
        i = missing.count;
        while (i > 0) {
            bool made;
            i--;
#if defined(JADEER_CLI_TESTING)
            ++g_project_test_mkdir_attempts;
            if (g_project_test_fail_mkdir_at > 0 &&
                g_project_test_mkdir_attempts == g_project_test_fail_mkdir_at) {
                g_os_error = 5u;
                made = false;
            } else {
                made = plat_mkdir(missing.items[i]);
            }
#else
            made = plat_mkdir(missing.items[i]);
#endif
            if (!made) {
                char reason[640];
                /* On failure only the entries after i were created by this
                 * call; remove them innermost first (missing.items[i + 1] is
                 * the directory created immediately before the failed one). */
                size_t j;
                project_os_reason(reason, sizeof(reason));
                for (j = i + 1; j < missing.count; ++j) {
                    plat_remove_dir(missing.items[j]);
                }
                err_printf("cannot create project directory: %s: %s", missing.items[i], reason);
                goto done;
            }
        }
    }
    main_abs = path_join(abs, "main.jde");
    json_abs = path_join(abs, "jadeer.json");
    if (main_abs == NULL || json_abs == NULL) {
        for (i = 0; i < missing.count; ++i) {
            plat_remove_dir(missing.items[i]);
        }
        err_printf("out of memory while resolving the project path");
        goto done;
    }
    if (!project_write_main(main_abs)) {
        char reason[640];
        project_os_reason(reason, sizeof(reason));
        /* Roll back exactly the directories this call created, innermost
         * first.  An existing empty directory is never in `missing`. */
        for (i = 0; i < missing.count; ++i) {
            plat_remove_dir(missing.items[i]);
        }
        err_printf("cannot write main.jde: %s: %s", main_display, reason);
        goto done;
    }
    if (!project_write_json(json_abs, project_name)) {
        char reason[640];
        project_os_reason(reason, sizeof(reason));
        /* main.jde was created by this call; remove it before rolling back
         * directories.  An existing empty target directory is never removed. */
        plat_remove_file(main_abs);
        for (i = 0; i < missing.count; ++i) {
            plat_remove_dir(missing.items[i]);
        }
        err_printf("cannot write jadeer.json: %s: %s", json_display, reason);
        goto done;
    }
    project_print_created("created project: ", display);
    rc = 0;

done:
    sl_free(&missing);
    free(project_name);
    free(json_display);
    free(json_abs);
    free(main_display);
    free(main_abs);
    free(abs);
    return rc;
}

/* jadeer init [path]: add main.jde to an existing directory (never creates a
 * directory; never modifies an existing file).  Exit codes: 0, 3. */
static int project_command_init(const char* display) {
    char* cwd = NULL;
    char* abs = NULL;
    char* main_abs = NULL;
    char* main_display = NULL;
    char* json_abs = NULL;
    char* json_display = NULL;
    char* project_name = NULL;
    int rc = 3;

    cwd = plat_get_cwd();
    if (cwd == NULL) {
        err_printf("cannot determine the current directory");
        return 3;
    }
    abs = normalize_abs(cwd, display);
    free(cwd);
    if (abs == NULL) {
        err_printf("out of memory while resolving the project path");
        return 3;
    }
    if (project_path_is_root(abs)) {
        err_printf("refusing to initialize a filesystem root: %s", display);
        goto done;
    }
    main_display = project_main_display(display);
    if (main_display == NULL) {
        err_printf("out of memory while resolving the project path");
        goto done;
    }
    json_display = project_json_display(display);
    if (json_display == NULL) {
        err_printf("out of memory while resolving the project path");
        goto done;
    }
    project_name = project_dir_name(abs);
    if (project_name == NULL) {
        err_printf("out of memory while resolving the project path");
        goto done;
    }
    if (!plat_is_directory(abs)) {
        if (plat_path_exists(abs)) {
            err_printf("project path is not a directory: %s", display);
        } else {
            err_printf("project directory not found: %s", display);
        }
        goto done;
    }
    main_abs = path_join(abs, "main.jde");
    json_abs = path_join(abs, "jadeer.json");
    if (main_abs == NULL || json_abs == NULL) {
        err_printf("out of memory while resolving the project path");
        goto done;
    }
    if (project_entry_exists(main_abs)) {
        unsigned char* data = NULL;
        size_t len = 0;
        g_os_error = 0;
        if (!plat_read_file(main_abs, &data, &len)) {
            char reason[640];
            project_os_reason(reason, sizeof(reason));
            err_printf("cannot read main.jde: %s: %s", main_display, reason);
            goto done;
        }
        if (len == PROJECT_TEMPLATE_LEN && memcmp(data, k_project_template, len) == 0) {
            free(data);
            if (!project_entry_exists(json_abs)) {
                if (!project_write_json(json_abs, project_name)) {
                    char reason[640];
                    project_os_reason(reason, sizeof(reason));
                    err_printf("cannot write jadeer.json: %s: %s", json_display, reason);
                    goto done;
                }
            }
            out_puts("jadeer: project already initialized: ");
            out_puts(display);
            out_puts("\n");
            (void)fflush(g_out);
            rc = 0;
            goto done;
        }
        free(data);
        err_printf("main.jde already exists with different content: %s", main_display);
        goto done;
    }
    if (!project_write_main(main_abs)) {
        char reason[640];
        project_os_reason(reason, sizeof(reason));
        err_printf("cannot write main.jde: %s: %s", main_display, reason);
        goto done;
    }
    if (!project_entry_exists(json_abs)) {
        if (!project_write_json(json_abs, project_name)) {
            char reason[640];
            project_os_reason(reason, sizeof(reason));
            /* Only roll back the main.jde created by this call.  Any existing
             * jadeer.json was never touched. */
            plat_remove_file(main_abs);
            err_printf("cannot write jadeer.json: %s: %s", json_display, reason);
            goto done;
        }
    }
    project_print_created("initialized project: ", display);
    rc = 0;

done:
    free(project_name);
    free(json_display);
    free(json_abs);
    free(main_display);
    free(main_abs);
    free(abs);
    return rc;
}

/* ==========================================================================
 * Child processes
 * ========================================================================== */

typedef struct ProcResult {
    bool started;
    int exit_code;
    bool abnormal;
    char error[300];
} ProcResult;

static void proc_result_init(ProcResult* r) {
    memset(r, 0, sizeof(*r));
    r->started = false;
    r->exit_code = -1;
    r->abnormal = false;
    r->error[0] = '\0';
}

#if defined(_WIN32)

typedef struct WBuf {
    wchar_t* data;
    size_t len;
    size_t cap;
    int oom;
} WBuf;

static void wbuf_init(WBuf* b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    b->oom = 0;
}

static int wbuf_reserve(WBuf* b, size_t extra) {
    size_t need;
    size_t cap;
    wchar_t* p;
    if (b->oom) {
        return 0;
    }
    if (extra > SIZE_MAX - b->len - 2u) {
        b->oom = 1;
        return 0;
    }
    need = b->len + extra + 1u;
    if (need <= b->cap) {
        return 1;
    }
    cap = b->cap ? b->cap : 128u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    p = (wchar_t*)realloc(b->data, cap * sizeof(wchar_t));
    if (p == NULL) {
        b->oom = 1;
        return 0;
    }
    b->data = p;
    b->cap = cap;
    return 1;
}

static void wbuf_putc(WBuf* b, wchar_t c) {
    if (b->oom) {
        return;
    }
    if (!wbuf_reserve(b, 1u)) {
        return;
    }
    b->data[b->len++] = c;
    b->data[b->len] = L'\0';
}

static void wbuf_puts(WBuf* b, const wchar_t* s) {
    size_t n = wcslen(s);
    if (n == 0 || b->oom) {
        return;
    }
    if (!wbuf_reserve(b, n)) {
        return;
    }
    memcpy(b->data + b->len, s, n * sizeof(wchar_t));
    b->len += n;
    b->data[b->len] = L'\0';
}

static void win_quote_arg(WBuf* out, const wchar_t* arg) {
    const wchar_t* p;
    bool need_quote = (*arg == L'\0');
    for (p = arg; *p != L'\0'; ++p) {
        if (*p == L' ' || *p == L'\t' || *p == L'"') {
            need_quote = true;
            break;
        }
    }
    if (!need_quote) {
        wbuf_puts(out, arg);
        return;
    }
    wbuf_putc(out, L'"');
    p = arg;
    for (;;) {
        size_t backslashes = 0;
        size_t k;
        while (*p == L'\\') {
            ++p;
            ++backslashes;
        }
        if (*p == L'\0') {
            for (k = 0; k < backslashes * 2u; ++k) {
                wbuf_putc(out, L'\\');
            }
            break;
        }
        if (*p == L'"') {
            for (k = 0; k < backslashes * 2u + 1u; ++k) {
                wbuf_putc(out, L'\\');
            }
            wbuf_putc(out, L'"');
        } else {
            for (k = 0; k < backslashes; ++k) {
                wbuf_putc(out, L'\\');
            }
            wbuf_putc(out, *p);
        }
        ++p;
    }
    wbuf_putc(out, L'"');
}

/* Build a CreateProcessW command line from a UTF-8 argv vector. */
static wchar_t* win_make_command_line(char* const* argv) {
    WBuf b;
    int i;
    wbuf_init(&b);
    for (i = 0; argv[i] != NULL; ++i) {
        wchar_t* wa;
        if (i > 0) {
            wbuf_putc(&b, L' ');
        }
        wa = win_from_utf8(argv[i]);
        if (wa == NULL) {
            b.oom = 1;
            break;
        }
        win_quote_arg(&b, wa);
        free(wa);
    }
    if (b.oom) {
        free(b.data);
        return NULL;
    }
    if (b.data == NULL) {
        b.data = (wchar_t*)calloc(1u, sizeof(wchar_t));
    }
    return b.data;
}

static ProcResult spawn_capture_impl(const char* exe, char* const* argv, const char* cwd,
                                     const char* out_path, const char* err_path) {
    ProcResult r;
    wchar_t* wexe = NULL;
    wchar_t* wcwd = NULL;
    wchar_t* wcmd = NULL;
    wchar_t* wout = NULL;
    wchar_t* werr = NULL;
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE hout = INVALID_HANDLE_VALUE;
    HANDLE herr = INVALID_HANDLE_VALUE;
    HANDLE hin = INVALID_HANDLE_VALUE;
    BOOL created = FALSE;
    DWORD code = 0;

    proc_result_init(&r);
    wexe = win_from_utf8(exe);
    wcwd = win_from_utf8(cwd);
    wcmd = win_make_command_line(argv);
    wout = win_from_utf8(out_path);
    werr = win_from_utf8(err_path);
    if (wexe == NULL || wcwd == NULL || wcmd == NULL || wout == NULL || werr == NULL) {
        (void)snprintf(r.error, sizeof(r.error), "out of memory");
        goto cleanup;
    }
    memset(&sa, 0, sizeof(sa));
    sa.nLength = (DWORD)sizeof(sa);
    sa.bInheritHandle = TRUE;
    hout = CreateFileW(wout, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hout == INVALID_HANDLE_VALUE) {
        capture_os_error();
        (void)snprintf(r.error, sizeof(r.error), "cannot create compiler stdout file: %s", os_error_text());
        goto cleanup;
    }
    herr = CreateFileW(werr, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (herr == INVALID_HANDLE_VALUE) {
        capture_os_error();
        (void)snprintf(r.error, sizeof(r.error), "cannot create compiler stderr file: %s", os_error_text());
        goto cleanup;
    }
    hin = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hin == INVALID_HANDLE_VALUE) {
        capture_os_error();
        (void)snprintf(r.error, sizeof(r.error), "cannot open NUL: %s", os_error_text());
        goto cleanup;
    }
    memset(&si, 0, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hin;
    si.hStdOutput = hout;
    si.hStdError = herr;
    memset(&pi, 0, sizeof(pi));
    created = CreateProcessW(wexe, wcmd, NULL, NULL, TRUE, 0, NULL, wcwd, &si, &pi);
    if (!created) {
        capture_os_error();
        (void)snprintf(r.error, sizeof(r.error), "%s", os_error_text());
        goto cleanup;
    }
    (void)WaitForSingleObject(pi.hProcess, INFINITE);
    if (!GetExitCodeProcess(pi.hProcess, &code)) {
        capture_os_error();
        (void)snprintf(r.error, sizeof(r.error), "cannot query compiler exit code: %s", os_error_text());
        (void)CloseHandle(pi.hThread);
        (void)CloseHandle(pi.hProcess);
        goto cleanup;
    }
    (void)CloseHandle(pi.hThread);
    (void)CloseHandle(pi.hProcess);
    r.started = true;
    if (code > 0x7FFFFFFFu) {
        r.abnormal = true;
        r.exit_code = -1;
    } else {
        r.exit_code = (int)code;
    }

cleanup:
    if (hout != INVALID_HANDLE_VALUE) {
        (void)CloseHandle(hout);
    }
    if (herr != INVALID_HANDLE_VALUE) {
        (void)CloseHandle(herr);
    }
    if (hin != INVALID_HANDLE_VALUE) {
        (void)CloseHandle(hin);
    }
    free(wexe);
    free(wcwd);
    free(wcmd);
    free(wout);
    free(werr);
    return r;
}

static ProcResult spawn_inherit_impl(const char* exe, char* const* argv, const char* cwd) {
    ProcResult r;
    wchar_t* wexe = NULL;
    wchar_t* wcwd = NULL;
    wchar_t* wcmd = NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE src[3];
    HANDLE dup[3];
    int i;
    BOOL created = FALSE;
    DWORD code = 0;

    proc_result_init(&r);
    wexe = win_from_utf8(exe);
    wcwd = win_from_utf8(cwd);
    wcmd = win_make_command_line(argv);
    if (wexe == NULL || wcwd == NULL || wcmd == NULL) {
        (void)snprintf(r.error, sizeof(r.error), "out of memory");
        goto cleanup;
    }
    src[0] = GetStdHandle(STD_INPUT_HANDLE);
    src[1] = GetStdHandle(STD_OUTPUT_HANDLE);
    src[2] = GetStdHandle(STD_ERROR_HANDLE);
    for (i = 0; i < 3; ++i) {
        dup[i] = INVALID_HANDLE_VALUE;
        if (src[i] != NULL && src[i] != INVALID_HANDLE_VALUE) {
            if (!DuplicateHandle(GetCurrentProcess(), src[i], GetCurrentProcess(), &dup[i], 0,
                                 TRUE, DUPLICATE_SAME_ACCESS)) {
                dup[i] = INVALID_HANDLE_VALUE;
            }
        }
        if (dup[i] == INVALID_HANDLE_VALUE) {
            SECURITY_ATTRIBUTES sa;
            memset(&sa, 0, sizeof(sa));
            sa.nLength = (DWORD)sizeof(sa);
            sa.bInheritHandle = TRUE;
            dup[i] = CreateFileW(L"NUL", (i == 0) ? GENERIC_READ : GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
        }
    }
    if (dup[0] == INVALID_HANDLE_VALUE || dup[1] == INVALID_HANDLE_VALUE ||
        dup[2] == INVALID_HANDLE_VALUE) {
        capture_os_error();
        (void)snprintf(r.error, sizeof(r.error), "cannot prepare standard handles: %s", os_error_text());
        goto cleanup;
    }
    memset(&si, 0, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = dup[0];
    si.hStdOutput = dup[1];
    si.hStdError = dup[2];
    memset(&pi, 0, sizeof(pi));
    created = CreateProcessW(wexe, wcmd, NULL, NULL, TRUE, 0, NULL, wcwd, &si, &pi);
    if (!created) {
        capture_os_error();
        (void)snprintf(r.error, sizeof(r.error), "%s", os_error_text());
        goto cleanup;
    }
    (void)WaitForSingleObject(pi.hProcess, INFINITE);
    if (!GetExitCodeProcess(pi.hProcess, &code)) {
        capture_os_error();
        (void)snprintf(r.error, sizeof(r.error), "cannot query jadeer-vm exit code: %s", os_error_text());
        (void)CloseHandle(pi.hThread);
        (void)CloseHandle(pi.hProcess);
        goto cleanup;
    }
    (void)CloseHandle(pi.hThread);
    (void)CloseHandle(pi.hProcess);
    r.started = true;
    if (code > 0x7FFFFFFFu) {
        r.abnormal = true;
        r.exit_code = -1;
    } else {
        r.exit_code = (int)code;
    }

cleanup:
    for (i = 0; i < 3; ++i) {
        if (dup[i] != INVALID_HANDLE_VALUE) {
            (void)CloseHandle(dup[i]);
        }
    }
    free(wexe);
    free(wcwd);
    free(wcmd);
    return r;
}

#else /* POSIX */

static ProcResult spawn_capture_impl(const char* exe, char* const* argv, const char* cwd,
                                     const char* out_path, const char* err_path) {
    ProcResult r;
    int fo;
    int fe;
    pid_t pid;
    int status = 0;

    proc_result_init(&r);
    fo = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fo < 0) {
        (void)snprintf(r.error, sizeof(r.error), "cannot open %s: %s", out_path, strerror(errno));
        return r;
    }
    fe = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fe < 0) {
        (void)snprintf(r.error, sizeof(r.error), "cannot open %s: %s", err_path, strerror(errno));
        (void)close(fo);
        return r;
    }
    pid = fork();
    if (pid < 0) {
        (void)snprintf(r.error, sizeof(r.error), "fork: %s", strerror(errno));
        (void)close(fo);
        (void)close(fe);
        return r;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            if (devnull > 2) {
                (void)close(devnull);
            }
        }
        (void)dup2(fo, STDOUT_FILENO);
        (void)dup2(fe, STDERR_FILENO);
        if (fo > 2) {
            (void)close(fo);
        }
        if (fe > 2) {
            (void)close(fe);
        }
        if (chdir(cwd) != 0) {
            _exit(126);
        }
        execv(exe, argv);
        _exit(127);
    }
    (void)close(fo);
    (void)close(fe);
    for (;;) {
        pid_t w = waitpid(pid, &status, 0);
        if (w == pid) {
            break;
        }
        if (w < 0 && errno == EINTR) {
            continue;
        }
        (void)snprintf(r.error, sizeof(r.error), "waitpid: %s", strerror(errno));
        return r;
    }
    r.started = true;
    if (WIFEXITED(status)) {
        r.exit_code = WEXITSTATUS(status);
    } else {
        r.abnormal = true;
        r.exit_code = -1;
    }
    return r;
}

static ProcResult spawn_inherit_impl(const char* exe, char* const* argv, const char* cwd) {
    ProcResult r;
    pid_t pid;
    int status = 0;
    (void)cwd;

    proc_result_init(&r);
    pid = fork();
    if (pid < 0) {
        (void)snprintf(r.error, sizeof(r.error), "fork: %s", strerror(errno));
        return r;
    }
    if (pid == 0) {
        execv(exe, argv);
        _exit(127);
    }
    for (;;) {
        pid_t w = waitpid(pid, &status, 0);
        if (w == pid) {
            break;
        }
        if (w < 0 && errno == EINTR) {
            continue;
        }
        (void)snprintf(r.error, sizeof(r.error), "waitpid: %s", strerror(errno));
        return r;
    }
    r.started = true;
    if (WIFEXITED(status)) {
        r.exit_code = WEXITSTATUS(status);
    } else {
        r.abnormal = true;
        r.exit_code = -1;
    }
    return r;
}

#endif

static ProcResult spawn_capture(const char* exe, char* const* argv, const char* cwd,
                                const char* out_path, const char* err_path) {
    return spawn_capture_impl(exe, argv, cwd, out_path, err_path);
}

static ProcResult spawn_inherit(const char* exe, char* const* argv, const char* cwd) {
    return spawn_inherit_impl(exe, argv, cwd);
}

/* ==========================================================================
 * Run context, toolchain discovery, temporary workspace & cleanup
 * ========================================================================== */

typedef struct RunCtx {
    const CliOptions* o;
    uint64_t pid;
    unsigned int counter;
    char* cwd;
    char* entry_abs;
    char* sema_abs;
    char* diag_abs;
    char* out_abs;
    const char* out_display;
    char* derived_out;
    char* out_dir_abs;            /* manifest build.outDir to create on publish */
    char* exe_path;
    char* exe_dir;
    char* stage1;
    char* vm;
    char* source_root;
    char* tmp_root;
    char* workspace;
    char* ws_diag;
    char* ws_stdout;
    char* ws_stderr;
    char* ws_symbols;
    char* tmp_image;
    bool tmp_image_is_build_publish;
    char* tmp_diag_publish;
    /* t4: comma separated project modules passed to a new stage1 (NULL if none). */
    char* project_modules;
} RunCtx;

static void push_candidate(StrList* l, const char* cwd, char* raw) {
    char* normalized;
    if (raw == NULL) {
        l->oom = 1;
        return;
    }
    normalized = normalize_abs(cwd, raw);
    free(raw);
    sl_push(l, normalized);
}

/* First candidate (in order) that is a readable regular file. */
static char* pick_first_file(StrList* candidates) {
    size_t i;
    for (i = 0; i < candidates->count; ++i) {
        const char* c = candidates->items[i];
        if (plat_is_regular_file(c) && plat_file_readable(c)) {
            return xstrdup(c);
        }
    }
    return NULL;
}

/* VM v3 contract section 4.4: reject a pre-v3 stage1 image before spawning
 * the VM, naming the version and pointing at the bootstrap script. */
static bool stage1_header_is_v3(const char* path) {
    unsigned char* data = NULL;
    size_t len = 0;
    bool ok = true;
    if (!plat_read_file(path, &data, &len)) {
        return true; /* let the VM report the read/load failure */
    }
    if (data != NULL && len >= 12 && memcmp(data, "JADEERBC", 8) == 0) {
        unsigned v = (unsigned)data[8] | ((unsigned)data[9] << 8) |
                     ((unsigned)data[10] << 16) | ((unsigned)data[11] << 24);
        if (v != 3u) {
            err_printf("stage1.jbc is .jbc v%u; this CLI needs a .jbc v3 stage1 (rebuild it with scripts/selfhost-bootstrap.ps1, see docs/JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md section 14)", v);
            ok = false;
        }
    }
    free(data);
    return ok;
}

static char* resolve_stage1(const char* cwd, const char* exe_dir) {
    char* env = plat_getenv_utf8("JADEER_STAGE1");
    StrList cands;
    char* result = NULL;
    char* r;

    if (env != NULL && env[0] != '\0') {
        char* abs = normalize_abs(cwd, env);
        if (abs == NULL || !plat_is_regular_file(abs) || !plat_file_readable(abs)) {
            err_printf("JADEER_STAGE1 does not name a readable file: %s", env);
            free(abs);
            free(env);
            return NULL;
        }
        free(env);
        if (!stage1_header_is_v3(abs)) {
            free(abs);
            return NULL;
        }
        return abs;
    }
    free(env);
    sl_init(&cands);
    push_candidate(&cands, cwd, path_join(exe_dir, "stage1.jbc"));
    push_candidate(&cands, cwd, path_join(exe_dir, "selfhost/stage1.jbc"));
    push_candidate(&cands, cwd, normalize_abs(exe_dir, "../selfhost/stage1.jbc"));
    r = xstrdup(exe_dir);
    while (r != NULL) {
        char* raw = path_join(r, "build/selfhost/stage1.jbc");
        char* parent;
        push_candidate(&cands, cwd, raw);
        parent = path_parent_new(r);
        free(r);
        r = parent;
    }
    push_candidate(&cands, cwd, normalize_abs(exe_dir, "../lib/jadeer/stage1.jbc"));
    if (!cands.oom) {
        result = pick_first_file(&cands);
    }
    sl_free(&cands);
    if (result == NULL) {
        err_printf("stage1.jbc not found (searched relative to executable directory and its ancestors; set JADEER_STAGE1)");
    } else if (!stage1_header_is_v3(result)) {
        free(result);
        result = NULL;
    }
    return result;
}

static char* resolve_vm(const char* cwd, const char* exe_dir) {
    char* env = plat_getenv_utf8("JADEER_VM");
    const char* vm_name = JADEER_VM_NAME;
    StrList cands;
    char* result = NULL;
    char* r;
    size_t i;

    if (env != NULL && env[0] != '\0') {
        char* abs = normalize_abs(cwd, env);
        if (abs == NULL || !plat_startable_file(abs)) {
            err_printf("JADEER_VM does not name an executable file: %s", env);
            free(abs);
            free(env);
            return NULL;
        }
        free(env);
        return abs;
    }
    free(env);
    sl_init(&cands);
    push_candidate(&cands, cwd, path_join(exe_dir, vm_name));
    r = xstrdup(exe_dir);
    while (r != NULL) {
        char* raw1 = path_join(r, "build/Release");
        char* raw2 = path_join(r, "build");
        char* cand1 = path_join(raw1, vm_name);
        char* cand2 = path_join(raw2, vm_name);
        char* parent;
        free(raw1);
        free(raw2);
        push_candidate(&cands, cwd, cand1);
        push_candidate(&cands, cwd, cand2);
        parent = path_parent_new(r);
        free(r);
        r = parent;
    }
    if (!cands.oom) {
        for (i = 0; i < cands.count; ++i) {
            const char* c = cands.items[i];
            if (plat_startable_file(c)) {
                result = xstrdup(c);
                break;
            }
        }
    }
    sl_free(&cands);
    if (result == NULL) {
        err_printf("jadeer-vm not found (searched relative to executable directory and its ancestors; set JADEER_VM)");
    }
    return result;
}

static bool source_root_ok(const char* root) {
    char* table = path_join(root, "compiler/src/lexer/unicode_scalars.txt");
    bool ok;
    if (table == NULL) {
        return false;
    }
    ok = plat_is_regular_file(table) && plat_file_readable(table);
    free(table);
    return ok;
}

/* Resolve the optional legacy compiler source root.  A non-empty
 * JADEER_SOURCE_ROOT is validated strictly: an invalid value is a hard error
 * (`*hard_error` is set and the caller exits 3).  Otherwise the first
 * executable ancestor that holds a readable table is used, or NULL when there
 * is none: jadeer-vm itself provides the Unicode scalar table, so a compiler
 * source tree is no longer required. */
static char* resolve_source_root(const char* cwd, const char* exe_dir, bool* hard_error) {
    char* env = plat_getenv_utf8("JADEER_SOURCE_ROOT");
    char* result = NULL;
    char* r;

    *hard_error = false;
    if (env != NULL && env[0] != '\0') {
        char* abs = normalize_abs(cwd, env);
        if (abs == NULL || !source_root_ok(abs)) {
            err_printf("JADEER_SOURCE_ROOT has no readable compiler/src/lexer/unicode_scalars.txt: %s", env);
            *hard_error = true;
            free(abs);
            free(env);
            return NULL;
        }
        free(env);
        return abs;
    }
    free(env);
    r = xstrdup(exe_dir);
    while (r != NULL) {
        char* parent;
        if (source_root_ok(r)) {
            result = r;
            break;
        }
        parent = path_parent_new(r);
        free(r);
        r = parent;
    }
    /* No source root is fine: the VM synthesizes the table (ADR C'). */
    return result;
}

static char* create_workspace(const char* tmp_root, uint64_t pid, unsigned int* counter) {
    int tries;
    for (tries = 0; tries < 100000; ++tries) {
        Buf name;
        char* candidate;
        (*counter)++;
        buf_init(&name);
        buf_puts(&name, tmp_root);
#if defined(_WIN32)
        if (name.len > 0 && name.data[name.len - 1] != '\\') {
            buf_putc(&name, '\\');
        }
#else
        if (name.len > 0 && name.data[name.len - 1] != '/') {
            buf_putc(&name, '/');
        }
#endif
        buf_puts(&name, "jadeer-");
        buf_u64(&name, pid);
        buf_putc(&name, '-');
        buf_u64(&name, (uint64_t)*counter);
        if (name.oom) {
            buf_free(&name);
            return NULL;
        }
        candidate = buf_take(&name);
        if (plat_mkdir(candidate)) {
            return candidate;
        }
        if (plat_is_directory(candidate)) {
            free(candidate);
            continue;
        }
        free(candidate);
        return NULL;
    }
    return NULL;
}

/* <base>.jadeer-tmp-<pid>-<counter> that does not exist yet. */
static char* make_publish_tmp(const char* base, uint64_t pid, unsigned int* counter) {
    int tries;
    for (tries = 0; tries < 100000; ++tries) {
        Buf b;
        char* candidate;
        (*counter)++;
        buf_init(&b);
        buf_puts(&b, base);
        buf_puts(&b, ".jadeer-tmp-");
        buf_u64(&b, pid);
        buf_putc(&b, '-');
        buf_u64(&b, (uint64_t)*counter);
        if (b.oom) {
            buf_free(&b);
            return NULL;
        }
        candidate = buf_take(&b);
        if (!plat_path_exists(candidate)) {
            return candidate;
        }
        free(candidate);
    }
    return NULL;
}

static char* derive_default_output(const char* entry_raw) {
    size_t n = strlen(entry_raw);
    Buf b;
    buf_init(&b);
    if (n >= 4u && memcmp(entry_raw + n - 4u, ".jde", 4u) == 0) {
        buf_append(&b, entry_raw, n - 4u);
    } else {
        buf_append(&b, entry_raw, n);
    }
    buf_puts(&b, ".jbc");
    if (b.oom) {
        buf_free(&b);
        return NULL;
    }
    return buf_take(&b);
}

/* Basename of entry_abs with the same `.jde` -> `.jbc` default naming rule as
 * derive_default_output, used when build.outDir is configured without
 * build.artifactName. */
static char* derive_default_artifact_name(const char* entry_abs) {
    const char* base = entry_abs;
    const char* p;
    for (p = entry_abs; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return derive_default_output(base);
}

static void cleanup_ctx(RunCtx* c) {
    size_t i;
    if (c->tmp_diag_publish != NULL) {
        plat_remove_file(c->tmp_diag_publish);
        free(c->tmp_diag_publish);
        c->tmp_diag_publish = NULL;
    }
    if (c->tmp_image != NULL) {
        if (c->tmp_image_is_build_publish) {
            plat_remove_file(c->tmp_image);
        }
        free(c->tmp_image);
        c->tmp_image = NULL;
    }
    if (c->workspace != NULL) {
        static const char* const ws_files[] = {
            "diagnostics.json", "image.jbc", "symbols.json", "compiler.out", "compiler.err"
        };
        for (i = 0; i < sizeof(ws_files) / sizeof(ws_files[0]); ++i) {
            char* f = path_join(c->workspace, ws_files[i]);
            if (f != NULL) {
                plat_remove_file(f);
                free(f);
            }
        }
        plat_remove_dir(c->workspace);
        free(c->workspace);
        c->workspace = NULL;
    }
    free(c->ws_diag);
    free(c->ws_stdout);
    free(c->ws_stderr);
    free(c->ws_symbols);
    free(c->cwd);
    free(c->entry_abs);
    free(c->sema_abs);
    free(c->diag_abs);
    free(c->out_abs);
    free(c->derived_out);
    free(c->out_dir_abs);
    free(c->exe_path);
    free(c->exe_dir);
    free(c->stage1);
    free(c->vm);
    free(c->source_root);
    free(c->tmp_root);
    free(c->project_modules);
    c->project_modules = NULL;
}

/* Publish diagnostics bytes to the user path via a same-directory temporary
 * file and an atomic replace.  Returns false after printing a jadeer error. */
static bool publish_document(RunCtx* c, const char* dest_abs, const char* dest_display,
                             const unsigned char* data, size_t len) {
    char* tmp = make_publish_tmp(dest_abs, c->pid, &c->counter);
    if (tmp == NULL) {
        err_printf("cannot write diagnostics: %s: cannot create a unique temporary file", dest_display);
        return false;
    }
    c->tmp_diag_publish = tmp;
    if (!plat_write_new_file(c->tmp_diag_publish, data, len)) {
        err_printf("cannot write diagnostics: %s: %s", dest_display, os_error_text());
        return false;
    }
    if (!plat_move_replace(c->tmp_diag_publish, dest_abs)) {
        err_printf("cannot write diagnostics: %s: %s", dest_display, os_error_text());
        return false;
    }
    free(c->tmp_diag_publish);
    c->tmp_diag_publish = NULL;
    return true;
}

/* Atomic publication of a symbols document: same-directory temporary file, then a
 * replace.  On any failure the temporary file is removed by cleanup_ctx and the
 * destination keeps its previous contents (or stays absent). */
static bool publish_symbols(RunCtx* c, const char* dest_abs, const char* dest_display,
                            const unsigned char* data, size_t len) {
    char* tmp = make_publish_tmp(dest_abs, c->pid, &c->counter);
    if (tmp == NULL) {
        err_printf("cannot write output: %s: cannot create a unique temporary file", dest_display);
        return false;
    }
    c->tmp_diag_publish = tmp;
    if (!plat_write_new_file(c->tmp_diag_publish, data, len)) {
        err_printf("cannot write output: %s: %s", dest_display, os_error_text());
        return false;
    }
    if (!plat_move_replace(c->tmp_diag_publish, dest_abs)) {
        err_printf("cannot write output: %s: %s", dest_display, os_error_text());
        return false;
    }
    free(c->tmp_diag_publish);
    c->tmp_diag_publish = NULL;
    return true;
}

/* ==========================================================================
 * The build/check/run pipeline
 * ========================================================================== */

/* ==========================================================================
 * t4: project module scanning for the trait global namespace.
 *
 * The stage1 compiler's project loader follows imports.  Traits live in a
 * project-global namespace that needs no import, so a module that only
 * declares a trait must still be reachable from the entry module (e.g.
 * `class Dog: uses Loud` with Loud declared in an unimported sibling file).
 * The new compiler accepts an extra `--project-modules <csv>` option.  Old
 * seeds/candidates do not understand it, so the CLI only appends it when the
 * stage1 image actually contains that option string (new compiler sources
 * carry the literal in main.jde; old images do not).  Old argv is untouched.
 * ========================================================================== */

static bool stage1_supports_project_modules(const char* stage1_path) {
    unsigned char* data = NULL;
    size_t len = 0;
    const char* needle = "--project-modules";
    size_t nl = strlen(needle);
    bool found = false;
    size_t i;
    if (stage1_path == NULL) {
        return false;
    }
    if (!plat_read_file(stage1_path, &data, &len)) {
        return false;
    }
    if (data != NULL && len >= nl) {
        for (i = 0; i + nl <= len; ++i) {
            if (memcmp(data + i, needle, nl) == 0) {
                found = true;
                break;
            }
        }
    }
    free(data);
    return found;
}

/* Generic extension cwd plumbing: a stage1 image built from a compiler that
 * understands "--extension-cwd" carries that literal in main.jde; old images
 * do not, so their argv stays untouched.  The CLI runs the self-hosted
 * compiler with its source root as process cwd, which is the wrong base for
 * JADEER_EXTENSION_PATH / <cwd>/extensions; this option passes the invoking
 * working directory through. */
static bool stage1_supports_extension_cwd(const char* stage1_path) {
    unsigned char* data = NULL;
    size_t len = 0;
    const char* needle = "--extension-cwd";
    size_t nl = strlen(needle);
    bool found = false;
    size_t i;
    if (stage1_path == NULL) {
        return false;
    }
    if (!plat_read_file(stage1_path, &data, &len)) {
        return false;
    }
    if (data != NULL && len >= nl) {
        for (i = 0; i + nl <= len; ++i) {
            if (memcmp(data + i, needle, nl) == 0) {
                found = true;
                break;
            }
        }
    }
    free(data);
    return found;
}

#if defined(_WIN32)
static char* utf8_from_wide(const wchar_t* w) {
    int n;
    char* s;
    if (w == NULL) {
        return NULL;
    }
    n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) {
        return NULL;
    }
    s = (char*)malloc((size_t)n);
    if (s == NULL) {
        return NULL;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL) == 0) {
        free(s);
        return NULL;
    }
    return s;
}
#endif

static void collect_project_modules_rec(const char* abs_dir, const char* dotted_prefix, StrList* out) {
#if defined(_WIN32)
    Buf pat;
    wchar_t* w;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    buf_init(&pat);
    buf_puts(&pat, abs_dir);
    buf_putc(&pat, '\\');
    buf_puts(&pat, "*");
    if (pat.oom) {
        buf_free(&pat);
        return;
    }
    w = win_from_utf8(pat.data);
    buf_free(&pat);
    if (w == NULL) {
        return;
    }
    h = FindFirstFileW(w, &fd);
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        char* nm = utf8_from_wide(fd.cFileName);
        char* child;
        if (nm == NULL) {
            continue;
        }
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) {
            free(nm);
            continue;
        }
        child = path_join(abs_dir, nm);
        if (child != NULL) {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                if (strcmp(nm, "vendor") != 0 && strcmp(nm, ".jadeer") != 0) {
                    Buf pref;
                    buf_init(&pref);
                    buf_puts(&pref, dotted_prefix);
                    buf_puts(&pref, nm);
                    buf_putc(&pref, '.');
                    if (!pref.oom) {
                        collect_project_modules_rec(child, pref.data, out);
                    }
                    buf_free(&pref);
                }
            } else {
                size_t n = strlen(nm);
                if (n > 4u && strcmp(nm + n - 4u, ".jde") == 0) {
                    Buf m;
                    buf_init(&m);
                    buf_puts(&m, dotted_prefix);
                    buf_append(&m, nm, n - 4u);
                    if (!m.oom) {
                        sl_push(out, buf_take(&m));
                    } else {
                        buf_free(&m);
                    }
                }
            }
            free(child);
        }
        free(nm);
    } while (FindNextFileW(h, &fd));
    (void)FindClose(h);
#else
    DIR* d = opendir(abs_dir);
    struct dirent* ent;
    if (d == NULL) {
        return;
    }
    while ((ent = readdir(d)) != NULL) {
        const char* nm = ent->d_name;
        char* child;
        struct stat st;
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) {
            continue;
        }
        child = path_join(abs_dir, nm);
        if (child == NULL) {
            continue;
        }
        if (stat(child, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                if (strcmp(nm, "vendor") != 0 && strcmp(nm, ".jadeer") != 0) {
                    Buf pref;
                    buf_init(&pref);
                    buf_puts(&pref, dotted_prefix);
                    buf_puts(&pref, nm);
                    buf_putc(&pref, '.');
                    if (!pref.oom) {
                        collect_project_modules_rec(child, pref.data, out);
                    }
                    buf_free(&pref);
                }
            } else if (S_ISREG(st.st_mode)) {
                size_t n = strlen(nm);
                if (n > 4u && strcmp(nm + n - 4u, ".jde") == 0) {
                    Buf m;
                    buf_init(&m);
                    buf_puts(&m, dotted_prefix);
                    buf_append(&m, nm, n - 4u);
                    if (!m.oom) {
                        sl_push(out, buf_take(&m));
                    } else {
                        buf_free(&m);
                    }
                }
            }
        }
        free(child);
    }
    closedir(d);
#endif
}

static char* project_modules_csv(const char* root) {
    StrList mods;
    Buf b;
    size_t i;
    char* csv;
    sl_init(&mods);
    collect_project_modules_rec(root, "", &mods);
    if (mods.oom) {
        sl_free(&mods);
        return NULL;
    }
    buf_init(&b);
    for (i = 0; i < mods.count; ++i) {
        if (i > 0) {
            buf_putc(&b, ',');
        }
        buf_puts(&b, mods.items[i]);
    }
    sl_free(&mods);
    if (b.oom) {
        buf_free(&b);
        return NULL;
    }
    csv = buf_take(&b);
    if (csv == NULL) {
        return NULL;
    }
    return csv;
}

static char** build_compiler_argv(RunCtx* c) {
    char** a = (char**)calloc(24u, sizeof(char*));
    size_t n = 0;
    if (a == NULL) {
        return NULL;
    }
    a[n++] = c->vm;
    a[n++] = c->stage1;
    a[n++] = (char*)"--entry";
    a[n++] = (char*)"main";
    a[n++] = (char*)"--max-steps";
    a[n++] = (char*)"unlimited";
    a[n++] = (char*)"--max-depth";
    a[n++] = (char*)"unlimited";
    a[n++] = (char*)"--max-stack-slots";
    a[n++] = (char*)"unlimited";
    a[n++] = (char*)"--";
    a[n++] = c->entry_abs;
    if (c->o->cmd == CMD_SYMBOLS) {
        a[n++] = (char*)"--symbols-json";
        a[n++] = c->ws_symbols;
    } else {
        a[n++] = (char*)"--emit-jbc";
        a[n++] = c->tmp_image;
    }
    a[n++] = (char*)"--diagnostics-json";
    a[n++] = c->ws_diag;
    if (c->sema_abs != NULL) {
        a[n++] = (char*)"--sema-root";
        a[n++] = c->sema_abs;
        if (stage1_supports_project_modules(c->stage1)) {
            char* csv = project_modules_csv(c->sema_abs);
            if (csv != NULL) {
                c->project_modules = csv;
                a[n++] = (char*)"--project-modules";
                a[n++] = csv;
            }
        }
    }
    if (c->cwd != NULL && stage1_supports_extension_cwd(c->stage1)) {
        a[n++] = (char*)"--extension-cwd";
        a[n++] = c->cwd;
    }
    a[n] = NULL;
    return a;
}

static char** build_run_argv(RunCtx* c) {
    const CliOptions* o = c->o;
    const char* steps = (o->max_steps != NULL) ? o->max_steps : "unlimited";
    size_t extra = (o->prog_argc > 0) ? (size_t)o->prog_argc + 1u : 0u;
    char** a = (char**)calloc(4u + extra + 1u, sizeof(char*));
    size_t n = 0;
    int i;
    if (a == NULL) {
        return NULL;
    }
    a[n++] = c->vm;
    /* jadeer run programs get an unlimited step budget by default (same policy
     * as the compile stage); --max-steps <n|unlimited> overrides it. Direct
     * jadeer-vm invocations keep their 10,000,000 default. */
    a[n++] = (char*)"--max-steps";
    a[n++] = (char*)steps;
    a[n++] = c->tmp_image;
    if (o->prog_argc > 0) {
        a[n++] = (char*)"--";
        for (i = 0; i < o->prog_argc; ++i) {
            a[n++] = (char*)o->prog_args[i];
        }
    }
    a[n] = NULL;
    return a;
}

static int map_vm_exit(int code, bool abnormal) {
    if (abnormal) {
        return 5;
    }
    switch (code) {
        case 0:
            return 0;
        case 1:
            return 1;
        case 2:
            return 3;
        case 3:
        case 4:
        case 5:
        default:
            return 5;
    }
}

static int run_program(RunCtx* c) {
    char** argv = build_run_argv(c);
    ProcResult pr;
    if (argv == NULL) {
        err_printf("out of memory");
        return 3;
    }
    pr = spawn_inherit(c->vm, argv, c->cwd);
    free(argv);
    if (!pr.started) {
        err_printf("failed to start jadeer-vm: %s", pr.error);
        return 3;
    }
    return map_vm_exit(pr.exit_code, pr.abnormal);
}

/* Does the captured compiler stderr look like the old-VM failure caused by a
 * missing external Unicode table?  Used only to add an actionable hint after
 * an already-failed compile; it never changes the outcome. */
static bool compiler_stderr_lacks_unicode_table(const char* path) {
    unsigned char* data = NULL;
    size_t len = 0;
    bool found = false;
    if (path == NULL || !plat_read_file(path, &data, &len) || data == NULL) {
        free(data);
        return false;
    }
    if (strstr((const char*)data, "HostNotFound") != NULL ||
        strstr((const char*)data, "unicode_scalars.txt") != NULL) {
        found = true;
    }
    free(data);
    return found;
}

static int run_command(const CliOptions* input) {
    CliOptions eff = *input;
    const CliOptions* o = &eff;
    RunCtx c;
    ProjectManifest mf;
    char* manifest_start = NULL;
    bool entry_given = (input->entry != NULL);
    bool entry_from_manifest = false;
    int rc = 3;
    unsigned char* doc = NULL;
    size_t doc_len = 0;
    JsonValue* root = NULL;
    bool doc_loaded = false;
    bool ok = false;
    bool source_root_error = false;
    bool json_stdout = (o->cmd == CMD_CHECK && o->json_mode);
    char jerr[256];

    memset(&c, 0, sizeof(c));
    manifest_init(&mf);
    c.o = o;
    c.pid = plat_pid();
    c.counter = 0;

    c.cwd = plat_get_cwd();
    if (c.cwd == NULL) {
        err_printf("cannot determine the current directory");
        goto done;
    }
    if (entry_given) {
        c.entry_abs = normalize_abs(c.cwd, input->entry);
        if (c.entry_abs != NULL) {
            manifest_start = path_dirname(c.entry_abs);
        }
    } else {
        manifest_start = xstrdup(c.cwd);
    }
    if (manifest_start == NULL) {
        err_printf("out of memory");
        goto done;
    }
    /* Existing contract: an explicit --sema-root with an explicit entry
     * bypasses manifest discovery entirely.  With no entry argument we still
     * need jadeer.json to supply the default entry. */
    if (!o->sema_seen || !entry_given) {
        int manifest_rc = load_project_manifest(manifest_start, &mf);
        if (manifest_rc < 0) {
            rc = 3;
            goto done;
        }
    }
    if (mf.found) {
        if (o->sema_seen) {
            c.sema_abs = normalize_abs(c.cwd, o->sema_root);
        } else {
            c.sema_abs = xstrdup(mf.sema_abs);
        }
        if (!entry_given) {
            if (mf.entry_raw == NULL) {
                print_usage_error("missing entry file (no 'entry' in jadeer.json)");
                rc = 2;
                goto done;
            }
            eff.entry = mf.entry_raw;
            c.entry_abs = xstrdup(mf.entry_abs);
            entry_from_manifest = true;
        }
        if (o->cmd == CMD_RUN && !o->max_steps_seen && mf.run_max_steps != NULL) {
            eff.max_steps = mf.run_max_steps;
        }
    } else {
        if (o->sema_seen) {
            c.sema_abs = normalize_abs(c.cwd, o->sema_root);
        }
        if (!entry_given) {
            print_usage_error("missing entry file");
            rc = 2;
            goto done;
        }
    }
    if (o->diag_seen) {
        c.diag_abs = normalize_abs(c.cwd, o->diag_json);
    }
    if (o->cmd == CMD_BUILD) {
        if (o->out_seen) {
            c.out_display = o->out;
            c.out_abs = normalize_abs(c.cwd, o->out);
        } else if (mf.found && (mf.build_out_dir_abs != NULL || mf.build_artifact_name != NULL)) {
            const char* out_dir = mf.build_out_dir_abs != NULL ? mf.build_out_dir_abs : mf.dir;
            char* name = mf.build_artifact_name != NULL
                             ? xstrdup(mf.build_artifact_name)
                             : derive_default_artifact_name(c.entry_abs);
            char* joined = NULL;
            if (name != NULL) {
                joined = path_join(out_dir, name);
            }
            if (joined != NULL) {
                c.out_abs = normalize_abs(c.cwd, joined);
                c.derived_out = xstrdup(c.out_abs);
                c.out_display = c.derived_out;
            }
            if (mf.build_out_dir_abs != NULL) {
                c.out_dir_abs = xstrdup(mf.build_out_dir_abs);
            }
            free(name);
            free(joined);
        } else {
            c.derived_out = derive_default_output(entry_from_manifest ? c.entry_abs : o->entry);
            c.out_display = c.derived_out;
            if (c.derived_out != NULL) {
                c.out_abs = normalize_abs(c.cwd, c.derived_out);
            }
        }
    } else if (o->cmd == CMD_SYMBOLS && o->out_seen) {
        c.out_display = o->out;
        c.out_abs = normalize_abs(c.cwd, o->out);
    }
    if (c.entry_abs == NULL || (o->diag_seen && c.diag_abs == NULL) ||
        (o->sema_seen && c.sema_abs == NULL) ||
        (o->cmd == CMD_BUILD && (c.out_abs == NULL || c.out_display == NULL)) ||
        (o->cmd == CMD_SYMBOLS && o->out_seen && c.out_abs == NULL)) {
        err_printf("out of memory");
        goto done;
    }

    /* Usage-level path collision checks (exit 2, before any filesystem probe). */
    if (o->cmd == CMD_BUILD) {
        bool clash = path_equal(c.out_abs, c.entry_abs);
        if (!clash && c.diag_abs != NULL) {
            clash = path_equal(c.out_abs, c.diag_abs);
        }
        if (!clash && c.sema_abs != NULL) {
            clash = path_equal(c.out_abs, c.sema_abs);
        }
        if (clash) {
            print_usage_error("the output path must not be the entry file, the --sema-root directory or the --diagnostics-json path");
            rc = 2;
            goto done;
        }
    }
    if (o->cmd == CMD_SYMBOLS && o->out_seen) {
        bool clash = path_equal(c.out_abs, c.entry_abs);
        if (!clash && c.sema_abs != NULL) {
            clash = path_equal(c.out_abs, c.sema_abs);
        }
        if (clash) {
            print_usage_error("the output path must not be the entry file or the --sema-root directory");
            rc = 2;
            goto done;
        }
    }
    if (c.diag_abs != NULL && path_equal(c.diag_abs, c.entry_abs)) {
        print_usage_error("the --diagnostics-json path must not be the entry file");
        rc = 2;
        goto done;
    }

    /* Input preflight (exit 3). */
    if (!plat_is_regular_file(c.entry_abs)) {
        if (plat_path_exists(c.entry_abs)) {
            err_printf("entry is not a readable file: %s", o->entry);
        } else {
            err_printf("entry file not found: %s", o->entry);
        }
        goto done;
    }
    if (!plat_file_readable(c.entry_abs)) {
        err_printf("entry is not a readable file: %s", o->entry);
        goto done;
    }
    if (c.sema_abs != NULL) {
        if (!plat_is_directory(c.sema_abs) || !plat_dir_readable(c.sema_abs)) {
            err_printf("sema root is not a readable directory: %s", o->sema_seen ? o->sema_root : c.sema_abs);
            goto done;
        }
    }
    if (o->cmd == CMD_BUILD && c.out_dir_abs != NULL &&
        !ensure_project_directory(c.out_dir_abs)) {
        err_printf("cannot create build.outDir: %s: %s", c.out_dir_abs, os_error_text());
        goto done;
    }
    if (o->cmd == CMD_BUILD || (o->cmd == CMD_SYMBOLS && o->out_seen)) {
        char* parent = path_dirname(c.out_abs);
        bool ok_parent = (parent != NULL) && plat_is_directory(parent);
        free(parent);
        if (!ok_parent) {
            err_printf("cannot write output: %s: parent directory does not exist or is not accessible", c.out_display);
            goto done;
        }
        if (o->cmd == CMD_SYMBOLS && plat_is_directory(c.out_abs)) {
            err_printf("cannot write output: %s: path is a directory", c.out_display);
            goto done;
        }
    }
    if (c.diag_abs != NULL) {
        char* parent = path_dirname(c.diag_abs);
        bool ok_parent = (parent != NULL) && plat_is_directory(parent);
        free(parent);
        if (!ok_parent) {
            err_printf("cannot write diagnostics: %s: parent directory does not exist or is not accessible", o->diag_json);
            goto done;
        }
        if (plat_is_directory(c.diag_abs)) {
            err_printf("cannot write diagnostics: %s: path is a directory", o->diag_json);
            goto done;
        }
    }

    /* Toolchain discovery (exit 3; may report all missing pieces). */
    c.exe_path = plat_get_exe_path();
    if (c.exe_path == NULL) {
        err_printf("cannot determine the jadeer executable path");
        goto done;
    }
    c.exe_dir = path_dirname(c.exe_path);
    if (c.exe_dir == NULL) {
        err_printf("out of memory");
        goto done;
    }
    c.stage1 = resolve_stage1(c.cwd, c.exe_dir);
    c.vm = resolve_vm(c.cwd, c.exe_dir);
    c.source_root = resolve_source_root(c.cwd, c.exe_dir, &source_root_error);
    /* stage1 and jadeer-vm are still required; the legacy source root is not
     * (JADEER_UNICODE_RESOURCE_ADR 5.2).  Only an explicitly invalid
     * JADEER_SOURCE_ROOT is an error, and resolve_source_root already
     * reported it. */
    if (c.stage1 == NULL || c.vm == NULL || source_root_error) {
        goto done;
    }

    /* Private temporary workspace (exit 3 on failure). */
    {
        char* raw_tmp = plat_get_temp_dir();
        if (raw_tmp == NULL) {
            err_printf("cannot create temporary workspace: cannot locate the system temporary directory");
            goto done;
        }
        c.tmp_root = normalize_abs(c.cwd, raw_tmp);
        free(raw_tmp);
    }
    if (c.tmp_root == NULL || !plat_is_directory(c.tmp_root)) {
        err_printf("cannot create temporary workspace: temporary directory is not accessible");
        goto done;
    }
    c.workspace = create_workspace(c.tmp_root, c.pid, &c.counter);
    if (c.workspace == NULL) {
        err_printf("cannot create temporary workspace: %s", os_error_text());
        goto done;
    }
    c.ws_diag = path_join(c.workspace, "diagnostics.json");
    c.ws_stdout = path_join(c.workspace, "compiler.out");
    c.ws_stderr = path_join(c.workspace, "compiler.err");
    c.ws_symbols = path_join(c.workspace, "symbols.json");
    if (c.ws_diag == NULL || c.ws_stdout == NULL || c.ws_stderr == NULL || c.ws_symbols == NULL) {
        err_printf("out of memory");
        goto done;
    }
    if (o->cmd == CMD_BUILD) {
        c.tmp_image = make_publish_tmp(c.out_abs, c.pid, &c.counter);
        c.tmp_image_is_build_publish = true;
    } else if (o->cmd != CMD_SYMBOLS) {
        c.tmp_image = path_join(c.workspace, "image.jbc");
        c.tmp_image_is_build_publish = false;
    }
    if (o->cmd != CMD_SYMBOLS && c.tmp_image == NULL) {
        err_printf("cannot create temporary workspace: cannot allocate a temporary image path");
        goto done;
    }

    /* Compile: <vm> <stage1> --entry main --max-* unlimited -- <entry> --emit-jbc ... --diagnostics-json ... [--sema-root ...] */
    {
        char** argv = build_compiler_argv(&c);
        ProcResult pr;
        if (argv == NULL) {
            err_printf("out of memory");
            goto done;
        }
        /* With a legacy source root the compiler keeps running there (real
         * table file preferred); without one it runs in the caller's cwd and
         * jadeer-vm supplies the synthesized Unicode table. */
        pr = spawn_capture(c.vm, argv, c.source_root != NULL ? c.source_root : c.cwd,
                           c.ws_stdout, c.ws_stderr);
        free(argv);
        if (!pr.started) {
            err_printf("failed to start compiler (jadeer-vm): %s", pr.error);
            goto done;
        }
        if (pr.abnormal) {
            err_printf("compiler failed (jadeer-vm terminated abnormally)");
            goto done;
        }
        if (pr.exit_code != 0) {
            err_printf("compiler failed (jadeer-vm exit %d)", pr.exit_code);
            if (c.source_root == NULL && compiler_stderr_lacks_unicode_table(c.ws_stderr)) {
                fputs("jadeer: hint: the compiler could not read its Unicode table; use the "
                      "jadeer-vm.exe from this release, or set JADEER_SOURCE_ROOT to a legacy "
                      "source tree that contains compiler/src/lexer/unicode_scalars.txt\n",
                      g_err);
            }
            goto done;
        }
    }

    /* Decide success/failure exclusively from the structured document. */
    if (!plat_read_file(c.ws_diag, &doc, &doc_len)) {
        err_printf("compiler did not produce a valid diagnostics document (schemaVersion 1): diagnostics file is missing or unreadable");
        goto done;
    }
    if (!json_parse(doc, doc_len, &root, jerr, sizeof(jerr))) {
        err_printf("compiler did not produce a valid diagnostics document (schemaVersion 1): %s", jerr);
        goto done;
    }
    doc_loaded = true;
    if (!validate_document(root, jerr, sizeof(jerr))) {
        err_printf("compiler did not produce a valid diagnostics document (schemaVersion 1): %s", jerr);
        goto done;
    }
    ok = doc_is_ok(root);

    if (!ok) {
        /* Compilation failed: publish diagnostics first (if requested), then report. */
        if (c.diag_abs != NULL) {
            if (!publish_document(&c, c.diag_abs, o->diag_json, doc, doc_len)) {
                rc = 3;
                goto done;
            }
        }
        if (json_stdout) {
            out_write((const char*)doc, doc_len);
            (void)fflush(g_out);
            rc = 4;
            goto done;
        }
        render_all_diagnostics(root);
        render_summary(root);
        (void)fflush(g_err);
        rc = 4;
        goto done;
    }

    if (o->cmd == CMD_SYMBOLS) {
        unsigned char* symdata = NULL;
        size_t symlen = 0;
        JsonValue* symroot = NULL;
        char sym_err[256];
        if (!plat_file_has_bytes(c.ws_symbols)) {
            err_printf("compiler reported success but produced no symbols document");
            goto done;
        }
        if (!plat_read_file(c.ws_symbols, &symdata, &symlen)) {
            err_printf("compiler reported success but the symbols document is unreadable: %s", os_error_text());
            goto done;
        }
        if (!json_parse(symdata, symlen, &symroot, sym_err, sizeof(sym_err))) {
            err_printf("compiler produced an invalid symbols document: %s", sym_err);
            free(symdata);
            goto done;
        }
        if (!validate_symbols_document(symroot, sym_err, sizeof(sym_err))) {
            err_printf("compiler produced an invalid symbols document: %s", sym_err);
            json_free(symroot);
            free(symdata);
            goto done;
        }
        json_free(symroot);
        if (o->stdout_seen) {
            out_write((const char*)symdata, symlen);
            (void)fflush(g_out);
        } else if (!publish_symbols(&c, c.out_abs, c.out_display, symdata, symlen)) {
            free(symdata);
            goto done;
        }
        free(symdata);
        rc = 0;
        goto done;
    }

    /* ok == true: the compiler must have produced a non-empty image. */
    if (!plat_file_has_bytes(c.tmp_image)) {
        err_printf("compiler reported success but produced no bytecode image");
        goto done;
    }
    if (!json_stdout) {
        /* v1 produces no warnings/notes; if it ever does, render them on success. */
        render_all_diagnostics(root);
        (void)fflush(g_err);
    }
    if (c.diag_abs != NULL) {
        if (!publish_document(&c, c.diag_abs, o->diag_json, doc, doc_len)) {
            rc = 3;
            goto done;
        }
    }

    if (o->cmd == CMD_BUILD) {
        if (!plat_move_replace(c.tmp_image, c.out_abs)) {
            err_printf("cannot write output: %s: %s", c.out_display, os_error_text());
            rc = 3;
            goto done;
        }
        out_puts("jadeer: built ");
        out_puts(c.out_display);
        out_puts("\n");
        (void)fflush(g_out);
        rc = 0;
        goto done;
    }
    if (o->cmd == CMD_CHECK) {
        if (o->json_mode) {
            out_write((const char*)doc, doc_len);
        } else {
            out_puts("jadeer: check ok: ");
            out_puts(o->entry);
            out_puts("\n");
        }
        (void)fflush(g_out);
        rc = 0;
        goto done;
    }
    /* CMD_RUN */
    rc = run_program(&c);
    goto done;

done:
    if (doc_loaded) {
        json_free(root);
    }
    free(doc);
    cleanup_ctx(&c);
    manifest_free(&mf);
    free(manifest_start);
    return rc;
}

/* ==========================================================================
 * Entry point
 * ========================================================================== */

#include "jadeer_deps.c"
#include "jadeer_cli_ext.c"

static int jcli_run(int argc, char** argv) {
    const char* sub;
    Command cmd = CMD_NONE;
    CliOptions o;

    if (g_out == NULL) {
        g_out = stdout;
    }
    if (g_err == NULL) {
        g_err = stderr;
    }
    if (argc < 2) {
        print_usage_error("missing subcommand (expected build, run, check, new or init)");
        return 2;
    }
    sub = argv[1];
    if (strcmp(sub, "--help") == 0 || strcmp(sub, "-h") == 0) {
        return cli_ext_top_help();
    }
    if (strcmp(sub, "--version") == 0) {
        out_puts("jadeer 1.0.0\nVM 0.3.0\n");
        (void)fflush(g_out);
        return 0;
    }
    if (strcmp(sub, "deps") == 0) {
        return deps_run_command(argc - 2, argv + 2);
    }
    if (strcmp(sub, "build") == 0) {
        cmd = CMD_BUILD;
    } else if (strcmp(sub, "check") == 0) {
        cmd = CMD_CHECK;
    } else if (strcmp(sub, "run") == 0) {
        cmd = CMD_RUN;
    } else if (strcmp(sub, "new") == 0) {
        cmd = CMD_NEW;
    } else if (strcmp(sub, "init") == 0) {
        cmd = CMD_INIT;
    } else if (strcmp(sub, "symbols") == 0) {
        cmd = CMD_SYMBOLS;
    } else {
        int ext_rc = 0;
        if (cli_ext_handle_command(argc, argv, &ext_rc)) {
            return ext_rc;
        }
        print_usage_error("unknown subcommand (expected build, run, check, new or init)");
        return 2;
    }
    if (cmd == CMD_NEW || cmd == CMD_INIT) {
        parse_project_sub(cmd, argv + 2, argc - 2, &o);
    } else {
        parse_sub(cmd, argv + 2, argc - 2, &o);
    }
    if (o.help) {
        out_puts(help_for_command(cmd));
        (void)fflush(g_out);
        return 0;
    }
    if (o.usage_error) {
        print_usage_error(o.usage);
        return 2;
    }
    if (cmd == CMD_NEW) {
        return project_command_new(o.entry);
    }
    if (cmd == CMD_INIT) {
        return project_command_init(o.entry);
    }
    return run_command(&o);
}

#ifndef JADEER_CLI_TESTING

#if defined(_WIN32)

static char* wide_to_utf8_arg(const wchar_t* wide) {
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    char* buffer;
    if (needed <= 0) {
        return NULL;
    }
    buffer = (char*)malloc((size_t)needed);
    if (buffer == NULL) {
        return NULL;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, buffer, needed, NULL, NULL) != needed) {
        free(buffer);
        return NULL;
    }
    return buffer;
}

int wmain(int argc, wchar_t** argv) {
    char** utf8_argv;
    int i;
    int exit_code;

    (void)_setmode(_fileno(stdout), _O_BINARY);
    (void)_setmode(_fileno(stderr), _O_BINARY);

    if (argc < 0) {
        return 2;
    }
    utf8_argv = (char**)calloc((size_t)argc + 1u, sizeof(char*));
    if (utf8_argv == NULL) {
        fputs("jadeer: error: out of memory\n", stderr);
        return 3;
    }
    for (i = 0; i < argc; ++i) {
        utf8_argv[i] = wide_to_utf8_arg(argv[i]);
        if (utf8_argv[i] == NULL) {
            int j;
            for (j = 0; j < i; ++j) {
                free(utf8_argv[j]);
            }
            free(utf8_argv);
            fputs("jadeer: error: out of memory\n", stderr);
            return 3;
        }
    }
    exit_code = jcli_run(argc, utf8_argv);
    for (i = 0; i < argc; ++i) {
        free(utf8_argv[i]);
    }
    free(utf8_argv);
    return exit_code;
}

#else

int main(int argc, char** argv) {
    if (argc > 0 && argv[0] != NULL) {
        g_argv0 = argv[0];
    }
    return jcli_run(argc, argv);
}

#endif

#endif /* JADEER_CLI_TESTING */
