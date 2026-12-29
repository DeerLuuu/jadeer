/* Shared harness for the A1 native runner (jadeer-vm) independent
 * verification suite.
 *
 * Contract: docs/JADEER_VM_RUNNER_CONTRACT.md (frozen 1.0, errata C1/C2).
 * Judgment sources: the contract and the public include/jadeer_rt.h API
 * only.  This suite does not read the t2 self-test (tests/test_vm_runner.c)
 * or its fixtures, and never modifies src/, include/, tools/, docs/ or the
 * root CMakeLists.txt.
 *
 * Conventions follow the tests/independent/ precedent: CHECK/CHECK_C
 * macros, main returns 0 on pass, fixture generation through the public
 * builder API into process-unique temporary files (pid + serial), child
 * processes spawned with captured stdout/stderr/exit code. */
#ifndef VMRI_CHECK_H
#define VMRI_CHECK_H

/* MSVC deprecation-level warnings for classic CRT file APIs (suppression
 * precedent: existing suite harnesses; contract 13.5 allows carried
 * suppressions for new code). */
#define _CRT_SECURE_NO_WARNINGS 1

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#include <windows.h>
#include <wchar.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}
#endif

/* Header-defined helpers are shared by several test executables; a given
 * translation unit may not use all of them.  GCC's informational -Wall
 * target must not fire -Wunused-function, so shared helpers carry the
 * unused attribute on GNU-family compilers (MSVC Debug builds do not
 * diagnose unreferenced static functions at /Od). */
#if defined(__GNUC__) || defined(__clang__)
#define VMRI_MAYBE_UNUSED __attribute__((unused))
#else
#define VMRI_MAYBE_UNUSED
#endif

#define CHECK(cond)                                                    \
    do {                                                               \
        int check_ok_ = !!(cond);                                      \
        if (!check_ok_) {                                              \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

static int g_checks = 0;
#define CHECK_C(cond) do { CHECK(cond); g_checks++; } while (0)

/* ---- Frozen contract constants (A1 sections 3/8/9) ---- */

_Static_assert(JO_AWAIT == 0x17 && JO_YIELD == 0x18,
               "await/yield opcodes frozen");
_Static_assert(JR_ERR_UNCAUGHT == 11 && JR_ERR_BAD_STATE == 13 &&
                   JR_ERR_STEP_LIMIT == 8 && JR_ERR_VM_STACK_OVERFLOW == 7,
               "JResult codes used by exit-code mapping are frozen");

/* ---- Runner path (argv[1] of the test executable) ---- */

static const char* g_runner = NULL;
static char g_runner_abs[1024];

static VMRI_MAYBE_UNUSED void vmri_set_runner(int argc, char** argv) {
    if (argc < 2 || argv[1][0] == '\0') {
        fprintf(stderr, "usage: %s <path-to-jadeer-vm>\n", argv[0]);
        exit(1);
    }
    /* Absolutize: the child CWD changes in the relative-path test, and a
     * relative runner path would no longer resolve after chdir. */
#if defined(_WIN32)
    CHECK(GetFullPathNameA(argv[1], (DWORD)sizeof g_runner_abs, g_runner_abs,
                           NULL) != 0);
#else
    CHECK(realpath(argv[1], g_runner_abs) != NULL);
#endif
    g_runner = g_runner_abs;
}

/* ---- Process-unique temporary file names (pid + serial precedent) ---- */

static unsigned g_serial = 0;

static void VMRI_MAYBE_UNUSED vmri_temp_name(const char* leaf, char* out,
                                             size_t cap) {
    unsigned long pid;
#if defined(_WIN32)
    pid = (unsigned long)GetCurrentProcessId();
#else
    pid = (unsigned long)getpid();
#endif
    g_serial++;
    CHECK(snprintf(out, cap, "vmri_%lu_%04u%s", pid, g_serial, leaf) >= 0);
}

/* ---- Byte-exact expected texts (A1 3.4/8.3 superseded by RN-J S1/S2,
 * contract docs/JADEER_HOST_BUILTINS_CONTRACT.md section 8.3) ---- */

static char g_help_expected[2000];
static char g_version_expected[32];

/* The --help text is reconstructed with explicit column arithmetic so the
 * byte layout is unambiguous: the description column starts at offset 31
 * and the long option wraps onto its own continuation line. */
static VMRI_MAYBE_UNUSED void vmri_build_expected_text(void) {
    size_t n = 0;
    size_t cap = sizeof g_help_expected;
    int w;
    w = snprintf(g_help_expected + n, cap - n,
                 "jadeer-vm <module.jbc> [options] [-- <args>...]\n"
                 "\n"
                 "Run a Jadeer .jbc bytecode module with the native runtime "
                 "(jadeer_rt).\n"
                 "\n"
                 "Options:\n");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-29s%s\n",
                 "--entry <name>", "Entry function name (default: main).");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-29s%s\n",
                 "--max-steps <n|unlimited>",
                 "VM step budget; 0 = default (10000000).");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-29s%s\n",
                 "--max-depth <n|unlimited>",
                 "VM call depth limit; 0 = default (256).");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n,
                 "  --max-stack-slots <n|unlimited>\n"
                 "                               VM stack slot limit; "
                 "0 = default (1048576).\n");
    CHECK(w > 0);
    n += (size_t)w;
    /* RN-J S2: --no-builtins wraps onto a continuation line exactly like
     * --max-stack-slots (description column = 31). */
    w = snprintf(g_help_expected + n, cap - n,
                 "  --no-builtins                Run without host builtins; "
                 "v3 images that\n"
                 "                               reference builtins fail to "
                 "load.\n");
    CHECK(w > 0);
    n += (size_t)w;
    /* Phase-0 profiling (t2): --profile text added to the frozen help. */
    w = snprintf(g_help_expected + n, cap - n,
                 "  --profile                    Print a one-line VM-PROFILE summary to\n"
                 "                               stderr at exit (like JADEER_VM_PROFILE=1).\n");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-29s%s\n",
                 "--help", "Print this help and exit 0.");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-29s%s\n",
                 "--version", "Print the version and exit 0.");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n,
                 "\n"
                 "Arguments after -- are registered for the program (visible "
                 "via the\n"
                 "process argument registry); the runner's own options are "
                 "not visible\n"
                 "to the program. Host builtins (fs/stdout/stderr/proc/time/"
                 "bc/str/num/bytes) are\n"
                 "injected by default; --no-builtins injects none.\n"
                 "\n"
                 "Exit codes:\n"
                 "  0 success; 1 uncaught exception; 2 usage error; 3 module "
                 "load\n"
                 "  failure; 4 entry resolution failure; 5 runtime error.\n");
    CHECK(w > 0);
    n += (size_t)w;
    CHECK(n < cap);
    /* RN-J S1: version bumped to 0.3.0. */
    CHECK(snprintf(g_version_expected, sizeof g_version_expected,
                    "jadeer-vm 0.3.0\n") >= 0);
}

/* One shared scratch buffer; every builder below must be consumed
 * immediately by vmri_expect_full (single-threaded use). */
static char g_msg[1200];

static VMRI_MAYBE_UNUSED const char* vmri_usage_msg(const char* specific) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-vm: %s\n"
                   "Try 'jadeer-vm --help' for more information.\n",
                   specific) >= 0);
    return g_msg;
}

static VMRI_MAYBE_UNUSED const char* vmri_load_msg(const char* path, const char* reason) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-vm: cannot load module '%s': %s\n",
                   path, reason) >= 0);
    return g_msg;
}

/* VM v3 contract 4.4: BAD_VERSION with a JADEERBC header whose version word
 * is not 3 gets the numbered diagnostic instead of the generic reason. */
static VMRI_MAYBE_UNUSED const char* vmri_version_number_reject_msg(
    const char* path, uint32_t version) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-vm: %s: unsupported .jbc version %lu "
                   "(this runtime reads .jbc v3 only; rebuild the image with "
                   "the v3 compiler)\n",
                   path, (unsigned long)version) >= 0);
    return g_msg;
}

static VMRI_MAYBE_UNUSED const char* vmri_entry_missing_msg(const char* name, const char* path) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-vm: no function named '%s' in '%s'\n",
                   name, path) >= 0);
    return g_msg;
}

static VMRI_MAYBE_UNUSED const char* vmri_entry_arity_msg(const char* name, unsigned long arity) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-vm: entry function '%s' has arity %lu; "
                   "the runner requires arity 0\n", name, arity) >= 0);
    return g_msg;
}

static VMRI_MAYBE_UNUSED const char* vmri_runtime_msg(const char* code, const char* fn,
                                    unsigned long line) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-vm: runtime error %s at %s:%lu\n",
                   code, fn, line) >= 0);
    return g_msg;
}

/* Uncaught display block (contract 8.3): LF-terminated lines.  Each cause
 * entry is "ClassName[: message]"; pass NULL to render "Caused by: <null>"
 * (not exercised by v1 fixtures; the parameter keeps the builder total). */
static VMRI_MAYBE_UNUSED const char* vmri_uncaught_msg(const char* class_name,
                                     const char* message,
                                     const char* fn, unsigned long line,
                                     const char* const* causes,
                                     size_t ncauses) {
    size_t n = 0;
    size_t cap = sizeof g_msg;
    int w;
    if (message != NULL) {
        w = snprintf(g_msg, cap, "Uncaught %s: %s\n  at %s:%lu\n",
                     class_name, message, fn, line);
    } else {
        w = snprintf(g_msg, cap, "Uncaught %s\n  at %s:%lu\n",
                     class_name, fn, line);
    }
    CHECK(w > 0);
    n += (size_t)w;
    {
        size_t i;
        for (i = 0; i < ncauses; ++i) {
            if (causes[i] != NULL) {
                w = snprintf(g_msg + n, cap - n, "Caused by: %s\n", causes[i]);
            } else {
                w = snprintf(g_msg + n, cap - n, "Caused by: <null>\n");
            }
            CHECK(w > 0);
            n += (size_t)w;
        }
    }
    CHECK(n < cap);
    return g_msg;
}

/* ---- Subprocess capture: stdout bytes, stderr bytes, exit code ---- */

typedef struct VmriRun {
    int exit_code;
    int timed_out;
    char* out;
    size_t out_len;
    char* err;
    size_t err_len;
} VmriRun;

static VMRI_MAYBE_UNUSED void vmri_run_free(VmriRun* r) {
    free(r->out);
    free(r->err);
    memset(r, 0, sizeof *r);
}

static VMRI_MAYBE_UNUSED char* vmri_read_file(const char* path, size_t* len_out) {
    FILE* fp = fopen(path, "rb");
    long sz;
    char* buf;
    CHECK(fp != NULL);
    CHECK(fseek(fp, 0, SEEK_END) == 0);
    sz = ftell(fp);
    CHECK(sz >= 0);
    CHECK(fseek(fp, 0, SEEK_SET) == 0);
    buf = (char*)malloc((size_t)sz + 1);
    CHECK(buf != NULL);
    if (sz > 0) {
        CHECK(fread(buf, 1, (size_t)sz, fp) == (size_t)sz);
    }
    buf[sz] = '\0';
    fclose(fp);
    *len_out = (size_t)sz;
    return buf;
}

#if defined(_WIN32)

static VMRI_MAYBE_UNUSED wchar_t* vmri_to_wide(const char* utf8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    wchar_t* w;
    CHECK(n > 0);
    w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    CHECK(w != NULL);
    CHECK(MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, n) == n);
    return w;
}

/* Windows command-line assembly with the canonical CommandLineToArgvW
 * quoting rules (backslash runs before a quote are doubled inside
 * quotes; empty and whitespace-bearing tokens are quoted). */
static VMRI_MAYBE_UNUSED void vmri_build_cmdline(const char* const* argv, size_t argc,
                               wchar_t* cmdline, size_t cap) {
    size_t pos = 0;
    size_t i;
    for (i = 0; i < argc; ++i) {
        wchar_t* w = vmri_to_wide(argv[i]);
        size_t len = wcslen(w);
        int quote = (len == 0);
        size_t k;
        size_t slashes = 0;
        for (k = 0; k < len; ++k) {
            if (w[k] == L' ' || w[k] == L'\t' || w[k] == L'"') quote = 1;
        }
        CHECK(pos + 2 * len + 3 < cap);
        if (quote) cmdline[pos++] = L'"';
        for (k = 0; k < len; ++k) {
            if (w[k] == L'\\') {
                slashes++;
                continue;
            }
            if (w[k] == L'"') {
                size_t b;
                for (b = 0; b < 2 * slashes + 1; ++b) cmdline[pos++] = L'\\';
                cmdline[pos++] = L'"';
            } else {
                size_t b;
                for (b = 0; b < slashes; ++b) cmdline[pos++] = L'\\';
                cmdline[pos++] = w[k];
            }
            slashes = 0;
        }
        {
            size_t b;
            size_t nslashes = quote ? 2 * slashes : slashes;
            for (b = 0; b < nslashes; ++b) cmdline[pos++] = L'\\';
        }
        if (quote) cmdline[pos++] = L'"';
        cmdline[pos++] = L' ';
        free(w);
    }
    if (pos > 0) pos--;
    cmdline[pos] = L'\0';
}

/* args[] holds the runner arguments WITHOUT the executable itself; the
 * runner path is prepended here.  cwd == NULL inherits the parent CWD. */
static void vmri_run(const char* const* args, size_t nargs, const char* cwd,
                     unsigned timeout_ms, VmriRun* r) {
    const char* argv[66];
    wchar_t cmdline[8192];
    wchar_t cwd_w[2048];
    wchar_t* cwd_use = NULL;
    char out_path[300];
    char err_path[300];
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE out_h = NULL;
    HANDLE err_h = NULL;
    DWORD wait_rc;
    DWORD ec = (DWORD)0;
    BOOL ok;

    memset(r, 0, sizeof *r);
    CHECK(nargs <= 64);
    argv[0] = g_runner;
    {
        size_t i;
        for (i = 0; i < nargs; ++i) argv[i + 1] = args[i];
    }
    vmri_build_cmdline(argv, nargs + 1, cmdline, 8192);
    if (cwd != NULL) {
        wchar_t* w = vmri_to_wide(cwd);
        CHECK(wcslen(w) < 2048);
        memcpy(cwd_w, w, (wcslen(w) + 1) * sizeof(wchar_t));
        free(w);
        cwd_use = cwd_w;
    }

    vmri_temp_name(".out", out_path, sizeof out_path);
    vmri_temp_name(".err", err_path, sizeof err_path);
    {
        wchar_t* out_w = vmri_to_wide(out_path);
        wchar_t* err_w = vmri_to_wide(err_path);
        memset(&sa, 0, sizeof sa);
        sa.nLength = sizeof sa;
        sa.bInheritHandle = TRUE;
        out_h = CreateFileW(out_w, GENERIC_WRITE, FILE_SHARE_READ, &sa,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(out_h != INVALID_HANDLE_VALUE);
        err_h = CreateFileW(err_w, GENERIC_WRITE, FILE_SHARE_READ, &sa,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(err_h != INVALID_HANDLE_VALUE);

        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = out_h;
        si.hStdError = err_h;
        memset(&pi, 0, sizeof pi);
        ok = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, 0, NULL,
                            cwd_use, &si, &pi);
        CHECK(ok);
        CloseHandle(out_h);
        CloseHandle(err_h);
        free(out_w);
        free(err_w);

        wait_rc = WaitForSingleObject(pi.hProcess, timeout_ms);
        if (wait_rc == WAIT_TIMEOUT) {
            r->timed_out = 1;
            CHECK(TerminateProcess(pi.hProcess, (UINT)1));
            CHECK(WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0);
        } else {
            CHECK(wait_rc == WAIT_OBJECT_0);
        }
        CHECK(GetExitCodeProcess(pi.hProcess, &ec));
        r->exit_code = (int)ec;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    r->out = vmri_read_file(out_path, &r->out_len);
    r->err = vmri_read_file(err_path, &r->err_len);
    CHECK(remove(out_path) == 0);
    CHECK(remove(err_path) == 0);
}

#else /* POSIX branch: fork/execv with redirected output files */

static void vmri_run(const char* const* args, size_t nargs, const char* cwd,
                     unsigned timeout_ms, VmriRun* r) {
    const char* argv[66];
    char out_path[300];
    char err_path[300];
    pid_t pid;
    int status = 0;
    long waited_ms = 0;

    memset(r, 0, sizeof *r);
    CHECK(nargs <= 64);
    argv[0] = g_runner;
    {
        size_t i;
        for (i = 0; i < nargs; ++i) argv[i + 1] = args[i];
    }
    argv[nargs + 1] = NULL;

    vmri_temp_name(".out", out_path, sizeof out_path);
    vmri_temp_name(".err", err_path, sizeof err_path);

    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        int fo = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        int fe = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fo < 0 || fe < 0) _exit(126);
        if (dup2(fo, 1) < 0 || dup2(fe, 2) < 0) _exit(126);
        close(fo);
        close(fe);
        if (cwd != NULL && chdir(cwd) != 0) _exit(126);
        execv(g_runner, (char* const*)argv);
        _exit(127);
    }
    for (;;) {
        pid_t wr = waitpid(pid, &status, WNOHANG);
        CHECK(wr >= 0);
        if (wr == pid) break;
        if ((unsigned long)waited_ms >= (unsigned long)timeout_ms) {
            r->timed_out = 1;
            CHECK(kill(pid, SIGKILL) == 0);
            CHECK(waitpid(pid, &status, 0) == pid);
            break;
        }
        {
            struct timespec ts;
            ts.tv_sec = 0;
            ts.tv_nsec = 20 * 1000 * 1000;
            CHECK(nanosleep(&ts, NULL) == 0 || errno == EINTR);
        }
        waited_ms += 20;
    }
    if (WIFEXITED(status)) {
        r->exit_code = WEXITSTATUS(status);
    } else {
        r->exit_code = -1; /* signaled or unknown: never matches an expect */
    }
    r->out = vmri_read_file(out_path, &r->out_len);
    r->err = vmri_read_file(err_path, &r->err_len);
    CHECK(remove(out_path) == 0);
    CHECK(remove(err_path) == 0);
}

#endif

/* ---- Expectations ---- */

static void VMRI_MAYBE_UNUSED vmri_print_bytes(const char* label,
                                               const char* bytes, size_t len) {
    fprintf(stderr, "  %s (%lu bytes):\n", label, (unsigned long)len);
    if (len > 0) {
        fprintf(stderr, "----\n%.*s----\n", (int)len, bytes);
    }
}

static VMRI_MAYBE_UNUSED void vmri_expect_full(const VmriRun* r, int exit_code,
                             const char* out, const char* err) {
    size_t out_len = (out != NULL) ? strlen(out) : 0;
    size_t err_len = (err != NULL) ? strlen(err) : 0;
    int bad = r->timed_out || r->exit_code != exit_code ||
              r->out_len != out_len || r->err_len != err_len;
    if (!bad && out_len > 0) {
        bad = memcmp(r->out, out, out_len) != 0;
    }
    if (!bad && err_len > 0) {
        bad = memcmp(r->err, err, err_len) != 0;
    }
    if (bad) {
        fprintf(stderr,
                "vmri CASE MISMATCH: timed_out=%d exit expected=%d got=%d\n",
                r->timed_out, exit_code, r->exit_code);
        fprintf(stderr, "  stdout: expected %lu bytes, got %lu\n",
                (unsigned long)out_len, (unsigned long)r->out_len);
        vmri_print_bytes("stdout expected", out, out_len);
        vmri_print_bytes("stdout actual", r->out, r->out_len);
        fprintf(stderr, "  stderr: expected %lu bytes, got %lu\n",
                (unsigned long)err_len, (unsigned long)r->err_len);
        vmri_print_bytes("stderr expected", err, err_len);
        vmri_print_bytes("stderr actual", r->err, r->err_len);
        CHECK(0);
        return;
    }
    g_checks++;
}

/* Success run: exit 0, no stdout, no stderr (A1 8.1 as narrowed by RN-J S5:
 * stdout is exactly the bytes the program writes via stdout.write; every
 * program asserted with this helper writes none, so both streams stay
 * empty; stderr stays runner-diagnostic-exclusive). */
static VMRI_MAYBE_UNUSED void vmri_expect_ok(const VmriRun* r) {
    vmri_expect_full(r, 0, NULL, NULL);
}

static VMRI_MAYBE_UNUSED void vmri_expect_usage(const VmriRun* r, const char* specific) {
    vmri_expect_full(r, 2, NULL, vmri_usage_msg(specific));
}

static VMRI_MAYBE_UNUSED void vmri_expect_load(const VmriRun* r, const char* path,
                             const char* reason) {
    vmri_expect_full(r, 3, NULL, vmri_load_msg(path, reason));
}

static VMRI_MAYBE_UNUSED void vmri_expect_version_number_reject(
    const VmriRun* r, const char* path, uint32_t version) {
    vmri_expect_full(r, 3, NULL, vmri_version_number_reject_msg(path, version));
}

/* ---- Fixture building over the public builder API ---- */

static JValue VMRI_MAYBE_UNUSED vmri_str(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

/* Instruction unit encoder. */
static VMRI_MAYBE_UNUSED uint32_t vmri_enc(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

/* Build a bytecode function; the handle is asserted. */
static JValue VMRI_MAYBE_UNUSED vmri_fn(JState* s, const char* name,
                                        size_t arity, size_t local_count,
                                        const JValue* constants,
                                        size_t const_count,
                                        const uint32_t* code,
                                        size_t code_len) {
    JValue nm = vmri_str(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static JValue VMRI_MAYBE_UNUSED vmri_class(JState* s, const char* name,
                                           JValue base) {
    return j_class_new(s, vmri_str(s, name), base, NULL, 0);
}

static void VMRI_MAYBE_UNUSED vmri_add(JState* s, JValue mod, JValue fn) {
    /* Serialization requires every emitted function's home to be the root
     * module (RN-I-B save graph); the runner's load then restores it. */
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
}

typedef struct VmriFixture {
    JState* s;
    JValue mod;
    size_t mark;
    char path[300];
} VmriFixture;

static VMRI_MAYBE_UNUSED void vmri_fixture_begin(VmriFixture* f, const char* leaf) {
    f->s = j_rt_new();
    CHECK(f->s != NULL);
    f->mark = j_root_mark(f->s);
    f->mod = j_vm_module_new(f->s, vmri_str(f->s, "VMRIMod"));
    j_root_push(f->s, &f->mod);
    vmri_temp_name(leaf, f->path, sizeof f->path);
}

/* Serialize the fixture module to its temporary .jbc path (must succeed;
 * the file channel is the runner's only load path). */
static VMRI_MAYBE_UNUSED void vmri_fixture_write(const VmriFixture* f) {
    JResult sr = j_bc_save_file(f->s, f->mod, f->path, strlen(f->path));
    if (sr != JR_OK) {
        fprintf(stderr, "vmri fixture save failed: path=%s result=%d\n",
                f->path, (int)sr);
    }
    CHECK(sr == JR_OK);
}

static VMRI_MAYBE_UNUSED void vmri_fixture_end(VmriFixture* f) {
    remove(f->path);
    j_root_restore(f->s, f->mark);
    j_gc_collect(f->s);
    CHECK(j_gc_object_count(f->s) == jadeer_v3_interned_count(f->s));
    j_rt_free(f->s);
}

/* Convenience: run the runner against a fixture path (NULL cwd).  The
 * fixture path becomes the runner's FIRST argument (the module), and args[]
 * follow it — do not repeat the module path inside args[]. */
static void VMRI_MAYBE_UNUSED vmri_run_fixture(const VmriFixture* f,
                                               const char* const* args,
                                               size_t nargs,
                                               unsigned timeout_ms,
                                               VmriRun* r) {
    const char* argv[66];
    size_t i;
    CHECK(nargs + 1 <= 64);
    argv[0] = f->path;
    for (i = 0; i < nargs; ++i) argv[i + 1] = args[i];
    vmri_run(argv, nargs + 1, NULL, timeout_ms, r);
}

/* ---- Bad .jbc image production (contract 4.2 mirror fixtures) ---- */

static JValue VMRI_MAYBE_UNUSED vmri_write_bytes(const char* path,
                                                 const char* bytes,
                                                 size_t len) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    CHECK(j_fs_write_file(s, path, strlen(path), bytes, len) == JR_OK);
    j_rt_free(s);
    return j_value_null();
}

typedef enum VmriBadKind {
    VMRI_BAD_MAGIC = 0,      /* header magic replaced        -> BAD_VERSION */
    /* VA3/t3 supersedes the old "version 2 rejects" sample, and t9/B2
     * supersedes the old "version 3 rejects" sample: version 3 is now the
     * single accepted .jbc format, so the version-drift sample moves to 4. */
    VMRI_BAD_VERSION4,       /* version field = 4            -> BAD_VERSION */
    VMRI_BAD_FLAGS_BIT1,     /* unknown flags bit            -> BAD_VERSION */
    VMRI_BAD_RESERVED,       /* reserved header word set     -> BAD_VERSION */
    VMRI_BAD_CHECKSUM,       /* payload byte flipped         -> BAD_ENCODING */
    VMRI_BAD_TRUNC_32,       /* header only                  -> BAD_ENCODING */
    VMRI_BAD_TRUNC_64,       /* payload cut at 64 bytes      -> BAD_ENCODING */
    VMRI_BAD_TRUNC_MID,      /* cut 10 bytes before end      -> BAD_ENCODING */
    VMRI_BAD_EMPTY,          /* zero-byte file               -> BAD_VERSION */
    VMRI_BAD_KIND_COUNT
} VmriBadKind;

/* Serialize a valid module in memory, mutate per kind, and write to path. */
static void VMRI_MAYBE_UNUSED vmri_write_bad_image(JState* s, JValue mod,
                                                   const char* path,
                                                   VmriBadKind kind) {
    char* img = NULL;
    size_t len = 0;
    char* copy;
    CHECK(j_bc_save(s, mod, &img, &len) == JR_OK);
    CHECK(len >= 41);
    copy = (char*)malloc(len);
    CHECK(copy != NULL);
    memcpy(copy, img, len);
    j_bc_free(img);
    switch (kind) {
    case VMRI_BAD_MAGIC:
        memcpy(copy, "XXXXXXXX", 8);
        break;
    case VMRI_BAD_VERSION4:
        copy[8] = (char)0x04;
        break;
    case VMRI_BAD_FLAGS_BIT1:
        copy[12] = (char)(copy[12] | 0x02);
        break;
    case VMRI_BAD_RESERVED:
        copy[24] = (char)0x01;
        break;
    case VMRI_BAD_CHECKSUM:
        copy[40] = (char)(copy[40] ^ 0xFF);
        break;
    case VMRI_BAD_TRUNC_32:
        len = 32;
        break;
    case VMRI_BAD_TRUNC_64:
        len = 64;
        break;
    case VMRI_BAD_TRUNC_MID:
        len = len - 10;
        break;
    case VMRI_BAD_EMPTY:
        len = 0;
        break;
    case VMRI_BAD_KIND_COUNT:
    default:
        CHECK(0);
        break;
    }
    vmri_write_bytes(path, copy, len);
    free(copy);
}

/* Map a bad-image kind to the contract's frozen load reason text. */
static VMRI_MAYBE_UNUSED const char* vmri_bad_reason(VmriBadKind kind) {
    switch (kind) {
    case VMRI_BAD_MAGIC:
    case VMRI_BAD_VERSION4:
    case VMRI_BAD_FLAGS_BIT1:
    case VMRI_BAD_RESERVED:
    case VMRI_BAD_EMPTY:
        return "unsupported .jbc version";
    case VMRI_BAD_CHECKSUM:
    case VMRI_BAD_TRUNC_32:
    case VMRI_BAD_TRUNC_64:
    case VMRI_BAD_TRUNC_MID:
        return "invalid bytecode image";
    case VMRI_BAD_KIND_COUNT:
    default:
        CHECK(0);
        return NULL;
    }
}

/* ---- Frequently used program shapes ---- */

/* main() { } equivalent: implicit end at ip == code_len, JV_NULL result,
 * exit 0 (contract 5.2 return-value rules). */
static void VMRI_MAYBE_UNUSED vmri_module_implicit_main(VmriFixture* f) {
    vmri_add(f->s, f->mod,
             vmri_fn(f->s, "main", 0, 0, NULL, 0, NULL, 0));
}

/* main() { return null; } via JO_RET on an empty operand area. */
static void VMRI_MAYBE_UNUSED vmri_module_ok_main(VmriFixture* f) {
    uint32_t c[1];
    c[0] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod, vmri_fn(f->s, "main", 0, 0, NULL, 0, c, 1));
}

/* main() { return <const>; } — the return value is discarded by the
 * runner (contract 5.2), so any constant yields exit 0. */
static void VMRI_MAYBE_UNUSED vmri_module_const_ret_main(VmriFixture* f,
                                                         JValue constant) {
    JValue k[1];
    uint32_t c[2];
    k[0] = constant;
    c[0] = vmri_enc(JO_LOAD_CONST, 0);
    c[1] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod, vmri_fn(f->s, "main", 0, 0, k, 1, c, 2));
}

/* main() { throw <throwable>; } — uncaught at the JO_THROW unit (ip 1);
 * without a line table the origin line prints as 0 (contract 8.3). */
static void VMRI_MAYBE_UNUSED vmri_module_thrower(VmriFixture* f,
                                                  JValue throwable) {
    JValue k[1];
    uint32_t c[3];
    k[0] = throwable;
    c[0] = vmri_enc(JO_LOAD_CONST, 0);
    c[1] = vmri_enc(JO_THROW, 0);
    c[2] = vmri_enc(JO_RET, 0);
    vmri_add(f->s, f->mod, vmri_fn(f->s, "main", 0, 0, k, 1, c, 3));
}

static int vmri_report(const char* name) {
    printf("%-20s OK (%d checks)\n", name, g_checks);
    return 0;
}

#endif /* VMRI_CHECK_H */
