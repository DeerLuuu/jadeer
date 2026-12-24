/* Independent RN-G verification: file API (j_fs_read_string / j_fs_write_file
 * / j_fs_exists / j_fs_is_dir) -- contract matrix RN-G-P-01..RN-G-P-06.
 *
 * Contract: docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md (frozen round 1).
 * Only the public API is exercised; OS calls are confined to preparing and
 * cleaning the process-unique temporary sandbox and to chdir for RN-G-P-06
 * (test-side platform use is permitted by contract 13). */
#include "rng_check.h"

static const char g_ascii[] = "hello ASCII";
static const char g_longer[] = "a much longer original content";
static const char g_shorter[] = "short";
/* "hello" + U+00E9 + "-": h(1) e(2 bytes) l l o - => then U+4E16 U+754C
 * (3+3 bytes) + "-" + U+1F600 (4 bytes). Total 18 bytes, 10 code points. */
static const char g_utf8_text[] =
    "h\xC3\xA9llo-\xE4\xB8\x96\xE7\x95\x8C-\xF0\x9F\x98\x80";
static const char g_raw[5] = {'a', '\0', 'b', '\0', 'c'};

/* RN-G-P-01: ASCII round trip, overwrite truncation, empty-file round trip. */
static void p01_roundtrip(JState* s) {
    char path[2048];
    size_t plen;
    size_t before;
    JValue out;
    JValue out2;

    rng_tmp_path(path, sizeof(path), "p01.txt");
    plen = strlen(path);

    CHECK_RESULT(j_fs_write_file(s, path, plen, g_ascii,
                                 sizeof(g_ascii) - 1), JR_OK);
    {
        bool ex = false;
        bool isdir = true;
        CHECK_RESULT(j_fs_exists(s, path, plen, &ex), JR_OK);
        CHECK_C(ex);
        CHECK_RESULT(j_fs_is_dir(s, path, plen, &isdir), JR_OK);
        CHECK_C(!isdir);
    }

    before = j_gc_object_count(s);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, path, plen, &out), JR_OK);
    rng_check_jstring(s, out, g_ascii, sizeof(g_ascii) - 1);
    CHECK_C(j_gc_object_count(s) == before + 1); /* exactly one new JString */

    /* Overwrite truncates: the short content must fully replace the long
     * one (no residue of the earlier bytes). */
    CHECK_RESULT(j_fs_write_file(s, path, plen, g_longer,
                                 sizeof(g_longer) - 1), JR_OK);
    CHECK_RESULT(j_fs_write_file(s, path, plen, g_shorter,
                                 sizeof(g_shorter) - 1), JR_OK);
    out2 = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, path, plen, &out2), JR_OK);
    rng_check_jstring(s, out2, g_shorter, sizeof(g_shorter) - 1);

    /* Empty file: bytes == NULL is legal exactly when len == 0. */
    CHECK_RESULT(j_fs_write_file(s, path, plen, NULL, 0), JR_OK);
    out2 = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, path, plen, &out2), JR_OK);
    CHECK_C(out2.tag == JV_STRING);
    CHECK_C(j_string_len(s, out2) == 0);
    CHECK_C(j_string_codepoint_count(s, out2) == 0);

    printf("RN-G-P-01 write/read roundtrip: OK\n");
}

/* RN-G-P-02: UTF-8 content round trip and embedded-0x00 raw-byte round trip
 * (write side is byte-transparent, JString byte_len exact); keys are
 * explicit-length (no read past path_len). */
static void p02_utf8_and_raw(JState* s) {
    char path[2048];
    char slice[2200];
    size_t plen;
    JValue out;

    rng_tmp_path(path, sizeof(path), "p02.bin");
    plen = strlen(path);

    CHECK_RESULT(j_fs_write_file(s, path, plen, g_utf8_text,
                                 sizeof(g_utf8_text) - 1), JR_OK);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, path, plen, &out), JR_OK);
    rng_check_jstring(s, out, g_utf8_text, sizeof(g_utf8_text) - 1);
    CHECK_C(j_string_len(s, out) == 18);
    CHECK_C(j_string_codepoint_count(s, out) == 10);

    CHECK_RESULT(j_fs_write_file(s, path, plen, g_raw, sizeof(g_raw)), JR_OK);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, path, plen, &out), JR_OK);
    CHECK_C(out.tag == JV_STRING);
    CHECK_C(j_string_len(s, out) == 5); /* embedded NULs count toward len */
    CHECK_C(memcmp(j_string_data(s, out), g_raw, sizeof(g_raw)) == 0);

    /* Explicit-length key: trailing bytes of the host buffer are ignored. */
    CHECK(plen + 8 < sizeof(slice));
    memcpy(slice, path, plen);
    memcpy(slice + plen, "TRAILING", 8);
    {
        bool ex = false;
        CHECK_RESULT(j_fs_exists(s, slice, plen, &ex), JR_OK);
        CHECK_C(ex);
    }

    printf("RN-G-P-02 utf8/raw roundtrip: OK\n");
}

/* RN-G-P-03: exists/is_dir four states; a missing entity is JR_OK + false,
 * explicitly NOT JR_ERR_NOT_FOUND. */
static void p03_exists_isdir(JState* s) {
    char file[2048];
    char dir[2048];
    char missing[2048];
    char deep[2048];
    bool ex;
    bool isdir;

    rng_tmp_path(file, sizeof(file), "p03_file.txt");
    CHECK_RESULT(j_fs_write_file(s, file, strlen(file), "x", 1), JR_OK);

    rng_tmp_path(dir, sizeof(dir), "p03_dir");
    rng_mkdir(dir);

    ex = true;
    isdir = true;
    CHECK_RESULT(j_fs_exists(s, file, strlen(file), &ex), JR_OK);
    CHECK_C(ex);
    CHECK_RESULT(j_fs_is_dir(s, file, strlen(file), &isdir), JR_OK);
    CHECK_C(!isdir);

    ex = false;
    isdir = false;
    CHECK_RESULT(j_fs_exists(s, dir, strlen(dir), &ex), JR_OK);
    CHECK_C(ex);
    CHECK_RESULT(j_fs_is_dir(s, dir, strlen(dir), &isdir), JR_OK);
    CHECK_C(isdir);

    rng_tmp_path(missing, sizeof(missing), "p03_missing_xyz");
    ex = true;
    isdir = true;
    CHECK_RESULT(j_fs_exists(s, missing, strlen(missing), &ex), JR_OK);
    CHECK_C(!ex);
    CHECK_RESULT(j_fs_is_dir(s, missing, strlen(missing), &isdir), JR_OK);
    CHECK_C(!isdir);

    /* A missing entity under a missing parent is the same query semantics. */
    rng_tmp_path2(deep, sizeof(deep), "p03_no_such_dir", "child.txt");
    ex = true;
    isdir = true;
    CHECK_RESULT(j_fs_exists(s, deep, strlen(deep), &ex), JR_OK);
    CHECK_C(!ex);
    CHECK_RESULT(j_fs_is_dir(s, deep, strlen(deep), &isdir), JR_OK);
    CHECK_C(!isdir);

    printf("RN-G-P-03 exists/is_dir states: OK\n");
}

/* RN-G-P-04: write with a missing parent -> NOT_FOUND; write/read with a
 * directory target -> IO; every failure leaves zero GC objects. */
static void p04_dir_targets(JState* s) {
    char dir[2048];
    char no_parent[2048];
    size_t before;
    JValue out;

    rng_tmp_path(dir, sizeof(dir), "p04_dir");
    rng_mkdir(dir);

    rng_tmp_path2(no_parent, sizeof(no_parent), "p04_no_such_dir",
                  "child.txt");
    before = j_gc_object_count(s);
    CHECK_RESULT(j_fs_write_file(s, no_parent, strlen(no_parent), "x", 1),
                 JR_ERR_NOT_FOUND);
    CHECK_C(j_gc_object_count(s) == before); /* write_file never allocates */

    before = j_gc_object_count(s);
    CHECK_RESULT(j_fs_write_file(s, dir, strlen(dir), "x", 1), JR_ERR_IO);
    CHECK_C(j_gc_object_count(s) == before);

    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, dir, strlen(dir), &out), JR_ERR_IO);
    rng_expect_untouched(out);
    CHECK_C(j_gc_object_count(s) == before);

    printf("RN-G-P-04 missing parent / dir targets: OK\n");
}

/* RN-G-P-05: RANGE at 16 MiB + 1 (zero objects), success at exactly 16 MiB,
 * and the 4096-byte textual-key boundary (4097 -> BAD_ARG before any OS
 * call). */
static void p05_limits(JState* s) {
    char path[2048];
    size_t plen;
    size_t big = J_FS_MAX_FILE_BYTES;
    char* data;
    char* path4096;
    size_t base;
    JValue out;
    size_t before;

    CHECK(s != NULL);
    rng_tmp_path(path, sizeof(path), "p05.bin");
    plen = strlen(path);

    data = (char*)malloc(big + 1);
    CHECK(data != NULL);
    memset(data, 'a', big + 1);
    data[0] = 'F'; /* detect a shifted/short read */
    data[big - 1] = 'Z';

    /* Exactly the cap reads back byte-exact. */
    CHECK_RESULT(j_fs_write_file(s, path, plen, data, big), JR_OK);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, path, plen, &out), JR_OK);
    CHECK_C(out.tag == JV_STRING);
    CHECK_C(j_string_len(s, out) == big);
    CHECK_C(memcmp(j_string_data(s, out), data, big) == 0);

    /* One byte over -> JR_ERR_RANGE with zero objects and untouched *out. */
    CHECK_RESULT(j_fs_write_file(s, path, plen, data, big + 1), JR_OK);
    before = j_gc_object_count(s);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, path, plen, &out), JR_ERR_RANGE);
    rng_expect_untouched(out);
    CHECK_C(j_gc_object_count(s) == before);

    /* A 4096-byte key (inside the sandbox) passes text validation: only an
     * OS-level outcome is allowed, never JR_ERR_BAD_ARG. */
    base = strlen(g_tmpdir);
    CHECK(base + 1 < J_PLATFORM_MAX_TEXT_BYTES);
    path4096 = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 1);
    CHECK(path4096 != NULL);
    memcpy(path4096, g_tmpdir, base);
#if defined(_WIN32)
    path4096[base] = '\\';
#else
    path4096[base] = '/';
#endif
    memset(path4096 + base + 1, 'a',
           J_PLATFORM_MAX_TEXT_BYTES - base - 1);

    {
        bool ex = true;
        bool isdir = true;
        JResult r;
        r = j_fs_exists(s, path4096, J_PLATFORM_MAX_TEXT_BYTES, &ex);
        CHECK_C(r == JR_OK || r == JR_ERR_NOT_FOUND || r == JR_ERR_IO);
        if (r == JR_OK) {
            CHECK_C(!ex);
        }
        r = j_fs_is_dir(s, path4096, J_PLATFORM_MAX_TEXT_BYTES, &isdir);
        CHECK_C(r == JR_OK || r == JR_ERR_NOT_FOUND || r == JR_ERR_IO);
        if (r == JR_OK) {
            CHECK_C(!isdir);
        }
        before = j_gc_object_count(s);
        out = rng_sentinel();
        r = j_fs_read_string(s, path4096, J_PLATFORM_MAX_TEXT_BYTES, &out);
        CHECK_C(r == JR_ERR_NOT_FOUND || r == JR_ERR_IO);
        rng_expect_untouched(out);
        CHECK_C(j_gc_object_count(s) == before);
        out = rng_sentinel();
        r = j_fs_list_dir(s, path4096, J_PLATFORM_MAX_TEXT_BYTES, &out);
        CHECK_C(r == JR_ERR_NOT_FOUND || r == JR_ERR_IO);
        rng_expect_untouched(out);
        CHECK_C(j_gc_object_count(s) == before);
    }

    /* One byte over the key limit -> BAD_ARG for the whole family, zero
     * side effects, *out untouched. */
    {
        bool flag = true;
        before = j_gc_object_count(s);
        CHECK_RESULT(j_fs_exists(s, path4096, J_PLATFORM_MAX_TEXT_BYTES + 1,
                                 &flag),
                     JR_ERR_BAD_ARG);
        CHECK_C(flag);
        CHECK_RESULT(j_fs_is_dir(s, path4096, J_PLATFORM_MAX_TEXT_BYTES + 1,
                                 &flag),
                     JR_ERR_BAD_ARG);
        CHECK_C(flag);
        out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, path4096,
                                      J_PLATFORM_MAX_TEXT_BYTES + 1, &out),
                     JR_ERR_BAD_ARG);
        rng_expect_untouched(out);
        out = rng_sentinel();
        CHECK_RESULT(j_fs_list_dir(s, path4096,
                                   J_PLATFORM_MAX_TEXT_BYTES + 1, &out),
                     JR_ERR_BAD_ARG);
        rng_expect_untouched(out);
        CHECK_RESULT(j_fs_write_file(s, path4096,
                                     J_PLATFORM_MAX_TEXT_BYTES + 1, "x", 1),
                     JR_ERR_BAD_ARG);
        CHECK_C(j_gc_object_count(s) == before);
    }

    free(path4096);
    free(data);
    printf("RN-G-P-05 size/key limits: OK\n");
}

/* RN-G-P-06: relative paths resolve against the OS process CWD; the runtime
 * neither tracks nor caches a working directory. */
static void p06_relative_cwd(JState* s) {
    char dir_a[2048];
    char dir_b[2048];
    char file_a[2048];
    char file_b[2048];
    static const char relname[] = "rnv_relative_probe.txt";
    static const char text_a[] = "from-cwd-a";
    static const char text_b[] = "from-cwd-b";
    JValue out;

    rng_tmp_path(dir_a, sizeof(dir_a), "p06_a");
    rng_tmp_path(dir_b, sizeof(dir_b), "p06_b");
    rng_mkdir(dir_a);
    rng_mkdir(dir_b);
    rng_tmp_path2(file_a, sizeof(file_a), "p06_a", relname);
    rng_tmp_path2(file_b, sizeof(file_b), "p06_b", relname);

#if defined(_WIN32)
    {
        wchar_t saved[2048];
        wchar_t* w;
        DWORD n = GetCurrentDirectoryW(
            (DWORD)(sizeof(saved) / sizeof(saved[0])), saved);
        CHECK(n > 0 && n < (DWORD)(sizeof(saved) / sizeof(saved[0])));
        w = rng_utf8_to_wide(dir_a);
        CHECK(SetCurrentDirectoryW(w) != 0);
        free(w);
        CHECK_RESULT(j_fs_write_file(s, relname, sizeof(relname) - 1,
                                     text_a, sizeof(text_a) - 1), JR_OK);
        CHECK_RESULT(j_fs_read_string(s, relname, sizeof(relname) - 1, &out),
                     JR_OK);
        rng_check_jstring(s, out, text_a, sizeof(text_a) - 1);
        w = rng_utf8_to_wide(dir_b);
        CHECK(SetCurrentDirectoryW(w) != 0);
        free(w);
        CHECK_RESULT(j_fs_write_file(s, relname, sizeof(relname) - 1,
                                     text_b, sizeof(text_b) - 1), JR_OK);
        out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, relname, sizeof(relname) - 1, &out),
                     JR_OK);
        rng_check_jstring(s, out, text_b, sizeof(text_b) - 1);
        CHECK(SetCurrentDirectoryW(saved) != 0);
    }
#else
    {
        char saved[4096];
        CHECK(getcwd(saved, sizeof(saved)) != NULL);
        CHECK(chdir(dir_a) == 0);
        CHECK_RESULT(j_fs_write_file(s, relname, sizeof(relname) - 1,
                                     text_a, sizeof(text_a) - 1), JR_OK);
        CHECK_RESULT(j_fs_read_string(s, relname, sizeof(relname) - 1, &out),
                     JR_OK);
        rng_check_jstring(s, out, text_a, sizeof(text_a) - 1);
        CHECK(chdir(dir_b) == 0);
        CHECK_RESULT(j_fs_write_file(s, relname, sizeof(relname) - 1,
                                     text_b, sizeof(text_b) - 1), JR_OK);
        out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, relname, sizeof(relname) - 1, &out),
                     JR_OK);
        rng_check_jstring(s, out, text_b, sizeof(text_b) - 1);
        CHECK(chdir(saved) == 0);
    }
#endif

    /* The same relative name resolved to distinct absolute files: proof the
     * runtime delegated resolution to the OS process CWD. */
    CHECK_RESULT(j_fs_read_string(s, file_a, strlen(file_a), &out), JR_OK);
    rng_check_jstring(s, out, text_a, sizeof(text_a) - 1);
    CHECK_RESULT(j_fs_read_string(s, file_b, strlen(file_b), &out), JR_OK);
    rng_check_jstring(s, out, text_b, sizeof(text_b) - 1);

    printf("RN-G-P-06 relative path vs CWD: OK\n");
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    JState* s;
    setvbuf(stdout, NULL, _IONBF, 0);
    rng_tmp_root_create();

    s = j_rt_new();
    CHECK(s != NULL);

    p01_roundtrip(s);
    p02_utf8_and_raw(s);
    p03_exists_isdir(s);
    p04_dir_targets(s);
    p05_limits(s);
    p06_relative_cwd(s);

    j_rt_free(s);
    rng_tmp_root_cleanup();
    return rng_report("test_rng_file");
}
