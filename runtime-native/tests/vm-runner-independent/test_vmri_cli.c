/* Independent verification: A1 runner CLI surface — byte-exact --help /
 * --version, the frozen usage-error set (exit 2), and the Errata-C1
 * precedence rules.
 *
 * Contract: docs/JADEER_VM_RUNNER_CONTRACT.md sections 3.3/3.4/8.3 and
 * section 16 Errata-C1.  Matrix rows A1-P-01, A1-P-02, A1-P-11 (stdout
 * attribution), A1-N-01.  All module paths used here deliberately do not
 * exist on disk: every case in this file must terminate during CLI parsing
 * or at --help/--version, before any file access. */
#include "vmri_check.h"

/* ---- A1-P-01: --help byte-exact text, exit 0, empty stderr ---- */

static void test_help_forms(void) {
    VmriRun r;
    const char* a1[] = {"--help"};
    const char* a2[] = {"no_such_module_for_help.jbc", "--help"};
    const char* a3[] = {"--help", "--bogus"}; /* Errata-C1 rule 3 */
    const char* a4[] = {"--entry", "x", "--help"};

    vmri_run(a1, 1, NULL, 120000, &r);
    vmri_expect_full(&r, 0, g_help_expected, NULL);
    vmri_run_free(&r);

    /* Help wins before the module path is ever touched (nonexistent file). */
    vmri_run(a2, 2, NULL, 120000, &r);
    vmri_expect_full(&r, 0, g_help_expected, NULL);
    vmri_run_free(&r);

    vmri_run(a3, 2, NULL, 120000, &r);
    vmri_expect_full(&r, 0, g_help_expected, NULL);
    vmri_run_free(&r);

    /* Option before module path (module anywhere; help still fires). */
    vmri_run(a4, 3, NULL, 120000, &r);
    vmri_expect_full(&r, 0, g_help_expected, NULL);
    vmri_run_free(&r);
}

/* ---- A1-P-02: --version byte-exact text, exit 0, empty stderr ---- */

static void test_version_forms(void) {
    VmriRun r;
    const char* a1[] = {"--version"};
    const char* a2[] = {"no_such_module_for_version.jbc", "--version"};
    /* Errata-C1: first effective option is --version; the later different-
     * name options do not affect it, and a same-name repeat of --help does
     * not duplicate-cancel version. */
    const char* a3[] = {"--version", "--help", "--help"};
    const char* a4[] = {"--help", "--version"}; /* first scanned wins */

    vmri_run(a1, 1, NULL, 120000, &r);
    vmri_expect_full(&r, 0, g_version_expected, NULL);
    vmri_run_free(&r);

    vmri_run(a2, 2, NULL, 120000, &r);
    vmri_expect_full(&r, 0, g_version_expected, NULL);
    vmri_run_free(&r);

    vmri_run(a3, 3, NULL, 120000, &r);
    vmri_expect_full(&r, 0, g_version_expected, NULL);
    vmri_run_free(&r);

    vmri_run(a4, 2, NULL, 120000, &r);
    vmri_expect_full(&r, 0, g_help_expected, NULL);
    vmri_run_free(&r);
}

/* ---- A1-N-01: the frozen usage-error set (exit 2, two-line message) ---- */

static void expect_usage_case(const char* const* args, size_t nargs,
                              const char* specific) {
    VmriRun r;
    vmri_run(args, nargs, NULL, 120000, &r);
    vmri_expect_usage(&r, specific);
    vmri_run_free(&r);
}

static void test_usage_errors(void) {
    const char* no_args[] = {NULL};
    const char* sep_only[] = {"--"};
    const char* sep_then_tok[] = {"--", "x"};
    const char* bogus[] = {"--bogus"};
    const char* eq_form[] = {"m.jbc", "--entry=main"};
    const char* single_dash[] = {"-"};
    const char* entry_eol[] = {"m.jbc", "--entry"};
    const char* depth_eol[] = {"--max-depth"};
    const char* slots_eol[] = {"--max-stack-slots"};
    const char* steps_eol[] = {"--max-steps"};
    const char* dup_entry[] = {"m.jbc", "--entry", "a", "--entry", "b"};
    const char* dup_help[] = {"--help", "--help"};
    const char* dup_version[] = {"--version", "--version"};
    const char* dup_steps[] = {"m.jbc", "--max-steps", "5", "--max-steps",
                               "6"};
    const char* dup_depth[] = {"--max-depth", "unlimited", "--max-depth",
                               "10", "m.jbc"};
    const char* dup_slots[] = {"--max-stack-slots", "1", "m.jbc",
                               "--max-stack-slots", "2"};
    const char* extra_pos[] = {"a.jbc", "b.jbc"};
    const char* extra_pos2[] = {"--entry", "x", "a.jbc", "b.jbc"};
    const char* extra_pos3[] = {"a.jbc", "b.jbc", "--", "c"};
    const char* bad_abc[] = {"m.jbc", "--max-steps", "abc"};
    const char* bad_neg[] = {"m.jbc", "--max-steps", "-1"};
    const char* bad_hex[] = {"m.jbc", "--max-steps", "0x10"};
    const char* bad_empty[] = {"m.jbc", "--max-steps", ""};
    const char* bad_overflow[] = {"m.jbc", "--max-steps",
                                  "18446744073709551616"};
    const char* bad_huge[] = {"m.jbc", "--max-stack-slots",
                              "99999999999999999999999999"};
    const char* bad_float[] = {"m.jbc", "--max-depth", "1.5"};
    const char* bad_case[] = {"m.jbc", "--max-stack-slots", "UNLIMITED"};
    const char* bad_plus[] = {"m.jbc", "--max-steps", "+5"};
    const char* bad_space[] = {"m.jbc", "--max-steps", " 5"};
    /* Errata-C1 rule 1: an error before the first --help stays fatal. */
    const char* err_before_help[] = {"--bogus", "--help"};
    const char* err_before_version[] = {"--bogus", "--version"};
    /* Errata-C1 rule 2: a same-name repeat cancels help even when the
     * repetition is itself followed by junk. */
    const char* help_repeat[] = {"--help", "--bogus", "--help"};
    const char* version_repeat[] = {"--version", "--bogus", "--version"};
    /* No module path even when tokens exist after the separator. */
    const char* sep_no_module[] = {"--", "x", "m.jbc"};
    const char* help_after_sep[] = {"m.jbc", "--", "--help"};

    expect_usage_case(no_args, 0, "no module path given");
    expect_usage_case(sep_only, 1, "no module path given");
    expect_usage_case(sep_then_tok, 2, "no module path given");
    expect_usage_case(bogus, 1, "unknown option '--bogus'");
    expect_usage_case(eq_form, 2, "unknown option '--entry=main'");
    expect_usage_case(single_dash, 1, "unknown option '-'");
    expect_usage_case(entry_eol, 2, "option '--entry' requires a value");
    expect_usage_case(depth_eol, 1, "option '--max-depth' requires a value");
    expect_usage_case(slots_eol, 1,
                      "option '--max-stack-slots' requires a value");
    expect_usage_case(steps_eol, 1, "option '--max-steps' requires a value");
    expect_usage_case(dup_entry, 5, "duplicate option '--entry'");
    expect_usage_case(dup_help, 2, "duplicate option '--help'");
    expect_usage_case(dup_version, 2, "duplicate option '--version'");
    expect_usage_case(dup_steps, 5, "duplicate option '--max-steps'");
    expect_usage_case(dup_depth, 5, "duplicate option '--max-depth'");
    expect_usage_case(dup_slots, 5, "duplicate option '--max-stack-slots'");
    expect_usage_case(extra_pos, 2, "unexpected argument 'b.jbc'");
    expect_usage_case(extra_pos2, 4, "unexpected argument 'b.jbc'");
    expect_usage_case(extra_pos3, 4, "unexpected argument 'b.jbc'");
    expect_usage_case(bad_abc, 3, "invalid value 'abc' for option '--max-steps'");
    expect_usage_case(bad_neg, 3, "invalid value '-1' for option '--max-steps'");
    expect_usage_case(bad_hex, 3, "invalid value '0x10' for option '--max-steps'");
    expect_usage_case(bad_empty, 3, "invalid value '' for option '--max-steps'");
    expect_usage_case(bad_overflow, 3,
                      "invalid value '18446744073709551616' for option "
                      "'--max-steps'");
    expect_usage_case(bad_huge, 3,
                      "invalid value '99999999999999999999999999' for option "
                      "'--max-stack-slots'");
    expect_usage_case(bad_float, 3, "invalid value '1.5' for option '--max-depth'");
    expect_usage_case(bad_case, 3,
                      "invalid value 'UNLIMITED' for option "
                      "'--max-stack-slots'");
    expect_usage_case(bad_plus, 3, "invalid value '+5' for option '--max-steps'");
    expect_usage_case(bad_space, 3, "invalid value ' 5' for option '--max-steps'");
    expect_usage_case(err_before_help, 2, "unknown option '--bogus'");
    expect_usage_case(err_before_version, 2, "unknown option '--bogus'");
    expect_usage_case(help_repeat, 3, "duplicate option '--help'");
    expect_usage_case(version_repeat, 3, "duplicate option '--version'");
    expect_usage_case(sep_no_module, 3, "no module path given");
    /* --help after -- is a program argument: help must not fire, and the
     * missing module path is the usage error. */
    /* --help after -- is a program argument: help must not fire, so the
     * runner proceeds to load the (here nonexistent) module: exit 3. */
    {
        VmriRun r;
        vmri_run(help_after_sep, 3, NULL, 120000, &r);
        vmri_expect_load(&r, "m.jbc", "file not found");
        vmri_run_free(&r);
    }

    /* Leading-zero values are decimal-legal (contract 3.2): only the value
     * syntax is probed here; the module does not exist so the parse must
     * fail at load time, not as a usage error. */
    {
        const char* zeros[] = {"m.jbc", "--max-steps", "007"};
        VmriRun r;
        vmri_run(zeros, 3, NULL, 120000, &r);
        vmri_expect_load(&r, "m.jbc", "file not found");
        vmri_run_free(&r);
        const char* unlim[] = {"m.jbc", "--max-steps", "unlimited",
                               "--max-depth", "unlimited"};
        vmri_run(unlim, 5, NULL, 120000, &r);
        vmri_expect_load(&r, "m.jbc", "file not found");
        vmri_run_free(&r);
    }
}

/* ---- A1-P-11 (part): stdout stays 0 bytes on every usage error ----
 * The exact-byte checks in vmri_expect_usage already pin stdout to the
 * empty string; this function makes the attribution explicit for a sample
 * of error classes by asserting the raw captures directly. */

static void test_stdout_attribution_on_errors(void) {
    const char* c1[] = {"--bogus"};
    const char* c2[] = {"a.jbc", "b.jbc"};
    const char* c3[] = {"--", "x"};
    const char* c4[] = {"m.jbc", "--max-steps", "abc"};
    VmriRun r;

    vmri_run(c1, 1, NULL, 120000, &r);
    CHECK_C(r.exit_code == 2);
    CHECK_C(r.out_len == 0);
    vmri_run_free(&r);

    vmri_run(c2, 2, NULL, 120000, &r);
    CHECK_C(r.exit_code == 2);
    CHECK_C(r.out_len == 0);
    vmri_run_free(&r);

    vmri_run(c3, 1, NULL, 120000, &r);
    CHECK_C(r.exit_code == 2);
    CHECK_C(r.out_len == 0);
    vmri_run_free(&r);

    vmri_run(c4, 3, NULL, 120000, &r);
    CHECK_C(r.exit_code == 2);
    CHECK_C(r.out_len == 0);
    /* Both diagnostic lines land on stderr; nothing leaks to stdout. */
    CHECK_C(r.err_len ==
            strlen("jadeer-vm: invalid value 'abc' for option '--max-steps'\n"
                   "Try 'jadeer-vm --help' for more information.\n"));
    vmri_run_free(&r);
}

int main(int argc, char** argv) {
    vmri_set_runner(argc, argv);
    vmri_build_expected_text();
    test_help_forms();
    test_version_forms();
    test_usage_errors();
    test_stdout_attribution_on_errors();
    return vmri_report("vmri cli");
}
