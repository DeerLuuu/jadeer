/* Self-tests for the VM-0 bytecode VM core.
 *
 * Contract: docs/RUNTIME_NATIVE_VM_CORE_CONTRACT.md (frozen round 1).
 * Covers the hand-written bytecode matrix: construction/encoding/validation,
 * modules, arithmetic, locals/stack, branches/loops, comparisons, bytecode
 * calls/recursion, native JFunction/JCallable calls, step/depth/slot limits,
 * type/arity/stack errors, diagnostics/unwind, GC roots/cycles/stress and
 * the abort-class programming errors (run in child processes). */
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

/* ---- White-box assertions for the frozen VM-0 layouts ---- */

_Static_assert(JV_BYTECODE_FN == 14, "JV_BYTECODE_FN appended as 14");
_Static_assert(JR_ERR_VM_STACK_OVERFLOW == 7 && JR_ERR_STEP_LIMIT == 8 &&
                   JR_ERR_BAD_ENCODING == 9,
               "VM-0 JResult values appended");
_Static_assert(OBJ_BYTECODE_FN == 12 && OBJ_MODULE == 13,
               "VM-0 JObjKind values appended");
_Static_assert(JO_NOP == 0x00 && JO_RET == 0x14 && JO_CALL == 0x13,
               "opcode values frozen");
_Static_assert(sizeof(JValue) == 16, "JValue layout unchanged on x64");
_Static_assert(offsetof(JBytecodeFunction, name) == sizeof(JGcObject),
               "JBytecodeFunction.name offset");
_Static_assert(offsetof(JBytecodeFunction, arity) == 32,
               "JBytecodeFunction.arity offset");
_Static_assert(offsetof(JBytecodeFunction, local_count) == 40,
               "JBytecodeFunction.local_count offset");
_Static_assert(offsetof(JBytecodeFunction, constants) == 48,
               "JBytecodeFunction.constants offset");
_Static_assert(offsetof(JBytecodeFunction, const_count) == 56,
               "JBytecodeFunction.const_count offset");
_Static_assert(offsetof(JBytecodeFunction, code) == 64,
               "JBytecodeFunction.code offset");
_Static_assert(offsetof(JBytecodeFunction, code_len) == 72,
               "JBytecodeFunction.code_len offset");
_Static_assert(offsetof(JBytecodeFunction, line_table) == 80,
               "JBytecodeFunction.line_table offset");
_Static_assert(offsetof(JBytecodeFunction, validated) == 88,
               "JBytecodeFunction.validated offset");
_Static_assert(offsetof(JBytecodeFunction, ex_table) == 96,
               "JBytecodeFunction.ex_table offset (RN-D)");
_Static_assert(offsetof(JBytecodeFunction, ex_count) == 104,
               "JBytecodeFunction.ex_count offset (RN-D)");
_Static_assert(sizeof(JBytecodeFunction) == 152,
               "JBytecodeFunction size on x64 (RN-I-A appended)");
_Static_assert(offsetof(JBytecodeFunction, home) == 112 &&
                   offsetof(JBytecodeFunction, variadic) == 128 &&
                   offsetof(JBytecodeFunction, super_target) == 136,
               "JBytecodeFunction RN-I-A append offsets");
_Static_assert(offsetof(JModule, name) == 24, "JModule.name offset");
_Static_assert(offsetof(JModule, functions) == 32, "JModule.functions offset");
_Static_assert(offsetof(JModule, function_count) == 40,
               "JModule.function_count offset");
_Static_assert(offsetof(JModule, function_cap) == 48,
               "JModule.function_cap offset");
_Static_assert(sizeof(JModule) == 88, "JModule size on x64 (RN-I-A appended)");
_Static_assert(offsetof(JModule, globals) == 56 &&
                   offsetof(JModule, global_names) == 64 &&
                   offsetof(JModule, global_count) == 72 &&
                   offsetof(JModule, global_cap) == 80,
               "JModule RN-I-A append offsets");
_Static_assert(sizeof(JVmFrame) == 24 && offsetof(JVmFrame, ip) == 8 &&
                   offsetof(JVmFrame, ret_pending) == 16,
               "JVmFrame layout (RN-D)");
_Static_assert(offsetof(JVm, stack) == 0 && offsetof(JVm, stack_len) == 8 &&
                   offsetof(JVm, stack_cap) == 16 &&
                   offsetof(JVm, frames) == 24 &&
                   offsetof(JVm, frame_len) == 32 &&
                   offsetof(JVm, frame_cap) == 40 &&
                   offsetof(JVm, steps_left) == 48 &&
                   offsetof(JVm, max_steps) == 56 &&
                   offsetof(JVm, max_depth) == 64 &&
                   offsetof(JVm, max_stack_slots) == 72 &&
                   offsetof(JVm, running) == 80 &&
                   offsetof(JVm, last_error) == 88 &&
                   offsetof(JVm, stack_root) == 128 &&
                   offsetof(JVm, pending_ex) == 136 &&
                   offsetof(JVm, pending_ret) == 144 &&
                   offsetof(JVm, ex_root) == 152 &&
                   offsetof(JVm, ret_root) == 160 &&
                   offsetof(JVm, scan_frame) == 168 &&
                   offsetof(JVm, scan_entry) == 176 &&
                   offsetof(JVm, scan_ip) == 184,
               "JVm frozen layout");
_Static_assert(sizeof(JVm) == 240 && offsetof(JVm, owner) == 192,
               "JVm size on x64 (RN-F appends owner)");
_Static_assert(sizeof(JVmErrorInfo) == 40 &&
                   offsetof(JVmErrorInfo, fn) == 8 &&
                   offsetof(JVmErrorInfo, ip) == 24 &&
                   offsetof(JVmErrorInfo, line) == 32,
               "JVmErrorInfo layout");

/* ---- Small helpers ---- */

static uint32_t U(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue make_string(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue parse_big(JState* s, const char* text) {
    JValue v;
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue make_bc(JState* s, const char* name, size_t arity,
                      size_t local_count, const JValue* constants,
                      size_t const_count, const uint32_t* code,
                      size_t code_len) {
    JValue nm = make_string(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static void check_big_text(JState* s, JValue v, const char* want) {
    /* Language int result: either representation renders identically. */
    CHECK(j_value_is_int(v));
    size_t needed = j_bigint_to_str_size(s, v);
    char* buf = (char*)malloc(needed);
    CHECK(buf != NULL);
    CHECK(j_bigint_to_str(s, v, buf, needed) == JR_OK);
    CHECK(strcmp(buf, want) == 0);
    free(buf);
}

static void check_bool(JValue v, bool want) {
    CHECK(v.tag == JV_BOOL);
    CHECK(v.as.b == want);
}

static JValue sentinel_value(void) {
    JValue v;
    v.tag = JV_BOOL;
    v.as.b = true;
    return v;
}

static JValue run_ok(JState* s, JValue fn, const JValue* args, size_t argc) {
    JValue out;
    out.tag = JV_INT; /* sentinel; must be overwritten on success */
    out.as.ptr = NULL;
    JResult r = j_vm_run(s, fn, args, argc, &out);
    if (r != JR_OK) {
        JVmErrorInfo e;
        j_vm_last_error(s, &e);
        fprintf(stderr, "j_vm_run failed: r=%d ip=%zu line=%u\n", (int)r, e.ip,
                (unsigned)e.line);
    }
    CHECK(r == JR_OK);
    CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0 && !s->vm.running &&
          s->vm.stack_root == 0);
    return out;
}

static JResult run_err(JState* s, JValue fn, const JValue* args, size_t argc,
                       JValue* out) {
    *out = sentinel_value();
    JResult r = j_vm_run(s, fn, args, argc, out);
    CHECK(r != JR_OK);
    CHECK(out->tag == JV_BOOL && out->as.b == true);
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

static JValue make_native(JState* s, const char* name, size_t arity,
                          JNativeFn cb) {
    JValue nm = make_string(s, name);
    JValue fn = j_function_new(s, nm, arity, false, cb);
    CHECK(fn.tag == JV_FUNCTION);
    return fn;
}

/* ---- Native callbacks used by the calling tests ---- */

static JResult native_add(JState* s, const JValue* args, size_t argc,
                          JValue* out) {
    CHECK(argc == 2);
    /* The VM passes ints as JValues in either representation. */
    CHECK(j_value_is_int(args[0]) && j_value_is_int(args[1]));
    *out = j_bigint_add(s, args[0], args[1]);
    return JR_OK;
}

static JResult native_fail(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    (void)out;
    return JR_ERR_RANGE;
}

static JResult native_alloc_add(JState* s, const JValue* args, size_t argc,
                                JValue* out) {
    CHECK(argc == 2);
    /* Each allocation is a stress-collection point; the arguments and the
     * callee stay reachable through the VM stack / j_function_call roots. */
    for (int i = 0; i < 10; ++i) {
        JValue arr = j_array_new(s);
        j_array_push(s, arr, args[0]);
    }
    *out = j_bigint_add(s, args[0], args[1]);
    return JR_OK;
}

static int g_tick_count = 0;

static JResult native_tick(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)s;
    (void)args;
    CHECK(argc == 0);
    g_tick_count++;
    *out = j_value_null();
    return JR_OK;
}

/* Globals for the nested-run / in-run mutation abort children. */
static JValue g_nested_fn;
static bool g_nested_fn_set = false;

static JResult native_nested_run(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args;
    (void)argc;
    JValue inner;
    CHECK(g_nested_fn_set);
    (void)j_vm_run(s, g_nested_fn, NULL, 0, &inner);
    *out = j_value_null();
    return JR_OK;
}

static JResult native_set_const_in_run(JState* s, const JValue* args,
                                       size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    CHECK(g_nested_fn_set);
    j_vm_function_set_const(s, g_nested_fn, 0, j_value_null());
    *out = j_value_null();
    return JR_OK;
}

static JResult native_set_lines_in_run(JState* s, const JValue* args,
                                       size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    static const uint32_t lines[2] = {1, 2};
    CHECK(g_nested_fn_set);
    j_vm_function_set_line_table(s, g_nested_fn, lines);
    *out = j_value_null();
    return JR_OK;
}

static JResult native_free_in_run(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    (void)args;
    (void)argc;
    (void)out;
    j_rt_free(s);
    return JR_OK;
}

/* ---- P-01/P-02/P-03: encoding, construction, accessors, validation cache ---- */

static void test_encoding_and_function_api(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    CHECK(U(JO_NOP, 0) == 0x00000000u);
    CHECK(U(JO_LOAD_TRUE, 0) == 0x02000000u);
    CHECK(U(JO_RET, 0) == 0x14000000u);
    CHECK(U(JO_CALL, 0x00ABCDEFu) == 0x13ABCDEFu);
    CHECK(U((JOp)0xFF, 0x00FFFFFFu) == 0xFFFFFFFFu);
    CHECK(U((JOp)0x15, 0) == 0x15000000u);

    /* Fresh state: zeroed diagnostics and zeroed VM state. */
    JVmErrorInfo e0;
    j_vm_last_error(s, &e0);
    CHECK(e0.code == JR_OK && e0.fn.tag == JV_NULL && e0.ip == 0 &&
          e0.line == 0);
    CHECK(s->vm.stack == NULL && s->vm.stack_len == 0 &&
          s->vm.stack_cap == 0 && s->vm.frames == NULL &&
          s->vm.frame_len == 0 && s->vm.max_steps == 0 &&
          s->vm.max_depth == 0 && s->vm.max_stack_slots == 0 &&
          !s->vm.running && s->vm.stack_root == 0);

    JValue fn;
    {
        /* The inputs are local buffers that are clobbered right after the
         * construction call: j_vm_function_new must have copied them. */
        JValue k[5];
        uint32_t code[6];
        k[0] = j_value_null();
        k[1] = j_value_bool(true);
        k[2] = j_value_float(2.5);
        k[3] = j_bigint_from_i64(s, 7);
        k[4] = make_string(s, "hi");
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_LOAD_CONST, 2);
        code[3] = U(JO_LOAD_CONST, 3);
        code[4] = U(JO_LOAD_CONST, 4);
        code[5] = U(JO_RET, 0);
        JValue nm = make_string(s, "copyfn");
        JValue out;
        CHECK(j_vm_function_new(s, nm, 2, 4, k, 5, code, 6, &out) == JR_OK);
        fn = out;
        CHECK(j_vm_function_is_validated(s, fn) == false);
        for (size_t i = 0; i < 5; ++i) k[i] = j_value_bool(false);
        for (size_t i = 0; i < 6; ++i) code[i] = 0xDEADBEEFu;
    }

    CHECK(j_vm_function_arity(s, fn) == 2);
    CHECK(j_vm_function_local_count(s, fn) == 4);
    CHECK(j_vm_function_const_count(s, fn) == 5);
    CHECK(j_vm_function_code_len(s, fn) == 6);

    JValue nm = j_vm_function_name(s, fn);
    CHECK(nm.tag == JV_STRING);
    CHECK(j_string_len(s, nm) == 6);
    CHECK(memcmp(j_string_data(s, nm), "copyfn", 6) == 0);

    CHECK(j_vm_function_const_at(s, fn, 0).tag == JV_NULL);
    CHECK(j_vm_function_const_at(s, fn, 1).tag == JV_BOOL &&
          j_vm_function_const_at(s, fn, 1).as.b == true);
    CHECK(j_vm_function_const_at(s, fn, 2).tag == JV_FLOAT &&
          j_vm_function_const_at(s, fn, 2).as.f == 2.5);
    check_big_text(s, j_vm_function_const_at(s, fn, 3), "7");
    CHECK(j_vm_function_const_at(s, fn, 4).tag == JV_STRING);
    CHECK(memcmp(j_string_data(s, j_vm_function_const_at(s, fn, 4)), "hi",
                 2) == 0);

    /* set_const replaces one slot in place. */
    JValue replacement = j_bigint_from_i64(s, 99);
    j_vm_function_set_const(s, fn, 3, replacement);
    check_big_text(s, j_vm_function_const_at(s, fn, 3), "99");

    /* Validate caches its result in the function's validated flag. */
    CHECK(j_vm_validate(s, fn) == JR_OK);
    CHECK(j_vm_function_is_validated(s, fn) == true);
    CHECK(j_vm_validate(s, fn) == JR_OK);

    /* Line table copied once; a NULL call is a no-op even after setting. */
    uint32_t lines[6] = {100, 101, 102, 103, 104, 105};
    j_vm_function_set_line_table(s, fn, lines);
    JBytecodeFunction* raw = (JBytecodeFunction*)fn.as.ptr;
    CHECK(raw->line_table != NULL);
    for (size_t i = 0; i < 6; ++i) {
        CHECK(raw->line_table[i] == lines[i]);
        lines[i] = 0;
    }
    for (size_t i = 0; i < 6; ++i) CHECK(raw->line_table[i] == 100 + i);
    j_vm_function_set_line_table(s, fn, NULL);

    /* NULL buffers are allowed exactly when the counts are zero. */
    JValue empty;
    CHECK(j_vm_function_new(s, nm, 0, 0, NULL, 0, NULL, 0, &empty) == JR_OK);
    CHECK(j_vm_function_const_count(s, empty) == 0);
    CHECK(j_vm_function_code_len(s, empty) == 0);
    CHECK(j_vm_function_is_validated(s, empty) == false);
    CHECK(j_vm_validate(s, empty) == JR_OK);
    JValue null_out = run_ok(s, empty, NULL, 0);
    CHECK(null_out.tag == JV_NULL);

    /* Execute the constructed function: it pushes all five constants and
     * returns the top one (the string "hi"). */
    JValue dummy_args[2];
    dummy_args[0] = j_value_bool(false);
    dummy_args[1] = j_value_bool(false);
    JValue res = run_ok(s, fn, dummy_args, 2);
    CHECK(res.tag == JV_STRING);
    CHECK(j_string_len(s, res) == 2);
    CHECK(memcmp(j_string_data(s, res), "hi", 2) == 0);

    j_rt_free(s);
    printf("encoding_and_function_api: OK\n");
}

/* ---- P-04: module registry ---- */

static void test_modules(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue mname = make_string(s, "mod");
    JValue m = j_vm_module_new(s, mname);
    CHECK(m.tag == JV_OBJECT);
    CHECK(m.as.ptr != NULL);
    CHECK(((JGcObject*)m.as.ptr)->kind == OBJ_MODULE);
    CHECK(j_vm_module_function_count(s, m) == 0);

    JValue f1 = make_bc(s, "f", 0, 0, NULL, 0, NULL, 0);
    JValue f2 = make_bc(s, "f", 0, 0, NULL, 0, NULL, 0);
    JValue g = make_bc(s, "g", 0, 0, NULL, 0, NULL, 0);

    CHECK(j_vm_module_add_function(s, m, f1) == JR_OK);
    CHECK(j_vm_module_add_function(s, m, f2) == JR_OK);
    CHECK(j_vm_module_add_function(s, m, g) == JR_OK);
    CHECK(j_vm_module_function_count(s, m) == 3);
    CHECK(j_vm_function_is_validated(s, f1));

    JValue fname = make_string(s, "f");
    JValue hit = j_vm_module_find_function(s, m, fname);
    CHECK(hit.tag == JV_BYTECODE_FN);
    CHECK(j_value_equal(s, hit, f1));
    CHECK(!j_value_equal(s, hit, f2));

    JValue gname = make_string(s, "g");
    CHECK(j_value_equal(s, j_vm_module_find_function(s, m, gname), g));
    CHECK(j_value_equal(s, j_vm_module_function_at(s, m, 0), f1));
    CHECK(j_value_equal(s, j_vm_module_function_at(s, m, 1), f2));
    CHECK(j_value_equal(s, j_vm_module_function_at(s, m, 2), g));

    JValue missing = make_string(s, "no-such");
    CHECK(j_vm_module_find_function(s, m, missing).tag == JV_NULL);

    /* Module handles follow RN-C JV_OBJECT semantics: identity equal and
     * unhashable. */
    JValue m2 = j_vm_module_new(s, mname);
    CHECK(j_value_equal(s, m, m));
    CHECK(!j_value_equal(s, m, m2));
    uint64_t hash = 0;
    CHECK(j_value_hash(s, m, &hash) == false);

    /* Non-bytecode handles are rejected with zero side effects. */
    CHECK(j_vm_module_add_function(s, m, fname) == JR_ERR_BAD_TAG);
    CHECK(j_vm_module_add_function(s, m, j_value_null()) == JR_ERR_BAD_TAG);
    CHECK(j_vm_module_function_count(s, m) == 3);

    /* A structurally invalid program is not registered and its rejection is
     * reported through last_error. */
    uint32_t badcode[1] = {U((JOp)0x4F, 0)};
    JValue bad = make_bc(s, "bad", 0, 0, NULL, 0, badcode, 1);
    uint32_t lines[1] = {41};
    j_vm_function_set_line_table(s, bad, lines);
    CHECK(j_vm_module_add_function(s, m, bad) == JR_ERR_BAD_ENCODING);
    CHECK(j_vm_module_function_count(s, m) == 3);
    check_error(s, JR_ERR_BAD_ENCODING, bad, 0, 41);
    CHECK(j_vm_function_is_validated(s, bad) == false);

    j_rt_free(s);
    printf("modules: OK\n");
}

/* ---- N-02: validation negatives ---- */

static void validate_single(JState* s, uint32_t unit_value, size_t const_count,
                            size_t local_count, bool expect_ok) {
    JValue k[1];
    k[0] = j_value_bool(true);
    JValue fn = make_bc(s, "probe", 0, local_count,
                        const_count > 0 ? k : NULL, const_count, &unit_value, 1);
    JResult r = j_vm_validate(s, fn);
    if (expect_ok) {
        CHECK(r == JR_OK);
        CHECK(j_vm_function_is_validated(s, fn) == true);
    } else {
        CHECK(r == JR_ERR_BAD_ENCODING);
        CHECK(j_vm_function_is_validated(s, fn) == false);
        JVmErrorInfo e;
        j_vm_last_error(s, &e);
        CHECK(e.code == JR_ERR_BAD_ENCODING);
        CHECK(e.fn.tag == JV_BYTECODE_FN && e.fn.as.ptr == fn.as.ptr);
        CHECK(e.ip == 0);
        CHECK(e.line == 0);
    }
}

static void test_validation_negatives(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Positive boundary samples (each a complete single-unit program). */
    validate_single(s, U(JO_NOP, 0), 0, 0, true);
    validate_single(s, U(JO_LOAD_NULL, 0), 0, 0, true);
    validate_single(s, U(JO_LOAD_TRUE, 0), 0, 0, true);
    validate_single(s, U(JO_LOAD_FALSE, 0), 0, 0, true);
    validate_single(s, U(JO_RET, 0), 0, 0, true);
    validate_single(s, U(JO_LOAD_CONST, 0), 1, 0, true);
    validate_single(s, U(JO_LOAD_LOCAL, 0), 0, 1, true);
    validate_single(s, U(JO_STORE_LOCAL, 0), 0, 1, true);
    validate_single(s, U(JO_JUMP, 0), 0, 0, true);
    validate_single(s, U(JO_JUMP_IF_FALSE, 0), 0, 0, true);
    validate_single(s, U(JO_JUMP_IF_TRUE, 0), 0, 0, true);
    validate_single(s, U(JO_CALL, 0), 0, 0, true);
    validate_single(s, U(JO_CALL, 0x00FFFFFFu), 0, 0, true);

    /* V1: unknown opcodes (closures batch 6: reserved 0x4F..0xFF; 0x00..0x4E defined). */
    validate_single(s, U((JOp)0x4F, 0), 0, 0, false);
    validate_single(s, U((JOp)0x4F, 0), 0, 0, false);
    validate_single(s, U((JOp)0xFF, 0), 0, 0, false);
    validate_single(s, U(JO_AWAIT, 0), 0, 0, true);
    validate_single(s, U(JO_YIELD, 0), 0, 0, true);

    /* V2: operand-less opcodes must encode operand == 0. */
    validate_single(s, U(JO_NOP, 1), 0, 0, false);
    validate_single(s, U(JO_LOAD_NULL, 1), 0, 0, false);
    validate_single(s, U(JO_LOAD_TRUE, 1), 0, 0, false);
    validate_single(s, U(JO_LOAD_FALSE, 1), 0, 0, false);
    validate_single(s, U(JO_POP, 1), 0, 0, false);
    validate_single(s, U(JO_DUP, 1), 0, 0, false);
    validate_single(s, U(JO_ADD, 1), 0, 0, false);
    validate_single(s, U(JO_SUB, 1), 0, 0, false);
    validate_single(s, U(JO_MUL, 1), 0, 0, false);
    validate_single(s, U(JO_EQ, 1), 0, 0, false);
    validate_single(s, U(JO_CMP_LT, 1), 0, 0, false);
    validate_single(s, U(JO_CMP_GT, 1), 0, 0, false);
    validate_single(s, U(JO_NOT, 1), 0, 0, false);
    validate_single(s, U(JO_RET, 1), 0, 0, false);
    validate_single(s, U(JO_AWAIT, 1), 0, 0, false);
    validate_single(s, U(JO_YIELD, 1), 0, 0, false);

    /* V3: constant index out of range. */
    validate_single(s, U(JO_LOAD_CONST, 0), 0, 0, false);
    validate_single(s, U(JO_LOAD_CONST, 1), 1, 0, false);
    validate_single(s, U(JO_LOAD_CONST, 0x00FFFFFFu), 1, 0, false);

    /* V4: local index out of range. */
    validate_single(s, U(JO_LOAD_LOCAL, 0), 0, 0, false);
    validate_single(s, U(JO_LOAD_LOCAL, 1), 0, 1, false);
    validate_single(s, U(JO_STORE_LOCAL, 0), 0, 0, false);
    validate_single(s, U(JO_STORE_LOCAL, 2), 0, 2, false);

    /* V5: jump target out of range (for all three jumps). */
    validate_single(s, U(JO_JUMP, 1), 0, 0, false);
    validate_single(s, U(JO_JUMP, 0x00FFFFFFu), 0, 0, false);
    validate_single(s, U(JO_JUMP_IF_FALSE, 1), 0, 0, false);
    validate_single(s, U(JO_JUMP_IF_TRUE, 1), 0, 0, false);

    /* First violation wins, with its own unit index and line. */
    JValue k[1];
    k[0] = j_value_bool(true);
    uint32_t code[3];
    code[0] = U(JO_NOP, 0);
    code[1] = U(JO_LOAD_CONST, 5);
    code[2] = U((JOp)0x4F, 0);
    JValue multi = make_bc(s, "multi", 0, 1, k, 1, code, 3);
    uint32_t lines[3] = {1, 77, 3};
    j_vm_function_set_line_table(s, multi, lines);
    CHECK(j_vm_validate(s, multi) == JR_ERR_BAD_ENCODING);
    CHECK(j_vm_function_is_validated(s, multi) == false);
    check_error(s, JR_ERR_BAD_ENCODING, multi, 1, 77);

    /* Non-bytecode handles: JR_ERR_BAD_TAG with zero side effects, including
     * leaving the recorded diagnostic untouched. */
    JVmErrorInfo before;
    j_vm_last_error(s, &before);
    JValue not_fns[4];
    not_fns[0] = j_value_null();
    not_fns[1] = j_value_bool(true);
    not_fns[2] = j_bigint_from_i64(s, 5);
    not_fns[3] = make_native(s, "nf", 0, native_tick);
    for (size_t i = 0; i < 4; ++i) {
        CHECK(j_vm_validate(s, not_fns[i]) == JR_ERR_BAD_TAG);
        JVmErrorInfo after;
        j_vm_last_error(s, &after);
        CHECK(after.code == before.code);
        CHECK(after.fn.tag == before.fn.tag);
        CHECK(after.fn.as.ptr == before.fn.as.ptr);
        CHECK(after.ip == before.ip);
        CHECK(after.line == before.line);
    }

    j_rt_free(s);
    printf("validation_negatives: OK\n");
}

/* ---- P-05: arithmetic ---- */

static JValue make_binop(JState* s, const char* name, JOp op) {
    uint32_t code[4];
    code[0] = U(JO_LOAD_LOCAL, 0);
    code[1] = U(JO_LOAD_LOCAL, 1);
    code[2] = U(op, 0);
    code[3] = U(JO_RET, 0);
    return make_bc(s, name, 2, 2, NULL, 0, code, 4);
}

static void test_arithmetic(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue add = make_binop(s, "add", JO_ADD);
    JValue sub = make_binop(s, "sub", JO_SUB);
    JValue mul = make_binop(s, "mul", JO_MUL);
    JValue args[2];
    JValue r;

    /* BIGINT: carry, borrow and a product wider than 128 bits. */
    args[0] = parse_big(s, "999999999");
    args[1] = j_bigint_from_i64(s, 1);
    r = run_ok(s, add, args, 2);
    check_big_text(s, r, "1000000000");

    args[0] = parse_big(s, "100000000000000000000"); /* 10^20 */
    args[1] = j_bigint_from_i64(s, 1);
    r = run_ok(s, sub, args, 2);
    check_big_text(s, r, "99999999999999999999");

    args[0] = parse_big(s, "1180591620717411303424"); /* 2^70 */
    args[1] = args[0];
    r = run_ok(s, mul, args, 2);
    check_big_text(s, r, "1393796574908163946345982392040522594123776"); /* 2^140 */

    /* Binary operand order is [lhs][rhs] (rhs on top). */
    args[0] = j_bigint_from_i64(s, 10);
    args[1] = j_bigint_from_i64(s, 3);
    check_big_text(s, run_ok(s, sub, args, 2), "7");
    check_big_text(s, run_ok(s, add, args, 2), "13");
    check_big_text(s, run_ok(s, mul, args, 2), "30");

    args[0] = j_bigint_from_i64(s, -5);
    args[1] = j_bigint_from_i64(s, 3);
    check_big_text(s, run_ok(s, add, args, 2), "-2");
    args[0] = j_bigint_from_i64(s, -5);
    args[1] = j_bigint_from_i64(s, -3);
    check_big_text(s, run_ok(s, sub, args, 2), "-2");
    args[0] = j_bigint_from_i64(s, -4);
    args[1] = j_bigint_from_i64(s, -3);
    check_big_text(s, run_ok(s, mul, args, 2), "12");

    /* FLOAT: IEEE double arithmetic; NaN/Inf propagate naturally. */
    args[0] = j_value_float(1.5);
    args[1] = j_value_float(2.25);
    r = run_ok(s, add, args, 2);
    CHECK(r.tag == JV_FLOAT && r.as.f == 3.75);
    r = run_ok(s, sub, args, 2);
    CHECK(r.tag == JV_FLOAT && r.as.f == -0.75);
    r = run_ok(s, mul, args, 2);
    CHECK(r.tag == JV_FLOAT && r.as.f == 3.375);

    args[0] = j_value_float(10.5);
    args[1] = j_value_float(3.25);
    r = run_ok(s, sub, args, 2);
    CHECK(r.tag == JV_FLOAT && r.as.f == 7.25);

    args[0] = j_value_float(1e308);
    args[1] = j_value_float(10.0);
    r = run_ok(s, mul, args, 2);
    CHECK(r.tag == JV_FLOAT && r.as.f > 1e308);
    CHECK(r.as.f != 0.0 && (r.as.f - r.as.f) != (r.as.f - r.as.f)); /* +Inf */

    {
        double nan_value = strtod("nan", NULL);
        args[0] = j_value_float(nan_value);
        args[1] = j_value_float(1.0);
        r = run_ok(s, add, args, 2);
        CHECK(r.tag == JV_FLOAT && r.as.f != r.as.f);
    }

    j_rt_free(s);
    printf("arithmetic: OK\n");
}

/* ---- P-06: locals and operand stack ---- */

static void test_locals_and_stack(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Entry args are placed in locals [0,arity); the remaining locals are
     * initialized to JV_NULL. */
    {
        uint32_t code[2];
        code[0] = U(JO_LOAD_LOCAL, 0);
        code[1] = U(JO_RET, 0);
        JValue fn = make_bc(s, "arg0", 1, 3, NULL, 0, code, 2);
        JValue args[1];
        args[0] = j_bigint_from_i64(s, 42);
        check_big_text(s, run_ok(s, fn, args, 1), "42");

        code[0] = U(JO_LOAD_LOCAL, 1);
        JValue fn1 = make_bc(s, "local1", 1, 3, NULL, 0, code, 2);
        JValue r = run_ok(s, fn1, args, 1);
        CHECK(r.tag == JV_NULL);
        code[0] = U(JO_LOAD_LOCAL, 2);
        JValue fn2 = make_bc(s, "local2", 1, 3, NULL, 0, code, 2);
        r = run_ok(s, fn2, args, 1);
        CHECK(r.tag == JV_NULL);
    }

    /* STORE_LOCAL writes the popped TOS; LOAD_LOCAL reads it back. */
    {
        uint32_t code[4];
        code[0] = U(JO_LOAD_LOCAL, 0);
        code[1] = U(JO_STORE_LOCAL, 1);
        code[2] = U(JO_LOAD_LOCAL, 1);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "roundtrip", 1, 2, NULL, 0, code, 4);
        JValue args[1];
        args[0] = make_string(s, "store-read");
        JValue r = run_ok(s, fn, args, 1);
        CHECK(r.tag == JV_STRING);
        CHECK(memcmp(j_string_data(s, r), "store-read", 10) == 0);

        /* STORE_LOCAL then a later overwrite really replaces the slot. */
        uint32_t code2[6];
        code2[0] = U(JO_LOAD_LOCAL, 0);
        code2[1] = U(JO_STORE_LOCAL, 1);
        code2[2] = U(JO_LOAD_TRUE, 0);
        code2[3] = U(JO_STORE_LOCAL, 1);
        code2[4] = U(JO_LOAD_LOCAL, 1);
        code2[5] = U(JO_RET, 0);
        JValue fn2 = make_bc(s, "overwrite", 1, 2, NULL, 0, code2, 6);
        check_bool(run_ok(s, fn2, args, 1), true);
    }

    /* NOP. */
    {
        uint32_t code[3];
        code[0] = U(JO_LOAD_TRUE, 0);
        code[1] = U(JO_NOP, 0);
        code[2] = U(JO_RET, 0);
        JValue fn = make_bc(s, "nop", 0, 0, NULL, 0, code, 3);
        check_bool(run_ok(s, fn, NULL, 0), true);
    }

    /* DUP: the top value is duplicated. Identity comparison shows both copies
     * are the same handle. */
    {
        uint32_t code[4];
        code[0] = U(JO_LOAD_LOCAL, 0);
        code[1] = U(JO_DUP, 0);
        code[2] = U(JO_EQ, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "dup", 1, 1, NULL, 0, code, 4);
        JValue args[1];
        args[0] = j_array_new(s);
        check_bool(run_ok(s, fn, args, 1), true);
    }

    /* POP discards exactly the top operand. */
    {
        uint32_t code[4];
        code[0] = U(JO_LOAD_TRUE, 0);
        code[1] = U(JO_LOAD_FALSE, 0);
        code[2] = U(JO_POP, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "pop", 0, 0, NULL, 0, code, 4);
        check_bool(run_ok(s, fn, NULL, 0), true);
    }

    /* RET with an empty operand area returns JV_NULL; RET otherwise returns
     * the popped TOS. Reaching code_len is an implicit RET null. */
    {
        uint32_t ret_only[1] = {U(JO_RET, 0)};
        JValue fn = make_bc(s, "retnull", 0, 0, NULL, 0, ret_only, 1);
        CHECK(run_ok(s, fn, NULL, 0).tag == JV_NULL);

        uint32_t nop_only[1] = {U(JO_NOP, 0)};
        JValue fn2 = make_bc(s, "implicit-nop", 0, 0, NULL, 0, nop_only, 1);
        CHECK(run_ok(s, fn2, NULL, 0).tag == JV_NULL);

        JValue fn3 = make_bc(s, "implicit-empty", 0, 0, NULL, 0, NULL, 0);
        CHECK(run_ok(s, fn3, NULL, 0).tag == JV_NULL);

        uint32_t code[2];
        code[0] = U(JO_LOAD_TRUE, 0);
        code[1] = U(JO_RET, 0);
        JValue fn4 = make_bc(s, "rettrue", 0, 0, NULL, 0, code, 2);
        check_bool(run_ok(s, fn4, NULL, 0), true);
    }

    j_rt_free(s);
    printf("locals_and_stack: OK\n");
}

/* ---- P-07: jumps and loops ---- */

static void test_branches_and_loop(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* JUMP_IF_FALSE: true falls through, false jumps. */
    {
        uint32_t code[7];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_JUMP_IF_FALSE, 5);
        code[2] = U(JO_LOAD_TRUE, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_NOP, 0);
        code[5] = U(JO_LOAD_FALSE, 0);
        code[6] = U(JO_RET, 0);
        JValue k[2];
        k[0] = j_value_bool(false);
        k[1] = j_value_bool(true);
        JValue fn = make_bc(s, "jif-false", 0, 0, k, 2, code, 7);

        /* Rebuild with k[0] == true: fall through -> true. */
        k[0] = j_value_bool(true);
        JValue fn_true = make_bc(s, "jif-false-true", 0, 0, k, 2, code, 7);
        check_bool(run_ok(s, fn_true, NULL, 0), true);
        check_bool(run_ok(s, fn, NULL, 0), false);
    }

    /* JUMP_IF_TRUE: true jumps, false falls through. */
    {
        uint32_t code[7];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_JUMP_IF_TRUE, 5);
        code[2] = U(JO_LOAD_FALSE, 0);
        code[3] = U(JO_RET, 0);
        code[4] = U(JO_NOP, 0);
        code[5] = U(JO_LOAD_TRUE, 0);
        code[6] = U(JO_RET, 0);
        JValue k[1];
        k[0] = j_value_bool(true);
        JValue fn_true = make_bc(s, "jit-true", 0, 0, k, 1, code, 7);
        check_bool(run_ok(s, fn_true, NULL, 0), true);
        k[0] = j_value_bool(false);
        JValue fn_false = make_bc(s, "jit-false", 0, 0, k, 1, code, 7);
        check_bool(run_ok(s, fn_false, NULL, 0), false);
    }

    /* Unconditional JUMP skips an instruction. */
    {
        uint32_t code[4];
        code[0] = U(JO_LOAD_TRUE, 0);
        code[1] = U(JO_JUMP, 3);
        code[2] = U(JO_LOAD_FALSE, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "jump", 0, 0, NULL, 0, code, 4);
        check_bool(run_ok(s, fn, NULL, 0), true);
    }

    /* Backward jumps form loops: sum 1..10 == 55. */
    {
        JValue k[3];
        k[0] = j_bigint_from_i64(s, 1);
        k[1] = j_bigint_from_i64(s, 10);
        k[2] = j_bigint_from_i64(s, 0);
        uint32_t code[18];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_STORE_LOCAL, 0); /* i = 1 */
        code[2] = U(JO_LOAD_CONST, 2);
        code[3] = U(JO_STORE_LOCAL, 1); /* sum = 0 */
        code[4] = U(JO_LOAD_LOCAL, 1);
        code[5] = U(JO_LOAD_LOCAL, 0);
        code[6] = U(JO_ADD, 0);
        code[7] = U(JO_STORE_LOCAL, 1); /* sum += i */
        code[8] = U(JO_LOAD_LOCAL, 0);
        code[9] = U(JO_LOAD_CONST, 0);
        code[10] = U(JO_ADD, 0);
        code[11] = U(JO_STORE_LOCAL, 0); /* i += 1 */
        code[12] = U(JO_LOAD_LOCAL, 0);
        code[13] = U(JO_LOAD_CONST, 1);
        code[14] = U(JO_CMP_GT, 0);
        code[15] = U(JO_JUMP_IF_FALSE, 4);
        code[16] = U(JO_LOAD_LOCAL, 1);
        code[17] = U(JO_RET, 0);
        JValue fn = make_bc(s, "sum10", 0, 2, k, 3, code, 18);
        JValue r = run_ok(s, fn, NULL, 0);
        check_big_text(s, r, "55");
    }

    j_rt_free(s);
    printf("branches_and_loop: OK\n");
}

/* ---- P-08: equality, ordering, NOT ---- */

static bool eval_bin_const(JState* s, JOp op, JValue a, JValue b) {
    JValue k[2];
    k[0] = a;
    k[1] = b;
    uint32_t code[4];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_LOAD_CONST, 1);
    code[2] = U(op, 0);
    code[3] = U(JO_RET, 0);
    JValue fn = make_bc(s, "binconst", 0, 0, k, 2, code, 4);
    JValue r = run_ok(s, fn, NULL, 0);
    CHECK(r.tag == JV_BOOL);
    return r.as.b;
}

static void test_compare_logic(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* EQ: null / bool / float / bigint / string scalar matrix. */
    CHECK(eval_bin_const(s, JO_EQ, j_value_null(), j_value_null()) == true);
    CHECK(eval_bin_const(s, JO_EQ, j_value_null(), j_value_bool(false)) ==
          false);
    CHECK(eval_bin_const(s, JO_EQ, j_value_bool(true), j_value_bool(true)) ==
          true);
    CHECK(eval_bin_const(s, JO_EQ, j_value_bool(true), j_value_bool(false)) ==
          false);
    CHECK(eval_bin_const(s, JO_EQ, j_value_float(1.5), j_value_float(1.5)) ==
          true);
    CHECK(eval_bin_const(s, JO_EQ, j_value_float(1.5), j_value_float(2.5)) ==
          false);
    {
        double nan_value = strtod("nan", NULL);
        CHECK(eval_bin_const(s, JO_EQ, j_value_float(nan_value),
                             j_value_float(nan_value)) == false);
        CHECK(eval_bin_const(s, JO_EQ, j_value_float(nan_value),
                             j_value_float(1.0)) == false);
    }

    /* BIGINT and STRING equality are value equality (distinct objects). */
    CHECK(eval_bin_const(s, JO_EQ, parse_big(s, "123456789012345678901234567890"),
                         parse_big(s, "123456789012345678901234567890")) == true);
    CHECK(eval_bin_const(s, JO_EQ, parse_big(s, "123456789012345678901234567890"),
                         parse_big(s, "123456789012345678901234567891")) == false);
    CHECK(eval_bin_const(s, JO_EQ, make_string(s, "abc"),
                         make_string(s, "abc")) == true);
    CHECK(eval_bin_const(s, JO_EQ, make_string(s, "abc"),
                         make_string(s, "abd")) == false);

    /* Cross-tag equality is always false, never an error. */
    CHECK(eval_bin_const(s, JO_EQ, parse_big(s, "5"), j_value_float(5.0)) ==
          false);
    CHECK(eval_bin_const(s, JO_EQ, j_value_bool(true), parse_big(s, "1")) ==
          false);
    CHECK(eval_bin_const(s, JO_EQ, j_value_null(), parse_big(s, "0")) == false);
    CHECK(eval_bin_const(s, JO_EQ, make_string(s, "5"),
                         parse_big(s, "5")) == false);

    /* Containers / functions / modules / bytecode functions: identity. */
    JValue a1 = j_array_new(s);
    JValue a2 = j_array_new(s);
    CHECK(eval_bin_const(s, JO_EQ, a1, a1) == true);
    CHECK(eval_bin_const(s, JO_EQ, a1, a2) == false);

    JValue t1 = j_tuple_new(s, &a1, 1);
    JValue t2 = j_tuple_new(s, &a1, 1);
    CHECK(eval_bin_const(s, JO_EQ, t1, t1) == true);
    CHECK(eval_bin_const(s, JO_EQ, t1, t2) == false);

    JValue nf1 = make_native(s, "same", 0, native_tick);
    JValue nf2 = make_native(s, "same", 0, native_tick);
    CHECK(eval_bin_const(s, JO_EQ, nf1, nf1) == true);
    CHECK(eval_bin_const(s, JO_EQ, nf1, nf2) == false);

    JValue cb1 = j_callable_from_function(s, nf1);
    JValue cb2 = j_callable_from_function(s, nf1);
    CHECK(eval_bin_const(s, JO_EQ, cb1, cb1) == true);
    CHECK(eval_bin_const(s, JO_EQ, cb1, cb2) == false);

    JValue mn = make_string(s, "m-eq");
    JValue m1 = j_vm_module_new(s, mn);
    JValue m2 = j_vm_module_new(s, mn);
    CHECK(eval_bin_const(s, JO_EQ, m1, m1) == true);
    CHECK(eval_bin_const(s, JO_EQ, m1, m2) == false);

    /* Bytecode function identity: distinct handles are never equal, the same
     * handle is equal to itself. */
    {
        JValue bf1 = make_bc(s, "eqfn1", 0, 0, NULL, 0, NULL, 0);
        JValue bf2 = make_bc(s, "eqfn2", 0, 0, NULL, 0, NULL, 0);
        CHECK(eval_bin_const(s, JO_EQ, bf1, bf1) == true);
        CHECK(eval_bin_const(s, JO_EQ, bf1, bf2) == false);
    }

    /* CMP_LT / CMP_GT: BIGINT, FLOAT, STRING. */
    CHECK(eval_bin_const(s, JO_CMP_LT, j_bigint_from_i64(s, -5),
                         j_bigint_from_i64(s, 3)) == true);
    CHECK(eval_bin_const(s, JO_CMP_LT, j_bigint_from_i64(s, 3),
                         j_bigint_from_i64(s, -5)) == false);
    CHECK(eval_bin_const(s, JO_CMP_LT, j_bigint_from_i64(s, 5),
                         j_bigint_from_i64(s, 5)) == false);
    CHECK(eval_bin_const(s, JO_CMP_GT, j_bigint_from_i64(s, 6),
                         j_bigint_from_i64(s, 5)) == true);
    CHECK(eval_bin_const(s, JO_CMP_GT, j_bigint_from_i64(s, 5),
                         j_bigint_from_i64(s, 5)) == false);
    CHECK(eval_bin_const(s, JO_CMP_LT, j_value_float(1.5),
                         j_value_float(2.5)) == true);
    CHECK(eval_bin_const(s, JO_CMP_GT, j_value_float(2.5),
                         j_value_float(1.5)) == true);
    CHECK(eval_bin_const(s, JO_CMP_LT, j_value_float(2.5),
                         j_value_float(2.5)) == false);
    {
        double nan_value = strtod("nan", NULL);
        CHECK(eval_bin_const(s, JO_CMP_LT, j_value_float(nan_value),
                             j_value_float(1.0)) == false);
        CHECK(eval_bin_const(s, JO_CMP_GT, j_value_float(nan_value),
                             j_value_float(1.0)) == false);
    }
    CHECK(eval_bin_const(s, JO_CMP_LT, make_string(s, "abc"),
                         make_string(s, "abd")) == true);
    CHECK(eval_bin_const(s, JO_CMP_LT, make_string(s, "abd"),
                         make_string(s, "abc")) == false);
    CHECK(eval_bin_const(s, JO_CMP_GT, make_string(s, "abd"),
                         make_string(s, "abc")) == true);
    CHECK(eval_bin_const(s, JO_CMP_GT, make_string(s, "abc"),
                         make_string(s, "abc")) == false);

    /* NOT and the composed <= (NOT of CMP_GT with swapped operands). */
    {
        uint32_t code[3];
        code[0] = U(JO_LOAD_LOCAL, 0);
        code[1] = U(JO_NOT, 0);
        code[2] = U(JO_RET, 0);
        JValue fn = make_bc(s, "not", 1, 1, NULL, 0, code, 3);
        JValue args[1];
        args[0] = j_value_bool(true);
        check_bool(run_ok(s, fn, args, 1), false);
        args[0] = j_value_bool(false);
        check_bool(run_ok(s, fn, args, 1), true);
    }
    {
        uint32_t code[5];
        code[0] = U(JO_LOAD_LOCAL, 0);
        code[1] = U(JO_LOAD_LOCAL, 1);
        code[2] = U(JO_CMP_GT, 0);
        code[3] = U(JO_NOT, 0);
        code[4] = U(JO_RET, 0);
        JValue fn = make_bc(s, "le", 2, 2, NULL, 0, code, 5);
        JValue args[2];
        args[0] = j_bigint_from_i64(s, 5);
        args[1] = j_bigint_from_i64(s, 5);
        check_bool(run_ok(s, fn, args, 2), true); /* 5 <= 5 */
        args[0] = j_bigint_from_i64(s, 6);
        check_bool(run_ok(s, fn, args, 2), false); /* 6 <= 5 */
        args[0] = j_bigint_from_i64(s, 4);
        check_bool(run_ok(s, fn, args, 2), true); /* 4 <= 5 */
    }

    j_rt_free(s);
    printf("compare_logic: OK\n");
}

/* ---- P-09: bytecode-to-bytecode calls, recursion, mutual chains ---- */

static void test_bytecode_calls(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* g(x) = x + 10 */
    JValue gk[1];
    gk[0] = j_bigint_from_i64(s, 10);
    uint32_t gcode[4];
    gcode[0] = U(JO_LOAD_LOCAL, 0);
    gcode[1] = U(JO_LOAD_CONST, 0);
    gcode[2] = U(JO_ADD, 0);
    gcode[3] = U(JO_RET, 0);
    JValue g = make_bc(s, "g", 1, 1, gk, 1, gcode, 4);

    /* f(x) = g(x) + 1 */
    JValue fk[2];
    fk[0] = g;
    fk[1] = j_bigint_from_i64(s, 1);
    uint32_t fcode[6];
    fcode[0] = U(JO_LOAD_CONST, 0);
    fcode[1] = U(JO_LOAD_LOCAL, 0);
    fcode[2] = U(JO_CALL, 1);
    fcode[3] = U(JO_LOAD_CONST, 1);
    fcode[4] = U(JO_ADD, 0);
    fcode[5] = U(JO_RET, 0);
    JValue f = make_bc(s, "f", 1, 1, fk, 2, fcode, 6);
    JValue args[1];
    args[0] = j_bigint_from_i64(s, 5);
    check_big_text(s, run_ok(s, f, args, 1), "16");

    /* h(x) = (x + 1) + g(x): a caller operand (x+1) must survive the call. */
    JValue hk[2];
    hk[0] = g;
    hk[1] = j_bigint_from_i64(s, 1);
    uint32_t hcode[8];
    hcode[0] = U(JO_LOAD_LOCAL, 0);
    hcode[1] = U(JO_LOAD_CONST, 1);
    hcode[2] = U(JO_ADD, 0);
    hcode[3] = U(JO_LOAD_CONST, 0);
    hcode[4] = U(JO_LOAD_LOCAL, 0);
    hcode[5] = U(JO_CALL, 1);
    hcode[6] = U(JO_ADD, 0);
    hcode[7] = U(JO_RET, 0);
    JValue h = make_bc(s, "h", 1, 1, hk, 2, hcode, 8);
    args[0] = j_bigint_from_i64(s, 5);
    check_big_text(s, run_ok(s, h, args, 1), "21");

    /* Linear chain leaf -> mid -> top: leaf(x) = x + 100, mid = leaf(x),
     * top = mid(x). */
    {
        JValue lk[1];
        lk[0] = j_bigint_from_i64(s, 100);
        uint32_t lcode[4];
        lcode[0] = U(JO_LOAD_LOCAL, 0);
        lcode[1] = U(JO_LOAD_CONST, 0);
        lcode[2] = U(JO_ADD, 0);
        lcode[3] = U(JO_RET, 0);
        JValue leaf = make_bc(s, "leaf", 1, 1, lk, 1, lcode, 4);

        JValue mk[1];
        mk[0] = leaf;
        uint32_t mcode[4];
        mcode[0] = U(JO_LOAD_CONST, 0);
        mcode[1] = U(JO_LOAD_LOCAL, 0);
        mcode[2] = U(JO_CALL, 1);
        mcode[3] = U(JO_RET, 0);
        JValue mid = make_bc(s, "mid", 1, 1, mk, 1, mcode, 4);

        JValue tk[1];
        tk[0] = mid;
        uint32_t tcode[4];
        tcode[0] = U(JO_LOAD_CONST, 0);
        tcode[1] = U(JO_LOAD_LOCAL, 0);
        tcode[2] = U(JO_CALL, 1);
        tcode[3] = U(JO_RET, 0);
        JValue top = make_bc(s, "top", 1, 1, tk, 1, tcode, 4);
        args[0] = j_bigint_from_i64(s, 7);
        check_big_text(s, run_ok(s, top, args, 1), "107");
    }

    /* A bytecode function called with zero arguments. */
    {
        JValue zk[1];
        zk[0] = j_bigint_from_i64(s, 42);
        uint32_t zcode[2];
        zcode[0] = U(JO_LOAD_CONST, 0);
        zcode[1] = U(JO_RET, 0);
        JValue zero = make_bc(s, "zero", 0, 0, zk, 1, zcode, 2);

        JValue ck[1];
        ck[0] = zero;
        uint32_t ccode[3];
        ccode[0] = U(JO_LOAD_CONST, 0);
        ccode[1] = U(JO_CALL, 0);
        ccode[2] = U(JO_RET, 0);
        JValue caller = make_bc(s, "call-zero", 0, 0, ck, 1, ccode, 3);
        check_big_text(s, run_ok(s, caller, NULL, 0), "42");
    }

    /* Recursive factorial via a self reference stored with set_const. */
    {
        JValue rk[2];
        rk[0] = j_bigint_from_i64(s, 1);
        rk[1] = j_value_null();
        uint32_t rcode[14];
        rcode[0] = U(JO_LOAD_LOCAL, 0);
        rcode[1] = U(JO_LOAD_CONST, 0);
        rcode[2] = U(JO_CMP_GT, 0);
        rcode[3] = U(JO_JUMP_IF_FALSE, 12);
        rcode[4] = U(JO_LOAD_CONST, 1); /* self */
        rcode[5] = U(JO_LOAD_LOCAL, 0);
        rcode[6] = U(JO_LOAD_CONST, 0);
        rcode[7] = U(JO_SUB, 0);
        rcode[8] = U(JO_CALL, 1);
        rcode[9] = U(JO_LOAD_LOCAL, 0);
        rcode[10] = U(JO_MUL, 0);
        rcode[11] = U(JO_RET, 0);
        rcode[12] = U(JO_LOAD_CONST, 0);
        rcode[13] = U(JO_RET, 0);
        JValue fact = make_bc(s, "fact", 1, 1, rk, 2, rcode, 14);
        j_vm_function_set_const(s, fact, 1, fact);

        JValue *arg = &args[0];
        *arg = j_bigint_from_i64(s, 5);
        check_big_text(s, run_ok(s, fact, args, 1), "120");
        *arg = j_bigint_from_i64(s, 1);
        check_big_text(s, run_ok(s, fact, args, 1), "1");
        *arg = j_bigint_from_i64(s, 0);
        check_big_text(s, run_ok(s, fact, args, 1), "1");
    }

    /* A callee that reaches code_len without RET returns JV_NULL to its
     * caller (implicit return in a nested frame). */
    {
        uint32_t callee_code[1];
        callee_code[0] = U(JO_LOAD_LOCAL, 0);
        JValue callee = make_bc(s, "implicit-return", 1, 1, NULL, 0,
                                callee_code, 1);
        JValue ck[1];
        ck[0] = callee;
        uint32_t caller_code[4];
        caller_code[0] = U(JO_LOAD_CONST, 0);
        caller_code[1] = U(JO_LOAD_LOCAL, 0);
        caller_code[2] = U(JO_CALL, 1);
        caller_code[3] = U(JO_RET, 0);
        JValue caller = make_bc(s, "implicit-caller", 1, 1, ck, 1,
                                caller_code, 4);
        args[0] = j_bigint_from_i64(s, 9);
        CHECK(run_ok(s, caller, args, 1).tag == JV_NULL);
    }

    /* CALL zero-fills the callee's extra locals: arity 1 with 3 locals makes
     * LOAD_LOCAL 1 and LOAD_LOCAL 2 both yield JV_NULL (EQ true). */
    {
        uint32_t callee_code[4];
        callee_code[0] = U(JO_LOAD_LOCAL, 1);
        callee_code[1] = U(JO_LOAD_LOCAL, 2);
        callee_code[2] = U(JO_EQ, 0);
        callee_code[3] = U(JO_RET, 0);
        JValue callee = make_bc(s, "extra-locals", 1, 3, NULL, 0, callee_code,
                                4);
        JValue ck[1];
        ck[0] = callee;
        uint32_t caller_code[4];
        caller_code[0] = U(JO_LOAD_CONST, 0);
        caller_code[1] = U(JO_LOAD_LOCAL, 0);
        caller_code[2] = U(JO_CALL, 1);
        caller_code[3] = U(JO_RET, 0);
        JValue caller = make_bc(s, "extra-locals-caller", 1, 1, ck, 1,
                                caller_code, 4);
        args[0] = j_value_bool(false);
        check_bool(run_ok(s, caller, args, 1), true);
    }

    j_rt_free(s);
    printf("bytecode_calls: OK\n");
}

/* ---- P-10: native JFunction calls ---- */

static void test_native_calls(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue nadd = make_native(s, "nadd", 2, native_add);
    JValue k[1];
    k[0] = nadd;
    uint32_t code[7];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_LOAD_LOCAL, 0);
    code[2] = U(JO_LOAD_LOCAL, 1);
    code[3] = U(JO_CALL, 2);
    code[4] = U(JO_LOAD_CONST, 1);
    code[5] = U(JO_ADD, 0);
    code[6] = U(JO_RET, 0);
    JValue k2[2];
    k2[0] = nadd;
    k2[1] = j_bigint_from_i64(s, 1);
    JValue fn = make_bc(s, "call-native", 2, 2, k2, 2, code, 7);
    JValue args[2];
    args[0] = j_bigint_from_i64(s, 20);
    args[1] = j_bigint_from_i64(s, 22);
    /* (20 + 22) + 1 == 43 */
    check_big_text(s, run_ok(s, fn, args, 2), "43");

    /* Native callback error codes pass through unchanged, recorded at the
     * CALL instruction with its line. */
    {
        JValue nfail = make_native(s, "nfail", 0, native_fail);
        JValue fk[1];
        fk[0] = nfail;
        uint32_t fcode[3];
        fcode[0] = U(JO_LOAD_CONST, 0);
        fcode[1] = U(JO_CALL, 0);
        fcode[2] = U(JO_RET, 0);
        JValue caller = make_bc(s, "call-fail", 0, 0, fk, 1, fcode, 3);
        uint32_t lines[3] = {5, 6, 7};
        j_vm_function_set_line_table(s, caller, lines);
        JValue out;
        CHECK(run_err(s, caller, NULL, 0, &out) == JR_ERR_RANGE);
        check_error(s, JR_ERR_RANGE, caller, 1, 6);
    }

    j_rt_free(s);
    printf("native_calls: OK\n");
}

/* ---- P-11: JCallable dynamic calls and bound receivers ---- */

static void test_callable_calls(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue nadd = make_native(s, "nadd", 2, native_add);
    JValue unbound = j_callable_from_function(s, nadd);
    CHECK(unbound.tag == JV_CALLABLE);

    JValue receiver = j_bigint_from_i64(s, 999);
    JValue bound = j_callable_bind(s, unbound, receiver);
    CHECK(bound.tag == JV_CALLABLE);
    JValue got_receiver = j_callable_receiver(s, bound);
    CHECK(j_value_equal(s, got_receiver, receiver));

    JValue args[2];
    args[0] = j_bigint_from_i64(s, 20);
    args[1] = j_bigint_from_i64(s, 22);

    /* Unbound and bound callables are both callable with 2 args. The native
     * callback asserts argc == 2, so an injected receiver would fail. */
    {
        JValue k[1];
        k[0] = unbound;
        uint32_t code[5];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_LOCAL, 0);
        code[2] = U(JO_LOAD_LOCAL, 1);
        code[3] = U(JO_CALL, 2);
        code[4] = U(JO_RET, 0);
        JValue fn = make_bc(s, "call-unbound", 2, 2, k, 1, code, 5);
        check_big_text(s, run_ok(s, fn, args, 2), "42");
    }
    {
        JValue k[1];
        k[0] = bound;
        uint32_t code[5];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_LOCAL, 0);
        code[2] = U(JO_LOAD_LOCAL, 1);
        code[3] = U(JO_CALL, 2);
        code[4] = U(JO_RET, 0);
        JValue fn = make_bc(s, "call-bound", 2, 2, k, 1, code, 5);
        check_big_text(s, run_ok(s, fn, args, 2), "42");
    }
    CHECK(j_value_equal(s, j_callable_receiver(s, bound), receiver));

    /* Callable handles compare by identity through EQ. */
    JValue cb2 = j_callable_from_function(s, nadd);
    CHECK(eval_bin_const(s, JO_EQ, unbound, unbound) == true);
    CHECK(eval_bin_const(s, JO_EQ, unbound, bound) == false);
    CHECK(eval_bin_const(s, JO_EQ, bound, bound) == true);
    CHECK(eval_bin_const(s, JO_EQ, unbound, cb2) == false);

    j_rt_free(s);
    printf("callable_calls: OK\n");
}

/* ---- P-12: observable step counting ---- */

static void test_step_counting(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue tick = make_native(s, "tick", 0, native_tick);

    /* (a) A finite program of 6 instructions: budget 6 succeeds, budget 5
     * executes the CALL at ip 1 and then stops before ip 5. */
    {
        JValue k[1];
        k[0] = tick;
        uint32_t code[6];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_NOP, 0);
        code[3] = U(JO_NOP, 0);
        code[4] = U(JO_LOAD_TRUE, 0);
        code[5] = U(JO_RET, 0);
        JValue fn = make_bc(s, "finite-tick", 0, 0, k, 1, code, 6);

        g_tick_count = 0;
        j_vm_set_limits(s, 6, 0, 0);
        JValue r = run_ok(s, fn, NULL, 0);
        check_bool(r, true);
        CHECK(g_tick_count == 1);

        g_tick_count = 0;
        j_vm_set_limits(s, 5, 0, 0);
        JValue out;
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        CHECK(g_tick_count == 1);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 5, 0);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* (b) Loop with a native tick call: each iteration is 5 instructions
     * (LOAD_CONST, CALL, LOAD_CONST, STORE_LOCAL, JUMP); the callback body
     * itself consumes no steps. */
    {
        JValue k[2];
        k[0] = tick;
        k[1] = j_bigint_from_i64(s, 1);
        uint32_t code[5];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_LOAD_CONST, 1);
        code[3] = U(JO_STORE_LOCAL, 0);
        code[4] = U(JO_JUMP, 0);
        JValue fn = make_bc(s, "tick-loop", 0, 1, k, 2, code, 5);

        /* budget 5: one full iteration, back at ip 0 -> 1 tick */
        g_tick_count = 0;
        j_vm_set_limits(s, 5, 0, 0);
        JValue out;
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        CHECK(g_tick_count == 1);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 0, 0);

        /* budget 7: a second CALL at ip 1 runs, then stops at ip 2 -> 2 */
        g_tick_count = 0;
        j_vm_set_limits(s, 7, 0, 0);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        CHECK(g_tick_count == 2);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 2, 0);

        /* budget 12: two full iterations and the CALL of a third -> 3 */
        g_tick_count = 0;
        j_vm_set_limits(s, 12, 0, 0);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        CHECK(g_tick_count == 3);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 2, 0);

        /* budget 15: three complete iterations -> stops at ip 0 with 3 ticks */
        g_tick_count = 0;
        j_vm_set_limits(s, 15, 0, 0);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        CHECK(g_tick_count == 3);
        check_error(s, JR_ERR_STEP_LIMIT, fn, 0, 0);

        /* Each run gets its own full budget: repeat budget 7 -> again 2. */
        g_tick_count = 0;
        j_vm_set_limits(s, 7, 0, 0);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
        CHECK(g_tick_count == 2);

        j_vm_set_limits(s, 0, 0, 0);
    }

    j_rt_free(s);
    printf("step_counting: OK\n");
}

/* ---- N-03: runtime type errors with diagnostics ---- */

static void test_type_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue out;

    /* ADD BIGINT x FLOAT -> BAD_TAG at ip 2, line 12. */
    {
        JValue k[2];
        k[0] = j_bigint_from_i64(s, 5);
        k[1] = j_value_float(2.5);
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_ADD, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "add-mixed", 0, 0, k, 2, code, 4);
        uint32_t lines[4] = {10, 11, 12, 13};
        j_vm_function_set_line_table(s, fn, lines);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 12);
    }

    /* ADD BOOL x BOOL. */
    {
        uint32_t code[4];
        code[0] = U(JO_LOAD_TRUE, 0);
        code[1] = U(JO_LOAD_TRUE, 0);
        code[2] = U(JO_ADD, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "add-bool", 0, 0, NULL, 0, code, 4);
        uint32_t lines[4] = {10, 11, 12, 13};
        j_vm_function_set_line_table(s, fn, lines);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 12);
    }

    /* SUB FLOAT x BIGINT and MUL BOOL x BOOL follow the same type rule. */
    {
        JValue k[2];
        k[0] = j_value_float(2.5);
        k[1] = j_bigint_from_i64(s, 5);
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_SUB, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "sub-mixed", 0, 0, k, 2, code, 4);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 0);
    }
    {
        uint32_t code[4];
        code[0] = U(JO_LOAD_TRUE, 0);
        code[1] = U(JO_LOAD_FALSE, 0);
        code[2] = U(JO_MUL, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "mul-bool", 0, 0, NULL, 0, code, 4);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 0);
    }

    /* CMP_LT on unordered types: BOOL, NULL, containers. */
    {
        uint32_t code[4];
        code[0] = U(JO_LOAD_TRUE, 0);
        code[1] = U(JO_LOAD_FALSE, 0);
        code[2] = U(JO_CMP_LT, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "cmp-bool", 0, 0, NULL, 0, code, 4);
        uint32_t lines[4] = {0, 0, 55, 0};
        j_vm_function_set_line_table(s, fn, lines);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 55);
    }
    {
        uint32_t code[4];
        code[0] = U(JO_LOAD_NULL, 0);
        code[1] = U(JO_LOAD_NULL, 0);
        code[2] = U(JO_CMP_GT, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "cmp-null", 0, 0, NULL, 0, code, 4);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 0);
    }
    {
        JValue k[2];
        k[0] = j_array_new(s);
        k[1] = k[0];
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CMP_LT, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "cmp-array", 0, 0, k, 2, code, 4);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 0);
    }
    /* CMP cross-tag (BIGINT vs FLOAT, STRING vs BIGINT). */
    {
        JValue k[2];
        k[0] = j_bigint_from_i64(s, 1);
        k[1] = j_value_float(1.0);
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CMP_LT, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "cmp-cross", 0, 0, k, 2, code, 4);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 0);
    }
    {
        JValue k[2];
        k[0] = make_string(s, "a");
        k[1] = j_bigint_from_i64(s, 1);
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_CMP_GT, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "cmp-cross2", 0, 0, k, 2, code, 4);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 0);
    }

    /* JUMP_IF_FALSE / JUMP_IF_TRUE require a strict JV_BOOL condition. */
    {
        JValue k[1];
        k[0] = j_bigint_from_i64(s, 1);
        uint32_t code[3];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_JUMP_IF_FALSE, 2);
        code[2] = U(JO_RET, 0);
        JValue fn = make_bc(s, "jif-bigint", 0, 0, k, 1, code, 3);
        uint32_t lines[3] = {0, 31, 0};
        j_vm_function_set_line_table(s, fn, lines);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 1, 31);

        uint32_t code2[3];
        code2[0] = U(JO_LOAD_NULL, 0);
        code2[1] = U(JO_JUMP_IF_TRUE, 2);
        code2[2] = U(JO_RET, 0);
        JValue fn2 = make_bc(s, "jit-null", 0, 0, NULL, 0, code2, 3);
        CHECK(run_err(s, fn2, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn2, 1, 0);
    }

    /* NOT requires a strict JV_BOOL. */
    {
        JValue k[1];
        k[0] = make_string(s, "x");
        uint32_t code[3];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_NOT, 0);
        code[2] = U(JO_RET, 0);
        JValue fn = make_bc(s, "not-string", 0, 0, k, 1, code, 3);
        uint32_t lines[3] = {0, 8, 0};
        j_vm_function_set_line_table(s, fn, lines);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 1, 8);
    }

    /* CALL on non-callable tags: FLOAT and JV_NULL. */
    {
        JValue k[1];
        k[0] = j_value_float(1.5);
        uint32_t code[3];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_RET, 0);
        JValue fn = make_bc(s, "call-float", 0, 0, k, 1, code, 3);
        uint32_t lines[3] = {0, 21, 0};
        j_vm_function_set_line_table(s, fn, lines);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 1, 21);

        uint32_t code2[3];
        code2[0] = U(JO_LOAD_NULL, 0);
        code2[1] = U(JO_CALL, 0);
        code2[2] = U(JO_RET, 0);
        JValue fn2 = make_bc(s, "call-null", 0, 0, NULL, 0, code2, 3);
        CHECK(run_err(s, fn2, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn2, 1, 0);
    }

    /* JV_INT is the immediate int representation: arithmetic accepts it and
     * returns the normal form (JV_INT(0) + JV_INT(0) == JV_INT(0)). */
    {
        JValue iv = j_value_int(0);
        JValue k[2];
        k[0] = iv;
        k[1] = iv;
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_ADD, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "add-int", 0, 0, k, 2, code, 4);
        JValue sum = run_ok(s, fn, NULL, 0);
        CHECK(sum.tag == JV_INT);
        CHECK(sum.as.i == 0);
    }

    /* Non-int operands keep the BAD_TAG error. */
    {
        JValue k[2];
        k[0] = j_value_null();
        k[1] = j_value_int(1);
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_CONST, 1);
        code[2] = U(JO_ADD, 0);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "add-bad", 0, 0, k, 2, code, 4);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        check_error(s, JR_ERR_BAD_TAG, fn, 2, 0);
    }

    /* First dispatch of an unvalidated bytecode callee runs structural
     * validation: a bad callee aborts the run with BAD_ENCODING at the CALL
     * site and stays unvalidated. */
    {
        JValue kbad[1];
        kbad[0] = j_value_bool(true);
        uint32_t bad_code[2];
        bad_code[0] = U(JO_LOAD_CONST, 3); /* const_count is 1 -> V3 */
        bad_code[1] = U(JO_RET, 0);
        JValue badcallee = make_bc(s, "bad-callee", 0, 0, kbad, 1, bad_code, 2);
        JValue ck[1];
        ck[0] = badcallee;
        uint32_t caller_code[3];
        caller_code[0] = U(JO_LOAD_CONST, 0);
        caller_code[1] = U(JO_CALL, 0);
        caller_code[2] = U(JO_RET, 0);
        JValue caller = make_bc(s, "calls-bad-callee", 0, 0, ck, 1,
                                caller_code, 3);
        uint32_t lines[3] = {0, 66, 0};
        j_vm_function_set_line_table(s, caller, lines);
        CHECK(run_err(s, caller, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
        check_error(s, JR_ERR_BAD_ENCODING, caller, 1, 66);
        CHECK(j_vm_function_is_validated(s, badcallee) == false);
        CHECK(j_vm_function_is_validated(s, caller) == true);
    }

    j_rt_free(s);
    printf("type_errors: OK\n");
}

/* ---- N-04: arity errors ---- */

static void test_arity_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue out;

    /* Bytecode callee with arity 2 called with argc 0 / argc 3. */
    JValue g = make_bc(s, "g2", 2, 2, NULL, 0, NULL, 0);
    {
        JValue k[1];
        k[0] = g;
        uint32_t code[3];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_RET, 0);
        JValue fn = make_bc(s, "call-too-few", 0, 0, k, 1, code, 3);
        uint32_t lines[3] = {0, 44, 0};
        j_vm_function_set_line_table(s, fn, lines);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
        check_error(s, JR_ERR_ARITY, fn, 1, 44);
    }
    {
        JValue k[1];
        k[0] = g;
        uint32_t code[6];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_TRUE, 0);
        code[2] = U(JO_LOAD_TRUE, 0);
        code[3] = U(JO_LOAD_TRUE, 0);
        code[4] = U(JO_CALL, 3);
        code[5] = U(JO_RET, 0);
        JValue fn = make_bc(s, "call-too-many", 0, 0, k, 1, code, 6);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
        check_error(s, JR_ERR_ARITY, fn, 4, 0);
    }

    /* Native function and callable arity errors pass through as JR_ERR_ARITY. */
    JValue nadd = make_native(s, "nadd", 2, native_add);
    {
        JValue k[1];
        k[0] = nadd;
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_TRUE, 0);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "call-native-few", 0, 0, k, 1, code, 4);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
        check_error(s, JR_ERR_ARITY, fn, 2, 0);
    }
    JValue callable = j_callable_from_function(s, nadd);
    {
        JValue k[1];
        k[0] = callable;
        uint32_t code[4];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_LOAD_TRUE, 0);
        code[2] = U(JO_CALL, 1);
        code[3] = U(JO_RET, 0);
        JValue fn = make_bc(s, "call-callable-few", 0, 0, k, 1, code, 4);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
        check_error(s, JR_ERR_ARITY, fn, 2, 0);
    }

    j_rt_free(s);
    printf("arity_errors: OK\n");
}

/* ---- N-05: stack violations, depth limit and slot limit ---- */

static void expect_stack_violation(JState* s, const uint32_t* code,
                                   size_t code_len, size_t local_count,
                                   const JValue* k, size_t nk,
                                   size_t want_ip) {
    JValue fn = make_bc(s, "stack-violation", 0, local_count, k, nk, code,
                        code_len);
    JValue out;
    CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
    check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, want_ip, 0);
}

static void test_stack_violations(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Empty operand area underflow for every popping instruction class. */
    {
        uint32_t code[2];
        code[0] = U(JO_POP, 0);
        code[1] = U(JO_RET, 0);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_DUP, 0);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_STORE_LOCAL, 0);
        expect_stack_violation(s, code, 2, 1, NULL, 0, 0);
        code[0] = U(JO_ADD, 0);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_SUB, 0);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_MUL, 0);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_EQ, 0);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_CMP_LT, 0);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_CMP_GT, 0);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_NOT, 0);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_JUMP_IF_FALSE, 1);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_JUMP_IF_TRUE, 1);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
        code[0] = U(JO_CALL, 0);
        expect_stack_violation(s, code, 2, 0, NULL, 0, 0);
    }

    /* Binary instructions with only one operand. */
    {
        uint32_t code[3];
        code[0] = U(JO_LOAD_TRUE, 0);
        code[1] = U(JO_ADD, 0);
        code[2] = U(JO_RET, 0);
        expect_stack_violation(s, code, 3, 0, NULL, 0, 1);
        code[1] = U(JO_EQ, 0);
        expect_stack_violation(s, code, 3, 0, NULL, 0, 1);
        code[1] = U(JO_CMP_GT, 0);
        expect_stack_violation(s, code, 3, 0, NULL, 0, 1);
    }

    /* CALL with a callee but too few arguments for its argc operand. */
    {
        JValue k[1];
        k[0] = make_native(s, "tick2", 0, native_tick);
        uint32_t code[3];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 1);
        code[2] = U(JO_RET, 0);
        expect_stack_violation(s, code, 3, 0, k, 1, 1);
    }

    /* Default depth limit: infinite self recursion terminates with the
     * stack-overflow error at the recursive CALL. */
    {
        JValue k[1];
        k[0] = j_value_null();
        uint32_t code[3];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_RET, 0);
        JValue fn = make_bc(s, "self-recurse", 0, 0, k, 1, code, 3);
        j_vm_function_set_const(s, fn, 0, fn);
        uint32_t lines[3] = {0, 9, 0};
        j_vm_function_set_line_table(s, fn, lines);
        JValue out;
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 1, 9);
        CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0);

        /* A smaller explicit depth limit still terminates cleanly. */
        j_vm_set_limits(s, 0, 4, 0);
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 1, 9);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* A depth limit is inclusive: a 4-frame chain succeeds with max_depth 4
     * and fails with max_depth 3. */
    {
        /* leaf returns null; chain nodes call the next function once. */
        JValue leaf = make_bc(s, "depth-leaf", 0, 0, NULL, 0, NULL, 0);
        JValue k[1];
        k[0] = leaf;
        uint32_t code[3];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_RET, 0);
        JValue f2 = make_bc(s, "depth-2", 0, 0, k, 1, code, 3);
        k[0] = f2;
        JValue f1 = make_bc(s, "depth-1", 0, 0, k, 1, code, 3);
        k[0] = f1;
        JValue f0 = make_bc(s, "depth-0", 0, 0, k, 1, code, 3);

        j_vm_set_limits(s, 0, 4, 0); /* frames: f0, f1, f2, leaf */
        CHECK(run_ok(s, f0, NULL, 0).tag == JV_NULL);
        j_vm_set_limits(s, 0, 3, 0);
        JValue out;
        CHECK(run_err(s, f0, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        j_vm_set_limits(s, 0, 0, 0);
    }

    /* Slot limit: entry frame over the limit. */
    {
        JValue fn = make_bc(s, "many-locals", 0, 10, NULL, 0, NULL, 0);
        j_vm_set_limits(s, 0, 0, 8);
        JValue out;
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 0, 0);
        j_vm_set_limits(s, 0, 0, 0);
        CHECK(run_ok(s, fn, NULL, 0).tag == JV_NULL);
    }

    /* Slot limit: deep operand sequence overflows on the 8th push. The limit
     * is a recoverable error, not OOM, and the cap never exceeds it. */
    {
        JValue k[1];
        k[0] = j_value_bool(true);
        uint32_t code[11];
        for (size_t i = 0; i < 10; ++i) code[i] = U(JO_LOAD_CONST, 0);
        code[10] = U(JO_RET, 0);
        JValue fn = make_bc(s, "deep-operands", 0, 0, k, 1, code, 11);
        j_vm_set_limits(s, 0, 0, 8);
        JValue out;
        CHECK(run_err(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        check_error(s, JR_ERR_VM_STACK_OVERFLOW, fn, 7, 0);
        j_vm_set_limits(s, 0, 0, 0);
        check_bool(run_ok(s, fn, NULL, 0), true);
        CHECK(s->vm.stack_cap >= 8);
    }

    j_rt_free(s);
    printf("stack_violations: OK\n");
}

/* ---- N-06: step limits and persistent limit overrides ---- */

static void test_step_limits(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue out;

    /* A one-instruction self loop exhausts any finite budget. */
    uint32_t loop_code[1] = {U(JO_JUMP, 0)};
    JValue loop_fn = make_bc(s, "jump-self", 0, 0, NULL, 0, loop_code, 1);
    uint32_t lines[1] = {42};
    j_vm_function_set_line_table(s, loop_fn, lines);

    j_vm_set_limits(s, 100, 0, 0);
    CHECK(s->vm.max_steps == 100);
    CHECK(run_err(s, loop_fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
    check_error(s, JR_ERR_STEP_LIMIT, loop_fn, 0, 42);
    CHECK(s->vm.steps_left == 0);

    /* Budget is reset on every entry run. */
    CHECK(run_err(s, loop_fn, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
    check_error(s, JR_ERR_STEP_LIMIT, loop_fn, 0, 42);

    /* Finite program with exactly seven instructions. */
    uint32_t fin_code[7];
    for (size_t i = 0; i < 5; ++i) fin_code[i] = U(JO_NOP, 0);
    fin_code[5] = U(JO_LOAD_TRUE, 0);
    fin_code[6] = U(JO_RET, 0);
    JValue fin = make_bc(s, "seven", 0, 0, NULL, 0, fin_code, 7);

    j_vm_set_limits(s, 7, 0, 0);
    check_bool(run_ok(s, fin, NULL, 0), true);
    check_bool(run_ok(s, fin, NULL, 0), true); /* repeat uses the same budget */

    j_vm_set_limits(s, 6, 0, 0);
    CHECK(run_err(s, fin, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
    check_error(s, JR_ERR_STEP_LIMIT, fin, 6, 0);

    /* 0 restores the default budget (10,000,000), UINT64_MAX is unlimited. */
    j_vm_set_limits(s, 0, 0, 0);
    CHECK(s->vm.max_steps == 0 && s->vm.max_depth == 0 &&
          s->vm.max_stack_slots == 0);
    check_bool(run_ok(s, fin, NULL, 0), true);

    j_vm_set_limits(s, 6, 0, 0);
    CHECK(run_err(s, fin, NULL, 0, &out) == JR_ERR_STEP_LIMIT);
    j_vm_set_limits(s, UINT64_MAX, 0, 0);
    CHECK(s->vm.max_steps == UINT64_MAX);
    check_bool(run_ok(s, fin, NULL, 0), true);

    /* Limits persist across runs until overwritten. */
    CHECK(s->vm.max_steps == UINT64_MAX);
    j_vm_set_limits(s, 0, 0, 0);
    CHECK(s->vm.max_steps == 0);

    j_rt_free(s);
    printf("step_limits: OK\n");
}

/* ---- N-07: entry preflight failures have zero side effects ---- */

static void test_preflight(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue out = sentinel_value();

    /* Build a valid function and remember the object count. */
    uint32_t pf_code[2];
    pf_code[0] = U(JO_LOAD_LOCAL, 0);
    pf_code[1] = U(JO_RET, 0);
    JValue fn = make_bc(s, "pf", 1, 1, NULL, 0, pf_code, 2);
    JValue arg = j_bigint_from_i64(s, 1);
    size_t obj_count = j_gc_object_count(s);

    /* (1) Entry handle is not a bytecode function: BAD_TAG. */
    JValue nonbyte = make_native(s, "nb", 0, native_tick);
    obj_count = j_gc_object_count(s);
    out = sentinel_value();
    CHECK(j_vm_run(s, nonbyte, NULL, 0, &out) == JR_ERR_BAD_TAG);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(j_gc_object_count(s) == obj_count);
    CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0 && !s->vm.running &&
          s->vm.stack_root == 0);
    {
        JVmErrorInfo e;
        j_vm_last_error(s, &e);
        CHECK(e.code == JR_ERR_BAD_TAG);
        CHECK(e.fn.tag == JV_FUNCTION && e.fn.as.ptr == nonbyte.as.ptr);
        CHECK(e.ip == 0 && e.line == 0);
    }

    out = sentinel_value();
    CHECK(j_vm_run(s, j_value_null(), NULL, 0, &out) == JR_ERR_BAD_TAG);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    {
        JVmErrorInfo e;
        j_vm_last_error(s, &e);
        CHECK(e.code == JR_ERR_BAD_TAG && e.fn.tag == JV_NULL);
    }

    /* (2) Entry arity mismatch: ARITY with fn = entry, ip = 0, line = 0. */
    obj_count = j_gc_object_count(s);
    out = sentinel_value();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(j_gc_object_count(s) == obj_count);
    CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0 && !s->vm.running &&
          s->vm.stack_root == 0);
    {
        JVmErrorInfo e;
        j_vm_last_error(s, &e);
        CHECK(e.code == JR_ERR_ARITY);
        CHECK(e.fn.tag == JV_BYTECODE_FN && e.fn.as.ptr == fn.as.ptr);
        CHECK(e.ip == 0 && e.line == 0);
    }

    /* (3) Structurally invalid entry: BAD_ENCODING, zero side effects. */
    {
        uint32_t bad_code[3];
        bad_code[0] = U(JO_NOP, 0);
        bad_code[1] = U(JO_LOAD_CONST, 3);
        bad_code[2] = U(JO_RET, 0);
        JValue bad = make_bc(s, "pf-bad", 0, 0, NULL, 0, bad_code, 3);
        uint32_t lines[3] = {7, 8, 9};
        j_vm_function_set_line_table(s, bad, lines);
        obj_count = j_gc_object_count(s);
        out = sentinel_value();
        CHECK(j_vm_run(s, bad, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(j_gc_object_count(s) == obj_count);
        CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0 && !s->vm.running &&
              s->vm.stack_root == 0);
        CHECK(j_vm_function_is_validated(s, bad) == false);
        JVmErrorInfo e;
        j_vm_last_error(s, &e);
        CHECK(e.code == JR_ERR_BAD_ENCODING);
        CHECK(e.fn.tag == JV_BYTECODE_FN && e.fn.as.ptr == bad.as.ptr);
        CHECK(e.ip == 1);
        CHECK(e.line == 8);
    }

    /* The valid function still runs afterwards. */
    check_big_text(s, run_ok(s, fn, &arg, 1), "1");
    (void)out;

    j_rt_free(s);
    printf("preflight: OK\n");
}

/* ---- N-08: runtime errors unwind the whole call stack ---- */

static void test_unwind(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue out;

    /* d(x): 1 + 2.5 -> BAD_TAG at ip 2, line 33 (x is accepted and ignored). */
    JValue dk[2];
    dk[0] = j_bigint_from_i64(s, 1);
    dk[1] = j_value_float(2.5);
    uint32_t dcode[4];
    dcode[0] = U(JO_LOAD_CONST, 0);
    dcode[1] = U(JO_LOAD_CONST, 1);
    dcode[2] = U(JO_ADD, 0);
    dcode[3] = U(JO_RET, 0);
    JValue d = make_bc(s, "d", 1, 1, dk, 2, dcode, 4);
    uint32_t dlines[4] = {0, 0, 33, 0};
    j_vm_function_set_line_table(s, d, dlines);

    /* Every chain node forwards its argument to the next function:
     *   c(x) = d(x);  b(x) = c(x);  a(x) = b(x).
     * The body is the same 4-unit "LOAD_CONST callee; LOAD_LOCAL 0; CALL 1;
     * RET" sequence with a different constant 0. */
    uint32_t simple[4];
    simple[0] = U(JO_LOAD_CONST, 0);
    simple[1] = U(JO_LOAD_LOCAL, 0);
    simple[2] = U(JO_CALL, 1);
    simple[3] = U(JO_RET, 0);

    JValue ck[1];
    ck[0] = d;
    JValue c = make_bc(s, "c", 1, 1, ck, 1, simple, 4);

    JValue bk[1];
    bk[0] = c;
    JValue b = make_bc(s, "b", 1, 1, bk, 1, simple, 4);

    JValue ak[1];
    ak[0] = b;
    JValue a = make_bc(s, "a", 1, 1, ak, 1, simple, 4);

    JValue args[1];
    args[0] = j_bigint_from_i64(s, 5);
    size_t obj_before = j_gc_object_count(s);
    CHECK(run_err(s, a, args, 1, &out) == JR_ERR_BAD_TAG);
    check_error(s, JR_ERR_BAD_TAG, d, 2, 33);
    CHECK(j_gc_object_count(s) == obj_before);
    CHECK(s->vm.frame_len == 0 && s->vm.stack_len == 0 && s->vm.stack_cap > 0);
    CHECK(!s->vm.running && s->vm.stack_root == 0);

    /* The runtime is still usable after the unwind. */
    JValue simple_fn = make_binop(s, "add-after", JO_ADD);
    JValue sargs[2];
    sargs[0] = j_bigint_from_i64(s, 20);
    sargs[1] = j_bigint_from_i64(s, 22);
    check_big_text(s, run_ok(s, simple_fn, sargs, 2), "42");

    j_rt_free(s);
    printf("unwind: OK\n");
}

/* ---- GC: buffer-root API ---- */

static void test_gc_buffer_root(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    JValue* buf1 = (JValue*)calloc(4, sizeof(JValue));
    JValue* buf2 = (JValue*)calloc(4, sizeof(JValue));
    CHECK(buf1 != NULL && buf2 != NULL);

    /* Large BigInt constants stay GC objects (i64-range values would be
     * JV_INT immediates and invisible to the buffer-root machinery). */
    JValue b1 = parse_big(s, "18446744073709551616");                 /* 2^64 */
    JValue b2 = parse_big(s, "340282366920938463463374607431768211456"); /* 2^128 */
    buf1[0] = b1;
    buf2[0] = b2;
    CHECK(j_gc_object_count(s) == 2);

    size_t h1 = j_root_buffer(s, &buf1, 1);
    size_t h2 = j_root_buffer(s, &buf2, 1);
    CHECK(h1 != 0 && h2 != 0 && h1 != h2);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 2);

    /* Reallocating the pointed-to buffer does not invalidate the root: the
     * registry holds the address of the pointer variable. */
    JValue* grown = (JValue*)realloc(buf1, 16 * sizeof(JValue));
    CHECK(grown != NULL);
    buf1 = grown;
    buf1[0] = b1;
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 2);

    /* Dropping one handle does not invalidate the other. */
    j_root_buffer_set(s, h1, 0);
    j_root_buffer_drop(s, h1);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 1);
    j_root_buffer_set(s, h2, 0);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    /* A second drop of the same handle is invalid (programming error) and is
     * exercised in a child process below. */
    j_root_buffer_drop(s, h2);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    /* The dropped slots are reusable and a new registration works. */
    JValue b3 = parse_big(s,
        "115792089237316195423570985008687907853269984665640564039457584007913129639936");
    buf2[0] = b3;
    size_t h3 = j_root_buffer(s, &buf2, 1);
    CHECK(h3 != 0);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 1);
    j_root_buffer_set(s, h3, 0);
    j_root_buffer_drop(s, h3);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    free(buf1);
    free(buf2);
    j_rt_free(s);
    printf("gc_buffer_root: OK\n");
}

/* ---- GC1: stress execution, recursion and native allocation ---- */

static void test_gc_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Sum 1..10 loop under stress. */
    {
        JValue k[3];
        k[0] = j_bigint_from_i64(s, 1);
        k[1] = j_bigint_from_i64(s, 10);
        k[2] = j_bigint_from_i64(s, 0);
        uint32_t code[18];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_STORE_LOCAL, 0);
        code[2] = U(JO_LOAD_CONST, 2);
        code[3] = U(JO_STORE_LOCAL, 1);
        code[4] = U(JO_LOAD_LOCAL, 1);
        code[5] = U(JO_LOAD_LOCAL, 0);
        code[6] = U(JO_ADD, 0);
        code[7] = U(JO_STORE_LOCAL, 1);
        code[8] = U(JO_LOAD_LOCAL, 0);
        code[9] = U(JO_LOAD_CONST, 0);
        code[10] = U(JO_ADD, 0);
        code[11] = U(JO_STORE_LOCAL, 0);
        code[12] = U(JO_LOAD_LOCAL, 0);
        code[13] = U(JO_LOAD_CONST, 1);
        code[14] = U(JO_CMP_GT, 0);
        code[15] = U(JO_JUMP_IF_FALSE, 4);
        code[16] = U(JO_LOAD_LOCAL, 1);
        code[17] = U(JO_RET, 0);
        JValue fn = make_bc(s, "sum-stress", 0, 2, k, 3, code, 18);
        j_root_push(s, &fn);
        j_gc_set_stress(s, true);
        JValue out;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        check_big_text(s, out, "55");
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }

    /* Recursive factorial under stress (self-reference in the constant pool). */
    {
        JValue rk[2];
        rk[0] = j_bigint_from_i64(s, 1);
        rk[1] = j_value_null();
        uint32_t rcode[14];
        rcode[0] = U(JO_LOAD_LOCAL, 0);
        rcode[1] = U(JO_LOAD_CONST, 0);
        rcode[2] = U(JO_CMP_GT, 0);
        rcode[3] = U(JO_JUMP_IF_FALSE, 12);
        rcode[4] = U(JO_LOAD_CONST, 1);
        rcode[5] = U(JO_LOAD_LOCAL, 0);
        rcode[6] = U(JO_LOAD_CONST, 0);
        rcode[7] = U(JO_SUB, 0);
        rcode[8] = U(JO_CALL, 1);
        rcode[9] = U(JO_LOAD_LOCAL, 0);
        rcode[10] = U(JO_MUL, 0);
        rcode[11] = U(JO_RET, 0);
        rcode[12] = U(JO_LOAD_CONST, 0);
        rcode[13] = U(JO_RET, 0);
        JValue fact = make_bc(s, "fact-stress", 1, 1, rk, 2, rcode, 14);
        j_vm_function_set_const(s, fact, 1, fact);
        j_root_push(s, &fact);
        j_gc_set_stress(s, true);
        JValue args[1];
        args[0] = j_bigint_from_i64(s, 6);
        JValue out;
        CHECK(j_vm_run(s, fact, args, 1, &out) == JR_OK);
        check_big_text(s, out, "720");
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }

    /* Native callback allocating under stress, with a caller operand held on
     * the VM stack across the call: (x + (7 + 8)) == 115 for x == 100. */
    {
        JValue nfn = make_native(s, "alloc-add", 2, native_alloc_add);
        JValue k[3];
        k[0] = nfn;
        k[1] = j_bigint_from_i64(s, 7);
        k[2] = j_bigint_from_i64(s, 8);
        uint32_t code[7];
        code[0] = U(JO_LOAD_LOCAL, 0);
        code[1] = U(JO_LOAD_CONST, 0);
        code[2] = U(JO_LOAD_CONST, 1);
        code[3] = U(JO_LOAD_CONST, 2);
        code[4] = U(JO_CALL, 2);
        code[5] = U(JO_ADD, 0);
        code[6] = U(JO_RET, 0);
        JValue fn = make_bc(s, "native-stress", 1, 1, k, 3, code, 7);
        j_root_push(s, &fn);
        j_gc_set_stress(s, true);
        JValue args[1];
        args[0] = j_bigint_from_i64(s, 100);
        JValue out;
        CHECK(j_vm_run(s, fn, args, 1, &out) == JR_OK);
        check_big_text(s, out, "115");
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }

    j_rt_free(s);
    printf("gc_stress: OK\n");
}

/* ---- GC2/GC3: roots coverage, cycles, repeated collection ---- */

static void test_gc_roots_and_cycles(void) {
    /* Rooted function -> constants (container/string/bigint) stay alive. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);

        /* A BigInt object constant (i64-range values would be immediates
         * and invisible to the rooted object graph). */
        JValue inner = parse_big(s, "18446744073709551616"); /* 2^64 */
        JValue arr = j_array_new(s);
        j_array_push(s, arr, inner);
        JValue str = make_string(s, "const-string");
        JValue k[3];
        k[0] = inner;
        k[1] = arr;
        k[2] = str;
        uint32_t code[3];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_RET, 0);
        code[2] = U(JO_RET, 0);
        JValue fn = make_bc(s, "rooted", 0, 0, k, 3, code, 2);
        size_t total = j_gc_object_count(s);
        CHECK(total >= 5);

        j_root_push(s, &fn);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == total);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == total);

        check_big_text(s, run_ok(s, fn, NULL, 0), "18446744073709551616");

        /* Drop the only root: function, name, constants, array and inner
         * bigint are all reclaimed together. */
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* Rooted module -> functions and their constants stay alive. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);

        JValue kstr = make_string(s, "mconst");
        JValue k[1];
        k[0] = kstr;
        uint32_t code[3];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_RET, 0);
        code[2] = U(JO_RET, 0);
        JValue fn = make_bc(s, "mfn", 0, 0, k, 1, code, 2);
        JValue mname = make_string(s, "rmod");
        JValue module = j_vm_module_new(s, mname);
        CHECK(j_vm_module_add_function(s, module, fn) == JR_OK);
        size_t total = j_gc_object_count(s);
        CHECK(total >= 5);

        j_root_push(s, &module);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == total);
        CHECK(run_ok(s, j_vm_module_function_at(s, module, 0), NULL, 0).tag ==
              JV_STRING);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* Cycle 1: fn -> constants -> fn via set_const self reference. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue k[1];
        k[0] = j_value_null();
        uint32_t code[2];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_RET, 0);
        JValue fn = make_bc(s, "self-cycle", 0, 0, k, 1, code, 2);
        j_vm_function_set_const(s, fn, 0, fn);
        CHECK(j_gc_object_count(s) == 2); /* fn + name string */
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* Cycle 2: module -> fn and fn -> constants -> module. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue k[1];
        k[0] = j_value_null();
        uint32_t code[2];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_RET, 0);
        JValue fn = make_bc(s, "mod-cycle-fn", 0, 0, k, 1, code, 2);
        JValue mname = make_string(s, "mod-cycle");
        JValue module = j_vm_module_new(s, mname);
        j_vm_function_set_const(s, fn, 0, module);
        CHECK(j_vm_module_add_function(s, module, fn) == JR_OK);
        CHECK(j_gc_object_count(s) == 4); /* fn, fn name, module, module name */
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* Cycle 3: fn -> constants -> array -> fn. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue k[1];
        k[0] = j_value_null();
        uint32_t code[2];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_RET, 0);
        JValue fn = make_bc(s, "arr-cycle", 0, 0, k, 1, code, 2);
        JValue arr = j_array_new(s);
        j_array_push(s, arr, fn);
        j_vm_function_set_const(s, fn, 0, arr);
        CHECK(j_gc_object_count(s) == 3); /* fn, name string, array */
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    printf("gc_roots_and_cycles: OK\n");
}

/* ---- GC4: churn / destructors ---- */

static void test_gc_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    for (int round = 0; round < 5000; ++round) {
        size_t mark = j_root_mark(s);

        JValue k[1];
        k[0] = j_bigint_from_i64(s, round);
        uint32_t code[2];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_RET, 0);
        JValue fn = make_bc(s, "churn", 0, 0, k, 1, code, 2);
        j_root_push(s, &fn);
        uint32_t lines[2];
        lines[0] = (uint32_t)(round + 1);
        lines[1] = (uint32_t)(round + 2);
        j_vm_function_set_line_table(s, fn, lines);

        JValue mname = make_string(s, "churn-mod");
        JValue module = j_vm_module_new(s, mname);
        CHECK(j_vm_module_add_function(s, module, fn) == JR_OK);

        JValue out;
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        /* The round constant is an i64 value: the LOAD_CONST result is the
         * JV_INT immediate equal to the (immediate) constant value. */
        CHECK(out.tag == JV_INT);
        CHECK(out.as.i == round);
        CHECK(j_value_equal(s, out, k[0]));

        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }

    /* j_rt_free with live objects (including a line table) must destroy all
     * owned buffers; build them and free without a collection. */
    {
        JValue k[1];
        k[0] = make_string(s, "live");
        uint32_t code[2];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_RET, 0);
        JValue fn = make_bc(s, "live-fn", 0, 0, k, 1, code, 2);
        uint32_t lines[2] = {9, 10};
        j_vm_function_set_line_table(s, fn, lines);
        JValue mname = make_string(s, "live-mod");
        JValue module = j_vm_module_new(s, mname);
        CHECK(j_vm_module_add_function(s, module, fn) == JR_OK);
        CHECK(j_gc_object_count(s) > 0);
    }
    j_rt_free(s);

    /* A fresh runtime still works after the churn. */
    {
        JState* s2 = j_rt_new();
        CHECK(s2 != NULL);
        JValue fn = make_binop(s2, "post-churn", JO_MUL);
        JValue args[2];
        args[0] = j_bigint_from_i64(s2, 6);
        args[1] = j_bigint_from_i64(s2, 7);
        check_big_text(s2, run_ok(s2, fn, args, 2), "42");
        j_rt_free(s2);
    }

    printf("gc_churn: OK\n");
}

/* ---- GC5: buffer root follows stack reallocation under stress ---- */

static void test_gc_realloc_under_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue k[1];
    k[0] = j_bigint_from_i64(s, 1);
    uint32_t code[400];
    size_t ci = 0;
    for (size_t i = 0; i < 200; ++i) code[ci++] = U(JO_LOAD_CONST, 0);
    for (size_t i = 0; i < 199; ++i) code[ci++] = U(JO_ADD, 0);
    code[ci++] = U(JO_RET, 0);
    CHECK(ci == 400);

    JValue fn = make_bc(s, "deep-stack", 0, 0, k, 1, code, ci);
    j_root_push(s, &fn);
    j_gc_set_stress(s, true);
    JValue out;
    JResult r = j_vm_run(s, fn, NULL, 0, &out);
    j_gc_set_stress(s, false);
    CHECK(r == JR_OK);
    check_big_text(s, out, "200");
    /* 200 pushed values plus the fn slot force at least one growth beyond the
     * initial 64-slot capacity, with stress collections after every growth. */
    CHECK(s->vm.stack_cap >= 201);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("gc_realloc_under_stress: OK\n");
}

/* ---- Value helper regressions for JV_BYTECODE_FN ---- */

static void test_vm_value_semantics(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue fn = make_bc(s, "value-fn", 0, 0, NULL, 0, NULL, 0);
    JValue other = make_bc(s, "value-fn2", 0, 0, NULL, 0, NULL, 0);
    CHECK(j_value_equal(s, fn, fn) == true);
    CHECK(j_value_equal(s, fn, other) == false);
    CHECK(j_value_equal(s, fn, j_value_null()) == false);
    uint64_t h = 0;
    CHECK(j_value_hash(s, fn, &h) == false);
    CHECK(j_value_hash(s, other, &h) == false);

    /* Existing tags are unaffected by the append-only JTag extension. */
    CHECK(j_value_equal(s, j_value_null(), j_value_null()) == true);
    CHECK(j_value_equal(s, j_value_bool(true), j_value_bool(true)) == true);
    CHECK(j_value_equal(s, j_value_float(1.5), j_value_float(1.5)) == true);
    CHECK(j_value_equal(s, parse_big(s, "5"), parse_big(s, "5")) == true);
    CHECK(j_value_equal(s, make_string(s, "x"), make_string(s, "x")) == true);
    CHECK(j_value_hash(s, j_value_null(), &h) == true);
    CHECK(j_value_hash(s, fn, &h) == false);

    j_rt_free(s);
    printf("vm_value_semantics: OK\n");
}

/* ---- Abort-class programming errors (child processes) ---- */

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue nm = make_string(s, "abort-probe");
    JValue out;
    uint32_t ret_code[1] = {U(JO_RET, 0)};

    if (strcmp(mode, "encode-op") == 0) {
        (void)j_vm_encode_op((JOp)0x100, 0);
    } else if (strcmp(mode, "encode-operand") == 0) {
        (void)j_vm_encode_op(JO_NOP, 0x01000000u);
    } else if (strcmp(mode, "local-count") == 0) {
        (void)j_vm_function_new(s, nm, 2, 1, NULL, 0, NULL, 0, &out);
    } else if (strcmp(mode, "code-len") == 0) {
        (void)j_vm_function_new(s, nm, 0, 0, NULL, 0, ret_code, 0x01000001u,
                                &out);
    } else if (strcmp(mode, "bad-name") == 0) {
        (void)j_vm_function_new(s, j_value_bool(true), 0, 0, NULL, 0, NULL, 0,
                                &out);
    } else if (strcmp(mode, "constants-null") == 0) {
        (void)j_vm_function_new(s, nm, 0, 0, NULL, 1, NULL, 0, &out);
    } else if (strcmp(mode, "set-const-oob") == 0) {
        JValue k[1];
        k[0] = j_value_null();
        JValue fn = make_bc(s, "sc", 0, 0, k, 1, ret_code, 1);
        j_vm_function_set_const(s, fn, 1, j_value_null());
    } else if (strcmp(mode, "set-const-bad-fn") == 0) {
        j_vm_function_set_const(s, j_value_null(), 0, j_value_null());
    } else if (strcmp(mode, "set-lines-twice") == 0) {
        JValue fn = make_bc(s, "lt", 0, 0, NULL, 0, ret_code, 1);
        uint32_t lines[1] = {1};
        j_vm_function_set_line_table(s, fn, lines);
        j_vm_function_set_line_table(s, fn, lines);
    } else if (strcmp(mode, "const-at-oob") == 0) {
        JValue fn = make_bc(s, "ca", 0, 0, NULL, 0, ret_code, 1);
        (void)j_vm_function_const_at(s, fn, 0);
    } else if (strcmp(mode, "module-at-oob") == 0) {
        JValue module = j_vm_module_new(s, nm);
        (void)j_vm_module_function_at(s, module, 0);
    } else if (strcmp(mode, "find-non-string") == 0) {
        JValue module = j_vm_module_new(s, nm);
        (void)j_vm_module_find_function(s, module, j_value_bool(true));
    } else if (strcmp(mode, "buffer-drop-twice") == 0) {
        JValue slot = j_value_null();
        JValue* ptr = &slot;
        size_t h = j_root_buffer(s, &ptr, 1);
        j_root_buffer_drop(s, h);
        j_root_buffer_drop(s, h);
    } else if (strcmp(mode, "set-const-running") == 0 ||
               strcmp(mode, "set-lines-running") == 0 ||
               strcmp(mode, "nested-run") == 0 ||
               strcmp(mode, "free-running") == 0) {
        JValue k[1];
        k[0] = j_value_null();
        JValue inner = make_bc(s, "inner", 0, 0, k, 1, ret_code, 1);
        g_nested_fn = inner;
        g_nested_fn_set = true;
        JNativeFn cb = native_nested_run;
        if (strcmp(mode, "set-const-running") == 0) {
            cb = native_set_const_in_run;
        } else if (strcmp(mode, "set-lines-running") == 0) {
            cb = native_set_lines_in_run;
        } else if (strcmp(mode, "free-running") == 0) {
            cb = native_free_in_run;
        }
        JValue nf = make_native(s, "cb", 0, cb);
        JValue ck[1];
        ck[0] = nf;
        uint32_t code[3];
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_CALL, 0);
        code[2] = U(JO_RET, 0);
        JValue caller = make_bc(s, "caller", 0, 0, ck, 1, code, 3);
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
        "encode-op",        "encode-operand",    "local-count",
        "code-len",         "bad-name",          "constants-null",
        "set-const-oob",    "set-const-bad-fn",  "set-lines-twice",
        "const-at-oob",     "module-at-oob",     "find-non-string",
        "set-const-running", "set-lines-running", "nested-run",
        "free-running",     "buffer-drop-twice",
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
    /* The abort-class tests spawn child copies of this executable that are
     * expected to die inside abort().  Suppress the MSVC CRT abort message
     * box / Windows Error Reporting so a child always terminates immediately
     * (no modal UI waiting for a click when ctest redirects the output). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc > 1) {
        abort_child_mode(argv[1]);
        return 0;
    }

    test_encoding_and_function_api();
    test_modules();
    test_validation_negatives();
    test_arithmetic();
    test_locals_and_stack();
    test_branches_and_loop();
    test_compare_logic();
    test_bytecode_calls();
    test_native_calls();
    test_callable_calls();
    test_step_counting();
    test_type_errors();
    test_arity_errors();
    test_stack_violations();
    test_step_limits();
    test_preflight();
    test_unwind();
    test_gc_buffer_root();
    test_gc_stress();
    test_gc_roots_and_cycles();
    test_gc_churn();
    test_gc_realloc_under_stress();
    test_vm_value_semantics();
    test_abort_cases(argv[0]);

    printf("all VM-0 tests passed\n");
    return 0;
}
