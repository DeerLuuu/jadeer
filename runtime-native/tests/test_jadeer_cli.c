/* test_jadeer_cli.c - white-box unit tests for tools/jadeer.c.
 *
 * The tool is a single self-contained translation unit.  This test includes
 * it with JADEER_CLI_TESTING defined (entry points omitted) so that the pure
 * helpers (argument parser, path normalisation, JSON parser/validator, human
 * rendering, exit-code mapping) can be exercised in-process with captured
 * output streams.  End-to-end behaviour through real child processes is
 * covered by test_jadeer_cli_integration.c.
 */
#define JADEER_CLI_TESTING 1
#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#include "../tools/jadeer.c"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_failures++;                                                    \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

#define CHECK_STR(actual, expected)                                                          \
    do {                                                                                     \
        const char* a_ = (actual);                                                           \
        const char* e_ = (expected);                                                         \
        g_checks++;                                                                          \
        if (a_ == NULL || strcmp(a_, e_) != 0) {                                             \
            g_failures++;                                                                    \
            fprintf(stderr, "FAIL %s:%d: expected [%s]\n                  got      [%s]\n", \
                    __FILE__, __LINE__, e_, a_ ? a_ : "(null)");                             \
        }                                                                                    \
    } while (0)

static char* read_stream(FILE* f) {
    long sz;
    size_t n;
    char* buf;
    (void)fflush(f);
    sz = ftell(f);
    if (sz < 0) {
        return NULL;
    }
    rewind(f);
    buf = (char*)malloc((size_t)sz + 1u);
    if (buf == NULL) {
        return NULL;
    }
    n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    return buf;
}

static int call_cli(const char* const* args, int n, char** out, char** err) {
    char** argv = (char**)calloc((size_t)n + 1u, sizeof(char*));
    FILE* fo = tmpfile();
    FILE* fe = tmpfile();
    int i;
    int rc;
    for (i = 0; i < n; ++i) {
        argv[i] = (char*)args[i];
    }
    g_out = fo;
    g_err = fe;
    rc = jcli_run(n, argv);
    *out = read_stream(fo);
    *err = read_stream(fe);
    fclose(fo);
    fclose(fe);
    g_out = NULL;
    g_err = NULL;
    free(argv);
    return rc;
}

static bool contains(const char* hay, const char* needle) {
    if (hay == NULL || needle == NULL) {
        return false;
    }
    return strstr(hay, needle) != NULL;
}

static void free_pair(char* a, char* b) {
    free(a);
    free(b);
}

static void expect_usage_error(const char* const* args, int n, const char* label) {
    char* out = NULL;
    char* err = NULL;
    int rc = call_cli(args, n, &out, &err);
    g_checks++;
    if (rc != 2) {
        g_failures++;
        fprintf(stderr, "FAIL [%s]: expected exit 2, got %d (stderr=%s)\n", label, rc,
                err ? err : "(null)");
    }
    g_checks++;
    if (out == NULL || out[0] != '\0') {
        g_failures++;
        fprintf(stderr, "FAIL [%s]: stdout must be empty, got [%s]\n", label, out ? out : "(null)");
    }
    g_checks++;
    if (!contains(err, "jadeer: usage error: ") ||
        !contains(err, "Try 'jadeer --help' for more information.\n")) {
        g_failures++;
        fprintf(stderr, "FAIL [%s]: stderr is not the two-line usage error: [%s]\n", label,
                err ? err : "(null)");
    }
    free_pair(out, err);
}

/* ---- help / version ------------------------------------------------------ */

static void test_help_and_version(void) {
    {
        const char* a[] = {"jadeer", "--version"};
        char* out = NULL;
        char* err = NULL;
        int rc = call_cli(a, 2, &out, &err);
        CHECK(rc == 0);
        CHECK_STR(out, "jadeer 1.0.0\nVM 0.3.0\n");
        CHECK_STR(err, "");
        free_pair(out, err);
    }
    {
        const char* a[] = {"jadeer", "--version", "extra", "tokens"};
        char* out = NULL;
        char* err = NULL;
        int rc = call_cli(a, 4, &out, &err);
        CHECK(rc == 0);
        CHECK_STR(out, "jadeer 1.0.0\nVM 0.3.0\n");
        CHECK_STR(err, "");
        free_pair(out, err);
    }
    {
        const char* a[] = {"jadeer", "--help"};
        char* out = NULL;
        char* err = NULL;
        int rc = call_cli(a, 2, &out, &err);
        CHECK(rc == 0);
        CHECK(contains(out, "build"));
        CHECK(contains(out, "run"));
        CHECK(contains(out, "check"));
        CHECK(contains(out, "--help"));
        CHECK(contains(out, "--version"));
        CHECK_STR(err, "");
        free_pair(out, err);
    }
    {
        const char* a[] = {"jadeer", "-h", "ignored", "--bogus"};
        char* out = NULL;
        char* err = NULL;
        int rc = call_cli(a, 4, &out, &err);
        CHECK(rc == 0);
        CHECK(out != NULL && out[0] != '\0');
        CHECK_STR(err, "");
        free_pair(out, err);
    }
    {
        const char* a[] = {"jadeer", "build", "--help"};
        char* out = NULL;
        char* err = NULL;
        int rc = call_cli(a, 3, &out, &err);
        CHECK(rc == 0);
        CHECK(contains(out, "jadeer build [<entry.jde>]"));
        CHECK(contains(out, "-o <out.jbc>"));
        CHECK(contains(out, "--sema-root"));
        CHECK(contains(out, "--diagnostics-json"));
        CHECK_STR(err, "");
        free_pair(out, err);
    }
    {
        const char* a[] = {"jadeer", "check", "-h"};
        char* out = NULL;
        char* err = NULL;
        int rc = call_cli(a, 3, &out, &err);
        CHECK(rc == 0);
        CHECK(contains(out, "jadeer check [<entry.jde>]"));
        CHECK(contains(out, "--json"));
        CHECK(contains(out, "--sema-root"));
        CHECK(contains(out, "--diagnostics-json"));
        CHECK_STR(err, "");
        free_pair(out, err);
    }
    {
        const char* a[] = {"jadeer", "run", "--help"};
        char* out = NULL;
        char* err = NULL;
        int rc = call_cli(a, 3, &out, &err);
        CHECK(rc == 0);
        CHECK(contains(out, "jadeer run [<entry.jde>]"));
        CHECK(contains(out, "--sema-root"));
        CHECK(contains(out, "--diagnostics-json"));
        CHECK(contains(out, "-- <program args>"));
        CHECK_STR(err, "");
        free_pair(out, err);
    }
    {
        /* Help wins over usage errors found earlier in the scan. */
        const char* a[] = {"jadeer", "check", "hello.jde", "--help", "--bogus"};
        char* out = NULL;
        char* err = NULL;
        int rc = call_cli(a, 5, &out, &err);
        CHECK(rc == 0);
        CHECK(contains(out, "Usage: jadeer check"));
        CHECK_STR(err, "");
        free_pair(out, err);
    }
    {
        const char* a[] = {"jadeer", "build", "--bogus", "--help"};
        char* out = NULL;
        char* err = NULL;
        int rc = call_cli(a, 4, &out, &err);
        CHECK(rc == 0);
        CHECK(contains(out, "Usage: jadeer build"));
        CHECK_STR(err, "");
        free_pair(out, err);
    }
    {
        /* run: --help after `--` belongs to the program, not to jadeer */
        const char* a[] = {"jadeer", "run", "--help", "--", "--help"};
        char* out = NULL;
        char* err = NULL;
        int rc = call_cli(a, 5, &out, &err);
        CHECK(rc == 0);
        CHECK(contains(out, "Usage: jadeer run"));
        CHECK_STR(err, "");
        free_pair(out, err);
    }
}

/* ---- usage errors -------------------------------------------------------- */

static void test_usage_errors(void) {
    {
        const char* a[] = {"jadeer"};
        expect_usage_error(a, 1, "no args");
    }
    {
        const char* a[] = {"jadeer", "frobnicate"};
        expect_usage_error(a, 2, "unknown subcommand");
    }
    {
        const char* a[] = {"jadeer", "--bogus"};
        expect_usage_error(a, 2, "unknown top-level option");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "--bogus"};
        expect_usage_error(a, 4, "unknown subcommand option");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "-o"};
        expect_usage_error(a, 4, "missing -o value");
    }
    {
        const char* a[] = {"jadeer", "check", "hello.jde", "--sema-root"};
        expect_usage_error(a, 4, "missing --sema-root value");
    }
    {
        const char* a[] = {"jadeer", "check", "hello.jde", "--json", "--json"};
        expect_usage_error(a, 5, "duplicate --json");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "-o", "a.jbc", "-o", "b.jbc"};
        expect_usage_error(a, 7, "duplicate -o");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "extra.jde"};
        expect_usage_error(a, 4, "two positionals");
    }
    {
        const char* a[] = {"jadeer", "check", "hello.jde", "--sema-root", "x", "--sema-root", "y"};
        expect_usage_error(a, 7, "duplicate --sema-root");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "--json"};
        expect_usage_error(a, 4, "build --json");
    }
    {
        const char* a[] = {"jadeer", "check", "hello.jde", "-o", "x.jbc"};
        expect_usage_error(a, 5, "check -o");
    }
    {
        const char* a[] = {"jadeer", "run", "hello.jde", "--json"};
        expect_usage_error(a, 4, "run --json");
    }
    {
        const char* a[] = {"jadeer", "build"};
        expect_usage_error(a, 2, "build without entry");
    }
    {
        const char* a[] = {"jadeer", "check"};
        expect_usage_error(a, 2, "check without entry");
    }
    {
        const char* a[] = {"jadeer", "run"};
        expect_usage_error(a, 2, "run without entry");
    }
    {
        const char* a[] = {"jadeer", "check", "hello.jde", "--"};
        expect_usage_error(a, 4, "check --");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "--"};
        expect_usage_error(a, 4, "build --");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "--sema-root", ""};
        expect_usage_error(a, 5, "empty --sema-root");
    }
    {
        const char* a[] = {"jadeer", "check", "hello.jde", "--diagnostics-json", ""};
        expect_usage_error(a, 5, "empty --diagnostics-json");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "--sema-root=C:\\proj"};
        expect_usage_error(a, 4, "--opt=value form");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "-oX.jbc"};
        expect_usage_error(a, 4, "-oVALUE form");
    }
    {
        const char* a[] = {"jadeer", "check", "hello.jde", "--version"};
        expect_usage_error(a, 4, "--version inside subcommand");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "--diagnostics-json", "a", "--diagnostics-json", "b"};
        expect_usage_error(a, 7, "duplicate --diagnostics-json");
    }
    {
        const char* a[] = {"jadeer", "run", "hello.jde", "-o", "x.jbc"};
        expect_usage_error(a, 5, "run -o");
    }
    {
        const char* a[] = {"jadeer", "build", "hello.jde", "--json=true"};
        expect_usage_error(a, 4, "--json=true");
    }
}

/* ---- parse_sub details ---------------------------------------------------- */

static void test_parse_sub(void) {
    CliOptions o;

    {
        /* `--help` consumed as the value of -o is not help. */
        char* a[] = {(char*)"hello.jde", (char*)"-o", (char*)"--help"};
        parse_sub(CMD_BUILD, a, 3, &o);
        CHECK(!o.help);
        CHECK(!o.usage_error);
        CHECK_STR(o.entry, "hello.jde");
        CHECK_STR(o.out, "--help");
        CHECK(o.out_seen);
    }
    {
        char* a[] = {(char*)"--sema-root", (char*)"R", (char*)"hello.jde", (char*)"-o",
                     (char*)"o.jbc", (char*)"--diagnostics-json", (char*)"d.json"};
        parse_sub(CMD_BUILD, a, 7, &o);
        CHECK(!o.help);
        CHECK(!o.usage_error);
        CHECK_STR(o.entry, "hello.jde");
        CHECK_STR(o.sema_root, "R");
        CHECK_STR(o.out, "o.jbc");
        CHECK_STR(o.diag_json, "d.json");
        CHECK(!o.json_mode);
    }
    {
        char* a[] = {(char*)"hello.jde", (char*)"--json", (char*)"--diagnostics-json", (char*)"d.json"};
        parse_sub(CMD_CHECK, a, 4, &o);
        CHECK(!o.help);
        CHECK(!o.usage_error);
        CHECK(o.json_mode);
        CHECK_STR(o.diag_json, "d.json");
        CHECK(o.prog_argc == 0);
    }
    {
        char* a[] = {(char*)"hello.jde", (char*)"--", (char*)"--help", (char*)"-h", (char*)"--sema-root",
                     (char*)"x"};
        parse_sub(CMD_RUN, a, 6, &o);
        CHECK(!o.help);
        CHECK(!o.usage_error);
        CHECK(o.prog_argc == 4);
        CHECK_STR(o.prog_args[0], "--help");
        CHECK_STR(o.prog_args[1], "-h");
        CHECK_STR(o.prog_args[2], "--sema-root");
        CHECK_STR(o.prog_args[3], "x");
    }
    {
        char* a[] = {(char*)"hello.jde", (char*)"--"};
        parse_sub(CMD_RUN, a, 2, &o);
        CHECK(!o.help);
        CHECK(!o.usage_error);
        CHECK(o.prog_argc == 0);
        CHECK(o.prog_args != NULL);
    }
    {
        char* a[] = {(char*)"hello.jde", (char*)"--help", (char*)"--", (char*)"x"};
        parse_sub(CMD_RUN, a, 4, &o);
        CHECK(o.help);
    }
    {
        char* a[] = {(char*)"hello.jde", (char*)"-h"};
        parse_sub(CMD_BUILD, a, 2, &o);
        CHECK(o.help);
    }
    {
        char* a[] = {(char*)"hello.jde", (char*)"--bogus", (char*)"--help"};
        parse_sub(CMD_BUILD, a, 3, &o);
        CHECK(o.help);
    }
    {
        char* a[] = {(char*)"hello.jde", (char*)"--bogus", (char*)"-o"};
        parse_sub(CMD_BUILD, a, 3, &o);
        CHECK(!o.help);
        CHECK(o.usage_error);
        CHECK(contains(o.usage, "unknown option"));
    }
    {
        char* a[] = {(char*)"hello.jde", (char*)"-o", (char*)"--help"};
        parse_sub(CMD_CHECK, a, 3, &o);
        CHECK(!o.help);
        CHECK(o.usage_error);
    }
}

/* ---- default output derivation ------------------------------------------- */

static void test_default_output(void) {
    struct {
        const char* entry;
        const char* expected;
    } cases[] = {
        {"src/app.jde", "src/app.jbc"},
        {"a.b.jde", "a.b.jbc"},
        {"src/app", "src/app.jbc"},
        {".jde", ".jbc"},
        {"APP.JDE", "APP.JDE.jbc"},
        {"hello", "hello.jbc"},
        {"dir with space/x y.jde", "dir with space/x y.jbc"},
    };
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char* got = derive_default_output(cases[i].entry);
        CHECK_STR(got, cases[i].expected);
        free(got);
    }
}

/* ---- path normalisation --------------------------------------------------- */

static void check_freed(char* actual, const char* expected) {
    CHECK_STR(actual, expected);
    free(actual);
}

static void test_paths(void) {
#if defined(_WIN32)
    check_freed(normalize_abs("C:\\work\\a", "..\\b\\\\.\\c\\"), "C:\\work\\b\\c");
    check_freed(normalize_abs("C:\\work\\a", "C:/x//y/../z"), "C:\\x\\z");
    check_freed(normalize_abs("C:\\work", "..\\..\\..\\..\\q"), "C:\\q");
    check_freed(normalize_abs("C:\\work\\a", "."), "C:\\work\\a");
    check_freed(normalize_abs("C:\\work\\a", "\\rooted\\x"), "C:\\rooted\\x");
    check_freed(normalize_abs("C:\\work\\a", "C:rel"), "C:\\rel");
    check_freed(normalize_abs("C:\\work\\a", "a b\\c d.jde"), "C:\\work\\a\\a b\\c d.jde");
    check_freed(path_dirname("C:\\work\\a\\b.jde"), "C:\\work\\a");
    check_freed(path_dirname("C:\\a"), "C:\\");
    check_freed(path_dirname("C:\\"), "C:\\");
    check_freed(path_join("C:\\work", "x.jbc"), "C:\\work\\x.jbc");
    check_freed(path_join("C:\\", "x.jbc"), "C:\\x.jbc");
    CHECK(path_equal("C:\\Work\\A.jde", "c:\\work\\a.JDE"));
    CHECK(!path_equal("C:\\work\\a.jde", "C:\\work\\b.jde"));
    {
        char buf1[32];
        char buf2[32];
        strcpy(buf1, "C:\\a\\b");
        CHECK(path_parent_inplace(buf1));
        CHECK_STR(buf1, "C:\\a");
        CHECK(path_parent_inplace(buf1));
        CHECK_STR(buf1, "C:\\");
        CHECK(!path_parent_inplace(buf1));
        strcpy(buf2, "C:\\a");
        CHECK(path_parent_inplace(buf2));
        CHECK_STR(buf2, "C:\\");
    }
#else
    check_freed(normalize_abs("/work/a", "../b//./c/"), "/work/b/c");
    check_freed(normalize_abs("/work/a", "/x//y/../z"), "/x/z");
    check_freed(normalize_abs("/work", "../../../../q"), "/q");
    check_freed(normalize_abs("/work/a", "."), "/work/a");
    check_freed(normalize_abs("/work/a", "a b/c d.jde"), "/work/a/a b/c d.jde");
    check_freed(path_dirname("/work/a/b.jde"), "/work/a");
    check_freed(path_dirname("/a"), "/");
    check_freed(path_dirname("/"), "/");
    check_freed(path_join("/work", "x.jbc"), "/work/x.jbc");
    check_freed(path_join("/", "x.jbc"), "/x.jbc");
    CHECK(!path_equal("/work/A.jde", "/work/b.jde"));
    CHECK(path_equal("/work/A.jde", "/work/A.jde"));
    {
        char buf[32];
        strcpy(buf, "/a/b");
        CHECK(path_parent_inplace(buf));
        CHECK_STR(buf, "/a");
        CHECK(path_parent_inplace(buf));
        CHECK_STR(buf, "/");
        CHECK(!path_parent_inplace(buf));
    }
#endif
}

/* ---- JSON parser / validator --------------------------------------------- */

static const char* k_good_ok =
    "{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,"
    "\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},"
    "\"diagnostics\":[]}";

static const char* k_good_fail =
    "{\"schemaVersion\":1,\"ok\":false,\"entry\":\"C:\\\\wf\\\\s.jde\",\"mode\":\"single\","
    "\"semaRoot\":null,\"module\":\"s\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,"
    "\"total\":1},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"sema\",\"code\":"
    "\"UndefinedName\",\"message\":\"undefined name 'x'\",\"module\":\"s\",\"file\":"
    "\"C:\\\\wf\\\\s.jde\",\"span\":{\"startLine\":2,\"startColumn\":11,\"endLine\":2,"
    "\"endColumn\":12}}]}";

static bool parse_validate(const char* text, JsonValue** root_out) {
    JsonValue* root = NULL;
    char err[200];
    if (!json_parse((const unsigned char*)text, strlen(text), &root, err, sizeof(err))) {
        return false;
    }
    if (!validate_document(root, err, sizeof(err))) {
        json_free(root);
        return false;
    }
    if (root_out != NULL) {
        *root_out = root;
    } else {
        json_free(root);
    }
    return true;
}

static void expect_invalid(const char* text, const char* label) {
    JsonValue* root = NULL;
    char err[200];
    bool parsed;
    bool valid = false;
    parsed = json_parse((const unsigned char*)text, strlen(text), &root, err, sizeof(err));
    if (parsed) {
        valid = validate_document(root, err, sizeof(err));
        json_free(root);
    }
    g_checks++;
    if (valid) {
        g_failures++;
        fprintf(stderr, "FAIL [%s]: document unexpectedly validated\n", label);
    }
}

static void test_json_validator(void) {
    {
        JsonValue* root = NULL;
        CHECK(parse_validate(k_good_ok, &root));
        CHECK(root != NULL && doc_is_ok(root));
        json_free(root);
    }
    {
        JsonValue* root = NULL;
        CHECK(parse_validate(k_good_fail, &root));
        CHECK(root != NULL && !doc_is_ok(root));
        json_free(root);
    }

    /* Tampered documents must be rejected. */
    expect_invalid("[]", "array root");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true", "truncated");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\"} trailing", "not an object with fields / trailing");
    expect_invalid("{\"schemaVersion\":2,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[]}", "schemaVersion 2");
    expect_invalid("{\"schemaVersion\":\"1\",\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[]}", "schemaVersion string");
    expect_invalid("{\"schemaVersion\":1.0,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[]}", "schemaVersion 1.0");
    expect_invalid("{\"schemaVersion\":1,\"ok\":\"true\",\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[]}", "ok as string");
    expect_invalid("{\"schemaVersion\":1,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[]}", "missing ok");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"emit\",\"code\":\"EmitError\",\"message\":\"m\",\"module\":\"\"}]}", "ok true with errors");
    expect_invalid("{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":1,\"notes\":0,\"total\":1},\"diagnostics\":[{\"severity\":\"warning\",\"phase\":\"emit\",\"code\":\"EmitError\",\"message\":\"m\",\"module\":\"\"}]}", "ok false without errors");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":2},\"diagnostics\":[]}", "total mismatch");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":1,\"notes\":0,\"total\":0},\"diagnostics\":[]}", "counts do not add up");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":-1,\"warnings\":1,\"notes\":0,\"total\":0},\"diagnostics\":[]}", "negative errors");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[],\"extra\":1}", "unknown top field");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":\"R\",\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[]}", "single with semaRoot");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"project\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[]}", "project without semaRoot");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"both\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[]}", "bad mode");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":{}}", "diagnostics not array");
    expect_invalid("{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"lexical\",\"code\":\"X\",\"message\":\"m\",\"module\":\"\"}]}", "bad phase");
    expect_invalid("{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},\"diagnostics\":[{\"severity\":\"fatal\",\"phase\":\"lex\",\"code\":\"X\",\"message\":\"m\",\"module\":\"\"}]}", "bad severity");
    expect_invalid("{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"lex\",\"code\":\"bad code\",\"message\":\"m\",\"module\":\"\"}]}", "bad code");
    expect_invalid("{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"lex\",\"code\":\"X\",\"message\":\"\",\"module\":\"\"}]}", "empty message");
    expect_invalid("{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"lex\",\"code\":\"X\",\"message\":\"m\",\"module\":\"\",\"span\":{\"startLine\":1,\"startColumn\":1,\"endLine\":1,\"endColumn\":2}}]}", "span without file");
    expect_invalid("{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"lex\",\"code\":\"X\",\"message\":\"m\",\"module\":\"\",\"file\":\"f\",\"span\":{\"startLine\":0,\"startColumn\":1,\"endLine\":1,\"endColumn\":2}}]}", "span zero line");
    expect_invalid("{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"lex\",\"code\":\"X\",\"message\":\"m\",\"module\":\"\",\"file\":\"f\",\"span\":{\"startLine\":2,\"startColumn\":5,\"endLine\":2,\"endColumn\":2}}]}", "span reversed");
    expect_invalid("{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"lex\",\"code\":\"X\",\"message\":\"m\",\"module\":\"\",\"file\":\"f\",\"span\":{\"startLine\":1,\"startColumn\":1,\"endLine\":1,\"endColumn\":2,\"x\":1}}]}", "unknown span field");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[],\"ok\":true}", "duplicate key");
    expect_invalid("{\"schemaVersion\":1,\"ok\":true,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"lex\",\"code\":\"X\",\"message\":\"a\nb\",\"module\":\"\"}]}", "raw newline in string (also counts)");

    /* Parser-level failures. */
    {
        const unsigned char bom_doc[] = {0xEF, 0xBB, 0xBF, '{', '}', 0};
        JsonValue* root = NULL;
        char err[200];
        CHECK(!json_parse(bom_doc, 5, &root, err, sizeof(err)));
        CHECK(contains(err, "BOM"));
    }
    {
        const char* t = "{\"a\":\"\xff\"}";
        JsonValue* root = NULL;
        char err[200];
        CHECK(!json_parse((const unsigned char*)t, strlen(t), &root, err, sizeof(err)));
    }
    {
        const char* t = "{\"a\":\"\\ud800\"}";
        JsonValue* root = NULL;
        char err[200];
        CHECK(!json_parse((const unsigned char*)t, strlen(t), &root, err, sizeof(err)));
    }
    {
        const char* t = "{\"a\":\"\\udc00\"}";
        JsonValue* root = NULL;
        char err[200];
        CHECK(!json_parse((const unsigned char*)t, strlen(t), &root, err, sizeof(err)));
    }
    {
        const char* t = "{\"a\":\"\\q\"}";
        JsonValue* root = NULL;
        char err[200];
        CHECK(!json_parse((const unsigned char*)t, strlen(t), &root, err, sizeof(err)));
    }
    {
        const char* t = "{\"a\":1,}";
        JsonValue* root = NULL;
        char err[200];
        CHECK(!json_parse((const unsigned char*)t, strlen(t), &root, err, sizeof(err)));
    }
    {
        const char* t = "{\"a\":01}";
        JsonValue* root = NULL;
        char err[200];
        CHECK(!json_parse((const unsigned char*)t, strlen(t), &root, err, sizeof(err)));
    }

    /* Escapes and UTF-8: decoded strings must be the original text. */
    {
        const char* t =
            "{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,"
            "\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},"
            "\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"emit\",\"code\":\"EmitError\","
            "\"message\":\"q\\\" b\\\\ s\\/ \\b\\f\\n\\r\\t \\u4f60 \\ud83d\\ude00 \\u0000end\","
            "\"module\":\"\"}]}";
        JsonValue* root = NULL;
        CHECK(parse_validate(t, &root));
        if (root != NULL) {
            const JsonValue* diags = obj_get(root, "diagnostics");
            const JsonValue* d = diags->as.array.items[0];
            const JsonValue* msg = obj_get(d, "message");
            const char expected[] = "q\" b\\ s/ \b\f\n\r\t \xE4\xBD\xA0 \xF0\x9F\x98\x80 \0end";
            CHECK(msg != NULL && msg->type == JSON_STRING);
            CHECK(msg->as.string.len == sizeof(expected) - 1u);
            CHECK(memcmp(msg->as.string.data, expected, sizeof(expected) - 1u) == 0);
            json_free(root);
        }
    }
    {
        /* Raw UTF-8 passes through untouched. */
        const char* t =
            "{\"schemaVersion\":1,\"ok\":false,\"entry\":\"\\u4f60\\u597d.jde\",\"mode\":\"single\","
            "\"semaRoot\":null,\"module\":\"m\",\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,"
            "\"total\":1},\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"emit\",\"code\":"
            "\"EmitError\",\"message\":\"msg\",\"module\":\"\"}]}";
        JsonValue* root = NULL;
        CHECK(parse_validate(t, &root));
        if (root != NULL) {
            const JsonValue* e = obj_get(root, "entry");
            CHECK(jstr_is(&e->as.string, "\xE4\xBD\xA0\xE5\xA5\xBD.jde"));
            json_free(root);
        }
    }
}

/* ---- human rendering ------------------------------------------------------ */

static void test_rendering(void) {
    const char* t =
        "{\"schemaVersion\":1,\"ok\":false,\"entry\":\"E\",\"mode\":\"single\",\"semaRoot\":null,"
        "\"module\":\"m\",\"summary\":{\"errors\":2,\"warnings\":1,\"notes\":0,\"total\":3},"
        "\"diagnostics\":["
        "{\"severity\":\"error\",\"phase\":\"emit\",\"code\":\"EmitError\",\"message\":\"boom\",\"module\":\"\"},"
        "{\"severity\":\"error\",\"phase\":\"sema\",\"code\":\"ImportCycle\",\"message\":\"circular\",\"module\":\"a\",\"file\":\"C:/x/a.jde\"},"
        "{\"severity\":\"warning\",\"phase\":\"lex\",\"code\":\"W\",\"message\":\"warn \\\"q\\\"\",\"module\":\"m\",\"file\":\"m.jde\",\"span\":{\"startLine\":3,\"startColumn\":4,\"endLine\":3,\"endColumn\":9}}"
        "]}";
    JsonValue* root = NULL;
    char err[200];
    FILE* fe = tmpfile();
    char* text;
    CHECK(json_parse((const unsigned char*)t, strlen(t), &root, err, sizeof(err)));
    CHECK(root != NULL && validate_document(root, err, sizeof(err)));
    if (root == NULL) {
        return;
    }
    g_err = fe;
    render_all_diagnostics(root);
    render_summary(root);
    (void)fflush(fe);
    g_err = NULL;
    text = read_stream(fe);
    fclose(fe);
    CHECK_STR(text,
              "error[emit:EmitError]: boom\n"
              "C:/x/a.jde: error[sema:ImportCycle]: circular\n"
              "m.jde:3:4: warning[lex:W]: warn \"q\"\n"
              "jadeer: compilation failed: 2 error(s), 1 warning(s)\n");
    free(text);
    json_free(root);
}

/* ---- exit mapping --------------------------------------------------------- */

static void test_exit_mapping(void) {
    CHECK(map_vm_exit(0, false) == 0);
    CHECK(map_vm_exit(1, false) == 1);
    CHECK(map_vm_exit(2, false) == 3);
    CHECK(map_vm_exit(3, false) == 5);
    CHECK(map_vm_exit(4, false) == 5);
    CHECK(map_vm_exit(5, false) == 5);
    CHECK(map_vm_exit(9, false) == 5);
    CHECK(map_vm_exit(0, true) == 5);
    CHECK(map_vm_exit(1, true) == 5);
}

/* ---- in-process CLI checks that need only lexical paths ------------------- */

static void test_usage_level_path_checks(void) {
    char* cwd = plat_get_cwd();
    char* entry;
    char* same;
    char* out_path;
    char* args[6];
    char* out = NULL;
    char* err = NULL;
    int rc;
    size_t n;

    CHECK(cwd != NULL);
    if (cwd == NULL) {
        return;
    }
    entry = path_join(cwd, "jadeer_cli_unit_missing_entry.jde");
    same = path_join(cwd, "jadeer_cli_unit_never_written.jbc");
    out_path = path_join(cwd, "JADEER_CLI_UNIT_NEVER_WRITTEN.JBC");
    CHECK(entry != NULL && same != NULL && out_path != NULL);
    if (entry == NULL || same == NULL || out_path == NULL) {
        free(entry);
        free(same);
        free(out_path);
        free(cwd);
        return;
    }

    /* -o == entry 鈫?usage error 2 before any existence check. */
    args[0] = (char*)"jadeer";
    args[1] = (char*)"build";
    args[2] = entry;
    args[3] = (char*)"-o";
    args[4] = entry;
    rc = call_cli((const char* const*)args, 5, &out, &err);
    CHECK(rc == 2);
    CHECK(out != NULL && out[0] == '\0');
    CHECK(contains(err, "usage error"));
    free_pair(out, err);

    /* -o == --diagnostics-json 鈫?usage error 2. */
    out = NULL;
    err = NULL;
    args[0] = (char*)"jadeer";
    args[1] = (char*)"build";
    args[2] = entry;
    args[3] = (char*)"-o";
    args[4] = same;
    args[5] = (char*)"--diagnostics-json";
    {
        char* args2[7];
        args2[0] = args[0];
        args2[1] = args[1];
        args2[2] = args[2];
        args2[3] = args[3];
        args2[4] = args[4];
        args2[5] = args[5];
        args2[6] = same;
        rc = call_cli((const char* const*)args2, 7, &out, &err);
    }
    CHECK(rc == 2);
    CHECK(out != NULL && out[0] == '\0');
    free_pair(out, err);

    /* Windows compares paths case-insensitively for the collision check. */
#if defined(_WIN32)
    out = NULL;
    err = NULL;
    {
        char* args3[8];
        args3[0] = (char*)"jadeer";
        args3[1] = (char*)"build";
        args3[2] = entry;
        args3[3] = (char*)"-o";
        args3[4] = same;
        args3[5] = (char*)"--diagnostics-json";
        args3[6] = out_path;
        args3[7] = NULL;
        rc = call_cli((const char* const*)args3, 7, &out, &err);
    }
    CHECK(rc == 2);
    CHECK(out != NULL && out[0] == '\0');
    free_pair(out, err);
#endif

    /* --diagnostics-json == entry would destroy the source 鈫?usage error 2. */
    out = NULL;
    err = NULL;
    args[0] = (char*)"jadeer";
    args[1] = (char*)"check";
    args[2] = entry;
    args[3] = (char*)"--diagnostics-json";
    args[4] = entry;
    rc = call_cli((const char* const*)args, 5, &out, &err);
    CHECK(rc == 2);
    CHECK(out != NULL && out[0] == '\0');
    free_pair(out, err);

    /* Missing entry 鈫?exit 3 with a jadeer: error: line, not a usage error. */
    out = NULL;
    err = NULL;
    args[0] = (char*)"jadeer";
    args[1] = (char*)"build";
    args[2] = entry;
    rc = call_cli((const char* const*)args, 3, &out, &err);
    CHECK(rc == 3);
    CHECK(out != NULL && out[0] == '\0');
    CHECK(contains(err, "jadeer: error: entry file not found: "));
    free_pair(out, err);

    /* Nothing above may have created the probe paths. */
    CHECK(!plat_path_exists(same));
    CHECK(!plat_path_exists(out_path));

    n = 0;
    (void)n;
    free(entry);
    free(same);
    free(out_path);
    free(cwd);
}

int main(void) {
    test_help_and_version();
    test_usage_errors();
    test_parse_sub();
    test_default_output();
    test_paths();
    test_json_validator();
    test_rendering();
    test_exit_mapping();
    test_usage_level_path_checks();

    if (g_failures != 0) {
        fprintf(stderr, "test_jadeer_cli: %d of %d checks FAILED\n", g_failures, g_checks);
        return 1;
    }
    printf("test_jadeer_cli: all %d checks passed\n", g_checks);
    return 0;
}
