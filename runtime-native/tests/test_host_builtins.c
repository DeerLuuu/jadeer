/* Self-tests for RN-J: host builtins / native call ABI.
 *
 * Contract: docs/JADEER_HOST_BUILTINS_CONTRACT.md (frozen round 1).
 * Main-repository suite (17th ctest target): registry/table freeze, loader
 * binding, .jbc v2 save/load and version matrix, native call bridge, error ->
 * exception bridge, the 26 core builtins (14 frozen RN-J + 2 appended
 * raw-byte FS + 6 appended pure string/format builtins + the appended
 * str.utf8_bytes / num.float_bits builtins + the appended bytes.concat /
 * bytes.fnv1a64 builtins), HOST reference
 * positions, the
 * bootstrap-like self-copy smoke, stress/GC/churn and abort subprocess cases.
 *
 * Every fixture is a programmatic builder; temporary files live in the
 * process working directory with process-unique names and are removed. */
#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS 1
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}
#include "../src/runtime_internal.h"
#include "../src/host_builtins.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <direct.h>
#include <process.h>
#include <io.h>
#else
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#endif

/* ---- Test macro ---- */

static int g_checks = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,      \
                    __LINE__, #cond);                                     \
            exit(1);                                                      \
        }                                                                 \
    } while (0)

/* ---- Frozen values / layout anchors ---- */

_Static_assert(JR_ERR_MISSING_BUILTIN == 22, "RN-J error code");
_Static_assert(JR_ERR_UNSERIALIZABLE == 21, "existing last code unchanged");
_Static_assert(J_HOST_ABI_VERSION == 1u, "RN-J ABI version");
_Static_assert(J_HOST_CAP_FS == (1u << 0), "J_HOST_CAP_FS");
_Static_assert(J_HOST_CAP_IO == (1u << 1), "J_HOST_CAP_IO");
_Static_assert(J_HOST_CAP_PROC == (1u << 2), "J_HOST_CAP_PROC");
_Static_assert(J_HOST_CAP_TIME == (1u << 3), "J_HOST_CAP_TIME");
_Static_assert(J_HOST_CAP_BC == (1u << 4), "J_HOST_CAP_BC");
_Static_assert(J_HOST_CAP_STR == (1u << 5), "J_HOST_CAP_STR");
_Static_assert(J_HOST_CAP_NUM == (1u << 6), "J_HOST_CAP_NUM");
_Static_assert(J_HOST_CAP_BYTES == (1u << 7), "J_HOST_CAP_BYTES");
_Static_assert(J_HOST_CAP_SIGNAL == (1u << 8), "J_HOST_CAP_SIGNAL");
_Static_assert(J_BC_FORMAT_VERSION == 1u, "v1 format version unchanged");
_Static_assert(J_BC_FORMAT_VERSION_2 == 2u, "v2 format version");
_Static_assert(J_BC_FORMAT_VERSION_3 == 3u, "VM v3 format version");
_Static_assert(J_BC_CURRENT_FORMAT_VERSION == 3u, "VM v3 is the only current format");
_Static_assert(J_HOST_BUILTIN_COUNT == 152u,
               "core table size (100 rows + 12 Runtime Foundations std.json "
               "rows + 2 std.process rows + 9 std.path rows + 6 std.fs rows "
               "+ 10 std.log rows + 9 std.random rows + 4 async v1 rows)");
_Static_assert(J_HOST_CLASS_COUNT == 9u, "Host class count");
_Static_assert(J_HOST_REGISTRY_SLOTS == 161u, "registry slots (152 + 9)");
_Static_assert(J_HOST_CAP_PATH == (1u << 10), "J_HOST_CAP_PATH bit");
_Static_assert(J_HOST_CAP_RANDOM == (1u << 11), "J_HOST_CAP_RANDOM bit");
_Static_assert(J_HOST_CAP_LOG == (1u << 12), "J_HOST_CAP_LOG bit");
_Static_assert(J_HOST_CAP_ASYNC == (1u << 13), "J_HOST_CAP_ASYNC bit");

/* ---- Process helper ---- */

static long test_pid(void) {
#if defined(_WIN32)
    return (long)_getpid();
#else
    return (long)getpid();
#endif
}

static unsigned g_seq = 0;

static void rnj_path(char* out, size_t cap, const char* suffix) {
    int n;
    g_seq++;
    n = snprintf(out, cap, "jadeer_rnj_%ld_%u%s", test_pid(), g_seq, suffix);
    CHECK(n > 0 && (size_t)n < cap);
}

static void os_mkdir(const char* path) {
#if defined(_WIN32)
    CHECK(_mkdir(path) == 0);
#else
    CHECK(mkdir(path, 0700) == 0);
#endif
}

static void os_rmdir(const char* path) {
#if defined(_WIN32)
    CHECK(_rmdir(path) == 0);
#else
    CHECK(rmdir(path) == 0);
#endif
}

static void file_write_raw(const char* path, const void* data, size_t len) {
    FILE* f = fopen(path, "wb");
    CHECK(f != NULL);
    if (len > 0) {
        CHECK(fwrite(data, 1, len, f) == len);
    }
    CHECK(fclose(f) == 0);
}

static char* file_read_raw(const char* path, size_t* out_len) {
    FILE* f = fopen(path, "rb");
    long sz;
    char* buf;
    CHECK(f != NULL);
    CHECK(fseek(f, 0, SEEK_END) == 0);
    sz = ftell(f);
    CHECK(sz >= 0);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    buf = (char*)malloc((size_t)sz + 1u);
    CHECK(buf != NULL);
    if (sz > 0) {
        CHECK(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    }
    buf[sz] = '\0';
    CHECK(fclose(f) == 0);
    *out_len = (size_t)sz;
    return buf;
}

static bool file_exists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) return false;
    fclose(f);
    return true;
}

static void expect_file_raw(const char* path, const void* data, size_t len) {
    size_t got_len = 0;
    char* got = file_read_raw(path, &got_len);
    CHECK(got_len == len);
    if (len > 0) CHECK(memcmp(got, data, len) == 0);
    free(got);
}

/* ---- Builder helpers (public API) ---- */

static uint32_t U(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JState* new_core_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    /* This file verifies host-builtin behavior across thousands of value
     * manipulations whose locals are intentionally not rooted (they predate
     * the automatic GC and hold handles across allocations by design).  The
     * automatic policy is therefore disabled for its states 鈥?explicit
     * collections and stress keep working (JADEER_AUTO_GC_CONTRACT
     * GC-T-E1 equivalence; GC-T-D3 test-revision allowance).  Automatic
     * triggering under an aggressive environment is covered by test_gc_auto
     * and the rest of the suite. */
    j_gc_set_auto(s, false);
    return s;
}

static JValue mk_str(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

/* An Array[int] whose BigInt elements are exactly the supplied raw bytes. */
static JValue mk_byte_array(JState* s, const unsigned char* data, size_t len) {
    JValue arr = j_array_new(s);
    size_t i;
    for (i = 0; i < len; ++i) {
        JValue item = j_bigint_from_i64(s, (int64_t)data[i]);
        j_array_push(s, arr, item);
    }
    return arr;
}

static JValue mk_fn(JState* s, const char* name, size_t arity, size_t locals,
                    const JValue* constants, size_t nconst,
                    const uint32_t* code, size_t code_len) {
    JValue name_value = mk_str(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, name_value, arity, locals, constants, nconst,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static JValue new_module(JState* s, const char* name) {
    return j_vm_module_new(s, mk_str(s, name));
}

static void reg_fn(JState* s, JValue mod, JValue fn) {
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
}

static JValue bind_name(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

static JResult call_b(JState* s, const char* name, const JValue* args,
                      size_t argc, JValue* out) {
    JValue h = bind_name(s, name);
    return j_function_call(s, h, args, argc, out);
}

static void expect_string(JState* s, JValue v, const char* want) {
    size_t n = strlen(want);
    CHECK(v.tag == JV_STRING);
    CHECK(j_string_len(s, v) == n);
    if (n > 0) CHECK(memcmp(j_string_data(s, v), want, n) == 0);
}

static void expect_string_n(JState* s, JValue v, const char* want, size_t n) {
    CHECK(v.tag == JV_STRING);
    CHECK(j_string_len(s, v) == n);
    if (n > 0) CHECK(memcmp(j_string_data(s, v), want, n) == 0);
}

static void expect_int(JState* s, JValue v, int64_t want) {
    int64_t got = 0;
    /* NF: i64-range int results are the JV_INT immediate. */
    CHECK(v.tag == JV_INT);
    CHECK(j_bigint_to_i64(s, v, &got) == JR_OK);
    CHECK(got == want);
}

static void expect_thrown(JState* s, JResult rc, JValue thr,
                          const char* cls_name, const char* msg) {
    JValue cls;
    JValue cn;
    JValue m;
    CHECK(rc == JR_ERR_THROWN);
    CHECK(j_value_is_throwable(thr));
    cls = j_throwable_class(s, thr);
    cn = j_class_name(s, cls);
    expect_string(s, cn, cls_name);
    m = j_throwable_message(s, thr);
    expect_string(s, m, msg);
    CHECK(j_throwable_cause(s, thr).tag == JV_NULL);
}

/* ---- Capturing IO sink ---- */

typedef struct Cap {
    char data[16384];
    size_t len;
    int calls;
    JResult ret;
} Cap;

static JResult cap_sink(void* ctx, const char* bytes, size_t len) {
    Cap* c = (Cap*)ctx;
    c->calls++;
    if (c->ret != JR_OK) return c->ret;
    if (len > sizeof(c->data) - c->len) return JR_ERR_RANGE;
    memcpy(c->data + c->len, bytes, len);
    c->len += len;
    return JR_OK;
}

/* ---- Tiny byte builder for hand-made images (frozen v2 record layout) ---- */

typedef struct TBuf {
    unsigned char* p;
    size_t len;
    size_t cap;
} TBuf;

static void tb_reserve(TBuf* b, size_t extra) {
    size_t need = b->len + extra;
    if (need <= b->cap) return;
    {
        size_t cap = b->cap == 0 ? 128 : b->cap;
        while (cap < need) cap *= 2;
        b->p = (unsigned char*)realloc(b->p, cap);
        CHECK(b->p != NULL);
        b->cap = cap;
    }
}

static void tb_u8(TBuf* b, unsigned v) {
    tb_reserve(b, 1);
    b->p[b->len++] = (unsigned char)v;
}

static void tb_u32(TBuf* b, uint32_t v) {
    tb_reserve(b, 4);
    b->p[b->len++] = (unsigned char)(v & 0xFFu);
    b->p[b->len++] = (unsigned char)((v >> 8) & 0xFFu);
    b->p[b->len++] = (unsigned char)((v >> 16) & 0xFFu);
    b->p[b->len++] = (unsigned char)((v >> 24) & 0xFFu);
}

static void tb_put(TBuf* b, const void* src, size_t n) {
    tb_reserve(b, n);
    memcpy(b->p + b->len, src, n);
    b->len += n;
}

static size_t tb_rec_begin(TBuf* b, unsigned char tag) {
    size_t len_pos;
    tb_u8(b, tag);
    len_pos = b->len;
    tb_u32(b, 0);
    return len_pos;
}

static void tb_rec_end(TBuf* b, size_t len_pos) {
    uint32_t bl = (uint32_t)(b->len - (len_pos + 4u));
    b->p[len_pos] = (unsigned char)(bl & 0xFFu);
    b->p[len_pos + 1] = (unsigned char)((bl >> 8) & 0xFFu);
    b->p[len_pos + 2] = (unsigned char)((bl >> 16) & 0xFFu);
    b->p[len_pos + 3] = (unsigned char)((bl >> 24) & 0xFFu);
}

static void tb_string(TBuf* b, const char* text) {
    size_t lp = tb_rec_begin(b, 0x04);
    tb_u32(b, (uint32_t)strlen(text));
    tb_put(b, text, strlen(text));
    tb_rec_end(b, lp);
}

static uint32_t t_rd32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void t_wr32(unsigned char* p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

/* Offset of the record with pool index `idx` (valid image assumed). */
static size_t t_rec_off(const unsigned char* img, uint32_t idx) {
    uint32_t pool = t_rd32(img + 16);
    size_t pos = 32;
    uint32_t i;
    CHECK(idx < pool);
    for (i = 0; i < pool; ++i) {
        if (i == idx) return pos;
        pos += 5u + (size_t)t_rd32(img + pos + 1);
    }
    CHECK(false);
    return 0;
}

static uint32_t t_count_tag(const unsigned char* img, unsigned tag) {
    uint32_t pool = t_rd32(img + 16);
    uint32_t n = 0;
    size_t pos = 32;
    uint32_t i;
    for (i = 0; i < pool; ++i) {
        unsigned tg = img[pos];
        uint32_t bl = t_rd32(img + pos + 1);
        if (tg == tag) n++;
        pos += 5u + (size_t)bl;
    }
    return n;
}

/* Hand-made v2 (or v1) image: module "m", function "main" whose constants are
 * HOST_BUILTIN / HOST_CLASS records naming `name`.  mode 0 = normal,
 * mode 1 = name_ref points at a non-STRING record, mode 2 = body_len 5. */
static void make_host_image(TBuf* b, unsigned version, int is_class,
                            const char* name, int dup, int mode) {
    unsigned char htag = is_class ? 0x0Du : 0x0Cu;
    uint32_t pool = dup ? 8u : 6u;
    uint32_t mod_idx = dup ? 7u : 5u;
    uint32_t fn_idx = dup ? 6u : 4u;
    size_t lp;
    unsigned char hdr[32];
    memset(hdr, 0, sizeof hdr);
    memcpy(hdr, "JADEERBC", 8);
    t_wr32(hdr + 8, version);
    t_wr32(hdr + 12, 0u); /* flags: no checksum */
    t_wr32(hdr + 16, pool);
    t_wr32(hdr + 20, mod_idx);
    tb_put(b, hdr, 32);

    tb_string(b, "m");     /* 0 */
    tb_string(b, "main");  /* 1 */
    tb_string(b, name);    /* 2 */
    lp = tb_rec_begin(b, htag); /* 3 */
    if (mode == 1) {
        tb_u32(b, mod_idx); /* module record: not a STRING */
    } else if (mode == 2) {
        tb_u32(b, 2u);
        tb_u8(b, 0u);
    } else {
        tb_u32(b, 2u);
    }
    tb_rec_end(b, lp);
    if (dup) {
        tb_string(b, name); /* 4 */
        lp = tb_rec_begin(b, htag); /* 5 */
        if (mode == 1) {
            tb_u32(b, mod_idx);
        } else if (mode == 2) {
            tb_u32(b, 4u);
            tb_u8(b, 0u);
        } else {
            tb_u32(b, 4u);
        }
        tb_rec_end(b, lp);
    }
    /* function record */
    lp = tb_rec_begin(b, 0x0Au);
    tb_u32(b, 1u);              /* name_ref -> "main" */
    tb_u32(b, 0u);              /* arity */
    tb_u32(b, 0u);              /* local_count */
    tb_u8(b, 0u);               /* flags */
    tb_u32(b, dup ? 2u : 1u);   /* const_count */
    tb_u32(b, 3u);
    if (dup) tb_u32(b, 5u);
    tb_u32(b, 2u);              /* code_len */
    tb_u32(b, U(JO_LOAD_CONST, 0));
    tb_u32(b, U(JO_RET, 0));
    tb_u32(b, 0u);              /* ex_count */
    tb_rec_end(b, lp);
    /* module record */
    lp = tb_rec_begin(b, 0x09u);
    tb_u8(b, 0x03u);
    tb_u32(b, 0u);              /* name_ref -> "m" */
    tb_u32(b, 1u);              /* function_count */
    tb_u32(b, fn_idx);
    tb_u32(b, 0u);              /* global_count */
    tb_rec_end(b, lp);
    (void)fn_idx;
}

/* ======================================================================== */
/* RN-J-P-01: registry / frozen core table / lazy binding                    */
/* ======================================================================== */

static const char* const k_builtin_names[152] = {
    "fs.read_text", "fs.write_text", "fs.list_dir", "fs.exists",
    "fs.is_dir", "stdout.write", "stdout.flush", "stderr.write",
    "stderr.flush", "proc.args", "proc.env", "time.monotonic_ms",
    "time.unix_ms", "bc.save_file", "fs.write_bytes", "fs.read_bytes",
    "str.len", "str.at", "str.starts_with", "str.ends_with",
    "str.from_int", "str.from_bool", "str.utf8_bytes", "num.float_bits",
    "bytes.concat", "bytes.fnv1a64", "conv.int", "conv.float",
    "conv.bool", "conv.string", "num.abs", "num.min",
    "num.max", "print.render", "assert.fail", "exception.new",
    "exception.message", "exception.with_cause", "fs.is_file", "fs.mkdir",
    "fs.remove", "fs.rename", "proc.env_has", "proc.env_or",
    "str.split", "str.trim", "str.trim_start", "str.trim_end",
    "str.trim_chars", "str.trim_start_chars", "str.trim_end_chars", "str.strip_edges",
    "str.contains", "str.find", "str.rfind", "str.replace",
    "str.to_upper", "str.to_lower", "str.substr", "str.left",
    "str.right", "str.repeat", "str.join", "range.new",
    "range.start", "range.stop", "range.step", "range.size",
    "range.is_empty", "range.has", "arr.size", "arr.is_empty",
    "arr.insert", "arr.erase", "arr.pop_at", "arr.clear",
    "arr.has", "arr.find", "arr.slice", "arr.reverse",
    "arr.sort", "arr.duplicate", "dict.size", "dict.is_empty",
    "dict.has", "dict.erase", "dict.clear", "dict.merge",
    "dict.duplicate", "io.write_line", "io.write_err_line", "io.write_bytes",
    "io.write_err_bytes", "io.read_line", "io.read_all", "io.read_all_bytes",
    "signal.connect", "signal.disconnect", "signal.is_connected",
    "signal.snapshot",
    /* Runtime Foundations std.json rows: Appendix A ids 101..112. */
    "json.parse", "json.is_valid", "json.stringify", "json.stringify_pretty",
    "json.kind", "json.is_null", "json.as_bool", "json.as_int",
    "json.as_float", "json.as_string", "json.as_array", "json.as_object",
    /* Runtime Foundations std.process rows: Appendix A ids 113..114. */
    "proc.run", "proc.run_bytes",
    /* Runtime Foundations std.path rows: Appendix A ids 115..123. */
    "path.join", "path.normalize", "path.basename", "path.dirname",
    "path.extname", "path.stem", "path.is_absolute", "path.relative",
    "path.separator",
    /* Runtime Foundations std.fs extension rows: Appendix A ids 124..129. */
    "fs.temp_dir", "fs.temp_file", "fs.temp_directory", "fs.walk",
    "fs.copy_file", "fs.copy_tree",
    /* Runtime Foundations std.log rows: Appendix A ids 130..139. */
    "log.default_logger", "log.create", "log.set_level", "log.log",
    "log.trace", "log.debug", "log.info", "log.warn", "log.error",
    "log.close",
    /* Runtime Foundations std.random rows: Appendix A ids 140..148. */
    "random.seed", "random.randomize", "random.next_u64", "random.next_int",
    "random.next_range", "random.next_float", "random.next_bool",
    "random.choice", "random.shuffle",
    /* async v1 append-only rows: Appendix A ids 149..152. */
    "async.new_task", "async.try_start", "async.sleep", "async.yield_now"
};
static const size_t k_builtin_arity[152] = {
    1, 2, 1, 1, 1, 1, 0, 1, 0, 0, 1, 0, 0, 1, 2, 1,
    1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2,
    2, 1, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 2, 1, 1, 1,
    2, 2, 2, 3, 2, 2, 2, 3, 1, 1, 3, 2, 2, 2, 2, 3,
    1, 1, 1, 1, 1, 2, 1, 1, 3, 2, 2, 1, 2, 2, 3, 1,
    1, 1, 1, 1, 2, 2, 1, 3, 1, 1, 1, 1, 1, 0, 0, 0,
    3, 3, 3, 2,
    /* std.json: all twelve rows have arity 1 except stringify_pretty. */
    1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1,
    /* proc.run / proc.run_bytes: full arity 5. */
    5, 5,
    /* std.path: one argument except relative(2) and separator(0). */
    1, 1, 1, 1, 1, 1, 1, 2, 0,
    /* std.fs extensions: temp_dir(0), temp_file/temp_directory(1),
     * walk(2), copy_file/copy_tree(3). */
    0, 1, 1, 2, 3, 3,
    /* std.log: default_logger(0), create(3), set_level(2), log(5),
     * trace/debug/info/warn/error(3), close(1). */
    0, 3, 2, 5, 3, 3, 3, 3, 3, 1,
    /* std.random: seed(1), randomize(0), next_u64(0), next_int(1),
     * next_range(2), next_float(0), next_bool(0), choice(1), shuffle(1). */
    1, 0, 0, 1, 2, 0, 0, 1, 1,
    /* async v1: new_task(1, variadic), try_start(1), sleep(1), yield_now(0). */
    1, 1, 1, 0
};
static const uint32_t k_builtin_caps[152] = {
    J_HOST_CAP_FS, J_HOST_CAP_FS, J_HOST_CAP_FS, J_HOST_CAP_FS,
    J_HOST_CAP_FS, J_HOST_CAP_IO, J_HOST_CAP_IO, J_HOST_CAP_IO,
    J_HOST_CAP_IO, J_HOST_CAP_PROC, J_HOST_CAP_PROC, J_HOST_CAP_TIME,
    J_HOST_CAP_TIME, J_HOST_CAP_BC, J_HOST_CAP_FS, J_HOST_CAP_FS,
    J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR,
    J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_NUM,
    J_HOST_CAP_BYTES, J_HOST_CAP_BYTES, J_HOST_CAP_STR, J_HOST_CAP_STR,
    J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_NUM, J_HOST_CAP_NUM,
    J_HOST_CAP_NUM, J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR,
    J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_FS, J_HOST_CAP_FS,
    J_HOST_CAP_FS, J_HOST_CAP_FS, J_HOST_CAP_PROC, J_HOST_CAP_PROC,
    J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR,
    J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR,
    J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR,
    J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR,
    J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_STR, J_HOST_CAP_NUM,
    J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM,
    J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM,
    J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM,
    J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM,
    J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM,
    J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM, J_HOST_CAP_NUM,
    J_HOST_CAP_NUM, J_HOST_CAP_IO, J_HOST_CAP_IO, J_HOST_CAP_IO,
    J_HOST_CAP_IO, J_HOST_CAP_IO, J_HOST_CAP_IO, J_HOST_CAP_IO,
    J_HOST_CAP_SIGNAL, J_HOST_CAP_SIGNAL, J_HOST_CAP_SIGNAL, J_HOST_CAP_SIGNAL,
    J_HOST_CAP_JSON, J_HOST_CAP_JSON, J_HOST_CAP_JSON, J_HOST_CAP_JSON,
    J_HOST_CAP_JSON, J_HOST_CAP_JSON, J_HOST_CAP_JSON, J_HOST_CAP_JSON,
    J_HOST_CAP_JSON, J_HOST_CAP_JSON, J_HOST_CAP_JSON, J_HOST_CAP_JSON,
    /* Runtime Foundations std.process: existing J_HOST_CAP_PROC bit. */
    J_HOST_CAP_PROC, J_HOST_CAP_PROC,
    /* Runtime Foundations std.path: the new J_HOST_CAP_PATH bit. */
    J_HOST_CAP_PATH, J_HOST_CAP_PATH, J_HOST_CAP_PATH, J_HOST_CAP_PATH,
    J_HOST_CAP_PATH, J_HOST_CAP_PATH, J_HOST_CAP_PATH, J_HOST_CAP_PATH,
    J_HOST_CAP_PATH,
    /* Runtime Foundations std.fs extensions: existing J_HOST_CAP_FS bit. */
    J_HOST_CAP_FS, J_HOST_CAP_FS, J_HOST_CAP_FS, J_HOST_CAP_FS,
    J_HOST_CAP_FS, J_HOST_CAP_FS,
    /* Runtime Foundations std.log: the new J_HOST_CAP_LOG bit. */
    J_HOST_CAP_LOG, J_HOST_CAP_LOG, J_HOST_CAP_LOG, J_HOST_CAP_LOG,
    J_HOST_CAP_LOG, J_HOST_CAP_LOG, J_HOST_CAP_LOG, J_HOST_CAP_LOG,
    J_HOST_CAP_LOG, J_HOST_CAP_LOG,
    /* Runtime Foundations std.random: the new J_HOST_CAP_RANDOM bit. */
    J_HOST_CAP_RANDOM, J_HOST_CAP_RANDOM, J_HOST_CAP_RANDOM,
    J_HOST_CAP_RANDOM, J_HOST_CAP_RANDOM, J_HOST_CAP_RANDOM,
    J_HOST_CAP_RANDOM, J_HOST_CAP_RANDOM, J_HOST_CAP_RANDOM,
    /* async v1: the appended J_HOST_CAP_ASYNC bit on all four rows. */
    J_HOST_CAP_ASYNC, J_HOST_CAP_ASYNC, J_HOST_CAP_ASYNC, J_HOST_CAP_ASYNC
};
static const bool k_builtin_variadic[152] = {
    false, false, false, false, false, false, false, false, false, false,
    false, false, false, false, false, false, false, false, false, false,
    false, false, false, false, false, false, false, false, false, false,
    false, true, true, false, false, false, false, false, false, false,
    false, false, false, false, false, false, false, false, false, false,
    false, false, false, false, false, false, false, false, false, false,
    false, false, false, false, false, false, false, false, false, false,
    false, false, false, false, false, false, false, false, false, false,
    false, false, false, false, false, false, false, false, false, false,
    false, false, false, false, false, false,
    false, false, false, false,
    false, false, false, false, false, false,
    false, false, false, false, false, false,
    false, false,
    /* std.path (9) + std.fs extensions (6): every row is non-variadic. */
    false, false, false, false, false, false, false, false, false,
    false, false, false, false, false, false,
    /* std.log (10) + std.random (9): every row is non-variadic. */
    false, false, false, false, false, false, false, false, false, false,
    false, false, false, false, false, false, false, false, false,
    /* async v1: async.new_task is variadic (min arity 1); the rest are not. */
    true, false, false, false
};
static const char* const k_class_names[9] = {
    "HostError", "HostNotFound", "HostIO", "HostBadArg", "HostRange",
    "HostInvalidUtf8", "HostBadState", "HostUnserializable", "AssertionError"
};

static void test_registry_table(void) {
    size_t i;
    JState* s;
    JValue sentinel;

    /* Frozen table rows: id/name/arity/variadic/caps (100 frozen rows
     * plus the 12 append-only Runtime Foundations std.json rows and the
     * 2 append-only std.process rows). */
    for (i = 0; i < 152; ++i) {
        const JHostBuiltinDesc* d = &j_host_core_table[i];
        CHECK(d->id == (uint32_t)(i + 1u));
        CHECK(strcmp(d->name, k_builtin_names[i]) == 0);
        CHECK(d->arity == k_builtin_arity[i]);
        CHECK(d->variadic == k_builtin_variadic[i]);
        CHECK(d->caps == k_builtin_caps[i]);
        CHECK(strlen(d->name) <= 64u);
    }
    for (i = 0; i < 9; ++i) {
        CHECK(strcmp(j_host_class_names[i], k_class_names[i]) == 0);
    }

    /* Unconfigured state behaves like NONE. */
    s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_auto(s, false); /* see new_core_state: handles are unrooted here */
    CHECK(s->builtins.configured == false);
    CHECK(j_host_builtin(s, "fs.read_text", 12).tag == JV_NULL);
    j_host_builtins_set(s, J_HOST_SET_NONE);
    CHECK(j_host_builtin(s, "fs.read_text", 12).tag == JV_NULL);
    CHECK(j_host_builtin(s, "proc.args", 9).tag == JV_NULL);
    j_rt_free(s);

    /* CORE: 152 names hit, JV_FUNCTION, arity/variadic/name, identity. */
    s = new_core_state();
    for (i = 0; i < 152; ++i) {
        JValue h = j_host_builtin(s, k_builtin_names[i],
                                  strlen(k_builtin_names[i]));
        JValue h2;
        CHECK(h.tag == JV_FUNCTION);
        CHECK(j_function_arity(s, h) == k_builtin_arity[i]);
        CHECK(j_function_is_variadic(s, h) == k_builtin_variadic[i]);
        expect_string(s, j_function_name(s, h), k_builtin_names[i]);
        h2 = bind_name(s, k_builtin_names[i]);
        CHECK(h2.tag == JV_FUNCTION && h2.as.ptr == h.as.ptr);
    }
    CHECK(j_host_builtin(s, "", 0).tag == JV_NULL);
    CHECK(j_host_builtin(s, NULL, 0).tag == JV_NULL);
    CHECK(j_host_builtin(s, "fs.read", 7).tag == JV_NULL);
    CHECK(j_host_builtin(s, "FS.READ_TEXT", 12).tag == JV_NULL);
    CHECK(j_host_builtin(s, "fs.read_textX", 13).tag == JV_NULL);
    {
        char with_nul[16];
        memcpy(with_nul, "fs.read_text", 12);
        with_nul[12] = '\0';
        with_nul[13] = 'x';
        CHECK(j_host_builtin(s, with_nul, 14).tag == JV_NULL);
        CHECK(j_host_builtin(s, with_nul, 13).tag == JV_NULL);
    }
    sentinel = bind_name(s, "proc.args");
    CHECK(j_host_builtin(s, "proc.args", 9).as.ptr == sentinel.as.ptr);
    j_rt_free(s);
    printf("RN-J-P-01 registry table: OK\n");
}

/* ======================================================================== */
/* RN-J-P-02 / P-14 / N-06: builtins happy path and boundary errors         */
/* ======================================================================== */

static void test_fs_builtins(void) {
    JState* s = new_core_state();
    char fpath[256], dpath[256], a_in_dir[400], b_in_dir[400], missing[256];
    JValue v;
    JValue out;
    JValue args[2];
    JResult rc;
    size_t i;

    rnj_path(fpath, sizeof fpath, ".txt");
    rnj_path(dpath, sizeof dpath, "_d");
    rnj_path(missing, sizeof missing, "_missing");
    os_mkdir(dpath);
    snprintf(a_in_dir, sizeof a_in_dir, "%s%c%s", dpath,
#if defined(_WIN32)
             '\\',
#else
             '/',
#endif
             "a.txt");
    snprintf(b_in_dir, sizeof b_in_dir, "%s%c%s", dpath,
#if defined(_WIN32)
             '\\',
#else
             '/',
#endif
             "b.txt");

    /* write -> read -> overwrite (truncate) */
    args[1] = mk_str(s, "hello\nworld");
    args[0] = mk_str(s, fpath);
    rc = call_b(s, "fs.write_text", args, 2, &out);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    rc = call_b(s, "fs.read_text", &args[0], 1, &out);
    CHECK(rc == JR_OK);
    expect_string(s, out, "hello\nworld");

    args[1] = mk_str(s, "xy");
    rc = call_b(s, "fs.write_text", args, 2, &out);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    rc = call_b(s, "fs.read_text", &args[0], 1, &out);
    CHECK(rc == JR_OK);
    expect_string(s, out, "xy");

    /* truncate to empty */
    args[1] = mk_str(s, "");
    rc = call_b(s, "fs.write_text", args, 2, &out);
    CHECK(rc == JR_OK);
    rc = call_b(s, "fs.read_text", &args[0], 1, &out);
    CHECK(rc == JR_OK);
    expect_string(s, out, "");
    CHECK(j_string_len(s, out) == 0);

    /* exists / is_dir: missing is false, never an error */
    rc = call_b(s, "fs.exists", &args[0], 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_BOOL && out.as.b == true);
    args[0] = mk_str(s, missing);
    rc = call_b(s, "fs.exists", &args[0], 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_BOOL && out.as.b == false);
    rc = call_b(s, "fs.is_dir", &args[0], 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_BOOL && out.as.b == false);

    args[0] = mk_str(s, dpath);
    rc = call_b(s, "fs.exists", &args[0], 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_BOOL && out.as.b == true);
    rc = call_b(s, "fs.is_dir", &args[0], 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_BOOL && out.as.b == true);

    args[0] = mk_str(s, fpath);
    rc = call_b(s, "fs.is_dir", &args[0], 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_BOOL && out.as.b == false);

    /* directory listing: names only, members included */
    args[0] = mk_str(s, a_in_dir);
    args[1] = mk_str(s, "A");
    CHECK(call_b(s, "fs.write_text", args, 2, &out) == JR_OK);
    args[0] = mk_str(s, b_in_dir);
    args[1] = mk_str(s, "B");
    CHECK(call_b(s, "fs.write_text", args, 2, &out) == JR_OK);
    args[0] = mk_str(s, dpath);
    rc = call_b(s, "fs.list_dir", &args[0], 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_ARRAY);
    CHECK(j_array_len(s, out) == 2);
    {
        bool saw_a = false, saw_b = false;
        for (i = 0; i < j_array_len(s, out); ++i) {
            JValue it = j_array_get(s, out, i);
            CHECK(it.tag == JV_STRING);
            if (j_string_equal(s, it, mk_str(s, "a.txt"))) saw_a = true;
            if (j_string_equal(s, it, mk_str(s, "b.txt"))) saw_b = true;
        }
        CHECK(saw_a && saw_b);
    }

    /* read_text on a directory -> HostIO */
    v = j_value_null();
    rc = call_b(s, "fs.read_text", &args[0], 1, &v);
    expect_thrown(s, rc, v, "HostIO", "fs.read_text: io");

    /* read_text missing -> HostNotFound */
    args[0] = mk_str(s, missing);
    v = j_value_null();
    rc = call_b(s, "fs.read_text", &args[0], 1, &v);
    expect_thrown(s, rc, v, "HostNotFound", "fs.read_text: not-found");

    /* list_dir missing -> HostNotFound; list_dir a file -> HostNotFound */
    v = j_value_null();
    rc = call_b(s, "fs.list_dir", &args[0], 1, &v);
    expect_thrown(s, rc, v, "HostNotFound", "fs.list_dir: not-found");
    args[0] = mk_str(s, fpath);
    v = j_value_null();
    rc = call_b(s, "fs.list_dir", &args[0], 1, &v);
    expect_thrown(s, rc, v, "HostNotFound", "fs.list_dir: not-found");

    /* write into a missing parent directory -> HostNotFound (no mkdir) */
    {
        char nested[512];
        snprintf(nested, sizeof nested, "%s%c%s", missing,
#if defined(_WIN32)
                 '\\'
#else
                 '/'
#endif
                 , "x.txt");
        args[0] = mk_str(s, nested);
        args[1] = mk_str(s, "z");
        v = j_value_null();
        rc = call_b(s, "fs.write_text", args, 2, &v);
        expect_thrown(s, rc, v, "HostNotFound", "fs.write_text: not-found");
    }

    /* tag violations are the internal channel: BAD_TAG, *out untouched */
    args[0] = j_value_float(1.5);
    v = j_value_bool(true);
    rc = call_b(s, "fs.read_text", &args[0], 1, &v);
    CHECK(rc == JR_ERR_BAD_TAG);
    CHECK(v.tag == JV_BOOL && v.as.b == true);
    args[0] = mk_str(s, fpath);
    args[1] = j_value_float(2.0);
    v = j_value_bool(true);
    rc = call_b(s, "fs.write_text", args, 2, &v);
    CHECK(rc == JR_ERR_BAD_TAG);
    CHECK(v.tag == JV_BOOL && v.as.b == true);
    /* arity is checked by j_function_call before the thunk: *out untouched */
    args[0] = mk_str(s, fpath);
    v = j_value_bool(true);
    rc = call_b(s, "fs.read_text", args, 0, &v);
    CHECK(rc == JR_ERR_ARITY);
    CHECK(v.tag == JV_BOOL && v.as.b == true);
    rc = call_b(s, "fs.read_text", args, 2, &v);
    CHECK(rc == JR_ERR_ARITY);

    /* invalid UTF-8 file content -> HostInvalidUtf8, zero objects */
    {
        char badf[256];
        size_t before;
        rnj_path(badf, sizeof badf, ".bad");
        {
            const unsigned char badb[3] = {0x61u, 0xFFu, 0x62u};
            file_write_raw(badf, badb, sizeof badb);
        }
        args[0] = mk_str(s, badf);
        before = j_gc_object_count(s);
        v = j_value_bool(true);
        rc = call_b(s, "fs.read_text", &args[0], 1, &v);
        expect_thrown(s, rc, v, "HostInvalidUtf8", "fs.read_text: invalid-utf8");
        /* the first failure may also create the HostInvalidUtf8 class; a
         * repeated failure adds only the throwable + message. */
        before = j_gc_object_count(s);
        v = j_value_bool(true);
        rc = call_b(s, "fs.read_text", &args[0], 1, &v);
        expect_thrown(s, rc, v, "HostInvalidUtf8", "fs.read_text: invalid-utf8");
        CHECK(j_gc_object_count(s) == before + 2u);
        remove(badf);
    }

    /* path key violations -> HostBadArg (empty, 4097 bytes, embedded NUL) */
    {
        JValue badarg;
        JValue o;
        JValue longstr;
        char* buf;
        args[0] = mk_str(s, "");
        o = j_value_null();
        rc = call_b(s, "fs.exists", &args[0], 1, &o);
        expect_thrown(s, rc, o, "HostBadArg", "fs.exists: bad-arg");

        buf = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 2u);
        CHECK(buf != NULL);
        memset(buf, 'a', J_PLATFORM_MAX_TEXT_BYTES + 1u);
        CHECK(j_string_new(s, buf, J_PLATFORM_MAX_TEXT_BYTES + 1u, &longstr) ==
              JR_OK);
        badarg = longstr;
        o = j_value_null();
        rc = call_b(s, "fs.read_text", &badarg, 1, &o);
        expect_thrown(s, rc, o, "HostBadArg", "fs.read_text: bad-arg");
        free(buf);

        CHECK(j_string_new(s, "a\0b", 3, &badarg) == JR_OK);
        o = j_value_null();
        rc = call_b(s, "fs.exists", &badarg, 1, &o);
        expect_thrown(s, rc, o, "HostBadArg", "fs.exists: bad-arg");
    }

    /* env name with '=' -> HostBadArg; missing env -> JV_NULL */
    {
        JValue name = mk_str(s, "JADEER_RNJ_NO_SUCH_VAR");
        JValue o = j_value_bool(true);
        rc = call_b(s, "proc.env", &name, 1, &o);
        CHECK(rc == JR_OK && o.tag == JV_NULL);
        name = mk_str(s, "JADEER_RNJ_UTF8_ENV");
        o = j_value_null();
        rc = call_b(s, "proc.env", &name, 1, &o);
        CHECK(rc == JR_OK);
        expect_string(s, o, "v\xC3\xA4lue");
        name = mk_str(s, "JADEER_RNJ_EMPTY_ENV");
        o = j_value_bool(true);
        rc = call_b(s, "proc.env", &name, 1, &o);
        CHECK(rc == JR_OK && o.tag == JV_NULL);
        name = mk_str(s, "A=B");
        o = j_value_bool(true);
        rc = call_b(s, "proc.env", &name, 1, &o);
        expect_thrown(s, rc, o, "HostBadArg", "proc.env: bad-arg");
    }

    remove(a_in_dir);
    remove(b_in_dir);
    os_rmdir(dpath);
    remove(fpath);
    j_rt_free(s);
    printf("RN-J-P-02/P-14/N-06 fs builtins: OK\n");
}

/* ======================================================================== */
/* t4: VM-provided Unicode scalar table (JADEER_UNICODE_RESOURCE_ADR, C')   */
/* ======================================================================== */

/* The exact virtual resource argument (always forward slashes, lowercase). */
#define UNI_ARG "compiler/src/lexer/unicode_scalars.txt"
#define UNI_BYTES 4382592u
#define UNI_SCALARS 1112064u
#define UNI_FNV1A64 10771696169951171557ULL

#if defined(_WIN32)
#define UNI_SEP "\\"
#else
#define UNI_SEP "/"
#endif
#define UNI_DIR1 "compiler"
#define UNI_DIR2 UNI_DIR1 UNI_SEP "src"
#define UNI_DIR3 UNI_DIR2 UNI_SEP "lexer"
#define UNI_PATH UNI_DIR3 UNI_SEP "unicode_scalars.txt"

static bool os_chdir(const char* path) {
#if defined(_WIN32)
    return _chdir(path) == 0;
#else
    return chdir(path) == 0;
#endif
}

static bool os_getcwd(char* buf, size_t cap) {
#if defined(_WIN32)
    return _getcwd(buf, (int)cap) != NULL;
#else
    return getcwd(buf, cap) != NULL;
#endif
}

/* Independent reference encoder for the virtual table.  Deliberately written
 * separately from the VM generator so a shared mistake cannot make both agree.
 * Returns the number of bytes written to `out` (capacity UNI_BYTES). */
static size_t reference_unicode_scalars(unsigned char* out) {
    size_t n = 0;
    unsigned cp;
    for (cp = 0; cp <= 0x10FFFFu; ++cp) {
        unsigned char tmp[4];
        size_t k = 0;
        size_t i;
        if (cp >= 0xD800u && cp <= 0xDFFFu) {
            continue;
        }
        if (cp < 0x80u) {
            tmp[k++] = (unsigned char)cp;
        } else if (cp < 0x800u) {
            tmp[k++] = (unsigned char)(0xC0u + (cp >> 6));
            tmp[k++] = (unsigned char)(0x80u + (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            tmp[k++] = (unsigned char)(0xE0u + (cp >> 12));
            tmp[k++] = (unsigned char)(0x80u + ((cp >> 6) & 0x3Fu));
            tmp[k++] = (unsigned char)(0x80u + (cp & 0x3Fu));
        } else {
            tmp[k++] = (unsigned char)(0xF0u + (cp >> 18));
            tmp[k++] = (unsigned char)(0x80u + ((cp >> 12) & 0x3Fu));
            tmp[k++] = (unsigned char)(0x80u + ((cp >> 6) & 0x3Fu));
            tmp[k++] = (unsigned char)(0x80u + (cp & 0x3Fu));
        }
        for (i = 0; i < k; ++i) {
            out[n++] = tmp[i];
        }
    }
    return n;
}

static uint64_t reference_fnv1a64(const unsigned char* p, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* The virtual resource is a host_builtins.c behaviour of HB_FS_READ_TEXT, so
 * it is exercised here through the public builtin-call bridge exactly like a
 * Jadeer program would call std.fs.read_text.  A private empty working
 * directory keeps the relative path away from any real repository file. */
static void test_unicode_resource_fallback(void) {
    JState* s = new_core_state();
    JValue path;
    JValue out;
    JValue out2;
    JValue v;
    JResult rc;
    char saved_cwd[4096];
    char work[160];
    unsigned char* ref;
    size_t ref_len;
    size_t mark;
    static const char* const k_other_paths[] = {
        "compiler/src/lexer/unicode_scalars.tx",
        "compiler/src/lexer/unicode_scalars.txt2",
        "compiler/src/lexer/UNICODE_SCALARS.txt",
        "compiler/src/lexer/unicode_scalars.txt ",
        "compiler/src/lexer/unicode_scalars.txt.",
        "xcompiler/src/lexer/unicode_scalars.txt",
        "compiler/src/lexer/unicode_scalars",
        "compiler/src/lexer/unicode_scalars.txt/x"
    };
    size_t i;

    CHECK(os_getcwd(saved_cwd, sizeof saved_cwd));
    rnj_path(work, sizeof work, "_unicode_work");
    os_mkdir(work);
    CHECK(os_chdir(work));

    ref = (unsigned char*)malloc(UNI_BYTES);
    CHECK(ref != NULL);
    ref_len = reference_unicode_scalars(ref);
    CHECK(ref_len == UNI_BYTES);
    CHECK(ref[0] == 0x00u && ref[1] == 0x01u && ref[127] == 0x7Fu);
    CHECK(ref[UNI_BYTES - 4u] == 0xF4u && ref[UNI_BYTES - 3u] == 0x8Fu &&
          ref[UNI_BYTES - 2u] == 0xBFu && ref[UNI_BYTES - 1u] == 0xBFu);

    mark = j_root_mark(s);
    path = mk_str(s, UNI_ARG);
    j_root_push(s, &path);

    /* 1. Missing real file + exact path -> synthesized ordinary GC String. */
    rc = call_b(s, "fs.read_text", &path, 1, &out);
    CHECK(rc == JR_OK);
    CHECK(out.tag == JV_STRING);
    CHECK(j_string_len(s, out) == UNI_BYTES);
    CHECK(j_string_data(s, out) != NULL);
    CHECK(memcmp(j_string_data(s, out), ref, UNI_BYTES) == 0);
    CHECK(j_string_codepoint_count(s, out) == UNI_SCALARS);
    CHECK(reference_fnv1a64((const unsigned char*)j_string_data(s, out), UNI_BYTES) ==
          UNI_FNV1A64);
    j_root_push(s, &out);

    /* 2. Every missing read makes a fresh GC string (no shared static buffer). */
    rc = call_b(s, "fs.read_text", &path, 1, &out2);
    CHECK(rc == JR_OK);
    CHECK(out2.tag == JV_STRING);
    CHECK(out2.as.ptr != out.as.ptr);
    CHECK(j_string_data(s, out2) != j_string_data(s, out));
    CHECK(j_string_len(s, out2) == UNI_BYTES);
    CHECK(memcmp(j_string_data(s, out2), ref, UNI_BYTES) == 0);
    j_root_push(s, &out2);

    /* 3. The result is GC-managed: it survives a collection while rooted and
     *    its bytes are unchanged (no temporary buffer ever handed out). */
    j_gc_collect(s);
    CHECK(out.tag == JV_STRING && j_string_len(s, out) == UNI_BYTES);
    CHECK(out2.tag == JV_STRING && j_string_len(s, out2) == UNI_BYTES);
    CHECK((unsigned char)j_string_data(s, out)[0] == 0x00u &&
          (unsigned char)j_string_data(s, out)[UNI_BYTES - 1u] == 0xBFu);
    CHECK(memcmp(j_string_data(s, out), ref, UNI_BYTES) == 0);

    /* 4. Only fs.read_text falls back.  exists/is_dir stay false and
     *    read_bytes keeps its HostNotFound error for the very same path. */
    rc = call_b(s, "fs.exists", &path, 1, &v);
    CHECK(rc == JR_OK && v.tag == JV_BOOL && v.as.b == false);
    rc = call_b(s, "fs.is_dir", &path, 1, &v);
    CHECK(rc == JR_OK && v.tag == JV_BOOL && v.as.b == false);
    rc = call_b(s, "fs.read_bytes", &path, 1, &v);
    expect_thrown(s, rc, v, "HostNotFound", "fs.read_bytes: not-found");
    v = j_value_null();
    rc = call_b(s, "fs.list_dir", &path, 1, &v);
    expect_thrown(s, rc, v, "HostNotFound", "fs.list_dir: not-found");

    /* 5. Other missing paths still throw HostNotFound from read_text. */
    for (i = 0; i < sizeof k_other_paths / sizeof k_other_paths[0]; ++i) {
        JValue other = mk_str(s, k_other_paths[i]);
        v = j_value_null();
        rc = call_b(s, "fs.read_text", &other, 1, &v);
        expect_thrown(s, rc, v, "HostNotFound", "fs.read_text: not-found");
    }

    /* 6. Real file wins: a one-byte file "X" is returned unchanged (not the
     *    synthesized table), even though it is not the canonical content. */
    os_mkdir(UNI_DIR1);
    os_mkdir(UNI_DIR2);
    os_mkdir(UNI_DIR3);
    file_write_raw(UNI_PATH, "X", 1);
    v = j_value_null();
    rc = call_b(s, "fs.read_text", &path, 1, &v);
    CHECK(rc == JR_OK);
    expect_string(s, v, "X");

    /* Real full-size canonical content read through the real file path. */
    file_write_raw(UNI_PATH, ref, UNI_BYTES);
    v = j_value_null();
    rc = call_b(s, "fs.read_text", &path, 1, &v);
    CHECK(rc == JR_OK);
    CHECK(v.tag == JV_STRING && j_string_len(s, v) == UNI_BYTES);
    CHECK(memcmp(j_string_data(s, v), ref, UNI_BYTES) == 0);

    /* 7. A real file with invalid UTF-8 keeps its old error (no fallback). */
    {
        const unsigned char bad[3] = {0x61u, 0xFFu, 0x62u};
        file_write_raw(UNI_PATH, bad, sizeof bad);
        v = j_value_null();
        rc = call_b(s, "fs.read_text", &path, 1, &v);
        expect_thrown(s, rc, v, "HostInvalidUtf8", "fs.read_text: invalid-utf8");
    }

    /* 8. A directory at the real path is an existing, unreadable path: the
     *    old HostIO error propagates and the synthesized table is NOT used. */
    CHECK(remove(UNI_PATH) == 0);
    os_mkdir(UNI_PATH);
    v = j_value_null();
    rc = call_b(s, "fs.read_text", &path, 1, &v);
    expect_thrown(s, rc, v, "HostIO", "fs.read_text: io");
    /* exists is true for that directory; read_text stays an error. */
    rc = call_b(s, "fs.exists", &path, 1, &v);
    CHECK(rc == JR_OK && v.tag == JV_BOOL && v.as.b == true);
    v = j_value_null();
    rc = call_b(s, "fs.read_text", &path, 1, &v);
    expect_thrown(s, rc, v, "HostIO", "fs.read_text: io");

    /* 9. After the directory is removed the fallback works again. */
    os_rmdir(UNI_PATH);
    v = j_value_null();
    rc = call_b(s, "fs.read_text", &path, 1, &v);
    CHECK(rc == JR_OK);
    CHECK(v.tag == JV_STRING && j_string_len(s, v) == UNI_BYTES);
    CHECK(memcmp(j_string_data(s, v), ref, UNI_BYTES) == 0);

    /* 10. GC stress: the string is allocated and returned correctly even when
     *     every GC allocation triggers a full collection. */
    {
        JValue stressed = j_value_null();
        j_gc_set_stress(s, true);
        rc = call_b(s, "fs.read_text", &path, 1, &stressed);
        j_gc_set_stress(s, false);
        CHECK(rc == JR_OK);
        CHECK(stressed.tag == JV_STRING && j_string_len(s, stressed) == UNI_BYTES);
        CHECK(memcmp(j_string_data(s, stressed), ref, UNI_BYTES) == 0);
    }

    /* Cleanup: back to the original cwd, remove the private tree. */
    os_rmdir(UNI_DIR3);
    os_rmdir(UNI_DIR2);
    os_rmdir(UNI_DIR1);
    CHECK(os_chdir(saved_cwd));
    os_rmdir(work);
    j_root_restore(s, mark);
    j_rt_free(s);
    free(ref);
    printf("t4 Unicode scalar virtual resource: OK\n");
}

static void test_fs_limits(void) {
    JState* s = new_core_state();
    char path[256];
    const size_t limit = J_FS_MAX_FILE_BYTES;
    char* big;
    size_t i;
    JValue args[1];
    JValue out;

    rnj_path(path, sizeof path, ".big");
    big = (char*)malloc(limit + 1u);
    CHECK(big != NULL);
    memset(big, 'a', limit + 1u);

    /* > 16 MiB -> HostRange; exactly 16 MiB -> success */
    file_write_raw(path, big, limit + 1u);
    args[0] = mk_str(s, path);
    out = j_value_null();
    CHECK(call_b(s, "fs.read_text", args, 1, &out) == JR_ERR_THROWN);
    {
        JValue cls = j_throwable_class(s, out);
        expect_string(s, j_class_name(s, cls), "HostRange");
        expect_string(s, j_throwable_message(s, out), "fs.read_text: range");
    }

    file_write_raw(path, big, limit);
    out = j_value_null();
    CHECK(call_b(s, "fs.read_text", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    CHECK(j_string_len(s, out) == limit);
    CHECK(j_string_data(s, out)[0] == 'a');
    CHECK(j_string_data(s, out)[limit - 1u] == 'a');

    /* write_text rejects a 4097-byte path before touching the OS */
    {
        char* longp = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 2u);
        JValue a[2];
        JValue o;
        CHECK(longp != NULL);
        for (i = 0; i < J_PLATFORM_MAX_TEXT_BYTES + 1u; ++i) {
            longp[i] = (char)('a' + (char)(i % 26u));
        }
        longp[J_PLATFORM_MAX_TEXT_BYTES + 1u] = '\0';
        a[0] = mk_str(s, longp);
        a[1] = mk_str(s, "x");
        o = j_value_null();
        CHECK(call_b(s, "fs.write_text", a, 2, &o) == JR_ERR_THROWN);
        expect_string(s, j_class_name(s, j_throwable_class(s, o)),
                      "HostBadArg");
        expect_string(s, j_throwable_message(s, o),
                      "fs.write_text: bad-arg");
        free(longp);
    }

    free(big);
    remove(path);
    j_rt_free(s);
    printf("RN-J-N-06 fs limits: OK\n");
}

/* ---- Appended raw-byte FS builtins: fs.write_bytes (id 15) / fs.read_bytes
 * (id 16).  Core table anchors are tested in test_registry_table; this
 * function covers raw roundtrip, all element byte values, truncation,
 * validation-before-write negatives, path/IO/limit errors, the bytecode call
 * channel and a v2 save/load roundtrip of handles 15 and 16. */
static void test_fs_byte_builtins(void) {
    JState* s = new_core_state();
    char fpath[256], dpath[256], missing[256], nested[600], bigpath[256];
    char bcpath[256];
    unsigned char raw[256];
    static const unsigned char sample[7] = {
        0x00u, 0x01u, 0x7Fu, 0x80u, 0xC3u, 0x28u, 0xFFu
    };
    static const char keep[] = "KEEP-OLD";
    JValue pathv, arr, args[2], out;
    JResult rc;
    size_t i, n;
    char* got;

    rnj_path(fpath, sizeof fpath, ".bin");
    rnj_path(dpath, sizeof dpath, "_byted");
    rnj_path(missing, sizeof missing, "_bytemiss");
    rnj_path(bigpath, sizeof bigpath, "_bytebig");
    rnj_path(bcpath, sizeof bcpath, "_bytes.jbc");
    os_mkdir(dpath);
    snprintf(nested, sizeof nested, "%s%c%s", missing,
#if defined(_WIN32)
             '\\'
#else
             '/'
#endif
             , "x.bin");
    for (i = 0; i < 256u; ++i) raw[i] = (unsigned char)i;

    pathv = mk_str(s, fpath);

    /* write_bytes: all 256 byte values accepted and written raw. */
    arr = mk_byte_array(s, raw, 256u);
    args[0] = pathv;
    args[1] = arr;
    out = j_value_bool(true);
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    expect_file_raw(fpath, raw, 256u);

    /* read_bytes: arbitrary binary content (NUL, 0x80..0xFF, invalid UTF-8
     * sequences) comes back as an equal-length Array[int]. */
    out = j_value_null();
    rc = call_b(s, "fs.read_bytes", &pathv, 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_ARRAY);
    CHECK(j_array_len(s, out) == 256u);
    for (i = 0; i < 256u; ++i) {
        JValue el = j_array_get(s, out, i);
        int64_t value = -1;
    /* NF: i64-range int results are the JV_INT immediate. */
        CHECK(el.tag == JV_INT);
        CHECK(j_bigint_to_i64(s, el, &value) == JR_OK);
        CHECK(value == (int64_t)i);
    }

    /* Truncating overwrite with a small non-UTF-8 sample. */
    file_write_raw(fpath, "a-longer-old-content", strlen("a-longer-old-content"));
    arr = mk_byte_array(s, sample, sizeof sample);
    args[1] = arr;
    out = j_value_null();
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    expect_file_raw(fpath, sample, sizeof sample);
    out = j_value_null();
    rc = call_b(s, "fs.read_bytes", &pathv, 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_ARRAY);
    CHECK(j_array_len(s, out) == sizeof sample);
    for (i = 0; i < sizeof sample; ++i) {
        JValue el = j_array_get(s, out, i);
        int64_t value = -1;
    /* NF: i64-range int results are the JV_INT immediate. */
        CHECK(el.tag == JV_INT);
        CHECK(j_bigint_to_i64(s, el, &value) == JR_OK);
        CHECK(value == (int64_t)sample[i]);
    }

    /* Empty Array[int] truncates to an empty file; reading it yields len 0. */
    file_write_raw(fpath, "old", 3);
    arr = j_array_new(s);
    args[1] = arr;
    out = j_value_null();
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    expect_file_raw(fpath, "", 0);
    out = j_value_null();
    rc = call_b(s, "fs.read_bytes", &pathv, 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_ARRAY);
    CHECK(j_array_len(s, out) == 0u);

    /* Seed an old file: every rejected write below must leave it intact. */
    file_write_raw(fpath, keep, strlen(keep));
    args[0] = pathv;

    /* Argument tag errors -> internal JR_ERR_BAD_TAG (out untouched). */
    args[1] = mk_str(s, "not-an-array");
    out = j_value_bool(true);
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL && out.as.b == true);
    args[1] = j_value_float(1.0);
    out = j_value_bool(true);
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL && out.as.b == true);
    args[1] = j_value_null();
    out = j_value_bool(true);
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL && out.as.b == true);
    expect_file_raw(fpath, keep, strlen(keep));

    arr = mk_byte_array(s, sample, 1u);
    args[1] = arr;
    /* Arity mismatches are rejected by j_function_call before the thunk. */
    out = j_value_bool(true);
    rc = call_b(s, "fs.write_bytes", args, 1, &out);
    CHECK(rc == JR_ERR_ARITY && out.tag == JV_BOOL && out.as.b == true);
    rc = call_b(s, "fs.write_bytes", args, 3, &out);
    CHECK(rc == JR_ERR_ARITY && out.tag == JV_BOOL && out.as.b == true);
    rc = call_b(s, "fs.read_bytes", args, 0, &out);
    CHECK(rc == JR_ERR_ARITY && out.tag == JV_BOOL && out.as.b == true);
    rc = call_b(s, "fs.read_bytes", args, 2, &out);
    CHECK(rc == JR_ERR_ARITY && out.tag == JV_BOOL && out.as.b == true);
    expect_file_raw(fpath, keep, strlen(keep));

    /* Path tag errors -> JR_ERR_BAD_TAG for both builtins. */
    args[0] = j_value_float(1.5);
    out = j_value_bool(true);
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL && out.as.b == true);
    out = j_value_bool(true);
    rc = call_b(s, "fs.read_bytes", args, 1, &out);
    CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL && out.as.b == true);
    expect_file_raw(fpath, keep, strlen(keep));
    args[0] = pathv;

    /* Non-int elements after a valid prefix -> HostBadArg; no byte is
     * written, so the old file stays byte-identical. */
    {
        JValue bads[4];
        size_t k;
        bads[0] = j_value_bool(true);
        bads[1] = j_value_float(65.0);
        bads[2] = mk_str(s, "65");
        bads[3] = j_value_null();
        for (k = 0; k < 4u; ++k) {
            arr = j_array_new(s);
            j_array_push(s, arr, j_bigint_from_i64(s, 65));
            j_array_push(s, arr, bads[k]);
            args[0] = pathv;
            args[1] = arr;
            out = j_value_null();
            rc = call_b(s, "fs.write_bytes", args, 2, &out);
            expect_thrown(s, rc, out, "HostBadArg",
                          "fs.write_bytes: bad-arg");
            expect_file_raw(fpath, keep, strlen(keep));
        }
    }

    /* Int elements outside 0..=255 (negative, 256, beyond int64 on both
     * sides) after a valid prefix -> HostRange; old file unchanged. */
    {
        static const char* const huge_text[3] = {
            "256", "9223372036854775808",
            "-9223372036854775809"
        };
        JValue bads[5];
        size_t k;
        bads[0] = j_bigint_from_i64(s, -1);
        for (k = 0; k < 3u; ++k) {
            CHECK(j_bigint_parse(s, huge_text[k], strlen(huge_text[k]),
                                 &bads[k + 1u]) == JR_OK);
        }
        bads[4] = j_bigint_from_i64(s, 255 + 1);
        for (k = 0; k < 5u; ++k) {
            arr = j_array_new(s);
            j_array_push(s, arr, j_bigint_from_i64(s, 65));
            j_array_push(s, arr, bads[k]);
            args[0] = pathv;
            args[1] = arr;
            out = j_value_null();
            rc = call_b(s, "fs.write_bytes", args, 2, &out);
            expect_thrown(s, rc, out, "HostRange", "fs.write_bytes: range");
            expect_file_raw(fpath, keep, strlen(keep));
        }
    }

    /* Path key violations (empty, embedded NUL, 4097 bytes) -> HostBadArg
     * before any OS call, for both builtins. */
    arr = mk_byte_array(s, sample, sizeof sample);
    args[1] = arr;
    args[0] = mk_str(s, "");
    out = j_value_null();
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    expect_thrown(s, rc, out, "HostBadArg", "fs.write_bytes: bad-arg");
    out = j_value_null();
    rc = call_b(s, "fs.read_bytes", args, 1, &out);
    expect_thrown(s, rc, out, "HostBadArg", "fs.read_bytes: bad-arg");
    CHECK(j_string_new(s, "a\0b", 3, &args[0]) == JR_OK);
    out = j_value_null();
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    expect_thrown(s, rc, out, "HostBadArg", "fs.write_bytes: bad-arg");
    out = j_value_null();
    rc = call_b(s, "fs.read_bytes", args, 1, &out);
    expect_thrown(s, rc, out, "HostBadArg", "fs.read_bytes: bad-arg");
    {
        char* longp = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 2u);
        CHECK(longp != NULL);
        memset(longp, 'b', J_PLATFORM_MAX_TEXT_BYTES + 1u);
        longp[J_PLATFORM_MAX_TEXT_BYTES + 1u] = '\0';
        args[0] = mk_str(s, longp);
        out = j_value_null();
        rc = call_b(s, "fs.write_bytes", args, 2, &out);
        expect_thrown(s, rc, out, "HostBadArg", "fs.write_bytes: bad-arg");
        out = j_value_null();
        rc = call_b(s, "fs.read_bytes", args, 1, &out);
        expect_thrown(s, rc, out, "HostBadArg", "fs.read_bytes: bad-arg");
        free(longp);
    }
    expect_file_raw(fpath, keep, strlen(keep));

    /* OS errors: missing parent on write, directory as target on both. */
    args[0] = mk_str(s, nested);
    out = j_value_null();
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    expect_thrown(s, rc, out, "HostNotFound", "fs.write_bytes: not-found");
    CHECK(!file_exists(nested));
    args[0] = mk_str(s, dpath);
    out = j_value_null();
    rc = call_b(s, "fs.write_bytes", args, 2, &out);
    expect_thrown(s, rc, out, "HostIO", "fs.write_bytes: io");
    out = j_value_null();
    rc = call_b(s, "fs.read_bytes", args, 1, &out);
    expect_thrown(s, rc, out, "HostIO", "fs.read_bytes: io");

    /* Read errors: missing -> HostNotFound, directory -> HostIO. */
    args[0] = mk_str(s, missing);
    out = j_value_null();
    rc = call_b(s, "fs.read_bytes", args, 1, &out);
    expect_thrown(s, rc, out, "HostNotFound", "fs.read_bytes: not-found");
    args[0] = mk_str(s, dpath);
    out = j_value_null();
    rc = call_b(s, "fs.read_bytes", args, 1, &out);
    expect_thrown(s, rc, out, "HostIO", "fs.read_bytes: io");

    /* 16 MiB + 1 bytes -> HostRange, with no giant Array[int] constructed. */
    {
        const size_t limit = J_FS_MAX_FILE_BYTES;
        char* big = (char*)malloc(limit + 1u);
        CHECK(big != NULL);
        memset(big, 'A', limit + 1u);
        file_write_raw(bigpath, big, limit + 1u);
        args[0] = mk_str(s, bigpath);
        out = j_value_null();
        rc = call_b(s, "fs.read_bytes", args, 1, &out);
        expect_thrown(s, rc, out, "HostRange", "fs.read_bytes: range");
        free(big);
        remove(bigpath);
    }
    expect_file_raw(fpath, keep, strlen(keep));

    /* Bytecode JO_CALL path: main() calls write_bytes(path, data) then
     * read_bytes(path) and returns the array.  Constants may be the registry
     * handles themselves and an Array value. */
    {
        JValue k[4];
        uint32_t code[9];
        JValue mod;
        JValue fn;
        JValue outv = j_value_null();

        arr = mk_byte_array(s, sample, sizeof sample);
        k[0] = bind_name(s, "fs.write_bytes");
        k[1] = pathv;
        k[2] = arr;
        k[3] = bind_name(s, "fs.read_bytes");
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_LOAD_CONST, 2);
        code[3] = U(JO_CALL, 2);
        code[4] = U(JO_POP, 0);
        code[5] = U(JO_LOAD_CONST, 3);
        code[6] = U(JO_LOAD_CONST, 1);
        code[7] = U(JO_CALL, 1);
        code[8] = U(JO_RET, 0);
        mod = new_module(s, "rnj_byte_vm");
        fn = mk_fn(s, "main", 0, 0, k, 4, code, 9);
        reg_fn(s, mod, fn);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        rc = j_vm_run(s, fn, NULL, 0, &outv);
        CHECK(rc == JR_OK && outv.tag == JV_ARRAY);
        CHECK(j_array_len(s, outv) == sizeof sample);
        for (i = 0; i < sizeof sample; ++i) {
            JValue el = j_array_get(s, outv, i);
            int64_t value = -1;
    /* NF: i64-range int results are the JV_INT immediate. */
            CHECK(el.tag == JV_INT);
            CHECK(j_bigint_to_i64(s, el, &value) == JR_OK);
            CHECK(value == (int64_t)sample[i]);
        }
        expect_file_raw(fpath, sample, sizeof sample);
    }

    /* v2 save/load roundtrip: handles 15 and 16 are emitted as HOST_BUILTIN
     * records by name and rebind to the same per-state cached handles. */
    {
        JValue k2[2];
        uint32_t c2[4];
        JValue mod2;
        JValue fn2;
        JValue loaded = j_value_null();
        JValue lfn;

        k2[0] = bind_name(s, "fs.write_bytes");
        k2[1] = bind_name(s, "fs.read_bytes");
        c2[0] = U(JO_LOAD_CONST, 0);
        c2[1] = U(JO_POP, 0);
        c2[2] = U(JO_LOAD_CONST, 1);
        c2[3] = U(JO_RET, 0);
        mod2 = new_module(s, "rnj_byte_jbc");
        fn2 = mk_fn(s, "main", 0, 0, k2, 2, c2, 4);
        reg_fn(s, mod2, fn2);
        CHECK(j_bc_save_file(s, mod2, bcpath, strlen(bcpath)) == JR_OK);
        got = file_read_raw(bcpath, &n);
        CHECK(n > 32u && memcmp(got, "JADEERBC", 8) == 0);
        CHECK(t_rd32((const unsigned char*)got + 8) == 3u);
        free(got);
        CHECK(j_bc_load_file(s, bcpath, strlen(bcpath), &loaded) == JR_OK);
        CHECK(loaded.tag == JV_OBJECT);
        lfn = j_vm_module_find_function(s, loaded, mk_str(s, "main"));
        CHECK(j_vm_function_const_at(s, lfn, 0).tag == JV_FUNCTION);
        CHECK(j_vm_function_const_at(s, lfn, 0).as.ptr == k2[0].as.ptr);
        CHECK(j_vm_function_const_at(s, lfn, 1).as.ptr == k2[1].as.ptr);
        CHECK(j_vm_validate(s, lfn) == JR_OK);
        remove(bcpath);
    }

    remove(fpath);
    os_rmdir(dpath);
    j_rt_free(s);
    printf("native fs byte builtins (write_bytes/read_bytes): OK\n");
}

/* ======================================================================== */
/* RN-J 搂18: pure string / format builtins (ids 17..22)                      */
/* ======================================================================== */

#define TS_ZHONG "\xE4\xB8\xAD"
#define TS_WEN "\xE6\x96\x87"
#define TS_EMOJI "\xF0\x9F\x98\x80"
#define TS_BOM "\xEF\xBB\xBF"
#define TS_U10FFFF "\xF4\x8F\xBF\xBF"
#define TS_COMBINING "\xCC\x81"

static void test_str_builtins(void) {
    JState* s = new_core_state();
    JValue out;
    JValue a[3];
    JResult rc;
    size_t i;

    /* ---- str.len: Unicode scalar count (not UTF-8 byte length) ---- */
    {
        static const struct {
            const char* bytes;
            size_t blen;
            int64_t scalars;
        } cases[] = {
            {"", 0, 0},
            {"abc", 3, 3},
            {TS_ZHONG TS_WEN, 6, 2},                /* CJK: 2 scalars, 6 bytes */
            {"a" TS_ZHONG TS_EMOJI "b", 9, 4},      /* 1 + 3 + 4 + 1 */
            {TS_EMOJI, 4, 1},                       /* U+1F600 emoji */
            {TS_BOM, 3, 1},                         /* U+FEFF BOM */
            {TS_BOM "z", 4, 2},
            {"e" TS_COMBINING, 3, 2},               /* combining mark separate */
            {TS_U10FFFF, 4, 1},                     /* U+10FFFF */
            {"\xC2\x80", 2, 1},                     /* U+0080 */
            {"\xE0\xA0\x80", 3, 1},                 /* U+0800 */
            {"\xED\x9F\xBF", 3, 1},                 /* U+D7FF */
            {"\xEE\x80\x80", 3, 1},                 /* U+E000 */
            {"\x7F", 1, 1}
        };
        for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            CHECK(j_string_new(s, cases[i].bytes, cases[i].blen, &a[0]) ==
                  JR_OK);
            CHECK(j_string_len(s, a[0]) == cases[i].blen); /* byte length */
            out = j_value_null();
            rc = call_b(s, "str.len", &a[0], 1, &out);
            CHECK(rc == JR_OK);
            expect_int(s, out, cases[i].scalars);
        }
        /* Embedded NUL is a valid scalar inside a JString. */
        CHECK(j_string_new(s, "a\0b", 3, &a[0]) == JR_OK);
        out = j_value_null();
        rc = call_b(s, "str.len", &a[0], 1, &out);
        CHECK(rc == JR_OK);
        expect_int(s, out, 3);
    }

    /* ---- str.at: 0-based scalar index -> fresh single-scalar JString ---- */
    {
        static const char* const want[4] = {"a", TS_ZHONG, TS_EMOJI, "b"};
        static const size_t want_len[4] = {1, 3, 4, 1};
        CHECK(j_string_new(s, "a" TS_ZHONG TS_EMOJI "b", 9, &a[0]) == JR_OK);
        for (i = 0; i < 4; ++i) {
            a[1] = j_bigint_from_i64(s, (int64_t)i);
            out = j_value_null();
            rc = call_b(s, "str.at", a, 2, &out);
            CHECK(rc == JR_OK);
            expect_string_n(s, out, want[i], want_len[i]);
            CHECK(out.as.ptr != a[0].as.ptr); /* fresh copy, never a view */
        }
        /* BOM at scalar 0; the following 'x' at scalar 1. */
        CHECK(j_string_new(s, TS_BOM "x", 4, &a[0]) == JR_OK);
        a[1] = j_bigint_from_i64(s, 0);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        CHECK(rc == JR_OK);
        expect_string_n(s, out, TS_BOM, 3);
        a[1] = j_bigint_from_i64(s, 1);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        CHECK(rc == JR_OK);
        expect_string(s, out, "x");
        /* U+10FFFF and a following ASCII scalar. */
        CHECK(j_string_new(s, TS_U10FFFF "!", 5, &a[0]) == JR_OK);
        a[1] = j_bigint_from_i64(s, 0);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        CHECK(rc == JR_OK);
        expect_string_n(s, out, TS_U10FFFF, 4);
        a[1] = j_bigint_from_i64(s, 1);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        CHECK(rc == JR_OK);
        expect_string(s, out, "!");
        /* Combining mark is its own scalar (no grapheme normalization). */
        CHECK(j_string_new(s, "e" TS_COMBINING, 3, &a[0]) == JR_OK);
        a[1] = j_bigint_from_i64(s, 0);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        CHECK(rc == JR_OK);
        expect_string(s, out, "e");
        a[1] = j_bigint_from_i64(s, 1);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        CHECK(rc == JR_OK);
        expect_string_n(s, out, TS_COMBINING, 2);
        /* Embedded NUL scalar round-trips as a length-1 JString. */
        CHECK(j_string_new(s, "a\0b", 3, &a[0]) == JR_OK);
        a[1] = j_bigint_from_i64(s, 1);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        CHECK(rc == JR_OK);
        expect_string_n(s, out, "\0", 1);
        CHECK(memcmp(j_string_data(s, out), "\0", 1) == 0);
    }

    /* ---- str.at: negative / out-of-range / non-i64 indices -> HostRange ---- */
    {
        JValue idx[8];
        a[0] = mk_str(s, "abc");
        idx[0] = j_bigint_from_i64(s, -1);
        idx[1] = j_bigint_from_i64(s, -2);
        idx[2] = j_bigint_from_i64(s, 3);
        idx[3] = j_bigint_from_i64(s, 4);
        idx[4] = j_bigint_from_i64(s, INT64_MAX);
        idx[5] = j_bigint_from_i64(s, INT64_MIN);
        CHECK(j_bigint_parse(s, "9223372036854775808", 19, &idx[6]) == JR_OK);
        CHECK(j_bigint_parse(s, "-9223372036854775809", 20, &idx[7]) == JR_OK);
        for (i = 0; i < 8; ++i) {
            a[1] = idx[i];
            out = j_value_null();
            rc = call_b(s, "str.at", a, 2, &out);
            expect_thrown(s, rc, out, "HostRange", "str.at: range");
        }
        /* Huge arbitrary-precision indices on both sides -> HostRange. */
        {
            JValue big;
            CHECK(j_bigint_parse(
                      s, "12345678901234567890123456789012345678901234567890",
                      50, &big) == JR_OK);
            a[1] = big;
            out = j_value_null();
            rc = call_b(s, "str.at", a, 2, &out);
            expect_thrown(s, rc, out, "HostRange", "str.at: range");
            CHECK(j_bigint_parse(
                      s, "-12345678901234567890123456789012345678901234567890",
                      51, &big) == JR_OK);
            a[1] = big;
            out = j_value_null();
            rc = call_b(s, "str.at", a, 2, &out);
            expect_thrown(s, rc, out, "HostRange", "str.at: range");
        }
        /* Empty string: every index is out of range. */
        a[0] = mk_str(s, "");
        a[1] = j_bigint_from_i64(s, 0);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        expect_thrown(s, rc, out, "HostRange", "str.at: range");
        /* The failed calls never modified the source string. */
        a[0] = mk_str(s, "abc");
        a[1] = j_bigint_from_i64(s, 3);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        expect_thrown(s, rc, out, "HostRange", "str.at: range");
        expect_string(s, a[0], "abc");
    }

    /* ---- multi-thousand-scalar string: len / last scalar / boundary ---- */
    {
        char* longbuf = (char*)malloc(10000u * 3u);
        CHECK(longbuf != NULL);
        for (i = 0; i < 10000u; ++i) memcpy(longbuf + i * 3u, TS_ZHONG, 3u);
        CHECK(j_string_new(s, longbuf, 30000u, &a[0]) == JR_OK);
        free(longbuf);
        CHECK(j_string_len(s, a[0]) == 30000u);
        out = j_value_null();
        rc = call_b(s, "str.len", &a[0], 1, &out);
        CHECK(rc == JR_OK);
        expect_int(s, out, 10000);
        a[1] = j_bigint_from_i64(s, 9999);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        CHECK(rc == JR_OK);
        expect_string_n(s, out, TS_ZHONG, 3);
        a[1] = j_bigint_from_i64(s, 10000);
        out = j_value_null();
        rc = call_b(s, "str.at", a, 2, &out);
        expect_thrown(s, rc, out, "HostRange", "str.at: range");
    }

    /* ---- str.starts_with / str.ends_with ---- */
    {
        static const struct {
            const char* text;
            const char* affix;
            bool starts;
            bool ends;
        } cases[] = {
            {"hello", "he", true, false},
            {"hello", "lo", false, true},
            {"hello", "hello", true, true},
            {"hello", "hell", true, false},
            {"hello", "ello", false, true},
            {"hello", "", true, true},
            {"", "", true, true},
            {"", "a", false, false},
            {"hello", "hellox", false, false},
            {"hello", "He", false, false},
            {"hello", "LLO", false, false},
            {"hello", "l", false, false},
            {TS_ZHONG TS_WEN "abc", TS_ZHONG, true, false},
            {TS_ZHONG TS_WEN "abc", TS_WEN "abc", false, true},
            {TS_ZHONG TS_WEN "abc", "abc", false, true},
            {TS_ZHONG TS_WEN "abc", TS_ZHONG TS_WEN, true, false},
            {TS_ZHONG TS_WEN "abc", TS_WEN "a", false, false},
            {TS_EMOJI "x" TS_EMOJI, TS_EMOJI, true, true},
            {TS_EMOJI "x" TS_EMOJI, "x" TS_EMOJI, false, true},
            {TS_EMOJI "x" TS_EMOJI, TS_EMOJI "x", true, false},
            {TS_BOM "abc", TS_BOM, true, false},
            {TS_BOM "abc", "abc", false, true},
            {"e" TS_COMBINING, "e", true, false},
            {"e" TS_COMBINING, TS_COMBINING, false, true},
            {"abc", "abcd", false, false}
        };
        for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            a[0] = mk_str(s, cases[i].text);
            a[1] = mk_str(s, cases[i].affix);
            out = j_value_null();
            rc = call_b(s, "str.starts_with", a, 2, &out);
            CHECK(rc == JR_OK);
            CHECK(out.tag == JV_BOOL && out.as.b == cases[i].starts);
            out = j_value_null();
            rc = call_b(s, "str.ends_with", a, 2, &out);
            CHECK(rc == JR_OK);
            CHECK(out.tag == JV_BOOL && out.as.b == cases[i].ends);
        }
    }

    /* ---- str.from_int: canonical decimal for arbitrary-precision ints ---- */
    {
        static const struct {
            const char* in;
            const char* want;
        } cases[] = {
            {"0", "0"},
            {"-0", "0"},
            {"000123", "123"},
            {"1", "1"},
            {"-1", "-1"},
            {"42", "42"},
            {"-42", "-42"},
            {"9007199254740993", "9007199254740993"},
            {"9223372036854775807", "9223372036854775807"},
            {"-9223372036854775808", "-9223372036854775808"},
            {"9223372036854775808", "9223372036854775808"},
            {"-9223372036854775809", "-9223372036854775809"},
            {"18446744073709551615", "18446744073709551615"},
            {"18446744073709551616", "18446744073709551616"},
            {"-18446744073709551616", "-18446744073709551616"},
            {"340282366920938463463374607431768211455",
             "340282366920938463463374607431768211455"},
            {"340282366920938463463374607431768211456",
             "340282366920938463463374607431768211456"},
            {"-340282366920938463463374607431768211456",
             "-340282366920938463463374607431768211456"}
        };
        for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            JValue inval;
            JValue back;
            CHECK(j_bigint_parse(s, cases[i].in, strlen(cases[i].in), &inval) ==
                  JR_OK);
            a[0] = inval;
            out = j_value_null();
            rc = call_b(s, "str.from_int", a, 1, &out);
            CHECK(rc == JR_OK);
            CHECK(out.tag == JV_STRING);
            expect_string(s, out, cases[i].want);
            CHECK(j_bigint_parse(s, j_string_data(s, out),
                                 j_string_len(s, out), &back) == JR_OK);
            CHECK(j_bigint_cmp(s, back, inval) == 0);
        }
        /* Long multi-limb values: 10^150 and -10^150 (151 digits). */
        {
            char dec[160];
            char decneg[161];
            JValue inval;
            JValue back;
            dec[0] = '1';
            for (i = 1; i <= 150; ++i) dec[i] = '0';
            dec[151] = '\0';
            decneg[0] = '-';
            memcpy(decneg + 1, dec, 152u);
            for (i = 0; i < 2; ++i) {
                const char* text = (i == 0) ? dec : decneg;
                CHECK(j_bigint_parse(s, text, strlen(text), &inval) == JR_OK);
                a[0] = inval;
                out = j_value_null();
                rc = call_b(s, "str.from_int", a, 1, &out);
                CHECK(rc == JR_OK);
                expect_string(s, out, text);
                CHECK(j_bigint_parse(s, j_string_data(s, out),
                                     j_string_len(s, out), &back) == JR_OK);
                CHECK(j_bigint_cmp(s, back, inval) == 0);
            }
        }
        /* A 300-digit mixed value: every decimal digit is reproduced. */
        {
            char dec[301];
            JValue inval;
            JValue back;
            for (i = 0; i < 300; ++i) dec[i] = (char)('1' + (int)(i % 9));
            dec[300] = '\0';
            CHECK(j_bigint_parse(s, dec, 300, &inval) == JR_OK);
            a[0] = inval;
            out = j_value_null();
            rc = call_b(s, "str.from_int", a, 1, &out);
            CHECK(rc == JR_OK);
            expect_string(s, out, dec);
            CHECK(j_bigint_parse(s, j_string_data(s, out),
                                 j_string_len(s, out), &back) == JR_OK);
            CHECK(j_bigint_cmp(s, back, inval) == 0);
        }
    }

    /* ---- str.from_bool ---- */
    {
        JValue t1;
        JValue t2;
        a[0] = j_value_bool(true);
        out = j_value_null();
        rc = call_b(s, "str.from_bool", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_string(s, out, "true");
        t1 = out;
        out = j_value_null();
        rc = call_b(s, "str.from_bool", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_string(s, out, "true");
        t2 = out;
        CHECK(t1.as.ptr != t2.as.ptr); /* fresh string each call */
        a[0] = j_value_bool(false);
        out = j_value_null();
        rc = call_b(s, "str.from_bool", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_string(s, out, "false");
    }

    /* ---- negative: arity mismatches are the VM internal channel ---- */
    {
        static const struct {
            const char* name;
            size_t arity;
        } b[] = {
            {"str.len", 1}, {"str.at", 2}, {"str.starts_with", 2},
            {"str.ends_with", 2}, {"str.from_int", 1}, {"str.from_bool", 1}
        };
        a[0] = mk_str(s, "abc");
        a[1] = j_bigint_from_i64(s, 0);
        a[2] = mk_str(s, "x");
        for (i = 0; i < sizeof b / sizeof b[0]; ++i) {
            out = j_value_bool(true);
            rc = call_b(s, b[i].name, a, b[i].arity - 1u, &out);
            CHECK(rc == JR_ERR_ARITY && out.tag == JV_BOOL &&
                  out.as.b == true);
            out = j_value_bool(true);
            rc = call_b(s, b[i].name, a, b[i].arity + 1u, &out);
            CHECK(rc == JR_ERR_ARITY && out.tag == JV_BOOL &&
                  out.as.b == true);
        }
    }

    /* ---- negative: argument tag mismatches are JR_ERR_BAD_TAG ---- */
    {
        JValue nonstr[5];
        JValue nonint[5];
        nonstr[0] = j_value_bool(true);
        nonstr[1] = j_value_float(1.5);
        nonstr[2] = j_bigint_from_i64(s, 7);
        nonstr[3] = j_value_null();
        nonstr[4] = j_array_new(s);
        nonint[0] = j_value_bool(true);
        nonint[1] = j_value_float(1.0);
        nonint[2] = mk_str(s, "1");
        nonint[3] = j_value_null();
        nonint[4] = j_array_new(s);

        for (i = 0; i < 5u; ++i) {
            out = j_value_bool(true);
            rc = call_b(s, "str.len", &nonstr[i], 1, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
        }
        /* str.at: text must be String; index must be a BigInt int. */
        a[0] = mk_str(s, "ab");
        for (i = 0; i < 5u; ++i) {
            a[1] = nonint[i];
            out = j_value_bool(true);
            rc = call_b(s, "str.at", a, 2, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
        }
        a[1] = j_bigint_from_i64(s, 0);
        for (i = 0; i < 5u; ++i) {
            a[0] = nonstr[i];
            out = j_value_bool(true);
            rc = call_b(s, "str.at", a, 2, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
        }
        /* starts_with / ends_with: both arguments must be String. */
        for (i = 0; i < 5u; ++i) {
            a[0] = nonstr[i];
            a[1] = mk_str(s, "a");
            out = j_value_bool(true);
            rc = call_b(s, "str.starts_with", a, 2, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
            rc = call_b(s, "str.ends_with", a, 2, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
            a[0] = mk_str(s, "a");
            a[1] = nonstr[i];
            out = j_value_bool(true);
            rc = call_b(s, "str.starts_with", a, 2, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
            rc = call_b(s, "str.ends_with", a, 2, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
        }
        /* from_int: only BigInt is int; Bool/Float/String/Null/Array rejected. */
        for (i = 0; i < 5u; ++i) {
            out = j_value_bool(true);
            rc = call_b(s, "str.from_int", &nonint[i], 1, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
        }
        /* from_bool: only Bool (BigInt 0/1 is not Bool). */
        {
            JValue nonbool[5];
            nonbool[0] = j_bigint_from_i64(s, 0);
            nonbool[1] = j_bigint_from_i64(s, 1);
            nonbool[2] = j_value_float(1.0);
            nonbool[3] = mk_str(s, "true");
            nonbool[4] = j_value_null();
            for (i = 0; i < 5u; ++i) {
                out = j_value_bool(true);
                rc = call_b(s, "str.from_bool", &nonbool[i], 1, &out);
                CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                      out.as.b == true);
            }
        }
    }

    /* ---- VM JO_CALL path: success + catchable HostRange from str.at ---- */
    {
        JValue k[5];
        JValue mod = new_module(s, "rnj_str_vm");
        JValue fn_ok;
        JValue fn_catch;
        uint32_t code[8];
        JVmExEntry e;
        JValue res = j_value_null();

        k[0] = bind_name(s, "str.at");
        k[1] = mk_str(s, "a" TS_ZHONG);
        k[2] = j_bigint_from_i64(s, 1);
        k[3] = mk_str(s, "caught");
        k[4] = j_host_bind_class(s, "HostRange", 9);
        CHECK(k[4].tag == JV_OBJECT);

        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_LOAD_CONST, 2);
        code[3] = U(JO_CALL, 2);
        code[4] = U(JO_RET, 0);
        fn_ok = mk_fn(s, "ok", 0, 0, k, 5, code, 5);
        reg_fn(s, mod, fn_ok);
        CHECK(j_vm_validate(s, fn_ok) == JR_OK);
        res = j_value_null();
        rc = j_vm_run(s, fn_ok, NULL, 0, &res);
        CHECK(rc == JR_OK);
        expect_string_n(s, res, TS_ZHONG, 3);

        /* catch_at: str.at("a涓?, 99) -> handler returns "caught". */
        k[2] = j_bigint_from_i64(s, 99);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_LOAD_CONST, 2);
        code[3] = U(JO_CALL, 2);
        code[4] = U(JO_RET, 0);
        code[5] = U(JO_POP, 0);
        code[6] = U(JO_LOAD_CONST, 3);
        code[7] = U(JO_RET, 0);
        fn_catch = mk_fn(s, "catch_at", 0, 0, k, 5, code, 8);
        e.start = 0; e.end = 4; e.handler = 5;
        e.kind = (uint32_t)JVX_EXCEPT; e.cls_const = 4;
        j_vm_function_set_ex_table(s, fn_catch, &e, 1);
        reg_fn(s, mod, fn_catch);
        CHECK(j_vm_validate(s, fn_catch) == JR_OK);
        res = j_value_null();
        rc = j_vm_run(s, fn_catch, NULL, 0, &res);
        CHECK(rc == JR_OK);
        expect_string(s, res, "caught");

        /* Saved v2 image binds all six new names by name and round-trips. */
        {
            JValue k2[6];
            uint32_t c2[13];
            JValue mod2 = new_module(s, "rnj_str_jbc");
            JValue fn2;
            char* bytes = NULL;
            size_t blen = 0;
            JState* s2;
            JValue loaded = j_value_null();
            JValue lfn;
            for (i = 0; i < 6u; ++i) {
                k2[i] = bind_name(s, k_builtin_names[16u + i]);
                c2[i * 2u] = U(JO_LOAD_CONST, (uint32_t)i);
                c2[i * 2u + 1u] = U(JO_POP, 0);
            }
            c2[12] = U(JO_RET, 0);
            fn2 = mk_fn(s, "main", 0, 0, k2, 6, c2, 13);
            reg_fn(s, mod2, fn2);
            CHECK(j_vm_validate(s, fn2) == JR_OK);
            CHECK(j_bc_save(s, mod2, &bytes, &blen) == JR_OK);
            CHECK(blen > 32u && memcmp(bytes, "JADEERBC", 8) == 0);
            CHECK(t_rd32((const unsigned char*)bytes + 8u) == 3u);
            CHECK(t_count_tag((const unsigned char*)bytes, 0x0Cu) == 6u);
            s2 = new_core_state();
            CHECK(j_bc_load(s2, bytes, blen, &loaded) == JR_OK);
            CHECK(loaded.tag == JV_OBJECT);
            lfn = j_vm_module_find_function(s2, loaded, mk_str(s2, "main"));
            CHECK(lfn.tag == JV_BYTECODE_FN);
            CHECK(j_vm_validate(s2, lfn) == JR_OK);
            for (i = 0; i < 6u; ++i) {
                JValue got = j_vm_function_const_at(s2, lfn, i);
                JValue want =
                    j_host_builtin(s2, k_builtin_names[16u + i],
                                   strlen(k_builtin_names[16u + i]));
                CHECK(got.tag == JV_FUNCTION);
                CHECK(got.as.ptr == want.as.ptr);
            }
            j_rt_free(s2);
            j_bc_free(bytes);
        }
    }

    j_rt_free(s);
    printf("native str/format builtins (len/at/starts_with/ends_with/from_int/from_bool): OK\n");
}

/* ======================================================================== */
/* RN-J 搂19: appended str.utf8_bytes (id 23) / num.float_bits (id 24)       */
/* ======================================================================== */

/* An Array[int] of exactly `len` BigInts equal to the bytes `want`. */
static void expect_byte_array(JState* s, JValue arr,
                              const unsigned char* want, size_t len) {
    size_t i;
    CHECK(arr.tag == JV_ARRAY);
    CHECK(j_array_len(s, arr) == len);
    for (i = 0; i < len; ++i) {
        JValue el = j_array_get(s, arr, i);
        int64_t v = -1;
    /* NF: i64-range int results are the JV_INT immediate. */
        CHECK(el.tag == JV_INT);
        CHECK(j_bigint_to_i64(s, el, &v) == JR_OK);
        CHECK(v == (int64_t)want[i]);
    }
}

static void test_stage2_byte_bit_builtins(void) {
    JState* s = new_core_state();
    JValue a[2];
    JValue out;
    JResult rc;
    size_t i;

    /* ---- str.utf8_bytes: exact UTF-8 bytes, nothing added or removed ---- */
    {
        static const struct {
            const char* bytes;
            size_t blen;
        } cases[] = {
            {"", 0},                          /* empty -> empty array */
            {"\0", 1},                        /* lone NUL scalar */
            {"abc", 3},                       /* ASCII */
            {"a\0b", 3},                      /* embedded NUL preserved */
            {TS_ZHONG TS_WEN, 6},             /* CJK, 2 scalars / 6 bytes */
            {"a" TS_ZHONG TS_EMOJI "b", 9},   /* mixed ASCII + 3 + 4 bytes */
            {TS_EMOJI, 4},                    /* U+1F600 */
            {TS_BOM, 3},                      /* U+FEFF kept, no BOM added */
            {TS_BOM "z", 4},
            {"e" TS_COMBINING, 3},            /* combining mark: 2+1 bytes */
            {TS_U10FFFF, 4},                  /* U+10FFFF, 4-byte scalar */
            {"\xC2\x80", 2},                  /* U+0080 */
            {"\xE0\xA0\x80", 3},              /* U+0800 */
            {"\xED\x9F\xBF", 3},              /* U+D7FF */
            {"\xEE\x80\x80", 3},              /* U+E000 */
            {"\xF0\x90\x80\x80", 4},          /* U+10000 */
            {"\x7F", 1},
            {"\0a\0\xE4\xB8\xAD\0", 7}        /* NUL / ASCII / NUL / CJK / NUL */
        };
        for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            CHECK(j_string_new(s, cases[i].bytes, cases[i].blen, &a[0]) ==
                  JR_OK);
            out = j_value_null();
            rc = call_b(s, "str.utf8_bytes", a, 1, &out);
            CHECK(rc == JR_OK);
            expect_byte_array(s, out, (const unsigned char*)cases[i].bytes,
                              cases[i].blen);
        }
        /* Fresh array per call; the source string is read-only. */
        CHECK(j_string_new(s, "a\0b", 3, &a[0]) == JR_OK);
        {
            JValue first;
            JValue second;
            out = j_value_null();
            rc = call_b(s, "str.utf8_bytes", a, 1, &out);
            CHECK(rc == JR_OK);
            first = out;
            out = j_value_null();
            rc = call_b(s, "str.utf8_bytes", a, 1, &out);
            CHECK(rc == JR_OK);
            second = out;
            CHECK(first.tag == JV_ARRAY && second.tag == JV_ARRAY);
            CHECK(first.as.ptr != second.as.ptr);
            CHECK(j_string_len(s, a[0]) == 3u);
            CHECK(memcmp(j_string_data(s, a[0]), "a\0b", 3) == 0);
            expect_byte_array(s, first, (const unsigned char*)"a\0b", 3u);
        }
        a[0] = mk_str(s, "");
        out = j_value_null();
        rc = call_b(s, "str.utf8_bytes", a, 1, &out);
        CHECK(rc == JR_OK);
        {
            JValue e1 = out;
            JValue e2;
            out = j_value_null();
            rc = call_b(s, "str.utf8_bytes", a, 1, &out);
            CHECK(rc == JR_OK);
            e2 = out;
            CHECK(e1.tag == JV_ARRAY && e2.tag == JV_ARRAY);
            CHECK(j_array_len(s, e1) == 0u && j_array_len(s, e2) == 0u);
            CHECK(e1.as.ptr != e2.as.ptr);
        }
    }

    /* ---- str.utf8_bytes: large strings.  No new numeric cap applies: the
     * array length equals the JString byte length (64 KiB ASCII and 10000
     * CJK scalars = 30000 bytes), every element compared. ---- */
    {
        size_t n = 65536u;
        char* buf = (char*)malloc(n);
        CHECK(buf != NULL);
        for (i = 0; i < n; ++i) {
            buf[i] = (char)('A' + (int)(i % 26u));
        }
        CHECK(j_string_new(s, buf, n, &a[0]) == JR_OK);
        out = j_value_null();
        rc = call_b(s, "str.utf8_bytes", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_byte_array(s, out, (const unsigned char*)buf, n);
        free(buf);
        {
            size_t cn = 10000u;
            char* cbuf = (char*)malloc(cn * 3u);
            CHECK(cbuf != NULL);
            for (i = 0; i < cn; ++i) memcpy(cbuf + i * 3u, TS_ZHONG, 3u);
            CHECK(j_string_new(s, cbuf, cn * 3u, &a[0]) == JR_OK);
            out = j_value_null();
            rc = call_b(s, "str.utf8_bytes", a, 1, &out);
            CHECK(rc == JR_OK);
            expect_byte_array(s, out, (const unsigned char*)cbuf, cn * 3u);
            free(cbuf);
        }
    }

    /* ---- num.float_bits: 8 little-endian IEEE-754 binary64 bytes ---- */
    {
        static const uint64_t cases[] = {
            UINT64_C(0x0000000000000000), /* +0.0 */
            UINT64_C(0x8000000000000000), /* -0.0 */
            UINT64_C(0x3FF0000000000000), /* 1.0 */
            UINT64_C(0xBFF0000000000000), /* -1.0 */
            UINT64_C(0x4000000000000000), /* 2.0 */
            UINT64_C(0x3FE0000000000000), /* 0.5 */
            UINT64_C(0x3FF8000000000000), /* 1.5 */
            UINT64_C(0x7FF0000000000000), /* +Inf */
            UINT64_C(0xFFF0000000000000), /* -Inf */
            UINT64_C(0x7FF8000000000000), /* quiet NaN */
            UINT64_C(0x7FF8DEADBEEFCAFE), /* NaN payload: every byte distinct */
            UINT64_C(0xFFF8DEADBEEFCAFE), /* negative NaN payload */
            UINT64_C(0x7FF0000000000001), /* signaling NaN payload */
            UINT64_C(0x0000000000000001), /* smallest +subnormal */
            UINT64_C(0x8000000000000001), /* smallest -subnormal */
            UINT64_C(0x000FFFFFFFFFFFFF), /* largest subnormal */
            UINT64_C(0x0010000000000000), /* smallest normal */
            UINT64_C(0x7FEFFFFFFFFFFFFF), /* largest finite */
            UINT64_C(0x3FF0000000000001), /* 1.0 + 1 ulp */
            UINT64_C(0x0123456789ABCDEF)  /* all eight bytes exercised */
        };
        for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            double d;
            unsigned char want[8];
            size_t k;
            memcpy(&d, &cases[i], sizeof d);
            for (k = 0; k < 8u; ++k) {
                want[k] =
                    (unsigned char)((cases[i] >> (8u * k)) & UINT64_C(0xFF));
            }
            a[0] = j_value_float(d);
            out = j_value_null();
            rc = call_b(s, "num.float_bits", a, 1, &out);
            CHECK(rc == JR_OK);
            expect_byte_array(s, out, want, 8u);
        }
        /* Fresh 8-element array per call. */
        a[0] = j_value_float(-0.0);
        out = j_value_null();
        rc = call_b(s, "num.float_bits", a, 1, &out);
        CHECK(rc == JR_OK);
        {
            static const unsigned char negzero[8] =
                {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0x80u};
            JValue f1 = out;
            JValue f2;
            out = j_value_null();
            rc = call_b(s, "num.float_bits", a, 1, &out);
            CHECK(rc == JR_OK);
            f2 = out;
            CHECK(f1.as.ptr != f2.as.ptr);
            expect_byte_array(s, f1, negzero, 8u);
            expect_byte_array(s, f2, negzero, 8u);
        }
    }

    /* ---- negative: arity mismatches stay on the VM internal channel ---- */
    {
        static const char* const names2[2] = {
            "str.utf8_bytes", "num.float_bits"
        };
        a[0] = mk_str(s, "x");
        a[1] = j_value_float(1.0);
        for (i = 0; i < 2u; ++i) {
            out = j_value_bool(true);
            rc = call_b(s, names2[i], a, 0u, &out);
            CHECK(rc == JR_ERR_ARITY && out.tag == JV_BOOL &&
                  out.as.b == true);
            out = j_value_bool(true);
            rc = call_b(s, names2[i], a, 2u, &out);
            CHECK(rc == JR_ERR_ARITY && out.tag == JV_BOOL &&
                  out.as.b == true);
        }
    }

    /* ---- negative: wrong argument tag -> JR_ERR_BAD_TAG, out untouched ---- */
    {
        JValue nonstr[5];
        JValue nonfloat[5];
        nonstr[0] = j_value_bool(true);
        nonstr[1] = j_value_float(1.5);
        nonstr[2] = j_bigint_from_i64(s, 7);
        nonstr[3] = j_value_null();
        nonstr[4] = j_array_new(s);
        nonfloat[0] = j_value_bool(true);
        nonfloat[1] = j_bigint_from_i64(s, 1);
        nonfloat[2] = mk_str(s, "1.0");
        nonfloat[3] = j_value_null();
        nonfloat[4] = j_array_new(s);
        for (i = 0; i < 5u; ++i) {
            out = j_value_bool(true);
            rc = call_b(s, "str.utf8_bytes", &nonstr[i], 1, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
            out = j_value_bool(true);
            rc = call_b(s, "num.float_bits", &nonfloat[i], 1, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
        }
    }

    /* ---- VM JO_CALL success paths for both new builtins ---- */
    {
        JValue k[2];
        uint32_t code[4];
        JValue mod = new_module(s, "rnj_s2_vm");
        JValue fn;
        JValue res = j_value_null();
        static const unsigned char one_bits[8] =
            {0u, 0u, 0u, 0u, 0u, 0u, 0xF0u, 0x3Fu};
        k[0] = bind_name(s, "num.float_bits");
        k[1] = j_value_float(1.0);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_RET, 0);
        fn = mk_fn(s, "bits", 0, 0, k, 2, code, 4);
        reg_fn(s, mod, fn);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        rc = j_vm_run(s, fn, NULL, 0, &res);
        CHECK(rc == JR_OK);
        expect_byte_array(s, res, one_bits, 8u);

        k[0] = bind_name(s, "str.utf8_bytes");
        k[1] = mk_str(s, "a" TS_ZHONG TS_EMOJI "b");
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_RET, 0);
        fn = mk_fn(s, "bytes", 0, 0, k, 2, code, 4);
        reg_fn(s, mod, fn);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        res = j_value_null();
        rc = j_vm_run(s, fn, NULL, 0, &res);
        CHECK(rc == JR_OK);
        expect_byte_array(s, res,
                          (const unsigned char*)"a" TS_ZHONG TS_EMOJI "b",
                          9u);
    }

    /* ---- v2 image: both new names bind by name on load ---- */
    {
        JValue k2[2];
        uint32_t c2[5];
        JValue mod2 = new_module(s, "rnj_s2_jbc");
        JValue fn2;
        char* bytes = NULL;
        size_t blen = 0;
        JState* s2;
        JValue loaded = j_value_null();
        JValue lfn;
        k2[0] = bind_name(s, "str.utf8_bytes");
        k2[1] = bind_name(s, "num.float_bits");
        c2[0] = U(JO_LOAD_CONST, 0);
        c2[1] = U(JO_POP, 0);
        c2[2] = U(JO_LOAD_CONST, 1);
        c2[3] = U(JO_POP, 0);
        c2[4] = U(JO_RET, 0);
        fn2 = mk_fn(s, "main", 0, 0, k2, 2, c2, 5);
        reg_fn(s, mod2, fn2);
        CHECK(j_vm_validate(s, fn2) == JR_OK);
        CHECK(j_bc_save(s, mod2, &bytes, &blen) == JR_OK);
        CHECK(blen > 32u && memcmp(bytes, "JADEERBC", 8) == 0);
        CHECK(t_rd32((const unsigned char*)bytes + 8u) == 3u);
        CHECK(t_count_tag((const unsigned char*)bytes, 0x0Cu) == 2u);
        s2 = new_core_state();
        CHECK(j_bc_load(s2, bytes, blen, &loaded) == JR_OK);
        CHECK(loaded.tag == JV_OBJECT);
        lfn = j_vm_module_find_function(s2, loaded, mk_str(s2, "main"));
        CHECK(lfn.tag == JV_BYTECODE_FN);
        CHECK(j_vm_validate(s2, lfn) == JR_OK);
        for (i = 0; i < 2u; ++i) {
            JValue got = j_vm_function_const_at(s2, lfn, i);
            JValue want =
                j_host_builtin(s2, k_builtin_names[22u + i],
                               strlen(k_builtin_names[22u + i]));
            CHECK(got.tag == JV_FUNCTION);
            CHECK(got.as.ptr == want.as.ptr);
        }
        j_rt_free(s2);
        j_bc_free(bytes);
    }

    j_rt_free(s);
    printf("native stage-2 builtins (str.utf8_bytes / num.float_bits): OK\n");
}

/* ======================================================================== */
/* RN-J 搂20: appended bytes.concat (id 25) / bytes.fnv1a64 (id 26)          */
/* ======================================================================== */

/* Independent FNV-1a 64 reference: exactly the Jadeer-level fnv1a64 loop
 * (h = ((h ^ byte) * prime) & 0xFFFFFFFFFFFFFFFF) with uint64 wraparound. */
static uint64_t ref_fnv1a64(const unsigned char* data, size_t len) {
    uint64_t h = UINT64_C(14695981039346656037);
    size_t i;
    for (i = 0; i < len; ++i) {
        h ^= (uint64_t)data[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

/* Exact unsigned 64-bit value as a non-negative language int (decimal
 * bytes).  Inside int64 the value is the JV_INT immediate; above it a
 * canonical BigInt object. */
static void expect_bigint_u64(JState* s, JValue v, uint64_t want) {
    char dec[32];
    char* buf;
    size_t cap;
    CHECK(j_value_is_int(v));
    if (want <= (uint64_t)INT64_MAX) {
        CHECK(v.tag == JV_INT);
    }
    cap = j_bigint_to_str_size(s, v);
    CHECK(cap > 1u);
    buf = (char*)malloc(cap);
    CHECK(buf != NULL);
    CHECK(j_bigint_to_str(s, v, buf, cap) == JR_OK);
    snprintf(dec, sizeof dec, "%llu", (unsigned long long)want);
    CHECK(strcmp(buf, dec) == 0);
    CHECK(buf[0] != '-');
    free(buf);
}

static JValue mk_parts1(JState* s, JValue part) {
    JValue parts = j_array_new(s);
    j_array_push(s, parts, part);
    return parts;
}

static void test_stage3_byte_sequence_builtins(void) {
    JState* s = new_core_state();
    JValue a[2];
    JValue out;
    JResult rc;
    size_t i;

    /* ---- bytes.concat: empty parts -> fresh empty Array[int] ---- */
    {
        JValue e1;
        JValue e2;
        a[0] = j_array_new(s);
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0u);
        e1 = out;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0u);
        e2 = out;
        CHECK(e1.as.ptr != e2.as.ptr);
        CHECK(e1.as.ptr != a[0].as.ptr);
    }

    /* ---- multiple empty inner parts, empties interleaved, exact order ---- */
    {
        JValue parts = j_array_new(s);
        JValue inner;
        static const unsigned char want[6] = {1u, 2u, 3u, 4u, 5u, 6u};
        size_t k;
        for (k = 0; k < 3u; ++k) j_array_push(s, parts, j_array_new(s));
        a[0] = parts;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0u);

        parts = j_array_new(s);
        j_array_push(s, parts, j_array_new(s));
        inner = mk_byte_array(s, want, 2u);           /* [1,2] */
        j_array_push(s, parts, inner);
        j_array_push(s, parts, j_array_new(s));
        j_array_push(s, parts, j_array_new(s));
        j_array_push(s, parts, mk_byte_array(s, want + 2, 1u)); /* [3] */
        j_array_push(s, parts, j_array_new(s));
        j_array_push(s, parts, mk_byte_array(s, want + 3, 3u)); /* [4,5,6] */
        j_array_push(s, parts, j_array_new(s));
        a[0] = parts;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_byte_array(s, out, want, 6u);
        /* Fresh output array; the byte elements are JV_INT immediates
         * (fresh by value, no object identity at all). */
        CHECK(out.as.ptr != parts.as.ptr);
        /* Inputs unchanged by the read-only operation. */
        CHECK(j_array_len(s, parts) == 8u);
        CHECK(j_array_len(s, inner) == 2u);
        expect_byte_array(s, inner, want, 2u);
    }

    /* ---- every byte value 0..255 spread across several parts ---- */
    {
        unsigned char all[256];
        static const size_t sizes[5] = {0u, 80u, 0u, 100u, 76u};
        JValue parts = j_array_new(s);
        size_t pos = 0;
        size_t k;
        for (k = 0; k < 256u; ++k) all[k] = (unsigned char)k;
        for (k = 0; k < 5u; ++k) {
            if (sizes[k] == 0u) {
                j_array_push(s, parts, j_array_new(s));
            } else {
                j_array_push(s, parts,
                             mk_byte_array(s, all + pos, sizes[k]));
                pos += sizes[k];
            }
        }
        CHECK(pos == 256u);
        a[0] = parts;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_byte_array(s, out, all, 256u);
    }

    /* ---- nested / chained concat: outputs of inner concat calls are
     * ordinary Array[int] arguments of an outer concat (three levels). ---- */
    {
        static const unsigned char w1[3] = {10u, 20u, 30u};
        static const unsigned char w2[4] = {40u, 50u, 60u, 70u};
        static const unsigned char tail[1] = {80u};
        static const unsigned char wall[8] =
            {10u, 20u, 30u, 40u, 50u, 60u, 70u, 80u};
        JValue inner[2];
        JValue parts;
        JValue lvl2;

        /* level 1 (a): [[10],[20,30]] -> [10,20,30] */
        parts = j_array_new(s);
        j_array_push(s, parts, mk_byte_array(s, w1, 1u));
        j_array_push(s, parts, mk_byte_array(s, w1 + 1, 2u));
        a[0] = parts;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_byte_array(s, out, w1, 3u);
        inner[0] = out;

        /* level 1 (b): [[40,50],[],[60,70]] -> [40,50,60,70] */
        parts = j_array_new(s);
        j_array_push(s, parts, mk_byte_array(s, w2, 2u));
        j_array_push(s, parts, j_array_new(s));
        j_array_push(s, parts, mk_byte_array(s, w2 + 2, 2u));
        a[0] = parts;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_byte_array(s, out, w2, 4u);
        inner[1] = out;

        /* level 2: [inner0, [], inner1] -> [10..70] */
        parts = j_array_new(s);
        j_array_push(s, parts, inner[0]);
        j_array_push(s, parts, j_array_new(s));
        j_array_push(s, parts, inner[1]);
        a[0] = parts;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_byte_array(s, out, wall, 7u);
        lvl2 = out;

        /* level 3: [lvl2, [80]] -> [10..80] */
        parts = j_array_new(s);
        j_array_push(s, parts, lvl2);
        j_array_push(s, parts, mk_byte_array(s, tail, 1u));
        a[0] = parts;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_byte_array(s, out, wall, 8u);

        /* Deeper nesting that breaks Array[Array[int]] is a clear error:
         * an inner part holding arrays is not Array[int]. */
        parts = j_array_new(s);
        j_array_push(s, parts, mk_parts1(s, mk_byte_array(s, tail, 1u)));
        a[0] = parts;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        expect_thrown(s, rc, out, "HostBadArg", "bytes.concat: bad-arg");
    }

    /* ---- bytes.concat: large single part (>100KB), every byte checked ---- */
    {
        size_t n = 131072u;
        unsigned char* data = (unsigned char*)malloc(n);
        JValue part;
        JValue parts;
        CHECK(data != NULL);
        for (i = 0; i < n; ++i) {
            data[i] = (unsigned char)((i * 7u + 3u) & 0xFFu);
        }
        part = mk_byte_array(s, data, n);
        parts = mk_parts1(s, part);
        a[0] = parts;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_byte_array(s, out, data, n);
        free(data);
    }

    /* ---- bytes.concat: large parts count (1500 parts, 111000 bytes with
     * empty parts interleaved), exact order across part boundaries ---- */
    {
        size_t nparts = 1500u;
        size_t total = 0;
        size_t p;
        unsigned char* flat;
        JValue parts = j_array_new(s);
        for (p = 0; p < nparts; ++p) total += (p % 5u) * 37u;
        CHECK(total == 111000u);
        flat = (unsigned char*)malloc(total);
        CHECK(flat != NULL);
        {
            size_t pos = 0;
            for (p = 0; p < nparts; ++p) {
                size_t n = (p % 5u) * 37u;
                size_t k;
                for (k = 0; k < n; ++k) {
                    flat[pos] = (unsigned char)((pos * 13u + p) & 0xFFu);
                    ++pos;
                }
            }
            CHECK(pos == total);
        }
        {
            size_t pos = 0;
            for (p = 0; p < nparts; ++p) {
                size_t n = (p % 5u) * 37u;
                JValue inner;
                if (n == 0u) {
                    inner = j_array_new(s);
                } else {
                    inner = mk_byte_array(s, flat + pos, n);
                    pos += n;
                }
                j_array_push(s, parts, inner);
            }
            CHECK(pos == total);
        }
        a[0] = parts;
        out = j_value_null();
        rc = call_b(s, "bytes.concat", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_byte_array(s, out, flat, total);
        free(flat);
    }

    /* ---- bytes.fnv1a64: standard FNV-1a 64 vectors (decimal, unsigned) ---- */
    {
        static const struct {
            const char* text;
            size_t len;
            uint64_t want;
        } cases[] = {
            {"", 0u, UINT64_C(14695981039346656037)},
            {"a", 1u, UINT64_C(12638187200555641996)},
            {"b", 1u, UINT64_C(12638190499090526629)},
            {"ab", 2u, UINT64_C(620445648566982762)},
            {"abc", 3u, UINT64_C(16654208175385433931)},
            {"hello", 5u, UINT64_C(11831194018420276491)},
            {"foobar", 6u, UINT64_C(9625390261332436968)},
            {"Jadeer", 6u, UINT64_C(13532235369393708708)}
        };
        size_t k;
        for (k = 0; k < sizeof cases / sizeof cases[0]; ++k) {
            const unsigned char* text =
                (const unsigned char*)cases[k].text;
            JValue data = mk_byte_array(s, text, cases[k].len);
            a[0] = data;
            out = j_value_null();
            rc = call_b(s, "bytes.fnv1a64", a, 1, &out);
            CHECK(rc == JR_OK);
            expect_bigint_u64(s, out, cases[k].want);
            CHECK(ref_fnv1a64(text, cases[k].len) == cases[k].want);
            /* read-only: input still holds the same bytes */
            expect_byte_array(s, data, text, cases[k].len);
        }
        /* [0..255] in order */
        {
            unsigned char seq[256];
            JValue data;
            for (k = 0; k < 256u; ++k) seq[k] = (unsigned char)k;
            data = mk_byte_array(s, seq, 256u);
            a[0] = data;
            out = j_value_null();
            rc = call_b(s, "bytes.fnv1a64", a, 1, &out);
            CHECK(rc == JR_OK);
            expect_bigint_u64(s, out, UINT64_C(4774620800949106213));
            CHECK(ref_fnv1a64(seq, 256u) == UINT64_C(4774620800949106213));
            /* non-negative: strictly greater than BigInt zero */
            CHECK(j_bigint_cmp(s, out, j_bigint_from_i64(s, 0)) > 0);
        }
    }

    /* ---- bytes.fnv1a64 vs the reference for lengths 0..70, fresh result
     * each call, and a >100KB (131072-byte) array ---- */
    {
        size_t maxlen = 131072u;
        unsigned char* data = (unsigned char*)malloc(maxlen);
        size_t len;
        JValue big_arr;
        CHECK(data != NULL);
        for (len = 0; len <= 70u; ++len) {
            size_t k;
            JValue data_arr;
            for (k = 0; k < len; ++k) {
                data[k] =
                    (unsigned char)((k * 131u + len * 17u) & 0xFFu);
            }
            data_arr = mk_byte_array(s, data, len);
            a[0] = data_arr;
            out = j_value_null();
            rc = call_b(s, "bytes.fnv1a64", a, 1, &out);
            CHECK(rc == JR_OK);
            expect_bigint_u64(s, out, ref_fnv1a64(data, len));
        }
        for (i = 0; i < maxlen; ++i) {
            data[i] = (unsigned char)((i * 29u + 11u) & 0xFFu);
        }
        big_arr = mk_byte_array(s, data, maxlen);
        a[0] = big_arr;
        out = j_value_null();
        rc = call_b(s, "bytes.fnv1a64", a, 1, &out);
        CHECK(rc == JR_OK);
        expect_bigint_u64(s, out, ref_fnv1a64(data, maxlen));
        {
            JValue first = out;
            out = j_value_null();
            rc = call_b(s, "bytes.fnv1a64", a, 1, &out);
            CHECK(rc == JR_OK);
            if (out.tag == JV_BIGINT) {
                /* A BigInt result is a fresh object each call. */
                CHECK(out.as.ptr != first.as.ptr);
            } else {
                /* An immediate result is fresh by value (no identity). */
                CHECK(out.as.i == first.as.i);
            }
            expect_bigint_u64(s, out, ref_fnv1a64(data, maxlen));
        }
        free(data);
    }

    /* ---- negative: arity mismatches stay on the VM internal channel ---- */
    {
        static const char* const names2[2] = {
            "bytes.concat", "bytes.fnv1a64"
        };
        JValue arr = j_array_new(s);
        a[0] = arr;
        a[1] = arr;
        for (i = 0; i < 2u; ++i) {
            out = j_value_bool(true);
            rc = call_b(s, names2[i], a, 0u, &out);
            CHECK(rc == JR_ERR_ARITY && out.tag == JV_BOOL &&
                  out.as.b == true);
            out = j_value_bool(true);
            rc = call_b(s, names2[i], a, 2u, &out);
            CHECK(rc == JR_ERR_ARITY && out.tag == JV_BOOL &&
                  out.as.b == true);
        }
    }

    /* ---- negative: non-Array outer argument -> JR_ERR_BAD_TAG, out as-is ---- */
    {
        JValue bad[5];
        bad[0] = j_value_bool(true);
        bad[1] = j_value_float(1.5);
        bad[2] = j_bigint_from_i64(s, 7);
        bad[3] = mk_str(s, "abc");
        bad[4] = j_value_null();
        for (i = 0; i < 5u; ++i) {
            out = j_value_bool(true);
            rc = call_b(s, "bytes.concat", &bad[i], 1, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
            out = j_value_bool(true);
            rc = call_b(s, "bytes.fnv1a64", &bad[i], 1, &out);
            CHECK(rc == JR_ERR_BAD_TAG && out.tag == JV_BOOL &&
                  out.as.b == true);
        }
    }

    /* ---- negative: bytes.concat inner part is not an Array -> HostBadArg
     * (whole call validated before anything is materialised) ---- */
    {
        JValue bad[5];
        bad[0] = j_value_bool(true);
        bad[1] = j_value_float(1.5);
        bad[2] = j_bigint_from_i64(s, 7);
        bad[3] = mk_str(s, "part");
        bad[4] = j_value_null();
        for (i = 0; i < 5u; ++i) {
            JValue parts = j_array_new(s);
            j_array_push(s, parts,
                         mk_byte_array(s, (const unsigned char*)"\x01\x02",
                                       2u));
            j_array_push(s, parts, bad[i]);
            a[0] = parts;
            out = j_value_null();
            rc = call_b(s, "bytes.concat", a, 1, &out);
            expect_thrown(s, rc, out, "HostBadArg", "bytes.concat: bad-arg");
            /* the valid earlier part is unchanged */
            CHECK(j_array_len(s, j_array_get(s, parts, 0u)) == 2u);
        }
    }

    /* ---- negative: bytes.concat / bytes.fnv1a64 non-int elements -> HostBadArg ---- */
    {
        JValue bad[5];
        bad[0] = j_value_bool(true);
        bad[1] = j_value_float(1.5);
        bad[2] = mk_str(s, "1");
        bad[3] = j_value_null();
        bad[4] = j_array_new(s);
        for (i = 0; i < 5u; ++i) {
            JValue inner = j_array_new(s);
            JValue parts;
            j_array_push(s, inner, j_bigint_from_i64(s, 65));
            j_array_push(s, inner, bad[i]);
            parts = mk_parts1(s, inner);
            a[0] = parts;
            out = j_value_null();
            rc = call_b(s, "bytes.concat", a, 1, &out);
            expect_thrown(s, rc, out, "HostBadArg",
                          "bytes.concat: bad-arg");
            a[0] = inner;
            out = j_value_null();
            rc = call_b(s, "bytes.fnv1a64", a, 1, &out);
            expect_thrown(s, rc, out, "HostBadArg",
                          "bytes.fnv1a64: bad-arg");
        }
    }

    /* ---- negative: element out of 0..255 / beyond int64 -> HostRange ---- */
    {
        JValue vals[7];
        JValue huge = j_value_null();
        vals[0] = j_bigint_from_i64(s, -1);
        vals[1] = j_bigint_from_i64(s, 256);
        vals[2] = j_bigint_from_i64(s, 257);
        vals[3] = j_bigint_from_i64(s, -256);
        vals[4] = j_bigint_from_i64(s, INT64_MIN);
        vals[5] = j_bigint_from_i64(s, INT64_MAX);
        CHECK(j_bigint_parse(s, "18446744073709551616", 20u, &huge) ==
              JR_OK);
        vals[6] = huge;
        for (i = 0; i < 7u; ++i) {
            JValue inner = j_array_new(s);
            JValue parts;
            j_array_push(s, inner, j_bigint_from_i64(s, 0));
            j_array_push(s, inner, vals[i]);
            j_array_push(s, inner, j_bigint_from_i64(s, 7));
            parts = mk_parts1(s, inner);
            a[0] = parts;
            out = j_value_null();
            rc = call_b(s, "bytes.concat", a, 1, &out);
            expect_thrown(s, rc, out, "HostRange", "bytes.concat: range");
            a[0] = inner;
            out = j_value_null();
            rc = call_b(s, "bytes.fnv1a64", a, 1, &out);
            expect_thrown(s, rc, out, "HostRange", "bytes.fnv1a64: range");
            /* failed validation leaves the input elements untouched */
            CHECK(j_array_len(s, inner) == 3u);
        }
    }

    /* ---- VM JO_CALL success paths for both new builtins ---- */
    {
        JValue k[2];
        uint32_t code[4];
        JValue mod = new_module(s, "rnj_s3_vm");
        JValue fn;
        JValue res = j_value_null();
        static const unsigned char cat_want[4] = {0x00u, 0x7Fu, 0x80u, 0xFFu};

        k[0] = bind_name(s, "bytes.concat");
        {
            JValue parts = j_array_new(s);
            j_array_push(s, parts,
                         mk_byte_array(s, cat_want, 1u));
            j_array_push(s, parts, j_array_new(s));
            j_array_push(s, parts,
                         mk_byte_array(s, cat_want + 1, 3u));
            k[1] = parts;
        }
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_RET, 0);
        fn = mk_fn(s, "cat", 0, 0, k, 2, code, 4);
        reg_fn(s, mod, fn);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        rc = j_vm_run(s, fn, NULL, 0, &res);
        CHECK(rc == JR_OK);
        expect_byte_array(s, res, cat_want, 4u);

        k[0] = bind_name(s, "bytes.fnv1a64");
        k[1] = mk_byte_array(s, (const unsigned char*)"abc", 3u);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_RET, 0);
        fn = mk_fn(s, "hash", 0, 0, k, 2, code, 4);
        reg_fn(s, mod, fn);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        res = j_value_null();
        rc = j_vm_run(s, fn, NULL, 0, &res);
        CHECK(rc == JR_OK);
        expect_bigint_u64(s, res, UINT64_C(16654208175385433931));
    }

    /* ---- v2 image: both new names bind by name on load ---- */
    {
        JValue k2[2];
        uint32_t c2[5];
        JValue mod2 = new_module(s, "rnj_s3_jbc");
        JValue fn2;
        char* bytes = NULL;
        size_t blen = 0;
        JState* s2;
        JValue loaded = j_value_null();
        JValue lfn;
        k2[0] = bind_name(s, "bytes.concat");
        k2[1] = bind_name(s, "bytes.fnv1a64");
        c2[0] = U(JO_LOAD_CONST, 0);
        c2[1] = U(JO_POP, 0);
        c2[2] = U(JO_LOAD_CONST, 1);
        c2[3] = U(JO_POP, 0);
        c2[4] = U(JO_RET, 0);
        fn2 = mk_fn(s, "main", 0, 0, k2, 2, c2, 5);
        reg_fn(s, mod2, fn2);
        CHECK(j_vm_validate(s, fn2) == JR_OK);
        CHECK(j_bc_save(s, mod2, &bytes, &blen) == JR_OK);
        CHECK(blen > 32u && memcmp(bytes, "JADEERBC", 8) == 0);
        CHECK(t_rd32((const unsigned char*)bytes + 8u) == 3u);
        CHECK(t_count_tag((const unsigned char*)bytes, 0x0Cu) == 2u);
        s2 = new_core_state();
        CHECK(j_bc_load(s2, bytes, blen, &loaded) == JR_OK);
        CHECK(loaded.tag == JV_OBJECT);
        lfn = j_vm_module_find_function(s2, loaded, mk_str(s2, "main"));
        CHECK(lfn.tag == JV_BYTECODE_FN);
        CHECK(j_vm_validate(s2, lfn) == JR_OK);
        for (i = 0; i < 2u; ++i) {
            JValue got = j_vm_function_const_at(s2, lfn, i);
            JValue want =
                j_host_builtin(s2, k_builtin_names[24u + i],
                               strlen(k_builtin_names[24u + i]));
            CHECK(got.tag == JV_FUNCTION);
            CHECK(got.as.ptr == want.as.ptr);
        }
        j_rt_free(s2);
        j_bc_free(bytes);
    }

    j_rt_free(s);
    printf("native stage-3 builtins (bytes.concat / bytes.fnv1a64): OK\n");
}

/* ======================================================================== */
/* RN-J-P-11 / N-10: stdio sink bridge                                       */
/* ======================================================================== */

static void test_io_builtins(void) {
    JState* s = new_core_state();
    Cap cout, cerr;
    JValue arg;
    JValue out;
    JResult rc;

    memset(&cout, 0, sizeof cout);
    memset(&cerr, 0, sizeof cerr);
    j_io_set_stdout_sink(s, cap_sink, &cout);
    j_io_set_stderr_sink(s, cap_sink, &cerr);

    arg = mk_str(s, "ab");
    rc = call_b(s, "stdout.write", &arg, 1, &out);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    arg = mk_str(s, "cd");
    rc = call_b(s, "stdout.write", &arg, 1, &out);
    CHECK(rc == JR_OK);
    arg = mk_str(s, "");
    rc = call_b(s, "stdout.write", &arg, 1, &out);
    CHECK(rc == JR_OK);
    CHECK(cout.len == 4 && memcmp(cout.data, "abcd", 4) == 0);
    CHECK(cout.calls == 2); /* len==0 does not call the sink */

    arg = mk_str(s, "err");
    rc = call_b(s, "stderr.write", &arg, 1, &out);
    CHECK(rc == JR_OK);
    CHECK(cerr.len == 3 && memcmp(cerr.data, "err", 3) == 0);
    CHECK(cerr.calls == 1);

    /* flush with injected sinks is a JR_OK no-op */
    rc = call_b(s, "stdout.flush", NULL, 0, &out);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    rc = call_b(s, "stderr.flush", NULL, 0, &out);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    CHECK(cout.calls == 2 && cerr.calls == 1);

    /* sink failure mapping: mapped codes keep their class; other codes fall
     * back to HostIO with the "io" message. */
    cout.ret = JR_ERR_NOT_FOUND;
    arg = mk_str(s, "x");
    out = j_value_null();
    rc = call_b(s, "stdout.write", &arg, 1, &out);
    expect_thrown(s, rc, out, "HostNotFound", "stdout.write: not-found");

    cout.ret = JR_ERR_BAD_ARG;
    out = j_value_null();
    rc = call_b(s, "stdout.write", &arg, 1, &out);
    expect_thrown(s, rc, out, "HostBadArg", "stdout.write: bad-arg");

    cout.ret = JR_ERR_STEP_LIMIT; /* not in the mapping table */
    out = j_value_null();
    rc = call_b(s, "stdout.write", &arg, 1, &out);
    expect_thrown(s, rc, out, "HostIO", "stdout.write: io");

    cout.ret = JR_OK;
    cerr.ret = JR_ERR_UNSERIALIZABLE;
    out = j_value_null();
    rc = call_b(s, "stderr.write", &arg, 1, &out);
    expect_thrown(s, rc, out, "HostUnserializable",
                  "stderr.write: unserializable");

    /* a failing flush reports io */
    cerr.ret = JR_OK;
    j_io_set_stderr_sink(s, NULL, NULL);
    rc = call_b(s, "stderr.flush", NULL, 0, &out);
    CHECK(rc == JR_OK);

    j_io_set_stdout_sink(s, NULL, NULL);
    j_rt_free(s);
    printf("RN-J-P-11/N-10 stdio bridge: OK\n");
}

/* ======================================================================== */
/* RN-J-P-10: clocks and exact u64 conversion                                */
/* ======================================================================== */

static void test_time_builtins(void) {
    JState* s = new_core_state();
    JValue prev;
    JValue cur;
    JValue hi;
    JValue lo;
    int i;
    JResult rc;
    rc = call_b(s, "time.monotonic_ms", NULL, 0, &prev);
        /* time.* results are language ints in normal form. */
    CHECK(rc == JR_OK && j_value_is_int(prev));
    for (i = 0; i < 8; ++i) {
        rc = call_b(s, "time.monotonic_ms", NULL, 0, &cur);
        CHECK(rc == JR_OK && j_value_is_int(cur));
        CHECK(j_bigint_cmp(s, prev, cur) <= 0);
        prev = cur;
    }

    rc = call_b(s, "time.unix_ms", NULL, 0, &cur);
    CHECK(rc == JR_OK && j_value_is_int(cur));
    hi = j_bigint_from_i64(s, INT64_C(4102444800000));
    lo = j_bigint_from_i64(s, INT64_C(1767225600000));
    CHECK(j_bigint_cmp(s, lo, cur) <= 0);
    CHECK(j_bigint_cmp(s, cur, hi) <= 0);

    /* Exact u64 -> BigInt conversion: the values above INT64_MAX must not be
     * lossy.  White-box injection of synthetic values through the exported
     * split helper plus a decimal round-trip. */
    {
        static const struct {
            uint64_t v;
            const char* dec;
        } cases[] = {
            {UINT64_C(0), "0"},
            {UINT64_C(9223372036854775807), "9223372036854775807"},
            {UINT64_C(9223372036854775808), "9223372036854775808"},
            {UINT64_C(9223372036854775809), "9223372036854775809"},
            {UINT64_C(18446744073709551615), "18446744073709551615"},
            {UINT64_C(0xFFFFFFFF00000000), "18446744069414584320"},
            {UINT64_C(12345678901234567890), "12345678901234567890"}
        };
        size_t k;
        for (k = 0; k < sizeof cases / sizeof cases[0]; ++k) {
            JValue v = j_host_u64_to_bigint(s, cases[k].v);
            size_t n;
            char buf[64];
            /* Values <= INT64_MAX are the JV_INT immediate normal form. */
            CHECK(j_value_is_int(v));
            if (cases[k].v <= (uint64_t)INT64_MAX) {
                CHECK(v.tag == JV_INT);
            } else {
                CHECK(v.tag == JV_BIGINT);
            }
            n = j_bigint_to_str_size(s, v);
            CHECK(n <= sizeof buf);
            CHECK(j_bigint_to_str(s, v, buf, sizeof buf) == JR_OK);
            CHECK(strcmp(buf, cases[k].dec) == 0);
        }
    }

    j_rt_free(s);
    printf("RN-J-P-10 clocks: OK\n");
}

/* ======================================================================== */
/* VM call helpers                                                           */
/* ======================================================================== */

/* Build a throwaway module with one function that pushes `callee` and `args`
 * as constants, calls it via JO_CALL and returns the result. */
static JResult vm_call(JState* s, JValue callee, const JValue* args,
                       size_t argc, JValue* out, JValue* out_mod) {
    JValue k[4];
    uint32_t code[8];
    size_t n = 0;
    size_t i;
    size_t mark = j_root_mark(s);
    JValue mname;
    JValue mod;
    JValue fn;
    JResult rc;

    CHECK(argc <= 2);
    k[0] = callee;
    for (i = 0; i < argc; ++i) k[i + 1u] = args[i];
    code[n++] = U(JO_LOAD_CONST, 0);
    for (i = 0; i < argc; ++i) code[n++] = U(JO_LOAD_CONST, (uint32_t)(i + 1u));
    code[n++] = U(JO_CALL, (uint32_t)argc);
    code[n++] = U(JO_RET, 0);

    mname = mk_str(s, "rnj_call");
    j_root_push(s, &mname);
    mod = j_vm_module_new(s, mname);
    j_root_push(s, &mod);
    fn = mk_fn(s, "main", 0, 0, k, argc + 1u, code, n);
    j_root_push(s, &fn);
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    rc = j_vm_run(s, fn, NULL, 0, out);
    j_root_restore(s, mark);
    if (out_mod != NULL) *out_mod = mod;
    return rc;
}

/* RN-J-P-02: all 14 core builtins through the builder constant-pool JO_CALL
 * path. */
static void test_vm_all_builtins(void) {
    JState* s = new_core_state();
    Cap cout, cerr;
    char fpath[256], fpath2[256], dpath[256], cpath[400], missing[256];
    JValue a[2];
    JValue out;
    JValue mod = j_value_null();
    JResult rc;

    memset(&cout, 0, sizeof cout);
    memset(&cerr, 0, sizeof cerr);
    j_io_set_stdout_sink(s, cap_sink, &cout);
    j_io_set_stderr_sink(s, cap_sink, &cerr);

    rnj_path(fpath, sizeof fpath, ".vtxt");
    rnj_path(fpath2, sizeof fpath2, ".vtxt2");
    rnj_path(dpath, sizeof dpath, "_vd");
    rnj_path(missing, sizeof missing, "_vmiss");
    os_mkdir(dpath);
    snprintf(cpath, sizeof cpath, "%s%c%s", dpath,
#if defined(_WIN32)
             '\\'
#else
             '/'
#endif
             , "one.txt");
    file_write_raw(cpath, "1", 1);

    /* fs.write_text */
    a[0] = mk_str(s, fpath);
    a[1] = mk_str(s, "vm-text-\xE2\x82\xAC");
    rc = vm_call(s, bind_name(s, "fs.write_text"), a, 2, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    /* fs.read_text */
    a[0] = mk_str(s, fpath);
    rc = vm_call(s, bind_name(s, "fs.read_text"), a, 1, &out, &mod);
    CHECK(rc == JR_OK);
    expect_string(s, out, "vm-text-\xE2\x82\xAC");
    /* fs.exists / fs.is_dir / fs.list_dir */
    rc = vm_call(s, bind_name(s, "fs.exists"), a, 1, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_BOOL && out.as.b == true);
    a[0] = mk_str(s, missing);
    rc = vm_call(s, bind_name(s, "fs.exists"), a, 1, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_BOOL && out.as.b == false);
    a[0] = mk_str(s, dpath);
    rc = vm_call(s, bind_name(s, "fs.is_dir"), a, 1, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_BOOL && out.as.b == true);
    rc = vm_call(s, bind_name(s, "fs.list_dir"), a, 1, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_ARRAY && j_array_len(s, out) == 1);
    expect_string(s, j_array_get(s, out, 0), "one.txt");
    /* stdout.write */
    a[0] = mk_str(s, "out1-");
    rc = vm_call(s, bind_name(s, "stdout.write"), a, 1, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    a[0] = mk_str(s, "out2");
    rc = vm_call(s, bind_name(s, "stdout.write"), a, 1, &out, &mod);
    CHECK(rc == JR_OK);
    CHECK(cout.len == 9 && memcmp(cout.data, "out1-out2", 9) == 0);
    /* stdout.flush */
    rc = vm_call(s, bind_name(s, "stdout.flush"), NULL, 0, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    /* stderr.write / stderr.flush */
    a[0] = mk_str(s, "e!");
    rc = vm_call(s, bind_name(s, "stderr.write"), a, 1, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    rc = vm_call(s, bind_name(s, "stderr.flush"), NULL, 0, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    CHECK(cerr.len == 2 && memcmp(cerr.data, "e!", 2) == 0);
    /* proc.args */
    rc = vm_call(s, bind_name(s, "proc.args"), NULL, 0, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_ARRAY && j_array_len(s, out) == 5);
    /* proc.env: hit + missing */
    a[0] = mk_str(s, "JADEER_RNJ_VM_ENV");
    rc = vm_call(s, bind_name(s, "proc.env"), a, 1, &out, &mod);
    CHECK(rc == JR_OK && out.tag == JV_NULL);
    /* time.monotonic_ms / time.unix_ms */
    rc = vm_call(s, bind_name(s, "time.monotonic_ms"), NULL, 0, &out, &mod);
    CHECK(rc == JR_OK && j_value_is_int(out));
    rc = vm_call(s, bind_name(s, "time.unix_ms"), NULL, 0, &out, &mod);
    CHECK(rc == JR_OK && j_value_is_int(out));

    /* bc.save_file from a VM frame saves the calling module: here the
     * throwaway module built by vm_call.  The first argument must be a
     * constant of that module, so build a dedicated function. */
    {
        JValue k[3];
        uint32_t code[7];
        JValue mname;
        JValue m2;
        JValue fn;
        JValue res;
        size_t mark = j_root_mark(s);
        rnj_path(fpath2, sizeof fpath2, ".vsave");
        mname = mk_str(s, "rnj_bc_save");
        j_root_push(s, &mname);
        m2 = j_vm_module_new(s, mname);
        j_root_push(s, &m2);
        k[0] = bind_name(s, "bc.save_file");
        k[1] = mk_str(s, fpath2);
        k[2] = j_value_null();
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_POP, 0);
        code[4] = U(JO_LOAD_NULL, 0);
        code[5] = U(JO_RET, 0);
        fn = mk_fn(s, "main", 0, 0, k, 3, code, 6);
        j_root_push(s, &fn);
        j_vm_function_set_home(s, fn, m2);
        CHECK(j_vm_module_add_function(s, m2, fn) == JR_OK);
        res = j_value_null();
        rc = j_vm_run(s, fn, NULL, 0, &res);
        CHECK(rc == JR_OK && res.tag == JV_NULL);
        CHECK(file_exists(fpath2));
        {
            size_t n = 0;
            char* bytes = file_read_raw(fpath2, &n);
            CHECK(n > 32 && memcmp(bytes, "JADEERBC", 8) == 0);
            CHECK(t_rd32((const unsigned char*)bytes + 8) == 3u);
            free(bytes);
        }
        j_root_restore(s, mark);
        remove(fpath2);
    }

    j_io_set_stdout_sink(s, NULL, NULL);
    j_io_set_stderr_sink(s, NULL, NULL);
    remove(cpath);
    os_rmdir(dpath);
    remove(fpath);
    j_rt_free(s);
    printf("RN-J-P-02 frozen builtins via JO_CALL: OK\n");
}

/* ======================================================================== */
/* RN-J-P-03 / N-03: exception bridge, finally, internal channel             */
/* ======================================================================== */

static void test_exception_bridge(void) {
    JState* s = new_core_state();
    char missing[256];
    JValue cls_nf;
    JValue cls_err;
    JValue read;
    JValue path;
    JValue k[6];
    JValue mod;
    JValue out;
    JResult rc;
    JValue fn_nf, fn_base, fn_fin, fn_uncaught;
    char* bytes = NULL;
    size_t blen = 0;
    char path_bad[256];

    rnj_path(missing, sizeof missing, "_exmiss");
    rnj_path(path_bad, sizeof path_bad, ".exist");

    cls_nf = j_host_bind_class(s, "HostNotFound", 12);
    cls_err = j_host_bind_class(s, "HostError", 9);
    CHECK(cls_nf.tag == JV_OBJECT && cls_err.tag == JV_OBJECT);
    CHECK(cls_nf.as.ptr != cls_err.as.ptr);
    CHECK(j_class_is_kind(s, cls_nf, cls_err));
    CHECK(!j_class_is_kind(s, cls_err, cls_nf));
    read = bind_name(s, "fs.read_text");
    path = mk_str(s, missing);

    /* constants: 0 HostNotFound, 1 HostError, 2 fs.read_text, 3 path,
     * 4 "caught", 5 null */
    k[0] = cls_nf;
    k[1] = cls_err;
    k[2] = read;
    k[3] = path;
    k[4] = mk_str(s, "caught");
    k[5] = j_value_null();

    mod = new_module(s, "rnj_ex");

    /* catch_nf: exact HostNotFound capture. */
    {
        uint32_t code[7];
        JVmExEntry e;
        code[0] = U(JO_LOAD_CONST, 2);
        code[1] = U(JO_LOAD_CONST, 3);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_POP, 0);
        code[5] = U(JO_LOAD_CONST, 4);
        code[6] = U(JO_RET, 0);
        fn_nf = mk_fn(s, "catch_nf", 0, 0, k, 6, code, 7);
        e.start = 0; e.end = 3; e.handler = 4;
        e.kind = (uint32_t)JVX_EXCEPT; e.cls_const = 0;
        j_vm_function_set_ex_table(s, fn_nf, &e, 1);
        reg_fn(s, mod, fn_nf);
    }
    /* catch_base: HostError base class captures the concrete class. */
    {
        uint32_t code[7];
        JVmExEntry e;
        code[0] = U(JO_LOAD_CONST, 2);
        code[1] = U(JO_LOAD_CONST, 3);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_POP, 0);
        code[5] = U(JO_LOAD_CONST, 4);
        code[6] = U(JO_RET, 0);
        fn_base = mk_fn(s, "catch_base", 0, 0, k, 6, code, 7);
        e.start = 0; e.end = 3; e.handler = 4;
        e.kind = (uint32_t)JVX_EXCEPT; e.cls_const = 1;
        j_vm_function_set_ex_table(s, fn_base, &e, 1);
        reg_fn(s, mod, fn_base);
    }
    /* finally_catch: FINALLY runs then the same exception is caught. */
    {
        uint32_t code[13];
        JVmExEntry es[2];
        code[0] = U(JO_LOAD_CONST, 2);
        code[1] = U(JO_LOAD_CONST, 3);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_POP, 0);
        code[4] = U(JO_JUMP, 8);
        code[5] = U(JO_LOAD_TRUE, 0);
        code[6] = U(JO_STORE_LOCAL, 0);
        code[7] = U(JO_END_FINALLY, 0);
        code[8] = U(JO_LOAD_FALSE, 0);
        code[9] = U(JO_RET, 0);
        code[10] = U(JO_POP, 0);
        code[11] = U(JO_LOAD_LOCAL, 0);
        code[12] = U(JO_RET, 0);
        fn_fin = mk_fn(s, "finally_catch", 0, 1, k, 6, code, 13);
        es[0].start = 0; es[0].end = 4; es[0].handler = 5;
        es[0].kind = (uint32_t)JVX_FINALLY; es[0].cls_const = 0;
        es[1].start = 0; es[1].end = 4; es[1].handler = 10;
        es[1].kind = (uint32_t)JVX_EXCEPT; es[1].cls_const = 0;
        j_vm_function_set_ex_table(s, fn_fin, es, 2);
        reg_fn(s, mod, fn_fin);
    }
    /* uncaught: no handler -> JR_ERR_UNCAUGHT with the Host throwable. */
    {
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 2);
        code[1] = U(JO_LOAD_CONST, 3);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_RET, 0);
        fn_uncaught = mk_fn(s, "uncaught", 0, 0, k, 6, code, 4);
        reg_fn(s, mod, fn_uncaught);
    }

    rc = j_bc_save(s, mod, &bytes, &blen);
    CHECK(rc == JR_OK);
    CHECK(t_rd32((const unsigned char*)bytes + 8) == 3u);
    CHECK(t_count_tag((const unsigned char*)bytes, 0x0Cu) == 1u);
    CHECK(t_count_tag((const unsigned char*)bytes, 0x0Du) == 2u);

    /* Run each function directly from the builder module first. */
    out = j_value_null();
    CHECK(j_vm_run(s, fn_nf, NULL, 0, &out) == JR_OK);
    expect_string(s, out, "caught");
    out = j_value_null();
    CHECK(j_vm_run(s, fn_base, NULL, 0, &out) == JR_OK);
    expect_string(s, out, "caught");
    out = j_value_null();
    CHECK(j_vm_run(s, fn_fin, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    out = j_value_null();
    CHECK(j_vm_run(s, fn_uncaught, NULL, 0, &out) == JR_ERR_UNCAUGHT);
    CHECK(j_value_is_throwable(out));
    expect_string(s, j_class_name(s, j_throwable_class(s, out)),
                  "HostNotFound");
    expect_string(s, j_throwable_message(s, out),
                  "fs.read_text: not-found");
    CHECK(j_throwable_cause(s, out).tag == JV_NULL);

    /* Load the saved v2 image in a fresh state and run the same functions:
     * ex-table cls_const now holds HOST_CLASS-bound class handles. */
    {
        JState* s2 = new_core_state();
        JValue mod2 = j_value_null();
        JValue fn;
        JValue name;
        JValue c0, c1, c2;
        CHECK(j_bc_load(s2, bytes, blen, &mod2) == JR_OK);
        CHECK(mod2.tag == JV_OBJECT);
        name = mk_str(s2, "catch_nf");
        fn = j_vm_module_find_function(s2, mod2, name);
        CHECK(fn.tag == JV_BYTECODE_FN);
        out = j_value_null();
        CHECK(j_vm_run(s2, fn, NULL, 0, &out) == JR_OK);
        expect_string(s2, out, "caught");
        name = mk_str(s2, "finally_catch");
        fn = j_vm_module_find_function(s2, mod2, name);
        CHECK(fn.tag == JV_BYTECODE_FN);
        out = j_value_null();
        CHECK(j_vm_run(s2, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        name = mk_str(s2, "uncaught");
        fn = j_vm_module_find_function(s2, mod2, name);
        out = j_value_null();
        CHECK(j_vm_run(s2, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        expect_string(s2, j_class_name(s2, j_throwable_class(s2, out)),
                      "HostNotFound");

        /* loaded constants bound at load time */
        name = mk_str(s2, "catch_nf");
        fn = j_vm_module_find_function(s2, mod2, name);
        c0 = j_vm_function_const_at(s2, fn, 0);
        c1 = j_vm_function_const_at(s2, fn, 1);
        c2 = j_vm_function_const_at(s2, fn, 2);
        CHECK(c0.as.ptr == j_host_bind_class(s2, "HostNotFound", 12).as.ptr);
        CHECK(c1.as.ptr == j_host_bind_class(s2, "HostError", 9).as.ptr);
        CHECK(c2.as.ptr == bind_name(s2, "fs.read_text").as.ptr);
        j_rt_free(s2);
    }

    /* ---- N-03: internal channel (arity / tag), no exception lookup ---- */
    {
        JState* s3 = new_core_state();
        JValue m3 = new_module(s3, "rnj_internal");
        JValue glob_name = mk_str(s3, "flag");
        size_t slot = 0;
        JValue kk[2];
        uint32_t code[10];
        JVmExEntry e;
        JValue fn;
        JVmErrorInfo info;
        JValue res;
        size_t mark;
        char saved_path[256];

        rnj_path(saved_path, sizeof saved_path, ".mustnotexist");
        j_vm_module_add_global(s3, m3, glob_name, &slot);
        kk[0] = bind_name(s3, "fs.read_text");
        kk[1] = mk_str(s3, missing);
        /* 0 push callee, 1 CALL 0 (arity mismatch: fs.read_text takes 1),
         * 2 POP, 3 null, 4 RET, 5..7 finally handler sets the global flag,
         * 8 null, 9 RET */
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_POP, 0);
        code[3] = U(JO_LOAD_NULL, 0);
        code[4] = U(JO_RET, 0);
        code[5] = U(JO_LOAD_TRUE, 0);
        code[6] = U(JO_SET_GLOBAL, 0);
        code[7] = U(JO_END_FINALLY, 0);
        code[8] = U(JO_LOAD_NULL, 0);
        code[9] = U(JO_RET, 0);
        fn = mk_fn(s3, "bad_arity", 0, 0, kk, 2, code, 10);
        e.start = 0; e.end = 3; e.handler = 5;
        e.kind = (uint32_t)JVX_FINALLY; e.cls_const = 0;
        j_vm_function_set_ex_table(s3, fn, &e, 1);
        j_vm_function_set_home(s3, fn, m3);
        CHECK(j_vm_module_add_function(s3, m3, fn) == JR_OK);

        mark = j_root_mark(s3);
        res = j_value_null();
        rc = j_vm_run(s3, fn, NULL, 0, &res);
        CHECK(rc == JR_ERR_ARITY);
        CHECK(res.tag == JV_NULL);
        j_vm_last_error(s3, &info);
        CHECK(info.code == JR_ERR_ARITY);
        CHECK(info.fn.tag == JV_BYTECODE_FN && info.fn.as.ptr == fn.as.ptr);
        CHECK(info.ip == 1u);
        CHECK(info.line == 0u);
        CHECK(j_vm_module_global_at(s3, m3, slot).tag == JV_NULL);
        CHECK(s3->vm.frame_len == 0 && !s3->vm.running);
        CHECK(j_root_mark(s3) == mark);

        /* tag violation: fs.read_text(float) -> BAD_TAG, same channel. */
        {
            JValue kk2[2];
            uint32_t c2[4];
            JValue f2;
            kk2[0] = bind_name(s3, "fs.read_text");
            kk2[1] = j_value_float(2.5);
            c2[0] = U(JO_LOAD_CONST, 0);
            c2[1] = U(JO_LOAD_CONST, 1);
            c2[2] = U(JO_CALL, 1);
            c2[3] = U(JO_RET, 0);
            f2 = mk_fn(s3, "bad_tag", 0, 0, kk2, 2, c2, 4);
            j_vm_function_set_home(s3, f2, m3);
            CHECK(j_vm_module_add_function(s3, m3, f2) == JR_OK);
            res = j_value_null();
            rc = j_vm_run(s3, f2, NULL, 0, &res);
            CHECK(rc == JR_ERR_BAD_TAG);
            CHECK(res.tag == JV_NULL);
            j_vm_last_error(s3, &info);
            CHECK(info.code == JR_ERR_BAD_TAG && info.ip == 2u);
            CHECK(info.fn.as.ptr == f2.as.ptr);
            CHECK(j_vm_module_global_at(s3, m3, slot).tag == JV_NULL);
        }

        /* Step budget: LOAD_CONST, LOAD_CONST, CALL, POP, LOAD_NULL, RET =
         * six instructions; the builtin call itself is exactly one step. */
        {
            JValue ks[2];
            uint32_t cs[6];
            JValue fs;
            JValue r;
            char existing[256];
            rnj_path(existing, sizeof existing, ".step");
            file_write_raw(existing, "s", 1);
            ks[0] = bind_name(s3, "fs.read_text");
            ks[1] = mk_str(s3, existing);
            cs[0] = U(JO_LOAD_CONST, 0);
            cs[1] = U(JO_LOAD_CONST, 1);
            cs[2] = U(JO_CALL, 1);
            cs[3] = U(JO_POP, 0);
            cs[4] = U(JO_LOAD_NULL, 0);
            cs[5] = U(JO_RET, 0);
            fs = mk_fn(s3, "steps", 0, 0, ks, 2, cs, 6);
            j_vm_function_set_home(s3, fs, m3);
            CHECK(j_vm_module_add_function(s3, m3, fs) == JR_OK);

            j_vm_set_limits(s3, UINT64_C(5), 256u, (size_t)1u << 20);
            r = j_value_null();
            CHECK(j_vm_run(s3, fs, NULL, 0, &r) == JR_ERR_STEP_LIMIT);
            j_vm_last_error(s3, &info);
            CHECK(info.code == JR_ERR_STEP_LIMIT && info.ip == 5u);

            j_vm_set_limits(s3, UINT64_C(6), 256u, (size_t)1u << 20);
            r = j_value_null();
            CHECK(j_vm_run(s3, fs, NULL, 0, &r) == JR_OK);
            CHECK(r.tag == JV_NULL);

            /* max_depth = 1: the builtin consumes no VM depth (native calls
             * create no frame), so the single main frame still runs. */
            j_vm_set_limits(s3, UINT64_C(6), 1u, (size_t)1u << 20);
            r = j_value_null();
            CHECK(j_vm_run(s3, fs, NULL, 0, &r) == JR_OK);
            j_vm_set_limits(s3, UINT64_C(10000000), 256u,
                            (size_t)1u << 20);
            remove(existing);
        }

        j_rt_free(s3);
    }

    free(bytes);
    remove(path_bad);
    j_rt_free(s);
    printf("RN-J-P-03/N-03 exception bridge & internal channel: OK\n");
}

/* ======================================================================== */
/* RN-J-P-13: HOST references in every value position                        */
/* ======================================================================== */

static void test_ref_positions(void) {
    JState* s = new_core_state();
    JValue pa = bind_name(s, "proc.args");
    JValue mod = new_module(s, "rnj_pos");
    JValue holder_cls, holder_inst, ping_cls, ping_inst, arr;
    JValue fname, hname, mname, mfield;
    JValue mnames[1], mfns[1];
    char* bytes = NULL;
    size_t blen = 0;
    JState* s2;
    JValue mod2 = j_value_null();
    JValue out;
    static const char* const fnames[4] = {
        "f_const", "f_array", "f_field", "f_method"
    };
    size_t fi;

    fname = mk_str(s, "f");
    hname = mk_str(s, "Holder");
    holder_cls = j_class_new(s, hname, j_value_null(), &fname, 1);
    holder_inst = j_object_new(s, holder_cls);
    j_object_set(s, holder_inst, 0, pa);

    arr = j_array_new(s);
    j_array_push(s, arr, pa);

    mname = mk_str(s, "Pingable");
    ping_cls = j_class_new(s, mname, j_value_null(), NULL, 0);
    mfield = mk_str(s, "ping");
    mnames[0] = mfield;
    mfns[0] = pa;
    j_class_set_method_table(s, ping_cls, mnames, mfns, 1);
    ping_inst = j_object_new(s, ping_cls);

    {
        JValue k[1];
        uint32_t code[3];
        k[0] = pa;
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_RET, 0);
        reg_fn(s, mod, mk_fn(s, fnames[0], 0, 0, k, 1, code, 3));
    }
    {
        JValue k[2];
        uint32_t code[5];
        k[0] = arr;
        k[1] = j_bigint_from_i64(s, 0);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_ARRAY_GET, 0);
        code[3] = U(JO_CALL, 0);
        code[4] = U(JO_RET, 0);
        reg_fn(s, mod, mk_fn(s, fnames[1], 0, 0, k, 2, code, 5));
    }
    {
        JValue k[1];
        uint32_t code[4];
        k[0] = holder_inst;
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_GET_FIELD, 0);
        code[2] = U(JO_CALL, 0);
        code[3] = U(JO_RET, 0);
        reg_fn(s, mod, mk_fn(s, fnames[2], 0, 0, k, 1, code, 4));
    }
    {
        JValue k[2];
        uint32_t code[4];
        k[0] = ping_inst;
        k[1] = mfield;
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_METHOD, 1);
        code[2] = U(JO_CALL, 0);
        code[3] = U(JO_RET, 0);
        reg_fn(s, mod, mk_fn(s, fnames[3], 0, 0, k, 2, code, 4));
    }

    CHECK(j_bc_save(s, mod, &bytes, &blen) == JR_OK);
    CHECK(t_rd32((const unsigned char*)bytes + 8) == 3u);
    CHECK(t_count_tag((const unsigned char*)bytes, 0x0Cu) == 1u); /* dedup */
    CHECK(t_count_tag((const unsigned char*)bytes, 0x0Du) == 0u);

    s2 = new_core_state();
    CHECK(j_bc_load(s2, bytes, blen, &mod2) == JR_OK);
    for (fi = 0; fi < 4; ++fi) {
        JValue name = mk_str(s2, fnames[fi]);
        JValue fn = j_vm_module_find_function(s2, mod2, name);
        JResult rc;
        CHECK(fn.tag == JV_BYTECODE_FN);
        out = j_value_null();
        rc = j_vm_run(s2, fn, NULL, 0, &out);
        if (rc != JR_OK) {
            fprintf(stderr, "failing ref position '%s': rc=%d\n",
                    fnames[fi], (int)rc);
        }
        CHECK(rc == JR_OK);
        CHECK(out.tag == JV_ARRAY);
        CHECK(j_array_len(s2, out) == 5); /* proc.args: receiver NOT injected */
        expect_string(s2, j_array_get(s2, out, 1), "alpha");
    }
    j_rt_free(s2);
    free(bytes);
    j_rt_free(s);
    printf("RN-J-P-13 HOST reference positions: OK\n");
}

/* ======================================================================== */
/* RN-J-P-04/P-05/P-06/P-12, N-02/N-09: .jbc v2 format and version matrix    */
/* ======================================================================== */

static JValue build_simple_module(JState* s, const char* module_name,
                                  const char* fn_name) {
    JValue mod = new_module(s, module_name);
    uint32_t code[2];
    code[0] = U(JO_LOAD_NULL, 0);
    code[1] = U(JO_RET, 0);
    reg_fn(s, mod, mk_fn(s, fn_name, 0, 0, NULL, 0, code, 2));
    return mod;
}

static void test_format_and_versions(void) {
    JState* s = new_core_state();
    JValue mod1;
    char* v1 = NULL;
    size_t v1len = 0;
    char* v1b = NULL;
    size_t v1blen = 0;
    JValue mod2;
    char* a = NULL;
    size_t alen = 0;
    char* b = NULL;
    size_t blen = 0;
    JValue sentinel;

    /* --- v1 minimal emission for a closure with no HOST reference --- */
    mod1 = build_simple_module(s, "rnj_v1", "main");
    CHECK(j_bc_save(s, mod1, &v1, &v1len) == JR_OK);
    CHECK(v1len > 40u);
    CHECK(t_rd32((const unsigned char*)v1 + 8) == 3u);
    CHECK(j_bc_save(s, mod1, &v1b, &v1blen) == JR_OK);
    CHECK(v1len == v1blen && memcmp(v1, v1b, v1len) == 0);
    CHECK(t_count_tag((const unsigned char*)v1, 0x0Cu) == 0u);
    CHECK(t_count_tag((const unsigned char*)v1, 0x0Du) == 0u);

    /* v1 roundtrip and re-save stay v1 and byte-identical. */
    {
        JValue m = j_value_null();
        char* c = NULL;
        size_t clen = 0;
        CHECK(j_bc_load(s, v1, v1len, &m) == JR_OK);
        CHECK(j_bc_save(s, m, &c, &clen) == JR_OK);
        CHECK(clen == v1len && memcmp(c, v1, v1len) == 0);
        CHECK(t_rd32((const unsigned char*)c + 8) == 3u);
        j_bc_free(c);
    }
    j_bc_free(v1);
    j_bc_free(v1b);

    /* --- v2 emission with builtin + Host class + Host-class throwable --- */
    {
        JValue k[7];
        uint32_t code[2];
        JValue thr;
        JValue cls_nf = j_host_bind_class(s, "HostNotFound", 12);
        JValue cls_err = j_host_bind_class(s, "HostError", 9);
        JValue msg = mk_str(s, "boom");
        mod2 = new_module(s, "rnj_v2");
        k[0] = bind_name(s, "fs.read_text");
        k[1] = bind_name(s, "proc.args");
        k[2] = cls_nf;
        k[3] = cls_err;
        k[4] = msg;
        thr = j_throwable_new(s, cls_nf, msg, j_value_null());
        k[5] = thr;
        k[6] = j_value_null();
        code[0] = U(JO_LOAD_NULL, 0);
        code[1] = U(JO_RET, 0);
        reg_fn(s, mod2, mk_fn(s, "main", 0, 0, k, 7, code, 2));
    }
    CHECK(j_bc_save(s, mod2, &a, &alen) == JR_OK);
    CHECK(t_rd32((const unsigned char*)a + 8) == 3u);
    CHECK(t_count_tag((const unsigned char*)a, 0x0Cu) == 2u);
    CHECK(t_count_tag((const unsigned char*)a, 0x0Du) == 2u);
    CHECK(t_count_tag((const unsigned char*)a, 0x09u) == 2u); /* throwable + module */
    {
        /* HOST_BUILTIN record body layout: tag 0x0C | len 4 | name_ref -> STRING */
        uint32_t pool = t_rd32((const unsigned char*)a + 16);
        uint32_t i;
        int seen_builtin = 0;
        int seen_class = 0;
        for (i = 0; i < pool; ++i) {
            size_t off = t_rec_off((const unsigned char*)a, i);
            unsigned tg = (unsigned char)a[off];
            if (tg == 0x0Cu || tg == 0x0Du) {
                uint32_t bl = t_rd32((const unsigned char*)a + off + 1);
                uint32_t nr = t_rd32((const unsigned char*)a + off + 5);
                size_t noff;
                uint32_t sl;
                CHECK(bl == 4u);
                CHECK(nr < pool);
                noff = t_rec_off((const unsigned char*)a, nr);
                CHECK((unsigned char)a[noff] == 0x04u);
                sl = t_rd32((const unsigned char*)a + noff + 1);
                CHECK(sl >= 4u);
                if (tg == 0x0Cu) seen_builtin++;
                else seen_class++;
            }
        }
        CHECK(seen_builtin == 2 && seen_class == 2);
    }
    CHECK(j_bc_save(s, mod2, &b, &blen) == JR_OK);
    CHECK(alen == blen && memcmp(a, b, alen) == 0);
    j_bc_free(b);
    b = NULL;

    /* Roundtrip: save(load(save(M))) == save(M); identity is restored. */
    {
        JState* s2 = new_core_state();
        JValue m2 = j_value_null();
        char* c = NULL;
        size_t clen = 0;
        JValue fn;
        JValue name;
        JValue c0, c1, c2, c3, c5;
        CHECK(j_bc_load(s2, a, alen, &m2) == JR_OK);
        CHECK(j_bc_save(s2, m2, &c, &clen) == JR_OK);
        CHECK(clen == alen && memcmp(c, a, alen) == 0);
        name = mk_str(s2, "main");
        fn = j_vm_module_find_function(s2, m2, name);
        CHECK(fn.tag == JV_BYTECODE_FN);
        c0 = j_vm_function_const_at(s2, fn, 0);
        c1 = j_vm_function_const_at(s2, fn, 1);
        c2 = j_vm_function_const_at(s2, fn, 2);
        c3 = j_vm_function_const_at(s2, fn, 3);
        c5 = j_vm_function_const_at(s2, fn, 5);
        CHECK(c0.tag == JV_FUNCTION);
        CHECK(c0.as.ptr == bind_name(s2, "fs.read_text").as.ptr);
        CHECK(c1.as.ptr == bind_name(s2, "proc.args").as.ptr);
        CHECK(c0.as.ptr != c1.as.ptr);
        CHECK(c2.as.ptr == j_host_bind_class(s2, "HostNotFound", 12).as.ptr);
        CHECK(c3.as.ptr == j_host_bind_class(s2, "HostError", 9).as.ptr);
        CHECK(c2.as.ptr != c3.as.ptr);
        CHECK(j_value_is_throwable(c5));
        CHECK(j_throwable_class(s2, c5).as.ptr == c2.as.ptr);
        expect_string(s2, j_throwable_message(s2, c5), "boom");
        CHECK(j_throwable_cause(s2, c5).tag == JV_NULL);
        j_bc_free(c);
        j_rt_free(s2);
    }

    /* --- hand-made images: loader L/B rules and duplicate identity --- */
    {
        TBuf img;
        JState* t;
        JValue m = j_value_null();
        uint32_t pool;
        JValue fval;

        /* duplicate HOST_BUILTIN records load to one registry handle */
        memset(&img, 0, sizeof img);
        make_host_image(&img, 3u, 0, "fs.read_text", 1, 0);
        t = new_core_state();
        sentinel = j_value_bool(true);
        m = sentinel;
        CHECK(j_bc_load(t, (const char*)img.p, img.len, &m) == JR_OK);
        CHECK(m.tag == JV_OBJECT);
        pool = t_rd32(img.p + 16);
        CHECK(pool == 8u);
        {
            JValue fn = j_vm_module_function_at(t, m, 0);
            JValue k0 = j_vm_function_const_at(t, fn, 0);
            JValue k1 = j_vm_function_const_at(t, fn, 1);
            CHECK(k0.tag == JV_FUNCTION && k1.tag == JV_FUNCTION);
            CHECK(k0.as.ptr == k1.as.ptr);
            CHECK(k0.as.ptr == bind_name(t, "fs.read_text").as.ptr);
        }
        j_rt_free(t);
        free(img.p);

        /* duplicate HOST_CLASS records converge to one Host class handle */
        memset(&img, 0, sizeof img);
        make_host_image(&img, 3u, 1, "HostNotFound", 1, 0);
        t = new_core_state();
        CHECK(j_bc_load(t, (const char*)img.p, img.len, &m) == JR_OK);
        {
            JValue fn = j_vm_module_function_at(t, m, 0);
            JValue k0 = j_vm_function_const_at(t, fn, 0);
            JValue k1 = j_vm_function_const_at(t, fn, 1);
            CHECK(k0.tag == JV_OBJECT && k1.tag == JV_OBJECT);
            CHECK(k0.as.ptr == k1.as.ptr);
            CHECK(k0.as.ptr == j_host_bind_class(t, "HostNotFound", 12).as.ptr);
        }
        j_rt_free(t);
        free(img.p);

        /* unconfigured registry: valid name is missing; set(CORE) then the
         * very same image loads and the constants hold the bound handles. */
        memset(&img, 0, sizeof img);
        make_host_image(&img, 3u, 0, "fs.read_text", 1, 0);
        t = j_rt_new();
        CHECK(t != NULL);
        j_gc_set_auto(t, false); /* see new_core_state: handles are unrooted */
        m = sentinel;
        CHECK(j_bc_load(t, (const char*)img.p, img.len, &m) ==
              JR_ERR_MISSING_BUILTIN);
        CHECK(m.tag == sentinel.tag && m.as.b == sentinel.as.b);
        CHECK(j_gc_object_count(t) == jadeer_v3_interned_count(t));
        j_host_builtins_set(t, J_HOST_SET_CORE);
        CHECK(j_bc_load(t, (const char*)img.p, img.len, &m) == JR_OK);
        {
            JValue fn = j_vm_module_function_at(t, m, 0);
            fval = j_vm_function_const_at(t, fn, 0);
            CHECK(fval.tag == JV_FUNCTION);
            CHECK(fval.as.ptr == bind_name(t, "fs.read_text").as.ptr);
        }
        /* failed loads on a CORE state leave the object list unchanged */
        {
            JState* t2 = new_core_state();
            size_t before = j_gc_object_count(t2);
            JValue keep = j_value_bool(false);
            JValue mm = keep;
            TBuf bad;
            memset(&bad, 0, sizeof bad);
            make_host_image(&bad, 3u, 0, "no.such.builtin", 0, 0);
            CHECK(j_bc_load(t2, (const char*)bad.p, bad.len, &mm) ==
                  JR_ERR_MISSING_BUILTIN);
            CHECK(mm.tag == keep.tag && mm.as.b == keep.as.b);
            CHECK(j_gc_object_count(t2) == before);
            free(bad.p);
            memset(&bad, 0, sizeof bad);
            make_host_image(&bad, 3u, 0, "", 0, 0);
            CHECK(j_bc_load(t2, (const char*)bad.p, bad.len, &mm) ==
                  JR_ERR_MISSING_BUILTIN);
            CHECK(j_gc_object_count(t2) == before);
            free(bad.p);
            j_rt_free(t2);
        }
        j_rt_free(t);
        free(img.p);

        /* L3: name_ref not a STRING -> BAD_ENCODING; body_len != 4 -> same */
        memset(&img, 0, sizeof img);
        make_host_image(&img, 3u, 0, "fs.read_text", 0, 1);
        t = new_core_state();
        m = sentinel;
        CHECK(j_bc_load(t, (const char*)img.p, img.len, &m) ==
              JR_ERR_BAD_ENCODING);
        CHECK(m.tag == sentinel.tag);
        j_rt_free(t);
        free(img.p);

        memset(&img, 0, sizeof img);
        make_host_image(&img, 3u, 0, "fs.read_text", 0, 2);
        t = new_core_state();
        m = sentinel;
        CHECK(j_bc_load(t, (const char*)img.p, img.len, &m) ==
              JR_ERR_BAD_ENCODING);
        CHECK(m.tag == sentinel.tag);
        j_rt_free(t);
        free(img.p);

        /* VM v3: v1 images are rejected at the version gate (D-01). */
        memset(&img, 0, sizeof img);
        make_host_image(&img, 1u, 0, "fs.read_text", 0, 0);
        t = new_core_state();
        m = sentinel;
        CHECK(j_bc_load(t, (const char*)img.p, img.len, &m) ==
              JR_ERR_BAD_VERSION);
        CHECK(m.tag == sentinel.tag);
        j_rt_free(t);
        free(img.p);

        memset(&img, 0, sizeof img);
        make_host_image(&img, 1u, 1, "HostNotFound", 0, 0);
        t = new_core_state();
        CHECK(j_bc_load(t, (const char*)img.p, img.len, &m) ==
              JR_ERR_BAD_VERSION);
        j_rt_free(t);
        free(img.p);

        /* old version 2 -> BAD_VERSION (only v3 is accepted) */
        memset(&img, 0, sizeof img);
        make_host_image(&img, 2u, 0, "fs.read_text", 0, 0);
        t = new_core_state();
        m = sentinel;
        CHECK(j_bc_load(t, (const char*)img.p, img.len, &m) ==
              JR_ERR_BAD_VERSION);
        CHECK(m.tag == sentinel.tag);
        j_rt_free(t);
        free(img.p);
    }

    /* v3 image patched to an old version word -> BAD_VERSION */
    {
        JState* t = new_core_state();
        unsigned char* cp = (unsigned char*)malloc(alen);
        JValue mm = sentinel;
        CHECK(cp != NULL);
        memcpy(cp, a, alen);
        t_wr32(cp + 8, 1u);
        /* strip checksum so the header-level checksum rule does not mask it */
        t_wr32(cp + 12, 0u);
        CHECK(j_bc_load(t, (const char*)cp, alen - 8u, &mm) ==
              JR_ERR_BAD_VERSION);
        CHECK(mm.tag == sentinel.tag);
        t_wr32(cp + 8, 3u);
        CHECK(j_bc_load(t, (const char*)cp, alen - 8u, &mm) == JR_OK);
        free(cp);
        j_rt_free(t);
    }

    j_bc_free(a);
    j_rt_free(s);
    printf("RN-J-P-04/P-05/P-06/P-12/N-02/N-09 format & versions: OK\n");
}

/* ======================================================================== */
/* RN-J-N-05: mixed closures are unserializable; builtins stay serializable  */
/* ======================================================================== */

static JResult native_noop(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)s; (void)args; (void)argc;
    *out = j_value_null();
    return JR_OK;
}

static void test_save_mixed_closure(void) {
    JState* s = new_core_state();
    JValue native = j_function_new(s, mk_str(s, "host-native"), 0, false,
                                   native_noop);
    JValue callee;
    JValue k[2];
    uint32_t code[2];
    JValue mod;
    char* out_bytes = (char*)(uintptr_t)1u;
    size_t out_len = 12345u;
    JResult rc;

    /* builtin handle + host native non-builtin JV_FUNCTION -> UNSERIALIZABLE */
    k[0] = bind_name(s, "proc.args");
    k[1] = native;
    code[0] = U(JO_LOAD_NULL, 0);
    code[1] = U(JO_RET, 0);
    mod = new_module(s, "rnj_mixed");
    reg_fn(s, mod, mk_fn(s, "main", 0, 0, k, 2, code, 2));
    rc = j_bc_save(s, mod, &out_bytes, &out_len);
    CHECK(rc == JR_ERR_UNSERIALIZABLE);
    CHECK(out_bytes == (char*)(uintptr_t)1u && out_len == 12345u);

    /* JCallable wrapping a builtin -> same code */
    callee = j_callable_from_function(s, bind_name(s, "proc.args"));
    CHECK(callee.tag == JV_CALLABLE);
    k[0] = bind_name(s, "proc.args");
    k[1] = callee;
    mod = new_module(s, "rnj_mixed2");
    reg_fn(s, mod, mk_fn(s, "main", 0, 0, k, 2, code, 2));
    out_bytes = (char*)(uintptr_t)1u;
    out_len = 12345u;
    rc = j_bc_save(s, mod, &out_bytes, &out_len);
    CHECK(rc == JR_ERR_UNSERIALIZABLE);
    CHECK(out_bytes == (char*)(uintptr_t)1u && out_len == 12345u);

    /* the same module *without* the native / callable is serializable (v2) */
    k[0] = bind_name(s, "proc.args");
    k[1] = j_value_null();
    mod = new_module(s, "rnj_mixed3");
    reg_fn(s, mod, mk_fn(s, "main", 0, 0, k, 2, code, 2));
    out_bytes = NULL;
    out_len = 0;
    CHECK(j_bc_save(s, mod, &out_bytes, &out_len) == JR_OK);
    CHECK(out_bytes != NULL && out_len > 32u);
    CHECK(t_rd32((const unsigned char*)out_bytes + 8) == 3u);
    j_bc_free(out_bytes);

    j_rt_free(s);
    printf("RN-J-N-05 mixed closure save: OK\n");
}

/* ======================================================================== */
/* RN-J-N-04: bc.save_file state/key errors                                  */
/* ======================================================================== */

static void test_bc_save_file_errors(void) {
    JState* s = new_core_state();
    JValue save_h = bind_name(s, "bc.save_file");
    JValue out;
    JValue p;
    char nope[256];
    JResult rc;

    rnj_path(nope, sizeof nope, ".mustnotexist");

    /* direct host call: no active bytecode frame -> HostBadState */
    p = mk_str(s, nope);
    out = j_value_null();
    rc = j_function_call(s, save_h, &p, 1, &out);
    expect_thrown(s, rc, out, "HostBadState", "bc.save_file: bad-state");
    CHECK(!file_exists(nope));

    /* path key violations -> HostBadArg (before any OS call) */
    {
        JValue bad;
        JValue o;
        char* buf;
        CHECK(j_string_new(s, "", 0, &bad) == JR_OK);
        o = j_value_null();
        rc = j_function_call(s, save_h, &bad, 1, &o);
        expect_thrown(s, rc, o, "HostBadArg", "bc.save_file: bad-arg");

        CHECK(j_string_new(s, "a\0b", 3, &bad) == JR_OK);
        o = j_value_null();
        rc = j_function_call(s, save_h, &bad, 1, &o);
        expect_thrown(s, rc, o, "HostBadArg", "bc.save_file: bad-arg");

        buf = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 2u);
        CHECK(buf != NULL);
        memset(buf, 'q', J_PLATFORM_MAX_TEXT_BYTES + 1u);
        CHECK(j_string_new(s, buf, J_PLATFORM_MAX_TEXT_BYTES + 1u, &bad) ==
              JR_OK);
        o = j_value_null();
        rc = j_function_call(s, save_h, &bad, 1, &o);
        expect_thrown(s, rc, o, "HostBadArg", "bc.save_file: bad-arg");
        free(buf);
    }

    /* a builder function with home == JV_NULL -> HostBadState (via VM) */
    {
        JValue k[2];
        uint32_t code[6];
        JValue fn;
        JValue res;
        k[0] = save_h;
        k[1] = mk_str(s, nope);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_POP, 0);
        code[4] = U(JO_LOAD_NULL, 0);
        code[5] = U(JO_RET, 0);
        fn = mk_fn(s, "homeless", 0, 0, k, 2, code, 6);
        res = j_value_null();
        rc = j_vm_run(s, fn, NULL, 0, &res);
        CHECK(rc == JR_ERR_UNCAUGHT);
        expect_thrown(s, rc == JR_ERR_UNCAUGHT ? JR_ERR_THROWN : rc, res,
                      "HostBadState", "bc.save_file: bad-state");
        CHECK(!file_exists(nope));
    }

    /* inside a frame, bad path -> HostBadArg; valid path -> saved */
    {
        JValue mod = new_module(s, "rnj_bcsave");
        JValue k[2];
        uint32_t code[7];
        JValue fn;
        JValue res;
        char okpath[256];
        k[0] = save_h;
        k[1] = mk_str(s, "");
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_POP, 0);
        code[4] = U(JO_LOAD_NULL, 0);
        code[5] = U(JO_RET, 0);
        code[6] = U(JO_NOP, 0);
        fn = mk_fn(s, "trybad", 0, 0, k, 2, code, 6);
        reg_fn(s, mod, fn);
        res = j_value_null();
        rc = j_vm_run(s, fn, NULL, 0, &res);
        CHECK(rc == JR_ERR_UNCAUGHT);
        expect_thrown(s, rc == JR_ERR_UNCAUGHT ? JR_ERR_THROWN : rc, res,
                      "HostBadArg", "bc.save_file: bad-arg");

        rnj_path(okpath, sizeof okpath, ".selfsave");
        k[1] = mk_str(s, okpath);
        fn = mk_fn(s, "tryok", 0, 0, k, 2, code, 6);
        reg_fn(s, mod, fn);
        res = j_value_null();
        rc = j_vm_run(s, fn, NULL, 0, &res);
        CHECK(rc == JR_OK && res.tag == JV_NULL);
        CHECK(file_exists(okpath));
        remove(okpath);
    }

    j_rt_free(s);
    printf("RN-J-N-04 bc.save_file state/key errors: OK\n");
}

/* ======================================================================== */
/* RN-J-P-08: bootstrap-like self-copy smoke (byte-exact fixed point)        */
/* ======================================================================== */

static JValue build_smoke_module(JState* s, const char* in_path,
                                 const char* out_path, const char* save_path,
                                 JValue* out_main) {
    JValue mod = new_module(s, "rnj_smoke");
    JValue k[7];
    uint32_t code[19];
    JValue fn;
    size_t n = 0;

    k[0] = mk_str(s, in_path);
    k[1] = mk_str(s, out_path);
    k[2] = mk_str(s, save_path);
    k[3] = bind_name(s, "fs.read_text");
    k[4] = bind_name(s, "stdout.write");
    k[5] = bind_name(s, "fs.write_text");
    k[6] = bind_name(s, "bc.save_file");

    code[n++] = U(JO_LOAD_CONST, 3);
    code[n++] = U(JO_LOAD_CONST, 0);
    code[n++] = U(JO_CALL, 1);
    code[n++] = U(JO_STORE_LOCAL, 0);
    code[n++] = U(JO_LOAD_CONST, 4);
    code[n++] = U(JO_LOAD_LOCAL, 0);
    code[n++] = U(JO_CALL, 1);
    code[n++] = U(JO_POP, 0);
    code[n++] = U(JO_LOAD_CONST, 5);
    code[n++] = U(JO_LOAD_CONST, 1);
    code[n++] = U(JO_LOAD_LOCAL, 0);
    code[n++] = U(JO_CALL, 2);
    code[n++] = U(JO_POP, 0);
    code[n++] = U(JO_LOAD_CONST, 6);
    code[n++] = U(JO_LOAD_CONST, 2);
    code[n++] = U(JO_CALL, 1);
    code[n++] = U(JO_POP, 0);
    code[n++] = U(JO_LOAD_NULL, 0);
    code[n++] = U(JO_RET, 0);
    CHECK(n == 19u);
    fn = mk_fn(s, "main", 0, 1, k, 7, code, n);
    reg_fn(s, mod, fn);
    *out_main = fn;
    return mod;
}

static void test_bootstrap_smoke(void) {
    static const char k_input[] = "jadeer rn-j smoke\nsecond line \xE2\x82\xAC\n";
    char in_path[256], out_path[256], copy_path[256];
    JState* s;
    JValue mod;
    JValue main_fn;
    JValue out;
    char* image = NULL;
    size_t image_len = 0;
    char* got = NULL;
    size_t got_len = 0;
    Cap cap;
    JResult rc;

    rnj_path(in_path, sizeof in_path, ".in");
    rnj_path(out_path, sizeof out_path, ".out");
    rnj_path(copy_path, sizeof copy_path, ".copy.jbc");
    file_write_raw(in_path, k_input, sizeof k_input - 1u);

    s = new_core_state();
    memset(&cap, 0, sizeof cap);
    j_io_set_stdout_sink(s, cap_sink, &cap);

    mod = build_smoke_module(s, in_path, out_path, copy_path, &main_fn);

    rc = j_bc_save(s, mod, &image, &image_len);
    CHECK(rc == JR_OK);
    CHECK(t_rd32((const unsigned char*)image + 8) == 3u);
    /* exactly the three referenced builtins: fs.read_text, stdout.write,
     * bc.save_file ... plus fs.write_text used by the write step */
    CHECK(t_count_tag((const unsigned char*)image, 0x0Cu) == 4u);

    /* run the builder module: read -> stdout -> write out file -> self copy */
    out = j_value_null();
    rc = j_vm_run(s, main_fn, NULL, 0, &out);
    CHECK(rc == JR_OK);
    CHECK(cap.len == sizeof k_input - 1u);
    CHECK(memcmp(cap.data, k_input, cap.len) == 0);
    got = file_read_raw(out_path, &got_len);
    CHECK(got_len == sizeof k_input - 1u &&
          memcmp(got, k_input, got_len) == 0);
    free(got);
    got = file_read_raw(copy_path, &got_len);
    CHECK(got_len == image_len && memcmp(got, image, got_len) == 0);
    free(got);
    j_rt_free(s);

    /* copy.jbc re-loaded, run again: still byte-identical (fixed point). */
    {
        JState* s2 = new_core_state();
        JValue m2 = j_value_null();
        JValue name;
        JValue fn;
        Cap cap2;
        memset(&cap2, 0, sizeof cap2);
        j_io_set_stdout_sink(s2, cap_sink, &cap2);
        rc = j_bc_load(s2, image, image_len, &m2);
        CHECK(rc == JR_OK);
        name = mk_str(s2, "main");
        fn = j_vm_module_find_function(s2, m2, name);
        CHECK(fn.tag == JV_BYTECODE_FN);
        out = j_value_null();
        rc = j_vm_run(s2, fn, NULL, 0, &out);
        CHECK(rc == JR_OK);
        CHECK(cap2.len == sizeof k_input - 1u &&
              memcmp(cap2.data, k_input, cap2.len) == 0);
        got = file_read_raw(copy_path, &got_len);
        CHECK(got_len == image_len && memcmp(got, image, got_len) == 0);
        free(got);
        /* saving the loaded module again equals the snapshot byte for byte */
        {
            char* again = NULL;
            size_t again_len = 0;
            CHECK(j_bc_save(s2, m2, &again, &again_len) == JR_OK);
            CHECK(again_len == image_len &&
                  memcmp(again, image, image_len) == 0);
            j_bc_free(again);
        }
        j_rt_free(s2);
    }

    j_bc_free(image);
    remove(in_path);
    remove(out_path);
    remove(copy_path);
    printf("RN-J-P-08 bootstrap-like self-copy smoke: OK\n");
}

/* ======================================================================== */
/* RN-J-GC1..GC5: stress, roots, churn, lazy class creation, resources       */
/* ======================================================================== */

static void test_gc_stress_all_builtins(void) {
    JState* s = new_core_state();
    static const unsigned char stress_raw[5] = {
        0x00u, 0x01u, 0x7Fu, 0x80u, 0xFFu
    };
    Cap cout, cerr;
    char fpath[256], dpath[256], cpath[400], spath[256], missing[256];
    JValue a[2];
    JValue out;
    JValue stress_arr;
    JValue stress_bad;
    JValue stress_text;
    JValue stress_prefix;
    JValue stress_suffix;
    JValue stress_bigint;
    JValue stress_bool;
    JValue stress_idx;
    JValue stress_bad_index;
    JValue stress_float;
    JValue stress_negzero;
    JValue stress_parts;
    JValue stress_bad_parts_tag;
    JValue stress_bad_parts_elem;
    JValue stress_bad_elem;
    JValue mod;
    JValue main_fn;
    char* bytes_plain = NULL;
    size_t plain_len = 0;
    char* bytes_stress = NULL;
    size_t stress_len = 0;
    JResult rc;
    size_t rmark;
    size_t bi;

    memset(&cout, 0, sizeof cout);
    memset(&cerr, 0, sizeof cerr);
    j_io_set_stdout_sink(s, cap_sink, &cout);
    j_io_set_stderr_sink(s, cap_sink, &cerr);

    rnj_path(fpath, sizeof fpath, ".sx");
    rnj_path(spath, sizeof spath, ".sxcopy");
    rnj_path(dpath, sizeof dpath, "_sd");
    rnj_path(missing, sizeof missing, "_smiss");
    os_mkdir(dpath);
    snprintf(cpath, sizeof cpath, "%s%c%s", dpath,
#if defined(_WIN32)
             '\\'
#else
             '/'
#endif
             , "e.txt");

    /* Save the smoke module without stress first (reference bytes). */
    {
        JState* t = new_core_state();
        JValue m;
        JValue f;
        m = build_smoke_module(t, fpath, cpath, spath, &f);
        CHECK(j_bc_save(t, m, &bytes_plain, &plain_len) == JR_OK);
        j_rt_free(t);
    }

    /* Run the smoke module under stress: all allocations during the run
     * (including the exception/message path below) trigger collections. */
    file_write_raw(fpath, "stress-data", 11);
    mod = build_smoke_module(s, fpath, cpath, spath, &main_fn);
    rmark = j_root_mark(s);
    j_root_push(s, &mod);
    j_root_push(s, &main_fn);
    j_root_push(s, &a[0]);
    j_root_push(s, &a[1]);
    /* Pre-build the byte arrays before stress is enabled, then root them in
     * the same way the other arguments are rooted. */
    stress_arr = mk_byte_array(s, stress_raw, 5u);
    j_root_push(s, &stress_arr);
    stress_bad = j_array_new(s);
    j_array_push(s, stress_bad, j_bigint_from_i64(s, 65));
    j_array_push(s, stress_bad, j_bigint_from_i64(s, 256));
    j_root_push(s, &stress_bad);
    /* Pre-build every string/format argument before stress is enabled and
     * keep each one rooted for the whole stress section. */
    stress_text = mk_str(s, "a" TS_ZHONG TS_EMOJI "b");
    j_root_push(s, &stress_text);
    stress_prefix = mk_str(s, "a" TS_ZHONG);
    j_root_push(s, &stress_prefix);
    stress_suffix = mk_str(s, TS_EMOJI "b");
    j_root_push(s, &stress_suffix);
    CHECK(j_bigint_parse(s, "123456789012345678901234567890", 30,
                         &stress_bigint) == JR_OK);
    j_root_push(s, &stress_bigint);
    stress_bool = j_value_bool(true);
    j_root_push(s, &stress_bool);
    stress_idx = j_bigint_from_i64(s, 2);
    j_root_push(s, &stress_idx);
    stress_bad_index = j_bigint_from_i64(s, 99);
    j_root_push(s, &stress_bad_index);
    stress_float = j_value_float(1.5);
    j_root_push(s, &stress_float);
    stress_negzero = j_value_float(-0.0);
    j_root_push(s, &stress_negzero);
    /* 搂20 byte-sequence arguments, all built before stress is enabled:
     * parts = [[0,1,127,128,255], [], [7,8,9]]; plus invalid-input fixtures. */
    {
        JValue inner;
        stress_parts = j_array_new(s);
        j_array_push(s, stress_parts, stress_arr);
        j_array_push(s, stress_parts, j_array_new(s));
        inner = j_array_new(s);
        j_array_push(s, inner, j_bigint_from_i64(s, 7));
        j_array_push(s, inner, j_bigint_from_i64(s, 8));
        j_array_push(s, inner, j_bigint_from_i64(s, 9));
        j_array_push(s, stress_parts, inner);
        j_root_push(s, &stress_parts);
        stress_bad_parts_tag = j_array_new(s);
        j_array_push(s, stress_bad_parts_tag,
                     mk_byte_array(s, stress_raw, 2u));
        j_array_push(s, stress_bad_parts_tag, j_bigint_from_i64(s, 99));
        j_root_push(s, &stress_bad_parts_tag);
        stress_bad_parts_elem = j_array_new(s);
        j_array_push(s, stress_bad_parts_elem, stress_bad);
        j_root_push(s, &stress_bad_parts_elem);
        stress_bad_elem = j_array_new(s);
        j_array_push(s, stress_bad_elem, j_bigint_from_i64(s, 65));
        j_array_push(s, stress_bad_elem, stress_bool);
        j_root_push(s, &stress_bad_elem);
    }
    /* All ten appended bindings must exist before stress turns on (their
     * first lookup allocates the name string + handle). */
    for (bi = 0; bi < 10u; ++bi) {
        (void)bind_name(s, k_builtin_names[16u + bi]);
    }
    j_gc_set_stress(s, true);
    out = j_value_null();
    rc = j_vm_run(s, main_fn, NULL, 0, &out);
    CHECK(rc == JR_OK);
    CHECK(cout.len == 11 && memcmp(cout.data, "stress-data", 11) == 0);

    /* Every builtin happy path under stress (direct C bridge). */
    a[0] = mk_str(s, fpath);
    a[1] = mk_str(s, "stress-data2");
    CHECK(call_b(s, "fs.write_text", a, 2, &out) == JR_OK);
    CHECK(call_b(s, "fs.read_text", a, 1, &out) == JR_OK);
    expect_string(s, out, "stress-data2");
    CHECK(call_b(s, "fs.exists", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b);
    CHECK(call_b(s, "fs.is_dir", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && !out.as.b);
    a[0] = mk_str(s, dpath);
    CHECK(call_b(s, "fs.list_dir", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 1);
    a[0] = mk_str(s, "str");
    CHECK(call_b(s, "stdout.write", a, 1, &out) == JR_OK);
    CHECK(call_b(s, "stdout.flush", NULL, 0, &out) == JR_OK);
    CHECK(call_b(s, "stderr.write", a, 1, &out) == JR_OK);
    CHECK(call_b(s, "stderr.flush", NULL, 0, &out) == JR_OK);
    CHECK(call_b(s, "proc.args", NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 5);
    a[0] = mk_str(s, "JADEER_RNJ_STRESS_ENV");
    CHECK(call_b(s, "proc.env", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(call_b(s, "time.monotonic_ms", NULL, 0, &out) == JR_OK);
    /* NF: i64-range int results are the JV_INT immediate. */
    CHECK(out.tag == JV_INT);
    CHECK(call_b(s, "time.unix_ms", NULL, 0, &out) == JR_OK);
    /* NF: i64-range int results are the JV_INT immediate. */
    CHECK(out.tag == JV_INT);
    /* Appended raw-byte FS builtins under stress.  read_bytes allocates the
     * result Array and one BigInt per byte while every allocation triggers a
     * collection: the growing array must stay rooted. */
    a[0] = mk_str(s, fpath);
    a[1] = stress_arr;
    out = j_value_null();
    CHECK(call_b(s, "fs.write_bytes", a, 2, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    out = j_value_null();
    CHECK(call_b(s, "fs.read_bytes", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 5u);
    for (bi = 0; bi < 5u; ++bi) {
        JValue el = j_array_get(s, out, bi);
        int64_t value = -1;
    /* NF: i64-range int results are the JV_INT immediate. */
        CHECK(el.tag == JV_INT);
        CHECK(j_bigint_to_i64(s, el, &value) == JR_OK);
        CHECK(value == (int64_t)stress_raw[bi]);
    }
    expect_file_raw(fpath, stress_raw, 5u);
    /* Failure path under stress: the whole array is validated before any
     * write, so the range throwable allocation cannot alter the file. */
    a[0] = mk_str(s, fpath);
    a[1] = stress_bad;
    out = j_value_null();
    CHECK(call_b(s, "fs.write_bytes", a, 2, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostRange", "fs.write_bytes: range");
    expect_file_raw(fpath, stress_raw, 5u);
    a[0] = mk_str(s, missing);
    out = j_value_null();
    CHECK(call_b(s, "fs.read_bytes", a, 1, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostNotFound",
                  "fs.read_bytes: not-found");

    /* Appended pure string/format builtins: happy paths under stress.  Every
     * allocation (the len BigInt, the at/from_int/from_bool result JString)
     * triggers a collection. */
    a[0] = stress_text;
    out = j_value_null();
    CHECK(call_b(s, "str.len", a, 1, &out) == JR_OK);
    expect_int(s, out, 4);
    a[0] = stress_text;
    a[1] = stress_idx;
    out = j_value_null();
    CHECK(call_b(s, "str.at", a, 2, &out) == JR_OK);
    expect_string_n(s, out, TS_EMOJI, 4);
    a[0] = stress_text;
    a[1] = stress_prefix;
    out = j_value_null();
    CHECK(call_b(s, "str.starts_with", a, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    a[0] = stress_text;
    a[1] = stress_suffix;
    out = j_value_null();
    CHECK(call_b(s, "str.ends_with", a, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    a[0] = stress_bigint;
    out = j_value_null();
    CHECK(call_b(s, "str.from_int", a, 1, &out) == JR_OK);
    expect_string(s, out, "123456789012345678901234567890");
    a[0] = stress_bool;
    out = j_value_null();
    CHECK(call_b(s, "str.from_bool", a, 1, &out) == JR_OK);
    expect_string(s, out, "true");
    /* Failure path under stress: HostRange throwable + message allocation. */
    a[0] = stress_text;
    a[1] = stress_bad_index;
    out = j_value_null();
    CHECK(call_b(s, "str.at", a, 2, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostRange", "str.at: range");
    /* Tag path under stress stays on the internal channel, out untouched. */
    a[0] = stress_bool;
    out = j_value_bool(true);
    CHECK(call_b(s, "str.len", a, 1, &out) == JR_ERR_BAD_TAG);
    CHECK(out.tag == JV_BOOL && out.as.b == true);

    /* Appended 搂19 builtins under stress: str.utf8_bytes grows a fresh
     * Array[int] one BigInt per byte (every allocation triggers a full
     * collection, so the array must stay rooted); num.float_bits builds its
     * fixed 8-element Array[int] the same way. */
    a[0] = stress_text;
    out = j_value_null();
    CHECK(call_b(s, "str.utf8_bytes", a, 1, &out) == JR_OK);
    {
        static const unsigned char stress_utf8[9] = {
            0x61u, 0xE4u, 0xB8u, 0xADu, 0xF0u, 0x9Fu, 0x98u, 0x80u, 0x62u
        };
        expect_byte_array(s, out, stress_utf8, 9u);
    }
    a[0] = stress_float; /* 1.5 -> 00 00 00 00 00 00 F8 3F */
    out = j_value_null();
    CHECK(call_b(s, "num.float_bits", a, 1, &out) == JR_OK);
    {
        static const unsigned char stress_bits[8] = {
            0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0xF8u, 0x3Fu
        };
        expect_byte_array(s, out, stress_bits, 8u);
    }
    a[0] = stress_negzero; /* -0.0 -> 00 .. 00 80 */
    out = j_value_null();
    CHECK(call_b(s, "num.float_bits", a, 1, &out) == JR_OK);
    {
        static const unsigned char stress_nz[8] = {
            0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x80u
        };
        expect_byte_array(s, out, stress_nz, 8u);
    }
    /* Internal error channels under stress: non-String / non-Float args. */
    a[0] = stress_bool;
    out = j_value_bool(true);
    CHECK(call_b(s, "str.utf8_bytes", a, 1, &out) == JR_ERR_BAD_TAG);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    a[0] = stress_text;
    out = j_value_bool(true);
    CHECK(call_b(s, "num.float_bits", a, 1, &out) == JR_ERR_BAD_TAG);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    a[0] = stress_text;
    out = j_value_bool(true);
    CHECK(call_b(s, "num.float_bits", a, 0u, &out) == JR_ERR_ARITY);
    CHECK(out.tag == JV_BOOL && out.as.b == true);

    /* Appended 搂20 builtins under stress: bytes.concat grows a fresh
     * Array[int] one BigInt per flattened byte (every allocation triggers a
     * full collection, so the growing result must stay rooted); its two-pass
     * validation runs before any allocation.  bytes.fnv1a64 scans read-only
     * and allocates exactly one unsigned BigInt result. */
    a[0] = stress_parts;
    out = j_value_null();
    CHECK(call_b(s, "bytes.concat", a, 1, &out) == JR_OK);
    {
        static const unsigned char stress_cat[8] = {
            0x00u, 0x01u, 0x7Fu, 0x80u, 0xFFu, 0x07u, 0x08u, 0x09u
        };
        JValue first = out;
        size_t first_mark = j_root_mark(s);
        /* Under gc_stress the next call runs a full collection on every
         * allocation.  `first` is only a C local here, so root it: otherwise
         * it can be collected and its address reused by the fresh second
         * result, making the "fresh array" pointer check flaky (t5 F-2). */
        j_root_push(s, &first);
        expect_byte_array(s, out, stress_cat, 8u);
        out = j_value_null();
        CHECK(call_b(s, "bytes.concat", a, 1, &out) == JR_OK);
        CHECK(out.tag == JV_ARRAY && out.as.ptr != first.as.ptr);
        expect_byte_array(s, out, stress_cat, 8u);
        j_root_restore(s, first_mark);
    }
    a[0] = j_array_new(s); /* empty parts -> fresh empty array */
    out = j_value_null();
    CHECK(call_b(s, "bytes.concat", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0u);
    a[0] = stress_arr;
    out = j_value_null();
    CHECK(call_b(s, "bytes.fnv1a64", a, 1, &out) == JR_OK);
    expect_bigint_u64(s, out, UINT64_C(11942651007565006006));
    a[0] = j_array_new(s); /* empty array -> offset basis */
    out = j_value_null();
    CHECK(call_b(s, "bytes.fnv1a64", a, 1, &out) == JR_OK);
    expect_bigint_u64(s, out, UINT64_C(14695981039346656037));
    /* Exception bridge allocations under stress (class/message/throwable). */
    a[0] = stress_bad_parts_tag;
    out = j_value_null();
    CHECK(call_b(s, "bytes.concat", a, 1, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostBadArg",
                  "bytes.concat: bad-arg");
    a[0] = stress_bad_parts_elem;
    out = j_value_null();
    CHECK(call_b(s, "bytes.concat", a, 1, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostRange",
                  "bytes.concat: range");
    a[0] = stress_bad_elem;
    out = j_value_null();
    CHECK(call_b(s, "bytes.concat", a, 1, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostBadArg",
                  "bytes.concat: bad-arg");
    a[0] = stress_bad_elem;
    out = j_value_null();
    CHECK(call_b(s, "bytes.fnv1a64", a, 1, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostBadArg",
                  "bytes.fnv1a64: bad-arg");
    a[0] = stress_bad;
    out = j_value_null();
    CHECK(call_b(s, "bytes.fnv1a64", a, 1, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostRange", "bytes.fnv1a64: range");
    /* Internal channels under stress: non-Array outer / arity, out untouched. */
    a[0] = stress_bool;
    out = j_value_bool(true);
    CHECK(call_b(s, "bytes.concat", a, 1, &out) == JR_ERR_BAD_TAG);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    a[0] = stress_bool;
    out = j_value_bool(true);
    CHECK(call_b(s, "bytes.fnv1a64", a, 1, &out) == JR_ERR_BAD_TAG);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    a[0] = stress_parts;
    out = j_value_bool(true);
    CHECK(call_b(s, "bytes.concat", a, 0u, &out) == JR_ERR_ARITY);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    out = j_value_bool(true);
    CHECK(call_b(s, "bytes.fnv1a64", a, 0u, &out) == JR_ERR_ARITY);
    CHECK(out.tag == JV_BOOL && out.as.b == true);

    /* failure paths under stress: throwable/message allocation + class
     * registry identity stay intact. */
    a[0] = mk_str(s, missing);
    out = j_value_null();
    CHECK(call_b(s, "fs.read_text", a, 1, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostNotFound",
                  "fs.read_text: not-found");
    a[0] = mk_str(s, "A=B");
    out = j_value_null();
    CHECK(call_b(s, "proc.env", a, 1, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostBadArg", "proc.env: bad-arg");
    a[0] = j_value_float(0.5);
    out = j_value_bool(true);
    CHECK(call_b(s, "fs.read_text", a, 1, &out) == JR_ERR_BAD_TAG);
    CHECK(out.tag == JV_BOOL && out.as.b);
    cout.ret = JR_ERR_STEP_LIMIT;
    a[0] = mk_str(s, "x");
    out = j_value_null();
    CHECK(call_b(s, "stdout.write", a, 1, &out) == JR_ERR_THROWN);
    expect_thrown(s, JR_ERR_THROWN, out, "HostIO", "stdout.write: io");
    cout.ret = JR_OK;

    /* saving under stress is zero-GC-allocation and byte-identical */
    CHECK(j_bc_save(s, mod, &bytes_stress, &stress_len) == JR_OK);
    CHECK(stress_len == plain_len && memcmp(bytes_stress, bytes_plain, plain_len) == 0);
    CHECK(t_rd32((const unsigned char*)bytes_stress + 8) == 3u);

    j_root_restore(s, rmark);
    j_gc_set_stress(s, false);
    j_bc_free(bytes_plain);
    j_bc_free(bytes_stress);
    j_io_set_stdout_sink(s, NULL, NULL);
    j_io_set_stderr_sink(s, NULL, NULL);
    remove(fpath);
    remove(spath);
    remove(cpath);
    os_rmdir(dpath);
    j_rt_free(s);
    printf("RN-J-GC1 stress (all 38 builtins + save): OK\n");
}

static void test_gc_roots_and_lazy_classes(void) {
    JState* s = new_core_state();
    size_t base;
    size_t after_throw;
    JValue h_read;
    JValue cls_nf;
    JValue thr;
    JValue args[1];
    JValue o;
    int i;

    base = j_gc_object_count(s); /* CORE configuration itself allocates no GC */
    CHECK(base == 0u);

    /* ---- GC4: lazy class creation, exactly once per class ---- */
    /* throw first: the path string (+1), the fs.read_text binding handle
     * (+2: name string, JFunction), HostError (+2), HostNotFound (+2),
     * message (+1), throwable (+1) */
    args[0] = mk_str(s, "jadeer_rnj_missing_for_gc");
    o = j_value_null();
    CHECK(call_b(s, "fs.read_text", args, 1, &o) == JR_ERR_THROWN);
    after_throw = j_gc_object_count(s);
    CHECK(after_throw == base + 9u);
    cls_nf = j_throwable_class(s, o);
    thr = o;
    j_root_push(s, &thr); /* keep the first throwable across collections */

    /* repeated failure adds only message + throwable, never a class */
    {
        size_t before = j_gc_object_count(s);
        o = j_value_null();
        CHECK(call_b(s, "fs.read_text", args, 1, &o) == JR_ERR_THROWN);
        CHECK(j_gc_object_count(s) == before + 2u);
        CHECK(j_throwable_class(s, o).as.ptr == cls_nf.as.ptr);
    }
    /* bind after throw returns the SAME class object */
    CHECK(j_host_bind_class(s, "HostNotFound", 12).as.ptr == cls_nf.as.ptr);

    /* a fresh state that binds first then throws reaches the same count */
    {
        JState* t = new_core_state();
        JValue c;
        JValue a[1];
        JValue oo;
        c = j_host_bind_class(t, "HostNotFound", 12);
        CHECK(c.tag == JV_OBJECT);
        CHECK(j_gc_object_count(t) == 4u); /* HostError + HostNotFound */
        a[0] = mk_str(t, "jadeer_rnj_missing_for_gc");
        oo = j_value_null();
        CHECK(call_b(t, "fs.read_text", a, 1, &oo) == JR_ERR_THROWN);
        CHECK(j_gc_object_count(t) == 9u);
        CHECK(j_throwable_class(t, oo).as.ptr == c.as.ptr);
        j_rt_free(t);
    }

    /* create all remaining Host classes */
    for (i = 0; i < 9; ++i) {
        JValue c = j_host_bind_class(s, k_class_names[i],
                                     strlen(k_class_names[i]));
        CHECK(c.tag == JV_OBJECT);
    }
    /* base chain: every non-base class is a kind of HostError */
    {
        JValue base_cls = j_host_bind_class(s, "HostError", 9);
        for (i = 1; i < 9; ++i) {
            JValue c = j_host_bind_class(s, k_class_names[i],
                                         strlen(k_class_names[i]));
            CHECK(j_class_is_kind(s, c, base_cls));
            CHECK(c.as.ptr != base_cls.as.ptr);
        }
    }
    /* bind all builtins too */
    for (i = 0; i < 16; ++i) {
        CHECK(bind_name(s, k_builtin_names[i]).tag == JV_FUNCTION);
    }
    h_read = bind_name(s, "fs.read_text");

    /* ---- GC2: registry is a root; program garbage is collected ---- */
    {
        size_t steady;
        JValue* junk = (JValue*)malloc(64u * sizeof(JValue));
        size_t k;
        /* Drop earlier unrooted temporaries (path/result strings) first so
         * the steady count is exactly what the registry keeps alive. */
        j_gc_collect(s);
        steady = j_gc_object_count(s);
        CHECK(junk != NULL);
        for (k = 0; k < 64u; ++k) {
            junk[k] = j_array_new(s);
        }
        (void)junk;
        CHECK(j_gc_object_count(s) == steady + 64u);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == steady);
        free(junk);
        CHECK(h_read.as.ptr == bind_name(s, "fs.read_text").as.ptr);
        CHECK(cls_nf.as.ptr == j_host_bind_class(s, "HostNotFound", 12).as.ptr);
        CHECK(j_value_is_throwable(thr));
        CHECK(j_throwable_class(s, thr).as.ptr == cls_nf.as.ptr);
    }

    /* ---- GC3: churn >= 5000 (bind -> call -> catch -> save) ---- */
    {
        JState* states[2];
        JValue mod;
        JValue fn;
        uint32_t code[6];
        JValue k[2];
        char spath[256];
        int round;
        states[0] = new_core_state();
        states[1] = new_core_state();
        rnj_path(spath, sizeof spath, ".churn");
        mod = new_module(states[0], "rnj_churn");
        k[0] = bind_name(states[0], "fs.read_text");
        k[1] = mk_str(states[0], spath);
        code[0] = U(JO_LOAD_NULL, 0);
        code[1] = U(JO_RET, 0);
        fn = mk_fn(states[0], "main", 0, 0, k, 2, code, 2);
        reg_fn(states[0], mod, fn);
        /* Keep the saved module rooted in states[0]'s root stack: it must
         * survive the churn collections of that state. */
        j_root_push(states[0], &mod);
        j_root_push(states[0], &fn);
        for (round = 0; round < 5000; ++round) {
            JState* w = states[round & 1];
            JValue a[1];
            JValue caught;
            JValue h;
            JValue m = j_value_null();
            char* bytes = NULL;
            size_t blen = 0;
            h = bind_name(w, "fs.read_text");
            a[0] = mk_str(w, "jadeer_rnj_churn_missing");
            caught = j_value_null();
            CHECK(j_function_call(w, h, a, 1, &caught) == JR_ERR_THROWN);
            CHECK(j_value_is_throwable(caught));
            CHECK(j_bc_save(states[0], mod, &bytes, &blen) == JR_OK);
            CHECK(blen > 32u &&
                  t_rd32((const unsigned char*)bytes + 8) == 3u);
            j_bc_free(bytes);
            if ((round % 100) == 0) {
                CHECK(j_bc_load(w, (const char*)0, 0, &m) ==
                      JR_ERR_BAD_VERSION);
            }
            if ((round % 1000) == 999) {
                /* alternate JState teardown/recreation */
                j_rt_free(states[round & 1]);
                states[round & 1] = new_core_state();
            }
        }
        j_rt_free(states[0]);
        j_rt_free(states[1]);
    }

    j_rt_free(s);
    printf("RN-J-GC2/GC3/GC4 roots, churn, lazy classes: OK\n");
}

static void test_gc_resources(void) {
    JState* s = new_core_state();
    char dpath[256];
    char cpath[512];
    JValue a[2];
    JValue o;
    int i;

    /* >= 1000-entry directory list_dir */
    rnj_path(dpath, sizeof dpath, "_bigd");
    os_mkdir(dpath);
    for (i = 0; i < 1000; ++i) {
        snprintf(cpath, sizeof cpath, "%s%c%06d.txt", dpath,
#if defined(_WIN32)
                 '\\'
#else
                 '/'
#endif
                 , i);
        file_write_raw(cpath, "", 0);
    }
    a[0] = mk_str(s, dpath);
    o = j_value_null();
    CHECK(call_b(s, "fs.list_dir", a, 1, &o) == JR_OK);
    CHECK(o.tag == JV_ARRAY && j_array_len(s, o) == 1000u);
    {
        size_t k;
        for (k = 0; k < j_array_len(s, o); ++k) {
            JValue it = j_array_get(s, o, k);
            CHECK(it.tag == JV_STRING);
            CHECK(j_string_len(s, it) == 10u);
        }
    }
    for (i = 0; i < 1000; ++i) {
        snprintf(cpath, sizeof cpath, "%s%c%06d.txt", dpath,
#if defined(_WIN32)
                 '\\'
#else
                 '/'
#endif
                 , i);
        remove(cpath);
    }
    os_rmdir(dpath);

    /* deep bytecode frames: bc.save_file from a nested frame saves the home
     * module of the innermost frame (same module here). */
    {
        JValue mod = new_module(s, "rnj_deep");
        JValue k_inner[2];
        JValue k_outer[2];
        JValue k_top[2];
        uint32_t inner_code[6];
        uint32_t outer_code[3];
        uint32_t top_code[3];
        JValue fn_inner, fn_outer, fn_top, res;
        char spath[256];
        rnj_path(spath, sizeof spath, ".deep");
        k_inner[0] = bind_name(s, "bc.save_file");
        k_inner[1] = mk_str(s, spath);
        inner_code[0] = U(JO_LOAD_CONST, 0);
        inner_code[1] = U(JO_LOAD_CONST, 1);
        inner_code[2] = U(JO_CALL, 1);
        inner_code[3] = U(JO_POP, 0);
        inner_code[4] = U(JO_LOAD_NULL, 0);
        inner_code[5] = U(JO_RET, 0);
        fn_inner = mk_fn(s, "inner", 0, 0, k_inner, 2, inner_code, 6);
        reg_fn(s, mod, fn_inner);
        /* outer: LOAD_CONST inner; CALL 0; RET */
        k_outer[0] = fn_inner;
        k_outer[1] = j_value_null();
        outer_code[0] = U(JO_LOAD_CONST, 0);
        outer_code[1] = U(JO_CALL, 0);
        outer_code[2] = U(JO_RET, 0);
        fn_outer = mk_fn(s, "outer", 0, 0, k_outer, 2, outer_code, 3);
        reg_fn(s, mod, fn_outer);
        /* top: LOAD_CONST outer; CALL 0; RET */
        k_top[0] = fn_outer;
        k_top[1] = j_value_null();
        top_code[0] = U(JO_LOAD_CONST, 0);
        top_code[1] = U(JO_CALL, 0);
        top_code[2] = U(JO_RET, 0);
        fn_top = mk_fn(s, "top", 0, 0, k_top, 2, top_code, 3);
        reg_fn(s, mod, fn_top);
        res = j_value_null();
        CHECK(j_vm_run(s, fn_top, NULL, 0, &res) == JR_OK);
        CHECK(file_exists(spath));
        {
            size_t n = 0;
            char* bytes = file_read_raw(spath, &n);
            CHECK(n > 32u && memcmp(bytes, "JADEERBC", 8) == 0);
            CHECK(t_rd32((const unsigned char*)bytes + 8) == 3u);
            free(bytes);
        }
        remove(spath);
    }

    j_rt_free(s);
    printf("RN-J-GC5 resource boundaries: OK\n");
}

/* ======================================================================== */
/* Abort-class cases (child processes)                                       */
/* ======================================================================== */

static bool self_aborts(const char* argv0, const char* mode) {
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

static bool self_succeeds(const char* argv0, const char* mode) {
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

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    if (strcmp(mode, "set-twice") == 0) {
        j_host_builtins_set(s, J_HOST_SET_CORE);
        j_host_builtins_set(s, J_HOST_SET_CORE);
    } else if (strcmp(mode, "set-none-twice") == 0) {
        j_host_builtins_set(s, J_HOST_SET_NONE);
        j_host_builtins_set(s, J_HOST_SET_NONE);
    } else if (strcmp(mode, "set-bad-enum") == 0) {
        j_host_builtins_set(s, (JHostBuiltinSet)7);
    } else if (strcmp(mode, "set-null-state") == 0) {
        j_host_builtins_set(NULL, J_HOST_SET_CORE);
    } else if (strcmp(mode, "set-in-run") == 0) {
        s->vm.running = true;
        j_host_builtins_set(s, J_HOST_SET_CORE);
    } else if (strcmp(mode, "set-in-frame") == 0) {
        s->vm.frame_len = 1;
        j_host_builtins_set(s, J_HOST_SET_CORE);
    } else if (strcmp(mode, "bind-null-state") == 0) {
        (void)j_host_builtin(NULL, "fs.read_text", 12);
    } else if (strcmp(mode, "proc-args-empty-ok") == 0) {
        /* argv was never registered in this child: proc.args -> empty array */
        JValue h;
        JValue out;
        j_host_builtins_set(s, J_HOST_SET_CORE);
        h = j_host_builtin(s, "proc.args", 9);
        CHECK(h.tag == JV_FUNCTION);
        out = j_value_bool(true);
        CHECK(j_function_call(s, h, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_ARRAY);
        CHECK(j_array_len(s, out) == 0);
        j_rt_free(s);
        exit(0);
    }
    /* Reaching here means the aborting call did not abort. */
    j_rt_free(s);
    exit(0);
}

static void test_abort_cases(const char* argv0) {
    static const char* const modes[] = {
        "set-twice", "set-none-twice", "set-bad-enum", "set-null-state",
        "set-in-run", "set-in-frame", "bind-null-state"
    };
    size_t i;
    for (i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
        if (!self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for mode '%s'\n", modes[i]);
            CHECK(false);
        }
    }
    CHECK(self_succeeds(argv0, "proc-args-empty-ok"));
    printf("RN-J-N-01/P-01 abort cases: OK\n");
}

/* ======================================================================== */
/* main                                                                      */
/* ======================================================================== */

/* ---- Batch 1 (t4): conv.* / num.abs|min|max / print.render / assert.fail -- */

static void expect_render(JState* s, JValue v, const char* want) {
    JValue h = bind_name(s, "print.render");
    JValue out = j_value_null();
    JResult rc = j_function_call(s, h, &v, 1, &out);
    CHECK(rc == JR_OK);
    expect_string(s, out, want);
}

static void test_batch1_builtins(void) {
    JState* s = new_core_state();
    JValue a[3];
    JValue out = j_value_null();
    JResult rc;

    /* ---- conv.int ---- */
    a[0] = j_bigint_from_i64(s, 42);
    CHECK(call_b(s, "conv.int", a, 1, &out) == JR_OK);
    expect_int(s, out, 42);
    a[0] = j_value_bool(true);
    CHECK(call_b(s, "conv.int", a, 1, &out) == JR_OK);
    expect_int(s, out, 1);
    a[0] = j_value_bool(false);
    CHECK(call_b(s, "conv.int", a, 1, &out) == JR_OK);
    expect_int(s, out, 0);
    a[0] = j_value_float(2.9);
    CHECK(call_b(s, "conv.int", a, 1, &out) == JR_OK);
    expect_int(s, out, 2);
    a[0] = j_value_float(-2.9);
    CHECK(call_b(s, "conv.int", a, 1, &out) == JR_OK);
    expect_int(s, out, -2);
    a[0] = mk_str(s, "  +007 ");
    CHECK(call_b(s, "conv.int", a, 1, &out) == JR_OK);
    expect_int(s, out, 7);
    a[0] = mk_str(s, "-123456789012345678901234567890");
    CHECK(call_b(s, "conv.int", a, 1, &out) == JR_OK);
    {
        JValue back = j_value_null();
        rc = call_b(s, "conv.string", &out, 1, &back);
        CHECK(rc == JR_OK);
        expect_string(s, back, "-123456789012345678901234567890");
    }

    /* ---- conv.float (int/bool/float/String) ---- */
    a[0] = j_bigint_from_i64(s, 3);
    CHECK(call_b(s, "conv.float", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT && out.as.f == 3.0);
    a[0] = j_value_bool(true);
    CHECK(call_b(s, "conv.float", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT && out.as.f == 1.0);
    a[0] = mk_str(s, "1.5");
    CHECK(call_b(s, "conv.float", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT && out.as.f == 1.5);
    a[0] = mk_str(s, "  -2.5E-2  ");
    CHECK(call_b(s, "conv.float", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT && out.as.f == -0.025);
    a[0] = mk_str(s, "+Infinity");
    CHECK(call_b(s, "conv.float", a, 1, &out) == JR_OK);
    expect_render(s, out, "inf");
    a[0] = mk_str(s, "-nan");
    CHECK(call_b(s, "conv.float", a, 1, &out) == JR_OK);
    expect_render(s, out, "NaN");
    a[0] = mk_str(s, "1e-400");
    CHECK(call_b(s, "conv.float", a, 1, &out) == JR_OK);
    expect_render(s, out, "0.0");
    a[0] = mk_str(s, "-1e-400");
    CHECK(call_b(s, "conv.float", a, 1, &out) == JR_OK);
    expect_render(s, out, "-0.0");
    a[0] = mk_str(s, "1e999");
    CHECK(call_b(s, "conv.float", a, 1, &out) == JR_OK);
    expect_render(s, out, "inf");
    /* int(Inf) and int(NaN) are HostBadArg conv.int. */
    {
        JValue inf = j_value_null();
        a[0] = mk_str(s, "1e999");
        CHECK(call_b(s, "conv.float", a, 1, &inf) == JR_OK);
        rc = call_b(s, "conv.int", &inf, 1, &out);
        expect_thrown(s, rc, out, "HostBadArg", "conv.int: bad-arg");
        a[0] = mk_str(s, "nan");
        CHECK(call_b(s, "conv.float", a, 1, &inf) == JR_OK);
        rc = call_b(s, "conv.int", &inf, 1, &out);
        expect_thrown(s, rc, out, "HostBadArg", "conv.int: bad-arg");
    }
    a[0] = mk_str(s, "abc");
    rc = call_b(s, "conv.int", a, 1, &out);
    expect_thrown(s, rc, out, "HostBadArg", "conv.int: bad-arg");
    a[0] = mk_str(s, "1.5");
    rc = call_b(s, "conv.int", a, 1, &out);
    expect_thrown(s, rc, out, "HostBadArg", "conv.int: bad-arg");
    a[0] = mk_str(s, "1e");
    rc = call_b(s, "conv.float", a, 1, &out);
    expect_thrown(s, rc, out, "HostBadArg", "conv.float: bad-arg");
    a[0] = mk_str(s, "0x1p3");
    rc = call_b(s, "conv.float", a, 1, &out);
    expect_thrown(s, rc, out, "HostBadArg", "conv.float: bad-arg");

    /* ---- conv.bool / conv.string ---- */
    a[0] = mk_str(s, "");
    CHECK(call_b(s, "conv.bool", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    a[0] = mk_str(s, "x");
    CHECK(call_b(s, "conv.bool", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    a[0] = j_value_float(-0.0);
    CHECK(call_b(s, "conv.bool", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    a[0] = j_bigint_from_i64(s, 0);
    CHECK(call_b(s, "conv.bool", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    a[0] = j_bigint_from_i64(s, 7);
    CHECK(call_b(s, "conv.bool", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    a[0] = j_value_bool(true);
    CHECK(call_b(s, "conv.string", a, 1, &out) == JR_OK);
    expect_string(s, out, "true");
    a[0] = j_bigint_from_i64(s, -7);
    CHECK(call_b(s, "conv.string", a, 1, &out) == JR_OK);
    expect_string(s, out, "-7");

    /* ---- float text (Rust Debug) through print.render / conv.string ---- */
    {
        JValue f = j_value_null();
        a[0] = mk_str(s, "0.30000000000000004");
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "0.30000000000000004");
        CHECK(call_b(s, "conv.string", &f, 1, &out) == JR_OK);
        expect_string(s, out, "0.30000000000000004");
        a[0] = mk_str(s, "1e16");
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "1e16");
        a[0] = mk_str(s, "4.9e-324");
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "5e-324");
        a[0] = mk_str(s, "1.7976931348623157e308");
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "1.7976931348623157e308");
        a[0] = mk_str(s, "-1e999");
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "-inf");

        /* Exhaustive-shortest edge cases (t8 F-1 / t17): exact decimal ties
         * pick the LARGER magnitude (Rust f64 Debug rule), and binade-bottom
         * values (asymmetric interval) must not fall back to 17 digits. */
        a[0] = mk_str(s, "110000000000000.12");
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "110000000000000.13");
        CHECK(call_b(s, "conv.string", &f, 1, &out) == JR_OK);
        expect_string(s, out, "110000000000000.13");
        a[0] = mk_str(s, "100000000000000.62");
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "100000000000000.63");
        a[0] = mk_str(s, "99999999999999.12");
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "99999999999999.13");
        a[0] = mk_str(s, "-110000000000000.125");
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "-110000000000000.13");
        a[0] = mk_str(s, "2.9802322387695312e-8"); /* 2^-25 */
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "2.9802322387695313e-8");
        a[0] = mk_str(s, "5.9604644775390625e-8"); /* 2^-24 */
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "5.960464477539063e-8");
        a[0] = mk_str(s, "6.142758149716505e-238"); /* 2^-788, binade bottom */
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "6.142758149716505e-238");
        a[0] = mk_str(s, "7.120236347223045e-307");
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "7.120236347223045e-307");
        a[0] = mk_str(s, "4.9406564584124654e-324"); /* min subnormal */
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "5e-324");
        a[0] = mk_str(s, "1.7976931348623157e308"); /* max finite */
        CHECK(call_b(s, "conv.float", a, 1, &f) == JR_OK);
        expect_render(s, f, "1.7976931348623157e308");
    }

    /* ---- num.abs / num.min / num.max ---- */
    a[0] = j_bigint_from_i64(s, -5);
    CHECK(call_b(s, "num.abs", a, 1, &out) == JR_OK);
    expect_int(s, out, 5);
    a[0] = j_value_float(-0.0);
    CHECK(call_b(s, "num.abs", a, 1, &out) == JR_OK);
    expect_render(s, out, "0.0");
    a[0] = j_value_float(-2.5);
    CHECK(call_b(s, "num.abs", a, 1, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT && out.as.f == 2.5);
    a[0] = j_bigint_from_i64(s, 3);
    a[1] = j_bigint_from_i64(s, 1);
    a[2] = j_bigint_from_i64(s, 2);
    CHECK(call_b(s, "num.min", a, 3, &out) == JR_OK);
    expect_int(s, out, 1);
    CHECK(call_b(s, "num.max", a, 3, &out) == JR_OK);
    expect_int(s, out, 3);
    {
        JValue nan = j_value_null();
        JValue one = j_value_float(1.0);
        JValue zero = j_value_float(0.0);
        a[0] = mk_str(s, "nan");
        CHECK(call_b(s, "conv.float", a, 1, &nan) == JR_OK);
        a[0] = one;
        a[1] = nan;
        a[2] = zero;
        CHECK(call_b(s, "num.min", a, 3, &out) == JR_OK);
        expect_render(s, out, "0.0");
        a[0] = nan;
        a[1] = one;
        CHECK(call_b(s, "num.min", a, 2, &out) == JR_OK);
        expect_render(s, out, "NaN");
        a[0] = one;
        a[1] = nan;
        CHECK(call_b(s, "num.min", a, 2, &out) == JR_OK);
        expect_render(s, out, "1.0");
        /* equal values keep the first argument: min(-0.0, 0.0) == -0.0 */
        a[0] = j_value_float(-0.0);
        a[1] = j_value_float(0.0);
        CHECK(call_b(s, "num.min", a, 2, &out) == JR_OK);
        expect_render(s, out, "-0.0");
        CHECK(call_b(s, "num.max", a, 2, &out) == JR_OK);
        expect_render(s, out, "-0.0");
    }

    /* ---- print.render: values, containers, escaping, insertion order ---- */
    expect_render(s, j_value_null(), "null");
    expect_render(s, j_value_bool(true), "true");
    expect_render(s, mk_str(s, "top"), "top");
    {
        JValue arr = j_array_new(s);
        JValue d = j_dict_new(s);
        JValue st = j_set_new(s);
        JValue tup;
        JValue titem;
        bool ins = false;
        j_array_push(s, arr, j_bigint_from_i64(s, 1));
        j_array_push(s, arr, j_bigint_from_i64(s, 2));
        j_array_push(s, arr, j_bigint_from_i64(s, 3));
        expect_render(s, arr, "[1, 2, 3]");
        j_array_clear(s, arr);
        expect_render(s, arr, "[]");
        j_array_push(s, arr, mk_str(s, "a'b\nc"));
        expect_render(s, arr, "['a\\'b\\nc']");
        expect_render(s, d, "{}");
        CHECK(j_dict_put(s, d, mk_str(s, "a"), j_bigint_from_i64(s, 1), &ins) == JR_OK);
        CHECK(j_dict_put(s, d, mk_str(s, "b"), j_bigint_from_i64(s, 2), &ins) == JR_OK);
        expect_render(s, d, "{'a': 1, 'b': 2}");
        CHECK(j_dict_put(s, d, mk_str(s, "a"), j_bigint_from_i64(s, 9), &ins) == JR_OK);
        expect_render(s, d, "{'a': 9, 'b': 2}");
        expect_render(s, st, "set()");
        CHECK(j_set_add(s, st, j_bigint_from_i64(s, 3), &ins) == JR_OK);
        CHECK(j_set_add(s, st, j_bigint_from_i64(s, 1), &ins) == JR_OK);
        CHECK(j_set_add(s, st, j_bigint_from_i64(s, 3), &ins) == JR_OK);
        expect_render(s, st, "{3, 1}");
        titem = j_bigint_from_i64(s, 7);
        tup = j_tuple_new(s, &titem, 1);
        expect_render(s, tup, "(7,)");
        tup = j_tuple_new(s, &titem, 0);
        expect_render(s, tup, "()");
    }

    /* ---- assert.fail: always throws AssertionError with the given text ---- */
    a[0] = mk_str(s, "assertion failed: boom");
    rc = call_b(s, "assert.fail", a, 1, &out);
    expect_thrown(s, rc, out, "AssertionError", "assertion failed: boom");
    a[0] = mk_str(s, "assertion failed");
    rc = call_b(s, "assert.fail", a, 1, &out);
    expect_thrown(s, rc, out, "AssertionError", "assertion failed");

    /* wrong runtime tags / arity stay on the VM internal channel */
    a[0] = j_array_new(s);
    rc = call_b(s, "conv.int", a, 1, &out);
    CHECK(rc == JR_ERR_BAD_TAG);
    rc = call_b(s, "conv.int", a, 0, &out);
    CHECK(rc == JR_ERR_ARITY);
    rc = call_b(s, "num.min", a, 1, &out);
    CHECK(rc == JR_ERR_ARITY);

    j_rt_free(s);
    printf("RN-J batch1 builtins (conv/num/print.render/assert.fail): OK\n");
}

/* ======================================================================== */

int main(int argc, char** argv) {
    static const char* const args[5] = {"rnj-prog", "alpha", "", "zeta-\xC3\xA9",
                                        "delta"};
#if defined(_WIN32)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc >= 2) {
        abort_child_mode(argv[1]);
        return 0;
    }

    /* One process-global argv registration for this test process. */
    CHECK(j_process_set_args(5, args) == JR_OK);
    {
        const char* name = "JADEER_RNJ_UTF8_ENV";
        const char* value = "v\xC3\xA4lue";
#if defined(_WIN32)
        wchar_t wn[64];
        wchar_t wv[64];
        CHECK(MultiByteToWideChar(CP_UTF8, 0, name, -1, wn, 64) > 0);
        CHECK(MultiByteToWideChar(CP_UTF8, 0, value, -1, wv, 64) > 0);
        CHECK(SetEnvironmentVariableW(wn, wv) != 0);
#else
        CHECK(setenv(name, value, 1) == 0);
#endif
        (void)name;
        (void)value;
    }

    test_registry_table();
    test_fs_builtins();
    test_unicode_resource_fallback();
    test_fs_limits();
    test_fs_byte_builtins();
    test_str_builtins();
    test_stage2_byte_bit_builtins();
    test_stage3_byte_sequence_builtins();
    test_batch1_builtins();
    test_io_builtins();
    test_time_builtins();
    test_vm_all_builtins();
    test_exception_bridge();
    test_ref_positions();
    test_format_and_versions();
    test_save_mixed_closure();
    test_bc_save_file_errors();
    test_bootstrap_smoke();
    test_gc_stress_all_builtins();
    test_gc_roots_and_lazy_classes();
    test_gc_resources();
    test_abort_cases(argv[0]);

    printf("all RN-J host builtin tests passed (%d checks)\n", g_checks);
    return 0;
}
