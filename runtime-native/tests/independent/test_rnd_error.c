/* Independent verification: RN-D error boundary (VM internal errors never
 * consult exception tables), native bridge JR_ERR_THROWN, direct-call
 * pass-through, limits (consume-time slot overflow, depth boundary) and the
 * consumption-time class-slot recheck.
 *
 * Contract: docs/RUNTIME_NATIVE_EXCEPTIONS_CONTRACT.md sections 5.9/5.11/
 * 5.12/5.13/6 and matrix rows RN-D-P-26..30, RN-D-N-07..11.
 * Built on the public API; VM state is checked white-box where frozen. */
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

static void expect_untouched(JValue out, JValue sentinel) {
    CHECK_C(out.tag == sentinel.tag);
    CHECK_C(out.as.f == sentinel.as.f);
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

/* ---- Shared native callbacks ---- */

static size_t g_handler_hits = 0;

static JResult cb_handler_probe(JState* s, const JValue* args, size_t argc,
                                JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    g_handler_hits++;
    *out = j_value_null();
    return JR_OK;
}

static JResult cb_range(JState* s, const JValue* args, size_t argc,
                        JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    (void)out; /* non-THROWN failures must not be read */
    return JR_ERR_RANGE;
}

/* Bridge callback that constructs a fresh throwable inside the callback. */
static JValue g_br_cls;
static JValue g_br_out;
static size_t g_br_calls = 0;

static JResult cb_bridge_throw(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    (void)args;
    (void)argc;
    JValue msg;
    CHECK(j_string_new(s, "from-bridge", 11, &msg) == JR_OK);
    JValue t = j_throwable_new(s, g_br_cls, msg, j_value_null());
    g_br_out = t;
    g_br_calls++;
    *out = t;
    return JR_ERR_THROWN;
}

static JResult cb_bridge_null(JState* s, const JValue* args, size_t argc,
                              JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    (void)out; /* deliberately leave *out as the VM-initialized JV_NULL */
    g_br_calls++;
    return JR_ERR_THROWN;
}

static JResult cb_bridge_float(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_float(2.5);
    g_br_calls++;
    return JR_ERR_THROWN;
}

/* Shrinks max_stack_slots to the entry frame body (1 slot) and then returns
 * JR_ERR_THROWN, so the EXCEPT consumer's push must overflow. */
static JResult cb_narrow_throw(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    (void)args;
    (void)argc;
    j_vm_set_limits(s, 0, 0, 1);
    JValue msg;
    CHECK(j_string_new(s, "narrow", 6, &msg) == JR_OK);
    *out = j_throwable_new(s, g_br_cls, msg, j_value_null());
    g_br_calls++;
    return JR_ERR_THROWN;
}

static size_t g_depth_probe_frames = 0;
static size_t g_depth_probe_calls = 0;

static JResult cb_depth_probe(JState* s, const JValue* args, size_t argc,
                              JValue* out) {
    (void)args;
    (void)argc;
    g_depth_probe_calls++;
    g_depth_probe_frames = s->vm.frame_len;
    *out = j_value_null();
    return JR_OK;
}

/* Appends a guarded handler to a main program. The last two constants must
 * be cb_handler_probe and JV_NULL (wildcard class). Two table entries, a
 * FINALLY then an EXCEPT wildcard, both cover [0, main_len) and share the
 * handler appended after the main code. If any VM-0 internal error wrongly
 * dispatched, g_handler_hits would become non-zero. */
static JValue guarded_fn(JState* s, const char* name, size_t local_count,
                         const JValue* k, size_t total_consts,
                         const uint32_t* main_code, size_t main_len) {
    uint32_t code[64];
    CHECK(main_len + 4 <= 64);
    for (size_t i = 0; i < main_len; ++i) code[i] = main_code[i];
    size_t h = main_len;
    code[h + 0] = rnd_u(JO_LOAD_CONST, (uint32_t)(total_consts - 2));
    code[h + 1] = rnd_u(JO_CALL, 0);
    code[h + 2] = rnd_u(JO_POP, 0);
    code[h + 3] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, name, 0, local_count, k, total_consts, code,
                       main_len + 4);
    JVmExEntry e[2];
    e[0] = rnd_ex(0, (uint32_t)main_len, (uint32_t)h, JVX_FINALLY, 0);
    e[1] = rnd_ex(0, (uint32_t)main_len, (uint32_t)h, JVX_EXCEPT,
                  (uint32_t)(total_consts - 1));
    j_vm_function_set_ex_table(s, fn, e, 2);
    return fn;
}

/* ---- RN-D-P-26: native bridge throws, caller's EXCEPT catches ---- */

static void test_bridge_caught(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    g_br_cls = rnd_class(s, "BridgeErr", j_value_null());
    g_br_out = j_value_null();
    j_root_push(s, &g_br_cls);
    j_root_push(s, &g_br_out);

    JValue bridge = rnd_native(s, "bridge", 0, cb_bridge_throw);
    JValue k[2];
    k[0] = bridge;
    k[1] = g_br_cls;
    uint32_t code[4];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_CALL, 0); /* CALL unit 1: covered */
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_RET, 0);  /* handler returns the exception operand */
    JValue fn = rnd_fn(s, "bridgecatch", 0, 0, k, 2, code, 4);
    JVmExEntry e = rnd_ex(0, 2, 3, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, fn, &e, 1);

    g_br_calls = 0;
    g_br_out = j_value_null();
    JValue out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK_C(g_br_calls == 1);
    CHECK_C(j_value_is_throwable(out));
    CHECK_C(out.as.ptr == g_br_out.as.ptr);
    CHECK_C(j_throwable_class(s, out).as.ptr == g_br_cls.as.ptr);
    {
        JValue m = j_throwable_message(s, out);
        CHECK_C(m.tag == JV_STRING);
        CHECK_C(j_string_len(s, m) == 11);
        CHECK_C(memcmp(j_string_data(s, m), "from-bridge", 11) == 0);
    }
    expect_vm_idle(s);

    /* A direct C-layer call of the same callback only passes the code
     * through: no VM dispatch and no conversion (RN-D-P-29, first half). */
    {
        JValue first_out = g_br_out;
        JValue direct = sentinel_value();
        JResult rc = j_function_call(s, bridge, NULL, 0, &direct);
        CHECK_C(rc == JR_ERR_THROWN);
        CHECK_C(direct.tag == JV_OBJECT && direct.as.ptr != first_out.as.ptr);
        CHECK_C(direct.as.ptr == g_br_out.as.ptr);
        CHECK_C(g_br_calls == 2);
        CHECK_C(s->vm.frame_len == 0 && s->vm.running == false);
    }
    {
        JValue callable = j_callable_from_function(s, bridge);
        JValue direct = sentinel_value();
        JResult rc = j_callable_call(s, callable, NULL, 0, &direct);
        CHECK_C(rc == JR_ERR_THROWN);
        CHECK_C(direct.as.ptr == g_br_out.as.ptr);
        CHECK_C(g_br_calls == 3);
        CHECK_C(s->vm.frame_len == 0 && s->vm.running == false);
    }
    /* Non-THROWN native failure codes are ordinary pass-through errors. */
    {
        JValue range = rnd_native(s, "range", 0, cb_range);
        JValue direct = sentinel_value();
        CHECK_C(j_function_call(s, range, NULL, 0, &direct) == JR_ERR_RANGE);
    }

    j_root_restore(s, mark);
    g_br_cls = j_value_null();
    g_br_out = j_value_null();
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-27: uncaught bridge throw, origin is the CALL unit ---- */

static void test_bridge_uncaught(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    g_br_cls = rnd_class(s, "BridgeErr", j_value_null());
    g_br_out = j_value_null();
    j_root_push(s, &g_br_cls);
    j_root_push(s, &g_br_out);

    JValue bridge = rnd_native(s, "bridge", 0, cb_bridge_throw);
    j_root_push(s, &bridge);
    JValue k[1];
    k[0] = bridge;
    uint32_t code[4];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_CALL, 0); /* origin unit 1 */
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "bridgeuncaught", 0, 0, k, 1, code, 4);
    uint32_t lines[4] = {10, 20, 30, 40};
    j_vm_function_set_line_table(s, fn, lines);
    j_root_push(s, &fn);

    g_br_calls = 0;
    g_br_out = j_value_null();
    JValue out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
    CHECK_C(g_br_calls == 1);
    CHECK_C(j_value_is_throwable(out));
    CHECK_C(out.as.ptr == g_br_out.as.ptr);
    expect_error(s, JR_ERR_UNCAUGHT, fn, 1, 20);
    expect_vm_idle(s);

    /* The CALL frame is the origin even when it is a nested callee. */
    {
        JValue kk[1];
        kk[0] = bridge;
        uint32_t midcode[4];
        midcode[0] = rnd_u(JO_LOAD_CONST, 0);
        midcode[1] = rnd_u(JO_CALL, 0);
        midcode[2] = rnd_u(JO_NOP, 0);
        midcode[3] = rnd_u(JO_RET, 0);
        JValue mid = rnd_fn(s, "bridgeMid", 0, 0, kk, 1, midcode, 4);
        uint32_t midlines[4] = {5, 6, 7, 8};
        j_vm_function_set_line_table(s, mid, midlines);
        j_root_push(s, &mid);
        JValue tk[1];
        tk[0] = mid;
        uint32_t topcode[3];
        topcode[0] = rnd_u(JO_LOAD_CONST, 0);
        topcode[1] = rnd_u(JO_CALL, 0);
        topcode[2] = rnd_u(JO_RET, 0);
        JValue top = rnd_fn(s, "bridgeTop", 0, 0, tk, 1, topcode, 3);
        out = sentinel_value();
        CHECK_C(j_vm_run(s, top, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK_C(out.as.ptr == g_br_out.as.ptr);
        expect_error(s, JR_ERR_UNCAUGHT, mid, 1, 6);
        expect_vm_idle(s);
    }

    /* A simple successful run afterwards clears last_error again. */
    {
        JValue kk[1];
        kk[0] = j_value_float(3.0);
        uint32_t scode[2];
        scode[0] = rnd_u(JO_LOAD_CONST, 0);
        scode[1] = rnd_u(JO_RET, 0);
        JValue okfn = rnd_fn(s, "okafter", 0, 0, kk, 1, scode, 2);
        JValue res = sentinel_value();
        CHECK_C(j_vm_run(s, okfn, NULL, 0, &res) == JR_OK);
        CHECK_C(res.tag == JV_FLOAT && res.as.f == 3.0);
    }

    j_root_restore(s, mark);
    g_br_cls = j_value_null();
    g_br_out = j_value_null();
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-N-07: JR_ERR_THROWN with a non-throwable *out ---- */

static void expect_bad_bridge(JState* s, JValue badbridge, const char* what) {
    JValue k[5];
    k[0] = badbridge;
    k[1] = j_value_null(); /* wildcard class slot for the EXCEPT entry */
    k[2] = j_value_null();
    k[3] = j_value_null();
    k[4] = j_value_float(1234.0);
    uint32_t code[10];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_CALL, 0); /* failing CALL unit 1 */
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_POP, 0);   /* EXCEPT handler (must not run) */
    code[4] = rnd_u(JO_LOAD_CONST, 4);
    code[5] = rnd_u(JO_RET, 0);
    code[6] = rnd_u(JO_LOAD_CONST, 4); /* FINALLY handler (must not run) */
    code[7] = rnd_u(JO_RET, 0);
    code[8] = rnd_u(JO_NOP, 0);
    code[9] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "badbridge", 0, 0, k, 5, code, 10);
    uint32_t lines[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    j_vm_function_set_line_table(s, fn, lines);
    JVmExEntry e[2];
    e[0] = rnd_ex(0, 2, 3, JVX_EXCEPT, 1);
    e[1] = rnd_ex(0, 2, 6, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, e, 2);

    JValue out = sentinel_value();
    JResult rc = j_vm_run(s, fn, NULL, 0, &out);
    if (rc != JR_ERR_BAD_TAG) {
        fprintf(stderr, "bad bridge (%s): rc=%d expected BAD_TAG\n",
                what, (int)rc);
    }
    CHECK_C(rc == JR_ERR_BAD_TAG);
    expect_untouched(out, sentinel_value());
    expect_error(s, JR_ERR_BAD_TAG, fn, 1, 2);
    expect_vm_idle(s);
}

static void test_bridge_protocol_violations(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fnull = rnd_native(s, "throwNull", 0, cb_bridge_null);
    JValue ffloat = rnd_native(s, "throwFloat", 0, cb_bridge_float);

    /* JR_ERR_THROWN with *out left as JV_NULL. */
    g_br_calls = 0;
    expect_bad_bridge(s, fnull, "out untouched (JV_NULL)");
    CHECK_C(g_br_calls == 1);

    /* JR_ERR_THROWN with *out = float. */
    g_br_calls = 0;
    expect_bad_bridge(s, ffloat, "out = float");
    CHECK_C(g_br_calls == 1);

    /* A following good catch still works (no poisoned state). */
    {
        g_br_cls = rnd_class(s, "BridgeErr", j_value_null());
        g_br_out = j_value_null();
        j_root_push(s, &g_br_cls);
        j_root_push(s, &g_br_out);
        JValue bridge = rnd_native(s, "bridgeGood", 0, cb_bridge_throw);
        JValue k[2];
        k[0] = bridge;
        k[1] = g_br_cls;
        uint32_t code[4];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_CALL, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "bridgegood2", 0, 0, k, 2, code, 4);
        JVmExEntry e = rnd_ex(0, 2, 3, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        g_br_calls = 0;
        JValue out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK_C(j_value_is_throwable(out));
        CHECK_C(out.as.ptr == g_br_out.as.ptr);
        expect_vm_idle(s);
    }

    j_root_restore(s, mark);
    g_br_cls = j_value_null();
    g_br_out = j_value_null();
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-N-08: VM-0 internal errors ignore covering exception tables ---- */

static void expect_boundary_error(JState* s, JValue fn, JResult code,
                                  size_t ip, uint32_t line) {
    JValue out = sentinel_value();
    JResult rc = j_vm_run(s, fn, NULL, 0, &out);
    CHECK_C(rc == code);
    CHECK_C(g_handler_hits == 0);
    expect_untouched(out, sentinel_value());
    expect_error(s, code, fn, ip, line);
    expect_vm_idle(s);
}

static void test_vm0_boundary(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue probe = rnd_native(s, "probe", 0, cb_handler_probe);
    g_handler_hits = 0;

    /* (1) ADD with mismatched operand types (float + string). */
    {
        JValue k[4];
        k[0] = j_value_float(1.5);
        k[1] = rnd_strz(s, "x");
        k[2] = probe;
        k[3] = j_value_null();
        uint32_t main_code[4];
        main_code[0] = rnd_u(JO_LOAD_CONST, 0);
        main_code[1] = rnd_u(JO_LOAD_CONST, 1);
        main_code[2] = rnd_u(JO_ADD, 0); /* fault unit 2 */
        main_code[3] = rnd_u(JO_RET, 0);
        JValue fn = guarded_fn(s, "baddadd", 0, k, 4, main_code, 4);
        uint32_t lines[8] = {0, 0, 66, 0, 0, 0, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        expect_boundary_error(s, fn, JR_ERR_BAD_TAG, 2, 66);
    }

    /* (2) JO_CALL with matching argc but wrong arity of a bytecode callee. */
    {
        JValue calleek[1];
        calleek[0] = j_value_float(5.0);
        uint32_t calleecode[2];
        calleecode[0] = rnd_u(JO_LOAD_LOCAL, 0);
        calleecode[1] = rnd_u(JO_RET, 0);
        JValue callee = rnd_fn(s, "needOneArg", 1, 1, calleek, 1, calleecode,
                               2);
        JValue k[3];
        k[0] = callee;
        k[1] = probe;
        k[2] = j_value_null();
        uint32_t main_code[3];
        main_code[0] = rnd_u(JO_LOAD_CONST, 0);
        main_code[1] = rnd_u(JO_CALL, 0); /* argc 0 != arity 1, unit 1 */
        main_code[2] = rnd_u(JO_RET, 0);
        JValue fn = guarded_fn(s, "badarity", 0, k, 3, main_code, 3);
        uint32_t lines[7] = {0, 44, 0, 0, 0, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        expect_boundary_error(s, fn, JR_ERR_ARITY, 1, 44);
    }

    /* (3) STEP_LIMIT inside a covering FINALLY/EXCEPT window. */
    {
        JValue k[2];
        k[0] = probe;
        k[1] = j_value_null();
        uint32_t main_code[2];
        main_code[0] = rnd_u(JO_NOP, 0);
        main_code[1] = rnd_u(JO_JUMP, 0);
        JValue fn = guarded_fn(s, "steploop", 0, k, 2, main_code, 2);
        uint32_t lines[6] = {0, 33, 0, 0, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        j_vm_set_limits(s, 3, 0, 0);
        expect_boundary_error(s, fn, JR_ERR_STEP_LIMIT, 1, 33);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* (4) Operand-slot overflow at LOAD_CONST with max_stack_slots narrowed
     *     to exactly the entry frame body (1 slot). */
    {
        JValue k[3];
        k[0] = j_value_float(1.0);
        k[1] = probe;
        k[2] = j_value_null();
        uint32_t main_code[2];
        main_code[0] = rnd_u(JO_LOAD_CONST, 0);
        main_code[1] = rnd_u(JO_RET, 0);
        JValue fn = guarded_fn(s, "slotoverflow", 0, k, 3, main_code, 2);
        uint32_t lines[6] = {55, 0, 0, 0, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        j_vm_set_limits(s, 0, 0, 1);
        expect_boundary_error(s, fn, JR_ERR_VM_STACK_OVERFLOW, 0, 55);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* (5) Call-depth overflow on a recursive callee with a covering table. */
    {
        JValue k[3];
        k[0] = j_value_null(); /* filled with the function itself below */
        k[1] = probe;
        k[2] = j_value_null();
        uint32_t main_code[3];
        main_code[0] = rnd_u(JO_LOAD_CONST, 0); /* self */
        main_code[1] = rnd_u(JO_CALL, 0);       /* failing unit 1 */
        main_code[2] = rnd_u(JO_RET, 0);
        JValue fn = guarded_fn(s, "depthrec", 0, k, 3, main_code, 3);
        j_vm_function_set_const(s, fn, 0, fn);
        uint32_t lines[7] = {0, 22, 0, 0, 0, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        j_vm_set_limits(s, 100000, 2, 0);
        expect_boundary_error(s, fn, JR_ERR_VM_STACK_OVERFLOW, 1, 22);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* (6) First-dispatch validation failure of a callee: BAD_ENCODING at the
     *     caller's CALL unit; the callee stays unvalidated. */
    {
        JValue calleek[1];
        calleek[0] = rnd_strz(s, "unused");
        uint32_t calleecode[2];
        calleecode[0] = rnd_u(JO_LOAD_NULL, 0);
        calleecode[1] = rnd_u(JO_RET, 0);
        JValue badcallee = rnd_fn(s, "badcallee", 0, 0, calleek, 1,
                                  calleecode, 2);
        JVmExEntry bad = rnd_ex(0, 1, 1, (JVmExKind)7, 0);
        j_vm_function_set_ex_table(s, badcallee, &bad, 1);
        j_root_push(s, &badcallee);
        JValue k[3];
        k[0] = badcallee;
        k[1] = probe;
        k[2] = j_value_null();
        uint32_t main_code[3];
        main_code[0] = rnd_u(JO_LOAD_CONST, 0);
        main_code[1] = rnd_u(JO_CALL, 0);
        main_code[2] = rnd_u(JO_RET, 0);
        JValue fn = guarded_fn(s, "badcalleecall", 0, k, 3, main_code, 3);
        uint32_t lines[7] = {0, 77, 0, 0, 0, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        expect_boundary_error(s, fn, JR_ERR_BAD_ENCODING, 1, 77);
        CHECK_C(!j_vm_function_is_validated(s, badcallee));
    }

    /* (7) Native pass-through failure code (JR_ERR_RANGE) inside the table. */
    {
        JValue rangefn = rnd_native(s, "range", 0, cb_range);
        JValue k[3];
        k[0] = rangefn;
        k[1] = probe;
        k[2] = j_value_null();
        uint32_t main_code[3];
        main_code[0] = rnd_u(JO_LOAD_CONST, 0);
        main_code[1] = rnd_u(JO_CALL, 0);
        main_code[2] = rnd_u(JO_RET, 0);
        JValue fn = guarded_fn(s, "rangepass", 0, k, 3, main_code, 3);
        uint32_t lines[7] = {0, 88, 0, 0, 0, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        expect_boundary_error(s, fn, JR_ERR_RANGE, 1, 88);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-N-09: consume-time push overflow ---- */

static void test_consume_slot_overflow(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    g_br_cls = rnd_class(s, "NarrowErr", j_value_null());
    g_br_out = j_value_null();
    j_root_push(s, &g_br_cls);
    j_root_push(s, &g_br_out);

    JValue narrow = rnd_native(s, "narrowThrow", 0, cb_narrow_throw);
    JValue k[2];
    k[0] = narrow;
    k[1] = g_br_cls;
    uint32_t code[4];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_CALL, 0); /* CALL unit 1; callback narrows to 1 slot */
    code[2] = rnd_u(JO_LOAD_TRUE, 0);
    code[3] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "consumeslots", 0, 0, k, 2, code, 4);
    uint32_t lines[4] = {10, 77, 30, 40};
    j_vm_function_set_line_table(s, fn, lines);
    JVmExEntry e = rnd_ex(0, 2, 2, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, fn, &e, 1);

    g_br_calls = 0;
    JValue out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
    CHECK_C(g_br_calls == 1);
    expect_untouched(out, sentinel_value());
    /* Diagnostic is {W.fn, scan_ip = CALL unit 1, line(CALL unit) = 77}. */
    expect_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 1, 77);
    expect_vm_idle(s);
    j_vm_set_limits(s, 0, 0, 0);

    /* The error was not a language exception: nothing was thrown/caught and
     * a subsequent ordinary run works with defaults restored. */
    {
        JValue okk[1];
        okk[0] = j_value_float(8.0);
        uint32_t okcode[2];
        okcode[0] = rnd_u(JO_LOAD_CONST, 0);
        okcode[1] = rnd_u(JO_RET, 0);
        JValue okfn = rnd_fn(s, "afternarrow", 0, 0, okk, 1, okcode, 2);
        JValue res = sentinel_value();
        CHECK_C(j_vm_run(s, okfn, NULL, 0, &res) == JR_OK);
        CHECK_C(res.tag == JV_FLOAT && res.as.f == 8.0);
    }

    j_root_restore(s, mark);
    g_br_cls = j_value_null();
    g_br_out = j_value_null();
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-N-10: throwable is not callable, and is not an ADD operand ---- */

static void test_throwable_not_operand(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "NotCallableErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "not-callable"),
                                j_value_null());
    JValue probe = rnd_native(s, "probe", 0, cb_handler_probe);
    g_handler_hits = 0;

    /* CALL callee = throwable handle (JV_OBJECT): BAD_TAG at CALL, no table. */
    {
        JValue k[3];
        k[0] = ex;
        k[1] = probe;
        k[2] = j_value_null();
        uint32_t main_code[3];
        main_code[0] = rnd_u(JO_LOAD_CONST, 0);
        main_code[1] = rnd_u(JO_CALL, 0);
        main_code[2] = rnd_u(JO_RET, 0);
        JValue fn = guarded_fn(s, "callthrowable", 0, k, 3, main_code, 3);
        uint32_t lines[7] = {0, 21, 0, 0, 0, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        expect_boundary_error(s, fn, JR_ERR_BAD_TAG, 1, 21);
    }

    /* ADD with a throwable operand: BAD_TAG at ADD, no table consulted. */
    {
        JValue k[4];
        k[0] = ex;
        k[1] = j_value_float(2.0);
        k[2] = probe;
        k[3] = j_value_null();
        uint32_t main_code[4];
        main_code[0] = rnd_u(JO_LOAD_CONST, 0);
        main_code[1] = rnd_u(JO_LOAD_CONST, 1);
        main_code[2] = rnd_u(JO_ADD, 0);
        main_code[3] = rnd_u(JO_RET, 0);
        JValue fn = guarded_fn(s, "addthrowable", 0, k, 4, main_code, 4);
        uint32_t lines[8] = {0, 0, 23, 0, 0, 0, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        expect_boundary_error(s, fn, JR_ERR_BAD_TAG, 2, 23);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-30: max_depth boundary with a deep throw caught at the top ---- */

static void test_depth_boundary(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "DepthErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "deep"), j_value_null());
    JValue probe = rnd_native(s, "depthprobe", 0, cb_depth_probe);

    /* rec(n): if n > 1 -> rec(n - 1), else throw ex. No exception table in
     * rec; the exception unwinds all the way to the entry frame. */
    JValue rk[3];
    rk[0] = j_value_null(); /* self, set below */
    rk[1] = j_value_float(1.0);
    rk[2] = ex;
    uint32_t rcode[14];
    rcode[0] = rnd_u(JO_LOAD_LOCAL, 0);
    rcode[1] = rnd_u(JO_LOAD_CONST, 1); /* 1.0 */
    rcode[2] = rnd_u(JO_CMP_GT, 0);     /* n > 1 ? */
    rcode[3] = rnd_u(JO_JUMP_IF_FALSE, 10);
    rcode[4] = rnd_u(JO_LOAD_CONST, 0); /* self */
    rcode[5] = rnd_u(JO_LOAD_LOCAL, 0);
    rcode[6] = rnd_u(JO_LOAD_CONST, 1);
    rcode[7] = rnd_u(JO_SUB, 0);        /* n - 1 */
    rcode[8] = rnd_u(JO_CALL, 1);
    rcode[9] = rnd_u(JO_RET, 0);
    rcode[10] = rnd_u(JO_LOAD_CONST, 2); /* ex */
    rcode[11] = rnd_u(JO_THROW, 0);
    rcode[12] = rnd_u(JO_LOAD_NULL, 0);
    rcode[13] = rnd_u(JO_RET, 0);
    JValue rec = rnd_fn(s, "depthrec", 1, 1, rk, 3, rcode, 14);
    j_vm_function_set_const(s, rec, 0, rec);
    j_root_push(s, &rec);

    JValue tk[4];
    tk[0] = rec;
    tk[1] = j_value_float(0.0); /* n filled per run */
    tk[2] = base;
    tk[3] = probe;
    uint32_t tcode[10];
    tcode[0] = rnd_u(JO_LOAD_CONST, 0);
    tcode[1] = rnd_u(JO_LOAD_CONST, 1);
    tcode[2] = rnd_u(JO_CALL, 1); /* CALL unit 2: covered by the top EXCEPT */
    tcode[3] = rnd_u(JO_RET, 0);
    tcode[4] = rnd_u(JO_STORE_LOCAL, 0); /* handler at 4 */
    tcode[5] = rnd_u(JO_LOAD_CONST, 3);  /* probe the frame count */
    tcode[6] = rnd_u(JO_CALL, 0);
    tcode[7] = rnd_u(JO_POP, 0);
    tcode[8] = rnd_u(JO_LOAD_LOCAL, 0);
    tcode[9] = rnd_u(JO_RET, 0);
    JValue top = rnd_fn(s, "depthtop", 0, 1, tk, 4, tcode, 10);
    JVmExEntry te = rnd_ex(0, 3, 4, JVX_EXCEPT, 2);
    j_vm_function_set_ex_table(s, top, &te, 1);
    j_root_push(s, &top);

    const size_t D = 16;
    /* D frames: entry + D-1 rec frames. n = D-1 reaches n == 1 at frame D
     * and throws without creating any further frame. */
    j_vm_set_limits(s, 0, D, 0);
    j_vm_function_set_const(s, top, 1, j_value_float((double)(D - 1)));
    g_depth_probe_calls = 0;
    g_depth_probe_frames = 999;
    JValue out = sentinel_value();
    CHECK_C(j_vm_run(s, top, NULL, 0, &out) == JR_OK);
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
    CHECK_C(g_depth_probe_calls == 1);
    CHECK_C(g_depth_probe_frames == 1); /* all rec frames unwound; no new frame */
    expect_vm_idle(s);

    /* One frame less depth: the same throw never happens; the recursive CALL
     * hits the depth limit as a VM internal error (not catchable). */
    j_vm_set_limits(s, 0, D - 1, 0);
    out = sentinel_value();
    CHECK_C(j_vm_run(s, top, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 98765.25);
    {
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(err.fn.as.ptr == rec.as.ptr);
        CHECK_C(err.ip == 8); /* the recursive CALL unit */
    }
    expect_vm_idle(s);
    j_vm_set_limits(s, 0, 0, 0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-N-11: class slot replaced after validation is rechecked ---- */

static void test_consumption_recheck(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = rnd_class(s, "RecheckErr", j_value_null());
    JValue ex = j_throwable_new(s, cls, rnd_strz(s, "recheck"),
                                j_value_null());
    JValue k[2];
    k[0] = cls;
    k[1] = ex;
    uint32_t code[4];
    code[0] = rnd_u(JO_LOAD_CONST, 1);
    code[1] = rnd_u(JO_THROW, 0); /* covered throw unit 1 */
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "recheck", 0, 0, k, 2, code, 4);
    uint32_t lines[4] = {11, 22, 33, 44};
    j_vm_function_set_line_table(s, fn, lines);
    JVmExEntry e = rnd_ex(0, 2, 3, JVX_EXCEPT, 0);
    j_vm_function_set_ex_table(s, fn, &e, 1);

    /* Validate with the class slot intact: passes and caches validated. */
    CHECK_C(j_vm_validate(s, fn) == JR_OK);
    CHECK_C(j_vm_function_is_validated(s, fn));

    /* Replace the class slot with a float AFTER validation. The consumption
     * checks the slot again -> BAD_ENCODING at {W.fn, scan_ip, line(scan_ip)}
     * rather than a class match or an abort. */
    j_vm_function_set_const(s, fn, 0, j_value_float(3.5));
    JValue out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
    expect_untouched(out, sentinel_value());
    expect_error(s, JR_ERR_BAD_ENCODING, fn, 1, 22);
    expect_vm_idle(s);

    /* A string in the slot is rejected the same way. */
    j_vm_function_set_const(s, fn, 0, rnd_strz(s, "not-a-class"));
    out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
    expect_untouched(out, sentinel_value());
    expect_error(s, JR_ERR_BAD_ENCODING, fn, 1, 22);
    expect_vm_idle(s);

    /* Restoring a class handle makes the same function work again. */
    j_vm_function_set_const(s, fn, 0, cls);
    out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
    expect_vm_idle(s);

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
    test_bridge_caught();
    test_bridge_uncaught();
    test_bridge_protocol_violations();
    test_vm0_boundary();
    test_consume_slot_overflow();
    test_throwable_not_operand();
    test_depth_boundary();
    test_consumption_recheck();
    return rnd_report("test_rnd_error");
}
