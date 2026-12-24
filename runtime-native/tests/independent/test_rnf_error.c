/* Independent verification: RN-F negative paths and boundaries — await of
 * non-task handles, await underflow, missing task context (direct
 * j_vm_run), self-wait and wait-chain cycles, validator extension, host
 * await stuck report, the WAITING/READY/RUNNING/terminal cancel matrix,
 * cancellation consequences, terminal idempotence and field non-aliasing,
 * the host await loop, and the active-run API boundary (child-process
 * abort checks).
 *
 * Contract: docs/RUNTIME_NATIVE_SUSPEND_CONTRACT.md sections 6/8/9/10/12
 * and matrix rows RN-F-N-01..08, RN-F-P-20..23. */
#include "rnf_check.h"

static char g_elog[64];
static size_t g_elog_len;

static void elog_reset(void) {
    g_elog_len = 0;
    g_elog[0] = '\0';
}

static JResult native_elog(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)argc;
    CHECK(args[0].tag == JV_STRING);
    const char* data = j_string_data(s, args[0]);
    if (g_elog_len + 1 < sizeof g_elog) g_elog[g_elog_len++] = data[0];
    g_elog[g_elog_len] = '\0';
    *out = args[0];
    return JR_OK;
}

/* arity 1, locals 1: await the argument inside a FINALLY window whose
 * handler would log 'F'; proves internal-error deliveries never consult
 * the table.  [0..3] body, [4..9] handler. */
static JValue make_guard_fn(JState* s, const char* name) {
    JValue k[3];
    k[0] = rnf_native(s, "log-e", 1, native_elog);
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
    e[0] = rnf_ex(0, 2, 4, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, e, 1);
    return fn;
}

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

/* arity 0: await g_handles[idx] fetched at run time (never embedded). */
static JValue make_get_await_fn(JState* s, const char* name, double idx) {
    JValue k[2];
    k[0] = rnf_native(s, "get-e", 1, native_get_handle);
    k[1] = j_value_float(idx);
    uint32_t code[5] = {rnf_u(JO_LOAD_CONST, 0), rnf_u(JO_LOAD_CONST, 1),
                        rnf_u(JO_CALL, 1), rnf_u(JO_AWAIT, 0),
                        rnf_u(JO_RET, 0)};
    return rnf_fn(s, name, 0, 0, k, 2, code, 5);
}

static JValue g_cancel_target;
static JResult g_cancel_rc;

static JResult native_cancel_target(JState* s, const JValue* args,
                                    size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    g_cancel_rc = j_task_cancel(s, g_cancel_target);
    *out = j_value_bool(g_cancel_rc == JR_OK);
    return JR_OK;
}

static JValue g_cancel_self;

static JResult native_cancel_self(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    g_cancel_rc = j_task_cancel(s, g_cancel_self);
    *out = j_value_bool(g_cancel_rc == JR_OK);
    return JR_OK;
}

static JResult native_drive_in_run(JState* s, const JValue* args,
                                   size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    (void)j_task_drive(s); /* must abort */
    *out = j_value_null();
    return JR_OK;
}

static JResult native_await_in_run(JState* s, const JValue* args,
                                   size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    JValue tmp = j_value_null();
    (void)j_task_await(s, j_value_null(), &tmp); /* must abort */
    *out = j_value_null();
    return JR_OK;
}

/* ---- RN-F-N-01: await of a non-task handle ---- */

static void test_n01_await_bad_tag(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    uint32_t plain[4] = {rnf_u(JO_LOAD_LOCAL, 0), rnf_u(JO_AWAIT, 0),
                         rnf_u(JO_LOAD_NULL, 0), rnf_u(JO_RET, 0)};
    JValue plainfn = rnf_fn(s, "bad-e-plain", 1, 1, NULL, 0, plain, 4);
    uint32_t lines[4] = {3, 4, 5, 6};
    j_vm_function_set_line_table(s, plainfn, lines);
    JValue guardfn = make_guard_fn(s, "bad-e-guard");
    uint32_t glines[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    j_vm_function_set_line_table(s, guardfn, glines);

    JValue bads[5];
    bads[0] = j_value_float(2.75);
    bads[1] = j_value_null();
    bads[2] = j_value_bool(true);
    bads[3] = rnf_strz(s, "not-a-task");
    bads[4] = rnf_class(s, "NotATaskP", j_value_null());

    for (size_t i = 0; i < 5; ++i) {
        JValue t = rnf_task_new(s, plainfn, &bads[i], 1);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        CHECK_C(rnf_task_raw(t)->error == JR_ERR_BAD_TAG);
        CHECK_C(rnf_task_raw(t)->exception.tag == JV_NULL);
        CHECK_C(rnf_task_raw(t)->snap == NULL);
        rnf_check_error(s, JR_ERR_BAD_TAG, plainfn, 1, 4);
    }
    /* The guard variant: the internal error path never consults the table. */
    for (size_t i = 0; i < 5; ++i) {
        elog_reset();
        JValue t = rnf_task_new(s, guardfn, &bads[i], 1);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_FAILED);
        CHECK_C(rnf_task_raw(t)->error == JR_ERR_BAD_TAG);
        CHECK_C(g_elog_len == 0);
        rnf_check_error(s, JR_ERR_BAD_TAG, guardfn, 1, 2);
    }
    j_rt_free(s);
}

/* ---- RN-F-N-02: await underflow; yield has no underflow path ---- */

static void test_n02_await_underflow(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    uint32_t ucode[2] = {rnf_u(JO_AWAIT, 0), rnf_u(JO_RET, 0)};
    JValue ufn = rnf_fn(s, "await-under-e", 0, 0, NULL, 0, ucode, 2);
    uint32_t lines[2] = {8, 9};
    j_vm_function_set_line_table(s, ufn, lines);
    JValue t = rnf_task_new(s, ufn, NULL, 0);
    CHECK_C(j_task_start(s, t) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_FAILED);
    CHECK_C(rnf_task_raw(t)->error == JR_ERR_VM_STACK_OVERFLOW);
    CHECK_C(rnf_task_raw(t)->exception.tag == JV_NULL);
    CHECK_C(rnf_task_raw(t)->snap == NULL);
    rnf_check_error(s, JR_ERR_VM_STACK_OVERFLOW, ufn, 0, 8);

    /* Control: YIELD over an empty operand area suspends normally. */
    uint32_t ycode[2] = {rnf_u(JO_YIELD, 0), rnf_u(JO_RET, 0)};
    JValue yfn = rnf_fn(s, "yield-empty-e", 0, 0, NULL, 0, ycode, 2);
    JValue y = rnf_task_new(s, yfn, NULL, 0);
    CHECK_C(j_task_start(s, y) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == y.as.ptr);
    CHECK_C(j_task_state(s, y) == JT_READY);
    CHECK_C(rnf_task_raw(y)->snap != NULL &&
            rnf_task_raw(y)->snap->stack_len == 1);
    CHECK_C(j_task_drive(s).as.ptr == y.as.ptr);
    CHECK_C(j_task_state(s, y) == JT_COMPLETED);
    JValue ry = rnf_sentinel();
    CHECK_C(j_task_result(s, y, &ry) == JR_OK);
    CHECK_C(ry.tag == JV_NULL);
    j_rt_free(s);
}

/* ---- RN-F-N-03: await/yield without a task context ---- */

static void test_n03_direct_run_bad_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    elog_reset();
    JValue k[3];
    k[0] = rnf_native(s, "log-e", 1, native_elog);
    k[1] = rnf_strz(s, "F");
    k[2] = j_value_null();

    /* Await with a non-empty operand area: the context check fires. */
    uint32_t acode[10];
    acode[0] = rnf_u(JO_LOAD_NULL, 0);
    acode[1] = rnf_u(JO_AWAIT, 0);
    acode[2] = rnf_u(JO_LOAD_NULL, 0);
    acode[3] = rnf_u(JO_RET, 0);
    acode[4] = rnf_u(JO_LOAD_CONST, 0);
    acode[5] = rnf_u(JO_LOAD_CONST, 1);
    acode[6] = rnf_u(JO_CALL, 1);
    acode[7] = rnf_u(JO_POP, 0);
    acode[8] = rnf_u(JO_END_FINALLY, 0);
    acode[9] = rnf_u(JO_RET, 0);
    JValue afn = rnf_fn(s, "direct-e-await", 0, 0, k, 3, acode, 10);
    uint32_t alines[10] = {11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
    j_vm_function_set_line_table(s, afn, alines);
    JVmExEntry atab[1];
    atab[0] = rnf_ex(0, 2, 4, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, afn, atab, 1);
    JValue out = j_value_float(63.5);
    CHECK_C(j_vm_run(s, afn, NULL, 0, &out) == JR_ERR_BAD_STATE);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 63.5); /* *out not written */
    rnf_check_error(s, JR_ERR_BAD_STATE, afn, 1, 12);
    CHECK_C(g_elog_len == 0);
    CHECK_C(!s->vm.running && s->vm.owner == NULL);

    /* Yield: no stack interaction, context check only. */
    uint32_t ycode[9];
    ycode[0] = rnf_u(JO_YIELD, 0);
    ycode[1] = rnf_u(JO_LOAD_NULL, 0);
    ycode[2] = rnf_u(JO_RET, 0);
    ycode[3] = rnf_u(JO_LOAD_CONST, 0);
    ycode[4] = rnf_u(JO_LOAD_CONST, 1);
    ycode[5] = rnf_u(JO_CALL, 1);
    ycode[6] = rnf_u(JO_POP, 0);
    ycode[7] = rnf_u(JO_END_FINALLY, 0);
    ycode[8] = rnf_u(JO_RET, 0);
    JValue yfn = rnf_fn(s, "direct-e-yield", 0, 0, k, 3, ycode, 9);
    uint32_t ylines[9] = {21, 22, 23, 24, 25, 26, 27, 28, 29};
    j_vm_function_set_line_table(s, yfn, ylines);
    JVmExEntry ytab[1];
    ytab[0] = rnf_ex(0, 1, 3, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, yfn, ytab, 1);
    out = j_value_float(71.25);
    CHECK_C(j_vm_run(s, yfn, NULL, 0, &out) == JR_ERR_BAD_STATE);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 71.25);
    rnf_check_error(s, JR_ERR_BAD_STATE, yfn, 0, 21);
    CHECK_C(g_elog_len == 0);
    CHECK_C(!s->vm.running && s->vm.owner == NULL);

    /* The runtime stays fully usable afterwards. */
    JValue simple = rnf_const_ret_fn(s, "after-e", j_value_float(2.0));
    out = j_value_null();
    CHECK_C(j_vm_run(s, simple, NULL, 0, &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 2.0);
    j_rt_free(s);
}

/* ---- RN-F-N-04: self-wait and wait-chain cycles ---- */

static void test_n04_deadlock_cycles(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Self-await. */
    JValue selffn = make_get_await_fn(s, "self-e", 0.0);
    uint32_t slines[5] = {1, 2, 3, 4, 5};
    j_vm_function_set_line_table(s, selffn, slines);
    j_root_push(s, &selffn);
    JValue st = rnf_task_new(s, selffn, NULL, 0);
    g_handles[0] = st;
    CHECK_C(j_task_start(s, st) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == st.as.ptr);
    CHECK_C(j_task_state(s, st) == JT_FAILED);
    CHECK_C(rnf_task_raw(st)->error == JR_ERR_DEADLOCK);
    CHECK_C(rnf_task_raw(st)->exception.tag == JV_NULL);
    CHECK_C(rnf_task_raw(st)->snap == NULL);
    CHECK_C(rnf_task_raw(st)->waiters == NULL &&
            rnf_task_raw(st)->waiter_len == 0);
    CHECK_C(rnf_task_raw(st)->wait_target.tag == JV_NULL);
    rnf_check_error(s, JR_ERR_DEADLOCK, selffn, 3, 4);

    /* Two-task cycle: A waits B, then B's await of A is rejected. */
    JValue fa = make_get_await_fn(s, "cyc-e-a", 1.0);
    JValue fb = make_get_await_fn(s, "cyc-e-b", 0.0);
    uint32_t clines[5] = {1, 2, 3, 4, 5};
    j_vm_function_set_line_table(s, fa, clines);
    j_vm_function_set_line_table(s, fb, clines);
    j_root_push(s, &fa);
    j_root_push(s, &fb);
    JValue a = rnf_task_new(s, fa, NULL, 0);
    JValue b = rnf_task_new(s, fb, NULL, 0);
    g_handles[0] = a;
    g_handles[1] = b;
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_start(s, b) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    CHECK_C(rnf_task_raw(b)->waiters != NULL &&
            rnf_task_raw(b)->waiter_len == 1 &&
            rnf_task_raw(b)->waiters[0].as.ptr == a.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK_C(j_task_state(s, b) == JT_FAILED);
    CHECK_C(rnf_task_raw(b)->error == JR_ERR_DEADLOCK);
    CHECK_C(rnf_task_raw(b)->snap == NULL);
    CHECK_C(rnf_task_raw(b)->wait_target.tag == JV_NULL);
    CHECK_C(rnf_task_raw(b)->waiters == NULL &&
            rnf_task_raw(b)->waiter_len == 0);
    /* The rejected edge left no waiter registration on A. */
    CHECK_C(rnf_task_raw(a)->waiters == NULL &&
            rnf_task_raw(a)->waiter_len == 0);
    /* A is woken by B's terminal failure with a DEADLOCK delivery. */
    CHECK_C(j_task_state(s, a) == JT_READY);
    CHECK_C(rnf_task_raw(a)->resume_kind == JTRK_ERROR);
    CHECK_C(rnf_task_raw(a)->resume_error == JR_ERR_DEADLOCK);
    CHECK_C(rnf_task_raw(a)->wait_target.tag == JV_NULL);
    rnf_check_error(s, JR_ERR_DEADLOCK, fb, 3, 4);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_FAILED);
    CHECK_C(rnf_task_raw(a)->error == JR_ERR_DEADLOCK);
    rnf_check_error(s, JR_ERR_DEADLOCK, fa, 3, 4);

    /* Three-task ring A -> B -> C -> A: the last edge dies and the failure
     * propagates through normal terminal delivery. */
    JValue f3a = make_get_await_fn(s, "ring-e-a", 1.0);
    JValue f3b = make_get_await_fn(s, "ring-e-b", 2.0);
    JValue f3c = make_get_await_fn(s, "ring-e-c", 0.0);
    j_root_push(s, &f3a);
    j_root_push(s, &f3b);
    j_root_push(s, &f3c);
    JValue ra = rnf_task_new(s, f3a, NULL, 0);
    JValue rb = rnf_task_new(s, f3b, NULL, 0);
    JValue rc = rnf_task_new(s, f3c, NULL, 0);
    g_handles[0] = ra;
    g_handles[1] = rb;
    g_handles[2] = rc;
    CHECK_C(j_task_start(s, ra) == JR_OK);
    CHECK_C(j_task_start(s, rb) == JR_OK);
    CHECK_C(j_task_start(s, rc) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == ra.as.ptr);
    CHECK_C(j_task_state(s, ra) == JT_WAITING);
    CHECK_C(j_task_drive(s).as.ptr == rb.as.ptr);
    CHECK_C(j_task_state(s, rb) == JT_WAITING);
    CHECK_C(rnf_task_raw(ra)->waiters == NULL); /* edge C->A not registered */
    CHECK_C(j_task_drive(s).as.ptr == rc.as.ptr);
    CHECK_C(j_task_state(s, rc) == JT_FAILED);
    CHECK_C(rnf_task_raw(rc)->error == JR_ERR_DEADLOCK);
    CHECK_C(j_task_state(s, rb) == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == rb.as.ptr);
    CHECK_C(j_task_state(s, rb) == JT_FAILED);
    CHECK_C(rnf_task_raw(rb)->error == JR_ERR_DEADLOCK);
    CHECK_C(j_task_state(s, ra) == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == ra.as.ptr);
    CHECK_C(j_task_state(s, ra) == JT_FAILED);
    CHECK_C(rnf_task_raw(ra)->error == JR_ERR_DEADLOCK);
    /* Zero residue on every deadlocked task. */
    JValue ring[3];
    ring[0] = ra;
    ring[1] = rb;
    ring[2] = rc;
    for (size_t i = 0; i < 3; ++i) {
        JTask* rt = rnf_task_raw(ring[i]);
        CHECK_C(rt->state == JT_FAILED && rt->error == JR_ERR_DEADLOCK);
        CHECK_C(rt->snap == NULL && rt->waiters == NULL &&
                rt->waiter_len == 0 && rt->waiter_root == 0);
        CHECK_C(rt->wait_target.tag == JV_NULL);
        CHECK_C(rt->exception.tag == JV_NULL && rt->result.tag == JV_NULL);
    }
    CHECK_C(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
}

/* ---- RN-F-N-05: validator extension ---- */

static void validate_probe(JState* s, uint32_t unit_value, bool expect_ok) {
    JValue fn = rnf_fn(s, "v-probe-e", 0, 0, NULL, 0, &unit_value, 1);
    JResult r = j_vm_validate(s, fn);
    if (expect_ok) {
        CHECK_C(r == JR_OK);
        CHECK_C(j_vm_function_is_validated(s, fn) == true);
    } else {
        CHECK_C(r == JR_ERR_BAD_ENCODING);
        CHECK_C(j_vm_function_is_validated(s, fn) == false);
        rnf_check_error(s, JR_ERR_BAD_ENCODING, fn, 0, 0);
    }
}

static void test_n05_validation(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    /* 0x19..0x4E are defined opcodes now (closures batch 6 adds
     * JO_IS_CALLABLE..JO_BIND_METHOD); the reserved negative sample is 0x4F. */
    validate_probe(s, rnf_u((JOp)0x4F, 0), false);
    validate_probe(s, rnf_u((JOp)0x4F, 0), false);
    validate_probe(s, rnf_u((JOp)0xFF, 0), false);
    /* The two new opcodes are valid with operand 0 ... */
    validate_probe(s, rnf_u(JO_AWAIT, 0), true);
    validate_probe(s, rnf_u(JO_YIELD, 0), true);
    /* ... and invalid with any nonzero operand (V2 widening). */
    validate_probe(s, rnf_u(JO_AWAIT, 1), false);
    validate_probe(s, rnf_u(JO_YIELD, 1), false);
    validate_probe(s, rnf_u(JO_AWAIT, 0x00FFFFFFu), false);
    validate_probe(s, rnf_u(JO_YIELD, 0x00800000u), false);
    /* Legacy operand-less opcodes stay valid. */
    validate_probe(s, rnf_u(JO_THROW, 0), true);
    validate_probe(s, rnf_u(JO_END_FINALLY, 0), true);

    /* A task body containing both opcodes validates and constructs. */
    uint32_t okcode[3] = {rnf_u(JO_YIELD, 0), rnf_u(JO_AWAIT, 0),
                          rnf_u(JO_RET, 0)};
    JValue okfn = rnf_fn(s, "valid-e-body", 0, 0, NULL, 0, okcode, 3);
    CHECK_C(j_vm_validate(s, okfn) == JR_OK);
    CHECK_C(j_vm_function_is_validated(s, okfn));
    JValue t = rnf_task_new(s, okfn, NULL, 0);
    CHECK_C(j_task_state(s, t) == JT_PENDING);
    CHECK_C(j_vm_validate(s, okfn) == JR_OK);

    /* Module registration accepts the new opcodes. */
    JValue module = j_vm_module_new(s, rnf_strz(s, "e-mod"));
    uint32_t modcode[2] = {rnf_u(JO_AWAIT, 0), rnf_u(JO_RET, 0)};
    JValue mfn = rnf_fn(s, "mod-e-await", 0, 0, NULL, 0, modcode, 2);
    CHECK_C(j_vm_module_add_function(s, module, mfn) == JR_OK);
    CHECK_C(j_vm_module_function_count(s, module) == 1);

    /* A nonzero-operand error reports the unit index with the line table. */
    uint32_t badc[1] = {rnf_u(JO_AWAIT, 7)};
    JValue badfn = rnf_fn(s, "bad-e-operand", 0, 0, NULL, 0, badc, 1);
    uint32_t badlines[1] = {44};
    j_vm_function_set_line_table(s, badfn, badlines);
    CHECK_C(j_vm_validate(s, badfn) == JR_ERR_BAD_ENCODING);
    rnf_check_error(s, JR_ERR_BAD_ENCODING, badfn, 0, 44);
    j_rt_free(s);
}

/* ---- RN-F-N-06: host await reports a stuck scheduler ---- */

static void test_n06_host_await_deadlock(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue tfn = rnf_yield_const_ret_fn(s, "stuck-e-t", j_value_float(3.0));
    JValue wfn = rnf_await_ret_fn(s, "stuck-e-w");
    JValue t = rnf_task_new(s, tfn, NULL, 0);
    JValue w = rnf_task_new(s, wfn, &t, 1);
    j_root_push(s, &t);
    j_root_push(s, &w);
    CHECK_C(j_task_start(s, w) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK_C(j_task_state(s, w) == JT_WAITING);
    CHECK_C(j_task_state(s, t) == JT_READY);
    CHECK_C(s->tasks.len == 1);

    /* Give last_error a known non-OK value so "not written" is observable. */
    uint32_t badc[1] = {rnf_u((JOp)0x4F, 0)};
    JValue bad = rnf_fn(s, "err-sentinel-e", 0, 0, NULL, 0, badc, 1);
    CHECK_C(j_vm_validate(s, bad) == JR_ERR_BAD_ENCODING);
    JVmErrorInfo before, after;
    j_vm_last_error(s, &before);
    CHECK_C(before.code == JR_ERR_BAD_ENCODING);

    /* White-box: empty the FIFO while the target stays READY (defensive
     * stuck branch; the frozen protocol cannot reach this live). */
    rnf_force_empty_ready_fifo(s);
    JValue out = j_value_float(45.5);
    CHECK_C(j_task_await(s, w, &out) == JR_ERR_DEADLOCK);
    j_vm_last_error(s, &after);
    CHECK_C(after.code == before.code);
    CHECK_C(after.fn.tag == before.fn.tag &&
            after.fn.as.ptr == before.fn.as.ptr);
    CHECK_C(after.ip == before.ip && after.line == before.line);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 45.5); /* *out untouched */
    CHECK_C(j_task_state(s, w) == JT_WAITING);
    CHECK_C(j_task_state(s, t) == JT_READY);
    CHECK_C(rnf_task_raw(w)->snap != NULL);
    CHECK_C(rnf_task_raw(w)->wait_target.as.ptr == t.as.ptr);
    j_rt_free(s);
}

/* ---- RN-F-N-07: cancel WAITING in full order ---- */

static void test_n07_cancel_waiting_order(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    elog_reset();
    JValue tfn = rnf_yield_const_ret_fn(s, "e7-t", j_value_float(12.0));
    JValue wfn = rnf_await_ret_fn(s, "e7-w");
    JValue vfn = make_guard_fn(s, "e7-v"); /* logs 'F' if consulted */
    j_root_push(s, &tfn);
    j_root_push(s, &wfn);
    j_root_push(s, &vfn);
    JValue t = rnf_task_new(s, tfn, NULL, 0);
    JValue w1 = rnf_task_new(s, wfn, &t, 1);
    JValue w2 = rnf_task_new(s, wfn, &t, 1);
    JValue w3 = rnf_task_new(s, wfn, &t, 1);
    JValue v1 = rnf_task_new(s, vfn, &w2, 1);
    JValue v2 = rnf_task_new(s, wfn, &w2, 1);
    j_root_push(s, &t);
    j_root_push(s, &w1);
    j_root_push(s, &w2);
    j_root_push(s, &w3);
    j_root_push(s, &v1);
    j_root_push(s, &v2);

    CHECK_C(j_task_start(s, w1) == JR_OK);
    CHECK_C(j_task_start(s, w2) == JR_OK);
    CHECK_C(j_task_start(s, w3) == JR_OK);
    CHECK_C(j_task_start(s, v1) == JR_OK);
    CHECK_C(j_task_start(s, v2) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == w1.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == w3.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == v1.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == v2.as.ptr);
    JTask* tt = rnf_task_raw(t);
    JTask* w2t = rnf_task_raw(w2);
    CHECK_C(tt->state == JT_READY && tt->waiter_len == 3);
    CHECK_C(tt->waiters[0].as.ptr == w1.as.ptr &&
            tt->waiters[1].as.ptr == w2.as.ptr &&
            tt->waiters[2].as.ptr == w3.as.ptr);
    CHECK_C(w2t->state == JT_WAITING && w2t->waiter_len == 2);
    CHECK_C(w2t->waiters[0].as.ptr == v1.as.ptr &&
            w2t->waiters[1].as.ptr == v2.as.ptr);
    CHECK_C(j_task_state(s, w1) == JT_WAITING &&
            j_task_state(s, w3) == JT_WAITING &&
            j_task_state(s, v1) == JT_WAITING &&
            j_task_state(s, v2) == JT_WAITING);
    CHECK_C(s->tasks.len == 1 && s->tasks.items[0].as.ptr == t.as.ptr);

    JTaskSnapshot* old_snap = w2t->snap;
    CHECK_C(old_snap != NULL);
    JValue** bases[4];
    bases[0] = &old_snap->stack;
    bases[1] = &old_snap->pending_ex;
    bases[2] = &old_snap->pending_ret;
    bases[3] = &old_snap->act_values;
    size_t used_before = rnf_used_buffers(s);
    CHECK_C(used_before == 23); /* queue + T waiters + W2 waiters + 5*4 snap (E-05) */

    CHECK_C(j_task_cancel(s, w2) == JR_OK);
    /* 1. removed from the target's list; remaining order intact. */
    CHECK_C(tt->waiter_len == 2);
    CHECK_C(tt->waiters[0].as.ptr == w1.as.ptr &&
            tt->waiters[1].as.ptr == w3.as.ptr);
    /* 2. snapshot discarded; no registry entry keeps a snapshot base. */
    CHECK_C(w2t->snap == NULL);
    CHECK_C(rnf_used_buffers(s) == used_before - 5);
    for (size_t i = 0; i < s->buffer_len; ++i) {
        if (!s->buffers[i].used) continue;
        CHECK_C(s->buffers[i].base != bases[0]);
        CHECK_C(s->buffers[i].base != bases[1]);
        CHECK_C(s->buffers[i].base != bases[2]);
        CHECK_C(s->buffers[i].base != bases[3]);
    }
    /* 3. terminal fields frozen once. */
    CHECK_C(w2t->state == JT_CANCELLED && w2t->error == JR_ERR_CANCELLED);
    CHECK_C(w2t->result.tag == JV_NULL && w2t->exception.tag == JV_NULL);
    CHECK_C(w2t->wait_target.tag == JV_NULL);
    /* 4. its own waiters were woken in order onto the FIFO tail. */
    CHECK_C(w2t->waiters == NULL && w2t->waiter_len == 0 &&
            w2t->waiter_cap == 0 && w2t->waiter_root == 0);
    CHECK_C(s->tasks.len == 3);
    CHECK_C(s->tasks.items[0].as.ptr == t.as.ptr &&
            s->tasks.items[1].as.ptr == v1.as.ptr &&
            s->tasks.items[2].as.ptr == v2.as.ptr);
    CHECK_C(j_task_state(s, v1) == JT_READY &&
            j_task_state(s, v2) == JT_READY);
    CHECK_C(rnf_task_raw(v1)->resume_kind == JTRK_ERROR &&
            rnf_task_raw(v1)->resume_error == JR_ERR_CANCELLED &&
            rnf_task_raw(v1)->resume_value.tag == JV_NULL);
    CHECK_C(rnf_task_raw(v2)->resume_kind == JTRK_ERROR &&
            rnf_task_raw(v2)->resume_error == JR_ERR_CANCELLED);

    /* T is at the FIFO head: its first slice yields to the tail. */
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_READY);
    /* The CANCELLED deliveries run on the vm_fail channel: v1's guard
     * handler is never consulted. */
    CHECK_C(j_task_drive(s).as.ptr == v1.as.ptr);
    CHECK_C(j_task_state(s, v1) == JT_FAILED);
    CHECK_C(rnf_task_raw(v1)->error == JR_ERR_CANCELLED);
    CHECK_C(rnf_task_raw(v1)->exception.tag == JV_NULL);
    CHECK_C(g_elog_len == 0);
    CHECK_C(j_task_drive(s).as.ptr == v2.as.ptr);
    CHECK_C(j_task_state(s, v2) == JT_FAILED);
    CHECK_C(rnf_task_raw(v2)->error == JR_ERR_CANCELLED);

    /* T (already yielded) now completes; the remaining waiters wake in
     * their original order. */
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr); /* complete, wake w1/w3 */
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    CHECK_C(tt->waiter_len == 0 && tt->waiters == NULL &&
            tt->waiter_root == 0);
    CHECK_C(s->tasks.len == 2);
    CHECK_C(s->tasks.items[0].as.ptr == w1.as.ptr &&
            s->tasks.items[1].as.ptr == w3.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == w1.as.ptr);
    CHECK_C(j_task_drive(s).as.ptr == w3.as.ptr);
    JValue r = rnf_sentinel();
    CHECK_C(j_task_result(s, w1, &r) == JR_OK && r.as.f == 12.0);
    CHECK_C(j_task_result(s, w3, &r) == JR_OK && r.as.f == 12.0);
    CHECK_C(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
}

/* ---- RN-F-N-08: cancel READY-with-snapshot / RUNNING / terminal ---- */

static void test_n08_cancel_bounds(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* READY carrying a yield snapshot: cancel discards the snapshot. */
    JValue yfn = rnf_yield_const_ret_fn(s, "e8-y", j_value_float(4.5));
    JValue y = rnf_task_new(s, yfn, NULL, 0);
    CHECK_C(j_task_start(s, y) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == y.as.ptr);
    CHECK_C(j_task_state(s, y) == JT_READY);
    CHECK_C(rnf_task_raw(y)->snap != NULL);
    CHECK_C(j_task_cancel(s, y) == JR_OK);
    CHECK_C(j_task_state(s, y) == JT_CANCELLED);
    CHECK_C(rnf_task_raw(y)->error == JR_ERR_CANCELLED);
    CHECK_C(rnf_task_raw(y)->snap == NULL);
    CHECK_C(rnf_task_raw(y)->result.tag == JV_NULL &&
            rnf_task_raw(y)->exception.tag == JV_NULL);
    CHECK_C(s->tasks.len == 0);
    CHECK_C(j_task_cancel(s, y) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_state(s, y) == JT_CANCELLED);

    /* RUNNING: a native callback cannot cancel its own task. */
    {
        JValue k[1];
        k[0] = rnf_native(s, "cancel-self-e", 0, native_cancel_self);
        uint32_t code[3] = {rnf_u(JO_LOAD_CONST, 0), rnf_u(JO_CALL, 0),
                            rnf_u(JO_RET, 0)};
        JValue rfn = rnf_fn(s, "e8-running", 0, 0, k, 1, code, 3);
        JValue r = rnf_task_new(s, rfn, NULL, 0);
        g_cancel_self = r;
        g_cancel_rc = JR_OK;
        CHECK_C(j_task_start(s, r) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == r.as.ptr);
        CHECK_C(g_cancel_rc == JR_ERR_BAD_STATE);
        CHECK_C(j_task_state(s, r) == JT_COMPLETED);
        JValue rr = rnf_sentinel();
        CHECK_C(j_task_result(s, r, &rr) == JR_OK);
        CHECK_C(rr.tag == JV_BOOL && rr.as.b == false);
    }

    /* READY without a snapshot keeps the RN-E behaviour. */
    {
        JValue sfn = rnf_const_ret_fn(s, "e8-nosnap", j_value_float(1.5));
        JValue q = rnf_task_new(s, sfn, NULL, 0);
        CHECK_C(j_task_start(s, q) == JR_OK);
        CHECK_C(rnf_task_raw(q)->snap == NULL);
        CHECK_C(j_task_cancel(s, q) == JR_OK);
        CHECK_C(j_task_state(s, q) == JT_CANCELLED);
        CHECK_C(rnf_task_raw(q)->error == JR_ERR_CANCELLED);
    }

    /* Terminal states: BAD_STATE with zero side effects. */
    {
        uint32_t ucode[2] = {rnf_u(JO_AWAIT, 0), rnf_u(JO_RET, 0)};
        JValue ufn = rnf_fn(s, "e8-failed", 0, 0, NULL, 0, ucode, 2);
        JValue f = rnf_task_new(s, ufn, NULL, 0);
        CHECK_C(j_task_start(s, f) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == f.as.ptr);
        CHECK_C(j_task_state(s, f) == JT_FAILED);
        CHECK_C(rnf_task_raw(f)->error == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(j_task_cancel(s, f) == JR_ERR_BAD_STATE);
        CHECK_C(j_task_state(s, f) == JT_FAILED);
        CHECK_C(rnf_task_raw(f)->error == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(j_task_cancel(s, y) == JR_ERR_BAD_STATE);
        CHECK_C(j_task_state(s, y) == JT_CANCELLED);
    }
    CHECK_C(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
}

/* ---- RN-F-P-20: cancellation consequences ---- */

static void test_p20_cancel_consequences(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    elog_reset();
    JValue tfn = rnf_yield_const_ret_fn(s, "e20-t", j_value_float(5.5));
    JValue aguard = make_guard_fn(s, "e20-a"); /* guard would log 'F' */
    JValue wfn = make_guard_fn(s, "e20-w");
    j_root_push(s, &tfn);
    JValue t = rnf_task_new(s, tfn, NULL, 0);
    JValue a = rnf_task_new(s, aguard, &t, 1);
    JValue w = rnf_task_new(s, wfn, &a, 1);
    j_root_push(s, &t);
    j_root_push(s, &a);
    j_root_push(s, &w);
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_start(s, w) == JR_OK);
    /* drive a: awaits t (auto-start); FIFO [w, t]; a WAITING. */
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    CHECK_C(j_task_state(s, t) == JT_READY);
    /* drive w: awaits a; FIFO [t]; w WAITING on a. */
    CHECK_C(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK_C(j_task_state(s, w) == JT_WAITING);
    CHECK_C(rnf_task_raw(a)->waiter_len == 1 &&
            rnf_task_raw(a)->waiters[0].as.ptr == w.as.ptr);
    CHECK_C(s->tasks.len == 1 && s->tasks.items[0].as.ptr == t.as.ptr);

    CHECK_C(j_task_cancel(s, a) == JR_OK);
    CHECK_C(j_task_state(s, a) == JT_CANCELLED);
    CHECK_C(rnf_task_raw(a)->error == JR_ERR_CANCELLED);
    CHECK_C(rnf_task_raw(a)->snap == NULL);
    CHECK_C(rnf_task_raw(a)->exception.tag == JV_NULL);
    CHECK_C(g_elog_len == 0); /* neither finally ran, no post-await code */
    CHECK_C(j_task_state(s, w) == JT_READY);
    CHECK_C(rnf_task_raw(w)->resume_kind == JTRK_ERROR);
    CHECK_C(rnf_task_raw(w)->resume_error == JR_ERR_CANCELLED);
    CHECK_C(s->tasks.len == 2);
    CHECK_C(s->tasks.items[0].as.ptr == t.as.ptr &&
            s->tasks.items[1].as.ptr == w.as.ptr);

    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr); /* t yields */
    CHECK_C(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK_C(j_task_state(s, w) == JT_FAILED);
    CHECK_C(rnf_task_raw(w)->error == JR_ERR_CANCELLED);
    CHECK_C(rnf_task_raw(w)->exception.tag == JV_NULL);
    CHECK_C(g_elog_len == 0);
    JValue tmp = rnf_sentinel();
    CHECK_C(j_task_result(s, a, &tmp) == JR_ERR_BAD_STATE);
    rnf_expect_untouched(tmp, rnf_sentinel());
    CHECK_C(j_task_exception(s, a, &tmp) == JR_ERR_BAD_STATE);
    rnf_expect_untouched(tmp, rnf_sentinel());
    j_rt_free(s);
}

/* ---- RN-F-P-21: terminal idempotence and field non-aliasing ---- */

static void test_p21_terminal_idempotence(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue tfn = rnf_yield_const_ret_fn(s, "e21-t", j_value_float(9.25));
    JValue afn = rnf_await_ret_fn(s, "e21-a");
    JValue t = rnf_task_new(s, tfn, NULL, 0);
    JValue a = rnf_task_new(s, afn, &t, 1);
    j_root_push(s, &t);
    j_root_push(s, &a);
    CHECK_C(j_task_start(s, a) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_WAITING);
    JTask* at = rnf_task_raw(a);
    /* WAITING discipline: terminal fields stay untouched. */
    CHECK_C(at->result.tag == JV_NULL && at->exception.tag == JV_NULL &&
            at->error == JR_OK);
    CHECK_C(at->resume_kind == JTRK_NONE &&
            at->resume_value.tag == JV_NULL && at->resume_error == JR_OK);
    JValue tmp = rnf_sentinel();
    CHECK_C(j_task_result(s, a, &tmp) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_exception(s, a, &tmp) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr); /* yield */
    CHECK_C(j_task_drive(s).as.ptr == t.as.ptr); /* complete, wake */
    CHECK_C(j_task_state(s, a) == JT_READY);
    CHECK_C(at->resume_kind == JTRK_RESULT &&
            at->resume_value.tag == JV_FLOAT && at->resume_value.as.f == 9.25);
    /* Delivery context and terminal fields are distinct storage. */
    CHECK_C((void*)&at->result != (void*)&at->resume_value);
    CHECK_C((void*)&at->exception != (void*)&at->resume_value);
    CHECK_C((void*)&at->result != (void*)&at->exception);
    CHECK_C((void*)&at->error != (void*)&at->resume_error);
    CHECK_C(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);
    JValue o1, o2, o3;
    CHECK_C(j_task_result(s, a, &o1) == JR_OK);
    CHECK_C(j_task_result(s, a, &o2) == JR_OK);
    CHECK_C(o1.tag == JV_FLOAT && o1.as.f == 9.25 && o2.as.f == 9.25);
    CHECK_C(j_task_await(s, a, &o3) == JR_OK);
    CHECK_C(o3.as.f == 9.25);
    o3 = j_value_float(-7.0);
    CHECK_C(j_task_await(s, a, &o3) == JR_OK);
    CHECK_C(o3.as.f == 9.25);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED && at->error == JR_OK);
    CHECK_C(at->resume_kind == JTRK_NONE &&
            at->resume_value.tag == JV_NULL && at->resume_error == JR_OK);
    CHECK_C(j_task_cancel(s, a) == JR_ERR_BAD_STATE);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);

    /* FAILED-UNCAUGHT idempotence. */
    JValue cls = rnf_class(s, "E21Err", j_value_null());
    JValue e = rnf_throw(s, cls, "e21", j_value_null());
    JValue bfn = rnf_throw_const_fn(s, "e21-bad", e, false);
    JValue b = rnf_task_new(s, bfn, NULL, 0);
    CHECK_C(j_task_start(s, b) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK_C(j_task_state(s, b) == JT_FAILED);
    JValue x1, x2, x3, x4;
    CHECK_C(j_task_exception(s, b, &x1) == JR_OK);
    CHECK_C(j_task_exception(s, b, &x2) == JR_OK);
    CHECK_C(x1.as.ptr == e.as.ptr && x2.as.ptr == e.as.ptr);
    CHECK_C(j_task_await(s, b, &x3) == JR_ERR_UNCAUGHT);
    CHECK_C(x3.as.ptr == e.as.ptr);
    CHECK_C(j_task_await(s, b, &x4) == JR_ERR_UNCAUGHT);
    CHECK_C(x4.as.ptr == e.as.ptr);
    CHECK_C(rnf_task_raw(b)->error == JR_ERR_UNCAUGHT);
    CHECK_C(j_task_result(s, b, &tmp) == JR_ERR_BAD_STATE);
    j_rt_free(s);
}

/* ---- RN-F-P-22: host await loop across slices ---- */

static void test_p22_host_await_loop(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue bfn = rnf_yield_const_ret_fn(s, "e22-b", j_value_float(3.25));
    JValue afn = rnf_await_ret_fn(s, "e22-a");
    JValue b = rnf_task_new(s, bfn, NULL, 0);
    JValue a = rnf_task_new(s, afn, &b, 1);
    j_root_push(s, &b);
    j_root_push(s, &a);
    JValue out = j_value_null();
    CHECK_C(j_task_await(s, a, &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 3.25);
    CHECK_C(j_task_state(s, a) == JT_COMPLETED);
    CHECK_C(j_task_state(s, b) == JT_COMPLETED);
    JValue out2 = j_value_null();
    CHECK_C(j_task_await(s, a, &out2) == JR_OK);
    CHECK_C(out2.as.f == 3.25);
    CHECK_C(j_task_drive(s).tag == JV_NULL);

    /* UNCAUGHT mapping: *out = the throwable, repeated idempotently. */
    JValue cls = rnf_class(s, "E22Err", j_value_null());
    JValue e = rnf_throw(s, cls, "e22", j_value_null());
    JValue b2fn = rnf_throw_const_fn(s, "e22-bad", e, false);
    JValue b2 = rnf_task_new(s, b2fn, NULL, 0);
    JValue a2 = rnf_task_new(s, afn, &b2, 1);
    out = j_value_null();
    CHECK_C(j_task_await(s, a2, &out) == JR_ERR_UNCAUGHT);
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == e.as.ptr);
    CHECK_C(j_task_state(s, a2) == JT_FAILED);
    out = j_value_null();
    CHECK_C(j_task_await(s, a2, &out) == JR_ERR_UNCAUGHT);
    CHECK_C(out.as.ptr == e.as.ptr);
    JValue eout = j_value_null();
    CHECK_C(j_task_await(s, b2, &eout) == JR_ERR_UNCAUGHT);
    CHECK_C(eout.as.ptr == e.as.ptr);

    /* STEP_LIMIT mapping via a spinning target. */
    {
        uint32_t loop[1] = {rnf_u(JO_JUMP, 0)};
        JValue spin = rnf_fn(s, "e22-spin", 0, 0, NULL, 0, loop, 1);
        JValue b3 = rnf_task_new(s, spin, NULL, 0);
        JValue a3 = rnf_task_new(s, afn, &b3, 1);
        j_vm_set_limits(s, 4, 0, 0);
        out = j_value_null();
        CHECK_C(j_task_await(s, a3, &out) == JR_ERR_STEP_LIMIT);
        CHECK_C(rnf_task_raw(a3)->error == JR_ERR_STEP_LIMIT);
        CHECK_C(rnf_task_raw(a3)->exception.tag == JV_NULL);
        CHECK_C(out.tag == JV_NULL);
        CHECK_C(j_task_await(s, a3, &out) == JR_ERR_STEP_LIMIT);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* CANCELLED mapping: host await of an already-cancelled task. */
    {
        JValue cfn = rnf_yield_const_ret_fn(s, "e22-c", j_value_float(1.0));
        JValue c = rnf_task_new(s, cfn, NULL, 0);
        CHECK_C(j_task_start(s, c) == JR_OK);
        CHECK_C(j_task_cancel(s, c) == JR_OK);
        out = j_value_float(83.5);
        CHECK_C(j_task_await(s, c, &out) == JR_ERR_CANCELLED);
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 83.5);
        CHECK_C(j_task_state(s, c) == JT_CANCELLED);
    }

    /* PENDING auto-start through the host loop with a yielding script. */
    {
        JValue sfn = rnf_yield_const_ret_fn(s, "e22-s", j_value_float(6.75));
        JValue p = rnf_task_new(s, sfn, NULL, 0);
        out = j_value_null();
        CHECK_C(j_task_await(s, p, &out) == JR_OK);
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 6.75);
        CHECK_C(j_task_state(s, p) == JT_COMPLETED);
        CHECK_C(j_task_drive(s).tag == JV_NULL);
    }
    j_rt_free(s);
}

/* ---- RN-F-P-23: active-run boundary (callback cancels WAITING) ---- */

static void test_p23_active_run_boundary(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    /* X yields; T2 awaits X; W2 awaits T2; the runner's callback cancels
     * the WAITING T2, which wakes W2 immediately with CANCELLED. */
    JValue xfn = rnf_yield_const_ret_fn(s, "e23-x", j_value_float(8.0));
    JValue twfn = rnf_await_ret_fn(s, "e23-t2");
    JValue wwfn = make_guard_fn(s, "e23-w2");
    JValue k[1];
    k[0] = rnf_native(s, "cancel-t2", 0, native_cancel_target);
    uint32_t rcode[3] = {rnf_u(JO_LOAD_CONST, 0), rnf_u(JO_CALL, 0),
                         rnf_u(JO_RET, 0)};
    JValue rfn = rnf_fn(s, "e23-runner", 0, 0, k, 1, rcode, 3);
    j_root_push(s, &xfn);
    JValue x = rnf_task_new(s, xfn, NULL, 0);
    JValue t2 = rnf_task_new(s, twfn, &x, 1);
    JValue w2 = rnf_task_new(s, wwfn, &t2, 1);
    JValue r = rnf_task_new(s, rfn, NULL, 0);
    j_root_push(s, &x);
    j_root_push(s, &t2);
    j_root_push(s, &w2);
    j_root_push(s, &r);
    CHECK_C(j_task_start(s, t2) == JR_OK);
    CHECK_C(j_task_start(s, w2) == JR_OK);
    CHECK_C(j_task_start(s, r) == JR_OK);
    CHECK_C(j_task_drive(s).as.ptr == t2.as.ptr);
    CHECK_C(j_task_state(s, t2) == JT_WAITING);
    CHECK_C(j_task_state(s, x) == JT_READY);
    CHECK_C(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK_C(j_task_state(s, w2) == JT_WAITING);
    CHECK_C(rnf_task_raw(t2)->waiter_len == 1 &&
            rnf_task_raw(t2)->waiters[0].as.ptr == w2.as.ptr);
    CHECK_C(s->tasks.len == 2 &&
            s->tasks.items[0].as.ptr == r.as.ptr &&
            s->tasks.items[1].as.ptr == x.as.ptr);

    /* Inside r's active slice, the callback cancels the WAITING t2. */
    g_cancel_target = t2;
    g_cancel_rc = JR_OK;
    CHECK_C(j_task_drive(s).as.ptr == r.as.ptr);
    CHECK_C(g_cancel_rc == JR_OK);
    CHECK_C(j_task_state(s, r) == JT_COMPLETED);
    CHECK_C(j_task_state(s, t2) == JT_CANCELLED);
    CHECK_C(j_task_state(s, w2) == JT_READY);
    CHECK_C(rnf_task_raw(w2)->resume_kind == JTRK_ERROR);
    CHECK_C(rnf_task_raw(w2)->resume_error == JR_ERR_CANCELLED);
    CHECK_C(rnf_task_raw(t2)->waiters == NULL &&
            rnf_task_raw(t2)->waiter_len == 0);
    CHECK_C(s->tasks.len == 2 &&
            s->tasks.items[0].as.ptr == x.as.ptr &&
            s->tasks.items[1].as.ptr == w2.as.ptr);
    JValue rr = rnf_sentinel();
    CHECK_C(j_task_result(s, r, &rr) == JR_OK);
    CHECK_C(rr.tag == JV_BOOL && rr.as.b == true);

    /* W2's CANCELLED delivery skips its guard handler.  X is at the FIFO
     * head and yields to the tail first. */
    elog_reset();
    CHECK_C(j_task_drive(s).as.ptr == x.as.ptr); /* yield */
    CHECK_C(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK_C(j_task_state(s, w2) == JT_FAILED);
    CHECK_C(rnf_task_raw(w2)->error == JR_ERR_CANCELLED);
    CHECK_C(g_elog_len == 0);
    /* X still completes normally afterwards. */
    CHECK_C(j_task_drive(s).as.ptr == x.as.ptr); /* complete */
    CHECK_C(j_task_state(s, x) == JT_COMPLETED);
    CHECK_C(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
}

/* ---- RN-F-P-23 (abort class): drive/await inside an active run ---- */

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JNativeFn cb = NULL;
    if (strcmp(mode, "drive-in-run") == 0) {
        cb = native_drive_in_run;
    } else if (strcmp(mode, "await-in-run") == 0) {
        cb = native_await_in_run;
    } else {
        j_rt_free(s);
        exit(0);
    }
    JValue nf = rnf_native(s, "reenter-e", 0, cb);
    JValue k[1];
    k[0] = nf;
    uint32_t code[3] = {rnf_u(JO_LOAD_CONST, 0), rnf_u(JO_CALL, 0),
                        rnf_u(JO_RET, 0)};
    JValue fn = rnf_fn(s, "reenter-e-caller", 0, 0, k, 1, code, 3);
    JValue t = rnf_task_new(s, fn, NULL, 0);
    CHECK_C(j_task_start(s, t) == JR_OK);
    (void)j_task_drive(s); /* must abort inside the native callback */
    j_rt_free(s);
    exit(0);
}

static void test_abort_cases(const char* argv0) {
    static const char* const modes[] = {"drive-in-run", "await-in-run"};
    rnf_expect_aborts(argv0, modes, sizeof modes / sizeof modes[0],
                      "active-run boundary");
    printf("abort_cases: OK (%zu modes)\n",
           sizeof modes / sizeof modes[0]);
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc > 1) {
        abort_child_mode(argv[1]);
        return 0;
    }
    test_n01_await_bad_tag();
    test_n02_await_underflow();
    test_n03_direct_run_bad_state();
    test_n04_deadlock_cycles();
    test_n05_validation();
    test_n06_host_await_deadlock();
    test_n07_cancel_waiting_order();
    test_n08_cancel_bounds();
    test_p20_cancel_consequences();
    test_p21_terminal_idempotence();
    test_p22_host_await_loop();
    test_p23_active_run_boundary();
    test_abort_cases(argv[0]);
    return rnf_report("test_rnf_error");
}
