/* Independent verification: A1 runner entry resolution, program arguments,
 * --entry lookup rules, -- splitting, and relative-path/CWD behavior.
 *
 * Contract: docs/JADEER_VM_RUNNER_CONTRACT.md sections 5/6/10.2/10.3.
 * Matrix rows A1-P-03..06, A1-P-08, A1-P-12, A1-N-03, A1-N-06 (POSIX),
 * A1-N-08 (POSIX), plus the contract 5.2 "not executed" probes. */
#include "vmri_check.h"



#define VMRI_TIMEOUT 120000u

/* Fixture: main throws (class AErr), other is clean, two same-name dup
 * functions (first clean, second throws), a UTF-8 name, and arity 3. */
static void build_entry_module(VmriFixture* f) {
    JValue a_cls;
    JValue thr_main;
    JValue thr_dup2;
    JValue k_main[1];
    JValue k_dup2[1];
    uint32_t c_main[3];
    uint32_t c_other[1];
    uint32_t c_dup1[1];
    uint32_t c_dup2[3];
    uint32_t c_utf[1];
    uint32_t c_two[1];

    a_cls = vmri_class(f->s, "AErr", j_value_null());
    j_root_push(f->s, &a_cls);
    thr_main = j_throwable_new(f->s, a_cls, vmri_str(f->s, "from-main"),
                               j_value_null());
    j_root_push(f->s, &thr_main);
    thr_dup2 = j_throwable_new(f->s, a_cls, vmri_str(f->s, "from-dup2"),
                               j_value_null());
    j_root_push(f->s, &thr_dup2);

    /* main: throw AErr("from-main") — proves the default entry ran. */
    k_main[0] = thr_main;
    c_main[0] = vmri_enc(JO_LOAD_CONST, 0);
    c_main[1] = vmri_enc(JO_THROW, 0);
    c_main[2] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod,
             vmri_fn(f->s, "main", 0, 0, k_main, 1, c_main, 3));

    /* other: clean implicit-end-free RET null. */
    c_other[0] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod,
             vmri_fn(f->s, "other", 0, 0, NULL, 0, c_other, 1));

    /* dup #1 (first registration): clean. */
    c_dup1[0] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod,
             vmri_fn(f->s, "dup", 0, 0, NULL, 0, c_dup1, 1));

    /* dup #2 (second registration): throws — never reachable via the
     * first-match lookup (contract 5.1). */
    k_dup2[0] = thr_dup2;
    c_dup2[0] = vmri_enc(JO_LOAD_CONST, 0);
    c_dup2[1] = vmri_enc(JO_THROW, 0);
    c_dup2[2] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod,
             vmri_fn(f->s, "dup", 0, 0, k_dup2, 1, c_dup2, 3));

    /* UTF-8 function name for argv round-trip probing. */
    c_utf[0] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod,
             vmri_fn(f->s, "h\xc3\xa9llo", 0, 0, NULL, 0, c_utf, 1));

    /* Arity 3 function for the runner's arity gate. */
    c_two[0] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod,
             vmri_fn(f->s, "two", 3, 3, NULL, 0, c_two, 1));
}

/* ---- A1-P-03: a valid module with main runs and exits 0 ---- */

static void test_default_main_ok(void) {
    VmriFixture f;
    VmriRun r;

    vmri_fixture_begin(&f, "_okmain.jbc");
    vmri_module_ok_main(&f);
    vmri_fixture_write(&f);

    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);

    vmri_fixture_end(&f);
}

/* ---- A1-P-04: --entry selects by name; default main keeps throwing ---- */

static void test_entry_selection(void) {
    VmriFixture f;
    VmriRun r;
    const char* noargs[] = {NULL};
    const char* other[] = {"--entry", "other"};
    const char* ghost[] = {"--entry", "ghost"};

    vmri_fixture_begin(&f, "_entry.jbc");
    build_entry_module(&f);
    vmri_fixture_write(&f);

    /* Default entry is main, which throws -> exit 1 (contrast case). */
    vmri_run_fixture(&f, noargs, 0, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 1, NULL,
                     vmri_uncaught_msg("AErr", "from-main", "main", 0,
                                       NULL, 0));
    vmri_run_free(&r);

    /* --entry other: the clean function wins -> exit 0 (A1-P-04). */
    vmri_run_fixture(&f, other, 2, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);

    /* Missing entry name -> exit 4 with the exact message (A1-N-03). */
    vmri_run_fixture(&f, ghost, 2, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 4, NULL,
                     vmri_entry_missing_msg("ghost", f.path));
    vmri_run_free(&r);

    /* An error path that proves the program was NOT executed: the default
     * main would exit 1, but resolution failure short-circuits with 4. */
    vmri_run_fixture(&f, ghost, 2, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 4, NULL,
                     vmri_entry_missing_msg("ghost", f.path));
    vmri_run_free(&r);

    vmri_fixture_end(&f);
}

/* ---- A1-P-05: return value discarded; implicit end and bare RET ---- */

static void test_return_value_discarded(void) {
    VmriFixture f;
    VmriRun r;

    /* Non-null return value (bigint 2^64) still exits 0. */
    vmri_fixture_begin(&f, "_retval.jbc");
    {
        JValue big;
        CHECK(j_bigint_parse(f.s, "18446744073709551616", 20, &big) == JR_OK);
        vmri_module_const_ret_main(&f, big);
    }
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);
    vmri_fixture_end(&f);

    /* Implicit end (code_len == 0) exits 0. */
    vmri_fixture_begin(&f, "_implicit.jbc");
    vmri_module_implicit_main(&f);
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);
    vmri_fixture_end(&f);

    /* JO_RET on an empty operand area exits 0. */
    vmri_fixture_begin(&f, "_retempty.jbc");
    vmri_module_ok_main(&f);
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);
    vmri_fixture_end(&f);
}

/* ---- A1-P-06: -- splits options from program arguments ---- */

static void test_args_separator(void) {
    VmriFixture f;
    VmriRun r;

    vmri_fixture_begin(&f, "_split.jbc");
    vmri_module_ok_main(&f);
    vmri_fixture_write(&f);

    /* Option-styled tokens after -- are program arguments, not options. */
    {
        const char* args[] = {"--", "--entry", "x", "--max-steps", "999",
                              "--"};
        vmri_run_fixture(&f, args, 6, VMRI_TIMEOUT, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
    }
    {
        /* --help after -- must NOT print help: exit 0, stdout empty. */
        const char* args[] = {"--", "--help"};
        vmri_run_fixture(&f, args, 2, VMRI_TIMEOUT, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
    }
    {
        const char* args[] = {"--", "--", "--"};
        vmri_run_fixture(&f, args, 3, VMRI_TIMEOUT, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
    }
    {
        const char* args[] = {"--", ""};
        vmri_run_fixture(&f, args, 2, VMRI_TIMEOUT, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
    }
    {
        const char* args[] = {"--", "has space", "-x", "--entry=y"};
        vmri_run_fixture(&f, args, 4, VMRI_TIMEOUT, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
    }

    vmri_fixture_end(&f);
}

/* ---- A1-P-08: duplicate registration resolves to the first match ---- */

static void test_duplicate_first_match(void) {
    VmriFixture f;
    VmriRun r;
    const char* dup[] = {"--entry", "dup"};

    vmri_fixture_begin(&f, "_dup.jbc");
    build_entry_module(&f);
    vmri_fixture_write(&f);

    /* First dup is clean; if the runner picked the second, exit would be 1
     * with an Uncaught block.  Default and --entry must agree. */
    vmri_run_fixture(&f, dup, 2, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);

    vmri_fixture_end(&f);
}

/* ---- A1-N-03: entry-resolution failures (exit 4) ---- */

static void test_entry_errors(void) {
    VmriFixture f;
    VmriRun r;
    const char* noargs[] = {NULL};
    const char* empty_name[] = {"--entry", ""};
    const char* two[] = {"--entry", "two"};

    vmri_fixture_begin(&f, "_nomain.jbc");
    {
        uint32_t c[1];
        c[0] = vmri_enc(JO_RET, 0);
        vmri_add(f.s, f.mod,
                 vmri_fn(f.s, "other", 0, 0, NULL, 0, c, 1));
    }
    vmri_fixture_write(&f);
    /* No main and no --entry -> exit 4. */
    vmri_run_fixture(&f, noargs, 0, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 4, NULL,
                     vmri_entry_missing_msg("main", f.path));
    vmri_run_free(&r);
    /* Empty --entry name is legal syntax; lookup just fails -> exit 4. */
    vmri_run_fixture(&f, empty_name, 2, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 4, NULL, vmri_entry_missing_msg("", f.path));
    vmri_run_free(&r);
    vmri_fixture_end(&f);

    vmri_fixture_begin(&f, "_arity.jbc");
    build_entry_module(&f);
    vmri_fixture_write(&f);
    /* main has arity 0 here; --entry two (arity 3) is rejected by the
     * runner's arity gate with the exact message. */
    vmri_run_fixture(&f, two, 2, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 4, NULL, vmri_entry_arity_msg("two", 3));
    vmri_run_free(&r);
    vmri_fixture_end(&f);

    vmri_fixture_begin(&f, "_aritymain.jbc");
    {
        uint32_t c[1];
        c[0] = vmri_enc(JO_RET, 0);
        vmri_add(f.s, f.mod,
                 vmri_fn(f.s, "main", 2, 2, NULL, 0, c, 1));
    }
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, noargs, 0, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 4, NULL, vmri_entry_arity_msg("main", 2));
    vmri_run_free(&r);
    vmri_fixture_end(&f);
}

/* ---- A1-P-12: relative module path resolved against the child CWD ---- */

static void test_relative_path_cwd(void) {
    VmriFixture f;
    VmriRun r;
    char dir[300];
    char inner[400];
    unsigned long pid;

#if defined(_WIN32)
    pid = (unsigned long)GetCurrentProcessId();
#else
    pid = (unsigned long)getpid();
#endif
    CHECK(snprintf(dir, sizeof dir, "vmri_cwd_%lu", pid) >= 0);

#if defined(_WIN32)
    CHECK(CreateDirectoryA(dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
#else
    CHECK(mkdir(dir, 0755) == 0 || errno == EEXIST);
#endif

    /* Build the module and save it INSIDE the temporary directory. */
    vmri_fixture_begin(&f, "_cwdprog.jbc");
    vmri_module_ok_main(&f);
#if defined(_WIN32)
    CHECK(snprintf(inner, sizeof inner, "%s\\prog.jbc", dir) >= 0);
#else
    CHECK(snprintf(inner, sizeof inner, "%s/prog.jbc", dir) >= 0);
#endif
    CHECK(j_bc_save_file(f.s, f.mod, inner, strlen(inner)) == JR_OK);
    /* Remove the fixture bookkeeping path (it was never written). */
    remove(f.path);
    j_root_restore(f.s, f.mark);
    j_gc_collect(f.s);
    CHECK(j_gc_object_count(f.s) == jadeer_v3_interned_count(f.s));
    j_rt_free(f.s);

    /* Child runs with CWD = the temporary directory; the module argument is
     * a bare relative name. */
    {
        const char* args[] = {"prog.jbc"};
        vmri_run(args, 1, dir, VMRI_TIMEOUT, &r);
        vmri_expect_ok(&r);
        vmri_run_free(&r);
    }

    CHECK(remove(inner) == 0);
    {
#if defined(_WIN32)
        CHECK(RemoveDirectoryA(dir));
#else
        CHECK(rmdir(dir) == 0);
#endif
    }
}

/* ---- UTF-8 names through the argv channel ---- */

static void test_utf8_entry_name(void) {
    VmriFixture f;
    VmriRun r;
    /* The function is registered under the UTF-8 name "héllo". */
    const char* utf8_entry[] = {"--entry", "h\xc3\xa9llo"};
    const char* spaces[] = {"--entry", "has space"};

    vmri_fixture_begin(&f, "_utf8entry.jbc");
    build_entry_module(&f);
    vmri_fixture_write(&f);

    /* Windows: wmain argv must convert back to these exact UTF-8 bytes
     * (contract 10.2); POSIX passes the bytes verbatim. */
    vmri_run_fixture(&f, utf8_entry, 2, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);

    /* A name with a space exercises command-line quoting; the module has
     * no such function, so the exact miss message must echo the bytes. */
    vmri_run_fixture(&f, spaces, 2, VMRI_TIMEOUT, &r);
    vmri_expect_full(&r, 4, NULL,
                     vmri_entry_missing_msg("has space", f.path));
    vmri_run_free(&r);

    vmri_fixture_end(&f);
}

/* ---- A1-N-06 / A1-N-08: invalid UTF-8 (POSIX byte argv only) ---- */

#ifndef _WIN32
static void test_invalid_utf8_posix(void) {
    VmriFixture f;
    VmriRun r;

    vmri_fixture_begin(&f, "_utf8neg.jbc");
    vmri_module_ok_main(&f);
    vmri_fixture_write(&f);

    {
        /* Program argument 1 invalid -> exit 2, first offender numbered. */
        const char* args[] = {"--", "\xff\xfe"};
        vmri_run_fixture(&f, args, 2, VMRI_TIMEOUT, &r);
        vmri_expect_usage(&r, "program argument 1 is not valid UTF-8");
        vmri_run_free(&r);
    }
    {
        /* Numbering counts from 1 across the whole program argv. */
        const char* args[] = {"--", "a", "b", "\xff"};
        vmri_run_fixture(&f, args, 4, VMRI_TIMEOUT, &r);
        vmri_expect_usage(&r, "program argument 3 is not valid UTF-8");
        vmri_run_free(&r);
    }
    {
        /* --entry value invalid -> frozen no-value form of the message. */
        const char* args[] = {"--entry", "\xff"};
        vmri_run_fixture(&f, args, 2, VMRI_TIMEOUT, &r);
        vmri_expect_usage(&r, "invalid value for option '--entry'");
        vmri_run_free(&r);
    }
    {
        /* Module path invalid UTF-8 -> BAD_ARG channel -> invalid path
         * (contract 10.2).  Direct invocation: a single positional token. */
        const char* args[] = {"\xff.jbc"};
        vmri_run(args, 1, NULL, VMRI_TIMEOUT, &r);
        vmri_expect_load(&r, "\xff.jbc", "invalid path");
        vmri_run_free(&r);
    }

    vmri_fixture_end(&f);
}
#endif

int main(int argc, char** argv) {
    vmri_set_runner(argc, argv);
    test_default_main_ok();
    test_entry_selection();
    test_return_value_discarded();
    test_args_separator();
    test_duplicate_first_match();
    test_entry_errors();
    test_relative_path_cwd();
    test_utf8_entry_name();
#ifndef _WIN32
    test_invalid_utf8_posix();
#endif
    return vmri_report("vmri entry");
}
