/* Shared helpers for the independent RN-D verification tests.
 *
 * Contract: docs/RUNTIME_NATIVE_EXCEPTIONS_CONTRACT.md (frozen round 1).
 * Everything here is built on the public runtime-native API; the few
 * white-box layout checks in the individual test files follow the frozen
 * layouts of the RN-D contract sections 2.1/3.1/5.1.
 *
 * Style follows vm0_check.h: CHECK/CHECK_C macros, main returns 0 on pass,
 * and abort-class programming errors are exercised in child processes. */
#ifndef RND_CHECK_H
#define RND_CHECK_H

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

/* ---- RN-D frozen public constants (contract 1.1 / 4) ---- */

_Static_assert(JR_ERR_THROWN == 10 && JR_ERR_UNCAUGHT == 11,
               "RN-D JResult codes appended at 10/11");
_Static_assert((int)JO_THROW == 0x15 && (int)JO_END_FINALLY == 0x16,
               "RN-D opcodes appended at 0x15/0x16");
_Static_assert((int)JVX_EXCEPT == 0 && (int)JVX_FINALLY == 1,
               "JVmExKind values frozen");

/* ---- Convenience makers ---- */

static JValue rnd_str(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static JValue rnd_strz(JState* s, const char* text) {
    return rnd_str(s, text, strlen(text));
}

static uint32_t rnd_u(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue rnd_fn(JState* s, const char* name, size_t arity,
                     size_t local_count, const JValue* constants,
                     size_t const_count, const uint32_t* code,
                     size_t code_len) {
    JValue nm = rnd_strz(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static JVmExEntry rnd_ex(uint32_t start, uint32_t end, uint32_t handler,
                         JVmExKind kind, uint32_t cls_const) {
    JVmExEntry e;
    e.start = start;
    e.end = end;
    e.handler = handler;
    e.kind = (uint32_t)kind;
    e.cls_const = cls_const;
    return e;
}

static JValue rnd_class(JState* s, const char* name, JValue base) {
    return j_class_new(s, rnd_strz(s, name), base, NULL, 0);
}

static JValue rnd_native(JState* s, const char* name, size_t arity,
                         JNativeFn fn) {
    JValue f = j_function_new(s, rnd_strz(s, name), arity, false, fn);
    CHECK(f.tag == JV_FUNCTION);
    return f;
}

static JValue rnd_run_ok(JState* s, JValue fn, const JValue* args,
                         size_t argc) {
    JValue out;
    out = j_value_float(-12345.0);
    CHECK(j_vm_run(s, fn, args, argc, &out) == JR_OK);
    return out;
}

/* Spawn this test executable with one argument and report whether the child
 * terminated abnormally (abort). A clean exit (0) or a CHECK failure exit (1)
 * both mean the expected abort did not happen. */
static bool rnd_self_aborts(const char* argv0, const char* mode) {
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

static void rnd_expect_aborts(const char* argv0,
                              const char* const* modes, size_t nmodes,
                              const char* what) {
    for (size_t i = 0; i < nmodes; ++i) {
        if (!rnd_self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for %s mode '%s'\n",
                    what, modes[i]);
            CHECK(false);
        }
    }
}

static int rnd_report(const char* name) {
    printf("%-24s OK (%d checks)\n", name, g_checks);
    return 0;
}

#endif /* RND_CHECK_H */
