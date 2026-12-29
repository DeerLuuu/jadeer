/* Async v1 end-to-end CLI tests (t4, contract section 10.4 E-ASY-*).
 *
 * Runs the real jadeer.exe (compile + run through jadeer-vm) and the real
 * jadeer-vm.exe on small .jde programs generated in the current working
 * directory.  The ctest registration passes the two executable paths and
 * sets the working directory to the repository root, so examples/ is found.
 *
 * Covered: coroutine main + await result; spawn/sleep/yield_now ordering and
 * determinism; uncaught exception across await (exit 1); await cycle deadlock
 * (exit 5); --max-steps exhaustion (exit 5); duplicate/timed spawn TypeError
 * (caught and uncaught); silent background failure + drain after main;
 * coroutine --entry; --no-builtins async load failure; lazy Task identity and
 * <task> rendering; sleep clamp.
 */
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static unsigned g_seq = 0;
static const char* g_jadeer = NULL;
static const char* g_vm = NULL;

static void failf(const char* fmt, ...) {
    va_list ap;
    fprintf(stderr, "FAIL: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            failf("%s:%d: %s", __FILE__, __LINE__, #cond);                   \
        }                                                                    \
    } while (0)

#define SEP_STR "/"
#if defined(_WIN32)
#define SEP_CHAR '\\'
#else
#define SEP_CHAR '/'
#endif

static long my_pid(void) {
#if defined(_WIN32)
    return (long)_getpid();
#else
    return (long)getpid();
#endif
}

static void temp_name(char* out, size_t cap, const char* ext) {
    g_seq++;
    snprintf(out, cap, "_t4_async_%ld_%u.%s", my_pid(), g_seq, ext);
}

static bool file_exists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) return false;
    fclose(f);
    return true;
}

static char* slurp(const char* path) {
    FILE* f = fopen(path, "rb");
    long n;
    char* buf;
    size_t got;
    if (f == NULL) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    n = ftell(f);
    if (n < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    buf = (char*)malloc((size_t)n + 1u);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    got = fread(buf, 1, (size_t)n, f);
    buf[got] = '\0';
    fclose(f);
    return buf;
}

static void write_text(const char* path, const char* text) {
    FILE* f = fopen(path, "wb");
    size_t n = strlen(text);
    if (f == NULL) failf("cannot create %s", path);
    if (fwrite(text, 1, n, f) != n) {
        fclose(f);
        failf("short write to %s", path);
    }
    fclose(f);
}

static void remove_quiet(const char* path) {
    if (path != NULL && path[0] != '\0') remove(path);
}

typedef struct Cap {
    int rc;
    char* out;
    char* err;
} Cap;

#if defined(_WIN32)

static void append_slice(char* cmd, size_t cap, size_t* len, const char* s,
                         size_t n) {
    if (*len + n >= cap) failf("command line too long");
    memcpy(cmd + *len, s, n);
    *len += n;
    cmd[*len] = '\0';
}

static void append_quoted(char* cmd, size_t cap, size_t* len,
                          const char* arg) {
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
    append_slice(cmd, cap, len, "\"", 1);
    for (p = arg;; ++p) {
        if (*p == '"') {
            append_slice(cmd, cap, len, "\\\"", 2);
        } else if (*p == '\0') {
            break;
        } else {
            append_slice(cmd, cap, len, p, 1);
        }
    }
    append_slice(cmd, cap, len, "\"", 1);
}

static void run_child(const char* const* args, Cap* cap) {
    char cmd[32768];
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

    cmd[0] = '\0';
    for (i = 0; args[i] != NULL; ++i) {
        if (i > 0) append_slice(cmd, sizeof cmd, &len, " ", 1);
        append_quoted(cmd, sizeof cmd, &len, args[i]);
    }
    temp_name(outpath, sizeof outpath, "capout");
    temp_name(errpath, sizeof errpath, "caperr");
    memset(&sa, 0, sizeof sa);
    sa.nLength = (DWORD)sizeof sa;
    sa.bInheritHandle = TRUE;
    hout = CreateFileA(outpath, GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    herr = CreateFileA(errpath, GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    hin = CreateFileA("NUL", GENERIC_READ,
                      FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
                      FILE_ATTRIBUTE_NORMAL, NULL);
    if (hout == INVALID_HANDLE_VALUE || herr == INVALID_HANDLE_VALUE ||
        hin == INVALID_HANDLE_VALUE) {
        failf("cannot open capture files");
    }
    memset(&si, 0, sizeof si);
    si.cb = (DWORD)sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hin;
    si.hStdOutput = hout;
    si.hStdError = herr;
    memset(&pi, 0, sizeof pi);
    ok = CreateProcessA(args[0], cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si,
                        &pi);
    CloseHandle(hout);
    CloseHandle(herr);
    CloseHandle(hin);
    if (!ok) {
        remove_quiet(outpath);
        remove_quiet(errpath);
        failf("CreateProcess failed for [%s] (error %lu)", cmd,
              (unsigned long)GetLastError());
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    cap->rc = (int)code;
    cap->out = slurp(outpath);
    cap->err = slurp(errpath);
    if (cap->out == NULL) cap->out = (char*)calloc(1, 1);
    if (cap->err == NULL) cap->err = (char*)calloc(1, 1);
    remove_quiet(outpath);
    remove_quiet(errpath);
}

#else

static void run_child(const char* const* args, Cap* cap) {
    char outpath[1024];
    char errpath[1024];
    pid_t pid;
    int st = 0;
    temp_name(outpath, sizeof outpath, "capout");
    temp_name(errpath, sizeof errpath, "caperr");
    pid = fork();
    if (pid < 0) failf("fork failed");
    if (pid == 0) {
        int fo = open(outpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        int fe = open(errpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fo < 0 || fe < 0) _exit(127);
        dup2(fo, 1);
        dup2(fe, 2);
        close(fo);
        close(fe);
        execv(args[0], (char* const*)args);
        _exit(127);
    }
    if (waitpid(pid, &st, 0) < 0) failf("waitpid failed");
    cap->rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    cap->out = slurp(outpath);
    cap->err = slurp(errpath);
    if (cap->out == NULL) cap->out = (char*)calloc(1, 1);
    if (cap->err == NULL) cap->err = (char*)calloc(1, 1);
    remove_quiet(outpath);
    remove_quiet(errpath);
}

#endif

static void cap_free(Cap* c) {
    free(c->out);
    free(c->err);
    c->out = NULL;
    c->err = NULL;
}

static Cap run_args(const char* const* args) {
    Cap c;
    c.rc = -999;
    c.out = NULL;
    c.err = NULL;
    run_child(args, &c);
    return c;
}

static void expect_rc(const Cap* c, int want, const char* label) {
    g_checks++;
    if (c->rc != want) {
        failf("%s: exit code %d, want %d\n  stdout=[%s]\n  stderr=[%s]",
              label, c->rc, want, c->out, c->err);
    }
}

static void expect_out(const Cap* c, const char* want, const char* label) {
    g_checks++;
    if (strcmp(c->out, want) != 0) {
        failf("%s: stdout mismatch\n  got  [%s]\n  want [%s]\n  stderr=[%s]",
              label, c->out, want, c->err);
    }
}

static void expect_err_empty(const Cap* c, const char* label) {
    g_checks++;
    if (c->err[0] != '\0') {
        failf("%s: expected empty stderr, got [%s]", label, c->err);
    }
}

static void expect_err_starts(const Cap* c, const char* prefix,
                              const char* label) {
    g_checks++;
    if (strncmp(c->err, prefix, strlen(prefix)) != 0) {
        failf("%s: stderr does not start with [%s]\n  got [%s]", label, prefix,
              c->err);
    }
}

static void expect_err_contains(const Cap* c, const char* needle,
                                const char* label) {
    g_checks++;
    if (strstr(c->err, needle) == NULL) {
        failf("%s: stderr does not contain [%s]\n  got [%s]", label, needle,
              c->err);
    }
}

static void expect_same(const Cap* a, const Cap* b, const char* label) {
    g_checks++;
    if (a->rc != b->rc || strcmp(a->out, b->out) != 0 ||
        strcmp(a->err, b->err) != 0) {
        failf("%s: results differ\n  A rc=%d out=[%s] err=[%s]\n"
              "  B rc=%d out=[%s] err=[%s]",
              label, a->rc, a->out, a->err, b->rc, b->out, b->err);
    }
}

/* Derive the repository root from <root>/build/Release/jadeer.exe. */
static void repo_root_from_exe(const char* exe, char* out, size_t cap) {
    size_t n = strlen(exe);
    int cut;
    if (n + 1 > cap) failf("exe path too long");
    memcpy(out, exe, n + 1);
    for (cut = 0; cut < 3; ++cut) {
        char* p = NULL;
        char* q = NULL;
        if (n == 0) break;
        p = strrchr(out, '\\');
        q = strrchr(out, '/');
        if (q != NULL && (p == NULL || q > p)) p = q;
        if (p == NULL) {
            /* Relative executable path with fewer components: fall back to
             * the current working directory (ctest uses absolute paths). */
            out[0] = '.';
            out[1] = '\0';
            return;
        }
        *p = '\0';
        n = (size_t)(p - out);
    }
}

/* ---- embedded async programs (all use LF line endings) ---- */

static const char* SRC_THROW_UNCAUGHT =
    "from std.async import yield_now\n"
    "\n"
    "func boom() -> void:\n"
    "    await yield_now()\n"
    "    raise ValueError.new(\"async boom\")\n"
    "\n"
    "func main() -> void:\n"
    "    print(\"before\")\n"
    "    await boom()\n"
    "    print(\"after\")\n";

static const char* SRC_DEADLOCK_CYCLE =
    "from std.async import yield_now\n"
    "\n"
    "func spin(box: Array[Task[void]]) -> void:\n"
    "    await box[0]\n"
    "\n"
    "func main() -> void:\n"
    "    var box: Array[Task[void]] = []\n"
    "    var t: Task[void] = spin(box)\n"
    "    box.append(t)\n"
    "    await t\n";

static const char* SRC_REPEAT_SPAWN_CAUGHT =
    "from std.async import spawn, yield_now\n"
    "\n"
    "func worker() -> void:\n"
    "    print(\"worker\")\n"
    "    await yield_now()\n"
    "    print(\"worker2\")\n"
    "\n"
    "func main() -> void:\n"
    "    var t: Task[void] = worker()\n"
    "    spawn[void](t)\n"
    "    try:\n"
    "        spawn[void](t)\n"
    "    except TypeError:\n"
    "        print(\"dup-caught\")\n"
    "    await t\n";

static const char* SRC_REPEAT_SPAWN_UNCAUGHT =
    "from std.async import spawn, yield_now\n"
    "\n"
    "func worker() -> void:\n"
    "    await yield_now()\n"
    "    print(\"worker\")\n"
    "\n"
    "func main() -> void:\n"
    "    var t: Task[void] = worker()\n"
    "    spawn[void](t)\n"
    "    spawn[void](t)\n";

static const char* SRC_SPAWN_TIMED =
    "from std.async import spawn, sleep\n"
    "\n"
    "func main() -> void:\n"
    "    spawn[void](sleep(1))\n";

static const char* SRC_BG_SILENT_AND_DRAIN =
    "from std.async import spawn, sleep, yield_now\n"
    "\n"
    "func bad() -> void:\n"
    "    await yield_now()\n"
    "    raise ValueError.new(\"bg-boom\")\n"
    "\n"
    "func late() -> void:\n"
    "    await sleep(10)\n"
    "    print(\"late\")\n"
    "\n"
    "func main() -> void:\n"
    "    spawn[void](bad())\n"
    "    spawn[void](late())\n"
    "    print(\"main-done\")\n";

static const char* SRC_YIELD_FOREVER =
    "from std.async import yield_now\n"
    "\n"
    "func main() -> void:\n"
    "    while true:\n"
    "        await yield_now()\n";

static const char* SRC_ENTRY_CO =
    "from std.async import yield_now, sleep\n"
    "\n"
    "func worker() -> int:\n"
    "    print(\"worker-start\")\n"
    "    await sleep(5)\n"
    "    await yield_now()\n"
    "    print(\"worker-end\")\n"
    "    return 42\n"
    "\n"
    "func main() -> void:\n"
    "    print(\"main\")\n";

static const char* SRC_LAZY_IDENTITY =
    "from std.async import yield_now\n"
    "\n"
    "func never() -> void:\n"
    "    print(\"never\")\n"
    "    await yield_now()\n"
    "\n"
    "func main() -> void:\n"
    "    var a: Task[void] = never()\n"
    "    var b: Task[void] = never()\n"
    "    print(a == b)\n"
    "    print(a)\n"
    "    print(\"done\")\n";

static const char* SRC_NEG_SLEEP =
    "from std.async import sleep\n"
    "\n"
    "func main() -> void:\n"
    "    await sleep(-5)\n"
    "    print(\"neg-ok\")\n";

/* Build a source file into a temp .jbc.  Returns the .jbc path in out. */
static void build_jbc(const char* src, char* out, size_t cap) {
    const char* a[6];
    Cap c;
    temp_name(out, cap, "jbc");
    a[0] = g_jadeer;
    a[1] = "build";
    a[2] = src;
    a[3] = "-o";
    a[4] = out;
    a[5] = NULL;
    c = run_args(a);
    if (c.rc != 0) {
        failf("jadeer build %s failed (rc=%d)\n  stdout=[%s]\n  stderr=[%s]",
              src, c.rc, c.out, c.err);
    }
    g_checks++;
    cap_free(&c);
}

int main(int argc, char** argv) {
    char root[1024];
    char hello[1200];
    char eventloop[1200];
    char src[512];
    char src2[512];
    char jbc[512];
    char jbc2[512];
    Cap r;
    Cap r2;
    Cap v;
    const char* a[12];

    if (argc < 3) {
        fprintf(stderr,
                "usage: test_async_cli_e2e <jadeer.exe> <jadeer-vm.exe>\n");
        return 2;
    }
    g_jadeer = argv[1];
    g_vm = argv[2];
    if (!file_exists(g_jadeer) || !file_exists(g_vm)) {
        fprintf(stderr, "test_async_cli_e2e: missing jadeer or jadeer-vm\n");
        return 2;
    }
    repo_root_from_exe(g_jadeer, root, sizeof root);
    snprintf(hello, sizeof hello, "%s%cexamples%casync_hello.jde", root,
             SEP_CHAR, SEP_CHAR);
    snprintf(eventloop, sizeof eventloop, "%s%cexamples%casync_event_loop.jde",
             root, SEP_CHAR, SEP_CHAR);
    CHECK(file_exists(hello));
    CHECK(file_exists(eventloop));

    /* ---- E-ASY-01: coroutine main + await result + print ---- */
    a[0] = g_jadeer;
    a[1] = "run";
    a[2] = hello;
    a[3] = NULL;
    r = run_args(a);
    expect_rc(&r, 0, "E-ASY-01 hello exit");
    expect_out(&r, "hello jadeer\n", "E-ASY-01 hello stdout");
    expect_err_empty(&r, "E-ASY-01 hello stderr");
    cap_free(&r);
    printf("E-ASY-01 async_hello example: OK\n");

    /* ---- E-ASY-02: spawn + sleep + yield_now order, deterministic ---- */
    a[0] = g_jadeer;
    a[1] = "run";
    a[2] = eventloop;
    a[3] = NULL;
    r = run_args(a);
    r2 = run_args(a);
    expect_rc(&r, 0, "E-ASY-02 event exit");
    expect_out(&r, "A1\nB1\nT1\nM\nT2\nB2\nA2\n", "E-ASY-02 event stdout");
    expect_err_empty(&r, "E-ASY-02 event stderr");
    expect_same(&r, &r2, "E-ASY-02 deterministic across two jadeer run calls");
    cap_free(&r2);
    build_jbc(eventloop, jbc, sizeof jbc);
    a[0] = g_vm;
    a[1] = jbc;
    a[2] = NULL;
    v = run_args(a);
    expect_same(&r, &v, "E-ASY-08 jadeer run vs direct jadeer-vm (example)");
    cap_free(&v);
    cap_free(&r);
    remove_quiet(jbc);
    printf("E-ASY-02 / E-ASY-08 example ordering + run/vm equivalence: OK\n");

    /* ---- E-ASY-03: uncaught exception across await: exit 1 ---- */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_THROW_UNCAUGHT);
    a[0] = g_jadeer;
    a[1] = "run";
    a[2] = src;
    a[3] = NULL;
    r = run_args(a);
    expect_rc(&r, 1, "E-ASY-03 uncaught exit");
    expect_out(&r, "before\n", "E-ASY-03 uncaught stdout");
    expect_err_starts(&r, "Uncaught ValueError: async boom\n",
                      "E-ASY-03 uncaught block");
    expect_err_contains(&r, "  at ", "E-ASY-03 uncaught location line");
    CHECK(strstr(r.err, "Traceback") == NULL);
    build_jbc(src, jbc, sizeof jbc);
    a[0] = g_vm;
    a[1] = jbc;
    a[2] = NULL;
    v = run_args(a);
    expect_same(&r, &v, "E-ASY-08 jadeer run vs jadeer-vm (uncaught)");
    cap_free(&v);
    cap_free(&r);
    remove_quiet(jbc);
    remove_quiet(src);
    printf("E-ASY-03 uncaught exception across await: OK\n");

    /* ---- E-ASY-04: await cycle -> exit 5, deadlock diagnostic ---- */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_DEADLOCK_CYCLE);
    a[0] = g_jadeer;
    a[1] = "run";
    a[2] = src;
    a[3] = NULL;
    r = run_args(a);
    expect_rc(&r, 5, "E-ASY-04 deadlock exit");
    expect_out(&r, "", "E-ASY-04 deadlock stdout");
    expect_err_starts(&r, "jadeer-vm: runtime error deadlock at ",
                      "E-ASY-04 deadlock stderr");
    CHECK(strchr(r.err, ':') != NULL);
    build_jbc(src, jbc, sizeof jbc);
    a[0] = g_vm;
    a[1] = jbc;
    a[2] = NULL;
    v = run_args(a);
    expect_same(&r, &v, "E-ASY-08 jadeer run vs jadeer-vm (deadlock)");
    cap_free(&v);
    cap_free(&r);
    remove_quiet(jbc);
    remove_quiet(src);
    printf("E-ASY-04 await cycle deadlock: OK\n");

    /* ---- E-ASY-05: small --max-steps on an infinite await yield_now() ---- */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_YIELD_FOREVER);
    build_jbc(src, jbc, sizeof jbc);
    a[0] = g_vm;
    a[1] = jbc;
    a[2] = "--max-steps";
    a[3] = "200";
    a[4] = NULL;
    v = run_args(a);
    expect_rc(&v, 5, "E-ASY-05 max-steps exit");
    expect_out(&v, "", "E-ASY-05 max-steps stdout");
    expect_err_starts(&v, "jadeer-vm: runtime error step-limit at ",
                      "E-ASY-05 max-steps stderr");
    cap_free(&v);
    remove_quiet(jbc);
    remove_quiet(src);
    printf("E-ASY-05 --max-steps on infinite await yield_now(): OK\n");

    /* ---- E-ASY-06: duplicate spawn caught by try/except TypeError ---- */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_REPEAT_SPAWN_CAUGHT);
    a[0] = g_jadeer;
    a[1] = "run";
    a[2] = src;
    a[3] = NULL;
    r = run_args(a);
    expect_rc(&r, 0, "E-ASY-06 caught duplicate spawn exit");
    expect_out(&r, "dup-caught\nworker\nworker2\n",
               "E-ASY-06 caught duplicate spawn stdout");
    expect_err_empty(&r, "E-ASY-06 caught duplicate spawn stderr");
    cap_free(&r);
    remove_quiet(src);
    /* uncaught duplicate spawn */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_REPEAT_SPAWN_UNCAUGHT);
    a[0] = g_jadeer;
    a[1] = "run";
    a[2] = src;
    a[3] = NULL;
    r = run_args(a);
    expect_rc(&r, 1, "E-ASY-06 uncaught duplicate spawn exit");
    expect_out(&r, "", "E-ASY-06 uncaught duplicate spawn stdout");
    expect_err_starts(&r,
                      "Uncaught TypeError: task has already been started or "
                      "is not a task\n",
                      "E-ASY-06 uncaught duplicate spawn stderr");
    expect_err_contains(&r, "  at ", "E-ASY-06 uncaught location");
    cap_free(&r);
    remove_quiet(src);
    /* spawn of a TIMED sleep task is not PENDING -> TypeError */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_SPAWN_TIMED);
    a[0] = g_jadeer;
    a[1] = "run";
    a[2] = src;
    a[3] = NULL;
    r = run_args(a);
    expect_rc(&r, 1, "E-ASY-06 spawn(timed) exit");
    expect_out(&r, "", "E-ASY-06 spawn(timed) stdout");
    expect_err_starts(&r,
                      "Uncaught TypeError: task has already been started or "
                      "is not a task\n",
                      "E-ASY-06 spawn(timed) stderr");
    cap_free(&r);
    remove_quiet(src);
    printf("E-ASY-06 duplicate/timed spawn TypeError: OK\n");

    /* ---- E-ASY-07: background failure silent; late background runs in drain ---- */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_BG_SILENT_AND_DRAIN);
    a[0] = g_jadeer;
    a[1] = "run";
    a[2] = src;
    a[3] = NULL;
    r = run_args(a);
    expect_rc(&r, 0, "E-ASY-07 background drain exit");
    expect_out(&r, "main-done\nlate\n", "E-ASY-07 background drain stdout");
    expect_err_empty(&r, "E-ASY-07 silent background failure stderr");
    build_jbc(src, jbc, sizeof jbc);
    a[0] = g_vm;
    a[1] = jbc;
    a[2] = NULL;
    v = run_args(a);
    expect_same(&r, &v, "E-ASY-08 jadeer run vs jadeer-vm (drain)");
    cap_free(&v);
    cap_free(&r);
    remove_quiet(jbc);
    remove_quiet(src);
    printf("E-ASY-07 silent background failure + drain: OK\n");

    /* ---- coroutine --entry: wrapper result Task is adopted and awaited ---- */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_ENTRY_CO);
    build_jbc(src, jbc, sizeof jbc);
    a[0] = g_vm;
    a[1] = jbc;
    a[2] = "--entry";
    a[3] = "worker";
    a[4] = NULL;
    v = run_args(a);
    expect_rc(&v, 0, "coroutine --entry exit");
    expect_out(&v, "worker-start\nworker-end\n", "coroutine --entry stdout");
    expect_err_empty(&v, "coroutine --entry stderr");
    cap_free(&v);
    /* default main still runs when no --entry is given */
    a[0] = g_vm;
    a[1] = jbc;
    a[2] = NULL;
    v = run_args(a);
    expect_rc(&v, 0, "entry default main exit");
    expect_out(&v, "main\n", "entry default main stdout");
    cap_free(&v);
    remove_quiet(jbc);
    remove_quiet(src);
    printf("coroutine --entry adopt: OK\n");

    /* ---- E-ASY-12: --no-builtins: async image fails at load, not crash ---- */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_NEG_SLEEP);
    build_jbc(src, jbc, sizeof jbc);
    a[0] = g_vm;
    a[1] = jbc;
    a[2] = "--no-builtins";
    a[3] = NULL;
    v = run_args(a);
    expect_rc(&v, 3, "--no-builtins async load exit");
    expect_out(&v, "", "--no-builtins async stdout");
    expect_err_contains(&v, "missing builtin",
                        "--no-builtins async missing builtin");
    expect_err_contains(&v, "cannot load module",
                        "--no-builtins async load diagnostic");
    cap_free(&v);
    remove_quiet(jbc);
    remove_quiet(src);
    printf("E-ASY-12 --no-builtins async load failure: OK\n");

    /* ---- lazy coroutine calls, Task identity, <task> rendering ---- */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_LAZY_IDENTITY);
    a[0] = g_jadeer;
    a[1] = "run";
    a[2] = src;
    a[3] = NULL;
    r = run_args(a);
    expect_rc(&r, 0, "lazy identity exit");
    expect_out(&r, "false\n<task>\ndone\n", "lazy identity stdout");
    expect_err_empty(&r, "lazy identity stderr");
    cap_free(&r);
    remove_quiet(src);
    printf("lazy Task calls / identity / <task> print: OK\n");

    /* ---- sleep clamp: negative delay is 0 (virtual clock, no real wait) ---- */
    temp_name(src, sizeof src, "jde");
    write_text(src, SRC_NEG_SLEEP);
    a[0] = g_jadeer;
    a[1] = "run";
    a[2] = src;
    a[3] = NULL;
    r = run_args(a);
    expect_rc(&r, 0, "negative sleep exit");
    expect_out(&r, "neg-ok\n", "negative sleep stdout");
    expect_err_empty(&r, "negative sleep stderr");
    cap_free(&r);
    remove_quiet(src);
    (void)src2;
    (void)jbc2;
    printf("negative sleep clamp: OK\n");

    printf("test_async_cli_e2e: all %d checks passed\n", g_checks);
    return 0;
}
