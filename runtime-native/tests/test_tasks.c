/* Self-tests for RN-E: JTask objects, the cooperative ready-FIFO scheduler,
 * await/drive delivery, exception interaction and GC integration.
 *
 * Contract: docs/RUNTIME_NATIVE_TASKS_CONTRACT.md (frozen round 1). The
 * execution model is run-to-completion; there are no suspension opcodes. */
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

/* ---- White-box assertions for the frozen RN-E layouts ---- */

_Static_assert(JV_TASK == 12 && OBJ_TASK == 10,
               "RN-E claims the reserved tag/kind values");
_Static_assert(JR_ERR_CANCELLED == 12 && JR_ERR_BAD_STATE == 13,
               "RN-E JResult values appended");
_Static_assert(JT_PENDING == 0 && JT_READY == 1 && JT_RUNNING == 2 &&
                   JT_COMPLETED == 3 && JT_FAILED == 4 && JT_CANCELLED == 5 &&
                   JT_WAITING == 6 && JT_TIMED == 7,
               "JTaskState values");
_Static_assert(sizeof(JTask) == 200,
               "JTask size on x64 (async v1: RN-F 176 + kind/deadline/seq)");
_Static_assert(offsetof(JTask, fn) == 24 && offsetof(JTask, args) == 32 &&
                   offsetof(JTask, argc) == 40 &&
                   offsetof(JTask, state) == 48 &&
                   offsetof(JTask, result) == 56 &&
                   offsetof(JTask, exception) == 72 &&
                   offsetof(JTask, error) == 88 &&
                   offsetof(JTask, kind) == 176 &&
                   offsetof(JTask, timer_deadline) == 184 &&
                   offsetof(JTask, timer_seq) == 192,
               "JTask layout");
_Static_assert(sizeof(JValue) == 16, "JValue unchanged");
_Static_assert(sizeof(JVm) == 240 && sizeof(JBytecodeFunction) == 152,
               "RN-F appends JVm.owner; RN-I-A appends bytecode metadata");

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

/* ---- Native callbacks used as observable task-body effects ---- */

static char g_log[64];
static size_t g_log_len;
static int g_flag_hits;
static JTaskState g_observed_state;
static JValue g_self_task;
static JValue g_cancel_target;
static JResult g_cancel_rc;
static JValue g_spawn_fn;
static JValue g_spawn_task;
static JResult g_spawn_rc;
static JValue g_bridge_throwable;
static uint64_t g_steps_seen;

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

/* Append the first byte of the (string) argument to the event log and return
 * that argument as the task result. No allocation. */
static JResult native_log_push(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    CHECK(argc == 1);
    CHECK(args[0].tag == JV_STRING);
    const char* data = j_string_data(s, args[0]);
    log_append(data[0]);
    *out = args[0];
    return JR_OK;
}

/* Same observable effect, but allocates first so a stress collection runs
 * while the task is RUNNING. */
static JResult native_log_push_alloc(JState* s, const JValue* args,
                                     size_t argc, JValue* out) {
    CHECK(argc == 1);
    CHECK(args[0].tag == JV_STRING);
    JValue garbage;
    CHECK(j_string_new(s, "alloc-garbage", 13, &garbage) == JR_OK);
    (void)garbage;
    const char* data = j_string_data(s, args[0]);
    log_append(data[0]);
    *out = args[0];
    return JR_OK;
}

static JResult native_observe_running(JState* s, const JValue* args,
                                      size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    g_observed_state = j_task_state(s, g_self_task);
    g_flag_hits++;
    *out = j_value_bool(true);
    return JR_OK;
}

static JResult native_record_state(JState* s, const JValue* args,
                                   size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    g_observed_state = j_task_state(s, g_self_task);
    g_flag_hits++;
    *out = j_value_null();
    return JR_OK;
}

static JResult native_cancel_self(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    g_cancel_rc = j_task_cancel(s, g_self_task);
    *out = j_value_bool(g_cancel_rc == JR_OK);
    return JR_OK;
}

static JResult native_cancel_target(JState* s, const JValue* args,
                                    size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    log_append('A');
    g_cancel_rc = j_task_cancel(s, g_cancel_target);
    *out = j_value_bool(g_cancel_rc == JR_OK);
    return JR_OK;
}

static JResult native_spawn_b(JState* s, const JValue* args, size_t argc,
                              JValue* out) {
    (void)args;
    (void)argc;
    log_append('A');
    JValue t = j_value_null();
    g_spawn_rc = j_task_new(s, g_spawn_fn, NULL, 0, &t);
    if (g_spawn_rc == JR_OK) {
        g_spawn_task = t;
        JResult sr = j_task_start(s, t);
        if (sr != JR_OK) g_spawn_rc = sr;
    }
    *out = j_value_bool(g_spawn_rc == JR_OK);
    return JR_OK;
}

static JResult native_log_b(JState* s, const JValue* args, size_t argc,
                            JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    log_append('B');
    *out = j_value_bool(true);
    return JR_OK;
}

static JResult native_throw_const(JState* s, const JValue* args,
                                  size_t argc, JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = g_bridge_throwable;
    return JR_ERR_THROWN;
}

static JResult native_step_probe(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args;
    (void)argc;
    g_steps_seen = s->vm.steps_left;
    *out = j_value_bool(true);
    return JR_OK;
}

static JResult native_drive_in_run(JState* s, const JValue* args,
                                   size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    (void)j_task_drive(s); /* must abort before returning */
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

/* ---- Bytecode function builders ---- */

/* arity 1, locals 1: constants[0] is a native log callback; returns args[0]. */
static JValue make_log_fn_ex(JState* s, JNativeFn cb, const char* name) {
    JValue k[1];
    k[0] = mknative(s, "log-cb", 1, cb);
    uint32_t code[4];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_LOAD_LOCAL, 0);
    code[2] = U(JO_CALL, 1);
    code[3] = U(JO_RET, 0);
    return mkfn(s, name, 1, 1, k, 1, code, 4);
}

static JValue make_log_fn(JState* s) {
    return make_log_fn_ex(s, native_log_push, "log-fn");
}

static JValue make_log_alloc_fn(JState* s) {
    return make_log_fn_ex(s, native_log_push_alloc, "log-alloc-fn");
}

static JValue make_ret_arg_fn(JState* s) {
    uint32_t code[2] = {U(JO_LOAD_LOCAL, 0), U(JO_RET, 0)};
    return mkfn(s, "ret-arg", 1, 1, NULL, 0, code, 2);
}

static JValue make_ret_true_fn(JState* s) {
    uint32_t code[2] = {U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
    return mkfn(s, "ret-true", 0, 0, NULL, 0, code, 2);
}

static JValue make_add_fn(JState* s) {
    uint32_t code[4];
    code[0] = U(JO_LOAD_LOCAL, 0);
    code[1] = U(JO_LOAD_LOCAL, 1);
    code[2] = U(JO_ADD, 0);
    code[3] = U(JO_RET, 0);
    return mkfn(s, "add-args", 2, 2, NULL, 0, code, 4);
}

static JValue make_loop_fn(JState* s) {
    uint32_t code[1] = {U(JO_JUMP, 0)};
    return mkfn(s, "step-loop", 0, 0, NULL, 0, code, 1);
}

static JValue make_call_native_fn(JState* s, const char* name,
                                  JNativeFn cb, int with_pop) {
    JValue k[1];
    k[0] = mknative(s, name, 0, cb);
    uint32_t code[5];
    size_t n = 0;
    code[n++] = U(JO_LOAD_CONST, 0);
    code[n++] = U(JO_CALL, 0);
    if (with_pop) code[n++] = U(JO_POP, 0);
    code[n++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 1, code, n);
}

/* ---- JTask object model ---- */

static void test_task_object_basic(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue fn = make_ret_arg_fn(s); /* arity 1 */
    JValue a = mkstr(s, "first");
    JValue b = mkstr(s, "second");
    JValue args[1];
    args[0] = a;
    JValue t;
    CHECK(j_task_new(s, fn, args, 1, &t) == JR_OK);
    CHECK(t.tag == JV_TASK && t.as.ptr != NULL);
    CHECK(((JGcObject*)t.as.ptr)->kind == OBJ_TASK);
    JTask* tp = (JTask*)t.as.ptr;
    CHECK(tp->fn == (JBytecodeFunction*)fn.as.ptr);
    CHECK(tp->argc == 1 && tp->args != NULL);
    CHECK(tp->args[0].tag == JV_STRING && tp->args[0].as.ptr == a.as.ptr);
    CHECK(tp->state == JT_PENDING);
    CHECK(tp->result.tag == JV_NULL && tp->exception.tag == JV_NULL);
    CHECK(tp->error == JR_OK);
    CHECK(j_task_state(s, t) == JT_PENDING);

    JValue t2;
    CHECK(j_task_new(s, fn, args, 1, &t2) == JR_OK);
    CHECK(t2.as.ptr != t.as.ptr);
    CHECK(j_value_equal(s, t, t));
    CHECK(!j_value_equal(s, t, t2));
    uint64_t h = 0;
    CHECK(!j_value_hash(s, t, &h));
    JValue dict = j_dict_new(s);
    bool inserted = false;
    CHECK(j_dict_put(s, dict, t, j_value_bool(true), &inserted) ==
          JR_ERR_UNHASHABLE);
    CHECK(!inserted);
    JValue set = j_set_new(s);
    CHECK(j_set_add(s, set, t, &inserted) == JR_ERR_UNHASHABLE);
    CHECK(!inserted);

    /* RN-E-P-01: arguments are copied at construction. */
    args[0] = b;
    CHECK(tp->args[0].as.ptr == a.as.ptr);
    CHECK(j_task_start(s, t) == JR_OK);
    JValue drove = j_task_drive(s);
    CHECK(drove.tag == JV_TASK && drove.as.ptr == t.as.ptr);
    JValue out = j_value_null();
    CHECK(j_task_result(s, t, &out) == JR_OK);
    CHECK(out.tag == JV_STRING && out.as.ptr == a.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    /* t2 was never started: the ready FIFO is empty. */
    CHECK(j_task_drive(s).tag == JV_NULL);
    CHECK(j_task_state(s, t2) == JT_PENDING);

    /* RN-E-P-04: arguments are assembled exactly like a j_vm_run entry
     * frame: LOAD_LOCAL reads them and arithmetic uses them. */
    JValue add = make_add_fn(s);
    JValue nums[2];
    nums[0] = j_value_float(1.5);
    nums[1] = j_value_float(2.25);
    JValue ta;
    CHECK(j_task_new(s, add, nums, 2, &ta) == JR_OK);
    CHECK(j_task_start(s, ta) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == ta.as.ptr);
    JValue r = j_value_null();
    CHECK(j_task_result(s, ta, &r) == JR_OK);
    CHECK(r.tag == JV_FLOAT && r.as.f == 3.75);

    j_rt_free(s);
    printf("task_object_basic: OK\n");
}

static void test_task_state_machine(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue observe = make_call_native_fn(s, "observe", native_observe_running,
                                         0);
    JValue t;
    CHECK(j_task_new(s, observe, NULL, 0, &t) == JR_OK);
    CHECK(j_task_state(s, t) == JT_PENDING);
    g_self_task = t;
    g_flag_hits = 0;
    g_observed_state = (JTaskState)(-1);
    CHECK(j_task_start(s, t) == JR_OK);
    CHECK(j_task_state(s, t) == JT_READY);
    CHECK(g_flag_hits == 0); /* not executed before drive */

    JValue drove = j_task_drive(s);
    CHECK(drove.as.ptr == t.as.ptr);
    CHECK(g_flag_hits == 1);
    CHECK(g_observed_state == JT_RUNNING); /* RN-E-P-02/P-16 */
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    JTask* tp = (JTask*)t.as.ptr;
    CHECK(tp->error == JR_OK);
    CHECK(tp->result.tag == JV_BOOL && tp->result.as.b);
    CHECK(tp->exception.tag == JV_NULL);
    JValue out = j_value_bool(false);
    CHECK(j_task_result(s, t, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b);
    CHECK(j_task_await(s, t, &out) == JR_OK);
    CHECK(j_task_await(s, t, &out) == JR_OK);
    CHECK(j_task_start(s, t) == JR_ERR_BAD_STATE);
    CHECK(j_task_cancel(s, t) == JR_ERR_BAD_STATE);
    CHECK(j_task_state(s, t) == JT_COMPLETED);

    /* PENDING -> CANCELLED; every later transfer is rejected. */
    JValue p;
    CHECK(j_task_new(s, observe, NULL, 0, &p) == JR_OK);
    CHECK(j_task_cancel(s, p) == JR_OK);
    CHECK(j_task_state(s, p) == JT_CANCELLED);
    CHECK(((JTask*)p.as.ptr)->error == JR_ERR_CANCELLED);
    CHECK(j_task_start(s, p) == JR_ERR_BAD_STATE);
    CHECK(j_task_cancel(s, p) == JR_ERR_BAD_STATE);

    /* READY double start is rejected and the single queue entry remains. */
    JValue r;
    CHECK(j_task_new(s, observe, NULL, 0, &r) == JR_OK);
    CHECK(j_task_start(s, r) == JR_OK);
    CHECK(j_task_start(s, r) == JR_ERR_BAD_STATE);
    CHECK(j_task_state(s, r) == JT_READY);
    CHECK(j_task_cancel(s, r) == JR_OK);
    CHECK(j_task_state(s, r) == JT_CANCELLED);
    CHECK(j_task_cancel(s, r) == JR_ERR_BAD_STATE);
    CHECK(j_task_start(s, r) == JR_ERR_BAD_STATE);
    CHECK(j_task_drive(s).tag == JV_NULL);

    /* Cancelling the RUNNING task itself inside its own callback is
     * rejected; the task still completes. */
    JValue cancel_self = make_call_native_fn(s, "cancel-self",
                                             native_cancel_self, 0);
    JValue c;
    CHECK(j_task_new(s, cancel_self, NULL, 0, &c) == JR_OK);
    g_self_task = c;
    g_cancel_rc = JR_OK;
    CHECK(j_task_start(s, c) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == c.as.ptr);
    CHECK(g_cancel_rc == JR_ERR_BAD_STATE);
    CHECK(j_task_state(s, c) == JT_COMPLETED);
    JValue cr = j_value_null();
    CHECK(j_task_result(s, c, &cr) == JR_OK);
    CHECK(cr.tag == JV_BOOL && !cr.as.b); /* callback saw the rejected cancel */

    j_rt_free(s);
    printf("task_state_machine: OK\n");
}

static void test_task_new_recoverable(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue sentinel = mkstr(s, "out-sentinel");

    JValue add = make_add_fn(s); /* arity 2 */
    JValue nums[2];
    nums[0] = j_value_float(1.0);
    nums[1] = j_value_float(2.0);
    size_t before = j_gc_object_count(s);
    JValue out = sentinel;
    CHECK(j_task_new(s, add, nums, 1, &out) == JR_ERR_ARITY);
    CHECK(out.as.ptr == sentinel.as.ptr);
    CHECK(j_gc_object_count(s) == before);
    CHECK(!j_vm_function_is_validated(s, add)); /* arity failed first */

    /* Invalid bytecode function: BAD_ENCODING, zero object/out effects. */
    JValue kbad[1];
    kbad[0] = j_value_bool(true);
    uint32_t badcode[2] = {U(JO_LOAD_CONST, 3), U(JO_RET, 0)};
    JValue badfn = mkfn(s, "bad-task-fn", 0, 0, kbad, 1, badcode, 2);
    JValue out2 = sentinel;
    size_t before2 = j_gc_object_count(s);
    CHECK(j_task_new(s, badfn, NULL, 0, &out2) == JR_ERR_BAD_ENCODING);
    CHECK(out2.as.ptr == sentinel.as.ptr);
    CHECK(j_gc_object_count(s) == before2);
    CHECK(!j_vm_function_is_validated(s, badfn));

    /* Multiple failures report the first check: arity before validation. */
    JValue badarity = mkfn(s, "bad-arity-fn", 1, 1, NULL, 0, badcode, 2);
    JValue out3 = sentinel;
    size_t before3 = j_gc_object_count(s);
    CHECK(j_task_new(s, badarity, NULL, 0, &out3) == JR_ERR_ARITY);
    CHECK(out3.as.ptr == sentinel.as.ptr);
    CHECK(!j_vm_function_is_validated(s, badarity));
    CHECK(j_gc_object_count(s) == before3);
    JValue onearg[1];
    onearg[0] = j_value_null();
    CHECK(j_task_new(s, badarity, onearg, 1, &out3) == JR_ERR_BAD_ENCODING);
    CHECK(out3.as.ptr == sentinel.as.ptr);
    CHECK(j_gc_object_count(s) == before3);

    /* Successful validation is cached on fn and repeated creation works. */
    JValue okfn = make_ret_true_fn(s);
    CHECK(!j_vm_function_is_validated(s, okfn));
    JValue t1;
    CHECK(j_task_new(s, okfn, NULL, 0, &t1) == JR_OK);
    CHECK(j_vm_function_is_validated(s, okfn));
    JValue t2;
    CHECK(j_task_new(s, okfn, NULL, 0, &t2) == JR_OK);
    CHECK(t1.as.ptr != t2.as.ptr);
    CHECK(j_task_state(s, t1) == JT_PENDING);
    CHECK(j_task_state(s, t2) == JT_PENDING);

    j_rt_free(s);
    printf("task_new_recoverable: OK\n");
}

/* ---- Scheduler: FIFO, cancellation, determinism ---- */

static void test_scheduler_fifo_and_cancel(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue fn = make_log_fn(s);
    JValue a = mkstr(s, "A");
    JValue b = mkstr(s, "B");
    JValue c = mkstr(s, "C");
    JValue args[1];
    JValue ta, tb, tc;
    args[0] = a;
    CHECK(j_task_new(s, fn, args, 1, &ta) == JR_OK);
    args[0] = b;
    CHECK(j_task_new(s, fn, args, 1, &tb) == JR_OK);
    args[0] = c;
    CHECK(j_task_new(s, fn, args, 1, &tc) == JR_OK);

    log_reset();
    CHECK(j_task_start(s, ta) == JR_OK);
    CHECK(j_task_start(s, tb) == JR_OK);
    CHECK(j_task_start(s, tc) == JR_OK);
    JValue d1 = j_task_drive(s);
    JValue d2 = j_task_drive(s);
    JValue d3 = j_task_drive(s);
    CHECK(d1.as.ptr == ta.as.ptr);
    CHECK(d2.as.ptr == tb.as.ptr);
    CHECK(d3.as.ptr == tc.as.ptr);
    CHECK(strcmp(g_log, "ABC") == 0);
    CHECK(j_task_drive(s).tag == JV_NULL);
    CHECK(j_task_state(s, ta) == JT_COMPLETED);
    CHECK(j_task_state(s, tb) == JT_COMPLETED);
    CHECK(j_task_state(s, tc) == JT_COMPLETED);
    JValue ra, rb, rc;
    CHECK(j_task_result(s, ta, &ra) == JR_OK);
    CHECK(j_task_result(s, tb, &rb) == JR_OK);
    CHECK(j_task_result(s, tc, &rc) == JR_OK);
    CHECK(ra.as.ptr == a.as.ptr && rb.as.ptr == b.as.ptr &&
          rc.as.ptr == c.as.ptr);

    /* RN-E-P-07: cancel the middle READY task; remaining order A,C. */
    JValue fn2 = make_log_fn(s);
    JValue sA = mkstr(s, "A");
    JValue sB = mkstr(s, "B");
    JValue sC = mkstr(s, "C");
    JValue xa, xb, xc;
    args[0] = sA;
    CHECK(j_task_new(s, fn2, args, 1, &xa) == JR_OK);
    args[0] = sB;
    CHECK(j_task_new(s, fn2, args, 1, &xb) == JR_OK);
    args[0] = sC;
    CHECK(j_task_new(s, fn2, args, 1, &xc) == JR_OK);
    CHECK(j_task_start(s, xa) == JR_OK);
    CHECK(j_task_start(s, xb) == JR_OK);
    CHECK(j_task_start(s, xc) == JR_OK);
    log_reset();
    CHECK(j_task_cancel(s, xb) == JR_OK);
    CHECK(j_task_state(s, xb) == JT_CANCELLED);
    JValue xd1 = j_task_drive(s);
    JValue xd2 = j_task_drive(s);
    CHECK(xd1.as.ptr == xa.as.ptr);
    CHECK(xd2.as.ptr == xc.as.ptr);
    CHECK(j_task_drive(s).tag == JV_NULL);
    CHECK(strcmp(g_log, "AC") == 0);
    CHECK(j_task_state(s, xb) == JT_CANCELLED);

    j_rt_free(s);
    printf("scheduler_fifo_and_cancel: OK\n");
}

static void determinism_sequence(char* buf, size_t cap) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue fn = make_log_fn(s);
    JValue a = mkstr(s, "A");
    JValue b = mkstr(s, "B");
    JValue c = mkstr(s, "C");
    JValue args[1];
    JValue ta, tb, tc;
    args[0] = a;
    CHECK(j_task_new(s, fn, args, 1, &ta) == JR_OK);
    args[0] = b;
    CHECK(j_task_new(s, fn, args, 1, &tb) == JR_OK);
    args[0] = c;
    CHECK(j_task_new(s, fn, args, 1, &tc) == JR_OK);
    log_reset();
    CHECK(j_task_start(s, ta) == JR_OK);
    CHECK(j_task_start(s, tb) == JR_OK);
    CHECK(j_task_start(s, tc) == JR_OK);
    CHECK(j_task_cancel(s, tb) == JR_OK);
    JValue d1 = j_task_drive(s);
    JValue d2 = j_task_drive(s);
    JValue d3 = j_task_drive(s);
    CHECK(d1.as.ptr == ta.as.ptr);
    CHECK(d2.as.ptr == tc.as.ptr);
    CHECK(d3.tag == JV_NULL);
    snprintf(buf, cap, "%s|%d%d%d", g_log, (int)j_task_state(s, ta),
             (int)j_task_state(s, tb), (int)j_task_state(s, tc));
    j_rt_free(s);
}

static void test_scheduler_determinism(void) {
    char b1[64];
    char b2[64];
    determinism_sequence(b1, sizeof b1);
    determinism_sequence(b2, sizeof b2);
    CHECK(strcmp(b1, b2) == 0);
    CHECK(strcmp(b1, "AC|353") == 0);
    printf("scheduler_determinism: OK\n");
}

/* ---- await: FIFO progression, terminals, auto-start ---- */

static void test_await_basic(void) {
    {
        /* RN-E-P-08: await(B) drives A then B; B's result is delivered. */
        JState* s = j_rt_new();
        JValue fn = make_log_fn(s);
        JValue a = mkstr(s, "A");
        JValue b = mkstr(s, "B");
        JValue args[1];
        JValue ta, tb;
        args[0] = a;
        CHECK(j_task_new(s, fn, args, 1, &ta) == JR_OK);
        args[0] = b;
        CHECK(j_task_new(s, fn, args, 1, &tb) == JR_OK);
        log_reset();
        CHECK(j_task_start(s, ta) == JR_OK);
        CHECK(j_task_start(s, tb) == JR_OK);
        JValue out = j_value_null();
        CHECK(j_task_await(s, tb, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && out.as.ptr == b.as.ptr);
        CHECK(strcmp(g_log, "AB") == 0);
        CHECK(j_task_state(s, ta) == JT_COMPLETED);
        CHECK(j_task_state(s, tb) == JT_COMPLETED);
        JValue ra;
        CHECK(j_task_result(s, ta, &ra) == JR_OK);
        CHECK(ra.as.ptr == a.as.ptr);

        /* RN-E-P-09: terminal await is immediate, idempotent and drives
         * nothing. */
        JValue o2 = j_value_null();
        CHECK(j_task_await(s, tb, &o2) == JR_OK);
        CHECK(o2.as.ptr == b.as.ptr);
        CHECK(strcmp(g_log, "AB") == 0);
        CHECK(j_task_drive(s).tag == JV_NULL);
        j_rt_free(s);
    }
    {
        /* RN-E-P-09: awaiting an already-terminal task while another task is
         * READY must not drive that other task. */
        JState* s = j_rt_new();
        JValue fn = make_log_fn(s);
        JValue a = mkstr(s, "A");
        JValue c = mkstr(s, "C");
        JValue args[1];
        JValue ta, tc;
        args[0] = a;
        CHECK(j_task_new(s, fn, args, 1, &ta) == JR_OK);
        args[0] = c;
        CHECK(j_task_new(s, fn, args, 1, &tc) == JR_OK);
        log_reset();
        CHECK(j_task_start(s, ta) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == ta.as.ptr);
        CHECK(j_task_start(s, tc) == JR_OK);
        JValue out = j_value_null();
        CHECK(j_task_await(s, ta, &out) == JR_OK);
        CHECK(out.as.ptr == a.as.ptr);
        CHECK(strcmp(g_log, "A") == 0);
        CHECK(j_task_state(s, tc) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == tc.as.ptr);
        CHECK(strcmp(g_log, "AC") == 0);
        j_rt_free(s);
    }
    {
        /* RN-E-P-10: await(PENDING) auto-starts at the FIFO tail. B was
         * started first, so execution order is B,T. */
        JState* s = j_rt_new();
        JValue fn = make_log_fn(s);
        JValue b = mkstr(s, "B");
        JValue tstr = mkstr(s, "T");
        JValue args[1];
        JValue tb, tt;
        args[0] = b;
        CHECK(j_task_new(s, fn, args, 1, &tb) == JR_OK);
        args[0] = tstr;
        CHECK(j_task_new(s, fn, args, 1, &tt) == JR_OK);
        log_reset();
        CHECK(j_task_start(s, tb) == JR_OK);
        JValue out = j_value_null();
        CHECK(j_task_await(s, tt, &out) == JR_OK);
        CHECK(out.as.ptr == tstr.as.ptr);
        CHECK(strcmp(g_log, "BT") == 0);
        CHECK(j_task_state(s, tb) == JT_COMPLETED);
        CHECK(j_task_state(s, tt) == JT_COMPLETED);
        j_rt_free(s);
    }
    {
        /* RN-E-P-11: await on CANCELLED returns JR_ERR_CANCELLED and leaves
         * *out untouched. */
        JState* s = j_rt_new();
        JValue fn = make_ret_true_fn(s);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_cancel(s, t) == JR_OK);
        JValue sentinel = mkstr(s, "sentinel");
        JValue out = sentinel;
        CHECK(j_task_await(s, t, &out) == JR_ERR_CANCELLED);
        CHECK(out.as.ptr == sentinel.as.ptr);
        CHECK(j_task_await(s, t, &out) == JR_ERR_CANCELLED);
        CHECK(out.as.ptr == sentinel.as.ptr);
        j_rt_free(s);
    }
    printf("await_basic: OK\n");
}

/* ---- Run-internal spawn and cancel ---- */

static void test_spawn_and_in_run_cancel(void) {
    {
        /* RN-E-P-12: a native callback called by task A creates and starts
         * task B; B is queued at the tail and driven only after A finishes. */
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        JValue fnb = make_call_native_fn(s, "spawn-b-fn", native_log_b, 0);
        g_spawn_fn = fnb;
        j_root_push(s, &fnb);
        JValue fna = make_call_native_fn(s, "spawn-a-fn", native_spawn_b, 1);
        JValue ta;
        CHECK(j_task_new(s, fna, NULL, 0, &ta) == JR_OK);
        g_spawn_task = j_value_null();
        g_spawn_rc = JR_OK;
        log_reset();
        CHECK(j_task_start(s, ta) == JR_OK);
        JValue drove = j_task_drive(s);
        CHECK(drove.as.ptr == ta.as.ptr);
        CHECK(strcmp(g_log, "A") == 0);
        CHECK(g_spawn_rc == JR_OK);
        CHECK(g_spawn_task.tag == JV_TASK);
        CHECK(j_task_state(s, ta) == JT_COMPLETED);
        CHECK(j_task_state(s, g_spawn_task) == JT_READY);
        JValue drove2 = j_task_drive(s);
        CHECK(drove2.as.ptr == g_spawn_task.as.ptr);
        CHECK(strcmp(g_log, "AB") == 0);
        CHECK(j_task_state(s, g_spawn_task) == JT_COMPLETED);
        CHECK(j_task_drive(s).tag == JV_NULL);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    {
        /* RN-E-P-15 (first shape): a callback of task A cancels READY B;
         * B never runs and await(B) reports JR_ERR_CANCELLED. */
        JState* s = j_rt_new();
        JValue fna = make_call_native_fn(s, "cancel-b-fn",
                                         native_cancel_target, 0);
        JValue logfn = make_log_fn(s);
        JValue bstr = mkstr(s, "B");
        JValue args[1];
        args[0] = bstr;
        JValue tb, ta;
        CHECK(j_task_new(s, logfn, args, 1, &tb) == JR_OK);
        CHECK(j_task_new(s, fna, NULL, 0, &ta) == JR_OK);
        g_cancel_target = tb;
        g_cancel_rc = JR_OK;
        log_reset();
        CHECK(j_task_start(s, ta) == JR_OK);
        CHECK(j_task_start(s, tb) == JR_OK);
        JValue drove = j_task_drive(s);
        CHECK(drove.as.ptr == ta.as.ptr);
        CHECK(g_cancel_rc == JR_OK);
        CHECK(j_task_state(s, tb) == JT_CANCELLED);
        CHECK(strcmp(g_log, "A") == 0);
        CHECK(j_task_state(s, ta) == JT_COMPLETED);
        JValue cr = j_value_null();
        CHECK(j_task_result(s, ta, &cr) == JR_OK);
        CHECK(cr.tag == JV_BOOL && cr.as.b);
        JValue sentinel = mkstr(s, "sentinel");
        JValue out = sentinel;
        CHECK(j_task_await(s, tb, &out) == JR_ERR_CANCELLED);
        CHECK(out.as.ptr == sentinel.as.ptr);
        CHECK(j_task_drive(s).tag == JV_NULL);
        j_rt_free(s);
    }
    {
        /* RN-E-P-15 (second shape): the target itself is cancelled while
         * await(B) is advancing the FIFO; await observes CANCELLED and
         * returns immediately. */
        JState* s = j_rt_new();
        JValue fna = make_call_native_fn(s, "cancel-b-fn",
                                         native_cancel_target, 0);
        JValue logfn = make_log_fn(s);
        JValue bstr = mkstr(s, "B");
        JValue args[1];
        args[0] = bstr;
        JValue tb, ta;
        CHECK(j_task_new(s, logfn, args, 1, &tb) == JR_OK);
        CHECK(j_task_new(s, fna, NULL, 0, &ta) == JR_OK);
        g_cancel_target = tb;
        g_cancel_rc = JR_OK;
        log_reset();
        CHECK(j_task_start(s, ta) == JR_OK);
        CHECK(j_task_start(s, tb) == JR_OK);
        JValue sentinel = mkstr(s, "sentinel");
        JValue out = sentinel;
        CHECK(j_task_await(s, tb, &out) == JR_ERR_CANCELLED);
        CHECK(out.as.ptr == sentinel.as.ptr);
        CHECK(g_cancel_rc == JR_OK);
        CHECK(strcmp(g_log, "A") == 0);
        CHECK(j_task_state(s, ta) == JT_COMPLETED);
        CHECK(j_task_state(s, tb) == JT_CANCELLED);
        CHECK(j_task_drive(s).tag == JV_NULL);
        j_rt_free(s);
    }
    printf("spawn_and_in_run_cancel: OK\n");
}

/* ---- Per-drive step budget ---- */

static void test_step_budget_per_drive(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue loop = make_loop_fn(s);
    uint32_t bcode[5] = {U(JO_NOP, 0), U(JO_NOP, 0), U(JO_NOP, 0),
                         U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
    JValue bfn = mkfn(s, "five-step-fn", 0, 0, NULL, 0, bcode, 5);
    JValue ta, tb;
    CHECK(j_task_new(s, loop, NULL, 0, &ta) == JR_OK);
    CHECK(j_task_new(s, bfn, NULL, 0, &tb) == JR_OK);
    j_vm_set_limits(s, 5, 0, 0);
    CHECK(j_task_start(s, ta) == JR_OK);
    CHECK(j_task_start(s, tb) == JR_OK);

    JValue d1 = j_task_drive(s);
    CHECK(d1.as.ptr == ta.as.ptr);
    JTask* pta = (JTask*)ta.as.ptr;
    CHECK(pta->state == JT_FAILED);
    CHECK(pta->error == JR_ERR_STEP_LIMIT);
    CHECK(pta->exception.tag == JV_NULL);
    CHECK(pta->result.tag == JV_NULL);
    JVmErrorInfo e1;
    j_vm_last_error(s, &e1);
    CHECK(e1.code == JR_ERR_STEP_LIMIT && e1.fn.as.ptr == loop.as.ptr &&
          e1.ip == 0);

    /* RN-E-P-20: a VM internal error never fills exception; await returns
     * the saved error and does not write *out. */
    JValue sentinel = mkstr(s, "sentinel");
    JValue exout = sentinel;
    CHECK(j_task_exception(s, ta, &exout) == JR_ERR_BAD_STATE);
    CHECK(exout.as.ptr == sentinel.as.ptr);
    JValue out = sentinel;
    CHECK(j_task_await(s, ta, &out) == JR_ERR_STEP_LIMIT);
    CHECK(out.as.ptr == sentinel.as.ptr);

    /* B receives a fresh full 5-step budget and succeeds exactly at it. */
    JValue d2 = j_task_drive(s);
    CHECK(d2.as.ptr == tb.as.ptr);
    CHECK(j_task_state(s, tb) == JT_COMPLETED);
    JValue r;
    CHECK(j_task_result(s, tb, &r) == JR_OK);
    CHECK(r.tag == JV_BOOL && r.as.b);
    JVmErrorInfo e2;
    j_vm_last_error(s, &e2);
    CHECK(e2.code == JR_OK);

    j_vm_set_limits(s, 0, 0, 0);
    j_rt_free(s);
    printf("step_budget_per_drive: OK\n");
}

/* ---- Exception interaction ---- */

static void test_exception_interaction(void) {
    {
        /* RN-E-P-17 / P-22: uncaught throwable -> FAILED; exception getter,
         * result discipline and repeated await idempotence. */
        JState* s = j_rt_new();
        JValue cls = mkclass(s, "TaskErr", j_value_null());
        JValue tv = mkthrow(s, cls, "boom", j_value_null());
        JValue k[1];
        k[0] = tv;
        uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                            U(JO_RET, 0)};
        JValue fn = mkfn(s, "task-throw", 0, 0, k, 1, code, 3);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        JTask* tp = (JTask*)t.as.ptr;
        CHECK(tp->state == JT_FAILED);
        CHECK(tp->error == JR_ERR_UNCAUGHT);
        CHECK(tp->exception.tag == JV_OBJECT &&
              tp->exception.as.ptr == tv.as.ptr);
        CHECK(tp->result.tag == JV_NULL);

        JValue ex = j_value_null();
        CHECK(j_task_exception(s, t, &ex) == JR_OK);
        CHECK(ex.tag == JV_OBJECT && ex.as.ptr == tv.as.ptr);
        CHECK(j_throwable_class(s, ex).as.ptr == cls.as.ptr);
        CHECK(strcmp(j_string_data(s, j_throwable_message(s, ex)), "boom") ==
              0);

        JValue sentinel = mkstr(s, "sentinel");
        JValue got = sentinel;
        CHECK(j_task_result(s, t, &got) == JR_ERR_BAD_STATE);
        CHECK(got.as.ptr == sentinel.as.ptr);

        for (int i = 0; i < 3; ++i) {
            JValue aout = sentinel;
            CHECK(j_task_await(s, t, &aout) == JR_ERR_UNCAUGHT);
            CHECK(aout.tag == JV_OBJECT && aout.as.ptr == tv.as.ptr);
        }
        JVmErrorInfo e;
        j_vm_last_error(s, &e);
        CHECK(e.code == JR_ERR_UNCAUGHT && e.fn.as.ptr == fn.as.ptr &&
              e.ip == 1);
        j_rt_free(s);
    }
    {
        /* RN-E-P-18: an in-task catch keeps the task COMPLETED and returns
         * the caught handle as the ordinary task result. */
        JState* s = j_rt_new();
        JValue cls = mkclass(s, "CatchErr", j_value_null());
        JValue tv = mkthrow(s, cls, "caught", j_value_null());
        JValue k[2];
        k[0] = tv;
        k[1] = j_value_null();
        uint32_t code[5] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                            U(JO_LOAD_FALSE, 0), U(JO_RET, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "task-catch", 0, 0, k, 2, code, 5);
        JVmExEntry e = mke(0, 2, 4, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        JTask* tp = (JTask*)t.as.ptr;
        CHECK(tp->state == JT_COMPLETED);
        CHECK(tp->error == JR_OK);
        CHECK(tp->result.as.ptr == tv.as.ptr);
        CHECK(tp->exception.tag == JV_NULL);
        JValue r = j_value_null();
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(r.as.ptr == tv.as.ptr);
        JValue sentinel = mkstr(s, "sentinel");
        JValue ex = sentinel;
        CHECK(j_task_exception(s, t, &ex) == JR_ERR_BAD_STATE);
        CHECK(ex.as.ptr == sentinel.as.ptr);
        j_rt_free(s);
    }
    {
        /* RN-E-P-19: the finally body runs while state is still RUNNING;
         * only after j_vm_run returns does the task become FAILED. */
        JState* s = j_rt_new();
        JValue cls = mkclass(s, "FinErr", j_value_null());
        JValue tv = mkthrow(s, cls, "finally-first", j_value_null());
        JValue probe = mknative(s, "record-state", 0, native_record_state);
        JValue k[2];
        k[0] = tv;
        k[1] = probe;
        uint32_t code[10];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_LOAD_NULL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_LOAD_CONST, 1);
        code[5] = U(JO_CALL, 0);
        code[6] = U(JO_POP, 0);
        code[7] = U(JO_END_FINALLY, 0);
        code[8] = U(JO_LOAD_NULL, 0);
        code[9] = U(JO_RET, 0);
        JValue fn = mkfn(s, "task-finally", 0, 0, k, 2, code, 10);
        JVmExEntry e = mke(0, 2, 4, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        g_self_task = t;
        g_observed_state = (JTaskState)(-1);
        g_flag_hits = 0;
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(g_flag_hits == 1);
        CHECK(g_observed_state == JT_RUNNING);
        JTask* tp = (JTask*)t.as.ptr;
        CHECK(tp->state == JT_FAILED);
        CHECK(tp->error == JR_ERR_UNCAUGHT);
        CHECK(tp->exception.as.ptr == tv.as.ptr);
        j_rt_free(s);
    }
    {
        /* RN-E-P-21: the RN-D native bridge works inside a task: caught ->
         * COMPLETED; uncaught -> FAILED with the identical throwable. */
        JState* s = j_rt_new();
        JValue cls = mkclass(s, "BridgeTaskErr", j_value_null());
        JValue tv = mkthrow(s, cls, "bridge", j_value_null());
        g_bridge_throwable = tv;
        JValue nf = mknative(s, "throw-const", 0, native_throw_const);

        JValue k[2];
        k[0] = nf;
        k[1] = j_value_null();
        uint32_t code[5] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                            U(JO_LOAD_NULL, 0), U(JO_RET, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "task-bridge-catch", 0, 0, k, 2, code, 5);
        JVmExEntry e = mke(0, 2, 4, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        JValue r = j_value_null();
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(r.as.ptr == tv.as.ptr);
        CHECK(((JTask*)t.as.ptr)->exception.tag == JV_NULL);

        JValue ku[1];
        ku[0] = nf;
        uint32_t ucode[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                             U(JO_RET, 0)};
        JValue fnu = mkfn(s, "task-bridge-uncaught", 0, 0, ku, 1, ucode, 3);
        JValue tu;
        CHECK(j_task_new(s, fnu, NULL, 0, &tu) == JR_OK);
        CHECK(j_task_start(s, tu) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == tu.as.ptr);
        CHECK(j_task_state(s, tu) == JT_FAILED);
        JValue ex = j_value_null();
        CHECK(j_task_exception(s, tu, &ex) == JR_OK);
        CHECK(ex.as.ptr == tv.as.ptr);
        JValue out = mkstr(s, "sentinel");
        JValue sentinel = out;
        CHECK(j_task_await(s, tu, &out) == JR_ERR_UNCAUGHT);
        CHECK(out.as.ptr == tv.as.ptr);
        CHECK(out.as.ptr != sentinel.as.ptr);
        j_rt_free(s);
    }
    printf("exception_interaction: OK\n");
}

static void test_getter_state_mismatch(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue rettrue = make_ret_true_fn(s);
    JValue sentinel = mkstr(s, "sentinel");
    JValue out;

    /* PENDING: both getters reject and leave *out untouched. */
    JValue p;
    CHECK(j_task_new(s, rettrue, NULL, 0, &p) == JR_OK);
    out = sentinel;
    CHECK(j_task_result(s, p, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);
    out = sentinel;
    CHECK(j_task_exception(s, p, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);

    /* READY: both getters reject. */
    JValue rdy;
    CHECK(j_task_new(s, rettrue, NULL, 0, &rdy) == JR_OK);
    CHECK(j_task_start(s, rdy) == JR_OK);
    out = sentinel;
    CHECK(j_task_result(s, rdy, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);
    out = sentinel;
    CHECK(j_task_exception(s, rdy, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);
    CHECK(j_task_cancel(s, rdy) == JR_OK);
    out = sentinel;
    CHECK(j_task_result(s, rdy, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);
    out = sentinel;
    CHECK(j_task_exception(s, rdy, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);

    /* COMPLETED: exception getter rejects; result getter succeeds. */
    JValue c;
    CHECK(j_task_new(s, rettrue, NULL, 0, &c) == JR_OK);
    CHECK(j_task_start(s, c) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == c.as.ptr);
    out = sentinel;
    CHECK(j_task_exception(s, c, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);
    out = j_value_null();
    CHECK(j_task_result(s, c, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b);

    /* FAILED because of a language exception: result rejects, exception
     * succeeds. FAILED because of an internal error: both reject. */
    JValue cls = mkclass(s, "MismatchErr", j_value_null());
    JValue tv = mkthrow(s, cls, "x", j_value_null());
    JValue k[1];
    k[0] = tv;
    uint32_t tcode[3] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0), U(JO_RET, 0)};
    JValue fthrow = mkfn(s, "mismatch-throw", 0, 0, k, 1, tcode, 3);
    JValue f;
    CHECK(j_task_new(s, fthrow, NULL, 0, &f) == JR_OK);
    CHECK(j_task_start(s, f) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == f.as.ptr);
    out = sentinel;
    CHECK(j_task_result(s, f, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);
    out = j_value_null();
    CHECK(j_task_exception(s, f, &out) == JR_OK);
    CHECK(out.as.ptr == tv.as.ptr);

    JValue loop = make_loop_fn(s);
    JValue fi;
    CHECK(j_task_new(s, loop, NULL, 0, &fi) == JR_OK);
    CHECK(j_task_start(s, fi) == JR_OK);
    j_vm_set_limits(s, 1, 0, 0);
    CHECK(j_task_drive(s).as.ptr == fi.as.ptr);
    j_vm_set_limits(s, 0, 0, 0);
    CHECK(j_task_state(s, fi) == JT_FAILED);
    CHECK(((JTask*)fi.as.ptr)->exception.tag == JV_NULL);
    out = sentinel;
    CHECK(j_task_result(s, fi, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);
    out = sentinel;
    CHECK(j_task_exception(s, fi, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);

    /* CANCELLED: both reject. */
    JValue x;
    CHECK(j_task_new(s, rettrue, NULL, 0, &x) == JR_OK);
    CHECK(j_task_cancel(s, x) == JR_OK);
    out = sentinel;
    CHECK(j_task_result(s, x, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);
    out = sentinel;
    CHECK(j_task_exception(s, x, &out) == JR_ERR_BAD_STATE);
    CHECK(out.as.ptr == sentinel.as.ptr);

    j_rt_free(s);
    printf("getter_state_mismatch: OK\n");
}

/* ---- Drive/await equivalence with a direct j_vm_run ---- */

static void test_equivalence_with_vm_run(void) {
    {
        /* Success path: same fn, same result, same step position, same
         * last_error. */
        JState* s = j_rt_new();
        JValue k[1];
        k[0] = mknative(s, "step-probe", 0, native_step_probe);
        uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "step-probe-fn", 0, 0, k, 1, code, 3);
        j_vm_set_limits(s, 100, 0, 0);
        g_steps_seen = 0;
        JValue dout = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &dout) == JR_OK);
        uint64_t direct_steps = g_steps_seen;
        JVmErrorInfo de;
        j_vm_last_error(s, &de);

        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        g_steps_seen = 0;
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        uint64_t task_steps = g_steps_seen;
        CHECK(task_steps == direct_steps);
        JValue r = j_value_null();
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(r.tag == JV_BOOL && r.as.b);
        CHECK(dout.tag == JV_BOOL && dout.as.b);
        JVmErrorInfo te;
        j_vm_last_error(s, &te);
        CHECK(te.code == de.code && te.fn.as.ptr == de.fn.as.ptr &&
              te.ip == de.ip && te.line == de.line);
        j_vm_set_limits(s, 0, 0, 0);
        j_rt_free(s);
    }
    {
        /* Argument-bearing function: direct result and task result agree. */
        JState* s = j_rt_new();
        JValue add = make_add_fn(s);
        JValue args[2];
        args[0] = j_value_float(4.0);
        args[1] = j_value_float(5.5);
        JValue dout = j_value_null();
        CHECK(j_vm_run(s, add, args, 2, &dout) == JR_OK);
        JValue t;
        CHECK(j_task_new(s, add, args, 2, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        JValue r = j_value_null();
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(dout.tag == JV_FLOAT && r.tag == JV_FLOAT &&
              dout.as.f == r.as.f);
        j_rt_free(s);
    }
    {
        /* Uncaught path: identical error code, throwable, last_error origin. */
        JState* s = j_rt_new();
        JValue cls = mkclass(s, "EquivErr", j_value_null());
        JValue tv = mkthrow(s, cls, "equiv", j_value_null());
        JValue k[1];
        k[0] = tv;
        uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                            U(JO_RET, 0)};
        JValue fn = mkfn(s, "equiv-throw", 0, 0, k, 1, code, 3);
        uint32_t lines[3] = {10, 42, 12};
        j_vm_function_set_line_table(s, fn, lines);
        JValue dout = mkstr(s, "sentinel");
        CHECK(j_vm_run(s, fn, NULL, 0, &dout) == JR_ERR_UNCAUGHT);
        JVmErrorInfo de;
        j_vm_last_error(s, &de);
        CHECK(de.code == JR_ERR_UNCAUGHT && de.ip == 1 && de.line == 42);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        JValue ex = j_value_null();
        CHECK(j_task_exception(s, t, &ex) == JR_OK);
        CHECK(ex.as.ptr == tv.as.ptr && dout.as.ptr == tv.as.ptr);
        JVmErrorInfo te;
        j_vm_last_error(s, &te);
        CHECK(te.code == de.code && te.fn.as.ptr == de.fn.as.ptr &&
              te.ip == de.ip && te.line == de.line);
        j_rt_free(s);
    }
    {
        /* Step-limit path: identical code and last_error. */
        JState* s = j_rt_new();
        JValue loop = make_loop_fn(s);
        j_vm_set_limits(s, 7, 0, 0);
        JValue dout = j_value_null();
        CHECK(j_vm_run(s, loop, NULL, 0, &dout) == JR_ERR_STEP_LIMIT);
        JVmErrorInfo de;
        j_vm_last_error(s, &de);
        JValue t;
        CHECK(j_task_new(s, loop, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_FAILED);
        CHECK(((JTask*)t.as.ptr)->error == JR_ERR_STEP_LIMIT);
        JVmErrorInfo te;
        j_vm_last_error(s, &te);
        CHECK(te.code == de.code && te.fn.as.ptr == de.fn.as.ptr &&
              te.ip == de.ip && te.line == de.line);
        j_vm_set_limits(s, 0, 0, 0);
        j_rt_free(s);
    }
    printf("equivalence_with_vm_run: OK\n");
}

/* ---- GC integration (RN-E-P-GC1..4) ---- */

static void test_gc_roots(void) {
    {
        /* RN-E-P-GC1: a rooted PENDING task keeps fn and its argument family
         * alive under stress; after start/drive the argument returns intact. */
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        JValue fn = make_ret_arg_fn(s);
        JValue arr = j_array_new(s);
        JValue inner = mkstr(s, "inner-string");
        j_array_push(s, arr, inner);
        JValue args[1];
        args[0] = arr;
        JValue t;
        CHECK(j_task_new(s, fn, args, 1, &t) == JR_OK);
        j_root_push(s, &t);
        j_gc_set_stress(s, true);
        for (int i = 0; i < 100; ++i) {
            JValue junk;
            CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
            (void)junk;
        }
        CHECK(j_task_state(s, t) == JT_PENDING);
        JTask* tp = (JTask*)t.as.ptr;
        CHECK(tp->fn == (JBytecodeFunction*)fn.as.ptr);
        CHECK(tp->argc == 1 && tp->args[0].as.ptr == arr.as.ptr);
        CHECK(j_array_len(s, arr) == 1);
        JValue got = j_array_get(s, arr, 0);
        CHECK(j_string_equal(s, got, inner));

        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        JValue r = j_value_null();
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(r.as.ptr == arr.as.ptr);
        JValue got2 = j_array_get(s, r, 0);
        CHECK(j_string_equal(s, got2, inner));
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    {
        /* RN-E-P-GC1: a READY task has no host root at all; the FIFO buffer
         * root keeps it and its argument alive under stress, and drive's own
         * root protects it while running. */
        JState* s = j_rt_new();
        JValue fn = make_ret_arg_fn(s);
        JValue arg = mkstr(s, "ready-family");
        JValue args[1];
        args[0] = arg;
        JValue t;
        CHECK(j_task_new(s, fn, args, 1, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        j_gc_set_stress(s, true);
        for (int i = 0; i < 100; ++i) {
            JValue junk;
            CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
            (void)junk;
        }
        CHECK(j_task_state(s, t) == JT_READY);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        JValue r = j_value_null();
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(r.as.ptr == arg.as.ptr);
        j_gc_set_stress(s, false);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    {
        /* RN-E-P-GC1: a rooted terminal task keeps result's class/message
         * family alive; dropping all roots collects everything. */
        JState* s = j_rt_new();
        size_t mark = j_root_mark(s);
        JValue cls = mkclass(s, "ResultErr", j_value_null());
        JValue tv = mkthrow(s, cls, "result-msg", j_value_null());
        JValue fn = make_ret_arg_fn(s);
        JValue args[1];
        args[0] = tv;
        JValue t;
        CHECK(j_task_new(s, fn, args, 1, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        JValue r0 = j_value_null();
        CHECK(j_task_result(s, t, &r0) == JR_OK);
        CHECK(r0.as.ptr == tv.as.ptr);

        j_root_push(s, &t);
        j_gc_set_stress(s, true);
        for (int i = 0; i < 100; ++i) {
            JValue junk;
            CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
            (void)junk;
        }
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        JValue r = j_value_null();
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(r.as.ptr == tv.as.ptr);
        CHECK(j_throwable_class(s, r).as.ptr == cls.as.ptr);
        CHECK(strcmp(j_string_data(s, j_throwable_message(s, r)),
                     "result-msg") == 0);
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    {
        /* RN-E-P-GC1: a rooted FAILED task keeps its exception family alive
         * through stress collections. */
        JState* s = j_rt_new();
        size_t mark = j_root_mark(s);
        JValue cls = mkclass(s, "FailFamilyErr", j_value_null());
        JValue tv = mkthrow(s, cls, "fail-msg", j_value_null());
        JValue k[1];
        k[0] = tv;
        uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                            U(JO_RET, 0)};
        JValue fn = mkfn(s, "fail-family-fn", 0, 0, k, 1, code, 3);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_FAILED);

        j_root_push(s, &t);
        j_gc_set_stress(s, true);
        for (int i = 0; i < 100; ++i) {
            JValue junk;
            CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
            (void)junk;
        }
        JValue ex = j_value_null();
        CHECK(j_task_exception(s, t, &ex) == JR_OK);
        CHECK(ex.as.ptr == tv.as.ptr);
        CHECK(j_throwable_class(s, ex).as.ptr == cls.as.ptr);
        CHECK(strcmp(j_string_data(s, j_throwable_message(s, ex)),
                     "fail-msg") == 0);
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    printf("gc_roots: OK\n");
}

static void test_gc_stress_and_cycles(void) {
    {
        /* RN-E-P-GC2: stress over create/start/await with six tasks (FIFO
         * expansion past its initial capacity 4) with no host root of any
         * task or of the task function. Only the argument strings are
         * rooted; the function and tasks are kept alive by the FIFO / drive
         * root. Each task body allocates, so collections happen while a task
         * is RUNNING. */
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        JValue fn = make_log_alloc_fn(s);
        JValue strs[6];
        for (int i = 0; i < 6; ++i) {
            char txt[2];
            txt[0] = (char)('A' + i);
            txt[1] = '\0';
            strs[i] = mkstr(s, txt);
        }
        for (int i = 0; i < 6; ++i) j_root_push(s, &strs[i]);
        JValue tasks[6];
        log_reset();
        j_gc_set_stress(s, true);
        for (int i = 0; i < 6; ++i) {
            JValue args[1];
            args[0] = strs[i];
            CHECK(j_task_new(s, fn, args, 1, &tasks[i]) == JR_OK);
            CHECK(j_task_start(s, tasks[i]) == JR_OK);
        }
        for (int i = 0; i < 6; ++i) {
            CHECK(j_task_state(s, tasks[i]) == JT_READY);
        }
        JValue out = j_value_null();
        CHECK(j_task_await(s, tasks[5], &out) == JR_OK);
        CHECK(out.as.ptr == strs[5].as.ptr);
        CHECK(strcmp(g_log, "ABCDEF") == 0);
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    {
        /* RN-E-P-GC3: set_const before start makes task -> fn -> constants ->
         * task a closed cycle. A rooted cycle marks safely; an unrooted
         * cycle is reclaimed and repeated collect stays at zero. */
        JState* s = j_rt_new();
        size_t mark = j_root_mark(s);
        JValue k[1];
        k[0] = j_value_null();
        uint32_t code[2] = {U(JO_LOAD_CONST, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "cycle-task-fn", 0, 0, k, 1, code, 2);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        j_vm_function_set_const(s, fn, 0, t);
        j_root_push(s, &t);
        j_gc_collect(s);
        size_t n = j_gc_object_count(s);
        CHECK(n > 0);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == n);
        CHECK(j_task_state(s, t) == JT_PENDING);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        JValue r = j_value_null();
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(r.as.ptr == t.as.ptr);
        j_gc_collect(s);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    printf("gc_stress_and_cycles: OK\n");
}

static void test_gc_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue fn = make_ret_true_fn(s);
    j_root_push(s, &fn);

    /* RN-E-P-GC4: 5000 rounds create/start/drive/drop-root with periodic
     * collections. No task is rooted by the host across the loop. */
    for (int i = 0; i < 5000; ++i) {
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        JValue r = j_value_null();
        CHECK(j_task_result(s, t, &r) == JR_OK);
        CHECK(r.tag == JV_BOOL && r.as.b);
        if ((i + 1) % 64 == 0) j_gc_collect(s);
    }
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    /* j_rt_free must release queued/ready and pending tasks, their args
     * buffers and the FIFO buffer without double free or leak. */
    JValue fn2 = make_ret_arg_fn(s);
    JValue arg = mkstr(s, "free-arg");
    JValue args[1];
    args[0] = arg;
    JValue ready[10];
    JValue pend[10];
    for (int i = 0; i < 10; ++i) {
        CHECK(j_task_new(s, fn2, args, 1, &ready[i]) == JR_OK);
        CHECK(j_task_start(s, ready[i]) == JR_OK);
        CHECK(j_task_new(s, fn2, args, 1, &pend[i]) == JR_OK);
    }
    CHECK(j_gc_object_count(s) > 20);
    j_rt_free(s);
    printf("gc_churn: OK\n");
}

/* ---- Abort-class programming errors (run in child processes) ---- */

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    uint32_t ret_code[1] = {U(JO_RET, 0)};
    JValue out = j_value_null();

    if (strcmp(mode, "new-fn-function") == 0) {
        JValue nf = mknative(s, "abort-native", 0, native_drive_in_run);
        (void)j_task_new(s, nf, NULL, 0, &out);
    } else if (strcmp(mode, "new-fn-null") == 0) {
        (void)j_task_new(s, j_value_null(), NULL, 0, &out);
    } else if (strcmp(mode, "new-fn-float") == 0) {
        (void)j_task_new(s, j_value_float(1.0), NULL, 0, &out);
    } else if (strcmp(mode, "new-fn-object") == 0) {
        JValue c = mkclass(s, "AbortC", j_value_null());
        (void)j_task_new(s, c, NULL, 0, &out);
    } else if (strcmp(mode, "new-s-null") == 0) {
        (void)j_task_new(NULL, j_value_null(), NULL, 0, &out);
    } else if (strcmp(mode, "new-out-null") == 0) {
        JValue fn = mkfn(s, "abort-fn", 0, 0, NULL, 0, ret_code, 1);
        (void)j_task_new(s, fn, NULL, 0, NULL);
    } else if (strcmp(mode, "new-args-null") == 0) {
        uint32_t code[2] = {U(JO_LOAD_LOCAL, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "abort-arg-fn", 1, 1, NULL, 0, code, 2);
        (void)j_task_new(s, fn, NULL, 1, &out);
    } else if (strcmp(mode, "start-bad-handle") == 0) {
        (void)j_task_start(s, j_value_null());
    } else if (strcmp(mode, "cancel-bad-handle") == 0) {
        (void)j_task_cancel(s, j_value_bool(true));
    } else if (strcmp(mode, "state-bad-handle") == 0) {
        (void)j_task_state(s, j_value_null());
    } else if (strcmp(mode, "state-wrong-kind") == 0) {
        JValue c = mkclass(s, "AbortKindC", j_value_null());
        JValue fake;
        fake.tag = JV_TASK;
        fake.as.ptr = c.as.ptr;
        (void)j_task_state(s, fake);
    } else if (strcmp(mode, "result-bad-handle") == 0) {
        (void)j_task_result(s, j_value_null(), &out);
    } else if (strcmp(mode, "exception-bad-handle") == 0) {
        (void)j_task_exception(s, j_value_float(1.0), &out);
    } else if (strcmp(mode, "await-bad-handle") == 0) {
        (void)j_task_await(s, j_value_null(), &out);
    } else if (strcmp(mode, "result-out-null") == 0) {
        JValue fn = mkfn(s, "abort-fn", 0, 0, NULL, 0, ret_code, 1);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        (void)j_task_result(s, t, NULL);
    } else if (strcmp(mode, "exception-out-null") == 0) {
        JValue fn = mkfn(s, "abort-fn", 0, 0, NULL, 0, ret_code, 1);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        (void)j_task_exception(s, t, NULL);
    } else if (strcmp(mode, "await-out-null") == 0) {
        JValue fn = mkfn(s, "abort-fn", 0, 0, NULL, 0, ret_code, 1);
        JValue t;
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        (void)j_task_await(s, t, NULL);
    } else if (strcmp(mode, "drive-s-null") == 0) {
        (void)j_task_drive(NULL);
    } else if (strcmp(mode, "drive-running") == 0 ||
               strcmp(mode, "await-running") == 0) {
        JNativeFn cb = (strcmp(mode, "drive-running") == 0)
                           ? native_drive_in_run
                           : native_await_in_run;
        JValue nf = mknative(s, "reenter-native", 0, cb);
        JValue k[1];
        k[0] = nf;
        uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                            U(JO_RET, 0)};
        JValue caller = mkfn(s, "reenter-caller", 0, 0, k, 1, code, 3);
        JValue rout;
        (void)j_vm_run(s, caller, NULL, 0, &rout);
    } else {
        /* Unknown child mode: return normally so the parent sees a failure. */
        j_rt_free(s);
        exit(0);
    }
    /* Reaching this line means the aborting API did not abort. */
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
    static const char* const modes[] = {
        "new-fn-function", "new-fn-null", "new-fn-float", "new-fn-object",
        "new-s-null", "new-out-null", "new-args-null", "start-bad-handle",
        "cancel-bad-handle", "state-bad-handle", "state-wrong-kind",
        "result-bad-handle", "exception-bad-handle", "await-bad-handle",
        "result-out-null", "exception-out-null", "await-out-null",
        "drive-s-null", "drive-running", "await-running",
    };
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
        if (!self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for mode '%s'\n", modes[i]);
            CHECK(false);
        }
    }
    printf("abort_cases: OK\n");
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
    test_task_object_basic();
    test_task_state_machine();
    test_task_new_recoverable();
    test_scheduler_fifo_and_cancel();
    test_scheduler_determinism();
    test_await_basic();
    test_spawn_and_in_run_cancel();
    test_step_budget_per_drive();
    test_exception_interaction();
    test_getter_state_mismatch();
    test_equivalence_with_vm_run();
    test_gc_roots();
    test_gc_stress_and_cycles();
    test_gc_churn();
    test_abort_cases(argv[0]);
    printf("all RN-E tests passed\n");
    return 0;
}
