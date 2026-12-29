/* Self-tests for the A2 `.jbc` inspection tool `jadeer-jbc`.
 *
 * Contract: docs/JADEER_JBC_TOOL_CONTRACT.md (version 1.0).
 *
 * Every fixture is a real .jbc image built at run time through the public
 * builder/serializer API and saved to a process-unique temporary file.
 * Malformed images are produced by mutating/truncating saved bytes.  Every
 * assertion is made on the observable CLI surface of a child process: exit
 * code, stdout bytes and stderr bytes. */
#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS 1
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "runtime_internal.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <wchar.h>
#else
#include <fcntl.h>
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

/* remove()/unlink for UTF-8 paths (Windows narrow paths are ANSI). */
static void remove_path_utf8(const char* path) {
#if defined(_WIN32)
    wchar_t wpath[4100];
    int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 4100);
    if (n > 0) {
        (void)DeleteFileW(wpath);
    }
#else
    (void)remove(path);
#endif
}

static void cleanup_temp_paths(void) {
    size_t i;
    for (i = 0; i < g_tmp_file_count; ++i) {
        remove_path_utf8(g_tmp_files[i]);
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
    int n = snprintf(out, cap, "jadeer_jbc_t_%ld_%u%s", test_process_id(),
                     counter++, suffix);
    CHECK(n > 0 && (size_t)n < cap);
    remember_temp_file(out);
}

/* Process-unique absolute directory (pid + counter), registered for removal. */
static void temp_dir_path(char* out, size_t cap) {
    static unsigned counter = 0;
    int n = snprintf(out, cap, "%s/jadeer_jbc_d_%ld_%u", g_workdir,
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
/* Child-process harness: run the tool, capture stdout/stderr/exit           */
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

/* CommandLineToArgvW / MSVC CRT quoting rules. */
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

/* Core spawn.  `stdout_readonly` opens the child's stdout as a read-only
 * handle so that every write fails (used for the output-error test). */
static RunResult run_cli_v_ex(const char* cwd, const char* const* args,
                              int nargs, bool stdout_readonly) {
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
                         L"%lsjadeer_jbc_cap_%lu_%u_out", temp_dir,
                         (unsigned long)GetCurrentProcessId(),
                         capture_counter++);
        CHECK(w > 0 && w < 1024);
        w = swprintf(err_path, 1024u, L"%lsjadeer_jbc_cap_%lu_%u_err",
                     temp_dir, (unsigned long)GetCurrentProcessId(),
                     capture_counter++);
        CHECK(w > 0 && w < 1024);
    }

    sa.nLength = (DWORD)sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    h_out = CreateFileW(out_path,
                        stdout_readonly ? GENERIC_READ
                                        : (GENERIC_READ | GENERIC_WRITE),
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

static RunResult run_cli_v(const char* cwd, const char* const* args,
                           int nargs) {
    return run_cli_v_ex(cwd, args, nargs, false);
}

/* Child stdout is a read-only handle: every write/fflush must fail. */
static RunResult run_cli_bad_stdout(const char* const* args, int nargs) {
    return run_cli_v_ex(NULL, args, nargs, true);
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
    char tmp_out[] = "/tmp/jadeer_jbc_out_XXXXXX";
    char tmp_err[] = "/tmp/jadeer_jbc_err_XXXXXX";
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

/* stdout is a read-only fd: every write/fflush fails. */
static RunResult run_cli_bad_stdout(const char* const* args, int nargs) {
    RunResult r;
    char tmp_err[] = "/tmp/jadeer_jbc_err_XXXXXX";
    int fd_err;
    int fd_ro;
    char* av[84];
    pid_t pid;
    int status = 0;
    int i;

    r.exit_code = -1;
    r.out = NULL;
    r.out_len = 0;
    r.err = NULL;
    r.err_len = 0;
    fd_err = mkstemp(tmp_err);
    CHECK(fd_err >= 0);
    CHECK(nargs <= 80);
    av[0] = (char*)g_runner;
    for (i = 0; i < nargs; ++i) {
        av[i + 1] = (char*)args[i];
    }
    av[nargs + 1] = NULL;
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        fd_ro = open("/dev/null", O_RDONLY);
        if (fd_ro < 0) {
            _exit(127);
        }
        if (dup2(fd_ro, STDOUT_FILENO) < 0) {
            _exit(127);
        }
        if (dup2(fd_err, STDERR_FILENO) < 0) {
            _exit(127);
        }
        close(fd_ro);
        close(fd_err);
        execv(g_runner, av);
        _exit(127);
    }
    CHECK(waitpid(pid, &status, 0) == pid);
    if (WIFEXITED(status)) {
        r.exit_code = WEXITSTATUS(status);
    }
    r.err = read_all_from_fd(fd_err, &r.err_len);
    r.out = (char*)malloc(1u);
    CHECK(r.out != NULL);
    r.out[0] = '\0';
    r.out_len = 0;
    close(fd_err);
    (void)unlink(tmp_err);
    return r;
}

#endif /* _WIN32 */

/* Variadic convenience wrapper: arguments are terminated by NULL. */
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
    for (i = 0; i < len && i < 800; ++i) {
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
    if (len > 800) {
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
        size_t i;
        fprintf(stderr, "stdout mismatch: got %zu bytes, want %zu bytes\n",
                r->out_len, want_len);
        for (i = 0;
             i < r->out_len && i < want_len && r->out[i] == want[i]; ++i) {
        }
        fprintf(stderr, "  first difference at byte %zu\n", i);
        print_escaped("got stdout", r->out, r->out_len);
        print_escaped("want stdout", want, want_len);
        CHECK(false);
    }
}

static void expect_stdout_text(const RunResult* r, const char* want) {
    expect_stdout_bytes(r, want, strlen(want));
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

/* Failure: expected exit code, stdout empty, exact stderr text. */
static void expect_err_exit(const RunResult* r, int code, const char* want) {
    expect_exit_code(r, code);
    expect_stdout_bytes(r, "", 0);
    expect_stderr_text(r, want);
}

/* Substring assertion (stdout contains `needle`, raw bytes). */
static void expect_stdout_contains(const RunResult* r, const char* needle) {
    size_t nlen = strlen(needle);
    size_t i;
    bool found = false;
    if (nlen == 0) {
        found = true;
    } else if (r->out_len >= nlen) {
        for (i = 0; i + nlen <= r->out_len; ++i) {
            if (memcmp(r->out + i, needle, nlen) == 0) {
                found = true;
                break;
            }
        }
    }
    if (!found) {
        fprintf(stderr, "stdout does not contain expected text: %s\n", needle);
        print_escaped("stdout", r->out, r->out_len);
        CHECK(false);
    }
}

/* Count non-overlapping occurrences of `needle` in stdout. */
static size_t count_stdout_occurrences(const RunResult* r, const char* needle) {
    size_t nlen = strlen(needle);
    size_t i;
    size_t count = 0;
    if (nlen == 0) {
        return 0;
    }
    for (i = 0; i + nlen <= r->out_len;) {
        if (memcmp(r->out + i, needle, nlen) == 0) {
            count += 1;
            i += nlen;
        } else {
            i += 1;
        }
    }
    return count;
}

static void expect_usage_specific(const RunResult* r, const char* specific) {
    char want[4096];
    int n = snprintf(
        want, sizeof want,
        "jadeer-jbc: %s\nTry 'jadeer-jbc --help' for more information.\n",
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

static JValue mk_strn(JState* s, const char* text, size_t len) {
    JValue v;
    CHECK(j_string_new(s, text, len, &v) == JR_OK);
    return v;
}

static JValue mk_class(JState* s, const char* name, JValue base) {
    /* Host rooting discipline (JADEER_AUTO_GC_CONTRACT GC-S-1/S-3): the
     * caller's base handle and the fresh name must survive the
     * j_string_new / j_class_new safe points.  The caller must root the
     * returned handle before its next allocation. */
    size_t mark = j_root_mark(s);
    JValue name_value;
    JValue result;
    j_root_push(s, &base);
    name_value = mk_str(s, name);
    j_root_push(s, &name_value);
    result = j_class_new(s, name_value, base, NULL, 0);
    j_root_restore(s, mark);
    return result;
}

static JValue mk_big(JState* s, const char* text) {
    JValue v;
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue mk_fn(JState* s, const char* name, size_t arity, size_t locals,
                    const JValue* constants, size_t nconst,
                    const uint32_t* code, size_t code_len) {
    /* Root the caller's constant slots across the name allocation safe
     * point; j_vm_function_new re-roots them for its own collection. */
    size_t mark = j_root_mark(s);
    size_t ci;
    JValue name_value;
    JValue fn;
    for (ci = 0; ci < nconst; ++ci) {
        j_root_push(s, (JValue*)&constants[ci]);
    }
    name_value = mk_str(s, name);
    j_root_push(s, &name_value);
    CHECK(j_vm_function_new(s, name_value, arity, locals, constants, nconst,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    j_root_restore(s, mark);
    return fn;
}

static void register_fn(JState* s, JValue mod, JValue fn) {
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
}

static JValue build_simple_module(JState* s, const char* module_name,
                                  const char* fn_name) {
    size_t mark = j_root_mark(s);
    JValue mod = j_vm_module_new(s, mk_str(s, module_name));
    uint32_t code[2];
    code[0] = j_vm_encode_op(JO_LOAD_NULL, 0);
    code[1] = j_vm_encode_op(JO_RET, 0);
    j_root_push(s, &mod);
    register_fn(s, mod, mk_fn(s, fn_name, 0, 0, NULL, 0, code, 2));
    j_root_restore(s, mark);
    return mod;
}

static void save_mod_file(JState* s, JValue mod, const char* path) {
    CHECK(j_bc_save_file(s, mod, path, strlen(path)) == JR_OK);
}

/* ======================================================================== */
/* Canonical fixture (P-04 info / P-05 dump): all tags, annotations, tables */
/* ======================================================================== */

static JValue build_canonical_module(JState* s) {
    /* Host rooting discipline (JADEER_AUTO_GC_CONTRACT GC-S-1/S-3): every
     * fixture handle is rooted immediately after it is created, because
     * nearly every constructor below is an allocation safe point.  The
     * root stack unwinds before the module handle is returned. */
    size_t mark = j_root_mark(s);
    JValue mod = j_vm_module_new(s, mk_str(s, "app"));
    JValue iface;
    JValue base;
    JValue derived;
    JValue err;
    JValue base_fields[2];
    JValue trait_names[2];
    JValue static_names[2];
    JValue iface_list[1];
    JValue area_name;
    JValue area_impl;
    JValue area_fns[1];
    JValue helper;
    JValue main_fn;
    JValue str_hello;
    JValue big_val;
    JValue arr;
    JValue tup;
    JValue dict;
    JValue set;
    JValue throwable_error;
    JValue obj;
    JValue main_consts[12];
    JValue helper_consts[3];
    uint32_t main_code[29];
    uint32_t helper_code[10];
    uint32_t helper_lines[10];
    JVmExEntry helper_ex[3];
    size_t slot = 0;
    bool inserted = false;

    j_root_push(s, &mod);

    /* Classes: Iface (interface), Base (abstract + traits + statics +
     * methods), Derived (inherits Base, one own field), Err. */
    iface = mk_class(s, "Iface", j_value_null());
    j_root_push(s, &iface);
    j_class_set_interface(s, iface);

    base_fields[0] = mk_str(s, "x");
    base_fields[1] = mk_str(s, "y");
    j_root_push(s, &base_fields[0]);
    j_root_push(s, &base_fields[1]);
    base = j_class_new(s, mk_str(s, "Base"), j_value_null(), base_fields, 2);
    j_root_push(s, &base);
    j_class_set_abstract(s, base);
    trait_names[0] = mk_str(s, "T1");
    trait_names[1] = mk_str(s, "T2");
    j_root_push(s, &trait_names[0]);
    j_root_push(s, &trait_names[1]);
    j_class_set_trait_names(s, base, trait_names, 2);
    iface_list[0] = iface;
    j_class_set_interfaces(s, base, iface_list, 1);
    static_names[0] = mk_str(s, "count");
    static_names[1] = mk_str(s, "max");
    j_root_push(s, &static_names[0]);
    j_root_push(s, &static_names[1]);
    j_class_set_static_table(s, base, static_names, 2);

    /* area_impl: reachable only through Base's method table. */
    {
        JValue area_nm = mk_str(s, "area_impl");
        JValue area_handle;
        uint32_t area_code[2];
        j_root_push(s, &area_nm);
        area_code[0] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        area_code[1] = j_vm_encode_op(JO_RET, 0);
        CHECK(j_vm_function_new(s, area_nm, 1, 1, NULL, 0, area_code, 2,
                                &area_handle) == JR_OK);
        area_impl = area_handle;
    }
    j_root_push(s, &area_impl);
    j_vm_function_set_home(s, area_impl, mod);
    area_name = mk_str(s, "area");
    j_root_push(s, &area_name);
    area_fns[0] = area_impl;
    j_class_set_method_table(s, base, &area_name, area_fns, 1);

    {
        JValue derived_fields[1];
        derived_fields[0] = mk_str(s, "z");
        j_root_push(s, &derived_fields[0]);
        derived = j_class_new(s, mk_str(s, "Derived"), base, derived_fields, 1);
    }
    j_root_push(s, &derived);
    err = mk_class(s, "Err", j_value_null());
    j_root_push(s, &err);

    /* Globals (registration order = index order). */
    j_vm_module_add_global(s, mod, mk_str(s, "counter"), &slot);
    CHECK(slot == 0);
    j_vm_module_add_global(s, mod, mk_str(s, "flag"), &slot);
    CHECK(slot == 1);

    /* Values used by main's constant pool. */
    str_hello = mk_str(s, "hello\nworld");
    j_root_push(s, &str_hello);
    big_val = mk_big(s, "12345678901234567890");
    j_root_push(s, &big_val);
    arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, str_hello);
    j_array_push(s, arr, big_val);
    {
        JValue tup_items[2];
        tup_items[0] = j_value_bool(true);
        tup_items[1] = j_value_null();
        tup = j_tuple_new(s, tup_items, 2);
    }
    j_root_push(s, &tup);
    dict = j_dict_new(s);
    j_root_push(s, &dict);
    CHECK(j_dict_put(s, dict, mk_str(s, "a"), big_val, &inserted) == JR_OK);
    CHECK(j_dict_put(s, dict, mk_str(s, "b"), j_value_bool(true),
                     &inserted) == JR_OK);
    set = j_set_new(s);
    j_root_push(s, &set);
    CHECK(j_set_add(s, set, str_hello, &inserted) == JR_OK);
    CHECK(j_set_add(s, set, mk_str(s, "z"), &inserted) == JR_OK);
    throwable_error =
        j_throwable_new(s, err, mk_str(s, "bad"), j_value_null());
    j_root_push(s, &throwable_error);
    obj = j_object_new(s, derived);
    j_root_push(s, &obj);
    j_object_set(s, obj, 0, j_bigint_from_i64(s, 1));
    j_object_set(s, obj, 1, mk_str(s, "two"));
    j_object_set(s, obj, 2, j_value_null());

    main_consts[0] = j_value_null();
    main_consts[1] = j_value_bool(true);
    main_consts[2] = j_value_float(3.5);
    main_consts[3] = big_val;
    main_consts[4] = str_hello;
    main_consts[5] = arr;
    main_consts[6] = tup;
    main_consts[7] = dict;
    main_consts[8] = set;
    main_consts[9] = derived;
    main_consts[10] = throwable_error;
    main_consts[11] = obj;

    /* Every annotated operand category appears here; all operands are within
     * the function's declared limits so the image passes validation. */
    main_code[0] = j_vm_encode_op(JO_LOAD_CONST, 4);
    main_code[1] = j_vm_encode_op(JO_STORE_LOCAL, 0);
    main_code[2] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
    main_code[3] = j_vm_encode_op(JO_JUMP_IF_FALSE, 5);
    main_code[4] = j_vm_encode_op(JO_NOP, 0);
    main_code[5] = j_vm_encode_op(JO_LOAD_CONST, 1);
    main_code[6] = j_vm_encode_op(JO_JUMP, 8);
    main_code[7] = j_vm_encode_op(JO_POP, 0);
    main_code[8] = j_vm_encode_op(JO_LOAD_CONST, 2);
    main_code[9] = j_vm_encode_op(JO_LOAD_LOCAL, 1);
    main_code[10] = j_vm_encode_op(JO_JUMP_IF_TRUE, 12);
    main_code[11] = j_vm_encode_op(JO_NOP, 0);
    main_code[12] = j_vm_encode_op(JO_LOAD_CONST, 0);
    main_code[13] = j_vm_encode_op(JO_NEW_OBJECT, 9);
    main_code[14] = j_vm_encode_op(JO_IS_KIND, 9);
    main_code[15] = j_vm_encode_op(JO_HAS_TRAIT, 9);
    main_code[16] = j_vm_encode_op(JO_LOAD_METHOD, 9);
    main_code[17] = j_vm_encode_op(JO_LOAD_SUPER, 9);
    main_code[18] = j_vm_encode_op(JO_CALL, 1);
    main_code[19] = j_vm_encode_op(JO_NEW_TUPLE, 2);
    main_code[20] = j_vm_encode_op(JO_CALL_TUPLE, 1);
    main_code[21] = j_vm_encode_op(JO_GET_FIELD, 0);
    main_code[22] = j_vm_encode_op(JO_SET_FIELD, 1);
    main_code[23] = j_vm_encode_op(JO_GET_STATIC, 0);
    main_code[24] = j_vm_encode_op(JO_SET_STATIC, 1);
    main_code[25] = j_vm_encode_op(JO_GET_GLOBAL, 0);
    main_code[26] = j_vm_encode_op(JO_SET_GLOBAL, 1);
    main_code[27] = j_vm_encode_op(JO_ADD, 0);
    main_code[28] = j_vm_encode_op(JO_RET, 0);
    main_fn = mk_fn(s, "main", 0, 2, main_consts, 12, main_code, 29);
    register_fn(s, mod, main_fn);

    /* helper: arity 1, variadic, line table (with zero runs), super target,
     * except class match + finally + except wildcard. */
    helper_consts[0] = mk_str(s, "helper-const");
    helper_consts[1] = j_value_null();
    helper_consts[2] = err;
    helper_code[0] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
    helper_code[1] = j_vm_encode_op(JO_LOAD_CONST, 0);
    helper_code[2] = j_vm_encode_op(JO_STORE_LOCAL, 1);
    helper_code[3] = j_vm_encode_op(JO_LOAD_LOCAL, 1);
    helper_code[4] = j_vm_encode_op(JO_RET, 0);
    helper_code[5] = j_vm_encode_op(JO_POP, 0);
    helper_code[6] = j_vm_encode_op(JO_LOAD_NULL, 0);
    helper_code[7] = j_vm_encode_op(JO_RET, 0);
    helper_code[8] = j_vm_encode_op(JO_END_FINALLY, 0);
    helper_code[9] = j_vm_encode_op(JO_RET, 0);
    helper_lines[0] = 5;
    helper_lines[1] = 5;
    helper_lines[2] = 5;
    helper_lines[3] = 0;
    helper_lines[4] = 0;
    helper_lines[5] = 8;
    helper_lines[6] = 8;
    helper_lines[7] = 8;
    helper_lines[8] = 8;
    helper_lines[9] = 0;
    helper_ex[0].start = 0;
    helper_ex[0].end = 2;
    helper_ex[0].handler = 5;
    helper_ex[0].kind = (uint32_t)JVX_EXCEPT;
    helper_ex[0].cls_const = 2;
    helper_ex[1].start = 2;
    helper_ex[1].end = 4;
    helper_ex[1].handler = 8;
    helper_ex[1].kind = (uint32_t)JVX_FINALLY;
    helper_ex[1].cls_const = 0;
    helper_ex[2].start = 8;
    helper_ex[2].end = 9;
    helper_ex[2].handler = 6;
    helper_ex[2].kind = (uint32_t)JVX_EXCEPT;
    helper_ex[2].cls_const = 1;
    helper = mk_fn(s, "helper", 1, 2, helper_consts, 3, helper_code, 10);
    j_vm_function_set_variadic(s, helper);
    j_vm_function_set_line_table(s, helper, helper_lines);
    j_vm_function_set_super_target(s, helper, base);
    j_vm_function_set_ex_table(s, helper, helper_ex, 3);
    register_fn(s, mod, helper);

    /* Callers save through j_bc_save (which never allocates GC objects)
     * and then only spawn child processes, so the module may leave the
     * root stack here. */
    j_root_restore(s, mark);
    return mod;
}

/* ======================================================================== */
/* main                                                                      */
/* ======================================================================== */

/* ======================================================================== */
/* Shared test helpers                                                       */
/* ======================================================================== */

static const char k_help_text[] =
    "jadeer-jbc <subcommand> <module.jbc> [options]\n"
    "\n"
    "Inspect a Jadeer .jbc bytecode image (format v3 only). The tool never\n"
    "executes bytecode.\n"
    "\n"
    "Subcommands:\n"
    "  info        Header, pool counts and key module/function/class metadata.\n"
    "  validate    Authoritatively validate the image (loads it, never runs it).\n"
    "  dump        Full pool listing, function disassembly and all metadata.\n"
    "\n"
    "Options:\n"
    "  --max-depth <n>      Inline value-view depth cap, 0..1024 (dump only;\n"
    "                       default 4).\n"
    "  --max-items <n>      Container elements rendered inline, 0..1048576\n"
    "                       (dump only; default 8).\n"
    "  --max-string <n|unlimited>\n"
    "                       String bytes rendered (dump only; default 64).\n"
    "  --help               Print this help and exit 0.\n"
    "  --version            Print the version and exit 0.\n"
    "\n"
    "Exit codes:\n"
    "  0 success (validate: image is valid); 1 reserved (unused); 2 usage\n"
    "  error; 3 file or load error; 4 invalid bytecode image; 5 tool\n"
    "  internal error (output failure or out of memory).\n";

static bool find_bytes(const char* hay, size_t hlen, const char* needle,
                       size_t nlen, size_t* at) {
    size_t i;
    if (nlen == 0) {
        if (at != NULL) {
            *at = 0;
        }
        return true;
    }
    if (nlen > hlen) {
        return false;
    }
    for (i = 0; i + nlen <= hlen; ++i) {
        if (memcmp(hay + i, needle, nlen) == 0) {
            if (at != NULL) {
                *at = i;
            }
            return true;
        }
    }
    return false;
}

static void expect_help(const RunResult* r) {
    expect_exit_code(r, 0);
    expect_stdout_bytes(r, k_help_text, sizeof(k_help_text) - 1u);
    expect_stderr_text(r, "");
}

static void expect_version(const RunResult* r) {
    expect_exit_code(r, 0);
    expect_stdout_bytes(r, "jadeer-jbc 0.3.0\n",
                        sizeof("jadeer-jbc 0.3.0\n") - 1u);
    expect_stderr_text(r, "");
}

/* exit 0, exact stdout text, empty stderr */
static void expect_success_text(const RunResult* r, const char* want) {
    expect_exit_code(r, 0);
    expect_stdout_text(r, want);
    expect_stderr_text(r, "");
}

/* exit 0, non-empty stdout, empty stderr */
static void expect_success_any(const RunResult* r) {
    expect_exit_code(r, 0);
    CHECK(r->out_len > 0);
    expect_stderr_text(r, "");
    for (size_t i = 1; i < r->out_len; ++i) {
        if (r->out[i] == '\n' && (r->out[i - 1] == ' ' ||
                                  r->out[i - 1] == '\t')) {
            fprintf(stderr, "output line ends with whitespace at byte %zu\n",
                    i);
            CHECK(false);
        }
    }
}

/* Errata-J2.5: no output line may end with a space or tab. */
static void expect_output_hygiene(const RunResult* r) {
    size_t i;
    for (i = 1; i < r->out_len; ++i) {
        if (r->out[i] == '\n' &&
            (r->out[i - 1] == ' ' || r->out[i - 1] == '\t')) {
            fprintf(stderr, "output line ends with whitespace at byte %zu\n",
                    i);
            CHECK(false);
        }
    }
    if (r->out_len > 0 && r->out[r->out_len - 1u] != '\n') {
        fprintf(stderr, "stdout does not end with a newline\n");
        CHECK(false);
    }
}

/* Finds the value-view text of `      const[<index>] -> #<ref> <view>` in
 * a dump stdout.  Returns false when the line is absent. */
static bool find_const_view(const RunResult* r, unsigned index,
                            const char** view, size_t* view_len,
                            const char** ref_digits, size_t* ref_len) {
    char prefix[80];
    int pn = snprintf(prefix, sizeof prefix, "      const[%u] -> #", index);
    size_t pos = 0;
    size_t p;
    size_t digits_start;
    size_t end;
    if (pn <= 0 || (size_t)pn >= sizeof prefix) {
        return false;
    }
    if (!find_bytes(r->out, r->out_len, prefix, (size_t)pn, &pos)) {
        return false;
    }
    p = pos + (size_t)pn;
    digits_start = p;
    while (p < r->out_len && r->out[p] >= '0' && r->out[p] <= '9') {
        p += 1;
    }
    if (p == digits_start || p >= r->out_len || r->out[p] != ' ') {
        return false;
    }
    if (ref_digits != NULL) {
        *ref_digits = r->out + digits_start;
        *ref_len = p - digits_start;
    }
    p += 1;
    end = p;
    while (end < r->out_len && r->out[end] != '\n') {
        end += 1;
    }
    *view = r->out + p;
    *view_len = end - p;
    return true;
}

static void expect_const_view(const RunResult* r, unsigned index,
                              const char* want_view) {
    const char* view = NULL;
    size_t view_len = 0;
    size_t want_len = strlen(want_view);
    if (!find_const_view(r, index, &view, &view_len, NULL, NULL)) {
        fprintf(stderr, "const[%u] line not found in dump stdout\n", index);
        print_escaped("stdout", r->out, r->out_len);
        CHECK(false);
    }
    if (view_len != want_len || memcmp(view, want_view, want_len) != 0) {
        fprintf(stderr, "const[%u] value view mismatch (got %zu, want %zu)\n",
                index, view_len, want_len);
        print_escaped("got view", view, view_len);
        print_escaped("want view", want_view, want_len);
        CHECK(false);
    }
}

/* The value view of const[index] must be `#<its own pool ref>` (depth 0). */
static void expect_const_view_is_ref(const RunResult* r, unsigned index) {
    const char* view = NULL;
    size_t view_len = 0;
    const char* digits = NULL;
    size_t digits_len = 0;
    if (!find_const_view(r, index, &view, &view_len, &digits, &digits_len)) {
        fprintf(stderr, "const[%u] line not found in dump stdout\n", index);
        CHECK(false);
    }
    if (view_len != digits_len + 1u || view[0] != '#' ||
        memcmp(view + 1u, digits, digits_len) != 0) {
        fprintf(stderr, "const[%u] is not the depth-exhausted self ref\n",
                index);
        print_escaped("got view", view, view_len);
        CHECK(false);
    }
}

static double double_from_bits(uint64_t bits) {
    double d;
    memcpy(&d, &bits, sizeof d);
    return d;
}

static uint32_t test_rd32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void test_wr32(unsigned char* p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static uint64_t test_fnv1a(const unsigned char* p, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    size_t i;
    for (i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

static void test_fix_checksum(unsigned char* p, size_t len) {
    uint64_t h;
    int i;
    CHECK(len >= 40);
    h = test_fnv1a(p, len - 8u);
    for (i = 0; i < 8; ++i) {
        p[len - 8u + (size_t)i] = (unsigned char)((h >> (8 * i)) & 0xFFu);
    }
}

/* Returns the image offset of the first pool record with `tag`; *body_at is
 * the offset of its body.  Fails the test when the record is absent. */
static size_t find_record_offset(const unsigned char* bytes, size_t len,
                                 unsigned tag, size_t* body_at) {
    uint32_t pc = test_rd32(bytes + 16u);
    uint32_t flags = test_rd32(bytes + 12u);
    size_t end = len - (((flags & 1u) != 0) ? 8u : 0u);
    size_t pos = 32u;
    uint32_t i;
    for (i = 0; i < pc; ++i) {
        unsigned t = bytes[pos];
        uint32_t bl = test_rd32(bytes + pos + 1u);
        if (t == tag) {
            if (body_at != NULL) {
                *body_at = pos + 5u;
            }
            return pos;
        }
        pos += 5u + (size_t)bl;
        CHECK(pos <= end);
    }
    CHECK(false);
    return 0;
}

static void write_sparse_oversize_file(const char* path, size_t size) {
    FILE* f = fopen(path, "wb");
    CHECK(f != NULL);
#if defined(_WIN32)
    CHECK(_fseeki64(f, (long long)size - 1, SEEK_SET) == 0);
#else
    CHECK(fseeko(f, (off_t)(size - 1u), SEEK_SET) == 0);
#endif
    CHECK(fputc(0x5A, f) == 0x5A);
    CHECK(fclose(f) == 0);
}

/* ======================================================================== */
/* T-JBC-P-01: --help                                                        */
/* ======================================================================== */

static void test_p01_help(void) {
    RunResult r;

    r = run_cli(NULL, "--help", NULL);
    expect_help(&r);
    run_result_free(&r);

    r = run_cli(NULL, "info", "--help", NULL);
    expect_help(&r);
    run_result_free(&r);

    r = run_cli(NULL, "--help", "--bogus", NULL);
    expect_help(&r);
    run_result_free(&r);

    r = run_cli(NULL, "info", "--help", "--bogus", NULL);
    expect_help(&r);
    run_result_free(&r);

    r = run_cli(NULL, "--help", "--version", NULL);
    expect_help(&r);
    run_result_free(&r);

    r = run_cli(NULL, "dump", "--help", NULL);
    expect_help(&r);
    run_result_free(&r);

    /* Errata-C1: prior error wins over a later --help; same-name repeat gives
     * `duplicate option`. */
    r = run_cli(NULL, "--bogus", "--help", NULL);
    expect_usage_specific(&r,
                          "expected subcommand 'info', 'validate' or 'dump'");
    run_result_free(&r);

    r = run_cli(NULL, "info", "--bogus", "--help", NULL);
    expect_usage_specific(&r, "unknown option '--bogus'");
    run_result_free(&r);

    r = run_cli(NULL, "--help", "--help", NULL);
    expect_usage_specific(&r, "duplicate option '--help'");
    run_result_free(&r);

    r = run_cli(NULL, "--help", "--bogus", "--help", NULL);
    expect_usage_specific(&r, "duplicate option '--help'");
    run_result_free(&r);

    r = run_cli(NULL, "info", "--help", "--help", NULL);
    expect_usage_specific(&r, "duplicate option '--help'");
    run_result_free(&r);

    printf("T-JBC-P-01 help: OK\n");
}

/* ======================================================================== */
/* T-JBC-P-02: --version                                                     */
/* ======================================================================== */

static void test_p02_version(void) {
    RunResult r;

    r = run_cli(NULL, "--version", NULL);
    expect_version(&r);
    run_result_free(&r);

    r = run_cli(NULL, "info", "--version", NULL);
    expect_version(&r);
    run_result_free(&r);

    r = run_cli(NULL, "info", "does_not_exist.jbc", "--version", NULL);
    expect_version(&r);
    run_result_free(&r);

    r = run_cli(NULL, "--version", "--bogus", NULL);
    expect_version(&r);
    run_result_free(&r);

    r = run_cli(NULL, "--version", "--help", "--help", NULL);
    expect_version(&r);
    run_result_free(&r);

    r = run_cli(NULL, "--version", "--version", NULL);
    expect_usage_specific(&r, "duplicate option '--version'");
    run_result_free(&r);

    r = run_cli(NULL, "--bogus", "--version", NULL);
    expect_usage_specific(&r,
                          "expected subcommand 'info', 'validate' or 'dump'");
    run_result_free(&r);

    printf("T-JBC-P-02 version: OK\n");
}

/* ======================================================================== */
/* T-JBC-P-03: validate a valid image                                        */
/* ======================================================================== */

static void test_p03_validate_valid(void) {
    JState* s;
    JValue mod;
    char path[TMP_PATH_CAP];
    char want[TMP_PATH_CAP + 32];
    RunResult r;
    int n;

    s = new_state();
    mod = build_canonical_module(s);
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    n = snprintf(want, sizeof want, "valid %s\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    r = run_cli(NULL, "validate", path, NULL);
    expect_success_text(&r, want);
    run_result_free(&r);

    /* A plain module, and a valid image with flags.bit0 == 0 (no checksum
     * trailer): the loader accepts both forms. */
    s = new_state();
    {
        JValue simple = build_simple_module(s, "simplemod", "main");
        char* bytes = NULL;
        size_t len = 0;
        unsigned char* nocheck;

        CHECK(j_bc_save(s, simple, &bytes, &len) == JR_OK);
        CHECK(bytes != NULL && len > 40);
        temp_file_path(path, sizeof path, ".jbc");
        write_file_raw(path, bytes, len);
        n = snprintf(want, sizeof want, "valid %s\n", path);
        CHECK(n > 0 && (size_t)n < sizeof want);
        r = run_cli(NULL, "validate", path, NULL);
        expect_success_text(&r, want);
        run_result_free(&r);

        nocheck = (unsigned char*)malloc(len - 8u);
        CHECK(nocheck != NULL);
        memcpy(nocheck, bytes, len - 8u);
        test_wr32(nocheck + 12u, test_rd32(nocheck + 12u) & ~1u);
        temp_file_path(path, sizeof path, ".jbc");
        write_file_raw(path, (const char*)nocheck, len - 8u);
        free(nocheck);
        j_bc_free(bytes);
    }
    j_rt_free(s);

    n = snprintf(want, sizeof want, "valid %s\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    r = run_cli(NULL, "validate", path, NULL);
    expect_success_text(&r, want);
    run_result_free(&r);

    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_stdout_contains(&r, "flags: -\n");
    expect_stdout_contains(&r, "checksum: absent\n");
    run_result_free(&r);

    printf("T-JBC-P-03 validate valid: OK\n");
}

static const char k_canonical_info_rest[] =
    "size: 1203 bytes\n"
    "format: JADEERBC v3\n"
    "flags: checksum\n"
    "checksum: present\n"
    "pool: 49 records\n"
    "root: #48 module \"app\"\n"
    "module: \"app\" functions=2 globals=2\n"
    "counts: null=4 bool=3 float=1 bigint=2 string=25 array=1 tuple=1 dict=1 set=1 class=4 throwable=1 object=1 fn=3 builtin=0 hostclass=0\n"
    "functions:\n"
    "  #41 \"main\" arity=0 locals=2 consts=12 code=29 ex=0 flags=-\n"
    "  #45 \"helper\" arity=1 locals=2 consts=3 code=10 ex=3 flags=variadic,lines super=#30 \"Base\"\n"
    "classes:\n"
    "  #24 \"Iface\" base=none fields=0+0=0 methods=0 statics=0 traits=0 interfaces=0 flags=interface\n"
    "  #30 \"Base\" base=none fields=2+0=2 methods=1 statics=2 traits=2 interfaces=1 flags=abstract\n"
    "  #32 \"Derived\" base=#30 \"Base\" fields=1+2=3 methods=0 statics=0 traits=0 interfaces=0 flags=-\n"
    "  #34 \"Err\" base=none fields=0+0=0 methods=0 statics=0 traits=0 interfaces=0 flags=-\n"
    "globals:\n"
    "  [0] \"counter\"\n"
    "  [1] \"flag\"\n";

static const char k_canonical_dump_rest1[] =
    "size: 1203 bytes\n"
    "module: \"app\"\n"
    "pool: 49 records\n"
    "  #0 string \"app\"\n"
    "  #1 string \"main\"\n"
    "  #2 null\n"
    "  #3 bool true\n"
    "  #4 float 0x400c000000000000\n"
    "  #5 bigint 12345678901234567890\n"
    "  #6 string \"hello\\x0aworld\"\n"
    "  #7 array len=2 refs=[#6, #5]\n"
    "  #8 bool true\n"
    "  #9 null\n"
    "  #10 tuple len=2 refs=[#8, #9]\n"
    "  #11 string \"a\"\n"
    "  #12 string \"b\"\n"
    "  #13 bool true\n"
    "  #14 dict entries=2 refs=[#11=#5, #12=#13]\n"
    "  #15 string \"z\"\n"
    "  #16 set keys=2 refs=[#6, #15]\n"
    "  #17 string \"Derived\"\n"
    "  #18 string \"Base\"\n"
    "  #19 string \"x\"\n"
    "  #20 string \"y\"\n"
    "  #21 string \"T1\"\n"
    "  #22 string \"T2\"\n"
    "  #23 string \"Iface\"\n"
    "  #24 class name=\"Iface\" base=none fields=0 flags=interface traits=0 interfaces=0 methods=0 statics=0\n"
    "  #25 string \"area\"\n"
    "  #26 string \"area_impl\"\n"
    "  #27 fn name=\"area_impl\" arity=1 locals=1 consts=0 code=2 ex=0 flags=-\n"
    "  #28 string \"count\"\n"
    "  #29 string \"max\"\n"
    "  #30 class name=\"Base\" base=none fields=2 flags=abstract traits=2 interfaces=1 methods=1 statics=2\n"
    "  #31 string \"z\"\n"
    "  #32 class name=\"Derived\" base=#30 fields=1 flags=- traits=0 interfaces=0 methods=0 statics=0\n"
    "  #33 string \"Err\"\n"
    "  #34 class name=\"Err\" base=none fields=0 flags=- traits=0 interfaces=0 methods=0 statics=0\n"
    "  #35 string \"bad\"\n"
    "  #36 throwable cls=#34 msg=#35 cause=none\n"
    "  #37 bigint 1\n"
    "  #38 string \"two\"\n"
    "  #39 null\n"
    "  #40 object cls=#32 fields=3 refs=[#37, #38, #39]\n"
    "  #41 fn name=\"main\" arity=0 locals=2 consts=12 code=29 ex=0 flags=-\n"
    "  #42 string \"helper\"\n"
    "  #43 string \"helper-const\"\n"
    "  #44 null\n"
    "  #45 fn name=\"helper\" arity=1 locals=2 consts=3 code=10 ex=3 flags=variadic,lines\n"
    "  #46 string \"counter\"\n"
    "  #47 string \"flag\"\n"
    "  #48 module name=\"app\" fns=2 globals=2 [root]\n"
    "functions: 2\n"
    "  fn #41 \"main\" arity=0 locals=2 consts=12 code=29 ex=0 flags=-\n"
    "    consts:\n"
    "      const[0] -> #2 null\n"
    "      const[1] -> #3 true\n"
    "      const[2] -> #4 float(0x400c000000000000)\n"
    "      const[3] -> #5 bigint(12345678901234567890)\n"
    "      const[4] -> #6 \"hello\\x0aworld\"\n"
    "      const[5] -> #7 array(2)[\"hello\\x0aworld\", bigint(12345678901234567890)]\n"
    "      const[6] -> #10 tuple(2)[true, null]\n"
    "      const[7] -> #14 dict(2){\"a\": bigint(12345678901234567890), \"b\": true}\n"
    "      const[8] -> #16 set(2)[\"hello\\x0aworld\", \"z\"]\n"
    "      const[9] -> #32 class(\"Derived\")\n"
    "      const[10] -> #36 throwable(class(\"Err\"), msg=\"bad\")\n"
    "      const[11] -> #40 object(class(\"Derived\")){\"x\"=bigint(1), \"y\"=\"two\", \"z\"=null}\n"
    "    code:\n"
    "      0: JO_LOAD_CONST 4 ; #6 \"hello\\x0aworld\"\n"
    "      1: JO_STORE_LOCAL 0 ; local0\n"
    "      2: JO_LOAD_LOCAL 0 ; local0\n"
    "      3: JO_JUMP_IF_FALSE 5 ; -> 5\n"
    "      4: JO_NOP 0\n"
    "      5: JO_LOAD_CONST 1 ; #3 true\n";

static const char k_canonical_dump_rest2[] =
    "      6: JO_JUMP 8 ; -> 8\n"
    "      7: JO_POP 0\n"
    "      8: JO_LOAD_CONST 2 ; #4 float(0x400c000000000000)\n"
    "      9: JO_LOAD_LOCAL 1 ; local1\n"
    "      10: JO_JUMP_IF_TRUE 12 ; -> 12\n"
    "      11: JO_NOP 0\n"
    "      12: JO_LOAD_CONST 0 ; #2 null\n"
    "      13: JO_NEW_OBJECT 9 ; #32 class(\"Derived\")\n"
    "      14: JO_IS_KIND 9 ; #32 class(\"Derived\")\n"
    "      15: JO_HAS_TRAIT 9 ; #32 class(\"Derived\")\n"
    "      16: JO_LOAD_METHOD 9 ; #32 class(\"Derived\")\n"
    "      17: JO_LOAD_SUPER 9 ; #32 class(\"Derived\")\n"
    "      18: JO_CALL 1 ; argc=1\n"
    "      19: JO_NEW_TUPLE 2 ; n=2\n"
    "      20: JO_CALL_TUPLE 1 ; argc=1 +tail\n"
    "      21: JO_GET_FIELD 0 ; field[0]\n"
    "      22: JO_SET_FIELD 1 ; field[1]\n"
    "      23: JO_GET_STATIC 0 ; static[0]\n"
    "      24: JO_SET_STATIC 1 ; static[1]\n"
    "      25: JO_GET_GLOBAL 0 ; global[0]\n"
    "      26: JO_SET_GLOBAL 1 ; global[1]\n"
    "      27: JO_ADD 0\n"
    "      28: JO_RET 0\n"
    "    lines: none\n"
    "    ex: none\n"
    "  fn #45 \"helper\" arity=1 locals=2 consts=3 code=10 ex=3 flags=variadic,lines super=#30 \"Base\"\n"
    "    consts:\n"
    "      const[0] -> #43 \"helper-const\"\n"
    "      const[1] -> #44 null\n"
    "      const[2] -> #34 class(\"Err\")\n"
    "    code:\n"
    "      0: JO_LOAD_LOCAL 0 ; arg0\n"
    "      1: JO_LOAD_CONST 0 ; #43 \"helper-const\"\n"
    "      2: JO_STORE_LOCAL 1 ; local1\n"
    "      3: JO_LOAD_LOCAL 1 ; local1\n"
    "      4: JO_RET 0\n"
    "      5: JO_POP 0\n"
    "      6: JO_LOAD_NULL 0\n"
    "      7: JO_RET 0\n"
    "      8: JO_END_FINALLY 0\n"
    "      9: JO_RET 0\n"
    "    lines: 0..2=5 3..4=0 5..8=8 9..9=0\n"
    "    ex: 3\n"
    "      [0] start=0 end=2 handler=5 kind=except cls=#34 \"Err\"\n"
    "      [1] start=2 end=4 handler=8 kind=finally cls=none\n"
    "      [2] start=8 end=9 handler=6 kind=except cls=none\n"
    "classes: 4\n"
    "  #24 \"Iface\" base=none fields=0+0=0 methods=0 statics=0 traits=0 interfaces=0 flags=interface\n"
    "    fields:\n"
    "    methods:\n"
    "    statics:\n"
    "    traits:\n"
    "    interfaces:\n"
    "  #30 \"Base\" base=none fields=2+0=2 methods=1 statics=2 traits=2 interfaces=1 flags=abstract\n"
    "    fields: \"x\", \"y\"\n"
    "    methods: \"area\" -> #27 \"area_impl\"\n"
    "    statics: \"count\", \"max\"\n"
    "    traits: \"T1\", \"T2\"\n"
    "    interfaces: #24 \"Iface\"\n"
    "  #32 \"Derived\" base=#30 \"Base\" fields=1+2=3 methods=0 statics=0 traits=0 interfaces=0 flags=-\n"
    "    fields: \"z\"\n"
    "    methods:\n"
    "    statics:\n"
    "    traits:\n"
    "    interfaces:\n"
    "  #34 \"Err\" base=none fields=0+0=0 methods=0 statics=0 traits=0 interfaces=0 flags=-\n"
    "    fields:\n"
    "    methods:\n"
    "    statics:\n"
    "    traits:\n"
    "    interfaces:\n"
    "globals: 2\n"
    "  [0] \"counter\"\n"
    "  [1] \"flag\"\n";


/* ======================================================================== */
/* T-JBC-P-04: info on the canonical fixture                                 */
/* ======================================================================== */

static void test_p04_info_canonical(void) {
    JState* s = new_state();
    JValue mod = build_canonical_module(s);
    char path[TMP_PATH_CAP];
    RunResult r;
    char* want;
    size_t want_len;

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    want_len = strlen("image: ") + strlen(path) + 2u +
               strlen(k_canonical_info_rest) + 1u;
    want = (char*)malloc(want_len);
    CHECK(want != NULL);
    snprintf(want, want_len, "image: %s\n%s", path, k_canonical_info_rest);
    expect_stdout_text(&r, want);
    free(want);
    run_result_free(&r);

    printf("T-JBC-P-04 info canonical: OK\n");
}

/* ======================================================================== */
/* T-JBC-P-05: dump on the canonical fixture                                 */
/* ======================================================================== */

static void test_p05_dump_canonical(void) {
    JState* s = new_state();
    JValue mod = build_canonical_module(s);
    char path[TMP_PATH_CAP];
    RunResult r;
    char* want;
    size_t want_len;

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    want_len = strlen("image: ") + strlen(path) + 2u +
               strlen(k_canonical_dump_rest1) + strlen(k_canonical_dump_rest2) + 1u;
    want = (char*)malloc(want_len);
    CHECK(want != NULL);
    snprintf(want, want_len, "image: %s\n%s%s", path, k_canonical_dump_rest1, k_canonical_dump_rest2);
    expect_stdout_text(&r, want);
    free(want);
    run_result_free(&r);

    printf("T-JBC-P-05 dump canonical: OK\n");
}

/* ======================================================================== */
/* T-JBC-P-06: determinism and float bit patterns                            */
/* ======================================================================== */

static void test_p06_determinism_floats(void) {
    JState* s;
    char path[TMP_PATH_CAP];
    RunResult a;
    RunResult b;

    s = new_state();
    {
        JValue mod = build_canonical_module(s);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    a = run_cli(NULL, "info", path, NULL);
    b = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&a, 0);
    expect_exit_code(&b, 0);
    expect_stderr_text(&a, "");
    expect_stderr_text(&b, "");
    CHECK(a.out_len == b.out_len &&
          (a.out_len == 0 || memcmp(a.out, b.out, a.out_len) == 0));
    run_result_free(&a);
    run_result_free(&b);

    a = run_cli(NULL, "dump", path, NULL);
    b = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&a, 0);
    expect_exit_code(&b, 0);
    expect_stderr_text(&a, "");
    expect_stderr_text(&b, "");
    CHECK(a.out_len == b.out_len &&
          (a.out_len == 0 || memcmp(a.out, b.out, a.out_len) == 0));
    run_result_free(&a);
    run_result_free(&b);

    /* NaN payload and signed zeros round-trip through the builder, the
     * serializer, the gate and the tool's bit-pattern hex rendering. */
    s = new_state();
    {
        size_t mark = j_root_mark(s);
        JValue mod = j_vm_module_new(s, mk_str(s, "floats"));
        JValue k[4];
        uint32_t code[2];
        j_root_push(s, &mod);
        k[0] = j_value_float(double_from_bits(UINT64_C(0x7ff8000000001234)));
        k[1] = j_value_float(double_from_bits(UINT64_C(0x8000000000000000)));
        k[2] = j_value_float(double_from_bits(UINT64_C(0x0000000000000000)));
        k[3] = j_value_float(double_from_bits(UINT64_C(0xfff8000000000001)));
        code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        code[1] = j_vm_encode_op(JO_RET, 0);
        register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 4, code, 2));
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
        j_root_restore(s, mark);
    }
    j_rt_free(s);

    a = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&a, 0);
    expect_stderr_text(&a, "");
    expect_stdout_contains(&a, "float 0x7ff8000000001234\n");
    expect_stdout_contains(&a, "float 0x8000000000000000\n");
    expect_stdout_contains(&a, "float 0x0000000000000000\n");
    expect_stdout_contains(&a, "float 0xfff8000000000001\n");
    expect_const_view(&a, 0, "float(0x7ff8000000001234)");
    expect_const_view(&a, 1, "float(0x8000000000000000)");
    expect_const_view(&a, 2, "float(0x0000000000000000)");
    expect_const_view(&a, 3, "float(0xfff8000000000001)");
    run_result_free(&a);

    printf("T-JBC-P-06 determinism + float bits: OK\n");
}

/* ======================================================================== */
/* T-JBC-P-07: truncation options                                            */
/* ======================================================================== */

static JValue build_trunc_module(JState* s) {
    size_t mark = j_root_mark(s);
    JValue mod = j_vm_module_new(s, mk_str(s, "trunc"));
    JValue long_str;
    JValue arr10;
    JValue nested;
    JValue wide_cls;
    JValue obj;
    JValue k[4];
    uint32_t code[2];
    char text[101];
    char fname[10][8];
    JValue fvals[10];
    int i;

    j_root_push(s, &mod);
    memset(text, 'A', 100);
    text[100] = '\0';
    long_str = mk_strn(s, text, 100);
    j_root_push(s, &long_str);

    arr10 = j_array_new(s);
    j_root_push(s, &arr10);
    for (i = 0; i < 10; ++i) {
        j_array_push(s, arr10, j_value_null());
    }

    nested = j_value_null();
    for (i = 0; i < 3; ++i) {
        JValue inner = nested;
        JValue a = j_array_new(s);
        j_root_push(s, &a);
        j_array_push(s, a, inner);
        nested = a;
        j_root_push(s, &nested);
    }

    for (i = 0; i < 10; ++i) {
        int n = snprintf(fname[i], sizeof fname[i], "f%d", i);
        CHECK(n > 0);
        fvals[i] = mk_str(s, fname[i]);
        j_root_push(s, &fvals[i]);
    }
    wide_cls = j_class_new(s, mk_str(s, "Wide"), j_value_null(), fvals, 10);
    j_root_push(s, &wide_cls);
    obj = j_object_new(s, wide_cls);
    j_root_push(s, &obj);

    k[0] = long_str;
    k[1] = arr10;
    k[2] = nested;
    k[3] = obj;
    code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
    code[1] = j_vm_encode_op(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 4, code, 2));
    j_root_restore(s, mark);
    return mod;
}

static void build_repeated(char* dst, size_t cap, char ch, size_t count) {
    size_t i;
    CHECK(count + 1u <= cap);
    for (i = 0; i < count; ++i) {
        dst[i] = ch;
    }
    dst[count] = '\0';
}

static void test_p07_truncation(void) {
    JState* s = new_state();
    JValue mod = build_trunc_module(s);
    char path[TMP_PATH_CAP];
    RunResult r;
    char a64[65];
    char a100[101];
    char want[512];
    const char* ell = "\xE2\x80\xA6";
    int n;

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    build_repeated(a64, sizeof a64, 'A', 64);
    build_repeated(a100, sizeof a100, 'A', 100);

    /* Default dump: max-string 64, max-items 8, max-depth 4. */
    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    n = snprintf(want, sizeof want, "\"%s\"%s(+36 bytes)", a64, ell);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_const_view(&r, 0, want);
    expect_const_view(&r, 1,
                      "array(10)[null, null, null, null, null, null, null, "
                      "null, \xE2\x80\xA6(+2)]");
    expect_const_view(&r, 2, "array(1)[array(1)[array(1)[null]]]");
    expect_const_view(&r, 3,
                      "object(class(\"Wide\")){\"f0\"=null, \"f1\"=null, "
                      "\"f2\"=null, \"f3\"=null, \"f4\"=null, \"f5\"=null, "
                      "\"f6\"=null, \"f7\"=null, \xE2\x80\xA6(+2)}");
    run_result_free(&r);

    /* --max-string unlimited renders all 100 bytes. */
    r = run_cli(NULL, "dump", path, "--max-string", "unlimited", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    n = snprintf(want, sizeof want, "\"%s\"", a100);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_const_view(&r, 0, want);
    CHECK(!find_bytes(r.out, r.out_len, "\xE2\x80\xA6(+36 bytes)",
                      strlen("\xE2\x80\xA6(+36 bytes)"), NULL));
    run_result_free(&r);

    /* --max-items 2 */
    r = run_cli(NULL, "dump", path, "--max-items", "2", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_const_view(&r, 1,
                      "array(10)[null, null, \xE2\x80\xA6(+8)]");
    expect_const_view(&r, 3,
                      "object(class(\"Wide\")){\"f0\"=null, \"f1\"=null, "
                      "\xE2\x80\xA6(+8)}");
    run_result_free(&r);

    /* --max-items 0 (Errata-J2.1): no element is rendered and the marker
     * sits alone in the brackets without a leading ", ". */
    r = run_cli(NULL, "dump", path, "--max-items", "0", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_const_view(&r, 1,
                      "array(10)[\xE2\x80\xA6(+10)]");
    expect_const_view(&r, 3,
                      "object(class(\"Wide\")){\xE2\x80\xA6(+10)}");
    run_result_free(&r);

    /* --max-depth 0: every composite value view is just its pool ref; string
     * values are leaves and still render normally. */
    r = run_cli(NULL, "dump", path, "--max-depth", "0", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    n = snprintf(want, sizeof want, "\"%s\"%s(+36 bytes)", a64, ell);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_const_view(&r, 0, want);
    expect_const_view_is_ref(&r, 1);
    expect_const_view_is_ref(&r, 2);
    expect_const_view_is_ref(&r, 3);
    run_result_free(&r);

    /* --max-depth 1: one level expanded, composite children are refs. */
    r = run_cli(NULL, "dump", path, "--max-depth", "1", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    {
        const char* view = NULL;
        size_t view_len = 0;
        CHECK(find_const_view(&r, 2, &view, &view_len, NULL, NULL));
        CHECK(view_len > 11u && strncmp(view, "array(1)[#", 10u) == 0);
        CHECK(view[view_len - 1u] == ']');
        expect_stdout_contains(&r, "object(#");
    }
    run_result_free(&r);

    /* Boundary values are all accepted. */
    r = run_cli(NULL, "dump", path, "--max-depth", "1024", "--max-items",
                "1048576", "--max-string", "16777216", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    run_result_free(&r);
    r = run_cli(NULL, "dump", path, "--max-depth", "0", "--max-items", "0",
                "--max-string", "0", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    run_result_free(&r);

    /* Errata-J2.4: a present-but-empty line table is the bare `lines:`
     * label (distinct from `none`); consts:/code: are bare labels too, and
     * no output line carries trailing whitespace. */
    s = new_state();
    {
        size_t mark = j_root_mark(s);
        JValue empty_mod = j_vm_module_new(s, mk_str(s, "emptylines"));
        uint32_t line_seed[1];
        JValue fn;
        j_root_push(s, &empty_mod);
        line_seed[0] = 0;
        fn = mk_fn(s, "main", 0, 0, NULL, 0, NULL, 0);
        j_vm_function_set_line_table(s, fn, line_seed);
        register_fn(s, empty_mod, fn);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, empty_mod, path);
        j_root_restore(s, mark);
    }
    j_rt_free(s);
    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_stdout_contains(&r,
                           "    consts:\n    code:\n    lines:\n    ex: none\n");
    CHECK(!find_bytes(r.out, r.out_len, "    lines: none", 15u, NULL));
    run_result_free(&r);
    printf("T-JBC-P-07 truncation: OK\n");
}

/* Hand-written v1 images for the 120000-deep chain cases.  The public
 * serializer is recursive for graph depth, so the deep fixtures are encoded
 * directly in the frozen RN-I-B record format instead. */
typedef struct ByteBuf {
    unsigned char* p;
    size_t len;
    size_t cap;
} ByteBuf;

static void bb_reserve(ByteBuf* b, size_t extra) {
    if (b->len + extra > b->cap) {
        size_t nc = (b->cap == 0) ? 4096u : b->cap;
        unsigned char* grown;
        while (nc < b->len + extra + 8u) {
            nc *= 2u;
        }
        grown = (unsigned char*)realloc(b->p, nc);
        CHECK(grown != NULL);
        b->p = grown;
        b->cap = nc;
    }
}

static void bb_u8(ByteBuf* b, unsigned v) {
    bb_reserve(b, 1u);
    b->p[b->len++] = (unsigned char)v;
}

static void bb_u32(ByteBuf* b, uint32_t v) {
    bb_reserve(b, 4u);
    test_wr32(b->p + b->len, v);
    b->len += 4u;
}

static void bb_u64(ByteBuf* b, uint64_t v) {
    bb_u32(b, (uint32_t)v);
    bb_u32(b, (uint32_t)(v >> 32));
}

static void bb_bytes(ByteBuf* b, const void* p, size_t n) {
    bb_reserve(b, n);
    if (n > 0) {
        memcpy(b->p + b->len, p, n);
    }
    b->len += n;
}

static size_t bb_rec_begin(ByteBuf* b, unsigned tag) {
    size_t lp;
    bb_u8(b, tag);
    lp = b->len;
    bb_u32(b, 0u);
    return lp;
}

static void bb_rec_end(ByteBuf* b, size_t lp) {
    test_wr32(b->p + lp, (uint32_t)(b->len - lp - 4u));
}

static void bb_string(ByteBuf* b, const char* s) {
    size_t n = strlen(s);
    size_t lp = bb_rec_begin(b, 0x04u);
    bb_u32(b, (uint32_t)n);
    bb_bytes(b, s, n);
    bb_rec_end(b, lp);
}

static void bb_header(ByteBuf* b, uint32_t pool_count, uint32_t root_index) {
    bb_bytes(b, "JADEERBC", 8u);
    bb_u32(b, 3u); /* version: VM v3 only */
    bb_u32(b, 1u); /* flags: checksum trailer present */
    bb_u32(b, pool_count);
    bb_u32(b, root_index);
    bb_u32(b, 0u);
    bb_u32(b, 0u);
}

static void bb_finish_checksum(ByteBuf* b) {
    uint64_t h = test_fnv1a(b->p, b->len);
    bb_u64(b, h);
}

/* 120000-level tuple chain: #2 is null, #3..#(N+2) are tuple(1) records
 * each pointing at the previous record; then the function and the module. */
static void build_deep_tuple_image(const char* path) {
    enum { N = 120000 };
    ByteBuf b;
    uint32_t i;
    uint32_t top_tuple = 3u + (uint32_t)N - 1u;
    uint32_t fn_index = top_tuple + 1u;
    uint32_t mod_index = fn_index + 1u;
    size_t lp;

    memset(&b, 0, sizeof b);
    bb_header(&b, mod_index + 1u, mod_index);
    bb_string(&b, "deep_tuple"); /* #0 */
    bb_string(&b, "main");       /* #1 */
    lp = bb_rec_begin(&b, 0x00u); /* #2 NULL */
    bb_rec_end(&b, lp);
    for (i = 0; i < (uint32_t)N; ++i) {
        uint32_t prev = (i == 0u) ? 2u : (3u + i - 1u);
        lp = bb_rec_begin(&b, 0x06u);
        bb_u32(&b, 1u);
        bb_u32(&b, prev);
        bb_rec_end(&b, lp);
    }
    lp = bb_rec_begin(&b, 0x0Au);
    bb_u32(&b, 1u); /* name_ref "main" */
    bb_u32(&b, 0u); /* arity */
    bb_u32(&b, 0u); /* local_count */
    bb_u8(&b, 0u);  /* flags */
    bb_u32(&b, 1u); /* const_count */
    bb_u32(&b, top_tuple);
    bb_u32(&b, 2u); /* code_len */
    bb_u32(&b, j_vm_encode_op(JO_LOAD_CONST, 0));
    bb_u32(&b, j_vm_encode_op(JO_RET, 0));
    bb_u32(&b, 0u); /* ex_count */
    bb_rec_end(&b, lp);
    lp = bb_rec_begin(&b, 0x09u);
    bb_u8(&b, 0x03u); /* module subtype */
    bb_u32(&b, 0u);   /* name_ref */
    bb_u32(&b, 1u);   /* function_count */
    bb_u32(&b, fn_index);
    bb_u32(&b, 0u);   /* global_count */
    bb_rec_end(&b, lp);
    bb_finish_checksum(&b);
    write_file_raw(path, (const char*)b.p, b.len);
    free(b.p);
}

/* 120000-level throwable cause chain: #2 string "E", #3 class E, #4..#(N+3)
 * throwable records (msg none), each cause pointing at the previous one. */
static void build_deep_throw_image(const char* path) {
    enum { N = 120000 };
    ByteBuf b;
    uint32_t i;
    uint32_t cls_index = 3u;
    uint32_t fn_index = 4u + (uint32_t)N;
    uint32_t mod_index = fn_index + 1u;
    uint32_t top_throw = 4u + (uint32_t)N - 1u;
    size_t lp;

    memset(&b, 0, sizeof b);
    bb_header(&b, mod_index + 1u, mod_index);
    bb_string(&b, "deep_throw"); /* #0 */
    bb_string(&b, "main");       /* #1 */
    bb_string(&b, "E");          /* #2 */
    lp = bb_rec_begin(&b, 0x09u); /* #3 class E */
    bb_u8(&b, 0x01u);
    bb_u32(&b, 2u); /* name_ref */
    bb_u32(&b, 0xFFFFFFFFu); /* base none */
    bb_u32(&b, 0u); /* own fields */
    bb_u8(&b, 0u);  /* flags */
    bb_u32(&b, 0u); /* traits */
    bb_u32(&b, 0u); /* interfaces */
    bb_u32(&b, 0u); /* methods */
    bb_u32(&b, 0u); /* statics */
    bb_rec_end(&b, lp);
    for (i = 0; i < (uint32_t)N; ++i) {
        uint32_t cause = (i == 0u) ? 0xFFFFFFFFu : (4u + i - 1u);
        lp = bb_rec_begin(&b, 0x09u);
        bb_u8(&b, 0x02u); /* throwable subtype */
        bb_u32(&b, cls_index);
        bb_u32(&b, 0xFFFFFFFFu); /* msg none */
        bb_u32(&b, cause);
        bb_rec_end(&b, lp);
    }
    lp = bb_rec_begin(&b, 0x0Au);
    bb_u32(&b, 1u); /* name_ref "main" */
    bb_u32(&b, 0u); /* arity */
    bb_u32(&b, 0u); /* local_count */
    bb_u8(&b, 0u);  /* flags */
    bb_u32(&b, 1u); /* const_count */
    bb_u32(&b, top_throw);
    bb_u32(&b, 2u); /* code_len */
    bb_u32(&b, j_vm_encode_op(JO_LOAD_CONST, 0));
    bb_u32(&b, j_vm_encode_op(JO_RET, 0));
    bb_u32(&b, 0u); /* ex_count */
    bb_rec_end(&b, lp);
    lp = bb_rec_begin(&b, 0x09u);
    bb_u8(&b, 0x03u); /* module subtype */
    bb_u32(&b, 0u);   /* name_ref */
    bb_u32(&b, 1u);   /* function_count */
    bb_u32(&b, fn_index);
    bb_u32(&b, 0u);   /* global_count */
    bb_rec_end(&b, lp);
    bb_finish_checksum(&b);
    write_file_raw(path, (const char*)b.p, b.len);
    free(b.p);
}

/* ======================================================================== */
/* T-JBC-P-08: 120000-deep tuple and throwable cause chains                  */
/* ======================================================================== */

static void test_p08_deep_chains(void) {
    char path[TMP_PATH_CAP];
    char want[TMP_PATH_CAP + 32];
    RunResult r;
    int n;

    /* ---- 120000-level tuple chain ---- */
    temp_file_path(path, sizeof path, ".jbc");
    build_deep_tuple_image(path);

    n = snprintf(want, sizeof want, "valid %s\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    r = run_cli(NULL, "validate", path, NULL);
    expect_success_text(&r, want);
    run_result_free(&r);

    r = run_cli(NULL, "info", path, NULL);
    expect_success_any(&r);
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    CHECK(r.out_len < (size_t)32 * 1024 * 1024);
    expect_stdout_contains(&r,
                           "tuple(1)[tuple(1)[tuple(1)[tuple(1)[#");
    expect_stdout_contains(&r, "tuple len=1 refs=[#");
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, "--max-depth", "1024", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    CHECK(r.out_len < (size_t)32 * 1024 * 1024);
    run_result_free(&r);

    /* ---- 120000-level throwable cause chain ---- */
    temp_file_path(path, sizeof path, ".jbc");
    build_deep_throw_image(path);

    n = snprintf(want, sizeof want, "valid %s\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    r = run_cli(NULL, "validate", path, NULL);
    expect_success_text(&r, want);
    run_result_free(&r);

    r = run_cli(NULL, "info", path, NULL);
    expect_success_any(&r);
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    CHECK(r.out_len < (size_t)32 * 1024 * 1024);
    expect_stdout_contains(
        &r,
        "throwable(class(\"E\"), cause=throwable(class(\"E\"), "
        "cause=throwable(class(\"E\"), cause=throwable(#3, cause=#");
    run_result_free(&r);

    printf("T-JBC-P-08 deep chains: OK\n");
}

/* ======================================================================== */
/* T-JBC-P-09: 50000-record pool                                             */
/* ======================================================================== */

enum { BIG_POOL_STRINGS = 50000 };

static unsigned long parse_pool_count_text(const RunResult* r) {
    size_t pos = 0;
    const char* p;
    unsigned long value = 0;
    CHECK(find_bytes(r->out, r->out_len, "pool: ", 6u, &pos));
    p = r->out + pos + 6u;
    while (p < r->out + r->out_len && *p >= '0' && *p <= '9') {
        value = value * 10u + (unsigned long)(*p - '0');
        p += 1;
    }
    return value;
}

static void test_p09_big_pool(void) {
    JState* s = new_state();
    JValue mod = j_vm_module_new(s, mk_str(s, "bigpool"));
    JValue* k = (JValue*)malloc((size_t)BIG_POOL_STRINGS * sizeof(JValue));
    size_t pool_root;
    size_t mod_root;
    uint32_t code[2];
    char path[TMP_PATH_CAP];
    RunResult r;
    unsigned long pool_count;
    int i;
    size_t pos;
    const char* body;
    const char* end_marker;
    size_t newlines = 0;

    CHECK(k != NULL);
    /* Root the module and the growing constant pool: the build loop
     * allocates 50000+ objects, so the automatic policy collects during it
     * whenever the test runs under an aggressive JADEER_GC_THRESHOLD. */
    mod_root = j_root_mark(s);
    j_root_push(s, &mod);
    pool_root = j_root_buffer(s, &k, 0);
    for (i = 0; i < BIG_POOL_STRINGS; ++i) {
        char name[16];
        int n = snprintf(name, sizeof name, "c%d", i);
        CHECK(n > 0 && (size_t)n < sizeof name);
        k[i] = mk_str(s, name);
        j_root_buffer_set(s, pool_root, (size_t)i + 1);
    }
    code[0] = j_vm_encode_op(JO_LOAD_NULL, 0);
    code[1] = j_vm_encode_op(JO_RET, 0);
    register_fn(s, mod,
                mk_fn(s, "main", 0, 0, k, (size_t)BIG_POOL_STRINGS, code, 2));
    j_root_buffer_drop(s, pool_root); /* free(k) below: drop the base first */
    free(k);
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_root_restore(s, mod_root);
    j_rt_free(s);

    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    pool_count = parse_pool_count_text(&r);
    CHECK(pool_count >= 50000u);
    expect_stdout_contains(&r, "functions:\n");
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    pool_count = parse_pool_count_text(&r);
    CHECK(pool_count >= 50000u);
    CHECK(find_bytes(r.out, r.out_len, " records\n", 9u, &pos));
    body = r.out + pos + 9u;
    CHECK(find_bytes(body, r.out_len - (size_t)(body - r.out),
                     "functions: ", 11u, &pos));
    end_marker = body + pos;
    {
        const char* p;
        for (p = body; p < end_marker; ++p) {
            if (*p == '\n') {
                newlines += 1;
            }
        }
    }
    CHECK(newlines == (size_t)pool_count);
    run_result_free(&r);

    printf("T-JBC-P-09 big pool (%lu records): OK\n", pool_count);
}

/* ======================================================================== */
/* T-JBC-P-10: relative path, child CWD and UTF-8 path bytes                 */
/* ======================================================================== */

static void test_p10_relative_utf8_path(void) {
    JState* s = new_state();
    JValue mod = build_simple_module(s, "relmod", "main");
    char dir[TMP_PATH_CAP];
    char full[TMP_PATH_CAP + 80];
    const char* rel_name = "caf\xC3\xA9.jbc";
    RunResult r;
    int n;

    temp_dir_path(dir, sizeof dir);
    n = snprintf(full, sizeof full, "%s/%s", dir, rel_name);
    CHECK(n > 0 && (size_t)n < sizeof full);
    save_mod_file(s, mod, full);
    j_rt_free(s);
    remember_temp_file(full);

    r = run_cli(dir, "validate", rel_name, NULL);
    expect_success_text(&r, "valid caf\xC3\xA9.jbc\n");
    run_result_free(&r);

    r = run_cli(dir, "info", rel_name, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_stdout_contains(&r, "image: caf\xC3\xA9.jbc\n");
    expect_stdout_contains(&r, "module: \"relmod\" functions=1 globals=0\n");
    run_result_free(&r);

    /* Without the child cwd the relative name does not resolve. */
    r = run_cli(NULL, "validate", rel_name, NULL);
    expect_err_exit(&r, 3,
                    "jadeer-jbc: cannot read 'caf\xC3\xA9.jbc': file not found\n");
    run_result_free(&r);

    remove_path_utf8(full);
    CHECK(TEST_RMDIR(dir) == 0);

    printf("T-JBC-P-10 relative + UTF-8 path: OK\n");
}

/* ======================================================================== */
/* T-JBC-P-11: duplicate function registration                               */
/* ======================================================================== */

static void test_p11_duplicate_registration(void) {
    size_t mark;
    JState* s = new_state();
    JValue mod = j_vm_module_new(s, mk_str(s, "dupmod"));
    uint32_t code[2];
    JValue fn;
    char path[TMP_PATH_CAP];
    RunResult r;

    mark = j_root_mark(s);
    j_root_push(s, &mod);
    code[0] = j_vm_encode_op(JO_LOAD_NULL, 0);
    code[1] = j_vm_encode_op(JO_RET, 0);
    fn = mk_fn(s, "main", 0, 0, NULL, 0, code, 2);
    j_root_push(s, &fn);
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    CHECK(j_vm_module_function_count(s, mod) == 2);
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_root_restore(s, mark);
    j_rt_free(s);

    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_stdout_contains(&r, "module: \"dupmod\" functions=2 globals=0\n");
    CHECK(count_stdout_occurrences(
              &r, "\"main\" arity=0 locals=0 consts=0 code=2 ex=0 flags=-") ==
          2u);
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_stdout_contains(&r, "functions: 2\n");
    CHECK(count_stdout_occurrences(&r, "  fn #") == 2u);
    run_result_free(&r);

    printf("T-JBC-P-11 duplicate registration: OK\n");
}

/* ======================================================================== */
/* T-JBC-P-12: instance and throwable constant views                         */
/* ======================================================================== */

static void test_p12_instance_throwable_views(void) {
    JState* s;
    char path[TMP_PATH_CAP];
    RunResult r;

    /* Instance field names resolve through the base chain (x, y inherited
     * from Base; z own), and the canonical throwable shows cls + msg. */
    s = new_state();
    {
        JValue mod = build_canonical_module(s);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
    }
    j_rt_free(s);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_const_view(&r, 9, "class(\"Derived\")");
    expect_const_view(&r, 10, "throwable(class(\"Err\"), msg=\"bad\")");
    expect_const_view(&r, 11,
                      "object(class(\"Derived\")){\"x\"=bigint(1), "
                      "\"y\"=\"two\", \"z\"=null}");
    run_result_free(&r);

    /* Throwable views with a cause chain and with an absent message. */
    s = new_state();
    {
        size_t mark = j_root_mark(s);
        JValue mod = j_vm_module_new(s, mk_str(s, "throwviews"));
        JValue err = mk_class(s, "Err", j_value_null());
        JValue inner;
        JValue outer;
        JValue nom;
        JValue k[2];
        uint32_t code[2];
        j_root_push(s, &mod);
        j_root_push(s, &err);
        inner = j_throwable_new(s, err, mk_str(s, "inner"), j_value_null());
        j_root_push(s, &inner);
        outer = j_throwable_new(s, err, mk_str(s, "outer"), inner);
        j_root_push(s, &outer);
        nom = j_throwable_new(s, err, j_value_null(), inner);
        j_root_push(s, &nom);
        k[0] = outer;
        k[1] = nom;
        code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        code[1] = j_vm_encode_op(JO_RET, 0);
        register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 2, code, 2));
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
        j_root_restore(s, mark);
    }
    j_rt_free(s);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_const_view(&r, 0,
                      "throwable(class(\"Err\"), msg=\"outer\", "
                      "cause=throwable(class(\"Err\"), msg=\"inner\"))");
    expect_const_view(&r, 1,
                      "throwable(class(\"Err\"), "
                      "cause=throwable(class(\"Err\"), msg=\"inner\"))");
    run_result_free(&r);

    /* The root module itself used as a constant renders module(<name>). */
    s = new_state();
    {
        size_t mark = j_root_mark(s);
        JValue mod = j_vm_module_new(s, mk_str(s, "modview"));
        JValue k[1];
        uint32_t code[2];
        j_root_push(s, &mod);
        k[0] = mod;
        code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        code[1] = j_vm_encode_op(JO_RET, 0);
        register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 1, code, 2));
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s, mod, path);
        j_root_restore(s, mark);
    }
    j_rt_free(s);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_const_view(&r, 0, "module(\"modview\")");
    run_result_free(&r);

    printf("T-JBC-P-12 instance/throwable views: OK\n");
}

/* ======================================================================== */
/* T-JBC-N-01: usage errors                                                  */
/* ======================================================================== */

static void test_n01_usage_errors(void) {
    RunResult r;
    static const char* const bad_depth[] = {"abc", "-1", "0x10", "1025",
                                            "", " 1", "+1", "1 ", "1.5",
                                            "99999999999999999999"};
    static const char* const bad_items[] = {"abc", "-1", "1048577", "",
                                             "0x10", "99999999999999999999"};
    static const char* const bad_string[] = {
        "abc", "-1", "16777217", "Unlimited", "unlimitedx", "1 ", "0x10"};
    size_t i;

    /* expected subcommand: no args, or the first token is anything that is
     * not info/validate/dump (option-shaped tokens included). */
    r = run_cli(NULL, NULL);
    expect_usage_specific(&r,
                          "expected subcommand 'info', 'validate' or 'dump'");
    run_result_free(&r);
    USAGE_CASE("expected subcommand 'info', 'validate' or 'dump'", "x.jbc");
    USAGE_CASE("expected subcommand 'info', 'validate' or 'dump'",
               "--max-depth", "4");
    USAGE_CASE("expected subcommand 'info', 'validate' or 'dump'", "bogus");
    USAGE_CASE("expected subcommand 'info', 'validate' or 'dump'", "Info");
    USAGE_CASE("expected subcommand 'info', 'validate' or 'dump'", "--bogus");
    USAGE_CASE("expected subcommand 'info', 'validate' or 'dump'", "--json");

    /* no module path */
    USAGE_CASE("no module path given", "info");
    USAGE_CASE("no module path given", "validate");
    USAGE_CASE("no module path given", "dump");
    USAGE_CASE("option '--max-depth' is not valid for subcommand 'info'",
               "info", "--max-depth", "4");

    /* unexpected second positional */
    USAGE_CASE("unexpected argument 'extra'", "info", "m.jbc", "extra");
    USAGE_CASE("unexpected argument 'm2.jbc'", "validate", "m.jbc", "m2.jbc");
    USAGE_CASE("unexpected argument 'x'", "dump", "m.jbc", "--max-depth", "1",
               "x");

    /* unknown options / no -- separator / no = form / no --json */
    USAGE_CASE("unknown option '--bogus'", "info", "m.jbc", "--bogus");
    USAGE_CASE("unknown option '--json'", "validate", "m.jbc", "--json");
    USAGE_CASE("unknown option '--bogus'", "dump", "m.jbc", "--bogus");
    USAGE_CASE("unknown option '--max-depth=4'", "dump", "m.jbc",
               "--max-depth=4");
    USAGE_CASE("unknown option '--max-items=2'", "dump", "m.jbc",
               "--max-items=2");
    USAGE_CASE("unknown option '--max-string=5'", "dump", "m.jbc",
               "--max-string=5");
    USAGE_CASE("unknown option '--'", "info", "m.jbc", "--");
    USAGE_CASE("unknown option '--'", "validate", "--", "m.jbc");
    USAGE_CASE("unknown option '--'", "dump", "m.jbc", "--");
    USAGE_CASE("unknown option '--bogus'", "dump", "--bogus", "m.jbc");

    /* option requires a value (end of line) */
    USAGE_CASE("option '--max-depth' requires a value", "dump", "m.jbc",
               "--max-depth");
    USAGE_CASE("option '--max-items' requires a value", "dump", "--max-items");
    USAGE_CASE("option '--max-string' requires a value", "dump", "m.jbc",
               "--max-string");
    USAGE_CASE("option '--max-items' requires a value", "dump", "--max-depth",
               "1", "--max-items");

    /* duplicate options */
    USAGE_CASE("duplicate option '--max-depth'", "dump", "m.jbc",
               "--max-depth", "1", "--max-depth", "2");
    USAGE_CASE("duplicate option '--max-items'", "dump", "--max-items", "1",
               "--max-items", "2", "m.jbc");
    USAGE_CASE("duplicate option '--max-string'", "dump", "--max-string",
               "unlimited", "--max-string", "5", "m.jbc");
    USAGE_CASE("duplicate option '--help'", "info", "--help", "--help");
    USAGE_CASE("duplicate option '--help'", "info", "m.jbc", "--help",
               "--help");
    USAGE_CASE("duplicate option '--version'", "--version", "--version");
    USAGE_CASE("duplicate option '--help'", "dump", "--help", "--max-items",
               "2", "--help");

    /* invalid numeric values (same grammar as A1: digits only, range cap) */
    for (i = 0; i < ARRAY_LEN(bad_depth); ++i) {
        char spec[512];
        int n = snprintf(spec, sizeof spec,
                         "invalid value '%s' for option '--max-depth'",
                         bad_depth[i]);
        CHECK(n > 0 && (size_t)n < sizeof spec);
        r = run_cli(NULL, "dump", "m.jbc", "--max-depth", bad_depth[i], NULL);
        expect_usage_specific(&r, spec);
        run_result_free(&r);
    }
    for (i = 0; i < ARRAY_LEN(bad_items); ++i) {
        char spec[512];
        int n = snprintf(spec, sizeof spec,
                         "invalid value '%s' for option '--max-items'",
                         bad_items[i]);
        CHECK(n > 0 && (size_t)n < sizeof spec);
        r = run_cli(NULL, "dump", "m.jbc", "--max-items", bad_items[i], NULL);
        expect_usage_specific(&r, spec);
        run_result_free(&r);
    }
    for (i = 0; i < ARRAY_LEN(bad_string); ++i) {
        char spec[512];
        int n = snprintf(spec, sizeof spec,
                         "invalid value '%s' for option '--max-string'",
                         bad_string[i]);
        CHECK(n > 0 && (size_t)n < sizeof spec);
        r = run_cli(NULL, "dump", "m.jbc", "--max-string", bad_string[i],
                    NULL);
        expect_usage_specific(&r, spec);
        run_result_free(&r);
    }

    /* dump-only options under info / validate */
    USAGE_CASE("option '--max-depth' is not valid for subcommand 'info'",
               "info", "m.jbc", "--max-depth", "4");
    USAGE_CASE("option '--max-items' is not valid for subcommand 'info'",
               "info", "m.jbc", "--max-items", "2");
    USAGE_CASE("option '--max-string' is not valid for subcommand 'info'",
               "info", "m.jbc", "--max-string", "8");
    USAGE_CASE("option '--max-depth' is not valid for subcommand 'validate'",
               "validate", "m.jbc", "--max-depth", "4");
    USAGE_CASE("option '--max-items' is not valid for subcommand 'validate'",
               "validate", "m.jbc", "--max-items", "1");
    USAGE_CASE("option '--max-string' is not valid for subcommand 'validate'",
               "validate", "m.jbc", "--max-string", "unlimited");
    USAGE_CASE("option '--max-depth' is not valid for subcommand 'info'",
               "info", "--max-depth");
    USAGE_CASE("option '--max-depth' is not valid for subcommand 'info'",
               "info", "m.jbc", "--max-depth", "abc", "--help");

    /* Errata-C1 ordering: a usage error before the first help/version wins. */
    USAGE_CASE("unknown option '--bogus'", "info", "--bogus", "--help");
    USAGE_CASE("invalid value 'abc' for option '--max-depth'", "dump",
               "--max-depth", "abc", "--help");
    USAGE_CASE("invalid value 'abc' for option '--max-depth'", "dump",
               "m.jbc", "--max-depth", "abc", "--version");
    USAGE_CASE("unexpected argument 'extra'", "info", "m.jbc", "extra",
               "--help");

    printf("T-JBC-N-01 usage errors: OK\n");
}

/* ======================================================================== */
/* T-JBC-N-02: file and load errors (exit 3)                                 */
/* ======================================================================== */

static void expect_cannot_read(const char* sub, const char* path,
                               const char* reason) {
    RunResult r = run_cli(NULL, sub, path, NULL);
    char want[6144];
    int n = snprintf(want, sizeof want,
                     "jadeer-jbc: cannot read '%s': %s\n", path, reason);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_err_exit(&r, 3, want);
    run_result_free(&r);
}

static void expect_version_error(const char* sub, const char* path) {
    RunResult r = run_cli(NULL, sub, path, NULL);
    char want[1400];
    int n = snprintf(want, sizeof want,
                     "jadeer-jbc: unsupported .jbc version '%s'\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_err_exit(&r, 3, want);
    run_result_free(&r);
}

/* VM v3 contract 4.4: a real old-version header gets the dedicated text. */
static void expect_version_number_error(const char* sub, const char* path,
                                        uint32_t version) {
    RunResult r = run_cli(NULL, sub, path, NULL);
    char want[1400];
    int n = snprintf(want, sizeof want,
                     "jadeer-jbc: %s: unsupported .jbc version %lu "
                     "(this tool reads .jbc v3 only)\n",
                     path, (unsigned long)version);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_err_exit(&r, 3, want);
    run_result_free(&r);
}

static void test_n02_file_and_load_errors(void) {
    char path[TMP_PATH_CAP];
    char dir[TMP_PATH_CAP];
    char long_path[4200];
    RunResult r;

    /* Missing file: every subcommand reports the same class-level message. */
    temp_file_path(path, sizeof path, ".jbc");
    expect_cannot_read("validate", path, "file not found");
    expect_cannot_read("info", path, "file not found");
    expect_cannot_read("dump", path, "file not found");

    /* Directory path. */
    temp_dir_path(dir, sizeof dir);
    expect_cannot_read("validate", dir, "i/o error");
    expect_cannot_read("info", dir, "i/o error");

    /* Zero-byte file: shorter than the header -> loader BAD_VERSION. */
    temp_file_path(path, sizeof path, ".jbc");
    write_file_raw(path, "", 0);
    expect_version_error("validate", path);
    expect_version_error("info", path);
    expect_version_error("dump", path);

    /* 64 MiB + 1 byte: rejected by the size pre-check before any allocation
     * (the sparse file only has one written byte). */
    temp_file_path(path, sizeof path, ".jbc");
    write_sparse_oversize_file(path, (size_t)J_BC_MAX_IMAGE_BYTES + 1u);
    expect_cannot_read("validate", path, "file too large");
    expect_cannot_read("info", path, "file too large");
    expect_cannot_read("dump", path, "file too large");

    /* Path over J_PLATFORM_MAX_TEXT_BYTES (4096) -> invalid path. */
    memset(long_path, 'a', 4097);
    long_path[4097] = '\0';
    expect_cannot_read("validate", long_path, "invalid path");
    expect_cannot_read("info", long_path, "invalid path");

    /* Empty path. */
    r = run_cli(NULL, "validate", "", NULL);
    expect_err_exit(&r, 3, "jadeer-jbc: cannot read '': invalid path\n");
    run_result_free(&r);

    printf("T-JBC-N-02 file/load errors: OK\n");
}

/* ======================================================================== */
/* T-JBC-N-03: invalid images (exit 4) and L0 version rejection (exit 3)     */
/* ======================================================================== */

static JValue build_tamper_base(JState* s) {
    size_t mark = j_root_mark(s);
    JValue mod = j_vm_module_new(s, mk_str(s, "tamper"));
    JValue k[2];
    uint32_t code[2];
    char pad[201];
    memset(pad, 'p', 200);
    pad[200] = '\0';
    j_root_push(s, &mod);
    k[0] = mk_strn(s, pad, 200);
    j_root_push(s, &k[0]);
    k[1] = j_value_bool(true);
    code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
    code[1] = j_vm_encode_op(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 2, code, 2));
    j_root_restore(s, mark);
    return mod;
}

static void expect_bad_image(const char* sub, const char* path) {
    RunResult r = run_cli(NULL, sub, path, NULL);
    char want[1400];
    int n = snprintf(want, sizeof want,
                     "jadeer-jbc: invalid bytecode image '%s'\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_err_exit(&r, 4, want);
    run_result_free(&r);
}

static void test_n03_invalid_images(void) {
    JState* s = new_state();
    JValue mod = build_tamper_base(s);
    char* bytes = NULL;
    size_t len = 0;
    unsigned char* work;
    unsigned char* ext;
    size_t body = 0;
    char path[TMP_PATH_CAP];

    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    CHECK(bytes != NULL && len > 96);
    j_rt_free(s);
    work = (unsigned char*)malloc(len + 8u);
    CHECK(work != NULL);
    temp_file_path(path, sizeof path, ".jbc");

    /* L0: version-class rejection (Errata-J1: gate BAD_VERSION -> exit 3). */
    memcpy(work, bytes, len);
    work[0] = (unsigned char)'X';
    write_file_raw(path, (const char*)work, len);
    expect_version_error("validate", path);
    expect_version_error("info", path);

    memcpy(work, bytes, len);
    test_wr32(work + 8u, 2u); /* VM v3: old version 2 is rejected */
    write_file_raw(path, (const char*)work, len);
    expect_version_number_error("validate", path, 2u);
    expect_version_number_error("dump", path, 2u);

    memcpy(work, bytes, len);
    test_wr32(work + 12u, test_rd32(work + 12u) | 2u);
    write_file_raw(path, (const char*)work, len);
    expect_version_error("validate", path);

    memcpy(work, bytes, len);
    test_wr32(work + 28u, 0x80000000u);
    write_file_raw(path, (const char*)work, len);
    expect_version_error("validate", path);

    /* L1 checksum flip: pure BAD_ENCODING, exit 4. */
    memcpy(work, bytes, len);
    work[len - 3u] ^= 0x80u;
    write_file_raw(path, (const char*)work, len);
    expect_bad_image("validate", path);
    expect_bad_image("info", path);
    expect_bad_image("dump", path);

    /* L2 truncations (all still leave a parseable 32-byte header). */
    write_file_raw(path, bytes, len - 32u);
    expect_bad_image("validate", path);
    write_file_raw(path, bytes, len - 64u);
    expect_bad_image("validate", path);
    write_file_raw(path, bytes, len / 2u);
    expect_bad_image("validate", path);

    /* Trailing garbage after the checksum: records must exactly fill the
     * non-checksum region (L2). */
    ext = (unsigned char*)malloc(len + 4u);
    CHECK(ext != NULL);
    memcpy(ext, bytes, len);
    memset(ext + len, 0, 4u);
    test_fix_checksum(ext, len + 4u);
    write_file_raw(path, (const char*)ext, len + 4u);
    expect_bad_image("validate", path);
    expect_bad_image("dump", path);
    free(ext);

    /* L5: invalid UTF-8 in a string record (checksum repaired). */
    memcpy(work, bytes, len);
    (void)find_record_offset((const unsigned char*)bytes, len, 0x04u, &body);
    work[body + 4u] = 0xFFu;
    test_fix_checksum(work, len);
    write_file_raw(path, (const char*)work, len);
    expect_bad_image("validate", path);

    /* L4: BOOL body value 2 (checksum repaired). */
    memcpy(work, bytes, len);
    (void)find_record_offset((const unsigned char*)bytes, len, 0x01u, &body);
    work[body] = 2u;
    test_fix_checksum(work, len);
    write_file_raw(path, (const char*)work, len);
    expect_bad_image("validate", path);

    /* L3: function name ref out of range (checksum repaired). */
    memcpy(work, bytes, len);
    (void)find_record_offset((const unsigned char*)bytes, len, 0x0Au, &body);
    test_wr32(work + body, 0xFFFFFFFEu);
    test_fix_checksum(work, len);
    write_file_raw(path, (const char*)work, len);
    expect_bad_image("validate", path);

    /* L7: local_count < arity (checksum repaired). */
    memcpy(work, bytes, len);
    (void)find_record_offset((const unsigned char*)bytes, len, 0x0Au, &body);
    test_wr32(work + body + 4u, 1u); /* arity = 1, local_count stays 0 */
    test_fix_checksum(work, len);
    write_file_raw(path, (const char*)work, len);
    expect_bad_image("validate", path);
    expect_bad_image("info", path);

    /* The untouched copy is still valid (mutation helper sanity). */
    write_file_raw(path, bytes, len);
    {
        RunResult r = run_cli(NULL, "validate", path, NULL);
        char want[TMP_PATH_CAP + 32];
        int n = snprintf(want, sizeof want, "valid %s\n", path);
        CHECK(n > 0 && (size_t)n < sizeof want);
        expect_success_text(&r, want);
        run_result_free(&r);
    }

    free(work);
    j_bc_free(bytes);

    printf("T-JBC-N-03 invalid images: OK\n");
}

/* ======================================================================== */
/* T-JBC-N-04: channel purity                                                */
/* ======================================================================== */

static void test_n04_channel_purity(void) {
    JState* s = new_state();
    JValue mod = build_simple_module(s, "purity", "main");
    char path[TMP_PATH_CAP];
    char missing[TMP_PATH_CAP];
    RunResult r;

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    /* Success path: stderr is empty (info / validate / dump). */
    r = run_cli(NULL, "validate", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    CHECK(r.out_len > 0);
    run_result_free(&r);

    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    run_result_free(&r);

    /* Error paths: stdout is empty. */
    temp_file_path(missing, sizeof missing, ".jbc");
    r = run_cli(NULL, "validate", missing, NULL);
    expect_exit_code(&r, 3);
    expect_stdout_bytes(&r, "", 0);
    run_result_free(&r);

    r = run_cli(NULL, "info", missing, NULL);
    expect_exit_code(&r, 3);
    expect_stdout_bytes(&r, "", 0);
    run_result_free(&r);

    r = run_cli(NULL, "bogus-subcommand", NULL);
    expect_exit_code(&r, 2);
    expect_stdout_bytes(&r, "", 0);
    run_result_free(&r);

    r = run_cli(NULL, "--help", "--help", NULL);
    expect_exit_code(&r, 2);
    expect_stdout_bytes(&r, "", 0);
    run_result_free(&r);

    printf("T-JBC-N-04 channel purity: OK\n");
}

/* ======================================================================== */
/* T-JBC-GC-01: validate churn (j_rt_new -> j_bc_load -> j_rt_free)          */
/* ======================================================================== */

static void test_gc01_validate_churn(void) {
    JState* s = new_state();
    JValue mod = build_simple_module(s, "churn", "main");
    char* bytes = NULL;
    size_t len = 0;
    unsigned char* bad;
    int i;

    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    CHECK(bytes != NULL && len > 40);
    j_rt_free(s);
    bad = (unsigned char*)malloc(len);
    CHECK(bad != NULL);
    memcpy(bad, bytes, len);
    bad[len - 3u] ^= 0x80u;

    for (i = 0; i < 2000; ++i) {
        JState* st = j_rt_new();
        JValue loaded = j_value_null();
        JResult lr;
        CHECK(st != NULL);
        if ((i & 1) == 0) {
            lr = j_bc_load(st, bytes, len, &loaded);
            CHECK(lr == JR_OK);
        } else {
            lr = j_bc_load(st, (const char*)bad, len, &loaded);
            CHECK(lr == JR_ERR_BAD_ENCODING);
        }
        j_rt_free(st);
    }

    free(bad);
    j_bc_free(bytes);
    printf("T-JBC-GC-01 validate churn (2000 rounds): OK\n");
}

/* ======================================================================== */
/* T-JBC-GC-02: one 16 MiB string (the format's per-string maximum)          */
/* ======================================================================== */

static void test_gc02_big_string(void) {
    const size_t big_n = (size_t)J_BC_MAX_STRING_BYTES;
    char* big;
    JState* s;
    JValue mod;
    JValue sv;
    JValue k[1];
    uint32_t code[2];
    char path[TMP_PATH_CAP];
    char want[TMP_PATH_CAP + 32];
    RunResult r;
    int n;

    big = (char*)malloc(big_n);
    CHECK(big != NULL);
    memset(big, 'A', big_n);

    s = new_state();
    mod = j_vm_module_new(s, mk_str(s, "bigstr"));
    /* Host discipline (JADEER_AUTO_GC_CONTRACT GC-S-1/S-3): keep every
     * handle rooted across subsequent allocation safe points.  The byte
     * accounting of the 16 MiB string guarantees that the very next
     * allocation triggers a collection under the aggressive
     * configuration, so an unrooted module handle here would be swept. */
    j_root_push(s, &mod);
    CHECK(j_string_new(s, big, big_n, &sv) == JR_OK);
    j_root_push(s, &sv);
    free(big);
    k[0] = sv;
    code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
    code[1] = j_vm_encode_op(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 1, code, 2));
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_root_restore(s, j_root_mark(s) - 2);
    j_rt_free(s);

    n = snprintf(want, sizeof want, "valid %s\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    r = run_cli(NULL, "validate", path, NULL);
    expect_success_text(&r, want);
    run_result_free(&r);

    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    run_result_free(&r);

    /* Default max-string 64: the view shows 64 bytes and the marker. */
    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    CHECK(r.out_len < big_n);
    expect_stdout_contains(&r, "\xE2\x80\xA6(+16777152 bytes)");
    CHECK(count_stdout_occurrences(&r, "\xE2\x80\xA6(+16777152 bytes)") >=
          2u);
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, "--max-string", "100", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    expect_stdout_contains(&r, "\xE2\x80\xA6(+16777116 bytes)");
    run_result_free(&r);

    /* --max-string unlimited emits the whole string in the pool line and in
     * the consts view. */
    r = run_cli(NULL, "dump", path, "--max-string", "unlimited", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    CHECK(r.out_len > big_n * 2u);
    run_result_free(&r);
    printf("T-JBC-GC-02 16 MiB string: OK\n");
}

/* ======================================================================== */
/* T-JBC-GC-03: cyclic topology (array self-ref, dict cycle, fn self const)  */
/* ======================================================================== */

static JValue build_cycles_module(JState* s) {
    size_t mark = j_root_mark(s);
    JValue mod = j_vm_module_new(s, mk_str(s, "cycles"));
    JValue arr = j_array_new(s);
    JValue d1 = j_dict_new(s);
    JValue d2 = j_dict_new(s);
    bool inserted = false;
    JValue k[4];
    uint32_t code[2];
    JValue fn;
    j_root_push(s, &mod);
    j_root_push(s, &arr);
    j_root_push(s, &d1);
    j_root_push(s, &d2);
    j_array_push(s, arr, arr); /* array self-reference */
    CHECK(j_dict_put(s, d1, mk_str(s, "b"), d2, &inserted) == JR_OK);
    CHECK(j_dict_put(s, d2, mk_str(s, "a"), d1, &inserted) == JR_OK);
    k[0] = arr;
    k[1] = d2;
    k[2] = d1;
    k[3] = j_value_null();
    code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
    code[1] = j_vm_encode_op(JO_RET, 0);
    fn = mk_fn(s, "main", 0, 0, k, 4, code, 2);
    j_root_push(s, &fn);
    j_vm_function_set_const(s, fn, 3, fn); /* fn constant self-reference */
    register_fn(s, mod, fn);
    j_root_restore(s, mark);
    return mod;
}

static void test_gc03_cyclic_topology(void) {
    JState* s = new_state();
    JValue mod = build_cycles_module(s);
    char path[TMP_PATH_CAP];
    RunResult r;

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, "validate", path, NULL);
    {
        char want[TMP_PATH_CAP + 32];
        int n = snprintf(want, sizeof want, "valid %s\n", path);
        CHECK(n > 0 && (size_t)n < sizeof want);
        expect_success_text(&r, want);
    }
    run_result_free(&r);

    r = run_cli(NULL, "info", path, NULL);
    expect_success_any(&r);
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    /* depth-bounded convergence: 4 composite levels, then the pool ref */
    expect_stdout_contains(&r,
                           "array(1)[array(1)[array(1)[array(1)[#");
    expect_stdout_contains(
        &r, "dict(1){\"a\": dict(1){\"b\": dict(1){\"a\": dict(1){\"b\": #");
    expect_const_view(&r, 3, "fn(\"main\")");
    /* pool records are flat: the self-referencing array is one line */
    expect_stdout_contains(&r, "array len=1 refs=[#");
    run_result_free(&r);

    printf("T-JBC-GC-03 cyclic topology: OK\n");
}

/* ======================================================================== */
/* T-JBC-GC-04: --max-depth 1024 upper bound on a cyclic graph              */
/* ======================================================================== */

static void test_gc04_depth_1024(void) {
    JState* s = new_state();
    JValue mod = build_cycles_module(s);
    char path[TMP_PATH_CAP];
    RunResult r;

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    r = run_cli(NULL, "dump", path, "--max-depth", "1024", NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    {
        size_t narray = count_stdout_occurrences(&r, "array(1)[");
        /* Two value views render the same chain: the consts line and the
         * JO_LOAD_CONST annotation of instruction 0. */
        if (narray != 2048u) {
            fprintf(stderr, "depth-1024 array count = %zu (stdout %zu bytes)\n",
                    narray, r.out_len);
        }
        CHECK(narray == 2048u);
    }
    expect_stdout_contains(&r, "#");
    run_result_free(&r);

    printf("T-JBC-GC-04 --max-depth 1024: OK\n");
}

/* ======================================================================== */
/* T-JBC-GC-05: stdout write failure -> exit 5 "output error"                */
/* ======================================================================== */

static void test_gc05_output_error(void) {
    JState* s = new_state();
    JValue mod = build_simple_module(s, "outerr", "main");
    char path[TMP_PATH_CAP];
    RunResult r;

    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_rt_free(s);

    {
        const char* args[2];
        args[0] = "validate";
        args[1] = path;
        r = run_cli_bad_stdout(args, 2);
        expect_exit_code(&r, 5);
        expect_stderr_text(&r, "jadeer-jbc: output error\n");
        run_result_free(&r);
    }
    {
        const char* args[2];
        args[0] = "dump";
        args[1] = path;
        r = run_cli_bad_stdout(args, 2);
        expect_exit_code(&r, 5);
        expect_stderr_text(&r, "jadeer-jbc: output error\n");
        run_result_free(&r);
    }
    {
        const char* args[1];
        args[0] = "--help";
        r = run_cli_bad_stdout(args, 1);
        expect_exit_code(&r, 5);
        expect_stderr_text(&r, "jadeer-jbc: output error\n");
        run_result_free(&r);
    }

    printf("T-JBC-GC-05 output error: OK\n");
}

/* ======================================================================== */
/* RN-J: jadeer-jbc v2 grammar (contract 9 / 12 RN-J-P-09, N-08)             */
/* ======================================================================== */

static JValue build_rnj_v2_module(JState* s) {
    size_t mark = j_root_mark(s);
    JValue mod = j_vm_module_new(s, mk_str(s, "rnj"));
    JValue k[5];
    JValue h;
    JValue miss = mk_str(s, "jadeer_jbc_missing_rnj");
    JValue out = j_value_null();
    JValue cls;
    JValue throwable;
    JValue runner;
    JValue mname[1];
    JValue mfns[1];
    uint32_t code[2];

    j_root_push(s, &mod);
    j_root_push(s, &miss);
    j_root_push(s, &out);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    h = j_host_builtin(s, "fs.read_text", 12);
    j_root_push(s, &h);
    CHECK(h.tag == JV_FUNCTION);
    /* provoke a Host exception to obtain the frozen HostNotFound class */
    CHECK(j_function_call(s, h, &miss, 1, &out) == JR_ERR_THROWN);
    cls = j_throwable_class(s, out);
    j_root_push(s, &cls);
    throwable = j_throwable_new(s, cls, mk_str(s, "boom"), j_value_null());
    j_root_push(s, &throwable);
    runner = mk_class(s, "Runner", j_value_null());
    j_root_push(s, &runner);
    mname[0] = mk_str(s, "run");
    j_root_push(s, &mname[0]);
    mfns[0] = j_host_builtin(s, "proc.args", 9);
    j_root_push(s, &mfns[0]);
    j_class_set_method_table(s, runner, mname, mfns, 1);

    k[0] = h;
    k[1] = j_host_builtin(s, "proc.args", 9);
    k[2] = cls;
    k[3] = throwable;
    k[4] = runner;
    code[0] = j_vm_encode_op(JO_LOAD_NULL, 0);
    code[1] = j_vm_encode_op(JO_RET, 0);
    register_fn(s, mod, mk_fn(s, "main", 0, 0, k, 5, code, 2));
    j_root_restore(s, mark);
    return mod;
}

/* Pool index of the first record with the given tag (UINT32_MAX if none). */
static uint32_t rnj_find_tag_index(const unsigned char* bytes, size_t len,
                                   unsigned tag) {
    uint32_t pc = test_rd32(bytes + 16u);
    uint32_t flags = test_rd32(bytes + 12u);
    size_t end = len - (((flags & 1u) != 0) ? 8u : 0u);
    size_t pos = 32u;
    uint32_t i;
    for (i = 0; i < pc; ++i) {
        unsigned t = bytes[pos];
        uint32_t bl = test_rd32(bytes + pos + 1u);
        if (t == tag) return i;
        pos += 5u + (size_t)bl;
        CHECK(pos <= end);
    }
    return UINT32_MAX;
}

/* Pool index of the first STRING record whose bytes equal `text`. */
static uint32_t rnj_find_string_index(const unsigned char* bytes, size_t len,
                                      const char* text) {
    uint32_t pc = test_rd32(bytes + 16u);
    uint32_t flags = test_rd32(bytes + 12u);
    size_t end = len - (((flags & 1u) != 0) ? 8u : 0u);
    size_t pos = 32u;
    size_t tn = strlen(text);
    uint32_t i;
    for (i = 0; i < pc; ++i) {
        unsigned t = bytes[pos];
        uint32_t bl = test_rd32(bytes + pos + 1u);
        if (t == 0x04u && bl >= 4u) {
            uint32_t n = test_rd32(bytes + pos + 5u);
            if ((size_t)n == tn && bl == 4u + n &&
                memcmp(bytes + pos + 9u, text, tn) == 0) {
                return i;
            }
        }
        pos += 5u + (size_t)bl;
        CHECK(pos <= end);
    }
    return UINT32_MAX;
}

static void expect_missing_builtin(const char* sub, const char* path) {
    RunResult r = run_cli(NULL, sub, path, NULL);
    char want[1400];
    int n = snprintf(want, sizeof want,
                     "jadeer-jbc: missing builtin '%s'\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    expect_err_exit(&r, 3, want);
    run_result_free(&r);
}

static void test_rnj_tool_v2_grammar(void) {
    JState* s = new_state();
    JValue mod = build_rnj_v2_module(s);
    char* bytes = NULL;
    size_t len = 0;
    char path[TMP_PATH_CAP];
    char want[TMP_PATH_CAP + 32];
    RunResult r;
    RunResult r2;
    int n;

    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    CHECK(bytes != NULL && len > 64u);
    CHECK(test_rd32((const unsigned char*)bytes + 8u) == 3u);
    j_rt_free(s);
    temp_file_path(path, sizeof path, ".jbc");
    write_file_raw(path, bytes, len);

    /* validate: gate injects CORE, a v2 image is valid. */
    n = snprintf(want, sizeof want, "valid %s\n", path);
    CHECK(n > 0 && (size_t)n < sizeof want);
    r = run_cli(NULL, "validate", path, NULL);
    expect_success_text(&r, want);
    run_result_free(&r);

    /* info: format v2 and the appended counts keys. */
    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_stdout_contains(&r, "format: JADEERBC v3\n");
    expect_stdout_contains(
        &r,
        "counts: null=0 bool=0 float=0 bigint=0 string=8 array=0 tuple=0 "
        "dict=0 set=0 class=1 throwable=1 object=0 fn=1 builtin=2 "
        "hostclass=1\n");
    expect_output_hygiene(&r);
    run_result_free(&r);

    /* dump: record lines, value views, host-builtin method row, hygiene. */
    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_stdout_contains(&r, " builtin \"fs.read_text\"\n");
    expect_stdout_contains(&r, " hostclass \"HostNotFound\"\n");
    expect_stdout_contains(&r, "builtin(\"fs.read_text\")");
    expect_stdout_contains(&r, "hostclass(\"HostNotFound\")");
    expect_stdout_contains(&r, "    methods: \"run\" -> #");
    expect_output_hygiene(&r);

    /* determinism: two dump runs are byte-identical. */
    r2 = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r2, 0);
    CHECK(r2.out_len == r.out_len &&
          memcmp(r2.out, r.out, r.out_len) == 0);
    run_result_free(&r2);
    run_result_free(&r);

    /* ---- N-08: structural/reference/binding negative images ---- */
    {
        unsigned char* work = (unsigned char*)malloc(len);
        size_t body_at = 0;
        uint32_t fn_idx;
        uint32_t rnj_idx;
        CHECK(work != NULL);

        /* HOST_BUILTIN name_ref not a STRING -> BAD_ENCODING exit 4 */
        CHECK(rnj_find_tag_index((const unsigned char*)bytes, len, 0x0Cu) !=
              UINT32_MAX);
        fn_idx = rnj_find_tag_index((const unsigned char*)bytes, len, 0x0Au);
        CHECK(fn_idx != UINT32_MAX);
        find_record_offset((const unsigned char*)bytes, len, 0x0Cu, &body_at);
        memcpy(work, bytes, len);
        test_wr32(work + body_at, fn_idx);
        test_fix_checksum(work, len);
        write_file_raw(path, (const char*)work, len);
        expect_bad_image("validate", path);
        expect_bad_image("info", path);

        /* HOST_BUILTIN body_len != 4 -> BAD_ENCODING exit 4 */
        memcpy(work, bytes, len);
        test_wr32(work + body_at - 4u, 5u);
        test_fix_checksum(work, len);
        write_file_raw(path, (const char*)work, len);
        expect_bad_image("validate", path);
        expect_bad_image("dump", path);

        /* registered-name miss: point the name at the module name STRING */
        rnj_idx = rnj_find_string_index((const unsigned char*)bytes, len,
                                        "rnj");
        CHECK(rnj_idx != UINT32_MAX);
        memcpy(work, bytes, len);
        test_wr32(work + body_at, rnj_idx);
        test_fix_checksum(work, len);
        write_file_raw(path, (const char*)work, len);
        expect_missing_builtin("validate", path);
        expect_missing_builtin("info", path);
        expect_missing_builtin("dump", path);
        free(work);
    }

    j_bc_free(bytes);
    printf("RN-J tool v2 grammar/negatives: OK\n");
}

/* RN-J 搂18: the six appended str.* names are ordinary registered builtins
 * for the tool gate; info/dump report them without any count-table change. */
static void test_rnj_str_tool_names(void) {
    static const char* const names[6] = {
        "str.len", "str.at", "str.starts_with", "str.ends_with",
        "str.from_int", "str.from_bool"
    };
    JState* s = new_state();
    JValue mod = j_vm_module_new(s, mk_str(s, "rnjs"));
    JValue k[6];
    uint32_t c[13];
    JValue fn;
    char* bytes = NULL;
    size_t len = 0;
    char path[TMP_PATH_CAP];
    RunResult r;
    size_t i;
    size_t mark = j_root_mark(s);

    j_root_push(s, &mod);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    for (i = 0; i < 6u; ++i) {
        k[i] = j_host_builtin(s, names[i], strlen(names[i]));
        CHECK(k[i].tag == JV_FUNCTION);
        j_root_push(s, &k[i]);
        c[i * 2u] = j_vm_encode_op(JO_LOAD_CONST, (uint32_t)i);
        c[i * 2u + 1u] = j_vm_encode_op(JO_POP, 0);
    }
    c[12] = j_vm_encode_op(JO_RET, 0);
    fn = mk_fn(s, "main", 0, 0, k, 6, c, 13);
    register_fn(s, mod, fn);
    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    CHECK(len > 32u);
    CHECK(test_rd32((const unsigned char*)bytes + 8u) == 3u);
    j_rt_free(s);
    temp_file_path(path, sizeof path, ".jbc");
    write_file_raw(path, bytes, len);

    r = run_cli(NULL, "validate", path, NULL);
    expect_exit_code(&r, 0);
    expect_stdout_contains(&r, "valid ");
    expect_stderr_text(&r, "");
    run_result_free(&r);

    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_stdout_contains(&r, "format: JADEERBC v3\n");
    expect_stdout_contains(&r, "builtin=6 hostclass=0\n");
    expect_output_hygiene(&r);
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    for (i = 0; i < 6u; ++i) {
        char rec[128];
        char view[128];
        int n1 = snprintf(rec, sizeof rec, " builtin \"%s\"\n", names[i]);
        int n2 = snprintf(view, sizeof view, "builtin(\"%s\")", names[i]);
        CHECK(n1 > 0 && (size_t)n1 < sizeof rec);
        CHECK(n2 > 0 && (size_t)n2 < sizeof view);
        expect_stdout_contains(&r, rec);
        expect_stdout_contains(&r, view);
    }
    expect_output_hygiene(&r);
    run_result_free(&r);

    j_bc_free(bytes);
    printf("RN-J 搂18 str/format builtin names via jadeer-jbc: OK\n");
}

/* RN-J 搂19: str.utf8_bytes / num.float_bits are ordinary registered
 * builtins for the tool gate; info/dump report them without any count-table
 * change (the gate injects CORE, which now contains 26 builtins). */
static void test_rnj_stage2_tool_names(void) {
    static const char* const names[2] = {
        "str.utf8_bytes", "num.float_bits"
    };
    JState* s = new_state();
    JValue mod = j_vm_module_new(s, mk_str(s, "rnjs2"));
    JValue k[2];
    uint32_t c[5];
    JValue fn;
    char* bytes = NULL;
    size_t len = 0;
    char path[TMP_PATH_CAP];
    RunResult r;
    size_t i;
    size_t mark = j_root_mark(s);

    j_root_push(s, &mod);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    for (i = 0; i < 2u; ++i) {
        k[i] = j_host_builtin(s, names[i], strlen(names[i]));
        CHECK(k[i].tag == JV_FUNCTION);
        j_root_push(s, &k[i]);
        c[i * 2u] = j_vm_encode_op(JO_LOAD_CONST, (uint32_t)i);
        c[i * 2u + 1u] = j_vm_encode_op(JO_POP, 0);
    }
    c[4] = j_vm_encode_op(JO_RET, 0);
    fn = mk_fn(s, "main", 0, 0, k, 2, c, 5);
    register_fn(s, mod, fn);
    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    CHECK(len > 32u);
    CHECK(test_rd32((const unsigned char*)bytes + 8u) == 3u);
    j_rt_free(s);
    temp_file_path(path, sizeof path, ".jbc");
    write_file_raw(path, bytes, len);

    r = run_cli(NULL, "validate", path, NULL);
    expect_exit_code(&r, 0);
    expect_stdout_contains(&r, "valid ");
    expect_stderr_text(&r, "");
    run_result_free(&r);

    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_stdout_contains(&r, "format: JADEERBC v3\n");
    expect_stdout_contains(&r, "builtin=2 hostclass=0\n");
    expect_output_hygiene(&r);
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    for (i = 0; i < 2u; ++i) {
        char rec[128];
        char view[128];
        int n1 = snprintf(rec, sizeof rec, " builtin \"%s\"\n", names[i]);
        int n2 = snprintf(view, sizeof view, "builtin(\"%s\")", names[i]);
        CHECK(n1 > 0 && (size_t)n1 < sizeof rec);
        CHECK(n2 > 0 && (size_t)n2 < sizeof view);
        expect_stdout_contains(&r, rec);
        expect_stdout_contains(&r, view);
    }
    expect_output_hygiene(&r);
    run_result_free(&r);

    j_bc_free(bytes);
    printf("RN-J 搂19 utf8_bytes/float_bits builtin names via jadeer-jbc: OK\n");
}

/* RN-J 搂20: bytes.concat / bytes.fnv1a64 are ordinary registered builtins
 * for the tool gate; info/dump report them without any count-table change
 * (the gate injects CORE, which now contains 26 builtins). */
static void test_rnj_stage3_tool_names(void) {
    static const char* const names[2] = {
        "bytes.concat", "bytes.fnv1a64"
    };
    JState* s = new_state();
    JValue mod = j_vm_module_new(s, mk_str(s, "rnjs3"));
    JValue k[2];
    uint32_t c[5];
    JValue fn;
    char* bytes = NULL;
    size_t len = 0;
    char path[TMP_PATH_CAP];
    RunResult r;
    size_t i;
    size_t mark = j_root_mark(s);

    j_root_push(s, &mod);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    for (i = 0; i < 2u; ++i) {
        k[i] = j_host_builtin(s, names[i], strlen(names[i]));
        CHECK(k[i].tag == JV_FUNCTION);
        j_root_push(s, &k[i]);
        c[i * 2u] = j_vm_encode_op(JO_LOAD_CONST, (uint32_t)i);
        c[i * 2u + 1u] = j_vm_encode_op(JO_POP, 0);
    }
    c[4] = j_vm_encode_op(JO_RET, 0);
    fn = mk_fn(s, "main", 0, 0, k, 2, c, 5);
    register_fn(s, mod, fn);
    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    CHECK(len > 32u);
    CHECK(test_rd32((const unsigned char*)bytes + 8u) == 3u);
    j_rt_free(s);
    temp_file_path(path, sizeof path, ".jbc");
    write_file_raw(path, bytes, len);

    r = run_cli(NULL, "validate", path, NULL);
    expect_exit_code(&r, 0);
    expect_stdout_contains(&r, "valid ");
    expect_stderr_text(&r, "");
    run_result_free(&r);

    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_stdout_contains(&r, "format: JADEERBC v3\n");
    expect_stdout_contains(&r, "builtin=2 hostclass=0\n");
    expect_output_hygiene(&r);
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    for (i = 0; i < 2u; ++i) {
        char rec[128];
        char view[128];
        int n1 = snprintf(rec, sizeof rec, " builtin \"%s\"\n", names[i]);
        int n2 = snprintf(view, sizeof view, "builtin(\"%s\")", names[i]);
        CHECK(n1 > 0 && (size_t)n1 < sizeof rec);
        CHECK(n2 > 0 && (size_t)n2 < sizeof view);
        expect_stdout_contains(&r, rec);
        expect_stdout_contains(&r, view);
    }
    expect_output_hygiene(&r);
    run_result_free(&r);

    j_bc_free(bytes);
    printf("RN-J 搂20 bytes/concat builtin names via jadeer-jbc: OK\n");
}

/* Closures batch 6: the four new opcodes and the extended JO_IS_TAG
 * selectors appear in dump output, validate accepts them and the tool
 * refuses out-of-range selectors / nonzero operands on the wire. */
static void test_closure_tool_names(void) {
    JState* s = new_state();
    size_t mark = j_root_mark(s);
    JValue mod = j_vm_module_new(s, mk_str(s, "c6"));
    JValue lam;
    JValue caps;
    JValue k[2];
    uint32_t lc[2];
    uint32_t mc[32];
    size_t n = 0;
    JValue mainfn;
    char path[TMP_PATH_CAP];
    RunResult r;
    unsigned sel;

    j_root_push(s, &mod);
    lc[0] = j_vm_encode_op(JO_LOAD_NULL, 0);
    lc[1] = j_vm_encode_op(JO_RET, 0);
    lam = mk_fn(s, "c6$lambda$0", 1, 2, NULL, 0, lc, 2);
    j_root_push(s, &lam);
    register_fn(s, mod, lam);
    caps = j_array_new(s);
    j_root_push(s, &caps);
    k[0] = lam;
    k[1] = caps;

    mc[n++] = j_vm_encode_op(JO_LOAD_CONST, 0);
    mc[n++] = j_vm_encode_op(JO_LOAD_CONST, 1);
    mc[n++] = j_vm_encode_op(JO_MAKE_CLOSURE, 0);
    mc[n++] = j_vm_encode_op(JO_IS_CALLABLE, 0);
    mc[n++] = j_vm_encode_op(JO_CALLABLE_ARITY, 0);
    mc[n++] = j_vm_encode_op(JO_POP, 0);
    mc[n++] = j_vm_encode_op(JO_LOAD_CONST, 0);
    mc[n++] = j_vm_encode_op(JO_LOAD_CONST, 0);
    mc[n++] = j_vm_encode_op(JO_BIND_METHOD, 0);
    mc[n++] = j_vm_encode_op(JO_POP, 0);
    for (sel = 3; sel <= 6; ++sel) {
        mc[n++] = j_vm_encode_op(JO_LOAD_TRUE, 0);
        mc[n++] = j_vm_encode_op(JO_IS_TAG, sel);
        mc[n++] = j_vm_encode_op(JO_POP, 0);
    }
    mc[n++] = j_vm_encode_op(JO_LOAD_NULL, 0);
    mc[n++] = j_vm_encode_op(JO_RET, 0);
    mainfn = mk_fn(s, "main", 0, 0, k, 2, mc, n);
    j_root_push(s, &mainfn);
    register_fn(s, mod, mainfn);
    CHECK(j_vm_validate(s, mainfn) == JR_OK);
    temp_file_path(path, sizeof path, ".jbc");
    save_mod_file(s, mod, path);
    j_root_restore(s, mark);
    j_rt_free(s);

    r = run_cli(NULL, "validate", path, NULL);
    expect_exit_code(&r, 0);
    expect_stdout_contains(&r, "valid ");
    expect_stderr_text(&r, "");
    run_result_free(&r);

    r = run_cli(NULL, "dump", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_stdout_contains(&r, "JO_IS_CALLABLE");
    expect_stdout_contains(&r, "JO_MAKE_CLOSURE");
    expect_stdout_contains(&r, "JO_CALLABLE_ARITY");
    expect_stdout_contains(&r, "JO_BIND_METHOD");
    expect_stdout_contains(&r, "; tag=int");
    expect_stdout_contains(&r, "; tag=float");
    expect_stdout_contains(&r, "; tag=bool");
    expect_stdout_contains(&r, "; tag=String");
    expect_output_hygiene(&r);
    run_result_free(&r);

    r = run_cli(NULL, "info", path, NULL);
    expect_exit_code(&r, 0);
    expect_stderr_text(&r, "");
    expect_output_hygiene(&r);
    run_result_free(&r);

    /* selector 7 is invalid on the wire. */
    {
        uint32_t one[4];
        JState* s2 = new_state();
        size_t mark2 = j_root_mark(s2);
        JValue m2 = j_vm_module_new(s2, mk_str(s2, "c6bad"));
        JValue fn2;
        j_root_push(s2, &m2);
        one[0] = j_vm_encode_op(JO_LOAD_TRUE, 0);
        one[1] = j_vm_encode_op(JO_POP, 0);
        one[2] = j_vm_encode_op(JO_LOAD_NULL, 0);
        one[3] = j_vm_encode_op(JO_RET, 0);
        fn2 = mk_fn(s2, "main", 0, 0, NULL, 0, one, 4);
        register_fn(s2, m2, fn2);
        /* Patch the validated in-memory code to an invalid selector before
         * saving: the write itself does not re-validate, the loader does. */
        ((JBytecodeFunction*)fn2.as.ptr)->code[1] =
            j_vm_encode_op(JO_IS_TAG, 7);
        temp_file_path(path, sizeof path, ".jbc");
        save_mod_file(s2, m2, path);
        j_root_restore(s2, mark2);
        j_rt_free(s2);
        r = run_cli(NULL, "validate", path, NULL);
        expect_exit_code(&r, 4);
        CHECK(strstr(r.err, "invalid bytecode image") != NULL);
        run_result_free(&r);
    }
    /* nonzero operand on each of the four new opcodes is invalid. */
    {
        static const JOp ops[4] = {JO_IS_CALLABLE, JO_MAKE_CLOSURE,
                                   JO_CALLABLE_ARITY, JO_BIND_METHOD};
        size_t i;
        for (i = 0; i < 4u; ++i) {
            uint32_t one[4];
            JState* s2 = new_state();
            size_t mark2 = j_root_mark(s2);
            JValue m2 = j_vm_module_new(s2, mk_str(s2, "c6badop"));
            JValue fn2;
            j_root_push(s2, &m2);
            one[0] = j_vm_encode_op(JO_LOAD_TRUE, 0);
            one[1] = j_vm_encode_op(JO_POP, 0);
            one[2] = j_vm_encode_op(JO_LOAD_NULL, 0);
            one[3] = j_vm_encode_op(JO_RET, 0);
            fn2 = mk_fn(s2, "main", 0, 0, NULL, 0, one, 4);
            register_fn(s2, m2, fn2);
            ((JBytecodeFunction*)fn2.as.ptr)->code[1] =
                j_vm_encode_op(ops[i], 1);
            temp_file_path(path, sizeof path, ".jbc");
            save_mod_file(s2, m2, path);
            j_root_restore(s2, mark2);
            j_rt_free(s2);
            r = run_cli(NULL, "validate", path, NULL);
            expect_exit_code(&r, 4);
            CHECK(strstr(r.err, "invalid bytecode image") != NULL);
            run_result_free(&r);
        }
    }
    printf("closures batch 6 opcode names/validate via jadeer-jbc: OK\n");
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the aggressive automatic-GC configurations (JADEER_AUTO_GC
     * contract GC-T-D3).  A silent runtime abort() then exits the process
     * immediately instead. */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    CHECK(argc >= 2);
    /* Diagnostics: stream section progress even when stdout is redirected. */
    setvbuf(stdout, NULL, _IONBF, 0);
    g_runner = argv[1];
#if defined(_WIN32)
    CHECK(_getcwd(g_workdir, (int)sizeof g_workdir) != NULL);
#else
    CHECK(getcwd(g_workdir, sizeof g_workdir) != NULL);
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
    test_p03_validate_valid();
    test_p04_info_canonical();
    test_p05_dump_canonical();
    test_p06_determinism_floats();
    test_p07_truncation();
    test_p08_deep_chains();
    test_p09_big_pool();
    test_p10_relative_utf8_path();
    test_p11_duplicate_registration();
    test_p12_instance_throwable_views();
    test_n01_usage_errors();
    test_n02_file_and_load_errors();
    test_n03_invalid_images();
    test_n04_channel_purity();
    test_gc01_validate_churn();
    test_gc02_big_string();
    test_gc03_cyclic_topology();
    test_gc04_depth_1024();
    test_gc05_output_error();
    test_rnj_tool_v2_grammar();
    test_rnj_str_tool_names();
    test_rnj_stage2_tool_names();
    test_rnj_stage3_tool_names();
    test_closure_tool_names();

    printf("test_jbc_tool: all T-JBC-P/N/GC + RN-J groups OK\n");
    return 0;
}
