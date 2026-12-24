/* Shared helpers for the closures batch 6 C tests (test_is_callable,
 * test_make_closure, test_callable_arity, test_bind_method, test_closure_call).
 * Include after runtime_internal.h (it is included here for convenience). */
#ifndef JADEER_CLOSURE_TEST_HELPERS_H
#define JADEER_CLOSURE_TEST_HELPERS_H

#include "runtime_internal.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
/* Some tests only use a subset of these shared static helpers. */
#pragma warning(disable: 4505)
#endif

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                        \
            exit(1);                                                   \
        }                                                              \
    } while (0)

static uint32_t cu(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue cstr(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue cfn(JState* s, const char* name, size_t arity,
                  size_t local_count, const JValue* constants,
                  size_t const_count, const uint32_t* code, size_t code_len) {
    JValue nm = cstr(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

/* Run a tiny builder program [LOAD_CONST fn][LOAD_CONST caps]
 * [JO_MAKE_CLOSURE 0][RET] and return the resulting closure value. */
static JValue cmake_closure(JState* s, JValue fn, JValue caps) {
    JValue k[2];
    uint32_t code[4];
    JValue builder;
    JValue out = j_value_null();
    size_t mark = j_root_mark(s);
    j_root_push(s, &fn);
    j_root_push(s, &caps);
    k[0] = fn;
    k[1] = caps;
    code[0] = cu(JO_LOAD_CONST, 0);
    code[1] = cu(JO_LOAD_CONST, 1);
    code[2] = cu(JO_MAKE_CLOSURE, 0);
    code[3] = cu(JO_RET, 0);
    builder = cfn(s, "t4-make-closure", 0, 0, k, 2, code, 4);
    CHECK(j_vm_run(s, builder, NULL, 0, &out) == JR_OK);
    j_root_restore(s, mark);
    CHECK(out.tag == JV_OBJECT && out.as.ptr != NULL);
    CHECK(((JGcObject*)out.as.ptr)->kind == OBJ_CLOSURE);
    return out;
}

#endif /* JADEER_CLOSURE_TEST_HELPERS_H */
