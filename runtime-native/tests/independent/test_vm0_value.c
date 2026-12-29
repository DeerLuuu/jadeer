/* Independent verification: VM-0 bytecode function construction, encoding,
 * constant pool, structural validation and module registry.
 *
 * Contract: docs/RUNTIME_NATIVE_VM_CORE_CONTRACT.md sections 2/3/8.2,
 * matrix rows VM-0-P-01..04, VM-0-N-01 (abort classes, spawned children),
 * VM-0-N-02 and the value-semantics parts of VM-0-P-00. Built only on the
 * public API plus the frozen internal layouts of contract 2.1/3.1. */
#include "vm0_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}

#include <stddef.h>

#if defined(_WIN32)
#include <process.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#endif

/* ---- Frozen VM-0 internal layouts (contract 2.1 / 3.1) ---- */

_Static_assert(OBJ_BYTECODE_FN == 12 && OBJ_MODULE == 13,
               "VM-0 object kinds appended at 12/13");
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
_Static_assert(sizeof(JBytecodeFunction) == 152,
                "JBytecodeFunction size on x64 (RN-D appended ex_table/"
                "ex_count; RN-I-A appended home/variadic/super_target)");
_Static_assert(offsetof(JModule, name) == 24, "JModule.name offset");
_Static_assert(offsetof(JModule, functions) == 32, "JModule.functions offset");
_Static_assert(offsetof(JModule, function_count) == 40,
               "JModule.function_count offset");
_Static_assert(offsetof(JModule, function_cap) == 48,
               "JModule.function_cap offset");
_Static_assert(sizeof(JModule) == 88,
               "JModule size on x64 (RN-I-A appended global slots)");

/* ---- VM-0-P-01: encoding roundtrip, copy semantics, accessors ---- */

static void test_encode_roundtrip(void) {
    /* Bit decomposition: op -> bits[31:24], operand -> bits[23:0]. */
    uint32_t u = j_vm_encode_op(JO_LOAD_CONST, 0xABCDEFu);
    CHECK_C(u == ((0x04u << 24) | 0xABCDEFu));
    CHECK_C((u >> 24) == 0x04u);
    CHECK_C((u & 0x00FFFFFFu) == 0xABCDEFu);

    u = j_vm_encode_op(JO_RET, 0);
    CHECK_C(u == 0x14000000u && (u >> 24) == 0x14u && (u & 0xFFFFFFu) == 0);

    /* Boundary operand still encodes losslessly. */
    u = j_vm_encode_op(JO_JUMP, 0x00FFFFFFu);
    CHECK_C((u >> 24) == 0x09u && (u & 0x00FFFFFFu) == 0x00FFFFFFu);

    /* Every frozen opcode encodes with operand 0. */
    CHECK_C(j_vm_encode_op(JO_NOP, 0) == 0x00000000u);
    CHECK_C(j_vm_encode_op(JO_LOAD_NULL, 0) == 0x01000000u);
    CHECK_C(j_vm_encode_op(JO_LOAD_TRUE, 0) == 0x02000000u);
    CHECK_C(j_vm_encode_op(JO_LOAD_FALSE, 0) == 0x03000000u);
    CHECK_C(j_vm_encode_op(JO_POP, 0) == 0x05000000u);
    CHECK_C(j_vm_encode_op(JO_DUP, 0) == 0x06000000u);
    CHECK_C(j_vm_encode_op(JO_LOAD_LOCAL, 0) == 0x07000000u);
    CHECK_C(j_vm_encode_op(JO_STORE_LOCAL, 0) == 0x08000000u);
    CHECK_C(j_vm_encode_op(JO_JUMP_IF_FALSE, 0) == 0x0A000000u);
    CHECK_C(j_vm_encode_op(JO_JUMP_IF_TRUE, 0) == 0x0B000000u);
    CHECK_C(j_vm_encode_op(JO_SUB, 0) == 0x0D000000u);
    CHECK_C(j_vm_encode_op(JO_MUL, 0) == 0x0E000000u);
    CHECK_C(j_vm_encode_op(JO_EQ, 0) == 0x0F000000u);
    CHECK_C(j_vm_encode_op(JO_CMP_LT, 0) == 0x10000000u);
    CHECK_C(j_vm_encode_op(JO_CMP_GT, 0) == 0x11000000u);
    CHECK_C(j_vm_encode_op(JO_NOT, 0) == 0x12000000u);
    CHECK_C(j_vm_encode_op(JO_CALL, 0) == 0x13000000u);
}

static void test_copy_semantics_and_accessors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Host buffers are copied at construction; mutating them afterwards must
     * not change the function (contract 2.2: all inputs are copied). */
    JValue constants[3];
    constants[0] = vm0_big_i64(s, 42);
    constants[1] = vm0_strz(s, "kept");
    constants[2] = j_value_float(2.5);
    uint32_t code[3];
    code[0] = vm0_u(JO_LOAD_CONST, 1);
    code[1] = vm0_u(JO_LOAD_LOCAL, 0);
    code[2] = vm0_u(JO_RET, 0);

    JValue fn = vm0_fn(s, "copied", 1, 3, constants, 3, code, 3);
    j_root_push(s, &fn);

    /* Trash the host buffers: the function must be unaffected. */
    memset(constants, 0xFF, sizeof constants);
    memset(code, 0xFF, sizeof code);

    CHECK_C(j_vm_function_code_len(s, fn) == 3);
    CHECK_C(j_vm_function_arity(s, fn) == 1);
    CHECK_C(j_vm_function_local_count(s, fn) == 3);
    CHECK_C(j_vm_function_const_count(s, fn) == 3);

    /* Accessor values survive (identity for handles, content for scalars). */
    JValue c0 = j_vm_function_const_at(s, fn, 0);
    CHECK_C(j_value_is_int(c0));
    CHECK_C(vm0_big_is(s, c0, "42"));
    JValue c1 = j_vm_function_const_at(s, fn, 1);
    CHECK_C(j_value_is_string(c1) && j_string_len(s, c1) == 4);
    CHECK_C(memcmp(j_string_data(s, c1), "kept", 4) == 0);
    JValue c2 = j_vm_function_const_at(s, fn, 2);
    CHECK_C(j_value_is_float(c2) && c2.as.f == 2.5);

    /* Name accessor returns the original string. */
    JValue nm = j_vm_function_name(s, fn);
    CHECK_C(j_value_is_string(nm) && j_string_len(s, nm) == 6);
    CHECK_C(memcmp(j_string_data(s, nm), "copied", 6) == 0);

    /* Not validated before any validation trigger. */
    CHECK_C(!j_vm_function_is_validated(s, fn));
    CHECK_C(j_vm_validate(s, fn) == JR_OK);
    CHECK_C(j_vm_function_is_validated(s, fn));

    /* Empty program (code_len 0, no constants) is legal. */
    JValue empty = vm0_fn(s, "empty", 0, 0, NULL, 0, NULL, 0);
    j_root_push(s, &empty);
    CHECK_C(j_vm_function_code_len(s, empty) == 0);
    CHECK_C(j_vm_function_const_count(s, empty) == 0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-02: constant pool carries every value type ---- */

static JResult cb_const_native(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    (void)s; (void)args; (void)argc;
    *out = j_value_null();
    return JR_OK;
}

static void test_const_pool_all_types(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Build one constant of each representable value family. */
    JValue native_name = vm0_strz(s, "nat");
    j_root_push(s, &native_name);
    JValue native = j_function_new(s, native_name, 0, false, cb_const_native);
    j_root_push(s, &native);
    JValue callable = j_callable_from_function(s, native);
    j_root_push(s, &callable);
    JValue inner = vm0_fn(s, "inner", 0, 0, NULL, 0, NULL, 0);
    j_root_push(s, &inner);
    JValue mod_name = vm0_strz(s, "m");
    j_root_push(s, &mod_name);
    JValue module = j_vm_module_new(s, mod_name);
    j_root_push(s, &module);

    JValue constants[9];
    constants[0] = j_value_null();
    constants[1] = j_value_bool(true);
    constants[2] = j_value_float(2.5);
    constants[3] = vm0_big(s, "123456789012345678901234567890");
    constants[4] = vm0_strz(s, "hello");
    constants[5] = native;
    constants[6] = callable;
    constants[7] = inner;
    constants[8] = module;

    /* One LOAD_CONST;RET program per slot; every handle comes back with the
     * identical pointer (contract 2.3: entries are copied by reference). */
    for (size_t k = 0; k < 9; ++k) {
        uint32_t code[2];
        code[0] = vm0_u(JO_LOAD_CONST, (uint32_t)k);
        code[1] = vm0_u(JO_RET, 0);
        JValue fn = vm0_fn(s, "pool", 0, 0, constants, 9, code, 2);
        j_root_push(s, &fn);
        JValue out;
        CHECK_C(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK_C(out.tag == constants[k].tag);
        switch (k) {
        case 0: CHECK_C(j_value_is_null(out)); break;
        case 1: CHECK_C(out.tag == JV_BOOL && out.as.b == true); break;
        case 2: CHECK_C(out.tag == JV_FLOAT && out.as.f == 2.5); break;
        case 3: CHECK_C(vm0_big_is(s, out,
                                   "123456789012345678901234567890")); break;
        default:
            /* Handles: byte-for-byte the same pointer. */
            CHECK_C(out.as.ptr == constants[k].as.ptr);
            break;
        }
        j_root_restore(s, mark);
        j_root_push(s, &native_name);
        j_root_push(s, &native);
        j_root_push(s, &callable);
        j_root_push(s, &inner);
        j_root_push(s, &mod_name);
        j_root_push(s, &module);
    }

    /* set_const replaces the whole slot; LOAD_CONST then sees the new value. */
    JValue replacement = vm0_big_i64(s, 7);
    j_root_push(s, &replacement);
    uint32_t code2[2];
    code2[0] = vm0_u(JO_LOAD_CONST, 0);
    code2[1] = vm0_u(JO_RET, 0);
    JValue fn2 = vm0_fn(s, "replace", 0, 0, constants, 1, code2, 2);
    j_root_push(s, &fn2);
    CHECK_C(j_value_is_null(j_vm_function_const_at(s, fn2, 0)));
    j_vm_function_set_const(s, fn2, 0, replacement);
    CHECK_C(j_vm_function_const_at(s, fn2, 0).as.ptr == replacement.as.ptr);
    JValue out2;
    CHECK_C(j_vm_run(s, fn2, NULL, 0, &out2) == JR_OK);
    CHECK_C(vm0_big_is(s, out2, "7"));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-03: validation of legal programs + one-shot line table ---- */

static void test_validate_positive(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* A program using every structural rule at its boundary is accepted.
     * Stack discipline: the conditional jump always sees a real bool. */
    JValue constants[2];
    constants[0] = j_value_null();
    constants[1] = vm0_big_i64(s, 3);
    uint32_t code[10];
    size_t ci = 0;
    code[ci++] = vm0_u(JO_NOP, 0);              /* 0  V2 boundary (op 0)   */
    code[ci++] = vm0_u(JO_LOAD_CONST, 1);       /* 1  V3 boundary (max k)  */
    code[ci++] = vm0_u(JO_LOAD_TRUE, 0);        /* 2                       */
    code[ci++] = vm0_u(JO_JUMP_IF_TRUE, 5);     /* 3  V5 boundary (taken)  */
    code[ci++] = vm0_u(JO_NOP, 0);              /* 4  skipped              */
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 0);       /* 5  V4 boundary (max i)  */
    code[ci++] = vm0_u(JO_STORE_LOCAL, 0);      /* 6  V4 boundary          */
    code[ci++] = vm0_u(JO_JUMP, 9);             /* 7  V5 boundary          */
    code[ci++] = vm0_u(JO_NOP, 0);              /* 8  skipped              */
    code[ci++] = vm0_u(JO_RET, 0);              /* 9  returns big 3        */

    JValue fn = vm0_fn(s, "legal", 1, 1, constants, 2, code, ci);
    j_root_push(s, &fn);
    CHECK_C(!j_vm_function_is_validated(s, fn));
    CHECK_C(j_vm_validate(s, fn) == JR_OK);
    CHECK_C(j_vm_function_is_validated(s, fn));
    /* Monotone cache: validating again succeeds and stays cached. */
    CHECK_C(j_vm_validate(s, fn) == JR_OK);
    CHECK_C(j_vm_function_is_validated(s, fn));

    /* Line table set exactly once is fine (any values allowed). */
    uint32_t lines[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    j_vm_function_set_line_table(s, fn, lines);
    JValue out;
    CHECK_C(j_vm_run(s, fn, (JValue[]){vm0_big_i64(s, 9)}, 1, &out) == JR_OK);
    CHECK_C(vm0_big_is(s, out, "3"));

    /* LOAD_CONST of the null constant then RET returns null. */
    uint32_t code3[2];
    code3[0] = vm0_u(JO_LOAD_CONST, 0);
    code3[1] = vm0_u(JO_RET, 0);
    JValue fn3 = vm0_fn(s, "nullret", 0, 0, constants, 2, code3, 2);
    j_root_push(s, &fn3);
    out = j_value_bool(true);   /* sentinel: must be overwritten */
    CHECK_C(j_vm_run(s, fn3, NULL, 0, &out) == JR_OK);
    CHECK_C(j_value_is_null(out));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-04: module registry ---- */

static void test_modules(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue mod_name = vm0_strz(s, "mod");
    j_root_push(s, &mod_name);
    JValue module = j_vm_module_new(s, mod_name);
    j_root_push(s, &module);

    /* Frozen handle representation: JV_OBJECT tag + OBJ_MODULE kind. */
    CHECK_C(module.tag == JV_OBJECT);
    CHECK_C(((JGcObject*)module.as.ptr)->kind == OBJ_MODULE);
    CHECK_C(j_vm_module_function_count(s, module) == 0);

    uint32_t ret1[1];
    ret1[0] = vm0_u(JO_RET, 0);
    JValue f1 = vm0_fn(s, "dup", 0, 0, NULL, 0, ret1, 1);
    JValue f2 = vm0_fn(s, "dup", 0, 0, NULL, 0, ret1, 1);   /* same name */
    JValue f3 = vm0_fn(s, "solo", 0, 0, NULL, 0, ret1, 1);
    j_root_push(s, &f1);
    j_root_push(s, &f2);
    j_root_push(s, &f3);

    CHECK_C(j_vm_module_add_function(s, module, f1) == JR_OK);
    CHECK_C(j_vm_module_add_function(s, module, f2) == JR_OK);
    CHECK_C(j_vm_module_add_function(s, module, f3) == JR_OK);
    CHECK_C(j_vm_module_function_count(s, module) == 3);

    /* at(i) returns the registered handles in order. */
    CHECK_C(j_vm_module_function_at(s, module, 0).as.ptr == f1.as.ptr);
    CHECK_C(j_vm_module_function_at(s, module, 1).as.ptr == f2.as.ptr);
    CHECK_C(j_vm_module_function_at(s, module, 2).as.ptr == f3.as.ptr);

    /* Duplicate names: first registration wins. */
    JValue dup_name = vm0_strz(s, "dup");
    j_root_push(s, &dup_name);
    JValue found = j_vm_module_find_function(s, module, dup_name);
    CHECK_C(found.tag == JV_BYTECODE_FN && found.as.ptr == f1.as.ptr);
    JValue solo_name = vm0_strz(s, "solo");
    j_root_push(s, &solo_name);
    CHECK_C(j_vm_module_find_function(s, module, solo_name).as.ptr ==
            f3.as.ptr);
    /* Misses are JV_NULL (in-band miss signal). */
    JValue miss_name = vm0_strz(s, "missing");
    j_root_push(s, &miss_name);
    CHECK_C(j_value_is_null(j_vm_module_find_function(s, module, miss_name)));

    /* Module values are identity-equal objects and unhashable (RN-B rules
     * unchanged for the JV_OBJECT tag). */
    JValue m2_name = vm0_strz(s, "mod2");
    j_root_push(s, &m2_name);
    JValue module2 = j_vm_module_new(s, m2_name);
    j_root_push(s, &module2);
    CHECK_C(j_value_equal(s, module, module));
    CHECK_C(!j_value_equal(s, module, module2));
    uint64_t h = 0;
    CHECK_C(!j_value_hash(s, module, &h));
    CHECK_C(!j_value_hash(s, module2, &h));

    /* add_function rejects non-bytecode handles with zero side effects. */
    JValue notfn = vm0_strz(s, "just a string");
    j_root_push(s, &notfn);
    JResult ar = j_vm_module_add_function(s, module, notfn);
    CHECK_C(ar == JR_ERR_BAD_TAG);
    CHECK_C(j_vm_module_function_count(s, module) == 3);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-00: value semantics regression (append-only JTag) ---- */

static void test_value_semantics(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fn1 = vm0_fn(s, "v", 0, 0, NULL, 0, NULL, 0);
    JValue fn2 = vm0_fn(s, "v", 0, 0, NULL, 0, NULL, 0);
    j_root_push(s, &fn1);
    j_root_push(s, &fn2);

    /* JV_BYTECODE_FN: pointer identity, unhashable. */
    CHECK_C(j_value_tag(fn1) == JV_BYTECODE_FN);
    CHECK_C(j_value_equal(s, fn1, fn1));
    CHECK_C(!j_value_equal(s, fn1, fn2));
    CHECK_C(!j_value_equal(s, fn1, j_value_null()));
    uint64_t h = 0;
    CHECK_C(!j_value_hash(s, fn1, &h));
    CHECK_C(!j_value_hash(s, fn2, &h));

    /* Existing tags keep their frozen equal/hash behavior. */
    CHECK_C(j_value_equal(s, j_value_null(), j_value_null()));
    CHECK_C(!j_value_equal(s, j_value_null(), j_value_bool(false)));
    CHECK_C(j_value_equal(s, j_value_bool(true), j_value_bool(true)));
    CHECK_C(!j_value_equal(s, j_value_bool(true), j_value_bool(false)));
    CHECK_C(j_value_equal(s, j_value_float(1.5), j_value_float(1.5)));
    CHECK_C(!j_value_equal(s, j_value_float(1.5), vm0_big_i64(s, 1)));
    CHECK_C(j_value_equal(s, vm0_big(s, "5"), vm0_big(s, "5")));
    CHECK_C(!j_value_equal(s, vm0_big(s, "5"), vm0_big(s, "6")));
    CHECK_C(j_value_equal(s, vm0_strz(s, "ab"), vm0_strz(s, "ab")));
    CHECK_C(!j_value_equal(s, vm0_strz(s, "ab"), vm0_strz(s, "abc")));
    CHECK_C(j_value_hash(s, j_value_null(), &h));
    CHECK_C(j_value_hash(s, j_value_bool(false), &h));
    CHECK_C(j_value_hash(s, j_value_float(2.0), &h));
    CHECK_C(j_value_hash(s, vm0_big(s, "9"), &h));
    CHECK_C(j_value_hash(s, vm0_strz(s, "k"), &h));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-N-02: structural validation negatives ---- */

/* Validate `code` (const_count/local_count given) and expect BAD_ENCODING at
 * the exact offending unit, with line-table diagnostics. */
static void expect_bad_encoding(JState* s, const uint32_t* code,
                                size_t code_len, size_t const_count,
                                size_t local_count, size_t bad_ip) {
    uint32_t lines[16];
    for (size_t i = 0; i < code_len && i < 16; ++i) lines[i] = 100u + (uint32_t)i;
    JValue fn = vm0_fn(s, "bad", 0, local_count, NULL, const_count, code,
                       code_len);
    j_vm_function_set_line_table(s, fn, lines);
    size_t mark = j_root_mark(s);
    j_root_push(s, &fn);
    size_t before = j_gc_object_count(s);
    CHECK_C(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    /* Zero side effects: not validated, no allocation. */
    CHECK_C(!j_vm_function_is_validated(s, fn));
    CHECK_C(j_gc_object_count(s) == before);
    JVmErrorInfo err;
    j_vm_last_error(s, &err);
    CHECK_C(err.code == JR_ERR_BAD_ENCODING);
    CHECK_C(err.fn.as.ptr == fn.as.ptr);
    CHECK_C(err.ip == bad_ip);
    CHECK_C(err.line == lines[bad_ip]);
    /* Repeated validation keeps failing identically (no caching of errors). */
    CHECK_C(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    j_root_restore(s, mark);
}

static void test_validation_negatives(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* V1: opcode 0x4F is outside the defined set (closures batch 6 extends
     * the defined range to 0x00..0x4E; 0x4F..0xFF is reserved). Built raw because
     * j_vm_encode_op only takes a JOp). */
    {
        uint32_t code[2] = {0x4F000000u, vm0_u(JO_RET, 0)};
        expect_bad_encoding(s, code, 2, 0, 0, 0);
    }
    /* V2: operand-less opcode with a nonzero operand. */
    {
        uint32_t code[2] = {vm0_u(JO_NOP, 7), vm0_u(JO_RET, 0)};
        expect_bad_encoding(s, code, 2, 0, 0, 0);
    }
    {
        uint32_t code[2] = {vm0_u(JO_LOAD_TRUE, 1), vm0_u(JO_RET, 0)};
        expect_bad_encoding(s, code, 2, 0, 0, 0);
    }
    /* V3: LOAD_CONST index beyond the constant pool. */
    {
        JValue k[1];
        k[0] = j_value_null();
        uint32_t code[2] = {vm0_u(JO_LOAD_CONST, 1), vm0_u(JO_RET, 0)};
        JValue fn = vm0_fn(s, "v3", 0, 0, k, 1, code, 2);
        size_t m2 = j_root_mark(s);
        j_root_push(s, &fn);
        CHECK_C(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK_C(err.ip == 0 && err.line == 0);
        j_root_restore(s, m2);
    }
    /* V4: LOAD_LOCAL / STORE_LOCAL index beyond local_count. */
    {
        uint32_t code[2] = {vm0_u(JO_LOAD_LOCAL, 1), vm0_u(JO_RET, 0)};
        expect_bad_encoding(s, code, 2, 0, 1, 0);
    }
    {
        uint32_t code[2] = {vm0_u(JO_LOAD_NULL, 0), vm0_u(JO_STORE_LOCAL, 5)};
        expect_bad_encoding(s, code, 2, 0, 2, 1);
    }
    /* V5: jump targets must stay inside the code. */
    {
        uint32_t code[2] = {vm0_u(JO_JUMP, 2), vm0_u(JO_RET, 0)};
        expect_bad_encoding(s, code, 2, 0, 0, 0);
    }
    {
        uint32_t code[3] = {vm0_u(JO_LOAD_TRUE, 0), vm0_u(JO_JUMP_IF_FALSE, 3),
                            vm0_u(JO_RET, 0)};
        expect_bad_encoding(s, code, 3, 0, 0, 1);
    }
    {
        uint32_t code[3] = {vm0_u(JO_LOAD_FALSE, 0), vm0_u(JO_JUMP_IF_TRUE, 9),
                            vm0_u(JO_RET, 0)};
        expect_bad_encoding(s, code, 3, 0, 0, 1);
    }
    /* First violation wins: unit 0 is reported even though unit 1 is bad too. */
    {
        uint32_t code[2] = {0x7F000000u, vm0_u(JO_LOAD_CONST, 4)};
        expect_bad_encoding(s, code, 2, 0, 0, 0);
    }

    /* validate() on a non-bytecode handle: BAD_TAG, zero side effects. */
    {
        size_t before = j_gc_object_count(s);
        JVmErrorInfo before_err;
        j_vm_last_error(s, &before_err);
        CHECK_C(j_vm_validate(s, j_value_null()) == JR_ERR_BAD_TAG);
        CHECK_C(j_vm_validate(s, vm0_strz(s, "not fn")) == JR_ERR_BAD_TAG);
        JValue nat_name = vm0_strz(s, "n");
        j_root_push(s, &nat_name);
        JValue nat = j_function_new(s, nat_name, 0, false, cb_const_native);
        j_root_push(s, &nat);
        JValue nat2 = j_function_new(s, nat_name, 0, false, cb_const_native);
        j_root_push(s, &nat2);
        CHECK_C(j_vm_validate(s, nat) == JR_ERR_BAD_TAG);
        CHECK_C(j_vm_validate(s, nat2) == JR_ERR_BAD_TAG);
        /* Allocated since `before`: "not fn" + probe name + 2 functions. */
        CHECK_C(j_gc_object_count(s) == before + 4);
        JVmErrorInfo after_err;
        j_vm_last_error(s, &after_err);
        CHECK_C(after_err.code == before_err.code &&
                after_err.ip == before_err.ip &&
                after_err.fn.as.ptr == before_err.fn.as.ptr);
    }

    /* add_function rejects invalid programs and never registers them. */
    {
        JValue mod_name = vm0_strz(s, "m");
        j_root_push(s, &mod_name);
        JValue module = j_vm_module_new(s, mod_name);
        j_root_push(s, &module);
        uint32_t bad_code[1] = {0x99000000u};
        JValue bad = vm0_fn(s, "bad", 0, 0, NULL, 0, bad_code, 1);
        j_root_push(s, &bad);
        CHECK_C(j_vm_module_add_function(s, module, bad) ==
                JR_ERR_BAD_ENCODING);
        CHECK_C(j_vm_module_function_count(s, module) == 0);
        CHECK_C(!j_vm_function_is_validated(s, bad));

        /* A valid function is registered (and implicitly validated). */
        uint32_t ret1[1] = {vm0_u(JO_RET, 0)};
        JValue good = vm0_fn(s, "good", 0, 0, NULL, 0, ret1, 1);
        j_root_push(s, &good);
        CHECK_C(j_vm_module_add_function(s, module, good) == JR_OK);
        CHECK_C(j_vm_module_function_count(s, module) == 1);
        CHECK_C(j_vm_function_is_validated(s, good));
        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-N-01: abort-class programming errors (child processes) ---- */

/* State for the in-run violation children. */
static JValue g_inner_fn;
static bool g_inner_ready = false;
static const char* g_child_action = "";

static JResult cb_violate_in_run(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)args; (void)argc; (void)out;
    CHECK(g_inner_ready);
    CHECK(s != NULL);
    if (strcmp(g_child_action, "nested-run") == 0) {
        JValue o;
        (void)j_vm_run(s, g_inner_fn, NULL, 0, &o);   /* must abort */
    } else if (strcmp(g_child_action, "free-running") == 0) {
        j_rt_free(s);                                  /* must abort */
    } else if (strcmp(g_child_action, "set-const-running") == 0) {
        j_vm_function_set_const(s, g_inner_fn, 0, j_value_null());
    } else if (strcmp(g_child_action, "set-lines-running") == 0) {
        uint32_t lines[1] = {1};
        j_vm_function_set_line_table(s, g_inner_fn, lines);
    }
    /* Reaching here means the violating call did not abort. */
    *out = j_value_null();
    return JR_OK;
}

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue nm = vm0_strz(s, "probe");
    JValue out;
    uint32_t ret_code[1] = {vm0_u(JO_RET, 0)};
    uint32_t big_code[1] = {vm0_u(JO_RET, 0)};

    if (strcmp(mode, "encode-op") == 0) {
        (void)j_vm_encode_op((JOp)0x100u, 0);
    } else if (strcmp(mode, "encode-operand") == 0) {
        (void)j_vm_encode_op(JO_NOP, 0x01000000u);
    } else if (strcmp(mode, "local-count") == 0) {
        (void)j_vm_function_new(s, nm, 2, 1, NULL, 0, NULL, 0, &out);
    } else if (strcmp(mode, "code-len") == 0) {
        (void)j_vm_function_new(s, nm, 0, 0, NULL, 0, big_code, 0x01000001u,
                                &out);
    } else if (strcmp(mode, "bad-name") == 0) {
        (void)j_vm_function_new(s, j_value_bool(true), 0, 0, NULL, 0, NULL, 0,
                                &out);
    } else if (strcmp(mode, "constants-null") == 0) {
        (void)j_vm_function_new(s, nm, 0, 0, NULL, 1, NULL, 0, &out);
    } else if (strcmp(mode, "code-null") == 0) {
        (void)j_vm_function_new(s, nm, 0, 0, NULL, 0, NULL, 1, &out);
    } else if (strcmp(mode, "set-const-oob") == 0) {
        JValue k[1];
        k[0] = j_value_null();
        JValue fn = vm0_fn(s, "sc", 0, 0, k, 1, ret_code, 1);
        j_vm_function_set_const(s, fn, 1, j_value_null());
    } else if (strcmp(mode, "set-const-bad-fn") == 0) {
        j_vm_function_set_const(s, j_value_null(), 0, j_value_null());
    } else if (strcmp(mode, "set-lines-twice") == 0) {
        JValue fn = vm0_fn(s, "lt", 0, 0, NULL, 0, ret_code, 1);
        uint32_t lines[1] = {1};
        j_vm_function_set_line_table(s, fn, lines);
        j_vm_function_set_line_table(s, fn, lines);
    } else if (strcmp(mode, "const-at-oob") == 0) {
        JValue fn = vm0_fn(s, "ca", 0, 0, NULL, 0, ret_code, 1);
        (void)j_vm_function_const_at(s, fn, 0);
    } else if (strcmp(mode, "module-at-oob") == 0) {
        JValue module = j_vm_module_new(s, nm);
        (void)j_vm_module_function_at(s, module, 0);
    } else if (strcmp(mode, "module-bad-handle") == 0) {
        (void)j_vm_module_function_count(s, nm);   /* JV_STRING, not module */
    } else if (strcmp(mode, "find-non-string") == 0) {
        JValue module = j_vm_module_new(s, nm);
        (void)j_vm_module_find_function(s, module, j_value_bool(true));
    } else if (strcmp(mode, "run-null-out") == 0) {
        JValue fn = vm0_fn(s, "rn", 0, 0, NULL, 0, ret_code, 1);
        (void)j_vm_run(s, fn, NULL, 0, NULL);
    } else if (strcmp(mode, "run-args-null") == 0) {
        JValue fn = vm0_fn(s, "ra", 1, 1, NULL, 0, ret_code, 1);
        (void)j_vm_run(s, fn, NULL, 1, &out);
    } else if (strcmp(mode, "nested-run") == 0 ||
               strcmp(mode, "free-running") == 0 ||
               strcmp(mode, "set-const-running") == 0 ||
               strcmp(mode, "set-lines-running") == 0) {
        JValue k[1];
        k[0] = j_value_null();
        g_inner_fn = vm0_fn(s, "inner", 0, 0, k, 1, ret_code, 1);
        g_inner_ready = true;
        g_child_action = mode;
        JValue cb_name = vm0_strz(s, "violator");
        JValue cb = j_function_new(s, cb_name, 0, false, cb_violate_in_run);
        JValue ck[1];
        ck[0] = cb;
        uint32_t caller_code[3];
        caller_code[0] = vm0_u(JO_LOAD_CONST, 0);
        caller_code[1] = vm0_u(JO_CALL, 0);
        caller_code[2] = vm0_u(JO_RET, 0);
        JValue caller = vm0_fn(s, "caller", 0, 0, ck, 1, caller_code, 3);
        (void)j_vm_run(s, caller, NULL, 0, &out);
    } else {
        /* Unknown mode: return normally so the parent sees a failure. */
        j_rt_free(s);
        exit(0);
    }
    /* Reaching this line means the aborting API did not abort. */
    j_rt_free(s);
    exit(0);
}

static bool vm0_self_aborts(const char* argv0, const char* mode) {
#if defined(_WIN32)
    char exe[1024];
    const char* use = argv0;
    if (_fullpath(exe, argv0, sizeof exe) != NULL) use = exe;
    intptr_t rc = _spawnl(_P_WAIT, use, use, mode, (char*)NULL);
    /* 0 = reached the end without aborting, 1 = child CHECK failure. */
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
        "encode-op",         "encode-operand",    "local-count",
        "code-len",          "bad-name",          "constants-null",
        "code-null",         "set-const-oob",     "set-const-bad-fn",
        "set-lines-twice",   "const-at-oob",      "module-at-oob",
        "module-bad-handle", "find-non-string",   "run-null-out",
        "run-args-null",     "set-const-running", "set-lines-running",
        "nested-run",        "free-running",
    };
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
        if (!vm0_self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for child mode '%s'\n", modes[i]);
            CHECK(false);
        }
        g_checks++;
    }
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    /* Children are spawned copies of this executable that must die inside
     * abort() without a modal dialog (see RN-C/t2 precedent). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc > 1) {
        abort_child_mode(argv[1]);
        return 0;
    }

    test_encode_roundtrip();
    test_copy_semantics_and_accessors();
    test_const_pool_all_types();
    test_validate_positive();
    test_modules();
    test_value_semantics();
    test_validation_negatives();
    test_abort_cases(argv[0]);

    return vm0_report("test_vm0_value");
}
