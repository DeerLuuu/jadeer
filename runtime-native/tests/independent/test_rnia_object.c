/* Independent verification: RN-I-A object/class opcodes and metadata
 * (NEW_OBJECT/GET/SET_FIELD/IS_KIND/HAS_TRAIT/GET/SET_STATIC, class
 * method/static/trait/interface tables, enum-by-constant-pool strategy,
 * frozen layouts, setter abort classes).
 *
 * Contract: docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md sections 1.4/5/10
 * and matrix rows RN-I-A-P-09..16 / RN-I-A-N-06..09. Abort-class setter
 * violations (N-09) are exercised in child processes via argv modes. */
#include "rnia_check.h"

/* Trivial native for method-table placeholder entries. */
static JResult obj_null_cb(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_null();
    return JR_OK;
}

/* ---- RN-I-A-P-09: NEW_OBJECT fields, inherited prefix slots ---- */

static void test_p09_new_object_fields(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fx = rnia_strz(s, "x");
    JValue fy = rnia_strz(s, "y");
    JValue fz = rnia_strz(s, "z");
    JValue own_b[2] = {fx, fy};
    JValue own_d[1] = {fz};
    JValue base = j_class_new(s, rnia_strz(s, "Base"), j_value_null(),
                              own_b, 2);
    JValue dcls = j_class_new(s, rnia_strz(s, "Derived"), base, own_d, 1);
    j_root_push(s, &base);
    j_root_push(s, &dcls);

    /* Fresh instance: all fields JV_NULL (own and inherited slots). */
    {
        JValue k[1];
        k[0] = dcls;
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_NEW_OBJECT, 0);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "fresh", 0, 0, k, 1, code, 3);
        JValue obj = rnia_run0(s, fn);
        CHECK_C(obj.tag == JV_OBJECT);
        CHECK_C(((JGcObject*)obj.as.ptr)->kind == (uint32_t)OBJ_OBJECT);
        CHECK_C(j_object_field_count(s, obj) == 3);
        CHECK_C(j_object_class(s, obj).as.ptr == dcls.as.ptr);
        for (size_t i = 0; i < 3; ++i) {
            rnia_expect_null(j_object_get(s, obj, i));
        }
    }

    /* Full read/write over inherited prefix slots (0,1) and own slot (2);
     * reference semantics via two handles of the same instance. */
    {
        JValue hi = rnia_strz(s, "hi");
        JValue k[4];
        k[0] = dcls;
        k[1] = hi;
        k[2] = rnia_big_i64(s, 42);
        k[3] = rnia_big(s, "123456789012345678901234567890");
        j_root_push(s, &hi);
        uint32_t code[14];
        code[0] = rnia_u(JO_LOAD_CONST, 0);      /* cls */
        code[1] = rnia_u(JO_NEW_OBJECT, 0);
        code[2] = rnia_u(JO_STORE_LOCAL, 0);     /* handle 1 */
        code[3] = rnia_u(JO_LOAD_LOCAL, 0);      /* handle 2 (same) */
        code[4] = rnia_u(JO_LOAD_CONST, 1);      /* "hi" */
        code[5] = rnia_u(JO_SET_FIELD, 2);       /* own slot via handle 2 */
        code[6] = rnia_u(JO_LOAD_LOCAL, 0);      /* handle 1 */
        code[7] = rnia_u(JO_LOAD_CONST, 2);
        code[8] = rnia_u(JO_SET_FIELD, 0);       /* inherited x */
        code[9] = rnia_u(JO_LOAD_LOCAL, 0);
        code[10] = rnia_u(JO_LOAD_CONST, 3);
        code[11] = rnia_u(JO_SET_FIELD, 1);      /* inherited y */
        code[12] = rnia_u(JO_LOAD_LOCAL, 0);     /* reload the instance */
        code[13] = rnia_u(JO_RET, 0);            /* return the object */
        JValue fn = rnia_fn(s, "mkfields", 0, 1, k, 4, code, 14);
        JValue obj = rnia_run0(s, fn);
        CHECK_C(j_object_field_count(s, obj) == 3);
        rnia_expect_big_i64(s, j_object_get(s, obj, 0), 42);
        CHECK_C(j_object_get(s, obj, 1).as.ptr == k[3].as.ptr);
        CHECK_C(j_object_get(s, obj, 2).as.ptr == hi.as.ptr);
    }

    /* Class handle roundtrip: NEW_OBJECT then the class of the instance is
     * the very const-pool handle. */
    {
        JValue k[1];
        k[0] = dcls;
        uint32_t code[6];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_NEW_OBJECT, 0);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "roundtrip", 0, 0, k, 1, code, 3);
        JValue obj = rnia_run0(s, fn);
        CHECK_C(j_object_class(s, obj).as.ptr == dcls.as.ptr);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-10: handwritten full construction flow via _init ---- */

static void test_p10_construction_flow(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fxa = rnia_strz(s, "x");
    JValue fya = rnia_strz(s, "y");
    JValue fields[2] = {fxa, fya};
    JValue cls = j_class_new(s, rnia_strz(s, "Point"), j_value_null(),
                             fields, 2);
    j_root_push(s, &cls);

    /* _init(self, x, y): fields set in initializer order, returns self.
     * The constructor is plain frontend bytecode: the VM has no constructor
     * concept (contract 5.3). */
    {
        uint32_t init_code[8];
        init_code[0] = rnia_u(JO_LOAD_LOCAL, 0); /* self */
        init_code[1] = rnia_u(JO_LOAD_LOCAL, 1); /* x */
        init_code[2] = rnia_u(JO_SET_FIELD, 0);
        init_code[3] = rnia_u(JO_LOAD_LOCAL, 0);
        init_code[4] = rnia_u(JO_LOAD_LOCAL, 2); /* y */
        init_code[5] = rnia_u(JO_SET_FIELD, 1);
        init_code[6] = rnia_u(JO_LOAD_LOCAL, 0);
        init_code[7] = rnia_u(JO_RET, 0);
        JValue initfn = rnia_fn(s, "_init", 3, 3, NULL, 0, init_code, 8);
        JValue mname = rnia_strz(s, "_init");
        JValue mnames[1] = {mname};
        JValue mfns[1] = {initfn};
        j_class_set_method_table(s, cls, mnames, mfns, 1);
    }

    /* Driver: NEW_OBJECT, run the initializer sequence, call _init through
     * LOAD_METHOD (receiver lands in local slot 0), return the instance. */
    JValue xv = rnia_big_i64(s, 11);
    JValue yv = rnia_big(s, "99999999999999999999");
    j_root_push(s, &xv);
    j_root_push(s, &yv);
    uint32_t code[11];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_NEW_OBJECT, 0);
    code[2] = rnia_u(JO_STORE_LOCAL, 0);
    /* Frozen call layout: the callee (bound method) is pushed first, the
     * declared arguments follow (contract 6.3). */
    code[3] = rnia_u(JO_LOAD_LOCAL, 0);          /* receiver, first */
    code[4] = rnia_u(JO_LOAD_METHOD, 3);         /* "_init" -> [bm] */
    code[5] = rnia_u(JO_LOAD_CONST, 1);          /* x */
    code[6] = rnia_u(JO_LOAD_CONST, 2);          /* y */
    code[7] = rnia_u(JO_CALL, 2);
    code[8] = rnia_u(JO_STORE_LOCAL, 0);
    code[9] = rnia_u(JO_LOAD_LOCAL, 0);
    code[10] = rnia_u(JO_RET, 0);
    /* The LOAD_METHOD operand must reference the method-name const; use a
     * dedicated pool with the name at slot 3. */
    JValue k2[4];
    k2[0] = cls;
    k2[1] = xv;
    k2[2] = yv;
    k2[3] = rnia_strz(s, "_init");
    JValue fn = rnia_fn(s, "makePoint", 0, 1, k2, 4, code, 11);
    JValue obj = rnia_run0(s, fn);
    CHECK_C(j_object_class(s, obj).as.ptr == cls.as.ptr);
    CHECK_C(j_object_get(s, obj, 0).as.ptr == xv.as.ptr);
    CHECK_C(j_object_get(s, obj, 1).as.ptr == yv.as.ptr);

    /* A second run produces a distinct, fully initialized instance. */
    JValue obj2 = rnia_run0(s, fn);
    CHECK_C(obj2.as.ptr != obj.as.ptr);
    CHECK_C(j_object_get(s, obj2, 0).as.ptr == xv.as.ptr);

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-11: static fields, owner resolution, isolation ---- */

static void test_p11_statics(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue sc = rnia_strz(s, "count");
    JValue st = rnia_strz(s, "tag");
    JValue sf = rnia_strz(s, "flag");
    JValue sv = rnia_strz(s, "v");
    JValue base_statics[2] = {sc, st};
    JValue base = j_class_new(s, rnia_strz(s, "StatBase"), j_value_null(),
                              NULL, 0);
    j_class_set_static_table(s, base, base_statics, 2);
    JValue der_statics[1] = {sf};
    JValue der = j_class_new(s, rnia_strz(s, "StatDerived"), base, NULL, 0);
    j_class_set_static_table(s, der, der_statics, 1);
    JValue other = j_class_new(s, rnia_strz(s, "StatOther"), j_value_null(),
                               NULL, 0);
    JValue other_statics[1] = {sv};
    j_class_set_static_table(s, other, other_statics, 1);
    j_root_push(s, &base);
    j_root_push(s, &der);
    j_root_push(s, &other);

    /* API-level: own static count, initial values, accessor roundtrip. */
    CHECK_C(j_class_static_count(s, base) == 2);
    CHECK_C(j_class_static_count(s, der) == 1);
    rnia_expect_null(j_class_static_at(s, base, 0));
    j_class_set_static_value(s, base, 0, rnia_big_i64(s, 5));
    rnia_expect_big_i64(s, j_class_static_at(s, base, 0), 5);
    j_class_set_static_value(s, base, 0, j_value_null());

    /* VM GET/SET_STATIC roundtrip through the const-pool class handle. */
    {
        JValue k[3];
        k[0] = base;
        k[1] = rnia_big_i64(s, 7);
        k[2] = rnia_strz(s, "T");
        uint32_t code[10];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_SET_STATIC, 0);      /* count = 7 */
        code[3] = rnia_u(JO_LOAD_CONST, 0);
        code[4] = rnia_u(JO_LOAD_CONST, 2);
        code[5] = rnia_u(JO_SET_STATIC, 1);      /* tag = "T" */
        code[6] = rnia_u(JO_LOAD_CONST, 0);
        code[7] = rnia_u(JO_GET_STATIC, 0);      /* -> 7 */
        code[8] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "statrw", 0, 0, k, 3, code, 9);
        rnia_expect_big_i64(s, rnia_run0(s, fn), 7);
        rnia_expect_big_i64(s, j_class_static_at(s, base, 0), 7);
        /* Statics persist across runs (class-level storage). */
        uint32_t gcode[3];
        gcode[0] = rnia_u(JO_LOAD_CONST, 0);
        gcode[1] = rnia_u(JO_GET_STATIC, 0);
        gcode[2] = rnia_u(JO_RET, 0);
        JValue fg = rnia_fn(s, "statg", 0, 0, k, 3, gcode, 3);
        rnia_expect_big_i64(s, rnia_run0(s, fg), 7);
        CHECK_C(j_class_static_at(s, base, 1).as.ptr == k[2].as.ptr);
        j_class_set_static_value(s, base, 0, j_value_null());
        j_class_set_static_value(s, base, 1, j_value_null());
    }

    /* Owner resolution: the derived-class name resolves along the base
     * chain to (owner=Base, slot 0); reading/writing goes through the
     * declaring class handle (no prefix layout for statics). */
    {
        JValue owner = j_value_null();
        size_t slot = 999;
        bool found = false;
        CHECK_C(j_class_static_index(s, der, sc, &owner, &slot, &found) ==
                JR_OK);
        CHECK_C(found);
        CHECK_C(owner.as.ptr == base.as.ptr);
        CHECK_C(slot == 0);
        /* Subclass name lookup for an own name hits the derived class. */
        CHECK_C(j_class_static_index(s, der, sf, &owner, &slot, &found) ==
                JR_OK);
        CHECK_C(found && owner.as.ptr == der.as.ptr && slot == 0);
        /* Non-string name -> JR_ERR_BAD_TAG with zero side effects. */
        JValue o2 = rnia_sentinel();
        size_t sl2 = 12345;
        bool f2 = true;
        CHECK_C(j_class_static_index(s, der, j_value_float(3.5), &o2, &sl2,
                                     &f2) == JR_ERR_BAD_TAG);
        CHECK_C(f2);                             /* untouched: still true */
        rnia_untouched(o2);
        CHECK_C(sl2 == 12345);

        /* Bytecode: the inherited static is read through the owner class
         * handle (Base const), proving the frontend owner channel; the
         * derived class's own slot 0 ("flag") is separate storage. */
        JValue k[3];
        k[0] = der;
        k[1] = base;
        k[2] = rnia_big_i64(s, 99);
        uint32_t code3[11];
        code3[0] = rnia_u(JO_LOAD_CONST, 0);     /* der */
        code3[1] = rnia_u(JO_GET_STATIC, 0);     /* der.flag -> null */
        code3[2] = rnia_u(JO_STORE_LOCAL, 0);
        code3[3] = rnia_u(JO_LOAD_CONST, 1);     /* base (owner) */
        code3[4] = rnia_u(JO_LOAD_CONST, 2);
        code3[5] = rnia_u(JO_SET_STATIC, 0);     /* base.count = 99 */
        code3[6] = rnia_u(JO_LOAD_CONST, 1);
        code3[7] = rnia_u(JO_GET_STATIC, 0);     /* -> 99 */
        code3[8] = rnia_u(JO_LOAD_LOCAL, 0);
        code3[9] = rnia_u(JO_NEW_TUPLE, 2);      /* (99, flag_null) */
        code3[10] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "statowner", 0, 1, k, 3, code3, 11);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 2);
        rnia_expect_big_i64(s, j_tuple_get(s, out, 0), 99);
        rnia_expect_null(j_tuple_get(s, out, 1));
        CHECK_C(j_class_static_at(s, base, 0).as.ptr == k[2].as.ptr);
        j_class_set_static_value(s, base, 0, j_value_null());
    }

    /* Two classes with same-named own statics are isolated. */
    {
        JValue k[3];
        k[0] = base;
        k[1] = other;
        k[2] = rnia_big_i64(s, 5);
        uint32_t code[9];
        code[0] = rnia_u(JO_LOAD_CONST, 1);      /* other */
        code[1] = rnia_u(JO_LOAD_CONST, 2);
        code[2] = rnia_u(JO_SET_STATIC, 0);      /* other.v = 5 */
        code[3] = rnia_u(JO_LOAD_CONST, 1);
        code[4] = rnia_u(JO_GET_STATIC, 0);      /* other.v -> 5 */
        code[5] = rnia_u(JO_LOAD_CONST, 0);
        code[6] = rnia_u(JO_GET_STATIC, 1);      /* base.tag -> null */
        code[7] = rnia_u(JO_NEW_TUPLE, 2);
        code[8] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "statiso", 0, 0, k, 3, code, 9);
        JValue out = rnia_run0(s, fn);
        rnia_expect_big_i64(s, j_tuple_get(s, out, 0), 5);
        rnia_expect_null(j_tuple_get(s, out, 1));
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-12: IS_KIND matrix (classes, interfaces, wildcard) ---- */

static void test_p12_is_kind(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue grand = j_class_new(s, rnia_strz(s, "KGrand"), j_value_null(),
                               NULL, 0);
    JValue iface = j_class_new(s, rnia_strz(s, "IFace"), j_value_null(),
                               NULL, 0);
    j_class_set_interface(s, iface);
    JValue subiface = j_class_new(s, rnia_strz(s, "ISub"), j_value_null(),
                                  NULL, 0);
    j_class_set_interface(s, subiface);
    JValue sub_ifaces[1] = {iface};
    j_class_set_interfaces(s, subiface, sub_ifaces, 1);
    JValue base = j_class_new(s, rnia_strz(s, "KBase"), grand, NULL, 0);
    JValue base_ifaces[1] = {iface};
    j_class_set_interfaces(s, base, base_ifaces, 1);
    JValue der = j_class_new(s, rnia_strz(s, "KDerived"), base, NULL, 0);
    JValue der_ifaces[1] = {subiface};
    j_class_set_interfaces(s, der, der_ifaces, 1);
    JValue unrelated = j_class_new(s, rnia_strz(s, "KOther"), j_value_null(),
                                   NULL, 0);
    j_root_push(s, &grand);
    j_root_push(s, &iface);
    j_root_push(s, &subiface);
    j_root_push(s, &base);
    j_root_push(s, &der);
    j_root_push(s, &unrelated);

    /* API cross-check of the closure rules. */
    CHECK_C(j_class_is_kind(s, der, grand));
    CHECK_C(j_class_implements(s, base, iface));
    CHECK_C(j_class_implements(s, der, iface));  /* via base */
    CHECK_C(j_class_implements(s, der, subiface));
    CHECK_C(!j_class_implements(s, base, subiface));
    CHECK_C(j_class_is_interface(s, iface));
    CHECK_C(!j_class_is_abstract(s, der));

    JValue inst = j_object_new(s, der);
    j_root_push(s, &inst);

    struct {
        const char* name;
        JValue target;
        bool expected;
    } cases[7] = {
        {"isk_self", der, true},
        {"isk_base", base, true},
        {"isk_grand", grand, true},              /* three-level transit */
        {"isk_other", unrelated, false},
        {"isk_wild", j_value_null(), true},      /* any instance */
        {"isk_iface", iface, true},              /* base implements */
        {"isk_subif", subiface, true},           /* direct implements */
    };

    uint32_t code[3];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_IS_KIND, 1);
    code[2] = rnia_u(JO_RET, 0);
    for (size_t i = 0; i < 7; ++i) {
        JValue k[2];
        k[0] = inst;
        k[1] = cases[i].target;
        JValue fn = rnia_fn(s, cases[i].name, 0, 0, k, 2, code, 3);
        rnia_expect_bool(rnia_run0(s, fn), cases[i].expected);
    }
    /* The last case must be evaluated against a BASE instance, not the
     * derived one. */
    {
        JValue binst = j_object_new(s, base);
        j_root_push(s, &binst);
        JValue k[2];
        k[0] = binst;
        k[1] = subiface;
        JValue fn = rnia_fn(s, "isk_bsub", 0, 0, k, 2, code, 3);
        rnia_expect_bool(rnia_run0(s, fn), false); /* closure direction */
    }

    /* Non-instances: null, scalars, containers, throwables -> false for
     * every target (including the JV_NULL wildcard). */
    {
        JValue excls = j_class_new(s, rnia_strz(s, "KErr"), j_value_null(),
                                   NULL, 0);
        j_root_push(s, &excls);
        JValue thr = j_throwable_new(s, excls, rnia_strz(s, "m"),
                                     j_value_null());
        j_root_push(s, &thr);
        JValue arr = j_array_new(s);
        j_root_push(s, &arr);
        JValue vals[4];
        vals[0] = j_value_null();
        vals[1] = j_value_float(2.5);
        vals[2] = arr;
        vals[3] = thr;
        JValue targets[2];
        targets[0] = der;
        targets[1] = j_value_null();
        for (size_t i = 0; i < 4; ++i) {
            for (size_t t = 0; t < 2; ++t) {
                JValue k[2];
                k[0] = vals[i];
                k[1] = targets[t];
                char name[24];
                (void)snprintf(name, sizeof name, "isknon_%d_%d",
                               (int)i, (int)t);
                JValue fn = rnia_fn(s, name, 0, 0, k, 2, code, 3);
                rnia_expect_bool(rnia_run0(s, fn), false);
            }
        }
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-13: HAS_TRAIT (names along the base chain) ---- */

static void test_p13_has_trait(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue printable = rnia_strz(s, "Printable");
    JValue serializable = rnia_strz(s, "Serializable");
    JValue legacy = rnia_strz(s, "Legacy");
    JValue composed = rnia_strz(s, "Composed");
    JValue base_traits[1] = {printable};
    JValue base = j_class_new(s, rnia_strz(s, "TBase"), j_value_null(),
                              NULL, 0);
    j_class_set_trait_names(s, base, base_traits, 1);
    JValue der_traits[1] = {serializable};
    JValue der = j_class_new(s, rnia_strz(s, "TDerived"), base, NULL, 0);
    j_class_set_trait_names(s, der, der_traits, 1);
    JValue grand_traits[1] = {legacy};
    JValue grand = j_class_new(s, rnia_strz(s, "TGrand"), j_value_null(),
                               NULL, 0);
    j_class_set_trait_names(s, grand, grand_traits, 1);
    JValue mid = j_class_new(s, rnia_strz(s, "TMid"), grand, NULL, 0);
    /* TMid does NOT list Legacy: an ancestor's direct set is still found
     * through the chain, but nothing propagates "composed" traits (a name
     * no class lists directly is never found). */
    JValue other = j_class_new(s, rnia_strz(s, "TOther"), j_value_null(),
                               NULL, 0);
    j_root_push(s, &printable);
    j_root_push(s, &serializable);
    j_root_push(s, &legacy);
    j_root_push(s, &composed);
    j_root_push(s, &base);
    j_root_push(s, &der);
    j_root_push(s, &grand);
    j_root_push(s, &mid);
    j_root_push(s, &other);

    JValue dinst = j_object_new(s, der);
    JValue binst = j_object_new(s, base);
    JValue minst = j_object_new(s, mid);
    JValue oinst = j_object_new(s, other);
    j_root_push(s, &dinst);
    j_root_push(s, &binst);
    j_root_push(s, &minst);
    j_root_push(s, &oinst);

    uint32_t code[3];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_HAS_TRAIT, 1);
    code[2] = rnia_u(JO_RET, 0);

    struct {
        JValue inst;
        JValue trait;
        bool expected;
        const char* name;
    } cases[8] = {
        {dinst, printable, true, "ht_base_direct"},    /* base chain */
        {dinst, serializable, true, "ht_own_direct"},
        {dinst, legacy, false, "ht_no_cross_tree"},
        {dinst, composed, false, "ht_composed_none"},
        {oinst, printable, false, "ht_unrelated"},
        {binst, serializable, false, "ht_not_upward"},
        {minst, legacy, true, "ht_ancestor_direct"},
        {minst, printable, false, "ht_miid_no_print"},
    };
    for (size_t i = 0; i < 8; ++i) {
        JValue k[2];
        k[0] = cases[i].inst;
        k[1] = cases[i].trait;
        JValue fn = rnia_fn(s, cases[i].name, 0, 0, k, 2, code, 3);
        rnia_expect_bool(rnia_run0(s, fn), cases[i].expected);
    }

    /* Non-instances -> false. */
    {
        JValue k[2];
        k[0] = j_value_float(1.0);
        k[1] = printable;
        JValue fn = rnia_fn(s, "ht_float", 0, 0, k, 2, code, 3);
        rnia_expect_bool(rnia_run0(s, fn), false);
        k[0] = j_value_null();
        JValue fn2 = rnia_fn(s, "ht_null", 0, 0, k, 2, code, 3);
        rnia_expect_bool(rnia_run0(s, fn2), false);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-14: identity equality; objects stay unhashable ---- */

static void test_p14_identity_hash(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = rnia_class(s, "IdCls", j_value_null(), NULL, 0);
    JValue o1 = j_object_new(s, cls);
    JValue o2 = j_object_new(s, cls);
    j_root_push(s, &o1);
    j_root_push(s, &o2);

    uint32_t code[4];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_LOAD_CONST, 1);
    code[2] = rnia_u(JO_EQ, 0);
    code[3] = rnia_u(JO_RET, 0);
    {
        JValue k[2];
        k[0] = o1;
        k[1] = o1;
        JValue fn = rnia_fn(s, "id_same", 0, 0, k, 2, code, 4);
        rnia_expect_bool(rnia_run0(s, fn), true);
        k[1] = o2;
        JValue fn2 = rnia_fn(s, "id_diff", 0, 0, k, 2, code, 4);
        rnia_expect_bool(rnia_run0(s, fn2), false);
    }

    /* Object as dict/set key: UNHASHABLE (RN-B frozen behavior, unchanged
     * by RN-I-A; host and VM channels agree). */
    {
        JValue d = j_dict_new(s);
        j_root_push(s, &d);
        bool inserted = false;
        CHECK_C(j_dict_put(s, d, o1, rnia_big_i64(s, 1), &inserted) ==
                JR_ERR_UNHASHABLE);
        CHECK_C(!inserted);
        JValue k[3];
        k[0] = d;
        k[1] = o1;
        k[2] = o1;
        uint32_t pcode[5];
        pcode[0] = rnia_u(JO_LOAD_CONST, 0);
        pcode[1] = rnia_u(JO_LOAD_CONST, 1);
        pcode[2] = rnia_u(JO_LOAD_CONST, 2);
        pcode[3] = rnia_u(JO_DICT_PUT, 0);
        pcode[4] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "objkey", 0, 0, k, 3, pcode, 5);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_UNHASHABLE);
        CHECK_C(j_dict_len(s, d) == 0);
        rnia_state_free(s, mark);
        return;
    }
}

/* ---- RN-I-A-P-15: enum/类常量策略 via const-pool singletons ---- */

static void test_p15_enum_constants(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fval = rnia_strz(s, "value");
    JValue fields[1] = {fval};
    JValue color = j_class_new(s, rnia_strz(s, "Color"), j_value_null(),
                               fields, 1);
    JValue red = j_object_new(s, color);
    JValue green = j_object_new(s, color);
    j_object_set(s, red, 0, rnia_big_i64(s, 0));
    j_object_set(s, green, 0, rnia_big_i64(s, 1));
    JValue cls_const = rnia_strz(s, "MAX_COLORS");
    j_root_push(s, &color);
    j_root_push(s, &red);
    j_root_push(s, &green);
    j_root_push(s, &cls_const);

    /* Const pool: [RED, RED (alias slot), GREEN, Color, class const]. */
    JValue k[5];
    k[0] = red;
    k[1] = red;
    k[2] = green;
    k[3] = color;
    k[4] = cls_const;

    uint32_t code[4];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_LOAD_CONST, 1);
    code[2] = rnia_u(JO_EQ, 0);
    code[3] = rnia_u(JO_RET, 0);
    JValue feq = rnia_fn(s, "enum_same", 0, 0, k, 5, code, 4);
    rnia_expect_bool(rnia_run0(s, feq), true);   /* alias slots, same
                                                    singleton identity */

    code[1] = rnia_u(JO_LOAD_CONST, 2);
    JValue feq2 = rnia_fn(s, "enum_diff", 0, 0, k, 5, code, 4);
    rnia_expect_bool(rnia_run0(s, feq2), false);

    uint32_t icode[3];
    icode[0] = rnia_u(JO_LOAD_CONST, 2);
    icode[1] = rnia_u(JO_GET_FIELD, 0);          /* int(member) = field 0 */
    icode[2] = rnia_u(JO_RET, 0);
    JValue fint = rnia_fn(s, "enum_int", 0, 0, k, 5, icode, 3);
    rnia_expect_big_i64(s, rnia_run0(s, fint), 1);

    uint32_t kcode[3];
    kcode[0] = rnia_u(JO_LOAD_CONST, 2);
    kcode[1] = rnia_u(JO_IS_KIND, 3);            /* `is Color` */
    kcode[2] = rnia_u(JO_RET, 0);
    JValue fkind = rnia_fn(s, "enum_is", 0, 0, k, 5, kcode, 3);
    rnia_expect_bool(rnia_run0(s, fkind), true);

    uint32_t ccode[2];
    ccode[0] = rnia_u(JO_LOAD_CONST, 4);         /* class const = LOAD_CONST */
    ccode[1] = rnia_u(JO_RET, 0);
    JValue fc = rnia_fn(s, "cls_const", 0, 0, k, 5, ccode, 2);
    CHECK_C(rnia_run0(s, fc).as.ptr == cls_const.as.ptr);

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-16: frozen layout runtime record ---- */

static void test_p16_layouts(void) {
    CHECK_C(sizeof(JClass) == 176);
    CHECK_C(sizeof(JModule) == 88);
    CHECK_C(sizeof(JBytecodeFunction) == 152);
    CHECK_C(sizeof(JBoundMethod) == 56);
    CHECK_C(sizeof(JVm) == 240);
    CHECK_C(sizeof(JVmFrame) == 24);
    CHECK_C(sizeof(JTask) == 200);
    CHECK_C(offsetof(JTask, kind) == 176);
    CHECK_C(offsetof(JTask, timer_deadline) == 184);
    CHECK_C(offsetof(JTask, timer_seq) == 192);
    CHECK_C(sizeof(JTaskSnapshot) == 152);
    CHECK_C(sizeof(JValue) == 16);
    CHECK_C(offsetof(JClass, method_names) == 72);
    CHECK_C(offsetof(JClass, static_values) == 104);
    CHECK_C(offsetof(JModule, globals) == 56);
    CHECK_C(offsetof(JBytecodeFunction, home) == 112);
    CHECK_C(offsetof(JBoundMethod, receiver) == 40);
}

/* ---- RN-I-A-N-06: GET/SET_FIELD receiver/slot errors ---- */

static void test_n06_field_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = rnia_class(s, "FieldCls", j_value_null(), NULL, 0);
    JValue mcls = j_class_new(s, rnia_strz(s, "MthCls"), j_value_null(),
                              NULL, 0);
    {
        JValue nullfn = rnia_native(s, "m", 0, obj_null_cb);
        JValue names[1] = {rnia_strz(s, "m")};
        JValue fns[1] = {nullfn};
        j_class_set_method_table(s, mcls, names, fns, 1);
    }
    JValue excls = j_class_new(s, rnia_strz(s, "FieldErr"),
                               j_value_null(), NULL, 0);
    JValue thr = j_throwable_new(s, excls, rnia_strz(s, "boom"),
                                 j_value_null());
    JValue obj = j_object_new(s, cls);
    j_root_push(s, &cls);
    j_root_push(s, &mcls);
    j_root_push(s, &thr);
    j_root_push(s, &obj);

    /* (a) receiver is not an object instance -> BAD_TAG. */
    struct {
        const char* name;
        JValue recv;
        bool set_variant;
        size_t bad_ip;
    } cases[5] = {
        {"fld_float", j_value_float(1.5), false, 1},
        {"fld_thr", thr, false, 1},
        {"fld_cls", cls, false, 1},
        {"fld_thr_set", thr, true, 2},
        {"fld_cls_set", cls, true, 2},
    };
    for (size_t i = 0; i < 5; ++i) {
        JValue k[2];
        k[0] = cases[i].recv;
        k[1] = rnia_big_i64(s, 1);
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        if (!cases[i].set_variant) {
            code[1] = rnia_u(JO_GET_FIELD, 0);
            code[2] = rnia_u(JO_RET, 0);
            JValue fn = rnia_fn(s, cases[i].name, 0, 0, k, 2, code, 3);
            JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
            CHECK_C(err.ip == cases[i].bad_ip);
        } else {
            code[1] = rnia_u(JO_LOAD_CONST, 1);
            code[2] = rnia_u(JO_SET_FIELD, 0);
            code[3] = rnia_u(JO_RET, 0);
            JValue fn = rnia_fn(s, cases[i].name, 0, 0, k, 2, code, 4);
            JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
            CHECK_C(err.ip == cases[i].bad_ip);
        }
        rnia_vm_idle(s);
    }

    /* (b) receiver is a bound method -> BAD_TAG. */
    {
        JValue inst = j_object_new(s, mcls);
        j_root_push(s, &inst);
        JValue k[2];
        k[0] = inst;
        k[1] = rnia_strz(s, "m");
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_GET_FIELD, 0);
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "fld_bm", 0, 0, k, 2, code, 4);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        CHECK_C(err.ip == 2);
    }

    /* (c) slot >= field_count -> RANGE (GET and SET). */
    {
        JValue fields[2];
        fields[0] = rnia_strz(s, "a");
        fields[1] = rnia_strz(s, "b");
        JValue fcls = j_class_new(s, rnia_strz(s, "Small"),
                                  j_value_null(), fields, 2);
        j_root_push(s, &fcls);
        JValue inst = j_object_new(s, fcls);
        j_root_push(s, &inst);
        JValue k[2];
        k[0] = inst;
        k[1] = rnia_big_i64(s, 1);
        uint32_t gcode[3];
        gcode[0] = rnia_u(JO_LOAD_CONST, 0);
        gcode[1] = rnia_u(JO_GET_FIELD, 5);
        gcode[2] = rnia_u(JO_RET, 0);
        JValue fg = rnia_fn(s, "fld_oob", 0, 0, k, 2, gcode, 3);
        rnia_run_err(s, fg, NULL, 0, JR_ERR_RANGE);
        uint32_t scode[4];
        scode[0] = rnia_u(JO_LOAD_CONST, 0);
        scode[1] = rnia_u(JO_LOAD_CONST, 1);
        scode[2] = rnia_u(JO_SET_FIELD, 5);
        scode[3] = rnia_u(JO_RET, 0);
        JValue fs = rnia_fn(s, "fld_oob_set", 0, 0, k, 2, scode, 4);
        rnia_run_err(s, fs, NULL, 0, JR_ERR_RANGE);
        CHECK_C(j_object_get(s, inst, 0).tag == JV_NULL);
        CHECK_C(j_object_get(s, inst, 1).tag == JV_NULL);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-07: GET/SET_STATIC receiver/slot errors ---- */

static void test_n07_static_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue st1 = rnia_strz(s, "s1");
    JValue st2 = rnia_strz(s, "s2");
    JValue statics[2] = {st1, st2};
    JValue cls = j_class_new(s, rnia_strz(s, "StatCls"), j_value_null(),
                             NULL, 0);
    j_class_set_static_table(s, cls, statics, 2);
    JValue mod = j_vm_module_new(s, rnia_strz(s, "statmod"));
    j_root_push(s, &cls);
    j_root_push(s, &mod);

    struct {
        const char* name;
        JValue recv;
        bool set_variant;
    } cases[4] = {
        {"stt_float", j_value_float(9.0), false},
        {"stt_mod", mod, false},
        {"stt_float_set", j_value_float(9.0), true},
        {"stt_obj_set", {JV_NULL, {0}}, true},   /* filled below: instance */
    };
    JValue obj = j_object_new(s, cls);
    cases[3].recv = obj;
    j_root_push(s, &obj);

    for (size_t i = 0; i < 4; ++i) {
        JValue k[2];
        k[0] = cases[i].recv;
        k[1] = rnia_big_i64(s, 3);
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        if (!cases[i].set_variant) {
            code[1] = rnia_u(JO_GET_STATIC, 0);
            code[2] = rnia_u(JO_RET, 0);
            JValue fn = rnia_fn(s, cases[i].name, 0, 0, k, 2, code, 3);
            rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        } else {
            code[1] = rnia_u(JO_LOAD_CONST, 1);
            code[2] = rnia_u(JO_SET_STATIC, 0);
            code[3] = rnia_u(JO_RET, 0);
            JValue fn = rnia_fn(s, cases[i].name, 0, 0, k, 2, code, 4);
            rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        }
        rnia_vm_idle(s);
    }

    /* Slot >= static_count -> RANGE. */
    {
        JValue k[2];
        k[0] = cls;
        k[1] = rnia_big_i64(s, 7);
        uint32_t gcode[3];
        gcode[0] = rnia_u(JO_LOAD_CONST, 0);
        gcode[1] = rnia_u(JO_GET_STATIC, 9);
        gcode[2] = rnia_u(JO_RET, 0);
        JValue fg = rnia_fn(s, "stt_oob", 0, 0, k, 2, gcode, 3);
        rnia_run_err(s, fg, NULL, 0, JR_ERR_RANGE);
        uint32_t scode[4];
        scode[0] = rnia_u(JO_LOAD_CONST, 0);
        scode[1] = rnia_u(JO_LOAD_CONST, 1);
        scode[2] = rnia_u(JO_SET_STATIC, 9);
        scode[3] = rnia_u(JO_RET, 0);
        JValue fs = rnia_fn(s, "stt_oob_set", 0, 0, k, 2, scode, 4);
        rnia_run_err(s, fs, NULL, 0, JR_ERR_RANGE);
        rnia_expect_null(j_class_static_at(s, cls, 0));
        rnia_expect_null(j_class_static_at(s, cls, 1));
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-08: NEW_OBJECT refusals + consumption-time defense ---- */

static void test_n08_new_object_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue abs_cls = rnia_class(s, "AbsCls", j_value_null(), NULL, 0);
    j_class_set_abstract(s, abs_cls);
    CHECK_C(j_class_is_abstract(s, abs_cls));
    JValue if_cls = rnia_class(s, "IfCls", j_value_null(), NULL, 0);
    j_class_set_interface(s, if_cls);
    CHECK_C(j_class_is_interface(s, if_cls));
    j_root_push(s, &abs_cls);
    j_root_push(s, &if_cls);

    uint32_t code[3];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_NEW_OBJECT, 0);
    code[2] = rnia_u(JO_RET, 0);
    {
        JValue k[1];
        k[0] = abs_cls;
        JValue fn = rnia_fn(s, "new_abs", 0, 0, k, 1, code, 3);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        CHECK_C(err.ip == 1);
        k[0] = if_cls;
        JValue fn2 = rnia_fn(s, "new_iface", 0, 0, k, 1, code, 3);
        err = rnia_run_err(s, fn2, NULL, 0, JR_ERR_BAD_TAG);
        CHECK_C(err.ip == 1);
        rnia_vm_idle(s);
    }

    /* Consumption-time defense: the function validated cleanly while the
     * slot held a class handle; rewriting the slot to a float (validation
     * cache stays valid) must yield JR_ERR_BAD_ENCODING at the NEW_OBJECT
     * unit, not at validation. */
    {
        JValue cls = rnia_class(s, "SwapCls", j_value_null(), NULL, 0);
        j_root_push(s, &cls);
        JValue k[1];
        k[0] = cls;
        JValue fn = rnia_fn(s, "swapped", 0, 0, k, 1, code, 3);
        CHECK_C(j_vm_validate(s, fn) == JR_OK);
        CHECK_C(j_vm_function_is_validated(s, fn));
        j_vm_function_set_const(s, fn, 0, j_value_float(5.0));
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_ENCODING);
        CHECK_C(err.fn.as.ptr == fn.as.ptr);
        CHECK_C(err.ip == 1);
        CHECK_C(j_vm_function_is_validated(s, fn));
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-09: setter abort modes (child processes) ---- */

static void abort_mode_mt_twice(void);
static void abort_mode_mt_callable(void);
static void abort_mode_mt_dup(void);
static void abort_mode_mt_name(void);
static void abort_mode_mt_null_entry(void);
static void abort_mode_st_twice(void);
static void abort_mode_st_dup(void);
static void abort_mode_tr_twice(void);
static void abort_mode_tr_name(void);
static void abort_mode_if_twice(void);
static void abort_mode_if_notiface(void);
static void abort_mode_if_self(void);
static void abort_mode_if_dup(void);
static void abort_mode_abs_twice(void);
static void abort_mode_intf_twice(void);
static void abort_mode_active_run(void);

static JValue mode_class(JState* s) {
    return rnia_class(s, "ModeCls", j_value_null(), NULL, 0);
}

static void abort_mode_mt_twice(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue nullfn = rnia_native(s, "m", 0, obj_null_cb);
    JValue names[1] = {j_value_null()};
    names[0] = j_vm_function_name(s, nullfn);
    JValue fns[1] = {nullfn};
    j_class_set_method_table(s, cls, names, fns, 1);
    j_class_set_method_table(s, cls, names, fns, 1);
    j_rt_free(s);
}

static void abort_mode_mt_callable(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue nf = rnia_native(s, "m", 0, obj_null_cb);
    JValue cb = j_callable_from_function(s, nf);
    JValue names[1] = {rnia_strz(s, "m")};
    JValue fns[1] = {cb};
    j_class_set_method_table(s, cls, names, fns, 1);
    j_rt_free(s);
}

static void abort_mode_mt_dup(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue f1 = rnia_native(s, "m", 0, obj_null_cb);
    JValue f2 = rnia_native(s, "m", 1, NULL);
    JValue names[2] = {rnia_strz(s, "m"), rnia_strz(s, "m")};
    JValue fns[2] = {f1, f2};
    j_class_set_method_table(s, cls, names, fns, 2);
    j_rt_free(s);
}

static void abort_mode_mt_name(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue f1 = rnia_native(s, "m", 0, obj_null_cb);
    JValue names[1] = {j_value_float(1.0)};
    JValue fns[1] = {f1};
    j_class_set_method_table(s, cls, names, fns, 1);
    j_rt_free(s);
}

static void abort_mode_mt_null_entry(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue names[1] = {rnia_strz(s, "m")};
    JValue fns[1] = {j_value_null()};
    j_class_set_method_table(s, cls, names, fns, 1);
    j_rt_free(s);
}

static void abort_mode_st_twice(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue names[1] = {rnia_strz(s, "v")};
    j_class_set_static_table(s, cls, names, 1);
    j_class_set_static_table(s, cls, names, 1);
    j_rt_free(s);
}

static void abort_mode_st_dup(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue names[2] = {rnia_strz(s, "v"), rnia_strz(s, "v")};
    j_class_set_static_table(s, cls, names, 2);
    j_rt_free(s);
}

static void abort_mode_tr_twice(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue names[1] = {rnia_strz(s, "T")};
    j_class_set_trait_names(s, cls, names, 1);
    j_class_set_trait_names(s, cls, names, 1);
    j_rt_free(s);
}

static void abort_mode_tr_name(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue names[1] = {j_value_bool(true)};
    j_class_set_trait_names(s, cls, names, 1);
    j_rt_free(s);
}

static void abort_mode_if_twice(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue iface = rnia_class(s, "ModeIf", j_value_null(), NULL, 0);
    j_class_set_interface(s, iface);
    JValue ifaces[1] = {iface};
    j_class_set_interfaces(s, cls, ifaces, 1);
    j_class_set_interfaces(s, cls, ifaces, 1);
    j_rt_free(s);
}

static void abort_mode_if_notiface(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue not_iface = rnia_class(s, "Plain", j_value_null(), NULL, 0);
    JValue ifaces[1] = {not_iface};
    j_class_set_interfaces(s, cls, ifaces, 1);
    j_rt_free(s);
}

static void abort_mode_if_self(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    j_class_set_interface(s, cls);
    JValue ifaces[1] = {cls};
    j_class_set_interfaces(s, cls, ifaces, 1);
    j_rt_free(s);
}

static void abort_mode_if_dup(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    JValue iface = rnia_class(s, "ModeIf2", j_value_null(), NULL, 0);
    j_class_set_interface(s, iface);
    JValue ifaces[2] = {iface, iface};
    j_class_set_interfaces(s, cls, ifaces, 2);
    j_rt_free(s);
}

static void abort_mode_abs_twice(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    j_class_set_abstract(s, cls);
    j_class_set_abstract(s, cls);
    j_rt_free(s);
}

static void abort_mode_intf_twice(void) {
    JState* s = j_rt_new();
    JValue cls = mode_class(s);
    j_class_set_interface(s, cls);
    j_class_set_interface(s, cls);
    j_rt_free(s);
}

static JResult active_run_setter_cb(JState* s, const JValue* args,
                                    size_t argc, JValue* out) {
    (void)args;
    (void)argc;
    JValue cls = mode_class(s);
    JValue f = rnia_native(s, "mm", 0, NULL);
    JValue names[1] = {j_string_concat(s, rnia_strz(s, "m"),
                                       rnia_strz(s, "x"))};
    JValue fns[1] = {f};
    /* Active VM run: the one-shot setter must abort (contract 1.4). */
    j_class_set_method_table(s, cls, names, fns, 1);
    *out = j_value_null();
    return JR_OK;
}

static void abort_mode_active_run(void) {
    JState* s = j_rt_new();
    JValue cb = rnia_native(s, "boom", 0, active_run_setter_cb);
    JValue k[1];
    k[0] = cb;
    uint32_t code[2];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_CALL, 0);
    JValue fn = rnia_fn(s, "active", 0, 0, k, 1, code, 2);
    JValue out;
    (void)j_vm_run(s, fn, NULL, 0, &out);
    j_rt_free(s);
}

static void test_n09_setter_abort_classes(const char* argv0) {
    static const char* const modes[] = {
        "mt-twice", "mt-callable", "mt-dup", "mt-name", "mt-null-entry",
        "st-twice", "st-dup", "tr-twice", "tr-name", "if-twice",
        "if-notiface", "if-self", "if-dup", "abs-twice", "intf-twice",
        "active-run",
    };
    rnia_expect_aborts(argv0, modes,
                       sizeof modes / sizeof modes[0],
                       "RN-I-A-N-09 class-setter violation");
}

int main(int argc, char* argv[]) {
    rnia_quiet_abort();
    if (argc > 1) {
        const char* m = argv[1];
        if (strcmp(m, "mt-twice") == 0) abort_mode_mt_twice();
        else if (strcmp(m, "mt-callable") == 0) abort_mode_mt_callable();
        else if (strcmp(m, "mt-dup") == 0) abort_mode_mt_dup();
        else if (strcmp(m, "mt-name") == 0) abort_mode_mt_name();
        else if (strcmp(m, "mt-null-entry") == 0) abort_mode_mt_null_entry();
        else if (strcmp(m, "st-twice") == 0) abort_mode_st_twice();
        else if (strcmp(m, "st-dup") == 0) abort_mode_st_dup();
        else if (strcmp(m, "tr-twice") == 0) abort_mode_tr_twice();
        else if (strcmp(m, "tr-name") == 0) abort_mode_tr_name();
        else if (strcmp(m, "if-twice") == 0) abort_mode_if_twice();
        else if (strcmp(m, "if-notiface") == 0) abort_mode_if_notiface();
        else if (strcmp(m, "if-self") == 0) abort_mode_if_self();
        else if (strcmp(m, "if-dup") == 0) abort_mode_if_dup();
        else if (strcmp(m, "abs-twice") == 0) abort_mode_abs_twice();
        else if (strcmp(m, "intf-twice") == 0) abort_mode_intf_twice();
        else if (strcmp(m, "active-run") == 0) abort_mode_active_run();
        else {
            fprintf(stderr, "unknown mode '%s'\n", m);
            return 1;
        }
        return 0;                                /* unreachable on abort */
    }

    printf("rnia object: p09_new_object_fields\n");
    test_p09_new_object_fields();
    printf("rnia object: p10_construction_flow\n");
    test_p10_construction_flow();
    printf("rnia object: p11_statics\n"); test_p11_statics();
    printf("rnia object: p12_is_kind\n"); test_p12_is_kind();
    printf("rnia object: p13_has_trait\n"); test_p13_has_trait();
    printf("rnia object: p14_identity_hash\n"); test_p14_identity_hash();
    printf("rnia object: p15_enum_constants\n"); test_p15_enum_constants();
    printf("rnia object: p16_layouts\n"); test_p16_layouts();
    printf("rnia object: n06_field_errors\n"); test_n06_field_errors();
    printf("rnia object: n07_static_errors\n"); test_n07_static_errors();
    printf("rnia object: n08_new_object_errors\n");
    test_n08_new_object_errors();
    if (argc == 1) {
        /* argv[0] required for the child-process harness. */
        test_n09_setter_abort_classes(argv[0]);
    }
    return rnia_report("test_rnia_object");
}
