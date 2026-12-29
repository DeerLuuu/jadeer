/* JADEER_AUTO_GC_CONTRACT v1 tests for the VM / allocation-path
 * integration (t3).
 *
 * Contract section 10.3 deliverables exercised end to end:
 *   - I-3.1 byte accounting: payload growth reaches bytes_allocated /
 *     since_bytes and can trigger the byte threshold on its own; VM stack
 *     growth is accounted.
 *   - The default automatic policy fires on the normal VM execution path
 *     (no stress, no explicit collect, no environment configuration).
 *   - Long-running loops / call returns / allocation points keep the root
 *     set exact under aggressive thresholds (closures, cells, containers,
 *     strings, tasks, snapshots and suspended finally activations).
 *   - GC-T-D6 (VM scale): stress + auto + explicit interleave with the
 *     frozen statistics identity.
 *   - GC-T-D7: explicit collects between task slices; idempotent.
 *   - GC-T-E1 (API level): the disabled policy reproduces the old
 *     never-collect behavior.
 *
 * The file is white-box: it includes runtime_internal.h to observe the
 * per-JState VM idle state.  No free-list internals are asserted, so the
 * suite runs identically with JADEER_GC_REUSE on or off. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}
#include "runtime_internal.h"


#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

#define CU(op, operand) j_vm_encode_op((op), (operand))

#if defined(_MSC_VER)
static void set_env(const char* name, const char* value) {
    char buf[256];
    if (value == NULL) value = "";
    snprintf(buf, sizeof buf, "%s=%s", name, value);
    _putenv(buf);
}
#else
static void set_env(const char* name, const char* value) {
    if (value == NULL) {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
}
#endif

/* Each test pins the four variables so ctest may run the suite with any
 * JADEER_GC_* preset (default / aggressive / disabled). */
static void clear_gc_env(void) {
    set_env("JADEER_GC_DISABLE", NULL);
    set_env("JADEER_GC_THRESHOLD", NULL);
    set_env("JADEER_GC_BYTES", NULL);
    set_env("JADEER_GC_DEBUG", NULL);
}

static JGcStats stats_of(JState* s) {
    JGcStats st;
    j_gc_stats(s, &st);
    return st;
}

static JValue mkstr(JState* s, const char* text) {
    JValue v = j_value_null();
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue mkfn(JState* s, const char* name, size_t arity,
                   size_t local_count, const JValue* constants,
                   size_t const_count, const uint32_t* code,
                   size_t code_len) {
    JValue nm = mkstr(s, name);
    JValue fn = j_value_null();
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    return fn;
}

static JVmExEntry mkex(uint32_t start, uint32_t end, uint32_t handler,
                       JVmExKind kind, uint32_t cls_const) {
    JVmExEntry e;
    e.start = start;
    e.end = end;
    e.handler = handler;
    e.kind = (uint32_t)kind;
    e.cls_const = cls_const;
    return e;
}

/* The VM must be fully idle after a run: no frames, no activations, no
 * pending dispatch and no registered run roots (white-box). */
static void check_vm_idle(JState* s) {
    CHECK(s->vm.running == false);
    CHECK(s->vm.frame_len == 0);
    CHECK(s->vm.stack_len == 0);
    CHECK(s->vm.act_len == 0);
    CHECK(s->vm.stack_root == 0);
    CHECK(s->vm.ex_root == 0);
    CHECK(s->vm.ret_root == 0);
    CHECK(s->vm.act_root == 0);
    CHECK(s->vm.owner == NULL);
}

/* ================================================================== */
/* Group 1: the default policy fires on the normal VM path             */
/* ================================================================== */

/* A bytecode loop that allocates exactly three garbage objects per
 * iteration (Array + Dict + one BigInt sum) and keeps only two locals.
 * 100,000 iterations allocate ~300k objects > T_min = 262,144, so the
 * default automatic policy must collect at least once without stress,
 * explicit calls or environment configuration. */
static void test_vm_default_auto_loop(void) {
    enum { ITERATIONS = 100000 };
    JState* s;
    size_t mark;
    JValue k[4];
    JValue fn;
    JValue out;
    JGcStats st;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    j_vm_set_limits(s, UINT64_MAX, SIZE_MAX, SIZE_MAX);
    mark = j_root_mark(s);

    k[0] = j_bigint_from_i64(s, ITERATIONS); /* limit  */
    k[1] = j_bigint_from_i64(s, 1);          /* step   */
    k[2] = j_bigint_from_i64(s, 0);          /* return */
    k[3] = mkstr(s, "k");                    /* key    */

    {
        uint32_t code[24];
        code[0] = CU(JO_LOAD_CONST, 0);   /* limit          */
        code[1] = CU(JO_STORE_LOCAL, 1);  /* local1 = limit */
        code[2] = CU(JO_LOAD_CONST, 2);   /* 0              */
        code[3] = CU(JO_STORE_LOCAL, 0);  /* local0 = i     */
        /* head: */
        code[4] = CU(JO_LOAD_LOCAL, 0);
        code[5] = CU(JO_LOAD_LOCAL, 1);
        code[6] = CU(JO_CMP_GT, 0);       /* i > limit      */
        code[7] = CU(JO_JUMP_IF_TRUE, 22);
        code[8] = CU(JO_NEW_ARRAY, 0);    /* churn 1        */
        code[9] = CU(JO_DUP, 0);
        code[10] = CU(JO_LOAD_CONST, 1);  /* 1              */
        code[11] = CU(JO_ARRAY_PUSH, 0);
        code[12] = CU(JO_POP, 0);         /* drop the array */
        code[13] = CU(JO_LOAD_LOCAL, 0);
        code[14] = CU(JO_LOAD_CONST, 1);
        code[15] = CU(JO_ADD, 0);         /* churn 2: i + 1 */
        code[16] = CU(JO_STORE_LOCAL, 0);
        code[17] = CU(JO_NEW_DICT, 0);    /* churn 3        */
        code[18] = CU(JO_LOAD_CONST, 3);  /* "k"            */
        code[19] = CU(JO_LOAD_LOCAL, 0);
        code[20] = CU(JO_DICT_PUT, 0);
        code[21] = CU(JO_JUMP, 4);
        /* exit: */
        code[22] = CU(JO_LOAD_CONST, 2);
        code[23] = CU(JO_RET, 0);
        fn = mkfn(s, "default-loop", 0, 2, k, 4, code, 24);
    }
    j_root_push(s, &fn);

    /* Only automatic collections may run in this group. */
    out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    /* The loop result is the JV_INT immediate normal form. */
    CHECK(out.tag == JV_INT);
    check_vm_idle(s);

    st = stats_of(s);
    CHECK(st.auto_enabled == true);
    CHECK(st.stress == false);
    CHECK(st.auto_collections >= 1);
    CHECK(st.collections == st.auto_collections);
    CHECK(st.explicit_collections == 0);
    CHECK(st.stress_collections == 0);
    /* 2 objects per iteration (array + dict; the i+1 counter is an
     * immediate under the SI contract). */
    CHECK(st.objects_allocated >= 2 * (uint64_t)ITERATIONS);
    /* The churn stayed inside the contract bound: at most one collection
     * window (the current threshold) of not-yet-collected garbage plus
     * the program constants may remain on the list. */
    CHECK(j_gc_object_count(s) <= J_GC_DEFAULT_MIN_THRESHOLD + 64);
    /* The not-yet-collected tail is ordinary garbage: one explicit
     * collect returns the heap to the constant baseline. */
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) <= 8);

    /* Rerunning converges again: the object count stays flat, proving the
     * loop does not grow memory linearly (acceptance 1). */
    out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    st = stats_of(s);
    CHECK(st.auto_collections >= 2);
    CHECK(j_gc_object_count(s) <= J_GC_DEFAULT_MIN_THRESHOLD + 64);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) <= 8);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("vm_default_auto_loop: OK\n");
}

/* ================================================================== */
/* Group 2: aggressive container + string churn inside one VM loop     */
/* ================================================================== */

static void test_vm_aggressive_container_churn(void) {
    enum { ITERATIONS = 20000 };
    JState* s;
    size_t mark;
    JValue k[5];
    JValue fn;
    JValue out;
    JGcStats st;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    j_vm_set_limits(s, UINT64_MAX, SIZE_MAX, SIZE_MAX);
    /* Aggressive thresholds via the API (equivalent to the aggressive
     * environment of GC-T-D3). */
    j_gc_set_threshold(s, 64);
    j_gc_set_byte_threshold(s, 65536);
    mark = j_root_mark(s);

    k[0] = j_bigint_from_i64(s, ITERATIONS);
    k[1] = j_bigint_from_i64(s, 1);
    k[2] = j_bigint_from_i64(s, 0);
    k[3] = mkstr(s, "alpha");
    k[4] = mkstr(s, "beta");

    {
        /* Per iteration: Array churn, i + 1, Dict put, Set add, concat. */
        uint32_t code[31];
        code[0] = CU(JO_LOAD_CONST, 0);
        code[1] = CU(JO_STORE_LOCAL, 1);
        code[2] = CU(JO_LOAD_CONST, 2);
        code[3] = CU(JO_STORE_LOCAL, 0);
        /* head: */
        code[4] = CU(JO_LOAD_LOCAL, 0);
        code[5] = CU(JO_LOAD_LOCAL, 1);
        code[6] = CU(JO_CMP_GT, 0);
        code[7] = CU(JO_JUMP_IF_TRUE, 29);
        code[8] = CU(JO_NEW_ARRAY, 0);
        code[9] = CU(JO_DUP, 0);
        code[10] = CU(JO_LOAD_CONST, 1);
        code[11] = CU(JO_ARRAY_PUSH, 0);
        code[12] = CU(JO_POP, 0);
        code[13] = CU(JO_LOAD_LOCAL, 0);
        code[14] = CU(JO_LOAD_CONST, 1);
        code[15] = CU(JO_ADD, 0);
        code[16] = CU(JO_STORE_LOCAL, 0);
        code[17] = CU(JO_NEW_DICT, 0);
        code[18] = CU(JO_LOAD_CONST, 3);  /* "alpha"       */
        code[19] = CU(JO_LOAD_CONST, 4);  /* "beta"        */
        code[20] = CU(JO_DICT_PUT, 0);
        code[21] = CU(JO_NEW_SET, 0);
        code[22] = CU(JO_LOAD_CONST, 3);
        code[23] = CU(JO_SET_ADD, 0);
        code[24] = CU(JO_LOAD_CONST, 3);  /* churn: concat */
        code[25] = CU(JO_LOAD_CONST, 4);
        code[26] = CU(JO_STR_CONCAT, 0);
        code[27] = CU(JO_POP, 0);
        code[28] = CU(JO_JUMP, 4);
        /* exit: */
        code[29] = CU(JO_LOAD_CONST, 2);
        code[30] = CU(JO_RET, 0);
        fn = mkfn(s, "aggressive-churn", 0, 2, k, 5, code, 31);
    }
    j_root_push(s, &fn);

    out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    /* Loop result: the JV_INT immediate normal form. */
    CHECK(out.tag == JV_INT);
    check_vm_idle(s);

    st = stats_of(s);
    /* 20,000 iterations at 4 objects each (array/dict/set/concat string;
     * the i+1 counter is an immediate) across a 64
     * object threshold: more than a thousand automatic collections. */
    CHECK(st.auto_collections > 500);
    CHECK(st.collections == st.auto_collections);
    CHECK(st.objects_allocated >= 4 * (uint64_t)ITERATIONS);
    /* One aggressive window (64) of tail garbage + constants. */
    CHECK(j_gc_object_count(s) <= 128);
    /* Statistics stay consistent (GC-C-2.3). */
    CHECK(st.max_pause_ms <= st.total_pause_ms);
    CHECK(st.live_objects <= st.peak_live_objects);
    CHECK(st.threshold_objects >= 64);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("vm_aggressive_container_churn: OK (auto=%llu)\n",
           (unsigned long long)st.auto_collections);
}

/* ================================================================== */
/* Group 3: closure / cell cycle churn through MAKE_CLOSURE + CALL     */
/* ================================================================== */

static void test_vm_aggressive_closure_churn(void) {
    enum { ITERATIONS = 30000 };
    JState* s;
    size_t mark;
    JValue k[3];
    JValue lam;
    JValue fn;
    JValue out;
    JGcStats st;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    j_vm_set_limits(s, UINT64_MAX, SIZE_MAX, SIZE_MAX);
    j_gc_set_threshold(s, 16);
    j_gc_set_byte_threshold(s, 16384);
    mark = j_root_mark(s);

    k[0] = j_value_null(); /* patched below: the lambda      */
    k[1] = j_bigint_from_i64(s, 1);          /* increment  */
    k[2] = j_bigint_from_i64(s, ITERATIONS); /* limit      */

    {
        uint32_t lcode[2];
        lcode[0] = CU(JO_LOAD_LOCAL, 0);
        lcode[1] = CU(JO_RET, 0);
        lam = mkfn(s, "churn$lambda", 1, 2, NULL, 0, lcode, 2);
    }
    k[0] = lam;
    j_root_push(s, &lam);

    {
        /* Per iteration: a closure whose capture array contains the
         * closure itself (closure -> captures -> closure cycle, dropped
         * immediately) plus one closure call.  MAKE_CLOSURE consumes
         * [fn][caps] with fn below caps and ARRAY_PUSH consumes
         * [arr][value] with arr below the value; scratch locals 2/3
         * provide the reordering (the loop frame has 4 local slots). */
        uint32_t code[32];
        code[0] = CU(JO_LOAD_CONST, 2);   /* limit                    */
        code[1] = CU(JO_STORE_LOCAL, 1);
        code[2] = CU(JO_LOAD_CONST, 1);
        code[3] = CU(JO_STORE_LOCAL, 0);
        /* head: */
        code[4] = CU(JO_LOAD_LOCAL, 0);
        code[5] = CU(JO_LOAD_LOCAL, 1);
        code[6] = CU(JO_CMP_GT, 0);
        code[7] = CU(JO_JUMP_IF_TRUE, 30);
        code[8] = CU(JO_NEW_ARRAY, 0);    /* caps                     */
        code[9] = CU(JO_STORE_LOCAL, 2);  /* local2 = caps            */
        code[10] = CU(JO_LOAD_CONST, 0);  /* lambda                   */
        code[11] = CU(JO_LOAD_LOCAL, 2);  /* [lam, caps]              */
        code[12] = CU(JO_MAKE_CLOSURE, 0);/* [clo], captures = caps   */
        code[13] = CU(JO_STORE_LOCAL, 3); /* local3 = clo             */
        code[14] = CU(JO_LOAD_LOCAL, 2);  /* [caps]                   */
        code[15] = CU(JO_LOAD_LOCAL, 3);  /* [caps, clo]              */
        code[16] = CU(JO_ARRAY_PUSH, 0);  /* caps.push(clo): cycle    */
        code[17] = CU(JO_LOAD_NULL, 0);   /*                          */
        code[18] = CU(JO_STORE_LOCAL, 2); /* drop the cycle root      */
        code[19] = CU(JO_LOAD_CONST, 0);  /* lambda                   */
        code[20] = CU(JO_NEW_ARRAY, 0);
        code[21] = CU(JO_MAKE_CLOSURE, 0);
        code[22] = CU(JO_LOAD_CONST, 1);  /* arg                      */
        code[23] = CU(JO_CALL, 1);        /* closure(arg)             */
        code[24] = CU(JO_POP, 0);
        code[25] = CU(JO_LOAD_LOCAL, 0);
        code[26] = CU(JO_LOAD_CONST, 1);
        code[27] = CU(JO_ADD, 0);
        code[28] = CU(JO_STORE_LOCAL, 0);
        code[29] = CU(JO_JUMP, 4);
        /* exit: */
        code[30] = CU(JO_LOAD_CONST, 1);
        code[31] = CU(JO_RET, 0);
        fn = mkfn(s, "closure-churn", 0, 4, k, 3, code, 32);
    }
    j_root_push(s, &fn);

    out = j_value_null();
    {
        JResult dbg_rc = j_vm_run(s, fn, NULL, 0, &out);
        if (dbg_rc != JR_OK) {
            JVmErrorInfo dbg_ei;
            j_vm_last_error(s, &dbg_ei);
            fprintf(stderr, "closure-churn rc=%d code=%d ip=%zu line=%u\n",
                    (int)dbg_rc, (int)dbg_ei.code, dbg_ei.ip, dbg_ei.line);
        }
        CHECK(dbg_rc == JR_OK);
    }
    CHECK(out.tag == JV_INT);
    check_vm_idle(s);

    st = stats_of(s);
    CHECK(st.auto_collections > 100);
    /* 30,000 iterations at 2 objects each (closure + capture cell; the
     * i+1 counter is an immediate) = 60k allocations; every
     * self-referencing closure cycle was reclaimed (a leaked cycle would
     * keep the survivor count near allocations / 2). */
    CHECK(st.objects_allocated >= 2 * (uint64_t)ITERATIONS);
    /* One aggressive window (64) of tail garbage + constants. */
    CHECK(j_gc_object_count(s) <= 128);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("vm_aggressive_closure_churn: OK\n");
}

/* ================================================================== */
/* Group 4: task churn, snapshots, waiter graphs and cancellation      */
/* ================================================================== */

static void test_vm_aggressive_task_churn(void) {
    enum { CHAINS = 60 };
    JState* s;
    size_t mark;
    JValue k[1];
    JValue yielder;
    JValue awaiter;
    JValue targets[CHAINS]; /* yielder tasks */
    JValue tasks[CHAINS];   /* awaiter tasks */
    JValue drove;
    JGcStats st;
    int i;
    int guard;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_threshold(s, 64);
    j_gc_set_byte_threshold(s, 65536);
    mark = j_root_mark(s);

    /* yielder(): YIELD once, then return 42. */
    k[0] = j_bigint_from_i64(s, 42);
    {
        uint32_t code[4];
        code[0] = CU(JO_LOAD_NULL, 0);
        code[1] = CU(JO_YIELD, 0);
        code[2] = CU(JO_LOAD_CONST, 0);
        code[3] = CU(JO_RET, 0);
        yielder = mkfn(s, "task-yielder", 0, 0, k, 1, code, 4);
    }
    /* awaiter(t): AWAIT t, then return its result (arity 1). */
    {
        uint32_t code[3];
        code[0] = CU(JO_LOAD_LOCAL, 0);
        code[1] = CU(JO_AWAIT, 0);
        code[2] = CU(JO_RET, 0);
        awaiter = mkfn(s, "task-await-chain", 1, 1, NULL, 0, code, 3);
    }
    j_root_push(s, &yielder);
    j_root_push(s, &awaiter);

    /* Create the yielder targets first, then root everything, then
     * create the awaiters so every argument stays rooted across the
     * j_task_new allocation safe points. */
    for (i = 0; i < CHAINS; ++i) {
        CHECK(j_task_new(s, yielder, NULL, 0, &targets[i]) == JR_OK);
        j_root_push(s, &targets[i]);
    }
    for (i = 0; i < CHAINS; ++i) {
        CHECK(j_task_new(s, awaiter, &targets[i], 1, &tasks[i]) == JR_OK);
        j_root_push(s, &tasks[i]);
    }

    /* Start every awaiter; each one auto-starts its yielder target and
     * suspends WAITING with a snapshot + waiter registration. */
    for (i = 0; i < CHAINS; ++i) {
        CHECK(j_task_start(s, tasks[i]) == JR_OK);
    }
    /* One slice: the first awaiter is now WAITING on a READY yielder. */
    drove = j_task_drive(s);
    CHECK(!j_value_is_null(drove));

    /* Cancel the head awaiter (GC-T-D8 shape: a task whose snapshot and
     * waiter registration disappear under an automatic-GC workload). */
    CHECK(j_task_cancel(s, tasks[0]) == JR_OK);
    CHECK(j_task_state(s, tasks[0]) == JT_CANCELLED);

    /* Drive everything to completion; explicit collects between slices
     * (GC-T-D7) must be safe and idempotent while the FIFO holds tasks. */
    guard = 0;
    for (;;) {
        drove = j_task_drive(s);
        if (j_value_is_null(drove)) break;
        if (++guard > 100000) CHECK(!"task churn did not drain");
        j_gc_collect(s);
        j_gc_collect(s); /* consecutive explicit collects are idempotent */
    }
    CHECK(stats_of(s).explicit_collections >= 1);
    for (i = 1; i < CHAINS; ++i) {
        JValue r = j_value_null();
        int64_t v = -1;
        CHECK(j_task_state(s, tasks[i]) == JT_COMPLETED);
        CHECK(j_task_result(s, tasks[i], &r) == JR_OK);
        /* Task results are language ints in normal form. */
        CHECK(r.tag == JV_INT);
        CHECK(j_bigint_to_i64(s, r, &v) == JR_OK);
        CHECK(v == 42);
    }
    /* The cancelled awaiter's yielder target still completes. */
    CHECK(j_task_state(s, targets[0]) == JT_COMPLETED);
    check_vm_idle(s);

    st = stats_of(s);
    CHECK(st.auto_collections > 0);
    CHECK(st.collections ==
          st.auto_collections + st.stress_collections +
              st.explicit_collections);
    CHECK(j_gc_object_count(s) <= 160);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("vm_aggressive_task_churn: OK\n");
}

/* ================================================================== */
/* Group 5: exception / suspended-finally churn                        */
/* ================================================================== */

/* A thrower that throws a constant throwable and a caller whose FINALLY
 * handler suspends the exception (activation stack) before an EXCEPT
 * handler catches it and returns the value.  Running this in a churn
 * loop exercises act_values / pending_ex root synchronization under
 * automatic collections. */
static void test_vm_aggressive_exception_churn(void) {
    enum { ROUNDS = 3000 };
    JState* s;
    size_t mark;
    JValue cls;
    JValue msg;
    JValue tv;
    JValue thrower;
    JValue catcher;
    JValue arr;
    JValue out;
    JGcStats st;
    int i;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    j_vm_set_limits(s, UINT64_MAX, SIZE_MAX, SIZE_MAX);
    j_gc_set_threshold(s, 64);
    j_gc_set_byte_threshold(s, 65536);
    mark = j_root_mark(s);

    cls = j_class_new(s, mkstr(s, "ChurnError"), j_value_null(), NULL, 0);
    msg = mkstr(s, "boom");
    tv = j_throwable_new(s, cls, msg, j_value_null());
    j_root_push(s, &cls);
    j_root_push(s, &msg);
    j_root_push(s, &tv);

    {
        uint32_t tcode[3];
        JValue tk[1];
        tk[0] = tv;
        tcode[0] = CU(JO_LOAD_CONST, 0);
        tcode[1] = CU(JO_THROW, 0);
        tcode[2] = CU(JO_RET, 0);
        thrower = mkfn(s, "churn-thrower", 0, 0, tk, 1, tcode, 3);
    }
    /* Root the thrower before building the catcher: the name-string
     * allocation inside mkfn is a safe point. */
    j_root_push(s, &thrower);
    {
        JValue ck[2];
        uint32_t code[6];
        ck[0] = thrower;
        ck[1] = j_value_null(); /* wildcard EXCEPT class       */
        code[0] = CU(JO_LOAD_CONST, 0);
        code[1] = CU(JO_CALL, 0);
        code[2] = CU(JO_LOAD_NULL, 0);
        code[3] = CU(JO_RET, 0);
        /* FINALLY handler at 4: resume the dispatch walk. */
        code[4] = CU(JO_END_FINALLY, 0);
        /* EXCEPT handler at 5: return the caught throwable. */
        code[5] = CU(JO_RET, 0);
        catcher = mkfn(s, "churn-catcher", 0, 0, ck, 2, code, 6);
        {
            JVmExEntry es[2];
            es[0] = mkex(0, 2, 4, JVX_FINALLY, 0);
            es[1] = mkex(0, 2, 5, JVX_EXCEPT, 1);
            j_vm_function_set_ex_table(s, catcher, es, 2);
        }
        j_root_push(s, &catcher);
    }

    /* Keep one rooted container alive across every round so live_bytes
     * also exercises container payload estimation at each collection. */
    arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, tv);

    for (i = 0; i < ROUNDS; ++i) {
        out = j_value_null();
        CHECK(j_vm_run(s, catcher, NULL, 0, &out) == JR_OK);
        /* The EXCEPT handler returns the throwable. */
        CHECK(out.tag == JV_OBJECT);
        CHECK(out.as.ptr == tv.as.ptr);
        check_vm_idle(s);
        /* Host-side churn between runs: the next run's safe points must
         * collect this garbage without breaking the rooted container.
         * Host discipline (GC-S-1/S-3): the temporary array stays rooted
         * across the BigInt allocation safe point and is unrooted only
         * once it is complete garbage. */
        {
            size_t gmark = j_root_mark(s);
            JValue g = j_array_new(s);
            JValue n;
            JValue junk;
            j_root_push(s, &g);
            j_array_push(s, g, msg);
            n = j_bigint_from_i64(s, i);
            j_array_push(s, g, n);
            /* n is an immediate now; keep a second real allocation per
             * round so the automatic-GC pressure of this loop stays the
             * same as before the SI change. */
            junk = j_array_new(s);
            j_array_push(s, junk, msg);
            j_root_restore(s, gmark);
        }
    }

    /* The rooted container survived every collection with its content. */
    CHECK(j_array_len(s, arr) == 1);
    CHECK(j_array_get(s, arr, 0).as.ptr == tv.as.ptr);
    CHECK(j_string_data(s, msg) != NULL);

    st = stats_of(s);
    CHECK(st.auto_collections > 50);
    CHECK(j_gc_object_count(s) <= 128);
    CHECK(st.collections == st.auto_collections);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("vm_aggressive_exception_churn: OK\n");
}

/* ================================================================== */
/* Group 6: stress + auto + explicit identity (GC-T-D6, VM scale)      */
/* ================================================================== */

static void test_vm_stress_auto_mix(void) {
    enum { ROUNDS = 400 };
    JState* s;
    size_t mark;
    JValue k[1];
    JValue expected;
    JValue fn;
    JValue out;
    JGcStats st;
    int i;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    j_vm_set_limits(s, UINT64_MAX, SIZE_MAX, SIZE_MAX);
    j_gc_set_threshold(s, 16);
    j_gc_set_byte_threshold(s, 16384);
    mark = j_root_mark(s);

    k[0] = j_bigint_from_i64(s, 1);
    expected = j_bigint_from_i64(s, 2); /* 1 + 1 */
    j_root_push(s, &expected);
    {
        uint32_t code[9];
        code[0] = CU(JO_NEW_ARRAY, 0);
        code[1] = CU(JO_DUP, 0);
        code[2] = CU(JO_LOAD_CONST, 0);
        code[3] = CU(JO_ARRAY_PUSH, 0);
        code[4] = CU(JO_POP, 0);
        code[5] = CU(JO_LOAD_CONST, 0);
        code[6] = CU(JO_LOAD_CONST, 0);
        code[7] = CU(JO_ADD, 0);
        code[8] = CU(JO_RET, 0);
        fn = mkfn(s, "mix-round", 0, 0, k, 1, code, 9);
    }
    j_root_push(s, &fn);

    for (i = 0; i < ROUNDS; ++i) {
        out = j_value_null();
        if (i % 40 == 0) j_gc_set_stress(s, true);
        if (i % 40 == 5) j_gc_set_stress(s, false);
        if (i % 17 == 0) j_gc_collect(s);
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        /* 1 + 1 is the JV_INT immediate. */
        CHECK(out.tag == JV_INT);
        CHECK(j_value_equal(s, out, expected) == true); /* 1 + 1 */
        check_vm_idle(s);
    }
    j_gc_set_stress(s, false);

    st = stats_of(s);
    CHECK(st.auto_collections > 0);
    CHECK(st.stress_collections > 0);
    CHECK(st.explicit_collections > 0);
    CHECK(st.collections ==
          st.auto_collections + st.stress_collections +
              st.explicit_collections);
    CHECK(st.max_pause_ms <= st.total_pause_ms);
    /* One aggressive window (64) of tail garbage + constants. */
    CHECK(j_gc_object_count(s) <= 128);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("vm_stress_auto_mix: OK (auto=%llu stress=%llu explicit=%llu)\n",
           (unsigned long long)st.auto_collections,
           (unsigned long long)st.stress_collections,
           (unsigned long long)st.explicit_collections);
}

/* ================================================================== */
/* Group 7: byte accounting reaches the trigger (I-3.1)                */
/* ================================================================== */

static void test_vm_byte_accounting(void) {
    enum { PUSHES = 1000000 };
    JState* s;
    size_t mark;
    JValue arr;
    uint64_t base_bytes;
    uint64_t auto_before;
    int i;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    /* Objects never trigger; only the accounted payload bytes do. */
    j_gc_set_threshold(s, ((size_t)1) << 40);
    j_gc_set_byte_threshold(s, ((size_t)1) << 20); /* 1 MiB */
    mark = j_root_mark(s);

    base_bytes = stats_of(s).bytes_allocated;

    /* Push 1M elements: the items buffer growth alone is >= 16 MiB.  No
     * GC object is allocated inside the loop, so the byte threshold can
     * only be observed at the next allocation safe point. */
    arr = j_array_new(s);
    j_root_push(s, &arr);
    for (i = 0; i < PUSHES; ++i) {
        j_array_push(s, arr, j_value_null());
    }
    CHECK(stats_of(s).bytes_allocated - base_bytes >=
          (uint64_t)PUSHES * sizeof(JValue));
    CHECK(s->gc_since_bytes >= (size_t)PUSHES * sizeof(JValue));
    CHECK(stats_of(s).auto_collections == 0);

    /* The next allocation must fire the byte threshold on its own. */
    auto_before = stats_of(s).auto_collections;
    {
        JValue g = j_array_new(s);
        (void)g;
    }
    CHECK(stats_of(s).auto_collections == auto_before + 1);
    /* Only the rooted array and the fresh garbage allocation survive. */
    CHECK(j_gc_object_count(s) == 2);

    /* A collection over the rooted array estimates its payload (R-LIVE-1)
     * through the same accounting quantities. */
    j_gc_collect(s);
    CHECK(stats_of(s).live_objects >= 1);
    CHECK(stats_of(s).live_bytes >= (size_t)PUSHES * sizeof(JValue));
    CHECK(j_array_len(s, arr) == (size_t)PUSHES);

    /* VM stack growth is accounted too: a 6000-local frame reserves at
     * least 6001 value slots (>= 96 KB) on the first run. */
    {
        JValue fn;
        JValue out = j_value_null();
        uint64_t before = stats_of(s).bytes_allocated;
        uint32_t code[1];
        code[0] = CU(JO_RET, 0);
        fn = mkfn(s, "wide-frame", 0, 6000, NULL, 0, code, 1);
        j_root_push(s, &fn);
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(stats_of(s).bytes_allocated - before >=
              (uint64_t)6001 * sizeof(JValue));
        check_vm_idle(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("vm_byte_accounting: OK (payload >= %llu bytes)\n",
           (unsigned long long)((uint64_t)PUSHES * sizeof(JValue)));
}

/* ================================================================== */
/* Group 8: disabled policy keeps the old never-collect behavior       */
/* ================================================================== */

static void test_vm_disabled_baseline(void) {
    enum { ITERATIONS = 2000 };
    JState* s;
    size_t mark;
    JValue k[4];
    JValue fn;
    JValue out;
    JGcStats st;

    /* The API form of GC-C-2.1 keeps the test deterministic in every
     * environment configuration (the env form is GC-C-1, covered by
     * test_gc_auto). */
    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    j_vm_set_limits(s, UINT64_MAX, SIZE_MAX, SIZE_MAX);
    j_gc_set_auto(s, false);
    mark = j_root_mark(s);

    k[0] = j_bigint_from_i64(s, ITERATIONS);
    k[1] = j_bigint_from_i64(s, 1);
    k[2] = j_bigint_from_i64(s, 0);
    k[3] = mkstr(s, "k");
    {
        uint32_t code[24];
        code[0] = CU(JO_LOAD_CONST, 0);
        code[1] = CU(JO_STORE_LOCAL, 1);
        code[2] = CU(JO_LOAD_CONST, 2);
        code[3] = CU(JO_STORE_LOCAL, 0);
        code[4] = CU(JO_LOAD_LOCAL, 0);
        code[5] = CU(JO_LOAD_LOCAL, 1);
        code[6] = CU(JO_CMP_GT, 0);
        code[7] = CU(JO_JUMP_IF_TRUE, 22);
        code[8] = CU(JO_NEW_ARRAY, 0);
        code[9] = CU(JO_DUP, 0);
        code[10] = CU(JO_LOAD_CONST, 1);
        code[11] = CU(JO_ARRAY_PUSH, 0);
        code[12] = CU(JO_POP, 0);
        code[13] = CU(JO_LOAD_LOCAL, 0);
        code[14] = CU(JO_LOAD_CONST, 1);
        code[15] = CU(JO_ADD, 0);
        code[16] = CU(JO_STORE_LOCAL, 0);
        code[17] = CU(JO_NEW_DICT, 0);
        code[18] = CU(JO_LOAD_CONST, 3);
        code[19] = CU(JO_LOAD_LOCAL, 0);
        code[20] = CU(JO_DICT_PUT, 0);
        code[21] = CU(JO_JUMP, 4);
        code[22] = CU(JO_LOAD_CONST, 2);
        code[23] = CU(JO_RET, 0);
        fn = mkfn(s, "disabled-loop", 0, 2, k, 4, code, 24);
    }
    j_root_push(s, &fn);

    out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_INT);
    st = stats_of(s);
    /* Same result value, zero collections, linear object count: the
     * pre-auto-GC behavior (GC-T-E1 equivalence at API level). */
    CHECK(st.collections == 0);
    /* With the policy disabled nothing is ever reclaimed: every object
     * allocated since j_rt_new is still on the list (GC-T-E1 equivalence
     * with the pre-auto-GC behavior). */
    CHECK(j_gc_object_count(s) == st.objects_allocated);
    /* 2 objects per iteration (array + dict; the counter is immediate). */
    CHECK(j_gc_object_count(s) >= (uint64_t)ITERATIONS * 2);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("vm_disabled_baseline: OK\n");
}

/* ================================================================== */

int main(void) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_vm_default_auto_loop();
    test_vm_aggressive_container_churn();
    test_vm_aggressive_closure_churn();
    test_vm_aggressive_task_churn();
    test_vm_aggressive_exception_churn();
    test_vm_stress_auto_mix();
    test_vm_byte_accounting();
    test_vm_disabled_baseline();
    clear_gc_env();
    printf("all gc vm integration tests passed\n");
    return 0;
}
