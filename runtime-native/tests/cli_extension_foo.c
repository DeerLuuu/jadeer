/* cli_extension_foo.c - fake CLI extension executable used only by the
 * generic CLI extension tests.  It has no product-specific behaviour.
 *
 * Output protocol (stdout; all values are lowercase hex of the UTF-8 bytes,
 * "-" means the environment variable is unset):
 *
 *   argc=<decimal>
 *   arg=<i>:<hex bytes>
 *   cwd=<hex>
 *   FOO_ENV=<hex>
 *   JADEER_CLI_EXTENSION_ROOT=<hex>
 *   JADEER_CLI_EXTENSION_MANIFEST=<hex>
 *   JADEER_CLI_EXTENSION_COMMAND=<hex>
 *   stdin-bytes=<decimal>
 *   --stdin--
 *   <raw stdin bytes, exactly stdin-bytes of them; nothing follows>
 *
 * stderr always receives the single line "foo: stderr marker\n".
 * When FOO_MARKER is set, the file it names is created (and the text
 * "started\n" written) before any other work.
 * Exit code: argv[1] == "--exit" <n>, else FOO_EXIT_CODE, else 0.
 * argv[1] == "--sleep-ms" <n> sleeps before printing (manual Ctrl+C use). */
#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#include <time.h>
#endif

typedef struct FooBytes {
    unsigned char* data;
    size_t len;
    size_t cap;
} FooBytes;

static bool foo_reserve(FooBytes* b, size_t extra) {
    size_t need;
    size_t cap;
    unsigned char* grown;
    if (extra > SIZE_MAX - b->len - 1u) {
        return false;
    }
    need = b->len + extra + 1u;
    if (need <= b->cap) {
        return true;
    }
    cap = b->cap ? b->cap : 256u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    grown = (unsigned char*)realloc(b->data, cap);
    if (grown == NULL) {
        return false;
    }
    b->data = grown;
    b->cap = cap;
    return true;
}

static bool foo_append(FooBytes* b, const void* data, size_t n) {
    if (!foo_reserve(b, n)) {
        return false;
    }
    if (n > 0) {
        memcpy(b->data + b->len, data, n);
    }
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

static bool foo_read_stdin(FooBytes* b) {
    for (;;) {
        size_t got;
        if (!foo_reserve(b, 65536u)) {
            return false;
        }
        got = fread(b->data + b->len, 1, 65536u, stdin);
        b->len += got;
        if (got < 65536u) {
            break;
        }
    }
    if (b->data == NULL) {
        b->data = (unsigned char*)malloc(1u);
        if (b->data == NULL) {
            return false;
        }
    }
    b->data[b->len] = '\0';
    return true;
}

static void foo_put_hex(FILE* f, const char* data, size_t n) {
    static const char digits[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)data[i];
        fputc(digits[c >> 4], f);
        fputc(digits[c & 0x0Fu], f);
    }
}

static void foo_put_hex_or_unset(FILE* f, const char* value) {
    if (value == NULL) {
        fputc('-', f);
    } else {
        foo_put_hex(f, value, strlen(value));
    }
}

#if defined(_WIN32)
static char* foo_wide_to_utf8(const wchar_t* w) {
    int n;
    char* s;
    if (w == NULL) {
        return NULL;
    }
    n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) {
        return NULL;
    }
    s = (char*)malloc((size_t)n);
    if (s == NULL) {
        return NULL;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL) != n) {
        free(s);
        return NULL;
    }
    return s;
}

static wchar_t* foo_utf8_to_wide(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t* w;
    if (n <= 0) {
        return NULL;
    }
    w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (w == NULL) {
        return NULL;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) != n) {
        free(w);
        return NULL;
    }
    return w;
}

static char* foo_getenv(const char* name) {
    wchar_t* wn = foo_utf8_to_wide(name);
    wchar_t stackbuf[2048];
    wchar_t* big = NULL;
    wchar_t* wv = stackbuf;
    DWORD n;
    char* out;
    if (wn == NULL) {
        return NULL;
    }
    SetLastError(ERROR_SUCCESS);
    n = GetEnvironmentVariableW(wn, stackbuf, (DWORD)(sizeof(stackbuf) / sizeof(stackbuf[0])));
    if (n == 0) {
        free(wn);
        return NULL;
    }
    if (n >= (DWORD)(sizeof(stackbuf) / sizeof(stackbuf[0]))) {
        big = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
        if (big == NULL) {
            free(wn);
            return NULL;
        }
        if (GetEnvironmentVariableW(wn, big, n) != n - 1u) {
            free(big);
            free(wn);
            return NULL;
        }
        wv = big;
    }
    free(wn);
    out = foo_wide_to_utf8(wv);
    free(big);
    return out;
}

static char* foo_getcwd(void) {
    wchar_t* w = _wgetcwd(NULL, 0);
    char* s;
    if (w == NULL) {
        return NULL;
    }
    s = foo_wide_to_utf8(w);
    free(w);
    return s;
}

static void foo_write_marker(void) {
    wchar_t* wpath = NULL;
    wchar_t stackbuf[2048];
    DWORD n;
    FILE* f;
    SetLastError(ERROR_SUCCESS);
    n = GetEnvironmentVariableW(L"FOO_MARKER", stackbuf,
                                (DWORD)(sizeof(stackbuf) / sizeof(stackbuf[0])));
    if (n == 0) {
        return;
    }
    if (n >= (DWORD)(sizeof(stackbuf) / sizeof(stackbuf[0]))) {
        wpath = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
        if (wpath == NULL) {
            return;
        }
        if (GetEnvironmentVariableW(L"FOO_MARKER", wpath, n) != n - 1u) {
            free(wpath);
            return;
        }
    } else {
        wpath = stackbuf;
    }
    f = _wfopen(wpath, L"wb");
    if (f != NULL) {
        fputs("started\n", f);
        fclose(f);
    }
    if (wpath != stackbuf) {
        free(wpath);
    }
}
#else
static char* foo_getenv(const char* name) {
    const char* v = getenv(name);
    char* out;
    if (v == NULL) {
        return NULL;
    }
    out = (char*)malloc(strlen(v) + 1u);
    if (out != NULL) {
        strcpy(out, v);
    }
    return out;
}

static char* foo_getcwd(void) {
    char buf[8192];
    char* out;
    if (getcwd(buf, sizeof(buf)) == NULL) {
        return NULL;
    }
    out = (char*)malloc(strlen(buf) + 1u);
    if (out != NULL) {
        strcpy(out, buf);
    }
    return out;
}

static void foo_write_marker(void) {
    const char* path = getenv("FOO_MARKER");
    FILE* f;
    if (path == NULL) {
        return;
    }
    f = fopen(path, "wb");
    if (f != NULL) {
        fputs("started\n", f);
        fclose(f);
    }
}
#endif

static long foo_parse_long(const char* s) {
    char* end = NULL;
    long v;
    if (s == NULL || s[0] == '\0') {
        return 0;
    }
    v = strtol(s, &end, 10);
    if (end == s || *end != '\0') {
        return 0;
    }
    return v;
}

static void foo_sleep_ms(long ms) {
    if (ms <= 0) {
        return;
    }
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    {
        struct timespec ts;
        ts.tv_sec = (time_t)(ms / 1000);
        ts.tv_nsec = (long)((ms % 1000) * 1000000L);
        while (nanosleep(&ts, &ts) != 0) {
        }
    }
#endif
}

static int foo_main(int argc, char** argv) {
    FooBytes input;
    char* cwd = NULL;
    char* foo_env = NULL;
    char* ext_root = NULL;
    char* ext_manifest = NULL;
    char* ext_command = NULL;
    char* exit_env = NULL;
    int exit_code = 0;
    int i;

    memset(&input, 0, sizeof(input));
    foo_write_marker();

    if (argc >= 3 && strcmp(argv[1], "--sleep-ms") == 0) {
        foo_sleep_ms(foo_parse_long(argv[2]));
    }

    if (argc >= 3 && strcmp(argv[1], "--exit") == 0) {
        exit_code = (int)foo_parse_long(argv[2]);
    } else {
        exit_env = foo_getenv("FOO_EXIT_CODE");
        if (exit_env != NULL) {
            exit_code = (int)foo_parse_long(exit_env);
        }
    }

    if (!foo_read_stdin(&input)) {
        fputs("foo: cannot read stdin\n", stderr);
        return 3;
    }
    cwd = foo_getcwd();
    foo_env = foo_getenv("FOO_ENV");
    ext_root = foo_getenv("JADEER_CLI_EXTENSION_ROOT");
    ext_manifest = foo_getenv("JADEER_CLI_EXTENSION_MANIFEST");
    ext_command = foo_getenv("JADEER_CLI_EXTENSION_COMMAND");

    fprintf(stdout, "argc=%d\n", argc);
    for (i = 0; i < argc; ++i) {
        fprintf(stdout, "arg=%d:", i);
        foo_put_hex(stdout, argv[i], strlen(argv[i]));
        fputc('\n', stdout);
    }
    fputs("cwd=", stdout);
    foo_put_hex_or_unset(stdout, cwd);
    fputc('\n', stdout);
    fputs("FOO_ENV=", stdout);
    foo_put_hex_or_unset(stdout, foo_env);
    fputc('\n', stdout);
    fputs("JADEER_CLI_EXTENSION_ROOT=", stdout);
    foo_put_hex_or_unset(stdout, ext_root);
    fputc('\n', stdout);
    fputs("JADEER_CLI_EXTENSION_MANIFEST=", stdout);
    foo_put_hex_or_unset(stdout, ext_manifest);
    fputc('\n', stdout);
    fputs("JADEER_CLI_EXTENSION_COMMAND=", stdout);
    foo_put_hex_or_unset(stdout, ext_command);
    fputc('\n', stdout);
    fprintf(stdout, "stdin-bytes=%lu\n", (unsigned long)input.len);
    fputs("--stdin--\n", stdout);
    if (input.len > 0) {
        (void)fwrite(input.data, 1, input.len, stdout);
    }
    (void)fflush(stdout);
    {
        char* stderr_env = foo_getenv("FOO_STDERR");
        if (stderr_env != NULL && stderr_env[0] != '\0') {
            fputs("foo: stderr marker\n", stderr);
            (void)fflush(stderr);
        }
        free(stderr_env);
    }

    free(input.data);
    free(cwd);
    free(foo_env);
    free(ext_root);
    free(ext_manifest);
    free(ext_command);
    free(exit_env);
    return exit_code;
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** wargv) {
    char** argv;
    int i;
    int rc;

    (void)_setmode(_fileno(stdin), _O_BINARY);
    (void)_setmode(_fileno(stdout), _O_BINARY);
    (void)_setmode(_fileno(stderr), _O_BINARY);

    argv = (char**)calloc((size_t)argc + 1u, sizeof(char*));
    if (argv == NULL) {
        fputs("foo: out of memory\n", stderr);
        return 3;
    }
    for (i = 0; i < argc; ++i) {
        argv[i] = foo_wide_to_utf8(wargv[i]);
        if (argv[i] == NULL) {
            int j;
            for (j = 0; j < i; ++j) {
                free(argv[j]);
            }
            free(argv);
            fputs("foo: out of memory\n", stderr);
            return 3;
        }
    }
    rc = foo_main(argc, argv);
    for (i = 0; i < argc; ++i) {
        free(argv[i]);
    }
    free(argv);
    return rc;
}
#else
int main(int argc, char** argv) {
    return foo_main(argc, argv);
}
#endif
