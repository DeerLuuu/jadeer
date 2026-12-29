/* Independent verification: RN-E GC integration 鈥?rooted PENDING task
 * families, READY FIFO roots, rooted terminal result/exception families,
 * stress over the whole create/start/drive/await cycle, FIFO growth beyond
 * the initial capacity, task<->fn cycles, and 5000-round churn/destroy.
 *
 * Contract: docs/RUNTIME_NATIVE_TASKS_CONTRACT.md section 7 and matrix rows
 * RN-E-P-GC1..GC4. Built on the public API; the frozen JTask/JTaskQueue/VM
 * layouts are inspected white-box where the contract freezes them. */
#include "rne_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static JValue sentinel_value(void) {
    return j_value_float(98765.25);
}

static JTask* task_raw(JValue t) {
    return (JTask*)t.as.ptr;
}

/* ---- callbacks ---- */

static JValue g_gc_cls;
static uintptr_t g_created_ptr = 0;
static size_t g_alloc_calls = 0;

/* Under gc stress every allocation triggers a collection. This callback
 * churns unrooted strings (forcing many collections while the task runs),
 * then creates and returns a fresh throwable as the task result. */
static JResult cb_alloc_task_result(JState* s, const JValue* args,
                                    size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    g_alloc_calls++;
    for (int i = 0; i < 6; ++i) {
        JValue str;
        CHECK(j_string_new(s, "gc-churn", 8, &str) == JR_OK);
    }
    JValue msg;
    CHECK(j_string_new(s, "gc-result", 9, &msg) == JR_OK);
    JValue t = j_throwable_new(s, g_gc_cls, msg, j_value_null());
    g_created_ptr = (uintptr_t)t.as.ptr; /* integer only: not a GC root */
    *out = t;
    return JR_OK;
}

/* ---- RN-E-P-GC1(a): a rooted PENDING task keeps its fn/args family alive ---- */

static void test_gc1_rooted_pending(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* No collection happens during this setup (stress is still off). */
    JValue base = rne_class(s, "GcPendErr", j_value_null());
    JValue msg = rne_strz(s, "pending-arg");
    JValue cause_msg = rne_strz(s, "cause-msg");
    JValue cause = j_throwable_new(s, base, cause_msg, j_value_null());
    JValue arg = j_throwable_new(s, base, msg, cause);
    uint32_t idcode[2];
    idcode[0] = rne_u(JO_LOAD_LOCAL, 0);
    idcode[1] = rne_u(JO_RET, 0);
    JValue fn = rne_fn(s, "pendingFamilyFn", 1, 1, NULL, 0, idcode, 2);
    JValue args[1];
    args[0] = arg;
    JValue t = rne_task_new(s, fn, args, 1);
    j_root_push(s, &t); /* ONLY root: fn, args[0], the arg family hang off t */

    const void* arg_ptr = arg.as.ptr;
    const void* cause_ptr = cause.as.ptr;
    const void* base_ptr = base.as.ptr;
    const void* msg_ptr = msg.as.ptr;
    const void* cause_msg_ptr = cause_msg.as.ptr;

    j_gc_set_stress(s, true);
    for (int i = 0; i < 80; ++i) {
        JValue arr = j_array_new(s);
        j_array_push(s, arr, t);
        if ((i % 9) == 0) j_gc_collect(s);
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);

    CHECK_C(j_task_state(s, t) == JT_PENDING);
    JTask* raw = task_raw(t);
    CHECK_C(raw->fn == (JBytecodeFunction*)fn.as.ptr);
    CHECK_C(raw->args != NULL && raw->argc == 1);
    CHECK_C(raw->args[0].tag == JV_OBJECT &&
            raw->args[0].as.ptr == arg_ptr);
    /* fn name string (GC child of fn) survived. */
    {
        JValue nm = j_vm_function_name(s, fn);
        CHECK_C(nm.tag == JV_STRING && j_string_len(s, nm) == 15);
        CHECK_C(memcmp(j_string_data(s, nm), "pendingFamilyFn", 15) == 0);
    }
    /* args[0] -> cls/message/cause all survived. */
    JValue a = raw->args[0];
    CHECK_C(j_value_is_throwable(a));
    CHECK_C(j_throwable_class(s, a).as.ptr == base_ptr);
    CHECK_C(j_throwable_message(s, a).as.ptr == msg_ptr);
    CHECK_C(j_throwable_cause(s, a).as.ptr == cause_ptr);
    CHECK_C(j_throwable_message(s, j_throwable_cause(s, a)).as.ptr ==
            cause_msg_ptr);
    {
        JValue m = j_throwable_message(s, a);
        CHECK_C(j_string_len(s, m) == 11);
        CHECK_C(memcmp(j_string_data(s, m), "pending-arg", 11) == 0);
    }
    {
        JValue cm = j_throwable_message(s, j_throwable_cause(s, a));
        CHECK_C(j_string_len(s, cm) == 9);
        CHECK_C(memcmp(j_string_data(s, cm), "cause-msg", 9) == 0);
    }

    /* Dropping the single root makes the whole family collectable. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-E-P-GC1(b): a READY task with no host root is kept by the FIFO ---- */

static void test_gc1_ready_unrooted(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rne_class(s, "GcReadyErr", j_value_null());
    JValue ex = j_throwable_new(s, base, rne_strz(s, "ready-arg"),
                                j_value_null());
    uint32_t idcode[2];
    idcode[0] = rne_u(JO_LOAD_LOCAL, 0);
    idcode[1] = rne_u(JO_RET, 0);
    JValue fn = rne_fn(s, "readyTaskFn", 1, 1, NULL, 0, idcode, 2);
    JValue args[1];
    args[0] = ex;
    JValue t = rne_task_new(s, fn, args, 1);
    CHECK_C(j_task_start(s, t) == JR_OK);
    /* No host root for t: the FIFO buffer-root is its only root. */

    j_gc_set_stress(s, true);
    for (int i = 0; i < 60; ++i) {
        JValue arr = j_array_new(s);
        (void)arr;
    }
    CHECK_C(s->tasks.len == 1);
    CHECK_C(s->tasks.root != 0);
    CHECK_C(s->tasks.items[0].tag == JV_TASK);
    CHECK_C(s->tasks.items[0].as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_READY);
    CHECK_C(task_raw(t)->args[0].tag == JV_OBJECT);
    CHECK_C(task_raw(t)->args[0].as.ptr == ex.as.ptr);
    CHECK_C(j_value_is_throwable(task_raw(t)->args[0]));
    CHECK_C(j_throwable_class(s, task_raw(t)->args[0]).as.ptr == base.as.ptr);
    {
        JValue m = j_throwable_message(s, task_raw(t)->args[0]);
        CHECK_C(m.tag == JV_STRING && j_string_len(s, m) == 9);
        CHECK_C(memcmp(j_string_data(s, m), "ready-arg", 9) == 0);
    }

    /* Drive executes the task with its fn/args still intact; the drive root
     * keeps the dequeued task alive during the run. */
    JValue drove = j_task_drive(s);
    CHECK_C(drove.tag == JV_TASK && drove.as.ptr == t.as.ptr);
    CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    CHECK_C(s->tasks.len == 0);
    {
        JValue out = sentinel_value();
        CHECK_C(j_task_result(s, t, &out) == JR_OK);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex.as.ptr);
    }
    j_gc_set_stress(s, false);

    /* The task was terminal and unrooted after drive: collect reclaims it. */
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    (void)mark;
}

/* ---- RN-E-P-GC1(c): rooted terminal tasks keep result/exception families ---- */

static void test_gc1_rooted_terminal(void) {
    /* COMPLETED task whose result is a throwable family. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);

        JValue base = rne_class(s, "GcResErr", j_value_null());
        JValue msg = rne_strz(s, "result-msg");
        JValue cause = j_throwable_new(s, base, rne_strz(s, "res-cause"),
                                       j_value_null());
        JValue res = j_throwable_new(s, base, msg, cause);
        JValue k[1];
        k[0] = res;
        uint32_t code[2];
        code[0] = rne_u(JO_LOAD_CONST, 0);
        code[1] = rne_u(JO_RET, 0);
        JValue fn = rne_fn(s, "resultFamilyFn", 0, 0, k, 1, code, 2);
        JValue t = rne_task_new(s, fn, NULL, 0);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_COMPLETED);

        JValue keep = t;
        j_root_push(s, &keep); /* only the task is rooted */
        const void* res_ptr = res.as.ptr;
        const void* cause_ptr = cause.as.ptr;
        const void* base_ptr = base.as.ptr;

        j_gc_set_stress(s, true);
        for (int i = 0; i < 80; ++i) {
            JValue arr = j_array_new(s);
            j_array_push(s, arr, keep);
            if ((i % 8) == 0) j_gc_collect(s);
        }
        j_gc_set_stress(s, false);
        j_gc_collect(s);

        CHECK_C(j_task_state(s, keep) == JT_COMPLETED);
        JValue out = sentinel_value();
        CHECK_C(j_task_result(s, keep, &out) == JR_OK);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == res_ptr);
        CHECK_C(j_throwable_class(s, out).as.ptr == base_ptr);
        CHECK_C(j_throwable_message(s, out).as.ptr == msg.as.ptr);
        CHECK_C(j_throwable_cause(s, out).as.ptr == cause_ptr);
        {
            JValue m = j_throwable_message(s, out);
            CHECK_C(j_string_len(s, m) == 10);
            CHECK_C(memcmp(j_string_data(s, m), "result-msg", 10) == 0);
        }
        /* await returns the same surviving result handle. */
        out = sentinel_value();
        CHECK_C(j_task_await(s, keep, &out) == JR_OK);
        CHECK_C(out.as.ptr == res_ptr);

        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* FAILED task whose exception is a throwable family. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);

        JValue base = rne_class(s, "GcExcErr", j_value_null());
        JValue msg = rne_strz(s, "exception-msg");
        JValue cause = j_throwable_new(s, base, rne_strz(s, "exc-cause"),
                                       j_value_null());
        JValue ex = j_throwable_new(s, base, msg, cause);
        JValue k[1];
        k[0] = ex;
        uint32_t code[3];
        code[0] = rne_u(JO_LOAD_CONST, 0);
        code[1] = rne_u(JO_THROW, 0);
        code[2] = rne_u(JO_RET, 0);
        JValue fn = rne_fn(s, "exceptionFamilyFn", 0, 0, k, 1, code, 3);
        JValue t = rne_task_new(s, fn, NULL, 0);
        CHECK_C(j_task_start(s, t) == JR_OK);
        CHECK_C(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK_C(j_task_state(s, t) == JT_FAILED);

        JValue keep = t;
        j_root_push(s, &keep); /* only the task is rooted */
        const void* ex_ptr = ex.as.ptr;
        const void* cause_ptr = cause.as.ptr;
        const void* base_ptr = base.as.ptr;

        j_gc_set_stress(s, true);
        for (int i = 0; i < 80; ++i) {
            JValue arr = j_array_new(s);
            j_array_push(s, arr, keep);
            if ((i % 8) == 0) j_gc_collect(s);
        }
        j_gc_set_stress(s, false);
        j_gc_collect(s);

        CHECK_C(j_task_state(s, keep) == JT_FAILED);
        JValue out = sentinel_value();
        CHECK_C(j_task_exception(s, keep, &out) == JR_OK);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == ex_ptr);
        CHECK_C(j_throwable_class(s, out).as.ptr == base_ptr);
        CHECK_C(j_throwable_message(s, out).as.ptr == msg.as.ptr);
        CHECK_C(j_throwable_cause(s, out).as.ptr == cause_ptr);
        {
            JValue m = j_throwable_message(s, out);
            CHECK_C(j_string_len(s, m) == 13);
            CHECK_C(memcmp(j_string_data(s, m), "exception-msg", 13) == 0);
        }
        out = sentinel_value();
        CHECK_C(j_task_await(s, keep, &out) == JR_ERR_UNCAUGHT);
        CHECK_C(out.as.ptr == ex_ptr);

        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
}

/* ---- RN-E-P-GC2: stress across create/start/drive/await with no host root
 *      for the task; FIFO growth past its initial capacity keeps roots ---- */

static JValue make_constant_fn(JState* s, const char* name, double ret) {
    JValue k[1];
    k[0] = j_value_float(ret);
    uint32_t code[2];
    code[0] = rne_u(JO_LOAD_CONST, 0);
    code[1] = rne_u(JO_RET, 0);
    return rne_fn(s, name, 0, 0, k, 1, code, 2);
}

static void test_gc2_stress_cycle(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    g_gc_cls = rne_class(s, "GcStressErr", j_value_null());
    j_root_push(s, &g_gc_cls);

    JValue allocfn = rne_native(s, "allocResult", 0, cb_alloc_task_result);
    JValue k[1];
    k[0] = allocfn;
    uint32_t acode[3];
    acode[0] = rne_u(JO_LOAD_CONST, 0);
    acode[1] = rne_u(JO_CALL, 0);
    acode[2] = rne_u(JO_RET, 0);
    JValue afn = rne_fn(s, "stressTask", 0, 0, k, 1, acode, 3);
    j_root_push(s, &afn);

    JValue simple_fn = make_constant_fn(s, "simpleStressTask", 3.0);
    j_root_push(s, &simple_fn);

    j_gc_set_stress(s, true);
    g_alloc_calls = 0;

    /* (a) create + start + drive under stress; the host never roots the task.
     * The callback allocates (forcing collections) while the task is RUNNING
     * and only the drive root keeps it alive. */
    {
        g_created_ptr = 0;
        JValue t = j_value_null();
        CHECK_C(j_task_new(s, afn, NULL, 0, &t) == JR_OK);
        CHECK_C(j_task_start(s, t) == JR_OK);
        JValue drove = j_task_drive(s);
        CHECK_C(drove.tag == JV_TASK && drove.as.ptr == t.as.ptr);
        CHECK_C(g_alloc_calls == 1);
        CHECK_C(j_task_state(s, t) == JT_COMPLETED);
        JValue out = sentinel_value();
        CHECK_C(j_task_result(s, t, &out) == JR_OK);
        CHECK_C(j_value_is_throwable(out));
        CHECK_C(out.as.ptr == (const void*)g_created_ptr);
        CHECK_C(j_throwable_class(s, out).as.ptr == g_gc_cls.as.ptr);
        {
            JValue m = j_throwable_message(s, out);
            CHECK_C(m.tag == JV_STRING && j_string_len(s, m) == 9);
            CHECK_C(memcmp(j_string_data(s, m), "gc-result", 9) == 0);
        }
    }

    /* (b) create (PENDING) + await (auto-start) under stress; await roots its
     * target while it is dequeued and driven. */
    {
        g_created_ptr = 0;
        JValue t = j_value_null();
        CHECK_C(j_task_new(s, afn, NULL, 0, &t) == JR_OK);
        CHECK_C(j_task_state(s, t) == JT_PENDING);
        JValue out = sentinel_value();
        CHECK_C(j_task_await(s, t, &out) == JR_OK);
        CHECK_C(g_alloc_calls == 2);
        CHECK_C(j_value_is_throwable(out));
        CHECK_C(out.as.ptr == (const void*)g_created_ptr);
        CHECK_C(j_throwable_class(s, out).as.ptr == g_gc_cls.as.ptr);
        {
            JValue m = j_throwable_message(s, out);
            CHECK_C(m.tag == JV_STRING && j_string_len(s, m) == 9);
            CHECK_C(memcmp(j_string_data(s, m), "gc-result", 9) == 0);
        }
        CHECK_C(j_task_state(s, t) == JT_COMPLETED);
    }

    /* (c) FIFO growth across capacity 4 -> 8 with eight STARTED tasks that
     * have no host root at all. Allocations after growth force collections
     * that must follow the reallocated queue buffer. */
    {
        JValue tasks[8];
        for (int i = 0; i < 8; ++i) {
            JValue t = j_value_null();
            CHECK_C(j_task_new(s, simple_fn, NULL, 0, &t) == JR_OK);
            CHECK_C(j_task_start(s, t) == JR_OK);
            tasks[i] = t;
            CHECK_C(s->tasks.len == (size_t)(i + 1));
            CHECK_C(j_task_state(s, t) == JT_READY);
        }
        CHECK_C(s->tasks.len == 8);
        CHECK_C(s->tasks.cap >= 8);
        CHECK_C(s->tasks.root != 0);
        for (int i = 0; i < 8; ++i) {
            CHECK_C(s->tasks.items[i].tag == JV_TASK);
            CHECK_C(s->tasks.items[i].as.ptr == tasks[i].as.ptr);
        }
        /* Force several collections while all eight are only FIFO-rooted. */
        for (int i = 0; i < 30; ++i) {
            JValue arr = j_array_new(s);
            (void)arr;
        }
        CHECK_C(s->tasks.len == 8);
        for (int i = 0; i < 8; ++i) {
            CHECK_C(j_task_state(s, tasks[i]) == JT_READY);
        }
        /* Drive all eight in FIFO order; each executed task is terminal. */
        for (int i = 0; i < 8; ++i) {
            JValue drove = j_task_drive(s);
            CHECK_C(drove.tag == JV_TASK);
            CHECK_C(drove.as.ptr == tasks[i].as.ptr);
            CHECK_C(j_task_state(s, tasks[i]) == JT_COMPLETED);
            CHECK_C(s->tasks.len == (size_t)(7 - i));
            JValue r = sentinel_value();
            CHECK_C(j_task_result(s, tasks[i], &r) == JR_OK);
            CHECK_C(r.tag == JV_FLOAT && r.as.f == 3.0);
        }
        CHECK_C(j_task_drive(s).tag == JV_NULL);
        CHECK_C(s->tasks.len == 0);
    }

    j_gc_set_stress(s, false);
    j_root_restore(s, mark);
    g_gc_cls = j_value_null();
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    g_created_ptr = 0;
}

/* ---- RN-E-P-GC3: task<->fn cycle reclaim and idempotent repeated collect ---- */

static void test_gc3_cycle(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rne_class(s, "GcCycleTaskErr", j_value_null());
    JValue msg = rne_strz(s, "cycle-arg-msg");
    JValue arg = j_throwable_new(s, base, msg, j_value_null());
    JValue k[1];
    k[0] = j_value_null(); /* constant slot that will close the cycle */
    uint32_t idcode[2];
    idcode[0] = rne_u(JO_LOAD_LOCAL, 0);
    idcode[1] = rne_u(JO_RET, 0);
    JValue fn = rne_fn(s, "cycleTaskFn", 1, 1, k, 1, idcode, 2);
    JValue args[1];
    args[0] = arg;
    JValue t = rne_task_new(s, fn, args, 1);

    /* Before start, with no active run: fn.constants[0] = task handle closes
     * the cycle task -> fn -> constants[0] -> task (contract GC3). */
    j_vm_function_set_const(s, fn, 0, t);
    CHECK_C(j_vm_function_const_at(s, fn, 0).tag == JV_TASK);
    CHECK_C(j_vm_function_const_at(s, fn, 0).as.ptr == t.as.ptr);
    CHECK_C(task_raw(t)->argc == 1);
    CHECK_C(task_raw(t)->args[0].as.ptr == arg.as.ptr);

    /* Root the task temporarily: repeated collects must keep the cyclic
     * family and the task's args (which hang off the cycle) alive. */
    JValue keep = t;
    j_root_push(s, &keep);
    const void* fn_ptr = fn.as.ptr;
    const void* arg_ptr = arg.as.ptr;
    for (int i = 0; i < 6; ++i) {
        j_gc_collect(s);
        CHECK_C(j_task_state(s, keep) == JT_PENDING);
        CHECK_C(task_raw(keep)->fn == (JBytecodeFunction*)fn_ptr);
        CHECK_C(task_raw(keep)->args[0].tag == JV_OBJECT);
        CHECK_C(task_raw(keep)->args[0].as.ptr == arg_ptr);
        CHECK_C(j_vm_function_const_at(s, fn, 0).as.ptr == keep.as.ptr);
        CHECK_C(j_throwable_class(s, task_raw(keep)->args[0]).as.ptr ==
                base.as.ptr);
        {
            JValue m = j_throwable_message(s, task_raw(keep)->args[0]);
            CHECK_C(j_string_len(s, m) == 13);
            CHECK_C(memcmp(j_string_data(s, m), "cycle-arg-msg", 13) == 0);
        }
    }

    /* Drop the external root: the unreachable task<->fn cycle (plus its args
     * family) is reclaimed; repeated collect stays idempotent at zero. */
    j_root_restore(s, mark);
    for (int i = 0; i < 6; ++i) {
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }
    j_rt_free(s);
}

/* ---- RN-E-P-GC4: 5000-round churn + destroy / j_rt_free ---- */

static void test_gc4_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = rne_class(s, "GcChurnTaskErr", j_value_null());
    j_root_push(s, &cls);
    uint32_t idcode[2];
    idcode[0] = rne_u(JO_LOAD_LOCAL, 0);
    idcode[1] = rne_u(JO_RET, 0);
    JValue fn = rne_fn(s, "churnTaskFn", 1, 1, NULL, 0, idcode, 2);
    j_root_push(s, &fn);
    const size_t baseline = j_gc_object_count(s);

    for (int i = 0; i < 5000; ++i) {
        if (i == 4900) j_gc_set_stress(s, true);
        JValue msg;
        CHECK(j_string_new(s, "churn-msg", 9, &msg) == JR_OK);
        JValue arg = j_throwable_new(s, cls, msg, j_value_null());
        JValue args[1];
        args[0] = arg;
        JValue t;
        t = j_value_null();
        CHECK(j_task_new(s, fn, args, 1, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        JValue drove = j_task_drive(s);
        CHECK(drove.tag == JV_TASK && drove.as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        JValue out = sentinel_value();
        CHECK(j_task_result(s, t, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == arg.as.ptr);
        /* No root remains: task, copied args buffer, arg throwable and its
         * message must all be reclaimed by the next collection. */
        j_gc_collect(s);
        if (j_gc_object_count(s) != baseline) {
            fprintf(stderr, "churn leak at round %d: count=%zu baseline=%zu\n",
                    i, j_gc_object_count(s), baseline);
            CHECK(false);
        }
        g_checks++;
    }
    j_gc_set_stress(s, false);
    CHECK_C(s->tasks.len == 0);
    CHECK_C(s->tasks.root != 0); /* FIFO buffer-root was registered */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);

    /* Destroy path: free a runtime that still owns task objects (with copied
     * args buffers) and a non-empty ready FIFO, without any collection first.
     * Exercises OBJ_TASK destructor free(args) and j_rt_free(tasks.items). */
    {
        JState* s2 = j_rt_new();
        CHECK(s2 != NULL);
        JValue c2 = rne_class(s2, "FreeTaskErr", j_value_null());
        JValue arg2 = j_throwable_new(s2, c2, rne_strz(s2, "free-me"),
                                      j_value_null());
        uint32_t c2code[2];
        c2code[0] = rne_u(JO_LOAD_LOCAL, 0);
        c2code[1] = rne_u(JO_RET, 0);
        JValue fn2 = rne_fn(s2, "freeTaskFn", 1, 1, NULL, 0, c2code, 2);
        JValue args2[1];
        args2[0] = arg2;
        JValue t2 = rne_task_new(s2, fn2, args2, 1);
        JValue t3 = rne_task_new(s2, fn2, args2, 1);
        JValue t4 = rne_task_new(s2, fn2, args2, 1);
        CHECK(j_task_start(s2, t2) == JR_OK); /* READY, in the FIFO */
        CHECK(j_task_start(s2, t3) == JR_OK);
        CHECK(j_task_cancel(s2, t3) == JR_OK); /* CANCELLED, args still held */
        CHECK(j_task_state(s2, t4) == JT_PENDING); /* PENDING, args held */
        CHECK(j_task_start(s2, t4) == JR_OK);
        CHECK(j_task_drive(s2).as.ptr == t2.as.ptr); /* COMPLETED in list */
        /* t3 (CANCELLED), t4 still READY in FIFO: queue buffer non-empty. */
        CHECK(s2->tasks.len == 1);
        CHECK(s2->tasks.items != NULL);
        j_rt_free(s2); /* must free args buffers and tasks.items cleanly */
    }
    printf("churn: 5000 rounds OK\n");
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_gc1_rooted_pending();
    test_gc1_ready_unrooted();
    test_gc1_rooted_terminal();
    test_gc2_stress_cycle();
    test_gc3_cycle();
    test_gc4_churn();
    return rne_report("test_rne_gc");
}
