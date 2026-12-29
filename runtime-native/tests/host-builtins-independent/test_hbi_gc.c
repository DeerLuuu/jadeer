/* Independent verification: RN-J registry/ABI layer, the frozen error ->
 * exception bridge, load-time binding, v2 format/roundtrip behavior, and
 * the GC/root/stress/churn matrix (contract
 * docs/JADEER_HOST_BUILTINS_CONTRACT.md sections 2/3/4/6/7/12, matrix rows
 * RN-J-P-01/03/04/05/06/10/11/12/13/14, RN-J-N-01..06, RN-J-N-09/10
 * in-process forms, RN-J-GC1..GC5).
 *
 * Judgment sources: the frozen contract, the public API and the contract-
 * mandated internal anchors (src/host_builtins.h: frozen core table,
 * frozen Host class names, exact u64 -> BigInt split).  Abort cases run in
 * child processes (this executable re-execs itself with --self-abort:*). */
#include "hbi_check.h"

#define TIMEOUT 120000u

/* ---- Shared in-process helpers -------------------------------------------- */

static JValue call1(JState* s, const char* builtin, JValue a, JResult* rc) {
    size_t mark = j_root_mark(s);
    JValue args[1];
    JValue out = j_value_float(12345.0); /* sentinel: must stay untouched */
    JValue fn;
    args[0] = a;
    /* caller root discipline (RN-A 4.3): the argument must survive any
     * stress collection triggered by the registry lookup itself */
    j_root_push(s, &args[0]);
    fn = hbi_builtin(s, builtin);
    *rc = j_function_call(s, fn, args, 1, &out);
    j_root_restore(s, mark);
    return out;
}

static JValue call0(JState* s, const char* builtin, JResult* rc) {
    JValue fn = hbi_builtin(s, builtin);
    JValue out = j_value_float(12345.0);
    *rc = j_function_call(s, fn, NULL, 0, &out);
    return out;
}

/* An Array[int] whose BigInt elements are exactly `want[0..n)`. */
static void expect_byte_array(JState* s, JValue arr,
                              const unsigned char* want, size_t n) {
    size_t i;
    CHECK_C(arr.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, arr) == n);
    for (i = 0; i < n; ++i) {
        JValue el = j_array_get(s, arr, i);
        int64_t v = -1;
        /* Byte elements are the JV_INT immediate normal form. */
        CHECK_C(el.tag == JV_INT);
        CHECK_C(j_bigint_to_i64(s, el, &v) == JR_OK);
        CHECK_C(v == (int64_t)want[i]);
    }
}

/* Array[int] of the supplied raw bytes (built before stress is enabled). */
static JValue hbi_byte_arr(JState* s, const unsigned char* data, size_t n) {
    JValue arr = j_array_new(s);
    size_t k;
    for (k = 0; k < n; ++k) {
        j_array_push(s, arr, j_bigint_from_i64(s, (int64_t)data[k]));
    }
    return arr;
}

/* Expect JR_ERR_THROWN with the frozen class/message bytes, cause null,
 * and exact-class + base-class matching. */
static void expect_thrown(JState* s, const char* builtin, JValue a,
                          const char* cls_name, const char* msg_bytes) {
    JResult rc;
    size_t mark;
    JValue out;
    JValue cls;
    JValue msg;
    JValue cause;
    JValue other;
    JValue herr;

    mark = j_root_mark(s);
    out = call1(s, builtin, a, &rc);
    j_root_push(s, &out); /* survive the Host class creations below */
    herr = j_host_bind_class(s, "HostError", 9);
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
    j_root_push(s, &msg); /* fresh JString: not rooted by the registry */
    CHECK_C(msg.tag == JV_STRING);
    CHECK_C(j_string_len(s, msg) == strlen(msg_bytes));
    CHECK_C(memcmp(j_string_data(s, msg), msg_bytes, strlen(msg_bytes)) == 0);
    cause = j_throwable_cause(s, out);
    CHECK_C(j_value_is_null(cause));
    /* matching: exact class, HostError base, and a non-matching class */
    CHECK_C(j_throwable_matches(s, out, cls));
    CHECK_C(j_throwable_matches(s, out, herr));
    other = (strcmp(cls_name, "HostIO") == 0)
                ? j_host_bind_class(s, "HostNotFound", 12)
                : j_host_bind_class(s, "HostIO", 6);
    CHECK_C(!j_throwable_matches(s, out, other));
    g_checks++;
    j_root_restore(s, mark);
}

/* ---- Sink capture (RN-J-P-11 / N-10) --------------------------------------- */

static char g_sink_buf[8192];
static size_t g_sink_len = 0;
static size_t g_sink_calls = 0;
static JResult g_sink_ret = JR_OK;

static JResult hbi_sink(void* ctx, const char* bytes, size_t len) {
    (void)ctx;
    if (g_sink_ret != JR_OK) {
        return g_sink_ret;
    }
    if (g_sink_len + len < sizeof g_sink_buf) {
        memcpy(g_sink_buf + g_sink_len, bytes, len);
        g_sink_len += len;
    }
    g_sink_calls++;
    return JR_OK;
}

static void sink_reset(void) {
    g_sink_len = 0;
    g_sink_calls = 0;
    g_sink_ret = JR_OK;
}

/* ---- Crafted payload builders (frozen RN-I-B record grammar) -------------- */

/* Minimal runnable payload: #0 "m" #1 "f" #2 fn(RET) #3 module. */
static void minimal_payload(HbiBuf* b) {
    static const unsigned char str_m[] = {0x01, 0x00, 0x00, 0x00, 'm'};
    static const unsigned char str_f[] = {0x01, 0x00, 0x00, 0x00, 'f'};
    unsigned char fn[29];
    unsigned char module[17];
    memset(fn, 0, sizeof fn);
    fn[0] = 1; fn[1] = 0; fn[2] = 0; fn[3] = 0;     /* name ref #1 */
    fn[17] = 1; fn[18] = 0; fn[19] = 0; fn[20] = 0; /* code_len = 1 */
    fn[21] = 0x00; fn[22] = 0x00; fn[23] = 0x00; fn[24] = 0x14; /* RET */
    fn[25] = 0; fn[26] = 0; fn[27] = 0; fn[28] = 0; /* ex_count = 0 */
    memset(module, 0, sizeof module);
    module[0] = 0x03;
    module[5] = 1; module[6] = 0; module[7] = 0; module[8] = 0;
    module[9] = 2; module[10] = 0; module[11] = 0; module[12] = 0;
    hbi_rec(b, 0x04, str_m, 5);
    hbi_rec(b, 0x04, str_f, 5);
    hbi_rec(b, 0x0A, fn, 29);
    hbi_rec(b, 0x09, module, 17);
}

/* Minimal payload + one STRING (#4) + one HOST_* record (#5, name_ref #4). */
static void host_payload(HbiBuf* b, unsigned char host_tag, const char* name) {
    unsigned char strrec[5 + 64];
    unsigned char host[4];
    uint32_t nlen = (uint32_t)strlen(name);
    minimal_payload(b);
    strrec[0] = (unsigned char)(nlen & 0xFFu);
    strrec[1] = (unsigned char)((nlen >> 8) & 0xFFu);
    strrec[2] = 0;
    strrec[3] = 0;
    memcpy(strrec + 4, name, nlen);
    hbi_rec(b, 0x04, strrec, 4u + nlen);
    host[0] = 4; /* name_ref = pool #4 */
    host[1] = 0;
    host[2] = 0;
    host[3] = 0;
    hbi_rec(b, host_tag, host, 4);
}

/* Minimal class/message assertions for an in-hand throwable (forward
 * declaration; definition below). */
static void expect_thrown_cls_msg(JState* s, JValue t, const char* cls_name,
                                  const char* msg_bytes);

/* ---- RN-J 2.3: frozen core table anchors ----------------------------------- */

static void test_core_table_anchors(void) {
    static const struct {
        const char* name;
        uint32_t id;
        size_t arity;
        bool variadic;
        uint32_t caps;
    } want[152] = {
        {"fs.read_text", 1u, 1, false, J_HOST_CAP_FS},
        {"fs.write_text", 2u, 2, false, J_HOST_CAP_FS},
        {"fs.list_dir", 3u, 1, false, J_HOST_CAP_FS},
        {"fs.exists", 4u, 1, false, J_HOST_CAP_FS},
        {"fs.is_dir", 5u, 1, false, J_HOST_CAP_FS},
        {"stdout.write", 6u, 1, false, J_HOST_CAP_IO},
        {"stdout.flush", 7u, 0, false, J_HOST_CAP_IO},
        {"stderr.write", 8u, 1, false, J_HOST_CAP_IO},
        {"stderr.flush", 9u, 0, false, J_HOST_CAP_IO},
        {"proc.args", 10u, 0, false, J_HOST_CAP_PROC},
        {"proc.env", 11u, 1, false, J_HOST_CAP_PROC},
        {"time.monotonic_ms", 12u, 0, false, J_HOST_CAP_TIME},
        {"time.unix_ms", 13u, 0, false, J_HOST_CAP_TIME},
        {"bc.save_file", 14u, 1, false, J_HOST_CAP_BC},
        {"fs.write_bytes", 15u, 2, false, J_HOST_CAP_FS},
        {"fs.read_bytes", 16u, 1, false, J_HOST_CAP_FS},
        {"str.len", 17u, 1, false, J_HOST_CAP_STR},
        {"str.at", 18u, 2, false, J_HOST_CAP_STR},
        {"str.starts_with", 19u, 2, false, J_HOST_CAP_STR},
        {"str.ends_with", 20u, 2, false, J_HOST_CAP_STR},
        {"str.from_int", 21u, 1, false, J_HOST_CAP_STR},
        {"str.from_bool", 22u, 1, false, J_HOST_CAP_STR},
        {"str.utf8_bytes", 23u, 1, false, J_HOST_CAP_STR},
        {"num.float_bits", 24u, 1, false, J_HOST_CAP_NUM},
        {"bytes.concat", 25u, 1, false, J_HOST_CAP_BYTES},
        {"bytes.fnv1a64", 26u, 1, false, J_HOST_CAP_BYTES},
        {"conv.int", 27u, 1, false, J_HOST_CAP_STR},
        {"conv.float", 28u, 1, false, J_HOST_CAP_STR},
        {"conv.bool", 29u, 1, false, J_HOST_CAP_STR},
        {"conv.string", 30u, 1, false, J_HOST_CAP_STR},
        {"num.abs", 31u, 1, false, J_HOST_CAP_NUM},
        {"num.min", 32u, 2, true, J_HOST_CAP_NUM},
        {"num.max", 33u, 2, true, J_HOST_CAP_NUM},
        {"print.render", 34u, 1, false, J_HOST_CAP_STR},
        {"assert.fail", 35u, 1, false, J_HOST_CAP_STR},
        {"exception.new", 36u, 2, false, J_HOST_CAP_STR},
        {"exception.message", 37u, 1, false, J_HOST_CAP_STR},
        {"exception.with_cause", 38u, 2, false, J_HOST_CAP_STR},
        {"fs.is_file", 39u, 1, false, J_HOST_CAP_FS},
        {"fs.mkdir", 40u, 2, false, J_HOST_CAP_FS},
        {"fs.remove", 41u, 1, false, J_HOST_CAP_FS},
        {"fs.rename", 42u, 2, false, J_HOST_CAP_FS},
        {"proc.env_has", 43u, 1, false, J_HOST_CAP_PROC},
        {"proc.env_or", 44u, 2, false, J_HOST_CAP_PROC},
        {"str.split", 45u, 2, false, J_HOST_CAP_STR},
        {"str.trim", 46u, 1, false, J_HOST_CAP_STR},
        {"str.trim_start", 47u, 1, false, J_HOST_CAP_STR},
        {"str.trim_end", 48u, 1, false, J_HOST_CAP_STR},
        {"str.trim_chars", 49u, 2, false, J_HOST_CAP_STR},
        {"str.trim_start_chars", 50u, 2, false, J_HOST_CAP_STR},
        {"str.trim_end_chars", 51u, 2, false, J_HOST_CAP_STR},
        {"str.strip_edges", 52u, 3, false, J_HOST_CAP_STR},
        {"str.contains", 53u, 2, false, J_HOST_CAP_STR},
        {"str.find", 54u, 2, false, J_HOST_CAP_STR},
        {"str.rfind", 55u, 2, false, J_HOST_CAP_STR},
        {"str.replace", 56u, 3, false, J_HOST_CAP_STR},
        {"str.to_upper", 57u, 1, false, J_HOST_CAP_STR},
        {"str.to_lower", 58u, 1, false, J_HOST_CAP_STR},
        {"str.substr", 59u, 3, false, J_HOST_CAP_STR},
        {"str.left", 60u, 2, false, J_HOST_CAP_STR},
        {"str.right", 61u, 2, false, J_HOST_CAP_STR},
        {"str.repeat", 62u, 2, false, J_HOST_CAP_STR},
        {"str.join", 63u, 2, false, J_HOST_CAP_STR},
        {"range.new", 64u, 3, false, J_HOST_CAP_NUM},
        {"range.start", 65u, 1, false, J_HOST_CAP_NUM},
        {"range.stop", 66u, 1, false, J_HOST_CAP_NUM},
        {"range.step", 67u, 1, false, J_HOST_CAP_NUM},
        {"range.size", 68u, 1, false, J_HOST_CAP_NUM},
        {"range.is_empty", 69u, 1, false, J_HOST_CAP_NUM},
        {"range.has", 70u, 2, false, J_HOST_CAP_NUM},
        {"arr.size", 71u, 1, false, J_HOST_CAP_NUM},
        {"arr.is_empty", 72u, 1, false, J_HOST_CAP_NUM},
        {"arr.insert", 73u, 3, false, J_HOST_CAP_NUM},
        {"arr.erase", 74u, 2, false, J_HOST_CAP_NUM},
        {"arr.pop_at", 75u, 2, false, J_HOST_CAP_NUM},
        {"arr.clear", 76u, 1, false, J_HOST_CAP_NUM},
        {"arr.has", 77u, 2, false, J_HOST_CAP_NUM},
        {"arr.find", 78u, 2, false, J_HOST_CAP_NUM},
        {"arr.slice", 79u, 3, false, J_HOST_CAP_NUM},
        {"arr.reverse", 80u, 1, false, J_HOST_CAP_NUM},
        {"arr.sort", 81u, 1, false, J_HOST_CAP_NUM},
        {"arr.duplicate", 82u, 1, false, J_HOST_CAP_NUM},
        {"dict.size", 83u, 1, false, J_HOST_CAP_NUM},
        {"dict.is_empty", 84u, 1, false, J_HOST_CAP_NUM},
        {"dict.has", 85u, 2, false, J_HOST_CAP_NUM},
        {"dict.erase", 86u, 2, false, J_HOST_CAP_NUM},
        {"dict.clear", 87u, 1, false, J_HOST_CAP_NUM},
        {"dict.merge", 88u, 3, false, J_HOST_CAP_NUM},
        {"dict.duplicate", 89u, 1, false, J_HOST_CAP_NUM},
        {"io.write_line", 90u, 1, false, J_HOST_CAP_IO},
        {"io.write_err_line", 91u, 1, false, J_HOST_CAP_IO},
        {"io.write_bytes", 92u, 1, false, J_HOST_CAP_IO},
        {"io.write_err_bytes", 93u, 1, false, J_HOST_CAP_IO},
        {"io.read_line", 94u, 0, false, J_HOST_CAP_IO},
        {"io.read_all", 95u, 0, false, J_HOST_CAP_IO},
        {"io.read_all_bytes", 96u, 0, false, J_HOST_CAP_IO},
        {"signal.connect", 97u, 3, false, J_HOST_CAP_SIGNAL},
        {"signal.disconnect", 98u, 3, false, J_HOST_CAP_SIGNAL},
        {"signal.is_connected", 99u, 3, false, J_HOST_CAP_SIGNAL},
        {"signal.snapshot", 100u, 2, false, J_HOST_CAP_SIGNAL},
        /* Runtime Foundations std.json rows: Appendix A ids 101..112. */
        {"json.parse", 101u, 1, false, J_HOST_CAP_JSON},
        {"json.is_valid", 102u, 1, false, J_HOST_CAP_JSON},
        {"json.stringify", 103u, 1, false, J_HOST_CAP_JSON},
        {"json.stringify_pretty", 104u, 2, false, J_HOST_CAP_JSON},
        {"json.kind", 105u, 1, false, J_HOST_CAP_JSON},
        {"json.is_null", 106u, 1, false, J_HOST_CAP_JSON},
        {"json.as_bool", 107u, 1, false, J_HOST_CAP_JSON},
        {"json.as_int", 108u, 1, false, J_HOST_CAP_JSON},
        {"json.as_float", 109u, 1, false, J_HOST_CAP_JSON},
        {"json.as_string", 110u, 1, false, J_HOST_CAP_JSON},
        {"json.as_array", 111u, 1, false, J_HOST_CAP_JSON},
        {"json.as_object", 112u, 1, false, J_HOST_CAP_JSON},
        /* Runtime Foundations std.process rows: Appendix A ids 113..114. */
        {"proc.run", 113u, 5, false, J_HOST_CAP_PROC},
        {"proc.run_bytes", 114u, 5, false, J_HOST_CAP_PROC},
        /* Runtime Foundations std.path rows: Appendix A ids 115..123. */
        {"path.join", 115u, 1, false, J_HOST_CAP_PATH},
        {"path.normalize", 116u, 1, false, J_HOST_CAP_PATH},
        {"path.basename", 117u, 1, false, J_HOST_CAP_PATH},
        {"path.dirname", 118u, 1, false, J_HOST_CAP_PATH},
        {"path.extname", 119u, 1, false, J_HOST_CAP_PATH},
        {"path.stem", 120u, 1, false, J_HOST_CAP_PATH},
        {"path.is_absolute", 121u, 1, false, J_HOST_CAP_PATH},
        {"path.relative", 122u, 2, false, J_HOST_CAP_PATH},
        {"path.separator", 123u, 0, false, J_HOST_CAP_PATH},
        /* Runtime Foundations std.fs extension rows: Appendix A ids
         * 124..129. */
        {"fs.temp_dir", 124u, 0, false, J_HOST_CAP_FS},
        {"fs.temp_file", 125u, 1, false, J_HOST_CAP_FS},
        {"fs.temp_directory", 126u, 1, false, J_HOST_CAP_FS},
        {"fs.walk", 127u, 2, false, J_HOST_CAP_FS},
        {"fs.copy_file", 128u, 3, false, J_HOST_CAP_FS},
        {"fs.copy_tree", 129u, 3, false, J_HOST_CAP_FS},
        /* Runtime Foundations std.log rows: Appendix A ids 130..139. */
        {"log.default_logger", 130u, 0, false, J_HOST_CAP_LOG},
        {"log.create", 131u, 3, false, J_HOST_CAP_LOG},
        {"log.set_level", 132u, 2, false, J_HOST_CAP_LOG},
        {"log.log", 133u, 5, false, J_HOST_CAP_LOG},
        {"log.trace", 134u, 3, false, J_HOST_CAP_LOG},
        {"log.debug", 135u, 3, false, J_HOST_CAP_LOG},
        {"log.info", 136u, 3, false, J_HOST_CAP_LOG},
        {"log.warn", 137u, 3, false, J_HOST_CAP_LOG},
        {"log.error", 138u, 3, false, J_HOST_CAP_LOG},
        {"log.close", 139u, 1, false, J_HOST_CAP_LOG},
        /* Runtime Foundations std.random rows: Appendix A ids 140..148. */
        {"random.seed", 140u, 1, false, J_HOST_CAP_RANDOM},
        {"random.randomize", 141u, 0, false, J_HOST_CAP_RANDOM},
        {"random.next_u64", 142u, 0, false, J_HOST_CAP_RANDOM},
        {"random.next_int", 143u, 1, false, J_HOST_CAP_RANDOM},
        {"random.next_range", 144u, 2, false, J_HOST_CAP_RANDOM},
        {"random.next_float", 145u, 0, false, J_HOST_CAP_RANDOM},
        {"random.next_bool", 146u, 0, false, J_HOST_CAP_RANDOM},
        {"random.choice", 147u, 1, false, J_HOST_CAP_RANDOM},
        {"random.shuffle", 148u, 1, false, J_HOST_CAP_RANDOM},
        /* async v1 append-only rows: Appendix A ids 149..152. */
        {"async.new_task", 149u, 1, true, J_HOST_CAP_ASYNC},
        {"async.try_start", 150u, 1, false, J_HOST_CAP_ASYNC},
        {"async.sleep", 151u, 1, false, J_HOST_CAP_ASYNC},
        {"async.yield_now", 152u, 0, false, J_HOST_CAP_ASYNC}
    };
    static const char* const want_classes[9] = {
        "HostError", "HostNotFound", "HostIO", "HostBadArg",
        "HostRange", "HostInvalidUtf8", "HostBadState", "HostUnserializable",
        "AssertionError"
    };
    size_t i;
    CHECK_C((size_t)J_HOST_BUILTIN_COUNT == 152);
    CHECK_C((size_t)J_HOST_CLASS_COUNT == 9);
    CHECK_C((size_t)J_HOST_REGISTRY_SLOTS == 161);
    for (i = 0; i < 152; ++i) {
        const JHostBuiltinDesc* d = &j_host_core_table[i];
        CHECK_C(d->name != NULL);
        CHECK_C(strlen(d->name) == strlen(want[i].name));
        CHECK_C(memcmp(d->name, want[i].name, strlen(d->name)) == 0);
        CHECK_C(d->id == want[i].id);
        CHECK_C(d->arity == want[i].arity);
        CHECK_C(d->variadic == want[i].variadic);
        CHECK_C(d->caps == want[i].caps);
    }
    for (i = 0; i < 9; ++i) {
        CHECK_C(j_host_class_names[i] != NULL);
        CHECK_C(strcmp(j_host_class_names[i], want_classes[i]) == 0);
    }
}

/* ---- RN-J-P-01: registry semantics ------------------------------------------ */

static void test_registry(void) {
    static const char* const names[152] = {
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
        /* Runtime Foundations std.json rows: ids 101..112. */
        "json.parse", "json.is_valid", "json.stringify", "json.stringify_pretty",
        "json.kind", "json.is_null", "json.as_bool", "json.as_int",
        "json.as_float", "json.as_string", "json.as_array", "json.as_object",
        /* Runtime Foundations std.process rows: ids 113..114. */
        "proc.run", "proc.run_bytes",
        /* Runtime Foundations std.path rows: ids 115..123. */
        "path.join", "path.normalize", "path.basename", "path.dirname",
        "path.extname", "path.stem", "path.is_absolute", "path.relative",
        "path.separator",
        /* Runtime Foundations std.fs extension rows: ids 124..129. */
        "fs.temp_dir", "fs.temp_file", "fs.temp_directory", "fs.walk",
        "fs.copy_file", "fs.copy_tree",
        /* Runtime Foundations std.log rows: ids 130..139. */
        "log.default_logger", "log.create", "log.set_level", "log.log",
        "log.trace", "log.debug", "log.info", "log.warn", "log.error",
        "log.close",
        /* Runtime Foundations std.random rows: ids 140..148. */
        "random.seed", "random.randomize", "random.next_u64",
        "random.next_int", "random.next_range", "random.next_float",
        "random.next_bool", "random.choice", "random.shuffle",
        /* async v1 append-only rows: ids 149..152. */
        "async.new_task", "async.try_start", "async.sleep", "async.yield_now"
    };
    JState* s;
    size_t i;

    /* Unconfigured behaves exactly like NONE (contract 2.5). */
    s = j_rt_new();
    CHECK(s != NULL);
    CHECK_C(j_host_builtin(s, "fs.read_text", 12).tag == JV_NULL);
    j_host_builtins_set(s, J_HOST_SET_NONE);
    CHECK_C(j_host_builtin(s, "fs.read_text", 12).tag == JV_NULL);
    CHECK_C(j_host_builtin(s, "HostError", 9).tag == JV_NULL);
    j_rt_free(s);

    s = j_rt_new();
    j_host_builtins_set(s, J_HOST_SET_CORE);
    for (i = 0; i < 152; ++i) {
        JValue h1 = j_host_builtin(s, names[i], strlen(names[i]));
        JValue h2 = j_host_builtin(s, names[i], strlen(names[i]));
        JValue nm;
        CHECK_C(h1.tag == JV_FUNCTION && h1.as.ptr != NULL);
        CHECK_C(h2.as.ptr == h1.as.ptr); /* one handle per name per JState */
        CHECK_C(j_function_arity(s, h1) == j_host_core_table[i].arity);
        CHECK_C(j_function_is_variadic(s, h1) ==
                j_host_core_table[i].variadic);
        nm = j_function_name(s, h1);
        CHECK_C(j_string_len(s, nm) == strlen(names[i]));
        CHECK_C(memcmp(j_string_data(s, nm), names[i], strlen(names[i])) ==
                0);
    }
    /* byte-exact matching: prefix, extension, case, and embedded-NUL
     * probes all miss */
    CHECK_C(j_host_builtin(s, "fs.read_tex", 10).tag == JV_NULL);
    CHECK_C(j_host_builtin(s, "fs.read_textx", 13).tag == JV_NULL);
    CHECK_C(j_host_builtin(s, "FS.READ_TEXT", 12).tag == JV_NULL);
    CHECK_C(j_host_builtin(s, "fs.read\0text", 12).tag == JV_NULL);
    CHECK_C(j_host_builtin(s, "", 0).tag == JV_NULL);
    j_rt_free(s);
}

/* ---- RN-J-N-01: registry aborts (child processes) --------------------------- */

static JResult cb_set_during_run(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args;
    (void)argc;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    *out = j_value_null();
    return JR_OK;
}

static void self_abort_dispatch(const char* mode) {
    if (strcmp(mode, "second-set") == 0) {
        JState* s = j_rt_new();
        j_host_builtins_set(s, J_HOST_SET_CORE);
        j_host_builtins_set(s, J_HOST_SET_NONE);
        CHECK(0);
    } else if (strcmp(mode, "active-run") == 0) {
        JState* s = j_rt_new();
        JValue cb = j_function_new(s, j_value_null(), 0, false,
                                   cb_set_during_run);
        JValue consts[1];
        uint32_t code[3];
        JValue fn;
        JValue out = j_value_null();
        consts[0] = cb;
        code[0] = hbi_enc(JO_LOAD_CONST, 0);
        code[1] = hbi_enc(JO_CALL, 0);
        code[2] = hbi_enc(JO_POP, 0);
        CHECK(j_vm_function_new(s, j_value_null(), 0, 0, consts, 1, code, 3,
                                &fn) == JR_OK);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        (void)j_vm_run(s, fn, NULL, 0, &out);
        CHECK(0);
    } else if (strcmp(mode, "bad-domain") == 0) {
        JState* s = j_rt_new();
        j_host_builtins_set(s, (JHostBuiltinSet)9);
        CHECK(0);
    } else if (strcmp(mode, "null-lookup") == 0) {
        (void)j_host_builtin(NULL, "x", 1);
        CHECK(0);
    }
    fprintf(stderr, "hbi self-abort: unknown mode '%s'\n", mode);
    exit(2);
}

static void test_registry_aborts(void) {
    const char* cases[4] = {"second-set", "active-run", "bad-domain",
                            "null-lookup"};
    size_t i;
    for (i = 0; i < 4; ++i) {
        HbiRun r;
        char mode[64];
        const char* args[1];
        CHECK(snprintf(mode, sizeof mode, "--self-abort:%s", cases[i]) >= 0);
        args[0] = mode;
        hbi_run_ex(g_self, args, 1, NULL, TIMEOUT, &r);
        CHECK_C(r.timed_out == 0);
#if defined(_WIN32)
        CHECK_C(r.exit_code == 3); /* abort() exit code */
#else
        CHECK_C(r.exit_code == -1); /* signaled (SIGABRT) */
#endif
        CHECK_C(r.out_len == 0);
        hbi_run_free(&r);
    }
}

/* ---- RN-J-P-03/N-03/N-04/N-06: the bridge, direct-call forms ---------------- */

static void test_bridge_errors(void) {
    JState* s = j_rt_new();
    JResult rc;
    JValue out;
    char missing[64];
    char badutf[64];
    char toobig[64];
    char exact[64];

    j_host_builtins_set(s, J_HOST_SET_CORE);
    hbi_temp_name("_missing.jbc", missing, sizeof missing);
    hbi_temp_name("_badutf.bin", badutf, sizeof badutf);
    hbi_temp_name("_toobig.bin", toobig, sizeof toobig);
    hbi_temp_name("_exact.bin", exact, sizeof exact);
    {
        JState* w = j_rt_new();
        char* junk;
        CHECK(w != NULL);
        CHECK(j_fs_write_file(w, badutf, strlen(badutf), "\xff\xfe", 2) ==
              JR_OK);
        junk = (char*)malloc(((size_t)1 << 24) + 1);
        CHECK(junk != NULL);
        memset(junk, 'A', ((size_t)1 << 24) + 1);
        CHECK(j_fs_write_file(w, toobig, strlen(toobig), junk,
                              ((size_t)1 << 24) + 1) == JR_OK);
        free(junk);
        junk = (char*)malloc((size_t)1 << 24);
        CHECK(junk != NULL);
        memset(junk, 'B', (size_t)1 << 24);
        CHECK(j_fs_write_file(w, exact, strlen(exact), junk,
                              (size_t)1 << 24) == JR_OK);
        free(junk);
        j_rt_free(w);
    }

    /* the seven mapped codes through real triggers */
    expect_thrown(s, "fs.read_text", hbi_str(s, missing), "HostNotFound",
                  "fs.read_text: not-found");
    expect_thrown(s, "fs.read_text", hbi_str(s, ""), "HostBadArg",
                  "fs.read_text: bad-arg");
    expect_thrown(s, "fs.read_text", hbi_str(s, "."), "HostIO",
                  "fs.read_text: io");
    expect_thrown(s, "fs.read_text", hbi_str(s, badutf), "HostInvalidUtf8",
                  "fs.read_text: invalid-utf8");
    expect_thrown(s, "fs.read_text", hbi_str(s, toobig), "HostRange",
                  "fs.read_text: range");
    expect_thrown(s, "proc.env", hbi_str(s, "A=B"), "HostBadArg",
                  "proc.env: bad-arg");
    /* embedded-NUL path key: NUL bytes cannot be truncated away */
    expect_thrown(s, "fs.read_text", hbi_str_bytes(s, "x\0y", 3),
                  "HostBadArg", "fs.read_text: bad-arg");
    /* 4097-byte path key */
    {
        static char big[5000];
        memset(big, 'p', 4097);
        big[4097] = '\0';
        expect_thrown(s, "fs.read_text", hbi_str(s, big), "HostBadArg",
                      "fs.read_text: bad-arg");
    }

    /* exactly 16 MiB reads succeed (frozen boundary) */
    out = call1(s, "fs.read_text", hbi_str(s, exact), &rc);
    CHECK_C(rc == JR_OK);
    CHECK_C(out.tag == JV_STRING);
    CHECK_C(j_string_len(s, out) == (size_t)1 << 24);

    /* bc.save_file: no active bytecode frame -> HostBadState */
    expect_thrown(s, "bc.save_file", hbi_str(s, "hbi_never_written.jbc"),
                  "HostBadState", "bc.save_file: bad-state");
    CHECK_C(!hbi_file_exists("hbi_never_written.jbc")); /* no file */

    /* arity / tag: internal channel, no exception object, *out untouched */
    {
        JValue fn = hbi_builtin(s, "fs.read_text");
        JValue args[2];
        JValue sentinel = j_value_float(7.0);
        out = sentinel;
        CHECK_C(j_function_call(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
        CHECK_C(out.as.ptr == sentinel.as.ptr && out.tag == JV_FLOAT);
        args[0] = hbi_str(s, "a");
        args[1] = hbi_str(s, "b");
        out = sentinel;
        CHECK_C(j_function_call(s, fn, args, 2, &out) == JR_ERR_ARITY);
        CHECK_C(out.as.ptr == sentinel.as.ptr && out.tag == JV_FLOAT);
        args[0] = j_value_float(1.5);
        out = sentinel;
        CHECK_C(j_function_call(s, fn, args, 1, &out) == JR_ERR_BAD_TAG);
        CHECK_C(out.as.ptr == sentinel.as.ptr && out.tag == JV_FLOAT);
    }

    /* stdout.write len == 0 does not call the sink; flush is a no-op with
     * an injected sink (RN-G 6.4). */
    j_io_set_stdout_sink(s, hbi_sink, NULL);
    j_io_set_stderr_sink(s, hbi_sink, NULL);
    sink_reset();
    out = call1(s, "stdout.write", hbi_str(s, ""), &rc);
    CHECK_C(rc == JR_OK && j_value_is_null(out));
    CHECK_C(g_sink_calls == 0);
    out = call1(s, "stdout.write", hbi_str(s, "abc"), &rc);
    CHECK_C(rc == JR_OK);
    out = call1(s, "stdout.write", hbi_str(s, "def"), &rc);
    CHECK_C(rc == JR_OK);
    CHECK_C(g_sink_len == 6 && memcmp(g_sink_buf, "abcdef", 6) == 0);
    out = call0(s, "stdout.flush", &rc);
    CHECK_C(rc == JR_OK && j_value_is_null(out));
    out = call1(s, "stderr.write", hbi_str(s, "E1"), &rc);
    CHECK_C(rc == JR_OK);
    out = call0(s, "stderr.flush", &rc);
    CHECK_C(rc == JR_OK);
    CHECK_C(g_sink_len == 8 && memcmp(g_sink_buf, "abcdefE1", 8) == 0);
    /* fallback rule: any non-OK sink code OUTSIDE the frozen mapping
     * table maps to HostIO (RN-J 4.4 last row: "other" non-OK codes) */
    g_sink_ret = (JResult)42;
    expect_thrown(s, "stdout.write", hbi_str(s, "x"), "HostIO",
                  "stdout.write: io");
    g_sink_ret = JR_ERR_BAD_VERSION; /* listed nowhere -> HostIO fallback */
    expect_thrown(s, "stderr.write", hbi_str(s, "x"), "HostIO",
                  "stderr.write: io");
    /* a sink code that collides with a listed JResult maps through the
     * frozen table itself (NOT_FOUND -> HostNotFound, contract 4.4 row 1) */
    g_sink_ret = JR_ERR_NOT_FOUND;
    expect_thrown(s, "stderr.write", hbi_str(s, "x"), "HostNotFound",
                  "stderr.write: not-found");
    g_sink_ret = JR_OK;
    j_io_set_stdout_sink(s, NULL, NULL);
    j_io_set_stderr_sink(s, NULL, NULL);

    remove(missing);
    remove(badutf);
    remove(toobig);
    remove(exact);
    j_rt_free(s);
}

/* ---- RN-J-N-04/N-05: builder-path save failures ----------------------------- */

static JResult cb_marker(JState* s, const JValue* args, size_t argc,
                         JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_null();
    return JR_OK;
}

static void test_save_bridge_states(void) {
    /* builder function with home == JV_NULL -> HostBadState through a
     * real bytecode frame (contract 5.14 builder-channel case). */
    {
        JState* s = j_rt_new();
        JValue consts[2];
        uint32_t code[5];
        JValue fn;
        JValue out = j_value_null();
        j_host_builtins_set(s, J_HOST_SET_CORE);
        consts[0] = hbi_builtin(s, "bc.save_file");
        consts[1] = hbi_str(s, "hbi_nohome_out.jbc");
        code[0] = hbi_enc(JO_LOAD_CONST, 0);
        code[1] = hbi_enc(JO_LOAD_CONST, 1);
        code[2] = hbi_enc(JO_CALL, 1);
        code[3] = hbi_enc(JO_POP, 0);
        code[4] = hbi_enc(JO_RET, 0);
        CHECK(j_vm_function_new(s, hbi_str(s, "main"), 0, 0, consts, 2,
                                code, 5, &fn) == JR_OK);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        /* uncaught at the entry frame: j_vm_run reports JR_ERR_UNCAUGHT
         * and *out carries the throwable (RN-D frozen) */
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK_C(j_value_is_throwable(out));
        expect_thrown_cls_msg(s, out, "HostBadState",
                              "bc.save_file: bad-state");
        CHECK_C(!hbi_file_exists("hbi_nohome_out.jbc"));
        j_rt_free(s);
    }

    /* mixed closure: builtin binding + plain native JV_FUNCTION ->
     * HostUnserializable, zero side effects, no file. */
    {
        JState* s = j_rt_new();
        JValue mod;
        JValue native;
        JValue consts[3];
        uint32_t code[5];
        JValue fn;
        JValue out = j_value_null();
        size_t mark;
        j_host_builtins_set(s, J_HOST_SET_CORE);
        mark = j_root_mark(s);
        mod = j_vm_module_new(s, hbi_str(s, "mixmod"));
        j_root_push(s, &mod);
        native = j_function_new(s, hbi_str(s, "plain_native"), 0, false,
                                cb_marker);
        j_root_push(s, &native);
        consts[0] = native; /* makes the closure unserializable */
        consts[1] = hbi_builtin(s, "bc.save_file");
        consts[2] = hbi_str(s, "hbi_mixed_out.jbc");
        code[0] = hbi_enc(JO_LOAD_CONST, 1);
        code[1] = hbi_enc(JO_LOAD_CONST, 2);
        code[2] = hbi_enc(JO_CALL, 1);
        code[3] = hbi_enc(JO_POP, 0);
        code[4] = hbi_enc(JO_RET, 0);
        CHECK(j_vm_function_new(s, hbi_str(s, "main"), 0, 0, consts, 3,
                                code, 5, &fn) == JR_OK);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        j_vm_function_set_home(s, fn, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK_C(j_value_is_throwable(out));
        expect_thrown_cls_msg(s, out, "HostUnserializable",
                              "bc.save_file: unserializable");
        CHECK_C(!hbi_file_exists("hbi_mixed_out.jbc"));
        j_root_restore(s, mark);
        j_rt_free(s);
    }

    /* JCallable wrapping a builtin stays unserializable (RN-J 3.4). */
    {
        JState* s = j_rt_new();
        j_host_builtins_set(s, J_HOST_SET_CORE);
        JValue b = hbi_builtin(s, "fs.exists");
        JValue c = j_callable_from_function(s, b);
        JValue mod;
        JValue consts[1];
        uint32_t code[1];
        JValue fn;
        char* img = NULL;
        size_t len = 0;
        size_t mark;
        mark = j_root_mark(s);
        mod = j_vm_module_new(s, hbi_str(s, "callmod"));
        j_root_push(s, &mod);
        consts[0] = c;
        code[0] = hbi_enc(JO_RET, 0);
        CHECK(j_vm_function_new(s, hbi_str(s, "main"), 0, 0, consts, 1,
                                code, 1, &fn) == JR_OK);
        j_vm_function_set_home(s, fn, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        CHECK_C(c.tag == JV_CALLABLE);
        /* the callable is rejected at the first judgment point of the
         * module closure walk (contract 3.4) */
        CHECK_C(j_bc_save(s, mod, &img, &len) == JR_ERR_UNSERIALIZABLE);
        CHECK_C(img == NULL && len == 0);
        j_root_restore(s, mark);
        j_rt_free(s);
    }
}

/* Minimal class/message assertions for an in-hand throwable. */
static void expect_thrown_cls_msg(JState* s, JValue t, const char* cls_name,
                                  const char* msg_bytes) {
    JValue cls = j_throwable_class(s, t);
    JValue msg = j_throwable_message(s, t);
    CHECK_C(cls.tag == JV_OBJECT);
    {
        JValue cn = j_class_name(s, cls);
        CHECK_C(j_string_len(s, cn) == strlen(cls_name));
        CHECK_C(memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) ==
                0);
    }
    CHECK_C(msg.tag == JV_STRING);
    CHECK_C(j_string_len(s, msg) == strlen(msg_bytes));
    CHECK_C(memcmp(j_string_data(s, msg), msg_bytes, strlen(msg_bytes)) == 0);
    g_checks++;
}

/* ---- RN-J-P-12/N-02: load-time binding with zero side effects --------------- */

/* Build (in memory) a v2 image whose main references fs.read_text. */
static void build_builtin_image(JState* s, char** out_bytes,
                                size_t* out_len) {
    JValue mod;
    JValue consts[2];
    uint32_t code[5];
    JValue fn;
    size_t mark = j_root_mark(s);
    mod = j_vm_module_new(s, hbi_str(s, "bindmod"));
    j_root_push(s, &mod);
    consts[0] = hbi_builtin(s, "fs.read_text");
    consts[1] = hbi_str(s, "irrelevant.txt");
    code[0] = hbi_enc(JO_LOAD_CONST, 0);
    code[1] = hbi_enc(JO_LOAD_CONST, 1);
    code[2] = hbi_enc(JO_CALL, 1);
    code[3] = hbi_enc(JO_POP, 0);
    code[4] = hbi_enc(JO_RET, 0);
    CHECK(j_vm_function_new(s, hbi_str(s, "main"), 0, 0, consts, 2, code, 5,
                            &fn) == JR_OK);
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    CHECK(j_bc_save(s, mod, out_bytes, out_len) == JR_OK);
    j_root_restore(s, mark);
}

static void test_load_binding(void) {
    JState* builder = j_rt_new();
    char* img = NULL;
    size_t img_len = 0;
    JState* s;
    JValue mod = j_value_null();
    JValue sentinel = j_value_float(3.0);
    size_t count_before;

    j_host_builtins_set(builder, J_HOST_SET_CORE);
    build_builtin_image(builder, &img, &img_len);
    {
        /* Read the header fields from the in-memory image (independent
         * framing parse, contract 3.1 minimal version emission). */
        CHECK_C(img_len >= 32);
        CHECK_C(hbi_rd_u32((const unsigned char*)img + 8) == 3u);
    }

    /* Unconfigured state: MISSING_BUILTIN, zero side effects. */
    s = j_rt_new();
    count_before = j_gc_object_count(s);
    mod = sentinel;
    CHECK_C(j_bc_load(s, img, img_len, &mod) == JR_ERR_MISSING_BUILTIN);
    CHECK_C(mod.as.ptr == sentinel.as.ptr && mod.tag == JV_FLOAT);
    CHECK_C(j_gc_object_count(s) == count_before);
    j_rt_free(s);

    /* NONE: identical. */
    s = j_rt_new();
    j_host_builtins_set(s, J_HOST_SET_NONE);
    mod = sentinel;
    CHECK_C(j_bc_load(s, img, img_len, &mod) == JR_ERR_MISSING_BUILTIN);
    CHECK_C(mod.tag == JV_FLOAT);
    j_rt_free(s);

    /* CORE: loads; the constant pool already holds the binding handle
     * before any call (contract 3.3 binding timing). */
    s = j_rt_new();
    j_host_builtins_set(s, J_HOST_SET_CORE);
    CHECK_C(j_bc_load(s, img, img_len, &mod) == JR_OK);
    {
        JValue main_fn = j_vm_module_find_function(s, mod,
                                                   hbi_str(s, "main"));
        JValue c0 = j_vm_function_const_at(s, main_fn, 0);
        JValue b = j_host_builtin(s, "fs.read_text", 12);
        JValue nm;
        CHECK_C(main_fn.tag == JV_BYTECODE_FN);
        CHECK_C(c0.tag == JV_FUNCTION);
        CHECK_C(c0.as.ptr == b.as.ptr);
        nm = j_function_name(s, c0);
        CHECK_C(j_string_len(s, nm) == 12);
        CHECK_C(memcmp(j_string_data(s, nm), "fs.read_text", 12) == 0);
    }
    /* Loading the same bytes again converges to the same handles. */
    {
        JValue mod2 = j_value_null();
        JValue m1 = j_vm_module_find_function(s, mod, hbi_str(s, "main"));
        JValue m2;
        CHECK_C(j_bc_load(s, img, img_len, &mod2) == JR_OK);
        m2 = j_vm_module_find_function(s, mod2, hbi_str(s, "main"));
        CHECK_C(j_vm_function_const_at(s, m1, 0).as.ptr ==
                j_vm_function_const_at(s, m2, 0).as.ptr);
    }
    j_rt_free(s);

    /* A plain (no HOST) v3 image loads in a NONE state: the binding channel
     * stays off. */
    {
        JState* v1 = j_rt_new();
        char* v1_img = NULL;
        size_t v1_len = 0;
        JValue v1_mod = j_value_null();
        JState* nb = j_rt_new();
        j_host_builtins_set(v1, J_HOST_SET_CORE);
        {
            JValue m = j_vm_module_new(v1, hbi_str(v1, "plain"));
            JValue consts[1];
            uint32_t code[1];
            JValue fn;
            size_t mark = j_root_mark(v1);
            j_root_push(v1, &m);
            consts[0] = j_bigint_from_i64(v1, 5);
            code[0] = hbi_enc(JO_RET, 0);
            CHECK(j_vm_function_new(v1, hbi_str(v1, "main"), 0, 0, consts,
                                    1, code, 1, &fn) == JR_OK);
            j_vm_function_set_home(v1, fn, m);
            CHECK(j_vm_module_add_function(v1, m, fn) == JR_OK);
            CHECK(j_bc_save(v1, m, &v1_img, &v1_len) == JR_OK);
            j_root_restore(v1, mark);
        }
        CHECK_C(hbi_rd_u32((const unsigned char*)v1_img + 8) == 3u);
        j_host_builtins_set(nb, J_HOST_SET_NONE);
        CHECK_C(j_bc_load(nb, v1_img, v1_len, &v1_mod) == JR_OK);
        CHECK_C(v1_mod.tag == JV_OBJECT);
        j_bc_free(v1_img);
        j_rt_free(v1);
        j_rt_free(nb);
    }

    j_bc_free(img);
    j_rt_free(builder);
}

/* ---- RN-J-P-04/P-05/P-06: format, roundtrip, version matrix ----------------- */

static void test_format_and_roundtrip(void) {
    JState* s = j_rt_new();
    char* img = NULL;
    char* img2 = NULL;
    char* reimg = NULL;
    size_t len = 0;
    size_t len2 = 0;
    size_t relen = 0;
    JValue mod;
    JValue cls_box;
    JValue cls_m;
    JValue inst;
    JValue arr;
    JValue ring;
    JValue thr;
    JValue b_read;
    JValue b_write;
    JValue cls_herr;
    JValue cls_hnf;
    JValue consts[6];
    uint32_t code[1];
    JValue fn;
    JValue mod2;
    JValue main2;
    size_t mark;
    size_t pool_i;

    j_host_builtins_set(s, J_HOST_SET_CORE);
    mark = j_root_mark(s);
    mod = j_vm_module_new(s, hbi_str(s, "rtmod"));
    j_root_push(s, &mod);
    b_read = hbi_builtin(s, "fs.read_text");
    b_write = hbi_builtin(s, "stdout.write");
    cls_herr = j_host_bind_class(s, "HostError", 9);
    cls_hnf = j_host_bind_class(s, "HostNotFound", 12);
    j_root_push(s, &b_read);
    j_root_push(s, &cls_herr);
    j_root_push(s, &cls_hnf);

    /* array element holding shared refs + a self-referencing ring */
    arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, cls_herr);
    j_array_push(s, arr, b_read);
    ring = j_array_new(s);
    j_root_push(s, &ring);
    j_array_push(s, ring, ring); /* ring: the array contains itself */

    /* instance field holding a binding */
    {
        JValue fields[1];
        fields[0] = hbi_str(s, "h");
        cls_box = j_class_new(s, hbi_str(s, "Box"), j_value_null(), fields,
                              1);
        j_root_push(s, &cls_box);
        inst = j_object_new(s, cls_box);
        j_root_push(s, &inst);
        j_object_set(s, inst, 0, b_read);
    }
    /* class method table mapping to a builtin (v2 method fn_ref) */
    {
        JValue mnames[1];
        JValue mfns[1];
        mnames[0] = hbi_str(s, "tell");
        mfns[0] = b_write;
        cls_m = j_class_new(s, hbi_str(s, "M"), j_value_null(), NULL, 0);
        j_root_push(s, &cls_m);
        j_class_set_method_table(s, cls_m, mnames, mfns, 1);
    }
    /* throwable whose class is a Host class */
    thr = j_throwable_new(s, cls_hnf, hbi_str(s, "boom"), j_value_null());
    j_root_push(s, &thr);

    consts[0] = b_read;
    consts[1] = thr;
    consts[2] = arr;
    consts[3] = inst;
    consts[4] = ring;
    consts[5] = cls_m;
    code[0] = hbi_enc(JO_RET, 0);
    CHECK(j_vm_function_new(s, hbi_str(s, "main"), 0, 0, consts, 6, code,
                            1, &fn) == JR_OK);
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);

    CHECK(j_bc_save(s, mod, &img, &len) == JR_OK);
    CHECK_C(hbi_rd_u32((const unsigned char*)img + 8) == 3u);
    /* determinism */
    CHECK(j_bc_save(s, mod, &img2, &len2) == JR_OK);
    CHECK_C(len == len2);
    CHECK_C(memcmp(img, img2, len) == 0);

    /* white-box the v2 record layout (contract 3.2) by walking the pool */
    {
        const unsigned char* p = (const unsigned char*)img;
        size_t off = 32;
        uint32_t pool_count = hbi_rd_u32(p + 16);
        int saw_builtin = 0;
        int saw_hostclass = 0;
        int saw_host_error = 0;
        int saw_host_nf = 0;
        int saw_b_read = 0;
        int saw_b_write = 0;
        for (pool_i = 0; pool_i < pool_count; ++pool_i) {
            unsigned char tag;
            uint32_t blen;
            CHECK(off + 5 <= len);
            tag = p[off];
            blen = hbi_rd_u32(p + off + 1);
            if (tag == 0x0C) {
                uint32_t name_ref;
                uint32_t slen;
                CHECK_C(blen == 4u);
                name_ref = hbi_rd_u32(p + off + 5);
                slen = 0;
                {
                    /* walk to the name_ref record */
                    size_t q = 32;
                    uint32_t k;
                    int found = 0;
                    for (k = 0; k < pool_count; ++k) {
                        uint32_t qblen = hbi_rd_u32(p + q + 1);
                        if (k == name_ref) {
                            CHECK_C(p[q] == 0x04); /* must be STRING */
                            slen = hbi_rd_u32(p + q + 5);
                            if (slen == 12 &&
                                memcmp(p + q + 9, "fs.read_text", 12) == 0) {
                                saw_b_read = 1;
                            } else if (slen == 12 &&
                                       memcmp(p + q + 9, "stdout.write",
                                              12) == 0) {
                                saw_b_write = 1;
                            } else {
                                CHECK_C(0); /* unexpected builtin name */
                            }
                            found = 1;
                        }
                        q += 5 + qblen;
                    }
                    CHECK_C(found);
                }
                saw_builtin = 1;
            } else if (tag == 0x0D) {
                uint32_t name_ref = hbi_rd_u32(p + off + 5);
                size_t q = 32;
                uint32_t k;
                int found = 0;
                int is_host_error = 0;
                CHECK_C(blen == 4u);
                for (k = 0; k < pool_count; ++k) {
                    uint32_t qblen = hbi_rd_u32(p + q + 1);
                    if (k == name_ref) {
                        CHECK_C(p[q] == 0x04);
                        /* the closure carries two Host classes: HostError
                         * (array element) and HostNotFound (throwable) */
                        if (hbi_rd_u32(p + q + 5) == 9 &&
                            memcmp(p + q + 9, "HostError", 9) == 0) {
                            is_host_error = 1;
                        } else {
                            CHECK_C(hbi_rd_u32(p + q + 5) == 12);
                            CHECK_C(memcmp(p + q + 9, "HostNotFound",
                                           12) == 0);
                        }
                        found = 1;
                    }
                    q += 5 + qblen;
                }
                CHECK_C(found);
                if (is_host_error) {
                    saw_host_error = 1;
                } else {
                    saw_host_nf = 1;
                }
                saw_hostclass = 1;
            }
            off += 5 + blen;
        }
        CHECK_C(off + 8 <= len); /* checksum trailer */
        CHECK_C(saw_builtin && saw_hostclass && saw_host_error &&
                saw_host_nf && saw_b_read && saw_b_write);
    }

    /* roundtrip: save(load(save(M))) == save(M); identities converge. */
    CHECK_C(j_bc_load(s, img, len, &mod2) == JR_OK);
    CHECK(j_bc_save(s, mod2, &reimg, &relen) == JR_OK);
    CHECK_C(relen == len);
    CHECK_C(memcmp(reimg, img, len) == 0);
    main2 = j_vm_module_find_function(s, mod2, hbi_str(s, "main"));
    CHECK_C(main2.tag == JV_BYTECODE_FN);
    /* HOST records converge to the same registry handles; regular class
     * records legitimately rebuild as NEW objects (contract 2.4: no
     * name magic for program classes). */
    CHECK_C(j_vm_function_const_at(s, main2, 0).as.ptr == b_read.as.ptr);
    {
        JValue arr2 = j_vm_function_const_at(s, main2, 2);
        JValue inst2 = j_vm_function_const_at(s, main2, 3);
        JValue thr2 = j_vm_function_const_at(s, main2, 1);
        CHECK_C(arr2.tag == JV_ARRAY);
        CHECK_C(j_array_get(s, arr2, 0).as.ptr == cls_herr.as.ptr);
        CHECK_C(j_array_get(s, arr2, 1).as.ptr == b_read.as.ptr);
        CHECK_C(j_object_get(s, inst2, 0).as.ptr == b_read.as.ptr);
        CHECK_C(j_throwable_class(s, thr2).as.ptr == cls_hnf.as.ptr);
        /* the method table maps to the same registry binding */
        {
            JValue tell = hbi_str(s, "tell");
            JValue mf = j_class_find_method(s, cls_m, tell);
            JValue loaded_m = j_vm_function_const_at(s, main2, 5);
            JValue mf2;
            JValue lm_name;
            CHECK_C(loaded_m.tag == JV_OBJECT);
            CHECK_C(loaded_m.as.ptr != cls_m.as.ptr); /* rebuilt, new id */
            lm_name = j_class_name(s, loaded_m);
            CHECK_C(j_string_len(s, lm_name) == 1);
            CHECK_C(j_string_data(s, lm_name)[0] == 'M');
            mf2 = j_class_find_method(s, loaded_m, tell);
            CHECK_C(mf2.tag == JV_FUNCTION);
            CHECK_C(mf2.as.ptr == b_write.as.ptr); /* HOST_BUILTIN record */
            CHECK_C(mf.tag == JV_FUNCTION);
            CHECK_C(mf.as.ptr == b_write.as.ptr);
        }
        /* the loaded ring survives (array containing itself) */
        {
            JValue ring2 = j_vm_function_const_at(s, main2, 4);
            CHECK_C(j_array_get(s, ring2, 0).as.ptr == ring2.as.ptr);
        }
    }

    /* VM v3: a no-HOST closure saves as version 3, loads bit-identically
     * and round-trips deterministically; v1-declaring bytes are rejected as
     * BAD_VERSION (v3-only loader, contract 4.4). */
    {
        JState* v1s = j_rt_new();
        char* v1_img = NULL;
        char* v1_img2 = NULL;
        size_t v1_len = 0;
        size_t v1_len2 = 0;
        JValue v1_mod;
        size_t v1_mark = j_root_mark(v1s);
        JValue vm = j_vm_module_new(v1s, hbi_str(v1s, "plain"));
        JValue vconsts[1];
        uint32_t vcode[1];
        JValue vfn;
        j_root_push(v1s, &vm);
        vconsts[0] = j_bigint_from_i64(v1s, 9);
        vcode[0] = hbi_enc(JO_RET, 0);
        CHECK(j_vm_function_new(v1s, hbi_str(v1s, "main"), 0, 0, vconsts,
                                1, vcode, 1, &vfn) == JR_OK);
        j_vm_function_set_home(v1s, vfn, vm);
        CHECK(j_vm_module_add_function(v1s, vm, vfn) == JR_OK);
        CHECK(j_bc_save(v1s, vm, &v1_img, &v1_len) == JR_OK);
        CHECK_C(hbi_rd_u32((const unsigned char*)v1_img + 8) == 3u);
        CHECK(j_bc_save(v1s, vm, &v1_img2, &v1_len2) == JR_OK);
        CHECK_C(v1_len == v1_len2);
        CHECK_C(memcmp(v1_img, v1_img2, v1_len) == 0);
        v1_mod = j_value_null();
        CHECK_C(j_bc_load(v1s, v1_img, v1_len, &v1_mod) == JR_OK);
        CHECK_C(v1_mod.tag == JV_OBJECT);
        j_bc_free(v1_img);
        j_bc_free(v1_img2);
        j_root_restore(v1s, v1_mark);
        j_rt_free(v1s);
    }
    {
        JValue out = j_value_null();
        HbiBuf payload;
        char path[300];
        char* crafted = NULL;
        size_t clen = 0;
        memset(&payload, 0, sizeof payload);
        host_payload(&payload, 0x0C, "fs.read_text");
        hbi_temp_name("_v1host.jbc", path, sizeof path);
        hbi_write_crafted(path, 1u, 1u, 6u, 3u, 0u, 0u, &payload, 1, 0);
        hbi_read_file_bytes(path, &crafted, &clen);
        {
            /* independently verify the declared version byte is 1 */
            CHECK_C(hbi_rd_u32((const unsigned char*)crafted + 8) == 1u);
        }
        CHECK_C(j_bc_load(s, (const char*)crafted, clen, &out) ==
                JR_ERR_BAD_VERSION);
        remove(path);
        free(crafted);
        free(payload.data);
    }

    j_bc_free(img);
    j_bc_free(img2);
    j_bc_free(reimg);
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* Hand-crafted duplicate same-name HOST records converge to one handle. */
static void test_duplicate_records(void) {
    JState* s = j_rt_new();
    HbiBuf payload;
    char path[300];
    char* crafted = NULL;
    size_t clen = 0;
    JValue mod = j_value_null();
    JValue main_fn;
    JValue c0;
    JValue c1;
    JValue b;

    j_host_builtins_set(s, J_HOST_SET_CORE);
    memset(&payload, 0, sizeof payload);
    {
        /* pool: #0 "m" #1 "f" #2 fn(consts [#4, #5], RET) #3 module
         *       #4 "fs.read_text" #5 HOST_BUILTIN(#4) #6 HOST_BUILTIN(#4).
         * Hand-crafted same-name duplicate HOST records are structurally
         * legal (contract 3.2) and must converge to one handle. */
        static const unsigned char str_m[5] = {1, 0, 0, 0, 'm'};
        static const unsigned char str_f[5] = {1, 0, 0, 0, 'f'};
        static const unsigned char str_name[16] = {12, 0, 0, 0, 'f', 's',
                                                   '.', 'r', 'e', 'a', 'd',
                                                   '_', 't', 'e', 'x', 't'};
        unsigned char fnr[37];
        unsigned char modr[17];
        unsigned char host[4];
        memset(fnr, 0, sizeof fnr);
        fnr[0] = 1;                          /* name #1 */
        fnr[13] = 2;                         /* const_count = 2 */
        fnr[17] = 5;                         /* const[0] -> HOST rec #5 */
        fnr[21] = 6;                         /* const[1] -> HOST rec #6 */
        fnr[25] = 1;                         /* code_len */
        fnr[29] = 0x00; fnr[30] = 0x00; fnr[31] = 0x00; fnr[32] = 0x14;
        memset(modr, 0, sizeof modr);
        modr[0] = 0x03;
        modr[5] = 1;
        modr[9] = 2;
        hbi_rec(&payload, 0x04, str_m, 5);   /* #0 */
        hbi_rec(&payload, 0x04, str_f, 5);   /* #1 */
        hbi_rec(&payload, 0x0A, fnr, 37);    /* #2 */
        hbi_rec(&payload, 0x09, modr, 17);   /* #3 */
        hbi_rec(&payload, 0x04, str_name, 16); /* #4 */
        host[0] = 4; host[1] = 0; host[2] = 0; host[3] = 0;
        hbi_rec(&payload, 0x0C, host, 4);    /* #5 */
        hbi_rec(&payload, 0x0C, host, 4);    /* #6 */
    }
    hbi_temp_name("_duphost.jbc", path, sizeof path);
    hbi_write_crafted(path, 3u, 1u, 7u, 3u, 0u, 0u, &payload, 1, 0);
    hbi_read_file_bytes(path, &crafted, &clen);
    CHECK_C(j_bc_load(s, crafted, clen, &mod) == JR_OK);
    main_fn = j_vm_module_find_function(s, mod, hbi_str(s, "f"));
    CHECK_C(main_fn.tag == JV_BYTECODE_FN);
    c0 = j_vm_function_const_at(s, main_fn, 0);
    c1 = j_vm_function_const_at(s, main_fn, 1);
    b = j_host_builtin(s, "fs.read_text", 12);
    CHECK_C(c0.tag == JV_FUNCTION && c1.tag == JV_FUNCTION);
    CHECK_C(c0.as.ptr == c1.as.ptr);
    CHECK_C(c0.as.ptr == b.as.ptr);
    remove(path);
    free(crafted);
    free(payload.data);
    j_rt_free(s);
}

/* ---- RN-J-P-10: clocks and the exact u64 -> BigInt split -------------------- */

static void bigint_expect_str(JState* s, JValue v, const char* dec) {
    size_t need = j_bigint_to_str_size(s, v);
    char* buf = (char*)malloc(need);
    CHECK(buf != NULL);
    CHECK_C(j_bigint_to_str(s, v, buf, need) == JR_OK);
    CHECK_C(need == strlen(dec) + 1);
    CHECK_C(memcmp(buf, dec, strlen(dec)) == 0);
    free(buf);
}

static void test_clocks_exact(void) {
    JState* s = j_rt_new();
    static const struct {
        uint64_t v;
        const char* dec;
    } cases[8] = {
        {UINT64_C(0), "0"},
        {UINT64_C(1), "1"},
        {UINT64_C(4294967296), "4294967296"},
        {UINT64_C(9223372036854775807), "9223372036854775807"},
        {UINT64_C(9223372036854775808), "9223372036854775808"},
        {UINT64_C(0xDEADBEEFCAFEBABE), "16045690984503098046"},
        {UINT64_C(18446744073709551615), "18446744073709551615"},
        {UINT64_C(9223372036854775808) + UINT64_C(4294967296), "9223372041149743104"}
    };
    JResult rc;
    size_t i;
    int64_t prev = -1;
    int64_t u;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    for (i = 0; i < 8; ++i) {
        JValue big = j_host_u64_to_bigint(s, cases[i].v);
        CHECK_C(j_value_is_int(big));
        bigint_expect_str(s, big, cases[i].dec);
    }

    /* monotonic property through the binding (10 adjacent samples) */
    for (i = 0; i < 10; ++i) {
        JValue out = call0(s, "time.monotonic_ms", &rc);
        int64_t now;
        CHECK_C(rc == JR_OK && j_value_is_int(out));
        CHECK_C(j_bigint_fits_i64(s, out));
        CHECK_C(j_bigint_to_i64(s, out, &now) == JR_OK);
        CHECK_C(now >= prev);
        prev = now;
    }
    /* unix_ms inside the frozen sanity window */
    {
        JValue out = call0(s, "time.unix_ms", &rc);
        CHECK_C(rc == JR_OK && j_value_is_int(out));
        CHECK_C(j_bigint_to_i64(s, out, &u) == JR_OK);
        CHECK_C(u >= (int64_t)1767225600000);
        CHECK_C(u <= (int64_t)4102444800000);
    }
    j_rt_free(s);
}

/* ---- RN-J-P-13/P-14: process channels --------------------------------------- */

static void test_proc_channels(void) {
    JState* s = j_rt_new();
    const char* argv2[2];
    JResult rc;
    JValue out;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    /* one-shot per-process registration; empty until set */
    argv2[0] = "ga";
    argv2[1] = "gb";
    CHECK(j_process_set_args(2, argv2) == JR_OK);
    out = call0(s, "proc.args", &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, out) == 2);
    {
        JValue a0 = j_array_get(s, out, 0);
        CHECK_C(a0.tag == JV_STRING);
        CHECK_C(j_string_len(s, a0) == 2);
        CHECK_C(memcmp(j_string_data(s, a0), "ga", 2) == 0);
    }
    /* mutation of the returned array does not affect the next call */
    j_array_push(s, out, hbi_str(s, "mutated"));
    out = call0(s, "proc.args", &rc);
    CHECK_C(rc == JR_OK && j_array_len(s, out) == 2);

    hbi_set_env("HBI_GC_EMPTY", "");
    hbi_set_env("HBI_GC_VAL", "x");
    hbi_unset_env("HBI_GC_MISSING");
    out = call1(s, "proc.env", hbi_str(s, "HBI_GC_EMPTY"), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_STRING);
    CHECK_C(j_string_len(s, out) == 0); /* empty value: len-0 string */
    out = call1(s, "proc.env", hbi_str(s, "HBI_GC_MISSING"), &rc);
    CHECK_C(rc == JR_OK && j_value_is_null(out)); /* missing: JV_NULL */

    out = call1(s, "fs.exists", hbi_str(s, "hbi_no_such_exists_probe"),
                &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_BOOL);
    CHECK_C(out.as.b == false); /* missing is a query result, not an error */
    j_rt_free(s);
    hbi_unset_env("HBI_GC_EMPTY");
    hbi_unset_env("HBI_GC_VAL");
}

/* ---- RN-J-GC1: everything under stress; save bytes unchanged ---------------- */

static void test_gc1_stress(void) {
    JState* s = j_rt_new();
    JValue mod;
    JValue consts[2];
    uint32_t code[5];
    JValue fn;
    char* base = NULL;
    char* under_stress = NULL;
    size_t base_len = 0;
    size_t stress_len = 0;
    char t1[64];
    char t2[64];
    char t3[64];
    char t4[64];
    JResult rc;
    JValue out;
    size_t mark;
    JValue s3_parts;
    JValue s3_flat;
    JValue s3_badpart;
    JValue s3_badelem_parts;
    JValue s3_badelem;
    JValue s3_badnonint;
    JValue s3_badnonint_parts;

    hbi_temp_name("_g1a.jbc", t1, sizeof t1);
    hbi_temp_name("_g1b.jbc", t2, sizeof t2);
    hbi_temp_name("_g1c.txt", t3, sizeof t3);
    hbi_temp_name("_g1d.jbc", t4, sizeof t4);

    j_host_builtins_set(s, J_HOST_SET_CORE);
    mark = j_root_mark(s);
    mod = j_vm_module_new(s, hbi_str(s, "stressmod"));
    j_root_push(s, &mod);
    consts[0] = hbi_builtin(s, "bc.save_file");
    consts[1] = hbi_str(s, t4);
    /* the run-time form actually calls the save from a bytecode frame */
    code[0] = hbi_enc(JO_LOAD_CONST, 0);
    code[1] = hbi_enc(JO_LOAD_CONST, 1);
    code[2] = hbi_enc(JO_CALL, 1);
    code[3] = hbi_enc(JO_POP, 0);
    code[4] = hbi_enc(JO_RET, 0);
    CHECK(j_vm_function_new(s, hbi_str(s, "main"), 0, 0, consts, 2, code,
                            5, &fn) == JR_OK);
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    CHECK(j_bc_save_file(s, mod, t1, strlen(t1)) == JR_OK);
    hbi_read_file_bytes(t1, &base, &base_len);

    /* 鎼?0 byte-sequence fixtures, built and rooted before stress turns on. */
    {
        static const unsigned char raw0[2] = {0x00u, 0xFFu};
        static const unsigned char raw1[2] = {0x80u, 0x01u};
        static const unsigned char flat4[4] = {0x00u, 0xFFu, 0x80u, 0x01u};
        JValue inner0 = hbi_byte_arr(s, raw0, 2u);
        JValue inner1 = hbi_byte_arr(s, raw1, 2u);
        JValue badelem_inner = hbi_byte_arr(s, raw0, 2u);
        s3_parts = j_array_new(s);
        j_array_push(s, s3_parts, inner0);
        j_array_push(s, s3_parts, j_array_new(s));
        j_array_push(s, s3_parts, inner1);
        s3_flat = hbi_byte_arr(s, flat4, 4u);
        s3_badpart = j_array_new(s);
        j_array_push(s, s3_badpart, hbi_byte_arr(s, raw0, 2u));
        j_array_push(s, s3_badpart, j_bigint_from_i64(s, 99));
        j_array_push(s, badelem_inner, j_bigint_from_i64(s, 256));
        s3_badelem_parts = j_array_new(s);
        j_array_push(s, s3_badelem_parts, badelem_inner);
        s3_badelem = hbi_byte_arr(s, raw0, 2u);
        j_array_push(s, s3_badelem, j_bigint_from_i64(s, 256));
        s3_badnonint = hbi_byte_arr(s, raw0, 2u);
        j_array_push(s, s3_badnonint, j_value_bool(true));
        s3_badnonint_parts = j_array_new(s);
        j_array_push(s, s3_badnonint_parts, s3_badnonint);
        j_root_push(s, &s3_parts);
        j_root_push(s, &s3_flat);
        j_root_push(s, &s3_badpart);
        j_root_push(s, &s3_badelem_parts);
        j_root_push(s, &s3_badelem);
        j_root_push(s, &s3_badnonint);
        j_root_push(s, &s3_badnonint_parts);
    }
    j_gc_set_stress(s, true);
    /* success + failure paths of every builtin group under stress */
    /* fs.write_text through the bridge (2 args): */
    {
        JValue fnw = hbi_builtin(s, "fs.write_text");
        JValue args[2];
        JValue o2 = j_value_null();
        JResult wrc;
        size_t amark = j_root_mark(s);
        args[0] = hbi_str(s, t3);
        j_root_push(s, &args[0]); /* stress: stack slots are not scanned */
        args[1] = hbi_str(s, "written-under-stress");
        j_root_push(s, &args[1]);
        wrc = j_function_call(s, fnw, args, 2, &o2);
        j_root_restore(s, amark);
        CHECK_C(wrc == JR_OK);
    }
    out = call1(s, "fs.read_text", hbi_str(s, t3), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_STRING);
    CHECK_C(j_string_len(s, out) == strlen("written-under-stress"));
    CHECK_C(memcmp(j_string_data(s, out), "written-under-stress",
                   strlen("written-under-stress")) == 0);
    out = call1(s, "fs.exists", hbi_str(s, t3), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_BOOL && out.as.b);
    out = call1(s, "fs.is_dir", hbi_str(s, "."), &rc);
    CHECK_C(rc == JR_OK && out.as.b);
    out = call1(s, "fs.list_dir", hbi_str(s, "."), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_ARRAY);
    {
        JValue fne = hbi_builtin(s, "stdout.write");
        JValue o2 = j_value_null();
        j_io_set_stdout_sink(s, hbi_sink, NULL);
        sink_reset();
        CHECK_C(j_function_call(s, fne, NULL, 0, &o2) == JR_ERR_ARITY);
        {
            JValue a[1];
            size_t am = j_root_mark(s);
            a[0] = hbi_str(s, "s");
            j_root_push(s, &a[0]);
            CHECK_C(j_function_call(s, fne, a, 1, &o2) == JR_OK);
            j_root_restore(s, am);
        }
        CHECK_C(j_function_call(s, hbi_builtin(s, "stdout.flush"), NULL, 0,
                                &o2) == JR_OK);
        {
            JValue a[1];
            size_t am = j_root_mark(s);
            a[0] = hbi_str(s, "e");
            j_root_push(s, &a[0]);
            /* stderr.write first use: the registry allocation must not
             * collect the unrooted argument (stress) */
            CHECK_C(j_function_call(s, hbi_builtin(s, "stderr.write"), a, 1,
                                    &o2) == JR_OK);
            j_root_restore(s, am);
        }
        CHECK_C(j_function_call(s, hbi_builtin(s, "stderr.flush"), NULL, 0,
                                &o2) == JR_OK);
        j_io_set_stdout_sink(s, NULL, NULL);
        j_io_set_stderr_sink(s, NULL, NULL);
    }
    out = call0(s, "proc.args", &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_ARRAY);
    out = call1(s, "proc.env", hbi_str(s, "PATH"), &rc);
    CHECK_C(rc == JR_OK); /* PATH exists on Windows and POSIX */
    out = call0(s, "time.monotonic_ms", &rc);
        CHECK_C(rc == JR_OK && j_value_is_int(out));
    out = call0(s, "time.unix_ms", &rc);
        CHECK_C(rc == JR_OK && j_value_is_int(out));
    /* failure paths under stress */
    expect_thrown(s, "fs.read_text", hbi_str(s, "hbi_g1_missing"),
                  "HostNotFound", "fs.read_text: not-found");
    expect_thrown(s, "fs.read_text", hbi_str(s, ""), "HostBadArg",
                  "fs.read_text: bad-arg");
    /* Appended stage-2 builtins under stress: str.utf8_bytes grows a fresh
     * Array[int] (one BigInt per UTF-8 byte) while every allocation triggers
     * a collection; num.float_bits grows its fixed 8-byte array the same
     * way.  Internal tag/arity channels keep *out untouched. */
    {
        static const unsigned char utf8_want[9] = {
            0x61u, 0xE4u, 0xB8u, 0xADu, 0xF0u, 0x9Fu, 0x98u, 0x80u, 0x62u
        };
        static const unsigned char bits_want[8] = {
            0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0xF8u, 0x3Fu
        };
        static const unsigned char negzero_want[8] = {
            0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x80u
        };
        JValue sarr = call1(s, "str.utf8_bytes",
                            hbi_str(s, "a\xE4\xB8\xAD\xF0\x9F\x98\x80" "b"), &rc);
        CHECK_C(rc == JR_OK);
        expect_byte_array(s, sarr, utf8_want, 9u);
        sarr = call1(s, "num.float_bits", j_value_float(1.5), &rc);
        CHECK_C(rc == JR_OK);
        expect_byte_array(s, sarr, bits_want, 8u);
        sarr = call1(s, "num.float_bits", j_value_float(-0.0), &rc);
        CHECK_C(rc == JR_OK);
        expect_byte_array(s, sarr, negzero_want, 8u);
        {
            JValue badstr = j_value_bool(true);
            JValue badnum = hbi_str(s, "1.5");
            JValue args1[1];
            JValue args2[2];
            JValue o2 = j_value_float(777.25);
            args1[0] = badstr;
            CHECK_C(j_function_call(s, hbi_builtin(s, "str.utf8_bytes"), args1,
                                    1, &o2) == JR_ERR_BAD_TAG);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 777.25);
            args1[0] = badnum;
            CHECK_C(j_function_call(s, hbi_builtin(s, "num.float_bits"), args1,
                                    1, &o2) == JR_ERR_BAD_TAG);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 777.25);
            CHECK_C(j_function_call(s, hbi_builtin(s, "str.utf8_bytes"), NULL,
                                    0, &o2) == JR_ERR_ARITY);
            CHECK_C(j_function_call(s, hbi_builtin(s, "num.float_bits"), NULL,
                                    0, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 777.25);
            args2[0] = badstr;
            args2[1] = j_value_float(1.0);
            CHECK_C(j_function_call(s, hbi_builtin(s, "str.utf8_bytes"),
                                    args2, 2, &o2) == JR_ERR_ARITY);
            CHECK_C(j_function_call(s, hbi_builtin(s, "num.float_bits"),
                                    args2, 2, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 777.25);
        }
    }
    /* Appended 鎼?0 builtins under stress: bytes.concat grows a fresh
     * Array[int] (one BigInt per flattened byte) while every allocation
     * triggers a collection; bytes.fnv1a64 allocates only its unsigned
     * BigInt result.  Thrown HostBadArg/HostRange and internal tag/arity
     * channels are covered too. */
    {
        static const unsigned char cat_want[4] = {
            0x00u, 0xFFu, 0x80u, 0x01u
        };
        static const unsigned char cat_want8[8] = {
            0x00u, 0xFFu, 0x80u, 0x01u, 0x00u, 0xFFu, 0x80u, 0x01u
        };
        JValue sarr = call1(s, "bytes.concat", s3_parts, &rc);
        CHECK_C(rc == JR_OK);
        expect_byte_array(s, sarr, cat_want, 4u);
        {
            JValue first = sarr;
            j_root_push(s, &first); /* freshly returned array is the next part */
            JValue outer = j_array_new(s);
            j_array_push(s, outer, first);
            j_array_push(s, outer, first);
            sarr = call1(s, "bytes.concat", outer, &rc);
            CHECK_C(rc == JR_OK);
            expect_byte_array(s, sarr, cat_want8, 8u);
        }
        sarr = call1(s, "bytes.concat", j_array_new(s), &rc);
        CHECK_C(rc == JR_OK && sarr.tag == JV_ARRAY &&
                j_array_len(s, sarr) == 0u);
        sarr = call1(s, "bytes.fnv1a64", s3_flat, &rc);
        CHECK_C(rc == JR_OK);
        bigint_expect_str(s, sarr, "15593065530320791699");
        sarr = call1(s, "bytes.fnv1a64", j_array_new(s), &rc);
        CHECK_C(rc == JR_OK);
        bigint_expect_str(s, sarr, "14695981039346656037");
        expect_thrown(s, "bytes.concat", s3_badpart, "HostBadArg",
                      "bytes.concat: bad-arg");
        expect_thrown(s, "bytes.concat", s3_badelem_parts, "HostRange",
                      "bytes.concat: range");
        expect_thrown(s, "bytes.concat", s3_badnonint_parts, "HostBadArg",
                      "bytes.concat: bad-arg");
        expect_thrown(s, "bytes.fnv1a64", s3_badnonint, "HostBadArg",
                      "bytes.fnv1a64: bad-arg");
        expect_thrown(s, "bytes.fnv1a64", s3_badelem, "HostRange",
                      "bytes.fnv1a64: range");
        {
            JValue bad = j_value_bool(true);
            JValue o2 = j_value_float(777.25);
            JValue h = hbi_builtin(s, "bytes.concat");
            CHECK_C(j_function_call(s, h, &bad, 1, &o2) == JR_ERR_BAD_TAG);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 777.25);
            CHECK_C(j_function_call(s, h, NULL, 0, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 777.25);
            h = hbi_builtin(s, "bytes.fnv1a64");
            CHECK_C(j_function_call(s, h, &bad, 1, &o2) == JR_ERR_BAD_TAG);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 777.25);
            CHECK_C(j_function_call(s, h, NULL, 0, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 777.25);
        }
    }
    /* bc.save_file under stress: same bytes as the unstressed save */
    CHECK_C(j_bc_save_file(s, mod, t2, strlen(t2)) == JR_OK);
    hbi_read_file_bytes(t2, &under_stress, &stress_len);
    CHECK_C(stress_len == base_len);
    CHECK_C(memcmp(under_stress, base, base_len) == 0);
    /* and through the bridge from a bytecode frame */
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    hbi_read_file_bytes(t4, &under_stress, &stress_len);
    CHECK_C(stress_len == base_len);
    CHECK_C(memcmp(under_stress, base, base_len) == 0);
    j_gc_set_stress(s, false);

    remove(t1);
    remove(t2);
    remove(t3);
    remove(t4);
    free(base);
    free(under_stress);
    j_root_restore(s, mark);
    j_rt_free(s);
}

/* ---- RN-J-GC2/GC4: registry rooting and lazy-once classes ------------------- */

static void test_gc2_registry_root(void) {
    JState* s = j_rt_new();
    static const char* const names[152] = {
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
        /* Runtime Foundations std.json rows: ids 101..112. */
        "json.parse", "json.is_valid", "json.stringify", "json.stringify_pretty",
        "json.kind", "json.is_null", "json.as_bool", "json.as_int",
        "json.as_float", "json.as_string", "json.as_array", "json.as_object",
        /* Runtime Foundations std.process rows: ids 113..114. */
        "proc.run", "proc.run_bytes",
        /* Runtime Foundations std.path rows: ids 115..123. */
        "path.join", "path.normalize", "path.basename", "path.dirname",
        "path.extname", "path.stem", "path.is_absolute", "path.relative",
        "path.separator",
        /* Runtime Foundations std.fs extension rows: ids 124..129. */
        "fs.temp_dir", "fs.temp_file", "fs.temp_directory", "fs.walk",
        "fs.copy_file", "fs.copy_tree",
        /* Runtime Foundations std.log rows: ids 130..139. */
        "log.default_logger", "log.create", "log.set_level", "log.log",
        "log.trace", "log.debug", "log.info", "log.warn", "log.error",
        "log.close",
        /* Runtime Foundations std.random rows: ids 140..148. */
        "random.seed", "random.randomize", "random.next_u64",
        "random.next_int", "random.next_range", "random.next_float",
        "random.next_bool", "random.choice", "random.shuffle",
        /* async v1 append-only rows: ids 149..152. */
        "async.new_task", "async.try_start", "async.sleep", "async.yield_now"
    };
    static const char* const classes[9] = {
        "HostError", "HostNotFound", "HostIO", "HostBadArg", "HostRange",
        "HostInvalidUtf8", "HostBadState", "HostUnserializable",
        "AssertionError"
    };
    JValue handles[152];
    JValue cls[9];
    size_t count_before;
    size_t count_after;
    size_t i;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    for (i = 0; i < 152; ++i) {
        handles[i] = j_host_builtin(s, names[i], strlen(names[i]));
    }
    for (i = 0; i < 9; ++i) {
        cls[i] = j_host_bind_class(s, classes[i], strlen(classes[i]));
        CHECK_C(cls[i].tag == JV_OBJECT);
    }
    /* No other references: heavy churn, then collect.  The registry holds
     * every binding and class (contract 7 registry rooting). */
    {
        size_t k;
        for (k = 0; k < 50; ++k) {
            JValue garbage = j_array_new(s);
            j_array_push(s, garbage, j_bigint_from_i64(s, (int64_t)k));
        }
    }
    j_gc_collect(s);
    count_before = j_gc_object_count(s);
    j_gc_collect(s);
    count_after = j_gc_object_count(s);
    CHECK_C(count_before == count_after); /* only registry objects remain */
    for (i = 0; i < 152; ++i) {
        CHECK_C(j_host_builtin(s, names[i], strlen(names[i])).as.ptr ==
                handles[i].as.ptr);
    }
    for (i = 0; i < 9; ++i) {
        CHECK_C(j_host_bind_class(s, classes[i], strlen(classes[i]))
                    .as.ptr == cls[i].as.ptr);
    }
    /* HostError identity: base of every concrete class */
    for (i = 1; i < 9; ++i) {
        CHECK_C(j_class_base(s, cls[i]).as.ptr == cls[0].as.ptr);
        CHECK_C(j_class_is_kind(s, cls[i], cls[0]));
    }
    CHECK_C(j_value_is_null(j_class_base(s, cls[0])));
    /* j_rt_free releases the registry: no crash/double-free */
    j_rt_free(s);
}

static void test_gc4_lazy_once(void) {
    /* throw-first: first failure creates binding + classes + message +
     * throwable; every later failure adds exactly message + throwable. */
    JState* s = j_rt_new();
    size_t c0;
    size_t d1;
    size_t d2;
    size_t d3;
    JResult rc;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    c0 = j_gc_object_count(s);
    (void)call1(s, "fs.read_text", hbi_str(s, "hbi_gc4_missing"), &rc);
    CHECK_C(rc == JR_ERR_THROWN);
    d1 = j_gc_object_count(s) - c0;
    CHECK_C(d1 >= 4); /* binding+name, class(es)+names, msg, throwable */
    (void)call1(s, "fs.read_text", hbi_str(s, "hbi_gc4_missing"), &rc);
    d2 = j_gc_object_count(s) - c0 - d1;
    /* per repeated failure: 1 arg path string + 1 message + 1 throwable
     * (no NEW class/binding objects: lazy creation happens once, GC4) */
    CHECK_C(d2 == 3);
    (void)call1(s, "fs.read_text", hbi_str(s, "hbi_gc4_missing2"), &rc);
    d3 = j_gc_object_count(s) - c0 - d1 - d2;
    CHECK_C(d3 == 3);
    j_rt_free(s);

    /* bind-first order reaches the same total creation count */
    {
        JState* s2 = j_rt_new();
        size_t b0;
        size_t db;
        size_t dt;
        JResult rc2;
        j_host_builtins_set(s2, J_HOST_SET_CORE);
        b0 = j_gc_object_count(s2);
        CHECK_C(j_host_bind_class(s2, "HostNotFound", 12).tag == JV_OBJECT);
        db = j_gc_object_count(s2) - b0;
        CHECK_C(db >= 2); /* class + class-name string */
        (void)call1(s2, "fs.read_text", hbi_str(s2, "hbi_gc4_missing"),
                    &rc2);
        CHECK_C(rc2 == JR_ERR_THROWN);
        dt = j_gc_object_count(s2) - b0;
        CHECK_C(dt == d1); /* identical total to the throw-first order */
        j_rt_free(s2);
    }
}

/* ---- RN-J-GC3: churn >= 5000 with multi-JState alternation ------------------ */

static void test_gc3_churn(void) {
    enum { ROUNDS = 5100, SLOTS = 3 };
    struct {
        JState* s;
        JValue mod;
        JValue b_exists;
        size_t mark;
    } slot[SLOTS];
    size_t i;
    int round;
    memset(slot, 0, sizeof slot);
    for (round = 0; round < ROUNDS; ++round) {
        size_t idx = (size_t)round % SLOTS;
        JResult rc;
        if (slot[idx].s == NULL) {
            JValue consts[1];
            uint32_t code[1];
            JValue fn;
            slot[idx].s = j_rt_new();
            CHECK(slot[idx].s != NULL);
            j_host_builtins_set(slot[idx].s, J_HOST_SET_CORE);
            slot[idx].mark = j_root_mark(slot[idx].s);
            slot[idx].mod = j_vm_module_new(slot[idx].s,
                                            hbi_str(slot[idx].s, "churn"));
            j_root_push(slot[idx].s, &slot[idx].mod);
            consts[0] = hbi_builtin(slot[idx].s, "fs.exists");
            code[0] = hbi_enc(JO_RET, 0);
            CHECK(j_vm_function_new(slot[idx].s, hbi_str(slot[idx].s, "f"),
                                    0, 0, consts, 1, code, 1,
                                    &fn) == JR_OK);
            j_vm_function_set_home(slot[idx].s, fn, slot[idx].mod);
            CHECK(j_vm_module_add_function(slot[idx].s, slot[idx].mod,
                                           fn) == JR_OK);
            slot[idx].b_exists = hbi_builtin(slot[idx].s, "fs.exists");
        }
        /* bind -> call -> catch -> save every round */
        {
            JValue b = j_host_builtin(slot[idx].s, "fs.exists", 9);
            JValue args[1];
            JValue o = j_value_null();
            CHECK_C(b.as.ptr == slot[idx].b_exists.as.ptr); /* identity */
            args[0] = hbi_str(slot[idx].s, "hbi_churn_missing");
            CHECK_C(j_function_call(slot[idx].s, b, args, 1, &o) == JR_OK);
            CHECK_C(o.tag == JV_BOOL && o.as.b == false);
            o = j_value_null();
            (void)call1(slot[idx].s, "fs.read_text",
                        hbi_str(slot[idx].s, "hbi_churn_missing"), &rc);
            CHECK_C(rc == JR_ERR_THROWN);
            CHECK_C(j_bc_save_file(slot[idx].s, slot[idx].mod,
                                   "hbi_churn_save.jbc",
                                   strlen("hbi_churn_save.jbc")) == JR_OK);
        }
        if (round % 7 == 6) {
            j_root_restore(slot[idx].s, slot[idx].mark);
            j_gc_collect(slot[idx].s);
            j_rt_free(slot[idx].s);
            memset(&slot[idx], 0, sizeof slot[idx]);
        }
    }
    for (i = 0; i < SLOTS; ++i) {
        if (slot[i].s != NULL) {
            j_root_restore(slot[i].s, slot[i].mark);
            j_rt_free(slot[i].s);
        }
    }
    remove("hbi_churn_save.jbc");
    g_checks++;
}

/* ---- RN-J-GC5: resource boundaries under stress ------------------------------ */

static void test_gc5_resources(void) {
    JState* s = j_rt_new();
    char dir[64];
    char inner[160];
    char big[64];
    char saveout[64];
    char* base = NULL;
    char* product = NULL;
    size_t base_len = 0;
    size_t product_len = 0;
    JResult rc;
    JValue out;
    size_t i;
    size_t mark;

    hbi_temp_name("_g5d", dir, sizeof dir);
    hbi_temp_name("_g5big.bin", big, sizeof big);
    hbi_temp_name("_g5out.jbc", saveout, sizeof saveout);
    hbi_mkdir(dir);
    {
        JState* w = j_rt_new();
        char one[2];
        CHECK(w != NULL);
        one[1] = '\0';
        for (i = 0; i < 1000; ++i) {
            one[0] = (char)('a' + (char)(i % 26));
            CHECK(snprintf(inner, sizeof inner, "%s\\f%04u.txt", dir,
                           (unsigned)i) >= 0);
#if !defined(_WIN32)
            CHECK(snprintf(inner, sizeof inner, "%s/f%04u.txt", dir,
                           (unsigned)i) >= 0);
#endif
            CHECK(j_fs_write_file(w, inner, strlen(inner), one, 1) ==
                  JR_OK);
        }
        {
            char* junk = (char*)malloc((size_t)1 << 24);
            CHECK(junk != NULL);
            memset(junk, 'C', (size_t)1 << 24);
            CHECK(j_fs_write_file(w, big, strlen(big), junk,
                                  (size_t)1 << 24) == JR_OK);
            free(junk);
        }
        j_rt_free(w);
    }

    j_host_builtins_set(s, J_HOST_SET_CORE);
    mark = j_root_mark(s);
    j_gc_set_stress(s, true);
    /* 1000-entry list_dir through the binding */
    out = call1(s, "fs.list_dir", hbi_str(s, dir), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, out) == 1000);
    /* exact 16 MiB read under stress */
    out = call1(s, "fs.read_text", hbi_str(s, big), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_STRING);
    CHECK_C(j_string_len(s, out) == ((size_t)1 << 24));
    j_gc_set_stress(s, false);

    /* bc.save_file from a nested bytecode frame (3 call levels) */
    {
        JValue mod = j_vm_module_new(s, hbi_str(s, "deepmod"));
        JValue consts_l[2];
        JValue consts_m[1];
        JValue consts_main[1];
        uint32_t code_l[5];
        uint32_t code_m[4];
        uint32_t code_main[4];
        JValue leaf;
        JValue mid;
        JValue mainf;
        j_root_push(s, &mod);
        consts_l[0] = hbi_builtin(s, "bc.save_file");
        consts_l[1] = hbi_str(s, saveout);
        code_l[0] = hbi_enc(JO_LOAD_CONST, 0);
        code_l[1] = hbi_enc(JO_LOAD_CONST, 1);
        code_l[2] = hbi_enc(JO_CALL, 1);
        code_l[3] = hbi_enc(JO_POP, 0);
        code_l[4] = hbi_enc(JO_RET, 0);
        CHECK(j_vm_function_new(s, hbi_str(s, "leaf"), 0, 0, consts_l, 2,
                                code_l, 5, &leaf) == JR_OK);
        j_vm_function_set_home(s, leaf, mod);
        CHECK(j_vm_module_add_function(s, mod, leaf) == JR_OK);
        consts_m[0] = leaf;
        code_m[0] = hbi_enc(JO_LOAD_CONST, 0);
        code_m[1] = hbi_enc(JO_CALL, 0);
        code_m[2] = hbi_enc(JO_POP, 0);
        code_m[3] = hbi_enc(JO_RET, 0);
        CHECK(j_vm_function_new(s, hbi_str(s, "mid"), 0, 0, consts_m, 1,
                                code_m, 4, &mid) == JR_OK);
        j_vm_function_set_home(s, mid, mod);
        CHECK(j_vm_module_add_function(s, mod, mid) == JR_OK);
        consts_main[0] = mid;
        code_main[0] = hbi_enc(JO_LOAD_CONST, 0);
        code_main[1] = hbi_enc(JO_CALL, 0);
        code_main[2] = hbi_enc(JO_POP, 0);
        code_main[3] = hbi_enc(JO_RET, 0);
        CHECK(j_vm_function_new(s, hbi_str(s, "main"), 0, 0, consts_main, 1,
                                code_main, 4, &mainf) == JR_OK);
        j_vm_function_set_home(s, mainf, mod);
        CHECK(j_vm_module_add_function(s, mod, mainf) == JR_OK);
        /* base bytes from a direct save */
        CHECK(j_bc_save_file(s, mod, "hbi_g5base.jbc",
                             strlen("hbi_g5base.jbc")) == JR_OK);
        hbi_read_file_bytes("hbi_g5base.jbc", &base, &base_len);
        /* the nested frame saves the same home module */
        CHECK_C(j_vm_run(s, mainf, NULL, 0, &out) == JR_OK);
        hbi_read_file_bytes(saveout, &product, &product_len);
        CHECK_C(product_len == base_len);
        CHECK_C(memcmp(product, base, base_len) == 0);
        j_root_restore(s, mark);
    }

    {
        JState* w = j_rt_new();
        CHECK(w != NULL);
        for (i = 0; i < 1000; ++i) {
            CHECK(snprintf(inner, sizeof inner, "%s\\f%04u.txt", dir,
                           (unsigned)i) >= 0);
#if !defined(_WIN32)
            CHECK(snprintf(inner, sizeof inner, "%s/f%04u.txt", dir,
                           (unsigned)i) >= 0);
#endif
            remove(inner);
        }
        j_rt_free(w);
    }
    hbi_rmdir(dir);
    remove(big);
    remove(saveout);
    remove("hbi_g5base.jbc");
    free(base);
    free(product);
    j_rt_free(s);
}

/* ---- P-13 in-process: HOST refs in the ex table (loaded module) ------------- */

static void test_ex_hostclass_capture(void) {
    JState* s = j_rt_new();
    char* img = NULL;
    size_t len = 0;
    JValue mod = j_value_null();
    JValue catcher;
    JValue out = j_value_null();
    j_host_builtins_set(s, J_HOST_SET_CORE);
    {
        /* builder module: catcher with except (HostNotFound) around a
         * failing read; saved + reloaded so the ex cls_const resolves
         * through a HOST_CLASS record (contract 3.3 L7 / P-13). */
        JValue mod1;
        JValue consts[3];
        uint32_t code[6];
        JValue fn;
        JVmExEntry ex[1];
        JValue cls;
        size_t mark = j_root_mark(s);
        mod1 = j_vm_module_new(s, hbi_str(s, "exmod"));
        j_root_push(s, &mod1);
        cls = j_host_bind_class(s, "HostNotFound", 12);
        j_root_push(s, &cls);
        consts[0] = hbi_builtin(s, "fs.read_text");
        consts[1] = hbi_str(s, "hbi_ex_missing");
        consts[2] = cls;
        code[0] = hbi_enc(JO_LOAD_CONST, 0);
        code[1] = hbi_enc(JO_LOAD_CONST, 1);
        code[2] = hbi_enc(JO_CALL, 1);
        code[3] = hbi_enc(JO_STORE_LOCAL, 0); /* handler */
        code[4] = hbi_enc(JO_RET, 0);
        code[5] = hbi_enc(JO_RET, 0);
        CHECK(j_vm_function_new(s, hbi_str(s, "catcher"), 0, 1, consts, 3,
                                code, 6, &fn) == JR_OK);
        ex[0].start = 0;
        ex[0].end = 3;
        ex[0].handler = 3;
        ex[0].kind = (uint32_t)JVX_EXCEPT;
        ex[0].cls_const = 2;
        j_vm_function_set_ex_table(s, fn, ex, 1);
        j_vm_function_set_home(s, fn, mod1);
        CHECK(j_vm_module_add_function(s, mod1, fn) == JR_OK);
        CHECK(j_bc_save(s, mod1, &img, &len) == JR_OK);
        CHECK_C(hbi_rd_u32((const unsigned char*)img + 8) == 3u);
        j_root_restore(s, mark);
    }
    CHECK_C(j_bc_load(s, img, len, &mod) == JR_OK);
    catcher = j_vm_module_find_function(s, mod, hbi_str(s, "catcher"));
    CHECK_C(catcher.tag == JV_BYTECODE_FN);
    /* the loaded HostNotFound class capture works end to end */
    CHECK_C(j_vm_run(s, catcher, NULL, 0, &out) == JR_OK);
    j_bc_free(img);
    j_rt_free(s);
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    /* Any unexpected abort in the main process must fail fast instead of
     * raising the Debug CRT dialog (precedent: main-repo test mains). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc >= 2 && strncmp(argv[1], "--self-abort:", 13) == 0) {
        self_abort_dispatch(argv[1] + 13);
        return 2; /* unreachable for known modes */
    }
    hbi_init(argc, argv);
    test_core_table_anchors();
    test_registry();
    test_registry_aborts();
    test_bridge_errors();
    test_save_bridge_states();
    test_load_binding();
    test_format_and_roundtrip();
    test_duplicate_records();
    test_clocks_exact();
    test_proc_channels();
    test_gc1_stress();
    test_gc2_registry_root();
    test_gc4_lazy_once();
    test_gc3_churn();
    test_gc5_resources();
    test_ex_hostclass_capture();
    return hbi_report("hbi gc");
}
