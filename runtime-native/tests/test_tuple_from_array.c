/* Call-syntax batch 3 native tests: JO_TUPLE_FROM_ARRAY (0x48).
 *
 * Contract: docs/JADEER_CALL_SYNTAX_CONTRACT.md section 9.2.  Covers:
 * enum value/append-only placement, validation (operand must be 0),
 * [array] -> tuple for empty/single/multi/nested/object-reference arrays,
 * non-array tags -> JR_ERR_BAD_TAG, GC stress safety, v2 image save/load
 * roundtrip, and rejection of operand != 0 by the image validator. */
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

_Static_assert(JO_TUPLE_FROM_ARRAY == 0x48, "call-syntax batch 3 opcode");
_Static_assert(JO_CLEAR_PENDING == 0x47 && JO_CALL_TUPLE == 0x46,
               "existing opcode values unchanged");

static JValue g_keep[4096];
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

/* Build (and run) a function whose body pushes every constant as an array
 * element, converts it with JO_TUPLE_FROM_ARRAY and returns the tuple. */
static JValue run_array_to_tuple(JState* s, const JValue* elements,
                                 size_t n) {
    uint32_t code[64];
    size_t c = 0;
    code[c++] = U(JO_NEW_ARRAY, 0);
    for (size_t i = 0; i < n; ++i) {
        CHECK(c + 4 < sizeof(code) / sizeof(code[0]));
        code[c++] = U(JO_DUP, 0);
        code[c++] = U(JO_LOAD_CONST, (uint32_t)i);
        code[c++] = U(JO_ARRAY_PUSH, 0);
    }
    code[c++] = U(JO_TUPLE_FROM_ARRAY, 0);
    code[c++] = U(JO_RET, 0);
    JValue fn = mkfn(s, "array-to-tuple", 0, 0, elements, n, code, c);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    return out;
}

static void expect_tuple(JState* s, JValue out, const JValue* want,
                         size_t n) {
    CHECK(out.tag == JV_TUPLE);
    CHECK(j_tuple_len(s, out) == n);
    for (size_t i = 0; i < n; ++i) {
        JValue got = j_tuple_get(s, out, i);
        CHECK(got.tag == want[i].tag);
        CHECK(j_value_equal(s, got, want[i]));
    }
}

static void test_validate(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        uint32_t ok[2] = {U(JO_TUPLE_FROM_ARRAY, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "ok", 0, 0, NULL, 0, ok, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
    }
    {
        uint32_t bad[2] = {U(JO_TUPLE_FROM_ARRAY, 1), U(JO_RET, 0)};
        JValue fn = mkfn(s, "bad-operand", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        /* 0x4F is the first reserved opcode (0x4B..0x4E are closures batch 6). */
        uint32_t bad[1] = {U((JOp)0x4F, 0)};
        JValue fn = mkfn(s, "reserved", 0, 0, NULL, 0, bad, 1);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    j_rt_free(s);
    printf("tuple-from-array validation: OK\n");
}

static void test_exec(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* empty array -> empty tuple */
    {
        JValue out = run_array_to_tuple(s, NULL, 0);
        expect_tuple(s, out, NULL, 0);
    }

    /* single element */
    {
        JValue e[1];
        e[0] = j_bigint_from_i64(s, 42);
        JValue out = run_array_to_tuple(s, e, 1);
        expect_tuple(s, out, e, 1);
    }

    /* multiple elements keep order; nested array reference shares identity */
    {
        JValue inner_values[2];
        inner_values[0] = j_value_bool(true);
        inner_values[1] = mkstr(s, "inner");
        JValue inner = j_tuple_new(s, inner_values, 2);
        JValue e[5];
        e[0] = j_bigint_from_i64(s, 1);
        e[1] = mkstr(s, "two");
        e[2] = inner;
        e[3] = j_value_null();
        e[4] = j_bigint_from_i64(s, -7);
        JValue out = run_array_to_tuple(s, e, 5);
        expect_tuple(s, out, e, 5);
        CHECK(j_tuple_get(s, out, 2).as.ptr == inner.as.ptr);
    }

    /* nested array element (a second array turned into a tuple) */
    {
        JValue inner_values[2];
        inner_values[0] = j_bigint_from_i64(s, 8);
        inner_values[1] = j_bigint_from_i64(s, 9);
        JValue inner = j_tuple_new(s, inner_values, 2);
        JValue e[2];
        e[0] = inner;
        e[1] = j_bigint_from_i64(s, 10);
        JValue out = run_array_to_tuple(s, e, 2);
        expect_tuple(s, out, e, 2);
        JValue nested = j_tuple_get(s, out, 0);
        expect_tuple(s, nested, inner_values, 2);
    }

    /* object reference element keeps identity */
    {
        JValue cls = keep(s, j_class_new(s, mkstr(s, "Box"), j_value_null(),
                                         NULL, 0));
        JValue obj = keep(s, j_object_new(s, cls));
        JValue e[1];
        e[0] = obj;
        JValue out = run_array_to_tuple(s, e, 1);
        expect_tuple(s, out, e, 1);
        CHECK(j_tuple_get(s, out, 0).tag == JV_OBJECT);
        CHECK(j_tuple_get(s, out, 0).as.ptr == obj.as.ptr);
    }

    /* source array is not mutated by the conversion */
    {
        uint32_t code[16];
        JValue k[2];
        k[0] = j_bigint_from_i64(s, 1); /* the source array holds one item */
        k[1] = j_bigint_from_i64(s, 4);
        size_t c = 0;
        /* NEW_ARRAY; DUP; CONST0; PUSH; DUP; TUPLE_FROM_ARRAY;
         * POP tuple; LEN; RET -> length of untouched source array. */
        code[c++] = U(JO_NEW_ARRAY, 0);
        code[c++] = U(JO_DUP, 0);
        code[c++] = U(JO_LOAD_CONST, 0);
        code[c++] = U(JO_ARRAY_PUSH, 0);
        code[c++] = U(JO_DUP, 0);
        code[c++] = U(JO_TUPLE_FROM_ARRAY, 0);
        code[c++] = U(JO_POP, 0);
        code[c++] = U(JO_LEN, 0);
        code[c++] = U(JO_RET, 0);
        JValue fn = mkfn(s, "source-kept", 0, 0, k, 1, code, c);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        /* JO_LEN returns the JV_INT immediate normal form. */
        CHECK(out.tag == JV_INT);
        CHECK(j_value_equal(s, out, k[0]));
    }

    /* non-array tag -> JR_ERR_BAD_TAG (no exception-table lookup) */
    {
        const uint32_t sources[3] = {U(JO_LOAD_NULL, 0), U(JO_LOAD_TRUE, 0),
                                     U(JO_LOAD_CONST, 0)};
        const char* names[3] = {"bad-null", "bad-bool", "bad-tuple"};
        JValue tk = j_tuple_new(s, NULL, 0);
        for (int i = 0; i < 3; ++i) {
            uint32_t code[3];
            code[0] = sources[i];
            code[1] = U(JO_TUPLE_FROM_ARRAY, 0);
            code[2] = U(JO_RET, 0);
            JValue fn = mkfn(s, names[i], 0, 0, &tk, 1, code, 3);
            JValue out = j_value_null();
            CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_TAG);
        }
    }

    j_rt_free(s);
    printf("tuple-from-array execution: OK\n");
}

static void test_gc_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue e[5];
    for (int i = 0; i < 5; ++i) {
        e[i] = mkstr(s, "stress-element");
    }
    e[3] = j_bigint_from_i64(s, 99);
    /* Build the function (and its constants) with stress off; only the VM run
     * itself allocates under stress, so every live value is VM-stack rooted. */
    uint32_t code[64];
    size_t c = 0;
    code[c++] = U(JO_NEW_ARRAY, 0);
    for (int i = 0; i < 5; ++i) {
        code[c++] = U(JO_DUP, 0);
        code[c++] = U(JO_LOAD_CONST, (uint32_t)i);
        code[c++] = U(JO_ARRAY_PUSH, 0);
    }
    code[c++] = U(JO_TUPLE_FROM_ARRAY, 0);
    code[c++] = U(JO_RET, 0);
    JValue fn = keep(s, mkfn(s, "stress-array-to-tuple", 0, 0, e, 5, code, c));
    JValue want[5];
    for (int i = 0; i < 5; ++i) want[i] = e[i];
    j_gc_set_stress(s, true);
    for (int r = 0; r < 10; ++r) {
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        expect_tuple(s, out, want, 5);
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);
    j_rt_free(s);
    printf("tuple-from-array GC stress: OK\n");
}

static uint64_t test_fnv(const unsigned char* p, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

static void fix_checksum(unsigned char* p, size_t len) {
    CHECK(len >= 40);
    uint64_t h = test_fnv(p, len - 8);
    for (int i = 0; i < 8; ++i) {
        p[len - 8 + (size_t)i] = (unsigned char)((h >> (8 * i)) & 0xFF);
    }
}

static uint32_t rd32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void test_image_roundtrip(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue name = keep(s, mkstr(s, "tfa-mod"));
    JValue mod = keep(s, j_vm_module_new(s, name));
    JValue k[2];
    k[0] = keep(s, j_bigint_from_i64(s, 11));
    k[1] = keep(s, mkstr(s, "x"));
    uint32_t code[9];
    code[0] = U(JO_NEW_ARRAY, 0);
    code[1] = U(JO_DUP, 0);
    code[2] = U(JO_LOAD_CONST, 0);
    code[3] = U(JO_ARRAY_PUSH, 0);
    code[4] = U(JO_DUP, 0);
    code[5] = U(JO_LOAD_CONST, 1);
    code[6] = U(JO_ARRAY_PUSH, 0);
    code[7] = U(JO_TUPLE_FROM_ARRAY, 0);
    code[8] = U(JO_RET, 0);
    JValue fn = mkfn(s, "make", 0, 0, k, 2, code, 9);
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    {
        size_t slot = 0;
        j_vm_module_add_global(s, mod, mkstr(s, "g"), &slot);
        CHECK(slot == 0 && j_vm_module_global_count(s, mod) == 1);
    }

    char* bytes = NULL;
    size_t len = 0;
    {
        JResult sv = j_bc_save(s, mod, &bytes, &len);
        if (sv != JR_OK) fprintf(stderr, "save rc=%d\n", (int)sv);
        CHECK(sv == JR_OK);
    }
    CHECK(bytes != NULL && len > 40);
    CHECK(memcmp(bytes, "JADEERBC", 8) == 0);
    CHECK(rd32((const unsigned char*)bytes + 8) == 1); /* saver's default */

    /* v2 save -> load roundtrip keeps validity and behaviour. */
    JValue loaded = j_value_null();
    CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
    JValue lfn = j_vm_module_function_at(s, loaded, 0);
    CHECK(lfn.tag == JV_BYTECODE_FN);
    CHECK(j_vm_validate(s, lfn) == JR_OK);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, lfn, NULL, 0, &out) == JR_OK);
    expect_tuple(s, out, k, 2);

    /* Re-save is byte-identical. */
    char* bytes2 = NULL;
    size_t len2 = 0;
    CHECK(j_bc_save(s, loaded, &bytes2, &len2) == JR_OK);
    CHECK(len2 == len && memcmp(bytes, bytes2, len) == 0);
    j_bc_free(bytes2);

    /* Operand != 0 must be rejected by the image validator. */
    {
        unsigned char* patched = (unsigned char*)malloc(len);
        CHECK(patched != NULL);
        memcpy(patched, bytes, len);
        size_t hits = 0;
        for (size_t i = 0; i + 3 < len; ++i) {
            if (patched[i] == 0x00 && patched[i + 1] == 0x00 &&
                patched[i + 2] == 0x00 && patched[i + 3] == 0x48) {
                patched[i] = 0x01;
                hits++;
            }
        }
        if (hits != 1) fprintf(stderr, "patched-operand hits=%zu len=%zu\n", hits, len);
        CHECK(hits == 1);
        fix_checksum(patched, len);
        JValue bad = j_value_null();
        CHECK(j_bc_load(s, (const char*)patched, len, &bad) ==
              JR_ERR_BAD_ENCODING);
        free(patched);
    }

    /* 0x4F stays invalid on the wire. */
    {
        unsigned char* patched = (unsigned char*)malloc(len);
        CHECK(patched != NULL);
        memcpy(patched, bytes, len);
        size_t hits = 0;
        for (size_t i = 0; i + 3 < len; ++i) {
            if (patched[i] == 0x00 && patched[i + 1] == 0x00 &&
                patched[i + 2] == 0x00 && patched[i + 3] == 0x48) {
                patched[i + 3] = 0x4F;
                hits++;
            }
        }
        if (hits != 1) fprintf(stderr, "reserved-opcode hits=%zu len=%zu\n", hits, len);
        CHECK(hits == 1);
        fix_checksum(patched, len);
        JValue bad = j_value_null();
        CHECK(j_bc_load(s, (const char*)patched, len, &bad) ==
              JR_ERR_BAD_ENCODING);
        free(patched);
    }
    j_bc_free(bytes);
    j_rt_free(s);
    printf("tuple-from-array v2 image roundtrip: OK\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_validate();
    test_exec();
    test_gc_stress();
    test_image_roundtrip();
    printf("all JO_TUPLE_FROM_ARRAY native tests passed\n");
    return 0;
}
