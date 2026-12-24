/* t4 Range runtime tests (append-only): OBJ_RANGE / JV_RANGE, the seven
 * range.* host builtins (range.new/start/stop/step/size/is_empty/has), exact
 * arbitrary-precision length, structural equality, unhashability, rendering,
 * index semantics (arbitrary-precision positive index) and GC tracing.
 *
 * These tests use only the public C API plus the internal Range helpers
 * (runtime_internal.h).  End-to-end language behaviour (Range(...) lowering,
 * step==0 ValueError, for Range/String) is covered by the fixtures in
 * compiler/fixtures/range_t4_* and the t4 verification script. */

#include "runtime_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_fail = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_fail++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

static JValue bind_name(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

static JResult call_b(JState* s, const char* name, const JValue* args,
                      size_t argc, JValue* out) {
    JValue h = bind_name(s, name);
    return j_function_call(s, h, args, argc, out);
}

static JValue big_text(JState* s, const char* text) {
    JValue v;
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    CHECK(j_value_is_int(v));
    return v;
}

static bool int_eq(JState* s, JValue a, JValue b) {
    return j_value_is_int(a) && j_value_is_int(b) &&
           j_bigint_cmp(s, a, b) == 0;
}

static void expect_range(JState* s, JValue r, const char* start_text,
                         const char* stop_text, const char* step_text) {
    JValue a;
    JValue b;
    JValue c;
    CHECK(r.tag == JV_RANGE && r.as.ptr != NULL);
    CHECK(call_b(s, "range.start", &r, 1, &a) == JR_OK);
    CHECK(call_b(s, "range.stop", &r, 1, &b) == JR_OK);
    CHECK(call_b(s, "range.step", &r, 1, &c) == JR_OK);
    CHECK(int_eq(s, a, big_text(s, start_text)));
    CHECK(int_eq(s, b, big_text(s, stop_text)));
    CHECK(int_eq(s, c, big_text(s, step_text)));
}

static void test_new_fields_len(void) {
    JState* s = j_rt_new();
    JValue zero = j_value_int(0);
    JValue five = j_value_int(5);
    JValue one = j_value_int(1);
    JValue args[3];
    JValue r;
    JValue out;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    args[0] = zero;
    args[1] = five;
    args[2] = one;
    CHECK(call_b(s, "range.new", args, 3, &r) == JR_OK);
    expect_range(s, r, "0", "5", "1");
    CHECK(call_b(s, "range.size", &r, 1, &out) == JR_OK);
    CHECK(int_eq(s, out, five));
    CHECK(call_b(s, "range.is_empty", &r, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    /* has: members and boundaries */
    {
        int64_t probes[5] = {0, 4, 5, -1, 3};
        bool want[5] = {true, true, false, false, true};
        int i;
        for (i = 0; i < 5; ++i) {
            JValue a[2];
            a[0] = r;
            a[1] = j_value_int(probes[i]);
            CHECK(call_b(s, "range.has", a, 2, &out) == JR_OK);
            CHECK(out.tag == JV_BOOL && out.as.b == want[i]);
        }
    }
    /* j_range_len returns a normal-form JV_INT for small lengths */
    out = j_range_len(s, r);
    CHECK(out.tag == JV_INT && out.as.i == 5);

    /* negative step: Range(10, 0, -2) = 10,8,6,4,2 */
    args[0] = j_value_int(10);
    args[1] = zero;
    args[2] = j_value_int(-2);
    CHECK(call_b(s, "range.new", args, 3, &r) == JR_OK);
    expect_range(s, r, "10", "0", "-2");
    CHECK(call_b(s, "range.size", &r, 1, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 5);
    {
        int64_t probes[6] = {10, 8, 2, 0, 9, 12};
        bool want[6] = {true, true, true, false, false, false};
        int i;
        for (i = 0; i < 6; ++i) {
            JValue a[2];
            a[0] = r;
            a[1] = j_value_int(probes[i]);
            CHECK(call_b(s, "range.has", a, 2, &out) == JR_OK);
            CHECK(out.tag == JV_BOOL && out.as.b == want[i]);
        }
    }

    /* empty ranges: len 0, is_empty true, no members */
    {
        JValue cases[3][3];
        int i;
        cases[0][0] = j_value_int(5);
        cases[0][1] = j_value_int(5);
        cases[0][2] = one;
        cases[1][0] = j_value_int(5);
        cases[1][1] = zero;
        cases[1][2] = one;
        cases[2][0] = zero;
        cases[2][1] = j_value_int(5);
        cases[2][2] = j_value_int(-1);
        for (i = 0; i < 3; ++i) {
            JValue e;
            JValue a[2];
            CHECK(call_b(s, "range.new", cases[i], 3, &e) == JR_OK);
            CHECK(call_b(s, "range.size", &e, 1, &out) == JR_OK);
            CHECK(out.tag == JV_INT && out.as.i == 0);
            CHECK(call_b(s, "range.is_empty", &e, 1, &out) == JR_OK);
            CHECK(out.tag == JV_BOOL && out.as.b == true);
            a[0] = e;
            a[1] = j_value_int(0);
            CHECK(call_b(s, "range.has", a, 2, &out) == JR_OK);
            CHECK(out.tag == JV_BOOL && out.as.b == false);
            CHECK(j_range_index(s, e, zero, &out) == JR_ERR_RANGE);
        }
    }

    /* non-int / non-range dynamic arguments -> JR_ERR_BAD_TAG (internal) */
    {
        JValue bad;
        JValue a[3];
        a[0] = zero;
        a[1] = j_value_float(1.0);
        a[2] = one;
        CHECK(call_b(s, "range.new", a, 3, &bad) == JR_ERR_BAD_TAG);
        a[0] = r;
        a[1] = j_value_int(1);
        CHECK(call_b(s, "range.new", a, 3, &bad) == JR_ERR_BAD_TAG);
        a[0] = j_value_int(1);
        CHECK(call_b(s, "range.start", a, 1, &bad) == JR_ERR_BAD_TAG);
        a[0] = j_value_int(1);
        CHECK(call_b(s, "range.size", a, 1, &bad) == JR_ERR_BAD_TAG);
    }

    /* zero step through the raw host row -> HostBadArg (the language-level
     * Range(...) lowering raises the catchable ValueError before this row) */
    {
        JValue a[3];
        JValue thr;
        a[0] = zero;
        a[1] = five;
        a[2] = zero;
        CHECK(call_b(s, "range.new", a, 3, &thr) == JR_ERR_THROWN);
        CHECK(j_value_is_throwable(thr));
    }

    j_rt_free(s);
    printf("t4 range.new/fields/len/has: OK\n");
}

static void test_index(void) {
    JState* s = j_rt_new();
    JValue zero = j_value_int(0);
    JValue args[3];
    JValue r;
    JValue out;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    /* 0..9 step 2 => indices 0..4 -> 0,2,4,6,8 */
    args[0] = zero;
    args[1] = j_value_int(10);
    args[2] = j_value_int(2);
    CHECK(call_b(s, "range.new", args, 3, &r) == JR_OK);
    CHECK(j_range_index(s, r, zero, &out) == JR_OK && out.tag == JV_INT &&
          out.as.i == 0);
    CHECK(j_range_index(s, r, j_value_int(4), &out) == JR_OK &&
          out.tag == JV_INT && out.as.i == 8);
    CHECK(j_range_index(s, r, j_value_int(5), &out) == JR_ERR_RANGE);
    CHECK(j_range_index(s, r, j_value_int(-1), &out) == JR_ERR_BAD_VALUE);
    CHECK(j_range_index(s, r, j_value_float(1.0), &out) == JR_ERR_BAD_TAG);
    /* error code order: non-int first, then negative, then out-of-range */
    CHECK(j_range_index(s, r, j_value_float(-1.0), &out) == JR_ERR_BAD_TAG);

    /* Range(10, 0, -2)[0] = 10, [4] = 2 */
    args[0] = j_value_int(10);
    args[1] = zero;
    args[2] = j_value_int(-2);
    CHECK(call_b(s, "range.new", args, 3, &r) == JR_OK);
    CHECK(j_range_index(s, r, zero, &out) == JR_OK && out.tag == JV_INT &&
          out.as.i == 10);
    CHECK(j_range_index(s, r, j_value_int(4), &out) == JR_OK &&
          out.tag == JV_INT && out.as.i == 2);
    CHECK(j_range_index(s, r, j_value_int(5), &out) == JR_ERR_RANGE);

    /* big range: Range(0, 10^30) len = 10^30; [10^20] = 10^20 (RNG-P-03) */
    {
        JValue big = big_text(s, "1000000000000000000000000000000");
        JValue idx = big_text(s, "100000000000000000000");
        JValue one = j_value_int(1);
        JValue len;
        JValue a[2];
        args[0] = zero;
        args[1] = big;
        args[2] = one;
        CHECK(call_b(s, "range.new", args, 3, &r) == JR_OK);
        len = j_range_len(s, r);
        CHECK(len.tag == JV_BIGINT);
        CHECK(int_eq(s, len, big));
        CHECK(j_range_index(s, r, idx, &out) == JR_OK);
        CHECK(out.tag == JV_BIGINT && int_eq(s, out, idx));
        CHECK(j_range_index(s, r, big, &out) == JR_ERR_RANGE);
        a[0] = r;
        a[1] = idx;
        CHECK(call_b(s, "range.has", a, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b);
        a[1] = j_value_int(-1);
        CHECK(call_b(s, "range.has", a, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == false);
        /* non-int value -> BAD_TAG through the host row */
        a[1] = j_value_float(1.0);
        CHECK(call_b(s, "range.has", a, 2, &out) == JR_ERR_BAD_TAG);
    }

    /* -10^20 .. 10^20 step 7: len = 28571428571428571429 */
    {
        JValue lo = big_text(s, "-100000000000000000000");
        JValue hi = big_text(s, "100000000000000000000");
        JValue len;
        args[0] = lo;
        args[1] = hi;
        args[2] = j_value_int(7);
        CHECK(call_b(s, "range.new", args, 3, &r) == JR_OK);
        len = j_range_len(s, r);
        CHECK(int_eq(s, len, big_text(s, "28571428571428571429")));
        CHECK(j_range_index(s, r, j_value_int(0), &out) == JR_OK);
        CHECK(int_eq(s, out, lo));
        CHECK(j_range_index(s, r, j_value_int(28571428571428), &out) == JR_OK);
    }

    /* crossing i64: Range(INT64_MAX-1, INT64_MAX+2) -> 9223372036854775806,
     * 9223372036854775807, 9223372036854775808 (NF ints, no wrap) */
    {
        JValue start = j_bigint_from_i64(s, INT64_MAX - 1);
        JValue stop = j_bigint_add(s, j_bigint_from_i64(s, INT64_MAX),
                                   j_value_int(2));
        JValue v2;
        args[0] = start;
        args[1] = stop;
        args[2] = j_value_int(1);
        CHECK(call_b(s, "range.new", args, 3, &r) == JR_OK);
        CHECK(j_range_len(s, r).tag == JV_INT);
        CHECK(j_range_len(s, r).as.i == 3);
        CHECK(j_range_index(s, r, zero, &out) == JR_OK && out.tag == JV_INT &&
              out.as.i == INT64_MAX - 1);
        CHECK(j_range_index(s, r, j_value_int(1), &out) == JR_OK &&
              out.tag == JV_INT && out.as.i == INT64_MAX);
        CHECK(j_range_index(s, r, j_value_int(2), &v2) == JR_OK);
        CHECK(v2.tag == JV_BIGINT);
        CHECK(int_eq(s, v2, big_text(s, "9223372036854775808")));
        CHECK(j_range_index(s, r, j_value_int(3), &out) == JR_ERR_RANGE);
    }

    j_rt_free(s);
    printf("t4 range index (small/big/cross-i64/errors): OK\n");
}

static void test_equality_hash_render(void) {
    JState* s = j_rt_new();
    JValue a[3];
    JValue b[3];
    JValue r1;
    JValue r2;
    JValue r3;
    JValue out;
    uint64_t h = 0;
    bool eq = false;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    a[0] = j_value_int(0);
    a[1] = j_value_int(5);
    a[2] = j_value_int(1);
    CHECK(call_b(s, "range.new", a, 3, &r1) == JR_OK);
    b[0] = j_value_int(0);
    b[1] = j_value_int(5);
    b[2] = j_value_int(1);
    CHECK(call_b(s, "range.new", b, 3, &r2) == JR_OK);
    CHECK(r1.as.ptr != r2.as.ptr);
    CHECK(j_value_equal(s, r1, r2));
    CHECK(j_lang_value_eq(s, r1, r2, 0, &eq) == JR_OK && eq);
    /* structural: same length, different stop -> not equal */
    b[1] = j_value_int(6);
    b[2] = j_value_int(2);
    CHECK(call_b(s, "range.new", b, 3, &r3) == JR_OK);
    CHECK(!j_value_equal(s, r1, r3));
    CHECK(j_lang_value_eq(s, r1, r3, 0, &eq) == JR_OK && !eq);
    /* explicit step == default 1 is the same structure */
    b[0] = j_value_int(0);
    b[1] = j_value_int(5);
    b[2] = j_value_int(1);
    CHECK(call_b(s, "range.new", b, 3, &r3) == JR_OK);
    CHECK(j_value_equal(s, r1, r3));
    /* Range == non-Range is false (no crash) */
    CHECK(!j_value_equal(s, r1, j_value_int(5)));
    CHECK(j_lang_value_eq(s, r1, j_value_int(5), 0, &eq) == JR_OK && !eq);
    CHECK(!j_value_equal(s, j_value_int(5), r1));
    /* unhashable */
    CHECK(!j_value_hash(s, r1, &h));
    /* nested in an Array: deep equality via j_lang_value_eq */
    {
        JValue arr1 = j_array_new(s);
        JValue arr2 = j_array_new(s);
        j_array_push(s, arr1, r1);
        j_array_push(s, arr2, r2);
        CHECK(j_lang_value_eq(s, arr1, arr2, 0, &eq) == JR_OK && eq);
    }
    /* rendering via print.render */
    CHECK(call_b(s, "print.render", &r1, 1, &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    CHECK(j_string_len(s, out) == 11 &&
          memcmp(j_string_data(s, out), "range(0, 5)", 11) == 0);
    a[0] = j_value_int(10);
    a[1] = j_value_int(0);
    a[2] = j_value_int(-2);
    CHECK(call_b(s, "range.new", a, 3, &r1) == JR_OK);
    CHECK(call_b(s, "print.render", &r1, 1, &out) == JR_OK);
    CHECK(j_string_len(s, out) == strlen("range(10, 0, -2)") &&
          memcmp(j_string_data(s, out), "range(10, 0, -2)",
                 strlen("range(10, 0, -2)")) == 0);
    /* nested inside an Array renders recursively */
    {
        JValue arr = j_array_new(s);
        j_array_push(s, arr, r1);
        CHECK(call_b(s, "print.render", &arr, 1, &out) == JR_OK);
        CHECK(j_string_len(s, out) == strlen("[range(10, 0, -2)]") &&
              memcmp(j_string_data(s, out), "[range(10, 0, -2)]",
                     strlen("[range(10, 0, -2)]")) == 0);
    }
    /* big components render in decimal */
    {
        JValue a2[3];
        a2[0] = j_value_int(0);
        a2[1] = big_text(s, "1000000000000000000000000000000");
        a2[2] = j_value_int(1);
        CHECK(call_b(s, "range.new", a2, 3, &r1) == JR_OK);
        CHECK(call_b(s, "print.render", &r1, 1, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 41 &&
              memcmp(j_string_data(s, out),
                     "range(0, 1000000000000000000000000000000)", 41) == 0);
    }
    j_rt_free(s);
    printf("t4 range equality/hash/render: OK\n");
}

static void test_gc_tracing(void) {
    JState* s = j_rt_new();
    JValue a[3];
    JValue r;
    JValue arr;
    JValue out;
    int i;
    size_t mark;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_gc_set_stress(s, true);

    /* BigInt components are separate GC objects traced through the Range */
    a[0] = j_value_null();
    a[1] = j_value_null();
    a[2] = j_value_null();
    arr = j_value_null();
    r = j_value_null();
    out = j_value_null();
    mark = j_root_mark(s);
    j_root_push(s, &a[0]);
    j_root_push(s, &a[1]);
    j_root_push(s, &a[2]);
    j_root_push(s, &arr);
    j_root_push(s, &r);
    j_root_push(s, &out);
    a[0] = big_text(s, "-100000000000000000000");
    a[1] = big_text(s, "100000000000000000000");
    a[2] = big_text(s, "7");
    CHECK(call_b(s, "range.new", a, 3, &r) == JR_OK);
    arr = j_array_new(s);
    j_array_push(s, arr, r);
    for (i = 0; i < 200; ++i) {
        JValue junk = j_array_new(s);
        j_array_push(s, junk, j_bigint_from_i64(s, (int64_t)i));
    }
    j_gc_collect(s);
    /* Range only reachable through the array: fields must still be valid */
    {
        JValue g = j_array_get(s, arr, 0);
        CHECK(g.tag == JV_RANGE);
        CHECK(call_b(s, "range.size", &g, 1, &out) == JR_OK);
        CHECK(int_eq(s, out, big_text(s, "28571428571428571429")));
        CHECK(j_range_index(s, g, j_value_int(0), &out) == JR_OK);
        CHECK(int_eq(s, out, big_text(s, "-100000000000000000000")));
    }
    for (i = 0; i < 100; ++i) {
        JValue a2[3];
        a2[0] = j_value_int(i);
        a2[1] = j_value_int(i + 3);
        a2[2] = j_value_int(1);
        CHECK(call_b(s, "range.new", a2, 3, &r) == JR_OK);
        CHECK(j_range_index(s, r, j_value_int(1), &out) == JR_OK &&
              out.tag == JV_INT && out.as.i == i + 1);
    }
    j_root_restore(s, mark);
    j_gc_set_stress(s, false);
    j_rt_free(s);
    printf("t4 range GC stress: OK\n");
}

static void test_unserializable(void) {
    JState* s = j_rt_new();
    JValue name;
    JValue mod;
    JValue fn;
    JValue r;
    JValue constants[1];
    uint32_t code[2];
    char* bytes = NULL;
    size_t len = 0;
    JValue a[3];
    j_host_builtins_set(s, J_HOST_SET_CORE);
    a[0] = j_value_int(0);
    a[1] = j_value_int(5);
    a[2] = j_value_int(1);
    CHECK(call_b(s, "range.new", a, 3, &r) == JR_OK);
    CHECK(j_string_new(s, "main", 4, &name) == JR_OK);
    constants[0] = r;
    code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
    code[1] = j_vm_encode_op(JO_RET, 0);
    CHECK(j_vm_function_new(s, name, 0, 0, constants, 1, code, 2, &fn) ==
          JR_OK);
    mod = j_vm_module_new(s, name);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    /* A Range constant (only constructible through the host C API) is not
     * serializable: j_bc_save reports JR_ERR_UNSERIALIZABLE, no new record
     * tag is introduced for Range. */
    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_ERR_UNSERIALIZABLE);
    if (bytes != NULL) {
        free(bytes);
    }
    j_rt_free(s);
    printf("t4 range unserializable: OK\n");
}

int main(void) {
    JState* s = j_rt_new();
    JValue r;
    JValue out;
    JValue bad;
    JValue a[3];
    j_host_builtins_set(s, J_HOST_SET_CORE);
    a[0] = j_value_int(0);
    a[1] = j_value_int(3);
    CHECK(call_b(s, "range.new", a, 2, &bad) == JR_ERR_ARITY);
    CHECK(call_b(s, "range.size", a, 2, &bad) == JR_ERR_ARITY);
    a[0] = j_value_int(0);
    a[1] = j_value_int(3);
    a[2] = j_value_int(1);
    CHECK(call_b(s, "range.new", a, 3, &r) == JR_OK);
    CHECK(j_range_new(s, j_value_int(0), j_value_int(3), j_value_int(1)).tag ==
          JV_RANGE);
    CHECK(j_value_tag(r) == JV_RANGE);
    CHECK(!j_value_is_string(r));
    j_rt_free(s);

    test_new_fields_len();
    test_index();
    test_equality_hash_render();
    test_gc_tracing();
    test_unserializable();

    if (g_fail != 0) {
        fprintf(stderr, "test_range: %d/%d checks FAILED\n", g_fail, g_checks);
        return 1;
    }
    printf("test_range: all %d checks passed\n", g_checks);
    return 0;
}
