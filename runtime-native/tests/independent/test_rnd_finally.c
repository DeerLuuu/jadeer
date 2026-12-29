/* Independent verification: RN-D finally control flow. Every finally path
 * (exception, normal route, return, implicit end, supersede, override,
 * nested/double finally and END_FINALLY resumption) is exercised through
 * hand-written bytecode that follows the contract's authoring protocol.
 *
 * Contract: docs/RUNTIME_NATIVE_EXCEPTIONS_CONTRACT.md sections 5.4..5.8/
 * 5.11/5.12/8.2 and matrix rows RN-D-P-15..25, RN-D-N-06.
 * Built on the public API; the VM state checks of RN-D-P-24 use the frozen
 * JVm layout. */
#include "rnd_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static JValue sentinel_like(void) {
    return j_value_float(98765.25);
}

/* A tiny ordered event log written by a native callback. Bytecode calls
 * mark(ch) where ch is a JV_FLOAT holding the ASCII code to append. */
static char g_log[128];
static size_t g_log_len = 0;

static void log_reset(void) {
    g_log_len = 0;
    g_log[0] = '\0';
}

static void log_expect(const char* expected) {
    if (g_log_len != strlen(expected) || strcmp(g_log, expected) != 0) {
        fprintf(stderr, "event log mismatch: got '%s' expected '%s'\n",
                g_log, expected);
    }
    CHECK_C(g_log_len == strlen(expected));
    CHECK_C(strcmp(g_log, expected) == 0);
}

static JResult cb_mark(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)s;
    CHECK(argc == 1);
    CHECK(args[0].tag == JV_FLOAT);
    CHECK(g_log_len + 1 < sizeof g_log);
    g_log[g_log_len++] = (char)(int)args[0].as.f;
    g_log[g_log_len] = '\0';
    *out = j_value_null();
    return JR_OK;
}

static size_t g_probe_calls = 0;
static size_t g_probe_stack = 0;
static size_t g_probe_frames = 0;

static JResult cb_probe_stack(JState* s, const JValue* args, size_t argc,
                              JValue* out) {
    (void)args;
    (void)argc;
    g_probe_calls++;
    g_probe_stack = s->vm.stack_len;   /* white-box: frozen JVm layout */
    g_probe_frames = s->vm.frame_len;
    *out = j_value_null();
    return JR_OK;
}

static void expect_vm_idle(JState* s) {
    JVm* vm = &s->vm;
    CHECK_C(vm->frame_len == 0);
    CHECK_C(vm->stack_len == 0);
    CHECK_C(vm->steps_left == 0);
    CHECK_C(vm->running == false);
    CHECK_C(vm->stack_root == 0 && vm->ex_root == 0 && vm->ret_root == 0);
    CHECK_C(vm->scan_frame == 0 && vm->scan_entry == 0 && vm->scan_ip == 0);
    for (size_t i = 0; i < vm->frame_cap && i < 8; ++i) {
        CHECK_C(j_value_is_null(vm->pending_ex[i]));
        CHECK_C(j_value_is_null(vm->pending_ret[i]));
        CHECK_C(vm->frames[i].ret_pending == false);
    }
}

/* ---- RN-D-P-15: exception through finally, then outer EXCEPT ---- */

static void test_throw_path_finally(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "FinBase", j_value_null());
    JValue sub = rnd_class(s, "FinSub", base);
    JValue msg = rnd_strz(s, "through-finally");
    JValue cause = j_throwable_new(s, base, rnd_strz(s, "inner"),
                                   j_value_null());
    JValue ex = j_throwable_new(s, sub, msg, cause);
    JValue markfn = rnd_native(s, "mark", 1, cb_mark);
    JValue probefn = rnd_native(s, "probe", 0, cb_probe_stack);
    JValue k[6];
    k[0] = ex;
    k[1] = markfn;
    k[2] = j_value_float((double)(unsigned char)'F');
    k[3] = j_value_float((double)(unsigned char)'E');
    k[4] = probefn;
    k[5] = base;

    uint32_t code[20];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_THROW, 0);
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_NOP, 0);
    code[4] = rnd_u(JO_LOAD_CONST, 4); /* finally handler: probe stack_len */
    code[5] = rnd_u(JO_CALL, 0);
    code[6] = rnd_u(JO_POP, 0);
    code[7] = rnd_u(JO_LOAD_CONST, 1);
    code[8] = rnd_u(JO_LOAD_CONST, 2); /* 'F' */
    code[9] = rnd_u(JO_CALL, 1);
    code[10] = rnd_u(JO_POP, 0);
    code[11] = rnd_u(JO_END_FINALLY, 0);
    code[12] = rnd_u(JO_NOP, 0);
    code[13] = rnd_u(JO_STORE_LOCAL, 0); /* outer EXCEPT handler */
    code[14] = rnd_u(JO_LOAD_CONST, 1);
    code[15] = rnd_u(JO_LOAD_CONST, 3); /* 'E' */
    code[16] = rnd_u(JO_CALL, 1);
    code[17] = rnd_u(JO_POP, 0);
    code[18] = rnd_u(JO_LOAD_LOCAL, 0);
    code[19] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "throwfin", 0, 1, k, 6, code, 20);
    JVmExEntry e[2];
    e[0] = rnd_ex(0, 2, 4, JVX_FINALLY, 0);
    e[1] = rnd_ex(0, 2, 13, JVX_EXCEPT, 5);
    j_vm_function_set_ex_table(s, fn, e, 2);

    log_reset();
    g_probe_calls = 0;
    g_probe_stack = 999;
    g_probe_frames = 999;
    JValue out = sentinel_like();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);

    /* Finally ran before the except handler; the exception identity, class,
     * message and cause all survived dispatch. */
    log_expect("FE");
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
    CHECK_C(j_throwable_class(s, out).as.ptr == sub.as.ptr);
    CHECK_C(j_throwable_message(s, out).as.ptr == msg.as.ptr);
    CHECK_C(j_throwable_cause(s, out).as.ptr == cause.as.ptr);

    /* Finally body entered with an EMPTY operand area: the exception value
     * (and any residual) is not visible. locals=1 -> op_base=2; the probe
     * call itself occupies slot 2 (stack_len==3). */
    CHECK_C(g_probe_calls == 1);
    CHECK_C(g_probe_frames == 1);
    CHECK_C(g_probe_stack == 3);
    expect_vm_idle(s);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-16: table-order nesting (finally first vs except first) ---- */

static void test_table_order_nesting(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "OrderBase", j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "order"),
                                j_value_null());
    JValue markfn = rnd_native(s, "mark", 1, cb_mark);
    JValue k[5];
    k[0] = ex;
    k[1] = markfn;
    k[2] = j_value_float((double)(unsigned char)'E');
    k[3] = j_value_float((double)(unsigned char)'F');
    k[4] = base;

    /* (A) FINALLY first, EXCEPT second: finally runs first, then except. */
    {
        uint32_t code[20];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_THROW, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_NOP, 0);
        code[4] = rnd_u(JO_LOAD_CONST, 1); /* finally handler */
        code[5] = rnd_u(JO_LOAD_CONST, 3); /* 'F' */
        code[6] = rnd_u(JO_CALL, 1);
        code[7] = rnd_u(JO_POP, 0);
        code[8] = rnd_u(JO_END_FINALLY, 0);
        code[9] = rnd_u(JO_NOP, 0);
        code[10] = rnd_u(JO_STORE_LOCAL, 0); /* EXCEPT handler */
        code[11] = rnd_u(JO_LOAD_CONST, 1);
        code[12] = rnd_u(JO_LOAD_CONST, 2); /* 'E' */
        code[13] = rnd_u(JO_CALL, 1);
        code[14] = rnd_u(JO_POP, 0);
        code[15] = rnd_u(JO_LOAD_LOCAL, 0);
        code[16] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "finfirst", 0, 1, k, 5, code, 17);
        JVmExEntry e[2];
        e[0] = rnd_ex(0, 2, 4, JVX_FINALLY, 0);
        e[1] = rnd_ex(0, 2, 10, JVX_EXCEPT, 4);
        j_vm_function_set_ex_table(s, fn, e, 2);
        log_reset();
        JValue out = sentinel_like();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        log_expect("FE");
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
        expect_vm_idle(s);
    }

    /* (B) EXCEPT first, FINALLY second: the except handler consumes the
     * throw, then routes through the finally body via the normal-exit
     * protocol (explicit JUMP to the fin entry); END_FINALLY falls through. */
    {
        uint32_t code[21];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_THROW, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_NOP, 0);
        code[4] = rnd_u(JO_STORE_LOCAL, 0); /* EXCEPT handler */
        code[5] = rnd_u(JO_LOAD_CONST, 1);
        code[6] = rnd_u(JO_LOAD_CONST, 2); /* 'E' */
        code[7] = rnd_u(JO_CALL, 1);
        code[8] = rnd_u(JO_POP, 0);
        code[9] = rnd_u(JO_JUMP, 13);      /* route into the finally body */
        code[10] = rnd_u(JO_NOP, 0);
        code[11] = rnd_u(JO_NOP, 0);
        code[12] = rnd_u(JO_NOP, 0);
        code[13] = rnd_u(JO_LOAD_CONST, 1); /* finally body */
        code[14] = rnd_u(JO_LOAD_CONST, 3); /* 'F' */
        code[15] = rnd_u(JO_CALL, 1);
        code[16] = rnd_u(JO_POP, 0);
        code[17] = rnd_u(JO_END_FINALLY, 0);
        code[18] = rnd_u(JO_NOP, 0);
        code[19] = rnd_u(JO_LOAD_LOCAL, 0);
        code[20] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "exfirst", 0, 1, k, 5, code, 21);
        JVmExEntry e[2];
        e[0] = rnd_ex(0, 2, 4, JVX_EXCEPT, 4);
        e[1] = rnd_ex(0, 2, 13, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, e, 2);
        log_reset();
        JValue out = sentinel_like();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        log_expect("EF");
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
        expect_vm_idle(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-17 / RN-D-P-22: normal protocol and un-intercepted JUMP ---- */

static void test_normal_and_jump(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue markfn = rnd_native(s, "mark", 1, cb_mark);
    JValue k[3];
    k[0] = markfn;
    k[1] = j_value_float((double)(unsigned char)'F');
    k[2] = j_value_float(42.0);

    /* Routed normal exit: JUMP -> finally body -> END_FINALLY falls through
     * -> after code. The flag is set exactly once and the result is 42.0. */
    {
        uint32_t code[9];
        code[0] = rnd_u(JO_JUMP, 2);
        code[1] = rnd_u(JO_NOP, 0);
        code[2] = rnd_u(JO_LOAD_CONST, 0);
        code[3] = rnd_u(JO_LOAD_CONST, 1);
        code[4] = rnd_u(JO_CALL, 1);
        code[5] = rnd_u(JO_POP, 0);
        code[6] = rnd_u(JO_LOAD_CONST, 2);
        code[7] = rnd_u(JO_END_FINALLY, 0);
        code[8] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "normalroute", 0, 0, k, 3, code, 9);
        JVmExEntry e = rnd_ex(0, 1, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        log_reset();
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        log_expect("F");
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 42.0);
        expect_vm_idle(s);
    }

    /* break baseline: a JUMP out of the window is NOT intercepted, so the
     * finally handler never runs and the flag stays unset. */
    {
        JValue kb[3];
        kb[0] = markfn;
        kb[1] = j_value_float((double)(unsigned char)'B');
        kb[2] = j_value_float(77.0);
        uint32_t code[11];
        code[0] = rnd_u(JO_JUMP, 2);
        code[1] = rnd_u(JO_NOP, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_LOAD_CONST, 2);
        code[4] = rnd_u(JO_RET, 0);
        code[5] = rnd_u(JO_LOAD_CONST, 0); /* finally handler (unreachable) */
        code[6] = rnd_u(JO_LOAD_CONST, 1);
        code[7] = rnd_u(JO_CALL, 1);
        code[8] = rnd_u(JO_POP, 0);
        code[9] = rnd_u(JO_NOP, 0);
        code[10] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "breakjump", 0, 0, kb, 3, code, 11);
        JVmExEntry e = rnd_ex(0, 1, 5, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        log_reset();
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        log_expect("");
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 77.0);
        expect_vm_idle(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-18: return through finally (entry and nested frame) ---- */

static void test_return_through_finally(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue markfn = rnd_native(s, "mark", 1, cb_mark);

    /* (A) Entry frame: the original float return value is delivered
     * untouched after the finally body ran once. */
    {
        JValue k[3];
        k[0] = markfn;
        k[1] = j_value_float((double)(unsigned char)'F');
        k[2] = j_value_float(123.5);
        uint32_t code[11];
        code[0] = rnd_u(JO_LOAD_CONST, 2);
        code[1] = rnd_u(JO_RET, 0); /* suspended by FINALLY */
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_LOAD_CONST, 0); /* finally body */
        code[4] = rnd_u(JO_LOAD_CONST, 1);
        code[5] = rnd_u(JO_CALL, 1);
        code[6] = rnd_u(JO_POP, 0);
        code[7] = rnd_u(JO_END_FINALLY, 0);
        code[8] = rnd_u(JO_NOP, 0);
        code[9] = rnd_u(JO_LOAD_NULL, 0);
        code[10] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "retentry", 0, 0, k, 3, code, 11);
        JVmExEntry e = rnd_ex(0, 2, 3, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        log_reset();
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        log_expect("F");
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 123.5);
        expect_vm_idle(s);
    }

    /* (B) Nested callee: the throwable returned by the callee keeps its
     * identity all the way to the caller after its finally ran. */
    {
        JValue base = rnd_class(s, "RetFinErr", j_value_null());
        JValue ex = j_throwable_new(s, base, rnd_strz(s, "retfin"),
                                    j_value_null());
        JValue kk[3];
        kk[0] = ex;
        kk[1] = markfn;
        kk[2] = j_value_float((double)(unsigned char)'F');
        uint32_t callee_code[11];
        callee_code[0] = rnd_u(JO_LOAD_CONST, 0);
        callee_code[1] = rnd_u(JO_RET, 0);
        callee_code[2] = rnd_u(JO_NOP, 0);
        callee_code[3] = rnd_u(JO_LOAD_CONST, 1);
        callee_code[4] = rnd_u(JO_LOAD_CONST, 2);
        callee_code[5] = rnd_u(JO_CALL, 1);
        callee_code[6] = rnd_u(JO_POP, 0);
        callee_code[7] = rnd_u(JO_END_FINALLY, 0);
        callee_code[8] = rnd_u(JO_NOP, 0);
        callee_code[9] = rnd_u(JO_LOAD_NULL, 0);
        callee_code[10] = rnd_u(JO_RET, 0);
        JValue callee = rnd_fn(s, "retcallee", 0, 0, kk, 3, callee_code, 11);
        JVmExEntry e = rnd_ex(0, 2, 3, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, callee, &e, 1);
        JValue ck[2];
        ck[0] = callee;
        ck[1] = ex;
        uint32_t caller_code[7];
        caller_code[0] = rnd_u(JO_LOAD_CONST, 0);
        caller_code[1] = rnd_u(JO_CALL, 0); /* call unit 1 */
        caller_code[2] = rnd_u(JO_STORE_LOCAL, 0);
        caller_code[3] = rnd_u(JO_LOAD_LOCAL, 0);
        caller_code[4] = rnd_u(JO_LOAD_CONST, 1);
        caller_code[5] = rnd_u(JO_EQ, 0);
        caller_code[6] = rnd_u(JO_RET, 0);
        JValue caller = rnd_fn(s, "retcaller", 0, 1, ck, 2, caller_code, 7);
        log_reset();
        JValue out = rnd_run_ok(s, caller, NULL, 0);
        log_expect("F");
        CHECK_C(out.tag == JV_BOOL && out.as.b == true);
        expect_vm_idle(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-19: two finally entries consume the same RET in order ---- */

static void test_double_finally_return(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue markfn = rnd_native(s, "mark", 1, cb_mark);
    JValue kc[4];
    kc[0] = j_value_float(10.0);
    kc[1] = markfn;
    kc[2] = j_value_float((double)(unsigned char)'1');
    kc[3] = j_value_float((double)(unsigned char)'2');
    uint32_t code[15];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_RET, 0); /* covered by both FINALLY entries */
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_LOAD_CONST, 1); /* F1 handler */
    code[4] = rnd_u(JO_LOAD_CONST, 2); /* '1' */
    code[5] = rnd_u(JO_CALL, 1);
    code[6] = rnd_u(JO_POP, 0);
    code[7] = rnd_u(JO_END_FINALLY, 0);
    code[8] = rnd_u(JO_LOAD_CONST, 1); /* F2 handler */
    code[9] = rnd_u(JO_LOAD_CONST, 3); /* '2' */
    code[10] = rnd_u(JO_CALL, 1);
    code[11] = rnd_u(JO_POP, 0);
    code[12] = rnd_u(JO_END_FINALLY, 0);
    code[13] = rnd_u(JO_NOP, 0);
    code[14] = rnd_u(JO_RET, 0);
    JValue callee = rnd_fn(s, "twofin", 0, 0, kc, 4, code, 15);
    JVmExEntry e[2];
    e[0] = rnd_ex(0, 2, 3, JVX_FINALLY, 0);
    e[1] = rnd_ex(0, 2, 8, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, callee, e, 2);

    JValue kk[4];
    kk[0] = callee;
    kk[1] = markfn;
    kk[2] = j_value_float((double)(unsigned char)'C');
    kk[3] = j_value_float(1.0);
    uint32_t caller_code[11];
    caller_code[0] = rnd_u(JO_LOAD_CONST, 0);
    caller_code[1] = rnd_u(JO_CALL, 0);
    caller_code[2] = rnd_u(JO_STORE_LOCAL, 0);
    caller_code[3] = rnd_u(JO_LOAD_CONST, 1);
    caller_code[4] = rnd_u(JO_LOAD_CONST, 2); /* 'C' */
    caller_code[5] = rnd_u(JO_CALL, 1);
    caller_code[6] = rnd_u(JO_POP, 0);
    caller_code[7] = rnd_u(JO_LOAD_LOCAL, 0);
    caller_code[8] = rnd_u(JO_LOAD_CONST, 3);
    caller_code[9] = rnd_u(JO_ADD, 0);
    caller_code[10] = rnd_u(JO_RET, 0);
    JValue caller = rnd_fn(s, "twocaller", 0, 1, kk, 4, caller_code, 11);

    log_reset();
    JValue out = rnd_run_ok(s, caller, NULL, 0);
    log_expect("12C"); /* F1 then F2 then exactly one continuation */
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 11.0);
    expect_vm_idle(s);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-20: RET inside finally overrides a pending exception/return ---- */

static void test_return_override(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "OverrideErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "swallowed"),
                                j_value_null());
    JValue markfn = rnd_native(s, "mark", 1, cb_mark);

    /* (A) Finally RET swallows the pending exception and returns 77.0; the
     * outer EXCEPT handler is never consulted. */
    {
        JValue k[6];
        k[0] = ex;
        k[1] = base;
        k[2] = markfn;
        k[3] = j_value_float((double)(unsigned char)'F');
        k[4] = j_value_float(77.0);
        k[5] = j_value_float((double)(unsigned char)'E');
        uint32_t code[19];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_THROW, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_NOP, 0);
        code[4] = rnd_u(JO_LOAD_CONST, 2); /* finally handler */
        code[5] = rnd_u(JO_LOAD_CONST, 3); /* 'F' */
        code[6] = rnd_u(JO_CALL, 1);
        code[7] = rnd_u(JO_POP, 0);
        code[8] = rnd_u(JO_LOAD_CONST, 4); /* 77.0 */
        code[9] = rnd_u(JO_RET, 0);        /* swallows the pending exception */
        code[10] = rnd_u(JO_NOP, 0);
        code[11] = rnd_u(JO_NOP, 0);
        code[12] = rnd_u(JO_STORE_LOCAL, 0); /* outer EXCEPT (never runs) */
        code[13] = rnd_u(JO_LOAD_CONST, 2);
        code[14] = rnd_u(JO_LOAD_CONST, 5); /* 'E' */
        code[15] = rnd_u(JO_CALL, 1);
        code[16] = rnd_u(JO_POP, 0);
        code[17] = rnd_u(JO_LOAD_CONST, 4);
        code[18] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "retswallow", 0, 1, k, 6, code, 19);
        JVmExEntry e[2];
        e[0] = rnd_ex(0, 2, 4, JVX_FINALLY, 0);
        e[1] = rnd_ex(0, 2, 12, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, e, 2);
        log_reset();
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        log_expect("F");
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 77.0);
        expect_vm_idle(s);
    }

    /* (B) Finally RET overrides an already suspended return: the original
     * return value is discarded and the override value is delivered. */
    {
        JValue k[3];
        k[0] = markfn;
        k[1] = j_value_float(11.0);
        k[2] = j_value_float(22.0);
        uint32_t code[8];
        code[0] = rnd_u(JO_LOAD_CONST, 1); /* 11.0 */
        code[1] = rnd_u(JO_RET, 0);        /* suspended by FINALLY */
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_LOAD_CONST, 2); /* 22.0 override */
        code[4] = rnd_u(JO_RET, 0);        /* no FINALLY covers ip 4 */
        code[5] = rnd_u(JO_NOP, 0);
        code[6] = rnd_u(JO_LOAD_NULL, 0);
        code[7] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "retoverride", 0, 0, k, 3, code, 8);
        JVmExEntry e = rnd_ex(0, 2, 3, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 22.0);
        expect_vm_idle(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-21: supersede (new throw in finally) ---- */

static void test_supersede(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "SuperBase", j_value_null());
    JValue ex1 = j_throwable_new(s, base, rnd_strz(s, "old-ex"),
                                 j_value_null());
    JValue ex2 = j_throwable_new(s, base, rnd_strz(s, "new-ex"),
                                 j_value_null());
    JValue markfn = rnd_native(s, "mark", 1, cb_mark);

    /* (A) Same frame: the old pending exception is replaced by the new one;
     * the outer EXCEPT window covers the finally body's THROW site. */
    {
        JValue k[6];
        k[0] = ex1;
        k[1] = ex2;
        k[2] = base;
        k[3] = markfn;
        k[4] = j_value_float((double)(unsigned char)'F');
        k[5] = j_value_float((double)(unsigned char)'E');
        uint32_t code[19];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_THROW, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_NOP, 0);
        code[4] = rnd_u(JO_LOAD_CONST, 3); /* finally handler */
        code[5] = rnd_u(JO_LOAD_CONST, 4); /* 'F' */
        code[6] = rnd_u(JO_CALL, 1);
        code[7] = rnd_u(JO_POP, 0);
        code[8] = rnd_u(JO_LOAD_CONST, 1); /* ex2 */
        code[9] = rnd_u(JO_THROW, 0);      /* superseding throw at unit 9 */
        code[10] = rnd_u(JO_NOP, 0);
        code[11] = rnd_u(JO_NOP, 0);
        code[12] = rnd_u(JO_STORE_LOCAL, 0); /* outer EXCEPT handler */
        code[13] = rnd_u(JO_LOAD_CONST, 3);
        code[14] = rnd_u(JO_LOAD_CONST, 5); /* 'E' */
        code[15] = rnd_u(JO_CALL, 1);
        code[16] = rnd_u(JO_POP, 0);
        code[17] = rnd_u(JO_LOAD_LOCAL, 0);
        code[18] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "supersame", 0, 1, k, 6, code, 19);
        JVmExEntry e[2];
        e[0] = rnd_ex(0, 2, 4, JVX_FINALLY, 0);
        e[1] = rnd_ex(4, 10, 12, JVX_EXCEPT, 2); /* covers unit 9 */
        j_vm_function_set_ex_table(s, fn, e, 2);
        log_reset();
        JValue out = sentinel_like();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        log_expect("FE");
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex2.as.ptr);
        CHECK_C(out.as.ptr != ex1.as.ptr);
        expect_vm_idle(s);
    }

    /* (B) A bytecode callee called from the finally body throws ex2 while
     * the finally owner still holds ex1. ex2 supersedes ex1, unwinds both
     * frames and is caught at the top; ex1 never resurrects. */
    {
        JValue kg[1];
        kg[0] = ex2;
        uint32_t gcode[4];
        gcode[0] = rnd_u(JO_LOAD_CONST, 0);
        gcode[1] = rnd_u(JO_THROW, 0);
        gcode[2] = rnd_u(JO_NOP, 0);
        gcode[3] = rnd_u(JO_RET, 0);
        JValue gfn = rnd_fn(s, "throwerG", 0, 0, kg, 1, gcode, 4);

        JValue kf[4];
        kf[0] = ex1;
        kf[1] = gfn;
        kf[2] = markfn;
        kf[3] = j_value_float((double)(unsigned char)'F');
        uint32_t fcode[14];
        fcode[0] = rnd_u(JO_LOAD_CONST, 0);
        fcode[1] = rnd_u(JO_THROW, 0);
        fcode[2] = rnd_u(JO_NOP, 0);
        fcode[3] = rnd_u(JO_NOP, 0);
        fcode[4] = rnd_u(JO_LOAD_CONST, 2);
        fcode[5] = rnd_u(JO_LOAD_CONST, 3);
        fcode[6] = rnd_u(JO_CALL, 1);
        fcode[7] = rnd_u(JO_POP, 0);
        fcode[8] = rnd_u(JO_LOAD_CONST, 1); /* G */
        fcode[9] = rnd_u(JO_CALL, 0);       /* G throws ex2 inside finally */
        fcode[10] = rnd_u(JO_END_FINALLY, 0);
        fcode[11] = rnd_u(JO_NOP, 0);
        fcode[12] = rnd_u(JO_LOAD_NULL, 0);
        fcode[13] = rnd_u(JO_RET, 0);
        JValue ffn = rnd_fn(s, "finallyOwner", 0, 0, kf, 4, fcode, 14);
        JVmExEntry fe = rnd_ex(0, 2, 4, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, ffn, &fe, 1);

        JValue kc[3];
        kc[0] = ffn;
        kc[1] = ex2;
        kc[2] = base;
        uint32_t ccode[4];
        ccode[0] = rnd_u(JO_LOAD_CONST, 0);
        ccode[1] = rnd_u(JO_CALL, 0); /* covered by the top EXCEPT */
        ccode[2] = rnd_u(JO_NOP, 0);
        ccode[3] = rnd_u(JO_RET, 0);  /* handler returns its operand */
        JValue cfn = rnd_fn(s, "topCaller", 0, 0, kc, 3, ccode, 4);
        JVmExEntry ce = rnd_ex(0, 2, 3, JVX_EXCEPT, 2);
        j_vm_function_set_ex_table(s, cfn, &ce, 1);
        log_reset();
        JValue out = sentinel_like();
        CHECK_C(j_vm_run(s, cfn, NULL, 0, &out) == JR_OK);
        log_expect("F");
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex2.as.ptr);
        CHECK_C(out.as.ptr != ex1.as.ptr);
        expect_vm_idle(s);
    }

    /* (C) A throw inside finally discards a suspended return: the caller
     * sees the new exception, never the old return value 11.0. */
    {
        JValue kr[2];
        kr[0] = j_value_float(11.0);
        kr[1] = ex2;
        uint32_t rcode[7];
        rcode[0] = rnd_u(JO_LOAD_CONST, 0);
        rcode[1] = rnd_u(JO_RET, 0); /* suspended by FINALLY */
        rcode[2] = rnd_u(JO_NOP, 0);
        rcode[3] = rnd_u(JO_LOAD_CONST, 1);
        rcode[4] = rnd_u(JO_THROW, 0); /* throw inside finally */
        rcode[5] = rnd_u(JO_NOP, 0);
        rcode[6] = rnd_u(JO_RET, 0);
        JValue rfn = rnd_fn(s, "retThenThrow", 0, 0, kr, 2, rcode, 7);
        JVmExEntry re = rnd_ex(0, 2, 3, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, rfn, &re, 1);
        JValue kc[3];
        kc[0] = rfn;
        kc[1] = ex2;
        kc[2] = base;
        uint32_t ccode[4];
        ccode[0] = rnd_u(JO_LOAD_CONST, 0);
        ccode[1] = rnd_u(JO_CALL, 0);
        ccode[2] = rnd_u(JO_NOP, 0);
        ccode[3] = rnd_u(JO_RET, 0);
        JValue cfn = rnd_fn(s, "retThrowCaller", 0, 0, kc, 3, ccode, 4);
        JVmExEntry ce = rnd_ex(0, 2, 3, JVX_EXCEPT, 2);
        j_vm_function_set_ex_table(s, cfn, &ce, 1);
        JValue out = sentinel_like();
        CHECK_C(j_vm_run(s, cfn, NULL, 0, &out) == JR_OK);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex2.as.ptr);
        expect_vm_idle(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-25: except + finally interaction ---- */

static void test_except_finally_interaction(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "InteractErr", j_value_null());
    JValue ex1 = j_throwable_new(s, base, rnd_strz(s, "first"),
                                 j_value_null());
    JValue ex2 = j_throwable_new(s, base, rnd_strz(s, "second"),
                                 j_value_null());
    JValue markfn = rnd_native(s, "mark", 1, cb_mark);

    /* First half (handler completes normally, then the finally executes) is
     * exercised by test_table_order_nesting variant B (log "EF").
     *
     * Second half starts here: the EXCEPT handler catches ex1 and throws a
     * NEW ex2 at unit 10. An outer FINALLY covers that handler's throw site,
     * runs once with ex2 pending, and an outer EXCEPT then catches ex2.
     * ex1 is discarded and must never be delivered. */
    JValue k[7];
    k[0] = ex1;
    k[1] = ex2;
    k[2] = base;
    k[3] = markfn;
    k[4] = j_value_float((double)(unsigned char)'E');
    k[5] = j_value_float((double)(unsigned char)'F');
    k[6] = j_value_float((double)(unsigned char)'X');
    uint32_t code[25];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_THROW, 0);   /* inner try: throw ex1 */
    code[2] = rnd_u(JO_JUMP, 12);
    code[3] = rnd_u(JO_NOP, 0);
    code[4] = rnd_u(JO_STORE_LOCAL, 0); /* inner EXCEPT handler at 4 */
    code[5] = rnd_u(JO_LOAD_CONST, 3);
    code[6] = rnd_u(JO_LOAD_CONST, 4); /* 'E' */
    code[7] = rnd_u(JO_CALL, 1);
    code[8] = rnd_u(JO_POP, 0);
    code[9] = rnd_u(JO_LOAD_CONST, 1); /* ex2 */
    code[10] = rnd_u(JO_THROW, 0);     /* handler throws a NEW exception */
    code[11] = rnd_u(JO_NOP, 0);
    code[12] = rnd_u(JO_LOAD_CONST, 3); /* outer FINALLY handler at 12 */
    code[13] = rnd_u(JO_LOAD_CONST, 5); /* 'F' */
    code[14] = rnd_u(JO_CALL, 1);
    code[15] = rnd_u(JO_POP, 0);
    code[16] = rnd_u(JO_END_FINALLY, 0);
    code[17] = rnd_u(JO_NOP, 0);
    code[18] = rnd_u(JO_STORE_LOCAL, 1); /* outer EXCEPT handler at 18 */
    code[19] = rnd_u(JO_LOAD_CONST, 3);
    code[20] = rnd_u(JO_LOAD_CONST, 6); /* 'X' */
    code[21] = rnd_u(JO_CALL, 1);
    code[22] = rnd_u(JO_POP, 0);
    code[23] = rnd_u(JO_LOAD_LOCAL, 1);
    code[24] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "exceptfinally", 0, 2, k, 7, code, 25);
    JVmExEntry e[3];
    e[0] = rnd_ex(0, 2, 4, JVX_EXCEPT, 2);  /* inner try catches ex1 */
    e[1] = rnd_ex(4, 11, 12, JVX_FINALLY, 0); /* covers handler throw at 10 */
    e[2] = rnd_ex(4, 11, 18, JVX_EXCEPT, 2);  /* catches ex2 after finally */
    j_vm_function_set_ex_table(s, fn, e, 3);

    log_reset();
    JValue out = sentinel_like();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    log_expect("EFX");
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex2.as.ptr);
    CHECK_C(out.as.ptr != ex1.as.ptr);
    CHECK_C(j_throwable_message(s, out).as.ptr !=
            j_throwable_message(s, ex1).as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-23: implicit end never triggers finally (and the trap) ---- */

static void test_implicit_end(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue markfn = rnd_native(s, "mark", 1, cb_mark);

    /* (A) The window covers every real instruction unit [0, code_len) but
     * not the implicit-return unit code_len. Falling off the end therefore
     * does NOT enter the finally handler. */
    {
        JValue k[2];
        k[0] = markfn;
        k[1] = j_value_float((double)(unsigned char)'F');
        uint32_t code[7];
        code[0] = rnd_u(JO_JUMP, 5);
        code[1] = rnd_u(JO_LOAD_CONST, 0); /* finally handler at 1 */
        code[2] = rnd_u(JO_LOAD_CONST, 1);
        code[3] = rnd_u(JO_CALL, 1);
        code[4] = rnd_u(JO_POP, 0);
        code[5] = rnd_u(JO_NOP, 0);
        code[6] = rnd_u(JO_NOP, 0);
        JValue fn = rnd_fn(s, "implicitend", 0, 0, k, 2, code, 7);
        JVmExEntry e = rnd_ex(0, 7, 1, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        log_reset();
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        log_expect("");
        CHECK_C(j_value_is_null(out));
        expect_vm_idle(s);
    }

    /* (B) Explicit RET inside the try DOES trigger the finally. */
    {
        JValue k[3];
        k[0] = markfn;
        k[1] = j_value_float((double)(unsigned char)'F');
        k[2] = j_value_float(55.0);
        uint32_t code[11];
        code[0] = rnd_u(JO_LOAD_CONST, 2);
        code[1] = rnd_u(JO_RET, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_LOAD_CONST, 0);
        code[4] = rnd_u(JO_LOAD_CONST, 1);
        code[5] = rnd_u(JO_CALL, 1);
        code[6] = rnd_u(JO_POP, 0);
        code[7] = rnd_u(JO_END_FINALLY, 0);
        code[8] = rnd_u(JO_NOP, 0);
        code[9] = rnd_u(JO_LOAD_NULL, 0);
        code[10] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "explicitret", 0, 0, k, 3, code, 11);
        JVmExEntry e = rnd_ex(0, 2, 3, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        log_reset();
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        log_expect("F");
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 55.0);
        expect_vm_idle(s);
    }

    /* (C) Trap semantics: the finally body forgets END_FINALLY and falls off
     * the function tail while the exception is still pending. The implicit
     * end swallows it and returns JV_NULL (JR_OK), without resuming dispatch
     * to the outer EXCEPT handler (whose marker 'E' must not appear). */
    {
        JValue base = rnd_class(s, "TrapErr", j_value_null());
        JValue ex = j_throwable_new(s, base, rnd_strz(s, "trap"),
                                    j_value_null());
        JValue k[5];
        k[0] = ex;
        k[1] = markfn;
        k[2] = j_value_float((double)(unsigned char)'F');
        k[3] = j_value_float((double)(unsigned char)'E');
        k[4] = base;
        uint32_t code[12];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_THROW, 0);
        code[2] = rnd_u(JO_JUMP, 8);       /* skip the outer EXCEPT handler */
        code[3] = rnd_u(JO_LOAD_CONST, 1); /* outer EXCEPT handler at 3 */
        code[4] = rnd_u(JO_LOAD_CONST, 3); /* 'E' */
        code[5] = rnd_u(JO_CALL, 1);
        code[6] = rnd_u(JO_POP, 0);
        code[7] = rnd_u(JO_RET, 0);
        code[8] = rnd_u(JO_LOAD_CONST, 1); /* finally handler at 8, no END */
        code[9] = rnd_u(JO_LOAD_CONST, 2); /* 'F' */
        code[10] = rnd_u(JO_CALL, 1);
        code[11] = rnd_u(JO_POP, 0);       /* falls off the function end */
        JValue fn = rnd_fn(s, "trapnofin", 0, 0, k, 5, code, 12);
        JVmExEntry e[2];
        e[0] = rnd_ex(0, 2, 8, JVX_FINALLY, 0);
        e[1] = rnd_ex(0, 2, 3, JVX_EXCEPT, 4);
        j_vm_function_set_ex_table(s, fn, e, 2);
        log_reset();
        JValue out = sentinel_like();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        log_expect("F");
        CHECK_C(j_value_is_null(out));
        expect_vm_idle(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-24: post-run state reset on caught and uncaught exits ---- */

static void test_state_reset(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "ResetErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "reset"),
                                j_value_null());
    JValue markfn = rnd_native(s, "mark", 1, cb_mark);
    JValue k[4];
    k[0] = ex;
    k[1] = base;
    k[2] = markfn;
    k[3] = j_value_float((double)(unsigned char)'F');

    /* Caught path with an END_FINALLY fall-through. */
    uint32_t ncode[11];
    ncode[0] = rnd_u(JO_JUMP, 2);
    ncode[1] = rnd_u(JO_NOP, 0);
    ncode[2] = rnd_u(JO_LOAD_CONST, 2);
    ncode[3] = rnd_u(JO_LOAD_CONST, 3);
    ncode[4] = rnd_u(JO_CALL, 1);
    ncode[5] = rnd_u(JO_POP, 0);
    ncode[6] = rnd_u(JO_LOAD_CONST, 3);
    ncode[7] = rnd_u(JO_END_FINALLY, 0);
    ncode[8] = rnd_u(JO_NOP, 0);
    ncode[9] = rnd_u(JO_LOAD_NULL, 0);
    ncode[10] = rnd_u(JO_RET, 0);
    JValue nfn = rnd_fn(s, "normalstate", 0, 0, k, 4, ncode, 11);
    JVmExEntry ne = rnd_ex(0, 1, 2, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, nfn, &ne, 1);

    for (int i = 0; i < 3; ++i) {
        log_reset();
        JValue out = rnd_run_ok(s, nfn, NULL, 0);
        log_expect("F");
        CHECK_C(j_value_is_null(out));
        expect_vm_idle(s);
    }

    /* Uncaught path: teardown clears roots/cursor/flags; repeating the very
     * same run gives the same result, and a fresh successful run works. */
    uint32_t ucode[4];
    ucode[0] = rnd_u(JO_LOAD_CONST, 0);
    ucode[1] = rnd_u(JO_THROW, 0);
    ucode[2] = rnd_u(JO_NOP, 0);
    ucode[3] = rnd_u(JO_RET, 0);
    JValue ufn = rnd_fn(s, "uncaughtstate", 0, 0, k, 4, ucode, 4);
    for (int i = 0; i < 3; ++i) {
        JValue out = sentinel_like();
        CHECK_C(j_vm_run(s, ufn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_UNCAUGHT);
        CHECK_C(err.fn.as.ptr == ufn.as.ptr);
        CHECK_C(err.ip == 1);
        expect_vm_idle(s);
    }
    log_reset();
    {
        JValue out = rnd_run_ok(s, nfn, NULL, 0);
        log_expect("F");
        CHECK_C(j_value_is_null(out));
    }
    expect_vm_idle(s);
    {
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_OK);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-N-06: END_FINALLY resumes from scan_entry = k+1 ---- */

static void test_end_finally_resume_order(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "ResumeErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "resume"),
                                j_value_null());
    JValue markfn = rnd_native(s, "mark", 1, cb_mark);
    JValue k[6];
    k[0] = ex;
    k[1] = base;
    k[2] = markfn;
    k[3] = j_value_float((double)(unsigned char)'1');
    k[4] = j_value_float((double)(unsigned char)'2');
    k[5] = j_value_float((double)(unsigned char)'E');

    uint32_t code[22];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_THROW, 0);
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_NOP, 0);
    code[4] = rnd_u(JO_LOAD_CONST, 2); /* FINALLY #1 handler at 4 */
    code[5] = rnd_u(JO_LOAD_CONST, 3); /* '1' */
    code[6] = rnd_u(JO_CALL, 1);
    code[7] = rnd_u(JO_POP, 0);
    code[8] = rnd_u(JO_END_FINALLY, 0);
    code[9] = rnd_u(JO_LOAD_CONST, 2); /* FINALLY #2 handler at 9 */
    code[10] = rnd_u(JO_LOAD_CONST, 4); /* '2' */
    code[11] = rnd_u(JO_CALL, 1);
    code[12] = rnd_u(JO_POP, 0);
    code[13] = rnd_u(JO_END_FINALLY, 0);
    code[14] = rnd_u(JO_NOP, 0);
    code[15] = rnd_u(JO_STORE_LOCAL, 0); /* outer EXCEPT handler at 15 */
    code[16] = rnd_u(JO_LOAD_CONST, 2);
    code[17] = rnd_u(JO_LOAD_CONST, 5); /* 'E' */
    code[18] = rnd_u(JO_CALL, 1);
    code[19] = rnd_u(JO_POP, 0);
    code[20] = rnd_u(JO_LOAD_LOCAL, 0);
    code[21] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "resumeorder", 0, 1, k, 6, code, 22);
    uint32_t lines[22];
    memset(lines, 0, sizeof lines);
    lines[21] = 99;
    lines[8] = 11;
    lines[13] = 13;
    j_vm_function_set_line_table(s, fn, lines);
    JVmExEntry e[3];
    e[0] = rnd_ex(0, 2, 4, JVX_FINALLY, 0);
    e[1] = rnd_ex(0, 2, 9, JVX_FINALLY, 0);
    e[2] = rnd_ex(0, 2, 15, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, fn, e, 3);

    /* Free run: F1, F2 and the except handler each run exactly once. */
    log_reset();
    JValue out = sentinel_like();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    log_expect("12E");
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
    expect_vm_idle(s);

    /* Exact step budget: 2 (LOAD_CONST, THROW) + 5 (F1 body + END_FINALLY)
     * + 5 (F2 body + END_FINALLY) + 7 (except handler) = 19 steps. Both
     * END_FINALLY units are charged exactly one step and nothing is
     * re-consumed. */
    j_vm_set_limits(s, 19, 0, 0);
    log_reset();
    out = sentinel_like();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    log_expect("12E");
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
    expect_vm_idle(s);

    /* One step short: only the handler's final RET is missing budget. */
    j_vm_set_limits(s, 18, 0, 0);
    log_reset();
    out = sentinel_like();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
    log_expect("12E");
    {
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_STEP_LIMIT);
        CHECK_C(err.fn.as.ptr == fn.as.ptr);
        CHECK_C(err.ip == 21);
        CHECK_C(err.line == 99);
    }
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 98765.25);
    expect_vm_idle(s);
    j_vm_set_limits(s, 0, 0, 0);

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
    test_throw_path_finally();
    test_table_order_nesting();
    test_normal_and_jump();
    test_return_through_finally();
    test_double_finally_return();
    test_return_override();
    test_supersede();
    test_except_finally_interaction();
    test_implicit_end();
    test_state_reset();
    test_end_finally_resume_order();
    return rnd_report("test_rnd_finally");
}
