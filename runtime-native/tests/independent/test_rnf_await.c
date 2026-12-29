/* Independent verification: RN-F JO_AWAIT semantics 鈥?immediate delivery,
 * suspend/wake/deliver, FAILED-UNCAUGHT re-injection, FAILED-internal and
 * CANCELLED delivery, fan-in order, chained awaits, per-slice step budgets
 * and continuation/operand-residue behaviour.
 *
 * Contract: docs/RUNTIME_NATIVE_SUSPEND_CONTRACT.md sections 5/6/8 and
 * matrix rows RN-F-P-01..09. Built on the public API plus the frozen JTask
 * internals (white-box snapshots of the wake delivery context). */
#include "rnf_check.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* ---- native observation callbacks ---- */

static JValue g_watched;
static JTaskState g_watched_state;
static int g_watched_hits;

static JResult native_watch_state(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    g_watched_state = j_task_state(s, g_watched);
    g_watched_hits++;
    *out = j_value_null();
    return JR_OK;
}

/* Runtime task-handle channel: lets bytecode await a handle that is never
 * stored in a constant pool or local slot (single-wait provenance). */
static JValue g_handles[4];

static JResult native_get_handle(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)s;
    CHECK(argc == 1);
    CHECK(args[0].tag == JV_FLOAT);
    int idx = (int)args[0].as.f;
    CHECK(idx >= 0 && idx < 4);
    *out = g_handles[idx];
    return JR_OK;
}

/* arity 0: fetch g_handles[idx] (const 0 = native, const 1 = index), await
 * it, return the delivered result. */
static JValue make_get_await_ret_fn(JState* s, const char* name, double idx) {
    JValue k[2];
    k[0] = rnf_native(s, "get-a", 1, native_get_handle);
    k[1] = j_value_float(idx);
    uint32_t code[5] = {rnf_u(JO_LOAD_CONST, 0), rnf_u(JO_LOAD_CONST, 1),
                        rnf_u(JO_CALL, 1), rnf_u(JO_AWAIT, 0),
                        rnf_u(JO_RET, 0)};
    return rnf_fn(s, name, 0, 0, k, 2, code, 5);
}

static char g_log[64];
static size_t g_log_len;

static void log_reset(void) {
    g_log_len = 0;
    g_log[0] = '\0';
}

static JResult native_log(JState* s, const JValue* args, size_t argc,
                          JValue* out) {
    (void)argc;
    CHECK(args[0].tag == JV_STRING);
    const char* data = j_string_data(s, args[0]);
    if (g_log_len + 1 < sizeof g_log) g_log[g_log_len++] = data[0];
    g_log[g_log_len] = '\0';
    *out = args[0];
    return JR_OK;
}

static uint64_t g_steps_seen;
static int g_probe_hits;

static JResult native_step_probe(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args;
    (void)argc;
    g_steps_seen = s->vm.steps_left;
    g_probe_hits++;
    *out = j_value_null();
    return JR_OK;
}

/* arity 1, locals 1: await the argument inside a FINALLY window whose
 * handler would log 'F'; used to prove internal-error/cancel delivery never
 * consults the table.  [0..3] body, [4..9] handler. */
static JValue make_await_finally_guard(JState* s, const char* name) {
    JValue k[3];
    k[0] = rnf_native(s, "log-a", 1, native_log);
    k[1] = rnf_strz(s, "F");
    k[2] = j_value_null();
    uint32_t code[10];
    code[0] = rnf_u(JO_LOAD_LOCAL, 0);
    code[1] = rnf_u(JO_AWAIT, 0);
    code[2] = rnf_u(JO_LOAD_NULL, 0);
    code[3] = rnf_u(JO_RET, 0);
    code[4] = rnf_u(JO_LOAD_CONST, 0);
    code[5] = rnf_u(JO_LOAD_CONST, 1);
    code[6] = rnf_u(JO_CALL, 1);
    code[7] = rnf_u(JO_POP, 0);
    code[8] = rnf_u(JO_END_FINALLY, 0);
    code[9] = rnf_u(JO_RET, 0);
    JValue fn = rnf_fn(s, name, 1, 1, k, 3, code, 10);
    JVmExEntry e[1];
    e[0] = rnf_ex(0, 2, 4, JVX_FINALLY, 0); /* covers the await at unit 1 */
    j_vm_function_set_ex_table(s, fn, e, 1);
    return fn;
}

/* arity 0, locals 0: log one char per constant (skipping the native slot at
 * index 0), yield between chars, then return `final_value`. */
static JValue make_log_yield_fn(JState* s, const char* name,
                                const char* script, double final_value) {
    size_t n = strlen(script);
    CHECK(n + 2 <= 32);
    JValue k[34];
    k[0] = rnf_native(s, "log-t", 1, native_log);
    for (size_t i = 0; i < n; ++i) {
        char buf[2];
        buf[0] = script[i];
        buf[1] = '\0';
        k[1 + i] = rnf_strz(s, buf);
    }
    k[1 + n] = j_value_float(final_value);
    uint32_t code[32 * 5 + 4];
    size_t c = 0;
    for (size_t i = 0; i < n; ++i) {
        code[c++] = rnf_u(JO_LOAD_CONST, 0);
        code[c++] = rnf_u(JO_LOAD_CONST, (uint32_t)(1 + i));
        code[c++] = rnf_u(JO_CALL, 1);
        code[c++] = rnf_u(JO_POP, 0);
        if (i + 1 < n) code[c++] = rnf_u(JO_YIELD, 0);
    }
    code[c++] = rnf_u(JO_LOAD_CONST, (uint32_t)(1 + n));
    code[c++] = rnf_u(JO_RET, 0);
    return rnf_fn(s, name, 0, 0, k, n + 2, code, c);
}

/* ---- RN-F-P-01: immediate delivery; the awaiter is never WAITING ---- */

static void test_p01_immediate_delivery(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue payload = rnf_strz(s, "immediate-payload");
    JValue bfn = rnf_const_ret_fn(s, "b-p01", payload);
    JValue b = rnf_task_new(s, bfn, NULL, 0);
    CHECK_C(j_task_start(s, b) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK_C(j_task_state(s, b) == JT_COMPLETED);

    /* A watches itself, then awaits B as the last unit.  The watcher sees
     * RUNNING mid-slice; nothing may ever observe WAITING. */
    JValue wk[2];
    wk[0] = rnf_native(s, "watch-a", 0, native_watch_state);
    wk[1] = j_value_null();
    uint32_t acode[7];
    acode[0] = rnf_u(JO_LOAD_CONST, 0);
    acode[1] = rnf_u(JO_CALL, 0);
    acode[2] = rnf_u(JO_POP, 0);
    acode[3] = rnf_u(JO_LOAD_LOCAL, 0);
    acode[4] = rnf_u(JO_AWAIT, 0);
    acode[5] = rnf_u(JO_RET, 0);
    JValue afn = rnf_fn(s, "a-p01", 1, 1, wk, 2, acode, 6);
    JValue a = rnf_task_new(s, afn, &b, 1);
    g_watched = a;
    j_root_push(s, &g_watched);
    g_watched_state = (JTaskState)-1;
    g_watched_hits = 0;
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_state(s, a) == JT_READY);
    JTask* at = rnf_task_raw(a);
    JTask* bt = rnf_task_raw(b);
    CHECK_C(at->state == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    /* One drive call finished the whole await: immediate delivery. */
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);
    CHECK_C(g_watched_hits == 1);
    CHECK_C(g_watched_state == JT_RUNNING); /* mid-slice observation */
    JValue ra = rnf_sentinel();
    CHECK_C(j_task_result(s, a, &ra) == JR_OK);
    CHECK_C(ra.tag == JV_STRING && ra.as.ptr == payload.as.ptr);
    /* No suspension machinery was ever engaged. */
    CHECK_C(at->snap == NULL && at->wait_target.tag == JV_NULL);
    CHECK_C(at->waiters == NULL && at->waiter_len == 0);
    CHECK_C(at->resume_kind == JTRK_NONE);
    CHECK_C(bt->waiter_len == 0 && bt->waiters == NULL);
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    /* A float payload round-trips with value equality, and the same body
     * awaited twice in a row delivers twice. */
    JValue numfn = rnf_const_ret_fn(s, "b-p01b", j_value_float(19.25));
    JValue b2 = rnf_task_new(s, numfn, NULL, 0);
    CHECK_C(j_task_start(s, b2) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == b2.as.ptr);
    JValue a2 = rnf_task_new(s, afn, &b2, 1);
    CHECK_C(j_task_start(s, a2) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a2.as.ptr);
    JValue r2 = rnf_sentinel();
    CHECK_C(j_task_result(s, a2, &r2) == JR_OK);
    CHECK_C(r2.tag == JV_FLOAT && r2.as.f == 19.25);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-02: suspend on a PENDING target, wake-up and delivery ---- */

static void test_p02_suspend_wake_deliver(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue tfn = make_log_yield_fn(s, "t-p02", "Wv", 21.5);
    JValue afn = rnf_await_ret_fn(s, "a-p02");
    JValue t = rnf_task_new(s, tfn, NULL, 0);
    j_root_push(s, &t);
    JValue a = rnf_task_new(s, afn, &t, 1);
    j_root_push(s, &a);
    JTask* at = rnf_task_raw(a);
    JTask* tt = rnf_task_raw(t);

    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    /* The PENDING target was auto-started onto the FIFO tail. */
    CHECK_C(j_task_state(s, t) == JT_READY);
    CHECK_C(s->tasks.len == 1 && s->tasks.items[0].as.ptr == t.as.ptr);
    CHECK_C(at->snap != NULL && at->snap->frame_len == 1);
    CHECK_C(at->wait_target.tag == JV_TASK &&
            at->wait_target.as.ptr == t.as.ptr);
    CHECK_C(tt->waiter_len == 1 && tt->waiters != NULL &&
            tt->waiters[0].as.ptr == a.as.ptr);
    CHECK_C(tt->waiter_root != 0);
    /* Non-terminal field discipline holds while WAITING. */
    CHECK_C(at->result.tag == JV_NULL && at->exception.tag == JV_NULL &&
            at->error == JR_OK);

    /* Target slice 1: logs and yields; stays READY with a snapshot. */
    log_reset();
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(g_log_len == 1 && g_log[0] == 'W');
    CHECK_C(j_task_state(s, t) == JT_READY);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    CHECK_C(tt->snap != NULL);

    /* Target slice 2: completes and wakes the awaiter to the FIFO tail. */
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    CHECK_C(j_task_state(s, a) == JT_READY);
    CHECK_C(at->wait_target.tag == JV_NULL);
    CHECK_C(at->resume_kind == JTRK_RESULT);
    CHECK_C(at->resume_value.tag == JV_FLOAT && at->resume_value.as.f == 21.5);
    CHECK_C(tt->waiter_len == 0 && tt->waiters == NULL &&
            tt->waiter_root == 0);
    CHECK_C(s->tasks.len == 1 && s->tasks.items[0].as.ptr == a.as.ptr);

    /* Resume slice: delivery pushes the result; RET returns it. */
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);
    JValue ra = rnf_sentinel();
    CHECK_C(j_task_result(s, a, &ra) == JR_OK);
    CHECK_C(ra.tag == JV_FLOAT && ra.as.f == 21.5);
    CHECK_C(at->snap == NULL);
    CHECK_C(at->resume_kind == JTRK_NONE &&
            at->resume_value.tag == JV_NULL && at->resume_error == JR_OK);
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-03: FAILED-UNCAUGHT re-injection, caught and uncaught ---- */

static void test_p03_rethrow(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = rnf_class(s, "BoomP03", j_value_null());
    JValue cause = rnf_throw(s, cls, "p03-root", j_value_null());
    JValue e = rnf_throw(s, cls, "p03-boom", cause);
    j_root_push(s, &e);
    JValue catchfn = rnf_await_catch_ret_fn(s, "catch-p03");

    /* Immediate delivery, caught: identity + payload survive the hop. */
    JValue bfn = rnf_throw_const_fn(s, "b-p03", e, false);
    JValue b = rnf_task_new(s, bfn, NULL, 0);
    j_root_push(s, &b);
    CHECK_C(j_task_start(s, b) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK_C(j_task_state(s, b) == JT_FAILED);
    CHECK_C(rnf_task_raw(b)->error == JR_ERR_UNCAUGHT);
    JValue a = rnf_task_new(s, catchfn, &b, 1);
    j_root_push(s, &a);
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);
    JValue ra = rnf_sentinel();
    CHECK_C(j_task_result(s, a, &ra) == JR_OK);
    CHECK_C(ra.tag == JV_OBJECT && ra.as.ptr == e.as.ptr);
    CHECK_C(j_throwable_class(s, ra).as.ptr == cls.as.ptr);
    JValue msg = j_throwable_message(s, ra);
    CHECK_C(msg.tag == JV_STRING &&
            j_string_equal(s, msg, rnf_strz(s, "p03-boom")));
    CHECK_C(j_throwable_cause(s, ra).as.ptr == cause.as.ptr);

    /* Immediate delivery, uncaught: FAILED + identity + await-unit origin. */
    uint32_t plain[4] = {rnf_u(JO_LOAD_LOCAL, 0), rnf_u(JO_AWAIT, 0),
                         rnf_u(JO_LOAD_NULL, 0), rnf_u(JO_RET, 0)};
    JValue plainfn = rnf_fn(s, "plain-p03", 1, 1, NULL, 0, plain, 4);
    uint32_t lines[4] = {10, 20, 30, 40};
    j_vm_function_set_line_table(s, plainfn, lines);
    j_root_push(s, &plainfn);
    JValue a2 = rnf_task_new(s, plainfn, &b, 1);
    CHECK_C(j_task_start(s, a2) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK_C(j_task_state(s, a2) == JT_FAILED);
    CHECK_C(rnf_task_raw(a2)->error == JR_ERR_UNCAUGHT);
    JValue ex2 = rnf_sentinel();
    CHECK_C(j_task_exception(s, a2, &ex2) == JR_OK);
    CHECK_C(ex2.tag == JV_OBJECT && ex2.as.ptr == e.as.ptr);
    rnf_check_error(s, JR_ERR_UNCAUGHT, plainfn, 1, 20);
    CHECK_C(rnf_task_raw(a2)->snap == NULL);

    /* Wake form, caught: the target yields, then throws. */
    JValue wfn = rnf_throw_const_fn(s, "w-p03", e, true);
    JValue w = rnf_task_new(s, wfn, NULL, 0);
    j_root_push(s, &w);
    JValue a3 = rnf_task_new(s, catchfn, &w, 1);
    CHECK_C(j_task_start(s, a3) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a3.as.ptr);
    CHECK_C(j_task_state(s, a3) == JT_WAITING);
    CHECK_C(j_task_drive(s).as.ptr == w.as.ptr); /* yield */
    CHECK_C(j_task_drive(s).as.ptr == w.as.ptr); /* throw, wake a3 */
    CHECK_C(j_task_state(s, w) == JT_FAILED);
    CHECK_C(j_task_state(s, a3) == JT_READY);
    CHECK_C(rnf_task_raw(a3)->resume_kind == JTRK_THROW);
    CHECK_C(rnf_task_raw(a3)->resume_value.as.ptr == e.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == a3.as.ptr);
    CHECK_C(j_task_state(s, a3) == JT_COMPLETED);
    JValue r3 = rnf_sentinel();
    CHECK_C(j_task_result(s, a3, &r3) == JR_OK);
    CHECK_C(r3.as.ptr == e.as.ptr);

    /* Wake form, uncaught: origin stays the await unit. */
    JValue w2 = rnf_task_new(s, wfn, NULL, 0);
    JValue a4 = rnf_task_new(s, plainfn, &w2, 1);
    CHECK_C(j_task_start(s, a4) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a4.as.ptr);
    CHECK_C(j_task_state(s, a4) == JT_WAITING);
    CHECK_C(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK_C(j_task_state(s, a4) == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == a4.as.ptr);
    CHECK_C(j_task_state(s, a4) == JT_FAILED);
    JValue ex4 = rnf_sentinel();
    CHECK_C(j_task_exception(s, a4, &ex4) == JR_OK);
    CHECK_C(ex4.as.ptr == e.as.ptr);
    rnf_check_error(s, JR_ERR_UNCAUGHT, plainfn, 1, 20);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-04: FAILED-internal delivery never consults the table ---- */

static void test_p04_internal_error_delivery(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    log_reset();

    uint32_t loop[1] = {rnf_u(JO_JUMP, 0)};
    JValue spinfn = rnf_fn(s, "spin-p04", 0, 0, NULL, 0, loop, 1);
    j_root_push(s, &spinfn);
    JValue guardfn = make_await_finally_guard(s, "guard-p04");
    j_root_push(s, &guardfn);

    /* Wake form: the target dies with STEP_LIMIT while A is WAITING. */
    JValue b = rnf_task_new(s, spinfn, NULL, 0);
    JValue a = rnf_task_new(s, guardfn, &b, 1);
    j_vm_set_limits(s, 6, 0, 0);
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK_C(j_task_state(s, b) == JT_FAILED);
    CHECK_C(rnf_task_raw(b)->error == JR_ERR_STEP_LIMIT);
    CHECK_C(j_task_state(s, a) == JT_READY);
    CHECK_C(rnf_task_raw(a)->resume_kind == JTRK_ERROR);
    CHECK_C(rnf_task_raw(a)->resume_error == JR_ERR_STEP_LIMIT);
    CHECK_C(g_log_len == 0);
    j_vm_set_limits(s, 0, 0, 0); /* the resume slice needs a full budget */
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_FAILED);
    CHECK_C(rnf_task_raw(a)->error == JR_ERR_STEP_LIMIT);
    CHECK_C(rnf_task_raw(a)->exception.tag == JV_NULL);
    CHECK_C(rnf_task_raw(a)->result.tag == JV_NULL);
    CHECK_C(rnf_task_raw(a)->snap == NULL);
    CHECK_C(g_log_len == 0); /* the FINALLY handler never ran */
    JValue tmp = rnf_sentinel();
    CHECK_C(j_task_result(s, a, &tmp) == JR_ERR_BAD_STATE);
    rnf_expect_untouched(tmp, rnf_sentinel());
    CHECK_C(j_task_exception(s, a, &tmp) == JR_ERR_BAD_STATE);
    rnf_expect_untouched(tmp, rnf_sentinel());
    rnf_check_error(s, JR_ERR_STEP_LIMIT, guardfn, 1, 0);

    /* Immediate form: the target is already FAILED when A awaits it. */
    JValue b2 = rnf_task_new(s, spinfn, NULL, 0);
    j_vm_set_limits(s, 3, 0, 0);
    CHECK_C(j_task_start(s, b2) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == b2.as.ptr);
    CHECK_C(j_task_state(s, b2) == JT_FAILED);
    j_vm_set_limits(s, 0, 0, 0);
    JValue a2 = rnf_task_new(s, guardfn, &b2, 1);
    CHECK_C(j_task_start(s, a2) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK_C(j_task_state(s, a2) == JT_FAILED); /* never WAITING */
    CHECK_C(rnf_task_raw(a2)->error == JR_ERR_STEP_LIMIT);
    CHECK_C(rnf_task_raw(a2)->exception.tag == JV_NULL);
    CHECK_C(g_log_len == 0);
    rnf_check_error(s, JR_ERR_STEP_LIMIT, guardfn, 1, 0);

    j_rt_free(s);
}

/* ---- RN-F-P-05: CANCELLED target delivery, immediate and wake forms ---- */

static void test_p05_cancelled_delivery(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    log_reset();
    JValue guardfn = make_await_finally_guard(s, "guard-p05");
    j_root_push(s, &guardfn);
    JValue tfn = make_log_yield_fn(s, "t-p05", "Z", 1.0);

    /* Immediate: cancel a READY target before anyone awaits it. */
    JValue t = rnf_task_new(s, tfn, NULL, 0);
    CHECK_C(j_task_start(s, t) == JR_OK);
    CHECK_C(j_task_cancel(s, t) == JR_OK);
    CHECK_C(j_task_state(s, t) == JT_CANCELLED);
    JValue a = rnf_task_new(s, guardfn, &t, 1);
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_FAILED);
    CHECK_C(rnf_task_raw(a)->error == JR_ERR_CANCELLED);
    CHECK_C(rnf_task_raw(a)->exception.tag == JV_NULL);
    CHECK_C(g_log_len == 0);
    rnf_check_error(s, JR_ERR_CANCELLED, guardfn, 1, 0);

    /* Wake form: the awaiter is WAITING when the target is cancelled. */
    JValue t2 = rnf_task_new(s, tfn, NULL, 0);
    JValue a2 = rnf_task_new(s, guardfn, &t2, 1);
    CHECK_C(j_task_start(s, a2) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK_C(j_task_state(s, a2) == JT_WAITING);
    CHECK_C(j_task_state(s, t2) == JT_READY);
    CHECK_C(j_task_cancel(s, t2) == JR_OK);
    CHECK_C(j_task_state(s, t2) == JT_CANCELLED);
    CHECK_C(j_task_state(s, a2) == JT_READY);
    CHECK_C(rnf_task_raw(a2)->resume_kind == JTRK_ERROR);
    CHECK_C(rnf_task_raw(a2)->resume_error == JR_ERR_CANCELLED);
    CHECK_C(s->tasks.len == 1 &&
            s->tasks.items[0].as.ptr == a2.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK_C(j_task_state(s, a2) == JT_FAILED);
    CHECK_C(rnf_task_raw(a2)->error == JR_ERR_CANCELLED);
    CHECK_C(rnf_task_raw(a2)->exception.tag == JV_NULL);
    CHECK_C(g_log_len == 0);
    rnf_check_error(s, JR_ERR_CANCELLED, guardfn, 1, 0);

    j_rt_free(s);
}

/* ---- RN-F-P-06: fan-in wake order equals registration order ---- */

static void test_p06_fanin_order(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue payload = rnf_strz(s, "fanin-shared");
    JValue payloadfn = rnf_const_ret_fn(s, "t-p06b", payload);
    JValue t = rnf_task_new(s, payloadfn, NULL, 0);
    j_root_push(s, &t);
    g_handles[0] = t;
    JValue wfn = make_get_await_ret_fn(s, "w-p06", 0.0);
    j_root_push(s, &wfn);
    JValue w1 = rnf_task_new(s, wfn, NULL, 0);
    JValue w2 = rnf_task_new(s, wfn, NULL, 0);
    JValue w3 = rnf_task_new(s, wfn, NULL, 0);
    j_root_push(s, &w1);
    j_root_push(s, &w2);
    j_root_push(s, &w3);

    CHECK_C(j_task_start(s, w1) == JR_OK);
    CHECK_C(j_task_start(s, w2) == JR_OK);
    CHECK_C(j_task_start(s, w3) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == w1.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == w3.as.ptr);
    CHECK_C(j_task_state(s, w1) == JT_WAITING &&
            j_task_state(s, w2) == JT_WAITING &&
            j_task_state(s, w3) == JT_WAITING);
    CHECK_C(s->tasks.len == 1 && s->tasks.items[0].as.ptr == t.as.ptr);
    JTask* tt = rnf_task_raw(t);
    CHECK_C(tt->state == JT_READY);
    CHECK_C(tt->waiter_len == 3);
    CHECK_C(tt->waiters[0].as.ptr == w1.as.ptr &&
            tt->waiters[1].as.ptr == w2.as.ptr &&
            tt->waiters[2].as.ptr == w3.as.ptr);

    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr); /* completes */
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    CHECK_C(s->tasks.len == 3);
    CHECK_C(s->tasks.items[0].as.ptr == w1.as.ptr &&
            s->tasks.items[1].as.ptr == w2.as.ptr &&
            s->tasks.items[2].as.ptr == w3.as.ptr);
    CHECK_C(tt->waiter_len == 0 && tt->waiters == NULL &&
            tt->waiter_root == 0);
    CHECK_C(rnf_task_raw(w1)->resume_value.as.ptr == payload.as.ptr &&
            rnf_task_raw(w2)->resume_value.as.ptr == payload.as.ptr &&
            rnf_task_raw(w3)->resume_value.as.ptr == payload.as.ptr);

    CHECK_C(j_task_drive(s).as.ptr == w1.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == w3.as.ptr);
    JValue r = rnf_sentinel();
    CHECK_C(j_task_result(s, w1, &r) == JR_OK && r.as.ptr == payload.as.ptr);
    CHECK_C(j_task_result(s, w2, &r) == JR_OK && r.as.ptr == payload.as.ptr);
    CHECK_C(j_task_result(s, w3, &r) == JR_OK && r.as.ptr == payload.as.ptr);
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-07: chained await C -> B -> A with wake propagation ---- */

static void test_p07_chain(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue leaf = rnf_strz(s, "chain-leaf");
    JValue cfn = rnf_const_ret_fn(s, "c-p07", leaf);
    JValue midfn = rnf_await_ret_fn(s, "b-p07");
    JValue topfn = rnf_await_ret_fn(s, "a-p07");
    j_root_push(s, &leaf);
    JValue c = rnf_task_new(s, cfn, NULL, 0);
    JValue b = rnf_task_new(s, midfn, &c, 1);
    JValue a = rnf_task_new(s, topfn, &b, 1);
    j_root_push(s, &c);
    j_root_push(s, &b);
    j_root_push(s, &a);

    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_start(s, b) == JR_OK);
    CHECK_C(j_task_start(s, c) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK_C(j_task_state(s, b) == JT_WAITING);
    CHECK_C(j_task_drive(s).as.ptr == c.as.ptr);
    CHECK_C(j_task_state(s, c) == JT_COMPLETED);
    /* C's completion wakes only B; A still waits for B. */
    CHECK_C(j_task_state(s, b) == JT_READY);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    CHECK_C(rnf_task_raw(b)->resume_kind == JTRK_RESULT);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK_C(j_task_state(s, b) == JT_COMPLETED);
    CHECK_C(j_task_state(s, a) == JT_READY);
    CHECK_C(rnf_task_raw(a)->resume_kind == JTRK_RESULT);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);

    JValue r = rnf_sentinel();
    CHECK_C(j_task_result(s, a, &r) == JR_OK && r.as.ptr == leaf.as.ptr);
    CHECK_C(j_task_result(s, b, &r) == JR_OK && r.as.ptr == leaf.as.ptr);
    CHECK_C(j_task_result(s, c, &r) == JR_OK && r.as.ptr == leaf.as.ptr);
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-08: step accounting (1-step await, 0-step delivery,
 *      full resume budget, resume-slice exhaustion) ---- */

static void test_p08_step_budget(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue bfn = rnf_const_ret_fn(s, "done-p08", j_value_float(6.0));
    JValue b = rnf_task_new(s, bfn, NULL, 0);
    CHECK_C(j_task_start(s, b) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);

    /* Immediate await: [LOAD_LOCAL, AWAIT, LOAD_CONST probe, CALL, POP, RET].
     * Inside the probe CALL, LOAD_LOCAL+AWAIT+LOAD_CONST+CALL = 4 steps of
     * the 200 budget have been consumed => steps_left == 196. */
    JValue pk[2];
    pk[0] = rnf_native(s, "probe-a", 0, native_step_probe);
    pk[1] = j_value_null();
    uint32_t pcode[6] = {rnf_u(JO_LOAD_LOCAL, 0), rnf_u(JO_AWAIT, 0),
                         rnf_u(JO_LOAD_CONST, 0), rnf_u(JO_CALL, 0),
                         rnf_u(JO_POP, 0), rnf_u(JO_RET, 0)};
    JValue pfn = rnf_fn(s, "probe-imm", 1, 1, pk, 2, pcode, 6);
    j_vm_set_limits(s, 200, 0, 0);
    g_probe_hits = 0;
    g_steps_seen = 0;
    JValue a = rnf_task_new(s, pfn, &b, 1);
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);
    CHECK_C(g_probe_hits == 1);
    CHECK_C(g_steps_seen == 196);

    /* Suspended await: delivery stage costs zero; the resume slice restarts
     * from the full budget.  [LOAD_LOCAL, AWAIT, LOAD_CONST probe, CALL,
     * POP, RET] again; inside the probe only LOAD_CONST+CALL were consumed
     * => 198. */
    JValue tfn = make_log_yield_fn(s, "late-p08", "Ly", 5.5);
    JValue t = rnf_task_new(s, tfn, NULL, 0);
    JValue a2 = rnf_task_new(s, pfn, &t, 1);
    CHECK_C(j_task_start(s, a2) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK_C(j_task_state(s, a2) == JT_WAITING);
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr); /* yield */
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr); /* complete, wake a2 */
    CHECK_C(j_task_state(s, a2) == JT_READY);
    g_probe_hits = 0;
    g_steps_seen = 0;
    CHECK_C(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK_C(j_task_state(s, a2) == JT_COMPLETED);
    CHECK_C(g_probe_hits == 1);
    CHECK_C(g_steps_seen == 198);
    j_vm_set_limits(s, 0, 0, 0);

    /* Suspension itself costs the AWAIT step: budget 2 fits exactly
     * [LOAD_LOCAL, AWAIT] and leaves the task WAITING; with budget 1 the
     * slice dies on LOAD_LOCAL before any suspension machinery runs. */
    JValue t3 = rnf_task_new(s, tfn, NULL, 0);
    /* Explicit RET: VM-0's implicit end returns JV_NULL, not TOS. */
    uint32_t scode[3] = {rnf_u(JO_LOAD_LOCAL, 0), rnf_u(JO_AWAIT, 0),
                         rnf_u(JO_RET, 0)};
    JValue sfn = rnf_fn(s, "exact-suspend", 1, 1, NULL, 0, scode, 3);
    j_vm_set_limits(s, 2, 0, 0);
    j_vm_set_limits(s, 1, 0, 0);
    JValue tight = rnf_task_new(s, sfn, &t3, 1);
    CHECK_C(j_task_start(s, tight) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == tight.as.ptr);
    CHECK_C(j_task_state(s, tight) == JT_FAILED);
    CHECK_C(rnf_task_raw(tight)->error == JR_ERR_STEP_LIMIT);
    CHECK_C(rnf_task_raw(tight)->snap == NULL);
    JValue a3 = rnf_task_new(s, sfn, &t3, 1);
    j_vm_set_limits(s, 2, 0, 0);
    CHECK_C(j_task_start(s, a3) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a3.as.ptr);
    CHECK_C(j_task_state(s, a3) == JT_WAITING);
    j_vm_set_limits(s, 0, 0, 0);
    CHECK_C(j_task_drive(s).as.ptr == t3.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == t3.as.ptr);
    CHECK_C(j_task_state(s, a3) == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == a3.as.ptr);
    CHECK_C(j_task_state(s, a3) == JT_COMPLETED);
    JValue r3 = rnf_sentinel();
    CHECK_C(j_task_result(s, a3, &r3) == JR_OK);
    CHECK_C(r3.tag == JV_FLOAT && r3.as.f == 5.5);
    j_vm_set_limits(s, 0, 0, 0);

    /* Resume-slice exhaustion: [LOAD_LOCAL, AWAIT, NOP, NOP, NOP, RET] with
     * a resume budget of 2 dies on the third NOP at ip 4. */
    JValue t4 = rnf_task_new(s, tfn, NULL, 0);
    uint32_t acode[6] = {rnf_u(JO_LOAD_LOCAL, 0), rnf_u(JO_AWAIT, 0),
                         rnf_u(JO_NOP, 0), rnf_u(JO_NOP, 0),
                         rnf_u(JO_NOP, 0), rnf_u(JO_RET, 0)};
    JValue afn = rnf_fn(s, "slow-resume", 1, 1, NULL, 0, acode, 6);
    uint32_t lines[6] = {7, 8, 9, 10, 11, 12};
    j_vm_function_set_line_table(s, afn, lines);
    JValue a4 = rnf_task_new(s, afn, &t4, 1);
    j_vm_set_limits(s, 2, 0, 0);
    CHECK_C(j_task_start(s, a4) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a4.as.ptr);
    CHECK_C(j_task_state(s, a4) == JT_WAITING);
    j_vm_set_limits(s, 6, 0, 0);
    CHECK_C(j_task_drive(s).as.ptr == t4.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == t4.as.ptr);
    CHECK_C(j_task_state(s, a4) == JT_READY);
    j_vm_set_limits(s, 2, 0, 0);
    CHECK_C(j_task_drive(s).as.ptr == a4.as.ptr);
    CHECK_C(j_task_state(s, a4) == JT_FAILED);
    CHECK_C(rnf_task_raw(a4)->error == JR_ERR_STEP_LIMIT);
    CHECK_C(rnf_task_raw(a4)->snap == NULL);
    CHECK_C(rnf_task_raw(a4)->exception.tag == JV_NULL);
    rnf_check_error(s, JR_ERR_STEP_LIMIT, afn, 4, 11);
    CHECK_C(j_task_drive(s).tag == JV_NULL);
    j_vm_set_limits(s, 0, 0, 0);
    j_rt_free(s);
}

/* ---- RN-F-P-09: continuation after await; failure residue == JO_THROW ---- */

static void test_p09_continuation_and_residue(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Continuation: instructions after the await run in the resumed slice.
     * [LOAD_LOCAL 0, AWAIT, LOAD_CONST 2.5, ADD, RET] over a 4.0 result
     * delivered by a yielding target. */
    JValue bfn = rnf_yield_const_ret_fn(s, "b-p09", j_value_float(4.0));
    JValue b = rnf_task_new(s, bfn, NULL, 0);
    JValue kk[1];
    kk[0] = j_value_float(2.5);
    uint32_t ccode[5] = {rnf_u(JO_LOAD_LOCAL, 0), rnf_u(JO_AWAIT, 0),
                         rnf_u(JO_LOAD_CONST, 0), rnf_u(JO_ADD, 0),
                         rnf_u(JO_RET, 0)};
    JValue cfn = rnf_fn(s, "cont-p09", 1, 1, kk, 1, ccode, 5);
    JValue c = rnf_task_new(s, cfn, &b, 1);
    CHECK_C(j_task_start(s, c) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == c.as.ptr);
    CHECK_C(j_task_state(s, c) == JT_WAITING);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr); /* yield */
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr); /* complete, wake c */
    CHECK_C(j_task_state(s, c) == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == c.as.ptr);
    CHECK_C(j_task_state(s, c) == JT_COMPLETED);
    JValue rc = rnf_sentinel();
    CHECK_C(j_task_result(s, c, &rc) == JR_OK);
    CHECK_C(rc.tag == JV_FLOAT && rc.as.f == 6.5);

    /* Residue: a value pushed before a failing await stays unconsulted by
     * the table; the EXCEPT handler observes exactly the exception, the
     * same as an equivalent JO_THROW body. */
    JValue cls = rnf_class(s, "ResP09", j_value_null());
    JValue e = rnf_throw(s, cls, "p09-residue", j_value_null());
    j_root_push(s, &e);
    JValue bad = rnf_task_new(
        s, rnf_throw_const_fn(s, "bad-p09", e, false), NULL, 0);
    j_root_push(s, &bad);
    CHECK_C(j_task_start(s, bad) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == bad.as.ptr);
    CHECK_C(j_task_state(s, bad) == JT_FAILED);

    JValue hk[3];
    hk[0] = j_value_float(9.0);  /* residue pushed first */
    hk[1] = j_value_null();      /* wildcard except class */
    hk[2] = j_value_null();      /* returned by the handler body normally */
    /* 0: LOAD_CONST 0 (residue)   1: LOAD_LOCAL 0   2: AWAIT (fails)
     * 3: LOAD_CONST 2             4: RET
     * 5: handler RET (exception is the sole operand) */
    uint32_t hcode[7];
    hcode[0] = rnf_u(JO_LOAD_CONST, 0);
    hcode[1] = rnf_u(JO_LOAD_LOCAL, 0);
    hcode[2] = rnf_u(JO_AWAIT, 0);
    hcode[3] = rnf_u(JO_LOAD_CONST, 2);
    hcode[4] = rnf_u(JO_RET, 0);
    hcode[5] = rnf_u(JO_RET, 0);
    hcode[6] = rnf_u(JO_NOP, 0);
    JValue await_fail_fn = rnf_fn(s, "res-await", 1, 1, hk, 3, hcode, 6);
    JVmExEntry te[1];
    te[0] = rnf_ex(0, 3, 5, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, await_fail_fn, te, 1);
    j_root_push(s, &await_fail_fn);

    /* The same residue shape with an explicit JO_THROW (constants: residue,
     * throwable, null) must deliver the identical outcome through a task. */
    uint32_t tcode[7];
    tcode[0] = rnf_u(JO_LOAD_CONST, 0);
    tcode[1] = rnf_u(JO_LOAD_CONST, 1);
    tcode[2] = rnf_u(JO_THROW, 0);
    tcode[3] = rnf_u(JO_LOAD_CONST, 2);
    tcode[4] = rnf_u(JO_RET, 0);
    tcode[5] = rnf_u(JO_RET, 0);
    tcode[6] = rnf_u(JO_NOP, 0);
    JValue tk[3];
    tk[0] = j_value_float(9.0);
    tk[1] = e;
    tk[2] = j_value_null();
    JValue throw_fn = rnf_fn(s, "res-throw", 0, 0, tk, 3, tcode, 6);
    JVmExEntry te2[1];
    te2[0] = rnf_ex(0, 3, 5, JVX_EXCEPT, 2);
    j_vm_function_set_ex_table(s, throw_fn, te2, 1);
    j_root_push(s, &throw_fn);

    JValue aa = rnf_task_new(s, await_fail_fn, &bad, 1);
    CHECK_C(j_task_start(s, aa) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == aa.as.ptr);
    CHECK_C(j_task_state(s, aa) == JT_COMPLETED);
    JValue ra = rnf_sentinel();
    CHECK_C(j_task_result(s, aa, &ra) == JR_OK);
    CHECK_C(ra.as.ptr == e.as.ptr);

    JValue tt = rnf_task_new(s, throw_fn, NULL, 0);
    CHECK_C(j_task_start(s, tt) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == tt.as.ptr);
    CHECK_C(j_task_state(s, tt) == JT_COMPLETED);
    JValue rt = rnf_sentinel();
    CHECK_C(j_task_result(s, tt, &rt) == JR_OK);
    CHECK_C(rt.as.ptr == e.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    (void)argc;
    (void)argv;
    test_p01_immediate_delivery();
    test_p02_suspend_wake_deliver();
    test_p03_rethrow();
    test_p04_internal_error_delivery();
    test_p05_cancelled_delivery();
    test_p06_fanin_order();
    test_p07_chain();
    test_p08_step_budget();
    test_p09_continuation_and_residue();
    return rnf_report("test_rnf_await");
}
