/* Closures batch 6 native tests: JO_CALLABLE_ARITY (0x4D).
 *
 * Contract: docs/JADEER_CLOSURES_CONTRACT.md section 6.2.
 * Covers: operand==0 validation, expected positional arity for
 * JV_BYTECODE_FN / OBJ_METHOD (receiver not counted; arity 0 is BAD_TAG) /
 * OBJ_CLOSURE, non-callable values -> JR_ERR_BAD_TAG, malformed handles ->
 * JR_ERR_BAD_TAG without crashing, stack underflow, GC stress and
 * allocation accounting. */
#include "closure_test_helpers.h"

_Static_assert(JO_CALLABLE_ARITY == 0x4D && JO_IS_CALLABLE == 0x4B &&
                   JO_MAKE_CLOSURE == 0x4C && JO_BIND_METHOD == 0x4E,
               "closures batch 6 opcode values");

static JValue g_keep[512];
static size_t g_keep_n = 0;

static JValue keep(JState* s, JValue v) {
    CHECK(g_keep_n < sizeof(g_keep) / sizeof(g_keep[0]));
    g_keep[g_keep_n] = v;
    j_root_push(s, &g_keep[g_keep_n]);
    g_keep_n++;
    return v;
}

static JResult run_arity(JState* s, JValue v, int64_t* got) {
    uint32_t code[3];
    JValue probe;
    JValue out = j_value_null();
    size_t mark = j_root_mark(s);
    j_root_push(s, &v);
    code[0] = cu(JO_LOAD_CONST, 0);
    code[1] = cu(JO_CALLABLE_ARITY, 0);
    code[2] = cu(JO_RET, 0);
    probe = cfn(s, "callable-arity-probe", 0, 0, &v, 1, code, 3);
    JResult rc = j_vm_run(s, probe, NULL, 0, &out);
    j_root_restore(s, mark);
    if (rc == JR_OK) {
        /* The arity result is the JV_INT immediate normal form. */
        CHECK(out.tag == JV_INT);
        CHECK(j_bigint_to_i64(s, out, got) == JR_OK);
    } else {
        CHECK(out.tag == JV_NULL);
        CHECK(got != NULL);
    }
    return rc;
}

static JValue mkfn(JState* s, const char* name, size_t arity) {
    /* Function that just returns null; arity as requested and room for two
     * capture slots in the local budget. */
    uint32_t code[2];
    code[0] = cu(JO_LOAD_NULL, 0);
    code[1] = cu(JO_RET, 0);
    return cfn(s, name, arity, arity + 2, NULL, 0, code, 2);
}

static void test_validate(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        uint32_t ok[2] = {cu(JO_CALLABLE_ARITY, 0), cu(JO_RET, 0)};
        JValue fn = cfn(s, "ok", 0, 0, NULL, 0, ok, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
    }
    {
        uint32_t bad[2] = {cu(JO_CALLABLE_ARITY, 1), cu(JO_RET, 0)};
        JValue fn = cfn(s, "bad-operand", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        uint32_t bad[2] = {cu(JO_CALLABLE_ARITY, 0x00FFFFFFu), cu(JO_RET, 0)};
        JValue fn = cfn(s, "bad-operand-max", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    j_rt_free(s);
    printf("callable-arity validation: OK\n");
}

static void test_exec(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    int64_t got = -1;
    JValue fn0 = keep(s, mkfn(s, "f0", 0));
    JValue fn1 = keep(s, mkfn(s, "f1", 1));
    JValue fn2 = keep(s, mkfn(s, "f2", 2));
    JValue fn3 = keep(s, mkfn(s, "f3", 3));
    JValue recv = keep(s, j_bigint_from_i64(s, 12345));

    /* JV_BYTECODE_FN -> arity. */
    CHECK(run_arity(s, fn0, &got) == JR_OK && got == 0);
    CHECK(run_arity(s, fn1, &got) == JR_OK && got == 1);
    CHECK(run_arity(s, fn2, &got) == JR_OK && got == 2);
    CHECK(run_arity(s, fn3, &got) == JR_OK && got == 3);

    /* OBJ_METHOD -> fn.arity - 1 (receiver not counted); fn arity 0 fails. */
    {
        JValue bm0 = keep(s, j_lang_bound_method_new(s, fn0, recv));
        JValue bm1 = keep(s, j_lang_bound_method_new(s, fn1, recv));
        JValue bm2 = keep(s, j_lang_bound_method_new(s, fn2, recv));
        JValue bm3 = keep(s, j_lang_bound_method_new(s, fn3, recv));
        CHECK(run_arity(s, bm0, &got) == JR_ERR_BAD_TAG);
        CHECK(run_arity(s, bm1, &got) == JR_OK && got == 0);
        CHECK(run_arity(s, bm2, &got) == JR_OK && got == 1);
        CHECK(run_arity(s, bm3, &got) == JR_OK && got == 2);
    }

    /* A bound method whose target is a native host function is not a
     * language bytecode callable for JO_CALLABLE_ARITY -> BAD_TAG. */
    {
        JValue hostfn = keep(s, j_host_builtin(s, "print.render",
                                               strlen("print.render")));
        CHECK(hostfn.tag == JV_FUNCTION);
        JValue hostbm = keep(s, j_lang_bound_method_new(s, hostfn, recv));
        CHECK(((JGcObject*)hostbm.as.ptr)->kind == OBJ_METHOD);
        CHECK(run_arity(s, hostbm, &got) == JR_ERR_BAD_TAG);
    }

    /* OBJ_CLOSURE -> its fn's arity (capture slots are not parameters). */
    {
        JValue caps0 = keep(s, j_array_new(s));
        JValue caps1 = keep(s, j_array_new(s));
        JValue cell = keep(s, j_array_new(s));
        j_array_push(s, caps1, cell);
        JValue c0 = keep(s, cmake_closure(s, fn0, caps0));
        JValue c2 = keep(s, cmake_closure(s, fn2, caps0));
        JValue c3 = keep(s, cmake_closure(s, fn3, caps1));
        CHECK(run_arity(s, c0, &got) == JR_OK && got == 0);
        CHECK(run_arity(s, c2, &got) == JR_OK && got == 2);
        CHECK(run_arity(s, c3, &got) == JR_OK && got == 3);
    }

    /* Everything else -> JR_ERR_BAD_TAG. */
    {
        JValue cls = keep(s, j_class_new(s, cstr(s, "K"), j_value_null(), NULL, 0));
        JValue obj = keep(s, j_object_new(s, cls));
        JValue exc_cls = keep(s, j_class_new(s, cstr(s, "Err"), j_value_null(),
                                              NULL, 0));
        JValue thr = keep(s, j_throwable_new(s, exc_cls, cstr(s, "boom"),
                                             j_value_null()));
        JValue mod = keep(s, j_vm_module_new(s, cstr(s, "m")));
        JValue arr = keep(s, j_array_new(s));
        JValue tup = keep(s, j_tuple_new(s, &recv, 1));
        JValue dict = keep(s, j_dict_new(s));
        JValue setv = keep(s, j_set_new(s));
        JValue str = keep(s, cstr(s, "not callable"));
        JValue hostfn = keep(s, j_host_builtin(s, "print.render",
                                               strlen("print.render")));
        JValue hostcallable = keep(s, j_callable_from_function(s, hostfn));
        JValue task = j_value_null();
        CHECK(j_task_new(s, fn0, NULL, 0, &task) == JR_OK);
        keep(s, task);

        JValue bads[18];
        size_t nb = 0;
        bads[nb++] = j_value_null();
        bads[nb++] = j_value_bool(true);
        bads[nb++] = j_value_float(2.5);
        bads[nb++] = recv;
        bads[nb++] = str;
        bads[nb++] = arr;
        bads[nb++] = tup;
        bads[nb++] = dict;
        bads[nb++] = setv;
        bads[nb++] = obj;
        bads[nb++] = cls;
        bads[nb++] = thr;
        bads[nb++] = mod;
        bads[nb++] = hostfn;
        bads[nb++] = hostcallable;
        bads[nb++] = task;
        {
            JValue bad_object;
            bad_object.tag = JV_OBJECT;
            bad_object.as.ptr = NULL;
            bads[nb++] = bad_object;
        }
        {
            JValue bad_fn;
            bad_fn.tag = JV_BYTECODE_FN;
            bad_fn.as.ptr = NULL;
            bads[nb++] = bad_fn;
        }
        CHECK(nb == 18);
        for (size_t i = 0; i < nb; ++i) {
            CHECK(run_arity(s, bads[i], &got) == JR_ERR_BAD_TAG);
        }
    }

    /* Malformed callable handles: BAD_TAG, never a crash or a bogus count. */
    {
        JValue caps0 = keep(s, j_array_new(s));
        JValue badcl = keep(s, cmake_closure(s, fn3, caps0));
        JClosure* cl = (JClosure*)badcl.as.ptr;
        JValue saved = cl->fn;
        cl->fn = j_value_null();
        CHECK(run_arity(s, badcl, &got) == JR_ERR_BAD_TAG);
        cl->fn = saved;
        CHECK(run_arity(s, badcl, &got) == JR_OK && got == 3);
        {
            JValue badfn;
            badfn.tag = JV_BYTECODE_FN;
            badfn.as.ptr = NULL;
            cl->fn = badfn;
            CHECK(run_arity(s, badcl, &got) == JR_ERR_BAD_TAG);
            cl->fn = saved;
        }
        {
            /* Wrong-kind object carrying the bytecode tag. */
            JValue wrong = caps0;
            wrong.tag = JV_BYTECODE_FN;
            cl->fn = wrong;
            CHECK(run_arity(s, badcl, &got) == JR_ERR_BAD_TAG);
            cl->fn = saved;
        }
        {
            JValue bm = keep(s, j_lang_bound_method_new(s, fn2, recv));
            JBoundMethod* bmp = (JBoundMethod*)bm.as.ptr;
            JValue savedfn = bmp->fn;
            bmp->fn = j_value_null();
            CHECK(run_arity(s, bm, &got) == JR_ERR_BAD_TAG);
            bmp->fn = savedfn;
            CHECK(run_arity(s, bm, &got) == JR_OK && got == 1);
        }
    }

    /* Stack underflow. */
    {
        uint32_t code[2];
        JValue out = j_value_null();
        code[0] = cu(JO_CALLABLE_ARITY, 0);
        code[1] = cu(JO_RET, 0);
        JValue fn = cfn(s, "arity-underflow", 0, 0, NULL, 0, code, 2);
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
    }

    /* The result is an ordinary integer value that can feed arithmetic. */
    {
        uint32_t code[5];
        JValue out = j_value_null();
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_CALLABLE_ARITY, 0);
        code[2] = cu(JO_LOAD_CONST, 1);
        code[3] = cu(JO_ADD, 0);
        code[4] = cu(JO_RET, 0);
        {
            JValue k2[2];
            k2[0] = fn3;
            k2[1] = keep(s, j_bigint_from_i64(s, 1));
            JValue fn = keep(s, cfn(s, "arity-arith", 0, 0, k2, 2, code, 5));
            CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
            /* arity + 1 is an i64-range int result: the JV_INT immediate. */
            CHECK(out.tag == JV_INT);
            CHECK(j_bigint_to_i64(s, out, &got) == JR_OK && got == 4);
        }
    }

    /* GC stress: repeated runs keep producing the right int and do not leak
     * the temporary result bigints or corrupt rooted callables. */
    {
        j_gc_collect(s); /* start from a clean live-object count */
        size_t n0 = j_gc_object_count(s);
        j_gc_set_stress(s, true);
        for (int r = 0; r < 60; ++r) {
            CHECK(run_arity(s, fn3, &got) == JR_OK && got == 3);
            CHECK(run_arity(s, fn0, &got) == JR_OK && got == 0);
            CHECK(run_arity(s, recv, &got) == JR_ERR_BAD_TAG);
        }
        j_gc_set_stress(s, false);
        j_gc_collect(s);
        /* The probe builders/strings allocated inside run_arity are garbage;
         * only the rooted values of this test remain. */
        if (j_gc_object_count(s) != n0) {
            fprintf(stderr, "object count after stress: got %zu want %zu\n",
                    j_gc_object_count(s), n0);
        }
        CHECK(j_gc_object_count(s) == n0);
        CHECK(run_arity(s, fn3, &got) == JR_OK && got == 3);
    }

    j_rt_free(s);
    printf("callable-arity exec: OK\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_validate();
    test_exec();
    printf("all JO_CALLABLE_ARITY native tests passed\n");
    return 0;
}
