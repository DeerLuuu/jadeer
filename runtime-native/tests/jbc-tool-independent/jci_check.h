/* Shared harness for the A2 inspector tool (jadeer-jbc) independent
 * verification suite.
 *
 * Contract: docs/JADEER_JBC_TOOL_CONTRACT.md (frozen 1.0, errata J1/J2/J3).
 * Judgment sources: the contract and the public include/jadeer_rt.h API
 * only.  This suite does not read the t6 self-test (tests/test_jbc_tool.c)
 * or its fixtures, and never modifies src/, include/, tools/, docs/ or the
 * root CMakeLists.txt.
 *
 * Harness design follows this suite family's own t3 precedent
 * (tests/vm-runner-independent/vmri_check.h): CHECK/CHECK_C macros, child
 * processes with file-redirected stdout/stderr capture, process-unique
 * temporary fixtures (pid + serial), public-builder fixture generation.
 * Additions here: crafted-image writing with independently recomputed
 * FNV-1a checksums (frozen RN-I-B format), frozen-header field readers,
 * and a broken-stdout spawn variant for the output-error path. */
#ifndef JCI_CHECK_H
#define JCI_CHECK_H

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

#if defined(__GNUC__) || defined(__clang__)
#define JCI_MAYBE_UNUSED __attribute__((unused))
#else
#define JCI_MAYBE_UNUSED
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

/* ---- Tool path (argv[1] of the test executable), absolutized ---- */

static const char* g_tool = NULL;
static char g_tool_abs[1024];

static void jci_set_tool(int argc, char** argv) {
    if (argc < 2 || argv[1][0] == '\0') {
        fprintf(stderr, "usage: %s <path-to-jadeer-jbc>\n", argv[0]);
        exit(1);
    }
#if defined(_WIN32)
    CHECK(GetFullPathNameA(argv[1], (DWORD)sizeof g_tool_abs, g_tool_abs,
                           NULL) != 0);
#else
    CHECK(realpath(argv[1], g_tool_abs) != NULL);
#endif
    g_tool = g_tool_abs;
}

/* ---- Process-unique temporary file names (pid + serial precedent) ---- */

static unsigned g_serial = 0;

static JCI_MAYBE_UNUSED void jci_temp_name(const char* leaf, char* out, size_t cap) {
    unsigned long pid;
#if defined(_WIN32)
    pid = (unsigned long)GetCurrentProcessId();
#else
    pid = (unsigned long)getpid();
#endif
    g_serial++;
    CHECK(snprintf(out, cap, "jci_%lu_%04u%s", pid, g_serial, leaf) >= 0);
}

/* ---- Frozen diagnostic texts (contract 5 / 9 / 3.3) ---- */

static char g_msg[1600];

static JCI_MAYBE_UNUSED const char* jci_usage_msg(const char* specific) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-jbc: %s\n"
                   "Try 'jadeer-jbc --help' for more information.\n",
                   specific) >= 0);
    return g_msg;
}

static JCI_MAYBE_UNUSED const char* jci_read_msg(const char* path, const char* reason) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-jbc: cannot read '%s': %s\n", path, reason) >= 0);
    return g_msg;
}

static JCI_MAYBE_UNUSED const char* jci_version_msg(const char* path) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-jbc: unsupported .jbc version '%s'\n",
                   path) >= 0);
    return g_msg;
}

/* VM v3-only numbered diagnostic (t3 contract 4.4): used when the magic is
 * JADEERBC and the version field is not 3. */
static JCI_MAYBE_UNUSED const char* jci_version_number_reject_msg(
    const char* path, uint32_t version) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-jbc: %s: unsupported .jbc version %lu "
                   "(this tool reads .jbc v3 only)\n",
                   path, (unsigned long)version) >= 0);
    return g_msg;
}

static JCI_MAYBE_UNUSED const char* jci_invalid_msg(const char* path) {
    CHECK(snprintf(g_msg, sizeof g_msg,
                   "jadeer-jbc: invalid bytecode image '%s'\n", path) >= 0);
    return g_msg;
}

/* validate success line (contract 5). */
static JCI_MAYBE_UNUSED const char* jci_valid_line(const char* path) {
    CHECK(snprintf(g_msg, sizeof g_msg, "valid %s\n", path) >= 0);
    return g_msg;
}

/* ---- Frozen --help / --version texts (A2 3.4 superseded by RN-J S7/S8:
 * first paragraph says "format v3 only", version 0.3.0 -- v3 wording per t9/B3), reconstructed
 * with explicit column arithmetic (description column = 23; the long
 * option wraps onto its own continuation line) ---- */

static char g_help_expected[1600];
static char g_version_expected[32];

static JCI_MAYBE_UNUSED void jci_build_expected_text(void) {
    size_t n = 0;
    size_t cap = sizeof g_help_expected;
    int w;
    w = snprintf(g_help_expected + n, cap - n,
                 "jadeer-jbc <subcommand> <module.jbc> [options]\n"
                 "\n"
                 "Inspect a Jadeer .jbc bytecode image (format v3 only). "
                 "The tool "
                 "never\nexecutes bytecode.\n"
                 "\n"
                 "Subcommands:\n"
                 "  info        Header, pool counts and key module/function/"
                 "class metadata.\n"
                 "  validate    Authoritatively validate the image (loads "
                 "it, never runs it).\n"
                 "  dump        Full pool listing, function disassembly and "
                 "all metadata.\n"
                 "\n"
                 "Options:\n");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-21s%s\n",
                 "--max-depth <n>",
                 "Inline value-view depth cap, 0..1024 (dump only;");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-21s%s\n", "",
                 "default 4).");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-21s%s\n",
                 "--max-items <n>",
                 "Container elements rendered inline, 0..1048576");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-21s%s\n", "",
                 "(dump only; default 8).");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n,
                 "  --max-string <n|unlimited>\n"
                 "                       String bytes rendered (dump only; "
                 "default 64).\n");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-21s%s\n",
                 "--help", "Print this help and exit 0.");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n, "  %-21s%s\n",
                 "--version", "Print the version and exit 0.");
    CHECK(w > 0);
    n += (size_t)w;
    w = snprintf(g_help_expected + n, cap - n,
                 "\n"
                 "Exit codes:\n"
                 "  0 success (validate: image is valid); 1 reserved "
                 "(unused); 2 usage\n"
                 "  error; 3 file or load error; 4 invalid bytecode image; "
                 "5 tool\n"
                 "  internal error (output failure or out of memory).\n");
    CHECK(w > 0);
    n += (size_t)w;
    CHECK(n < cap);
    /* RN-J S7: version bumped to 0.3.0. */
    CHECK(snprintf(g_version_expected, sizeof g_version_expected,
                    "jadeer-jbc 0.3.0\n") >= 0);
}

/* ---- Subprocess capture: stdout bytes, stderr bytes, exit code ---- */

typedef struct JciRun {
    int exit_code;
    int timed_out;
    char* out;
    size_t out_len;
    char* err;
    size_t err_len;
} JciRun;

static JCI_MAYBE_UNUSED void jci_run_free(JciRun* r) {
    free(r->out);
    free(r->err);
    memset(r, 0, sizeof *r);
}

static JCI_MAYBE_UNUSED char* jci_read_file(const char* path, size_t* len_out) {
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

static JCI_MAYBE_UNUSED long jci_file_size(const char* path) {
    FILE* fp;
    long sz;
#if defined(_WIN32)
    {
        /* The path bytes are UTF-8 (frozen key rule); a narrow fopen
         * would decode them through the ANSI code page. */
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
#if defined(_WIN32)
        fprintf(stderr,
                "jci_file_size: cannot open '%s' (GetLastError=%lu)\n",
                path, (unsigned long)GetLastError());
#else
        fprintf(stderr, "jci_file_size: cannot open '%s' (errno=%d)\n",
                path, errno);
#endif
    }
    CHECK(fp != NULL);
    CHECK(fseek(fp, 0, SEEK_END) == 0);
    sz = ftell(fp);
    fclose(fp);
    CHECK(sz >= 0);
    return sz;
}

/* Frozen header field readers (RN-I-B section 2.3 layout). */
static JCI_MAYBE_UNUSED uint32_t jci_rd_u32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static JCI_MAYBE_UNUSED void jci_header_fields(const char* path, uint32_t* pool_count,
                              uint32_t* root_index) {
    FILE* fp = fopen(path, "rb");
    unsigned char hdr[32];
    CHECK(fp != NULL);
    CHECK(fread(hdr, 1, 32, fp) == 32);
    fclose(fp);
    CHECK(memcmp(hdr, "JADEERBC", 8) == 0);
    *pool_count = jci_rd_u32(hdr + 16);
    *root_index = jci_rd_u32(hdr + 20);
}

#if defined(_WIN32)

static JCI_MAYBE_UNUSED wchar_t* jci_to_wide(const char* utf8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    wchar_t* w;
    CHECK(n > 0);
    w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    CHECK(w != NULL);
    CHECK(MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, n) == n);
    return w;
}

/* Canonical CommandLineToArgvW quoting rules (same builder as this suite
 * family's t3 harness). */
static JCI_MAYBE_UNUSED void jci_build_cmdline(const char* const* argv, size_t argc,
                              wchar_t* cmdline, size_t cap) {
    size_t pos = 0;
    size_t i;
    for (i = 0; i < argc; ++i) {
        wchar_t* w = jci_to_wide(argv[i]);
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

/* args[] holds the tool arguments WITHOUT the executable itself.  When
 * break_stdout != 0, the child's stdout is a pipe whose read end no one
 * owns (write-failure path, contract 8.3 / T-JBC-GC-05). */
static JCI_MAYBE_UNUSED void jci_run_ex(const char* const* args, size_t nargs,
                       const char* cwd, unsigned timeout_ms,
                       int break_stdout, JciRun* r) {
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
    argv[0] = g_tool;
    {
        size_t i;
        for (i = 0; i < nargs; ++i) argv[i + 1] = args[i];
    }
    jci_build_cmdline(argv, nargs + 1, cmdline, 16384);
    if (cwd != NULL) {
        wchar_t* w = jci_to_wide(cwd);
        CHECK(wcslen(w) < 2048);
        memcpy(cwd_w, w, (wcslen(w) + 1) * sizeof(wchar_t));
        free(w);
        cwd_use = cwd_w;
    }

    jci_temp_name(".out", out_path, sizeof out_path);
    jci_temp_name(".err", err_path, sizeof err_path);
    {
        wchar_t* err_w = jci_to_wide(err_path);
        memset(&sa, 0, sizeof sa);
        sa.nLength = sizeof sa;
        sa.bInheritHandle = TRUE;

        err_h = CreateFileW(jci_to_wide(err_path), GENERIC_WRITE,
                            FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(err_h != INVALID_HANDLE_VALUE);

        if (break_stdout) {
            /* Pipe with the read end closed in the parent: every child
             * write fails, exercising the frozen output-error path. */
            HANDLE rd = NULL;
            HANDLE wr = NULL;
            CHECK(CreatePipe(&rd, &wr, &sa, 0));
            CHECK(CloseHandle(rd));
            out_h = wr;
        } else {
            wchar_t* out_w = jci_to_wide(out_path);
            out_h = CreateFileW(out_w, GENERIC_WRITE, FILE_SHARE_READ, &sa,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            CHECK(out_h != INVALID_HANDLE_VALUE);
            free(out_w);
        }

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

    if (!break_stdout) {
        r->out = jci_read_file(out_path, &r->out_len);
    }
    r->err = jci_read_file(err_path, &r->err_len);
    if (!break_stdout) {
        CHECK(remove(out_path) == 0);
    }
    CHECK(remove(err_path) == 0);
}

static JCI_MAYBE_UNUSED void jci_run(const char* const* args, size_t nargs, const char* cwd,
                    unsigned timeout_ms, JciRun* r) {
    jci_run_ex(args, nargs, cwd, timeout_ms, 0, r);
}

#else /* POSIX branch: fork/execv with redirected output files */

static JCI_MAYBE_UNUSED void jci_run_ex(const char* const* args, size_t nargs,
                       const char* cwd, unsigned timeout_ms,
                       int break_stdout, JciRun* r) {
    const char* argv[66];
    char out_path[300];
    char err_path[300];
    pid_t pid;
    int status = 0;
    long waited_ms = 0;

    memset(r, 0, sizeof *r);
    CHECK(nargs <= 64);
    argv[0] = g_tool;
    {
        size_t i;
        for (i = 0; i < nargs; ++i) argv[i + 1] = args[i];
    }
    argv[nargs + 1] = NULL;

    jci_temp_name(".out", out_path, sizeof out_path);
    jci_temp_name(".err", err_path, sizeof err_path);

    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        int fe = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        int fo = -1;
        if (fe < 0) _exit(126);
        if (break_stdout) {
            /* Linux-feasible write-failure form: every write to /dev/full
             * fails with ENOSPC (a readerless pipe would kill the child
             * via SIGPIPE before it can report the failure). */
            fo = open("/dev/full", O_WRONLY);
            if (fo < 0) _exit(126);
        } else {
            fo = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fo < 0) _exit(126);
        }
        if (dup2(fo, 1) < 0 || dup2(fe, 2) < 0) _exit(126);
        close(fo);
        close(fe);
        if (cwd != NULL && chdir(cwd) != 0) _exit(126);
        execv(g_tool, (char* const*)argv);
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
        r->exit_code = -1;
    }
    if (!break_stdout) {
        r->out = jci_read_file(out_path, &r->out_len);
    }
    r->err = jci_read_file(err_path, &r->err_len);
    if (!break_stdout) {
        CHECK(remove(out_path) == 0);
    }
    CHECK(remove(err_path) == 0);
}

static JCI_MAYBE_UNUSED void jci_run(const char* const* args, size_t nargs, const char* cwd,
                    unsigned timeout_ms, JciRun* r) {
    jci_run_ex(args, nargs, cwd, timeout_ms, 0, r);
}

#endif

/* ---- Expectations ---- */

static JCI_MAYBE_UNUSED void jci_print_bytes(const char* label, const char* bytes,
                            size_t len) {
    fprintf(stderr, "  %s (%lu bytes):\n", label, (unsigned long)len);
    if (len > 0) {
        fprintf(stderr, "----\n%.*s----\n", (int)(len > 20000 ? 20000 : len),
                bytes);
    }
}

static JCI_MAYBE_UNUSED void jci_expect_full(const JciRun* r, int exit_code,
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
                "jci CASE MISMATCH: timed_out=%d exit expected=%d got=%d\n",
                r->timed_out, exit_code, r->exit_code);
        fprintf(stderr, "  stdout: expected %lu bytes, got %lu\n",
                (unsigned long)out_len, (unsigned long)r->out_len);
        jci_print_bytes("stdout expected", out, out_len);
        jci_print_bytes("stdout actual", r->out, r->out_len);
        fprintf(stderr, "  stderr: expected %lu bytes, got %lu\n",
                (unsigned long)err_len, (unsigned long)r->err_len);
        jci_print_bytes("stderr expected", err, err_len);
        jci_print_bytes("stderr actual", r->err, r->err_len);
        CHECK(0);
        return;
    }
    g_checks++;
}

static JCI_MAYBE_UNUSED void jci_expect_usage(const JciRun* r, const char* specific) {
    jci_expect_full(r, 2, NULL, jci_usage_msg(specific));
}

static JCI_MAYBE_UNUSED void jci_expect_read(const JciRun* r, const char* path,
                            const char* reason) {
    jci_expect_full(r, 3, NULL, jci_read_msg(path, reason));
}

static JCI_MAYBE_UNUSED void jci_expect_version_reject(const JciRun* r, const char* path) {
    jci_expect_full(r, 3, NULL, jci_version_msg(path));
}

static JCI_MAYBE_UNUSED void jci_expect_version_number_reject(
    const JciRun* r, const char* path, uint32_t version) {
    jci_expect_full(r, 3, NULL, jci_version_number_reject_msg(path, version));
}

static JCI_MAYBE_UNUSED void jci_expect_invalid(const JciRun* r, const char* path) {
    jci_expect_full(r, 4, NULL, jci_invalid_msg(path));
}

/* ---- Fixture building over the public builder API ---- */

static JValue JCI_MAYBE_UNUSED jci_str(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JCI_MAYBE_UNUSED uint32_t jci_enc(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue JCI_MAYBE_UNUSED jci_fn(JState* s, const char* name,
                                      size_t arity, size_t local_count,
                                      const JValue* constants,
                                      size_t const_count,
                                      const uint32_t* code,
                                      size_t code_len) {
    JValue nm = jci_str(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static JValue JCI_MAYBE_UNUSED jci_class(JState* s, const char* name,
                                         JValue base) {
    return j_class_new(s, jci_str(s, name), base, NULL, 0);
}

static void JCI_MAYBE_UNUSED jci_add(JState* s, JValue mod, JValue fn) {
    /* Serialization requires the function's home to be the root module. */
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
}

/* ---- Crafted images with independently recomputed checksums ----------
 * The .jbc container framing (magic/version/flags/pool records and the
 * trailing FNV-1a 64 checksum) is frozen by RN-I-B section 2/4, so this
 * suite can build precise violation corpora without touching any t6
 * artifact. */

static JCI_MAYBE_UNUSED uint64_t jci_fnv1a(const unsigned char* p, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    size_t i;
    for (i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

typedef struct JciBuf {
    unsigned char* data;
    size_t len;
    size_t cap;
} JciBuf;

static JCI_MAYBE_UNUSED void jci_buf_put(JciBuf* b, const void* bytes, size_t n) {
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

static JCI_MAYBE_UNUSED void jci_buf_u8(JciBuf* b, unsigned char v) {
    jci_buf_put(b, &v, 1);
}

static JCI_MAYBE_UNUSED void jci_buf_u32(JciBuf* b, uint32_t v) {
    unsigned char raw[4];
    raw[0] = (unsigned char)(v & 0xFFu);
    raw[1] = (unsigned char)((v >> 8) & 0xFFu);
    raw[2] = (unsigned char)((v >> 16) & 0xFFu);
    raw[3] = (unsigned char)((v >> 24) & 0xFFu);
    jci_buf_put(b, raw, 4);
}

/* Write raw bytes (test-side fixture authoring; no runtime involvement). */
static void JCI_MAYBE_UNUSED jci_write_raw(const char* path,
                                           const char* bytes, size_t len) {
    FILE* fp = fopen(path, "wb");
    CHECK(fp != NULL);
    if (len > 0) {
        CHECK(fwrite(bytes, 1, len, fp) == len);
    }
    CHECK(fclose(fp) == 0);
}

static void JCI_MAYBE_UNUSED jci_write_empty(const char* path) {
    jci_write_raw(path, "", 0);
}

/* Build a truncated string-view byte-exactly:
 * quote + <nshown> a's + quote + U+2026 "(+<nrest> bytes)". */
static void JCI_MAYBE_UNUSED jci_a_view(char* buf, size_t cap,
                                        size_t nshown, size_t nrest) {
    size_t p = 0;
    size_t i;
    CHECK(cap > nshown + 32);
    buf[p++] = '"';
    for (i = 0; i < nshown; ++i) buf[p++] = 'a';
    buf[p++] = '"';
    memcpy(buf + p, "\xe2\x80\xa6(+", 5);
    p += 5;
    p += (size_t)snprintf(buf + p, cap - p, "%llu bytes)",
                          (unsigned long long)nrest);
}

/* One framed pool record: tag | u32 body_len | body. */
static JCI_MAYBE_UNUSED void jci_rec(JciBuf* b, unsigned char tag, const unsigned char* body,
                    uint32_t body_len) {
    jci_buf_u8(b, tag);
    jci_buf_u32(b, body_len);
    if (body_len > 0) {
        jci_buf_put(b, body, body_len);
    }
}

/* Write a crafted image: header fields + payload + recomputed checksum. */
static JCI_MAYBE_UNUSED void jci_write_crafted(const char* path, uint32_t version,
                              uint32_t flags, uint32_t pool_count,
                              uint32_t root_index, uint32_t reserved24,
                              uint32_t reserved28, const JciBuf* payload,
                              int append_checksum, int append_garbage) {
    JciBuf img;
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
    jci_buf_put(&img, hdr, 32);
    if (payload != NULL && payload->len > 0) {
        jci_buf_put(&img, payload->data, payload->len);
    }
    if (append_checksum) {
        sum = jci_fnv1a(img.data, img.len);
        jci_buf_u32(&img, (uint32_t)(sum & 0xFFFFFFFFu));
        jci_buf_u32(&img, (uint32_t)(sum >> 32));
    }
    if (append_garbage) {
        jci_buf_put(&img, "GARBAGE!", 8);
    }
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        CHECK(j_fs_write_file(s, path, strlen(path), (const char*)img.data,
                              img.len) == JR_OK);
        j_rt_free(s);
    }
    free(img.data);
}

/* ---- Canonical rich fixture (T-JBC-P-04/05/06/11/12 basis) ------------
 * Pool layout derived independently from the frozen RN-I-B deterministic
 * save order (post-order DFS from the module; scalars occupy inline
 * slots at their position in the parent child list):
 *   #0 "app" #1 "main" #2 "Shape" #3 "w" #4 "h" #5 "area" #6 "area_impl"
 *   #7 fn area_impl #8 "count" #9 class Shape #10 float 2.5
 *   #11 "hello\nworld" #12 bigint 12345678901234567890 #13 array len=2
 *   #14 bigint 7 #15 tuple len=1 #16 dict entries=1 #17 set keys=1
 *   #18 "ValueError" #19 class ValueError #20 "boom" #21 "LeafErr"
 *   #22 class LeafErr #23 throwable leaf #24 throwable top #25 bigint 42
 *   #26 "deep" #27 object #28 null #29 bool true #30 float NaN
 *   #31 float -0.0 #32 fn main #33 "helper" #34 fn helper #35 "sup"
 *   #36 "Der" #37 "Base" #38 "orig" #39 class Base #40 "extra"
 *   #41 class Der #42 fn sup #43 "counter" #44 module [root]  (pool=45) */

static JValue JCI_MAYBE_UNUSED jci_big(JState* s, const char* text) {
    JValue v;
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JCI_MAYBE_UNUSED JValue jci_float_from_bits(uint64_t bits) {
    double d;
    memcpy(&d, &bits, sizeof d);
    return j_value_float(d);
}

typedef struct JciCanonical {
    JState* s;
    JValue mod;
    size_t mark;
    char path[300];
} JciCanonical;

static JCI_MAYBE_UNUSED void jci_canonical_begin(JciCanonical* c) {
    c->s = j_rt_new();
    CHECK(c->s != NULL);
    c->mark = j_root_mark(c->s);
    c->mod = j_vm_module_new(c->s, jci_str(c->s, "app"));
    j_root_push(c->s, &c->mod);
    jci_temp_name("_canon.jbc", c->path, sizeof c->path);
}

static JCI_MAYBE_UNUSED void jci_canonical_write(const JciCanonical* c) {
    JResult sr = j_bc_save_file(c->s, c->mod, c->path, strlen(c->path));
    if (sr != JR_OK) {
        fprintf(stderr, "jci canonical save failed: path=%s result=%d\n",
                c->path, (int)sr);
    }
    CHECK(sr == JR_OK);
}

static JCI_MAYBE_UNUSED void jci_canonical_end(JciCanonical* c) {
    remove(c->path);
    j_root_restore(c->s, c->mark);
    j_gc_collect(c->s);
    CHECK(j_gc_object_count(c->s) == jadeer_v3_interned_count(c->s));
    j_rt_free(c->s);
}

static JCI_MAYBE_UNUSED void jci_canonical_build(JciCanonical* c) {
    JState* s = c->s;
    JValue shape;
    JValue s_h;
    JValue b_big;
    JValue arr;
    JValue tup1;
    JValue dict1;
    JValue set1;
    JValue ve_cls;
    JValue le_cls;
    JValue leaf;
    JValue top;
    JValue inst;
    JValue base_cls;
    JValue der_cls;
    JValue fn_main;
    JValue fn_helper;
    JValue fn_sup;
    JValue fn_area;
    JValue k_main[14];
    uint32_t c_main[16];
    JValue k_helper[1];
    uint32_t c_helper[16];
    JVmExEntry helper_ex[2];
    JValue k_sup[1];
    uint32_t c_sup[6];
    JValue nan_v;
    JValue negzero;
    JValue f25;

    s_h = jci_str(s, "hello\nworld");
    j_root_push(s, &s_h);
    b_big = jci_big(s, "12345678901234567890");
    j_root_push(s, &b_big);

    arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, s_h);
    j_array_push(s, arr, b_big);

    {
        JValue item = jci_big(s, "7");
        j_root_push(s, &item);
        tup1 = j_tuple_new(s, &item, 1);
        j_root_push(s, &tup1);
    }
    dict1 = j_dict_new(s);
    j_root_push(s, &dict1);
    {
        bool inserted = false;
        CHECK(j_dict_put(s, dict1, s_h, b_big, &inserted) == JR_OK);
        CHECK(inserted);
    }
    set1 = j_set_new(s);
    j_root_push(s, &set1);
    {
        bool inserted = false;
        CHECK(j_set_add(s, set1, s_h, &inserted) == JR_OK);
        CHECK(inserted);
    }

    ve_cls = jci_class(s, "ValueError", j_value_null());
    j_root_push(s, &ve_cls);
    le_cls = jci_class(s, "LeafErr", j_value_null());
    j_root_push(s, &le_cls);
    leaf = j_throwable_new(s, le_cls, j_value_null(), j_value_null());
    j_root_push(s, &leaf);
    top = j_throwable_new(s, ve_cls, jci_str(s, "boom"), leaf);
    j_root_push(s, &top);

    {
        JValue fields[2];
        fields[0] = jci_str(s, "w");
        fields[1] = jci_str(s, "h");
        shape = j_class_new(s, jci_str(s, "Shape"), j_value_null(), fields, 2);
        j_root_push(s, &shape);
    }

    inst = j_object_new(s, shape);
    j_root_push(s, &inst);
    j_object_set(s, inst, 0, jci_big(s, "42"));
    j_object_set(s, inst, 1, jci_str(s, "deep"));

    {
        JValue fields[1];
        fields[0] = jci_str(s, "orig");
        base_cls = j_class_new(s, jci_str(s, "Base"), j_value_null(),
                               fields, 1);
    }
    j_root_push(s, &base_cls);
    {
        JValue fields[1];
        fields[0] = jci_str(s, "extra");
        der_cls = j_class_new(s, jci_str(s, "Der"), base_cls, fields, 1);
    }
    j_root_push(s, &der_cls);

    {
        uint32_t area_code[1];
        area_code[0] = jci_enc(JO_RET, 0);
        fn_area = jci_fn(s, "area_impl", 0, 0, NULL, 0, area_code, 1);
        j_root_push(s, &fn_area);
        /* Serialization requires every emitted function's home to be the
         * root module — including method-table functions that are never
         * registered in the module function list. */
        j_vm_function_set_home(s, fn_area, c->mod);
    }
    {
        /* Wire the class metadata after the method fn exists. */
        JValue mnames[1];
        JValue mfns[1];
        JValue snames[1];
        mnames[0] = jci_str(s, "area");
        mfns[0] = fn_area;
        snames[0] = jci_str(s, "count");
        j_class_set_method_table(s, shape, mnames, mfns, 1);
        j_class_set_static_table(s, shape, snames, 1);
    }

    f25 = jci_float_from_bits(UINT64_C(0x4004000000000000)); /* 2.5 */
    nan_v = jci_float_from_bits(UINT64_C(0x7ff8000000000000));
    negzero = jci_float_from_bits(UINT64_C(0x8000000000000000));

    /* main: consts [#9 Shape, #10 2.5, #11 s_h, #12 b_big, #13 arr,
     * #15 tup1, #16 dict1, #17 set1, #24 top, #27 inst, null, true,
     * NaN, -0.0]; code covers const-slot annotations + counting. */
    k_main[0] = shape;
    k_main[1] = f25;
    k_main[2] = s_h;
    k_main[3] = b_big;
    k_main[4] = arr;
    k_main[5] = tup1;
    k_main[6] = dict1;
    k_main[7] = set1;
    k_main[8] = top;
    k_main[9] = inst;
    k_main[10] = j_value_null();
    k_main[11] = j_value_bool(true);
    k_main[12] = nan_v;
    k_main[13] = negzero;
    c_main[0] = jci_enc(JO_LOAD_CONST, 0);
    c_main[1] = jci_enc(JO_LOAD_CONST, 1);
    c_main[2] = jci_enc(JO_LOAD_CONST, 2);
    c_main[3] = jci_enc(JO_LOAD_CONST, 3);
    c_main[4] = jci_enc(JO_LOAD_CONST, 4);
    c_main[5] = jci_enc(JO_LOAD_CONST, 5);
    c_main[6] = jci_enc(JO_LOAD_CONST, 6);
    c_main[7] = jci_enc(JO_LOAD_CONST, 7);
    c_main[8] = jci_enc(JO_LOAD_CONST, 8);
    c_main[9] = jci_enc(JO_LOAD_CONST, 9);
    c_main[10] = jci_enc(JO_LOAD_CONST, 10);
    c_main[11] = jci_enc(JO_LOAD_CONST, 11);
    c_main[12] = jci_enc(JO_LOAD_CONST, 12);
    c_main[13] = jci_enc(JO_LOAD_CONST, 13);
    c_main[14] = jci_enc(JO_CALL_TUPLE, 1);
    c_main[15] = jci_enc(JO_RET, 0);
    fn_main = jci_fn(s, "main", 0, 0, k_main, 14, c_main, 16);
    jci_add(s, c->mod, fn_main);

    /* helper: variadic arity 2, locals 3, lines, ex (except + finally). */
    k_helper[0] = shape;
    c_helper[0] = jci_enc(JO_LOAD_LOCAL, 0);
    c_helper[1] = jci_enc(JO_STORE_LOCAL, 2);
    c_helper[2] = jci_enc(JO_LOAD_LOCAL, 1);
    c_helper[3] = jci_enc(JO_JUMP, 6);
    c_helper[4] = jci_enc(JO_JUMP_IF_FALSE, 8);
    c_helper[5] = jci_enc(JO_JUMP_IF_TRUE, 3);
    c_helper[6] = jci_enc(JO_GET_FIELD, 0);
    c_helper[7] = jci_enc(JO_SET_FIELD, 1);
    c_helper[8] = jci_enc(JO_GET_STATIC, 0);
    c_helper[9] = jci_enc(JO_SET_STATIC, 1);
    c_helper[10] = jci_enc(JO_GET_GLOBAL, 0);
    c_helper[11] = jci_enc(JO_SET_GLOBAL, 1);
    c_helper[12] = jci_enc(JO_CALL, 3);
    c_helper[13] = jci_enc(JO_NEW_TUPLE, 2);
    c_helper[14] = jci_enc(JO_LOAD_CONST, 0);
    c_helper[15] = jci_enc(JO_RET, 0);
    fn_helper = jci_fn(s, "helper", 2, 3, k_helper, 1, c_helper, 16);
    {
        uint32_t lines[16];
        size_t i;
        for (i = 0; i < 16; ++i) {
            lines[i] = (i < 2) ? 7 : (i < 4) ? 0 : (i < 7) ? 3
                                      : (i < 12) ? 9 : 12;
        }
        j_vm_function_set_line_table(s, fn_helper, lines);
    }
    helper_ex[0].start = 0;
    helper_ex[0].end = 13;
    helper_ex[0].handler = 15;
    helper_ex[0].kind = (uint32_t)JVX_EXCEPT;
    helper_ex[0].cls_const = 0;
    helper_ex[1].start = 0;
    helper_ex[1].end = 16;
    helper_ex[1].handler = 15;
    helper_ex[1].kind = (uint32_t)JVX_FINALLY;
    helper_ex[1].cls_const = 0;
    j_vm_function_set_ex_table(s, fn_helper, helper_ex, 2);
    j_vm_function_set_variadic(s, fn_helper);
    jci_add(s, c->mod, fn_helper);

    /* sup: arity 1, locals 2, consts [Der], super target Base. */
    k_sup[0] = der_cls;
    c_sup[0] = jci_enc(JO_LOAD_LOCAL, 0);
    c_sup[1] = jci_enc(JO_LOAD_LOCAL, 1);
    c_sup[2] = jci_enc(JO_STORE_LOCAL, 1);
    c_sup[3] = jci_enc(JO_LOAD_SUPER, 0);
    c_sup[4] = jci_enc(JO_CALL, 1);
    c_sup[5] = jci_enc(JO_RET, 0);
    fn_sup = jci_fn(s, "sup", 1, 2, k_sup, 1, c_sup, 6);
    j_vm_function_set_super_target(s, fn_sup, base_cls);
    jci_add(s, c->mod, fn_sup);

    j_vm_module_add_global(s, c->mod, jci_str(s, "counter"),
                           &(size_t){0});
}

int JCI_MAYBE_UNUSED jci_report(const char* name) {
    printf("%-20s OK (%d checks)\n", name, g_checks);
    return 0;
}

#endif /* JCI_CHECK_H */
