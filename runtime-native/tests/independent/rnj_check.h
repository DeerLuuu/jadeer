/* Shared helpers for the independent RN-J verification tests (baseline
 * unit layer, contract docs/JADEER_HOST_BUILTINS_CONTRACT.md sections
 * 10.1/12: registry / call bridge + exceptions / format + roundtrip /
 * error mapping / stress churn).
 *
 * Style follows rnd_check.h: CHECK/CHECK_C macros, main returns 0 on
 * pass, and abort-class programming errors are exercised in child
 * processes.  Judgment sources: the frozen RN-J contract, the public
 * include/jadeer_rt.h API and the contract-mandated internal anchors in
 * src/host_builtins.h (frozen core table, Host class names, exact u64
 * split).  Case structure is independent of the CLI/end-to-end tree in
 * tests/host-builtins-independent/ (contract 12: same criteria, no case
 * copying). */
#ifndef RNJ_CHECK_H
#define RNJ_CHECK_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "host_builtins.h" /* contract 2.1/2.3 anchors */

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN 1
#include <windows.h>
#include <process.h>
#else
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define CHECK(cond)                                                    \
    do {                                                               \
        int check_ok_ = !!(cond);                                      \
        if (!check_ok_) {                                              \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

static int g_checks = 0;
#define CHECK_C(cond) do { CHECK(cond); g_checks++; } while (0)

/* ---- RN-J frozen public constants (contract 1.1 / 2 / 3) ---- */

_Static_assert(JR_ERR_MISSING_BUILTIN == 22,
               "RN-J error code appended at 22");
_Static_assert(J_HOST_ABI_VERSION == 1u,
               "host builtin ABI version frozen at 1");
_Static_assert(J_BC_FORMAT_VERSION == 1u && J_BC_FORMAT_VERSION_2 == 2u,
               ".jbc accepted versions frozen at {1, 2}");
_Static_assert(J_HOST_CAP_FS == (1u << 0) && J_HOST_CAP_IO == (1u << 1) &&
                   J_HOST_CAP_PROC == (1u << 2) &&
                   J_HOST_CAP_TIME == (1u << 3) && J_HOST_CAP_BC == (1u << 4) &&
                   J_HOST_CAP_STR == (1u << 5) &&
                   J_HOST_CAP_NUM == (1u << 6) &&
                   J_HOST_CAP_BYTES == (1u << 7) &&
                   J_HOST_CAP_SIGNAL == (1u << 8),
               "capability bits frozen in descriptor order");
_Static_assert((int)JV_FUNCTION == 10 && (int)JV_BIGINT == 13,
               "JTag values used by the bridge are frozen");
_Static_assert(J_HOST_BUILTIN_COUNT == 152u && J_HOST_CLASS_COUNT == 9u &&
                   J_HOST_REGISTRY_SLOTS == 161u,
               "core registry sizes: 14 frozen RN-J rows + 2 appended "
               "raw-byte FS builtins + 6 appended string/format builtins + "
               "2 appended UTF-8-bytes / float-bits builtins + 2 appended "
               "byte-sequence builtins + 9 batch-1 builtins + 3 Exceptions v1 "
               "builtins + 7 t4 Range builtins + 19 t5 String methods, "
               "+ 4 signal batch v1 rows + 12 Runtime Foundations std.json "
               "+ 2 std.process rows + 9 std.path rows + 6 std.fs rows "
               "+ 10 std.log rows + 9 std.random rows + 4 async v1 rows, "
               "9 classes, 161 slots");
_Static_assert(J_HOST_CAP_PATH == (1u << 10), "J_HOST_CAP_PATH bit");
_Static_assert(J_HOST_CAP_RANDOM == (1u << 11), "J_HOST_CAP_RANDOM bit");
_Static_assert(J_HOST_CAP_LOG == (1u << 12), "J_HOST_CAP_LOG bit");
_Static_assert((int)JO_CALL == 0x13,
               "RN-J introduces no new opcode (JO_CALL channel reused)");

/* ---- Convenience makers (rnd_check.h style) ---- */

static JValue rnj_str(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static JValue rnj_strz(JState* s, const char* text) {
    return rnj_str(s, text, strlen(text));
}

/* Byte-explicit form (embedded-NUL textual-key probes: NUL is valid
 * UTF-8, so a JString can carry it and the key rule must reject it). */
static JValue rnj_str_bytes(JState* s, const char* bytes, size_t len) {
    return rnj_str(s, bytes, len);
}

static uint32_t rnj_u(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue rnj_fn(JState* s, const char* name, size_t arity,
                     size_t local_count, const JValue* constants,
                     size_t const_count, const uint32_t* code,
                     size_t code_len) {
    /* Host rooting discipline (JADEER_AUTO_GC_CONTRACT GC-S-1/S-3): the
     * caller's constant slots and the fresh name stay rooted across the
     * internal allocation safe points. */
    size_t mark = j_root_mark(s);
    size_t ci;
    JValue nm;
    JValue fn;
    for (ci = 0; ci < const_count; ++ci) {
        j_root_push(s, (JValue*)&constants[ci]);
    }
    nm = rnj_strz(s, name);
    j_root_push(s, &nm);
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    j_root_restore(s, mark);
    return fn;
}

static JValue rnj_class(JState* s, const char* name, JValue base) {
    size_t mark = j_root_mark(s);
    JValue nm;
    JValue c;
    if (!j_value_is_null(base)) {
        j_root_push(s, &base);
    }
    nm = rnj_strz(s, name);
    j_root_push(s, &nm);
    c = j_class_new(s, nm, base, NULL, 0);
    j_root_restore(s, mark);
    return c;
}

/* Checked registry lookups. */
static JValue rnj_bind(JState* s, const char* name) {
    JValue v = j_host_builtin(s, name, strlen(name));
    CHECK(v.tag == JV_FUNCTION);
    return v;
}

static JValue rnj_bind_cls(JState* s, const char* name) {
    JValue v = j_host_bind_class(s, name, strlen(name));
    CHECK(v.tag == JV_OBJECT);
    return v;
}

/* Register module + run a builder function to completion. */
static JValue rnj_run_ok(JState* s, JValue fn, const JValue* args,
                         size_t argc) {
    JValue out = j_value_float(-12345.0);
    CHECK(j_vm_run(s, fn, args, argc, &out) == JR_OK);
    return out;
}

/* Register `fn` into `mod` with the frozen save-graph home rule. */
static void rnj_add(JState* s, JValue mod, JValue fn) {
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
}

/* ---- Checked bridge call (single string/bigint/bool/null arg) ---- */

static JValue rnj_call1(JState* s, const char* name, JValue a, JResult* rc) {
    size_t mark = j_root_mark(s);
    JValue args[1];
    JValue out = j_value_float(-12345.0); /* sentinel */
    JValue fn;
    args[0] = a;
    j_root_push(s, &args[0]); /* caller root discipline (RN-A 4.3) */
    fn = rnj_bind(s, name);
    *rc = j_function_call(s, fn, args, 1, &out);
    j_root_restore(s, mark);
    return out;
}

static JValue rnj_call0(JState* s, const char* name, JResult* rc) {
    JValue fn = rnj_bind(s, name);
    JValue out = j_value_float(-12345.0);
    *rc = j_function_call(s, fn, NULL, 0, &out);
    return out;
}

/* Expect JR_ERR_THROWN with the frozen class/message bytes, null cause,
 * and exact/base/non matching.  Roots the throwable across the Host
 * class creations below (stress-safe). */
static void rnj_expect_thrown(JState* s, const char* name, JValue a,
                              const char* cls_name, const char* msg_bytes) {
    size_t mark = j_root_mark(s);
    JResult rc;
    JValue out = rnj_call1(s, name, a, &rc);
    JValue cls;
    JValue msg;
    JValue herr;
    JValue other;
    j_root_push(s, &out);
    CHECK_C(rc == JR_ERR_THROWN);
    CHECK_C(j_value_is_throwable(out));
    cls = j_throwable_class(s, out);
    j_root_push(s, &cls);
    CHECK_C(cls.tag == JV_OBJECT);
    {
        JValue cn = j_class_name(s, cls);
        CHECK_C(j_string_len(s, cn) == strlen(cls_name));
        CHECK_C(memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) ==
                0);
    }
    msg = j_throwable_message(s, out);
    j_root_push(s, &msg);
    CHECK_C(msg.tag == JV_STRING);
    CHECK_C(j_string_len(s, msg) == strlen(msg_bytes));
    CHECK_C(memcmp(j_string_data(s, msg), msg_bytes, strlen(msg_bytes)) == 0);
    CHECK_C(j_value_is_null(j_throwable_cause(s, out)));
    herr = rnj_bind_cls(s, "HostError");
    CHECK_C(j_throwable_matches(s, out, cls));
    CHECK_C(j_throwable_matches(s, out, herr));
    other = (strcmp(cls_name, "HostIO") == 0)
                ? rnj_bind_cls(s, "HostNotFound")
                : rnj_bind_cls(s, "HostIO");
    CHECK_C(!j_throwable_matches(s, out, other));
    g_checks++;
    j_root_restore(s, mark);
}

/* ---- Abort-in-child harness (rnd_check.h pattern) ---- */

static bool rnj_self_aborts(const char* argv0, const char* mode) {
#if defined(_WIN32)
    char exe[1024];
    const char* use = argv0;
    if (_fullpath(exe, argv0, sizeof exe) != NULL) use = exe;
    intptr_t rc = _spawnl(_P_WAIT, use, use, mode, (char*)NULL);
    return rc != 0 && rc != 1;
#else
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        execl(argv0, argv0, mode, (char*)NULL);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return false;
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
#endif
}

static void rnj_expect_aborts(const char* argv0, const char* const* modes,
                              size_t nmodes, const char* what) {
    for (size_t i = 0; i < nmodes; ++i) {
        if (!rnj_self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for %s mode '%s'\n", what,
                    modes[i]);
            CHECK(false);
        }
    }
}

/* ---- Process environment helpers (proc.env fixtures) ---- */

static void rnj_set_env(const char* name, const char* value) {
#if defined(_WIN32)
    /* kernel32 block: children inherit it, no CRT env copy involved */
    CHECK(SetEnvironmentVariableA(name, value));
#else
    CHECK(setenv(name, value, 1) == 0);
#endif
}

static void rnj_unset_env(const char* name) {
#if defined(_WIN32)
    CHECK(SetEnvironmentVariableA(name, NULL)); /* NULL value: delete */
#else
    CHECK(unsetenv(name) == 0);
#endif
}

/* ---- stdout/stderr sink capture (contract 5.6-5.9, P-11) ---- */

#define RNJ_SINK_CAP 8192

typedef struct RnjSink {
    char buf[RNJ_SINK_CAP];
    size_t len;
    size_t calls;
    JResult ret; /* forced failure code; JR_OK = capture */
} RnjSink;

static RnjSink g_sink;
static RnjSink g_esink;

static JResult rnj_out_sink(void* ctx, const char* bytes, size_t len) {
    if (g_sink.ret != JR_OK) return g_sink.ret;
    if (g_sink.len + len < RNJ_SINK_CAP) {
        memcpy(g_sink.buf + g_sink.len, bytes, len);
        g_sink.len += len;
    }
    g_sink.calls++;
    (void)ctx;
    return JR_OK;
}

static JResult rnj_err_sink(void* ctx, const char* bytes, size_t len) {
    if (g_esink.ret != JR_OK) return g_esink.ret;
    if (g_esink.len + len < RNJ_SINK_CAP) {
        memcpy(g_esink.buf + g_esink.len, bytes, len);
        g_esink.len += len;
    }
    g_esink.calls++;
    (void)ctx;
    return JR_OK;
}

static void rnj_sink_reset(void) {
    memset(&g_sink, 0, sizeof g_sink);
    memset(&g_esink, 0, sizeof g_esink);
}

/* ---- Process-unique temp file names (pid + serial precedent) ---- */

static unsigned g_rnj_serial = 0;

static void rnj_temp(const char* leaf, char* out, size_t cap) {
    unsigned long pid;
#if defined(_WIN32)
    pid = (unsigned long)_getpid();
#else
    pid = (unsigned long)getpid();
#endif
    g_rnj_serial++;
    CHECK(snprintf(out, cap, "rnj_%lu_%04u%s", pid, g_rnj_serial, leaf) >= 0);
}

/* Non-aborting existence probe (negative save-side-effect assertions). */
static bool rnj_file_exists(const char* path) {
    FILE* fp = fopen(path, "rb");
    if (fp == NULL) return false;
    fclose(fp);
    return true;
}

static void rnj_read_file(const char* path, char** out, size_t* len_out) {
    FILE* fp = fopen(path, "rb");
    long sz;
    CHECK(fp != NULL);
    CHECK(fseek(fp, 0, SEEK_END) == 0);
    sz = ftell(fp);
    CHECK(sz >= 0);
    CHECK(fseek(fp, 0, SEEK_SET) == 0);
    *out = (char*)malloc((size_t)sz + 1);
    CHECK(*out != NULL);
    if (sz > 0) {
        CHECK(fread(*out, 1, (size_t)sz, fp) == (size_t)sz);
    }
    (*out)[sz] = '\0';
    *len_out = (size_t)sz;
    fclose(fp);
}

/* ---- Directory create/remove (resource fixtures) ---- */

static void rnj_mkdir(const char* path) {
#if defined(_WIN32)
    CHECK(CreateDirectoryA(path, NULL) ||
          GetLastError() == ERROR_ALREADY_EXISTS);
#else
    CHECK(mkdir(path, 0755) == 0 || errno == EEXIST);
#endif
}

static void rnj_rmdir(const char* path) {
#if defined(_WIN32)
    CHECK(RemoveDirectoryA(path));
#else
    CHECK(rmdir(path) == 0);
#endif
}

/* ---- Saved-image pool walker (independent framing parse, RN-I-B 4) ---- */

static uint32_t rnj_rd_u32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* ---- Crafted image support (frozen RN-I-B record framing) ---- */

static uint64_t rnj_fnv1a(const unsigned char* p, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    size_t i;
    for (i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

typedef struct RnjBuf {
    unsigned char* data;
    size_t len;
    size_t cap;
} RnjBuf;

static void rnj_buf_put(RnjBuf* b, const void* bytes, size_t n) {
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->len + n) nc *= 2;
        b->data = (unsigned char*)realloc(b->data, nc);
        CHECK(b->data != NULL);
        b->cap = nc;
    }
    memcpy(b->data + b->len, bytes, n);
    b->len += n;
}

static void rnj_buf_u8(RnjBuf* b, unsigned char v) {
    rnj_buf_put(b, &v, 1);
}

static void rnj_buf_u32(RnjBuf* b, uint32_t v) {
    unsigned char raw[4];
    raw[0] = (unsigned char)(v & 0xFFu);
    raw[1] = (unsigned char)((v >> 8) & 0xFFu);
    raw[2] = (unsigned char)((v >> 16) & 0xFFu);
    raw[3] = (unsigned char)((v >> 24) & 0xFFu);
    rnj_buf_put(b, raw, 4);
}

/* One framed pool record: tag | u32 body_len | body. */
static void rnj_rec(RnjBuf* b, unsigned char tag, const unsigned char* body,
                    uint32_t body_len) {
    rnj_buf_u8(b, tag);
    rnj_buf_u32(b, body_len);
    if (body_len > 0) {
        rnj_buf_put(b, body, body_len);
    }
}

static void rnj_write_raw(const char* path, const char* bytes, size_t len) {
    FILE* fp = fopen(path, "wb");
    CHECK(fp != NULL);
    if (len > 0) {
        CHECK(fwrite(bytes, 1, len, fp) == len);
    }
    CHECK(fclose(fp) == 0);
}

/* Header + payload + recomputed checksum (flags bit0 = checksum). */
static void rnj_write_crafted(const char* path, uint32_t version,
                              uint32_t pool_count, uint32_t root_index,
                              const RnjBuf* payload) {
    RnjBuf img;
    unsigned char hdr[32];
    uint64_t sum;
    memset(&img, 0, sizeof img);
    memset(hdr, 0, sizeof hdr);
    memcpy(hdr, "JADEERBC", 8);
    hdr[8] = (unsigned char)(version & 0xFFu);
    hdr[12] = 1; /* flags: checksum present */
    hdr[16] = (unsigned char)(pool_count & 0xFFu);
    hdr[17] = (unsigned char)((pool_count >> 8) & 0xFFu);
    hdr[18] = (unsigned char)((pool_count >> 16) & 0xFFu);
    hdr[19] = (unsigned char)((pool_count >> 24) & 0xFFu);
    hdr[20] = (unsigned char)(root_index & 0xFFu);
    hdr[21] = (unsigned char)((root_index >> 8) & 0xFFu);
    hdr[22] = (unsigned char)((root_index >> 16) & 0xFFu);
    hdr[23] = (unsigned char)((root_index >> 24) & 0xFFu);
    rnj_buf_put(&img, hdr, 32);
    if (payload->len > 0) {
        rnj_buf_put(&img, payload->data, payload->len);
    }
    sum = rnj_fnv1a(img.data, img.len);
    rnj_buf_u32(&img, (uint32_t)(sum & 0xFFFFFFFFu));
    rnj_buf_u32(&img, (uint32_t)(sum >> 32));
    rnj_write_raw(path, (const char*)img.data, img.len);
    free(img.data);
}

static int rnj_report(const char* name) {
    printf("%-24s OK (%d checks)\n", name, g_checks);
    return 0;
}

#endif /* RNJ_CHECK_H */
