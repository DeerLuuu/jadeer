/* t6 runtime tests: std.fs mutations (is_file/mkdir/remove/rename), std.env
 * existence/default helpers, std.io stdin (shared byte stream, read_line /
 * read_all / read_all_bytes, limits, invalid UTF-8) and raw stdout/stderr
 * byte writes through injected sinks.  Language-level lowering/diagnostics
 * are covered by compiler/fixtures/std_t6_* and std_t6_check.ps1. */

#include "runtime_internal.h"
#include "host_builtins.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <process.h>
#define T6_CHDIR _chdir
#define T6_MKDIR(p) _mkdir(p)
#define T6_RMDIR(p) _rmdir(p)
#define T6_REMOVE(p) _unlink(p)
#define T6_GETPID() _getpid()
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#define T6_CHDIR chdir
#define T6_MKDIR(p) mkdir(p, 0700)
#define T6_RMDIR(p) rmdir(p)
#define T6_REMOVE(p) unlink(p)
#define T6_GETPID() getpid()
#endif

static int g_checks = 0;
static int g_fail = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_fail++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

static JValue bind_name(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

static JResult call_b(JState* s, const char* name, const JValue* args,
                      size_t argc, JValue* out) {
    JValue h = bind_name(s, name);
    return j_function_call(s, h, args, argc, out);
}

static JValue str_of(JState* s, const char* text) {
    JValue v = j_value_null();
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static bool text_is(JState* s, JValue v, const char* want) {
    size_t wlen = strlen(want);
    return v.tag == JV_STRING && j_string_len(s, v) == wlen &&
           (wlen == 0 || memcmp(j_string_data(s, v), want, wlen) == 0);
}

static char g_prefix[64];

static void make_name(char* out, size_t cap, const char* suffix) {
    snprintf(out, cap, "%s%s", g_prefix, suffix);
}

static JResult fs_write(JState* s, const char* path, const char* text) {
    return j_fs_write_file(s, path, strlen(path), text, strlen(text));
}

static void test_registry(void) {
    JState* s = j_rt_new();
    static const char* const names[13] = {
        "fs.is_file", "fs.mkdir", "fs.remove", "fs.rename",
        "proc.env_has", "proc.env_or",
        "io.write_line", "io.write_err_line", "io.write_bytes",
        "io.write_err_bytes", "io.read_line", "io.read_all",
        "io.read_all_bytes"
    };
    static const size_t arities[13] = {1, 2, 1, 2, 1, 2, 1, 1, 1, 1, 0, 0, 0};
    int i;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    for (i = 0; i < 13; ++i) {
        JValue h = j_host_builtin(s, names[i], strlen(names[i]));
        CHECK(h.tag == JV_FUNCTION);
        CHECK(j_function_arity(s, h) == arities[i]);
        CHECK(!j_function_is_variadic(s, h));
    }
    /* reused existing rows needed by the new std functions are present */
    {
        static const char* const reused[10] = {
            "fs.list_dir", "fs.exists", "fs.is_dir", "fs.read_text",
            "fs.write_text", "fs.read_bytes", "fs.write_bytes", "proc.env",
            "time.unix_ms", "time.monotonic_ms"
        };
        for (i = 0; i < 10; ++i) {
            CHECK(j_host_builtin(s, reused[i], strlen(reused[i])).tag ==
                  JV_FUNCTION);
        }
    }
    j_rt_free(s);
    printf("t6 registry: OK\n");
}

static void test_fs_ops(void) {
    JState* s = j_rt_new();
    char base[96];
    char d1[96];
    char p[160];
    char deep[96];
    char f[160];
    bool b = false;
    JValue text;
    int i;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    make_name(base, sizeof base, "_fs");
    CHECK(T6_MKDIR(base) == 0);
    CHECK(T6_CHDIR(base) == 0);

    /* mkdir non-recursive, is_dir / is_file / exists */
    CHECK(j_fs_mkdir(s, "d1", 2, false) == JR_OK);
    CHECK(j_fs_exists(s, "d1", 2, &b) == JR_OK && b);
    CHECK(j_fs_is_dir(s, "d1", 2, &b) == JR_OK && b);
    CHECK(j_fs_is_file(s, "d1", 2, &b) == JR_OK && !b);
    CHECK(j_fs_mkdir(s, "d1", 2, false) == JR_ERR_IO);
    CHECK(j_fs_mkdir(s, "d1", 2, true) == JR_OK); /* existing dir: no-op */

    /* missing queries are false, never errors */
    CHECK(j_fs_exists(s, "no_such", 7, &b) == JR_OK && !b);
    CHECK(j_fs_is_dir(s, "no_such", 7, &b) == JR_OK && !b);
    CHECK(j_fs_is_file(s, "no_such", 7, &b) == JR_OK && !b);

    /* files: is_file true, is_dir false, read/write legacy still works */
    CHECK(fs_write(s, "d1/f.txt", "hello") == JR_OK);
    CHECK(j_fs_is_file(s, "d1/f.txt", 8, &b) == JR_OK && b);
    CHECK(j_fs_is_dir(s, "d1/f.txt", 8, &b) == JR_OK && !b);
    CHECK(j_fs_read_string(s, "d1/f.txt", 8, &text) == JR_OK);
    CHECK(text_is(s, text, "hello"));

    /* recursive mkdir creates all missing parents; non-recursive missing
     * parent is NOT_FOUND; an existing non-directory is IO for both modes */
    CHECK(j_fs_mkdir(s, "deep/a/b/c", 10, true) == JR_OK);
    CHECK(j_fs_is_dir(s, "deep/a/b/c", 10, &b) == JR_OK && b);
    CHECK(j_fs_mkdir(s, "deep/a/b/c", 10, true) == JR_OK);
    CHECK(j_fs_mkdir(s, "missing_parent/x", 16, false) == JR_ERR_NOT_FOUND);
    CHECK(j_fs_mkdir(s, "d1/f.txt", 8, false) == JR_ERR_IO);
    CHECK(j_fs_mkdir(s, "d1/f.txt", 8, true) == JR_ERR_IO);
    CHECK(j_fs_mkdir(s, "d1/f.txt/sub", 12, true) == JR_ERR_IO);
    /* no rollback requirement: partial parents from a failed recursive call
     * may exist; just make sure a later recursive call still succeeds */
    CHECK(j_fs_mkdir(s, "deep2/x/y", 9, true) == JR_OK);

    /* list_dir still returns bare entry names (legacy API untouched) */
    {
        JValue arr;
        size_t k;
        bool saw_f = false;
        CHECK(j_fs_list_dir(s, "d1", 2, &arr) == JR_OK);
        CHECK(arr.tag == JV_ARRAY && j_array_len(s, arr) == 1);
        k = j_array_get(s, arr, 0).tag == JV_STRING ? 0 : 0;
        (void)k;
        CHECK(text_is(s, j_array_get(s, arr, 0), "f.txt"));
        saw_f = true;
        CHECK(saw_f);
    }

    /* remove: file, empty dir, non-empty dir -> IO, missing -> NOT_FOUND */
    CHECK(j_fs_remove(s, "d1/f.txt", 8) == JR_OK);
    CHECK(j_fs_exists(s, "d1/f.txt", 8, &b) == JR_OK && !b);
    CHECK(j_fs_remove(s, "d1/f.txt", 8) == JR_ERR_NOT_FOUND);
    CHECK(j_fs_remove(s, "d1", 2) == JR_OK);
    CHECK(j_fs_exists(s, "d1", 2, &b) == JR_OK && !b);
    CHECK(fs_write(s, "ne.txt", "x") == JR_OK);
    CHECK(j_fs_mkdir(s, "ne", 2, false) == JR_OK);
    CHECK(fs_write(s, "ne/x.txt", "x") == JR_OK);
    CHECK(j_fs_remove(s, "ne", 2) == JR_ERR_IO);
    CHECK(j_fs_remove(s, "ne/x.txt", 8) == JR_OK);
    CHECK(j_fs_remove(s, "ne", 2) == JR_OK);
    CHECK(j_fs_remove(s, "ne.txt", 6) == JR_OK);

    /* rename: file -> new name, overwrite existing file, directory -> new
     * name, dir onto file IO, file onto dir IO, missing source NOT_FOUND,
     * missing destination parent NOT_FOUND, same text no-op */
    CHECK(j_fs_mkdir(s, "r", 1, false) == JR_OK);
    CHECK(fs_write(s, "r/a.txt", "A") == JR_OK);
    CHECK(j_fs_rename(s, "r/a.txt", 7, "r/b.txt", 7) == JR_OK);
    CHECK(j_fs_exists(s, "r/a.txt", 7, &b) == JR_OK && !b);
    CHECK(j_fs_read_string(s, "r/b.txt", 7, &text) == JR_OK);
    CHECK(text_is(s, text, "A"));
    CHECK(fs_write(s, "r/c.txt", "C") == JR_OK);
    CHECK(j_fs_rename(s, "r/b.txt", 7, "r/c.txt", 7) == JR_OK);
    CHECK(j_fs_exists(s, "r/b.txt", 7, &b) == JR_OK && !b);
    CHECK(j_fs_read_string(s, "r/c.txt", 7, &text) == JR_OK);
    CHECK(text_is(s, text, "A"));
    CHECK(j_fs_rename(s, "r/c.txt", 7, "r/c.txt", 7) == JR_OK);
    CHECK(j_fs_read_string(s, "r/c.txt", 7, &text) == JR_OK);
    CHECK(text_is(s, text, "A"));
    CHECK(j_fs_rename(s, "r/none.txt", 10, "r/none.txt", 10) ==
          JR_ERR_NOT_FOUND);
    CHECK(j_fs_rename(s, "r/none.txt", 10, "r/x.txt", 7) == JR_ERR_NOT_FOUND);
    CHECK(j_fs_rename(s, "r/c.txt", 7, "r/absent/x.txt", 14) ==
          JR_ERR_NOT_FOUND);
    CHECK(j_fs_mkdir(s, "r/dir", 5, false) == JR_OK);
    CHECK(j_fs_rename(s, "r/c.txt", 7, "r/dir", 5) == JR_ERR_IO);
    CHECK(j_fs_rename(s, "r/dir", 5, "r/c.txt", 7) == JR_ERR_IO);
    CHECK(j_fs_rename(s, "r/dir", 5, "r/dir2", 6) == JR_OK);
    CHECK(j_fs_is_dir(s, "r/dir2", 6, &b) == JR_OK && b);
    CHECK(j_fs_rename(s, "r/dir2", 6, "r/dir", 5) == JR_OK);
    CHECK(j_fs_is_dir(s, "r/dir", 5, &b) == JR_OK && b);
    /* bad path texts are rejected before any OS call */
    CHECK(j_fs_rename(s, "", 0, "r/z", 3) == JR_ERR_BAD_ARG);
    CHECK(j_fs_rename(s, "r/c.txt", 7, "", 0) == JR_ERR_BAD_ARG);
    CHECK(j_fs_rename(s, "a\0b", 3, "r/z", 3) == JR_ERR_BAD_ARG);
    CHECK(j_fs_rename(s, "r/c.txt", 7, "a\0b", 3) == JR_ERR_BAD_ARG);
    CHECK(j_fs_exists(s, "", 0, &b) == JR_ERR_BAD_ARG);
    CHECK(j_fs_is_file(s, "", 0, &b) == JR_ERR_BAD_ARG);
    CHECK(j_fs_mkdir(s, "", 0, false) == JR_ERR_BAD_ARG);
    CHECK(j_fs_remove(s, "", 0) == JR_ERR_BAD_ARG);

    /* cleanup inside the work directory (deep2 and the rest) */
    CHECK(j_fs_remove(s, "deep/a/b/c", 10) == JR_OK);
    CHECK(j_fs_remove(s, "deep/a/b", 8) == JR_OK);
    CHECK(j_fs_remove(s, "deep/a", 6) == JR_OK);
    CHECK(j_fs_remove(s, "deep", 4) == JR_OK);
    CHECK(j_fs_mkdir(s, "deep2/x/y/z", 11, true) == JR_OK);
    CHECK(j_fs_remove(s, "deep2/x/y/z", 11) == JR_OK);
    CHECK(j_fs_remove(s, "deep2/x/y", 9) == JR_OK);
    CHECK(j_fs_remove(s, "deep2/x", 7) == JR_OK);
    CHECK(j_fs_remove(s, "deep2", 5) == JR_OK);
    CHECK(j_fs_remove(s, "r/c.txt", 7) == JR_OK);
    CHECK(j_fs_remove(s, "r/dir", 5) == JR_OK);
    CHECK(j_fs_remove(s, "r", 1) == JR_OK);

    CHECK(T6_CHDIR("..") == 0);
    CHECK(T6_RMDIR(base) == 0);
    (void)d1;
    (void)p;
    (void)deep;
    (void)f;
    (void)i;
    j_rt_free(s);
    printf("t6 fs ops: OK\n");
}

static void test_env_ops(void) {
    JState* s = j_rt_new();
    char name[96];
    char* longname;
    bool b = false;
    JValue out;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    make_name(name, sizeof name, "_ENV_A");
#if defined(_WIN32)
    CHECK(_putenv_s(name, "hello") == 0);
#else
    CHECK(setenv(name, "hello", 1) == 0);
#endif
    CHECK(j_process_env_has(s, name, strlen(name), &b) == JR_OK && b);
    CHECK(j_process_env_or(s, name, strlen(name), "def", 3, &out) == JR_OK);
    CHECK(text_is(s, out, "hello"));
    make_name(name, sizeof name, "_ENV_MISSING");
    CHECK(j_process_env_has(s, name, strlen(name), &b) == JR_OK && !b);
    CHECK(j_process_env_or(s, name, strlen(name), "fallback", 8, &out) ==
          JR_OK);
    CHECK(text_is(s, out, "fallback"));
    /* invalid env names: empty, '=', embedded NUL, too long */
    CHECK(j_process_env_has(s, "", 0, &b) == JR_ERR_BAD_ARG);
    CHECK(j_process_env_has(s, "A=B", 3, &b) == JR_ERR_BAD_ARG);
    CHECK(j_process_env_has(s, "A\0B", 3, &b) == JR_ERR_BAD_ARG);
    CHECK(j_process_env_or(s, "A=B", 3, "x", 1, &out) == JR_ERR_BAD_ARG);
    longname = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 1);
    CHECK(longname != NULL);
    if (longname != NULL) {
        memset(longname, 'a', J_PLATFORM_MAX_TEXT_BYTES + 1);
        CHECK(j_process_env_has(s, longname, J_PLATFORM_MAX_TEXT_BYTES + 1,
                                &b) == JR_ERR_BAD_ARG);
        free(longname);
    }
#if !defined(_WIN32)
    /* Empty value exists and is distinct from missing (POSIX only: Windows
     * environment blocks cannot carry an empty value through SetEnvironment). */
    make_name(name, sizeof name, "_ENV_EMPTY");
    CHECK(setenv(name, "", 1) == 0);
    CHECK(j_process_env_has(s, name, strlen(name), &b) == JR_OK && b);
    CHECK(j_process_env_or(s, name, strlen(name), "def", 3, &out) == JR_OK);
    CHECK(out.tag == JV_STRING && j_string_len(s, out) == 0);
    unsetenv(name);
#endif
    make_name(name, sizeof name, "_ENV_A");
#if defined(_WIN32)
    CHECK(_putenv_s(name, "") == 0);
#else
    unsetenv(name);
#endif
    CHECK(j_process_env_has(s, name, strlen(name), &b) == JR_OK && !b);
    j_rt_free(s);
    printf("t6 env ops: OK\n");
}

/* Redirect stdin from a byte file (returns true on success). */
static bool stdin_from(const char* path) {
    return freopen(path, "rb", stdin) != NULL;
}

static void write_file_raw(const char* path, const void* data, size_t len) {
    FILE* f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f != NULL) {
        if (len > 0) {
            CHECK(fwrite(data, 1, len, f) == len);
        }
        CHECK(fclose(f) == 0);
    }
}

static void test_io_stdin(void) {
    JState* s = j_rt_new();
    char path[128];
    JValue out;
    static const unsigned char in1[] = {
        0x0D, 0x0A, 0x61, 0x0D, 0x0A, 0x62, 0x0A, 0x0A, 0x6C, 0x61, 0x73,
        0x74, 0x0D /* \r\n a\r\n b\n \n last\r */
    };
    static const unsigned char in2[] = {0x61, 0x0D, 0x0A, 0x62, 0x00, 0x63};
    static const unsigned char bad[] = {0xFF, 0xFE, 0x0A};
    unsigned char* big;
    const size_t cap = J_STDIO_MAX_LINE_BYTES;
    size_t i;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    make_name(path, sizeof path, "_in1.bin");
    write_file_raw(path, in1, sizeof in1);
    CHECK(stdin_from(path));
    CHECK(j_io_read_line(s, &out) == JR_OK && text_is(s, out, ""));
    CHECK(j_io_read_line(s, &out) == JR_OK && text_is(s, out, "a"));
    CHECK(j_io_read_line(s, &out) == JR_OK && text_is(s, out, "b"));
    CHECK(j_io_read_line(s, &out) == JR_OK && text_is(s, out, ""));
    CHECK(j_io_read_line(s, &out) == JR_OK);
    CHECK(out.tag == JV_STRING && j_string_len(s, out) == 5 &&
          memcmp(j_string_data(s, out), "last\r", 5) == 0);
    CHECK(j_io_read_line(s, &out) == JR_OK && out.tag == JV_NULL);
    CHECK(j_io_read_line(s, &out) == JR_OK && out.tag == JV_NULL);
    CHECK(j_io_read_all(s, &out) == JR_OK && text_is(s, out, ""));
    CHECK(j_io_read_all_bytes(s, &out) == JR_OK && out.tag == JV_ARRAY &&
          j_array_len(s, out) == 0);

    /* read_all: raw text is not newline-translated; embedded NUL kept */
    make_name(path, sizeof path, "_in2.bin");
    write_file_raw(path, in2, sizeof in2);
    CHECK(stdin_from(path));
    CHECK(j_io_read_all(s, &out) == JR_OK);
    CHECK(out.tag == JV_STRING && j_string_len(s, out) == 6 &&
          memcmp(j_string_data(s, out), in2, 6) == 0);
    CHECK(j_io_read_line(s, &out) == JR_OK && out.tag == JV_NULL);

    /* read_all_bytes: every 0..255 byte in order (JV_INT elements) */
    {
        unsigned char all[256];
        for (i = 0; i < 256; ++i) {
            all[i] = (unsigned char)i;
        }
        make_name(path, sizeof path, "_bytes.bin");
        write_file_raw(path, all, sizeof all);
        CHECK(stdin_from(path));
        CHECK(j_io_read_all_bytes(s, &out) == JR_OK && out.tag == JV_ARRAY);
        CHECK(j_array_len(s, out) == 256);
        for (i = 0; i < 256; ++i) {
            JValue item = j_array_get(s, out, i);
            CHECK(item.tag == JV_INT && item.as.i == (int64_t)i);
        }
        CHECK(j_io_read_all_bytes(s, &out) == JR_OK && out.tag == JV_ARRAY &&
              j_array_len(s, out) == 0);
    }

    /* empty stdin: read_line null / read_all "" / read_all_bytes [] */
    make_name(path, sizeof path, "_empty.bin");
    write_file_raw(path, "", 0);
    CHECK(stdin_from(path));
    CHECK(j_io_read_line(s, &out) == JR_OK && out.tag == JV_NULL);
    CHECK(j_io_read_all(s, &out) == JR_OK && text_is(s, out, ""));
    CHECK(j_io_read_all_bytes(s, &out) == JR_OK && out.tag == JV_ARRAY &&
          j_array_len(s, out) == 0);

    /* invalid UTF-8: read_line and read_all reject with INVALID_UTF8 */
    make_name(path, sizeof path, "_bad.bin");
    write_file_raw(path, bad, sizeof bad);
    CHECK(stdin_from(path));
    CHECK(j_io_read_line(s, &out) == JR_ERR_INVALID_UTF8);
    make_name(path, sizeof path, "_badall.bin");
    write_file_raw(path, bad, 2);
    CHECK(stdin_from(path));
    CHECK(j_io_read_all(s, &out) == JR_ERR_INVALID_UTF8);
    CHECK(stdin_from(path));
    CHECK(j_io_read_all_bytes(s, &out) == JR_OK); /* binary reader is raw */
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 2);

    /* read_line keeps embedded NUL and multi-byte scalars exactly */
    {
        static const unsigned char nul_line[] = {'x', 0x00, 'y', '\n'};
        static const unsigned char uni_line[] = {
            0x68, 0xC3, 0xA9, 0xF0, 0x9F, 0x98, 0x80, '\n' /* h, U+00E9, emoji */
        };
        make_name(path, sizeof path, "_nul_line.bin");
        write_file_raw(path, nul_line, sizeof nul_line);
        CHECK(stdin_from(path));
        CHECK(j_io_read_line(s, &out) == JR_OK && out.tag == JV_STRING &&
              j_string_len(s, out) == 3 &&
              memcmp(j_string_data(s, out), nul_line, 3) == 0);
        CHECK(j_io_read_line(s, &out) == JR_OK && out.tag == JV_NULL);
        make_name(path, sizeof path, "_uni_line.bin");
        write_file_raw(path, uni_line, sizeof uni_line);
        CHECK(stdin_from(path));
        CHECK(j_io_read_line(s, &out) == JR_OK && out.tag == JV_STRING &&
              j_string_len(s, out) == 7 &&
              memcmp(j_string_data(s, out), uni_line, 7) == 0);
        make_name(path, sizeof path, "_nul_line.bin");
        T6_REMOVE(path);
        make_name(path, sizeof path, "_uni_line.bin");
        T6_REMOVE(path);
    }

    /* exact 16 MiB line content is allowed; one more byte is RANGE */
    big = (unsigned char*)malloc(cap + 2);
    CHECK(big != NULL);
    if (big != NULL) {
        memset(big, 'a', cap + 2);
        big[cap] = '\n';
        make_name(path, sizeof path, "_exactline.bin");
        write_file_raw(path, big, cap + 1);
        CHECK(stdin_from(path));
        CHECK(j_io_read_line(s, &out) == JR_OK && out.tag == JV_STRING &&
              j_string_len(s, out) == cap);
        big[cap] = 'a';
        big[cap + 1] = '\n';
        make_name(path, sizeof path, "_longline.bin");
        write_file_raw(path, big, cap + 2);
        CHECK(stdin_from(path));
        CHECK(j_io_read_line(s, &out) == JR_ERR_RANGE);
        /* read_all: exactly cap bytes allowed; cap+1 -> RANGE */
        make_name(path, sizeof path, "_exactall.bin");
        write_file_raw(path, big, cap);
        CHECK(stdin_from(path));
        CHECK(j_io_read_all(s, &out) == JR_OK && out.tag == JV_STRING &&
              j_string_len(s, out) == cap);
        make_name(path, sizeof path, "_longall.bin");
        write_file_raw(path, big, cap + 1);
        CHECK(stdin_from(path));
        CHECK(j_io_read_all(s, &out) == JR_ERR_RANGE);
        CHECK(stdin_from(path));
        CHECK(j_io_read_all_bytes(s, &out) == JR_ERR_RANGE);
        free(big);
    }

    /* release stdin (redirect from the null device) */
#if defined(_WIN32)
    (void)freopen("NUL", "rb", stdin);
#else
    (void)freopen("/dev/null", "rb", stdin);
#endif
    make_name(path, sizeof path, "_in1.bin");
    T6_REMOVE(path);
    make_name(path, sizeof path, "_in2.bin");
    T6_REMOVE(path);
    make_name(path, sizeof path, "_bytes.bin");
    T6_REMOVE(path);
    make_name(path, sizeof path, "_empty.bin");
    T6_REMOVE(path);
    make_name(path, sizeof path, "_bad.bin");
    T6_REMOVE(path);
    make_name(path, sizeof path, "_badall.bin");
    T6_REMOVE(path);
    make_name(path, sizeof path, "_exactline.bin");
    T6_REMOVE(path);
    make_name(path, sizeof path, "_longline.bin");
    T6_REMOVE(path);
    make_name(path, sizeof path, "_exactall.bin");
    T6_REMOVE(path);
    make_name(path, sizeof path, "_longall.bin");
    T6_REMOVE(path);
    j_rt_free(s);
    printf("t6 io stdin: OK\n");
}

/* ---- injected stdout/stderr sinks for raw write tests ---- */
typedef struct T6Sink {
    unsigned char buf[256];
    size_t len;
    int calls;
} T6Sink;

static JResult t6_sink(void* ctx, const char* bytes, size_t len) {
    T6Sink* sk = (T6Sink*)ctx;
    sk->calls++;
    if (len > sizeof(sk->buf) - sk->len) return JR_ERR_IO;
    if (len > 0) memcpy(sk->buf + sk->len, bytes, len);
    sk->len += len;
    return JR_OK;
}

static void test_io_write_sinks(void) {
    JState* s = j_rt_new();
    T6Sink so;
    T6Sink se;
    JValue a[3];
    JValue arr;
    JValue out;
    memset(&so, 0, sizeof so);
    memset(&se, 0, sizeof se);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_io_set_stdout_sink(s, t6_sink, &so);
    j_io_set_stderr_sink(s, t6_sink, &se);

    /* io.write_line: text + LF through the stdout sink */
    a[0] = str_of(s, "A");
    CHECK(call_b(s, "io.write_line", a, 1, &out) == JR_OK);
    CHECK(so.len == 2 && memcmp(so.buf, "A\n", 2) == 0);
    /* reused stdout.write / flush rows behave as before with a sink */
    a[0] = str_of(s, "B");
    CHECK(call_b(s, "stdout.write", a, 1, &out) == JR_OK);
    CHECK(call_b(s, "stdout.flush", a, 0, &out) == JR_OK);
    CHECK(so.len == 3 && so.buf[2] == 'B');
    /* io.write_bytes: raw bytes, no translation */
    arr = j_array_new(s);
    j_array_push(s, arr, j_value_int(65));
    j_array_push(s, arr, j_value_int(0));
    j_array_push(s, arr, j_value_int(10));
    j_array_push(s, arr, j_value_int(13));
    j_array_push(s, arr, j_value_int(128));
    j_array_push(s, arr, j_value_int(255));
    a[0] = arr;
    CHECK(call_b(s, "io.write_bytes", a, 1, &out) == JR_OK);
    CHECK(so.len == 9 && so.buf[3] == 65 && so.buf[4] == 0 &&
          so.buf[5] == 10 && so.buf[6] == 13 && so.buf[7] == 128 &&
          so.buf[8] == 255);
    /* empty array writes nothing */
    a[0] = j_array_new(s);
    CHECK(call_b(s, "io.write_bytes", a, 1, &out) == JR_OK);
    CHECK(so.len == 9);

    /* stderr channel */
    a[0] = str_of(s, "E");
    CHECK(call_b(s, "io.write_err_line", a, 1, &out) == JR_OK);
    CHECK(se.len == 2 && memcmp(se.buf, "E\n", 2) == 0);
    arr = j_array_new(s);
    j_array_push(s, arr, j_value_int(66));
    j_array_push(s, arr, j_value_int(0));
    j_array_push(s, arr, j_value_int(10));
    a[0] = arr;
    CHECK(call_b(s, "io.write_err_bytes", a, 1, &out) == JR_OK);
    CHECK(se.len == 5 && se.buf[2] == 66 && se.buf[3] == 0 && se.buf[4] == 10);
    a[0] = str_of(s, "F");
    CHECK(call_b(s, "stderr.write", a, 1, &out) == JR_OK);
    CHECK(call_b(s, "stderr.flush", a, 0, &out) == JR_OK);
    CHECK(se.len == 6 && se.buf[5] == 'F');

    /* element validation happens before any write: out-of-range -> HostRange
     * (JR_ERR_THROWN through the host call bridge), zero new bytes */
    {
        size_t before = so.len;
        int calls_before = so.calls;
        arr = j_array_new(s);
        j_array_push(s, arr, j_value_int(1));
        j_array_push(s, arr, j_value_int(256));
        a[0] = arr;
        CHECK(call_b(s, "io.write_bytes", a, 1, &out) == JR_ERR_THROWN &&
              j_value_is_throwable(out));
        CHECK(so.len == before);
        arr = j_array_new(s);
        j_array_push(s, arr, j_value_int(-1));
        a[0] = arr;
        CHECK(call_b(s, "io.write_bytes", a, 1, &out) == JR_ERR_THROWN);
        CHECK(so.len == before);
        /* non-int element -> HostBadArg (JR_ERR_THROWN), no bytes written */
        arr = j_array_new(s);
        j_array_push(s, arr, j_value_int(1));
        j_array_push(s, arr, j_value_float(1.0));
        a[0] = arr;
        CHECK(call_b(s, "io.write_bytes", a, 1, &out) == JR_ERR_THROWN &&
              j_value_is_throwable(out));
        CHECK(so.len == before);
        CHECK(so.calls == calls_before);
        /* wrong dynamic tag for the array itself -> BAD_TAG */
        a[0] = str_of(s, "not an array");
        CHECK(call_b(s, "io.write_bytes", a, 1, &out) == JR_ERR_BAD_TAG);
        CHECK(call_b(s, "io.write_err_bytes", a, 1, &out) == JR_ERR_BAD_TAG);
    }

    j_io_set_stdout_sink(s, NULL, NULL);
    j_io_set_stderr_sink(s, NULL, NULL);
    j_rt_free(s);
    printf("t6 io write sinks: OK\n");
}

int main(void) {
    snprintf(g_prefix, sizeof g_prefix, "jadeer_t6_%ld", (long)T6_GETPID());
    test_registry();
    test_fs_ops();
    test_env_ops();
    test_io_stdin();
    test_io_write_sinks();
    if (g_fail != 0) {
        fprintf(stderr, "test_std_fs_io: %d/%d checks FAILED\n", g_fail,
                g_checks);
        return 1;
    }
    printf("test_std_fs_io: all %d checks passed\n", g_checks);
    return 0;
}
