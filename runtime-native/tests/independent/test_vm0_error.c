/* Independent verification: VM-0 errors and limits 鈥?runtime type errors,
 * arity mismatches, operand-stack/depth/slot violations, step budget,
 * zero-side-effect entry preflight and whole-run unwind.
 *
 * Contract: docs/RUNTIME_NATIVE_VM_CORE_CONTRACT.md sections 4.2/5.2/5.4/
 * 5.5/5.6/8, matrix rows VM-0-N-03..08. White-box assertions observe the
 * frozen JVm layout (contract 5.1). */
#include "vm0_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static JResult cb_fail_range(JState* s, const JValue* args, size_t argc,
                             JValue* out) {
    (void)s; (void)args; (void)argc; (void)out;
    return JR_ERR_RANGE;
}

static size_t g_seen_argc = 999;

static JResult cb_add2(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)args;
    g_seen_argc = argc;
    CHECK_C(argc == 2);
    *out = j_bigint_add(s, args[0], args[1]);
    return JR_OK;
}

static JValue vm0_native(JState* s, const char* name, size_t arity,
                         JNativeFn fn) {
    JValue nm = vm0_strz(s, name);
    JValue f = j_function_new(s, nm, arity, false, fn);
    CHECK(f.tag == JV_FUNCTION);
    return f;
}

static JValue vm0_big1(JState* s, long long v) {
    return j_bigint_from_i64(s, (int64_t)v);
}

/* Run `fn` with no args and require exactly `want` with `want_ip`/`want_line`
 * in last_error; *out must stay unwritten. */
static void vm0_expect_run_error(JState* s, JValue fn, JResult want,
                                 size_t want_ip, uint32_t want_line) {
    JValue out;
    out = j_value_float(-777.0);                 /* sentinel */
    JResult r = j_vm_run(s, fn, NULL, 0, &out);
    if (r != want) {
        JVmErrorInfo dbg;
        j_vm_last_error(s, &dbg);
        fprintf(stderr, "RUN RESULT MISMATCH: got=%d want=%d "
                        "(want_ip=%zu want_line=%u out_tag=%d) "
                        "err{code=%d ip=%zu line=%u}\n",
                (int)r, (int)want, want_ip, want_line, (int)out.tag,
                (int)dbg.code, dbg.ip, dbg.line);
    }
    CHECK_C(r == want);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == -777.0);
    JVmErrorInfo err;
    j_vm_last_error(s, &err);
    CHECK_C(err.code == want);
    CHECK_C(err.fn.as.ptr == fn.as.ptr);
    CHECK_C(err.ip == want_ip);
    CHECK_C(err.line == want_line);
    /* Whole-run unwind leaves no residue (white-box, contract 5.6). */
    CHECK_C(s->vm.frame_len == 0);
    CHECK_C(s->vm.stack_len == 0);
    CHECK_C(!s->vm.running);
}

/* Build a 0-arity, 0-local function with the given code and a line table
 * lines[i] = 10 + i (so line diagnostics are observable). */
static JValue vm0_err_fn(JState* s, const JValue* constants, size_t const_count,
                         const uint32_t* code, size_t code_len) {
    JValue fn = vm0_fn(s, "errfn", 0, 0, constants, const_count, code,
                       code_len);
    uint32_t lines[16];
    for (size_t i = 0; i < code_len && i < 16; ++i) {
        lines[i] = 10u + (uint32_t)i;
    }
    j_vm_function_set_line_table(s, fn, lines);
    return fn;
}

/* ---- VM-0-N-03: runtime type errors with fn/ip/line diagnostics ---- */

static void test_type_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue big = vm0_big1(s, 5);
    JValue f2 = j_value_float(2.5);

    /* ADD BIGINT x FLOAT -> BAD_TAG at the ADD unit. */
    {
        JValue k[2] = {big, f2};
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_LOAD_CONST, 1),
                            vm0_u(JO_ADD, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 2, code, 4);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 2, 12);
    }
    /* ADD BOOL pair -> BAD_TAG. */
    {
        JValue k[2] = {j_value_bool(true), j_value_bool(false)};
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_LOAD_CONST, 1),
                            vm0_u(JO_ADD, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 2, code, 4);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 2, 12);
    }
    /* CMP_LT BOOL pair; CMP_LT NULL pair; CMP_GT container pair. */
    {
        JValue k[2] = {j_value_bool(true), j_value_bool(false)};
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_LOAD_CONST, 1),
                            vm0_u(JO_CMP_LT, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 2, code, 4);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 2, 12);
    }
    {
        JValue k[2] = {j_value_null(), j_value_null()};
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_LOAD_CONST, 1),
                            vm0_u(JO_CMP_LT, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 2, code, 4);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 2, 12);
    }
    {
        JValue arr = j_array_new(s);
        JValue k[2] = {arr, arr};
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_LOAD_CONST, 1),
                            vm0_u(JO_CMP_GT, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 2, code, 4);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 2, 12);
    }
    /* JUMP_IF_FALSE / JUMP_IF_TRUE with non-bool conditions. */
    {
        JValue k[1] = {big};
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_JUMP_IF_FALSE, 3),
                            vm0_u(JO_NOP, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 1, code, 4);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 1, 11);
    }
    {
        JValue k[1] = {vm0_strz(s, "cond")};
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_JUMP_IF_TRUE, 3),
                            vm0_u(JO_NOP, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 1, code, 4);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 1, 11);
    }
    /* NOT with a non-bool operand. */
    {
        JValue k[1] = {f2};
        uint32_t code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_NOT, 0),
                            vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 1, code, 3);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 1, 11);
    }
    /* CALL with non-callable callee tags: FLOAT and JV_NULL. */
    {
        JValue k[1] = {f2};
        uint32_t code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_CALL, 0),
                            vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 1, code, 3);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 1, 11);
    }
    {
        JValue k[1] = {j_value_null()};
        uint32_t code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_CALL, 0),
                            vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 1, code, 3);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 1, 11);
    }
    /* String callee is also not callable (CALL 0 so the dispatch itself
     * rejects the tag; with argc>0 the operand-availability check would
     * legitimately fire first). */
    {
        JValue k[1] = {vm0_strz(s, "callee")};
        uint32_t code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_CALL, 0),
                            vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 1, code, 3);
        vm0_expect_run_error(s, fn, JR_ERR_BAD_TAG, 1, 11);
    }

    /* A successful run clears last_error (contract 5.6). */
    {
        uint32_t code[2] = {vm0_u(JO_LOAD_TRUE, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_fn(s, "good", 0, 0, NULL, 0, code, 2);
        JValue out;
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_OK);
        CHECK_C(j_value_is_null(err.fn));
        CHECK_C(err.ip == 0 && err.line == 0);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-N-04: CALL arity mismatches ---- */

static void test_arity_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Bytecode callee with arity 2 called with argc 1 -> JR_ERR_ARITY. */
    {
        uint32_t callee_code[3];
        callee_code[0] = vm0_u(JO_LOAD_LOCAL, 0);
        callee_code[1] = vm0_u(JO_LOAD_LOCAL, 1);
        callee_code[2] = vm0_u(JO_RET, 0);
        JValue callee = vm0_fn(s, "callee2", 2, 2, NULL, 0, callee_code, 3);
        j_root_push(s, &callee);
        JValue k[2];
        k[0] = callee;
        k[1] = vm0_big1(s, 1);                   /* only one arg */
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_LOAD_CONST, 1),
                            vm0_u(JO_CALL, 1), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 2, code, 4);
        vm0_expect_run_error(s, fn, JR_ERR_ARITY, 2, 12);
    }

    /* Native callee arity mismatch passes JR_ERR_ARITY through; the callback
     * is not entered. */
    {
        JValue add2 = vm0_native(s, "add2", 2, cb_add2);
        j_root_push(s, &add2);
        JValue k[2];
        k[0] = add2;
        k[1] = vm0_big1(s, 7);
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_LOAD_CONST, 1),
                            vm0_u(JO_CALL, 1), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 2, code, 4);
        g_seen_argc = 999;
        vm0_expect_run_error(s, fn, JR_ERR_ARITY, 2, 12);
        CHECK_C(g_seen_argc == 999);             /* not entered */
    }

    /* Callable callee arity mismatch -> JR_ERR_ARITY as well. */
    {
        JValue add2 = vm0_native(s, "add2b", 2, cb_add2);
        JValue callable = j_callable_from_function(s, add2);
        j_root_push(s, &callable);
        JValue k[1];
        k[0] = callable;
        uint32_t code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_CALL, 0),
                            vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 1, code, 3);
        g_seen_argc = 999;
        vm0_expect_run_error(s, fn, JR_ERR_ARITY, 1, 11);
        CHECK_C(g_seen_argc == 999);
    }

    /* Entry-level arity is N-07 territory; here only the CALL path. */

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-N-05: operand-stack violations, depth and slot limits ---- */

/* Infinite self-recursion: constants[0] = self (filled by caller). */
static JValue vm0_self_call_fn(JState* s) {
    uint32_t code[2] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_CALL, 0)};
    JValue k[1];
    k[0] = j_value_null();
    JValue fn = vm0_fn(s, "spin", 0, 0, k, 1, code, 2);
    j_vm_function_set_const(s, fn, 0, fn);
    return fn;
}

static void test_stack_violations(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* POP / DUP / STORE_LOCAL / NOT on an empty operand area. */
    {
        uint32_t code[2] = {vm0_u(JO_POP, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, NULL, 0, code, 2);
        vm0_expect_run_error(s, fn, JR_ERR_VM_STACK_OVERFLOW, 0, 10);
    }
    {
        uint32_t code[2] = {vm0_u(JO_DUP, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, NULL, 0, code, 2);
        vm0_expect_run_error(s, fn, JR_ERR_VM_STACK_OVERFLOW, 0, 10);
    }
    {
        /* STORE_LOCAL needs a valid local index (V4), so this fn has one
         * local slot; the operand area is still empty. */
        uint32_t code[2] = {vm0_u(JO_STORE_LOCAL, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_fn(s, "storeempty", 0, 1, NULL, 0, code, 2);
        uint32_t lines[2] = {10, 11};
        j_vm_function_set_line_table(s, fn, lines);
        vm0_expect_run_error(s, fn, JR_ERR_VM_STACK_OVERFLOW, 0, 10);
    }
    {
        uint32_t code[2] = {vm0_u(JO_NOT, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, NULL, 0, code, 2);
        vm0_expect_run_error(s, fn, JR_ERR_VM_STACK_OVERFLOW, 0, 10);
    }
    {
        uint32_t code[2] = {vm0_u(JO_JUMP_IF_FALSE, 1), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, NULL, 0, code, 2);
        vm0_expect_run_error(s, fn, JR_ERR_VM_STACK_OVERFLOW, 0, 10);
    }
    /* ADD with only one operand. */
    {
        JValue k[1] = {vm0_big1(s, 1)};
        uint32_t code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_ADD, 0),
                            vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 1, code, 3);
        vm0_expect_run_error(s, fn, JR_ERR_VM_STACK_OVERFLOW, 1, 11);
    }
    /* CALL with fewer than argc+1 values present. */
    {
        JValue callee = vm0_self_call_fn(s);
        /* Replace the self-reference with a real arity-2 target first? Not
         * needed: the stack underflow is detected before dispatch. */
        j_root_push(s, &callee);
        JValue k[2];
        k[0] = callee;
        k[1] = vm0_big1(s, 1);
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_LOAD_CONST, 1),
                            vm0_u(JO_CALL, 2), vm0_u(JO_RET, 0)};
        JValue fn = vm0_err_fn(s, k, 2, code, 4);
        vm0_expect_run_error(s, fn, JR_ERR_VM_STACK_OVERFLOW, 2, 12);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_depth_and_slot_limits(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Default depth (256): infinite self-recursion must end with
     * JR_ERR_VM_STACK_OVERFLOW, not a host crash (contract 5.4). */
    {
        JValue spin = vm0_self_call_fn(s);
        j_root_push(s, &spin);
        JValue out;
        out = j_value_float(-777.0);
        CHECK_C(j_vm_run(s, spin, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(out.as.f == -777.0);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(err.ip == 1);                    /* the CALL unit */
    }

    /* Custom depth 4: the 5th frame is rejected. */
    {
        JValue spin = vm0_self_call_fn(s);
        j_root_push(s, &spin);
        j_vm_set_limits(s, UINT64_MAX, 4, SIZE_MAX);
        JValue out;
        CHECK_C(j_vm_run(s, spin, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(err.ip == 1);
        j_vm_set_limits(s, 0, 0, 0);             /* restore defaults */
    }

    /* Slot limit 32: entry frame uses 1 slot; the push that would need slot
     * 33 fails at the 32nd LOAD_CONST (ip 31). */
    {
        JValue k[1];
        k[0] = vm0_big1(s, 1);
        uint32_t code[41];
        for (size_t i = 0; i < 40; ++i) code[i] = vm0_u(JO_LOAD_CONST, 0);
        code[40] = vm0_u(JO_RET, 0);
        JValue fn = vm0_fn(s, "deep", 0, 0, k, 1, code, 41);
        j_root_push(s, &fn);
        j_vm_set_limits(s, UINT64_MAX, SIZE_MAX, 32);
        JValue out;
        out = j_value_float(-777.0);             /* sentinel */
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(out.as.f == -777.0);             /* *out untouched */
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(err.ip == 31);
        j_vm_set_limits(s, 0, 0, 0);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-N-06: step budget behavior ---- */

static void test_step_limits(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* JUMP self-loop burns exactly the budget then fails; the pending
     * instruction is the loop head (ip 0). */
    {
        uint32_t code[1] = {vm0_u(JO_JUMP, 0)};
        JValue fn = vm0_fn(s, "selfloop", 0, 0, NULL, 0, code, 1);
        j_root_push(s, &fn);
        j_vm_set_limits(s, 5, SIZE_MAX, SIZE_MAX);
        JValue out;
        out = j_value_float(-777.0);
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        CHECK_C(out.as.f == -777.0);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_STEP_LIMIT);
        CHECK_C(err.fn.as.ptr == fn.as.ptr);
        CHECK_C(err.ip == 0);
        CHECK_C(err.line == 0);
    }

    /* Budget resets at every entry: two runs with budget 3 both fail on the
     * same 4-step program; a bigger third run succeeds. */
    {
        JValue k[2];
        k[0] = vm0_big1(s, 2);
        k[1] = vm0_big1(s, 3);
        uint32_t code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_LOAD_CONST, 1),
                            vm0_u(JO_ADD, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_fn(s, "twoplusthree", 0, 0, k, 2, code, 4);
        j_root_push(s, &fn);
        j_vm_set_limits(s, 3, SIZE_MAX, SIZE_MAX);
        JValue out;
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        j_vm_set_limits(s, 10, SIZE_MAX, SIZE_MAX);
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK_C(j_value_is_int(out) && vm0_big_is(s, out, "5"));
    }

    /* set_limits(0, ..) restores the (large) default: a 100-step program
     * succeeds after previously failing with budget 3. */
    {
        uint32_t code[100];
        for (size_t i = 0; i < 99; ++i) code[i] = vm0_u(JO_NOP, 0);
        code[99] = vm0_u(JO_RET, 0);
        JValue fn = vm0_fn(s, "hundred", 0, 0, NULL, 0, code, 100);
        j_root_push(s, &fn);
        j_vm_set_limits(s, 3, SIZE_MAX, SIZE_MAX);
        JValue out;
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        j_vm_set_limits(s, 0, SIZE_MAX, SIZE_MAX);
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK_C(j_value_is_null(out));
    }

    j_vm_set_limits(s, 0, 0, 0);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-N-07: entry preflight failures have zero side effects ---- */

static void test_preflight(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    uint32_t ret1[1] = {vm0_u(JO_RET, 0)};
    JValue good = vm0_fn(s, "goodfn", 1, 1, NULL, 0, ret1, 1);
    j_root_push(s, &good);
    JValue native = vm0_native(s, "nat", 0, cb_fail_range);
    j_root_push(s, &native);

    size_t count0 = j_gc_object_count(s);

    /* Preflight 3: entry handle is not a bytecode function. */
    {
        JValue out;
        out = j_value_float(-777.0);
        CHECK_C(j_vm_run(s, j_value_null(), NULL, 0, &out) == JR_ERR_BAD_TAG);
        CHECK_C(out.as.f == -777.0);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_BAD_TAG);
        CHECK_C(j_value_is_null(err.fn));
        CHECK_C(err.ip == 0 && err.line == 0);
        CHECK_C(j_gc_object_count(s) == count0);
        CHECK_C(s->vm.frame_len == 0 && s->vm.stack_len == 0);
        CHECK_C(!s->vm.running);
    }
    {
        JValue out;
        out = j_value_float(-777.0);
        CHECK_C(j_vm_run(s, native, NULL, 0, &out) == JR_ERR_BAD_TAG);
        CHECK_C(out.as.f == -777.0);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_BAD_TAG);
        CHECK_C(err.fn.as.ptr == native.as.ptr);
        CHECK_C(j_gc_object_count(s) == count0);
        CHECK_C(s->vm.frame_len == 0 && s->vm.stack_len == 0);
    }

    /* Preflight 4: entry arity mismatch. */
    {
        JValue out;
        out = j_value_float(-777.0);
        JValue args[2] = {vm0_big1(s, 1), vm0_big1(s, 2)};
        size_t count_args = j_gc_object_count(s);   /* +2 bigint objects */
        CHECK_C(j_vm_run(s, good, args, 2, &out) == JR_ERR_ARITY);
        CHECK_C(out.as.f == -777.0);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_ARITY);
        CHECK_C(err.fn.as.ptr == good.as.ptr);
        CHECK_C(err.ip == 0 && err.line == 0);
        CHECK_C(j_gc_object_count(s) == count_args); /* run added nothing */
        CHECK_C(!s->vm.running);
    }
    {
        JValue out;
        out = j_value_float(-777.0);
        size_t count_here = j_gc_object_count(s);
        CHECK_C(j_vm_run(s, good, NULL, 0, &out) == JR_ERR_ARITY);
        CHECK_C(out.as.f == -777.0);
        CHECK_C(j_gc_object_count(s) == count_here);
    }

    /* Preflight 5: structural validation failure keeps the validator's
     * first-offending-unit diagnostics (contract 8.2). */
    {
        uint32_t bad_code[3] = {vm0_u(JO_LOAD_NULL, 0), 0x42000000u,
                                vm0_u(JO_RET, 0)};
        JValue bad = vm0_fn(s, "badfn", 0, 0, NULL, 0, bad_code, 3);
        j_root_push(s, &bad);
        count0 = j_gc_object_count(s);           /* name + fn created above */
        JValue out;
        out = j_value_float(-777.0);
        CHECK_C(j_vm_run(s, bad, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
        CHECK_C(out.as.f == -777.0);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_BAD_ENCODING);
        CHECK_C(err.fn.as.ptr == bad.as.ptr);
        CHECK_C(err.ip == 1);                    /* first offending unit */
        CHECK_C(err.line == 0);                  /* no line table */
        CHECK_C(j_gc_object_count(s) == count0);
        CHECK_C(!j_vm_function_is_validated(s, bad));
        CHECK_C(!s->vm.running);
    }

    /* The state is fully usable after all three failures. */
    {
        JValue args[1];
        args[0] = vm0_big1(s, 8);
        JValue out;
        CHECK_C(j_vm_run(s, good, args, 1, &out) == JR_OK);
        CHECK_C(j_value_is_null(out));           /* RET pops nothing */
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-N-08: runtime errors unwind the whole run ---- */

static void test_whole_unwind(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Chain: main -> mid -> bad; bad fails on ADD of two bools. */
    uint32_t bad_code[4] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_LOAD_CONST, 0),
                            vm0_u(JO_ADD, 0), vm0_u(JO_RET, 0)};
    JValue bk[1];
    bk[0] = j_value_bool(true);
    JValue bad = vm0_fn(s, "bad", 0, 0, bk, 1, bad_code, 4);
    j_root_push(s, &bad);

    uint32_t mid_code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_CALL, 0),
                            vm0_u(JO_RET, 0)};
    JValue mk[1];
    mk[0] = bad;
    JValue mid = vm0_fn(s, "mid", 0, 0, mk, 1, mid_code, 3);
    j_root_push(s, &mid);

    uint32_t main_code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_CALL, 0),
                             vm0_u(JO_RET, 0)};
    JValue mnk[1];
    mnk[0] = mid;
    JValue main_fn = vm0_fn(s, "main", 0, 0, mnk, 1, main_code, 3);
    j_root_push(s, &main_fn);

    {
        JValue out;
        out = j_value_float(-777.0);
        CHECK_C(j_vm_run(s, main_fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        CHECK_C(out.as.f == -777.0);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_BAD_TAG);
        /* Diagnostics point at the failing frame, not the entry. */
        CHECK_C(err.fn.as.ptr == bad.as.ptr);
        CHECK_C(err.ip == 2);
        /* Whole-run unwind: state reset (white-box, contract 5.6). */
        CHECK_C(s->vm.frame_len == 0);
        CHECK_C(s->vm.stack_len == 0);
        CHECK_C(!s->vm.running);
    }

    /* The same state runs again normally after the unwind. */
    {
        JValue out;
        CHECK_C(j_vm_run(s, main_fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        /* (Still failing - deterministic program - but cleanly.) */
        CHECK_C(s->vm.frame_len == 0);
    }
    {
        uint32_t ok_code[2] = {vm0_u(JO_LOAD_TRUE, 0), vm0_u(JO_RET, 0)};
        JValue ok = vm0_fn(s, "ok", 0, 0, NULL, 0, ok_code, 2);
        j_root_push(s, &ok);
        JValue out;
        CHECK_C(j_vm_run(s, ok, NULL, 0, &out) == JR_OK);
        CHECK_C(out.tag == JV_BOOL && out.as.b == true);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_OK);
    }

    /* Native error in a deep chain: original code passes through and the
     * failing frame is the CALLing function. */
    {
        JValue nat = vm0_native(s, "boom", 0, cb_fail_range);
        j_root_push(s, &nat);
        uint32_t nmid_code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_CALL, 0),
                                 vm0_u(JO_RET, 0)};
        JValue nmk[1];
        nmk[0] = nat;
        JValue nmid = vm0_fn(s, "nmid", 0, 0, nmk, 1, nmid_code, 3);
        j_root_push(s, &nmid);
        uint32_t nmain_code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_CALL, 0),
                                  vm0_u(JO_RET, 0)};
        JValue nmnk[1];
        nmnk[0] = nmid;
        JValue nmain = vm0_fn(s, "nmain", 0, 0, nmnk, 1, nmain_code, 3);
        j_root_push(s, &nmain);
        JValue out;
        out = j_value_float(-777.0);
        CHECK_C(j_vm_run(s, nmain, NULL, 0, &out) == JR_ERR_RANGE);
        CHECK_C(out.as.f == -777.0);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_RANGE);       /* unchanged original code */
        CHECK_C(err.fn.as.ptr == nmid.as.ptr);   /* the CALLing frame */
        CHECK_C(err.ip == 1);                    /* the CALL unit */
        CHECK_C(s->vm.frame_len == 0 && s->vm.stack_len == 0);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    printf("error: type_errors\n"); test_type_errors();
    printf("error: arity_errors\n"); test_arity_errors();
    printf("error: stack_violations\n"); test_stack_violations();
    printf("error: depth_and_slot_limits\n"); test_depth_and_slot_limits();
    printf("error: step_limits\n"); test_step_limits();
    printf("error: preflight\n"); test_preflight();
    printf("error: whole_unwind\n"); test_whole_unwind();
    return vm0_report("test_vm0_error");
}
