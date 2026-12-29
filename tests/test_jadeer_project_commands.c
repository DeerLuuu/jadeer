/* test_jadeer_project_commands.c - white-box fault-injection tests for the
 * rollback paths of `jadeer new` / `jadeer init` (contract F-02..F-04).
 *
 * The unified CLI is a single self-contained translation unit, so this test
 * includes runtime-native/tools/jadeer.c with JADEER_CLI_TESTING defined.
 * Only under that macro does jadeer.c compile the two test hooks used here:
 *   g_project_test_fail_mkdir_at - fail the Nth directory creation attempt
 *   g_project_test_fail_write    - make the exclusive main.jde write fail
 *   g_project_test_fail_json_write - make the exclusive jadeer.json write fail
 * They let the test prove that:
 *   - a failed write removes every directory this call created,
 *   - a failed mid-chain mkdir removes the directories already created,
 *   - an existing empty target directory is never removed,
 *   - init leaves an existing directory and its files untouched on failure.
 *
 * Everything happens inside a freshly created unique directory under the OS
 * temp directory; no repository or user file is touched.
 */
#define JADEER_CLI_TESTING 1
#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#include "../runtime-native/tools/jadeer.c"

#if defined(_WIN32)
#define TB_SEP "\\"
#define TB_CHDIR(p) _chdir(p)
#else
#define TB_SEP "/"
#define TB_CHDIR(p) chdir(p)
#endif

static int tb_checks = 0;
static int tb_failures = 0;

#define TB_CHECK(cond)                                                              \
    do {                                                                            \
        tb_checks++;                                                                \
        if (!(cond)) {                                                              \
            tb_failures++;                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                           \
    } while (0)

static char* tb_read_stream(FILE* f) {
    long sz;
    size_t n;
    char* buf;
    (void)fflush(f);
    if (fseek(f, 0, SEEK_END) != 0) {
        return NULL;
    }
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

/* Run jcli_run in-process with stdout/stderr captured through tmpfile(). */
static int tb_run(int argc, char** argv, char** out, char** err) {
    FILE* fo = tmpfile();
    FILE* fe = tmpfile();
    int rc;
    *out = NULL;
    *err = NULL;
    if (fo == NULL || fe == NULL) {
        if (fo != NULL) {
            fclose(fo);
        }
        if (fe != NULL) {
            fclose(fe);
        }
        return -1;
    }
    g_out = fo;
    g_err = fe;
    rc = jcli_run(argc, argv);
    *out = tb_read_stream(fo);
    *err = tb_read_stream(fe);
    fclose(fo);
    fclose(fe);
    g_out = NULL;
    g_err = NULL;
    return rc;
}

static void tb_reset_hooks(void) {
    g_project_test_fail_mkdir_at = -1;
    g_project_test_mkdir_attempts = 0;
    g_project_test_fail_write = 0;
    g_project_test_fail_json_write = 0;
}

static bool tb_has_prefix(const char* s, const char* prefix) {
    return s != NULL && strncmp(s, prefix, strlen(prefix)) == 0;
}

/* Exactly one line: non-empty, ends in a single LF and has no other LF. */
static bool tb_is_single_line(const char* s) {
    size_t n;
    if (s == NULL) {
        return false;
    }
    n = strlen(s);
    if (n == 0 || s[n - 1] != '\n') {
        return false;
    }
    return strchr(s, '\n') == s + n - 1;
}

int main(void) {
    char* saved = plat_get_cwd();
    char* tmp = plat_get_temp_dir();
    char* root = NULL;
    unsigned int tries;

    if (saved == NULL || tmp == NULL) {
        fprintf(stderr, "test_jadeer_project_commands: cannot determine cwd or temp directory\n");
        return 2;
    }
    for (tries = 0; tries < 100u && root == NULL; ++tries) {
        char name[96];
        char* cand;
        (void)snprintf(name, sizeof(name), "jadeer-project-test-%lu-%u",
                       (unsigned long)plat_pid(), tries);
        cand = path_join(tmp, name);
        if (cand == NULL) {
            break;
        }
        if (plat_mkdir(cand)) {
            root = cand;
            break;
        }
        free(cand);
    }
    if (root == NULL || TB_CHDIR(root) != 0) {
        fprintf(stderr, "test_jadeer_project_commands: cannot create or enter a scratch directory\n");
        return 2;
    }

    /* ---- 1: failed write removes every directory created by `new` -------- */
    {
        char* argv[] = {"jadeer", "new", "a" TB_SEP "b" TB_SEP "c"};
        char* out = NULL;
        char* err = NULL;
        int rc;
        tb_reset_hooks();
        g_project_test_fail_write = 1;
        rc = tb_run(3, argv, &out, &err);
        TB_CHECK(rc == 3);
        TB_CHECK(out != NULL && out[0] == '\0');
        TB_CHECK(tb_has_prefix(err, "jadeer: error: cannot write main.jde: a" TB_SEP "b" TB_SEP "c" TB_SEP "main.jde: "));
        TB_CHECK(tb_is_single_line(err));
        TB_CHECK(!plat_path_exists("a"));
        TB_CHECK(!plat_path_exists("a" TB_SEP "b"));
        TB_CHECK(!plat_path_exists("a" TB_SEP "b" TB_SEP "c"));
        TB_CHECK(project_scan_dir(root) == 1);
        free(out);
        free(err);
        tb_reset_hooks();
    }

    /* ---- 2: a failed mid-chain mkdir removes the directories made so far -- */
    {
        char* argv[] = {"jadeer", "new", "d" TB_SEP "e" TB_SEP "f"};
        char* out = NULL;
        char* err = NULL;
        int rc;
        tb_reset_hooks();
        g_project_test_fail_mkdir_at = 2;
        rc = tb_run(3, argv, &out, &err);
        TB_CHECK(rc == 3);
        TB_CHECK(out != NULL && out[0] == '\0');
        TB_CHECK(tb_has_prefix(err, "jadeer: error: cannot create project directory: "));
        TB_CHECK(tb_is_single_line(err));
        TB_CHECK(!plat_path_exists("d"));
        TB_CHECK(!plat_path_exists("d" TB_SEP "e"));
        TB_CHECK(!plat_path_exists("d" TB_SEP "e" TB_SEP "f"));
        TB_CHECK(project_scan_dir(root) == 1);
        free(out);
        free(err);
        tb_reset_hooks();
    }

    /* ---- 3: an existing empty target directory survives a failed write ---- */
    {
        char* argv[] = {"jadeer", "new", "existing"};
        char* out = NULL;
        char* err = NULL;
        int rc;
        tb_reset_hooks();
        TB_CHECK(plat_mkdir("existing"));
        g_project_test_fail_write = 1;
        rc = tb_run(3, argv, &out, &err);
        TB_CHECK(rc == 3);
        TB_CHECK(out != NULL && out[0] == '\0');
        TB_CHECK(tb_has_prefix(err, "jadeer: error: cannot write main.jde: existing" TB_SEP "main.jde: "));
        TB_CHECK(tb_is_single_line(err));
        TB_CHECK(plat_is_directory("existing"));
        TB_CHECK(project_scan_dir("existing") == 1);
        TB_CHECK(!plat_path_exists("existing" TB_SEP "main.jde"));
        plat_remove_dir("existing");
        free(out);
        free(err);
        tb_reset_hooks();
    }

    /* ---- 4: init leaves the directory and its files untouched on failure -- */
    {
        char* argv[] = {"jadeer", "init", "initdir"};
        char* out = NULL;
        char* err = NULL;
        int rc;
        const unsigned char keep[] = "KEEP";
        tb_reset_hooks();
        TB_CHECK(plat_mkdir("initdir"));
        TB_CHECK(plat_write_new_file("initdir" TB_SEP "keep.txt", keep, 4u));
        g_project_test_fail_write = 1;
        rc = tb_run(3, argv, &out, &err);
        TB_CHECK(rc == 3);
        TB_CHECK(out != NULL && out[0] == '\0');
        TB_CHECK(tb_has_prefix(err, "jadeer: error: cannot write main.jde: initdir" TB_SEP "main.jde: "));
        TB_CHECK(tb_is_single_line(err));
        TB_CHECK(plat_is_directory("initdir"));
        TB_CHECK(!plat_path_exists("initdir" TB_SEP "main.jde"));
        TB_CHECK(plat_is_regular_file("initdir" TB_SEP "keep.txt"));
        TB_CHECK(project_scan_dir("initdir") == 2);
        plat_remove_file("initdir" TB_SEP "keep.txt");
        plat_remove_dir("initdir");
        free(out);
        free(err);
        tb_reset_hooks();
    }

    /* ---- 5: with the hooks disabled the same invocation succeeds ---------- */
    {
        char* argv[] = {"jadeer", "new", "ok" TB_SEP "sub"};
        char* out = NULL;
        char* err = NULL;
        unsigned char* data = NULL;
        size_t len = 0;
        int rc;
        tb_reset_hooks();
        rc = tb_run(3, argv, &out, &err);
        TB_CHECK(rc == 0);
        TB_CHECK(out != NULL && strcmp(out, "jadeer: created project: ok" TB_SEP "sub\n\nNext steps:\n  cd \"ok" TB_SEP "sub\"\n  jadeer run main.jde\n") == 0);
        TB_CHECK(err != NULL && err[0] == '\0');
        TB_CHECK(plat_read_file("ok" TB_SEP "sub" TB_SEP "main.jde", &data, &len));
        TB_CHECK(data != NULL && len == 90u && memcmp(data, k_project_template, 90u) == 0);
        free(data);
        TB_CHECK(plat_read_file("ok" TB_SEP "sub" TB_SEP "jadeer.json", &data, &len));
        {
            char* expected_json = project_json_template_for_name("sub");
            TB_CHECK(expected_json != NULL);
            TB_CHECK(data != NULL && expected_json != NULL &&
                     len == strlen(expected_json) && memcmp(data, expected_json, len) == 0);
            free(expected_json);
        }
        free(data);
        TB_CHECK(project_scan_dir("ok" TB_SEP "sub") == 2);
        plat_remove_file("ok" TB_SEP "sub" TB_SEP "main.jde");
        plat_remove_file("ok" TB_SEP "sub" TB_SEP "jadeer.json");
        plat_remove_dir("ok" TB_SEP "sub");
        plat_remove_dir("ok");
        free(out);
        free(err);
    }

    /* ---- 6: failed jadeer.json write rolls back main and new dirs -------- */
    {
        char* argv[] = {"jadeer", "new", "jf" TB_SEP "sub"};
        char* out = NULL;
        char* err = NULL;
        int rc;
        tb_reset_hooks();
        g_project_test_fail_json_write = 1;
        rc = tb_run(3, argv, &out, &err);
        TB_CHECK(rc == 3);
        TB_CHECK(out != NULL && out[0] == '\0');
        TB_CHECK(tb_has_prefix(err, "jadeer: error: cannot write jadeer.json: jf" TB_SEP "sub" TB_SEP "jadeer.json: "));
        TB_CHECK(tb_is_single_line(err));
        TB_CHECK(!plat_path_exists("jf"));
        TB_CHECK(project_scan_dir(root) == 1);
        free(out);
        free(err);
        tb_reset_hooks();
    }

    /* ---- 7: init manifest write failure removes only the new main.jde ---- */
    {
        char* argv[] = {"jadeer", "init", "ij"};
        char* out = NULL;
        char* err = NULL;
        int rc;
        const unsigned char keep[] = "KEEP";
        tb_reset_hooks();
        TB_CHECK(plat_mkdir("ij"));
        TB_CHECK(plat_write_new_file("ij" TB_SEP "keep.txt", keep, 4u));
        g_project_test_fail_json_write = 1;
        rc = tb_run(3, argv, &out, &err);
        TB_CHECK(rc == 3);
        TB_CHECK(out != NULL && out[0] == '\0');
        TB_CHECK(tb_has_prefix(err, "jadeer: error: cannot write jadeer.json: ij" TB_SEP "jadeer.json: "));
        TB_CHECK(tb_is_single_line(err));
        TB_CHECK(plat_is_directory("ij"));
        TB_CHECK(!plat_path_exists("ij" TB_SEP "main.jde"));
        TB_CHECK(!plat_path_exists("ij" TB_SEP "jadeer.json"));
        TB_CHECK(plat_is_regular_file("ij" TB_SEP "keep.txt"));
        TB_CHECK(project_scan_dir("ij") == 2);
        plat_remove_file("ij" TB_SEP "keep.txt");
        plat_remove_dir("ij");
        free(out);
        free(err);
        tb_reset_hooks();
    }

    (void)TB_CHDIR(saved);
    plat_remove_dir(root);
    free(root);
    free(tmp);
    free(saved);

    if (tb_failures == 0) {
        printf("test_jadeer_project_commands: ALL %d assertions passed\n", tb_checks);
        return 0;
    }
    printf("test_jadeer_project_commands: %d of %d assertions FAILED\n", tb_failures, tb_checks);
    return 1;
}
