/* Closures batch 6 native tests: JO_MAKE_CLOSURE (0x4C), JClosure and
 * OBJ_CLOSURE GC marking.
 *
 * Contract: docs/JADEER_CLOSURES_CONTRACT.md sections 6.1/6.2/6.5.
 * Covers: successful construction (captures present / zero captures / one
 * fresh object per evaluation), field layout (fn, captures), defensive
 * arity+capture-count check, bad tag / bad handle / bad operand failures
 * with zero leaks, validation of an unvalidated fn handle, GC marking of
 * fn + captures + cells under stress, closure cycles reclaimed, and the
 * v2 image roundtrip of a module containing MAKE_CLOSURE. */
#include "closure_test_helpers.h"

_Static_assert(JO_MAKE_CLOSURE == 0x4C && JO_IS_CALLABLE == 0x4B &&
                   JO_CALLABLE_ARITY == 0x4D && JO_BIND_METHOD == 0x4E,
               "closures batch 6 opcode values");
_Static_assert(OBJ_CLOSURE == 16 && OBJ_METHOD == 15,
               "OBJ_CLOSURE is appended after OBJ_METHOD");
_Static_assert(offsetof(JClosure, fn) == 24 &&
                   offsetof(JClosure, captures) == 40 &&
                   sizeof(JClosure) == 56,
               "JClosure layout on x64 (header, fn, captures)");

static JValue g_keep[512];
static size_t g_keep_n = 0;

static JValue keep(JState* s, JValue v) {
    CHECK(g_keep_n < sizeof(g_keep) / sizeof(g_keep[0]));
    g_keep[g_keep_n] = v;
    j_root_push(s, &g_keep[g_keep_n]);
    g_keep_n++;
    return v;
}

static JValue mk2(JState* s, const char* name, size_t arity, size_t local_count,
                  JValue fn, JValue caps, size_t code_kind) {
    /* Builder program: LOAD_CONST fn; LOAD_CONST caps; MAKE_CLOSURE; RET.
     * code_kind selects the constant order (0 = [fn, caps]). */
    JValue k[2];
    uint32_t code[4];
    JValue out = j_value_null();
    (void)code_kind;
    k[0] = fn;
    k[1] = caps;
    code[0] = cu(JO_LOAD_CONST, 0);
    code[1] = cu(JO_LOAD_CONST, 1);
    code[2] = cu(JO_MAKE_CLOSURE, 0);
    code[3] = cu(JO_RET, 0);
    JValue builder = cfn(s, name, arity, local_count, k, 2, code, 4);
    CHECK(j_vm_run(s, builder, NULL, 0, &out) == JR_OK);
    return out;
}

static JValue run_builder_expect(JState* s, const char* name, JValue fn,
                                 JValue caps, JResult want) {
    JValue k[2];
    uint32_t code[4];
    JValue out = j_value_null();
    k[0] = fn;
    k[1] = caps;
    code[0] = cu(JO_LOAD_CONST, 0);
    code[1] = cu(JO_LOAD_CONST, 1);
    code[2] = cu(JO_MAKE_CLOSURE, 0);
    code[3] = cu(JO_RET, 0);
    JValue builder = cfn(s, name, 0, 0, k, 2, code, 4);
    CHECK(j_vm_run(s, builder, NULL, 0, &out) == want);
    return out;
}

static void test_validate(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        uint32_t ok[2] = {cu(JO_MAKE_CLOSURE, 0), cu(JO_RET, 0)};
        JValue fn = cfn(s, "ok", 0, 0, NULL, 0, ok, 2);
        CHECK(j_vm_validate(s, fn) == JR_OK);
    }
    {
        uint32_t bad[2] = {cu(JO_MAKE_CLOSURE, 1), cu(JO_RET, 0)};
        JValue fn = cfn(s, "bad-operand", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    {
        /* empty code has no opcodes: validation is fine, only MAKE_CLOSURE
         * with an operand would be rejected */
        uint32_t bad[2] = {cu(JO_MAKE_CLOSURE, 0x00FFFFFFu), cu(JO_RET, 0)};
        JValue fn = cfn(s, "bad-operand-max", 0, 0, NULL, 0, bad, 2);
        CHECK(j_vm_validate(s, fn) == JR_ERR_BAD_ENCODING);
    }
    j_rt_free(s);
    printf("make-closure validation: OK\n");
}

static void test_exec_success(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    uint32_t lam_code[2];
    lam_code[0] = cu(JO_LOAD_LOCAL, 0);
    lam_code[1] = cu(JO_RET, 0);
    /* arity 1, local_count 3 = 1 param + 1 capture slot + 1 spare */
    JValue lam = keep(s, cfn(s, "main$lambda$0", 1, 3, NULL, 0, lam_code, 2));
    JValue cell = keep(s, j_array_new(s));
    j_array_push(s, cell, j_bigint_from_i64(s, 42));
    JValue caps = keep(s, j_array_new(s));
    j_array_push(s, caps, cell);

    size_t before = j_gc_object_count(s);
    JValue clo = keep(s, cmake_closure(s, lam, caps));
    /* exactly three new objects: the builder name + builder fn + closure */
    CHECK(j_gc_object_count(s) == before + 3);
    CHECK(clo.tag == JV_OBJECT && clo.as.ptr != NULL);
    {
        JClosure* cl = (JClosure*)clo.as.ptr;
        CHECK(((JGcObject*)cl)->kind == OBJ_CLOSURE);
        CHECK(cl->fn.tag == JV_BYTECODE_FN && cl->fn.as.ptr == lam.as.ptr);
        CHECK(cl->captures.tag == JV_ARRAY && cl->captures.as.ptr == caps.as.ptr);
        CHECK(j_array_len(s, cl->captures) == 1);
        CHECK(j_array_get(s, cl->captures, 0).as.ptr == cell.as.ptr);
        CHECK(j_value_equal(s, cl->fn, lam));
        CHECK(j_value_equal(s, cl->captures, caps));
        CHECK(j_vm_function_is_validated(s, cl->fn));
    }

    /* Zero captures is legal. */
    JValue caps0 = keep(s, j_array_new(s));
    JValue clo0 = keep(s, mk2(s, "zero-caps", 0, 0, lam, caps0, 0));
    CHECK(clo0.tag == JV_OBJECT && clo0.as.ptr != NULL);
    CHECK(((JGcObject*)clo0.as.ptr)->kind == OBJ_CLOSURE);
    CHECK(j_array_len(s, ((JClosure*)clo0.as.ptr)->captures) == 0);

    /* Every evaluation allocates a fresh closure object (no caching). */
    {
        JValue a = cmake_closure(s, lam, caps);
        JValue b = cmake_closure(s, lam, caps);
        CHECK(a.tag == JV_OBJECT && b.tag == JV_OBJECT);
        CHECK(a.as.ptr != b.as.ptr);
        bool eq = true;
        CHECK(j_lang_value_eq(s, a, b, 0, &eq) == JR_OK);
        CHECK(eq == false);
        /* the same closure handle equals itself by identity */
        CHECK(j_lang_value_eq(s, a, a, 0, &eq) == JR_OK);
        CHECK(eq == true);
    }

    /* Boundary: arity + caps.len == local_count is accepted; one more is
     * rejected with JR_ERR_BAD_TAG by the defensive check. */
    {
        JValue lam_exact = keep(s, cfn(s, "exact-budget", 1, 2, NULL, 0, lam_code, 2));
        JValue caps1 = keep(s, j_array_new(s));
        j_array_push(s, caps1, cell);
        JValue clo_exact = mk2(s, "exact-builder", 0, 0, lam_exact, caps1, 0);
        CHECK(clo_exact.tag == JV_OBJECT && clo_exact.as.ptr != NULL);
        CHECK(((JGcObject*)clo_exact.as.ptr)->kind == OBJ_CLOSURE);
    }
    {
        JValue lam_tight = keep(s, cfn(s, "tight-budget", 1, 1, NULL, 0, lam_code, 2));
        JValue caps1 = keep(s, j_array_new(s));
        j_array_push(s, caps1, cell);
        size_t n0 = j_gc_object_count(s);
        JValue out = run_builder_expect(s, "tight-builder", lam_tight, caps1,
                                        JR_ERR_BAD_TAG);
        CHECK(out.tag == JV_NULL);
        /* only the builder name string and builder fn were allocated; no
         * closure object leaked on the failing path. */
        CHECK(j_gc_object_count(s) == n0 + 2);
    }
    {
        /* arity 0 with 2 captures but local_count 2: fine; local_count 1
         * would overflow (arity 0 + 2 > 1). */
        uint32_t zcode[2];
        zcode[0] = cu(JO_LOAD_NULL, 0);
        zcode[1] = cu(JO_RET, 0);
        JValue lam0 = keep(s, cfn(s, "zero-arity", 0, 1, NULL, 0, zcode, 2));
        JValue caps2 = keep(s, j_array_new(s));
        j_array_push(s, caps2, cell);
        j_array_push(s, caps2, cell);
        CHECK(run_builder_expect(s, "overflow-builder", lam0, caps2,
                                 JR_ERR_BAD_TAG).tag == JV_NULL);
    }

    /* An unvalidated, valid fn is validated on the MAKE_CLOSURE path. */
    {
        uint32_t c2[2];
        JValue fnu;
        JValue k[2];
        uint32_t code[4];
        c2[0] = cu(JO_LOAD_NULL, 0);
        c2[1] = cu(JO_RET, 0);
        fnu = keep(s, cfn(s, "needs-validation", 0, 0, NULL, 0, c2, 2));
        CHECK(!j_vm_function_is_validated(s, fnu));
        k[0] = fnu;
        k[1] = caps0;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_LOAD_CONST, 1);
        code[2] = cu(JO_MAKE_CLOSURE, 0);
        code[3] = cu(JO_RET, 0);
        {
            JValue builder = keep(s, cfn(s, "validate-builder", 0, 0, k, 2, code, 4));
            CHECK(!j_vm_function_is_validated(s, fnu));
            JValue out = j_value_null();
            CHECK(j_vm_run(s, builder, NULL, 0, &out) == JR_OK);
            CHECK(out.tag == JV_OBJECT && out.as.ptr != NULL);
            CHECK(((JGcObject*)out.as.ptr)->kind == OBJ_CLOSURE);
            CHECK(j_vm_function_is_validated(s, fnu));
            CHECK(((JClosure*)out.as.ptr)->fn.as.ptr == fnu.as.ptr);
        }
    }

    /* A malformed (unvalidatable) fn is rejected with JR_ERR_BAD_ENCODING
     * before any closure object is allocated. */
    {
        uint32_t badcode[2];
        JValue badfn;
        JValue k[2];
        uint32_t code[4];
        badcode[0] = cu((JOp)0x4F, 0);
        badcode[1] = cu(JO_RET, 0);
        badfn = keep(s, cfn(s, "bad-code", 0, 0, NULL, 0, badcode, 2));
        k[0] = badfn;
        k[1] = caps0;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_LOAD_CONST, 1);
        code[2] = cu(JO_MAKE_CLOSURE, 0);
        code[3] = cu(JO_RET, 0);
        {
            JValue builder = keep(s, cfn(s, "bad-code-builder", 0, 0, k, 2, code, 4));
            JValue out = j_value_null();
            size_t n0 = j_gc_object_count(s);
            JVmErrorInfo info;
            CHECK(j_vm_run(s, builder, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
            CHECK(j_gc_object_count(s) == n0);
            CHECK(!j_vm_function_is_validated(s, badfn));
            j_vm_last_error(s, &info);
            CHECK(info.code == JR_ERR_BAD_ENCODING);
            CHECK(info.fn.as.ptr == builder.as.ptr);
            CHECK(info.ip == 2);
        }
    }

    j_rt_free(s);
    printf("make-closure exec success: OK\n");
}

static void test_bad_inputs(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    uint32_t lam_code[2];
    lam_code[0] = cu(JO_LOAD_LOCAL, 0);
    lam_code[1] = cu(JO_RET, 0);
    JValue lam = keep(s, cfn(s, "main$lambda$bad", 1, 2, NULL, 0, lam_code, 2));
    JValue caps = keep(s, j_array_new(s));
    JValue intv = keep(s, j_bigint_from_i64(s, 5));
    JValue str = keep(s, cstr(s, "caps"));
    JValue arr = keep(s, j_array_new(s));
    JValue cls = keep(s, j_class_new(s, cstr(s, "K"), j_value_null(), NULL, 0));
    JValue obj = keep(s, j_object_new(s, cls));

    /* fn tag / handle failures -> JR_ERR_BAD_TAG, nothing allocated. */
    {
        JValue notfns[7];
        size_t nf = 0;
        notfns[nf++] = j_value_null();
        notfns[nf++] = j_value_bool(true);
        notfns[nf++] = intv;
        notfns[nf++] = str;
        notfns[nf++] = arr;
        notfns[nf++] = obj;
        notfns[nf++] = cstr(s, "not-a-fn");
        for (size_t i = 0; i < nf; ++i) {
            size_t n0 = j_gc_object_count(s);
            JValue out = run_builder_expect(s, "bad-fn-tag", notfns[i], caps,
                                            JR_ERR_BAD_TAG);
            CHECK(out.tag == JV_NULL);
            /* + the builder name string and builder fn only */
            CHECK(j_gc_object_count(s) == n0 + 2);
        }
    }
    {
        /* JV_BYTECODE_FN tag with NULL pointer, and a wrong-kind object
         * pointer carrying the bytecode tag. */
        JValue bad_null;
        JValue bad_kind;
        bad_null.tag = JV_BYTECODE_FN;
        bad_null.as.ptr = NULL;
        bad_kind = arr;
        bad_kind.tag = JV_BYTECODE_FN;
        CHECK(run_builder_expect(s, "bad-fn-null", bad_null, caps,
                                 JR_ERR_BAD_TAG).tag == JV_NULL);
        CHECK(run_builder_expect(s, "bad-fn-kind", bad_kind, caps,
                                 JR_ERR_BAD_TAG).tag == JV_NULL);
        /* the probe must not have corrupted the array itself */
        CHECK(arr.tag == JV_ARRAY && j_array_len(s, arr) == 0);
    }
    /* caps tag failures -> JR_ERR_BAD_TAG. */
    {
        JValue notarrays[6];
        size_t nc = 0;
        notarrays[nc++] = j_value_null();
        notarrays[nc++] = j_value_bool(false);
        notarrays[nc++] = intv;
        notarrays[nc++] = str;
        notarrays[nc++] = obj;
        notarrays[nc++] = lam; /* a bytecode function is not an array */
        for (size_t i = 0; i < nc; ++i) {
            JValue out = run_builder_expect(s, "bad-caps-tag", lam, notarrays[i],
                                            JR_ERR_BAD_TAG);
            CHECK(out.tag == JV_NULL);
        }
        JValue bad_arr;
        bad_arr.tag = JV_ARRAY;
        bad_arr.as.ptr = NULL;
        CHECK(run_builder_expect(s, "bad-caps-null", lam, bad_arr,
                                 JR_ERR_BAD_TAG).tag == JV_NULL);
    }
    /* operand != 0 is refused by validation before execution. */
    {
        JValue k[2];
        uint32_t code[4];
        JValue out = j_value_null();
        k[0] = lam;
        k[1] = caps;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_LOAD_CONST, 1);
        code[2] = cu(JO_MAKE_CLOSURE, 1);
        code[3] = cu(JO_RET, 0);
        JValue fn = cfn(s, "make-bad-operand", 0, 0, k, 2, code, 4);
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_BAD_ENCODING);
    }
    /* Stack underflow: MAKE_CLOSURE needs two operands. */
    {
        uint32_t code[2] = {cu(JO_MAKE_CLOSURE, 0), cu(JO_RET, 0)};
        JValue fn = cfn(s, "make-underflow", 0, 0, NULL, 0, code, 2);
        JValue out = j_value_null();
        CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
    }

    j_rt_free(s);
    printf("make-closure bad inputs: OK\n");
}

static void test_gc_marking(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    /* Lambda fn whose constants hold a string payload, so marking of
     * fn -> constants can be observed. */
    uint32_t lam_code[2];
    JValue payload = keep(s, cstr(s, "payload-string"));
    JValue k1[1];
    JValue lam;
    lam_code[0] = cu(JO_LOAD_CONST, 0);
    lam_code[1] = cu(JO_RET, 0);
    k1[0] = payload;
    lam = keep(s, cfn(s, "main$lambda$gc", 1, 3, k1, 1, lam_code, 2));
    JValue cell = keep(s, j_array_new(s));
    j_array_push(s, cell, payload);
    JValue caps = keep(s, j_array_new(s));
    j_array_push(s, caps, cell);
    JValue clo = keep(s, cmake_closure(s, lam, caps));

    /* Under stress every allocation collects first; the closure (rooted via
     * keep) must keep its fn, constants, captures array and cell alive. */
    j_gc_set_stress(s, true);
    for (int i = 0; i < 40; ++i) {
        JValue junk = j_bigint_from_i64(s, (int64_t)i);
        (void)junk;
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);
    {
        JClosure* cl = (JClosure*)clo.as.ptr;
        CHECK(((JGcObject*)cl)->kind == OBJ_CLOSURE);
        CHECK(cl->fn.tag == JV_BYTECODE_FN && cl->fn.as.ptr == lam.as.ptr);
        CHECK(cl->captures.tag == JV_ARRAY && cl->captures.as.ptr == caps.as.ptr);
        CHECK(j_array_len(s, caps) == 1);
        JValue c0 = j_array_get(s, caps, 0);
        CHECK(c0.tag == JV_ARRAY && c0.as.ptr == cell.as.ptr);
        JValue p = j_array_get(s, cell, 0);
        CHECK(p.tag == JV_STRING && p.as.ptr == payload.as.ptr);
        CHECK(j_string_len(s, p) == strlen("payload-string"));
        CHECK(memcmp(j_string_data(s, p), "payload-string",
                     strlen("payload-string")) == 0);
    }

    j_rt_free(s);
    printf("make-closure GC marking: OK\n");
}

static void test_gc_cycle_reclaimed(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    /* Baseline: nothing allocated yet. */
    size_t base = j_gc_object_count(s);
    CHECK(base == 0);
    size_t mark = j_root_mark(s);

    /* Build: closure -> fn -> name/constants; closure -> captures array ->
     * cell (single-element Array) -> closure.  All of it is a closed cycle
     * reachable only from the root pushed for the building phase. */
    uint32_t lam_code[2];
    lam_code[0] = cu(JO_LOAD_NULL, 0);
    lam_code[1] = cu(JO_RET, 0);
    JValue lam = cfn(s, "cycle$lambda$0", 0, 1, NULL, 0, lam_code, 2);
    j_root_push(s, &lam);
    JValue cell = j_array_new(s);
    j_root_push(s, &cell);
    JValue caps = j_array_new(s);
    j_root_push(s, &caps);
    j_array_push(s, caps, cell);
    JValue clo = cmake_closure(s, lam, caps);
    /* store the closure into its own capture cell: the cycle is closed. */
    j_array_push(s, cell, clo);
    CHECK(j_gc_object_count(s) > base);

    /* Drop every root: only the closed cycle remains, so a full collection
     * must reclaim all of its objects. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == base);

    j_rt_free(s);
    printf("make-closure GC cycle reclaimed: OK\n");
}

static void test_image_roundtrip(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    JValue mod = keep(s, j_vm_module_new(s, cstr(s, "mkgc-mod")));
    uint32_t lam_code[3];
    lam_code[0] = cu(JO_LOAD_LOCAL, 0);
    lam_code[1] = cu(JO_LOAD_CONST, 0);
    lam_code[2] = cu(JO_RET, 0);
    JValue k[1];
    k[0] = j_value_null();
    /* lambda: arity 1, local_count 2 = 1 param + 1 capture */
    JValue lam = keep(s, cfn(s, "mkgc-mod$lambda$0", 1, 2, k, 1, lam_code, 3));
    j_vm_function_set_home(s, lam, mod);
    CHECK(j_vm_module_add_function(s, mod, lam) == JR_OK);

    JValue cell = keep(s, j_array_new(s));
    j_array_push(s, cell, j_bigint_from_i64(s, 7));
    JValue caps = keep(s, j_array_new(s));
    j_array_push(s, caps, cell);
    {
        JValue bfn_k[2];
        uint32_t bcode[4];
        bfn_k[0] = lam;
        bfn_k[1] = caps;
        bcode[0] = cu(JO_LOAD_CONST, 0);
        bcode[1] = cu(JO_LOAD_CONST, 1);
        bcode[2] = cu(JO_MAKE_CLOSURE, 0);
        bcode[3] = cu(JO_RET, 0);
        JValue mkfnv = keep(s, cfn(s, "mkgc-mod$make", 0, 0, bfn_k, 2, bcode, 4));
        j_vm_function_set_home(s, mkfnv, mod);
        CHECK(j_vm_module_add_function(s, mod, mkfnv) == JR_OK);
    }

    char* bytes = NULL;
    size_t len = 0;
    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
    CHECK(bytes != NULL && len > 40);
    JValue loaded = j_value_null();
    CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
    JValue lfn = j_vm_module_function_at(s, loaded, 1);
    CHECK(j_vm_validate(s, lfn) == JR_OK);
    {
        JValue out = j_value_null();
        CHECK(j_vm_run(s, lfn, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr != NULL);
        CHECK(((JGcObject*)out.as.ptr)->kind == OBJ_CLOSURE);
        CHECK(((JClosure*)out.as.ptr)->fn.tag == JV_BYTECODE_FN);
        CHECK(((JClosure*)out.as.ptr)->captures.tag == JV_ARRAY);
    }
    j_bc_free(bytes);
    j_rt_free(s);
    printf("make-closure v2 image roundtrip: OK\n");
}

/* OBJ_CLOSURE is a runtime-only object: a graph that tries to serialize one
 * (even indirectly through an array constant) is JR_ERR_UNSERIALIZABLE. */
static void test_unserializable(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    JValue mod = keep(s, j_vm_module_new(s, cstr(s, "mkgc-uns")));
    uint32_t lc[2];
    JValue lam;
    JValue caps;
    JValue clo;
    JValue k[1];
    uint32_t mc[2];
    JValue mainfn;
    char* bytes = NULL;
    size_t len = 0;

    lc[0] = cu(JO_LOAD_NULL, 0);
    lc[1] = cu(JO_RET, 0);
    lam = keep(s, cfn(s, "mkgc-uns$lambda$0", 0, 0, NULL, 0, lc, 2));
    j_vm_function_set_home(s, lam, mod);
    caps = keep(s, j_array_new(s));
    clo = keep(s, cmake_closure(s, lam, caps));
    k[0] = clo;
    mc[0] = cu(JO_LOAD_CONST, 0);
    mc[1] = cu(JO_RET, 0);
    mainfn = keep(s, cfn(s, "main", 0, 0, k, 1, mc, 2));
    j_vm_function_set_home(s, mainfn, mod);
    CHECK(j_vm_module_add_function(s, mod, mainfn) == JR_OK);
    CHECK(j_bc_save(s, mod, &bytes, &len) == JR_ERR_UNSERIALIZABLE);
    CHECK(bytes == NULL && len == 0);

    /* Indirectly: an array constant holding the closure. */
    {
        JValue arr = keep(s, j_array_new(s));
        JValue k2[1];
        JValue mf;
        j_array_push(s, arr, clo);
        k2[0] = arr;
        mf = keep(s, cfn(s, "main-arr", 0, 0, k2, 1, mc, 2));
        j_vm_function_set_home(s, mf, mod);
        CHECK(j_vm_module_add_function(s, mod, mf) == JR_OK);
        bytes = NULL;
        len = 0;
        CHECK(j_bc_save(s, mod, &bytes, &len) == JR_ERR_UNSERIALIZABLE);
        CHECK(bytes == NULL && len == 0);
    }

    j_rt_free(s);
    printf("make-closure unserializable: OK\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_validate();
    test_exec_success();
    test_bad_inputs();
    test_gc_marking();
    test_gc_cycle_reclaimed();
    test_image_roundtrip();
    test_unserializable();
    printf("all JO_MAKE_CLOSURE native tests passed\n");
    return 0;
}
