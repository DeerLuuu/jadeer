/* Independent verification: RN-D exception tables, throw/catch, table-order
 * dispatch, rethrow, cross-frame unwind, uncaught diagnostics, step budgets
 * and V1/V2/V6/V7 table validation.
 *
 * Contract: docs/RUNTIME_NATIVE_EXCEPTIONS_CONTRACT.md sections 3.3/3.4/
 * 4/5.3..5.5/5.10..5.13/8.4 and matrix rows RN-D-P-06..14, RN-D-N-03..05.
 * Built on the public API; VM state and the frozen layouts are inspected
 * white-box only where the contract freezes them. */
#include "rnd_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static void expect_vm_idle(JState* s) {
    JVm* vm = &s->vm;
    CHECK_C(vm->frame_len == 0);
    CHECK_C(vm->stack_len == 0);
    CHECK_C(vm->steps_left == 0);
    CHECK_C(vm->running == false);
    CHECK_C(vm->stack_root == 0);
    CHECK_C(vm->ex_root == 0);
    CHECK_C(vm->ret_root == 0);
    CHECK_C(vm->scan_frame == 0);
    CHECK_C(vm->scan_entry == 0);
    CHECK_C(vm->scan_ip == 0);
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

static void expect_untouched(JValue out, JValue sentinel) {
    CHECK_C(out.tag == sentinel.tag);
    CHECK_C(out.as.f == sentinel.as.f);
}

static JValue sentinel_value(void) {
    return j_value_float(98765.25);
}

/* ---- RN-D-P-06: set_ex_table copies, one-shot, empty table ---- */

static void test_set_ex_table_copy(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue k[2];
    k[0] = rnd_class(s, "CopyErr", j_value_null());
    k[1] = j_value_float(7.0);
    uint32_t code[2];
    code[0] = rnd_u(JO_LOAD_CONST, 1);
    code[1] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "copyfn", 0, 0, k, 2, code, 2);

    /* Host buffer is filled, installed, then overwritten and freed. */
    JVmExEntry* host = (JVmExEntry*)malloc(sizeof *host);
    CHECK(host != NULL);
    *host = rnd_ex(0, 1, 1, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, host, 1);
    host->start = 99;
    host->end = 99;
    host->handler = 0;
    host->kind = 42;
    host->cls_const = 42;
    free(host);

    JBytecodeFunction* f = (JBytecodeFunction*)fn.as.ptr;
    CHECK_C(f->ex_count == 1);
    CHECK_C(f->ex_table != NULL);
    CHECK_C(f->ex_table[0].start == 0 && f->ex_table[0].end == 1);
    CHECK_C(f->ex_table[0].handler == 1);
    CHECK_C(f->ex_table[0].kind == (uint32_t)JVX_FINALLY);
    CHECK_C(f->ex_table[0].cls_const == 0);
    CHECK_C(j_vm_function_is_validated(s, fn) == false);
    CHECK_C(j_vm_validate(s, fn) == JR_OK);
    CHECK_C(j_vm_function_is_validated(s, fn));
    JValue out = rnd_run_ok(s, fn, NULL, 0);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 7.0);
    expect_vm_idle(s);

    /* count == 0 with entries == NULL is a legal (no-handler) table. */
    JValue fn2 = rnd_fn(s, "emptyfn", 0, 0, NULL, 0, code + 1, 1);
    j_vm_function_set_ex_table(s, fn2, NULL, 0);
    JBytecodeFunction* f2 = (JBytecodeFunction*)fn2.as.ptr;
    CHECK_C(f2->ex_count == 0);
    CHECK_C(j_vm_validate(s, fn2) == JR_OK);
    CHECK_C(j_vm_function_is_validated(s, fn2));
    out = rnd_run_ok(s, fn2, NULL, 0);
    CHECK_C(j_value_is_null(out));
    expect_vm_idle(s);

    /* A table set after a successful validation must be (re)validated by the
     * next run: an invalid kind is rejected instead of silently used. */
    JValue fn3 = rnd_fn(s, "revalidate", 0, 0, NULL, 0, code + 1, 1);
    CHECK_C(j_vm_validate(s, fn3) == JR_OK);
    CHECK_C(j_vm_function_is_validated(s, fn3));
    JVmExEntry bad = rnd_ex(0, 1, 0, (JVmExKind)7, 0);
    j_vm_function_set_ex_table(s, fn3, &bad, 1);
    CHECK_C(!j_vm_function_is_validated(s, fn3));
    CHECK_C(j_vm_validate(s, fn3) == JR_ERR_BAD_ENCODING);
    expect_error(s, JR_ERR_BAD_ENCODING, fn3, 0, 0);
    CHECK_C(!j_vm_function_is_validated(s, fn3));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-07: basic EXCEPT capture, cleared operand area, continuation ---- */

static void test_basic_capture(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "BaseErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "basic"), j_value_null());
    JValue k[4];
    k[0] = ex;
    k[1] = j_value_float(5.5);
    k[2] = j_value_float(99.0);
    k[3] = base;

    /* Variant A: handler identity roundtrip; the residual 5.5 pushed before
     * the THROW must be gone (otherwise the handler sees the wrong stack). */
    {
        uint32_t code[15];
        code[0] = rnd_u(JO_LOAD_CONST, 1);  /* residual operand */
        code[1] = rnd_u(JO_LOAD_CONST, 0);  /* throwable */
        code[2] = rnd_u(JO_THROW, 0);
        code[3] = rnd_u(JO_JUMP, 9);
        code[4] = rnd_u(JO_STORE_LOCAL, 0); /* handler: save exception */
        code[5] = rnd_u(JO_LOAD_LOCAL, 0);
        code[6] = rnd_u(JO_LOAD_CONST, 0);
        code[7] = rnd_u(JO_EQ, 0);
        code[8] = rnd_u(JO_RET, 0);
        code[9] = rnd_u(JO_LOAD_CONST, 2);  /* normal-path continuation */
        code[10] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "basicA", 0, 1, k, 4, code, 11);
        JVmExEntry e = rnd_ex(0, 3, 4, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        CHECK_C(out.tag == JV_BOOL && out.as.b == true);
        expect_vm_idle(s);
    }

    /* Variant B: handler receives the exception as its ONLY operand. After
     * STORE_LOCAL the operand area is empty, so a bare RET yields JV_NULL
     * (the residual 5.5 would have been returned if it had survived). */
    {
        uint32_t code[8];
        code[0] = rnd_u(JO_LOAD_CONST, 1);
        code[1] = rnd_u(JO_LOAD_CONST, 0);
        code[2] = rnd_u(JO_THROW, 0);
        code[3] = rnd_u(JO_JUMP, 6);
        code[4] = rnd_u(JO_STORE_LOCAL, 0);
        code[5] = rnd_u(JO_RET, 0);
        code[6] = rnd_u(JO_LOAD_NULL, 0);
        code[7] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "basicB", 0, 1, k, 4, code, 8);
        JVmExEntry e = rnd_ex(0, 3, 4, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        CHECK_C(j_value_is_null(out));
        expect_vm_idle(s);
    }

    /* Variant C: handler saves/discards the exception and falls through to
     * the code after it; the normal path reaches the same continuation. */
    {
        uint32_t code[12];
        code[0] = rnd_u(JO_LOAD_CONST, 1);
        code[1] = rnd_u(JO_LOAD_CONST, 0);
        code[2] = rnd_u(JO_THROW, 0);
        code[3] = rnd_u(JO_JUMP, 8);
        code[4] = rnd_u(JO_STORE_LOCAL, 0);
        code[5] = rnd_u(JO_LOAD_LOCAL, 0);
        code[6] = rnd_u(JO_POP, 0);
        code[7] = rnd_u(JO_NOP, 0);
        code[8] = rnd_u(JO_LOAD_CONST, 2);  /* continuation after except */
        code[9] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "basicC", 0, 1, k, 4, code, 10);
        JVmExEntry e = rnd_ex(0, 3, 4, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 99.0);
        expect_vm_idle(s);
    }

    /* The normal path (no throw) also reaches the continuation. */
    {
        uint32_t code[3];
        code[0] = rnd_u(JO_LOAD_CONST, 2);
        code[1] = rnd_u(JO_RET, 0);
        code[2] = rnd_u(JO_NOP, 0);
        JValue fn = rnd_fn(s, "basicD", 0, 0, k, 4, code, 3);
        JVmExEntry e = rnd_ex(0, 2, 2, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 99.0);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-08: cross-frame unwind, callee frame discarded ---- */

static size_t g_probe_calls = 0;
static size_t g_probe_frames = 0;
static size_t g_probe_stack = 0;

static JResult cb_probe_frames(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    (void)args;
    (void)argc;
    g_probe_calls++;
    g_probe_frames = s->vm.frame_len; /* white-box: frozen JVm layout */
    g_probe_stack = s->vm.stack_len;
    *out = j_value_null();
    return JR_OK;
}

static JValue make_boomer(JState* s, JValue ex) {
    JValue k[2];
    k[0] = ex;
    k[1] = j_value_float(123.0);
    uint32_t code[7];
    code[0] = rnd_u(JO_LOAD_CONST, 1);
    code[1] = rnd_u(JO_STORE_LOCAL, 0); /* clobber the callee's own parameter */
    code[2] = rnd_u(JO_LOAD_CONST, 1);  /* residual operand in the callee */
    code[3] = rnd_u(JO_LOAD_CONST, 0);
    code[4] = rnd_u(JO_THROW, 0);       /* throw site ip 4 */
    code[5] = rnd_u(JO_NOP, 0);
    code[6] = rnd_u(JO_RET, 0);
    return rnd_fn(s, "boomer", 1, 2, k, 2, code, 7);
}

static void test_cross_frame(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "CrossErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "cross"), j_value_null());
    JValue boomer = make_boomer(s, ex);
    JValue probe = rnd_native(s, "probe", 0, cb_probe_frames);

    JValue k[5];
    k[0] = boomer;
    k[1] = ex;
    k[2] = j_value_float(10.0);
    k[3] = base;
    k[4] = probe;

    /* Variant A: catch at the caller's CALL unit, exception identity intact. */
    {
        uint32_t code[13];
        code[0] = rnd_u(JO_LOAD_LOCAL, 0);  /* caller residual across the call */
        code[1] = rnd_u(JO_LOAD_CONST, 0);
        code[2] = rnd_u(JO_LOAD_CONST, 2);
        code[3] = rnd_u(JO_CALL, 1);        /* CALL unit 3: covered */
        code[4] = rnd_u(JO_JUMP, 11);
        code[5] = rnd_u(JO_STORE_LOCAL, 1);
        code[6] = rnd_u(JO_LOAD_LOCAL, 1);
        code[7] = rnd_u(JO_LOAD_CONST, 1);
        code[8] = rnd_u(JO_EQ, 0);
        code[9] = rnd_u(JO_RET, 0);
        code[10] = rnd_u(JO_NOP, 0);
        code[11] = rnd_u(JO_LOAD_CONST, 2);
        code[12] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "callerA", 1, 2, k, 5, code, 13);
        JVmExEntry e = rnd_ex(0, 4, 5, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue args[1];
        args[0] = j_value_float(3.0);
        JValue out = rnd_run_ok(s, fn, args, 1);
        CHECK_C(out.tag == JV_BOOL && out.as.b == true);
        expect_vm_idle(s);
    }

    /* Variant B: the caller's local is untouched by the callee's clobber. */
    {
        uint32_t code[11];
        code[0] = rnd_u(JO_LOAD_LOCAL, 0);
        code[1] = rnd_u(JO_LOAD_CONST, 0);
        code[2] = rnd_u(JO_LOAD_CONST, 2);
        code[3] = rnd_u(JO_CALL, 1);
        code[4] = rnd_u(JO_JUMP, 9);
        code[5] = rnd_u(JO_STORE_LOCAL, 1);
        code[6] = rnd_u(JO_LOAD_LOCAL, 0);
        code[7] = rnd_u(JO_RET, 0);
        code[8] = rnd_u(JO_NOP, 0);
        code[9] = rnd_u(JO_LOAD_NULL, 0);
        code[10] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "callerB", 1, 2, k, 5, code, 11);
        JVmExEntry e = rnd_ex(0, 4, 5, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue args[1];
        args[0] = j_value_float(3.0);
        JValue out = rnd_run_ok(s, fn, args, 1);
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 3.0);
        expect_vm_idle(s);
    }

    /* Variant C: a native probe called from the handler observes only the
     * caller frame (the callee frame was popped) and an empty operand area. */
    {
        uint32_t code[15];
        code[0] = rnd_u(JO_LOAD_LOCAL, 0);
        code[1] = rnd_u(JO_LOAD_CONST, 0);
        code[2] = rnd_u(JO_LOAD_CONST, 2);
        code[3] = rnd_u(JO_CALL, 1);
        code[4] = rnd_u(JO_JUMP, 13);
        code[5] = rnd_u(JO_STORE_LOCAL, 1);
        code[6] = rnd_u(JO_LOAD_CONST, 4);
        code[7] = rnd_u(JO_CALL, 0);
        code[8] = rnd_u(JO_POP, 0);
        code[9] = rnd_u(JO_LOAD_LOCAL, 1);
        code[10] = rnd_u(JO_LOAD_CONST, 1);
        code[11] = rnd_u(JO_EQ, 0);
        code[12] = rnd_u(JO_RET, 0);
        code[13] = rnd_u(JO_LOAD_CONST, 2);
        code[14] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "callerC", 1, 2, k, 5, code, 15);
        JVmExEntry e = rnd_ex(0, 4, 5, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        g_probe_calls = 0;
        g_probe_frames = 999;
        g_probe_stack = 999;
        JValue args[1];
        args[0] = j_value_float(3.0);
        JValue out = rnd_run_ok(s, fn, args, 1);
        CHECK_C(out.tag == JV_BOOL && out.as.b == true);
        CHECK_C(g_probe_calls == 1);
        CHECK_C(g_probe_frames == 1);
        /* caller locals=2 -> op_base=3; LOAD_CONST probe makes 4. */
        CHECK_C(g_probe_stack == 4);
        expect_vm_idle(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-09/P-10: table order, multi-branch, wildcard fallback ---- */

/* Two EXCEPT entries both cover the THROW at unit 1. Entry 0 (handler 3)
 * returns v0 and entry 1 (handler 6) returns v1; nentries selects one or
 * both entries. Return values are tied to the entry's class argument by the
 * caller so the test can tell which entry actually consumed the throw. */
static JResult run_branch_case(JState* s, JValue t, JValue c0, JValue v0,
                               JValue c1, JValue v1, size_t nentries,
                               JValue* out) {
    JValue k[5];
    k[0] = t;
    k[1] = c0;
    k[2] = c1;
    k[3] = v0;
    k[4] = v1;
    uint32_t code[11];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_THROW, 0);
    code[2] = rnd_u(JO_JUMP, 9);
    code[3] = rnd_u(JO_POP, 0);
    code[4] = rnd_u(JO_LOAD_CONST, 3);
    code[5] = rnd_u(JO_RET, 0);
    code[6] = rnd_u(JO_POP, 0);
    code[7] = rnd_u(JO_LOAD_CONST, 4);
    code[8] = rnd_u(JO_RET, 0);
    code[9] = rnd_u(JO_LOAD_NULL, 0);
    code[10] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "branch", 0, 0, k, 5, code, 11);
    JVmExEntry e[2];
    e[0] = rnd_ex(0, 2, 3, JVX_EXCEPT, 1);
    e[1] = rnd_ex(0, 2, 6, JVX_EXCEPT, 2);
    j_vm_function_set_ex_table(s, fn, e, nentries);
    return j_vm_run(s, fn, NULL, 0, out);
}

static void test_branch_order(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "BaseErr", j_value_null());
    JValue mid = rnd_class(s, "MidErr", base);
    JValue leaf = rnd_class(s, "LeafErr", mid);
    JValue other = rnd_class(s, "OtherErr", j_value_null());
    JValue ex = j_throwable_new(s, leaf, rnd_strz(s, "leaf"), j_value_null());
    JValue out;

    JValue f111 = j_value_float(111.0);
    JValue f222 = j_value_float(222.0);

    /* Both entries cover the throw; the FIRST matching entry in table order
     * wins even though the later Mid entry is more specific. */
    out = sentinel_value();
    CHECK_C(run_branch_case(s, ex, base, f111, mid, f222, 2, &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 111.0);
    expect_vm_idle(s);

    /* Reversing the table order changes which entry (and so which handler)
     * consumes the throw: the Mid entry now comes first and returns 222. */
    out = sentinel_value();
    CHECK_C(run_branch_case(s, ex, mid, f222, base, f111, 2, &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 222.0);

    /* Same class, same window, two entries: the first one wins. */
    out = sentinel_value();
    CHECK_C(run_branch_case(s, ex, mid, f111, mid, f222, 2, &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 111.0);

    /* Non-matching entries are skipped until a later matching one. */
    out = sentinel_value();
    CHECK_C(run_branch_case(s, ex, other, f111, base, f222, 2, &out) ==
            JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 222.0);

    /* A Base entry consumes a Leaf instance (is_kind, including self). */
    out = sentinel_value();
    CHECK_C(run_branch_case(s, ex, base, f111, base, f222, 1, &out) ==
            JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 111.0);
    out = sentinel_value();
    CHECK_C(run_branch_case(s, ex, leaf, f111, leaf, f222, 1, &out) ==
            JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 111.0);

    /* No matching entry: the exception escapes uncaught with *out = ex. */
    out = sentinel_value();
    CHECK_C(run_branch_case(s, ex, other, f111, base, f222, 1, &out) ==
            JR_ERR_UNCAUGHT);
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
    expect_vm_idle(s);

    /* Wildcard (JV_NULL constant) fallback after a non-matching entry. */
    out = sentinel_value();
    CHECK_C(run_branch_case(s, ex, other, f111, j_value_null(), f222, 2,
                            &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 222.0);

    /* A concrete match listed before the wildcard wins. */
    out = sentinel_value();
    CHECK_C(run_branch_case(s, ex, base, f111, j_value_null(), f222, 2,
                            &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 111.0);

    /* Wildcard first consumes anything, even with a later concrete entry. */
    out = sentinel_value();
    CHECK_C(run_branch_case(s, ex, j_value_null(), f111, base, f222, 2,
                            &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == 111.0);

    /* Wildcard alone catches a different throwable class as well. */
    {
        JValue other_ex = j_throwable_new(s, other, rnd_strz(s, "other"),
                                          j_value_null());
        out = sentinel_value();
        CHECK_C(run_branch_case(s, other_ex, j_value_null(), f111,
                                j_value_null(), f222, 1, &out) == JR_OK);
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 111.0);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-11: rethrow keeps the very same throwable ---- */

static JValue g_inspect_cls;
static JValue g_inspect_msg;
static JValue g_inspect_cause;
static size_t g_inspect_calls = 0;

static JResult cb_inspect_throwable(JState* s, const JValue* args, size_t argc,
                                    JValue* out) {
    bool ok = (argc == 1) && j_value_is_throwable(args[0]);
    if (ok) {
        ok = j_throwable_class(s, args[0]).as.ptr == g_inspect_cls.as.ptr &&
             j_throwable_message(s, args[0]).as.ptr == g_inspect_msg.as.ptr &&
             j_throwable_cause(s, args[0]).as.ptr == g_inspect_cause.as.ptr;
    }
    g_inspect_calls++;
    *out = j_value_bool(ok);
    return JR_OK;
}

static void test_rethrow(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "BaseErr", j_value_null());
    JValue sub = rnd_class(s, "SubErr", base);
    JValue msg = rnd_strz(s, "rethrow-msg");
    JValue cause = j_throwable_new(s, base, rnd_strz(s, "root"), j_value_null());
    JValue ex = j_throwable_new(s, sub, msg, cause);
    g_inspect_cls = sub;
    g_inspect_msg = msg;
    g_inspect_cause = cause;
    j_root_push(s, &g_inspect_cls);
    j_root_push(s, &g_inspect_msg);
    j_root_push(s, &g_inspect_cause);
    JValue inspect = rnd_native(s, "inspect", 1, cb_inspect_throwable);

    JValue k[3];
    k[0] = ex;
    k[1] = base;
    k[2] = inspect;
    uint32_t code[13];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_THROW, 0);
    code[2] = rnd_u(JO_JUMP, 8);
    code[3] = rnd_u(JO_STORE_LOCAL, 0); /* inner handler */
    code[4] = rnd_u(JO_LOAD_LOCAL, 0);
    code[5] = rnd_u(JO_THROW, 0);       /* rethrow the same handle */
    code[6] = rnd_u(JO_LOAD_NULL, 0);
    code[7] = rnd_u(JO_RET, 0);
    code[8] = rnd_u(JO_STORE_LOCAL, 1); /* outer handler */
    code[9] = rnd_u(JO_LOAD_CONST, 2);
    code[10] = rnd_u(JO_LOAD_LOCAL, 1);
    code[11] = rnd_u(JO_CALL, 1);
    code[12] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "rethrow", 0, 2, k, 3, code, 13);
    JVmExEntry e[2];
    e[0] = rnd_ex(0, 2, 3, JVX_EXCEPT, 1); /* inner try */
    e[1] = rnd_ex(3, 7, 8, JVX_EXCEPT, 1); /* covers the rethrow unit 5 */
    j_vm_function_set_ex_table(s, fn, e, 2);

    g_inspect_calls = 0;
    JValue out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK_C(out.tag == JV_BOOL && out.as.b == true);
    CHECK_C(g_inspect_calls == 1);
    expect_vm_idle(s);

    /* Repeating gives the same identity result (the constant is unchanged). */
    g_inspect_calls = 0;
    out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK_C(out.tag == JV_BOOL && out.as.b == true);
    CHECK_C(g_inspect_calls == 1);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-12 / RN-D-P-24: uncaught origin, teardown, rerun ---- */

static JValue make_wrapper_fn(JState* s, const char* name, JValue callee,
                              JValue other) {
    JValue k[2];
    k[0] = callee;
    k[1] = other;
    uint32_t code[5];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_CALL, 0);
    code[2] = rnd_u(JO_RET, 0);
    code[3] = rnd_u(JO_LOAD_NULL, 0);
    code[4] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, name, 0, 1, k, 2, code, 5);
    JVmExEntry e = rnd_ex(0, 2, 3, JVX_EXCEPT, 1); /* Other: never matches */
    j_vm_function_set_ex_table(s, fn, &e, 1);
    return fn;
}

static void test_uncaught_and_reset(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "ThrowErr", j_value_null());
    JValue other = rnd_class(s, "UnrelatedErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "uncaught"),
                                j_value_null());
    JValue kex[2];
    kex[0] = ex;
    kex[1] = other;
    uint32_t tcode[6];
    tcode[0] = rnd_u(JO_LOAD_NULL, 0);
    tcode[1] = rnd_u(JO_NOP, 0);
    tcode[2] = rnd_u(JO_LOAD_CONST, 0);
    tcode[3] = rnd_u(JO_THROW, 0); /* origin unit 3 */
    tcode[4] = rnd_u(JO_LOAD_NULL, 0);
    tcode[5] = rnd_u(JO_RET, 0);
    JValue thrower = rnd_fn(s, "thrower", 0, 1, kex, 2, tcode, 6);
    uint32_t lines[6] = {100, 101, 102, 103, 104, 105};
    j_vm_function_set_line_table(s, thrower, lines);
    JVmExEntry te = rnd_ex(0, 4, 4, JVX_EXCEPT, 1); /* covers THROW, no match */
    j_vm_function_set_ex_table(s, thrower, &te, 1);

    JValue wrapper2 = make_wrapper_fn(s, "wrapper2", thrower, other);
    j_root_push(s, &wrapper2);
    JValue wrapper1 = make_wrapper_fn(s, "wrapper1", wrapper2, other);
    j_root_push(s, &wrapper1);
    j_root_push(s, &thrower);

    for (int attempt = 0; attempt < 2; ++attempt) {
        JValue out = sentinel_value();
        CHECK_C(j_vm_run(s, wrapper1, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
        expect_error(s, JR_ERR_UNCAUGHT, thrower, 3, 103);
        expect_vm_idle(s);
    }

    /* A later ordinary run succeeds and clears last_error. */
    {
        JValue k[1];
        k[0] = j_value_float(42.0);
        uint32_t code[2];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_RET, 0);
        JValue okfn = rnd_fn(s, "after", 0, 0, k, 1, code, 2);
        JValue out = rnd_run_ok(s, okfn, NULL, 0);
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 42.0);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.code == JR_OK);
        CHECK_C(j_value_is_null(err.fn));
        CHECK_C(err.ip == 0 && err.line == 0);
        expect_vm_idle(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-13: JO_THROW with a non-throwable is a VM internal error ---- */

static size_t g_marker_hits = 0;

static JResult cb_marker(JState* s, const JValue* args, size_t argc,
                         JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    g_marker_hits++;
    *out = j_value_null();
    return JR_OK;
}

static void expect_bad_throw(JState* s, JValue bad, const char* badname) {
    JValue marker = rnd_native(s, "marker", 0, cb_marker);
    JValue k[4];
    k[0] = bad;
    k[1] = marker;
    k[2] = j_value_float(999.0);
    k[3] = j_value_null(); /* wildcard class slot */
    uint32_t code[8];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_THROW, 0); /* failing unit 1 */
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_LOAD_CONST, 1); /* handler body: would mark */
    code[4] = rnd_u(JO_CALL, 0);
    code[5] = rnd_u(JO_POP, 0);
    code[6] = rnd_u(JO_LOAD_CONST, 2); /* distinct handler return value */
    code[7] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "badthrow", 0, 1, k, 4, code, 8);
    uint32_t lines[8] = {11, 22, 33, 44, 55, 66, 77, 88};
    j_vm_function_set_line_table(s, fn, lines);
    JVmExEntry e[2];
    e[0] = rnd_ex(0, 3, 3, JVX_EXCEPT, 3); /* wildcard EXCEPT */
    e[1] = rnd_ex(0, 3, 3, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, e, 2);
    g_marker_hits = 0;
    JValue out = sentinel_value();
    JResult rc = j_vm_run(s, fn, NULL, 0, &out);
    if (rc != JR_ERR_BAD_TAG) {
        fprintf(stderr, "bad throw (%s): rc=%d expected BAD_TAG\n",
                badname, (int)rc);
    }
    CHECK_C(rc == JR_ERR_BAD_TAG);
    CHECK_C(g_marker_hits == 0);
    expect_untouched(out, sentinel_value());
    expect_error(s, JR_ERR_BAD_TAG, fn, 1, 22);
    expect_vm_idle(s);
}

static void test_bad_throw(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "BadThrowErr", j_value_null());
    JValue str = rnd_strz(s, "not throwable");
    JValue mod = j_vm_module_new(s, rnd_strz(s, "m"));
    JValue obj = j_object_new(s, base);

    expect_bad_throw(s, j_value_float(1.5), "float");
    expect_bad_throw(s, j_value_null(), "null");
    expect_bad_throw(s, str, "string");
    expect_bad_throw(s, j_value_bool(true), "bool");
    expect_bad_throw(s, base, "class handle");
    expect_bad_throw(s, mod, "module handle");
    expect_bad_throw(s, obj, "object instance");

    /* JO_THROW with an empty operand area: VM_STACK_OVERFLOW, no dispatch. */
    {
        JValue k[2];
        k[0] = rnd_native(s, "marker2", 0, cb_marker);
        k[1] = j_value_null();
        uint32_t code[8];
        code[0] = rnd_u(JO_THROW, 0); /* empty stack at unit 0 */
        code[1] = rnd_u(JO_NOP, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_LOAD_CONST, 0);
        code[4] = rnd_u(JO_CALL, 0);
        code[5] = rnd_u(JO_POP, 0);
        code[6] = rnd_u(JO_LOAD_NULL, 0);
        code[7] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "emptythrow", 0, 0, k, 2, code, 8);
        uint32_t lines[8] = {5, 6, 7, 8, 9, 10, 11, 12};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = rnd_ex(0, 3, 3, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        g_marker_hits = 0;
        JValue out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) ==
                JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(g_marker_hits == 0);
        expect_untouched(out, sentinel_value());
        expect_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 0, 5);
        expect_vm_idle(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-14 / RN-D-P-28: step accounting around dispatch ---- */

static void test_steps(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "StepErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rnd_strz(s, "step"), j_value_null());
    JValue k[2];
    k[0] = ex;
    k[1] = base;

    /* (1) Same-frame catch: LOAD_CONST, THROW, STORE_LOCAL, LOAD_LOCAL, RET
     *     = exactly 5 steps; the table walk / consume is free. */
    {
        uint32_t code[6];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_THROW, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_STORE_LOCAL, 0);
        code[4] = rnd_u(JO_LOAD_LOCAL, 0);
        code[5] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "stepcatch", 0, 1, k, 2, code, 6);
        uint32_t lines[6] = {10, 20, 30, 40, 50, 60};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = rnd_ex(0, 2, 3, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);

        j_vm_set_limits(s, 5, 0, 0);
        JValue out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
        expect_vm_idle(s);

        /* One step short: only the final RET lacks budget. */
        j_vm_set_limits(s, 4, 0, 0);
        out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        expect_untouched(out, sentinel_value());
        expect_error(s, JR_ERR_STEP_LIMIT, fn, 5, 60);
        expect_vm_idle(s);

        /* Budget exhausted exactly at THROW: the dispatch still completes and
         * the handler is entered; the failure is at handler ip 3, not THROW. */
        j_vm_set_limits(s, 2, 0, 0);
        out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        expect_untouched(out, sentinel_value());
        expect_error(s, JR_ERR_STEP_LIMIT, fn, 3, 40);
        expect_vm_idle(s);

        /* Budget exhausted before THROW (at unit 1): no dispatch happened. */
        j_vm_set_limits(s, 1, 0, 0);
        out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        expect_untouched(out, sentinel_value());
        expect_error(s, JR_ERR_STEP_LIMIT, fn, 1, 20);
        expect_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* (2) Uncaught: exactly 2 steps (LOAD_CONST, THROW), then the whole walk
     *     and teardown complete without needing another step. */
    {
        uint32_t code[4];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_THROW, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "stepuncaught", 0, 0, k, 2, code, 4);
        uint32_t lines[4] = {7, 8, 9, 10};
        j_vm_function_set_line_table(s, fn, lines);

        j_vm_set_limits(s, 2, 0, 0);
        JValue out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
        expect_error(s, JR_ERR_UNCAUGHT, fn, 1, 8);
        expect_vm_idle(s);

        /* Budget exhausted one instruction earlier: STEP_LIMIT at THROW. */
        j_vm_set_limits(s, 1, 0, 0);
        out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        expect_untouched(out, sentinel_value());
        expect_error(s, JR_ERR_STEP_LIMIT, fn, 1, 8);
        expect_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* (3) Cross-frame: budget exhausted exactly at the callee's THROW still
     *     unwinds into the caller's handler; only the handler RET then fails. */
    {
        JValue kk[1];
        kk[0] = ex;
        uint32_t callee_code[4];
        callee_code[0] = rnd_u(JO_LOAD_CONST, 0);
        callee_code[1] = rnd_u(JO_THROW, 0);
        callee_code[2] = rnd_u(JO_NOP, 0);
        callee_code[3] = rnd_u(JO_RET, 0);
        JValue callee = rnd_fn(s, "stepcallee", 0, 0, kk, 1, callee_code, 4);
        JValue ck[3];
        ck[0] = callee;
        ck[1] = ex;
        ck[2] = base;
        uint32_t caller_code[5];
        caller_code[0] = rnd_u(JO_LOAD_CONST, 0);
        caller_code[1] = rnd_u(JO_CALL, 0);
        caller_code[2] = rnd_u(JO_NOP, 0);
        caller_code[3] = rnd_u(JO_NOP, 0);
        caller_code[4] = rnd_u(JO_RET, 0); /* handler entry: returns ex */
        JValue caller = rnd_fn(s, "stepcaller", 0, 0, ck, 3, caller_code, 5);
        uint32_t lines[5] = {10, 20, 30, 40, 50};
        j_vm_function_set_line_table(s, caller, lines);
        JVmExEntry e = rnd_ex(0, 2, 4, JVX_EXCEPT, 2);
        j_vm_function_set_ex_table(s, caller, &e, 1);

        j_vm_set_limits(s, 5, 0, 0);
        JValue out = sentinel_value();
        CHECK_C(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
        expect_vm_idle(s);

        j_vm_set_limits(s, 4, 0, 0);
        out = sentinel_value();
        CHECK_C(j_vm_run(s, caller, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        expect_untouched(out, sentinel_value());
        expect_error(s, JR_ERR_STEP_LIMIT, caller, 4, 50);
        expect_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* (4) FINALLY: budget exhausted at THROW still enters the finally handler;
     *     END_FINALLY's own step is charged at the END_FINALLY unit. */
    {
        JValue kf[2];
        kf[0] = ex;
        kf[1] = j_value_null(); /* wildcard for the outer EXCEPT */
        uint32_t code[7];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_THROW, 0);
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_NOP, 0); /* finally handler body */
        code[4] = rnd_u(JO_END_FINALLY, 0);
        code[5] = rnd_u(JO_RET, 0); /* outer except handler: returns ex */
        code[6] = rnd_u(JO_NOP, 0);
        JValue fn = rnd_fn(s, "stepfinally", 0, 0, kf, 2, code, 7);
        uint32_t lines[7] = {0, 0, 0, 77, 88, 99, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e[2];
        e[0] = rnd_ex(0, 2, 3, JVX_FINALLY, 0);
        e[1] = rnd_ex(0, 2, 5, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, e, 2);

        j_vm_set_limits(s, 2, 0, 0);
        JValue out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        expect_untouched(out, sentinel_value());
        expect_error(s, JR_ERR_STEP_LIMIT, fn, 3, 77);
        expect_vm_idle(s);

        /* Budget reaches the END_FINALLY unit but not beyond: it consumed the
         * single step, so failure is at the outer handler entry (ip 5). */
        j_vm_set_limits(s, 4, 0, 0);
        out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        expect_untouched(out, sentinel_value());
        expect_error(s, JR_ERR_STEP_LIMIT, fn, 5, 99);
        expect_vm_idle(s);

        /* One more step executes the handler RET and returns the exception. */
        j_vm_set_limits(s, 5, 0, 0);
        out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
        expect_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-N-03: V1/V2 reserved opcodes and operands ---- */

static void expect_encoding_error(JState* s, JValue fn, size_t ip,
                                  uint32_t line) {
    CHECK_C(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    expect_error(s, JR_ERR_BAD_ENCODING, fn, ip, line);
    CHECK_C(!j_vm_function_is_validated(s, fn));
    /* Validation failure is repeatable and leaves the cache unset. */
    CHECK_C(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    expect_error(s, JR_ERR_BAD_ENCODING, fn, ip, line);
    CHECK_C(!j_vm_function_is_validated(s, fn));
}

static void test_validation_v1_v2(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Raw 0x51 is the first reserved opcode (VM v3 defines 0x00..0x50). */
    {
        uint32_t code[2];
        code[0] = 0x51000000u;
        code[1] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "reserved47", 0, 0, NULL, 0, code, 2);
        uint32_t lines[2] = {31, 32};
        j_vm_function_set_line_table(s, fn, lines);
        expect_encoding_error(s, fn, 0, 31);
        JValue out = sentinel_value();
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
        expect_untouched(out, sentinel_value());
        expect_error(s, JR_ERR_BAD_ENCODING, fn, 0, 31);
        expect_vm_idle(s);
    }
    /* 0xFF is reserved too. */
    {
        uint32_t code[2];
        code[0] = rnd_u(JO_NOP, 0);
        code[1] = 0xFF000000u;
        JValue fn = rnd_fn(s, "reservedff", 0, 0, NULL, 0, code, 2);
        expect_encoding_error(s, fn, 1, 0);
    }
    /* JO_THROW is operand-less (V2): operand != 0 fails. */
    {
        uint32_t code[2];
        code[0] = j_vm_encode_op(JO_THROW, 1);
        code[1] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "throwsoperand", 0, 0, NULL, 0, code, 2);
        uint32_t lines[2] = {61, 62};
        j_vm_function_set_line_table(s, fn, lines);
        expect_encoding_error(s, fn, 0, 61);
    }
    {
        /* Exceptions v1 errata E-05: JO_END_FINALLY carries a nonzero
         * fin_entry tag in compiler-generated code; 0 is the legacy form. */
        uint32_t code[2];
        code[0] = rnd_u(JO_END_FINALLY, 1);
        code[1] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "endfintag", 0, 0, NULL, 0, code, 2);
        CHECK_C(j_vm_validate(s, fn) == JR_OK);
        CHECK_C(j_vm_function_is_validated(s, fn));
    }
    /* Both new opcodes with operand 0 are valid (and the old boundary 0x15 is
     * no longer a V1 failure). */
    {
        uint32_t code[4];
        code[0] = rnd_u(JO_NOP, 0);
        code[1] = rnd_u(JO_END_FINALLY, 0);
        code[2] = rnd_u(JO_THROW, 0);
        code[3] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "newopsvalid", 0, 0, NULL, 0, code, 4);
        CHECK_C(j_vm_validate(s, fn) == JR_OK);
        CHECK_C(j_vm_function_is_validated(s, fn));
    }
    /* Unit errors are reported before table errors (V1–V5 then V6/V7). */
    {
        JValue k[1];
        k[0] = rnd_strz(s, "s");
        uint32_t code[3];
        code[0] = rnd_u(JO_NOP, 0);
        code[1] = 0x51000000u;
        code[2] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "order", 0, 0, k, 1, code, 3);
        uint32_t lines[3] = {4, 5, 6};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry bad = rnd_ex(0, 1, 2, (JVmExKind)5, 0);
        j_vm_function_set_ex_table(s, fn, &bad, 1);
        expect_encoding_error(s, fn, 1, 5);
    }
    /* A module refuses invalid functions and does not register them. */
    {
        uint32_t code[2];
        code[0] = 0x51000000u;
        code[1] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "rejectme", 0, 0, NULL, 0, code, 2);
        JValue mod = j_vm_module_new(s, rnd_strz(s, "rejectmod"));
        CHECK_C(j_vm_module_add_function(s, mod, fn) == JR_ERR_BAD_ENCODING);
        CHECK_C(j_vm_module_function_count(s, mod) == 0);
        CHECK_C(!j_vm_function_is_validated(s, fn));
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-N-04: V6/V7 exception-table validation ---- */

static void expect_table_rejected(JState* s, JValue mod, JValue k[5],
                                  JVmExEntry entry, const char* what) {
    uint32_t code[6];
    code[0] = rnd_u(JO_LOAD_NULL, 0);
    code[1] = rnd_u(JO_NOP, 0);
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_NOP, 0);
    code[4] = rnd_u(JO_LOAD_NULL, 0);
    code[5] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "badex", 0, 0, k, 5, code, 6);
    uint32_t lines[6] = {9, 8, 7, 6, 5, 4};
    j_vm_function_set_line_table(s, fn, lines);
    j_vm_function_set_ex_table(s, fn, &entry, 1);
    JResult vr = j_vm_validate(s, fn);
    if (vr != JR_ERR_BAD_ENCODING) {
        fprintf(stderr, "table case '%s': validate rc=%d\n", what, (int)vr);
    }
    CHECK_C(vr == JR_ERR_BAD_ENCODING);
    /* Table-entry violations have no unit identity: {fn, ip=0, line=0}. */
    expect_error(s, JR_ERR_BAD_ENCODING, fn, 0, 0);
    CHECK_C(!j_vm_function_is_validated(s, fn));
    CHECK_C(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    expect_error(s, JR_ERR_BAD_ENCODING, fn, 0, 0);
    CHECK_C(j_vm_module_add_function(s, mod, fn) == JR_ERR_BAD_ENCODING);
    CHECK_C(j_vm_module_function_count(s, mod) == 0);
    /* Running it is rejected by the same validation and writes nothing. */
    JValue out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
    expect_untouched(out, sentinel_value());
    expect_error(s, JR_ERR_BAD_ENCODING, fn, 0, 0);
    expect_vm_idle(s);
}

static void test_validation_v6_v7(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue k[5];
    k[0] = rnd_class(s, "TableErr", j_value_null());
    k[1] = j_value_float(1.0);
    k[2] = j_value_null(); /* valid wildcard class slot */
    k[3] = rnd_strz(s, "not-a-class");
    k[4] = j_value_bool(true);
    JValue mod = j_vm_module_new(s, rnd_strz(s, "tablemod"));

    /* Sanity: valid entries pass and set the cache. */
    {
        uint32_t code[6];
        code[0] = rnd_u(JO_LOAD_CONST, 1); /* float 1.0 */
        code[1] = rnd_u(JO_RET, 0);        /* unit 1: outside every window */
        code[2] = rnd_u(JO_NOP, 0);
        code[3] = rnd_u(JO_NOP, 0);
        code[4] = rnd_u(JO_LOAD_NULL, 0);
        code[5] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "validex", 0, 0, k, 5, code, 6);
        JVmExEntry ok[3];
        ok[0] = rnd_ex(0, 1, 2, JVX_EXCEPT, 0); /* Base class slot */
        ok[1] = rnd_ex(0, 1, 2, JVX_EXCEPT, 2); /* JV_NULL wildcard slot */
        ok[2] = rnd_ex(0, 1, 5, JVX_FINALLY, 0); /* handler = code_len-1 */
        j_vm_function_set_ex_table(s, fn, ok, 3);
        CHECK_C(j_vm_validate(s, fn) == JR_OK);
        CHECK_C(j_vm_function_is_validated(s, fn));
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        CHECK_C(out.tag == JV_FLOAT && out.as.f == 1.0);
    }

    /* V6: kind must be 0 or 1. */
    expect_table_rejected(s, mod, k, rnd_ex(0, 1, 2, (JVmExKind)2, 0),
                          "kind=2");
    expect_table_rejected(s, mod, k, rnd_ex(0, 1, 2, (JVmExKind)99, 0),
                          "kind=99");
    /* V6: start < end <= code_len, handler < code_len. */
    expect_table_rejected(s, mod, k, rnd_ex(1, 1, 2, JVX_FINALLY, 0),
                          "start==end");
    expect_table_rejected(s, mod, k, rnd_ex(3, 1, 2, JVX_FINALLY, 0),
                          "start>end");
    expect_table_rejected(s, mod, k, rnd_ex(0, 7, 2, JVX_FINALLY, 0),
                          "end>code_len");
    expect_table_rejected(s, mod, k, rnd_ex(0, 1, 6, JVX_FINALLY, 0),
                          "handler==code_len");
    expect_table_rejected(s, mod, k, rnd_ex(0, 1, 100, JVX_FINALLY, 0),
                          "handler>code_len");
    /* V7 (EXCEPT): cls_const must be in range and NULL or a class handle. */
    expect_table_rejected(s, mod, k, rnd_ex(0, 1, 2, JVX_EXCEPT, 5),
                          "cls_const out of range");
    expect_table_rejected(s, mod, k, rnd_ex(0, 1, 2, JVX_EXCEPT, 1),
                          "float class slot");
    expect_table_rejected(s, mod, k, rnd_ex(0, 1, 2, JVX_EXCEPT, 3),
                          "string class slot");
    expect_table_rejected(s, mod, k, rnd_ex(0, 1, 2, JVX_EXCEPT, 4),
                          "bool class slot");
    /* V7 (FINALLY): cls_const must be encoded as 0. */
    expect_table_rejected(s, mod, k, rnd_ex(0, 1, 2, JVX_FINALLY, 1),
                          "finally cls_const!=0");
    expect_table_rejected(s, mod, k, rnd_ex(0, 1, 2, JVX_FINALLY, 32),
                          "finally cls_const out of range");

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-N-05: set_ex_table programming errors (child) + timing freedom ---- */

static JValue g_abort_target;

static JResult cb_set_ex_in_run(JState* s, const JValue* args, size_t argc,
                                JValue* out) {
    (void)args;
    (void)argc;
    JVmExEntry e = rnd_ex(0, 1, 0, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, g_abort_target, &e, 1); /* must abort */
    *out = j_value_null();
    return JR_OK;
}

static void exec_abort_child(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    uint32_t retcode[1];
    retcode[0] = rnd_u(JO_RET, 0);
    if (strcmp(mode, "ex-twice") == 0) {
        JValue fn = rnd_fn(s, "ex2", 0, 0, NULL, 0, retcode, 1);
        JVmExEntry e = rnd_ex(0, 1, 0, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
    } else if (strcmp(mode, "ex-twice-empty") == 0) {
        JValue fn = rnd_fn(s, "ex2e", 0, 0, NULL, 0, retcode, 1);
        j_vm_function_set_ex_table(s, fn, NULL, 0);
        j_vm_function_set_ex_table(s, fn, NULL, 0);
    } else if (strcmp(mode, "ex-twice-after-empty") == 0) {
        JValue fn = rnd_fn(s, "ex2f", 0, 0, NULL, 0, retcode, 1);
        JVmExEntry e = rnd_ex(0, 1, 0, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, NULL, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
    } else if (strcmp(mode, "ex-bad-fn-null") == 0) {
        j_vm_function_set_ex_table(s, j_value_null(), NULL, 0);
    } else if (strcmp(mode, "ex-bad-fn-class") == 0) {
        JValue cls = rnd_class(s, "NotAFn", j_value_null());
        j_vm_function_set_ex_table(s, cls, NULL, 0);
    } else if (strcmp(mode, "ex-null-entries") == 0) {
        JValue fn = rnd_fn(s, "exn", 0, 0, NULL, 0, retcode, 1);
        j_vm_function_set_ex_table(s, fn, NULL, 1);
    } else if (strcmp(mode, "ex-count-oom") == 0) {
        JValue fn = rnd_fn(s, "exo", 0, 0, NULL, 0, retcode, 1);
        JVmExEntry e = rnd_ex(0, 1, 0, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e,
                                   SIZE_MAX / sizeof(JVmExEntry) + 1);
    } else if (strcmp(mode, "ex-during-run") == 0) {
        JValue inner = rnd_fn(s, "inner", 0, 0, NULL, 0, retcode, 1);
        g_abort_target = inner;
        j_root_push(s, &g_abort_target);
        JValue nf = rnd_native(s, "set-ex", 0, cb_set_ex_in_run);
        JValue kk[1];
        kk[0] = nf;
        uint32_t code[3];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_CALL, 0);
        code[2] = rnd_u(JO_RET, 0);
        JValue caller = rnd_fn(s, "caller", 0, 0, kk, 1, code, 3);
        JValue out;
        out = j_value_null();
        (void)j_vm_run(s, caller, NULL, 0, &out);
    } else {
        j_rt_free(s);
        exit(0);
    }
    /* Reaching this line means the aborting API did not abort. */
    j_rt_free(s);
    exit(0);
}

static void test_set_ex_errors(const char* argv0) {
    static const char* const modes[] = {
        "ex-twice", "ex-twice-empty", "ex-twice-after-empty",
        "ex-bad-fn-null", "ex-bad-fn-class", "ex-null-entries",
        "ex-count-oom", "ex-during-run"
    };
    rnd_expect_aborts(argv0, modes, sizeof modes / sizeof modes[0],
                      "set_ex_table");
    printf("set_ex_abort_cases: OK (%zu modes)\n",
           sizeof modes / sizeof modes[0]);
}

static void test_set_ex_timing(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "TimeErr", j_value_null());
    JValue leaf = rnd_class(s, "TimeSub", base);
    JValue other = rnd_class(s, "TimeOther", j_value_null());
    JValue ex = j_throwable_new(s, leaf, rnd_strz(s, "timing"), j_value_null());
    JValue k[2];
    k[0] = j_value_null(); /* class slot filled AFTER set_ex_table */
    k[1] = ex;
    uint32_t code[4];
    code[0] = rnd_u(JO_LOAD_CONST, 1);
    code[1] = rnd_u(JO_THROW, 0);
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_RET, 0); /* handler returns the caught throwable */
    JValue fn = rnd_fn(s, "timing", 0, 0, k, 2, code, 4);
    JVmExEntry e = rnd_ex(0, 2, 3, JVX_EXCEPT, 0);
    j_vm_function_set_ex_table(s, fn, &e, 1);

    /* The table references a constant slot; it may be installed later. */
    CHECK_C(j_vm_validate(s, fn) == JR_OK); /* slot is JV_NULL: wildcard */
    j_vm_function_set_const(s, fn, 0, base);
    JValue out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);

    /* The slot is re-read when the exception is consumed. */
    j_vm_function_set_const(s, fn, 0, other);
    out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
    CHECK_C(out.as.ptr == ex.as.ptr);

    j_vm_function_set_const(s, fn, 0, base);
    out = sentinel_value();
    CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK_C(out.as.ptr == ex.as.ptr);
    expect_vm_idle(s);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc > 1) {
        exec_abort_child(argv[1]);
        return 0;
    }
    test_set_ex_table_copy();
    test_basic_capture();
    test_cross_frame();
    test_branch_order();
    test_rethrow();
    test_uncaught_and_reset();
    test_bad_throw();
    test_steps();
    test_validation_v1_v2();
    test_validation_v6_v7();
    test_set_ex_errors(argv[0]);
    test_set_ex_timing();
    return rnd_report("test_rnd_exec");
}
