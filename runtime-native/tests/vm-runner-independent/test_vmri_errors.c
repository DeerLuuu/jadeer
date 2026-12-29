/* Independent verification: A1 runner diagnostics — uncaught throwable
 * display blocks, caught exceptions, VM-internal runtime error classes
 * (exit 5 + code-name + fn:line), and the exit 0/1/5 discrimination.
 *
 * Contract: docs/JADEER_VM_RUNNER_CONTRACT.md sections 8/9 and matrix rows
 * A1-P-10, A1-P-11, A1-P-13, A1-N-04, A1-N-05.  Expected bytes follow the
 * frozen VM-0/RN-D semantics (last_error.fn/line of the failing unit). */
#include "vmri_check.h"

#define VMRI_TIMEOUT 120000u

/* main() { throw t; } with an explicit line table; `lines` must hold
 * code_len entries (the setter copies that many). */
static void vmri_module_thrower_lines(VmriFixture* f, JValue t,
                                      const uint32_t* lines) {
    JValue k[1];
    uint32_t c[3];
    JValue fn;
    k[0] = t;
    c[0] = vmri_enc(JO_LOAD_CONST, 0);
    c[1] = vmri_enc(JO_THROW, 0);
    c[2] = vmri_enc(JO_RET, 0);
    fn = vmri_fn(f->s, "main", 0, 0, k, 1, c, 3);
    j_vm_function_set_line_table(f->s, fn, lines);
    vmri_add(f->s, f->mod, fn);
}

/* ---- A1-P-10: the uncaught display block ---- */

static void test_uncaught_single(void) {
    VmriFixture f;
    VmriRun r;

    /* With a line table: THROW unit (ip 1) reports its table line. */
    vmri_fixture_begin(&f, "_uncaught_lines.jbc");
    {
        JValue cls = vmri_class(f.s, "ValueError", j_value_null());
        JValue thr = j_throwable_new(f.s, cls, vmri_str(f.s, "boom"),
                                     j_value_null());
        uint32_t lines[3];
        j_root_push(f.s, &thr);
        lines[0] = 41;
        lines[1] = 42;
        lines[2] = 43;
        vmri_module_thrower_lines(&f, thr, lines);
    }
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 1, NULL,
                     vmri_uncaught_msg("ValueError", "boom", "main", 42,
                                       NULL, 0));
    vmri_run_free(&r);
    vmri_fixture_end(&f);

    /* Without a line table the origin line prints as 0. */
    vmri_fixture_begin(&f, "_uncaught_nolines.jbc");
    {
        JValue cls = vmri_class(f.s, "ValueError", j_value_null());
        JValue thr = j_throwable_new(f.s, cls, vmri_str(f.s, "boom"),
                                     j_value_null());
        j_root_push(f.s, &thr);
        vmri_module_thrower(&f, thr);
    }
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 1, NULL,
                     vmri_uncaught_msg("ValueError", "boom", "main", 0,
                                       NULL, 0));
    vmri_run_free(&r);
    vmri_fixture_end(&f);

    /* Message-less throwable: no ": " segment on line 1. */
    vmri_fixture_begin(&f, "_uncaught_silent.jbc");
    {
        JValue cls = vmri_class(f.s, "SilentErr", j_value_null());
        JValue thr = j_throwable_new(f.s, cls, j_value_null(),
                                     j_value_null());
        j_root_push(f.s, &thr);
        vmri_module_thrower(&f, thr);
    }
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 1, NULL,
                     vmri_uncaught_msg("SilentErr", NULL, "main", 0,
                                       NULL, 0));
    vmri_run_free(&r);
    vmri_fixture_end(&f);
}

/* Three-level cause chain: top-level `at` line, then one `Caused by:` per
 * cause level; cause lines carry no `at` line. */
static void test_uncaught_cause_chain(void) {
    VmriFixture f;
    VmriRun r;
    JValue leaf_cls;
    JValue mid_cls;
    JValue top_cls;
    JValue leaf;
    JValue mid;
    JValue top;
    const char* causes[2];

    vmri_fixture_begin(&f, "_chain.jbc");
    leaf_cls = vmri_class(f.s, "LeafErr", j_value_null());
    j_root_push(f.s, &leaf_cls);
    mid_cls = vmri_class(f.s, "MidErr", leaf_cls);
    j_root_push(f.s, &mid_cls);
    top_cls = vmri_class(f.s, "TopErr", j_value_null());
    j_root_push(f.s, &top_cls);
    leaf = j_throwable_new(f.s, leaf_cls, vmri_str(f.s, "leaf"),
                           j_value_null());
    j_root_push(f.s, &leaf);
    mid = j_throwable_new(f.s, mid_cls, vmri_str(f.s, "mid"), leaf);
    j_root_push(f.s, &mid);
    top = j_throwable_new(f.s, top_cls, vmri_str(f.s, "top"), mid);
    j_root_push(f.s, &top);

    vmri_module_thrower(&f, top);
    vmri_fixture_write(&f);

    causes[0] = "MidErr: mid";
    causes[1] = "LeafErr: leaf";
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 1, NULL,
                     vmri_uncaught_msg("TopErr", "top", "main", 0,
                                       causes, 2));
    vmri_run_free(&r);
    vmri_fixture_end(&f);
}

/* ---- A1-P-13: a program catching its own throw exits 0, stderr empty ---- */

static void test_caught_exception(void) {
    VmriFixture f;
    VmriRun r;

    vmri_fixture_begin(&f, "_caught.jbc");
    {
        JValue cls = vmri_class(f.s, "Boom", j_value_null());
        JValue thr = j_throwable_new(f.s, cls, vmri_str(f.s, "x"),
                                     j_value_null());
        JValue k[2];
        uint32_t c[8];
        JValue fn;
        JVmExEntry ex[1];
        j_root_push(f.s, &thr);
        k[0] = thr;      /* the thrown value          */
        k[1] = j_value_null(); /* wildcard class constant  */
        c[0] = vmri_enc(JO_LOAD_CONST, 0);
        c[1] = vmri_enc(JO_THROW, 0);
        c[2] = vmri_enc(JO_JUMP, 6);       /* guard past the handler */
        c[3] = vmri_enc(JO_STORE_LOCAL, 0); /* handler: save throwable */
        c[4] = vmri_enc(JO_LOAD_LOCAL, 0);
        c[5] = vmri_enc(JO_POP, 0);
        c[6] = vmri_enc(JO_LOAD_NULL, 0);
        c[7] = vmri_enc(JO_RET, 0);
        fn = vmri_fn(f.s, "main", 0, 1, k, 2, c, 8);
        ex[0].start = 0;
        ex[0].end = 2;
        ex[0].handler = 3;
        ex[0].kind = (uint32_t)JVX_EXCEPT;
        ex[0].cls_const = 1;
        j_vm_function_set_ex_table(f.s, fn, ex, 1);
        vmri_add(f.s, f.mod, fn);
    }
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);
    vmri_fixture_end(&f);
}

/* ---- A1-N-04: VM-internal runtime errors (exit 5, code-name, fn:line) -- */

static void test_runtime_error_classes(void) {
    VmriRun r;

    /* bad-tag: ADD BIGINT x FLOAT. */
    {
        VmriFixture f;
        JValue k[2];
        uint32_t c[4];
        uint32_t lines[4];
        vmri_fixture_begin(&f, "_badtag.jbc");
        k[0] = j_bigint_from_i64(f.s, 1);
        k[1] = j_value_float(2.5);
        c[0] = vmri_enc(JO_LOAD_CONST, 0);
        c[1] = vmri_enc(JO_LOAD_CONST, 1);
        c[2] = vmri_enc(JO_ADD, 0);
        c[3] = vmri_enc(JO_RET, 0);
        lines[0] = 1;
        lines[1] = 2;
        lines[2] = 3;
        lines[3] = 4;
        {
            JValue fn = vmri_fn(f.s, "main", 0, 0, k, 2, c, 4);
            j_vm_function_set_line_table(f.s, fn, lines);
            vmri_add(f.s, f.mod, fn);
        }
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL, vmri_runtime_msg("bad-tag", "main", 3));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* arity: CALL argc mismatch reported at the calling frame. */
    {
        VmriFixture f;
        JValue callee;
        JValue k[3];
        uint32_t cc[1];
        uint32_t c[4];
        uint32_t lines[4];
        vmri_fixture_begin(&f, "_arityerr.jbc");
        cc[0] = vmri_enc(JO_RET, 0);
        callee = vmri_fn(f.s, "callee", 0, 0, NULL, 0, cc, 1);
        j_root_push(f.s, &callee);
        vmri_add(f.s, f.mod, callee);
        k[0] = callee;
        k[1] = j_bigint_from_i64(f.s, 7);
        k[2] = j_value_null();
        c[0] = vmri_enc(JO_LOAD_CONST, 0);
        c[1] = vmri_enc(JO_LOAD_CONST, 1);
        c[2] = vmri_enc(JO_CALL, 1); /* callee expects 0 args */
        c[3] = vmri_enc(JO_RET, 0);
        lines[0] = 5;
        lines[1] = 6;
        lines[2] = 7;
        lines[3] = 8;
        {
            JValue fn = vmri_fn(f.s, "main", 0, 0, k, 3, c, 4);
            j_vm_function_set_line_table(f.s, fn, lines);
            vmri_add(f.s, f.mod, fn);
        }
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL, vmri_runtime_msg("arity", "main", 7));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* vm-stack-overflow: unbounded self-recursion hits the depth 256
     * default; the recursive function is the entry (named main), and the
     * failing CALL is at unit 1 (line table value 2). */
    {
        VmriFixture f;
        JValue fn;
        JValue k[1];
        uint32_t c[3];
        uint32_t lines[3];
        vmri_fixture_begin(&f, "_deepover.jbc");
        k[0] = j_value_null();
        c[0] = vmri_enc(JO_LOAD_CONST, 0);
        c[1] = vmri_enc(JO_CALL, 0);
        c[2] = vmri_enc(JO_RET, 0);
        lines[0] = 1;
        lines[1] = 2;
        lines[2] = 3;
        fn = vmri_fn(f.s, "main", 0, 0, k, 1, c, 3);
        j_vm_function_set_const(f.s, fn, 0, fn); /* self-constant */
        j_vm_function_set_line_table(f.s, fn, lines);
        vmri_add(f.s, f.mod, fn);
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL,
                         vmri_runtime_msg("vm-stack-overflow", "main", 2));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* step-limit: --max-steps 5 stops the 9-unit straight-line program at
     * unit 5 (the 6th step); line table maps unit 5 -> 6. */
    {
        VmriFixture f;
        JValue k[1];
        uint32_t c[10];
        uint32_t lines[10];
        const char* args[] = {"--max-steps", "5"};
        size_t i;
        vmri_fixture_begin(&f, "_steplim.jbc");
        k[0] = j_bigint_from_i64(f.s, 42);
        for (i = 0; i < 8; ++i) {
            c[i] = vmri_enc(JO_LOAD_CONST, 0);
            lines[i] = (uint32_t)i + 1;
        }
        c[8] = vmri_enc(JO_RET, 0);
        lines[8] = 9;
        {
            JValue fn = vmri_fn(f.s, "main", 0, 0, k, 1, c, 9);
            j_vm_function_set_line_table(f.s, fn, lines);
            vmri_add(f.s, f.mod, fn);
        }
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, args, 2, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL,
                         vmri_runtime_msg("step-limit", "main", 6));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* async v1 migration (contract section 8.1 + 9.2 item 4): the runner now
     * always enters through j_async_run_main, so the entry runs as a task.
     * AWAIT of a non-task value (JV_NULL here) is bad-tag at the same unit,
     * not the old direct-j_vm_run bad-state. */
    {
        VmriFixture f;
        uint32_t c[3];
        uint32_t lines[3];
        vmri_fixture_begin(&f, "_await.jbc");
        c[0] = vmri_enc(JO_LOAD_NULL, 0);
        c[1] = vmri_enc(JO_AWAIT, 0);
        c[2] = vmri_enc(JO_RET, 0);
        lines[0] = 4;
        lines[1] = 5;
        lines[2] = 6;
        {
            JValue fn = vmri_fn(f.s, "main", 0, 0, NULL, 0, c, 3);
            j_vm_function_set_line_table(f.s, fn, lines);
            vmri_add(f.s, f.mod, fn);
        }
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL, vmri_runtime_msg("bad-tag", "main", 5));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* async v1 migration: the entry runs as a task, so JO_YIELD is a legal
     * cooperative yield.  [YIELD, RET] resumes after the yield and completes
     * normally (exit 0, empty stdout/stderr) instead of the old bad-state. */
    {
        VmriFixture f;
        uint32_t c[2];
        vmri_fixture_begin(&f, "_yield.jbc");
        c[0] = vmri_enc(JO_YIELD, 0);
        c[1] = vmri_enc(JO_RET, 0);
        vmri_add(f.s, f.mod, vmri_fn(f.s, "main", 0, 0, NULL, 0, c, 2));
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 0, NULL, NULL);
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* unhashable: NaN dict key. */
    {
        VmriFixture f;
        JValue nan_v;
        JValue k[2];
        uint32_t c[5];
        volatile double zero = 0.0;
        vmri_fixture_begin(&f, "_unhash.jbc");
        nan_v = j_value_float(zero / zero - zero); /* NaN */
        k[0] = nan_v;        /* key     */
        k[1] = j_value_null(); /* value   */
        c[0] = vmri_enc(JO_NEW_DICT, 0);
        c[1] = vmri_enc(JO_LOAD_CONST, 0);
        c[2] = vmri_enc(JO_LOAD_CONST, 1);
        c[3] = vmri_enc(JO_DICT_PUT, 0);
        c[4] = vmri_enc(JO_RET, 0);
        vmri_add(f.s, f.mod, vmri_fn(f.s, "main", 0, 0, k, 2, c, 5));
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL,
                         vmri_runtime_msg("unhashable", "main", 0));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* div-zero: floordiv by zero (bonus code-name coverage). */
    {
        VmriFixture f;
        JValue k[2];
        uint32_t c[4];
        vmri_fixture_begin(&f, "_divzero.jbc");
        k[0] = j_bigint_from_i64(f.s, 10);
        k[1] = j_bigint_from_i64(f.s, 0);
        c[0] = vmri_enc(JO_LOAD_CONST, 0);
        c[1] = vmri_enc(JO_LOAD_CONST, 1);
        c[2] = vmri_enc(JO_FLOORDIV, 0);
        c[3] = vmri_enc(JO_RET, 0);
        vmri_add(f.s, f.mod, vmri_fn(f.s, "main", 0, 0, k, 2, c, 4));
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL, vmri_runtime_msg("div-zero", "main", 0));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* bad-value: negative power exponent (bonus code-name coverage). */
    {
        VmriFixture f;
        JValue neg;
        JValue k[2];
        uint32_t c[4];
        vmri_fixture_begin(&f, "_badval.jbc");
        neg = j_bigint_from_i64(f.s, -3);
        j_root_push(f.s, &neg);
        k[0] = j_bigint_from_i64(f.s, 2);
        k[1] = neg;
        c[0] = vmri_enc(JO_LOAD_CONST, 0);
        c[1] = vmri_enc(JO_LOAD_CONST, 1);
        c[2] = vmri_enc(JO_POW, 0);
        c[3] = vmri_enc(JO_RET, 0);
        vmri_add(f.s, f.mod, vmri_fn(f.s, "main", 0, 0, k, 2, c, 4));
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL, vmri_runtime_msg("bad-value", "main", 0));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }
}

/* ---- A1-N-05: exit 0 / 1 / 5 are mutually exclusive and message-exact -- */

static void test_exit_discrimination(void) {
    VmriRun r;

    /* Same thrower shape: uncaught -> exit 1 + Uncaught block. */
    {
        VmriFixture f;
        vmri_fixture_begin(&f, "_d_uncaught.jbc");
        {
            JValue cls = vmri_class(f.s, "TypeError", j_value_null());
            JValue thr = j_throwable_new(f.s, cls, vmri_str(f.s, "no"),
                                         j_value_null());
            j_root_push(f.s, &thr);
            vmri_module_thrower(&f, thr);
        }
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 1, NULL,
                         vmri_uncaught_msg("TypeError", "no", "main", 0,
                                           NULL, 0));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* Internal type error: exit 5 + runtime error line. */
    {
        VmriFixture f;
        JValue k[2];
        uint32_t c[4];
        vmri_fixture_begin(&f, "_d_runtime.jbc");
        k[0] = j_bigint_from_i64(f.s, 1);
        k[1] = j_value_float(2.5);
        c[0] = vmri_enc(JO_LOAD_CONST, 0);
        c[1] = vmri_enc(JO_LOAD_CONST, 1);
        c[2] = vmri_enc(JO_ADD, 0);
        c[3] = vmri_enc(JO_RET, 0);
        vmri_add(f.s, f.mod, vmri_fn(f.s, "main", 0, 0, k, 2, c, 4));
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL, vmri_runtime_msg("bad-tag", "main", 0));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* A clean module: exit 0, no output (contrast member). */
    {
        VmriFixture f;
        vmri_fixture_begin(&f, "_d_ok.jbc");
        vmri_module_ok_main(&f);
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }
}

int main(int argc, char** argv) {
    vmri_set_runner(argc, argv);
    test_uncaught_single();
    test_uncaught_cause_chain();
    test_caught_exception();
    test_runtime_error_classes();
    test_exit_discrimination();
    return vmri_report("vmri errors");
}
