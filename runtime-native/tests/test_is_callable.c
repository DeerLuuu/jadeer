/* Closures batch 6 native tests: JO_IS_CALLABLE (0x4B).
 *
 * Contract: docs/JADEER_CLOSURES_CONTRACT.md sections 6.1/6.2/6.5.
 * Covers: append-only opcode value, operand==0 validation, [v] -> [bool] for
 * every language value (true only for JV_BYTECODE_FN, OBJ_METHOD and
 * OBJ_CLOSURE), never failing on any value tag, no allocation, GC stress,
 * and the reserved-opcode boundary (0x4F). */
#include "closure_test_helpers.h"

_Static_assert(JO_IS_CALLABLE == 0x4B, "closures batch 6 opcode value");
_Static_assert(JO_MAKE_CLOSURE == 0x4C && JO_CALLABLE_ARITY == 0x4D &&
                   JO_BIND_METHOD == 0x4E,
               "closures batch 6 opcode values");
_Static_assert(JO_GET_PENDING == 0x4A && JO_IS_TAG == 0x49 &&
                   JO_TUPLE_FROM_ARRAY == 0x48 && JO_CLEAR_PENDING == 0x47,
               "old opcode values unchanged");
_Static_assert(OBJ_METHOD == 15 && OBJ_CLOSURE == 16,
               "OBJ_CLOSURE is appended right after OBJ_METHOD");

static JValue g_keep[256];
static size_t g_keep_n = 0;

static JValue keep(JState* s, JValue v) {
    CHECK(g_keep_n < sizeof(g_keep) / sizeof(g_keep[0]));
    g_keep[g_keep_n] = v;
    j_root_push(s, &g_keep[g_keep_n]);
    g_keep_n++;
    return v;
}

static JValue run_is_callable(JState* s, JValue v) {
    uint32_t code[3];
    JValue fn;
    JValue out = j_value_null();
    size_t mark = j_root_mark(s);
    j_root_push(s, &v);
    code[0] = cu(JO_LOAD_CONST, 0);
    code[1] = cu(JO_IS_CALLABLE, 0);
    code[2] = cu(JO_RET, 0);
    fn = cfn(s, "is-callable", 0, 0, &v, 1, code, 3);
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    j_root_restore(s, mark);
    CHECK(out.tag == JV_BOOL);
    return out;
}

static void test_validate(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Valid only with operand == 0. */
    {
        uint32_t ok[2] = {cu(JO_IS_CALLABLE, 0), cu(JO_RET, 0)};
        JValue fn = cfn(s, "ok", 0, 0, NULL, 0, ok, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
    }
    {
        uint32_t bad[2] = {cu(JO_IS_CALLABLE, 1), cu(JO_RET, 0)};
        JValue fn = cfn(s, "bad-operand", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
        CHECK(!j_vm_function_is_validated(s, fn));
    }
    {
        uint32_t bad[2] = {cu(JO_IS_CALLABLE, 0x00FFFFFFu), cu(JO_RET, 0)};
        JValue fn = cfn(s, "bad-operand-max", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        /* Running an unvalidated bad operand is refused by the pre-run
         * validation with JR_ERR_BAD_ENCODING. */
        uint32_t bad[2] = {cu(JO_IS_CALLABLE, 5), cu(JO_RET, 0)};
        JValue fn = cfn(s, "bad-op-run", 0, 0, NULL, 0, bad, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
    }
    {
        /* All four new opcodes are operand-less: 0 validates, nonzero fails
         * with JR_ERR_BAD_ENCODING even before the stack is consulted. */
        JOp ops[4] = {JO_IS_CALLABLE, JO_MAKE_CLOSURE, JO_CALLABLE_ARITY,
                      JO_BIND_METHOD};
        for (size_t i = 0; i < 4; ++i) {
            uint32_t ok[2] = {cu(ops[i], 0), cu(JO_RET, 0)};
            JValue fn = cfn(s, "new-op-ok", 0, 0, NULL, 0, ok, 2);
            CHECK(j_vm_validate(s, fn) == JR_OK);
            uint32_t bad[2] = {cu(ops[i], 3), cu(JO_RET, 0)};
            JValue bfn = cfn(s, "new-op-bad", 0, 0, NULL, 0, bad, 2);
            CHECK(j_vm_validate(s, bfn) == JR_ERR_BAD_ENCODING);
        }
    }
    {
        /* The previous opcode stays valid with operand 0 and invalid with 1. */
        uint32_t ok[2] = {cu(JO_GET_PENDING, 0), cu(JO_RET, 0)};
        JValue fn = cfn(s, "prev-ok", 0, 0, NULL, 0, ok, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        uint32_t bad[2] = {cu(JO_GET_PENDING, 1), cu(JO_RET, 0)};
        JValue bfn = cfn(s, "prev-bad", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, bfn) == JR_ERR_BAD_ENCODING);
    }
    {
        /* 0x4F is now the first reserved opcode. */
        uint32_t bad[2] = {cu((JOp)0x4F, 0), cu(JO_RET, 0)};
        JValue fn = cfn(s, "reserved", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        /* Stack underflow on an otherwise valid unit is a run-time error. */
        uint32_t code[2] = {cu(JO_IS_CALLABLE, 0), cu(JO_RET, 0)};
        JValue fn = cfn(s, "underflow", 0, 0, NULL, 0, code, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
    }

    j_rt_free(s);
    printf("is-callable validation: OK\n");
}

static void test_exec(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    uint32_t fn_code[2];
    fn_code[0] = cu(JO_LOAD_NULL, 0);
    fn_code[1] = cu(JO_RET, 0);
    JValue fn0 = keep(s, cfn(s, "callee", 0, 0, NULL, 0, fn_code, 2));
    JValue str = keep(s, cstr(s, "x"));
    JValue item = keep(s, j_bigint_from_i64(s, 9));
    JValue arr = keep(s, j_array_new(s));
    JValue tup = keep(s, j_tuple_new(s, &item, 1));
    JValue dict = keep(s, j_dict_new(s));
    bool inserted = false;
    CHECK(j_dict_put(s, dict, cstr(s, "k"), item, &inserted) == JR_OK);
    JValue setv = keep(s, j_set_new(s));
    CHECK(j_set_add(s, setv, item, &inserted) == JR_OK);
    JValue cls = keep(s, j_class_new(s, cstr(s, "Plain"), j_value_null(),
                                     NULL, 0));
    JValue obj = keep(s, j_object_new(s, cls));
    JValue exc_cls = keep(s, j_class_new(s, cstr(s, "MyErr"), j_value_null(),
                                          NULL, 0));
    JValue thr = keep(s, j_throwable_new(s, exc_cls, cstr(s, "boom"),
                                         j_value_null()));
    JValue mod = keep(s, j_vm_module_new(s, cstr(s, "m")));
    JValue bm = keep(s, j_lang_bound_method_new(s, fn0, obj));
    JValue empty_caps = keep(s, j_array_new(s));
    JValue clo = keep(s, cmake_closure(s, fn0, empty_caps));
    JValue hostfn = keep(s, j_host_builtin(s, "print.render",
                                           strlen("print.render")));
    CHECK(hostfn.tag == JV_FUNCTION);
    JValue hostcallable = keep(s, j_callable_from_function(s, hostfn));
    CHECK(hostcallable.tag == JV_CALLABLE);
    JValue task = j_value_null();
    CHECK(j_task_new(s, fn0, NULL, 0, &task) == JR_OK);
    CHECK(task.tag == JV_TASK);
    keep(s, task);
    JValue bad_object;
    bad_object.tag = JV_OBJECT;
    bad_object.as.ptr = NULL;
    JValue bad_fn;
    bad_fn.tag = JV_BYTECODE_FN;
    bad_fn.as.ptr = NULL;

    struct {
        const char* name;
        JValue v;
        bool want;
    } cases[22];
    size_t n = 0;
#define ADD_CASE(nm, val, w)                                           \
    do {                                                               \
        cases[n].name = nm;                                           \
        cases[n].v = (val);                                           \
        cases[n].want = (w);                                          \
        n++;                                                           \
    } while (0)
    ADD_CASE("null", j_value_null(), false);
    ADD_CASE("bool-false", j_value_bool(false), false);
    ADD_CASE("bool-true", j_value_bool(true), false);
    ADD_CASE("float", j_value_float(1.5), false);
    ADD_CASE("int", item, false);
    ADD_CASE("string", str, false);
    ADD_CASE("array", arr, false);
    ADD_CASE("tuple", tup, false);
    ADD_CASE("dict", dict, false);
    ADD_CASE("set", setv, false);
    ADD_CASE("object", obj, false);
    ADD_CASE("throwable", thr, false);
    ADD_CASE("class-handle", cls, false);
    ADD_CASE("module-handle", mod, false);
    ADD_CASE("host-function", hostfn, false);
    ADD_CASE("host-callable", hostcallable, false);
    ADD_CASE("task", task, false);
    ADD_CASE("bytecode-fn", fn0, true);
    ADD_CASE("bound-method", bm, true);
    ADD_CASE("closure", clo, true);
    ADD_CASE("null-ptr-object", bad_object, false);
    /* Contract wording: JV_BYTECODE_FN alone is callable by tag.  A
     * malformed NULL handle never dereferences; a call tries to bind it and
     * fails with JR_ERR_BAD_TAG. */
    ADD_CASE("null-handle-bytecode-fn", bad_fn, true);
#undef ADD_CASE
    CHECK(n == 22);

    for (size_t i = 0; i < n; ++i) {
        JValue out = run_is_callable(s, cases[i].v);
        if (out.as.b != cases[i].want) {
            fprintf(stderr, "is-callable mismatch for %s: got %d want %d\n",
                    cases[i].name, (int)out.as.b, (int)cases[i].want);
            exit(1);
        }
        /* every value tag is accepted: never an error */
        CHECK(out.tag == JV_BOOL);
    }

    /* No allocation: running the opcode on each value leaves object_count
     * unchanged (the compiled probe function itself is built first). */
    {
        uint32_t code[3];
        JValue out = j_value_null();
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_IS_CALLABLE, 0);
        code[2] = cu(JO_RET, 0);
        JValue probe = keep(s, cfn(s, "no-alloc-probe", 0, 0, &clo, 1, code, 3));
        size_t before = j_gc_object_count(s);
        for (int r = 0; r < 20; ++r) {
            CHECK(j_vm_run(s, probe, NULL, 0, &out) == JR_OK);
            CHECK(out.tag == JV_BOOL && out.as.b == true);
        }
        CHECK(j_gc_object_count(s) == before);
    }

    /* GC stress: the tested closure and the probe function survive repeated
     * full collections triggered by other allocations. */
    {
        uint32_t code[3];
        JValue out = j_value_null();
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_IS_CALLABLE, 0);
        code[2] = cu(JO_RET, 0);
        JValue probe = keep(s, cfn(s, "stress-probe", 0, 0, &clo, 1, code, 3));
        JValue caps2 = keep(s, j_array_new(s));
        j_gc_set_stress(s, true);
        for (int r = 0; r < 60; ++r) {
            size_t mark = j_root_mark(s);
            JValue fresh = cmake_closure(s, fn0, caps2);
            j_root_push(s, &fresh);
            CHECK(run_is_callable(s, fresh).as.b == true);
            j_root_restore(s, mark);
            CHECK(run_is_callable(s, fn0).as.b == true);
            CHECK(run_is_callable(s, bm).as.b == true);
            CHECK(run_is_callable(s, item).as.b == false);
            CHECK(j_vm_run(s, probe, NULL, 0, &out) == JR_OK);
            CHECK(out.as.b == true);
        }
        j_gc_set_stress(s, false);
        j_gc_collect(s);
        CHECK(run_is_callable(s, clo).as.b == true);
    }

    j_rt_free(s);
    printf("is-callable exec: OK\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_validate();
    test_exec();
    printf("all JO_IS_CALLABLE native tests passed\n");
    return 0;
}
