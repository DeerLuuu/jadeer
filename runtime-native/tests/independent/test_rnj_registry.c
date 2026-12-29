/* Independent RN-J verification: registry unit layer — frozen core table
 * and Host class names per field, set-once semantics, binding identity,
 * byte-exact lookup, and the abort-class discipline violations
 * (contract docs/JADEER_HOST_BUILTINS_CONTRACT.md 2/12, RN-J-P-01,
 * RN-J-N-01). */
#include "rnj_check.h"

/* Abort fixture: j_host_builtins_set while a VM run is active
 * (contract 2.5 violation -> abort inside the callback). */
static JResult cb_set_during_run(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args;
    (void)argc;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    *out = j_value_null();
    return JR_OK;
}

int main(int argc, char** argv) {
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
        /* Runtime Foundations std.fs extension rows: Appendix A ids 124..129. */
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
    static const char* const cls_names[9] = {
        "HostError", "HostNotFound", "HostIO", "HostBadArg", "HostRange",
        "HostInvalidUtf8", "HostBadState", "HostUnserializable",
        "AssertionError"
    };
    static const char* const abort_modes[4] = {
        "--abort=second-set", "--abort=during-run", "--abort=bad-domain",
        "--abort=null-lookup"
    };
    JState* s;
    size_t i;
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif

    /* per-field core table anchors (strings cannot be static-asserted) */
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
        CHECK_C(strcmp(j_host_class_names[i], cls_names[i]) == 0);
    }

    /* unconfigured == NONE (contract 2.5: calloc zero-init is a valid
     * start); both reject every lookup */
    s = j_rt_new();
    CHECK_C(j_host_builtin(s, "fs.read_text", 12).tag == JV_NULL);
    j_host_builtins_set(s, J_HOST_SET_NONE);
    CHECK_C(j_host_builtin(s, "fs.read_text", 12).tag == JV_NULL);
    CHECK_C(j_host_bind_class(s, "HostError", 9).tag == JV_NULL);
    CHECK_C(j_host_builtin_exists(s, "fs.read_text", 12) == false);
    j_rt_free(s);

    /* CORE: every name binds once, identity-stable, descriptor-backed */
    s = j_rt_new();
    j_host_builtins_set(s, J_HOST_SET_CORE);
    {
        JState* other = j_rt_new();
        j_host_builtins_set(other, J_HOST_SET_CORE);
    for (i = 0; i < 152; ++i) {
            JValue h1 = rnj_bind(s, want[i].name);
            JValue h2 = rnj_bind(s, want[i].name);
            JValue nm;
            CHECK_C(h2.as.ptr == h1.as.ptr);
            CHECK_C(j_function_arity(s, h1) == want[i].arity);
            CHECK_C(j_function_is_variadic(s, h1) == want[i].variadic);
            nm = j_function_name(s, h1);
            CHECK_C(j_string_len(s, nm) == strlen(want[i].name));
            CHECK_C(memcmp(j_string_data(s, nm), want[i].name,
                           strlen(want[i].name)) == 0);
            /* bindings are per JState: another state binds a new object */
            CHECK_C(rnj_bind(other, want[i].name).as.ptr != h1.as.ptr);
        }
        /* byte-exact matching: every near-miss stays a miss */
        CHECK_C(j_host_builtin(s, "fs.read_tex", 10).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "fs.read_textx", 13).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "FS.READ_TEXT", 12).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "fs.read\0text", 12).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "str.le", 6).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "str.lenn", 8).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "STR.LEN", 7).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "str.from_intx", 13).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "str.utf8_byte", 13).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "str.utf8_bytess", 15).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "STR.UTF8_BYTES", 14).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "num.float_bit", 13).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "num.float_bitss", 15).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "NUM.FLOAT_BITS", 14).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "str.utf8_bytes", 14).tag != JV_NULL);
        CHECK_C(j_host_builtin(s, "num.float_bits", 14).tag != JV_NULL);
        CHECK_C(j_host_builtin(s, "bytes.conca", 11).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "bytes.concatx", 13).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "BYTES.CONCAT", 12).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "bytes.fnv1a6", 12).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "bytes.fnv1a645", 14).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "BYTES.FNV1A64", 13).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "bytes.concat", 12).tag != JV_NULL);
        CHECK_C(j_host_builtin(s, "bytes.fnv1a64", 13).tag != JV_NULL);
        CHECK_C(j_host_builtin(s, "", 0).tag == JV_NULL);
        CHECK_C(j_host_builtin(s, "fs.read_text", 0).tag == JV_NULL);
        j_rt_free(other);
    }
    /* Host classes: identity-stable, frozen base chain (contract 2.4) */
    {
        JValue herr = rnj_bind_cls(s, "HostError");
        CHECK_C(j_value_is_null(j_class_base(s, herr)));
        for (i = 1; i < 9; ++i) {
            JValue c = rnj_bind_cls(s, cls_names[i]);
            JValue nm;
            CHECK_C(j_class_base(s, c).as.ptr == herr.as.ptr);
            CHECK_C(j_class_is_kind(s, c, herr));
            nm = j_class_name(s, c);
            CHECK_C(j_string_len(s, nm) == strlen(cls_names[i]));
            CHECK_C(memcmp(j_string_data(s, nm), cls_names[i],
                           strlen(cls_names[i])) == 0);
        }
    }
    j_rt_free(s);

    /* abort-class violations run in children (rnd_check.h pattern) */
    if (argc >= 2 && strncmp(argv[1], "--abort=", 8) == 0) {
        const char* mode = argv[1] + 8;
        if (strcmp(mode, "second-set") == 0) {
            JState* a = j_rt_new();
            j_host_builtins_set(a, J_HOST_SET_CORE);
            j_host_builtins_set(a, J_HOST_SET_NONE);
            CHECK(0);
        } else if (strcmp(mode, "during-run") == 0) {
            /* set during an active VM run aborts (contract 2.5) */
            JState* a = j_rt_new();
            JValue cb = j_function_new(a, j_value_null(), 0, false,
                                       cb_set_during_run);
            JValue consts[1];
            uint32_t code[3];
            JValue fn;
            JValue out = j_value_null();
            consts[0] = cb;
            code[0] = rnj_u(JO_LOAD_CONST, 0);
            code[1] = rnj_u(JO_CALL, 0);
            code[2] = rnj_u(JO_POP, 0);
            CHECK(j_vm_function_new(a, j_value_null(), 0, 0, consts, 1,
                                    code, 3, &fn) == JR_OK);
            CHECK(j_vm_validate(a, fn) == JR_OK);
            (void)j_vm_run(a, fn, NULL, 0, &out);
            CHECK(0);
        } else if (strcmp(mode, "bad-domain") == 0) {
            JState* a = j_rt_new();
            j_host_builtins_set(a, (JHostBuiltinSet)9);
            CHECK(0);
        } else if (strcmp(mode, "null-lookup") == 0) {
            (void)j_host_builtin(NULL, "x", 1);
            CHECK(0);
        }
        fprintf(stderr, "rnj registry: unknown abort mode '%s'\n", mode);
        exit(2);
    }
    rnj_expect_aborts(argv[0], abort_modes, 4, "registry");

    return rnj_report("rnj registry");
}
