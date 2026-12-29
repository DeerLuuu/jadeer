/* Independent verification: A2 tool `info` subcommand — frozen section
 * grammar with hand-derived golden bytes, determinism, path echo rules,
 * duplicate function registration, and instance/throwable const views.
 *
 * Contract: docs/JADEER_JBC_TOOL_CONTRACT.md sections 4/5/6/8/9 and
 * matrix rows T-JBC-P-03, T-JBC-P-04, T-JBC-P-06, T-JBC-P-10, T-JBC-P-11.
 * Golden outputs are derived independently from the frozen grammar (§6.1)
 * and the frozen RN-I-B deterministic save order; the image size is read
 * from the fixture file itself (it is the frozen meaning of the field). */
#include "jci_check.h"



#define TIMEOUT 120000u

static char g_expected[8192];

/* Build the frozen info grammar for the canonical fixture.  size comes
 * from the fixture file (the frozen meaning); pool/root constants follow
 * the suite's independent index derivation (jci_check.h). */
static void build_canonical_info_golden(const JciCanonical* c) {
    long sz = jci_file_size(c->path);
    int w = snprintf(g_expected, sizeof g_expected,
                     "image: %s\n"
                     "size: %ld bytes\n"
                     "format: JADEERBC v3\n"
                     "flags: checksum\n"
                     "checksum: present\n"
                     "pool: 45 records\n"
                     "root: #44 module \"app\"\n"
                     "module: \"app\" functions=3 globals=1\n"
                     "counts: null=1 bool=1 float=3 bigint=3 string=20 "
                     "array=1 tuple=1 dict=1 set=1 class=5 throwable=2 "
                     "object=1 fn=4 builtin=0 hostclass=0\n"
                     "functions:\n"
                     "  #32 \"main\" arity=0 locals=0 consts=14 code=16 "
                     "ex=0 flags=-\n"
                     "  #34 \"helper\" arity=2 locals=3 consts=1 code=16 "
                     "ex=2 flags=variadic,lines\n"
                     "  #42 \"sup\" arity=1 locals=2 consts=1 code=6 ex=0 "
                     "flags=- super=#39 \"Base\"\n"
                     "classes:\n"
                     "  #9 \"Shape\" base=none fields=2+0=2 methods=1 "
                     "statics=1 traits=0 interfaces=0 flags=-\n"
                     "  #19 \"ValueError\" base=none fields=0+0=0 methods=0 "
                     "statics=0 traits=0 interfaces=0 flags=-\n"
                     "  #22 \"LeafErr\" base=none fields=0+0=0 methods=0 "
                     "statics=0 traits=0 interfaces=0 flags=-\n"
                     "  #39 \"Base\" base=none fields=1+0=1 methods=0 "
                     "statics=0 traits=0 interfaces=0 flags=-\n"
                     "  #41 \"Der\" base=#39 \"Base\" fields=1+1=2 methods=0 "
                     "statics=0 traits=0 interfaces=0 flags=-\n"
                     "globals:\n"
                     "  [0] \"counter\"\n",
                     c->path, sz);
    CHECK(w > 0 && (size_t)w < sizeof g_expected);
}

/* ---- T-JBC-P-04: info grammar on the canonical fixture ---- */

static void test_info_golden(void) {
    JciCanonical c;
    JciRun r;
    const char* args[] = {"info", c.path};

    jci_canonical_begin(&c);
    jci_canonical_build(&c);
    jci_canonical_write(&c);
    build_canonical_info_golden(&c);

    jci_run(args, 2, NULL, TIMEOUT, &r);
    jci_expect_full(&r, 0, g_expected, NULL);
    jci_run_free(&r);

    jci_canonical_end(&c);
}

/* ---- T-JBC-P-06: byte determinism across runs ---- */

static void test_info_determinism(void) {
    JciCanonical c;
    JciRun r1;
    JciRun r2;
    const char* args[] = {"info", c.path};

    jci_canonical_begin(&c);
    jci_canonical_build(&c);
    jci_canonical_write(&c);

    jci_run(args, 2, NULL, TIMEOUT, &r1);
    jci_run(args, 2, NULL, TIMEOUT, &r2);
    CHECK_C(r1.exit_code == 0);
    CHECK_C(r2.exit_code == 0);
    CHECK_C(r1.out_len == r2.out_len);
    CHECK_C(r1.out_len > 0 && memcmp(r1.out, r2.out, r1.out_len) == 0);
    CHECK_C(r1.err_len == 0);
    jci_run_free(&r1);
    jci_run_free(&r2);

    jci_canonical_end(&c);
}

/* ---- T-JBC-P-10: relative path with child CWD + UTF-8 path echo ---- */

static void test_info_paths(void) {
    JciCanonical c;
    JciRun r;
    char dir[300];
    char inner[400];
    char expected[512];
    unsigned long pid;

#if defined(_WIN32)
    pid = (unsigned long)GetCurrentProcessId();
#else
    pid = (unsigned long)getpid();
#endif
    CHECK(snprintf(dir, sizeof dir, "jci_cwd_%lu", pid) >= 0);
#if defined(_WIN32)
    CHECK(CreateDirectoryA(dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
#else
    CHECK(mkdir(dir, 0755) == 0 || errno == EEXIST);
#endif

    jci_canonical_begin(&c);
    jci_canonical_build(&c);
#if defined(_WIN32)
    CHECK(snprintf(inner, sizeof inner, "%s\\prog.jbc", dir) >= 0);
#else
    CHECK(snprintf(inner, sizeof inner, "%s/prog.jbc", dir) >= 0);
#endif
    CHECK(j_bc_save_file(c.s, c.mod, inner, strlen(inner)) == JR_OK);
    remove(c.path);
    j_root_restore(c.s, c.mark);
    j_gc_collect(c.s);
    CHECK(j_gc_object_count(c.s) == jadeer_v3_interned_count(c.s));
    j_rt_free(c.s);

    /* Relative name under the child CWD: the path echoes as given. */
    {
        const char* args[] = {"info", "prog.jbc"};
        CHECK(snprintf(expected, sizeof expected,
                       "image: prog.jbc\nsize: %ld bytes\n",
                       jci_file_size(inner)) >= 0);
        jci_run(args, 2, dir, TIMEOUT, &r);
        CHECK_C(r.exit_code == 0);
        CHECK_C(r.err_len == 0);
        CHECK_C(r.out_len >= strlen(expected));
        CHECK_C(memcmp(r.out, expected, strlen(expected)) == 0);
        jci_run_free(&r);
    }

    CHECK(remove(inner) == 0);
#if defined(_WIN32)
    CHECK(RemoveDirectoryA(dir));
#else
    CHECK(rmdir(dir) == 0);
#endif
}

/* UTF-8 module path bytes must be echoed verbatim (contract 8.2). */
static void test_info_utf8_path(void) {
    JciCanonical c;
    JciRun r;
    char path[300];
    char expected[512];
    /* UTF-8 file name (Cyrillic "прог"). */
    const char utf8_name[] = "prog-\xd0\xbf\xd1\x80\xd0\xbe\xd0\xb3.jbc";

    jci_canonical_begin(&c);
    jci_canonical_build(&c);
    CHECK(snprintf(path, sizeof path, "%s", utf8_name) >= 0);
    CHECK(j_bc_save_file(c.s, c.mod, path, strlen(path)) == JR_OK);
    remove(c.path);
    j_root_restore(c.s, c.mark);
    j_gc_collect(c.s);
    CHECK(j_gc_object_count(c.s) == jadeer_v3_interned_count(c.s));
    j_rt_free(c.s);

    {
        const char* args[] = {"validate", path};
        CHECK(snprintf(expected, sizeof expected, "valid %s\n", path) >= 0);
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_full(&r, 0, expected, NULL);
        jci_run_free(&r);
    }
    {
        const char* args[] = {"info", path};
        CHECK(snprintf(expected, sizeof expected, "image: %s\nsize: %ld "
                       "bytes\nformat: JADEERBC v3\n", path,
                       jci_file_size(path)) >= 0);
        jci_run(args, 2, NULL, TIMEOUT, &r);
        CHECK_C(r.exit_code == 0);
        CHECK_C(r.err_len == 0);
        CHECK_C(r.out_len >= strlen(expected));
        CHECK_C(memcmp(r.out, expected, strlen(expected)) == 0);
        jci_run_free(&r);
    }

    remove(path);
}

/* ---- T-JBC-P-11: duplicate registration lists both rows ---- */

static void test_info_duplicate_registration(void) {
    JciCanonical c;
    JciRun r;
    const char* args[] = {"info", c.path};

    jci_canonical_begin(&c);
    jci_canonical_build(&c);
    /* Register the already-registered main once more: same pool idx. */
    {
        /* Find main's function handle via the module registry. */
        JValue main_fn = j_vm_module_find_function(
            c.s, c.mod, jci_str(c.s, "main"));
        CHECK(main_fn.tag == JV_BYTECODE_FN);
        CHECK(j_vm_module_add_function(c.s, c.mod, main_fn) == JR_OK);
    }
    jci_canonical_write(&c);
    {
        long sz = jci_file_size(c.path);
        /* Module functions=4 now; the functions: list carries two rows
         * for the same pool index #32 (registered twice, same fn). */
        int w = snprintf(g_expected, sizeof g_expected,
                         "image: %s\n"
                         "size: %ld bytes\n"
                         "format: JADEERBC v3\n"
                         "flags: checksum\n"
                         "checksum: present\n"
                         "pool: 45 records\n"
                         "root: #44 module \"app\"\n"
                         "module: \"app\" functions=4 globals=1\n"
                         "counts: null=1 bool=1 float=3 bigint=3 string=20 "
                         "array=1 tuple=1 dict=1 set=1 class=5 throwable=2 "
                         "object=1 fn=4 builtin=0 hostclass=0\n"
                         "functions:\n"
                         "  #32 \"main\" arity=0 locals=0 consts=14 code=16 "
                         "ex=0 flags=-\n"
                         "  #34 \"helper\" arity=2 locals=3 consts=1 code=16 "
                         "ex=2 flags=variadic,lines\n"
                         "  #42 \"sup\" arity=1 locals=2 consts=1 code=6 "
                         "ex=0 flags=- super=#39 \"Base\"\n"
                         "  #32 \"main\" arity=0 locals=0 consts=14 code=16 "
                         "ex=0 flags=-\n"
                         "classes:\n"
                         "  #9 \"Shape\" base=none fields=2+0=2 methods=1 "
                         "statics=1 traits=0 interfaces=0 flags=-\n"
                         "  #19 \"ValueError\" base=none fields=0+0=0 "
                         "methods=0 statics=0 traits=0 interfaces=0 flags=-\n"
                         "  #22 \"LeafErr\" base=none fields=0+0=0 methods=0 "
                         "statics=0 traits=0 interfaces=0 flags=-\n"
                         "  #39 \"Base\" base=none fields=1+0=1 methods=0 "
                         "statics=0 traits=0 interfaces=0 flags=-\n"
                         "  #41 \"Der\" base=#39 \"Base\" fields=1+1=2 "
                         "methods=0 statics=0 traits=0 interfaces=0 flags=-\n"
                         "globals:\n"
                         "  [0] \"counter\"\n",
                         c.path, sz);
        CHECK(w > 0 && (size_t)w < sizeof g_expected);
    }

    jci_run(args, 2, NULL, TIMEOUT, &r);
    jci_expect_full(&r, 0, g_expected, NULL);
    jci_run_free(&r);

    jci_canonical_end(&c);
}

int main(int argc, char** argv) {
    jci_set_tool(argc, argv);
    jci_build_expected_text();
    test_info_golden();
    test_info_determinism();
    test_info_paths();
    test_info_utf8_path();
    test_info_duplicate_registration();
    return jci_report("jci info");
}
