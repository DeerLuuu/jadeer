/* Independent verification: A2 tool CLI surface — byte-exact --help /
 * --version, the frozen usage-error set (exit 2), subcommand grammar, and
 * the Errata-C1 precedence rules adopted verbatim by the A2 contract.
 *
 * Contract: docs/JADEER_JBC_TOOL_CONTRACT.md sections 3/8/9/16 and matrix
 * rows T-JBC-P-01, T-JBC-P-02, T-JBC-N-01.  All module paths used here do
 * not exist: every case must terminate during CLI parsing or at
 * --help/--version, before any file access. */
#include "jci_check.h"

/* Defined below; used by the help-precedence cases above it. */
static void expect_usage_case(const char* const* args, size_t nargs,
                              const char* specific);

/* ---- T-JBC-P-01: --help byte-exact, exit 0, empty stderr ---- */

static void test_help_forms(void) {
    JciRun r;
    const char* a1[] = {"--help"};
    const char* a2[] = {"info", "--help"};
    const char* a3[] = {"--help", "--bogus"};       /* Errata-C1 rule 3 */
    const char* a4[] = {"--max-depth", "4", "--help"}; /* opt-style first */

    /* §3.1: the first non-help/version token must be the subcommand, and
     * Errata-C1 rule 1 keeps a prior usage error ahead of --help. */
    jci_run(a1, 1, NULL, 120000, &r);
    jci_expect_full(&r, 0, g_help_expected, NULL);
    jci_run_free(&r);

    jci_run(a2, 2, NULL, 120000, &r);
    jci_expect_full(&r, 0, g_help_expected, NULL);
    jci_run_free(&r);

    jci_run(a3, 2, NULL, 120000, &r);
    jci_expect_full(&r, 0, g_help_expected, NULL);
    jci_run_free(&r);

    expect_usage_case(a4, 3,
                      "expected subcommand 'info', 'validate' or 'dump'");
}

/* ---- T-JBC-P-02: --version byte-exact, exit 0, empty stderr ---- */

static void test_version_forms(void) {
    JciRun r;
    const char* a1[] = {"--version"};
    const char* a2[] = {"info", "no_such.jbc", "--version"};
    const char* a3[] = {"--version", "--help", "--help"}; /* C1: version wins */
    const char* a4[] = {"--help", "--version"};           /* first scanned */

    jci_run(a1, 1, NULL, 120000, &r);
    jci_expect_full(&r, 0, g_version_expected, NULL);
    jci_run_free(&r);

    jci_run(a2, 3, NULL, 120000, &r);
    jci_expect_full(&r, 0, g_version_expected, NULL);
    jci_run_free(&r);

    jci_run(a3, 3, NULL, 120000, &r);
    jci_expect_full(&r, 0, g_version_expected, NULL);
    jci_run_free(&r);

    jci_run(a4, 2, NULL, 120000, &r);
    jci_expect_full(&r, 0, g_help_expected, NULL);
    jci_run_free(&r);
}

/* ---- T-JBC-N-01: the frozen usage-error set (exit 2, two lines) ---- */

static void expect_usage_case(const char* const* args, size_t nargs,
                              const char* specific) {
    JciRun r;
    jci_run(args, nargs, NULL, 120000, &r);
    jci_expect_usage(&r, specific);
    jci_run_free(&r);
}

static void test_usage_errors(void) {
    const char* no_args[] = {NULL};
    const char* path_first[] = {"x.jbc"};
    const char* opt_first[] = {"--max-depth", "4"};
    const char* unknown_sub[] = {"frobnicate"};
    const char* sub_no_path[] = {"info"};
    const char* two_paths[] = {"info", "a.jbc", "b.jbc"};
    const char* bogus[] = {"info", "--bogus", "m.jbc"};
    const char* json[] = {"info", "--json", "m.jbc"};
    const char* depth_eol[] = {"dump", "m.jbc", "--max-depth"};
    const char* items_eol[] = {"dump", "--max-items"};
    const char* string_eol[] = {"dump", "m.jbc", "--max-string"};
    const char* dup_depth[] = {"dump", "m.jbc", "--max-depth", "4",
                               "--max-depth", "8"};
    const char* dup_help[] = {"--help", "--help"};
    const char* dup_version[] = {"--version", "--version"};
    const char* dup_string[] = {"dump", "m.jbc", "--max-string", "8",
                                "--max-string", "unlimited"};
    const char* depth_abc[] = {"dump", "m.jbc", "--max-depth", "abc"};
    const char* depth_neg[] = {"dump", "m.jbc", "--max-depth", "-1"};
    const char* depth_hex[] = {"dump", "m.jbc", "--max-depth", "0x10"};
    const char* depth_over[] = {"dump", "m.jbc", "--max-depth", "1025"};
    const char* items_over[] = {"dump", "m.jbc", "--max-items", "1048577"};
    const char* string_bad[] = {"dump", "m.jbc", "--max-string", "1.5"};
    const char* string_case[] = {"dump", "m.jbc", "--max-string", "UNLIMITED"};
    const char* depth_on_info[] = {"info", "m.jbc", "--max-depth", "4"};
    const char* items_on_info[] = {"--max-items", "8", "info", "m.jbc"};
    const char* string_on_validate[] = {"validate", "m.jbc", "--max-string",
                                        "unlimited"};
    const char* sep_token[] = {"dump", "--", "m.jbc"};
    const char* eq_form[] = {"dump", "m.jbc", "--max-depth=4"};
    const char* bad_first_then_help[] = {"--bogus", "--help"};
    const char* help_repeat[] = {"--help", "--bogus", "--help"};

    expect_usage_case(no_args, 0,
                      "expected subcommand 'info', 'validate' or 'dump'");
    expect_usage_case(path_first, 1,
                      "expected subcommand 'info', 'validate' or 'dump'");
    expect_usage_case(opt_first, 2,
                      "expected subcommand 'info', 'validate' or 'dump'");
    expect_usage_case(unknown_sub, 1,
                      "expected subcommand 'info', 'validate' or 'dump'");
    expect_usage_case(sub_no_path, 1, "no module path given");
    expect_usage_case(two_paths, 3, "unexpected argument 'b.jbc'");
    expect_usage_case(bogus, 3, "unknown option '--bogus'");
    expect_usage_case(json, 3, "unknown option '--json'");
    expect_usage_case(depth_eol, 3, "option '--max-depth' requires a value");
    expect_usage_case(items_eol, 2, "option '--max-items' requires a value");
    expect_usage_case(string_eol, 3, "option '--max-string' requires a value");
    expect_usage_case(dup_depth, 6, "duplicate option '--max-depth'");
    expect_usage_case(dup_help, 2, "duplicate option '--help'");
    expect_usage_case(dup_version, 2, "duplicate option '--version'");
    expect_usage_case(dup_string, 6, "duplicate option '--max-string'");
    expect_usage_case(depth_abc, 4, "invalid value 'abc' for option '--max-depth'");
    expect_usage_case(depth_neg, 4, "invalid value '-1' for option '--max-depth'");
    expect_usage_case(depth_hex, 4, "invalid value '0x10' for option '--max-depth'");
    expect_usage_case(depth_over, 4, "invalid value '1025' for option '--max-depth'");
    expect_usage_case(items_over, 4,
                      "invalid value '1048577' for option '--max-items'");
    expect_usage_case(string_bad, 4, "invalid value '1.5' for option '--max-string'");
    expect_usage_case(string_case, 4,
                      "invalid value 'UNLIMITED' for option '--max-string'");
    expect_usage_case(depth_on_info, 4,
                      "option '--max-depth' is not valid for subcommand 'info'");
    /* An option token before the subcommand is a first-token violation:
     * the first non-help/version token must be the subcommand itself. */
    expect_usage_case(items_on_info, 4,
                      "expected subcommand 'info', 'validate' or 'dump'");
    expect_usage_case(string_on_validate, 4,
                      "option '--max-string' is not valid for subcommand "
                      "'validate'");
    expect_usage_case(sep_token, 3, "unknown option '--'");
    expect_usage_case(eq_form, 3, "unknown option '--max-depth=4'");
    /* Errata-C1 rule 1: an error before the first --help stays fatal —
     * in this grammar the first-token violation IS that error. */
    expect_usage_case(bad_first_then_help, 2,
                      "expected subcommand 'info', 'validate' or 'dump'");
    expect_usage_case(help_repeat, 3, "duplicate option '--help'");

    /* Boundary-legal values must parse: with a nonexistent path the run
     * then fails at file level, proving the value syntax was accepted. */
    {
        JciRun r;
        const char* depth_max[] = {"dump", "m.jbc", "--max-depth", "1024",
                                   "--max-items", "1048576"};
        jci_run(depth_max, 6, NULL, 120000, &r);
        jci_expect_read(&r, "m.jbc", "file not found");
        jci_run_free(&r);
        const char* string_zero[] = {"dump", "m.jbc", "--max-string", "0"};
        jci_run(string_zero, 4, NULL, 120000, &r);
        jci_expect_read(&r, "m.jbc", "file not found");
        jci_run_free(&r);
        const char* string_unlim[] = {"dump", "m.jbc", "--max-string",
                                      "unlimited"};
        jci_run(string_unlim, 4, NULL, 120000, &r);
        jci_expect_read(&r, "m.jbc", "file not found");
        jci_run_free(&r);
        const char* leading_zero[] = {"dump", "m.jbc", "--max-depth", "007"};
        jci_run(leading_zero, 4, NULL, 120000, &r);
        jci_expect_read(&r, "m.jbc", "file not found");
        jci_run_free(&r);
    }
}

int main(int argc, char** argv) {
    jci_set_tool(argc, argv);
    jci_build_expected_text();
    test_help_forms();
    test_version_forms();
    test_usage_errors();
    return jci_report("jci cli");
}
