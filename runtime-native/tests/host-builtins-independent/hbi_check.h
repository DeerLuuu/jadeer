/* Shared harness for the RN-J host builtins / native call ABI independent
 * verification suite (4 executables: test_hbi_runner / test_hbi_tool /
 * test_hbi_smoke / test_hbi_gc).
 *
 * Contract: docs/JADEER_HOST_BUILTINS_CONTRACT.md (frozen 1.0), sections
 * 12 (matrix) and 13 (directory conventions).  Judgment sources: the
 * frozen contract, the public include/jadeer_rt.h API and the contract-
 * mandated internal anchors in src/host_builtins.h (frozen core table,
 * frozen Host class names, exact u64 -> BigInt split).  The t2 self-test
 * (tests/test_host_builtins.c) is not read; fixtures/harness are built
 * here from scratch on the tests/independent + vmri/jci precedent.
 *
 * Conventions: CHECK/CHECK_C macros, main returns 0 on pass, fixtures via
 * the public builder API into process-unique temporary files (pid +
 * serial), child processes spawned with captured stdout/stderr/exit code,
 * crafted .jbc images with independently recomputed FNV-1a checksums
 * (frozen RN-I-B container).  argv[1] = private jadeer-vm path,
 * argv[2] = private jadeer-jbc path. */
#ifndef HBI_CHECK_H
#define HBI_CHECK_H

#define _CRT_SECURE_NO_WARNINGS 1

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

/* Contract-mandated internal anchors (src/host_builtins.h): frozen core
 * table, frozen Host class names, exact u64 split helper. */
#include "host_builtins.h"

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
#endif

#if defined(__GNUC__) || defined(__clang__)
#define HBI_MAYBE_UNUSED __attribute__((unused))
#else
#define HBI_MAYBE_UNUSED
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

/* VM v3 (t3/t9-B2): interned name strings are GC roots and intentionally
 * outlive dropped caller roots; the only-objects-expected identity checks
 * must count them as legitimately held. */
static HBI_MAYBE_UNUSED size_t hbi_interned_count(JState* s) {
    JGcStats v3_gc_stats;
    j_gc_stats(s, &v3_gc_stats);
    return v3_gc_stats.interned_strings;
}

/* ---- Frozen RN-J contract constants (sections 1.1/2/3) ------------------- */

_Static_assert(JR_ERR_MISSING_BUILTIN == 22,
               "RN-J error code frozen at 22");
_Static_assert(J_HOST_ABI_VERSION == 1u, "host ABI version frozen at 1");
_Static_assert(J_BC_FORMAT_VERSION == 1u && J_BC_FORMAT_VERSION_2 == 2u,
               ".jbc format versions frozen at {1, 2}");
_Static_assert(J_HOST_CAP_FS == (1u << 0) && J_HOST_CAP_IO == (1u << 1) &&
                   J_HOST_CAP_PROC == (1u << 2) &&
                   J_HOST_CAP_TIME == (1u << 3) && J_HOST_CAP_BC == (1u << 4) &&
                   J_HOST_CAP_STR == (1u << 5) &&
                   J_HOST_CAP_NUM == (1u << 6) &&
                   J_HOST_CAP_BYTES == (1u << 7),
               "capability bits frozen");
_Static_assert(JV_FUNCTION == 10 && JV_BIGINT == 13,
               "JTag values used by the bridge are frozen");
_Static_assert(JO_CALL == 0x13 && JO_CALL_TUPLE == 0x46,
               "call opcodes frozen (RN-J adds none)");

/* ---- Tool paths and self path (argv of the test executable) -------------- */

static const char* g_vm = NULL;
static const char* g_jbc = NULL;
static const char* g_self = NULL;
static char g_vm_abs[1024];
static char g_jbc_abs[1024];

/* Self-abort child mode: argv[1] == "--self-abort:<case>" skips tool path
 * validation (the child re-execs itself for the registry abort cases). */
static void hbi_init(int argc, char** argv) {
    g_self = argv[0];
    if (argc >= 2 && strncmp(argv[1], "--self-abort:", 13) == 0) {
        return; /* child mode: main() dispatches on the case name */
    }
    if (argc < 3 || argv[1][0] == '\0' || argv[2][0] == '\0') {
        fprintf(stderr, "usage: %s <jadeer-vm> <jadeer-jbc>\n", argv[0]);
        exit(1);
    }
#if defined(_WIN32)
    CHECK(GetFullPathNameA(argv[1], (DWORD)sizeof g_vm_abs, g_vm_abs,
                           NULL) != 0);
    CHECK(GetFullPathNameA(argv[2], (DWORD)sizeof g_jbc_abs, g_jbc_abs,
                           NULL) != 0);
#else
    CHECK(realpath(argv[1], g_vm_abs) != NULL);
    CHECK(realpath(argv[2], g_jbc_abs) != NULL);
#endif
    g_vm = g_vm_abs;
    g_jbc = g_jbc_abs;
}

/* ---- Process-unique temporary file names (pid + serial precedent) ------- */

static unsigned g_serial = 0;

static HBI_MAYBE_UNUSED void hbi_temp_name(const char* leaf, char* out,
                                           size_t cap) {
    unsigned long pid;
#if defined(_WIN32)
    pid = (unsigned long)GetCurrentProcessId();
#else
    pid = (unsigned long)getpid();
#endif
    g_serial++;
    CHECK(snprintf(out, cap, "hbi_%lu_%04u%s", pid, g_serial, leaf) >= 0);
}

/* ---- Process environment helpers (proc.env fixtures) --------------------- */

static HBI_MAYBE_UNUSED void hbi_set_env(const char* name, const char* value) {
#if defined(_WIN32)
    /* SetEnvironmentVariableA (kernel32): children inherit the process
     * environment block at creation, so this is observable by the runner
     * child's proc.env without touching the CRT env copy. */
    CHECK(SetEnvironmentVariableA(name, value));
#else
    CHECK(setenv(name, value, 1) == 0);
#endif
}

static HBI_MAYBE_UNUSED void hbi_unset_env(const char* name) {
#if defined(_WIN32)
    CHECK(SetEnvironmentVariableA(name, NULL)); /* NULL value: delete */
#else
    CHECK(unsetenv(name) == 0);
#endif
}

/* ---- Directory creation / removal helpers -------------------------------- */

static HBI_MAYBE_UNUSED void hbi_mkdir(const char* path) {
#if defined(_WIN32)
    CHECK(CreateDirectoryA(path, NULL) ||
          GetLastError() == ERROR_ALREADY_EXISTS);
#else
    CHECK(mkdir(path, 0755) == 0 || errno == EEXIST);
#endif
}

static HBI_MAYBE_UNUSED void hbi_rmdir(const char* path) {
#if defined(_WIN32)
    CHECK(RemoveDirectoryA(path));
#else
    CHECK(rmdir(path) == 0);
#endif
}

/* Absolutize a path against the current process CWD. */
static HBI_MAYBE_UNUSED void hbi_abs_path(const char* path, char* out,
                                          size_t cap) {
#if defined(_WIN32)
    CHECK(GetFullPathNameA(path, (DWORD)cap, out, NULL) != 0);
#else
    CHECK(realpath(path, out) != NULL);
#endif
}

/* ---- Frozen diagnostic texts --------------------------------------------- */

static char g_msg[2400];

static HBI_MAYBE_UNUSED const char* hbi_load_msg(const char* path,
                                                 const char* reason) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-vm: cannot load module '%s': %s\n",
                   path, reason) >= 0);
    return g_msg;
}

/* VM v3 contract 4.4: numbered BAD_VERSION diagnostic when the header magic
 * is JADEERBC and the version word is not 3. */
static HBI_MAYBE_UNUSED const char* hbi_version_number_msg(const char* path,
                                                           uint32_t version) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-vm: %s: unsupported .jbc version %lu "
                   "(this runtime reads .jbc v3 only; rebuild the image with "
                   "the v3 compiler)\n",
                   path, (unsigned long)version) >= 0);
    return g_msg;
}

static HBI_MAYBE_UNUSED const char* hbi_usage_msg(const char* specific) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-vm: %s\n"
                   "Try 'jadeer-vm --help' for more information.\n",
                   specific) >= 0);
    return g_msg;
}

/* Uncaught display block (RN-J 4.4: zero new runner format; A1 8.3 shape).
 * Host throwables carry cause == JV_NULL, so there are no Caused by lines. */
static HBI_MAYBE_UNUSED const char* hbi_uncaught_msg(const char* class_name,
                                                     const char* message,
                                                     const char* fn,
                                                     unsigned long line) {
    if (message != NULL) {
        CHECK(snprintf(g_msg, sizeof g_msg,
                       "Uncaught %s: %s\n  at %s:%lu\n",
                       class_name, message, fn, line) >= 0);
    } else {
        CHECK(snprintf(g_msg, sizeof g_msg,
                       "Uncaught %s\n  at %s:%lu\n",
                       class_name, fn, line) >= 0);
    }
    return g_msg;
}

/* ---- Subprocess capture: stdout bytes, stderr bytes, exit code ----------- */

typedef struct HbiRun {
    int exit_code;
    int timed_out;
    char* out;
    size_t out_len;
    char* err;
    size_t err_len;
} HbiRun;

static HBI_MAYBE_UNUSED void hbi_run_free(HbiRun* r) {
    free(r->out);
    free(r->err);
    memset(r, 0, sizeof *r);
}

static HBI_MAYBE_UNUSED char* hbi_read_file(const char* path,
                                            size_t* len_out) {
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

static HBI_MAYBE_UNUSED long hbi_file_size(const char* path) {
    FILE* fp;
    long sz;
#if defined(_WIN32)
    {
        int wn = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
        wchar_t* w;
        CHECK(wn > 0);
        w = (wchar_t*)malloc((size_t)wn * sizeof(wchar_t));
        CHECK(w != NULL);
        CHECK(MultiByteToWideChar(CP_UTF8, 0, path, -1, w, wn) == wn);
        fp = _wfopen(w, L"rb");
        free(w);
    }
#else
    fp = fopen(path, "rb");
#endif
    if (fp == NULL) {
        fprintf(stderr, "hbi_file_size: cannot open '%s'\n", path);
        fflush(stderr);
    }
    CHECK(fp != NULL);
    CHECK(fseek(fp, 0, SEEK_END) == 0);
    sz = ftell(fp);
    fclose(fp);
    CHECK(sz >= 0);
    return sz;
}

/* Non-aborting existence probe (negative save-side-effect assertions). */
static HBI_MAYBE_UNUSED int hbi_file_exists(const char* path) {
    FILE* fp;
#if defined(_WIN32)
    {
        int wn = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
        wchar_t* w;
        CHECK(wn > 0);
        w = (wchar_t*)malloc((size_t)wn * sizeof(wchar_t));
        CHECK(w != NULL);
        CHECK(MultiByteToWideChar(CP_UTF8, 0, path, -1, w, wn) == wn);
        fp = _wfopen(w, L"rb");
        free(w);
    }
#else
    FILE* fp = fopen(path, "rb");
#endif
    if (fp == NULL) {
        return 0;
    }
    fclose(fp);
    return 1;
}

static HBI_MAYBE_UNUSED void hbi_read_file_bytes(const char* path, char** out,
                                                 size_t* len_out) {
    long sz = hbi_file_size(path);
    FILE* fp;
    *out = (char*)malloc((size_t)sz + 1);
    CHECK(*out != NULL);
    if (sz == 0) {
        *len_out = 0;
        (*out)[0] = '\0';
        return;
    }
#if defined(_WIN32)
    {
        int wn = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
        wchar_t* w;
        CHECK(wn > 0);
        w = (wchar_t*)malloc((size_t)wn * sizeof(wchar_t));
        CHECK(w != NULL);
        CHECK(MultiByteToWideChar(CP_UTF8, 0, path, -1, w, wn) == wn);
        fp = _wfopen(w, L"rb");
        free(w);
    }
#else
    fp = fopen(path, "rb");
#endif
    CHECK(fp != NULL);
    CHECK(fread(*out, 1, (size_t)sz, fp) == (size_t)sz);
    fclose(fp);
    (*out)[sz] = '\0';
    *len_out = (size_t)sz;
}

#if defined(_WIN32)

static HBI_MAYBE_UNUSED wchar_t* hbi_to_wide(const char* utf8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    wchar_t* w;
    CHECK(n > 0);
    w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    CHECK(w != NULL);
    CHECK(MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, n) == n);
    return w;
}

/* Canonical CommandLineToArgvW quoting rules (same builder as the vmri/jci
 * harnesses). */
static HBI_MAYBE_UNUSED void hbi_build_cmdline(const char* const* argv,
                                               size_t argc, wchar_t* cmdline,
                                               size_t cap) {
    size_t pos = 0;
    size_t i;
    for (i = 0; i < argc; ++i) {
        wchar_t* w = hbi_to_wide(argv[i]);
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

/* exe is the explicit child executable (runner / tool / this test itself
 * for the abort cases); args[] holds the arguments WITHOUT the executable. */
static void hbi_run_ex(const char* exe, const char* const* args, size_t nargs,
                       const char* cwd, unsigned timeout_ms, HbiRun* r) {
    const char* argv[66];
    wchar_t cmdline[16384];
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
    argv[0] = exe;
    {
        size_t i;
        for (i = 0; i < nargs; ++i) argv[i + 1] = args[i];
    }
    hbi_build_cmdline(argv, nargs + 1, cmdline, 16384);
    if (cwd != NULL) {
        wchar_t* w = hbi_to_wide(cwd);
        CHECK(wcslen(w) < 2048);
        memcpy(cwd_w, w, (wcslen(w) + 1) * sizeof(wchar_t));
        free(w);
        cwd_use = cwd_w;
    }

    hbi_temp_name(".out", out_path, sizeof out_path);
    hbi_temp_name(".err", err_path, sizeof err_path);
    {
        wchar_t* out_w = hbi_to_wide(out_path);
        wchar_t* err_w = hbi_to_wide(err_path);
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

    r->out = hbi_read_file(out_path, &r->out_len);
    r->err = hbi_read_file(err_path, &r->err_len);
    CHECK(remove(out_path) == 0);
    CHECK(remove(err_path) == 0);
}

#else /* POSIX branch: fork/execv with redirected output files */

static void hbi_run_ex(const char* exe, const char* const* args, size_t nargs,
                       const char* cwd, unsigned timeout_ms, HbiRun* r) {
    const char* argv[66];
    char out_path[300];
    char err_path[300];
    char exe_abs[1024];
    pid_t pid;
    int status = 0;
    long waited_ms = 0;

    memset(r, 0, sizeof *r);
    CHECK(nargs <= 64);
    CHECK(realpath(exe, exe_abs) != NULL);
    argv[0] = exe_abs;
    {
        size_t i;
        for (i = 0; i < nargs; ++i) argv[i + 1] = args[i];
    }
    argv[nargs + 1] = NULL;

    hbi_temp_name(".out", out_path, sizeof out_path);
    hbi_temp_name(".err", err_path, sizeof err_path);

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
        execv(exe_abs, (char* const*)argv);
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
        r->exit_code = -1; /* signaled or unknown */
    }
    r->out = hbi_read_file(out_path, &r->out_len);
    r->err = hbi_read_file(err_path, &r->err_len);
    CHECK(remove(out_path) == 0);
    CHECK(remove(err_path) == 0);
}

#endif

static void hbi_run_vm(const char* const* args, size_t nargs, const char* cwd,
                       unsigned timeout_ms, HbiRun* r) {
    hbi_run_ex(g_vm, args, nargs, cwd, timeout_ms, r);
}

static void hbi_run_jbc(const char* const* args, size_t nargs, const char* cwd,
                        unsigned timeout_ms, HbiRun* r) {
    hbi_run_ex(g_jbc, args, nargs, cwd, timeout_ms, r);
}

/* ---- Expectations --------------------------------------------------------- */

static HBI_MAYBE_UNUSED void hbi_print_bytes(const char* label,
                                             const char* bytes, size_t len) {
    fprintf(stderr, "  %s (%lu bytes):\n", label, (unsigned long)len);
    if (len > 0) {
        fprintf(stderr, "----\n%.*s----\n",
                (int)(len > 20000 ? 20000 : len), bytes);
    }
}

static HBI_MAYBE_UNUSED void hbi_expect_full(const HbiRun* r, int exit_code,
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
                "hbi CASE MISMATCH: timed_out=%d exit expected=%d got=%d\n",
                r->timed_out, exit_code, r->exit_code);
        fprintf(stderr, "  stdout: expected %lu bytes, got %lu\n",
                (unsigned long)out_len, (unsigned long)r->out_len);
        hbi_print_bytes("stdout expected", out, out_len);
        hbi_print_bytes("stdout actual", r->out, r->out_len);
        fprintf(stderr, "  stderr: expected %lu bytes, got %lu\n",
                (unsigned long)err_len, (unsigned long)r->err_len);
        hbi_print_bytes("stderr expected", err, err_len);
        hbi_print_bytes("stderr actual", r->err, r->err_len);
        CHECK(0);
        return;
    }
    g_checks++;
}

static HBI_MAYBE_UNUSED void hbi_expect_ok(const HbiRun* r) {
    hbi_expect_full(r, 0, NULL, NULL);
}

static HBI_MAYBE_UNUSED void hbi_expect_load(const HbiRun* r, const char* path,
                                             const char* reason) {
    hbi_expect_full(r, 3, NULL, hbi_load_msg(path, reason));
}

static HBI_MAYBE_UNUSED void hbi_expect_version_number_reject(
    const HbiRun* r, const char* path, uint32_t version) {
    hbi_expect_full(r, 3, NULL, hbi_version_number_msg(path, version));
}

static HBI_MAYBE_UNUSED void hbi_expect_usage(const HbiRun* r,
                                              const char* specific) {
    hbi_expect_full(r, 2, NULL, hbi_usage_msg(specific));
}

/* validate success line (A2 5 / RN-J 9.1, unchanged grammar). */
static HBI_MAYBE_UNUSED const char* hbi_valid_line(const char* path) {
    CHECK(snprintf(g_msg, sizeof g_msg, "valid %s\n", path) >= 0);
    return g_msg;
}

/* Assert r->out begins with prefix (info/dump head lines). */
static HBI_MAYBE_UNUSED void hbi_expect_out_prefix(const HbiRun* r,
                                                   const char* prefix) {
    size_t plen = strlen(prefix);
    if (r->out_len < plen || memcmp(r->out, prefix, plen) != 0) {
        fprintf(stderr, "hbi PREFIX MISMATCH (exit=%d)\n", r->exit_code);
        hbi_print_bytes("prefix expected", prefix, plen);
        hbi_print_bytes("stdout actual", r->out, r->out_len);
        CHECK(0);
        return;
    }
    g_checks++;
}

/* Assert r->out contains needle exactly `want` times (value views appear
 * once per reference site: const view + code annotation). */
static HBI_MAYBE_UNUSED void hbi_expect_out_count(const HbiRun* r,
                                                  const char* needle,
                                                  size_t want) {
    size_t nlen = strlen(needle);
    size_t count = 0;
    size_t i;
    if (nlen > 0) {
        for (i = 0; i + nlen <= r->out_len; ++i) {
            if (memcmp(r->out + i, needle, nlen) == 0) {
                count++;
            }
        }
    }
    if (count != want) {
        fprintf(stderr,
                "hbi CONTAINS MISMATCH: needle seen %lu times (want %lu)\n",
                (unsigned long)count, (unsigned long)want);
        hbi_print_bytes("needle", needle, nlen);
        hbi_print_bytes("stdout actual", r->out, r->out_len);
        CHECK(0);
        return;
    }
    g_checks++;
}

/* Assert r->out contains needle exactly once (grammar lines whose index
 * fields are position-dependent). */
static HBI_MAYBE_UNUSED void hbi_expect_out_contains(const HbiRun* r,
                                                     const char* needle) {
    hbi_expect_out_count(r, needle, 1);
}

/* Assert r->out contains needle at least once. */
static HBI_MAYBE_UNUSED void hbi_expect_out_has(const HbiRun* r,
                                                const char* needle) {
    size_t nlen = strlen(needle);
    size_t count = 0;
    size_t i;
    for (i = 0; nlen > 0 && i + nlen <= r->out_len; ++i) {
        if (memcmp(r->out + i, needle, nlen) == 0) {
            count++;
        }
    }
    if (count == 0) {
        fprintf(stderr, "hbi CONTAINS MISMATCH: needle absent\n");
        hbi_print_bytes("needle", needle, nlen);
        hbi_print_bytes("stdout actual", r->out, r->out_len);
        CHECK(0);
        return;
    }
    g_checks++;
}

/* ---- Fixture building over the public builder API ------------------------- */

static HBI_MAYBE_UNUSED JValue hbi_str(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

/* String with explicit bytes (embedded NUL probes: NUL is valid UTF-8). */
static HBI_MAYBE_UNUSED JValue hbi_str_bytes(JState* s, const char* bytes,
                                             size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static HBI_MAYBE_UNUSED uint32_t hbi_enc(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static HBI_MAYBE_UNUSED JValue hbi_fn(JState* s, const char* name,
                                      size_t arity, size_t local_count,
                                      const JValue* constants,
                                      size_t const_count,
                                      const uint32_t* code, size_t code_len) {
    JValue nm = hbi_str(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static HBI_MAYBE_UNUSED JValue hbi_class(JState* s, const char* name,
                                         JValue base) {
    return j_class_new(s, hbi_str(s, name), base, NULL, 0);
}

static void HBI_MAYBE_UNUSED hbi_add(JState* s, JValue mod, JValue fn) {
    /* Serialization requires every emitted function's home to be the root
     * module (RN-I-B save graph). */
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
}

typedef struct HbiFixture {
    JState* s;
    JValue mod;
    size_t mark;
    char path[300];
} HbiFixture;

/* with_core != 0 configures the CORE registry (default); 0 leaves the
 * JState unconfigured (missing-builtin fixtures). */
static HBI_MAYBE_UNUSED void hbi_fixture_begin_ex(HbiFixture* f,
                                                  const char* leaf,
                                                  int with_core) {
    f->s = j_rt_new();
    CHECK(f->s != NULL);
    if (with_core) {
        j_host_builtins_set(f->s, J_HOST_SET_CORE);
    }
    f->mark = j_root_mark(f->s);
    f->mod = j_vm_module_new(f->s, hbi_str(f->s, "HbiMod"));
    j_root_push(f->s, &f->mod);
    hbi_temp_name(leaf, f->path, sizeof f->path);
}

static HBI_MAYBE_UNUSED void hbi_fixture_begin(HbiFixture* f,
                                               const char* leaf) {
    hbi_fixture_begin_ex(f, leaf, 1);
}

static HBI_MAYBE_UNUSED void hbi_fixture_write(const HbiFixture* f) {
    JResult sr = j_bc_save_file(f->s, f->mod, f->path, strlen(f->path));
    if (sr != JR_OK) {
        fprintf(stderr, "hbi fixture save failed: path=%s result=%d\n",
                f->path, (int)sr);
    }
    CHECK(sr == JR_OK);
}

static HBI_MAYBE_UNUSED void hbi_fixture_end(HbiFixture* f) {
    remove(f->path);
    j_root_restore(f->s, f->mark);
    j_gc_collect(f->s);
    /* CORE fixtures legitimately retain the lazily created registry
     * objects (contract 2.6: bindings/classes live until j_rt_free).
     * Every live object must be registry-attributable: one handle plus
     * its name string per non-empty registry slot. */
    {
        size_t reg_held = 0;
        size_t interned = hbi_interned_count(f->s);
        size_t overlap = 0;
        size_t i, k;
        if (f->s->builtins.slots != NULL) {
            for (i = 0; i < (size_t)J_HOST_REGISTRY_SLOTS; ++i) {
                JValue v = f->s->builtins.slots[i];
                if (v.tag == JV_NULL) {
                    continue;
                }
                reg_held += 2; /* binding handle + its name string */
                /* VM v3 (t3): a binding's name string can itself be interned
                 * (Host classes: 'HostError'/'HostNotFound'; a builtin's
                 * JFunction name may be).  Interned strings are GC roots, so
                 * the same JString may be reachable from the registry and
                 * from the intern table: count it once
                 * (union = reg_held + interned - overlap). */
                {
                    JString* nm = NULL;
                    if (v.tag == JV_FUNCTION) {
                        nm = ((JFunction*)v.as.ptr)->name;
                    } else if (v.tag == JV_OBJECT) {
                        /* Host class slots hold the JClass* itself (tagged
                         * JV_OBJECT); its name is the interned class name. */
                        nm = ((JClass*)v.as.ptr)->name;
                    }
                    if (nm != NULL) {
                        for (k = 0; k < f->s->intern.cap; ++k) {
                            if (f->s->intern.slots[k] == nm) {
                                overlap++;
                                break;
                            }
                        }
                    }
                }
            }
        }
        if (j_gc_object_count(f->s) != reg_held + interned - overlap) {
            fprintf(stderr,
                    "hbi fixture leak: objects=%lu registry-held=%lu "
                    "interned=%lu overlap=%lu\n",
                    (unsigned long)j_gc_object_count(f->s),
                    (unsigned long)reg_held, (unsigned long)interned,
                    (unsigned long)overlap);
        }
        CHECK(j_gc_object_count(f->s) == reg_held + interned - overlap);
    }
    j_rt_free(f->s);
}

/* Run the runner against a fixture module: the fixture path becomes the
 * runner's FIRST argument (the module); args[] follow it — do not repeat
 * the module path inside args[] (vmri_run_fixture precedent). */
static HBI_MAYBE_UNUSED void hbi_run_fixture(const HbiFixture* f,
                                             const char* const* args,
                                             size_t nargs,
                                             unsigned timeout_ms,
                                             HbiRun* r) {
    const char* argv[66];
    size_t i;
    CHECK(nargs + 1 <= 64);
    argv[0] = f->path;
    for (i = 0; i < nargs; ++i) {
        argv[i + 1] = args[i];
    }
    hbi_run_vm(argv, nargs + 1, NULL, timeout_ms, r);
}

/* Binding handle lookup through the frozen registry API. */
static HBI_MAYBE_UNUSED JValue hbi_builtin(JState* s, const char* name) {
    JValue v = j_host_builtin(s, name, strlen(name));
    CHECK(v.tag == JV_FUNCTION);
    return v;
}

/* ---- Crafted images with independently recomputed checksums ---------------
 * The .jbc container framing (32-byte header, tag|u32 body_len|body records,
 * trailing FNV-1a 64 checksum when flags bit0 = 1) is frozen by RN-I-B and
 * carried over unchanged by RN-J 3.1; RN-J only widens the accepted header
 * version set to {1, 2} and adds the 0x0C/0x0D records (u32 name_ref body).
 * This suite builds its violation corpora from that frozen grammar. */

static HBI_MAYBE_UNUSED uint64_t hbi_fnv1a(const unsigned char* p, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    size_t i;
    for (i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

typedef struct HbiBuf {
    unsigned char* data;
    size_t len;
    size_t cap;
} HbiBuf;

static HBI_MAYBE_UNUSED void hbi_buf_put(HbiBuf* b, const void* bytes,
                                         size_t n) {
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->len + n) nc *= 2;
        b->data = (unsigned char*)realloc(b->data, nc);
        CHECK(b->data != NULL);
        b->cap = nc;
    }
    memcpy(b->data + b->len, bytes, n);
    b->len += n;
}

static HBI_MAYBE_UNUSED void hbi_buf_u8(HbiBuf* b, unsigned char v) {
    hbi_buf_put(b, &v, 1);
}

static HBI_MAYBE_UNUSED void hbi_buf_u32(HbiBuf* b, uint32_t v) {
    unsigned char raw[4];
    raw[0] = (unsigned char)(v & 0xFFu);
    raw[1] = (unsigned char)((v >> 8) & 0xFFu);
    raw[2] = (unsigned char)((v >> 16) & 0xFFu);
    raw[3] = (unsigned char)((v >> 24) & 0xFFu);
    hbi_buf_put(b, raw, 4);
}

/* One framed pool record: tag | u32 body_len | body. */
static HBI_MAYBE_UNUSED void hbi_rec(HbiBuf* b, unsigned char tag,
                                     const unsigned char* body,
                                     uint32_t body_len) {
    hbi_buf_u8(b, tag);
    hbi_buf_u32(b, body_len);
    if (body_len > 0) {
        hbi_buf_put(b, body, body_len);
    }
}

static void HBI_MAYBE_UNUSED hbi_write_raw(const char* path,
                                           const char* bytes, size_t len) {
#if defined(_WIN32)
    {
        int wn = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
        wchar_t* w;
        FILE* fp;
        CHECK(wn > 0);
        w = (wchar_t*)malloc((size_t)wn * sizeof(wchar_t));
        CHECK(w != NULL);
        CHECK(MultiByteToWideChar(CP_UTF8, 0, path, -1, w, wn) == wn);
        fp = _wfopen(w, L"wb");
        free(w);
        CHECK(fp != NULL);
#else
    FILE* fp = fopen(path, "wb");
    CHECK(fp != NULL);
#endif
    if (len > 0) {
        CHECK(fwrite(bytes, 1, len, fp) == len);
    }
    CHECK(fclose(fp) == 0);
#if defined(_WIN32)
    }
#endif
}

static HBI_MAYBE_UNUSED void hbi_write_empty(const char* path) {
    hbi_write_raw(path, "", 0);
}

/* Write a crafted image: header fields + payload + recomputed checksum. */
static HBI_MAYBE_UNUSED void hbi_write_crafted(const char* path,
                                               uint32_t version, uint32_t flags,
                                               uint32_t pool_count,
                                               uint32_t root_index,
                                               uint32_t reserved24,
                                               uint32_t reserved28,
                                               const HbiBuf* payload,
                                               int append_checksum,
                                               int append_garbage) {
    HbiBuf img;
    unsigned char hdr[32];
    uint64_t sum;
    memset(&img, 0, sizeof img);
    memcpy(hdr, "JADEERBC", 8);
    {
        unsigned char* p = hdr;
        p[8] = (unsigned char)(version & 0xFFu);
        p[9] = (unsigned char)((version >> 8) & 0xFFu);
        p[10] = (unsigned char)((version >> 16) & 0xFFu);
        p[11] = (unsigned char)((version >> 24) & 0xFFu);
        p[12] = (unsigned char)(flags & 0xFFu);
        p[13] = (unsigned char)((flags >> 8) & 0xFFu);
        p[14] = (unsigned char)((flags >> 16) & 0xFFu);
        p[15] = (unsigned char)((flags >> 24) & 0xFFu);
        p[16] = (unsigned char)(pool_count & 0xFFu);
        p[17] = (unsigned char)((pool_count >> 8) & 0xFFu);
        p[18] = (unsigned char)((pool_count >> 16) & 0xFFu);
        p[19] = (unsigned char)((pool_count >> 24) & 0xFFu);
        p[20] = (unsigned char)(root_index & 0xFFu);
        p[21] = (unsigned char)((root_index >> 8) & 0xFFu);
        p[22] = (unsigned char)((root_index >> 16) & 0xFFu);
        p[23] = (unsigned char)((root_index >> 24) & 0xFFu);
        p[24] = (unsigned char)(reserved24 & 0xFFu);
        p[25] = (unsigned char)((reserved24 >> 8) & 0xFFu);
        p[26] = (unsigned char)((reserved24 >> 16) & 0xFFu);
        p[27] = (unsigned char)((reserved24 >> 24) & 0xFFu);
        p[28] = (unsigned char)(reserved28 & 0xFFu);
        p[29] = (unsigned char)((reserved28 >> 8) & 0xFFu);
        p[30] = (unsigned char)((reserved28 >> 16) & 0xFFu);
        p[31] = (unsigned char)((reserved28 >> 24) & 0xFFu);
    }
    hbi_buf_put(&img, hdr, 32);
    if (payload != NULL && payload->len > 0) {
        hbi_buf_put(&img, payload->data, payload->len);
    }
    if (append_checksum) {
        sum = hbi_fnv1a(img.data, img.len);
        hbi_buf_u32(&img, (uint32_t)(sum & 0xFFFFFFFFu));
        hbi_buf_u32(&img, (uint32_t)(sum >> 32));
    }
    if (append_garbage) {
        hbi_buf_put(&img, "GARBAGE!", 8);
    }
    hbi_write_raw(path, (const char*)img.data, img.len);
    free(img.data);
}

/* Header field readers (independent verification of save-side version
 * emission and pool layout). */
static HBI_MAYBE_UNUSED uint32_t hbi_rd_u32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

typedef struct HbiHeader {
    uint32_t version;
    uint32_t flags;
    uint32_t pool_count;
    uint32_t root_index;
    uint32_t reserved24;
    uint32_t reserved28;
} HbiHeader;

static HBI_MAYBE_UNUSED void hbi_read_header(const char* path,
                                             HbiHeader* h) {
    FILE* fp = fopen(path, "rb");
    unsigned char hdr[32];
    CHECK(fp != NULL);
    CHECK(fread(hdr, 1, 32, fp) == 32);
    fclose(fp);
    CHECK(memcmp(hdr, "JADEERBC", 8) == 0);
    h->version = hbi_rd_u32(hdr + 8);
    h->flags = hbi_rd_u32(hdr + 12);
    h->pool_count = hbi_rd_u32(hdr + 16);
    h->root_index = hbi_rd_u32(hdr + 20);
    h->reserved24 = hbi_rd_u32(hdr + 24);
    h->reserved28 = hbi_rd_u32(hdr + 28);
}

/* ---- Pool walker for saved images (record starts by index) ----------------
 * Independent parse of the frozen record framing: sequential tag|len|body
 * walk from offset 32.  Used to white-box the v2 HOST record layout
 * (contract 3.2) without reading any t2 artifact. */
typedef struct HbiImage {
    unsigned char* data;
    size_t len;
    HbiHeader hdr;
    size_t* starts; /* pool_count record start offsets */
} HbiImage;

static HBI_MAYBE_UNUSED void hbi_image_load(const char* path, HbiImage* im) {
    unsigned char* p;
    size_t off;
    uint32_t i;
    hbi_read_file_bytes(path, (char**)&im->data, &im->len);
    CHECK(im->len >= 40);
    memset(&im->hdr, 0, sizeof im->hdr);
    hbi_read_header(path, &im->hdr);
    im->starts = (size_t*)malloc(sizeof(size_t) * im->hdr.pool_count);
    CHECK(im->starts != NULL);
    p = im->data;
    off = 32;
    for (i = 0; i < im->hdr.pool_count; ++i) {
        uint32_t blen;
        CHECK(off + 5 <= im->len);
        im->starts[i] = off;
        blen = hbi_rd_u32(p + off + 1);
        off += 5 + blen;
        CHECK(off <= im->len);
    }
}

static HBI_MAYBE_UNUSED void hbi_image_free(HbiImage* im) {
    free(im->data);
    free(im->starts);
    memset(im, 0, sizeof *im);
}

/* ---- Frequently used program shapes --------------------------------------- */

/* main() { return null; } (v1-compatible baseline program). */
static HBI_MAYBE_UNUSED void hbi_module_ok_main(HbiFixture* f) {
    uint32_t c[1];
    c[0] = hbi_enc(JO_RET, 0);
    hbi_add(f->s, f->mod, hbi_fn(f->s, "main", 0, 0, NULL, 0, c, 1));
}

/* Incremental program builder (consts <= 40, code units <= 96, ex <= 4). */
typedef struct HbiProg {
    JValue consts[40];
    uint32_t code[96];
    JVmExEntry ex[4];
    size_t nc;
    size_t ni;
    size_t nex;
} HbiProg;

static HBI_MAYBE_UNUSED size_t hbi_p_const(HbiProg* p, JValue v) {
    CHECK(p->nc < 40);
    p->consts[p->nc] = v;
    return p->nc++;
}

static HBI_MAYBE_UNUSED void hbi_p_op(HbiProg* p, JOp op, uint32_t operand) {
    CHECK(p->ni < 96);
    p->code[p->ni++] = hbi_enc(op, operand);
}

static HBI_MAYBE_UNUSED void hbi_p_ex(HbiProg* p, uint32_t start,
                                      uint32_t end, uint32_t handler,
                                      JVmExKind kind, uint32_t cls_const) {
    CHECK(p->nex < 4);
    p->ex[p->nex].start = start;
    p->ex[p->nex].end = end;
    p->ex[p->nex].handler = handler;
    p->ex[p->nex].kind = (uint32_t)kind;
    p->ex[p->nex].cls_const = cls_const;
    p->nex++;
}

/* Emit the accumulated program as a module function named `name`. */
static HBI_MAYBE_UNUSED JValue hbi_p_fn(HbiProg* p, HbiFixture* f,
                                        const char* name, size_t arity,
                                        size_t local_count) {
    JValue fn = hbi_fn(f->s, name, arity, local_count, p->consts, p->nc,
                       p->code, p->ni);
    if (p->nex > 0) {
        j_vm_function_set_ex_table(f->s, fn, p->ex, p->nex);
    }
    hbi_add(f->s, f->mod, fn);
    return fn;
}

static HBI_MAYBE_UNUSED void hbi_prog_reset(HbiProg* p) {
    memset(p, 0, sizeof *p);
}

static int hbi_report(const char* name) {
    printf("%-20s OK (%d checks)\n", name, g_checks);
    return 0;
}

#endif /* HBI_CHECK_H */
