/* Independent verification: RN-F snapshot/resume 鈥?frozen white-box layout
 * (RN-F-P-14), frame/local/operand/pending_ex/cursor fidelity with zero-copy
 * pointer transfer (P-15), finally and await-failure supersede across a
 * suspension (P-16), ret_pending/pending_ret across a yield (P-17),
 * independent parked snapshots plus host j_vm_run in between (P-18) and live
 * limits on resume (P-19).
 *
 * Contract: docs/RUNTIME_NATIVE_SUSPEND_CONTRACT.md sections 4/5/8.2. */
#include "rnf_check.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* ---- RN-F-P-14: frozen x64 layouts (contract 4.1/4.2/4.4/4.5) ---- */

_Static_assert(sizeof(JTaskSnapshot) == 152, "JTaskSnapshot size on x64");
_Static_assert(offsetof(JTaskSnapshot, stack) == 0 &&
                   offsetof(JTaskSnapshot, stack_len) == 8 &&
                   offsetof(JTaskSnapshot, stack_cap) == 16 &&
                   offsetof(JTaskSnapshot, frames) == 24 &&
                   offsetof(JTaskSnapshot, frame_len) == 32 &&
                   offsetof(JTaskSnapshot, frame_cap) == 40 &&
                   offsetof(JTaskSnapshot, pending_ex) == 48 &&
                   offsetof(JTaskSnapshot, pending_ret) == 56 &&
                   offsetof(JTaskSnapshot, scan_frame) == 64 &&
                   offsetof(JTaskSnapshot, scan_entry) == 72 &&
                   offsetof(JTaskSnapshot, scan_ip) == 80 &&
                   offsetof(JTaskSnapshot, stack_root) == 88 &&
                   offsetof(JTaskSnapshot, ex_root) == 96 &&
                   offsetof(JTaskSnapshot, ret_root) == 104,
               "JTaskSnapshot field offsets on x64");
_Static_assert(sizeof(JTask) == 200,
               "JTask size on x64 (async v1: RN-F 176 + kind/deadline/seq)");
_Static_assert(offsetof(JTask, fn) == 24 && offsetof(JTask, args) == 32 &&
                   offsetof(JTask, argc) == 40 &&
                   offsetof(JTask, state) == 48 &&
                   offsetof(JTask, result) == 56 &&
                   offsetof(JTask, exception) == 72 &&
                   offsetof(JTask, error) == 88,
               "JTask legacy eight-field offsets unchanged");
_Static_assert(offsetof(JTask, snap) == 96 &&
                   offsetof(JTask, wait_target) == 104 &&
                   offsetof(JTask, waiters) == 120 &&
                   offsetof(JTask, waiter_len) == 128 &&
                   offsetof(JTask, waiter_cap) == 136 &&
                   offsetof(JTask, waiter_root) == 144 &&
                   offsetof(JTask, resume_value) == 152 &&
                   offsetof(JTask, resume_error) == 168 &&
                   offsetof(JTask, resume_kind) == 172 &&
                   offsetof(JTask, kind) == 176 &&
                   offsetof(JTask, timer_deadline) == 184 &&
                   offsetof(JTask, timer_seq) == 192,
               "JTask nine appended RN-F offsets + async v1 tail on x64");
_Static_assert(sizeof(JVm) == 240, "JVm size on x64 (RN-F + Exceptions v1 E-05)");
_Static_assert(offsetof(JVm, scan_ip) == 184 && offsetof(JVm, owner) == 192,
               "JVm.owner appended at 192; legacy tail offsets unchanged");
_Static_assert(offsetof(JVm, stack_root) == 128 &&
                   offsetof(JVm, pending_ex) == 136 &&
                   offsetof(JVm, pending_ret) == 144 &&
                   offsetof(JVm, ex_root) == 152 &&
                   offsetof(JVm, ret_root) == 160 &&
                   offsetof(JVm, scan_frame) == 168 &&
                   offsetof(JVm, scan_entry) == 176,
               "JVm legacy appended-field offsets unchanged");
_Static_assert(sizeof(JVmFrame) == 24 && sizeof(JValue) == 16 &&
                   sizeof(JTaskQueue) == 32 &&
                   sizeof(JBytecodeFunction) == 152,
                "legacy sizes unchanged (JBytecodeFunction 112 -> 152 by the "
                "RN-I-A contract 1.3 append-only migration)");

#if defined(_M_X64) || defined(_M_AMD64) || defined(__x86_64__)
_Static_assert(sizeof(JTask) == 200 && sizeof(JVm) == 240,
               "x64-guarded sizes (JTask 176 -> 200 by async v1)");
#endif

/* ---- native observation callback: records the live VM buffers just
 * before a suspension (zero-copy white-box observation) ---- */

static JValue* g_obs_stack;
static JVmFrame* g_obs_frames;
static JValue* g_obs_ex;
static JValue* g_obs_ret;
static size_t g_obs_stack_len;
static size_t g_obs_frame_len;

static void obs_reset(void) {
    g_obs_stack = NULL;
    g_obs_frames = NULL;
    g_obs_ex = NULL;
    g_obs_ret = NULL;
    g_obs_stack_len = 0;
    g_obs_frame_len = 0;
}

static JResult native_snap_probe(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args;
    (void)argc;
    g_obs_stack = s->vm.stack;
    g_obs_frames = s->vm.frames;
    g_obs_ex = s->vm.pending_ex;
    g_obs_ret = s->vm.pending_ret;
    g_obs_stack_len = s->vm.stack_len;
    g_obs_frame_len = s->vm.frame_len;
    *out = j_value_null();
    return JR_OK;
}

/* Runtime handle channel for the finally-await body. */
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

/* ---- RN-F-P-14 run-time layout reads ---- */

static void test_p14_layout_runtime(void) {
    /* volatile keeps constant comparisons out of C4127's reach. */
    volatile size_t s_snap = sizeof(JTaskSnapshot);
    volatile size_t s_task = sizeof(JTask);
    volatile size_t s_vm = sizeof(JVm);
    volatile size_t s_frame = sizeof(JVmFrame);
    volatile size_t s_val = sizeof(JValue);
    volatile size_t s_queue = sizeof(JTaskQueue);
    volatile size_t s_bfn = sizeof(JBytecodeFunction);
    volatile size_t t_off[9] = {
        offsetof(JTask, snap),         offsetof(JTask, wait_target),
        offsetof(JTask, waiters),      offsetof(JTask, waiter_len),
        offsetof(JTask, waiter_cap),   offsetof(JTask, waiter_root),
        offsetof(JTask, resume_value), offsetof(JTask, resume_error),
        offsetof(JTask, resume_kind)};
    volatile size_t vm_owner_off = offsetof(JVm, owner);
    volatile size_t vm_scan_ip_off = offsetof(JVm, scan_ip);
    volatile size_t vm_stack_root_off = offsetof(JVm, stack_root);
    volatile int v_waiting = JT_WAITING;
    volatile int v_deadlock = JR_ERR_DEADLOCK;
    volatile int v_await = JO_AWAIT;
    volatile int v_yield = JO_YIELD;
    volatile int v_pending = JT_PENDING;
    volatile int v_ready = JT_READY;
    volatile int v_running = JT_RUNNING;
    volatile int v_completed = JT_COMPLETED;
    volatile int v_failed = JT_FAILED;
    volatile int v_cancelled = JT_CANCELLED;
    volatile int v_timed = JT_TIMED;
    volatile size_t t_kind_off = offsetof(JTask, kind);
    volatile size_t t_deadline_off = offsetof(JTask, timer_deadline);
    volatile size_t t_seq_off = offsetof(JTask, timer_seq);
    volatile int v_jtrk[4] = {JTRK_NONE, JTRK_RESULT, JTRK_THROW, JTRK_ERROR};
    volatile int v_uncaught = JR_ERR_UNCAUGHT;
    volatile int v_badstate = JR_ERR_BAD_STATE;
    volatile int v_task12 = JV_TASK;
    volatile int v_bfn14 = JV_BYTECODE_FN;
    volatile int v_throw_op = JO_THROW;
    volatile int v_endfin_op = JO_END_FINALLY;
    CHECK_C(s_snap == 152 && s_task == 200 && s_vm == 240);
    CHECK_C(v_timed == 7 && t_kind_off == 176 && t_deadline_off == 184 &&
            t_seq_off == 192);
    CHECK_C(s_frame == 24 && s_val == 16 && s_queue == 32 && s_bfn == 152);
    CHECK_C(t_off[0] == 96 && t_off[1] == 104 && t_off[2] == 120 &&
            t_off[3] == 128 && t_off[4] == 136 && t_off[5] == 144 &&
            t_off[6] == 152 && t_off[7] == 168 && t_off[8] == 172);
    CHECK_C(vm_owner_off == 192);
    CHECK_C(vm_scan_ip_off == 184);
    CHECK_C(vm_stack_root_off == 128);
    CHECK_C(v_waiting == 6 && v_deadlock == 14);
    CHECK_C(v_await == 0x17 && v_yield == 0x18);
    CHECK_C(v_pending == 0 && v_ready == 1 && v_running == 2 &&
            v_completed == 3 && v_failed == 4 && v_cancelled == 5);
    CHECK_C(v_jtrk[0] == 0 && v_jtrk[1] == 1 && v_jtrk[2] == 2 &&
            v_jtrk[3] == 3);
    CHECK_C(v_uncaught == 11 && v_badstate == 13);
    CHECK_C(v_task12 == 12 && v_bfn14 == 14);
    CHECK_C(v_throw_op == 0x15 && v_endfin_op == 0x16);
}

/* ---- RN-F-P-15: three-frame snapshot fidelity + zero-copy transfer ---- */

static void test_p15_snapshot_fidelity(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = rnf_class(s, "SnapP15", j_value_null());
    JValue e = rnf_throw(s, cls, "p15-pending", j_value_null());
    j_root_push(s, &e);

    /* F2: stores 5.0, throws E inside a FINALLY window; the handler runs
     * the probe, yields, then END_FINALLY resumes the walk. */
    JValue k2[3];
    k2[0] = j_value_float(5.0);
    k2[1] = e;
    k2[2] = rnf_native(s, "snap-probe", 0, native_snap_probe);
    uint32_t c2[11];
    c2[0] = rnf_u(JO_LOAD_CONST, 0);
    c2[1] = rnf_u(JO_STORE_LOCAL, 0);
    c2[2] = rnf_u(JO_LOAD_CONST, 1);
    c2[3] = rnf_u(JO_THROW, 0);
    c2[4] = rnf_u(JO_LOAD_CONST, 2);
    c2[5] = rnf_u(JO_CALL, 0);
    c2[6] = rnf_u(JO_POP, 0);
    c2[7] = rnf_u(JO_YIELD, 0);
    c2[8] = rnf_u(JO_END_FINALLY, 0);
    c2[9] = rnf_u(JO_LOAD_NULL, 0);
    c2[10] = rnf_u(JO_RET, 0);
    JValue f2 = rnf_fn(s, "p15-f2", 0, 1, k2, 3, c2, 11);
    JVmExEntry ex2[1];
    ex2[0] = rnf_ex(2, 4, 4, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, f2, ex2, 1);

    /* F1: local 7.5 plus one operand string below the callee frame. */
    JValue opx = rnf_strz(s, "op-x");
    JValue k1[3];
    k1[0] = j_value_float(7.5);
    k1[1] = opx;
    k1[2] = f2;
    uint32_t c1[6];
    c1[0] = rnf_u(JO_LOAD_CONST, 0);
    c1[1] = rnf_u(JO_STORE_LOCAL, 0);
    c1[2] = rnf_u(JO_LOAD_CONST, 1);
    c1[3] = rnf_u(JO_LOAD_CONST, 2);
    c1[4] = rnf_u(JO_CALL, 0);
    c1[5] = rnf_u(JO_RET, 0);
    JValue f1 = rnf_fn(s, "p15-f1", 0, 1, k1, 3, c1, 6);

    /* F0: local 9.25, calls F1, wildcard EXCEPT handler returns E. */
    JValue k0x[3];
    k0x[0] = j_value_float(9.25);
    k0x[1] = f1;
    k0x[2] = j_value_null(); /* wildcard class slot */
    uint32_t c0[7];
    c0[0] = rnf_u(JO_LOAD_CONST, 0);
    c0[1] = rnf_u(JO_STORE_LOCAL, 0);
    c0[2] = rnf_u(JO_LOAD_CONST, 1);
    c0[3] = rnf_u(JO_CALL, 0);
    c0[4] = rnf_u(JO_LOAD_NULL, 0);
    c0[5] = rnf_u(JO_RET, 0);
    c0[6] = rnf_u(JO_RET, 0);
    JValue f0 = rnf_fn(s, "p15-f0", 0, 1, k0x, 3, c0, 7);
    JVmExEntry ex0[1];
    ex0[0] = rnf_ex(2, 4, 6, JVX_EXCEPT, 2);
    j_vm_function_set_ex_table(s, f0, ex0, 1);
    j_root_push(s, &f0);
    j_root_push(s, &opx);

    JValue t = rnf_task_new(s, f0, NULL, 0);
    j_root_push(s, &t);
    obs_reset();
    CHECK_C(j_task_start(s, t) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_READY);

    JTask* tt = rnf_task_raw(t);
    CHECK_C(tt->snap != NULL);
    JTaskSnapshot* sn = tt->snap;
    /* Frame/stack topology. */
    CHECK_C(sn->frame_len == 3 && sn->stack_len == 7);
    CHECK_C(sn->frames[0].base == 0 && sn->frames[1].base == 2 &&
            sn->frames[2].base == 5);
    CHECK_C(sn->frames[0].ip == 4 && sn->frames[1].ip == 5 &&
            sn->frames[2].ip == 8);
    CHECK_C(!sn->frames[0].ret_pending && !sn->frames[1].ret_pending &&
            !sn->frames[2].ret_pending);
    /* Every value slot survived: fn slots, locals, operands. */
    CHECK_C(sn->stack[0].tag == JV_BYTECODE_FN &&
            sn->stack[0].as.ptr == f0.as.ptr);
    CHECK_C(sn->stack[1].tag == JV_FLOAT && sn->stack[1].as.f == 9.25);
    CHECK_C(sn->stack[2].tag == JV_BYTECODE_FN &&
            sn->stack[2].as.ptr == f1.as.ptr);
    CHECK_C(sn->stack[3].tag == JV_FLOAT && sn->stack[3].as.f == 7.5);
    CHECK_C(sn->stack[4].tag == JV_STRING &&
            sn->stack[4].as.ptr == opx.as.ptr);
    CHECK_C(sn->stack[5].tag == JV_BYTECODE_FN &&
            sn->stack[5].as.ptr == f2.as.ptr);
    CHECK_C(sn->stack[6].tag == JV_FLOAT && sn->stack[6].as.f == 5.0);
    /* In-flight exception dispatch state. */
    CHECK_C(sn->pending_ex[0].tag == JV_NULL &&
            sn->pending_ex[1].tag == JV_NULL);
    CHECK_C(sn->pending_ex[2].tag == JV_OBJECT &&
            sn->pending_ex[2].as.ptr == e.as.ptr);
    CHECK_C(sn->pending_ret[0].tag == JV_NULL &&
            sn->pending_ret[1].tag == JV_NULL &&
            sn->pending_ret[2].tag == JV_NULL);
    CHECK_C(sn->scan_frame == 2 && sn->scan_entry == 1 && sn->scan_ip == 3);
    /* Zero-copy pointer transfer: the snapshot owns the exact live buffers. */
    /* The probe observes the live stack with its own callee slot already
     * pushed (op_base 7 + the probe native = 8 slots in use). */
    CHECK_C(g_obs_frame_len == 3 && g_obs_stack_len == 8);
    CHECK_C(sn->stack == g_obs_stack);
    CHECK_C(sn->frames == g_obs_frames);
    CHECK_C(sn->pending_ex == g_obs_ex);
    CHECK_C(sn->pending_ret == g_obs_ret);
    CHECK_C(sn->stack_root != 0 && sn->ex_root != 0 && sn->ret_root != 0);
    /* s->vm was reset to its empty state. */
    CHECK_C(s->vm.stack == NULL && s->vm.frames == NULL &&
            s->vm.pending_ex == NULL && s->vm.pending_ret == NULL);
    CHECK_C(s->vm.stack_len == 0 && s->vm.stack_cap == 0 &&
            s->vm.frame_len == 0 && s->vm.frame_cap == 0);
    CHECK_C(s->vm.scan_frame == 0 && s->vm.scan_entry == 0 &&
            s->vm.scan_ip == 0);
    CHECK_C(!s->vm.running && s->vm.owner == NULL);
    CHECK_C(s->vm.stack_root == 0 && s->vm.ex_root == 0 &&
            s->vm.ret_root == 0);

    /* Resume: END_FINALLY resumes the walk, crosses F1, and F0 catches E. */
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    CHECK_C(tt->snap == NULL);
    JValue r = rnf_sentinel();
    CHECK_C(j_task_result(s, t, &r) == JR_OK);
    CHECK_C(r.tag == JV_OBJECT && r.as.ptr == e.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-16: finally across a suspension; await-failure supersede ---- */

/* arity 0, locals 0.  Table:
 *   e0 FINALLY [0,2) handler 3    (covers LC E1 + THROW)
 *   e1 EXCEPT  [0,8) handler 11   (covers the await at unit 6)
 * Body: LC E1; THROW; RET;
 *       FINALLY handler: get g_handles[0]; AWAIT; POP; END_FINALLY;
 *                        LOAD_NULL; RET;
 *       EXCEPT handler: RET (returns the exception operand). */
static JValue make_finally_await_fn(JState* s, const char* name, JValue e) {
    JValue k[5];
    k[0] = e;
    k[1] = rnf_native(s, "get-s", 1, native_get_handle);
    k[2] = j_value_float(0.0);
    k[3] = j_value_null();
    k[4] = j_value_null(); /* wildcard class slot */
    uint32_t code[12];
    code[0] = rnf_u(JO_LOAD_CONST, 0);
    code[1] = rnf_u(JO_THROW, 0);
    code[2] = rnf_u(JO_RET, 0);
    code[3] = rnf_u(JO_LOAD_CONST, 1);
    code[4] = rnf_u(JO_LOAD_CONST, 2);
    code[5] = rnf_u(JO_CALL, 1);
    code[6] = rnf_u(JO_AWAIT, 0);
    code[7] = rnf_u(JO_POP, 0);
    code[8] = rnf_u(JO_END_FINALLY, 0);
    code[9] = rnf_u(JO_LOAD_NULL, 0);
    code[10] = rnf_u(JO_RET, 0);
    code[11] = rnf_u(JO_RET, 0);
    JValue fn = rnf_fn(s, name, 0, 0, k, 5, code, 12);
    JVmExEntry tab[2];
    tab[0] = rnf_ex(0, 2, 3, JVX_FINALLY, 0);
    tab[1] = rnf_ex(0, 8, 11, JVX_EXCEPT, 4);
    j_vm_function_set_ex_table(s, fn, tab, 2);
    return fn;
}

static void test_p16_finally_suspend_supersede(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = rnf_class(s, "FinP16", j_value_null());
    JValue e1 = rnf_throw(s, cls, "p16-old", j_value_null());
    JValue e2 = rnf_throw(s, cls, "p16-new", j_value_null());
    j_root_push(s, &e1);
    j_root_push(s, &e2);
    JValue fn = make_finally_await_fn(s, "fin-await-p16", e1);
    j_root_push(s, &fn);

    /* (a) The pending E1 survives an await suspension inside the FINALLY
     * handler; the successful await wakes G, END_FINALLY resumes E1's walk
     * and the outer EXCEPT handler returns E1. */
    JValue bfn = rnf_const_ret_fn(s, "b-p16", j_value_float(55.25));
    JValue b = rnf_task_new(s, bfn, NULL, 0);
    j_root_push(s, &b);
    g_handles[0] = b;
    JValue g = rnf_task_new(s, fn, NULL, 0);
    j_root_push(s, &g);
    CHECK_C(j_task_start(s, g) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == g.as.ptr);
    CHECK_C(j_task_state(s, g) == JT_WAITING);
    JTask* gt = rnf_task_raw(g);
    CHECK_C(gt->snap != NULL);
    CHECK_C(gt->snap->pending_ex[0].tag == JV_OBJECT &&
            gt->snap->pending_ex[0].as.ptr == e1.as.ptr);
    CHECK_C(gt->snap->scan_frame == 0 && gt->snap->scan_entry == 1 &&
            gt->snap->scan_ip == 1);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK_C(j_task_state(s, b) == JT_COMPLETED);
    CHECK_C(j_task_state(s, g) == JT_READY);
    CHECK_C(gt->resume_kind == JTRK_RESULT);
    CHECK_C(gt->resume_value.tag == JV_FLOAT && gt->resume_value.as.f == 55.25);
    CHECK_C(j_task_drive(s).as.ptr == g.as.ptr);
    CHECK_C(j_task_state(s, g) == JT_COMPLETED);
    CHECK_C(gt->snap == NULL);
    JValue rg = rnf_sentinel();
    CHECK_C(j_task_result(s, g, &rg) == JR_OK);
    CHECK_C(rg.tag == JV_OBJECT && rg.as.ptr == e1.as.ptr);

    /* (b) An await FAILURE inside the FINALLY handler supersedes the
     * suspended E1: E2 is dispatched at the await unit and returned. */
    JValue badfn = rnf_throw_const_fn(s, "bad-p16", e2, false);
    JValue b2 = rnf_task_new(s, badfn, NULL, 0);
    j_root_push(s, &b2);
    g_handles[0] = b2;
    JValue g2 = rnf_task_new(s, fn, NULL, 0);
    j_root_push(s, &g2);
    CHECK_C(j_task_start(s, g2) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == g2.as.ptr);
    CHECK_C(j_task_state(s, g2) == JT_WAITING);
    JTask* g2t = rnf_task_raw(g2);
    CHECK_C(g2t->snap != NULL);
    CHECK_C(g2t->snap->pending_ex[0].as.ptr == e1.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == b2.as.ptr);
    CHECK_C(j_task_state(s, b2) == JT_FAILED);
    CHECK_C(j_task_state(s, g2) == JT_READY);
    CHECK_C(g2t->resume_kind == JTRK_THROW);
    CHECK_C(g2t->resume_value.as.ptr == e2.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == g2.as.ptr);
    CHECK_C(j_task_state(s, g2) == JT_COMPLETED);
    CHECK_C(g2t->snap == NULL);
    JValue r2 = rnf_sentinel();
    CHECK_C(j_task_result(s, g2, &r2) == JR_OK);
    CHECK_C(r2.as.ptr == e2.as.ptr);
    CHECK_C(r2.as.ptr != e1.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-17: ret_pending + pending_ret across a yield ---- */

static void test_p17_return_pending(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* F2: RET inside a FINALLY window suspends the return; the handler
     * yields and END_FINALLY completes the return scan. */
    JValue k2[2];
    k2[0] = j_value_float(3.5);
    k2[1] = j_value_float(88.5);
    uint32_t c2[10];
    c2[0] = rnf_u(JO_LOAD_CONST, 0);
    c2[1] = rnf_u(JO_STORE_LOCAL, 0);
    c2[2] = rnf_u(JO_LOAD_CONST, 1);
    c2[3] = rnf_u(JO_RET, 0);
    c2[4] = rnf_u(JO_LOAD_NULL, 0);
    c2[5] = rnf_u(JO_RET, 0);
    c2[6] = rnf_u(JO_YIELD, 0);
    c2[7] = rnf_u(JO_END_FINALLY, 0);
    c2[8] = rnf_u(JO_LOAD_NULL, 0);
    c2[9] = rnf_u(JO_RET, 0);
    JValue f2 = rnf_fn(s, "p17-f2", 0, 1, k2, 2, c2, 10);
    JVmExEntry ex2[1];
    ex2[0] = rnf_ex(2, 4, 6, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, f2, ex2, 1);

    JValue opr = rnf_strz(s, "op-r");
    JValue k1[3];
    k1[0] = j_value_float(6.5);
    k1[1] = opr;
    k1[2] = f2;
    uint32_t c1[6];
    c1[0] = rnf_u(JO_LOAD_CONST, 0);
    c1[1] = rnf_u(JO_STORE_LOCAL, 0);
    c1[2] = rnf_u(JO_LOAD_CONST, 1);
    c1[3] = rnf_u(JO_LOAD_CONST, 2);
    c1[4] = rnf_u(JO_CALL, 0);
    c1[5] = rnf_u(JO_RET, 0);
    JValue f1 = rnf_fn(s, "p17-f1", 0, 1, k1, 3, c1, 6);

    JValue k0[2];
    k0[0] = j_value_float(8.75);
    k0[1] = f1;
    uint32_t c0[5];
    c0[0] = rnf_u(JO_LOAD_CONST, 0);
    c0[1] = rnf_u(JO_STORE_LOCAL, 0);
    c0[2] = rnf_u(JO_LOAD_CONST, 1);
    c0[3] = rnf_u(JO_CALL, 0);
    c0[4] = rnf_u(JO_RET, 0);
    JValue f0 = rnf_fn(s, "p17-f0", 0, 1, k0, 2, c0, 5);
    j_root_push(s, &f0);
    j_root_push(s, &opr);

    JValue t = rnf_task_new(s, f0, NULL, 0);
    j_root_push(s, &t);
    CHECK_C(j_task_start(s, t) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_READY);
    JTask* tt = rnf_task_raw(t);
    CHECK_C(tt->snap != NULL);
    JTaskSnapshot* sn = tt->snap;
    CHECK_C(sn->frame_len == 3 && sn->stack_len == 7);
    CHECK_C(sn->frames[0].base == 0 && sn->frames[1].base == 2 &&
            sn->frames[2].base == 5);
    CHECK_C(sn->frames[0].ip == 4 && sn->frames[1].ip == 5 &&
            sn->frames[2].ip == 7);
    CHECK_C(sn->frames[2].ret_pending);
    CHECK_C(!sn->frames[0].ret_pending && !sn->frames[1].ret_pending);
    CHECK_C(sn->pending_ret[2].tag == JV_FLOAT &&
            sn->pending_ret[2].as.f == 88.5);
    CHECK_C(sn->pending_ret[0].tag == JV_NULL &&
            sn->pending_ret[1].tag == JV_NULL);
    CHECK_C(sn->pending_ex[0].tag == JV_NULL &&
            sn->pending_ex[1].tag == JV_NULL &&
            sn->pending_ex[2].tag == JV_NULL);
    CHECK_C(sn->scan_frame == 2 && sn->scan_entry == 1 && sn->scan_ip == 3);
    CHECK_C(sn->stack[1].as.f == 8.75 && sn->stack[3].as.f == 6.5);
    CHECK_C(sn->stack[4].tag == JV_STRING &&
            sn->stack[4].as.ptr == opr.as.ptr);
    CHECK_C(sn->stack[6].as.f == 3.5);

    /* Resume: END_FINALLY delivers the saved 88.5 through F1 and F0. */
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    CHECK_C(tt->snap == NULL);
    JValue r = rnf_sentinel();
    CHECK_C(j_task_result(s, t, &r) == JR_OK);
    CHECK_C(r.tag == JV_FLOAT && r.as.f == 88.5);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-18: independent snapshots; host j_vm_run in between ---- */

static JValue make_local_yield_fn(JState* s, const char* name, double a,
                                  double b) {
    JValue k[2];
    k[0] = j_value_float(a);
    k[1] = j_value_float(b);
    uint32_t code[7];
    code[0] = rnf_u(JO_LOAD_CONST, 0);
    code[1] = rnf_u(JO_STORE_LOCAL, 0);
    code[2] = rnf_u(JO_YIELD, 0);
    code[3] = rnf_u(JO_LOAD_LOCAL, 0);
    code[4] = rnf_u(JO_LOAD_CONST, 1);
    code[5] = rnf_u(JO_ADD, 0);
    code[6] = rnf_u(JO_RET, 0);
    return rnf_fn(s, name, 0, 1, k, 2, code, 7);
}

static void test_p18_independent_snapshots(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue f1 = make_local_yield_fn(s, "park-p18a", 10.0, 0.25);
    JValue f2 = make_local_yield_fn(s, "park-p18b", 20.0, 2.5);
    j_root_push(s, &f1);
    j_root_push(s, &f2);
    JValue t1 = rnf_task_new(s, f1, NULL, 0);
    JValue t2 = rnf_task_new(s, f2, NULL, 0);
    j_root_push(s, &t1);
    j_root_push(s, &t2);
    CHECK_C(j_task_start(s, t1) == JR_OK);
    CHECK_C(j_task_start(s, t2) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == t1.as.ptr);
    CHECK_C(j_task_state(s, t1) == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == t2.as.ptr);
    CHECK_C(j_task_state(s, t2) == JT_READY);
    JTask* a = rnf_task_raw(t1);
    JTask* b = rnf_task_raw(t2);
    CHECK_C(a->snap != NULL && b->snap != NULL);
    CHECK_C(a->snap != b->snap);
    CHECK_C(a->snap->stack != b->snap->stack);
    CHECK_C(a->snap->frames != b->snap->frames);
    CHECK_C(a->snap->stack[1].tag == JV_FLOAT &&
            a->snap->stack[1].as.f == 10.0);
    CHECK_C(b->snap->stack[1].tag == JV_FLOAT &&
            b->snap->stack[1].as.f == 20.0);
    JValue* saved_a = a->snap->stack;
    JValue* saved_b = b->snap->stack;
    CHECK_C(s->tasks.len == 2);

    /* Host direct run between slices: parked snapshots are untouched. */
    JValue direct = rnf_const_ret_fn(s, "direct-p18", j_value_float(100.5));
    JValue dout = rnf_sentinel();
    CHECK_C(j_vm_run(s, direct, NULL, 0, &dout) == JR_OK);
    CHECK_C(dout.tag == JV_FLOAT && dout.as.f == 100.5);
    CHECK_C(j_task_state(s, t1) == JT_READY &&
            j_task_state(s, t2) == JT_READY);
    CHECK_C(a->snap != NULL && a->snap->stack == saved_a);
    CHECK_C(b->snap != NULL && b->snap->stack == saved_b);
    CHECK_C(a->snap->stack[1].as.f == 10.0 &&
            b->snap->stack[1].as.f == 20.0);
    CHECK_C(s->tasks.len == 2);

    CHECK_C(j_task_drive(s).as.ptr == t1.as.ptr);
    CHECK_C(j_task_state(s, t1) == JT_COMPLETED);
    JValue r = rnf_sentinel();
    CHECK_C(j_task_result(s, t1, &r) == JR_OK);
    CHECK_C(r.tag == JV_FLOAT && r.as.f == 10.25);
    CHECK_C(j_task_drive(s).as.ptr == t2.as.ptr);
    CHECK_C(j_task_state(s, t2) == JT_COMPLETED);
    CHECK_C(j_task_result(s, t2, &r) == JR_OK);
    CHECK_C(r.tag == JV_FLOAT && r.as.f == 22.5);

    /* A WAITING task and a READY parked task coexist across a host run. */
    JValue tfn = rnf_yield_const_ret_fn(s, "tgt-p18", j_value_float(6.5));
    JValue wfn = rnf_await_ret_fn(s, "wait-p18");
    JValue target = rnf_task_new(s, tfn, NULL, 0);
    JValue waiter = rnf_task_new(s, wfn, &target, 1);
    j_root_push(s, &target);
    j_root_push(s, &waiter);
    CHECK_C(j_task_start(s, waiter) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == waiter.as.ptr);
    CHECK_C(j_task_state(s, waiter) == JT_WAITING);
    CHECK_C(j_task_state(s, target) == JT_READY);
    dout = rnf_sentinel();
    CHECK_C(j_vm_run(s, direct, NULL, 0, &dout) == JR_OK);
    CHECK_C(dout.as.f == 100.5);
    CHECK_C(j_task_state(s, waiter) == JT_WAITING);
    CHECK_C(j_task_state(s, target) == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == target.as.ptr);
    CHECK_C(j_task_state(s, target) == JT_READY); /* yielded */
    CHECK_C(j_task_drive(s).as.ptr == target.as.ptr);
    CHECK_C(j_task_state(s, target) == JT_COMPLETED);
    CHECK_C(j_task_state(s, waiter) == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == waiter.as.ptr);
    CHECK_C(j_task_state(s, waiter) == JT_COMPLETED);
    CHECK_C(j_task_result(s, waiter, &r) == JR_OK);
    CHECK_C(r.tag == JV_FLOAT && r.as.f == 6.5);
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-19: limits are live on resume (steps/depth/slots) ---- */

static void test_p19_resume_live_limits(void) {
    /* (a) depth: resume succeeds (the probe is a native CALL, which builds
     * no frame); the next BYTECODE call fails with VM_STACK_OVERFLOW. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue probe = rnf_native(s, "probe-d", 0, native_step_probe);
        JValue bfn = rnf_const_ret_fn(s, "b-p19a", j_value_float(5.0));
        JValue b = rnf_task_new(s, bfn, NULL, 0);
        JValue gfn = rnf_const_ret_fn(s, "g-p19a", j_value_float(1.0));
        JValue kf1[2];
        kf1[0] = b;
        kf1[1] = probe;
        uint32_t cf1[7];
        cf1[0] = rnf_u(JO_LOAD_CONST, 0);
        cf1[1] = rnf_u(JO_AWAIT, 0);
        cf1[2] = rnf_u(JO_LOAD_CONST, 1);
        cf1[3] = rnf_u(JO_CALL, 0);
        cf1[4] = rnf_u(JO_POP, 0);
        cf1[5] = rnf_u(JO_LOAD_NULL, 0);
        cf1[6] = rnf_u(JO_RET, 0);
        JValue f1 = rnf_fn(s, "p19a-f1", 0, 0, kf1, 2, cf1, 7);
        JValue k0[2];
        k0[0] = f1;
        k0[1] = gfn;
        uint32_t c0[6];
        c0[0] = rnf_u(JO_LOAD_CONST, 0);
        c0[1] = rnf_u(JO_CALL, 0);
        c0[2] = rnf_u(JO_POP, 0);
        c0[3] = rnf_u(JO_LOAD_CONST, 1);
        c0[4] = rnf_u(JO_CALL, 0);
        c0[5] = rnf_u(JO_RET, 0);
        JValue f0 = rnf_fn(s, "p19a-f0", 0, 0, k0, 2, c0, 6);
        j_root_push(s, &f0);
        JValue ta = rnf_task_new(s, f0, NULL, 0);
        j_root_push(s, &ta);
        CHECK_C(j_task_start(s, ta) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == ta.as.ptr);
        CHECK_C(j_task_state(s, ta) == JT_WAITING);
        CHECK_C(rnf_task_raw(ta)->snap != NULL &&
                rnf_task_raw(ta)->snap->frame_len == 2);
        CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
        CHECK_C(j_task_state(s, ta) == JT_READY);
        j_vm_set_limits(s, 0, 1, 0);
        g_probe_hits = 0;
        CHECK_C(j_task_drive(s).as.ptr == ta.as.ptr);
        CHECK_C(g_probe_hits == 1); /* resume + delivery + probe all ran */
        CHECK_C(j_task_state(s, ta) == JT_FAILED);
        CHECK_C(rnf_task_raw(ta)->error == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(rnf_task_raw(ta)->snap == NULL);
        rnf_check_error(s, JR_ERR_VM_STACK_OVERFLOW, f0, 4, 0);
        j_vm_set_limits(s, 0, 0, 0);
        j_rt_free(s);
    }

    /* (a2) positive control: the same shape under default depth completes. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue bfn = rnf_const_ret_fn(s, "b-p19c", j_value_float(5.0));
        JValue b = rnf_task_new(s, bfn, NULL, 0);
        JValue gfn = rnf_const_ret_fn(s, "g-p19c", j_value_float(1.0));
        uint32_t cf1[7];
        cf1[0] = rnf_u(JO_LOAD_CONST, 0);
        cf1[1] = rnf_u(JO_AWAIT, 0);
        cf1[2] = rnf_u(JO_LOAD_CONST, 1);
        cf1[3] = rnf_u(JO_CALL, 0);
        cf1[4] = rnf_u(JO_POP, 0);
        cf1[5] = rnf_u(JO_LOAD_NULL, 0);
        cf1[6] = rnf_u(JO_RET, 0);
        JValue kf1[2];
        kf1[0] = b;
        kf1[1] = rnf_native(s, "probe-d2", 0, native_step_probe);
        JValue f1 = rnf_fn(s, "p19c-f1", 0, 0, kf1, 2, cf1, 7);
        JValue k0[2];
        k0[0] = f1;
        k0[1] = gfn;
        uint32_t c0[6];
        c0[0] = rnf_u(JO_LOAD_CONST, 0);
        c0[1] = rnf_u(JO_CALL, 0);
        c0[2] = rnf_u(JO_POP, 0);
        c0[3] = rnf_u(JO_LOAD_CONST, 1);
        c0[4] = rnf_u(JO_CALL, 0);
        c0[5] = rnf_u(JO_RET, 0);
        JValue f0 = rnf_fn(s, "p19c-f0", 0, 0, k0, 2, c0, 6);
        j_root_push(s, &f0);
        JValue ta = rnf_task_new(s, f0, NULL, 0);
        j_root_push(s, &ta);
        CHECK_C(j_task_start(s, ta) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == ta.as.ptr);
        CHECK_C(j_task_state(s, ta) == JT_WAITING);
        CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
        CHECK_C(j_task_state(s, ta) == JT_READY);
        g_probe_hits = 0;
        CHECK_C(j_task_drive(s).as.ptr == ta.as.ptr);
        CHECK_C(g_probe_hits == 1);
        CHECK_C(j_task_state(s, ta) == JT_COMPLETED);
        JValue r = rnf_sentinel();
        CHECK_C(j_task_result(s, ta, &r) == JR_OK);
        CHECK_C(r.tag == JV_FLOAT && r.as.f == 1.0);
        j_rt_free(s);
    }

    /* (b) slots: a quiet resume (no push) succeeds while a resumed task
     * whose next instruction pushes fails with VM_STACK_OVERFLOW. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue ks[3];
        ks[0] = j_value_float(1.0);
        ks[1] = j_value_float(2.0);
        ks[2] = j_value_float(3.0);
        uint32_t ca[8];
        ca[0] = rnf_u(JO_LOAD_CONST, 0);
        ca[1] = rnf_u(JO_STORE_LOCAL, 0);
        ca[2] = rnf_u(JO_LOAD_CONST, 1);
        ca[3] = rnf_u(JO_STORE_LOCAL, 1);
        ca[4] = rnf_u(JO_LOAD_CONST, 2);
        ca[5] = rnf_u(JO_YIELD, 0);
        ca[6] = rnf_u(JO_RET, 0);
        ca[7] = rnf_u(JO_NOP, 0);
        JValue fa = rnf_fn(s, "p19b-quiet", 0, 2, ks, 3, ca, 7);
        uint32_t cb[8];
        cb[0] = rnf_u(JO_LOAD_CONST, 0);
        cb[1] = rnf_u(JO_STORE_LOCAL, 0);
        cb[2] = rnf_u(JO_LOAD_CONST, 1);
        cb[3] = rnf_u(JO_STORE_LOCAL, 1);
        cb[4] = rnf_u(JO_LOAD_CONST, 2);
        cb[5] = rnf_u(JO_YIELD, 0);
        cb[6] = rnf_u(JO_LOAD_NULL, 0);
        cb[7] = rnf_u(JO_RET, 0);
        JValue fb = rnf_fn(s, "p19b-push", 0, 2, ks, 3, cb, 8);
        uint32_t lines[8] = {21, 22, 23, 24, 25, 26, 27, 28};
        j_vm_function_set_line_table(s, fb, lines);
        j_root_push(s, &fa);
        j_root_push(s, &fb);
        JValue qa = rnf_task_new(s, fa, NULL, 0);
        JValue qb = rnf_task_new(s, fb, NULL, 0);
        j_root_push(s, &qa);
        j_root_push(s, &qb);
        CHECK_C(j_task_start(s, qa) == JR_OK);
        CHECK_C(j_task_start(s, qb) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == qa.as.ptr);
        CHECK_C(j_task_state(s, qa) == JT_READY);
        CHECK_C(rnf_task_raw(qa)->snap != NULL &&
                rnf_task_raw(qa)->snap->stack_len == 4);
        CHECK_C(j_task_drive(s).as.ptr == qb.as.ptr);
        CHECK_C(j_task_state(s, qb) == JT_READY);
        CHECK_C(rnf_task_raw(qb)->snap != NULL &&
                rnf_task_raw(qb)->snap->stack_len == 4);
        j_vm_set_limits(s, 0, 0, 2); /* below the suspended length 4 */
        CHECK_C(j_task_drive(s).as.ptr == qa.as.ptr);
        CHECK_C(j_task_state(s, qa) == JT_COMPLETED); /* resume did not fail */
        JValue rq = rnf_sentinel();
        CHECK_C(j_task_result(s, qa, &rq) == JR_OK);
        CHECK_C(rq.tag == JV_FLOAT && rq.as.f == 3.0);
        CHECK_C(j_task_drive(s).as.ptr == qb.as.ptr);
        CHECK_C(j_task_state(s, qb) == JT_FAILED);
        CHECK_C(rnf_task_raw(qb)->error == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(rnf_task_raw(qb)->snap == NULL);
        rnf_check_error(s, JR_ERR_VM_STACK_OVERFLOW, fb, 6, 27);
        j_vm_set_limits(s, 0, 0, 0);
        j_rt_free(s);
    }

    /* (c) steps: the resume slice restarts from the full budget, so a
     * narrowed budget kills the resumed slice at its next instruction. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        uint32_t pc[3] = {rnf_u(JO_YIELD, 0), rnf_u(JO_NOP, 0),
                          rnf_u(JO_RET, 0)};
        JValue pfn = rnf_fn(s, "p19c-steps", 0, 0, NULL, 0, pc, 3);
        uint32_t lines[3] = {31, 32, 33};
        j_vm_function_set_line_table(s, pfn, lines);
        j_root_push(s, &pfn);
        JValue t = rnf_task_new(s, pfn, NULL, 0);
        j_root_push(s, &t);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_READY);
        CHECK_C(rnf_task_raw(t)->snap != NULL);
        j_vm_set_limits(s, 1, 0, 0);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        CHECK_C(rnf_task_raw(t)->error == JR_ERR_STEP_LIMIT);
        CHECK_C(rnf_task_raw(t)->snap == NULL);
        rnf_check_error(s, JR_ERR_STEP_LIMIT, pfn, 2, 33);
        j_vm_set_limits(s, 0, 0, 0);
        j_rt_free(s);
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
    test_p14_layout_runtime();
    test_p15_snapshot_fidelity();
    test_p16_finally_suspend_supersede();
    test_p17_return_pending();
    test_p18_independent_snapshots();
    test_p19_resume_live_limits();
    return rnf_report("test_rnf_snapshot");
}
