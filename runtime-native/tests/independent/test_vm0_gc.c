/* Independent verification: VM-0 garbage collection 鈥?stress safety, root
 * coverage (constant pool / module / stack), cycles, churn/destructors and
 * buffer-root follow-realloc.
 *
 * Contract: docs/RUNTIME_NATIVE_VM_CORE_CONTRACT.md section 6, matrix rows
 * VM-0-P-GC1..GC5. White-box assertions observe the frozen JVm layout
 * (contract 5.1).
 *
 * Stress discipline: with j_gc_set_stress enabled every allocation may
 * collect, so every GC value that must outlive the next allocation is
 * rooted immediately after creation (RN-A frozen root rules). */
#include "vm0_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static JResult cb_alloc_null(JState* s, const JValue* args, size_t argc,
                             JValue* out) {
    (void)args; (void)argc;
    /* Allocate two GC objects inside the callback: under stress each one
     * triggers a collection while the VM stack is deep. The first string
     * is rooted before the second allocation (stress discipline). */
    size_t mark = j_root_mark(s);
    JValue a;
    CHECK(j_string_new(s, "cb-alloc-a", 10, &a) == JR_OK);
    j_root_push(s, &a);
    JValue b;
    CHECK(j_string_new(s, "cb-alloc-b", 10, &b) == JR_OK);
    j_root_push(s, &b);
    CHECK(j_string_len(s, a) == 10 && j_string_len(s, b) == 10);
    j_root_restore(s, mark);
    *out = j_value_null();
    return JR_OK;
}

static JValue vm0_big1(JState* s, long long v) {
    return j_bigint_from_i64(s, (int64_t)v);
}

/* Binary-operand program. Stress-safe: the operands are rooted while the
 * function name string is allocated; the caller must root the returned
 * handle before its next allocation. */
static JValue vm0_bin_prog(JState* s, const char* name, JValue lhs, JValue rhs,
                           JOp op) {
    size_t mark = j_root_mark(s);
    j_root_push(s, &lhs);
    j_root_push(s, &rhs);
    JValue k[2];
    k[0] = lhs;
    k[1] = rhs;
    uint32_t code[4];
    code[0] = vm0_u(JO_LOAD_CONST, 0);
    code[1] = vm0_u(JO_LOAD_CONST, 1);
    code[2] = vm0_u(op, 0);
    code[3] = vm0_u(JO_RET, 0);
    JValue fn = vm0_fn(s, name, 0, 0, k, 2, code, 4);
    j_root_restore(s, mark);
    return fn;
}

/* fact with a self reference. Stress-safe: the constant bigint is rooted
 * while the function name string is allocated. */
static JValue vm0_fact_fn(JState* s) {
    size_t mark = j_root_mark(s);
    JValue k[2];
    k[0] = vm0_big1(s, 1);           /* one */
    k[1] = j_value_null();           /* self slot */
    j_root_push(s, &k[0]);
    uint32_t code[14];
    size_t ci = 0;
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 0);        /* 0  n */
    code[ci++] = vm0_u(JO_LOAD_CONST, 0);        /* 1  one */
    code[ci++] = vm0_u(JO_CMP_LT, 0);            /* 2  n < 1 */
    code[ci++] = vm0_u(JO_JUMP_IF_FALSE, 6);     /* 3  */
    code[ci++] = vm0_u(JO_LOAD_CONST, 0);        /* 4  ret 1 */
    code[ci++] = vm0_u(JO_RET, 0);               /* 5  */
    code[ci++] = vm0_u(JO_LOAD_CONST, 1);        /* 6  self */
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 0);        /* 7  n */
    code[ci++] = vm0_u(JO_LOAD_CONST, 0);        /* 8  one */
    code[ci++] = vm0_u(JO_SUB, 0);               /* 9  n - 1 */
    code[ci++] = vm0_u(JO_CALL, 1);              /* 10 */
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 0);        /* 11 */
    code[ci++] = vm0_u(JO_MUL, 0);               /* 12 */
    code[ci++] = vm0_u(JO_RET, 0);               /* 13 */
    CHECK_C(ci == 14);
    JValue fn = vm0_fn(s, "fact", 1, 1, k, 2, code, 14);
    j_vm_function_set_const(s, fn, 1, fn);
    j_root_restore(s, mark);
    return fn;
}

/* ---- VM-0-P-GC1: j_vm_run is safe end to end under stress ---- */

static void test_stress_runs(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    /* BIGINT arithmetic allocates on every ADD/SUB/MUL. */
    {
        JValue lhs = vm0_big(s, "999999999");
        j_root_push(s, &lhs);
        JValue rhs = vm0_big(s, "1");
        j_root_push(s, &rhs);
        JValue prog = vm0_bin_prog(s, "sadd", lhs, rhs, JO_ADD);
        j_root_push(s, &prog);
        JValue out;
        CHECK_C(j_vm_run(s, prog, NULL, 0, &out) == JR_OK);
        CHECK_C(vm0_big_is(s, out, "1000000000"));
        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }

    /* Recursion: every frame extension and bigint multiply collects. */
    {
        JValue fact = vm0_fact_fn(s);
        j_root_push(s, &fact);
        JValue args[1];
        args[0] = vm0_big1(s, 6);
        j_root_push(s, &args[0]);
        JValue out;
        CHECK_C(j_vm_run(s, fact, args, 1, &out) == JR_OK);
        CHECK_C(vm0_big_is(s, out, "720"));
        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }

    /* Native callback allocating mid-run. */
    {
        JValue nname = vm0_strz(s, "alloc");
        j_root_push(s, &nname);
        JValue nf = j_function_new(s, nname, 0, false, cb_alloc_null);
        j_root_push(s, &nf);
        JValue k[1];
        k[0] = nf;
        uint32_t code[3] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_CALL, 0),
                            vm0_u(JO_RET, 0)};
        JValue prog = vm0_fn(s, "callalloc", 0, 0, k, 1, code, 3);
        j_root_push(s, &prog);
        JValue out;
        CHECK_C(j_vm_run(s, prog, NULL, 0, &out) == JR_OK);
        CHECK_C(j_value_is_null(out));
        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }

    /* Bytecode-to-bytecode call under stress. */
    {
        uint32_t callee_code[4];
        callee_code[0] = vm0_u(JO_LOAD_LOCAL, 0);
        callee_code[1] = vm0_u(JO_LOAD_LOCAL, 1);
        callee_code[2] = vm0_u(JO_ADD, 0);
        callee_code[3] = vm0_u(JO_RET, 0);
        JValue callee = vm0_fn(s, "c2", 2, 2, NULL, 0, callee_code, 4);
        j_root_push(s, &callee);
        JValue k[3];
        k[0] = callee;
        k[1] = vm0_big1(s, 20);
        j_root_push(s, &k[1]);
        k[2] = vm0_big1(s, 22);
        j_root_push(s, &k[2]);
        uint32_t caller_code[5];
        caller_code[0] = vm0_u(JO_LOAD_CONST, 0);
        caller_code[1] = vm0_u(JO_LOAD_CONST, 1);
        caller_code[2] = vm0_u(JO_LOAD_CONST, 2);
        caller_code[3] = vm0_u(JO_CALL, 2);
        caller_code[4] = vm0_u(JO_RET, 0);
        JValue prog = vm0_fn(s, "c1", 0, 0, k, 3, caller_code, 5);
        j_root_push(s, &prog);
        JValue out;
        CHECK_C(j_vm_run(s, prog, NULL, 0, &out) == JR_OK);
        CHECK_C(vm0_big_is(s, out, "42"));
        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }

    j_gc_set_stress(s, false);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-GC2: root coverage (constants, module, functions) ---- */

static void test_roots_coverage(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* A rooted bytecode function keeps its whole constant pool reachable,
     * including containers holding further values (contract 6.1). */
    {
        JValue cstr = vm0_strz(s, "cstr");
        JValue carr = j_array_new(s);
        j_array_push(s, carr, vm0_strz(s, "inner"));
        j_array_push(s, carr, vm0_big1(s, 9));
        JValue cbig = vm0_big(s, "123");
        JValue consts[3] = {cstr, carr, cbig};
        uint32_t code[1] = {vm0_u(JO_RET, 0)};
        JValue fn = vm0_fn(s, "poolfn", 0, 0, consts, 3, code, 1);
        j_root_push(s, &fn);                 /* only fn is rooted */

        j_gc_collect(s);
        JValue c0 = j_vm_function_const_at(s, fn, 0);
        CHECK_C(j_value_is_string(c0) && j_string_len(s, c0) == 4);
        CHECK_C(memcmp(j_string_data(s, c0), "cstr", 4) == 0);
        JValue c1 = j_vm_function_const_at(s, fn, 1);
        CHECK_C(j_array_len(s, c1) == 2);
        JValue inner = j_array_get(s, c1, 0);
        CHECK_C(j_value_is_string(inner) && j_string_len(s, inner) == 5);
        CHECK_C(memcmp(j_string_data(s, inner), "inner", 5) == 0);
        JValue inner_big = j_array_get(s, c1, 1);
        CHECK_C(vm0_big_is(s, inner_big, "9"));
        JValue c2 = j_vm_function_const_at(s, fn, 2);
        CHECK_C(vm0_big_is(s, c2, "123"));

        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }

    /* A rooted module keeps its registered functions alive and runnable. */
    {
        JValue mname = vm0_strz(s, "m");
        JValue module = j_vm_module_new(s, mname);
        j_root_push(s, &module);

        JValue k1[1];
        k1[0] = vm0_big1(s, 5);
        uint32_t f1_code[2] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_RET, 0)};
        JValue f1 = vm0_fn(s, "f1", 0, 0, k1, 1, f1_code, 2);
        uint32_t f2_code[1] = {vm0_u(JO_RET, 0)};
        JValue f2 = vm0_fn(s, "f2", 0, 0, NULL, 0, f2_code, 1);
        CHECK_C(j_vm_module_add_function(s, module, f1) == JR_OK);
        CHECK_C(j_vm_module_add_function(s, module, f2) == JR_OK);
        /* module rooted; f1/f2/f-names referenced only through it. */

        j_gc_collect(s);
        CHECK_C(j_vm_module_function_count(s, module) == 2);
        JValue name1 = vm0_strz(s, "f1");
        JValue found = j_vm_module_find_function(s, module, name1);
        CHECK_C(found.tag == JV_BYTECODE_FN);
        CHECK_C(found.as.ptr == f1.as.ptr);
        JValue out;
        CHECK_C(j_vm_run(s, found, NULL, 0, &out) == JR_OK);
        CHECK_C(vm0_big_is(s, out, "5"));

        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }

    /* With no roots at all the whole family is collected. */
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    /* Idempotent. */
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* ---- VM-0-P-GC3: cycles through the constant pool are collectable ---- */

static void test_cycles(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* fn -> constants[0] -> fn self cycle, no external roots. */
    {
        uint32_t code[1] = {vm0_u(JO_RET, 0)};
        JValue k[1];
        k[0] = j_value_null();
        JValue fn = vm0_fn(s, "selfy", 0, 0, k, 1, code, 1);
        j_vm_function_set_const(s, fn, 0, fn);
        size_t before = j_gc_object_count(s);   /* name + fn = 2 */
        CHECK_C(before == 2);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);                        /* idempotent */
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }

    /* fn <-> module mutual cycle (module -> fn via registry, fn -> module
     * via constant slot), no external roots. */
    {
        JValue mname = vm0_strz(s, "m");
        JValue module = j_vm_module_new(s, mname);
        uint32_t code[1] = {vm0_u(JO_RET, 0)};
        JValue k[1];
        k[0] = j_value_null();
        JValue fn = vm0_fn(s, "f", 0, 0, k, 1, code, 1);
        CHECK_C(j_vm_module_add_function(s, module, fn) == JR_OK);
        j_vm_function_set_const(s, fn, 0, module);
        size_t before = j_gc_object_count(s);   /* m + m-name + f + f-name */
        CHECK_C(before == 4);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }

    /* Self cycle reachable only through a dying container chain. */
    {
        JValue arr = j_array_new(s);
        uint32_t code[1] = {vm0_u(JO_RET, 0)};
        JValue k[1];
        k[0] = j_value_null();
        JValue fn = vm0_fn(s, "held", 0, 0, k, 1, code, 1);
        j_vm_function_set_const(s, fn, 0, fn);
        j_array_push(s, arr, fn);               /* only the array holds fn */
        size_t before = j_gc_object_count(s);
        CHECK_C(before == 3);                   /* arr + fn + fn name */
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }

    j_rt_free(s);
}

/* ---- VM-0-P-GC4: churn, destructors, j_rt_free with live objects ---- */

static void test_churn_and_free(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    for (size_t round = 0; round < 5000; ++round) {
        /* Every round allocates the full object family: fn (name, string
         * constant, bigint constant, code, line table) and a module. */
        JValue k[2];
        k[0] = vm0_strz(s, "churn");
        k[1] = vm0_big1(s, 1);           /* program returns 1 + 1 = 2 */
        uint32_t code[4];
        code[0] = vm0_u(JO_LOAD_CONST, 1);
        code[1] = vm0_u(JO_LOAD_CONST, 1);
        code[2] = vm0_u(JO_ADD, 0);
        code[3] = vm0_u(JO_RET, 0);
        JValue fn = vm0_fn(s, "churnfn", 0, 0, k, 2, code, 4);
        uint32_t lines[4] = {1, 2, 3, 4};
        j_vm_function_set_line_table(s, fn, lines);

        JValue mname = vm0_strz(s, "mm");
        JValue module = j_vm_module_new(s, mname);
        CHECK_C(j_vm_module_add_function(s, module, fn) == JR_OK);
        CHECK_C(j_vm_module_function_count(s, module) == 1);

        if (round % 10 == 0) {
            /* Run without roots: the VM keeps everything alive during the
             * run, and the result dies right after. */
            JValue out;
            CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
            CHECK_C(vm0_big_is(s, out, "2"));
        }

        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));      /* nothing leaked */
    }

    /* j_rt_free with live (rooted) objects: no double-free, no crash. */
    {
        JValue k[1];
        k[0] = vm0_strz(s, "keep");
        uint32_t code[2] = {vm0_u(JO_LOAD_CONST, 0), vm0_u(JO_RET, 0)};
        JValue fn = vm0_fn(s, "atfree", 0, 0, k, 1, code, 2);
        uint32_t lines[2] = {7, 8};
        j_vm_function_set_line_table(s, fn, lines);
        JValue mname = vm0_strz(s, "fm");
        JValue module = j_vm_module_new(s, mname);
        CHECK_C(j_vm_module_add_function(s, module, fn) == JR_OK);
        j_root_push(s, &fn);
        j_root_push(s, &module);
        CHECK_C(j_gc_object_count(s) > 0);
        j_rt_free(s);                            /* frees everything */
    }
}

/* ---- VM-0-P-GC5: the stack buffer root follows realloc under stress ---- */

static void test_buffer_root_realloc(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    /* 300 pushes (same BIGINT constant) then 299 ADDs: the stack grows
     * 64 -> 128 -> 256 -> 512 while every ADD allocates (stress collects
     * run mid-growth). The result must be exactly 300. */
    {
        JValue k[1];
        k[0] = vm0_big1(s, 1);
        j_root_push(s, &k[0]);
        uint32_t code[600];
        size_t ci = 0;
        for (size_t i = 0; i < 300; ++i) code[ci++] = vm0_u(JO_LOAD_CONST, 0);
        for (size_t i = 0; i < 299; ++i) code[ci++] = vm0_u(JO_ADD, 0);
        code[ci++] = vm0_u(JO_RET, 0);
        CHECK_C(ci == 600);
        JValue fn = vm0_fn(s, "deep300", 0, 0, k, 1, code, 600);
        j_root_push(s, &fn);
        JValue out;
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK_C(vm0_big_is(s, out, "300"));
        /* White-box: the buffer really grew past its initial 64 slots, so
         * the mark had to follow a moved buffer at least three times. */
        CHECK_C(s->vm.stack_cap >= 301);
        CHECK_C(s->vm.stack_cap >= 512);         /* growth policy x2 */
        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }

    /* Deep operand stack plus a native callback that allocates mid-run. */
    {
        JValue nname = vm0_strz(s, "alloc2");
        j_root_push(s, &nname);
        JValue nf = j_function_new(s, nname, 0, false, cb_alloc_null);
        j_root_push(s, &nf);
        JValue k[2];
        k[0] = nf;
        k[1] = vm0_big1(s, 1);
        j_root_push(s, &k[1]);
        uint32_t code[302];
        size_t ci = 0;
        code[ci++] = vm0_u(JO_LOAD_CONST, 0);    /* callback */
        code[ci++] = vm0_u(JO_CALL, 0);          /* allocates mid-run */
        for (size_t i = 0; i < 150; ++i) code[ci++] = vm0_u(JO_LOAD_CONST, 1);
        for (size_t i = 0; i < 149; ++i) code[ci++] = vm0_u(JO_ADD, 0);
        code[ci++] = vm0_u(JO_RET, 0);
        CHECK_C(ci == 302);
        JValue fn = vm0_fn(s, "deepcall", 0, 0, k, 2, code, 302);
        j_root_push(s, &fn);
        JValue out;
        JResult rr = j_vm_run(s, fn, NULL, 0, &out);
        if (rr != JR_OK) {
            JVmErrorInfo e2;
            j_vm_last_error(s, &e2);
            fprintf(stderr,
                    "deepcall FAILED r=%d err{code=%d ip=%zu line=%u}\n",
                    (int)rr, (int)e2.code, e2.ip, e2.line);
        }
        CHECK_C(rr == JR_OK);
        CHECK_C(vm0_big_is(s, out, "150"));
        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }

    /* Strings survive on the deep operand stack across stress collections:
     * push a string, bury it under values, then EQ it back out. */
    {
        JValue k[2];
        k[0] = vm0_strz(s, "survivor");
        j_root_push(s, &k[0]);
        k[1] = vm0_big1(s, 1);
        j_root_push(s, &k[1]);
        uint32_t code[202];
        size_t ci = 0;
        code[ci++] = vm0_u(JO_LOAD_CONST, 0);    /* the string */
        for (size_t i = 0; i < 100; ++i) code[ci++] = vm0_u(JO_LOAD_CONST, 1);
        for (size_t i = 0; i < 99; ++i) code[ci++] = vm0_u(JO_ADD, 0);
        code[ci++] = vm0_u(JO_EQ, 0);            /* string vs bigint sum */
        code[ci++] = vm0_u(JO_RET, 0);
        CHECK_C(ci == 202);
        JValue fn = vm0_fn(s, "survive", 0, 0, k, 2, code, 202);
        j_root_push(s, &fn);
        JValue out;
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        /* Cross-tag EQ is false, but the string must still be intact (not
         * reclaimed) when EQ reads it. */
        CHECK_C(out.tag == JV_BOOL && out.as.b == false);
        /* The pool string is still valid through the function. */
        JValue c0 = j_vm_function_const_at(s, fn, 0);
        CHECK_C(j_string_len(s, c0) == 8);
        CHECK_C(memcmp(j_string_data(s, c0), "survivor", 8) == 0);
        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }

    j_gc_set_stress(s, false);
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
    fprintf(stderr, "gc: stress_runs\n"); test_stress_runs();
    fprintf(stderr, "gc: roots_coverage\n"); test_roots_coverage();
    fprintf(stderr, "gc: cycles\n"); test_cycles();
    fprintf(stderr, "gc: churn_and_free\n"); test_churn_and_free();
    fprintf(stderr, "gc: buffer_root_realloc\n"); test_buffer_root_realloc();
    return vm0_report("test_vm0_gc");
}
