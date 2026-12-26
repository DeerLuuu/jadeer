/* Independent RN-J verification: GC/stress unit layer 鈥?every builtin
 * group success and failure path under stress collection, registry
 * rooting and identity across churn, lazy Host-class creation counted
 * exactly once, >=5000-round multi-JState churn with save, and the
 * resource boundaries (contract
 * docs/JADEER_HOST_BUILTINS_CONTRACT.md 7/12, RN-J-GC1..GC5). */
#include "rnj_check.h"

/* Caller-root discipline helper for stress sections: create, root, call,
 * restore.  Returns the bridge result; the callee result is checked
 * inside. */
static JResult rnj_stress_call1(JState* s, const char* name, JValue a) {
    size_t mark = j_root_mark(s);
    JValue args[1];
    JValue out = j_value_null();
    JValue fn;
    JResult rc;
    args[0] = a;
    j_root_push(s, &args[0]);
    fn = rnj_bind(s, name);
    rc = j_function_call(s, fn, args, 1, &out);
    j_root_restore(s, mark);
    return rc;
}

static void rnj_expect_bigint_str(JState* s, JValue v, const char* dec) {
    size_t need = j_bigint_to_str_size(s, v);
    char* buf = (char*)malloc(need);
    CHECK(buf != NULL);
    CHECK_C(j_bigint_to_str(s, v, buf, need) == JR_OK);
    CHECK_C(memcmp(buf, dec, strlen(dec)) == 0);
    free(buf);
}

static void rnj_expect_byte_array(JState* s, JValue arr,
                                  const unsigned char* want, size_t n) {
    size_t i;
    CHECK_C(arr.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, arr) == n);
    for (i = 0; i < n; ++i) {
        JValue el = j_array_get(s, arr, i);
        int64_t v = -1;
        /* Fresh byte arrays hold the JV_INT immediate elements. */
        CHECK_C(el.tag == JV_INT);
        CHECK_C(j_bigint_to_i64(s, el, &v) == JR_OK);
        CHECK_C(v == (int64_t)want[i]);
    }
}

/* Array[int] of the supplied raw bytes (non-stress construction helper). */
static JValue rnj_byte_arr(JState* s, const unsigned char* data, size_t n) {
    JValue arr = j_array_new(s);
    size_t k;
    for (k = 0; k < n; ++k) {
        j_array_push(s, arr, j_bigint_from_i64(s, (int64_t)data[k]));
    }
    return arr;
}

int main(int argc, char** argv) {
    JState* s = j_rt_new();
    char t1[64];
    char t2[64];
    char t3[64];
    char t4[64];
    char big[64];
    char saved[64];
    char dir[64];
    char inner[200];
    char* base = NULL;
    size_t base_len = 0;
    size_t i;
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    (void)argc;
    (void)argv;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    rnj_temp("_g_a.jbc", t1, sizeof t1);
    rnj_temp("_g_b.jbc", t2, sizeof t2);
    rnj_temp("_g_c.txt", t3, sizeof t3);
    rnj_temp("_g_d.jbc", t4, sizeof t4);
    rnj_temp("_g_big.bin", big, sizeof big);
    rnj_temp("_g_out.jbc", saved, sizeof saved);
    rnj_temp("_g_dir", dir, sizeof dir);

    /* ---- exact u64 -> BigInt split (constructive unit checks) ---- */
    {
        static const struct {
            uint64_t v;
            const char* dec;
        } cases[5] = {
            {UINT64_C(0), "0"},
            {UINT64_C(4294967296), "4294967296"},
            {UINT64_C(9223372036854775808), "9223372036854775808"},
            {UINT64_C(18446744073709551615), "18446744073709551615"},
            {UINT64_C(0xDEADBEEFCAFEBABE), "16045690984503098046"}
        };
        for (i = 0; i < 5; ++i) {
            rnj_expect_bigint_str(s, j_host_u64_to_bigint(s, cases[i].v),
                                  cases[i].dec);
        }
    }

    /* ---- fixture material ---- */
    {
        JState* w = j_rt_new();
        char* junk;
        CHECK(w != NULL);
        junk = (char*)malloc((size_t)1 << 24);
        CHECK(junk != NULL);
        memset(junk, 'Z', (size_t)1 << 24);
        CHECK(j_fs_write_file(w, big, strlen(big), junk,
                              (size_t)1 << 24) == JR_OK);
        free(junk);
        j_rt_free(w);
    }
    {
        size_t mark = j_root_mark(s);
        JValue mod = j_vm_module_new(s, rnj_strz(s, "gmod"));
        JValue consts[2];
        uint32_t code[5];
        JValue fn;
        j_root_push(s, &mod);
        consts[0] = rnj_bind(s, "bc.save_file");
        consts[1] = rnj_strz(s, t4);
        code[0] = rnj_u(JO_LOAD_CONST, 0);
        code[1] = rnj_u(JO_LOAD_CONST, 1);
        code[2] = rnj_u(JO_CALL, 1);
        code[3] = rnj_u(JO_POP, 0);
        code[4] = rnj_u(JO_RET, 0);
        fn = rnj_fn(s, "main", 0, 0, consts, 2, code, 5);
        rnj_add(s, mod, fn);
        CHECK(j_bc_save_file(s, mod, t1, strlen(t1)) == JR_OK);
        rnj_read_file(t1, &base, &base_len);
        /* ---- GC1: every builtin group under stress ---- */
        j_gc_set_stress(s, true);
        {
            size_t wmark = j_root_mark(s);
            JValue fnw = rnj_bind(s, "fs.write_text");
            JValue args[2];
            JValue o = j_value_null();
            args[0] = rnj_strz(s, t3);
            j_root_push(s, &args[0]);
            args[1] = rnj_strz(s, "stress-body");
            j_root_push(s, &args[1]);
            CHECK_C(j_function_call(s, fnw, args, 2, &o) == JR_OK);
            j_root_restore(s, wmark);
        }
        {
            JResult rc = rnj_stress_call1(s, "fs.read_text",
                                          rnj_strz(s, t3));
            CHECK_C(rc == JR_OK);
            rc = rnj_stress_call1(s, "fs.exists", rnj_strz(s, t3));
            CHECK_C(rc == JR_OK);
            rc = rnj_stress_call1(s, "fs.is_dir", rnj_strz(s, "."));
            CHECK_C(rc == JR_OK);
            rc = rnj_stress_call1(s, "fs.list_dir", rnj_strz(s, "."));
            CHECK_C(rc == JR_OK);
            rc = rnj_stress_call1(s, "fs.read_text", rnj_strz(s, big));
            CHECK_C(rc == JR_OK); /* exactly 16 MiB under stress */
            rc = rnj_stress_call1(s, "fs.read_text", rnj_strz(s, "."));
            CHECK_C(rc == JR_ERR_THROWN); /* HostIO */
            rc = rnj_stress_call1(s, "fs.read_text", rnj_strz(s, ""));
            CHECK_C(rc == JR_ERR_THROWN); /* HostBadArg */
            rc = rnj_stress_call1(s, "fs.read_text",
                                  rnj_strz(s, "rnj_g_missing"));
            CHECK_C(rc == JR_ERR_THROWN); /* HostNotFound */
        }
        j_io_set_stdout_sink(s, rnj_out_sink, NULL);
        j_io_set_stderr_sink(s, rnj_err_sink, NULL);
        rnj_sink_reset();
        CHECK_C(rnj_stress_call1(s, "stdout.write", rnj_strz(s, "p")) ==
                JR_OK);
        CHECK_C(rnj_stress_call1(s, "stdout.write", rnj_strz(s, "")) ==
                JR_OK);
        CHECK_C(rnj_stress_call1(s, "stdout.flush", j_value_null()) ==
                JR_ERR_ARITY);
        CHECK_C(rnj_stress_call1(s, "stderr.write", rnj_strz(s, "q")) ==
                JR_OK);
        CHECK_C(g_sink.len == 1 && g_sink.buf[0] == 'p');
        CHECK_C(g_esink.len == 1 && g_esink.buf[0] == 'q');
        j_io_set_stdout_sink(s, NULL, NULL);
        j_io_set_stderr_sink(s, NULL, NULL);
        {
            const char* av[1];
            av[0] = "stress-arg";
            CHECK(j_process_set_args(1, av) == JR_OK);
        }
        {
            JValue pa = rnj_bind(s, "proc.args");
            JValue o = j_value_null();
            CHECK_C(j_function_call(s, pa, NULL, 0, &o) == JR_OK);
            CHECK_C(o.tag == JV_ARRAY);
        }
        rnj_set_env("RNJ_G_VAL", "x");
        CHECK_C(rnj_stress_call1(s, "proc.env", rnj_strz(s, "RNJ_G_VAL")) ==
                JR_OK);
        CHECK_C(rnj_stress_call1(s, "time.monotonic_ms",
                                 j_value_null()) == JR_ERR_ARITY);
        {
            JResult rc = rnj_stress_call1(s, "time.unix_ms",
                                          j_value_null());
            CHECK_C(rc == JR_ERR_ARITY);
            (void)rc;
        }
        {
            JValue tm = rnj_bind(s, "time.monotonic_ms");
            JValue o = j_value_null();
            CHECK_C(j_function_call(s, tm, NULL, 0, &o) == JR_OK);
            CHECK_C(j_value_is_int(o));
        }
        j_gc_set_stress(s, false);
        /* bc.save_file under stress through the bytecode bridge: the
         * product bytes equal the unstressed save of the same module */
        {
            JValue out2 = j_value_null();
            char* product = NULL;
            size_t plen = 0;
            CHECK_C(j_vm_run(s, fn, NULL, 0, &out2) == JR_OK);
            rnj_read_file(t4, &product, &plen);
            CHECK_C(plen == base_len);
            CHECK_C(memcmp(product, base, base_len) == 0);
            free(product);
        }
        j_root_restore(s, mark);
        (void)t4;
    }
    remove(t1);
    remove(t2);
    remove(t3);
    remove(t4);
    remove(big);
    free(base);

    /* ---- GC2: registry rooting + identity across churn ---- */
    {
        JState* a = j_rt_new();
        static const char* const names[148] = {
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
            "json.parse", "json.is_valid", "json.stringify",
            "json.stringify_pretty", "json.kind", "json.is_null",
            "json.as_bool", "json.as_int", "json.as_float", "json.as_string",
            "json.as_array", "json.as_object",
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
            "random.next_bool", "random.choice", "random.shuffle"
        };
        JValue handles[148];
        size_t before;
        size_t after;
        j_host_builtins_set(a, J_HOST_SET_CORE);
        for (i = 0; i < 148; ++i) {
            handles[i] = rnj_bind(a, names[i]);
        }
        for (i = 0; i < 50; ++i) {
            JValue junk = j_array_new(a);
            j_array_push(a, junk, j_bigint_from_i64(a, (int64_t)i));
        }
        j_gc_collect(a);
        before = j_gc_object_count(a);
        j_gc_collect(a);
        after = j_gc_object_count(a);
        CHECK_C(before == after); /* only registry objects remain */
        for (i = 0; i < 148; ++i) {
            CHECK_C(rnj_bind(a, names[i]).as.ptr == handles[i].as.ptr);
        }
        j_rt_free(a);
    }

    /* ---- GC1b: stage-2 utf8_bytes / float_bits under stress ---- */
    {
        size_t mark = j_root_mark(s);
        JValue text = rnj_strz(s, "a\xE4\xB8\xAD\xF0\x9F\x98\x80" "b");
        JValue out;
        JResult rc;
        static const unsigned char utf8_want[9] = {
            0x61u, 0xE4u, 0xB8u, 0xADu, 0xF0u, 0x9Fu, 0x98u, 0x80u, 0x62u
        };
        static const unsigned char one_want[8] = {
            0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0xF0u, 0x3Fu
        };
        static const unsigned char nz_want[8] = {
            0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x80u
        };
        static const unsigned char nan_want[8] = {
            0xFEu, 0xCAu, 0xEFu, 0xBEu, 0xADu, 0xDEu, 0xF8u, 0x7Fu
        };
        j_root_push(s, &text);
        j_gc_set_stress(s, true);
        /* Empty and embedded-NUL strings also exercise the rooted-growing
         * array path under a collection on every BigInt allocation. */
        out = rnj_call1(s, "str.utf8_bytes", rnj_str(s, "", 0), &rc);
        CHECK_C(rc == JR_OK && out.tag == JV_ARRAY &&
                j_array_len(s, out) == 0u);
        out = rnj_call1(s, "str.utf8_bytes", text, &rc);
        CHECK_C(rc == JR_OK);
        rnj_expect_byte_array(s, out, utf8_want, 9u);
        {
            JValue nul = rnj_str(s, "a\0b", 3);
            static const unsigned char nul_want[3] = {0x61u, 0x00u, 0x62u};
            out = rnj_call1(s, "str.utf8_bytes", nul, &rc);
            CHECK_C(rc == JR_OK);
            rnj_expect_byte_array(s, out, nul_want, 3u);
        }
        out = rnj_call1(s, "num.float_bits", j_value_float(1.0), &rc);
        CHECK_C(rc == JR_OK);
        rnj_expect_byte_array(s, out, one_want, 8u);
        out = rnj_call1(s, "num.float_bits", j_value_float(-0.0), &rc);
        CHECK_C(rc == JR_OK);
        rnj_expect_byte_array(s, out, nz_want, 8u);
        {
            uint64_t bits = UINT64_C(0x7FF8DEADBEEFCAFE);
            double d;
            memcpy(&d, &bits, sizeof d);
            out = rnj_call1(s, "num.float_bits", j_value_float(d), &rc);
            CHECK_C(rc == JR_OK);
            rnj_expect_byte_array(s, out, nan_want, 8u);
        }
        /* Internal tag/arity channels under stress: out untouched. */
        {
            JValue o2 = j_value_float(4321.5);
            JValue bad = j_value_bool(true);
            JValue h = rnj_bind(s, "str.utf8_bytes");
            CHECK_C(j_function_call(s, h, &bad, 1, &o2) ==
                    JR_ERR_BAD_TAG);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 4321.5);
            CHECK_C(j_function_call(s, h, NULL, 0, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 4321.5);
            h = rnj_bind(s, "num.float_bits");
            CHECK_C(j_function_call(s, h, &text, 1, &o2) ==
                    JR_ERR_BAD_TAG);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 4321.5);
            CHECK_C(j_function_call(s, h, NULL, 0, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 4321.5);
        }
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        g_checks++;
    }

    /* ---- GC1c: stage-3 bytes.concat / bytes.fnv1a64 under stress ---- */
    {
        size_t mark = j_root_mark(s);
        static const unsigned char raw0[2] = {0x00u, 0xFFu};
        static const unsigned char raw1[2] = {0x80u, 0x01u};
        static const unsigned char want[4] = {0x00u, 0xFFu, 0x80u, 0x01u};
        static const unsigned char want8[8] = {
            0x00u, 0xFFu, 0x80u, 0x01u, 0x00u, 0xFFu, 0x80u, 0x01u
        };
        JValue parts = j_array_new(s);
        JValue inner0 = rnj_byte_arr(s, raw0, 2u);
        JValue inner1 = rnj_byte_arr(s, raw1, 2u);
        JValue flat = rnj_byte_arr(s, want, 4u);
        JValue badpart = j_array_new(s);
        JValue badelem_inner = rnj_byte_arr(s, raw0, 2u);
        JValue badelem_parts;
        JValue badelem;
        JValue badnonint;
        JValue badnonint_parts;
        JValue out;
        JValue first_out;
        JResult rc;
        j_array_push(s, parts, inner0);
        j_array_push(s, parts, j_array_new(s));
        j_array_push(s, parts, inner1);
        j_array_push(s, badpart, rnj_byte_arr(s, raw0, 2u));
        j_array_push(s, badpart, j_bigint_from_i64(s, 99)); /* non-Array part */
        j_array_push(s, badelem_inner, j_bigint_from_i64(s, 256)); /* range */
        badelem_parts = j_array_new(s);
        j_array_push(s, badelem_parts, badelem_inner);
        badelem = rnj_byte_arr(s, raw0, 2u);
        j_array_push(s, badelem, j_bigint_from_i64(s, 256));
        badnonint = rnj_byte_arr(s, raw0, 2u);
        j_array_push(s, badnonint, j_value_bool(true));
        badnonint_parts = j_array_new(s);
        j_array_push(s, badnonint_parts, badnonint);
        /* Root every prebuilt fixture for the whole stress section. */
        j_root_push(s, &parts);
        j_root_push(s, &inner0);
        j_root_push(s, &inner1);
        j_root_push(s, &flat);
        j_root_push(s, &badpart);
        j_root_push(s, &badelem_inner);
        j_root_push(s, &badelem_parts);
        j_root_push(s, &badelem);
        j_root_push(s, &badnonint);
        j_root_push(s, &badnonint_parts);
        j_gc_set_stress(s, true);
        /* bytes.concat grows a fresh rooted Array[int] one BigInt per byte. */
        out = rnj_call1(s, "bytes.concat", parts, &rc);
        CHECK_C(rc == JR_OK);
        rnj_expect_byte_array(s, out, want, 4u);
        first_out = out;
        j_root_push(s, &first_out);
        /* nested: the freshly returned array is fed into an outer concat
         * as a part (double the bytes) */
        {
            JValue outer = j_array_new(s);
            j_array_push(s, outer, first_out);
            j_array_push(s, outer, first_out);
            out = rnj_call1(s, "bytes.concat", outer, &rc);
            CHECK_C(rc == JR_OK);
            rnj_expect_byte_array(s, out, want8, 8u);
        }
        out = rnj_call1(s, "bytes.concat", j_array_new(s), &rc);
        CHECK_C(rc == JR_OK && out.tag == JV_ARRAY &&
                j_array_len(s, out) == 0u);
        /* bytes.fnv1a64: one unsigned BigInt result; empty -> offset basis */
        out = rnj_call1(s, "bytes.fnv1a64", flat, &rc);
        CHECK_C(rc == JR_OK);
        rnj_expect_bigint_str(s, out, "15593065530320791699");
        out = rnj_call1(s, "bytes.fnv1a64", j_array_new(s), &rc);
        CHECK_C(rc == JR_OK);
        rnj_expect_bigint_str(s, out, "14695981039346656037");
        /* exception paths under stress (class/message/throwable alloc). */
        rnj_expect_thrown(s, "bytes.concat", badpart, "HostBadArg",
                          "bytes.concat: bad-arg");
        rnj_expect_thrown(s, "bytes.concat", badelem_parts, "HostRange",
                          "bytes.concat: range");
        rnj_expect_thrown(s, "bytes.concat", badnonint_parts, "HostBadArg",
                          "bytes.concat: bad-arg");
        rnj_expect_thrown(s, "bytes.fnv1a64", badelem, "HostRange",
                          "bytes.fnv1a64: range");
        rnj_expect_thrown(s, "bytes.fnv1a64", badnonint, "HostBadArg",
                          "bytes.fnv1a64: bad-arg");
        /* internal tag/arity channels keep *out untouched. */
        {
            JValue o2 = j_value_float(4321.5);
            JValue bad = j_value_bool(true);
            JValue h = rnj_bind(s, "bytes.concat");
            CHECK_C(j_function_call(s, h, &bad, 1, &o2) ==
                    JR_ERR_BAD_TAG);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 4321.5);
            CHECK_C(j_function_call(s, h, NULL, 0, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 4321.5);
            h = rnj_bind(s, "bytes.fnv1a64");
            CHECK_C(j_function_call(s, h, &bad, 1, &o2) ==
                    JR_ERR_BAD_TAG);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 4321.5);
            CHECK_C(j_function_call(s, h, NULL, 0, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_FLOAT && o2.as.f == 4321.5);
        }
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        g_checks++;
    }

    /* ---- GC4: lazy Host classes created exactly once ---- */
    {
        JState* a = j_rt_new();
        size_t c0;
        size_t d1;
        size_t d2;
        JResult rc;
        j_host_builtins_set(a, J_HOST_SET_CORE);
        c0 = j_gc_object_count(a);
        (void)rnj_call1(a, "fs.read_text", rnj_strz(a, "rnj_g4_missing"),
                        &rc);
        CHECK_C(rc == JR_ERR_THROWN);
        d1 = j_gc_object_count(a) - c0;
        CHECK_C(d1 >= 4);
        (void)rnj_call1(a, "fs.read_text", rnj_strz(a, "rnj_g4_missing"),
                        &rc);
        d2 = j_gc_object_count(a) - c0 - d1;
        /* repeated failure: 1 arg string + 1 message + 1 throwable; no
         * new class or binding objects (lazy creation is global-once) */
        CHECK_C(d2 == 3);
        j_rt_free(a);
    }

    /* ---- GC3: 5100-round churn over 3 alternating JStates ---- */
    {
        enum { ROUNDS = 5100, SLOTS = 3 };
        struct {
            JState* s;
            JValue mod;
            JValue b_exists;
            size_t mark;
        } slot[SLOTS];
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
                                                rnj_strz(slot[idx].s,
                                                         "churn"));
                j_root_push(slot[idx].s, &slot[idx].mod);
                consts[0] = rnj_bind(slot[idx].s, "fs.exists");
                code[0] = rnj_u(JO_RET, 0);
                fn = rnj_fn(slot[idx].s, "f", 0, 0, consts, 1, code, 1);
                rnj_add(slot[idx].s, slot[idx].mod, fn);
                slot[idx].b_exists = rnj_bind(slot[idx].s, "fs.exists");
            }
            {
                JValue b = j_host_builtin(slot[idx].s, "fs.exists", 9);
                JValue args[1];
                JValue o = j_value_null();
                CHECK_C(b.as.ptr == slot[idx].b_exists.as.ptr);
                args[0] = rnj_strz(slot[idx].s, "rnj_churn_missing");
                CHECK_C(j_function_call(slot[idx].s, b, args, 1, &o) ==
                        JR_OK);
                CHECK_C(o.tag == JV_BOOL && o.as.b == false);
                (void)rnj_call1(slot[idx].s, "fs.read_text",
                                rnj_strz(slot[idx].s, "rnj_churn_missing"),
                                &rc);
                CHECK_C(rc == JR_ERR_THROWN);
                CHECK_C(j_bc_save_file(slot[idx].s, slot[idx].mod,
                                       "rnj_churn_save.jbc",
                                       strlen("rnj_churn_save.jbc")) ==
                        JR_OK);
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
        remove("rnj_churn_save.jbc");
        g_checks++;
    }

    /* ---- GC5: 1000-entry dir + nested-frame save ---- */
    rnj_mkdir(dir);
    {
        JState* w = j_rt_new();
        CHECK(w != NULL);
        for (i = 0; i < 1000; ++i) {
            char one[2];
            one[0] = (char)('a' + (char)(i % 26));
            one[1] = '\0';
#if defined(_WIN32)
            CHECK(snprintf(inner, sizeof inner, "%s\\f%04u.txt", dir,
                           (unsigned)i) >= 0);
#else
            CHECK(snprintf(inner, sizeof inner, "%s/f%04u.txt", dir,
                           (unsigned)i) >= 0);
#endif
            CHECK(j_fs_write_file(w, inner, strlen(inner), one, 1) == JR_OK);
        }
        j_rt_free(w);
    }
    {
        JResult rc = rnj_stress_call1(s, "fs.list_dir", rnj_strz(s, dir));
        CHECK_C(rc == JR_OK);
        {
            size_t lmark = j_root_mark(s);
            JResult rc2;
            JValue arr = rnj_call1(s, "fs.list_dir", rnj_strz(s, dir),
                                   &rc2);
            CHECK_C(rc2 == JR_OK && arr.tag == JV_ARRAY);
            j_root_push(s, &arr);
            CHECK_C(j_array_len(s, arr) == 1000);
            j_root_restore(s, lmark);
        }
    }
    {
        /* bc.save_file from a nested bytecode frame (3 levels) */
        size_t mark = j_root_mark(s);
        JValue mod = j_vm_module_new(s, rnj_strz(s, "deepmod"));
        JValue leaf;
        JValue mid;
        JValue mainf;
        JValue out = j_value_null();
        char* product = NULL;
        size_t plen = 0;
        JValue consts_leaf[2];
        JValue consts_mid[1];
        JValue consts_main[1];
        uint32_t code_leaf[5];
        uint32_t code_mid[4];
        uint32_t code_main[4];
        j_root_push(s, &mod);
        consts_leaf[0] = rnj_bind(s, "bc.save_file");
        consts_leaf[1] = rnj_strz(s, saved);
        code_leaf[0] = rnj_u(JO_LOAD_CONST, 0);
        code_leaf[1] = rnj_u(JO_LOAD_CONST, 1);
        code_leaf[2] = rnj_u(JO_CALL, 1);
        code_leaf[3] = rnj_u(JO_POP, 0);
        code_leaf[4] = rnj_u(JO_RET, 0);
        leaf = rnj_fn(s, "leaf", 0, 0, consts_leaf, 2, code_leaf, 5);
        rnj_add(s, mod, leaf);
        consts_mid[0] = leaf;
        code_mid[0] = rnj_u(JO_LOAD_CONST, 0);
        code_mid[1] = rnj_u(JO_CALL, 0);
        code_mid[2] = rnj_u(JO_POP, 0);
        code_mid[3] = rnj_u(JO_RET, 0);
        mid = rnj_fn(s, "mid", 0, 0, consts_mid, 1, code_mid, 4);
        rnj_add(s, mod, mid);
        consts_main[0] = mid;
        code_main[0] = rnj_u(JO_LOAD_CONST, 0);
        code_main[1] = rnj_u(JO_CALL, 0);
        code_main[2] = rnj_u(JO_POP, 0);
        code_main[3] = rnj_u(JO_RET, 0);
        mainf = rnj_fn(s, "main", 0, 0, consts_main, 1, code_main, 4);
        rnj_add(s, mod, mainf);
        CHECK(j_bc_save_file(s, mod, "rnj_g5_base.jbc",
                             strlen("rnj_g5_base.jbc")) == JR_OK);
        CHECK_C(j_vm_run(s, mainf, NULL, 0, &out) == JR_OK);
        rnj_read_file(saved, &product, &plen);
        {
            char* basep = NULL;
            size_t blen = 0;
            rnj_read_file("rnj_g5_base.jbc", &basep, &blen);
            CHECK_C(plen == blen);
            CHECK_C(memcmp(product, basep, blen) == 0);
            free(basep);
        }
        free(product);
        j_root_restore(s, mark);
    }
    {
        JState* w = j_rt_new();
        CHECK(w != NULL);
        for (i = 0; i < 1000; ++i) {
#if defined(_WIN32)
            CHECK(snprintf(inner, sizeof inner, "%s\\f%04u.txt", dir,
                           (unsigned)i) >= 0);
#else
            CHECK(snprintf(inner, sizeof inner, "%s/f%04u.txt", dir,
                           (unsigned)i) >= 0);
#endif
            remove(inner);
        }
        j_rt_free(w);
    }
    rnj_rmdir(dir);
    remove(saved);
    remove("rnj_g5_base.jbc");
    rnj_unset_env("RNJ_G_VAL");
    j_gc_collect(s);
    j_rt_free(s);
    return rnj_report("rnj gc");
}
