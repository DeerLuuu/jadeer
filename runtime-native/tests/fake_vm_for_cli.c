/* fake_vm_for_cli.c - stand-in for jadeer-vm used by test_jadeer_cli_integration.
 *
 * It plays two roles, selected by the shape of its command line:
 *
 *   compiler role:  <this> <stage1.jbc> --entry main ... -- <entry> --emit-jbc <img>
 *                                                       --diagnostics-json <doc> [--sema-root <dir>]
 *   run role:       <this> <image.jbc> [-- <program args>...]
 *
 * The compiler behaviour is picked with FAKE_JV_COMPILE (ok, diag_multi, ...)
 * and the run exit status with FAKE_JV_RUN ("exit<N>").  Every invocation
 * appends its argv and cwd to the file named by FAKE_JV_LOG.  All paths used by
 * the test are ASCII (they may contain spaces).
 */
#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#define FAKE_CHDIR _chdir
#define FAKE_GETCWD _getcwd
#else
#include <unistd.h>
#define FAKE_CHDIR chdir
#define FAKE_GETCWD getcwd
#endif

static void log_line(const char* prefix, const char* value) {
    const char* logpath = getenv("FAKE_JV_LOG");
    FILE* f;
    if (logpath == NULL || logpath[0] == '\0') {
        return;
    }
    f = fopen(logpath, "ab");
    if (f == NULL) {
        return;
    }
    fputs(prefix, f);
    fputs(value, f);
    fputc('\n', f);
    fclose(f);
}

static void json_string(FILE* f, const char* s) {
    fputc('"', f);
    for (; *s != '\0'; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c == '"') {
            fputs("\\\"", f);
        } else if (c == '\\') {
            fputs("\\\\", f);
        } else if (c == '\n') {
            fputs("\\n", f);
        } else if (c == '\r') {
            fputs("\\r", f);
        } else if (c == '\t') {
            fputs("\\t", f);
        } else if (c < 0x20u) {
            fprintf(f, "\\u%04x", (unsigned)c);
        } else {
            fputc((int)c, f);
        }
    }
    fputc('"', f);
}

static void module_name(const char* entry, char* out, size_t cap) {
    const char* base = entry;
    const char* p;
    size_t n;
    for (p = entry; *p != '\0'; ++p) {
        if (*p == '\\' || *p == '/') {
            base = p + 1;
        }
    }
    n = strlen(base);
    if (n >= 4u && strcmp(base + n - 4u, ".jde") == 0) {
        n -= 4u;
    }
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(out, base, n);
    out[n] = '\0';
}

static void write_success_doc(const char* path, const char* entry, const char* sema_root) {
    FILE* f = fopen(path, "wb");
    char mod[512];
    if (f == NULL) {
        return;
    }
    module_name(entry, mod, sizeof(mod));
    fputs("{\"schemaVersion\":1,\"ok\":true,\"entry\":", f);
    json_string(f, entry);
    fputs(",\"mode\":", f);
    json_string(f, sema_root != NULL ? "project" : "single");
    fputs(",\"semaRoot\":", f);
    if (sema_root != NULL) {
        json_string(f, sema_root);
    } else {
        fputs("null", f);
    }
    fputs(",\"module\":", f);
    json_string(f, mod);
    fputs(",\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},\"diagnostics\":[]}\n", f);
    fclose(f);
}

/* Three diagnostics in a fixed (already sorted-looking) order, covering the
 * three human-rendering shapes: no file, file without span, file with span. */
static void write_diag_multi_doc(const char* path, const char* entry, const char* sema_root) {
    FILE* f = fopen(path, "wb");
    char mod[512];
    if (f == NULL) {
        return;
    }
    module_name(entry, mod, sizeof(mod));
    fputs("{\"schemaVersion\":1,\"ok\":false,\"entry\":", f);
    json_string(f, entry);
    fputs(",\"mode\":", f);
    json_string(f, sema_root != NULL ? "project" : "single");
    fputs(",\"semaRoot\":", f);
    if (sema_root != NULL) {
        json_string(f, sema_root);
    } else {
        fputs("null", f);
    }
    fputs(",\"module\":", f);
    json_string(f, mod);
    fputs(",\"summary\":{\"errors\":3,\"warnings\":0,\"notes\":0,\"total\":3},\"diagnostics\":[", f);
    fputs("{\"severity\":\"error\",\"phase\":\"emit\",\"code\":\"EmitError\","
          "\"message\":\"print argument type 'float' is not supported\",\"module\":\"\"},", f);
    fputs("{\"severity\":\"error\",\"phase\":\"sema\",\"code\":\"ImportCycle\","
          "\"message\":\"circular import involving 'a'\",\"module\":\"a\",\"file\":", f);
    json_string(f, entry);
    fputs("},", f);
    fputs("{\"severity\":\"error\",\"phase\":\"lex\",\"code\":\"UnterminatedString\","
          "\"message\":\"unterminated string literal\",\"module\":", f);
    json_string(f, mod);
    fputs(",\"file\":", f);
    json_string(f, entry);
    fputs(",\"span\":{\"startLine\":2,\"startColumn\":21,\"endLine\":2,\"endColumn\":26}}", f);
    fputs("]}\n", f);
    fclose(f);
}

static void write_contradict_doc(const char* path, const char* entry) {
    FILE* f = fopen(path, "wb");
    if (f == NULL) {
        return;
    }
    /* ok=true while summary.errors=1 and one error diagnostic: self-contradictory. */
    fputs("{\"schemaVersion\":1,\"ok\":true,\"entry\":", f);
    json_string(f, entry);
    fputs(",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\","
          "\"summary\":{\"errors\":1,\"warnings\":0,\"notes\":0,\"total\":1},"
          "\"diagnostics\":[{\"severity\":\"error\",\"phase\":\"emit\",\"code\":\"EmitError\","
          "\"message\":\"m\",\"module\":\"\"}]}\n", f);
    fclose(f);
}

static void write_extra_field_doc(const char* path, const char* entry) {
    FILE* f = fopen(path, "wb");
    if (f == NULL) {
        return;
    }
    fputs("{\"schemaVersion\":1,\"ok\":true,\"entry\":", f);
    json_string(f, entry);
    fputs(",\"mode\":\"single\",\"semaRoot\":null,\"module\":\"m\","
          "\"summary\":{\"errors\":0,\"warnings\":0,\"notes\":0,\"total\":0},"
          "\"diagnostics\":[],\"extra\":1}\n", f);
    fclose(f);
}

static int compiler_role(int argc, char** argv) {
    const char* entry = NULL;
    const char* emit = NULL;
    const char* diag = NULL;
    const char* sema_root = NULL;
    const char* mode;
    const char* env;
    int i;
    int dashes = -1;

    for (i = 0; i < argc; ++i) {
        log_line("compile arg=", argv[i]);
    }
    fputs("FAKE-COMPILER-STDOUT\n", stdout);
    fputs("FAKE-COMPILER-STDERR\n", stderr);
    fflush(stdout);
    fflush(stderr);

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            dashes = i;
            break;
        }
    }
    if (dashes < 0 || dashes + 1 >= argc) {
        return 8;
    }
    entry = argv[dashes + 1];
    for (i = dashes + 2; i < argc; ++i) {
        if (strcmp(argv[i], "--emit-jbc") == 0 && i + 1 < argc) {
            emit = argv[++i];
        } else if (strcmp(argv[i], "--diagnostics-json") == 0 && i + 1 < argc) {
            diag = argv[++i];
        } else if (strcmp(argv[i], "--sema-root") == 0 && i + 1 < argc) {
            sema_root = argv[++i];
        }
    }
    if (emit == NULL || diag == NULL) {
        return 8;
    }
    env = getenv("FAKE_JV_COMPILE");
    mode = (env != NULL && env[0] != '\0') ? env : "ok";

    if (strcmp(mode, "ok") == 0) {
        FILE* f = fopen(emit, "wb");
        if (f == NULL) {
            return 9;
        }
        fputs("JBCFAKE\n", f);
        fclose(f);
        write_success_doc(diag, entry, sema_root);
        return 0;
    }
    if (strcmp(mode, "diag_multi") == 0) {
        write_diag_multi_doc(diag, entry, sema_root);
        return 0;
    }
    if (strcmp(mode, "bad_json") == 0) {
        FILE* f = fopen(diag, "wb");
        if (f != NULL) {
            fputs("{\"schemaVersion\":1,\"ok\":true", f);
            fclose(f);
        }
        return 0;
    }
    if (strcmp(mode, "no_json") == 0) {
        return 0;
    }
    if (strcmp(mode, "contradict") == 0) {
        write_contradict_doc(diag, entry);
        return 0;
    }
    if (strcmp(mode, "garbage") == 0) {
        write_extra_field_doc(diag, entry);
        return 0;
    }
    if (strcmp(mode, "exit7") == 0) {
        return 7;
    }
    if (strcmp(mode, "empty_image") == 0) {
        FILE* f = fopen(emit, "wb");
        if (f != NULL) {
            fclose(f);
        }
        write_success_doc(diag, entry, sema_root);
        return 0;
    }
    if (strcmp(mode, "no_image") == 0) {
        write_success_doc(diag, entry, sema_root);
        return 0;
    }
    if (strcmp(mode, "diag_no_image") == 0) {
        /* ok=false doc while a stale image file exists at the emit path. */
        FILE* f = fopen(emit, "wb");
        if (f != NULL) {
            fputs("STALE", f);
            fclose(f);
        }
        write_diag_multi_doc(diag, entry, sema_root);
        return 0;
    }
    return 8;
}

static int run_role(int argc, char** argv) {
    const char* env;
    const char* mode = "ok";
    int i;
    int code = 0;
    int ordinal = 0;
    bool saw_dashes = false;

    for (i = 0; i < argc; ++i) {
        log_line("run arg=", argv[i]);
    }
    fputs("FAKE-VM-STDOUT\n", stdout);
    fputs("FAKE-VM-STDERR\n", stderr);
    for (i = 2; i < argc; ++i) {
        if (!saw_dashes) {
            if (strcmp(argv[i], "--") == 0) {
                saw_dashes = true;
            }
            continue;
        }
        printf("ARG:%d:%s\n", ordinal, argv[i]);
        ordinal++;
    }
    fflush(stdout);
    fflush(stderr);
    env = getenv("FAKE_JV_RUN");
    if (env != NULL && env[0] != '\0') {
        mode = env;
    }
    if (strncmp(mode, "exit", 4) == 0) {
        code = atoi(mode + 4);
    }
    return code;
}

int main(int argc, char** argv) {
    char cwd[2048];
    bool compiler = (argc >= 3 && strcmp(argv[2], "--entry") == 0);
#if defined(_WIN32)
    (void)_setmode(_fileno(stdout), _O_BINARY);
    (void)_setmode(_fileno(stderr), _O_BINARY);
#endif
    if (FAKE_GETCWD(cwd, (int)sizeof(cwd)) == NULL) {
        cwd[0] = '\0';
    }
    if (compiler) {
        log_line("compile exe=", argv[0]);
        log_line("compile cwd=", cwd);
        return compiler_role(argc, argv);
    }
    log_line("run cwd=", cwd);
    return run_role(argc, argv);
}
