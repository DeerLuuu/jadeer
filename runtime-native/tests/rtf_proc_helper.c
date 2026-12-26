/* Runtime Foundations t3 — std.process test helper child process.
 *
 * A small, dependency-free subprocess used by test_rtf_process.c and by the
 * language fixtures under compiler/fixtures/runtime_foundations/process.
 * It never uses a shell; argv is its only input.
 *
 * Modes (argv[1]):
 *   echo-argv            argc line + "<index> <bytelen> <hex>" for argv[0..]
 *   env NAME             "ENV <bytelen> <hex>" or "MISSING"
 *   dump-env             "count N" + sorted "<klen> <hexkey> <vlen> <hexvalue>"
 *   cwd                  current working directory (UTF-8) + LF
 *   echo-stdin           copy stdin to stdout, byte-exact
 *   sleep MS             sleep, exit 0
 *   out N                write N 'x' bytes to stdout
 *   err N                write N 'y' bytes to stderr
 *   out-err N M          alternate 4 KiB chunks: stdout 'x' (N), stderr 'y' (M)
 *   write-then-echo N M  out-err N M, then echo stdin to stdout
 *   exit CODE            exit with CODE
 *   emit-bytes HEX       write the hex-decoded bytes to stdout
 *   emit-bytes-err HEX   write the hex-decoded bytes to stderr
 *   emit-bytes-then-sleep HEX MS  write hex bytes to stdout, flush, sleep MS
 *   out-then-sleep MS N  write N 'x' bytes to stdout, flush, sleep MS
 *   close-stdin-early MS close stdin, then sleep MS, exit 0
 *   ignore-stdin-sleep MS sleep MS without reading stdin
 *   signal-self SIG      raise SIG (POSIX signal number; Windows: raise())
 *   spawn-grandchild MS  start a detached copy in "sleep MS" mode that
 *                        inherits the std handles, then exit 0 immediately
 *   spawn-grandchild-sleep MS GMS  spawn a grandchild sleeping GMS, then
 *                        sleep MS in this (direct) child before exiting
 *
 * All text-mode translation is disabled on Windows so byte counts and hex
 * echoes are exact. */

#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS
#endif

#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <shellapi.h>
#else
#include <signal.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#endif

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put_hex(const unsigned char* p, size_t n) {
    static const char hx[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; ++i) {
        putchar(hx[(p[i] >> 4) & 0xF]);
        putchar(hx[p[i] & 0xF]);
    }
}

static void put_hexline(const unsigned char* p, size_t n) {
    put_hex(p, n);
    putchar('\n');
}

static int parse_long(const char* s, long* out) {
    char* end = NULL;
    long v;
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') return -1;
    *out = v;
    return 0;
}

static int hex_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int emit_hex_bytes(const char* hex, FILE* f) {
    size_t n = strlen(hex);
    size_t i;
    if (n % 2 != 0) return -1;
    for (i = 0; i < n; i += 2) {
        int hi = hex_val((unsigned char)hex[i]);
        int lo = hex_val((unsigned char)hex[i + 1]);
        int c;
        if (hi < 0 || lo < 0) return -1;
        c = (hi << 4) | lo;
        if (fputc(c, f) == EOF) return -1;
    }
    return 0;
}

static void sleep_ms(long ms) {
    if (ms <= 0) return;
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    {
        struct timespec ts;
        ts.tv_sec = (time_t)(ms / 1000);
        ts.tv_nsec = (long)(ms % 1000) * 1000000L;
        while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
        }
    }
#endif
}

static int write_repeat(FILE* f, int c, long n) {
    char buf[8192];
    memset(buf, c, sizeof(buf));
    while (n > 0) {
        long chunk = n > (long)sizeof(buf) ? (long)sizeof(buf) : n;
        if (fwrite(buf, 1, (size_t)chunk, f) != (size_t)chunk) return -1;
        n -= chunk;
    }
    return 0;
}

static int echo_stdin(void) {
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), stdin)) > 0) {
        if (fwrite(buf, 1, n, stdout) != n) return -1;
        if (fflush(stdout) != 0) return -1;
    }
    return 0;
}

#if defined(_WIN32)
static char* wide_to_utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char* out;
    if (n <= 0) return NULL;
    out = (char*)malloc((size_t)n);
    if (out == NULL) return NULL;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL) != n) {
        free(out);
        return NULL;
    }
    return out;
}
#endif

static int mode_dump_env(void) {
    char** items = NULL;
    size_t count = 0;
    size_t cap = 0;
    size_t i;
#if defined(_WIN32)
    wchar_t* block = GetEnvironmentStringsW();
    const wchar_t* p;
    if (block == NULL) return 3;
    p = block;
    while (*p != L'\0') {
        size_t len = wcslen(p);
        if (len > 0 && p[0] != L'=') {
            char* utf8 = wide_to_utf8(p);
            if (utf8 != NULL) {
                if (count == cap) {
                    size_t nc = cap != 0 ? cap * 2 : 32;
                    char** ni = (char**)realloc(items, nc * sizeof(char*));
                    if (ni == NULL) {
                        free(utf8);
                        FreeEnvironmentStringsW(block);
                        for (i = 0; i < count; ++i) free(items[i]);
                        free(items);
                        return 3;
                    }
                    items = ni;
                    cap = nc;
                }
                items[count++] = utf8;
            }
        }
        p += len + 1;
    }
    FreeEnvironmentStringsW(block);
#else
    extern char** environ;
    char** e = environ;
    if (e != NULL) {
        for (; *e != NULL; ++e) {
            if ((*e)[0] == '=') continue;
            if (count == cap) {
                size_t nc = cap != 0 ? cap * 2 : 32;
                char** ni = (char**)realloc(items, nc * sizeof(char*));
                if (ni == NULL) {
                    for (i = 0; i < count; ++i) free(items[i]);
                    free(items);
                    return 3;
                }
                items = ni;
                cap = nc;
            }
            {
                char* cp = strdup(*e);
                if (cp == NULL) {
                    for (i = 0; i < count; ++i) free(items[i]);
                    free(items);
                    return 3;
                }
                items[count++] = cp;
            }
        }
    }
#endif
    /* sort by byte order (strcmp) for a deterministic listing */
    for (i = 1; i < count; ++i) {
        char* cur = items[i];
        size_t j = i;
        while (j > 0 && strcmp(items[j - 1], cur) > 0) {
            items[j] = items[j - 1];
            --j;
        }
        items[j] = cur;
    }
    printf("count %lu\n", (unsigned long)count);
    for (i = 0; i < count; ++i) {
        char* eq = strchr(items[i], '=');
        size_t kn = eq != NULL ? (size_t)(eq - items[i]) : strlen(items[i]);
        const char* v = eq != NULL ? eq + 1 : "";
        printf("%lu ", (unsigned long)kn);
        put_hex((const unsigned char*)items[i], kn);
        putchar(' ');
        printf("%lu ", (unsigned long)strlen(v));
        put_hex((const unsigned char*)v, strlen(v));
        putchar('\n');
        free(items[i]);
    }
    free(items);
    return 0;
}

static int spawn_grandchild(long ms) {
#if defined(_WIN32)
    wchar_t self[32768];
    wchar_t cmd[32768];
    DWORD n = GetModuleFileNameW(NULL, self,
                                 (DWORD)(sizeof(self) / sizeof(self[0])));
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    if (n == 0 || n >= (DWORD)(sizeof(self) / sizeof(self[0]))) return 3;
    _snwprintf(cmd, sizeof(cmd) / sizeof(cmd[0]), L"\"%ls\" sleep %ld", self,
               ms);
    cmd[(sizeof(cmd) / sizeof(cmd[0])) - 1] = L'\0';
    memset(&si, 0, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL,
                        NULL, &si, &pi)) {
        return 3;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
#else
    pid_t p = fork();
    if (p < 0) return 3;
    if (p == 0) {
        sleep_ms(ms);
        _exit(0);
    }
    return 0;
#endif
}

static int helper_main(int argc, char** argv) {
    const char* mode;
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    if (argc < 2) return 2;
    mode = argv[1];

    if (strcmp(mode, "echo-argv") == 0) {
        int i;
        printf("argc=%d\n", argc);
        for (i = 0; i < argc; ++i) {
            size_t n = strlen(argv[i]);
            printf("%d %lu ", i, (unsigned long)n);
            put_hexline((const unsigned char*)argv[i], n);
        }
        fflush(stdout);
        return 0;
    }
    if (strcmp(mode, "env") == 0) {
        if (argc < 3) return 2;
#if defined(_WIN32)
        {
            int wn = MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, NULL, 0);
            wchar_t* wname;
            wchar_t* wval;
            DWORD n;
            char* v;
            if (wn <= 0) return 2;
            wname = (wchar_t*)malloc((size_t)wn * sizeof(wchar_t));
            if (wname == NULL) return 3;
            if (MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, wname, wn) != wn) {
                free(wname);
                return 3;
            }
            SetLastError(0);
            n = GetEnvironmentVariableW(wname, NULL, 0);
            if (n == 0) {
                DWORD e = GetLastError();
                free(wname);
                if (e == ERROR_ENVVAR_NOT_FOUND) {
                    printf("MISSING\n");
                } else {
                    printf("ENV 0 \n");
                }
                fflush(stdout);
                return 0;
            }
            wval = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
            if (wval == NULL) {
                free(wname);
                return 3;
            }
            if (GetEnvironmentVariableW(wname, wval, n) == 0) {
                free(wname);
                free(wval);
                return 3;
            }
            free(wname);
            v = wide_to_utf8(wval);
            free(wval);
            if (v == NULL) return 3;
            printf("ENV %lu ", (unsigned long)strlen(v));
            put_hexline((const unsigned char*)v, strlen(v));
            free(v);
        }
#else
        {
            const char* v = getenv(argv[2]);
            if (v == NULL) {
                printf("MISSING\n");
            } else {
                printf("ENV %lu ", (unsigned long)strlen(v));
                put_hexline((const unsigned char*)v, strlen(v));
            }
        }
#endif
        fflush(stdout);
        return 0;
    }
    if (strcmp(mode, "dump-env") == 0) {
        int r = mode_dump_env();
        fflush(stdout);
        return r;
    }
    if (strcmp(mode, "cwd") == 0) {
#if defined(_WIN32)
        wchar_t buf[32768];
        DWORD n = GetCurrentDirectoryW((DWORD)(sizeof(buf) / sizeof(buf[0])), buf);
        char* u;
        if (n == 0 || n >= (DWORD)(sizeof(buf) / sizeof(buf[0]))) return 3;
        u = wide_to_utf8(buf);
        if (u == NULL) return 3;
        fputs(u, stdout);
        fputc('\n', stdout);
        free(u);
#else
        char buf[8192];
        if (getcwd(buf, sizeof(buf)) == NULL) return 3;
        fputs(buf, stdout);
        fputc('\n', stdout);
#endif
        fflush(stdout);
        return 0;
    }
    if (strcmp(mode, "echo-stdin") == 0) {
        int r = echo_stdin();
        fflush(stdout);
        return r == 0 ? 0 : 3;
    }
    if (strcmp(mode, "sleep") == 0) {
        long ms = 0;
        if (argc < 3 || parse_long(argv[2], &ms) != 0) return 2;
        sleep_ms(ms);
        return 0;
    }
    if (strcmp(mode, "out") == 0) {
        long n = 0;
        if (argc < 3 || parse_long(argv[2], &n) != 0) return 2;
        if (write_repeat(stdout, 'x', n) != 0) return 3;
        fflush(stdout);
        return 0;
    }
    if (strcmp(mode, "err") == 0) {
        long n = 0;
        if (argc < 3 || parse_long(argv[2], &n) != 0) return 2;
        if (write_repeat(stderr, 'y', n) != 0) return 3;
        fflush(stderr);
        return 0;
    }
    if (strcmp(mode, "out-err") == 0 || strcmp(mode, "write-then-echo") == 0) {
        long n = 0, m = 0;
        long done_o = 0, done_e = 0;
        char xbuf[4096];
        char ybuf[4096];
        if (argc < 4 || parse_long(argv[2], &n) != 0 ||
            parse_long(argv[3], &m) != 0) {
            return 2;
        }
        memset(xbuf, 'x', sizeof(xbuf));
        memset(ybuf, 'y', sizeof(ybuf));
        while (done_o < n || done_e < m) {
            if (done_o < n) {
                long chunk = n - done_o > (long)sizeof(xbuf)
                                 ? (long)sizeof(xbuf)
                                 : n - done_o;
                if (fwrite(xbuf, 1, (size_t)chunk, stdout) != (size_t)chunk) {
                    return 3;
                }
                done_o += chunk;
            }
            if (done_e < m) {
                {
                    long chunk = m - done_e > (long)sizeof(ybuf)
                                     ? (long)sizeof(ybuf)
                                     : m - done_e;
                    if (fwrite(ybuf, 1, (size_t)chunk, stderr) !=
                        (size_t)chunk) {
                        return 3;
                    }
                    done_e += chunk;
                }
            }
            if (fflush(stdout) != 0 || fflush(stderr) != 0) return 3;
        }
        if (strcmp(mode, "write-then-echo") == 0) {
            if (echo_stdin() != 0) return 3;
        }
        return 0;
    }
    if (strcmp(mode, "exit") == 0) {
        long code = 0;
        if (argc < 3 || parse_long(argv[2], &code) != 0) return 2;
        return (int)code;
    }
    if (strcmp(mode, "emit-bytes") == 0) {
        if (argc < 3) return 2;
        if (emit_hex_bytes(argv[2], stdout) != 0) return 2;
        fflush(stdout);
        return 0;
    }
    if (strcmp(mode, "emit-bytes-err") == 0) {
        if (argc < 3) return 2;
        if (emit_hex_bytes(argv[2], stderr) != 0) return 2;
        fflush(stderr);
        return 0;
    }
    if (strcmp(mode, "emit-bytes-then-sleep") == 0) {
        long ms = 0;
        if (argc < 4 || emit_hex_bytes(argv[2], stdout) != 0 ||
            parse_long(argv[3], &ms) != 0) {
            return 2;
        }
        fflush(stdout);
        sleep_ms(ms);
        return 0;
    }
    if (strcmp(mode, "out-then-sleep") == 0) {
        long ms = 0, n = 0;
        if (argc < 4 || parse_long(argv[2], &ms) != 0 ||
            parse_long(argv[3], &n) != 0) {
            return 2;
        }
        if (write_repeat(stdout, 'x', n) != 0) return 3;
        fflush(stdout);
        sleep_ms(ms);
        return 0;
    }
    if (strcmp(mode, "close-stdin-early") == 0) {
        long ms = 0;
        if (argc < 3 || parse_long(argv[2], &ms) != 0) return 2;
#if defined(_WIN32)
        _close(_fileno(stdin));
#else
        close(0);
#endif
        sleep_ms(ms);
        return 0;
    }
    if (strcmp(mode, "ignore-stdin-sleep") == 0) {
        long ms = 0;
        if (argc < 3 || parse_long(argv[2], &ms) != 0) return 2;
        sleep_ms(ms);
        return 0;
    }
    if (strcmp(mode, "signal-self") == 0) {
        long sig = 0;
        if (argc < 3 || parse_long(argv[2], &sig) != 0) return 2;
        raise((int)sig);
        return 0;
    }
    if (strcmp(mode, "spawn-grandchild") == 0) {
        long ms = 0;
        if (argc < 3 || parse_long(argv[2], &ms) != 0) return 2;
        return spawn_grandchild(ms);
    }
    if (strcmp(mode, "spawn-grandchild-sleep") == 0) {
        long ms = 0;
        long gms = 0;
        if (argc < 4 || parse_long(argv[2], &ms) != 0 ||
            parse_long(argv[3], &gms) != 0) {
            return 2;
        }
        if (spawn_grandchild(gms) != 0) return 3;
        sleep_ms(ms);
        return 0;
    }
    return 2;
}

#if defined(_WIN32)
int main(void) {
    int wargc = 0;
    int i;
    int rc;
    wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    char** argv;
    if (wargv == NULL) return 2;
    argv = (char**)calloc((size_t)wargc + 1u, sizeof(char*));
    if (argv == NULL) {
        LocalFree(wargv);
        return 2;
    }
    for (i = 0; i < wargc; ++i) {
        argv[i] = wide_to_utf8(wargv[i]);
        if (argv[i] == NULL) {
            LocalFree(wargv);
            return 2;
        }
    }
    rc = helper_main(wargc, argv);
    LocalFree(wargv);
    return rc;
}
#else
int main(int argc, char** argv) { return helper_main(argc, argv); }
#endif
