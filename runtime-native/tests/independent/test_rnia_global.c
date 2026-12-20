/* Independent verification: RN-I-A module globals (slots, home binding,
 * GET/SET_GLOBAL, init convention, cross-module function interop).
 *
 * Contract: docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md section 7 and
 * matrix rows RN-I-A-P-25..28 / RN-I-A-N-14. Builder channel (module
 * registry + j_vm_function_set_home + add_global) is the primary authoring
 * mode here; abort-class violations run in child processes. */
#include "rnia_check.h"

/* ---- RN-I-A-P-25: slot registry, roundtrip, same-home sharing ---- */

static void test_p25_registry_share(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue mod = j_vm_module_new(s, rnia_strz(s, "m25"));
    j_root_push(s, &mod);

    JValue ga = rnia_strz(s, "alpha");
    JValue gb = rnia_strz(s, "beta");
    j_root_push(s, &ga);
    j_root_push(s, &gb);
    size_t slot_a = 999;
    size_t slot_b = 999;
    j_vm_module_add_global(s, mod, ga, &slot_a);
    j_vm_module_add_global(s, mod, gb, &slot_b);
    CHECK_C(slot_a == 0 && slot_b == 1);
    CHECK_C(j_vm_module_global_count(s, mod) == 2);

    /* Registration order is observable through the index lookup. */
    {
        size_t idx = 999;
        bool found = false;
        CHECK_C(j_vm_module_global_index(s, mod, gb, &idx, &found) == JR_OK);
        CHECK_C(found && idx == 1);
        CHECK_C(j_vm_module_global_index(s, mod, ga, &idx, &found) == JR_OK);
        CHECK_C(found && idx == 0);
        /* Non-string name -> JR_ERR_BAD_TAG; *out/*found untouched. */
        bool f2 = true;
        size_t i2 = 77;
        CHECK_C(j_vm_module_global_index(s, mod, j_value_float(1.0), &i2,
                                         &f2) == JR_ERR_BAD_TAG);
        CHECK_C(f2);                             /* untouched: still true */
        CHECK_C(i2 == 77);                       /* zero side effects */
    }

    /* Host accessor roundtrip; initial value JV_NULL. */
    rnia_expect_null(j_vm_module_global_at(s, mod, 0));
    j_vm_module_set_global(s, mod, 0, rnia_big_i64(s, 11));
    rnia_expect_big_i64(s, j_vm_module_global_at(s, mod, 0), 11);

    /* Two functions sharing the home module: writer sets slot 0/1, reader
     * returns both (shared module state). */
    JValue fnw;
    {
        JValue k[2];
        k[0] = rnia_big_i64(s, 5);
        k[1] = rnia_strz(s, "five");
        uint32_t code[7];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_SET_GLOBAL, 0);
        code[2] = rnia_u(JO_LOAD_CONST, 1);
        code[3] = rnia_u(JO_SET_GLOBAL, 1);
        code[4] = rnia_u(JO_LOAD_NULL, 0);
        code[5] = rnia_u(JO_RET, 0);
        fnw = rnia_fn(s, "gw", 0, 0, k, 2, code, 6);
    }
    j_vm_function_set_home(s, fnw, mod);
    CHECK_C(j_vm_function_home(s, fnw).as.ptr == mod.as.ptr);
    {
        uint32_t code[5];
        code[0] = rnia_u(JO_GET_GLOBAL, 0);
        code[1] = rnia_u(JO_GET_GLOBAL, 1);
        code[2] = rnia_u(JO_NEW_TUPLE, 2);
        code[3] = rnia_u(JO_RET, 0);
        JValue fnr = rnia_fn(s, "gr", 0, 0, NULL, 0, code, 4);
        j_vm_function_set_home(s, fnr, mod);
        rnia_expect_null(rnia_run0(s, fnw));
        JValue out = rnia_run0(s, fnr);
        CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 2);
        rnia_expect_big_i64(s, j_tuple_get(s, out, 0), 5);
        CHECK_C(strcmp(j_string_data(s, j_tuple_get(s, out, 1)), "five")
                == 0);
        CHECK_C(j_vm_module_global_at(s, mod, 0).as.ptr ==
                j_tuple_get(s, out, 0).as.ptr);
    }

    /* The writer can be re-run; values persist (module state, not frame
     * state). */
    {
        uint32_t code[3];
        code[0] = rnia_u(JO_GET_GLOBAL, 0);
        code[1] = rnia_u(JO_RET, 0);
        JValue fnr2 = rnia_fn(s, "gr2", 0, 0, NULL, 0, code, 2);
        j_vm_function_set_home(s, fnr2, mod);
        rnia_expect_big_i64(s, rnia_run0(s, fnr2), 5);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-26: init convention; uninitialized read = JV_NULL ---- */

static void test_p26_init_convention(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue mod = j_vm_module_new(s, rnia_strz(s, "m26"));
    j_root_push(s, &mod);
    JValue g1 = rnia_strz(s, "g1");
    JValue g2 = rnia_strz(s, "g2");
    JValue g3 = rnia_strz(s, "g3");
    j_vm_module_add_global(s, mod, g1, NULL);
    j_vm_module_add_global(s, mod, g2, NULL);
    j_vm_module_add_global(s, mod, g3, NULL);

    /* Reader before any init: every slot reads JV_NULL. */
    {
        uint32_t code[11];
        code[0] = rnia_u(JO_GET_GLOBAL, 0);
        code[1] = rnia_u(JO_STORE_LOCAL, 0);
        code[2] = rnia_u(JO_GET_GLOBAL, 1);
        code[3] = rnia_u(JO_STORE_LOCAL, 1);
        code[4] = rnia_u(JO_GET_GLOBAL, 2);
        code[5] = rnia_u(JO_STORE_LOCAL, 2);
        code[6] = rnia_u(JO_LOAD_LOCAL, 0);
        code[7] = rnia_u(JO_LOAD_LOCAL, 1);
        code[8] = rnia_u(JO_LOAD_LOCAL, 2);
        code[9] = rnia_u(JO_NEW_TUPLE, 3);
        code[10] = rnia_u(JO_RET, 0);
        JValue fnr = rnia_fn(s, "init_reader", 0, 3, NULL, 0, code, 11);
        j_vm_function_set_home(s, fnr, mod);
        JValue out = rnia_run0(s, fnr);
        CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 3);
        for (size_t i = 0; i < 3; ++i) {
            rnia_expect_null(j_tuple_get(s, out, i));
        }
    }

    /* Init function: SET_GLOBAL sequence in declaration order
     * (10, "twenty", [30]). */
    {
        JValue k[3];
        k[0] = rnia_big_i64(s, 10);
        k[1] = rnia_strz(s, "twenty");
        k[2] = rnia_big_i64(s, 30);
        uint32_t code[13];
        code[0] = rnia_u(JO_NEW_ARRAY, 0);       /* [arr] */
        code[1] = rnia_u(JO_STORE_LOCAL, 0);     /* arr -> local 0 */
        code[2] = rnia_u(JO_LOAD_LOCAL, 0);
        code[3] = rnia_u(JO_LOAD_CONST, 2);
        code[4] = rnia_u(JO_ARRAY_PUSH, 0);      /* arr = [30] */
        code[5] = rnia_u(JO_LOAD_CONST, 0);
        code[6] = rnia_u(JO_SET_GLOBAL, 0);      /* g1 = 10 */
        code[7] = rnia_u(JO_LOAD_CONST, 1);
        code[8] = rnia_u(JO_SET_GLOBAL, 1);      /* g2 = "twenty" */
        code[9] = rnia_u(JO_LOAD_LOCAL, 0);
        code[10] = rnia_u(JO_SET_GLOBAL, 2);     /* g3 = arr */
        code[11] = rnia_u(JO_LOAD_NULL, 0);
        code[12] = rnia_u(JO_RET, 0);
        JValue fini = rnia_fn(s, "init", 0, 1, k, 3, code, 13);
        j_vm_function_set_home(s, fini, mod);
        rnia_expect_null(rnia_run0(s, fini));

        uint32_t rcode[2];
        rcode[0] = rnia_u(JO_GET_GLOBAL, 0);
        rcode[1] = rnia_u(JO_RET, 0);
        JValue fnr = rnia_fn(s, "init_r1", 0, 0, NULL, 0, rcode, 2);
        j_vm_function_set_home(s, fnr, mod);
        rnia_expect_big_i64(s, rnia_run0(s, fnr), 10);

        rcode[0] = rnia_u(JO_GET_GLOBAL, 2);
        JValue fnr2 = rnia_fn(s, "init_r2", 0, 0, NULL, 0, rcode, 2);
        j_vm_function_set_home(s, fnr2, mod);
        JValue arr = rnia_run0(s, fnr2);
        CHECK_C(arr.tag == JV_ARRAY);
        CHECK_C(j_array_len(s, arr) == 1);
        rnia_expect_big_i64(s, j_array_get(s, arr, 0), 30);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-27/N-14 host accessor positive paths (aborts via modes) ---- */

static void test_p27_host_accessors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue mod = j_vm_module_new(s, rnia_strz(s, "m27"));
    j_root_push(s, &mod);
    JValue g = rnia_strz(s, "host_g");
    size_t slot = 999;
    j_vm_module_add_global(s, mod, g, &slot);
    CHECK_C(slot == 0);

    j_vm_module_set_global(s, mod, 0, rnia_strz(s, "hv"));
    CHECK_C(strcmp(j_string_data(s, j_vm_module_global_at(s, mod, 0)),
                   "hv") == 0);
    /* Module handle validation happens before anything else (abort modes
     * cover the failure side); the success path keeps count stable. */
    CHECK_C(j_vm_module_global_count(s, mod) == 1);

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-28: cross-module function interop via const pools ---- */

static void test_p28_cross_module(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue mod_a = j_vm_module_new(s, rnia_strz(s, "modA"));
    JValue mod_b = j_vm_module_new(s, rnia_strz(s, "modB"));
    j_root_push(s, &mod_a);
    j_root_push(s, &mod_b);

    JValue gb = rnia_strz(s, "b_state");
    size_t slot_b = 999;
    j_vm_module_add_global(s, mod_b, gb, &slot_b);
    j_vm_module_set_global(s, mod_b, 0, rnia_big_i64(s, 77));

    /* Module B function reads its own global. */
    JValue fnb;
    {
        uint32_t code[3];
        code[0] = rnia_u(JO_GET_GLOBAL, 0);
        code[1] = rnia_u(JO_RET, 0);
        fnb = rnia_fn(s, "read_b", 0, 0, NULL, 0, code, 2);
    }
    j_vm_function_set_home(s, fnb, mod_b);
    CHECK_C(j_vm_module_add_function(s, mod_b, fnb) == JR_OK);

    /* Module A function holds the B function in ITS const pool (builder
     * assembly) and calls it. */
    JValue fna;
    {
        JValue k[2];
        k[0] = fnb;
        k[1] = rnia_big_i64(s, 3);
        uint32_t code[6];
        code[0] = rnia_u(JO_LOAD_CONST, 0);      /* B's function */
        code[1] = rnia_u(JO_CALL, 0);            /* -> 77 */
        code[2] = rnia_u(JO_LOAD_CONST, 1);      /* 3 */
        code[3] = rnia_u(JO_ADD, 0);             /* 80 */
        code[4] = rnia_u(JO_RET, 0);
        fna = rnia_fn(s, "use_b", 0, 0, k, 2, code, 5);
    }
    j_vm_function_set_home(s, fna, mod_a);
    CHECK_C(j_vm_module_add_function(s, mod_a, fna) == JR_OK);

    /* Module A also owns a global slot that must NOT collide with B's. */
    JValue ga = rnia_strz(s, "a_state");
    j_vm_module_add_global(s, mod_a, ga, NULL);

    rnia_expect_big_i64(s, rnia_run0(s, fna), 80);

    /* Each function's GET/SET_GLOBAL addresses its own home module: run a
     * B-homed setter and an A-homed reader in sequence. */
    {
        JValue k[1];
        k[0] = rnia_big_i64(s, 500);
        uint32_t wcode[4];
        wcode[0] = rnia_u(JO_LOAD_CONST, 0);
        wcode[1] = rnia_u(JO_SET_GLOBAL, 0);
        wcode[2] = rnia_u(JO_LOAD_NULL, 0);
        wcode[3] = rnia_u(JO_RET, 0);
        JValue setb = rnia_fn(s, "set_b", 0, 0, k, 1, wcode, 4);
        j_vm_function_set_home(s, setb, mod_b);
        rnia_expect_null(rnia_run0(s, setb));
        rnia_expect_big_i64(s, j_vm_module_global_at(s, mod_b, 0), 500);
        rnia_expect_big_i64(s, rnia_run0(s, fna), 503);  /* 500 + 3 */
        rnia_expect_null(j_vm_module_global_at(s, mod_a, 0));
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-14: home/slot runtime errors ---- */

static void test_n14_home_slot_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue mod = j_vm_module_new(s, rnia_strz(s, "m14"));
    j_root_push(s, &mod);
    j_vm_module_add_global(s, mod, rnia_strz(s, "only"), NULL);

    /* home == JV_NULL -> BAD_STATE (GET and SET). */
    {
        uint32_t code[3];
        code[0] = rnia_u(JO_GET_GLOBAL, 0);
        code[1] = rnia_u(JO_RET, 0);
        JValue fg = rnia_fn(s, "nohome_get", 0, 0, NULL, 0, code, 2);
        CHECK_C(j_value_is_null(j_vm_function_home(s, fg)));
        JVmErrorInfo err = rnia_run_err(s, fg, NULL, 0, JR_ERR_BAD_STATE);
        CHECK_C(err.ip == 0);
        rnia_vm_idle(s);

        uint32_t scode[4];
        scode[0] = rnia_u(JO_LOAD_CONST, 0);
        scode[1] = rnia_u(JO_SET_GLOBAL, 0);
        scode[2] = rnia_u(JO_RET, 0);
        JValue k[1];
        k[0] = rnia_big_i64(s, 1);
        JValue fs = rnia_fn(s, "nohome_set", 0, 0, k, 1, scode, 3);
        err = rnia_run_err(s, fs, NULL, 0, JR_ERR_BAD_STATE);
        CHECK_C(err.ip == 1);
        rnia_vm_idle(s);
    }

    /* slot >= global_count -> RANGE (GET and SET); zero side effects. */
    {
        uint32_t code[3];
        code[0] = rnia_u(JO_GET_GLOBAL, 5);
        code[1] = rnia_u(JO_RET, 0);
        JValue fg = rnia_fn(s, "oob_get", 0, 0, NULL, 0, code, 2);
        j_vm_function_set_home(s, fg, mod);
        JVmErrorInfo err = rnia_run_err(s, fg, NULL, 0, JR_ERR_RANGE);
        CHECK_C(err.ip == 0);
        rnia_vm_idle(s);

        uint32_t scode[4];
        scode[0] = rnia_u(JO_LOAD_CONST, 0);
        scode[1] = rnia_u(JO_SET_GLOBAL, 5);
        scode[2] = rnia_u(JO_RET, 0);
        JValue k[1];
        k[0] = rnia_big_i64(s, 9);
        JValue fs = rnia_fn(s, "oob_set", 0, 0, k, 1, scode, 3);
        j_vm_function_set_home(s, fs, mod);
        err = rnia_run_err(s, fs, NULL, 0, JR_ERR_RANGE);
        CHECK_C(err.ip == 1);
        CHECK_C(j_vm_module_global_count(s, mod) == 1);
        rnia_expect_null(j_vm_module_global_at(s, mod, 0));
        rnia_vm_idle(s);
    }

    /* V9: the oversized slot passes validation (no static slot checks). */
    {
        uint32_t code[2];
        code[0] = rnia_u(JO_GET_GLOBAL, 0xFFFFFF);
        code[1] = rnia_u(JO_RET, 0);
        JValue fg = rnia_fn(s, "huge_slot", 0, 0, NULL, 0, code, 2);
        j_vm_function_set_home(s, fg, mod);
        CHECK_C(j_vm_validate(s, fg) == JR_OK);
        CHECK_C(j_vm_function_is_validated(s, fg));
        rnia_run_err(s, fg, NULL, 0, JR_ERR_RANGE);
    }

    rnia_state_free(s, mark);
}

/* ---- abort modes (child processes) ---- */

/* Public string constructor with an assertion instead of a JResult. */
static JValue rnia_gstr(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static void abort_mode_ag_dup(void) {
    JState* s = j_rt_new();
    JValue mod = j_vm_module_new(s, rnia_gstr(s, "m"));
    JValue g = rnia_gstr(s, "g");
    j_vm_module_add_global(s, mod, g, NULL);
    j_vm_module_add_global(s, mod, g, NULL);     /* duplicate -> abort */
    j_rt_free(s);
}

static void abort_mode_ag_name(void) {
    JState* s = j_rt_new();
    JValue mod = j_vm_module_new(s, rnia_gstr(s, "m"));
    j_vm_module_add_global(s, mod, j_value_float(1.0), NULL);
    j_rt_free(s);
}

static void abort_mode_ag_mod(void) {
    JState* s = j_rt_new();
    j_vm_module_add_global(s, j_value_null(), rnia_gstr(s, "g"), NULL);
    j_rt_free(s);
}

static void abort_mode_ga_oob(void) {
    JState* s = j_rt_new();
    JValue mod = j_vm_module_new(s, rnia_gstr(s, "m"));
    j_vm_module_add_global(s, mod, rnia_gstr(s, "g"), NULL);
    (void)j_vm_module_global_at(s, mod, 9);      /* out of bounds -> abort */
    j_rt_free(s);
}

static void abort_mode_gs_oob(void) {
    JState* s = j_rt_new();
    JValue mod = j_vm_module_new(s, rnia_gstr(s, "m"));
    j_vm_module_add_global(s, mod, rnia_gstr(s, "g"), NULL);
    j_vm_module_set_global(s, mod, 9, j_value_null());
    j_rt_free(s);
}

static void abort_mode_ga_handle(void) {
    JState* s = j_rt_new();
    (void)j_vm_module_global_at(s, j_value_null(), 0);
    j_rt_free(s);
}

static void abort_mode_gi_handle(void) {
    JState* s = j_rt_new();
    size_t out = 0;
    bool found = false;
    (void)j_vm_module_global_index(s, j_value_float(1.0),
                                   rnia_gstr(s, "g"), &out, &found);
    j_rt_free(s);
}

static void test_p27_abort_modes(const char* argv0) {
    static const char* const modes[] = {
        "ag-dup", "ag-name", "ag-mod", "ga-oob", "gs-oob", "ga-handle",
        "gi-handle",
    };
    rnia_expect_aborts(argv0, modes,
                       sizeof modes / sizeof modes[0],
                       "RN-I-A-P-27/N-14 host accessor violations");
}

int main(int argc, char* argv[]) {
    rnia_quiet_abort();
    if (argc > 1) {
        const char* m = argv[1];
        if (strcmp(m, "ag-dup") == 0) abort_mode_ag_dup();
        else if (strcmp(m, "ag-name") == 0) abort_mode_ag_name();
        else if (strcmp(m, "ag-mod") == 0) abort_mode_ag_mod();
        else if (strcmp(m, "ga-oob") == 0) abort_mode_ga_oob();
        else if (strcmp(m, "gs-oob") == 0) abort_mode_gs_oob();
        else if (strcmp(m, "ga-handle") == 0) abort_mode_ga_handle();
        else if (strcmp(m, "gi-handle") == 0) abort_mode_gi_handle();
        else {
            fprintf(stderr, "unknown mode '%s'\n", m);
            return 1;
        }
        return 0;
    }

    printf("rnia global: p25_registry_share\n"); test_p25_registry_share();
    printf("rnia global: p26_init_convention\n");
    test_p26_init_convention();
    printf("rnia global: p27_host_accessors\n"); test_p27_host_accessors();
    printf("rnia global: p28_cross_module\n"); test_p28_cross_module();
    printf("rnia global: n14_home_slot_errors\n");
    test_n14_home_slot_errors();
    test_p27_abort_modes(argv[0]);
    return rnia_report("test_rnia_global");
}
