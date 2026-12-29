/* Self-tests for RN-F: suspending JTasks (JO_AWAIT/JO_YIELD), VM frame
 * snapshot/restore, waiter FIFO wake-up, exceptions/finally across
 * suspensions, cancellation/deadlock/limits and GC roots.
 *
 * Contract: docs/RUNTIME_NATIVE_SUSPEND_CONTRACT.md (frozen round 1). */
#include <stddef.h>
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
#include "../src/runtime_internal.h"

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                        \
            exit(1);                                                   \
        }                                                              \
    } while (0)

#if defined(_WIN32)
#include <process.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#endif

/* ---- White-box assertions for the frozen RN-F layouts ---- */

_Static_assert(JR_ERR_DEADLOCK == 14, "RN-F JResult value appended");
_Static_assert(JT_PENDING == 0 && JT_READY == 1 && JT_RUNNING == 2 &&
                   JT_COMPLETED == 3 && JT_FAILED == 4 && JT_CANCELLED == 5 &&
                   JT_WAITING == 6 && JT_TIMED == 7,
               "JTaskState values (RN-F appends WAITING; async v1 appends TIMED)");
_Static_assert(JO_AWAIT == 0x17 && JO_YIELD == 0x18,
               "RN-F opcode values appended");
_Static_assert(JTRK_NONE == 0 && JTRK_RESULT == 1 && JTRK_THROW == 2 &&
                   JTRK_ERROR == 3,
               "JTaskResumeKind values");
_Static_assert(sizeof(JTaskSnapshot) == 152, "JTaskSnapshot size on x64");
_Static_assert(offsetof(JTaskSnapshot, stack) == 0 &&
                   offsetof(JTaskSnapshot, stack_len) == 8 &&
                   offsetof(JTaskSnapshot, stack_cap) == 16 &&
                   offsetof(JTaskSnapshot, frames) == 24 &&
                   offsetof(JTaskSnapshot, frame_len) == 32 &&
                   offsetof(JTaskSnapshot, frame_cap) == 40 &&
                   offsetof(JTaskSnapshot, pending_ex) == 48 &&
                   offsetof(JTaskSnapshot, pending_ret) == 56 &&
                   offsetof(JTaskSnapshot, scan_frame) == 64 &&
                   offsetof(JTaskSnapshot, scan_entry) == 72 &&
                   offsetof(JTaskSnapshot, scan_ip) == 80 &&
                   offsetof(JTaskSnapshot, stack_root) == 88 &&
                   offsetof(JTaskSnapshot, ex_root) == 96 &&
                   offsetof(JTaskSnapshot, ret_root) == 104,
               "JTaskSnapshot offsets");
_Static_assert(sizeof(JTask) == 200,
               "JTask size on x64 (async v1: RN-F 176 + kind/deadline/seq)");
_Static_assert(offsetof(JTask, fn) == 24 && offsetof(JTask, args) == 32 &&
                   offsetof(JTask, argc) == 40 &&
                   offsetof(JTask, state) == 48 &&
                   offsetof(JTask, result) == 56 &&
                   offsetof(JTask, exception) == 72 &&
                   offsetof(JTask, error) == 88 &&
                   offsetof(JTask, snap) == 96 &&
                   offsetof(JTask, wait_target) == 104 &&
                   offsetof(JTask, waiters) == 120 &&
                   offsetof(JTask, waiter_len) == 128 &&
                   offsetof(JTask, waiter_cap) == 136 &&
                   offsetof(JTask, waiter_root) == 144 &&
                   offsetof(JTask, resume_value) == 152 &&
                   offsetof(JTask, resume_error) == 168 &&
                   offsetof(JTask, resume_kind) == 172 &&
                   offsetof(JTask, kind) == 176 &&
                   offsetof(JTask, timer_deadline) == 184 &&
                   offsetof(JTask, timer_seq) == 192,
               "JTask RN-F offsets + async v1 appended fields");
_Static_assert(sizeof(JVm) == 240, "JVm size on x64 (RN-F + Exceptions v1 E-05)");
_Static_assert(offsetof(JVm, scan_ip) == 184 && offsetof(JVm, owner) == 192,
               "JVm.owner appended at 192");
_Static_assert(sizeof(JVmFrame) == 24, "JVmFrame unchanged");
_Static_assert(sizeof(JValue) == 16, "JValue unchanged");

/* ---- Small builders ---- */

static uint32_t U(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue mkstr(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue mkfn(JState* s, const char* name, size_t arity, size_t locals,
                   const JValue* constants, size_t nconst,
                   const uint32_t* code, size_t code_len) {
    JValue nm = mkstr(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, locals, constants, nconst, code,
                            code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static JValue mknative(JState* s, const char* name, size_t arity,
                       JNativeFn fn) {
    JValue nm = mkstr(s, name);
    return j_function_new(s, nm, arity, false, fn);
}

static JValue mkclass(JState* s, const char* name, JValue base) {
    JValue nm = mkstr(s, name);
    return j_class_new(s, nm, base, NULL, 0);
}

static JValue mkthrow(JState* s, JValue cls, const char* msg, JValue cause) {
    JValue message = j_value_null();
    if (msg != NULL) message = mkstr(s, msg);
    return j_throwable_new(s, cls, message, cause);
}

static JVmExEntry mke(uint32_t start, uint32_t end, uint32_t handler,
                      uint32_t kind, uint32_t cls_const) {
    JVmExEntry e;
    e.start = start;
    e.end = end;
    e.handler = handler;
    e.kind = kind;
    e.cls_const = cls_const;
    return e;
}

static void check_error(JState* s, JResult code, JValue fn, size_t ip,
                        uint32_t line) {
    JVmErrorInfo e;
    j_vm_last_error(s, &e);
    CHECK(e.code == code);
    if (fn.tag == JV_NULL) {
        CHECK(e.fn.tag == JV_NULL);
    } else {
        CHECK(e.fn.tag == fn.tag && e.fn.as.ptr == fn.as.ptr);
    }
    CHECK(e.ip == ip);
    CHECK(e.line == line);
}

static JTask* task_raw(JValue t) {
    CHECK(t.tag == JV_TASK && t.as.ptr != NULL);
    CHECK(((JGcObject*)t.as.ptr)->kind == OBJ_TASK);
    return (JTask*)t.as.ptr;
}

/* ---- Observable native callbacks and globals ---- */

static char g_log[512];
static size_t g_log_len;

static void log_reset(void) {
    g_log_len = 0;
    g_log[0] = '\0';
}

static void log_append(char c) {
    if (g_log_len + 1 < sizeof g_log) {
        g_log[g_log_len++] = c;
        g_log[g_log_len] = '\0';
    }
}

static JResult native_log(JState* s, const JValue* args, size_t argc,
                          JValue* out) {
    CHECK(argc == 1);
    CHECK(args[0].tag == JV_STRING);
    const char* data = j_string_data(s, args[0]);
    log_append(data[0]);
    *out = args[0];
    return JR_OK;
}

/* Task handles reachable from bytecode without embedding them in constants or
 * locals (so a waiting task's snapshot holds no reference to its target). */
static JValue g_handles[8];

static JResult native_get_handle(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)s;
    CHECK(argc == 1);
    CHECK(args[0].tag == JV_FLOAT);
    int idx = (int)args[0].as.f;
    CHECK(idx >= 0 && idx < 8);
    *out = g_handles[idx];
    return JR_OK;
}

static uint64_t g_steps_seen;
static int g_probe_hits;

static JResult native_step_probe(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args;
    (void)argc;
    g_steps_seen = s->vm.steps_left;
    g_probe_hits++;
    *out = j_value_null();
    return JR_OK;
}

/* Records the live VM buffer pointers just before a suspension (zero-copy
 * white-box observation). */
static JValue* g_obs_stack;
static JVmFrame* g_obs_frames;
static JValue* g_obs_ex;
static JValue* g_obs_ret;
static size_t g_obs_stack_len;
static size_t g_obs_frame_len;

static JResult native_snap_probe(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args;
    (void)argc;
    g_obs_stack = s->vm.stack;
    g_obs_frames = s->vm.frames;
    g_obs_ex = s->vm.pending_ex;
    g_obs_ret = s->vm.pending_ret;
    g_obs_stack_len = s->vm.stack_len;
    g_obs_frame_len = s->vm.frame_len;
    *out = j_value_null();
    return JR_OK;
}

/* Records the state of a host-named task from inside a running task. */
static JValue g_watched;
static JTaskState g_watched_state;
static int g_watched_hits;

static JResult native_watch_state(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    g_watched_state = j_task_state(s, g_watched);
    g_watched_hits++;
    *out = j_value_null();
    return JR_OK;
}

/* Allocates a fresh string at run time so it is reachable only through the
 * task's locals/operands/snapshot (never through a constant pool). */
static const char* g_make_text = "snapshot-kept";
static JResult native_make_string(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    CHECK(j_string_new(s, g_make_text, strlen(g_make_text), out) == JR_OK);
    return JR_OK;
}

/* Allocates a throwaway object so stress collections fire mid-slice. */
static JResult native_alloc_junk(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args;
    (void)argc;
    JValue junk;
    CHECK(j_string_new(s, "junk-alloc", 10, &junk) == JR_OK);
    (void)junk;
    *out = j_value_null();
    return JR_OK;
}

static JValue g_throw_value;

static JResult native_throw(JState* s, const JValue* args, size_t argc,
                            JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = g_throw_value;
    return JR_ERR_THROWN;
}

/* Host-global cancel target: lets a running task cancel a WAITING sibling. */
static JValue g_cancel_target;
static JResult g_cancel_rc;

static JResult native_cancel_target(JState* s, const JValue* args,
                                    size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    log_append('c');
    g_cancel_rc = j_task_cancel(s, g_cancel_target);
    *out = j_value_bool(g_cancel_rc == JR_OK);
    return JR_OK;
}

static JValue g_cancel_self;

static JResult native_cancel_self(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    g_cancel_rc = j_task_cancel(s, g_cancel_self);
    *out = j_value_bool(g_cancel_rc == JR_OK);
    return JR_OK;
}

static JResult native_drive_in_run(JState* s, const JValue* args, size_t argc,
                                   JValue* out) {
    (void)args;
    (void)argc;
    (void)j_task_drive(s); /* must abort */
    *out = j_value_null();
    return JR_OK;
}

static JResult native_await_in_run(JState* s, const JValue* args,
                                   size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    JValue tmp = j_value_null();
    (void)j_task_await(s, j_value_null(), &tmp); /* must abort */
    *out = j_value_null();
    return JR_OK;
}

static size_t count_used_buffers(JState* s) {
    size_t n = 0;
    for (size_t i = 0; i < s->buffer_len; ++i) {
        if (s->buffers[i].used) n++;
    }
    return n;
}

/* White-box helper for the frozen-protocol-unreachable "stuck scheduler"
 * states: empty the FIFO and drop its buffer-root count so a following
 * collection sees no queued tasks. */
static void force_empty_ready_fifo(JState* s) {
    s->tasks.len = 0;
    if (s->tasks.root != 0) j_root_buffer_set(s, s->tasks.root, 0);
}

/* ---- Bytecode body builders ---- */

/* arity 1, locals 1: return the single argument. */
static JValue make_ret_arg_fn(JState* s, const char* name) {
    uint32_t code[2] = {U(JO_LOAD_LOCAL, 0), U(JO_RET, 0)};
    return mkfn(s, name, 1, 1, NULL, 0, code, 2);
}

/* arity 0: load a constant and return it. */
static JValue make_const_ret_fn(JState* s, const char* name, JValue value) {
    JValue k[1];
    k[0] = value;
    uint32_t code[2] = {U(JO_LOAD_CONST, 0), U(JO_RET, 0)};
    return mkfn(s, name, 0, 0, k, 1, code, 2);
}

/* arity 1, locals 1: await args[0], return its result. */
static JValue make_await_ret_fn(JState* s, const char* name) {
    uint32_t code[3] = {U(JO_LOAD_LOCAL, 0), U(JO_AWAIT, 0), U(JO_RET, 0)};
    return mkfn(s, name, 1, 1, NULL, 0, code, 3);
}

/* arity 0, locals 0: fetch g_handles[idx] through a native, await it,
 * return its result.  The target handle is never stored in a local/constant. */
static JValue make_get_await_ret_fn(JState* s, const char* name, double idx) {
    JValue k[2];
    k[0] = mknative(s, "get-handle", 1, native_get_handle);
    k[1] = j_value_float(idx);
    uint32_t code[5] = {U(JO_LOAD_CONST, 0), U(JO_LOAD_CONST, 1),
                        U(JO_CALL, 1), U(JO_AWAIT, 0), U(JO_RET, 0)};
    return mkfn(s, name, 0, 0, k, 2, code, 5);
}

/* arity 0: yield once, then return `value`. */
static JValue make_yield_const_ret_fn(JState* s, const char* name,
                                      JValue value) {
    JValue k[1];
    k[0] = value;
    uint32_t code[3] = {U(JO_YIELD, 0), U(JO_LOAD_CONST, 0), U(JO_RET, 0)};
    return mkfn(s, name, 0, 0, k, 1, code, 3);
}

/* arity 0, locals `nloc`: executes `script` as log(char) instructions with a
 * yield after each char except the last, then returns final_value. */
static JValue make_yield_script_fn(JState* s, const char* name,
                                   const char* script, double final_value) {
    size_t n = strlen(script);
    CHECK(n + 2 <= 64);
    JValue k[66];
    k[0] = mknative(s, "log-cb", 1, native_log);
    for (size_t i = 0; i < n; ++i) {
        char buf[2];
        buf[0] = script[i];
        buf[1] = '\0';
        k[1 + i] = mkstr(s, buf);
    }
    k[1 + n] = j_value_float(final_value);
    uint32_t code[66 * 6 + 8];
    size_t c = 0;
    for (size_t i = 0; i < n; ++i) {
        code[c++] = U(JO_LOAD_CONST, 0);
        code[c++] = U(JO_LOAD_CONST, (uint32_t)(1 + i));
        code[c++] = U(JO_CALL, 1);
        code[c++] = U(JO_POP, 0);
        if (i + 1 < n) code[c++] = U(JO_YIELD, 0);
    }
    code[c++] = U(JO_LOAD_CONST, (uint32_t)(1 + n));
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, n + 2, code, c);
}

/* arity 0, locals 0: allocate (stress GC), yield, allocate, then return a
 * freshly allocated string. */
static JValue make_stress_work_fn(JState* s) {
    JValue k[2];
    k[0] = mknative(s, "alloc-junk", 0, native_alloc_junk);
    k[1] = mknative(s, "make-string", 0, native_make_string);
    uint32_t code[10];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_CALL, 0);
    code[2] = U(JO_POP, 0);
    code[3] = U(JO_YIELD, 0);
    code[4] = U(JO_LOAD_CONST, 0);
    code[5] = U(JO_CALL, 0);
    code[6] = U(JO_POP, 0);
    code[7] = U(JO_LOAD_CONST, 1);
    code[8] = U(JO_CALL, 0);
    code[9] = U(JO_RET, 0);
    return mkfn(s, "stress-work", 0, 0, k, 2, code, 10);
}

/* arity 0: allocate, await g_handles[0] (through the native getter),
 * allocate, return the awaited result.  The target handle is never embedded
 * in the waiter's snapshot. */
static JValue make_stress_waiter_fn(JState* s) {
    JValue k[3];
    k[0] = mknative(s, "alloc-junk", 0, native_alloc_junk);
    k[1] = mknative(s, "get-handle", 1, native_get_handle);
    k[2] = j_value_float(0.0);
    uint32_t code[11];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_CALL, 0);
    code[2] = U(JO_POP, 0);
    code[3] = U(JO_LOAD_CONST, 1);
    code[4] = U(JO_LOAD_CONST, 2);
    code[5] = U(JO_CALL, 1);
    code[6] = U(JO_AWAIT, 0);
    code[7] = U(JO_LOAD_CONST, 0);
    code[8] = U(JO_CALL, 0);
    code[9] = U(JO_POP, 0);
    code[10] = U(JO_RET, 0);
    return mkfn(s, "stress-waiter", 0, 0, k, 3, code, 11);
}

/* ---- RN-F-P-01: immediate delivery ---- */

static void test_p01_immediate_delivery(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue bfn = make_const_ret_fn(s, "b", j_value_float(42.0));
    JValue b;
    CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
    CHECK(j_task_start(s, b) == JR_OK);
    JValue drove = j_task_drive(s);
    CHECK(drove.tag == JV_TASK && drove.as.ptr == b.as.ptr);
    CHECK(j_task_state(s, b) == JT_COMPLETED);

    JValue afn = make_await_ret_fn(s, "a");
    JValue a;
    CHECK(j_task_new(s, afn, &b, 1, &a) == JR_OK);
    CHECK(j_task_start(s, a) == JR_OK);
    drove = j_task_drive(s);
    CHECK(drove.tag == JV_TASK && drove.as.ptr == a.as.ptr);
    /* Immediate delivery finishes inside the first slice: never WAITING. */
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    JValue ra;
    CHECK(j_task_result(s, a, &ra) == JR_OK);
    CHECK(ra.tag == JV_FLOAT && ra.as.f == 42.0);
    JTask* at = task_raw(a);
    JTask* bt = task_raw(b);
    CHECK(at->snap == NULL);
    CHECK(at->wait_target.tag == JV_NULL);
    CHECK(at->waiter_len == 0 && at->waiters == NULL);
    CHECK(at->resume_kind == JTRK_NONE);
    CHECK(bt->waiter_len == 0 && bt->waiters == NULL);
    CHECK(j_task_drive(s).tag == JV_NULL);

    /* Operand identity round-trip: the pushed value is the target's result. */
    JValue payload = mkstr(s, "immediate-payload");
    JValue b2fn = make_const_ret_fn(s, "b2", payload);
    JValue b2;
    CHECK(j_task_new(s, b2fn, NULL, 0, &b2) == JR_OK);
    CHECK(j_task_start(s, b2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == b2.as.ptr);
    JValue a2;
    CHECK(j_task_new(s, afn, &b2, 1, &a2) == JR_OK);
    CHECK(j_task_start(s, a2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    JValue r2;
    CHECK(j_task_result(s, a2, &r2) == JR_OK);
    CHECK(r2.tag == JV_STRING && r2.as.ptr == payload.as.ptr);

    /* The awaited result can be returned: [LOAD_LOCAL 0, AWAIT, RET] is the
     * canonical last-unit shape and preserves the value via the explicit RET
     * (implicit end itself stays VM-0's zero-step JV_NULL return). */
    CHECK(j_task_state(s, a2) == JT_COMPLETED);

    j_rt_free(s);
    printf("p01_immediate_delivery: OK\n");
}

/* ---- RN-F-P-02: suspension/wake-up/delivery ---- */

static void test_p02_suspend_wake_deliver(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue tfn = make_yield_const_ret_fn(s, "target", j_value_float(7.0));
    JValue afn = make_await_ret_fn(s, "awaiter");
    JValue t;
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    JValue a;
    CHECK(j_task_new(s, afn, &t, 1, &a) == JR_OK);

    CHECK(j_task_start(s, a) == JR_OK);
    JValue drove = j_task_drive(s);
    CHECK(drove.as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_WAITING);
    CHECK(j_task_state(s, t) == JT_READY); /* auto-start */
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == t.as.ptr);
    JTask* at = task_raw(a);
    JTask* tt = task_raw(t);
    CHECK(at->snap != NULL);
    CHECK(at->wait_target.tag == JV_TASK &&
          at->wait_target.as.ptr == t.as.ptr);
    CHECK(at->result.tag == JV_NULL && at->exception.tag == JV_NULL &&
          at->error == JR_OK);
    CHECK(tt->waiter_len == 1 && tt->waiters != NULL &&
          tt->waiters[0].as.ptr == a.as.ptr);
    CHECK(tt->waiter_root != 0);
    CHECK(at->snap->frame_len == 1);

    /* Target starts, yields: still READY at FIFO tail, awaiter still WAITING. */
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_READY);
    CHECK(j_task_state(s, a) == JT_WAITING);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == t.as.ptr);
    CHECK(task_raw(t)->snap != NULL);

    /* Target completes: wakes the awaiter into the FIFO tail. */
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    CHECK(j_task_state(s, a) == JT_READY);
    CHECK(at->wait_target.tag == JV_NULL);
    CHECK(at->resume_kind == JTRK_RESULT);
    CHECK(at->resume_value.tag == JV_FLOAT && at->resume_value.as.f == 7.0);
    CHECK(tt->waiter_len == 0 && tt->waiters == NULL && tt->waiter_root == 0);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == a.as.ptr);

    /* Resume: delivery pushes the result, RET returns it. */
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    JValue ra;
    CHECK(j_task_result(s, a, &ra) == JR_OK);
    CHECK(ra.tag == JV_FLOAT && ra.as.f == 7.0);
    CHECK(at->snap == NULL);
    CHECK(at->resume_kind == JTRK_NONE && at->resume_value.tag == JV_NULL &&
          at->resume_error == JR_OK);
    CHECK(j_task_drive(s).tag == JV_NULL);

    j_rt_free(s);
    printf("p02_suspend_wake_deliver: OK\n");
}

/* ---- RN-F-P-03: FAILED-UNCAUGHT re-injection ---- */

static JValue make_fail_throw_fn(JState* s, const char* name,
                                 JValue throwable, bool yield_first) {
    JValue k[1];
    k[0] = throwable;
    uint32_t code[5];
    size_t n = 0;
    if (yield_first) code[n++] = U(JO_YIELD, 0);
    code[n++] = U(JO_LOAD_CONST, 0);
    code[n++] = U(JO_THROW, 0);
    code[n++] = U(JO_LOAD_NULL, 0);
    code[n++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 1, code, n);
}

/* Function with EXCEPT wildcard handler covering the await: the handler
 * returns the delivered throwable.  [LOAD_LOCAL 0, AWAIT, LOAD_NULL, RET,
 * handler RET]. */
static JValue make_await_catch_ret_fn(JState* s, const char* name) {
    JValue k[1];
    k[0] = j_value_null(); /* wildcard class */
    uint32_t code[5] = {U(JO_LOAD_LOCAL, 0), U(JO_AWAIT, 0),
                        U(JO_LOAD_NULL, 0), U(JO_RET, 0), U(JO_RET, 0)};
    JValue fn = mkfn(s, name, 1, 1, k, 1, code, 5);
    JVmExEntry e[1];
    e[0] = mke(0, 2, 4, (uint32_t)JVX_EXCEPT, 0);
    j_vm_function_set_ex_table(s, fn, e, 1);
    return fn;
}

static void test_p03_rethrow_caught_and_uncaught(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue cls = mkclass(s, "BoomClass", j_value_null());
    JValue cause = mkthrow(s, cls, "root-cause", j_value_null());
    JValue e = mkthrow(s, cls, "boom", cause);

    /* Immediate delivery. */
    JValue bfn = make_fail_throw_fn(s, "bad-b", e, false);
    JValue b;
    CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
    CHECK(j_task_start(s, b) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK(j_task_state(s, b) == JT_FAILED);
    CHECK(task_raw(b)->error == JR_ERR_UNCAUGHT);

    JValue catchfn = make_await_catch_ret_fn(s, "catch-a");
    JValue a;
    CHECK(j_task_new(s, catchfn, &b, 1, &a) == JR_OK);
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    JValue ra;
    CHECK(j_task_result(s, a, &ra) == JR_OK);
    CHECK(ra.tag == JV_OBJECT && ra.as.ptr == e.as.ptr);
    /* The identity and payload are untouched. */
    CHECK(j_throwable_class(s, ra).as.ptr == cls.as.ptr);
    JValue msg = j_throwable_message(s, ra);
    JValue expect_msg = mkstr(s, "boom");
    CHECK(msg.tag == JV_STRING && j_string_equal(s, msg, expect_msg));
    CHECK(j_throwable_cause(s, ra).as.ptr == cause.as.ptr);

    /* Uncaught: no handler, FAILED with the same identity and await origin. */
    uint32_t plain[4] = {U(JO_LOAD_LOCAL, 0), U(JO_AWAIT, 0),
                         U(JO_LOAD_NULL, 0), U(JO_RET, 0)};
    JValue plainfn = mkfn(s, "plain-a", 1, 1, NULL, 0, plain, 4);
    uint32_t lines[4] = {10, 20, 30, 40};
    j_vm_function_set_line_table(s, plainfn, lines);
    JValue a2;
    CHECK(j_task_new(s, plainfn, &b, 1, &a2) == JR_OK);
    CHECK(j_task_start(s, a2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK(j_task_state(s, a2) == JT_FAILED);
    CHECK(task_raw(a2)->error == JR_ERR_UNCAUGHT);
    JValue ex2;
    CHECK(j_task_exception(s, a2, &ex2) == JR_OK);
    CHECK(ex2.as.ptr == e.as.ptr);
    check_error(s, JR_ERR_UNCAUGHT, plainfn, 1, 20);
    CHECK(task_raw(a2)->snap == NULL);

    /* Wake-up delivery form: target yields, then throws; awaiter catches. */
    JValue wfn = make_fail_throw_fn(s, "bad-w", e, true);
    JValue w;
    CHECK(j_task_new(s, wfn, NULL, 0, &w) == JR_OK);
    JValue a3;
    CHECK(j_task_new(s, catchfn, &w, 1, &a3) == JR_OK);
    CHECK(j_task_start(s, a3) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a3.as.ptr);
    CHECK(j_task_state(s, a3) == JT_WAITING);
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_FAILED);
    CHECK(j_task_state(s, a3) == JT_READY);
    CHECK(task_raw(a3)->resume_kind == JTRK_THROW);
    CHECK(task_raw(a3)->resume_value.as.ptr == e.as.ptr);
    CHECK(j_task_drive(s).as.ptr == a3.as.ptr);
    CHECK(j_task_state(s, a3) == JT_COMPLETED);
    JValue r3;
    CHECK(j_task_result(s, a3, &r3) == JR_OK);
    CHECK(r3.as.ptr == e.as.ptr);

    /* Uncaught wake-up delivery origin is the await unit. */
    JValue w2;
    CHECK(j_task_new(s, wfn, NULL, 0, &w2) == JR_OK);
    JValue a4;
    CHECK(j_task_new(s, plainfn, &w2, 1, &a4) == JR_OK);
    CHECK(j_task_start(s, a4) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a4.as.ptr);
    CHECK(j_task_state(s, a4) == JT_WAITING);
    CHECK(j_task_drive(s).as.ptr == w2.as.ptr); /* yield */
    CHECK(j_task_drive(s).as.ptr == w2.as.ptr); /* throw */
    CHECK(j_task_state(s, a4) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == a4.as.ptr);
    CHECK(j_task_state(s, a4) == JT_FAILED);
    JValue ex4;
    CHECK(j_task_exception(s, a4, &ex4) == JR_OK);
    CHECK(ex4.as.ptr == e.as.ptr);
    check_error(s, JR_ERR_UNCAUGHT, plainfn, 1, 20);

    j_rt_free(s);
    printf("p03_rethrow_caught_and_uncaught: OK\n");
}

/* ---- helpers for FINALLY-only guards ---- */

/* arity 1, locals 1: await arg; with a FINALLY entry covering the await whose
 * handler logs 'F' then END_FINALLY.  [LOAD_LOCAL 0, AWAIT, LOAD_NULL, RET,
 * handler: log('F'); END_FINALLY; LOAD_NULL; RET]. */
static JValue make_await_finally_fn(JState* s, const char* name) {
    JValue k[3];
    k[0] = mknative(s, "log-cb", 1, native_log);
    k[1] = mkstr(s, "F");
    k[2] = j_value_null();
    uint32_t code[10];
    code[0] = U(JO_LOAD_LOCAL, 0);
    code[1] = U(JO_AWAIT, 0);
    code[2] = U(JO_LOAD_NULL, 0);
    code[3] = U(JO_RET, 0);
    code[4] = U(JO_LOAD_CONST, 0);
    code[5] = U(JO_LOAD_CONST, 1);
    code[6] = U(JO_CALL, 1);
    code[7] = U(JO_POP, 0);
    code[8] = U(JO_END_FINALLY, 0);
    code[9] = U(JO_RET, 0);
    JValue fn = mkfn(s, name, 1, 1, k, 3, code, 10);
    JVmExEntry e[1];
    /* Window covers the await unit (index 1) with handler index 4. */
    e[0] = mke(0, 2, 4, (uint32_t)JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, e, 1);
    return fn;
}

/* ---- RN-F-P-04: FAILED-internal delivery never consults the table ---- */

static void test_p04_internal_error_delivery(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    log_reset();

    uint32_t loop[1] = {U(JO_JUMP, 0)};
    JValue loopfn = mkfn(s, "spin", 0, 0, NULL, 0, loop, 1);
    JValue bfn = make_const_ret_fn(s, "dummy", j_value_null());
    (void)bfn;

    JValue finfn = make_await_finally_fn(s, "guard-a");
    JValue b;
    CHECK(j_task_new(s, loopfn, NULL, 0, &b) == JR_OK);
    JValue a;
    CHECK(j_task_new(s, finfn, &b, 1, &a) == JR_OK);

    j_vm_set_limits(s, 5, 0, 0);
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_WAITING);
    CHECK(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK(j_task_state(s, b) == JT_FAILED);
    CHECK(task_raw(b)->error == JR_ERR_STEP_LIMIT);
    CHECK(j_task_state(s, a) == JT_READY);
    CHECK(task_raw(a)->resume_kind == JTRK_ERROR);
    CHECK(task_raw(a)->resume_error == JR_ERR_STEP_LIMIT);
    CHECK(g_log_len == 0);

    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_FAILED);
    CHECK(task_raw(a)->error == JR_ERR_STEP_LIMIT);
    CHECK(task_raw(a)->exception.tag == JV_NULL);
    CHECK(task_raw(a)->result.tag == JV_NULL);
    CHECK(g_log_len == 0); /* no finally handler ran */
    JValue tmp;
    CHECK(j_task_result(s, a, &tmp) == JR_ERR_BAD_STATE);
    CHECK(j_task_exception(s, a, &tmp) == JR_ERR_BAD_STATE);
    /* last_error is located at the await unit of the resuming task. */
    check_error(s, JR_ERR_STEP_LIMIT, finfn, 1, 0);
    CHECK(task_raw(a)->snap == NULL);
    j_vm_set_limits(s, 0, 0, 0);

    /* Immediate-delivery form of an internal-code failure. */
    JValue b2;
    CHECK(j_task_new(s, loopfn, NULL, 0, &b2) == JR_OK);
    j_vm_set_limits(s, 4, 0, 0);
    CHECK(j_task_start(s, b2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == b2.as.ptr);
    CHECK(j_task_state(s, b2) == JT_FAILED);
    CHECK(task_raw(b2)->error == JR_ERR_STEP_LIMIT);
    JValue a2;
    CHECK(j_task_new(s, finfn, &b2, 1, &a2) == JR_OK);
    CHECK(j_task_start(s, a2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK(j_task_state(s, a2) == JT_FAILED);
    CHECK(task_raw(a2)->error == JR_ERR_STEP_LIMIT);
    CHECK(task_raw(a2)->exception.tag == JV_NULL);
    CHECK(g_log_len == 0);
    check_error(s, JR_ERR_STEP_LIMIT, finfn, 1, 0);
    j_vm_set_limits(s, 0, 0, 0);

    j_rt_free(s);
    printf("p04_internal_error_delivery: OK\n");
}

/* ---- RN-F-P-05: CANCELLED target, immediate and wake forms ---- */

static void test_p05_cancelled_delivery(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    log_reset();

    JValue finfn = make_await_finally_fn(s, "guard-c");
    JValue tfn = make_yield_const_ret_fn(s, "c-target", j_value_float(1.0));
    JValue t;
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    /* Immediate: cancel before anyone awaits. */
    CHECK(j_task_start(s, t) == JR_OK);
    CHECK(j_task_cancel(s, t) == JR_OK);
    CHECK(j_task_state(s, t) == JT_CANCELLED);
    JValue a;
    CHECK(j_task_new(s, finfn, &t, 1, &a) == JR_OK);
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_FAILED);
    CHECK(task_raw(a)->error == JR_ERR_CANCELLED);
    CHECK(task_raw(a)->exception.tag == JV_NULL);
    CHECK(g_log_len == 0);
    check_error(s, JR_ERR_CANCELLED, finfn, 1, 0);

    /* Wake form: awaiter is WAITING when the target is cancelled. */
    JValue t2;
    CHECK(j_task_new(s, tfn, NULL, 0, &t2) == JR_OK);
    JValue a2;
    CHECK(j_task_new(s, finfn, &t2, 1, &a2) == JR_OK);
    CHECK(j_task_start(s, a2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK(j_task_state(s, a2) == JT_WAITING);
    CHECK(j_task_state(s, t2) == JT_READY);
    CHECK(j_task_cancel(s, t2) == JR_OK);
    CHECK(j_task_state(s, t2) == JT_CANCELLED);
    CHECK(j_task_state(s, a2) == JT_READY);
    CHECK(task_raw(a2)->resume_kind == JTRK_ERROR);
    CHECK(task_raw(a2)->resume_error == JR_ERR_CANCELLED);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == a2.as.ptr);
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK(j_task_state(s, a2) == JT_FAILED);
    CHECK(task_raw(a2)->error == JR_ERR_CANCELLED);
    CHECK(task_raw(a2)->exception.tag == JV_NULL);
    CHECK(g_log_len == 0);
    check_error(s, JR_ERR_CANCELLED, finfn, 1, 0);

    j_rt_free(s);
    printf("p05_cancelled_delivery: OK\n");
}

/* ---- RN-F-P-06: fan-in wake order = registration order ---- */

static void test_p06_fanin_order(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue payload = mkstr(s, "fanin-result");
    JValue tfn = make_yield_const_ret_fn(s, "fan-target", payload);
    JValue wfn = make_await_ret_fn(s, "fan-waiter");
    JValue t, w1, w2, w3;
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_new(s, wfn, &t, 1, &w1) == JR_OK);
    CHECK(j_task_new(s, wfn, &t, 1, &w2) == JR_OK);
    CHECK(j_task_new(s, wfn, &t, 1, &w3) == JR_OK);

    /* Each waiter is driven to its await suspension in registration order. */
    CHECK(j_task_start(s, w1) == JR_OK);
    CHECK(j_task_start(s, w2) == JR_OK);
    CHECK(j_task_start(s, w3) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == w1.as.ptr);
    CHECK(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK(j_task_drive(s).as.ptr == w3.as.ptr);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == t.as.ptr);
    JTask* tt = task_raw(t);
    CHECK(tt->state == JT_READY);
    CHECK(tt->waiter_len == 3);
    CHECK(tt->waiters[0].as.ptr == w1.as.ptr &&
          tt->waiters[1].as.ptr == w2.as.ptr &&
          tt->waiters[2].as.ptr == w3.as.ptr);
    CHECK(j_task_state(s, w1) == JT_WAITING &&
          j_task_state(s, w2) == JT_WAITING &&
          j_task_state(s, w3) == JT_WAITING);

    /* First drive: target yields. Second: completes and wakes all three. */
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    CHECK(s->tasks.len == 3);
    CHECK(s->tasks.items[0].as.ptr == w1.as.ptr &&
          s->tasks.items[1].as.ptr == w2.as.ptr &&
          s->tasks.items[2].as.ptr == w3.as.ptr);
    CHECK(tt->waiter_len == 0 && tt->waiters == NULL && tt->waiter_root == 0);
    JValue tw;
    CHECK(j_task_result(s, t, &tw) == JR_OK);
    CHECK(tw.as.ptr == payload.as.ptr);
    CHECK(task_raw(w1)->resume_value.as.ptr == payload.as.ptr &&
          task_raw(w2)->resume_value.as.ptr == payload.as.ptr &&
          task_raw(w3)->resume_value.as.ptr == payload.as.ptr);

    CHECK(j_task_drive(s).as.ptr == w1.as.ptr);
    CHECK(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK(j_task_drive(s).as.ptr == w3.as.ptr);
    JValue r;
    CHECK(j_task_result(s, w1, &r) == JR_OK && r.as.ptr == payload.as.ptr);
    CHECK(j_task_result(s, w2, &r) == JR_OK && r.as.ptr == payload.as.ptr);
    CHECK(j_task_result(s, w3, &r) == JR_OK && r.as.ptr == payload.as.ptr);

    j_rt_free(s);
    printf("p06_fanin_order: OK\n");
}

/* ---- RN-F-P-07: chained await C -> B -> A ---- */

static void test_p07_chain(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue payload = mkstr(s, "chain-result");
    JValue cfn = make_yield_const_ret_fn(s, "c", payload);
    JValue afn = make_await_ret_fn(s, "chain-waiter");
    JValue c, b, a;
    CHECK(j_task_new(s, cfn, NULL, 0, &c) == JR_OK);
    CHECK(j_task_new(s, afn, &c, 1, &b) == JR_OK);
    CHECK(j_task_new(s, afn, &b, 1, &a) == JR_OK);

    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_start(s, b) == JR_OK);
    CHECK(j_task_start(s, c) == JR_OK);

    JValue drove = j_task_drive(s);
    CHECK(drove.as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_WAITING);
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == b.as.ptr);
    CHECK(j_task_state(s, b) == JT_WAITING);
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == c.as.ptr);
    CHECK(j_task_state(s, c) == JT_READY);
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == c.as.ptr);
    CHECK(j_task_state(s, c) == JT_COMPLETED);
    CHECK(j_task_state(s, b) == JT_READY);
    CHECK(j_task_state(s, a) == JT_WAITING); /* not yet: B has not run */
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == b.as.ptr);
    CHECK(j_task_state(s, b) == JT_COMPLETED);
    CHECK(j_task_state(s, a) == JT_READY);
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_COMPLETED);

    JValue r;
    CHECK(j_task_result(s, a, &r) == JR_OK && r.as.ptr == payload.as.ptr);
    CHECK(j_task_result(s, b, &r) == JR_OK && r.as.ptr == payload.as.ptr);
    CHECK(j_task_result(s, c, &r) == JR_OK && r.as.ptr == payload.as.ptr);
    CHECK(j_task_drive(s).tag == JV_NULL);

    j_rt_free(s);
    printf("p07_chain: OK\n");
}

/* ---- RN-F-P-08: per-slice budgets and await step accounting ---- */

static void test_p08_step_budget(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Immediate await: exactly one step.  Measured by a probe right after. */
    JValue payload = j_value_float(3.0);
    JValue bfn = make_const_ret_fn(s, "done", payload);
    JValue b;
    CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
    CHECK(j_task_start(s, b) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == b.as.ptr);

    JValue pk[2];
    pk[0] = mknative(s, "probe", 0, native_step_probe);
    pk[1] = j_value_null();
    uint32_t pcode[6] = {U(JO_LOAD_LOCAL, 0), U(JO_AWAIT, 0),
                         U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_POP, 0),
                         U(JO_RET, 0)};
    JValue pfn = mkfn(s, "probe-after-immediate", 1, 1, pk, 2, pcode, 6);
    j_vm_set_limits(s, 100, 0, 0);
    g_probe_hits = 0;
    g_steps_seen = 0;
    JValue a;
    CHECK(j_task_new(s, pfn, &b, 1, &a) == JR_OK);
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    CHECK(g_probe_hits == 1);
    /* LOAD_LOCAL, AWAIT, LOAD_CONST(probe), CALL => 4 steps used. */
    CHECK(g_steps_seen == 96);

    /* Suspension then resume: delivery stage uses zero steps and the resume
     * slice starts with a full budget. */
    JValue tfn = make_yield_const_ret_fn(s, "late", j_value_float(5.0));
    JValue t;
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    JValue a2;
    CHECK(j_task_new(s, pfn, &t, 1, &a2) == JR_OK);
    CHECK(j_task_start(s, a2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK(j_task_state(s, a2) == JT_WAITING);
    CHECK(j_task_drive(s).as.ptr == t.as.ptr); /* yield */
    CHECK(j_task_drive(s).as.ptr == t.as.ptr); /* complete, wake a2 */
    CHECK(j_task_state(s, a2) == JT_READY);
    g_probe_hits = 0;
    g_steps_seen = 0;
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK(j_task_state(s, a2) == JT_COMPLETED);
    CHECK(g_probe_hits == 1);
    /* delivery 0 + LOAD_CONST(probe) + CALL => 2 steps used. */
    CHECK(g_steps_seen == 98);
    j_vm_set_limits(s, 0, 0, 0);
    CHECK(j_task_drive(s).tag == JV_NULL);

    /* Resume-slice budget exhaustion: FAILED(STEP_LIMIT), snapshot discarded.
     * Awaiting body: [LOAD_LOCAL 0, AWAIT, NOP, NOP, NOP, RET]. */
    JValue tfn3 = make_yield_const_ret_fn(s, "quick3", j_value_float(2.0));
    JValue t4;
    CHECK(j_task_new(s, tfn3, NULL, 0, &t4) == JR_OK);
    uint32_t acode[6] = {U(JO_LOAD_LOCAL, 0), U(JO_AWAIT, 0), U(JO_NOP, 0),
                         U(JO_NOP, 0), U(JO_NOP, 0), U(JO_RET, 0)};
    JValue afn3 = mkfn(s, "slow-resume", 1, 1, NULL, 0, acode, 6);
    JValue a4;
    CHECK(j_task_new(s, afn3, &t4, 1, &a4) == JR_OK);
    j_vm_set_limits(s, 2, 0, 0);
    CHECK(j_task_start(s, a4) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a4.as.ptr); /* LOAD_LOCAL + AWAIT */
    CHECK(j_task_state(s, a4) == JT_WAITING);
    CHECK(j_task_state(s, t4) == JT_READY);
    /* Target needs YIELD + LOAD_CONST + RET; give it a full budget. */
    j_vm_set_limits(s, 5, 0, 0);
    CHECK(j_task_drive(s).as.ptr == t4.as.ptr); /* yield */
    CHECK(j_task_drive(s).as.ptr == t4.as.ptr); /* completes, wakes a4 */
    CHECK(j_task_state(s, a4) == JT_READY);
    j_vm_set_limits(s, 2, 0, 0);
    CHECK(j_task_drive(s).as.ptr == a4.as.ptr);
    CHECK(j_task_state(s, a4) == JT_FAILED);
    CHECK(task_raw(a4)->error == JR_ERR_STEP_LIMIT);
    CHECK(task_raw(a4)->snap == NULL);
    CHECK(task_raw(a4)->exception.tag == JV_NULL);
    check_error(s, JR_ERR_STEP_LIMIT, afn3, 4, 0);
    CHECK(j_task_drive(s).tag == JV_NULL);
    j_vm_set_limits(s, 0, 0, 0);
    j_rt_free(s);

    printf("p08_step_budget: OK\n");
}

/* ---- RN-F-P-09: continuation and operand residue ---- */

static void test_p09_continuation_and_residue(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Continuation: instructions after await run in the resumed slice. */
    JValue payload = j_value_float(4.0);
    JValue bfn = make_const_ret_fn(s, "b9", payload);
    JValue b;
    CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
    CHECK(j_task_start(s, b) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == b.as.ptr);
    uint32_t code[6] = {U(JO_LOAD_LOCAL, 0), U(JO_AWAIT, 0),
                        U(JO_LOAD_CONST, 0), U(JO_ADD, 0), U(JO_RET, 0),
                        U(JO_NOP, 0)};
    JValue k[1];
    k[0] = j_value_float(2.0);
    JValue afn = mkfn(s, "continue-after-await", 1, 1, k, 1, code, 5);
    JValue a;
    CHECK(j_task_new(s, afn, &b, 1, &a) == JR_OK);
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    JValue ra;
    CHECK(j_task_result(s, a, &ra) == JR_OK);
    CHECK(ra.tag == JV_FLOAT && ra.as.f == 6.0);

    /* Failed await leaves earlier operands like JO_THROW; the except handler
     * consumes/clears the operand area.  Code:
     *   0: LOAD_CONST 0 (7.0)
     *   1: LOAD_LOCAL 0
     *   2: AWAIT           (fails -> dispatch with operand residue 7.0)
     *   3: LOAD_NULL; 4: RET
     *   5: handler: LOAD_CONST 1 (probe) ... actually just RET returns exv
     * The EXCEPT handler's operand stack starts at op_base, so a probe that
     * inspects stack_len proves the residue was cleared. */
    JValue cls = mkclass(s, "ResidueErr", j_value_null());
    JValue e = mkthrow(s, cls, "residue", j_value_null());
    JValue badfn = make_fail_throw_fn(s, "bad9", e, false);
    JValue bad;
    CHECK(j_task_new(s, badfn, NULL, 0, &bad) == JR_OK);
    CHECK(j_task_start(s, bad) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == bad.as.ptr);
    CHECK(j_task_state(s, bad) == JT_FAILED);

    JValue kk[2];
    kk[0] = j_value_float(7.0);
    kk[1] = j_value_null(); /* wildcard */
    uint32_t rcode[7];
    rcode[0] = U(JO_LOAD_CONST, 0);
    rcode[1] = U(JO_LOAD_LOCAL, 0);
    rcode[2] = U(JO_AWAIT, 0);
    rcode[3] = U(JO_LOAD_NULL, 0);
    rcode[4] = U(JO_RET, 0);
    rcode[5] = U(JO_RET, 0); /* handler: exception is the only operand */
    rcode[6] = U(JO_NOP, 0);
    JValue rfn = mkfn(s, "residue-a", 1, 1, kk, 2, rcode, 6);
    JVmExEntry re[1];
    re[0] = mke(0, 3, 5, (uint32_t)JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, rfn, re, 1);
    JValue ra2;
    CHECK(j_task_new(s, rfn, &bad, 1, &ra2) == JR_OK);
    CHECK(j_task_start(s, ra2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == ra2.as.ptr);
    CHECK(j_task_state(s, ra2) == JT_COMPLETED);
    JValue rv;
    CHECK(j_task_result(s, ra2, &rv) == JR_OK);
    CHECK(rv.as.ptr == e.as.ptr);

    j_rt_free(s);
    printf("p09_continuation_and_residue: OK\n");
}

/* ---- RN-F-P-10: basic yield ---- */

static void test_p10_basic_yield(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue fn = make_yield_const_ret_fn(s, "yielder", j_value_float(9.5));
    JValue t;
    CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_start(s, t) == JR_OK);
    JValue drove = j_task_drive(s);
    CHECK(drove.as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_READY);
    JTask* tt = task_raw(t);
    CHECK(tt->snap != NULL);
    CHECK(tt->snap->frame_len == 1 && tt->snap->frames[0].ip == 1);
    CHECK(tt->resume_kind == JTRK_NONE);
    CHECK(tt->wait_target.tag == JV_NULL);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == t.as.ptr);
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    JValue r;
    CHECK(j_task_result(s, t, &r) == JR_OK);
    CHECK(r.tag == JV_FLOAT && r.as.f == 9.5);
    CHECK(tt->snap == NULL);
    CHECK(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
    printf("p10_basic_yield: OK\n");
}

/* ---- RN-F-P-11: deterministic interleaving from FIFO ---- */

static char* run_yield_interleave(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    log_reset();
    JValue f1 = make_yield_script_fn(s, "s1", "Aa1", 1.0);
    JValue f2 = make_yield_script_fn(s, "s2", "Bb2", 2.0);
    JValue f3 = make_yield_script_fn(s, "s3", "Cc3", 3.0);
    JValue t1, t2, t3;
    CHECK(j_task_new(s, f1, NULL, 0, &t1) == JR_OK);
    CHECK(j_task_new(s, f2, NULL, 0, &t2) == JR_OK);
    CHECK(j_task_new(s, f3, NULL, 0, &t3) == JR_OK);
    CHECK(j_task_start(s, t1) == JR_OK);
    CHECK(j_task_start(s, t2) == JR_OK);
    CHECK(j_task_start(s, t3) == JR_OK);
    int guard = 0;
    while (j_task_drive(s).tag != JV_NULL) {
        CHECK(++guard < 200);
    }
    CHECK(j_task_state(s, t1) == JT_COMPLETED);
    CHECK(j_task_state(s, t2) == JT_COMPLETED);
    CHECK(j_task_state(s, t3) == JT_COMPLETED);
    static char copy[512];
    memcpy(copy, g_log, g_log_len + 1);
    j_rt_free(s);
    return copy;
}

static void test_p11_interleaving(void) {
    char* one = run_yield_interleave();
    char* two = run_yield_interleave();
    CHECK(strcmp(one, "ABCabc123") == 0);
    CHECK(strcmp(two, "ABCabc123") == 0);
    printf("p11_interleaving: OK (%s)\n", one);
}

/* ---- RN-F-P-12: yield void convention and stack fidelity ---- */

static void test_p12_yield_stack_fidelity(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue k[3];
    k[0] = j_value_float(1.5);
    k[1] = j_value_float(2.5);
    k[2] = j_value_float(3.5);
    uint32_t code[8] = {U(JO_LOAD_CONST, 0), U(JO_LOAD_CONST, 1),
                        U(JO_LOAD_CONST, 2), U(JO_YIELD, 0),
                        U(JO_ADD, 0),        U(JO_ADD, 0),
                        U(JO_RET, 0),        U(JO_NOP, 0)};
    JValue fn = mkfn(s, "stack-yielder", 0, 0, k, 3, code, 7);
    JValue t;
    CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_start(s, t) == JR_OK);
    j_vm_set_limits(s, 4, 0, 0); /* 3 loads + yield => exactly the budget */
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_READY);
    JTask* tt = task_raw(t);
    CHECK(tt->snap != NULL);
    CHECK(tt->snap->stack_len == 4); /* fn slot + three operands */
    CHECK(tt->snap->stack != NULL);
    CHECK(tt->snap->stack[1].tag == JV_FLOAT &&
          tt->snap->stack[1].as.f == 1.5);
    CHECK(tt->snap->stack[2].tag == JV_FLOAT &&
          tt->snap->stack[2].as.f == 2.5);
    CHECK(tt->snap->stack[3].tag == JV_FLOAT &&
          tt->snap->stack[3].as.f == 3.5);
    CHECK(tt->snap->frames[0].ip == 4);
    CHECK(s->vm.stack == NULL && s->vm.frames == NULL);

    j_vm_set_limits(s, 4, 0, 0); /* resume slice also gets a full budget */
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    JValue r;
    CHECK(j_task_result(s, t, &r) == JR_OK);
    CHECK(r.tag == JV_FLOAT && r.as.f == 7.5);
    j_vm_set_limits(s, 0, 0, 0);

    /* Yield consumes exactly one step: [NOP, YIELD] fits a budget of 2 but
     * not a budget of 1. */
    uint32_t yc[2] = {U(JO_NOP, 0), U(JO_YIELD, 0)};
    JValue yfn = mkfn(s, "yield-step", 0, 0, NULL, 0, yc, 2);
    JValue y1;
    CHECK(j_task_new(s, yfn, NULL, 0, &y1) == JR_OK);
    j_vm_set_limits(s, 1, 0, 0);
    CHECK(j_task_start(s, y1) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == y1.as.ptr);
    CHECK(j_task_state(s, y1) == JT_FAILED);
    CHECK(task_raw(y1)->error == JR_ERR_STEP_LIMIT);
    j_rt_free(s);

    s = j_rt_new();
    CHECK(s != NULL);
    JValue yfn2 = mkfn(s, "yield-step2", 0, 0, NULL, 0, yc, 2);
    JValue y2;
    CHECK(j_task_new(s, yfn2, NULL, 0, &y2) == JR_OK);
    j_vm_set_limits(s, 2, 0, 0);
    CHECK(j_task_start(s, y2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == y2.as.ptr);
    CHECK(j_task_state(s, y2) == JT_READY); /* NOP + YIELD = 2 steps */
    j_vm_set_limits(s, 0, 0, 0);
    j_rt_free(s);
    printf("p12_yield_stack_fidelity: OK\n");
}

/* ---- RN-F-P-13: many yields, each slice gets a full budget ---- */

static void test_p13_repeated_yields(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    /* 1 local; repeat [LOAD_CONST 0; POP; YIELD] five times then return. */
    JValue k[2];
    k[0] = j_value_float(1.0);
    k[1] = j_value_float(7.0);
    uint32_t code[32];
    size_t c = 0;
    for (int i = 0; i < 5; ++i) {
        code[c++] = U(JO_LOAD_CONST, 0);
        code[c++] = U(JO_POP, 0);
        code[c++] = U(JO_YIELD, 0);
    }
    code[c++] = U(JO_LOAD_CONST, 1);
    code[c++] = U(JO_RET, 0);
    JValue fn = mkfn(s, "repeat-yield", 0, 0, k, 2, code, c);
    JValue t;
    CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
    j_vm_set_limits(s, 3, 0, 0); /* exactly LOAD_CONST + POP + YIELD */
    CHECK(j_task_start(s, t) == JR_OK);
    for (int i = 0; i < 5; ++i) {
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_READY);
    }
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    JValue r;
    CHECK(j_task_result(s, t, &r) == JR_OK);
    CHECK(r.tag == JV_FLOAT && r.as.f == 7.0);
    CHECK(j_task_drive(s).tag == JV_NULL);
    j_vm_set_limits(s, 0, 0, 0);
    j_rt_free(s);
    printf("p13_repeated_yields: OK\n");
}

/* ---- RN-F-P-14: white-box layout checks at run time ---- */

static void test_p14_layout(void) {
    /* The compile-time _Static_assert block above already asserts every
     * frozen size/offset/enum.  These run-time reads keep the same checks
     * visible in the test log; volatile avoids MSVC's C4127 on constants. */
    volatile size_t vs_snap = sizeof(JTaskSnapshot);
    volatile size_t vs_task = sizeof(JTask);
    volatile size_t vs_vm = sizeof(JVm);
    volatile size_t vs_frame = sizeof(JVmFrame);
    volatile size_t vs_val = sizeof(JValue);
    volatile size_t vs_queue = sizeof(JTaskQueue);
    volatile size_t toff[9] = {
        offsetof(JTask, snap),        offsetof(JTask, wait_target),
        offsetof(JTask, waiters),     offsetof(JTask, waiter_len),
        offsetof(JTask, waiter_cap),  offsetof(JTask, waiter_root),
        offsetof(JTask, resume_value), offsetof(JTask, resume_error),
        offsetof(JTask, resume_kind)};
    volatile size_t soff[14] = {
        offsetof(JTaskSnapshot, stack),       offsetof(JTaskSnapshot, stack_len),
        offsetof(JTaskSnapshot, stack_cap),   offsetof(JTaskSnapshot, frames),
        offsetof(JTaskSnapshot, frame_len),   offsetof(JTaskSnapshot, frame_cap),
        offsetof(JTaskSnapshot, pending_ex),  offsetof(JTaskSnapshot, pending_ret),
        offsetof(JTaskSnapshot, scan_frame),  offsetof(JTaskSnapshot, scan_entry),
        offsetof(JTaskSnapshot, scan_ip),     offsetof(JTaskSnapshot, stack_root),
        offsetof(JTaskSnapshot, ex_root),     offsetof(JTaskSnapshot, ret_root)};
    volatile size_t vm_owner_off = offsetof(JVm, owner);
    volatile int v_waiting = JT_WAITING;
    volatile int v_timed = JT_TIMED;
    volatile size_t task_kind_off = offsetof(JTask, kind);
    volatile size_t task_deadline_off = offsetof(JTask, timer_deadline);
    volatile size_t task_seq_off = offsetof(JTask, timer_seq);
    volatile int v_deadlock = JR_ERR_DEADLOCK;
    volatile int v_await = JO_AWAIT;
    volatile int v_yield = JO_YIELD;
    volatile int v_task = JV_TASK;
    volatile int v_bigint = JV_BIGINT;
    volatile int v_bfn = JV_BYTECODE_FN;
    volatile int v_cancel = JR_ERR_CANCELLED;
    volatile int v_badstate = JR_ERR_BAD_STATE;
    volatile int v_jtrk[4] = {JTRK_NONE, JTRK_RESULT, JTRK_THROW, JTRK_ERROR};
    CHECK(vs_snap == 152 && vs_task == 200 && vs_vm == 240 &&
          vs_frame == 24 && vs_val == 16 && vs_queue == 32);
    CHECK(task_kind_off == 176 && task_deadline_off == 184 &&
          task_seq_off == 192 && v_timed == 7);
    CHECK(toff[0] == 96 && toff[1] == 104 && toff[2] == 120 &&
          toff[3] == 128 && toff[4] == 136 && toff[5] == 144 &&
          toff[6] == 152 && toff[7] == 168 && toff[8] == 172);
    CHECK(soff[0] == 0 && soff[1] == 8 && soff[2] == 16 && soff[3] == 24 &&
          soff[4] == 32 && soff[5] == 40 && soff[6] == 48 && soff[7] == 56 &&
          soff[8] == 64 && soff[9] == 72 && soff[10] == 80 && soff[11] == 88 &&
          soff[12] == 96 && soff[13] == 104);
    CHECK(vm_owner_off == 192);
    CHECK(v_waiting == 6 && v_deadlock == 14);
    CHECK(v_await == 0x17 && v_yield == 0x18);
    CHECK(v_task == 12 && v_bigint == 13 && v_bfn == 14);
    CHECK(v_cancel == 12 && v_badstate == 13);
    CHECK(v_jtrk[0] == 0 && v_jtrk[1] == 1 && v_jtrk[2] == 2 &&
          v_jtrk[3] == 3);
    printf("p14_layout: OK\n");
}

/* ---- RN-F-P-15: pending_ex snapshot fidelity with three frames ---- */

static void test_p15_pending_ex_snapshot(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue cls = mkclass(s, "SnapErr", j_value_null());
    JValue e = mkthrow(s, cls, "pending-e", j_value_null());

    /* F2: throw E inside a FINALLY window; the handler runs a probe, yields,
     * then END_FINALLY resumes the walk. */
    JValue k2[2];
    k2[0] = e;
    k2[1] = mknative(s, "snap-probe", 0, native_snap_probe);
    uint32_t c2[11];
    c2[0] = U(JO_LOAD_CONST, 0);
    c2[1] = U(JO_THROW, 0);
    c2[2] = U(JO_LOAD_NULL, 0);
    c2[3] = U(JO_RET, 0);
    c2[4] = U(JO_LOAD_CONST, 1);
    c2[5] = U(JO_CALL, 0);
    c2[6] = U(JO_POP, 0);
    c2[7] = U(JO_YIELD, 0);
    c2[8] = U(JO_END_FINALLY, 0);
    c2[9] = U(JO_LOAD_NULL, 0);
    c2[10] = U(JO_RET, 0);
    JValue f2 = mkfn(s, "snap-f2", 0, 1, k2, 2, c2, 11);
    JVmExEntry ex2[1];
    ex2[0] = mke(1, 2, 4, (uint32_t)JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, f2, ex2, 1);

    /* F1: local 5.0, one operand string kept below the callee, calls F2. */
    JValue opstr = mkstr(s, "op1");
    JValue k1[3];
    k1[0] = j_value_float(5.0);
    k1[1] = opstr;
    k1[2] = f2;
    uint32_t c1[6];
    c1[0] = U(JO_LOAD_CONST, 0);
    c1[1] = U(JO_STORE_LOCAL, 0);
    c1[2] = U(JO_LOAD_CONST, 1);
    c1[3] = U(JO_LOAD_CONST, 2);
    c1[4] = U(JO_CALL, 0);
    c1[5] = U(JO_RET, 0);
    JValue f1 = mkfn(s, "snap-f1", 0, 1, k1, 3, c1, 6);

    /* F0: local 9.0, calls F1, EXCEPT wildcard handler returns the throwable. */
    JValue k0[3];
    k0[0] = j_value_float(9.0);
    k0[1] = f1;
    k0[2] = j_value_null();
    uint32_t c0[7];
    c0[0] = U(JO_LOAD_CONST, 0);
    c0[1] = U(JO_STORE_LOCAL, 0);
    c0[2] = U(JO_LOAD_CONST, 1);
    c0[3] = U(JO_CALL, 0);
    c0[4] = U(JO_LOAD_NULL, 0);
    c0[5] = U(JO_RET, 0);
    c0[6] = U(JO_RET, 0);
    JValue f0 = mkfn(s, "snap-f0", 0, 1, k0, 3, c0, 7);
    JVmExEntry ex0[1];
    ex0[0] = mke(2, 4, 6, (uint32_t)JVX_EXCEPT, 2);
    j_vm_function_set_ex_table(s, f0, ex0, 1);

    JValue t;
    CHECK(j_task_new(s, f0, NULL, 0, &t) == JR_OK);
    g_obs_stack = NULL;
    g_obs_frames = NULL;
    g_obs_ex = NULL;
    g_obs_ret = NULL;
    g_obs_stack_len = 0;
    g_obs_frame_len = 0;
    CHECK(j_task_start(s, t) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_READY);
    JTask* tt = task_raw(t);
    CHECK(tt->snap != NULL);
    JTaskSnapshot* sn = tt->snap;
    CHECK(sn->frame_len == 3);
    CHECK(sn->stack_len == 7);
    CHECK(sn->frames[0].base == 0 && sn->frames[1].base == 2 &&
          sn->frames[2].base == 5);
    CHECK(sn->frames[0].ip == 4 && sn->frames[1].ip == 5 &&
          sn->frames[2].ip == 8);
    CHECK(sn->stack[0].tag == JV_BYTECODE_FN &&
          sn->stack[0].as.ptr == f0.as.ptr);
    CHECK(sn->stack[1].tag == JV_FLOAT && sn->stack[1].as.f == 9.0);
    CHECK(sn->stack[2].tag == JV_BYTECODE_FN &&
          sn->stack[2].as.ptr == f1.as.ptr);
    CHECK(sn->stack[3].tag == JV_FLOAT && sn->stack[3].as.f == 5.0);
    CHECK(sn->stack[4].tag == JV_STRING &&
          sn->stack[4].as.ptr == opstr.as.ptr);
    CHECK(sn->stack[5].tag == JV_BYTECODE_FN &&
          sn->stack[5].as.ptr == f2.as.ptr);
    CHECK(sn->stack[6].tag == JV_NULL);
    CHECK(sn->pending_ex[2].tag == JV_OBJECT &&
          sn->pending_ex[2].as.ptr == e.as.ptr);
    CHECK(sn->pending_ex[0].tag == JV_NULL &&
          sn->pending_ex[1].tag == JV_NULL);
    CHECK(sn->pending_ret[0].tag == JV_NULL &&
          sn->pending_ret[1].tag == JV_NULL &&
          sn->pending_ret[2].tag == JV_NULL);
    CHECK(!sn->frames[0].ret_pending && !sn->frames[1].ret_pending &&
          !sn->frames[2].ret_pending);
    CHECK(sn->scan_frame == 2 && sn->scan_entry == 1 && sn->scan_ip == 1);
    /* Zero-copy pointer transfer: the snapshot owns the exact old buffers. */
    CHECK(g_obs_frame_len == 3);
    CHECK(sn->stack == g_obs_stack);
    CHECK(sn->frames == g_obs_frames);
    CHECK(sn->pending_ex == g_obs_ex);
    CHECK(sn->pending_ret == g_obs_ret);
    CHECK(sn->stack_root != 0 && sn->ex_root != 0 && sn->ret_root != 0);
    /* s->vm was reset to its empty state. */
    CHECK(s->vm.stack == NULL && s->vm.frames == NULL &&
          s->vm.pending_ex == NULL && s->vm.pending_ret == NULL);
    CHECK(s->vm.stack_len == 0 && s->vm.stack_cap == 0 &&
          s->vm.frame_len == 0 && s->vm.frame_cap == 0);
    CHECK(s->vm.scan_frame == 0 && s->vm.scan_entry == 0 &&
          s->vm.scan_ip == 0);
    CHECK(!s->vm.running && s->vm.owner == NULL);
    CHECK(s->vm.stack_root == 0 && s->vm.ex_root == 0 && s->vm.ret_root == 0);

    /* Resume: END_FINALLY resumes the walk, crosses F1, outer F0 catches E. */
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    JValue r;
    CHECK(j_task_result(s, t, &r) == JR_OK);
    CHECK(r.tag == JV_OBJECT && r.as.ptr == e.as.ptr);
    CHECK(tt->snap == NULL);
    j_rt_free(s);
    printf("p15_pending_ex_snapshot: OK\n");
}

/* ---- RN-F-P-16: finally across suspension and await supersede ---- */

/* arity 0, locals 0.  Table:
 *   e0 FINALLY [0,2) handler 3       (covers LOAD_CONST E + THROW)
 *   e1 EXCEPT wildcard [0,8) handler 11
 * Body: LOAD_CONST E; THROW; RET;
 *       handler FINALLY: get g_handles[0]; AWAIT; POP; END_FINALLY;
 *       LOAD_NULL; RET;
 *       catch handler: RET (returns the exception operand). */
static JValue make_finally_await_fn(JState* s, const char* name, JValue e) {
    JValue k[4];
    k[0] = e;
    k[1] = mknative(s, "get-handle", 1, native_get_handle);
    k[2] = j_value_float(0.0);
    k[3] = j_value_null();
    uint32_t code[12];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_THROW, 0);
    code[2] = U(JO_RET, 0);
    code[3] = U(JO_LOAD_CONST, 1);
    code[4] = U(JO_LOAD_CONST, 2);
    code[5] = U(JO_CALL, 1);
    code[6] = U(JO_AWAIT, 0);
    code[7] = U(JO_POP, 0);
    code[8] = U(JO_END_FINALLY, 0);
    code[9] = U(JO_LOAD_NULL, 0);
    code[10] = U(JO_RET, 0);
    code[11] = U(JO_RET, 0);
    JValue fn = mkfn(s, name, 0, 0, k, 4, code, 12);
    JVmExEntry tab[2];
    tab[0] = mke(0, 2, 3, (uint32_t)JVX_FINALLY, 0);
    tab[1] = mke(0, 8, 11, (uint32_t)JVX_EXCEPT, 3);
    j_vm_function_set_ex_table(s, fn, tab, 2);
    return fn;
}

static void test_p16_finally_await_supersede(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue cls = mkclass(s, "FinErr", j_value_null());
    JValue e1 = mkthrow(s, cls, "old-pending", j_value_null());
    JValue e2 = mkthrow(s, cls, "new-thrown", j_value_null());
    JValue fn = make_finally_await_fn(s, "finally-await", e1);

    /* (a) Pending E1 survives an await suspension inside the FINALLY handler:
     * the awaited target succeeds, then END_FINALLY resumes E1's walk and the
     * enclosing wildcard handler returns E1. */
    JValue bfn = make_yield_const_ret_fn(s, "p16-b", j_value_float(55.0));
    JValue b;
    CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
    g_handles[0] = b;
    JValue a;
    CHECK(j_task_new(s, fn, NULL, 0, &a) == JR_OK);
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_WAITING);
    JTask* at = task_raw(a);
    CHECK(at->snap != NULL);
    CHECK(at->snap->pending_ex[0].tag == JV_OBJECT &&
          at->snap->pending_ex[0].as.ptr == e1.as.ptr);
    CHECK(at->snap->scan_frame == 0 && at->snap->scan_entry == 1 &&
          at->snap->scan_ip == 1);
    CHECK(j_task_state(s, b) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == b.as.ptr); /* yield */
    CHECK(j_task_drive(s).as.ptr == b.as.ptr); /* completes, wakes a */
    CHECK(j_task_state(s, a) == JT_READY);
    CHECK(at->resume_kind == JTRK_RESULT && at->resume_value.as.f == 55.0);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    JValue ra;
    CHECK(j_task_result(s, a, &ra) == JR_OK);
    CHECK(ra.tag == JV_OBJECT && ra.as.ptr == e1.as.ptr);

    /* (b) Await failure inside the FINALLY handler supersedes the suspended
     * E1: E2 is dispatched at the await unit and returned by the handler. */
    JValue b2fn = make_fail_throw_fn(s, "p16-b2", e2, false);
    JValue b2;
    CHECK(j_task_new(s, b2fn, NULL, 0, &b2) == JR_OK);
    g_handles[0] = b2;
    JValue a2;
    CHECK(j_task_new(s, fn, NULL, 0, &a2) == JR_OK);
    CHECK(j_task_start(s, a2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK(j_task_state(s, a2) == JT_WAITING);
    JTask* a2t = task_raw(a2);
    CHECK(a2t->snap != NULL);
    CHECK(a2t->snap->pending_ex[0].as.ptr == e1.as.ptr);
    CHECK(j_task_state(s, b2) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == b2.as.ptr);
    CHECK(j_task_state(s, b2) == JT_FAILED);
    CHECK(j_task_state(s, a2) == JT_READY);
    CHECK(a2t->resume_kind == JTRK_THROW);
    CHECK(a2t->resume_value.as.ptr == e2.as.ptr);
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK(j_task_state(s, a2) == JT_COMPLETED);
    JValue r2;
    CHECK(j_task_result(s, a2, &r2) == JR_OK);
    CHECK(r2.tag == JV_OBJECT && r2.as.ptr == e2.as.ptr);
    CHECK(r2.as.ptr != e1.as.ptr);
    CHECK(a2t->snap == NULL);
    j_rt_free(s);
    printf("p16_finally_await_supersede: OK\n");
}

/* ---- RN-F-P-17: ret_pending + pending_ret across a yield ---- */

static void test_p17_return_pending_snapshot(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue k2[2];
    k2[0] = j_value_float(5.0);
    k2[1] = j_value_float(12.5);
    uint32_t c2[10];
    c2[0] = U(JO_LOAD_CONST, 0);
    c2[1] = U(JO_STORE_LOCAL, 0);
    c2[2] = U(JO_LOAD_CONST, 1);
    c2[3] = U(JO_RET, 0);
    c2[4] = U(JO_LOAD_NULL, 0);
    c2[5] = U(JO_RET, 0);
    c2[6] = U(JO_YIELD, 0);
    c2[7] = U(JO_END_FINALLY, 0);
    c2[8] = U(JO_LOAD_NULL, 0);
    c2[9] = U(JO_RET, 0);
    JValue f2 = mkfn(s, "ret-f2", 0, 1, k2, 2, c2, 10);
    JVmExEntry ex2[1];
    ex2[0] = mke(2, 4, 6, (uint32_t)JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, f2, ex2, 1);

    JValue opstr = mkstr(s, "op1");
    JValue k1[3];
    k1[0] = j_value_float(5.0);
    k1[1] = opstr;
    k1[2] = f2;
    uint32_t c1[6];
    c1[0] = U(JO_LOAD_CONST, 0);
    c1[1] = U(JO_STORE_LOCAL, 0);
    c1[2] = U(JO_LOAD_CONST, 1);
    c1[3] = U(JO_LOAD_CONST, 2);
    c1[4] = U(JO_CALL, 0);
    c1[5] = U(JO_RET, 0);
    JValue f1 = mkfn(s, "ret-f1", 0, 1, k1, 3, c1, 6);

    JValue k0[2];
    k0[0] = j_value_float(9.0);
    k0[1] = f1;
    uint32_t c0[5];
    c0[0] = U(JO_LOAD_CONST, 0);
    c0[1] = U(JO_STORE_LOCAL, 0);
    c0[2] = U(JO_LOAD_CONST, 1);
    c0[3] = U(JO_CALL, 0);
    c0[4] = U(JO_RET, 0);
    JValue f0 = mkfn(s, "ret-f0", 0, 1, k0, 2, c0, 5);

    JValue t;
    CHECK(j_task_new(s, f0, NULL, 0, &t) == JR_OK);
    CHECK(j_task_start(s, t) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_READY);
    JTask* tt = task_raw(t);
    CHECK(tt->snap != NULL);
    JTaskSnapshot* sn = tt->snap;
    CHECK(sn->frame_len == 3 && sn->stack_len == 7);
    CHECK(sn->frames[0].base == 0 && sn->frames[1].base == 2 &&
          sn->frames[2].base == 5);
    CHECK(sn->frames[0].ip == 4 && sn->frames[1].ip == 5 &&
          sn->frames[2].ip == 7);
    CHECK(sn->frames[2].ret_pending);
    CHECK(!sn->frames[0].ret_pending && !sn->frames[1].ret_pending);
    CHECK(sn->pending_ret[2].tag == JV_FLOAT &&
          sn->pending_ret[2].as.f == 12.5);
    CHECK(sn->pending_ret[0].tag == JV_NULL &&
          sn->pending_ret[1].tag == JV_NULL);
    CHECK(sn->pending_ex[0].tag == JV_NULL &&
          sn->pending_ex[1].tag == JV_NULL &&
          sn->pending_ex[2].tag == JV_NULL);
    CHECK(sn->scan_frame == 2 && sn->scan_entry == 1 && sn->scan_ip == 3);
    CHECK(sn->stack[1].as.f == 9.0 && sn->stack[3].as.f == 5.0);
    CHECK(sn->stack[4].tag == JV_STRING &&
          sn->stack[4].as.ptr == opstr.as.ptr);
    CHECK(sn->stack[6].tag == JV_FLOAT && sn->stack[6].as.f == 5.0);

    /* Resume: END_FINALLY delivers the saved 12.5 as F2's return value; it
     * flows through F1 and F0 unchanged into the task result. */
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    JValue r;
    CHECK(j_task_result(s, t, &r) == JR_OK);
    CHECK(r.tag == JV_FLOAT && r.as.f == 12.5);
    CHECK(tt->snap == NULL);
    j_rt_free(s);
    printf("p17_return_pending_snapshot: OK\n");
}

/* ---- RN-F-P-18: independent snapshots and host j_vm_run in between ---- */

static JValue make_local_yield_fn(JState* s, const char* name, double a,
                                  double b) {
    JValue k[2];
    k[0] = j_value_float(a);
    k[1] = j_value_float(b);
    uint32_t code[7];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_STORE_LOCAL, 0);
    code[2] = U(JO_YIELD, 0);
    code[3] = U(JO_LOAD_LOCAL, 0);
    code[4] = U(JO_LOAD_CONST, 1);
    code[5] = U(JO_ADD, 0);
    code[6] = U(JO_RET, 0);
    return mkfn(s, name, 0, 1, k, 2, code, 7);
}

static void test_p18_independent_snapshots(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue f1 = make_local_yield_fn(s, "park1", 10.0, 0.5);
    JValue f2 = make_local_yield_fn(s, "park2", 20.0, 2.0);
    JValue t1, t2;
    CHECK(j_task_new(s, f1, NULL, 0, &t1) == JR_OK);
    CHECK(j_task_new(s, f2, NULL, 0, &t2) == JR_OK);
    CHECK(j_task_start(s, t1) == JR_OK);
    CHECK(j_task_start(s, t2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == t1.as.ptr);
    CHECK(j_task_state(s, t1) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == t2.as.ptr);
    CHECK(j_task_state(s, t2) == JT_READY);
    JTask* a = task_raw(t1);
    JTask* b = task_raw(t2);
    CHECK(a->snap != NULL && b->snap != NULL);
    CHECK(a->snap != b->snap);
    CHECK(a->snap->stack != b->snap->stack);
    CHECK(a->snap->frames != b->snap->frames);
    CHECK(a->snap->stack[1].tag == JV_FLOAT &&
          a->snap->stack[1].as.f == 10.0);
    CHECK(b->snap->stack[1].tag == JV_FLOAT &&
          b->snap->stack[1].as.f == 20.0);
    JValue* saved_stack_a = a->snap->stack;
    JValue* saved_stack_b = b->snap->stack;
    CHECK(s->tasks.len == 2);

    /* Host direct run between slices: independent of the parked snapshots. */
    JValue direct = make_const_ret_fn(s, "direct", j_value_float(123.0));
    JValue dout = j_value_null();
    CHECK(j_vm_run(s, direct, NULL, 0, &dout) == JR_OK);
    CHECK(dout.tag == JV_FLOAT && dout.as.f == 123.0);
    check_error(s, JR_OK, j_value_null(), 0, 0);
    CHECK(j_task_state(s, t1) == JT_READY && j_task_state(s, t2) == JT_READY);
    CHECK(a->snap != NULL && a->snap->stack == saved_stack_a);
    CHECK(b->snap != NULL && b->snap->stack == saved_stack_b);
    CHECK(s->tasks.len == 2);

    CHECK(j_task_drive(s).as.ptr == t1.as.ptr);
    CHECK(j_task_state(s, t1) == JT_COMPLETED);
    JValue r;
    CHECK(j_task_result(s, t1, &r) == JR_OK);
    CHECK(r.tag == JV_FLOAT && r.as.f == 10.5);
    CHECK(j_task_drive(s).as.ptr == t2.as.ptr);
    CHECK(j_task_state(s, t2) == JT_COMPLETED);
    CHECK(j_task_result(s, t2, &r) == JR_OK);
    CHECK(r.tag == JV_FLOAT && r.as.f == 22.0);

    /* A WAITING task and a READY parked task coexisting across a host run. */
    JValue tfn = make_yield_const_ret_fn(s, "p18-target", j_value_float(6.0));
    JValue wfn = make_await_ret_fn(s, "p18-waiter");
    JValue target, waiter;
    CHECK(j_task_new(s, tfn, NULL, 0, &target) == JR_OK);
    CHECK(j_task_new(s, wfn, &target, 1, &waiter) == JR_OK);
    CHECK(j_task_start(s, waiter) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == waiter.as.ptr);
    CHECK(j_task_state(s, waiter) == JT_WAITING);
    CHECK(j_task_state(s, target) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == target.as.ptr);
    CHECK(j_task_state(s, target) == JT_READY);
    dout = j_value_null();
    CHECK(j_vm_run(s, direct, NULL, 0, &dout) == JR_OK);
    CHECK(dout.as.f == 123.0);
    CHECK(j_task_state(s, waiter) == JT_WAITING);
    CHECK(j_task_state(s, target) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == target.as.ptr);
    CHECK(j_task_state(s, target) == JT_COMPLETED);
    CHECK(j_task_state(s, waiter) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == waiter.as.ptr);
    CHECK(j_task_state(s, waiter) == JT_COMPLETED);
    CHECK(j_task_result(s, waiter, &r) == JR_OK);
    CHECK(r.tag == JV_FLOAT && r.as.f == 6.0);
    CHECK(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
    printf("p18_independent_snapshots: OK\n");
}

/* ---- RN-F-P-19: limits are live on resume ---- */

static void test_p19_resume_live_limits(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* (a) max_depth narrowed below the suspended frame count: resume works;
     * only the next CALL that builds a frame over the limit fails. */
    JValue probe = mknative(s, "probe19", 0, native_step_probe);
    JValue bfn = make_const_ret_fn(s, "b19", j_value_float(5.0));
    JValue b;
    CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
    JValue gfn = make_const_ret_fn(s, "g19", j_value_float(1.0));
    JValue kf1[2];
    kf1[0] = b;      /* safe before start: the task handle sits in a constant */
    kf1[1] = probe;
    uint32_t cf1[7];
    cf1[0] = U(JO_LOAD_CONST, 0);
    cf1[1] = U(JO_AWAIT, 0);
    cf1[2] = U(JO_LOAD_CONST, 1);
    cf1[3] = U(JO_CALL, 0);
    cf1[4] = U(JO_POP, 0);
    cf1[5] = U(JO_LOAD_NULL, 0);
    cf1[6] = U(JO_RET, 0);
    JValue f1 = mkfn(s, "depth-f1", 0, 0, kf1, 2, cf1, 7);
    JValue k0[2];
    k0[0] = f1;
    k0[1] = gfn;
    uint32_t c0[6];
    c0[0] = U(JO_LOAD_CONST, 0);
    c0[1] = U(JO_CALL, 0);
    c0[2] = U(JO_POP, 0);
    c0[3] = U(JO_LOAD_CONST, 1);
    c0[4] = U(JO_CALL, 0);
    c0[5] = U(JO_RET, 0);
    JValue f0 = mkfn(s, "depth-f0", 0, 0, k0, 2, c0, 6);
    JValue ta;
    CHECK(j_task_new(s, f0, NULL, 0, &ta) == JR_OK);
    CHECK(j_task_start(s, ta) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == ta.as.ptr);
    CHECK(j_task_state(s, ta) == JT_WAITING);
    CHECK(task_raw(ta)->snap != NULL &&
          task_raw(ta)->snap->frame_len == 2);
    CHECK(j_task_state(s, b) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK(j_task_state(s, ta) == JT_READY);
    j_vm_set_limits(s, 0, 1, 0);
    g_probe_hits = 0;
    CHECK(j_task_drive(s).as.ptr == ta.as.ptr);
    CHECK(g_probe_hits == 1); /* resume + delivery + probe all ran */
    CHECK(j_task_state(s, ta) == JT_FAILED);
    CHECK(task_raw(ta)->error == JR_ERR_VM_STACK_OVERFLOW);
    CHECK(task_raw(ta)->snap == NULL);
    check_error(s, JR_ERR_VM_STACK_OVERFLOW, f0, 4, 0);
    /* The depth check is live in both directions: a full default succeeds. */
    j_vm_set_limits(s, 0, 0, 0);
    j_rt_free(s);

    s = j_rt_new();
    CHECK(s != NULL);
    JValue b2fn = make_const_ret_fn(s, "b19b", j_value_float(5.0));
    JValue b2;
    CHECK(j_task_new(s, b2fn, NULL, 0, &b2) == JR_OK);
    JValue g2fn = make_const_ret_fn(s, "g19b", j_value_float(1.0));
    JValue kf12[2];
    kf12[0] = b2;
    kf12[1] = mknative(s, "probe19b", 0, native_step_probe);
    JValue f12 = mkfn(s, "depth-f1b", 0, 0, kf12, 2, cf1, 7);
    JValue k02[2];
    k02[0] = f12;
    k02[1] = g2fn;
    JValue f02 = mkfn(s, "depth-f0b", 0, 0, k02, 2, c0, 6);
    JValue ta2;
    CHECK(j_task_new(s, f02, NULL, 0, &ta2) == JR_OK);
    CHECK(j_task_start(s, ta2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == ta2.as.ptr);
    CHECK(j_task_state(s, ta2) == JT_WAITING);
    CHECK(j_task_drive(s).as.ptr == b2.as.ptr);
    CHECK(j_task_state(s, ta2) == JT_READY);
    g_probe_hits = 0;
    CHECK(j_task_drive(s).as.ptr == ta2.as.ptr);
    CHECK(g_probe_hits == 1);
    CHECK(j_task_state(s, ta2) == JT_COMPLETED);
    j_rt_free(s);

    /* (b) max_stack_slots narrowed below the suspended stack length: resume
     * itself succeeds when no push is needed; the next push over the limit
     * fails with VM_STACK_OVERFLOW. */
    s = j_rt_new();
    CHECK(s != NULL);
    JValue ks[3];
    ks[0] = j_value_float(1.0);
    ks[1] = j_value_float(2.0);
    ks[2] = j_value_float(3.0);
    uint32_t ca[8];
    ca[0] = U(JO_LOAD_CONST, 0);
    ca[1] = U(JO_STORE_LOCAL, 0);
    ca[2] = U(JO_LOAD_CONST, 1);
    ca[3] = U(JO_STORE_LOCAL, 1);
    ca[4] = U(JO_LOAD_CONST, 2);
    ca[5] = U(JO_YIELD, 0);
    ca[6] = U(JO_RET, 0);
    ca[7] = U(JO_NOP, 0);
    JValue fa = mkfn(s, "slots-quiet", 0, 2, ks, 3, ca, 7);
    uint32_t cb[8];
    cb[0] = U(JO_LOAD_CONST, 0);
    cb[1] = U(JO_STORE_LOCAL, 0);
    cb[2] = U(JO_LOAD_CONST, 1);
    cb[3] = U(JO_STORE_LOCAL, 1);
    cb[4] = U(JO_LOAD_CONST, 2);
    cb[5] = U(JO_YIELD, 0);
    cb[6] = U(JO_LOAD_NULL, 0);
    cb[7] = U(JO_RET, 0);
    JValue fb = mkfn(s, "slots-push", 0, 2, ks, 3, cb, 8);
    JValue qa, qb;
    CHECK(j_task_new(s, fa, NULL, 0, &qa) == JR_OK);
    CHECK(j_task_new(s, fb, NULL, 0, &qb) == JR_OK);
    CHECK(j_task_start(s, qa) == JR_OK);
    CHECK(j_task_start(s, qb) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == qa.as.ptr);
    CHECK(j_task_state(s, qa) == JT_READY);
    CHECK(task_raw(qa)->snap != NULL && task_raw(qa)->snap->stack_len == 4);
    CHECK(j_task_drive(s).as.ptr == qb.as.ptr);
    CHECK(j_task_state(s, qb) == JT_READY);
    CHECK(task_raw(qb)->snap != NULL && task_raw(qb)->snap->stack_len == 4);
    j_vm_set_limits(s, 0, 0, 2); /* below the frozen suspension length 4 */
    CHECK(j_task_drive(s).as.ptr == qa.as.ptr);
    CHECK(j_task_state(s, qa) == JT_COMPLETED); /* resume did not fail */
    JValue rq;
    CHECK(j_task_result(s, qa, &rq) == JR_OK);
    CHECK(rq.tag == JV_FLOAT && rq.as.f == 3.0);
    CHECK(j_task_drive(s).as.ptr == qb.as.ptr);
    CHECK(j_task_state(s, qb) == JT_FAILED);
    CHECK(task_raw(qb)->error == JR_ERR_VM_STACK_OVERFLOW);
    CHECK(task_raw(qb)->snap == NULL);
    check_error(s, JR_ERR_VM_STACK_OVERFLOW, fb, 6, 0);
    j_vm_set_limits(s, 0, 0, 0);
    j_rt_free(s);
    printf("p19_resume_live_limits: OK\n");
}

/* ---- RN-F-N-01: await of a non-task handle ---- */

static void test_n01_await_bad_tag(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue fn = make_await_finally_fn(s, "bad-handle-await");
    uint32_t lines[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    j_vm_function_set_line_table(s, fn, lines);
    JValue bads[5];
    bads[0] = j_value_float(1.25);
    bads[1] = j_value_null();
    bads[2] = j_value_bool(true);
    bads[3] = mkstr(s, "not-a-task");
    bads[4] = mkclass(s, "NotATask", j_value_null());
    for (size_t i = 0; i < 5; ++i) {
        log_reset();
        JValue t;
        CHECK(j_task_new(s, fn, &bads[i], 1, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_FAILED);
        CHECK(task_raw(t)->error == JR_ERR_BAD_TAG);
        CHECK(task_raw(t)->exception.tag == JV_NULL);
        CHECK(task_raw(t)->snap == NULL);
        CHECK(g_log_len == 0); /* the FINALLY handler was never consulted */
        check_error(s, JR_ERR_BAD_TAG, fn, 1, 2);
    }
    /* JV_NULL as the awaited value is also a bad tag (not an underflow). */
    j_rt_free(s);
    printf("n01_await_bad_tag: OK\n");
}

/* ---- RN-F-N-02: await underflow; yield has no underflow path ---- */

static void test_n02_await_underflow_yield_ok(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    uint32_t ucode[2] = {U(JO_AWAIT, 0), U(JO_RET, 0)};
    JValue ufn = mkfn(s, "await-underflow", 0, 0, NULL, 0, ucode, 2);
    uint32_t ulines[2] = {5, 6};
    j_vm_function_set_line_table(s, ufn, ulines);
    JValue t;
    CHECK(j_task_new(s, ufn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_start(s, t) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_FAILED);
    CHECK(task_raw(t)->error == JR_ERR_VM_STACK_OVERFLOW);
    CHECK(task_raw(t)->exception.tag == JV_NULL);
    CHECK(task_raw(t)->snap == NULL);
    check_error(s, JR_ERR_VM_STACK_OVERFLOW, ufn, 0, 5);

    uint32_t ycode[2] = {U(JO_YIELD, 0), U(JO_RET, 0)};
    JValue yfn = mkfn(s, "yield-empty-area", 0, 0, NULL, 0, ycode, 2);
    JValue y;
    CHECK(j_task_new(s, yfn, NULL, 0, &y) == JR_OK);
    CHECK(j_task_start(s, y) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == y.as.ptr);
    CHECK(j_task_state(s, y) == JT_READY);
    CHECK(task_raw(y)->snap != NULL &&
          task_raw(y)->snap->stack_len == 1); /* only the fn slot */
    CHECK(j_task_drive(s).as.ptr == y.as.ptr);
    CHECK(j_task_state(s, y) == JT_COMPLETED);
    JValue ry;
    CHECK(j_task_result(s, y, &ry) == JR_OK);
    CHECK(ry.tag == JV_NULL);
    j_rt_free(s);
    printf("n02_await_underflow_yield_ok: OK\n");
}

/* ---- RN-F-N-03: await/yield without a task context (direct j_vm_run) ---- */

static void test_n03_direct_run_bad_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    log_reset();
    JValue k[3];
    k[0] = mknative(s, "log-cb", 1, native_log);
    k[1] = mkstr(s, "F");
    k[2] = j_value_null();

    /* Await with a non-empty operand area: the context check fires. */
    uint32_t acode[10];
    acode[0] = U(JO_LOAD_NULL, 0);
    acode[1] = U(JO_AWAIT, 0);
    acode[2] = U(JO_LOAD_NULL, 0);
    acode[3] = U(JO_RET, 0);
    acode[4] = U(JO_LOAD_CONST, 0);
    acode[5] = U(JO_LOAD_CONST, 1);
    acode[6] = U(JO_CALL, 1);
    acode[7] = U(JO_POP, 0);
    acode[8] = U(JO_END_FINALLY, 0);
    acode[9] = U(JO_RET, 0);
    JValue afn = mkfn(s, "direct-await", 0, 0, k, 3, acode, 10);
    uint32_t alines[10] = {11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
    j_vm_function_set_line_table(s, afn, alines);
    JVmExEntry atab[1];
    atab[0] = mke(0, 2, 4, (uint32_t)JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, afn, atab, 1);
    JValue out = j_value_float(77.0);
    CHECK(j_vm_run(s, afn, NULL, 0, &out) == JR_ERR_BAD_STATE);
    CHECK(out.tag == JV_FLOAT && out.as.f == 77.0); /* *out not written */
    check_error(s, JR_ERR_BAD_STATE, afn, 1, 12);
    CHECK(g_log_len == 0);
    CHECK(!s->vm.running && s->vm.owner == NULL);

    /* Yield: no stack interaction, context check only. */
    uint32_t ycode[9];
    ycode[0] = U(JO_YIELD, 0);
    ycode[1] = U(JO_LOAD_NULL, 0);
    ycode[2] = U(JO_RET, 0);
    ycode[3] = U(JO_LOAD_CONST, 0);
    ycode[4] = U(JO_LOAD_CONST, 1);
    ycode[5] = U(JO_CALL, 1);
    ycode[6] = U(JO_POP, 0);
    ycode[7] = U(JO_END_FINALLY, 0);
    ycode[8] = U(JO_RET, 0);
    JValue yfn = mkfn(s, "direct-yield", 0, 0, k, 3, ycode, 9);
    uint32_t ylines[9] = {21, 22, 23, 24, 25, 26, 27, 28, 29};
    j_vm_function_set_line_table(s, yfn, ylines);
    JVmExEntry ytab[1];
    ytab[0] = mke(0, 1, 3, (uint32_t)JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, yfn, ytab, 1);
    out = j_value_float(88.0);
    CHECK(j_vm_run(s, yfn, NULL, 0, &out) == JR_ERR_BAD_STATE);
    CHECK(out.tag == JV_FLOAT && out.as.f == 88.0);
    check_error(s, JR_ERR_BAD_STATE, yfn, 0, 21);
    CHECK(g_log_len == 0);
    CHECK(!s->vm.running && s->vm.owner == NULL);
    /* The runtime is still usable after the aborted direct run. */
    JValue simple = make_const_ret_fn(s, "after-bad", j_value_float(1.0));
    out = j_value_null();
    CHECK(j_vm_run(s, simple, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT && out.as.f == 1.0);
    j_rt_free(s);
    printf("n03_direct_run_bad_state: OK\n");
}

/* ---- RN-F-N-04: self-wait and wait-chain cycles ---- */

static void test_n04_deadlock_cycles(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Self-wait. */
    JValue selffn = make_get_await_ret_fn(s, "self-await", 0.0);
    JValue st;
    CHECK(j_task_new(s, selffn, NULL, 0, &st) == JR_OK);
    g_handles[0] = st;
    CHECK(j_task_start(s, st) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == st.as.ptr);
    CHECK(j_task_state(s, st) == JT_FAILED);
    CHECK(task_raw(st)->error == JR_ERR_DEADLOCK);
    CHECK(task_raw(st)->exception.tag == JV_NULL);
    CHECK(task_raw(st)->snap == NULL);
    CHECK(task_raw(st)->waiters == NULL && task_raw(st)->waiter_len == 0);
    CHECK(task_raw(st)->wait_target.tag == JV_NULL);
    check_error(s, JR_ERR_DEADLOCK, selffn, 3, 0);

    /* A waits B, B waits A: the second edge is rejected. */
    JValue fa = make_get_await_ret_fn(s, "cycle-a", 1.0);
    JValue fb = make_get_await_ret_fn(s, "cycle-b", 0.0);
    JValue a, b;
    CHECK(j_task_new(s, fa, NULL, 0, &a) == JR_OK);
    CHECK(j_task_new(s, fb, NULL, 0, &b) == JR_OK);
    g_handles[0] = a;
    g_handles[1] = b;
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_start(s, b) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_WAITING);
    CHECK(task_raw(b)->waiters != NULL && task_raw(b)->waiter_len == 1 &&
          task_raw(b)->waiters[0].as.ptr == a.as.ptr);
    CHECK(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK(j_task_state(s, b) == JT_FAILED);
    CHECK(task_raw(b)->error == JR_ERR_DEADLOCK);
    CHECK(task_raw(b)->exception.tag == JV_NULL);
    CHECK(task_raw(b)->snap == NULL);
    CHECK(task_raw(b)->wait_target.tag == JV_NULL);
    CHECK(task_raw(b)->waiters == NULL && task_raw(b)->waiter_len == 0);
    /* The rejected edge did not register B on A's waiter list. */
    CHECK(task_raw(a)->waiters == NULL && task_raw(a)->waiter_len == 0);
    /* Earlier waiter A is woken by B's terminal failure delivery. */
    CHECK(j_task_state(s, a) == JT_READY);
    CHECK(task_raw(a)->resume_kind == JTRK_ERROR);
    CHECK(task_raw(a)->resume_error == JR_ERR_DEADLOCK);
    CHECK(task_raw(a)->wait_target.tag == JV_NULL);
    check_error(s, JR_ERR_DEADLOCK, fb, 3, 0);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_FAILED);
    CHECK(task_raw(a)->error == JR_ERR_DEADLOCK);
    CHECK(task_raw(a)->exception.tag == JV_NULL);
    CHECK(task_raw(a)->snap == NULL);
    check_error(s, JR_ERR_DEADLOCK, fa, 3, 0);

    /* Three-task ring A -> B -> C -> A: C (last edge) fails; the error then
     * propagates through normal terminal delivery to B and A. */
    JValue f3a = make_get_await_ret_fn(s, "ring-a", 1.0);
    JValue f3b = make_get_await_ret_fn(s, "ring-b", 2.0);
    JValue f3c = make_get_await_ret_fn(s, "ring-c", 0.0);
    JValue ra, rb, rc;
    CHECK(j_task_new(s, f3a, NULL, 0, &ra) == JR_OK);
    CHECK(j_task_new(s, f3b, NULL, 0, &rb) == JR_OK);
    CHECK(j_task_new(s, f3c, NULL, 0, &rc) == JR_OK);
    g_handles[0] = ra;
    g_handles[1] = rb;
    g_handles[2] = rc;
    CHECK(j_task_start(s, ra) == JR_OK);
    CHECK(j_task_start(s, rb) == JR_OK);
    CHECK(j_task_start(s, rc) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == ra.as.ptr);
    CHECK(j_task_state(s, ra) == JT_WAITING);
    CHECK(j_task_drive(s).as.ptr == rb.as.ptr);
    CHECK(j_task_state(s, rb) == JT_WAITING);
    CHECK(task_raw(ra)->waiters == NULL); /* no edge C->A registered */
    CHECK(j_task_drive(s).as.ptr == rc.as.ptr);
    CHECK(j_task_state(s, rc) == JT_FAILED);
    CHECK(task_raw(rc)->error == JR_ERR_DEADLOCK);
    check_error(s, JR_ERR_DEADLOCK, f3c, 3, 0);
    CHECK(j_task_state(s, rb) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == rb.as.ptr);
    CHECK(j_task_state(s, rb) == JT_FAILED);
    CHECK(task_raw(rb)->error == JR_ERR_DEADLOCK);
    check_error(s, JR_ERR_DEADLOCK, f3b, 3, 0);
    CHECK(j_task_state(s, ra) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == ra.as.ptr);
    CHECK(j_task_state(s, ra) == JT_FAILED);
    CHECK(task_raw(ra)->error == JR_ERR_DEADLOCK);
    check_error(s, JR_ERR_DEADLOCK, f3a, 3, 0);
    /* No snapshot/waiter residue remains on any deadlocked task. */
    JValue ring[3];
    ring[0] = ra;
    ring[1] = rb;
    ring[2] = rc;
    for (size_t i = 0; i < 3; ++i) {
        JTask* rt = task_raw(ring[i]);
        CHECK(rt->state == JT_FAILED && rt->error == JR_ERR_DEADLOCK);
        CHECK(rt->snap == NULL && rt->waiters == NULL &&
              rt->waiter_len == 0 && rt->waiter_root == 0);
        CHECK(rt->wait_target.tag == JV_NULL);
        CHECK(rt->exception.tag == JV_NULL && rt->result.tag == JV_NULL);
    }
    CHECK(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
    printf("n04_deadlock_cycles: OK\n");
}

/* ---- RN-F-N-05: validator extension ---- */

static void validate_probe(JState* s, uint32_t unit_value, bool expect_ok) {
    JValue fn = mkfn(s, "vprobe", 0, 0, NULL, 0, &unit_value, 1);
    JResult r = j_vm_validate(s, fn);
    if (expect_ok) {
        CHECK(r == JR_OK);
        CHECK(j_vm_function_is_validated(s, fn) == true);
    } else {
        CHECK(r == JR_ERR_BAD_ENCODING);
        CHECK(j_vm_function_is_validated(s, fn) == false);
        check_error(s, JR_ERR_BAD_ENCODING, fn, 0, 0);
    }
}

static void test_n05_validation(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    validate_probe(s, U((JOp)0x4F, 0), false);
    validate_probe(s, U((JOp)0xFF, 0), false);
    validate_probe(s, U(JO_AWAIT, 0), true);
    validate_probe(s, U(JO_YIELD, 0), true);
    validate_probe(s, U(JO_AWAIT, 1), false);
    validate_probe(s, U(JO_YIELD, 1), false);
    validate_probe(s, U(JO_AWAIT, 0x00FFFFFFu), false);
    validate_probe(s, U(JO_YIELD, 0x00800000u), false);
    validate_probe(s, U(JO_END_FINALLY, 0), true);

    /* A task body containing both opcodes validates and constructs. */
    uint32_t okcode[3] = {U(JO_YIELD, 0), U(JO_AWAIT, 0), U(JO_RET, 0)};
    JValue okfn = mkfn(s, "valid-await-yield", 0, 0, NULL, 0, okcode, 3);
    CHECK(j_vm_validate(s, okfn) == JR_OK);
    CHECK(j_vm_function_is_validated(s, okfn) == true);
    JValue t;
    CHECK(j_task_new(s, okfn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_state(s, t) == JT_PENDING);
    CHECK(j_vm_validate(s, okfn) == JR_OK);

    /* Module registration also accepts the new opcodes. */
    JValue module = j_vm_module_new(s, mkstr(s, "suspend-mod"));
    uint32_t modcode[2] = {U(JO_AWAIT, 0), U(JO_RET, 0)};
    JValue mfn = mkfn(s, "mod-await", 0, 0, NULL, 0, modcode, 2);
    CHECK(j_vm_module_add_function(s, module, mfn) == JR_OK);
    CHECK(j_vm_module_function_count(s, module) == 1);

    /* Operand-nonzero errors report the unit index; the line table applies. */
    uint32_t badc[1] = {U(JO_AWAIT, 7)};
    JValue bfn = mkfn(s, "bad-await-operand", 0, 0, NULL, 0, badc, 1);
    uint32_t lines[1] = {33};
    j_vm_function_set_line_table(s, bfn, lines);
    CHECK(j_vm_validate(s, bfn) == JR_ERR_BAD_ENCODING);
    check_error(s, JR_ERR_BAD_ENCODING, bfn, 0, 33);
    j_rt_free(s);
    printf("n05_validation: OK\n");
}

/* ---- RN-F-N-06: host await reports a stuck scheduler ---- */

static void test_n06_host_await_deadlock(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue tfn = make_yield_const_ret_fn(s, "stuck-target", j_value_float(1.0));
    JValue wfn = make_await_ret_fn(s, "stuck-waiter");
    JValue t, w;
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_new(s, wfn, &t, 1, &w) == JR_OK);
    CHECK(j_task_start(s, w) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_WAITING);
    CHECK(j_task_state(s, t) == JT_READY);
    CHECK(s->tasks.len == 1);

    /* Give last_error a known non-OK value so "not written" is observable. */
    uint32_t badc[1] = {U((JOp)0x4F, 0)};
    JValue bad = mkfn(s, "last-error-sentinel", 0, 0, NULL, 0, badc, 1);
    CHECK(j_vm_validate(s, bad) == JR_ERR_BAD_ENCODING);
    JVmErrorInfo before, after;
    j_vm_last_error(s, &before);
    CHECK(before.code == JR_ERR_BAD_ENCODING);

    /* White-box: the frozen no-cycle invariant means a live WAITING target
     * always has a READY root in the FIFO.  To exercise the defensive stuck
     * branch, empty the FIFO while the target stays WAITING. */
    force_empty_ready_fifo(s);
    JValue out = j_value_float(55.0);
    CHECK(j_task_await(s, w, &out) == JR_ERR_DEADLOCK);
    j_vm_last_error(s, &after);
    CHECK(after.code == before.code);
    CHECK(after.fn.tag == before.fn.tag &&
          after.fn.as.ptr == before.fn.as.ptr);
    CHECK(after.ip == before.ip && after.line == before.line);
    CHECK(out.tag == JV_FLOAT && out.as.f == 55.0); /* *out untouched */
    /* No additional side effects: target stays WAITING, root target READY. */
    CHECK(j_task_state(s, w) == JT_WAITING);
    CHECK(j_task_state(s, t) == JT_READY);
    CHECK(task_raw(w)->snap != NULL);
    j_rt_free(s);
    printf("n06_host_await_deadlock: OK\n");
}

/* ---- RN-F-N-07: cancel WAITING in full order ---- */

static void test_n07_cancel_waiting_order(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    log_reset();
    JValue tfn = make_yield_const_ret_fn(s, "cancel-target", j_value_float(9.0));
    JValue wfn = make_await_ret_fn(s, "cancel-waiter");
    JValue v1fn = make_await_finally_fn(s, "cancel-v1");
    JValue v2fn = make_await_ret_fn(s, "cancel-v2");
    JValue t, w1, w2, w3, v1, v2;
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_new(s, wfn, &t, 1, &w1) == JR_OK);
    CHECK(j_task_new(s, wfn, &t, 1, &w2) == JR_OK);
    CHECK(j_task_new(s, wfn, &t, 1, &w3) == JR_OK);
    CHECK(j_task_new(s, v1fn, &w2, 1, &v1) == JR_OK);
    CHECK(j_task_new(s, v2fn, &w2, 1, &v2) == JR_OK);

    /* The first waiter auto-starts the PENDING target at the FIFO tail. */
    CHECK(j_task_start(s, w1) == JR_OK);
    CHECK(j_task_start(s, w2) == JR_OK);
    CHECK(j_task_start(s, w3) == JR_OK);
    CHECK(j_task_start(s, v1) == JR_OK);
    CHECK(j_task_start(s, v2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == w1.as.ptr);
    CHECK(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK(j_task_drive(s).as.ptr == w3.as.ptr);
    CHECK(j_task_drive(s).as.ptr == v1.as.ptr);
    CHECK(j_task_drive(s).as.ptr == v2.as.ptr);
    JTask* tt = task_raw(t);
    JTask* w2t = task_raw(w2);
    CHECK(tt->state == JT_READY && tt->waiter_len == 3);
    CHECK(tt->waiters[0].as.ptr == w1.as.ptr &&
          tt->waiters[1].as.ptr == w2.as.ptr &&
          tt->waiters[2].as.ptr == w3.as.ptr);
    CHECK(w2t->state == JT_WAITING && w2t->waiter_len == 2);
    CHECK(w2t->waiters[0].as.ptr == v1.as.ptr &&
          w2t->waiters[1].as.ptr == v2.as.ptr);
    CHECK(j_task_state(s, w1) == JT_WAITING &&
          j_task_state(s, w3) == JT_WAITING &&
          j_task_state(s, v1) == JT_WAITING &&
          j_task_state(s, v2) == JT_WAITING);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == t.as.ptr);

    JTaskSnapshot* old_snap = w2t->snap;
    CHECK(old_snap != NULL);
    JValue** bases[4];
    bases[0] = &old_snap->stack;
    bases[1] = &old_snap->pending_ex;
    bases[2] = &old_snap->pending_ret;
    bases[3] = &old_snap->act_values;
    size_t used_before = count_used_buffers(s);
    CHECK(used_before == 23); /* queue + T waiters + W2 waiters + 5*4 snap (E-05 act_values root) */

    CHECK(j_task_cancel(s, w2) == JR_OK);
    /* 1. removed from the target's waiter list, remaining order intact. */
    CHECK(tt->waiter_len == 2 && tt->waiters[0].as.ptr == w1.as.ptr &&
          tt->waiters[1].as.ptr == w3.as.ptr);
    /* 2. snapshot discarded; no root registry entry keeps a snapshot base. */
    CHECK(w2t->snap == NULL);
    size_t used_after = count_used_buffers(s);
    CHECK(used_after == used_before - 5);
    for (size_t i = 0; i < s->buffer_len; ++i) {
        if (!s->buffers[i].used) continue;
        CHECK(s->buffers[i].base != bases[0]);
        CHECK(s->buffers[i].base != bases[1]);
        CHECK(s->buffers[i].base != bases[2]);
        CHECK(s->buffers[i].base != bases[3]);
    }
    /* 3. terminal fields frozen once. */
    CHECK(w2t->state == JT_CANCELLED && w2t->error == JR_ERR_CANCELLED);
    CHECK(w2t->result.tag == JV_NULL && w2t->exception.tag == JV_NULL);
    CHECK(w2t->wait_target.tag == JV_NULL);
    /* 4. its own waiters were woken in order and appended to the FIFO tail. */
    CHECK(w2t->waiters == NULL && w2t->waiter_len == 0 &&
          w2t->waiter_cap == 0 && w2t->waiter_root == 0);
    CHECK(s->tasks.len == 3);
    CHECK(s->tasks.items[0].as.ptr == t.as.ptr &&
          s->tasks.items[1].as.ptr == v1.as.ptr &&
          s->tasks.items[2].as.ptr == v2.as.ptr);
    CHECK(j_task_state(s, v1) == JT_READY &&
          j_task_state(s, v2) == JT_READY);
    CHECK(task_raw(v1)->resume_kind == JTRK_ERROR &&
          task_raw(v1)->resume_error == JR_ERR_CANCELLED &&
          task_raw(v1)->resume_value.tag == JV_NULL);
    CHECK(task_raw(v2)->resume_kind == JTRK_ERROR &&
          task_raw(v2)->resume_error == JR_ERR_CANCELLED);
    CHECK(task_raw(v1)->wait_target.tag == JV_NULL &&
          task_raw(v2)->wait_target.tag == JV_NULL);
    CHECK(task_raw(w1)->wait_target.as.ptr == t.as.ptr &&
          task_raw(w3)->wait_target.as.ptr == t.as.ptr);

    /* Target yields, then the two cancelled-delivered waiters fail without
     * consulting their tables (v1's FINALLY handler would log 'F'). */
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == v1.as.ptr);
    CHECK(j_task_state(s, v1) == JT_FAILED);
    CHECK(task_raw(v1)->error == JR_ERR_CANCELLED);
    CHECK(task_raw(v1)->exception.tag == JV_NULL);
    CHECK(task_raw(v1)->snap == NULL);
    CHECK(g_log_len == 0);
    CHECK(j_task_drive(s).as.ptr == v2.as.ptr);
    CHECK(j_task_state(s, v2) == JT_FAILED);
    CHECK(task_raw(v2)->error == JR_ERR_CANCELLED);
    CHECK(task_raw(v2)->exception.tag == JV_NULL);
    CHECK(g_log_len == 0);

    /* Target completes; the two remaining waiters wake in original order. */
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    CHECK(tt->waiter_len == 0 && tt->waiters == NULL && tt->waiter_root == 0);
    CHECK(s->tasks.len == 2);
    CHECK(s->tasks.items[0].as.ptr == w1.as.ptr &&
          s->tasks.items[1].as.ptr == w3.as.ptr);
    CHECK(j_task_drive(s).as.ptr == w1.as.ptr);
    CHECK(j_task_drive(s).as.ptr == w3.as.ptr);
    JValue r;
    CHECK(j_task_result(s, w1, &r) == JR_OK && r.tag == JV_FLOAT &&
          r.as.f == 9.0);
    CHECK(j_task_result(s, w3, &r) == JR_OK && r.tag == JV_FLOAT &&
          r.as.f == 9.0);
    CHECK(task_raw(w1)->waiter_len == 0 && task_raw(w1)->waiters == NULL);
    CHECK(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
    printf("n07_cancel_waiting_order: OK\n");
}

/* ---- RN-F-N-08: cancel READY-with-snapshot / RUNNING / terminal ---- */

static void test_n08_cancel_bounds(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* READY carrying a yield snapshot: cancel discards the snapshot. */
    JValue yfn = make_yield_const_ret_fn(s, "cancel-ready-snap", j_value_float(4.0));
    JValue y;
    CHECK(j_task_new(s, yfn, NULL, 0, &y) == JR_OK);
    CHECK(j_task_start(s, y) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == y.as.ptr);
    CHECK(j_task_state(s, y) == JT_READY);
    CHECK(task_raw(y)->snap != NULL);
    CHECK(j_task_cancel(s, y) == JR_OK);
    CHECK(j_task_state(s, y) == JT_CANCELLED);
    CHECK(task_raw(y)->error == JR_ERR_CANCELLED);
    CHECK(task_raw(y)->snap == NULL);
    CHECK(task_raw(y)->result.tag == JV_NULL &&
          task_raw(y)->exception.tag == JV_NULL);
    CHECK(s->tasks.len == 0);
    CHECK(j_task_cancel(s, y) == JR_ERR_BAD_STATE);
    CHECK(j_task_state(s, y) == JT_CANCELLED);

    /* RUNNING: a native callback tries to cancel its own task. */
    JValue k[1];
    k[0] = mknative(s, "cancel-self", 0, native_cancel_self);
    uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_RET, 0)};
    JValue rfn = mkfn(s, "running-cancel", 0, 0, k, 1, code, 3);
    JValue r;
    CHECK(j_task_new(s, rfn, NULL, 0, &r) == JR_OK);
    g_cancel_self = r;
    g_cancel_rc = JR_OK;
    CHECK(j_task_start(s, r) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == r.as.ptr);
    CHECK(g_cancel_rc == JR_ERR_BAD_STATE);
    CHECK(j_task_state(s, r) == JT_COMPLETED);
    JValue rr;
    CHECK(j_task_result(s, r, &rr) == JR_OK);
    CHECK(rr.tag == JV_BOOL && rr.as.b == false);
    CHECK(task_raw(r)->snap == NULL);

    /* READY without a snapshot: the RN-E behaviour is unchanged. */
    JValue sfn = make_const_ret_fn(s, "ready-nosnap", j_value_float(1.0));
    JValue q;
    CHECK(j_task_new(s, sfn, NULL, 0, &q) == JR_OK);
    CHECK(j_task_start(s, q) == JR_OK);
    CHECK(j_task_cancel(s, q) == JR_OK);
    CHECK(j_task_state(s, q) == JT_CANCELLED);
    CHECK(task_raw(q)->error == JR_ERR_CANCELLED);

    /* Terminal states: BAD_STATE with zero side effects. */
    CHECK(j_task_cancel(s, r) == JR_ERR_BAD_STATE);
    CHECK(j_task_state(s, r) == JT_COMPLETED);
    CHECK(task_raw(r)->error == JR_OK);
    CHECK(j_task_cancel(s, q) == JR_ERR_BAD_STATE);
    CHECK(j_task_state(s, q) == JT_CANCELLED);
    uint32_t ucode[2] = {U(JO_AWAIT, 0), U(JO_RET, 0)};
    JValue ufn = mkfn(s, "failed-term", 0, 0, NULL, 0, ucode, 2);
    JValue f;
    CHECK(j_task_new(s, ufn, NULL, 0, &f) == JR_OK);
    CHECK(j_task_start(s, f) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == f.as.ptr);
    CHECK(j_task_state(s, f) == JT_FAILED);
    CHECK(task_raw(f)->error == JR_ERR_VM_STACK_OVERFLOW);
    CHECK(j_task_cancel(s, f) == JR_ERR_BAD_STATE);
    CHECK(j_task_state(s, f) == JT_FAILED);
    CHECK(task_raw(f)->error == JR_ERR_VM_STACK_OVERFLOW);
    CHECK(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
    printf("n08_cancel_bounds: OK\n");
}

/* ---- RN-F-P-20: cancellation consequence ---- */

/* arity 1, locals 1.  After a successful await it logs 'x'; its FINALLY
 * handler (covering the await unit) logs 'F'. */
static JValue make_await_post_log_fn(JState* s, const char* name) {
    JValue k[4];
    k[0] = mknative(s, "log-cb", 1, native_log);
    k[1] = mkstr(s, "x");
    k[2] = mkstr(s, "F");
    k[3] = j_value_null();
    uint32_t code[14];
    code[0] = U(JO_LOAD_LOCAL, 0);
    code[1] = U(JO_AWAIT, 0);
    code[2] = U(JO_LOAD_CONST, 0);
    code[3] = U(JO_LOAD_CONST, 1);
    code[4] = U(JO_CALL, 1);
    code[5] = U(JO_POP, 0);
    code[6] = U(JO_LOAD_NULL, 0);
    code[7] = U(JO_RET, 0);
    code[8] = U(JO_LOAD_CONST, 0);
    code[9] = U(JO_LOAD_CONST, 2);
    code[10] = U(JO_CALL, 1);
    code[11] = U(JO_POP, 0);
    code[12] = U(JO_END_FINALLY, 0);
    code[13] = U(JO_RET, 0);
    JValue fn = mkfn(s, name, 1, 1, k, 4, code, 14);
    JVmExEntry e[1];
    e[0] = mke(0, 2, 8, (uint32_t)JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, e, 1);
    return fn;
}

static void test_p20_cancel_consequences(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    log_reset();
    JValue tfn = make_yield_const_ret_fn(s, "p20-target", j_value_float(5.0));
    JValue afn = make_await_post_log_fn(s, "p20-a");
    JValue wfn = make_await_finally_fn(s, "p20-w");
    JValue t, a, w;
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_new(s, afn, &t, 1, &a) == JR_OK);
    CHECK(j_task_new(s, wfn, &a, 1, &w) == JR_OK);
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_start(s, w) == JR_OK);
    /* drive a: awaits t (auto-start); FIFO becomes [w, t]; a WAITING. */
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_WAITING);
    CHECK(j_task_state(s, t) == JT_READY);
    /* drive w: awaits a (WAITING); FIFO [t]; w WAITING. */
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_WAITING);
    CHECK(task_raw(a)->waiter_len == 1 &&
          task_raw(a)->waiters[0].as.ptr == w.as.ptr);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == t.as.ptr);

    CHECK(j_task_cancel(s, a) == JR_OK);
    CHECK(j_task_state(s, a) == JT_CANCELLED);
    CHECK(task_raw(a)->error == JR_ERR_CANCELLED);
    CHECK(task_raw(a)->snap == NULL);
    CHECK(task_raw(a)->exception.tag == JV_NULL);
    CHECK(g_log_len == 0); /* no finally 'F' and no post-await 'x' */
    CHECK(j_task_state(s, w) == JT_READY);
    CHECK(task_raw(w)->resume_kind == JTRK_ERROR);
    CHECK(task_raw(w)->resume_error == JR_ERR_CANCELLED);
    CHECK(s->tasks.len == 2);
    CHECK(s->tasks.items[0].as.ptr == t.as.ptr &&
          s->tasks.items[1].as.ptr == w.as.ptr);

    CHECK(j_task_drive(s).as.ptr == t.as.ptr); /* t yields */
    CHECK(j_task_state(s, t) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_FAILED);
    CHECK(task_raw(w)->error == JR_ERR_CANCELLED);
    CHECK(task_raw(w)->exception.tag == JV_NULL);
    CHECK(g_log_len == 0); /* w's finally handler is not consulted either */
    JValue tmp;
    CHECK(j_task_result(s, a, &tmp) == JR_ERR_BAD_STATE);
    CHECK(j_task_exception(s, a, &tmp) == JR_ERR_BAD_STATE);
    j_rt_free(s);
    printf("p20_cancel_consequences: OK\n");
}

/* ---- RN-F-P-21: terminal idempotence and field non-aliasing ---- */

static void test_p21_terminal_idempotence(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue tfn = make_yield_const_ret_fn(s, "p21-t", j_value_float(8.0));
    JValue afn = make_await_ret_fn(s, "p21-a");
    JValue t, a;
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_new(s, afn, &t, 1, &a) == JR_OK);
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_WAITING);
    JTask* at = task_raw(a);
    /* WAITING discipline: terminal fields stay untouched. */
    CHECK(at->result.tag == JV_NULL && at->exception.tag == JV_NULL &&
          at->error == JR_OK);
    CHECK(at->resume_kind == JTRK_NONE && at->resume_value.tag == JV_NULL &&
          at->resume_error == JR_OK);
    JValue tmp;
    CHECK(j_task_result(s, a, &tmp) == JR_ERR_BAD_STATE);
    CHECK(j_task_exception(s, a, &tmp) == JR_ERR_BAD_STATE);
    CHECK(j_task_drive(s).as.ptr == t.as.ptr); /* yield */
    CHECK(j_task_drive(s).as.ptr == t.as.ptr); /* complete, wake */
    CHECK(j_task_state(s, a) == JT_READY);
    CHECK(at->resume_kind == JTRK_RESULT &&
          at->resume_value.tag == JV_FLOAT && at->resume_value.as.f == 8.0);
    /* The delivery context and terminal fields are distinct storage. */
    CHECK((void*)&at->result != (void*)&at->resume_value);
    CHECK((void*)&at->exception != (void*)&at->resume_value);
    CHECK((void*)&at->result != (void*)&at->exception);
    CHECK((void*)&at->error != (void*)&at->resume_error);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    JValue o1, o2, o3;
    CHECK(j_task_result(s, a, &o1) == JR_OK);
    CHECK(j_task_result(s, a, &o2) == JR_OK);
    CHECK(o1.tag == JV_FLOAT && o1.as.f == 8.0 && o2.as.f == 8.0);
    CHECK(j_task_await(s, a, &o3) == JR_OK);
    CHECK(o3.tag == JV_FLOAT && o3.as.f == 8.0);
    o3 = j_value_float(-1.0);
    CHECK(j_task_await(s, a, &o3) == JR_OK);
    CHECK(o3.as.f == 8.0);
    CHECK(j_task_state(s, a) == JT_COMPLETED && at->error == JR_OK);
    CHECK(at->resume_kind == JTRK_NONE && at->resume_value.tag == JV_NULL &&
          at->resume_error == JR_OK);
    CHECK(j_task_cancel(s, a) == JR_ERR_BAD_STATE);
    CHECK(j_task_state(s, a) == JT_COMPLETED);

    /* FAILED-UNCAUGHT idempotence. */
    JValue cls = mkclass(s, "P21Err", j_value_null());
    JValue e = mkthrow(s, cls, "idem", j_value_null());
    JValue bfn = make_fail_throw_fn(s, "p21-bad", e, false);
    JValue b;
    CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
    CHECK(j_task_start(s, b) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK(j_task_state(s, b) == JT_FAILED);
    JValue x1, x2, x3, x4;
    CHECK(j_task_exception(s, b, &x1) == JR_OK);
    CHECK(j_task_exception(s, b, &x2) == JR_OK);
    CHECK(x1.as.ptr == e.as.ptr && x2.as.ptr == e.as.ptr);
    CHECK(j_task_await(s, b, &x3) == JR_ERR_UNCAUGHT);
    CHECK(x3.as.ptr == e.as.ptr);
    CHECK(j_task_await(s, b, &x4) == JR_ERR_UNCAUGHT);
    CHECK(x4.as.ptr == e.as.ptr);
    CHECK(j_task_state(s, b) == JT_FAILED &&
          task_raw(b)->error == JR_ERR_UNCAUGHT);
    CHECK(j_task_result(s, b, &tmp) == JR_ERR_BAD_STATE);
    j_rt_free(s);
    printf("p21_terminal_idempotence: OK\n");
}

/* ---- RN-F-P-22: host await loop across slices ---- */

static void test_p22_host_await_loop(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue bfn = make_yield_const_ret_fn(s, "p22-b", j_value_float(3.0));
    JValue afn = make_await_ret_fn(s, "p22-a");
    JValue b, a;
    CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
    CHECK(j_task_new(s, afn, &b, 1, &a) == JR_OK);
    JValue out = j_value_null();
    CHECK(j_task_await(s, a, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT && out.as.f == 3.0);
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    CHECK(j_task_state(s, b) == JT_COMPLETED);
    JValue out2 = j_value_null();
    CHECK(j_task_await(s, a, &out2) == JR_OK);
    CHECK(out2.tag == JV_FLOAT && out2.as.f == 3.0);
    CHECK(j_task_drive(s).tag == JV_NULL);

    /* FAILED-UNCAUGHT mapping: throws from a PENDING target chain. */
    JValue cls = mkclass(s, "P22Err", j_value_null());
    JValue e = mkthrow(s, cls, "p22", j_value_null());
    JValue b2fn = make_fail_throw_fn(s, "p22-bad", e, false);
    JValue b2, a2;
    CHECK(j_task_new(s, b2fn, NULL, 0, &b2) == JR_OK);
    CHECK(j_task_new(s, afn, &b2, 1, &a2) == JR_OK);
    out = j_value_null();
    CHECK(j_task_await(s, a2, &out) == JR_ERR_UNCAUGHT);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == e.as.ptr);
    CHECK(j_task_state(s, a2) == JT_FAILED);
    out = j_value_null();
    CHECK(j_task_await(s, a2, &out) == JR_ERR_UNCAUGHT);
    CHECK(out.as.ptr == e.as.ptr);
    /* Direct await of an already-failed target maps the same way. */
    JValue eout = j_value_null();
    CHECK(j_task_await(s, b2, &eout) == JR_ERR_UNCAUGHT);
    CHECK(eout.as.ptr == e.as.ptr);

    /* Internal error mapping (STEP_LIMIT). */
    uint32_t loop[1] = {U(JO_JUMP, 0)};
    JValue loopfn = mkfn(s, "p22-spin", 0, 0, NULL, 0, loop, 1);
    JValue b3, a3;
    CHECK(j_task_new(s, loopfn, NULL, 0, &b3) == JR_OK);
    CHECK(j_task_new(s, afn, &b3, 1, &a3) == JR_OK);
    j_vm_set_limits(s, 5, 0, 0);
    out = j_value_null();
    CHECK(j_task_await(s, a3, &out) == JR_ERR_STEP_LIMIT);
    CHECK(task_raw(a3)->error == JR_ERR_STEP_LIMIT);
    CHECK(task_raw(a3)->exception.tag == JV_NULL);
    CHECK(out.tag == JV_NULL);
    CHECK(j_task_await(s, a3, &out) == JR_ERR_STEP_LIMIT);
    j_vm_set_limits(s, 0, 0, 0);

    /* CANCELLED mapping: host await of a cancelled task. */
    JValue cfn = make_yield_const_ret_fn(s, "p22-c", j_value_float(1.0));
    JValue c;
    CHECK(j_task_new(s, cfn, NULL, 0, &c) == JR_OK);
    CHECK(j_task_start(s, c) == JR_OK);
    CHECK(j_task_cancel(s, c) == JR_OK);
    out = j_value_float(91.0);
    CHECK(j_task_await(s, c, &out) == JR_ERR_CANCELLED);
    CHECK(out.tag == JV_FLOAT && out.as.f == 91.0);
    CHECK(j_task_state(s, c) == JT_CANCELLED);

    /* PENDING target auto-start: host await drives a yield script itself. */
    JValue sfn = make_yield_const_ret_fn(s, "p22-script", j_value_float(4.5));
    JValue p;
    CHECK(j_task_new(s, sfn, NULL, 0, &p) == JR_OK);
    out = j_value_null();
    CHECK(j_task_await(s, p, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT && out.as.f == 4.5);
    CHECK(j_task_state(s, p) == JT_COMPLETED);
    CHECK(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
    printf("p22_host_await_loop: OK\n");
}

/* ---- RN-F-P-23: active-run boundary ---- */

static void test_p23_active_run_boundary(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    log_reset();
    JValue tfn = make_yield_const_ret_fn(s, "p23-target", j_value_float(4.0));
    JValue wfn = make_await_finally_fn(s, "p23-waiter");
    JValue k[1];
    k[0] = mknative(s, "cancel-target", 0, native_cancel_target);
    uint32_t rcode[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_RET, 0)};
    JValue rfn = mkfn(s, "p23-runner", 0, 0, k, 1, rcode, 3);
    JValue t, w, r;
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_new(s, wfn, &t, 1, &w) == JR_OK);
    CHECK(j_task_new(s, rfn, NULL, 0, &r) == JR_OK);
    CHECK(j_task_start(s, w) == JR_OK);
    CHECK(j_task_start(s, r) == JR_OK);
    /* drive w: awaits t (auto-start at tail); FIFO becomes [r, t]. */
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_WAITING);
    CHECK(j_task_state(s, t) == JT_READY);
    CHECK(s->tasks.len == 2 && s->tasks.items[0].as.ptr == r.as.ptr &&
          s->tasks.items[1].as.ptr == t.as.ptr);

    /* Inside r's active slice, its native callback cancels WAITING-side T;
     * T is READY here, so the cancel removes it from the FIFO and wakes w. */
    g_cancel_target = t;
    g_cancel_rc = JR_OK;
    CHECK(j_task_drive(s).as.ptr == r.as.ptr);
    CHECK(g_cancel_rc == JR_OK);
    CHECK(g_log_len == 1 && g_log[0] == 'c');
    CHECK(j_task_state(s, r) == JT_COMPLETED);
    CHECK(j_task_state(s, t) == JT_CANCELLED);
    CHECK(j_task_state(s, w) == JT_READY);
    CHECK(task_raw(w)->resume_kind == JTRK_ERROR &&
          task_raw(w)->resume_error == JR_ERR_CANCELLED);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == w.as.ptr);
    JValue rr;
    CHECK(j_task_result(s, r, &rr) == JR_OK);
    CHECK(rr.tag == JV_BOOL && rr.as.b == true);
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_FAILED);
    CHECK(task_raw(w)->error == JR_ERR_CANCELLED);
    CHECK(g_log_len == 1); /* w's FINALLY handler did not run */
    CHECK(j_task_drive(s).tag == JV_NULL);
    j_rt_free(s);
    printf("p23_active_run_boundary: OK\n");
}

/* ---- abort-class boundary checks (child processes) ---- */

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JNativeFn cb = NULL;
    if (strcmp(mode, "drive-in-run") == 0) {
        cb = native_drive_in_run;
    } else if (strcmp(mode, "await-in-run") == 0) {
        cb = native_await_in_run;
    } else {
        j_rt_free(s);
        exit(0);
    }
    JValue nf = mknative(s, "reenter-native", 0, cb);
    JValue k[1];
    k[0] = nf;
    uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_RET, 0)};
    JValue fn = mkfn(s, "reenter-caller", 0, 0, k, 1, code, 3);
    JValue t;
    CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_start(s, t) == JR_OK);
    (void)j_task_drive(s); /* must abort inside the native callback */
    j_rt_free(s);
    exit(0);
}

static bool self_aborts(const char* argv0, const char* mode) {
#if defined(_WIN32)
    char exe[260];
    const char* use = argv0;
    if (_fullpath(exe, argv0, sizeof exe) != NULL) use = exe;
    intptr_t rc = _spawnl(_P_WAIT, use, use, mode, (char*)NULL);
    return rc != 0 && rc != 1;
#else
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        execl(argv0, argv0, mode, (char*)NULL);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return false;
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
#endif
}

static void test_abort_cases(const char* argv0) {
    static const char* const modes[] = {"drive-in-run", "await-in-run"};
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
        if (!self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for mode '%s'\n", modes[i]);
            CHECK(false);
        }
    }
    printf("abort_cases: OK\n");
}

/* ---- RN-F-P-GC1: snapshot roots under stress ---- */

static void test_gc1_snapshot_roots(void) {
    /* (a) READY yield task: its local holds a runtime-created string that is
     * reachable only through the snapshot. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        g_make_text = "snapshot-kept";
        JValue k[1];
        k[0] = mknative(s, "make-string", 0, native_make_string);
        uint32_t code[6];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_STORE_LOCAL, 0);
        code[3] = U(JO_YIELD, 0);
        code[4] = U(JO_LOAD_LOCAL, 0);
        code[5] = U(JO_RET, 0);
        JValue fn = mkfn(s, "gc1-local", 0, 1, k, 1, code, 6);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_READY);
        JTask* tt = task_raw(t);
        CHECK(tt->snap != NULL);
        CHECK(tt->snap->stack[1].tag == JV_STRING);
        CHECK(strcmp(j_string_data(s, tt->snap->stack[1]), "snapshot-kept") ==
              0);
        j_gc_set_stress(s, true);
        for (int i = 0; i < 200; ++i) {
            JValue junk;
            CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
            (void)junk;
        }
        j_gc_collect(s);
        CHECK(tt->snap != NULL &&
              tt->snap->stack[1].tag == JV_STRING &&
              strcmp(j_string_data(s, tt->snap->stack[1]), "snapshot-kept") ==
                  0);
        CHECK(j_task_state(s, t) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        JValue r;
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(r.tag == JV_STRING &&
              strcmp(j_string_data(s, r), "snapshot-kept") == 0);
        j_gc_set_stress(s, false);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* (b) WAITING task: local string survives while the waiter is parked on
     * a READY target; its target is rooted by the FIFO and marks waiters. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        g_make_text = "waiting-kept";
        JValue kw[3];
        kw[0] = mknative(s, "make-string", 0, native_make_string);
        kw[1] = mknative(s, "get-handle", 1, native_get_handle);
        kw[2] = j_value_float(0.0);
        uint32_t cw[9];
        cw[0] = U(JO_LOAD_CONST, 0);
        cw[1] = U(JO_CALL, 0);
        cw[2] = U(JO_STORE_LOCAL, 0);
        cw[3] = U(JO_LOAD_CONST, 1);
        cw[4] = U(JO_LOAD_CONST, 2);
        cw[5] = U(JO_CALL, 1);
        cw[6] = U(JO_AWAIT, 0);
        cw[7] = U(JO_LOAD_LOCAL, 0);
        cw[8] = U(JO_RET, 0);
        JValue wfn = mkfn(s, "gc1-wait", 0, 1, kw, 3, cw, 9);
        JValue tfn = make_yield_const_ret_fn(s, "gc1-wtarget",
                                             j_value_float(1.0));
        JValue t;
        CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
        g_handles[0] = t;
        JValue w;
        CHECK(j_task_new(s, wfn, NULL, 0, &w) == JR_OK);
        CHECK(j_task_start(s, w) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK(j_task_state(s, w) == JT_WAITING);
        CHECK(j_task_state(s, t) == JT_READY);
        JTask* wt = task_raw(w);
        CHECK(wt->snap != NULL &&
              wt->snap->stack[1].tag == JV_STRING &&
              strcmp(j_string_data(s, wt->snap->stack[1]), "waiting-kept") ==
                  0);
        j_gc_set_stress(s, true);
        for (int i = 0; i < 200; ++i) {
            JValue junk;
            CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
            (void)junk;
        }
        j_gc_collect(s);
        CHECK(wt->snap->stack[1].tag == JV_STRING &&
              strcmp(j_string_data(s, wt->snap->stack[1]), "waiting-kept") ==
                  0);
        CHECK(j_task_state(s, w) == JT_WAITING);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, w) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK(j_task_state(s, w) == JT_COMPLETED);
        JValue r;
        CHECK(j_task_result(s, w, &r) == JR_OK);
        CHECK(r.tag == JV_STRING &&
              strcmp(j_string_data(s, r), "waiting-kept") == 0);
        j_gc_set_stress(s, false);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* (c) pure operand slot: a fresh string below the top at yield time. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        g_make_text = "operand-kept";
        JValue k[1];
        k[0] = mknative(s, "make-string", 0, native_make_string);
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_YIELD, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = mkfn(s, "gc1-operand", 0, 0, k, 1, code, 4);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        JTask* tt = task_raw(t);
        CHECK(tt->snap != NULL && tt->snap->stack_len == 2);
        CHECK(tt->snap->stack[1].tag == JV_STRING);
        j_gc_set_stress(s, true);
        for (int i = 0; i < 200; ++i) {
            JValue junk;
            CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
            (void)junk;
        }
        j_gc_collect(s);
        CHECK(tt->snap != NULL && tt->snap->stack[1].tag == JV_STRING &&
              strcmp(j_string_data(s, tt->snap->stack[1]), "operand-kept") ==
                  0);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        JValue r;
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(r.tag == JV_STRING &&
              strcmp(j_string_data(s, r), "operand-kept") == 0);
        j_gc_set_stress(s, false);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    printf("gc1_snapshot_roots: OK\n");
}

/* ---- RN-F-P-GC2: wake outcome copied before the target is collectable ---- */

static void test_gc2_wake_outcome_roots(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_make_text = "gc2-payload";
    JValue k[1];
    k[0] = mknative(s, "make-string", 0, native_make_string);
    uint32_t bcode[3];
    bcode[0] = U(JO_LOAD_CONST, 0);
    bcode[1] = U(JO_CALL, 0);
    bcode[2] = U(JO_RET, 0);
    JValue bfn = mkfn(s, "gc2-target", 0, 0, k, 1, bcode, 3);
    JValue afn = make_get_await_ret_fn(s, "gc2-waiter", 0.0);
    JValue b, a;
    CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
    CHECK(j_task_new(s, afn, NULL, 0, &a) == JR_OK);
    g_handles[0] = b; /* the waiter fetches the target without embedding it */
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_WAITING);
    CHECK(j_task_state(s, b) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK(j_task_state(s, b) == JT_COMPLETED);
    CHECK(j_task_state(s, a) == JT_READY);
    JTask* at = task_raw(a);
    CHECK(at->resume_kind == JTRK_RESULT);
    CHECK(at->resume_value.tag == JV_STRING);
    CHECK(strcmp(j_string_data(s, at->resume_value), "gc2-payload") == 0);
    CHECK(at->wait_target.tag == JV_NULL);
    /* The target is now reachable only from the host's unrooted local. */
    size_t before = j_gc_object_count(s);
    j_gc_collect(s);
    size_t after = j_gc_object_count(s);
    CHECK(after < before);
    CHECK(j_task_state(s, a) == JT_READY);
    CHECK(at->resume_value.tag == JV_STRING &&
          strcmp(j_string_data(s, at->resume_value), "gc2-payload") == 0);
    /* Stress collections while the woken waiter sits in the FIFO. */
    j_gc_set_stress(s, true);
    for (int i = 0; i < 100; ++i) {
        JValue junk;
        CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
        (void)junk;
    }
    j_gc_set_stress(s, false);
    CHECK(j_task_state(s, a) == JT_READY);
    CHECK(at->resume_value.tag == JV_STRING &&
          strcmp(j_string_data(s, at->resume_value), "gc2-payload") == 0);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    JValue r;
    CHECK(j_task_result(s, a, &r) == JR_OK);
    CHECK(r.tag == JV_STRING &&
          strcmp(j_string_data(s, r), "gc2-payload") == 0);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("gc2_wake_outcome_roots: OK\n");
}

/* ---- RN-F-P-GC3: wait graph + container cycle marking/sweeping ---- */

static void test_gc3_wait_graph_cycles(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue bfn = make_yield_const_ret_fn(s, "gc3-b", j_value_float(2.0));
    JValue afn = make_await_ret_fn(s, "gc3-a");
    JValue b, a, c;
    CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
    CHECK(j_task_new(s, afn, &b, 1, &a) == JR_OK);
    CHECK(j_task_new(s, afn, &a, 1, &c) == JR_OK);
    /* C first (waits A), then A (waits B), B stays READY in the FIFO. */
    CHECK(j_task_start(s, c) == JR_OK);
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_start(s, b) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == c.as.ptr);
    CHECK(j_task_state(s, c) == JT_WAITING);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_WAITING);
    CHECK(j_task_state(s, b) == JT_READY);
    /* A<->C cycle in the GC graph: A's waiter list holds C, C awaits A. */
    JTask* at = task_raw(a);
    JTask* ct = task_raw(c);
    CHECK(at->waiter_len == 1 && at->waiters[0].as.ptr == c.as.ptr);
    CHECK(ct->wait_target.as.ptr == a.as.ptr);
    CHECK(at->wait_target.as.ptr == b.as.ptr);
    CHECK(task_raw(b)->waiters[0].as.ptr == a.as.ptr);

    /* External container cycle: arr contains itself and the whole graph. */
    JValue arr = j_array_new(s);
    j_array_push(s, arr, arr);
    j_array_push(s, arr, a);
    j_array_push(s, arr, c);
    j_array_push(s, arr, b);
    size_t mark = j_root_mark(s);
    j_root_push(s, &arr);
    j_gc_collect(s);
    size_t n1 = j_gc_object_count(s);
    CHECK(n1 > 0);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == n1);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == n1);
    CHECK(j_task_state(s, a) == JT_WAITING);
    CHECK(j_task_state(s, c) == JT_WAITING);
    CHECK(j_task_state(s, b) == JT_READY);

    /* White-box: under the frozen protocol the READY root of the wait forest
     * is always FIFO-rooted.  Empty the FIFO to lose the last external root
     * of the cyclic component, then sweep. */
    force_empty_ready_fifo(s);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("gc3_wait_graph_cycles: OK\n");
}

/* ---- RN-F-P-GC4: stress over the full lifecycle ---- */

static void test_gc4_stress_cycle(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_make_text = "gc4-payload";
    JValue workfn = make_stress_work_fn(s);
    JValue waiterfn = make_stress_waiter_fn(s);
    JValue cls = mkclass(s, "Gc4Err", j_value_null());
    JValue e1 = mkthrow(s, cls, "gc4-pending", j_value_null());
    JValue finfn = make_finally_await_fn(s, "gc4-finally", e1);
    size_t mark = j_root_mark(s);
    j_root_push(s, &workfn);
    j_root_push(s, &waiterfn);
    j_root_push(s, &finfn);
    j_root_push(s, &e1);
    j_gc_set_stress(s, true);

    /* Part 1: fan-in over a target whose slices allocate under stress. */
    {
        JValue w1, w2;
        CHECK(j_task_new(s, waiterfn, NULL, 0, &w1) == JR_OK);
        CHECK(j_task_start(s, w1) == JR_OK);
        CHECK(j_task_new(s, waiterfn, NULL, 0, &w2) == JR_OK);
        CHECK(j_task_start(s, w2) == JR_OK);
        JValue t1;
        CHECK(j_task_new(s, workfn, NULL, 0, &t1) == JR_OK);
        CHECK(j_task_start(s, t1) == JR_OK);
        g_handles[0] = t1;
        CHECK(j_task_drive(s).as.ptr == w1.as.ptr);
        CHECK(j_task_state(s, w1) == JT_WAITING);
        CHECK(j_task_drive(s).as.ptr == w2.as.ptr);
        CHECK(j_task_state(s, w2) == JT_WAITING);
        CHECK(j_task_drive(s).as.ptr == t1.as.ptr);
        CHECK(j_task_state(s, t1) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == t1.as.ptr);
        CHECK(j_task_state(s, t1) == JT_COMPLETED);
        CHECK(j_task_state(s, w1) == JT_READY);
        CHECK(j_task_state(s, w2) == JT_READY);
        JValue tres;
        CHECK(j_task_result(s, t1, &tres) == JR_OK);
        CHECK(tres.tag == JV_STRING);
        CHECK(strcmp(j_string_data(s, tres), "gc4-payload") == 0);
        size_t rmark = j_root_mark(s);
        j_root_push(s, &tres);
        CHECK(j_task_drive(s).as.ptr == w1.as.ptr);
        CHECK(j_task_state(s, w1) == JT_COMPLETED);
        JValue r1;
        CHECK(j_task_result(s, w1, &r1) == JR_OK);
        CHECK(r1.tag == JV_STRING && r1.as.ptr == tres.as.ptr);
        CHECK(j_task_drive(s).as.ptr == w2.as.ptr);
        CHECK(j_task_state(s, w2) == JT_COMPLETED);
        JValue r2;
        CHECK(j_task_result(s, w2, &r2) == JR_OK);
        CHECK(r2.tag == JV_STRING && r2.as.ptr == tres.as.ptr);
        CHECK(strcmp(j_string_data(s, r2), "gc4-payload") == 0);
        j_root_restore(s, rmark);
    }
    /* Part 2: exception pending in a FINALLY handler across an await
     * suspension, with the awaited target allocating under stress. */
    {
        JValue t2;
        CHECK(j_task_new(s, workfn, NULL, 0, &t2) == JR_OK);
        size_t tmark = j_root_mark(s);
        j_root_push(s, &t2);
        JValue f;
        CHECK(j_task_new(s, finfn, NULL, 0, &f) == JR_OK);
        CHECK(j_task_start(s, f) == JR_OK);
        g_handles[0] = t2;
        CHECK(j_task_drive(s).as.ptr == f.as.ptr);
        CHECK(j_task_state(s, f) == JT_WAITING);
        j_root_restore(s, tmark); /* f->wait_target and its waiters root t2 */
        CHECK(j_task_state(s, t2) == JT_READY);
        JTask* ft = task_raw(f);
        CHECK(ft->snap != NULL && ft->snap->pending_ex[0].as.ptr == e1.as.ptr);
        CHECK(j_task_drive(s).as.ptr == t2.as.ptr);
        CHECK(j_task_state(s, t2) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == t2.as.ptr);
        CHECK(j_task_state(s, t2) == JT_COMPLETED);
        CHECK(j_task_state(s, f) == JT_READY);
        CHECK(ft->resume_kind == JTRK_RESULT);
        CHECK(j_task_drive(s).as.ptr == f.as.ptr);
        CHECK(j_task_state(s, f) == JT_COMPLETED);
        JValue rf;
        CHECK(j_task_result(s, f, &rf) == JR_OK);
        CHECK(rf.tag == JV_OBJECT && rf.as.ptr == e1.as.ptr);
    }
    /* Part 3: cancel a WAITING task after stress allocations. */
    {
        JValue t3;
        CHECK(j_task_new(s, workfn, NULL, 0, &t3) == JR_OK);
        size_t tmark = j_root_mark(s);
        j_root_push(s, &t3);
        JValue f2;
        CHECK(j_task_new(s, finfn, NULL, 0, &f2) == JR_OK);
        CHECK(j_task_start(s, f2) == JR_OK);
        g_handles[0] = t3;
        CHECK(j_task_drive(s).as.ptr == f2.as.ptr);
        CHECK(j_task_state(s, f2) == JT_WAITING);
        j_root_restore(s, tmark);
        CHECK(j_task_cancel(s, f2) == JR_OK);
        CHECK(j_task_state(s, f2) == JT_CANCELLED);
        CHECK(task_raw(f2)->error == JR_ERR_CANCELLED);
        CHECK(task_raw(f2)->snap == NULL);
        CHECK(j_task_state(s, t3) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == t3.as.ptr);
        CHECK(j_task_drive(s).as.ptr == t3.as.ptr);
        CHECK(j_task_state(s, t3) == JT_COMPLETED);
    }
    j_gc_set_stress(s, false);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("gc4_stress_cycle: OK\n");
}

/* ---- RN-F-P-GC5: churn and destroy-time root unregistration ---- */

static void test_gc5_churn_and_destroy(void) {
    /* 5000 rounds: create/suspend/resume/terminal/cancel. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue yfn = make_yield_const_ret_fn(s, "churn-y", j_value_float(7.0));
        JValue wfn = make_await_ret_fn(s, "churn-w");
        size_t mark = j_root_mark(s);
        j_root_push(s, &yfn);
        j_root_push(s, &wfn);
        j_gc_collect(s);
        size_t base = j_gc_object_count(s);
        for (int i = 0; i < 5000; ++i) {
            int variant = i % 4;
            if (variant == 0) {
                JValue t;
                CHECK(j_task_new(s, yfn, NULL, 0, &t) == JR_OK);
                CHECK(j_task_start(s, t) == JR_OK);
                CHECK(j_task_drive(s).as.ptr == t.as.ptr);
                CHECK(j_task_state(s, t) == JT_READY);
                CHECK(task_raw(t)->snap != NULL);
                CHECK(j_task_cancel(s, t) == JR_OK);
                CHECK(j_task_state(s, t) == JT_CANCELLED);
                CHECK(task_raw(t)->snap == NULL);
            } else if (variant == 1) {
                JValue t;
                CHECK(j_task_new(s, yfn, NULL, 0, &t) == JR_OK);
                CHECK(j_task_start(s, t) == JR_OK);
                CHECK(j_task_drive(s).as.ptr == t.as.ptr);
                CHECK(j_task_state(s, t) == JT_READY);
                CHECK(j_task_drive(s).as.ptr == t.as.ptr);
                CHECK(j_task_state(s, t) == JT_COMPLETED);
                JValue r;
                CHECK(j_task_result(s, t, &r) == JR_OK);
                CHECK(r.tag == JV_FLOAT && r.as.f == 7.0);
            } else if (variant == 2) {
                JValue t, w;
                CHECK(j_task_new(s, yfn, NULL, 0, &t) == JR_OK);
                CHECK(j_task_new(s, wfn, &t, 1, &w) == JR_OK);
                CHECK(j_task_start(s, w) == JR_OK);
                CHECK(j_task_start(s, t) == JR_OK);
                CHECK(j_task_drive(s).as.ptr == w.as.ptr);
                CHECK(j_task_state(s, w) == JT_WAITING);
                CHECK(j_task_cancel(s, t) == JR_OK);
                CHECK(j_task_state(s, t) == JT_CANCELLED);
                CHECK(j_task_state(s, w) == JT_READY);
                CHECK(j_task_drive(s).as.ptr == w.as.ptr);
                CHECK(j_task_state(s, w) == JT_FAILED);
                CHECK(task_raw(w)->error == JR_ERR_CANCELLED);
            } else {
                JValue t, w;
                CHECK(j_task_new(s, yfn, NULL, 0, &t) == JR_OK);
                CHECK(j_task_new(s, wfn, &t, 1, &w) == JR_OK);
                CHECK(j_task_start(s, w) == JR_OK);
                CHECK(j_task_drive(s).as.ptr == w.as.ptr);
                CHECK(j_task_state(s, w) == JT_WAITING);
                CHECK(j_task_state(s, t) == JT_READY);
                CHECK(j_task_cancel(s, w) == JR_OK);
                CHECK(j_task_state(s, w) == JT_CANCELLED);
                CHECK(task_raw(w)->snap == NULL);
                CHECK(j_task_drive(s).as.ptr == t.as.ptr);
                CHECK(j_task_state(s, t) == JT_READY);
                CHECK(j_task_drive(s).as.ptr == t.as.ptr);
                CHECK(j_task_state(s, t) == JT_COMPLETED);
            }
            if ((i % 13) == 0 || i == 4999) {
                j_gc_collect(s);
                CHECK(j_gc_object_count(s) == base);
            }
        }
        CHECK(j_gc_object_count(s) == base);
        CHECK(count_used_buffers(s) == (s->tasks.root != 0 ? 1u : 0u));
        for (size_t i = 0; i < s->buffer_len; ++i) {
            if (s->buffers[i].used) {
                CHECK(s->buffers[i].base == &s->tasks.items);
            }
        }
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* GC destroy path with live snapshots: force parked tasks unreachable and
     * let sweep call gc_destroy_object; the registry must lose every snapshot
     * buffer-root (no dangling base). */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue yfn = make_yield_const_ret_fn(s, "destroy-y", j_value_float(3.0));
        JValue wfn = make_await_ret_fn(s, "destroy-w");
        size_t mark = j_root_mark(s);
        j_root_push(s, &yfn);
        j_root_push(s, &wfn);
        j_gc_collect(s);
        size_t base = j_gc_object_count(s);
        JValue y1, y2;
        CHECK(j_task_new(s, yfn, NULL, 0, &y1) == JR_OK);
        CHECK(j_task_new(s, yfn, NULL, 0, &y2) == JR_OK);
        CHECK(j_task_start(s, y1) == JR_OK);
        CHECK(j_task_start(s, y2) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == y1.as.ptr);
        CHECK(j_task_state(s, y1) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == y2.as.ptr);
        CHECK(j_task_state(s, y2) == JT_READY);
        CHECK(task_raw(y1)->snap != NULL && task_raw(y2)->snap != NULL);
        /* Lose the FIFO root; both tasks now carry live snapshots but are
         * otherwise unreachable. */
        force_empty_ready_fifo(s);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base);
        for (size_t i = 0; i < s->buffer_len; ++i) {
            if (s->buffers[i].used) {
                CHECK(s->buffers[i].base == &s->tasks.items);
            }
        }
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* Destroy path with waiters + snapshot: a WAITING task and its READY
     * target become unreachable together and are swept. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue yfn = make_yield_const_ret_fn(s, "destroy-y2", j_value_float(3.0));
        JValue wfn = make_await_ret_fn(s, "destroy-w2");
        size_t mark = j_root_mark(s);
        j_root_push(s, &yfn);
        j_root_push(s, &wfn);
        j_gc_collect(s);
        size_t base = j_gc_object_count(s);
        JValue t, w;
        CHECK(j_task_new(s, yfn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_new(s, wfn, &t, 1, &w) == JR_OK);
        CHECK(j_task_start(s, w) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK(j_task_state(s, w) == JT_WAITING);
        CHECK(j_task_state(s, t) == JT_READY);
        CHECK(task_raw(t)->waiter_len == 1 && task_raw(w)->snap != NULL);
        CHECK(count_used_buffers(s) == 6);
        force_empty_ready_fifo(s); /* drop the FIFO root of the wait forest */
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base);
        /* Only the persistent FIFO buffer root may remain; the waiter and
         * snapshot roots were unregistered before their buffers were freed. */
        CHECK(count_used_buffers(s) == 1);
        for (size_t i = 0; i < s->buffer_len; ++i) {
            if (s->buffers[i].used) {
                CHECK(s->buffers[i].base == &s->tasks.items);
            }
        }
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* j_rt_free with parked yield snapshots still live. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue yfn = make_yield_const_ret_fn(s, "park-y", j_value_float(3.0));
        JValue y1, y2;
        CHECK(j_task_new(s, yfn, NULL, 0, &y1) == JR_OK);
        CHECK(j_task_new(s, yfn, NULL, 0, &y2) == JR_OK);
        CHECK(j_task_start(s, y1) == JR_OK);
        CHECK(j_task_start(s, y2) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == y1.as.ptr);
        CHECK(j_task_drive(s).as.ptr == y2.as.ptr);
        CHECK(j_task_state(s, y1) == JT_READY);
        CHECK(j_task_state(s, y2) == JT_READY);
        CHECK(task_raw(y1)->snap != NULL && task_raw(y2)->snap != NULL);
        j_rt_free(s); /* must free snapshot shells/buffers safely */
    }
    /* j_rt_free with a WAITING task, its waiter list and snapshot live. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue yfn = make_yield_const_ret_fn(s, "park-y2", j_value_float(3.0));
        JValue wfn = make_await_ret_fn(s, "park-w");
        JValue t, w;
        CHECK(j_task_new(s, yfn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_new(s, wfn, &t, 1, &w) == JR_OK);
        CHECK(j_task_start(s, w) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK(j_task_state(s, w) == JT_WAITING);
        CHECK(j_task_state(s, t) == JT_READY);
        CHECK(task_raw(w)->snap != NULL && task_raw(t)->waiter_len == 1);
        j_rt_free(s); /* must free waiter lists/roots and snapshot safely */
    }
    printf("gc5_churn_and_destroy: OK\n");
}

/* ---- Extra sequencing checks beyond the one-per-id matrix ---- */

static void test_extra_sequences(void) {
    /* (a) Awaited target is READY while carrying a yield snapshot. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue tfn = make_yield_const_ret_fn(s, "extra-t", j_value_float(8.0));
        JValue afn = make_await_ret_fn(s, "extra-a");
        JValue t, a;
        CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_new(s, afn, &t, 1, &a) == JR_OK);
        /* FIFO [t, a]: t yields to the tail, then a runs and awaits the
         * already-suspended (READY with snapshot) target. */
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_start(s, a) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_READY);
        CHECK(task_raw(t)->snap != NULL);
        CHECK(j_task_drive(s).as.ptr == a.as.ptr);
        CHECK(j_task_state(s, a) == JT_WAITING);
        CHECK(j_task_state(s, t) == JT_READY);
        CHECK(task_raw(t)->waiter_len == 1 &&
              task_raw(t)->waiters[0].as.ptr == a.as.ptr);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        CHECK(j_task_state(s, a) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == a.as.ptr);
        CHECK(j_task_state(s, a) == JT_COMPLETED);
        JValue r;
        CHECK(j_task_result(s, a, &r) == JR_OK);
        CHECK(r.tag == JV_FLOAT && r.as.f == 8.0);
        j_rt_free(s);
    }
    /* (b) One task awaits two targets sequentially (first suspends, second
     * target is already COMPLETED and is delivered immediately on resume). */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue bfn = make_yield_const_ret_fn(s, "extra-b", j_value_float(1.0));
        JValue cfn = make_yield_const_ret_fn(s, "extra-c", j_value_float(2.5));
        uint32_t acode[6];
        acode[0] = U(JO_LOAD_LOCAL, 0);
        acode[1] = U(JO_AWAIT, 0);
        acode[2] = U(JO_POP, 0);
        acode[3] = U(JO_LOAD_LOCAL, 1);
        acode[4] = U(JO_AWAIT, 0);
        acode[5] = U(JO_RET, 0);
        JValue afn = mkfn(s, "extra-seq", 2, 2, NULL, 0, acode, 6);
        JValue b, c, a;
        CHECK(j_task_new(s, bfn, NULL, 0, &b) == JR_OK);
        CHECK(j_task_new(s, cfn, NULL, 0, &c) == JR_OK);
        JValue aargs[2];
        aargs[0] = b;
        aargs[1] = c;
        CHECK(j_task_new(s, afn, aargs, 2, &a) == JR_OK);
        CHECK(j_task_start(s, a) == JR_OK);
        CHECK(j_task_start(s, b) == JR_OK);
        CHECK(j_task_start(s, c) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == a.as.ptr);
        CHECK(j_task_state(s, a) == JT_WAITING);
        CHECK(j_task_drive(s).as.ptr == b.as.ptr);
        CHECK(j_task_state(s, b) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == c.as.ptr);
        CHECK(j_task_state(s, c) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == b.as.ptr);
        CHECK(j_task_state(s, b) == JT_COMPLETED);
        CHECK(j_task_state(s, a) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == c.as.ptr);
        CHECK(j_task_state(s, c) == JT_COMPLETED);
        CHECK(j_task_state(s, a) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == a.as.ptr);
        CHECK(j_task_state(s, a) == JT_COMPLETED);
        JValue r;
        CHECK(j_task_result(s, a, &r) == JR_OK);
        CHECK(r.tag == JV_FLOAT && r.as.f == 2.5);
        CHECK(j_task_drive(s).tag == JV_NULL);
        j_rt_free(s);
    }
    /* (c) Cancel a READY task that was woken with a delivery context and has
     * its own waiter: snapshot and context are discarded, the waiter is
     * woken with JR_ERR_CANCELLED. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue tfn = make_yield_const_ret_fn(s, "extra-ct", j_value_float(9.0));
        JValue wfn = make_await_ret_fn(s, "extra-cw");
        JValue xfn = make_await_finally_fn(s, "extra-cx");
        JValue t, w, x;
        CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_new(s, wfn, &t, 1, &w) == JR_OK);
        CHECK(j_task_new(s, xfn, &w, 1, &x) == JR_OK);
        CHECK(j_task_start(s, w) == JR_OK);
        CHECK(j_task_start(s, x) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK(j_task_state(s, w) == JT_WAITING);
        CHECK(j_task_drive(s).as.ptr == x.as.ptr);
        CHECK(j_task_state(s, x) == JT_WAITING);
        CHECK(task_raw(w)->waiter_len == 1 &&
              task_raw(w)->waiters[0].as.ptr == x.as.ptr);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        CHECK(j_task_state(s, w) == JT_READY);
        CHECK(task_raw(w)->resume_kind == JTRK_RESULT);
        CHECK(j_task_state(s, x) == JT_WAITING);
        log_reset();
        CHECK(j_task_cancel(s, w) == JR_OK);
        CHECK(j_task_state(s, w) == JT_CANCELLED);
        CHECK(task_raw(w)->error == JR_ERR_CANCELLED);
        CHECK(task_raw(w)->snap == NULL);
        CHECK(task_raw(w)->resume_kind == JTRK_NONE &&
              task_raw(w)->resume_value.tag == JV_NULL &&
              task_raw(w)->resume_error == JR_OK);
        CHECK(task_raw(w)->waiters == NULL && task_raw(w)->waiter_len == 0);
        CHECK(j_task_state(s, x) == JT_READY);
        CHECK(task_raw(x)->resume_kind == JTRK_ERROR &&
              task_raw(x)->resume_error == JR_ERR_CANCELLED);
        CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == x.as.ptr);
        CHECK(j_task_drive(s).as.ptr == x.as.ptr);
        CHECK(j_task_state(s, x) == JT_FAILED);
        CHECK(task_raw(x)->error == JR_ERR_CANCELLED);
        CHECK(g_log_len == 0);
        CHECK(j_task_drive(s).tag == JV_NULL);
        j_rt_free(s);
    }
    printf("extra_sequences: OK\n");
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1) {
        abort_child_mode(argv[1]);
        return 0;
    }
    test_p01_immediate_delivery();
    test_p02_suspend_wake_deliver();
    test_p03_rethrow_caught_and_uncaught();
    test_p04_internal_error_delivery();
    test_p05_cancelled_delivery();
    test_p06_fanin_order();
    test_p07_chain();
    test_p08_step_budget();
    test_p09_continuation_and_residue();
    test_p10_basic_yield();
    test_p11_interleaving();
    test_p12_yield_stack_fidelity();
    test_p13_repeated_yields();
    test_p14_layout();
    test_p15_pending_ex_snapshot();
    test_p16_finally_await_supersede();
    test_p17_return_pending_snapshot();
    test_p18_independent_snapshots();
    test_p19_resume_live_limits();
    test_n01_await_bad_tag();
    test_n02_await_underflow_yield_ok();
    test_n03_direct_run_bad_state();
    test_n04_deadlock_cycles();
    test_n05_validation();
    test_n06_host_await_deadlock();
    test_n07_cancel_waiting_order();
    test_n08_cancel_bounds();
    test_p20_cancel_consequences();
    test_p21_terminal_idempotence();
    test_p22_host_await_loop();
    test_p23_active_run_boundary();
    test_abort_cases(argv[0]);
    test_gc1_snapshot_roots();
    test_gc2_wake_outcome_roots();
    test_gc3_wait_graph_cycles();
    test_gc4_stress_cycle();
    test_gc5_churn_and_destroy();
    test_extra_sequences();
    printf("all RN-F core tests passed\n");
    return 0;
}
