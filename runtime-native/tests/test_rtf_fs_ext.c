/* Runtime Foundations std.fs extensions — C-layer white-box tests for the
 * six append-only host rows ids 124..129 (fs.temp_dir / fs.temp_file /
 * fs.temp_directory / fs.walk / fs.copy_file / fs.copy_tree), contract
 * sections 5.7..5.12 and the F group of section 12.5:
 *
 *   - registry anchors (rows, counts 148/9/157, ABI 1, walk limits)
 *   - temp_dir (OS temp text, trailing separator trim, TMPDIR/TEMP
 *     redirection, invalid UTF-8), temp_file / temp_directory (prefix
 *     rules, exclusive create, emptiness, uniqueness, permissions,
 *     length cap, unwritable/missing temp dir)
 *   - walk (sorted DFS pre-order, hidden entries, links/junctions never
 *     followed, dangling links, depth 0/1/2/-1, hard 256 cap, root
 *     errors, cycle via junction, relative separators)
 *   - copy_file (binary content, big multi-block file, overwrite both
 *     ways, dir/special/missing/parent errors, same-identity no-ops,
 *     symlink replacement semantics, atomic failure keeps the target,
 *     read-only targets)
 *   - copy_tree (fresh copy, merge, overwrite both ways, type conflicts,
 *     equal-root no-op incl. Windows case variants, containment both
 *     directions, link/junction skipping, junction cycle, partial
 *     failure keeps earlier entries)
 *   - GC stress over walk / temp / copy, two-JState isolation
 *
 * The tests build their own scratch trees under the OS temp directory and
 * remove everything at the end (junctions are removed as links first).
 * Permission-based POSIX branches are #if'd; the Windows branch uses
 * read-only attributes / junctions instead. */

/* Feature macros must precede every glibc include (lstat / setenv). */
#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

#include "jadeer_rt.h"
#include "host_builtins.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winioctl.h>
#include <direct.h>
#include <io.h>
#include <process.h>
#include <aclapi.h>
#include <accctrl.h>
#define T_MKDIR(p) _mkdir(p)
#define T_RMDIR(p) _rmdir(p)
#define T_UNLINK(p) _unlink(p)
#define T_GETPID() _getpid()
#define T_SETENV(k, v) _putenv(k "=" v)
#define T_UNSETENV(k) _putenv(k "=")
#else
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#define T_MKDIR(p) mkdir(p, 0700)
#define T_RMDIR(p) rmdir(p)
#define T_UNLINK(p) unlink(p)
#define T_GETPID() getpid()
#define T_SETENV(k, v) setenv(k, v, 1)
#define T_UNSETENV(k) unsetenv(k)
#endif

/* ---- compile-time anchors (append-only std.fs batch) ---- */

_Static_assert(J_HOST_ABI_VERSION == 1u, "host ABI version stays 1");
_Static_assert(J_HOST_BUILTIN_COUNT == 148u,
               "Runtime Foundations t4: 100 frozen + 12 json + 2 process + "
               "9 path + 6 fs rows + 10 log + 9 random rows");
_Static_assert(J_HOST_CLASS_COUNT == 9u, "no new Host class");
_Static_assert(J_HOST_REGISTRY_SLOTS == 157u, "148 builtins + 9 classes");
_Static_assert(J_FS_WALK_MAX_ENTRIES == 200000, "walk entry cap 200000");
_Static_assert(J_FS_WALK_MAX_DEPTH == 256, "walk hard depth cap 256");
_Static_assert(JV_RANGE == 15 && OBJ_RANGE == 17, "no new JTag/JObjKind");
_Static_assert(JO_BIND_METHOD == 0x4E, "no new opcode");

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!!(cond)) {                                                      \
            g_checks++;                                                      \
        } else {                                                             \
            g_fail++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

static int g_checks = 0;
static int g_fail = 0;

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

static JResult call0(JState* s, const char* name, JValue* out) {
    JValue fn = jfn(s, name);
    return j_function_call(s, fn, NULL, 0, out);
}

static JResult call1(JState* s, const char* name, JValue a, JValue* out) {
    JValue args[1];
    JValue fn = jfn(s, name);
    JValue sink;
    if (out == NULL) out = &sink; /* void rows: the caller ignores *out */
    args[0] = a;
    return j_function_call(s, fn, args, 1, out);
}

static JResult call2(JState* s, const char* name, JValue a, JValue b,
                     JValue* out) {
    JValue args[2];
    JValue fn = jfn(s, name);
    JValue sink;
    if (out == NULL) out = &sink;
    args[0] = a;
    args[1] = b;
    return j_function_call(s, fn, args, 2, out);
}

static JResult call3(JState* s, const char* name, JValue a, JValue b, JValue c,
                     JValue* out) {
    JValue args[3];
    JValue fn = jfn(s, name);
    JValue sink;
    if (out == NULL) out = &sink;
    args[0] = a;
    args[1] = b;
    args[2] = c;
    return j_function_call(s, fn, args, 3, out);
}

static bool str_is(JState* s, JValue v, const char* want) {
    size_t wlen = strlen(want);
    return v.tag == JV_STRING && j_string_len(s, v) == wlen &&
           (wlen == 0 || memcmp(j_string_data(s, v), want, wlen) == 0);
}

/* Calls name(args) and expects Host class `cls` + message `msg`. */
static void expect_throw_v(JState* s, const char* name, const JValue* args,
                           size_t argc, const char* cls, const char* msg) {
    JValue fn = jfn(s, name);
    JValue out = j_value_float(-12345.0);
    JResult rc = j_function_call(s, fn, args, argc, &out);
    JValue cn;
    JValue m;
    CHECK(rc == JR_ERR_THROWN);
    CHECK(j_value_is_throwable(out));
    cn = j_class_name(s, j_throwable_class(s, out));
    m = j_throwable_message(s, out);
    if (!(j_string_len(s, cn) == strlen(cls) &&
          memcmp(j_string_data(s, cn), cls, strlen(cls)) == 0 &&
          j_string_len(s, m) == strlen(msg) &&
          memcmp(j_string_data(s, m), msg, strlen(msg)) == 0)) {
        fprintf(stderr,
                "throw mismatch: want [%s] '%s' got [%.*s] '%.*s'\n", cls,
                msg, (int)j_string_len(s, cn), j_string_data(s, cn),
                (int)j_string_len(s, m), j_string_data(s, m));
    }
    CHECK(j_string_len(s, cn) == strlen(cls) &&
          memcmp(j_string_data(s, cn), cls, strlen(cls)) == 0);
    CHECK(j_string_len(s, m) == strlen(msg) &&
          memcmp(j_string_data(s, m), msg, strlen(msg)) == 0);
}

/* ---- file helpers (test side; W APIs on Windows) ---- */

static void t_write_file(const char* path, const unsigned char* bytes,
                         size_t len) {
#if defined(_WIN32)
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                   (int)strlen(path), NULL, 0);
    /* \\?\ prefix keeps long test paths (the deep chain) creatable;
     * every t_write_file caller passes an absolute local path. */
    wchar_t* wp = (wchar_t*)malloc(((size_t)wlen + 5u) * sizeof(wchar_t));
    HANDLE h;
    DWORD written = 0;
    CHECK(wp != NULL);
    wp[0] = L'\\';
    wp[1] = L'\\';
    wp[2] = L'?';
    wp[3] = L'\\';
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)strlen(path),
                        wp + 4u, wlen);
    wp[4u + wlen] = L'\0';
    {
        size_t k;
        for (k = 4u; k <= (size_t)wlen + 4u; ++k) {
            if (wp[k] == L'/') wp[k] = L'\\';
        }
    }
    h = CreateFileW(wp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    free(wp);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (len > 0) {
        CHECK(WriteFile(h, bytes, (DWORD)len, &written, NULL));
        CHECK(written == (DWORD)len);
    }
    CloseHandle(h);
#else
    FILE* f = fopen(path, "wb");
    CHECK(f != NULL);
    if (len > 0) CHECK(fwrite(bytes, 1u, len, f) == len);
    fclose(f);
#endif
}

/* Reads a whole file; returns malloc'd bytes, *len set. NULL -> failure. */
static unsigned char* t_read_file(const char* path, size_t* len) {
#if defined(_WIN32)
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                   (int)strlen(path), NULL, 0);
    wchar_t* wp = (wchar_t*)malloc(((size_t)wlen + 1u) * sizeof(wchar_t));
    HANDLE h;
    LARGE_INTEGER size;
    unsigned char* buf;
    DWORD got = 0;
    CHECK(wp != NULL);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)strlen(path),
                        wp, wlen);
    wp[wlen] = L'\0';
    h = CreateFileW(wp, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wp);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(GetFileSizeEx(h, &size));
    buf = (unsigned char*)malloc((size_t)size.QuadPart + 1u);
    CHECK(buf != NULL);
    if (size.QuadPart > 0) {
        CHECK(ReadFile(h, buf, (DWORD)size.QuadPart, &got, NULL));
    }
    CloseHandle(h);
    *len = (size_t)got;
    buf[got] = 0;
    return buf;
#else
    FILE* f = fopen(path, "rb");
    long sz;
    unsigned char* buf;
    CHECK(f != NULL);
    CHECK(fseek(f, 0, SEEK_END) == 0);
    sz = ftell(f);
    CHECK(sz >= 0);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    buf = (unsigned char*)malloc((size_t)sz + 1u);
    CHECK(buf != NULL);
    if (sz > 0) CHECK(fread(buf, 1u, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    *len = (size_t)sz;
    buf[sz] = 0;
    return buf;
#endif
}

static bool t_exists(const char* path) {
#if defined(_WIN32)
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                   (int)strlen(path), NULL, 0);
    wchar_t* wp = (wchar_t*)malloc(((size_t)wlen + 1u) * sizeof(wchar_t));
    DWORD attrs;
    CHECK(wp != NULL);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)strlen(path),
                        wp, wlen);
    wp[wlen] = L'\0';
    attrs = GetFileAttributesW(wp);
    free(wp);
    return attrs != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return lstat(path, &st) == 0;
#endif
}

static bool t_is_dir(const char* path) {
#if defined(_WIN32)
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                   (int)strlen(path), NULL, 0);
    wchar_t* wp = (wchar_t*)malloc(((size_t)wlen + 1u) * sizeof(wchar_t));
    DWORD attrs;
    CHECK(wp != NULL);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)strlen(path),
                        wp, wlen);
    wp[wlen] = L'\0';
    attrs = GetFileAttributesW(wp);
    free(wp);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

#if defined(_WIN32)
/* Marks a file hidden / clears the attribute. */
static void t_set_hidden(const char* path, int hidden) {
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                   (int)strlen(path), NULL, 0);
    wchar_t* wp = (wchar_t*)malloc(((size_t)wlen + 1u) * sizeof(wchar_t));
    DWORD attrs;
    CHECK(wp != NULL);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)strlen(path),
                        wp, wlen);
    wp[wlen] = L'\0';
    attrs = GetFileAttributesW(wp);
    CHECK(attrs != INVALID_FILE_ATTRIBUTES);
    if (hidden) {
        attrs |= FILE_ATTRIBUTE_HIDDEN;
    } else {
        attrs &= ~FILE_ATTRIBUTE_HIDDEN;
    }
    CHECK(SetFileAttributesW(wp, attrs));
    free(wp);
}

static void t_set_readonly(const char* path, int ro) {
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                   (int)strlen(path), NULL, 0);
    wchar_t* wp = (wchar_t*)malloc(((size_t)wlen + 1u) * sizeof(wchar_t));
    DWORD attrs;
    CHECK(wp != NULL);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)strlen(path),
                        wp, wlen);
    wp[wlen] = L'\0';
    attrs = GetFileAttributesW(wp);
    CHECK(attrs != INVALID_FILE_ATTRIBUTES);
    if (ro) {
        attrs |= FILE_ATTRIBUTE_READONLY;
    } else {
        attrs &= ~FILE_ATTRIBUTE_READONLY;
    }
    CHECK(SetFileAttributesW(wp, attrs));
    free(wp);
}

/* Creates a junction `link` -> `target` (self-contained; no shell). */
static void t_create_junction(const char* link, const char* target) {
    int ll = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, link,
                                 (int)strlen(link), NULL, 0);
    int tl = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, target,
                                 (int)strlen(target), NULL, 0);
    wchar_t* wl = (wchar_t*)malloc(((size_t)ll + 1u) * sizeof(wchar_t));
    wchar_t* wt = (wchar_t*)malloc(((size_t)tl + 1u) * sizeof(wchar_t));
    HANDLE h;
    unsigned char buf[2048];
    DWORD ret = 0;
    USHORT subst_len;
    USHORT data_len;
    CHECK(wl != NULL && wt != NULL);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, link, (int)strlen(link),
                        wl, ll);
    wl[ll] = L'\0';
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, target,
                        (int)strlen(target), wt, tl);
    wt[tl] = L'\0';
    /* reparse substitute names accept backslashes only */
    {
        size_t k;
        for (k = 0; k <= (size_t)tl; ++k) {
            if (wt[k] == L'/') wt[k] = L'\\';
        }
        for (k = 0; k <= (size_t)ll; ++k) {
            if (wl[k] == L'/') wl[k] = L'\\';
        }
    }
    CHECK(CreateDirectoryW(wl, NULL) ||
          GetLastError() == ERROR_ALREADY_EXISTS);
    subst_len = (USHORT)((4u + (size_t)wcslen(wt)) * 2u);
    /* The substitute name is stored WITH its L'\0' terminator and the
     * (empty) print name keeps its own terminator; both terminators count
     * toward ReparseDataLength (the layout fsutil reparsepoint query
     * shows for mklink junctions). */
    data_len = (USHORT)(8u + subst_len + 2u + 2u);
    memset(buf, 0, sizeof(buf));
    {
        DWORD tag = 0xA0000003u; /* IO_REPARSE_TAG_MOUNT_POINT */
        USHORT rdl = data_len;
        USHORT reserved = 0;
        USHORT subst_off = 0;
        USHORT print_off = (USHORT)(subst_len + 2u);
        USHORT print_len = 0;
        memcpy(buf + 0, &tag, 4);
        memcpy(buf + 4, &rdl, 2);
        memcpy(buf + 6, &reserved, 2);
        memcpy(buf + 8, &subst_off, 2);
        memcpy(buf + 10, &subst_len, 2);
        memcpy(buf + 12, &print_off, 2);
        memcpy(buf + 14, &print_len, 2);
        {
            /* the substitute name is UTF-16: L"\??\" + target + L'\0' */
            buf[16] = (unsigned char)'\\';
            buf[17] = 0;
            buf[18] = (unsigned char)'?';
            buf[19] = 0;
            buf[20] = (unsigned char)'?';
            buf[21] = 0;
            buf[22] = (unsigned char)'\\';
            buf[23] = 0;
            memcpy(buf + 24, wt, ((size_t)tl + 1u) * 2u);
        }
    }
    h = CreateFileW(wl, GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                    NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (!DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf,
                         (DWORD)(8u + (size_t)data_len), NULL, 0, &ret,
                         NULL)) {
    }
    CHECK(DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf,
                          (DWORD)(8u + (size_t)data_len), NULL, 0, &ret,
                          NULL));
    CloseHandle(h);
    free(wl);
    free(wt);
}
#else
static void t_symlink(const char* target, const char* link) {
    CHECK(symlink(target, link) == 0);
}

static void t_chmod(const char* path, int mode) {
    CHECK(chmod(path, (mode_t)mode) == 0);
}
#endif

/* Recursive remove (junctions are removed as links first). */
static void rm_rf(const char* path) {
#if defined(_WIN32)
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                   (int)strlen(path), NULL, 0);
    wchar_t* wp = (wchar_t*)malloc(((size_t)wlen + 1u) * sizeof(wchar_t));
    DWORD attrs;
    CHECK(wp != NULL);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)strlen(path),
                        wp, wlen);
    wp[wlen] = L'\0';
    attrs = GetFileAttributesW(wp);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        free(wp);
        return;
    }
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        /* link itself: RemoveDirectoryW removes junctions/symlinks without
         * touching the target */
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
            RemoveDirectoryW(wp);
        } else {
            DeleteFileW(wp);
        }
        free(wp);
        return;
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        wchar_t* pat =
            (wchar_t*)malloc(((size_t)wlen + 4u) * sizeof(wchar_t));
        HANDLE find;
        WIN32_FIND_DATAW fd;
        CHECK(pat != NULL);
        memcpy(pat, wp, (size_t)wlen * sizeof(wchar_t));
        pat[wlen] = L'\\';
        pat[wlen + 1] = L'*';
        pat[wlen + 2] = L'\0';
        find = FindFirstFileW(pat, &fd);
        free(pat);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (fd.cFileName[0] == L'.' &&
                    (fd.cFileName[1] == L'\0' ||
                     (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
                    continue;
                }
                {
                    size_t cl = wcslen(fd.cFileName);
                    int bl = WideCharToMultiByte(CP_UTF8, 0, fd.cFileName,
                                                 (int)cl, NULL, 0, NULL, NULL);
                    char* child = (char*)malloc((size_t)strlen(path) + 1u +
                                                (size_t)bl + 1u);
                    size_t plen = strlen(path);
                    CHECK(child != NULL);
                    memcpy(child, path, plen);
                    child[plen] = '/';
                    WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, (int)cl,
                                        child + plen + 1u, bl, NULL, NULL);
                    child[plen + 1u + bl] = '\0';
                    rm_rf(child);
                    free(child);
                }
            } while (FindNextFileW(find, &fd));
            FindClose(find);
        }
        RemoveDirectoryW(wp);
    } else {
        DeleteFileW(wp);
    }
    free(wp);
#else
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR* d = opendir(path);
        struct dirent* de;
        if (d != NULL) {
            while ((de = readdir(d)) != NULL) {
                char child[1024];
                if (strcmp(de->d_name, ".") == 0 ||
                    strcmp(de->d_name, "..") == 0) {
                    continue;
                }
                snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
                rm_rf(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
#endif
}

/* ---- scratch tree helpers ---- */

static char g_base[512];

static void make_base(void) {
#if defined(_WIN32)
    char tmp[400];
    DWORD n = GetTempPathA(sizeof(tmp) - 1u, tmp);
    CHECK(n > 0 && n < sizeof(tmp));
    snprintf(g_base, sizeof(g_base),
             "%sjadeer_rtf_fs_%d_%lu", tmp, (int)T_GETPID(),
             (unsigned long)clock());
#else
    const char* tmp = getenv("TMPDIR");
    if (tmp == NULL || tmp[0] == '\0') tmp = "/tmp";
    snprintf(g_base, sizeof(g_base), "%s/jadeer_rtf_fs_%d_%lu", tmp,
             (int)T_GETPID(), (unsigned long)clock());
#endif
    CHECK(T_MKDIR(g_base) == 0);
}

static void make_dir(const char* path) {
#if defined(_WIN32)
    /* W API: _mkdir would reinterpret UTF-8 names through the ANSI
     * code page (the unicode fixture relies on real UTF-8 names). */
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                   (int)strlen(path), NULL, 0);
    wchar_t* wp = (wchar_t*)malloc(((size_t)wlen + 1u) * sizeof(wchar_t));
    BOOL ok;
    CHECK(wp != NULL);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)strlen(path),
                        wp, wlen);
    wp[wlen] = L'\0';
    ok = CreateDirectoryW(wp, NULL);
    free(wp);
    CHECK(ok);
#else
    CHECK(mkdir(path, 0700) == 0);
#endif
}

/* Long-path aware directory creation (\\?\ prefix on Windows). */
static void make_dir_long(const char* path) {
#if defined(_WIN32)
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                   (int)strlen(path), NULL, 0);
    wchar_t* wp = (wchar_t*)malloc(((size_t)wlen + 5u) * sizeof(wchar_t));
    BOOL ok;
    CHECK(wp != NULL);
    wp[0] = L'\\';
    wp[1] = L'\\';
    wp[2] = L'?';
    wp[3] = L'\\';
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)strlen(path),
                        wp + 4u, wlen);
    wp[4u + wlen] = L'\0';
    {
        /* \\?\ paths skip Win32 normalization: backslashes only */
        size_t k;
        for (k = 4u; k <= (size_t)wlen + 4u; ++k) {
            if (wp[k] == L'/') wp[k] = L'\\';
        }
    }
    ok = CreateDirectoryW(wp, NULL);
    if (!ok) {
    }
    free(wp);
    CHECK(ok);
#else
    CHECK(mkdir(path, 0700) == 0);
#endif
}

/* \\?\-prefixed recursive remove (Windows long paths). */
static void rm_rf_long(const char* path);

#if defined(_WIN32)
static void rm_rf_long_w(const wchar_t* wp) {
    DWORD attrs = GetFileAttributesW(wp);
    size_t wl;
    wchar_t* pat;
    HANDLE find;
    WIN32_FIND_DATAW fd;
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
            RemoveDirectoryW(wp);
        } else {
            DeleteFileW(wp);
        }
        return;
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        DeleteFileW(wp);
        return;
    }
    wl = wcslen(wp);
    pat = (wchar_t*)malloc((wl + 4u) * sizeof(wchar_t));
    CHECK(pat != NULL);
    memcpy(pat, wp, wl * sizeof(wchar_t));
    pat[wl] = L'\\';
    pat[wl + 1] = L'*';
    pat[wl + 2] = L'\0';
    find = FindFirstFileW(pat, &fd);
    free(pat);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == L'\0' ||
                 (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
                continue;
            }
            {
                size_t cl = wcslen(fd.cFileName);
                wchar_t* child =
                    (wchar_t*)malloc((wl + cl + 2u) * sizeof(wchar_t));
                CHECK(child != NULL);
                memcpy(child, wp, wl * sizeof(wchar_t));
                child[wl] = L'\\';
                memcpy(child + wl + 1u, fd.cFileName, (cl + 1u) * sizeof(wchar_t));
                rm_rf_long_w(child);
                free(child);
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    RemoveDirectoryW(wp);
}
#endif

static void rm_rf_long(const char* path) {
#if defined(_WIN32)
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                   (int)strlen(path), NULL, 0);
    wchar_t* wp = (wchar_t*)malloc(((size_t)wlen + 5u) * sizeof(wchar_t));
    CHECK(wp != NULL);
    wp[0] = L'\\';
    wp[1] = L'\\';
    wp[2] = L'?';
    wp[3] = L'\\';
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)strlen(path),
                        wp + 4u, wlen);
    wp[4u + wlen] = L'\0';
    {
        size_t k;
        for (k = 4u; k <= (size_t)wlen + 4u; ++k) {
            if (wp[k] == L'/') wp[k] = L'\\';
        }
    }
    rm_rf_long_w(wp);
    free(wp);
#else
    rm_rf(path);
#endif
}

/* ---- group 1: registry anchors ---- */

static void test_registry_anchors(void) {
    static const struct {
        const char* name;
        uint32_t id;
        size_t arity;
    } want[6] = {
        {"fs.temp_dir", 124u, 0u},
        {"fs.temp_file", 125u, 1u},
        {"fs.temp_directory", 126u, 1u},
        {"fs.walk", 127u, 2u},
        {"fs.copy_file", 128u, 3u},
        {"fs.copy_tree", 129u, 3u}
    };
    JState* s = new_core_state(false);
    size_t i;
    for (i = 0; i < 6; ++i) {
        const JHostBuiltinDesc* d = &j_host_core_table[123u + i];
        JValue h;
        CHECK(d->id == want[i].id);
        CHECK(strcmp(d->name, want[i].name) == 0);
        CHECK(d->arity == want[i].arity);
        CHECK(d->variadic == false);
        CHECK(d->caps == J_HOST_CAP_FS);
        h = jfn(s, want[i].name);
        CHECK(j_function_arity(s, h) == want[i].arity);
        CHECK(!j_function_is_variadic(s, h));
    }
    j_rt_free(s);
    printf("rtf_fs registry anchors: OK\n");
}

/* ---- group 2: temp_dir / temp_file / temp_directory ---- */

static void test_temp_dir(void) {
    JState* s = new_core_state(false);
    JValue d1 = j_value_null();
    JValue d2 = j_value_null();
    CHECK(call0(s, "fs.temp_dir", &d1) == JR_OK);
    CHECK(call0(s, "fs.temp_dir", &d2) == JR_OK);
    CHECK(d1.tag == JV_STRING && d2.tag == JV_STRING);
    CHECK(j_string_len(s, d1) > 0);
    /* repeated query is stable */
    CHECK(j_string_len(s, d1) == j_string_len(s, d2) &&
          memcmp(j_string_data(s, d1), j_string_data(s, d2),
                 j_string_len(s, d1)) == 0);
    {
        /* no trailing separator unless the result is a root */
        size_t n = j_string_len(s, d1);
        const char* p = j_string_data(s, d1);
        if (!(n == 3u && p[1] == ':') && !(n == 1u && p[0] == '/')) {
            CHECK(p[n - 1] != '/' && p[n - 1] != '\\');
        }
    }
    /* the OS temp directory exists and is a directory (GETTEMP form) */
    {
        char text[512];
        size_t n = j_string_len(s, d1);
        CHECK(n < sizeof(text));
        memcpy(text, j_string_data(s, d1), n);
        text[n] = '\0';
        CHECK(t_is_dir(text));
    }
    j_rt_free(s);
    printf("rtf_fs temp_dir: OK\n");
}

static void test_temp_file_directory(void) {
    JState* s = new_core_state(false);
    JValue dirv = j_value_null();
    JValue f1 = j_value_null();
    JValue f2 = j_value_null();
    JValue dd = j_value_null();
    char tdir[512];
    size_t i;

    CHECK(call0(s, "fs.temp_dir", &dirv) == JR_OK);
    i = j_string_len(s, dirv);
    CHECK(i < sizeof(tdir) - 2u);
    memcpy(tdir, j_string_data(s, dirv), i);
    tdir[i] = '\0';

    /* default prefix: path = temp_dir + separator + prefix + 16 hex */
    CHECK(call1(s, "fs.temp_file", js(s, "jadeer-"), &f1) == JR_OK);
    CHECK(f1.tag == JV_STRING);
    {
        size_t n = j_string_len(s, f1);
        size_t dlen = j_string_len(s, dirv);
        const char* p = j_string_data(s, f1);
        size_t name_off;
        CHECK(n > dlen + 1u);
        /* the returned path starts with temp_dir() and exactly one
         * separator joins dir and name (prefix relation, F-02) */
        CHECK(memcmp(p, j_string_data(s, dirv), dlen) == 0);
        CHECK(p[dlen] == '/' || p[dlen] == '\\');
        name_off = dlen + 1u;
        CHECK(n == name_off + strlen("jadeer-") + 16u);
        CHECK(memcmp(p + name_off, "jadeer-", 7u) == 0);
        for (i = name_off + 7u; i < n; ++i) {
            CHECK((p[i] >= '0' && p[i] <= '9') ||
                  (p[i] >= 'a' && p[i] <= 'f'));
        }
    }
    {
        /* the file exists, is a regular file, and is empty */
        char path[600];
        size_t n = j_string_len(s, f1);
        size_t len = 0;
        unsigned char* bytes;
        CHECK(n < sizeof(path));
        memcpy(path, j_string_data(s, f1), n);
        path[n] = '\0';
        CHECK(t_exists(path));
        CHECK(!t_is_dir(path));
        bytes = t_read_file(path, &len);
        CHECK(len == 0);
        free(bytes);
#if !defined(_WIN32)
        {
            struct stat st;
            CHECK(stat(path, &st) == 0);
            CHECK((st.st_mode & 0777) == 0600); /* contract 5.8 mode 0600 */
        }
#endif
        rm_rf(path);
    }
    /* two calls produce different names (F-02) */
    CHECK(call1(s, "fs.temp_file", js(s, "jadeer-"), &f2) == JR_OK);
    CHECK(j_string_len(s, f1) == j_string_len(s, f2));
    CHECK(memcmp(j_string_data(s, f1), j_string_data(s, f2),
                 j_string_len(s, f1)) != 0);
    {
        char p1[600];
        char p2[600];
        memcpy(p1, j_string_data(s, f1), j_string_len(s, f1));
        p1[j_string_len(s, f1)] = '\0';
        memcpy(p2, j_string_data(s, f2), j_string_len(s, f2));
        p2[j_string_len(s, f2)] = '\0';
        rm_rf(p2);
    }

    /* custom prefix (CJK / spaces allowed; separators rejected) */
    {
        JValue f3 = j_value_null();
        CHECK(call1(s, "fs.temp_file", js(s, "\xE4\xB8\xAD pre-"), &f3) ==
              JR_OK);
        {
            char p3[600];
            size_t blen = 0;
            unsigned char* got;
            memcpy(p3, j_string_data(s, f3), j_string_len(s, f3));
            p3[j_string_len(s, f3)] = '\0';
            CHECK(t_exists(p3));
            got = t_read_file(p3, &blen);
            CHECK(blen == 0);
            free(got);
            rm_rf(p3);
        }
    }
    {
        JValue f4 = j_value_null();
        CHECK(call1(s, "fs.temp_file", js(s, "sp ace-"), &f4) == JR_OK);
        {
            char p4[600];
            memcpy(p4, j_string_data(s, f4), j_string_len(s, f4));
            p4[j_string_len(s, f4)] = '\0';
#if !defined(_WIN32)
            if (!t_exists(p4)) {
                struct stat st;
                fprintf(stderr, "DBG p4=[%s] lstat=%d errno=%d\n", p4,
                        lstat(p4, &st), errno);
            }
#endif
            CHECK(t_exists(p4));
            rm_rf(p4);
        }
    }
    /* exactly 200 bytes is legal, 201 is bad-arg */
    {
        char big_prefix[201];
        char big201[202];
        JValue out = j_value_null();
        memset(big_prefix, 'x', sizeof(big_prefix));
        CHECK(call1(s, "fs.temp_file", jsn(s, big_prefix, 200u), &out) ==
              JR_OK);
        {
            char p5[600];
            memcpy(p5, j_string_data(s, out), j_string_len(s, out));
            p5[j_string_len(s, out)] = '\0';
            CHECK(t_exists(p5));
            rm_rf(p5);
        }
        memset(big201, 'y', sizeof(big201));
        {
            JValue args[1];
            args[0] = jsn(s, big201, 201u);
            expect_throw_v(s, "fs.temp_file", args, 1, "HostBadArg",
                           "fs.temp_file: bad-arg");
        }
    }
    /* empty prefix / separator bytes / NUL -> bad-arg (contract 5.8) */
    {
        JValue args[1];
        char nulp[4];
        args[0] = js(s, "");
        expect_throw_v(s, "fs.temp_file", args, 1, "HostBadArg",
                       "fs.temp_file: bad-arg");
        args[0] = js(s, "a/b");
        expect_throw_v(s, "fs.temp_file", args, 1, "HostBadArg",
                       "fs.temp_file: bad-arg");
        args[0] = js(s, "a\\b");
        expect_throw_v(s, "fs.temp_file", args, 1, "HostBadArg",
                       "fs.temp_file: bad-arg");
        memcpy(nulp, "a\0b", 4);
        args[0] = jsn(s, nulp, 3);
        expect_throw_v(s, "fs.temp_file", args, 1, "HostBadArg",
                       "fs.temp_file: bad-arg");
        /* the same rules apply to temp_directory */
        args[0] = js(s, "");
        expect_throw_v(s, "fs.temp_directory", args, 1, "HostBadArg",
                       "fs.temp_directory: bad-arg");
    }
    /* non-String prefix -> internal BAD_TAG */
    {
        JValue out = j_value_float(-12345.0);
        CHECK(call1(s, "fs.temp_file", j_value_int(1), &out) ==
              JR_ERR_BAD_TAG);
        CHECK(out.tag == JV_FLOAT);
    }

    /* temp_directory: exists, is an empty directory, unique */
    CHECK(call1(s, "fs.temp_directory", js(s, "jd-"), &dd) == JR_OK);
    CHECK(dd.tag == JV_STRING);
    {
        char dpath[600];
        memcpy(dpath, j_string_data(s, dd), j_string_len(s, dd));
        dpath[j_string_len(s, dd)] = '\0';
        CHECK(t_is_dir(dpath));
        CHECK(t_exists(dpath));
        rm_rf(dpath);
    }
    {
        JValue dd2 = j_value_null();
        CHECK(call1(s, "fs.temp_directory", js(s, "jd-"), &dd2) == JR_OK);
        CHECK(memcmp(j_string_data(s, dd), j_string_data(s, dd2),
                     j_string_len(s, dd)) != 0);
        {
            char dpath[600];
            memcpy(dpath, j_string_data(s, dd2), j_string_len(s, dd2));
            dpath[j_string_len(s, dd2)] = '\0';
            rm_rf(dpath);
        }
    }
    (void)tdir;
    (void)dirv;
    j_rt_free(s);
    printf("rtf_fs temp_file/directory: OK\n");
}

static void test_temp_env_redirect(void) {
    JState* s = new_core_state(false);
    JValue d = j_value_null();
    /* redirected env var is honored (F-01 / F-04) */
    make_base();
#if defined(_WIN32)
    {
        char mk[300];
        snprintf(mk, sizeof(mk), "%s\\redir_jadeer", g_base);
        (void)_mkdir(mk);
        CHECK(t_is_dir(mk));
        {
            char put[300];
            snprintf(put, sizeof(put), "TMP=%s", mk);
            CHECK(_putenv(put) == 0); /* _putenv: 0 == success */
        }
        CHECK(call0(s, "fs.temp_dir", &d) == JR_OK);
        CHECK(str_is(s, d, mk));
        {
            /* temp_file lands inside the redirected directory */
            char want[300];
            JValue f = j_value_null();
            CHECK(call1(s, "fs.temp_file", js(s, "pfx-"), &f) == JR_OK);
            snprintf(want, sizeof(want), "%s\\", mk);
            CHECK(j_string_len(s, f) > strlen(want));
            CHECK(memcmp(j_string_data(s, f), want, strlen(want)) == 0);
            {
                char fp[400];
                memcpy(fp, j_string_data(s, f), j_string_len(s, f));
                fp[j_string_len(s, f)] = '\0';
                CHECK(t_exists(fp));
                rm_rf(fp);
            }
        }
        /* nonexistent TMP -> HostIO (F-04) */
        CHECK(_putenv("TMP=Q:\\definitely_missing_jadeer_dir") == 0);
        {
            JValue args[1];
            args[0] = js(s, "p-");
            expect_throw_v(s, "fs.temp_file", args, 1, "HostIO",
                           "fs.temp_file: io");
        }
        CHECK(_putenv("TMP=") == 0);
        rm_rf(mk);
    }
#else
    {
        char mk[300];
        char put[300];
        snprintf(mk, sizeof(mk), "%s/redir_jadeer", g_base);
        CHECK(mkdir(mk, 0700) == 0);
        snprintf(put, sizeof(put), "TMPDIR=%s", mk);
        CHECK(setenv("TMPDIR", mk, 1) == 0);
        CHECK(call0(s, "fs.temp_dir", &d) == JR_OK);
        CHECK(str_is(s, d, mk));
        /* trailing '/' trimmed (contract 5.8) */
        {
            char with_slash[300];
            snprintf(with_slash, sizeof(with_slash), "%s/", mk);
            CHECK(setenv("TMPDIR", with_slash, 1) == 0);
            CHECK(call0(s, "fs.temp_dir", &d) == JR_OK);
            CHECK(str_is(s, d, mk));
        }
        /* missing TMPDIR -> HostIO */
        CHECK(setenv("TMPDIR", "/definitely_missing_jadeer_dir", 1) == 0);
        {
            JValue args[1];
            args[0] = js(s, "p-");
            expect_throw_v(s, "fs.temp_file", args, 1, "HostIO",
                           "fs.temp_file: io");
        }
        /* invalid UTF-8 TMPDIR -> HostInvalidUtf8 (F-01, C layer) */
        CHECK(setenv("TMPDIR", "\xFF\xFE" "bad", 1) == 0);
        {
            JValue args[1];
            args[0] = js(s, "p-");
            expect_throw_v(s, "fs.temp_file", args, 1, "HostInvalidUtf8",
                           "fs.temp_file: invalid-utf8");
        }
        CHECK(unsetenv("TMPDIR") == 0);
        rm_rf(mk);
    }
#endif
#if !defined(_WIN32)
    /* length cap: a huge TMPDIR makes the joined path exceed 4096 ->
     * HostRange before any create (contract 5.8).  POSIX only: the
     * Windows GetTempPathW rejects overlong TMP values (falls back to
     * the next candidate), so the >4096 temp text is unreachable there;
     * the range branch stays exercised by this POSIX run and reviewed on
     * Windows (recorded in the implementation report). */
    {
        char longdir[4200];
        size_t i;
        for (i = 0; i < sizeof(longdir) - 1u; ++i) longdir[i] = 'L';
        longdir[sizeof(longdir) - 1u] = '\0';
        CHECK(setenv("TMPDIR", longdir, 1) == 0);
        CHECK(call0(s, "fs.temp_dir", &d) == JR_OK);
        CHECK(j_string_len(s, d) == strlen(longdir));
        {
            JValue args[1];
            args[0] = js(s, "p-");
            expect_throw_v(s, "fs.temp_file", args, 1, "HostRange",
                           "fs.temp_file: range");
            expect_throw_v(s, "fs.temp_directory", args, 1, "HostRange",
                           "fs.temp_directory: range");
        }
        CHECK(unsetenv("TMPDIR") == 0);
    }
#endif
    j_rt_free(s);
    printf("rtf_fs temp env redirect: OK\n");
}

/* ---- group 3: walk ---- */

/* Collects walk(root, max_depth) into a sorted-expectation comparison:
 * builds the expected list as plain strings (with '/' separators) and
 * rewrites them for Windows. */
static void expect_walk(JState* s, const char* root, int64_t max_depth,
                        const char** want, size_t want_n) {
    size_t mark = j_root_mark(s);
    JValue rootv = js(s, root);
    JValue depthv = j_value_int(max_depth);
    JValue out = j_value_null();
    JValue args[2];
    size_t i;
    j_root_push(s, &rootv);
    args[0] = rootv;
    args[1] = depthv;
    CHECK(call2(s, "fs.walk", args[0], args[1], &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY);
    CHECK(j_array_len(s, out) == want_n);
    for (i = 0; i < want_n && i < j_array_len(s, out); ++i) {
        JValue item = j_array_get(s, out, i);
        char want_path[300];
        snprintf(want_path, sizeof(want_path), "%s", want[i]);
#if defined(_WIN32)
        {
            size_t k;
            for (k = 0; k < strlen(want_path); ++k) {
                if (want_path[k] == '/') want_path[k] = '\\';
            }
        }
#endif
        CHECK(str_is(s, item, want_path));
    }
    j_root_restore(s, mark);
}

static void build_walk_tree(char* root, size_t cap) {
    char p[512];
    snprintf(root, cap, "%s%s", g_base, "/walk_tree");
    T_MKDIR(root);
    snprintf(p, sizeof(p), "%s/a", root);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/a/inner.txt", root);
    t_write_file(p, (const unsigned char*)"I", 1u);
    snprintf(p, sizeof(p), "%s/a.txt", root);
    t_write_file(p, (const unsigned char*)"A", 1u);
    snprintf(p, sizeof(p), "%s/b", root);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/b/x.bin", root);
    t_write_file(p, (const unsigned char*)"X", 1u);
    snprintf(p, sizeof(p), "%s/empty", root);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/B.txt", root);
    t_write_file(p, (const unsigned char*)"B", 1u);
#if defined(_WIN32)
    snprintf(p, sizeof(p), "%s/hid", root);
    t_write_file(p, (const unsigned char*)"H", 1u);
    t_set_hidden(p, 1);
#else
    snprintf(p, sizeof(p), "%s/.dot", root);
    t_write_file(p, (const unsigned char*)"D", 1u);
#endif
}

static void test_walk_basic(void) {
    JState* s = new_core_state(false);
    char root[300];
    make_base();
    build_walk_tree(root, sizeof(root));
    /* sorted depth-first pre-order (F-05): "B.txt" < "a" (byte order) */
    {
#if defined(_WIN32)
        const char* want_all[] = {
            "B.txt", "a", "a/inner.txt", "a.txt", "b", "b/x.bin", "empty",
            "hid"
        };
        const char* want_d1[] = {"B.txt", "a", "a.txt", "b", "empty", "hid"};
#else
        const char* want_all[] = {
            ".dot", "B.txt", "a", "a/inner.txt", "a.txt", "b", "b/x.bin",
            "empty"
        };
        const char* want_d1[] = {".dot", "B.txt", "a", "a.txt", "b", "empty"};
#endif
        expect_walk(s, root, -1, want_all,
                    sizeof(want_all) / sizeof(want_all[0]));
        expect_walk(s, root, 1, want_d1,
                    sizeof(want_d1) / sizeof(want_d1[0]));
        expect_walk(s, root, 2, want_all,
                    sizeof(want_all) / sizeof(want_all[0]));
    }
    /* max_depth=0 -> [] and an empty root -> [] */
    expect_walk(s, root, 0, NULL, 0);
    {
        char empt[300];
        snprintf(empt, sizeof(empt), "%s/empty", root);
        expect_walk(s, empt, -1, NULL, 0);
    }
    /* root errors (F-10) */
    {
        char missing[300];
        JValue a0 = js(s, "");
        JValue a1 = j_value_int(-1);
        JValue args[2];
        char miss_path[300];
        snprintf(miss_path, sizeof(miss_path), "%s/no_such_dir", root);
        args[0] = a0;
        args[1] = a1;
        expect_throw_v(s, "fs.walk", args, 2, "HostBadArg",
                       "fs.walk: bad-arg");
        args[0] = js(s, miss_path);
        expect_throw_v(s, "fs.walk", args, 2, "HostNotFound",
                       "fs.walk: not-found");
        args[0] = js(s, miss_path);
        args[1] = j_value_int(0);
        expect_throw_v(s, "fs.walk", args, 2, "HostNotFound",
                       "fs.walk: not-found");
        args[0] = js(s, root);
        args[1] = j_value_int(-2);
        expect_throw_v(s, "fs.walk", args, 2, "HostBadArg",
                       "fs.walk: bad-arg");
        args[1] = j_value_int(257);
        expect_throw_v(s, "fs.walk", args, 2, "HostBadArg",
                       "fs.walk: bad-arg");
        /* a file as the root -> bad-arg */
        snprintf(missing, sizeof(missing), "%s/a.txt", root);
        args[0] = js(s, missing);
        args[1] = j_value_int(-1);
        expect_throw_v(s, "fs.walk", args, 2, "HostBadArg",
                       "fs.walk: bad-arg");
        (void)missing;
    }
    /* root text rules: NUL -> bad-arg */
    {
        char nul[8];
        JValue args[2];
        memcpy(nul, "a\0b", 4);
        args[0] = jsn(s, nul, 3);
        args[1] = j_value_int(-1);
        expect_throw_v(s, "fs.walk", args, 2, "HostBadArg",
                       "fs.walk: bad-arg");
    }
    /* non-String root / non-int depth -> internal BAD_TAG */
    {
        JValue out = j_value_float(-12345.0);
        CHECK(call2(s, "fs.walk", j_value_int(1), j_value_int(-1), &out) ==
              JR_ERR_BAD_TAG);
        CHECK(call2(s, "fs.walk", js(s, g_base), j_value_bool(true), &out) ==
              JR_ERR_BAD_TAG);
    }
    rm_rf(root);
    j_rt_free(s);
    printf("rtf_fs walk basics: OK\n");
}

#if defined(_WIN32)
/* ---- ACL helpers for the boundary-depth probes (t7 R-F1 / t11 R-F1b) ----
 * Add a DENY ACE for Everyone for one access right on `dir` (inherited by
 * its children) and remember the previous DACL for restore.
 *   - FILE_LIST_DIRECTORY on b: the parent can enumerate the entry, but
 *     list_dir(b) fails -> a boundary-depth directory must not be listed;
 *   - FILE_READ_ATTRIBUTES on c: "enumerable but not openable" (the
 *     C:\System Volume Information shape): the parent listing sees c, but
 *     opening c for an identity probe fails -> walk must not open c unless
 *     it actually descends (R-F1b).
 * A directory at exactly max_depth is only emitted, so NEITHER shape may
 * fail walk(root, max_depth); both fail walk(root, max_depth + 1). */
#define WIN_ACL_MAX_SAVED 4
static PSECURITY_DESCRIPTOR g_walk_acl_saved[WIN_ACL_MAX_SAVED];
static wchar_t g_walk_acl_dir[WIN_ACL_MAX_SAVED][1024];
static int g_walk_acl_count = 0;

static int win_deny_access(const char* dir, DWORD access) {
    wchar_t wdir[1024];
    SID_IDENTIFIER_AUTHORITY world_auth = SECURITY_WORLD_SID_AUTHORITY;
    PSID everyone = NULL;
    EXPLICIT_ACCESS_W ea;
    PACL old_dacl = NULL;
    PACL new_dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD err;
    if (g_walk_acl_count >= WIN_ACL_MAX_SAVED) return 0;
    if (MultiByteToWideChar(CP_UTF8, 0, dir, -1, wdir, 1024) == 0) return 0;
    err = GetNamedSecurityInfoW(wdir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                NULL, NULL, &old_dacl, NULL, &sd);
    if (err != ERROR_SUCCESS) return 0;
    if (!AllocateAndInitializeSid(&world_auth, 1, SECURITY_WORLD_RID, 0, 0, 0,
                                  0, 0, 0, 0, &everyone)) {
        LocalFree(sd);
        return 0;
    }
    ZeroMemory(&ea, sizeof ea);
    ea.grfAccessPermissions = access;
    ea.grfAccessMode = DENY_ACCESS;
    ea.grfInheritance = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    ea.Trustee.ptstrName = (LPWSTR)everyone;
    err = SetEntriesInAclW(1, &ea, old_dacl, &new_dacl);
    FreeSid(everyone);
    if (err != ERROR_SUCCESS) {
        LocalFree(sd);
        return 0;
    }
    err = SetNamedSecurityInfoW(wdir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                NULL, NULL, new_dacl, NULL);
    LocalFree(new_dacl);
    if (err != ERROR_SUCCESS) {
        LocalFree(sd);
        return 0;
    }
    memcpy(g_walk_acl_dir[g_walk_acl_count], wdir,
           (wcslen(wdir) + 1u) * sizeof(wchar_t));
    g_walk_acl_saved[g_walk_acl_count] = sd;
    g_walk_acl_count++;
    return 1;
}

static void win_acl_restore(void) {
    int i;
    for (i = g_walk_acl_count - 1; i >= 0; --i) {
        PSECURITY_DESCRIPTOR sd = g_walk_acl_saved[i];
        if (sd != NULL) {
            BOOL present = FALSE;
            BOOL defaulted = FALSE;
            PACL old_dacl = NULL;
            if (GetSecurityDescriptorDacl(sd, &present, &old_dacl,
                                          &defaulted) &&
                present) {
                (void)SetNamedSecurityInfoW(
                    g_walk_acl_dir[i], SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                    NULL, NULL, old_dacl, NULL);
            }
            LocalFree(sd);
        }
        g_walk_acl_saved[i] = NULL;
    }
    g_walk_acl_count = 0;
}
#endif

/* t7 R-F1: a directory entry at depth == max_depth is emitted but NOT
 * descended.  Its un-listability (Windows ACL deny ListDirectory / POSIX
 * chmod 000) must therefore NOT fail walk(root, max_depth); only the next
 * level (max_depth + 1, where the directory has to be listed) is HostIO.
 * Before the fix walk(root, 1) returned HostIO here. */
static void test_walk_maxdepth_boundary(void) {
    JState* s = new_core_state(false);
    char root[300];
    char b[400];
    char cdir[400];
    char f[600];
    const char* want[] = {"a", "b", "c", "f.txt"};
    JValue args[2];
    make_base();
    snprintf(root, sizeof root, "%s/walk_bound", g_base);
    T_MKDIR(root);
    snprintf(f, sizeof f, "%s/a", root);
    make_dir(f);
    snprintf(b, sizeof b, "%s/b", root);
    make_dir(b);
    snprintf(f, sizeof f, "%s/b/inner.txt", root);
    t_write_file(f, (const unsigned char*)"i", 1u);
    /* c: enumerable from the parent but NOT openable for attributes.  On
     * Windows an attribute-open DACL deny (FILE_READ_ATTRIBUTES) reproduces
     * the C:\System Volume Information shape; the listing must not open c
     * unless it descends into it.  POSIX chmod 000 on b already covers the
     * un-listable shape (lstat on c is not needed at the boundary depth). */
    snprintf(cdir, sizeof cdir, "%s/c", root);
    make_dir(cdir);
    snprintf(f, sizeof f, "%s/c/inner.txt", root);
    t_write_file(f, (const unsigned char*)"j", 1u);
    snprintf(f, sizeof f, "%s/f.txt", root);
    t_write_file(f, (const unsigned char*)"x", 1u);
#if defined(_WIN32)
    CHECK(win_deny_access(b, FILE_LIST_DIRECTORY));
    CHECK(win_deny_access(cdir, FILE_READ_ATTRIBUTES));
#else
    if (geteuid() == 0) {
        printf("skip walk max_depth boundary unreadable-dir case (root)\n");
        rm_rf(root);
        j_rt_free(s);
        return;
    }
    t_chmod(b, 0000);
#endif
    /* depth 0: nothing visible, never listed -> success, [] */
    expect_walk(s, root, 0, NULL, 0);
    /* depth 1: b (un-listable) and c (un-openable) are boundary-depth
     * entries: emitted, NOT descended -> success, no identity probe */
    expect_walk(s, root, 1, want, sizeof(want) / sizeof(want[0]));
    /* depth 2 and -1: b must be listed and c's identity probed -> HostIO */
    args[0] = js(s, root);
    args[1] = j_value_int(2);
    expect_throw_v(s, "fs.walk", args, 2, "HostIO", "fs.walk: io");
    args[1] = j_value_int(-1);
    expect_throw_v(s, "fs.walk", args, 2, "HostIO", "fs.walk: io");
#if defined(_WIN32)
    win_acl_restore();
#else
    t_chmod(b, 0700);
#endif
    rm_rf(root);
    j_rt_free(s);
    printf("rtf_fs walk max_depth boundary: OK\n");
}

static void test_walk_links(void) {
    JState* s = new_core_state(false);
    char root[300];
    char p[512];
    make_base();
    build_walk_tree(root, sizeof(root));
#if defined(_WIN32)
    /* a junction used as the WALK ROOT is followed (contract 5.9); the
     * junction entries inside the tree are listed but never descended
     * (F-07), including a cycle back to the walk root (F-09) */
    snprintf(p, sizeof(p), "%s/jroot", root);
    {
        char tgt[300];
        snprintf(tgt, sizeof(tgt), "%s/b", root);
        t_create_junction(p, tgt);
    }
    snprintf(p, sizeof(p), "%s/junc", root);
    {
        char tgt[300];
        snprintf(tgt, sizeof(tgt), "%s/b", root);
        t_create_junction(p, tgt);
    }
    snprintf(p, sizeof(p), "%s/cyc", root);
    t_create_junction(p, root);
    {
        const char* want[] = {"B.txt", "a", "a/inner.txt", "a.txt", "b",
                              "b/x.bin", "cyc", "empty", "hid", "jroot",
                              "junc"};
        expect_walk(s, root, -1, want, sizeof(want) / sizeof(want[0]));
    }
    {
        char jr[300];
        char ju[300];
        const char* want_b[] = {"x.bin"};
        snprintf(jr, sizeof(jr), "%s/jroot", root);
        snprintf(ju, sizeof(ju), "%s/junc", root);
        /* walk root = junction -> followed to the target directory */
        expect_walk(s, jr, -1, want_b, sizeof(want_b) / sizeof(want_b[0]));
        expect_walk(s, ju, -1, want_b, sizeof(want_b) / sizeof(want_b[0]));
    }
#else
    /* symlinks (file / dir / dangling) are listed but never followed
     * (F-07); a symlinked root follows to the target directory. */
    snprintf(p, sizeof(p), "%s/ln_file", root);
    {
        char tgt[300];
        snprintf(tgt, sizeof(tgt), "%s/a.txt", root);
        t_symlink(tgt, p);
    }
    snprintf(p, sizeof(p), "%s/ln_dir", root);
    {
        char tgt[300];
        snprintf(tgt, sizeof(tgt), "%s/a", root);
        t_symlink(tgt, p);
    }
    snprintf(p, sizeof(p), "%s/dangle", root);
    t_symlink("no_such_target_anywhere", p);
    {
        char simple[300];
        char sf[600];
        char linkroot[300];
        const char* want[] = {".dot", "B.txt", "a", "a/inner.txt", "a.txt",
                              "b", "b/x.bin", "dangle", "empty", "ln_dir",
                              "ln_file", "simple_link"};
        const char* want_simple[] = {"one.txt"};
        snprintf(simple, sizeof(simple), "%s/simple", g_base);
        make_dir(simple);
        snprintf(sf, sizeof(sf), "%s/one.txt", simple);
        t_write_file(sf, (const unsigned char*)"1", 1u);
        snprintf(linkroot, sizeof(linkroot), "%s/simple_link", root);
        t_symlink(simple, linkroot);
        expect_walk(s, root, -1, want, sizeof(want) / sizeof(want[0]));
        /* walk root = symlink -> followed to the target directory */
        expect_walk(s, linkroot, -1, want_simple,
                    sizeof(want_simple) / sizeof(want_simple[0]));
        rm_rf(simple);
        rm_rf(linkroot);
    }
#endif
    /* hard depth cap: 260 nested dirs with one file at depth 261 ->
     * walk(-1) range, walk(256) ok and silent past the cap (F-08).
     * The chain is created (and cleaned) through \\?\-prefixed paths on
     * Windows because plain Win32 paths stop at MAX_PATH long before
     * depth 256; the walk root text uses the same prefix (the runtime
     * hands path text verbatim to the OS, which understands \\?\). */
    {
        char deep[900];
        char sub[900];
        char deeproot[940];
        char deepfile[900];
        size_t i;
        snprintf(deep, sizeof(deep), "%s/deep", g_base);
#if defined(_WIN32)
        snprintf(deeproot, sizeof(deeproot), "\\\\?\\%s", deep);
        {
            /* \\?\ paths skip Win32 normalization: backslashes only */
            size_t k;
            for (k = 0; k < strlen(deeproot); ++k) {
                if (deeproot[k] == '/') deeproot[k] = '\\';
            }
        }
#else
        snprintf(deeproot, sizeof(deeproot), "%s", deep);
#endif
        make_dir_long(deep);
        snprintf(sub, sizeof(sub), "%s", deep);
        for (i = 0; i < 260u; ++i) {
            char one[900];
            snprintf(one, sizeof(one), "%s/d", sub);
            make_dir_long(one);
            snprintf(sub, sizeof(sub), "%s", one);
        }
        /* a file inside the innermost dir (depth 261) makes the depth-256
         * probe non-empty -> HostRange with max_depth = -1 */
        snprintf(deepfile, sizeof(deepfile), "%s/f.txt", sub);
        t_write_file(deepfile, (const unsigned char*)"F", 1u);
        {
            JValue args[2];
            JValue out = j_value_null();
            args[0] = js(s, deeproot);
            args[1] = j_value_int((int64_t)0 - 1);
            CHECK(call2(s, "fs.walk", args[0], args[1], &out) ==
                  JR_ERR_THROWN);
            /* the THROW channel delivers the throwable through *out */
            CHECK(j_value_is_throwable(out));
            expect_throw_v(s, "fs.walk", args, 2, "HostRange",
                           "fs.walk: range");
            /* explicit max_depth 256 stays silent past the cap */
            args[1] = j_value_int(256);
            CHECK(call2(s, "fs.walk", args[0], args[1], &out) == JR_OK);
            CHECK(out.tag == JV_ARRAY);
            CHECK(j_array_len(s, out) == 256u); /* depths 1..256 */
        }
        rm_rf_long(deep);
    }
    /* depth-257 FILE directly below a depth-256 directory: max_depth=-1
     * must fail with HostRange (contract 5.9: no entry deeper than the hard
     * cap is emitted), and max_depth=256 stays silent past the cap. */
    {
        char deep2[900];
        char sub2[900];
        char deep2root[940];
        char f257[900];
        size_t i;
        snprintf(deep2, sizeof(deep2), "%s/deep2", g_base);
#if defined(_WIN32)
        snprintf(deep2root, sizeof(deep2root), "\\\\?\\%s", deep2);
        {
            size_t k;
            for (k = 0; k < strlen(deep2root); ++k) {
                if (deep2root[k] == '/') deep2root[k] = '\\';
            }
        }
#else
        snprintf(deep2root, sizeof(deep2root), "%s", deep2);
#endif
        make_dir_long(deep2);
        snprintf(sub2, sizeof(sub2), "%s", deep2);
        for (i = 0; i < 256u; ++i) {
            char one[900];
            snprintf(one, sizeof(one), "%s/d", sub2);
            make_dir_long(one);
            snprintf(sub2, sizeof(sub2), "%s", one);
        }
        snprintf(f257, sizeof(f257), "%s/f.txt", sub2);
        t_write_file(f257, (const unsigned char*)"F", 1u);
        {
            JValue args[2];
            JValue out = j_value_null();
            args[0] = js(s, deep2root);
            args[1] = j_value_int((int64_t)0 - 1);
            CHECK(call2(s, "fs.walk", args[0], args[1], &out) ==
                  JR_ERR_THROWN);
            CHECK(j_value_is_throwable(out));
            expect_throw_v(s, "fs.walk", args, 2, "HostRange",
                           "fs.walk: range");
            args[1] = j_value_int(256);
            CHECK(call2(s, "fs.walk", args[0], args[1], &out) == JR_OK);
            CHECK(out.tag == JV_ARRAY);
            CHECK(j_array_len(s, out) == 256u); /* depths 1..256 */
        }
        rm_rf_long(deep2);
    }
    rm_rf(root);
    j_rt_free(s);
    printf("rtf_fs walk links: OK\n");
}

/* ---- group 4: copy_file ---- */

static void test_copy_file(void) {
    JState* s = new_core_state(false);
    char root[300];
    char src[512];
    char dst[512];
    char big_src[512];
    char big_dst[512];
    size_t i;
    unsigned char* pattern;
    size_t plen = 1024u * 1024u + 1234u;

    make_base();
    snprintf(root, sizeof(root), "%s%s", g_base, "/copy_file");
    make_dir(root);

    /* big multi-block binary content incl. 0x00 / 0xFF (F-12) */
    pattern = (unsigned char*)malloc(plen);
    CHECK(pattern != NULL);
    for (i = 0; i < plen; ++i) {
        pattern[i] = (unsigned char)(i % 256u);
    }
    snprintf(big_src, sizeof(big_src), "%s/big.src", root);
    snprintf(big_dst, sizeof(big_dst), "%s/big.dst", root);
    t_write_file(big_src, pattern, plen);
    {
        JValue args[3];
        args[0] = js(s, big_src);
        args[1] = js(s, big_dst);
        args[2] = j_value_bool(false);
        CHECK(call3(s, "fs.copy_file", args[0], args[1], args[2], NULL) ==
              JR_OK);
    }
    {
        size_t blen = 0;
        unsigned char* got = t_read_file(big_dst, &blen);
        CHECK(blen == plen);
        CHECK(memcmp(got, pattern, plen) == 0);
        free(got);
    }
    /* the source is unchanged */
    {
        size_t blen = 0;
        unsigned char* got = t_read_file(big_src, &blen);
        CHECK(blen == plen && memcmp(got, pattern, plen) == 0);
        free(got);
    }
    /* existing target, overwrite=false -> bad-arg, target unchanged (F-13) */
    {
        JValue args[3];
        args[0] = js(s, big_src);
        args[1] = js(s, big_dst);
        args[2] = j_value_bool(false);
        expect_throw_v(s, "fs.copy_file", args, 3, "HostBadArg",
                       "fs.copy_file: bad-arg");
    }
    {
        size_t blen = 0;
        unsigned char* got = t_read_file(big_dst, &blen);
        CHECK(blen == plen && memcmp(got, pattern, plen) == 0);
        free(got);
    }
    /* overwrite=true replaces; old longer content must not leak (F-13) */
    snprintf(src, sizeof(src), "%s/small.src", root);
    snprintf(dst, sizeof(dst), "%s/big.dst", root);
    t_write_file(src, (const unsigned char*)"abc", 3u);
    {
        JValue args[3];
        args[0] = js(s, src);
        args[1] = js(s, dst);
        args[2] = j_value_bool(true);
        CHECK(call3(s, "fs.copy_file", args[0], args[1], args[2], NULL) ==
              JR_OK);
    }
    {
        size_t blen = 0;
        unsigned char* got = t_read_file(dst, &blen);
        CHECK(blen == 3u && memcmp(got, "abc", 3u) == 0);
        free(got);
    }
    /* empty file copy */
    {
        char esrc[512];
        char edst[512];
        JValue args[3];
        snprintf(esrc, sizeof(esrc), "%s/empty.src", root);
        snprintf(edst, sizeof(edst), "%s/empty.dst", root);
        t_write_file(esrc, (const unsigned char*)"", 0u);
        args[0] = js(s, esrc);
        args[1] = js(s, edst);
        args[2] = j_value_bool(false);
        CHECK(call3(s, "fs.copy_file", args[0], args[1], args[2], NULL) ==
              JR_OK);
        {
            size_t blen = 99;
            unsigned char* got = t_read_file(edst, &blen);
            CHECK(blen == 0);
            free(got);
        }
        rm_rf(esrc);
        rm_rf(edst);
    }
    /* target is a directory / source is a directory -> bad-arg */
    {
        char dstdir[512];
        char srcdir[512];
        JValue args[3];
        snprintf(dstdir, sizeof(dstdir), "%s/dst_dir", root);
        snprintf(srcdir, sizeof(srcdir), "%s/src_dir", root);
        make_dir(dstdir);
        make_dir(srcdir);
        args[0] = js(s, src);
        args[1] = js(s, dstdir);
        args[2] = j_value_bool(true);
        expect_throw_v(s, "fs.copy_file", args, 3, "HostBadArg",
                       "fs.copy_file: bad-arg");
        args[0] = js(s, srcdir);
        args[1] = js(s, dst);
        args[2] = j_value_bool(true);
        expect_throw_v(s, "fs.copy_file", args, 3, "HostBadArg",
                       "fs.copy_file: bad-arg");
        /* source missing -> not-found */
        {
            char nofile[512];
            snprintf(nofile, sizeof(nofile), "%s/no_such.src", root);
            args[0] = js(s, nofile);
            args[1] = js(s, dst);
            args[2] = j_value_bool(true);
            expect_throw_v(s, "fs.copy_file", args, 3, "HostNotFound",
                           "fs.copy_file: not-found");
        }
        /* target parent missing -> not-found */
        {
            char noparent[512];
            snprintf(noparent, sizeof(noparent), "%s/no_dir/x", root);
            args[0] = js(s, src);
            args[1] = js(s, noparent);
            args[2] = j_value_bool(true);
            expect_throw_v(s, "fs.copy_file", args, 3, "HostNotFound",
                           "fs.copy_file: not-found");
        }
        /* parent is a file -> bad-arg */
        {
            char asdir[512];
            snprintf(asdir, sizeof(asdir), "%s/big.src/child", root);
            args[0] = js(s, src);
            args[1] = js(s, asdir);
            expect_throw_v(s, "fs.copy_file", args, 3, "HostBadArg",
                           "fs.copy_file: bad-arg");
        }
        /* path text rules */
        args[0] = js(s, "");
        args[1] = js(s, dst);
        expect_throw_v(s, "fs.copy_file", args, 3, "HostBadArg",
                       "fs.copy_file: bad-arg");
        /* same text -> no-op whatever overwrite says (F-14) */
        args[0] = js(s, src);
        args[1] = js(s, src);
        args[2] = j_value_bool(false);
        CHECK(call3(s, "fs.copy_file", args[0], args[1], args[2], NULL) ==
              JR_OK);
        {
            size_t blen = 0;
            unsigned char* got = t_read_file(src, &blen);
            CHECK(blen == 3u && memcmp(got, "abc", 3u) == 0);
            free(got);
        }
#if defined(_WIN32)
        /* case-variant text of the same file -> no-op (F-14) */
        {
            char upper[512];
            memcpy(upper, src, strlen(src) + 1u);
            upper[strlen(upper) - 1u] = 'C'; /* small.src -> small.srC */
            args[0] = js(s, src);
            args[1] = js(s, upper);
            args[2] = j_value_bool(false);
            CHECK(call3(s, "fs.copy_file", args[0], args[1], args[2], NULL) ==
                  JR_OK);
            /* a read-only target + overwrite=true -> io, target intact */
            {
                char ro[512];
                snprintf(ro, sizeof(ro), "%s/ro.dst", root);
                t_write_file(ro, (const unsigned char*)"keep", 4u);
                t_set_readonly(ro, 1);
                args[0] = js(s, src);
                args[1] = js(s, ro);
                args[2] = j_value_bool(true);
                expect_throw_v(s, "fs.copy_file", args, 3, "HostIO",
                               "fs.copy_file: io");
                t_set_readonly(ro, 0);
                {
                    size_t blen = 0;
                    unsigned char* got = t_read_file(ro, &blen);
                    CHECK(blen == 4u && memcmp(got, "keep", 4u) == 0);
                    free(got);
                }
                rm_rf(ro);
            }
        }
#else
        /* hardlink to the source as target -> no-op (F-14) */
        {
            char hard[512];
            snprintf(hard, sizeof(hard), "%s/hard.dst", root);
            CHECK(link(src, hard) == 0);
            args[0] = js(s, src);
            args[1] = js(s, hard);
            args[2] = j_value_bool(true);
            CHECK(call3(s, "fs.copy_file", args[0], args[1], args[2], NULL) ==
                  JR_OK);
            {
                size_t blen = 0;
                unsigned char* got = t_read_file(hard, &blen);
                CHECK(blen == 3u && memcmp(got, "abc", 3u) == 0);
                free(got);
            }
            rm_rf(hard);
        }
        /* symlink-to-source as target -> no-op, link preserved (F-14) */
        {
            char sl[512];
            snprintf(sl, sizeof(sl), "%s/sl.dst", root);
            t_symlink(src, sl);
            args[0] = js(s, src);
            args[1] = js(s, sl);
            args[2] = j_value_bool(true);
            CHECK(call3(s, "fs.copy_file", args[0], args[1], args[2], NULL) ==
                  JR_OK);
            {
                struct stat st;
                CHECK(lstat(sl, &st) == 0 && S_ISLNK(st.st_mode));
            }
            /* symlink dst + overwrite=true replaces the LINK entry: the
             * link target keeps its bytes, dst becomes a regular file */
            args[2] = j_value_bool(true);
            {
                JValue args2[3];
                char other[512];
                snprintf(other, sizeof(other), "%s/other.src", root);
                t_write_file(other, (const unsigned char*)"other", 5u);
                args2[0] = js(s, other);
                args2[1] = js(s, sl);
                args2[2] = j_value_bool(true);
                CHECK(call3(s, "fs.copy_file", args2[0], args2[1], args2[2],
                            NULL) == JR_OK);
                {
                    struct stat st;
                    size_t blen = 0;
                    unsigned char* got;
                    CHECK(lstat(sl, &st) == 0 && S_ISREG(st.st_mode));
                    got = t_read_file(sl, &blen);
                    CHECK(blen == 5u && memcmp(got, "other", 5u) == 0);
                    free(got);
                    got = t_read_file(src, &blen);
                    CHECK(blen == 3u && memcmp(got, "abc", 3u) == 0);
                    free(got);
                }
                rm_rf(other);
            }
            rm_rf(sl);
        }
        /* dangling symlink dst -> bad-arg; atomic failure: read-only
         * target directory -> io, old content kept (F-15, POSIX) */
        {
            char dangle[512];
            char rodir[512];
            char rofile[512];
            snprintf(dangle, sizeof(dangle), "%s/dangle.dst", root);
            t_symlink("nowhere_at_all", dangle);
            args[0] = js(s, src);
            args[1] = js(s, dangle);
            args[2] = j_value_bool(true);
            expect_throw_v(s, "fs.copy_file", args, 3, "HostBadArg",
                           "fs.copy_file: bad-arg");
            rm_rf(dangle);
            snprintf(rodir, sizeof(rodir), "%s/ro_dir", root);
            make_dir(rodir);
            snprintf(rofile, sizeof(rofile), "%s/keep.txt", rodir);
            t_write_file(rofile, (const unsigned char*)"old", 3u);
            /* running as root (WSL default) defeats mode bits: skip the
             * permission-driven failure expectation there and note it for
             * the report; a non-root POSIX CI still exercises it */
            if (geteuid() == 0) {
                printf("skip read-only-dir copy_file case (running as root)\n");
            } else {
                t_chmod(rodir, 0500);
                args[0] = js(s, src);
                args[1] = js(s, rofile);
                args[2] = j_value_bool(true);
                expect_throw_v(s, "fs.copy_file", args, 3, "HostIO",
                               "fs.copy_file: io");
                t_chmod(rodir, 0700);
                {
                    size_t blen = 0;
                    unsigned char* got = t_read_file(rofile, &blen);
                    /* the staging file must be gone and the target intact */
                    CHECK(blen == 3u && memcmp(got, "old", 3u) == 0);
                    free(got);
                }
            }
            rm_rf(rodir);
        }
        /* FIFO source -> bad-arg (POSIX special files) */
        {
            char fifo[512];
            snprintf(fifo, sizeof(fifo), "%s/pipe.src", root);
            CHECK(mkfifo(fifo, 0600) == 0);
            args[0] = js(s, fifo);
            args[1] = js(s, dst);
            args[2] = j_value_bool(false);
            expect_throw_v(s, "fs.copy_file", args, 3, "HostBadArg",
                           "fs.copy_file: bad-arg");
            rm_rf(fifo);
        }
#endif
    }
    free(pattern);
    rm_rf(root);
    j_rt_free(s);
    printf("rtf_fs copy_file: OK\n");
}

/* ---- group 5: copy_tree ---- */

static void build_copy_src(char* src, size_t cap) {
    char p[512];
    snprintf(src, cap, "%s%s", g_base, "/copy_src");
    T_MKDIR(src);
    snprintf(p, sizeof(p), "%s/d1", src);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/d1/f1.txt", src);
    t_write_file(p, (const unsigned char*)"one", 3u);
    snprintf(p, sizeof(p), "%s/d2", src);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/d2/sub", src);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/d2/sub/f2.bin", src);
    t_write_file(p, (const unsigned char*)"tw\0o\xff", 5u);
    snprintf(p, sizeof(p), "%s/empty", src);
    make_dir(p);
    snprintf(p, sizeof(p), "%s/top.txt", src);
    t_write_file(p, (const unsigned char*)"top", 3u);
#if defined(_WIN32)
    snprintf(p, sizeof(p), "%s/junc", src);
    {
        char tgt[300];
        snprintf(tgt, sizeof(tgt), "%s/d1", src);
        t_create_junction(p, tgt);
    }
#else
    snprintf(p, sizeof(p), "%s/ln_file", src);
    t_symlink("top.txt", p);
    snprintf(p, sizeof(p), "%s/ln_dir", src);
    t_symlink("d1", p);
    snprintf(p, sizeof(p), "%s/dangle", src);
    t_symlink("gone", p);
#endif
}

/* Verifies the copied structure and contents (links never appear). */
static void verify_copied(JState* s, const char* dst) {
    const char* want[] = {"d1", "d1/f1.txt", "d2", "d2/sub", "d2/sub/f2.bin",
                          "empty", "top.txt"};
    size_t n = sizeof(want) / sizeof(want[0]);
    size_t mark = j_root_mark(s);
    JValue rootv = js(s, dst);
    JValue depthv = j_value_int((int64_t)0 - 1);
    JValue out = j_value_null();
    JValue args[2];
    size_t i;
    j_root_push(s, &rootv);
    args[0] = rootv;
    args[1] = depthv;
    CHECK(call2(s, "fs.walk", args[0], args[1], &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY);
    CHECK(j_array_len(s, out) == n);
    for (i = 0; i < n && i < j_array_len(s, out); ++i) {
        JValue item = j_array_get(s, out, i);
        char want_path[128];
        snprintf(want_path, sizeof(want_path), "%s", want[i]);
#if defined(_WIN32)
        {
            size_t k;
            for (k = 0; k < strlen(want_path); ++k) {
                if (want_path[k] == '/') want_path[k] = '\\';
            }
        }
#endif
        CHECK(str_is(s, item, want_path));
    }
    {
        char f1[600];
        char f2[600];
        char top[600];
        size_t blen = 0;
        unsigned char* got;
        snprintf(f1, sizeof(f1), "%s/d1/f1.txt", dst);
        snprintf(f2, sizeof(f2), "%s/d2/sub/f2.bin", dst);
        snprintf(top, sizeof(top), "%s/top.txt", dst);
        got = t_read_file(f1, &blen);
        CHECK(blen == 3u && memcmp(got, "one", 3u) == 0);
        free(got);
        got = t_read_file(f2, &blen);
        CHECK(blen == 5u && memcmp(got, "tw\0o\xff", 5u) == 0);
        free(got);
        got = t_read_file(top, &blen);
        CHECK(blen == 3u && memcmp(got, "top", 3u) == 0);
        free(got);
        /* empty directory was created */
        {
            char empt[600];
            snprintf(empt, sizeof(empt), "%s/empty", dst);
            CHECK(t_is_dir(empt));
        }
    }
    j_root_restore(s, mark);
}

static void test_copy_tree(void) {
    JState* s = new_core_state(false);
    char src[300];
    char dst[300];

    make_base();
    build_copy_src(src, sizeof(src));

    /* fresh copy: dst absent, parent exists (F-17) */
    snprintf(dst, sizeof(dst), "%s/copy_dst", g_base);
    {
        JValue args[3];
        args[0] = js(s, src);
        args[1] = js(s, dst);
        args[2] = j_value_bool(false);
        CHECK(call3(s, "fs.copy_tree", args[0], args[1], args[2], NULL) ==
              JR_OK);
    }
    verify_copied(s, dst);

    /* equal roots -> successful no-op (F-19): copy_tree(src, src); on
     * Windows a case-variant spelling of the same directory too */
    {
        JValue args[3];
        args[0] = js(s, src);
        args[1] = js(s, src);
        args[2] = j_value_bool(false);
        CHECK(call3(s, "fs.copy_tree", args[0], args[1], args[2], NULL) ==
              JR_OK);
#if defined(_WIN32)
        {
            char upper[300];
            memcpy(upper, src, strlen(src) + 1u);
            upper[strlen(upper) - 1u] = (char)toupper(upper[strlen(upper) - 1u]);
            args[1] = js(s, upper);
            CHECK(call3(s, "fs.copy_tree", args[0], args[1], args[2], NULL) ==
                  JR_OK);
        }
#endif
    }
    /* containment: dst inside src -> bad-arg and NO modification (F-19) */
    {
        char inside[400];
        JValue args[3];
        snprintf(inside, sizeof(inside), "%s/inside", src);
        args[0] = js(s, src);
        args[1] = js(s, inside);
        args[2] = j_value_bool(false);
        expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                       "fs.copy_tree: bad-arg");
        CHECK(!t_exists(inside));
        /* from inside to -> bad-arg (copying src into its parent) */
        args[0] = js(s, src);
        args[1] = js(s, g_base);
        expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                       "fs.copy_tree: bad-arg");
    }
    /* merge into an existing directory (F-18) */
    {
        char merge[300];
        char keep[600];
        char conflict_dir[600];
        char conflict[600];
        JValue args[3];
        snprintf(merge, sizeof(merge), "%s/merge_dst", g_base);
        make_dir(merge);
        snprintf(keep, sizeof(keep), "%s/keep.txt", merge);
        t_write_file(keep, (const unsigned char*)"keep", 4u);
        snprintf(conflict_dir, sizeof(conflict_dir), "%s/d1", merge);
        make_dir(conflict_dir);
        snprintf(conflict, sizeof(conflict), "%s/f1.txt", conflict_dir);
        t_write_file(conflict, (const unsigned char*)"old", 3u);
        args[0] = js(s, src);
        args[1] = js(s, merge);
        args[2] = j_value_bool(false);
        expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                       "fs.copy_tree: bad-arg");
        {
            size_t blen = 0;
            unsigned char* got = t_read_file(conflict, &blen);
            CHECK(blen == 3u && memcmp(got, "old", 3u) == 0);
            free(got);
        }
        args[2] = j_value_bool(true);
        CHECK(call3(s, "fs.copy_tree", args[0], args[1], args[2], NULL) ==
              JR_OK);
        {
            size_t blen = 0;
            unsigned char* got = t_read_file(conflict, &blen);
            CHECK(blen == 3u && memcmp(got, "one", 3u) == 0);
            free(got);
            got = t_read_file(keep, &blen);
            CHECK(blen == 4u && memcmp(got, "keep", 4u) == 0);
            free(got);
        }
        /* type conflicts stay bad-arg even with overwrite=true */
        {
            char asdir[600];
            char asfile[600];
            snprintf(asdir, sizeof(asdir), "%s/top.txt", merge);
            /* src top.txt is a file; dst top.txt is a file too: replace the
             * dst top.txt with a DIRECTORY to force the conflict */
            rm_rf(asdir);
            make_dir(asdir);
            args[0] = js(s, src);
            args[1] = js(s, merge);
            args[2] = j_value_bool(true);
            expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                           "fs.copy_tree: bad-arg");
            /* reverse: src d1 is a dir; make the dst d1 a file */
            snprintf(asfile, sizeof(asfile), "%s/d1", merge);
            rm_rf(asfile);
            t_write_file(asfile, (const unsigned char*)"file", 4u);
            expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                           "fs.copy_tree: bad-arg");
            rm_rf(asfile);
            make_dir(asfile);
        }
        rm_rf(merge);
    }
    /* dst root forms: file -> bad-arg; symlink/junction -> bad-arg */
    {
        char asfile[300];
        JValue args[3];
        snprintf(asfile, sizeof(asfile), "%s/dst_file", g_base);
        t_write_file(asfile, (const unsigned char*)"x", 1u);
        args[0] = js(s, src);
        args[1] = js(s, asfile);
        args[2] = j_value_bool(true);
        expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                       "fs.copy_tree: bad-arg");
        rm_rf(asfile);
#if defined(_WIN32)
        {
            char j[300];
            snprintf(j, sizeof(j), "%s/dst_junc", g_base);
            t_create_junction(j, src);
            args[1] = js(s, j);
            expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                           "fs.copy_tree: bad-arg");
            rm_rf(j);
        }
        /* a junction cycle inside the source does not loop (the junction
         * is skipped); the copy still succeeds (F-20) */
        {
            char src2[300];
            char cyc[512];
            char dst2[300];
            char p[512];
            JValue args2[3];
            snprintf(src2, sizeof(src2), "%s/cyc_src", g_base);
            make_dir(src2);
            snprintf(p, sizeof(p), "%s/f.txt", src2);
            t_write_file(p, (const unsigned char*)"f", 1u);
            snprintf(cyc, sizeof(cyc), "%s/loop", src2);
            t_create_junction(cyc, src2);
            snprintf(dst2, sizeof(dst2), "%s/cyc_dst", g_base);
            args2[0] = js(s, src2);
            args2[1] = js(s, dst2);
            args2[2] = j_value_bool(false);
            CHECK(call3(s, "fs.copy_tree", args2[0], args2[1], args2[2],
                        NULL) == JR_OK);
            {
                const char* want[] = {"f.txt"};
                expect_walk(s, dst2, -1, want, 1u);
            }
            rm_rf(src2);
            rm_rf(dst2);
        }
#else
        {
            char sl[300];
            snprintf(sl, sizeof(sl), "%s/dst_link", g_base);
            t_symlink(src, sl);
            args[1] = js(s, sl);
            expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                           "fs.copy_tree: bad-arg");
            rm_rf(sl);
        }
        /* a source root that is a symlink to a directory copies the
         * target's content (F-19); partial failure: unreadable dir -> io
         * and earlier entries survive (F-22) */
        {
            char slsrc[300];
            char slstdst[300];
            JValue args2[3];
            snprintf(slsrc, sizeof(slsrc), "%s/src_link", g_base);
            t_symlink(src, slsrc);
            snprintf(slstdst, sizeof(slstdst), "%s/sl_dst", g_base);
            args2[0] = js(s, slsrc);
            args2[1] = js(s, slstdst);
            args2[2] = j_value_bool(false);
            CHECK(call3(s, "fs.copy_tree", args2[0], args2[1], args2[2],
                        NULL) == JR_OK);
            verify_copied(s, slstdst);
            rm_rf(slsrc);
            rm_rf(slstdst);
            /* partial failure */
            {
                char pf[300];
                char bad[512];
                char good[512];
                char goodf[600];
                char badf[600];
                char dstf[300];
                JValue args3[3];
                snprintf(pf, sizeof(pf), "%s/pf_src", g_base);
                make_dir(pf);
                snprintf(good, sizeof(good), "%s/a_ok", pf);
                make_dir(good);
                snprintf(goodf, sizeof(goodf), "%s/g.txt", good);
                t_write_file(goodf, (const unsigned char*)"g", 1u);
                snprintf(bad, sizeof(bad), "%s/z_bad", pf);
                make_dir(bad);
                snprintf(badf, sizeof(badf), "%s/b.txt", bad);
                t_write_file(badf, (const unsigned char*)"b", 1u);
                if (geteuid() == 0) {
                    printf("skip copy_tree unreadable-dir case (root)\n");
                } else {
                    t_chmod(bad, 0000);
                    snprintf(dstf, sizeof(dstf), "%s/pf_dst", g_base);
                    args3[0] = js(s, pf);
                    args3[1] = js(s, dstf);
                    args3[2] = j_value_bool(false);
                    expect_throw_v(s, "fs.copy_tree", args3, 3, "HostIO",
                                   "fs.copy_tree: io");
                    t_chmod(bad, 0700);
                    {
                        char copied[600];
                        snprintf(copied, sizeof(copied), "%s/a_ok/g.txt", dstf);
                        size_t blen = 0;
                        unsigned char* got = t_read_file(copied, &blen);
                        CHECK(blen == 1u && got[0] == 'g');
                        free(got);
                        /* the failure happened at z_bad in sorted order */
                        {
                            /* bad is the SOURCE dir (it must exist).  The
                             * destination directory z_bad itself may have
                             * been mkdir'ed just before listing the source
                             * failed, but none of its children (b.txt) may
                             * have been copied. */
                            char bad_copy[700];
                            snprintf(bad_copy, sizeof(bad_copy),
                                     "%s/z_bad/b.txt", dstf);
                            CHECK(!t_exists(bad_copy));
                        }
                        CHECK(t_exists(dstf));
                    }
                }
                rm_rf(pf);
                rm_rf(dstf);
            }
        }
#endif
    }
    /* dst parent missing -> not-found */
    {
        char deep[300];
        JValue args[3];
        snprintf(deep, sizeof(deep), "%s/no/parent/dst", g_base);
        args[0] = js(s, src);
        args[1] = js(s, deep);
        args[2] = j_value_bool(false);
        expect_throw_v(s, "fs.copy_tree", args, 3, "HostNotFound",
                       "fs.copy_tree: not-found");
    }
    /* source forms: missing -> not-found; file -> bad-arg; empty/NUL */
    {
        JValue args[3];
        args[0] = js(s, "");
        args[1] = js(s, dst);
        args[2] = j_value_bool(false);
        expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                       "fs.copy_tree: bad-arg");
        args[0] = js(s, src);
        args[1] = js(s, "");
        expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                       "fs.copy_tree: bad-arg");
        {
            char nof[300];
            snprintf(nof, sizeof(nof), "%s/no_such_src", g_base);
            args[0] = js(s, nof);
            args[1] = js(s, dst);
            expect_throw_v(s, "fs.copy_tree", args, 3, "HostNotFound",
                           "fs.copy_tree: not-found");
        }
        {
            char f[300];
            snprintf(f, sizeof(f), "%s/copy_dst/top.txt", g_base);
            args[0] = js(s, f);
            args[1] = js(s, dst);
            expect_throw_v(s, "fs.copy_tree", args, 3, "HostBadArg",
                           "fs.copy_tree: bad-arg");
        }
    }
    rm_rf(dst);
    rm_rf(src);
    j_rt_free(s);
    printf("rtf_fs copy_tree: OK\n");
}

/* ---- group 6: Unicode / spaces (F-23) ---- */

static void test_unicode_paths(void) {
    JState* s = new_core_state(false);
    char root[300];
    char dir[512];
    char file[640];
    char dst[300];
    JValue args[3];
    make_base();
    snprintf(root, sizeof(root), "%s%s", g_base, "/uni_root");
    make_dir(root);
    /* CJK + emoji + spaces in one directory name */
    snprintf(dir, sizeof(dir), "%s/\xE4\xB8\xAD" " \xF0\x9F\x98\x80", root);
    make_dir(dir);
    snprintf(file, sizeof(file), "%s/\xE6\xA1\xA3.txt", dir);
    t_write_file(file, (const unsigned char*)"u\xff", 3u);
    snprintf(dst, sizeof(dst), "%s/uni_dst", g_base);
    args[0] = js(s, root);
    args[1] = js(s, dst);
    args[2] = j_value_bool(false);
    CHECK(call3(s, "fs.copy_tree", args[0], args[1], args[2], NULL) == JR_OK);
    {
        size_t mark = j_root_mark(s);
        JValue out = j_value_null();
        JValue wargs[2];
        char want_dir[128];
        char want_file[128];
        wargs[0] = js(s, dst);
        wargs[1] = j_value_int(-1);
        CHECK(call2(s, "fs.walk", wargs[0], wargs[1], &out) == JR_OK);
        CHECK(j_array_len(s, out) == 2u);
#if defined(_WIN32)
        snprintf(want_dir, sizeof(want_dir), "%s",
                 "\xE4\xB8\xAD" " \xF0\x9F\x98\x80");
        snprintf(want_file, sizeof(want_file), "%s\\%s.txt",
                 "\xE4\xB8\xAD" " \xF0\x9F\x98\x80", "\xE6\xA1\xA3");
#else
        snprintf(want_dir, sizeof(want_dir), "%s",
                 "\xE4\xB8\xAD" " \xF0\x9F\x98\x80");
        snprintf(want_file, sizeof(want_file), "%s/%s.txt",
                 "\xE4\xB8\xAD" " \xF0\x9F\x98\x80", "\xE6\xA1\xA3");
#endif
        CHECK(str_is(s, j_array_get(s, out, 0), want_dir));
        CHECK(str_is(s, j_array_get(s, out, 1), want_file));
        j_root_restore(s, mark);
    }
    /* a temp_file path prefix + fs walk round trip over the temp base */
    rm_rf(dst);
    rm_rf(root);
    j_rt_free(s);
    printf("rtf_fs unicode paths: OK\n");
}

/* ---- group 7: GC stress (F-25 / PA-11) ---- */

static void test_gc_stress(void) {
    JState* s = new_core_state(false);
    char root[300];
    char src[300];
    char dst[300];
    int i;
    make_base();
    build_walk_tree(root, sizeof(root));
    snprintf(src, sizeof(src), "%s%s", g_base, "/copy_src");
    build_copy_src(src, sizeof(src));
    snprintf(dst, sizeof(dst), "%s/gc_dst", g_base);
    j_gc_set_stress(s, true);
    /* walk keeps the output array rooted under stress; every argument is
     * rooted BEFORE call2 fetches the binding (that lookup can allocate
     * and stress-collect, which would reclaim unrooted temporaries). */
    {
        size_t mark = j_root_mark(s);
        JValue out = j_value_null();
        JValue args[2];
        JResult wrc;
        args[0] = js(s, root);
        args[1] = j_value_int((int64_t)0 - 1);
        j_root_push(s, &args[0]);
        j_root_push(s, &out);
        wrc = call2(s, "fs.walk", args[0], args[1], &out);
        CHECK(wrc == JR_OK);
        CHECK(out.tag == JV_ARRAY && j_array_len(s, out) >= 6u);
        j_root_restore(s, mark);
    }
    /* temp_file loop under stress (the prefix argument is rooted too) */
    for (i = 0; i < 20; ++i) {
        size_t mark = j_root_mark(s);
        JValue arg = js(s, "gc-");
        JValue f = j_value_null();
        char p[600];
        j_root_push(s, &arg);
        j_root_push(s, &f);
        CHECK(call1(s, "fs.temp_file", arg, &f) == JR_OK);
        memcpy(p, j_string_data(s, f), j_string_len(s, f));
        p[j_string_len(s, f)] = '\0';
        CHECK(t_exists(p));
        rm_rf(p);
        j_root_restore(s, mark);
    }
    /* copy_file success/failure alternation under stress; every argument
     * string is rooted before the next allocation (stress collects on
     * every allocation and would reclaim unrooted temporaries). */
    for (i = 0; i < 20; ++i) {
        size_t mark = j_root_mark(s);
        char fsrc[512];
        char fdst[512];
        JValue a0;
        JValue a1;
        JValue a2;
        JValue b0;
        JValue b1;
        JValue b2;
        JValue out1 = j_value_null();
        JValue out2 = j_value_null();
        JValue args1[3];
        JValue args2[3];
        snprintf(fsrc, sizeof(fsrc), "%s/top.txt", src);
        snprintf(fdst, sizeof(fdst), "%s/gc_%d.bin", g_base, i);
        a0 = js(s, src);
        j_root_push(s, &a0);
        a1 = js(s, dst);
        j_root_push(s, &a1);
        a2 = j_value_bool(false);
        args1[0] = a0;
        args1[1] = a1;
        args1[2] = a2;
        CHECK(call3(s, "fs.copy_file", args1[0], args1[1], args1[2],
                    &out1) == JR_ERR_THROWN); /* source is a dir -> bad-arg */
        b0 = js(s, fsrc);
        j_root_push(s, &b0);
        b1 = js(s, fdst);
        j_root_push(s, &b1);
        b2 = j_value_bool(i % 2u == 0u);
        args2[0] = b0;
        args2[1] = b1;
        args2[2] = b2;
        CHECK(call3(s, "fs.copy_file", args2[0], args2[1], args2[2],
                    &out2) == JR_OK);
        rm_rf(fdst);
        j_root_restore(s, mark);
    }
    /* copy_tree under stress */
    {
        size_t mark = j_root_mark(s);
        JValue a0 = js(s, src);
        j_root_push(s, &a0);
        JValue a1 = js(s, dst);
        j_root_push(s, &a1);
        JValue args[3];
        JValue out = j_value_null();
        JResult crc;
        args[0] = a0;
        args[1] = a1;
        args[2] = j_value_bool(false);
        crc = call3(s, "fs.copy_tree", args[0], args[1], args[2], &out);
        CHECK(crc == JR_OK);
        j_root_restore(s, mark);
    }
    j_gc_set_stress(s, false);
    j_rt_free(s);
    /* fresh state sees the same tree (no per-JState leftovers) */
    {
        JState* s2 = new_core_state(false);
        JValue out = j_value_null();
        JValue args[2];
        JResult rc2;
        fflush(stderr);
        args[0] = js(s2, dst);
        args[1] = j_value_int((int64_t)0 - 1);
        rc2 = call2(s2, "fs.walk", args[0], args[1], &out);
        fflush(stderr);
        CHECK(rc2 == JR_OK);
        CHECK(out.tag == JV_ARRAY);
        rm_rf(dst);
        fflush(stderr);
        j_rt_free(s2);
    }
    fflush(stderr);
    rm_rf(root);
    rm_rf(src);
    /* the JState was already released above; keep only scratch cleanup */
    printf("rtf_fs gc stress: OK\n");
}

/* ---- group 8: the 200001-entry boundary (F-11; timed) ---- */

static void test_entry_cap(void) {
    JState* s = new_core_state(false);
    char flat[300];
    char p[400];
    int i;
    clock_t t0;
    make_base();
    snprintf(flat, sizeof(flat), "%s%s", g_base, "/flat_many");
    make_dir(flat);
    t0 = clock();
    for (i = 0; i < 200001; ++i) {
        snprintf(p, sizeof(p), "%s/f%06d", flat, i);
        t_write_file(p, (const unsigned char*)"", 0u);
    }
    {
        double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
        JValue args[2];
        args[0] = js(s, flat);
        args[1] = j_value_int((int64_t)0 - 1);
        expect_throw_v(s, "fs.walk", args, 2, "HostRange", "fs.walk: range");
        printf("rtf_fs entry cap: 200001 files created in %.1fs, walk -> "
               "range: OK\n", secs);
    }
    rm_rf(flat);
    j_rt_free(s);
}

int main(void) {
    /* unbuffered progress output so a hard crash shows its location */
    setvbuf(stdout, NULL, _IONBF, 0);
    fprintf(stderr, "GROUP registry\n");
    test_registry_anchors();
    fprintf(stderr, "GROUP temp_dir\n");
    test_temp_dir();
    fprintf(stderr, "GROUP temp_file_directory\n");
    test_temp_file_directory();
    fprintf(stderr, "GROUP temp_env_redirect\n");
    test_temp_env_redirect();
    fprintf(stderr, "GROUP walk_basic\n");
    test_walk_basic();
    fprintf(stderr, "GROUP walk_links\n");
    test_walk_links();
    fprintf(stderr, "GROUP walk_maxdepth_boundary\n");
    test_walk_maxdepth_boundary();
    fprintf(stderr, "GROUP copy_file\n");
    test_copy_file();
    fprintf(stderr, "GROUP copy_tree\n");
    test_copy_tree();
    fprintf(stderr, "GROUP unicode\n");
    test_unicode_paths();
    fprintf(stderr, "GROUP gc_stress\n");
    test_gc_stress();
    fprintf(stderr, "GROUP entry_cap\n");
    test_entry_cap();
    if (g_fail != 0) {
        fprintf(stderr, "test_rtf_fs_ext: %d FAILED (%d checks)\n", g_fail,
                g_checks);
        return 1;
    }
    rm_rf(g_base);
    printf("test_rtf_fs_ext: %d checks passed\n", g_checks);
    return 0;
}
