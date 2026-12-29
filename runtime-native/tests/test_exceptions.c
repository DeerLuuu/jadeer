/* Self-tests for the RN-D exception layer: JThrowable, VM exception tables,
 * try/except/finally, unwind, native bridge, limits and GC integration.
 *
 * Contract: docs/RUNTIME_NATIVE_EXCEPTIONS_CONTRACT.md (frozen round 1).
 * The hand-written bytecode below follows the authoring protocol of section
 * 8.2: handler entries live outside the region they guard unless a test
 * deliberately exercises a self-capturing table. */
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

/* ---- White-box assertions for the frozen RN-D layouts ---- */

_Static_assert(JR_ERR_THROWN == 10 && JR_ERR_UNCAUGHT == 11,
               "RN-D JResult values appended");
_Static_assert(JO_THROW == 0x15 && JO_END_FINALLY == 0x16,
               "RN-D opcode values appended");
_Static_assert(OBJ_THROWABLE == 14, "OBJ_THROWABLE appended after OBJ_MODULE");
_Static_assert(JVX_EXCEPT == 0 && JVX_FINALLY == 1, "JVmExKind values");
_Static_assert(sizeof(JVmExEntry) == 20, "JVmExEntry size on x64");
_Static_assert(offsetof(JVmExEntry, start) == 0 &&
                   offsetof(JVmExEntry, end) == 4 &&
                   offsetof(JVmExEntry, handler) == 8 &&
                   offsetof(JVmExEntry, kind) == 12 &&
                   offsetof(JVmExEntry, cls_const) == 16,
               "JVmExEntry layout");
_Static_assert(sizeof(JThrowable) == 56, "JThrowable size on x64");
_Static_assert(offsetof(JThrowable, cls) == 24 &&
                   offsetof(JThrowable, message) == 32 &&
                   offsetof(JThrowable, cause) == 40,
               "JThrowable layout");
_Static_assert(sizeof(JVmFrame) == 24 && offsetof(JVmFrame, base) == 0 &&
                   offsetof(JVmFrame, ip) == 8 &&
                   offsetof(JVmFrame, ret_pending) == 16,
               "JVmFrame layout (RN-D)");
_Static_assert(sizeof(JVm) == 240 && offsetof(JVm, stack_root) == 128 &&
                   offsetof(JVm, pending_ex) == 136 &&
                   offsetof(JVm, pending_ret) == 144 &&
                   offsetof(JVm, ex_root) == 152 &&
                   offsetof(JVm, ret_root) == 160 &&
                   offsetof(JVm, scan_frame) == 168 &&
                   offsetof(JVm, scan_entry) == 176 &&
                   offsetof(JVm, scan_ip) == 184 &&
                   offsetof(JVm, owner) == 192 &&
                   offsetof(JVm, acts) == 200 &&
                   offsetof(JVm, act_values) == 208 &&
                   offsetof(JVm, act_len) == 216 &&
                   offsetof(JVm, act_cap) == 224 &&
                   offsetof(JVm, act_root) == 232,
               "JVm layout (RN-D + RN-F owner + Exceptions v1 E-05 activation stack)");
_Static_assert(sizeof(JBytecodeFunction) == 152 &&
                   offsetof(JBytecodeFunction, ex_table) == 96 &&
                   offsetof(JBytecodeFunction, ex_count) == 104 &&
                   offsetof(JBytecodeFunction, home) == 112 &&
                   offsetof(JBytecodeFunction, super_target) == 136,
               "JBytecodeFunction layout (RN-D + RN-I-A append)");
_Static_assert(sizeof(JValue) == 16, "JValue layout unchanged");

/* ---- Small builders ---- */

static uint32_t U(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue mkstr(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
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

/* All run-time state of a finished run must be back at its zero value. */
static void check_vm_idle(JState* s) {
    CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0);
    CHECK(!s->vm.running);
    CHECK(s->vm.steps_left == 0);
    CHECK(s->vm.stack_root == 0 && s->vm.ex_root == 0 && s->vm.ret_root == 0);
    CHECK(s->vm.scan_frame == 0 && s->vm.scan_entry == 0 && s->vm.scan_ip == 0);
    for (size_t i = 0; i < s->vm.frame_cap; ++i) {
        CHECK(s->vm.pending_ex[i].tag == JV_NULL);
        CHECK(s->vm.pending_ret[i].tag == JV_NULL);
        CHECK(!s->vm.frames[i].ret_pending);
    }
}

/* ---- JThrowable object model ---- */

static void test_throwable_model(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue c = mkclass(s, "Err", j_value_null());
    JValue msg = mkstr(s, "boom");

    /* RN-D-P-01: three construction shapes; missing slots are JV_NULL. */
    JValue t0 = j_throwable_new(s, c, j_value_null(), j_value_null());
    CHECK(t0.tag == JV_OBJECT && t0.as.ptr != NULL);
    CHECK(((JGcObject*)t0.as.ptr)->kind == OBJ_THROWABLE);
    CHECK(((JThrowable*)t0.as.ptr)->cls == (JClass*)c.as.ptr);
    CHECK(j_value_is_throwable(t0));
    CHECK(!j_value_is_throwable(j_value_null()));
    CHECK(!j_value_is_throwable(j_value_bool(true)));
    CHECK(!j_value_is_throwable(j_value_float(1.0)));
    CHECK(!j_value_is_throwable(c));
    CHECK(!j_value_is_throwable(msg));
    CHECK(j_throwable_class(s, t0).tag == JV_OBJECT);
    CHECK(j_throwable_class(s, t0).as.ptr == c.as.ptr);
    CHECK(j_throwable_message(s, t0).tag == JV_NULL);
    CHECK(j_throwable_cause(s, t0).tag == JV_NULL);

    JValue t1 = j_throwable_new(s, c, msg, j_value_null());
    CHECK(j_throwable_class(s, t1).as.ptr == c.as.ptr);
    CHECK(j_throwable_message(s, t1).tag == JV_STRING);
    CHECK(j_throwable_message(s, t1).as.ptr == msg.as.ptr);
    CHECK(strcmp(j_string_data(s, j_throwable_message(s, t1)), "boom") == 0);
    CHECK(j_throwable_cause(s, t1).tag == JV_NULL);

    /* Messages may contain embedded NUL bytes (no UTF-8 re-validation). */
    char raw[3] = {'a', '\0', 'b'};
    JValue bin;
    CHECK(j_string_new(s, raw, 3, &bin) == JR_OK);
    JValue tb = j_throwable_new(s, c, bin, j_value_null());
    JValue bm = j_throwable_message(s, tb);
    CHECK(bm.tag == JV_STRING && j_string_len(s, bm) == 3);
    CHECK(memcmp(j_string_data(s, bm), raw, 3) == 0);

    /* RN-D-P-02: four-level cause chain walks to JV_NULL and terminates. */
    JValue t2 = j_throwable_new(s, c, mkstr(s, "two"), t1);
    JValue t3 = j_throwable_new(s, c, mkstr(s, "three"), t2);
    JValue t4 = j_throwable_new(s, c, mkstr(s, "four"), t3);
    CHECK(j_throwable_cause(s, t4).as.ptr == t3.as.ptr);
    CHECK(j_throwable_cause(s, t3).as.ptr == t2.as.ptr);
    CHECK(j_throwable_cause(s, t2).as.ptr == t1.as.ptr);
    CHECK(j_throwable_cause(s, t1).tag == JV_NULL);
    {
        JValue cur = t4;
        int levels = 0;
        while (!j_value_is_null(j_throwable_cause(s, cur))) {
            cur = j_throwable_cause(s, cur);
            levels++;
        }
        CHECK(levels == 3);
        CHECK(cur.as.ptr == t1.as.ptr);
    }

    /* Rooting only the head keeps the whole family alive; dropping the root
     * lets the collector reclaim the chain. */
    size_t before = j_gc_object_count(s);
    CHECK(before > 4);
    size_t mark = j_root_mark(s);
    j_root_push(s, &t4);
    j_gc_collect(s);
    size_t rooted_count = j_gc_object_count(s);
    CHECK(rooted_count > 0 && rooted_count <= before);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == rooted_count);
    CHECK(j_throwable_class(s, t4).as.ptr == c.as.ptr);
    CHECK(strcmp(j_string_data(s, j_throwable_message(s, j_throwable_cause(s, t2))),
                 "boom") == 0);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    /* RN-D-P-05: accessors stay stable across GC churn while rooted. */
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue c2 = mkclass(s2, "Err", j_value_null());
    JValue m2 = mkstr(s2, "churn");
    JValue root = j_throwable_new(s2, c2, m2, j_value_null());
    mark = j_root_mark(s2);
    j_root_push(s2, &root);
    j_gc_set_stress(s2, true);
    for (int i = 0; i < 200; ++i) {
        JValue tmp;
        CHECK(j_string_new(s2, "garbage", 7, &tmp) == JR_OK);
        (void)tmp;
    }
    j_gc_set_stress(s2, false);
    CHECK(j_throwable_class(s2, root).as.ptr == c2.as.ptr);
    CHECK(j_throwable_message(s2, root).as.ptr == m2.as.ptr);
    CHECK(j_throwable_cause(s2, root).tag == JV_NULL);
    CHECK(strcmp(j_string_data(s2, j_throwable_message(s2, root)), "churn") == 0);
    j_root_restore(s2, mark);
    j_gc_collect(s2);
    CHECK(j_gc_object_count(s2) == jadeer_v3_interned_count(s2));

    j_rt_free(s2);
    j_rt_free(s);
    printf("throwable_model: OK\n");
}

static void test_throwable_matches(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue a = mkclass(s, "A", j_value_null());
    JValue b = mkclass(s, "B", a);
    JValue c = mkclass(s, "C", b);
    JValue u = mkclass(s, "U", j_value_null());

    JValue tc = mkthrow(s, c, "c", j_value_null());
    JValue ta = mkthrow(s, a, "a", j_value_null());

    /* RN-D-P-03: self, ancestors, transitivity, unrelated and wildcard. */
    CHECK(j_throwable_matches(s, tc, c));
    CHECK(j_throwable_matches(s, tc, b));
    CHECK(j_throwable_matches(s, tc, a));
    CHECK(!j_throwable_matches(s, tc, u));
    CHECK(j_throwable_matches(s, tc, j_value_null()));
    CHECK(j_throwable_matches(s, ta, a));
    CHECK(!j_throwable_matches(s, ta, b));
    CHECK(!j_throwable_matches(s, ta, c));
    CHECK(!j_throwable_matches(s, ta, u));

    j_rt_free(s);
    printf("throwable_matches: OK\n");
}

static void test_throwable_value_interop(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue c = mkclass(s, "Err", j_value_null());
    JValue m = mkstr(s, "same");
    JValue t1 = j_throwable_new(s, c, m, j_value_null());
    JValue t2 = j_throwable_new(s, c, m, j_value_null());

    /* RN-D-P-04: containers and object fields treat a throwable as an
     * ordinary JV_OBJECT value. */
    JValue arr = j_array_new(s);
    j_array_push(s, arr, t1);
    CHECK(j_array_len(s, arr) == 1);
    CHECK(j_array_get(s, arr, 0).as.ptr == t1.as.ptr);

    JValue items[2];
    items[0] = t1;
    items[1] = t2;
    JValue tup = j_tuple_new(s, items, 2);
    CHECK(j_tuple_len(s, tup) == 2);
    CHECK(j_tuple_get(s, tup, 0).as.ptr == t1.as.ptr);
    CHECK(j_tuple_get(s, tup, 1).as.ptr == t2.as.ptr);

    JValue fname = mkstr(s, "f");
    JValue obj = j_object_new(s, j_class_new(s, mkstr(s, "Holder"),
                                             j_value_null(), &fname, 1));
    j_object_set(s, obj, 0, t1);
    CHECK(j_object_get(s, obj, 0).as.ptr == t1.as.ptr);

    /* Constant pool slot + bytecode value round trip. */
    JValue k[1];
    k[0] = t1;
    uint32_t code[2] = {U(JO_LOAD_CONST, 0), U(JO_RET, 0)};
    JValue fn = mkfn(s, "ret-t", 0, 0, k, 1, code, 2);
    CHECK(j_vm_function_const_at(s, fn, 0).as.ptr == t1.as.ptr);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == t1.as.ptr);

    /* EQ is pointer identity; hash is unsupported; dict/set keys fail. */
    CHECK(j_value_equal(s, t1, t1));
    CHECK(!j_value_equal(s, t1, t2));
    uint64_t h = 0;
    CHECK(!j_value_hash(s, t1, &h));

    JValue dict = j_dict_new(s);
    bool inserted = false;
    CHECK(j_dict_put(s, dict, t1, j_value_bool(true), &inserted) ==
          JR_ERR_UNHASHABLE);
    CHECK(!inserted);
    CHECK(j_dict_len(s, dict) == 0);
    JValue set = j_set_new(s);
    CHECK(j_set_add(s, set, t1, &inserted) == JR_ERR_UNHASHABLE);
    CHECK(!inserted);
    CHECK(j_set_len(s, set) == 0);

    j_rt_free(s);
    printf("throwable_value_interop: OK\n");
}

/* ---- Table construction, validation and basic dispatch ---- */

/* Build a function whose try body is LOAD_CONST throw_const; THROW. Each
 * generated handler returns its marker constant. proto[i].handler encodes the
 * marker constant index and is remapped to the generated handler unit. */
static JValue build_dispatch_fn(JState* s, const char* name,
                                const JValue* k, size_t nk,
                                uint32_t throw_const,
                                const JVmExEntry* proto, size_t ne) {
    uint32_t code[64];
    size_t n = 0;
    code[n++] = U(JO_LOAD_CONST, throw_const);
    code[n++] = U(JO_THROW, 0);
    code[n++] = U(JO_LOAD_NULL, 0);
    code[n++] = U(JO_RET, 0);
    JVmExEntry entries[16];
    CHECK(ne <= 16);
    for (size_t i = 0; i < ne; ++i) {
        entries[i] = proto[i];
        entries[i].handler = (uint32_t)n;
        code[n++] = U(JO_LOAD_CONST, proto[i].handler);
        code[n++] = U(JO_RET, 0);
    }
    CHECK(n <= 64);
    JValue fn = mkfn(s, name, 0, 0, k, nk, code, n);
    j_vm_function_set_ex_table(s, fn, entries, ne);
    return fn;
}

static void test_validation_extensions(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* RN-D-N-03: V1/V2. */
    {
        uint32_t bad[1] = {U((JOp)0x4F, 0)};
        JValue fn = mkfn(s, "reserved", 0, 0, NULL, 0, bad, 1);
        uint32_t lines[1] = {7};
        j_vm_function_set_line_table(s, fn, lines);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
        CHECK(!j_vm_function_is_validated(s, fn));
        check_error(s, JR_ERR_BAD_ENCODING, fn, 0, 7);
    }
    {
        uint32_t bad[1] = {U(JO_AWAIT, 1)};
        JValue fn = mkfn(s, "await-arg", 0, 0, NULL, 0, bad, 1);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
        check_error(s, JR_ERR_BAD_ENCODING, fn, 0, 0);
    }
    {
        uint32_t bad[1] = {U(JO_THROW, 1)};
        JValue fn = mkfn(s, "throw-arg", 0, 0, NULL, 0, bad, 1);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
        check_error(s, JR_ERR_BAD_ENCODING, fn, 0, 0);
        CHECK(!j_vm_function_is_validated(s, fn));
    }
    {
        /* Exceptions v1 errata E-05: JO_END_FINALLY may carry the finally
         * prologue address as a tag; 0 remains the legacy form. */
        uint32_t tagged[2] = {U(JO_END_FINALLY, 1), U(JO_RET, 0)};
        JValue fn = mkfn(s, "endf-tag-ok", 0, 0, NULL, 0, tagged, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        CHECK(j_vm_function_is_validated(s, fn));
    }
    {
        uint32_t good[2] = {U(JO_THROW, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "throw-ok", 0, 0, NULL, 0, good, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        CHECK(j_vm_function_is_validated(s, fn));
    }
    {
        uint32_t good[2] = {U(JO_END_FINALLY, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "endf-ok", 0, 0, NULL, 0, good, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        CHECK(j_vm_function_is_validated(s, fn));
    }

    /* RN-D-P-06: copy semantics, empty table form, validation cache. */
    {
        uint32_t code[3] = {U(JO_LOAD_TRUE, 0), U(JO_RET, 0), U(JO_NOP, 0)};
        JValue fn = mkfn(s, "copy", 0, 0, NULL, 0, code, 3);
        JVmExEntry local[1];
        local[0] = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, local, 1);
        /* Corrupt the caller's buffer: the function owns a private copy. */
        local[0].start = 9;
        local[0].end = 9;
        local[0].kind = 7;
        local[0].cls_const = 5;
        CHECK(j_vm_validate(s, fn) == JR_OK);
        CHECK(j_vm_function_is_validated(s, fn));
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    }
    {
        uint32_t code[2] = {U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "empty-table", 0, 0, NULL, 0, code, 2);
        j_vm_function_set_ex_table(s, fn, NULL, 0);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        CHECK(j_vm_function_is_validated(s, fn));
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b);
    }
    {
        /* Valid EXCEPT with a class slot and with a JV_NULL wildcard. */
        JValue cls = mkclass(s, "E", j_value_null());
        JValue k[1];
        k[0] = cls;
        uint32_t code[2] = {U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "ex-class", 0, 0, k, 1, code, 2);
        JVmExEntry e = mke(0, 1, 1, JVX_EXCEPT, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        CHECK(j_vm_function_is_validated(s, fn));

        JValue kn[1];
        kn[0] = j_value_null();
        JValue fn2 = mkfn(s, "ex-null", 0, 0, kn, 1, code, 2);
        j_vm_function_set_ex_table(s, fn2, &e, 1);
        CHECK(j_vm_validate(s, fn2) == JR_OK);
    }

    j_rt_free(s);
    printf("validation_extensions: OK\n");
}

static void test_table_validation_negative(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    uint32_t code1[1] = {U(JO_RET, 0)};
    uint32_t code2[2] = {U(JO_NOP, 0), U(JO_RET, 0)};
    uint32_t lines[2] = {91, 92};
    JValue floatc[2];
    floatc[0] = j_value_float(1.0);
    floatc[1] = j_value_null();
    JValue nullc[2];
    nullc[0] = j_value_null();
    nullc[1] = j_value_null();

    /* Each case builds its own state so that the last_error checks are
     * isolated and the "not registered" check is meaningful. */
    struct Case {
        const char* name;
        const uint32_t* code;
        size_t code_len;
        const JValue* k;
        size_t nk;
        JVmExEntry e;
    };
    JValue emptyk[1];
    emptyk[0] = j_value_null();
    struct Case cases[9];
    size_t nc = 0;
    cases[nc].name = "kind"; cases[nc].code = code1; cases[nc].code_len = 1;
    cases[nc].k = emptyk; cases[nc].nk = 1;
    cases[nc].e = mke(0, 1, 0, 2, 0); nc++;
    cases[nc].name = "start-eq-end"; cases[nc].code = code2; cases[nc].code_len = 2;
    cases[nc].k = emptyk; cases[nc].nk = 1;
    cases[nc].e = mke(1, 1, 0, JVX_FINALLY, 0); nc++;
    cases[nc].name = "end-past-code"; cases[nc].code = code1; cases[nc].code_len = 1;
    cases[nc].k = emptyk; cases[nc].nk = 1;
    cases[nc].e = mke(0, 2, 0, JVX_FINALLY, 0); nc++;
    cases[nc].name = "handler-past-code"; cases[nc].code = code1; cases[nc].code_len = 1;
    cases[nc].k = emptyk; cases[nc].nk = 1;
    cases[nc].e = mke(0, 1, 1, JVX_FINALLY, 0); nc++;
    cases[nc].name = "cls-oob"; cases[nc].code = code1; cases[nc].code_len = 1;
    cases[nc].k = emptyk; cases[nc].nk = 1;
    cases[nc].e = mke(0, 1, 0, JVX_EXCEPT, 1); nc++;
    cases[nc].name = "cls-float"; cases[nc].code = code1; cases[nc].code_len = 1;
    cases[nc].k = floatc; cases[nc].nk = 2;
    cases[nc].e = mke(0, 1, 0, JVX_EXCEPT, 0); nc++;
    cases[nc].name = "finally-cls-nonzero"; cases[nc].code = code1; cases[nc].code_len = 1;
    cases[nc].k = nullc; cases[nc].nk = 2;
    cases[nc].e = mke(0, 1, 0, JVX_FINALLY, 1); nc++;
    cases[nc].name = "except-bool"; cases[nc].code = code1; cases[nc].code_len = 1;
    cases[nc].k = floatc; cases[nc].nk = 2;
    cases[nc].e = mke(0, 1, 0, JVX_EXCEPT, 0); nc++;
    cases[nc].name = "start-gt-end"; cases[nc].code = code2; cases[nc].code_len = 2;
    cases[nc].k = emptyk; cases[nc].nk = 1;
    cases[nc].e = mke(2, 1, 0, JVX_FINALLY, 0); nc++;
    CHECK(nc == 9);

    for (size_t i = 0; i < nc; ++i) {
        JValue fn = mkfn(s, cases[i].name, 0, 0, cases[i].k, cases[i].nk,
                         cases[i].code, cases[i].code_len);
        j_vm_function_set_line_table(s, fn, lines);
        j_vm_function_set_ex_table(s, fn, &cases[i].e, 1);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
        check_error(s, JR_ERR_BAD_ENCODING, fn, 0, 0);
        CHECK(!j_vm_function_is_validated(s, fn));
        /* add_function validates before insertion: the function is rejected
         * and the module keeps its previous function count. */
        JValue m = j_vm_module_new(s, mkstr(s, "mod"));
        CHECK(j_vm_module_add_function(s, m, fn) == JR_ERR_BAD_ENCODING);
        CHECK(j_vm_module_function_count(s, m) == 0);
        CHECK(!j_vm_function_is_validated(s, fn));
        check_error(s, JR_ERR_BAD_ENCODING, fn, 0, 0);
    }

    /* First invalid table entry is reported (order matters). */
    {
        JValue k[2];
        k[0] = j_value_null();
        k[1] = j_value_null();
        JValue fn = mkfn(s, "two-bad", 0, 0, k, 2, code2, 2);
        JVmExEntry es[2];
        es[0] = mke(0, 1, 0, JVX_FINALLY, 0);
        es[1] = mke(0, 1, 0, JVX_FINALLY, 1);
        j_vm_function_set_ex_table(s, fn, es, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
        check_error(s, JR_ERR_BAD_ENCODING, fn, 0, 0);
    }

    j_rt_free(s);
    printf("table_validation_negative: OK\n");
}

static void test_basic_catch(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue cls = mkclass(s, "Err", j_value_null());
    JValue tv = mkthrow(s, cls, "basic", j_value_null());
    JValue k[2];
    k[0] = tv;
    k[1] = j_value_null();

    /* RN-D-P-07: a residue operand is cleared before the handler sees only
     * the exception; handler stores and returns the same handle and then
     * continues normally to RET. */
    {
        uint32_t code[10];
        code[0] = U(JO_LOAD_TRUE, 0);   /* residue below the throwable */
        code[1] = U(JO_LOAD_CONST, 0);  /* throwable */
        code[2] = U(JO_THROW, 0);
        code[3] = U(JO_LOAD_NULL, 0);
        code[4] = U(JO_RET, 0);
        code[5] = U(JO_STORE_LOCAL, 0);
        code[6] = U(JO_LOAD_LOCAL, 0);
        code[7] = U(JO_POP, 0);
        code[8] = U(JO_LOAD_TRUE, 0);
        code[9] = U(JO_RET, 0);
        JValue fn = mkfn(s, "basic-catch", 0, 1, k, 2, code, 10);
        JVmExEntry e = mke(0, 3, 5, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b);
        check_vm_idle(s);
        /* A second run behaves identically (state was fully reset). */
        out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b);
        check_vm_idle(s);
    }
    {
        /* Same window, handler starts with POP: the exception handle is the
         * only operand, so the second POP must underflow. If a residue had
         * survived it would hide the underflow. */
        uint32_t code[9];
        code[0] = U(JO_LOAD_TRUE, 0);
        code[1] = U(JO_LOAD_CONST, 0);
        code[2] = U(JO_THROW, 0);
        code[3] = U(JO_LOAD_NULL, 0);
        code[4] = U(JO_RET, 0);
        code[5] = U(JO_POP, 0);
        code[6] = U(JO_POP, 0);
        code[7] = U(JO_LOAD_NULL, 0);
        code[8] = U(JO_RET, 0);
        JValue fn = mkfn(s, "residue-cleared", 0, 0, k, 2, code, 9);
        JVmExEntry e = mke(0, 3, 5, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = mkstr(s, "untouched");
        JValue sentinel = out;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 6, 0);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
    }
    {
        /* A handler that simply leaves the consumed handle on top and RETs
         * returns the identical object. */
        uint32_t code[5] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                            U(JO_LOAD_NULL, 0), U(JO_RET, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "id-catch", 0, 0, k, 2, code, 5);
        JVmExEntry e = mke(0, 2, 4, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
    }

    j_rt_free(s);
    printf("basic_catch: OK\n");
}

static void test_multi_branch_and_wildcard(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue ca = mkclass(s, "A", j_value_null());
    JValue cb = mkclass(s, "B", ca);
    JValue cu = mkclass(s, "U", j_value_null());
    JValue tb = mkthrow(s, cb, "is-b", j_value_null());
    JValue tu = mkthrow(s, cu, "is-u", j_value_null());
    JValue ta = mkthrow(s, ca, "is-a", j_value_null());

    JValue k[12];
    k[0] = tb;
    k[1] = ca;
    k[2] = cu;
    k[3] = cb;
    k[4] = tu;
    k[5] = mkstr(s, "A");
    k[6] = mkstr(s, "B");
    k[7] = mkstr(s, "U");
    k[8] = mkstr(s, "W");
    k[9] = ta;
    k[10] = j_value_null();
    k[11] = mkstr(s, "B2");

    /* Two matching classes: the earlier table entry wins. */
    {
        JVmExEntry es[2];
        es[0] = mke(0, 2, 5, JVX_EXCEPT, 1); /* class A -> "A" */
        es[1] = mke(0, 2, 6, JVX_EXCEPT, 3); /* class B -> "B" */
        JValue fn = build_dispatch_fn(s, "order-ab", k, 12, 0, es, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && strcmp(j_string_data(s, out), "A") == 0);
    }
    /* Reversing the same two entries changes the winner. */
    {
        JVmExEntry es[2];
        es[0] = mke(0, 2, 6, JVX_EXCEPT, 3);
        es[1] = mke(0, 2, 5, JVX_EXCEPT, 1);
        JValue fn = build_dispatch_fn(s, "order-ba", k, 12, 0, es, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && strcmp(j_string_data(s, out), "B") == 0);
    }
    /* Same class twice: the first entry wins. */
    {
        JVmExEntry es[2];
        es[0] = mke(0, 2, 5, JVX_EXCEPT, 3);  /* "A" marker */
        es[1] = mke(0, 2, 6, JVX_EXCEPT, 3);  /* "B" marker */
        JValue fn = build_dispatch_fn(s, "same-class", k, 12, 0, es, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && strcmp(j_string_data(s, out), "A") == 0);
    }
    /* A base-class entry catches a subclass instance (B is an A). */
    {
        JVmExEntry es[1];
        es[0] = mke(0, 2, 5, JVX_EXCEPT, 1);
        JValue fn = build_dispatch_fn(s, "base-catches-sub", k, 12, 0, es, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && strcmp(j_string_data(s, out), "A") == 0);
    }
    /* Unrelated class entry does not match; the following wildcard does. */
    {
        JVmExEntry es[2];
        es[0] = mke(0, 2, 6, JVX_EXCEPT, 3);  /* class B -> "B" */
        es[1] = mke(0, 2, 8, JVX_EXCEPT, 10); /* JV_NULL wildcard -> "W" */
        JValue fn = build_dispatch_fn(s, "wild-fallback", k, 12, 4, es, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && strcmp(j_string_data(s, out), "W") == 0);
    }
    /* Specific entry before the wildcard wins for a matching instance. */
    {
        JVmExEntry es[2];
        es[0] = mke(0, 2, 6, JVX_EXCEPT, 3);  /* class B -> "B" */
        es[1] = mke(0, 2, 8, JVX_EXCEPT, 10); /* wildcard -> "W" */
        JValue fn = build_dispatch_fn(s, "specific-before-wild", k, 12, 0, es, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && strcmp(j_string_data(s, out), "B") == 0);
    }
    /* A wildcard alone catches any class, and matches agrees with dispatch. */
    {
        JVmExEntry es[1];
        es[0] = mke(0, 2, 7, JVX_EXCEPT, 10);
        JValue fn = build_dispatch_fn(s, "wild-only", k, 12, 9, es, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && strcmp(j_string_data(s, out), "U") == 0);
        CHECK(j_throwable_matches(s, ta, j_value_null()));
        CHECK(!j_throwable_matches(s, ta, cb));
    }

    j_rt_free(s);
    printf("multi_branch_and_wildcard: OK\n");
}

/* ---- Native callbacks used by several tests ---- */

static int g_probe_hits;
static char g_seq[16];
static size_t g_seq_len;

static JResult native_probe(JState* s, const JValue* args, size_t argc,
                            JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    g_probe_hits++;
    *out = j_value_null();
    return JR_OK;
}

static JResult native_seq1(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    if (g_seq_len < sizeof g_seq - 1) g_seq[g_seq_len++] = '1';
    g_seq[g_seq_len] = '\0';
    *out = j_value_null();
    return JR_OK;
}

static JResult native_seq2(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    if (g_seq_len < sizeof g_seq - 1) g_seq[g_seq_len++] = '2';
    g_seq[g_seq_len] = '\0';
    *out = j_value_null();
    return JR_OK;
}

static JResult native_ret_range(JState* s, const JValue* args, size_t argc,
                                JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    (void)out; /* must not be read on a non-THROWN failure */
    return JR_ERR_RANGE;
}

/* ---- Cross-frame catch and rethrow ---- */

static void test_cross_frame_and_rethrow(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue cls = mkclass(s, "C", j_value_null());
    JValue base = mkthrow(s, cls, "root-cause", j_value_null());
    JValue tv = mkthrow(s, cls, "cross", base);

    /* RN-D-P-08: callee throws; caller catches at its CALL unit. */
    JValue kc[1];
    kc[0] = tv;
    uint32_t ccode[4] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                         U(JO_LOAD_NULL, 0), U(JO_RET, 0)};
    JValue callee = mkfn(s, "callee-throws", 0, 0, kc, 1, ccode, 4);
    {
        JValue k[4];
        k[0] = callee;
        k[1] = mkstr(s, "keep");
        k[2] = tv;
        k[3] = cls;
        uint32_t code[7] = {
            U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_LOAD_NULL, 0),
            U(JO_RET, 0), U(JO_STORE_LOCAL, 1), U(JO_LOAD_LOCAL, 1),
            U(JO_RET, 0)};
        JValue caller = mkfn(s, "caller-id", 1, 2, k, 4, code, 7);
        JVmExEntry e = mke(0, 2, 4, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, caller, &e, 1);
        JValue args[1];
        args[0] = k[1];
        JValue out = j_value_null();
        CHECK(j_vm_run(s, caller, args, 1, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        check_vm_idle(s);
    }
    {
        /* Caller local 0 must survive the unwinding of the callee frame, and
         * the exception must be the identical handle. */
        JValue k[4];
        k[0] = callee;
        k[1] = mkstr(s, "keep");
        k[2] = tv;
        k[3] = cls;
        uint32_t code[17];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_LOAD_NULL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_STORE_LOCAL, 1);
        code[5] = U(JO_LOAD_LOCAL, 0);
        code[6] = U(JO_LOAD_CONST, 1);
        code[7] = U(JO_EQ, 0);
        code[8] = U(JO_JUMP_IF_FALSE, 15);
        code[9] = U(JO_LOAD_LOCAL, 1);
        code[10] = U(JO_LOAD_CONST, 2);
        code[11] = U(JO_EQ, 0);
        code[12] = U(JO_JUMP_IF_FALSE, 15);
        code[13] = U(JO_LOAD_TRUE, 0);
        code[14] = U(JO_RET, 0);
        code[15] = U(JO_LOAD_FALSE, 0);
        code[16] = U(JO_RET, 0);
        JValue caller = mkfn(s, "caller-check", 1, 2, k, 4, code, 17);
        JVmExEntry e = mke(0, 2, 4, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, caller, &e, 1);
        JValue args[1];
        args[0] = k[1];
        JValue out = j_value_null();
        CHECK(j_vm_run(s, caller, args, 1, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b);
    }

    /* RN-D-P-11: rethrow inside a callee is caught by the caller with the
     * same identity, class, message and cause. */
    {
        JValue ki[2];
        ki[0] = tv;
        ki[1] = cls;
        uint32_t icode[9];
        icode[0] = U(JO_LOAD_CONST, 0);
        icode[1] = U(JO_THROW, 0);
        icode[2] = U(JO_LOAD_NULL, 0);
        icode[3] = U(JO_RET, 0);
        icode[4] = U(JO_STORE_LOCAL, 0);
        icode[5] = U(JO_LOAD_LOCAL, 0);
        icode[6] = U(JO_THROW, 0);
        icode[7] = U(JO_LOAD_NULL, 0);
        icode[8] = U(JO_RET, 0);
        JValue inner = mkfn(s, "rethrow-inner", 0, 1, ki, 2, icode, 9);
        JVmExEntry ie = mke(0, 2, 4, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, inner, &ie, 1);

        JValue ko[2];
        ko[0] = inner;
        ko[1] = cls;
        uint32_t ocode[7] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                             U(JO_LOAD_NULL, 0), U(JO_RET, 0),
                             U(JO_STORE_LOCAL, 0), U(JO_LOAD_LOCAL, 0),
                             U(JO_RET, 0)};
        JValue outer = mkfn(s, "rethrow-outer", 0, 1, ko, 2, ocode, 7);
        JVmExEntry oe = mke(0, 2, 4, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, outer, &oe, 1);

        JValue out = j_value_null();
        CHECK(j_vm_run(s, outer, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        CHECK(j_throwable_class(s, out).as.ptr == cls.as.ptr);
        CHECK(j_throwable_message(s, out).as.ptr ==
              j_throwable_message(s, tv).as.ptr);
        CHECK(j_string_len(s, j_throwable_message(s, out)) == 5);
        CHECK(j_throwable_cause(s, out).as.ptr == base.as.ptr);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("cross_frame_and_rethrow: OK\n");
}

static void test_uncaught_and_state_reset(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue cls = mkclass(s, "UErr", j_value_null());
    JValue tv = mkthrow(s, cls, "uncaught", j_value_null());
    JValue kc[1];
    kc[0] = tv;
    uint32_t ccode[3] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0), U(JO_RET, 0)};
    JValue cfn = mkfn(s, "thrower", 0, 0, kc, 1, ccode, 3);
    uint32_t lines[3] = {10, 42, 12};
    j_vm_function_set_line_table(s, cfn, lines);

    JValue kb[1];
    kb[0] = cfn;
    uint32_t bcode[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_RET, 0)};
    JValue bfn = mkfn(s, "middle", 0, 0, kb, 1, bcode, 3);
    JValue ka[1];
    ka[0] = bfn;
    uint32_t acode[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_RET, 0)};
    JValue afn = mkfn(s, "top", 0, 0, ka, 1, acode, 3);

    JValue sentinel = mkstr(s, "untouched");
    for (int repeat = 0; repeat < 2; ++repeat) {
        /* RN-D-P-12: three frames, no matching entry: uncaught returns the
         * exception in *out and the origin diagnostic of the THROW unit. */
        JValue out = sentinel;
        CHECK(j_vm_run(s, afn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        check_error(s, JR_ERR_UNCAUGHT, cfn, 1, 42);
        check_vm_idle(s);
    }

    /* A subsequent unrelated run works and reports success. */
    uint32_t good[2] = {U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
    JValue okfn = mkfn(s, "ok", 0, 0, NULL, 0, good, 2);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, okfn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b);
    check_error(s, JR_OK, j_value_null(), 0, 0);
    check_vm_idle(s);

    j_rt_free(s);
    printf("uncaught_and_state_reset: OK\n");
}

static void test_throw_non_throwable(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue sentinel = mkstr(s, "out-sentinel");
    JValue cls = mkclass(s, "Bad", j_value_null());
    JValue str = mkstr(s, "a-string");

    /* RN-D-P-13: non-throwable TOS is a VM internal BAD_TAG; neither a
     * FINALLY entry nor a wildcard EXCEPT entry is consulted. */
    for (int which = 0; which < 3; ++which) {
        JValue k[2];
        k[0] = j_value_null();
        k[1] = j_value_null();
        uint32_t code[4];
        if (which == 0) {
            k[0] = j_value_float(3.5);
            code[0] = U(JO_LOAD_CONST, 0);
        } else if (which == 1) {
            code[0] = U(JO_LOAD_NULL, 0);
        } else {
            k[0] = str;
            code[0] = U(JO_LOAD_CONST, 0);
        }
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_LOAD_TRUE, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = mkfn(s, "bad-throw", 0, 0, k, 2, code, 4);
        uint32_t lines[4] = {0, 51, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry es[2];
        es[0] = mke(0, 2, 2, JVX_FINALLY, 0);
        es[1] = mke(0, 2, 2, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, es, 2);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 1, 51);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
    }
    (void)cls;

    j_rt_free(s);
    printf("throw_non_throwable: OK\n");
}

/* ---- Step budgets ---- */

static void test_step_accounting(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue cls = mkclass(s, "StepErr", j_value_null());
    JValue tv = mkthrow(s, cls, "steps", j_value_null());
    JValue k[2];
    k[0] = tv;
    k[1] = j_value_null();

    /* RN-D-P-14 / RN-D-P-28: LOAD_CONST (1), THROW (2), handler RET (3).
     * Budget 1 stops before THROW; budget 2 completes the whole dispatch
     * and fails only at the handler's first unit; budget 3 succeeds. */
    {
        uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                            U(JO_RET, 0)};
        JValue fn = mkfn(s, "step-catch", 0, 0, k, 2, code, 3);
        uint32_t lines[3] = {10, 11, 12};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 2, 2, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);

        JValue out = j_value_null();
        j_vm_set_limits(s, 1, 0, 0);
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 1, 11);
        CHECK(out.tag == JV_NULL);
        check_vm_idle(s);

        out = j_value_null();
        j_vm_set_limits(s, 2, 0, 0);
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 2, 12);
        CHECK(out.tag == JV_NULL);
        check_vm_idle(s);

        out = j_value_null();
        j_vm_set_limits(s, 3, 0, 0);
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        check_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* Cross-frame: LOAD_CONST, CALL, callee LOAD_CONST, THROW, handler RET
     * are exactly five steps; the walk itself charges nothing. */
    {
        JValue kc[1];
        kc[0] = tv;
        uint32_t ccode[3] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                             U(JO_RET, 0)};
        JValue callee = mkfn(s, "step-callee", 0, 0, kc, 1, ccode, 3);
        JValue km[2];
        km[0] = callee;
        km[1] = j_value_null();
        uint32_t mcode[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                             U(JO_RET, 0)};
        JValue mainfn = mkfn(s, "step-main", 0, 0, km, 2, mcode, 3);
        uint32_t lines[3] = {20, 21, 22};
        j_vm_function_set_line_table(s, mainfn, lines);
        JVmExEntry e = mke(0, 2, 2, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, mainfn, &e, 1);

        JValue out = j_value_null();
        j_vm_set_limits(s, 4, 0, 0);
        CHECK(j_vm_run(s, mainfn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        check_error(s, JR_ERR_STEP_LIMIT, mainfn, 2, 22);
        check_vm_idle(s);

        out = j_value_null();
        j_vm_set_limits(s, 5, 0, 0);
        CHECK(j_vm_run(s, mainfn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        check_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* THROW, END_FINALLY and the resumed EXCEPT handler RET: exactly four
     * steps for LOAD_CONST, THROW, END_FINALLY, RET. */
    {
        uint32_t code[5];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_END_FINALLY, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_RET, 0);
        JValue fn = mkfn(s, "step-finally", 0, 0, k, 2, code, 5);
        uint32_t lines[5] = {30, 31, 32, 33, 34};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry es[2];
        es[0] = mke(0, 2, 2, JVX_FINALLY, 0);
        es[1] = mke(0, 2, 4, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, es, 2);

        JValue out = j_value_null();
        j_vm_set_limits(s, 2, 0, 0);
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 2, 32);
        check_vm_idle(s);

        out = j_value_null();
        j_vm_set_limits(s, 3, 0, 0);
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 4, 34);
        check_vm_idle(s);

        out = j_value_null();
        j_vm_set_limits(s, 4, 0, 0);
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        check_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }

    j_rt_free(s);
    printf("step_accounting: OK\n");
}

/* ---- finally control flow ---- */

static void test_finally_throw_path(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue cls = mkclass(s, "FinErr", j_value_null());
    JValue tv = mkthrow(s, cls, "finally", j_value_null());
    JValue k[2];
    k[0] = tv;
    k[1] = cls;

    /* RN-D-P-15: throw -> finally body (local flag) -> END_FINALLY ->
     * outer EXCEPT catches the identical handle. */
    {
        uint32_t code[18];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_JUMP, 4);
        code[3] = U(JO_NOP, 0);
        code[4] = U(JO_LOAD_TRUE, 0);
        code[5] = U(JO_STORE_LOCAL, 0);
        code[6] = U(JO_END_FINALLY, 0);
        code[7] = U(JO_LOAD_FALSE, 0);
        code[8] = U(JO_RET, 0);
        code[9] = U(JO_STORE_LOCAL, 1);
        code[10] = U(JO_LOAD_LOCAL, 0);
        code[11] = U(JO_JUMP_IF_FALSE, 16);
        code[12] = U(JO_LOAD_LOCAL, 1);
        code[13] = U(JO_LOAD_CONST, 0);
        code[14] = U(JO_EQ, 0);
        code[15] = U(JO_RET, 0);
        code[16] = U(JO_LOAD_FALSE, 0);
        code[17] = U(JO_RET, 0);
        JValue fn = mkfn(s, "finally-throw", 0, 2, k, 2, code, 18);
        JVmExEntry es[2];
        es[0] = mke(0, 3, 4, JVX_FINALLY, 0);
        es[1] = mke(0, 3, 9, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, es, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b);
        check_vm_idle(s);
    }
    {
        /* The finally body enters with an empty operand area: a leading POP
         * must underflow. If the pending exception were visible on the
         * operand stack the POP would succeed. */
        uint32_t code[9];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_LOAD_NULL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_POP, 0);
        code[5] = U(JO_LOAD_TRUE, 0);
        code[6] = U(JO_POP, 0);
        code[7] = U(JO_LOAD_NULL, 0);
        code[8] = U(JO_RET, 0);
        JValue fn = mkfn(s, "finally-empty-operands", 0, 0, k, 2, code, 9);
        JVmExEntry e = mke(0, 3, 4, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 4, 0);
        CHECK(out.tag == JV_NULL);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("finally_throw_path: OK\n");
}

static void test_finally_normal_path(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* RN-D-P-17 / RN-D-P-22: the normal exit protocol jumps into the finally
     * body; END_FINALLY falls through; the toggle makes "run exactly once"
     * observable. */
    uint32_t code[13];
    code[0] = U(JO_LOAD_FALSE, 0);
    code[1] = U(JO_STORE_LOCAL, 1);
    code[2] = U(JO_LOAD_TRUE, 0);
    code[3] = U(JO_STORE_LOCAL, 0);
    code[4] = U(JO_JUMP, 7);
    code[5] = U(JO_NOP, 0);
    code[6] = U(JO_NOP, 0);
    code[7] = U(JO_LOAD_LOCAL, 1);
    code[8] = U(JO_NOT, 0);
    code[9] = U(JO_STORE_LOCAL, 1);
    code[10] = U(JO_END_FINALLY, 0);
    code[11] = U(JO_LOAD_LOCAL, 1);
    code[12] = U(JO_RET, 0);
    JValue fn = mkfn(s, "finally-normal", 0, 2, NULL, 0, code, 13);
    JVmExEntry e = mke(0, 5, 7, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn, &e, 1);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b);
    check_vm_idle(s);

    /* RN-D-P-22: a JUMP across the window is not intercepted; the finally
     * flag stays false in the baseline variant and true in the routed one. */
    uint32_t base[11];
    uint32_t routed[11];
    for (size_t i = 0; i < 11; ++i) base[i] = routed[i] = U(JO_NOP, 0);
    base[0] = routed[0] = U(JO_LOAD_FALSE, 0);
    base[1] = routed[1] = U(JO_STORE_LOCAL, 0);
    base[2] = U(JO_JUMP, 9);
    routed[2] = U(JO_JUMP, 6);
    base[6] = routed[6] = U(JO_LOAD_TRUE, 0);
    base[7] = routed[7] = U(JO_STORE_LOCAL, 0);
    base[8] = routed[8] = U(JO_END_FINALLY, 0);
    base[9] = routed[9] = U(JO_LOAD_LOCAL, 0);
    base[10] = routed[10] = U(JO_RET, 0);
    JValue fb = mkfn(s, "jump-over-window", 0, 1, NULL, 0, base, 11);
    JValue fr = mkfn(s, "jump-routed", 0, 1, NULL, 0, routed, 11);
    JVmExEntry fe = mke(0, 6, 6, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fb, &fe, 1);
    j_vm_function_set_ex_table(s, fr, &fe, 1);
    out = j_value_null();
    CHECK(j_vm_run(s, fb, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && !out.as.b);
    out = j_value_null();
    CHECK(j_vm_run(s, fr, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b);
    check_vm_idle(s);

    j_rt_free(s);
    printf("finally_normal_path: OK\n");
}

static void test_finally_return_paths(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue cls = mkclass(s, "RetErr", j_value_null());
    JValue tv = mkthrow(s, cls, "retval", j_value_null());
    JValue probe = mknative(s, "probe", 0, native_probe);

    /* RN-D-P-18 / RN-D-P-23: RET inside the window is suspended; the finally
     * body runs; END_FINALLY completes the original return (entry *out). */
    {
        JValue k[2];
        k[0] = tv;
        k[1] = probe;
        uint32_t code[12];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_STORE_LOCAL, 0);
        code[2] = U(JO_LOAD_LOCAL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_LOAD_NULL, 0);
        code[5] = U(JO_RET, 0);
        code[6] = U(JO_LOAD_CONST, 1);
        code[7] = U(JO_CALL, 0);
        code[8] = U(JO_POP, 0);
        code[9] = U(JO_END_FINALLY, 0);
        code[10] = U(JO_LOAD_NULL, 0);
        code[11] = U(JO_RET, 0);
        JValue fn = mkfn(s, "return-through-finally", 0, 1, k, 2, code, 12);
        JVmExEntry e = mke(0, 6, 6, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        g_probe_hits = 0;
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        CHECK(g_probe_hits == 1);
        check_vm_idle(s);
    }

    /* RN-D-P-19: two FINALLY entries covering the same RET execute F1 then
     * F2 in table order, and the return completes exactly once. */
    {
        JValue f1 = mknative(s, "f1", 0, native_seq1);
        JValue f2 = mknative(s, "f2", 0, native_seq2);
        JValue k[3];
        k[0] = tv;
        k[1] = f1;
        k[2] = f2;
        uint32_t code[16];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_STORE_LOCAL, 0);
        code[2] = U(JO_LOAD_LOCAL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_LOAD_NULL, 0);
        code[5] = U(JO_RET, 0);
        code[6] = U(JO_LOAD_CONST, 1);
        code[7] = U(JO_CALL, 0);
        code[8] = U(JO_POP, 0);
        code[9] = U(JO_END_FINALLY, 0);
        code[10] = U(JO_LOAD_CONST, 2);
        code[11] = U(JO_CALL, 0);
        code[12] = U(JO_POP, 0);
        code[13] = U(JO_END_FINALLY, 0);
        code[14] = U(JO_LOAD_NULL, 0);
        code[15] = U(JO_RET, 0);
        JValue fn = mkfn(s, "double-finally-ret", 0, 1, k, 3, code, 16);
        JVmExEntry es[2];
        es[0] = mke(0, 6, 6, JVX_FINALLY, 0);
        es[1] = mke(0, 6, 10, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, es, 2);
        g_seq_len = 0;
        g_seq[0] = '\0';
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        CHECK(g_seq_len == 2 && strcmp(g_seq, "12") == 0);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("finally_return_paths: OK\n");
}

static void test_finally_overrides_and_supersede(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue cls = mkclass(s, "SupErr", j_value_null());
    JValue e1 = mkthrow(s, cls, "e1", j_value_null());
    JValue e2 = mkthrow(s, cls, "e2", j_value_null());
    JValue orig = mkstr(s, "original-return");
    JValue over1 = mkstr(s, "override-exception");
    JValue over2 = mkstr(s, "override-return");

    /* RN-D-P-20 (a): RET in the finally body swallows the pending exception
     * and returns the overriding value; the outer EXCEPT does not run. */
    {
        JValue k[3];
        k[0] = e1;
        k[1] = over1;
        k[2] = cls;
        uint32_t code[8];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_LOAD_NULL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_LOAD_CONST, 1);
        code[5] = U(JO_RET, 0);
        code[6] = U(JO_LOAD_FALSE, 0);
        code[7] = U(JO_RET, 0);
        JValue fn = mkfn(s, "finally-ret-swallow", 0, 0, k, 3, code, 8);
        JVmExEntry es[2];
        es[0] = mke(0, 2, 4, JVX_FINALLY, 0);
        es[1] = mke(0, 2, 6, JVX_EXCEPT, 2);
        j_vm_function_set_ex_table(s, fn, es, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && out.as.ptr == over1.as.ptr);
        CHECK(strcmp(j_string_data(s, out), "override-exception") == 0);
        check_vm_idle(s);
    }
    /* RN-D-P-20 (b): RET in the finally body overrides a pending return. */
    {
        JValue k[2];
        k[0] = orig;
        k[1] = over2;
        uint32_t code[10];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_STORE_LOCAL, 0);
        code[2] = U(JO_LOAD_LOCAL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_LOAD_NULL, 0);
        code[5] = U(JO_RET, 0);
        code[6] = U(JO_LOAD_CONST, 1);
        code[7] = U(JO_RET, 0);
        code[8] = U(JO_LOAD_NULL, 0);
        code[9] = U(JO_RET, 0);
        JValue fn = mkfn(s, "finally-ret-overrides-return", 0, 1, k, 2,
                         code, 10);
        JVmExEntry e = mke(0, 6, 6, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING && out.as.ptr == over2.as.ptr);
        CHECK(out.as.ptr != orig.as.ptr);
        check_vm_idle(s);
    }
    /* RN-D-P-21 (a): a new THROW in the finally body discards the suspended
     * return and is caught by the outer EXCEPT. */
    {
        JValue k[3];
        k[0] = orig;
        k[1] = e2;
        k[2] = cls;
        uint32_t code[13];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_STORE_LOCAL, 0);
        code[2] = U(JO_LOAD_LOCAL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_LOAD_NULL, 0);
        code[5] = U(JO_RET, 0);
        code[6] = U(JO_LOAD_CONST, 1);
        code[7] = U(JO_THROW, 0);
        code[8] = U(JO_LOAD_NULL, 0);
        code[9] = U(JO_RET, 0);
        code[10] = U(JO_STORE_LOCAL, 0);
        code[11] = U(JO_LOAD_LOCAL, 0);
        code[12] = U(JO_RET, 0);
        JValue fn = mkfn(s, "finally-throw-supersedes-ret", 0, 1, k, 3,
                         code, 13);
        JVmExEntry es[2];
        es[0] = mke(0, 6, 6, JVX_FINALLY, 0);
        es[1] = mke(0, 13, 10, JVX_EXCEPT, 2);
        j_vm_function_set_ex_table(s, fn, es, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == e2.as.ptr);
        CHECK(out.as.ptr != orig.as.ptr);
        check_vm_idle(s);
    }
    /* RN-D-P-21 (b): a new THROW in the finally body supersedes the pending
     * exception; the outer EXCEPT sees only the new identity. */
    {
        JValue k[3];
        k[0] = e1;
        k[1] = e2;
        k[2] = cls;
        uint32_t code[11];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_LOAD_NULL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_LOAD_CONST, 1);
        code[5] = U(JO_THROW, 0);
        code[6] = U(JO_LOAD_NULL, 0);
        code[7] = U(JO_RET, 0);
        code[8] = U(JO_STORE_LOCAL, 0);
        code[9] = U(JO_LOAD_LOCAL, 0);
        code[10] = U(JO_RET, 0);
        JValue fn = mkfn(s, "finally-throw-supersedes-ex", 0, 1, k, 3,
                         code, 11);
        JVmExEntry es[2];
        es[0] = mke(0, 2, 4, JVX_FINALLY, 0);
        es[1] = mke(0, 11, 8, JVX_EXCEPT, 2);
        j_vm_function_set_ex_table(s, fn, es, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == e2.as.ptr);
        check_vm_idle(s);
    }
    /* RN-D-P-21 (c): ancestor pending exception is not revived when a new
     * exception is thrown from a deeper frame called by the finally body. */
    {
        JValue kh[1];
        kh[0] = e2;
        uint32_t hcode[4] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                             U(JO_LOAD_NULL, 0), U(JO_RET, 0)};
        JValue helper = mkfn(s, "supersede-helper", 0, 0, kh, 1, hcode, 4);
        JValue k[3];
        k[0] = e1;
        k[1] = cls;
        k[2] = helper;
        uint32_t code[13];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_LOAD_NULL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_LOAD_CONST, 2);
        code[5] = U(JO_CALL, 0);
        code[6] = U(JO_POP, 0);
        code[7] = U(JO_END_FINALLY, 0);
        code[8] = U(JO_LOAD_NULL, 0);
        code[9] = U(JO_RET, 0);
        code[10] = U(JO_STORE_LOCAL, 0);
        code[11] = U(JO_LOAD_LOCAL, 0);
        code[12] = U(JO_RET, 0);
        JValue fn = mkfn(s, "ancestor-pending-not-revived", 0, 1, k, 3,
                         code, 13);
        JVmExEntry es[2];
        es[0] = mke(0, 2, 4, JVX_FINALLY, 0);
        es[1] = mke(0, 10, 10, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, es, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == e2.as.ptr);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("finally_overrides_and_supersede: OK\n");
}

static void test_implicit_end_and_traps(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue cls = mkclass(s, "TrapErr", j_value_null());
    JValue tv = mkthrow(s, cls, "trap", j_value_null());
    JValue probe = mknative(s, "probe", 0, native_probe);

    /* RN-D-P-23: a window may cover through code_len in the table, but the
     * implicit return unit (ip == code_len) never triggers FINALLY. */
    {
        JValue k[1];
        k[0] = probe;
        uint32_t code[8];
        code[0] = U(JO_JUMP, 4);
        code[1] = U(JO_LOAD_CONST, 0);
        code[2] = U(JO_CALL, 0);
        code[3] = U(JO_POP, 0);
        code[4] = U(JO_END_FINALLY, 0);
        code[5] = U(JO_NOP, 0);
        code[6] = U(JO_LOAD_TRUE, 0);
        code[7] = U(JO_POP, 0);
        JValue fn = mkfn(s, "implicit-end-no-finally", 0, 0, k, 1, code, 8);
        JVmExEntry e = mke(5, 8, 1, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        g_probe_hits = 0;
        JValue out = mkstr(s, "before");
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        CHECK(g_probe_hits == 0);
        check_vm_idle(s);
    }
    /* RN-D-P-23 trap: the finally body omits END_FINALLY and falls off the
     * function end. The pending exception is swallowed and JV_NULL is
     * returned; the later outer EXCEPT entry is never consulted. */
    {
        JValue k[3];
        k[0] = tv;
        k[1] = mkstr(s, "would-be-caught");
        k[2] = cls;
        uint32_t code[8];
        code[0] = U(JO_JUMP, 4);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_RET, 0);
        code[3] = U(JO_NOP, 0);
        code[4] = U(JO_LOAD_CONST, 0);
        code[5] = U(JO_THROW, 0);
        code[6] = U(JO_NOP, 0);
        code[7] = U(JO_NOP, 0);
        JValue fn = mkfn(s, "implicit-end-trap", 0, 0, k, 3, code, 8);
        JVmExEntry es[2];
        es[0] = mke(4, 6, 6, JVX_FINALLY, 0);
        es[1] = mke(4, 6, 1, JVX_EXCEPT, 2);
        j_vm_function_set_ex_table(s, fn, es, 2);
        JValue out = mkstr(s, "before");
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("implicit_end_and_traps: OK\n");
}

static void test_end_finally_resume_and_except_finally(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue cls = mkclass(s, "MixErr", j_value_null());
    JValue e1 = mkthrow(s, cls, "e1", j_value_null());
    JValue e2 = mkthrow(s, cls, "e2", j_value_null());
    JValue p1 = mknative(s, "p1", 0, native_seq1);
    JValue p2 = mknative(s, "p2", 0, native_seq2);
    JValue probe = mknative(s, "probe", 0, native_probe);

    /* RN-D-N-06: two FINALLY entries in the same window, ordered first to
     * last; each executes exactly once on the exception path. */
    {
        JValue k[4];
        k[0] = e1;
        k[1] = p1;
        k[2] = p2;
        k[3] = j_value_null();
        uint32_t code[13];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_LOAD_NULL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_LOAD_CONST, 1);
        code[5] = U(JO_CALL, 0);
        code[6] = U(JO_POP, 0);
        code[7] = U(JO_END_FINALLY, 0);
        code[8] = U(JO_LOAD_CONST, 2);
        code[9] = U(JO_CALL, 0);
        code[10] = U(JO_POP, 0);
        code[11] = U(JO_END_FINALLY, 0);
        code[12] = U(JO_RET, 0);
        JValue fn = mkfn(s, "two-finally-exception", 0, 0, k, 4, code, 13);
        JVmExEntry es[3];
        es[0] = mke(0, 2, 4, JVX_FINALLY, 0);
        es[1] = mke(0, 2, 8, JVX_FINALLY, 0);
        es[2] = mke(0, 2, 12, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, fn, es, 3);
        g_seq_len = 0;
        g_seq[0] = '\0';
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == e1.as.ptr);
        CHECK(g_seq_len == 2 && strcmp(g_seq, "12") == 0);
        check_vm_idle(s);
    }

    /* RN-D-P-25 (a): EXCEPT handler completes normally; authoring routes to
     * the finally body which runs exactly once before the after code. */
    {
        JValue k[4];
        k[0] = e1;
        k[1] = cls;
        k[2] = probe;
        k[3] = mkstr(s, "ok");
        uint32_t code[15];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_LOAD_NULL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_POP, 0);
        code[5] = U(JO_JUMP, 9);
        code[6] = U(JO_NOP, 0);
        code[7] = U(JO_NOP, 0);
        code[8] = U(JO_NOP, 0);
        code[9] = U(JO_LOAD_CONST, 2);
        code[10] = U(JO_CALL, 0);
        code[11] = U(JO_POP, 0);
        code[12] = U(JO_END_FINALLY, 0);
        code[13] = U(JO_LOAD_CONST, 3);
        code[14] = U(JO_RET, 0);
        JValue fn = mkfn(s, "except-then-finally", 0, 0, k, 4, code, 15);
        JVmExEntry es[2];
        es[0] = mke(0, 2, 4, JVX_EXCEPT, 1);
        es[1] = mke(0, 9, 9, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, es, 2);
        g_probe_hits = 0;
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_STRING &&
              strcmp(j_string_data(s, out), "ok") == 0);
        CHECK(g_probe_hits == 1);
        check_vm_idle(s);
    }

    /* RN-D-P-25 (b): handler throws a new exception; the outer finally body
     * runs with the new pending exception and the old one is discarded. */
    {
        JValue k[4];
        k[0] = e1;
        k[1] = cls;
        k[2] = e2;
        k[3] = probe;
        uint32_t code[16];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_THROW, 0);
        code[2] = U(JO_LOAD_NULL, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_LOAD_CONST, 2);
        code[5] = U(JO_THROW, 0);
        code[6] = U(JO_LOAD_NULL, 0);
        code[7] = U(JO_RET, 0);
        code[8] = U(JO_NOP, 0);
        code[9] = U(JO_NOP, 0);
        code[10] = U(JO_LOAD_CONST, 3);
        code[11] = U(JO_CALL, 0);
        code[12] = U(JO_POP, 0);
        code[13] = U(JO_END_FINALLY, 0);
        code[14] = U(JO_NOP, 0);
        code[15] = U(JO_RET, 0);
        JValue fn = mkfn(s, "except-throws-outer-finally", 0, 0, k, 4,
                         code, 16);
        JVmExEntry es[3];
        es[0] = mke(0, 2, 4, JVX_EXCEPT, 1);
        es[1] = mke(0, 10, 10, JVX_FINALLY, 0);
        es[2] = mke(0, 15, 15, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, es, 3);
        g_probe_hits = 0;
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == e2.as.ptr);
        CHECK(out.as.ptr != e1.as.ptr);
        CHECK(g_probe_hits == 1);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("end_finally_resume_and_except_finally: OK\n");
}

/* ---- Native bridge and channel boundaries ---- */

static JValue g_bridge_cls;
static JValue g_bridge_made;

static JValue callback_make_throwable(JState* s, const char* msg) {
    JValue m = mkstr(s, msg);
    JValue t = j_throwable_new(s, g_bridge_cls, m, j_value_null());
    g_bridge_made = t;
    return t;
}

static JResult native_throw_bridge(JState* s, const JValue* args, size_t argc,
                                   JValue* out) {
    (void)args;
    (void)argc;
    *out = callback_make_throwable(s, "from-bridge");
    return JR_ERR_THROWN;
}

static JResult native_make_throwable(JState* s, const JValue* args,
                                     size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    *out = callback_make_throwable(s, "fresh-value");
    return JR_OK;
}

static JResult native_probe_alloc(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    JValue garbage;
    CHECK(j_string_new(s, "alloc-in-finally", 16, &garbage) == JR_OK);
    (void)garbage;
    g_probe_hits++;
    *out = j_value_null();
    return JR_OK;
}

static JResult native_throw_null(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    (void)out; /* leaves *out at the pre-initialized JV_NULL */
    return JR_ERR_THROWN;
}

static JResult native_throw_float(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_float(1.5);
    return JR_ERR_THROWN;
}

static JResult native_narrow_throw(JState* s, const JValue* args, size_t argc,
                                   JValue* out) {
    (void)args;
    (void)argc;
    /* Narrow the persistent slot limit to the entry frame body (1 slot):
     * the EXCEPT consume push one slot above it must overflow. */
    j_vm_set_limits(s, 0, 0, 1);
    *out = callback_make_throwable(s, "narrow");
    return JR_ERR_THROWN;
}

static void test_bridge_success_uncaught_channel(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue cls = mkclass(s, "BridgeErr", j_value_null());
    j_root_push(s, &cls);
    g_bridge_cls = cls;

    JValue nf = mknative(s, "bridge-throw", 0, native_throw_bridge);

    /* RN-D-P-26: bridge throw is dispatched at the CALL unit and caught by
     * the caller's EXCEPT entry with the identical handle. */
    {
        JValue k[2];
        k[0] = nf;
        k[1] = j_value_null();
        uint32_t code[5] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                            U(JO_LOAD_TRUE, 0), U(JO_RET, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "bridge-catch", 0, 0, k, 2, code, 5);
        JVmExEntry e = mke(0, 2, 4, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        g_bridge_made = j_value_null();
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == g_bridge_made.as.ptr);
        CHECK(j_value_is_throwable(out));
        CHECK(j_throwable_class(s, out).as.ptr == cls.as.ptr);
        CHECK(strcmp(j_string_data(s, j_throwable_message(s, out)),
                     "from-bridge") == 0);
        check_vm_idle(s);
    }
    /* RN-D-P-27: uncaught bridge throw reports the CALL unit as origin. */
    {
        JValue k[1];
        k[0] = nf;
        uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "bridge-uncaught", 0, 0, k, 1, code, 3);
        uint32_t lines[3] = {10, 55, 12};
        j_vm_function_set_line_table(s, fn, lines);
        g_bridge_made = j_value_null();
        JValue out = mkstr(s, "sentinel");
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == g_bridge_made.as.ptr);
        check_error(s, JR_ERR_UNCAUGHT, fn, 1, 55);
        check_vm_idle(s);
    }
    /* RN-D-P-29: outside a VM dispatch context, JR_ERR_THROWN is an ordinary
     * pass-through result of j_function_call / j_callable_call. */
    {
        JValue out = j_value_null();
        g_bridge_made = j_value_null();
        CHECK(j_function_call(s, nf, NULL, 0, &out) == JR_ERR_THROWN);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == g_bridge_made.as.ptr);

        JValue callable = j_callable_from_function(s, nf);
        JValue cout = j_value_null();
        g_bridge_made = j_value_null();
        CHECK(j_callable_call(s, callable, NULL, 0, &cout) == JR_ERR_THROWN);
        CHECK(cout.tag == JV_OBJECT && cout.as.ptr == g_bridge_made.as.ptr);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("bridge_success_uncaught_channel: OK\n");
}

static void test_bridge_protocol_violations(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue sentinel = mkstr(s, "sentinel-out");
    JValue nfs[2];
    nfs[0] = mknative(s, "throw-null", 0, native_throw_null);
    nfs[1] = mknative(s, "throw-float", 0, native_throw_float);

    /* RN-D-N-07: JR_ERR_THROWN with *out not a throwable is a VM internal
     * BAD_TAG, not a dispatch; handlers are not consulted and *out of the
     * run stays untouched. */
    for (int w = 0; w < 2; ++w) {
        JValue k[2];
        k[0] = nfs[w];
        k[1] = j_value_null();
        uint32_t code[4] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                            U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "bridge-bad-out", 0, 0, k, 2, code, 4);
        uint32_t lines[4] = {0, 66, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry es[2];
        es[0] = mke(0, 2, 2, JVX_FINALLY, 0);
        es[1] = mke(0, 2, 2, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, es, 2);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 1, 66);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("bridge_protocol_violations: OK\n");
}

/* ---- VM-0 internal errors never consult the table (RN-D-N-08) ---- */

static void test_internal_error_boundaries(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue sentinel = mkstr(s, "sentinel-out");

    /* ADD type error with a FINALLY window covering the ADD unit. */
    {
        uint32_t code[5] = {U(JO_LOAD_TRUE, 0), U(JO_LOAD_TRUE, 0),
                            U(JO_ADD, 0), U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "b-add", 0, 0, NULL, 0, code, 5);
        uint32_t lines[5] = {100, 101, 102, 103, 104};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 3, 3, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 102);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
    }
    /* CALL arity error at the covered CALL unit. */
    {
        uint32_t callee_code[2] = {U(JO_LOAD_LOCAL, 0), U(JO_RET, 0)};
        JValue callee = mkfn(s, "b-arity-callee", 1, 1, NULL, 0,
                             callee_code, 2);
        JValue k[1];
        k[0] = callee;
        uint32_t code[4] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                            U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "b-arity", 0, 0, k, 1, code, 4);
        uint32_t lines[4] = {0, 77, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
        check_error(s, JR_ERR_ARITY, fn, 1, 77);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
    }
    /* STEP_LIMIT at a covered unit. */
    {
        uint32_t code[5] = {U(JO_NOP, 0), U(JO_NOP, 0), U(JO_NOP, 0),
                            U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "b-steps", 0, 0, NULL, 0, code, 5);
        uint32_t lines[5] = {70, 71, 72, 73, 74};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 3, 3, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        j_vm_set_limits(s, 1, 0, 0);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 1, 71);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }
    /* Operand slot limit overflow at the covered push unit. */
    {
        uint32_t code[5] = {U(JO_LOAD_TRUE, 0), U(JO_LOAD_TRUE, 0),
                            U(JO_POP, 0), U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "b-slots", 0, 0, NULL, 0, code, 5);
        uint32_t lines[5] = {0, 81, 0, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 3, 3, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        j_vm_set_limits(s, 0, 0, 2);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 1, 81);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }
    /* Call-depth overflow at the covered CALL unit. */
    {
        uint32_t leaf_code[2] = {U(JO_LOAD_NULL, 0), U(JO_RET, 0)};
        JValue leaf = mkfn(s, "b-depth-leaf", 0, 0, NULL, 0, leaf_code, 2);
        JValue k[1];
        k[0] = leaf;
        uint32_t code[4] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                            U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "b-depth", 0, 0, k, 1, code, 4);
        uint32_t lines[4] = {0, 88, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        j_vm_set_limits(s, 0, 1, 0);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 1, 88);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
    }
    /* First-dispatch validation failure of an unvalidated callee. */
    {
        JValue kb[1];
        kb[0] = j_value_bool(true);
        uint32_t badcallee_code[2] = {U(JO_LOAD_CONST, 3), U(JO_RET, 0)};
        JValue badcallee = mkfn(s, "b-bad-callee", 0, 0, kb, 1,
                                badcallee_code, 2);
        JValue k[1];
        k[0] = badcallee;
        uint32_t code[4] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                            U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "b-first-validate", 0, 0, k, 1, code, 4);
        uint32_t lines[4] = {0, 66, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
        check_error(s, JR_ERR_BAD_ENCODING, fn, 1, 66);
        CHECK(!j_vm_function_is_validated(s, badcallee));
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
    }
    /* Native pass-through error JR_ERR_RANGE is not a language exception. */
    {
        JValue nf = mknative(s, "ret-range", 0, native_ret_range);
        JValue k[1];
        k[0] = nf;
        uint32_t code[4] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                            U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "b-native-range", 0, 0, k, 1, code, 4);
        uint32_t lines[4] = {0, 99, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_RANGE);
        check_error(s, JR_ERR_RANGE, fn, 1, 99);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("internal_error_boundaries: OK\n");
}

static void test_consume_time_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue sentinel = mkstr(s, "sentinel-out");

    /* RN-D-N-09: a native callback narrows max_stack_slots to the frame body
     * and throws: the EXCEPT consume push overflows with the dispatch-time
     * diagnostic {W.fn, scan_ip, line(scan_ip)}. */
    {
        size_t mark = j_root_mark(s);
        JValue cls = mkclass(s, "NarrowErr", j_value_null());
        j_root_push(s, &cls);
        g_bridge_cls = cls;
        JValue nf = mknative(s, "narrow-throw", 0, native_narrow_throw);
        JValue k[2];
        k[0] = nf;
        k[1] = j_value_null();
        uint32_t code[4] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                            U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "consume-overflow", 0, 0, k, 2, code, 4);
        uint32_t lines[4] = {0, 77, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 2, 2, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 1, 77);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
        j_vm_set_limits(s, 0, 0, 0);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }

    /* RN-D-N-11: validated table; the class slot is later replaced with a
     * float. Consumption re-checks the slot and reports BAD_ENCODING at the
     * covered THROW unit. */
    {
        JValue cls = mkclass(s, "RecheckErr", j_value_null());
        JValue tv = mkthrow(s, cls, "recheck", j_value_null());
        JValue k[2];
        k[0] = cls;
        k[1] = tv;
        uint32_t code[3] = {U(JO_LOAD_CONST, 1), U(JO_THROW, 0),
                            U(JO_RET, 0)};
        JValue fn = mkfn(s, "recheck-slot", 0, 0, k, 2, code, 3);
        uint32_t lines[3] = {0, 91, 92};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 2, 2, JVX_EXCEPT, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        CHECK(j_vm_function_is_validated(s, fn));
        j_vm_function_set_const(s, fn, 0, j_value_float(2.5));
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
        check_error(s, JR_ERR_BAD_ENCODING, fn, 1, 91);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("consume_time_errors: OK\n");
}

static void test_noncallable_throwable_values(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue sentinel = mkstr(s, "sentinel-out");
    JValue cls = mkclass(s, "ValErr", j_value_null());
    JValue tv = mkthrow(s, cls, "value", j_value_null());
    JValue k[2];
    k[0] = tv;
    k[1] = j_value_null();

    /* RN-D-N-10: throwable in ADD is a BAD_TAG internal error even with a
     * covering FINALLY window. */
    {
        uint32_t code[5] = {U(JO_LOAD_CONST, 0), U(JO_LOAD_CONST, 0),
                            U(JO_ADD, 0), U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "add-throwable", 0, 0, k, 2, code, 5);
        uint32_t lines[5] = {0, 0, 33, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 3, 3, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 33);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
    }
    /* Throwable used as the callee is a recoverable BAD_TAG, not a call. */
    {
        uint32_t code[4] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                            U(JO_LOAD_TRUE, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "call-throwable", 0, 0, k, 2, code, 4);
        uint32_t lines[4] = {0, 44, 0, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JVmExEntry e = mke(0, 2, 2, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        JValue out = sentinel;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 1, 44);
        CHECK(out.as.ptr == sentinel.as.ptr);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("noncallable_throwable_values: OK\n");
}

static void test_depth_boundary(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    enum { D = 8 };
    JValue cls = mkclass(s, "DeepErr", j_value_null());
    JValue tv = mkthrow(s, cls, "deep", j_value_null());
    JValue sentinel = mkstr(s, "sentinel-out");

    JValue chain[D];
    JValue kd[1];
    kd[0] = tv;
    uint32_t dcode[4] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
                         U(JO_LOAD_NULL, 0), U(JO_RET, 0)};
    chain[D - 1] = mkfn(s, "chain-deep", 0, 0, kd, 1, dcode, 4);
    for (int i = D - 2; i >= 1; --i) {
        JValue kk[1];
        kk[0] = chain[i + 1];
        uint32_t cc[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_RET, 0)};
        chain[i] = mkfn(s, "chain-mid", 0, 0, kk, 1, cc, 3);
    }
    JValue ktop[2];
    ktop[0] = chain[1];
    ktop[1] = j_value_null();
    uint32_t tcode[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_RET, 0)};
    JValue top = mkfn(s, "chain-top", 0, 0, ktop,2, tcode, 3);
    JVmExEntry e = mke(0, 2, 2, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, top, &e, 1);

    /* RN-D-P-30: with max_depth exactly equal to the chain length, the
     * deepest throw unwinds and is caught at the top; dispatch adds no
     * frames. */
    j_vm_set_limits(s, 0, D, 0);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, top, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
    check_vm_idle(s);

    /* One frame shallower: the CALL depth check fires first as an internal
     * STACK_OVERFLOW and the top EXCEPT does not consume it. */
    out = sentinel;
    j_vm_set_limits(s, 0, D - 1, 0);
    CHECK(j_vm_run(s, top, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
    CHECK(out.as.ptr == sentinel.as.ptr);
    {
        JVmErrorInfo le;
        j_vm_last_error(s, &le);
        CHECK(le.code == JR_ERR_VM_STACK_OVERFLOW);
        CHECK(le.fn.as.ptr == chain[D - 2].as.ptr);
        CHECK(le.ip == 1);
    }
    check_vm_idle(s);

    /* Limits reset: the same program succeeds again. */
    j_vm_set_limits(s, 0, 0, 0);
    out = j_value_null();
    CHECK(j_vm_run(s, top, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
    check_vm_idle(s);

    j_rt_free(s);
    printf("depth_boundary: OK\n");
}

static void test_table_timing_freedom(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue cls = mkclass(s, "TimingErr", j_value_null());
    JValue tv = mkthrow(s, cls, "timing", j_value_null());
    JValue sentinel = mkstr(s, "sentinel-out");

    /* RN-D-N-05/P-06: the table is set while the class slot is still
     * JV_NULL (valid wildcard); validation passes; the class is installed
     * afterwards; the run still catches by class. */
    JValue k[2];
    k[0] = j_value_null();
    k[1] = tv;
    uint32_t code[3] = {U(JO_LOAD_CONST, 1), U(JO_THROW, 0), U(JO_RET, 0)};
    JValue fn = mkfn(s, "timing-fn", 0, 0, k, 2, code, 3);
    JVmExEntry e = mke(0, 2, 2, JVX_EXCEPT, 0);
    j_vm_function_set_ex_table(s, fn, &e, 1);
    CHECK(j_vm_validate(s, fn) == JR_OK);
    CHECK(j_vm_function_is_validated(s, fn));
    j_vm_function_set_const(s, fn, 0, cls);
    JValue out = sentinel;
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
    check_vm_idle(s);

    /* Same timing freedom without an intermediate explicit validate: the run
     * preflight sees the class handle already installed. */
    JValue k2[2];
    k2[0] = j_value_null();
    k2[1] = tv;
    JValue fn2 = mkfn(s, "timing-fn2", 0, 0, k2, 2, code, 3);
    JVmExEntry e2 = mke(0, 2, 2, JVX_EXCEPT, 0);
    j_vm_function_set_ex_table(s, fn2, &e2, 1);
    j_vm_function_set_const(s, fn2, 0, cls);
    out = sentinel;
    CHECK(j_vm_run(s, fn2, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
    check_vm_idle(s);

    j_rt_free(s);
    printf("table_timing_freedom: OK\n");
}

/* ---- GC integration (RN-D-P-GC1..GC5) ---- */

static void test_gc_rooted_family(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue base = mkclass(s, "BaseErr", j_value_null());
    JValue derived = mkclass(s, "DerivedErr", base);
    JValue cause = mkthrow(s, base, "cause-msg", j_value_null());
    JValue msg = mkstr(s, "family-message");
    JValue t = j_throwable_new(s, derived, msg, cause);
    j_root_push(s, &t);

    /* RN-D-P-GC1: one root keeps cls, its base/name, message and cause alive
     * through stress collections triggered by unrelated allocations. */
    j_gc_set_stress(s, true);
    for (int i = 0; i < 100; ++i) {
        JValue junk;
        CHECK(j_string_new(s, "junk", 4, &junk) == JR_OK);
        (void)junk;
    }
    CHECK(j_throwable_class(s, t).as.ptr == derived.as.ptr);
    CHECK(j_throwable_message(s, t).as.ptr == msg.as.ptr);
    CHECK(j_throwable_cause(s, t).as.ptr == cause.as.ptr);
    CHECK(j_class_is_kind(s, derived, base));
    CHECK(j_value_is_throwable(j_throwable_cause(s, t)));
    CHECK(j_throwable_matches(s, t, base));
    CHECK(j_throwable_matches(s, t, derived));
    CHECK(strcmp(j_string_data(s, j_throwable_message(s, t)),
                 "family-message") == 0);
    j_gc_set_stress(s, false);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("gc_rooted_family: OK\n");
}

static void test_gc_stress_run(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue cls = mkclass(s, "StressErr", j_value_null());
    JValue tv = mkthrow(s, cls, "constant-throwable", j_value_null());
    JValue probe = mknative(s, "probe-alloc", 0, native_probe_alloc);
    JValue kc[1];
    kc[0] = tv;
    uint32_t ccode[3] = {U(JO_LOAD_CONST, 0), U(JO_THROW, 0), U(JO_RET, 0)};
    JValue thrower = mkfn(s, "stress-thrower", 0, 0, kc, 1, ccode, 3);
    JValue kc2[3];
    kc2[0] = thrower;
    kc2[1] = j_value_null();
    kc2[2] = probe;
    uint32_t code[9];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_CALL, 0);
    code[2] = U(JO_LOAD_NULL, 0);
    code[3] = U(JO_RET, 0);
    code[4] = U(JO_LOAD_CONST, 2);
    code[5] = U(JO_CALL, 0);
    code[6] = U(JO_POP, 0);
    code[7] = U(JO_END_FINALLY, 0);
    code[8] = U(JO_RET, 0);
    JValue catcher = mkfn(s, "stress-catcher", 0, 0, kc2, 3, code, 9);
    JVmExEntry es[2];
    es[0] = mke(0, 2, 4, JVX_FINALLY, 0);
    es[1] = mke(0, 2, 8, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, catcher, es, 2);
    j_root_push(s, &catcher);
    j_root_push(s, &cls);
    j_root_push(s, &tv);

    g_probe_hits = 0;
    j_gc_set_stress(s, true);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, catcher, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
    CHECK(g_probe_hits == 1);
    check_vm_idle(s);
    j_gc_set_stress(s, false);

    /* Bridge allocation under stress: the callback constructs a fresh
     * throwable, its message and class survive collection while the VM stack
     * is the only root. */
    g_bridge_cls = cls;
    JValue nf = mknative(s, "stress-bridge", 0, native_throw_bridge);
    JValue k[2];
    k[0] = nf;
    k[1] = j_value_null();
    uint32_t bcode[5] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                         U(JO_LOAD_TRUE, 0), U(JO_RET, 0), U(JO_RET, 0)};
    JValue bfn = mkfn(s, "stress-bridge-catcher", 0, 0, k, 2, bcode, 5);
    JVmExEntry be = mke(0, 2, 4, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, bfn, &be, 1);
    j_root_push(s, &bfn);
    g_bridge_made = j_value_null();
    j_gc_set_stress(s, true);
    out = j_value_null();
    CHECK(j_vm_run(s, bfn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == g_bridge_made.as.ptr);
    CHECK(j_value_is_throwable(out));
    CHECK(j_throwable_class(s, out).as.ptr == cls.as.ptr);
    check_vm_idle(s);
    j_gc_set_stress(s, false);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("gc_stress_run: OK\n");
}

static void test_gc_pending_roots(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue cls = mkclass(s, "PendingErr", j_value_null());
    j_root_push(s, &cls);
    g_bridge_cls = cls;
    JValue thrower = mknative(s, "gc-throw-bridge", 0, native_throw_bridge);
    JValue probe = mknative(s, "gc-probe-alloc", 0, native_probe_alloc);
    JValue k[3];
    k[0] = thrower;
    k[1] = j_value_null();
    k[2] = probe;
    uint32_t code[9];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_CALL, 0);
    code[2] = U(JO_LOAD_NULL, 0);
    code[3] = U(JO_RET, 0);
    code[4] = U(JO_LOAD_CONST, 2);
    code[5] = U(JO_CALL, 0);
    code[6] = U(JO_POP, 0);
    code[7] = U(JO_END_FINALLY, 0);
    code[8] = U(JO_RET, 0);
    JValue fn = mkfn(s, "gc-pending-ex", 0, 0, k, 3, code, 9);
    JVmExEntry es[2];
    es[0] = mke(0, 2, 4, JVX_FINALLY, 0);
    es[1] = mke(0, 2, 8, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, fn, es, 2);
    j_root_push(s, &fn);

    /* RN-D-P-GC3 (exception): the only root of the fresh throwable is
     * pending_ex while the finally body allocates under stress. */
    g_bridge_made = j_value_null();
    g_probe_hits = 0;
    j_gc_set_stress(s, true);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == g_bridge_made.as.ptr);
    CHECK(j_value_is_throwable(out));
    CHECK(g_probe_hits == 1);
    check_vm_idle(s);
    j_gc_set_stress(s, false);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    /* RN-D-P-GC3 (return): the fresh value lives only in pending_ret while
     * the finally body allocates under stress; the original identity is
     * delivered after END_FINALLY. */
    mark = j_root_mark(s);
    cls = mkclass(s, "PendingRetErr", j_value_null());
    j_root_push(s, &cls);
    g_bridge_cls = cls;
    JValue maker = mknative(s, "gc-maker", 0, native_make_throwable);
    probe = mknative(s, "gc-probe-ret", 0, native_probe_alloc);
    JValue k2[2];
    k2[0] = maker;
    k2[1] = probe;
    uint32_t code2[11];
    code2[0] = U(JO_LOAD_CONST, 0);
    code2[1] = U(JO_CALL, 0);
    code2[2] = U(JO_RET, 0);
    code2[3] = U(JO_LOAD_NULL, 0);
    code2[4] = U(JO_RET, 0);
    code2[5] = U(JO_LOAD_CONST, 1);
    code2[6] = U(JO_CALL, 0);
    code2[7] = U(JO_POP, 0);
    code2[8] = U(JO_END_FINALLY, 0);
    code2[9] = U(JO_LOAD_NULL, 0);
    code2[10] = U(JO_RET, 0);
    JValue fn2 = mkfn(s, "gc-pending-ret", 0, 0, k2, 2, code2, 11);
    JVmExEntry e2 = mke(0, 3, 5, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, fn2, &e2, 1);
    j_root_push(s, &fn2);

    g_bridge_made = j_value_null();
    g_probe_hits = 0;
    j_gc_set_stress(s, true);
    out = j_value_null();
    CHECK(j_vm_run(s, fn2, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_OBJECT && out.as.ptr == g_bridge_made.as.ptr);
    CHECK(j_value_is_throwable(out));
    CHECK(g_probe_hits == 1);
    check_vm_idle(s);
    j_gc_set_stress(s, false);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("gc_pending_roots: OK\n");
}

static void test_gc_cycles(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue fname = mkstr(s, "f");
    JValue cls = j_class_new(s, mkstr(s, "Node"), j_value_null(), &fname, 1);
    JValue obj = j_object_new(s, cls);
    JValue arr = j_array_new(s);
    j_array_push(s, arr, obj);
    JValue ecls = mkclass(s, "CycleErr", j_value_null());
    JValue t2 = mkthrow(s, ecls, "deep-cause", j_value_null());
    JValue t = mkthrow(s, ecls, "cycle", t2);
    j_array_push(s, arr, t);
    j_object_set(s, obj, 0, arr);

    /* RN-D-P-GC4: obj.f -> arr -> obj is a mutable cycle and arr also holds
     * a throwable whose cls/message/cause children must be marked. */
    j_root_push(s, &obj);
    j_gc_collect(s);
    size_t n = j_gc_object_count(s);
    CHECK(n > 0);
    CHECK(j_array_len(s, arr) == 2);
    CHECK(j_array_get(s, arr, 0).as.ptr == obj.as.ptr);
    CHECK(j_array_get(s, arr, 1).as.ptr == t.as.ptr);
    CHECK(j_throwable_cause(s, t).as.ptr == t2.as.ptr);
    CHECK(strcmp(j_string_data(s, j_throwable_message(s, t)), "cycle") == 0);
    CHECK(j_throwable_matches(s, t, ecls));
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == n);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("gc_cycles: OK\n");
}

static void test_gc_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue cls = mkclass(s, "ChurnErr", j_value_null());
    j_root_push(s, &cls);
    g_bridge_cls = cls;
    JValue nf = mknative(s, "churn-throw", 0, native_throw_bridge);
    j_root_push(s, &nf); /* survives mkfn's allocation below */
    JValue k[2];
    k[0] = nf;
    k[1] = j_value_null();
    uint32_t code[5] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0),
                        U(JO_LOAD_TRUE, 0), U(JO_RET, 0), U(JO_RET, 0)};
    JValue fn = mkfn(s, "churn-catch", 0, 0, k, 2, code, 5);
    JVmExEntry e = mke(0, 2, 4, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, fn, &e, 1);
    j_root_push(s, &fn);

    /* RN-D-P-GC5: 5000 construct/throw/catch/drop-root rounds with periodic
     * collection; the result identity is checked before each value is
     * abandoned. */
    for (int i = 0; i < 5000; ++i) {
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == g_bridge_made.as.ptr);
        if ((i + 1) % 64 == 0) j_gc_collect(s);
    }
    check_vm_idle(s);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    /* j_rt_free with hundreds of live throwables (no prior collect) walks
     * the OBJ_THROWABLE destructor path without double free or leak.  The
     * section counts unrooted garbage by design, so the automatic policy
     * is switched off here (GC-T-D3 test-revision allowance). */
    j_gc_set_auto(s, false);
    JValue c2 = mkclass(s, "FreeErr", j_value_null());
    j_root_push(s, &c2); /* held across every mkthrow allocation below */
    for (int i = 0; i < 200; ++i) {
        JValue junk = mkthrow(s, c2, "free-me", j_value_null());
        (void)junk;
    }
    CHECK(j_gc_object_count(s) > 200);
    j_rt_free(s);
    printf("gc_churn: OK\n");
}

/* ---- Abort-class programming errors (run in child processes) ---- */

static JValue g_abort_fn;

static JResult native_set_ex_in_run(JState* s, const JValue* args,
                                    size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    JVmExEntry e = mke(0, 1, 0, JVX_FINALLY, 0);
    j_vm_function_set_ex_table(s, g_abort_fn, &e, 1); /* must abort */
    *out = j_value_null();
    return JR_OK;
}

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    uint32_t ret_code[1] = {U(JO_RET, 0)};
    if (strcmp(mode, "tnew-cls-string") == 0) {
        (void)j_throwable_new(s, mkstr(s, "not-a-class"), j_value_null(),
                              j_value_null());
    } else if (strcmp(mode, "tnew-cls-null") == 0) {
        (void)j_throwable_new(s, j_value_null(), j_value_null(),
                              j_value_null());
    } else if (strcmp(mode, "tnew-msg-bool") == 0) {
        JValue c = mkclass(s, "E", j_value_null());
        (void)j_throwable_new(s, c, j_value_bool(true), j_value_null());
    } else if (strcmp(mode, "tnew-cause-string") == 0) {
        JValue c = mkclass(s, "E", j_value_null());
        (void)j_throwable_new(s, c, j_value_null(), mkstr(s, "not-throwable"));
    } else if (strcmp(mode, "tnew-cause-class") == 0) {
        JValue c = mkclass(s, "E", j_value_null());
        (void)j_throwable_new(s, c, j_value_null(), c);
    } else if (strcmp(mode, "tnew-snull") == 0) {
        (void)j_throwable_new(NULL, j_value_null(), j_value_null(),
                              j_value_null());
    } else if (strcmp(mode, "tclass-bad") == 0) {
        (void)j_throwable_class(s, j_value_bool(true));
    } else if (strcmp(mode, "tmessage-bad") == 0) {
        (void)j_throwable_message(s, j_value_null());
    } else if (strcmp(mode, "tcause-bad") == 0) {
        (void)j_throwable_cause(s, mkstr(s, "x"));
    } else if (strcmp(mode, "tmatches-bad-t") == 0) {
        (void)j_throwable_matches(s, j_value_float(2.0), j_value_null());
    } else if (strcmp(mode, "tmatches-bad-cls-float") == 0) {
        JValue c = mkclass(s, "E", j_value_null());
        JValue t = mkthrow(s, c, "x", j_value_null());
        (void)j_throwable_matches(s, t, j_value_float(2.0));
    } else if (strcmp(mode, "tmatches-bad-cls-string") == 0) {
        JValue c = mkclass(s, "E", j_value_null());
        JValue t = mkthrow(s, c, "x", j_value_null());
        (void)j_throwable_matches(s, t, mkstr(s, "x"));
    } else if (strcmp(mode, "ex-twice") == 0) {
        JValue fn = mkfn(s, "ex2", 0, 0, NULL, 0, ret_code, 1);
        JVmExEntry e = mke(0, 1, 0, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e, 1);
        j_vm_function_set_ex_table(s, fn, NULL, 0);
    } else if (strcmp(mode, "ex-twice-empty") == 0) {
        JValue fn = mkfn(s, "ex2e", 0, 0, NULL, 0, ret_code, 1);
        j_vm_function_set_ex_table(s, fn, NULL, 0);
        j_vm_function_set_ex_table(s, fn, NULL, 0);
    } else if (strcmp(mode, "ex-bad-fn") == 0) {
        j_vm_function_set_ex_table(s, j_value_null(), NULL, 0);
    } else if (strcmp(mode, "ex-null-entries") == 0) {
        JValue fn = mkfn(s, "exn", 0, 0, NULL, 0, ret_code, 1);
        j_vm_function_set_ex_table(s, fn, NULL, 1);
    } else if (strcmp(mode, "ex-count-oom") == 0) {
        JValue fn = mkfn(s, "exo", 0, 0, NULL, 0, ret_code, 1);
        JVmExEntry e = mke(0, 1, 0, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, &e,
                                   SIZE_MAX / sizeof(JVmExEntry) + 1);
    } else if (strcmp(mode, "ex-running") == 0) {
        JValue inner = mkfn(s, "inner", 0, 0, NULL, 0, ret_code, 1);
        g_abort_fn = inner;
        JValue nf = mknative(s, "set-ex", 0, native_set_ex_in_run);
        JValue k[1];
        k[0] = nf;
        uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_CALL, 0), U(JO_RET, 0)};
        JValue caller = mkfn(s, "caller", 0, 0, k, 1, code, 3);
        JValue out;
        (void)j_vm_run(s, caller, NULL, 0, &out);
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

/* ---- Exceptions v1 errata E-05: suspended-finally activation stack ----
 * Nested try statements inside a finally body must not disturb the outer
 * suspended completion.  These tests are the white-box companions of the
 * compiler-generated probes/fixtures (F1/F2/F3/F5/F9/R16).  Tagged
 * JO_END_FINALLY operands (fin_entry addresses) select the activation. */
static void test_activation_stack_nested_try(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    {
        /* F1-shape: pending exception, finally body contains a normal nested
         * try/finally.  The inner END_FINALLY (tag 10) must not consume the
         * outer activation (tag 2); all finally statements run and the outer
         * exception is still uncaught after the outer END_FINALLY. */
        JValue cls = mkclass(s, "ActF1", j_value_null());
        JValue tv = mkthrow(s, cls, "outer", j_value_null());
        JValue k[3];
        k[0] = tv;
        k[1] = mknative(s, "seq1", 0, native_seq1);
        k[2] = mknative(s, "seq2", 0, native_seq2);
        uint32_t code[20] = {
            U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
            U(JO_LOAD_CONST, 1), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_LOAD_CONST, 1), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_NOP, 0), U(JO_NOP, 0),
            U(JO_LOAD_CONST, 2), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_END_FINALLY, 10),
            U(JO_LOAD_CONST, 2), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_END_FINALLY, 2), U(JO_LOAD_NULL, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "act-f1", 0, 0, k, 3, code, 20);
        JVmExEntry ex[2];
        ex[0] = mke(0, 2, 2, (uint32_t)JVX_FINALLY, 0);
        ex[1] = mke(5, 10, 10, (uint32_t)JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, ex, 2);
        g_seq_len = 0;
        g_seq[0] = '\0';
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == tv.as.ptr);
        CHECK(strcmp(g_seq, "1122") == 0);
        check_vm_idle(s);
    }
    {
        /* F2/F9-shape: pending return, same nested normal try/finally.  The
         * outer return value survives and is delivered after all finally
         * statements (the old one-slot state skipped ip 14..16 and returned
         * early with only "112"). */
        JValue k[3];
        k[0] = j_value_float(42.0);
        k[1] = mknative(s, "seq1", 0, native_seq1);
        k[2] = mknative(s, "seq2", 0, native_seq2);
        uint32_t code[20] = {
            U(JO_LOAD_CONST, 0), U(JO_RET, 0),
            U(JO_LOAD_CONST, 1), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_LOAD_CONST, 1), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_NOP, 0), U(JO_NOP, 0),
            U(JO_LOAD_CONST, 2), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_END_FINALLY, 10),
            U(JO_LOAD_CONST, 2), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_END_FINALLY, 2), U(JO_LOAD_NULL, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "act-f2", 0, 0, k, 3, code, 20);
        JVmExEntry ex[2];
        ex[0] = mke(0, 2, 2, (uint32_t)JVX_FINALLY, 0);
        ex[1] = mke(5, 10, 10, (uint32_t)JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, ex, 2);
        g_seq_len = 0;
        g_seq[0] = '\0';
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_FLOAT && out.as.f == 42.0);
        CHECK(strcmp(g_seq, "1122") == 0);
        check_vm_idle(s);
    }
    {
        /* F3-shape: pending exception; an inner throw inside the outer
         * finally body is caught by an EXCEPT whose handler lies inside that
         * finally body.  Catching it must preserve the outer suspended
         * exception; after the finally's remaining statements the outer
         * ValueError is still uncaught. */
        JValue cls = mkclass(s, "ActF3", j_value_null());
        JValue outer = mkthrow(s, cls, "outer", j_value_null());
        JValue inner = mkthrow(s, cls, "inner", j_value_null());
        JValue k[5];
        k[0] = outer;
        k[1] = mknative(s, "seq1", 0, native_seq1);
        k[2] = inner;
        k[3] = mknative(s, "seq2", 0, native_seq2);
        k[4] = j_value_null(); /* wildcard EXCEPT */
        uint32_t code[19] = {
            U(JO_LOAD_CONST, 0), U(JO_THROW, 0),
            U(JO_LOAD_CONST, 1), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_LOAD_CONST, 2), U(JO_THROW, 0),
            U(JO_LOAD_NULL, 0), U(JO_RET, 0),
            U(JO_STORE_LOCAL, 0),
            U(JO_LOAD_CONST, 3), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_LOAD_CONST, 1), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_END_FINALLY, 2), U(JO_LOAD_NULL, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "act-f3", 0, 1, k, 5, code, 19);
        JVmExEntry ex[2];
        ex[0] = mke(5, 8, 9, (uint32_t)JVX_EXCEPT, 4);
        ex[1] = mke(0, 2, 2, (uint32_t)JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, ex, 2);
        g_seq_len = 0;
        g_seq[0] = '\0';
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == outer.as.ptr);
        CHECK(strcmp(g_seq, "121") == 0);
        check_vm_idle(s);
    }
    {
        /* F5-shape: pending return; inner throw caught inside the outer
         * finally body must preserve the suspended return value and all
         * following finally statements, then deliver 42.0. */
        JValue k[5];
        k[0] = j_value_float(42.0);
        k[1] = mknative(s, "seq1", 0, native_seq1);
        JValue cls = mkclass(s, "ActF5", j_value_null());
        k[2] = mkthrow(s, cls, "inner", j_value_null());
        k[3] = mknative(s, "seq2", 0, native_seq2);
        k[4] = j_value_null();
        uint32_t code[19] = {
            U(JO_LOAD_CONST, 0), U(JO_RET, 0),
            U(JO_LOAD_CONST, 1), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_LOAD_CONST, 2), U(JO_THROW, 0),
            U(JO_LOAD_NULL, 0), U(JO_RET, 0),
            U(JO_STORE_LOCAL, 0),
            U(JO_LOAD_CONST, 3), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_LOAD_CONST, 1), U(JO_CALL, 0), U(JO_POP, 0),
            U(JO_END_FINALLY, 2), U(JO_LOAD_NULL, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "act-f5", 0, 1, k, 5, code, 19);
        JVmExEntry ex[2];
        ex[0] = mke(5, 8, 9, (uint32_t)JVX_EXCEPT, 4);
        ex[1] = mke(0, 2, 2, (uint32_t)JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, fn, ex, 2);
        g_seq_len = 0;
        g_seq[0] = '\0';
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_FLOAT && out.as.f == 42.0);
        CHECK(strcmp(g_seq, "121") == 0);
        check_vm_idle(s);
    }

    j_rt_free(s);
    printf("activation_stack_nested_try: OK\n");
}

static void test_abort_cases(const char* argv0) {
    static const char* const modes[] = {
        "tnew-cls-string", "tnew-cls-null", "tnew-msg-bool",
        "tnew-cause-string", "tnew-cause-class", "tnew-snull",
        "tclass-bad", "tmessage-bad", "tcause-bad", "tmatches-bad-t",
        "tmatches-bad-cls-float", "tmatches-bad-cls-string",
        "ex-twice", "ex-twice-empty", "ex-bad-fn", "ex-null-entries",
        "ex-count-oom", "ex-running",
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
    if (argc > 1) {
        abort_child_mode(argv[1]);
        return 0;
    }
    test_throwable_model();
    test_throwable_matches();
    test_throwable_value_interop();
    test_validation_extensions();
    test_table_validation_negative();
    test_basic_catch();
    test_multi_branch_and_wildcard();
    test_cross_frame_and_rethrow();
    test_uncaught_and_state_reset();
    test_throw_non_throwable();
    test_step_accounting();
    test_finally_throw_path();
    test_finally_normal_path();
    test_finally_return_paths();
    test_finally_overrides_and_supersede();
    test_implicit_end_and_traps();
    test_end_finally_resume_and_except_finally();
    test_activation_stack_nested_try();
    test_bridge_success_uncaught_channel();
    test_bridge_protocol_violations();
    test_internal_error_boundaries();
    test_consume_time_errors();
    test_noncallable_throwable_values();
    test_depth_boundary();
    test_table_timing_freedom();
    test_gc_rooted_family();
    test_gc_stress_run();
    test_gc_pending_roots();
    test_gc_cycles();
    test_gc_churn();
    test_abort_cases(argv[0]);
    printf("all RN-D main tests passed\n");
    return 0;
}
