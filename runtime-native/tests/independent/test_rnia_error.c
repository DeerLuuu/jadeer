/* Independent verification: RN-I-A validation, limits, error-boundary,
 * task interaction and backward compatibility.
 *
 * Contract: docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md sections 1.6/1.7/
 * 2.3/9/11/12 and matrix rows RN-I-A-N-16..18, RN-I-A-P-34/35/00. */
#include "rnia_check.h"

/* ---- drive helper for the RN-E scheduler ---- */

static void drive_until_terminal(JState* s, JValue task, int max_slices) {
    for (int i = 0; i < max_slices; ++i) {
        JTaskState st = j_task_state(s, task);
        if (st == JT_COMPLETED || st == JT_FAILED || st == JT_CANCELLED) {
            return;
        }
        JValue t = j_task_drive(s);
        CHECK(!j_value_is_null(t));
    }
    CHECK(j_task_state(s, task) == JT_COMPLETED ||
          j_task_state(s, task) == JT_FAILED ||
          j_task_state(s, task) == JT_CANCELLED);
}

/* ---- RN-I-A-N-16: validator classes with zero side effects ---- */

static void expect_bad_encoding_fn(JState* s, const char* name,
                                   const JValue* k, size_t nconst,
                                   const uint32_t* code, size_t clen,
                                   size_t bad_ip) {
    /* Baseline BEFORE the function exists: the failing fn (and its name
     * string) stay unrooted, so the final collect must reclaim them. */
    size_t before = j_gc_object_count(s);
    JValue fn = rnia_fn(s, name, 0, 0, k, nconst, code, clen);
    CHECK_C(!j_vm_function_is_validated(s, fn));
    JValue out = rnia_sentinel();
    JResult vr = j_vm_validate(s, fn);
    ++g_checks;
    if (vr != JR_ERR_BAD_ENCODING) {
        fprintf(stderr, "CHECK failed at %s:%d: validate returned %d\n",
                __FILE__, __LINE__, (int)vr);
        exit(1);
    }
    rnia_untouched(out);
    CHECK_C(j_gc_object_count(s) == before + 2); /* fn + its name string */
    CHECK_C(!j_vm_function_is_validated(s, fn));
    JVmErrorInfo err;
    j_vm_last_error(s, &err);
    CHECK_C(err.code == JR_ERR_BAD_ENCODING);
    CHECK_C(err.fn.as.ptr == fn.as.ptr);
    CHECK_C(err.ip == bad_ip);
    /* add_function refuses and does not register. */
    JValue mod = j_vm_module_new(s, rnia_strz(s, "rejmod"));
    CHECK_C(j_vm_module_add_function(s, mod, fn) == JR_ERR_BAD_ENCODING);
    CHECK_C(j_vm_module_function_count(s, mod) == 0);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == before);
    (void)out;
}

static void test_n16_validation(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* V1: opcode 0x4F (0x00..0x4E are defined; 0x4F..0xFF reserved). */
    {
        uint32_t code[2];
        code[0] = 0x4F000000u;
        code[1] = rnia_u(JO_RET, 0);
        expect_bad_encoding_fn(s, "v1_47", NULL, 0, code, 2, 0);
    }

    /* V2: the 33 new operand-less opcodes require operand == 0
     * (spot checks across the families). */
    {
        static const JOp ops[6] = {JO_ARRAY_PUSH, JO_VALUE_EQ, JO_SHL,
                                   JO_LEN, JO_DICT_TRY_GET, JO_BIT_INV};
        for (size_t i = 0; i < 6; ++i) {
            uint32_t code[2];
            code[0] = rnia_u(ops[i], 5);
            code[1] = rnia_u(JO_RET, 0);
            char name[24];
            (void)snprintf(name, sizeof name, "v2_op%d", (int)i);
            expect_bad_encoding_fn(s, name, NULL, 0, code, 2, 0);
        }
    }

    /* V3: the five new const-slot opcodes require the slot to exist. */
    {
        static const JOp ops[5] = {JO_NEW_OBJECT, JO_IS_KIND, JO_HAS_TRAIT,
                                   JO_LOAD_METHOD, JO_LOAD_SUPER};
        for (size_t i = 0; i < 5; ++i) {
            uint32_t code[2];
            code[0] = rnia_u(ops[i], 9);         /* const_count == 1 */
            code[1] = rnia_u(JO_RET, 0);
            char name[24];
            (void)snprintf(name, sizeof name, "v3_op%d", (int)i);
            expect_bad_encoding_fn(s, name, NULL, 0, code, 2, 0);
        }
    }

    /* V9: slot operands and CALL_TUPLE counts are NOT checked statically
     * (huge values validate and register). */
    {
        static const JOp ops[5] = {JO_GET_FIELD, JO_SET_FIELD,
                                   JO_GET_STATIC, JO_GET_GLOBAL,
                                   JO_CALL_TUPLE};
        for (size_t i = 0; i < 5; ++i) {
            uint32_t code[2];
            code[0] = rnia_u(ops[i], 0xFFFFFFu);
            code[1] = rnia_u(JO_RET, 0);
            char name[24];
            (void)snprintf(name, sizeof name, "v9_ok%d", (int)i);
            JValue fn = rnia_fn(s, name, 0, 0, NULL, 0, code, 2);
            CHECK_C(j_vm_validate(s, fn) == JR_OK);
            CHECK_C(j_vm_function_is_validated(s, fn));
            JValue mod = j_vm_module_new(s, rnia_strz(s, "v9mod"));
            CHECK_C(j_vm_module_add_function(s, mod, fn) == JR_OK);
            CHECK_C(j_vm_module_function_count(s, mod) == 1);
        }
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-17: limits (slots/steps/depth), budget reset ---- */

static void test_n17_limits(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Slot budget: a single NEW_ARRAY push over a 1-slot budget fails. */
    {
        j_vm_set_limits(s, 0, 0, 1);
        uint32_t code[3];
        code[0] = rnia_u(JO_NEW_ARRAY, 0);
        code[1] = rnia_u(JO_LEN, 0);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "slot1", 0, 0, NULL, 0, code, 3);
        JVmErrorInfo err =
            rnia_run_err(s, fn, NULL, 0, JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(err.ip == 0);
        rnia_vm_idle(s);

        /* GET_GLOBAL push is bounded by the same budget. */
        JValue mod = j_vm_module_new(s, rnia_strz(s, "limmod"));
        j_vm_module_add_global(s, mod, rnia_strz(s, "g"), NULL);
        j_root_push(s, &mod);
        uint32_t gcode[2];
        gcode[0] = rnia_u(JO_GET_GLOBAL, 0);
        gcode[1] = rnia_u(JO_RET, 0);
        JValue fg = rnia_fn(s, "slotg", 0, 0, NULL, 0, gcode, 2);
        j_vm_function_set_home(s, fg, mod);
        rnia_run_err(s, fg, NULL, 0, JR_ERR_VM_STACK_OVERFLOW);
        rnia_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* Exact step counting: each new opcode charges exactly one step. */
    {
        uint32_t lines[7] = {1, 2, 3, 4, 5, 6, 7};
        uint32_t code[7];
        code[0] = rnia_u(JO_NEW_ARRAY, 0);       /* 1 */
        code[1] = rnia_u(JO_STORE_LOCAL, 0);     /* 2 */
        code[2] = rnia_u(JO_LOAD_LOCAL, 0);      /* 3 */
        code[3] = rnia_u(JO_LEN, 0);             /* 4 */
        code[4] = rnia_u(JO_POP, 0);             /* 5 */
        code[5] = rnia_u(JO_LOAD_NULL, 0);       /* 6 */
        code[6] = rnia_u(JO_RET, 0);             /* 7 */
        JValue fn = rnia_fn(s, "steps7", 0, 1, NULL, 0, code, 7);
        j_vm_function_set_line_table(s, fn, lines);
        j_vm_set_limits(s, 7, 0, 0);
        JValue out = rnia_sentinel();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        rnia_expect_null(out);
        j_vm_set_limits(s, 6, 0, 0);
        out = rnia_sentinel();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        rnia_untouched(out);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.ip == 6);
        CHECK_C(err.line == 7);
        rnia_vm_idle(s);
        /* Budget resets per run: default budget (0) runs it again. */
        j_vm_set_limits(s, 0, 0, 0);
        out = rnia_sentinel();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        rnia_expect_null(out);
    }

    /* VALUE_EQ recursion consumes no steps. */
    {
        JValue leaf = rnia_big_i64(s, 3);
        JValue cur = leaf;
        JValue tmp = j_value_null();
        j_root_push(s, &cur);
        j_root_push(s, &tmp);
        for (int i = 0; i < 150; ++i) {
            tmp = j_array_new(s);
            j_array_push(s, tmp, cur);
            cur = tmp;
        }
        JValue a = cur;
        cur = leaf;
        for (int i = 0; i < 150; ++i) {
            tmp = j_array_new(s);
            j_array_push(s, tmp, cur);
            cur = tmp;
        }
        JValue b = cur;
        JValue k[2];
        k[0] = a;
        k[1] = b;
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_VALUE_EQ, 0);
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "veq_steps", 0, 0, k, 2, code, 4);
        j_vm_set_limits(s, 4, 0, 0);
        JValue out = rnia_sentinel();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        rnia_expect_bool(out, true);
        j_vm_set_limits(s, 3, 0, 0);
        out = rnia_sentinel();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* Method recursion depth -> VM_STACK_OVERFLOW. */
    {
        j_vm_set_limits(s, 0, 3, 0);
        JValue cls = j_class_new(s, rnia_strz(s, "RecCls"), j_value_null(),
                                 NULL, 0);
        j_root_push(s, &cls);
        JValue k[1];
        k[0] = rnia_strz(s, "m");
        uint32_t mcode[4];
        mcode[0] = rnia_u(JO_LOAD_LOCAL, 0);
        mcode[1] = rnia_u(JO_LOAD_METHOD, 0);
        mcode[2] = rnia_u(JO_CALL, 0);
        mcode[3] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "rec_m", 1, 1, k, 1, mcode, 4);
        JValue names[1] = {k[0]};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, cls, names, fns, 1);
        JValue inst = j_object_new(s, cls);
        j_root_push(s, &inst);
        JValue dk[2];
        dk[0] = inst;
        dk[1] = k[0];
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_CALL, 0);
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "rec_drv", 0, 0, dk, 2, code, 4);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_VM_STACK_OVERFLOW);
        rnia_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* Unlimited steps stay unlimited across new opcodes. */
    {
        j_vm_set_limits(s, UINT64_MAX, 0, 0);
        uint32_t code[5];
        code[0] = rnia_u(JO_NEW_ARRAY, 0);
        code[1] = rnia_u(JO_NEW_DICT, 0);
        code[2] = rnia_u(JO_POP, 0);             /* drop the dict */
        code[3] = rnia_u(JO_POP, 0);             /* drop the array */
        code[4] = rnia_u(JO_RET, 0);             /* -> JV_NULL */
        JValue fn = rnia_fn(s, "unlim", 0, 0, NULL, 0, code, 5);
        JValue out = rnia_sentinel();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        rnia_expect_null(out);
        j_vm_set_limits(s, 0, 0, 0);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-18: VM-internal errors never consult exception tables ---- */

static char g_n18_log[8];
static size_t g_n18_len = 0;

static void n18_log_reset(void) {
    g_n18_len = 0;
    g_n18_log[0] = '\0';
}

static JResult n18_cb_mark(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)s;
    CHECK(argc == 1);
    CHECK(g_n18_len + 1 < sizeof g_n18_log);
    g_n18_log[g_n18_len++] = (char)(int)args[0].as.f;
    g_n18_log[g_n18_len] = '\0';
    *out = j_value_null();
    return JR_OK;
}

/* Common shape: try window [0, fault_end) with an EXCEPT handler that
 * would log 'E' if consulted. The VM-internal error must unwind the whole
 * run without dispatch. */
static void n18_case(JState* s, const char* name, const JValue* k,
                     size_t nconst, const uint32_t* code, size_t clen,
                     size_t fault_end, size_t handler, uint32_t cls_const,
                     JResult expected, size_t fault_ip) {
    /* The handler stores the (never-delivered) exception into local 0. */
    JValue fn = rnia_fn(s, name, 0, 1, k, nconst, code, clen);
    JVmExEntry entry;
    entry.start = 0;
    entry.end = (uint32_t)fault_end;
    entry.handler = (uint32_t)handler;
    entry.kind = (uint32_t)JVX_EXCEPT;
    entry.cls_const = cls_const;
    j_vm_function_set_ex_table(s, fn, &entry, 1);
    n18_log_reset();
    JValue out = rnia_sentinel();
    JResult r = j_vm_run(s, fn, NULL, 0, &out);
    ++g_checks;
    if (r != expected) {
        fprintf(stderr, "CHECK failed at %s:%d (%s): j_vm_run returned "
                "%d, expected %d\n", __FILE__, __LINE__, name, (int)r,
                (int)expected);
        exit(1);
    }
    rnia_untouched(out);
    CHECK_C(g_n18_len == 0);                     /* handler never ran */
    JVmErrorInfo err;
    j_vm_last_error(s, &err);
    CHECK_C(err.code == expected);
    CHECK_C(err.fn.as.ptr == fn.as.ptr);
    CHECK_C(err.ip == fault_ip);
    rnia_vm_idle(s);
}

static void test_n18_boundary(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue markfn = rnia_native(s, "mark", 1, n18_cb_mark);
    JValue charE = j_value_float((double)(unsigned char)'E');
    j_root_push(s, &markfn);
    j_root_push(s, &charE);

    /* (a) container range inside a try window -> RANGE, no dispatch. */
    {
        JValue arr = j_array_new(s);
        j_array_push(s, arr, rnia_big_i64(s, 1));
        j_root_push(s, &arr);
        JValue k[5];
        k[0] = arr;
        k[1] = rnia_big_i64(s, 1);               /* oob index */
        k[2] = markfn;
        k[3] = charE;
        k[4] = j_value_null();                   /* wildcard cls const */
        uint32_t code[9];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_ARRAY_GET, 0);       /* fault ip 2 */
        code[3] = rnia_u(JO_RET, 0);
        code[4] = rnia_u(JO_LOAD_CONST, 2);      /* handler */
        code[5] = rnia_u(JO_LOAD_CONST, 3);
        code[6] = rnia_u(JO_CALL, 1);
        code[7] = rnia_u(JO_POP, 0);
        code[8] = rnia_u(JO_RET, 0);
        n18_case(s, "n18_range", k, 5, code, 9, 3, 4, 4, JR_ERR_RANGE, 2);
    }

    /* (b) unhashable dict key inside a try window. */
    {
        JValue dict = j_dict_new(s);
        j_root_push(s, &dict);
        volatile double vf = 1.0;
        JValue nan_v = j_value_float((vf - vf) / (vf - vf));
        JValue k[6];
        k[0] = dict;
        k[1] = nan_v;
        k[2] = nan_v;
        k[3] = markfn;
        k[4] = charE;
        k[5] = j_value_null();
        uint32_t code[10];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_LOAD_CONST, 2);
        code[3] = rnia_u(JO_DICT_PUT, 0);        /* fault ip 3 */
        code[4] = rnia_u(JO_RET, 0);
        code[5] = rnia_u(JO_LOAD_CONST, 3);
        code[6] = rnia_u(JO_LOAD_CONST, 4);
        code[7] = rnia_u(JO_CALL, 1);
        code[8] = rnia_u(JO_POP, 0);
        code[9] = rnia_u(JO_RET, 0);
        n18_case(s, "n18_unhash", k, 6, code, 10, 4, 5, 5,
                 JR_ERR_UNHASHABLE, 3);
    }

    /* (c) dict key miss inside a try window. */
    {
        JValue dict = j_dict_new(s);
        j_root_push(s, &dict);
        JValue k[5];
        k[0] = dict;
        k[1] = rnia_strz(s, "missing");
        k[2] = markfn;
        k[3] = charE;
        k[4] = j_value_null();
        uint32_t code[9];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_DICT_GET, 0);        /* fault ip 2 */
        code[3] = rnia_u(JO_RET, 0);
        code[4] = rnia_u(JO_LOAD_CONST, 2);
        code[5] = rnia_u(JO_LOAD_CONST, 3);
        code[6] = rnia_u(JO_CALL, 1);
        code[7] = rnia_u(JO_POP, 0);
        code[8] = rnia_u(JO_RET, 0);
        n18_case(s, "n18_nf", k, 5, code, 9, 3, 4, 4, JR_ERR_NOT_FOUND, 2);
    }

    /* (d) GET_GLOBAL without home inside a try window. */
    {
        JValue k[4];
        k[0] = markfn;
        k[1] = charE;
        k[2] = j_value_null();
        uint32_t code[8];
        code[0] = rnia_u(JO_GET_GLOBAL, 0);      /* fault ip 0 */
        code[1] = rnia_u(JO_RET, 0);
        code[2] = rnia_u(JO_LOAD_CONST, 0);
        code[3] = rnia_u(JO_LOAD_CONST, 1);
        code[4] = rnia_u(JO_CALL, 1);
        code[5] = rnia_u(JO_POP, 0);
        code[6] = rnia_u(JO_RET, 0);
        code[7] = rnia_u(JO_NOP, 0);
        n18_case(s, "n18_state", k, 3, code, 7, 1, 2, 2, JR_ERR_BAD_STATE,
                 0);
    }

    /* (e) VALUE_EQ depth overflow inside a try window. */
    {
        JValue cyc = j_array_new(s);
        j_array_push(s, cyc, cyc);
        j_root_push(s, &cyc);
        JValue k[5];
        k[0] = cyc;
        k[1] = markfn;
        k[2] = charE;
        k[3] = j_value_null();
        uint32_t code[9];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 0);
        code[2] = rnia_u(JO_VALUE_EQ, 0);        /* fault ip 2 */
        code[3] = rnia_u(JO_RET, 0);
        code[4] = rnia_u(JO_LOAD_CONST, 1);
        code[5] = rnia_u(JO_LOAD_CONST, 2);
        code[6] = rnia_u(JO_CALL, 1);
        code[7] = rnia_u(JO_POP, 0);
        code[8] = rnia_u(JO_RET, 0);
        n18_case(s, "n18_depth", k, 4, code, 9, 3, 4, 3, JR_ERR_RANGE, 2);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-34: task bodies over the new opcode layer ---- */

static JValue g_probe_take;

static JResult cb_take(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)s;
    CHECK(argc == 1);
    g_probe_take = args[0];
    *out = j_value_null();
    return JR_OK;
}

static void test_p34_tasks(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* (1) Yield loop over containers + globals: snapshot fidelity. */
    {
        JValue mod = j_vm_module_new(s, rnia_strz(s, "m34"));
        j_vm_module_add_global(s, mod, rnia_strz(s, "out"), NULL);
        j_root_push(s, &mod);
        JValue k[2];
        k[0] = rnia_big_i64(s, 1);
        k[1] = rnia_big_i64(s, 5);
        uint32_t code[20];
        code[0] = rnia_u(JO_NEW_ARRAY, 0);
        code[1] = rnia_u(JO_STORE_LOCAL, 0);
        code[2] = rnia_u(JO_LOAD_CONST, 0);
        code[3] = rnia_u(JO_STORE_LOCAL, 1);
        code[4] = rnia_u(JO_LOAD_LOCAL, 1);      /* loop head */
        code[5] = rnia_u(JO_LOAD_CONST, 1);
        code[6] = rnia_u(JO_CMP_LT, 0);
        code[7] = rnia_u(JO_JUMP_IF_FALSE, 18);
        code[8] = rnia_u(JO_LOAD_LOCAL, 0);
        code[9] = rnia_u(JO_LOAD_LOCAL, 1);
        code[10] = rnia_u(JO_ARRAY_PUSH, 0);
        code[11] = rnia_u(JO_LOAD_LOCAL, 1);
        code[12] = rnia_u(JO_LOAD_CONST, 0);
        code[13] = rnia_u(JO_ADD, 0);
        code[14] = rnia_u(JO_STORE_LOCAL, 1);
        code[15] = rnia_u(JO_YIELD, 0);          /* cooperative slice */
        code[16] = rnia_u(JO_JUMP, 4);
        code[17] = rnia_u(JO_NOP, 0);
        code[18] = rnia_u(JO_LOAD_LOCAL, 0);
        code[19] = rnia_u(JO_RET, 0);
        JValue body = rnia_fn(s, "t34loop", 0, 2, k, 2, code, 20);
        j_vm_function_set_home(s, body, mod);
        j_root_push(s, &body);
        JValue task = j_value_null();
        CHECK_C(j_task_new(s, body, NULL, 0, &task) == JR_OK);
        j_root_push(s, &task);
        CHECK_C(j_task_start(s, task) == JR_OK);
        drive_until_terminal(s, task, 64);
        CHECK_C(j_task_state(s, task) == JT_COMPLETED);
        JValue result = j_value_null();
        CHECK_C(j_task_result(s, task, &result) == JR_OK);
        CHECK_C(result.tag == JV_ARRAY);
        CHECK_C(j_array_len(s, result) == 4);
        for (int i = 0; i < 4; ++i) {
            rnia_expect_big_i64(s, j_array_get(s, result, (size_t)i),
                                i + 1);
        }
        rnia_state_free(s, mark);
        return;
    }
}

static void test_p34_tasks_await(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    g_probe_take = j_value_null();

    /* Producer task returns a container. ARRAY_PUSH consumes its operands,
     * so the array handle lives in local slot 0 (contract 2.2). */
    JValue fnA;
    {
        JValue k[2];
        k[0] = rnia_big_i64(s, 7);
        k[1] = rnia_big_i64(s, 8);
        uint32_t code[10];
        code[0] = rnia_u(JO_NEW_ARRAY, 0);
        code[1] = rnia_u(JO_STORE_LOCAL, 0);
        code[2] = rnia_u(JO_LOAD_LOCAL, 0);
        code[3] = rnia_u(JO_LOAD_CONST, 0);
        code[4] = rnia_u(JO_ARRAY_PUSH, 0);
        code[5] = rnia_u(JO_LOAD_LOCAL, 0);
        code[6] = rnia_u(JO_LOAD_CONST, 1);
        code[7] = rnia_u(JO_ARRAY_PUSH, 0);
        code[8] = rnia_u(JO_LOAD_LOCAL, 0);
        code[9] = rnia_u(JO_RET, 0);
        fnA = rnia_fn(s, "t34prod", 0, 1, k, 2, code, 10);
    }
    j_root_push(s, &fnA);

    /* Consumer object with a native "take" method. */
    JValue ccls = j_class_new(s, rnia_strz(s, "TakerCls"), j_value_null(),
                              NULL, 0);
    {
        JValue takefn = rnia_native(s, "take", 1, cb_take);
        JValue names[1] = {rnia_strz(s, "take")};
        JValue fns[1] = {takefn};
        j_class_set_method_table(s, ccls, names, fns, 1);
    }
    JValue obj = j_object_new(s, ccls);
    j_root_push(s, &ccls);
    j_root_push(s, &obj);

    /* Awaiter task: const pool [taskA, obj, "take"]. */
    JValue taskA = j_value_null();
    CHECK_C(j_task_new(s, fnA, NULL, 0, &taskA) == JR_OK);
    j_root_push(s, &taskA);
    JValue fnM;
    {
        JValue k[3];
        k[0] = taskA;
        k[1] = obj;
        k[2] = rnia_strz(s, "take");
        uint32_t code[9];
        code[0] = rnia_u(JO_LOAD_CONST, 0);      /* awaited task */
        code[1] = rnia_u(JO_AWAIT, 0);           /* -> container */
        code[2] = rnia_u(JO_STORE_LOCAL, 0);
        code[3] = rnia_u(JO_LOAD_CONST, 1);      /* obj */
        code[4] = rnia_u(JO_LOAD_METHOD, 2);     /* bound "take" */
        code[5] = rnia_u(JO_LOAD_LOCAL, 0);      /* container arg */
        code[6] = rnia_u(JO_CALL, 1);
        code[7] = rnia_u(JO_POP, 0);
        code[8] = rnia_u(JO_RET, 0);
        fnM = rnia_fn(s, "t34await", 0, 1, k, 3, code, 9);
    }
    j_root_push(s, &fnM);
    JValue taskM = j_value_null();
    CHECK_C(j_task_new(s, fnM, NULL, 0, &taskM) == JR_OK);
    j_root_push(s, &taskM);
    CHECK_C(j_task_start(s, taskA) == JR_OK);
    CHECK_C(j_task_start(s, taskM) == JR_OK);
    drive_until_terminal(s, taskM, 64);
    CHECK_C(j_task_state(s, taskM) == JT_COMPLETED);
    CHECK_C(j_task_state(s, taskA) == JT_COMPLETED);
    JValue resA = j_value_null();
    CHECK_C(j_task_result(s, taskA, &resA) == JR_OK);
    CHECK_C(g_probe_take.tag == JV_ARRAY);
    CHECK_C(g_probe_take.as.ptr == resA.as.ptr); /* identity delivered */
    CHECK_C(j_array_len(s, g_probe_take) == 2);

    rnia_state_free(s, mark);
}

static void test_p34_variadic_task(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Variadic task body (contract 1.6.3): the logical argument list is
     * packed into the tail slot at first-slice frame build. */
    JValue fnV;
    {
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_LOCAL, 0);
        code[1] = rnia_u(JO_LOAD_LOCAL, 1);
        code[2] = rnia_u(JO_NEW_TUPLE, 2);
        code[3] = rnia_u(JO_RET, 0);
        fnV = rnia_fn(s, "t34var", 2, 2, NULL, 0, code, 4);
        j_vm_function_set_variadic(s, fnV);
    }
    j_root_push(s, &fnV);

    JValue a = rnia_strz(s, "A");
    JValue b = rnia_strz(s, "B");
    JValue c = rnia_strz(s, "C");
    j_root_push(s, &a);
    j_root_push(s, &b);
    j_root_push(s, &c);

    /* argc == arity-1: legal; empty tail tuple. */
    {
        JValue args[1] = {a};
        JValue task = j_value_null();
        CHECK_C(j_task_new(s, fnV, args, 1, &task) == JR_OK);
        j_root_push(s, &task);
        CHECK_C(j_task_start(s, task) == JR_OK);
        drive_until_terminal(s, task, 16);
        CHECK_C(j_task_state(s, task) == JT_COMPLETED);
        JValue r = j_value_null();
        CHECK_C(j_task_result(s, task, &r) == JR_OK);
        CHECK_C(r.tag == JV_TUPLE && j_tuple_len(s, r) == 2);
        rnia_expect_same(j_tuple_get(s, r, 0), a);
        CHECK_C(j_tuple_get(s, r, 1).tag == JV_TUPLE);
        CHECK_C(j_tuple_len(s, j_tuple_get(s, r, 1)) == 0);
    }

    /* argc > arity-1: packing order follows the logical list. */
    {
        JValue args[3] = {a, b, c};
        JValue task = j_value_null();
        CHECK_C(j_task_new(s, fnV, args, 3, &task) == JR_OK);
        j_root_push(s, &task);
        CHECK_C(j_task_start(s, task) == JR_OK);
        drive_until_terminal(s, task, 16);
        JValue r = j_value_null();
        CHECK_C(j_task_result(s, task, &r) == JR_OK);
        JValue t = j_tuple_get(s, r, 1);
        CHECK_C(j_tuple_len(s, t) == 2);
        rnia_expect_same(j_tuple_get(s, t, 0), b);
        rnia_expect_same(j_tuple_get(s, t, 1), c);
    }

    /* Below the lower bound: zero-side-effect ARITY refusal. */
    {
        size_t before = j_gc_object_count(s);
        JValue out = rnia_sentinel();
        CHECK_C(j_task_new(s, fnV, NULL, 0, &out) == JR_ERR_ARITY);
        rnia_untouched(out);
        CHECK_C(j_gc_object_count(s) == before);
        CHECK_C(s->tasks.len == 0);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-35: method-chain snapshot resume with exact budgets ---- */

static void test_p35_snapshot_chain(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* m2: 10 + 20, YIELD, then +5 -> 35 (operand area survives the
     * suspension); m1 delegates to m2; the task body calls m1. */
    JValue cls = j_class_new(s, rnia_strz(s, "YieldCls"), j_value_null(),
                             NULL, 0);
    j_root_push(s, &cls);
    JValue m1, m2;
    {
        JValue k2[3];
        k2[0] = rnia_big_i64(s, 10);
        k2[1] = rnia_big_i64(s, 20);
        k2[2] = rnia_big_i64(s, 5);
        uint32_t c2[7];
        c2[0] = rnia_u(JO_LOAD_CONST, 0);
        c2[1] = rnia_u(JO_LOAD_CONST, 1);
        c2[2] = rnia_u(JO_ADD, 0);               /* 30 */
        c2[3] = rnia_u(JO_YIELD, 0);             /* suspend deep */
        c2[4] = rnia_u(JO_LOAD_CONST, 2);
        c2[5] = rnia_u(JO_ADD, 0);               /* 35 */
        c2[6] = rnia_u(JO_RET, 0);
        m2 = rnia_fn(s, "m2", 1, 1, k2, 3, c2, 7);
        JValue name2 = rnia_strz(s, "m2");
        JValue k1[1];
        k1[0] = name2;
        uint32_t c1[4];
        c1[0] = rnia_u(JO_LOAD_LOCAL, 0);
        c1[1] = rnia_u(JO_LOAD_METHOD, 0);
        c1[2] = rnia_u(JO_CALL, 0);
        c1[3] = rnia_u(JO_RET, 0);
        m1 = rnia_fn(s, "m1", 1, 1, k1, 1, c1, 4);
        JValue n1 = rnia_strz(s, "m1");
        JValue names[2];
        names[0] = n1;
        names[1] = name2;
        JValue fns[2];
        fns[0] = m1;
        fns[1] = m2;
        j_class_set_method_table(s, cls, names, fns, 2);
    }
    JValue inst = j_object_new(s, cls);
    j_root_push(s, &inst);

    JValue body;
    {
        JValue k[2];
        k[0] = inst;
        k[1] = rnia_strz(s, "m1");
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_CALL, 0);
        code[3] = rnia_u(JO_RET, 0);
        body = rnia_fn(s, "t35body", 0, 0, k, 2, code, 4);
    }
    j_root_push(s, &body);

    /* Exact slice budget: slice 1 runs 10 units (driver 3 + m1 3 + m2 4
     * through YIELD); slice 2 runs the remaining 5.  Budget 10 completes;
     * budget 9 fails the slice before the YIELD. */
    j_vm_set_limits(s, 10, 0, 0);
    {
        JValue task = j_value_null();
        CHECK_C(j_task_new(s, body, NULL, 0, &task) == JR_OK);
        j_root_push(s, &task);
        CHECK_C(j_task_start(s, task) == JR_OK);
        drive_until_terminal(s, task, 16);
        CHECK_C(j_task_state(s, task) == JT_COMPLETED);
        JValue r = j_value_null();
        CHECK_C(j_task_result(s, task, &r) == JR_OK);
        rnia_expect_big_i64(s, r, 35);
    }
    j_vm_set_limits(s, 9, 0, 0);
    {
        JValue task = j_value_null();
        CHECK_C(j_task_new(s, body, NULL, 0, &task) == JR_OK);
        j_root_push(s, &task);
        CHECK_C(j_task_start(s, task) == JR_OK);
        drive_until_terminal(s, task, 16);
        CHECK_C(j_task_state(s, task) == JT_FAILED);
        JValue ex = j_value_null();
        CHECK_C(j_task_exception(s, task, &ex) == JR_ERR_BAD_STATE);
        CHECK_C(task.as.ptr != NULL);
        JTask* t = (JTask*)task.as.ptr;
        CHECK_C(t->error == JR_ERR_STEP_LIMIT);
    }
    j_vm_set_limits(s, 0, 0, 0);

    /* Direct j_vm_run with new opcodes outside any task context works. */
    {
        uint32_t code[4];
        code[0] = rnia_u(JO_NEW_ARRAY, 0);
        code[1] = rnia_u(JO_LEN, 0);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "t35direct", 0, 0, NULL, 0, code, 3);
        rnia_expect_big_i64(s, rnia_run0(s, fn), 0);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-00: legacy-program bit compatibility regression ---- */

static void test_p00_regression(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Pre-RN-I-A loop program (only opcodes 0x00..0x18) still returns
     * exactly 55. */
    {
        JValue k[3];
        k[0] = rnia_big_i64(s, 0);
        k[1] = rnia_big_i64(s, 1);
        k[2] = rnia_big_i64(s, 11);
        uint32_t code[19];
        size_t ci = 0;
        code[ci++] = rnia_u(JO_LOAD_CONST, 0);
        code[ci++] = rnia_u(JO_STORE_LOCAL, 0);
        code[ci++] = rnia_u(JO_LOAD_CONST, 1);
        code[ci++] = rnia_u(JO_STORE_LOCAL, 1);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 1);
        code[ci++] = rnia_u(JO_LOAD_CONST, 2);
        code[ci++] = rnia_u(JO_CMP_LT, 0);
        code[ci++] = rnia_u(JO_JUMP_IF_FALSE, 17);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 0);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 1);
        code[ci++] = rnia_u(JO_ADD, 0);
        code[ci++] = rnia_u(JO_STORE_LOCAL, 0);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 1);
        code[ci++] = rnia_u(JO_LOAD_CONST, 1);
        code[ci++] = rnia_u(JO_ADD, 0);
        code[ci++] = rnia_u(JO_STORE_LOCAL, 1);
        code[ci++] = rnia_u(JO_JUMP, 4);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 0);
        code[ci++] = rnia_u(JO_RET, 0);
        CHECK(ci == 19);
        JValue fn = rnia_fn(s, "sum1to10", 0, 2, k, 3, code, 19);
        rnia_expect_big_i64(s, rnia_run0(s, fn), 55);
    }

    /* j_value_equal / j_value_hash: frozen RN-B semantics unchanged. */
    {
        volatile double vf = 1.0;
        double nan_v = (vf - vf) / (vf - vf);
        CHECK_C(!j_value_equal(s, j_value_float(nan_v),
                               j_value_float(nan_v)));
        CHECK_C(j_value_equal(s, j_value_float(0.0),
                              j_value_float(-0.0)));
        JValue a1 = j_array_new(s);
        JValue a2 = j_array_new(s);
        CHECK_C(j_value_equal(s, a1, a1));
        CHECK_C(!j_value_equal(s, a1, a2));
        CHECK_C(j_value_equal(s, rnia_big_i64(s, 42), rnia_big_i64(s, 42)));
        CHECK_C(!j_value_equal(s, rnia_big_i64(s, 42), rnia_big_i64(s, 43)));
        uint64_t h1 = 0;
        uint64_t h2 = 0;
        CHECK_C(j_value_hash(s, rnia_big_i64(s, 7), &h1));
        CHECK_C(j_value_hash(s, rnia_big_i64(s, 7), &h2));
        CHECK_C(h1 == h2);
        CHECK_C(j_value_hash(s, rnia_strz(s, "k"), &h1));
        CHECK_C(j_value_hash(s, rnia_strz(s, "k"), &h2));
        CHECK_C(h1 == h2);
    }

    rnia_state_free(s, mark);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    printf("rnia error: n16_validation\n"); test_n16_validation();
    printf("rnia error: n17_limits\n"); test_n17_limits();
    printf("rnia error: n18_boundary\n"); test_n18_boundary();
    printf("rnia error: p34_tasks\n"); test_p34_tasks();
    printf("rnia error: p34_tasks_await\n"); test_p34_tasks_await();
    printf("rnia error: p34_variadic_task\n"); test_p34_variadic_task();
    printf("rnia error: p35_snapshot_chain\n"); test_p35_snapshot_chain();
    printf("rnia error: p00_regression\n"); test_p00_regression();
    return rnia_report("test_rnia_error");
}
