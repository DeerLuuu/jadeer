/* Runtime Foundations std.process — platform layer behind host rows 113/114
 * (proc.run / proc.run_bytes), contract section 4.
 *
 * Design (frozen contract 4.1): synchronous only, three pipes, argv array is
 * the only program/argument source (never a shell), timeout kills the direct
 * child and reaps it, and every exit path releases its handles / fds.
 *
 * Windows: CreateProcessW + PROC_THREAD_ATTRIBUTE_HANDLE_LIST (only the
 * three child pipe ends are inherited), CREATE_UNICODE_ENVIRONMENT,
 * CREATE_NO_WINDOW, three worker threads (stdin writer + one reader per
 * capture stream), WaitForMultipleObjects for process/overflow/error with a
 * GetTickCount64 monotonic deadline.
 *
 * POSIX: pipe()/fork()/execve() with an exec-error pipe (CLOEXEC write end),
 * non-blocking parent ends, poll() driven by a CLOCK_MONOTONIC deadline,
 * waitpid(WNOHANG), SIGPIPE ignored only for the duration of the call (the
 * child resets it to SIG_DFL before exec), kill(SIGKILL)+waitpid on timeout
 * with a bounded drain grace. */

#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "rtf_process.h"

#include "runtime_internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------ */
/* Shared argument validation (contract 4.3)                                 */
/* ------------------------------------------------------------------------ */

typedef struct ProcReq {
    size_t argc;
    const char** argv;          /* borrowed from the rooted JStrings */
    size_t* argv_len;
    int has_cwd;
    const char* cwd;
    size_t cwd_len;
    int has_env;
    size_t envc;
    const char** envk;
    size_t* envk_len;
    const char** envv;
    size_t* envv_len;
    const unsigned char* in;    /* stdin bytes (may be NULL when in_len == 0) */
    size_t in_len;
    unsigned char* in_buf;      /* owned copy for run_bytes stdin */
    uint64_t timeout_ms;
} ProcReq;

static void proc_req_clear(ProcReq* r) {
    free(r->argv);
    free(r->argv_len);
    free(r->envk);
    free(r->envk_len);
    free(r->envv);
    free(r->envv_len);
    free(r->in_buf);
    memset(r, 0, sizeof(*r));
}

#if defined(_WIN32)
/* Windows-only helpers: ASCII case folding for env-name duplicate detection
 * and for the case-insensitive sorted UTF-16 environment block. */
static int proc_ascii_lower(int c) {
    return (c >= 'A' && c <= 'Z') ? (c + 32) : c;
}

typedef struct ProcEnvSort {
    const char* k;
    size_t n;
    size_t idx;
} ProcEnvSort;

/* Case-insensitive (ASCII) key order, ties broken by the raw bytes so the
 * order is total and deterministic. */
static int proc_env_cmp(const void* pa, const void* pb) {
    const ProcEnvSort* a = (const ProcEnvSort*)pa;
    const ProcEnvSort* b = (const ProcEnvSort*)pb;
    size_t i;
    size_t m = a->n < b->n ? a->n : b->n;
    for (i = 0; i < m; ++i) {
        int ca = proc_ascii_lower((unsigned char)a->k[i]);
        int cb = proc_ascii_lower((unsigned char)b->k[i]);
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    if (a->n != b->n) return a->n < b->n ? -1 : 1;
    for (i = 0; i < m; ++i) {
        unsigned char ca = (unsigned char)a->k[i];
        unsigned char cb = (unsigned char)b->k[i];
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    return 0;
}
#endif /* _WIN32 */

static JResult proc_build_req(JState* s, const JValue* args, int bytes_mode,
                              ProcReq* r) {
    memset(r, 0, sizeof(*r));

    /* ---- argv ---- */
    if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) return JR_ERR_BAD_TAG;
    {
        JArray* a = (JArray*)args[0].as.ptr;
        size_t i;
        size_t total = 0;
        if (a->len == 0) return JR_ERR_BAD_ARG;
        if (a->len > (size_t)J_PROC_MAX_ARGS) return JR_ERR_RANGE;
        r->argc = a->len;
        r->argv = (const char**)calloc(a->len, sizeof(char*));
        r->argv_len = (size_t*)calloc(a->len, sizeof(size_t));
        if (r->argv == NULL || r->argv_len == NULL) {
            proc_req_clear(r);
            return JR_ERR_IO;
        }
        for (i = 0; i < a->len; ++i) {
            JValue it = a->items[i];
            const char* d;
            size_t n;
            if (it.tag != JV_STRING || it.as.ptr == NULL) {
                proc_req_clear(r);
                return JR_ERR_BAD_TAG;
            }
            d = j_string_data(s, it);
            n = j_string_len(s, it);
            if (memchr(d, '\0', n) != NULL) {
                proc_req_clear(r);
                return JR_ERR_BAD_ARG;
            }
            if (n > (size_t)J_PROC_MAX_ARGV_BYTES - total) {
                proc_req_clear(r);
                return JR_ERR_RANGE;
            }
            total += n;
            r->argv[i] = d;
            r->argv_len[i] = n;
        }
        if (r->argv_len[0] == 0) {
            proc_req_clear(r);
            return JR_ERR_BAD_ARG;
        }
    }

    /* ---- cwd ---- */
    if (args[1].tag == JV_STRING) {
        const char* d;
        size_t n;
        if (args[1].as.ptr == NULL) {
            proc_req_clear(r);
            return JR_ERR_BAD_TAG;
        }
        d = j_string_data(s, args[1]);
        n = j_string_len(s, args[1]);
        if (n == 0 || memchr(d, '\0', n) != NULL) {
            proc_req_clear(r);
            return JR_ERR_BAD_ARG;
        }
        r->has_cwd = 1;
        r->cwd = d;
        r->cwd_len = n;
    } else if (args[1].tag != JV_NULL) {
        proc_req_clear(r);
        return JR_ERR_BAD_TAG;
    }

    /* ---- env ---- */
    if (args[2].tag == JV_DICT) {
        JDict* dd = (JDict*)args[2].as.ptr;
        size_t i;
        size_t total = 0;
        if (dd == NULL) {
            proc_req_clear(r);
            return JR_ERR_BAD_TAG;
        }
        r->has_env = 1;
        r->envc = dd->len;
        if (dd->len > 0) {
            r->envk = (const char**)calloc(dd->len, sizeof(char*));
            r->envk_len = (size_t*)calloc(dd->len, sizeof(size_t));
            r->envv = (const char**)calloc(dd->len, sizeof(char*));
            r->envv_len = (size_t*)calloc(dd->len, sizeof(size_t));
            if (r->envk == NULL || r->envk_len == NULL || r->envv == NULL ||
                r->envv_len == NULL) {
                proc_req_clear(r);
                return JR_ERR_IO;
            }
        }
        for (i = 0; i < dd->len; ++i) {
            JValue k = dd->entries[i].key;
            JValue v = dd->entries[i].value;
            const char* kd;
            size_t kn;
            const char* vd;
            size_t vn;
            if (k.tag != JV_STRING || k.as.ptr == NULL || v.tag != JV_STRING ||
                v.as.ptr == NULL) {
                proc_req_clear(r);
                return JR_ERR_BAD_TAG;
            }
            kd = j_string_data(s, k);
            kn = j_string_len(s, k);
            vd = j_string_data(s, v);
            vn = j_string_len(s, v);
            if (kn == 0 || memchr(kd, '=', kn) != NULL ||
                memchr(kd, '\0', kn) != NULL) {
                proc_req_clear(r);
                return JR_ERR_BAD_ARG;
            }
            if (memchr(vd, '\0', vn) != NULL) {
                proc_req_clear(r);
                return JR_ERR_BAD_ARG;
            }
            if (kn > (size_t)J_PROC_MAX_ENV_BYTES - total) {
                proc_req_clear(r);
                return JR_ERR_RANGE;
            }
            total += kn;
            if (vn + 1u > (size_t)J_PROC_MAX_ENV_BYTES - total) {
                proc_req_clear(r);
                return JR_ERR_RANGE;
            }
            total += vn + 1u;
            r->envk[i] = kd;
            r->envk_len[i] = kn;
            r->envv[i] = vd;
            r->envv_len[i] = vn;
        }
#if defined(_WIN32)
        /* Windows env names are case-insensitive.  Two keys equal under ASCII
         * case folding would be ambiguous in the environment block. */
        if (dd->len > 1) {
            ProcEnvSort* sv = (ProcEnvSort*)malloc(dd->len * sizeof(ProcEnvSort));
            size_t j;
            if (sv == NULL) {
                proc_req_clear(r);
                return JR_ERR_IO;
            }
            for (j = 0; j < dd->len; ++j) {
                sv[j].k = r->envk[j];
                sv[j].n = r->envk_len[j];
                sv[j].idx = j;
            }
            qsort(sv, dd->len, sizeof(ProcEnvSort), proc_env_cmp);
            /* Re-scan using a pure ASCII-case-insensitive comparison. */
            for (j = 1; j < dd->len; ++j) {
                const ProcEnvSort* a2 = &sv[j - 1];
                const ProcEnvSort* b2 = &sv[j];
                size_t t;
                int same = 1;
                if (a2->n != b2->n) {
                    same = 0;
                } else {
                    for (t = 0; t < a2->n; ++t) {
                        if (proc_ascii_lower((unsigned char)a2->k[t]) !=
                            proc_ascii_lower((unsigned char)b2->k[t])) {
                            same = 0;
                            break;
                        }
                    }
                }
                if (same) {
                    free(sv);
                    proc_req_clear(r);
                    return JR_ERR_BAD_ARG;
                }
            }
            free(sv);
        }
#endif
    } else if (args[2].tag != JV_NULL) {
        proc_req_clear(r);
        return JR_ERR_BAD_TAG;
    }

    /* ---- stdin ---- */
    if (bytes_mode) {
        if (args[3].tag == JV_NULL) {
            r->in = NULL;
            r->in_len = 0;
        } else if (args[3].tag == JV_ARRAY) {
            JArray* a = (JArray*)args[3].as.ptr;
            size_t i;
            if (a == NULL) {
                proc_req_clear(r);
                return JR_ERR_BAD_TAG;
            }
            /* Scan every element first; only then apply the count cap. */
            for (i = 0; i < a->len; ++i) {
                JValue it = a->items[i];
                if (it.tag == JV_INT) {
                    if (it.as.i < 0 || it.as.i > 255) {
                        proc_req_clear(r);
                        return JR_ERR_RANGE;
                    }
                } else if (it.tag == JV_BIGINT) {
                    int64_t v = 0;
                    if (j_value_to_i64(s, it, &v) != JR_OK || v < 0 ||
                        v > 255) {
                        proc_req_clear(r);
                        return JR_ERR_RANGE;
                    }
                } else {
                    proc_req_clear(r);
                    return JR_ERR_BAD_ARG;
                }
            }
            if (a->len > (size_t)J_PROC_MAX_STDIN_BYTES) {
                proc_req_clear(r);
                return JR_ERR_RANGE;
            }
            if (a->len > 0) {
                r->in_buf = (unsigned char*)malloc(a->len);
                if (r->in_buf == NULL) {
                    proc_req_clear(r);
                    return JR_ERR_IO;
                }
                for (i = 0; i < a->len; ++i) {
                    JValue it = a->items[i];
                    int64_t v = 0;
                    if (it.tag == JV_INT) {
                        v = it.as.i;
                    } else {
                        (void)j_value_to_i64(s, it, &v);
                    }
                    r->in_buf[i] = (unsigned char)v;
                }
            }
            r->in = r->in_buf;
            r->in_len = a->len;
        } else {
            proc_req_clear(r);
            return JR_ERR_BAD_TAG;
        }
    } else {
        if (args[3].tag == JV_NULL) {
            r->in = NULL;
            r->in_len = 0;
        } else if (args[3].tag == JV_STRING) {
            const char* d;
            size_t n;
            if (args[3].as.ptr == NULL) {
                proc_req_clear(r);
                return JR_ERR_BAD_TAG;
            }
            d = j_string_data(s, args[3]);
            n = j_string_len(s, args[3]);
            if (n > (size_t)J_PROC_MAX_STDIN_BYTES) {
                proc_req_clear(r);
                return JR_ERR_RANGE;
            }
            r->in = (const unsigned char*)d;
            r->in_len = n;
        } else {
            proc_req_clear(r);
            return JR_ERR_BAD_TAG;
        }
    }

    /* ---- timeout_ms ---- */
    if (args[4].tag != JV_INT && args[4].tag != JV_BIGINT) {
        proc_req_clear(r);
        return JR_ERR_BAD_TAG;
    }
    {
        int64_t tv = 0;
        if (j_value_to_i64(s, args[4], &tv) != JR_OK) {
            proc_req_clear(r);
            return JR_ERR_RANGE;
        }
        if (tv < 0 || tv > (int64_t)J_PROC_TIMEOUT_MAX_MS) {
            proc_req_clear(r);
            return JR_ERR_RANGE;
        }
        r->timeout_ms = (uint64_t)tv;
    }
    return JR_OK;
}

/* ------------------------------------------------------------------------ */
/* Growable capture buffer (shared; only ever touched by one thread at a    */
/* time: one buffer per reader thread on Windows, the single loop on POSIX) */
/* ------------------------------------------------------------------------ */

typedef struct PByteBuf {
    unsigned char* data;
    size_t len;
    size_t cap;
} PByteBuf;

/* 0 = ok; 1 = the stream exceeded cap (nothing appended); 2 = out of memory */
static int pbuf_append_limited(PByteBuf* b, const unsigned char* p, size_t n,
                               size_t cap) {
    size_t need;
    if (n > cap - b->len) return 1;
    need = b->len + n;
    if (need > b->cap) {
        size_t nc = b->cap != 0 ? b->cap : 4096u;
        unsigned char* np;
        while (nc < need) {
            if (nc > cap / 2u) {
                nc = cap;
                break;
            }
            nc *= 2u;
        }
        if (nc < need) nc = need;
        np = (unsigned char*)realloc(b->data, nc);
        if (np == NULL) return 2;
        b->data = np;
        b->cap = nc;
    }
    if (n != 0) memcpy(b->data + b->len, p, n);
    b->len = need;
    return 0;
}

void rtf_proc_free_result(RtfProcResult* res) {
    if (res == NULL) return;
    free(res->out);
    free(res->err);
    memset(res, 0, sizeof(*res));
}

/* ======================================================================== */
/* Windows                                                                   */
/* ======================================================================== */

#if defined(_WIN32)

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

static wchar_t* w_dup_n(const wchar_t* s, size_t n) {
    wchar_t* d = (wchar_t*)malloc((n + 1u) * sizeof(wchar_t));
    if (d == NULL) return NULL;
    if (n != 0) memcpy(d, s, n * sizeof(wchar_t));
    d[n] = L'\0';
    return d;
}

static wchar_t* w_from_utf8(const char* s, size_t len) {
    wchar_t* w;
    int n;
    if (len > (size_t)INT_MAX) return NULL;
    if (len == 0) {
        w = (wchar_t*)malloc(sizeof(wchar_t));
        if (w != NULL) w[0] = L'\0';
        return w;
    }
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)len, NULL, 0);
    if (n <= 0) return NULL;
    w = (wchar_t*)malloc(((size_t)n + 1u) * sizeof(wchar_t));
    if (w == NULL) return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)len, w,
                            n) != n) {
        free(w);
        return NULL;
    }
    w[n] = L'\0';
    return w;
}

static int w_is_sep(wchar_t c) { return c == L'\\' || c == L'/'; }

static int w_is_alpha(wchar_t c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

static int w_has_sep(const wchar_t* s) {
    size_t i;
    for (i = 0; s[i] != L'\0'; ++i) {
        if (w_is_sep(s[i])) return 1;
    }
    return 0;
}

/* Last path component contains a '.'?  (The extension-probe rule: a final
 * component without a '.' first tries the exact name, then + ".exe".) */
static int w_last_comp_has_dot(const wchar_t* s) {
    size_t n = wcslen(s);
    size_t i = n;
    while (i > 0) {
        if (w_is_sep(s[i - 1])) break;
        --i;
    }
    while (i < n) {
        if (s[i] == L'.') return 1;
        ++i;
    }
    return 0;
}

static wchar_t* w_dup(const wchar_t* s) { return w_dup_n(s, wcslen(s)); }

/* a + sep (if a non-empty and does not already end with a separator) + b */
static wchar_t* w_join(const wchar_t* a, const wchar_t* b, wchar_t sep) {
    size_t an = wcslen(a);
    size_t bn = wcslen(b);
    size_t need = an + bn + 2u;
    wchar_t* d = (wchar_t*)malloc(need * sizeof(wchar_t));
    size_t pos = 0;
    if (d == NULL) return NULL;
    if (an != 0) {
        memcpy(d, a, an * sizeof(wchar_t));
        pos = an;
        if (sep != L'\0' && !w_is_sep(a[an - 1])) d[pos++] = sep;
    }
    if (bn != 0) memcpy(d + pos, b, bn * sizeof(wchar_t));
    pos += bn;
    d[pos] = L'\0';
    return d;
}

static wchar_t* w_with_suffix(const wchar_t* s, const wchar_t* suffix) {
    size_t sn = wcslen(s);
    size_t xn = wcslen(suffix);
    wchar_t* d = (wchar_t*)malloc((sn + xn + 1u) * sizeof(wchar_t));
    if (d == NULL) return NULL;
    memcpy(d, s, sn * sizeof(wchar_t));
    memcpy(d + sn, suffix, (xn + 1u) * sizeof(wchar_t));
    return d;
}

/* Device namespace prefix (\\?\ or \\.\ with either separator spelling). */
static int w_is_device_prefix(const wchar_t* p) {
    size_t n = wcslen(p);
    return n >= 4 && w_is_sep(p[0]) && w_is_sep(p[1]) &&
           (p[2] == L'?' || p[2] == L'.') && w_is_sep(p[3]);
}

static int w_is_drive_relative(const wchar_t* p) {
    size_t n = wcslen(p);
    return n >= 2 && w_is_alpha(p[0]) && p[1] == L':' && !w_is_sep(p[2]);
}

static int w_is_drive_abs(const wchar_t* p) {
    size_t n = wcslen(p);
    return n >= 3 && w_is_alpha(p[0]) && p[1] == L':' && w_is_sep(p[2]);
}

static int w_is_unc(const wchar_t* p) {
    size_t n = wcslen(p);
    return n >= 2 && w_is_sep(p[0]) && w_is_sep(p[1]);
}

/* Resolve a program/candidate text to an absolute path against effcwd.
 * Absolute drive paths and UNC paths are kept verbatim; root-relative paths
 * (\foo, /foo) take the drive of effcwd; everything else is effcwd + "\\" +
 * text.  No normalization/realpath is performed (OS resolves ".." and
 * symlinks). */
static wchar_t* w_absolute(const wchar_t* effcwd, const wchar_t* text) {
    if (w_is_drive_abs(text) || w_is_unc(text)) return w_dup(text);
    if (w_is_sep(text[0])) {
        wchar_t root[3];
        root[0] = effcwd[0];
        root[1] = L':';
        root[2] = L'\0';
        {
            wchar_t* joined = w_join(root, text, L'\0');
            return joined;
        }
    }
    return w_join(effcwd, text, L'\\');
}

static wchar_t* win_getcwd(void) {
    DWORD n = GetCurrentDirectoryW(0, NULL);
    wchar_t* buf;
    DWORD got;
    if (n == 0) return NULL;
    buf = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (buf == NULL) return NULL;
    got = GetCurrentDirectoryW(n, buf);
    if (got == 0 || got >= n) {
        free(buf);
        return NULL;
    }
    return buf;
}

static wchar_t* win_fullpath(const wchar_t* p) {
    DWORD n = GetFullPathNameW(p, 0, NULL, NULL);
    wchar_t* buf;
    DWORD got;
    if (n == 0) return NULL;
    buf = (wchar_t*)malloc(((size_t)n + 2u) * sizeof(wchar_t));
    if (buf == NULL) return NULL;
    got = GetFullPathNameW(p, n + 1u, buf, NULL);
    if (got == 0 || got > n) {
        free(buf);
        return NULL;
    }
    return buf;
}

/* CreateProcessW would happily start .bat/.cmd files through cmd.exe and
 * .ps1 through its file association; the contract forbids implicit shells, so
 * a selected program with one of these script extensions is rejected with
 * HostIO before any process is created. */
static int w_ends_with_ci(const wchar_t* s, const wchar_t* suffix) {
    size_t sn = wcslen(s);
    size_t xn = wcslen(suffix);
    size_t i;
    if (sn < xn) return 0;
    for (i = 0; i < xn; ++i) {
        wchar_t a = s[sn - xn + i];
        wchar_t b = suffix[i];
        if (a >= L'A' && a <= L'Z') a = (wchar_t)(a + 32);
        if (b >= L'A' && b <= L'Z') b = (wchar_t)(b + 32);
        if (a != b) return 0;
    }
    return 1;
}

static int win_is_script_program(const wchar_t* path) {
    return w_ends_with_ci(path, L".bat") || w_ends_with_ci(path, L".cmd") ||
           w_ends_with_ci(path, L".ps1");
}

static int win_attr_absent_error(DWORD e) {
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ||
           e == ERROR_INVALID_NAME || e == ERROR_DIRECTORY ||
           e == ERROR_BAD_PATHNAME;
}

/* Path-form program selection (contract 4.4).  exact-first, then ".exe"
 * when the last component has no dot. */
static JResult win_select_path_form(const wchar_t* resolved, wchar_t** sel) {
    int has_dot = w_last_comp_has_dot(resolved);
    int attempt;
    for (attempt = 0; attempt < 2; ++attempt) {
        wchar_t* cand = attempt == 0 ? w_dup(resolved)
                                     : w_with_suffix(resolved, L".exe");
        DWORD a;
        if (cand == NULL) return JR_ERR_IO;
        a = GetFileAttributesW(cand);
        if (a != INVALID_FILE_ATTRIBUTES) {
            if ((a & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                /* path form: an existing directory is not executable -> IO */
                free(cand);
                return JR_ERR_IO;
            }
            if (win_is_script_program(cand)) {
                free(cand);
                return JR_ERR_IO;
            }
            *sel = cand;
            return JR_OK;
        }
        {
            DWORD e = GetLastError();
            free(cand);
            if (!win_attr_absent_error(e)) return JR_ERR_IO;
        }
        if (has_dot) break;
    }
    return JR_ERR_NOT_FOUND;
}

/* Bare-name PATH search (contract 4.4; Windows rules: split ';', skip empty
 * entries, strip paired quotes, append ".exe" only when the final component
 * has no dot, directories are skipped). */
static JResult win_search_path(const wchar_t* argv0, const wchar_t* effcwd,
                               const wchar_t* pathval, wchar_t** sel) {
    const wchar_t* p = pathval;
    int has_dot;
    if (pathval == NULL || pathval[0] == L'\0') return JR_ERR_NOT_FOUND;
    has_dot = w_last_comp_has_dot(argv0);
    for (;;) {
        const wchar_t* semi = wcschr(p, L';');
        size_t elen = semi != NULL ? (size_t)(semi - p) : wcslen(p);
        if (elen > 0) {
            const wchar_t* e = p;
            size_t en = elen;
            wchar_t* dirw;
            wchar_t* absdir;
            wchar_t* base;
            int attempt;
            if (en >= 2u && e[0] == L'"' && e[en - 1u] == L'"') {
                e += 1;
                en -= 2u;
            }
            if (en > 0) {
                dirw = w_dup_n(e, en);
                if (dirw == NULL) return JR_ERR_IO;
                absdir = w_absolute(effcwd, dirw);
                free(dirw);
                if (absdir == NULL) return JR_ERR_IO;
                base = w_join(absdir, argv0, L'\\');
                free(absdir);
                if (base == NULL) return JR_ERR_IO;
                for (attempt = 0; attempt < 2; ++attempt) {
                    wchar_t* cand =
                        attempt == 0 ? w_dup(base)
                                     : w_with_suffix(base, L".exe");
                    DWORD a;
                    if (cand == NULL) {
                        free(base);
                        return JR_ERR_IO;
                    }
                    a = GetFileAttributesW(cand);
                    if (a != INVALID_FILE_ATTRIBUTES) {
                        if ((a & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                            free(base);
                            if (win_is_script_program(cand)) {
                                free(cand);
                                return JR_ERR_IO;
                            }
                            *sel = cand;
                            return JR_OK;
                        }
                        free(cand);
                    } else {
                        free(cand);
                    }
                    if (has_dot) break;
                }
                free(base);
            }
        }
        if (semi == NULL) break;
        p = semi + 1;
    }
    return JR_ERR_NOT_FOUND;
}

typedef struct WinReaderArg {
    HANDLE h;
    PByteBuf* buf;
    HANDLE evOverflow;
    HANDLE evError;
    volatile LONG stop; /* set by the reaper when cancellation cannot unblock */
} WinReaderArg;

static DWORD WINAPI win_reader_main(LPVOID pv) {
    WinReaderArg* a = (WinReaderArg*)pv;
    unsigned char tmp[65536];
    for (;;) {
        DWORD n = 0;
        int r;
        if (InterlockedCompareExchange(&a->stop, 0, 0) != 0) break;
        if (!ReadFile(a->h, tmp, (DWORD)sizeof(tmp), &n, NULL)) {
            DWORD e = GetLastError();
            if (e == ERROR_BROKEN_PIPE || e == ERROR_HANDLE_EOF ||
                e == ERROR_OPERATION_ABORTED || e == ERROR_INVALID_HANDLE) {
                break;
            }
            SetEvent(a->evError);
            break;
        }
        if (n == 0) break;
        r = pbuf_append_limited(a->buf, tmp, (size_t)n,
                                (size_t)J_PROC_MAX_CAPTURE_BYTES);
        if (r == 1) {
            SetEvent(a->evOverflow);
            break;
        }
        if (r == 2) {
            SetEvent(a->evError);
            break;
        }
    }
    CloseHandle(a->h);
    return 0;
}

typedef struct WinWriterArg {
    HANDLE h;
    const unsigned char* data;
    size_t len;
    HANDLE evError;
    volatile LONG stop; /* set by the reaper when cancellation cannot unblock */
} WinWriterArg;

static DWORD WINAPI win_writer_main(LPVOID pv) {
    WinWriterArg* a = (WinWriterArg*)pv;
    size_t off = 0;
    while (off < a->len) {
        size_t left = a->len - off;
        DWORD chunk = (DWORD)(left > 65536u ? 65536u : left);
        DWORD written = 0;
        if (InterlockedCompareExchange(&a->stop, 0, 0) != 0) break;
        if (!WriteFile(a->h, a->data + off, chunk, &written, NULL)) {
            DWORD e = GetLastError();
            if (e == ERROR_BROKEN_PIPE || e == ERROR_NO_DATA ||
                e == ERROR_OPERATION_ABORTED || e == ERROR_INVALID_HANDLE) {
                break;
            }
            SetEvent(a->evError);
            break;
        }
        if (written == 0) break;
        off += (size_t)written;
    }
    CloseHandle(a->h);
    return 0;
}

typedef struct WinPumpIn {
    HANDLE hProcess;
    HANDLE thOut;
    HANDLE thErr;
    HANDLE thWriter;
    volatile LONG* stOut;
    volatile LONG* stErr;
    volatile LONG* stWriter;
    HANDLE evOverflow;
    HANDLE evError;
    uint64_t timeout_ms;
    PByteBuf* outb;
    PByteBuf* errb;
} WinPumpIn;

/* Reap one Win32 worker thread.  A worker may be blocked in a synchronous
 * ReadFile/WriteFile (CancelSynchronousIo unblocks it with
 * ERROR_OPERATION_ABORTED, which the loop treats as a normal end), or it may
 * be between two calls where there is nothing to cancel: in that case set
 * the worker's stop flag so it exits at the top of its loop instead of
 * blocking again.  Repeated cancel+stop+wait closes the theoretical window
 * where a thread outlived WinReaderArg/WinWriterArg (R-F4).  grace_ms is
 * the initial patience before the first cancellation attempt. */
static void win_worker_join(HANDLE th, volatile LONG* stop, DWORD grace_ms) {
    int i;
    if (th == NULL) return;
    if (WaitForSingleObject(th, grace_ms) == WAIT_OBJECT_0) return;
    for (i = 0; i < 20; ++i) {
        if (!CancelSynchronousIo(th) && stop != NULL) {
            InterlockedExchange(stop, 1);
        }
        if (WaitForSingleObject(th, 250) == WAIT_OBJECT_0) return;
    }
    (void)WaitForSingleObject(th, 5000);
}

/* Wait for the process / overflow / I/O error with a monotonic deadline
 * (GetTickCount64); on normal exit drain both capture streams; on timeout,
 * overflow or I/O error terminate the direct child, reap it, give the
 * readers a bounded grace, cancel any still-blocked synchronous I/O and
 * join all threads.  All handles in *p are closed before returning. */
static JResult win_pump(WinPumpIn* p, RtfProcResult* res) {
    JResult rc = JR_ERR_IO;
    HANDLE wh[3];
    ULONGLONG start = GetTickCount64();
    DWORD wr = WAIT_FAILED;
    int timed_out = 0, overflow = 0, ioerr = 0;
    DWORD code = 0;
    wh[0] = p->hProcess;
    wh[1] = p->evOverflow;
    wh[2] = p->evError;
    for (;;) {
        DWORD wms;
        if (p->timeout_ms == 0) {
            wms = INFINITE;
        } else {
            ULONGLONG now = GetTickCount64();
            ULONGLONG el = now - start;
            if (el >= p->timeout_ms) {
                timed_out = 1;
                break;
            }
            {
                ULONGLONG rem = p->timeout_ms - el;
                wms = rem > (ULONGLONG)0x7FFFFFFEu ? INFINITE : (DWORD)rem;
            }
        }
        wr = WaitForMultipleObjects(3, wh, FALSE, wms);
        if (wr == WAIT_OBJECT_0) break;
        if (wr == WAIT_OBJECT_0 + 1) {
            overflow = 1;
            break;
        }
        if (wr == WAIT_OBJECT_0 + 2) {
            ioerr = 1;
            break;
        }
        if (wr == WAIT_TIMEOUT) {
            timed_out = 1;
            break;
        }
        ioerr = 1;
        break;
    }
    if (!timed_out && !overflow && !ioerr) {
        /* Process terminated normally before the deadline: drain both
         * capture streams until EOF (overflow still converts to RANGE). */
        for (;;) {
            HANDLE dh[3];
            DWORD d;
            dh[0] = p->thOut;
            dh[1] = p->thErr;
            dh[2] = p->evOverflow;
            d = WaitForMultipleObjects(3, dh, FALSE, INFINITE);
            if (d == WAIT_OBJECT_0 + 2) {
                overflow = 1;
                break;
            }
            if (d == WAIT_FAILED) {
                ioerr = 1;
                break;
            }
            if (WaitForSingleObject(p->thOut, 0) == WAIT_OBJECT_0 &&
                WaitForSingleObject(p->thErr, 0) == WAIT_OBJECT_0) {
                break;
            }
        }
        /* The stdin writer's remaining work is irrelevant once the child is
         * gone (EPIPE is tolerated); bound the join so a grandchild that
         * inherited the stdin read end cannot hang the normal path. */
        win_worker_join(p->thWriter, p->stWriter, 5000);
        /* R-F2: reader/writer I/O errors reported while the process was
         * exiting (after the drain loop) must be HostIO, never a partial
         * success.  Both readers have exited here, and the writer was just
         * reaped, so evError is final for this run. */
        if (!overflow && !ioerr &&
            WaitForSingleObject(p->evError, 0) == WAIT_OBJECT_0) {
            ioerr = 1;
        }
        if (!overflow && !ioerr) {
            if (!GetExitCodeProcess(p->hProcess, &code)) ioerr = 1;
        }
    }
    if (timed_out || overflow || ioerr) {
        (void)TerminateProcess(p->hProcess, 1);
        (void)WaitForSingleObject(p->hProcess, 5000);
        {
            HANDLE rh[2];
            rh[0] = p->thOut;
            rh[1] = p->thErr;
            (void)WaitForMultipleObjects(2, rh, TRUE, 200);
        }
        win_worker_join(p->thOut, p->stOut, 0);
        win_worker_join(p->thErr, p->stErr, 0);
        win_worker_join(p->thWriter, p->stWriter, 0);
        if (timed_out && !overflow && !ioerr) {
            if (WaitForSingleObject(p->evOverflow, 0) == WAIT_OBJECT_0) {
                overflow = 1;
            } else if (WaitForSingleObject(p->evError, 0) == WAIT_OBJECT_0) {
                ioerr = 1;
            }
        }
        if (overflow) {
            rc = JR_ERR_RANGE;
        } else if (ioerr) {
            rc = JR_ERR_IO;
        } else {
            rc = JR_OK;
            res->exit_code = -1;
            res->timed_out = 1;
        }
    } else {
        rc = JR_OK;
        res->exit_code = (int64_t)(uint32_t)code;
        res->timed_out = 0;
    }
    (void)CloseHandle(p->thOut);
    (void)CloseHandle(p->thErr);
    (void)CloseHandle(p->thWriter);
    (void)CloseHandle(p->evOverflow);
    (void)CloseHandle(p->evError);
    (void)CloseHandle(p->hProcess);
    return rc;
}

static JResult win_run(ProcReq* r, RtfProcResult* res) {
    JResult rc = JR_ERR_IO;
    wchar_t** wargv = NULL;
    wchar_t* wcwd = NULL;
    wchar_t* effcwd = NULL;
    wchar_t* parentcwd = NULL;
    wchar_t* wpath_env = NULL;
    wchar_t* sel = NULL;
    wchar_t* cmdline = NULL;
    wchar_t* envblock = NULL;
    wchar_t* wtmp = NULL;
    ProcEnvSort* sorted = NULL;
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL;
    HANDLE err_r = NULL, err_w = NULL;
    HANDLE hProcess = NULL, hThread = NULL;
    HANDLE evOverflow = NULL, evError = NULL;
    HANDLE thOut = NULL, thErr = NULL, thWriter = NULL;
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    PByteBuf outb;
    PByteBuf errb;
    WinReaderArg rout;
    WinReaderArg rerr;
    WinWriterArg wwr;
    int process_created = 0;
    size_t i;

    memset(&outb, 0, sizeof(outb));
    memset(&errb, 0, sizeof(errb));
    memset(&rout, 0, sizeof(rout));
    memset(&rerr, 0, sizeof(rerr));
    memset(&wwr, 0, sizeof(wwr));

    /* ---- argv + command line (frozen quoting algorithm, 4.4) ---- */
    wargv = (wchar_t**)calloc(r->argc + 1u, sizeof(wchar_t*));
    if (wargv == NULL) {
        rc = JR_ERR_IO;
        goto cleanup;
    }
    for (i = 0; i < r->argc; ++i) {
        wargv[i] = w_from_utf8(r->argv[i], r->argv_len[i]);
        if (wargv[i] == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
    }
    {
        size_t total = 0;
        size_t cap = 256;
        wchar_t* buf = (wchar_t*)malloc(cap * sizeof(wchar_t));
        if (buf == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        for (i = 0; i < r->argc; ++i) {
            const wchar_t* a = wargv[i];
            size_t bs = 0;
            size_t k;
            size_t need = wcslen(a) * 2u + 8u;
            if (total + need > cap) {
                wchar_t* nb;
                while (total + need > cap) cap *= 2u;
                nb = (wchar_t*)realloc(buf, cap * sizeof(wchar_t));
                if (nb == NULL) {
                    free(buf);
                    rc = JR_ERR_IO;
                    goto cleanup;
                }
                buf = nb;
            }
            if (i != 0) buf[total++] = L' ';
            buf[total++] = L'"';
            for (k = 0; a[k] != L'\0'; ++k) {
                wchar_t c = a[k];
                if (c == L'\\') {
                    bs += 1;
                } else if (c == L'"') {
                    size_t q;
                    size_t emit = bs * 2u + 1u;
                    if (total + emit + 2u > cap) {
                        while (total + emit + 2u > cap) cap *= 2u;
                        {
                            wchar_t* nb =
                                (wchar_t*)realloc(buf, cap * sizeof(wchar_t));
                            if (nb == NULL) {
                                free(buf);
                                rc = JR_ERR_IO;
                                goto cleanup;
                            }
                            buf = nb;
                        }
                    }
                    for (q = 0; q < emit; ++q) buf[total++] = L'\\';
                    buf[total++] = L'"';
                    bs = 0;
                } else {
                    size_t q;
                    if (total + bs + 1u > cap) {
                        while (total + bs + 1u > cap) cap *= 2u;
                        {
                            wchar_t* nb =
                                (wchar_t*)realloc(buf, cap * sizeof(wchar_t));
                            if (nb == NULL) {
                                free(buf);
                                rc = JR_ERR_IO;
                                goto cleanup;
                            }
                            buf = nb;
                        }
                    }
                    for (q = 0; q < bs; ++q) buf[total++] = L'\\';
                    buf[total++] = c;
                    bs = 0;
                }
            }
            if (total + bs * 2u + 2u > cap) {
                while (total + bs * 2u + 2u > cap) cap *= 2u;
                {
                    wchar_t* nb =
                        (wchar_t*)realloc(buf, cap * sizeof(wchar_t));
                    if (nb == NULL) {
                        free(buf);
                        rc = JR_ERR_IO;
                        goto cleanup;
                    }
                    buf = nb;
                }
            }
            {
                size_t q;
                for (q = 0; q < bs * 2u; ++q) buf[total++] = L'\\';
            }
            buf[total++] = L'"';
        }
        buf[total] = L'\0';
        if (total + 1u > 32767u) {
            free(buf);
            rc = JR_ERR_RANGE;
            goto cleanup;
        }
        cmdline = buf;
    }

    /* ---- cwd: resolve + validate (4.3) ---- */
    parentcwd = win_getcwd();
    if (parentcwd == NULL) {
        rc = JR_ERR_IO;
        goto cleanup;
    }
    if (r->has_cwd) {
        DWORD a;
        wtmp = w_from_utf8(r->cwd, r->cwd_len);
        if (wtmp == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        wcwd = win_fullpath(wtmp);
        if (wcwd == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        a = GetFileAttributesW(wcwd);
        if (a == INVALID_FILE_ATTRIBUTES) {
            DWORD e = GetLastError();
            rc = win_attr_absent_error(e) ? JR_ERR_NOT_FOUND : JR_ERR_IO;
            goto cleanup;
        }
        if ((a & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            rc = JR_ERR_BAD_ARG;
            goto cleanup;
        }
        effcwd = w_dup(wcwd);
    } else {
        effcwd = w_dup(parentcwd);
    }
    if (effcwd == NULL || effcwd[0] == L'\0') {
        rc = JR_ERR_IO;
        goto cleanup;
    }

    /* ---- env block + child PATH (4.3/4.4) ---- */
    if (r->has_env) {
        size_t j;
        size_t total = (r->envc == 0) ? 2u : 1u;
        wchar_t* bp;
        if (r->envc > 0) {
            sorted = (ProcEnvSort*)malloc(r->envc * sizeof(ProcEnvSort));
            if (sorted == NULL) {
                rc = JR_ERR_IO;
                goto cleanup;
            }
            for (j = 0; j < r->envc; ++j) {
                sorted[j].k = r->envk[j];
                sorted[j].n = r->envk_len[j];
                sorted[j].idx = j;
            }
            qsort(sorted, r->envc, sizeof(ProcEnvSort), proc_env_cmp);
        }
        for (j = 0; j < r->envc; ++j) {
            size_t kidx = sorted[j].idx;
            wchar_t* wk = w_from_utf8(r->envk[kidx], r->envk_len[kidx]);
            wchar_t* wv = w_from_utf8(r->envv[kidx], r->envv_len[kidx]);
            size_t kn;
            size_t vn;
            if (wk == NULL || wv == NULL) {
                free(wk);
                free(wv);
                rc = JR_ERR_IO;
                goto cleanup;
            }
            kn = wcslen(wk);
            vn = wcslen(wv);
            if (total + kn + vn + 2u > 32767u) {
                free(wk);
                free(wv);
                rc = JR_ERR_RANGE;
                goto cleanup;
            }
            if (wpath_env == NULL && kn == 4u &&
                proc_ascii_lower((unsigned char)r->envk[kidx][0]) == 'p' &&
                proc_ascii_lower((unsigned char)r->envk[kidx][1]) == 'a' &&
                proc_ascii_lower((unsigned char)r->envk[kidx][2]) == 't' &&
                proc_ascii_lower((unsigned char)r->envk[kidx][3]) == 'h') {
                wpath_env = w_dup(wv);
            }
            free(wk);
            free(wv);
            total += kn + vn + 2u;
        }
        /* Rebuild the block with one pass, using the sorted order. */
        envblock = (wchar_t*)calloc(total, sizeof(wchar_t));
        if (envblock == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        bp = envblock;
        for (j = 0; j < r->envc; ++j) {
            size_t kidx = sorted[j].idx;
            wchar_t* wk = w_from_utf8(r->envk[kidx], r->envk_len[kidx]);
            wchar_t* wv = w_from_utf8(r->envv[kidx], r->envv_len[kidx]);
            size_t kn;
            size_t vn;
            if (wk == NULL || wv == NULL) {
                free(wk);
                free(wv);
                rc = JR_ERR_IO;
                goto cleanup;
            }
            kn = wcslen(wk);
            vn = wcslen(wv);
            memcpy(bp, wk, kn * sizeof(wchar_t));
            bp += kn;
            *bp++ = L'=';
            memcpy(bp, wv, vn * sizeof(wchar_t));
            bp += vn;
            *bp++ = L'\0';
            free(wk);
            free(wv);
        }
        *bp = L'\0';
        free(sorted);
        sorted = NULL;
    } else {
        DWORD n = GetEnvironmentVariableW(L"PATH", NULL, 0);
        if (n > 0) {
            wpath_env = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
            if (wpath_env == NULL) {
                rc = JR_ERR_IO;
                goto cleanup;
            }
            if (GetEnvironmentVariableW(L"PATH", wpath_env, n) == 0) {
                free(wpath_env);
                wpath_env = NULL;
            }
        }
    }

    /* ---- resolve the program (4.4) ---- */
    {
        const wchar_t* w0 = wargv[0];
        if (w_is_device_prefix(w0) || w_is_drive_relative(w0)) {
            rc = JR_ERR_BAD_ARG;
            goto cleanup;
        }
        if (w_is_drive_abs(w0) || w_has_sep(w0)) {
            wchar_t* resolved = w_absolute(effcwd, w0);
            if (resolved == NULL) {
                rc = JR_ERR_IO;
                goto cleanup;
            }
            rc = win_select_path_form(resolved, &sel);
            free(resolved);
            if (rc != JR_OK) goto cleanup;
        } else {
            rc = win_search_path(w0, effcwd, wpath_env, &sel);
            if (rc != JR_OK) goto cleanup;
        }
    }

    /* ---- pipes + process ---- */
    {
        SECURITY_ATTRIBUTES sa;
        STARTUPINFOEXW si;
        PROCESS_INFORMATION pi;
        DWORD flags;
        HANDLE inherit_list[3];
        SIZE_T attr_size = 0;
        wchar_t* lpEnv = r->has_env ? envblock : NULL;
        wchar_t* lpCwd = r->has_cwd ? wcwd : NULL;

        memset(&sa, 0, sizeof(sa));
        sa.nLength = (DWORD)sizeof(sa);
        sa.bInheritHandle = TRUE;
        if (!CreatePipe(&in_r, &in_w, &sa, 0) ||
            !CreatePipe(&out_r, &out_w, &sa, 0) ||
            !CreatePipe(&err_r, &err_w, &sa, 0)) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        /* Only the three child pipe ends may be inherited. */
        if (!SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0)) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        memset(&si, 0, sizeof(si));
        si.StartupInfo.cb = (DWORD)sizeof(STARTUPINFOEXW);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = in_r;
        si.StartupInfo.hStdOutput = out_w;
        si.StartupInfo.hStdError = err_w;
        (void)InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
        attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attr_size);
        if (attrs == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size)) {
            free(attrs);
            attrs = NULL;
            rc = JR_ERR_IO;
            goto cleanup;
        }
        inherit_list[0] = in_r;
        inherit_list[1] = out_w;
        inherit_list[2] = err_w;
        if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       inherit_list, sizeof(inherit_list), NULL,
                                       NULL)) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        si.lpAttributeList = attrs;
        flags = CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT |
                CREATE_NO_WINDOW;
        memset(&pi, 0, sizeof(pi));
        if (!CreateProcessW(sel, cmdline, NULL, NULL, TRUE, flags, lpEnv, lpCwd,
                            &si.StartupInfo, &pi)) {
            DWORD e = GetLastError();
            rc = (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
                     ? JR_ERR_NOT_FOUND
                     : JR_ERR_IO;
            if (attrs != NULL) {
                DeleteProcThreadAttributeList(attrs);
                free(attrs);
                attrs = NULL;
            }
            goto cleanup;
        }
        DeleteProcThreadAttributeList(attrs);
        free(attrs);
        attrs = NULL;
        hProcess = pi.hProcess;
        hThread = pi.hThread;
        process_created = 1;
        /* Parent drops the child ends. */
        (void)CloseHandle(in_r);
        (void)CloseHandle(out_w);
        (void)CloseHandle(err_w);
        in_r = NULL;
        out_w = NULL;
        err_w = NULL;
        (void)CloseHandle(hThread);
        hThread = NULL;
    }

    evOverflow = CreateEventW(NULL, TRUE, FALSE, NULL);
    evError = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (evOverflow == NULL || evError == NULL) {
        rc = JR_ERR_IO;
        goto cleanup;
    }

    /* ---- three worker threads: stdin writer + stdout/stderr readers ---- */
    rout.h = out_r;
    rout.buf = &outb;
    rout.evOverflow = evOverflow;
    rout.evError = evError;
    rout.stop = 0;
    rerr.h = err_r;
    rerr.buf = &errb;
    rerr.evOverflow = evOverflow;
    rerr.evError = evError;
    rerr.stop = 0;
    wwr.h = in_w;
    wwr.data = r->in;
    wwr.len = r->in_len;
    wwr.evError = evError;
    wwr.stop = 0;

    thOut = CreateThread(NULL, 0, win_reader_main, &rout, 0, NULL);
    if (thOut == NULL) {
        rc = JR_ERR_IO;
        goto cleanup;
    }
    out_r = NULL; /* owned by the reader thread now */
    thErr = CreateThread(NULL, 0, win_reader_main, &rerr, 0, NULL);
    if (thErr == NULL) {
        rc = JR_ERR_IO;
        goto cleanup;
    }
    err_r = NULL;
    thWriter = CreateThread(NULL, 0, win_writer_main, &wwr, 0, NULL);
    if (thWriter == NULL) {
        rc = JR_ERR_IO;
        goto cleanup;
    }
    in_w = NULL;

    {
        WinPumpIn pin;
        pin.hProcess = hProcess;
        pin.thOut = thOut;
        pin.thErr = thErr;
        pin.thWriter = thWriter;
        pin.stOut = &rout.stop;
        pin.stErr = &rerr.stop;
        pin.stWriter = &wwr.stop;
        pin.evOverflow = evOverflow;
        pin.evError = evError;
        pin.timeout_ms = r->timeout_ms;
        pin.outb = &outb;
        pin.errb = &errb;
        rc = win_pump(&pin, res);
        process_created = 0;
        hProcess = NULL;
        thOut = NULL;
        thErr = NULL;
        thWriter = NULL;
        evOverflow = NULL;
        evError = NULL;
        if (rc != JR_OK) goto cleanup;
    }

    /* success: hand the capture buffers to the caller */
    if (outb.data == NULL) {
        outb.data = (unsigned char*)malloc(1);
        if (outb.data == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
    }
    if (errb.data == NULL) {
        errb.data = (unsigned char*)malloc(1);
        if (errb.data == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
    }
    res->out = outb.data;
    res->out_len = outb.len;
    res->err = errb.data;
    res->err_len = errb.len;
    outb.data = NULL;
    errb.data = NULL;
    rc = JR_OK;

cleanup:
    if (process_created) {
        /* Failure after CreateProcessW but before the pump took ownership:
         * terminate + reap the direct child before closing the handles. */
        (void)TerminateProcess(hProcess, 1);
        (void)WaitForSingleObject(hProcess, 5000);
        win_worker_join(thOut, &rout.stop, 200);
        win_worker_join(thErr, &rerr.stop, 200);
        win_worker_join(thWriter, &wwr.stop, 200);
    }
    if (thOut != NULL) (void)CloseHandle(thOut);
    if (thErr != NULL) (void)CloseHandle(thErr);
    if (thWriter != NULL) (void)CloseHandle(thWriter);
    if (evOverflow != NULL) (void)CloseHandle(evOverflow);
    if (evError != NULL) (void)CloseHandle(evError);
    if (hProcess != NULL) (void)CloseHandle(hProcess);
    if (hThread != NULL) (void)CloseHandle(hThread);
    if (in_r != NULL) (void)CloseHandle(in_r);
    if (in_w != NULL) (void)CloseHandle(in_w);
    if (out_r != NULL) (void)CloseHandle(out_r);
    if (out_w != NULL) (void)CloseHandle(out_w);
    if (err_r != NULL) (void)CloseHandle(err_r);
    if (err_w != NULL) (void)CloseHandle(err_w);
    if (attrs != NULL) {
        DeleteProcThreadAttributeList(attrs);
        free(attrs);
    }
    free(outb.data);
    free(errb.data);
    if (wargv != NULL) {
        for (i = 0; i < r->argc; ++i) free(wargv[i]);
        free(wargv);
    }
    free(wcwd);
    free(effcwd);
    free(parentcwd);
    free(wpath_env);
    free(sel);
    free(cmdline);
    free(envblock);
    free(wtmp);
    free(sorted);
    return rc;
}

/* ======================================================================== */
/* POSIX                                                                     */
/* ======================================================================== */

#else /* !_WIN32 */

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

static char* p_strdup_n(const char* s, size_t n) {
    char* d = (char*)malloc(n + 1u);
    if (d == NULL) return NULL;
    if (n != 0) memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

static char* p_join(const char* a, const char* b) {
    size_t an = strlen(a);
    size_t bn = strlen(b);
    size_t need = an + bn + 2u;
    char* d = (char*)malloc(need);
    size_t pos = 0;
    if (d == NULL) return NULL;
    if (an != 0) {
        memcpy(d, a, an);
        pos = an;
        if (a[an - 1] != '/') d[pos++] = '/';
    }
    if (bn != 0) memcpy(d + pos, b, bn);
    pos += bn;
    d[pos] = '\0';
    return d;
}

static uint64_t p_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static char* p_getcwd(void) {
    size_t cap = 4096u;
    for (;;) {
        char* b = (char*)malloc(cap);
        if (b == NULL) return NULL;
        if (getcwd(b, cap) != NULL) return b;
        free(b);
        if (errno != ERANGE || cap > ((size_t)1 << 22)) return NULL;
        cap *= 2u;
    }
}

static int p_cloexec(int fd) {
    int f = fcntl(fd, F_GETFD, 0);
    if (f < 0) return -1;
    return fcntl(fd, F_SETFD, f | FD_CLOEXEC);
}

static int p_nonblock(int fd) {
    int f = fcntl(fd, F_GETFL, 0);
    if (f < 0) return -1;
    return fcntl(fd, F_SETFL, f | O_NONBLOCK);
}

static void p_close_fd(int* fd) {
    if (*fd >= 0) {
        (void)close(*fd);
        *fd = -1;
    }
}

/* Resolve argv[0] against the effective cwd and the child PATH (4.4).
 * *sel receives a malloc'd path. */
static JResult p_resolve_program(const ProcReq* r, const char* effcwd,
                                 char** sel) {
    const char* a0 = r->argv[0];
    if (strchr(a0, '/') != NULL) {
        char* resolved;
        struct stat st;
        if (a0[0] == '/') {
            resolved = p_strdup_n(a0, r->argv_len[0]);
        } else {
            char* tmp = p_strdup_n(a0, r->argv_len[0]);
            if (tmp == NULL) return JR_ERR_IO;
            resolved = p_join(effcwd, tmp);
            free(tmp);
        }
        if (resolved == NULL) return JR_ERR_IO;
        if (stat(resolved, &st) != 0) {
            int e = errno;
            free(resolved);
            return (e == ENOENT || e == ENOTDIR) ? JR_ERR_NOT_FOUND : JR_ERR_IO;
        }
        if (S_ISDIR(st.st_mode)) {
            free(resolved);
            return JR_ERR_IO;
        }
        *sel = resolved;
        return JR_OK;
    }
    {
        const char* path = NULL;
        size_t path_len = 0;
        char* path_owned = NULL;
        const char* p;
        if (r->has_env) {
            size_t i;
            for (i = 0; i < r->envc; ++i) {
                if (r->envk_len[i] == 4u && memcmp(r->envk[i], "PATH", 4) == 0) {
                    path = r->envv[i];
                    path_len = r->envv_len[i];
                    break;
                }
            }
            if (path == NULL) return JR_ERR_NOT_FOUND;
            if (path_len == 0 || path[0] == '\0') return JR_ERR_NOT_FOUND;
        } else {
            path_owned = getenv("PATH");
            if (path_owned == NULL || path_owned[0] == '\0') {
                return JR_ERR_NOT_FOUND;
            }
            path = path_owned;
            path_len = strlen(path);
        }
        p = path;
        for (;;) {
            const char* col = (const char*)memchr(p, ':', path + path_len - p);
            size_t rest = (size_t)((path + path_len) - p);
            size_t elen = col != NULL ? (size_t)(col - p) : rest;
            char* dir;
            char* cand;
            struct stat st;
            if (elen == 0) {
                dir = p_strdup_n(effcwd, strlen(effcwd));
            } else {
                char* e = p_strdup_n(p, elen);
                if (e == NULL) return JR_ERR_IO;
                if (e[0] == '/') {
                    dir = e;
                } else {
                    dir = p_join(effcwd, e);
                    free(e);
                }
            }
            if (dir == NULL) return JR_ERR_IO;
            cand = p_join(dir, a0);
            free(dir);
            if (cand == NULL) return JR_ERR_IO;
            if (stat(cand, &st) == 0) {
                if (!S_ISDIR(st.st_mode)) {
                    *sel = cand;
                    return JR_OK;
                }
                free(cand);
            } else {
                int e = errno;
                free(cand);
                if (e != ENOENT && e != ENOTDIR) return JR_ERR_IO;
            }
            if (col == NULL) break;
            p = col + 1;
        }
        return JR_ERR_NOT_FOUND;
    }
}

static void p_reap(pid_t pid, int* status) {
    for (;;) {
        pid_t w = waitpid(pid, status, 0);
        if (w == pid) return;
        if (w < 0 && errno == EINTR) continue;
        return;
    }
}

static int p_wait_status_code(int status) {
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 0;
}

static void p_read_stream(int* fdp, PByteBuf* b, int* overflow, int* ioerr) {
    unsigned char tmp[65536];
    for (;;) {
        ssize_t n = read(*fdp, tmp, sizeof(tmp));
        if (n > 0) {
            int r = pbuf_append_limited(b, tmp, (size_t)n,
                                        (size_t)J_PROC_MAX_CAPTURE_BYTES);
            if (r == 1) {
                *overflow = 1;
                return;
            }
            if (r == 2) {
                /* R-F3: capture-buffer OOM is an I/O-class failure (contract
                 * 4.7: "内存不足导致管道缓冲失败 -> IO"), not the 16 MiB
                 * stream RANGE overflow.  Windows already maps r == 2 to
                 * evError -> IO. */
                *ioerr = 1;
                return;
            }
            continue;
        }
        if (n == 0) {
            p_close_fd(fdp);
            return;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        *ioerr = 1;
        return;
    }
}

static void p_write_stream(int* fdp, const unsigned char* data, size_t len,
                           size_t* off, int* ioerr) {
    for (;;) {
        size_t chunk;
        ssize_t n;
        if (*fdp < 0 || *off >= len) break;
        chunk = len - *off;
        if (chunk > 65536u) chunk = 65536u;
        n = write(*fdp, data + *off, chunk);
        if (n > 0) {
            *off += (size_t)n;
            if (*off == len) p_close_fd(fdp);
            continue;
        }
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            if (errno == EPIPE) {
                p_close_fd(fdp);
                return;
            }
            *ioerr = 1;
            return;
        }
        return;
    }
}

static JResult p_run(ProcReq* r, RtfProcResult* res) {
    JResult rc = JR_ERR_IO;
    char* parentcwd = NULL;
    char* cwdbuf = NULL;
    const char* effcwd = NULL;
    char** cargv = NULL;
    char** cenvp = NULL;
    int cenvp_owned = 0;
    char* sel = NULL;
    int pin[2] = {-1, -1};
    int pout[2] = {-1, -1};
    int perr[2] = {-1, -1};
    int pep[2] = {-1, -1};
    pid_t pid = -1;
    int sigpipe_saved = 0;
    struct sigaction old_pipe;
    struct sigaction ign_pipe;
    struct sigaction dfl_pipe;
    PByteBuf outb;
    PByteBuf errb;
    size_t i;

    memset(&outb, 0, sizeof(outb));
    memset(&errb, 0, sizeof(errb));

    cargv = (char**)calloc(r->argc + 1u, sizeof(char*));
    if (cargv == NULL) {
        rc = JR_ERR_IO;
        goto cleanup;
    }
    for (i = 0; i < r->argc; ++i) {
        cargv[i] = p_strdup_n(r->argv[i], r->argv_len[i]);
        if (cargv[i] == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
    }

    parentcwd = p_getcwd();
    if (parentcwd == NULL) {
        rc = JR_ERR_IO;
        goto cleanup;
    }
    if (r->has_cwd) {
        struct stat st;
        if (r->cwd[0] == '/') {
            cwdbuf = p_strdup_n(r->cwd, r->cwd_len);
        } else {
            char* tmp = p_strdup_n(r->cwd, r->cwd_len);
            if (tmp == NULL) {
                rc = JR_ERR_IO;
                goto cleanup;
            }
            cwdbuf = p_join(parentcwd, tmp);
            free(tmp);
        }
        if (cwdbuf == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        if (stat(cwdbuf, &st) != 0) {
            int e = errno;
            rc = (e == ENOENT || e == ENOTDIR) ? JR_ERR_NOT_FOUND : JR_ERR_IO;
            goto cleanup;
        }
        if (!S_ISDIR(st.st_mode)) {
            rc = JR_ERR_BAD_ARG;
            goto cleanup;
        }
        effcwd = cwdbuf;
    } else {
        effcwd = parentcwd;
    }

    if (r->has_env) {
        cenvp = (char**)calloc(r->envc + 1u, sizeof(char*));
        if (cenvp == NULL) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        cenvp_owned = 1;
        for (i = 0; i < r->envc; ++i) {
            size_t kn = r->envk_len[i];
            size_t vn = r->envv_len[i];
            char* e = (char*)malloc(kn + vn + 2u);
            if (e == NULL) {
                rc = JR_ERR_IO;
                goto cleanup;
            }
            memcpy(e, r->envk[i], kn);
            e[kn] = '=';
            memcpy(e + kn + 1u, r->envv[i], vn);
            e[kn + 1u + vn] = '\0';
            cenvp[i] = e;
        }
    } else {
        cenvp = environ;
    }

    rc = p_resolve_program(r, effcwd, &sel);
    if (rc != JR_OK) goto cleanup;

    /* SIGPIPE is ignored only for this call; the child resets it to SIG_DFL
     * before exec so the ignore disposition never leaks into the child. */
    memset(&ign_pipe, 0, sizeof(ign_pipe));
    ign_pipe.sa_handler = SIG_IGN;
    sigemptyset(&ign_pipe.sa_mask);
    if (sigaction(SIGPIPE, &ign_pipe, &old_pipe) != 0) {
        rc = JR_ERR_IO;
        goto cleanup;
    }
    sigpipe_saved = 1;

    if (pipe(pin) != 0 || pipe(pout) != 0 || pipe(perr) != 0 ||
        pipe(pep) != 0) {
        rc = JR_ERR_IO;
        goto cleanup;
    }
    if (p_cloexec(pin[1]) != 0 || p_cloexec(pout[0]) != 0 ||
        p_cloexec(perr[0]) != 0 || p_cloexec(pep[0]) != 0 ||
        p_cloexec(pep[1]) != 0) {
        rc = JR_ERR_IO;
        goto cleanup;
    }

    pid = fork();
    if (pid < 0) {
        rc = JR_ERR_IO;
        goto cleanup;
    }
    if (pid == 0) {
        /* ---- child: async-signal-safe calls only ---- */
        int errw = pep[1];
        memset(&dfl_pipe, 0, sizeof(dfl_pipe));
        dfl_pipe.sa_handler = SIG_DFL;
        sigemptyset(&dfl_pipe.sa_mask);
        (void)sigaction(SIGPIPE, &dfl_pipe, NULL);
        if (errw <= 2) {
            int ne = fcntl(errw, F_DUPFD_CLOEXEC, 3);
            if (ne >= 0) {
                (void)close(errw);
                errw = ne;
            }
        }
        if (r->has_cwd && chdir(cwdbuf) != 0) {
            int e = errno;
            ssize_t w_ = write(errw, &e, sizeof(e));
            (void)w_;
            _exit(127);
        }
        if (dup2(pin[0], 0) < 0 || dup2(pout[1], 1) < 0 ||
            dup2(perr[1], 2) < 0) {
            int e = errno;
            ssize_t w_ = write(errw, &e, sizeof(e));
            (void)w_;
            _exit(127);
        }
        {
            long mfd = sysconf(_SC_OPEN_MAX);
            int fd;
            if (mfd < 0 || mfd > 65536) mfd = 65536;
            for (fd = 3; fd < (int)mfd; ++fd) {
                if (fd != errw) (void)close(fd);
            }
        }
        errno = 0;
        execve(sel, cargv, cenvp);
        {
            int e = errno;
            ssize_t w_ = write(errw, &e, sizeof(e));
            (void)w_;
        }
        _exit(127);
    }

    /* ---- parent ---- */
    p_close_fd(&pin[0]);
    p_close_fd(&pout[1]);
    p_close_fd(&perr[1]);
    p_close_fd(&pep[1]);

    /* Read the exec-error pipe: EOF = exec succeeded, an int errno = failed. */
    {
        int e = 0;
        size_t got = 0;
        int read_err = 0;
        while (got < sizeof(e)) {
            ssize_t n = read(pep[0], ((char*)&e) + got, sizeof(e) - got);
            if (n > 0) {
                got += (size_t)n;
                continue;
            }
            if (n == 0) break;
            if (errno == EINTR) continue;
            read_err = 1;
            break;
        }
        p_close_fd(&pep[0]);
        if (read_err) {
            rc = JR_ERR_IO;
            goto cleanup;
        }
        if (got > 0) {
            int st = 0;
            p_reap(pid, &st);
            pid = -1;
            rc = (got == sizeof(e) && (e == ENOENT || e == ENOTDIR))
                     ? JR_ERR_NOT_FOUND
                     : JR_ERR_IO;
            goto cleanup;
        }
    }

    if (p_nonblock(pin[1]) != 0 || p_nonblock(pout[0]) != 0 ||
        p_nonblock(perr[0]) != 0) {
        rc = JR_ERR_IO;
        goto cleanup;
    }

    {
        int in_fd = pin[1];
        int out_fd = pout[0];
        int err_fd = perr[0];
        size_t in_off = 0;
        int exited = 0;
        int timed_out = 0;
        int overflow = 0;
        int ioerr = 0;
        int status = 0;
        uint64_t deadline = r->timeout_ms != 0 ? p_now_ms() + r->timeout_ms : 0;

        pin[1] = -1;
        pout[0] = -1;
        perr[0] = -1;
        if (in_fd >= 0 && r->in_len == 0) p_close_fd(&in_fd);

        while (!(exited && out_fd < 0 && err_fd < 0)) {
            struct pollfd pfds[3];
            int nfds = 0;
            int out_i = -1, err_i = -1, in_i = -1;
            int pto;
            int pr;
            int pi;
            if (out_fd >= 0) {
                out_i = nfds;
                pfds[nfds].fd = out_fd;
                pfds[nfds].events = POLLIN;
                pfds[nfds].revents = 0;
                nfds += 1;
            }
            if (err_fd >= 0) {
                err_i = nfds;
                pfds[nfds].fd = err_fd;
                pfds[nfds].events = POLLIN;
                pfds[nfds].revents = 0;
                nfds += 1;
            }
            if (in_fd >= 0 && in_off < r->in_len) {
                in_i = nfds;
                pfds[nfds].fd = in_fd;
                pfds[nfds].events = POLLOUT;
                pfds[nfds].revents = 0;
                nfds += 1;
            }
            if (exited) {
                pto = -1;
            } else if (deadline == 0) {
                pto = 20;
            } else {
                uint64_t now = p_now_ms();
                if (now >= deadline) {
                    timed_out = 1;
                    break;
                }
                pto = (deadline - now) > 20u ? 20 : (int)(deadline - now);
            }
            pr = poll(nfds != 0 ? pfds : NULL, (nfds_t)nfds, pto);
            if (pr < 0) {
                if (errno == EINTR) continue;
                ioerr = 1;
                break;
            }
            for (pi = 0; pi < nfds; ++pi) {
                if (pfds[pi].revents == 0) continue;
                if (pi == out_i) {
                    p_read_stream(&out_fd, &outb, &overflow, &ioerr);
                } else if (pi == err_i) {
                    p_read_stream(&err_fd, &errb, &overflow, &ioerr);
                } else if (pi == in_i) {
                    p_write_stream(&in_fd, r->in, r->in_len, &in_off, &ioerr);
                }
                if (overflow || ioerr) break;
            }
            if (overflow || ioerr) break;
            if (!exited) {
                int st = 0;
                pid_t w = waitpid(pid, &st, WNOHANG);
                if (w == pid) {
                    exited = 1;
                    status = st;
                } else if (w < 0 && errno != EINTR) {
                    ioerr = 1;
                    break;
                }
            }
            if (exited && in_fd >= 0) p_close_fd(&in_fd);
            if (!exited && deadline != 0 && p_now_ms() >= deadline) {
                timed_out = 1;
                break;
            }
        }

        if (overflow || ioerr) {
            p_close_fd(&in_fd);
            p_close_fd(&out_fd);
            p_close_fd(&err_fd);
            if (pid > 0) {
                (void)kill(pid, SIGKILL);
                p_reap(pid, &status);
                pid = -1;
            }
            rc = overflow ? JR_ERR_RANGE : JR_ERR_IO;
            goto cleanup;
        }
        if (timed_out) {
            int st2 = 0;
            uint64_t gend;
            p_close_fd(&in_fd);
            if (pid > 0) {
                (void)kill(pid, SIGKILL);
                p_reap(pid, &st2);
                pid = -1;
                status = st2;
            }
            /* Bounded grace: read whatever already reached the pipes (and
             * anything flushed by the dying direct child), never wait
             * indefinitely for a grandchild holding the write ends. */
            gend = p_now_ms() + 200u;
            for (;;) {
                struct pollfd gp[2];
                int gn = 0;
                int gi_out = -1, gi_err = -1;
                uint64_t now;
                int gto;
                int gr;
                if (out_fd >= 0) {
                    gi_out = gn;
                    gp[gn].fd = out_fd;
                    gp[gn].events = POLLIN;
                    gp[gn].revents = 0;
                    gn += 1;
                }
                if (err_fd >= 0) {
                    gi_err = gn;
                    gp[gn].fd = err_fd;
                    gp[gn].events = POLLIN;
                    gp[gn].revents = 0;
                    gn += 1;
                }
                if (gn == 0) break;
                now = p_now_ms();
                if (now >= gend) break;
                gto = (int)(gend - now);
                if (gto > 200) gto = 200;
                gr = poll(gp, (nfds_t)gn, gto);
                if (gr < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                if (gr == 0) break;
                if (gi_out >= 0 && gp[gi_out].revents != 0) {
                    p_read_stream(&out_fd, &outb, &overflow, &ioerr);
                }
                if (gi_err >= 0 && gp[gi_err].revents != 0) {
                    p_read_stream(&err_fd, &errb, &overflow, &ioerr);
                }
                if (overflow || ioerr) break;
            }
            p_close_fd(&out_fd);
            p_close_fd(&err_fd);
            if (overflow) {
                rc = JR_ERR_RANGE;
                goto cleanup;
            }
            rc = JR_OK;
            res->exit_code = -1;
            res->timed_out = 1;
        } else {
            rc = JR_OK;
            res->exit_code = (int64_t)p_wait_status_code(status);
            res->timed_out = 0;
        }
        if (outb.data == NULL) {
            outb.data = (unsigned char*)malloc(1);
            if (outb.data == NULL) {
                rc = JR_ERR_IO;
                goto cleanup;
            }
        }
        if (errb.data == NULL) {
            errb.data = (unsigned char*)malloc(1);
            if (errb.data == NULL) {
                rc = JR_ERR_IO;
                goto cleanup;
            }
        }
        res->out = outb.data;
        res->out_len = outb.len;
        res->err = errb.data;
        res->err_len = errb.len;
        outb.data = NULL;
        errb.data = NULL;
    }

cleanup:
    if (pid > 0) {
        (void)kill(pid, SIGKILL);
        {
            int st = 0;
            p_reap(pid, &st);
        }
        pid = -1;
    }
    p_close_fd(&pin[0]);
    p_close_fd(&pin[1]);
    p_close_fd(&pout[0]);
    p_close_fd(&pout[1]);
    p_close_fd(&perr[0]);
    p_close_fd(&perr[1]);
    p_close_fd(&pep[0]);
    p_close_fd(&pep[1]);
    if (sigpipe_saved) {
        (void)sigaction(SIGPIPE, &old_pipe, NULL);
    }
    free(outb.data);
    free(errb.data);
    if (cargv != NULL) {
        for (i = 0; i < r->argc; ++i) free(cargv[i]);
        free(cargv);
    }
    if (cenvp_owned && cenvp != NULL) {
        for (i = 0; i < r->envc; ++i) free(cenvp[i]);
        free(cenvp);
    }
    free(parentcwd);
    free(cwdbuf);
    free(sel);
    return rc;
}

#endif /* _WIN32 */

/* ======================================================================== */
/* Public entry                                                              */
/* ======================================================================== */

JResult rtf_proc_run(JState* s, const JValue* args, int bytes_mode,
                     RtfProcResult* res) {
    ProcReq r;
    JResult rc;
    if (s == NULL || args == NULL || res == NULL) return JR_ERR_BAD_TAG;
    memset(res, 0, sizeof(*res));
    rc = proc_build_req(s, args, bytes_mode, &r);
    if (rc != JR_OK) return rc;
#if defined(_WIN32)
    rc = win_run(&r, res);
#else
    rc = p_run(&r, res);
#endif
    proc_req_clear(&r);
    if (rc != JR_OK) memset(res, 0, sizeof(*res));
    return rc;
}
