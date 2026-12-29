/* Shared helpers for the independent RN-I-A verification tests (language
 * level VM opcodes: containers, objects/classes/method dispatch/globals,
 * numeric RN-H pass-throughs, validation/limits/compat and GC integration).
 *
 * Contract: docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md (frozen round 1).
 * Style follows rnd_check.h: CHECK/CHECK_C macros, main returns 0 on pass,
 * abort-class programming errors are exercised in child processes by the
 * per-file mode dispatch (rnia_self_aborts follows rnd_self_aborts).
 *
 * RN-I-A-P-16 / contract 1.3 compile-time layout criteria live here as
 * _Static_asserts (white-box, exactly like the RN-A..RN-H predecessor
 * suites). Shared helpers are `static inline` so each translation unit only
 * keeps the ones it calls (no unused-function diagnostics at /W4). */
#ifndef RNIA_CHECK_H
#define RNIA_CHECK_H

#include <stdbool.h>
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
#include "runtime_internal.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <process.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#endif

/* ---- Frozen public constants (contract 1.1 / 1.4 / 2.3 / 3.5 / 11) ---- */

_Static_assert(JO_YIELD == 0x18 && JO_NEW_ARRAY == 0x19 &&
                   JO_NEW_TUPLE == 0x1E && JO_LEN == 0x2D &&
                   JO_VALUE_EQ == 0x30 && JO_DIV == 0x31 &&
                   JO_NEW_OBJECT == 0x3B && JO_IS_KIND == 0x3E &&
                   JO_LOAD_METHOD == 0x42 && JO_LOAD_SUPER == 0x43 &&
                   JO_GET_GLOBAL == 0x44 && JO_CALL_TUPLE == 0x46,
               "RN-I-A opcodes frozen at 0x19..0x46 (append-only)");
_Static_assert(J_VALUE_EQ_MAX_DEPTH == 256u,
               "VALUE_EQ recursion ceiling is the frozen constant");
_Static_assert(JR_ERR_BAD_TAG == 1 && JR_ERR_RANGE == 4 &&
                   JR_ERR_UNHASHABLE == 5 && JR_ERR_ARITY == 6 &&
                   JR_ERR_VM_STACK_OVERFLOW == 7 && JR_ERR_STEP_LIMIT == 8 &&
                   JR_ERR_BAD_ENCODING == 9 && JR_ERR_BAD_STATE == 13 &&
                   JR_ERR_NOT_FOUND == 15 && JR_ERR_DIV_ZERO == 18 &&
                   JR_ERR_BAD_VALUE == 19,
               "RN-I-A reuses existing JResult codes (zero new values)");
_Static_assert(JV_OBJECT == 9 && JV_FUNCTION == 10 && JV_CALLABLE == 11 &&
                   JV_TASK == 12 && JV_BIGINT == 13 && JV_BYTECODE_FN == 14,
               "no new JTag (bound methods ride JV_OBJECT)");
_Static_assert(OBJ_CLASS == 11 && OBJ_BYTECODE_FN == 12 &&
                   OBJ_MODULE == 13 && OBJ_THROWABLE == 14 &&
                   OBJ_METHOD == 15,
               "OBJ_METHOD appended as internal kind 15");

/* ---- RN-I-A-P-16: frozen x64 layouts (contract 1.3) ---- */

_Static_assert(sizeof(JGcObject) == 24 && sizeof(JValue) == 16,
               "GC header / value layouts unchanged");
_Static_assert(sizeof(JClass) == 176, "JClass size on x64 (VM v3)");
_Static_assert(offsetof(JClass, method_names) == 72 &&
                   offsetof(JClass, method_fns) == 80 &&
                   offsetof(JClass, method_count) == 88 &&
                   offsetof(JClass, static_names) == 96 &&
                   offsetof(JClass, static_values) == 104 &&
                   offsetof(JClass, static_count) == 112 &&
                   offsetof(JClass, trait_names) == 120 &&
                   offsetof(JClass, trait_count) == 128 &&
                   offsetof(JClass, interfaces) == 136 &&
                   offsetof(JClass, interface_count) == 144 &&
                   offsetof(JClass, is_abstract) == 152 &&
                   offsetof(JClass, is_interface) == 153,
               "JClass 12 appended fields follow the frozen legacy tail");
_Static_assert(sizeof(JModule) == 88, "JModule size on x64 (RN-I-A)");
_Static_assert(offsetof(JModule, globals) == 56 &&
                   offsetof(JModule, global_names) == 64 &&
                   offsetof(JModule, global_count) == 72 &&
                   offsetof(JModule, global_cap) == 80,
               "JModule 4 appended fields follow function_cap");
_Static_assert(sizeof(JBytecodeFunction) == 152,
               "JBytecodeFunction size on x64 (RN-I-A)");
_Static_assert(offsetof(JBytecodeFunction, home) == 112 &&
                   offsetof(JBytecodeFunction, variadic) == 128 &&
                   offsetof(JBytecodeFunction, super_target) == 136,
               "JBytecodeFunction appended tail after ex_count");
_Static_assert(sizeof(JBoundMethod) == 56 && offsetof(JBoundMethod, fn) == 24 &&
                   offsetof(JBoundMethod, receiver) == 40,
               "JBoundMethod frozen x64 layout (fn/receiver after header)");
/* Zero-change guarantee (contract 1.3 frozen key point): the suspend
 * protocol structs gained no fields. */
_Static_assert(sizeof(JVm) == 240 && sizeof(JVmFrame) == 24 &&
               sizeof(JTask) == 200 && sizeof(JTaskSnapshot) == 152,
               "JVm/JVmFrame/JTaskSnapshot unchanged (snapshot protocol "
               "untouched); JTask 176 -> 200 by async v1 append-only "
               "kind/timer_deadline/timer_seq (Erratum A1)");

/* ---- CHECK / CHECK_C macros (rnd_check.h style) ---- */

#define CHECK(cond)                                                     \
    do {                                                                \
        int check_ok_ = !!(cond);                                       \
        if (!check_ok_) {                                               \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",              \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                    \
        }                                                               \
    } while (0)

static int g_checks = 0;
#define CHECK_C(cond) do { CHECK(cond); g_checks++; } while (0)

/* ---- Convenience makers ---- */

static inline JValue rnia_str(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static inline JValue rnia_strz(JState* s, const char* text) {
    return rnia_str(s, text, strlen(text));
}

static inline JValue rnia_big_i64(JState* s, int64_t v) {
    return j_bigint_from_i64(s, v);
}

static inline JValue rnia_big(JState* s, const char* text) {
    JValue v;
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static inline bool rnia_big_is(JState* s, JValue v, const char* expected) {
    char buf[256];
    size_t need = j_bigint_to_str_size(s, v);
    CHECK(need <= sizeof buf);
    CHECK(j_bigint_to_str(s, v, buf, sizeof buf) == JR_OK);
    return strcmp(buf, expected) == 0;
}

/* Instruction unit encoder used everywhere in the suite. */
static inline uint32_t rnia_u(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

/* Build a bytecode function (the raw-array authoring channel).
 * Host rooting discipline (JADEER_AUTO_GC_CONTRACT GC-S-1/S-3): the
 * helper roots the caller's constant slots and its own fresh name across
 * every internal allocation safe point.  The caller must still root the
 * returned handle before its next allocation. */
static inline JValue rnia_fn(JState* s, const char* name, size_t arity,
                             size_t local_count, const JValue* constants,
                             size_t const_count, const uint32_t* code,
                             size_t code_len) {
    size_t mark = j_root_mark(s);
    size_t ci;
    JValue nm;
    JValue fn;
    for (ci = 0; ci < const_count; ++ci) {
        j_root_push(s, (JValue*)&constants[ci]);
    }
    nm = rnia_strz(s, name);
    j_root_push(s, &nm);
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    j_root_restore(s, mark);
    return fn;
}

static inline JValue rnia_native(JState* s, const char* name, size_t arity,
                                 JNativeFn fn) {
    size_t mark = j_root_mark(s);
    JValue nm = rnia_strz(s, name);
    JValue f;
    j_root_push(s, &nm);
    f = j_function_new(s, nm, arity, false, fn);
    CHECK(f.tag == JV_FUNCTION);
    j_root_restore(s, mark);
    return f;
}

static inline JValue rnia_class(JState* s, const char* name, JValue base,
                                const JValue* fields, size_t n) {
    size_t mark = j_root_mark(s);
    size_t fi;
    JValue nm;
    JValue c;
    if (!j_value_is_null(base)) {
        j_root_push(s, &base);
    }
    for (fi = 0; fi < n; ++fi) {
        j_root_push(s, (JValue*)&fields[fi]);
    }
    nm = rnia_strz(s, name);
    j_root_push(s, &nm);
    c = j_class_new(s, nm, base, fields, n);
    CHECK(c.tag == JV_OBJECT);
    CHECK(((JGcObject*)c.as.ptr)->kind == (uint32_t)OBJ_CLASS);
    j_root_restore(s, mark);
    return c;
}

/* ---- Run helpers ---- */

static inline JValue rnia_sentinel(void) {
    return j_value_float(-12345.75);
}

static inline void rnia_untouched(JValue out) {
    CHECK_C(out.tag == JV_FLOAT);
    CHECK_C(out.as.f == -12345.75);
}

static inline JValue rnia_run0(JState* s, JValue fn) {
    JValue out = rnia_sentinel();
    JResult r = j_vm_run(s, fn, NULL, 0, &out);
    if (r != JR_OK) {
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        fprintf(stderr, "CHECK failed at %s:%d: rnia_run0 got %d "
                "(last_error %d ip %llu)\n", __FILE__, __LINE__, (int)r,
                (int)err.code, (unsigned long long)err.ip);
        if (err.fn.tag == JV_BYTECODE_FN && err.fn.as.ptr != NULL) {
            JValue nm = j_vm_function_name(s, err.fn);
            fprintf(stderr, "  failing fn: %.*s\n",
                    (int)j_string_len(s, nm), j_string_data(s, nm));
        }
        exit(1);
    }
    return out;
}

/* Run expecting a recoverable VM error: *out keeps the sentinel value, the
 * recorded error code matches, and the info struct is returned so callers
 * can pin fn/ip/line. */
static inline JVmErrorInfo rnia_run_err(JState* s, JValue fn,
                                        const JValue* args, size_t argc,
                                        JResult expected) {
    JValue out = rnia_sentinel();
    JResult r = j_vm_run(s, fn, args, argc, &out);
    ++g_checks;
    if (r != expected) {
        fprintf(stderr, "CHECK failed at %s:%d: j_vm_run returned %d, "
                "expected %d\n", __FILE__, __LINE__, (int)r,
                (int)expected);
        exit(1);
    }
    rnia_untouched(out);
    JVmErrorInfo err;
    j_vm_last_error(s, &err);
    CHECK_C(err.code == expected);
    return err;
}

/* ---- Expectation helpers ---- */

static inline void rnia_expect_bool(JValue v, bool expected) {
    CHECK_C(v.tag == JV_BOOL);
    CHECK_C(v.as.b == expected);
}

static inline void rnia_expect_null(JValue v) {
    if (!j_value_is_null(v)) {
        fprintf(stderr, "CHECK failed at %s:%d: expect_null got tag=%d\n",
                __FILE__, __LINE__, (int)v.tag);
        exit(1);
    }
    g_checks++;
}

static inline void rnia_expect_float(JValue v, double expected) {
    CHECK_C(v.tag == JV_FLOAT);
    CHECK_C(v.as.f == expected);
}

static inline void rnia_expect_big(JState* s, JValue v,
                                   const char* expected) {
    CHECK_C(j_value_is_int(v));
    CHECK_C(rnia_big_is(s, v, expected));
}

static inline void rnia_expect_big_i64(JState* s, JValue v, int64_t iv) {
    CHECK_C(j_value_is_int(v));
    bool fits = j_bigint_fits_i64(s, v);
    CHECK_C(fits);
    int64_t got = 0;
    CHECK_C(j_bigint_to_i64(s, v, &got) == JR_OK);
    if (got != iv) {
        fprintf(stderr, "CHECK failed at %s:%d: bigint got %lld, "
                "expected %lld\n", __FILE__, __LINE__,
                (long long)got, (long long)iv);
        exit(1);
    }
    g_checks++;
}

/* Same GC object identity for two handles. */
static inline void rnia_expect_same(JValue a, JValue b) {
    CHECK_C(a.as.ptr == b.as.ptr);
}

/* ---- White-box VM idle observation (frozen JVm layout) ---- */

static inline void rnia_vm_idle(JState* s) {
    JVm* vm = &s->vm;
    CHECK_C(vm->frame_len == 0);
    CHECK_C(vm->stack_len == 0);
    CHECK_C(vm->running == false);
    CHECK_C(vm->stack_root == 0 && vm->ex_root == 0 && vm->ret_root == 0);
    CHECK_C(vm->scan_frame == 0 && vm->scan_entry == 0 && vm->scan_ip == 0);
    CHECK_C(vm->owner == NULL);
}

/* ---- State teardown: restore roots, reclaim everything, free ---- */

static inline void rnia_state_free(JState* s, size_t mark) {
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- Abort-in-child-process harness (rnd_check.h style) ----
 * Windows: the child exits with a code != 0/1 when it terminates abnormally
 * (CRT abort -> 3); the parent maps 0/1 to "did not abort". POSIX: SIGABRT
 * delivery is observed directly. The MSVC Debug CRT would otherwise open
 * the "Debug Error!" dialog and hang the child (same suppression discipline
 * as test_rng_error.c). */
static inline void rnia_quiet_abort(void) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
}

static inline bool rnia_self_aborts(const char* argv0, const char* mode) {
#if defined(_WIN32)
    char exe[1024];
    const char* use = argv0;
    intptr_t rc;
    if (_fullpath(exe, argv0, sizeof(exe)) != NULL) {
        use = exe;
    }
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

static inline void rnia_expect_aborts(const char* argv0,
                                      const char* const* modes,
                                      size_t nmodes, const char* what) {
    size_t i;
    for (i = 0; i < nmodes; ++i) {
        if (!rnia_self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for %s mode '%s'\n", what,
                    modes[i]);
            CHECK(false);
        }
        g_checks++;
    }
}

static inline int rnia_report(const char* name) {
    printf("%-24s OK (%d checks)\n", name, g_checks);
    return 0;
}

#endif /* RNIA_CHECK_H */
