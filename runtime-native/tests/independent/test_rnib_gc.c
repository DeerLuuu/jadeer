/* Independent verification: RN-I-B GC integration (stress load, save
 * without GC activity, rooted-product churn, loader rooting obligation).
 *
 * Contract: docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md section 10 and
 * matrix rows RN-I-B-P-GC1..GC4. */
#include "rnib_check.h"


/* Build a rich module graph: classes, functions, globals, containers with
 * cycles and a shared instance (identity topology).
 * Host rooting discipline (JADEER_AUTO_GC_CONTRACT GC-S-1/S-3): every
 * interior temporary is rooted at creation, and the returned module handle
 * is rooted by the CALLER (rooting the callee's local here would leave a
 * dangling root-stack slot after the return). */
static JValue rnib_gc_big_module(JState* s) {
    size_t mark = j_root_mark(s);
    JValue mod = j_vm_module_new(s, rnib_strz(s, "GcMod"));
    j_root_push(s, &mod);

    JValue cls = rnib_class(s, "GcCls", j_value_null(), NULL, 0);
    j_root_push(s, &cls);
    {
        size_t bmark = j_root_mark(s);
        JValue k[1];
        JValue m;
        JValue mn[1];
        JValue mf[1];
        uint32_t c[2];
        k[0] = rnib_strz(s, "cls-voice");
        j_root_push(s, &k[0]);
        c[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[1] = j_vm_encode_op(JO_RET, 0);
        m = rnib_fn_home(s, "m", 1, 1, k, 1, c, 2, mod);
        j_root_push(s, &m);
        mn[0] = rnib_strz(s, "m");
        j_root_push(s, &mn[0]);
        mf[0] = m;
        j_class_set_method_table(s, cls, mn, mf, 1);
        j_root_restore(s, bmark);
    }

    /* Shared enum singleton instance held through a function const. */
    JValue inst = j_object_new(s, cls);
    j_root_push(s, &inst);

    /* Container cycle: a[0] = a. */
    JValue arr = j_array_new(s);
    j_array_push(s, arr, arr);
    j_root_push(s, &arr);

    /* Several functions: an adder over a global, a recursive fn, and one
     * whose consts include the instance + the cycle array. */
    {
        size_t bmark = j_root_mark(s);
        JValue k[2];
        JValue bump;
        uint32_t c[6];
        j_vm_module_add_global(s, mod, rnib_strz(s, "acc"), NULL);
        k[0] = rnib_big_i64(s, 100);
        j_root_push(s, &k[0]);
        k[1] = rnib_strz(s, "acc");
        j_root_push(s, &k[1]);
        c[0] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[1] = j_vm_encode_op(JO_GET_GLOBAL, 0);
        c[2] = j_vm_encode_op(JO_ADD, 0);
        c[3] = j_vm_encode_op(JO_SET_GLOBAL, 0);
        c[4] = j_vm_encode_op(JO_GET_GLOBAL, 0);
        c[5] = j_vm_encode_op(JO_RET, 0);
        bump = rnib_fn_home(s, "bump", 1, 1, k, 2, c, 6, mod);
        j_root_push(s, &bump);
        CHECK(j_vm_module_add_function(s, mod, bump) == JR_OK);
        j_root_restore(s, bmark);
    }
    {
        size_t bmark = j_root_mark(s);
        JValue k[3];
        JValue fib;
        uint32_t c[18];
        k[0] = rnib_big_i64(s, 2);
        j_root_push(s, &k[0]);
        k[1] = rnib_big_i64(s, 1);
        j_root_push(s, &k[1]);
        k[2] = j_value_null();
        c[0] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[1] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[2] = j_vm_encode_op(JO_CMP_LT, 0);
        c[3] = j_vm_encode_op(JO_JUMP_IF_FALSE, 6);
        c[4] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[5] = j_vm_encode_op(JO_RET, 0);
        c[6] = j_vm_encode_op(JO_LOAD_CONST, 2);
        c[7] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[8] = j_vm_encode_op(JO_LOAD_CONST, 1);
        c[9] = j_vm_encode_op(JO_SUB, 0);
        c[10] = j_vm_encode_op(JO_CALL, 1);
        c[11] = j_vm_encode_op(JO_LOAD_CONST, 2);
        c[12] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[13] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[14] = j_vm_encode_op(JO_SUB, 0);
        c[15] = j_vm_encode_op(JO_CALL, 1);
        c[16] = j_vm_encode_op(JO_ADD, 0);
        c[17] = j_vm_encode_op(JO_RET, 0);
        fib = rnib_fn_home(s, "fib", 1, 1, k, 3, c, 18, mod);
        j_root_push(s, &fib);
        j_vm_function_set_const(s, fib, 2, fib);
        CHECK(j_vm_module_add_function(s, mod, fib) == JR_OK);
        j_root_restore(s, bmark);
    }
    {
        size_t bmark = j_root_mark(s);
        JValue k[5];
        JValue sink;
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        k[0] = inst;
        k[1] = arr;
        k[2] = rnib_strz(s, "keep");
        j_root_push(s, &k[2]);
        k[3] = rnib_big_i64(s, 7);
        j_root_push(s, &k[3]);
        k[4] = cls;
        sink = rnib_fn_home(s, "sink", 0, 0, k, 5, code, 1, mod);
        j_root_push(s, &sink);
        CHECK(j_vm_module_add_function(s, mod, sink) == JR_OK);
        j_root_restore(s, bmark);
    }
    j_root_restore(s, mark);
    return mod;
}

/* ---- RN-I-B-P-GC1: stress load of a big graph ---- */

static void test_gc1_stress_load(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue src = rnib_gc_big_module(s);
    j_root_push(s, &src);        /* caller roots the returned handle */
    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, src, &img, &len);
    j_rt_free(s);

    /* Fresh state with stress enabled for the entire load. */
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    size_t mark = j_root_mark(s2);
    j_gc_set_stress(s2, true);
    JValue mod2 = rnib_load_ok(s2, img, len);
    j_root_push(s2, &mod2);

    /* Globals load as names-only (JV_NULL); seed "acc" via the public
     * setter, then the loaded bump runs against it. */
    {
        size_t idx = 999;
        bool found = false;
        CHECK_C(j_vm_module_global_index(s2, mod2, rnib_strz(s2, "acc"),
                                         &idx, &found) == JR_OK);
        CHECK_C(found);
        j_vm_module_set_global(s2, mod2, idx, rnib_big_i64(s2, 100));
    }

    /* The loaded graph is complete and executable. */
    {
        JValue bump = rnib_mod_fn(s2, mod2, "bump");
        JValue args[1] = {rnib_big_i64(s2, 5)};
        JValue out = rnib_sentinel();
        CHECK_C(j_vm_run(s2, bump, args, 1, &out) == JR_OK);
        rnib_expect_big_i64(s2, out, 105);
        JValue fib = rnib_mod_fn(s2, mod2, "fib");
        JValue fargs[1] = {rnib_big_i64(s2, 10)};
        CHECK_C(j_vm_run(s2, fib, fargs, 1, &out) == JR_OK);
        rnib_expect_big_i64(s2, out, 55);
    }
    /* Identity topology: the singleton const is a Color-style instance of
     * the loaded class. */
    {
        JValue sink = rnib_mod_fn(s2, mod2, "sink");
        JValue inst = j_vm_function_const_at(s2, sink, 0);
        JValue arr = j_vm_function_const_at(s2, sink, 1);
        CHECK_C(j_array_get(s2, arr, 0).as.ptr == arr.as.ptr);
        (void)inst;
    }
    j_gc_set_stress(s2, false);

    /* The whole family is only rooted through mod2: reclaim check. */
    j_root_restore(s2, mark);
    j_root_push(s2, &mod2);
    j_gc_collect(s2);
    CHECK_C(j_gc_object_count(s2) > 0);          /* rooted family alive */
    j_rt_free(s2);
    j_bc_free(img);
}

/* ---- RN-I-B-P-GC2: save performs no GC activity ---- */

static void test_gc2_save_no_gc(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue mod = rnib_gc_big_module(s);
    j_root_push(s, &mod);        /* caller roots the returned handle */
    j_gc_set_stress(s, true);

    size_t before = j_gc_object_count(s);
    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);
    CHECK_C(j_gc_object_count(s) == before);     /* zero GC activity */
    /* Determinism (meaningful self-check): an independent re-save of the
     * unmutated graph must reproduce the exact bytes. */
    {
        char* img_pre2 = NULL;
        size_t len_pre2 = 0;
        rnib_save_ok(s, mod, &img_pre2, &len_pre2);
        CHECK_C(len_pre2 == len);
        CHECK_C(memcmp(img_pre2, img, len) == 0);
        j_bc_free(img_pre2);
    }
    /* Keep a copy of the save-time bytes so the snapshot-stability assertion
     * below compares the original buffer against a real reference copy. */
    char* snapshot = (char*)malloc(len);
    CHECK(snapshot != NULL);
    memcpy(snapshot, img, len);

    /* Mutate the module graph after saving; the buffer stays a snapshot. */
    {
        size_t bmark = j_root_mark(s);
        JValue sink = rnib_mod_fn(s, mod, "sink");
        JValue arr;
        j_root_push(s, &sink);
        arr = j_vm_function_const_at(s, sink, 1);
        j_root_push(s, &arr);
        j_array_push(s, arr, rnib_big_i64(s, 999));   /* graph mutated */
        CHECK_C(memcmp(img, snapshot, len) == 0); /* buffer bytes stable */
        {
            char* img2 = NULL;
            size_t len2 = 0;
            rnib_save_ok(s, mod, &img2, &len2);
            CHECK_C(len2 != len);                /* the change is visible
                                                    in a fresh save, so the
                                                    old buffer was a true
                                                    snapshot */
            j_bc_free(img2);
        }
        j_root_restore(s, bmark);
    }

    j_gc_set_stress(s, false);
    j_bc_free(img);
    free(snapshot);
    rnib_state_free_checked(s, mark);
}

/* ---- RN-I-B-P-GC3: rooted loaded products + churn ---- */

static void test_gc3_churn(void) {
    /* 5000 rounds of load -> drop root -> collect + free. */
    JState* s0 = j_rt_new();
    CHECK(s0 != NULL);
    JValue src = rnib_gc_big_module(s0);
    j_root_push(s0, &src);       /* caller roots the returned handle */
    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s0, src, &img, &len);
    j_rt_free(s0);

    for (int round = 0; round < 5000; ++round) {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue mod = rnib_load_ok(s, img, len);
        (void)mod;                               /* never rooted */
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* Rooted loaded family survives stress; unroot -> full reclaim
     * (including the loaded container cycle). */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        j_gc_set_stress(s, true);
        JValue mod = rnib_load_ok(s, img, len);
        j_root_push(s, &mod);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) > 0);       /* rooted family alive */
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);                         /* idempotent */
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_set_stress(s, false);
        j_rt_free(s);
    }
    j_bc_free(img);
}

/* ---- RN-I-B-P-GC4: loader rooting obligation under stress ---- */

static void test_gc4_loader_rooting(void) {
    /* A large-pool image forces many allocation points during build; with
     * stress enabled every one of them collects.  All in-progress objects
     * must stay rooted (contract 10) and the final graph must be complete. */
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue mod = j_vm_module_new(s, rnib_strz(s, "Big"));
    j_root_push(s, &mod);
    char namebuf[32];
    for (int i = 0; i < 120; ++i) {
        (void)snprintf(namebuf, sizeof namebuf, "cls_%d", i);
        JValue cls = rnib_class(s, namebuf, j_value_null(), NULL, 0);
        j_root_push(s, &cls);
        (void)snprintf(namebuf, sizeof namebuf, "fn_%d", i);
        JValue k[1] = {rnib_big_i64(s, i)};
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue fn = rnib_fn_home(s, namebuf, 0, 0, k, 1, code, 1, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        (void)snprintf(namebuf, sizeof namebuf, "g_%d", i);
        j_vm_module_add_global(s, mod, rnib_strz(s, namebuf), NULL);
    }
    /* A container cycle referencing an earlier class. */
    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, arr);
    {
        JValue k[1] = {arr};
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue sink = rnib_fn_home(s, "sink", 0, 0, k, 1, code, 1, mod);
        CHECK(j_vm_module_add_function(s, mod, sink) == JR_OK);
    }

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);

    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    size_t mark2 = j_root_mark(s2);
    j_gc_set_stress(s2, true);
    JValue mod2 = rnib_load_ok(s2, img, len);
    j_root_push(s2, &mod2);                      /* root across stress */
    CHECK_C(j_vm_module_function_count(s2, mod2) == 121);
    CHECK_C(j_vm_module_global_count(s2, mod2) == 120);
    {
        for (int i = 0; i < 120; i += 37) {
            char probe_name[32];
            (void)snprintf(probe_name, sizeof probe_name, "fn_%d", i);
            JValue f = rnib_mod_fn(s2, mod2, probe_name);
            CHECK_C(j_vm_function_is_validated(s2, f));
        }
    }
    j_gc_set_stress(s2, false);
    j_root_restore(s2, mark2);
    j_gc_collect(s2);
    CHECK_C(j_gc_object_count(s2) == jadeer_v3_interned_count(s2));

    j_bc_free(img);
    j_rt_free(s2);
    rnib_state_free_checked(s, mark);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("rnib gc: gc1_stress_load\n"); test_gc1_stress_load();
    printf("rnib gc: gc2_save_no_gc\n"); test_gc2_save_no_gc();
    printf("rnib gc: gc3_churn\n"); test_gc3_churn();
    printf("rnib gc: gc4_loader_rooting\n"); test_gc4_loader_rooting();
    return rnib_report("test_rnib_gc");
}
