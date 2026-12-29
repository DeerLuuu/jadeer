/* Independent verification: RN-F GC integration 鈥?snapshot roots under
 * stress (GC1), wake-outcome rooting after the target dies (GC2), wait
 * graph / container cycles sweeping as a unit (GC3), the full suspend
 * lifecycle under stress collections (GC4), and churn plus destroy-time
 * root unregistration (GC5).
 *
 * Contract: docs/RUNTIME_NATIVE_SUSPEND_CONTRACT.md section 11 and matrix
 * rows RN-F-P-GC1..GC5. */
#include "rnf_check.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* Runtime string factory: fresh allocations reachable only through task
 * snapshots/locals (never through a constant pool). */
static const char* g_make_text = "gc-kept";

static JResult native_make_string(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    CHECK(j_string_new(s, g_make_text, strlen(g_make_text), out) == JR_OK);
    return JR_OK;
}

/* Throwaway allocations so stress collections fire mid-slice. */
static JResult native_alloc_junk(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args;
    (void)argc;
    JValue junk;
    CHECK(j_string_new(s, "gc-junk", 7, &junk) == JR_OK);
    (void)junk;
    *out = j_value_null();
    return JR_OK;
}

/* Runtime task-handle channel (never embedded in constants/locals). */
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

/* arity 0: allocate junk; yield; allocate junk; return a fresh string. */
static JValue make_gc_work_fn(JState* s) {
    JValue k[2];
    k[0] = rnf_native(s, "gc-junk", 0, native_alloc_junk);
    k[1] = rnf_native(s, "gc-make", 0, native_make_string);
    uint32_t code[10];
    code[0] = rnf_u(JO_LOAD_CONST, 0);
    code[1] = rnf_u(JO_CALL, 0);
    code[2] = rnf_u(JO_POP, 0);
    code[3] = rnf_u(JO_YIELD, 0);
    code[4] = rnf_u(JO_LOAD_CONST, 0);
    code[5] = rnf_u(JO_CALL, 0);
    code[6] = rnf_u(JO_POP, 0);
    code[7] = rnf_u(JO_LOAD_CONST, 1);
    code[8] = rnf_u(JO_CALL, 0);
    code[9] = rnf_u(JO_RET, 0);
    return rnf_fn(s, "gc-work", 0, 0, k, 2, code, 10);
}

/* arity 0: allocate junk; await g_handles[0]; allocate junk; return the
 * awaited result.  The target handle never enters the waiter's snapshot. */
static JValue make_gc_waiter_fn(JState* s) {
    JValue k[3];
    k[0] = rnf_native(s, "gc-junk", 0, native_alloc_junk);
    k[1] = rnf_native(s, "gc-get", 1, native_get_handle);
    k[2] = j_value_float(0.0);
    uint32_t code[11];
    code[0] = rnf_u(JO_LOAD_CONST, 0);
    code[1] = rnf_u(JO_CALL, 0);
    code[2] = rnf_u(JO_POP, 0);
    code[3] = rnf_u(JO_LOAD_CONST, 1);
    code[4] = rnf_u(JO_LOAD_CONST, 2);
    code[5] = rnf_u(JO_CALL, 1);
    code[6] = rnf_u(JO_AWAIT, 0);
    code[7] = rnf_u(JO_LOAD_CONST, 0);
    code[8] = rnf_u(JO_CALL, 0);
    code[9] = rnf_u(JO_POP, 0);
    code[10] = rnf_u(JO_RET, 0);
    return rnf_fn(s, "gc-waiter", 0, 0, k, 3, code, 11);
}

static void stress_allocs(JState* s, int n) {
    for (int i = 0; i < n; ++i) {
        JValue junk;
        CHECK(j_string_new(s, "gc-junk", 7, &junk) == JR_OK);
        (void)junk;
    }
}

/* ---- RN-F-P-GC1: snapshot roots keep suspended values alive ---- */

static void test_gc1_snapshot_roots(void) {
    /* (a) READY yield task: local holds a runtime-created string. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        g_make_text = "gc1-local";
        JValue k[1];
        k[0] = rnf_native(s, "gc-make", 0, native_make_string);
        uint32_t code[6];
        code[0] = rnf_u(JO_LOAD_CONST, 0);
        code[1] = rnf_u(JO_CALL, 0);
        code[2] = rnf_u(JO_STORE_LOCAL, 0);
        code[3] = rnf_u(JO_YIELD, 0);
        code[4] = rnf_u(JO_LOAD_LOCAL, 0);
        code[5] = rnf_u(JO_RET, 0);
        JValue fn = rnf_fn(s, "gc1-local-fn", 0, 1, k, 1, code, 6);
        j_root_push(s, &fn);
        JValue t = rnf_task_new(s, fn, NULL, 0);
        j_root_push(s, &t);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_READY);
        JTask* tt = rnf_task_raw(t);
        CHECK_C(tt->snap != NULL && tt->snap->stack[1].tag == JV_STRING);
        CHECK_C(strcmp(j_string_data(s, tt->snap->stack[1]), "gc1-local") ==
                0);
        j_gc_set_stress(s, true);
        stress_allocs(s, 150);
        j_gc_collect(s);
        CHECK_C(tt->snap != NULL && tt->snap->stack[1].tag == JV_STRING);
        CHECK_C(strcmp(j_string_data(s, tt->snap->stack[1]), "gc1-local") ==
                0);
        CHECK_C(j_task_state(s, t) == JT_READY);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_COMPLETED);
        JValue r = rnf_sentinel();
        CHECK_C(j_task_result(s, t, &r) == JR_OK);
        CHECK_C(r.tag == JV_STRING &&
                strcmp(j_string_data(s, r), "gc1-local") == 0);
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* (b) WAITING task: local string survives while parked on a target. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        g_make_text = "gc1-wait";
        JValue kw[3];
        kw[0] = rnf_native(s, "gc-make", 0, native_make_string);
        kw[1] = rnf_native(s, "gc-get", 1, native_get_handle);
        kw[2] = j_value_float(0.0);
        uint32_t cw[9];
        cw[0] = rnf_u(JO_LOAD_CONST, 0);
        cw[1] = rnf_u(JO_CALL, 0);
        cw[2] = rnf_u(JO_STORE_LOCAL, 0);
        cw[3] = rnf_u(JO_LOAD_CONST, 1);
        cw[4] = rnf_u(JO_LOAD_CONST, 2);
        cw[5] = rnf_u(JO_CALL, 1);
        cw[6] = rnf_u(JO_AWAIT, 0);
        cw[7] = rnf_u(JO_LOAD_LOCAL, 0);
        cw[8] = rnf_u(JO_RET, 0);
        JValue wfn = rnf_fn(s, "gc1-wait-fn", 0, 1, kw, 3, cw, 9);
        JValue tfn = rnf_yield_const_ret_fn(s, "gc1-tgt",
                                            j_value_float(2.0));
        j_root_push(s, &wfn);
        j_root_push(s, &tfn);
        JValue t = rnf_task_new(s, tfn, NULL, 0);
        g_handles[0] = t;
        JValue w = rnf_task_new(s, wfn, NULL, 0);
        j_root_push(s, &t);
        j_root_push(s, &w);
        CHECK_C(j_task_start(s, w) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK_C(j_task_state(s, w) == JT_WAITING);
        CHECK_C(j_task_state(s, t) == JT_READY);
        JTask* wt = rnf_task_raw(w);
        CHECK_C(wt->snap != NULL && wt->snap->stack[1].tag == JV_STRING);
        CHECK_C(strcmp(j_string_data(s, wt->snap->stack[1]), "gc1-wait") ==
                0);
        j_gc_set_stress(s, true);
        stress_allocs(s, 150);
        j_gc_collect(s);
        CHECK_C(wt->snap->stack[1].tag == JV_STRING);
        CHECK_C(strcmp(j_string_data(s, wt->snap->stack[1]), "gc1-wait") ==
                0);
        CHECK_C(j_task_state(s, w) == JT_WAITING);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr); /* yield */
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr); /* complete, wake */
        CHECK_C(j_task_state(s, w) == JT_READY);
        CHECK_C(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK_C(j_task_state(s, w) == JT_COMPLETED);
        JValue r = rnf_sentinel();
        CHECK_C(j_task_result(s, w, &r) == JR_OK);
        CHECK_C(r.tag == JV_STRING &&
                strcmp(j_string_data(s, r), "gc1-wait") == 0);
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* (c) pure operand slot below the top at yield time. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        g_make_text = "gc1-operand";
        JValue k[1];
        k[0] = rnf_native(s, "gc-make", 0, native_make_string);
        uint32_t code[4];
        code[0] = rnf_u(JO_LOAD_CONST, 0);
        code[1] = rnf_u(JO_CALL, 0);
        code[2] = rnf_u(JO_YIELD, 0);
        code[3] = rnf_u(JO_RET, 0);
        JValue fn = rnf_fn(s, "gc1-op-fn", 0, 0, k, 1, code, 4);
        j_root_push(s, &fn);
        JValue t = rnf_task_new(s, fn, NULL, 0);
        j_root_push(s, &t);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        JTask* tt = rnf_task_raw(t);
        CHECK_C(tt->snap != NULL && tt->snap->stack_len == 2);
        CHECK_C(tt->snap->stack[1].tag == JV_STRING);
        j_gc_set_stress(s, true);
        stress_allocs(s, 150);
        j_gc_collect(s);
        CHECK_C(tt->snap != NULL && tt->snap->stack[1].tag == JV_STRING);
        CHECK_C(strcmp(j_string_data(s, tt->snap->stack[1]),
                       "gc1-operand") == 0);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_COMPLETED);
        JValue r = rnf_sentinel();
        CHECK_C(j_task_result(s, t, &r) == JR_OK);
        CHECK_C(r.tag == JV_STRING &&
                strcmp(j_string_data(s, r), "gc1-operand") == 0);
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
}

/* ---- RN-F-P-GC2: wake outcome copied; target may then be collected ---- */

static void test_gc2_wake_outcome_roots(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    g_make_text = "gc2-payload";
    JValue k[1];
    k[0] = rnf_native(s, "gc-make", 0, native_make_string);
    uint32_t bcode[3];
    bcode[0] = rnf_u(JO_LOAD_CONST, 0);
    bcode[1] = rnf_u(JO_CALL, 0);
    bcode[2] = rnf_u(JO_RET, 0);
    JValue bfn = rnf_fn(s, "gc2-target", 0, 0, k, 1, bcode, 3);
    JValue afn = make_gc_waiter_fn(s);
    j_root_push(s, &bfn);
    j_root_push(s, &afn);
    JValue b = rnf_task_new(s, bfn, NULL, 0);
    JValue a = rnf_task_new(s, afn, NULL, 0);
    g_handles[0] = b; /* the waiter fetches the target at run time */
    j_root_push(s, &a);
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    CHECK_C(j_task_state(s, b) == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK_C(j_task_state(s, b) == JT_COMPLETED);
    CHECK_C(j_task_state(s, a) == JT_READY);
    JTask* at = rnf_task_raw(a);
    CHECK_C(at->resume_kind == JTRK_RESULT);
    CHECK_C(at->resume_value.tag == JV_STRING);
    CHECK_C(strcmp(j_string_data(s, at->resume_value), "gc2-payload") == 0);
    CHECK_C(at->wait_target.tag == JV_NULL);
    /* The target is now reachable only from the host's unrooted local. */
    size_t before = j_gc_object_count(s);
    j_gc_collect(s);
    size_t after = j_gc_object_count(s);
    CHECK_C(after < before);
    CHECK_C(j_task_state(s, a) == JT_READY);
    CHECK_C(at->resume_value.tag == JV_STRING);
    CHECK_C(strcmp(j_string_data(s, at->resume_value), "gc2-payload") == 0);
    /* Stress collections while the woken waiter sits in the FIFO. */
    j_gc_set_stress(s, true);
    stress_allocs(s, 100);
    j_gc_set_stress(s, false);
    CHECK_C(j_task_state(s, a) == JT_READY);
    CHECK_C(at->resume_value.tag == JV_STRING);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);
    JValue r = rnf_sentinel();
    CHECK_C(j_task_result(s, a, &r) == JR_OK);
    CHECK_C(r.tag == JV_STRING &&
            strcmp(j_string_data(s, r), "gc2-payload") == 0);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-GC3: wait graph + container cycles sweep as a unit ---- */

static void test_gc3_wait_graph_cycles(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue bfn = rnf_yield_const_ret_fn(s, "gc3-b", j_value_float(2.5));
    JValue afn = rnf_await_ret_fn(s, "gc3-a");
    JValue b = rnf_task_new(s, bfn, NULL, 0);
    JValue a = rnf_task_new(s, afn, &b, 1);
    JValue c = rnf_task_new(s, afn, &a, 1); /* C awaits A */
    /* C first (waits A), then A (waits B); B stays READY in the FIFO. */
    CHECK_C(j_task_start(s, c) == JR_OK);
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_start(s, b) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == c.as.ptr);
    CHECK_C(j_task_state(s, c) == JT_WAITING);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    CHECK_C(j_task_state(s, b) == JT_READY);
    /* A<->C cycle through waiter+wait_target edges. */
    JTask* at = rnf_task_raw(a);
    JTask* ct = rnf_task_raw(c);
    CHECK_C(at->waiter_len == 1 && at->waiters[0].as.ptr == c.as.ptr);
    CHECK_C(ct->wait_target.as.ptr == a.as.ptr);
    CHECK_C(at->wait_target.as.ptr == b.as.ptr);
    CHECK_C(rnf_task_raw(b)->waiters[0].as.ptr == a.as.ptr);

    /* External container cycle: arr contains itself and the whole graph. */
    JValue arr = j_array_new(s);
    j_array_push(s, arr, arr);
    j_array_push(s, arr, a);
    j_array_push(s, arr, c);
    j_array_push(s, arr, b);
    size_t mark = j_root_mark(s);
    j_root_push(s, &arr);
    j_gc_collect(s);
    size_t n1 = j_gc_object_count(s);
    CHECK_C(n1 > 0);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == n1);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == n1);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    CHECK_C(j_task_state(s, c) == JT_WAITING);
    CHECK_C(j_task_state(s, b) == JT_READY);

    /* White-box: drop the FIFO root (the wait forest's READY anchor) and
     * the host root; the whole cyclic component must sweep as a unit. */
    rnf_force_empty_ready_fifo(s);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-GC4: the full lifecycle under stress collections ---- */

static void test_gc4_stress_cycle(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_make_text = "gc4-payload";
    JValue workfn = make_gc_work_fn(s);
    JValue waiterfn = make_gc_waiter_fn(s);
    JValue cls = rnf_class(s, "Gc4Err", j_value_null());
    JValue e1 = rnf_throw(s, cls, "gc4-pending", j_value_null());
    /* FINALLY handler awaits g_handles[0] across the suspension. */
    JValue k[5];
    k[0] = e1;
    k[1] = rnf_native(s, "gc-get", 1, native_get_handle);
    k[2] = j_value_float(0.0);
    k[3] = j_value_null();
    k[4] = j_value_null(); /* wildcard class slot */
    uint32_t fcode[12];
    fcode[0] = rnf_u(JO_LOAD_CONST, 0);
    fcode[1] = rnf_u(JO_THROW, 0);
    fcode[2] = rnf_u(JO_RET, 0);
    fcode[3] = rnf_u(JO_LOAD_CONST, 1);
    fcode[4] = rnf_u(JO_LOAD_CONST, 2);
    fcode[5] = rnf_u(JO_CALL, 1);
    fcode[6] = rnf_u(JO_AWAIT, 0);
    fcode[7] = rnf_u(JO_POP, 0);
    fcode[8] = rnf_u(JO_END_FINALLY, 0);
    fcode[9] = rnf_u(JO_LOAD_NULL, 0);
    fcode[10] = rnf_u(JO_RET, 0);
    fcode[11] = rnf_u(JO_RET, 0);
    JValue finfn = rnf_fn(s, "gc4-fin", 0, 0, k, 5, fcode, 12);
    JVmExEntry tab[2];
    tab[0] = rnf_ex(0, 2, 3, JVX_FINALLY, 0);
    tab[1] = rnf_ex(0, 8, 11, JVX_EXCEPT, 4);
    j_vm_function_set_ex_table(s, finfn, tab, 2);
    j_root_push(s, &workfn);
    j_root_push(s, &waiterfn);
    j_root_push(s, &finfn);
    j_root_push(s, &e1);
    j_gc_set_stress(s, true);

    /* Part 1: fan-in over an allocating target. */
    {
        JValue w1 = rnf_task_new(s, waiterfn, NULL, 0);
        CHECK_C(j_task_start(s, w1) == JR_OK);
        /* Under stress each task must be FIFO-rooted (started) before the
         * next allocation, so create and start them one at a time. */
        JValue w2 = rnf_task_new(s, waiterfn, NULL, 0);
        CHECK_C(j_task_start(s, w2) == JR_OK);
        JValue t1 = rnf_task_new(s, workfn, NULL, 0);
        CHECK_C(j_task_start(s, t1) == JR_OK);
        g_handles[0] = t1;
        CHECK_C(j_task_drive(s).as.ptr == w1.as.ptr);
        CHECK_C(j_task_state(s, w1) == JT_WAITING);
        CHECK_C(j_task_drive(s).as.ptr == w2.as.ptr);
        CHECK_C(j_task_state(s, w2) == JT_WAITING);
        CHECK_C(j_task_drive(s).as.ptr == t1.as.ptr);
        CHECK_C(j_task_state(s, t1) == JT_READY);
        CHECK_C(j_task_drive(s).as.ptr == t1.as.ptr);
        CHECK_C(j_task_state(s, t1) == JT_COMPLETED);
        CHECK_C(j_task_state(s, w1) == JT_READY);
        CHECK_C(j_task_state(s, w2) == JT_READY);
        JValue tres = rnf_sentinel();
        CHECK_C(j_task_result(s, t1, &tres) == JR_OK);
        CHECK_C(tres.tag == JV_STRING);
        CHECK_C(strcmp(j_string_data(s, tres), "gc4-payload") == 0);
        size_t rmark = j_root_mark(s);
        j_root_push(s, &tres);
        CHECK_C(j_task_drive(s).as.ptr == w1.as.ptr);
        CHECK_C(j_task_state(s, w1) == JT_COMPLETED);
        JValue r1 = rnf_sentinel();
        CHECK_C(j_task_result(s, w1, &r1) == JR_OK);
        CHECK_C(r1.as.ptr == tres.as.ptr);
        CHECK_C(j_task_drive(s).as.ptr == w2.as.ptr);
        CHECK_C(j_task_state(s, w2) == JT_COMPLETED);
        JValue r2 = rnf_sentinel();
        CHECK_C(j_task_result(s, w2, &r2) == JR_OK);
        CHECK_C(r2.as.ptr == tres.as.ptr);
        j_root_restore(s, rmark);
    }
    /* Part 2: exception pending in a FINALLY handler across an await. */
    {
        JValue t2 = rnf_task_new(s, workfn, NULL, 0);
        size_t tmark = j_root_mark(s);
        j_root_push(s, &t2);
        JValue f = rnf_task_new(s, finfn, NULL, 0);
        CHECK_C(j_task_start(s, f) == JR_OK);
        g_handles[0] = t2;
        CHECK_C(j_task_drive(s).as.ptr == f.as.ptr);
        CHECK_C(j_task_state(s, f) == JT_WAITING);
        j_root_restore(s, tmark); /* f->wait_target + waiters root t2 */
        CHECK_C(j_task_state(s, t2) == JT_READY);
        JTask* ft = rnf_task_raw(f);
        CHECK_C(ft->snap != NULL &&
                ft->snap->pending_ex[0].as.ptr == e1.as.ptr);
        CHECK_C(j_task_drive(s).as.ptr == t2.as.ptr);
        CHECK_C(j_task_state(s, t2) == JT_READY);
        CHECK_C(j_task_drive(s).as.ptr == t2.as.ptr);
        CHECK_C(j_task_state(s, t2) == JT_COMPLETED);
        CHECK_C(j_task_state(s, f) == JT_READY);
        CHECK_C(ft->resume_kind == JTRK_RESULT);
        CHECK_C(j_task_drive(s).as.ptr == f.as.ptr);
        CHECK_C(j_task_state(s, f) == JT_COMPLETED);
        JValue rf = rnf_sentinel();
        CHECK_C(j_task_result(s, f, &rf) == JR_OK);
        CHECK_C(rf.as.ptr == e1.as.ptr);
    }
    /* Part 3: cancel a WAITING task after stress allocations. */
    {
        JValue t3 = rnf_task_new(s, workfn, NULL, 0);
        size_t tmark = j_root_mark(s);
        j_root_push(s, &t3);
        JValue f2 = rnf_task_new(s, finfn, NULL, 0);
        CHECK_C(j_task_start(s, f2) == JR_OK);
        g_handles[0] = t3;
        CHECK_C(j_task_drive(s).as.ptr == f2.as.ptr);
        CHECK_C(j_task_state(s, f2) == JT_WAITING);
        j_root_restore(s, tmark);
        CHECK_C(j_task_cancel(s, f2) == JR_OK);
        CHECK_C(j_task_state(s, f2) == JT_CANCELLED);
        CHECK_C(rnf_task_raw(f2)->error == JR_ERR_CANCELLED);
        CHECK_C(rnf_task_raw(f2)->snap == NULL);
        CHECK_C(j_task_state(s, t3) == JT_READY);
        CHECK_C(j_task_drive(s).as.ptr == t3.as.ptr);
        CHECK_C(j_task_drive(s).as.ptr == t3.as.ptr);
        CHECK_C(j_task_state(s, t3) == JT_COMPLETED);
    }
    j_gc_set_stress(s, false);
    j_root_restore(s, 0);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-GC5: churn and destroy-time root unregistration ---- */

static void test_gc5_churn_and_destroy(void) {
    /* 5000 rounds of create/suspend/resume/terminal/cancel. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue yfn = rnf_yield_const_ret_fn(s, "gc5-y", j_value_float(7.0));
        JValue wfn = rnf_await_ret_fn(s, "gc5-w");
        size_t mark = j_root_mark(s);
        j_root_push(s, &yfn);
        j_root_push(s, &wfn);
        j_gc_collect(s);
        size_t base = j_gc_object_count(s);
        for (int i = 0; i < 5000; ++i) {
            int variant = i % 4;
            if (variant == 0) {
                JValue t = rnf_task_new(s, yfn, NULL, 0);
                CHECK_C(j_task_start(s, t) == JR_OK);
                CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
                CHECK_C(j_task_state(s, t) == JT_READY);
                CHECK_C(rnf_task_raw(t)->snap != NULL);
                CHECK_C(j_task_cancel(s, t) == JR_OK);
                CHECK_C(j_task_state(s, t) == JT_CANCELLED);
                CHECK_C(rnf_task_raw(t)->snap == NULL);
            } else if (variant == 1) {
                JValue t = rnf_task_new(s, yfn, NULL, 0);
                CHECK_C(j_task_start(s, t) == JR_OK);
                CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
                CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
                CHECK_C(j_task_state(s, t) == JT_COMPLETED);
                JValue r = rnf_sentinel();
                CHECK_C(j_task_result(s, t, &r) == JR_OK);
                CHECK_C(r.tag == JV_FLOAT && r.as.f == 7.0);
            } else if (variant == 2) {
                JValue t = rnf_task_new(s, yfn, NULL, 0);
                JValue w = rnf_task_new(s, wfn, &t, 1);
                CHECK_C(j_task_start(s, w) == JR_OK);
                CHECK_C(j_task_start(s, t) == JR_OK);
                CHECK_C(j_task_drive(s).as.ptr == w.as.ptr);
                CHECK_C(j_task_state(s, w) == JT_WAITING);
                CHECK_C(j_task_cancel(s, t) == JR_OK);
                CHECK_C(j_task_state(s, t) == JT_CANCELLED);
                CHECK_C(j_task_state(s, w) == JT_READY);
                CHECK_C(j_task_drive(s).as.ptr == w.as.ptr);
                CHECK_C(j_task_state(s, w) == JT_FAILED);
                CHECK_C(rnf_task_raw(w)->error == JR_ERR_CANCELLED);
            } else {
                JValue t = rnf_task_new(s, yfn, NULL, 0);
                JValue w = rnf_task_new(s, wfn, &t, 1);
                CHECK_C(j_task_start(s, w) == JR_OK);
                CHECK_C(j_task_drive(s).as.ptr == w.as.ptr);
                CHECK_C(j_task_state(s, w) == JT_WAITING);
                CHECK_C(j_task_state(s, t) == JT_READY);
                CHECK_C(j_task_cancel(s, w) == JR_OK);
                CHECK_C(j_task_state(s, w) == JT_CANCELLED);
                CHECK_C(rnf_task_raw(w)->snap == NULL);
                CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
                CHECK_C(j_task_state(s, t) == JT_READY);
                CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
                CHECK_C(j_task_state(s, t) == JT_COMPLETED);
            }
            if ((i % 13) == 0 || i == 4999) {
                j_gc_collect(s);
                CHECK_C(j_gc_object_count(s) == base);
            }
        }
        CHECK_C(j_gc_object_count(s) == base);
        /* Only the FIFO buffer root may remain, with no dangling bases. */
        size_t expect = (s->tasks.root != 0) ? 1u : 0u;
        CHECK_C(rnf_used_buffers(s) == expect);
        for (size_t i = 0; i < s->buffer_len; ++i) {
            if (s->buffers[i].used) {
                CHECK_C(s->buffers[i].base == &s->tasks.items);
            }
        }
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* Destroy path with live snapshots: parked tasks become unreachable and
     * the sweep must unregister their snapshot roots first. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue yfn = rnf_yield_const_ret_fn(s, "gc5-dy", j_value_float(3.0));
        size_t mark = j_root_mark(s);
        j_root_push(s, &yfn);
        j_gc_collect(s);
        size_t base = j_gc_object_count(s);
        JValue y1 = rnf_task_new(s, yfn, NULL, 0);
        JValue y2 = rnf_task_new(s, yfn, NULL, 0);
        CHECK_C(j_task_start(s, y1) == JR_OK);
        CHECK_C(j_task_start(s, y2) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == y1.as.ptr);
        CHECK_C(j_task_state(s, y1) == JT_READY);
        CHECK_C(j_task_drive(s).as.ptr == y2.as.ptr);
        CHECK_C(j_task_state(s, y2) == JT_READY);
        CHECK_C(rnf_task_raw(y1)->snap != NULL &&
                rnf_task_raw(y2)->snap != NULL);
        rnf_force_empty_ready_fifo(s);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == base);
        for (size_t i = 0; i < s->buffer_len; ++i) {
            if (s->buffers[i].used) {
                CHECK_C(s->buffers[i].base == &s->tasks.items);
            }
        }
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == base);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* Destroy path with waiters + snapshot: WAITING task and READY target
     * become unreachable together and sweep as a unit. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue yfn = rnf_yield_const_ret_fn(s, "gc5-dy2", j_value_float(3.0));
        JValue wfn = rnf_await_ret_fn(s, "gc5-dw2");
        size_t mark = j_root_mark(s);
        j_root_push(s, &yfn);
        j_root_push(s, &wfn);
        j_gc_collect(s);
        JValue t = rnf_task_new(s, yfn, NULL, 0);
        JValue w = rnf_task_new(s, wfn, &t, 1);
        j_root_push(s, &t);
        j_root_push(s, &w);
        CHECK_C(j_task_start(s, w) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK_C(j_task_state(s, w) == JT_WAITING);
        CHECK_C(j_task_state(s, t) == JT_READY);
        CHECK_C(rnf_task_raw(t)->waiter_len == 1);
        CHECK_C(rnf_task_raw(w)->snap != NULL);
        CHECK_C(rnf_used_buffers(s) == 6); /* queue + T.waiters + 4 snap roots (E-05) */
        rnf_force_empty_ready_fifo(s);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        /* Only the FIFO root may survive, and it is inactive now. */
        CHECK_C(rnf_used_buffers(s) == 1);
        CHECK_C(s->buffers[s->tasks.root - 1].base == &s->tasks.items);
        j_rt_free(s);
    }
    /* j_rt_free with parked yield snapshots still live. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue yfn = rnf_yield_const_ret_fn(s, "gc5-park", j_value_float(3.0));
        JValue y1 = rnf_task_new(s, yfn, NULL, 0);
        JValue y2 = rnf_task_new(s, yfn, NULL, 0);
        CHECK_C(j_task_start(s, y1) == JR_OK);
        CHECK_C(j_task_start(s, y2) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == y1.as.ptr);
        CHECK_C(j_task_drive(s).as.ptr == y2.as.ptr);
        CHECK_C(rnf_task_raw(y1)->snap != NULL &&
                rnf_task_raw(y2)->snap != NULL);
        j_rt_free(s); /* must free snapshot shells/buffers safely */
    }
    /* j_rt_free with a WAITING task, waiter list and snapshot live. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue yfn = rnf_yield_const_ret_fn(s, "gc5-park2", j_value_float(3.0));
        JValue wfn = rnf_await_ret_fn(s, "gc5-parkw");
        JValue t = rnf_task_new(s, yfn, NULL, 0);
        JValue w = rnf_task_new(s, wfn, &t, 1);
        CHECK_C(j_task_start(s, w) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK_C(j_task_state(s, w) == JT_WAITING);
        CHECK_C(rnf_task_raw(w)->snap != NULL &&
                rnf_task_raw(t)->waiter_len == 1);
        j_rt_free(s); /* must free waiter lists/roots and snapshot safely */
    }
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    (void)argc;
    (void)argv;
    test_gc1_snapshot_roots();
    test_gc2_wake_outcome_roots();
    test_gc3_wait_graph_cycles();
    test_gc4_stress_cycle();
    test_gc5_churn_and_destroy();
    return rnf_report("test_rnf_gc");
}
