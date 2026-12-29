/* Independent verification: VM-0 calls 鈥?bytecode-to-bytecode, recursion,
 * native JFunction and JCallable dynamic dispatch, step accounting.
 *
 * Contract: docs/RUNTIME_NATIVE_VM_CORE_CONTRACT.md sections 4.3/5.5/7,
 * matrix rows VM-0-P-09..12. Built on the public API; the step-budget probe
 * observes the frozen JVm layout (contract 5.1). */
#include "vm0_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* ---- Native callback instrumentation ---- */

static size_t g_seen_argc = 999;
static JValue g_seen_arg0;
static JValue g_seen_arg1;
static size_t g_bump_count = 0;
static uint64_t g_steps_probe = 0;
static JValue g_factory_fn;      /* bytecode fn handed back by the factory */
static bool g_factory_ready = false;

/* add2(a, b) -> BIGINT add; records argc and copies of the two args. */
static JResult cb_add2(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    CHECK(s != NULL);
    g_seen_argc = argc;
    if (argc >= 1) g_seen_arg0 = args[0];
    if (argc >= 2) g_seen_arg1 = args[1];
    CHECK_C(argc == 2);
    *out = j_bigint_add(s, args[0], args[1]);
    return JR_OK;
}

/* Always fails with a non-VM error code (pass-through probe). */
static JResult cb_fail(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)s; (void)args; (void)argc; (void)out;
    return JR_ERR_RANGE;
}

/* Zero-arity factory: returns a bytecode function handle to the VM. */
static JResult cb_factory(JState* s, const JValue* args, size_t argc,
                          JValue* out) {
    (void)s; (void)args; (void)argc;
    CHECK_C(g_factory_ready);
    *out = g_factory_fn;
    return JR_OK;
}

/* Zero-arity counter; records the VM step budget seen mid-run. */
static JResult cb_bump(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)args; (void)argc;
    g_bump_count++;
    g_steps_probe = s->vm.steps_left;   /* white-box: frozen JVm layout */
    *out = j_value_null();
    return JR_OK;
}

static JValue vm0_native(JState* s, const char* name, size_t arity,
                         JNativeFn fn) {
    JValue nm = vm0_strz(s, name);
    JValue f = j_function_new(s, nm, arity, false, fn);
    CHECK(f.tag == JV_FUNCTION);
    return f;
}

static void vm0_expect_big(JState* s, JValue out, const char* expected) {
    CHECK_C(j_value_is_int(out));
    CHECK_C(vm0_big_is(s, out, expected));
}

/* ---- VM-0-P-09: bytecode calls, recursion, call chains ---- */

static void test_bytecode_calls(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* callee sum3(a, b, c) = a + b + c. */
    uint32_t sum3_code[6];
    sum3_code[0] = vm0_u(JO_LOAD_LOCAL, 0);
    sum3_code[1] = vm0_u(JO_LOAD_LOCAL, 1);
    sum3_code[2] = vm0_u(JO_ADD, 0);
    sum3_code[3] = vm0_u(JO_LOAD_LOCAL, 2);
    sum3_code[4] = vm0_u(JO_ADD, 0);
    sum3_code[5] = vm0_u(JO_RET, 0);
    JValue sum3 = vm0_fn(s, "sum3", 3, 3, NULL, 0, sum3_code, 6);
    j_root_push(s, &sum3);

    /* caller: sum3(10, 20, 30) + 1 -> arg assembly and result reuse. */
    JValue ck[5];
    ck[0] = sum3;
    ck[1] = vm0_big_i64(s, 10);
    ck[2] = vm0_big_i64(s, 20);
    ck[3] = vm0_big_i64(s, 30);
    ck[4] = vm0_big_i64(s, 1);
    uint32_t caller_code[8];
    caller_code[0] = vm0_u(JO_LOAD_CONST, 0);    /* callee first */
    caller_code[1] = vm0_u(JO_LOAD_CONST, 1);    /* a */
    caller_code[2] = vm0_u(JO_LOAD_CONST, 2);    /* b */
    caller_code[3] = vm0_u(JO_LOAD_CONST, 3);    /* c */
    caller_code[4] = vm0_u(JO_CALL, 3);
    caller_code[5] = vm0_u(JO_LOAD_CONST, 4);    /* one */
    caller_code[6] = vm0_u(JO_ADD, 0);
    caller_code[7] = vm0_u(JO_RET, 0);
    JValue caller = vm0_fn(s, "caller", 0, 0, ck, 5, caller_code, 8);
    j_root_push(s, &caller);
    {
        JValue out;
        CHECK_C(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
        vm0_expect_big(s, out, "61");
    }

    /* Linear two-function chain: g(x) = f(f(x)), f(x) = x + 1. */
    JValue fk[1];
    fk[0] = vm0_big_i64(s, 1);
    uint32_t f_code[4];
    f_code[0] = vm0_u(JO_LOAD_LOCAL, 0);
    f_code[1] = vm0_u(JO_LOAD_CONST, 0);
    f_code[2] = vm0_u(JO_ADD, 0);
    f_code[3] = vm0_u(JO_RET, 0);
    JValue f = vm0_fn(s, "f", 1, 1, fk, 1, f_code, 4);
    j_root_push(s, &f);
    JValue gk[2];
    gk[0] = f;
    gk[1] = vm0_big_i64(s, 1);
    uint32_t g_code[8];
    g_code[0] = vm0_u(JO_LOAD_CONST, 0);         /* f */
    g_code[1] = vm0_u(JO_LOAD_LOCAL, 0);         /* x */
    g_code[2] = vm0_u(JO_CALL, 1);               /* f(x) */
    g_code[3] = vm0_u(JO_STORE_LOCAL, 0);        /* t = f(x) */
    g_code[4] = vm0_u(JO_LOAD_CONST, 0);         /* f */
    g_code[5] = vm0_u(JO_LOAD_LOCAL, 0);         /* t */
    g_code[6] = vm0_u(JO_CALL, 1);               /* f(t) */
    g_code[7] = vm0_u(JO_RET, 0);
    JValue g = vm0_fn(s, "g", 1, 1, gk, 2, g_code, 8);
    j_root_push(s, &g);
    {
        JValue args[1];
        args[0] = vm0_big_i64(s, 5);
        JValue out;
        CHECK_C(j_vm_run(s, g, args, 1, &out) == JR_OK);
        vm0_expect_big(s, out, "7");
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_recursion_factorial(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* fact(n): if n < 1 return 1 else n * fact(n - 1). Self reference goes
     * through set_const after construction (contract 2.2). */
    JValue k[2];
    k[0] = vm0_big_i64(s, 1);        /* one */
    k[1] = j_value_null();           /* self slot, filled below */
    uint32_t code[14];
    size_t ci = 0;
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 0);        /* 0  n */
    code[ci++] = vm0_u(JO_LOAD_CONST, 0);        /* 1  one */
    code[ci++] = vm0_u(JO_CMP_LT, 0);            /* 2  n < 1 */
    code[ci++] = vm0_u(JO_JUMP_IF_FALSE, 6);     /* 3  */
    code[ci++] = vm0_u(JO_LOAD_CONST, 0);        /* 4  ret 1 */
    code[ci++] = vm0_u(JO_RET, 0);               /* 5  */
    code[ci++] = vm0_u(JO_LOAD_CONST, 1);        /* 6  self */
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 0);        /* 7  n */
    code[ci++] = vm0_u(JO_LOAD_CONST, 0);        /* 8  one */
    code[ci++] = vm0_u(JO_SUB, 0);               /* 9  n - 1 */
    code[ci++] = vm0_u(JO_CALL, 1);              /* 10 fact(n-1) */
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 0);        /* 11 n */
    code[ci++] = vm0_u(JO_MUL, 0);               /* 12 n * fact(n-1) */
    code[ci++] = vm0_u(JO_RET, 0);               /* 13 */
    CHECK_C(ci == 14);

    JValue fact = vm0_fn(s, "fact", 1, 1, k, 2, code, 14);
    j_root_push(s, &fact);
    j_vm_function_set_const(s, fact, 1, fact);
    CHECK_C(j_vm_function_const_at(s, fact, 1).as.ptr == fact.as.ptr);

    /* fact(5) = 120, fact(0) = 1, fact(12) = 479001600. */
    {
        JValue args[1];
        JValue out;
        args[0] = vm0_big_i64(s, 5);
        CHECK_C(j_vm_run(s, fact, args, 1, &out) == JR_OK);
        vm0_expect_big(s, out, "120");
        args[0] = vm0_big_i64(s, 0);
        CHECK_C(j_vm_run(s, fact, args, 1, &out) == JR_OK);
        vm0_expect_big(s, out, "1");
        args[0] = vm0_big_i64(s, 12);
        CHECK_C(j_vm_run(s, fact, args, 1, &out) == JR_OK);
        vm0_expect_big(s, out, "479001600");
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-10: native JFunction through JO_CALL ---- */

static void test_native_calls(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue add2 = vm0_native(s, "add2", 2, cb_add2);
    j_root_push(s, &add2);

    /* add2(7, 35) = 42 with args delivered in order. */
    JValue k[3];
    k[0] = add2;
    k[1] = vm0_big_i64(s, 7);
    k[2] = vm0_big_i64(s, 35);
    uint32_t code[5];
    code[0] = vm0_u(JO_LOAD_CONST, 0);
    code[1] = vm0_u(JO_LOAD_CONST, 1);
    code[2] = vm0_u(JO_LOAD_CONST, 2);
    code[3] = vm0_u(JO_CALL, 2);
    code[4] = vm0_u(JO_RET, 0);
    JValue caller = vm0_fn(s, "nat_call", 0, 0, k, 3, code, 5);
    j_root_push(s, &caller);
    {
        g_seen_argc = 999;
        JValue out;
        CHECK_C(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
        vm0_expect_big(s, out, "42");
        CHECK_C(g_seen_argc == 2);
        CHECK_C(j_value_is_int(g_seen_arg0) &&
                vm0_big_is(s, g_seen_arg0, "7"));
        CHECK_C(j_value_is_int(g_seen_arg1) &&
                vm0_big_is(s, g_seen_arg1, "35"));
    }

    /* Callback error codes pass through unchanged as the run result. */
    JValue fail_fn = vm0_native(s, "fail", 0, cb_fail);
    j_root_push(s, &fail_fn);
    JValue fk[1];
    fk[0] = fail_fn;
    uint32_t fcode[3];
    fcode[0] = vm0_u(JO_LOAD_CONST, 0);
    fcode[1] = vm0_u(JO_CALL, 0);
    fcode[2] = vm0_u(JO_RET, 0);
    JValue fcaller = vm0_fn(s, "fail_call", 0, 0, fk, 1, fcode, 3);
    j_root_push(s, &fcaller);
    {
        JValue out;
        JValue sentinel = vm0_strz(s, "sentinel");
        out = sentinel;
        CHECK_C(j_vm_run(s, fcaller, NULL, 0, &out) == JR_ERR_RANGE);
        CHECK_C(out.as.ptr == sentinel.as.ptr);       /* *out unwritten */
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_RANGE);            /* original code */
    }

    /* Factory callback hands a bytecode fn back; the VM calls it (7.3). */
    JValue one[1];
    one[0] = vm0_big_i64(s, 1);
    uint32_t add1_code[4];
    add1_code[0] = vm0_u(JO_LOAD_LOCAL, 0);
    add1_code[1] = vm0_u(JO_LOAD_CONST, 0);
    add1_code[2] = vm0_u(JO_ADD, 0);
    add1_code[3] = vm0_u(JO_RET, 0);
    g_factory_fn = vm0_fn(s, "add1", 1, 1, one, 1, add1_code, 4);
    j_root_push(s, &g_factory_fn);
    g_factory_ready = true;

    JValue factory = vm0_native(s, "get_adder", 0, cb_factory);
    j_root_push(s, &factory);
    JValue gk[2];
    gk[0] = factory;
    gk[1] = vm0_big_i64(s, 7);
    uint32_t gcode[5];
    gcode[0] = vm0_u(JO_LOAD_CONST, 0);          /* get_adder */
    gcode[1] = vm0_u(JO_CALL, 0);                /* -> bytecode add1 */
    gcode[2] = vm0_u(JO_LOAD_CONST, 1);          /* 7 */
    gcode[3] = vm0_u(JO_CALL, 1);                /* add1(7) */
    gcode[4] = vm0_u(JO_RET, 0);
    JValue gcaller = vm0_fn(s, "factory_call", 0, 0, gk, 2, gcode, 5);
    j_root_push(s, &gcaller);
    {
        JValue out;
        CHECK_C(j_vm_run(s, gcaller, NULL, 0, &out) == JR_OK);
        vm0_expect_big(s, out, "8");
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-11: JCallable dynamic dispatch via JO_CALL ---- */

static void test_callable_calls(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue add2 = vm0_native(s, "add2", 2, cb_add2);
    j_root_push(s, &add2);

    /* Unbound callable. */
    JValue callable = j_callable_from_function(s, add2);
    j_root_push(s, &callable);
    CHECK_C(callable.tag == JV_CALLABLE);
    {
        JValue k[3];
        k[0] = callable;
        k[1] = vm0_big_i64(s, 7);
        k[2] = vm0_big_i64(s, 35);
        uint32_t code[5];
        code[0] = vm0_u(JO_LOAD_CONST, 0);
        code[1] = vm0_u(JO_LOAD_CONST, 1);
        code[2] = vm0_u(JO_LOAD_CONST, 2);
        code[3] = vm0_u(JO_CALL, 2);
        code[4] = vm0_u(JO_RET, 0);
        JValue caller = vm0_fn(s, "cb_call", 0, 0, k, 3, code, 5);
        j_root_push(s, &caller);
        g_seen_argc = 999;
        JValue out;
        CHECK_C(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
        vm0_expect_big(s, out, "42");
        CHECK_C(g_seen_argc == 2);          /* receiver never injected */
    }

    /* Bound callable: receiver carried by the callable, not in args. */
    JValue receiver = vm0_strz(s, "receiver");
    j_root_push(s, &receiver);
    JValue bound = j_callable_bind(s, callable, receiver);
    j_root_push(s, &bound);
    CHECK_C(j_callable_receiver(s, bound).as.ptr == receiver.as.ptr);
    CHECK_C(j_callable_function(s, bound).as.ptr == add2.as.ptr);
    {
        JValue k[3];
        k[0] = bound;
        k[1] = vm0_big_i64(s, 100);
        k[2] = vm0_big_i64(s, 23);
        uint32_t code[5];
        code[0] = vm0_u(JO_LOAD_CONST, 0);
        code[1] = vm0_u(JO_LOAD_CONST, 1);
        code[2] = vm0_u(JO_LOAD_CONST, 2);
        code[3] = vm0_u(JO_CALL, 2);
        code[4] = vm0_u(JO_RET, 0);
        JValue caller = vm0_fn(s, "bcb_call", 0, 0, k, 3, code, 5);
        j_root_push(s, &caller);
        g_seen_argc = 999;
        JValue out;
        CHECK_C(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
        vm0_expect_big(s, out, "123");
        CHECK_C(g_seen_argc == 2);          /* exactly the pushed args */
    }

    /* Identity of the bound callable through the EQ opcode. */
    {
        JValue k[1];
        k[0] = bound;
        uint32_t code[4];
        code[0] = vm0_u(JO_LOAD_CONST, 0);
        code[1] = vm0_u(JO_DUP, 0);
        code[2] = vm0_u(JO_EQ, 0);
        code[3] = vm0_u(JO_RET, 0);
        JValue eqfn = vm0_fn(s, "cb_eq", 0, 0, k, 1, code, 4);
        j_root_push(s, &eqfn);
        JValue out;
        CHECK_C(j_vm_run(s, eqfn, NULL, 0, &out) == JR_OK);
        CHECK_C(out.tag == JV_BOOL && out.as.b == true);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-12: step budget is observable and exact ---- */

static void test_step_counting(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue bump = vm0_native(s, "bump", 0, cb_bump);
    j_root_push(s, &bump);

    /* Infinite loop of LC0; CALL 0; JUMP 0 鈥?each iteration is exactly
     * 3 steps and one bump (contract 5.5: CALL itself is 1 step, the
     * callback body is not counted). */
    JValue k[1];
    k[0] = bump;
    uint32_t code[3];
    code[0] = vm0_u(JO_LOAD_CONST, 0);
    code[1] = vm0_u(JO_CALL, 0);
    code[2] = vm0_u(JO_JUMP, 0);
    JValue loop = vm0_fn(s, "bumploop", 0, 0, k, 1, code, 3);
    j_root_push(s, &loop);

    /* Budget 10: LC,CALL,JUMP x3 = 9 steps (3 bumps), then the 10th step is
     * the 4th LC; the 11th dispatch hits the limit. Exactly 3 bumps ran. */
    j_vm_set_limits(s, 10, 256, 1u << 20);
    g_bump_count = 0;
    {
        JValue out;
        CHECK_C(j_vm_run(s, loop, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        CHECK_C(g_bump_count == 3);
    }
    /* Budget resets per entry run: another run bumps 3 more. */
    {
        JValue out;
        CHECK_C(j_vm_run(s, loop, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        CHECK_C(g_bump_count == 6);
    }

    /* Budget observable: LC0 is step 1, CALL 0 is step 2; when the callback
     * runs, steps_left == budget - 2 (contract 5.5 check-then-decrement). */
    uint32_t pcode[3];
    pcode[0] = vm0_u(JO_LOAD_CONST, 0);
    pcode[1] = vm0_u(JO_CALL, 0);
    pcode[2] = vm0_u(JO_RET, 0);
    JValue probe = vm0_fn(s, "bump1", 0, 0, k, 1, pcode, 3);
    j_root_push(s, &probe);

    j_vm_set_limits(s, 0, 0, 0);                 /* defaults, contract 5.1 */
    g_bump_count = 0;
    g_steps_probe = 0;
    {
        JValue out;
        CHECK_C(j_vm_run(s, probe, NULL, 0, &out) == JR_OK);
        CHECK_C(g_bump_count == 1);
        CHECK_C(g_steps_probe == UINT64_C(10000000) - 2);
    }

    j_vm_set_limits(s, UINT64_MAX, SIZE_MAX, SIZE_MAX);
    g_bump_count = 0;
    g_steps_probe = 0;
    {
        JValue out;
        CHECK_C(j_vm_run(s, probe, NULL, 0, &out) == JR_OK);
        CHECK_C(g_bump_count == 1);
        CHECK_C(g_steps_probe == UINT64_MAX - 2);
    }

    /* A finite loop runs to completion under the default budget. */
    JValue fk[3];
    fk[0] = bump;
    fk[1] = vm0_big_i64(s, 1);
    fk[2] = vm0_big_i64(s, 5);
    uint32_t fcode[13];
    size_t ci = 0;
    fcode[ci++] = vm0_u(JO_LOAD_CONST, 2);       /* 0  five */
    fcode[ci++] = vm0_u(JO_STORE_LOCAL, 0);      /* 1  i = 5 */
    fcode[ci++] = vm0_u(JO_LOAD_CONST, 0);       /* 2  loop: bump */
    fcode[ci++] = vm0_u(JO_CALL, 0);             /* 3  */
    fcode[ci++] = vm0_u(JO_LOAD_LOCAL, 0);       /* 4  */
    fcode[ci++] = vm0_u(JO_LOAD_CONST, 1);       /* 5  one */
    fcode[ci++] = vm0_u(JO_SUB, 0);              /* 6  i - 1 */
    fcode[ci++] = vm0_u(JO_STORE_LOCAL, 0);      /* 7  */
    fcode[ci++] = vm0_u(JO_LOAD_LOCAL, 0);       /* 8  */
    fcode[ci++] = vm0_u(JO_LOAD_CONST, 1);       /* 9  */
    fcode[ci++] = vm0_u(JO_CMP_LT, 0);           /* 10 i < 1 */
    fcode[ci++] = vm0_u(JO_JUMP_IF_FALSE, 2);    /* 11 */
    fcode[ci++] = vm0_u(JO_RET, 0);              /* 12 */
    CHECK_C(ci == 13);
    JValue finite = vm0_fn(s, "bump5", 0, 1, fk, 3, fcode, 13);
    j_root_push(s, &finite);

    j_vm_set_limits(s, 0, 0, 0);                 /* restore defaults */
    g_bump_count = 0;
    {
        JValue out;
        CHECK_C(j_vm_run(s, finite, NULL, 0, &out) == JR_OK);
        CHECK_C(g_bump_count == 5);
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
    test_bytecode_calls();
    test_recursion_factorial();
    test_native_calls();
    test_callable_calls();
    test_step_counting();
    return vm0_report("test_vm0_call");
}
