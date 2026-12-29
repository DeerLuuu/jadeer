/* t5 independent runtime checks for async v1.
 *
 * This file is written from docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md
 * (sections 4-7 and the R-ASY / G-ASY / MIG matrices), independently of
 * runtime-native/tests/test_async_event_loop.c.  It only uses the frozen
 * layout counters / helper constructors / GC API and never touches production
 * code.
 *
 * Build (Windows x64, from a VS developer prompt / after vcvars64.bat):
 *   cl /nologo /W4 /std:c11 /utf-8 ^
 *      /I runtime-native/include /I runtime-native/src ^
 *      runtime-native/tests/async-independent/t5_async_runtime_independent.c ^
 *      /link build/Release/jadeer_rt.lib
 * or run scripts/t5-async-independent-verify.ps1, which does this for you.
 */
#include "jadeer_rt.h"
#include "runtime_internal.h"
#include "host_builtins.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <fcntl.h>
#include <io.h>
static uint64_t t5_wall_ms(void) { return (uint64_t)GetTickCount64(); }
#else
#include <time.h>
static uint64_t t5_wall_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}
#endif

static unsigned g_checks = 0;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "T5-CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, \
                    #cond);                                                   \
            exit(1);                                                          \
        }                                                                     \
        g_checks++;                                                           \
    } while (0)

/* ---- frozen v1 layout anchors (independent restatement) ---- */
_Static_assert(sizeof(JTask) == 200, "JTask sizeof 200");
_Static_assert(offsetof(JTask, kind) == 176, "JTask.kind @176");
_Static_assert(offsetof(JTask, timer_deadline) == 184, "JTask.timer_deadline @184");
_Static_assert(offsetof(JTask, timer_seq) == 192, "JTask.timer_seq @192");
_Static_assert(JT_TIMED == 7, "JT_TIMED == 7");
_Static_assert(JT_PENDING == 0 && JT_READY == 1 && JT_RUNNING == 2 &&
                   JT_COMPLETED == 3 && JT_FAILED == 4 && JT_CANCELLED == 5 &&
                   JT_WAITING == 6,
               "old task state values unchanged");
_Static_assert(JTASK_BYTECODE == 0 && JTASK_IMMEDIATE == 1 &&
                   JTASK_TIMER == 2,
               "JTaskKind values");
_Static_assert(J_HOST_BUILTIN_COUNT == 152u && J_HOST_REGISTRY_SLOTS == 161u,
               "async rows appended only");
_Static_assert(J_HOST_CAP_ASYNC == (1u << 13), "J_HOST_CAP_ASYNC bit");
_Static_assert(sizeof(JValue) == 16 && sizeof(JTaskSnapshot) == 152 &&
                   sizeof(JVm) == 240,
               "existing layouts unchanged");

static JTask* raw_task(JValue task) {
    CHECK(task.tag == JV_TASK);
    CHECK(task.as.ptr != NULL);
    return (JTask*)task.as.ptr;
}

/* T5-R-01: layout anchors at runtime + the four appended host builtin rows. */
static void test_layout_and_host_rows(void) {
    static const char* const names[4] = {
        "async.new_task", "async.try_start", "async.sleep", "async.yield_now"
    };
    static const size_t arity[4] = {1, 1, 1, 0};
    static const bool variadic[4] = {true, false, false, false};
    size_t i;

    CHECK(sizeof(JTask) == 200);
    CHECK(offsetof(JTask, kind) == 176);
    CHECK(offsetof(JTask, timer_deadline) == 184);
    CHECK(offsetof(JTask, timer_seq) == 192);
    CHECK(JT_TIMED == 7);
    CHECK(J_HOST_BUILTIN_COUNT == 152u);
    CHECK(J_HOST_REGISTRY_SLOTS == 161u);
    CHECK(J_HOST_CAP_ASYNC == (1u << 13));

    for (i = 0; i < 4; ++i) {
        const JHostBuiltinDesc* d = &j_host_core_table[148u + i];
        CHECK(d->id == (uint32_t)(149u + i));
        CHECK(strcmp(d->name, names[i]) == 0);
        CHECK(d->arity == arity[i]);
        CHECK(d->variadic == variadic[i]);
        CHECK(d->caps == J_HOST_CAP_ASYNC);
    }
    /* Old rows on both sides of the append boundary are still the frozen ones. */
    CHECK(j_host_core_table[0].id == 1u);
    CHECK(strcmp(j_host_core_table[0].name, "fs.read_text") == 0);
    CHECK(j_host_core_table[0].arity == 1u && !j_host_core_table[0].variadic);
    CHECK(j_host_core_table[0].caps == J_HOST_CAP_FS);
    CHECK(j_host_core_table[147].id == 148u);
    CHECK(strcmp(j_host_core_table[147].name, "random.shuffle") == 0);
    CHECK(j_host_core_table[147].arity == 1u && !j_host_core_table[147].variadic);
    CHECK(j_host_core_table[147].caps == J_HOST_CAP_RANDOM);
    printf("T5-R-01 layout + appended host builtin rows: OK\n");
}

/* T5-R-02: timer queue order is (deadline, seq); the virtual clock only jumps
 * when the ready FIFO is empty; a 30 s virtual sleep costs no real time. */
static void test_timer_queue_and_virtual_clock(void) {
    JState* s = j_rt_new();
    JValue t30, t10a, t10b, t0, out;
    JValue drove;
    uint64_t before, elapsed;
    JTask* raw;

    CHECK(s != NULL);
    CHECK(s->async.now_ms == 0);
    CHECK(j_async_task_new_timer(s, 30, &t30) == JR_OK);
    CHECK(j_async_task_new_timer(s, 10, &t10a) == JR_OK);
    CHECK(j_async_task_new_timer(s, 10, &t10b) == JR_OK);
    CHECK(j_async_task_new_timer(s, 0, &t0) == JR_OK);

    CHECK(s->async.timer_len == 4);
    CHECK(s->async.now_ms == 0); /* creation never advances the clock */
    CHECK(s->async.timer_deadlines[0] == 0);
    CHECK(s->async.timer_deadlines[1] == 10);
    CHECK(s->async.timer_deadlines[2] == 10);
    CHECK(s->async.timer_deadlines[3] == 30);
    CHECK(s->async.timer_seqs[1] < s->async.timer_seqs[2]); /* tie -> creation */
    CHECK(s->async.timer_seqs[3] < s->async.timer_seqs[0]); /* 30 ms was created first */
    CHECK(s->async.timer_items[0].as.ptr == t0.as.ptr);
    CHECK(s->async.timer_items[1].as.ptr == t10a.as.ptr);
    CHECK(s->async.timer_items[2].as.ptr == t10b.as.ptr);
    CHECK(s->async.timer_items[3].as.ptr == t30.as.ptr);

    raw = raw_task(t30);
    CHECK(raw->kind == JTASK_TIMER);
    CHECK(raw->state == JT_TIMED);
    CHECK(raw->fn == NULL && raw->snap == NULL);
    CHECK(raw->timer_deadline == 30 && raw->timer_seq > 0);
    CHECK(raw->timer_seq == s->async.timer_seqs[3]);
    CHECK(j_task_state(s, t0) == JT_TIMED);
    CHECK(j_task_state(s, t30) == JT_TIMED);

    /* TIMED is not startable and j_task_drive never promotes timers. */
    CHECK(j_task_start(s, t30) == JR_ERR_BAD_STATE);
    CHECK(s->async.timer_len == 4 && s->async.now_ms == 0);
    drove = j_task_drive(s);
    CHECK(drove.tag == JV_NULL);
    CHECK(s->async.now_ms == 0 && s->async.timer_len == 4);
    CHECK(j_task_state(s, t0) == JT_TIMED);

    before = t5_wall_ms();
    out = j_value_null();
    CHECK(j_task_await(s, t30, &out) == JR_OK);
    elapsed = t5_wall_ms() - before;
    CHECK(out.tag == JV_NULL);
    CHECK(s->async.now_ms == 30);
    CHECK(s->async.timer_len == 0);
    CHECK(s->tasks.len == 0);
    CHECK(elapsed < 3000);

    /* All earlier timers were promoted and completed on the way. */
    CHECK(j_task_state(s, t0) == JT_COMPLETED);
    CHECK(j_task_state(s, t10a) == JT_COMPLETED);
    CHECK(j_task_state(s, t10b) == JT_COMPLETED);
    CHECK(j_task_state(s, t30) == JT_COMPLETED);
    CHECK(j_task_result(s, t30, &out) == JR_OK && out.tag == JV_NULL);
    /* Re-await of a completed helper task is immediate and idempotent. */
    out = j_value_null();
    CHECK(j_task_await(s, t30, &out) == JR_OK && out.tag == JV_NULL);
    CHECK(s->async.now_ms == 30);

    j_rt_free(s);
    printf("T5-R-02 timer (deadline,seq) order + virtual clock (30 s << 3 s wall): OK\n");
}

/* T5-R-03: cancelling TIMED tasks removes them from the queue; the clock then
 * jumps straight to the next live deadline; awaiting a cancelled task is
 * JR_ERR_CANCELLED and does not advance time. */
static void test_timer_cancel(void) {
    JState* s = j_rt_new();
    JValue t10, t25, t50, out;
    JValue sentinel;

    CHECK(j_async_task_new_timer(s, 10, &t10) == JR_OK);
    CHECK(j_async_task_new_timer(s, 25, &t25) == JR_OK);
    CHECK(j_async_task_new_timer(s, 50, &t50) == JR_OK);
    CHECK(s->async.timer_len == 3);

    CHECK(j_task_cancel(s, t10) == JR_OK);
    CHECK(j_task_state(s, t10) == JT_CANCELLED);
    CHECK(s->async.timer_len == 2);
    CHECK(j_task_cancel(s, t25) == JR_OK);
    CHECK(j_task_state(s, t25) == JT_CANCELLED);
    CHECK(s->async.timer_len == 1);
    CHECK(s->async.timer_items[0].as.ptr == t50.as.ptr);

    /* Awaiting the terminal cancelled task is immediate and advances nothing. */
    sentinel = j_value_null();
    CHECK(j_task_await(s, t10, &sentinel) == JR_ERR_CANCELLED);
    CHECK(sentinel.tag == JV_NULL);
    CHECK(s->async.now_ms == 0);
    CHECK(s->async.timer_len == 1);

    /* Cancelled deadlines 10/25 are skipped: now jumps from 0 straight to 50. */
    out = j_value_null();
    CHECK(j_task_await(s, t50, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(s->async.now_ms == 50);
    CHECK(s->async.timer_len == 0);
    CHECK(j_task_state(s, t10) == JT_CANCELLED);
    CHECK(j_task_state(s, t25) == JT_CANCELLED);
    CHECK(j_task_state(s, t50) == JT_COMPLETED);
    /* Cancelled tasks never resurrect. */
    j_gc_collect(s);
    CHECK(s->async.timer_len == 0);
    CHECK(j_task_state(s, t10) == JT_CANCELLED);
    j_rt_free(s);
    printf("T5-R-03 cancel TIMED removes from queue; clock skips cancelled deadlines: OK\n");
}

/* T5-R-04: immediate helper task lifecycle: PENDING -> READY -> zero-step
 * COMPLETED, result null, no VM, no clock movement. */
static void test_immediate_helper(void) {
    JState* s = j_rt_new();
    JValue y, out;
    JValue drove;
    JTask* raw;

    CHECK(j_async_task_new_immediate(s, &y) == JR_OK);
    raw = raw_task(y);
    CHECK(raw->kind == JTASK_IMMEDIATE);
    CHECK(raw->state == JT_PENDING);
    CHECK(raw->fn == NULL && raw->snap == NULL);
    CHECK(raw->timer_deadline == 0 && raw->timer_seq == 0);
    CHECK(j_task_state(s, y) == JT_PENDING);
    CHECK(j_task_drive(s).tag == JV_NULL); /* not started -> not in FIFO */
    CHECK(j_task_start(s, y) == JR_OK);
    CHECK(j_task_state(s, y) == JT_READY);
    drove = j_task_drive(s);
    CHECK(drove.tag == JV_TASK && drove.as.ptr == y.as.ptr);
    CHECK(j_task_state(s, y) == JT_COMPLETED);
    CHECK(s->async.now_ms == 0);
    CHECK(j_task_result(s, y, &out) == JR_OK && out.tag == JV_NULL);
    out = j_value_null();
    CHECK(j_task_await(s, y, &out) == JR_OK && out.tag == JV_NULL);
    /* Await of a PENDING immediate auto-starts it. */
    {
        JValue z;
        JValue zo = j_value_null();
        CHECK(j_async_task_new_immediate(s, &z) == JR_OK);
        CHECK(j_task_await(s, z, &zo) == JR_OK && zo.tag == JV_NULL);
        CHECK(j_task_state(s, z) == JT_COMPLETED);
    }
    j_rt_free(s);
    printf("T5-R-04 immediate helper zero-step lifecycle: OK\n");
}

/* T5-G-01: timer array growth beyond 4 keeps the buffer root in sync and all
 * TIMED tasks alive under GC stress; after the loop drains, memory returns to
 * the baseline object count (no leak). */
static void test_timer_gc_roots(void) {
    enum { N = 20 };
    JState* s = j_rt_new();
    JValue timers[N];
    JValue out = j_value_null();
    size_t base;
    size_t live;
    int i;
    int max_i = 0;
    uint64_t max_d = 0;

    CHECK(s != NULL);
    j_gc_collect(s);
    base = j_gc_object_count(s);

    for (i = 0; i < N; ++i) {
        uint64_t d = (uint64_t)((i * 7) % N) + 1u; /* 1..20, unique */
        CHECK(j_async_task_new_timer(s, d, &timers[i]) == JR_OK);
        if (d > max_d) {
            max_d = d;
            max_i = i;
        }
        CHECK(s->async.timer_len == (size_t)(i + 1));
        CHECK(s->async.timer_root != 0);
        CHECK(s->buffers[s->async.timer_root - 1].base == &s->async.timer_items);
        CHECK(s->buffers[s->async.timer_root - 1].count == s->async.timer_len);
        CHECK(s->buffers[s->async.timer_root - 1].owner == NULL);
    }
    CHECK(s->async.timer_len == N);
    for (i = 1; i < N; ++i) {
        CHECK(s->async.timer_deadlines[i - 1] <= s->async.timer_deadlines[i]);
        CHECK(s->async.timer_items[i].tag == JV_TASK);
    }
    CHECK(s->async.timer_deadlines[N - 1] == max_d);

    /* Churn allocations under stress: only the timer queue roots these tasks. */
    j_gc_set_stress(s, true);
    for (i = 0; i < 60; ++i) {
        JValue junk;
        CHECK(j_string_new(s, "t5-junk", 7, &junk) == JR_OK);
        (void)junk;
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);
    for (i = 0; i < N; ++i) CHECK(j_task_state(s, timers[i]) == JT_TIMED);
    live = j_gc_object_count(s);
    CHECK(live > base);
    CHECK(s->async.timer_len == N);

    /* Awaiting the latest deadline runs every earlier timer too. */
    j_gc_set_stress(s, true);
    CHECK(j_task_await(s, timers[max_i], &out) == JR_OK);
    j_gc_set_stress(s, false);
    CHECK(out.tag == JV_NULL);
    CHECK(s->async.now_ms == max_d);
    CHECK(s->async.timer_len == 0);
    CHECK(s->tasks.len == 0);
    CHECK(s->buffers[s->async.timer_root - 1].count == 0);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == base); /* all timers reclaimed */
    j_rt_free(s);
    printf("T5-G-01 timer roots under GC stress + growth past 4 + no leak: OK\n");
}

/* T5-G-02: repeated immediate/timer/cancel churn under GC stress returns to
 * the baseline object count and leaves the ready FIFO / timer queue empty. */
static void test_churn_under_stress(void) {
    JState* s = j_rt_new();
    size_t base;
    int round;

    CHECK(s != NULL);
    j_gc_collect(s);
    base = j_gc_object_count(s);
    j_gc_set_stress(s, true);
    for (round = 0; round < 40; ++round) {
        JValue y, t, c, out;
        CHECK(j_async_task_new_immediate(s, &y) == JR_OK);
        out = j_value_null();
        CHECK(j_task_await(s, y, &out) == JR_OK && out.tag == JV_NULL);

        CHECK(j_async_task_new_timer(s, (uint64_t)(round % 7), &t) == JR_OK);
        out = j_value_null();
        CHECK(j_task_await(s, t, &out) == JR_OK && out.tag == JV_NULL);

        CHECK(j_async_task_new_timer(s, 3, &c) == JR_OK);
        CHECK(j_task_cancel(s, c) == JR_OK);
        CHECK(j_task_state(s, c) == JT_CANCELLED);
        CHECK(s->async.timer_len == 0);
        {
            JValue junk;
            CHECK(j_string_new(s, "t5-churn", 8, &junk) == JR_OK);
            (void)junk;
        }
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);
    CHECK(s->async.timer_len == 0);
    CHECK(s->tasks.len == 0);
    CHECK(j_gc_object_count(s) == base);
    {
        uint64_t expected_now = 0;
        int r;
        for (r = 0; r < 40; ++r) expected_now += (uint64_t)(r % 7);
        CHECK(s->async.now_ms == expected_now); /* cancelled 3 ms timers add 0 */
    }
    j_rt_free(s);
    printf("T5-G-02 40-round immediate/timer/cancel churn under GC stress: OK\n");
}

/* T5-G-03 (argv mode): load a compiled async program and run it through
 * j_async_run_main, optionally with j_gc_set_stress(true) for the whole run
 * (contract G-ASY-01: coroutine main + spawn + sleep + yield_now + finally
 * across await + repeated spawn TypeError + drain under stress, output
 * correct, no crash, object count back at the baseline).
 *
 *   usage: t5_async_runtime_independent.exe <program.jbc> [stress]
 *
 * The program's own stdout is passed through unchanged; one summary line goes
 * to stderr.  Exit 0 = JR_OK and (for stress) after == base object count.
 * scripts/t5-async-independent-verify.py drives this with t5_gc_churn.jbc.
 */
static int run_compiled_program(const char* path, bool stress) {
    JState* s = j_rt_new();
    JValue module = j_value_null();
    JValue name;
    JValue entry;
    JValue out = j_value_null();
    JResult rc;
    size_t base;
    size_t after;

    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_root_push(s, &module);
    rc = j_bc_load_file(s, path, strlen(path), &module);
    if (rc != JR_OK) {
        fprintf(stderr, "T5-G-03 load failed rc=%d path=%s\n", (int)rc, path);
        j_rt_free(s);
        return 3;
    }
    rc = j_string_new(s, "main", 4, &name);
    if (rc != JR_OK) {
        j_rt_free(s);
        return 3;
    }
    entry = j_vm_module_find_function(s, module, name);
    if (entry.tag == JV_NULL) {
        fprintf(stderr, "T5-G-03 no 'main' function in %s\n", path);
        j_rt_free(s);
        return 4;
    }
    j_root_push(s, &entry);
    j_vm_set_limits(s, UINT64_MAX, SIZE_MAX, SIZE_MAX);
    j_gc_collect(s);
    base = j_gc_object_count(s);
    if (stress) j_gc_set_stress(s, true);
    rc = j_async_run_main(s, entry, NULL, 0, &out);
    if (stress) j_gc_set_stress(s, false);
    if (rc != JR_OK) {
        fprintf(stderr, "T5-G-03 run failed rc=%d mode=%s\n", (int)rc,
                stress ? "stress" : "plain");
        j_rt_free(s);
        return 5;
    }
    j_gc_collect(s);
    after = j_gc_object_count(s);
    fprintf(stderr,
            "T5-G-03 mode=%s rc=OK base_objects=%zu after_collect=%zu leaked=%zu "
            "timer_len=%zu ready_len=%zu loop_active=%d\n",
            stress ? "stress" : "plain", base, after,
            after > base ? after - base : 0, s->async.timer_len, s->tasks.len,
            s->async.loop_active ? 1 : 0);
    rc = (after == base) ? JR_OK : JR_ERR_BAD_STATE;
    j_rt_free(s);
    return (rc == JR_OK) ? 0 : 6;
}

int main(int argc, char** argv) {
    if (argc >= 2) {
#if defined(_WIN32)
        /* match jadeer-vm: program stdout bytes pass through untranslated */
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        return run_compiled_program(argv[1],
                                    argc >= 3 && strcmp(argv[2], "stress") == 0);
    }
    test_layout_and_host_rows();
    test_timer_queue_and_virtual_clock();
    test_timer_cancel();
    test_immediate_helper();
    test_timer_gc_roots();
    test_churn_under_stress();
    printf("t5 independent async runtime: all %u checks passed\n", g_checks);
    return 0;
}
