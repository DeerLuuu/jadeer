/* Independent RN-J verification: error mapping unit layer — the frozen
 * textual-key and limit rules inside every builtin, internal-channel
 * arity/tag failures with untouched *out, bc.save_file state/ownership
 * failures with zero file side effects, the sink-code fallback, and the
 * proc/env query semantics (contract
 * docs/JADEER_HOST_BUILTINS_CONTRACT.md 5/6/12, RN-J-N-03/04/05/06/10,
 * RN-J-P-14). */
#include "rnj_check.h"

static JResult cb_plain(JState* s, const JValue* args, size_t argc,
                        JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_null();
    return JR_OK;
}

int main(int argc, char** argv) {
    JState* s = j_rt_new();
    JResult rc;
    JValue out;
    char missing[64];
    char badutf[64];
    char toobig[64];
    char exact[64];
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    (void)argc;
    (void)argv;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    rnj_temp("_e_missing", missing, sizeof missing);
    rnj_temp("_e_badutf.bin", badutf, sizeof badutf);
    rnj_temp("_e_toobig.bin", toobig, sizeof toobig);
    rnj_temp("_e_exact.bin", exact, sizeof exact);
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

    /* textual-key five-class rule fires before any OS call */
    rnj_expect_thrown(s, "fs.read_text", rnj_strz(s, missing), "HostNotFound",
                      "fs.read_text: not-found");
    rnj_expect_thrown(s, "fs.read_text", rnj_strz(s, ""), "HostBadArg",
                      "fs.read_text: bad-arg");
    rnj_expect_thrown(s, "fs.read_text", rnj_str_bytes(s, "x\0y", 3),
                      "HostBadArg", "fs.read_text: bad-arg");
    {
        static char big[5000];
        memset(big, 'p', 4097);
        big[4097] = '\0';
        rnj_expect_thrown(s, "fs.read_text", rnj_strz(s, big), "HostBadArg",
                          "fs.read_text: bad-arg");
    }
    rnj_expect_thrown(s, "fs.read_text", rnj_strz(s, "."), "HostIO",
                      "fs.read_text: io");
    rnj_expect_thrown(s, "fs.read_text", rnj_strz(s, badutf),
                      "HostInvalidUtf8", "fs.read_text: invalid-utf8");
    rnj_expect_thrown(s, "fs.read_text", rnj_strz(s, toobig), "HostRange",
                      "fs.read_text: range");
    /* exactly 16 MiB is inside the cap */
    out = rnj_call1(s, "fs.read_text", rnj_strz(s, exact), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_STRING);
    CHECK_C(j_string_len(s, out) == ((size_t)1 << 24));
    /* env name '=' rule */
    rnj_expect_thrown(s, "proc.env", rnj_strz(s, "A=B"), "HostBadArg",
                      "proc.env: bad-arg");

    /* internal channel: arity and tag, *out sentinel untouched */
    {
        JValue fn = rnj_bind(s, "fs.read_text");
        JValue args[2];
        JValue sentinel = j_value_float(7.0);
        out = sentinel;
        CHECK_C(j_function_call(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
        CHECK_C(out.tag == JV_FLOAT && out.as.ptr == sentinel.as.ptr);
        args[0] = rnj_strz(s, "a");
        args[1] = rnj_strz(s, "b");
        out = sentinel;
        CHECK_C(j_function_call(s, fn, args, 2, &out) == JR_ERR_ARITY);
        CHECK_C(out.tag == JV_FLOAT && out.as.ptr == sentinel.as.ptr);
        args[0] = j_value_float(1.5);
        out = sentinel;
        CHECK_C(j_function_call(s, fn, args, 1, &out) == JR_ERR_BAD_TAG);
        CHECK_C(out.tag == JV_FLOAT && out.as.ptr == sentinel.as.ptr);
    }

    /* bc.save_file: no bytecode frame -> HostBadState, no file */
    rnj_expect_thrown(s, "bc.save_file", rnj_strz(s, "rnj_never_written"),
                      "HostBadState", "bc.save_file: bad-state");
    CHECK_C(!rnj_file_exists("rnj_never_written"));

    /* builder function with home == JV_NULL inside a real frame */
    {
        JState* a = j_rt_new();
        JValue consts[2];
        uint32_t code[5];
        JValue fn;
        JValue out2 = j_value_null();
        j_host_builtins_set(a, J_HOST_SET_CORE);
        consts[0] = rnj_bind(a, "bc.save_file");
        consts[1] = rnj_strz(a, "rnj_nohome_out");
        code[0] = rnj_u(JO_LOAD_CONST, 0);
        code[1] = rnj_u(JO_LOAD_CONST, 1);
        code[2] = rnj_u(JO_CALL, 1);
        code[3] = rnj_u(JO_POP, 0);
        code[4] = rnj_u(JO_RET, 0);
        fn = rnj_fn(a, "main", 0, 0, consts, 2, code, 5);
        CHECK(j_vm_validate(a, fn) == JR_OK);
        CHECK_C(j_vm_run(a, fn, NULL, 0, &out2) == JR_ERR_UNCAUGHT);
        CHECK_C(j_value_is_throwable(out2));
        CHECK_C(!rnj_file_exists("rnj_nohome_out"));
        j_rt_free(a);
    }

    /* mixed closure (plain native + builtin) -> unserializable, no file */
    {
        JState* a = j_rt_new();
        JValue mod;
        JValue native;
        JValue consts[3];
        uint32_t code[5];
        JValue fn;
        JValue out2 = j_value_null();
        size_t mark;
        j_host_builtins_set(a, J_HOST_SET_CORE);
        mark = j_root_mark(a);
        mod = j_vm_module_new(a, rnj_strz(a, "mix"));
        j_root_push(a, &mod);
        native = j_function_new(a, rnj_strz(a, "plain"), 0, false, cb_plain);
        j_root_push(a, &native);
        consts[0] = native; /* poisons the closure */
        consts[1] = rnj_bind(a, "bc.save_file");
        consts[2] = rnj_strz(a, "rnj_mixed_out");
        code[0] = rnj_u(JO_LOAD_CONST, 1);
        code[1] = rnj_u(JO_LOAD_CONST, 2);
        code[2] = rnj_u(JO_CALL, 1);
        code[3] = rnj_u(JO_POP, 0);
        code[4] = rnj_u(JO_RET, 0);
        fn = rnj_fn(a, "main", 0, 0, consts, 3, code, 5);
        rnj_add(a, mod, fn);
        CHECK_C(j_vm_run(a, fn, NULL, 0, &out2) == JR_ERR_UNCAUGHT);
        CHECK_C(j_value_is_throwable(out2));
        {
            JValue cls = j_throwable_class(a, out2);
            JValue cn = j_class_name(a, cls);
            CHECK_C(j_string_len(a, cn) == strlen("HostUnserializable"));
            CHECK_C(memcmp(j_string_data(a, cn), "HostUnserializable",
                           strlen("HostUnserializable")) == 0);
        }
        CHECK_C(!rnj_file_exists("rnj_mixed_out"));
        j_root_restore(a, mark);
        j_rt_free(a);
    }

    /* fallback: a sink returning a code outside the frozen table maps to
     * HostIO (contract 4.4 last row) */
    j_io_set_stdout_sink(s, rnj_out_sink, NULL);
    rnj_sink_reset();
    g_sink.ret = (JResult)42;
    rnj_expect_thrown(s, "stdout.write", rnj_strz(s, "x"), "HostIO",
                      "stdout.write: io");
    g_sink.ret = JR_OK;
    j_io_set_stdout_sink(s, NULL, NULL);

    /* query semantics: env empty vs missing; exists false; args fresh */
    rnj_set_env("RNJ_E_EMPTY", "");
    rnj_set_env("RNJ_E_VAL", "v");
    rnj_unset_env("RNJ_E_MISS");
    out = rnj_call1(s, "proc.env", rnj_strz(s, "RNJ_E_EMPTY"), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_STRING && j_string_len(s, out) == 0);
    out = rnj_call1(s, "proc.env", rnj_strz(s, "RNJ_E_MISS"), &rc);
    CHECK_C(rc == JR_OK && j_value_is_null(out));
    {
        const char* av[1];
        av[0] = "solo";
        CHECK(j_process_set_args(1, av) == JR_OK);
    }
    out = rnj_call0(s, "proc.args", &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_ARRAY && j_array_len(s, out) == 1);
    out = rnj_call1(s, "fs.exists", rnj_strz(s, "rnj_missing_query"), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_BOOL && out.as.b == false);

    remove(badutf);
    remove(toobig);
    remove(exact);
    rnj_unset_env("RNJ_E_EMPTY");
    rnj_unset_env("RNJ_E_VAL");
    j_gc_collect(s);
    j_rt_free(s);
    return rnj_report("rnj error");
}
