/* Independent verification: A1 runner limits plumbing, long runs, GC
 * default behavior, and tool robustness under churn.
 *
 * Contract: docs/JADEER_VM_RUNNER_CONTRACT.md sections 3.2/7.1/9 and
 * matrix rows A1-P-07, A1-GC-01..04, A1-N-04 (CLI limits override),
 * A1-N-07 (no-crash regression).  Step accounting (one unit = one step)
 * is the frozen VM-0 semantics the CLI budgets map onto. */
#include "vmri_check.h"

#define VMRI_TIMEOUT 120000u
#define VMRI_TIMEOUT_LONG 300000u

/* Countdown loop module: main loops `count` times, ~9 steps per iteration
 * (well over budget for the tiny-budget cases, under for the P-07 case). */
static void vmri_module_loop(VmriFixture* f, long long count) {
    char text[32];
    JValue n;
    JValue zero;
    JValue one;
    JValue k[3];
    uint32_t c[13];

    CHECK(snprintf(text, sizeof text, "%lld", count) >= 0);
    CHECK(j_bigint_parse(f->s, text, strlen(text), &n) == JR_OK);
    zero = j_bigint_from_i64(f->s, 0);
    one = j_bigint_from_i64(f->s, 1);
    j_root_push(f->s, &n);
    k[0] = n;
    k[1] = zero;
    k[2] = one;
    c[0] = vmri_enc(JO_LOAD_CONST, 0);
    c[1] = vmri_enc(JO_STORE_LOCAL, 0);
    c[2] = vmri_enc(JO_LOAD_LOCAL, 0);
    c[3] = vmri_enc(JO_LOAD_CONST, 1);
    c[4] = vmri_enc(JO_EQ, 0);
    c[5] = vmri_enc(JO_JUMP_IF_TRUE, 11);
    c[6] = vmri_enc(JO_LOAD_LOCAL, 0);
    c[7] = vmri_enc(JO_LOAD_CONST, 2);
    c[8] = vmri_enc(JO_SUB, 0);
    c[9] = vmri_enc(JO_STORE_LOCAL, 0);
    c[10] = vmri_enc(JO_JUMP, 2);
    c[11] = vmri_enc(JO_LOAD_NULL, 0);
    c[12] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod, vmri_fn(f->s, "main", 0, 1, k, 3, c, 13));
}

/* Recursion module: d(n) recurses to n==0; main calls d(depth). */
static void vmri_module_recursion(VmriFixture* f, long long depth) {
    char text[32];
    JValue d;
    JValue one = j_bigint_from_i64(f->s, 1);
    JValue k_d[2];
    uint32_t c_d[12];
    uint32_t c_main[5];
    JValue k_main[2];
    JValue n;

    CHECK(snprintf(text, sizeof text, "%lld", depth) >= 0);
    CHECK(j_bigint_parse(f->s, text, strlen(text), &n) == JR_OK);
    j_root_push(f->s, &n);

    /* d(n): if n < 1 return null; else d(n-1), pop, return null. */
    k_d[0] = j_value_null(); /* self, filled below */
    k_d[1] = one;
    c_d[0] = vmri_enc(JO_LOAD_LOCAL, 0);
    c_d[1] = vmri_enc(JO_LOAD_CONST, 1);
    c_d[2] = vmri_enc(JO_CMP_LT, 0);
    c_d[3] = vmri_enc(JO_JUMP_IF_TRUE, 10);
    c_d[4] = vmri_enc(JO_LOAD_CONST, 0);
    c_d[5] = vmri_enc(JO_LOAD_LOCAL, 0);
    c_d[6] = vmri_enc(JO_LOAD_CONST, 1);
    c_d[7] = vmri_enc(JO_SUB, 0);
    c_d[8] = vmri_enc(JO_CALL, 1);
    c_d[9] = vmri_enc(JO_POP, 0);
    c_d[10] = vmri_enc(JO_LOAD_NULL, 0);
    c_d[11] = vmri_enc(JO_RET, 0);
    d = vmri_fn(f->s, "d", 1, 1, k_d, 2, c_d, 12);
    j_root_push(f->s, &d);
    j_vm_function_set_const(f->s, d, 0, d); /* self-reference */
    vmri_add(f->s, f->mod, d);

    /* main: d(depth), pop, return. */
    k_main[0] = d;
    k_main[1] = n;
    c_main[0] = vmri_enc(JO_LOAD_CONST, 0);
    c_main[1] = vmri_enc(JO_LOAD_CONST, 1);
    c_main[2] = vmri_enc(JO_CALL, 1);
    c_main[3] = vmri_enc(JO_POP, 0);
    c_main[4] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod, vmri_fn(f->s, "main", 0, 0, k_main, 2, c_main, 5));
    j_root_restore(f->s, f->mark);
}

/* ---- A1-P-07: a budgeted loop completes under --max-steps 100000 ---- */

static void test_limits_effective(void) {
    VmriRun r;

    {
        VmriFixture f;
        const char* args[] = {"--max-steps", "100000"};
        vmri_fixture_begin(&f, "_lim.jbc");
        vmri_module_loop(&f, 10000); /* ~90017 steps */
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, args, 2, VMRI_TIMEOUT_LONG, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
        /* Default budget passes the same program (comparison run). */
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT_LONG, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
        /* Options before the module path (module anywhere, contract 3.1). */
        {
            const char* pre[] = {"--max-steps", "100000"};
            /* Build the reordered argv: option first, module last. */
            const char* argv[] = {pre[0], pre[1], f.path};
            vmri_run(argv, 3, NULL, VMRI_TIMEOUT_LONG, &r);
            vmri_expect_ok(&r);
            vmri_run_free(&r);
        }
        /* 0 restores the runtime default (contract 3.2). */
        {
            const char* zeros[] = {"--max-steps", "0", "--max-depth", "0",
                                   "--max-stack-slots", "0"};
            vmri_run_fixture(&f, zeros, 6, VMRI_TIMEOUT_LONG, &r);
            vmri_expect_ok(&r);
            vmri_run_free(&r);
        }
        vmri_fixture_end(&f);
    }
}

/* ---- A1-N-04 (limits part): a tiny CLI budget overrides the program ---- */

static void test_tiny_budget_fails_cleanly(void) {
    VmriRun r;
    VmriFixture f;
    const char* args[] = {"--max-steps", "100"};

    vmri_fixture_begin(&f, "_tinylim.jbc");
    vmri_module_loop(&f, 10000);
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, args, 2, VMRI_TIMEOUT_LONG, &r);
    vmri_expect_full(&r, 5, NULL, vmri_runtime_msg("step-limit", "main", 0));
    vmri_run_free(&r);
    vmri_fixture_end(&f);
}

/* ---- A1-GC-02: unlimited steps / unlimited depth ---- */

static void test_unlimited_budgets(void) {
    VmriRun r;

    /* ~10.8M steps: beyond the 10M default, fine under unlimited. */
    {
        VmriFixture f;
        const char* unlim[] = {"--max-steps", "unlimited"};
        vmri_fixture_begin(&f, "_longrun.jbc");
        vmri_module_loop(&f, 1200000);
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, unlim, 2, VMRI_TIMEOUT_LONG, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
        /* Default budget on the same module: step-limit at the first unit
         * whose one-based position exceeds 10000000 (unit 10, no table). */
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT_LONG, &r);
        vmri_expect_full(&r, 5, NULL,
                         vmri_runtime_msg("step-limit", "main", 0));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* Depth 1000 recursion: rejected at the default 256, completes with
     * --max-depth unlimited (stack slots stay within the default). */
    {
        VmriFixture f;
        const char* unlim[] = {"--max-depth", "unlimited"};
        const char* tiny[] = {"--max-depth", "10"};
        const char* zero[] = {"--max-depth", "0"};
        vmri_fixture_begin(&f, "_deepunlim.jbc");
        vmri_module_recursion(&f, 1000);
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, unlim, 2, VMRI_TIMEOUT_LONG, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL,
                         vmri_runtime_msg("vm-stack-overflow", "d", 0));
        vmri_run_free(&r);
        /* An explicit tiny depth overflows even earlier; 0 restores the
         * default behavior (same classification as no option). */
        vmri_run_fixture(&f, tiny, 2, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL,
                         vmri_runtime_msg("vm-stack-overflow", "d", 0));
        vmri_run_free(&r);
        vmri_run_fixture(&f, zero, 2, VMRI_TIMEOUT, &r);
        vmri_expect_full(&r, 5, NULL,
                         vmri_runtime_msg("vm-stack-overflow", "d", 0));
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }
}

/* ---- A1-GC-03: deep-but-legal recursion plus a deep operand stack ---- */

static void test_within_defaults(void) {
    VmriRun r;

    {
        VmriFixture f;
        vmri_fixture_begin(&f, "_deep250.jbc");
        vmri_module_recursion(&f, 250); /* 251 frames < 256 default */
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* 5000-deep operand stack (far below the 1<<20 slot default). */
    {
        VmriFixture f;
        static uint32_t c[10001];
        JValue k[1];
        size_t i;
        vmri_fixture_begin(&f, "_widestack.jbc");
        k[0] = j_bigint_from_i64(f.s, 7);
        for (i = 0; i < 5000; ++i) {
            c[i] = vmri_enc(JO_LOAD_CONST, 0);
            c[5000 + i] = vmri_enc(JO_POP, 0);
        }
        c[10000] = vmri_enc(JO_RET, 0);
        vmri_add(f.s, f.mod, vmri_fn(f.s, "main", 0, 0, k, 1, c, 10001));
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT_LONG, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }
}

/* ---- A1-GC-04: default GC under allocation churn; no stress switches ---- */

static void test_gc_churn_and_no_stress_switch(void) {
    VmriRun r;

    /* 200k allocated dicts pushed into an array: default GC behavior,
     * no CLI stress control exists, exit 0. */
    {
        VmriFixture f;
        uint32_t c[19];
        JValue k[3];
        JValue n;
        JValue zero;
        JValue one;
        vmri_fixture_begin(&f, "_churn.jbc");
        CHECK(j_bigint_parse(f.s, "200000", 6, &n) == JR_OK);
        zero = j_bigint_from_i64(f.s, 0);
        one = j_bigint_from_i64(f.s, 1);
        j_root_push(f.s, &n);
        k[0] = n;
        k[1] = zero;
        k[2] = one;
        c[0] = vmri_enc(JO_NEW_ARRAY, 0);
        c[1] = vmri_enc(JO_STORE_LOCAL, 0);
        c[2] = vmri_enc(JO_LOAD_CONST, 0);
        c[3] = vmri_enc(JO_STORE_LOCAL, 1);
        c[4] = vmri_enc(JO_LOAD_LOCAL, 1);
        c[5] = vmri_enc(JO_LOAD_CONST, 1);
        c[6] = vmri_enc(JO_CMP_GT, 0);
        c[7] = vmri_enc(JO_JUMP_IF_TRUE, 16);
        c[8] = vmri_enc(JO_LOAD_LOCAL, 0);
        c[9] = vmri_enc(JO_NEW_DICT, 0);
        c[10] = vmri_enc(JO_ARRAY_PUSH, 0);
        c[11] = vmri_enc(JO_LOAD_LOCAL, 1);
        c[12] = vmri_enc(JO_LOAD_CONST, 2);
        c[13] = vmri_enc(JO_SUB, 0);
        c[14] = vmri_enc(JO_STORE_LOCAL, 1);
        c[15] = vmri_enc(JO_JUMP, 4);
        /* The array lives in local 0 (STORE_LOCAL consumed the operand), so
         * the exit path returns null directly — no residual POP. */
        c[16] = vmri_enc(JO_LOAD_NULL, 0);
        c[17] = vmri_enc(JO_RET, 0);
        vmri_add(f.s, f.mod,
                 vmri_fn(f.s, "main", 0, 2, k, 3, c, 18));
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT_LONG, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }

    /* The runner must not grow GC/dev switches (contract 11/14.9). */
    {
        VmriFixture f;
        const char* stress[] = {"--stress"};
        const char* collect[] = {"--gc-collect", "x"};
        vmri_fixture_begin(&f, "_nostress.jbc");
        vmri_module_ok_main(&f);
        vmri_fixture_write(&f);
        vmri_run_fixture(&f, stress, 1, VMRI_TIMEOUT, &r);
        vmri_expect_usage(&r, "unknown option '--stress'");
        vmri_run_free(&r);
        vmri_run_fixture(&f, collect, 2, VMRI_TIMEOUT, &r);
        vmri_expect_usage(&r, "unknown option '--gc-collect'");
        vmri_run_free(&r);
        vmri_fixture_end(&f);
    }
}

/* ---- Churn: repeated mixed runs stay byte-stable and crash-free ---- */

static void test_churn_stability(void) {
    VmriFixture f;
    VmriFixture bad;
    VmriRun r;
    int round;

    vmri_fixture_begin(&f, "_churn_ok.jbc");
    vmri_module_const_ret_main(&f, j_value_float(1.5));
    vmri_fixture_write(&f);

    vmri_fixture_begin(&bad, "_churn_bad.jbc");
    vmri_module_ok_main(&bad);

    for (round = 0; round < 12; ++round) {
        /* Valid run: exit 0 every time. */
        vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
        /* Usage error: byte-identical every time. */
        {
            const char* args[] = {"--bogus"};
            vmri_run_fixture(&f, args, 1, VMRI_TIMEOUT, &r);
            vmri_expect_usage(&r, "unknown option '--bogus'");
            vmri_run_free(&r);
        }
        /* Corrupt image: same classification every time. */
        {
            char bad_path[400];
            const char* args[] = {bad_path};
            CHECK(snprintf(bad_path, sizeof bad_path, "%s.x", bad.path) >= 0);
            vmri_write_bad_image(bad.s, bad.mod, bad_path,
                                 VMRI_BAD_CHECKSUM);
            vmri_run(args, 1, NULL, VMRI_TIMEOUT, &r);
            vmri_expect_load(&r, bad_path, "invalid bytecode image");
            vmri_run_free(&r);
            remove(bad_path);
        }
    }
    vmri_fixture_end(&f);
    vmri_fixture_end(&bad);

    /* Main regression after the churn: a fresh valid run still exits 0. */
    {
        VmriFixture fin;
        vmri_fixture_begin(&fin, "_churn_final.jbc");
        vmri_module_ok_main(&fin);
        vmri_fixture_write(&fin);
        vmri_run_fixture(&fin, NULL, 0, VMRI_TIMEOUT, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
        vmri_fixture_end(&fin);
    }
}

int main(int argc, char** argv) {
    vmri_set_runner(argc, argv);
    test_limits_effective();
    test_tiny_budget_fails_cleanly();
    test_unlimited_budgets();
    test_within_defaults();
    test_gc_churn_and_no_stress_switch();
    test_churn_stability();
    return vmri_report("vmri gc");
}
