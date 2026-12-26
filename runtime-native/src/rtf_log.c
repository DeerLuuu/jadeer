/* Runtime Foundations std.log - host state and record writer behind the ten
 * append-only host rows ids 130..139 (contract section 6).
 *
 *   - The logger table lives in JState.rtf_log (lazily calloc'd here,
 *     released by rtf_log_state_release from j_rt_free).  No process-level
 *     mutable state: two JStates never share handles or sinks.
 *   - Handles are positive Jadeer ints: 1 = default logger (stderr, level
 *     "info"), created lazily on the first log.* call; create() takes
 *     2,3,4,... monotonically.  Closed handles are never reused; close()
 *     on an already-closed (but assigned) handle is an idempotent no-op.
 *   - Records are synchronous and single-write: one
 *     j_io_write_stdout/stderr call, or a complete fwrite loop + fflush for
 *     file sinks (binary append mode; LF is never translated on Windows).
 *   - Record bytes (contract 6.6):
 *         <24-char UTC ts> <UPPER LEVEL> <module or "-">: <message><suffix>\n
 *     where suffix is " " + the compact JSON text of a non-empty fields
 *     dictionary (shared json.stringify writer: insertion order, same
 *     escaping/number rules, DAG sharing allowed, rings rejected).
 *   - Filtering (threshold) happens before the clock is read and before
 *     fields are serialized: a filtered record has no side effect and can
 *     never surface a fields serialization error.
 *   - Errors are the frozen bridge codes of contract 6.8 (BAD_ARG /
 *     NOT_FOUND / RANGE / UNSERIALIZABLE / IO); the host bridge builds the
 *     "<invoked builtin>: <code-name>" message from the row name. */

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <share.h>
#endif

#include "rtf_log.h"

#include "host_builtins.h"
#include "rtf_fs_ext.h"
#include "runtime_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Frozen level names (contract 6.4)                                  */
/* ------------------------------------------------------------------ */

#define RTF_LOG_LEVEL_TRACE 0
#define RTF_LOG_LEVEL_DEBUG 1
#define RTF_LOG_LEVEL_INFO 2
#define RTF_LOG_LEVEL_WARN 3
#define RTF_LOG_LEVEL_ERROR 4
#define RTF_LOG_LEVEL_OFF 5

static const char* const rtf_log_level_names[6] = {
    "trace", "debug", "info", "warn", "error", "off"
};

static const char* const rtf_log_level_upper[5] = {
    "TRACE", "DEBUG", "INFO", "WARN", "ERROR"
};

/* Exact lowercase level name -> rank, or -1.  allow_off accepts the sixth
 * threshold-only name "off".  No aliases, no case folding. */
static int rtf_log_level_rank(const char* name, size_t len, int allow_off) {
    int i;
    int limit = allow_off ? 6 : 5;
    if (name == NULL) return -1;
    for (i = 0; i < limit; ++i) {
        size_t n = strlen(rtf_log_level_names[i]);
        if (n == len && (len == 0 || memcmp(rtf_log_level_names[i], name, len) == 0)) {
            return i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* Logger table                                                       */
/* ------------------------------------------------------------------ */

#define RTF_LOG_SINK_STDOUT 0
#define RTF_LOG_SINK_STDERR 1
#define RTF_LOG_SINK_FILE 2

typedef struct RtfLogger {
    int64_t handle;      /* 0 = free slot; otherwise the opaque handle */
    unsigned char sink;  /* RTF_LOG_SINK_* */
    unsigned char level; /* threshold rank 0..5 (5 = off) */
    FILE* file;          /* non-NULL only for an open file sink */
} RtfLogger;

struct RtfLogState {
    RtfLogger loggers[J_LOG_MAX_LOGGERS];
    int live;
    int64_t max_handle;
};

static RtfLogState* rtf_log_state_ensure(JState* s) {
    RtfLogState* st = s->rtf_log;
    if (st == NULL) {
        st = (RtfLogState*)calloc(1u, sizeof *st);
        if (st == NULL) j_rt_oom();
        s->rtf_log = st;
    }
    if (st->max_handle == 0) {
        /* Lazy default logger: handle 1, stderr, threshold "info". */
        RtfLogger* lg = &st->loggers[0];
        lg->handle = 1;
        lg->sink = RTF_LOG_SINK_STDERR;
        lg->level = RTF_LOG_LEVEL_INFO;
        lg->file = NULL;
        st->live = 1;
        st->max_handle = 1;
    }
    return st;
}

static RtfLogger* rtf_log_find(RtfLogState* st, int64_t handle) {
    int i;
    if (handle <= 0) return NULL;
    for (i = 0; i < J_LOG_MAX_LOGGERS; ++i) {
        if (st->loggers[i].handle == handle) return &st->loggers[i];
    }
    return NULL;
}

/* First free slot; only called when live < J_LOG_MAX_LOGGERS. */
static RtfLogger* rtf_log_free_slot(RtfLogState* st) {
    int i;
    for (i = 0; i < J_LOG_MAX_LOGGERS; ++i) {
        if (st->loggers[i].handle == 0) return &st->loggers[i];
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Small dynamic byte buffer for one record                           */
/* ------------------------------------------------------------------ */

typedef struct RtfLogBuf {
    char* data;
    size_t len;
    size_t cap;
} RtfLogBuf;

static void rtf_log_buf_reserve(RtfLogBuf* b, size_t extra) {
    size_t need;
    size_t cap;
    char* grown;
    if (extra > SIZE_MAX - b->len) j_rt_oom();
    need = b->len + extra;
    if (need <= b->cap) return;
    cap = b->cap == 0 ? 128u : b->cap;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap = cap * 2u;
    }
    grown = (char*)realloc(b->data, cap);
    if (grown == NULL) j_rt_oom();
    b->data = grown;
    b->cap = cap;
}

static void rtf_log_buf_append(RtfLogBuf* b, const char* bytes, size_t n) {
    if (n == 0) return;
    rtf_log_buf_reserve(b, n);
    memcpy(b->data + b->len, bytes, n);
    b->len += n;
}

/* ------------------------------------------------------------------ */
/* UTC timestamp (contract 6.6)                                       */
/* ------------------------------------------------------------------ */

void rtf_log_format_utc(int64_t unix_ms, char out[25]) {
    static const char clamp_low[] = "0000-01-01T00:00:00.000Z";
    static const char clamp_high[] = "9999-12-31T23:59:59.999Z";
    int64_t ms = unix_ms % 1000;
    int64_t secs = unix_ms / 1000;
    int64_t days;
    int64_t rem;
    int64_t z;
    int64_t era;
    int64_t doe;
    int64_t yoe;
    int64_t y;
    int64_t doy;
    int64_t mp;
    int64_t d;
    int64_t m;
    int64_t hour;
    int64_t minute;
    int64_t second;

    if (out == NULL) abort();
    if (ms < 0) {
        ms += 1000;
        secs -= 1;
    }
    days = secs / 86400;
    rem = secs % 86400;
    if (rem < 0) {
        rem += 86400;
        days -= 1;
    }
    /* Proleptic Gregorian civil date from days since 1970-01-01
     * (H. Hinnant's civil_from_days; exact for the full int64 range). */
    z = days + 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = y + (m <= 2 ? 1 : 0);

    if (y < 0) {
        memcpy(out, clamp_low, 25u);
        return;
    }
    if (y > 9999) {
        memcpy(out, clamp_high, 25u);
        return;
    }
    hour = rem / 3600;
    minute = (rem % 3600) / 60;
    second = rem % 60;
    /* Pure ASCII manual formatting: no locale, no time zone, no DST. */
    {
        int n = snprintf(out, 25u,
                         "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                         (int)y, (int)m, (int)d, (int)hour, (int)minute,
                         (int)second, (int)ms);
        if (n != 24) abort();
    }
}

/* ------------------------------------------------------------------ */
/* Record writer                                                      */
/* ------------------------------------------------------------------ */

static bool rtf_log_file_write_all(FILE* f, const char* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        size_t n = fwrite(data + off, 1u, len - off, f);
        if (n == 0) return false;
        off += n;
    }
    return true;
}

/* Write one record if it passes the logger threshold.  Every argument's
 * static tag has already been validated by the dispatcher (module/message
 * strings; fields JV_NULL or a dictionary handle). */
static JResult rtf_log_emit(JState* s, RtfLogger* lg, int level,
                            JValue module, JValue message, JValue fields) {
    const char* mod;
    size_t mod_len;
    const char* msg;
    size_t msg_len;
    char* jtext = NULL;
    size_t jlen = 0;
    char ts[25];
    RtfLogBuf b;
    JResult rc = JR_OK;
    int failed;

    if (level < 0 || level > RTF_LOG_LEVEL_ERROR) return JR_ERR_BAD_ARG;
    /* Threshold filter first: no clock read, no fields serialization, no
     * bytes written, and no fields error can escape for a filtered record. */
    if (lg->level == RTF_LOG_LEVEL_OFF || level < (int)lg->level) return JR_OK;

    if (fields.tag != JV_NULL) {
        if (fields.tag != JV_DICT || fields.as.ptr == NULL) return JR_ERR_BAD_TAG;
        if (j_dict_len(s, fields) > 0) {
            rc = rtf_json_compact_text(s, fields, &jtext, &jlen);
            if (rc != JR_OK) return rc; /* nothing written, logger untouched */
        }
    }

    mod = j_string_data(s, module);
    mod_len = j_string_len(s, module);
    msg = j_string_data(s, message);
    msg_len = j_string_len(s, message);

    b.data = NULL;
    b.len = 0;
    b.cap = 0;
    rtf_log_format_utc(j_time_unix_ms(), ts); /* the one clock read */
    rtf_log_buf_append(&b, ts, 24u);
    rtf_log_buf_append(&b, " ", 1u);
    rtf_log_buf_append(&b, rtf_log_level_upper[level],
                       strlen(rtf_log_level_upper[level]));
    rtf_log_buf_append(&b, " ", 1u);
    if (mod_len == 0) {
        rtf_log_buf_append(&b, "-", 1u);
    } else {
        rtf_log_buf_append(&b, mod, mod_len);
    }
    rtf_log_buf_append(&b, ": ", 2u);
    rtf_log_buf_append(&b, msg, msg_len);
    if (jtext != NULL) {
        rtf_log_buf_append(&b, " ", 1u);
        rtf_log_buf_append(&b, jtext, jlen);
    }
    rtf_log_buf_append(&b, "\n", 1u);
    free(jtext);

    failed = 0;
    if (lg->sink == RTF_LOG_SINK_STDOUT) {
        /* One sink call per record with the complete bytes (incl. LF). */
        rc = j_io_write_stdout(s, b.data, b.len);
        if (rc != JR_OK) failed = 1;
    } else if (lg->sink == RTF_LOG_SINK_STDERR) {
        rc = j_io_write_stderr(s, b.data, b.len);
        if (rc != JR_OK) failed = 1;
    } else if (lg->sink == RTF_LOG_SINK_FILE) {
        FILE* f = lg->file;
        if (f == NULL) {
            failed = 1;
        } else {
            if (!rtf_log_file_write_all(f, b.data, b.len)) failed = 1;
            if (fflush(f) != 0) failed = 1;
            if (failed) clearerr(f); /* logger stays open for later attempts */
        }
    } else {
        failed = 1;
    }
    free(b.data);
    return failed ? JR_ERR_IO : JR_OK;
}

/* ------------------------------------------------------------------ */
/* Argument helpers                                                   */
/* ------------------------------------------------------------------ */

static bool rtf_log_is_int(JValue v) {
    return j_value_is_int(v) && !(v.tag == JV_BIGINT && v.as.ptr == NULL);
}

static bool rtf_log_is_string(JValue v) {
    return v.tag == JV_STRING && v.as.ptr != NULL;
}

/* Logger handle JValue -> int64.  Tag mismatch = internal BAD_TAG; an int
 * outside int64 can never be an assigned handle -> BAD_ARG. */
static JResult rtf_log_handle_arg(JState* s, JValue v, int64_t* out) {
    if (!rtf_log_is_int(v)) return JR_ERR_BAD_TAG;
    if (j_value_to_i64(s, v, out) != JR_OK) return JR_ERR_BAD_ARG;
    return JR_OK;
}

/* Open a file sink in binary append mode ("ab").  Returns JR_OK or
 * JR_ERR_NOT_FOUND (missing parent directory / ENOENT) / JR_ERR_IO. */
static JResult rtf_log_open_append(const char* path, size_t path_len,
                                   FILE** out) {
    FILE* f = NULL;
#if defined(_WIN32)
    {
        int wneed;
        wchar_t* wpath;
        DWORD werr;
        if (path_len > (size_t)0x7FFFFFFF) return JR_ERR_BAD_ARG;
        wneed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                    (int)path_len, NULL, 0);
        if (wneed <= 0) return JR_ERR_BAD_ARG;
        wpath = (wchar_t*)malloc(((size_t)wneed + 1u) * sizeof(wchar_t));
        if (wpath == NULL) j_rt_oom();
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                (int)path_len, wpath, wneed) != wneed) {
            free(wpath);
            return JR_ERR_BAD_ARG;
        }
        wpath[wneed] = L'\0';
        errno = 0;
        f = _wfsopen(wpath, L"ab", _SH_DENYNO);
        werr = (f == NULL) ? (DWORD)GetLastError() : 0u;
        free(wpath);
        if (f == NULL) {
            if (errno == ENOENT || werr == ERROR_PATH_NOT_FOUND ||
                werr == ERROR_FILE_NOT_FOUND) {
                return JR_ERR_NOT_FOUND;
            }
            return JR_ERR_IO;
        }
    }
#else
    {
        char* cpath = (char*)malloc(path_len + 1u);
        if (cpath == NULL) j_rt_oom();
        memcpy(cpath, path, path_len);
        cpath[path_len] = '\0';
        errno = 0;
        f = fopen(cpath, "ab");
        free(cpath);
        if (f == NULL) {
            return errno == ENOENT ? JR_ERR_NOT_FOUND : JR_ERR_IO;
        }
    }
#endif
    *out = f;
    return JR_OK;
}

/* ------------------------------------------------------------------ */
/* Dispatch                                                           */
/* ------------------------------------------------------------------ */

JResult rtf_log_dispatch(JState* s, int op, const JValue* args, JValue* out) {
    RtfLogState* st;
    if (s == NULL || out == NULL) abort();
    /* Every log.* call lazily creates the default logger (handle 1). */
    st = rtf_log_state_ensure(s);

    switch (op) {
    case RTF_LOG_OP_DEFAULT_LOGGER:
        /* 1 even after close(1); there is no reset-default API. */
        *out = j_value_int(1);
        return JR_OK;

    case RTF_LOG_OP_CREATE: {
        const char* sink;
        size_t sink_len;
        const char* path;
        size_t path_len;
        const char* level_name;
        size_t level_len;
        int rank;
        int kind;
        FILE* f = NULL;
        RtfLogger* lg;
        JResult rc;
        if (!rtf_log_is_string(args[0]) || !rtf_log_is_string(args[1]) ||
            !rtf_log_is_string(args[2])) {
            return JR_ERR_BAD_TAG;
        }
        sink = j_string_data(s, args[0]);
        sink_len = j_string_len(s, args[0]);
        path = j_string_data(s, args[1]);
        path_len = j_string_len(s, args[1]);
        level_name = j_string_data(s, args[2]);
        level_len = j_string_len(s, args[2]);

        if (sink_len == 6u && memcmp(sink, "stdout", 6u) == 0) {
            kind = RTF_LOG_SINK_STDOUT;
        } else if (sink_len == 6u && memcmp(sink, "stderr", 6u) == 0) {
            kind = RTF_LOG_SINK_STDERR;
        } else if (sink_len == 4u && memcmp(sink, "file", 4u) == 0) {
            kind = RTF_LOG_SINK_FILE;
        } else {
            return JR_ERR_BAD_ARG;
        }
        /* The create level must be one of the six threshold names. */
        rank = rtf_log_level_rank(level_name, level_len, 1);
        if (rank < 0) return JR_ERR_BAD_ARG;

        if (kind == RTF_LOG_SINK_FILE) {
            /* fs path text rule: non-empty, no NUL, <= 4096 bytes. */
            if (!rtf_fs_text_ok(path, path_len)) return JR_ERR_BAD_ARG;
        } else {
            /* stdout/stderr require the empty path. */
            if (path_len != 0u) return JR_ERR_BAD_ARG;
        }

        /* Pure argument validation is complete; only now check the cap. */
        if (st->live >= J_LOG_MAX_LOGGERS) return JR_ERR_RANGE;

        if (kind == RTF_LOG_SINK_FILE) {
            rc = rtf_log_open_append(path, path_len, &f);
            if (rc != JR_OK) return rc;
        }
        lg = rtf_log_free_slot(st);
        if (lg == NULL) {
            /* Defensive: live < J_LOG_MAX_LOGGERS guarantees a free slot. */
            if (f != NULL) (void)fclose(f);
            return JR_ERR_RANGE;
        }
        st->max_handle = st->max_handle + 1;
        lg->handle = st->max_handle;
        lg->sink = (unsigned char)kind;
        lg->level = (unsigned char)rank;
        lg->file = f;
        st->live = st->live + 1;
        *out = j_value_int(lg->handle);
        return JR_OK;
    }

    case RTF_LOG_OP_SET_LEVEL: {
        const char* level_name;
        size_t level_len;
        int rank;
        int64_t handle;
        RtfLogger* lg;
        JResult rc;
        if (!rtf_log_is_string(args[1])) return JR_ERR_BAD_TAG;
        if (!rtf_log_is_int(args[0])) return JR_ERR_BAD_TAG;
        level_name = j_string_data(s, args[1]);
        level_len = j_string_len(s, args[1]);
        rank = rtf_log_level_rank(level_name, level_len, 1);
        if (rank < 0) return JR_ERR_BAD_ARG;
        rc = rtf_log_handle_arg(s, args[0], &handle);
        if (rc != JR_OK) return rc;
        lg = rtf_log_find(st, handle);
        if (lg == NULL) return JR_ERR_BAD_ARG;
        lg->level = (unsigned char)rank;
        *out = j_value_null();
        return JR_OK;
    }

    case RTF_LOG_OP_LOG: {
        const char* level_name;
        size_t level_len;
        int level;
        int64_t handle;
        RtfLogger* lg;
        JResult rc;
        if (!rtf_log_is_int(args[0]) || !rtf_log_is_string(args[1]) ||
            !rtf_log_is_string(args[2]) || !rtf_log_is_string(args[3])) {
            return JR_ERR_BAD_TAG;
        }
        level_name = j_string_data(s, args[1]);
        level_len = j_string_len(s, args[1]);
        /* "off" is a threshold only: not a sendable record level. */
        level = rtf_log_level_rank(level_name, level_len, 0);
        if (level < 0) return JR_ERR_BAD_ARG;
        rc = rtf_log_handle_arg(s, args[0], &handle);
        if (rc != JR_OK) return rc;
        lg = rtf_log_find(st, handle);
        if (lg == NULL) return JR_ERR_BAD_ARG;
        rc = rtf_log_emit(s, lg, level, args[2], args[3], args[4]);
        if (rc != JR_OK) return rc;
        *out = j_value_null();
        return JR_OK;
    }

    case RTF_LOG_OP_TRACE:
    case RTF_LOG_OP_DEBUG:
    case RTF_LOG_OP_INFO:
    case RTF_LOG_OP_WARN:
    case RTF_LOG_OP_ERROR: {
        /* Convenience rows: always the default logger (handle 1), with the
         * fixed level of the invoked row.  Errors carry the row's own name
         * because the host bridge uses the invoked builtin name. */
        RtfLogger* lg;
        JResult rc;
        if (!rtf_log_is_string(args[0]) || !rtf_log_is_string(args[1])) {
            return JR_ERR_BAD_TAG;
        }
        lg = rtf_log_find(st, 1);
        if (lg == NULL) return JR_ERR_BAD_ARG;
        rc = rtf_log_emit(s, lg, op - RTF_LOG_OP_TRACE, args[0], args[1],
                          args[2]);
        if (rc != JR_OK) return rc;
        *out = j_value_null();
        return JR_OK;
    }

    case RTF_LOG_OP_CLOSE: {
        int64_t handle;
        RtfLogger* lg;
        JResult rc;
        bool failed = false;
        if (!rtf_log_is_int(args[0])) return JR_ERR_BAD_TAG;
        rc = rtf_log_handle_arg(s, args[0], &handle);
        if (rc != JR_OK) return rc;
        /* Unknown (never assigned) / <= 0 / beyond the largest assigned
         * handle -> BAD_ARG; an assigned-but-closed handle -> OK no-op. */
        if (handle <= 0 || handle > st->max_handle) return JR_ERR_BAD_ARG;
        lg = rtf_log_find(st, handle);
        if (lg == NULL) {
            *out = j_value_null();
            return JR_OK;
        }
        if (lg->sink == RTF_LOG_SINK_FILE) {
            FILE* f = lg->file;
            if (f != NULL) {
                if (fflush(f) != 0) failed = true;
                if (fclose(f) != 0) failed = true;
            } else {
                failed = true;
            }
            lg->file = NULL;
        }
        /* The slot is released (handle never reused) even when the
         * file flush/close reported a failure: the handle is closed. */
        lg->handle = 0;
        lg->sink = 0;
        lg->level = 0;
        st->live = st->live - 1;
        if (failed) return JR_ERR_IO;
        *out = j_value_null();
        return JR_OK;
    }

    default:
        abort();
    }
}

void rtf_log_state_release(JState* s) {
    RtfLogState* st;
    int i;
    if (s == NULL) return;
    st = s->rtf_log;
    if (st == NULL) return;
    for (i = 0; i < J_LOG_MAX_LOGGERS; ++i) {
        RtfLogger* lg = &st->loggers[i];
        if (lg->handle != 0 && lg->sink == RTF_LOG_SINK_FILE &&
            lg->file != NULL) {
            (void)fclose(lg->file); /* JState teardown: errors are ignored */
            lg->file = NULL;
        }
    }
    free(st);
    s->rtf_log = NULL;
}

int rtf_log_live_count(JState* s) {
    if (s == NULL || s->rtf_log == NULL) return 0;
    return s->rtf_log->live;
}

int64_t rtf_log_max_handle(JState* s) {
    if (s == NULL || s->rtf_log == NULL) return 0;
    return s->rtf_log->max_handle;
}
