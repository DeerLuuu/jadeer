/* Independent verification: RN-D GC integration 鈥?rooted throwable families,
 * stress-mode runs, pending exception / suspended return roots, reference
 * cycles and destroy/churn.
 *
 * Contract: docs/RUNTIME_NATIVE_EXCEPTIONS_CONTRACT.md section 7 and matrix
 * rows RN-D-P-GC1..GC5. Built on the public API, with the frozen JVm layout
 * inspected only to confirm teardown of pending buffers. */
#include "rnd_check.h"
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

static void expect_vm_idle(JState* s) {
    JVm* vm = &s->vm;
    CHECK_C(vm->frame_len == 0);
    CHECK_C(vm->stack_len == 0);
    CHECK_C(vm->running == false);
    CHECK_C(vm->stack_root == 0 && vm->ex_root == 0 && vm->ret_root == 0);
    CHECK_C(vm->scan_frame == 0 && vm->scan_entry == 0 && vm->scan_ip == 0);
}

/* ---- Shared GC event log / callbacks ---- */

static char g_log[64];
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

static JResult cb_gc_mark(JState* s, const JValue* args, size_t argc,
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

static JValue g_gc_cls;
static uintptr_t g_gc_created_ptr = 0;
static size_t g_gc_bridge_calls = 0;
static size_t g_gc_return_calls = 0;
static size_t g_gc_alloc_calls = 0;

/* Bridge callback: creates message + throwable inside the callback, then
 * throws by JR_ERR_THROWN. Does NOT store the throwable in a rooted slot. */
static JResult cb_gc_bridge_fresh(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    JValue msg;
    CHECK(j_string_new(s, "pending-ex", 10, &msg) == JR_OK);
    JValue t = j_throwable_new(s, g_gc_cls, msg, j_value_null());
    g_gc_created_ptr = (uintptr_t)t.as.ptr;
    g_gc_bridge_calls++;
    *out = t;
    return JR_ERR_THROWN;
}

/* Ordinary (JR_OK) callback returning a fresh throwable to the caller. */
static JResult cb_gc_return_fresh(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    JValue msg;
    CHECK(j_string_new(s, "return-root", 11, &msg) == JR_OK);
    JValue t = j_throwable_new(s, g_gc_cls, msg, j_value_null());
    g_gc_created_ptr = (uintptr_t)t.as.ptr;
    g_gc_return_calls++;
    *out = t;
    return JR_OK;
}

/* Allocates repeatedly so that gc stress performs many collections while a
 * pending exception / suspended return is held only by the VM roots. */
static JResult cb_gc_alloc_many(JState* s, const JValue* args, size_t argc,
                                JValue* out) {
    (void)args;
    (void)argc;
    g_gc_alloc_calls++;
    for (int i = 0; i < 8; ++i) {
        JValue str;
        CHECK(j_string_new(s, "gc-churn-bytes", 14, &str) == JR_OK);
        JValue arr = j_array_new(s);
        j_array_push(s, arr, str);
    }
    *out = j_value_null();
    return JR_OK;
}

/* Used by GC2: bridge that both allocates inside the callback and stores the
 * produced throwable in a *rooted host-global* slot for identity checks. */
static JValue g_gc_out;

static JResult cb_gc_bridge_stored(JState* s, const JValue* args, size_t argc,
                                   JValue* out) {
    (void)args;
    (void)argc;
    JValue msg;
    CHECK(j_string_new(s, "stress-bridge", 13, &msg) == JR_OK);
    JValue t = j_throwable_new(s, g_gc_cls, msg, j_value_null());
    g_gc_out = t;
    g_gc_bridge_calls++;
    *out = t;
    return JR_ERR_THROWN;
}

/* ---- RN-D-P-GC1: rooted family survives stress; unrooted state is freed ---- */

static void test_gc1_root_rule(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* No collection happens during setup (stress off, no explicit collect). */
    JValue base = rnd_class(s, "GcBaseErr", j_value_null());
    JValue sub = rnd_class(s, "GcSubErr", base);
    JValue msg = rnd_strz(s, "gc1-message");
    JValue cause_msg = rnd_strz(s, "gc1-cause");
    JValue cause = j_throwable_new(s, base, cause_msg, j_value_null());
    JValue t = j_throwable_new(s, sub, msg, cause);
    JValue keep = t;
    j_root_push(s, &keep); /* the ONLY root: class/message/cause are not rooted */

    const void* cls_ptr = sub.as.ptr;
    const void* msg_ptr = msg.as.ptr;
    const void* cause_ptr = cause.as.ptr;
    const void* cause_cls_ptr = base.as.ptr;

    j_gc_set_stress(s, true);
    for (int i = 0; i < 60; ++i) {
        JValue arr = j_array_new(s);
        j_array_push(s, arr, keep);
        if ((i % 7) == 0) j_gc_collect(s);
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);

    /* Every family object is still alive and readable through the throwable. */
    CHECK_C(j_value_is_throwable(keep));
    CHECK_C(j_throwable_class(s, keep).as.ptr == cls_ptr);
    CHECK_C(j_throwable_message(s, keep).as.ptr == msg_ptr);
    CHECK_C(j_throwable_cause(s, keep).as.ptr == cause_ptr);
    CHECK_C(j_string_len(s, j_throwable_message(s, keep)) == 11);
    CHECK_C(memcmp(j_string_data(s, j_throwable_message(s, keep)),
                   "gc1-message", 11) == 0);

    JValue kc = j_throwable_cause(s, keep);
    CHECK_C(j_throwable_class(s, kc).as.ptr == cause_cls_ptr);
    CHECK_C(j_string_len(s, j_throwable_message(s, kc)) == 9);
    CHECK_C(memcmp(j_string_data(s, j_throwable_message(s, kc)),
                   "gc1-cause", 9) == 0);

    /* Class and base class names (owned by the class objects) survived too. */
    JValue sub_name = j_class_name(s, j_throwable_class(s, keep));
    CHECK_C(sub_name.tag == JV_STRING);
    CHECK_C(j_string_len(s, sub_name) == 8);
    CHECK_C(memcmp(j_string_data(s, sub_name), "GcSubErr", 8) == 0);
    JValue base_name = j_class_name(s, j_throwable_class(s, kc));
    CHECK_C(base_name.tag == JV_STRING);
    CHECK_C(j_string_len(s, base_name) == 9);
    CHECK_C(memcmp(j_string_data(s, base_name), "GcBaseErr", 9) == 0);

    /* Dropping the single root makes the whole family collectable. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-GC2: stress-mode runs (const-pool throw + bridge allocation) ---- */

static void test_gc2_stress_runs(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "StressErr", j_value_null());
    g_gc_cls = base;
    g_gc_out = j_value_null();
    j_root_push(s, &g_gc_cls);
    j_root_push(s, &g_gc_out);

    JValue cause = j_throwable_new(s, base, rnd_strz(s, "stress-cause"),
                                   j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "const-pool-ex"),
                                cause);
    JValue markfn = rnd_native(s, "mark", 1, cb_gc_mark);
    JValue bridge = rnd_native(s, "bridgeStored", 0, cb_gc_bridge_stored);

    /* P: constant-pool throwable -> FINALLY (mark 'F') -> outer EXCEPT returns
     *    the same handle after marking 'E'. */
    JValue pk[5];
    pk[0] = ex;
    pk[1] = markfn;
    pk[2] = j_value_float((double)(unsigned char)'F');
    pk[3] = j_value_float((double)(unsigned char)'E');
    pk[4] = base;
    uint32_t pcode[17];
    pcode[0] = rnd_u(JO_LOAD_CONST, 0);
    pcode[1] = rnd_u(JO_THROW, 0);
    pcode[2] = rnd_u(JO_NOP, 0);
    pcode[3] = rnd_u(JO_NOP, 0);
    pcode[4] = rnd_u(JO_LOAD_CONST, 1);
    pcode[5] = rnd_u(JO_LOAD_CONST, 2); /* 'F' */
    pcode[6] = rnd_u(JO_CALL, 1);
    pcode[7] = rnd_u(JO_POP, 0);
    pcode[8] = rnd_u(JO_END_FINALLY, 0);
    pcode[9] = rnd_u(JO_NOP, 0);
    pcode[10] = rnd_u(JO_STORE_LOCAL, 0);
    pcode[11] = rnd_u(JO_LOAD_CONST, 1);
    pcode[12] = rnd_u(JO_LOAD_CONST, 3); /* 'E' */
    pcode[13] = rnd_u(JO_CALL, 1);
    pcode[14] = rnd_u(JO_POP, 0);
    pcode[15] = rnd_u(JO_LOAD_LOCAL, 0);
    pcode[16] = rnd_u(JO_RET, 0);
    JValue pfn = rnd_fn(s, "stressConstThrow", 0, 1, pk, 5, pcode, 17);
    JVmExEntry pe[2];
    pe[0] = rnd_ex(0, 2, 4, JVX_FINALLY, 0);
    pe[1] = rnd_ex(0, 2, 10, JVX_EXCEPT, 4);
    j_vm_function_set_ex_table(s, pfn, pe, 2);

    /* B: native bridge allocates a string + throwable inside the callback. */
    JValue bk[2];
    bk[0] = bridge;
    bk[1] = base;
    uint32_t bcode[4];
    bcode[0] = rnd_u(JO_LOAD_CONST, 0);
    bcode[1] = rnd_u(JO_CALL, 0);
    bcode[2] = rnd_u(JO_NOP, 0);
    bcode[3] = rnd_u(JO_RET, 0); /* EXCEPT handler returns the throwable */
    JValue bfn = rnd_fn(s, "stressBridge", 0, 0, bk, 2, bcode, 4);
    JVmExEntry be = rnd_ex(0, 2, 3, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, bfn, &be, 1);

    j_root_push(s, &pfn);
    j_root_push(s, &bfn);
    j_root_push(s, &ex);

    j_gc_set_stress(s, true);

    /* Bridge runs: every string/throwable allocation inside the callback
     * triggers a stress collection while the VM stack and constants are live. */
    for (int i = 0; i < 4; ++i) {
        g_gc_out = j_value_null();
        g_gc_bridge_calls = 0;
        JValue out = sentinel_value();
        CHECK_C(j_vm_run(s, bfn, NULL, 0, &out) == JR_OK);
        CHECK_C(g_gc_bridge_calls == 1);
        CHECK_C(j_value_is_throwable(out));
        CHECK_C(out.as.ptr == g_gc_out.as.ptr);
        CHECK_C(j_throwable_class(s, out).as.ptr == base.as.ptr);
        JValue m = j_throwable_message(s, out);
        CHECK_C(m.tag == JV_STRING && j_string_len(s, m) == 13);
        CHECK_C(memcmp(j_string_data(s, m), "stress-bridge", 13) == 0);
        expect_vm_idle(s);
    }

    /* The constant-pool throwable must have survived all those stress
     * collections (it is reachable through the rooted bytecode function). */
    for (int i = 0; i < 4; ++i) {
        log_reset();
        JValue out = sentinel_value();
        CHECK_C(j_vm_run(s, pfn, NULL, 0, &out) == JR_OK);
        log_expect("FE");
        CHECK_C(j_value_is_throwable(out));
        CHECK_C(out.as.ptr == ex.as.ptr);
        CHECK_C(j_throwable_cause(s, out).as.ptr == cause.as.ptr);
        expect_vm_idle(s);
    }

    j_gc_set_stress(s, false);

    j_root_restore(s, mark);
    g_gc_cls = j_value_null();
    g_gc_out = j_value_null();
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-GC3: pending exception root and suspended return root ---- */

static void test_gc3_pending_exception_root(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "PendingErr", j_value_null());
    g_gc_cls = base;
    j_root_push(s, &g_gc_cls);
    JValue bridge = rnd_native(s, "bridgeFresh", 0, cb_gc_bridge_fresh);
    JValue allocmany = rnd_native(s, "allocMany", 0, cb_gc_alloc_many);
    JValue markfn = rnd_native(s, "mark", 1, cb_gc_mark);
    JValue k[5];
    k[0] = bridge;
    k[1] = allocmany;
    k[2] = markfn;
    k[3] = j_value_float((double)(unsigned char)'F');
    k[4] = base;

    uint32_t code[16];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_CALL, 0); /* bridge throws a fresh throwable */
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_NOP, 0);
    code[4] = rnd_u(JO_LOAD_CONST, 1); /* finally handler: allocate under stress */
    code[5] = rnd_u(JO_CALL, 0);
    code[6] = rnd_u(JO_POP, 0);
    code[7] = rnd_u(JO_LOAD_CONST, 2);
    code[8] = rnd_u(JO_LOAD_CONST, 3); /* 'F' */
    code[9] = rnd_u(JO_CALL, 1);
    code[10] = rnd_u(JO_POP, 0);
    code[11] = rnd_u(JO_END_FINALLY, 0);
    code[12] = rnd_u(JO_NOP, 0);
    code[13] = rnd_u(JO_STORE_LOCAL, 0); /* outer EXCEPT handler */
    code[14] = rnd_u(JO_LOAD_LOCAL, 0);
    code[15] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "pendingExRoot", 0, 1, k, 5, code, 16);
    JVmExEntry e[2];
    e[0] = rnd_ex(0, 2, 4, JVX_FINALLY, 0);
    e[1] = rnd_ex(0, 2, 13, JVX_EXCEPT, 4);
    j_vm_function_set_ex_table(s, fn, e, 2);
    j_root_push(s, &fn);

    j_gc_set_stress(s, true);
    log_reset();
    g_gc_created_ptr = 0;
    g_gc_bridge_calls = 0;
    g_gc_alloc_calls = 0;
    JValue out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK_C(g_gc_bridge_calls == 1);
    CHECK_C(g_gc_alloc_calls == 1); /* many stress collections happened here */
    log_expect("F");
    CHECK_C(j_value_is_throwable(out));
    CHECK_C((uintptr_t)out.as.ptr == g_gc_created_ptr);
    CHECK_C(j_throwable_class(s, out).as.ptr == base.as.ptr);
    {
        JValue m = j_throwable_message(s, out);
        CHECK_C(m.tag == JV_STRING && j_string_len(s, m) == 10);
        CHECK_C(memcmp(j_string_data(s, m), "pending-ex", 10) == 0);
    }
    expect_vm_idle(s);
    j_gc_set_stress(s, false);

    j_root_restore(s, mark);
    g_gc_cls = j_value_null();
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_gc3_pending_return_root(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "PendingRetErr", j_value_null());
    g_gc_cls = base;
    j_root_push(s, &g_gc_cls);
    JValue retfn = rnd_native(s, "returnFresh", 0, cb_gc_return_fresh);
    JValue allocmany = rnd_native(s, "allocMany", 0, cb_gc_alloc_many);
    JValue markfn = rnd_native(s, "mark", 1, cb_gc_mark);
    JValue k[4];
    k[0] = retfn;
    k[1] = allocmany;
    k[2] = markfn;
    k[3] = j_value_float((double)(unsigned char)'F');

    uint32_t code[15];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_CALL, 0); /* callback returns a fresh throwable */
    code[2] = rnd_u(JO_RET, 0);  /* suspended by FINALLY [0,3) */
    code[3] = rnd_u(JO_LOAD_CONST, 1); /* finally handler: allocate under stress */
    code[4] = rnd_u(JO_CALL, 0);
    code[5] = rnd_u(JO_POP, 0);
    code[6] = rnd_u(JO_LOAD_CONST, 2);
    code[7] = rnd_u(JO_LOAD_CONST, 3); /* 'F' */
    code[8] = rnd_u(JO_CALL, 1);
    code[9] = rnd_u(JO_POP, 0);
    code[10] = rnd_u(JO_END_FINALLY, 0);
    code[11] = rnd_u(JO_NOP, 0);
    code[12] = rnd_u(JO_LOAD_NULL, 0);
    code[13] = rnd_u(JO_RET, 0);
    code[14] = rnd_u(JO_NOP, 0);
    JValue fn = rnd_fn(s, "pendingRetRoot", 0, 0, k, 4, code, 15);
    JVmExEntry e = rnd_ex(0, 3, 3, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, &e, 1);
    j_root_push(s, &fn);

    j_gc_set_stress(s, true);
    log_reset();
    g_gc_created_ptr = 0;
    g_gc_return_calls = 0;
    g_gc_alloc_calls = 0;
    JValue out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK_C(g_gc_return_calls == 1);
    CHECK_C(g_gc_alloc_calls == 1);
    log_expect("F");
    CHECK_C(j_value_is_throwable(out));
    CHECK_C((uintptr_t)out.as.ptr == g_gc_created_ptr);
    CHECK_C(j_throwable_class(s, out).as.ptr == base.as.ptr);
    {
        JValue m = j_throwable_message(s, out);
        CHECK_C(m.tag == JV_STRING && j_string_len(s, m) == 11);
        CHECK_C(memcmp(j_string_data(s, m), "return-root", 11) == 0);
    }
    expect_vm_idle(s);
    j_gc_set_stress(s, false);

    j_root_restore(s, mark);
    g_gc_cls = j_value_null();
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-GC4: cycles through a throwable are collectable, idempotent ---- */

static void test_gc4_cycle(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark0 = j_root_mark(s);

    JValue err_base = rnd_class(s, "CycleBaseErr", j_value_null());
    j_root_push(s, &err_base);
    JValue err_cls = rnd_class(s, "CycleMidErr", err_base);
    j_root_push(s, &err_cls);
    JValue holder_cls;
    {
        JValue fname = rnd_strz(s, "f");
        holder_cls = j_class_new(s, rnd_strz(s, "CycleHolder"),
                                 j_value_null(), &fname, 1);
        j_root_push(s, &holder_cls);
    }
    size_t class_depth = j_root_mark(s);
    size_t base_count = j_gc_object_count(s);

    /* Constructible cycle with a throwable: obj.f -> arr; arr[0] -> T;
     * arr[1] -> obj. T.cls/message/cause are GC children of T and only
     * reachable through the cycle.
     *
     * NOTE on RN-D-P-GC4's matrix example "T.cause -> obj": the public
     * constructor j_throwable_new rejects any non-throwable cause (contract
     * 2.2.3/2.4), so that literal edge cannot be constructed with the public
     * API. The back-edge is therefore provided by the mutable array, which
     * still puts the throwable inside an unreachable cycle and exercises
     * the OBJ_THROWABLE mark of cls/message/cause. */
    JValue msg = rnd_strz(s, "cycle-msg");
    JValue cause_msg = rnd_strz(s, "cause-msg");
    JValue cause = j_throwable_new(s, err_base, cause_msg, j_value_null());
    JValue obj = j_object_new(s, holder_cls);
    JValue arr = j_array_new(s);
    JValue t = j_throwable_new(s, err_cls, msg, cause);
    j_object_set(s, obj, 0, arr);
    j_array_push(s, arr, t);
    j_array_push(s, arr, obj);
    size_t cyclic_count = base_count + 6; /* msg, cause_msg, cause, obj, arr, t */
    CHECK_C(j_gc_object_count(s) == cyclic_count);

    /* T is rooted, so its cls/message/cause family is marked. obj and arr
     * are a two-object cycle that only T points into (a throwable cannot
     * point back at them through the public API): once T is still alive but
     * obj/arr have no root, the cycle must be reclaimed anyway. */
    JValue keep = t;
    j_root_push(s, &keep);
    j_gc_collect(s);
    size_t survivors = base_count + 4; /* msg, cause_msg, cause, t */
    CHECK_C(j_gc_object_count(s) == survivors);
    for (int i = 0; i < 6; ++i) {
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == survivors);
        CHECK_C(j_value_is_throwable(keep));
        CHECK_C(j_throwable_class(s, keep).as.ptr == err_cls.as.ptr);
        JValue m = j_throwable_message(s, keep);
        CHECK_C(m.tag == JV_STRING && m.as.ptr == msg.as.ptr);
        CHECK_C(j_string_len(s, m) == 9);
        CHECK_C(memcmp(j_string_data(s, m), "cycle-msg", 9) == 0);
        JValue c = j_throwable_cause(s, keep);
        CHECK_C(c.tag == JV_OBJECT && c.as.ptr == cause.as.ptr);
        JValue cm = j_throwable_message(s, c);
        CHECK_C(cm.tag == JV_STRING && cm.as.ptr == cause_msg.as.ptr);
        CHECK_C(j_string_len(s, cm) == 9);
        CHECK_C(memcmp(j_string_data(s, cm), "cause-msg", 9) == 0);
    }

    /* Drop the last external root: the throwable family is reclaimed too. */
    j_root_restore(s, class_depth);
    for (int i = 0; i < 6; ++i) {
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == base_count);
    }

    j_root_restore(s, mark0);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-GC5: 5000-round churn, destroy and j_rt_free ---- */

static void test_gc5_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = rnd_class(s, "ChurnErr", j_value_null());
    j_root_push(s, &cls);

    /* fn(ex): THROW at unit 1 caught by a wildcard EXCEPT at unit 3 whose
     * handler is a bare RET, returning the exception operand unchanged. */
    JValue k[2];
    k[0] = j_value_null(); /* ex filled per iteration via set_const */
    k[1] = j_value_null(); /* wildcard class slot */
    uint32_t code[4];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_THROW, 0);
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "churnthrow", 0, 0, k, 2, code, 4);
    JVmExEntry e = rnd_ex(0, 2, 3, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, fn, &e, 1);
    j_root_push(s, &fn);
    size_t baseline = j_gc_object_count(s);
    CHECK_C(j_vm_validate(s, fn) == JR_OK);
    CHECK_C(j_gc_object_count(s) == baseline);

    for (int i = 0; i < 5000; ++i) {
        size_t m = j_root_mark(s);
        JValue msg;
        CHECK(j_string_new(s, "churn-msg", 9, &msg) == JR_OK);
        JValue t = j_throwable_new(s, cls, msg, j_value_null());
        j_root_push(s, &t);
        j_vm_function_set_const(s, fn, 0, t);
        JValue out = sentinel_value();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == t.as.ptr);
        /* Break every reference (root and constant pool) before collecting. */
        j_vm_function_set_const(s, fn, 0, j_value_null());
        j_root_restore(s, m);
        if (i >= 4800) {
            if (i == 4800) j_gc_set_stress(s, true);
        }
        j_gc_collect(s);
        if (j_gc_object_count(s) != baseline) {
            fprintf(stderr, "churn leak at round %d: count=%zu baseline=%zu\n",
                    i, j_gc_object_count(s), baseline);
            CHECK(false);
        }
        g_checks++;
    }
    if (j_gc_object_count(s) != baseline) {
        j_gc_set_stress(s, false);
        CHECK_C(j_gc_object_count(s) == baseline);
    }
    g_checks++;
    j_gc_set_stress(s, false);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);

    /* Destroy-path check: free a runtime that still owns a throwable chain
     * without any prior collection (no extra malloc buffer / double free). */
    {
        JState* s2 = j_rt_new();
        CHECK(s2 != NULL);
        JValue c2 = rnd_class(s2, "FreeErr", j_value_null());
        JValue m2 = rnd_strz(s2, "free-me");
        JValue a2 = j_throwable_new(s2, c2, m2, j_value_null());
        JValue b2 = j_throwable_new(s2, c2, m2, a2);
        CHECK(j_value_is_throwable(b2));
        j_rt_free(s2); /* destructor path for OBJ_THROWABLE with live cause */
    }
    printf("churn: 5000 rounds OK\n");
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_gc1_root_rule();
    test_gc2_stress_runs();
    test_gc3_pending_exception_root();
    test_gc3_pending_return_root();
    test_gc4_cycle();
    test_gc5_churn();
    return rnd_report("test_rnd_gc");
}
