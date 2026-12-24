/* Independent RN-G verification: directory traversal (j_fs_list_dir) --
 * contract matrix RN-G-P-07..RN-G-P-10 and RN-G-N-01 (POSIX-guard).
 *
 * Contract: docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md (frozen round 1).
 * Only the public API is exercised; OS calls build/clean the sandbox and,
 * on POSIX, create a raw invalid-UTF-8 entry name for RN-G-N-01. */
#include "rng_check.h"

/* "cafe(U+00E9)_Nihon(U+65E5 U+672C)_U+1F600.txt": CJK + emoji entry name. */
static const char g_utf8_name[] =
    "caf\xC3\xA9_\xE6\x97\xA5\xE6\x9C\xAC_\xF0\x9F\x98\x80.txt";

static const char* g_expect[4] = {"one.txt", "two.txt", "sub", g_utf8_name};

/* Asserts the exact member set: each expected name exactly once, no extra
 * items, all items are Strings, no "." / "..", and no separator byte inside
 * any name (entries carry no path prefix). */
static void check_member_set(JState* s, JValue arr) {
    CHECK_C(arr.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, arr) == 4);
    for (size_t i = 0; i < 4; ++i) {
        CHECK_C(rng_array_has_name(s, arr, g_expect[i]));
    }
    CHECK_C(!rng_array_has_name(s, arr, "."));
    CHECK_C(!rng_array_has_name(s, arr, ".."));
    for (size_t i = 0; i < j_array_len(s, arr); ++i) {
        JValue item = j_array_get(s, arr, i);
        const char* data;
        size_t n;
        CHECK_C(item.tag == JV_STRING);
        data = j_string_data(s, item);
        n = j_string_len(s, item);
        CHECK_C(n > 0);
        for (size_t j = 0; j < n; ++j) {
            CHECK_C(data[j] != '/' && data[j] != '\\');
        }
    }
}

static void build_listdir(JState* s, char* out, size_t cap) {
    char p[2048];
    rng_tmp_path(out, cap, "rnv_listdir");
    rng_mkdir(out);
    rng_tmp_path2(p, sizeof(p), "rnv_listdir", "sub");
    rng_mkdir(p);
    rng_tmp_path2(p, sizeof(p), "rnv_listdir", "one.txt");
    CHECK_RESULT(j_fs_write_file(s, p, strlen(p), "1", 1), JR_OK);
    rng_tmp_path2(p, sizeof(p), "rnv_listdir", "two.txt");
    CHECK_RESULT(j_fs_write_file(s, p, strlen(p), "2", 1), JR_OK);
    rng_tmp_path2(p, sizeof(p), "rnv_listdir", g_utf8_name);
    CHECK_RESULT(j_fs_write_file(s, p, strlen(p), "u", 1), JR_OK);
}

/* RN-G-P-07: an empty directory lists to an empty Array (len 0). */
static void p07_empty_dir(JState* s) {
    char dir[2048];
    size_t before;
    JValue out;

    rng_tmp_path(dir, sizeof(dir), "rnv_emptydir");
    rng_mkdir(dir);

    before = j_gc_object_count(s);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_list_dir(s, dir, strlen(dir), &out), JR_OK);
    CHECK_C(out.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, out) == 0);
    CHECK_C(j_gc_object_count(s) == before + 1); /* exactly one new Array */
    printf("RN-G-P-07 empty dir: OK\n");
}

/* RN-G-P-08: exact member set (ASCII names + UTF-8 name, file/subdir mix),
 * zero-GC-side-effect two-phase protocol evidence via object counts and
 * paired construction roots. */
static void p08_member_set(JState* s) {
    char dir[2048];
    size_t before;
    size_t mark;
    size_t buflen;
    JValue out;

    build_listdir(s, dir, sizeof(dir));

    mark = j_root_mark(s);
    buflen = rng_used_buffers(s);
    before = j_gc_object_count(s);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_list_dir(s, dir, strlen(dir), &out), JR_OK);
    check_member_set(s, out);
    /* 1 Array + 4 Strings, nothing else. */
    CHECK_C(j_gc_object_count(s) == before + 5);
    /* Construction-time root bookkeeping restored in pairs (11.2). */
    CHECK_C(j_root_mark(s) == mark);
    CHECK_C(rng_used_buffers(s) == buflen);

    printf("RN-G-P-08 member set: OK\n");
}

/* RN-G-P-09 (Windows/NTFS only): two adjacent calls on an unchanged
 * directory return the identical sequence. */
static void p09_order_stable(JState* s) {
#if defined(_WIN32)
    char dir[2048];
    JValue a;
    JValue b;

    build_listdir(s, dir, sizeof(dir));
    a = j_value_null();
    b = j_value_null();
    CHECK_RESULT(j_fs_list_dir(s, dir, strlen(dir), &a), JR_OK);
    CHECK_RESULT(j_fs_list_dir(s, dir, strlen(dir), &b), JR_OK);
    CHECK_C(j_array_len(s, a) == j_array_len(s, b));
    for (size_t i = 0; i < j_array_len(s, a); ++i) {
        rng_check_jstring_eq(s, j_array_get(s, a, i), j_array_get(s, b, i));
    }
    printf("RN-G-P-09 NTFS order stability: OK\n");
#else
    (void)s;
    printf("RN-G-P-09 NTFS order stability: skipped (POSIX host, contract "
           "5.1 leaves entry order OS-defined)\n");
#endif
}

/* RN-G-P-10: missing target and regular-file target are JR_ERR_NOT_FOUND
 * (ENOTDIR semantics); BAD_ARG keys leave zero side effects. */
static void p10_not_found_and_bad_arg(JState* s) {
    char dir[2048];
    char file[2048];
    char missing[2048];
    static char bad_utf8[] = "\xFF" "x";
    size_t before;
    JValue out;

    build_listdir(s, dir, sizeof(dir));
    rng_tmp_path2(file, sizeof(file), "rnv_listdir", "one.txt");
    rng_tmp_path(missing, sizeof(missing), "rnv_no_such_listdir");

    before = j_gc_object_count(s);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_list_dir(s, missing, strlen(missing), &out),
                 JR_ERR_NOT_FOUND);
    rng_expect_untouched(out);
    CHECK_C(j_gc_object_count(s) == before);

    out = rng_sentinel();
    CHECK_RESULT(j_fs_list_dir(s, file, strlen(file), &out),
                 JR_ERR_NOT_FOUND);
    rng_expect_untouched(out);
    CHECK_C(j_gc_object_count(s) == before);

    /* BAD_ARG keys: empty, embedded NUL, invalid UTF-8, over the limit. */
    {
        char nul_key[3] = {'a', '\0', 'b'};
        char over_key[J_PLATFORM_MAX_TEXT_BYTES + 2];
        const char* keys[4];
        size_t lens[4];
        memset(over_key, 'd', sizeof(over_key));
        keys[0] = "";
        lens[0] = 0;
        keys[1] = nul_key;
        lens[1] = 3;
        keys[2] = bad_utf8;
        lens[2] = 2;
        keys[3] = over_key;
        lens[3] = J_PLATFORM_MAX_TEXT_BYTES + 1;
        for (size_t k = 0; k < 4; ++k) {
            out = rng_sentinel();
            CHECK_RESULT(j_fs_list_dir(s, keys[k], lens[k], &out),
                         JR_ERR_BAD_ARG);
            rng_expect_untouched(out);
            CHECK_C(j_gc_object_count(s) == before);
        }
    }

    printf("RN-G-P-10 list NOT_FOUND/BAD_ARG: OK\n");
}

/* RN-G-N-01 (POSIX-guard): an invalid-UTF-8 entry name fails the whole call
 * with JR_ERR_INVALID_UTF8, zero objects, *out untouched. On MSVC this case
 * is compiled out (contract 12: names are validated by the same frozen
 * validator; Windows names arrive from Find* as UTF-16 so a raw invalid
 * byte name cannot be constructed portably there). */
#if !defined(_WIN32)
static void n01_invalid_utf8_entry(JState* s) {
    char dir[2048];
    char bad[2048];
    int fd;
    int n;
    size_t before;
    JValue out;

    rng_tmp_path(dir, sizeof(dir), "rnv_badlistdir");
    rng_mkdir(dir);
    n = snprintf(bad, sizeof(bad), "%s/bad\xFF", dir);
    CHECK(n > 0 && (size_t)n < sizeof(bad));
    fd = open(bad, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0);
    (void)close(fd);

    before = j_gc_object_count(s);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_list_dir(s, dir, strlen(dir), &out),
                 JR_ERR_INVALID_UTF8);
    rng_expect_untouched(out);
    CHECK_C(j_gc_object_count(s) == before);
    printf("RN-G-N-01 invalid UTF-8 entry name: OK\n");
}
#endif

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

    p07_empty_dir(s);
    p08_member_set(s);
    p09_order_stable(s);
    p10_not_found_and_bad_arg(s);
#if !defined(_WIN32)
    n01_invalid_utf8_entry(s);
#endif

    j_rt_free(s);
    rng_tmp_root_cleanup();
    return rng_report("test_rng_dir");
}
