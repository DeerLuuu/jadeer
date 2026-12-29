/* async v1 runtime tests (t3): event loop, await resume, task states,
 * timers and GC roots.  Contract: docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md
 * (sections 4-7 and the R-ASY / G-ASY matrices in section 10).
 *
 * White-box tests: they include runtime_internal.h and inspect JTask /
 * JAsyncState fields directly, exactly like the RN-E/RN-F suites.
 */
#include "jadeer_rt.h"
#include "runtime_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <process.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,         \
                    __LINE__, #cond);                                        \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

/* ---- async v1 frozen layout / enum anchors ---- */

_Static_assert(sizeof(JTask) == 200, "JTask 176 -> 200 (async v1 append)");
_Static_assert(offsetof(JTask, kind) == 176, "JTask.kind at 176");
_Static_assert(offsetof(JTask, timer_deadline) == 184, "deadline at 184");
_Static_assert(offsetof(JTask, timer_seq) == 192, "timer_seq at 192");
_Static_assert(JT_TIMED == 7, "JT_TIMED == 7");
_Static_assert(JT_WAITING == 6 && JT_PENDING == 0 && JT_COMPLETED == 3,
               "old task state values unchanged");
_Static_assert(JTASK_BYTECODE == 0 && JTASK_IMMEDIATE == 1 &&
                   JTASK_TIMER == 2,
               "JTaskKind values");
_Static_assert(J_HOST_BUILTIN_COUNT == 152u && J_HOST_REGISTRY_SLOTS == 161u,
               "async.* rows 149..152 appended");
_Static_assert(J_HOST_CAP_ASYNC == (1u << 13), "J_HOST_CAP_ASYNC bit");
_Static_assert(sizeof(JValue) == 16 && sizeof(JVm) == 240 &&
                   sizeof(JTaskSnapshot) == 152,
               "existing layouts unchanged");

/* ---- builders ---- */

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

static JTask* task_raw(JValue t) {
    CHECK(t.tag == JV_TASK && t.as.ptr != NULL);
    CHECK(((JGcObject*)t.as.ptr)->kind == OBJ_TASK);
    return (JTask*)t.as.ptr;
}

static JValue bconst(JState* s, const char* name) {
    JValue f = j_host_builtin(s, name, strlen(name));
    CHECK(f.tag == JV_FUNCTION);
    return f;
}

static JValue call_builtin(JState* s, const char* name, const JValue* args,
                           size_t argc, JValue* out) {
    JValue f = bconst(s, name);
    JResult rc = j_function_call(s, f, args, argc, out);
    CHECK(rc == JR_OK);
    return *out;
}

static JValue make_sleep(JState* s, int64_t ms) {
    JValue arg = j_value_int(ms);
    JValue out = j_value_null();
    (void)call_builtin(s, "async.sleep", &arg, 1, &out);
    CHECK(out.tag == JV_TASK);
    return out;
}

static JValue make_yield_now(JState* s) {
    JValue out = j_value_null();
    (void)call_builtin(s, "async.yield_now", NULL, 0, &out);
    CHECK(out.tag == JV_TASK);
    return out;
}

/* Returns the bool result of async.try_start(args[0]). */
static bool try_start_value(JState* s, JValue v) {
    JValue out = j_value_null();
    (void)call_builtin(s, "async.try_start", &v, 1, &out);
    CHECK(out.tag == JV_BOOL);
    return out.as.b;
}

/* New JState with the CORE host registry installed and automatic GC off so
 * raw C-local handles used by the functional tests are never collected. */
static JState* new_async_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_gc_set_auto(s, false);
    return s;
}

/* Clears the FIFO without going through the schedule (white-box helper used
 * to reach the defensive silent-deadlock state). */
static void force_empty_ready_fifo(JState* s) {
    s->tasks.len = 0;
    if (s->tasks.root != 0) j_root_buffer_set(s, s->tasks.root, 0);
}

/* ---- native observation callbacks ---- */

static char g_log[8192];
static size_t g_log_len;

static void log_reset(void) {
    g_log_len = 0;
    g_log[0] = '\0';
}

static JResult native_log(JState* s, const JValue* args, size_t argc,
                          JValue* out) {
    size_t n;
    const char* data;
    CHECK(argc == 1);
    CHECK(args[0].tag == JV_STRING);
    data = j_string_data(s, args[0]);
    n = j_string_len(s, args[0]);
    CHECK(g_log_len + n < sizeof g_log);
    memcpy(g_log + g_log_len, data, n);
    g_log_len += n;
    g_log[g_log_len] = '\0';
    *out = args[0];
    return JR_OK;
}

static JValue g_handles[8];

static JResult native_get_handle(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    int idx;
    (void)s;
    CHECK(argc == 1);
    CHECK(args[0].tag == JV_FLOAT);
    idx = (int)args[0].as.f;
    CHECK(idx >= 0 && idx < 8);
    *out = g_handles[idx];
    return JR_OK;
}

static const char* g_make_text = "kept-result";

static JResult native_make_string(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    CHECK(j_string_new(s, g_make_text, strlen(g_make_text), out) == JR_OK);
    return JR_OK;
}

static JResult native_alloc_junk(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    JValue junk;
    (void)args;
    (void)argc;
    CHECK(j_string_new(s, "junk-alloc", 10, &junk) == JR_OK);
    (void)junk;
    *out = j_value_null();
    return JR_OK;
}

static JResult native_get_self(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    (void)args;
    (void)argc;
    CHECK(s->vm.owner != NULL);
    out->tag = JV_TASK;
    out->as.ptr = s->vm.owner;
    return JR_OK;
}

static int g_try_start_running = -1;

static JResult native_trystart_running(JState* s, const JValue* args,
                                       size_t argc, JValue* out) {
    JValue v;
    (void)args;
    (void)argc;
    v = g_handles[0];
    {
        JValue r = j_value_null();
        JValue f = bconst(s, "async.try_start");
        CHECK(j_function_call(s, f, &v, 1, &r) == JR_OK);
        CHECK(r.tag == JV_BOOL);
        g_try_start_running = r.as.b ? 1 : 0;
        *out = r;
    }
    return JR_OK;
}

/* ---- bytecode body builders ---- */

/* arity 0: log `text`, return `ret`. */
static JValue make_log_ret_fn(JState* s, const char* name, const char* text,
                              JValue ret) {
    JValue k[3];
    uint32_t code[8];
    size_t c = 0;
    k[0] = mknative(s, "log", 1, native_log);
    k[1] = mkstr(s, text);
    k[2] = ret;
    code[c++] = U(JO_LOAD_CONST, 0);
    code[c++] = U(JO_LOAD_CONST, 1);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 2);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 3, code, c);
}

/* arity 0: log first; await yield_now(); log second; return null. */
static JValue make_log_yield_log_fn(JState* s, const char* name,
                                    const char* first, const char* second) {
    JValue k[4];
    uint32_t code[20];
    size_t c = 0;
    k[0] = mknative(s, "log", 1, native_log);
    k[1] = mkstr(s, first);
    k[2] = bconst(s, "async.yield_now");
    k[3] = mkstr(s, second);
    code[c++] = U(JO_LOAD_CONST, 0);
    code[c++] = U(JO_LOAD_CONST, 1);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 2);
    code[c++] = U(JO_CALL, 0);
    code[c++] = U(JO_AWAIT, 0);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 0);
    code[c++] = U(JO_LOAD_CONST, 3);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_NULL, 0);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 4, code, c);
}

/* Sample A main: spawn A, spawn B, await yield_now(), log "M", return null. */
static JValue make_main_abm_fn(JState* s, JValue afn, JValue bfn) {
    JValue k[9];
    uint32_t code[40];
    size_t c = 0;
    k[0] = mknative(s, "log", 1, native_log);
    k[1] = mkstr(s, "A");
    k[2] = mkstr(s, "B");
    k[3] = bconst(s, "async.new_task");
    k[4] = afn;
    k[5] = bfn;
    k[6] = bconst(s, "async.try_start");
    k[7] = bconst(s, "async.yield_now");
    k[8] = mkstr(s, "M");
    /* locals 0 = A task, locals 1 = B task. */
    code[c++] = U(JO_LOAD_CONST, 3);
    code[c++] = U(JO_LOAD_CONST, 4);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_STORE_LOCAL, 0);
    code[c++] = U(JO_LOAD_CONST, 3);
    code[c++] = U(JO_LOAD_CONST, 5);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_STORE_LOCAL, 1);
    code[c++] = U(JO_LOAD_CONST, 6);
    code[c++] = U(JO_LOAD_LOCAL, 0);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 6);
    code[c++] = U(JO_LOAD_LOCAL, 1);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 7);
    code[c++] = U(JO_CALL, 0);
    code[c++] = U(JO_AWAIT, 0);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 0);
    code[c++] = U(JO_LOAD_CONST, 8);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_NULL, 0);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, "main-abm", 0, 2, k, 9, code, c);
}

/* arity 0: infinite `while true: await yield_now()` (use_sleep=false) or
 * `while true: await sleep(0)` (use_sleep=true). */
static JValue make_async_loop_fn(JState* s, const char* name, bool use_sleep) {
    JValue k[2];
    uint32_t code[10];
    size_t c = 0;
    k[0] = bconst(s, use_sleep ? "async.sleep" : "async.yield_now");
    k[1] = j_value_int(0);
    code[c++] = U(JO_LOAD_CONST, 0);
    if (use_sleep) code[c++] = U(JO_LOAD_CONST, 1);
    code[c++] = U(JO_CALL, use_sleep ? 1u : 0u);
    code[c++] = U(JO_AWAIT, 0);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_JUMP, 0);
    code[c++] = U(JO_LOAD_NULL, 0);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 2, code, c);
}

/* arity 0: await yield_now() `count` times, then return `ret`. */
static JValue make_yield_n_ret_fn(JState* s, const char* name, size_t count,
                                  JValue ret) {
    JValue k[2];
    uint32_t code[64];
    size_t c = 0;
    k[0] = bconst(s, "async.yield_now");
    k[1] = ret;
    for (size_t i = 0; i < count; ++i) {
        code[c++] = U(JO_LOAD_CONST, 0);
        code[c++] = U(JO_CALL, 0);
        code[c++] = U(JO_AWAIT, 0);
        code[c++] = U(JO_POP, 0);
    }
    code[c++] = U(JO_LOAD_CONST, 1);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 2, code, c);
}

/* arity 0: await sleep(ms); return ret. */
static JValue make_wait_sleep_ret_fn(JState* s, const char* name, int64_t ms,
                                     JValue ret) {
    JValue k[3];
    uint32_t code[8];
    size_t c = 0;
    k[0] = bconst(s, "async.sleep");
    k[1] = j_value_int(ms);
    k[2] = ret;
    code[c++] = U(JO_LOAD_CONST, 0);
    code[c++] = U(JO_LOAD_CONST, 1);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_AWAIT, 0);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 2);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 3, code, c);
}

/* arity 0: the wrapper the compiler emits for a coroutine main: return
 * async.new_task(body).  j_async_run_main then adopts the returned Task. */
static JValue make_adopt_main_fn(JState* s, const char* name, JValue body) {
    JValue k[2];
    uint32_t code[4];
    k[0] = bconst(s, "async.new_task");
    k[1] = body;
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_LOAD_CONST, 1);
    code[2] = U(JO_CALL, 1);
    code[3] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 2, code, 4);
}

/* arity 0: throw `e` (uncaught). */
static JValue make_throw_fn(JState* s, const char* name, JValue e) {
    JValue k[1];
    uint32_t code[4];
    k[0] = e;
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_THROW, 0);
    code[2] = U(JO_LOAD_NULL, 0);
    code[3] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 1, code, 4);
}

/* arity 0: await sleep(0) (inside a wildcard catch), then throw e.  The
 * catch handler returns the thrown throwable, so the task COMPLETES with e
 * when the await-throw is catchable. */
static JValue make_wait_then_throw_catch_fn(JState* s, const char* name,
                                            JValue e) {
    JValue k[4];
    uint32_t code[10];
    JValue fn;
    JVmExEntry tab[1];
    k[0] = bconst(s, "async.sleep");
    k[1] = j_value_int(0);
    k[2] = e;
    k[3] = j_value_null(); /* wildcard class for JVX_EXCEPT */
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_LOAD_CONST, 1);
    code[2] = U(JO_CALL, 1);
    code[3] = U(JO_AWAIT, 0);
    code[4] = U(JO_POP, 0);
    code[5] = U(JO_LOAD_CONST, 2);
    code[6] = U(JO_THROW, 0);
    code[7] = U(JO_LOAD_NULL, 0);
    code[8] = U(JO_RET, 0);
    code[9] = U(JO_RET, 0); /* catch handler: return the exception operand */
    fn = mkfn(s, name, 0, 0, k, 4, code, 10);
    tab[0] = mke(0, 7, 9, (uint32_t)JVX_EXCEPT, 3);
    j_vm_function_set_ex_table(s, fn, tab, 1);
    return fn;
}

/* arity 0: await sleep(0), then THROW e with no handler. */
static JValue make_wait_then_uncaught_throw_fn(JState* s, const char* name,
                                               JValue e) {
    JValue k[3];
    uint32_t code[10];
    k[0] = bconst(s, "async.sleep");
    k[1] = j_value_int(0);
    k[2] = e;
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_LOAD_CONST, 1);
    code[2] = U(JO_CALL, 1);
    code[3] = U(JO_AWAIT, 0);
    code[4] = U(JO_POP, 0);
    code[5] = U(JO_LOAD_CONST, 2);
    code[6] = U(JO_THROW, 0);
    code[7] = U(JO_LOAD_NULL, 0);
    code[8] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 3, code, 9);
}

/* arity 0: try { throw e; } finally { await sleep(0); } catch (wildcard)
 * { return e; }  -- the pending exception must survive the timer await. */
static JValue make_finally_sleep_await_fn(JState* s, const char* name,
                                          JValue e) {
    JValue k[4];
    uint32_t code[12];
    JValue fn;
    JVmExEntry tab[2];
    k[0] = e;
    k[1] = bconst(s, "async.sleep");
    k[2] = j_value_int(0);
    k[3] = j_value_null();
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_THROW, 0);
    code[2] = U(JO_RET, 0);
    /* FINALLY handler at 3: */
    code[3] = U(JO_LOAD_CONST, 1);
    code[4] = U(JO_LOAD_CONST, 2);
    code[5] = U(JO_CALL, 1);
    code[6] = U(JO_AWAIT, 0);
    code[7] = U(JO_POP, 0);
    code[8] = U(JO_END_FINALLY, 0);
    code[9] = U(JO_LOAD_NULL, 0);
    code[10] = U(JO_RET, 0);
    /* EXCEPT wildcard handler at 11: return the exception operand. */
    code[11] = U(JO_RET, 0);
    fn = mkfn(s, name, 0, 0, k, 4, code, 12);
    tab[0] = mke(0, 2, 3, (uint32_t)JVX_FINALLY, 0);
    tab[1] = mke(0, 8, 11, (uint32_t)JVX_EXCEPT, 3);
    j_vm_function_set_ex_table(s, fn, tab, 2);
    return fn;
}

/* arity 0: return 12.5 from inside a try/finally whose handler awaits
 * sleep(0) before END_FINALLY delivers the pending return. */
static JValue make_return_pending_await_fn(JState* s, const char* name) {
    JValue k[4];
    uint32_t code[14];
    JValue fn;
    JVmExEntry tab[1];
    k[0] = j_value_float(5.0);
    k[1] = j_value_float(12.5);
    k[2] = bconst(s, "async.sleep");
    k[3] = j_value_int(0);
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_STORE_LOCAL, 0);
    code[2] = U(JO_LOAD_CONST, 1);
    code[3] = U(JO_RET, 0);
    code[4] = U(JO_LOAD_NULL, 0);
    code[5] = U(JO_RET, 0);
    code[6] = U(JO_LOAD_CONST, 2);
    code[7] = U(JO_LOAD_CONST, 3);
    code[8] = U(JO_CALL, 1);
    code[9] = U(JO_AWAIT, 0);
    code[10] = U(JO_POP, 0);
    code[11] = U(JO_END_FINALLY, 0);
    code[12] = U(JO_LOAD_NULL, 0);
    code[13] = U(JO_RET, 0);
    fn = mkfn(s, name, 0, 1, k, 4, code, 14);
    tab[0] = mke(2, 4, 6, (uint32_t)JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, tab, 1);
    return fn;
}

/* arity 0: await g_handles[idx], return the awaited result. */
static JValue make_await_handle_fn(JState* s, const char* name, double idx) {
    JValue k[2];
    uint32_t code[5];
    k[0] = mknative(s, "get-handle", 1, native_get_handle);
    k[1] = j_value_float(idx);
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_LOAD_CONST, 1);
    code[2] = U(JO_CALL, 1);
    code[3] = U(JO_AWAIT, 0);
    code[4] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 2, code, 5);
}

/* arity 1, locals 1: await args[0], return its result. */
static JValue make_await_arg_fn(JState* s, const char* name) {
    uint32_t code[3];
    code[0] = U(JO_LOAD_LOCAL, 0);
    code[1] = U(JO_AWAIT, 0);
    code[2] = U(JO_RET, 0);
    return mkfn(s, name, 1, 1, NULL, 0, code, 3);
}

/* arity 1, locals 1: await args[0] inside try/catch(wildcard); the catch
 * handler returns the caught throwable. */
static JValue make_await_arg_catch_fn(JState* s, const char* name) {
    JValue k[1];
    uint32_t code[5];
    JValue fn;
    JVmExEntry e[1];
    k[0] = j_value_null();
    code[0] = U(JO_LOAD_LOCAL, 0);
    code[1] = U(JO_AWAIT, 0);
    code[2] = U(JO_LOAD_NULL, 0);
    code[3] = U(JO_RET, 0);
    code[4] = U(JO_RET, 0);
    fn = mkfn(s, name, 1, 1, k, 1, code, 5);
    e[0] = mke(0, 2, 4, (uint32_t)JVX_EXCEPT, 0);
    j_vm_function_set_ex_table(s, fn, e, 1);
    return fn;
}

/* arity 1, locals 1: return args[0] unchanged. */
static JValue make_ret_arg_fn(JState* s, const char* name) {
    uint32_t code[2];
    code[0] = U(JO_LOAD_LOCAL, 0);
    code[1] = U(JO_RET, 0);
    return mkfn(s, name, 1, 1, NULL, 0, code, 2);
}

/* arity 0: return a constant. */
static JValue make_const_ret_fn(JState* s, const char* name, JValue v) {
    JValue k[1];
    uint32_t code[2];
    k[0] = v;
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 1, code, 2);
}

/* arity 0, locals 1: return g_handles[idx] (no await). */
static JValue make_return_handle_fn(JState* s, const char* name, double idx) {
    JValue k[2];
    uint32_t code[4];
    k[0] = mknative(s, "get-handle", 1, native_get_handle);
    k[1] = j_value_float(idx);
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_LOAD_CONST, 1);
    code[2] = U(JO_CALL, 1);
    code[3] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 2, code, 4);
}

/* arity 0: self-await via a native returning the running task handle. */
static JValue make_self_await_fn(JState* s, const char* name) {
    JValue k[1];
    uint32_t code[4];
    k[0] = mknative(s, "get-self", 0, native_get_self);
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_CALL, 0);
    code[2] = U(JO_AWAIT, 0);
    code[3] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 1, code, 4);
}

/* arity 0, locals 1: spawn bg (async.new_task + try_start), log "m", return
 * `ret`.  (The runtime half of std.async.spawn; the TypeError guard is the
 * compiler's inline sequence.) */
static JValue make_spawn_main_fn(JState* s, const char* name, JValue bg,
                                 JValue ret) {
    JValue k[6];
    uint32_t code[16];
    size_t c = 0;
    k[0] = mknative(s, "log", 1, native_log);
    k[1] = mkstr(s, "m");
    k[2] = bconst(s, "async.new_task");
    k[3] = bg;
    k[4] = bconst(s, "async.try_start");
    k[5] = ret;
    code[c++] = U(JO_LOAD_CONST, 2);
    code[c++] = U(JO_LOAD_CONST, 3);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_STORE_LOCAL, 0);
    code[c++] = U(JO_LOAD_CONST, 4);
    code[c++] = U(JO_LOAD_LOCAL, 0);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 0);
    code[c++] = U(JO_LOAD_CONST, 1);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 5);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 1, k, 6, code, c);
}

/* arity 0, locals 1: spawn bg, log "m", then THROW e (no drain allowed). */
static JValue make_spawn_throw_main_fn(JState* s, const char* name, JValue bg,
                                       JValue e) {
    JValue k[6];
    uint32_t code[18];
    size_t c = 0;
    k[0] = mknative(s, "log", 1, native_log);
    k[1] = mkstr(s, "m");
    k[2] = bconst(s, "async.new_task");
    k[3] = bg;
    k[4] = bconst(s, "async.try_start");
    k[5] = e;
    code[c++] = U(JO_LOAD_CONST, 2);
    code[c++] = U(JO_LOAD_CONST, 3);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_STORE_LOCAL, 0);
    code[c++] = U(JO_LOAD_CONST, 4);
    code[c++] = U(JO_LOAD_LOCAL, 0);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 0);
    code[c++] = U(JO_LOAD_CONST, 1);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 5);
    code[c++] = U(JO_THROW, 0);
    code[c++] = U(JO_LOAD_NULL, 0);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 1, k, 6, code, c);
}

/* arity 0: `rounds` x { allocate junk; await yield_now(); } then log "g". */
static JValue make_alloc_yield_fn(JState* s, const char* name, size_t rounds) {
    JValue k[4];
    uint32_t code[256];
    size_t c = 0;
    CHECK(rounds <= 60);
    k[0] = mknative(s, "alloc-junk", 0, native_alloc_junk);
    k[1] = bconst(s, "async.yield_now");
    k[2] = mknative(s, "log", 1, native_log);
    k[3] = mkstr(s, "g");
    for (size_t i = 0; i < rounds; ++i) {
        code[c++] = U(JO_LOAD_CONST, 0);
        code[c++] = U(JO_CALL, 0);
        code[c++] = U(JO_POP, 0);
        code[c++] = U(JO_LOAD_CONST, 1);
        code[c++] = U(JO_CALL, 0);
        code[c++] = U(JO_AWAIT, 0);
        code[c++] = U(JO_POP, 0);
    }
    code[c++] = U(JO_LOAD_CONST, 2);
    code[c++] = U(JO_LOAD_CONST, 3);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_NULL, 0);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, k, 4, code, c);
}

/* arity 0, locals 2: spawn new_task(bgfn); make a fresh string; log "m";
 * return the fresh string.  Used for the captured-main-result root test:
 * the background task churns allocations while the loop drains. */
static JValue make_main_result_root_fn(JState* s, const char* name,
                                       JValue bgfn) {
    JValue k[6];
    uint32_t code[24];
    size_t c = 0;
    k[0] = bconst(s, "async.new_task");
    k[1] = bgfn;
    k[2] = bconst(s, "async.try_start");
    k[3] = mknative(s, "make-string", 0, native_make_string);
    k[4] = mknative(s, "log", 1, native_log);
    k[5] = mkstr(s, "m");
    code[c++] = U(JO_LOAD_CONST, 0);
    code[c++] = U(JO_LOAD_CONST, 1);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_STORE_LOCAL, 1);
    code[c++] = U(JO_LOAD_CONST, 2);
    code[c++] = U(JO_LOAD_LOCAL, 1);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_CONST, 3);
    code[c++] = U(JO_CALL, 0);
    code[c++] = U(JO_STORE_LOCAL, 0);
    code[c++] = U(JO_LOAD_CONST, 4);
    code[c++] = U(JO_LOAD_CONST, 5);
    code[c++] = U(JO_CALL, 1);
    code[c++] = U(JO_POP, 0);
    code[c++] = U(JO_LOAD_LOCAL, 0);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 2, k, 6, code, c);
}

/* ---- shared scenario runner (R-ASY-05 / R-ASY-23 / G-ASY-01) ---- */

static void run_order_scenario(bool stress, char* outbuf, size_t cap) {
    JState* s = new_async_state();
    JValue afn;
    JValue bfn;
    JValue mainfn;
    JValue out = j_value_null();
    JResult rc;
    size_t c1;
    log_reset();
    afn = make_log_yield_log_fn(s, "A-body", "A", "a");
    bfn = make_log_yield_log_fn(s, "B-body", "B", "b");
    mainfn = make_main_abm_fn(s, afn, bfn);
    if (stress) j_gc_set_stress(s, true);
    rc = j_async_run_main(s, mainfn, NULL, 0, &out);
    CHECK(rc == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(!s->async.loop_active);
    CHECK(s->tasks.len == 0);
    CHECK(s->async.timer_len == 0);
    CHECK(s->async.timer_root == 0 || s->buffers[s->async.timer_root - 1].count == 0);
    if (stress) j_gc_set_stress(s, false);
    /* Collection is idempotent once the loop has returned. */
    j_gc_collect(s);
    c1 = j_gc_object_count(s);
    j_gc_collect(s);
    CHECK(c1 == j_gc_object_count(s));
    CHECK(g_log_len < cap);
    memcpy(outbuf, g_log, g_log_len + 1);
    j_rt_free(s);
}

/* ======================================================================== */
/* R-ASY-01 / R-ASY-24: task kinds, layout, helper state/result             */
/* ======================================================================== */

static void test_r01_layout_and_kinds(void) {
    JState* s = new_async_state();
    JValue f = make_const_ret_fn(s, "f", j_value_int(1));
    JValue t;
    JValue h;
    JValue a;
    JValue b;
    JTask* tt;
    JTask* ht;
    JTask* at;
    JTask* bt;
    JValue r;
    CHECK(j_task_new(s, f, NULL, 0, &t) == JR_OK);
    tt = task_raw(t);
    CHECK(tt->kind == JTASK_BYTECODE);
    CHECK(tt->timer_deadline == 0 && tt->timer_seq == 0);
    CHECK(tt->state == JT_PENDING && tt->fn != NULL);

    CHECK(j_async_task_new_immediate(s, &h) == JR_OK);
    ht = task_raw(h);
    CHECK(ht->kind == JTASK_IMMEDIATE && ht->state == JT_PENDING);
    CHECK(ht->fn == NULL && ht->args == NULL && ht->argc == 0);
    CHECK(ht->snap == NULL && ht->waiters == NULL && ht->waiter_len == 0);
    CHECK(ht->timer_deadline == 0 && ht->timer_seq == 0);
    CHECK(j_task_state(s, h) == JT_PENDING);

    CHECK(j_async_task_new_timer(s, 10, &a) == JR_OK);
    CHECK(j_async_task_new_timer(s, 5, &b) == JR_OK);
    at = task_raw(a);
    bt = task_raw(b);
    CHECK(at->kind == JTASK_TIMER && at->state == JT_TIMED);
    CHECK(at->timer_deadline == 10 && at->timer_seq == 1);
    CHECK(bt->timer_deadline == 5 && bt->timer_seq == 2);
    CHECK(at->fn == NULL && at->args == NULL && at->argc == 0);
    CHECK(at->snap == NULL);
    CHECK(j_task_state(s, a) == JT_TIMED);
    CHECK(s->async.timer_len == 2);
    /* sorted by (deadline, seq): b(5) before a(10) despite creation order */
    CHECK(s->async.timer_items[0].as.ptr == b.as.ptr);
    CHECK(s->async.timer_deadlines[0] == 5);
    CHECK(s->async.timer_items[1].as.ptr == a.as.ptr);
    CHECK(s->async.timer_deadlines[1] == 10);
    CHECK(s->async.timer_root != 0);
    CHECK(s->buffers[s->async.timer_root - 1].used);
    CHECK(s->buffers[s->async.timer_root - 1].count == 2);
    CHECK(s->buffers[s->async.timer_root - 1].base == &s->async.timer_items);
    CHECK(s->buffers[s->async.timer_root - 1].owner == NULL);

    /* R-ASY-24: helper result/exception rules. */
    CHECK(j_task_result(s, a, &r) == JR_ERR_BAD_STATE);
    CHECK(j_task_exception(s, a, &r) == JR_ERR_BAD_STATE);
    CHECK(j_task_result(s, h, &r) == JR_ERR_BAD_STATE);
    CHECK(j_task_exception(s, h, &r) == JR_ERR_BAD_STATE);
    CHECK(j_task_start(s, h) == JR_OK);
    CHECK(j_task_state(s, h) == JT_READY);
    CHECK(j_task_result(s, h, &r) == JR_ERR_BAD_STATE);
    CHECK(j_task_drive(s).as.ptr == h.as.ptr);
    CHECK(j_task_state(s, h) == JT_COMPLETED);
    CHECK(j_task_result(s, h, &r) == JR_OK && r.tag == JV_NULL);
    CHECK(j_task_exception(s, h, &r) == JR_ERR_BAD_STATE);

    /* print.render on a Task is the frozen "<task>" (host_render_value). */
    {
        JValue rendered = j_value_null();
        JValue arg = t;
        (void)call_builtin(s, "print.render", &arg, 1, &rendered);
        CHECK(rendered.tag == JV_STRING);
        CHECK(j_string_len(s, rendered) == 6);
        CHECK(memcmp(j_string_data(s, rendered), "<task>", 6) == 0);
    }
    j_rt_free(s);
    printf("r01_layout_and_kinds: OK\n");
}

/* ======================================================================== */
/* R-ASY-02: j_task_start state rules                                         */
/* ======================================================================== */

static void test_r02_start_rules(void) {
    JState* s = new_async_state();
    JValue f = make_const_ret_fn(s, "f", j_value_int(3));
    JValue t;
    JValue h;
    JValue tm;
    JTask* tt;
    CHECK(j_task_new(s, f, NULL, 0, &t) == JR_OK);
    CHECK(j_async_task_new_immediate(s, &h) == JR_OK);
    tm = make_sleep(s, 5);
    CHECK(j_task_state(s, tm) == JT_TIMED);

    /* TIMED -> BAD_STATE with zero side effects. */
    CHECK(j_task_start(s, tm) == JR_ERR_BAD_STATE);
    CHECK(j_task_state(s, tm) == JT_TIMED);
    CHECK(s->async.timer_len == 1);
    CHECK(s->tasks.len == 0);

    /* PENDING immediate -> READY, enqueued at the tail. */
    CHECK(j_task_start(s, h) == JR_OK);
    CHECK(j_task_state(s, h) == JT_READY);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == h.as.ptr);
    CHECK(j_task_start(s, h) == JR_ERR_BAD_STATE);
    CHECK(s->tasks.len == 1);

    /* PENDING bytecode -> READY, enqueued after h. */
    CHECK(j_task_start(s, t) == JR_OK);
    CHECK(j_task_state(s, t) == JT_READY);
    CHECK(s->tasks.len == 2 && s->tasks.items[1].as.ptr == t.as.ptr);
    tt = task_raw(t);
    CHECK(tt->snap == NULL);

    /* The FIFO drives in strict order: h completes zero-step first. */
    CHECK(j_task_drive(s).as.ptr == h.as.ptr);
    CHECK(j_task_state(s, h) == JT_COMPLETED);
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    CHECK(j_task_drive(s).tag == JV_NULL);
    CHECK(j_task_state(s, tm) == JT_TIMED);
    CHECK(s->async.timer_len == 1);
    j_rt_free(s);
    printf("r02_start_rules: OK\n");
}

/* ======================================================================== */
/* R-ASY-03: helper zero-step completion + waiter wake order                 */
/* ======================================================================== */

static void test_r03_helper_zero_step(void) {
    JState* s = new_async_state();
    JValue h;
    JValue w1;
    JValue w2;
    JValue afn = make_await_arg_fn(s, "awaiter");
    JValue r;
    JValue drove;
    JVmErrorInfo before;
    JVmErrorInfo after;
    uint64_t instr_before;
    CHECK(j_async_task_new_immediate(s, &h) == JR_OK);
    CHECK(j_task_new(s, afn, &h, 1, &w1) == JR_OK);
    CHECK(j_task_new(s, afn, &h, 1, &w2) == JR_OK);
    CHECK(j_task_start(s, w1) == JR_OK);
    CHECK(j_task_start(s, w2) == JR_OK);

    CHECK(j_task_drive(s).as.ptr == w1.as.ptr);
    CHECK(j_task_state(s, w1) == JT_WAITING);
    CHECK(j_task_state(s, h) == JT_READY); /* await auto-start of PENDING */
    CHECK(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK(j_task_state(s, w2) == JT_WAITING);
    CHECK(task_raw(h)->waiter_len == 2);
    CHECK(task_raw(h)->waiters[0].as.ptr == w1.as.ptr);
    CHECK(task_raw(h)->waiters[1].as.ptr == w2.as.ptr);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == h.as.ptr);

    j_vm_last_error(s, &before);
    instr_before = s->vm_profile.instructions;
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == h.as.ptr);
    CHECK(s->vm_profile.instructions == instr_before); /* zero VM steps */
    CHECK(j_task_state(s, h) == JT_COMPLETED);
    CHECK(j_task_result(s, h, &r) == JR_OK && r.tag == JV_NULL);
    j_vm_last_error(s, &after);
    CHECK(after.code == before.code && after.ip == before.ip &&
          after.line == before.line && after.fn.tag == before.fn.tag &&
          after.fn.as.ptr == before.fn.as.ptr);
    /* waiters woken in registration order, appended to the FIFO tail. */
    CHECK(s->tasks.len == 2);
    CHECK(s->tasks.items[0].as.ptr == w1.as.ptr);
    CHECK(s->tasks.items[1].as.ptr == w2.as.ptr);
    CHECK(j_task_state(s, w1) == JT_READY);
    CHECK(j_task_state(s, w2) == JT_READY);
    CHECK(task_raw(w1)->resume_kind == JTRK_RESULT);
    CHECK(task_raw(w1)->resume_value.tag == JV_NULL);
    CHECK(task_raw(h)->waiter_len == 0 && task_raw(h)->waiters == NULL);
    CHECK(task_raw(h)->waiter_root == 0);
    CHECK(j_task_drive(s).as.ptr == w1.as.ptr);
    CHECK(j_task_state(s, w1) == JT_COMPLETED);
    CHECK(j_task_result(s, w1, &r) == JR_OK && r.tag == JV_NULL);
    CHECK(j_task_drive(s).as.ptr == w2.as.ptr);
    CHECK(j_task_state(s, w2) == JT_COMPLETED);
    CHECK(j_task_result(s, w2, &r) == JR_OK && r.tag == JV_NULL);
    j_rt_free(s);
    printf("r03_helper_zero_step: OK\n");
}

/* ======================================================================== */
/* R-ASY-04: await PENDING auto-start, completed immediate delivery          */
/* ======================================================================== */

static void test_r04_await_autostart_idempotent(void) {
    JState* s = new_async_state();
    JValue h;
    JValue a;
    JValue b;
    JValue c;
    JValue r;
    JValue tfn;
    JValue t;
    JValue a2;
    JValue afn = make_await_arg_fn(s, "await-arg");
    CHECK(j_async_task_new_immediate(s, &h) == JR_OK);
    CHECK(j_task_new(s, afn, &h, 1, &a) == JR_OK);
    CHECK(j_task_start(s, a) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_WAITING);
    CHECK(j_task_state(s, h) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == h.as.ptr);
    CHECK(j_task_state(s, h) == JT_COMPLETED);
    CHECK(j_task_state(s, a) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == a.as.ptr);
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    CHECK(j_task_result(s, a, &r) == JR_OK && r.tag == JV_NULL);

    /* Awaiting an already-COMPLETED task is immediate and repeatable. */
    CHECK(j_task_new(s, afn, &h, 1, &b) == JR_OK);
    CHECK(j_task_start(s, b) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == b.as.ptr);
    CHECK(j_task_state(s, b) == JT_COMPLETED);
    CHECK(j_task_result(s, b, &r) == JR_OK && r.tag == JV_NULL);
    CHECK(task_raw(b)->snap == NULL);
    CHECK(j_task_new(s, afn, &h, 1, &c) == JR_OK);
    CHECK(j_task_start(s, c) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == c.as.ptr);
    CHECK(j_task_state(s, c) == JT_COMPLETED);
    CHECK(task_raw(c)->wait_target.tag == JV_NULL);

    /* PENDING bytecode target: await auto-starts it. */
    tfn = make_const_ret_fn(s, "target", j_value_int(77));
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_new(s, afn, &t, 1, &a2) == JR_OK);
    CHECK(j_task_start(s, a2) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK(j_task_state(s, a2) == JT_WAITING);
    CHECK(j_task_state(s, t) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    CHECK(j_task_state(s, a2) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == a2.as.ptr);
    CHECK(j_task_state(s, a2) == JT_COMPLETED);
    CHECK(j_task_result(s, a2, &r) == JR_OK);
    CHECK(r.tag == JV_INT && r.as.i == 77);
    j_rt_free(s);
    printf("r04_await_autostart_idempotent: OK\n");
}

/* ======================================================================== */
/* R-ASY-05 / R-ASY-23: yield_now ordering sample A + determinism            */
/* ======================================================================== */

static void test_r05_yield_order_and_determinism(void) {
    char first[64];
    char second[64];
    char third[64];
    run_order_scenario(false, first, sizeof first);
    CHECK(strcmp(first, "ABMab") == 0);
    run_order_scenario(false, second, sizeof second);
    CHECK(strcmp(second, "ABMab") == 0);
    CHECK(strcmp(first, second) == 0);
    run_order_scenario(true, third, sizeof third);
    CHECK(strcmp(third, "ABMab") == 0);
    printf("r05_yield_order_and_determinism: OK (ABMab)\n");
}

/* ======================================================================== */
/* R-ASY-06 / R-ASY-07: try_start state machine, lazy coroutine calls        */
/* ======================================================================== */

static void test_r06_try_start_states(void) {
    JState* s = new_async_state();
    JValue h;
    JValue t;
    JValue completed;
    JValue cncl;
    JValue w;
    JValue h2;
    JValue fn;
    JValue cls;
    JValue e;
    JValue failfn;
    JValue failed;
    JValue afn = make_await_arg_fn(s, "awaiter");

    /* PENDING -> true (READY); READY -> false (second spawn). */
    CHECK(j_async_task_new_immediate(s, &h) == JR_OK);
    CHECK(try_start_value(s, h) == true);
    CHECK(j_task_state(s, h) == JT_READY);
    CHECK(try_start_value(s, h) == false);
    CHECK(j_task_state(s, h) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == h.as.ptr); /* complete it */

    /* non-task values -> false, never abort/throw. */
    CHECK(try_start_value(s, j_value_int(5)) == false);
    CHECK(try_start_value(s, j_value_null()) == false);
    CHECK(try_start_value(s, mkstr(s, "not a task")) == false);

    /* COMPLETED -> false. */
    CHECK(try_start_value(s, h) == false);

    /* TIMED (sleep task) -> false. */
    t = make_sleep(s, 50);
    CHECK(try_start_value(s, t) == false);
    CHECK(j_task_state(s, t) == JT_TIMED);

    /* PENDING bytecode -> true. */
    fn = make_const_ret_fn(s, "pending-bc", j_value_int(1));
    CHECK(j_task_new(s, fn, NULL, 0, &completed) == JR_OK);
    CHECK(try_start_value(s, completed) == true);
    CHECK(j_task_state(s, completed) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == completed.as.ptr);
    CHECK(j_task_state(s, completed) == JT_COMPLETED);
    CHECK(try_start_value(s, completed) == false);

    /* FAILED -> false. */
    cls = mkclass(s, "TryStartErr", j_value_null());
    e = mkthrow(s, cls, "boom", j_value_null());
    failfn = make_throw_fn(s, "fail-bc", e);
    CHECK(j_task_new(s, failfn, NULL, 0, &failed) == JR_OK);
    CHECK(j_task_start(s, failed) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == failed.as.ptr);
    CHECK(j_task_state(s, failed) == JT_FAILED);
    CHECK(try_start_value(s, failed) == false);

    /* CANCELLED -> false. */
    CHECK(j_async_task_new_immediate(s, &cncl) == JR_OK);
    CHECK(j_task_cancel(s, cncl) == JR_OK);
    CHECK(j_task_state(s, cncl) == JT_CANCELLED);
    CHECK(try_start_value(s, cncl) == false);

    /* WAITING -> false. */
    CHECK(j_async_task_new_immediate(s, &h2) == JR_OK);
    CHECK(j_task_new(s, afn, &h2, 1, &w) == JR_OK);
    CHECK(j_task_start(s, w) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_WAITING);
    CHECK(try_start_value(s, w) == false);
    CHECK(j_task_state(s, w) == JT_WAITING);
    /* drain h2/w before the RUNNING probe so the FIFO is empty afterwards. */
    CHECK(j_task_drive(s).as.ptr == h2.as.ptr);
    CHECK(j_task_state(s, w) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_COMPLETED);
    CHECK(s->tasks.len == 0);

    /* RUNNING -> false (observed from a native callback inside the slice). */
    {
        JValue selfcheck;
        JValue nf;
        JValue k[1];
        uint32_t code[3];
        nf = mknative(s, "trystart-running", 0, native_trystart_running);
        k[0] = nf;
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_RET, 0);
        fn = mkfn(s, "running-bc", 0, 0, k, 1, code, 3);
        CHECK(j_task_new(s, fn, NULL, 0, &selfcheck) == JR_OK);
        g_handles[0] = selfcheck;
        g_try_start_running = -1;
        CHECK(j_task_start(s, selfcheck) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == selfcheck.as.ptr);
        CHECK(g_try_start_running == 0);
        CHECK(j_task_state(s, selfcheck) == JT_COMPLETED);
    }
    j_rt_free(s);
    printf("r06_try_start_states: OK\n");
}

static void test_r07_lazy_new_task(void) {
    JState* s = new_async_state();
    JValue body;
    JValue nf;
    JValue t1;
    JValue t2;
    JValue argfn;
    JValue args[2];
    JValue t3;
    JValue r;
    log_reset();
    body = make_log_ret_fn(s, "lazy-body", "L", j_value_null());
    nf = bconst(s, "async.new_task");
    args[0] = body;
    CHECK(j_function_call(s, nf, args, 1, &t1) == JR_OK);
    CHECK(t1.tag == JV_TASK && task_raw(t1)->state == JT_PENDING);
    CHECK(task_raw(t1)->kind == JTASK_BYTECODE);
    CHECK(g_log_len == 0); /* body not executed */
    CHECK(j_function_call(s, nf, args, 1, &t2) == JR_OK);
    CHECK(t2.as.ptr != t1.as.ptr);
    CHECK(g_log_len == 0);
    CHECK(try_start_value(s, t1) == true);
    CHECK(g_log_len == 0); /* start only queues, does not run */
    CHECK(j_task_drive(s).as.ptr == t1.as.ptr);
    CHECK(strcmp(g_log, "L") == 0);
    CHECK(j_task_state(s, t1) == JT_COMPLETED);
    CHECK(try_start_value(s, t1) == false);
    CHECK(try_start_value(s, t2) == true);
    CHECK(j_task_drive(s).as.ptr == t2.as.ptr);
    CHECK(strcmp(g_log, "LL") == 0);

    /* new_task forwards its arguments (fn, 42) -> task result 42. */
    argfn = make_ret_arg_fn(s, "ret-arg");
    args[0] = argfn;
    args[1] = j_value_int(42);
    CHECK(j_function_call(s, nf, args, 2, &t3) == JR_OK);
    CHECK(j_task_state(s, t3) == JT_PENDING);
    CHECK(j_task_start(s, t3) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == t3.as.ptr);
    CHECK(j_task_state(s, t3) == JT_COMPLETED);
    CHECK(j_task_result(s, t3, &r) == JR_OK);
    CHECK(r.tag == JV_INT && r.as.i == 42);
    j_rt_free(s);
    printf("r07_lazy_new_task: OK\n");
}

/* ======================================================================== */
/* R-ASY-08 / R-ASY-09: virtual timer order, promotion appends to tail       */
/* ======================================================================== */

static void test_r08_timer_order(void) {
    JState* s = new_async_state();
    JValue a;
    JValue b;
    JValue out = j_value_null();
    CHECK(s->async.now_ms == 0);
    a = make_sleep(s, 30);
    b = make_sleep(s, 10);
    CHECK(task_raw(a)->timer_deadline == 30 && task_raw(a)->timer_seq == 1);
    CHECK(task_raw(b)->timer_deadline == 10 && task_raw(b)->timer_seq == 2);
    CHECK(s->async.timer_len == 2);
    CHECK(s->async.timer_items[0].as.ptr == b.as.ptr);
    CHECK(s->async.timer_items[1].as.ptr == a.as.ptr);
    CHECK(s->async.now_ms == 0); /* creation never advances the clock */
    CHECK(j_task_await(s, a, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(j_task_state(s, a) == JT_COMPLETED);
    CHECK(j_task_state(s, b) == JT_COMPLETED);
    CHECK(s->async.now_ms == 30);
    CHECK(s->async.timer_len == 0);
    CHECK(s->tasks.len == 0);
    /* Awaiting an already-completed timer task does not move the clock. */
    CHECK(j_task_await(s, b, &out) == JR_OK && out.tag == JV_NULL);
    CHECK(s->async.now_ms == 30);
    j_rt_free(s);

    /* Same deadline: creation order decides; only due timers are promoted. */
    {
        JState* t = new_async_state();
        JValue c1 = make_sleep(t, 5);
        JValue c2 = make_sleep(t, 5);
        JValue c3 = make_sleep(t, 10);
        CHECK(task_raw(c1)->timer_seq < task_raw(c2)->timer_seq &&
              task_raw(c2)->timer_seq < task_raw(c3)->timer_seq);
        CHECK(t->async.timer_items[0].as.ptr == c1.as.ptr);
        CHECK(t->async.timer_items[1].as.ptr == c2.as.ptr);
        CHECK(t->async.timer_items[2].as.ptr == c3.as.ptr);
        t->async.now_ms = 5;
        j_async_promote_timers(t);
        CHECK(t->tasks.len == 2);
        CHECK(t->tasks.items[0].as.ptr == c1.as.ptr);
        CHECK(t->tasks.items[1].as.ptr == c2.as.ptr);
        CHECK(j_task_state(t, c1) == JT_READY);
        CHECK(j_task_state(t, c2) == JT_READY);
        CHECK(j_task_state(t, c3) == JT_TIMED);
        CHECK(t->async.timer_len == 1);
        CHECK(t->async.timer_items[0].as.ptr == c3.as.ptr);
        j_rt_free(t);
    }

    /* Cancelling the earliest timer stops the clock waiting for it. */
    {
        JState* u = new_async_state();
        JValue x = make_sleep(u, 10);
        JValue y = make_sleep(u, 50);
        JValue out2 = j_value_null();
        CHECK(j_task_cancel(u, x) == JR_OK);
        CHECK(j_task_state(u, x) == JT_CANCELLED);
        CHECK(u->async.timer_len == 1);
        CHECK(j_task_await(u, y, &out2) == JR_OK);
        CHECK(u->async.now_ms == 50);
        CHECK(j_task_state(u, y) == JT_COMPLETED);
        j_rt_free(u);
    }
    printf("r08_timer_order: OK\n");
}

static void test_r09_promote_appends_tail(void) {
    JState* s = new_async_state();
    JValue t0;
    JValue imm;
    JValue drove;
    CHECK(j_async_task_new_immediate(s, &imm) == JR_OK);
    CHECK(j_task_start(s, imm) == JR_OK);
    t0 = make_sleep(s, 0);
    CHECK(task_raw(t0)->timer_deadline == 0);
    CHECK(j_task_state(s, t0) == JT_TIMED);
    CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == imm.as.ptr);
    /* T1: due timers are appended to the FIFO tail, never in front. */
    j_async_promote_timers(s);
    CHECK(s->tasks.len == 2);
    CHECK(s->tasks.items[0].as.ptr == imm.as.ptr);
    CHECK(s->tasks.items[1].as.ptr == t0.as.ptr);
    CHECK(j_task_state(s, t0) == JT_READY);
    CHECK(s->async.timer_len == 0);
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == imm.as.ptr);
    CHECK(j_task_state(s, imm) == JT_COMPLETED);
    drove = j_task_drive(s);
    CHECK(drove.as.ptr == t0.as.ptr);
    CHECK(j_task_state(s, t0) == JT_COMPLETED);
    CHECK(s->async.now_ms == 0);
    j_rt_free(s);
    printf("r09_promote_appends_tail: OK\n");
}

/* ======================================================================== */
/* R-ASY-10/11/12: j_async_run_main adopt, drain, main failure               */
/* ======================================================================== */

static void test_r10_run_main_adopt(void) {
    /* (a) coroutine main wrapper adopts its body task and returns its result. */
    {
        JState* s = new_async_state();
        JValue body;
        JValue mainfn;
        JValue out = j_value_null();
        JResult r;
        log_reset();
        body = make_log_ret_fn(s, "body", "b", j_value_int(42));
        mainfn = make_adopt_main_fn(s, "main-wrapper", body);
        r = j_async_run_main(s, mainfn, NULL, 0, &out);
        CHECK(r == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 42);
        CHECK(strcmp(g_log, "b") == 0); /* body ran only inside the loop */
        CHECK(!s->async.loop_active);
        CHECK(s->tasks.len == 0 && s->async.timer_len == 0);
        j_rt_free(s);
    }
    /* (b) non-Task result is not waited for; out is the value itself. */
    {
        JState* s = new_async_state();
        JValue mainfn = make_const_ret_fn(s, "main-int", j_value_int(7));
        JValue out = j_value_null();
        JResult r = j_async_run_main(s, mainfn, NULL, 0, &out);
        CHECK(r == JR_OK && out.tag == JV_INT && out.as.i == 7);
        CHECK(!s->async.loop_active && s->tasks.len == 0 &&
              s->async.timer_len == 0);
        j_rt_free(s);
    }
    /* (c) a main returning a Task is adopted once; adopting TIMED is legal. */
    {
        JState* s = new_async_state();
        JValue tm = make_sleep(s, 0);
        JValue mainfn = make_const_ret_fn(s, "main-ret-timer", tm);
        JValue out = j_value_int(-1);
        JResult r = j_async_run_main(s, mainfn, NULL, 0, &out);
        CHECK(r == JR_OK && out.tag == JV_NULL);
        CHECK(j_task_state(s, tm) == JT_COMPLETED);
        CHECK(s->async.timer_len == 0 && s->async.now_ms == 0);
        j_rt_free(s);
    }
    /* (d) no recursive adopt: adopted task returns another Task -> *out is it
     * (still PENDING, not started). */
    {
        JState* s = new_async_state();
        JValue inner;
        JValue body;
        JValue mainfn;
        JValue out = j_value_null();
        JResult r;
        CHECK(j_async_task_new_immediate(s, &inner) == JR_OK);
        body = make_const_ret_fn(s, "body-ret-task", inner);
        mainfn = make_adopt_main_fn(s, "main-wrapper", body);
        r = j_async_run_main(s, mainfn, NULL, 0, &out);
        CHECK(r == JR_OK);
        CHECK(out.tag == JV_TASK && out.as.ptr == inner.as.ptr);
        CHECK(j_task_state(s, inner) == JT_PENDING);
        CHECK(s->tasks.len == 0 && s->async.timer_len == 0);
        j_rt_free(s);
    }
    /* (e) adopted task failure decides the program outcome. */
    {
        JState* s = new_async_state();
        JValue cls = mkclass(s, "AdoptErr", j_value_null());
        JValue e = mkthrow(s, cls, "adopt-boom", j_value_null());
        JValue body = make_throw_fn(s, "throw-body", e);
        JValue mainfn = make_adopt_main_fn(s, "main-wrapper", body);
        JValue out = j_value_int(-1);
        JResult r = j_async_run_main(s, mainfn, NULL, 0, &out);
        CHECK(r == JR_ERR_UNCAUGHT);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == e.as.ptr);
        CHECK(!s->async.loop_active);
        j_rt_free(s);
    }
    printf("r10_run_main_adopt: OK\n");
}

static void test_r11_drain(void) {
    /* (a) main success drains a spawned background task. */
    {
        JState* s = new_async_state();
        JValue bg;
        JValue mainfn;
        JValue out = j_value_null();
        JResult r;
        log_reset();
        bg = make_log_ret_fn(s, "bg", "g", j_value_null());
        mainfn = make_spawn_main_fn(s, "main", bg, j_value_int(9));
        r = j_async_run_main(s, mainfn, NULL, 0, &out);
        CHECK(r == JR_OK && out.tag == JV_INT && out.as.i == 9);
        CHECK(strcmp(g_log, "mg") == 0);
        CHECK(s->tasks.len == 0 && s->async.timer_len == 0);
        j_rt_free(s);
    }
    /* (b) background failure during drain is silent. */
    {
        JState* s = new_async_state();
        JValue cls = mkclass(s, "BgErr", j_value_null());
        JValue e = mkthrow(s, cls, "bg-boom", j_value_null());
        JValue bg = make_throw_fn(s, "bg-throw", e);
        JValue mainfn = make_spawn_main_fn(s, "main", bg, j_value_int(5));
        JValue out = j_value_null();
        JResult r;
        log_reset();
        r = j_async_run_main(s, mainfn, NULL, 0, &out);
        CHECK(r == JR_OK && out.tag == JV_INT && out.as.i == 5);
        CHECK(strcmp(g_log, "m") == 0);
        CHECK(s->tasks.len == 0);
        j_rt_free(s);
    }
    /* (c) timers left after main completes are drained too. */
    {
        JState* s = new_async_state();
        JValue tm = make_sleep(s, 50);
        JValue mainfn = make_const_ret_fn(s, "main-quick", j_value_int(3));
        JValue out = j_value_null();
        JResult r = j_async_run_main(s, mainfn, NULL, 0, &out);
        CHECK(r == JR_OK && out.as.i == 3);
        CHECK(s->async.now_ms == 50);
        CHECK(j_task_state(s, tm) == JT_COMPLETED);
        CHECK(s->async.timer_len == 0 && s->tasks.len == 0);
        j_rt_free(s);
    }
    /* (d) never-started PENDING tasks do not prevent exit (not driven). */
    {
        JState* s = new_async_state();
        JValue bg;
        JValue mainfn;
        JValue out = j_value_null();
        JResult r;
        log_reset();
        bg = make_log_ret_fn(s, "bg-pending", "p", j_value_null());
        CHECK(j_task_new(s, bg, NULL, 0, &bg) == JR_OK); /* no start */
        mainfn = make_const_ret_fn(s, "main-quick", j_value_int(1));
        r = j_async_run_main(s, mainfn, NULL, 0, &out);
        CHECK(r == JR_OK && out.as.i == 1);
        CHECK(j_task_state(s, bg) == JT_PENDING);
        CHECK(g_log_len == 0);
        CHECK(s->tasks.len == 0);
        j_rt_free(s);
    }
    printf("r11_drain: OK\n");
}

static void test_r12_main_failure_no_drain(void) {
    JState* s = new_async_state();
    JValue cls = mkclass(s, "MainErr", j_value_null());
    JValue e = mkthrow(s, cls, "main-boom", j_value_null());
    JValue bg;
    JValue mainfn;
    JValue out = j_value_int(-1);
    JResult r;
    log_reset();
    bg = make_log_ret_fn(s, "bg-not-run", "g", j_value_null());
    mainfn = make_spawn_throw_main_fn(s, "main", bg, e);
    r = j_async_run_main(s, mainfn, NULL, 0, &out);
    CHECK(r == JR_ERR_UNCAUGHT);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == e.as.ptr);
    CHECK(strcmp(g_log, "m") == 0); /* background never ran */
    CHECK(s->tasks.len != 0);       /* READY bg left queued: no drain */
    CHECK(!s->async.loop_active);
    j_rt_free(s);
    printf("r12_main_failure_no_drain: OK\n");
}

/* ======================================================================== */
/* R-ASY-13: exceptions / finally / return across an awaited timer          */
/* ======================================================================== */

static void test_r13_exceptions_across_await(void) {
    /* (a) except around await catches a throw raised after the timer sleep. */
    {
        JState* s = new_async_state();
        JValue cls = mkclass(s, "AwaitErr", j_value_null());
        JValue e = mkthrow(s, cls, "after-sleep", j_value_null());
        JValue fn = make_wait_then_throw_catch_fn(s, "wait-throw-catch", e);
        JValue out = j_value_null();
        JResult r = j_async_run_main(s, fn, NULL, 0, &out);
        CHECK(r == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == e.as.ptr);
        CHECK(s->tasks.len == 0 && s->async.timer_len == 0);
        j_rt_free(s);
    }
    /* (b) finally body awaits a timer; the pending exception survives. */
    {
        JState* s = new_async_state();
        JValue cls = mkclass(s, "FinallyErr", j_value_null());
        JValue e = mkthrow(s, cls, "finally-boom", j_value_null());
        JValue fn = make_finally_sleep_await_fn(s, "finally-sleep", e);
        JValue out = j_value_null();
        JResult r = j_async_run_main(s, fn, NULL, 0, &out);
        CHECK(r == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == e.as.ptr);
        CHECK(s->tasks.len == 0 && s->async.timer_len == 0);
        j_rt_free(s);
    }
    /* (c) uncaught throw after sleep propagates through the adopt chain. */
    {
        JState* s = new_async_state();
        JValue cls = mkclass(s, "AdoptThrow", j_value_null());
        JValue e = mkthrow(s, cls, "through-adopt", j_value_null());
        JValue body = make_wait_then_uncaught_throw_fn(s, "uncaught", e);
        JValue mainfn = make_adopt_main_fn(s, "main", body);
        JValue out = j_value_null();
        JResult r = j_async_run_main(s, mainfn, NULL, 0, &out);
        CHECK(r == JR_ERR_UNCAUGHT);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == e.as.ptr);
        CHECK(!s->async.loop_active);
        j_rt_free(s);
    }
    /* (d) return pending across an await inside the FINALLY handler. */
    {
        JState* s = new_async_state();
        JValue fn = make_return_pending_await_fn(s, "ret-finally-await");
        JValue out = j_value_null();
        JResult r = j_async_run_main(s, fn, NULL, 0, &out);
        CHECK(r == JR_OK);
        CHECK(out.tag == JV_FLOAT && out.as.f == 12.5);
        j_rt_free(s);
    }
    /* (e) UNCAUGHT target throwable is catchable at the awaiting task. */
    {
        JState* s = new_async_state();
        JValue cls = mkclass(s, "TargetErr", j_value_null());
        JValue e = mkthrow(s, cls, "target-boom", j_value_null());
        JValue tfn = make_throw_fn(s, "target-throw", e);
        JValue t;
        JValue catchfn = make_await_arg_catch_fn(s, "await-catch");
        JValue w;
        JValue rv = j_value_null();
        CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_FAILED);
        CHECK(task_raw(t)->error == JR_ERR_UNCAUGHT);
        CHECK(j_task_new(s, catchfn, &t, 1, &w) == JR_OK);
        CHECK(j_task_start(s, w) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK(j_task_state(s, w) == JT_COMPLETED);
        CHECK(j_task_result(s, w, &rv) == JR_OK);
        CHECK(rv.tag == JV_OBJECT && rv.as.ptr == e.as.ptr);
        j_rt_free(s);
    }
    printf("r13_exceptions_across_await: OK\n");
}

/* ======================================================================== */
/* R-ASY-14: internal errors are not catchable                               */
/* ======================================================================== */

static JValue make_nops_ret_fn(JState* s, const char* name, size_t nops) {
    uint32_t code[64];
    size_t c = 0;
    CHECK(nops + 2 <= 64);
    for (size_t i = 0; i < nops; ++i) code[c++] = U(JO_NOP, 0);
    code[c++] = U(JO_LOAD_NULL, 0);
    code[c++] = U(JO_RET, 0);
    return mkfn(s, name, 0, 0, NULL, 0, code, c);
}

static void test_r14_internal_errors(void) {
    JState* s = new_async_state();
    JValue catchfn = make_await_arg_catch_fn(s, "await-catch");
    JValue tfn = make_nops_ret_fn(s, "step-limit-target", 20);
    JValue t;
    JValue w;
    JValue h;
    JValue rv = j_value_int(-1);
    JTask* wt;

    /* FAILED(STEP_LIMIT) target, then reset the per-slice budget so the
     * awaiter itself runs long enough to reach the await unit. */
    j_vm_set_limits(s, 3, 0, 0);
    CHECK(j_task_new(s, tfn, NULL, 0, &t) == JR_OK);
    CHECK(j_task_start(s, t) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == t.as.ptr);
    CHECK(j_task_state(s, t) == JT_FAILED);
    CHECK(task_raw(t)->error == JR_ERR_STEP_LIMIT);
    CHECK(task_raw(t)->exception.tag == JV_NULL);
    j_vm_set_limits(s, 0, 0, 0);

    /* A catch-all around the await must NOT catch an internal error:
     * the waiter fails with the same code and exception == JV_NULL. */
    CHECK(j_task_new(s, catchfn, &t, 1, &w) == JR_OK);
    CHECK(j_task_start(s, w) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_FAILED);
    wt = task_raw(w);
    CHECK(wt->error == JR_ERR_STEP_LIMIT);
    CHECK(wt->exception.tag == JV_NULL);
    CHECK(wt->snap == NULL);
    CHECK(j_task_result(s, w, &rv) == JR_ERR_BAD_STATE);
    CHECK(rv.tag == JV_INT && rv.as.i == -1);

    /* CANCELLED is delivered through the internal-error channel too. */
    CHECK(j_async_task_new_immediate(s, &h) == JR_OK);
    CHECK(j_task_cancel(s, h) == JR_OK);
    CHECK(j_task_new(s, catchfn, &h, 1, &w) == JR_OK);
    CHECK(j_task_start(s, w) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_FAILED);
    CHECK(task_raw(w)->error == JR_ERR_CANCELLED);
    CHECK(task_raw(w)->exception.tag == JV_NULL);
    j_rt_free(s);
    printf("r14_internal_errors: OK\n");
}

/* ======================================================================== */
/* R-ASY-15: await cycles through the event loop                             */
/* ======================================================================== */

static void test_r15_await_cycles(void) {
    /* Self-await inside j_async_run_main: the entry task fails DEADLOCK, and
     * the last_error still locates the await unit in the real function. */
    {
        JState* s = new_async_state();
        JValue fn = make_self_await_fn(s, "self-await");
        JValue out = j_value_int(-1);
        JResult r = j_async_run_main(s, fn, NULL, 0, &out);
        JVmErrorInfo ei;
        CHECK(r == JR_ERR_DEADLOCK);
        CHECK(out.tag == JV_INT && out.as.i == -1); /* not written */
        j_vm_last_error(s, &ei);
        CHECK(ei.code == JR_ERR_DEADLOCK);
        CHECK(ei.fn.tag == JV_BYTECODE_FN && ei.fn.as.ptr == fn.as.ptr);
        CHECK(ei.ip == 2 && ei.line == 0); /* the JO_AWAIT unit */
        CHECK(!s->async.loop_active);
        CHECK(s->tasks.len == 0 && s->async.timer_len == 0);
        j_rt_free(s);
    }
    /* Two-task cycle A -> B -> A: the later edge fails at its await and the
     * waiters receive JTRK_ERROR(DEADLOCK) in order. */
    {
        JState* s = new_async_state();
        JValue afn = make_await_handle_fn(s, "cycle-a", 0.0);
        JValue bfn = make_await_handle_fn(s, "cycle-b", 1.0);
        JValue ta;
        JValue tb;
        JValue out = j_value_int(-1);
        JResult r;
        CHECK(j_task_new(s, afn, NULL, 0, &ta) == JR_OK);
        CHECK(j_task_new(s, bfn, NULL, 0, &tb) == JR_OK);
        g_handles[0] = tb;
        g_handles[1] = ta;
        CHECK(j_task_start(s, ta) == JR_OK);
        r = j_task_await(s, ta, &out);
        CHECK(r == JR_ERR_DEADLOCK);
        CHECK(j_task_state(s, ta) == JT_FAILED);
        CHECK(j_task_state(s, tb) == JT_FAILED);
        CHECK(task_raw(ta)->error == JR_ERR_DEADLOCK);
        CHECK(task_raw(tb)->error == JR_ERR_DEADLOCK);
        CHECK(task_raw(ta)->snap == NULL && task_raw(tb)->snap == NULL);
        CHECK(task_raw(ta)->wait_target.tag == JV_NULL);
        CHECK(task_raw(tb)->wait_target.tag == JV_NULL);
        CHECK(task_raw(ta)->waiter_len == 0 && task_raw(tb)->waiter_len == 0);
        CHECK(task_raw(ta)->exception.tag == JV_NULL);
        CHECK(task_raw(tb)->exception.tag == JV_NULL);
        CHECK(s->tasks.len == 0);
        j_rt_free(s);
    }
    printf("r15_await_cycles: OK\n");
}

/* ======================================================================== */
/* R-ASY-16: silent deadlock at the WATCH silent point                      */
/* ======================================================================== */

static void test_r16_silent_deadlock(void) {
    JState* s = new_async_state();
    JValue h;
    JValue w;
    JValue afn = make_await_arg_fn(s, "stuck-awaiter");
    JValue mainfn;
    JValue out = j_value_int(424242);
    JVmErrorInfo ei;
    JResult r;
    CHECK(j_async_task_new_immediate(s, &h) == JR_OK);
    CHECK(j_task_new(s, afn, &h, 1, &w) == JR_OK);
    CHECK(j_task_start(s, w) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == w.as.ptr);
    CHECK(j_task_state(s, w) == JT_WAITING);
    CHECK(j_task_state(s, h) == JT_READY);
    /* Drop the READY helper from the FIFO without touching w, making a
     * white-box state the pure language cannot reach: no runnable work. */
    force_empty_ready_fifo(s);
    g_handles[0] = w;
    mainfn = make_return_handle_fn(s, "main-ret-waiting", 0.0);
    r = j_async_run_main(s, mainfn, NULL, 0, &out);
    CHECK(r == JR_ERR_DEADLOCK);
    CHECK(out.tag == JV_INT && out.as.i == 424242); /* not written */
    j_vm_last_error(s, &ei);
    CHECK(ei.code == JR_ERR_DEADLOCK);
    CHECK(ei.fn.tag == JV_NULL && ei.ip == 0 && ei.line == 0);
    CHECK(!s->async.loop_active);
    CHECK(j_task_state(s, w) == JT_WAITING);
    CHECK(s->tasks.len == 0 && s->async.timer_len == 0);
    j_rt_free(s);
    printf("r16_silent_deadlock: OK\n");
}

/* ======================================================================== */
/* R-ASY-17 / R-ASY-18: j_task_await timer awareness; drive does not advance */
/* ======================================================================== */

static void test_r17_task_await_timers(void) {
    /* Host await of a TIMER task: jump the virtual clock, complete, null. */
    {
        JState* s = new_async_state();
        JValue tm = make_sleep(s, 10);
        JValue out = j_value_int(-1);
        JResult r = j_task_await(s, tm, &out);
        CHECK(r == JR_OK);
        CHECK(out.tag == JV_NULL);
        CHECK(j_task_state(s, tm) == JT_COMPLETED);
        CHECK(s->async.now_ms == 10);
        CHECK(s->async.timer_len == 0);
        j_rt_free(s);
    }
    /* A task WAITING on a sleep timer completes under j_task_await. */
    {
        JState* s = new_async_state();
        JValue fn = make_wait_sleep_ret_fn(s, "sleep-waiter", 10,
                                           j_value_int(5));
        JValue t;
        JValue out = j_value_null();
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_task_state(s, t) == JT_WAITING);
        CHECK(s->async.now_ms == 0);
        CHECK(s->async.timer_len == 1);
        CHECK(j_task_await(s, t, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 5);
        CHECK(j_task_state(s, t) == JT_COMPLETED);
        CHECK(s->async.now_ms == 10);
        j_rt_free(s);
    }
    /* Without timers the RN-F DEADLOCK still does not touch last_error. */
    {
        JState* s = new_async_state();
        JValue h;
        JValue w;
        JValue out = j_value_null();
        JValue afn = make_await_arg_fn(s, "no-timer-waiter");
        JVmErrorInfo before;
        JVmErrorInfo after;
        JResult r;
        CHECK(j_async_task_new_immediate(s, &h) == JR_OK);
        CHECK(j_task_new(s, afn, &h, 1, &w) == JR_OK);
        CHECK(j_task_start(s, w) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK(j_task_state(s, w) == JT_WAITING);
        force_empty_ready_fifo(s);
        j_vm_last_error(s, &before);
        r = j_task_await(s, w, &out);
        CHECK(r == JR_ERR_DEADLOCK);
        j_vm_last_error(s, &after);
        CHECK(after.code == before.code && after.ip == before.ip &&
              after.line == before.line && after.fn.tag == before.fn.tag &&
              after.fn.as.ptr == before.fn.as.ptr);
        CHECK(j_task_state(s, w) == JT_WAITING);
        j_rt_free(s);
    }
    printf("r17_task_await_timers: OK\n");
}

static void test_r18_drive_does_not_advance_timers(void) {
    JState* s = new_async_state();
    JValue tm = make_sleep(s, 5);
    JValue drove;
    JValue out = j_value_null();
    CHECK(j_task_state(s, tm) == JT_TIMED);
    drove = j_task_drive(s);
    CHECK(drove.tag == JV_NULL);
    CHECK(j_task_state(s, tm) == JT_TIMED);
    CHECK(s->async.now_ms == 0);
    CHECK(s->async.timer_len == 1);
    CHECK(j_task_await(s, tm, &out) == JR_OK);
    CHECK(j_task_state(s, tm) == JT_COMPLETED);
    CHECK(s->async.now_ms == 5);
    CHECK(out.tag == JV_NULL);
    j_rt_free(s);
    printf("r18_drive_does_not_advance_timers: OK\n");
}

/* ======================================================================== */
/* R-ASY-19: cancel a TIMED task                                             */
/* ======================================================================== */

static void test_r19_cancel_timed(void) {
    /* A WAITING awaiter of the timer gets JTRK_ERROR(CANCELLED). */
    {
        JState* s = new_async_state();
        JValue tm = make_sleep(s, 100);
        JValue afn = make_await_arg_fn(s, "timer-waiter");
        JValue w;
        JValue rv = j_value_int(-1);
        CHECK(j_task_new(s, afn, &tm, 1, &w) == JR_OK);
        CHECK(j_task_start(s, w) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK(j_task_state(s, w) == JT_WAITING);
        CHECK(j_task_state(s, tm) == JT_TIMED);
        CHECK(task_raw(tm)->waiter_len == 1);
        CHECK(j_task_cancel(s, tm) == JR_OK);
        CHECK(j_task_state(s, tm) == JT_CANCELLED);
        CHECK(task_raw(tm)->error == JR_ERR_CANCELLED);
        CHECK(s->async.timer_len == 0);
        CHECK(j_task_state(s, w) == JT_READY);
        CHECK(task_raw(w)->resume_kind == JTRK_ERROR);
        CHECK(task_raw(w)->resume_error == JR_ERR_CANCELLED);
        s->async.now_ms = 100000; /* promote must not resurrect it */
        j_async_promote_timers(s);
        CHECK(s->tasks.len == 1 && s->tasks.items[0].as.ptr == w.as.ptr);
        CHECK(j_task_state(s, tm) == JT_CANCELLED);
        CHECK(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK(j_task_state(s, w) == JT_FAILED);
        CHECK(task_raw(w)->error == JR_ERR_CANCELLED);
        CHECK(task_raw(w)->exception.tag == JV_NULL);
        CHECK(j_task_result(s, w, &rv) == JR_ERR_BAD_STATE);
        CHECK(rv.tag == JV_INT && rv.as.i == -1);
        j_rt_free(s);
    }
    /* A timer already promoted to READY is cancelled through the READY path. */
    {
        JState* s = new_async_state();
        JValue t0 = make_sleep(s, 0);
        j_async_promote_timers(s);
        CHECK(j_task_state(s, t0) == JT_READY);
        CHECK(j_task_cancel(s, t0) == JR_OK);
        CHECK(j_task_state(s, t0) == JT_CANCELLED);
        CHECK(task_raw(t0)->error == JR_ERR_CANCELLED);
        CHECK(s->async.timer_len == 0 && s->tasks.len == 0);
        j_rt_free(s);
    }
    /* Old PENDING / READY / WAITING cancel paths unchanged (quick checks). */
    {
        JState* s = new_async_state();
        JValue p;
        JValue rdy;
        JValue h;
        JValue w;
        JValue afn = make_await_arg_fn(s, "wait-cancel");
        CHECK(j_async_task_new_immediate(s, &p) == JR_OK);
        CHECK(j_task_cancel(s, p) == JR_OK);
        CHECK(j_task_state(s, p) == JT_CANCELLED);
        CHECK(j_task_cancel(s, p) == JR_ERR_BAD_STATE);
        CHECK(j_async_task_new_immediate(s, &rdy) == JR_OK);
        CHECK(j_task_start(s, rdy) == JR_OK);
        CHECK(j_task_cancel(s, rdy) == JR_OK);
        CHECK(j_task_state(s, rdy) == JT_CANCELLED);
        CHECK(s->tasks.len == 0);
        CHECK(j_async_task_new_immediate(s, &h) == JR_OK);
        CHECK(j_task_new(s, afn, &h, 1, &w) == JR_OK);
        CHECK(j_task_start(s, w) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == w.as.ptr);
        CHECK(j_task_state(s, w) == JT_WAITING);
        CHECK(j_task_cancel(s, w) == JR_OK);
        CHECK(j_task_state(s, w) == JT_CANCELLED);
        CHECK(task_raw(h)->waiter_len == 0);
        j_rt_free(s);
    }
    printf("r19_cancel_timed: OK\n");
}

/* ======================================================================== */
/* R-ASY-20: whole-program step budget (only inside j_async_run_main)       */
/* ======================================================================== */

static void test_r20_global_budget(void) {
    /* Infinite `await yield_now()` loop stops with STEP_LIMIT. */
    {
        JState* s = new_async_state();
        JValue fn = make_async_loop_fn(s, "yield-forever", false);
        JValue out = j_value_int(-1);
        JVmErrorInfo ei;
        JResult r;
        j_vm_set_limits(s, 200, 0, 0);
        r = j_async_run_main(s, fn, NULL, 0, &out);
        CHECK(r == JR_ERR_STEP_LIMIT);
        CHECK(out.tag == JV_INT && out.as.i == -1);
        j_vm_last_error(s, &ei);
        CHECK(ei.code == JR_ERR_STEP_LIMIT);
        CHECK(ei.fn.tag == JV_BYTECODE_FN && ei.fn.as.ptr == fn.as.ptr);
        CHECK(ei.line == 0);
        CHECK(!s->async.loop_active);
        CHECK(s->tasks.len == 0 && s->async.timer_len == 0);
        CHECK(s->async.steps_left == 0);
        j_rt_free(s);
    }
    /* Infinite `await sleep(0)` loop also stops: the budget is global, not
     * per slice, so a new slice cannot reset it. */
    {
        JState* s = new_async_state();
        JValue fn = make_async_loop_fn(s, "sleep-forever", true);
        JValue out = j_value_int(-1);
        JVmErrorInfo ei;
        JResult r;
        j_vm_set_limits(s, 100, 0, 0);
        r = j_async_run_main(s, fn, NULL, 0, &out);
        CHECK(r == JR_ERR_STEP_LIMIT);
        j_vm_last_error(s, &ei);
        CHECK(ei.code == JR_ERR_STEP_LIMIT);
        CHECK(!s->async.loop_active);
        CHECK(s->async.steps_left == 0);
        j_rt_free(s);
    }
    /* max_steps == UINT64_MAX means unlimited: a finite yield program is OK. */
    {
        JState* s = new_async_state();
        JValue fn = make_yield_n_ret_fn(s, "yield-3", 3, j_value_int(42));
        JValue out = j_value_null();
        JResult r;
        j_vm_set_limits(s, UINT64_MAX, 0, 0);
        r = j_async_run_main(s, fn, NULL, 0, &out);
        CHECK(r == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 42);
        CHECK(!s->async.loop_active);
        j_rt_free(s);
    }
    /* Outside the loop the global counter is untouched by direct drives. */
    {
        JState* s = new_async_state();
        JValue h;
        j_vm_set_limits(s, 50, 0, 0);
        CHECK(j_async_task_new_immediate(s, &h) == JR_OK);
        CHECK(j_task_start(s, h) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == h.as.ptr);
        CHECK(s->async.steps_left == 0);
        CHECK(j_task_state(s, h) == JT_COMPLETED);
        j_rt_free(s);
    }
    printf("r20_global_budget: OK\n");
}

/* ======================================================================== */
/* R-ASY-21: reentry guards (abort-class, child processes)                  */
/* ======================================================================== */

static void abort_child_mode(const char* mode) {
    JState* s = new_async_state();
    JValue fn = make_const_ret_fn(s, "noop", j_value_null());
    JValue out = j_value_null();
    if (strcmp(mode, "run-main-loop-active") == 0) {
        s->async.loop_active = true;
        (void)j_async_run_main(s, fn, NULL, 0, &out);
    } else if (strcmp(mode, "run-main-vm-running") == 0) {
        s->vm.running = true;
        (void)j_async_run_main(s, fn, NULL, 0, &out);
    } else {
        j_rt_free(s);
        exit(0);
    }
    j_rt_free(s); /* must not be reached */
    exit(0);
}

static bool self_aborts(const char* argv0, const char* mode) {
#if defined(_WIN32)
    char exe[260];
    const char* use = argv0;
    intptr_t rc;
    if (_fullpath(exe, argv0, sizeof exe) != NULL) use = exe;
    rc = _spawnl(_P_WAIT, use, use, mode, (char*)NULL);
    return rc != 0 && rc != 1;
#else
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        execl(argv0, argv0, mode, (char*)NULL);
        _exit(127);
    }
    {
        int status = 0;
        if (waitpid(pid, &status, 0) < 0) return false;
        return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
    }
#endif
}

static void test_r21_reentry_aborts(const char* argv0) {
    static const char* const modes[] = {"run-main-loop-active",
                                        "run-main-vm-running"};
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
        if (!self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for mode '%s'\n", modes[i]);
            CHECK(false);
        }
    }
    printf("r21_reentry_aborts: OK\n");
}

/* ======================================================================== */
/* R-ASY-22: outcome table and j_task_new precheck failures                 */
/* ======================================================================== */

static void test_r22_out_table_and_precheck(void) {
    JState* s = new_async_state();
    JValue arity2;
    JValue out = j_value_int(987654);
    JValue k[1];
    uint32_t code[2];
    JResult r;
    uint64_t now_before = s->async.now_ms;
    /* A function that needs 2 args: j_async_run_main with 0 args fails the
     * j_task_new precheck and never enters the loop. */
    k[0] = j_value_null();
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_RET, 0);
    arity2 = mkfn(s, "needs-two", 2, 2, k, 1, code, 2);
    r = j_async_run_main(s, arity2, NULL, 0, &out);
    CHECK(r == JR_ERR_ARITY);
    CHECK(out.tag == JV_INT && out.as.i == 987654);
    CHECK(!s->async.loop_active);
    CHECK(s->tasks.len == 0 && s->async.timer_len == 0);
    CHECK(s->async.now_ms == now_before);
    CHECK(s->async.steps_left == 0);
    /* OK writes JV_NULL results too. */
    {
        JValue mainfn = make_const_ret_fn(s, "ret-null", j_value_null());
        JValue out2 = j_value_int(-1);
        r = j_async_run_main(s, mainfn, NULL, 0, &out2);
        CHECK(r == JR_OK && out2.tag == JV_NULL);
        CHECK(!s->async.loop_active && s->tasks.len == 0 &&
              s->async.timer_len == 0);
    }
    j_rt_free(s);
    printf("r22_out_table_and_precheck: OK\n");
}

/* ======================================================================== */
/* G-ASY-02: timer queue roots (unconditional buffer root)                  */
/* ======================================================================== */

static size_t interned_count(JState* s) {
    JGcStats st;
    j_gc_stats(s, &st);
    return st.interned_strings;
}

static void test_g02_timer_queue_roots(void) {
    JState* s = new_async_state();
    JValue t;
    JValue out = j_value_null();
    size_t count_alive;
    size_t count_done;
    size_t base;
    (void)bconst(s, "async.sleep"); /* warm up the lazily bound host handle */
    j_gc_collect(s);
    base = j_gc_object_count(s);
    t = make_sleep(s, 5);
    /* Under stress, the only reference to the TIMED task is timer_items. */
    j_gc_set_stress(s, true);
    for (int i = 0; i < 40; ++i) {
        JValue junk;
        CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
        (void)junk;
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);
    CHECK(j_task_state(s, t) == JT_TIMED);
    CHECK(s->async.timer_len == 1 && s->async.timer_items[0].as.ptr == t.as.ptr);
    count_alive = j_gc_object_count(s);
    CHECK(count_alive > base);
    CHECK(j_task_await(s, t, &out) == JR_OK && out.tag == JV_NULL);
    CHECK(j_task_state(s, t) == JT_COMPLETED);
    j_gc_collect(s);
    count_done = j_gc_object_count(s);
    CHECK(count_done < count_alive); /* completed timer is reclaimable */
    CHECK(count_done == base);
    /* Cancelled TIMED task, once dropped, is reclaimable as well. */
    {
        JValue u = make_sleep(s, 5);
        CHECK(j_task_cancel(s, u) == JR_OK);
        CHECK(j_task_state(s, u) == JT_CANCELLED);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == count_done);
    }
    j_rt_free(s);
    printf("g02_timer_queue_roots: OK\n");
}

/* ======================================================================== */
/* G-ASY-03: the captured main result stays rooted through DRAIN            */
/* ======================================================================== */

static void test_g03_main_result_root(void) {
    JState* s = new_async_state();
    JValue bgfn;
    JValue mainfn;
    JValue out = j_value_null();
    JResult r;
    log_reset();
    g_make_text = "kept-result";
    bgfn = make_alloc_yield_fn(s, "bg-churn", 30);
    mainfn = make_main_result_root_fn(s, "main-result-root", bgfn);
    j_gc_set_stress(s, true);
    r = j_async_run_main(s, mainfn, NULL, 0, &out);
    CHECK(r == JR_OK);
    j_gc_set_stress(s, false);
    CHECK(out.tag == JV_STRING);
    CHECK(strcmp(j_string_data(s, out), "kept-result") == 0);
    CHECK(g_log_len == 2 && g_log[0] == 'm' && g_log[1] == 'g');
    CHECK(s->tasks.len == 0 && s->async.timer_len == 0);
    CHECK(!s->async.loop_active);
    j_gc_collect(s);
    {
        size_t c1 = j_gc_object_count(s);
        j_gc_collect(s);
        CHECK(c1 == j_gc_object_count(s));
    }
    j_rt_free(s);
    printf("g03_main_result_root: OK\n");
}

/* ======================================================================== */
/* G-ASY-04: waiting graph + timer snapshot roots under stress              */
/* ======================================================================== */

static void test_g04_wait_graph_and_timer_roots(void) {
    JState* s = new_async_state();
    JValue bfn = make_await_handle_fn(s, "graph-b", 1.0); /* b waits on timer */
    JValue afn = make_await_handle_fn(s, "graph-a", 0.0); /* a waits on b */
    JValue tm;
    JValue tb;
    JValue ta;
    JValue out = j_value_null();
    JTask* araw;
    JTask* braw;
    CHECK(j_async_task_new_timer(s, 7, &tm) == JR_OK);
    g_handles[1] = tm;
    CHECK(j_task_new(s, bfn, NULL, 0, &tb) == JR_OK);
    g_handles[0] = tb;
    CHECK(j_task_new(s, afn, NULL, 0, &ta) == JR_OK);
    CHECK(j_task_start(s, ta) == JR_OK);
    CHECK(j_task_drive(s).as.ptr == ta.as.ptr); /* a -> WAITING on b */
    CHECK(j_task_state(s, ta) == JT_WAITING);
    CHECK(j_task_state(s, tb) == JT_READY);
    CHECK(j_task_drive(s).as.ptr == tb.as.ptr); /* b -> WAITING on timer */
    CHECK(j_task_state(s, tb) == JT_WAITING);
    araw = task_raw(ta);
    braw = task_raw(tb);
    CHECK(araw->snap != NULL && braw->snap != NULL);
    CHECK(araw->wait_target.tag == JV_TASK &&
          araw->wait_target.as.ptr == tb.as.ptr);
    CHECK(braw->wait_target.tag == JV_TASK &&
          braw->wait_target.as.ptr == tm.as.ptr);
    CHECK(s->tasks.len == 0 && s->async.timer_len == 1);
    /* Stress collections with only the timer root -> b -> a -> snapshots. */
    j_gc_set_stress(s, true);
    for (int i = 0; i < 100; ++i) {
        JValue junk;
        CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
        (void)junk;
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);
    CHECK(araw->state == JT_WAITING && braw->state == JT_WAITING);
    CHECK(araw->snap != NULL && braw->snap != NULL);
    CHECK(j_task_state(s, tm) == JT_TIMED);
    CHECK(j_task_await(s, ta, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(j_task_state(s, ta) == JT_COMPLETED);
    CHECK(j_task_state(s, tb) == JT_COMPLETED);
    CHECK(s->async.now_ms == 7 && s->async.timer_len == 0);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == interned_count(s));
    j_rt_free(s);
    printf("g04_wait_graph_and_timer_roots: OK\n");
}

/* ======================================================================== */
/* G-ASY-05: churn (create / await / sleep(0) / yield_now / cancel)          */
/* ======================================================================== */

static void test_g05_churn(void) {
    JState* s = new_async_state();
    JValue retfn;
    JValue yieldfn;
    JValue sleepfn;
    size_t base;
    size_t mark;
    /* Warm up every lazy registry binding / interned name, then measure. */
    retfn = make_const_ret_fn(s, "churn-task", j_value_int(1));
    mark = j_root_mark(s);
    j_root_push(s, &retfn); /* the C local is otherwise not a GC root */
    (void)bconst(s, "async.sleep");
    (void)bconst(s, "async.yield_now");
    (void)bconst(s, "async.try_start");
    (void)bconst(s, "async.new_task");
    {
        JValue tm = make_sleep(s, 0);
        JValue y = make_yield_now(s);
        JValue t;
        JValue x;
        JValue o = j_value_null();
        CHECK(j_task_await(s, tm, &o) == JR_OK);
        CHECK(j_task_start(s, y) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == y.as.ptr);
        CHECK(j_task_new(s, retfn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_async_task_new_immediate(s, &x) == JR_OK);
        CHECK(j_task_cancel(s, x) == JR_OK);
    }
    j_gc_collect(s);
    base = j_gc_object_count(s);
    sleepfn = bconst(s, "async.sleep");
    yieldfn = bconst(s, "async.yield_now");
    (void)sleepfn;
    (void)yieldfn;
    for (int i = 0; i < 5000; ++i) {
        JValue arg = j_value_int(i % 3);
        JValue tm = j_value_null();
        JValue y = j_value_null();
        JValue t;
        JValue x;
        JValue o = j_value_null();
        CHECK(j_function_call(s, sleepfn, &arg, 1, &tm) == JR_OK);
        CHECK(tm.tag == JV_TASK);
        CHECK(j_task_await(s, tm, &o) == JR_OK && o.tag == JV_NULL);
        CHECK(j_function_call(s, yieldfn, NULL, 0, &y) == JR_OK);
        CHECK(y.tag == JV_TASK);
        CHECK(j_task_start(s, y) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == y.as.ptr);
        CHECK(j_task_new(s, retfn, NULL, 0, &t) == JR_OK);
        CHECK(j_task_start(s, t) == JR_OK);
        CHECK(j_task_drive(s).as.ptr == t.as.ptr);
        CHECK(j_async_task_new_immediate(s, &x) == JR_OK);
        CHECK(j_task_cancel(s, x) == JR_OK);
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == base);
    {
        size_t c1 = j_gc_object_count(s);
        j_gc_collect(s);
        CHECK(c1 == j_gc_object_count(s));
    }
    CHECK(s->async.timer_len == 0 && s->tasks.len == 0);
    CHECK(!s->async.loop_active);
    j_root_restore(s, mark);
    j_rt_free(s);
    printf("g05_churn: OK (5000 rounds)\n");
}

/* ======================================================================== */
/* G-ASY-06: GC node reuse never leaks a stale kind/deadline/seq            */
/* ======================================================================== */

static void test_g06_reuse_initialization(void) {
    JState* s = new_async_state();
    JValue fn = make_const_ret_fn(s, "reuse-fn", j_value_null());
    size_t mark = j_root_mark(s);
    uint64_t last_seq = 0;
    j_root_push(s, &fn);
    for (int round = 0; round < 200; ++round) {
        JValue tm;
        JValue t;
        JValue y;
        CHECK(j_async_task_new_timer(s, 5, &tm) == JR_OK);
        CHECK(task_raw(tm)->kind == JTASK_TIMER);
        CHECK(task_raw(tm)->state == JT_TIMED);
        CHECK(task_raw(tm)->timer_deadline == 5);
        CHECK(task_raw(tm)->timer_seq > last_seq);
        last_seq = task_raw(tm)->timer_seq;
        CHECK(j_task_cancel(s, tm) == JR_OK);
        j_gc_collect(s); /* frees the timer task node */
        CHECK(j_task_new(s, fn, NULL, 0, &t) == JR_OK);
        CHECK(task_raw(t)->kind == JTASK_BYTECODE);
        CHECK(task_raw(t)->timer_deadline == 0);
        CHECK(task_raw(t)->timer_seq == 0);
        /* Make this node dirty for the next round, then free it. */
        task_raw(t)->timer_deadline = 0xDEADBEEFull;
        task_raw(t)->timer_seq = 0xBEEFCAFEull;
        j_gc_collect(s);
        CHECK(j_async_task_new_immediate(s, &y) == JR_OK);
        CHECK(task_raw(y)->kind == JTASK_IMMEDIATE);
        CHECK(task_raw(y)->state == JT_PENDING);
        CHECK(task_raw(y)->timer_deadline == 0 && task_raw(y)->timer_seq == 0);
        j_gc_collect(s);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
    printf("g06_reuse_initialization: OK\n");
}

/* ======================================================================== */
/* G-ASY-07: reclaimable PENDING helpers + timer array growth root follows  */
/* ======================================================================== */

static void test_g07_pending_reclaim_and_timer_growth(void) {
    /* An unstarted PENDING immediate task, dropped, is reclaimable. */
    {
        JState* s = new_async_state();
        JValue y;
        size_t base;
        (void)bconst(s, "async.yield_now");
        j_gc_collect(s);
        base = j_gc_object_count(s);
        CHECK(j_function_call(s, bconst(s, "async.yield_now"), NULL, 0, &y) ==
              JR_OK);
        CHECK(y.tag == JV_TASK && task_raw(y)->state == JT_PENDING);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base);
        j_rt_free(s);
    }
    /* More than four timers: arrays grow 4 -> 8 and the buffer root follows. */
    {
        JState* s = new_async_state();
        static const uint64_t deadlines[6] = {7, 3, 9, 1, 5, 8};
        JValue handles[6];
        size_t base;
        (void)bconst(s, "async.sleep"); /* lazy registry binding before base */
        j_gc_collect(s);
        base = j_gc_object_count(s);
        j_gc_set_stress(s, true);
        for (size_t i = 0; i < 6; ++i) {
            handles[i] = make_sleep(s, (int64_t)deadlines[i]);
        }
        j_gc_set_stress(s, false);
        CHECK(s->async.timer_len == 6);
        CHECK(s->async.timer_cap >= 8);
        CHECK(s->async.timer_root != 0);
        CHECK(s->buffers[s->async.timer_root - 1].count == 6);
        CHECK(s->buffers[s->async.timer_root - 1].base ==
              &s->async.timer_items);
        CHECK(s->async.timer_deadlines[0] == 1);
        CHECK(s->async.timer_deadlines[1] == 3);
        CHECK(s->async.timer_deadlines[2] == 5);
        CHECK(s->async.timer_deadlines[3] == 7);
        CHECK(s->async.timer_deadlines[4] == 8);
        CHECK(s->async.timer_deadlines[5] == 9);
        for (size_t i = 0; i < 6; ++i) {
            CHECK(j_task_state(s, handles[i]) == JT_TIMED);
        }
        /* Awaiting the earliest deadline completes the due timers in
         * (deadline, seq) order and advances the clock monotonically. */
        {
            static const uint64_t order[6] = {1, 3, 5, 7, 8, 9};
            for (size_t oi = 0; oi < 6; ++oi) {
                JValue target = s->async.timer_items[0];
                JValue out = j_value_null();
                CHECK(j_task_await(s, target, &out) == JR_OK &&
                      out.tag == JV_NULL);
                CHECK(s->async.now_ms == order[oi]);
            }
        }
        CHECK(s->async.timer_len == 0);
        CHECK(s->async.now_ms == 9);
        for (size_t i = 0; i < 6; ++i) {
            CHECK(j_task_state(s, handles[i]) == JT_COMPLETED);
        }
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base);
        j_rt_free(s);
    }
    printf("g07_pending_reclaim_and_timer_growth: OK\n");
}

/* ======================================================================== */
/* G-ASY-08: j_rt_free with timers still armed                               */
/* ======================================================================== */

static void test_g08_free_with_timers(void) {
    JState* s = new_async_state();
    JValue tm;
    (void)make_sleep(s, 10);
    (void)make_sleep(s, 20);
    (void)make_sleep(s, 30);
    CHECK(s->async.timer_len == 3);
    /* Teardown while TIMED tasks remain must free the three parallel arrays
     * and the rooted handles without a double free or dangling root use. */
    j_rt_free(s);
    {
        JState* t = new_async_state();
        tm = make_sleep(t, 1);
        CHECK(j_task_cancel(t, tm) == JR_OK);
        (void)make_sleep(t, 2);
        j_rt_free(t);
    }
    printf("g08_free_with_timers: OK\n");
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc >= 2) {
        const char* mode = argv[1];
        if (strncmp(mode, "--abort=", 8) == 0) mode += 8;
        abort_child_mode(mode);
        return 0;
    }
    test_r01_layout_and_kinds();
    test_r02_start_rules();
    test_r03_helper_zero_step();
    test_r04_await_autostart_idempotent();
    test_r05_yield_order_and_determinism();
    test_r06_try_start_states();
    test_r07_lazy_new_task();
    test_r08_timer_order();
    test_r09_promote_appends_tail();
    test_r10_run_main_adopt();
    test_r11_drain();
    test_r12_main_failure_no_drain();
    test_r13_exceptions_across_await();
    test_r14_internal_errors();
    test_r15_await_cycles();
    test_r16_silent_deadlock();
    test_r17_task_await_timers();
    test_r18_drive_does_not_advance_timers();
    test_r19_cancel_timed();
    test_r20_global_budget();
    test_r21_reentry_aborts(argv[0]);
    test_r22_out_table_and_precheck();
    test_g02_timer_queue_roots();
    test_g03_main_result_root();
    test_g04_wait_graph_and_timer_roots();
    test_g05_churn();
    test_g06_reuse_initialization();
    test_g07_pending_reclaim_and_timer_growth();
    test_g08_free_with_timers();
    printf("all async event loop runtime tests passed\n");
    return 0;
}
