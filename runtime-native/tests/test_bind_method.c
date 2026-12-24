/* Closures batch 6 native tests: JO_BIND_METHOD (0x4E).
 *
 * Contract: docs/JADEER_CLOSURES_CONTRACT.md sections 6.2 and 6.4 (6)/(9).
 * Covers: operand==0 validation, [receiver][fn] -> OBJ_METHOD binding of the
 * statically given bytecode fn handle (no class-table lookup), any non-null
 * receiver, a fresh bound object per evaluation, null receiver / bad fn tag
 * or handle -> JR_ERR_BAD_TAG, stack underflow, GC stress and the
 * j_lang_value_eq bound-method equality rule. */
#include "closure_test_helpers.h"

_Static_assert(JO_BIND_METHOD == 0x4E && JO_IS_CALLABLE == 0x4B &&
                   JO_MAKE_CLOSURE == 0x4C && JO_CALLABLE_ARITY == 0x4D,
               "closures batch 6 opcode values");
_Static_assert(OBJ_METHOD == 15 && OBJ_CLOSURE == 16,
               "object kind values unchanged / appended");

static JValue g_keep[512];
static size_t g_keep_n = 0;

static JValue keep(JState* s, JValue v) {
    CHECK(g_keep_n < sizeof(g_keep) / sizeof(g_keep[0]));
    g_keep[g_keep_n] = v;
    j_root_push(s, &g_keep[g_keep_n]);
    g_keep_n++;
    return v;
}

static JResult run_bind(JState* s, JValue receiver, JValue fn, JValue* out) {
    JValue k[2];
    uint32_t code[4];
    JValue probe;
    size_t mark = j_root_mark(s);
    j_root_push(s, &receiver);
    j_root_push(s, &fn);
    k[0] = receiver;
    k[1] = fn;
    code[0] = cu(JO_LOAD_CONST, 0);
    code[1] = cu(JO_LOAD_CONST, 1);
    code[2] = cu(JO_BIND_METHOD, 0);
    code[3] = cu(JO_RET, 0);
    probe = cfn(s, "bind-method-probe", 0, 0, k, 2, code, 4);
    *out = j_value_null();
    {
        JResult rc = j_vm_run(s, probe, NULL, 0, out);
        j_root_restore(s, mark);
        return rc;
    }
}

static JValue mkfn(JState* s, const char* name, size_t arity) {
    uint32_t code[2];
    code[0] = cu(JO_LOAD_NULL, 0);
    code[1] = cu(JO_RET, 0);
    return cfn(s, name, arity, arity, NULL, 0, code, 2);
}

static void test_validate(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        uint32_t ok[2] = {cu(JO_BIND_METHOD, 0), cu(JO_RET, 0)};
        JValue fn = cfn(s, "ok", 0, 0, NULL, 0, ok, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
    }
    {
        uint32_t bad[2] = {cu(JO_BIND_METHOD, 1), cu(JO_RET, 0)};
        JValue fn = cfn(s, "bad-operand", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        uint32_t bad[2] = {cu(JO_BIND_METHOD, 0x00FFFFFFu), cu(JO_RET, 0)};
        JValue fn = cfn(s, "bad-operand-max", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    j_rt_free(s);
    printf("bind-method validation: OK\n");
}

static void test_exec_success(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    JValue fn = keep(s, mkfn(s, "Base.m", 2));
    JValue cls_a = keep(s, j_class_new(s, cstr(s, "A"), j_value_null(), NULL, 0));
    JValue cls_b = keep(s, j_class_new(s, cstr(s, "B"), j_value_null(), NULL, 0));
    JValue obj_a = keep(s, j_object_new(s, cls_a));
    JValue obj_b = keep(s, j_object_new(s, cls_b));
    JValue intv = keep(s, j_bigint_from_i64(s, 77));
    JValue strv = keep(s, cstr(s, "recv"));

    /* object receiver */
    {
        JValue out = j_value_null();
        size_t n0 = j_gc_object_count(s);
        CHECK(run_bind(s, obj_a, fn, &out) == JR_OK);
        /* the probe (name + fn) and the bound method are new; nothing else */
        CHECK(j_gc_object_count(s) == n0 + 3);
        CHECK(out.tag == JV_OBJECT && out.as.ptr != NULL);
        CHECK(((JGcObject*)out.as.ptr)->kind == OBJ_METHOD);
        {
            JBoundMethod* bm = (JBoundMethod*)out.as.ptr;
            CHECK(bm->fn.tag == JV_BYTECODE_FN && bm->fn.as.ptr == fn.as.ptr);
            CHECK(bm->receiver.tag == JV_OBJECT &&
                  bm->receiver.as.ptr == obj_a.as.ptr);
        }
        keep(s, out);
    }

    /* The function handle is stored verbatim: binding a Base.m target to an
     * unrelated receiver class does NOT consult any class table (static
     * resolution is the emitter's job). */
    {
        JValue out = j_value_null();
        CHECK(run_bind(s, obj_b, fn, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && ((JGcObject*)out.as.ptr)->kind == OBJ_METHOD);
        {
            JBoundMethod* bm = (JBoundMethod*)out.as.ptr;
            CHECK(bm->fn.as.ptr == fn.as.ptr);
            CHECK(bm->receiver.as.ptr == obj_b.as.ptr);
        }
        keep(s, out);
    }

    /* Any non-null receiver is allowed (not just object instances). */
    {
        JValue out1 = j_value_null();
        JValue out2 = j_value_null();
        CHECK(run_bind(s, intv, fn, &out1) == JR_OK);
        CHECK(out1.tag == JV_OBJECT && ((JGcObject*)out1.as.ptr)->kind == OBJ_METHOD);
        /* Storage fidelity (N3): an immediate receiver is stored verbatim. */
        CHECK(((JBoundMethod*)out1.as.ptr)->receiver.tag == JV_INT &&
              ((JBoundMethod*)out1.as.ptr)->receiver.as.i == intv.as.i);
        CHECK(run_bind(s, strv, fn, &out2) == JR_OK);
        CHECK(out2.tag == JV_OBJECT && ((JGcObject*)out2.as.ptr)->kind == OBJ_METHOD);
        CHECK(((JBoundMethod*)out2.as.ptr)->receiver.tag == JV_STRING &&
              ((JBoundMethod*)out2.as.ptr)->receiver.as.ptr == strv.as.ptr);
    }

    /* Every evaluation creates a fresh OBJ_METHOD object. */
    {
        JValue a = j_value_null();
        JValue b = j_value_null();
        CHECK(run_bind(s, obj_a, fn, &a) == JR_OK);
        CHECK(run_bind(s, obj_a, fn, &b) == JR_OK);
        CHECK(a.tag == JV_OBJECT && b.tag == JV_OBJECT);
        CHECK(a.as.ptr != b.as.ptr);
    }

    /* Operand order: [receiver][fn] (fn on top).  Swapping the constants so
     * that the function is below the receiver must fail with BAD_TAG. */
    {
        JValue out = j_value_null();
        CHECK(run_bind(s, fn, obj_a, &out) == JR_ERR_BAD_TAG);
    }

    j_rt_free(s);
    printf("bind-method exec success: OK\n");
}

static void test_bad_inputs(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    JValue fn = keep(s, mkfn(s, "Base.m", 1));
    JValue obj = keep(s, j_object_new(s, j_class_new(s, cstr(s, "K"),
                                                     j_value_null(), NULL, 0)));
    JValue intv = keep(s, j_bigint_from_i64(s, 3));
    JValue str = keep(s, cstr(s, "s"));
    JValue arr = keep(s, j_array_new(s));
    JValue hostfn = keep(s, j_host_builtin(s, "print.render",
                                           strlen("print.render")));
    JValue cls = keep(s, j_class_new(s, cstr(s, "C"), j_value_null(), NULL, 0));
    JValue hostcls = keep(s, j_class_new(s, cstr(s, "HC"), j_value_null(), NULL, 0));

    /* null receiver -> BAD_TAG (fn valid). */
    {
        JValue out = j_value_null();
        size_t n0 = j_gc_object_count(s);
        CHECK(run_bind(s, j_value_null(), fn, &out) == JR_ERR_BAD_TAG);
        CHECK(out.tag == JV_NULL);
        /* only the probe name + fn were allocated: no bound method leaked */
        CHECK(j_gc_object_count(s) == n0 + 2);
    }

    /* Bad fn values -> BAD_TAG.  (host JV_FUNCTION is not a bytecode fn) */
    {
        JValue bad_null;
        JValue badfns[10];
        size_t nb = 0;
        bad_null.tag = JV_BYTECODE_FN;
        bad_null.as.ptr = NULL;
        badfns[nb++] = j_value_null();
        badfns[nb++] = j_value_bool(true);
        badfns[nb++] = intv;
        badfns[nb++] = str;
        badfns[nb++] = arr;
        badfns[nb++] = obj;
        badfns[nb++] = cls;
        badfns[nb++] = hostfn;
        badfns[nb++] = hostcls; /* OBJ_CLASS handle */
        badfns[nb++] = bad_null;
        CHECK(nb == 10);
        for (size_t i = 0; i < nb; ++i) {
            JValue out = j_value_null();
            size_t n0 = j_gc_object_count(s);
            CHECK(run_bind(s, obj, badfns[i], &out) == JR_ERR_BAD_TAG);
            CHECK(out.tag == JV_NULL);
            CHECK(j_gc_object_count(s) == n0 + 2);
        }
    }
    {
        /* Wrong-kind object pointer carrying the bytecode tag. */
        JValue wrong = arr;
        wrong.tag = JV_BYTECODE_FN;
        JValue out = j_value_null();
        CHECK(run_bind(s, obj, wrong, &out) == JR_ERR_BAD_TAG);
    }

    /* Operand != 0: validation error before anything executes. */
    {
        JValue k[1];
        uint32_t code[4];
        JValue out = j_value_null();
        k[0] = fn;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_LOAD_CONST, 0);
        code[2] = cu(JO_BIND_METHOD, 7);
        code[3] = cu(JO_RET, 0);
        JValue pfn = cfn(s, "bind-bad-operand", 0, 0, k, 1, code, 4);
        CHECK(j_vm_run(s, pfn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
    }

    /* Stack underflow: needs two operands. */
    {
        uint32_t code1[2];
        uint32_t code0[2];
        JValue out = j_value_null();
        code1[0] = cu(JO_LOAD_CONST, 0);
        code1[1] = cu(JO_BIND_METHOD, 0);
        code0[0] = cu(JO_BIND_METHOD, 0);
        code0[1] = cu(JO_RET, 0);
        {
            JValue one = cfn(s, "bind-one-operand", 0, 0, &obj, 1, code1, 2);
            CHECK(j_vm_run(s, one, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        }
        {
            JValue zero = cfn(s, "bind-zero-operands", 0, 0, NULL, 0, code0, 2);
            CHECK(j_vm_run(s, zero, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
        }
    }

    j_rt_free(s);
    printf("bind-method bad inputs: OK\n");
}

static void test_equality(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    JValue fn1 = keep(s, mkfn(s, "Base.m", 1));
    JValue fn2 = keep(s, mkfn(s, "Base.n", 1));
    JValue cls = keep(s, j_class_new(s, cstr(s, "Eq"), j_value_null(), NULL, 0));
    JValue obj1 = keep(s, j_object_new(s, cls));
    JValue obj2 = keep(s, j_object_new(s, cls));

    JValue a = j_value_null();
    JValue b = j_value_null();
    JValue c = j_value_null();
    JValue d = j_value_null();
    JValue e = j_value_null();
    CHECK(run_bind(s, obj1, fn1, &a) == JR_OK);
    CHECK(run_bind(s, obj1, fn1, &b) == JR_OK);
    CHECK(run_bind(s, obj2, fn1, &c) == JR_OK);
    CHECK(run_bind(s, obj1, fn2, &d) == JR_OK);
    CHECK(run_bind(s, obj1, fn2, &e) == JR_OK);

    bool eq = false;
    CHECK(j_lang_value_eq(s, a, b, 0, &eq) == JR_OK && eq == true);
    CHECK(j_lang_value_eq(s, a, c, 0, &eq) == JR_OK && eq == false);
    CHECK(j_lang_value_eq(s, a, d, 0, &eq) == JR_OK && eq == false);
    CHECK(j_lang_value_eq(s, d, e, 0, &eq) == JR_OK && eq == true);
    CHECK(j_lang_value_eq(s, a, a, 0, &eq) == JR_OK && eq == true);

    /* Receiver identity, not deep comparison: two equal-looking but distinct
     * objects are different receivers. */
    CHECK(obj1.as.ptr != obj2.as.ptr);

    /* Bound method vs plain object / closure / bytecode fn: not equal. */
    {
        JValue caps = keep(s, j_array_new(s));
        JValue clo = keep(s, cmake_closure(s, fn1, caps));
        CHECK(j_lang_value_eq(s, a, obj1, 0, &eq) == JR_OK && eq == false);
        CHECK(j_lang_value_eq(s, a, clo, 0, &eq) == JR_OK && eq == false);
        CHECK(j_lang_value_eq(s, a, fn1, 0, &eq) == JR_OK && eq == false);
        CHECK(j_lang_value_eq(s, clo, clo, 0, &eq) == JR_OK && eq == true);
    }

    /* Container equality recurses through j_lang_value_eq, so arrays of
     * bound methods compare with the same rule. */
    {
        JValue arr1 = keep(s, j_array_new(s));
        JValue arr2 = keep(s, j_array_new(s));
        j_array_push(s, arr1, a);
        j_array_push(s, arr1, d);
        j_array_push(s, arr2, b);
        j_array_push(s, arr2, e);
        CHECK(j_lang_value_eq(s, arr1, arr2, 0, &eq) == JR_OK && eq == true);
        j_array_push(s, arr2, b);
        CHECK(j_lang_value_eq(s, arr1, arr2, 0, &eq) == JR_OK && eq == false);
    }

    /* Unhashable: j_value_hash keeps rejecting OBJ_METHOD handles. */
    {
        uint64_t h = 0;
        CHECK(!j_value_hash(s, a, &h));
        CHECK(!j_value_hash(s, d, &h));
    }

    j_rt_free(s);
    printf("bound method equality: OK\n");
}

static void test_gc_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    JValue fn = keep(s, mkfn(s, "Stress.m", 1));
    JValue cls = keep(s, j_class_new(s, cstr(s, "SC"), j_value_null(), NULL, 0));
    JValue obj = keep(s, j_object_new(s, cls));

    size_t n0 = j_gc_object_count(s);
    j_gc_set_stress(s, true);
    for (int i = 0; i < 60; ++i) {
        JValue out = j_value_null();
        CHECK(run_bind(s, obj, fn, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr != NULL);
        CHECK(((JGcObject*)out.as.ptr)->kind == OBJ_METHOD);
        CHECK(((JBoundMethod*)out.as.ptr)->fn.as.ptr == fn.as.ptr);
        CHECK(((JBoundMethod*)out.as.ptr)->receiver.as.ptr == obj.as.ptr);
        /* out is not rooted: it is collected by the next stress cycle */
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == n0);

    j_rt_free(s);
    printf("bind-method GC stress: OK\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_validate();
    test_exec_success();
    test_bad_inputs();
    test_equality();
    test_gc_stress();
    printf("all JO_BIND_METHOD native tests passed\n");
    return 0;
}
