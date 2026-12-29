/* RN-G native OS/platform port layer.
 *
 * Contract: docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md (frozen round 1).
 *
 * This is the only runtime source file that includes OS headers or uses
 * platform-specific conditional compilation. Textual OS keys (paths and
 * environment-variable names) are explicit-length UTF-8 byte sequences, never
 * C strings: POSIX builds materialize NUL-terminated copies internally, and
 * Windows builds convert the validated UTF-8 key to UTF-16 with CP_UTF8 (never
 * the ANSI code page). OS-produced text is converted back to UTF-8 and
 * validated.
 *
 * The jpl_* port functions never touch the GC. The public wrappers validate
 * keys, map errors and build JString/JArray results (rooting multi-allocation
 * construction with j_root_push). */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "runtime_internal.h"
#include "platform.h"

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if JPL_PLATFORM_FAMILY == JPL_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#include <wchar.h>
#include <io.h>
#include <fcntl.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#endif

/* ---- Shared helpers: strict UTF-8 validation and textual-key validation ---- */

static bool jpl_utf8_is_continuation(unsigned char c) {
    return (c & 0xC0u) == 0x80u;
}

/* Strict RFC 3629 UTF-8 validation: the same frozen rules as j_string_new
 * (no overlong forms, no surrogates, no code points above U+10FFFF, no
 * truncated or stray continuation bytes). Duplicated here because string.c is
 * frozen and its validator is file-static. */
static bool jpl_utf8_valid(const char* bytes, size_t len) {
    const unsigned char* p = (const unsigned char*)bytes;
    size_t i = 0;
    while (i < len) {
        unsigned char c = p[i];
        if (c <= 0x7Fu) {
            ++i;
            continue;
        }
        if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1 >= len || !jpl_utf8_is_continuation(p[i + 1])) {
                return false;
            }
            i += 2;
            continue;
        }
        if (c == 0xE0u) {
            if (i + 2 >= len || p[i + 1] < 0xA0u || p[i + 1] > 0xBFu ||
                !jpl_utf8_is_continuation(p[i + 2])) {
                return false;
            }
            i += 3;
            continue;
        }
        if ((c >= 0xE1u && c <= 0xECu) || c == 0xEEu || c == 0xEFu) {
            if (i + 2 >= len || !jpl_utf8_is_continuation(p[i + 1]) ||
                !jpl_utf8_is_continuation(p[i + 2])) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c == 0xEDu) {
            if (i + 2 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x9Fu ||
                !jpl_utf8_is_continuation(p[i + 2])) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c == 0xF0u) {
            if (i + 3 >= len || p[i + 1] < 0x90u || p[i + 1] > 0xBFu ||
                !jpl_utf8_is_continuation(p[i + 2]) ||
                !jpl_utf8_is_continuation(p[i + 3])) {
                return false;
            }
            i += 4;
            continue;
        }
        if (c >= 0xF1u && c <= 0xF3u) {
            if (i + 3 >= len || !jpl_utf8_is_continuation(p[i + 1]) ||
                !jpl_utf8_is_continuation(p[i + 2]) ||
                !jpl_utf8_is_continuation(p[i + 3])) {
                return false;
            }
            i += 4;
            continue;
        }
        if (c == 0xF4u) {
            if (i + 3 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x8Fu ||
                !jpl_utf8_is_continuation(p[i + 2]) ||
                !jpl_utf8_is_continuation(p[i + 3])) {
                return false;
            }
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

/* Textual OS key validation (contract section 3.1). An env name additionally
 * must not contain '='. A NULL pointer is never dereferenced: a zero length is
 * rejected first, and a NULL pointer with non-zero length is simply not a
 * valid byte sequence (JR_ERR_BAD_ARG). */
static bool jpl_text_key_valid(const char* bytes, size_t len, bool is_env_name) {
    if (len == 0 || len > J_PLATFORM_MAX_TEXT_BYTES) {
        return false;
    }
    if (bytes == NULL) {
        return false;
    }
    if (memchr(bytes, '\0', len) != NULL) {
        return false;
    }
    if (is_env_name && memchr(bytes, '=', len) != NULL) {
        return false;
    }
    return jpl_utf8_valid(bytes, len);
}

/* ---- Default stdout/stderr sinks and flushes (frozen names) ---- */

static JResult jpl_default_write_stdout(void* ctx, const char* bytes, size_t len) {
    (void)ctx;
    if (len == 0) {
        return JR_OK;
    }
    return fwrite(bytes, 1, len, stdout) == len ? JR_OK : JR_ERR_IO;
}

static JResult jpl_default_write_stderr(void* ctx, const char* bytes, size_t len) {
    (void)ctx;
    if (len == 0) {
        return JR_OK;
    }
    return fwrite(bytes, 1, len, stderr) == len ? JR_OK : JR_ERR_IO;
}

static JResult jpl_default_flush_stdout(void) {
    return fflush(stdout) == 0 ? JR_OK : JR_ERR_IO;
}

static JResult jpl_default_flush_stderr(void) {
    return fflush(stderr) == 0 ? JR_OK : JR_ERR_IO;
}

/* ======================================================================== */
/* Windows family: Win32 wide-character APIs (UTF-8 <-> UTF-16, CP_UTF8)     */
/* ======================================================================== */

#if JPL_PLATFORM_FAMILY == JPL_PLATFORM_WINDOWS

int jpl_platform(void) {
    return JPL_PLATFORM_FAMILY;
}

/* Convert a validated UTF-8 key of explicit length to a NUL-terminated wide
 * string. Input-side conversion failure is structurally unreachable for a
 * validated key and is therefore a defensive abort (contract section 3.2). */
static wchar_t* jpl_win_utf8_to_wide(const char* bytes, size_t len) {
    int wlen;
    int got;
    wchar_t* wide;
    if (len > (size_t)INT_MAX) {
        abort();
    }
    wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, (int)len,
                               NULL, 0);
    if (wlen <= 0) {
        abort();
    }
    wide = (wchar_t*)malloc(((size_t)wlen + 1) * sizeof(wchar_t));
    if (wide == NULL) {
        j_rt_oom();
    }
    got = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, (int)len,
                              wide, wlen);
    if (got != wlen) {
        abort();
    }
    wide[wlen] = L'\0';
    return wide;
}

/* Convert wlen wide characters to a NUL-terminated UTF-8 malloc buffer. The
 * caller owns the result. On JR_ERR_INVALID_UTF8 (unpaired surrogate or other
 * non-translatable UTF-16) NULL is returned; OOM aborts. */
static JResult jpl_win_wide_to_utf8(const wchar_t* wide, int wlen,
                                    char** out_bytes) {
    int blen;
    int got;
    char* bytes;
    if (wlen == 0) {
        bytes = (char*)malloc(1);
        if (bytes == NULL) {
            j_rt_oom();
        }
        bytes[0] = '\0';
        *out_bytes = bytes;
        return JR_OK;
    }
    blen = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, wlen,
                               NULL, 0, NULL, NULL);
    if (blen <= 0) {
        return JR_ERR_INVALID_UTF8;
    }
    bytes = (char*)malloc((size_t)blen + 1);
    if (bytes == NULL) {
        j_rt_oom();
    }
    got = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, wlen,
                              bytes, blen, NULL, NULL);
    if (got != blen) {
        free(bytes);
        return JR_ERR_INVALID_UTF8;
    }
    bytes[blen] = '\0';
    *out_bytes = bytes;
    return JR_OK;
}

static JResult jpl_win_error(DWORD err) {
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
        return JR_ERR_NOT_FOUND;
    }
    return JR_ERR_IO;
}

/* stat semantics that follow symbolic links and junctions: opening with
 * FILE_FLAG_BACKUP_SEMANTICS (and without FILE_FLAG_OPEN_REPARSE_POINT)
 * resolves the final target and permits directory handles. */
static JResult jpl_win_stat_wide(const wchar_t* wpath, bool* exists,
                                 bool* is_dir) {
    HANDLE h;
    DWORD err;
    BY_HANDLE_FILE_INFORMATION info;

    h = CreateFileW(wpath, FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            *exists = false;
            *is_dir = false;
            return JR_OK;
        }
        return JR_ERR_IO;
    }
    if (!GetFileInformationByHandle(h, &info)) {
        (void)CloseHandle(h);
        return JR_ERR_IO;
    }
    if (!CloseHandle(h)) {
        return JR_ERR_IO;
    }
    *exists = true;
    *is_dir = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return JR_OK;
}

JResult jpl_stat(const char* path, size_t path_len, bool* exists,
                 bool* is_dir) {
    wchar_t* wpath = jpl_win_utf8_to_wide(path, path_len);
    JResult result = jpl_win_stat_wide(wpath, exists, is_dir);
    free(wpath);
    return result;
}

JResult jpl_read_file(const char* path, size_t path_len, size_t max_bytes,
                      char** out_bytes, size_t* out_len) {
    wchar_t* wpath;
    HANDLE h;
    LARGE_INTEGER fsize;
    size_t cap;
    size_t len = 0;
    char* buf;
    JResult result = JR_OK;

    wpath = jpl_win_utf8_to_wide(path, path_len);
    h = CreateFileW(wpath, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        return jpl_win_error(GetLastError());
    }
    if (!GetFileSizeEx(h, &fsize)) {
        (void)CloseHandle(h);
        return JR_ERR_IO;
    }
    if (fsize.QuadPart < 0) {
        (void)CloseHandle(h);
        return JR_ERR_IO;
    }
    if ((uint64_t)fsize.QuadPart > (uint64_t)max_bytes) {
        (void)CloseHandle(h);
        return JR_ERR_RANGE;
    }

    cap = (size_t)fsize.QuadPart;
    if (cap == 0) {
        cap = 1;
    }
    buf = (char*)malloc(cap);
    if (buf == NULL) {
        (void)CloseHandle(h);
        j_rt_oom();
    }

    for (;;) {
        DWORD got = 0;
        if (len == cap) {
            char extra = 0;
            /* The file grew (or reported a stale/zero size). Probe one byte
             * and enforce the final-length limit (TOCTOU, contract 4.2.4). */
            if (!ReadFile(h, &extra, 1, &got, NULL)) {
                result = JR_ERR_IO;
                break;
            }
            if (got == 0) {
                break;
            }
            if (len >= max_bytes) {
                result = JR_ERR_RANGE;
                break;
            }
            {
                size_t new_cap = cap > max_bytes / 2 ? max_bytes : cap * 2;
                char* grown = (char*)realloc(buf, new_cap);
                if (grown == NULL) {
                    (void)CloseHandle(h);
                    free(buf);
                    j_rt_oom();
                }
                buf = grown;
                cap = new_cap;
            }
            buf[len++] = extra;
            continue;
        }
        {
            size_t room = cap - len;
            DWORD want = room > (size_t)0xFFFFFFFFu
                             ? (DWORD)0xFFFFFFFFu
                             : (DWORD)room;
            if (!ReadFile(h, buf + len, want, &got, NULL)) {
                result = JR_ERR_IO;
                break;
            }
            if (got == 0) {
                break;
            }
            len += (size_t)got;
        }
    }

    if (result == JR_OK) {
        if (!CloseHandle(h)) {
            result = JR_ERR_IO;
        }
    } else {
        (void)CloseHandle(h);
    }
    if (result != JR_OK) {
        free(buf);
        return result;
    }
    *out_bytes = buf;
    *out_len = len;
    return JR_OK;
}

JResult jpl_write_file(const char* path, size_t path_len, const char* bytes,
                       size_t len) {
    wchar_t* wpath;
    HANDLE h;
    JResult result = JR_OK;
    size_t off = 0;

    wpath = jpl_win_utf8_to_wide(path, path_len);
    h = CreateFileW(wpath, GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        return jpl_win_error(GetLastError());
    }

    while (off < len) {
        size_t remaining = len - off;
        DWORD chunk = remaining > (size_t)0xFFFFFFFFu
                          ? (DWORD)0xFFFFFFFFu
                          : (DWORD)remaining;
        DWORD wrote = 0;
        if (!WriteFile(h, bytes + off, chunk, &wrote, NULL) || wrote == 0) {
            result = JR_ERR_IO;
            break;
        }
        off += (size_t)wrote;
    }
    /* WriteFile is unbuffered at the Win32 layer (the POSIX side likewise uses
     * raw write(2), with no fsync requirement); CloseHandle flushes the handle
     * and its failure is the close-failure JR_ERR_IO of contract 4.3.5. */
    if (!CloseHandle(h) && result == JR_OK) {
        result = JR_ERR_IO;
    }
    return result;
}

static void jpl_free_names(char** names, size_t count) {
    if (names != NULL) {
        for (size_t i = 0; i < count; ++i) {
            free(names[i]);
        }
        free(names);
    }
}

JResult jpl_list_dir(const char* path, size_t path_len, char*** out_names,
                     size_t* out_count) {
    wchar_t* wpath;
    wchar_t* pattern;
    size_t wl;
    size_t pi;
    bool exists = false;
    bool is_dir = false;
    JResult result;
    HANDLE h;
    WIN32_FIND_DATAW data;
    char** names = NULL;
    size_t count = 0;
    size_t cap = 0;

    wpath = jpl_win_utf8_to_wide(path, path_len);

    /* Align with POSIX ENOTDIR semantics: a missing target and a regular-file
     * target are both JR_ERR_NOT_FOUND. Type-check before enumerating. */
    result = jpl_win_stat_wide(wpath, &exists, &is_dir);
    if (result != JR_OK) {
        free(wpath);
        return result;
    }
    if (!exists || !is_dir) {
        free(wpath);
        return JR_ERR_NOT_FOUND;
    }

    wl = wcslen(wpath);
    pattern = (wchar_t*)malloc((wl + 3) * sizeof(wchar_t));
    if (pattern == NULL) {
        free(wpath);
        j_rt_oom();
    }
    memcpy(pattern, wpath, wl * sizeof(wchar_t));
    pi = wl;
    if (pi == 0 || (pattern[pi - 1] != L'\\' && pattern[pi - 1] != L'/')) {
        pattern[pi++] = L'\\';
    }
    pattern[pi++] = L'*';
    pattern[pi] = L'\0';
    free(wpath);

    h = FindFirstFileW(pattern, &data);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ||
            err == ERROR_DIRECTORY) {
            return JR_ERR_NOT_FOUND;
        }
        return JR_ERR_IO;
    }

    result = JR_OK;
    for (;;) {
        const wchar_t* nm = data.cFileName;
        if (wcscmp(nm, L".") != 0 && wcscmp(nm, L"..") != 0) {
            char* utf8 = NULL;
            JResult conv;
            int nw = (int)wcslen(nm);
            conv = jpl_win_wide_to_utf8(nm, nw, &utf8);
            if (conv != JR_OK) {
                result = conv;
                break;
            }
            if (count == cap) {
                size_t new_cap = cap == 0 ? 8 : cap * 2;
                char** grown =
                    (char**)realloc(names, new_cap * sizeof(char*));
                if (grown == NULL) {
                    free(utf8);
                    (void)FindClose(h);
                    jpl_free_names(names, count);
                    j_rt_oom();
                }
                names = grown;
                cap = new_cap;
            }
            names[count++] = utf8;
        }
        if (!FindNextFileW(h, &data)) {
            DWORD err = GetLastError();
            if (err != ERROR_NO_MORE_FILES) {
                result = JR_ERR_IO;
            }
            break;
        }
    }
    if (!FindClose(h) && result == JR_OK) {
        result = JR_ERR_IO;
    }
    if (result != JR_OK) {
        jpl_free_names(names, count);
        return result;
    }
    *out_names = names;
    *out_count = count;
    return JR_OK;
}

JResult jpl_env_get(const char* name, size_t name_len, char** out_value) {
    wchar_t* wname;
    DWORD need;
    DWORD err;
    wchar_t* wval;
    DWORD got;
    char* utf8 = NULL;
    JResult result;

    wname = jpl_win_utf8_to_wide(name, name_len);

    SetLastError(ERROR_SUCCESS);
    need = GetEnvironmentVariableW(wname, NULL, 0);
    err = GetLastError();
    if (need == 0) {
        free(wname);
        if (err == ERROR_ENVVAR_NOT_FOUND) {
            *out_value = NULL;
            return JR_OK;
        }
        if (err == ERROR_SUCCESS) {
            /* Found but empty (distinct from missing). */
            char* empty = (char*)malloc(1);
            if (empty == NULL) {
                j_rt_oom();
            }
            empty[0] = '\0';
            *out_value = empty;
            return JR_OK;
        }
        return JR_ERR_IO;
    }

    wval = (wchar_t*)malloc((size_t)need * sizeof(wchar_t));
    if (wval == NULL) {
        free(wname);
        j_rt_oom();
    }
    SetLastError(ERROR_SUCCESS);
    got = GetEnvironmentVariableW(wname, wval, need);
    err = GetLastError();
    free(wname);
    if (got == 0) {
        free(wval);
        if (err == ERROR_ENVVAR_NOT_FOUND) {
            *out_value = NULL;
            return JR_OK;
        }
        if (err == ERROR_SUCCESS) {
            char* empty = (char*)malloc(1);
            if (empty == NULL) {
                j_rt_oom();
            }
            empty[0] = '\0';
            *out_value = empty;
            return JR_OK;
        }
        return JR_ERR_IO;
    }
    if (got >= need) {
        free(wval);
        return JR_ERR_IO;
    }
    result = jpl_win_wide_to_utf8(wval, (int)got, &utf8);
    free(wval);
    if (result != JR_OK) {
        return result;
    }
    *out_value = utf8;
    return JR_OK;
}

uint64_t jpl_monotonic_ms(void) {
    return (uint64_t)GetTickCount64();
}

/* Microsecond monotonic clock for GC / VM profiling (Phase 0).  Win32
 * GetTickCount64 is millisecond-resolution, so this uses the performance
 * counter.  Split seconds/remainder so the microsecond result cannot
 * overflow for realistic uptimes. */
uint64_t jpl_monotonic_us(void) {
    LARGE_INTEGER freq;
    LARGE_INTEGER counter;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0 ||
        !QueryPerformanceCounter(&counter) || counter.QuadPart < 0) {
        return (uint64_t)GetTickCount64() * 1000u;
    }
    {
        uint64_t f = (uint64_t)freq.QuadPart;
        uint64_t c = (uint64_t)counter.QuadPart;
        return (c / f) * 1000000u + (c % f) * 1000000u / f;
    }
}

int64_t jpl_unix_ms(void) {
    FILETIME ft;
    uint64_t ticks;
    /* FILETIME: 100 ns intervals since 1601-01-01 UTC. */
    GetSystemTimeAsFileTime(&ft);
    ticks = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    return (int64_t)(ticks - 116444736000000000ULL) / 10000;
}

/* ======================================================================== */
/* POSIX family: byte-transparent POSIX calls on NUL-terminated copies       */
/* ======================================================================== */

#else

int jpl_platform(void) {
    return JPL_PLATFORM_FAMILY;
}

/* The public key is explicit-length and may not be NUL-terminated; POSIX
 * calls require C strings, so copy the validated bytes into a temporary
 * NUL-terminated malloc buffer (validated keys contain no embedded NUL). */
static char* jpl_posix_cstr(const char* bytes, size_t len) {
    char* out;
    if (len == SIZE_MAX) {
        j_rt_oom();
    }
    out = (char*)malloc(len + 1);
    if (out == NULL) {
        j_rt_oom();
    }
    if (len > 0) {
        memcpy(out, bytes, len);
    }
    out[len] = '\0';
    return out;
}

static JResult jpl_errno_result(int e) {
    if (e == ENOENT || e == ENOTDIR) {
        return JR_ERR_NOT_FOUND;
    }
    return JR_ERR_IO;
}

static void jpl_free_names(char** names, size_t count) {
    if (names != NULL) {
        for (size_t i = 0; i < count; ++i) {
            free(names[i]);
        }
        free(names);
    }
}

JResult jpl_read_file(const char* path, size_t path_len, size_t max_bytes,
                      char** out_bytes, size_t* out_len) {
    char* cpath;
    int fd;
    struct stat st;
    size_t cap;
    size_t len = 0;
    char* buf;
    JResult result = JR_OK;

    cpath = jpl_posix_cstr(path, path_len);
    do {
        fd = open(cpath, O_RDONLY);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        int e = errno;
        free(cpath);
        return jpl_errno_result(e);
    }
    free(cpath);

    if (fstat(fd, &st) != 0) {
        (void)close(fd);
        return JR_ERR_IO;
    }
    if (S_ISDIR(st.st_mode)) {
        /* Reading a directory is JR_ERR_IO on both families (contract 2.3). */
        (void)close(fd);
        return JR_ERR_IO;
    }
    if (st.st_size < 0) {
        (void)close(fd);
        return JR_ERR_IO;
    }
    if ((uint64_t)st.st_size > (uint64_t)max_bytes) {
        (void)close(fd);
        return JR_ERR_RANGE;
    }

    cap = (size_t)st.st_size;
    if (cap == 0) {
        cap = 1;
    }
    buf = (char*)malloc(cap);
    if (buf == NULL) {
        (void)close(fd);
        j_rt_oom();
    }

    for (;;) {
        ssize_t n;
        if (len == cap) {
            char extra = 0;
            /* File grew or reported a stale/zero size: probe and enforce the
             * final-length limit (TOCTOU, contract 4.2.4). */
            n = read(fd, &extra, 1);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                result = JR_ERR_IO;
                break;
            }
            if (n == 0) {
                break;
            }
            if (len >= max_bytes) {
                result = JR_ERR_RANGE;
                break;
            }
            {
                size_t new_cap = cap > max_bytes / 2 ? max_bytes : cap * 2;
                char* grown = (char*)realloc(buf, new_cap);
                if (grown == NULL) {
                    (void)close(fd);
                    free(buf);
                    j_rt_oom();
                }
                buf = grown;
                cap = new_cap;
            }
            buf[len++] = extra;
            continue;
        }
        {
            size_t room = cap - len;
            size_t want = room > (size_t)0x7FFFFFFF
                              ? (size_t)0x7FFFFFFF
                              : room;
            n = read(fd, buf + len, want);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                result = JR_ERR_IO;
                break;
            }
            if (n == 0) {
                break;
            }
            len += (size_t)n;
        }
    }

    if (result == JR_OK) {
        if (close(fd) != 0) {
            result = JR_ERR_IO;
        }
    } else {
        (void)close(fd);
    }
    if (result != JR_OK) {
        free(buf);
        return result;
    }
    *out_bytes = buf;
    *out_len = len;
    return JR_OK;
}

JResult jpl_write_file(const char* path, size_t path_len, const char* bytes,
                       size_t len) {
    char* cpath;
    int fd;
    JResult result = JR_OK;
    size_t off = 0;

    cpath = jpl_posix_cstr(path, path_len);
    do {
        fd = open(cpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        int e = errno;
        free(cpath);
        return jpl_errno_result(e);
    }
    free(cpath);

    while (off < len) {
        size_t remaining = len - off;
        ssize_t n;
        if (remaining > (size_t)0x7FFFFFFF) {
            remaining = (size_t)0x7FFFFFFF;
        }
        n = write(fd, bytes + off, remaining);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            result = JR_ERR_IO;
            break;
        }
        if (n == 0) {
            result = JR_ERR_IO;
            break;
        }
        off += (size_t)n;
    }
    if (close(fd) != 0 && result == JR_OK) {
        result = JR_ERR_IO;
    }
    return result;
}

JResult jpl_stat(const char* path, size_t path_len, bool* exists,
                 bool* is_dir) {
    char* cpath = jpl_posix_cstr(path, path_len);
    struct stat st;
    int rc = stat(cpath, &st);
    int e = errno;
    free(cpath);
    if (rc == 0) {
        *exists = true;
        *is_dir = S_ISDIR(st.st_mode);
        return JR_OK;
    }
    if (e == ENOENT || e == ENOTDIR) {
        *exists = false;
        *is_dir = false;
        return JR_OK;
    }
    return JR_ERR_IO;
}

JResult jpl_list_dir(const char* path, size_t path_len, char*** out_names,
                     size_t* out_count) {
    char* cpath = jpl_posix_cstr(path, path_len);
    DIR* dir = opendir(cpath);
    char** names = NULL;
    size_t count = 0;
    size_t cap = 0;
    JResult result = JR_OK;

    if (dir == NULL) {
        int e = errno;
        free(cpath);
        if (e == ENOENT || e == ENOTDIR) {
            return JR_ERR_NOT_FOUND;
        }
        return JR_ERR_IO;
    }
    free(cpath);

    for (;;) {
        struct dirent* ent;
        const char* nm;
        size_t nlen;
        errno = 0;
        ent = readdir(dir);
        if (ent == NULL) {
            if (errno != 0) {
                result = JR_ERR_IO;
            }
            break;
        }
        nm = ent->d_name;
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) {
            continue;
        }
        nlen = strlen(nm);
        if (!jpl_utf8_valid(nm, nlen)) {
            result = JR_ERR_INVALID_UTF8;
            break;
        }
        if (count == cap) {
            size_t new_cap = cap == 0 ? 8 : cap * 2;
            char** grown = (char**)realloc(names, new_cap * sizeof(char*));
            if (grown == NULL) {
                (void)closedir(dir);
                jpl_free_names(names, count);
                j_rt_oom();
            }
            names = grown;
            cap = new_cap;
        }
        names[count] = (char*)malloc(nlen + 1);
        if (names[count] == NULL) {
            (void)closedir(dir);
            jpl_free_names(names, count);
            j_rt_oom();
        }
        memcpy(names[count], nm, nlen + 1);
        count++;
    }
    if (closedir(dir) != 0 && result == JR_OK) {
        result = JR_ERR_IO;
    }
    if (result != JR_OK) {
        jpl_free_names(names, count);
        return result;
    }
    *out_names = names;
    *out_count = count;
    return JR_OK;
}

JResult jpl_env_get(const char* name, size_t name_len, char** out_value) {
    char* cname = jpl_posix_cstr(name, name_len);
    const char* value = getenv(cname);
    char* copy;
    size_t len;
    free(cname);
    if (value == NULL) {
        *out_value = NULL;
        return JR_OK;
    }
    len = strlen(value);
    copy = (char*)malloc(len + 1);
    if (copy == NULL) {
        j_rt_oom();
    }
    memcpy(copy, value, len + 1);
    *out_value = copy;
    return JR_OK;
}

uint64_t jpl_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        abort();
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

uint64_t jpl_monotonic_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        abort();
    }
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)(ts.tv_nsec / 1000L);
}

int64_t jpl_unix_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        abort();
    }
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}

#endif /* JPL_PLATFORM_FAMILY */

/* ======================================================================== */
/* Public wrappers: key validation, error mapping and GC-safe result build   */
/* ======================================================================== */

JResult j_fs_read_string(JState* s, const char* path, size_t path_len,
                         JValue* out) {
    char* bytes = NULL;
    size_t len = 0;
    JValue value;
    JResult result;

    if (s == NULL || out == NULL) {
        abort();
    }
    if (!jpl_text_key_valid(path, path_len, false)) {
        return JR_ERR_BAD_ARG;
    }
    result = jpl_read_file(path, path_len, J_FS_MAX_FILE_BYTES, &bytes, &len);
    if (result != JR_OK) {
        return result;
    }
    if (len > 0 && !jpl_utf8_valid(bytes, len)) {
        free(bytes);
        return JR_ERR_INVALID_UTF8;
    }
    result = j_string_new(s, bytes, len, &value);
    free(bytes);
    if (result != JR_OK) {
        return result;
    }
    *out = value;
    return JR_OK;
}

JResult j_fs_read_bytes(JState* s, const char* path, size_t path_len,
                        JValue* out) {
    char* bytes = NULL;
    size_t len = 0;
    size_t mark;
    size_t i;
    JValue array;
    JResult result;

    if (s == NULL || out == NULL) {
        abort();
    }
    if (!jpl_text_key_valid(path, path_len, false)) {
        return JR_ERR_BAD_ARG;
    }
    result = jpl_read_file(path, path_len, J_FS_MAX_FILE_BYTES, &bytes, &len);
    if (result != JR_OK) {
        return result;
    }
    /* Build a fresh Array[int] with one exact language int per raw byte.
     * Every element is the JV_INT immediate (j_bigint_from_i64 returns
     * immediates for all int64 values), so byte arrays no longer allocate
     * BigInt objects.  No UTF-8 validation: every 0x00..0xFF byte is a
     * legal element.  The growing array is rooted so stress collections
     * during the element pushes cannot reclaim it. */
    mark = j_root_mark(s);
    array = j_array_new(s);
    j_root_push(s, &array);
    for (i = 0; i < len; ++i) {
        JValue item = j_bigint_from_i64(s, (int64_t)(unsigned char)bytes[i]);
        j_array_push(s, array, item);
    }
    j_root_restore(s, mark);
    free(bytes);
    *out = array;
    return JR_OK;
}

JResult j_fs_write_file(JState* s, const char* path, size_t path_len,
                        const char* bytes, size_t len) {
    if (s == NULL) {
        abort();
    }
    if (bytes == NULL && len > 0) {
        abort();
    }
    if (!jpl_text_key_valid(path, path_len, false)) {
        return JR_ERR_BAD_ARG;
    }
    return jpl_write_file(path, path_len, bytes, len);
}

JResult j_fs_exists(JState* s, const char* path, size_t path_len, bool* out) {
    bool exists = false;
    bool is_dir = false;
    JResult result;

    if (s == NULL || out == NULL) {
        abort();
    }
    if (!jpl_text_key_valid(path, path_len, false)) {
        return JR_ERR_BAD_ARG;
    }
    result = jpl_stat(path, path_len, &exists, &is_dir);
    if (result != JR_OK) {
        return result;
    }
    *out = exists;
    return JR_OK;
}

JResult j_fs_is_dir(JState* s, const char* path, size_t path_len, bool* out) {
    bool exists = false;
    bool is_dir = false;
    JResult result;

    if (s == NULL || out == NULL) {
        abort();
    }
    if (!jpl_text_key_valid(path, path_len, false)) {
        return JR_ERR_BAD_ARG;
    }
    result = jpl_stat(path, path_len, &exists, &is_dir);
    if (result != JR_OK) {
        return result;
    }
    *out = is_dir;
    return JR_OK;
}

JResult j_fs_list_dir(JState* s, const char* path, size_t path_len,
                      JValue* out) {
    char** names = NULL;
    size_t count = 0;
    size_t mark;
    JValue array;
    JResult result;

    if (s == NULL || out == NULL) {
        abort();
    }
    if (!jpl_text_key_valid(path, path_len, false)) {
        return JR_ERR_BAD_ARG;
    }
    /* Phase one: enumerate and validate every name with zero GC allocation. */
    result = jpl_list_dir(path, path_len, &names, &count);
    if (result != JR_OK) {
        return result;
    }

    /* Phase two: build the Array[String]; root the growing array across every
     * allocation (stress collection may run inside j_string_new). */
    mark = j_root_mark(s);
    array = j_array_new(s);
    j_root_push(s, &array);
    for (size_t i = 0; i < count; ++i) {
        JValue item;
        result = j_string_new(s, names[i], strlen(names[i]), &item);
        if (result != JR_OK) {
            j_root_restore(s, mark);
            jpl_free_names(names, count);
            return result;
        }
        j_array_push(s, array, item);
    }
    j_root_restore(s, mark);
    jpl_free_names(names, count);
    *out = array;
    return JR_OK;
}

JResult j_io_write_stdout(JState* s, const char* bytes, size_t len) {
    if (s == NULL) {
        abort();
    }
    if (len == 0) {
        return JR_OK;
    }
    if (bytes == NULL) {
        abort();
    }
    if (s->platform.stdout_fn != NULL) {
        return s->platform.stdout_fn(s->platform.stdout_ctx, bytes, len);
    }
    return jpl_default_write_stdout(NULL, bytes, len);
}

JResult j_io_write_stderr(JState* s, const char* bytes, size_t len) {
    if (s == NULL) {
        abort();
    }
    if (len == 0) {
        return JR_OK;
    }
    if (bytes == NULL) {
        abort();
    }
    if (s->platform.stderr_fn != NULL) {
        return s->platform.stderr_fn(s->platform.stderr_ctx, bytes, len);
    }
    return jpl_default_write_stderr(NULL, bytes, len);
}

JResult j_io_flush_stdout(JState* s) {
    if (s == NULL) {
        abort();
    }
    if (s->platform.stdout_fn != NULL) {
        return JR_OK; /* injected sinks are immediate: flush is a no-op */
    }
    return jpl_default_flush_stdout();
}

JResult j_io_flush_stderr(JState* s) {
    if (s == NULL) {
        abort();
    }
    if (s->platform.stderr_fn != NULL) {
        return JR_OK;
    }
    return jpl_default_flush_stderr();
}

void j_io_set_stdout_sink(JState* s, JIoSinkFn fn, void* ctx) {
    if (s == NULL) {
        abort();
    }
    if (fn == NULL) {
        s->platform.stdout_fn = NULL;
        s->platform.stdout_ctx = NULL;
    } else {
        s->platform.stdout_fn = fn;
        s->platform.stdout_ctx = ctx;
    }
}

void j_io_set_stderr_sink(JState* s, JIoSinkFn fn, void* ctx) {
    if (s == NULL) {
        abort();
    }
    if (fn == NULL) {
        s->platform.stderr_fn = NULL;
        s->platform.stderr_ctx = NULL;
    } else {
        s->platform.stderr_fn = fn;
        s->platform.stderr_ctx = ctx;
    }
}

/* ---- Process-global argv registry (process lifetime by design, 8.1) ---- */

static bool g_args_registered = false;
static char** g_args_values = NULL;
static size_t g_args_count = 0;

JResult j_process_set_args(int argc, const char* const* argv) {
    char** copies;
    size_t n;

    if (argc < 0) {
        abort();
    }
    if (g_args_registered) {
        abort(); /* at most once per process (programming error, 8.1) */
    }
    n = (size_t)argc;
    if (n > 0 && argv == NULL) {
        abort();
    }
    /* Validate every entry before allocating anything so that a failed call
     * has zero side effects and does not consume the single registration. */
    for (size_t i = 0; i < n; ++i) {
        size_t len;
        if (argv[i] == NULL) {
            abort();
        }
        len = strlen(argv[i]);
        if (!jpl_utf8_valid(argv[i], len)) {
            return JR_ERR_INVALID_UTF8;
        }
    }
    copies = NULL;
    if (n > 0) {
        copies = (char**)malloc(n * sizeof(char*));
        if (copies == NULL) {
            j_rt_oom();
        }
        for (size_t i = 0; i < n; ++i) {
            size_t len = strlen(argv[i]);
            char* copy = (char*)malloc(len + 1);
            if (copy == NULL) {
                j_rt_oom();
            }
            memcpy(copy, argv[i], len + 1);
            copies[i] = copy;
        }
    }
    g_args_values = copies;
    g_args_count = n;
    g_args_registered = true;
    return JR_OK;
}

JValue j_process_args(JState* s) {
    size_t mark;
    JValue array;

    if (s == NULL) {
        abort();
    }
    mark = j_root_mark(s);
    array = j_array_new(s);
    j_root_push(s, &array);
    for (size_t i = 0; i < g_args_count; ++i) {
        JValue item;
        JResult result =
            j_string_new(s, g_args_values[i], strlen(g_args_values[i]), &item);
        if (result != JR_OK) {
            j_root_restore(s, mark);
            return j_value_null(); /* unreachable: registered args are valid */
        }
        j_array_push(s, array, item);
    }
    j_root_restore(s, mark);
    return array;
}

JResult j_process_env(JState* s, const char* name, size_t name_len,
                      JValue* out) {
    char* value = NULL;
    size_t len;
    JValue str;
    JResult result;

    if (s == NULL || out == NULL) {
        abort();
    }
    if (!jpl_text_key_valid(name, name_len, true)) {
        return JR_ERR_BAD_ARG;
    }
    result = jpl_env_get(name, name_len, &value);
    if (result != JR_OK) {
        return result;
    }
    if (value == NULL) {
        *out = j_value_null();
        return JR_OK;
    }
    len = strlen(value);
    if (!jpl_utf8_valid(value, len)) {
        free(value);
        return JR_ERR_INVALID_UTF8;
    }
    result = j_string_new(s, value, len, &str);
    free(value);
    if (result != JR_OK) {
        return result;
    }
    *out = str;
    return JR_OK;
}

uint64_t j_time_monotonic_ms(void) {
    return jpl_monotonic_ms();
}

uint64_t j_time_monotonic_us(void) {
    return jpl_monotonic_us();
}

int64_t j_time_unix_ms(void) {
    return jpl_unix_ms();
}

/* ======================================================================== */
/* t6: std.fs mutations, std.env existence, std.io stdin / binary streams    */
/* ======================================================================== */

JResult j_fs_is_file(JState* s, const char* path, size_t path_len, bool* out) {
    bool exists = false;
    bool is_dir = false;
    JResult rc;
    if (s == NULL || out == NULL) {
        abort();
    }
    if (!jpl_text_key_valid(path, path_len, false)) {
        return JR_ERR_BAD_ARG;
    }
    rc = jpl_stat(path, path_len, &exists, &is_dir);
    if (rc != JR_OK) {
        return rc;
    }
    *out = exists && !is_dir;
    return JR_OK;
}

#if JPL_PLATFORM_FAMILY == JPL_PLATFORM_WINDOWS

/* CreateDirectoryW for every missing prefix of wpath (in place split at
 * separators).  Existing directories are a no-op; an existing file at any
 * level is JR_ERR_IO; a missing parent of a non-recursive call is
 * JR_ERR_NOT_FOUND. */
static JResult jpl_t6_win_mkdir_rec(wchar_t* wpath) {
    DWORD err;
    bool exists = false;
    bool is_dir = false;
    if (CreateDirectoryW(wpath, NULL)) {
        return JR_OK;
    }
    err = GetLastError();
    if (err == ERROR_ALREADY_EXISTS) {
        JResult sr = jpl_win_stat_wide(wpath, &exists, &is_dir);
        if (sr != JR_OK) {
            return sr;
        }
        return (exists && is_dir) ? JR_OK : JR_ERR_IO;
    }
    if (err == ERROR_PATH_NOT_FOUND || err == ERROR_FILE_NOT_FOUND) {
        size_t p = wcslen(wpath);
        while (p > 0 && (wpath[p - 1] == L'\\' || wpath[p - 1] == L'/')) {
            p--;
        }
        while (p > 0) {
            wchar_t saved;
            JResult pr;
            p--;
            if (wpath[p] != L'\\' && wpath[p] != L'/') {
                continue;
            }
            if (p == 0) {
                return JR_ERR_NOT_FOUND; /* root: no parent to create */
            }
            if (p == 2 && wpath[1] == L':') {
                return JR_ERR_NOT_FOUND; /* drive root exists already */
            }
            saved = wpath[p];
            wpath[p] = L'\0';
            pr = jpl_t6_win_mkdir_rec(wpath);
            wpath[p] = saved;
            if (pr != JR_OK) {
                return pr;
            }
            if (CreateDirectoryW(wpath, NULL)) {
                return JR_OK;
            }
            err = GetLastError();
            if (err == ERROR_ALREADY_EXISTS) {
                JResult sr = jpl_win_stat_wide(wpath, &exists, &is_dir);
                if (sr != JR_OK) {
                    return sr;
                }
                return (exists && is_dir) ? JR_OK : JR_ERR_IO;
            }
            if (err == ERROR_PATH_NOT_FOUND) {
                return JR_ERR_NOT_FOUND;
            }
            return JR_ERR_IO;
        }
        return JR_ERR_NOT_FOUND;
    }
    return JR_ERR_IO;
}

static JResult jpl_t6_win_remove(const wchar_t* wpath) {
    DWORD attrs = GetFileAttributesW(wpath);
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (RemoveDirectoryW(wpath)) {
                return JR_OK;
            }
        } else {
            if (DeleteFileW(wpath)) {
                return JR_OK;
            }
        }
        {
            DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
                return JR_ERR_NOT_FOUND;
            }
            return JR_ERR_IO;
        }
    }
    {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
            /* A dangling reparse point can fail GetFileAttributesW; remove
             * the link itself (never follow it). */
            if (DeleteFileW(wpath) || RemoveDirectoryW(wpath)) {
                return JR_OK;
            }
            e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
                return JR_ERR_NOT_FOUND;
            }
            return JR_ERR_IO;
        }
        return JR_ERR_IO;
    }
}

/* True when both paths currently refer to the same file/directory (volume
 * serial + file index).  Used for the frozen "same item -> no-op" rule. */
static bool jpl_t6_win_same_file(const wchar_t* a, const wchar_t* b) {
    HANDLE ha;
    HANDLE hb;
    BY_HANDLE_FILE_INFORMATION ia;
    BY_HANDLE_FILE_INFORMATION ib;
    bool same = false;
    ha = CreateFileW(a, FILE_READ_ATTRIBUTES,
                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                     NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (ha == INVALID_HANDLE_VALUE) {
        return false;
    }
    hb = CreateFileW(b, FILE_READ_ATTRIBUTES,
                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                     NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (hb == INVALID_HANDLE_VALUE) {
        (void)CloseHandle(ha);
        return false;
    }
    if (GetFileInformationByHandle(ha, &ia) &&
        GetFileInformationByHandle(hb, &ib)) {
        same = (ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber &&
                ia.nFileIndexHigh == ib.nFileIndexHigh &&
                ia.nFileIndexLow == ib.nFileIndexLow);
    }
    (void)CloseHandle(ha);
    (void)CloseHandle(hb);
    return same;
}

static JResult jpl_t6_rename_impl(const char* from, size_t from_len,
                                  const char* to, size_t to_len) {
    wchar_t* wf = jpl_win_utf8_to_wide(from, from_len);
    wchar_t* wt = jpl_win_utf8_to_wide(to, to_len);
    bool fexists = false;
    bool fisdir = false;
    bool texists = false;
    bool tisdir = false;
    JResult rc;
    if (jpl_t6_win_same_file(wf, wt)) {
        free(wf);
        free(wt);
        return JR_OK;
    }
    rc = jpl_win_stat_wide(wf, &fexists, &fisdir);
    if (rc == JR_OK && !fexists) {
        rc = JR_ERR_NOT_FOUND;
    }
    if (rc == JR_OK) {
        rc = jpl_win_stat_wide(wt, &texists, &tisdir);
    }
    if (rc == JR_OK && texists && (tisdir || fisdir)) {
        /* never overwrite an existing directory (following links), and a
         * directory source never overwrites an existing file */
        rc = JR_ERR_IO;
    }
    if (rc == JR_OK) {
        if (MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING)) {
            rc = JR_OK;
        } else {
            DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
                rc = JR_ERR_NOT_FOUND;
            } else {
                rc = JR_ERR_IO; /* including cross-volume */
            }
        }
    }
    free(wf);
    free(wt);
    return rc;
}

#else /* POSIX */

static JResult jpl_t6_posix_mkdir_rec(char* cpath) {
    struct stat st;
    if (mkdir(cpath, 0777) == 0) {
        return JR_OK;
    }
    {
        int e = errno;
        if (e == EEXIST) {
            if (stat(cpath, &st) == 0 && S_ISDIR(st.st_mode)) {
                return JR_OK;
            }
            return JR_ERR_IO;
        }
        if (e == ENOENT) {
            size_t p = strlen(cpath);
            while (p > 0 && cpath[p - 1] == '/') {
                p--;
            }
            while (p > 0) {
                p--;
                if (cpath[p] == '/') {
                    char saved;
                    JResult pr;
                    if (p == 0) {
                        return JR_ERR_NOT_FOUND;
                    }
                    saved = cpath[p];
                    cpath[p] = '\0';
                    pr = jpl_t6_posix_mkdir_rec(cpath);
                    cpath[p] = saved;
                    if (pr != JR_OK) {
                        return pr;
                    }
                    if (mkdir(cpath, 0777) == 0) {
                        return JR_OK;
                    }
                    e = errno;
                    if (e == EEXIST) {
                        if (stat(cpath, &st) == 0 && S_ISDIR(st.st_mode)) {
                            return JR_OK;
                        }
                        return JR_ERR_IO;
                    }
                    if (e == ENOENT) {
                        return JR_ERR_NOT_FOUND;
                    }
                    return JR_ERR_IO;
                }
            }
            return JR_ERR_NOT_FOUND;
        }
        return JR_ERR_IO;
    }
}

static JResult jpl_t6_posix_remove(const char* cpath) {
    struct stat st;
    if (lstat(cpath, &st) != 0) {
        int e = errno;
        if (e == ENOENT || e == ENOTDIR) {
            return JR_ERR_NOT_FOUND;
        }
        return JR_ERR_IO;
    }
    if (S_ISDIR(st.st_mode)) {
        if (rmdir(cpath) == 0) {
            return JR_OK;
        }
    } else {
        if (unlink(cpath) == 0) {
            return JR_OK;
        }
    }
    {
        int e = errno;
        if (e == ENOENT || e == ENOTDIR) {
            return JR_ERR_NOT_FOUND;
        }
        return JR_ERR_IO;
    }
}

static JResult jpl_t6_rename_impl(const char* from, size_t from_len,
                                  const char* to, size_t to_len) {
    char* cf = jpl_posix_cstr(from, from_len);
    char* ct = jpl_posix_cstr(to, to_len);
    struct stat sf;
    struct stat st;
    JResult rc = JR_OK;
    bool ok = true;
    if (lstat(cf, &sf) != 0) {
        int e = errno;
        rc = (e == ENOENT || e == ENOTDIR) ? JR_ERR_NOT_FOUND : JR_ERR_IO;
        ok = false;
    }
    if (ok) {
        if (stat(ct, &st) == 0) {
            if (S_ISDIR(st.st_mode) || S_ISDIR(sf.st_mode)) {
                /* never overwrite an existing directory; a directory source
                 * never overwrites an existing file */
                rc = JR_ERR_IO;
                ok = false;
            }
        } else {
            int e = errno;
            if (e != ENOENT && e != ENOTDIR) {
                rc = JR_ERR_IO;
                ok = false;
            }
        }
    }
    if (ok) {
        if (rename(cf, ct) != 0) {
            int e = errno;
            rc = (e == ENOENT || e == ENOTDIR) ? JR_ERR_NOT_FOUND : JR_ERR_IO;
        }
    }
    free(cf);
    free(ct);
    return rc;
}

#endif /* JPL_PLATFORM_FAMILY */

JResult j_fs_mkdir(JState* s, const char* path, size_t path_len, bool recursive) {
    if (s == NULL) {
        abort();
    }
    if (!jpl_text_key_valid(path, path_len, false)) {
        return JR_ERR_BAD_ARG;
    }
#if JPL_PLATFORM_FAMILY == JPL_PLATFORM_WINDOWS
    {
        wchar_t* wpath = jpl_win_utf8_to_wide(path, path_len);
        JResult rc;
        if (recursive) {
            rc = jpl_t6_win_mkdir_rec(wpath);
        } else {
            if (CreateDirectoryW(wpath, NULL)) {
                rc = JR_OK;
            } else {
                DWORD e = GetLastError();
                if (e == ERROR_ALREADY_EXISTS) {
                    rc = JR_ERR_IO;
                } else if (e == ERROR_FILE_NOT_FOUND ||
                           e == ERROR_PATH_NOT_FOUND) {
                    rc = JR_ERR_NOT_FOUND;
                } else {
                    rc = JR_ERR_IO;
                }
            }
        }
        free(wpath);
        return rc;
    }
#else
    {
        char* cpath = jpl_posix_cstr(path, path_len);
        JResult rc;
        if (recursive) {
            rc = jpl_t6_posix_mkdir_rec(cpath);
        } else {
            if (mkdir(cpath, 0777) == 0) {
                rc = JR_OK;
            } else {
                int e = errno;
                rc = (e == ENOENT) ? JR_ERR_NOT_FOUND : JR_ERR_IO;
            }
        }
        free(cpath);
        return rc;
    }
#endif
}

JResult j_fs_remove(JState* s, const char* path, size_t path_len) {
    if (s == NULL) {
        abort();
    }
    if (!jpl_text_key_valid(path, path_len, false)) {
        return JR_ERR_BAD_ARG;
    }
#if JPL_PLATFORM_FAMILY == JPL_PLATFORM_WINDOWS
    {
        wchar_t* wpath = jpl_win_utf8_to_wide(path, path_len);
        JResult rc = jpl_t6_win_remove(wpath);
        free(wpath);
        return rc;
    }
#else
    {
        char* cpath = jpl_posix_cstr(path, path_len);
        JResult rc = jpl_t6_posix_remove(cpath);
        free(cpath);
        return rc;
    }
#endif
}

JResult j_fs_rename(JState* s, const char* from, size_t from_len,
                    const char* to, size_t to_len) {
    if (s == NULL) {
        abort();
    }
    /* Both path texts are validated before any OS call performs work. */
    if (!jpl_text_key_valid(from, from_len, false) ||
        !jpl_text_key_valid(to, to_len, false)) {
        return JR_ERR_BAD_ARG;
    }
    if (from_len == to_len && memcmp(from, to, from_len) == 0) {
        /* Same textual path: a successful no-op when the item exists (and
         * NOT_FOUND when it does not). */
        bool exists = false;
        bool is_dir = false;
        JResult rc = jpl_stat(from, from_len, &exists, &is_dir);
        if (rc != JR_OK) {
            return rc;
        }
        return exists ? JR_OK : JR_ERR_NOT_FOUND;
    }
    return jpl_t6_rename_impl(from, from_len, to, to_len);
}

JResult j_process_env_has(JState* s, const char* name, size_t name_len,
                          bool* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    if (!jpl_text_key_valid(name, name_len, true)) {
        return JR_ERR_BAD_ARG;
    }
#if JPL_PLATFORM_FAMILY == JPL_PLATFORM_WINDOWS
    {
        wchar_t* wname = jpl_win_utf8_to_wide(name, name_len);
        DWORD got;
        DWORD err;
        SetLastError(ERROR_SUCCESS);
        got = GetEnvironmentVariableW(wname, NULL, 0);
        err = GetLastError();
        free(wname);
        if (got != 0) {
            *out = true;
            return JR_OK;
        }
        if (err == ERROR_SUCCESS) {
            *out = true; /* exists with an empty value */
            return JR_OK;
        }
        if (err == ERROR_ENVVAR_NOT_FOUND) {
            *out = false;
            return JR_OK;
        }
        return JR_ERR_IO;
    }
#else
    {
        char* cname = jpl_posix_cstr(name, name_len);
        const char* value = getenv(cname);
        free(cname);
        *out = (value != NULL);
        return JR_OK;
    }
#endif
}

JResult j_process_env_or(JState* s, const char* name, size_t name_len,
                         const char* def, size_t def_len, JValue* out) {
    JValue value;
    JResult rc;
    if (s == NULL || out == NULL) {
        abort();
    }
    rc = j_process_env(s, name, name_len, &value);
    if (rc != JR_OK) {
        return rc;
    }
    if (value.tag != JV_NULL) {
        *out = value;
        return JR_OK;
    }
    return j_string_new(s, def, def_len, out);
}

/* ---- std.io stdin ------------------------------------------------------ */

#if JPL_PLATFORM_FAMILY == JPL_PLATFORM_WINDOWS
static bool g_jpl_t6_stdin_binary = false;
static bool g_jpl_t6_stdout_binary = false;
static bool g_jpl_t6_stderr_binary = false;

static void jpl_t6_stdin_binary_mode(void) {
    if (!g_jpl_t6_stdin_binary) {
        (void)_setmode(_fileno(stdin), _O_BINARY);
        g_jpl_t6_stdin_binary = true;
    }
}

static JResult jpl_t6_stdout_binary_mode(void) {
    if (!g_jpl_t6_stdout_binary) {
        if (fflush(stdout) != 0) {
            return JR_ERR_IO;
        }
        if (_setmode(_fileno(stdout), _O_BINARY) == -1) {
            return JR_ERR_IO;
        }
        g_jpl_t6_stdout_binary = true;
    }
    return JR_OK;
}

static JResult jpl_t6_stderr_binary_mode(void) {
    if (!g_jpl_t6_stderr_binary) {
        if (fflush(stderr) != 0) {
            return JR_ERR_IO;
        }
        if (_setmode(_fileno(stderr), _O_BINARY) == -1) {
            return JR_ERR_IO;
        }
        g_jpl_t6_stderr_binary = true;
    }
    return JR_OK;
}
#else
static void jpl_t6_stdin_binary_mode(void) {
}

static JResult jpl_t6_stdout_binary_mode(void) {
    return JR_OK;
}

static JResult jpl_t6_stderr_binary_mode(void) {
    return JR_OK;
}
#endif

JResult j_io_read_line(JState* s, JValue* out) {
    char* buf;
    size_t cap = 256;
    size_t len = 0;
    bool saw_newline = false;
    JResult rc = JR_OK;

    if (s == NULL || out == NULL) {
        abort();
    }
    buf = (char*)malloc(cap);
    if (buf == NULL) {
        j_rt_oom();
    }
    jpl_t6_stdin_binary_mode();
    for (;;) {
        int ch = fgetc(stdin);
        if (ch == EOF) {
            if (ferror(stdin)) {
                rc = JR_ERR_IO;
            }
            break;
        }
        if (ch == '\n') {
            saw_newline = true;
            break;
        }
        if (len == cap) {
            size_t new_cap = cap * 2;
            char* grown;
            if (new_cap > J_STDIO_MAX_LINE_BYTES + 2) {
                new_cap = J_STDIO_MAX_LINE_BYTES + 2;
            }
            grown = (char*)realloc(buf, new_cap);
            if (grown == NULL) {
                free(buf);
                j_rt_oom();
            }
            buf = grown;
            cap = new_cap;
        }
        buf[len++] = (char)ch;
        if (len > J_STDIO_MAX_LINE_BYTES + 1) {
            /* Even after stripping a CRLF pair the line content is over the
             * 16 MiB cap: stop consuming (the already-read prefix is spent). */
            rc = JR_ERR_RANGE;
            break;
        }
    }
    if (rc == JR_OK && len == 0 && !saw_newline) {
        /* immediate EOF: no bytes at all -> null */
        free(buf);
        *out = j_value_null();
        return JR_OK;
    }
    if (rc == JR_OK) {
        if (saw_newline && len > 0 && buf[len - 1] == '\r') {
            len--; /* CRLF: strip the CR together with the consumed LF */
        }
        if (len > J_STDIO_MAX_LINE_BYTES) {
            rc = JR_ERR_RANGE;
        }
    }
    if (rc == JR_OK && len > 0 && !jpl_utf8_valid(buf, len)) {
        rc = JR_ERR_INVALID_UTF8;
    }
    if (rc == JR_OK) {
        rc = j_string_new(s, buf, len, out);
    }
    free(buf);
    return rc;
}

/* Read all remaining stdin bytes into a malloc buffer (shared by read_all and
 * read_all_bytes).  Cap J_STDIO_MAX_READ_BYTES; returns RANGE/IO; *out_len is
 * only written on JR_OK and the caller frees *out_buf. */
static JResult jpl_t6_read_rest(char** out_buf, size_t* out_len) {
    size_t cap = 8192;
    size_t len = 0;
    char* buf;
    JResult rc = JR_OK;
    jpl_t6_stdin_binary_mode();
    if (cap > J_STDIO_MAX_READ_BYTES + 1) {
        cap = J_STDIO_MAX_READ_BYTES + 1;
    }
    buf = (char*)malloc(cap);
    if (buf == NULL) {
        j_rt_oom();
    }
    for (;;) {
        size_t got;
        if (len == cap) {
            size_t new_cap;
            char* grown;
            if (cap > J_STDIO_MAX_READ_BYTES) {
                rc = JR_ERR_RANGE;
                break;
            }
            new_cap = cap * 2;
            if (new_cap > J_STDIO_MAX_READ_BYTES + 1) {
                new_cap = J_STDIO_MAX_READ_BYTES + 1;
            }
            grown = (char*)realloc(buf, new_cap);
            if (grown == NULL) {
                free(buf);
                j_rt_oom();
            }
            buf = grown;
            cap = new_cap;
        }
        got = fread(buf + len, 1, cap - len, stdin);
        len += got;
        if (len > J_STDIO_MAX_READ_BYTES) {
            rc = JR_ERR_RANGE;
            break;
        }
        if (got == 0) {
            if (ferror(stdin)) {
                rc = JR_ERR_IO;
            }
            break;
        }
    }
    if (rc != JR_OK) {
        free(buf);
        return rc;
    }
    *out_buf = buf;
    *out_len = len;
    return JR_OK;
}

JResult j_io_read_all(JState* s, JValue* out) {
    char* buf = NULL;
    size_t len = 0;
    JResult rc;
    if (s == NULL || out == NULL) {
        abort();
    }
    rc = jpl_t6_read_rest(&buf, &len);
    if (rc != JR_OK) {
        return rc;
    }
    if (len > 0 && !jpl_utf8_valid(buf, len)) {
        free(buf);
        return JR_ERR_INVALID_UTF8;
    }
    rc = j_string_new(s, buf, len, out);
    free(buf);
    return rc;
}

JResult j_io_read_all_bytes(JState* s, JValue* out) {
    char* buf = NULL;
    size_t len = 0;
    size_t mark;
    size_t i;
    JValue array;
    JResult rc;
    if (s == NULL || out == NULL) {
        abort();
    }
    rc = jpl_t6_read_rest(&buf, &len);
    if (rc != JR_OK) {
        return rc;
    }
    mark = j_root_mark(s);
    array = j_array_new(s);
    j_root_push(s, &array);
    for (i = 0; i < len; ++i) {
        j_array_push(s, array, j_value_int((int64_t)(unsigned char)buf[i]));
    }
    j_root_restore(s, mark);
    free(buf);
    *out = array;
    return JR_OK;
}

JResult j_io_write_stdout_bytes(JState* s, const char* bytes, size_t len) {
    JResult rc;
    if (s == NULL) {
        abort();
    }
    if (len > 0 && bytes == NULL) {
        abort();
    }
    if (s->platform.stdout_fn != NULL) {
        if (len == 0) {
            return JR_OK;
        }
        return s->platform.stdout_fn(s->platform.stdout_ctx, bytes, len);
    }
    if (len == 0) {
        return JR_OK;
    }
    rc = jpl_t6_stdout_binary_mode();
    if (rc != JR_OK) {
        return rc;
    }
    return jpl_default_write_stdout(NULL, bytes, len);
}

JResult j_io_write_stderr_bytes(JState* s, const char* bytes, size_t len) {
    JResult rc;
    if (s == NULL) {
        abort();
    }
    if (len > 0 && bytes == NULL) {
        abort();
    }
    if (s->platform.stderr_fn != NULL) {
        if (len == 0) {
            return JR_OK;
        }
        return s->platform.stderr_fn(s->platform.stderr_ctx, bytes, len);
    }
    if (len == 0) {
        return JR_OK;
    }
    rc = jpl_t6_stderr_binary_mode();
    if (rc != JR_OK) {
        return rc;
    }
    return jpl_default_write_stderr(NULL, bytes, len);
}
