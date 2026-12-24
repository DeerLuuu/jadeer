/* Exceptions v1 native tests: JO_CLEAR_PENDING (0x47), the three appended
 * exception Host builtins (ids 36..38), and an end-to-end exception.new +
 * EXCEPT-table / exception.message run.  Contract:
 * docs/JADEER_EXCEPTIONS_CONTRACT.md sections 7.2/7.3/7.9. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "../src/runtime_internal.h"
#include "../src/host_builtins.h"

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                        \
            exit(1);                                                   \
        }                                                              \
    } while (0)

_Static_assert(JO_CLEAR_PENDING == 0x47, "Exceptions v1 opcode value");
_Static_assert(JO_CALL_TUPLE == 0x46 && JO_THROW == 0x15 &&
                   JO_END_FINALLY == 0x16,
               "existing opcode values unchanged");
_Static_assert(JR_ERR_BAD_ENCODING == 9, "existing encoding error code");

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

static void check_error(JState* s, JResult code, JValue fn, size_t ip,
                        uint32_t line) {
    JVmErrorInfo e;
    j_vm_last_error(s, &e);
    CHECK(e.code == code);
    CHECK(e.fn.tag == fn.tag && e.fn.as.ptr == fn.as.ptr);
    if (e.ip != ip || e.line != line) {
        fprintf(stderr, "check_error mismatch: got ip=%zu line=%u, want ip=%zu line=%u\n",
                e.ip, (unsigned)e.line, ip, (unsigned)line);
    }
    CHECK(e.ip == ip);
    CHECK(e.line == line);
}

static void check_idle(JState* s) {
    CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0);
    CHECK(!s->vm.running);
    CHECK(s->vm.steps_left == 0);
    CHECK(s->vm.scan_frame == 0 && s->vm.scan_entry == 0 && s->vm.scan_ip == 0);
    CHECK(s->vm.pending_ex[0].tag == JV_NULL);
    CHECK(s->vm.pending_ret[0].tag == JV_NULL);
    CHECK(!s->vm.frames[0].ret_pending);
}

static void expect_string(JState* s, JValue v, const char* want) {
    size_t n = strlen(want);
    CHECK(v.tag == JV_STRING);
    CHECK(j_string_len(s, v) == n);
    if (n > 0) CHECK(memcmp(j_string_data(s, v), want, n) == 0);
}

/* (a)-(f) of contract 7.2. */
static void test_clear_pending(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* (a) no pending state: no-op; no operand-stack effect. */
    {
        uint32_t code[3] = {U(JO_CLEAR_PENDING, 0), U(JO_LOAD_TRUE, 0),
                            U(JO_RET, 0)};
        JValue fn = mkfn(s, "clear-noop", 0, 0, NULL, 0, code, 3);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b);
        check_idle(s);
    }
    {
        /* CLEAR_PENDING sits between a pushed value and RET: the value must
         * still be on the stack, so RET returns it (stack effect is zero). */
        uint32_t code[3] = {U(JO_LOAD_FALSE, 0), U(JO_CLEAR_PENDING, 0),
                            U(JO_RET, 0)};
        JValue fn = mkfn(s, "clear-stack", 0, 0, NULL, 0, code, 3);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && !out.as.b);
    }

    /* (b) pending exception cleared in a finally body: END_FINALLY falls
     * through and the following RET returns normally (not JR_ERR_UNCAUGHT). */
    {
        JValue cls = mkclass(s, "ClearErr", j_value_null());
        JValue tv = mkthrow(s, cls, "pending");
        JValue k[1];
        k[0] = tv;
        uint32_t code[6] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                            U(JO_LOAD_FALSE, 0), U(JO_CLEAR_PENDING, 0),
                            U(JO_END_FINALLY, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "clear-ex", 0, 0, k, 1, code, 6);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && !out.as.b);
        check_idle(s);
    }
    {
        /* Control without CLEAR_PENDING: the same pending exception is
         * resumed at END_FINALLY and leaves the entry frame uncaught. */
        JValue cls = mkclass(s, "ClearErr2", j_value_null());
        JValue tv = mkthrow(s, cls, "pending");
        JValue k[1];
        k[0] = tv;
        uint32_t code[6] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                            U(JO_LOAD_FALSE, 0), U(JO_NOP, 0),
                            U(JO_END_FINALLY, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "no-clear-ex", 0, 0, k, 1, code, 6);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        check_idle(s);
    }

    /* (c) pending return cleared: a later normal RET delivers the new value. */
    {
        JValue k[2];
        k[0] = mkstr(s, "old");
        k[1] = mkstr(s, "new");
        uint32_t code[6] = {U(JO_LOAD_CONST, 0), U(JO_RET, 0),
                            U(JO_LOAD_CONST, 1), U(JO_CLEAR_PENDING, 0),
                            U(JO_END_FINALLY, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "clear-ret", 0, 0, k, 2, code, 6);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        expect_string(s, out, "new");
        check_idle(s);
    }
    {
        /* Control without CLEAR_PENDING: END_FINALLY resumes the suspended
         * return and delivers the old value ("old"), not the new one. */
        JValue k[2];
        k[0] = mkstr(s, "old");
        k[1] = mkstr(s, "new");
        uint32_t code[6] = {U(JO_LOAD_CONST, 0), U(JO_RET, 0),
                            U(JO_LOAD_CONST, 1), U(JO_NOP, 0),
                            U(JO_END_FINALLY, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "no-clear-ret", 0, 0, k, 2, code, 6);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        expect_string(s, out, "old");
        check_idle(s);
    }

    /* (d) operand != 0 is BAD_ENCODING; operand 0 is valid. */
    {
        uint32_t badcode[2] = {U(JO_CLEAR_PENDING, 1), U(JO_RET, 0)};
        JValue bad = mkfn(s, "clear-bad-operand", 0, 0, NULL, 0, badcode, 2);
        uint32_t lines[2] = {31, 32};
        j_vm_function_set_line_table(s, bad, lines);
        CHECK(j_vm_validate(s, bad) == JR_ERR_BAD_ENCODING);
        check_error(s, JR_ERR_BAD_ENCODING, bad, 0, 31);
    }
    {
        uint32_t okcode[2] = {U(JO_CLEAR_PENDING, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "clear-good-operand", 0, 0, NULL, 0, okcode, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        JValue out = mkstr(s, "untouched");
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
    }
    {
        /* 0x4F is the first reserved opcode (0x4B..0x4E are closures batch 6). */
        uint32_t rcode[2] = {U((JOp)0x4F, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "reserved-48", 0, 0, NULL, 0, rcode, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }

    /* (e) CLEAR_PENDING consumes exactly one step: budgets 1 and 2 stop at
     * the following units (ip 1 line 21, ip 2 line 22); budget 3 succeeds. */
    {
        uint32_t code[3] = {U(JO_CLEAR_PENDING, 0), U(JO_LOAD_TRUE, 0),
                            U(JO_RET, 0)};
        JValue fn = mkfn(s, "clear-steps", 0, 0, NULL, 0, code, 3);
        uint32_t lines[3] = {20, 21, 22};
        j_vm_function_set_line_table(s, fn, lines);
        JValue out;
        j_vm_set_limits(s, 1, 0, 0);
        out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 1, 21);
        CHECK(out.tag == JV_NULL);
        check_idle(s);

        j_vm_set_limits(s, 2, 0, 0);
        out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 2, 22);
        CHECK(out.tag == JV_NULL);
        check_idle(s);

        j_vm_set_limits(s, 3, 0, 0);
        out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b);
        check_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }

    j_rt_free(s);
    printf("clear_pending (a)-(e): OK\n");
}

static JValue bind_b(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

static JResult call_b(JState* s, const char* name, const JValue* args,
                      size_t argc, JValue* out) {
    return j_function_call(s, bind_b(s, name), args, argc, out);
}

/* Contract 7.3: ids 36..38, normal path, error tags and GC stress. */
static void test_exception_builtins(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);

    /* Frozen table rows. */
    CHECK(j_host_core_table[35].id == 36u);
    CHECK(strcmp(j_host_core_table[35].name, "exception.new") == 0);
    CHECK(j_host_core_table[35].arity == 2u);
    CHECK(strcmp(j_host_core_table[35].name, "exception.new") == 0);
    CHECK(j_host_core_table[36].id == 37u);
    CHECK(strcmp(j_host_core_table[36].name, "exception.message") == 0);
    CHECK(j_host_core_table[36].arity == 1u);
    CHECK(j_host_core_table[37].id == 38u);
    CHECK(strcmp(j_host_core_table[37].name, "exception.with_cause") == 0);
    CHECK(j_host_core_table[37].arity == 2u);
    CHECK(j_host_builtin(s, "exception.new", 13).tag == JV_FUNCTION);
    CHECK(j_host_builtin(s, "exception.message", 17).tag == JV_FUNCTION);
    CHECK(j_host_builtin(s, "exception.with_cause", 20).tag == JV_FUNCTION);

    {
        size_t mark = j_root_mark(s);
        JValue cls = mkclass(s, "ExcV1", j_value_null());
        JValue msg = mkstr(s, "boom");
        JValue empty = mkstr(s, "");
        JValue args[2];
        JValue thr;
        JValue thr2;
        JValue cause;
        JValue out;
        JValue empty_msg;
        j_root_push(s, &cls);
        j_root_push(s, &msg);
        j_root_push(s, &empty);

        /* exception.new(class, "boom"). */
        args[0] = cls;
        args[1] = msg;
        thr = j_value_null();
        CHECK(call_b(s, "exception.new", args, 2, &thr) == JR_OK);
        j_root_push(s, &thr);
        CHECK(j_value_is_throwable(thr));
        CHECK(j_throwable_class(s, thr).tag == JV_OBJECT &&
              j_throwable_class(s, thr).as.ptr == cls.as.ptr);
        expect_string(s, j_throwable_message(s, thr), "boom");
        CHECK(j_throwable_cause(s, thr).tag == JV_NULL);
        /* New object on each call. */
        out = j_value_null();
        CHECK(call_b(s, "exception.new", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr != thr.as.ptr);
        CHECK(j_throwable_class(s, out).as.ptr == cls.as.ptr);

        /* Empty message is normalized to JV_NULL; exception.message maps it
         * back to the empty String. */
        args[1] = empty;
        empty_msg = j_value_null();
        CHECK(call_b(s, "exception.new", args, 2, &empty_msg) == JR_OK);
        j_root_push(s, &empty_msg);
        CHECK(j_value_is_throwable(empty_msg));
        CHECK(j_throwable_message(s, empty_msg).tag == JV_NULL);
        args[0] = empty_msg;
        out = j_value_null();
        CHECK(call_b(s, "exception.message", args, 1, &out) == JR_OK);
        expect_string(s, out, "");
        /* Non-empty message returns the same text. */
        args[0] = thr;
        out = j_value_null();
        CHECK(call_b(s, "exception.message", args, 1, &out) == JR_OK);
        expect_string(s, out, "boom");

        /* exception.with_cause creates a NEW throwable, keeps class/message,
         * attaches the cause, and never mutates the original.  The class
         * handle and the fresh message are rooted across the allocation
         * safe points (a block-scoped alias slot would dangle after the
         * block exits). */
        cause = mkclass(s, "CauseV1", j_value_null());
        j_root_push(s, &cause);
        {
            size_t bmark = j_root_mark(s);
            JValue why = mkstr(s, "why");
            j_root_push(s, &why);
            cause = j_throwable_new(s, cause, why, j_value_null());
            j_root_restore(s, bmark);
        }
        args[0] = thr;
        args[1] = cause;
        thr2 = j_value_null();
        CHECK(call_b(s, "exception.with_cause", args, 2, &thr2) == JR_OK);
        CHECK(j_value_is_throwable(thr2));
        CHECK(thr2.as.ptr != thr.as.ptr);
        CHECK(j_throwable_class(s, thr2).as.ptr == cls.as.ptr);
        expect_string(s, j_throwable_message(s, thr2), "boom");
        CHECK(j_throwable_cause(s, thr2).as.ptr == cause.as.ptr);
        CHECK(j_throwable_cause(s, thr).tag == JV_NULL);
        expect_string(s, j_throwable_message(s, thr), "boom");

        /* from null clears the cause on a new object. */
        args[0] = thr2;
        args[1] = j_value_null();
        out = j_value_null();
        CHECK(call_b(s, "exception.with_cause", args, 2, &out) == JR_OK);
        CHECK(j_value_is_throwable(out));
        CHECK(out.as.ptr != thr2.as.ptr);
        CHECK(j_throwable_cause(s, out).tag == JV_NULL);
        CHECK(j_throwable_class(s, out).as.ptr == cls.as.ptr);
        expect_string(s, j_throwable_message(s, out), "boom");

        /* Wrong tags are programming errors -> BAD_TAG, no throwable. */
        args[0] = msg; /* not a class */
        args[1] = msg;
        out = mkstr(s, "sentinel");
        {
            JValue sentinel = out;
            JResult rc = call_b(s, "exception.new", args, 2, &out);
            CHECK(rc == JR_ERR_BAD_TAG);
            CHECK(out.as.ptr == sentinel.as.ptr);
        }
        args[0] = cls;
        args[1] = j_value_null();
        CHECK(call_b(s, "exception.new", args, 2, &out) == JR_ERR_BAD_TAG);
        args[0] = cls;
        args[1] = thr;
        CHECK(call_b(s, "exception.new", args, 2, &out) == JR_ERR_BAD_TAG);
        args[0] = msg;
        CHECK(call_b(s, "exception.message", args, 1, &out) == JR_ERR_BAD_TAG);
        args[0] = msg;
        args[1] = j_value_null();
        CHECK(call_b(s, "exception.with_cause", args, 2, &out) ==
              JR_ERR_BAD_TAG);
        args[0] = thr;
        args[1] = msg;
        CHECK(call_b(s, "exception.with_cause", args, 2, &out) ==
              JR_ERR_BAD_TAG);

        /* GC stress: allocation inside exception.new / with_cause / message
         * must keep class, message and cause handles alive. */
        args[0] = cls;
        args[1] = msg;
        j_gc_set_stress(s, true);
        {
            size_t i;
            for (i = 0; i < 60; ++i) {
                JValue fresh = j_value_null();
                JValue withc = j_value_null();
                JValue text = j_value_null();
                CHECK(call_b(s, "exception.new", args, 2, &fresh) == JR_OK);
                CHECK(j_value_is_throwable(fresh));
                CHECK(j_throwable_class(s, fresh).as.ptr == cls.as.ptr);
                expect_string(s, j_throwable_message(s, fresh), "boom");
                {
                    JValue wargs[2];
                    wargs[0] = fresh;
                    wargs[1] = cause;
                    CHECK(call_b(s, "exception.with_cause", wargs, 2, &withc) ==
                          JR_OK);
                }
                CHECK(j_value_is_throwable(withc));
                CHECK(withc.as.ptr != fresh.as.ptr);
                CHECK(j_throwable_class(s, withc).as.ptr == cls.as.ptr);
                CHECK(j_throwable_cause(s, withc).as.ptr == cause.as.ptr);
                {
                    JValue margs[1];
                    margs[0] = withc;
                    CHECK(call_b(s, "exception.message", margs, 1, &text) ==
                          JR_OK);
                }
                expect_string(s, text, "boom");
                if ((i % 7u) == 0u) j_gc_collect(s);
            }
        }
        j_gc_set_stress(s, false);
        j_gc_collect(s);
        j_root_restore(s, mark);
    }

    j_rt_free(s);
    printf("exception builtins 36..38: OK\n");
}

/* End-to-end: exception.new -> JO_THROW -> EXCEPT table (class handle slot)
 * -> handler -> exception.message, all in one hand-built bytecode function. */
static void test_end_to_end_exception_table(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);

    JValue cls = mkclass(s, "TableErr", j_value_null());
    JValue k[4];
    k[0] = cls;
    k[1] = bind_b(s, "exception.new");
    k[2] = bind_b(s, "exception.message");
    k[3] = mkstr(s, "from-table");
    uint32_t code[12];
    code[0] = U(JO_LOAD_CONST, 1);   /* exception.new */
    code[1] = U(JO_LOAD_CONST, 0);   /* class handle */
    code[2] = U(JO_LOAD_CONST, 3);   /* message */
    code[3] = U(JO_CALL, 2);
    code[4] = U(JO_THROW, 0);
    code[5] = U(JO_LOAD_NULL, 0);
    code[6] = U(JO_RET, 0);
    code[7] = U(JO_STORE_LOCAL, 0);
    code[8] = U(JO_LOAD_CONST, 2);   /* exception.message */
    code[9] = U(JO_LOAD_LOCAL, 0);
    code[10] = U(JO_CALL, 1);
    code[11] = U(JO_RET, 0);
    JValue fn = mkfn(s, "e2e-ex-table", 0, 1, k, 4, code, 12);
    JVmExEntry e = mke(0, 5, 7, JVX_EXCEPT, 0);
    j_vm_function_set_ex_table(s, fn, &e, 1);
    CHECK(j_vm_validate(s, fn) == JR_OK);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    expect_string(s, out, "from-table");
    check_idle(s);
    /* Second run: same result (state fully reset). */
    out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    expect_string(s, out, "from-table");
    check_idle(s);

    /* Non-matching class entry: the exception is not caught. */
    {
        JValue other = mkclass(s, "OtherErr", j_value_null());
        JValue k3[5];
        k3[0] = cls;
        k3[1] = k[1];
        k3[2] = k[2];
        k3[3] = k[3];
        k3[4] = other;
        /* CONST slot 4 holds the non-matching class handle. */
        JValue fn2 = mkfn(s, "e2e-miss", 0, 1, k3, 5, code, 12);
        JVmExEntry e2 = mke(0, 5, 7, JVX_EXCEPT, 4);
        j_vm_function_set_ex_table(s, fn2, &e2, 1);
        out = j_value_null();
        CHECK(j_vm_run(s, fn2, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK(out.tag == JV_OBJECT && out.as.ptr != NULL);
        check_idle(s);
    }

    j_rt_free(s);
    printf("end-to-end exception table + exception.new: OK\n");
}

int main(void) {
    test_clear_pending();
    test_exception_builtins();
    test_end_to_end_exception_table();
    printf("all Exceptions v1 native tests passed\n");
    return 0;
}
