/* Match/case batch 4 native tests: JO_IS_TAG (0x49) and the appended
 * print.render(Throwable) path.  Closures batch 6 extends the JO_IS_TAG
 * selector range to 0..6 (3 = int, 4 = float, 5 = bool, 6 = String) and
 * moves the first reserved opcode to 0x4F.
 *
 * Contract: docs/JADEER_MATCH_CASE_CONTRACT.md section 6.4.
 * Covers: opcode value/append-only placement, selector validation
 * (0..6 valid, 7 and larger rejected), [v] -> [bool] for containers/scalars
 * and every other tag (never an error), stack underflow, GC stress,
 * v2 image save/load roundtrip, and print.render on throwables. */
#include "runtime_internal.h"
#include "host_builtins.h"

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

_Static_assert(JO_IS_TAG == 0x49, "match/case batch 4 opcode");
_Static_assert(JO_TUPLE_FROM_ARRAY == 0x48 && JO_CLEAR_PENDING == 0x47 &&
                   JO_CALL_TUPLE == 0x46 && JO_IS_KIND == 0x3E,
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

static JValue run_is_tag(JState* s, JValue value, unsigned sel) {
    uint32_t code[3];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_IS_TAG, (uint32_t)sel);
    code[2] = U(JO_RET, 0);
    JValue fn = mkfn(s, "is-tag", 0, 0, &value, 1, code, 3);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL);
    return out;
}

static void test_validate(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    unsigned sel;
    for (sel = 0; sel < 7; ++sel) {
        uint32_t ok[2] = {U(JO_IS_TAG, (uint32_t)sel), U(JO_RET, 0)};
        JValue fn = mkfn(s, "ok", 0, 0, NULL, 0, ok, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
    }
    {
        uint32_t bad[2] = {U(JO_IS_TAG, 7), U(JO_RET, 0)};
        JValue fn = mkfn(s, "bad-sel-7", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        uint32_t bad[2] = {U(JO_IS_TAG, 0x00FFFFFFu), U(JO_RET, 0)};
        JValue fn = mkfn(s, "bad-sel-max", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        /* Invalid selectors are also refused when they reach the VM at run
         * time (the pre-run validation is the normal gate). */
        uint32_t bad[2] = {U((JOp)0x49, 7), U(JO_RET, 0)};
        JValue fn = mkfn(s, "bad-sel-run", 0, 0, NULL, 0, bad, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
    }
    {
        /* The previous opcode stays valid with operand 0 and invalid with 1. */
        uint32_t ok[2] = {U(JO_TUPLE_FROM_ARRAY, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "prev-ok", 0, 0, NULL, 0, ok, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        uint32_t bad[2] = {U(JO_TUPLE_FROM_ARRAY, 1), U(JO_RET, 0)};
        JValue bfn = mkfn(s, "prev-bad", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, bfn) == JR_ERR_BAD_ENCODING);
    }
    {
        /* 0x4F is the first reserved opcode (0x4B..0x4E are closures batch 6). */
        uint32_t bad[2] = {U((JOp)0x4F, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "reserved", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        /* Stack underflow on an otherwise valid unit is a run-time error. */
        uint32_t code[2] = {U(JO_IS_TAG, 0), U(JO_RET, 0)};
        JValue fn = mkfn(s, "underflow", 0, 0, NULL, 0, code, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
    }
    j_rt_free(s);
    printf("is-tag validation: OK\n");
}

static void test_exec(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    /* A BigInt object value (i64-range values would be JV_INT immediates;
     * sel 3 matching is separately covered by the immediate case below). */
    JValue item = j_value_null();
    CHECK(j_bigint_parse(s, "999999999999999999999999999999",
                         strlen("999999999999999999999999999999"),
                         &item) == JR_OK);
    CHECK(item.tag == JV_BIGINT);
    JValue arr = keep(s, j_array_new(s));
    j_array_push(s, arr, item);
    JValue tup = keep(s, j_tuple_new(s, &item, 1));
    JValue dict = keep(s, j_dict_new(s));
    bool inserted = false;
    CHECK(j_dict_put(s, dict, mkstr(s, "k"), item, &inserted) == JR_OK);
    JValue setv = keep(s, j_set_new(s));
    CHECK(j_set_add(s, setv, item, &inserted) == JR_OK);

    JValue cls = keep(s, j_class_new(s, mkstr(s, "Plain"), j_value_null(),
                                     NULL, 0));
    JValue obj = keep(s, j_object_new(s, cls));
    JValue exc_cls = keep(s, j_class_new(s, mkstr(s, "MyErr"), j_value_null(),
                                          NULL, 0));
    JValue thr = keep(s, j_throwable_new(s, exc_cls, mkstr(s, "boom"),
                                         j_value_null()));

    struct {
        const char* name;
        JValue v;
    } cases[13];
    size_t n = 0;
    cases[n].name = "null"; cases[n++].v = j_value_null();
    cases[n].name = "bool"; cases[n++].v = j_value_bool(true);
    cases[n].name = "float"; cases[n++].v = j_value_float(1.5);
    cases[n].name = "bigint"; cases[n++].v = item;
    cases[n].name = "int-immediate"; cases[n++].v = j_value_int(9);
    cases[n].name = "string"; cases[n++].v = mkstr(s, "x");
    cases[n].name = "array"; cases[n++].v = arr;
    cases[n].name = "tuple"; cases[n++].v = tup;
    cases[n].name = "dict"; cases[n++].v = dict;
    cases[n].name = "set"; cases[n++].v = setv;
    cases[n].name = "object"; cases[n++].v = obj;
    cases[n].name = "throwable"; cases[n++].v = thr;
    cases[n].name = "function"; cases[n++].v = j_value_null();

    {
        uint32_t fcode[2] = {U(JO_LOAD_FALSE, 0), U(JO_RET, 0)};
        JValue fnv = mkfn(s, "a-function-value", 0, 0, NULL, 0, fcode, 2);
        cases[n - 1].v = fnv;
    }

    for (size_t i = 0; i < n; ++i) {
        JTag tag = cases[i].v.tag;
        for (unsigned sel = 0; sel < 7; ++sel) {
            JTag want = (sel == 0) ? JV_ARRAY
                       : ((sel == 1) ? JV_TUPLE : JV_DICT);
            if (sel == 3) want = JV_BIGINT;
            if (sel == 4) want = JV_FLOAT;
            if (sel == 5) want = JV_BOOL;
            if (sel == 6) want = JV_STRING;
            JValue out = run_is_tag(s, cases[i].v, sel);
            if (sel == 3) {
                /* int selects the whole language int family. */
                bool is_int = (tag == JV_INT || tag == JV_BIGINT);
                CHECK(out.as.b == is_int);
            } else {
                CHECK(out.as.b == (tag == want));
            }
            /* The tested value is untouched. */
            CHECK(cases[i].v.tag == tag);
        }
    }

    /* GC stress: JO_IS_TAG allocates nothing, its constant stays rooted by
     * the function, and every repeated run returns the same answer. */
    {
        uint32_t code[3] = {U(JO_LOAD_CONST, 0), U(JO_IS_TAG, 2), U(JO_RET, 0)};
        JValue fn = keep(s, mkfn(s, "stress-is-tag", 0, 0, &dict, 1, code, 3));
        j_gc_set_stress(s, true);
        for (int r = 0; r < 50; ++r) {
            JValue out = j_value_null();
            CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
            CHECK(out.tag == JV_BOOL && out.as.b == true);
        }
        j_gc_set_stress(s, false);
        j_gc_collect(s);
    }

    j_rt_free(s);
    printf("is-tag exec: OK\n");
}

static void test_print_render_throwable(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    g_keep_n = 0;
    JValue cls = keep(s, j_class_new(s, mkstr(s, "MyErr"), j_value_null(),
                                     NULL, 0));
    JValue h = j_host_builtin(s, "print.render", strlen("print.render"));
    CHECK(h.tag == JV_FUNCTION);
    {
        JValue args[1];
        args[0] = j_throwable_new(s, cls, mkstr(s, "boom"), j_value_null());
        JValue out = j_value_null();
        CHECK(j_function_call(s, h, args, 1, &out) == JR_OK);
        CHECK(out.tag == JV_STRING);
        CHECK(j_string_len(s, out) == strlen("MyErr: boom"));
        CHECK(memcmp(j_string_data(s, out), "MyErr: boom", strlen("MyErr: boom")) == 0);
    }
    {
        /* Null message (empty message normalised by exception.new) -> class only. */
        JValue args[1];
        args[0] = j_throwable_new(s, cls, j_value_null(), j_value_null());
        JValue out = j_value_null();
        CHECK(j_function_call(s, h, args, 1, &out) == JR_OK);
        CHECK(out.tag == JV_STRING);
        CHECK(j_string_len(s, out) == strlen("MyErr"));
        CHECK(memcmp(j_string_data(s, out), "MyErr", strlen("MyErr")) == 0);
    }
    {
        /* Plain class instances render like the oracle's "<ClassName>". */
        JValue args[1];
        JValue out = j_value_null();
        args[0] = j_object_new(s, cls);
        CHECK(j_function_call(s, h, args, 1, &out) == JR_OK);
        CHECK(out.tag == JV_STRING);
        CHECK(j_string_len(s, out) == strlen("<MyErr>"));
        CHECK(memcmp(j_string_data(s, out), "<MyErr>", strlen("<MyErr>")) == 0);
    }
    {
        /* Non-instance handles (a class record) remain JR_ERR_BAD_TAG. */
        JValue args[1];
        args[0] = cls;
        JValue out = j_value_null();
        CHECK(j_function_call(s, h, args, 1, &out) == JR_ERR_BAD_TAG);
    }
    j_rt_free(s);
    printf("print.render throwable: OK\n");
}

static void test_is_kind_throwable(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;
    JValue ebase = keep(s, j_class_new(s, mkstr(s, "Exception"), j_value_null(),
                                       NULL, 0));
    JValue esub = keep(s, j_class_new(s, mkstr(s, "ESub"), ebase, NULL, 0));
    JValue other = keep(s, j_class_new(s, mkstr(s, "OtherErr"),
                                       j_value_null(), NULL, 0));
    JValue thr = keep(s, j_throwable_new(s, esub, mkstr(s, "m"),
                                         j_value_null()));
    JValue k[2];
    k[0] = thr;
    uint32_t code[3];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_IS_KIND, 1);
    code[2] = U(JO_RET, 0);
    k[1] = esub;
    {
        JValue fn = mkfn(s, "thr-kind-sub", 0, 0, k, 2, code, 3);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
    }
    k[1] = ebase;
    {
        JValue fn = mkfn(s, "thr-kind-base", 0, 0, k, 2, code, 3);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
    }
    k[1] = other;
    {
        JValue fn = mkfn(s, "thr-kind-other", 0, 0, k, 2, code, 3);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == false);
    }
    /* Plain class heads and the JV_NULL wildcard keep the frozen
     * "object instances only" JO_IS_KIND behaviour for throwables. */
    {
        JValue plain = keep(s, j_class_new(s, mkstr(s, "Plain"), j_value_null(),
                                           NULL, 0));
        k[1] = plain;
        JValue fn = mkfn(s, "thr-kind-plain", 0, 0, k, 2, code, 3);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == false);
    }
    {
        k[1] = j_value_null();
        JValue fn = mkfn(s, "thr-kind-wildcard", 0, 0, k, 2, code, 3);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == false);
    }
    /* Plain object instances keep the existing OBJ_OBJECT path. */
    {
        k[0] = j_object_new(s, esub);
        k[1] = ebase;
        JValue fn = mkfn(s, "obj-kind-base", 0, 0, k, 2, code, 3);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
    }
    j_rt_free(s);
    printf("is-kind throwable: OK\n");
}

static void test_image_roundtrip(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;
    JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "istag-mod")));
    JValue k[1];
    k[0] = keep(s, j_array_new(s));
    uint32_t code[3];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_IS_TAG, 0);
    code[2] = U(JO_RET, 0);
    JValue fn = mkfn(s, "isarr", 0, 0, k, 1, code, 3);
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    char* bytes = NULL;
    size_t len = 0;
    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    CHECK(bytes != NULL && len > 40);
    JValue loaded = j_value_null();
    CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
    JValue lfn = j_vm_module_function_at(s, loaded, 0);
    CHECK(j_vm_validate(s, lfn) == JR_OK);
    JValue out = j_value_null();
    CHECK(j_vm_run(s, lfn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    j_bc_free(bytes);
    j_rt_free(s);
    printf("is-tag v2 image roundtrip: OK\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_validate();
    test_exec();
    test_print_render_throwable();
    test_is_kind_throwable();
    test_image_roundtrip();
    printf("all JO_IS_TAG native tests passed\n");
    return 0;
}
