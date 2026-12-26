/* Runtime Foundations std.log - C-layer tests for the ten append-only host
 * rows ids 130..139 (log.default_logger .. log.close), contract
 * docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md section 6:
 *
 *   - registry anchors (rows 130..139, counts 148/9/157, ABI 1,
 *     J_HOST_CAP_LOG == 1u<<12, J_LOG_MAX_LOGGERS == 64)
 *   - UTC timestamp formatter (white-box rtf_log_format_utc): epoch, negative
 *     milliseconds, leap day, year 0 clamp, year 10000 / int64 clamp
 *   - default logger: handle 1, lazy creation, stderr sink, threshold
 *     "info"; trace..error convenience rows and explicit log.log
 *   - exact record bytes: "<ts> <LEVEL> <module>: <message><suffix>\n",
 *     module "" -> "-", raw NUL/newline/UTF-8 message bytes, compact JSON
 *     fields in insertion order (nested arrays/objects, escapes, DAG sharing)
 *   - thresholds: all six names, filtering precedes clock/fields (filtered
 *     records never surface a fields error and write nothing), invalid
 *     level names / "off" as a record level -> HostBadArg
 *   - handles: monotonic 1,2,3... never reused after close, idempotent
 *     close of an already closed handle, unknown/<=0 -> HostBadArg,
 *     64-live cap -> HostRange
 *   - create validation: sink names, empty path for stdout/stderr, file
 *     path text rule (empty/NUL/>4096), invalid level, missing parent ->
 *     HostNotFound, directory target -> HostIO
 *   - file sinks: binary append (pre-existing bytes kept, LF only), per
 *     record fflush, two loggers on one file, Unicode path, close idempotent,
 *     JState teardown closes open file sinks
 *   - write failure (injected failing sink) -> HostIO with the invoked
 *     builtin name; logger stays open and works after the sink recovers
 *   - JState isolation of handles / tables / default logger
 *   - GC stress (j_gc_set_stress) over success and failure paths
 *
 * Exact record timestamps are validated structurally (24-char UTC form) and
 * the UTC mapping itself is asserted white-box with fixed inputs; every
 * byte after the timestamp is compared exactly. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "host_builtins.h"
#include "runtime_internal.h"
#include "rtf_log.h"
#include "rtf_fs_ext.h"

/* ---- compile-time anchors (append-only std.log + std.random batch) ---- */

_Static_assert(J_HOST_ABI_VERSION == 1u, "host ABI version stays 1");
_Static_assert(J_HOST_BUILTIN_COUNT == 148u,
               "Runtime Foundations: 100 frozen rows + 12 json + 2 process"
               " + 9 path + 6 fs + 10 log + 9 random");
_Static_assert(J_HOST_CLASS_COUNT == 9u, "no new Host class");
_Static_assert(J_HOST_REGISTRY_SLOTS == 157u, "148 builtins + 9 classes");
_Static_assert(J_HOST_CAP_LOG == (1u << 12), "J_HOST_CAP_LOG bit");
_Static_assert(J_HOST_CAP_RANDOM == (1u << 11), "J_HOST_CAP_RANDOM bit");
_Static_assert(J_HOST_CAP_PATH == (1u << 10), "earlier cap bit unchanged");
_Static_assert(J_HOST_CAP_SIGNAL == (1u << 8), "earlier cap bit unchanged");
_Static_assert(J_LOG_MAX_LOGGERS == 64, "frozen live-logger cap");
_Static_assert(J_PLATFORM_MAX_TEXT_BYTES == 4096, "path text byte rule");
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

/* ---- capture sink (stdout/stderr) ---- */

typedef struct Cap {
    char data[131072];
    size_t len;
    int fail;   /* non-zero: the sink returns JR_ERR_IO */
    int calls;  /* sink invocations (each log record must be exactly one) */
} Cap;

static JResult cap_sink(void* ctx, const char* bytes, size_t len) {
    Cap* c = (Cap*)ctx;
    c->calls++;
    if (c->fail) return JR_ERR_IO;
    if (len > sizeof c->data - c->len) return JR_ERR_IO;
    memcpy(c->data + c->len, bytes, len);
    c->len += len;
    return JR_OK;
}

static void cap_init(Cap* c) {
    memset(c, 0, sizeof *c);
}

/* ---- state / value / call helpers ---- */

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

static JResult callN(JState* s, const char* name, const JValue* args,
                     size_t argc, JValue* out) {
    JValue fn = jfn(s, name);
    return j_function_call(s, fn, args, argc, out);
}

static JResult call0(JState* s, const char* name, JValue* out) {
    return callN(s, name, NULL, 0u, out);
}
static JResult call1(JState* s, const char* name, JValue a, JValue* out) {
    JValue a1[1];
    a1[0] = a;
    return callN(s, name, a1, 1u, out);
}
static JResult call2(JState* s, const char* name, JValue a, JValue b,
                     JValue* out) {
    JValue a2[2];
    a2[0] = a;
    a2[1] = b;
    return callN(s, name, a2, 2u, out);
}
static JResult call3(JState* s, const char* name, JValue a, JValue b, JValue c,
                     JValue* out) {
    JValue a3[3];
    a3[0] = a;
    a3[1] = b;
    a3[2] = c;
    return callN(s, name, a3, 3u, out);
}

/* log.log(handle, level, module, message, fields) */
static JResult emit(JState* s, JValue handle, const char* level, JValue module,
                    JValue message, JValue fields, JValue* out) {
    JValue a[5];
    a[0] = handle;
    a[1] = js(s, level);
    a[2] = module;
    a[3] = message;
    a[4] = fields;
    return callN(s, "log.log", a, 5u, out);
}

/* Convenience row (trace/debug/info/warn/error): module, message, fields. */
static JResult conv(JState* s, const char* name, JValue module,
                    JValue message, JValue fields, JValue* out) {
    return call3(s, name, module, message, fields, out);
}

static JValue dict_put(JState* s, JValue dict, const char* key, JValue value) {
    bool inserted = false;
    CHECK(j_dict_put(s, dict, js(s, key), value, &inserted) == JR_OK);
    return dict;
}

/* Copy a JString's bytes to a malloc'd NUL-terminated C string. */
static char* cstr_of(JState* s, JValue v) {
    size_t n;
    char* p;
    CHECK(v.tag == JV_STRING && v.as.ptr != NULL);
    n = j_string_len(s, v);
    p = (char*)malloc(n + 1u);
    CHECK(p != NULL);
    memcpy(p, j_string_data(s, v), n);
    p[n] = '\0';
    return p;
}

/* ---- timestamp structure / record tail helpers ---- */

static int dig2(const char* p) { return (p[0] - '0') * 10 + (p[1] - '0'); }

/* Parse the record timestamp back to Unix milliseconds (proleptic Gregorian,
 * inverse of the Hinnant civil-from-days mapping).  Used to assert the
 * record time falls in the wall-clock window around the call. */
static int64_t ts_to_epoch_ms(const char* ts) {
    int y = (ts[0] - '0') * 1000 + (ts[1] - '0') * 100 + (ts[2] - '0') * 10 +
            (ts[3] - '0');
    int m = dig2(ts + 5);
    int d = dig2(ts + 8);
    int hh = dig2(ts + 11);
    int mi = dig2(ts + 14);
    int ss = dig2(ts + 17);
    int ms = (ts[20] - '0') * 100 + (ts[21] - '0') * 10 + (ts[22] - '0');
    int yy = y - (m <= 2 ? 1 : 0);
    int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
    int64_t yoe = yy - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    return ((days * 24 + hh) * 60 + mi) * 60 * 1000 + (int64_t)ss * 1000 + ms;
}

static bool ts24_ok(const char* ts) {
    int i;
    int y;
    int mo;
    int d;
    int hh;
    int mi;
    int ss;
    int ms;
    for (i = 0; i < 24; ++i) {
        if (i == 4 || i == 7 || i == 10 || i == 13 || i == 16 || i == 19 ||
            i == 23) {
            continue;
        }
        if (ts[i] < '0' || ts[i] > '9') return false;
    }
    if (ts[4] != '-' || ts[7] != '-' || ts[10] != 'T' || ts[13] != ':' ||
        ts[16] != ':' || ts[19] != '.' || ts[23] != 'Z') {
        return false;
    }
    y = (ts[0] - '0') * 1000 + (ts[1] - '0') * 100 + (ts[2] - '0') * 10 +
        (ts[3] - '0');
    mo = dig2(ts + 5);
    d = dig2(ts + 8);
    hh = dig2(ts + 11);
    mi = dig2(ts + 14);
    ss = dig2(ts + 17);
    ms = (ts[20] - '0') * 100 + (ts[21] - '0') * 10 + (ts[22] - '0');
    if (y < 0 || y > 9999) return false;
    if (mo < 1 || mo > 12 || d < 1 || d > 31) return false;
    if (hh > 23 || mi > 59 || ss > 59 || ms > 999) return false;
    return true;
}

/* The bytes [from, from+24) are a structurally valid UTC timestamp and the
 * rest of the captured buffer is exactly `tail` (which includes the leading
 * space after the timestamp). */
static bool tail_is(const Cap* c, size_t from, const char* tail, size_t tail_len) {
    if (c->len < from + 24u) return false;
    if (c->len - from != 24u + tail_len) return false;
    if (!ts24_ok(c->data + from)) return false;
    return tail_len == 0u || memcmp(c->data + from + 24u, tail, tail_len) == 0;
}

/* True when the whole capture is exactly one record whose post-timestamp
 * bytes equal the C string `tail`. */
static bool one_record(const Cap* c, const char* tail) {
    return tail_is(c, 0u, tail, strlen(tail));
}

/* `name` with argc args must throw cls_name with exactly msg. */
static bool throws_n(JState* s, const char* name, JValue* args, size_t argc,
                     const char* cls_name, const char* msg) {
    size_t mark = j_root_mark(s);
    JValue out = j_value_float(-12345.0);
    JResult rc;
    JValue cls;
    JValue cn;
    JValue m;
    bool ok = true;
    size_t i;
    for (i = 0; i < argc; ++i) j_root_push(s, &args[i]);
    rc = callN(s, name, args, argc, &out);
    if (rc != JR_ERR_THROWN) {
        j_root_restore(s, mark);
        return false;
    }
    CHECK(j_value_is_throwable(out));
    j_root_push(s, &out);
    cls = j_throwable_class(s, out);
    j_root_push(s, &cls);
    cn = j_class_name(s, cls);
    if (j_string_len(s, cn) != strlen(cls_name) ||
        memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) != 0) {
        ok = false;
    }
    m = j_throwable_message(s, out);
    if (ok && (j_string_len(s, m) != strlen(msg) ||
               memcmp(j_string_data(s, m), msg, strlen(msg)) != 0)) {
        ok = false;
    }
    j_root_restore(s, mark);
    if (ok) g_checks++;
    return ok;
}

/* helpers for specific log rows */
static bool emit_throws(JState* s, JValue handle, const char* level, JValue mod,
                        JValue msg, JValue fields, const char* cls,
                        const char* message) {
    JValue a[5];
    a[0] = handle;
    a[1] = js(s, level);
    a[2] = mod;
    a[3] = msg;
    a[4] = fields;
    return throws_n(s, "log.log", a, 5u, cls, message);
}

static bool setlevel_throws(JState* s, JValue handle, JValue level,
                            const char* msg) {
    JValue a[2];
    a[0] = handle;
    a[1] = level;
    return throws_n(s, "log.set_level", a, 2u, "HostBadArg", msg);
}

static bool conv_throws(JState* s, const char* name, JValue mod, JValue msg,
                        JValue fields, const char* cls, const char* message) {
    JValue a[3];
    a[0] = mod;
    a[1] = msg;
    a[2] = fields;
    return throws_n(s, name, a, 3u, cls, message);
}

static JValue big(JState* s, const char* dec) {
    JValue v = j_value_null();
    CHECK(j_bigint_parse(s, dec, strlen(dec), &v) == JR_OK);
    return v;
}

/* ---- group 1: registry anchors ---- */

static void test_registry_anchors(void) {
    static const struct {
        const char* name;
        uint32_t id;
        size_t arity;
        uint32_t caps;
    } want[10] = {
        {"log.default_logger", 130u, 0u, J_HOST_CAP_LOG},
        {"log.create", 131u, 3u, J_HOST_CAP_LOG},
        {"log.set_level", 132u, 2u, J_HOST_CAP_LOG},
        {"log.log", 133u, 5u, J_HOST_CAP_LOG},
        {"log.trace", 134u, 3u, J_HOST_CAP_LOG},
        {"log.debug", 135u, 3u, J_HOST_CAP_LOG},
        {"log.info", 136u, 3u, J_HOST_CAP_LOG},
        {"log.warn", 137u, 3u, J_HOST_CAP_LOG},
        {"log.error", 138u, 3u, J_HOST_CAP_LOG},
        {"log.close", 139u, 1u, J_HOST_CAP_LOG}
    };
    JState* s = new_core_state(false);
    size_t i;
    CHECK(j_host_core_table[0].id == 1u);
    CHECK(strcmp(j_host_core_table[0].name, "fs.read_text") == 0);
    CHECK(j_host_core_table[99].id == 100u);
    CHECK(strcmp(j_host_core_table[99].name, "signal.snapshot") == 0);
    CHECK(j_host_core_table[129].id == 130u);
    CHECK(strcmp(j_host_core_table[129].name, "log.default_logger") == 0);
    for (i = 0; i < 10; ++i) {
        const JHostBuiltinDesc* d = &j_host_core_table[129u + i];
        CHECK(d->id == want[i].id);
        CHECK(strcmp(d->name, want[i].name) == 0);
        CHECK(d->arity == want[i].arity);
        CHECK(d->variadic == false);
        CHECK(d->caps == want[i].caps);
        CHECK(jfn(s, want[i].name).tag == JV_FUNCTION);
        CHECK(j_function_arity(s, jfn(s, want[i].name)) == want[i].arity);
        CHECK(!j_function_is_variadic(s, jfn(s, want[i].name)));
    }
    j_rt_free(s);
    printf("rtf_log registry anchors: OK\n");
}

/* ---- group 2: UTC timestamp formatter (white-box) ---- */

static void ts_is(int64_t unix_ms, const char* want) {
    char buf[25];
    memset(buf, '?', sizeof buf);
    rtf_log_format_utc(unix_ms, buf);
    CHECK(buf[24] == '\0');
    if (memcmp(buf, want, 24u) != 0 || want[24] != '\0') {
        fprintf(stderr, "utc mismatch for %lld: got [%s] want [%s]\n",
                (long long)unix_ms, buf, want);
        exit(1);
    }
    g_checks++;
}

static void test_utc_formatter(void) {
    ts_is(0, "1970-01-01T00:00:00.000Z");
    ts_is(1, "1970-01-01T00:00:00.001Z");
    ts_is(999, "1970-01-01T00:00:00.999Z");
    ts_is(1000, "1970-01-01T00:00:01.000Z");
    ts_is(-1, "1969-12-31T23:59:59.999Z");
    ts_is(-1000, "1969-12-31T23:59:59.000Z");
    ts_is(-1001, "1969-12-31T23:59:58.999Z");
    ts_is(951782400000LL, "2000-02-29T00:00:00.000Z");      /* leap day */
    ts_is(951782400001LL, "2000-02-29T00:00:00.001Z");
    ts_is(1700000000123LL, "2023-11-14T22:13:20.123Z");
    ts_is(1766666096789LL, "2025-12-25T12:34:56.789Z");
    ts_is(1766666096000LL, "2025-12-25T12:34:56.000Z");
    ts_is(253402300799999LL, "9999-12-31T23:59:59.999Z");
    /* year 10000 and beyond clamp to the high sentinel */
    ts_is(253402300800000LL, "9999-12-31T23:59:59.999Z");
    ts_is(INT64_MAX, "9999-12-31T23:59:59.999Z");
    /* year 0000 start is exact; one ms earlier (year -1) clamps low */
    ts_is(-62167219200000LL, "0000-01-01T00:00:00.000Z");
    ts_is(-62167219200001LL, "0000-01-01T00:00:00.000Z");
    ts_is(INT64_MIN, "0000-01-01T00:00:00.000Z");
    /* every timestamp emitted by the formatter must pass the structural
     * validator used by the record helpers */
    {
        char buf[25];
        static const int64_t samples[6] = {0, -1, 1766666096789LL,
                                           253402300799999LL, INT64_MAX,
                                           INT64_MIN};
        int i;
        for (i = 0; i < 6; ++i) {
            rtf_log_format_utc(samples[i], buf);
            OK(strlen(buf) == 24u);
            if (samples[i] >= -62167219200000LL &&
                samples[i] <= 253402300799999LL) {
                OK(ts24_ok(buf));
            }
        }
    }
    printf("rtf_log utc formatter: OK\n");
}

/* ---- group 3: default logger, levels, exact record bytes ---- */

static void test_default_logger_and_format(void) {
    JState* s = new_core_state(false);
    Cap oc;
    Cap ec;
    JValue out = j_value_null();
    size_t before;

    cap_init(&oc);
    cap_init(&ec);
    j_io_set_stdout_sink(s, cap_sink, &oc);
    j_io_set_stderr_sink(s, cap_sink, &ec);
    CHECK(s->rtf_log == NULL); /* lazy: no logger before the first log.* call */

    CHECK(call0(s, "log.default_logger", &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 1);
    CHECK(s->rtf_log != NULL);
    CHECK(rtf_log_live_count(s) == 1);
    CHECK(rtf_log_max_handle(s) == 1);
    /* default: stderr, threshold info */
    CHECK(conv(s, "log.debug", js(s, "app"), js(s, "d"), j_value_null(), &out) ==
          JR_OK);
    OK(ec.len == 0u && oc.len == 0u);

    {
        int64_t t_before = j_time_unix_ms();
        before = ec.len;
        CHECK(conv(s, "log.info", js(s, "app"), js(s, "hello"), j_value_null(),
                   &out) == JR_OK);
        {
            int64_t t_after = j_time_unix_ms();
            int64_t t_rec;
            CHECK(out.tag == JV_NULL);
            OK(tail_is(&ec, before, " INFO app: hello\n", 17u));
            /* L-02/L-10: the 24-char UTC timestamp matches the wall-clock
             * window around the call (same clock as std.time.unix_ms). */
            t_rec = ts_to_epoch_ms(ec.data + before);
            OK(t_rec >= t_before - 1000 && t_rec <= t_after + 1000);
            OK(t_rec == ts_to_epoch_ms(ec.data + before));
        }
    }
    OK(oc.len == 0u);
    OK(ec.calls == 1);

    /* every level through the convenience rows, threshold still info */
    before = ec.len;
    CHECK(conv(s, "log.trace", js(s, "app"), js(s, "t"), j_value_null(), &out) ==
          JR_OK);
    OK(ec.len == before); /* trace filtered */
    before = ec.len;
    CHECK(conv(s, "log.warn", js(s, "app"), js(s, "w"), j_value_null(), &out) ==
          JR_OK);
    OK(tail_is(&ec, before, " WARN app: w\n", 13u));
    before = ec.len;
    CHECK(conv(s, "log.error", js(s, "app"), js(s, "e"), j_value_null(),
               &out) == JR_OK);
    OK(tail_is(&ec, before, " ERROR app: e\n", 14u));
    before = ec.len;
    CHECK(conv(s, "log.debug", js(s, "app"), js(s, "d"), j_value_null(), &out) ==
          JR_OK);
    OK(ec.len == before); /* debug < info -> filtered */

    /* set_level("debug") makes debug visible; explicit log.log uses handle 1 */
    CHECK(call2(s, "log.set_level", j_value_int(1), js(s, "debug"), &out) ==
          JR_OK);
    before = ec.len;
    CHECK(conv(s, "log.debug", js(s, "app"), js(s, "d"), j_value_null(), &out) ==
          JR_OK);
    OK(tail_is(&ec, before, " DEBUG app: d\n", 14u));

    CHECK(call2(s, "log.set_level", j_value_int(1), js(s, "trace"), &out) ==
          JR_OK);
    before = ec.len;
    CHECK(emit(s, j_value_int(1), "trace", js(s, "mod"), js(s, "m"),
               j_value_null(), &out) == JR_OK);
    OK(tail_is(&ec, before, " TRACE mod: m\n", 14u));

    /* fields: compact JSON after one space; insertion order; numbers/bool */
    {
        JValue f = j_dict_new(s);
        size_t mark = j_root_mark(s);
        j_root_push(s, &f);
        dict_put(s, f, "port", j_value_int(8080));
        dict_put(s, f, "ok", j_value_bool(true));
        before = ec.len;
        CHECK(conv(s, "log.info", js(s, "app"), js(s, "listening"), f, &out) ==
              JR_OK);
        OK(tail_is(&ec, before,
                   " INFO app: listening {\"port\":8080,\"ok\":true}\n",
                   strlen(" INFO app: listening {\"port\":8080,\"ok\":true}\n")));
        j_root_restore(s, mark);
    }

    /* empty dictionary is equivalent to null (no suffix) */
    {
        JValue f = j_dict_new(s);
        size_t mark = j_root_mark(s);
        j_root_push(s, &f);
        before = ec.len;
        CHECK(conv(s, "log.info", js(s, "app"), js(s, "empty"), f, &out) ==
              JR_OK);
        OK(tail_is(&ec, before, " INFO app: empty\n",
                   strlen(" INFO app: empty\n")));
        j_root_restore(s, mark);
    }

    /* nested fields: arrays/objects, escapes, unicode, null */
    {
        JValue f = j_dict_new(s);
        JValue arr = j_array_new(s);
        JValue inner = j_dict_new(s);
        JValue str;
        size_t mark = j_root_mark(s);
        static const char want_tail[] =
            " INFO app: nested {\"a\":[1,2,{\"b\":null}],\"e\":{},\"s\":\"x\\ny\\\"z\\\\\",\"u\":\"\xE4\xB8\xAD\"}\n";
        j_root_push(s, &f);
        j_root_push(s, &arr);
        j_root_push(s, &inner);
        str = jsn(s, "x\ny\"z\\", 6u);
        j_root_push(s, &str);
        j_array_push(s, arr, j_value_int(1));
        j_array_push(s, arr, j_value_int(2));
        dict_put(s, inner, "b", j_value_null());
        j_array_push(s, arr, inner);
        dict_put(s, f, "a", arr);
        dict_put(s, f, "e", j_dict_new(s));
        dict_put(s, f, "s", str);
        dict_put(s, f, "u", js(s, "\xE4\xB8\xAD"));
        before = ec.len;
        CHECK(conv(s, "log.info", js(s, "app"), js(s, "nested"), f, &out) ==
              JR_OK);
        OK(tail_is(&ec, before, want_tail, strlen(want_tail)));
        j_root_restore(s, mark);
    }

    /* DAG sharing (same array twice) is serializable: no false cycle */
    {
        JValue f = j_dict_new(s);
        JValue arr = j_array_new(s);
        size_t mark = j_root_mark(s);
        j_root_push(s, &f);
        j_root_push(s, &arr);
        j_array_push(s, arr, j_value_int(1));
        dict_put(s, f, "a", arr);
        dict_put(s, f, "b", arr);
        before = ec.len;
        CHECK(conv(s, "log.info", js(s, "app"), js(s, "dag"), f, &out) == JR_OK);
        OK(tail_is(&ec, before, " INFO app: dag {\"a\":[1],\"b\":[1]}\n",
                   strlen(" INFO app: dag {\"a\":[1],\"b\":[1]}\n")));
        j_root_restore(s, mark);
    }

    /* module == "" renders as "-"; unicode module/message stay raw */
    before = ec.len;
    CHECK(conv(s, "log.info", js(s, ""), js(s, "m"), j_value_null(), &out) ==
          JR_OK);
    OK(tail_is(&ec, before, " INFO -: m\n", 11u));
    before = ec.len;
    CHECK(conv(s, "log.info", js(s, "\xE6\xA8\xA1\xE5\x9D\x97"), js(s, "hi"),
               j_value_null(), &out) == JR_OK);
    {
        static const char t[] = " INFO \xE6\xA8\xA1\xE5\x9D\x97: hi\n";
        OK(tail_is(&ec, before, t, strlen(t)));
    }

    /* message raw bytes: newline stays, NUL stays, no extra escapes; the
     * record still ends with exactly one additional LF */
    before = ec.len;
    CHECK(conv(s, "log.info", js(s, "app"), js(s, "a\nb"), j_value_null(),
               &out) == JR_OK);
    OK(tail_is(&ec, before, " INFO app: a\nb\n", 15u));
    before = ec.len;
    {
        JValue msg = jsn(s, "a\0b", 3u);
        static const char t[] = " INFO app: a\0b\n";
        CHECK(conv(s, "log.info", js(s, "app"), msg, j_value_null(), &out) ==
              JR_OK);
        OK(tail_is(&ec, before, t, sizeof t - 1u));
    }
    before = ec.len;
    CHECK(conv(s, "log.info", js(s, "app"), js(s, ""), j_value_null(), &out) ==
          JR_OK);
    OK(tail_is(&ec, before, " INFO app: \n", 12u));

    /* stdout sink via create: written through the same runtime sink once */
    {
        JValue h = j_value_null();
        size_t oc_before = oc.len;
        CHECK(call3(s, "log.create", js(s, "stdout"), js(s, ""), js(s, "info"),
                    &h) == JR_OK);
        CHECK(h.tag == JV_INT && h.as.i == 2);
        before = ec.len;
        CHECK(emit(s, h, "warn", js(s, "out"), js(s, "to stdout"),
                   j_value_null(), &out) == JR_OK);
        OK(tail_is(&oc, oc_before, " WARN out: to stdout\n",
                   strlen(" WARN out: to stdout\n")));
        OK(oc.calls == 1);
        OK(ec.len == before);
        CHECK(call1(s, "log.close", h, &out) == JR_OK);
    }

    j_rt_free(s);
    printf("rtf_log default logger / record bytes: OK\n");
}

/* ---- group 4: thresholds, invalid level names, validation order ---- */

static void test_levels_and_validation(void) {
    JState* s = new_core_state(false);
    Cap ec;
    JValue out = j_value_null();
    int i;

    cap_init(&ec);
    j_io_set_stderr_sink(s, cap_sink, &ec);
    CHECK(call0(s, "log.default_logger", &out) == JR_OK);

    /* invalid threshold names: exact lowercase only, no aliases */
    {
        static const char* const bad[] = {"INFO", "warning", "err", "fatal",
                                          "critical", " information", "",
                                          "trace ", "offx", "Trace"};
        size_t k;
        for (k = 0; k < sizeof bad / sizeof bad[0]; ++k) {
            JValue a[2];
            a[0] = j_value_int(1);
            a[1] = js(s, bad[k]);
            CHECK(throws_n(s, "log.set_level", a, 2u, "HostBadArg",
                           "log.set_level: bad-arg"));
        }
    }
    /* all six legal thresholds: rank filtering */
    {
        static const char* const names[6] = {"trace", "debug", "info",
                                             "warn",  "error", "off"};
        static const int counts[6] = {5, 4, 3, 2, 1, 0};
        for (i = 0; i < 6; ++i) {
            static const char* const conv_names[5] = {
                "log.trace", "log.debug", "log.info", "log.warn", "log.error"
            };
            int j;
            int emitted = 0;
            CHECK(call2(s, "log.set_level", j_value_int(1), js(s, names[i]),
                        &out) == JR_OK);
            for (j = 0; j < 5; ++j) {
                size_t b = ec.len;
                CHECK(conv(s, conv_names[j], js(s, "m"), js(s, "x"),
                           j_value_null(), &out) == JR_OK);
                if (ec.len != b) emitted++;
            }
            OK(emitted == counts[i]);
        }
    }
    /* restore a visible level for the remaining checks */
    CHECK(call2(s, "log.set_level", j_value_int(1), js(s, "info"), &out) ==
          JR_OK);

    /* log.log level must be one of the five record levels, never "off" */
    CHECK(emit_throws(s, j_value_int(1), "off", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));
    CHECK(emit_throws(s, j_value_int(1), "INFO", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));
    CHECK(emit_throws(s, j_value_int(1), "warning", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));
    CHECK(emit_throws(s, j_value_int(1), "", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));

    /* filtered (level off) still validates handle first */
    CHECK(call2(s, "log.set_level", j_value_int(1), js(s, "off"), &out) ==
          JR_OK);
    CHECK(emit_throws(s, j_value_int(2), "info", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));
    CHECK(emit_throws(s, j_value_int(99), "info", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));
    CHECK(emit_throws(s, j_value_int(0), "info", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));
    CHECK(emit_throws(s, j_value_int(-7), "info", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));
    /* ... and validates the level string even when the threshold hides it */
    CHECK(emit_throws(s, j_value_int(1), "off", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));
    /* a filtered record is not an error and writes nothing */
    {
        size_t b = ec.len;
        CHECK(emit(s, j_value_int(1), "info", js(s, "m"), js(s, "x"),
                   j_value_null(), &out) == JR_OK);
        OK(ec.len == b);
        CHECK(conv(s, "log.error", js(s, "m"), js(s, "x"), j_value_null(),
                   &out) == JR_OK);
        OK(ec.len == b);
    }
    /* handle bigger than int64 (a BigInt) is "beyond max handle" -> BAD_ARG */
    {
        JValue huge = big(s, "18446744073709551617");
        size_t mark = j_root_mark(s);
        j_root_push(s, &huge);
        CHECK(emit_throws(s, huge, "info", js(s, "m"), js(s, "x"),
                          j_value_null(), "HostBadArg", "log.log: bad-arg"));
        CHECK(setlevel_throws(s, huge, js(s, "info"),
                              "log.set_level: bad-arg"));
        j_root_restore(s, mark);
    }
    /* wrong erased tags stay on the internal BAD_TAG channel */
    {
        JValue a[2];
        JValue sentinel = j_value_float(321.5);
        a[0] = js(s, "not an int");
        a[1] = js(s, "info");
        CHECK(callN(s, "log.set_level", a, 2u, &sentinel) == JR_ERR_BAD_TAG);
        CHECK(sentinel.tag == JV_FLOAT && sentinel.as.f == 321.5);
        CHECK(call0(s, "log.default_logger", &sentinel) == JR_OK);
    }
    j_rt_free(s);
    printf("rtf_log levels / validation: OK\n");
}

/* ---- group 5: create validation, handle lifecycle, 64-live cap ---- */

static void test_create_and_handles(void) {
    JState* s = new_core_state(false);
    Cap oc;
    Cap ec;
    JValue out = j_value_null();
    JValue h = j_value_null();
    JValue a[3];
    char* td;
    char pathbuf[1024];

    cap_init(&oc);
    cap_init(&ec);
    j_io_set_stdout_sink(s, cap_sink, &oc);
    j_io_set_stderr_sink(s, cap_sink, &ec);
    CHECK(call0(s, "log.default_logger", &out) == JR_OK);

    /* invalid sink names */
    a[0] = js(s, "STDOUT");
    a[1] = js(s, "");
    a[2] = js(s, "info");
    CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                   "log.create: bad-arg"));
    a[0] = js(s, "std");
    CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                   "log.create: bad-arg"));
    a[0] = js(s, "");
    CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                   "log.create: bad-arg"));

    /* stdout/stderr: path must be exactly "" */
    a[0] = js(s, "stdout");
    a[1] = js(s, "x");
    a[2] = js(s, "info");
    CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                   "log.create: bad-arg"));
    a[0] = js(s, "stderr");
    CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                   "log.create: bad-arg"));
    a[1] = jsn(s, "a\0b", 3u);
    a[0] = js(s, "stderr");
    CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                   "log.create: bad-arg"));

    /* invalid initial level for create (all six names legal, no aliases) */
    a[0] = js(s, "stdout");
    a[1] = js(s, "");
    a[2] = js(s, "INFO");
    CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                   "log.create: bad-arg"));
    a[2] = js(s, "warning");
    CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                   "log.create: bad-arg"));
    a[2] = js(s, "off");
    /* off is legal for create; this one succeeds (handle 2) */
    CHECK(callN(s, "log.create", a, 3u, &h) == JR_OK);
    CHECK(h.tag == JV_INT && h.as.i == 2);
    CHECK(rtf_log_live_count(s) == 2);

    /* several failed create() calls above must not have allocated handles */
    CHECK(rtf_log_max_handle(s) == 2);

    /* file path text rule: empty / NUL / > 4096 -> BAD_ARG */
    {
        a[0] = js(s, "file");
        a[1] = js(s, "");
        a[2] = js(s, "info");
        CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                       "log.create: bad-arg"));
        a[1] = jsn(s, "a\0b", 3u);
        CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                       "log.create: bad-arg"));
        {
            char big[4098];
            JValue bs;
            memset(big, 'x', 4097u);
            big[4097] = '\0';
            bs = jsn(s, big, 4097u);
            a[1] = bs;
            CHECK(throws_n(s, "log.create", a, 3u, "HostBadArg",
                           "log.create: bad-arg"));
            /* the shared fs text rule (rtf_fs_text_ok) is the boundary used:
             * exactly 4096 bytes is text-valid, 4097 is not */
            CHECK(rtf_fs_text_ok(big, 4097u) == false);
            CHECK(rtf_fs_text_ok(big, 4096u) == true);
        }
    }

    /* monotonic handles never reused after close; idempotent close */
    a[0] = js(s, "stdout");
    a[1] = js(s, "");
    a[2] = js(s, "info");
    CHECK(callN(s, "log.create", a, 3u, &h) == JR_OK);
    CHECK(h.as.i == 3);
    CHECK(call1(s, "log.close", h, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(call1(s, "log.close", h, &out) == JR_OK); /* idempotent */
    CHECK(call1(s, "log.close", h, &out) == JR_OK);
    CHECK(callN(s, "log.create", a, 3u, &h) == JR_OK);
    CHECK(h.as.i == 4); /* 3 was closed; never reused */
    CHECK(rtf_log_max_handle(s) == 4);

    /* closed handle: set_level/log/close handling */
    CHECK(setlevel_throws(s, j_value_int(3), js(s, "info"),
                          "log.set_level: bad-arg"));
    CHECK(emit_throws(s, j_value_int(3), "info", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));
    CHECK(call1(s, "log.close", j_value_int(3), &out) == JR_OK); /* no-op */

    /* unknown / <= 0 handles -> HostBadArg (never a no-op for close) */
    {
        static const int64_t bads[3] = {0, -1, 999};
        int i;
        for (i = 0; i < 3; ++i) {
            JValue bh = j_value_int(bads[i]);
            CHECK(throws_n(s, "log.close", &bh, 1u, "HostBadArg",
                           "log.close: bad-arg"));
            CHECK(setlevel_throws(s, bh, js(s, "info"),
                                  "log.set_level: bad-arg"));
            CHECK(emit_throws(s, bh, "info", js(s, "m"), js(s, "x"),
                              j_value_null(), "HostBadArg",
                              "log.log: bad-arg"));
        }
    }

    /* close(1): default handle becomes invalid; default_logger() still 1;
     * close(1) again is an idempotent no-op; convenience rows report their
     * own builtin name */
    CHECK(call1(s, "log.close", j_value_int(1), &out) == JR_OK);
    CHECK(call0(s, "log.default_logger", &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 1);
    CHECK(call1(s, "log.close", j_value_int(1), &out) == JR_OK);
    CHECK(setlevel_throws(s, j_value_int(1), js(s, "info"),
                          "log.set_level: bad-arg"));
    CHECK(conv_throws(s, "log.info", js(s, "m"), js(s, "x"), j_value_null(),
                      "HostBadArg", "log.info: bad-arg"));
    CHECK(conv_throws(s, "log.trace", js(s, "m"), js(s, "x"), j_value_null(),
                      "HostBadArg", "log.trace: bad-arg"));
    CHECK(conv_throws(s, "log.error", js(s, "m"), js(s, "x"), j_value_null(),
                      "HostBadArg", "log.error: bad-arg"));
    CHECK(emit_throws(s, j_value_int(1), "info", js(s, "m"), js(s, "x"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));

    /* missing parent directory -> HostNotFound; directory target -> HostIO */
    {
        JValue tdv = j_value_null();
        CHECK(call0(s, "fs.temp_dir", &tdv) == JR_OK);
        td = cstr_of(s, tdv);
        CHECK(strlen(td) < 900u);
        snprintf(pathbuf, sizeof pathbuf, "%s%cjadeer_rtf_log_no_such_dir_58%cmissing.log",
                 td, (strchr(td, '\\') != NULL) ? '\\' : '/',
                 (strchr(td, '\\') != NULL) ? '\\' : '/');
        a[0] = js(s, "file");
        a[1] = js(s, pathbuf);
        a[2] = js(s, "info");
        CHECK(throws_n(s, "log.create", a, 3u, "HostNotFound",
                       "log.create: not-found"));
        a[1] = js(s, td); /* an existing directory: open must fail as IO */
        CHECK(throws_n(s, "log.create", a, 3u, "HostIO", "log.create: io"));
        free(td);
    }

    /* after closing, create works again; handles keep increasing */
    a[0] = js(s, "stderr");
    a[1] = js(s, "");
    a[2] = js(s, "info");
    CHECK(callN(s, "log.create", a, 3u, &h) == JR_OK);
    CHECK(h.as.i == 5);

    j_rt_free(s);
    printf("rtf_log create / handles: OK\n");
}

/* ---- group 6: filtered records and fields error mapping ---- */

static void test_filter_and_fields_errors(void) {
    JState* s = new_core_state(false);
    Cap ec;
    Cap oc;
    JValue out = j_value_null();
    JValue bad_fields;
    size_t mark = j_root_mark(s);

    cap_init(&ec);
    cap_init(&oc);
    j_io_set_stdout_sink(s, cap_sink, &oc);
    j_io_set_stderr_sink(s, cap_sink, &ec);
    CHECK(call0(s, "log.default_logger", &out) == JR_OK);

    /* fields dict with a non-finite float: unserializable when emitted */
    bad_fields = j_dict_new(s);
    j_root_push(s, &bad_fields);
    dict_put(s, bad_fields, "x", j_value_float(NAN));
    CHECK(emit_throws(s, j_value_int(1), "info", js(s, "app"), js(s, "msg"),
                      bad_fields, "HostUnserializable",
                      "log.log: unserializable"));
    OK(ec.len == 0u); /* nothing written on a formatting failure */
    CHECK(conv_throws(s, "log.info", js(s, "app"), js(s, "msg"), bad_fields,
                      "HostUnserializable", "log.info: unserializable"));
    OK(ec.len == 0u);
    CHECK(conv_throws(s, "log.warn", js(s, "app"), js(s, "msg"), bad_fields,
                      "HostUnserializable", "log.warn: unserializable"));
    OK(ec.len == 0u);
    CHECK(conv_throws(s, "log.error", js(s, "app"), js(s, "msg"), bad_fields,
                      "HostUnserializable", "log.error: unserializable"));
    OK(ec.len == 0u);
    CHECK(ec.calls == 0); /* no sink invocation at all */

    /* +inf too */
    {
        size_t rtf_root_mark_971 = j_root_mark(s);
        JValue f2 = j_dict_new(s);
        j_root_push(s, &f2);
        dict_put(s, f2, "x", j_value_float(INFINITY));
        CHECK(conv_throws(s, "log.warn", js(s, "app"), js(s, "msg"), f2,
                          "HostUnserializable", "log.warn: unserializable"));
        OK(ec.len == 0u);
        j_root_restore(s, rtf_root_mark_971);
    }

    /* unserializable value kinds: Set, Tuple, and a non-String key */
    {
        size_t rtf_root_mark_981 = j_root_mark(s);
        JValue f3 = j_dict_new(s);
        JValue st = j_set_new(s);
        JValue tup;
        JValue tv[2];
        j_root_push(s, &f3);
        j_root_push(s, &st);
        {
            bool inserted = false;
            CHECK(j_set_add(s, st, j_value_int(1), &inserted) == JR_OK);
        }
        dict_put(s, f3, "set", st);
        CHECK(conv_throws(s, "log.info", js(s, "app"), js(s, "msg"), f3,
                          "HostUnserializable", "log.info: unserializable"));
        OK(ec.len == 0u);
        tv[0] = j_value_int(1);
        tv[1] = j_value_int(2);
        tup = j_tuple_new(s, tv, 2u);
        j_root_push(s, &tup);
        {
            size_t rtf_root_mark_1000 = j_root_mark(s);
            JValue f4 = j_dict_new(s);
            j_root_push(s, &f4);
            dict_put(s, f4, "t", tup);
            CHECK(conv_throws(s, "log.info", js(s, "app"), js(s, "msg"), f4,
                              "HostUnserializable", "log.info: unserializable"));
            j_root_restore(s, rtf_root_mark_1000);
        }
        OK(ec.len == 0u);
        {
            size_t rtf_root_mark_1008 = j_root_mark(s);
            /* non-String dictionary key -> HostUnserializable (dynamic) */
            JValue f5 = j_dict_new(s);
            bool inserted = false;
            j_root_push(s, &f5);
            CHECK(j_dict_put(s, f5, j_value_int(7), js(s, "v"), &inserted) ==
                  JR_OK);
            CHECK(conv_throws(s, "log.info", js(s, "app"), js(s, "msg"), f5,
                              "HostUnserializable",
                              "log.info: unserializable"));
            OK(ec.len == 0u);
            j_root_restore(s, rtf_root_mark_1008);
        }
        j_root_restore(s, rtf_root_mark_981);
    }

    /* cyclic fields -> HostUnserializable (not range), nothing written */
    {
        size_t rtf_root_mark_1023 = j_root_mark(s);
        JValue cyc = j_dict_new(s);
        bool inserted = false;
        j_root_push(s, &cyc);
        CHECK(j_dict_put(s, cyc, js(s, "self"), cyc, &inserted) == JR_OK);
        CHECK(emit_throws(s, j_value_int(1), "info", js(s, "app"), js(s, "msg"),
                          cyc, "HostUnserializable",
                          "log.log: unserializable"));
        OK(ec.len == 0u);
        CHECK(conv_throws(s, "log.info", js(s, "app"), js(s, "msg"), cyc,
                          "HostUnserializable", "log.info: unserializable"));
        OK(ec.len == 0u);
        j_root_restore(s, rtf_root_mark_1023);
    }

    /* over-depth fields (> 128) -> HostRange; nothing written */
    {
        size_t rtf_root_mark_1038 = j_root_mark(s);
        JValue v = j_value_int(1);
        JValue f = j_dict_new(s);
        int i;
        j_root_push(s, &f);
        j_root_push(s, &v);
        for (i = 0; i < 130; ++i) {
            JValue a = j_array_new(s);
            j_array_push(s, a, v);
            v = a;
        }
        dict_put(s, f, "a", v);
        CHECK(emit_throws(s, j_value_int(1), "info", js(s, "app"), js(s, "msg"),
                          f, "HostRange", "log.log: range"));
        OK(ec.len == 0u);
        CHECK(conv_throws(s, "log.info", js(s, "app"), js(s, "msg"), f,
                          "HostRange", "log.info: range"));
        OK(ec.len == 0u);
        j_root_restore(s, rtf_root_mark_1038);
    }

    /* filtered records never serialize fields: same bad_fields passes */
    CHECK(call2(s, "log.set_level", j_value_int(1), js(s, "error"), &out) ==
          JR_OK);
    OK(ec.len == 0u);
    CHECK(conv(s, "log.info", js(s, "app"), js(s, "filtered"), bad_fields,
               &out) == JR_OK);
    OK(ec.len == 0u);
    CHECK(emit(s, j_value_int(1), "debug", js(s, "app"), js(s, "filtered"),
               bad_fields, &out) == JR_OK);
    OK(ec.len == 0u);
    /* at/above the threshold the same value is unserializable again */
    CHECK(conv_throws(s, "log.error", js(s, "app"), js(s, "msg"), bad_fields,
                      "HostUnserializable", "log.error: unserializable"));
    OK(ec.len == 0u);
    /* threshold "off": everything filtered, fields never touched */
    CHECK(call2(s, "log.set_level", j_value_int(1), js(s, "off"), &out) ==
          JR_OK);
    CHECK(conv(s, "log.error", js(s, "app"), js(s, "msg"), bad_fields, &out) ==
          JR_OK);
    OK(ec.len == 0u);

    j_root_restore(s, mark);
    j_rt_free(s);
    printf("rtf_log filter / fields errors: OK\n");
}

/* ---- group 7: file sinks ---- */

static char* temp_path(JState* s, const char* prefix) {
    JValue out = j_value_null();
    CHECK(call1(s, "fs.temp_file", js(s, prefix), &out) == JR_OK);
    return cstr_of(s, out);
}

static JValue jpath(JState* s, const char* c) { return js(s, c); }

static JValue read_text_v(JState* s, const char* path) {
    JValue out = j_value_null();
    CHECK(call1(s, "fs.read_text", jpath(s, path), &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    return out;
}

static JValue create_file_logger(JState* s, const char* path, const char* level) {
    JValue out = j_value_null();
    CHECK(call3(s, "log.create", js(s, "file"), jpath(s, path), js(s, level),
                &out) == JR_OK);
    CHECK(out.tag == JV_INT);
    return out;
}

static void remove_path(JState* s, const char* path) {
    JValue out = j_value_null();
    JResult rc = call1(s, "fs.remove", jpath(s, path), &out);
    (void)rc; /* best-effort cleanup */
}

static void test_file_sinks(void) {
    JState* s = new_core_state(false);
    char* path = temp_path(s, "jadeer-rtf-log-");
    JValue h = j_value_null();
    JValue out = j_value_null();
    JValue content;
    size_t n;
    const char* data;
    static const char pre[] = "PRE-EXISTING\n";
    const size_t r_first = 24u + 17u; /* " INFO app: first\n" */
    const size_t r_trace = 24u + 14u; /* " TRACE m: a\nb\n" */
    const size_t r_info = 24u + 13u;  /* " INFO two: A\n" etc. */

    CHECK(call0(s, "log.default_logger", &out) == JR_OK);
    /* pre-existing bytes must be preserved (append mode) */
    CHECK(call2(s, "fs.write_text", jpath(s, path), js(s, pre), &out) == JR_OK);
    h = create_file_logger(s, path, "trace");
    CHECK(h.tag == JV_INT && h.as.i == 2);

    CHECK(emit(s, h, "info", js(s, "app"), js(s, "first"), j_value_null(),
               &out) == JR_OK);
    /* one record appended: PRE + 24 + " INFO app: first\n" */
    content = read_text_v(s, path);
    data = j_string_data(s, content);
    n = j_string_len(s, content);
    OK(n == sizeof pre - 1u + r_first);
    OK(memcmp(data, pre, sizeof pre - 1u) == 0);
    OK(ts24_ok(data + sizeof pre - 1u));
    OK(memcmp(data + sizeof pre - 1u + 24u, " INFO app: first\n", 17u) == 0);

    /* flush is immediate: a second record is visible right after return;
     * message newline stays raw LF in the binary file (no CRLF translation) */
    CHECK(emit(s, h, "trace", js(s, "m"), js(s, "a\nb"), j_value_null(),
               &out) == JR_OK);
    content = read_text_v(s, path);
    data = j_string_data(s, content);
    n = j_string_len(s, content);
    OK(n == sizeof pre - 1u + r_first + r_trace);
    OK(memcmp(data + sizeof pre - 1u + r_first + 24u,
              " TRACE m: a\nb\n", 14u) == 0);
    OK(memchr(data, '\r', n) == NULL);

    /* fields suffix into a file sink */
    {
        JValue f = j_dict_new(s);
        size_t mark = j_root_mark(s);
        static const char tail[] = " WARN app: with {\"k\":[1,2],\"s\":\"v\"}\n";
        j_root_push(s, &f);
        dict_put(s, f, "k", j_array_new(s));
        {
            size_t rtf_root_mark_1164 = j_root_mark(s);
            JValue arr = j_array_new(s);
            j_root_push(s, &arr);
            j_array_push(s, arr, j_value_int(1));
            j_array_push(s, arr, j_value_int(2));
            /* overwrite "k" with the filled array (keeps the first slot) */
            dict_put(s, f, "k", arr);
            j_root_restore(s, rtf_root_mark_1164);
        }
        dict_put(s, f, "s", js(s, "v"));
        CHECK(emit(s, h, "warn", js(s, "app"), js(s, "with"), f, &out) ==
              JR_OK);
        content = read_text_v(s, path);
        data = j_string_data(s, content);
        n = j_string_len(s, content);
        OK(n == sizeof pre - 1u + r_first + r_trace + 24u +
                 strlen(tail));
        OK(memcmp(data + n - strlen(tail), tail, strlen(tail)) == 0);
        j_root_restore(s, mark);
    }

    /* two loggers on the same path append interleaved in call order */
    {
        JValue h2 = create_file_logger(s, path, "info");
        size_t b;
        content = read_text_v(s, path);
        b = j_string_len(s, content);
        CHECK(emit(s, h2, "info", js(s, "two"), js(s, "A"), j_value_null(),
                   &out) == JR_OK);
        CHECK(emit(s, h, "info", js(s, "one"), js(s, "B"), j_value_null(),
                   &out) == JR_OK);
        content = read_text_v(s, path);
        data = j_string_data(s, content);
        n = j_string_len(s, content);
        OK(n == b + r_info + r_info);
        OK(ts24_ok(data + b));
        OK(memcmp(data + b + 24u, " INFO two: A\n", 13u) == 0);
        OK(ts24_ok(data + b + r_info));
        OK(memcmp(data + b + r_info + 24u, " INFO one: B\n", 13u) == 0);
        /* close h2: further records are BAD_ARG; h stays usable */
        CHECK(call1(s, "log.close", h2, &out) == JR_OK);
        CHECK(emit_throws(s, h2, "info", js(s, "two"), js(s, "C"),
                          j_value_null(), "HostBadArg", "log.log: bad-arg"));
        CHECK(call1(s, "log.close", h2, &out) == JR_OK); /* idempotent */
        CHECK(emit(s, h, "info", js(s, "one"), js(s, "C"), j_value_null(),
                   &out) == JR_OK);
        content = read_text_v(s, path);
        data = j_string_data(s, content);
        n = j_string_len(s, content);
        OK(memcmp(data + n - 13u, " INFO one: C\n", 13u) == 0);
    }

    /* close flushes; after close the handle is invalid but bytes stay */
    CHECK(call1(s, "log.close", h, &out) == JR_OK);
    content = read_text_v(s, path);
    n = j_string_len(s, content);
    OK(memcmp(j_string_data(s, content) + n - 13u, " INFO one: C\n", 13u) == 0);
    CHECK(emit_throws(s, h, "info", js(s, "one"), js(s, "D"),
                      j_value_null(), "HostBadArg", "log.log: bad-arg"));
    CHECK(call1(s, "log.close", h, &out) == JR_OK);

    remove_path(s, path);
    free(path);

    /* Unicode path through the wide-API file sink */
    {
        char* upath = temp_path(s, "jadeer-\xE4\xB8\xAD-");
        JValue uh = create_file_logger(s, upath, "info");
        static const char t[] = " INFO u: hi\n";
        CHECK(emit(s, uh, "info", js(s, "u"), js(s, "hi"), j_value_null(),
                   &out) == JR_OK);
        content = read_text_v(s, upath);
        OK(j_string_len(s, content) == 24u + strlen(t));
        OK(ts24_ok(j_string_data(s, content)));
        OK(memcmp(j_string_data(s, content) + 24u, t, strlen(t)) == 0);
        CHECK(call1(s, "log.close", uh, &out) == JR_OK);
        remove_path(s, upath);
        free(upath);
    }

    /* JState teardown closes an open file sink (bytes flushed, file
     * deletable after j_rt_free) */
    {
        JState* s2 = new_core_state(false);
        char* p2 = temp_path(s2, "jadeer-rtf-log-teardown-");
        JValue h3;
        JValue o = j_value_null();
        CHECK(call0(s2, "log.default_logger", &o) == JR_OK);
        h3 = create_file_logger(s2, p2, "info");
        CHECK(emit(s2, h3, "info", js(s2, "t"), js(s2, "bye"), j_value_null(),
                   &o) == JR_OK);
        j_rt_free(s2); /* does not call log.close explicitly */
        {
            FILE* f = fopen(p2, "rb");
            long sz;
            CHECK(f != NULL);
            CHECK(fseek(f, 0, SEEK_END) == 0);
            sz = ftell(f);
            CHECK(sz == (long)(24 + 13));
            fclose(f);
        }
        CHECK(remove(p2) == 0);
        free(p2);
    }

    j_rt_free(s);
    printf("rtf_log file sinks: OK\n");
}

/* ---- group 8: sink write failures -> HostIO, logger stays open ---- */

static void test_io_errors(void) {
    JState* s = new_core_state(false);
    Cap oc;
    Cap ec;
    JValue out = j_value_null();
    JValue h;

    cap_init(&oc);
    cap_init(&ec);
    j_io_set_stdout_sink(s, cap_sink, &oc);
    j_io_set_stderr_sink(s, cap_sink, &ec);
    CHECK(call0(s, "log.default_logger", &out) == JR_OK);

    /* default (stderr) sink failure: the invoked convenience row names it */
    ec.fail = 1;
    CHECK(conv_throws(s, "log.info", js(s, "app"), js(s, "x"), j_value_null(),
                      "HostIO", "log.info: io"));
    CHECK(ec.calls == 1);
    OK(ec.len == 0u);
    CHECK(conv_throws(s, "log.error", js(s, "app"), js(s, "x"),
                      j_value_null(), "HostIO", "log.error: io"));
    CHECK(ec.calls == 2); /* info + error; both reached the failing sink */
    ec.fail = 0;
    CHECK(conv(s, "log.info", js(s, "app"), js(s, "y"), j_value_null(), &out) ==
          JR_OK);
    OK(one_record(&ec, " INFO app: y\n"));
    CHECK(ec.calls == 3);

    /* explicit log.log on a stdout logger: HostIO "log.log: io"; the logger
     * stays open and succeeds once the sink recovers */
    {
        JValue a[3];
        a[0] = js(s, "stdout");
        a[1] = js(s, "");
        a[2] = js(s, "info");
        CHECK(callN(s, "log.create", a, 3u, &h) == JR_OK);
        CHECK(h.tag == JV_INT && h.as.i == 2);
        oc.fail = 1;
        CHECK(emit_throws(s, h, "info", js(s, "app"), js(s, "x"),
                          j_value_null(), "HostIO", "log.log: io"));
        CHECK(oc.calls == 1);
        OK(oc.len == 0u);
        oc.fail = 0;
        CHECK(emit(s, h, "info", js(s, "app"), js(s, "ok"), j_value_null(),
                   &out) == JR_OK);
        OK(one_record(&oc, " INFO app: ok\n"));
        CHECK(oc.calls == 2);
        CHECK(call1(s, "log.close", h, &out) == JR_OK);
    }
    (void)ec.calls;
    j_rt_free(s);
    printf("rtf_log io errors: OK\n");
}

/* ---- group 9: 64-live cap ---- */

static void test_live_cap(void) {
    JState* s = new_core_state(false);
    JValue out = j_value_null();
    int i;
    JValue a[3];
    JValue h = j_value_null();

    CHECK(call0(s, "log.default_logger", &out) == JR_OK);
    a[0] = js(s, "stdout");
    a[1] = js(s, "");
    a[2] = js(s, "info");
    /* default + 63 created = 64 live */
    for (i = 0; i < 63; ++i) {
        CHECK(callN(s, "log.create", a, 3u, &h) == JR_OK);
        CHECK(h.tag == JV_INT && h.as.i == (int64_t)(2 + i));
    }
    CHECK(rtf_log_live_count(s) == 64);
    CHECK(rtf_log_max_handle(s) == 64);
    CHECK(throws_n(s, "log.create", a, 3u, "HostRange", "log.create: range"));
    /* failed create at the cap did not allocate a handle or open a sink */
    CHECK(rtf_log_live_count(s) == 64);
    CHECK(rtf_log_max_handle(s) == 64);
    /* argument validation still wins at the cap (bad args -> BAD_ARG) */
    {
        JValue b[3];
        b[0] = js(s, "nope");
        b[1] = js(s, "");
        b[2] = js(s, "info");
        CHECK(throws_n(s, "log.create", b, 3u, "HostBadArg",
                       "log.create: bad-arg"));
    }
    /* close one -> a slot frees; the next create gets handle 65 (never 64 or
     * the closed handle again) */
    CHECK(call1(s, "log.close", j_value_int(2), &out) == JR_OK);
    CHECK(rtf_log_live_count(s) == 63);
    CHECK(callN(s, "log.create", a, 3u, &h) == JR_OK);
    CHECK(h.as.i == 65);
    CHECK(rtf_log_live_count(s) == 64);
    CHECK(rtf_log_max_handle(s) == 65);
    CHECK(throws_n(s, "log.create", a, 3u, "HostRange", "log.create: range"));
    /* closing the default also frees a slot */
    CHECK(call1(s, "log.close", j_value_int(1), &out) == JR_OK);
    CHECK(rtf_log_live_count(s) == 63);
    CHECK(callN(s, "log.create", a, 3u, &h) == JR_OK);
    CHECK(h.as.i == 66);
    CHECK(rtf_log_live_count(s) == 64);
    /* close everything (the closed default handle 1 stays invalid) */
    /* handle list after the close+create churn: 3..64, 65, 66 are live;
     * 1 and 2 were closed. */
    for (i = 3; i <= 64; ++i) {
        CHECK(call1(s, "log.close", j_value_int((int64_t)i), &out) == JR_OK);
    }
    CHECK(call1(s, "log.close", j_value_int(65), &out) == JR_OK);
    CHECK(call1(s, "log.close", j_value_int(66), &out) == JR_OK);
    CHECK(rtf_log_live_count(s) == 0);
    /* create after closing everything works and still never reuses a number */
    CHECK(callN(s, "log.create", a, 3u, &h) == JR_OK);
    CHECK(h.as.i == 67);
    j_rt_free(s);
    printf("rtf_log 64-live cap: OK\n");
}

/* ---- group 10: two-JState isolation ---- */

static void test_state_isolation(void) {
    JState* a = new_core_state(false);
    JState* b = new_core_state(false);
    Cap ca;
    Cap cb;
    JValue out = j_value_null();
    JValue ha = j_value_null();
    JValue hb = j_value_null();
    JValue args[3];

    cap_init(&ca);
    cap_init(&cb);
    j_io_set_stderr_sink(a, cap_sink, &ca);
    j_io_set_stderr_sink(b, cap_sink, &cb);

    CHECK(call0(a, "log.default_logger", &out) == JR_OK);
    CHECK(call0(b, "log.default_logger", &out) == JR_OK);
    CHECK(a->rtf_log != NULL && b->rtf_log != NULL);
    CHECK(a->rtf_log != b->rtf_log);

    /* set_level on A's default must not affect B's default */
    CHECK(call2(a, "log.set_level", j_value_int(1), js(a, "off"), &out) ==
          JR_OK);
    CHECK(conv(a, "log.info", js(a, "m"), js(a, "A"), j_value_null(), &out) ==
          JR_OK);
    OK(ca.len == 0u);
    CHECK(conv(b, "log.info", js(b, "m"), js(b, "B"), j_value_null(), &out) ==
          JR_OK);
    OK(one_record(&cb, " INFO m: B\n"));
    OK(ca.len == 0u);

    /* handles are per state: A's handle 2 is unknown in B */
    args[0] = js(a, "stdout");
    args[1] = js(a, "");
    args[2] = js(a, "info");
    CHECK(callN(a, "log.create", args, 3u, &ha) == JR_OK);
    CHECK(ha.tag == JV_INT && ha.as.i == 2);
    CHECK(emit_throws(b, ha, "info", js(b, "m"), js(b, "x"), j_value_null(),
                      "HostBadArg", "log.log: bad-arg"));
    CHECK(setlevel_throws(b, ha, js(b, "info"), "log.set_level: bad-arg"));
    CHECK(throws_n(b, "log.close", &ha, 1u, "HostBadArg",
                   "log.close: bad-arg"));
    /* B's own create starts at 2 too (independent handle counter) */
    args[0] = js(b, "stderr");
    args[1] = js(b, "");
    args[2] = js(b, "info");
    CHECK(callN(b, "log.create", args, 3u, &hb) == JR_OK);
    CHECK(hb.tag == JV_INT && hb.as.i == 2);

    /* close A's default does not close B's */
    CHECK(call1(a, "log.close", j_value_int(1), &out) == JR_OK);
    CHECK(conv_throws(a, "log.info", js(a, "m"), js(a, "x"), j_value_null(),
                      "HostBadArg", "log.info: bad-arg"));
    CHECK(conv(b, "log.info", js(b, "m"), js(b, "y"), j_value_null(), &out) ==
          JR_OK);
    {
        size_t bl = cb.len;
        (void)bl;
    }

    j_rt_free(a);
    /* freeing A does not disturb B's logger table or handles */
    CHECK(conv(b, "log.warn", js(b, "m"), js(b, "z"), j_value_null(), &out) ==
          JR_OK);
    CHECK(call1(b, "log.close", hb, &out) == JR_OK);
    j_rt_free(b);
    printf("rtf_log state isolation: OK\n");
}

/* ---- group 11: GC stress ---- */

static void test_gc_stress(void) {
    JState* s = new_core_state(false);
    Cap ec;
    Cap oc;
    JValue out = j_value_null();
    JValue fields = j_dict_new(s);
    JValue bad = j_dict_new(s);
    JValue str = js(s, "value");
    JValue h = j_value_null();
    /* Every GC-visible value used after stress starts is created and rooted
     * while stress is still off.  After that only the rows allocate (their
     * BigInt / throwable results), which is what this group exercises. */
    JValue m_app = js(s, "app");
    JValue m_str = js(s, "stress");
    JValue m_bad = js(s, "bad");
    JValue m_filt = js(s, "filtered");
    JValue m_ostress = js(s, "ostress");
    JValue m_x = js(s, "x");
    JValue m_after = js(s, "after");
    JValue lv_info = js(s, "info");
    JValue lv_debug = js(s, "debug");
    JValue lv_error = js(s, "error");
    JValue lv_bogus = js(s, "bogus");
    JValue c_sink = js(s, "stdout");
    JValue c_empty = js(s, "");
    JValue c_info = js(s, "info");
    JValue args3[3];
    JValue args5[5];
    JValue sl[2];
    size_t mark = j_root_mark(s);
    size_t b;
    int i;

    j_root_push(s, &fields);
    j_root_push(s, &bad);
    j_root_push(s, &str);
    j_root_push(s, &h);
    j_root_push(s, &out);
    j_root_push(s, &m_app);
    j_root_push(s, &m_str);
    j_root_push(s, &m_bad);
    j_root_push(s, &m_filt);
    j_root_push(s, &m_ostress);
    j_root_push(s, &m_x);
    j_root_push(s, &m_after);
    j_root_push(s, &lv_info);
    j_root_push(s, &lv_debug);
    j_root_push(s, &lv_error);
    j_root_push(s, &lv_bogus);
    j_root_push(s, &c_sink);
    j_root_push(s, &c_empty);
    j_root_push(s, &c_info);
    dict_put(s, fields, "k", str);
    dict_put(s, fields, "n", j_value_int(12345));
    dict_put(s, fields, "big", big(s, "123456789012345678901234567890"));
    {
        JValue arr = j_array_new(s);
        /* The root slot is a pointer to the block-scoped `arr`: pair the push
         * with a restore to this inner mark before the block ends, otherwise
         * the root stack keeps a dangling stack pointer for the rest of the
         * stress run (t6 V-F1: ASan stack-use-after-scope in gc_mark_roots). */
        size_t inner = j_root_mark(s);
        j_root_push(s, &arr);
        j_array_push(s, arr, j_value_int(1));
        j_array_push(s, arr, j_value_bool(false));
        j_array_push(s, arr, j_value_null());
        dict_put(s, fields, "a", arr);
        j_root_restore(s, inner);
    }
    dict_put(s, bad, "x", j_value_float(NAN));

    cap_init(&ec);
    cap_init(&oc);
    j_io_set_stdout_sink(s, cap_sink, &oc);
    j_io_set_stderr_sink(s, cap_sink, &ec);
    CHECK(call0(s, "log.default_logger", &out) == JR_OK);
    /* make sure every binding is created before stress starts */
    jfn(s, "log.create");
    jfn(s, "log.log");
    jfn(s, "log.info");
    jfn(s, "log.warn");
    jfn(s, "log.error");
    jfn(s, "log.trace");
    jfn(s, "log.debug");
    jfn(s, "log.set_level");
    jfn(s, "log.close");
    j_gc_set_auto(s, true);
    j_gc_set_stress(s, true);

    /* console sink + fields under a collection on every allocation */
    b = ec.len;
    args3[0] = m_app;
    args3[1] = m_str;
    args3[2] = fields;
    CHECK(callN(s, "log.info", args3, 3u, &out) == JR_OK);
    {
        static const char tail[] =
            " INFO app: stress {\"k\":\"value\",\"n\":12345,\"big\":123456789012345678901234567890,\"a\":[1,false,null]}\n";
        OK(tail_is(&ec, b, tail, strlen(tail)));
    }

    /* stdout handle + explicit log.log under stress */
    args3[0] = c_sink;
    args3[1] = c_empty;
    args3[2] = c_info;
    CHECK(callN(s, "log.create", args3, 3u, &h) == JR_OK);
    CHECK(h.tag == JV_INT && h.as.i == 2);
    b = oc.len;
    args5[0] = h;
    args5[1] = lv_debug;
    args5[2] = m_app;
    args5[3] = m_filt;
    args5[4] = fields;
    CHECK(callN(s, "log.log", args5, 5u, &out) == JR_OK);
    OK(oc.len == b); /* default threshold info -> debug filtered */
    b = oc.len;
    args5[1] = lv_error;
    args5[3] = m_ostress;
    CHECK(callN(s, "log.log", args5, 5u, &out) == JR_OK);
    {
        static const char tail[] =
            " ERROR app: ostress {\"k\":\"value\",\"n\":12345,\"big\":123456789012345678901234567890,\"a\":[1,false,null]}\n";
        OK(tail_is(&oc, b, tail, strlen(tail)));
    }

    /* failure paths under stress: unserializable fields, nothing written */
    {
        b = ec.len;
        args5[0] = j_value_int(1);
        args5[1] = lv_info;
        args5[2] = m_app;
        args5[3] = m_bad;
        args5[4] = bad;
        CHECK(throws_n(s, "log.log", args5, 5u, "HostUnserializable",
                       "log.log: unserializable"));
        OK(ec.len == b);
        args3[0] = m_app;
        args3[1] = m_bad;
        args3[2] = bad;
        CHECK(throws_n(s, "log.info", args3, 3u, "HostUnserializable",
                       "log.info: unserializable"));
        OK(ec.len == b);
    }
    /* bad args under stress: HostBadArg messages stay exact */
    args5[0] = j_value_int(999);
    args5[1] = lv_info;
    args5[2] = m_app;
    args5[3] = m_x;
    args5[4] = fields;
    CHECK(throws_n(s, "log.log", args5, 5u, "HostBadArg",
                   "log.log: bad-arg"));
    args5[0] = j_value_int(1);
    args5[1] = lv_bogus;
    CHECK(throws_n(s, "log.log", args5, 5u, "HostBadArg",
                   "log.log: bad-arg"));
    sl[0] = h;
    sl[1] = lv_bogus;
    CHECK(throws_n(s, "log.set_level", sl, 2u, "HostBadArg",
                   "log.set_level: bad-arg"));

    /* close under stress + a fresh create works and takes the next handle */
    CHECK(call1(s, "log.close", h, &out) == JR_OK);
    args5[0] = h;
    args5[1] = lv_info;
    args5[2] = m_app;
    args5[3] = m_x;
    args5[4] = fields;
    CHECK(throws_n(s, "log.log", args5, 5u, "HostBadArg",
                   "log.log: bad-arg"));
    h = j_value_null();
    args3[0] = c_sink;
    args3[1] = c_empty;
    args3[2] = c_info;
    CHECK(callN(s, "log.create", args3, 3u, &h) == JR_OK);
    CHECK(h.tag == JV_INT && h.as.i == 3);

    /* fields object survived all collections: normal record still exact */
    b = ec.len;
    args3[0] = m_app;
    args3[1] = m_after;
    args3[2] = fields;
    CHECK(callN(s, "log.info", args3, 3u, &out) == JR_OK);
    {
        static const char tail[] =
            " INFO app: after {\"k\":\"value\",\"n\":12345,\"big\":123456789012345678901234567890,\"a\":[1,false,null]}\n";
        OK(tail_is(&ec, b, tail, strlen(tail)));
    }

    j_gc_set_stress(s, false);
    for (i = 0; i < 10; ++i) j_gc_collect(s);
    j_root_restore(s, mark);
    j_rt_free(s);
    printf("rtf_log gc stress: OK\n");
}

/* ---- group 12: repeated records (L-15) and stress records (G-05) ---- */

static void test_many_records(void) {
    JState* s = new_core_state(false);
    char* path = temp_path(s, "jadeer-rtf-log-many-");
    JValue out = j_value_null();
    JValue h = j_value_null();
    JValue content;
    const char* data;
    size_t n;
    size_t i;
    size_t nls = 0;
    static const char tail[] = " INFO m: x\n";
    size_t rec = 24u + sizeof tail - 1u;

    CHECK(call0(s, "log.default_logger", &out) == JR_OK);
    h = create_file_logger(s, path, "trace");
    for (i = 0; i < 10000u; ++i) {
        CHECK(emit(s, h, "info", js(s, "m"), js(s, "x"), j_value_null(),
                   &out) == JR_OK);
    }
    /* the logger table does not grow with the number of records */
    OK(rtf_log_live_count(s) == 2);
    OK(rtf_log_max_handle(s) == 2);
    content = read_text_v(s, path);
    data = j_string_data(s, content);
    n = j_string_len(s, content);
    OK(n == 10000u * rec);
    for (i = 0; i < n; ++i) {
        if (data[i] == '\n') nls++;
    }
    OK(nls == 10000u);
    OK(memchr(data, '\r', n) == NULL);
    for (i = 0; i < 10000u; ++i) {
        CHECK(ts24_ok(data + i * rec));
        CHECK(memcmp(data + i * rec + 24u, tail, rec - 24u) == 0);
    }
    CHECK(call1(s, "log.close", h, &out) == JR_OK);
    remove_path(s, path);
    free(path);
    j_rt_free(s);
    printf("rtf_log repeated records (10000): OK\n");
}

static void test_gc_stress_many_records(void) {
    JState* s = new_core_state(false);
    JValue out = j_value_null();
    JValue h = j_value_null();
    JValue fields = j_dict_new(s);
    JValue msg = js(s, "stress message");
    JValue mod = js(s, "app");
    JValue lv = js(s, "info");
    JValue sink = js(s, "file");
    JValue lvinit = js(s, "trace");
    char* path = temp_path(s, "jadeer-rtf-log-stress-");
    JValue pj = js(s, path);
    JValue args3[3];
    JValue args5[5];
    JValue content = j_value_null();
    size_t mark = j_root_mark(s);
    static const char tail[] =
        " INFO app: stress message {\"n\":1,\"s\":\"v\"}\n";
    size_t rec = 24u + sizeof tail - 1u;
    int i;

    j_root_push(s, &out);
    j_root_push(s, &h);
    j_root_push(s, &fields);
    j_root_push(s, &msg);
    j_root_push(s, &mod);
    j_root_push(s, &lv);
    j_root_push(s, &sink);
    j_root_push(s, &lvinit);
    j_root_push(s, &pj);
    j_root_push(s, &content);
    dict_put(s, fields, "n", j_value_int(1));
    dict_put(s, fields, "s", js(s, "v"));

    CHECK(call0(s, "log.default_logger", &out) == JR_OK);
    args3[0] = sink;
    args3[1] = pj;
    args3[2] = lvinit;
    CHECK(callN(s, "log.create", args3, 3u, &h) == JR_OK);
    CHECK(h.tag == JV_INT && h.as.i == 2);
    jfn(s, "log.log");
    jfn(s, "log.close");
    j_gc_set_auto(s, true);
    j_gc_set_stress(s, true);

    args5[0] = h;
    args5[1] = lv;
    args5[2] = mod;
    args5[3] = msg;
    args5[4] = fields;
    for (i = 0; i < 1000; ++i) {
        CHECK(callN(s, "log.log", args5, 5u, &out) == JR_OK);
    }
    j_gc_set_stress(s, false);

    content = read_text_v(s, path);
    OK(j_string_len(s, content) == 1000u * rec);
    OK(memcmp(j_string_data(s, content) + 1000u * rec - rec + 24u, tail,
              rec - 24u) == 0);
    OK(ts24_ok(j_string_data(s, content) + 1000u * rec - rec));
    OK(rtf_log_live_count(s) == 2);
    OK(rtf_log_max_handle(s) == 2);
    CHECK(call1(s, "log.close", h, &out) == JR_OK);
    remove_path(s, path);
    free(path);
    j_root_restore(s, mark);
    j_rt_free(s);
    printf("rtf_log gc stress records (1000): OK\n");
}

int main(void) {
    test_registry_anchors();
    test_utc_formatter();
    test_default_logger_and_format();
    test_levels_and_validation();
    test_create_and_handles();
    test_filter_and_fields_errors();
    test_file_sinks();
    test_io_errors();
    test_live_cap();
    test_state_isolation();
    test_gc_stress();
    test_many_records();
    test_gc_stress_many_records();
    printf("rtf_log: all groups OK (%d checks)\n", g_checks);
    return 0;
}
