/* VM v3 Phase 0: VM / GC profiling counters and report channel.
 *
 * Contract: docs/JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md section 13
 * and docs/JADEER_VM_V3_PHASE0_PROFILING_BASELINE_2026-12-26.md.
 *
 * Covers, deterministically over hand-built bytecode:
 *   - instruction count, call census, bound-method materialization,
 *     vm_bind_bytecode_frame malloc count, frame push/pop classification,
 *     method lookup / probe / miss counters;
 *   - GC appended counters: freed/reuse, mark/sweep us, pause buckets,
 *     per-kind allocation and survivor counts;
 *   - the report is off by default and is switched on by JADEER_VM_PROFILE
 *     (1/true/on/yes only) or j_vm_profile_set_enabled, with stdout and exit
 *     status unchanged. */
#include "closure_test_helpers.h"

#if defined(_WIN32)
#include <io.h>
#endif

static JValue g_keep[256];
static size_t g_keep_n = 0;

static JValue keep(JState* s, JValue v) {
    CHECK(g_keep_n < sizeof(g_keep) / sizeof(g_keep[0]));
    g_keep[g_keep_n] = v;
    j_root_push(s, &g_keep[g_keep_n]);
    g_keep_n++;
    return v;
}

static void set_env(const char* name, const char* value) {
#if defined(_MSC_VER)
    CHECK(_putenv_s(name, value == NULL ? "" : value) == 0);
#else
    if (value == NULL) {
        CHECK(unsetenv(name) == 0);
    } else {
        CHECK(setenv(name, value, 1) == 0);
    }
#endif
}

/* ---- child modes: a two-instruction main, used by the report tests -------- */

static int child_profile_line(void) {
    JState* s = j_rt_new();
    JValue mainfn;
    JValue out = j_value_null();
    uint32_t code[2];
    CHECK(s != NULL);
    g_keep_n = 0;
    code[0] = cu(JO_LOAD_NULL, 0);
    code[1] = cu(JO_RET, 0);
    mainfn = cfn(s, "main", 0, 0, NULL, 0, code, 2);
    j_root_push(s, &mainfn);
    CHECK(j_vm_run(s, mainfn, NULL, 0, &out) == JR_OK);
    j_rt_free(s);
    fputs("PROFILE-CHILD-OUT\n", stdout);
    return 0;
}

static int child_profile_api(void) {
    JState* s = j_rt_new();
    JValue mainfn;
    JValue out = j_value_null();
    uint32_t code[2];
    CHECK(s != NULL);
    g_keep_n = 0;
    code[0] = cu(JO_LOAD_NULL, 0);
    code[1] = cu(JO_RET, 0);
    mainfn = cfn(s, "main", 0, 0, NULL, 0, code, 2);
    j_root_push(s, &mainfn);
    CHECK(j_vm_run(s, mainfn, NULL, 0, &out) == JR_OK);
    j_vm_profile_set_enabled(s, true);
    j_rt_free(s);
    fputs("PROFILE-CHILD-OUT\n", stdout);
    return 0;
}

/* Run `self <arg>` with stdout and stderr merged; returns the byte count. */
static size_t capture_self(const char* self, const char* arg, char* buf,
                           size_t cap) {
    FILE* pipe;
    char cmd[1024];
    size_t len = 0;
#if defined(_MSC_VER)
    CHECK(snprintf(cmd, sizeof cmd, "\"\"%s\" %s 2>&1\"", self, arg) > 0);
    pipe = _popen(cmd, "r");
#else
    CHECK(snprintf(cmd, sizeof cmd, "\"%s\" %s 2>&1", self, arg) > 0);
    pipe = popen(cmd, "r");
#endif
    CHECK(pipe != NULL);
    while (len < cap - 1) {
        size_t n = fread(buf + len, 1, cap - 1 - len, pipe);
        if (n == 0) break;
        len += n;
    }
    buf[len] = '\0';
#if defined(_MSC_VER)
    CHECK(_pclose(pipe) == 0);
#else
    CHECK(pclose(pipe) == 0);
#endif
    return len;
}

/* The line is printed by j_rt_free BEFORE the child's trailing stdout marker,
 * so the merged stream starts with the VM-PROFILE line.  Verify that line
 * and that the remaining bytes are byte-identical to the no-report run. */
static void expect_report_line(const char* out, size_t len,
                               const char* baseline, size_t baseline_len) {
    const char* nl;
    size_t line_len;
    CHECK(strncmp(out, "VM-PROFILE instructions=2 ", 26) == 0);
    nl = strchr(out, '\n');
    CHECK(nl != NULL);
    line_len = (size_t)(nl - out) + 1;
    CHECK(strstr(out + 1, "VM-PROFILE ") == NULL);
    CHECK(len - line_len == baseline_len);
    CHECK(memcmp(nl + 1, baseline, baseline_len) == 0);
    /* Same field order and tail as the struct: a few stable landmarks. */
    CHECK(strstr(out, " calls_method=0 calls_super=0 calls_function=0 ") != NULL);
    CHECK(strstr(out, " frames_fast_pushed=0 frames_slow_pushed=0 frames_popped=0 ") != NULL);
    CHECK(strstr(out, " stack_reallocs=1 frame_reallocs=1 exceptions_dispatched=0 ") != NULL);
    CHECK(strstr(out, " frame_bind_mallocs=0 frame_bind_malloc_bytes=0\n") != NULL);
}

static void test_report_channel(const char* self) {
    char out[8192];
    char baseline[256];
    size_t baseline_len;
    size_t len;
    static const char* const accepted[] = {"1", "true", "on", "yes"};
    static const char* const ignored[] = {"0", "off", "TRUE", "2", "", " yes"};
    size_t i;

    set_env("JADEER_VM_PROFILE", NULL);
    baseline_len = capture_self(self, "--profile-child", baseline,
                                sizeof baseline);
    CHECK(baseline_len == strlen("PROFILE-CHILD-OUT\n"));
    CHECK(strcmp(baseline, "PROFILE-CHILD-OUT\n") == 0);
    CHECK(strstr(baseline, "VM-PROFILE") == NULL);

    for (i = 0; i < sizeof accepted / sizeof accepted[0]; ++i) {
        set_env("JADEER_VM_PROFILE", accepted[i]);
        len = capture_self(self, "--profile-child", out, sizeof out);
        expect_report_line(out, len, baseline, baseline_len);
    }
    for (i = 0; i < sizeof ignored / sizeof ignored[0]; ++i) {
        set_env("JADEER_VM_PROFILE", ignored[i]);
        len = capture_self(self, "--profile-child", out, sizeof out);
        CHECK(len == baseline_len);
        CHECK(memcmp(out, baseline, baseline_len) == 0);
    }
    set_env("JADEER_VM_PROFILE", NULL);

    /* j_vm_profile_set_enabled is the --profile switch. */
    len = capture_self(self, "--profile-api-child", out, sizeof out);
    expect_report_line(out, len, baseline, baseline_len);
    set_env("JADEER_VM_PROFILE", NULL);
}

/* ---- deterministic counter test ---------------------------------------- */

static void test_counters(void) {
    JState* s = j_rt_new();
    JValue fn_m, fn_n, fn_add, cls, obj, probe;
    JValue name_m, name_n;
    JValue k[8];
    JValue mnames[2];
    JValue mfns[2];
    JValue out = j_value_null();
    uint32_t body[2];
    uint32_t code[15];
    JVmProfileStats p0, p1;

    CHECK(s != NULL);
    g_keep_n = 0;

    body[0] = cu(JO_LOAD_NULL, 0);
    body[1] = cu(JO_RET, 0);

    fn_m = keep(s, cfn(s, "Widget.m", 1, 1, NULL, 0, body, 2));
    fn_n = keep(s, cfn(s, "Widget.n", 1, 1, NULL, 0, body, 2));
    fn_add = keep(s, cfn(s, "add", 2, 2, NULL, 0, body, 2));
    cls = keep(s, j_class_new(s, cstr(s, "Widget"), j_value_null(), NULL, 0));
    name_m = keep(s, cstr(s, "m"));
    name_n = keep(s, cstr(s, "n"));
    mnames[0] = name_m;
    mnames[1] = name_n;
    mfns[0] = fn_m;
    mfns[1] = fn_n;
    j_class_set_method_table(s, cls, mnames, mfns, 2);
    obj = keep(s, j_object_new(s, cls));

    /* probe: one bound method call via LOAD_METHOD/CALL, one direct
     * two-argument function call, one direct one-argument function call. */
    k[0] = obj;
    k[1] = name_m;
    k[2] = fn_add;
    k[3] = j_value_int(1);
    k[4] = j_value_int(2);
    k[5] = fn_m;
    k[6] = obj;
    k[7] = j_value_null();
    code[0] = cu(JO_LOAD_CONST, 0);
    code[1] = cu(JO_LOAD_METHOD, 1);
    code[2] = cu(JO_CALL, 0);
    code[3] = cu(JO_POP, 0);
    code[4] = cu(JO_LOAD_CONST, 2);
    code[5] = cu(JO_LOAD_CONST, 3);
    code[6] = cu(JO_LOAD_CONST, 4);
    code[7] = cu(JO_CALL, 2);
    code[8] = cu(JO_POP, 0);
    code[9] = cu(JO_LOAD_CONST, 5);
    code[10] = cu(JO_LOAD_CONST, 6);
    code[11] = cu(JO_CALL, 1);
    code[12] = cu(JO_POP, 0);
    code[13] = cu(JO_LOAD_NULL, 0);
    code[14] = cu(JO_RET, 0);
    probe = keep(s, cfn(s, "probe", 0, 0, k, 8, code, 15));

    j_vm_profile_stats(s, &p0);
    CHECK(p0.instructions == 0 && p0.calls_function == 0 &&
          p0.method_lookups == 0);

    CHECK(j_vm_run(s, probe, NULL, 0, &out) == JR_OK);
    j_vm_profile_stats(s, &p1);

#if JADEER_TEST_VM_PROFILE_INST
    CHECK(p1.instructions == 21u); /* 15 probe + 2 + 2 + 2 callee units */
#else
    CHECK(p1.instructions == 0u); /* instruction counter compiled out */
#endif
    CHECK(p1.calls_method == 0 && p1.calls_super == 0);
    CHECK(p1.calls_function == 2u);
    CHECK(p1.calls_bound == 1u);
    CHECK(p1.calls_closure == 0 && p1.calls_native == 0);
    CHECK(p1.bound_methods_materialized == 1u);
    CHECK(p1.frames_fast_pushed == 3u);
    CHECK(p1.frames_slow_pushed == 0u);
    CHECK(p1.frames_popped == 3u);
    CHECK(p1.method_lookups == 1u);
    CHECK(p1.method_lookup_probes == 1u); /* "m" is the first table entry */
    CHECK(p1.method_lookup_misses == 0u);
    CHECK(p1.intern_hits == 1u);  /* the method name is the interned canonical */
    CHECK(p1.arg_shifts == 0u);   /* receiver + zero args: nothing to shift */
    CHECK(p1.variadic_packs == 0u);
    CHECK(p1.stack_reallocs == 1u); /* entry frame: 64-slot stack buffer */
    CHECK(p1.frame_reallocs == 1u); /* entry frame: 8-frame buffer */
    CHECK(p1.exceptions_dispatched == 0u && p1.task_suspensions == 0u);
    /* VM v3 in-place frames: no per-call argument malloc/free at all. */
    CHECK(p1.frame_bind_mallocs == 0u);
    CHECK(p1.frame_bind_malloc_bytes == 0u);

    /* Hashed lookup probes over a 4-method table (cap 8): meth3 -> slot 4
     * (hit after 1 probe); absent -> slot 6 collides with meth1 then meth2
     * then the empty slot (2 probes, miss). */
    {
        JValue cls2, names[4], fns[4], got, missing;
        char nm[32];
        JVmProfileStats a, b;
        size_t i;
        cls2 = keep(s,
                    j_class_new(s, cstr(s, "Many"), j_value_null(), NULL, 0));
        for (i = 0; i < 4; ++i) {
            snprintf(nm, sizeof nm, "meth%zu", i);
            names[i] = keep(s, cstr(s, nm));
            fns[i] = (i == 3) ? fn_n : fn_m;
        }
        j_class_set_method_table(s, cls2, names, fns, 4);

        j_vm_profile_stats(s, &a);
        got = j_class_find_method(s, cls2, names[3]);
        CHECK(got.tag == JV_BYTECODE_FN && got.as.ptr == fn_n.as.ptr);
        j_vm_profile_stats(s, &b);
        CHECK(b.method_lookups == a.method_lookups + 1u);
        CHECK(b.method_lookup_probes == a.method_lookup_probes + 1u);
        CHECK(b.intern_hits == a.intern_hits + 1u);
        CHECK(b.method_lookup_misses == a.method_lookup_misses);

        missing = keep(s, cstr(s, "absent"));
        got = j_class_find_method(s, cls2, missing);
        CHECK(got.tag == JV_NULL);
        j_vm_profile_stats(s, &b);
        CHECK(b.method_lookups == a.method_lookups + 2u);
        CHECK(b.method_lookup_probes == a.method_lookup_probes + 2u);
        CHECK(b.method_lookup_misses == a.method_lookup_misses + 1u);
    }

    j_rt_free(s);
    printf("vm profiling counters: OK\n");
}

/* ---- GC appended counters ----------------------------------------------- */

static void test_gc_counters(void) {
    JState* s = j_rt_new();
    JGcStats g0, g1, g2;
    uint64_t alloc_sum = 0;
    uint64_t live_kind_sum = 0;
    uint64_t buckets = 0;
    uint64_t ta, tb;
    size_t i;

    CHECK(s != NULL);
    g_keep_n = 0;

    ta = j_time_monotonic_us();
    tb = j_time_monotonic_us();
    CHECK(tb >= ta); /* monotonic (resolution independent) */

    j_gc_stats(s, &g0);
    CHECK(g0.collections == 0u);
    CHECK(g0.allocated_by_kind[OBJ_ARRAY] == 0u);
    CHECK(g0.pause_buckets[0] == 0u);

    for (i = 0; i < 10; ++i) {
        JValue arr = keep(s, j_array_new(s));
        j_array_push(s, arr, j_value_int((int64_t)i));
    }
    {
        JValue str;
        CHECK(j_string_new(s, "profile-hello", 13, &str) == JR_OK);
        keep(s, str);
    }

    j_gc_stats(s, &g1);
    CHECK(g1.reuse_hits + g1.reuse_misses == g1.objects_allocated);
    for (i = 0; i < J_GC_STATS_KINDS; ++i) {
        alloc_sum += g1.allocated_by_kind[i];
    }
    CHECK(alloc_sum == g1.objects_allocated);
    CHECK(g1.allocated_by_kind[OBJ_ARRAY] >= 10u);
    CHECK(g1.allocated_by_kind[OBJ_STRING] >= 1u);

    j_gc_collect(s);
    j_gc_stats(s, &g1);
    CHECK(g1.collections == g0.collections + 1u);
    CHECK(g1.explicit_collections == g0.explicit_collections + 1u);
    CHECK(g1.live_objects == j_gc_object_count(s));
    CHECK(g1.freed_objects + g1.live_objects == g1.objects_allocated);
    CHECK(g1.live_by_kind[OBJ_ARRAY] == 10u);
    CHECK(g1.live_by_kind[OBJ_STRING] == 1u);
    for (i = 0; i < J_GC_STATS_KINDS; ++i) {
        live_kind_sum += g1.live_by_kind[i];
    }
    CHECK(live_kind_sum == g1.live_objects);
    for (i = 0; i < 5; ++i) {
        buckets += g1.pause_buckets[i];
    }
    CHECK(buckets == g1.collections);
    CHECK(g1.reuse_hits + g1.reuse_misses == g1.objects_allocated);

    /* Drop every root: the next collection frees everything. */
    j_root_restore(s, 0);
    g_keep_n = 0;
    j_gc_collect(s);
    j_gc_stats(s, &g2);
    CHECK(g2.collections == g1.collections + 1u);
    CHECK(g2.live_objects == 0u);
    CHECK(g2.freed_objects == g2.objects_allocated);
    CHECK(g2.freed_objects > g1.freed_objects);
    CHECK(g2.mark_us >= g1.mark_us);
    CHECK(g2.sweep_us >= g1.sweep_us);

    j_rt_free(s);
    printf("gc profiling counters: OK\n");
}

/* ---- GC per-kind probe (D1/C1 entry-condition data) ----------------------
 * Usage: test_vm_profile --gc-kinds <image.jbc> [entry] [-- prog args...]
 * Loads and runs a module with the core host builtins (registering the
 * arguments after `--` like jadeer-vm does), then prints the JGcStats
 * per-kind allocation/survivor arrays next to the aggregate counters.
 * Diagnostic mode only (not run by ctest); used to evaluate the C1 Array
 * inline entry condition on the Collections / compiler workloads. */
static int gc_kinds_probe(const char* path, const char* entry_name,
                          int prog_argc, char** prog_argv) {
    JState* s = j_rt_new();
    JValue module = j_value_null();
    JValue name;
    JValue entry;
    JValue out = j_value_null();
    JGcStats st;
    JResult rc;
    unsigned k;

    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_root_push(s, &module);
    rc = j_bc_load_file(s, path, strlen(path), &module);
    if (rc != JR_OK) {
        fprintf(stderr, "gc-kinds: load failed: %d\n", (int)rc);
        return 3;
    }
    rc = j_string_new(s, entry_name, strlen(entry_name), &name);
    if (rc != JR_OK) return 3;
    entry = j_vm_module_find_function(s, module, name);
    if (entry.tag == JV_NULL) {
        fprintf(stderr, "gc-kinds: no function named '%s'\n", entry_name);
        return 4;
    }
    j_root_push(s, &entry);
    j_vm_set_limits(s, UINT64_MAX, SIZE_MAX, SIZE_MAX);
    if (j_process_set_args(prog_argc, (const char* const*)prog_argv) != JR_OK) {
        fprintf(stderr, "gc-kinds: j_process_set_args failed\n");
        return 3;
    }
    rc = j_vm_run(s, entry, NULL, 0, &out);
    if (rc != JR_OK) {
        fprintf(stderr, "gc-kinds: run failed: %d\n", (int)rc);
        j_rt_free(s);
        return 5;
    }
    j_gc_stats(s, &st);
    printf("GC-KINDS collections=%llu auto=%llu objects=%llu bytes=%llu "
           "live=%zu live_bytes=%zu peak_live=%zu peak_live_bytes=%zu "
           "freed=%llu interned=%zu\n",
           (unsigned long long)st.collections,
           (unsigned long long)st.auto_collections,
           (unsigned long long)st.objects_allocated,
           (unsigned long long)st.bytes_allocated,
           st.live_objects, st.live_bytes, st.peak_live_objects,
           st.peak_live_bytes, (unsigned long long)st.freed_objects,
           st.interned_strings);
    for (k = 0; k < J_GC_STATS_KINDS; ++k) {
        printf("GC-KIND %u allocated=%llu live=%zu\n", k,
               (unsigned long long)st.allocated_by_kind[k],
               st.live_by_kind[k]);
    }
    fflush(stdout);
    j_rt_free(s);
    return 0;
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc >= 3 && strcmp(argv[1], "--gc-kinds") == 0) {
        const char* entry = "main";
        int prog_argc = 0;
        char** prog_argv = NULL;
        int i = 3;
        if (i < argc && strcmp(argv[i], "--") != 0) {
            entry = argv[i];
            i++;
        }
        if (i < argc && strcmp(argv[i], "--") == 0) {
            prog_argv = argv + i + 1;
            prog_argc = argc - i - 1;
        }
        return gc_kinds_probe(argv[2], entry, prog_argc, prog_argv);
    }
    if (argc >= 2 && strcmp(argv[1], "--profile-child") == 0) {
        return child_profile_line();
    }
    if (argc >= 2 && strcmp(argv[1], "--profile-api-child") == 0) {
        return child_profile_api();
    }
    CHECK(argc >= 1 && argv[0] != NULL);
    set_env("JADEER_VM_PROFILE", NULL);
    test_counters();
    test_gc_counters();
    test_report_channel(argv[0]);
    set_env("JADEER_VM_PROFILE", NULL);
    printf("test_vm_profile: all VM/GC profiling checks passed\n");
    return 0;
}
