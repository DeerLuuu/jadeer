/* Shared helpers for the independent RN-E verification tests.
 *
 * Contract: docs/RUNTIME_NATIVE_TASKS_CONTRACT.md (frozen round 1).
 * Built on the public runtime-native API; the frozen JTask/JTaskQueue
 * layouts and a few VM fields are inspected white-box only in the files
 * that need them (RN-E contract sections 2.1/4.1).
 *
 * Style follows rnd_check.h: CHECK/CHECK_C macros, main returns 0 on pass,
 * abort-class programming errors are exercised in child processes. */
#ifndef RNE_CHECK_H
#define RNE_CHECK_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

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

/* ---- RN-E frozen public constants (contract 1.1 / 2.2 / 3.1) ---- */

_Static_assert(JV_TASK == 12, "JV_TASK stays at the reserved value 12");
_Static_assert(JR_ERR_CANCELLED == 12 && JR_ERR_BAD_STATE == 13,
               "RN-E JResult codes appended at 12/13");
_Static_assert((int)JT_PENDING == 0 && (int)JT_READY == 1 &&
                   (int)JT_RUNNING == 2 && (int)JT_COMPLETED == 3 &&
                   (int)JT_FAILED == 4 && (int)JT_CANCELLED == 5,
               "JTaskState values frozen");

/* ---- Convenience makers ---- */

static JValue rne_str(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static JValue rne_strz(JState* s, const char* text) {
    return rne_str(s, text, strlen(text));
}

static uint32_t rne_u(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue rne_fn(JState* s, const char* name, size_t arity,
                     size_t local_count, const JValue* constants,
                     size_t const_count, const uint32_t* code,
                     size_t code_len) {
    JValue nm = rne_strz(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static JVmExEntry rne_ex(uint32_t start, uint32_t end, uint32_t handler,
                         JVmExKind kind, uint32_t cls_const) {
    JVmExEntry e;
    e.start = start;
    e.end = end;
    e.handler = handler;
    e.kind = (uint32_t)kind;
    e.cls_const = cls_const;
    return e;
}

static JValue rne_class(JState* s, const char* name, JValue base) {
    return j_class_new(s, rne_strz(s, name), base, NULL, 0);
}

static JValue rne_native(JState* s, const char* name, size_t arity,
                         JNativeFn fn) {
    JValue f = j_function_new(s, rne_strz(s, name), arity, false, fn);
    CHECK(f.tag == JV_FUNCTION);
    return f;
}

static JValue rne_task_new(JState* s, JValue fn, const JValue* args,
                           size_t argc) {
    JValue t;
    t = j_value_null();
    CHECK(j_task_new(s, fn, args, argc, &t) == JR_OK);
    CHECK(t.tag == JV_TASK);
    return t;
}

/* Spawn this test executable with one argument and report whether the child
 * terminated abnormally (abort). A clean exit (0) or a CHECK failure exit (1)
 * both mean the expected abort did not happen. */
static bool rne_self_aborts(const char* argv0, const char* mode) {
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

static void rne_expect_aborts(const char* argv0,
                              const char* const* modes, size_t nmodes,
                              const char* what) {
    for (size_t i = 0; i < nmodes; ++i) {
        if (!rne_self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for %s mode '%s'\n",
                    what, modes[i]);
            CHECK(false);
        }
    }
}

static int rne_report(const char* name) {
    printf("%-24s OK (%d checks)\n", name, g_checks);
    return 0;
}

#endif /* RNE_CHECK_H */
