/* Independent verification: RN-E / RN-D interaction 鈥?uncaught -> FAILED,
 * in-task catches, finally-before-FAILED timing, VM internal errors,
 * native bridge, getter state discipline, await delivery/idempotence and
 * equivalence with a hand-written j_vm_run.
 *
 * Contract: docs/RUNTIME_NATIVE_TASKS_CONTRACT.md sections 4.4/4.6/6 and
 * matrix rows RN-E-P-17..23, RN-E-N-05. Built on the public API; the frozen
 * JTask/JVm layouts are inspected white-box where the contract freezes them. */
#include "rne_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static JValue sentinel_value(void) {
    return j_value_float(98765.25);
}

static void expect_untouched(JValue out, JValue sentinel) {
    CHECK_C(out.tag == sentinel.tag);
    CHECK_C(out.as.f == sentinel.as.f);
}

static JTask* task_raw(JValue t) {
    return (JTask*)t.as.ptr;
}

static void expect_error(JState* s, JResult code, JValue fn, size_t ip,
                         uint32_t line) {
    JVmErrorInfo err;
    j_vm_last_error(s, &err);
    CHECK_C(err.code == code);
    CHECK_C(err.fn.tag == JV_BYTECODE_FN);
    CHECK_C(err.fn.as.ptr == fn.as.ptr);
    CHECK_C(err.ip == ip);
    CHECK_C(err.line == line);
}

/* A zero-arity thrower: LOAD_CONST ex; THROW; NOP; RET. */
static JValue make_thrower(JState* s, const char* name, JValue ex,
                           const uint32_t* lines) {
    JValue k[1];
    k[0] = ex;
    uint32_t code[4];
    code[0] = rne_u(JO_LOAD_CONST, 0);
    code[1] = rne_u(JO_THROW, 0);
    code[2] = rne_u(JO_NOP, 0);
    code[3] = rne_u(JO_RET, 0);
    JValue fn = rne_fn(s, name, 0, 0, k, 1, code, 4);
    if (lines != NULL) j_vm_function_set_line_table(s, fn, lines);
    return fn;
}

/* ---- RN-E-P-17 / P-22: uncaught -> FAILED; getters; await delivery ---- */

static void test_uncaught_failed(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rne_class(s, "TaskBaseErr", j_value_null());
    JValue sub = rne_class(s, "TaskSubErr", base);
    JValue msg = rne_strz(s, "task-uncaught");
    JValue cause = j_throwable_new(s, base, rne_strz(s, "root-cause"),
                                   j_value_null());
    JValue ex = j_throwable_new(s, sub, msg, cause);
    uint32_t lines[4] = {10, 20, 30, 40};
    JValue fn = make_thrower(s, "uncaughtTask", ex, lines);

    JValue t = rne_task_new(s, fn, NULL, 0);
    CHECK_C(j_task_state(s, t) == JT_PENDING);
    CHECK_C(j_task_start(s, t) == JR_OK);
    CHECK_C(j_task_state(s, t) == JT_READY);
    JValue drove = j_task_drive(s);
    CHECK_C(drove.tag == JV_TASK && drove.as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_FAILED);
    JTask* raw = task_raw(t);
    CHECK_C(raw->error == JR_ERR_UNCAUGHT);
    CHECK_C(raw->exception.tag == JV_OBJECT &&
            raw->exception.as.ptr == ex.as.ptr);
    CHECK_C(j_value_is_null(raw->result));

    /* exception getter returns the exact handle; result getter is BAD_STATE
     * and must not write *out. */
    JValue out = sentinel_value();
    CHECK_C(j_task_exception(s, t, &out) == JR_OK);
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
    CHECK_C(j_throwable_class(s, out).as.ptr == sub.as.ptr);
    CHECK_C(j_throwable_message(s, out).as.ptr == msg.as.ptr);
    CHECK_C(j_throwable_cause(s, out).as.ptr == cause.as.ptr);
    out = sentinel_value();
    CHECK_C(j_task_result(s, t, &out) == JR_ERR_BAD_STATE);
    expect_untouched(out, sentinel_value());

    /* P-22: repeated await of the FAILED task returns the same code and the
     * same throwable handle each time; it drives nothing (queue is empty). */
    for (int i = 0; i < 3; ++i) {
        out = sentinel_value();
        CHECK_C(j_task_await(s, t, &out) == JR_ERR_UNCAUGHT);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
        CHECK_C(j_task_drive(s).tag == JV_NULL);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
    }
    {
        JValue ex2 = sentinel_value();
        CHECK_C(j_task_exception(s, t, &ex2) == JR_OK);
        CHECK_C(ex2.as.ptr == ex.as.ptr);
    }

    /* Per-run last_error still carries the uncaught origin of this drive. */
    expect_error(s, JR_ERR_UNCAUGHT, fn, 1, 20);
    CHECK_C(j_task_state(s, t) == JT_FAILED);

    /* await from PENDING auto-starts and delivers the same error + *out. */
    {
        JValue t2 = rne_task_new(s, fn, NULL, 0);
        CHECK_C(j_task_state(s, t2) == JT_PENDING);
        JValue out2 = sentinel_value();
        CHECK_C(j_task_await(s, t2, &out2) == JR_ERR_UNCAUGHT);
        CHECK_C(out2.tag == JV_OBJECT && out2.as.ptr == ex.as.ptr);
        CHECK_C(j_task_state(s, t2) == JT_FAILED);
        CHECK_C(task_raw(t2)->error == JR_ERR_UNCAUGHT);
        CHECK_C(task_raw(t2)->exception.as.ptr == ex.as.ptr);
        CHECK_C(j_task_drive(s).tag == JV_NULL);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-P-18: a caught exception inside the task does not affect outcome ---- */

static void test_in_task_catch_completes(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rne_class(s, "CaughtErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rne_strz(s, "caught"),
                                j_value_null());
    JValue k[3];
    k[0] = ex;
    k[1] = base;
    k[2] = j_value_float(42.0);
    uint32_t code[6];
    code[0] = rne_u(JO_LOAD_CONST, 0);
    code[1] = rne_u(JO_THROW, 0);       /* covered throw unit 1 */
    code[2] = rne_u(JO_NOP, 0);
    code[3] = rne_u(JO_STORE_LOCAL, 0); /* EXCEPT handler */
    code[4] = rne_u(JO_LOAD_CONST, 2);
    code[5] = rne_u(JO_RET, 0);
    JValue fn = rne_fn(s, "caughtTask", 0, 1, k, 3, code, 6);
    JVmExEntry e = rne_ex(0, 2, 3, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, fn, &e, 1);

    JValue t = rne_task_new(s, fn, NULL, 0);
    CHECK_C(j_task_start(s, t) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    JTask* raw = task_raw(t);
    CHECK_C(raw->error == JR_OK);
    CHECK_C(raw->result.tag == JV_FLOAT && raw->result.as.f == 42.0);
    CHECK_C(j_value_is_null(raw->exception));

    JValue out = sentinel_value();
    CHECK_C(j_task_result(s, t, &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 42.0);
    out = sentinel_value();
    CHECK_C(j_task_exception(s, t, &out) == JR_ERR_BAD_STATE);
    expect_untouched(out, sentinel_value());

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-P-19: finally runs while the task is still RUNNING ---- */

static JValue g_fin_watched;
static size_t g_fin_calls = 0;
static JTaskState g_fin_state = (JTaskState)-1;
static JResult g_fin_result_rc = JR_OK;
static JResult g_fin_exception_rc = JR_OK;
static JValue g_fin_result_out;
static JValue g_fin_exception_out;

static JResult cb_finally_state_probe(JState* s, const JValue* args,
                                      size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    g_fin_calls++;
    g_fin_state = j_task_state(s, g_fin_watched);
    g_fin_result_rc = j_task_result(s, g_fin_watched, &g_fin_result_out);
    g_fin_exception_rc = j_task_exception(s, g_fin_watched,
                                          &g_fin_exception_out);
    *out = j_value_null();
    return JR_OK;
}

static void test_finally_before_failed(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rne_class(s, "FinallyTaskErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rne_strz(s, "finally-failed"),
                                j_value_null());
    JValue probe = rne_native(s, "finallyStateProbe", 0,
                              cb_finally_state_probe);
    JValue k[2];
    k[0] = ex;
    k[1] = probe;
    uint32_t code[10];
    code[0] = rne_u(JO_LOAD_CONST, 0);
    code[1] = rne_u(JO_THROW, 0); /* covered by FINALLY [0,2) */
    code[2] = rne_u(JO_LOAD_NULL, 0);
    code[3] = rne_u(JO_LOAD_CONST, 1); /* finally handler at 3 */
    code[4] = rne_u(JO_CALL, 0);
    code[5] = rne_u(JO_POP, 0);
    code[6] = rne_u(JO_END_FINALLY, 0);
    code[7] = rne_u(JO_NOP, 0);
    code[8] = rne_u(JO_LOAD_NULL, 0);
    code[9] = rne_u(JO_RET, 0);
    JValue fn = rne_fn(s, "finallyFailedTask", 0, 0, k, 2, code, 10);
    uint32_t lines[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    j_vm_function_set_line_table(s, fn, lines);
    JVmExEntry e = rne_ex(0, 2, 3, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, &e, 1);

    JValue t = rne_task_new(s, fn, NULL, 0);
    g_fin_watched = t;
    j_root_push(s, &g_fin_watched);
    CHECK_C(j_task_start(s, t) == JR_OK);

    g_fin_calls = 0;
    g_fin_state = (JTaskState)-1;
    g_fin_result_rc = JR_OK;
    g_fin_exception_rc = JR_OK;
    g_fin_result_out = sentinel_value();
    g_fin_exception_out = sentinel_value();
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);

    /* The finally body ran BEFORE the terminal state landed: at that moment
     * the task was still RUNNING and both getters were BAD_STATE with
     * untouched sentinels. After drive returns the flag is set and the task
     * is FAILED with the uncaught throwable. */
    CHECK_C(g_fin_calls == 1);
    CHECK_C(g_fin_state == JT_RUNNING);
    CHECK_C(g_fin_result_rc == JR_ERR_BAD_STATE);
    CHECK_C(g_fin_exception_rc == JR_ERR_BAD_STATE);
    expect_untouched(g_fin_result_out, sentinel_value());
    expect_untouched(g_fin_exception_out, sentinel_value());

    CHECK_C(j_task_state(s, t) == JT_FAILED);
    JTask* raw = task_raw(t);
    CHECK_C(raw->error == JR_ERR_UNCAUGHT);
    CHECK_C(raw->exception.tag == JV_OBJECT &&
            raw->exception.as.ptr == ex.as.ptr);
    CHECK_C(j_value_is_null(raw->result));
    JValue out = sentinel_value();
    CHECK_C(j_task_exception(s, t, &out) == JR_OK);
    CHECK_C(out.as.ptr == ex.as.ptr);
    expect_error(s, JR_ERR_UNCAUGHT, fn, 1, 2);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-P-20 plus task-level limits: VM internal errors -> FAILED,
 *      exception stays JV_NULL, await returns the stored code and does not
 *      write *out (RN-D boundary preserved inside tasks). ---- */

static void test_vm_internal_error_failure(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* (a) budget exhaustion */
    {
        uint32_t code[2];
        code[0] = rne_u(JO_NOP, 0);
        code[1] = rne_u(JO_JUMP, 0);
        JValue fn = rne_fn(s, "taskStepLimit", 0, 0, NULL, 0, code, 2);
        uint32_t lines[2] = {10, 20};
        j_vm_function_set_line_table(s, fn, lines);
        JValue t = rne_task_new(s, fn, NULL, 0);
        j_vm_set_limits(s, 5, 0, 0);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        j_vm_set_limits(s, 0, 0, 0);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        JTask* raw = task_raw(t);
        CHECK_C(raw->error == JR_ERR_STEP_LIMIT);
        CHECK_C(j_value_is_null(raw->exception));
        CHECK_C(j_value_is_null(raw->result));
        expect_error(s, JR_ERR_STEP_LIMIT, fn, 1, 20);
        /* N-05 + P-20: these getters are BAD_STATE with untouched *out. */
        JValue out = sentinel_value();
        CHECK_C(j_task_result(s, t, &out) == JR_ERR_BAD_STATE);
        expect_untouched(out, sentinel_value());
        out = sentinel_value();
        CHECK_C(j_task_exception(s, t, &out) == JR_ERR_BAD_STATE);
        expect_untouched(out, sentinel_value());
        out = sentinel_value();
        CHECK_C(j_task_await(s, t, &out) == JR_ERR_STEP_LIMIT);
        expect_untouched(out, sentinel_value());
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        CHECK_C(task_raw(t)->error == JR_ERR_STEP_LIMIT);
    }

    /* (b) type error with a covering wildcard EXCEPT + FINALLY table: the VM
     * internal error must NOT enter the handler; task FAILED(BAD_TAG). */
    {
        JValue k[3];
        k[0] = j_value_float(1.5);
        k[1] = rne_strz(s, "x");
        k[2] = j_value_null(); /* wildcard class slot */
        uint32_t code[7];
        code[0] = rne_u(JO_LOAD_CONST, 0);
        code[1] = rne_u(JO_LOAD_CONST, 1);
        code[2] = rne_u(JO_ADD, 0); /* fault unit 2 */
        code[3] = rne_u(JO_RET, 0);
        code[4] = rne_u(JO_POP, 0); /* EXCEPT handler (must not run) */
        code[5] = rne_u(JO_LOAD_NULL, 0);
        code[6] = rne_u(JO_RET, 0);
        JValue fn = rne_fn(s, "taskBadAdd", 0, 0, k, 3, code, 7);
        uint32_t lines[7] = {1, 2, 33, 4, 5, 6, 7};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e[2];
        e[0] = rne_ex(0, 3, 4, JVX_EXCEPT, 2);
        e[1] = rne_ex(0, 3, 4, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, e, 2);
        JValue t = rne_task_new(s, fn, NULL, 0);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        JTask* raw = task_raw(t);
        CHECK_C(raw->error == JR_ERR_BAD_TAG);
        CHECK_C(j_value_is_null(raw->exception));
        CHECK_C(j_value_is_null(raw->result));
        expect_error(s, JR_ERR_BAD_TAG, fn, 2, 33);
        JValue out = sentinel_value();
        CHECK_C(j_task_await(s, t, &out) == JR_ERR_BAD_TAG);
        expect_untouched(out, sentinel_value());
        out = sentinel_value();
        CHECK_C(j_task_exception(s, t, &out) == JR_ERR_BAD_STATE);
        expect_untouched(out, sentinel_value());
    }

    /* (c) operand-slot limit -> FAILED(VM_STACK_OVERFLOW) */
    {
        JValue k[1];
        k[0] = j_value_float(1.0);
        uint32_t code[2];
        code[0] = rne_u(JO_LOAD_CONST, 0);
        code[1] = rne_u(JO_RET, 0);
        JValue fn = rne_fn(s, "taskSlotLimit", 0, 0, k, 1, code, 2);
        uint32_t lines[2] = {55, 56};
        j_vm_function_set_line_table(s, fn, lines);
        JValue t = rne_task_new(s, fn, NULL, 0);
        j_vm_set_limits(s, 0, 0, 1); /* entry frame body is exactly 1 slot */
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        j_vm_set_limits(s, 0, 0, 0);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        CHECK_C(task_raw(t)->error == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(j_value_is_null(task_raw(t)->exception));
        expect_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 0, 55);
    }

    /* (d) call-depth limit -> FAILED(VM_STACK_OVERFLOW) */
    {
        JValue k[1];
        k[0] = j_value_null(); /* self-reference filled below */
        uint32_t code[3];
        code[0] = rne_u(JO_LOAD_CONST, 0);
        code[1] = rne_u(JO_CALL, 0);
        code[2] = rne_u(JO_RET, 0);
        JValue fn = rne_fn(s, "taskDepthLimit", 0, 0, k, 1, code, 3);
        j_vm_function_set_const(s, fn, 0, fn);
        uint32_t lines[3] = {7, 88, 9};
        j_vm_function_set_line_table(s, fn, lines);
        JValue t = rne_task_new(s, fn, NULL, 0);
        j_vm_set_limits(s, 100000, 2, 0);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        j_vm_set_limits(s, 0, 0, 0);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        CHECK_C(task_raw(t)->error == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(j_value_is_null(task_raw(t)->exception));
        expect_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 1, 88);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-P-21: native bridge inside a task (caught and uncaught) ---- */

static JValue g_bridge_cls;
static JValue g_bridge_last;
static size_t g_bridge_calls = 0;

static JResult cb_task_bridge(JState* s, const JValue* args, size_t argc,
                              JValue* out) {
    (void)args;
    (void)argc;
    JValue msg;
    CHECK(j_string_new(s, "bridge-ex", 9, &msg) == JR_OK);
    JValue t = j_throwable_new(s, g_bridge_cls, msg, j_value_null());
    g_bridge_last = t;
    g_bridge_calls++;
    *out = t;
    return JR_ERR_THROWN;
}

static void test_native_bridge_in_task(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    g_bridge_cls = rne_class(s, "BridgeTaskErr", j_value_null());
    g_bridge_last = j_value_null();
    j_root_push(s, &g_bridge_cls);
    j_root_push(s, &g_bridge_last);
    JValue bridge = rne_native(s, "taskBridge", 0, cb_task_bridge);

    /* (a) caught inside the task -> COMPLETED with the throwable as result. */
    {
        JValue k[2];
        k[0] = bridge;
        k[1] = g_bridge_cls;
        uint32_t code[4];
        code[0] = rne_u(JO_LOAD_CONST, 0);
        code[1] = rne_u(JO_CALL, 0); /* bridge throws */
        code[2] = rne_u(JO_NOP, 0);
        code[3] = rne_u(JO_RET, 0); /* EXCEPT handler returns the operand */
        JValue fn = rne_fn(s, "bridgeCaughtTask", 0, 0, k, 2, code, 4);
        JVmExEntry e = rne_ex(0, 2, 3, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        g_bridge_calls = 0;
        g_bridge_last = j_value_null();
        JValue t = rne_task_new(s, fn, NULL, 0);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(g_bridge_calls == 1);
        CHECK_C(j_task_state(s, t) == JT_COMPLETED);
        CHECK_C(task_raw(t)->error == JR_OK);
        CHECK_C(j_value_is_null(task_raw(t)->exception));
        JValue out = sentinel_value();
        CHECK_C(j_task_result(s, t, &out) == JR_OK);
        CHECK_C(j_value_is_throwable(out));
        CHECK_C(out.as.ptr == g_bridge_last.as.ptr);
        CHECK_C(j_throwable_class(s, out).as.ptr == g_bridge_cls.as.ptr);
        {
            JValue m = j_throwable_message(s, out);
            CHECK_C(m.tag == JV_STRING && j_string_len(s, m) == 9);
            CHECK_C(memcmp(j_string_data(s, m), "bridge-ex", 9) == 0);
        }
    }

    /* (b) uncaught bridge throw -> FAILED with the exact throwable handle. */
    {
        JValue k[1];
        k[0] = bridge;
        uint32_t code[4];
        code[0] = rne_u(JO_LOAD_CONST, 0);
        code[1] = rne_u(JO_CALL, 0);
        code[2] = rne_u(JO_NOP, 0);
        code[3] = rne_u(JO_RET, 0);
        JValue fn = rne_fn(s, "bridgeUncaughtTask", 0, 0, k, 1, code, 4);
        uint32_t lines[4] = {1, 2, 3, 4};
        j_vm_function_set_line_table(s, fn, lines);
        g_bridge_calls = 0;
        g_bridge_last = j_value_null();
        JValue t = rne_task_new(s, fn, NULL, 0);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(g_bridge_calls == 1);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        JTask* raw = task_raw(t);
        CHECK_C(raw->error == JR_ERR_UNCAUGHT);
        CHECK_C(raw->exception.as.ptr == g_bridge_last.as.ptr);
        CHECK_C(j_value_is_null(raw->result));
        JValue ex = sentinel_value();
        CHECK_C(j_task_exception(s, t, &ex) == JR_OK);
        CHECK_C(ex.as.ptr == g_bridge_last.as.ptr);
        ex = sentinel_value();
        CHECK_C(j_task_await(s, t, &ex) == JR_ERR_UNCAUGHT);
        CHECK_C(ex.as.ptr == g_bridge_last.as.ptr);
        expect_error(s, JR_ERR_UNCAUGHT, fn, 1, 2);
    }

    j_root_restore(s, mark);
    g_bridge_cls = j_value_null();
    g_bridge_last = j_value_null();
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-N-05: getter state mismatch matrix ---- */

static void expect_both_getters_bad(JState* s, JValue t) {
    JValue out = sentinel_value();
    CHECK_C(j_task_result(s, t, &out) == JR_ERR_BAD_STATE);
    expect_untouched(out, sentinel_value());
    out = sentinel_value();
    CHECK_C(j_task_exception(s, t, &out) == JR_ERR_BAD_STATE);
    expect_untouched(out, sentinel_value());
}

static void test_getter_state_mismatch(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue k[1];
    k[0] = j_value_float(5.0);
    uint32_t code[2];
    code[0] = rne_u(JO_LOAD_CONST, 0);
    code[1] = rne_u(JO_RET, 0);
    JValue okfn = rne_fn(s, "getterOk", 0, 0, k, 1, code, 2);
    JValue base = rne_class(s, "GetterErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rne_strz(s, "getter"), j_value_null());
    JValue throwfn = make_thrower(s, "getterThrow", ex, NULL);

    /* PENDING */
    JValue p = rne_task_new(s, okfn, NULL, 0);
    CHECK_C(j_task_state(s, p) == JT_PENDING);
    expect_both_getters_bad(s, p);

    /* READY */
    JValue r = rne_task_new(s, okfn, NULL, 0);
    CHECK_C(j_task_start(s, r) == JR_OK);
    CHECK_C(j_task_state(s, r) == JT_READY);
    expect_both_getters_bad(s, r);

    /* CANCELLED */
    JValue c = rne_task_new(s, okfn, NULL, 0);
    CHECK_C(j_task_cancel(s, c) == JR_OK);
    CHECK_C(j_task_state(s, c) == JT_CANCELLED);
    expect_both_getters_bad(s, c);

    /* COMPLETED: result OK, exception BAD_STATE untouched. */
    CHECK_C(j_task_drive(s).as.ptr == r.as.ptr);
    CHECK_C(j_task_state(s, r) == JT_COMPLETED);
    {
        JValue out = sentinel_value();
        CHECK_C(j_task_result(s, r, &out) == JR_OK);
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 5.0);
        out = sentinel_value();
        CHECK_C(j_task_exception(s, r, &out) == JR_ERR_BAD_STATE);
        expect_untouched(out, sentinel_value());
    }

    /* FAILED (language exception): result BAD_STATE, exception OK. */
    JValue f = rne_task_new(s, throwfn, NULL, 0);
    CHECK_C(j_task_start(s, f) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == f.as.ptr);
    CHECK_C(j_task_state(s, f) == JT_FAILED);
    {
        JValue out = sentinel_value();
        CHECK_C(j_task_result(s, f, &out) == JR_ERR_BAD_STATE);
        expect_untouched(out, sentinel_value());
        out = sentinel_value();
        CHECK_C(j_task_exception(s, f, &out) == JR_OK);
        CHECK_C(out.as.ptr == ex.as.ptr);
    }

    /* FAILED (VM internal error): both getters BAD_STATE untouched. */
    {
        JValue badk[2];
        badk[0] = j_value_float(1.0);
        badk[1] = rne_strz(s, "x");
        uint32_t badcode4[4];
        badcode4[0] = rne_u(JO_LOAD_CONST, 0);
        badcode4[1] = rne_u(JO_LOAD_CONST, 1);
        badcode4[2] = rne_u(JO_ADD, 0);
        badcode4[3] = rne_u(JO_RET, 0);
        JValue vfn = rne_fn(s, "getterVmFail", 0, 0, badk, 2, badcode4, 4);
        JValue v = rne_task_new(s, vfn, NULL, 0);
        CHECK_C(j_task_start(s, v) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == v.as.ptr);
        CHECK_C(j_task_state(s, v) == JT_FAILED);
        CHECK_C(task_raw(v)->error == JR_ERR_BAD_TAG);
        CHECK_C(j_value_is_null(task_raw(v)->exception));
        expect_both_getters_bad(s, v);
    }

    CHECK_C(j_task_drive(s).tag == JV_NULL);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-P-23: drive is observably identical to a hand-written j_vm_run ---- */

static uint64_t g_steps_seen = 0;

static JResult cb_step_probe(JState* s, const JValue* args, size_t argc,
                             JValue* out) {
    (void)args;
    (void)argc;
    g_steps_seen = s->vm.steps_left; /* white-box: frozen JVm layout */
    *out = j_value_null();
    return JR_OK;
}

static void expect_same_error(JState* s, const JVmErrorInfo* a) {
    JVmErrorInfo b;
    j_vm_last_error(s, &b);
    CHECK_C(b.code == a->code);
    CHECK_C(b.fn.tag == a->fn.tag && b.fn.as.ptr == a->fn.as.ptr);
    CHECK_C(b.ip == a->ip);
    CHECK_C(b.line == a->line);
}

static void test_equivalence_with_vm_run(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue probe = rne_native(s, "stepProbe", 0, cb_step_probe);

    /* (a) success path with argument: same value, same step position, same
     * last_error. */
    {
        JValue k[2];
        k[0] = probe;
        k[1] = j_value_float(1.0);
        uint32_t code[7];
        code[0] = rne_u(JO_LOAD_LOCAL, 0);
        code[1] = rne_u(JO_LOAD_CONST, 1);
        code[2] = rne_u(JO_ADD, 0);
        code[3] = rne_u(JO_LOAD_CONST, 0);
        code[4] = rne_u(JO_CALL, 0);
        code[5] = rne_u(JO_POP, 0);
        code[6] = rne_u(JO_RET, 0);
        JValue fn = rne_fn(s, "equivOk", 1, 1, k, 2, code, 7);
        uint32_t lines[7] = {11, 12, 13, 14, 15, 16, 17};
        j_vm_function_set_line_table(s, fn, lines);
        JValue args[1];
        args[0] = j_value_float(9.5);
        j_vm_set_limits(s, 100, 0, 0);
        g_steps_seen = 0;
        JValue dout = sentinel_value();
        CHECK_C(j_vm_run(s, fn, args, 1, &dout) == JR_OK);
        uint64_t direct_steps = g_steps_seen;
        JVmErrorInfo direct_err;
        j_vm_last_error(s, &direct_err);

        JValue t = rne_task_new(s, fn, args, 1);
        CHECK_C(j_task_start(s, t) == JR_OK);
        g_steps_seen = 0;
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(g_steps_seen == direct_steps);
        CHECK_C(direct_steps > 0);
        CHECK_C(j_task_state(s, t) == JT_COMPLETED);
        JValue r = sentinel_value();
        CHECK_C(j_task_result(s, t, &r) == JR_OK);
        CHECK_C(dout.tag == JV_FLOAT && r.tag == JV_FLOAT);
        CHECK_C(dout.as.f == 10.5 && r.as.f == 10.5);
        expect_same_error(s, &direct_err);
        CHECK_C(direct_err.code == JR_OK);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* (b) uncaught path: same error code, same throwable, same step position
     * and same last_error origin (fn/ip/line), readable after drive. */
    {
        JValue base = rne_class(s, "EquivErr", j_value_null());
        JValue ex = j_throwable_new(s, base, rne_strz(s, "equiv"),
                                    j_value_null());
        JValue k[2];
        k[0] = probe;
        k[1] = ex;
        uint32_t code[7];
        code[0] = rne_u(JO_LOAD_CONST, 0);
        code[1] = rne_u(JO_CALL, 0);
        code[2] = rne_u(JO_POP, 0);
        code[3] = rne_u(JO_LOAD_CONST, 1);
        code[4] = rne_u(JO_THROW, 0);
        code[5] = rne_u(JO_NOP, 0);
        code[6] = rne_u(JO_RET, 0);
        JValue fn = rne_fn(s, "equivThrow", 0, 0, k, 2, code, 7);
        uint32_t lines[7] = {1, 2, 3, 4, 42, 6, 7};
        j_vm_function_set_line_table(s, fn, lines);
        j_vm_set_limits(s, 100, 0, 0);
        g_steps_seen = 0;
        JValue dout = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &dout) == JR_ERR_UNCAUGHT);
        uint64_t direct_steps = g_steps_seen;
        CHECK_C(dout.tag == JV_OBJECT && dout.as.ptr == ex.as.ptr);
        JVmErrorInfo direct_err;
        j_vm_last_error(s, &direct_err);
        CHECK_C(direct_err.code == JR_ERR_UNCAUGHT);
        CHECK_C(direct_err.fn.as.ptr == fn.as.ptr);
        CHECK_C(direct_err.ip == 4 && direct_err.line == 42);

        JValue t = rne_task_new(s, fn, NULL, 0);
        CHECK_C(j_task_start(s, t) == JR_OK);
        g_steps_seen = 0;
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(g_steps_seen == direct_steps);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        CHECK_C(task_raw(t)->error == JR_ERR_UNCAUGHT);
        CHECK_C(task_raw(t)->exception.as.ptr == ex.as.ptr);
        CHECK_C(j_value_is_null(task_raw(t)->result));
        expect_same_error(s, &direct_err);
        {
            JValue out = sentinel_value();
            CHECK_C(j_task_await(s, t, &out) == JR_ERR_UNCAUGHT);
            CHECK_C(out.as.ptr == ex.as.ptr);
        }
        expect_same_error(s, &direct_err); /* await does not disturb last_error */
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* (c) step-limit path: same code and same diagnostic, and the task stores
     * only the error code (exception stays JV_NULL). */
    {
        uint32_t code[2];
        code[0] = rne_u(JO_NOP, 0);
        code[1] = rne_u(JO_JUMP, 0);
        JValue fn = rne_fn(s, "equivLoop", 0, 0, NULL, 0, code, 2);
        uint32_t lines[2] = {10, 20};
        j_vm_function_set_line_table(s, fn, lines);
        j_vm_set_limits(s, 7, 0, 0);
        JValue dout = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &dout) == JR_ERR_STEP_LIMIT);
        expect_untouched(dout, sentinel_value());
        JVmErrorInfo direct_err;
        j_vm_last_error(s, &direct_err);
        CHECK_C(direct_err.code == JR_ERR_STEP_LIMIT);
        CHECK_C(direct_err.fn.as.ptr == fn.as.ptr);
        CHECK_C(direct_err.ip == 1 && direct_err.line == 20);

        JValue t = rne_task_new(s, fn, NULL, 0);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        CHECK_C(task_raw(t)->error == JR_ERR_STEP_LIMIT);
        CHECK_C(j_value_is_null(task_raw(t)->exception));
        CHECK_C(j_value_is_null(task_raw(t)->result));
        expect_same_error(s, &direct_err);
        JValue out = sentinel_value();
        CHECK_C(j_task_await(s, t, &out) == JR_ERR_STEP_LIMIT);
        expect_untouched(out, sentinel_value());
        j_vm_set_limits(s, 0, 0, 0);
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
    test_uncaught_failed();
    test_in_task_catch_completes();
    test_finally_before_failed();
    test_vm_internal_error_failure();
    test_native_bridge_in_task();
    test_getter_state_mismatch();
    test_equivalence_with_vm_run();
    return rne_report("test_rne_exc");
}
