/* t6 independent C-level probe (white box over the PUBLIC runtime API).
 *
 * Independent of the implementers' test_rtf_*.c suites.  It exercises the
 * C-only parts of the contract (NaN/Inf values, non-String-key dictionaries,
 * exact limits, cycles/DAG, ignored-error state of the RNG, GC-root stability,
 * process handle accounting, log GC stress) and re-checks the 48-row host table
 * against Appendix A.  It only includes the frozen public header, plus the
 * internal table declaration for the manifest assertions.
 *
 * Build (Release library):
 *   cl /nologo /W4 /WX /TC /std:c11 /I runtime-native\include /I runtime-native\src ^
 *      tests\runtime_foundations\t6\tools\rtf_t6_probe.c ^
 *      build\t6-runtime-foundations\release\Release\jadeer_rt.lib
 * Run: rtf_t6_probe.exe <rtf_proc_helper.exe>
 */
#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "host_builtins.h"

static int g_pass = 0;
static int g_fail = 0;

static void ck(int cond, const char* label) {
    if (cond) {
        g_pass++;
    } else {
        g_fail++;
        printf("FAIL %s\n", label);
    }
}

static JResult callj(JState* s, const char* name, const JValue* args, size_t argc, JValue* out) {
    JValue fn = j_host_builtin(s, name, strlen(name));
    return j_function_call(s, fn, args, argc, out);
}

static JValue mkstr(JState* s, const char* text) {
    JValue v;
    if (j_string_new(s, text, strlen(text), &v) != JR_OK) {
        printf("FATAL j_string_new failed\n");
        exit(5);
    }
    return v;
}

static int eqstr(JState* s, JValue v, const char* want) {
    size_t n = strlen(want);
    return v.tag == JV_STRING && j_string_len(s, v) == n &&
           (n == 0 || memcmp(j_string_data(s, v), want, n) == 0);
}


static void expect_throw(JState* s, const char* name, const JValue* args, size_t argc,
                         const char* want_cls, const char* want_msg, const char* label) {
    JValue out = j_value_int(777);
    JResult rc = callj(s, name, args, argc, &out);
    int ok = (rc == JR_ERR_THROWN) && j_value_is_throwable(out);
    if (ok) {
        JValue cls = j_throwable_class(s, out);
        JValue cn = j_class_name(s, cls);
        JValue m = j_throwable_message(s, out);
        ok = eqstr(s, cn, want_cls) && eqstr(s, m, want_msg);
    }
    ck(ok, label);
    if (!ok) {
        printf("  expect_throw %s rc=%d want class=%s msg=%s\n", name, (int)rc, want_cls, want_msg);
    }
}

#if defined(_WIN32)
static JResult probe_sink(void* ctx, const char* bytes, size_t len) {
    size_t* n = (size_t*)ctx;
    (void)bytes;
    *n += len;
    return JR_OK;
}
#endif

/* ---------------- Appendix A host table manifest ---------------- */
typedef struct Row {
    unsigned id;
    const char* name;
    unsigned arity;
    unsigned caps;
} Row;

#define CAP_JSON   (1u << 9)
#define CAP_PROC   (1u << 2)
#define CAP_PATH   (1u << 10)
#define CAP_FS     (1u << 0)
#define CAP_LOG    (1u << 12)
#define CAP_RANDOM (1u << 11)

static const Row k_rows[48] = {
    {101, "json.parse", 1, CAP_JSON},
    {102, "json.is_valid", 1, CAP_JSON},
    {103, "json.stringify", 1, CAP_JSON},
    {104, "json.stringify_pretty", 2, CAP_JSON},
    {105, "json.kind", 1, CAP_JSON},
    {106, "json.is_null", 1, CAP_JSON},
    {107, "json.as_bool", 1, CAP_JSON},
    {108, "json.as_int", 1, CAP_JSON},
    {109, "json.as_float", 1, CAP_JSON},
    {110, "json.as_string", 1, CAP_JSON},
    {111, "json.as_array", 1, CAP_JSON},
    {112, "json.as_object", 1, CAP_JSON},
    {113, "proc.run", 5, CAP_PROC},
    {114, "proc.run_bytes", 5, CAP_PROC},
    {115, "path.join", 1, CAP_PATH},
    {116, "path.normalize", 1, CAP_PATH},
    {117, "path.basename", 1, CAP_PATH},
    {118, "path.dirname", 1, CAP_PATH},
    {119, "path.extname", 1, CAP_PATH},
    {120, "path.stem", 1, CAP_PATH},
    {121, "path.is_absolute", 1, CAP_PATH},
    {122, "path.relative", 2, CAP_PATH},
    {123, "path.separator", 0, CAP_PATH},
    {124, "fs.temp_dir", 0, CAP_FS},
    {125, "fs.temp_file", 1, CAP_FS},
    {126, "fs.temp_directory", 1, CAP_FS},
    {127, "fs.walk", 2, CAP_FS},
    {128, "fs.copy_file", 3, CAP_FS},
    {129, "fs.copy_tree", 3, CAP_FS},
    {130, "log.default_logger", 0, CAP_LOG},
    {131, "log.create", 3, CAP_LOG},
    {132, "log.set_level", 2, CAP_LOG},
    {133, "log.log", 5, CAP_LOG},
    {134, "log.trace", 3, CAP_LOG},
    {135, "log.debug", 3, CAP_LOG},
    {136, "log.info", 3, CAP_LOG},
    {137, "log.warn", 3, CAP_LOG},
    {138, "log.error", 3, CAP_LOG},
    {139, "log.close", 1, CAP_LOG},
    {140, "random.seed", 1, CAP_RANDOM},
    {141, "random.randomize", 0, CAP_RANDOM},
    {142, "random.next_u64", 0, CAP_RANDOM},
    {143, "random.next_int", 1, CAP_RANDOM},
    {144, "random.next_range", 2, CAP_RANDOM},
    {145, "random.next_float", 0, CAP_RANDOM},
    {146, "random.next_bool", 0, CAP_RANDOM},
    {147, "random.choice", 1, CAP_RANDOM},
    {148, "random.shuffle", 1, CAP_RANDOM}
};

static void test_table(void) {
    size_t i;
    int ok = 1;
    ck(J_HOST_ABI_VERSION == 1u, "abi-version-1");
    ck(J_HOST_BUILTIN_COUNT == 148u, "builtin-count-148");
    ck(J_HOST_CLASS_COUNT == 9u, "class-count-9");
    ck(J_HOST_REGISTRY_SLOTS == 157u, "registry-slots-157");
    ck(J_HOST_CAP_JSON == (1u << 9) && J_HOST_CAP_PATH == (1u << 10) &&
           J_HOST_CAP_RANDOM == (1u << 11) && J_HOST_CAP_LOG == (1u << 12),
       "caps-new-bits");
    ck(J_JSON_MAX_INPUT_BYTES == ((size_t)1 << 24), "limit-json-input");
    ck(J_JSON_MAX_OUTPUT_BYTES == ((size_t)1 << 26), "limit-json-output");
    ck(J_JSON_MAX_DEPTH == 128, "limit-json-depth");
    ck(J_JSON_MAX_INT_DIGITS == 10000, "limit-json-int-digits");
    ck(J_JSON_MAX_NUMBER_BYTES == 65536, "limit-json-number-bytes");
    ck(J_PROC_MAX_ARGS == 4096, "limit-proc-args");
    ck(J_PROC_MAX_ARGV_BYTES == ((size_t)1 << 20), "limit-proc-argv-bytes");
    ck(J_PROC_MAX_ENV_BYTES == ((size_t)1 << 20), "limit-proc-env-bytes");
    ck(J_PROC_MAX_STDIN_BYTES == ((size_t)1 << 24), "limit-proc-stdin-bytes");
    ck(J_PROC_MAX_CAPTURE_BYTES == ((size_t)1 << 24), "limit-proc-capture-bytes");
    ck(J_PROC_TIMEOUT_MAX_MS == 2147483647, "limit-proc-timeout-max");
    ck(J_FS_WALK_MAX_ENTRIES == 200000, "limit-fs-walk-entries");
    ck(J_FS_WALK_MAX_DEPTH == 256, "limit-fs-walk-depth");
    ck(J_LOG_MAX_LOGGERS == 64, "limit-log-max-loggers");
    for (i = 0; i < 48; i++) {
        const JHostBuiltinDesc* d = &j_host_core_table[k_rows[i].id - 1];
        if (d->id != k_rows[i].id || strcmp(d->name, k_rows[i].name) != 0 ||
            d->arity != k_rows[i].arity || d->variadic ||
            d->caps != k_rows[i].caps) {
            ok = 0;
            printf("  row %u mismatch: id=%u name=%s arity=%u variadic=%d caps=%u\n",
                   k_rows[i].id, d->id, d->name, (unsigned)d->arity, (int)d->variadic,
                   d->caps);
        }
    }
    ck(ok, "appendix-a-48-rows-id-name-arity-variadic-caps");
    ck(j_host_core_table[0].id == 1 && strcmp(j_host_core_table[0].name, "fs.read_text") == 0,
       "old-row-1-anchor");
    ck(j_host_core_table[99].id == 100 && strcmp(j_host_core_table[99].name, "signal.snapshot") == 0,
       "old-row-100-anchor");
    ck(j_host_class_names[0] != NULL && strcmp(j_host_class_names[0], "HostError") == 0 &&
           j_host_class_names[8] != NULL && strcmp(j_host_class_names[8], "AssertionError") == 0,
       "host-class-name-endpoints");
}

/* ---------------- registry handles survive GC ---------------- */
static void test_registry_gc(void) {
    JState* s = j_rt_new();
    JValue hs[148];
    size_t i;
    size_t mark;
    int all = 1;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    mark = j_root_mark(s);
    for (i = 0; i < 148; i++) {
        hs[i] = j_host_builtin(s, j_host_core_table[i].name, strlen(j_host_core_table[i].name));
        if (hs[i].tag != JV_FUNCTION) all = 0;
        j_root_push(s, &hs[i]);
    }
    ck(all, "registry-all-148-bound");
    j_gc_collect(s);
    all = 1;
    for (i = 0; i < 148; i++) {
        JValue again = j_host_builtin(s, j_host_core_table[i].name, strlen(j_host_core_table[i].name));
        if (hs[i].tag != JV_FUNCTION || again.as.ptr != hs[i].as.ptr) all = 0;
    }
    ck(all, "registry-handles-stable-after-gc");
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* ---------------- JSON C-only values and limits ---------------- */
static void test_json_c(void) {
    JState* s = j_rt_new();
    JValue out = j_value_null();
    JValue a[2];
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_gc_set_auto(s, false);

    /* NaN / +Inf / -Inf are not serializable; class+message exact */
    a[0] = j_value_float(NAN);
    a[1] = j_value_int(2);
    expect_throw(s, "json.stringify", a, 1, "HostUnserializable", "json.stringify: unserializable", "json-nan-stringify");
    expect_throw(s, "json.stringify_pretty", a, 2, "HostUnserializable", "json.stringify_pretty: unserializable", "json-nan-pretty");
    ck(callj(s, "json.kind", a, 1, &out) == JR_OK && eqstr(s, out, "float"), "json-kind-of-nan-is-float");
    a[0] = j_value_float(INFINITY);
    expect_throw(s, "json.stringify", a, 1, "HostUnserializable", "json.stringify: unserializable", "json-inf-stringify");
    a[0] = j_value_float(-INFINITY);
    expect_throw(s, "json.stringify", a, 1, "HostUnserializable", "json.stringify: unserializable", "json-neginf-stringify");

    /* non-String-key dictionary: kind=other, as_object bad-arg, stringify unserializable */
    {
        JValue d = j_dict_new(s);
        bool ins = false;
        (void)j_dict_put(s, d, j_value_int(1), j_value_int(2), &ins);
        a[0] = d;
        ck(callj(s, "json.kind", a, 1, &out) == JR_OK && eqstr(s, out, "other"), "json-kind-intkey-dict-other");
        expect_throw(s, "json.as_object", a, 1, "HostBadArg", "json.as_object: bad-arg", "json-as-object-intkey-badarg");
        expect_throw(s, "json.stringify", a, 1, "HostUnserializable", "json.stringify: unserializable", "json-stringify-intkey-dict");
    }

    /* as_int(1.0) bad-arg; as_array(null) bad-arg; as_float(int) ok; int->float overflow range */
    a[0] = j_value_float(1.0);
    expect_throw(s, "json.as_int", a, 1, "HostBadArg", "json.as_int: bad-arg", "json-as-int-of-float-badarg");
    a[0] = j_value_null();
    expect_throw(s, "json.as_array", a, 1, "HostBadArg", "json.as_array: bad-arg", "json-as-array-of-null-badarg");
    a[0] = j_value_int(1);
    ck(callj(s, "json.as_float", a, 1, &out) == JR_OK && out.tag == JV_FLOAT && out.as.f == 1.0,
       "json-as-float-of-int-one");
    a[0] = j_value_float(-0.0);
    ck(callj(s, "json.as_float", a, 1, &out) == JR_OK && out.tag == JV_FLOAT &&
           out.as.f == 0.0 && signbit(out.as.f), "json-as-float-preserves-neg-zero");
    {
        char big[402];
        JValue bv;
        memset(big, '0', sizeof big);
        big[0] = '1';
        big[401] = '\0';
        ck(j_bigint_parse(s, big, 401, &bv) == JR_OK, "json-bigint-400-digits-parsed");
        a[0] = bv;
        expect_throw(s, "json.as_float", a, 1, "HostRange", "json.as_float: range", "json-as-float-bigint-overflow-range");
    }

    /* parse numeric edges */
    {
        JValue t = mkstr(s, "-0.0");
        JValue n = mkstr(s, "-1e-400");
        JValue m = mkstr(s, "1e400");
        a[0] = t;
        ck(callj(s, "json.parse", a, 1, &out) == JR_OK && out.tag == JV_FLOAT && out.as.f == 0.0 && signbit(out.as.f),
           "json-parse-neg-zero-float");
        a[0] = n;
        ck(callj(s, "json.parse", a, 1, &out) == JR_OK && out.tag == JV_FLOAT && out.as.f == 0.0 && signbit(out.as.f),
           "json-parse-negative-underflow-neg-zero");
        a[0] = m;
        expect_throw(s, "json.parse", a, 1, "HostRange", "json.parse: range", "json-parse-1e400-range");
    }

    /* cycle / DAG identity */
    {
        JValue arr = j_array_new(s);
        JValue shared = j_array_new(s);
        JValue d;
        JValue k1, k2;
        bool ins = false;
        j_array_push(s, arr, arr);
        a[0] = arr;
        expect_throw(s, "json.stringify", a, 1, "HostUnserializable", "json.stringify: unserializable", "json-stringify-self-cycle-array");
        j_array_push(s, shared, j_value_int(1));
        d = j_dict_new(s);
        k1 = mkstr(s, "a");
        k2 = mkstr(s, "b");
        (void)j_dict_put(s, d, k1, shared, &ins);
        (void)j_dict_put(s, d, k2, shared, &ins);
        a[0] = d;
        ck(callj(s, "json.stringify", a, 1, &out) == JR_OK && eqstr(s, out, "{\"a\":[1],\"b\":[1]}"),
           "json-stringify-dag-shared-allowed");
    }

    /* is_valid == parse acceptance for a small black-box corpus */
    {
        static const char* bad[] = {"", "1 2", "[1,]", "'a'", "01", "NaN", "\"\\x\"", "\"\\uD800\"", "{a:1}", "1.", "1e", "{\"a\":1,}", "tru", "//x\n1"};
        static const char* good[] = {"null", "true", "[]", "{}", "[1,2]", "{\"a\":1}", "\"\\uD83D\\uDE00\"", "-0.5e+2", "[\"a\",null,true]"};
        size_t i;
        int ok = 1;
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            JValue v = mkstr(s, bad[i]);
            a[0] = v;
            if (callj(s, "json.is_valid", a, 1, &out) != JR_OK || out.tag != JV_BOOL || out.as.b != false) {
                ok = 0;
                printf("  is_valid expected false for [%s]\n", bad[i]);
            }
            {
                JValue tmp = j_value_int(555);
                JResult rc = callj(s, "json.parse", a, 1, &tmp);
                if (rc == JR_OK) { ok = 0; printf("  parse unexpectedly accepted [%s]\n", bad[i]); }
            }
        }
        for (i = 0; i < sizeof good / sizeof good[0]; i++) {
            JValue v = mkstr(s, good[i]);
            a[0] = v;
            if (callj(s, "json.is_valid", a, 1, &out) != JR_OK || out.tag != JV_BOOL || out.as.b != true) {
                ok = 0;
                printf("  is_valid expected true for [%s]\n", good[i]);
            }
            if (callj(s, "json.parse", a, 1, &out) != JR_OK) {
                ok = 0;
                printf("  parse expected OK for [%s]\n", good[i]);
            }
        }
        ck(ok, "json-is-valid-equals-parse-acceptance-corpus");
    }

    /* depth: 128 ok, 129 range */
    {
        char buf[300];
        size_t i;
        JValue v;
        for (i = 0; i < 128; i++) buf[i] = '[';
        buf[128] = '0';
        for (i = 0; i < 128; i++) buf[129 + i] = ']';
        buf[257] = '\0';
        v = mkstr(s, buf);
        a[0] = v;
        ck(callj(s, "json.parse", a, 1, &out) == JR_OK && out.tag == JV_ARRAY, "json-parse-depth-128-ok");
        for (i = 0; i < 129; i++) buf[i] = '[';
        buf[129] = '0';
        for (i = 0; i < 129; i++) buf[130 + i] = ']';
        buf[259] = '\0';
        v = mkstr(s, buf);
        a[0] = v;
        expect_throw(s, "json.parse", a, 1, "HostRange", "json.parse: range", "json-parse-depth-129-range");
        /* stringify depth 129 built in memory */
        {
            JValue cur = j_value_int(0);
            JValue wrap;
            int k;
            for (k = 0; k < 129; k++) {
                wrap = j_array_new(s);
                j_array_push(s, wrap, cur);
                cur = wrap;
            }
            a[0] = cur;
            expect_throw(s, "json.stringify", a, 1, "HostRange", "json.stringify: range", "json-stringify-depth-129-range");
        }
    }

    /* input size: exact 16 MiB accepted, +1 range (parse) and is_valid false */
    {
        size_t N = J_JSON_MAX_INPUT_BYTES;
        char* buf = (char*)malloc(N + 3);
        JValue v;
        ck(buf != NULL, "json-input-buffer-alloc");
        if (buf != NULL) {
            buf[0] = '"';
            memset(buf + 1, 'a', N - 2);
            buf[N - 1] = '"';
            buf[N] = '\0';
            v = mkstr(s, buf);
            a[0] = v;
            ck(callj(s, "json.parse", a, 1, &out) == JR_OK && out.tag == JV_STRING &&
                   j_string_len(s, out) == N - 2, "json-parse-input-exactly-16MiB-ok");
            buf[N - 1] = 'a';
            buf[N] = '"';
            buf[N + 1] = '\0';
            v = mkstr(s, buf);
            a[0] = v;
            expect_throw(s, "json.parse", a, 1, "HostRange", "json.parse: range", "json-parse-input-16MiB-plus-1-range");
            ck(callj(s, "json.is_valid", a, 1, &out) == JR_OK && out.tag == JV_BOOL && out.as.b == false,
               "json-is-valid-input-16MiB-plus-1-false");
            free(buf);
        }
    }

    /* integer digits: 10000 ok, 10001 range */
    {
        char* buf = (char*)malloc(10003);
        JValue v;
        ck(buf != NULL, "json-digits-buffer-alloc");
        if (buf != NULL) {
            memset(buf, '1', 10000);
            buf[10000] = '\0';
            v = mkstr(s, buf);
            a[0] = v;
            ck(callj(s, "json.parse", a, 1, &out) == JR_OK && (out.tag == JV_INT || j_value_is_bigint(out)),
               "json-parse-int-10000-digits-ok");
            buf[10000] = '1';
            buf[10001] = '\0';
            v = mkstr(s, buf);
            a[0] = v;
            expect_throw(s, "json.parse", a, 1, "HostRange", "json.parse: range", "json-parse-int-10001-digits-range");
            free(buf);
        }
    }

    /* number token: 65536 accepted, 65537 range */
    {
        char* buf = (char*)malloc(65540);
        JValue v;
        ck(buf != NULL, "json-number-token-buffer-alloc");
        if (buf != NULL) {
            buf[0] = '1';
            buf[1] = '.';
            memset(buf + 2, '0', 65534);
            buf[65536] = '\0';
            v = mkstr(s, buf);
            a[0] = v;
            ck(callj(s, "json.parse", a, 1, &out) == JR_OK && out.tag == JV_FLOAT && out.as.f == 1.0,
               "json-parse-number-token-65536-ok");
            buf[2 + 65534] = '0';
            buf[65537] = '\0';
            v = mkstr(s, buf);
            a[0] = v;
            expect_throw(s, "json.parse", a, 1, "HostRange", "json.parse: range", "json-parse-number-token-65537-range");
            free(buf);
        }
    }

    /* output size: 64 MiB exact allowed, +1 range */
    {
        size_t limit = J_JSON_MAX_OUTPUT_BYTES;
        char* buf = (char*)malloc(limit + 4);
        JValue v;
        ck(buf != NULL, "json-output-buffer-alloc");
        if (buf != NULL) {
            memset(buf, 'a', limit - 2);
            buf[limit - 2] = '\0';
            v = mkstr(s, buf);
            a[0] = v;
            ck(callj(s, "json.stringify", a, 1, &out) == JR_OK && out.tag == JV_STRING &&
                   j_string_len(s, out) == limit, "json-stringify-output-exactly-64MiB-ok");
            buf[limit - 2] = 'a';
            buf[limit - 1] = '\0';
            v = mkstr(s, buf);
            a[0] = v;
            expect_throw(s, "json.stringify", a, 1, "HostRange", "json.stringify: range", "json-stringify-output-64MiB-plus-1-range");
            free(buf);
        }
    }

    j_rt_free(s);
}

/* ---------------- random: errors do not consume state; isolation; stress ---------------- */
static void test_random_c(void) {
    JState* s = j_rt_new();
    JValue out = j_value_null();
    JValue a[3];
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_gc_set_auto(s, false);

    a[0] = j_value_int(42);
    ck(callj(s, "random.seed", a, 1, &out) == JR_OK, "random-seed-ok");
    ck(callj(s, "random.next_u64", NULL, 0, &out) == JR_OK && out.as.i == 1546998764402558742LL,
       "random-next-u64-seed42-first");
    a[0] = j_value_int(0);
    expect_throw(s, "random.next_int", a, 1, "HostRange", "random.next_int: range", "random-next-int-zero-range");
    ck(callj(s, "random.next_u64", NULL, 0, &out) == JR_OK && out.as.i == 6990951692964543102LL,
       "random-error-does-not-consume-state");
    {
        JValue empty = j_array_new(s);
        a[0] = j_value_int(42);
        (void)callj(s, "random.seed", a, 1, &out);
        a[0] = empty;
        expect_throw(s, "random.choice", a, 1, "HostRange", "random.choice: range", "random-choice-empty-range");
        ck(callj(s, "random.next_u64", NULL, 0, &out) == JR_OK && out.as.i == 1546998764402558742LL,
           "random-choice-empty-error-does-not-consume");
        a[0] = j_value_int(5);
        a[1] = j_value_int(5);
        expect_throw(s, "random.next_range", a, 2, "HostRange", "random.next_range: range", "random-next-range-equal-range");
        ck(callj(s, "random.next_u64", NULL, 0, &out) == JR_OK && out.as.i == 6990951692964543102LL,
           "random-next-range-error-does-not-consume");
    }
    {
        JState* s2 = j_rt_new();
        JValue o2 = j_value_null();
        JValue b[1];
        j_host_builtins_set(s2, J_HOST_SET_CORE);
        j_gc_set_auto(s2, false);
        b[0] = j_value_int(42);
        (void)callj(s, "random.seed", b, 1, &out);
        (void)callj(s2, "random.seed", b, 1, &o2);
        (void)callj(s, "random.next_u64", NULL, 0, &out);
        (void)callj(s2, "random.next_u64", NULL, 0, &o2);
        ck(out.as.i == 1546998764402558742LL && o2.as.i == 1546998764402558742LL,
           "random-two-states-independent-same-seed");
        b[0] = j_value_int(0);
        (void)callj(s, "random.seed", b, 1, &out);
        (void)callj(s, "random.next_u64", NULL, 0, &out);
        ck(o2.as.i == 1546998764402558742LL, "random-reseed-one-state-does-not-affect-other");
        j_rt_free(s2);
    }
    j_rt_free(s);

    /* GC stress: expected BigInts are built and rooted before stress is enabled */
    {
        JState* g = j_rt_new();
        static const char* exp[8] = {"11091344671253066420", "13793997310169335082",
                                     "1900383378846508768", "7684712102626143532",
                                     "13521403990117723737", "18442103541295991498",
                                     "7788427924976520344", "9881088229871127103"};
        JValue want[8];
        JValue got[8];
        JValue out2 = j_value_null();
        JValue args[1];
        size_t mark;
        int i;
        int ok = 1;
        j_host_builtins_set(g, J_HOST_SET_CORE);
        mark = j_root_mark(g);
        for (i = 0; i < 8; i++) {
            if (j_bigint_parse(g, exp[i], strlen(exp[i]), &want[i]) != JR_OK) ok = 0;
            got[i] = j_value_null();
            j_root_push(g, &want[i]);
            j_root_push(g, &got[i]);
        }
        j_root_push(g, &out2);
        j_root_push(g, &args[0]);
        args[0] = j_value_int(0);
        (void)callj(g, "random.seed", args, 1, &out2);
        j_gc_set_auto(g, true);
        j_gc_set_stress(g, true);
        for (i = 0; i < 8; i++) {
            (void)callj(g, "random.next_u64", NULL, 0, &got[i]);
            if (!j_value_equal(g, got[i], want[i])) {
                ok = 0;
                printf("  stress next_u64[%d] mismatch\n", i);
            }
        }
        j_gc_set_stress(g, false);
        ck(ok, "random-next-u64-8-vectors-under-gc-stress");
        j_root_restore(g, mark);
        j_rt_free(g);
    }
}

/* ---------------- log GC stress with a captured stdout sink ---------------- */
static void test_log_c(void) {
    JState* s = j_rt_new();
    JValue out = j_value_null();
    JValue args[5];
    JValue h = j_value_int(0);
    size_t count = 0;
    size_t mark;
    int i;
    int ok = 1;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_io_set_stdout_sink(s, probe_sink, &count);
    mark = j_root_mark(s);
    for (i = 0; i < 5; i++) { args[i] = j_value_null(); j_root_push(s, &args[i]); }
    j_root_push(s, &out);
    j_root_push(s, &h);
    args[0] = mkstr(s, "stdout");
    args[1] = mkstr(s, "");
    args[2] = mkstr(s, "info");
    if (callj(s, "log.create", args, 3, &h) != JR_OK || h.tag != JV_INT) ok = 0;
    args[0] = h;
    args[1] = mkstr(s, "info");
    args[2] = mkstr(s, "gmod");
    args[3] = mkstr(s, "gmsg");
    args[4] = j_value_null();
    j_gc_set_auto(s, true);
    j_gc_set_stress(s, true);
    for (i = 0; i < 8; i++) {
        if (callj(s, "log.log", args, 5, &out) != JR_OK) ok = 0;
    }
    j_gc_set_stress(s, false);
    ck(ok, "log-stress-eight-records-ok");
    ck(count == (size_t)8 * 41, "log-stress-eight-records-byte-count"); /* 24 ts + " INFO gmod: gmsg\n" (17) = 41 */
    args[0] = h;
    ck(callj(s, "log.close", args, 1, &out) == JR_OK, "log-stress-close-ok");
    j_root_restore(s, mark);
    j_io_set_stdout_sink(s, NULL, NULL);
    j_rt_free(s);
}

/* ---------------- process: handle accounting, timeout, UTF-8 failure ---------------- */
static void test_process_c(const char* helper) {
#if defined(_WIN32)
    JState* s = j_rt_new();
    JValue out = j_value_null();
    JValue args[5];
    DWORD before = 0, after = 0, after2 = 0;
    int i;
    int ok = 1;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_gc_set_auto(s, false);
    for (i = 0; i < 5; i++) args[i] = j_value_null();
    args[4] = j_value_int(0);

    /* warm up bindings, then measure handles across 10 normal runs */
    args[0] = j_array_new(s);
    j_array_push(s, args[0], mkstr(s, helper));
    j_array_push(s, args[0], mkstr(s, "exit"));
    j_array_push(s, args[0], mkstr(s, "0"));
    (void)callj(s, "proc.run", args, 5, &out);
    ck(out.tag == JV_TUPLE, "proc-warmup-returns-tuple");
    GetProcessHandleCount(GetCurrentProcess(), &before);
    for (i = 0; i < 10; i++) {
        JValue r = j_value_null();
        ok = (callj(s, "proc.run", args, 5, &r) == JR_OK && r.tag == JV_TUPLE);
        if (!ok) break;
    }
    GetProcessHandleCount(GetCurrentProcess(), &after);
    ck(ok, "proc-ten-normal-runs-ok");
    ck(after <= before + 4, "proc-ten-normal-runs-no-handle-growth");

    /* timeout: fields + bounded elapsed */
    {
        ULONGLONG t0 = GetTickCount64();
        args[0] = j_array_new(s);
        j_array_push(s, args[0], mkstr(s, helper));
        j_array_push(s, args[0], mkstr(s, "sleep"));
        j_array_push(s, args[0], mkstr(s, "5000"));
        args[4] = j_value_int(100);
        ck(callj(s, "proc.run", args, 5, &out) == JR_OK && out.tag == JV_TUPLE, "proc-timeout-returns-tuple");
        ck(j_tuple_get(s, out, 0).as.i == -1 && j_tuple_get(s, out, 1).as.b == true, "proc-timeout-exit-minus1-timedout");
        ck((GetTickCount64() - t0) < 3000, "proc-timeout-elapsed-under-3s");
        args[4] = j_value_int(0);
    }

    /* 5 timeouts must not grow handles either */
    GetProcessHandleCount(GetCurrentProcess(), &before);
    for (i = 0; i < 5; i++) {
        JValue r = j_value_null();
        args[4] = j_value_int(20);
        ok = (callj(s, "proc.run", args, 5, &r) == JR_OK);
        if (!ok) break;
    }
    GetProcessHandleCount(GetCurrentProcess(), &after2);
    ck(ok, "proc-five-timeouts-ok");
    ck(after2 <= before + 4, "proc-five-timeouts-no-handle-growth");
    args[4] = j_value_int(0);

    /* 5 not-found failures must not grow handles */
    {
        JValue nf;
        bool insx = false;
        (void)insx;
        nf = j_array_new(s);
        j_array_push(s, nf, mkstr(s, "Z:\\definitely\\no\\such\\t6_program.exe"));
        GetProcessHandleCount(GetCurrentProcess(), &before);
        for (i = 0; i < 5; i++) {
            JValue r = j_value_int(7);
            JValue nfargs[5];
            int qi;
            for (qi = 0; qi < 5; qi++) nfargs[qi] = j_value_null();
            nfargs[0] = nf;
            nfargs[4] = j_value_int(0);
            JResult rc = callj(s, "proc.run", nfargs, 5, &r);
            if (rc != JR_ERR_THROWN) ok = 0;
        }
        GetProcessHandleCount(GetCurrentProcess(), &after);
        ck(ok, "proc-five-notfound-throw-ok");
        ck(after <= before + 4, "proc-five-notfound-no-handle-growth");
    }

    /* run text with invalid UTF-8 output (ff) -> HostInvalidUtf8 exact */
    {
        JValue ba = j_array_new(s);
        j_array_push(s, ba, mkstr(s, helper));
        j_array_push(s, ba, mkstr(s, "emit-bytes"));
        j_array_push(s, ba, mkstr(s, "ff"));
        args[0] = ba;
        args[1] = j_value_null();
        args[2] = j_value_null();
        args[3] = j_value_null();
        args[4] = j_value_int(0);
        expect_throw(s, "proc.run", args, 5, "HostInvalidUtf8", "proc.run: invalid-utf8", "proc-run-invalid-utf8-exact");
    }
    j_rt_free(s);
#else
    (void)helper;
    ck(1, "process-c-checks-windows-only");
#endif
}

int main(int argc, char** argv) {
    const char* helper = (argc > 1) ? argv[1] : "";
    test_table();
    test_registry_gc();
    test_json_c();
    test_random_c();
    test_log_c();
    test_process_c(helper);
    printf("T6_PROBE PASS %d FAIL %d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
