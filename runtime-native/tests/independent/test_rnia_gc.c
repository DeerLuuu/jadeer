/* Independent verification: RN-I-A GC integration (stress across the new
 * opcode layer, roots for the appended metadata buffers, cycles through
 * bound methods and self-referential pools, destructor churn, buffer-root
 * coverage across stack growth).
 *
 * Contract: docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md section 10 and
 * matrix rows RN-I-A-P-GC1..GC5. */
#include "rnia_check.h"



/* Native variadic sink for the CALL_TUPLE growth test (GC5). */
static size_t g_sink_argc = 999;

static JResult cb_sink150(JState* s, const JValue* args, size_t argc,
                          JValue* out) {
    (void)s;
    (void)args;
    g_sink_argc = argc;
    *out = j_value_null();
    return JR_OK;
}

/* ---- RN-I-A-P-GC1: stress collection across the new opcode layer ---- */

static void test_gc1_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    /* Build the full graph under stress. Root discipline: every handle is
     * pushed onto the root stack BEFORE the next allocation happens (each
     * allocation collects under stress). */
    JValue fname = rnia_strz(s, "v");
    j_root_push(s, &fname);
    JValue fields[1] = {fname};
    JValue cls = j_class_new(s, rnia_strz(s, "G1Cls"), j_value_null(),
                             fields, 1);
    j_root_push(s, &cls);
    JValue sname = rnia_strz(s, "s");
    JValue statics[1];
    statics[0] = sname;
    j_class_set_static_table(s, cls, statics, 1);
    JValue mod = j_vm_module_new(s, rnia_strz(s, "g1mod"));
    j_root_push(s, &mod);
    JValue gname = rnia_strz(s, "g");
    j_vm_module_add_global(s, mod, gname, NULL);

    /* Method greet: read self.v and return it.  Under stress the const
     * temps must stay rooted across rnia_fn's own allocations. */
    JValue greet;
    {
        size_t gmark = j_root_mark(s);
        JValue mk[1];
        mk[0] = rnia_strz(s, "greet");
        j_root_push(s, &mk[0]);
        uint32_t c2[5];
        c2[0] = rnia_u(JO_LOAD_LOCAL, 0);        /* self */
        c2[1] = rnia_u(JO_GET_FIELD, 0);         /* v -> stack */
        c2[2] = rnia_u(JO_STORE_LOCAL, 1);
        c2[3] = rnia_u(JO_LOAD_LOCAL, 1);
        c2[4] = rnia_u(JO_RET, 0);
        greet = rnia_fn(s, "greet_m", 1, 2, mk, 1, c2, 5);
        j_root_restore(s, gmark);                /* drop stack-address roots */
    }
    j_root_push(s, &greet);
    JValue mname = rnia_strz(s, "greet");
    JValue names[1];
    names[0] = mname;
    JValue fns[1];
    fns[0] = greet;
    j_class_set_method_table(s, cls, names, fns, 1);
    /* Home-bound global writer. */
    JValue setter;
    {
        size_t smark = j_root_mark(s);
        JValue k[1];
        k[0] = rnia_big_i64(s, 21);
        j_root_push(s, &k[0]);
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_SET_GLOBAL, 0);
        code[2] = rnia_u(JO_GET_GLOBAL, 0);
        code[3] = rnia_u(JO_RET, 0);
        setter = rnia_fn(s, "g1set", 0, 0, k, 1, code, 4);
        j_root_restore(s, smark);
        j_vm_function_set_home(s, setter, mod);  /* no allocation */
    }
    j_root_push(s, &setter);

    /* Instance with a bigint field; run the method dispatch chain under
     * stress and keep object identity stable. */
    JValue inst = j_object_new(s, cls);
    j_root_push(s, &inst);
    JValue v100 = rnia_big_i64(s, 100);
    j_object_set(s, inst, 0, v100);
    void* inst_ptr = inst.as.ptr;

    {
        size_t cmark = j_root_mark(s);
        JValue k[2];
        k[0] = inst;
        k[1] = rnia_strz(s, "greet");
        j_root_push(s, &k[1]);                   /* k[0] = rooted inst */
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_CALL, 0);
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "g1call", 0, 0, k, 2, code, 4);
        j_root_restore(s, cmark);
        j_root_push(s, &fn);
        rnia_expect_big_i64(s, rnia_run0(s, fn), 100);
        CHECK_C(inst.as.ptr == inst_ptr);        /* identity stable */
    }

    /* Global write/read through the home-bound setter. */
    rnia_expect_big_i64(s, rnia_run0(s, setter), 21);
    rnia_expect_big_i64(s, j_vm_module_global_at(s, mod, 0), 21);

    /* VALUE_EQ and numeric opcodes under stress. */
    {
        JValue arr_a = j_array_new(s);
        j_root_push(s, &arr_a);
        JValue one = rnia_big_i64(s, 1);
        j_array_push(s, arr_a, one);
        JValue arr_b = j_array_new(s);
        j_root_push(s, &arr_b);
        j_array_push(s, arr_b, one);
        JValue k[3];
        k[0] = arr_a;
        k[1] = arr_b;
        size_t vkmark = j_root_mark(s);
        k[2] = rnia_big_i64(s, 6);
        j_root_push(s, &k[2]);                   /* root across rnia_fn */
        uint32_t code[9];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_VALUE_EQ, 0);        /* true */
        code[3] = rnia_u(JO_LOAD_CONST, 2);      /* 6 */
        code[4] = rnia_u(JO_LOAD_CONST, 2);
        code[5] = rnia_u(JO_MUL, 0);             /* 36 */
        code[6] = rnia_u(JO_NEW_TUPLE, 2);
        code[7] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "g1veq", 0, 0, k, 3, code, 8);
        j_root_restore(s, vkmark);
        j_root_push(s, &fn);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 2);
        rnia_expect_bool(j_tuple_get(s, out, 0), true);
        rnia_expect_big_i64(s, j_tuple_get(s, out, 1), 36);
    }

    j_gc_set_stress(s, false);
    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-GC2: roots cover the appended metadata buffers ---- */

static void test_gc2_roots(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* (a) Rooted module: globals and names survive. */
    {
        JValue mod = j_vm_module_new(s, rnia_strz(s, "roots_mod"));
        j_vm_module_add_global(s, mod, rnia_strz(s, "keep"), NULL);
        JValue payload = j_array_new(s);
        j_array_push(s, payload, rnia_big_i64(s, 5));
        j_vm_module_set_global(s, mod, 0, payload);
        j_root_push(s, &mod);                    /* the ONLY root */
        j_gc_collect(s);
        CHECK_C(j_vm_module_global_count(s, mod) == 1);
        size_t idx = 999;
        bool found = false;
        CHECK_C(j_vm_module_global_index(s, mod, rnia_strz(s, "keep"),
                                         &idx, &found) == JR_OK);
        CHECK_C(found && idx == 0);
        JValue g = j_vm_module_global_at(s, mod, 0);
        CHECK_C(g.tag == JV_ARRAY);
        CHECK_C(j_array_len(s, g) == 1);
        rnia_expect_big_i64(s, j_array_get(s, g, 0), 5);
        j_root_restore(s, mark);
    }

    /* (b) Rooted class: method table, static slots, trait names and the
     * interface table all survive. */
    {
        size_t m2 = j_root_mark(s);
        JValue cls = j_class_new(s, rnia_strz(s, "RootsCls"),
                                 j_value_null(), NULL, 0);
        JValue iface = j_class_new(s, rnia_strz(s, "RootsIf"),
                                   j_value_null(), NULL, 0);
        j_class_set_interface(s, iface);
        JValue ifaces[1] = {iface};
        j_class_set_interfaces(s, cls, ifaces, 1);
        JValue traits[1] = {rnia_strz(s, "RootTrait")};
        j_class_set_trait_names(s, cls, traits, 1);
        JValue statics[2] = {rnia_strz(s, "ra"), rnia_strz(s, "rb")};
        j_class_set_static_table(s, cls, statics, 2);
        JValue static_val = rnia_big(s, "12345678901234567890");
        j_class_set_static_value(s, cls, 0, static_val);
        JValue mk[1];
        mk[0] = rnia_strz(s, "alive");
        uint32_t mcode[2];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "roots_m", 1, 1, mk, 1, mcode, 2);
        JValue names[1] = {rnia_strz(s, "m")};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, cls, names, fns, 1);
        /* Static slot also holds a heap value (the bound fn). */
        j_class_set_static_value(s, cls, 1, mfn);

        j_root_push(s, &cls);                    /* the ONLY new root */
        j_gc_collect(s);
        /* Method table reachable and functional. */
        JValue hit = j_class_find_method(s, cls, rnia_strz(s, "m"));
        CHECK_C(hit.tag == JV_BYTECODE_FN);
        CHECK_C(hit.as.ptr == mfn.as.ptr);
        CHECK_C(j_class_find_method(s, cls, rnia_strz(s, "zzz")).tag ==
                JV_NULL);
        /* Static slots survive (scalar + heap value). */
        rnia_expect_big(s, j_class_static_at(s, cls, 0),
                        "12345678901234567890");
        CHECK_C(j_class_static_at(s, cls, 1).as.ptr == mfn.as.ptr);
        CHECK_C(j_class_static_count(s, cls) == 2);
        /* Trait names survive. */
        CHECK_C(j_class_implements(s, cls, iface));
        JValue probe = rnia_strz(s, "RootTrait");
        CHECK_C(j_string_equal(s, probe,
                               traits[0]));          /* trait buffer alive */
        (void)probe;
        /* Interface table survives. */
        CHECK_C(j_class_is_interface(s, iface));
        j_root_restore(s, m2);
    }

    /* (c) Rooted bound method: fn and receiver survive; the object is
     * still callable. */
    {
        size_t m3 = j_root_mark(s);
        JValue cls = j_class_new(s, rnia_strz(s, "BMRootCls"),
                                 j_value_null(), NULL, 0);
        JValue mk[1];
        mk[0] = rnia_strz(s, "BMRET");
        uint32_t mcode[2];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "bmroot_m", 1, 1, mk, 1, mcode, 2);
        JValue names[1] = {rnia_strz(s, "m")};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, cls, names, fns, 1);
        JValue inst = j_object_new(s, cls);

        /* Obtain a bound method through the VM (LOAD_METHOD). */
        JValue k[2];
        k[0] = inst;
        k[1] = names[0];
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_RET, 0);
        JValue getter = rnia_fn(s, "bmroot_get", 0, 0, k, 2, code, 3);
        JValue bm = rnia_run0(s, getter);
        CHECK_C(bm.tag == JV_OBJECT);
        CHECK_C(((JGcObject*)bm.as.ptr)->kind == (uint32_t)OBJ_METHOD);

        j_root_push(s, &bm);                     /* the ONLY new root */
        j_gc_collect(s);
        /* White-box: fn and receiver alive through the rooted handle. */
        const JBoundMethod* b = (const JBoundMethod*)bm.as.ptr;
        CHECK_C(b->fn.as.ptr == mfn.as.ptr);
        CHECK_C(b->receiver.as.ptr == inst.as.ptr);
        CHECK_C(((JGcObject*)inst.as.ptr)->kind == (uint32_t)OBJ_OBJECT);
        /* Black-box: the rooted bound method is still callable. */
        JValue k2[1];
        k2[0] = bm;
        uint32_t ccode[3];
        ccode[0] = rnia_u(JO_LOAD_CONST, 0);
        ccode[1] = rnia_u(JO_CALL, 0);
        ccode[2] = rnia_u(JO_RET, 0);
        JValue caller = rnia_fn(s, "bmroot_call", 0, 0, k2, 1, ccode, 3);
        JValue out = rnia_run0(s, caller);
        CHECK_C(strcmp(j_string_data(s, out), "BMRET") == 0);
        j_root_restore(s, m3);
    }

    /* Unroot: everything reclaims. */
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-I-A-P-GC3: cycles over the new object graph ---- */

static void test_gc3_cycles(void) {
    /* (a) instance <-> container cycle. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        JValue fields[1] = {rnia_strz(s, "f")};
        JValue cls = j_class_new(s, rnia_strz(s, "CycA"), j_value_null(),
                                 fields, 1);
        JValue inst = j_object_new(s, cls);
        JValue arr = j_array_new(s);
        j_array_push(s, arr, inst);              /* arr -> inst */
        j_object_set(s, inst, 0, arr);           /* inst.f -> arr */
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));      /* cycle reclaimed */
        j_gc_collect(s);                         /* idempotent */
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* (b) bytecode fn <-> own constant pool cycle. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        JValue dummy = rnia_big_i64(s, 1);
        JValue k[1] = {dummy};
        uint32_t code[1] = {rnia_u(JO_RET, 0)};
        JValue fn = rnia_fn(s, "selfref", 0, 0, k, 1, code, 1);
        j_vm_function_set_const(s, fn, 0, fn);   /* fn -> fn */
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* (c) bound-method.receiver <-> owning instance cycle. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        JValue fields[1] = {rnia_strz(s, "m")};
        JValue cls = j_class_new(s, rnia_strz(s, "CycC"), j_value_null(),
                                 fields, 1);
        JValue mk[1];
        mk[0] = rnia_strz(s, "CYC");
        uint32_t mcode[2];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "cyc_m", 1, 1, mk, 1, mcode, 2);
        JValue names[1] = {rnia_strz(s, "m")};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, cls, names, fns, 1);
        JValue inst = j_object_new(s, cls);
        /* inst.m = LOAD_METHOD(inst, "m") via a driver run. */
        JValue k[2];
        k[0] = inst;
        k[1] = names[0];
        uint32_t code2[8];
        code2[0] = rnia_u(JO_LOAD_CONST, 0);
        code2[1] = rnia_u(JO_LOAD_METHOD, 1);
        code2[2] = rnia_u(JO_STORE_LOCAL, 0);
        code2[3] = rnia_u(JO_LOAD_CONST, 0);     /* inst again */
        code2[4] = rnia_u(JO_LOAD_LOCAL, 0);     /* bm */
        code2[5] = rnia_u(JO_SET_FIELD, 0);      /* inst.m = bm */
        code2[6] = rnia_u(JO_RET, 0);
        JValue driver = rnia_fn(s, "cyc_link", 0, 1, k, 2, code2, 7);
        rnia_run0(s, driver);
        /* inst -> bm -> receiver(inst): rooted only via inst until now. */
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* (d) A rooted instance keeps its bound-method field alive. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        JValue fields[1] = {rnia_strz(s, "m")};
        JValue cls = j_class_new(s, rnia_strz(s, "CycD"), j_value_null(),
                                 fields, 1);
        JValue mk[1];
        mk[0] = rnia_strz(s, "KEEP");
        uint32_t mcode[2];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "cycd_m", 1, 1, mk, 1, mcode, 2);
        JValue names[1] = {rnia_strz(s, "m")};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, cls, names, fns, 1);
        JValue inst = j_object_new(s, cls);
        j_root_push(s, &inst);                   /* root only the inst */
        JValue k[2];
        k[0] = inst;
        k[1] = names[0];
        uint32_t code[7];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_STORE_LOCAL, 0);
        code[3] = rnia_u(JO_LOAD_CONST, 0);
        code[4] = rnia_u(JO_LOAD_LOCAL, 0);
        code[5] = rnia_u(JO_SET_FIELD, 0);
        code[6] = rnia_u(JO_RET, 0);
        JValue driver = rnia_fn(s, "cycd_link", 0, 1, k, 2, code, 7);
        rnia_run0(s, driver);
        /* driver/bm/cls-table are unreachable; only inst is rooted. */
        j_root_restore(s, mark);
        j_root_push(s, &inst);
        j_gc_collect(s);
        /* VM v3: cls name "CycD" and the shared canonical "m" (field and
         * method-table name collapse to one interned object) are GC roots;
         * the 6 non-interned objects remain: inst, cls, mfn, mfn name,
         * "KEEP" const, bm. */
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s) + 6);
        JValue bm = j_object_get(s, inst, 0);
        CHECK_C(bm.tag == JV_OBJECT);
        CHECK_C(((JGcObject*)bm.as.ptr)->kind == (uint32_t)OBJ_METHOD);
        const JBoundMethod* b = (const JBoundMethod*)bm.as.ptr;
        CHECK_C(b->fn.as.ptr == mfn.as.ptr);
        CHECK_C(b->receiver.as.ptr == inst.as.ptr);
        j_rt_free(s);
    }
}

/* ---- RN-I-A-P-GC4: destructor churn over the appended buffers ---- */

static void test_gc4_churn(void) {
    for (int round = 0; round < 5000; ++round) {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);

        /* Class with method table + statics + traits + interfaces. */
        JValue cls = j_class_new(s, rnia_strz(s, "ChurnCls"),
                                 j_value_null(), NULL, 0);
        JValue iface = j_class_new(s, rnia_strz(s, "ChurnIf"),
                                   j_value_null(), NULL, 0);
        j_class_set_interface(s, iface);
        JValue ifaces[1] = {iface};
        j_class_set_interfaces(s, cls, ifaces, 1);
        JValue traits[1] = {rnia_strz(s, "ChurnTrait")};
        j_class_set_trait_names(s, cls, traits, 1);
        JValue statics[1] = {rnia_strz(s, "cs")};
        j_class_set_static_table(s, cls, statics, 1);
        JValue mk[1];
        mk[0] = rnia_strz(s, "CHURN");
        uint32_t mcode[2];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "churn_m", 1, 1, mk, 1, mcode, 2);
        JValue names[1] = {rnia_strz(s, "m")};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, cls, names, fns, 1);
        j_class_set_static_value(s, cls, 0, rnia_big_i64(s, round));

        /* Module with a global. */
        JValue mod = j_vm_module_new(s, rnia_strz(s, "churnmod"));
        j_vm_module_add_global(s, mod, rnia_strz(s, "g"), NULL);
        j_vm_module_set_global(s, mod, 0, rnia_big_i64(s, round + 1));
        JValue setter;
        {
            JValue k[1];
            k[0] = rnia_big_i64(s, round + 2);
            uint32_t code[5];
            code[0] = rnia_u(JO_LOAD_CONST, 0);
            code[1] = rnia_u(JO_SET_GLOBAL, 0);
            code[2] = rnia_u(JO_GET_GLOBAL, 0);
            code[3] = rnia_u(JO_RET, 0);
            setter = rnia_fn(s, "churn_set", 0, 0, k, 1, code, 4);
            j_vm_function_set_home(s, setter, mod);
        }
        {
            JValue out = rnia_sentinel();
            CHECK_C(j_vm_run(s, setter, NULL, 0, &out) == JR_OK);
            rnia_expect_big_i64(s, out, round + 2);
        }

        /* Instance + bound method through LOAD_METHOD. */
        JValue inst = j_object_new(s, cls);
        JValue k[2];
        k[0] = inst;
        k[1] = names[0];
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_RET, 0);
        JValue getter = rnia_fn(s, "churn_get", 0, 0, k, 2, code, 3);
        JValue bm = rnia_run0(s, getter);
        CHECK_C(bm.tag == JV_OBJECT);

        /* Drop every root; everything must reclaim, then j_rt_free. */
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
}

/* ---- RN-I-A-P-GC5: buffer-root coverage across stack growth ---- */

static void test_gc5_buffer_roots(void) {
    /* (a) NEW_TUPLE over 200 operands forces the stack buffer to grow
     * under stress; every in-use slot must stay covered. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        j_gc_set_stress(s, true);
        JValue c0 = rnia_strz(s, "c0");
        j_root_push(s, &c0);                     /* root before next alloc */
        JValue c1 = rnia_big_i64(s, 111);
        j_root_push(s, &c1);
        JValue k[2] = {c0, c1};
        uint32_t code[404];
        for (int i = 0; i < 200; ++i) {
            code[i] = rnia_u(JO_LOAD_CONST, (uint32_t)(i % 2));
        }
        code[200] = rnia_u(JO_NEW_TUPLE, 200);
        code[201] = rnia_u(JO_LEN, 0);
        code[202] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "tuple200", 0, 0, k, 2, code, 203);
        j_root_push(s, &fn);
        rnia_expect_big_i64(s, rnia_run0(s, fn), 200);
        /* Content check: run again and inspect the tuple (the LEN unit is
         * replaced by RET so the tuple itself is returned). */
        uint32_t code2[202];
        memcpy(code2, code, 201 * sizeof(uint32_t));
        code2[201] = rnia_u(JO_RET, 0);
        JValue fn2 = rnia_fn(s, "tuple200b", 0, 0, k, 2, code2, 202);
        JValue tup = rnia_run0(s, fn2);
        CHECK_C(tup.tag == JV_TUPLE && j_tuple_len(s, tup) == 200);
        rnia_expect_same(j_tuple_get(s, tup, 0), c0);
        rnia_expect_same(j_tuple_get(s, tup, 1), c1);
        rnia_expect_same(j_tuple_get(s, tup, 199), c1);
        j_gc_set_stress(s, false);
        rnia_state_free(s, mark);
    }

    /* (b) CALL_TUPLE unpacking a 150-element tail grows the stack under
     * stress; the native callee observes all logical arguments. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);
        j_gc_set_stress(s, true);
        g_sink_argc = 999;
        JValue tail = j_array_new(s);
        j_root_push(s, &tail);
        for (int i = 0; i < 150; ++i) {
            j_array_push(s, tail, rnia_big_i64(s, i));
        }
        JValue callee;
        {
            /* Native variadic: records argc. */
            callee = j_function_new(s, rnia_strz(s, "sink"), 0, true,
                                    cb_sink150);
            CHECK_C(callee.tag == JV_FUNCTION);
        }
        j_root_push(s, &callee);
        JValue k[2] = {callee, tail};
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_CALL_TUPLE, 0);
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "ct150", 0, 0, k, 2, code, 4);
        j_root_push(s, &fn);
        rnia_expect_null(rnia_run0(s, fn));
        CHECK_C(g_sink_argc == 150);
        j_gc_set_stress(s, false);
        rnia_state_free(s, mark);
    }
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    printf("rnia gc: gc1_stress\n"); test_gc1_stress();
    printf("rnia gc: gc2_roots\n"); test_gc2_roots();
    printf("rnia gc: gc3_cycles\n"); test_gc3_cycles();
    printf("rnia gc: gc4_churn\n"); test_gc4_churn();
    printf("rnia gc: gc5_buffer_roots\n"); test_gc5_buffer_roots();
    return rnia_report("test_rnia_gc");
}
