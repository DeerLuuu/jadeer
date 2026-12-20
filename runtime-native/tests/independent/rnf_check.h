/* Shared helpers for the independent RN-F verification tests (suspendable
 * JTasks: JO_AWAIT/JO_YIELD, VM frame snapshot/resume, JT_WAITING, waiter
 * wake-up, finally across suspensions, cancel/deadlock/limits, GC roots).
 *
 * Contract: docs/RUNTIME_NATIVE_SUSPEND_CONTRACT.md (frozen round 1, with
 * Erratum-N1/N2). Style follows rnd_check.h: CHECK/CHECK_C macros, main
 * returns 0 on pass, abort-class programming errors are exercised in child
 * processes by the files that need them.
 *
 * The white-box helpers inspect the frozen internal layouts, so this header
 * includes runtime_internal.h; every independent test target already has
 * ../../src on its include path (contract 14). */
#ifndef RNF_CHECK_H
#define RNF_CHECK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "runtime_internal.h"

#if defined(_WIN32)
#include <process.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define CHECK(cond)                                                    \
    do {                                                               \
        int check_ok_ = !!(cond);                                      \
        if (!check_ok_) {                                              \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

static int g_checks = 0;
#define CHECK_C(cond) do { CHECK(cond); g_checks++; } while (0)

/* ---- RN-F frozen public constants (contract 1.1 / 2 / 3.1) ---- */

_Static_assert(JO_AWAIT == 0x17 && JO_YIELD == 0x18,
               "RN-F appends exactly two opcodes at 0x17/0x18");
_Static_assert(JR_ERR_DEADLOCK == 14, "JR_ERR_DEADLOCK appended at 14");
_Static_assert(JT_PENDING == 0 && JT_READY == 1 && JT_RUNNING == 2 &&
                   JT_COMPLETED == 3 && JT_FAILED == 4 &&
                   JT_CANCELLED == 5 && JT_WAITING == 6,
               "JTaskState values frozen; WAITING appended at 6");
_Static_assert(JTRK_NONE == 0 && JTRK_RESULT == 1 && JTRK_THROW == 2 &&
                   JTRK_ERROR == 3,
               "JTaskResumeKind values frozen");
_Static_assert(JV_TASK == 12 && JV_BIGINT == 13 && JV_BYTECODE_FN == 14,
               "existing JTag values unchanged");
_Static_assert(JR_ERR_CANCELLED == 12 && JR_ERR_BAD_STATE == 13,
               "RN-E JResult codes unchanged");
_Static_assert(OBJ_TASK == 10 && OBJ_CLASS == 11 && OBJ_BYTECODE_FN == 12 &&
                   OBJ_MODULE == 13 && OBJ_THROWABLE == 14,
               "existing object kinds unchanged");

/* ---- Convenience makers ---- */

static JValue rnf_str(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static JValue rnf_strz(JState* s, const char* text) {
    return rnf_str(s, text, strlen(text));
}

static uint32_t rnf_u(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue rnf_fn(JState* s, const char* name, size_t arity,
                     size_t local_count, const JValue* constants,
                     size_t const_count, const uint32_t* code,
                     size_t code_len) {
    JValue nm = rnf_strz(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static JValue rnf_native(JState* s, const char* name, size_t arity,
                         JNativeFn fn) {
    JValue f = j_function_new(s, rnf_strz(s, name), arity, false, fn);
    CHECK(f.tag == JV_FUNCTION);
    return f;
}

static JValue rnf_class(JState* s, const char* name, JValue base) {
    return j_class_new(s, rnf_strz(s, name), base, NULL, 0);
}

static JValue rnf_throw(JState* s, JValue cls, const char* msg, JValue cause) {
    JValue message = j_value_null();
    if (msg != NULL) message = rnf_strz(s, msg);
    return j_throwable_new(s, cls, message, cause);
}

static JVmExEntry rnf_ex(uint32_t start, uint32_t end, uint32_t handler,
                         JVmExKind kind, uint32_t cls_const) {
    JVmExEntry e;
    e.start = start;
    e.end = end;
    e.handler = handler;
    e.kind = (uint32_t)kind;
    e.cls_const = cls_const;
    return e;
}

static int rnf_new_seq = 0;
static JValue rnf_task_new(JState* s, JValue fn, const JValue* args,
                           size_t argc) {
    JValue t;
    t = j_value_null();
    CHECK(j_task_new(s, fn, args, argc, &t) == JR_OK);
    CHECK(t.tag == JV_TASK);
    return t;
}

static void rnf_check_error(JState* s, JResult code, JValue fn, size_t ip,
                            uint32_t line) {
    JVmErrorInfo e;
    j_vm_last_error(s, &e);
    CHECK_C(e.code == code);
    if (fn.tag == JV_NULL) {
        CHECK_C(e.fn.tag == JV_NULL);
    } else {
        CHECK_C(e.fn.tag == fn.tag && e.fn.as.ptr == fn.as.ptr);
    }
    CHECK_C(e.ip == ip);
    CHECK_C(e.line == line);
}

static JTask* rnf_task_raw(JValue t) {
    CHECK(t.tag == JV_TASK && t.as.ptr != NULL);
    CHECK(((const JGcObject*)t.as.ptr)->kind == OBJ_TASK);
    return (JTask*)t.as.ptr;
}

static JValue rnf_sentinel(void) {
    return j_value_float(-12345.75);
}

static void rnf_expect_untouched(JValue out, JValue sentinel) {
    CHECK_C(out.tag == sentinel.tag);
    CHECK_C(out.as.f == sentinel.as.f);
}

/* Number of live buffer-root registry slots. */
static size_t rnf_used_buffers(JState* s) {
    size_t n = 0;
    for (size_t i = 0; i < s->buffer_len; ++i) {
        if (s->buffers[i].used) n++;
    }
    return n;
}

/* White-box escape hatch for the frozen-protocol-unreachable "stuck
 * scheduler" states (host-await DEADLOCK, GC cycle sweep): empty the ready
 * FIFO and drop its buffer-root count so no queued task stays rooted. */
static void rnf_force_empty_ready_fifo(JState* s) {
    s->tasks.len = 0;
    if (s->tasks.root != 0) j_root_buffer_set(s, s->tasks.root, 0);
}

/* ---- Bytecode body builders used by several files ---- */

/* arity 1, locals 1: await args[0] and return its result. */
static JValue rnf_await_ret_fn(JState* s, const char* name) {
    uint32_t code[3] = {rnf_u(JO_LOAD_LOCAL, 0), rnf_u(JO_AWAIT, 0),
                        rnf_u(JO_RET, 0)};
    return rnf_fn(s, name, 1, 1, NULL, 0, code, 3);
}

/* arity 0: yield once, then return `value`. */
static JValue rnf_yield_const_ret_fn(JState* s, const char* name,
                                     JValue value) {
    JValue k[1];
    k[0] = value;
    uint32_t code[3] = {rnf_u(JO_YIELD, 0), rnf_u(JO_LOAD_CONST, 0),
                        rnf_u(JO_RET, 0)};
    return rnf_fn(s, name, 0, 0, k, 1, code, 3);
}

/* arity 0: load a constant and return it. */
static JValue rnf_const_ret_fn(JState* s, const char* name, JValue value) {
    JValue k[1];
    k[0] = value;
    uint32_t code[2] = {rnf_u(JO_LOAD_CONST, 0), rnf_u(JO_RET, 0)};
    return rnf_fn(s, name, 0, 0, k, 1, code, 2);
}

/* arity 0: throw `throwable`, then unreachable ret. */
static JValue rnf_throw_const_fn(JState* s, const char* name,
                                 JValue throwable, bool yield_first) {
    JValue k[1];
    k[0] = throwable;
    uint32_t code[5];
    size_t n = 0;
    if (yield_first) code[n++] = rnf_u(JO_YIELD, 0);
    code[n++] = rnf_u(JO_LOAD_CONST, 0);
    code[n++] = rnf_u(JO_THROW, 0);
    code[n++] = rnf_u(JO_LOAD_NULL, 0);
    code[n++] = rnf_u(JO_RET, 0);
    return rnf_fn(s, name, 0, 0, k, 1, code, n);
}

/* arity 1, locals 1: await the argument inside a wildcard EXCEPT window;
 * the handler returns the delivered throwable. */
static JValue rnf_await_catch_ret_fn(JState* s, const char* name) {
    JValue k[1];
    k[0] = j_value_null(); /* wildcard class */
    uint32_t code[5] = {rnf_u(JO_LOAD_LOCAL, 0), rnf_u(JO_AWAIT, 0),
                        rnf_u(JO_LOAD_NULL, 0), rnf_u(JO_RET, 0),
                        rnf_u(JO_RET, 0)};
    JValue fn = rnf_fn(s, name, 1, 1, k, 1, code, 5);
    JVmExEntry e[1];
    e[0] = rnf_ex(0, 2, 4, JVX_EXCEPT, 0);
    j_vm_function_set_ex_table(s, fn, e, 1);
    return fn;
}

/* ---- Abort-in-child-process harness (existing precedent) ---- */

static bool rnf_self_aborts(const char* argv0, const char* mode) {
#if defined(_WIN32)
    char exe[1024];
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

static void rnf_expect_aborts(const char* argv0,
                              const char* const* modes, size_t nmodes,
                              const char* what) {
    for (size_t i = 0; i < nmodes; ++i) {
        if (!rnf_self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for %s mode '%s'\n",
                    what, modes[i]);
            CHECK(false);
        }
    }
}

static int rnf_report(const char* name) {
    printf("%-24s OK (%d checks)\n", name, g_checks);
    return 0;
}

#endif /* RNF_CHECK_H */
