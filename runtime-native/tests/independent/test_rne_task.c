/* Independent verification: RN-E JTask object model, state machine, task API
 * (new/start/cancel/state/result/exception), identity/hash/value interop,
 * argument assembly and abort-class programming errors.
 *
 * Contract: docs/RUNTIME_NATIVE_TASKS_CONTRACT.md sections 2/3/4.5/8 and
 * matrix rows RN-E-P-01..04, RN-E-P-16, RN-E-N-01..03, RN-E-N-05 (RUNNING).
 * Built on the public API plus the frozen JTask/JTaskQueue layouts. */
#include "rne_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* ---- frozen layouts (contract 2.1 / 4.1) ---- */

_Static_assert(OBJ_TASK == 10, "OBJ_TASK is the reclaimed reserved kind 10");
_Static_assert(OBJ_CLASS == 11 && OBJ_BYTECODE_FN == 12 && OBJ_MODULE == 13 &&
                   OBJ_THROWABLE == 14,
               "existing object kinds unchanged");
_Static_assert(JV_TASK == 12 && JV_BIGINT == 13 && JV_BYTECODE_FN == 14,
               "existing JTag values unchanged");
_Static_assert((int)JO_THROW == 0x15 && (int)JO_END_FINALLY == 0x16,
               "RN-E adds no opcode");
_Static_assert(sizeof(JValue) == 16, "JValue size unchanged on x64");

#if defined(_M_X64) || defined(_M_AMD64) || defined(__x86_64__)
_Static_assert(sizeof(JTask) == 200,
               "JTask size on x64 (async v1: RN-F 176 + kind/deadline/seq)");
_Static_assert(offsetof(JTask, fn) == 24 &&
                   offsetof(JTask, args) == 32 &&
                   offsetof(JTask, argc) == 40 &&
                   offsetof(JTask, state) == 48 &&
                   offsetof(JTask, result) == 56 &&
                   offsetof(JTask, exception) == 72 &&
                   offsetof(JTask, error) == 88 &&
                   offsetof(JTask, kind) == 176 &&
                   offsetof(JTask, timer_deadline) == 184 &&
                   offsetof(JTask, timer_seq) == 192,
               "JTask field offsets on x64");
_Static_assert(sizeof(JTaskQueue) == 32, "JTaskQueue size on x64");
_Static_assert(offsetof(JTaskQueue, items) == 0 &&
                   offsetof(JTaskQueue, len) == 8 &&
                   offsetof(JTaskQueue, cap) == 16 &&
                   offsetof(JTaskQueue, root) == 24,
               "JTaskQueue field offsets on x64");
_Static_assert(sizeof(JVmFrame) == 24 && sizeof(JVm) == 240 &&
                   sizeof(JBytecodeFunction) == 152,
               "RN-F appends JTask snapshot fields and JVm.owner "
               "(Erratum-N1); RN-I-A appends the bytecode tail "
               "(contract 1.3); legacy field offsets untouched");
#endif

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

/* ---- native observation callback used by the state-machine tests ---- */

static JValue g_watched;
static size_t g_observe_calls = 0;
static JTaskState g_state_in_cb = (JTaskState)-1;
static JResult g_result_rc_in_cb = JR_OK;
static JResult g_exception_rc_in_cb = JR_OK;
static JResult g_cancel_rc_in_cb = JR_OK;
static JValue g_result_out_in_cb;
static JValue g_exception_out_in_cb;

static JResult cb_observe_self(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    (void)args;
    (void)argc;
    g_observe_calls++;
    g_state_in_cb = j_task_state(s, g_watched);
    /* N-03: cancelling the RUNNING task itself must fail with BAD_STATE. */
    g_cancel_rc_in_cb = j_task_cancel(s, g_watched);
    /* N-05: getters mismatch while RUNNING; sentinels must stay untouched. */
    g_result_rc_in_cb = j_task_result(s, g_watched, &g_result_out_in_cb);
    g_exception_rc_in_cb = j_task_exception(s, g_watched,
                                            &g_exception_out_in_cb);
    *out = j_value_null();
    return JR_OK;
}

/* ---- RN-E-P-01: creation, handle, copied args, identity/hash ---- */

static void test_task_creation(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue k0[1];
    k0[0] = j_value_float(11.0);
    uint32_t code0[2];
    code0[0] = rne_u(JO_LOAD_CONST, 0);
    code0[1] = rne_u(JO_RET, 0);
    JValue fn0 = rne_fn(s, "return11", 0, 0, k0, 1, code0, 2);

    JValue t0 = rne_task_new(s, fn0, NULL, 0);
    CHECK_C(t0.tag == JV_TASK && t0.as.ptr != NULL);
    CHECK_C(((const JGcObject*)t0.as.ptr)->kind == OBJ_TASK);
    JTask* raw0 = task_raw(t0);
    CHECK_C(raw0->fn == (JBytecodeFunction*)fn0.as.ptr);
    CHECK_C(raw0->args == NULL);
    CHECK_C(raw0->argc == 0);
    CHECK_C(raw0->state == JT_PENDING);
    CHECK_C(j_value_is_null(raw0->result));
    CHECK_C(j_value_is_null(raw0->exception));
    CHECK_C(raw0->error == JR_OK);
    CHECK_C(j_task_state(s, t0) == JT_PENDING);
    CHECK_C(s->tasks.len == 0);

    /* Arguments are copied into a fresh buffer: mutating the host array
     * after j_task_new must not change the task's slots or its result. */
    uint32_t addcode[4];
    addcode[0] = rne_u(JO_LOAD_LOCAL, 0);
    addcode[1] = rne_u(JO_LOAD_LOCAL, 1);
    addcode[2] = rne_u(JO_ADD, 0);
    addcode[3] = rne_u(JO_RET, 0);
    JValue fn2 = rne_fn(s, "add2", 2, 2, NULL, 0, addcode, 4);
    JValue args[2];
    args[0] = j_value_float(1.5);
    args[1] = j_value_float(2.5);
    JValue t2 = rne_task_new(s, fn2, args, 2);
    JTask* raw2 = task_raw(t2);
    CHECK_C(raw2->argc == 2 && raw2->args != NULL);
    CHECK_C(raw2->args[0].tag == JV_FLOAT && raw2->args[0].as.f == 1.5);
    CHECK_C(raw2->args[1].tag == JV_FLOAT && raw2->args[1].as.f == 2.5);
    args[0] = j_value_float(99.0);
    args[1] = j_value_null();
    CHECK_C(raw2->args[0].as.f == 1.5 && raw2->args[1].as.f == 2.5);
    CHECK_C(j_task_start(s, t2) == JR_OK);
    JValue drove = j_task_drive(s);
    CHECK_C(drove.tag == JV_TASK && drove.as.ptr == t2.as.ptr);
    CHECK_C(j_task_state(s, t2) == JT_COMPLETED);
    JValue result;
    result = sentinel_value();
    CHECK_C(j_task_result(s, t2, &result) == JR_OK);
    CHECK_C(result.tag == JV_FLOAT && result.as.f == 4.0);

    /* Identity: same handle equal; two tasks with the same fn are distinct.
     * Unhashable: existing JV_TASK behaviour, no new rules. */
    JValue tdup = rne_task_new(s, fn0, NULL, 0);
    CHECK_C(j_value_equal(s, t0, t0));
    CHECK_C(!j_value_equal(s, t0, tdup));
    {
        uint64_t hash = 0;
        CHECK_C(!j_value_hash(s, t0, &hash));
        JValue dict = j_dict_new(s);
        bool inserted = true;
        CHECK_C(j_dict_put(s, dict, t0, j_value_float(1.0), &inserted) ==
                JR_ERR_UNHASHABLE);
        JValue set = j_set_new(s);
        inserted = true;
        CHECK_C(j_set_add(s, set, t0, &inserted) == JR_ERR_UNHASHABLE);
    }

    /* Tasks are ordinary JValues: array/tuple elements and object fields. */
    {
        JValue arr = j_array_new(s);
        j_array_push(s, arr, t0);
        CHECK_C(j_array_len(s, arr) == 1);
        CHECK_C(j_array_get(s, arr, 0).tag == JV_TASK);
        CHECK_C(j_array_get(s, arr, 0).as.ptr == t0.as.ptr);
        JValue items[2];
        items[0] = t0;
        items[1] = j_value_float(3.0);
        JValue tup = j_tuple_new(s, items, 2);
        CHECK_C(j_tuple_get(s, tup, 0).tag == JV_TASK);
        CHECK_C(j_tuple_get(s, tup, 0).as.ptr == t0.as.ptr);
        JValue fname = rne_strz(s, "taskfield");
        JValue holder_cls = j_class_new(s, rne_strz(s, "TaskHolder"),
                                        j_value_null(), &fname, 1);
        JValue holder = j_object_new(s, holder_cls);
        j_object_set(s, holder, 0, t0);
        CHECK_C(j_object_get(s, holder, 0).tag == JV_TASK);
        CHECK_C(j_object_get(s, holder, 0).as.ptr == t0.as.ptr);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-P-02 / P-16: happy-path state machine; RUNNING visible only in
 *      an active run callback; N-03 cancel RUNNING; N-05 RUNNING getters ---- */

static void test_state_machine(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue observe = rne_native(s, "observeSelf", 0, cb_observe_self);
    JValue k[2];
    k[0] = observe;
    k[1] = j_value_float(6.25);
    uint32_t code[5];
    code[0] = rne_u(JO_LOAD_CONST, 0);
    code[1] = rne_u(JO_CALL, 0);
    code[2] = rne_u(JO_POP, 0);
    code[3] = rne_u(JO_LOAD_CONST, 1);
    code[4] = rne_u(JO_RET, 0);
    JValue fn = rne_fn(s, "observeTask", 0, 0, k, 2, code, 5);

    JValue t = rne_task_new(s, fn, NULL, 0);
    g_watched = t;
    j_root_push(s, &g_watched);
    CHECK_C(j_task_state(s, t) == JT_PENDING);
    CHECK_C(s->tasks.len == 0);

    CHECK_C(j_task_start(s, t) == JR_OK);
    CHECK_C(j_task_state(s, t) == JT_READY);
    CHECK_C(s->tasks.len == 1);
    CHECK_C(s->tasks.items[0].tag == JV_TASK);
    CHECK_C(s->tasks.items[0].as.ptr == t.as.ptr);
    CHECK_C(s->tasks.root != 0); /* FIFO buffer-root registered lazily */

    g_observe_calls = 0;
    g_state_in_cb = (JTaskState)-1;
    g_result_rc_in_cb = JR_OK;
    g_exception_rc_in_cb = JR_OK;
    g_cancel_rc_in_cb = JR_OK;
    g_result_out_in_cb = sentinel_value();
    g_exception_out_in_cb = sentinel_value();
    JValue drove = j_task_drive(s);
    CHECK_C(drove.tag == JV_TASK && drove.as.ptr == t.as.ptr);
    CHECK_C(g_observe_calls == 1);

    /* RUNNING was observable only while the task executed. */
    CHECK_C(g_state_in_cb == JT_RUNNING);
    CHECK_C(task_raw(t)->state == JT_COMPLETED); /* after drive */
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    CHECK_C(s->tasks.len == 0);
    CHECK_C(g_cancel_rc_in_cb == JR_ERR_BAD_STATE); /* cancel RUNNING */
    CHECK_C(g_result_rc_in_cb == JR_ERR_BAD_STATE);
    CHECK_C(g_exception_rc_in_cb == JR_ERR_BAD_STATE);
    expect_untouched(g_result_out_in_cb, sentinel_value());
    expect_untouched(g_exception_out_in_cb, sentinel_value());

    JValue result = sentinel_value();
    CHECK_C(j_task_result(s, t, &result) == JR_OK);
    CHECK_C(result.tag == JV_FLOAT && result.as.f == 6.25);
    CHECK_C(task_raw(t)->error == JR_OK);
    CHECK_C(j_value_is_null(task_raw(t)->exception));
    CHECK_C(task_raw(t)->result.tag == JV_FLOAT &&
            task_raw(t)->result.as.f == 6.25);

    /* Empty FIFO drive returns the in-band JV_NULL signal. */
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-P-03: COMPLETED result identity and immediate await ---- */

static void test_completed_result(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rne_class(s, "TaskResultErr", j_value_null());
    JValue msg = rne_strz(s, "task-result");
    JValue cause = j_throwable_new(s, base, rne_strz(s, "cause"),
                                   j_value_null());
    JValue ex = j_throwable_new(s, base, msg, cause);
    JValue k[1];
    k[0] = ex;
    uint32_t code[2];
    code[0] = rne_u(JO_LOAD_CONST, 0);
    code[1] = rne_u(JO_RET, 0);
    JValue fn = rne_fn(s, "returnThrowable", 0, 0, k, 1, code, 2);
    JValue t = rne_task_new(s, fn, NULL, 0);
    CHECK_C(j_task_start(s, t) == JR_OK);
    JValue drove = j_task_drive(s);
    CHECK_C(drove.as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    CHECK_C(task_raw(t)->error == JR_OK);
    CHECK_C(j_value_is_null(task_raw(t)->exception));
    CHECK_C(task_raw(t)->result.tag == JV_OBJECT &&
            task_raw(t)->result.as.ptr == ex.as.ptr);

    JValue out = sentinel_value();
    CHECK_C(j_task_result(s, t, &out) == JR_OK);
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
    out = sentinel_value();
    CHECK_C(j_task_result(s, t, &out) == JR_OK);
    CHECK_C(out.as.ptr == ex.as.ptr);
    /* exception getter on a COMPLETED task: BAD_STATE, *out untouched. */
    out = sentinel_value();
    CHECK_C(j_task_exception(s, t, &out) == JR_ERR_BAD_STATE);
    expect_untouched(out, sentinel_value());

    /* await on an already terminal task delivers immediately, with no drive. */
    out = sentinel_value();
    CHECK_C(j_task_await(s, t, &out) == JR_OK);
    CHECK_C(out.as.ptr == ex.as.ptr);
    for (int i = 0; i < 3; ++i) {
        out = sentinel_value();
        CHECK_C(j_task_await(s, t, &out) == JR_OK);
        CHECK_C(out.as.ptr == ex.as.ptr);
        CHECK_C(j_task_drive(s).tag == JV_NULL);
    }
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);

    /* A function that returns JV_NULL completes normally with a null result;
     * j_task_result still succeeds (state, not the value, gates success). */
    {
        uint32_t ncode[2];
        ncode[0] = rne_u(JO_LOAD_NULL, 0);
        ncode[1] = rne_u(JO_RET, 0);
        JValue nfn = rne_fn(s, "returnNull", 0, 0, NULL, 0, ncode, 2);
        JValue nt = rne_task_new(s, nfn, NULL, 0);
        CHECK_C(j_task_start(s, nt) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == nt.as.ptr);
        CHECK_C(j_task_state(s, nt) == JT_COMPLETED);
        JValue nout = sentinel_value();
        CHECK_C(j_task_result(s, nt, &nout) == JR_OK);
        CHECK_C(j_value_is_null(nout));
        nout = sentinel_value();
        CHECK_C(j_task_await(s, nt, &nout) == JR_OK);
        CHECK_C(j_value_is_null(nout));
        CHECK_C(task_raw(nt)->error == JR_OK);
        CHECK_C(j_value_is_null(task_raw(nt)->result));
        CHECK_C(j_value_is_null(task_raw(nt)->exception));
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-P-04: argument assembly matches j_vm_run's entry frame ---- */

static void test_argument_assembly(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* add(a, b): LOAD_LOCAL 0; LOAD_LOCAL 1; ADD; RET. */
    uint32_t code[4];
    code[0] = rne_u(JO_LOAD_LOCAL, 0);
    code[1] = rne_u(JO_LOAD_LOCAL, 1);
    code[2] = rne_u(JO_ADD, 0);
    code[3] = rne_u(JO_RET, 0);
    JValue addfn = rne_fn(s, "add2", 2, 2, NULL, 0, code, 4);
    JValue args[2];
    args[0] = j_value_float(1.5);
    args[1] = j_value_float(2.25);
    JValue t = rne_task_new(s, addfn, args, 2);
    CHECK_C(j_task_start(s, t) == JR_OK);
    JValue out = sentinel_value();
    CHECK_C(j_task_await(s, t, &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 3.75);
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);

    /* The same function and args through plain j_vm_run agree. */
    {
        JValue direct = sentinel_value();
        CHECK_C(j_vm_run(s, addfn, args, 2, &direct) == JR_OK);
        CHECK_C(direct.tag == JV_FLOAT && direct.as.f == 3.75);
    }

    /* A GC-object argument is passed by handle identity through the copied
     * args buffer (identity function: LOAD_LOCAL 0; RET). */
    {
        JValue base = rne_class(s, "TaskArgErr", j_value_null());
        JValue ex = j_throwable_new(s, base, rne_strz(s, "arg"),
                                    j_value_null());
        uint32_t idcode[2];
        idcode[0] = rne_u(JO_LOAD_LOCAL, 0);
        idcode[1] = rne_u(JO_RET, 0);
        JValue idfn = rne_fn(s, "idArg", 1, 1, NULL, 0, idcode, 2);
        JValue arg1[1];
        arg1[0] = ex;
        JValue idt = rne_task_new(s, idfn, arg1, 1);
        CHECK_C(task_raw(idt)->argc == 1);
        CHECK_C(task_raw(idt)->args[0].tag == JV_OBJECT);
        CHECK_C(task_raw(idt)->args[0].as.ptr == ex.as.ptr);
        arg1[0] = j_value_null(); /* host buffer discarded */
        CHECK_C(task_raw(idt)->args[0].as.ptr == ex.as.ptr);
        CHECK_C(j_task_start(s, idt) == JR_OK);
        out = sentinel_value();
        CHECK_C(j_task_await(s, idt, &out) == JR_OK);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
        CHECK_C(j_throwable_message(s, out).as.ptr ==
                j_throwable_message(s, ex).as.ptr);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-N-02: recoverable j_task_new failures, zero side effects ---- */

static void test_new_recoverable(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue t;
    JValue out = sentinel_value();
    CHECK_C(s->tasks.len == 0);

    /* (a) argc != arity -> JR_ERR_ARITY, before validation: a function that
     * is ALSO structurally invalid must not be validated by this call. */
    {
        uint32_t badcode[2];
        /* RN-F Erratum-N2 moved the sample to 0x19; closures batch 6
         * defines 0x00..0x4E, so the still-reserved sample lives at 0x4F. */
        badcode[0] = 0x4F000000u;
        badcode[1] = rne_u(JO_RET, 0);
        JValue badfn = rne_fn(s, "arityFirst", 2, 2, NULL, 0, badcode, 2);
        CHECK_C(!j_vm_function_is_validated(s, badfn));
        JValue args[2];
        args[0] = j_value_float(1.0);
        args[1] = j_value_float(2.0);
        size_t before = j_gc_object_count(s);
        out = sentinel_value();
        CHECK_C(j_task_new(s, badfn, args, 1, &out) == JR_ERR_ARITY);
        expect_untouched(out, sentinel_value());
        CHECK_C(j_gc_object_count(s) == before);
        CHECK_C(!j_vm_function_is_validated(s, badfn));
        CHECK_C(j_task_new(s, badfn, args, 3, &out) == JR_ERR_ARITY);
        CHECK_C(j_gc_object_count(s) == before);
        CHECK_C(!j_vm_function_is_validated(s, badfn));
        CHECK_C(s->tasks.len == 0);
    }

    /* (b) invalid bytecode -> JR_ERR_BAD_ENCODING; object list unchanged,
     * out untouched, function still not validated. */
    {
        uint32_t badcode[2];
        badcode[0] = 0x4F000000u;
        badcode[1] = rne_u(JO_RET, 0);
        JValue badfn = rne_fn(s, "badTaskFn", 0, 0, NULL, 0, badcode, 2);
        uint32_t lines[2] = {5, 6};
        j_vm_function_set_line_table(s, badfn, lines);
        CHECK_C(!j_vm_function_is_validated(s, badfn));
        size_t before = j_gc_object_count(s);
        out = sentinel_value();
        CHECK_C(j_task_new(s, badfn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
        expect_untouched(out, sentinel_value());
        CHECK_C(j_gc_object_count(s) == before);
        CHECK_C(!j_vm_function_is_validated(s, badfn));
        CHECK_C(s->tasks.len == 0);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_BAD_ENCODING);
        CHECK_C(err.fn.as.ptr == badfn.as.ptr);
        CHECK_C(err.ip == 0);
        /* Repeating the same call stays a recoverable zero-side-effect error. */
        CHECK_C(j_task_new(s, badfn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
        CHECK_C(j_gc_object_count(s) == before);
    }

    /* (c) success: fn->validated is set; repeated creation succeeds. */
    {
        uint32_t code[2];
        code[0] = rne_u(JO_LOAD_NULL, 0);
        code[1] = rne_u(JO_RET, 0);
        JValue fn = rne_fn(s, "validTaskFn", 0, 0, NULL, 0, code, 2);
        CHECK_C(!j_vm_function_is_validated(s, fn));
        size_t before = j_gc_object_count(s);
        out = sentinel_value();
        CHECK_C(j_task_new(s, fn, NULL, 0, &out) == JR_OK);
        CHECK_C(out.tag == JV_TASK);
        CHECK_C(j_vm_function_is_validated(s, fn));
        CHECK_C(j_gc_object_count(s) == before + 1);
        t = out;
        CHECK_C(j_task_state(s, t) == JT_PENDING);
        JValue out2 = sentinel_value();
        CHECK_C(j_task_new(s, fn, NULL, 0, &out2) == JR_OK);
        CHECK_C(out2.tag == JV_TASK);
        CHECK_C(out2.as.ptr != out.as.ptr);
        CHECK_C(j_task_state(s, out2) == JT_PENDING);
        CHECK_C(j_gc_object_count(s) == before + 2);
        CHECK_C(s->tasks.len == 0);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-N-03: state errors are JR_ERR_BAD_STATE and change nothing ---- */

static void test_state_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    uint32_t kcode[2];
    kcode[0] = rne_u(JO_LOAD_CONST, 0);
    kcode[1] = rne_u(JO_RET, 0);
    JValue kk[1];
    kk[0] = j_value_float(42.0);
    JValue fn = rne_fn(s, "answer", 0, 0, kk, 1, kcode, 2);

    /* double start on READY */
    JValue a = rne_task_new(s, fn, NULL, 0);
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(s->tasks.len == 1);
    CHECK_C(j_task_start(s, a) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_state(s, a) == JT_READY);
    CHECK_C(s->tasks.len == 1);
    CHECK_C(s->tasks.items[0].as.ptr == a.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);
    CHECK_C(s->tasks.len == 0);
    CHECK_C(j_task_start(s, a) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_cancel(s, a) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);
    /* terminal result is unchanged by the rejected transitions */
    {
        JValue res = sentinel_value();
        CHECK_C(j_task_result(s, a, &res) == JR_OK);
        CHECK_C(res.tag == JV_FLOAT && res.as.f == 42.0);
    }

    /* cancel PENDING -> CANCELLED; terminal thereafter */
    JValue b = rne_task_new(s, fn, NULL, 0);
    CHECK_C(j_task_cancel(s, b) == JR_OK);
    CHECK_C(j_task_state(s, b) == JT_CANCELLED);
    CHECK_C(task_raw(b)->error == JR_ERR_CANCELLED);
    CHECK_C(j_value_is_null(task_raw(b)->result));
    CHECK_C(j_value_is_null(task_raw(b)->exception));
    CHECK_C(j_task_cancel(s, b) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_start(s, b) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_state(s, b) == JT_CANCELLED);
    CHECK_C(s->tasks.len == 0);

    /* start then cancel READY: removed from FIFO, not executed */
    JValue c = rne_task_new(s, fn, NULL, 0);
    CHECK_C(j_task_start(s, c) == JR_OK);
    CHECK_C(s->tasks.len == 1);
    CHECK_C(j_task_cancel(s, c) == JR_OK);
    CHECK_C(j_task_state(s, c) == JT_CANCELLED);
    CHECK_C(s->tasks.len == 0);
    CHECK_C(j_task_start(s, c) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_cancel(s, c) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    /* FAILED is terminal too */
    {
        JValue base = rne_class(s, "TaskFailErr", j_value_null());
        JValue ex = j_throwable_new(s, base, rne_strz(s, "state-fail"),
                                    j_value_null());
        JValue fk[1];
        fk[0] = ex;
        uint32_t fcode[3];
        fcode[0] = rne_u(JO_LOAD_CONST, 0);
        fcode[1] = rne_u(JO_THROW, 0);
        fcode[2] = rne_u(JO_RET, 0);
        JValue ffn = rne_fn(s, "failTask", 0, 0, fk, 1, fcode, 3);
        JValue d = rne_task_new(s, ffn, NULL, 0);
        CHECK_C(j_task_start(s, d) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == d.as.ptr);
        CHECK_C(j_task_state(s, d) == JT_FAILED);
        CHECK_C(j_task_start(s, d) == JR_ERR_BAD_STATE);
        CHECK_C(j_task_cancel(s, d) == JR_ERR_BAD_STATE);
        CHECK_C(j_task_state(s, d) == JT_FAILED);
        CHECK_C(task_raw(d)->error == JR_ERR_UNCAUGHT);
        CHECK_C(task_raw(d)->exception.as.ptr == ex.as.ptr);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-N-01 / N-03 (bad handles): abort-class programming errors ---- */

static void task_abort_child(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    uint32_t code[2];
    code[0] = rne_u(JO_LOAD_LOCAL, 0);
    code[1] = rne_u(JO_RET, 0);
    JValue fn1 = rne_fn(s, "idOne", 1, 1, NULL, 0, code, 2);
    uint32_t ncode[2];
    ncode[0] = rne_u(JO_LOAD_NULL, 0);
    ncode[1] = rne_u(JO_RET, 0);
    JValue fn0 = rne_fn(s, "nil0", 0, 0, NULL, 0, ncode, 2);
    JValue t = rne_task_new(s, fn0, NULL, 0);
    JValue cls = rne_class(s, "AbortTaskErr", j_value_null());
    JValue ex = j_throwable_new(s, cls, rne_strz(s, "abort"), j_value_null());
    JValue nf = rne_native(s, "nativeNotTask", 0, cb_observe_self);
    JValue out;
    out = j_value_null();

    if (strcmp(mode, "new-fn-function") == 0) {
        (void)j_task_new(s, nf, NULL, 0, &out);
    } else if (strcmp(mode, "new-fn-null") == 0) {
        (void)j_task_new(s, j_value_null(), NULL, 0, &out);
    } else if (strcmp(mode, "new-fn-float") == 0) {
        (void)j_task_new(s, j_value_float(1.0), NULL, 0, &out);
    } else if (strcmp(mode, "new-fn-task") == 0) {
        (void)j_task_new(s, t, NULL, 0, &out);
    } else if (strcmp(mode, "new-fn-throwable") == 0) {
        (void)j_task_new(s, ex, NULL, 0, &out);
    } else if (strcmp(mode, "new-s-null") == 0) {
        (void)j_task_new(NULL, fn0, NULL, 0, &out);
    } else if (strcmp(mode, "new-out-null") == 0) {
        (void)j_task_new(s, fn0, NULL, 0, NULL);
    } else if (strcmp(mode, "new-args-null") == 0) {
        (void)j_task_new(s, fn1, NULL, 1, &out);
    } else if (strcmp(mode, "start-bad-null") == 0) {
        (void)j_task_start(s, j_value_null());
    } else if (strcmp(mode, "start-bad-fn") == 0) {
        (void)j_task_start(s, fn0);
    } else if (strcmp(mode, "start-bad-throwable") == 0) {
        (void)j_task_start(s, ex);
    } else if (strcmp(mode, "start-s-null") == 0) {
        (void)j_task_start(NULL, t);
    } else if (strcmp(mode, "cancel-bad-float") == 0) {
        (void)j_task_cancel(s, j_value_float(1.0));
    } else if (strcmp(mode, "cancel-bad-class") == 0) {
        (void)j_task_cancel(s, cls);
    } else if (strcmp(mode, "state-bad-class") == 0) {
        (void)j_task_state(s, cls);
    } else if (strcmp(mode, "state-bad-null") == 0) {
        (void)j_task_state(s, j_value_null());
    } else if (strcmp(mode, "result-bad-null") == 0) {
        (void)j_task_result(s, j_value_null(), &out);
    } else if (strcmp(mode, "result-bad-fn") == 0) {
        (void)j_task_result(s, fn0, &out);
    } else if (strcmp(mode, "result-out-null") == 0) {
        (void)j_task_result(s, t, NULL);
    } else if (strcmp(mode, "exception-bad-fn") == 0) {
        (void)j_task_exception(s, fn0, &out);
    } else if (strcmp(mode, "exception-out-null") == 0) {
        (void)j_task_exception(s, t, NULL);
    } else if (strcmp(mode, "await-bad-null-handle") == 0) {
        (void)j_task_await(s, j_value_null(), &out);
    } else if (strcmp(mode, "await-bad-fn-handle") == 0) {
        (void)j_task_await(s, fn0, &out);
    } else if (strcmp(mode, "await-out-null") == 0) {
        (void)j_task_await(s, t, NULL);
    } else if (strcmp(mode, "await-s-null") == 0) {
        (void)j_task_await(NULL, t, &out);
    } else {
        j_rt_free(s);
        exit(0);
    }
    /* Reaching this line means the aborting API did not abort. */
    j_rt_free(s);
    exit(0);
}

static void test_abort_cases(const char* argv0) {
    static const char* const modes[] = {
        "new-fn-function", "new-fn-null", "new-fn-float", "new-fn-task",
        "new-fn-throwable",
        "new-s-null", "new-out-null", "new-args-null",
        "start-bad-null", "start-bad-fn", "start-bad-throwable",
        "start-s-null",
        "cancel-bad-float", "cancel-bad-class",
        "state-bad-class", "state-bad-null",
        "result-bad-null", "result-bad-fn", "result-out-null",
        "exception-bad-fn", "exception-out-null",
        "await-bad-null-handle", "await-bad-fn-handle", "await-out-null",
        "await-s-null"
    };
    rne_expect_aborts(argv0, modes, sizeof modes / sizeof modes[0],
                      "JTask");
    printf("abort_cases: OK (%zu modes)\n",
           sizeof modes / sizeof modes[0]);
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc > 1) {
        task_abort_child(argv[1]);
        return 0;
    }
    test_task_creation();
    test_state_machine();
    test_completed_result();
    test_argument_assembly();
    test_new_recoverable();
    test_state_errors();
    test_abort_cases(argv[0]);
    return rne_report("test_rne_task");
}
