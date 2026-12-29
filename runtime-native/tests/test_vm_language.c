/* Self-tests for RN-I-A: language-level VM opcodes.
 *
 * Contract: docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md.
 * Covers containers/values, arithmetic, classes/fields/statics, traits,
 * interfaces, method tables and dispatch, bound methods, CALL_TUPLE,
 * variadics, globals, validation/limits, exceptions/finally, tasks and
 * snapshots, GC roots/stress/cycles and the abort-class programming errors
 * (run in child processes). */
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}

#include <float.h>
#include <math.h>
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

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                        \
            exit(1);                                                   \
        }                                                              \
    } while (0)

/* ---- White-box layout assertions (RN-I-A appended metadata) ---- */

_Static_assert(JO_NEW_ARRAY == 0x19 && JO_DIV == 0x31 &&
                   JO_NEW_OBJECT == 0x3B && JO_CALL_TUPLE == 0x46,
               "RN-I-A opcode values 0x19..0x46");
_Static_assert(OBJ_METHOD == 15, "OBJ_METHOD appended after OBJ_THROWABLE");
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
               "JClass appended field offsets");
_Static_assert(sizeof(JModule) == 88 && offsetof(JModule, globals) == 56 &&
                   offsetof(JModule, global_names) == 64 &&
                   offsetof(JModule, global_count) == 72 &&
                   offsetof(JModule, global_cap) == 80,
               "JModule size and append offsets");
_Static_assert(sizeof(JBytecodeFunction) == 152 &&
                   offsetof(JBytecodeFunction, home) == 112 &&
                   offsetof(JBytecodeFunction, variadic) == 128 &&
                   offsetof(JBytecodeFunction, super_target) == 136,
               "JBytecodeFunction size and append offsets");
_Static_assert(sizeof(JBoundMethod) == 56 &&
                   offsetof(JBoundMethod, fn) == 24 &&
                   offsetof(JBoundMethod, receiver) == 40,
               "JBoundMethod layout");
_Static_assert(sizeof(JVm) == 240 && sizeof(JVmFrame) == 24 &&
               sizeof(JTask) == 200 && sizeof(JTaskSnapshot) == 152 &&
                   sizeof(JValue) == 16,
               "RN-F frozen layouts unchanged by RN-I-A; JTask 176 -> 200 "
               "by async v1 append-only kind/deadline/seq");
_Static_assert(J_VALUE_EQ_MAX_DEPTH == 256u, "VALUE_EQ depth constant");

/* ---- Rooting helpers ----
 * Tests build many GC objects across allocations, so every handle that is
 * not stored in another GC object yet is kept on the root stack through a
 * stable static slot array.  The array is reset per runtime instance. */

static JValue g_keep[16384];
static size_t g_keep_n = 0;

static JValue keep(JState* s, JValue v) {
    CHECK(g_keep_n < sizeof(g_keep) / sizeof(g_keep[0]));
    g_keep[g_keep_n] = v;
    j_root_push(s, &g_keep[g_keep_n]);
    g_keep_n++;
    return v;
}

static uint32_t U(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue mkstr(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue S(JState* s, const char* text) {
    return keep(s, mkstr(s, text));
}

static JValue B(JState* s, int64_t n) {
    return keep(s, j_bigint_from_i64(s, n));
}

static JValue P(JState* s, const char* text) {
    JValue v;
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return keep(s, v);
}

static JValue mkfn(JState* s, const char* name, size_t arity,
                   size_t local_count, const JValue* constants,
                   size_t const_count, const uint32_t* code,
                   size_t code_len) {
    JValue nm = mkstr(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants,
                            const_count, code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

typedef struct Code {
    uint32_t w[192];
    size_t n;
} Code;

static void E(Code* c, JOp op, uint32_t operand) {
    CHECK(c->n < sizeof(c->w) / sizeof(c->w[0]));
    c->w[c->n++] = j_vm_encode_op(op, operand);
}

static JValue make_class(JState* s, const char* name, JValue base,
                         const char* const* fields, size_t field_count) {
    JValue names[16];
    CHECK(field_count <= 16);
    for (size_t i = 0; i < field_count; ++i) {
        names[i] = S(s, fields[i]);
    }
    JValue nm = mkstr(s, name);
    JValue cls = j_class_new(s, nm, base, names, field_count);
    CHECK(cls.tag == JV_OBJECT);
    return cls;
}

static void check_bool(JValue v, bool want) {
    CHECK(v.tag == JV_BOOL);
    CHECK(v.as.b == want);
}

static void check_big(JState* s, JValue v, const char* want) {
    /* Language int result: either representation renders identically. */
    CHECK(j_value_is_int(v));
    size_t needed = j_bigint_to_str_size(s, v);
    char* buf = (char*)malloc(needed);
    CHECK(buf != NULL);
    CHECK(j_bigint_to_str(s, v, buf, needed) == JR_OK);
    CHECK(strcmp(buf, want) == 0);
    free(buf);
}

static int64_t big_i64(JState* s, JValue v) {
    CHECK(j_value_is_int(v));
    int64_t x = 0;
    CHECK(j_bigint_to_i64(s, v, &x) == JR_OK);
    return x;
}

static JValue run_ok(JState* s, JValue fn, const JValue* args, size_t argc) {
    JValue out;
    out.tag = JV_INT; /* sentinel; must be overwritten on success */
    out.as.ptr = NULL;
    JResult r = j_vm_run(s, fn, args, argc, &out);
    if (r != JR_OK) {
        JVmErrorInfo e;
        j_vm_last_error(s, &e);
        fprintf(stderr, "j_vm_run failed: r=%d ip=%zu line=%u\n", (int)r,
                e.ip, (unsigned)e.line);
        if (e.fn.tag == JV_BYTECODE_FN) {
            JValue nn = j_vm_function_name(s, e.fn);
            fprintf(stderr, "  in fn: %.*s\n", (int)j_string_len(s, nn),
                    j_string_data(s, nn));
        }
    }
    CHECK(r == JR_OK);
    CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0 && !s->vm.running &&
          s->vm.stack_root == 0);
    return out;
}

static JValue sentinel_value(void) {
    JValue v;
    v.tag = JV_BOOL;
    v.as.b = true;
    return v;
}

static JResult run_err(JState* s, JValue fn, const JValue* args,
                       size_t argc) {
    JValue out = sentinel_value();
    JResult r = j_vm_run(s, fn, args, argc, &out);
    CHECK(r != JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0 && !s->vm.running &&
          s->vm.stack_root == 0);
    return r;
}

static void check_error(JState* s, JResult code, JValue fn, size_t ip,
                        uint32_t line) {
    JVmErrorInfo e;
    j_vm_last_error(s, &e);
    CHECK(e.code == code);
    CHECK(e.fn.tag == fn.tag);
    CHECK(e.fn.as.ptr == fn.as.ptr);
    CHECK(e.ip == ip);
    CHECK(e.line == line);
}

/* JR_ERR_UNCAUGHT is the one failure code that writes *out (the throwable);
 * verify the VM state is reset and the thrown value came back. */
static void check_uncaught(JState* s, JValue fn, const JValue* args,
                           size_t argc) {
    JValue out = sentinel_value();
    JResult r = j_vm_run(s, fn, args, argc, &out);
    CHECK(r == JR_ERR_UNCAUGHT);
    CHECK(j_value_is_throwable(out));
    CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0 && !s->vm.running &&
          s->vm.stack_root == 0);
}

/* Build a binary-op function: LOAD_LOCAL 0; LOAD_LOCAL 1; <op>; RET. */
static JValue binary_fn(JState* s, const char* name, JOp op) {
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_LOCAL, 0);
    E(&c, JO_LOAD_LOCAL, 1);
    E(&c, op, 0);
    E(&c, JO_RET, 0);
    return mkfn(s, name, 2, 2, NULL, 0, c.w, c.n);
}

/* Build a unary function: LOAD_LOCAL 0; <op>; RET. */
static JValue unary_fn(JState* s, const char* name, JOp op) {
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_LOCAL, 0);
    E(&c, op, 0);
    E(&c, JO_RET, 0);
    return mkfn(s, name, 1, 1, NULL, 0, c.w, c.n);
}

static JValue run_args2(JState* s, JValue fn, JValue a, JValue b) {
    JValue args[2];
    args[0] = a;
    args[1] = b;
    return run_ok(s, fn, args, 2);
}

/* ---- Containers: basic opcodes ---- */

static void test_containers_basic(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* NEW_ARRAY returns an empty array; ARRAY_PUSH/POP/GET/SET/LEN. */
    {
        Code c;
        c.n = 0;
        E(&c, JO_NEW_ARRAY, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "new_array", 0, 0, NULL, 0, c.w, c.n));
        JValue arr = run_ok(s, fn, NULL, 0);
        CHECK(arr.tag == JV_ARRAY);
        CHECK(j_array_len(s, arr) == 0);
        keep(s, arr);
    }
    {
        JValue k[2];
        k[0] = B(s, 5);
        k[1] = B(s, 1);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_ARRAY_PUSH, 0);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 1);
        E(&c, JO_ARRAY_GET, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "array_push_get", 1, 1, k, 2, c.w, c.n));
        JValue arr = keep(s, j_array_new(s));
        JValue nine = B(s, 9);
        j_array_push(s, arr, nine);
        JValue args[1];
        args[0] = arr;
        JValue got = run_ok(s, fn, args, 1);
        check_big(s, got, "5");
        CHECK(j_array_len(s, arr) == 2);
        CHECK(j_value_equal(s, j_array_get(s, arr, 1), got));
    }
    {
        /* ARRAY_SET through one handle is visible through another handle. */
        JValue k[2];
        k[0] = B(s, 0);
        k[1] = B(s, 42);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_LOAD_CONST, 1);
        E(&c, JO_ARRAY_SET, 0);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_ARRAY_GET, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "array_set", 1, 1, k, 2, c.w, c.n));
        JValue arr = keep(s, j_array_new(s));
        j_array_push(s, arr, B(s, 1));
        j_array_push(s, arr, B(s, 2));
        JValue args[1];
        args[0] = arr;
        JValue got = run_ok(s, fn, args, 1);
        check_big(s, got, "42");
        check_big(s, j_array_get(s, arr, 0), "42");
        check_big(s, j_array_get(s, arr, 1), "2");
    }
    {
        /* ARRAY_POP returns the last element (LIFO); empty POP -> RANGE. */
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_ARRAY_POP, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "array_pop", 1, 1, NULL, 0, c.w, c.n));
        JValue arr = keep(s, j_array_new(s));
        j_array_push(s, arr, B(s, 1));
        j_array_push(s, arr, B(s, 2));
        JValue args[1];
        args[0] = arr;
        JValue got = run_ok(s, fn, args, 1);
        check_big(s, got, "2");
        CHECK(j_array_len(s, arr) == 1);
        j_array_pop(s, arr);
        CHECK(run_err(s, fn, args, 1) == JR_ERR_RANGE);
        check_error(s, JR_ERR_RANGE, fn, 1, 0);
    }
    {
        /* NEW_TUPLE source stack order == tuple order; n == 0 yields empty. */
        JValue k[3];
        k[0] = B(s, 10);
        k[1] = B(s, 20);
        k[2] = B(s, 30);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_LOAD_CONST, 1);
        E(&c, JO_LOAD_CONST, 2);
        E(&c, JO_NEW_TUPLE, 3);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "new_tuple3", 0, 0, k, 3, c.w, c.n));
        JValue tup = run_ok(s, fn, NULL, 0);
        CHECK(tup.tag == JV_TUPLE);
        CHECK(j_tuple_len(s, tup) == 3);
        check_big(s, j_tuple_get(s, tup, 0), "10");
        check_big(s, j_tuple_get(s, tup, 1), "20");
        check_big(s, j_tuple_get(s, tup, 2), "30");
        keep(s, tup);
    }
    {
        Code c;
        c.n = 0;
        E(&c, JO_NEW_TUPLE, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "new_tuple0", 0, 0, NULL, 0, c.w, c.n));
        JValue tup = run_ok(s, fn, NULL, 0);
        CHECK(tup.tag == JV_TUPLE && j_tuple_len(s, tup) == 0);
        keep(s, tup);
    }
    {
        JValue k[1];
        k[0] = B(s, 1);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_TUPLE_GET, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "tuple_get", 1, 1, k, 1, c.w, c.n));
        JValue items[2];
        items[0] = B(s, 11);
        items[1] = B(s, 22);
        JValue tup = keep(s, j_tuple_new(s, items, 2));
        JValue args[1];
        args[0] = tup;
        JValue got = run_ok(s, fn, args, 1);
        check_big(s, got, "22");
    }
    {
        /* LEN on all five accepted tags returns JV_BIGINT. */
        JValue fn = keep(s, unary_fn(s, "len", JO_LEN));
        JValue arr = keep(s, j_array_new(s));
        j_array_push(s, arr, B(s, 1));
        j_array_push(s, arr, B(s, 2));
        JValue items[3];
        items[0] = B(s, 1);
        items[1] = B(s, 2);
        items[2] = B(s, 3);
        JValue tup = keep(s, j_tuple_new(s, items, 3));
        JValue dict = keep(s, j_dict_new(s));
        bool inserted = false;
        CHECK(j_dict_put(s, dict, S(s, "a"), B(s, 1), &inserted) == JR_OK);
        JValue set = keep(s, j_set_new(s));
        CHECK(j_set_add(s, set, B(s, 1), &inserted) == JR_OK);
        JValue a1 = keep(s, mkstr(s, "abc"));
        JValue a2 = keep(s, mkstr(s, "0123456"));
        JValue vals[6];
        vals[0] = arr;
        vals[1] = tup;
        vals[2] = dict;
        vals[3] = set;
        vals[4] = a1;
        vals[5] = a2;
        const char* want[6] = {"2", "3", "1", "1", "3",
                               "7"};
        for (size_t i = 0; i < 6; ++i) {
            JValue args[1];
            args[0] = vals[i];
            check_big(s, run_ok(s, fn, args, 1), want[i]);
        }
    }
    j_rt_free(s);
    printf("containers_basic: OK\n");
}

/* ---- Containers: error paths ---- */

static void test_containers_errors(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue big0 = B(s, 0);
    JValue big1 = B(s, 1);
    JValue big_neg = B(s, -1);
    JValue big_huge = P(s, "9223372036854775808"); /* 2^63 > INT64_MAX */
    JValue flt = j_value_float(1.5);
    JValue str = S(s, "str");
    JValue empty_arr = keep(s, j_array_new(s));
    JValue arr1 = keep(s, j_array_new(s));
    j_array_push(s, arr1, B(s, 7));
    JValue dict = keep(s, j_dict_new(s));
    JValue tup1 = keep(s, j_tuple_new(s, &big1, 1));

    /* ARRAY_GET domain rules: tag -> negative -> out of range. */
    {
        JValue k[3];
        k[0] = big0;
        k[1] = big_neg;
        k[2] = big_huge;
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_ARRAY_GET, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "array_get_idx", 2, 2, NULL, 0, c.w, c.n));
        JValue args[2];
        args[0] = arr1;
        args[1] = big1;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_RANGE);
        check_error(s, JR_ERR_RANGE, fn, 2, 0);
        args[1] = flt;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_BAD_TAG);
        args[1] = big_neg;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_BAD_VALUE);
        args[1] = big_huge;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_RANGE);
        /* Tag checks on the container itself. */
        args[0] = dict;
        args[1] = big0;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_BAD_TAG);
        /* A failed SET must leave the container untouched. */
        Code sc;
        sc.n = 0;
        E(&sc, JO_LOAD_LOCAL, 0);
        E(&sc, JO_LOAD_LOCAL, 1);
        E(&sc, JO_LOAD_CONST, 0);
        E(&sc, JO_ARRAY_SET, 0);
        E(&sc, JO_RET, 0);
        JValue sfn =
            keep(s, mkfn(s, "array_set_idx", 2, 2, k, 1, sc.w, sc.n));
        args[0] = arr1;
        args[1] = big_neg;
        CHECK(run_err(s, sfn, args, 2) == JR_ERR_BAD_VALUE);
        check_big(s, j_array_get(s, arr1, 0), "7");
        args[1] = big_huge;
        CHECK(run_err(s, sfn, args, 2) == JR_ERR_RANGE);
        check_big(s, j_array_get(s, arr1, 0), "7");
        args[0] = tup1; /* ARRAY_SET on a tuple */
        args[1] = big0;
        CHECK(run_err(s, sfn, args, 2) == JR_ERR_BAD_TAG);
    }
    /* TUPLE_GET domain rules. */
    {
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_TUPLE_GET, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "tuple_get_idx", 2, 2, NULL, 0, c.w, c.n));
        JValue args[2];
        args[0] = tup1;
        args[1] = big1;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_RANGE);
        args[1] = flt;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_BAD_TAG);
        args[1] = big_neg;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_BAD_VALUE);
        args[1] = big_huge;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_RANGE);
        args[0] = arr1;
        args[1] = big0;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_BAD_TAG);
    }
    /* ARRAY_PUSH on a non-array leaves the value unchanged. */
    {
        JValue arr = keep(s, j_array_new(s));
        JValue args[2];
        args[0] = flt;
        args[1] = big1;
        {
            Code c;
            c.n = 0;
            E(&c, JO_LOAD_LOCAL, 0);
            E(&c, JO_LOAD_LOCAL, 1);
            E(&c, JO_ARRAY_PUSH, 0);
            E(&c, JO_RET, 0);
            JValue fn =
                keep(s, mkfn(s, "array_push_type", 2, 2, NULL, 0, c.w, c.n));
            CHECK(run_err(s, fn, args, 2) == JR_ERR_BAD_TAG);
        }
        /* LEN on object/scalar tags is BAD_TAG. */
        JValue lfn = keep(s, unary_fn(s, "len_bad", JO_LEN));
        JValue oargs[1];
        oargs[0] = flt;
        CHECK(run_err(s, lfn, oargs, 1) == JR_ERR_BAD_TAG);
        oargs[0] = j_value_bool(true);
        CHECK(run_err(s, lfn, oargs, 1) == JR_ERR_BAD_TAG);
        oargs[0] = j_value_null();
        CHECK(run_err(s, lfn, oargs, 1) == JR_ERR_BAD_TAG);
        (void)arr;
    }
    /* STR_CONCAT type errors. */
    {
        JValue fn = keep(s, binary_fn(s, "str_concat_bad", JO_STR_CONCAT));
        CHECK(run_err(s, fn, (JValue[]){str, big1}, 2) == JR_ERR_BAD_TAG);
        CHECK(run_err(s, fn, (JValue[]){big1, str}, 2) == JR_ERR_BAD_TAG);
        JValue sa = S(s, "A");
        JValue sb = S(s, "B");
        JValue r = run_args2(s, fn, sa, sb);
        CHECK(r.tag == JV_STRING && j_string_len(s, r) == 2);
        CHECK(memcmp(j_string_data(s, r), "AB", 2) == 0);
    }
    /* NEW_TUPLE underflow -> VM_STACK_OVERFLOW. */
    {
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_NEW_TUPLE, 2);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "tuple_underflow", 0, 0, &empty_arr, 1,
                                c.w, c.n));
        CHECK(run_err(s, fn, NULL, 0) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 1, 0);
    }
    /* Operand underflow with no partial pop. */
    {
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_ARRAY_PUSH, 0);
        E(&c, JO_RET, 0);
        JValue k[1];
        k[0] = arr1;
        JValue fn = keep(s, mkfn(s, "push_underflow", 0, 0, k, 1, c.w, c.n));
        CHECK(run_err(s, fn, NULL, 0) == JR_ERR_VM_STACK_OVERFLOW);
    }
    j_rt_free(s);
    printf("containers_errors: OK\n");
}

/* ---- Dict / Set opcodes ---- */

static void test_dict_set_basic(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* NEW_DICT / NEW_SET. */
    {
        Code c;
        c.n = 0;
        E(&c, JO_NEW_DICT, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "new_dict", 0, 0, NULL, 0, c.w, c.n));
        JValue d = run_ok(s, fn, NULL, 0);
        CHECK(d.tag == JV_DICT);
        keep(s, d);
        c.n = 0;
        E(&c, JO_NEW_SET, 0);
        E(&c, JO_RET, 0);
        fn = keep(s, mkfn(s, "new_set", 0, 0, NULL, 0, c.w, c.n));
        JValue sv = run_ok(s, fn, NULL, 0);
        CHECK(sv.tag == JV_SET);
        keep(s, sv);
    }
    /* PUT x2 (with update in place) / GET / TRY_GET / CONTAINS / KEYS/VALUES. */
    {
        JValue k[4];
        k[0] = S(s, "a");
        k[1] = B(s, 1);
        k[2] = S(s, "b");
        k[3] = B(s, 2);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_LOAD_CONST, 1);
        E(&c, JO_DICT_PUT, 0);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 2);
        E(&c, JO_LOAD_CONST, 3);
        E(&c, JO_DICT_PUT, 0);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_LOAD_CONST, 3);
        E(&c, JO_DICT_PUT, 0);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 2);
        E(&c, JO_DICT_GET, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "dict_ops", 1, 1, k, 4, c.w, c.n));
        JValue d = keep(s, j_dict_new(s));
        JValue args[1];
        args[0] = d;
        JValue got = run_ok(s, fn, args, 1);
        check_big(s, got, "2");
        CHECK(j_dict_len(s, d) == 2);
        JValue keys = keep(s, j_dict_keys(s, d));
        CHECK(j_array_len(s, keys) == 2);
        JValue ka = S(s, "a");
        JValue kb = S(s, "b");
        CHECK(j_string_equal(s, j_array_get(s, keys, 0), ka));
        CHECK(j_string_equal(s, j_array_get(s, keys, 1), kb));
        /* Duplicate key updated in place: "a" -> 2 */
        check_big(s, j_array_get(s, keep(s, j_dict_values(s, d)), 0), "2");
    }
    {
        /* TRY_GET: hit -> [v][true], miss -> [null][false]. */
        JValue k[2];
        k[0] = S(s, "x");
        k[1] = S(s, "missing");
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_DICT_TRY_GET, 0);
        E(&c, JO_NEW_TUPLE, 2);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "dict_try", 2, 2, NULL, 0, c.w, c.n));
        JValue d = keep(s, j_dict_new(s));
        bool inserted = false;
        CHECK(j_dict_put(s, d, k[0], B(s, 77), &inserted) == JR_OK);
        JValue args[2];
        args[0] = d;
        args[1] = k[0];
        JValue tup = run_ok(s, fn, args, 2);
        CHECK(j_tuple_len(s, tup) == 2);
        check_big(s, j_tuple_get(s, tup, 0), "77");
        check_bool(j_tuple_get(s, tup, 1), true);
        args[1] = k[1];
        tup = run_ok(s, fn, args, 2);
        CHECK(j_tuple_len(s, tup) == 2);
        CHECK(j_tuple_get(s, tup, 0).tag == JV_NULL);
        check_bool(j_tuple_get(s, tup, 1), false);
    }
    {
        /* GET miss -> NOT_FOUND; CONTAINS false; REMOVE hit compacts order. */
        JValue k[3];
        k[0] = S(s, "a");
        k[1] = S(s, "b");
        k[2] = S(s, "z");
        JValue d = keep(s, j_dict_new(s));
        bool inserted = false;
        CHECK(j_dict_put(s, d, k[0], B(s, 1), &inserted) == JR_OK);
        CHECK(j_dict_put(s, d, k[1], B(s, 2), &inserted) == JR_OK);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_DICT_GET, 0);
        E(&c, JO_RET, 0);
        JValue gfn = keep(s, mkfn(s, "dict_get", 2, 2, NULL, 0, c.w, c.n));
        JValue args[2];
        args[0] = d;
        args[1] = k[2];
        CHECK(run_err(s, gfn, args, 2) == JR_ERR_NOT_FOUND);
        check_error(s, JR_ERR_NOT_FOUND, gfn, 2, 0);
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_DICT_CONTAINS, 0);
        E(&c, JO_RET, 0);
        JValue cfn =
            keep(s, mkfn(s, "dict_contains", 2, 2, NULL, 0, c.w, c.n));
        check_bool(run_ok(s, cfn, args, 2), false);
        CHECK(j_dict_len(s, d) == 2);
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_DICT_REMOVE, 0);
        E(&c, JO_RET, 0);
        JValue rfn =
            keep(s, mkfn(s, "dict_remove", 2, 2, NULL, 0, c.w, c.n));
        CHECK(run_err(s, rfn, args, 2) == JR_ERR_NOT_FOUND);
        args[1] = k[0];
        JValue r = run_ok(s, rfn, args, 2);
        CHECK(r.tag == JV_NULL);
        CHECK(j_dict_len(s, d) == 1);
        JValue keys = keep(s, j_dict_keys(s, d));
        CHECK(j_array_len(s, keys) == 1);
        CHECK(j_string_equal(s, j_array_get(s, keys, 0), k[1]));
        args[1] = k[0];
        CHECK(run_err(s, rfn, args, 2) == JR_ERR_NOT_FOUND);
        /* CONTAINS true for the remaining key. */
        args[1] = k[1];
        check_bool(run_ok(s, cfn, args, 2), true);
    }
    {
        /* KEYS/VALUES snapshots are isolated from later mutation. */
        JValue ka = S(s, "a");
        JValue kb = S(s, "b");
        JValue d = keep(s, j_dict_new(s));
        bool inserted = false;
        CHECK(j_dict_put(s, d, ka, B(s, 1), &inserted) == JR_OK);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_DICT_KEYS, 0);
        E(&c, JO_RET, 0);
        JValue kfn = keep(s, mkfn(s, "dict_keys", 1, 1, NULL, 0, c.w, c.n));
        JValue args[1];
        args[0] = d;
        JValue snap = keep(s, run_ok(s, kfn, args, 1));
        CHECK(j_array_len(s, snap) == 1);
        CHECK(j_dict_put(s, d, kb, B(s, 2), &inserted) == JR_OK);
        CHECK(j_array_len(s, snap) == 1);
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_DICT_VALUES, 0);
        E(&c, JO_RET, 0);
        JValue vfn =
            keep(s, mkfn(s, "dict_values", 1, 1, NULL, 0, c.w, c.n));
        JValue vs = keep(s, run_ok(s, vfn, args, 1));
        CHECK(j_array_len(s, vs) == 2);
        check_big(s, j_array_get(s, vs, 0), "1");
        check_big(s, j_array_get(s, vs, 1), "2");
        CHECK(j_dict_put(s, d, ka, B(s, 99), &inserted) == JR_OK);
        check_big(s, j_array_get(s, vs, 0), "1"); /* snapshot isolated */
    }
    /* SET_ADD / REMOVE / CONTAINS / ITEMS. */
    {
        JValue k1 = B(s, 1);
        JValue k2 = B(s, 2);
        JValue k3 = B(s, 3);
        JValue st = keep(s, j_set_new(s));
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_SET_ADD, 0);
        E(&c, JO_RET, 0);
        JValue afn = keep(s, mkfn(s, "set_add", 2, 2, NULL, 0, c.w, c.n));
        JValue args[2];
        args[0] = st;
        args[1] = k1;
        CHECK(run_ok(s, afn, args, 2).tag == JV_NULL);
        CHECK(run_ok(s, afn, args, 2).tag == JV_NULL); /* duplicate ignored */
        args[1] = k2;
        CHECK(run_ok(s, afn, args, 2).tag == JV_NULL);
        CHECK(j_set_len(s, st) == 2);
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_SET_CONTAINS, 0);
        E(&c, JO_RET, 0);
        JValue cfn =
            keep(s, mkfn(s, "set_contains", 2, 2, NULL, 0, c.w, c.n));
        args[1] = k2;
        check_bool(run_ok(s, cfn, args, 2), true);
        args[1] = k3;
        check_bool(run_ok(s, cfn, args, 2), false);
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_SET_ITEMS, 0);
        E(&c, JO_RET, 0);
        JValue ifn = keep(s, mkfn(s, "set_items", 1, 1, NULL, 0, c.w, c.n));
        JValue only[1];
        only[0] = st;
        JValue items = keep(s, run_ok(s, ifn, only, 1));
        CHECK(items.tag == JV_ARRAY && j_array_len(s, items) == 2);
        check_big(s, j_array_get(s, items, 0), "1");
        check_big(s, j_array_get(s, items, 1), "2");
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_SET_REMOVE, 0);
        E(&c, JO_RET, 0);
        JValue rfn = keep(s, mkfn(s, "set_remove", 2, 2, NULL, 0, c.w, c.n));
        args[1] = k1;
        CHECK(run_ok(s, rfn, args, 2).tag == JV_NULL);
        CHECK(j_set_len(s, st) == 1);
        CHECK(run_err(s, rfn, args, 2) == JR_ERR_NOT_FOUND);
        CHECK(j_set_len(s, st) == 1);
        /* Snapshot isolation. */
        CHECK(j_set_add(s, st, k3, NULL) == JR_OK);
        CHECK(j_array_len(s, items) == 2);
    }
    j_rt_free(s);
    printf("dict_set_basic: OK\n");
}

/* ---- Dict / Set: unhashable keys, zero side effects ---- */

static void test_dict_set_errors(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue arr = keep(s, j_array_new(s));
    j_array_push(s, arr, B(s, 1));
    JValue nan = j_value_float(NAN);
    JValue d = keep(s, j_dict_new(s));
    JValue st = keep(s, j_set_new(s));
    bool inserted = false;
    CHECK(j_dict_put(s, d, S(s, "keep"), B(s, 5), &inserted) == JR_OK);
    CHECK(j_set_add(s, st, B(s, 5), &inserted) == JR_OK);

    /* Dict: PUT/GET/TRY_GET/REMOVE/CONTAINS with an unhashable key. */
    {
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_LOAD_CONST, 1);
        E(&c, JO_DICT_PUT, 0);
        E(&c, JO_RET, 0);
        JValue k[2];
        k[0] = arr;
        k[1] = B(s, 9);
        JValue fn = keep(s, mkfn(s, "dict_put_tuplekey", 2, 2, k, 2, c.w, c.n));
        JValue args[2];
        args[0] = d;
        args[1] = arr;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_UNHASHABLE);
        check_error(s, JR_ERR_UNHASHABLE, fn, 3, 0);
        CHECK(j_dict_len(s, d) == 1);
        args[1] = nan;
        CHECK(run_err(s, fn, args, 2) == JR_ERR_UNHASHABLE);
        CHECK(j_dict_len(s, d) == 1);
        /* The other seven key channels also reject an unhashable key. */
        JOp ops[7] = {JO_DICT_GET, JO_DICT_TRY_GET, JO_DICT_REMOVE,
                      JO_DICT_CONTAINS, JO_SET_ADD, JO_SET_REMOVE,
                      JO_SET_CONTAINS};
        for (size_t i = 0; i < 7; ++i) {
            c.n = 0;
            E(&c, JO_LOAD_LOCAL, 0);
            E(&c, JO_LOAD_LOCAL, 1);
            E(&c, ops[i], 0);
            E(&c, JO_RET, 0);
            JValue f2 = keep(s, mkfn(s, "unhashable_probe", 2, 2, NULL, 0,
                                    c.w, c.n));
            JValue a2[2];
            a2[0] = (ops[i] == JO_SET_ADD || ops[i] == JO_SET_REMOVE ||
                     ops[i] == JO_SET_CONTAINS)
                        ? st
                        : d;
            a2[1] = arr;
            CHECK(run_err(s, f2, a2, 2) == JR_ERR_UNHASHABLE);
        }
        CHECK(j_dict_len(s, d) == 1);
        CHECK(j_set_len(s, st) == 1);
    }
    /* Set: ADD/REMOVE/CONTAINS with NaN. */
    {
        JValue nk = nan;
        JOp ops[3] = {JO_SET_ADD, JO_SET_REMOVE, JO_SET_CONTAINS};
        Code c;
        for (size_t i = 0; i < 3; ++i) {
            c.n = 0;
            E(&c, JO_LOAD_LOCAL, 0);
            E(&c, JO_LOAD_LOCAL, 1);
            E(&c, ops[i], 0);
            E(&c, JO_RET, 0);
            JValue f2 = keep(
                s, mkfn(s, "set_unhashable", 2, 2, NULL, 0, c.w, c.n));
            JValue a2[2];
            a2[0] = st;
            a2[1] = nk;
            CHECK(run_err(s, f2, a2, 2) == JR_ERR_UNHASHABLE);
        }
        CHECK(j_set_len(s, st) == 1);
    }
    /* Container receivers of the wrong tag. */
    {
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_DICT_GET, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "dict_get_badtag", 2, 2, NULL, 0, c.w, c.n));
        JValue args[2];
        args[0] = st;
        args[1] = B(s, 5);
        CHECK(run_err(s, fn, args, 2) == JR_ERR_BAD_TAG);
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_SET_CONTAINS, 0);
        E(&c, JO_RET, 0);
        JValue fn2 = keep(s, mkfn(s, "set_contains_badtag", 2, 2, NULL, 0,
                                  c.w, c.n));
        args[0] = d;
        CHECK(run_err(s, fn2, args, 2) == JR_ERR_BAD_TAG);
    }
    j_rt_free(s);
    printf("dict_set_errors: OK\n");
}

/* ---- VALUE_EQ depth / strings ---- */

static JValue nest_array(JState* s, size_t depth, JValue leaf) {
    JValue cur = leaf;
    for (size_t i = 0; i < depth; ++i) {
        JValue arr = j_array_new(s);
        j_array_push(s, arr, cur);
        cur = keep(s, arr);
    }
    return cur;
}

static void test_value_eq_strings(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue eqfn = keep(s, binary_fn(s, "value_eq", JO_VALUE_EQ));
    JValue seqfn = keep(s, binary_fn(s, "seq_contains", JO_SEQ_CONTAINS));

    /* Scalars across all tags. */
    JValue b1a = B(s, 1);
    JValue b1b = keep(s, j_bigint_from_i64(s, 1));
    JValue b2 = B(s, 2);
    JValue sa = keep(s, mkstr(s, "hello"));
    JValue sb = keep(s, mkstr(s, "hello"));
    JValue sc = keep(s, mkstr(s, "hellp"));
    check_bool(run_args2(s, eqfn, b1a, b1b), true);
    check_bool(run_args2(s, eqfn, b1a, b2), false);
    check_bool(run_args2(s, eqfn, sa, sb), true);
    check_bool(run_args2(s, eqfn, sa, sc), false);
    check_bool(run_args2(s, eqfn, j_value_null(), j_value_null()), true);
    check_bool(run_args2(s, eqfn, j_value_bool(true), j_value_bool(true)),
               true);
    check_bool(run_args2(s, eqfn, j_value_bool(true), j_value_bool(false)),
               false);
    check_bool(run_args2(s, eqfn, j_value_float(1.0), j_value_float(1.0)),
               true);
    check_bool(run_args2(s, eqfn, j_value_float(NAN), j_value_float(NAN)),
               false);
    check_bool(run_args2(s, eqfn, j_value_float(0.0), j_value_float(-0.0)),
               true);
    /* Non-numeric cross-tag is false. BIGINT/FLOAT is the numeric cross-tag
     * exception (oracle value_equal); its full matrix is covered by
     * test_value_eq_numeric below. */
    check_bool(run_args2(s, eqfn, j_value_null(), j_value_bool(false)),
               false);
    check_bool(run_args2(s, eqfn, b1a, j_value_float(1.0)), true);
    check_bool(run_args2(s, eqfn, sa, b1a), false);
    check_bool(run_args2(s, eqfn, j_value_bool(true), b1a), false);

    /* Arrays / tuples compare structurally (independent objects). */
    JValue inner = keep(s, j_array_new(s));
    j_array_push(s, inner, B(s, 9));
    JValue a1 = keep(s, j_array_new(s));
    j_array_push(s, a1, b1a);
    j_array_push(s, a1, sa);
    j_array_push(s, a1, inner);
    JValue a2 = keep(s, j_array_new(s));
    j_array_push(s, a2, keep(s, j_bigint_from_i64(s, 1)));
    j_array_push(s, a2, keep(s, mkstr(s, "hello")));
    JValue inner2 = keep(s, j_array_new(s));
    j_array_push(s, inner2, keep(s, j_bigint_from_i64(s, 9)));
    j_array_push(s, a2, inner2);
    check_bool(run_args2(s, eqfn, a1, a2), true);
    /* JO_EQ keeps the RN-B identity channel for arrays. */
    check_bool(run_args2(s, keep(s, binary_fn(s, "eq_identity", JO_EQ)), a1,
                         a2),
               false);
    j_array_push(s, a2, B(s, 0));
    check_bool(run_args2(s, eqfn, a1, a2), false);
    JValue t1 = keep(s, j_tuple_new(s, (JValue[]){b1a, sa}, 2));
    JValue t2 = keep(s, j_tuple_new(
                            s, (JValue[]){keep(s, j_bigint_from_i64(s, 1)),
                                          keep(s, mkstr(s, "hello"))},
                            2));
    check_bool(run_args2(s, eqfn, t1, t2), true);
    check_bool(run_args2(s, eqfn, t1, a1), false); /* cross tag */

    /* Dict: equal by key set + value, independent of insertion order. */
    {
        JValue ka = keep(s, mkstr(s, "a"));
        JValue kb = keep(s, mkstr(s, "b"));
        JValue d1 = keep(s, j_dict_new(s));
        JValue d2 = keep(s, j_dict_new(s));
        JValue d3 = keep(s, j_dict_new(s));
        bool ins = false;
        CHECK(j_dict_put(s, d1, ka, B(s, 1), &ins) == JR_OK);
        CHECK(j_dict_put(s, d1, kb, B(s, 2), &ins) == JR_OK);
        CHECK(j_dict_put(s, d2, kb, B(s, 2), &ins) == JR_OK);
        CHECK(j_dict_put(s, d2, ka, B(s, 1), &ins) == JR_OK);
        CHECK(j_dict_put(s, d3, kb, B(s, 2), &ins) == JR_OK);
        CHECK(j_dict_put(s, d3, ka, B(s, 3), &ins) == JR_OK);
        check_bool(run_args2(s, eqfn, d1, d2), true);
        check_bool(run_args2(s, eqfn, d1, d3), false);
        /* Nested value equality inside a dict. */
        JValue d4 = keep(s, j_dict_new(s));
        JValue d5 = keep(s, j_dict_new(s));
        JValue ak = keep(s, mkstr(s, "arr"));
        JValue va = keep(s, j_array_new(s));
        j_array_push(s, va, B(s, 5));
        JValue vb = keep(s, j_array_new(s));
        j_array_push(s, vb, B(s, 5));
        CHECK(j_dict_put(s, d4, ak, va, &ins) == JR_OK);
        CHECK(j_dict_put(s, d5, ak, vb, &ins) == JR_OK);
        check_bool(run_args2(s, eqfn, d4, d5), true);
    }
    /* Set: equal independent of insertion order. */
    {
        JValue st1 = keep(s, j_set_new(s));
        JValue st2 = keep(s, j_set_new(s));
        JValue st3 = keep(s, j_set_new(s));
        bool ins = false;
        CHECK(j_set_add(s, st1, B(s, 1), &ins) == JR_OK);
        CHECK(j_set_add(s, st1, B(s, 2), &ins) == JR_OK);
        CHECK(j_set_add(s, st2, B(s, 2), &ins) == JR_OK);
        CHECK(j_set_add(s, st2, B(s, 1), &ins) == JR_OK);
        CHECK(j_set_add(s, st3, B(s, 1), &ins) == JR_OK);
        CHECK(j_set_add(s, st3, B(s, 3), &ins) == JR_OK);
        check_bool(run_args2(s, eqfn, st1, st2), true);
        check_bool(run_args2(s, eqfn, st1, st3), false);
    }
    /* Objects / functions: pointer identity. */
    {
        JValue cls = keep(s, make_class(s, "IdentC", j_value_null(), NULL, 0));
        JValue o1 = keep(s, j_object_new(s, cls));
        JValue o2 = keep(s, j_object_new(s, cls));
        check_bool(run_args2(s, eqfn, o1, o1), true);
        check_bool(run_args2(s, eqfn, o1, o2), false);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_NULL, 0);
        E(&c, JO_RET, 0);
        JValue f1 = keep(s, mkfn(s, "ident_f", 0, 0, NULL, 0, c.w, c.n));
        JValue f2 = keep(s, mkfn(s, "ident_f", 0, 0, NULL, 0, c.w, c.n));
        check_bool(run_args2(s, eqfn, f1, f1), true);
        check_bool(run_args2(s, eqfn, f1, f2), false);
    }
    /* Self-referential / too-deep structures -> RANGE (not UB). */
    {
        JValue self = keep(s, j_array_new(s));
        j_array_push(s, self, self);
        CHECK(run_err(s, eqfn, (JValue[]){self, self}, 2) == JR_ERR_RANGE);
        check_error(s, JR_ERR_RANGE, eqfn, 2, 0);
    }
    {
        JValue leaf = B(s, 1);
        JValue d256a = nest_array(s, 256, leaf);
        JValue d256b = nest_array(s, 256, B(s, 1));
        check_bool(run_args2(s, eqfn, d256a, d256b), true);
        JValue d257a = nest_array(s, 257, leaf);
        JValue d257b = nest_array(s, 257, B(s, 1));
        CHECK(run_err(s, eqfn, (JValue[]){d257a, d257b}, 2) ==
              JR_ERR_RANGE);
    }
    /* SEQ_CONTAINS: arrays and tuples, VALUE_EQ semantics, empty => false. */
    {
        JValue needle = keep(s, j_array_new(s));
        j_array_push(s, needle, B(s, 7));
        JValue seq = keep(s, j_array_new(s));
        j_array_push(s, seq, B(s, 1));
        j_array_push(s, seq, needle);
        JValue other = keep(s, j_array_new(s));
        j_array_push(s, other, B(s, 7));
        check_bool(run_args2(s, seqfn, seq, other), true);
        JValue absent = keep(s, j_array_new(s));
        j_array_push(s, absent, B(s, 8));
        check_bool(run_args2(s, seqfn, seq, absent), false);
        JValue tseq = keep(s, j_tuple_new(s, (JValue[]){B(s, 1), needle}, 2));
        check_bool(run_args2(s, seqfn, tseq, other), true);
        JValue etuple = keep(s, j_tuple_new(s, NULL, 0));
        check_bool(run_args2(s, seqfn, etuple, other), false);
        JValue d = keep(s, j_dict_new(s));
        CHECK(run_err(s, seqfn, (JValue[]){d, other}, 2) == JR_ERR_BAD_TAG);
        /* Deep structure inside seq scan -> RANGE. */
        JValue self = keep(s, j_array_new(s));
        j_array_push(s, self, self);
        JValue seqdeep = keep(s, j_array_new(s));
        j_array_push(s, seqdeep, B(s, 1));
        j_array_push(s, seqdeep, self);
        CHECK(run_err(s, seqfn, (JValue[]){seqdeep, self}, 2) ==
              JR_ERR_RANGE);
    }
    /* STR_CONCAT: byte-level, embedded NUL preserved, chainable. */
    {
        JValue cfn = keep(s, binary_fn(s, "str_concat", JO_STR_CONCAT));
        JValue x;
        CHECK(j_string_new(s, "a\0b", 3, &x) == JR_OK);
        x = keep(s, x);
        JValue y = keep(s, mkstr(s, "c"));
        JValue r = run_args2(s, cfn, x, y);
        CHECK(r.tag == JV_STRING);
        CHECK(j_string_len(s, r) == 4);
        CHECK(memcmp(j_string_data(s, r), "a\0bc", 4) == 0);
        JValue rx = run_args2(s, cfn, x, x);
        CHECK(j_string_len(s, rx) == 6);
        CHECK(memcmp(j_string_data(s, rx), "a\0ba\0b", 6) == 0);
        JValue e = keep(s, mkstr(s, ""));
        JValue re = run_args2(s, cfn, e, e);
        CHECK(re.tag == JV_STRING && j_string_len(s, re) == 0);
    }
    j_rt_free(s);
    printf("value_eq_strings: OK\n");
}

/* ---- F2: numeric BIGINT/FLOAT cross-tag equality + membership ---- */

static void test_value_eq_numeric(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue eqfn = keep(s, binary_fn(s, "numeric_value_eq", JO_VALUE_EQ));
    JValue seqfn =
        keep(s, binary_fn(s, "numeric_seq_contains", JO_SEQ_CONTAINS));

    volatile double one = 1.0;
    double nan_v = (one - one) / (one - one);

    /* Scalar BIGINT/FLOAT cross-tag compares numerically (both directions). */
    check_bool(run_args2(s, eqfn, B(s, 1), j_value_float(1.0)), true);
    check_bool(run_args2(s, eqfn, j_value_float(1.0), B(s, 1)), true);
    check_bool(run_args2(s, eqfn, B(s, 1), j_value_float(1.5)), false);
    check_bool(run_args2(s, eqfn, j_value_float(1.5), B(s, 1)), false);
    check_bool(run_args2(s, eqfn, B(s, -1), j_value_float(-1.0)), true);
    check_bool(run_args2(s, eqfn, B(s, -1), j_value_float(1.0)), false);
    check_bool(run_args2(s, eqfn, j_value_float(0.0), B(s, 0)), true);
    check_bool(run_args2(s, eqfn, j_value_float(-0.0), B(s, 0)), true);
    check_bool(run_args2(s, eqfn, B(s, 0), j_value_float(nan_v)), false);
    check_bool(run_args2(s, eqfn, j_value_float(nan_v), B(s, 0)), false);
    /* Same-tag behavior is unchanged. */
    check_bool(run_args2(s, eqfn, B(s, 5), B(s, 5)), true);
    check_bool(run_args2(s, eqfn, B(s, 5), B(s, 6)), false);
    check_bool(run_args2(s, eqfn, j_value_float(1.0), j_value_float(1.0)),
               true);
    check_bool(run_args2(s, eqfn, j_value_float(1.0), j_value_float(2.0)),
               false);
    check_bool(run_args2(s, eqfn, j_value_bool(true), B(s, 1)), false);
    check_bool(run_args2(s, eqfn, j_value_null(), B(s, 0)), false);

    /* Oracle bigint_to_f64 rounding rule: promote the integer to binary64 and
     * compare. 2^53+1 rounds to 2^53; 2^53+2 is exact. */
    {
        JValue p53 = P(s, "9007199254740992");
        JValue p53p1 = P(s, "9007199254740993");
        JValue p53p2 = P(s, "9007199254740994");
        JValue f53 = j_value_float(9007199254740992.0);
        JValue f53p2 = j_value_float(9007199254740994.0);
        check_bool(run_args2(s, eqfn, p53p1, f53), true);
        check_bool(run_args2(s, eqfn, f53, p53p1), true);
        check_bool(run_args2(s, eqfn, p53, f53), true);
        check_bool(run_args2(s, eqfn, p53p2, f53), false);
        check_bool(run_args2(s, eqfn, p53p2, f53p2), true);
        check_bool(run_args2(s, eqfn, p53p1, f53p2), false);
    }
    /* Huge integers overflow to +/-infinity in binary64, exactly like the
     * oracle bigint_to_f64 None fallback. */
    {
        char huge[312];
        huge[0] = '1';
        memset(huge + 1, '0', 309);
        huge[310] = '\0';
        JValue pos_huge = P(s, huge);
        char neg_huge[313];
        neg_huge[0] = '-';
        memcpy(neg_huge + 1, huge, 311);
        JValue neg = P(s, neg_huge);
        check_bool(run_args2(s, eqfn, pos_huge, j_value_float(INFINITY)),
                   true);
        check_bool(run_args2(s, eqfn, j_value_float(INFINITY), pos_huge),
                   true);
        check_bool(run_args2(s, eqfn, pos_huge, j_value_float(-INFINITY)),
                   false);
        check_bool(run_args2(s, eqfn, neg, j_value_float(-INFINITY)), true);
        check_bool(run_args2(s, eqfn, neg, j_value_float(INFINITY)), false);
        check_bool(run_args2(s, eqfn, pos_huge, j_value_float(DBL_MAX)),
                   false);
    }

    /* Seq membership goes through the same deep language-equality channel:
     * float needle against integer tuple/array and vice versa. */
    JValue ti = keep(s, j_tuple_new(s, (JValue[]){B(s, 1), B(s, 2)}, 2));
    JValue tf = keep(s, j_tuple_new(
                            s, (JValue[]){j_value_float(1.0),
                                          j_value_float(2.0)},
                            2));
    JValue ai = keep(s, j_array_new(s));
    j_array_push(s, ai, B(s, 1));
    j_array_push(s, ai, B(s, 2));
    JValue af = keep(s, j_array_new(s));
    j_array_push(s, af, j_value_float(1.0));
    j_array_push(s, af, j_value_float(2.0));
    check_bool(run_args2(s, seqfn, ti, j_value_float(1.0)), true);
    check_bool(run_args2(s, seqfn, ti, j_value_float(2.0)), true);
    check_bool(run_args2(s, seqfn, ti, j_value_float(1.5)), false);
    check_bool(run_args2(s, seqfn, ai, j_value_float(1.0)), true);
    check_bool(run_args2(s, seqfn, ai, j_value_float(2.0)), true);
    check_bool(run_args2(s, seqfn, ai, j_value_float(1.5)), false);
    check_bool(run_args2(s, seqfn, ai, j_value_float(0.0)), false);
    check_bool(run_args2(s, seqfn, tf, B(s, 1)), true);
    check_bool(run_args2(s, seqfn, tf, B(s, 2)), true);
    check_bool(run_args2(s, seqfn, tf, B(s, 3)), false);
    check_bool(run_args2(s, seqfn, af, B(s, 1)), true);
    check_bool(run_args2(s, seqfn, af, B(s, 3)), false);
    /* -0.0 matches integer 0; rounding follows bigint_to_f64 here too. */
    {
        JValue zero_seq = keep(s, j_tuple_new(s, (JValue[]){B(s, 0)}, 1));
        check_bool(run_args2(s, seqfn, zero_seq, j_value_float(-0.0)), true);
        check_bool(run_args2(s, seqfn, zero_seq, j_value_float(0.5)), false);
        JValue rounded =
            keep(s, j_tuple_new(s, (JValue[]){P(s, "9007199254740993")}, 1));
        check_bool(run_args2(s, seqfn, rounded,
                             j_value_float(9007199254740992.0)),
                   true);
        check_bool(run_args2(s, seqfn, rounded,
                             j_value_float(9007199254740994.0)),
                   false);
        JValue nan_seq = keep(s, j_tuple_new(
                                     s, (JValue[]){j_value_float(nan_v)}, 1));
        check_bool(run_args2(s, seqfn, nan_seq, j_value_float(nan_v)), false);
    }
    /* Numeric equality recursion also applies inside nested sequence
     * elements: array{1.0} equals array{1} as a membership needle. */
    {
        JValue inner_i = keep(s, j_array_new(s));
        j_array_push(s, inner_i, B(s, 1));
        JValue outer = keep(s, j_array_new(s));
        j_array_push(s, outer, inner_i);
        JValue inner_f = keep(s, j_array_new(s));
        j_array_push(s, inner_f, j_value_float(1.0));
        check_bool(run_args2(s, seqfn, outer, inner_f), true);
    }

    /* Container equality recurses with the same numeric rule (JO_VALUE_EQ). */
    {
        JValue nested_i = keep(s, j_tuple_new(s, (JValue[]){B(s, 1), ti}, 2));
        JValue nested_f = keep(s, j_tuple_new(
                                     s, (JValue[]){j_value_float(1.0), tf}, 2));
        check_bool(run_args2(s, eqfn, nested_i, nested_f), true);
        JValue nested_bad = keep(s, j_tuple_new(
                                        s, (JValue[]){j_value_float(1.5), tf},
                                        2));
        check_bool(run_args2(s, eqfn, nested_i, nested_bad), false);
        /* Dictionary values compare with language equality, so numeric
         * cross-tag values are equal while keys stay tag-sensitive. */
        JValue dk = keep(s, mkstr(s, "k"));
        bool ins = false;
        JValue dots = keep(s, j_dict_new(s));
        JValue dfloats = keep(s, j_dict_new(s));
        CHECK(j_dict_put(s, dots, dk, ti, &ins) == JR_OK);
        CHECK(j_dict_put(s, dfloats, dk, tf, &ins) == JR_OK);
        check_bool(run_args2(s, eqfn, dots, dfloats), true);
        JValue dother = keep(s, j_dict_new(s));
        JValue tk = keep(s, j_tuple_new(s, (JValue[]){B(s, 1), B(s, 3)}, 2));
        CHECK(j_dict_put(s, dother, dk, tk, &ins) == JR_OK);
        check_bool(run_args2(s, eqfn, dots, dother), false);
    }

    /* RN-B key channel must remain tag-sensitive and hash-consistent
     * (oracle key_eq): int 1 and float 1.0 are distinct keys and lookups do
     * not cross tags. */
    {
        CHECK(!j_value_equal(s, B(s, 1), j_value_float(1.0)));
        JValue st = keep(s, j_set_new(s));
        bool ins = false;
        CHECK(j_set_add(s, st, B(s, 1), &ins) == JR_OK && ins);
        CHECK(j_set_add(s, st, j_value_float(1.0), &ins) == JR_OK && ins);
        CHECK(j_set_len(s, st) == 2);
        CHECK(j_set_add(s, st, j_value_float(1.0), &ins) == JR_OK && !ins);
        CHECK(j_set_add(s, st, B(s, 1), &ins) == JR_OK && !ins);
        bool found = false;
        CHECK(j_set_contains(s, st, j_value_float(2.0), &found) == JR_OK &&
              !found);
        CHECK(j_set_contains(s, st, j_value_float(1.0), &found) == JR_OK &&
              found);
        CHECK(j_set_contains(s, st, B(s, 1), &found) == JR_OK && found);
        bool removed = false;
        CHECK(j_set_remove(s, st, j_value_float(1.0), &removed) == JR_OK &&
              removed);
        CHECK(j_set_contains(s, st, j_value_float(1.0), &found) == JR_OK &&
              !found);
        CHECK(j_set_contains(s, st, B(s, 1), &found) == JR_OK && found);
        CHECK(j_set_len(s, st) == 1);

        JValue d = keep(s, j_dict_new(s));
        JValue v_int = keep(s, mkstr(s, "int"));
        JValue v_flt = keep(s, mkstr(s, "float"));
        JValue v_flt2 = keep(s, mkstr(s, "float2"));
        bool inserted = false;
        CHECK(j_dict_put(s, d, B(s, 1), v_int, &inserted) == JR_OK &&
              inserted);
        CHECK(j_dict_put(s, d, j_value_float(1.0), v_flt, &inserted) ==
                  JR_OK &&
              inserted);
        CHECK(j_dict_len(s, d) == 2);
        JValue got = j_value_null();
        CHECK(j_dict_get(s, d, j_value_float(1.0), &got, &found) == JR_OK &&
              found && j_value_equal(s, got, v_flt));
        got = j_value_null();
        CHECK(j_dict_get(s, d, B(s, 1), &got, &found) == JR_OK && found &&
              j_value_equal(s, got, v_int));
        CHECK(j_dict_contains(s, d, j_value_float(2.0), &found) == JR_OK &&
              !found);
        CHECK(j_dict_put(s, d, j_value_float(1.0), v_flt2, &inserted) ==
                  JR_OK &&
              !inserted);
        CHECK(j_dict_len(s, d) == 2);
        CHECK(j_dict_remove(s, d, B(s, 1), &removed) == JR_OK && removed);
        CHECK(j_dict_contains(s, d, B(s, 1), &found) == JR_OK && !found);
        CHECK(j_dict_contains(s, d, j_value_float(1.0), &found) == JR_OK &&
              found);

        /* Container equality also keeps keys tag-sensitive: {1: ...} !=
         * {1.0: ...}, while a set of ints != set of floats with "equal"
         * numeric values. */
        JValue dki1 = keep(s, j_dict_new(s));
        JValue dki2 = keep(s, j_dict_new(s));
        CHECK(j_dict_put(s, dki1, B(s, 1), v_int, &inserted) == JR_OK);
        CHECK(j_dict_put(s, dki2, j_value_float(1.0), v_int, &inserted) ==
                  JR_OK);
        check_bool(run_args2(s, eqfn, dki1, dki2), false);
        JValue si = keep(s, j_set_new(s));
        JValue sf = keep(s, j_set_new(s));
        CHECK(j_set_add(s, si, B(s, 1), &inserted) == JR_OK);
        CHECK(j_set_add(s, sf, j_value_float(1.0), &inserted) == JR_OK);
        check_bool(run_args2(s, eqfn, si, sf), false);
    }

    j_rt_free(s);
    printf("value_eq_numeric: OK\n");
}

/* ---- Numeric opcodes ---- */

static void check_float(JValue v, double want) {
    CHECK(v.tag == JV_FLOAT);
    if (isnan(want)) {
        CHECK(isnan(v.as.f));
    } else {
        CHECK(v.as.f == want);
    }
}

static void test_numeric(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue divf = keep(s, binary_fn(s, "div", JO_DIV));
    JValue flf = keep(s, binary_fn(s, "floordiv", JO_FLOORDIV));
    JValue modf = keep(s, binary_fn(s, "mod", JO_MOD));
    JValue powf = keep(s, binary_fn(s, "pow", JO_POW));

    /* DIV: always FLOAT; BIGINT and float channels; divide by zero fails. */
    check_float(run_args2(s, divf, B(s, 7), B(s, 2)), 3.5);
    check_float(run_args2(s, divf, B(s, -7), B(s, 2)), -3.5);
    check_float(run_args2(s, divf, P(s, "100000000000000000000"), B(s, 2)),
                5e19);
    check_float(run_args2(s, divf, B(s, 7), j_value_float(2.0)), 3.5);
    check_float(run_args2(s, divf, j_value_float(7.0), B(s, 2)), 3.5);
    check_float(run_args2(s, divf, j_value_float(7.0), B(s, 2)), 3.5);
    CHECK(run_err(s, divf, (JValue[]){B(s, 1), B(s, 0)}, 2) ==
          JR_ERR_DIV_ZERO);
    CHECK(run_err(s, divf, (JValue[]){B(s, 1), j_value_float(0.0)}, 2) ==
          JR_ERR_DIV_ZERO);
    CHECK(run_err(s, divf, (JValue[]){B(s, 1), j_value_float(-0.0)}, 2) ==
          JR_ERR_DIV_ZERO);
    check_error(s, JR_ERR_DIV_ZERO, divf, 2, 0);

    /* FLOORDIV / MOD: floor semantics; both channels. */
    check_big(s, run_args2(s, flf, B(s, 7), B(s, -2)), "-4");
    check_big(s, run_args2(s, flf, B(s, -7), B(s, 2)), "-4");
    check_big(s, run_args2(s, flf, B(s, 7), B(s, 2)), "3");
    check_float(run_args2(s, flf, j_value_float(7.0), j_value_float(2.0)),
                3.0);
    check_float(run_args2(s, flf, j_value_float(-7.0), j_value_float(2.0)),
                -4.0);
    check_float(run_args2(s, flf, B(s, 7), j_value_float(2.0)), 3.0);
    check_float(run_args2(s, flf, j_value_float(-7.0), B(s, 2)), -4.0);
    CHECK(run_err(s, flf, (JValue[]){B(s, 7), B(s, 0)}, 2) ==
          JR_ERR_DIV_ZERO);
    CHECK(run_err(s, flf, (JValue[]){B(s, 7), j_value_float(0.0)}, 2) ==
          JR_ERR_DIV_ZERO);
    check_big(s, run_args2(s, modf, B(s, 7), B(s, -2)), "-1");
    check_big(s, run_args2(s, modf, B(s, -7), B(s, 2)), "1");
    check_big(s, run_args2(s, modf, B(s, 7), B(s, 2)), "1");
    check_big(s, run_args2(s, modf, B(s, -7), B(s, -2)), "-1");
    check_float(run_args2(s, modf, j_value_float(7.0), j_value_float(2.0)),
                1.0);
    check_float(run_args2(s, modf, j_value_float(-7.0), j_value_float(2.0)),
                1.0);
    check_float(run_args2(s, modf, j_value_float(7.0), j_value_float(-2.0)),
                -1.0);
    check_float(run_args2(s, modf, B(s, -7), j_value_float(2.0)), 1.0);
    CHECK(run_err(s, modf, (JValue[]){B(s, 7), B(s, 0)}, 2) ==
          JR_ERR_DIV_ZERO);
    CHECK(run_err(s, modf, (JValue[]){B(s, 7), j_value_float(0.0)}, 2) ==
          JR_ERR_DIV_ZERO);

    /* POW: 0**0 == 1, negative exponent rejected, huge magnitude rejected. */
    check_big(s, run_args2(s, powf, B(s, 0), B(s, 0)), "1");
    check_big(s, run_args2(s, powf, B(s, 2), B(s, 10)), "1024");
    check_big(s, run_args2(s, powf, B(s, -2), B(s, 3)), "-8");
    CHECK(run_err(s, powf, (JValue[]){B(s, 2), B(s, -1)}, 2) ==
          JR_ERR_BAD_VALUE);
    CHECK(run_err(s, powf, (JValue[]){B(s, 2), P(s, "1000000000")}, 2) ==
          JR_ERR_RANGE);
    check_float(run_args2(s, powf, j_value_float(2.0), j_value_float(3.0)),
                8.0);
    check_float(run_args2(s, powf, j_value_float(4.0), j_value_float(0.5)),
                2.0);
    check_float(run_args2(s, powf, j_value_float(-1.0), j_value_float(0.5)),
                NAN);
    check_float(run_args2(s, powf, B(s, 2), j_value_float(3.0)), 8.0);
    check_float(run_args2(s, powf, j_value_float(2.0), B(s, 3)), 8.0);

    /* Bitwise operators: infinite two's complement, BIGINT pair only. */
    JValue andf = keep(s, binary_fn(s, "bit_and", JO_BIT_AND));
    JValue orf = keep(s, binary_fn(s, "bit_or", JO_BIT_OR));
    JValue xorf = keep(s, binary_fn(s, "bit_xor", JO_BIT_XOR));
    JValue invf = keep(s, unary_fn(s, "bit_inv", JO_BIT_INV));
    JValue shlf = keep(s, binary_fn(s, "shl", JO_SHL));
    JValue shrf = keep(s, binary_fn(s, "shr", JO_SHR));
    check_big(s, run_args2(s, andf, B(s, 6), B(s, 3)), "2");
    check_big(s, run_args2(s, andf, B(s, -1), B(s, 5)), "5");
    check_big(s, run_args2(s, andf, B(s, -2), B(s, 3)), "2");
    check_big(s, run_args2(s, orf, B(s, 6), B(s, 3)), "7");
    check_big(s, run_args2(s, orf, B(s, -8), B(s, 3)), "-5");
    check_big(s, run_args2(s, xorf, B(s, 6), B(s, 3)), "5");
    check_big(s, run_args2(s, xorf, B(s, -1), B(s, 0)), "-1");
    check_big(s, run_args2(s, xorf, B(s, -1), B(s, -1)), "0");
    check_big(s, run_ok(s, invf, (JValue[]){B(s, 0)}, 1), "-1");
    check_big(s, run_ok(s, invf, (JValue[]){B(s, 5)}, 1), "-6");
    check_big(s, run_ok(s, invf, (JValue[]){B(s, -1)}, 1), "0");
    check_big(s, run_args2(s, shlf, B(s, 1), B(s, 10)), "1024");
    check_big(s, run_args2(s, shlf, B(s, 1), B(s, 0)), "1");
    CHECK(run_err(s, shlf, (JValue[]){B(s, 1), B(s, -1)}, 2) ==
          JR_ERR_BAD_VALUE);
    CHECK(run_err(s, shlf, (JValue[]){B(s, 1), P(s, "1000000000")}, 2) ==
          JR_ERR_RANGE);
    check_big(s, run_args2(s, shrf, B(s, 1024), B(s, 10)), "1");
    check_big(s, run_args2(s, shrf, B(s, -1), B(s, 100)), "-1");
    check_big(s, run_args2(s, shrf, B(s, 1), P(s, "1000000000")), "0");
    CHECK(run_err(s, shrf, (JValue[]){B(s, 1), B(s, -1)}, 2) ==
          JR_ERR_BAD_VALUE);

    /* Non-numeric operands: BAD_TAG (bool is not numeric). */
    {
        JValue btrue = j_value_bool(true);
        JValue str = keep(s, mkstr(s, "s"));
        JValue badcombos[3];
        badcombos[0] = btrue;
        badcombos[1] = str;
        badcombos[2] = j_value_null();
        for (size_t i = 0; i < 3; ++i) {
            CHECK(run_err(s, divf, (JValue[]){badcombos[i], B(s, 2)}, 2) ==
                  JR_ERR_BAD_TAG);
            CHECK(run_err(s, flf, (JValue[]){B(s, 2), badcombos[i]}, 2) ==
                  JR_ERR_BAD_TAG);
            CHECK(run_err(s, modf, (JValue[]){badcombos[i], B(s, 2)}, 2) ==
                  JR_ERR_BAD_TAG);
            CHECK(run_err(s, powf, (JValue[]){badcombos[i], B(s, 2)}, 2) ==
                  JR_ERR_BAD_TAG);
            CHECK(run_err(s, andf, (JValue[]){badcombos[i], B(s, 2)}, 2) ==
                  JR_ERR_BAD_TAG);
            CHECK(run_err(s, shlf, (JValue[]){badcombos[i], B(s, 2)}, 2) ==
                  JR_ERR_BAD_TAG);
        }
        CHECK(run_err(s, invf, (JValue[]){btrue}, 1) == JR_ERR_BAD_TAG);
        CHECK(run_err(s, invf, (JValue[]){j_value_float(1.0)}, 1) ==
              JR_ERR_BAD_TAG);
        JValue addf = keep(s, binary_fn(s, "add_strings", JO_ADD));
        CHECK(run_err(s, addf, (JValue[]){str, str}, 2) == JR_ERR_BAD_TAG);
    }
    j_rt_free(s);
    printf("numeric: OK\n");
}

/* ---- j_bigint_to_double bridge ---- */

static void test_bigint_to_double(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue z = j_bigint_from_i64(s, 0);
    CHECK(j_bigint_to_double(s, z) == 0.0);
    CHECK(signbit(j_bigint_to_double(s, z)) == 0);
    CHECK(j_bigint_to_double(s, j_bigint_from_i64(s, 42)) == 42.0);
    CHECK(j_bigint_to_double(s, j_bigint_from_i64(s, -42)) == -42.0);
    /* Exact values up to 2^53. */
    CHECK(j_bigint_to_double(s, P(s, "9007199254740992")) ==
          9007199254740992.0);
    /* Round to nearest even at 2^53 + 1 (ties to even) -> 2^53. */
    CHECK(j_bigint_to_double(s, P(s, "9007199254740993")) ==
          9007199254740992.0);
    /* 2^53 + 3 rounds up to 2^53 + 4. */
    CHECK(j_bigint_to_double(s, P(s, "9007199254740995")) ==
          9007199254740996.0);
    /* 2^64 + 1 -> 2^64. */
    CHECK(j_bigint_to_double(s, P(s, "18446744073709551617")) ==
          18446744073709551616.0);
    /* 10^400 overflows to +Inf; negative mirror to -Inf. */
    {
        char huge[403];
        huge[0] = '1';
        memset(huge + 1, '0', 400);
        huge[401] = '\0';
        JValue v;
        CHECK(j_bigint_parse(s, huge, 401, &v) == JR_OK);
        CHECK(isinf(j_bigint_to_double(s, v)) != 0);
        CHECK(j_bigint_to_double(s, v) > 0.0);
        huge[0] = '-';
        huge[1] = '1';
        memset(huge + 2, '0', 400);
        huge[402] = '\0';
        CHECK(j_bigint_parse(s, huge, 402, &v) == JR_OK);
        CHECK(isinf(j_bigint_to_double(s, v)) != 0);
        CHECK(j_bigint_to_double(s, v) < 0.0);
    }
    j_rt_free(s);
    printf("bigint_to_double: OK\n");
}

/* ---- Classes, fields, NEW_OBJECT ---- */

static void test_classes_and_fields(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    const char* bf[1] = {"x"};
    JValue base = keep(s, make_class(s, "Base", j_value_null(), bf, 1));
    const char* df[1] = {"y"};
    JValue der = keep(s, make_class(s, "Der", base, df, 1));
    CHECK(j_class_field_count(s, base) == 1);
    CHECK(j_class_field_count(s, der) == 2);

    /* NOEW_OBJECT: field slots all JV_NULL; class handle round-trip. */
    JValue k[1];
    k[0] = der;
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_CONST, 0);
    E(&c, JO_NEW_OBJECT, 0);
    E(&c, JO_RET, 0);
    JValue nf = keep(s, mkfn(s, "new_der", 0, 0, k, 1, c.w, c.n));
    JValue obj = run_ok(s, nf, NULL, 0);
    CHECK(obj.tag == JV_OBJECT);
    CHECK(((JGcObject*)obj.as.ptr)->kind == OBJ_OBJECT);
    CHECK(j_object_class(s, obj).as.ptr == der.as.ptr);
    CHECK(j_object_field_count(s, obj) == 2);
    CHECK(j_object_get(s, obj, 0).tag == JV_NULL);
    CHECK(j_object_get(s, obj, 1).tag == JV_NULL);
    keep(s, obj);

    /* GET/SET_FIELD: inherited prefix slot + own slot; reference semantics. */
    {
        Code sc;
        sc.n = 0;
        E(&sc, JO_LOAD_LOCAL, 0);
        E(&sc, JO_LOAD_LOCAL, 1);
        E(&sc, JO_SET_FIELD, 0);
        E(&sc, JO_LOAD_LOCAL, 0);
        E(&sc, JO_LOAD_LOCAL, 1);
        E(&sc, JO_SET_FIELD, 1);
        E(&sc, JO_LOAD_LOCAL, 0);
        E(&sc, JO_GET_FIELD, 1);
        E(&sc, JO_RET, 0);
        JValue sf =
            keep(s, mkfn(s, "set_fields", 2, 2, NULL, 0, sc.w, sc.n));
        JValue v = B(s, 123);
        JValue args[2];
        args[0] = obj;
        args[1] = v;
        JValue got = run_ok(s, sf, args, 2);
        check_big(s, got, "123");
        check_big(s, j_object_get(s, obj, 0), "123");
        check_big(s, j_object_get(s, obj, 1), "123");
        /* Read through a different bytecode function. */
        Code gc;
        gc.n = 0;
        E(&gc, JO_LOAD_LOCAL, 0);
        E(&gc, JO_GET_FIELD, 0);
        E(&gc, JO_RET, 0);
        JValue gf = keep(s, mkfn(s, "get_field0", 1, 1, NULL, 0, gc.w, gc.n));
        JValue a1[1];
        a1[0] = obj;
        check_big(s, run_ok(s, gf, a1, 1), "123");
        /* Out-of-range slot -> RANGE for both GET and SET. */
        Code rc1;
        rc1.n = 0;
        E(&rc1, JO_LOAD_LOCAL, 0);
        E(&rc1, JO_GET_FIELD, 2);
        E(&rc1, JO_RET, 0);
        JValue rget =
            keep(s, mkfn(s, "get_field_oob", 1, 1, NULL, 0, rc1.w, rc1.n));
        CHECK(run_err(s, rget, a1, 1) == JR_ERR_RANGE);
        check_error(s, JR_ERR_RANGE, rget, 1, 0);
        JValue a2[2];
        a2[0] = obj;
        a2[1] = v;
        Code rc2;
        rc2.n = 0;
        E(&rc2, JO_LOAD_LOCAL, 0);
        E(&rc2, JO_LOAD_LOCAL, 1);
        E(&rc2, JO_SET_FIELD, 2);
        E(&rc2, JO_RET, 0);
        JValue rset =
            keep(s, mkfn(s, "set_field_oob", 2, 2, NULL, 0, rc2.w, rc2.n));
        CHECK(run_err(s, rset, a2, 2) == JR_ERR_RANGE);
        check_big(s, j_object_get(s, obj, 1), "123");
        /* Non-OBJ_OBJECT receivers: float, throwable, class handle. */
        Code tg;
        tg.n = 0;
        E(&tg, JO_LOAD_LOCAL, 0);
        E(&tg, JO_GET_FIELD, 0);
        E(&tg, JO_RET, 0);
        JValue tget =
            keep(s, mkfn(s, "get_field_tag", 1, 1, NULL, 0, tg.w, tg.n));
        JValue throwable = keep(s, j_throwable_new(s, base,
                                                   j_value_null(),
                                                   j_value_null()));
        JValue badrecv[3];
        badrecv[0] = j_value_float(1.0);
        badrecv[1] = throwable;
        badrecv[2] = base;
        for (size_t i = 0; i < 3; ++i) {
            CHECK(run_err(s, tget, &badrecv[i], 1) == JR_ERR_BAD_TAG);
        }
    }
    j_rt_free(s);
    printf("classes_fields: OK\n");
}

/* Build LOAD_LOCAL 0; IS_KIND/HAS_TRAIT const[0]; RET. */
static JValue probe_predicate_fn(JState* s, const char* name, JValue constant,
                                 JOp op) {
    JValue k[1];
    k[0] = constant;
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_LOCAL, 0);
    E(&c, op, 0);
    E(&c, JO_RET, 0);
    return keep(s, mkfn(s, name, 1, 1, k, 1, c.w, c.n));
}

static void test_static_kind_trait_interfaces(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* ---- Static fields ---- */
    const char* f0[1] = {"v"};
    JValue base = keep(s, make_class(s, "SBase", j_value_null(), f0, 1));
    JValue snames[2];
    snames[0] = S(s, "count");
    snames[1] = S(s, "label");
    j_class_set_static_table(s, base, snames, 2);
    CHECK(j_class_static_count(s, base) == 2);
    CHECK(j_class_static_at(s, base, 0).tag == JV_NULL);
    CHECK(j_class_static_at(s, base, 1).tag == JV_NULL);
    j_class_set_static_value(s, base, 1, S(s, "base-label"));
    CHECK(j_string_equal(s, j_class_static_at(s, base, 1),
                         S(s, "base-label")));

    JValue kbase[1];
    kbase[0] = base;
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_CONST, 0);
    E(&c, JO_LOAD_LOCAL, 0);
    E(&c, JO_SET_STATIC, 0);
    E(&c, JO_LOAD_CONST, 0);
    E(&c, JO_GET_STATIC, 0);
    E(&c, JO_RET, 0);
    JValue setget =
        keep(s, mkfn(s, "static_setget", 1, 1, kbase, 1, c.w, c.n));
    JValue eleven = B(s, 11);
    JValue got = run_ok(s, setget, &eleven, 1);
    check_big(s, got, "11");
    check_big(s, j_class_static_at(s, base, 0), "11");

    /* Owner resolution: subclass name resolves to the declaring base slot. */
    JValue sub = keep(s, make_class(s, "SDer", base, NULL, 0));
    JValue onames[1];
    onames[0] = S(s, "own");
    j_class_set_static_table(s, sub, onames, 1);
    CHECK(j_class_static_count(s, sub) == 1);
    JValue owner = j_value_null();
    size_t slot = 999;
    bool found = false;
    JValue cname = keep(s, mkstr(s, "count"));
    CHECK(j_class_static_index(s, sub, cname, &owner, &slot, &found) ==
          JR_OK);
    CHECK(found && owner.tag == JV_OBJECT && owner.as.ptr == base.as.ptr &&
          slot == 0);
    /* Access inherited static through the owner (declaring class). */
    j_class_set_static_value(s, owner, slot, B(s, 77));
    check_big(s, j_class_static_at(s, base, 0), "77");
    CHECK(j_class_static_index(s, sub, onames[0], &owner, &slot, &found) ==
          JR_OK);
    CHECK(found && owner.as.ptr == sub.as.ptr && slot == 0);
    /* Two classes keep separate own buffers. */
    j_class_set_static_value(s, sub, 0, B(s, 3));
    check_big(s, j_class_static_at(s, sub, 0), "3");
    check_big(s, j_class_static_at(s, base, 0), "77");
    /* Missing name: found=false; out/owner untouched. */
    {
        JValue missing = keep(s, mkstr(s, "nope"));
        JValue o2 = sentinel_value();
        size_t s2 = 424242;
        bool f2 = true;
        CHECK(j_class_static_index(s, sub, missing, &o2, &s2, &f2) ==
              JR_OK);
        CHECK(!f2);
        CHECK(o2.tag == JV_BOOL && o2.as.b == true);
        CHECK(s2 == 424242);
        /* Non-string name: BAD_TAG with zero writes. */
        JValue o3 = sentinel_value();
        size_t s3 = 424242;
        bool f3 = true;
        CHECK(j_class_static_index(s, sub, B(s, 1), &o3, &s3, &f3) ==
              JR_ERR_BAD_TAG);
        CHECK(o3.tag == JV_BOOL && o3.as.b == true);
        CHECK(s3 == 424242);
        CHECK(f3 == true);
    }
    /* Bytecode GET_STATIC/SET_STATIC range and tag errors. */
    {
        Code rc;
        rc.n = 0;
        E(&rc, JO_LOAD_CONST, 0);
        E(&rc, JO_GET_STATIC, 9);
        E(&rc, JO_RET, 0);
        JValue ob =
            keep(s, mkfn(s, "get_static_oob", 0, 0, kbase, 1, rc.w, rc.n));
        CHECK(run_err(s, ob, NULL, 0) == JR_ERR_RANGE);
        check_error(s, JR_ERR_RANGE, ob, 1, 0);
        Code rc2;
        rc2.n = 0;
        E(&rc2, JO_LOAD_CONST, 0);
        E(&rc2, JO_LOAD_LOCAL, 0);
        E(&rc2, JO_SET_STATIC, 9);
        E(&rc2, JO_RET, 0);
        JValue os = keep(
            s, mkfn(s, "set_static_oob", 1, 1, kbase, 1, rc2.w, rc2.n));
        JValue args[1];
        args[0] = B(s, 5);
        CHECK(run_err(s, os, args, 1) == JR_ERR_RANGE);
        JValue badrecv = j_value_float(1.0);
        rc.n = 0;
        E(&rc, JO_LOAD_LOCAL, 0);
        E(&rc, JO_GET_STATIC, 0);
        E(&rc, JO_RET, 0);
        JValue tg = keep(
            s, mkfn(s, "get_static_tag", 1, 1, kbase, 1, rc.w, rc.n));
        CHECK(run_err(s, tg, &badrecv, 1) == JR_ERR_BAD_TAG);
    }

    /* ---- IS_KIND chain, wildcard and interfaces ---- */
    const char* flds[1] = {"f"};
    JValue gb = keep(s, make_class(s, "GB", j_value_null(), flds, 1));
    JValue mb = keep(s, make_class(s, "MB", gb, NULL, 0));
    JValue lf = keep(s, make_class(s, "LF", mb, NULL, 0));
    JValue other = keep(s, make_class(s, "Other", j_value_null(), NULL, 0));
    JValue lfobj = keep(s, j_object_new(s, lf));
    JValue otherobj = keep(s, j_object_new(s, other));
    JValue is_lf = probe_predicate_fn(s, "is_lf", lf, JO_IS_KIND);
    JValue is_mb = probe_predicate_fn(s, "is_mb", mb, JO_IS_KIND);
    JValue is_gb = probe_predicate_fn(s, "is_gb", gb, JO_IS_KIND);
    JValue is_other = probe_predicate_fn(s, "is_other", other, JO_IS_KIND);
    JValue is_any =
        probe_predicate_fn(s, "is_any", j_value_null(), JO_IS_KIND);
    check_bool(run_ok(s, is_lf, &lfobj, 1), true);
    check_bool(run_ok(s, is_mb, &lfobj, 1), true);
    check_bool(run_ok(s, is_gb, &lfobj, 1), true);
    check_bool(run_ok(s, is_other, &lfobj, 1), false);
    check_bool(run_ok(s, is_other, &otherobj, 1), true);
    check_bool(run_ok(s, is_any, &lfobj, 1), true);
    check_bool(run_ok(s, is_any, &otherobj, 1), true);
    /* Wildcard only accepts real object instances. */
    {
        JValue arr = keep(s, j_array_new(s));
        JValue throwable =
            keep(s, j_throwable_new(s, gb, j_value_null(), j_value_null()));
        JValue noninst[6];
        noninst[0] = j_value_null();
        noninst[1] = B(s, 1);
        noninst[2] = j_value_float(1.0);
        noninst[3] = arr;
        noninst[4] = throwable;
        noninst[5] = gb; /* a class handle is not an instance */
        for (size_t i = 0; i < 6; ++i) {
            check_bool(run_ok(s, is_any, &noninst[i], 1), false);
        }
        check_bool(run_ok(s, is_gb, &noninst[4], 1), false);
        check_bool(run_ok(s, is_gb, &noninst[3], 1), false);
    }
    JValue iparent = keep(s, make_class(s, "IParent", j_value_null(), NULL, 0));
    j_class_set_interface(s, iparent);
    JValue ichild = keep(s, make_class(s, "IChild", j_value_null(), NULL, 0));
    j_class_set_interface(s, ichild);
    JValue iparents[1];
    iparents[0] = iparent;
    j_class_set_interfaces(s, ichild, iparents, 1);
    JValue impl = keep(s, make_class(s, "Impl", j_value_null(), NULL, 0));
    JValue ichildren[1];
    ichildren[0] = ichild;
    j_class_set_interfaces(s, impl, ichildren, 1);
    JValue implsub = keep(s, make_class(s, "ImplSub", impl, NULL, 0));
    JValue implobj = keep(s, j_object_new(s, impl));
    JValue implsubobj = keep(s, j_object_new(s, implsub));
    CHECK(j_class_implements(s, impl, ichild));
    CHECK(j_class_implements(s, impl, iparent));
    CHECK(j_class_implements(s, implsub, ichild));
    CHECK(j_class_implements(s, implsub, iparent));
    CHECK(!j_class_implements(s, other, ichild));
    JValue is_ichild = probe_predicate_fn(s, "is_ichild", ichild, JO_IS_KIND);
    JValue is_iparent =
        probe_predicate_fn(s, "is_iparent", iparent, JO_IS_KIND);
    check_bool(run_ok(s, is_ichild, &implobj, 1), true);
    check_bool(run_ok(s, is_iparent, &implobj, 1), true);
    check_bool(run_ok(s, is_ichild, &implsubobj, 1), true);
    check_bool(run_ok(s, is_iparent, &implsubobj, 1), true);
    check_bool(run_ok(s, is_ichild, &otherobj, 1), false);
    /* Abstract target: concrete subclass instances still match. */
    JValue abs = keep(s, make_class(s, "Abs", j_value_null(), NULL, 0));
    j_class_set_abstract(s, abs);
    JValue absub = keep(s, make_class(s, "AbsSub", abs, NULL, 0));
    JValue alsobj = keep(s, j_object_new(s, absub));
    JValue is_abs = probe_predicate_fn(s, "is_abs", abs, JO_IS_KIND);
    check_bool(run_ok(s, is_abs, &alsobj, 1), true);
    CHECK(j_class_is_abstract(s, abs));
    CHECK(j_class_is_interface(s, ichild));
    /* NEW_OBJECT of abstract/interface classes -> BAD_TAG. */
    {
        JValue kabs[1];
        kabs[0] = abs;
        Code nc;
        nc.n = 0;
        E(&nc, JO_LOAD_CONST, 0);
        E(&nc, JO_NEW_OBJECT, 0);
        E(&nc, JO_RET, 0);
        JValue nabs =
            keep(s, mkfn(s, "new_abstract", 0, 0, kabs, 1, nc.w, nc.n));
        CHECK(run_err(s, nabs, NULL, 0) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, nabs, 1, 0);
        JValue kif[1];
        kif[0] = ichild;
        nc.n = 0;
        E(&nc, JO_LOAD_CONST, 0);
        E(&nc, JO_NEW_OBJECT, 0);
        E(&nc, JO_RET, 0);
        JValue nif =
            keep(s, mkfn(s, "new_interface", 0, 0, kif, 1, nc.w, nc.n));
        CHECK(run_err(s, nif, NULL, 0) == JR_ERR_BAD_TAG);
    }

    /* ---- HAS_TRAIT: direct traits along the base chain ---- */
    JValue tbase = keep(s, make_class(s, "TBase", j_value_null(), NULL, 0));
    JValue tnames[1];
    tnames[0] = S(s, "TBase");
    j_class_set_trait_names(s, tbase, tnames, 1);
    JValue tder = keep(s, make_class(s, "TDer", tbase, NULL, 0));
    JValue tders[1];
    tders[0] = S(s, "TOwn");
    j_class_set_trait_names(s, tder, tders, 1);
    JValue tbaseobj = keep(s, j_object_new(s, tbase));
    JValue tderobj = keep(s, j_object_new(s, tder));
    JValue has_base = probe_predicate_fn(s, "has_TBase", S(s, "TBase"),
                                         JO_HAS_TRAIT);
    JValue has_own = probe_predicate_fn(s, "has_TOwn", S(s, "TOwn"),
                                        JO_HAS_TRAIT);
    JValue has_none = probe_predicate_fn(s, "has_None", S(s, "TCompose"),
                                         JO_HAS_TRAIT);
    check_bool(run_ok(s, has_base, &tbaseobj, 1), true);
    check_bool(run_ok(s, has_own, &tbaseobj, 1), false);
    check_bool(run_ok(s, has_base, &tderobj, 1), true);
    check_bool(run_ok(s, has_own, &tderobj, 1), true);
    check_bool(run_ok(s, has_none, &tderobj, 1), false);
    {
        JValue throwable =
            keep(s, j_throwable_new(s, gb, j_value_null(), j_value_null()));
        JValue arr = keep(s, j_array_new(s));
        JValue noninst[5];
        noninst[0] = j_value_null();
        noninst[1] = B(s, 1);
        noninst[2] = arr;
        noninst[3] = throwable;
        noninst[4] = tder;
        for (size_t i = 0; i < 5; ++i) {
            check_bool(run_ok(s, has_base, &noninst[i], 1), false);
        }
    }
    j_rt_free(s);
    printf("static_kind_trait_interfaces: OK\n");
}

/* ---- Method tables, dispatch, super, bound methods, native methods ---- */

static JValue method_const_fn(JState* s, const char* name, int64_t v) {
    JValue k[1];
    k[0] = B(s, v);
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_CONST, 0);
    E(&c, JO_RET, 0);
    return keep(s, mkfn(s, name, 1, 1, k, 1, c.w, c.n));
}

static JValue method_self_fn(JState* s, const char* name) {
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_LOCAL, 0);
    E(&c, JO_RET, 0);
    return keep(s, mkfn(s, name, 1, 1, NULL, 0, c.w, c.n));
}

/* arity-1 method body: LOAD_LOCAL0; LOAD_CONST "target"; LOAD_SUPER; CALL 0. */
static JValue method_super_fn(JState* s, const char* name,
                              const char* target) {
    JValue k[1];
    k[0] = S(s, target);
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_LOCAL, 0);
    E(&c, JO_LOAD_SUPER, 0);
    E(&c, JO_CALL, 0);
    E(&c, JO_RET, 0);
    return keep(s, mkfn(s, name, 1, 1, k, 1, c.w, c.n));
}

/* Caller with one receiver argument: recv.<method>(locals[1..argc]). */
static JValue method_caller(JState* s, const char* fnname, const char* method,
                            size_t argc) {
    JValue k[1];
    k[0] = S(s, method);
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_LOCAL, 0);
    E(&c, JO_LOAD_METHOD, 0);
    for (size_t i = 0; i < argc; ++i) {
        E(&c, JO_LOAD_LOCAL, (uint32_t)(1 + i));
    }
    E(&c, JO_CALL, (uint32_t)argc);
    E(&c, JO_RET, 0);
    return keep(
        s, mkfn(s, fnname, 1 + argc, 1 + argc, k, 1, c.w, c.n));
}

static JVmExEntry mkex(uint32_t start, uint32_t end, uint32_t handler,
                       JVmExKind kind, uint32_t cls_const) {
    JVmExEntry e;
    e.start = start;
    e.end = end;
    e.handler = handler;
    e.kind = (uint32_t)kind;
    e.cls_const = cls_const;
    return e;
}

static int g_native_argc = -1;

static JResult native_capture_arg(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)s;
    g_native_argc = (int)argc;
    if (argc != 1) return JR_ERR_ARITY;
    *out = args[0];
    return JR_OK;
}

static JResult native_throw_arg(JState* s, const JValue* args, size_t argc,
                                JValue* out) {
    (void)s;
    if (argc != 1) return JR_ERR_BAD_TAG;
    *out = args[0];
    return JR_ERR_THROWN;
}

static JValue make_native(JState* s, const char* name, size_t arity,
                          JNativeFn cb) {
    JValue nm = mkstr(s, name);
    JValue fn = j_function_new(s, nm, arity, false, cb);
    CHECK(fn.tag == JV_FUNCTION);
    return keep(s, fn);
}

static void test_methods_basic(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue gb = keep(s, make_class(s, "GB", j_value_null(), NULL, 0));
    JValue mb = keep(s, make_class(s, "MB", gb, NULL, 0));
    JValue lf = keep(s, make_class(s, "LF", mb, NULL, 0));

    JValue nm = S(s, "m");
    JValue nonly = S(s, "onlygb");
    JValue nid = S(s, "id");
    JValue nm2 = S(s, "m2");
    JValue fgb = method_const_fn(s, "GB::m", 1);
    JValue fonly = method_const_fn(s, "GB::onlygb", 7);
    JValue fid = method_self_fn(s, "GB::id");
    JValue gnames[3];
    gnames[0] = nm;
    gnames[1] = nonly;
    gnames[2] = nid;
    JValue gfns[3];
    gfns[0] = fgb;
    gfns[1] = fonly;
    gfns[2] = fid;
    j_class_set_method_table(s, gb, gnames, gfns, 3);

    JValue fmb = method_const_fn(s, "MB::m", 2);
    JValue fmb2 = method_super_fn(s, "MB::m2", "m");
    j_vm_function_set_super_target(s, fmb2, gb);
    JValue mbnames[2];
    mbnames[0] = nm;
    mbnames[1] = nm2;
    JValue mbfns[2];
    mbfns[0] = fmb;
    mbfns[1] = fmb2;
    j_class_set_method_table(s, mb, mbnames, mbfns, 2);

    JValue fsup = method_super_fn(s, "LF::m", "m");
    j_vm_function_set_super_target(s, fsup, mb);
    JValue lfnames[1];
    lfnames[0] = nm;
    j_class_set_method_table(s, lf, lfnames, &fsup, 1);

    /* Method table queries: chain lookup, first hit wins, missing is NULL. */
    CHECK(j_class_find_method(s, lf, nm).as.ptr == fsup.as.ptr);
    CHECK(j_class_find_method(s, mb, nm).as.ptr == fmb.as.ptr);
    CHECK(j_class_find_method(s, gb, nm).as.ptr == fgb.as.ptr);
    CHECK(j_class_find_method(s, lf, nonly).as.ptr == fonly.as.ptr);
    CHECK(j_class_find_method(s, gb, nm2).tag == JV_NULL);
    CHECK(j_vm_function_super_target(s, fsup).as.ptr == mb.as.ptr);
    CHECK(j_vm_function_super_target(s, fmb).tag == JV_NULL);

    JValue gbo = keep(s, j_object_new(s, gb));
    JValue mbo = keep(s, j_object_new(s, mb));
    JValue lfo = keep(s, j_object_new(s, lf));
    JValue callm = method_caller(s, "call_m", "m", 0);
    check_big(s, run_ok(s, callm, &gbo, 1), "1");
    check_big(s, run_ok(s, callm, &mbo, 1), "2");
    check_big(s, run_ok(s, callm, &lfo, 1), "2"); /* LF.m -> super MB.m */
    JValue callonly = method_caller(s, "call_onlygb", "onlygb", 0);
    check_big(s, run_ok(s, callonly, &lfo, 1), "7");
    /* Independent super targets: MB.m2 -> GB.m; LF inherits m2. */
    JValue callm2 = method_caller(s, "call_m2", "m2", 0);
    check_big(s, run_ok(s, callm2, &mbo, 1), "1");
    check_big(s, run_ok(s, callm2, &lfo, 1), "1");
    /* Receiver is injected into local slot 0. */
    JValue callid = method_caller(s, "call_id", "id", 0);
    JValue selfgot = run_ok(s, callid, &lfo, 1);
    CHECK(selfgot.tag == JV_OBJECT && selfgot.as.ptr == lfo.as.ptr);

    /* LOAD_METHOD missing -> NOT_FOUND; receiver type -> BAD_TAG. */
    JValue callnope = method_caller(s, "call_nope", "nope", 0);
    CHECK(run_err(s, callnope, &lfo, 1) == JR_ERR_NOT_FOUND);
    check_error(s, JR_ERR_NOT_FOUND, callnope, 1, 0);
    JValue noninst = B(s, 3);
    CHECK(run_err(s, callm, &noninst, 1) == JR_ERR_BAD_TAG);
    check_error(s, JR_ERR_BAD_TAG, callm, 1, 0);
    /* LOAD_METHOD const non-string (after validation) -> BAD_ENCODING. */
    {
        JValue badconst = keep(s, method_caller(s, "call_m_const", "m", 0));
        CHECK(j_vm_validate(s, badconst) == JR_OK);
        j_vm_function_set_const(s, badconst, 0, B(s, 1));
        CHECK(run_err(s, badconst, &lfo, 1) == JR_ERR_BAD_ENCODING);
        check_error(s, JR_ERR_BAD_ENCODING, badconst, 1, 0);
    }
    /* LOAD_SUPER with no super_target -> BAD_STATE. */
    {
        JValue k[1];
        k[0] = S(s, "m");
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_SUPER, 0);
        E(&c, JO_CALL, 0);
        E(&c, JO_RET, 0);
        JValue nosup = keep(s, mkfn(s, "super_none", 1, 1, k, 1, c.w, c.n));
        CHECK(run_err(s, nosup, &lfo, 1) == JR_ERR_BAD_STATE);
        check_error(s, JR_ERR_BAD_STATE, nosup, 1, 0);
        /* Same, but super target is a class with no such method. */
        JValue empty = keep(s, make_class(s, "NoSuchSuper", j_value_null(),
                                         NULL, 0));
        JValue smiss = keep(s, mkfn(s, "super_miss", 1, 1, k, 1, c.w, c.n));
        j_vm_function_set_super_target(s, smiss, empty);
        CHECK(run_err(s, smiss, &lfo, 1) == JR_ERR_NOT_FOUND);
        CHECK(j_vm_function_super_target(s, smiss).as.ptr == empty.as.ptr);
        /* Non-string const replaced after validation -> BAD_ENCODING. */
        JValue sbad = keep(s, mkfn(s, "super_badconst", 1, 1, k, 1, c.w,
                                   c.n));
        CHECK(j_vm_validate(s, sbad) == JR_OK);
        j_vm_function_set_const(s, sbad, 0, B(s, 2));
        CHECK(run_err(s, sbad, &lfo, 1) == JR_ERR_BAD_ENCODING);
    }
    /* Method arity rule: declared args + receiver must equal arity. */
    {
        JValue c1 = keep(s, method_caller(s, "call_m_arity", "m", 1));
        JValue extra = B(s, 9);
        CHECK(run_err(s, c1, (JValue[]){lfo, extra}, 2) == JR_ERR_ARITY);
        check_error(s, JR_ERR_ARITY, c1, 3, 0);
    }

    /* Bound method values: fresh identity on every LOAD_METHOD. */
    {
        JValue k[1];
        k[0] = nm;
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_METHOD, 0);
        E(&c, JO_RET, 0);
        JValue bindfn = keep(s, mkfn(s, "bind_m", 1, 1, k, 1, c.w, c.n));
        JValue bm1 = run_ok(s, bindfn, &lfo, 1);
        JValue bm2 = run_ok(s, bindfn, &lfo, 1);
        CHECK(bm1.tag == JV_OBJECT && bm1.as.ptr != NULL);
        CHECK(((JGcObject*)bm1.as.ptr)->kind == OBJ_METHOD);
        CHECK(bm1.as.ptr != bm2.as.ptr);
        JValue bmeq = keep(s, binary_fn(s, "bound_eq", JO_EQ));
        check_bool(run_args2(s, bmeq, bm1, bm1), true);
        check_bool(run_args2(s, bmeq, bm1, bm2), false);
        /* Two separate LOAD_METHODs compared by bytecode EQ -> false. */
        Code eqc;
        eqc.n = 0;
        E(&eqc, JO_LOAD_LOCAL, 0);
        E(&eqc, JO_LOAD_METHOD, 0);
        E(&eqc, JO_LOAD_LOCAL, 0);
        E(&eqc, JO_LOAD_METHOD, 0);
        E(&eqc, JO_EQ, 0);
        E(&eqc, JO_RET, 0);
        JValue bmeq2 =
            keep(s, mkfn(s, "bound_eq_twice", 1, 1, k, 1, eqc.w, eqc.n));
        check_bool(run_ok(s, bmeq2, &lfo, 1), false);
        /* Call a stored bound method through a local. */
        Code cb;
        cb.n = 0;
        E(&cb, JO_LOAD_LOCAL, 0);
        E(&cb, JO_CALL, 0);
        E(&cb, JO_RET, 0);
        JValue callb = keep(s, mkfn(s, "call_bound", 1, 1, NULL, 0, cb.w,
                                    cb.n));
        check_big(s, run_ok(s, callb, &bm1, 1), "2");
        /* Store the bound method in a container and in an object field. */
        JValue arr = keep(s, j_array_new(s));
        j_array_push(s, arr, bm1);
        JValue akg[1];
        akg[0] = B(s, 0);
        Code ac;
        ac.n = 0;
        E(&ac, JO_LOAD_LOCAL, 0);
        E(&ac, JO_LOAD_CONST, 0);
        E(&ac, JO_ARRAY_GET, 0);
        E(&ac, JO_CALL, 0);
        E(&ac, JO_RET, 0);
        JValue callb2 =
            keep(s, mkfn(s, "call_bound_from_array", 1, 1, akg, 1, ac.w,
                         ac.n));
        check_big(s, run_ok(s, callb2, &arr, 1), "2");
        const char* hf[1] = {"cb"};
        JValue holder = keep(s, make_class(s, "Holder", j_value_null(), hf, 1));
        JValue hobj = keep(s, j_object_new(s, holder));
        j_object_set(s, hobj, 0, bm1);
        Code fc;
        fc.n = 0;
        E(&fc, JO_LOAD_LOCAL, 0);
        E(&fc, JO_GET_FIELD, 0);
        E(&fc, JO_CALL, 0);
        E(&fc, JO_RET, 0);
        JValue callb3 = keep(s, mkfn(s, "call_bound_from_field", 1, 1, NULL, 0,
                                     fc.w, fc.n));
        check_big(s, run_ok(s, callb3, &hobj, 1), "2");
        /* Receiver is a real instance: field slot access on receiver works. */
    }
    /* Bytecode method with a declared argument: x + 1 via receiver method. */
    {
        JValue k[1];
        k[0] = B(s, 1);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_ADD, 0);
        E(&c, JO_RET, 0);
        JValue add1 = keep(s, mkfn(s, "Add::add1", 2, 2, k, 1, c.w, c.n));
        JValue cls = keep(s, make_class(s, "Add", j_value_null(), NULL, 0));
        JValue addn[1];
        addn[0] = S(s, "add1");
        j_class_set_method_table(s, cls, addn, &add1, 1);
        JValue obj = keep(s, j_object_new(s, cls));
        JValue calladd = method_caller(s, "call_add1", "add1", 1);
        JValue five = B(s, 5);
        check_big(s, run_ok(s, calladd, (JValue[]){obj, five}, 2), "6");
        /* Calling through a stored bound method with one argument. */
        JValue k2[1];
        k2[0] = addn[0];
        Code bc;
        bc.n = 0;
        E(&bc, JO_LOAD_LOCAL, 0);
        E(&bc, JO_LOAD_METHOD, 0);
        E(&bc, JO_RET, 0);
        JValue bindadd =
            keep(s, mkfn(s, "bind_add1", 1, 1, k2, 1, bc.w, bc.n));
        JValue bm = run_ok(s, bindadd, &obj, 1);
        Code cc;
        cc.n = 0;
        E(&cc, JO_LOAD_LOCAL, 0);
        E(&cc, JO_LOAD_LOCAL, 1);
        E(&cc, JO_CALL, 1);
        E(&cc, JO_RET, 0);
        JValue callwitharg =
            keep(s, mkfn(s, "call_bound_arg", 2, 2, NULL, 0, cc.w, cc.n));
        check_big(s, run_ok(s, callwitharg, (JValue[]){bm, five}, 2), "6");
    }

    /* Native methods: receiver consumed, not injected into declared args. */
    {
        JValue ncls = keep(s, make_class(s, "NCls", j_value_null(), NULL, 0));
        JValue cap = make_native(s, "native_cap", 1, native_capture_arg);
        JValue nnames[1];
        nnames[0] = S(s, "cap");
        j_class_set_method_table(s, ncls, nnames, &cap, 1);
        JValue nobj = keep(s, j_object_new(s, ncls));
        JValue callcap = method_caller(s, "call_cap", "cap", 1);
        JValue seventyseven = B(s, 77);
        g_native_argc = -1;
        JValue r = run_ok(s, callcap, (JValue[]){nobj, seventyseven}, 2);
        check_big(s, r, "77");
        CHECK(g_native_argc == 1);
        /* Native arity error passes through unchanged. */
        JValue callcap0 = method_caller(s, "call_cap0", "cap", 0);
        CHECK(run_err(s, callcap0, &nobj, 1) == JR_ERR_ARITY);
    }
    /* Bytecode method throwing a language exception is caught at CALL. */
    {
        JValue ncls = keep(s, make_class(s, "ThrowCls", j_value_null(), NULL, 0));
        JValue throwable = keep(s, j_throwable_new(
                                       s, ncls, j_value_null(), j_value_null()));
        JValue kt[1];
        kt[0] = throwable;
        Code tc;
        tc.n = 0;
        E(&tc, JO_LOAD_CONST, 0);
        E(&tc, JO_THROW, 0);
        JValue boom = keep(s, mkfn(s, "ThrowCls::boom", 1, 1, kt, 1, tc.w,
                                   tc.n));
        JValue tn[1];
        tn[0] = S(s, "boom");
        j_class_set_method_table(s, ncls, tn, &boom, 1);
        JValue k[3];
        k[0] = tn[0];
        k[1] = j_value_null(); /* wildcard handler class */
        k[2] = B(s, 99);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_METHOD, 0);
        E(&c, JO_CALL, 0);
        E(&c, JO_RET, 0);
        E(&c, JO_POP, 0);
        E(&c, JO_LOAD_CONST, 2);
        E(&c, JO_RET, 0);
        JValue catcher = keep(s, mkfn(s, "catch_method_throw", 1, 1, k, 3,
                                      c.w, c.n));
        JVmExEntry ex = mkex(0, 4, 5, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, catcher, &ex, 1);
        JValue obj = keep(s, j_object_new(s, ncls));
        check_big(s, run_ok(s, catcher, &obj, 1), "99");
    }
    j_rt_free(s);
    printf("methods_basic: OK\n");
}

/* ---- CALL_TUPLE and variadic bytecode calls ---- */

static JValue caller_with_arity(JState* s, const char* name, JValue callee,
                                size_t argc) {
    JValue k[1];
    k[0] = callee;
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_CONST, 0);
    for (size_t i = 0; i < argc; ++i) {
        E(&c, JO_LOAD_LOCAL, (uint32_t)i);
    }
    E(&c, JO_CALL, (uint32_t)argc);
    E(&c, JO_RET, 0);
    return keep(s, mkfn(s, name, argc, argc, k, 1, c.w, c.n));
}

static JValue bind_name_fn(JState* s, const char* fnname, const char* method) {
    JValue k[1];
    k[0] = S(s, method);
    Code c;
    c.n = 0;
    E(&c, JO_LOAD_LOCAL, 0);
    E(&c, JO_LOAD_METHOD, 0);
    E(&c, JO_RET, 0);
    return keep(s, mkfn(s, fnname, 1, 1, k, 1, c.w, c.n));
}

static void test_call_tuple_variadic(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Plain bytecode callee: sum2(a, b) = a + b. */
    Code sc;
    sc.n = 0;
    E(&sc, JO_LOAD_LOCAL, 0);
    E(&sc, JO_LOAD_LOCAL, 1);
    E(&sc, JO_ADD, 0);
    E(&sc, JO_RET, 0);
    JValue sum2 = keep(s, mkfn(s, "sum2", 2, 2, NULL, 0, sc.w, sc.n));
    /* CALL_TUPLE with zero leading args: [callee][tail]. */
    Code ct0;
    ct0.n = 0;
    E(&ct0, JO_LOAD_LOCAL, 0);
    E(&ct0, JO_LOAD_LOCAL, 1);
    E(&ct0, JO_CALL_TUPLE, 0);
    E(&ct0, JO_RET, 0);
    JValue call0 =
        keep(s, mkfn(s, "call_tuple0", 2, 2, NULL, 0, ct0.w, ct0.n));
    {
        JValue tail = keep(s, j_array_new(s));
        j_array_push(s, tail, B(s, 2));
        j_array_push(s, tail, B(s, 3));
        JValue r = run_ok(s, call0, (JValue[]){sum2, tail}, 2);
        check_big(s, r, "5");
        JValue ttail =
            keep(s, j_tuple_new(s, (JValue[]){B(s, 10), B(s, 20)}, 2));
        r = run_ok(s, call0, (JValue[]){sum2, ttail}, 2);
        check_big(s, r, "30");
        /* Empty tail with a zero-argument bytecode function. */
        Code zc;
        zc.n = 0;
        E(&zc, JO_LOAD_NULL, 0);
        E(&zc, JO_RET, 0);
        JValue zero = keep(s, mkfn(s, "zero", 0, 0, NULL, 0, zc.w, zc.n));
        JValue etail = keep(s, j_array_new(s));
        JValue zr = run_ok(s, call0, (JValue[]){zero, etail}, 2);
        CHECK(zr.tag == JV_NULL);
        /* Arity mismatch: total arguments must equal arity. */
        JValue one = keep(s, j_array_new(s));
        j_array_push(s, one, B(s, 1));
        CHECK(run_err(s, call0, (JValue[]){sum2, one}, 2) == JR_ERR_ARITY);
        check_error(s, JR_ERR_ARITY, call0, 2, 0);
        /* TAIL type error. */
        JValue badtail = B(s, 1);
        CHECK(run_err(s, call0, (JValue[]){sum2, badtail}, 2) ==
              JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, call0, 2, 0);
    }
    /* One leading argument plus tail: leading args come first. */
    {
        Code ct1;
        ct1.n = 0;
        E(&ct1, JO_LOAD_LOCAL, 0);
        E(&ct1, JO_LOAD_LOCAL, 1);
        E(&ct1, JO_LOAD_LOCAL, 2);
        E(&ct1, JO_CALL_TUPLE, 1);
        E(&ct1, JO_RET, 0);
        JValue call1 =
            keep(s, mkfn(s, "call_tuple1", 3, 3, NULL, 0, ct1.w, ct1.n));
        JValue tail = keep(s, j_tuple_new(s, (JValue[]){B(s, 1)}, 1));
        JValue r = run_ok(s, call1, (JValue[]){sum2, B(s, 100), tail}, 3);
        check_big(s, r, "101");
        /* Leading-argument underflow -> VM_STACK_OVERFLOW. */
        Code uf;
        uf.n = 0;
        E(&uf, JO_LOAD_LOCAL, 0);
        E(&uf, JO_CALL_TUPLE, 2);
        E(&uf, JO_RET, 0);
        JValue under =
            keep(s, mkfn(s, "call_tuple_underflow", 1, 1, NULL, 0, uf.w,
                         uf.n));
        CHECK(run_err(s, under, &sum2, 1) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, under, 1, 0);
    }
    /* OBJ_METHOD as the callee: receiver injected, tail elements are the
     * declared arguments. */
    {
        JValue k1[1];
        k1[0] = B(s, 1);
        Code a1;
        a1.n = 0;
        E(&a1, JO_LOAD_LOCAL, 1);
        E(&a1, JO_LOAD_CONST, 0);
        E(&a1, JO_ADD, 0);
        E(&a1, JO_RET, 0);
        JValue add1 = keep(s, mkfn(s, "CM::add1", 2, 2, k1, 1, a1.w, a1.n));
        Code a2;
        a2.n = 0;
        E(&a2, JO_LOAD_LOCAL, 1);
        E(&a2, JO_LOAD_LOCAL, 2);
        E(&a2, JO_ADD, 0);
        E(&a2, JO_RET, 0);
        JValue add2 = keep(s, mkfn(s, "CM::add2", 3, 3, NULL, 0, a2.w, a2.n));
        JValue cm = keep(s, make_class(s, "CM", j_value_null(), NULL, 0));
        JValue nm[2];
        nm[0] = S(s, "add1");
        nm[1] = S(s, "add2");
        JValue mf[2];
        mf[0] = add1;
        mf[1] = add2;
        j_class_set_method_table(s, cm, nm, mf, 2);
        JValue cmo = keep(s, j_object_new(s, cm));
        JValue b1 = run_ok(s, bind_name_fn(s, "bind_add1", "add1"), &cmo, 1);
        JValue b2 = run_ok(s, bind_name_fn(s, "bind_add2", "add2"), &cmo, 1);
        JValue tail5 = keep(s, j_tuple_new(s, (JValue[]){B(s, 5)}, 1));
        JValue r = run_ok(s, call0, (JValue[]){b1, tail5}, 2);
        check_big(s, r, "6");
        JValue tail6 = keep(s, j_array_new(s));
        j_array_push(s, tail6, B(s, 6));
        Code ct1;
        ct1.n = 0;
        E(&ct1, JO_LOAD_LOCAL, 0);
        E(&ct1, JO_LOAD_LOCAL, 1);
        E(&ct1, JO_LOAD_LOCAL, 2);
        E(&ct1, JO_CALL_TUPLE, 1);
        E(&ct1, JO_RET, 0);
        JValue call1 =
            keep(s, mkfn(s, "call_tuple1_m", 3, 3, NULL, 0, ct1.w, ct1.n));
        r = run_ok(s, call1, (JValue[]){b2, B(s, 4), tail6}, 3);
        check_big(s, r, "10");
    }
    /* ---- Variadic bytecode functions ---- */
    {
        Code rc;
        rc.n = 0;
        E(&rc, JO_LOAD_LOCAL, 1);
        E(&rc, JO_RET, 0);
        JValue vrest = keep(s, mkfn(s, "var_rest", 2, 2, NULL, 0, rc.w, rc.n));
        j_vm_function_set_variadic(s, vrest);
        CHECK(j_vm_function_is_variadic(s, vrest));
        Code lc;
        lc.n = 0;
        E(&lc, JO_LOAD_LOCAL, 1);
        E(&lc, JO_LEN, 0);
        E(&lc, JO_RET, 0);
        JValue vlen = keep(s, mkfn(s, "var_len", 2, 2, NULL, 0, lc.w, lc.n));
        j_vm_function_set_variadic(s, vlen);
        /* argc == arity - 1: empty tail tuple. */
        JValue c1 = caller_with_arity(s, "call_var1", vlen, 1);
        check_big(s, run_ok(s, c1, (JValue[]){B(s, 9)}, 1), "0");
        /* argc > arity - 1: the tail is packed in order. */
        JValue c3 = caller_with_arity(s, "call_var3", vlen, 3);
        check_big(s, run_ok(s, c3, (JValue[]){B(s, 1), B(s, 2), B(s, 3)}, 3),
                  "2");
        JValue rc3 = caller_with_arity(s, "call_varr3", vrest, 3);
        JValue packed =
            run_ok(s, rc3, (JValue[]){B(s, 1), B(s, 2), B(s, 3)}, 3);
        CHECK(packed.tag == JV_TUPLE && j_tuple_len(s, packed) == 2);
        check_big(s, j_tuple_get(s, packed, 0), "2");
        check_big(s, j_tuple_get(s, packed, 1), "3");
        /* Below the lower bound: ARITY. */
        JValue c0 = caller_with_arity(s, "call_var0", vlen, 0);
        CHECK(run_err(s, c0, NULL, 0) == JR_ERR_ARITY);
        /* CALL_TUPLE packs the tail elements as well. */
        JValue ctail =
            keep(s, mkfn(s, "call_var_tuple", 2, 2, NULL, 0, ct0.w, ct0.n));
        JValue t3 = keep(s, j_tuple_new(s, (JValue[]){B(s, 1), B(s, 2), B(s, 3)}, 3));
        check_big(s, run_ok(s, ctail, (JValue[]){vlen, t3}, 2), "2");
        JValue t1 = keep(s, j_tuple_new(s, (JValue[]){B(s, 1)}, 1));
        check_big(s, run_ok(s, ctail, (JValue[]){vlen, t1}, 2), "0");
        JValue t0 = keep(s, j_tuple_new(s, NULL, 0));
        CHECK(run_err(s, ctail, (JValue[]){vlen, t0}, 2) == JR_ERR_ARITY);
        /* Direct j_vm_run entry on a variadic function packs the entry list. */
        check_big(s, run_ok(s, vlen, (JValue[]){B(s, 1), B(s, 2), B(s, 3)}, 3),
                  "2");
        /* Method + variadic: receiver is the first logical parameter. */
        JValue vmcls = keep(s, make_class(s, "VMeth", j_value_null(), NULL, 0));
        Code vm;
        vm.n = 0;
        E(&vm, JO_LOAD_LOCAL, 1);
        E(&vm, JO_LEN, 0);
        E(&vm, JO_RET, 0);
        JValue vself = keep(s, mkfn(s, "VMeth::vself", 2, 2, NULL, 0, vm.w,
                                    vm.n));
        j_vm_function_set_variadic(s, vself);
        JValue vmn[1];
        vmn[0] = S(s, "vself");
        j_class_set_method_table(s, vmcls, vmn, &vself, 1);
        JValue vmo = keep(s, j_object_new(s, vmcls));
        JValue mcall0 = method_caller(s, "call_vself0", "vself", 0);
        check_big(s, run_ok(s, mcall0, &vmo, 1), "0");
        JValue mcall2 = method_caller(s, "call_vself2", "vself", 2);
        check_big(s, run_ok(s, mcall2, (JValue[]){vmo, B(s, 1), B(s, 2)}, 3),
                  "2");
    }
    j_rt_free(s);
    printf("call_tuple_variadic: OK\n");
}

/* ---- Exception bridge, finally and out-parameter copy-out ---- */

static JResult native_throw_nonthrowable(JState* s, const JValue* args,
                                         size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    *out = j_bigint_from_i64(s, 5);
    return JR_ERR_THROWN;
}

static void test_method_exceptions_finally(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Class with a native method throwing a language exception. */
    {
        JValue ncls = keep(s, make_class(s, "NThrow", j_value_null(), NULL, 0));
        JValue thr = keep(s, j_throwable_new(s, ncls, j_value_null(),
                                             j_value_null()));
        JValue native =
            make_native(s, "native_throw", 1, native_throw_arg);
        JValue names[1];
        names[0] = S(s, "boom");
        j_class_set_method_table(s, ncls, names, &native, 1);
        JValue k[4];
        k[0] = names[0];
        k[1] = j_value_null();
        k[2] = B(s, 99);
        k[3] = thr;
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_METHOD, 0);
        E(&c, JO_LOAD_CONST, 3);
        E(&c, JO_CALL, 1);
        E(&c, JO_RET, 0);
        E(&c, JO_POP, 0);
        E(&c, JO_LOAD_CONST, 2);
        E(&c, JO_RET, 0);
        JValue catcher = keep(s, mkfn(s, "catch_native_method_throw", 1, 1,
                                      k, 4, c.w, c.n));
        JVmExEntry ex = mkex(0, 4, 5, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, catcher, &ex, 1);
        JValue obj = keep(s, j_object_new(s, ncls));
        check_big(s, run_ok(s, catcher, &obj, 1), "99");
    }
    /* Native JR_ERR_THROWN with a non-throwable out value -> VM BAD_TAG. */
    {
        JValue bad =
            make_native(s, "native_bad_throw", 0, native_throw_nonthrowable);
        JValue caller = caller_with_arity(s, "call_bad_native", bad, 0);
        CHECK(run_err(s, caller, NULL, 0) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, caller, 1, 0);
    }
    /* finally around a bytecode method call: both normal return and a
     * throwing method pass through the handler. */
    {
        JValue fcls = keep(s, make_class(s, "FCls", j_value_null(), NULL, 0));
        JValue thr = keep(s, j_throwable_new(s, fcls, j_value_null(),
                                             j_value_null()));
        JValue km[1];
        km[0] = B(s, 5);
        Code okc;
        okc.n = 0;
        E(&okc, JO_LOAD_CONST, 0);
        E(&okc, JO_RET, 0);
        JValue okm = keep(s, mkfn(s, "FCls::ok", 1, 1, km, 1, okc.w, okc.n));
        JValue kt[1];
        kt[0] = thr;
        Code tc;
        tc.n = 0;
        E(&tc, JO_LOAD_CONST, 0);
        E(&tc, JO_THROW, 0);
        JValue boom =
            keep(s, mkfn(s, "FCls::boom", 1, 1, kt, 1, tc.w, tc.n));
        JValue fnnames[2];
        fnnames[0] = S(s, "ok");
        fnnames[1] = S(s, "boom");
        JValue fns[2];
        fns[0] = okm;
        fns[1] = boom;
        j_class_set_method_table(s, fcls, fnnames, fns, 2);
        JValue fobj = keep(s, j_object_new(s, fcls));
        /* Caller (obj, box): try { obj.<name>(); return 5; } finally {
         * box[0] = 1; }  -- finally handler at unit 4. */
        JValue k[4];
        k[0] = fnnames[0];
        k[1] = B(s, 5);
        k[2] = B(s, 1);
        k[3] = B(s, 0);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_METHOD, 0);
        E(&c, JO_CALL, 0);
        E(&c, JO_RET, 0);
        E(&c, JO_LOAD_LOCAL, 1);
        E(&c, JO_LOAD_CONST, 3);
        E(&c, JO_LOAD_CONST, 2);
        E(&c, JO_ARRAY_SET, 0);
        E(&c, JO_END_FINALLY, 0);
        JValue callok = keep(s, mkfn(s, "finally_try", 2, 2, k, 4, c.w,
                                     c.n));
        JVmExEntry fex = mkex(0, 4, 4, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, callok, &fex, 1);
        JValue box = keep(s, j_array_new(s));
        j_array_push(s, box, B(s, 0));
        JValue r = run_ok(s, callok, (JValue[]){fobj, box}, 2);
        check_big(s, r, "5");
        check_big(s, j_array_get(s, box, 0), "1");
        /* Same try, but now the called method is "boom". */
        k[0] = fnnames[1];
        Code bc;
        bc.n = 0;
        E(&bc, JO_LOAD_LOCAL, 0);
        E(&bc, JO_LOAD_METHOD, 0);
        E(&bc, JO_CALL, 0);
        E(&bc, JO_RET, 0);
        E(&bc, JO_LOAD_LOCAL, 1);
        E(&bc, JO_LOAD_CONST, 3);
        E(&bc, JO_LOAD_CONST, 2);
        E(&bc, JO_ARRAY_SET, 0);
        E(&bc, JO_END_FINALLY, 0);
        JValue callboom =
            keep(s, mkfn(s, "finally_try_throw", 2, 2, k, 4, bc.w, bc.n));
        JVmExEntry fex2 = mkex(0, 4, 4, JVX_FINALLY, 0);
        j_vm_function_set_ex_table(s, callboom, &fex2, 1);
        JValue box2 = keep(s, j_array_new(s));
        j_array_push(s, box2, B(s, 0));
        check_uncaught(s, callboom, (JValue[]){fobj, box2}, 2);
        check_big(s, j_array_get(s, box2, 0), "1");
    }
    /* Out-parameter boxed copy-out: write-back on the normal path only. */
    {
        JValue k[2];
        k[0] = B(s, 0);
        k[1] = B(s, 77);
        Code wc;
        wc.n = 0;
        E(&wc, JO_LOAD_LOCAL, 0);
        E(&wc, JO_LOAD_CONST, 0);
        E(&wc, JO_LOAD_CONST, 1);
        E(&wc, JO_ARRAY_SET, 0);
        E(&wc, JO_LOAD_NULL, 0);
        E(&wc, JO_RET, 0);
        JValue writer =
            keep(s, mkfn(s, "out_writer", 1, 1, k, 2, wc.w, wc.n));
        JValue ck[2];
        ck[0] = writer;
        ck[1] = B(s, 0);
        Code cc;
        cc.n = 0;
        E(&cc, JO_NEW_ARRAY, 0);
        E(&cc, JO_STORE_LOCAL, 0);
        E(&cc, JO_LOAD_LOCAL, 0);
        E(&cc, JO_LOAD_CONST, 1);
        E(&cc, JO_ARRAY_PUSH, 0);
        E(&cc, JO_LOAD_CONST, 0);
        E(&cc, JO_LOAD_LOCAL, 0);
        E(&cc, JO_CALL, 1);
        E(&cc, JO_POP, 0);
        E(&cc, JO_LOAD_LOCAL, 0);
        E(&cc, JO_LOAD_CONST, 1);
        E(&cc, JO_ARRAY_GET, 0);
        E(&cc, JO_RET, 0);
        JValue caller = keep(s, mkfn(s, "out_flow", 0, 1, ck, 2, cc.w, cc.n));
        check_big(s, run_ok(s, caller, NULL, 0), "77");
        /* Exception path: the throw happens before ARRAY_SET, so the box is
         * untouched. */
        JValue tcls = keep(s, make_class(s, "OutT", j_value_null(), NULL, 0));
        JValue thr = keep(s, j_throwable_new(s, tcls, j_value_null(),
                                             j_value_null()));
        JValue tk[1];
        tk[0] = thr;
        Code tc;
        tc.n = 0;
        E(&tc, JO_LOAD_CONST, 0);
        E(&tc, JO_THROW, 0);
        JValue thrower =
            keep(s, mkfn(s, "out_thrower", 1, 1, tk, 1, tc.w, tc.n));
        JValue box = keep(s, j_array_new(s));
        j_array_push(s, box, B(s, 0));
        check_uncaught(s, thrower, &box, 1);
        check_big(s, j_array_get(s, box, 0), "0");
        /* Normal writer on a box with a pre-existing value writes it back. */
        check_big(s, j_array_get(s, box, 0), "0");
        CHECK(run_ok(s, writer, &box, 1).tag == JV_NULL);
        check_big(s, j_array_get(s, box, 0), "77");
    }
    j_rt_free(s);
    printf("method_exceptions_finally: OK\n");
}

/* ---- Module global slots and home binding ---- */

static void test_globals_modules(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue m = keep(s, j_vm_module_new(s, mkstr(s, "mod1")));
    size_t slotx = 999;
    size_t sloty = 999;
    JValue gx = S(s, "x");
    JValue gy = S(s, "y");
    JValue gz = S(s, "z");
    j_vm_module_add_global(s, m, gx, &slotx);
    j_vm_module_add_global(s, m, gy, &sloty);
    CHECK(slotx == 0 && sloty == 1);
    CHECK(j_vm_module_global_count(s, m) == 2);
    CHECK(j_vm_module_global_at(s, m, 0).tag == JV_NULL);
    CHECK(j_vm_module_global_at(s, m, 1).tag == JV_NULL);
    /* Name lookup: found, missing, non-string (zero side effects). */
    {
        size_t os = 4242;
        bool f = false;
        CHECK(j_vm_module_global_index(s, m, gy, &os, &f) == JR_OK);
        CHECK(f && os == 1);
        JValue gmissing = S(s, "missing");
        os = 4242;
        f = true;
        CHECK(j_vm_module_global_index(s, m, gmissing, &os, &f) == JR_OK);
        CHECK(!f && os == 4242);
        f = true;
        CHECK(j_vm_module_global_index(s, m, B(s, 7), &os, &f) ==
              JR_ERR_BAD_TAG);
        CHECK(f && os == 4242);
    }
    /* Host accessors. */
    j_vm_module_set_global(s, m, 0, B(s, 5));
    check_big(s, j_vm_module_global_at(s, m, 0), "5");
    j_vm_module_add_global(s, m, gz, &slotx);
    CHECK(slotx == 2);

    /* init function: SET_GLOBAL x; SET_GLOBAL y; return null. */
    {
        JValue k[2];
        k[0] = B(s, 42);
        k[1] = B(s, 7);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_SET_GLOBAL, 0);
        E(&c, JO_LOAD_CONST, 1);
        E(&c, JO_SET_GLOBAL, 1);
        E(&c, JO_LOAD_NULL, 0);
        E(&c, JO_RET, 0);
        JValue init =
            keep(s, mkfn(s, "mod1::init", 0, 0, k, 2, c.w, c.n));
        j_vm_function_set_home(s, init, m);
        CHECK(j_vm_function_home(s, init).as.ptr == m.as.ptr);
        CHECK(run_ok(s, init, NULL, 0).tag == JV_NULL);
        check_big(s, j_vm_module_global_at(s, m, 0), "42");
        check_big(s, j_vm_module_global_at(s, m, 1), "7");
        /* Another function with the same home sees the same slots. */
        Code rc;
        rc.n = 0;
        E(&rc, JO_GET_GLOBAL, 0);
        E(&rc, JO_RET, 0);
        JValue reader = keep(s, mkfn(s, "mod1::read_x", 0, 0, NULL, 0,
                                     rc.w, rc.n));
        j_vm_function_set_home(s, reader, m);
        check_big(s, run_ok(s, reader, NULL, 0), "42");
        Code wc;
        wc.n = 0;
        E(&wc, JO_LOAD_CONST, 0);
        E(&wc, JO_SET_GLOBAL, 1);
        E(&wc, JO_LOAD_NULL, 0);
        E(&wc, JO_RET, 0);
        JValue writer =
            keep(s, mkfn(s, "mod1::write_y", 0, 0, &k[0], 1, wc.w, wc.n));
        j_vm_function_set_home(s, writer, m);
        CHECK(run_ok(s, writer, NULL, 0).tag == JV_NULL);
        check_big(s, j_vm_module_global_at(s, m, 1), "42");
        check_big(s, run_ok(s, reader, NULL, 0), "42");
        Code rc1;
        rc1.n = 0;
        E(&rc1, JO_GET_GLOBAL, 1);
        E(&rc1, JO_RET, 0);
        JValue reader1 =
            keep(s, mkfn(s, "mod1::read_y", 0, 0, NULL, 0, rc1.w, rc1.n));
        j_vm_function_set_home(s, reader1, m);
        check_big(s, run_ok(s, reader1, NULL, 0), "42");
        /* Uninitialized global z reads as JV_NULL. */
        Code rz;
        rz.n = 0;
        E(&rz, JO_GET_GLOBAL, 2);
        E(&rz, JO_RET, 0);
        JValue readerz =
            keep(s, mkfn(s, "mod1::read_z", 0, 0, NULL, 0, rz.w, rz.n));
        j_vm_function_set_home(s, readerz, m);
        CHECK(run_ok(s, readerz, NULL, 0).tag == JV_NULL);
        /* Out of range read and write -> RANGE. */
        Code oob;
        oob.n = 0;
        E(&oob, JO_GET_GLOBAL, 9);
        E(&oob, JO_RET, 0);
        JValue readoob =
            keep(s, mkfn(s, "mod1::read_oob", 0, 0, NULL, 0, oob.w, oob.n));
        j_vm_function_set_home(s, readoob, m);
        CHECK(run_err(s, readoob, NULL, 0) == JR_ERR_RANGE);
        check_error(s, JR_ERR_RANGE, readoob, 0, 0);
        Code wout;
        wout.n = 0;
        E(&wout, JO_LOAD_CONST, 0);
        E(&wout, JO_SET_GLOBAL, 9);
        E(&wout, JO_RET, 0);
        JValue writeoob =
            keep(s, mkfn(s, "mod1::write_oob", 0, 0, &k[0], 1, wout.w,
                         wout.n));
        j_vm_function_set_home(s, writeoob, m);
        CHECK(run_err(s, writeoob, NULL, 0) == JR_ERR_RANGE);
        check_error(s, JR_ERR_RANGE, writeoob, 1, 0);
        /* home == JV_NULL -> BAD_STATE for read and write. */
        JValue nohome_r =
            keep(s, mkfn(s, "nohome_read", 0, 0, NULL, 0, rc.w, rc.n));
        CHECK(j_vm_function_home(s, nohome_r).tag == JV_NULL);
        CHECK(run_err(s, nohome_r, NULL, 0) == JR_ERR_BAD_STATE);
        check_error(s, JR_ERR_BAD_STATE, nohome_r, 0, 0);
        JValue nohome_w =
            keep(s, mkfn(s, "nohome_write", 0, 0, &k[0], 1, wc.w, wc.n));
        CHECK(run_err(s, nohome_w, NULL, 0) == JR_ERR_BAD_STATE);
        check_error(s, JR_ERR_BAD_STATE, nohome_w, 1, 0);
    }
    /* Cross-module call through a constant-pool function handle: each
     * function still addresses its own home module's globals. */
    {
        JValue m2 = keep(s, j_vm_module_new(s, mkstr(s, "mod2")));
        size_t s2 = 999;
        j_vm_module_add_global(s, m2, S(s, "v"), &s2);
        CHECK(s2 == 0);
        j_vm_module_set_global(s, m, 0, B(s, 5));
        j_vm_module_set_global(s, m2, 0, B(s, 9));
        Code fc;
        fc.n = 0;
        E(&fc, JO_GET_GLOBAL, 0);
        E(&fc, JO_RET, 0);
        JValue f = keep(s, mkfn(s, "mod1::getx", 0, 0, NULL, 0, fc.w, fc.n));
        j_vm_function_set_home(s, f, m);
        JValue ck[1];
        ck[0] = f;
        Code gc;
        gc.n = 0;
        E(&gc, JO_LOAD_CONST, 0);
        E(&gc, JO_CALL, 0);
        E(&gc, JO_RET, 0);
        JValue g = keep(s, mkfn(s, "mod2::call_mod1", 0, 0, ck, 1, gc.w,
                                gc.n));
        j_vm_function_set_home(s, g, m2);
        check_big(s, run_ok(s, g, NULL, 0), "5");
        Code hc;
        hc.n = 0;
        E(&hc, JO_GET_GLOBAL, 0);
        E(&hc, JO_RET, 0);
        JValue h = keep(s, mkfn(s, "mod2::getv", 0, 0, NULL, 0, hc.w, hc.n));
        j_vm_function_set_home(s, h, m2);
        check_big(s, run_ok(s, h, NULL, 0), "9");
        /* Module registry still works alongside global slots. */
        CHECK(j_vm_module_add_function(s, m, f) == JR_OK);
        CHECK(j_vm_module_function_count(s, m) == 1);
        CHECK(j_vm_module_find_function(s, m, j_vm_function_name(s, f)).as.ptr ==
              f.as.ptr);
    }
    j_rt_free(s);
    printf("globals_modules: OK\n");
}

/* ---- Validation V1/V2/V3/V9, limits, internal-error boundary ---- */

static JValue vprobe(JState* s, JOp op, uint32_t arg, size_t const_count,
                     size_t local_count) {
    JValue k[1];
    k[0] = j_value_bool(true);
    uint32_t unit = U(op, arg);
    return mkfn(s, "vprobe", 0, local_count,
                const_count > 0 ? k : NULL, const_count, &unit, 1);
}

static void expect_valid(JState* s, JOp op, uint32_t arg, size_t cc,
                         size_t lc) {
    JValue fn = vprobe(s, op, arg, cc, lc);
    CHECK(j_vm_validate(s, fn) == JR_OK);
    CHECK(j_vm_function_is_validated(s, fn));
}

static void expect_invalid(JState* s, JOp op, uint32_t arg, size_t cc,
                           size_t lc) {
    JValue fn = vprobe(s, op, arg, cc, lc);
    CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    CHECK(j_vm_function_is_validated(s, fn) == false);
    JVmErrorInfo e;
    j_vm_last_error(s, &e);
    CHECK(e.code == JR_ERR_BAD_ENCODING);
    CHECK(e.fn.tag == JV_BYTECODE_FN && e.fn.as.ptr == fn.as.ptr);
    CHECK(e.ip == 0 && e.line == 0);
}

static void test_validation_limits(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* V1: defined set is 0x00..0x4E (closures batch 6); 0x4F..0xFF reserved. */
    expect_invalid(s, (JOp)0x4F, 0, 0, 0);
    expect_invalid(s, (JOp)0x4F, 0, 0, 0);
    expect_invalid(s, (JOp)0xFF, 0, 0, 0);
    expect_valid(s, JO_NEW_ARRAY, 0, 0, 0);
    expect_valid(s, JO_CALL_TUPLE, 0, 0, 0);
    /* V2: all 33 new operand-less opcodes reject a non-zero operand. */
    {
        static const JOp noargs[33] = {
            JO_NEW_ARRAY,  JO_ARRAY_PUSH, JO_ARRAY_POP,    JO_ARRAY_GET,
            JO_ARRAY_SET,  JO_TUPLE_GET,  JO_NEW_DICT,     JO_DICT_PUT,
            JO_DICT_GET,   JO_DICT_TRY_GET, JO_DICT_REMOVE, JO_DICT_CONTAINS,
            JO_DICT_KEYS,  JO_DICT_VALUES, JO_NEW_SET,     JO_SET_ADD,
            JO_SET_REMOVE, JO_SET_CONTAINS, JO_SET_ITEMS,  JO_LEN,
            JO_SEQ_CONTAINS, JO_STR_CONCAT, JO_VALUE_EQ,   JO_DIV,
            JO_FLOORDIV,   JO_MOD,        JO_POW,          JO_BIT_AND,
            JO_BIT_OR,     JO_BIT_XOR,    JO_BIT_INV,      JO_SHL,
            JO_SHR};
        for (size_t i = 0; i < 33; ++i) {
            expect_valid(s, noargs[i], 0, 0, 0);
            expect_invalid(s, noargs[i], 1, 0, 0);
            expect_invalid(s, noargs[i], 0x00FFFFFFu, 0, 0);
        }
    }
    /* V3: const-bearing opcodes check the constant slot. */
    {
        static const JOp constops[6] = {JO_LOAD_CONST, JO_NEW_OBJECT,
                                         JO_IS_KIND, JO_HAS_TRAIT,
                                         JO_LOAD_METHOD, JO_LOAD_SUPER};
        for (size_t i = 0; i < 6; ++i) {
            expect_invalid(s, constops[i], 0, 0, 0);
            expect_valid(s, constops[i], 0, 1, 0);
            expect_invalid(s, constops[i], 1, 1, 0);
            expect_invalid(s, constops[i], 0x00FFFFFFu, 1, 0);
        }
    }
    /* V9: slot operands and CALL_TUPLE/NEW_TUPLE counts are not statically
     * range-checked. */
    {
        static const JOp dynamic[7] = {JO_GET_FIELD,  JO_SET_FIELD,
                                        JO_GET_STATIC, JO_SET_STATIC,
                                        JO_GET_GLOBAL, JO_SET_GLOBAL,
                                        JO_CALL_TUPLE};
        for (size_t i = 0; i < 7; ++i) {
            expect_valid(s, dynamic[i], 0x00FFFFFFu, 0, 0);
        }
        expect_valid(s, JO_NEW_TUPLE, 0x00FFFFFFu, 0, 0);
    }
    /* V4/V5 remain in force. */
    expect_invalid(s, JO_LOAD_LOCAL, 0, 0, 0);
    expect_valid(s, JO_LOAD_LOCAL, 0, 0, 1);
    expect_invalid(s, JO_JUMP, 1, 0, 0);

    /* add_function rejects invalid programs without registering them. */
    {
        JValue m = keep(s, j_vm_module_new(s, mkstr(s, "vmod")));
        uint32_t badc[1] = {U((JOp)0x4F, 0)};
        JValue bad = mkfn(s, "badprog", 0, 0, NULL, 0, badc, 1);
        CHECK(j_vm_module_add_function(s, m, bad) == JR_ERR_BAD_ENCODING);
        CHECK(j_vm_module_function_count(s, m) == 0);
        CHECK(j_vm_function_is_validated(s, bad) == false);
        uint32_t okc[1] = {U(JO_RET, 0)};
        JValue ok = mkfn(s, "okprog", 0, 0, NULL, 0, okc, 1);
        CHECK(j_vm_module_add_function(s, m, ok) == JR_OK);
        CHECK(j_vm_module_function_count(s, m) == 1);
    }
    /* First violating unit wins and is reported with its line. */
    {
        uint32_t code[3];
        code[0] = U(JO_NOP, 0);
        code[1] = U(JO_ARRAY_PUSH, 1);
        code[2] = U((JOp)0x4F, 0);
        JValue fn = mkfn(s, "vlines", 0, 0, NULL, 0, code, 3);
        uint32_t lines[3] = {10, 55, 99};
        j_vm_function_set_line_table(s, fn, lines);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
        check_error(s, JR_ERR_BAD_ENCODING, fn, 1, 55);
    }
    /* Runtime errors of new opcodes carry the current unit + line. */
    {
        JValue k[1];
        k[0] = B(s, 5);
        uint32_t code[2];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LEN, 0);
        JValue fn = mkfn(s, "rtline", 0, 0, k, 1, code, 2);
        uint32_t lines[2] = {3, 4};
        j_vm_function_set_line_table(s, fn, lines);
        CHECK(run_err(s, fn, NULL, 0) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 1, 4);
    }
    /* Step accounting: every new instruction consumes exactly one step and
     * VALUE_EQ recursion consumes none. */
    {
        uint32_t code[4];
        code[0] = U(JO_NEW_ARRAY, 0);
        code[1] = U(JO_POP, 0);
        code[2] = U(JO_LOAD_NULL, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = mkfn(s, "foursteps", 0, 0, NULL, 0, code, 4);
        j_vm_set_limits(s, 3, 0, 0);
        CHECK(run_err(s, fn, NULL, 0) == JR_ERR_STEP_LIMIT);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 3, 0);
        j_vm_set_limits(s, 4, 0, 0);
        CHECK(run_ok(s, fn, NULL, 0).tag == JV_NULL);
        /* VALUE_EQ over deep equal structures with only 4 steps. */
        JValue leaf = B(s, 1);
        JValue d1 = nest_array(s, 200, leaf);
        JValue d2 = nest_array(s, 200, B(s, 1));
        JValue eqfn = keep(s, binary_fn(s, "deep_eq_steps", JO_VALUE_EQ));
        j_vm_set_limits(s, 4, 0, 0);
        check_bool(run_args2(s, eqfn, d1, d2), true);
        j_vm_set_limits(s, 0, 0, 0);
    }
    /* Stack-slot limit: NEW_ARRAY push beyond a narrow limit -> overflow. */
    {
        uint32_t code[2];
        code[0] = U(JO_NEW_ARRAY, 0);
        code[1] = U(JO_RET, 0);
        JValue fn = mkfn(s, "slotlimit", 0, 0, NULL, 0, code, 2);
        j_vm_set_limits(s, 0, 0, 1);
        CHECK(run_err(s, fn, NULL, 0) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 0, 0);
        j_vm_set_limits(s, 0, 0, 0);
        JValue arr = run_ok(s, fn, NULL, 0);
        CHECK(arr.tag == JV_ARRAY);
        keep(s, arr);
    }
    /* Depth limit through a recursive method call; budget resets afterwards. */
    {
        JValue k[1];
        k[0] = S(s, "rec");
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_METHOD, 0);
        E(&c, JO_CALL, 0);
        E(&c, JO_RET, 0);
        JValue rec = keep(s, mkfn(s, "Rec::rec", 1, 1, k, 1, c.w, c.n));
        JValue cls = keep(s, make_class(s, "Rec", j_value_null(), NULL, 0));
        j_class_set_method_table(s, cls, k, &rec, 1);
        JValue obj = keep(s, j_object_new(s, cls));
        JValue caller = method_caller(s, "call_rec", "rec", 0);
        j_vm_set_limits(s, 0, 3, 0);
        CHECK(run_err(s, caller, &obj, 1) == JR_ERR_VM_STACK_OVERFLOW);
        {
            JVmErrorInfo e;
            j_vm_last_error(s, &e);
            CHECK(e.code == JR_ERR_VM_STACK_OVERFLOW);
            CHECK(e.fn.tag == JV_BYTECODE_FN &&
                  e.fn.as.ptr == rec.as.ptr && e.ip == 2);
        }
        j_vm_set_limits(s, 0, 0, 0);
        /* A fresh run after resetting limits works. */
        JValue two = B(s, 2);
        JValue three = B(s, 3);
        JValue sum2 = keep(s, binary_fn(s, "add_again", JO_ADD));
        check_big(s, run_args2(s, sum2, two, three), "5");
    }
    /* VM internal errors inside an exception-table window are NOT caught. */
    {
        /* RANGE: LEN on a bigint inside a wildcard try window. */
        JValue k[3];
        k[0] = B(s, 5);
        k[1] = B(s, 99);
        k[2] = j_value_null();
        uint32_t code[6];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LEN, 0);
        code[2] = U(JO_RET, 0);
        code[3] = U(JO_POP, 0);
        code[4] = U(JO_LOAD_CONST, 1);
        code[5] = U(JO_RET, 0);
        JValue fn = mkfn(s, "try_internal_range", 0, 0, k, 3, code, 6);
        JVmExEntry ex = mkex(0, 2, 3, JVX_EXCEPT, 2);
        j_vm_function_set_ex_table(s, fn, &ex, 1);
        CHECK(run_err(s, fn, NULL, 0) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 1, 0);
    }
    {
        /* NOT_FOUND: DICT_GET miss inside a wildcard try window. */
        JValue k[4];
        k[0] = j_dict_new(s);
        k[1] = B(s, 1);
        k[2] = B(s, 99);
        k[3] = j_value_null();
        uint32_t code[6];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_DICT_GET, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_POP, 0);
        code[5] = U(JO_RET, 0);
        JValue fn = mkfn(s, "try_internal_notfound", 0, 0, k, 4, code, 6);
        JVmExEntry ex = mkex(0, 3, 4, JVX_EXCEPT, 3);
        j_vm_function_set_ex_table(s, fn, &ex, 1);
        CHECK(run_err(s, fn, NULL, 0) == JR_ERR_NOT_FOUND);
        check_error(s, JR_ERR_NOT_FOUND, fn, 2, 0);
    }
    {
        /* BAD_STATE: SET_GLOBAL without home inside a try window. */
        JValue k[3];
        k[0] = B(s, 5);
        k[1] = B(s, 99);
        k[2] = j_value_null();
        uint32_t code[6];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_SET_GLOBAL, 0);
        code[2] = U(JO_RET, 0);
        code[3] = U(JO_POP, 0);
        code[4] = U(JO_LOAD_CONST, 1);
        code[5] = U(JO_RET, 0);
        JValue fn = mkfn(s, "try_internal_state", 0, 0, k, 3, code, 6);
        JVmExEntry ex = mkex(0, 2, 3, JVX_EXCEPT, 2);
        j_vm_function_set_ex_table(s, fn, &ex, 1);
        CHECK(run_err(s, fn, NULL, 0) == JR_ERR_BAD_STATE);
        check_error(s, JR_ERR_BAD_STATE, fn, 1, 0);
    }
    {
        /* RANGE from VALUE_EQ depth inside a try window. */
        JValue k[2];
        k[0] = B(s, 99);
        k[1] = j_value_null();
        uint32_t code[7];
        code[0] = U(JO_LOAD_LOCAL, 0);
        code[1] = U(JO_LOAD_LOCAL, 1);
        code[2] = U(JO_VALUE_EQ, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_POP, 0);
        code[5] = U(JO_LOAD_CONST, 0);
        code[6] = U(JO_RET, 0);
        JValue fn = mkfn(s, "try_internal_deep", 2, 2, k, 2, code, 7);
        JVmExEntry ex = mkex(0, 3, 4, JVX_EXCEPT, 1);
        j_vm_function_set_ex_table(s, fn, &ex, 1);
        JValue self = keep(s, j_array_new(s));
        j_array_push(s, self, self);
        CHECK(run_err(s, fn, (JValue[]){self, self}, 2) == JR_ERR_RANGE);
        check_error(s, JR_ERR_RANGE, fn, 2, 0);
    }
    j_rt_free(s);
    printf("validation_limits: OK\n");
}

/* ---- Tasks, await delivery and snapshot restore with new opcodes ---- */

static JValue run_task_await_ok(JState* s, JValue task) {
    JValue out;
    out.tag = JV_INT;
    out.as.ptr = NULL;
    JResult r = j_task_await(s, task, &out);
    CHECK(r == JR_OK);
    CHECK(j_task_state(s, task) == JT_COMPLETED);
    return out;
}

static void test_tasks_snapshots(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Task body: build an array, push until length 3 with a YIELD each
     * iteration, return LEN.  Covers containers + snapshot restore. */
    {
        JValue k[2];
        k[0] = B(s, 3);
        k[1] = B(s, 7);
        Code c;
        c.n = 0;
        E(&c, JO_NEW_ARRAY, 0);
        E(&c, JO_STORE_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LEN, 0);
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_CMP_LT, 0);
        E(&c, JO_JUMP_IF_FALSE, 12);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 1);
        E(&c, JO_ARRAY_PUSH, 0);
        E(&c, JO_YIELD, 0);
        E(&c, JO_JUMP, 2);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LEN, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "task_yield_loop", 0, 1, k, 2, c.w,
                                 c.n));
        JValue task;
        CHECK(j_task_new(s, fn, NULL, 0, &task) == JR_OK);
        keep(s, task);
        CHECK(j_task_state(s, task) == JT_PENDING);
        CHECK(j_task_start(s, task) == JR_OK);
        JValue out = run_task_await_ok(s, task);
        check_big(s, out, "3");
    }
    /* Per-slice budget resets: with max_steps == 12 the YIELD loop takes
     * several slices but still completes. */
    {
        JValue k[2];
        k[0] = B(s, 3);
        k[1] = B(s, 7);
        Code c;
        c.n = 0;
        E(&c, JO_NEW_ARRAY, 0);
        E(&c, JO_STORE_LOCAL, 0);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LEN, 0);
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_CMP_LT, 0);
        E(&c, JO_JUMP_IF_FALSE, 12);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LOAD_CONST, 1);
        E(&c, JO_ARRAY_PUSH, 0);
        E(&c, JO_YIELD, 0);
        E(&c, JO_JUMP, 2);
        E(&c, JO_LOAD_LOCAL, 0);
        E(&c, JO_LEN, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "task_slices", 0, 1, k, 2, c.w, c.n));
        JValue task;
        CHECK(j_task_new(s, fn, NULL, 0, &task) == JR_OK);
        keep(s, task);
        CHECK(j_task_start(s, task) == JR_OK);
        j_vm_set_limits(s, 12, 0, 0);
        size_t slices = 0;
        while (j_task_state(s, task) != JT_COMPLETED &&
               j_task_state(s, task) != JT_FAILED) {
            JValue d = j_task_drive(s);
            CHECK(d.tag != JV_NULL);
            slices++;
            CHECK(slices < 50);
        }
        j_vm_set_limits(s, 0, 0, 0);
        CHECK(slices > 1);
        CHECK(j_task_state(s, task) == JT_COMPLETED);
        JValue res;
        CHECK(j_task_result(s, task, &res) == JR_OK);
        check_big(s, res, "3");
    }
    /* Operand area survives YIELD: [2][3] are live across the snapshot. */
    {
        JValue k[2];
        k[0] = B(s, 2);
        k[1] = B(s, 3);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_LOAD_CONST, 1);
        E(&c, JO_YIELD, 0);
        E(&c, JO_ADD, 0);
        E(&c, JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "task_yield_operands", 0, 0, k, 2, c.w,
                                 c.n));
        JValue task;
        CHECK(j_task_new(s, fn, NULL, 0, &task) == JR_OK);
        keep(s, task);
        check_big(s, run_task_await_ok(s, task), "5");
    }
    /* A bytecode method frame + its caller frame across YIELD. */
    {
        JValue k[1];
        k[0] = B(s, 5);
        Code mc;
        mc.n = 0;
        E(&mc, JO_NEW_ARRAY, 0);
        E(&mc, JO_STORE_LOCAL, 1);
        E(&mc, JO_LOAD_LOCAL, 1);
        E(&mc, JO_LOAD_CONST, 0);
        E(&mc, JO_ARRAY_PUSH, 0);
        E(&mc, JO_YIELD, 0);
        E(&mc, JO_LOAD_LOCAL, 1);
        E(&mc, JO_LEN, 0);
        E(&mc, JO_RET, 0);
        JValue work =
            keep(s, mkfn(s, "YCls::work", 1, 2, k, 1, mc.w, mc.n));
        JValue cls = keep(s, make_class(s, "YCls", j_value_null(), NULL, 0));
        JValue wn[1];
        wn[0] = S(s, "work");
        j_class_set_method_table(s, cls, wn, &work, 1);
        JValue tk[2];
        tk[0] = cls;
        tk[1] = wn[0];
        Code tc;
        tc.n = 0;
        E(&tc, JO_LOAD_CONST, 0);
        E(&tc, JO_NEW_OBJECT, 0);
        E(&tc, JO_LOAD_METHOD, 1);
        E(&tc, JO_CALL, 0);
        E(&tc, JO_RET, 0);
        JValue tfn = keep(s, mkfn(s, "task_method_yield", 0, 0, tk, 2,
                                  tc.w, tc.n));
        JValue task;
        CHECK(j_task_new(s, tfn, NULL, 0, &task) == JR_OK);
        keep(s, task);
        check_big(s, run_task_await_ok(s, task), "1");
    }
    /* AWAIT a task that returns a container; LEN consumes the result. */
    {
        JValue k[3];
        k[0] = B(s, 1);
        k[1] = B(s, 2);
        k[2] = B(s, 3);
        Code pc;
        pc.n = 0;
        E(&pc, JO_NEW_ARRAY, 0);
        E(&pc, JO_STORE_LOCAL, 0);
        E(&pc, JO_LOAD_LOCAL, 0);
        E(&pc, JO_LOAD_CONST, 0);
        E(&pc, JO_ARRAY_PUSH, 0);
        E(&pc, JO_LOAD_LOCAL, 0);
        E(&pc, JO_LOAD_CONST, 1);
        E(&pc, JO_ARRAY_PUSH, 0);
        E(&pc, JO_LOAD_LOCAL, 0);
        E(&pc, JO_LOAD_CONST, 2);
        E(&pc, JO_ARRAY_PUSH, 0);
        E(&pc, JO_LOAD_LOCAL, 0);
        E(&pc, JO_RET, 0);
        JValue pfn = keep(s, mkfn(s, "task_producer", 0, 1, k, 3, pc.w,
                                  pc.n));
        JValue ptask;
        CHECK(j_task_new(s, pfn, NULL, 0, &ptask) == JR_OK);
        keep(s, ptask);
        Code cc;
        cc.n = 0;
        E(&cc, JO_LOAD_LOCAL, 0);
        E(&cc, JO_AWAIT, 0);
        E(&cc, JO_LEN, 0);
        E(&cc, JO_RET, 0);
        JValue cfn = keep(s, mkfn(s, "task_consumer", 1, 1, NULL, 0, cc.w,
                                  cc.n));
        JValue ctask;
        CHECK(j_task_new(s, cfn, &ptask, 1, &ctask) == JR_OK);
        keep(s, ctask);
        check_big(s, run_task_await_ok(s, ctask), "3");
        CHECK(j_task_state(s, ptask) == JT_COMPLETED);
        JValue pres;
        CHECK(j_task_result(s, ptask, &pres) == JR_OK);
        CHECK(pres.tag == JV_ARRAY && j_array_len(s, pres) == 3);
    }
    /* AWAIT an object result and immediately call a method on it. */
    {
        JValue k[1];
        k[0] = B(s, 3);
        Code mc;
        mc.n = 0;
        E(&mc, JO_LOAD_CONST, 0);
        E(&mc, JO_RET, 0);
        JValue size = keep(s, mkfn(s, "AwCls::size", 1, 1, k, 1, mc.w,
                                   mc.n));
        JValue cls = keep(s, make_class(s, "AwCls", j_value_null(), NULL, 0));
        JValue mn[1];
        mn[0] = S(s, "size");
        j_class_set_method_table(s, cls, mn, &size, 1);
        JValue pk[1];
        pk[0] = cls;
        Code pc;
        pc.n = 0;
        E(&pc, JO_LOAD_CONST, 0);
        E(&pc, JO_NEW_OBJECT, 0);
        E(&pc, JO_RET, 0);
        JValue pfn = keep(s, mkfn(s, "task_obj_producer", 0, 0, pk, 1, pc.w,
                                  pc.n));
        JValue ptask;
        CHECK(j_task_new(s, pfn, NULL, 0, &ptask) == JR_OK);
        keep(s, ptask);
        Code cc;
        cc.n = 0;
        E(&cc, JO_LOAD_LOCAL, 0);
        E(&cc, JO_AWAIT, 0);
        E(&cc, JO_LOAD_METHOD, 0);
        E(&cc, JO_CALL, 0);
        E(&cc, JO_RET, 0);
        JValue cfn = keep(s, mkfn(s, "task_await_method", 1, 1, mn, 1, cc.w,
                                  cc.n));
        JValue ctask;
        CHECK(j_task_new(s, cfn, &ptask, 1, &ctask) == JR_OK);
        keep(s, ctask);
        check_big(s, run_task_await_ok(s, ctask), "3");
    }
    /* Variadic task bodies: logical argument list; j_task_new precheck uses
     * arity - 1 as the lower bound and rejects insufficient args with zero
     * side effects. */
    {
        Code rc;
        rc.n = 0;
        E(&rc, JO_LOAD_LOCAL, 1);
        E(&rc, JO_RET, 0);
        JValue vfn =
            keep(s, mkfn(s, "task_var_rest", 2, 2, NULL, 0, rc.w, rc.n));
        j_vm_function_set_variadic(s, vfn);
        JValue one = B(s, 5);
        JValue t1;
        CHECK(j_task_new(s, vfn, &one, 1, &t1) == JR_OK);
        keep(s, t1);
        JValue r1 = run_task_await_ok(s, t1);
        CHECK(r1.tag == JV_TUPLE && j_tuple_len(s, r1) == 0);
        JValue three[3];
        three[0] = B(s, 1);
        three[1] = B(s, 2);
        three[2] = B(s, 3);
        JValue t3;
        CHECK(j_task_new(s, vfn, three, 3, &t3) == JR_OK);
        keep(s, t3);
        JValue r3 = run_task_await_ok(s, t3);
        CHECK(r3.tag == JV_TUPLE && j_tuple_len(s, r3) == 2);
        check_big(s, j_tuple_get(s, r3, 0), "2");
        check_big(s, j_tuple_get(s, r3, 1), "3");
        size_t before = s->object_count;
        JValue bad = sentinel_value();
        CHECK(j_task_new(s, vfn, NULL, 0, &bad) == JR_ERR_ARITY);
        CHECK(s->object_count == before);
        CHECK(bad.tag == JV_BOOL && bad.as.b == true);
    }
    j_rt_free(s);
    printf("tasks_snapshots: OK\n");
}

/* ---- GC: stress, roots, cycles, churn and realloc following ---- */

static void test_gc_stress_functional(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_stress(s, true);

    /* Method dispatch under stress (LOAD_METHOD allocates). */
    JValue k[1];
    k[0] = B(s, 5);
    Code mc;
    mc.n = 0;
    E(&mc, JO_LOAD_CONST, 0);
    E(&mc, JO_RET, 0);
    JValue m = keep(s, mkfn(s, "SGC::m", 1, 1, k, 1, mc.w, mc.n));
    JValue cls = keep(s, make_class(s, "SGC", j_value_null(), NULL, 0));
    JValue mn[1];
    mn[0] = S(s, "m");
    j_class_set_method_table(s, cls, mn, &m, 1);
    JValue obj = keep(s, j_object_new(s, cls));
    JValue caller = method_caller(s, "call_sgc", "m", 0);
    check_big(s, run_ok(s, caller, &obj, 1), "5");
    /* Containers: push + LEN under stress. */
    JValue arr = keep(s, j_array_new(s));
    JValue pk[1];
    pk[0] = B(s, 7);
    Code pc;
    pc.n = 0;
    E(&pc, JO_LOAD_LOCAL, 0);
    E(&pc, JO_LOAD_CONST, 0);
    E(&pc, JO_ARRAY_PUSH, 0);
    E(&pc, JO_LOAD_LOCAL, 0);
    E(&pc, JO_LEN, 0);
    E(&pc, JO_RET, 0);
    JValue pushlen =
        keep(s, mkfn(s, "sgc_push_len", 1, 1, pk, 1, pc.w, pc.n));
    check_big(s, run_ok(s, pushlen, &arr, 1), "1");
    CHECK(j_array_len(s, arr) == 1);
    /* VALUE_EQ on separately built nested containers. */
    JValue eq = keep(s, binary_fn(s, "sgc_eq", JO_VALUE_EQ));
    JValue a1 = keep(s, j_array_new(s));
    j_array_push(s, a1, B(s, 1));
    j_array_push(s, a1, B(s, 2));
    JValue a2 = keep(s, j_array_new(s));
    j_array_push(s, a2, B(s, 1));
    j_array_push(s, a2, B(s, 2));
    check_bool(run_args2(s, eq, a1, a2), true);
    /* Globals under stress. */
    JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "smod")));
    size_t gslot = 999;
    j_vm_module_add_global(s, mod, S(s, "g"), &gslot);
    CHECK(gslot == 0);
    Code gc;
    gc.n = 0;
    E(&gc, JO_GET_GLOBAL, 0);
    E(&gc, JO_RET, 0);
    JValue getg = keep(s, mkfn(s, "smod_getg", 0, 0, NULL, 0, gc.w, gc.n));
    j_vm_function_set_home(s, getg, mod);
    j_vm_module_set_global(s, mod, 0, B(s, 123));
    check_big(s, run_ok(s, getg, NULL, 0), "123");
    /* Arithmetic under stress: a fresh BigInt result survives. */
    JValue powf = keep(s, binary_fn(s, "sgc_pow", JO_POW));
    check_big(s, run_args2(s, powf, B(s, 2), B(s, 10)), "1024");

    j_gc_set_stress(s, false);
    j_rt_free(s);
    printf("gc_stress_functional: OK\n");
}

static void test_gc_roots(void) {
    g_keep_n = 0;

    /* Rooted module -> globals and global names survive. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t rm = j_root_mark(s);
        size_t km = g_keep_n;
        JValue mod = j_vm_module_new(s, mkstr(s, "Mroot"));
        size_t slot = 999;
        JValue gname = S(s, "gv");
        j_vm_module_add_global(s, mod, gname, &slot);
        j_vm_module_set_global(s, mod, slot, B(s, 777));
        j_root_restore(s, rm);
        g_keep_n = km;
        j_root_push(s, &mod);
        j_gc_collect(s);
        CHECK(j_vm_module_global_count(s, mod) == 1);
        check_big(s, j_vm_module_global_at(s, mod, 0), "777");
        size_t os = 999;
        bool f = false;
        CHECK(j_vm_module_global_index(s, mod, gname, &os, &f) == JR_OK);
        CHECK(f && os == 0);
        j_root_restore(s, rm);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* Rooted class -> method table, static slots, trait names and interface
     * table all survive; after the root is dropped everything is reclaimed. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t rm = j_root_mark(s);
        size_t km = g_keep_n;
        JValue iface = make_class(s, "GCI", j_value_null(), NULL, 0);
        j_class_set_interface(s, iface);
        const char* flds[1] = {"f"};
        JValue cls = make_class(s, "GCC", j_value_null(), flds, 1);
        j_class_set_interfaces(s, cls, &iface, 1);
        JValue tnames[1];
        tnames[0] = S(s, "T_gc");
        j_class_set_trait_names(s, cls, tnames, 1);
        JValue snames[1];
        snames[0] = S(s, "s_gc");
        j_class_set_static_table(s, cls, snames, 1);
        j_class_set_static_value(s, cls, 0, B(s, 55));
        JValue mk[1];
        mk[0] = B(s, 1);
        Code mcode;
        mcode.n = 0;
        E(&mcode, JO_LOAD_CONST, 0);
        E(&mcode, JO_RET, 0);
        JValue m = mkfn(s, "GCC::m", 1, 1, mk, 1, mcode.w, mcode.n);
        JValue mnames[1];
        mnames[0] = S(s, "m");
        j_class_set_method_table(s, cls, mnames, &m, 1);
        j_root_restore(s, rm);
        g_keep_n = km;
        j_root_push(s, &cls);
        j_gc_collect(s);
        JValue got = j_class_find_method(s, cls, mnames[0]);
        CHECK(got.tag == JV_BYTECODE_FN && got.as.ptr == m.as.ptr);
        CHECK(j_class_static_count(s, cls) == 1);
        check_big(s, j_class_static_at(s, cls, 0), "55");
        CHECK(j_class_implements(s, cls, iface));
        {
            JClass* cc = (JClass*)cls.as.ptr;
            CHECK(cc->trait_count == 1 && cc->trait_names != NULL);
            JValue tn;
            tn.tag = JV_STRING;
            tn.as.ptr = cc->trait_names[0];
            CHECK(j_string_equal(s, tn, tnames[0]));
        }
        /* Repeated collection is idempotent while the class is rooted. */
        size_t stable = j_gc_object_count(s);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == stable);
        j_root_restore(s, rm);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* Rooted bound method -> fn + receiver survive. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t rm = j_root_mark(s);
        size_t km = g_keep_n;
        const char* flds[1] = {"left"};
        JValue cls = make_class(s, "BMGC", j_value_null(), flds, 1);
        Code mc;
        mc.n = 0;
        E(&mc, JO_LOAD_LOCAL, 0);
        E(&mc, JO_RET, 0);
        JValue m = mkfn(s, "BMGC::id", 1, 1, NULL, 0, mc.w, mc.n);
        JValue mn[1];
        mn[0] = S(s, "id");
        j_class_set_method_table(s, cls, mn, &m, 1);
        JValue obj = j_object_new(s, cls);
        JValue bm = j_lang_bound_method_new(s, m, obj);
        JValue saved_fn = m;
        JValue saved_recv = obj;
        j_root_restore(s, rm);
        g_keep_n = km;
        j_root_push(s, &bm);
        j_gc_collect(s);
        {
            JBoundMethod* bptr = (JBoundMethod*)bm.as.ptr;
            CHECK(((JGcObject*)bm.as.ptr)->kind == OBJ_METHOD);
            CHECK(bptr->fn.tag == JV_BYTECODE_FN &&
                  bptr->fn.as.ptr == saved_fn.as.ptr);
            CHECK(bptr->receiver.tag == JV_OBJECT &&
                  bptr->receiver.as.ptr == saved_recv.as.ptr);
            CHECK(((JGcObject*)bptr->receiver.as.ptr)->kind == OBJ_OBJECT);
            JClass* oc = ((JObject*)bptr->receiver.as.ptr)->class;
            CHECK(oc->method_count == 1);
            JValue ocls = j_object_class(s, saved_recv);
            CHECK(j_class_find_method(s, ocls, mn[0]).as.ptr ==
                  saved_fn.as.ptr);
        }
        j_root_restore(s, rm);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    printf("gc_roots: OK\n");
}

static void test_gc_cycles(void) {
    g_keep_n = 0;
    /* object <-> array cycle, no external root -> reclaimed. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t rm = j_root_mark(s);
        size_t km = g_keep_n;
        const char* flds[1] = {"f"};
        JValue cls = make_class(s, "Cyc", j_value_null(), flds, 1);
        JValue obj = j_object_new(s, cls);
        JValue arr = j_array_new(s);
        j_array_push(s, arr, obj);
        j_object_set(s, obj, 0, arr);
        j_root_restore(s, rm);
        g_keep_n = km;
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* Method table fn <-> its own constant pool self cycle. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t rm = j_root_mark(s);
        size_t km = g_keep_n;
        JValue k0[1];
        k0[0] = j_value_null();
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_RET, 0);
        JValue fn = mkfn(s, "SelfConst::m", 1, 1, k0, 1, c.w, c.n);
        j_vm_function_set_const(s, fn, 0, fn); /* fn -> constant -> fn */
        JValue cls = make_class(s, "SelfConst", j_value_null(), NULL, 0);
        JValue nm[1];
        nm[0] = S(s, "m");
        j_class_set_method_table(s, cls, nm, &fn, 1);
        j_root_restore(s, rm);
        g_keep_n = km;
        j_root_push(s, &cls);
        j_gc_collect(s);
        JValue got = j_class_find_method(s, cls, nm[0]);
        CHECK(got.as.ptr == fn.as.ptr);
        JValue selfconst =
            j_vm_function_const_at(s, got, 0);
        CHECK(selfconst.tag == JV_BYTECODE_FN &&
              selfconst.as.ptr == fn.as.ptr);
        size_t stable = j_gc_object_count(s);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == stable);
        j_root_restore(s, rm);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* obj.field = bound method; bound.receiver = obj cycle. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t rm = j_root_mark(s);
        size_t km = g_keep_n;
        const char* flds[1] = {"bm"};
        JValue cls = make_class(s, "BMcyc", j_value_null(), flds, 1);
        Code mc;
        mc.n = 0;
        E(&mc, JO_LOAD_LOCAL, 0);
        E(&mc, JO_RET, 0);
        JValue m = mkfn(s, "BMcyc::m", 1, 1, NULL, 0, mc.w, mc.n);
        JValue mn[1];
        mn[0] = S(s, "m");
        j_class_set_method_table(s, cls, mn, &m, 1);
        JValue obj = j_object_new(s, cls);
        JValue bm = j_lang_bound_method_new(s, m, obj);
        j_object_set(s, obj, 0, bm);
        j_root_restore(s, rm);
        g_keep_n = km;
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    printf("gc_cycles: OK\n");
}

static void test_gc_churn(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);
    /* 5000 rounds of class/method/static/trait/interface/module/global/
     * bound-method creation, then root drop + collect.  Every iteration must
     * return the object list to empty without leaks or double frees. */
    for (int it = 0; it < 5000; ++it) {
        size_t rm = j_root_mark(s);
        size_t km = g_keep_n;
        JValue iface = make_class(s, "ChurnI", j_value_null(), NULL, 0);
        j_class_set_interface(s, iface);
        JValue cls = make_class(s, "ChurnC", j_value_null(), NULL, 0);
        j_class_set_interfaces(s, cls, &iface, 1);
        JValue tnames[1];
        tnames[0] = S(s, "ChurnTrait");
        j_class_set_trait_names(s, cls, tnames, 1);
        JValue snames[1];
        snames[0] = S(s, "ChurnStatic");
        j_class_set_static_table(s, cls, snames, 1);
        j_class_set_static_value(s, cls, 0, B(s, it));
        JValue mk[1];
        mk[0] = B(s, 1);
        Code mc;
        mc.n = 0;
        E(&mc, JO_LOAD_CONST, 0);
        E(&mc, JO_RET, 0);
        JValue m = mkfn(s, "ChurnC::m", 1, 1, mk, 1, mc.w, mc.n);
        JValue mnames[1];
        mnames[0] = S(s, "m");
        j_class_set_method_table(s, cls, mnames, &m, 1);
        JValue obj = j_object_new(s, cls);
        JValue bm = j_lang_bound_method_new(s, m, obj);
        JValue mod = j_vm_module_new(s, mkstr(s, "ChurnM"));
        size_t gslot = 999;
        j_vm_module_add_global(s, mod, S(s, "g"), &gslot);
        j_vm_module_set_global(s, mod, gslot, bm);
        j_root_restore(s, rm);
        g_keep_n = km;
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }
    /* j_rt_free on a state that still holds live objects and metadata. */
    {
        JValue cls = make_class(s, "FreeC", j_value_null(), NULL, 0);
        JValue sn[1];
        sn[0] = S(s, "s");
        j_class_set_static_table(s, cls, sn, 1);
        JValue tn[1];
        tn[0] = S(s, "t");
        j_class_set_trait_names(s, cls, tn, 1);
        JValue mn[1];
        mn[0] = S(s, "m");
        JValue k0[1];
        k0[0] = B(s, 1);
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_RET, 0);
        JValue m = mkfn(s, "FreeC::m", 1, 1, k0, 1, c.w, c.n);
        j_class_set_method_table(s, cls, mn, &m, 1);
        JValue mod = j_vm_module_new(s, mkstr(s, "FreeM"));
        size_t gslot = 0;
        j_vm_module_add_global(s, mod, S(s, "g"), &gslot);
    }
    j_rt_free(s);
    printf("gc_churn: OK\n");
}

static void test_gc_realloc_follow(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t n = 300;
    uint32_t* code = (uint32_t*)malloc((n + 2) * sizeof(uint32_t));
    CHECK(code != NULL);
    for (size_t i = 0; i < n; ++i) {
        code[i] = U(JO_LOAD_LOCAL, (uint32_t)i);
    }
    code[n] = U(JO_NEW_TUPLE, (uint32_t)n);
    code[n + 1] = U(JO_RET, 0);
    JValue fn = keep(s, mkfn(s, "big_tuple", n, n, NULL, 0, code, n + 2));
    free(code);
    JValue one = B(s, 42);
    JValue* args = (JValue*)malloc(n * sizeof(JValue));
    CHECK(args != NULL);
    for (size_t i = 0; i < n; ++i) args[i] = one;
    j_gc_set_stress(s, true);
    JValue tup = run_ok(s, fn, args, n);
    j_gc_set_stress(s, false);
    free(args);
    CHECK(tup.tag == JV_TUPLE && j_tuple_len(s, tup) == n);
    for (size_t i = 0; i < n; ++i) {
        check_big(s, j_tuple_get(s, tup, i), "42");
    }
    keep(s, tup);
    j_gc_collect(s);
    CHECK(j_tuple_len(s, tup) == n);
    j_rt_free(s);
    printf("gc_realloc_follow: OK\n");
}

/* ---- Constructor flow (front-end encoded) and enum-as-singleton policy ---- */

static void test_constructor_enum(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* _init is ordinary front-end code: NEW_OBJECT + DUP + LOAD_METHOD +
     * CALL + POP leaves the initialised instance on the stack. */
    const char* flds[2] = {"x", "y"};
    JValue cls = keep(s, make_class(s, "Point", j_value_null(), flds, 2));
    Code ic;
    ic.n = 0;
    E(&ic, JO_LOAD_LOCAL, 0);
    E(&ic, JO_LOAD_LOCAL, 1);
    E(&ic, JO_SET_FIELD, 0);
    E(&ic, JO_LOAD_LOCAL, 0);
    E(&ic, JO_LOAD_LOCAL, 2);
    E(&ic, JO_SET_FIELD, 1);
    E(&ic, JO_LOAD_NULL, 0);
    E(&ic, JO_RET, 0);
    JValue init = keep(s, mkfn(s, "Point::_init", 3, 3, NULL, 0, ic.w,
                                 ic.n));
    JValue mn[1];
    mn[0] = S(s, "_init");
    j_class_set_method_table(s, cls, mn, &init, 1);
    JValue k[4];
    k[0] = cls;
    k[1] = mn[0];
    k[2] = B(s, 10);
    k[3] = B(s, 20);
    Code cc;
    cc.n = 0;
    E(&cc, JO_LOAD_CONST, 0);
    E(&cc, JO_NEW_OBJECT, 0);
    E(&cc, JO_DUP, 0);
    E(&cc, JO_LOAD_METHOD, 1);
    E(&cc, JO_LOAD_CONST, 2);
    E(&cc, JO_LOAD_CONST, 3);
    E(&cc, JO_CALL, 2);
    E(&cc, JO_POP, 0);
    E(&cc, JO_RET, 0);
    JValue ctor = keep(s, mkfn(s, "construct_point", 0, 0, k, 4, cc.w,
                               cc.n));
    JValue p = run_ok(s, ctor, NULL, 0);
    CHECK(p.tag == JV_OBJECT && j_object_field_count(s, p) == 2);
    check_big(s, j_object_get(s, p, 0), "10");
    check_big(s, j_object_get(s, p, 1), "20");
    keep(s, p);
    /* Class constant through LOAD_CONST is the same class handle. */
    {
        Code lc;
        lc.n = 0;
        E(&lc, JO_LOAD_CONST, 0);
        E(&lc, JO_RET, 0);
        JValue getcls = keep(s, mkfn(s, "load_class_const", 0, 0, k, 1,
                                     lc.w, lc.n));
        JValue got = run_ok(s, getcls, NULL, 0);
        CHECK(got.tag == JV_OBJECT && got.as.ptr == cls.as.ptr);
    }
    /* Enum = class handle + pre-built singleton instances in the constant
     * pool: same member -> same identity, int(member) = GET_FIELD 0,
     * "is EnumType" = IS_KIND. */
    {
        const char* ef[1] = {"value"};
        JValue ecls = keep(s, make_class(s, "Color", j_value_null(), ef, 1));
        JValue red = keep(s, j_object_new(s, ecls));
        JValue blue = keep(s, j_object_new(s, ecls));
        j_object_set(s, red, 0, B(s, 1));
        j_object_set(s, blue, 0, B(s, 2));
        JValue ek[4];
        ek[0] = ecls;
        ek[1] = red;
        ek[2] = red; /* alias member */
        ek[3] = blue;
        Code ec;
        ec.n = 0;
        E(&ec, JO_LOAD_CONST, 1);
        E(&ec, JO_IS_KIND, 0);
        E(&ec, JO_RET, 0);
        JValue isred = keep(s, mkfn(s, "is_color", 0, 0, ek, 4, ec.w, ec.n));
        check_bool(run_ok(s, isred, NULL, 0), true);
        ec.n = 0;
        E(&ec, JO_LOAD_CONST, 1);
        E(&ec, JO_GET_FIELD, 0);
        E(&ec, JO_RET, 0);
        JValue intred = keep(s, mkfn(s, "color_int", 0, 0, ek, 4, ec.w,
                                     ec.n));
        check_big(s, run_ok(s, intred, NULL, 0), "1");
        ec.n = 0;
        E(&ec, JO_LOAD_CONST, 1);
        E(&ec, JO_LOAD_CONST, 2);
        E(&ec, JO_EQ, 0);
        E(&ec, JO_RET, 0);
        JValue same = keep(s, mkfn(s, "color_alias_eq", 0, 0, ek, 4, ec.w,
                                   ec.n));
        check_bool(run_ok(s, same, NULL, 0), true);
        ec.n = 0;
        E(&ec, JO_LOAD_CONST, 1);
        E(&ec, JO_LOAD_CONST, 3);
        E(&ec, JO_EQ, 0);
        E(&ec, JO_RET, 0);
        JValue diff = keep(s, mkfn(s, "color_diff_eq", 0, 0, ek, 4, ec.w,
                                   ec.n));
        check_bool(run_ok(s, diff, NULL, 0), false);
    }
    j_rt_free(s);
    printf("constructor_enum: OK\n");
}

/* ---- Abort-class programming errors (child processes) ---- */

static JValue g_probe_class;

static JResult native_setter_during_run(JState* s, const JValue* args,
                                        size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    (void)out;
    j_class_set_abstract(s, g_probe_class);
    return JR_OK;
}

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    uint32_t retc[1] = {U(JO_RET, 0)};

    if (strcmp(mode, "method-table-twice") == 0 ||
        strcmp(mode, "method-table-callable") == 0 ||
        strcmp(mode, "method-table-dup") == 0 ||
        strcmp(mode, "method-table-nonstring") == 0) {
        JValue cls = keep(s, make_class(s, "AT", j_value_null(), NULL, 0));
        JValue nm = S(s, "m");
        JValue names[2];
        names[0] = nm;
        names[1] = nm;
        JValue k[1];
        k[0] = j_value_null();
        JValue bc = mkfn(s, "AT::m", 1, 1, k, 1, retc, 1);
        if (strcmp(mode, "method-table-twice") == 0) {
            j_class_set_method_table(s, cls, names, &bc, 1);
            j_class_set_method_table(s, cls, names, &bc, 1);
        } else if (strcmp(mode, "method-table-callable") == 0) {
            JValue nf = make_native(s, "nf", 0, native_capture_arg);
            JValue cal = j_callable_from_function(s, nf);
            CHECK(cal.tag == JV_CALLABLE);
            j_class_set_method_table(s, cls, names, &cal, 1);
        } else if (strcmp(mode, "method-table-dup") == 0) {
            j_class_set_method_table(s, cls, names, (JValue[]){bc, bc}, 2);
        } else {
            JValue bad = B(s, 1);
            j_class_set_method_table(s, cls, &bad, &bc, 1);
        }
    } else if (strcmp(mode, "static-table-twice") == 0 ||
               strcmp(mode, "static-table-dup") == 0) {
        JValue cls = keep(s, make_class(s, "AS", j_value_null(), NULL, 0));
        JValue nm = S(s, "s");
        JValue names[2];
        names[0] = nm;
        names[1] = nm;
        if (strcmp(mode, "static-table-twice") == 0) {
            j_class_set_static_table(s, cls, names, 1);
            j_class_set_static_table(s, cls, names, 1);
        } else {
            j_class_set_static_table(s, cls, names, 2);
        }
    } else if (strcmp(mode, "trait-twice") == 0 ||
               strcmp(mode, "trait-nonstring") == 0) {
        JValue cls = keep(s, make_class(s, "ATT", j_value_null(), NULL, 0));
        JValue nm = S(s, "t");
        if (strcmp(mode, "trait-twice") == 0) {
            j_class_set_trait_names(s, cls, &nm, 1);
            j_class_set_trait_names(s, cls, &nm, 1);
        } else {
            JValue bad = B(s, 1);
            j_class_set_trait_names(s, cls, &bad, 1);
        }
    } else if (strcmp(mode, "interfaces-noninterface") == 0 ||
               strcmp(mode, "interfaces-self") == 0 ||
               strcmp(mode, "interfaces-dup") == 0) {
        JValue cls = keep(s, make_class(s, "AI", j_value_null(), NULL, 0));
        JValue iface = keep(s, make_class(s, "AIF", j_value_null(), NULL, 0));
        if (strcmp(mode, "interfaces-self") == 0) {
            j_class_set_interface(s, cls);
            j_class_set_interfaces(s, cls, &cls, 1);
        } else if (strcmp(mode, "interfaces-dup") == 0) {
            j_class_set_interface(s, iface);
            JValue arr[2];
            arr[0] = iface;
            arr[1] = iface;
            j_class_set_interfaces(s, cls, arr, 2);
        } else {
            j_class_set_interfaces(s, cls, &iface, 1);
        }
    } else if (strcmp(mode, "abstract-twice") == 0) {
        JValue cls = keep(s, make_class(s, "AA", j_value_null(), NULL, 0));
        j_class_set_abstract(s, cls);
        j_class_set_abstract(s, cls);
    } else if (strcmp(mode, "interface-twice") == 0) {
        JValue cls = keep(s, make_class(s, "AAI", j_value_null(), NULL, 0));
        j_class_set_interface(s, cls);
        j_class_set_interface(s, cls);
    } else if (strcmp(mode, "add-global-dup") == 0 ||
               strcmp(mode, "add-global-nonstring") == 0) {
        JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "AM")));
        JValue nm = S(s, "g");
        size_t slot = 0;
        j_vm_module_add_global(s, mod, nm, &slot);
        if (strcmp(mode, "add-global-dup") == 0) {
            j_vm_module_add_global(s, mod, nm, &slot);
        } else {
            JValue bad = B(s, 1);
            j_vm_module_add_global(s, mod, bad, &slot);
        }
    } else if (strcmp(mode, "global-at-oob") == 0 ||
               strcmp(mode, "set-global-oob") == 0) {
        JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "AG")));
        if (strcmp(mode, "global-at-oob") == 0) {
            (void)j_vm_module_global_at(s, mod, 0);
        } else {
            j_vm_module_set_global(s, mod, 0, j_value_null());
        }
    } else if (strcmp(mode, "home-twice") == 0) {
        JValue fn = mkfn(s, "homefn", 0, 0, NULL, 0, retc, 1);
        j_vm_function_set_home(s, fn, j_value_null());
        j_vm_function_set_home(s, fn, j_value_null());
    } else if (strcmp(mode, "variadic-twice") == 0) {
        JValue fn = mkfn(s, "varfn", 1, 1, NULL, 0, retc, 1);
        j_vm_function_set_variadic(s, fn);
        j_vm_function_set_variadic(s, fn);
    } else if (strcmp(mode, "variadic-arity0") == 0) {
        JValue fn = mkfn(s, "varfn0", 0, 0, NULL, 0, retc, 1);
        j_vm_function_set_variadic(s, fn);
    } else if (strcmp(mode, "super-twice") == 0) {
        JValue fn = mkfn(s, "superfn", 0, 0, NULL, 0, retc, 1);
        j_vm_function_set_super_target(s, fn, j_value_null());
        j_vm_function_set_super_target(s, fn, j_value_null());
    } else if (strcmp(mode, "find-method-nonstring") == 0) {
        JValue cls = keep(s, make_class(s, "AF", j_value_null(), NULL, 0));
        JValue bad = B(s, 1);
        (void)j_class_find_method(s, cls, bad);
    } else if (strcmp(mode, "static-at-oob") == 0) {
        JValue cls = keep(s, make_class(s, "AST", j_value_null(), NULL, 0));
        (void)j_class_static_at(s, cls, 0);
    } else if (strcmp(mode, "setter-running") == 0) {
        g_probe_class = make_class(s, "AR", j_value_null(), NULL, 0);
        j_root_push(s, &g_probe_class);
        JValue nf = make_native(s, "setter_cb", 0, native_setter_during_run);
        JValue ck[1];
        ck[0] = nf;
        Code c;
        c.n = 0;
        E(&c, JO_LOAD_CONST, 0);
        E(&c, JO_CALL, 0);
        E(&c, JO_RET, 0);
        JValue caller = mkfn(s, "abort_caller", 0, 0, ck, 1, c.w, c.n);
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

static void test_abort_cases(const char* argv0) {
    static const char* const modes[] = {
        "method-table-twice", "method-table-callable", "method-table-dup",
        "method-table-nonstring", "static-table-twice", "static-table-dup",
        "trait-twice", "trait-nonstring", "interfaces-noninterface",
        "interfaces-self", "interfaces-dup", "abstract-twice",
        "interface-twice", "add-global-dup", "add-global-nonstring",
        "global-at-oob", "set-global-oob", "home-twice", "variadic-twice",
        "variadic-arity0", "super-twice", "find-method-nonstring",
        "static-at-oob", "setter-running",
    };
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
        if (!self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for mode '%s'\n", modes[i]);
            CHECK(false);
        }
    }
    printf("abort_cases: OK\n");
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    /* Children of the abort probes must terminate without a CRT dialog. */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1) {
        abort_child_mode(argv[1]);
        return 0;
    }
    test_containers_basic();
    test_containers_errors();
    test_dict_set_basic();
    test_dict_set_errors();
    test_value_eq_strings();
    test_value_eq_numeric();
    test_numeric();
    test_bigint_to_double();
    test_classes_and_fields();
    test_static_kind_trait_interfaces();
    test_methods_basic();
    test_call_tuple_variadic();
    test_method_exceptions_finally();
    test_globals_modules();
    test_validation_limits();
    test_tasks_snapshots();
    test_gc_stress_functional();
    test_gc_roots();
    test_gc_cycles();
    test_gc_churn();
    test_gc_realloc_follow();
    test_constructor_enum();
    test_abort_cases(argv[0]);
    printf("all RN-I-A VM language tests passed\n");
    return 0;
}
