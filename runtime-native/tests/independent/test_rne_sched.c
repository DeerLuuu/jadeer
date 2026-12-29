/* Independent verification: RN-E cooperative scheduler — FIFO order,
 * determinism, per-drive step budget, cancel, drive/await semantics, run-time
 * spawn/cancel/self-observation and nested drive/await abort boundary.
 *
 * Contract: docs/RUNTIME_NATIVE_TASKS_CONTRACT.md sections 4/5 and matrix
 * rows RN-E-P-05..16, RN-E-P-14, RN-E-N-04. Built on the public API; the
 * frozen JTaskQueue and JVm layouts are inspected white-box where needed. */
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

/* ---- native event log ---- */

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

/* A zero-arity task body: mark(tag); return ret. */
static JValue make_mark_fn(JState* s, const char* name, char tag,
                           double ret) {
    JValue markfn = rne_native(s, "mark", 1, cb_mark);
    JValue k[3];
    k[0] = markfn;
    k[1] = j_value_float((double)(unsigned char)tag);
    k[2] = j_value_float(ret);
    uint32_t code[6];
    code[0] = rne_u(JO_LOAD_CONST, 0);
    code[1] = rne_u(JO_LOAD_CONST, 1);
    code[2] = rne_u(JO_CALL, 1);
    code[3] = rne_u(JO_POP, 0);
    code[4] = rne_u(JO_LOAD_CONST, 2);
    code[5] = rne_u(JO_RET, 0);
    return rne_fn(s, name, 0, 0, k, 3, code, 6);
}

/* A zero-arity task body: native(); return ret. */
static JValue make_call_return_fn(JState* s, const char* name, JValue native0,
                                  double ret) {
    JValue k[2];
    k[0] = native0;
    k[1] = j_value_float(ret);
    uint32_t code[5];
    code[0] = rne_u(JO_LOAD_CONST, 0);
    code[1] = rne_u(JO_CALL, 0);
    code[2] = rne_u(JO_POP, 0);
    code[3] = rne_u(JO_LOAD_CONST, 1);
    code[4] = rne_u(JO_RET, 0);
    return rne_fn(s, name, 0, 0, k, 2, code, 5);
}

static void finish_state(JState* s, size_t mark) {
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-P-05 / P-14: FIFO order, drive handle identity, empty queue ---- */

static void test_fifo_and_drive(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fa = make_mark_fn(s, "tA", 'A', 1.0);
    JValue fb = make_mark_fn(s, "tB", 'B', 2.0);
    JValue fc = make_mark_fn(s, "tC", 'C', 3.0);
    JValue ta = rne_task_new(s, fa, NULL, 0);
    JValue tb = rne_task_new(s, fb, NULL, 0);
    JValue tc = rne_task_new(s, fc, NULL, 0);

    CHECK_C(j_task_state(s, ta) == JT_PENDING);
    CHECK_C(j_task_state(s, tb) == JT_PENDING);
    CHECK_C(j_task_state(s, tc) == JT_PENDING);
    log_reset();

    CHECK_C(j_task_start(s, ta) == JR_OK);
    CHECK_C(j_task_start(s, tb) == JR_OK);
    CHECK_C(j_task_start(s, tc) == JR_OK);
    CHECK_C(s->tasks.len == 3);
    CHECK_C(s->tasks.items[0].as.ptr == ta.as.ptr);
    CHECK_C(s->tasks.items[1].as.ptr == tb.as.ptr);
    CHECK_C(s->tasks.items[2].as.ptr == tc.as.ptr);
    CHECK_C(j_task_state(s, ta) == JT_READY);
    CHECK_C(j_task_state(s, tb) == JT_READY);
    CHECK_C(j_task_state(s, tc) == JT_READY);

    /* drive #1 executes A: returns the executed task's handle (P-14). */
    JValue d1 = j_task_drive(s);
    CHECK_C(d1.tag == JV_TASK && d1.as.ptr == ta.as.ptr);
    CHECK_C(j_task_state(s, ta) == JT_COMPLETED);
    log_expect("A");
    CHECK_C(s->tasks.len == 2);
    CHECK_C(s->tasks.items[0].as.ptr == tb.as.ptr);
    CHECK_C(s->tasks.items[1].as.ptr == tc.as.ptr);
    {
        JValue r = sentinel_value();
        CHECK_C(j_task_result(s, d1, &r) == JR_OK);
        CHECK_C(r.tag == JV_FLOAT && r.as.f == 1.0);
    }

    JValue d2 = j_task_drive(s);
    CHECK_C(d2.tag == JV_TASK && d2.as.ptr == tb.as.ptr);
    log_expect("AB");
    CHECK_C(j_task_state(s, tb) == JT_COMPLETED);
    CHECK_C(s->tasks.len == 1);
    CHECK_C(s->tasks.items[0].as.ptr == tc.as.ptr);
    {
        JValue r = sentinel_value();
        CHECK_C(j_task_result(s, d2, &r) == JR_OK);
        CHECK_C(r.tag == JV_FLOAT && r.as.f == 2.0);
    }

    JValue d3 = j_task_drive(s);
    CHECK_C(d3.as.ptr == tc.as.ptr);
    log_expect("ABC");
    CHECK_C(j_task_state(s, tc) == JT_COMPLETED);
    CHECK_C(s->tasks.len == 0);
    {
        JValue r = sentinel_value();
        CHECK_C(j_task_result(s, d3, &r) == JR_OK);
        CHECK_C(r.tag == JV_FLOAT && r.as.f == 3.0);
    }

    /* Each task executed exactly once; the empty FIFO drives to JV_NULL. */
    for (int i = 0; i < 3; ++i) {
        CHECK_C(j_task_drive(s).tag == JV_NULL);
    }
    log_expect("ABC");
    CHECK_C(j_task_state(s, ta) == JT_COMPLETED);
    CHECK_C(j_task_state(s, tb) == JT_COMPLETED);
    CHECK_C(j_task_state(s, tc) == JT_COMPLETED);

    finish_state(s, mark);
}

/* ---- RN-E-P-06: determinism across two independent JStates ---- */

static void run_determinism_script(JState* s) {
    size_t mark = j_root_mark(s);
    JValue fa = make_mark_fn(s, "dA", 'A', 1.0);
    JValue fb = make_mark_fn(s, "dB", 'B', 2.0);
    JValue fc = make_mark_fn(s, "dC", 'C', 3.0);
    JValue fd = make_mark_fn(s, "dD", 'D', 4.0);
    JValue ta = rne_task_new(s, fa, NULL, 0);
    JValue tb = rne_task_new(s, fb, NULL, 0);
    JValue tc = rne_task_new(s, fc, NULL, 0);
    JValue td = rne_task_new(s, fd, NULL, 0);
    CHECK(j_task_start(s, ta) == JR_OK);
    CHECK(j_task_start(s, tb) == JR_OK);
    CHECK(j_task_start(s, tc) == JR_OK);
    CHECK(j_task_cancel(s, tb) == JR_OK);
    CHECK(j_task_start(s, td) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == ta.as.ptr);
    CHECK(j_task_drive(s).as.ptr == tc.as.ptr);
    CHECK(j_task_drive(s).as.ptr == td.as.ptr);
    CHECK(j_task_drive(s).tag == JV_NULL);
    CHECK(j_task_state(s, ta) == JT_COMPLETED);
    CHECK(j_task_state(s, tb) == JT_CANCELLED);
    CHECK(j_task_state(s, tc) == JT_COMPLETED);
    CHECK(j_task_state(s, td) == JT_COMPLETED);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
}

static void test_determinism(void) {
    JState* s1 = j_rt_new();
    JState* s2 = j_rt_new();
    CHECK(s1 != NULL && s2 != NULL);

    log_reset();
    run_determinism_script(s1);
    log_expect("ACD");
    char log1[128];
    memcpy(log1, g_log, g_log_len + 1);

    log_reset();
    run_determinism_script(s2);
    log_expect("ACD");
    CHECK_C(strcmp(log1, g_log) == 0);
    j_rt_free(s1);
    j_rt_free(s2);
}

/* ---- RN-E-P-07 / P-11: cancel READY middle task; await cancelled ---- */

static void test_cancel_ready(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fa = make_mark_fn(s, "cA", 'A', 1.0);
    JValue fb = make_mark_fn(s, "cB", 'B', 2.0);
    JValue fc = make_mark_fn(s, "cC", 'C', 3.0);
    JValue ta = rne_task_new(s, fa, NULL, 0);
    JValue tb = rne_task_new(s, fb, NULL, 0);
    JValue tc = rne_task_new(s, fc, NULL, 0);
    CHECK_C(j_task_start(s, ta) == JR_OK);
    CHECK_C(j_task_start(s, tb) == JR_OK);
    CHECK_C(j_task_start(s, tc) == JR_OK);
    log_reset();

    CHECK_C(j_task_cancel(s, tb) == JR_OK);
    CHECK_C(j_task_state(s, tb) == JT_CANCELLED);
    CHECK_C(((JTask*)tb.as.ptr)->error == JR_ERR_CANCELLED);
    CHECK_C(s->tasks.len == 2);
    CHECK_C(s->tasks.items[0].as.ptr == ta.as.ptr);
    CHECK_C(s->tasks.items[1].as.ptr == tc.as.ptr);
    CHECK_C(j_task_start(s, tb) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_cancel(s, tb) == JR_ERR_BAD_STATE);

    CHECK_C(j_task_drive(s).as.ptr == ta.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == tc.as.ptr);
    CHECK_C(j_task_drive(s).tag == JV_NULL);
    log_expect("AC"); /* B never ran */
    CHECK_C(j_task_state(s, tb) == JT_CANCELLED);
    CHECK_C(j_task_state(s, ta) == JT_COMPLETED);
    CHECK_C(j_task_state(s, tc) == JT_COMPLETED);

    /* RN-E-P-11: awaiting a CANCELLED task returns JR_ERR_CANCELLED and
     * leaves *out untouched; repeated await is the same. */
    JValue out = sentinel_value();
    CHECK_C(j_task_await(s, tb, &out) == JR_ERR_CANCELLED);
    expect_untouched(out, sentinel_value());
    out = sentinel_value();
    CHECK_C(j_task_await(s, tb, &out) == JR_ERR_CANCELLED);
    expect_untouched(out, sentinel_value());
    CHECK_C(j_task_state(s, tb) == JT_CANCELLED);
    log_expect("AC");
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    finish_state(s, mark);
}

/* ---- RN-E-P-08 / P-09 / P-10: await drives FIFO, terminal immediate read,
 *      PENDING auto-start at the FIFO tail ---- */

static void test_await_fifo_and_terminal(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* P-08: start A, B; await(B) drives A first, then B, and delivers B. */
    JValue fa = make_mark_fn(s, "aA", 'A', 1.5);
    JValue fb = make_mark_fn(s, "aB", 'B', 2.25);
    JValue ta = rne_task_new(s, fa, NULL, 0);
    JValue tb = rne_task_new(s, fb, NULL, 0);
    CHECK_C(j_task_start(s, ta) == JR_OK);
    CHECK_C(j_task_start(s, tb) == JR_OK);
    log_reset();
    JValue out = sentinel_value();
    CHECK_C(j_task_await(s, tb, &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 2.25);
    log_expect("AB");
    CHECK_C(j_task_state(s, ta) == JT_COMPLETED);
    CHECK_C(j_task_state(s, tb) == JT_COMPLETED);
    CHECK_C(s->tasks.len == 0);
    {
        JValue ra = sentinel_value();
        CHECK_C(j_task_result(s, ta, &ra) == JR_OK);
        CHECK_C(ra.tag == JV_FLOAT && ra.as.f == 1.5);
    }

    /* P-09: terminal await is immediate, idempotent, drives nothing. */
    log_reset();
    for (int i = 0; i < 4; ++i) {
        JValue o = sentinel_value();
        CHECK_C(j_task_await(s, tb, &o) == JR_OK);
        CHECK_C(o.tag == JV_FLOAT && o.as.f == 2.25);
        CHECK_C(j_task_drive(s).tag == JV_NULL);
    }
    {
        JValue o = sentinel_value();
        CHECK_C(j_task_await(s, ta, &o) == JR_OK);
        CHECK_C(o.tag == JV_FLOAT && o.as.f == 1.5);
    }
    log_expect(""); /* zero tasks were driven */

    /* P-10: await(PENDING) auto-starts at the FIFO tail: B was started first,
     * then await(A) appends A behind B => execution order B, A. */
    JValue fa2 = make_mark_fn(s, "tailA", 'T', 7.5);
    JValue fb2 = make_mark_fn(s, "firstB", 'B', 6.5);
    JValue ta2 = rne_task_new(s, fa2, NULL, 0);
    JValue tb2 = rne_task_new(s, fb2, NULL, 0);
    CHECK_C(j_task_start(s, tb2) == JR_OK); /* B is already in the FIFO */
    log_reset();
    JValue out2 = sentinel_value();
    CHECK_C(j_task_await(s, ta2, &out2) == JR_OK);
    CHECK_C(out2.tag == JV_FLOAT && out2.as.f == 7.5);
    log_expect("BT");
    CHECK_C(j_task_state(s, ta2) == JT_COMPLETED);
    CHECK_C(j_task_state(s, tb2) == JT_COMPLETED);
    CHECK_C(s->tasks.len == 0);
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    finish_state(s, mark);
}

/* ---- RN-E-P-12: a task's native callback creates and starts another task;
 *      it is appended at the queue tail and runs after A completes ---- */

static JValue g_spawn_fn;
static JValue g_spawn_child;
static JResult g_spawn_rc = JR_OK;
static JValue g_watched_a;
static JValue g_watched_c;
static JTaskState g_obs_self = (JTaskState)-1;
static JTaskState g_obs_ready = (JTaskState)-1;

static JResult cb_spawn_child(JState* s, const JValue* args, size_t argc,
                              JValue* out) {
    (void)args;
    (void)argc;
    g_obs_self = j_task_state(s, g_watched_a);
    g_obs_ready = j_task_state(s, g_watched_c);
    JValue child = j_value_null();
    JResult rc = j_task_new(s, g_spawn_fn, NULL, 0, &child);
    if (rc == JR_OK) rc = j_task_start(s, child);
    g_spawn_rc = rc;
    g_spawn_child = child;
    *out = j_value_null();
    return JR_OK;
}

static void test_run_internal_spawn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    g_spawn_fn = make_mark_fn(s, "spawnedB", 'B', 20.0);
    g_spawn_child = j_value_null();
    j_root_push(s, &g_spawn_fn);
    j_root_push(s, &g_spawn_child);

    JValue spawn_native = rne_native(s, "spawnChild", 0, cb_spawn_child);
    JValue markfn = rne_native(s, "mark", 1, cb_mark);
    JValue ak[4];
    ak[0] = spawn_native;
    ak[1] = markfn;
    ak[2] = j_value_float((double)(unsigned char)'A');
    ak[3] = j_value_float(10.0);
    uint32_t acode[9];
    acode[0] = rne_u(JO_LOAD_CONST, 0);
    acode[1] = rne_u(JO_CALL, 0);       /* spawn + start B */
    acode[2] = rne_u(JO_POP, 0);
    acode[3] = rne_u(JO_LOAD_CONST, 1);
    acode[4] = rne_u(JO_LOAD_CONST, 2); /* 'A' */
    acode[5] = rne_u(JO_CALL, 1);
    acode[6] = rne_u(JO_POP, 0);
    acode[7] = rne_u(JO_LOAD_CONST, 3);
    acode[8] = rne_u(JO_RET, 0);
    JValue fan = rne_fn(s, "spawnerA", 0, 0, ak, 4, acode, 9);

    JValue fcn = make_mark_fn(s, "preexistingC", 'C', 30.0);
    JValue ta = rne_task_new(s, fan, NULL, 0);
    JValue tc = rne_task_new(s, fcn, NULL, 0);
    g_watched_a = ta;
    g_watched_c = tc;

    /* Queue before A runs: [A, C]. A spawns B during its run => [C, B]. */
    CHECK_C(j_task_start(s, ta) == JR_OK);
    CHECK_C(j_task_start(s, tc) == JR_OK);
    log_reset();
    g_spawn_rc = (JResult)-1;
    g_obs_self = (JTaskState)-1;
    g_obs_ready = (JTaskState)-1;
    JValue d = j_task_drive(s);
    CHECK_C(d.tag == JV_TASK && d.as.ptr == ta.as.ptr);
    log_expect("A");
    CHECK_C(g_spawn_rc == JR_OK);
    CHECK_C(g_spawn_child.tag == JV_TASK);
    CHECK_C(j_task_state(s, g_spawn_child) == JT_READY);
    CHECK_C(g_obs_self == JT_RUNNING); /* P-16: self-observation in callback */
    CHECK_C(g_obs_ready == JT_READY);  /* C was still waiting in the FIFO */
    CHECK_C(j_task_state(s, ta) == JT_COMPLETED);
    CHECK_C(s->tasks.len == 2);
    CHECK_C(s->tasks.items[0].as.ptr == tc.as.ptr);
    CHECK_C(s->tasks.items[1].as.ptr == g_spawn_child.as.ptr);

    CHECK_C(j_task_drive(s).as.ptr == tc.as.ptr);
    log_expect("AC");
    CHECK_C(j_task_state(s, tc) == JT_COMPLETED);
    CHECK_C(j_task_drive(s).as.ptr == g_spawn_child.as.ptr);
    log_expect("ACB");
    CHECK_C(j_task_state(s, g_spawn_child) == JT_COMPLETED);
    {
        JValue r = sentinel_value();
        CHECK_C(j_task_result(s, g_spawn_child, &r) == JR_OK);
        CHECK_C(r.tag == JV_FLOAT && r.as.f == 20.0);
    }
    CHECK_C(j_task_drive(s).tag == JV_NULL);
    log_expect("ACB");

    finish_state(s, mark);
    g_spawn_fn = j_value_null();
    g_spawn_child = j_value_null();
}

/* ---- RN-E-P-13: each drive gets a full step budget; failure is isolated ---- */

static void test_per_drive_budget(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    uint32_t loopcode[2];
    loopcode[0] = rne_u(JO_NOP, 0);
    loopcode[1] = rne_u(JO_JUMP, 0);
    JValue loopfn = rne_fn(s, "loopForever", 0, 0, NULL, 0, loopcode, 2);
    uint32_t lines[2] = {10, 20};
    j_vm_function_set_line_table(s, loopfn, lines);

    JValue bk[1];
    bk[0] = j_value_float(7.0);
    uint32_t bcode[2];
    bcode[0] = rne_u(JO_LOAD_CONST, 0);
    bcode[1] = rne_u(JO_RET, 0);
    JValue bfn = rne_fn(s, "freshBudget", 0, 0, bk, 1, bcode, 2);

    JValue ta = rne_task_new(s, loopfn, NULL, 0);
    JValue tb = rne_task_new(s, bfn, NULL, 0);
    j_vm_set_limits(s, 5, 0, 0);
    CHECK_C(j_task_start(s, ta) == JR_OK);
    CHECK_C(j_task_start(s, tb) == JR_OK);

    /* A exhausts its per-drive budget -> FAILED(JR_ERR_STEP_LIMIT), no
     * exception, result null; last_error survives drive for diagnosis. */
    JValue d = j_task_drive(s);
    CHECK_C(d.as.ptr == ta.as.ptr);
    CHECK_C(j_task_state(s, ta) == JT_FAILED);
    JTask* ra = (JTask*)ta.as.ptr;
    CHECK_C(ra->error == JR_ERR_STEP_LIMIT);
    CHECK_C(j_value_is_null(ra->result));
    CHECK_C(j_value_is_null(ra->exception));
    {
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_STEP_LIMIT);
        CHECK_C(err.fn.as.ptr == loopfn.as.ptr);
        CHECK_C(err.ip == 1); /* the JUMP unit: 5 steps exhausted */
        CHECK_C(err.line == 20);
    }
    {
        JValue out = sentinel_value();
        CHECK_C(j_task_result(s, ta, &out) == JR_ERR_BAD_STATE);
        expect_untouched(out, sentinel_value());
        CHECK_C(j_task_exception(s, ta, &out) == JR_ERR_BAD_STATE);
        expect_untouched(out, sentinel_value());
    }

    /* B is unaffected: it receives a fresh full budget and completes. */
    d = j_task_drive(s);
    CHECK_C(d.as.ptr == tb.as.ptr);
    CHECK_C(j_task_state(s, tb) == JT_COMPLETED);
    {
        JValue r = sentinel_value();
        CHECK_C(j_task_result(s, tb, &r) == JR_OK);
        CHECK_C(r.tag == JV_FLOAT && r.as.f == 7.0);
    }
    {
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_OK); /* B's successful run cleared last_error */
    }
    CHECK_C(j_task_state(s, ta) == JT_FAILED); /* scheduler state intact */
    CHECK_C(j_task_drive(s).tag == JV_NULL);
    j_vm_set_limits(s, 0, 0, 0);

    finish_state(s, mark);
}

/* ---- RN-E-P-15: run-internal cancel of a READY task (drive and await) ---- */

static JValue g_cancel_target;
static JResult g_cancel_rc = JR_OK;
static JTaskState g_cancel_self_state = (JTaskState)-1;
static JTaskState g_cancel_target_state = (JTaskState)-1;

static JResult cb_cancel_target(JState* s, const JValue* args, size_t argc,
                                JValue* out) {
    (void)args;
    (void)argc;
    g_cancel_self_state = j_task_state(s, g_watched_a);
    g_cancel_target_state = j_task_state(s, g_cancel_target);
    g_cancel_rc = j_task_cancel(s, g_cancel_target);
    *out = j_value_null();
    return JR_OK;
}

static void test_run_internal_cancel_drive(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cancel_native = rne_native(s, "cancelReady", 0, cb_cancel_target);
    JValue fan = make_call_return_fn(s, "cancellerA", cancel_native, 3.0);
    JValue fbn = make_mark_fn(s, "victimB", 'B', 4.0);
    JValue ta = rne_task_new(s, fan, NULL, 0);
    JValue tb = rne_task_new(s, fbn, NULL, 0);
    g_watched_a = ta;
    g_cancel_target = tb;

    CHECK_C(j_task_start(s, ta) == JR_OK);
    CHECK_C(j_task_start(s, tb) == JR_OK);
    log_reset();
    g_cancel_rc = (JResult)-1;
    g_cancel_self_state = (JTaskState)-1;
    g_cancel_target_state = (JTaskState)-1;
    JValue d = j_task_drive(s);
    CHECK_C(d.tag == JV_TASK && d.as.ptr == ta.as.ptr);
    CHECK_C(g_cancel_rc == JR_OK);
    CHECK_C(g_cancel_self_state == JT_RUNNING);
    CHECK_C(g_cancel_target_state == JT_READY);
    CHECK_C(j_task_state(s, ta) == JT_COMPLETED);
    CHECK_C(j_task_state(s, tb) == JT_CANCELLED);
    CHECK_C(((JTask*)tb.as.ptr)->error == JR_ERR_CANCELLED);
    CHECK_C(s->tasks.len == 0);
    CHECK_C(j_task_drive(s).tag == JV_NULL);
    log_expect(""); /* B was removed before it could run */

    JValue out = sentinel_value();
    CHECK_C(j_task_await(s, tb, &out) == JR_ERR_CANCELLED);
    expect_untouched(out, sentinel_value());
    CHECK_C(j_task_state(s, tb) == JT_CANCELLED);

    finish_state(s, mark);
}

static void test_run_internal_cancel_await(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* A (earlier in the FIFO) cancels the await target B while await(B) is
     * driving the queue. await must observe CANCELLED and return at once. */
    JValue cancel_native = rne_native(s, "cancelTarget", 0, cb_cancel_target);
    JValue markfn = rne_native(s, "mark", 1, cb_mark);
    JValue ak[4];
    ak[0] = cancel_native;
    ak[1] = markfn;
    ak[2] = j_value_float((double)(unsigned char)'A');
    ak[3] = j_value_float(8.0);
    uint32_t acode[8];
    acode[0] = rne_u(JO_LOAD_CONST, 0);
    acode[1] = rne_u(JO_CALL, 0); /* cancels B */
    acode[2] = rne_u(JO_POP, 0);
    acode[3] = rne_u(JO_LOAD_CONST, 1);
    acode[4] = rne_u(JO_LOAD_CONST, 2); /* 'A' */
    acode[5] = rne_u(JO_CALL, 1);
    acode[6] = rne_u(JO_POP, 0);
    acode[7] = rne_u(JO_RET, 0);
    JValue fan = rne_fn(s, "cancelThenMarkA", 0, 0, ak, 4, acode, 8);
    JValue fbn = make_mark_fn(s, "awaitVictimB", 'B', 9.0);
    JValue ta = rne_task_new(s, fan, NULL, 0);
    JValue tb = rne_task_new(s, fbn, NULL, 0);
    g_watched_a = ta;
    g_cancel_target = tb;

    CHECK_C(j_task_start(s, ta) == JR_OK);
    CHECK_C(j_task_start(s, tb) == JR_OK);
    log_reset();
    g_cancel_rc = (JResult)-1;
    JValue out = sentinel_value();
    CHECK_C(j_task_await(s, tb, &out) == JR_ERR_CANCELLED);
    expect_untouched(out, sentinel_value());
    log_expect("A"); /* B never executed */
    CHECK_C(g_cancel_rc == JR_OK);
    CHECK_C(j_task_state(s, ta) == JT_COMPLETED);
    CHECK_C(j_task_state(s, tb) == JT_CANCELLED);
    CHECK_C(s->tasks.len == 0);
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    finish_state(s, mark);
}

/* ---- RN-E-N-04: drive/await inside an active run abort ---- */

static JValue g_child_task;

static JResult cb_nested_drive(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    (void)args;
    (void)argc;
    (void)j_task_drive(s); /* must abort: vm.running == true */
    *out = j_value_null();
    return JR_OK;
}

static JResult cb_nested_await(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    (void)args;
    (void)argc;
    (void)j_task_await(s, g_child_task, out); /* must abort */
    *out = j_value_null();
    return JR_OK;
}

static void sched_abort_child(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue native0;
    if (strcmp(mode, "drive-in-callback") == 0) {
        native0 = rne_native(s, "nestedDrive", 0, cb_nested_drive);
    } else if (strcmp(mode, "await-in-callback") == 0) {
        native0 = rne_native(s, "nestedAwait", 0, cb_nested_await);
    } else {
        j_rt_free(s);
        exit(0);
    }
    JValue fn = make_call_return_fn(s, "nestedCaller", native0, 1.0);
    JValue t = rne_task_new(s, fn, NULL, 0);
    g_child_task = t;
    j_root_push(s, &g_child_task);
    CHECK(j_task_start(s, t) == JR_OK);
    JValue d = j_task_drive(s);
    (void)d;
    /* Reaching this line means the nested entry did not abort. */
    j_rt_free(s);
    exit(0);
}

static void test_nested_abort_cases(const char* argv0) {
    static const char* const modes[] = {
        "drive-in-callback", "await-in-callback"
    };
    rne_expect_aborts(argv0, modes, sizeof modes / sizeof modes[0],
                      "nested scheduler entry");
    printf("nested_abort_cases: OK (%zu modes)\n",
           sizeof modes / sizeof modes[0]);
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc > 1) {
        sched_abort_child(argv[1]);
        return 0;
    }
    test_fifo_and_drive();
    test_determinism();
    test_cancel_ready();
    test_await_fifo_and_terminal();
    test_run_internal_spawn();
    test_per_drive_budget();
    test_run_internal_cancel_drive();
    test_run_internal_cancel_await();
    test_nested_abort_cases(argv[0]);
    return rne_report("test_rne_sched");
}
