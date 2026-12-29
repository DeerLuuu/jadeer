/* Self-tests for the A1 native runner `jadeer-vm`.
 *
 * Contract: docs/JADEER_VM_RUNNER_CONTRACT.md (version 1.0) including the
 * authoritative errata of section 16 (Errata-C1 CLI precedence and
 * Errata-C2 pre-JState output channels).
 *
 * Every fixture is a real .jbc image produced at run time through the public
 * builder/serializer API and saved to a process-unique temporary file.  Every
 * assertion is made on the observable CLI surface: child exit code, child
 * stdout bytes and child stderr bytes.  The images are removed on exit. */
#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS 1
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <process.h>
#include <wchar.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,    \
                    __LINE__, #cond);                                   \
            exit(1);                                                    \
        }                                                               \
    } while (0)

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* ======================================================================== */
/* Temporary files and directories                                           */
/* ======================================================================== */

#define TMP_PATH_CAP 900
#define TMP_FILE_SLOTS 512
#define TMP_DIR_SLOTS 32

static char g_workdir[TMP_PATH_CAP];
static char g_tmp_files[TMP_FILE_SLOTS][TMP_PATH_CAP];
static size_t g_tmp_file_count = 0;
static char g_tmp_dirs[TMP_DIR_SLOTS][TMP_PATH_CAP];
static size_t g_tmp_dir_count = 0;

#if defined(_WIN32)
#define TEST_RMDIR _rmdir
#define TEST_MKDIR_NP(p) _mkdir(p)
#else
#define TEST_RMDIR rmdir
#define TEST_MKDIR_NP(p) mkdir((p), 0700)
#endif

static long test_process_id(void) {
#if defined(_WIN32)
    return (long)_getpid();
#else
    return (long)getpid();
#endif
}

static void cleanup_temp_paths(void) {
    size_t i;
    for (i = 0; i < g_tmp_file_count; ++i) {
        (void)remove(g_tmp_files[i]);
    }
    for (i = g_tmp_dir_count; i > 0; --i) {
        (void)TEST_RMDIR(g_tmp_dirs[i - 1]);
    }
}

static void remember_temp_file(const char* path) {
    CHECK(g_tmp_file_count < TMP_FILE_SLOTS);
    CHECK(strlen(path) < TMP_PATH_CAP);
    strcpy(g_tmp_files[g_tmp_file_count++], path);
}

/* Process-unique relative path in the test's working directory (pid +
 * counter), registered for removal on exit. */
static void temp_file_path(char* out, size_t cap, const char* suffix) {
    static unsigned counter = 0;
    int n = snprintf(out, cap, "jadeer_vm_t_%ld_%u%s", test_process_id(),
                     counter++, suffix);
    CHECK(n > 0 && (size_t)n < cap);
    remember_temp_file(out);
}

/* Process-unique absolute directory (pid + counter), registered for removal. */
static void temp_dir_path(char* out, size_t cap) {
    static unsigned counter = 0;
    int n = snprintf(out, cap, "%s/jadeer_vm_d_%ld_%u", g_workdir,
                     test_process_id(), counter++);
    CHECK(n > 0 && (size_t)n < cap);
    CHECK(TEST_MKDIR_NP(out) == 0);
    CHECK(g_tmp_dir_count < TMP_DIR_SLOTS);
    CHECK(strlen(out) < TMP_PATH_CAP);
    strcpy(g_tmp_dirs[g_tmp_dir_count++], out);
}

static void write_file_raw(const char* path, const char* bytes, size_t len) {
    FILE* f = fopen(path, "wb");
    CHECK(f != NULL);
    if (len > 0) {
        CHECK(fwrite(bytes, 1, len, f) == len);
    }
    CHECK(fclose(f) == 0);
}

/* ======================================================================== */
/* Child-process harness: run the runner and capture stdout/stderr/exit      */
/* ======================================================================== */

typedef struct RunResult {
    int exit_code;
    char* out;
    size_t out_len;
    char* err;
    size_t err_len;
} RunResult;

static void run_result_free(RunResult* r) {
    free(r->out);
    free(r->err);
    r->out = NULL;
    r->err = NULL;
    r->out_len = 0;
    r->err_len = 0;
}

static const char* g_runner = NULL;

#if defined(_WIN32)

static wchar_t* text_to_wide(const char* text, unsigned int codepage) {
    int needed = MultiByteToWideChar(codepage, 0, text, -1, NULL, 0);
    wchar_t* out;
    if (needed <= 0) {
        return NULL;
    }
    out = (wchar_t*)malloc((size_t)needed * sizeof(wchar_t));
    if (out == NULL) {
        return NULL;
    }
    if (MultiByteToWideChar(codepage, 0, text, -1, out, needed) != needed) {
        free(out);
        return NULL;
    }
    return out;
}

typedef struct WideBuffer {
    wchar_t* data;
    size_t len;
    size_t cap;
} WideBuffer;

static void wb_reserve(WideBuffer* b, size_t extra) {
    size_t need = b->len + extra + 1u;
    size_t cap;
    wchar_t* grown;
    if (need <= b->cap) {
        return;
    }
    cap = (b->cap == 0) ? 128u : b->cap;
    while (cap < need) {
        cap *= 2u;
    }
    grown = (wchar_t*)realloc(b->data, cap * sizeof(wchar_t));
    CHECK(grown != NULL);
    b->data = grown;
    b->cap = cap;
}

static void wb_put(WideBuffer* b, wchar_t ch) {
    wb_reserve(b, 1u);
    b->data[b->len++] = ch;
}

static void wb_putn(WideBuffer* b, const wchar_t* s, size_t n) {
    wb_reserve(b, n);
    memcpy(b->data + b->len, s, n * sizeof(wchar_t));
    b->len += n;
}

/* Append one argument using the quoting rules CommandLineToArgvW / the MSVC
 * CRT undo (backslashes before a quote are doubled, trailing backslashes
 * before the closing quote are doubled). */
static void wb_put_arg_wide(WideBuffer* b, const wchar_t* arg) {
    size_t i;
    size_t backslashes;
    size_t k;
    bool need_quotes = (arg[0] == L'\0');

    for (i = 0; arg[i] != L'\0'; ++i) {
        if (arg[i] == L' ' || arg[i] == L'\t' || arg[i] == L'"') {
            need_quotes = true;
        }
    }
    if (!need_quotes) {
        wb_putn(b, arg, i);
        return;
    }
    wb_put(b, L'"');
    i = 0;
    while (arg[i] != L'\0') {
        backslashes = 0;
        while (arg[i] == L'\\') {
            backslashes += 1;
            i += 1;
        }
        if (arg[i] == L'\0') {
            for (k = 0; k < backslashes * 2u; ++k) {
                wb_put(b, L'\\');
            }
            break;
        }
        if (arg[i] == L'"') {
            for (k = 0; k < backslashes * 2u + 1u; ++k) {
                wb_put(b, L'\\');
            }
            wb_put(b, L'"');
            i += 1;
        } else {
            for (k = 0; k < backslashes; ++k) {
                wb_put(b, L'\\');
            }
            wb_put(b, arg[i]);
            i += 1;
        }
    }
    wb_put(b, L'"');
}

static void wb_put_arg_utf8(WideBuffer* b, const char* arg) {
    wchar_t* wide = text_to_wide(arg, CP_UTF8);
    CHECK(wide != NULL);
    wb_put_arg_wide(b, wide);
    free(wide);
}

static char* read_all_from_handle(HANDLE h, size_t* out_len) {
    size_t cap = 255;
    size_t len = 0;
    char* buf = (char*)malloc(cap + 1u);
    CHECK(buf != NULL);
    (void)SetFilePointer(h, 0, NULL, FILE_BEGIN);
    for (;;) {
        DWORD got = 0;
        if (len + 4096u > cap) {
            char* grown;
            while (cap < len + 4096u) {
                cap *= 2u;
            }
            grown = (char*)realloc(buf, cap + 1u);
            CHECK(grown != NULL);
            buf = grown;
        }
        if (!ReadFile(h, buf + len, 4096, &got, NULL) || got == 0) {
            break;
        }
        len += (size_t)got;
    }
    buf[len] = '\0';
    *out_len = len;
    return buf;
}

static RunResult run_cli_v(const char* cwd, const char* const* args,
                           int nargs) {
    static unsigned capture_counter = 0;
    RunResult r;
    WideBuffer cmd;
    wchar_t* runner_wide;
    wchar_t* cwd_wide = NULL;
    wchar_t temp_dir[MAX_PATH + 2];
    wchar_t out_path[1024];
    wchar_t err_path[1024];
    DWORD temp_len;
    SECURITY_ATTRIBUTES sa;
    HANDLE h_out;
    HANDLE h_err;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    BOOL started;
    int i;

    r.exit_code = -1;
    r.out = NULL;
    r.out_len = 0;
    r.err = NULL;
    r.err_len = 0;

    cmd.data = NULL;
    cmd.len = 0;
    cmd.cap = 0;

    runner_wide = text_to_wide(g_runner, CP_ACP);
    CHECK(runner_wide != NULL);
    wb_put_arg_wide(&cmd, runner_wide);
    for (i = 0; i < nargs; ++i) {
        wb_put(&cmd, L' ');
        wb_put_arg_utf8(&cmd, args[i]);
    }
    wb_reserve(&cmd, 1u);
    cmd.data[cmd.len] = L'\0';

    temp_len = GetTempPathW((DWORD)(sizeof(temp_dir) / sizeof(temp_dir[0])),
                            temp_dir);
    CHECK(temp_len > 0 &&
          temp_len < (DWORD)(sizeof(temp_dir) / sizeof(temp_dir[0])));
    {
        int w = swprintf(out_path, 1024u,
                         L"%lsjadeer_vm_cap_%lu_%u_out", temp_dir,
                         (unsigned long)GetCurrentProcessId(),
                         capture_counter++);
        CHECK(w > 0 && w < 1024);
        w = swprintf(err_path, 1024u, L"%lsjadeer_vm_cap_%lu_%u_err",
                     temp_dir, (unsigned long)GetCurrentProcessId(),
                     capture_counter++);
        CHECK(w > 0 && w < 1024);
    }

    sa.nLength = (DWORD)sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    h_out = CreateFileW(out_path, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(h_out != INVALID_HANDLE_VALUE);
    h_err = CreateFileW(err_path, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(h_err != INVALID_HANDLE_VALUE);

    ZeroMemory(&si, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = h_out;
    si.hStdError = h_err;
    ZeroMemory(&pi, sizeof(pi));
    if (cwd != NULL) {
        cwd_wide = text_to_wide(cwd, CP_UTF8);
        CHECK(cwd_wide != NULL);
    }
    started = CreateProcessW(runner_wide, cmd.data, NULL, NULL, TRUE, 0, NULL,
                             cwd_wide, &si, &pi);
    if (!started) {
        fprintf(stderr, "CreateProcessW failed: error %lu\n",
                (unsigned long)GetLastError());
    }
    CHECK(started);

    CHECK(WaitForSingleObject(pi.hProcess, INFINITE) == WAIT_OBJECT_0);
    {
        DWORD code = 0;
        CHECK(GetExitCodeProcess(pi.hProcess, &code) != 0);
        r.exit_code = (int)code;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    r.out = read_all_from_handle(h_out, &r.out_len);
    r.err = read_all_from_handle(h_err, &r.err_len);
    CloseHandle(h_out);
    CloseHandle(h_err);
    (void)DeleteFileW(out_path);
    (void)DeleteFileW(err_path);

    free(cwd_wide);
    free(runner_wide);
    free(cmd.data);
    return r;
}

#else /* POSIX */

static char* read_all_from_fd(int fd, size_t* out_len) {
    size_t cap = 255;
    size_t len = 0;
    char* buf = (char*)malloc(cap + 1u);
    CHECK(buf != NULL);
    (void)lseek(fd, 0, SEEK_SET);
    for (;;) {
        ssize_t got;
        if (len + 4096u > cap) {
            char* grown;
            while (cap < len + 4096u) {
                cap *= 2u;
            }
            grown = (char*)realloc(buf, cap + 1u);
            CHECK(grown != NULL);
            buf = grown;
        }
        got = read(fd, buf + len, 4096u);
        if (got <= 0) {
            break;
        }
        len += (size_t)got;
    }
    buf[len] = '\0';
    *out_len = len;
    return buf;
}

static RunResult run_cli_v(const char* cwd, const char* const* args,
                           int nargs) {
    RunResult r;
    char tmp_out[] = "/tmp/jadeer_vm_out_XXXXXX";
    char tmp_err[] = "/tmp/jadeer_vm_err_XXXXXX";
    int fd_out;
    int fd_err;
    char* av[84];
    pid_t pid;
    int status = 0;
    int i;

    r.exit_code = -1;
    r.out = NULL;
    r.out_len = 0;
    r.err = NULL;
    r.err_len = 0;

    fd_out = mkstemp(tmp_out);
    fd_err = mkstemp(tmp_err);
    CHECK(fd_out >= 0 && fd_err >= 0);
    CHECK(nargs <= 80);
    av[0] = (char*)g_runner;
    for (i = 0; i < nargs; ++i) {
        av[i + 1] = (char*)args[i];
    }
    av[nargs + 1] = NULL;

    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        if (cwd != NULL && chdir(cwd) != 0) {
            _exit(127);
        }
        if (dup2(fd_out, STDOUT_FILENO) < 0) {
            _exit(127);
        }
        if (dup2(fd_err, STDERR_FILENO) < 0) {
            _exit(127);
        }
        close(fd_out);
        close(fd_err);
        execv(g_runner, av);
        _exit(127);
    }
    CHECK(waitpid(pid, &status, 0) == pid);
    if (WIFEXITED(status)) {
        r.exit_code = WEXITSTATUS(status);
    }
    r.out = read_all_from_fd(fd_out, &r.out_len);
    r.err = read_all_from_fd(fd_err, &r.err_len);
    close(fd_out);
    close(fd_err);
    (void)unlink(tmp_out);
    (void)unlink(tmp_err);
    return r;
}

#endif /* _WIN32 */

/* Variadic convenience wrapper: arguments are terminated by a NULL pointer.
 * Child cwd is `cwd` (NULL = inherit the test's working directory). */
static RunResult run_cli(const char* cwd, ...) {
    const char* args[80];
    int n = 0;
    va_list ap;
    RunResult r;

    va_start(ap, cwd);
    while (n < 80) {
        const char* arg = va_arg(ap, const char*);
        if (arg == NULL) {
            break;
        }
        args[n++] = arg;
    }
    va_end(ap);
    CHECK(n < 80);
    r = run_cli_v(cwd, args, n);
    return r;
}

/* ======================================================================== */
/* Expected-output assertions (byte exact)                                  */
/* ======================================================================== */

static void print_escaped(const char* label, const char* bytes, size_t len) {
    size_t i;
    fprintf(stderr, "  %s (%zu bytes): ", label, len);
    for (i = 0; i < len && i < 600; ++i) {
        unsigned char c = (unsigned char)bytes[i];
        if (c == '\n') {
            fputs("\\n", stderr);
        } else if (c == '\r') {
            fputs("\\r", stderr);
        } else if (c == '\t') {
            fputs("\\t", stderr);
        } else if (c >= 0x20u && c < 0x7Fu) {
            fputc((int)c, stderr);
        } else {
            fprintf(stderr, "\\x%02X", (unsigned)c);
        }
    }
    if (len > 600) {
        fputs("...", stderr);
    }
    fputc('\n', stderr);
}

static void expect_exit_code(const RunResult* r, int want) {
    if (r->exit_code != want) {
        fprintf(stderr, "exit code mismatch: got %d want %d\n", r->exit_code,
                want);
        print_escaped("stdout", r->out, r->out_len);
        print_escaped("stderr", r->err, r->err_len);
    }
    CHECK(r->exit_code == want);
}

static void expect_stdout_bytes(const RunResult* r, const char* want,
                                size_t want_len) {
    if (r->out_len != want_len ||
        (want_len > 0 && memcmp(r->out, want, want_len) != 0)) {
        fprintf(stderr, "stdout mismatch: got %zu bytes, want %zu bytes\n",
                r->out_len, want_len);
        print_escaped("got stdout", r->out, r->out_len);
        print_escaped("want stdout", want, want_len);
        CHECK(false);
    }
}

static void expect_stderr_text(const RunResult* r, const char* want) {
    size_t want_len = strlen(want);
    if (r->err_len != want_len ||
        (want_len > 0 && memcmp(r->err, want, want_len) != 0)) {
        fprintf(stderr, "stderr mismatch: got %zu bytes, want %zu bytes\n",
                r->err_len, want_len);
        print_escaped("got stderr", r->err, r->err_len);
        print_escaped("want stderr", want, want_len);
        CHECK(false);
    }
}

/* Success: exit 0, stdout empty, stderr empty.  RN-J S5 narrows A1-P-11:
 * stdout is exactly the bytes the program wrote via stdout.write; every
 * program in this file writes nothing, so stdout stays empty. */
static void expect_ok(const RunResult* r) {
    expect_exit_code(r, 0);
    expect_stdout_bytes(r, "", 0);
    expect_stderr_text(r, "");
}

/* Failure: expected exit code, stdout empty, exact stderr text. */
static void expect_err_exit(const RunResult* r, int code, const char* want) {
    expect_exit_code(r, code);
    expect_stdout_bytes(r, "", 0);
    expect_stderr_text(r, want);
}

static void expect_usage_specific(const RunResult* r, const char* specific) {
    char want[4096];
    int n = snprintf(
        want, sizeof want,
        "jadeer-vm: %s\nTry 'jadeer-vm --help' for more information.\n",
        specific);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_err_exit(r, 2, want);
}

#define USAGE_CASE(specific_text, ...)                               \
    do {                                                             \
        RunResult r_ = run_cli(NULL, __VA_ARGS__, NULL);             \
        expect_usage_specific(&r_, (specific_text));                 \
        run_result_free(&r_);                                        \
    } while (0)

/* ======================================================================== */
/* Fixture builder helpers (public API only)                                */
/* ======================================================================== */

static uint32_t U(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JState* new_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    return s;
}

static JValue mk_str(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue mk_class(JState* s, const char* name) {
    JValue name_value = mk_str(s, name);
    return j_class_new(s, name_value, j_value_null(), NULL, 0);
}

static JValue mk_fn(JState* s, const char* name, size_t arity, size_t locals,
                    const JValue* constants, size_t nconst,
                    const uint32_t* code, size_t code_len) {
    JValue name_value = mk_str(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, name_value, arity, locals, constants, nconst,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static JValue new_module(JState* s, const char* name) {
    return j_vm_module_new(s, mk_str(s, name));
}

/* Home + registration (validates the function). */
static void register_fn(JState* s, JValue mod, JValue fn) {
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
}

static void save_mod_file(JState* s, JValue mod, const char* path) {
    CHECK(j_bc_save_file(s, mod, path, strlen(path)) == JR_OK);
}

static JValue build_simple_module(JState* s, const char* module_name,
                                  const char* fn_name) {
    JValue mod = new_module(s, module_name);
    uint32_t code[2];
    code[0] = U(JO_LOAD_NULL, 0);
    code[1] = U(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, fn_name, 0, 0, NULL, 0, code, 2));
    return mod;
}

/* A throwable with optional message / cause. */
static JValue mk_throwable(JState* s, const char* class_name,
                           const char* message, JValue cause) {
    JValue cls = mk_class(s, class_name);
    JValue msg = (message == NULL) ? j_value_null() : mk_str(s, message);
    return j_throwable_new(s, cls, msg, cause);
}

static uint32_t rd32le(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32le(unsigned char* p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

/* ======================================================================== */
/* A1-P-01: --help                                                           */
/* ======================================================================== */

static const char k_expected_help[] =
    "jadeer-vm <module.jbc> [options] [-- <args>...]\n"
    "\n"
    "Run a Jadeer .jbc bytecode module with the native runtime (jadeer_rt).\n"
    "\n"
    "Options:\n"
    "  --entry <name>               Entry function name (default: main).\n"
    "  --max-steps <n|unlimited>    VM step budget; 0 = default (10000000).\n"
    "  --max-depth <n|unlimited>    VM call depth limit; 0 = default (256).\n"
    "  --max-stack-slots <n|unlimited>\n"
    "                               VM stack slot limit; 0 = default (1048576).\n"
    "  --no-builtins                Run without host builtins; v3 images that\n"
    "                               reference builtins fail to load.\n"
    "  --profile                    Print a one-line VM-PROFILE summary to\n"
    "                               stderr at exit (like JADEER_VM_PROFILE=1).\n"
    "  --help                       Print this help and exit 0.\n"
    "  --version                    Print the version and exit 0.\n"
    "\n"
    "Arguments after -- are registered for the program (visible via the\n"
    "process argument registry); the runner's own options are not visible\n"
    "to the program. Host builtins (fs/stdout/stderr/proc/time/bc/str/num/bytes) are\n"
    "injected by default; --no-builtins injects none.\n"
    "\n"
    "Exit codes:\n"
    "  0 success; 1 uncaught exception; 2 usage error; 3 module load\n"
    "  failure; 4 entry resolution failure; 5 runtime error.\n";

static void expect_help_out(const RunResult* r) {
    expect_exit_code(r, 0);
    expect_stdout_bytes(r, k_expected_help, sizeof(k_expected_help) - 1u);
    expect_stderr_text(r, "");
}

static void test_p01_help(void) {
    RunResult r;

    r = run_cli(NULL, "--help", NULL);
    expect_help_out(&r);
    run_result_free(&r);

    /* m.jbc need not exist: help wins before any file access. */
    r = run_cli(NULL, "jadeer_vm_does_not_exist.jbc", "--help", NULL);
    expect_help_out(&r);
    run_result_free(&r);

    /* Errata C1: the first help wins over later non-duplicate errors. */
    r = run_cli(NULL, "--help", "--bogus", NULL);
    expect_help_out(&r);
    run_result_free(&r);

    r = run_cli(NULL, "--help", "--version", NULL);
    expect_help_out(&r);
    run_result_free(&r);

    r = run_cli(NULL, "--help", "--entry", "a", "--entry", "b", NULL);
    expect_help_out(&r);
    run_result_free(&r);

    /* --help after -- is a program argument, not the runner's option. */
    r = run_cli(NULL, "--help", "--", "--help", NULL);
    expect_help_out(&r);
    run_result_free(&r);

    printf("A1-P-01 help: OK\n");
}

/* ======================================================================== */
/* A1-P-02: --version                                                        */
/* ======================================================================== */

static void expect_version_out(const RunResult* r) {
    expect_exit_code(r, 0);
    expect_stdout_bytes(r, "jadeer-vm 0.3.0\n",
                        sizeof("jadeer-vm 0.3.0\n") - 1u);
    expect_stderr_text(r, "");
}

static void test_p02_version(void) {
    RunResult r;

    r = run_cli(NULL, "--version", NULL);
    expect_version_out(&r);
    run_result_free(&r);

    r = run_cli(NULL, "jadeer_vm_does_not_exist.jbc", "--version", NULL);
    expect_version_out(&r);
    run_result_free(&r);

    r = run_cli(NULL, "--version", "--bogus", NULL);
    expect_version_out(&r);
    run_result_free(&r);

    /* Errata C1 pinned corner: later --help duplicates do not defeat an
     * already-winning --version (only same-name repeats matter). */
    r = run_cli(NULL, "--version", "--help", "--help", NULL);
    expect_version_out(&r);
    run_result_free(&r);

    printf("A1-P-02 version: OK\n");
}

/* ======================================================================== */
/* A1-P-03: default entry `main`                                             */
/* ======================================================================== */

static void test_p03_default_main(void) {
    JState* s = new_state();
    JValue mod = new_module(s, "p03");
    uint32_t code[2];
    JValue fn;
    char path[TMP_PATH_CAP];
    RunResult r;

    code[0] = U(JO_LOAD_NULL, 0);
    code[1] = U(JO_RET, 0);
    fn = mk_fn(s, "main", 0, 0, NULL, 0, code, 2);
    register_fn(s, mod, fn);
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-P-03 default main: OK\n");
}

/* ======================================================================== */
/* A1-P-04: --entry NAME selects a different function                        */
/* ======================================================================== */

static void test_p04_entry_option(void) {
    JState* s = new_state();
    JValue mod = new_module(s, "p04");
    JValue throwable = mk_throwable(s, "MainBoom", "main must not run",
                                    j_value_null());
    JValue k[1];
    uint32_t throw_code[3];
    uint32_t ok_code[2];
    char path[TMP_PATH_CAP];
    RunResult r;

    k[0] = throwable;
    throw_code[0] = U(JO_LOAD_CONST, 0);
    throw_code[1] = U(JO_THROW, 0);
    throw_code[2] = U(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 1, throw_code, 3));

    ok_code[0] = U(JO_LOAD_NULL, 0);
    ok_code[1] = U(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, "other", 0, 0, NULL, 0, ok_code, 2));

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    /* --entry other really selects `other` (which succeeds). */
    r = run_cli(NULL, path, "--entry", "other", NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* The same module's default `main` throws: proves the selection above
     * was not just "main is harmless". */
    r = run_cli(NULL, path, NULL);
    expect_err_exit(&r, 1,
                    "Uncaught MainBoom: main must not run\n  at main:0\n");
    run_result_free(&r);

    /* Windows: argv arrives through the wide channel and is converted to
     * UTF-8, so a non-ASCII --entry value must round-trip byte-exactly.
     * (On POSIX the same UTF-8 byte sequence is passed through as-is.) */
    s = new_state();
    {
        JValue utf8_mod = new_module(s, "p04utf8");
        uint32_t utf8_code[2];
        utf8_code[0] = U(JO_LOAD_NULL, 0);
        utf8_code[1] = U(JO_RET, 0);
        register_fn(s, utf8_mod,
                    mk_fn(s, "caf\xC3\xA9", 0, 0, NULL, 0, utf8_code, 2));
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, utf8_mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "caf\xC3\xA9", NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-P-04 --entry: OK\n");
}

/* ======================================================================== */
/* A1-P-05: the return value is discarded                                    */
/* ======================================================================== */

static void test_p05_return_value_discarded(void) {
    JState* s = new_state();
    JValue mod = new_module(s, "p05");
    JValue k[1];
    uint32_t ret_code[2];
    char path[TMP_PATH_CAP];
    RunResult r;

    /* main returns a non-null BigInt (7): must NOT become the exit code. */
    k[0] = j_bigint_from_i64(s, 7);
    ret_code[0] = U(JO_LOAD_CONST, 0);
    ret_code[1] = U(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 1, ret_code, 2));

    /* Implicit end (ip == code_len) returns JV_NULL. */
    register_fn(s, mod, mk_fn(s, "implicit", 0, 0, NULL, 0, NULL, 0));

    /* JO_RET with an empty operand area returns JV_NULL. */
    {
        uint32_t bare_ret[1];
        bare_ret[0] = U(JO_RET, 0);
        register_fn(s, mod, mk_fn(s, "bare_ret", 0, 0, NULL, 0, bare_ret, 1));
    }

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    r = run_cli(NULL, path, "--entry", "implicit", NULL);
    expect_ok(&r);
    run_result_free(&r);

    r = run_cli(NULL, path, "--entry", "bare_ret", NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-P-05 return value discarded: OK\n");
}

/* ======================================================================== */
/* A1-P-06: `--` separates program arguments                                 */
/* ======================================================================== */

static void test_p06_double_dash(void) {
    JState* s = new_state();
    JValue mod = build_simple_module(s, "p06", "main");
    char path[TMP_PATH_CAP];
    RunResult r;

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    /* Everything after the first -- is a program argument, including tokens
     * that look like runner options and a second --. */
    r = run_cli(NULL, path, "--", "--entry", "x", "--max-steps", "999", "--",
                NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* No -- : empty program arguments. */
    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* --help after -- is not the runner's help. */
    r = run_cli(NULL, path, "--", "--help", NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* Program arguments may precede nothing and use option-looking tokens. */
    r = run_cli(NULL, path, "--", "--version", "--", "-", NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-P-06 -- separation: OK\n");
}

/* ======================================================================== */
/* A1-P-07: limits take effect (step budget under the default)               */
/* ======================================================================== */

/* Sum 1..limit; about 12 instructions per iteration, well under 100000. */
static JValue build_count_loop(JState* s, JValue mod, const char* name,
                               int64_t limit) {
    JValue k[3];
    uint32_t code[18];
    JValue fn;

    k[0] = j_bigint_from_i64(s, 1);
    k[1] = j_bigint_from_i64(s, limit);
    k[2] = j_bigint_from_i64(s, 0);
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_STORE_LOCAL, 0);
    code[2] = U(JO_LOAD_CONST, 2);
    code[3] = U(JO_STORE_LOCAL, 1);
    code[4] = U(JO_LOAD_LOCAL, 1);
    code[5] = U(JO_LOAD_LOCAL, 0);
    code[6] = U(JO_ADD, 0);
    code[7] = U(JO_STORE_LOCAL, 1);
    code[8] = U(JO_LOAD_LOCAL, 0);
    code[9] = U(JO_LOAD_CONST, 0);
    code[10] = U(JO_ADD, 0);
    code[11] = U(JO_STORE_LOCAL, 0);
    code[12] = U(JO_LOAD_LOCAL, 0);
    code[13] = U(JO_LOAD_CONST, 1);
    code[14] = U(JO_CMP_GT, 0);
    code[15] = U(JO_JUMP_IF_FALSE, 4);
    code[16] = U(JO_LOAD_LOCAL, 1);
    code[17] = U(JO_RET, 0);
    fn = mk_fn(s, name, 0, 2, k, 3, code, 18);
    register_fn(s, mod, fn);
    return fn;
}

static void test_p07_limits_effective(void) {
    JState* s = new_state();
    JValue mod = new_module(s, "p07");
    char path[TMP_PATH_CAP];
    RunResult r;

    (void)build_count_loop(s, mod, "main", 1000);
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, path, "--max-steps", "100000", NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* Default budget succeeds too. */
    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* 0 means "runtime default"; option before the module path also works. */
    r = run_cli(NULL, "--max-steps", "0", path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* Boundary values are accepted: UINT64_MAX for steps, 256 for depth,
     * 1048576 for slots (all effective defaults / allowed maxima). */
    r = run_cli(NULL, path, "--max-steps", "18446744073709551615",
                "--max-depth", "256", "--max-stack-slots", "1048576", NULL);
    expect_ok(&r);
    run_result_free(&r);

    r = run_cli(NULL, path, "--max-depth", "0", "--max-stack-slots", "0",
                NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-P-07 limits effective: OK\n");
}

/* ======================================================================== */
/* A1-P-08: duplicate function names resolve to the first registration      */
/* ======================================================================== */

static void test_p08_duplicate_names_first_wins(void) {
    JState* s;
    JValue mod;
    uint32_t ok_code[2];
    char path[TMP_PATH_CAP];
    RunResult r;

    ok_code[0] = U(JO_LOAD_NULL, 0);
    ok_code[1] = U(JO_RET, 0);

    /* (a) two functions named main: the first returns normally, the second
     * throws. Both the default lookup and --entry main must pick the first. */
    s = new_state();
    mod = new_module(s, "p08a");
    register_fn(s, mod, mk_fn(s, "main", 0, 0, NULL, 0, ok_code, 2));
    {
        JValue k[1];
        uint32_t throw_code[3];
        k[0] = mk_throwable(s, "SecondMain", "second registration", j_value_null());
        throw_code[0] = U(JO_LOAD_CONST, 0);
        throw_code[1] = U(JO_THROW, 0);
        throw_code[2] = U(JO_RET, 0);
        register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 1, throw_code, 3));
    }
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);
    r = run_cli(NULL, path, "--entry", "main", NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* (b) main plus two functions named dup (first normal, second throws):
     * --entry dup picks the first. */
    s = new_state();
    mod = new_module(s, "p08b");
    register_fn(s, mod, mk_fn(s, "main", 0, 0, NULL, 0, ok_code, 2));
    register_fn(s, mod, mk_fn(s, "dup", 0, 0, NULL, 0, ok_code, 2));
    {
        JValue k[1];
        uint32_t throw_code[3];
        k[0] = mk_throwable(s, "SecondDup", "second registration", j_value_null());
        throw_code[0] = U(JO_LOAD_CONST, 0);
        throw_code[1] = U(JO_THROW, 0);
        throw_code[2] = U(JO_RET, 0);
        register_fn(s, mod, mk_fn(s, "dup", 0, 0, k, 1, throw_code, 3));
    }
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);
    r = run_cli(NULL, path, "--entry", "dup", NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-P-08 duplicate names: OK\n");
}

/* ======================================================================== */
/* A1-P-09: big module / shared and cyclic constant topology                 */
/* ======================================================================== */

static void test_p09_big_module(void) {
    enum { EXTRA_FUNCTIONS = 2100 };
    JState* s = new_state();
    JValue mod = new_module(s, "p09_big");
    JValue shared;
    JValue k1[1];
    JValue km[2];
    uint32_t code[2];
    JValue main_fn;
    char path[TMP_PATH_CAP];
    RunResult r;
    int i;

    /* Root the module and the shared constant: the build loop allocates
     * ~6300 objects, so the automatic policy collects during it whenever
     * the test runs under an aggressive JADEER_GC_THRESHOLD (GC-C-1). */
    j_root_push(s, &mod);

    shared = mk_str(s, "shared-string");
    j_root_push(s, &shared);
    k1[0] = shared;
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_RET, 0);

    for (i = 0; i < EXTRA_FUNCTIONS; ++i) {
        char name[32];
        int n = snprintf(name, sizeof name, "f%d", i);
        CHECK(n > 0 && (size_t)n < sizeof name);
        register_fn(s, mod, mk_fn(s, name, 0, 0, k1, 1, code, 2));
    }

    /* main shares the string constant and contains a self-reference in its
     * constant pool (a cyclic constant topology). */
    km[0] = shared;
    km[1] = j_value_null();
    main_fn = mk_fn(s, "main", 0, 0, km, 2, code, 2);
    j_vm_function_set_const(s, main_fn, 1, main_fn);
    register_fn(s, mod, main_fn);

    CHECK(j_vm_module_function_count(s, mod) == (size_t)EXTRA_FUNCTIONS + 1u);

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-P-09 big module (%d functions): OK\n", EXTRA_FUNCTIONS + 1);
}

/* ======================================================================== */
/* A1-P-10: uncaught throwable display block                                 */
/* ======================================================================== */

static void test_p10_uncaught_display(void) {
    JState* s;
    char path[TMP_PATH_CAP];
    RunResult r;

    /* Single level with a line table: the `at` line uses last_error's
     * failing unit (THROW at ip 1 -> line 42). */
    s = new_state();
    {
        JValue mod = new_module(s, "p10a");
        JValue k[1];
        uint32_t code[3];
        uint32_t lines[3];
        JValue fn;
        k[0] = mk_throwable(s, "ValueError", "boom", j_value_null());
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_RET, 0);
        lines[0] = 10;
        lines[1] = 42;
        lines[2] = 12;
        fn = mk_fn(s, "thrower", 0, 0, k, 1, code, 3);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, "--entry", "thrower", NULL);
    expect_err_exit(&r, 1, "Uncaught ValueError: boom\n  at thrower:42\n");
    run_result_free(&r);

    /* No line table: the origin line prints as 0. */
    s = new_state();
    {
        JValue mod = new_module(s, "p10b");
        JValue k[1];
        uint32_t code[3];
        k[0] = mk_throwable(s, "PlainError", "no-line", j_value_null());
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_RET, 0);
        register_fn(s, mod, mk_fn(s, "noline", 0, 0, k, 1, code, 3));
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, "--entry", "noline", NULL);
    expect_err_exit(&r, 1,
                    "Uncaught PlainError: no-line\n  at noline:0\n");
    run_result_free(&r);

    /* Three-level cause chain: one `Caused by:` line per level, no `at`
     * lines for cause levels (only the origin gets one). */
    s = new_state();
    {
        JValue mod = new_module(s, "p10c");
        JValue low = mk_throwable(s, "LowError", "inner", j_value_null());
        JValue mid = mk_throwable(s, "MidError", "middle", low);
        JValue top = mk_throwable(s, "TopError", "outer", mid);
        JValue k[1];
        uint32_t code[3];
        uint32_t lines[3];
        JValue fn;
        k[0] = top;
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_RET, 0);
        lines[0] = 7;
        lines[1] = 99;
        lines[2] = 101;
        fn = mk_fn(s, "chain", 0, 0, k, 1, code, 3);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, "--entry", "chain", NULL);
    expect_err_exit(&r, 1,
                    "Uncaught TopError: outer\n  at chain:99\n"
                    "Caused by: MidError: middle\n"
                    "Caused by: LowError: inner\n");
    run_result_free(&r);

    /* Absent message: no ": " section at all. */
    s = new_state();
    {
        JValue mod = new_module(s, "p10d");
        JValue k[1];
        uint32_t code[3];
        uint32_t lines[3];
        JValue fn;
        k[0] = mk_throwable(s, "QuietError", NULL, j_value_null());
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_RET, 0);
        lines[0] = 3;
        lines[1] = 8;
        lines[2] = 9;
        fn = mk_fn(s, "quiet", 0, 0, k, 1, code, 3);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, "--entry", "quiet", NULL);
    expect_err_exit(&r, 1, "Uncaught QuietError\n  at quiet:8\n");
    run_result_free(&r);

    /* A message-less cause in a chain also has no ": " section. */
    s = new_state();
    {
        JValue mod = new_module(s, "p10e");
        JValue bare = mk_throwable(s, "BareCause", NULL, j_value_null());
        JValue k[1];
        uint32_t code[3];
        JValue fn;
        k[0] = mk_throwable(s, "OuterError", NULL, bare);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_RET, 0);
        fn = mk_fn(s, "barechain", 0, 0, k, 1, code, 3);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, "--entry", "barechain", NULL);
    expect_err_exit(&r, 1,
                    "Uncaught OuterError\n  at barechain:0\n"
                    "Caused by: BareCause\n");
    run_result_free(&r);

    printf("A1-P-10 uncaught display: OK\n");
}

/* ======================================================================== */
/* A1-P-11: stdout ownership (cross-cutting; asserted by expect_* helpers)   */
/* ======================================================================== */

static void test_p11_stdout_ownership(void) {
    JState* s;
    char path[TMP_PATH_CAP];
    RunResult r;

    /* Success path: stdout empty. */
    s = new_state();
    {
        JValue mod = build_simple_module(s, "p11", "main");
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* Every error class leaves stdout empty: load, entry, runtime, uncaught.
     * (Each helper below asserts the zero-length stdout.) */
    r = run_cli(NULL, "jadeer_vm_missing_p11.jbc", NULL);
    expect_exit_code(&r, 3);
    expect_stdout_bytes(&r, "", 0);
    run_result_free(&r);

    r = run_cli(NULL, path, "--entry", "nope", NULL);
    expect_exit_code(&r, 4);
    expect_stdout_bytes(&r, "", 0);
    run_result_free(&r);

    {
        JValue k[2];
        uint32_t code[4];
        s = new_state();
        {
            JValue mod = new_module(s, "p11rt");
            k[0] = j_bigint_from_i64(s, 1);
            k[1] = j_value_float(2.5);
            code[0] = U(JO_LOAD_CONST, 0);
            code[1] = U(JO_LOAD_CONST, 1);
            code[2] = U(JO_ADD, 0);
            code[3] = U(JO_RET, 0);
            register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 2, code, 4));
            temp_file_path(path, sizeof path, ".jbc");
            save_mod_file(s, mod, path);
        }
        j_rt_free(s);
    }
    r = run_cli(NULL, path, NULL);
    expect_exit_code(&r, 5);
    expect_stdout_bytes(&r, "", 0);
    run_result_free(&r);

    {
        s = new_state();
        {
            JValue mod = new_module(s, "p11uncaught");
            JValue k[1];
            uint32_t code[3];
            k[0] = mk_throwable(s, "StdoutError", "to stderr only", j_value_null());
            code[0] = U(JO_LOAD_CONST, 0);
            code[1] = U(JO_THROW, 0);
            code[2] = U(JO_RET, 0);
            register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 1, code, 3));
            temp_file_path(path, sizeof path, ".jbc");
            save_mod_file(s, mod, path);
        }
        j_rt_free(s);
    }
    r = run_cli(NULL, path, NULL);
    expect_exit_code(&r, 1);
    expect_stdout_bytes(&r, "", 0);
    run_result_free(&r);

    printf("A1-P-11 stdout ownership: OK\n");
}

/* ======================================================================== */
/* A1-P-12: relative module path resolved against the child CWD              */
/* ======================================================================== */

static void test_p12_relative_path_and_cwd(void) {
    JState* s = new_state();
    JValue mod = build_simple_module(s, "p12", "main");
    char dir[TMP_PATH_CAP];
    char modpath[TMP_PATH_CAP + 40];
    RunResult r;

    temp_dir_path(dir, sizeof dir);
    {
        int n = snprintf(modpath, sizeof modpath, "%s/relative_module.jbc", dir);
        CHECK(n > 0 && (size_t)n < sizeof modpath);
    }
    save_mod_file(s, mod, modpath);
    j_rt_free(s);

    /* The child runs inside `dir` and receives only the relative file name. */
    r = run_cli(dir, "relative_module.jbc", NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* Without changing the CWD the same relative name must fail to load. */
    r = run_cli(NULL, "relative_module.jbc", NULL);
    expect_exit_code(&r, 3);
    run_result_free(&r);

    (void)remove(modpath);
    CHECK(TEST_RMDIR(dir) == 0);

    printf("A1-P-12 relative path + cwd: OK\n");
}

/* ======================================================================== */
/* A1-P-13: exception table catches a self-thrown exception                  */
/* ======================================================================== */

static void test_p13_exception_table_catch(void) {
    JState* s = new_state();
    JValue mod = new_module(s, "p13");
    JValue k[2];
    uint32_t code[7];
    JValue fn;
    JVmExEntry entry;
    char path[TMP_PATH_CAP];
    RunResult r;

    k[0] = mk_throwable(s, "CaughtError", "caught inside main", j_value_null());
    k[1] = j_value_null();
    /* 0..1: throw; 2..3: not reached; 4: handler entry (wildcard). */
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_THROW, 0);
    code[2] = U(JO_LOAD_NULL, 0);
    code[3] = U(JO_RET, 0);
    code[4] = U(JO_POP, 0);
    code[5] = U(JO_LOAD_NULL, 0);
    code[6] = U(JO_RET, 0);
    fn = mk_fn(s, "main", 0, 0, k, 2, code, 7);
    entry.start = 0;
    entry.end = 2;
    entry.handler = 4;
    entry.kind = (uint32_t)JVX_EXCEPT;
    entry.cls_const = 1; /* JV_NULL wildcard */
    j_vm_function_set_ex_table(s, fn, &entry, 1);
    register_fn(s, mod, fn);
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-P-13 exception table catch: OK\n");
}

/* ======================================================================== */
/* A1-P-14: --profile (VM v3 Phase 0 profiling report)                       */
/* ======================================================================== */

static void test_p14_profile_option(void) {
    JState* s = new_state();
    JValue mod = new_module(s, "p14");
    uint32_t code[2];
    JValue fn;
    char path[TMP_PATH_CAP];
    RunResult r;

    code[0] = U(JO_LOAD_NULL, 0);
    code[1] = U(JO_RET, 0);
    fn = mk_fn(s, "main", 0, 0, NULL, 0, code, 2);
    register_fn(s, mod, fn);
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    /* Default: profiling is off, stderr stays empty (unchanged behavior). */
    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* --profile: exit 0, stdout identical (empty), exactly one VM-PROFILE
     * line on stderr with the frozen field order and the two executed units. */
    r = run_cli(NULL, path, "--profile", NULL);
    expect_exit_code(&r, 0);
    expect_stdout_bytes(&r, "", 0);
    CHECK(r.err_len > 0);
    {
        /* The two executed units are LOAD_NULL and RET.  The entry frame's
         * first stack/frame reserves are the only two reallocs. */
        static const char* const want =
            "VM-PROFILE instructions=2 calls_method=0 calls_super=0 "
            "calls_function=0 calls_bound=0 calls_closure=0 calls_native=0 "
            "bound_methods_materialized=0 frames_fast_pushed=0 "
            "frames_slow_pushed=0 frames_popped=0 method_lookups=0 "
            "method_lookup_probes=0 method_lookup_misses=0 intern_hits=0 "
            "arg_shifts=0 variadic_packs=0 stack_reallocs=1 frame_reallocs=1 "
            "exceptions_dispatched=0 task_suspensions=0 frame_bind_mallocs=0 "
            "frame_bind_malloc_bytes=0\n";
        CHECK(r.err_len == strlen(want));
        CHECK(memcmp(r.err, want, r.err_len) == 0);
    }
    run_result_free(&r);

    /* The option also works before the module path. */
    r = run_cli(NULL, "--profile", path, NULL);
    expect_exit_code(&r, 0);
    expect_stdout_bytes(&r, "", 0);
    CHECK(r.err_len > 0 && strncmp(r.err, "VM-PROFILE ", 11) == 0);
    run_result_free(&r);

    printf("A1-P-14 --profile: OK\n");
}

/* ======================================================================== */
/* A1-N-01: usage errors                                                     */
/* ======================================================================== */

static void test_n01_usage_errors(void) {
    RunResult r;
    static const char* const bad_limits[] = {
        "abc", "-1", "0x10", "", "18446744073709551616", "99999999999999999999999",
        " 1", "+1", "1 ", "Unlimited", "unlimitedx", "1.5"};

    /* No module path. */
    r = run_cli(NULL, NULL);
    expect_usage_specific(&r, "no module path given");
    run_result_free(&r);
    USAGE_CASE("no module path given", "--", "x");

    /* Unknown options (including the = form and a lone dash). */
    {
        static const char* const unknown[] = {"--bogus", "--entry=main",
                                              "--entry=", "--max-steps=5",
                                              "--max-depth=5", "-", "-x",
                                              "---", "--HELP", "--Help",
                                              "--bogus-\xC3\xA9", "-\xC3\xA9"};
        size_t i;
        for (i = 0; i < ARRAY_LEN(unknown); ++i) {
            char spec[256];
            int n = snprintf(spec, sizeof spec, "unknown option '%s'",
                             unknown[i]);
            CHECK(n > 0 && (size_t)n < sizeof spec);
            r = run_cli(NULL, unknown[i], NULL);
            expect_usage_specific(&r, spec);
            run_result_free(&r);
        }
    }

    /* Missing option values at the end of the line. */
    USAGE_CASE("option '--entry' requires a value", "--entry");
    USAGE_CASE("option '--entry' requires a value", "m.jbc", "--entry");
    USAGE_CASE("option '--max-steps' requires a value", "m.jbc", "--max-steps");
    USAGE_CASE("option '--max-depth' requires a value", "m.jbc", "--max-depth");
    USAGE_CASE("option '--max-stack-slots' requires a value", "m.jbc",
               "--max-stack-slots");
    USAGE_CASE("option '--entry' requires a value", "--max-steps", "5",
               "--entry");

    /* Duplicate value options. */
    USAGE_CASE("duplicate option '--entry'", "m.jbc", "--entry", "a",
               "--entry", "b");
    USAGE_CASE("duplicate option '--max-steps'", "m.jbc", "--max-steps", "1",
               "--max-steps", "2");
    USAGE_CASE("duplicate option '--max-depth'", "m.jbc", "--max-depth", "1",
               "--max-depth", "2");
    USAGE_CASE("duplicate option '--max-stack-slots'", "m.jbc",
               "--max-stack-slots", "1", "--max-stack-slots", "2");

    /* Duplicate help/version (Errata C1: same-name repeat beats the first
     * help/version). */
    USAGE_CASE("duplicate option '--help'", "--help", "--help");
    USAGE_CASE("duplicate option '--version'", "--version", "--version");
    USAGE_CASE("duplicate option '--help'", "--help", "--bogus", "--help");
    USAGE_CASE("duplicate option '--help'", "m.jbc", "--help", "--max-steps",
               "1", "--help");
    USAGE_CASE("duplicate option '--version'", "--version", "--help",
               "--version");

    /* Extra positional arguments. */
    USAGE_CASE("unexpected argument 'extra'", "m.jbc", "extra");
    USAGE_CASE("unexpected argument 'm2.jbc'", "m.jbc", "m2.jbc");
    USAGE_CASE("unexpected argument 'x'", "m.jbc", "--entry", "a", "x");

    /* Invalid limits values (all forms on --max-steps). */
    {
        size_t i;
        for (i = 0; i < ARRAY_LEN(bad_limits); ++i) {
            char spec[512];
            int n = snprintf(spec, sizeof spec,
                             "invalid value '%s' for option '--max-steps'",
                             bad_limits[i]);
            CHECK(n > 0 && (size_t)n < sizeof spec);
            r = run_cli(NULL, "m.jbc", "--max-steps", bad_limits[i], NULL);
            expect_usage_specific(&r, spec);
            run_result_free(&r);
        }
    }
    USAGE_CASE("invalid value '18446744073709551616' for option '--max-depth'",
               "m.jbc", "--max-depth", "18446744073709551616");
    USAGE_CASE("invalid value 'abc' for option '--max-depth'", "m.jbc",
               "--max-depth", "abc");
    USAGE_CASE("invalid value '18446744073709551616' for option '--max-stack-slots'",
               "m.jbc", "--max-stack-slots", "18446744073709551616");
    USAGE_CASE("invalid value 'abc' for option '--max-stack-slots'", "m.jbc",
               "--max-stack-slots", "abc");
    USAGE_CASE("invalid value 'unlimitedx' for option '--max-depth'", "m.jbc",
               "--max-depth", "unlimitedx");

    /* Errata C1 ordering: an error before the first help/version wins; a
     * non-duplicate error after it is ignored (help cases live in P-01). */
    USAGE_CASE("unknown option '--bogus'", "--bogus", "--help");
    USAGE_CASE("unknown option '--bogus'", "--bogus", "--version");
    USAGE_CASE("invalid value 'abc' for option '--max-steps'", "--max-steps",
               "abc", "--help");
    USAGE_CASE("duplicate option '--entry'", "--entry", "a", "--entry", "b",
               "--help");
    USAGE_CASE("unexpected argument 'extra'", "m.jbc", "extra", "--help");

    printf("A1-N-01 usage errors: OK\n");
}

/* ======================================================================== */
/* A1-N-02: module load failures                                             */
/* ======================================================================== */

static void expect_load_failure(const char* path, const char* reason) {
    RunResult r = run_cli(NULL, path, NULL);
    char want[2048];
    int n = snprintf(want, sizeof want,
                     "jadeer-vm: cannot load module '%s': %s\n", path,
                     reason);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_err_exit(&r, 3, want);
    run_result_free(&r);
}

/* VM v3 contract 4.4: an old-version header gets the dedicated diagnostic. */
static void expect_version_number_failure(const char* path, uint32_t version) {
    RunResult r = run_cli(NULL, path, NULL);
    char want[2048];
    int n = snprintf(want, sizeof want,
                     "jadeer-vm: %s: unsupported .jbc version %lu "
                     "(this runtime reads .jbc v3 only; rebuild the image "
                     "with the v3 compiler)\n",
                     path, (unsigned long)version);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_err_exit(&r, 3, want);
    run_result_free(&r);
}

static void test_n02_load_errors(void) {
    JState* s = new_state();
    JValue mod = new_module(s, "n02");
    JValue k[1];
    uint32_t code[2];
    char padding[240];
    char* bytes = NULL;
    size_t len = 0;
    unsigned char* patched;
    char path[TMP_PATH_CAP];
    char dir[TMP_PATH_CAP];
    RunResult r;

    /* A padding constant keeps the valid image comfortably above 96 bytes so
     * the len-64 / len-32 / mid truncations all leave a >= 32-byte image
     * (the loader classifies a shorter-than-header image as BAD_VERSION). */
    memset(padding, 'p', sizeof padding - 1u);
    padding[sizeof padding - 1u] = '\0';
    k[0] = mk_str(s, padding);
    code[0] = U(JO_LOAD_NULL, 0);
    code[1] = U(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 1, code, 2));

    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    CHECK(bytes != NULL && len > 96);
    patched = (unsigned char*)malloc(len);
    CHECK(patched != NULL);

    /* Missing file. */
    temp_file_path(path, sizeof path, ".jbc");
    expect_load_failure(path, "file not found");

    /* Directory path: an OS-level I/O failure. */
    temp_dir_path(dir, sizeof dir);
    expect_load_failure(dir, "i/o error");

    /* Bad magic, version and flags all map to BAD_VERSION. */
    memcpy(patched, bytes, len);
    patched[7] ^= 0x01u;
    temp_file_path(path, sizeof path, ".jbc");
    write_file_raw(path, (const char*)patched, len);
    expect_load_failure(path, "unsupported .jbc version");

    memcpy(patched, bytes, len);
    wr32le(patched + 8, 2u); /* VM v3: old version 2 is rejected */
    write_file_raw(path, (const char*)patched, len);
    expect_version_number_failure(path, 2u);

    memcpy(patched, bytes, len);
    wr32le(patched + 12, rd32le(patched + 12) | 2u);
    write_file_raw(path, (const char*)patched, len);
    expect_load_failure(path, "unsupported .jbc version");

    memcpy(patched, bytes, len);
    patched[0] = (unsigned char)'X'; /* bad magic, first byte */
    write_file_raw(path, (const char*)patched, len);
    expect_load_failure(path, "unsupported .jbc version");

    /* Corrupt checksum. */
    memcpy(patched, bytes, len);
    patched[len - 3] ^= 0x80u;
    write_file_raw(path, (const char*)patched, len);
    expect_load_failure(path, "invalid bytecode image");

    /* Truncations: 32 bytes, 64 bytes and the middle of the image. */
    write_file_raw(path, bytes, len - 32u);
    expect_load_failure(path, "invalid bytecode image");
    write_file_raw(path, bytes, len - 64u);
    expect_load_failure(path, "invalid bytecode image");
    write_file_raw(path, bytes, len / 2u);
    expect_load_failure(path, "invalid bytecode image");

    /* Zero-byte file (A1-N-07 no-crash regression): shorter than the 32-byte
     * header, so the frozen loader reports BAD_VERSION (L0). */
    write_file_raw(path, "", 0);
    expect_load_failure(path, "unsupported .jbc version");

    /* Empty module path argument -> BAD_ARG -> "invalid path". */
    r = run_cli(NULL, "", NULL);
    expect_err_exit(&r, 3,
                    "jadeer-vm: cannot load module '': invalid path\n");
    run_result_free(&r);

    /* A path over J_PLATFORM_MAX_TEXT_BYTES is rejected as BAD_ARG. */
    {
        char long_path[4300];
        memset(long_path, 'a', sizeof long_path - 5u);
        memcpy(long_path + sizeof long_path - 5u, ".jbc", 5u);
        r = run_cli(NULL, long_path, NULL);
        {
            char want[6000];
            int n = snprintf(want, sizeof want,
                             "jadeer-vm: cannot load module '%s': invalid path\n",
                             long_path);
            CHECK(n > 0 && (size_t)n < sizeof want);
            expect_err_exit(&r, 3, want);
        }
        run_result_free(&r);
    }

    free(patched);
    j_bc_free(bytes);
    j_rt_free(s);

    printf("A1-N-02 load errors: OK\n");
}

/* ======================================================================== */
/* A1-N-03: entry resolution failures                                        */
/* ======================================================================== */

static void test_n03_entry_errors(void) {
    JState* s;
    char path[TMP_PATH_CAP];
    char want[2048];
    RunResult r;
    int n;

    /* No function named main, and --entry pointing at a missing name. */
    s = new_state();
    {
        JValue mod = build_simple_module(s, "n03a", "other");
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    n = snprintf(want, sizeof want,
                 "jadeer-vm: no function named 'main' in '%s'\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    r = run_cli(NULL, path, NULL);
    expect_err_exit(&r, 4, want);
    run_result_free(&r);

    n = snprintf(want, sizeof want,
                 "jadeer-vm: no function named 'nope' in '%s'\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    r = run_cli(NULL, path, "--entry", "nope", NULL);
    expect_err_exit(&r, 4, want);
    run_result_free(&r);

    /* The name that does exist is a sanity control. */
    r = run_cli(NULL, path, "--entry", "other", NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* Empty --entry name is accepted as a value but never resolves. */
    n = snprintf(want, sizeof want,
                 "jadeer-vm: no function named '' in '%s'\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    r = run_cli(NULL, path, "--entry", "", NULL);
    expect_err_exit(&r, 4, want);
    run_result_free(&r);

    /* Arity != 0: main with arity 2, plus a named arity-2 and a variadic
     * arity-1 function (variadic is not exempt from the 0-arity rule). */
    s = new_state();
    {
        JValue mod = new_module(s, "n03b");
        uint32_t code[2];
        JValue f2;
        JValue fv;
        code[0] = U(JO_LOAD_NULL, 0);
        code[1] = U(JO_RET, 0);
        f2 = mk_fn(s, "main", 2, 2, NULL, 0, code, 2);
        register_fn(s, mod, f2);
        f2 = mk_fn(s, "named_two", 2, 2, NULL, 0, code, 2);
        register_fn(s, mod, f2);
        fv = mk_fn(s, "var_one", 1, 1, NULL, 0, code, 2);
        j_vm_function_set_variadic(s, fv);
        register_fn(s, mod, fv);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_err_exit(&r, 4,
                    "jadeer-vm: entry function 'main' has arity 2; the runner requires arity 0\n");
    run_result_free(&r);

    r = run_cli(NULL, path, "--entry", "named_two", NULL);
    expect_err_exit(&r, 4,
                    "jadeer-vm: entry function 'named_two' has arity 2; the runner requires arity 0\n");
    run_result_free(&r);

    r = run_cli(NULL, path, "--entry", "var_one", NULL);
    expect_err_exit(&r, 4,
                    "jadeer-vm: entry function 'var_one' has arity 1; the runner requires arity 0\n");
    run_result_free(&r);

    printf("A1-N-03 entry errors: OK\n");
}

/* ======================================================================== */
/* A1-N-04: VM runtime errors (exit 5 + code-name + fn:line)                 */
/* ======================================================================== */

static void test_n04_runtime_errors(void) {
    JState* s;
    char path[TMP_PATH_CAP];
    RunResult r;

    /* (a) ADD BigInt x Float -> bad-tag at ip 2, line 12. */
    s = new_state();
    {
        JValue mod = new_module(s, "n04a");
        JValue k[2];
        uint32_t code[4];
        uint32_t lines[4];
        JValue fn;
        k[0] = j_bigint_from_i64(s, 1);
        k[1] = j_value_float(1.5);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_ADD, 0);
        code[3] = U(JO_RET, 0);
        lines[0] = 10;
        lines[1] = 11;
        lines[2] = 12;
        lines[3] = 13;
        fn = mk_fn(s, "badtype", 0, 0, k, 2, code, 4);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "badtype", NULL);
    expect_err_exit(&r, 5, "jadeer-vm: runtime error bad-tag at badtype:12\n");
    run_result_free(&r);

    /* (b) CALL argc != arity -> arity at the CALL unit (ip 1, line 21). */
    s = new_state();
    {
        JValue mod = new_module(s, "n04b");
        JValue k[1];
        uint32_t callee_code[2];
        uint32_t code[3];
        uint32_t lines[3];
        JValue callee;
        JValue fn;
        callee_code[0] = U(JO_LOAD_NULL, 0);
        callee_code[1] = U(JO_RET, 0);
        callee = mk_fn(s, "one", 1, 1, NULL, 0, callee_code, 2);
        register_fn(s, mod, callee);
        k[0] = callee;
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_RET, 0);
        lines[0] = 20;
        lines[1] = 21;
        lines[2] = 22;
        fn = mk_fn(s, "caller", 0, 0, k, 1, code, 3);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "caller", NULL);
    expect_err_exit(&r, 5, "jadeer-vm: runtime error arity at caller:21\n");
    run_result_free(&r);

    /* (c) Infinite recursion hits the default depth limit (256):
     * vm-stack-overflow at rec's CALL unit (ip 1, line 31). */
    s = new_state();
    {
        JValue mod = new_module(s, "n04c");
        JValue k[1];
        uint32_t code[3];
        uint32_t lines[3];
        JValue rec;
        k[0] = j_value_null();
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_RET, 0);
        lines[0] = 30;
        lines[1] = 31;
        lines[2] = 32;
        rec = mk_fn(s, "rec", 0, 0, k, 1, code, 3);
        j_vm_function_set_const(s, rec, 0, rec);
        j_vm_function_set_line_table(s, rec, lines);
        register_fn(s, mod, rec);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "rec", NULL);
    expect_err_exit(&r, 5,
                    "jadeer-vm: runtime error vm-stack-overflow at rec:31\n");
    run_result_free(&r);

    /* (d) JUMP-to-self loop with the default budget -> step-limit at the
     * JUMP unit (ip 0, line 500). */
    s = new_state();
    {
        JValue mod = new_module(s, "n04d");
        uint32_t code[1];
        uint32_t lines[1];
        JValue fn;
        code[0] = U(JO_JUMP, 0);
        lines[0] = 500;
        fn = mk_fn(s, "loop", 0, 0, NULL, 0, code, 1);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "loop", NULL);
    expect_err_exit(&r, 5, "jadeer-vm: runtime error step-limit at loop:500\n");
    run_result_free(&r);

    /* (e) async v1 migration: the runner now always enters through
     * j_async_run_main, so the entry runs as a task.  AWAIT of a non-task
     * value (JV_NULL here) is therefore bad-tag at ip 1, not the old direct
     * j_vm_run bad-state (contract section 9.2 item 4 mechanical update). */
    s = new_state();
    {
        JValue mod = new_module(s, "n04e");
        uint32_t code[3];
        uint32_t lines[3];
        JValue fn;
        code[0] = U(JO_LOAD_NULL, 0);
        code[1] = U(JO_AWAIT, 0);
        code[2] = U(JO_RET, 0);
        lines[0] = 40;
        lines[1] = 41;
        lines[2] = 42;
        fn = mk_fn(s, "awaiter", 0, 0, NULL, 0, code, 3);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "awaiter", NULL);
    expect_err_exit(&r, 5,
                    "jadeer-vm: runtime error bad-tag at awaiter:41\n");
    run_result_free(&r);

    /* (f) NaN dict key -> unhashable at DICT_PUT (ip 3, line 53). */
    s = new_state();
    {
        JValue mod = new_module(s, "n04f");
        JValue k[3];
        uint32_t code[6];
        uint32_t lines[6];
        JValue fn;
        k[0] = j_dict_new(s);
        k[1] = j_value_float((double)NAN);
        k[2] = j_bigint_from_i64(s, 1);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_LOAD_CONST, 2);
        code[3] = U(JO_DICT_PUT, 0);
        code[4] = U(JO_LOAD_NULL, 0);
        code[5] = U(JO_RET, 0);
        lines[0] = 50;
        lines[1] = 51;
        lines[2] = 52;
        lines[3] = 53;
        lines[4] = 54;
        lines[5] = 55;
        fn = mk_fn(s, "dicter", 0, 0, k, 3, code, 6);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "dicter", NULL);
    expect_err_exit(&r, 5,
                    "jadeer-vm: runtime error unhashable at dicter:53\n");
    run_result_free(&r);

    /* (g) --max-steps 5 overrides the default budget: a 12-instruction
     * straight-line program fails at ip 5 (line 65) instead of succeeding. */
    s = new_state();
    {
        JValue mod = new_module(s, "n04g");
        uint32_t code[12];
        uint32_t lines[12];
        JValue fn;
        int i;
        for (i = 0; i < 10; ++i) {
            code[i] = U(JO_NOP, 0);
        }
        code[10] = U(JO_LOAD_NULL, 0);
        code[11] = U(JO_RET, 0);
        for (i = 0; i < 12; ++i) {
            lines[i] = 60u + (uint32_t)i;
        }
        fn = mk_fn(s, "budget", 0, 0, NULL, 0, code, 12);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "budget", "--max-steps", "5", NULL);
    expect_err_exit(&r, 5,
                    "jadeer-vm: runtime error step-limit at budget:65\n");
    run_result_free(&r);
    /* The same module succeeds under the default budget. */
    r = run_cli(NULL, path, "--entry", "budget", NULL);
    expect_ok(&r);
    run_result_free(&r);
    /* Explicit unlimited also succeeds. */
    r = run_cli(NULL, path, "--entry", "budget", "--max-steps", "unlimited",
                NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* (h) --max-stack-slots 1: the entry frame fits one slot, pushing one
     * operand exceeds the slot limit -> vm-stack-overflow at ip 0. */
    s = new_state();
    {
        JValue mod = new_module(s, "n04h");
        uint32_t code[2];
        uint32_t lines[2];
        JValue fn;
        code[0] = U(JO_LOAD_NULL, 0);
        code[1] = U(JO_RET, 0);
        lines[0] = 90;
        lines[1] = 91;
        fn = mk_fn(s, "slots", 0, 0, NULL, 0, code, 2);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "slots", "--max-stack-slots", "1",
                NULL);
    expect_err_exit(&r, 5,
                    "jadeer-vm: runtime error vm-stack-overflow at slots:90\n");
    run_result_free(&r);
    r = run_cli(NULL, path, "--entry", "slots", "--max-stack-slots", "0",
                NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* (i) Extra code-name table coverage: DIV_ZERO and BAD_VALUE. */
    s = new_state();
    {
        JValue mod = new_module(s, "n04i");
        JValue k[2];
        uint32_t code[4];
        uint32_t lines[4];
        JValue fn;
        k[0] = j_bigint_from_i64(s, 1);
        k[1] = j_bigint_from_i64(s, 0);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_DIV, 0);
        code[3] = U(JO_RET, 0);
        lines[0] = 80;
        lines[1] = 81;
        lines[2] = 82;
        lines[3] = 83;
        fn = mk_fn(s, "divzero", 0, 0, k, 2, code, 4);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "divzero", NULL);
    expect_err_exit(&r, 5,
                    "jadeer-vm: runtime error div-zero at divzero:82\n");
    run_result_free(&r);

    s = new_state();
    {
        JValue mod = new_module(s, "n04j");
        JValue k[2];
        uint32_t code[4];
        uint32_t lines[4];
        JValue fn;
        k[0] = j_bigint_from_i64(s, 1);
        k[1] = j_bigint_from_i64(s, -1);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_SHL, 0);
        code[3] = U(JO_RET, 0);
        lines[0] = 70;
        lines[1] = 71;
        lines[2] = 72;
        lines[3] = 73;
        fn = mk_fn(s, "badshift", 0, 0, k, 2, code, 4);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);
    r = run_cli(NULL, path, "--entry", "badshift", NULL);
    expect_err_exit(&r, 5,
                    "jadeer-vm: runtime error bad-value at badshift:72\n");
    run_result_free(&r);

    printf("A1-N-04 runtime errors: OK\n");
}

/* ======================================================================== */
/* A1-N-05: exit 1 (uncaught) vs exit 5 (VM error) vs exit 0 (caught)        */
/* ======================================================================== */

static void test_n05_exit_classification(void) {
    JState* s = new_state();
    JValue mod = new_module(s, "n05");
    JValue k_throw[1];
    JValue k_type[2];
    JValue k_caught[2];
    uint32_t throw_code[3];
    uint32_t type_code[4];
    uint32_t caught_code[7];
    JValue caught_fn;
    JVmExEntry entry;
    char path[TMP_PATH_CAP];
    RunResult r;

    /* Same module, same state: three functions with the three outcomes. */
    k_throw[0] = mk_throwable(s, "Boom", "uncaught", j_value_null());
    throw_code[0] = U(JO_LOAD_CONST, 0);
    throw_code[1] = U(JO_THROW, 0);
    throw_code[2] = U(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, "main", 0, 0, k_throw, 1, throw_code, 3));

    k_type[0] = j_bigint_from_i64(s, 1);
    k_type[1] = j_value_float(2.5);
    type_code[0] = U(JO_LOAD_CONST, 0);
    type_code[1] = U(JO_LOAD_CONST, 1);
    type_code[2] = U(JO_ADD, 0);
    type_code[3] = U(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, "typeerr", 0, 0, k_type, 2, type_code, 4));

    k_caught[0] = mk_throwable(s, "Caught", "inside", j_value_null());
    k_caught[1] = j_value_null();
    caught_code[0] = U(JO_LOAD_CONST, 0);
    caught_code[1] = U(JO_THROW, 0);
    caught_code[2] = U(JO_LOAD_NULL, 0);
    caught_code[3] = U(JO_RET, 0);
    caught_code[4] = U(JO_POP, 0);
    caught_code[5] = U(JO_LOAD_NULL, 0);
    caught_code[6] = U(JO_RET, 0);
    caught_fn = mk_fn(s, "caught", 0, 0, k_caught, 2, caught_code, 7);
    entry.start = 0;
    entry.end = 2;
    entry.handler = 4;
    entry.kind = (uint32_t)JVX_EXCEPT;
    entry.cls_const = 1;
    j_vm_function_set_ex_table(s, caught_fn, &entry, 1);
    register_fn(s, mod, caught_fn);

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_err_exit(&r, 1, "Uncaught Boom: uncaught\n  at main:0\n");
    run_result_free(&r);

    r = run_cli(NULL, path, "--entry", "typeerr", NULL);
    expect_err_exit(&r, 5,
                    "jadeer-vm: runtime error bad-tag at typeerr:0\n");
    run_result_free(&r);

    r = run_cli(NULL, path, "--entry", "caught", NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-N-05 exit classification: OK\n");
}

/* ======================================================================== */
/* A1-N-06: invalid UTF-8 program argument (POSIX byte argv only)            */
/* ======================================================================== */

#if !defined(_WIN32)
static void test_n06_bad_program_argument(void) {
    JState* s = new_state();
    JValue mod = build_simple_module(s, "n06", "main");
    char path[TMP_PATH_CAP];
    char bad[4];
    char bad3[5];
    RunResult r;

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    bad[0] = 'a';
    bad[1] = (char)0xFF;
    bad[2] = 'b';
    bad[3] = '\0';

    /* First argument valid, second invalid -> ordinal 2. */
    r = run_cli(NULL, path, "--", "ok", bad, NULL);
    expect_usage_specific(&r, "program argument 2 is not valid UTF-8");
    run_result_free(&r);

    /* Third argument invalid -> ordinal 3. */
    bad3[0] = (char)0xC0;
    bad3[1] = (char)0xAF; /* overlong encoding is invalid UTF-8 */
    bad3[2] = 'x';
    bad3[3] = '\0';
    r = run_cli(NULL, path, "--", "ok", "fine", bad3, NULL);
    expect_usage_specific(&r, "program argument 3 is not valid UTF-8");
    run_result_free(&r);

    printf("A1-N-06 bad program argument UTF-8: OK\n");
}
#endif

/* ======================================================================== */
/* A1-N-07: no crashes -- every bad image and bad usage is classified        */
/* ======================================================================== */

static void test_n07_no_crash_regression(void) {
    /* All precise assertions already live in N-01/N-02; this group repeats
     * a representative sweep and checks only that the exit code is one of
     * the documented values (never a crash code). */
    JState* s = new_state();
    JValue mod = build_simple_module(s, "n07", "main");
    char* bytes = NULL;
    size_t len = 0;
    unsigned char* patched;
    char path[TMP_PATH_CAP];
    RunResult r;
    int i;

    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    patched = (unsigned char*)malloc(len);
    CHECK(patched != NULL);
    temp_file_path(path, sizeof path, ".jbc");

    /* Bad images. */
    for (i = 0; i < 5; ++i) {
        memcpy(patched, bytes, len);
        if (i == 0) {
            patched[7] ^= 1u;
        } else if (i == 1) {
            patched[len - 1] ^= 0x40u;
        } else if (i == 2) {
            wr32le(patched + 8, 9u);
        } else if (i == 3) {
            wr32le(patched + 12, 0xFFFFFFFFu);
        }
        if (i == 0 || i == 1 || i == 2 || i == 3) {
            write_file_raw(path, (const char*)patched, len);
            r = run_cli(NULL, path, NULL);
        } else {
            write_file_raw(path, (const char*)patched, len / 3u);
            r = run_cli(NULL, path, NULL);
        }
        expect_exit_code(&r, 3);
        expect_stdout_bytes(&r, "", 0);
        run_result_free(&r);
    }

    /* Zero-byte image. */
    write_file_raw(path, "", 0);
    r = run_cli(NULL, path, NULL);
    expect_exit_code(&r, 3);
    run_result_free(&r);

    /* Bad usage forms never crash and always exit 2. */
    {
        static const char* const bad_usage[][4] = {
            {"--bogus", NULL, NULL, NULL},
            {"-", NULL, NULL, NULL},
            {"--entry", NULL, NULL, NULL},
            {"m.jbc", "--max-steps", "nope", NULL},
            {"m.jbc", "extra", NULL, NULL},
            {"--help", "--help", NULL, NULL},
            {"--", "x", NULL, NULL},
            {"--entry=main", NULL, NULL, NULL}};
        size_t j;
        for (j = 0; j < ARRAY_LEN(bad_usage); ++j) {
            r = run_cli(NULL, bad_usage[j][0], bad_usage[j][1],
                        bad_usage[j][2], bad_usage[j][3]);
            expect_exit_code(&r, 2);
            expect_stdout_bytes(&r, "", 0);
            run_result_free(&r);
        }
    }

    free(patched);
    j_bc_free(bytes);
    j_rt_free(s);

    printf("A1-N-07 no-crash regression: OK\n");
}

/* ======================================================================== */
/* A1-N-08: invalid UTF-8 --entry value (POSIX byte argv only)               */
/* ======================================================================== */

#if !defined(_WIN32)
static void test_n08_bad_entry_value(void) {
    JState* s = new_state();
    JValue mod = build_simple_module(s, "n08", "main");
    char path[TMP_PATH_CAP];
    char bad[3];
    RunResult r;

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    bad[0] = (char)0xFE;
    bad[1] = 'm';
    bad[2] = '\0';

    r = run_cli(NULL, path, "--entry", bad, NULL);
    expect_usage_specific(&r, "invalid value for option '--entry'");
    run_result_free(&r);

    /* The lookup happens after a successful load: with a nonexistent
     * module the load error (exit 3) must win over the bad --entry value. */
    r = run_cli(NULL, "jadeer_vm_missing_n08.jbc", "--entry", bad, NULL);
    expect_exit_code(&r, 3);
    run_result_free(&r);

    printf("A1-N-08 bad --entry value UTF-8: OK\n");
}
#endif

/* ======================================================================== */
/* A1-GC-01: cyclic/shared constant topology runs and frees cleanly          */
/* ======================================================================== */

static void test_gc01_cycles_and_shared_topology(void) {
    JState* s;
    char path[TMP_PATH_CAP];
    RunResult r;

    s = new_state();
    {
        JValue mod = new_module(s, "gc01");
        JValue shared = mk_str(s, "shared-text");
        JValue cls = mk_class(s, "SharedClass");
        JValue arr = j_array_new(s);
        JValue tup;
        JValue k[5];
        uint32_t code[2];
        JValue main_fn;

        /* Legal mutable cycle: tuple -> array -> tuple (same recipe as the
         * RN-I-B test suite's legal cycle). */
        tup = j_tuple_new(s, &arr, 1);
        j_array_push(s, arr, tup);

        k[0] = shared;
        k[1] = cls;
        k[2] = arr;
        k[3] = tup;
        k[4] = j_value_null(); /* replaced by the self-reference below */
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_RET, 0);
        main_fn = mk_fn(s, "main", 0, 0, k, 5, code, 2);
        j_vm_function_set_const(s, main_fn, 4, main_fn);
        register_fn(s, mod, main_fn);

        /* A second function shares the same class handle. */
        {
            JValue k2[1];
            k2[0] = cls;
            register_fn(s, mod, mk_fn(s, "other", 0, 0, k2, 1, code, 2));
        }

        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* The unified exit path also frees cleanly when the run is an uncaught
     * exception: same cyclic graph thrown from a second image. */
    s = new_state();
    {
        JValue mod = new_module(s, "gc01throw");
        JValue cls = mk_class(s, "CycleError");
        JValue arr = j_array_new(s);
        JValue tup;
        JValue throwable;
        JValue k[3];
        uint32_t code[3];
        JValue main_fn;

        tup = j_tuple_new(s, &arr, 1);
        j_array_push(s, arr, tup);
        throwable = j_throwable_new(s, cls, mk_str(s, "cyclic graph"), j_value_null());
        k[0] = throwable;
        k[1] = arr;
        k[2] = tup;
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_RET, 0);
        main_fn = mk_fn(s, "main", 0, 0, k, 3, code, 3);
        register_fn(s, mod, main_fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_err_exit(&r, 1, "Uncaught CycleError: cyclic graph\n  at main:0\n");
    run_result_free(&r);

    printf("A1-GC-01 cyclic/shared topology: OK\n");
}

/* ======================================================================== */
/* A1-GC-02: unlimited limits -- ten-million-step loop and deep recursion    */
/* ======================================================================== */

static void test_gc02_unlimited_limits(void) {
    JState* s;
    char path[TMP_PATH_CAP];
    RunResult r;

    /* (a) Loop exceeding the default 10,000,000-step budget:
     * 2 init + 8 * (limit - 1) + 2 steps with limit = 1,300,000. */
    s = new_state();
    {
        JValue mod = new_module(s, "gc02loop");
        JValue k[3];
        uint32_t code[12];
        uint32_t lines[12];
        JValue fn;
        int i;
        k[0] = j_bigint_from_i64(s, 1);
        k[1] = j_bigint_from_i64(s, 1300000);
        k[2] = j_bigint_from_i64(s, 0);
        code[0] = U(JO_LOAD_CONST, 2);
        code[1] = U(JO_STORE_LOCAL, 0);
        code[2] = U(JO_LOAD_LOCAL, 0);
        code[3] = U(JO_LOAD_CONST, 0);
        code[4] = U(JO_ADD, 0);
        code[5] = U(JO_STORE_LOCAL, 0);
        code[6] = U(JO_LOAD_LOCAL, 0);
        code[7] = U(JO_LOAD_CONST, 1);
        code[8] = U(JO_CMP_LT, 0);
        code[9] = U(JO_JUMP_IF_TRUE, 2);
        code[10] = U(JO_LOAD_NULL, 0);
        code[11] = U(JO_RET, 0);
        for (i = 0; i < 12; ++i) {
            lines[i] = 111;
        }
        fn = mk_fn(s, "main", 0, 1, k, 3, code, 12);
        j_vm_function_set_line_table(s, fn, lines);
        register_fn(s, mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    /* Baseline: the default budget is exhausted first (step-limit, line 111
     * because the line table maps every unit of the loop to 111). */
    r = run_cli(NULL, path, NULL);
    expect_err_exit(&r, 5,
                    "jadeer-vm: runtime error step-limit at main:111\n");
    run_result_free(&r);

    /* --max-steps unlimited lets the whole loop finish. */
    r = run_cli(NULL, path, "--max-steps", "unlimited", NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* (b) Recursion deeper than the default depth 256: rec(1000) reaches
     * 1002 frames; --max-depth unlimited completes, the default overflows. */
    s = new_state();
    {
        JValue mod = new_module(s, "gc02depth");
        JValue krec[3];
        JValue kmain[2];
        uint32_t rec_code[14];
        uint32_t main_code[4];
        JValue rec;
        JValue main_fn;

        krec[0] = j_value_null(); /* self, substituted below */
        krec[1] = j_bigint_from_i64(s, 0);
        krec[2] = j_bigint_from_i64(s, 1);
        rec_code[0] = U(JO_LOAD_LOCAL, 0);
        rec_code[1] = U(JO_LOAD_CONST, 1);
        rec_code[2] = U(JO_CMP_GT, 0);
        rec_code[3] = U(JO_JUMP_IF_FALSE, 12);
        rec_code[4] = U(JO_LOAD_LOCAL, 0);
        rec_code[5] = U(JO_LOAD_CONST, 2);
        rec_code[6] = U(JO_SUB, 0);
        rec_code[7] = U(JO_STORE_LOCAL, 0);
        rec_code[8] = U(JO_LOAD_CONST, 0);
        rec_code[9] = U(JO_LOAD_LOCAL, 0);
        rec_code[10] = U(JO_CALL, 1);
        rec_code[11] = U(JO_RET, 0);
        rec_code[12] = U(JO_LOAD_NULL, 0);
        rec_code[13] = U(JO_RET, 0);
        rec = mk_fn(s, "rec", 1, 1, krec, 3, rec_code, 14);
        j_vm_function_set_const(s, rec, 0, rec);
        register_fn(s, mod, rec);

        kmain[0] = rec;
        kmain[1] = j_bigint_from_i64(s, 1000);
        main_code[0] = U(JO_LOAD_CONST, 0);
        main_code[1] = U(JO_LOAD_CONST, 1);
        main_code[2] = U(JO_CALL, 1);
        main_code[3] = U(JO_RET, 0);
        main_fn = mk_fn(s, "main", 0, 0, kmain, 2, main_code, 4);
        register_fn(s, mod, main_fn);

        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_err_exit(&r, 5,
                    "jadeer-vm: runtime error vm-stack-overflow at rec:0\n");
    run_result_free(&r);

    r = run_cli(NULL, path, "--max-depth", "unlimited", NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-GC-02 unlimited limits: OK\n");
}

/* ======================================================================== */
/* A1-GC-03: deep recursion and deep operand sequence within default limits  */
/* ======================================================================== */

static void test_gc03_deep_within_defaults(void) {
    JState* s;
    char path[TMP_PATH_CAP];
    RunResult r;

    /* (a) rec(250) -> 252 total frames (main + 251 rec frames), under the
     * default depth 256; must complete with exit 0. */
    s = new_state();
    {
        JValue mod = new_module(s, "gc03depth");
        JValue krec[3];
        JValue kmain[2];
        uint32_t rec_code[14];
        uint32_t main_code[4];
        JValue rec;
        JValue main_fn;

        krec[0] = j_value_null();
        krec[1] = j_bigint_from_i64(s, 0);
        krec[2] = j_bigint_from_i64(s, 1);
        rec_code[0] = U(JO_LOAD_LOCAL, 0);
        rec_code[1] = U(JO_LOAD_CONST, 1);
        rec_code[2] = U(JO_CMP_GT, 0);
        rec_code[3] = U(JO_JUMP_IF_FALSE, 12);
        rec_code[4] = U(JO_LOAD_LOCAL, 0);
        rec_code[5] = U(JO_LOAD_CONST, 2);
        rec_code[6] = U(JO_SUB, 0);
        rec_code[7] = U(JO_STORE_LOCAL, 0);
        rec_code[8] = U(JO_LOAD_CONST, 0);
        rec_code[9] = U(JO_LOAD_LOCAL, 0);
        rec_code[10] = U(JO_CALL, 1);
        rec_code[11] = U(JO_RET, 0);
        rec_code[12] = U(JO_LOAD_NULL, 0);
        rec_code[13] = U(JO_RET, 0);
        rec = mk_fn(s, "rec", 1, 1, krec, 3, rec_code, 14);
        j_vm_function_set_const(s, rec, 0, rec);
        register_fn(s, mod, rec);

        kmain[0] = rec;
        kmain[1] = j_bigint_from_i64(s, 250);
        main_code[0] = U(JO_LOAD_CONST, 0);
        main_code[1] = U(JO_LOAD_CONST, 1);
        main_code[2] = U(JO_CALL, 1);
        main_code[3] = U(JO_RET, 0);
        main_fn = mk_fn(s, "main", 0, 0, kmain, 2, main_code, 4);
        register_fn(s, mod, main_fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* (b) Deep operand sequence: 6000 pushes then 6000 pops in one frame
     * (stack grows/reallocs under the buffer roots, under the default slot
     * limit of 1048576). */
    s = new_state();
    {
        enum { PUSH_COUNT = 6000 };
        JValue mod = new_module(s, "gc03ops");
        uint32_t* code = (uint32_t*)malloc(((size_t)PUSH_COUNT * 2u + 1u) *
                                           sizeof(uint32_t));
        JValue fn;
        int i;
        CHECK(code != NULL);
        for (i = 0; i < PUSH_COUNT; ++i) {
            code[i] = U(JO_LOAD_NULL, 0);
            code[PUSH_COUNT + i] = U(JO_POP, 0);
        }
        code[PUSH_COUNT * 2] = U(JO_RET, 0);
        fn = mk_fn(s, "ops", 0, 0, NULL, 0, code,
                   (size_t)PUSH_COUNT * 2u + 1u);
        register_fn(s, mod, fn);
        free(code);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, path, "--entry", "ops", NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-GC-03 deep within defaults: OK\n");
}

/* ======================================================================== */
/* A1-GC-04 (async v1 migration): the runner entry now runs as a task, so
 * JO_YIELD is a legal cooperative yield.  The old direct j_vm_run semantics
 * (no task owner -> bad-state) no longer describe the CLI entry; the program
 * yields once and completes normally. */
/* ======================================================================== */

static void test_gc04_yield_in_task(void) {
    JState* s = new_state();
    JValue mod = new_module(s, "gc04");
    uint32_t code[3];
    uint32_t lines[3];
    JValue fn;
    char path[TMP_PATH_CAP];
    RunResult r;

    code[0] = U(JO_YIELD, 0);
    code[1] = U(JO_LOAD_NULL, 0);
    code[2] = U(JO_RET, 0);
    lines[0] = 77;
    lines[1] = 78;
    lines[2] = 79;
    fn = mk_fn(s, "main", 0, 0, NULL, 0, code, 3);
    j_vm_function_set_line_table(s, fn, lines);
    register_fn(s, mod, fn);
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, path, NULL);
    expect_ok(&r);
    run_result_free(&r);

    printf("A1-GC-04 yield in task: OK\n");
}

/* ======================================================================== */
/* main                                                                      */
/* ======================================================================== */

/* ======================================================================== */
/* RN-J: runner adaptation (contract 8 / 12 RN-J-P-07, P-08, N-07, N-09)     */
/* ======================================================================== */

static JState* rnj_core_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    return s;
}

static JValue rnj_builtin(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

/* v2 program: read in -> stdout.write -> fs.write_text(out) -> stderr.write */
static JValue rnj_build_v2_program(JState* s, const char* in_path,
                                   const char* out_path) {
    JValue mod = j_vm_module_new(s, mk_str(s, "rnj_runner"));
    JValue k[7];
    uint32_t code[19];
    JValue fn;
    size_t n = 0;
    k[0] = mk_str(s, in_path);
    k[1] = mk_str(s, out_path);
    k[2] = rnj_builtin(s, "fs.read_text");
    k[3] = rnj_builtin(s, "stdout.write");
    k[4] = rnj_builtin(s, "fs.write_text");
    k[5] = rnj_builtin(s, "stderr.write");
    k[6] = mk_str(s, "prog-stderr\n");
    code[n++] = U(JO_LOAD_CONST, 2);
    code[n++] = U(JO_LOAD_CONST, 0);
    code[n++] = U(JO_CALL, 1);
    code[n++] = U(JO_STORE_LOCAL, 0);
    code[n++] = U(JO_LOAD_CONST, 3);
    code[n++] = U(JO_LOAD_LOCAL, 0);
    code[n++] = U(JO_CALL, 1);
    code[n++] = U(JO_POP, 0);
    code[n++] = U(JO_LOAD_CONST, 4);
    code[n++] = U(JO_LOAD_CONST, 1);
    code[n++] = U(JO_LOAD_LOCAL, 0);
    code[n++] = U(JO_CALL, 2);
    code[n++] = U(JO_POP, 0);
    code[n++] = U(JO_LOAD_CONST, 5);
    code[n++] = U(JO_LOAD_CONST, 6);
    code[n++] = U(JO_CALL, 1);
    code[n++] = U(JO_POP, 0);
    code[n++] = U(JO_LOAD_NULL, 0);
    code[n++] = U(JO_RET, 0);
    CHECK(n == 19u);
    fn = mk_fn(s, "main", 0, 1, k, 7, code, n);
    register_fn(s, mod, fn);
    return mod;
}

/* v2 program: stdout.write(proc.args()[1]) -- checks `--` tokens arrive. */
static JValue rnj_build_args_program(JState* s) {
    JValue mod = j_vm_module_new(s, mk_str(s, "rnj_args"));
    JValue k[3];
    uint32_t code[10];
    JValue fn;
    k[0] = rnj_builtin(s, "proc.args");
    k[1] = j_bigint_from_i64(s, 0); /* first program argument (index 0) */
    k[2] = rnj_builtin(s, "stdout.write");
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_CALL, 0);
    code[2] = U(JO_LOAD_CONST, 1);
    code[3] = U(JO_ARRAY_GET, 0);
    code[4] = U(JO_STORE_LOCAL, 0);
    code[5] = U(JO_LOAD_CONST, 2);
    code[6] = U(JO_LOAD_LOCAL, 0);
    code[7] = U(JO_CALL, 1);
    code[8] = U(JO_LOAD_NULL, 0);
    code[9] = U(JO_RET, 0);
    fn = mk_fn(s, "main", 0, 1, k, 3, code, 10);
    register_fn(s, mod, fn);
    return mod;
}

static void test_rnj_runner_v2_program(void) {
    static const char k_in[] = "runner bytes \xE2\x82\xAC\nline2";
    JState* s = rnj_core_state();
    char in_path[TMP_PATH_CAP];
    char out_path[TMP_PATH_CAP];
    char mod_path[TMP_PATH_CAP];
    JValue mod;
    RunResult r;
    char* got;
    size_t got_len = 0;

    temp_file_path(in_path, sizeof in_path, ".in");
    temp_file_path(out_path, sizeof out_path, ".out");
    temp_file_path(mod_path, sizeof mod_path, ".jbc");
    write_file_raw(in_path, k_in, sizeof k_in - 1u);
    mod = rnj_build_v2_program(s, in_path, out_path);
    save_mod_file(s, mod, mod_path);
    j_rt_free(s);

    r = run_cli(NULL, mod_path, NULL);
    expect_exit_code(&r, 0);
    expect_stdout_bytes(&r, k_in, sizeof k_in - 1u);
    expect_stderr_text(&r, "prog-stderr\n");
    run_result_free(&r);

    {
        FILE* f = fopen(out_path, "rb");
        CHECK(f != NULL);
        CHECK(fseek(f, 0, SEEK_END) == 0);
        got_len = (size_t)ftell(f);
        CHECK(fseek(f, 0, SEEK_SET) == 0);
        got = (char*)malloc(got_len + 1u);
        CHECK(got != NULL);
        CHECK(fread(got, 1, got_len, f) == got_len);
        fclose(f);
    }
    CHECK(got_len == sizeof k_in - 1u &&
          memcmp(got, k_in, got_len) == 0);
    free(got);

    /* proc.args reads back the exact `--` tokens. */
    {
        JState* s2 = rnj_core_state();
        JValue mod2 = rnj_build_args_program(s2);
        char args_path[TMP_PATH_CAP];
        temp_file_path(args_path, sizeof args_path, ".jbc");
        save_mod_file(s2, mod2, args_path);
        j_rt_free(s2);
        r = run_cli(NULL, args_path, "--", "alpha", "beta", NULL);
        expect_exit_code(&r, 0);
        expect_stdout_bytes(&r, "alpha", 5u);
        expect_stderr_text(&r, "");
        run_result_free(&r);
    }

    printf("RN-J runner v2 program + proc.args: OK\n");
}

static void test_rnj_runner_no_builtins(void) {
    JState* s = rnj_core_state();
    char in_path[TMP_PATH_CAP];
    char out_path[TMP_PATH_CAP];
    char mod_path[TMP_PATH_CAP];
    char v1_path[TMP_PATH_CAP];
    JValue mod2;
    JValue mod1;
    RunResult r;
    char want[2048];
    int n;

    temp_file_path(in_path, sizeof in_path, ".in");
    temp_file_path(out_path, sizeof out_path, ".out");
    temp_file_path(mod_path, sizeof mod_path, ".jbc");
    temp_file_path(v1_path, sizeof v1_path, ".jbc");
    write_file_raw(in_path, "x", 1u);
    mod2 = rnj_build_v2_program(s, in_path, out_path);
    save_mod_file(s, mod2, mod_path);
    mod1 = build_simple_module(s, "rnj_v1", "main");
    save_mod_file(s, mod1, v1_path);
    j_rt_free(s);

    /* v2 builtin program + --no-builtins -> missing builtin, exit 3 */
    r = run_cli(NULL, mod_path, "--no-builtins", NULL);
    n = snprintf(want, sizeof want,
                 "jadeer-vm: cannot load module '%s': missing builtin\n",
                 mod_path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_exit_code(&r, 3);
    expect_stdout_bytes(&r, "", 0);
    expect_stderr_text(&r, want);
    run_result_free(&r);

    /* v1 program is unaffected by --no-builtins */
    r = run_cli(NULL, v1_path, "--no-builtins", NULL);
    expect_ok(&r);
    run_result_free(&r);

    /* duplicate option -> usage error exit 2 */
    r = run_cli(NULL, v1_path, "--no-builtins", "--no-builtins", NULL);
    expect_usage_specific(&r, "duplicate option '--no-builtins'");
    run_result_free(&r);

    printf("RN-J runner --no-builtins: OK\n");
}

static void test_rnj_runner_errors_and_versions(void) {
    JState* s = rnj_core_state();
    char missing_path[TMP_PATH_CAP];
    char path[TMP_PATH_CAP];
    char patch_path[TMP_PATH_CAP];
    JValue mod;
    RunResult r;
    char* bytes = NULL;
    size_t len = 0;
    char* work;
    unsigned char* up;

    temp_file_path(missing_path, sizeof missing_path, ".missing");
    temp_file_path(path, sizeof path, ".jbc");
    temp_file_path(patch_path, sizeof patch_path, ".jbc");

    /* stderr.write, then uncaught HostNotFound: ordered bytes + exit 1. */
    {
        JValue k[4];
        uint32_t code[8];
        JValue fn;
        JValue m = j_vm_module_new(s, mk_str(s, "rnj_unc"));
        k[0] = rnj_builtin(s, "stderr.write");
        k[1] = mk_str(s, "first\n");
        k[2] = rnj_builtin(s, "fs.read_text");
        k[3] = mk_str(s, missing_path);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_POP, 0);
        code[4] = U(JO_LOAD_CONST, 2);
        code[5] = U(JO_LOAD_CONST, 3);
        code[6] = U(JO_CALL, 1);
        code[7] = U(JO_RET, 0);
        fn = mk_fn(s, "main", 0, 0, k, 4, code, 8);
        register_fn(s, m, fn);
        save_mod_file(s, m, path);
        r = run_cli(NULL, path, NULL);
        expect_exit_code(&r, 1);
        expect_stdout_bytes(&r, "", 0);
        expect_stderr_text(&r,
                           "first\nUncaught HostNotFound: fs.read_text: "
                           "not-found\n  at main:0\n");
        run_result_free(&r);
    }

    /* internal channel: arity error via CALL 0 on fs.read_text -> exit 5. */
    {
        JValue k[1];
        uint32_t code[3];
        JValue fn;
        JValue m = j_vm_module_new(s, mk_str(s, "rnj_arity"));
        k[0] = rnj_builtin(s, "fs.read_text");
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_RET, 0);
        fn = mk_fn(s, "main", 0, 0, k, 1, code, 3);
        register_fn(s, m, fn);
        save_mod_file(s, m, path);
        r = run_cli(NULL, path, NULL);
        expect_err_exit(&r, 5,
                        "jadeer-vm: runtime error arity at main:0\n");
        run_result_free(&r);
    }

    /* Version matrix: VM v3 accepts only version 3; old v2/v1 -> BAD_VERSION */
    mod = rnj_build_v2_program(s, missing_path, missing_path);
    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    j_rt_free(s);
    work = (char*)malloc(len + 8u);
    CHECK(work != NULL);
    memcpy(work, bytes, len);
    up = (unsigned char*)work;
    wr32le(up + 8u, 2u);
    write_file_raw(patch_path, work, len);
    expect_version_number_failure(patch_path, 2u);

    /* v1 declaration (+ HOST record): version gate rejects it first. */
    memcpy(work, bytes, len);
    up = (unsigned char*)work;
    wr32le(up + 8u, 1u);
    wr32le(up + 12u, 0u);
    write_file_raw(patch_path, work, len - 8u);
    expect_version_number_failure(patch_path, 1u);

    free(work);
    j_bc_free(bytes);
    printf("RN-J runner errors/versions: OK\n");
}

int main(int argc, char** argv) {
    CHECK(argc >= 2);
    /* Diagnostics: stream section progress even when stdout is redirected. */
    setvbuf(stdout, NULL, _IONBF, 0);
    g_runner = argv[1];
#if defined(_WIN32)
    CHECK(_getcwd(g_workdir, (int)sizeof g_workdir) != NULL);
#else
    CHECK(getcwd(g_workdir, sizeof g_workdir) != NULL);
    /* The P-12 child changes its working directory before exec, so a
     * relative runner path must be resolved against the test's cwd first. */
    if (g_runner[0] != '/') {
        static char runner_absolute[TMP_PATH_CAP * 2];
        int n = snprintf(runner_absolute, sizeof runner_absolute, "%s/%s",
                         g_workdir, g_runner);
        CHECK(n > 0 && (size_t)n < sizeof runner_absolute);
        g_runner = runner_absolute;
    }
#endif
    atexit(cleanup_temp_paths);

    test_p01_help();
    test_p02_version();
    test_p03_default_main();
    test_p04_entry_option();
    test_p05_return_value_discarded();
    test_p06_double_dash();
    test_p07_limits_effective();
    test_p08_duplicate_names_first_wins();
    test_p09_big_module();
    test_p10_uncaught_display();
    test_p11_stdout_ownership();
    test_p12_relative_path_and_cwd();
    test_p13_exception_table_catch();
    test_p14_profile_option();
    test_n01_usage_errors();
    test_n02_load_errors();
    test_n03_entry_errors();
    test_n04_runtime_errors();
    test_n05_exit_classification();
#if !defined(_WIN32)
    test_n06_bad_program_argument();
#endif
    test_n07_no_crash_regression();
#if !defined(_WIN32)
    test_n08_bad_entry_value();
#endif
    test_gc01_cycles_and_shared_topology();
    test_gc02_unlimited_limits();
    test_gc03_deep_within_defaults();
    test_gc04_yield_in_task();

    test_rnj_runner_v2_program();
    test_rnj_runner_no_builtins();
    test_rnj_runner_errors_and_versions();

    printf("test_vm_runner: all A1-P/N/GC + RN-J groups OK\n");
    return 0;
}
