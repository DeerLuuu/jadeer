/* With/resource-cleanup batch 5 native tests: JO_GET_PENDING (0x4A).
 *
 * Contract: docs/JADEER_WITH_CONTRACT.md section 6.4.
 * Covers: opcode value / append-only placement, operand validation
 * (0 valid, non-zero rejected), [] -> [pending_ex or null] for no pending /
 * pending exception / pending return only, read-only behaviour (the pending
 * state is NOT cleared: END_FINALLY still resumes it), identity of the
 * pushed throwable, exactly-one-step accounting, reserved opcode moved to
 * 0x4F (closures batch 6 defines 0x4B..0x4E), and GC stress. */
#include "runtime_internal.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                        \
            exit(1);                                                   \
        }                                                              \
    } while (0)

_Static_assert(JO_GET_PENDING == 0x4A, "with batch 5 opcode value");
_Static_assert(JO_IS_TAG == 0x49 && JO_TUPLE_FROM_ARRAY == 0x48 &&
                   JO_CLEAR_PENDING == 0x47,
               "existing opcode values unchanged");

static uint32_t U(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue mkstr(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue mkclass(JState* s, const char* name, JValue base) {
    return j_class_new(s, mkstr(s, name), base, NULL, 0);
}

static JValue mkthrow(JState* s, JValue cls, const char* msg) {
    JValue message = j_value_null();
    if (msg != NULL) message = mkstr(s, msg);
    return j_throwable_new(s, cls, message, j_value_null());
}

static JValue mkfn(JState* s, const char* name, size_t arity, size_t locals,
                   const JValue* constants, size_t nconst,
                   const uint32_t* code, size_t code_len) {
    JValue fn;
    CHECK(j_vm_function_new(s, mkstr(s, name), arity, locals, constants, nconst,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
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

static void check_idle(JState* s) {
    CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0);
    CHECK(!s->vm.running);
    CHECK(s->vm.steps_left == 0);
    CHECK(s->vm.scan_frame == 0 && s->vm.scan_entry == 0 && s->vm.scan_ip == 0);
    CHECK(s->vm.frame_cap == 0 || s->vm.pending_ex[0].tag == JV_NULL);
    CHECK(s->vm.frame_cap == 0 || s->vm.pending_ret[0].tag == JV_NULL);
}

static void test_validate(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        uint32_t ok[2] = {U(JO_GET_PENDING, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "get-pending-ok", 0, 0, NULL, 0, ok, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
    }
    {
        uint32_t bad[2] = {U(JO_GET_PENDING, 1), U(JO_RET, 0)};
        JValue fn = mkfn(s, "get-pending-bad-operand", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        uint32_t bad[2] = {U(JO_GET_PENDING, 0x00FFFFFFu), U(JO_RET, 0)};
        JValue fn = mkfn(s, "get-pending-bad-operand-max", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        /* The previous opcode is still valid; 0x4F is now the first reserved. */
        uint32_t prev[2] = {U(JO_IS_TAG, 0), U(JO_RET, 0)};
        JValue pfn = mkfn(s, "prev-ok", 0, 0, NULL, 0, prev, 2);
        CHECK(j_vm_validate(s, pfn) == JR_OK);
        uint32_t reserved[2] = {U((JOp)0x4F, 0), U(JO_RET, 0)};
        JValue rfn = mkfn(s, "reserved-4f", 0, 0, NULL, 0, reserved, 2);
        CHECK(j_vm_validate(s, rfn) == JR_ERR_BAD_ENCODING);
    }
    j_rt_free(s);
    printf("get-pending validation: OK\n");
}

/* No pending state at all: pushes JV_NULL; untouched operand stack below. */
static void test_no_pending(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        uint32_t code[2] = {U(JO_GET_PENDING, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "get-pending-empty", 0, 0, NULL, 0, code, 2);
        JValue out = mkstr(s, "untouched");
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        check_idle(s);
    }
    {
        /* GET_PENDING is a normal push: a value already on the operand stack
         * is preserved below it ([true] -> [true, null]). */
        uint32_t code[4] = {U(JO_LOAD_TRUE, 0), U(JO_GET_PENDING, 0),
                            U(JO_POP, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "get-pending-stack", 0, 0, NULL, 0, code, 4);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b);
        check_idle(s);
    }
    j_rt_free(s);
    printf("get-pending no-pending: OK\n");
}

/* Pending exception inside a FINALLY handler: returns the exact throwable. */
static void test_pending_exception(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue cls = mkclass(s, "GetPendingErr", j_value_null());
    JValue tv = mkthrow(s, cls, "pending");
    JValue k[1];
    k[0] = tv;
    {
        /* 0: LOAD_CONST tv   1: THROW (covered)   handler at 2:
         * 2: GET_PENDING  3: STORE_LOCAL 0  4: LOAD_LOCAL 0  5: RET
         * RET from the FINALLY handler returns the read value. */
        uint32_t code[6] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                            U(JO_GET_PENDING, 0), U(JO_STORE_LOCAL, 0),
                            U(JO_LOAD_LOCAL, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "get-pending-ex", 0, 1, k, 1, code, 6);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        check_idle(s);
    }
    {
        /* Read-only: GET_PENDING + POP, then END_FINALLY still resumes the
         * pending exception (it must leave the entry frame uncaught). */
        uint32_t code[5] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                            U(JO_GET_PENDING, 0), U(JO_POP, 0),
                            U(JO_END_FINALLY, 0)};
        JValue fn = mkfn(s, "get-pending-readonly", 0, 0, k, 1, code, 5);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        check_idle(s);
    }
    j_rt_free(s);
    printf("get-pending pending exception: OK\n");
}

/* Pending RETURN only: GET_PENDING yields JV_NULL; reading does not clear
 * the pending return (END_FINALLY still delivers the original value). */
static void test_pending_return(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue k[2];
    k[0] = mkstr(s, "old");
    k[1] = mkstr(s, "new");
    {
        /* 0: LOAD_CONST "old"  1: RET -> FINALLY handler at 2.
         * 2: LOAD_CONST "new"  3: GET_PENDING  4: STORE_LOCAL 0
         * 5: END_FINALLY 0  6: LOAD_LOCAL 0  7: RET
         * The pending return resumes and delivers "old". */
        uint32_t code[8] = {U(JO_LOAD_CONST, 0), U(JO_RET, 0),
                            U(JO_LOAD_CONST, 1), U(JO_GET_PENDING, 0),
                            U(JO_STORE_LOCAL, 0), U(JO_END_FINALLY, 0),
                            U(JO_LOAD_LOCAL, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "get-pending-ret-resume", 0, 1, k, 2, code, 8);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING);
        CHECK(j_string_len(s, out) == 3 &&
              memcmp(j_string_data(s, out), "old", 3) == 0);
        check_idle(s);
    }
    {
        /* Directly prove the pushed value is JV_NULL: in the handler store
         * GET_PENDING's result and return it (the pending return is
         * overridden by the explicit RET from the finally body). */
        uint32_t code[6] = {U(JO_LOAD_CONST, 0), U(JO_RET, 0),
                            U(JO_GET_PENDING, 0), U(JO_STORE_LOCAL, 0),
                            U(JO_LOAD_LOCAL, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "get-pending-ret-null", 0, 1, k, 2, code, 6);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = mkstr(s, "sentinel");
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        check_idle(s);
    }
    j_rt_free(s);
    printf("get-pending pending return: OK\n");
}

/* Exactly one step is charged; the following units are reached with the
 * remaining budget. */
static void test_steps(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    uint32_t code[3] = {U(JO_GET_PENDING, 0), U(JO_LOAD_TRUE, 0),
                        U(JO_RET, 0)};
    JValue fn = mkfn(s, "get-pending-steps", 0, 0, NULL, 0, code, 3);
    uint32_t lines[3] = {20, 21, 22};
    j_vm_function_set_line_table(s, fn, lines);
    JValue out;
    JVmErrorInfo ei;
    j_vm_set_limits(s, 1, 0, 0);
    out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
    j_vm_last_error(s, &ei);
    CHECK(ei.code == JR_ERR_STEP_LIMIT && ei.ip == 1 && ei.line == 21);
    j_vm_set_limits(s, 2, 0, 0);
    out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
    j_vm_last_error(s, &ei);
    CHECK(ei.code == JR_ERR_STEP_LIMIT && ei.ip == 2 && ei.line == 22);
    j_vm_set_limits(s, 3, 0, 0);
    out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b);
    check_idle(s);
    j_vm_set_limits(s, 0, 0, 0);
    j_rt_free(s);
    printf("get-pending step accounting: OK\n");
}

/* GC stress: the pending throwable stays reachable while the handler reads
 * it; repeated reads yield the same object identity. */
static void test_gc_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue cls = mkclass(s, "GetPendingGcErr", j_value_null());
    JValue tv = mkthrow(s, cls, "gc-pending");
    JValue k[1];
    k[0] = tv;
    uint32_t code[8] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                        U(JO_GET_PENDING, 0), U(JO_STORE_LOCAL, 0),
                        U(JO_GET_PENDING, 0), U(JO_STORE_LOCAL, 1),
                        U(JO_LOAD_LOCAL, 1), U(JO_RET, 0)};
    JValue fn = mkfn(s, "get-pending-gc", 0, 2, k, 1, code, 8);
    JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, &e, 1);
    j_gc_set_stress(s, true);
    for (int r = 0; r < 30; ++r) {
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);
    j_rt_free(s);
    printf("get-pending gc stress: OK\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_validate();
    test_no_pending();
    test_pending_exception();
    test_pending_return();
    test_steps();
    test_gc_stress();
    printf("all JO_GET_PENDING native tests passed\n");
    return 0;
}
