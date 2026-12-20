/* Independent RN-G verification: error mapping, zero side effects, the VM
 * last-error boundary and platform guards -- contract matrix
 * RN-G-N-05..RN-G-N-09, plus the full section-10.1 abort boundary
 * (child processes).
 *
 * Contract: docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md (frozen round 1). */
#include "rng_check.h"

/* ---- Sandbox fixtures (built once in main, per 13) ---- */

static char g_ok_file[2048];    static size_t g_ok_len;
static char g_dir[2048];        static size_t g_dir_len;
static char g_missing[2048];    static size_t g_missing_len;
static char g_no_parent[2048];  static size_t g_no_parent_len;
static char g_ro_file[2048];    static size_t g_ro_len;
static char g_big_file[2048];   static size_t g_big_len;
static char g_bad_file[2048];   static size_t g_bad_len;
#if !defined(_WIN32)
static char g_locked_child[2048];
#endif
static char g_env_u8[64];
static char g_env_bad[64];
/* argv registry fixture for this process (set once in main). */
static const char* g_argv[2] = {"rvprog", "rflag"};

static void init_env_names(void) {
    int n;
    n = snprintf(g_env_u8, sizeof(g_env_u8), "JADEER_RNV_ERR_U8_%lu",
                 rng_pid());
    CHECK(n > 0 && (size_t)n < sizeof(g_env_u8));
    n = snprintf(g_env_bad, sizeof(g_env_bad), "JADEER_RNV_ERR_BAD_%lu",
                 rng_pid());
    CHECK(n > 0 && (size_t)n < sizeof(g_env_bad));
}

static void build_fixtures(JState* s) {
    char* big;
    static const char bad_content[] = "\xFF\xFE" "a";

    rng_tmp_path(g_ok_file, sizeof(g_ok_file), "err_ok.txt");
    g_ok_len = strlen(g_ok_file);
    CHECK_RESULT(j_fs_write_file(s, g_ok_file, g_ok_len, "ok", 2), JR_OK);

    rng_tmp_path(g_dir, sizeof(g_dir), "err_dir");
    rng_mkdir(g_dir);
    g_dir_len = strlen(g_dir);

    rng_tmp_path(g_missing, sizeof(g_missing), "err_missing_xyz");
    g_missing_len = strlen(g_missing);

    rng_tmp_path2(g_no_parent, sizeof(g_no_parent), "err_no_such_dir",
                  "child.txt");
    g_no_parent_len = strlen(g_no_parent);

    rng_tmp_path(g_ro_file, sizeof(g_ro_file), "err_ro.txt");
    g_ro_len = strlen(g_ro_file);
    CHECK_RESULT(j_fs_write_file(s, g_ro_file, g_ro_len, "ro", 2), JR_OK);

    rng_tmp_path(g_big_file, sizeof(g_big_file), "err_big.bin");
    g_big_len = strlen(g_big_file);
    big = (char*)malloc(J_FS_MAX_FILE_BYTES + 1);
    CHECK(big != NULL);
    memset(big, 'a', J_FS_MAX_FILE_BYTES + 1);
    CHECK_RESULT(j_fs_write_file(s, g_big_file, g_big_len, big,
                                 J_FS_MAX_FILE_BYTES + 1), JR_OK);
    free(big);

    rng_tmp_path(g_bad_file, sizeof(g_bad_file), "err_bad.bin");
    g_bad_len = strlen(g_bad_file);
    CHECK_RESULT(j_fs_write_file(s, g_bad_file, g_bad_len, bad_content,
                                 sizeof(bad_content) - 1), JR_OK);

#if !defined(_WIN32)
    rng_tmp_path2(g_locked_child, sizeof(g_locked_child), "err_locked",
                  "child.txt");
#endif
}

/* ---- RN-G-N-05: the BAD_ARG table ---- */

static void n05_bad_arg_matrix(JState* s) {
    char nul_key[3];
    static char bad_utf8_key[] = "\xFF" "a";
    char* over_key;
    const char* keys[4];
    size_t lens[4];
    size_t base;
    char* prefix;
    char* nul_probe;
    size_t prefix_len;

    nul_key[0] = 'a';
    nul_key[1] = '\0';
    nul_key[2] = 'b';
    over_key = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 2);
    CHECK(over_key != NULL);
    memset(over_key, 'p', J_PLATFORM_MAX_TEXT_BYTES + 2);
    keys[0] = "";
    lens[0] = 0;
    keys[1] = nul_key;
    lens[1] = 3;
    keys[2] = bad_utf8_key;
    lens[2] = 2;
    keys[3] = over_key;
    lens[3] = J_PLATFORM_MAX_TEXT_BYTES + 1;

    /* Four key classes x five fs functions: all JR_ERR_BAD_ARG, sentinel
     * untouched, zero objects. */
    for (size_t k = 0; k < 4; ++k) {
        const char* key = keys[k];
        size_t klen = lens[k];
        size_t before = j_gc_object_count(s);
        JValue out;
        bool flag;

        out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, key, klen, &out), JR_ERR_BAD_ARG);
        rng_expect_untouched(out);
        CHECK_RESULT(j_fs_write_file(s, key, klen, "x", 1), JR_ERR_BAD_ARG);
        flag = true;
        CHECK_RESULT(j_fs_exists(s, key, klen, &flag), JR_ERR_BAD_ARG);
        CHECK_C(flag);
        flag = true;
        CHECK_RESULT(j_fs_is_dir(s, key, klen, &flag), JR_ERR_BAD_ARG);
        CHECK_C(flag);
        out = rng_sentinel();
        CHECK_RESULT(j_fs_list_dir(s, key, klen, &out), JR_ERR_BAD_ARG);
        rng_expect_untouched(out);
        CHECK_C(j_gc_object_count(s) == before);
    }
    /* Explicit dispatch note: an invalid-UTF-8 PATH is BAD_ARG, never
     * INVALID_UTF8 (which is reserved for content / OS-produced text). */
    {
        JValue out = rng_sentinel();
        JResult r = j_fs_read_string(s, bad_utf8_key, 2, &out);
        CHECK_C(r == JR_ERR_BAD_ARG);
        CHECK_C(r != JR_ERR_INVALID_UTF8);
    }

    /* Embedded NUL is never truncated at the NUL: "a\0b" must not be
     * handled as the existing valid prefix ".../a". */
    prefix = (char*)malloc(2048);
    CHECK(prefix != NULL);
    rng_tmp_path(prefix, 2048, "nul_prefix_a");
    prefix_len = strlen(prefix);
    CHECK_RESULT(j_fs_write_file(s, prefix, prefix_len, "keep", 4), JR_OK);
    base = strlen(g_tmpdir);
    CHECK(base + 5 < 2048);
    nul_probe = (char*)malloc(2048);
    CHECK(nul_probe != NULL);
#if defined(_WIN32)
    CHECK(snprintf(nul_probe, 2048, "%s\\", g_tmpdir) > 0);
#else
    CHECK(snprintf(nul_probe, 2048, "%s/", g_tmpdir) > 0);
#endif
    nul_probe[base + 1] = 'a';
    nul_probe[base + 2] = '\0';
    nul_probe[base + 3] = 'b';
    nul_probe[base + 4] = '\0';
    {
        size_t nul_len = base + 4; /* bytes INCLUDING the part after NUL */
        size_t before = j_gc_object_count(s);
        JValue out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, nul_probe, nul_len, &out),
                     JR_ERR_BAD_ARG); /* NOT JR_OK with "keep" content */
        rng_expect_untouched(out);
        CHECK_RESULT(j_fs_write_file(s, nul_probe, nul_len, "evil", 4),
                     JR_ERR_BAD_ARG);
        CHECK_C(j_gc_object_count(s) == before);
    }
    /* The prefix file is intact and no sibling got the write. */
    {
        JValue out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, prefix, prefix_len, &out), JR_OK);
        rng_check_jstring(s, out, "keep", 4);
    }
    free(nul_probe);
    free(prefix);

    /* Env names: the four path classes plus the '=' rule (inside and
     * leading), all BAD_ARG with *out untouched. */
    {
        static char bad_utf8_name[] = "\xFF" "E";
        char eq_name[3];
        char lead_eq[2];
        char* over_name;
        const char* names[6];
        size_t namelens[6];
        eq_name[0] = 'A';
        eq_name[1] = '=';
        eq_name[2] = 'B';
        lead_eq[0] = '=';
        lead_eq[1] = 'A';
        over_name = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 2);
        CHECK(over_name != NULL);
        memset(over_name, 'E', J_PLATFORM_MAX_TEXT_BYTES + 2);
        names[0] = "";
        namelens[0] = 0;
        names[1] = nul_key;
        namelens[1] = 3;
        names[2] = bad_utf8_name;
        namelens[2] = 2;
        names[3] = over_name;
        namelens[3] = J_PLATFORM_MAX_TEXT_BYTES + 1;
        names[4] = eq_name;
        namelens[4] = 3;
        names[5] = lead_eq;
        namelens[5] = 2;
        for (size_t k = 0; k < 6; ++k) {
            size_t before = j_gc_object_count(s);
            JValue out = rng_sentinel();
            CHECK_RESULT(j_process_env(s, names[k], namelens[k], &out),
                         JR_ERR_BAD_ARG);
            rng_expect_untouched(out);
            CHECK_C(j_gc_object_count(s) == before);
        }
        free(over_name);
    }

    free(over_key);
    printf("RN-G-N-05 BAD_ARG table: OK\n");
}

/* ---- RN-G-N-06: the authoritative mapping table, cell by cell ---- */

static void n06_error_mapping(JState* s) {
    size_t before;
    JValue out;
    bool flag;

    /* NOT_FOUND cells. */
    before = j_gc_object_count(s);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_missing, g_missing_len, &out),
                 JR_ERR_NOT_FOUND);
    rng_expect_untouched(out);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_list_dir(s, g_missing, g_missing_len, &out),
                 JR_ERR_NOT_FOUND);
    rng_expect_untouched(out);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_list_dir(s, g_ok_file, g_ok_len, &out),
                 JR_ERR_NOT_FOUND); /* regular-file target */
    rng_expect_untouched(out);
    CHECK_RESULT(j_fs_write_file(s, g_no_parent, g_no_parent_len, "x", 1),
                 JR_ERR_NOT_FOUND); /* missing parent */
    CHECK_C(j_gc_object_count(s) == before);

    /* IO cells. */
    before = j_gc_object_count(s);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_dir, g_dir_len, &out), JR_ERR_IO);
    rng_expect_untouched(out);
    CHECK_RESULT(j_fs_write_file(s, g_dir, g_dir_len, "x", 1), JR_ERR_IO);
    CHECK_C(j_gc_object_count(s) == before);

    /* Permission-class IO: write to an existing read-only file.
     * (The list-enumeration-failure IO cell is not deterministically
     * constructible; contract 12 allows the read-dir IO cell as the
     * substitute, covered above.) */
#if defined(_WIN32)
    {
        wchar_t* w = rng_utf8_to_wide(g_ro_file);
        CHECK(SetFileAttributesW(w, FILE_ATTRIBUTE_READONLY) != 0);
        before = j_gc_object_count(s);
        CHECK_RESULT(j_fs_write_file(s, g_ro_file, g_ro_len, "x", 1),
                     JR_ERR_IO);
        CHECK_C(j_gc_object_count(s) == before);
        CHECK(SetFileAttributesW(w, FILE_ATTRIBUTE_NORMAL) != 0);
        free(w);
    }
#else
    if (geteuid() != 0) {
        CHECK(chmod(g_ro_file, 0444) == 0);
        before = j_gc_object_count(s);
        CHECK_RESULT(j_fs_write_file(s, g_ro_file, g_ro_len, "x", 1),
                     JR_ERR_IO);
        CHECK_C(j_gc_object_count(s) == before);
        CHECK(chmod(g_ro_file, 0644) == 0);
    }
#endif

#if !defined(_WIN32)
    /* EACCES must NOT be folded into "missing" for metadata queries
     * (contract 4.4 POSIX-guard subcase). */
    if (geteuid() != 0) {
        char locked[2048];
        size_t before2;
        rng_tmp_path(locked, sizeof(locked), "err_locked");
        rng_mkdir(locked);
        CHECK(chmod(locked, 0000) == 0);
        before2 = j_gc_object_count(s);
        flag = false;
        CHECK_RESULT(j_fs_exists(s, g_locked_child,
                                 strlen(g_locked_child), &flag), JR_ERR_IO);
        CHECK_C(flag == false);
        flag = false;
        CHECK_RESULT(j_fs_is_dir(s, g_locked_child,
                                 strlen(g_locked_child), &flag), JR_ERR_IO);
        CHECK_C(flag == false);
        CHECK_C(j_gc_object_count(s) == before2);
        CHECK(chmod(locked, 0700) == 0);
    }
#endif

    /* RANGE cell: one byte over the 16 MiB cap. */
    before = j_gc_object_count(s);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_big_file, g_big_len, &out),
                 JR_ERR_RANGE);
    rng_expect_untouched(out);
    CHECK_C(j_gc_object_count(s) == before);

    /* INVALID_UTF8 cell: file content. */
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_bad_file, g_bad_len, &out),
                 JR_ERR_INVALID_UTF8);
    rng_expect_untouched(out);
    CHECK_C(j_gc_object_count(s) == before);

    /* The explicit query-vs-error contrast: a missing entity for
     * exists/is_dir is JR_OK + false, never NOT_FOUND. */
    flag = true;
    CHECK_RESULT(j_fs_exists(s, g_missing, g_missing_len, &flag), JR_OK);
    CHECK_C(flag == false);
    flag = true;
    CHECK_RESULT(j_fs_is_dir(s, g_missing, g_missing_len, &flag), JR_OK);
    CHECK_C(flag == false);

    printf("RN-G-N-06 error mapping table: OK\n");
}

/* ---- RN-G-N-07: zero side effects across every recoverable failure ---- */

static void n07_zero_side_effects(JState* s) {
    RngSink sink;
    size_t mark;
    size_t buflen;
    size_t base;
    JValue args_before;
    JValue args_after;
    static char bad_utf8_key[] = "\xFF" "k";

    rng_sink_init(&sink);
    j_io_set_stdout_sink(s, rng_capture_sink, &sink);
    mark = j_root_mark(s);
    buflen = rng_used_buffers(s);
    args_before = j_process_args(s);
    CHECK_C(args_before.tag == JV_ARRAY);
    j_root_push(s, &args_before);
    base = j_gc_object_count(s);

    /* The recoverable-failure battery: each cell re-checks sentinel +
     * object count. (Individual allocations by j_process_args below are
     * accounted for at the end.) */
    {
        JValue out;
        bool flag;

        out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, "", 0, &out), JR_ERR_BAD_ARG);
        rng_expect_untouched(out);
        CHECK_C(j_gc_object_count(s) == base);
        out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, bad_utf8_key, 2, &out),
                     JR_ERR_BAD_ARG);
        rng_expect_untouched(out);
        CHECK_C(j_gc_object_count(s) == base);
        out = rng_sentinel();
        CHECK_RESULT(j_fs_list_dir(s, "", 0, &out), JR_ERR_BAD_ARG);
        rng_expect_untouched(out);
        CHECK_C(j_gc_object_count(s) == base);
        flag = true;
        CHECK_RESULT(j_fs_exists(s, "", 0, &flag), JR_ERR_BAD_ARG);
        CHECK_C(flag);

        out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, g_missing, g_missing_len, &out),
                     JR_ERR_NOT_FOUND);
        rng_expect_untouched(out);
        CHECK_C(j_gc_object_count(s) == base);
        out = rng_sentinel();
        CHECK_RESULT(j_fs_list_dir(s, g_ok_file, g_ok_len, &out),
                     JR_ERR_NOT_FOUND);
        rng_expect_untouched(out);
        CHECK_RESULT(j_fs_write_file(s, g_no_parent, g_no_parent_len,
                                     "x", 1),
                     JR_ERR_NOT_FOUND);
        CHECK_C(j_gc_object_count(s) == base);

        out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, g_dir, g_dir_len, &out), JR_ERR_IO);
        rng_expect_untouched(out);
        CHECK_RESULT(j_fs_write_file(s, g_dir, g_dir_len, "x", 1),
                     JR_ERR_IO);
        CHECK_C(j_gc_object_count(s) == base);

        out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, g_big_file, g_big_len, &out),
                     JR_ERR_RANGE);
        rng_expect_untouched(out);
        CHECK_C(j_gc_object_count(s) == base);

        out = rng_sentinel();
        CHECK_RESULT(j_fs_read_string(s, g_bad_file, g_bad_len, &out),
                     JR_ERR_INVALID_UTF8);
        rng_expect_untouched(out);
        CHECK_C(j_gc_object_count(s) == base);

        {
            JValue ev = rng_sentinel();
            CHECK_RESULT(j_process_env(s, "", 0, &ev), JR_ERR_BAD_ARG);
            rng_expect_untouched(ev);
            CHECK_C(j_gc_object_count(s) == base);
        }
    }

    /* Sink-return propagation is side-effect free as well. */
    sink.fail_code = (int)JR_ERR_IO;
    CHECK_RESULT(j_io_write_stdout(s, "z", 1), JR_ERR_IO);
    sink.fail_code = 0;
    CHECK_C(j_gc_object_count(s) == base);

    /* Registry state is unchanged by every failure above. */
    CHECK_C(s->platform.stdout_fn == rng_capture_sink);
    CHECK_C(s->platform.stdout_ctx == &sink);
    args_after = j_process_args(s);
    CHECK_C(args_after.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, args_after) == j_array_len(s, args_before));
    for (size_t i = 0; i < j_array_len(s, args_before); ++i) {
        rng_check_jstring_eq(s, j_array_get(s, args_before, i),
                             j_array_get(s, args_after, i));
    }
    /* Net allocation since `base` (taken after args_before): exactly the
     * args_after result array with its 2 string items. */
    CHECK_C(j_gc_object_count(s) == base + 3);

    /* Pop our own args_before root, then verify the platform layer left no
     * construction roots behind. */
    j_root_restore(s, mark);
    CHECK_C(j_root_mark(s) == mark);
    CHECK_C(rng_used_buffers(s) == buflen);

    j_io_set_stdout_sink(s, NULL, NULL);
    printf("RN-G-N-07 zero side effects: OK\n");
}

/* ---- RN-G-N-08: platform calls never touch j_vm_last_error ---- */

static void n08_vm_last_error(JState* s) {
    static const char fn_name[] = "rnv_spin";
    uint32_t code[1];
    JValue name;
    JValue fn;
    JValue dummy;
    JVmErrorInfo e1;
    JVmErrorInfo e2;
    size_t mark;
    JValue out;

    CHECK_RESULT(j_string_new(s, fn_name, sizeof(fn_name) - 1, &name),
                 JR_OK);
    code[0] = j_vm_encode_op(JO_JUMP, 0); /* infinite loop -> step limit */
    CHECK_RESULT(j_vm_function_new(s, name, 0, 0, NULL, 0, code, 1, &fn),
                 JR_OK);
    mark = j_root_mark(s);
    j_root_push(s, &fn);
    j_vm_set_limits(s, 8, 0, 0);
    CHECK_RESULT(j_vm_run(s, fn, NULL, 0, &dummy), JR_ERR_STEP_LIMIT);
    j_vm_last_error(s, &e1);
    CHECK_C(e1.code == JR_ERR_STEP_LIMIT);
    CHECK_C(e1.fn.tag == JV_BYTECODE_FN);
    CHECK_C(e1.fn.as.ptr == fn.as.ptr);

    /* Successes from every family. */
    CHECK_RESULT(j_fs_write_file(s, g_ok_file, g_ok_len, "ok", 2), JR_OK);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_ok_file, g_ok_len, &out), JR_OK);
    {
        JValue arr;
        CHECK_RESULT(j_fs_list_dir(s, g_dir, g_dir_len, &arr), JR_OK);
        CHECK_C(arr.tag == JV_ARRAY);
    }
    {
        bool flag = true;
        CHECK_RESULT(j_fs_exists(s, g_ok_file, g_ok_len, &flag), JR_OK);
        CHECK_C(flag);
        CHECK_RESULT(j_fs_is_dir(s, g_ok_file, g_ok_len, &flag), JR_OK);
        CHECK_C(!flag);
        flag = false;
        CHECK_RESULT(j_fs_exists(s, g_missing, g_missing_len, &flag),
                     JR_OK);
        CHECK_C(!flag);
    }
    {
        JValue ev;
        CHECK_RESULT(j_process_env(s, g_env_u8, strlen(g_env_u8), &ev),
                     JR_OK);
        CHECK_C(ev.tag == JV_STRING);
        j_root_push(s, &ev);
    }
    {
        JValue av = j_process_args(s);
        CHECK_C(av.tag == JV_ARRAY && j_array_len(s, av) == 2);
        j_root_push(s, &av);
    }
    CHECK_RESULT(j_io_write_stdout(s, "n08", 3), JR_OK);
    CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, "n08", 3), JR_OK);
    CHECK_RESULT(j_io_flush_stderr(s), JR_OK);
    (void)j_time_monotonic_ms();
    (void)j_time_unix_ms();

    /* One recoverable failure per error class. */
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, "", 0, &out), JR_ERR_BAD_ARG);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_missing, g_missing_len, &out),
                 JR_ERR_NOT_FOUND);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_dir, g_dir_len, &out), JR_ERR_IO);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_big_file, g_big_len, &out),
                 JR_ERR_RANGE);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_bad_file, g_bad_len, &out),
                 JR_ERR_INVALID_UTF8);

    /* The VM diagnostics are bit-identical to the pre-platform snapshot. */
    j_vm_last_error(s, &e2);
    CHECK_C(e2.code == e1.code);
    CHECK_C(e2.fn.tag == e1.fn.tag);
    CHECK_C(e2.fn.as.ptr == e1.fn.as.ptr);
    CHECK_C(e2.ip == e1.ip);
    CHECK_C(e2.line == e1.line);

    j_root_restore(s, mark);
    printf("RN-G-N-08 vm_last_error boundary: OK\n");
}

/* ---- RN-G-N-09 runtime half (compile-time half lives in rng_check.h) ---- */

static void n09_platform_guards(JState* s) {
    (void)s; /* N-09 needs no live state; guards are global/compile-time */
    CHECK_C(jpl_platform() == JPL_PLATFORM_FAMILY);
#if defined(_WIN32)
    CHECK_C(JPL_PLATFORM_FAMILY == JPL_PLATFORM_WINDOWS);
#else
    CHECK_C(JPL_PLATFORM_FAMILY == JPL_PLATFORM_POSIX);
#endif
    CHECK_C(J_PLATFORM_MAX_TEXT_BYTES == 4096);
    CHECK_C(J_FS_MAX_FILE_BYTES == ((size_t)1 << 24));
    /* A fresh JState starts with the all-default sink registry. */
    {
        JState* fresh = j_rt_new();
        CHECK(fresh != NULL);
        CHECK_C(fresh->platform.stdout_fn == NULL);
        CHECK_C(fresh->platform.stdout_ctx == NULL);
        CHECK_C(fresh->platform.stderr_fn == NULL);
        CHECK_C(fresh->platform.stderr_ctx == NULL);
        j_rt_free(fresh);
    }
    printf("RN-G-N-09 platform guards: OK\n");
}

/* ---- 10.1 abort boundary (child modes) ---- */

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    JValue out;
    bool flag;
    CHECK(s != NULL);
    if (strcmp(mode, "read-out-null") == 0) {
        (void)j_fs_read_string(s, "p", 1, NULL);
    } else if (strcmp(mode, "exists-out-null") == 0) {
        (void)j_fs_exists(s, "p", 1, NULL);
    } else if (strcmp(mode, "isdir-out-null") == 0) {
        (void)j_fs_is_dir(s, "p", 1, NULL);
    } else if (strcmp(mode, "list-out-null") == 0) {
        (void)j_fs_list_dir(s, "p", 1, NULL);
    } else if (strcmp(mode, "env-out-null") == 0) {
        (void)j_process_env(s, "p", 1, NULL);
    } else if (strcmp(mode, "read-null-state") == 0) {
        out = j_value_null();
        (void)j_fs_read_string(NULL, "p", 1, &out);
    } else if (strcmp(mode, "write-null-state") == 0) {
        (void)j_fs_write_file(NULL, "p", 1, "x", 1);
    } else if (strcmp(mode, "exists-null-state") == 0) {
        flag = true;
        (void)j_fs_exists(NULL, "p", 1, &flag);
    } else if (strcmp(mode, "isdir-null-state") == 0) {
        flag = true;
        (void)j_fs_is_dir(NULL, "p", 1, &flag);
    } else if (strcmp(mode, "list-null-state") == 0) {
        out = j_value_null();
        (void)j_fs_list_dir(NULL, "p", 1, &out);
    } else if (strcmp(mode, "env-null-state") == 0) {
        out = j_value_null();
        (void)j_process_env(NULL, "p", 1, &out);
    } else if (strcmp(mode, "args-null-state") == 0) {
        (void)j_process_args(NULL);
    } else if (strcmp(mode, "io-write-null-state") == 0) {
        (void)j_io_write_stdout(NULL, "x", 1);
    } else if (strcmp(mode, "io-write-stderr-null-state") == 0) {
        (void)j_io_write_stderr(NULL, "x", 1);
    } else if (strcmp(mode, "io-flush-null-state") == 0) {
        (void)j_io_flush_stdout(NULL);
    } else if (strcmp(mode, "io-flush-stderr-null-state") == 0) {
        (void)j_io_flush_stderr(NULL);
    } else if (strcmp(mode, "sink-null-state") == 0) {
        j_io_set_stdout_sink(NULL, NULL, NULL);
    } else if (strcmp(mode, "sink-stderr-null-state") == 0) {
        j_io_set_stderr_sink(NULL, NULL, NULL);
    }
    j_rt_free(s);
    exit(0);
}

int main(int argc, char** argv) {
    JState* s = NULL;
    static const char* const modes[] = {
        "read-out-null",   "exists-out-null", "isdir-out-null",
        "list-out-null",   "env-out-null",    "read-null-state",
        "write-null-state", "exists-null-state", "isdir-null-state",
        "list-null-state", "env-null-state",  "args-null-state",
        "io-write-null-state", "io-write-stderr-null-state",
        "io-flush-null-state", "io-flush-stderr-null-state",
        "sink-null-state", "sink-stderr-null-state"};

#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1) {
        abort_child_mode(argv[1]);
        return 0;
    }

    rng_tmp_root_create();
    init_env_names();
    rng_env_set(g_env_u8, "rv-value");

    s = j_rt_new();
    CHECK(s != NULL);
    build_fixtures(s);
    CHECK_RESULT(j_process_set_args(2, g_argv), JR_OK);

    n05_bad_arg_matrix(s);
    n06_error_mapping(s);
    n07_zero_side_effects(s);
    n08_vm_last_error(s);
    n09_platform_guards(s);

    rng_expect_aborts(argv[0], modes, sizeof(modes) / sizeof(modes[0]),
                      "RN-G error");

    rng_env_unset(g_env_u8);
    rng_env_unset(g_env_bad);
    j_rt_free(s);
    rng_tmp_root_cleanup();
    return rng_report("test_rng_error");
}
