/* Shared helpers for the VM-0 independent verification tests.
 * Self-contained within tests/independent/; built only on the public
 * runtime-native API plus the frozen internal layouts that the VM-0 contract
 * freezes (docs/RUNTIME_NATIVE_VM_CORE_CONTRACT.md sections 2.1/3.1/5.1).
 * Style follows rnc_check.h: CHECK/CHECK_C macros, main returns 0 on pass. */
#ifndef VM0_CHECK_H
#define VM0_CHECK_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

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

/* ---- Frozen public constants (contract 1.1 / 4.1 / 5.6) ---- */

_Static_assert(JV_BYTECODE_FN == 14, "JV_BYTECODE_FN appended as tag 14");
_Static_assert(JR_ERR_VM_STACK_OVERFLOW == 7 && JR_ERR_STEP_LIMIT == 8 &&
                   JR_ERR_BAD_ENCODING == 9,
               "VM-0 JResult codes appended at 7/8/9");
_Static_assert((int)JO_NOP == 0x00 && (int)JO_LOAD_CONST == 0x04 &&
                   (int)JO_JUMP == 0x09 && (int)JO_ADD == 0x0C &&
                   (int)JO_CALL == 0x13 && (int)JO_RET == 0x14,
               "opcode values frozen 0x00..0x14");
_Static_assert(sizeof(JValue) == 16, "JValue layout unchanged on x64");
_Static_assert(sizeof(JVmErrorInfo) == 40, "JVmErrorInfo frozen size on x64");

/* ---- Convenience makers ---- */

static JValue vm0_str(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static JValue vm0_strz(JState* s, const char* text) {
    return vm0_str(s, text, strlen(text));
}

static JValue vm0_big_i64(JState* s, int64_t v) {
    return j_bigint_from_i64(s, v);
}

/* Parse a decimal big integer; the text must be well formed. */
static JValue vm0_big(JState* s, const char* text) {
    JValue v;
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return v;
}

/* Render a big integer as decimal text into a caller buffer (>= 80 bytes
 * for the values used by this suite). */
static void vm0_big_text(JState* s, JValue v, char* buf, size_t cap) {
    size_t need = j_bigint_to_str_size(s, v);
    CHECK(need <= cap);
    CHECK(j_bigint_to_str(s, v, buf, cap) == JR_OK);
}

static bool vm0_big_is(JState* s, JValue v, const char* expected) {
    char buf[256];
    vm0_big_text(s, v, buf, sizeof buf);
    return strcmp(buf, expected) == 0;
}

/* Instruction unit encoder used everywhere in the suite. */
static uint32_t vm0_u(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

/* Build a bytecode function; asserts the handle tag on success. */
static JValue vm0_fn(JState* s, const char* name, size_t arity,
                     size_t local_count, const JValue* constants,
                     size_t const_count, const uint32_t* code,
                     size_t code_len) {
    JValue nm = vm0_strz(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static int vm0_report(const char* name) {
    printf("%-24s OK (%d checks)\n", name, g_checks);
    return 0;
}

#endif /* VM0_CHECK_H */
