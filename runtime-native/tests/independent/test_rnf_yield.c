/* Independent verification: RN-F JO_YIELD semantics 鈥?re-enqueue at the
 * FIFO tail, deterministic interleaving, the void convention with operand
 * fidelity across the suspension, and repeated yields with per-slice full
 * budgets.
 *
 * Contract: docs/RUNTIME_NATIVE_SUSPEND_CONTRACT.md sections 2.2/5/7 and
 * matrix rows RN-F-P-10..13. */
#include "rnf_check.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static char g_ylog[64];
static size_t g_ylog_len;

static void ylog_reset(void) {
    g_ylog_len = 0;
    g_ylog[0] = '\0';
}

static JResult native_ylog(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)argc;
    CHECK(args[0].tag == JV_STRING);
    const char* data = j_string_data(s, args[0]);
    if (g_ylog_len + 1 < sizeof g_ylog) g_ylog[g_ylog_len++] = data[0];
    g_ylog[g_ylog_len] = '\0';
    *out = args[0];
    return JR_OK;
}

/* arity 0, locals 0: log one char per script character, yielding between
 * chars, then return final_value. */
static JValue make_ylog_script_fn(JState* s, const char* name,
                                  const char* script, double final_value) {
    size_t n = strlen(script);
    CHECK(n + 2 <= 30);
    JValue k[32];
    k[0] = rnf_native(s, "log-y", 1, native_ylog);
    for (size_t i = 0; i < n; ++i) {
        char buf[2];
        buf[0] = script[i];
        buf[1] = '\0';
        k[1 + i] = rnf_strz(s, buf);
    }
    k[1 + n] = j_value_float(final_value);
    uint32_t code[30 * 5 + 4];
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

/* ---- RN-F-P-10: basic yield/resume; READY re-enters at the FIFO tail ---- */

static void test_p10_basic_yield_tail(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue yfn = make_ylog_script_fn(s, "yielder-p10", "yY", 33.0);
    JValue pfn = rnf_const_ret_fn(s, "plain-p10", j_value_float(7.0));
    j_root_push(s, &yfn);
    j_root_push(s, &pfn);
    JValue y = rnf_task_new(s, yfn, NULL, 0);
    JValue p = rnf_task_new(s, pfn, NULL, 0);
    j_root_push(s, &y);
    j_root_push(s, &p);
    JTask* yt = rnf_task_raw(y);

    CHECK_C(j_task_start(s, y) == JR_OK);
    CHECK_C(j_task_start(s, p) == JR_OK);
    CHECK_C(s->tasks.len == 2);
    CHECK_C(s->tasks.items[0].as.ptr == y.as.ptr &&
            s->tasks.items[1].as.ptr == p.as.ptr);

    /* Y's first slice logs and yields; Y re-enters at the TAIL behind P. */
    ylog_reset();
    CHECK_C(j_task_drive(s).as.ptr == y.as.ptr);
    CHECK_C(g_ylog_len == 1 && g_ylog[0] == 'y');
    CHECK_C(j_task_state(s, y) == JT_READY);
    CHECK_C(s->tasks.len == 2);
    CHECK_C(s->tasks.items[0].as.ptr == p.as.ptr &&
            s->tasks.items[1].as.ptr == y.as.ptr);
    /* READY 鉄?in FIFO (RN-E 2.4.3 preserved); snapshot held. */
    CHECK_C(yt->state == JT_READY);
    CHECK_C(yt->snap != NULL && yt->snap->frame_len == 1);
    CHECK_C(yt->snap->frames[0].ip == 5); /* unit after YIELD */
    CHECK_C(yt->resume_kind == JTRK_NONE);
    CHECK_C(yt->wait_target.tag == JV_NULL);
    CHECK_C(yt->result.tag == JV_NULL && yt->exception.tag == JV_NULL &&
            yt->error == JR_OK);

    /* P completes; then Y resumes from its saved ip and finishes. */
    CHECK_C(j_task_drive(s).as.ptr == p.as.ptr);
    CHECK_C(j_task_state(s, p) == JT_COMPLETED);
    CHECK_C(s->tasks.len == 1 &&
            s->tasks.items[0].as.ptr == y.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == y.as.ptr);
    CHECK_C(g_ylog_len == 2 && g_ylog[1] == 'Y');
    CHECK_C(j_task_state(s, y) == JT_COMPLETED);
    CHECK_C(yt->snap == NULL);
    JValue r = rnf_sentinel();
    CHECK_C(j_task_result(s, y, &r) == JR_OK);
    CHECK_C(r.tag == JV_FLOAT && r.as.f == 33.0);
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-F-P-11: interleaving is fully FIFO-determined, on any JState ---- */

static void run_interleave(const char* out, size_t cap) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    ylog_reset();
    JValue f1 = make_ylog_script_fn(s, "il-m", "Ma", 1.0);
    JValue f2 = make_ylog_script_fn(s, "il-n", "Nb", 2.0);
    JValue f3 = make_ylog_script_fn(s, "il-o", "Oc", 3.0);
    JValue m = rnf_task_new(s, f1, NULL, 0);
    JValue n = rnf_task_new(s, f2, NULL, 0);
    JValue o = rnf_task_new(s, f3, NULL, 0);
    CHECK(j_task_start(s, m) == JR_OK);
    CHECK(j_task_start(s, n) == JR_OK);
    CHECK(j_task_start(s, o) == JR_OK);
    int guard = 0;
    while (j_task_drive(s).tag != JV_NULL) {
        CHECK(++guard < 100);
    }
    CHECK(j_task_state(s, m) == JT_COMPLETED);
    CHECK(j_task_state(s, n) == JT_COMPLETED);
    CHECK(j_task_state(s, o) == JT_COMPLETED);
    CHECK(g_ylog_len == 6);
    CHECK(strcmp(out, g_ylog) == 0);
    CHECK(cap > 0);
    j_rt_free(s);
}

static void test_p11_interleaving(void) {
    /* Expected order: heads M,N,O in FIFO order, then tails M,N,O. */
    run_interleave("MNOabc", 7);
    run_interleave("MNOabc", 7);
    printf("(interleave order verified on two runtimes)\n");
}

/* ---- RN-F-P-12: void convention, stack fidelity, 1-step cost ---- */

static void test_p12_yield_stack_fidelity(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue k[3];
    k[0] = j_value_float(1.5);
    k[1] = j_value_float(2.5);
    k[2] = j_value_float(3.5);
    uint32_t code[8] = {rnf_u(JO_LOAD_CONST, 0), rnf_u(JO_LOAD_CONST, 1),
                        rnf_u(JO_LOAD_CONST, 2), rnf_u(JO_YIELD, 0),
                        rnf_u(JO_ADD, 0),        rnf_u(JO_ADD, 0),
                        rnf_u(JO_RET, 0),        rnf_u(JO_NOP, 0)};
    JValue fn = rnf_fn(s, "stack-y-p12", 0, 0, k, 3, code, 7);
    JValue t = rnf_task_new(s, fn, NULL, 0);
    CHECK_C(j_task_start(s, t) == JR_OK);
    j_vm_set_limits(s, 4, 0, 0); /* exactly 3 loads + YIELD */
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_READY);
    JTask* tt = rnf_task_raw(t);
    CHECK_C(tt->snap != NULL);
    /* Nothing pushed, nothing popped: all three operands survive. */
    CHECK_C(tt->snap->stack_len == 4); /* fn slot + 3 operands */
    CHECK_C(tt->snap->stack != NULL);
    CHECK_C(tt->snap->stack[1].tag == JV_FLOAT &&
            tt->snap->stack[1].as.f == 1.5);
    CHECK_C(tt->snap->stack[2].tag == JV_FLOAT &&
            tt->snap->stack[2].as.f == 2.5);
    CHECK_C(tt->snap->stack[3].tag == JV_FLOAT &&
            tt->snap->stack[3].as.f == 3.5);
    CHECK_C(tt->snap->frames[0].ip == 4);
    /* The live VM was reset to empty by the transfer. */
    CHECK_C(s->vm.stack == NULL && s->vm.frames == NULL);
    CHECK_C(s->vm.stack_len == 0 && s->vm.frame_len == 0);

    /* Resume slice gets its own full budget and reproduces 1.5+2.5+3.5. */
    j_vm_set_limits(s, 4, 0, 0);
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    JValue r = rnf_sentinel();
    CHECK_C(j_task_result(s, t, &r) == JR_OK);
    CHECK_C(r.tag == JV_FLOAT && r.as.f == 7.5);
    j_vm_set_limits(s, 0, 0, 0);

    /* YIELD costs exactly one step: [NOP, YIELD] fails with budget 1. */
    {
        JState* s1 = j_rt_new();
        CHECK(s1 != NULL);
        uint32_t yc[2] = {rnf_u(JO_NOP, 0), rnf_u(JO_YIELD, 0)};
        JValue yfn = rnf_fn(s1, "y-step1", 0, 0, NULL, 0, yc, 2);
        JValue y1 = rnf_task_new(s1, yfn, NULL, 0);
        j_vm_set_limits(s1, 1, 0, 0);
        CHECK_C(j_task_start(s1, y1) == JR_OK);
        CHECK_C(j_task_drive(s1).as.ptr == y1.as.ptr);
        CHECK_C(j_task_state(s1, y1) == JT_FAILED);
        CHECK_C(rnf_task_raw(y1)->error == JR_ERR_STEP_LIMIT);
        CHECK_C(rnf_task_raw(y1)->snap == NULL);
        j_rt_free(s1);
    }
    /* ... and fits budget 2 exactly, suspending with no stack change. */
    {
        JState* s2 = j_rt_new();
        CHECK(s2 != NULL);
        uint32_t yc[2] = {rnf_u(JO_NOP, 0), rnf_u(JO_YIELD, 0)};
        JValue yfn = rnf_fn(s2, "y-step2", 0, 0, NULL, 0, yc, 2);
        JValue y2 = rnf_task_new(s2, yfn, NULL, 0);
        j_vm_set_limits(s2, 2, 0, 0);
        CHECK_C(j_task_start(s2, y2) == JR_OK);
        CHECK_C(j_task_drive(s2).as.ptr == y2.as.ptr);
        CHECK_C(j_task_state(s2, y2) == JT_READY);
        CHECK_C(rnf_task_raw(y2)->snap != NULL &&
                rnf_task_raw(y2)->snap->stack_len == 1);
        CHECK_C(rnf_task_raw(y2)->snap->stack[0].tag == JV_BYTECODE_FN);
        j_vm_set_limits(s2, 0, 0, 0);
        CHECK_C(j_task_drive(s2).as.ptr == y2.as.ptr);
        CHECK_C(j_task_state(s2, y2) == JT_COMPLETED);
        JValue r2 = rnf_sentinel();
        CHECK_C(j_task_result(s2, y2, &r2) == JR_OK);
        CHECK_C(r2.tag == JV_NULL);
        j_rt_free(s2);
    }
    /* Yield with an empty operand area suspends and resumes normally. */
    {
        uint32_t ec[3] = {rnf_u(JO_YIELD, 0), rnf_u(JO_LOAD_NULL, 0),
                          rnf_u(JO_RET, 0)};
        JValue efn = rnf_fn(s, "y-empty", 0, 0, NULL, 0, ec, 3);
        JValue e = rnf_task_new(s, efn, NULL, 0);
        CHECK_C(j_task_start(s, e) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == e.as.ptr);
        CHECK_C(j_task_state(s, e) == JT_READY);
        CHECK_C(rnf_task_raw(e)->snap != NULL &&
                rnf_task_raw(e)->snap->stack_len == 1);
        CHECK_C(j_task_drive(s).as.ptr == e.as.ptr);
        CHECK_C(j_task_state(s, e) == JT_COMPLETED);
        JValue re = rnf_sentinel();
        CHECK_C(j_task_result(s, e, &re) == JR_OK);
        CHECK_C(re.tag == JV_NULL);
    }
    j_rt_free(s);
}

/* ---- RN-F-P-13: repeated yields, each slice with a full budget ---- */

static void test_p13_repeated_yields(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    /* 4 rounds of [LOAD_CONST 1.0; POP; YIELD] then return 7.25; budget 3
     * fits exactly one round per slice, so every slice must restart from a
     * full budget for the task to ever finish. */
    JValue k[2];
    k[0] = j_value_float(1.0);
    k[1] = j_value_float(7.25);
    uint32_t code[16];
    size_t c = 0;
    for (int i = 0; i < 4; ++i) {
        code[c++] = rnf_u(JO_LOAD_CONST, 0);
        code[c++] = rnf_u(JO_POP, 0);
        code[c++] = rnf_u(JO_YIELD, 0);
    }
    code[c++] = rnf_u(JO_LOAD_CONST, 1);
    code[c++] = rnf_u(JO_RET, 0);
    JValue fn = rnf_fn(s, "repeat-y-p13", 0, 0, k, 2, code, c);
    JValue t = rnf_task_new(s, fn, NULL, 0);
    CHECK_C(j_task_start(s, t) == JR_OK);
    j_vm_set_limits(s, 3, 0, 0);
    for (int i = 0; i < 4; ++i) {
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_READY);
        CHECK_C(rnf_task_raw(t)->snap != NULL);
    }
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    CHECK_C(rnf_task_raw(t)->snap == NULL);
    JValue r = rnf_sentinel();
    CHECK_C(j_task_result(s, t, &r) == JR_OK);
    CHECK_C(r.tag == JV_FLOAT && r.as.f == 7.25);
    /* Terminal exactly once: the FIFO is empty and repeats are idempotent. */
    CHECK_C(j_task_drive(s).tag == JV_NULL);
    JValue r2 = rnf_sentinel();
    CHECK_C(j_task_result(s, t, &r2) == JR_OK);
    CHECK_C(r2.as.f == 7.25);
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    j_vm_set_limits(s, 0, 0, 0);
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
    test_p10_basic_yield_tail();
    test_p11_interleaving();
    test_p12_yield_stack_fidelity();
    test_p13_repeated_yields();
    return rnf_report("test_rnf_yield");
}
