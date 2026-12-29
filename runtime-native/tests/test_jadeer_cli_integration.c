/* test_jadeer_cli_integration.c - black-box integration tests for jadeer.exe.
 *
 * Usage: test_jadeer_cli_integration <path-to-jadeer.exe> <path-to-fake-vm.exe>
 *
 * jadeer is launched as a real child process with captured stdout/stderr and
 * an explicit working directory.  JADEER_STAGE1 / JADEER_VM /
 * JADEER_SOURCE_ROOT point at a scratch toolchain whose "VM" is
 * fake_vm_for_cli.exe: it records its argv/cwd and emits schemaVersion 1
 * diagnostics documents on demand.  This exercises the complete CLI pipeline
 * (argument parsing, preflight, toolchain discovery, subprocess protocol,
 * document validation, publishing, cleanup and exit-code mapping) without
 * depending on the self-hosted compiler being rebuilt yet.  The real compiler
 * path is covered by the repository verification script and the acceptance
 * matrix.
 *
 * Windows is the acceptance platform; other hosts report SKIPPED and pass.
 */
#if !defined(_WIN32)

#include <stdio.h>

int main(void) {
    printf("test_jadeer_cli_integration: SKIPPED (Windows-only black-box test)\n");
    return 0;
}

#else

#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

static char g_root[1024];
static char g_jadeer[1024];
static char g_fakevm[1024];
static char g_stage1[1024];
static char g_srcroot[1024];
static char g_log[1024];
static char g_entry[1024];
static char g_err_entry[1024];
static char g_srcdir[1024];
static char g_outdir[1024];
static char g_hello_jbc[1024];

#define FAILF(...)                                                                      \
    do {                                                                                \
        g_failures++;                                                                   \
        fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                            \
        fprintf(stderr, __VA_ARGS__);                                                   \
        fprintf(stderr, "\n");                                                          \
    } while (0)

static void check_true(bool cond, const char* label) {
    g_checks++;
    if (!cond) {
        FAILF("%s", label);
    }
}

static void check_eq_int(long long actual, long long expected, const char* label) {
    g_checks++;
    if (actual != expected) {
        FAILF("%s: expected %lld, got %lld", label, expected, actual);
    }
}

static void check_eq_str(const char* actual, const char* expected, const char* label) {
    g_checks++;
    if (actual == NULL || expected == NULL || strcmp(actual, expected) != 0) {
        FAILF("%s:\n--- expected ---\n%s\n--- actual ---\n%s", label,
              expected ? expected : "(null)", actual ? actual : "(null)");
    }
}

static void check_contains(const char* hay, const char* needle, const char* label) {
    g_checks++;
    if (hay == NULL || needle == NULL || strstr(hay, needle) == NULL) {
        FAILF("%s: missing substring [%s] in:\n%s", label, needle ? needle : "(null)",
              hay ? hay : "(null)");
    }
}

static void check_not_contains(const char* hay, const char* needle, const char* label) {
    g_checks++;
    if (hay != NULL && needle != NULL && strstr(hay, needle) != NULL) {
        FAILF("%s: unexpected substring [%s] in:\n%s", label, needle, hay);
    }
}

static char g_pool[8][1024];
static int g_pool_next = 0;

/* rp("a\\b") -> <root>\\a\\b ; rp(NULL) -> <root> */
static const char* rp(const char* rel) {
    char* b = g_pool[g_pool_next++ % 8];
    if (rel == NULL || rel[0] == '\0') {
        snprintf(b, 1024, "%s", g_root);
    } else {
        snprintf(b, 1024, "%s\\%s", g_root, rel);
    }
    return b;
}

static bool file_exists(const char* path) {
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static bool dir_exists(const char* path) {
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static void ensure_dir(const char* path) {
    char tmp[1024];
    size_t i;
    size_t n = strlen(path);
    if (n >= sizeof(tmp)) {
        return;
    }
    memcpy(tmp, path, n + 1u);
    for (i = 0; i < n; ++i) {
        if (tmp[i] == '\\' || tmp[i] == '/') {
            char saved = tmp[i];
            if (i > 0 && !(i == 2 && tmp[1] == ':')) {
                tmp[i] = '\0';
                (void)CreateDirectoryA(tmp, NULL);
            }
            tmp[i] = saved;
        }
    }
    (void)CreateDirectoryA(tmp, NULL);
}

static bool write_text(const char* path, const char* text) {
    FILE* f = fopen(path, "wb");
    size_t n = strlen(text);
    bool ok;
    if (f == NULL) {
        return false;
    }
    ok = n == 0 || fwrite(text, 1, n, f) == n;
    fclose(f);
    return ok;
}

static char* read_all(const char* path, size_t* len_out) {
    FILE* f = fopen(path, "rb");
    char* buf;
    long sz;
    size_t n;
    if (len_out != NULL) {
        *len_out = 0;
    }
    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    sz = ftell(f);
    rewind(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    buf = (char*)malloc((size_t)sz + 1u);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    fclose(f);
    if (len_out != NULL) {
        *len_out = n;
    }
    return buf;
}

static void del_file(const char* path) {
    (void)DeleteFileA(path);
}

/* Does <dir> contain an entry whose name contains `needle`? */
static bool dir_contains_name(const char* dir, const char* needle) {
    char pattern[1200];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(pattern, sizeof(pattern), "%s\\*", dir);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    do {
        if (strstr(fd.cFileName, needle) != NULL) {
            (void)FindClose(h);
            return true;
        }
    } while (FindNextFileA(h, &fd));
    (void)FindClose(h);
    return false;
}

/* Count entries of %TEMP% named "jadeer-*" (workspace directories). */
static int count_temp_jadeer_entries(void) {
    char pattern[1200];
    const char* temp = getenv("TEMP");
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int count = 0;
    if (temp == NULL || temp[0] == '\0') {
        return 0;
    }
    snprintf(pattern, sizeof(pattern), "%s\\jadeer-*", temp);
    h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    do {
        count++;
    } while (FindNextFileA(h, &fd));
    (void)FindClose(h);
    return count;
}

static void remove_tree(const char* path) {
    char pattern[1200];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    if ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        (void)DeleteFileA(path);
        return;
    }
    snprintf(pattern, sizeof(pattern), "%s\\*", path);
    h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char child[1400];
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) {
                continue;
            }
            snprintf(child, sizeof(child), "%s\\%s", path, fd.cFileName);
            remove_tree(child);
        } while (FindNextFileA(h, &fd));
        (void)FindClose(h);
    }
    (void)RemoveDirectoryA(path);
}

static void set_env(const char* name, const char* value) {
    (void)_putenv_s(name, value == NULL ? "" : value);
}

static void env_defaults(void) {
    set_env("JADEER_STAGE1", g_stage1);
    set_env("JADEER_VM", g_fakevm);
    set_env("JADEER_SOURCE_ROOT", g_srcroot);
    set_env("FAKE_JV_LOG", g_log);
    set_env("FAKE_JV_COMPILE", "ok");
    set_env("FAKE_JV_RUN", "0");
}

static void log_reset(void) {
    FILE* f = fopen(g_log, "wb");
    if (f != NULL) {
        fclose(f);
    }
}

static char* log_read(void) {
    char* text = read_all(g_log, NULL);
    return text != NULL ? text : (char*)calloc(1, 1);
}

/* ---- spawning jadeer with captured stdout/stderr ------------------------- */

typedef struct Cap {
    int rc;
    char* out;
    char* err;
} Cap;

static void append_slice(char* cmd, size_t cap, size_t* len, const char* s, size_t n) {
    if (*len + n >= cap) {
        return;
    }
    memcpy(cmd + *len, s, n);
    *len += n;
    cmd[*len] = '\0';
}

static void append_char(char* cmd, size_t cap, size_t* len, char c) {
    append_slice(cmd, cap, len, &c, 1u);
}

static void append_quoted(char* cmd, size_t cap, size_t* len, const char* arg) {
    bool need = arg[0] == '\0';
    const char* p;
    for (p = arg; *p != '\0'; ++p) {
        if (*p == ' ' || *p == '\t' || *p == '"') {
            need = true;
            break;
        }
    }
    if (!need) {
        append_slice(cmd, cap, len, arg, strlen(arg));
        return;
    }
    append_char(cmd, cap, len, '"');
    p = arg;
    for (;;) {
        size_t backslashes = 0;
        size_t k;
        while (*p == '\\') {
            ++p;
            ++backslashes;
        }
        if (*p == '\0') {
            for (k = 0; k < backslashes * 2u; ++k) {
                append_char(cmd, cap, len, '\\');
            }
            break;
        }
        if (*p == '"') {
            for (k = 0; k < backslashes * 2u + 1u; ++k) {
                append_char(cmd, cap, len, '\\');
            }
            append_char(cmd, cap, len, '"');
        } else {
            for (k = 0; k < backslashes; ++k) {
                append_char(cmd, cap, len, '\\');
            }
            append_char(cmd, cap, len, *p);
        }
        ++p;
    }
    append_char(cmd, cap, len, '"');
}

static Cap run_child(const char* cwd, const char* const* args) {
    Cap cap;
    char cmd[16384];
    char outpath[1024];
    char errpath[1024];
    size_t len = 0;
    size_t i;
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    HANDLE hout;
    HANDLE herr;
    HANDLE hin;
    BOOL ok;
    DWORD code = 0;

    cap.rc = -999;
    cap.out = NULL;
    cap.err = NULL;
    cmd[0] = '\0';
    for (i = 0; args[i] != NULL; ++i) {
        if (i > 0) {
            append_char(cmd, sizeof(cmd), &len, ' ');
        }
        append_quoted(cmd, sizeof(cmd), &len, args[i]);
    }
    snprintf(outpath, sizeof(outpath), "%s\\_capture_out.txt", g_root);
    snprintf(errpath, sizeof(errpath), "%s\\_capture_err.txt", g_root);
    memset(&sa, 0, sizeof(sa));
    sa.nLength = (DWORD)sizeof(sa);
    sa.bInheritHandle = TRUE;
    hout = CreateFileA(outpath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    herr = CreateFileA(errpath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    hin = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    memset(&si, 0, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hin;
    si.hStdOutput = hout;
    si.hStdError = herr;
    memset(&pi, 0, sizeof(pi));
    ok = CreateProcessA(args[0], cmd, NULL, NULL, TRUE, 0, NULL, cwd, &si, &pi);
    if (hout != INVALID_HANDLE_VALUE) {
        CloseHandle(hout);
    }
    if (herr != INVALID_HANDLE_VALUE) {
        CloseHandle(herr);
    }
    if (hin != INVALID_HANDLE_VALUE) {
        CloseHandle(hin);
    }
    if (!ok) {
        cap.rc = -1;
        cap.out = (char*)calloc(1, 1);
        cap.err = (char*)calloc(1, 1);
        FAILF("CreateProcess failed for [%s] (error %lu)", cmd, (unsigned long)GetLastError());
        return cap;
    }
    (void)WaitForSingleObject(pi.hProcess, INFINITE);
    (void)GetExitCodeProcess(pi.hProcess, &code);
    (void)CloseHandle(pi.hThread);
    (void)CloseHandle(pi.hProcess);
    cap.rc = (int)code;
    cap.out = read_all(outpath, NULL);
    cap.err = read_all(errpath, NULL);
    if (cap.out == NULL) {
        cap.out = (char*)calloc(1, 1);
    }
    if (cap.err == NULL) {
        cap.err = (char*)calloc(1, 1);
    }
    return cap;
}

static void free_cap(Cap* cap) {
    free(cap->out);
    free(cap->err);
    cap->out = NULL;
    cap->err = NULL;
}

static void check_cap_rc(const Cap* cap, int expected, const char* label) {
    g_checks++;
    if (cap->rc != expected) {
        FAILF("%s: expected exit %d, got %d\nstdout: [%s]\nstderr: [%s]", label, expected, cap->rc,
              cap->out ? cap->out : "", cap->err ? cap->err : "");
    }
}

static Cap run_jadeer(const char* cwd, const char* first, ...) {
    const char* args[16];
    int n = 0;
    va_list ap;
    const char* a;
    args[n++] = g_jadeer;
    if (first != NULL) {
        args[n++] = first;
    }
    va_start(ap, first);
    while (first != NULL) {
        a = va_arg(ap, const char*);
        if (a == NULL) {
            break;
        }
        if (n < 15) {
            args[n++] = a;
        }
    }
    va_end(ap);
    args[n] = NULL;
    return run_child(cwd, args);
}

/* JSON-escape a Windows path (only backslashes need escaping here). */
static void json_escape_path(const char* in, char* out, size_t cap) {
    size_t n = 0;
    const char* p;
    for (p = in; *p != '\0'; ++p) {
        if (*p == '\\' || *p == '"') {
            if (n + 2u >= cap) {
                break;
            }
            out[n++] = '\\';
            out[n++] = *p;
        } else {
            if (n + 1u >= cap) {
                break;
            }
            out[n++] = *p;
        }
    }
    out[n] = '\0';
}

/* ========================================================================== */

int main(int argc, char** argv) {
    char temp[1024];
    int temp_count_before;
    char hello_text[512];
    Cap cap;
    char* log;

    if (argc < 3) {
        fprintf(stderr, "usage: test_jadeer_cli_integration <jadeer.exe> <fake-vm.exe>\n");
        return 2;
    }
    if (!file_exists(argv[1]) || !file_exists(argv[2])) {
        fprintf(stderr, "test_jadeer_cli_integration: missing jadeer or fake vm executable\n");
        return 2;
    }
    {
        char full[1024];
        DWORD nfull;
        nfull = GetFullPathNameA(argv[1], (DWORD)sizeof(full), full, NULL);
        if (nfull == 0 || nfull >= sizeof(full)) {
            fprintf(stderr, "test_jadeer_cli_integration: cannot resolve jadeer path\n");
            return 2;
        }
        snprintf(g_jadeer, sizeof(g_jadeer), "%s", full);
        nfull = GetFullPathNameA(argv[2], (DWORD)sizeof(full), full, NULL);
        if (nfull == 0 || nfull >= sizeof(full)) {
            fprintf(stderr, "test_jadeer_cli_integration: cannot resolve fake vm path\n");
            return 2;
        }
        snprintf(g_fakevm, sizeof(g_fakevm), "%s", full);
    }
    if (GetTempPathA((DWORD)sizeof(temp), temp) == 0) {
        fprintf(stderr, "test_jadeer_cli_integration: cannot get TEMP path\n");
        return 2;
    }
    {
        size_t tl = strlen(temp);
        if (tl > 0 && temp[tl - 1] == '\\') {
            temp[tl - 1] = '\0';
        }
    }
    snprintf(g_root, sizeof(g_root), "%s\\jadeer cli it %lu", temp,
             (unsigned long)GetCurrentProcessId());
    remove_tree(g_root);
    ensure_dir(g_root);
    snprintf(g_stage1, sizeof(g_stage1), "%s\\stage1.jbc", g_root);
    snprintf(g_log, sizeof(g_log), "%s\\fake.log", g_root);
    snprintf(g_srcroot, sizeof(g_srcroot), "%s\\srcroot", g_root);
    snprintf(g_srcdir, sizeof(g_srcdir), "%s\\src dir", g_root);
    snprintf(g_outdir, sizeof(g_outdir), "%s\\out dir", g_root);
    snprintf(g_entry, sizeof(g_entry), "%s\\hello.jde", g_srcdir);
    snprintf(g_err_entry, sizeof(g_err_entry), "%s\\err.jde", g_srcdir);
    snprintf(g_hello_jbc, sizeof(g_hello_jbc), "%s\\hello.jbc", g_srcdir);

    ensure_dir(g_srcdir);
    ensure_dir(g_outdir);
    ensure_dir(rp("srcroot\\compiler\\src\\lexer"));
    ensure_dir(rp("srcroot\\build"));
    write_text(rp("srcroot\\compiler\\src\\lexer\\unicode_scalars.txt"), "0041\n");
    write_text(g_stage1, "fake stage1 image\n");
    snprintf(hello_text, sizeof(hello_text),
             "func main() -> void:\n    print(\"hi\")\n");
    write_text(g_entry, hello_text);
    write_text(g_err_entry, "func main() -> void:\n    var s: String = \"oops\n");
    env_defaults();

    /* ---- A: help / version / usage errors -------------------------------- */
    {
        const char* a1[] = {g_jadeer, "--version", NULL};
        cap = run_child(g_root, a1);
        check_cap_rc(&cap, 0, "A --version");
        check_eq_str(cap.out, "jadeer 1.0.0\nVM 0.3.0\n", "A --version stdout");
        check_eq_str(cap.err, "", "A --version stderr");
        free_cap(&cap);

        a1[1] = "--help";
        cap = run_child(g_root, a1);
        check_cap_rc(&cap, 0, "A --help");
        check_contains(cap.out, "build", "A --help lists build");
        check_contains(cap.out, "run", "A --help lists run");
        check_contains(cap.out, "check", "A --help lists check");
        check_eq_str(cap.err, "", "A --help stderr");
        free_cap(&cap);

        cap = run_jadeer(g_root, "build", "--help", NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "A build --help");
        check_contains(cap.out, "--sema-root", "A build help --sema-root");
        check_contains(cap.out, "--diagnostics-json", "A build help --diagnostics-json");
        check_eq_str(cap.err, "", "A build --help stderr");
        free_cap(&cap);

        log_reset();
        cap = run_jadeer(g_root, "build", g_entry, "--json", NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 2, "A build --json");
        check_eq_str(cap.out, "", "A build --json stdout");
        check_contains(cap.err, "jadeer: usage error: ", "A build --json stderr line 1");
        check_contains(cap.err, "Try 'jadeer --help' for more information.\n",
                       "A build --json stderr line 2");
        free_cap(&cap);
        log = log_read();
        check_eq_str(log, "", "A usage error must not start the toolchain");
        free(log);

        cap = run_jadeer(g_root, "check", g_entry, "--json", "--json", NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 2, "A duplicate --json");
        check_eq_str(cap.out, "", "A duplicate --json stdout");
        free_cap(&cap);

        cap = run_jadeer(g_root, "frobnicate", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 2, "A unknown subcommand");
        check_contains(cap.err, "jadeer: usage error: ", "A unknown subcommand stderr");
        free_cap(&cap);

        cap = run_jadeer(g_root, "build", g_entry, "-o", NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 2, "A -o without value");
        free_cap(&cap);

        cap = run_jadeer(g_root, "build", g_entry, "--sema-root=C:\\x", NULL, NULL, NULL, NULL, NULL,
                         NULL);
        check_cap_rc(&cap, 2, "A --opt=value");
        free_cap(&cap);

        cap = run_jadeer(g_root, "check", g_entry, "--help", "--bogus", NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "A help priority");
        check_contains(cap.out, "Usage: jadeer check", "A help priority stdout");
        check_eq_str(cap.err, "", "A help priority stderr");
        free_cap(&cap);
    }

    /* ---- B: build with default output path, protocol & cwd --------------- */
    {
        char expected_out[1300];
        char expected_prefix[4096];
        size_t pn = strlen(g_entry);
        del_file(g_hello_jbc);
        log_reset();
        temp_count_before = count_temp_jadeer_entries();

        cap = run_jadeer(g_root, "build", g_entry, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "B build default output");
        snprintf(expected_out, sizeof(expected_out), "jadeer: built %.*s.jbc\n", (int)(pn - 4u),
                 g_entry);
        check_eq_str(cap.out, expected_out, "B build stdout");
        check_eq_str(cap.err, "", "B build stderr");
        check_not_contains(cap.out, "FAKE-COMPILER-STDOUT", "B compiler stdout must be captured");
        check_not_contains(cap.err, "FAKE-COMPILER-STDERR", "B compiler stderr must be captured");
        free_cap(&cap);

        check_true(file_exists(g_hello_jbc), "B default output exists");
        {
            size_t n = 0;
            char* img = read_all(g_hello_jbc, &n);
            check_true(img != NULL && n == 8u && memcmp(img, "JBCFAKE\n", 8u) == 0,
                       "B default output content");
            free(img);
        }
        check_true(!dir_contains_name(g_srcdir, ".jadeer-tmp-"), "B no temp leftovers in src dir");
        check_eq_int(count_temp_jadeer_entries(), temp_count_before,
                     "B no jadeer-* workspace left in TEMP");

        log = log_read();
        check_contains(log, "compile cwd=", "B log cwd line");
        {
            char want[1300];
            snprintf(want, sizeof(want), "compile cwd=%s\n", g_srcroot);
            check_contains(log, want, "B compiler child cwd must be the source root");
            snprintf(want, sizeof(want), "compile exe=%s\n", g_fakevm);
            check_contains(log, want, "B probe compiler exe is jadeer-vm override");
        }
        snprintf(expected_prefix, sizeof(expected_prefix),
                 "compile arg=%s\ncompile arg=--entry\ncompile arg=main\n"
                 "compile arg=--max-steps\ncompile arg=unlimited\n"
                 "compile arg=--max-depth\ncompile arg=unlimited\n"
                 "compile arg=--max-stack-slots\ncompile arg=unlimited\n"
                 "compile arg=--\ncompile arg=%s\ncompile arg=--emit-jbc\n"
                 "compile arg=%s.jadeer-tmp-",
                 g_stage1, g_entry, g_hello_jbc);
        check_contains(log, expected_prefix, "B compiler argv must follow the frozen protocol");
        check_contains(log, "compile arg=--diagnostics-json\ncompile arg=", "B diagnostics-json flag");
        check_contains(log, "diagnostics.json\n", "B private diagnostics path");
        check_not_contains(log, "--sema-root", "B single-file mode has no --sema-root");
        check_not_contains(log, "out dir", "B compiler never sees a user path");
        free(log);
    }

    /* ---- C: build -o with spaces and --diagnostics-json ------------------- */
    {
        char outarg[1024];
        char diagarg[1024];
        char expected_out[1300];
        snprintf(outarg, sizeof(outarg), "%s\\custom name.jbc", g_outdir);
        snprintf(diagarg, sizeof(diagarg), "%s\\diag one.json", g_outdir);
        del_file(outarg);
        del_file(diagarg);
        log_reset();
        temp_count_before = count_temp_jadeer_entries();

        cap = run_jadeer(g_root, "build", g_entry, "-o", outarg, "--diagnostics-json", diagarg, NULL,
                         NULL, NULL);
        check_cap_rc(&cap, 0, "C build -o --diagnostics-json");
        snprintf(expected_out, sizeof(expected_out), "jadeer: built %s\n", outarg);
        check_eq_str(cap.out, expected_out, "C build stdout echoes the raw -o value");
        check_eq_str(cap.err, "", "C build stderr");
        free_cap(&cap);

        {
            size_t n = 0;
            char* img = read_all(outarg, &n);
            check_true(img != NULL && n == 8u && memcmp(img, "JBCFAKE\n", 8u) == 0,
                       "C -o output content");
            free(img);
        }
        {
            char* diag = read_all(diagarg, NULL);
            check_true(diag != NULL, "C user diagnostics-json exists");
            if (diag != NULL) {
                check_contains(diag, "\"schemaVersion\":1,\"ok\":true,\"entry\":",
                               "C diagnostics document start");
                check_contains(diag, "\"mode\":\"single\",\"semaRoot\":null,", "C single mode");
                check_contains(diag, "\"diagnostics\":[]}\n", "C empty diagnostics + trailing LF");
                check_true(strlen(diag) > 0 && diag[strlen(diag) - 1] == '\n', "C diag ends with LF");
                free(diag);
            }
        }
        check_true(!dir_contains_name(g_outdir, ".jadeer-tmp-"), "C no temp leftovers in out dir");
        check_eq_int(count_temp_jadeer_entries(), temp_count_before,
                     "C no jadeer-* workspace left in TEMP");
        log = log_read();
        check_not_contains(log, diagarg, "C compiler must never write the user diagnostics path");
        {
            char want[1300];
            snprintf(want, sizeof(want), "compile arg=%s.jadeer-tmp-", outarg);
            check_contains(log, want, "C compiler emits to the same-dir temp image");
        }
        free(log);
    }

    /* ---- D: check --json passthrough -------------------------------------- */
    {
        char d5[1024];
        char* d5text;
        size_t d5len = 0;
        snprintf(d5, sizeof(d5), "%s\\d5.json", g_outdir);
        del_file(d5);
        del_file(g_hello_jbc);
        log_reset();
        temp_count_before = count_temp_jadeer_entries();

        cap = run_jadeer(g_root, "check", g_entry, "--json", "--diagnostics-json", d5, NULL, NULL,
                         NULL);
        check_cap_rc(&cap, 0, "D check --json");
        check_eq_str(cap.err, "", "D check --json stderr");
        {
            const char* doc_prefix = "{\"schemaVersion\":1,\"ok\":true,";
            check_true(cap.out != NULL && strncmp(cap.out, doc_prefix, strlen(doc_prefix)) == 0,
                       "D stdout is the raw document");
        }
        d5text = read_all(d5, &d5len);
        check_true(d5text != NULL, "D --diagnostics-json file exists");
        if (d5text != NULL) {
            check_true(strlen(cap.out) == d5len && memcmp(cap.out, d5text, d5len) == 0,
                       "D stdout bytes == diagnostics file bytes");
            free(d5text);
        }
        check_true(!file_exists(g_hello_jbc), "D check publishes no .jbc");
        check_eq_int(count_temp_jadeer_entries(), temp_count_before, "D no workspace left");
        log = log_read();
        check_not_contains(log, "run arg=", "D check never runs the program");
        free(log);
        free_cap(&cap);
    }

    /* ---- E: check human mode, relative entry from another cwd ------------- */
    {
        log_reset();
        del_file(g_hello_jbc);
        cap = run_jadeer(g_srcdir, "check", ".\\hello.jde", NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "E check relative entry");
        check_eq_str(cap.out, "jadeer: check ok: .\\hello.jde\n", "E check stdout echoes raw entry");
        check_eq_str(cap.err, "", "E check stderr");
        free_cap(&cap);
        log = log_read();
        {
            char want[1300];
            snprintf(want, sizeof(want), "compile arg=%s\n", g_entry);
            check_contains(log, want, "E entry is passed as an absolute normalised path");
            snprintf(want, sizeof(want), "compile cwd=%s\n", g_srcroot);
            check_contains(log, want, "E compiler cwd is the source root even for another caller cwd");
        }
        free(log);
        check_true(!file_exists(g_hello_jbc), "E check publishes no .jbc");

        cap = run_jadeer(g_root, "check", g_entry, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "E check absolute entry");
        {
            char want[1300];
            snprintf(want, sizeof(want), "jadeer: check ok: %s\n", g_entry);
            check_eq_str(cap.out, want, "E check absolute stdout");
        }
        free_cap(&cap);
    }

    /* ---- F: compile failure: diagnostics rendering & no .jbc modified ----- */
    {
        char keep[1024];
        char c5[1024];
        char c6[1024];
        char r4[1024];
        char expected_err[4096];
        char* c5text = NULL;
        char* c6text = NULL;
        size_t c5len = 0;
        size_t c6len = 0;
        snprintf(keep, sizeof(keep), "%s\\keep.jbc", g_outdir);
        snprintf(c5, sizeof(c5), "%s\\c5.json", g_outdir);
        snprintf(c6, sizeof(c6), "%s\\c6.json", g_outdir);
        snprintf(r4, sizeof(r4), "%s\\r4.json", g_outdir);
        set_env("FAKE_JV_COMPILE", "diag_multi");
        write_text(keep, "SENTINEL");
        del_file(c5);
        del_file(c6);
        del_file(r4);
        log_reset();
        temp_count_before = count_temp_jadeer_entries();
        snprintf(expected_err, sizeof(expected_err),
                 "error[emit:EmitError]: print argument type 'float' is not supported\n"
                 "%s: error[sema:ImportCycle]: circular import involving 'a'\n"
                 "%s:2:21: error[lex:UnterminatedString]: unterminated string literal\n"
                 "jadeer: compilation failed: 3 error(s), 0 warning(s)\n",
                 g_err_entry, g_err_entry);

        cap = run_jadeer(g_root, "build", g_err_entry, "-o", keep, "--diagnostics-json", c5, NULL,
                         NULL, NULL);
        check_cap_rc(&cap, 4, "F build compile failure exit 4");
        check_eq_str(cap.out, "", "F compile failure stdout empty");
        check_eq_str(cap.err, expected_err, "F human diagnostics rendering");
        check_not_contains(cap.err, "FAKE-COMPILER", "F compiler logs must not leak into stderr");
        free_cap(&cap);
        {
            size_t n = 0;
            char* held = read_all(keep, &n);
            check_true(held != NULL && n == 8u && memcmp(held, "SENTINEL", 8u) == 0,
                       "F existing .jbc untouched on failure");
            free(held);
        }
        c5text = read_all(c5, &c5len);
        check_true(c5text != NULL, "F --diagnostics-json published on compile failure");
        if (c5text != NULL) {
            check_contains(c5text, "\"ok\":false", "F diagnostics ok=false");
            check_true(c5text[strlen(c5text) - 1] == '\n', "F diagnostics ends with LF");
        }
        check_true(!dir_contains_name(g_outdir, ".jadeer-tmp-"), "F no temp leftovers in out dir");
        check_eq_int(count_temp_jadeer_entries(), temp_count_before, "F no workspace left");

        log_reset();
        cap = run_jadeer(g_root, "check", g_err_entry, "--json", "--diagnostics-json", c6, NULL,
                         NULL, NULL);
        check_cap_rc(&cap, 4, "F check --json compile failure exit 4");
        check_eq_str(cap.err, "", "F check --json stderr empty on failure");
        c6text = read_all(c6, &c6len);
        check_true(c5text != NULL && c6text != NULL && c5len == c6len &&
                       memcmp(c5text, c6text, c5len) == 0,
                   "F check --json stdout bytes == diagnostics file bytes");
        if (c6text != NULL) {
            check_true(cap.out != NULL && strlen(cap.out) == c6len &&
                           memcmp(cap.out, c6text, c6len) == 0,
                       "F check --json stdout is the document");
        }
        free_cap(&cap);
        free(c6text);

        cap = run_jadeer(g_root, "check", g_err_entry, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 4, "F check human compile failure");
        check_eq_str(cap.out, "", "F check human stdout empty");
        check_eq_str(cap.err, expected_err, "F check human stderr");
        free_cap(&cap);

        log_reset();
        cap = run_jadeer(g_root, "run", g_err_entry, "--diagnostics-json", r4, NULL, NULL, NULL,
                         NULL, NULL);
        check_cap_rc(&cap, 4, "F run compile failure exit 4 (not a runtime failure)");
        check_eq_str(cap.out, "", "F run compile failure stdout empty");
        check_eq_str(cap.err, expected_err, "F run compile failure stderr");
        free_cap(&cap);
        {
            char* r4text = read_all(r4, NULL);
            check_true(r4text != NULL && strstr(r4text, "\"ok\":false") != NULL,
                       "F run compile failure publishes ok=false doc");
            free(r4text);
        }
        log = log_read();
        check_not_contains(log, "run arg=", "F run must not start the program after compile failure");
        free(log);
        free(c5text);
        set_env("FAKE_JV_COMPILE", "ok");
    }

    /* ---- G: invalid / missing documents and bad compiler exits ------------ */
    {
        static const char* const modes[] = {"bad_json", "no_json", "contradict", "garbage", "exit7"};
        size_t mi;
        char xjbc[1024];
        char never[1024];
        snprintf(xjbc, sizeof(xjbc), "%s\\x.jbc", g_outdir);
        snprintf(never, sizeof(never), "%s\\never.json", g_outdir);
        for (mi = 0; mi < sizeof(modes) / sizeof(modes[0]); ++mi) {
            del_file(xjbc);
            del_file(never);
            set_env("FAKE_JV_COMPILE", modes[mi]);
            log_reset();
            cap = run_jadeer(g_root, "build", g_entry, "-o", xjbc, "--diagnostics-json", never,
                             NULL, NULL, NULL);
            check_cap_rc(&cap, 3, modes[mi]);
            check_eq_str(cap.out, "", "G invalid doc stdout empty");
            check_contains(cap.err, "jadeer: error: ", "G invalid doc stderr prefix");
            if (strcmp(modes[mi], "exit7") == 0) {
                check_contains(cap.err, "compiler failed (jadeer-vm exit 7)",
                               "G nonzero compiler exit message");
            } else {
                check_contains(cap.err,
                               "compiler did not produce a valid diagnostics document (schemaVersion 1)",
                               "G document validation failure message");
            }
            free_cap(&cap);
            check_true(!file_exists(xjbc), "G invalid doc leaves no .jbc");
            check_true(!file_exists(never), "G exit 3 does not write user diagnostics-json");
        }
        {
            static const char* const img_modes[] = {"empty_image", "no_image"};
            size_t k;
            for (k = 0; k < 2u; ++k) {
                set_env("FAKE_JV_COMPILE", img_modes[k]);
                write_text(xjbc, "OLD");
                del_file(never);
                cap = run_jadeer(g_root, "build", g_entry, "-o", xjbc, "--diagnostics-json", never,
                                 NULL, NULL, NULL);
                check_cap_rc(&cap, 3, img_modes[k]);
                check_contains(cap.err, "compiler reported success but produced no bytecode image",
                               "G missing image message");
                free_cap(&cap);
                {
                    char* held = read_all(xjbc, NULL);
                    check_eq_str(held, "OLD", "G existing .jbc untouched when image missing");
                    free(held);
                }
                check_true(!file_exists(never), "G missing image does not publish diagnostics");
            }
        }
        {
            /* ok=false document although the compiler left an image behind:
             * exit 4 and the previous target stays untouched. */
            set_env("FAKE_JV_COMPILE", "diag_no_image");
            write_text(xjbc, "OLD");
            del_file(never);
            cap = run_jadeer(g_root, "build", g_entry, "-o", xjbc, "--diagnostics-json", never,
                             NULL, NULL, NULL);
            check_cap_rc(&cap, 4, "G diag_no_image");
            free_cap(&cap);
            {
                char* held = read_all(xjbc, NULL);
                check_eq_str(held, "OLD", "G stale image from failed compile is discarded");
                free(held);
            }
            check_true(file_exists(never), "G ok=false doc still published");
        }
        set_env("FAKE_JV_COMPILE", "ok");
    }

    /* ---- H: run: arguments, cwd, exit mapping, diagnostics --------------- */
    {
        size_t before = 0;
        set_env("FAKE_JV_RUN", "0");
        log_reset();
        del_file(g_hello_jbc);
        temp_count_before = count_temp_jadeer_entries();
        cap = run_jadeer(g_root, "run", g_entry, "--", "alpha", "b c", "--sema-root", "--help",
                         "x", NULL);
        /* Note: after '--' every token is a program argument, including --sema-root/--help.
         * Args above: alpha, "b c", --sema-root, --help, x */
        check_cap_rc(&cap, 0, "H run with program args");
        check_eq_str(cap.out,
                     "FAKE-VM-STDOUT\nARG:0:alpha\nARG:1:b c\nARG:2:--sema-root\nARG:3:--help\n"
                     "ARG:4:x\n",
                     "H run stdout is the program output with verbatim args");
        check_eq_str(cap.err, "FAKE-VM-STDERR\n", "H run stderr is passed through");
        free_cap(&cap);
        check_true(!file_exists(g_hello_jbc), "H run publishes no .jbc in the source dir");
        check_eq_int(count_temp_jadeer_entries(), temp_count_before,
                     "H run removes its private workspace");
        log = log_read();
        {
            char want[1300];
            snprintf(want, sizeof(want), "run cwd=%s\n", g_root);
            check_contains(log, want, "H program child cwd is the caller cwd");
            check_contains(log, "run arg=--\nrun arg=alpha\nrun arg=b c\nrun arg=--sema-root\n"
                                "run arg=--help\nrun arg=x\n",
                           "H program args are passed verbatim in order");
            /* 0.5.0 (B1-13): `jadeer run` always passes its step budget to the
             * VM; the default is `unlimited`. */
            snprintf(want, sizeof(want),
                     "run arg=%s\nrun arg=--max-steps\nrun arg=unlimited\nrun arg=", g_fakevm);
            check_contains(log, want, "H run argv starts with vm, --max-steps unlimited, then image");
        }
        {
            const char* marker = "run arg=--max-steps\nrun arg=unlimited\nrun arg=";
            const char* p = strstr(log, marker);
            const char* img = NULL;
            const char* nl;
            char imgpath[1024];
            size_t i;
            if (p != NULL) {
                img = p + strlen(marker);
            }
            nl = img != NULL ? strchr(img, '\n') : NULL;
            if (img != NULL && nl != NULL && (size_t)(nl - img) < sizeof(imgpath)) {
                memcpy(imgpath, img, (size_t)(nl - img));
                imgpath[nl - img] = '\0';
                check_true(strstr(imgpath, "\\jadeer-") != NULL, "H image lives in a private workspace");
                for (i = strlen(imgpath); i > 0; --i) {
                    if (imgpath[i - 1] == '\\') {
                        imgpath[i - 1] = '\0';
                        break;
                    }
                }
                check_true(!dir_exists(imgpath), "H workspace directory removed after run");
            } else {
                check_true(false, "H could not extract run image path from log");
            }
        }
        free(log);

        /* run without program args: no '--' separator is needed */
        log_reset();
        cap = run_jadeer(g_root, "run", g_entry, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "H run without program args");
        check_eq_str(cap.out, "FAKE-VM-STDOUT\n", "H run no-args stdout");
        check_eq_str(cap.err, "FAKE-VM-STDERR\n", "H run no-args stderr");
        free_cap(&cap);
        log = log_read();
        /* The exact separator line is `run arg=--\n`; the new `--max-steps`
         * option lines also start with `run arg=--` and are not a separator. */
        check_not_contains(log, "run arg=--\n", "H no '--' separator when there are no program args");
        free(log);

        /* explicit --max-steps overrides the default and is forwarded verbatim */
        log_reset();
        cap = run_jadeer(g_root, "run", g_entry, "--max-steps", "12345", NULL, NULL, NULL, NULL,
                         NULL);
        check_cap_rc(&cap, 0, "H run explicit --max-steps 12345");
        free_cap(&cap);
        log = log_read();
        check_contains(log, "run arg=--max-steps\nrun arg=12345\nrun arg=",
                       "H explicit finite --max-steps is forwarded to the VM");
        check_not_contains(log, "run arg=--max-steps\nrun arg=unlimited\n",
                           "H explicit finite --max-steps replaces the default");
        free(log);

        log_reset();
        cap = run_jadeer(g_root, "run", g_entry, "--max-steps", "unlimited", NULL, NULL, NULL,
                         NULL, NULL);
        check_cap_rc(&cap, 0, "H run explicit --max-steps unlimited");
        free_cap(&cap);
        log = log_read();
        check_contains(log, "run arg=--max-steps\nrun arg=unlimited\nrun arg=",
                       "H explicit unlimited is forwarded to the VM");
        free(log);

        /* project mode: --sema-root is forwarded to the compiler, program still gets its cwd */
        log_reset();
        cap = run_jadeer(g_root, "run", g_entry, "--sema-root", g_srcdir, "--", "p", "q", NULL);
        check_cap_rc(&cap, 0, "H run project mode");
        check_eq_str(cap.out, "FAKE-VM-STDOUT\nARG:0:p\nARG:1:q\n", "H run project stdout");
        free_cap(&cap);
        log = log_read();
        {
            char want[1300];
            snprintf(want, sizeof(want), "compile arg=--sema-root\ncompile arg=%s\n", g_srcdir);
            check_contains(log, want, "H --sema-root forwarded as an absolute path");
        }
        free(log);

        log_reset();
        cap = run_jadeer(g_root, "check", g_entry, "--sema-root", g_srcdir, "--json", NULL, NULL,
                         NULL, NULL);
        check_cap_rc(&cap, 0, "H check project --json");
        {
            char esc[2048];
            char want[2300];
            json_escape_path(g_srcdir, esc, sizeof(esc));
            snprintf(want, sizeof(want), "\"mode\":\"project\",\"semaRoot\":\"%s\",\"module\":\"hello\"",
                     esc);
            check_contains(cap.out, want, "H project document fields");
        }
        free_cap(&cap);

        /* runtime exit-code mapping */
        {
            static const int vm_codes[] = {1, 2, 3, 4, 5, 9};
            static const int want_codes[] = {1, 3, 5, 5, 5, 5};
            size_t k;
            for (k = 0; k < 6u; ++k) {
                char mode[32];
                char label[64];
                snprintf(mode, sizeof(mode), "exit%d", vm_codes[k]);
                snprintf(label, sizeof(label), "H run vm exit %d -> %d", vm_codes[k], want_codes[k]);
                set_env("FAKE_JV_RUN", mode);
                cap = run_jadeer(g_root, "run", g_entry, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
                check_cap_rc(&cap, want_codes[k], label);
                check_eq_str(cap.out, "FAKE-VM-STDOUT\n", "H vm stdout passthrough");
                check_eq_str(cap.err, "FAKE-VM-STDERR\n", "H vm stderr passthrough");
                free_cap(&cap);
            }
            set_env("FAKE_JV_RUN", "0");
        }

        /* runtime failure with --diagnostics-json: document stays ok=true */
        {
            char r9[1024];
            char* text;
            snprintf(r9, sizeof(r9), "%s\\r9.json", g_outdir);
            del_file(r9);
            set_env("FAKE_JV_RUN", "exit1");
            cap = run_jadeer(g_root, "run", g_entry, "--diagnostics-json", r9, NULL, NULL, NULL,
                             NULL, NULL);
            check_cap_rc(&cap, 1, "H run runtime throw exit 1");
            check_eq_str(cap.err, "FAKE-VM-STDERR\n", "H runtime failure stderr passthrough");
            free_cap(&cap);
            text = read_all(r9, NULL);
            check_true(text != NULL && strstr(text, "\"ok\":true") != NULL,
                       "H runtime failure keeps the ok=true compile diagnostics");
            free(text);
            set_env("FAKE_JV_RUN", "0");
            (void)before;
        }
    }

    /* ---- L: jadeer.json automatic project mode ---------------------------- */
    {
        char pdir[1024];
        char appdir[1024];
        char entry[1024];
        char manifest[1024];
        char want[1400];
        char* mlog;
        snprintf(pdir, sizeof(pdir), "%s\\manifest proj", g_root);
        snprintf(appdir, sizeof(appdir), "%s\\app", pdir);
        snprintf(entry, sizeof(entry), "%s\\main.jde", appdir);
        snprintf(manifest, sizeof(manifest), "%s\\jadeer.json", pdir);
        ensure_dir(appdir);
        write_text(entry, hello_text);

        /* Relative semaRoot in an ancestor manifest enables project mode. */
        write_text(manifest, "{\"semaRoot\":\"app\"}");
        log_reset();
        cap = run_jadeer(g_root, "check", entry, "--json", NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "L auto project check");
        check_contains(cap.out, "\"mode\":\"project\"", "L auto project mode field");
        free_cap(&cap);
        mlog = log_read();
        snprintf(want, sizeof(want), "compile arg=--sema-root\ncompile arg=%s\n", appdir);
        check_contains(mlog, want, "L manifest semaRoot forwarded");
        free(mlog);

        /* run also uses automatic project mode. */
        log_reset();
        cap = run_jadeer(g_root, "run", entry, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "L auto project run");
        check_eq_str(cap.out, "FAKE-VM-STDOUT\n", "L auto project run stdout");
        free_cap(&cap);
        mlog = log_read();
        check_contains(mlog, want, "L manifest semaRoot forwarded for run");
        free(mlog);

        /* Missing semaRoot defaults to the manifest directory; BOM accepted. */
        write_text(manifest, "\xEF\xBB\xBF{}");
        log_reset();
        cap = run_jadeer(g_root, "check", entry, "--json", NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "L manifest default root BOM");
        free_cap(&cap);
        mlog = log_read();
        snprintf(want, sizeof(want), "compile arg=--sema-root\ncompile arg=%s\n", pdir);
        check_contains(mlog, want, "L manifest directory is default semaRoot");
        free(mlog);

        /* The nearest manifest wins over an ancestor manifest. */
        write_text(manifest, "{\"semaRoot\":\"does-not-exist\"}");
        {
            char nested_manifest[1024];
            snprintf(nested_manifest, sizeof(nested_manifest), "%s\\jadeer.json", appdir);
            write_text(nested_manifest, "{\"semaRoot\":\".\"}");
        }
        log_reset();
        cap = run_jadeer(g_root, "check", entry, "--json", NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "L nearest manifest wins");
        free_cap(&cap);
        mlog = log_read();
        snprintf(want, sizeof(want), "compile arg=--sema-root\ncompile arg=%s\n", appdir);
        check_contains(mlog, want, "L nearest manifest root");
        free(mlog);
        {
            char nested_manifest[1024];
            snprintf(nested_manifest, sizeof(nested_manifest), "%s\\jadeer.json", appdir);
            del_file(nested_manifest);
        }

        /* Invalid manifest: exit 3 config error, compiler never spawned. */
        write_text(manifest, "{broken");
        log_reset();
        cap = run_jadeer(g_root, "check", entry, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 3, "L invalid manifest exit 3");
        check_true(cap.out != NULL && cap.out[0] == '\0', "L invalid manifest stdout empty");
        check_contains(cap.err, "invalid jadeer.json", "L invalid manifest error");
        free_cap(&cap);
        mlog = log_read();
        check_not_contains(mlog, "compile arg=", "L invalid manifest never spawns compiler");
        free(mlog);

        /* Wrong type/empty semaRoot are config errors. */
        write_text(manifest, "{\"semaRoot\":42}");
        cap = run_jadeer(g_root, "check", entry, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 3, "L non-string semaRoot exit 3");
        check_contains(cap.err, "semaRoot must be a non-empty string", "L non-string semaRoot error");
        free_cap(&cap);
        write_text(manifest, "{\"semaRoot\":\"\"}");
        cap = run_jadeer(g_root, "check", entry, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 3, "L empty semaRoot exit 3");
        check_contains(cap.err, "semaRoot must be a non-empty string", "L empty semaRoot error");
        free_cap(&cap);

        /* Explicit --sema-root overrides even an invalid manifest. */
        write_text(manifest, "{broken");
        log_reset();
        cap = run_jadeer(g_root, "check", entry, "--sema-root", appdir, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 0, "L explicit sema-root bypasses manifest");
        free_cap(&cap);
        mlog = log_read();
        check_contains(mlog, want, "L explicit sema-root forwarded");
        free(mlog);
        remove_tree(pdir);
    }

    /* ---- I: environment override errors ----------------------------------- */
    {
        char b5[1024];
        snprintf(b5, sizeof(b5), "%s\\b5.json", g_outdir);
        del_file(b5);
        log_reset();
        set_env("JADEER_STAGE1", rp("no-such-stage1.jbc"));
        /* rp() returns a rotating buffer: copy to a stable buffer first */
        {
            char want[1300];
            char bad[1024];
            snprintf(bad, sizeof(bad), "%s", rp("no-such-stage1.jbc"));
            set_env("JADEER_STAGE1", bad);
            cap = run_jadeer(g_root, "check", g_entry, "--diagnostics-json", b5, NULL, NULL, NULL,
                             NULL, NULL);
            check_cap_rc(&cap, 3, "I invalid JADEER_STAGE1");
            check_eq_str(cap.out, "", "I invalid JADEER_STAGE1 stdout");
            snprintf(want, sizeof(want), "JADEER_STAGE1 does not name a readable file: %s", bad);
            check_contains(cap.err, want, "I JADEER_STAGE1 error message");
            free_cap(&cap);
            check_true(!file_exists(b5), "I invalid env does not create diagnostics-json");

            snprintf(bad, sizeof(bad), "%s\\missing-vm.exe", g_root);
            set_env("JADEER_STAGE1", g_stage1);
            set_env("JADEER_VM", bad);
            cap = run_jadeer(g_root, "check", g_entry, "--diagnostics-json", b5, NULL, NULL, NULL,
                             NULL, NULL);
            check_cap_rc(&cap, 3, "I invalid JADEER_VM");
            check_contains(cap.err, "JADEER_VM", "I JADEER_VM error mentions the variable");
            free_cap(&cap);
            check_true(!file_exists(b5), "I invalid JADEER_VM does not create diagnostics-json");

            snprintf(bad, sizeof(bad), "%s\\missing-src", g_root);
            set_env("JADEER_VM", g_fakevm);
            set_env("JADEER_SOURCE_ROOT", bad);
            cap = run_jadeer(g_root, "check", g_entry, "--diagnostics-json", b5, NULL, NULL, NULL,
                             NULL, NULL);
            check_cap_rc(&cap, 3, "I invalid JADEER_SOURCE_ROOT");
            check_contains(cap.err, "JADEER_SOURCE_ROOT", "I JADEER_SOURCE_ROOT error mentions the variable");
            free_cap(&cap);
            check_true(!file_exists(b5), "I invalid JADEER_SOURCE_ROOT does not create diagnostics-json");
            log = log_read();
            check_eq_str(log, "", "I invalid toolchain never starts the compiler");
            free(log);
        }
        env_defaults();

        /* Empty env value = unset → default discovery.  Only meaningful when a
         * default stage1 exists relative to this build's jadeer.exe. */
        {
            char exe_dir[1024];
            char probe[1200];
            bool found_default = false;
            int levels = 0;
            snprintf(exe_dir, sizeof(exe_dir), "%s", g_jadeer);
            {
                char* slash = strrchr(exe_dir, '\\');
                if (slash != NULL) {
                    *slash = '\0';
                }
            }
            for (;;) {
                snprintf(probe, sizeof(probe), "%s\\stage1.jbc", exe_dir);
                if (file_exists(probe)) {
                    found_default = true;
                    break;
                }
                snprintf(probe, sizeof(probe), "%s\\selfhost\\stage1.jbc", exe_dir);
                if (file_exists(probe)) {
                    found_default = true;
                    break;
                }
                snprintf(probe, sizeof(probe), "%s\\../selfhost/stage1.jbc", exe_dir);
                if (file_exists(probe)) {
                    found_default = true;
                    break;
                }
                snprintf(probe, sizeof(probe), "%s\\build\\selfhost\\stage1.jbc", exe_dir);
                if (file_exists(probe)) {
                    found_default = true;
                    break;
                }
                {
                    char* slash = strrchr(exe_dir, '\\');
                    if (slash == NULL) {
                        break;
                    }
                    if (slash == exe_dir + 2 && exe_dir[1] == ':') {
                        /* "C:\" is the root: the ancestor search includes it once more */
                        if (levels > 0) {
                            break;
                        }
                    }
                    *slash = '\0';
                    levels++;
                }
            }
            if (found_default) {
                set_env("JADEER_STAGE1", "");
                log_reset();
                cap = run_jadeer(g_root, "check", g_entry, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
                check_cap_rc(&cap, 0, "I empty JADEER_STAGE1 falls back to default discovery");
                free_cap(&cap);
                log = log_read();
                check_contains(log, "compile arg=", "I empty env still compiles via default stage1");
                free(log);
            } else {
                printf("note: no default stage1.jbc discoverable from %s; empty-env sub-check skipped\n",
                       g_jadeer);
            }
            env_defaults();
        }
    }

    /* ---- J: default discovery from the executable directory/ancestors ----- */
    {
        char fr_jadeer[1024];
        char fr_vm[1024];
        char fr_stage1[1024];
        char fr_deep_jadeer[1024];
        char fr_iso_jadeer[1024];
        char* copy_of_log;
        snprintf(fr_jadeer, sizeof(fr_jadeer), "%s\\fakerepo\\build\\Release\\jadeer.exe", g_root);
        snprintf(fr_vm, sizeof(fr_vm), "%s\\fakerepo\\build\\Release\\jadeer-vm.exe", g_root);
        snprintf(fr_stage1, sizeof(fr_stage1), "%s\\fakerepo\\build\\selfhost\\stage1.jbc", g_root);
        snprintf(fr_deep_jadeer, sizeof(fr_deep_jadeer), "%s\\fakerepo\\tools\\deep\\bin\\jadeer.exe",
                 g_root);
        snprintf(fr_iso_jadeer, sizeof(fr_iso_jadeer), "%s\\isolated\\jadeer.exe", g_root);
        ensure_dir(rp("fakerepo\\build\\Release"));
        ensure_dir(rp("fakerepo\\build\\selfhost"));
        ensure_dir(rp("fakerepo\\compiler\\src\\lexer"));
        ensure_dir(rp("fakerepo\\tools\\deep\\bin"));
        ensure_dir(rp("isolated"));
        check_true(CopyFileA(g_jadeer, fr_jadeer, FALSE) != 0, "J copy jadeer to fakerepo build/Release");
        check_true(CopyFileA(g_fakevm, fr_vm, FALSE) != 0, "J copy fake vm next to it");
        write_text(fr_stage1, "fake stage1 in fakerepo\n");
        write_text(rp("fakerepo\\compiler\\src\\lexer\\unicode_scalars.txt"), "0041\n");
        check_true(CopyFileA(g_jadeer, fr_deep_jadeer, FALSE) != 0, "J copy jadeer to nested tools dir");
        check_true(CopyFileA(g_jadeer, fr_iso_jadeer, FALSE) != 0, "J copy jadeer to isolated dir");

        set_env("JADEER_STAGE1", NULL);
        set_env("JADEER_VM", NULL);
        set_env("JADEER_SOURCE_ROOT", NULL);

        log_reset();
        {
            const char* args[] = {fr_jadeer, "check", g_entry, NULL};
            cap = run_child(g_root, args);
        }
        check_cap_rc(&cap, 0, "J discovery build/Release layout");
        {
            char want[1300];
            snprintf(want, sizeof(want), "jadeer: check ok: %s\n", g_entry);
            check_eq_str(cap.out, want, "J discovery stdout");
        }
        check_eq_str(cap.err, "", "J discovery stderr");
        free_cap(&cap);
        log = log_read();
        {
            char want[1300];
            snprintf(want, sizeof(want), "compile exe=%s\n", fr_vm);
            check_contains(log, want, "J same-dir jadeer-vm rule");
            snprintf(want, sizeof(want), "compile cwd=%s\\fakerepo\n", g_root);
            check_contains(log, want, "J source root found among ancestors");
            snprintf(want, sizeof(want), "compile arg=%s\n", fr_stage1);
            check_contains(log, want, "J stage1 found via ../selfhost rule");
        }
        free(log);

        log_reset();
        {
            const char* args[] = {fr_deep_jadeer, "check", g_entry, NULL};
            cap = run_child(g_root, args);
        }
        check_cap_rc(&cap, 0, "J discovery from nested tools directory");
        free_cap(&cap);
        log = log_read();
        {
            char want[1300];
            snprintf(want, sizeof(want), "compile exe=%s\n", fr_vm);
            check_contains(log, want, "J ancestor build/Release jadeer-vm rule");
            snprintf(want, sizeof(want), "compile cwd=%s\\fakerepo\n", g_root);
            check_contains(log, want, "J ancestor source root");
            snprintf(want, sizeof(want), "compile arg=%s\n", fr_stage1);
            check_contains(log, want, "J ancestor build/selfhost stage1 rule");
        }
        free(log);

        log_reset();
        {
            const char* args[] = {fr_iso_jadeer, "check", g_entry, NULL};
            cap = run_child(g_root, args);
        }
        check_cap_rc(&cap, 3, "J isolated jadeer.exe without toolchain");
        check_eq_str(cap.out, "", "J isolated stdout empty");
        check_contains(cap.err, "jadeer: error: ", "J isolated stderr prefix");
        check_contains(cap.err, "stage1.jbc", "J isolated mentions stage1.jbc");
        check_contains(cap.err, "JADEER_STAGE1", "J isolated mentions JADEER_STAGE1");
        free_cap(&cap);
        copy_of_log = log_read();
        check_eq_str(copy_of_log, "", "J isolated never starts anything");
        free(copy_of_log);
        env_defaults();
    }

    /* ---- J2: no source root anywhere -> compiler cwd = caller cwd (t4) ---- */
    {
        char nosrc_jadeer[1024];
        snprintf(nosrc_jadeer, sizeof(nosrc_jadeer), "%s\\nosrc\\jadeer.exe", g_root);
        ensure_dir(rp("nosrc"));
        check_true(CopyFileA(g_jadeer, nosrc_jadeer, FALSE) != 0,
                   "J2 copy jadeer to an executable directory with no source root ancestor");
        set_env("JADEER_STAGE1", g_stage1);
        set_env("JADEER_VM", g_fakevm);
        set_env("JADEER_SOURCE_ROOT", NULL);

        log_reset();
        {
            const char* args[] = {nosrc_jadeer, "check", g_entry, NULL};
            cap = run_child(g_srcdir, args);
        }
        check_cap_rc(&cap, 0, "J2 compile succeeds without a compiler source root");
        {
            char want[1300];
            snprintf(want, sizeof(want), "jadeer: check ok: %s\n", g_entry);
            check_eq_str(cap.out, want, "J2 check stdout");
        }
        check_eq_str(cap.err, "", "J2 check stderr empty (no source-root error)");
        free_cap(&cap);
        log = log_read();
        {
            char want[1400];
            snprintf(want, sizeof(want), "compile cwd=%s\n", g_srcdir);
            check_contains(log, want,
                           "J2 compiler cwd is the caller cwd when no source root is found");
            snprintf(want, sizeof(want), "compile exe=%s\n", g_fakevm);
            check_contains(log, want, "J2 JADEER_VM override still honoured");
        }
        free(log);

        /* The same executable with an explicit valid JADEER_SOURCE_ROOT still
         * compiles in that root (existing behaviour is preserved). */
        set_env("JADEER_SOURCE_ROOT", g_srcroot);
        log_reset();
        {
            const char* args[] = {nosrc_jadeer, "check", g_entry, NULL};
            cap = run_child(g_srcdir, args);
        }
        check_cap_rc(&cap, 0, "J2 explicit valid JADEER_SOURCE_ROOT still succeeds");
        free_cap(&cap);
        log = log_read();
        {
            char want[1400];
            snprintf(want, sizeof(want), "compile cwd=%s\n", g_srcroot);
            check_contains(log, want, "J2 explicit JADEER_SOURCE_ROOT is still the compiler cwd");
        }
        free(log);
        env_defaults();
    }

    /* ---- K: collisions, preflight and environment errors ----------------- */
    {
        char same[1024];
        char missing_out[1024];
        char no_dir_file[1024];
        size_t n = 0;
        char* held;
        log_reset();

        cap = run_jadeer(g_root, "build", g_entry, "-o", g_entry, NULL, NULL, NULL, NULL, NULL,
                         NULL);
        check_cap_rc(&cap, 2, "K -o == entry is a usage error");
        check_eq_str(cap.out, "", "K -o == entry stdout empty");
        check_contains(cap.err, "jadeer: usage error: ", "K -o == entry stderr");
        free_cap(&cap);
        held = read_all(g_entry, &n);
        check_true(held != NULL && strcmp(held, hello_text) == 0, "K entry file unchanged");
        free(held);

        snprintf(same, sizeof(same), "%s\\same", g_outdir);
        del_file(same);
        cap = run_jadeer(g_root, "build", g_entry, "-o", same, "--diagnostics-json", same, NULL,
                         NULL, NULL);
        check_cap_rc(&cap, 2, "K -o == --diagnostics-json is a usage error");
        free_cap(&cap);
        check_true(!file_exists(same), "K collision creates nothing");

        {
            char cased[1024];
            char upper[1024];
            snprintf(cased, sizeof(cased), "%s\\cased.jbc", g_outdir);
            snprintf(upper, sizeof(upper), "%s\\CASED.JBC", g_outdir);
            del_file(cased);
            del_file(upper);
            cap = run_jadeer(g_root, "build", g_entry, "-o", cased, "--diagnostics-json", upper,
                             NULL, NULL, NULL);
            check_cap_rc(&cap, 2, "K collision is case-insensitive on Windows");
            free_cap(&cap);
            check_true(!file_exists(cased), "K cased collision creates nothing");
        }

        cap = run_jadeer(g_root, "check", g_entry, "--diagnostics-json", g_entry, NULL, NULL, NULL,
                         NULL, NULL);
        check_cap_rc(&cap, 2, "K --diagnostics-json == entry is a usage error");
        free_cap(&cap);

        snprintf(missing_out, sizeof(missing_out), "%s\\no-such-entry.jde", g_srcdir);
        {
            char target[1024];
            snprintf(target, sizeof(target), "%s\\m.jbc", g_outdir);
            del_file(target);
            cap = run_jadeer(g_root, "build", missing_out, "-o", target, NULL, NULL, NULL, NULL,
                             NULL, NULL);
            check_cap_rc(&cap, 3, "K missing entry -> exit 3");
            check_eq_str(cap.out, "", "K missing entry stdout empty");
            check_contains(cap.err, "jadeer: error: entry file not found: ", "K missing entry stderr");
            free_cap(&cap);
            check_true(!file_exists(target), "K missing entry creates no output");
        }

        cap = run_jadeer(g_root, "check", g_srcdir, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        check_cap_rc(&cap, 3, "K entry is a directory -> exit 3");
        check_contains(cap.err, "entry is not a readable file", "K entry is a directory stderr");
        free_cap(&cap);

        {
            char notadir[1024];
            snprintf(notadir, sizeof(notadir), "%s\\not-a-dir", g_root);
            cap = run_jadeer(g_root, "check", g_entry, "--sema-root", notadir, NULL, NULL, NULL,
                             NULL, NULL);
            check_cap_rc(&cap, 3, "K bad --sema-root -> exit 3");
            check_contains(cap.err, "sema root is not a readable directory", "K bad sema-root stderr");
            free_cap(&cap);
        }

        snprintf(no_dir_file, sizeof(no_dir_file), "%s\\no-such-dir\\x.jbc", g_root);
        cap = run_jadeer(g_root, "build", g_entry, "-o", no_dir_file, NULL, NULL, NULL, NULL, NULL,
                         NULL);
        check_cap_rc(&cap, 3, "K missing output parent -> exit 3");
        check_eq_str(cap.out, "", "K missing output parent stdout empty");
        check_contains(cap.err, "jadeer: error: cannot write output: ", "K missing output parent stderr");
        free_cap(&cap);
        check_true(!dir_exists(rp("no-such-dir")), "K output parent is not created");

        {
            char diag_nodir[1024];
            snprintf(diag_nodir, sizeof(diag_nodir), "%s\\no-dir\\d.json", g_root);
            cap = run_jadeer(g_root, "check", g_entry, "--diagnostics-json", diag_nodir, NULL, NULL,
                             NULL, NULL, NULL);
            check_cap_rc(&cap, 3, "K missing diagnostics parent -> exit 3");
            check_eq_str(cap.out, "", "K missing diagnostics parent stdout empty");
            check_contains(cap.err, "jadeer: error: ", "K missing diagnostics parent stderr");
            free_cap(&cap);
            check_true(!dir_exists(rp("no-dir")), "K diagnostics parent is not created");
        }

        log = log_read();
        check_eq_str(log, "", "K usage/preflight errors never start the compiler");
        free(log);
    }

    /* Summary */
    if (g_failures != 0) {
        fprintf(stderr, "test_jadeer_cli_integration: %d of %d checks FAILED\n", g_failures, g_checks);
        fprintf(stderr, "scratch directory kept for inspection: %s\n", g_root);
        return 1;
    }
    printf("test_jadeer_cli_integration: all %d checks passed\n", g_checks);
    remove_tree(g_root);
    return 0;
}

#endif
