/* Independent RN-G verification: GC interaction of the platform APIs --
 * contract matrix RN-G-P-GC1..RN-G-P-GC4 (root rules, stress construction,
 * churn with alternating JStates, mixed stress incl. a native callback).
 *
 * Contract: docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md (frozen round 1). */
#include "rng_check.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static const char g_payload[] = "gc-payload-\xE4\xB8\x96\xE7\x95\x8C";
static const char g_utf8_name[] =
    "caf\xC3\xA9_\xE6\x97\xA5\xE6\x9C\xAC_\xF0\x9F\x98\x80.txt";
static const char* g_expect[4] = {"one.txt", "two.txt", "sub", g_utf8_name};
static char g_file[2048];  static size_t g_file_len;
static char g_listdir[2048]; static size_t g_listdir_len;
static char g_env_u8[64];
static const char* g_argv[2] = {"rv-gc", "gcflag"};

static void build_fixtures(JState* s) {
    char p[2048];
    int n;

    rng_tmp_path(g_file, sizeof(g_file), "gc_file.txt");
    g_file_len = strlen(g_file);
    CHECK_RESULT(j_fs_write_file(s, g_file, g_file_len, g_payload,
                                 sizeof(g_payload) - 1), JR_OK);

    rng_tmp_path(g_listdir, sizeof(g_listdir), "gc_listdir");
    g_listdir_len = strlen(g_listdir);
    rng_mkdir(g_listdir);
    rng_tmp_path2(p, sizeof(p), "gc_listdir", "sub");
    rng_mkdir(p);
    rng_tmp_path2(p, sizeof(p), "gc_listdir", "one.txt");
    CHECK_RESULT(j_fs_write_file(s, p, strlen(p), "1", 1), JR_OK);
    rng_tmp_path2(p, sizeof(p), "gc_listdir", "two.txt");
    CHECK_RESULT(j_fs_write_file(s, p, strlen(p), "2", 1), JR_OK);
    rng_tmp_path2(p, sizeof(p), "gc_listdir", g_utf8_name);
    CHECK_RESULT(j_fs_write_file(s, p, strlen(p), "u", 1), JR_OK);

    n = snprintf(g_env_u8, sizeof(g_env_u8), "JADEER_RNV_GC_U8_%lu",
                 rng_pid());
    CHECK(n > 0 && (size_t)n < sizeof(g_env_u8));
    rng_env_set(g_env_u8, g_payload);
}

/* RN-G-P-GC1: a read_string result is a GC-owned String. Rooted it survives
 * every stress collection with its content intact; unrooted it is swept
 * (the object list falls back). */
static void gc1_read_string_root(JState* s) {
    JValue out;
    size_t mark;

    j_gc_set_stress(s, true);

    /* Unrooted result: swept again by the next collection. */
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_file, g_file_len, &out), JR_OK);
    rng_check_jstring(s, out, g_payload, sizeof(g_payload) - 1);
    CHECK_C(j_gc_object_count(s) == 1);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    /* Rooted result: survives four further stress allocations. */
    mark = j_root_mark(s);
    out = rng_sentinel();
    CHECK_RESULT(j_fs_read_string(s, g_file, g_file_len, &out), JR_OK);
    j_root_push(s, &out);
    for (int i = 0; i < 4; ++i) {
        JValue tmp;
        CHECK_RESULT(j_fs_read_string(s, g_file, g_file_len, &tmp), JR_OK);
        rng_check_jstring(s, tmp, g_payload, sizeof(g_payload) - 1);
    }
    rng_check_jstring(s, out, g_payload, sizeof(g_payload) - 1);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    printf("RN-G-P-GC1 read_string root/stress: OK\n");
}

/* RN-G-P-GC2: list_dir runs entirely under stress; the rooted result stays
 * complete and correct; the construction-time roots are restored in pairs
 * (root stack depth and buffer-root registry return to their prior state);
 * unrooting lets the whole Array[String] be reclaimed. */
static void gc2_list_dir_stress(JState* s) {
    JValue arr;
    size_t mark;
    size_t buflen;

    j_gc_set_stress(s, true);
    mark = j_root_mark(s);
    buflen = rng_used_buffers(s);

    arr = rng_sentinel();
    CHECK_RESULT(j_fs_list_dir(s, g_listdir, g_listdir_len, &arr), JR_OK);
    CHECK_C(arr.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, arr) == 4);
    for (size_t i = 0; i < 4; ++i) {
        CHECK_C(rng_array_has_name(s, arr, g_expect[i]));
    }
    CHECK_C(j_gc_object_count(s) == 5); /* 1 Array + 4 Strings */
    /* No leaked construction roots after the call. */
    CHECK_C(j_root_mark(s) == mark);
    CHECK_C(rng_used_buffers(s) == buflen);

    j_root_push(s, &arr);
    for (int i = 0; i < 3; ++i) {
        JValue tmp;
        CHECK_RESULT(j_fs_list_dir(s, g_listdir, g_listdir_len, &tmp),
                     JR_OK);
        CHECK_C(tmp.tag == JV_ARRAY);
        CHECK_C(j_array_len(s, tmp) == 4);
        for (size_t k = 0; k < 4; ++k) {
            CHECK_C(rng_array_has_name(s, tmp, g_expect[k]));
        }
    }
    /* Rooted arr (5) plus the last unrooted tmp (5): each new tmp is only
     * reachable until the next allocation's stress collection sweeps the
     * previous one. */
    CHECK_C(j_gc_object_count(s) == 10);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    CHECK_C(j_root_mark(s) == mark);
    CHECK_C(rng_used_buffers(s) == buflen);

    printf("RN-G-P-GC2 list_dir stress/rooting: OK\n");
}

/* RN-G-P-GC3: churn of at least 5000 rounds -- write/read/list, sink
 * rebinding and restore, env and args queries, j_rt_free alternating two
 * JStates. Clean exit proves no crash/double-free; the white-box checks
 * prove no dangling roots before each free. */
static void gc3_churn(void) {
    JState* states[2];
    RngSink sink;
    size_t sink_rounds = 0;

    states[0] = j_rt_new();
    states[1] = j_rt_new();
    CHECK(states[0] != NULL && states[1] != NULL);
    j_gc_set_stress(states[0], true);
    j_gc_set_stress(states[1], true);

    for (int i = 0; i < 5000; ++i) {
        JState* s = states[i & 1];
        JValue str;
        JValue arr;
        JValue ev;
        JValue av;

        CHECK_RESULT(j_fs_write_file(s, g_file, g_file_len, g_payload,
                                     sizeof(g_payload) - 1), JR_OK);
        CHECK_RESULT(j_fs_read_string(s, g_file, g_file_len, &str), JR_OK);
        rng_check_jstring(s, str, g_payload, sizeof(g_payload) - 1);
        CHECK_RESULT(j_fs_list_dir(s, g_listdir, g_listdir_len, &arr),
                     JR_OK);
        CHECK_C(j_array_len(s, arr) == 4);
        CHECK_C(rng_array_has_name(s, arr, "one.txt"));
        CHECK_C(rng_array_has_name(s, arr, g_utf8_name));

        rng_sink_init(&sink);
        j_io_set_stdout_sink(s, rng_capture_sink, &sink);
        CHECK_RESULT(j_io_write_stdout(s, g_payload,
                                       sizeof(g_payload) - 1), JR_OK);
        CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
        CHECK_C(sink.calls == 1);
        CHECK_C(sink.len == sizeof(g_payload) - 1);
        j_io_set_stdout_sink(s, NULL, NULL);
        CHECK_C(s->platform.stdout_fn == NULL);
        CHECK_C(s->platform.stdout_ctx == NULL);
        sink_rounds++;

        CHECK_RESULT(j_process_env(s, g_env_u8, strlen(g_env_u8), &ev),
                     JR_OK);
        rng_check_jstring(s, ev, g_payload, sizeof(g_payload) - 1);
        av = j_process_args(s);
        CHECK_C(av.tag == JV_ARRAY);
        CHECK_C(j_array_len(s, av) == 2);
        rng_check_jstring(s, j_array_get(s, av, 0), "rv-gc", 5);

        /* No dangling roots before the state is destroyed. */
        CHECK_C(s->roots.len == 0);
        CHECK_C(rng_used_buffers(s) == 0);
        j_rt_free(s);
        states[i & 1] = j_rt_new();
        CHECK(states[i & 1] != NULL);
        j_gc_set_stress(states[i & 1], true);
    }
    CHECK_C(sink_rounds == 5000);

    j_rt_free(states[0]);
    j_rt_free(states[1]);
    printf("RN-G-P-GC3 churn 5000 rounds: OK\n");
}

/* Native callback used by GC4: writes via the io family and reads a file
 * while a collection may trigger on every allocation (same rules as the
 * rest of the API). */
static char g_cb_path[2048];
static size_t g_cb_path_len;

static JResult gc_native_callback(JState* s, const JValue* args,
                                  size_t argc, JValue* out) {
    JResult r;
    (void)args;
    (void)argc;
    r = j_io_write_stdout(s, "cb:", 3);
    if (r != JR_OK) {
        return r;
    }
    return j_fs_read_string(s, g_cb_path, g_cb_path_len, out);
}

/* RN-G-P-GC4: mixed stress over the whole surface -- env/args/clock/file/
 * dir/sink interleaved with root survival checks and a native callback
 * calling j_io_write_* and j_fs_read_string from inside the VM layer. */
static void gc4_mixed_stress(JState* s) {
    RngSink sink_a;
    RngSink sink_b;
    size_t mark;
    size_t buflen;
    JValue name;
    JValue fn;
    JValue cb_out;
    JValue file_str;
    JValue list;
    JValue envv;
    JValue args;
    JValue cb_again;

    j_gc_set_stress(s, true);
    memcpy(g_cb_path, g_file, g_file_len + 1);
    g_cb_path_len = g_file_len;

    rng_sink_init(&sink_a);
    rng_sink_init(&sink_b);
    j_io_set_stdout_sink(s, rng_capture_sink, &sink_a);
    mark = j_root_mark(s);
    buflen = rng_used_buffers(s);

    CHECK_RESULT(j_string_new(s, "cb", 2, &name), JR_OK);
    fn = j_function_new(s, name, 0, false, gc_native_callback);
    CHECK_C(fn.tag == JV_FUNCTION);
    j_root_push(s, &fn);

    /* The callback allocates under stress: io write + file read. */
    cb_out = j_value_null();
    CHECK_RESULT(j_function_call(s, fn, NULL, 0, &cb_out), JR_OK);
    CHECK_C(cb_out.tag == JV_STRING);
    rng_check_jstring(s, cb_out, g_payload, sizeof(g_payload) - 1);
    CHECK_C(sink_a.calls == 1 && sink_a.len == 3);
    j_root_push(s, &cb_out);

    CHECK_RESULT(j_fs_read_string(s, g_file, g_file_len, &file_str), JR_OK);
    j_root_push(s, &file_str);
    CHECK_RESULT(j_fs_list_dir(s, g_listdir, g_listdir_len, &list), JR_OK);
    j_root_push(s, &list);
    CHECK_RESULT(j_process_env(s, g_env_u8, strlen(g_env_u8), &envv),
                 JR_OK);
    j_root_push(s, &envv);
    args = j_process_args(s);
    CHECK_C(args.tag == JV_ARRAY);
    j_root_push(s, &args);

    for (int i = 0; i < 8; ++i) {
        uint64_t t = j_time_monotonic_ms();
        (void)t;
        cb_again = j_value_null();
        CHECK_RESULT(j_function_call(s, fn, NULL, 0, &cb_again), JR_OK);
        rng_check_jstring(s, cb_again, g_payload, sizeof(g_payload) - 1);
        {
            JValue tmp;
            CHECK_RESULT(j_fs_read_string(s, g_file, g_file_len, &tmp),
                         JR_OK);
            rng_check_jstring(s, tmp, g_payload, sizeof(g_payload) - 1);
        }
        CHECK_RESULT(j_fs_write_file(s, g_file, g_file_len, g_payload,
                                     sizeof(g_payload) - 1), JR_OK);
    }
    CHECK_C(sink_a.calls == 9); /* 1 + 8 callback writes */
    CHECK_C(j_array_len(s, list) == 4);
    CHECK_C(rng_array_has_name(s, list, "two.txt"));
    rng_check_jstring(s, envv, g_payload, sizeof(g_payload) - 1);
    CHECK_C(j_array_len(s, args) == 2);

    /* Sink rebinding is immediate, flushes are no-ops, restore works. */
    j_io_set_stdout_sink(s, rng_capture_sink, &sink_b);
    cb_again = j_value_null();
    CHECK_RESULT(j_function_call(s, fn, NULL, 0, &cb_again), JR_OK);
    CHECK_C(cb_again.tag == JV_STRING);
    CHECK_C(sink_b.calls == 1 && sink_b.len == 3);
    CHECK_C(sink_a.calls == 9);
    CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
    CHECK_C(sink_b.calls == 1);
    j_io_set_stdout_sink(s, NULL, NULL);
    CHECK_C(s->platform.stdout_fn == NULL);
    CHECK_C(s->platform.stdout_ctx == NULL);

    /* Rooted handles kept their exact contents across the whole storm. */
    rng_check_jstring(s, cb_out, g_payload, sizeof(g_payload) - 1);
    rng_check_jstring(s, file_str, g_payload, sizeof(g_payload) - 1);
    CHECK_C(j_array_len(s, list) == 4);
    CHECK_C(j_array_len(s, args) == 2);

    j_root_restore(s, mark);
    CHECK_C(j_root_mark(s) == mark);
    CHECK_C(rng_used_buffers(s) == buflen);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    printf("RN-G-P-GC4 mixed stress + native callback: OK\n");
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
    build_fixtures(s);
    CHECK_RESULT(j_process_set_args(2, g_argv), JR_OK);

    gc1_read_string_root(s);
    gc2_list_dir_stress(s);
    gc3_churn();
    gc4_mixed_stress(s);

    rng_env_unset(g_env_u8);
    j_rt_free(s);
    rng_tmp_root_cleanup();
    return rng_report("test_rng_gc");
}
