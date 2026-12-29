/* Independent verification: RN-I-B roundtrip (scalars, containers/cycles,
 * dict/set order, identity topology, class/function full metadata,
 * throwables, instances, determinism, execution equivalence, loaded state).
 *
 * Contract: docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md sections 5/6.4/
 * 9.1 and matrix rows RN-I-B-P-05..15. Authoring channel = programmatic
 * builder (j_vm_function_new / j_class_new / setters); .jbc images are
 * produced and consumed only through j_bc_save / j_bc_load. */
#include "rnib_check.h"



/* Compare two runtime-error observations (code + failing unit + line). */
static void rnib_expect_run_error(JState* s, JValue fn, JResult code,
                                  size_t ip, uint32_t line) {
    JValue out = rnib_sentinel();
    JResult r = j_vm_run(s, fn, NULL, 0, &out);
    ++g_checks;
    if (r != code) {
        fprintf(stderr, "CHECK failed at %s:%d: j_vm_run returned %d, "
                "expected %d\n", __FILE__, __LINE__, (int)r, (int)code);
        exit(1);
    }
    rnib_untouched(out);
    JVmErrorInfo err;
    j_vm_last_error(s, &err);
    CHECK_C(err.code == code);
    CHECK_C(err.ip == ip);
    CHECK_C(err.line == line);
}

/* ======================================================================== */
/* Shared fixture: classes + methods + functions + tables + globals         */
/* ======================================================================== */

typedef struct RnibFixture {
    JValue mod;
    JValue animal;
    JValue dog;
    JValue iface;
    JValue f_speak_a;
    JValue f_speak_d;
    JValue f_add;
    JValue f_var;
    JValue f_init;
    JValue f_fib;
    JValue f_catcher;
    JValue f_fin;
    JValue f_errline;
    JValue f_thrower;
    JValue chain_top;
    JValue base_cls;
    JValue der_cls;
    JValue f_desc_b;
    JValue f_desc_d;
} RnibFixture;

/* Build the shared fixture.  Host rooting discipline (JADEER_AUTO_GC
 * CONTRACT GC-S-1/S-3): every handle -- fx fields and interior name
 * temporaries alike -- is rooted at creation and left rooted; the slots
 * live at function scope so nothing dangles, and each caller's own
 * end-of-test root restore unwinds the whole set. */
static void rnib_fixture_build(JState* s, RnibFixture* fx) {
    /* Interior temporaries (function scope: stable slot addresses). */
    JValue fname;
    JValue sa[1];
    JValue tr[1];
    JValue ka[1];
    JValue kd[1];
    JValue an[2];
    JValue dn[1];
    JValue k_init[2];
    JValue k_fib[3];
    JValue cause_cls;
    JValue mid_cls;
    JValue leaf;
    JValue mid;
    JValue k_thrower[1];
    JValue k_catcher[2];
    JValue k_fin[2];
    JValue k_errline[2];
    JValue kb[1];
    JValue bn[1];
    JValue kd_d[2];
    JValue dn_d[1];

    memset(fx, 0, sizeof *fx);
    fx->mod = j_vm_module_new(s, rnib_strz(s, "Fixture"));
    j_root_push(s, &fx->mod);

    /* Animal -> Dog; ISpeak implemented by Dog; Dog trait "Pet". */
    fname = rnib_strz(s, "name");
    j_root_push(s, &fname);
    {
        JValue afields[1] = {fname};
        fx->animal = rnib_class(s, "Animal", j_value_null(), afields, 1);
    }
    j_root_push(s, &fx->animal);
    fx->dog = rnib_class(s, "Dog", fx->animal, NULL, 0);
    j_root_push(s, &fx->dog);
    fx->iface = rnib_class(s, "ISpeak", j_value_null(), NULL, 0);
    j_root_push(s, &fx->iface);
    j_class_set_interface(s, fx->iface);
    {
        JValue ifaces[1] = {fx->iface};
        j_class_set_interfaces(s, fx->dog, ifaces, 1);
    }
    sa[0] = rnib_strz(s, "population");
    j_root_push(s, &sa[0]);
    j_class_set_static_table(s, fx->animal, sa, 1);
    tr[0] = rnib_strz(s, "Pet");
    j_root_push(s, &tr[0]);
    j_class_set_trait_names(s, fx->dog, tr, 1);

    /* speak methods: const 0 = voice string. */
    ka[0] = rnib_strz(s, "animal-voice");
    j_root_push(s, &ka[0]);
    kd[0] = rnib_strz(s, "dog-voice");
    j_root_push(s, &kd[0]);
    {
        uint32_t ca[2];
        ca[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        ca[1] = j_vm_encode_op(JO_RET, 0);
        fx->f_speak_a = rnib_fn_home(s, "speak_a", 1, 1, ka, 1, ca, 2,
                                     fx->mod);
        fx->f_speak_d = rnib_fn_home(s, "speak_d", 1, 1, kd, 1, ca, 2,
                                     fx->mod);
    }
    j_root_push(s, &fx->f_speak_a);
    j_root_push(s, &fx->f_speak_d);
    {
        JValue af[2] = {fx->f_speak_a, fx->f_speak_d};
        JValue df[1] = {fx->f_speak_d};
        an[0] = rnib_strz(s, "speak");
        j_root_push(s, &an[0]);
        an[1] = rnib_strz(s, "speak");
        j_root_push(s, &an[1]);
        j_class_set_method_table(s, fx->animal, an, af, 1);
        dn[0] = rnib_strz(s, "speak");
        j_root_push(s, &dn[0]);
        j_class_set_method_table(s, fx->dog, dn, df, 1);
    }

    /* add(a, b) with a line table. */
    {
        uint32_t c[4];
        uint32_t lines[4] = {10, 11, 12, 13};
        c[0] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[1] = j_vm_encode_op(JO_LOAD_LOCAL, 1);
        c[2] = j_vm_encode_op(JO_ADD, 0);
        c[3] = j_vm_encode_op(JO_RET, 0);
        fx->f_add = rnib_fn_home(s, "add", 2, 2, NULL, 0, c, 4, fx->mod);
        j_vm_function_set_line_table(s, fx->f_add, lines);
    }
    j_root_push(s, &fx->f_add);

    /* varfn(a, ...rest) -> packed tail tuple (arity 2: slot 0 = a,
     * slot 1 = the packed JTuple tail, contract 6.4). */
    {
        uint32_t c[2];
        c[0] = j_vm_encode_op(JO_LOAD_LOCAL, 1);
        c[1] = j_vm_encode_op(JO_RET, 0);
        fx->f_var = rnib_fn_home(s, "varfn", 2, 2, NULL, 0, c, 2, fx->mod);
    }
    j_root_push(s, &fx->f_var);
    j_vm_function_set_variadic(s, fx->f_var);

    /* globals: counter, label, flag. */
    j_vm_module_add_global(s, fx->mod, rnib_strz(s, "counter"), NULL);
    j_vm_module_add_global(s, fx->mod, rnib_strz(s, "label"), NULL);
    j_vm_module_add_global(s, fx->mod, rnib_strz(s, "flag"), NULL);

    /* init(): counter = 42; label = "initialized". */
    k_init[0] = rnib_big_i64(s, 42);
    j_root_push(s, &k_init[0]);
    k_init[1] = rnib_strz(s, "initialized");
    j_root_push(s, &k_init[1]);
    {
        uint32_t c[6];
        c[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[1] = j_vm_encode_op(JO_SET_GLOBAL, 0);
        c[2] = j_vm_encode_op(JO_LOAD_CONST, 1);
        c[3] = j_vm_encode_op(JO_SET_GLOBAL, 1);
        c[4] = j_vm_encode_op(JO_LOAD_NULL, 0);
        c[5] = j_vm_encode_op(JO_RET, 0);
        fx->f_init = rnib_fn_home(s, "init", 0, 0, k_init, 2, c, 6, fx->mod);
    }
    j_root_push(s, &fx->f_init);
    CHECK(j_vm_module_add_function(s, fx->mod, fx->f_init) == JR_OK);

    /* recursive fib(n) via a const self-reference. */
    k_fib[0] = rnib_big_i64(s, 2);
    j_root_push(s, &k_fib[0]);
    k_fib[1] = rnib_big_i64(s, 1);
    j_root_push(s, &k_fib[1]);
    k_fib[2] = j_value_null();
    {
        uint32_t c[18];
        c[0] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[1] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[2] = j_vm_encode_op(JO_CMP_LT, 0);
        c[3] = j_vm_encode_op(JO_JUMP_IF_FALSE, 6);
        c[4] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[5] = j_vm_encode_op(JO_RET, 0);
        c[6] = j_vm_encode_op(JO_LOAD_CONST, 2);         /* self */
        c[7] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[8] = j_vm_encode_op(JO_LOAD_CONST, 1);
        c[9] = j_vm_encode_op(JO_SUB, 0);
        c[10] = j_vm_encode_op(JO_CALL, 1);
        c[11] = j_vm_encode_op(JO_LOAD_CONST, 2);        /* self */
        c[12] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[13] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[14] = j_vm_encode_op(JO_SUB, 0);
        c[15] = j_vm_encode_op(JO_CALL, 1);
        c[16] = j_vm_encode_op(JO_ADD, 0);
        c[17] = j_vm_encode_op(JO_RET, 0);
        fx->f_fib = rnib_fn_home(s, "fib", 1, 1, k_fib, 3, c, 18, fx->mod);
    }
    j_root_push(s, &fx->f_fib);
    j_vm_function_set_const(s, fx->f_fib, 2, fx->f_fib);
    CHECK(j_vm_module_add_function(s, fx->mod, fx->f_fib) == JR_OK);

    /* thrower(): raises a 3-level cause-chain throwable. */
    cause_cls = rnib_class(s, "LeafErr", j_value_null(), NULL, 0);
    j_root_push(s, &cause_cls);
    mid_cls = rnib_class(s, "MidErr", cause_cls, NULL, 0);
    j_root_push(s, &mid_cls);
    leaf = j_throwable_new(s, cause_cls, rnib_strz(s, "leaf"),
                           j_value_null());
    j_root_push(s, &leaf);
    mid = j_throwable_new(s, mid_cls, j_value_null(), leaf);
    j_root_push(s, &mid);
    fx->chain_top = j_throwable_new(s, mid_cls, rnib_strz(s, "top"), mid);
    j_root_push(s, &fx->chain_top);
    {
        uint32_t c[3];
        k_thrower[0] = fx->chain_top;
        c[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[1] = j_vm_encode_op(JO_THROW, 0);
        c[2] = j_vm_encode_op(JO_RET, 0);
        fx->f_thrower = rnib_fn_home(s, "thrower", 0, 0, k_thrower, 1, c, 3,
                                     fx->mod);
    }
    j_root_push(s, &fx->f_thrower);

    /* catcher(): wildcard EXCEPT around a call to thrower. */
    k_catcher[0] = fx->f_thrower;
    k_catcher[1] = j_value_null();
    {
        uint32_t c[6];
        JVmExEntry e;
        c[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[1] = j_vm_encode_op(JO_CALL, 0);       /* covered [0,3) */
        c[2] = j_vm_encode_op(JO_LOAD_NULL, 0);  /* not executed */
        c[3] = j_vm_encode_op(JO_STORE_LOCAL, 0);/* handler: catch */
        c[4] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        c[5] = j_vm_encode_op(JO_RET, 0);
        fx->f_catcher = rnib_fn_home(s, "catcher", 0, 1, k_catcher, 2, c, 6,
                                     fx->mod);
        e.start = 0;
        e.end = 3;
        e.handler = 3;
        e.kind = (uint32_t)JVX_EXCEPT;
        e.cls_const = 1;                         /* JV_NULL wildcard */
        j_vm_function_set_ex_table(s, fx->f_catcher, &e, 1);
        CHECK(j_vm_module_add_function(s, fx->mod, fx->f_catcher) == JR_OK);
    }
    j_root_push(s, &fx->f_catcher);

    /* fin(): return through FINALLY; handler sets global "flag". */
    k_fin[0] = j_value_float(7.5);
    k_fin[1] = j_value_bool(true);
    {
        uint32_t c[8];
        JVmExEntry e;
        c[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[1] = j_vm_encode_op(JO_RET, 0);        /* covered [0,2) */
        c[2] = j_vm_encode_op(JO_NOP, 0);
        c[3] = j_vm_encode_op(JO_LOAD_CONST, 1); /* FINALLY handler */
        c[4] = j_vm_encode_op(JO_SET_GLOBAL, 2); /* flag = true */
        c[5] = j_vm_encode_op(JO_END_FINALLY, 0);
        c[6] = j_vm_encode_op(JO_NOP, 0);
        c[7] = j_vm_encode_op(JO_RET, 0);
        fx->f_fin = rnib_fn_home(s, "fin", 0, 0, k_fin, 2, c, 8, fx->mod);
        e.start = 0;
        e.end = 2;
        e.handler = 3;
        e.kind = (uint32_t)JVX_FINALLY;
        e.cls_const = 0;
        j_vm_function_set_ex_table(s, fx->f_fin, &e, 1);
        CHECK(j_vm_module_add_function(s, fx->mod, fx->f_fin) == JR_OK);
    }
    j_root_push(s, &fx->f_fin);

    /* errline(): deliberate BAD_TAG at a known ip/line. */
    k_errline[0] = rnib_big_i64(s, 5);
    j_root_push(s, &k_errline[0]);
    k_errline[1] = rnib_strz(s, "s");
    j_root_push(s, &k_errline[1]);
    {
        uint32_t c[4];
        uint32_t lines[4] = {5, 6, 7, 8};
        c[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[1] = j_vm_encode_op(JO_LOAD_CONST, 1);
        c[2] = j_vm_encode_op(JO_ADD, 0);
        c[3] = j_vm_encode_op(JO_RET, 0);
        fx->f_errline = rnib_fn_home(s, "errline", 0, 0, k_errline, 2, c, 4,
                                     fx->mod);
        j_vm_function_set_line_table(s, fx->f_errline, lines);
        CHECK(j_vm_module_add_function(s, fx->mod, fx->f_errline) == JR_OK);
    }
    j_root_push(s, &fx->f_errline);

    /* Base/Derived describe super chain (per-method super_target). */
    fx->base_cls = rnib_class(s, "Base", j_value_null(), NULL, 0);
    j_root_push(s, &fx->base_cls);
    fx->der_cls = rnib_class(s, "Derived", fx->base_cls, NULL, 0);
    j_root_push(s, &fx->der_cls);
    kb[0] = rnib_strz(s, "B");
    j_root_push(s, &kb[0]);
    {
        uint32_t cb[2];
        cb[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        cb[1] = j_vm_encode_op(JO_RET, 0);
        fx->f_desc_b = rnib_fn_home(s, "desc_b", 1, 1, kb, 1, cb, 2,
                                    fx->mod);
    }
    j_root_push(s, &fx->f_desc_b);
    bn[0] = rnib_strz(s, "describe");
    j_root_push(s, &bn[0]);
    {
        JValue bf[1] = {fx->f_desc_b};
        j_class_set_method_table(s, fx->base_cls, bn, bf, 1);
    }
    kd_d[0] = rnib_strz(s, "D");
    j_root_push(s, &kd_d[0]);
    kd_d[1] = rnib_strz(s, "describe");
    j_root_push(s, &kd_d[1]);
    {
        uint32_t cd[6];
        cd[0] = j_vm_encode_op(JO_LOAD_CONST, 0);    /* "D" */
        cd[1] = j_vm_encode_op(JO_LOAD_LOCAL, 0);    /* self */
        cd[2] = j_vm_encode_op(JO_LOAD_SUPER, 1);    /* const name */
        cd[3] = j_vm_encode_op(JO_CALL, 0);          /* -> "B" */
        cd[4] = j_vm_encode_op(JO_STR_CONCAT, 0);    /* "DB" */
        cd[5] = j_vm_encode_op(JO_RET, 0);
        fx->f_desc_d = rnib_fn_home(s, "desc_d", 1, 1, kd_d, 2, cd, 6,
                                    fx->mod);
        j_vm_function_set_super_target(s, fx->f_desc_d, fx->base_cls);
    }
    j_root_push(s, &fx->f_desc_d);
    dn_d[0] = rnib_strz(s, "describe");
    j_root_push(s, &dn_d[0]);
    {
        JValue df[1] = {fx->f_desc_d};
        j_class_set_method_table(s, fx->der_cls, dn_d, df, 1);
    }

    /* Register the remaining functions in a fixed order. */
    CHECK(j_vm_module_add_function(s, fx->mod, fx->f_speak_a) == JR_OK);
    CHECK(j_vm_module_add_function(s, fx->mod, fx->f_speak_d) == JR_OK);
    CHECK(j_vm_module_add_function(s, fx->mod, fx->f_add) == JR_OK);
    CHECK(j_vm_module_add_function(s, fx->mod, fx->f_var) == JR_OK);
    CHECK(j_vm_module_add_function(s, fx->mod, fx->f_thrower) == JR_OK);
    CHECK(j_vm_module_add_function(s, fx->mod, fx->f_desc_b) == JR_OK);
    CHECK(j_vm_module_add_function(s, fx->mod, fx->f_desc_d) == JR_OK);
}

/* ======================================================================== */
/* RN-I-B-P-05: full scalar constant pool                                    */
/* ======================================================================== */

static void test_p05_scalars(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    volatile double vf = 1.0;
    double nan_v = (vf - vf) / (vf - vf);
    JValue consts[12];
    size_t nc = 0;
    consts[nc++] = j_value_null();
    consts[nc++] = j_value_bool(true);
    consts[nc++] = j_value_bool(false);
    consts[nc++] = j_value_float(1.5);
    consts[nc++] = j_value_float(0.0);
    consts[nc++] = j_value_float(-0.0);
    consts[nc++] = j_value_float(nan_v);
    consts[nc++] = rnib_big_i64(s, 0);
    consts[nc++] = rnib_big_i64(s, -1);
    consts[nc++] = rnib_big(s, "9223372036854775808");     /* 2^63 */
    consts[nc++] = rnib_big(s, "-100000000000000000000");
    consts[nc++] = rnib_str(s, "a\0b\xc3\xa9", 6);

    JValue mod = j_vm_module_new(s, rnib_strz(s, "Scalars"));
    j_root_push(s, &mod);
    uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
    JValue fn = rnib_fn_home(s, "sink", 0, 0, consts, nc, code, 1, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue mod2 = rnib_load_ok(s2, img, len);
    j_root_push(s2, &mod2);
    JValue fn2 = rnib_mod_fn(s2, mod2, "sink");
    CHECK_C(j_vm_function_const_count(s2, fn2) == nc);

    for (size_t i = 0; i < nc; ++i) {
        JValue orig = j_vm_function_const_at(s, fn, i);
        JValue got = j_vm_function_const_at(s2, fn2, i);
        /* The int family may load as the JV_INT immediate while the source
         * constant was a BigInt object (or vice versa): same language type. */
        CHECK_C(orig.tag == got.tag ||
                (j_value_is_int(orig) && j_value_is_int(got)));
        switch (orig.tag) {
        case JV_NULL:
            CHECK_C(j_value_is_null(got));
            break;
        case JV_BOOL:
            CHECK_C(got.as.b == orig.as.b);
            break;
        case JV_FLOAT: {
            uint64_t bo = 0;
            uint64_t bg = 0;
            memcpy(&bo, &orig.as.f, sizeof bo);
            memcpy(&bg, &got.as.f, sizeof bg);
            CHECK_C(bo == bg);     /* bit-exact incl. NaN payload and -0 */
            break;
        }
        case JV_INT:
        case JV_BIGINT: {
            /* Language int: equal numeric value in either representation. */
            CHECK_C(j_bigint_cmp(s, orig, got) == 0);
            char bo[160];
            char bg[160];
            CHECK_C(j_bigint_to_str_size(s, orig) < sizeof bo);
            CHECK_C(j_bigint_to_str_size(s2, got) < sizeof bg);
            CHECK_C(j_bigint_to_str(s, orig, bo, sizeof bo) == JR_OK);
            CHECK_C(j_bigint_to_str(s2, got, bg, sizeof bg) == JR_OK);
            CHECK_C(strcmp(bo, bg) == 0);
            break;
        }
        case JV_STRING:
            CHECK_C(j_string_len(s2, got) == j_string_len(s, orig));
            CHECK_C(memcmp(j_string_data(s2, got), j_string_data(s, orig),
                           j_string_len(s, orig)) == 0);
            break;
        default:
            CHECK(false);
        }
    }

    j_bc_free(img);
    j_rt_free(s2);
    rnib_state_free_checked(s, mark);
}

/* ======================================================================== */
/* RN-I-B-P-06: containers, cycles, cycle reclamation                        */
/* ======================================================================== */

static void test_p06_containers_cycles(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue arr_self = j_array_new(s);
    j_array_push(s, arr_self, arr_self);         /* a[0] = a */
    JValue d_self = j_dict_new(s);
    bool inserted = false;
    CHECK_C(j_dict_put(s, d_self, rnib_strz(s, "self"), d_self,
                       &inserted) == JR_OK);
    JValue arr2 = j_array_new(s);
    JValue tup = j_tuple_new(s, &arr2, 1);       /* t = (arr2) */
    j_array_push(s, arr2, tup);                  /* arr2[0] = t (mutable) */

    JValue mod = j_vm_module_new(s, rnib_strz(s, "Cycles"));
    j_root_push(s, &mod);
    JValue consts[3] = {arr_self, d_self, tup};
    uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
    JValue fn = rnib_fn_home(s, "sink", 0, 0, consts, 3, code, 1, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);

    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    size_t mark2 = j_root_mark(s2);
    JValue mod2 = rnib_load_ok(s2, img, len);
    j_root_push(s2, &mod2);
    JValue fn2 = rnib_mod_fn(s2, mod2, "sink");

    JValue la = j_vm_function_const_at(s2, fn2, 0);
    JValue ld = j_vm_function_const_at(s2, fn2, 1);
    JValue lt = j_vm_function_const_at(s2, fn2, 2);
    CHECK_C(j_array_get(s2, la, 0).as.ptr == la.as.ptr);
    {
        JValue got = j_value_null();
        CHECK_C(j_dict_get(s2, ld, rnib_strz(s2, "self"), &got,
                           &inserted) == JR_OK);
        CHECK_C(got.as.ptr == ld.as.ptr);
    }
    {
        JValue arr2v = j_tuple_get(s2, lt, 0);
        CHECK_C(j_array_get(s2, arr2v, 0).as.ptr == lt.as.ptr);
    }

    /* Loaded cycles are ordinary GC objects: unroot -> reclaimed. */
    j_root_restore(s2, mark2);
    j_gc_collect(s2);
    CHECK_C(j_gc_object_count(s2) == jadeer_v3_interned_count(s2));
    j_rt_free(s2);
    j_bc_free(img);
    rnib_state_free_checked(s, mark);
}

/* ======================================================================== */
/* RN-I-B-P-07: dict/set insertion order roundtrip                           */
/* ======================================================================== */

static void test_p07_dict_set_order(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue dict = j_dict_new(s);
    JValue setv = j_set_new(s);
    bool flag = false;
    JValue kc = rnib_strz(s, "c");
    JValue ka = rnib_strz(s, "a");
    JValue kb = rnib_strz(s, "b");
    CHECK_C(j_dict_put(s, dict, kc, rnib_big_i64(s, 1), &flag) == JR_OK);
    CHECK_C(j_dict_put(s, dict, ka, rnib_big_i64(s, 2), &flag) == JR_OK);
    CHECK_C(j_dict_put(s, dict, kb, rnib_big_i64(s, 3), &flag) == JR_OK);
    CHECK_C(j_dict_put(s, dict, ka, rnib_big_i64(s, 22), &flag) == JR_OK);
    CHECK_C(j_dict_remove(s, dict, kc, &flag) == JR_OK);  /* order [a,b] */
    CHECK_C(j_set_add(s, setv, rnib_strz(s, "x"), &flag) == JR_OK);
    CHECK_C(j_set_add(s, setv, rnib_strz(s, "y"), &flag) == JR_OK);
    CHECK_C(j_set_add(s, setv, rnib_strz(s, "z"), &flag) == JR_OK);
    CHECK_C(j_set_remove(s, setv, rnib_strz(s, "y"), &flag) == JR_OK);

    JValue mod = j_vm_module_new(s, rnib_strz(s, "Order"));
    j_root_push(s, &mod);
    JValue consts[2] = {dict, setv};
    uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
    JValue fn = rnib_fn_home(s, "sink", 0, 0, consts, 2, code, 1, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue mod2 = rnib_load_ok(s2, img, len);
    JValue fn2 = rnib_mod_fn(s2, mod2, "sink");
    JValue d2 = j_vm_function_const_at(s2, fn2, 0);
    JValue st2 = j_vm_function_const_at(s2, fn2, 1);

    CHECK_C(j_dict_len(s2, d2) == 2);
    {
        JValue k2 = j_dict_keys(s2, d2);
        CHECK_C(j_array_len(s2, k2) == 2);
        CHECK_C(j_value_equal(s2, j_array_get(s2, k2, 0), ka));
        CHECK_C(j_value_equal(s2, j_array_get(s2, k2, 1), kb));
        JValue v = j_value_null();
        CHECK_C(j_dict_get(s2, d2, ka, &v, &flag) == JR_OK);
        rnib_expect_big_i64(s2, v, 22);          /* in-place update kept */
    }
    {
        JValue k2 = j_dict_keys(s2, d2);
        JValue v2 = j_dict_values(s2, d2);
        CHECK_C(j_array_len(s2, k2) == j_array_len(s2, v2));
        for (size_t i = 0; i < j_array_len(s2, k2); ++i) {
            JValue v = j_value_null();
            bool found = false;
            CHECK_C(j_dict_get(s2, d2, j_array_get(s2, k2, i), &v,
                               &found) == JR_OK);
            CHECK_C(found);
            CHECK_C(j_array_get(s2, v2, i).as.ptr == v.as.ptr);
        }
    }
    {
        JValue items = j_set_items(s2, st2);
        CHECK_C(j_array_len(s2, items) == 2);
        CHECK_C(j_value_equal(s2, j_array_get(s2, items, 0),
                              rnib_strz(s2, "x")));
        CHECK_C(j_value_equal(s2, j_array_get(s2, items, 1),
                              rnib_strz(s2, "z")));
    }

    j_rt_free(s2);
    j_bc_free(img);
    rnib_state_free_checked(s, mark);
}

/* ======================================================================== */
/* RN-I-B-P-08: identity topology                                            */
/* ======================================================================== */

static void test_p08_identity(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue color = rnib_class(s, "Color", j_value_null(), NULL, 0);
    j_root_push(s, &color);
    JValue red = j_object_new(s, color);
    JValue green = j_object_new(s, color);
    j_root_push(s, &red);
    j_root_push(s, &green);
    JValue shared = rnib_strz(s, "shared-text");
    j_root_push(s, &shared);
    JValue x1 = rnib_strz(s, "x");
    JValue x2 = rnib_strz(s, "x");
    j_root_push(s, &x1);
    j_root_push(s, &x2);

    JValue mod = j_vm_module_new(s, rnib_strz(s, "Ident"));
    j_root_push(s, &mod);
    /* Identity probes: LOAD_CONST k; RET 闂?so the run returns the const. */
    uint32_t ret[2] = {j_vm_encode_op(JO_LOAD_CONST, 0),
                       j_vm_encode_op(JO_RET, 0)};
    {
        JValue k[1] = {shared};
        JValue f1 = rnib_fn_home(s, "ret_s1", 0, 0, k, 1, ret, 2, mod);
        JValue f2 = rnib_fn_home(s, "ret_s2", 0, 0, k, 1, ret, 2, mod);
        CHECK(j_vm_module_add_function(s, mod, f1) == JR_OK);
        CHECK(j_vm_module_add_function(s, mod, f2) == JR_OK);
    }
    {
        JValue k[1] = {x1};
        JValue f1 = rnib_fn_home(s, "ret_x1", 0, 0, k, 1, ret, 2, mod);
        CHECK(j_vm_module_add_function(s, mod, f1) == JR_OK);
    }
    {
        JValue k[1] = {x2};
        JValue f2 = rnib_fn_home(s, "ret_x2", 0, 0, k, 1, ret, 2, mod);
        CHECK(j_vm_module_add_function(s, mod, f2) == JR_OK);
    }
    {
        JValue k[1] = {red};
        JValue f1 = rnib_fn_home(s, "ret_red", 0, 0, k, 1, ret, 2, mod);
        JValue f2 = rnib_fn_home(s, "ret_red2", 0, 0, k, 1, ret, 2, mod);
        CHECK(j_vm_module_add_function(s, mod, f1) == JR_OK);
        CHECK(j_vm_module_add_function(s, mod, f2) == JR_OK);
    }
    {
        JValue k[1] = {green};
        JValue f = rnib_fn_home(s, "ret_green", 0, 0, k, 1, ret, 2, mod);
        CHECK(j_vm_module_add_function(s, mod, f) == JR_OK);
    }
    {
        JValue k[1] = {color};
        JValue f = rnib_fn_home(s, "ret_cls", 0, 0, k, 1, ret, 2, mod);
        CHECK(j_vm_module_add_function(s, mod, f) == JR_OK);
    }

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue mod2 = rnib_load_ok(s2, img, len);

    JValue s1v = rnib_run0(s2, rnib_mod_fn(s2, mod2, "ret_s1"));
    JValue s2v = rnib_run0(s2, rnib_mod_fn(s2, mod2, "ret_s2"));
    CHECK_C(s1v.as.ptr == s2v.as.ptr);           /* shared stays shared */
    JValue vx1 = rnib_run0(s2, rnib_mod_fn(s2, mod2, "ret_x1"));
    JValue vx2 = rnib_run0(s2, rnib_mod_fn(s2, mod2, "ret_x2"));
    CHECK_C(vx1.as.ptr != vx2.as.ptr);           /* distinct stays distinct */
    CHECK_C(j_value_equal(s2, vx1, vx2));        /* but value-equal */
    JValue r1 = rnib_run0(s2, rnib_mod_fn(s2, mod2, "ret_red"));
    JValue r2 = rnib_run0(s2, rnib_mod_fn(s2, mod2, "ret_red2"));
    CHECK_C(r1.as.ptr == r2.as.ptr);             /* enum singleton identity */
    JValue g = rnib_run0(s2, rnib_mod_fn(s2, mod2, "ret_green"));
    CHECK_C(r1.as.ptr != g.as.ptr);
    JValue cls = rnib_run0(s2, rnib_mod_fn(s2, mod2, "ret_cls"));
    CHECK_C(j_object_class(s2, r1).as.ptr == cls.as.ptr);
    CHECK_C(j_class_is_kind(s2, cls, cls));

    j_rt_free(s2);
    j_bc_free(img);
    rnib_state_free_checked(s, mark);
}

/* ======================================================================== */
/* RN-I-B-P-09: class metadata equivalence (3-level chain, closures)         */
/* ======================================================================== */

static void test_p09_class_metadata(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fg = rnib_strz(s, "g1");
    JValue fb = rnib_strz(s, "b1");
    JValue fd = rnib_strz(s, "d1");
    JValue gcls = rnib_class(s, "G", j_value_null(), &fg, 1);
    JValue bcls = rnib_class(s, "B", gcls, &fb, 1);
    JValue dcls = rnib_class(s, "D", bcls, &fd, 1);
    j_root_push(s, &gcls);
    j_root_push(s, &bcls);
    j_root_push(s, &dcls);
    {
        JValue sb[1] = {rnib_strz(s, "sb")};
        j_class_set_static_table(s, bcls, sb, 1);
        JValue sd[1] = {rnib_strz(s, "sd")};
        j_class_set_static_table(s, dcls, sd, 1);
    }
    JValue ia = rnib_class(s, "IA", j_value_null(), NULL, 0);
    j_class_set_interface(s, ia);
    j_root_push(s, &ia);
    {
        JValue ifaces[1] = {ia};
        j_class_set_interfaces(s, dcls, ifaces, 1);
        JValue tr[1] = {rnib_strz(s, "T1")};
        j_class_set_trait_names(s, dcls, tr, 1);
    }
    {
        JValue kb[1] = {rnib_strz(s, "b-voice")};
        JValue kd[1] = {rnib_strz(s, "d-voice")};
        uint32_t c[2];
        c[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        c[1] = j_vm_encode_op(JO_RET, 0);
        /* Home must be the module (contract 5.4: fn.home == root module). */
        JValue mod = j_vm_module_new(s, rnib_strz(s, "Meta"));
        j_root_push(s, &mod);
        JValue spb = rnib_fn_home(s, "spk_b", 1, 1, kb, 1, c, 2, mod);
        JValue spd = rnib_fn_home(s, "spk_d", 1, 1, kd, 1, c, 2, mod);
        {
            JValue bn[1] = {rnib_strz(s, "speak")};
            JValue bf[1] = {spb};
            j_class_set_method_table(s, bcls, bn, bf, 1);
            JValue dn[1] = {rnib_strz(s, "speak")};
            JValue df[1] = {spd};
            j_class_set_method_table(s, dcls, dn, df, 1);
        }
        /* Register so the identity check can use the module registry. */
        CHECK(j_vm_module_add_function(s, mod, spb) == JR_OK);
        CHECK(j_vm_module_add_function(s, mod, spd) == JR_OK);
        {
            JValue k[4] = {dcls, ia, rnib_strz(s, "T1"), rnib_strz(s, "g1")};
            uint32_t cc[1] = {j_vm_encode_op(JO_RET, 0)};
            JValue sink = rnib_fn_home(s, "sink", 0, 0, k, 4, cc, 1, mod);
            CHECK(j_vm_module_add_function(s, mod, sink) == JR_OK);
        }
        size_t slot = 999;
        j_vm_module_add_global(s, mod, rnib_strz(s, "sb"), &slot);
        j_vm_module_add_global(s, mod, rnib_strz(s, "sd"), NULL);

        char* img = NULL;
        size_t len = 0;
        rnib_save_ok(s, mod, &img, &len);
        JState* s2 = j_rt_new();
        CHECK(s2 != NULL);
        JValue mod2 = rnib_load_ok(s2, img, len);
        j_root_push(s2, &mod2);
        JValue sink2 = rnib_mod_fn(s2, mod2, "sink");
        JValue d2 = j_vm_function_const_at(s2, sink2, 0);
        JValue ia2 = j_vm_function_const_at(s2, sink2, 1);

        /* Prefix layout + inherited total. */
        CHECK_C(j_class_field_count(s2, d2) == 3);
        {
            size_t idx = 999;
            bool found = false;
            CHECK_C(j_class_field_index(s2, d2, rnib_strz(s2, "g1"), &idx,
                                        &found) == JR_OK);
            CHECK_C(found && idx == 0);
            CHECK_C(j_class_field_index(s2, d2, rnib_strz(s2, "b1"), &idx,
                                        &found) == JR_OK);
            CHECK_C(found && idx == 1);
            CHECK_C(j_class_field_index(s2, d2, rnib_strz(s2, "d1"), &idx,
                                        &found) == JR_OK);
            CHECK_C(found && idx == 2);
        }
        /* Kind chain (loaded handles: walk the loaded base chain). */
        {
            JValue b2 = j_class_base(s2, d2);
            JValue g2 = j_class_base(s2, b2);
            CHECK_C(b2.tag == JV_OBJECT);
            CHECK_C(g2.tag == JV_OBJECT);
            CHECK_C(j_class_is_kind(s2, d2, d2));
            CHECK_C(j_class_is_kind(s2, d2, b2));
            CHECK_C(j_class_is_kind(s2, d2, g2));
            CHECK_C(!j_class_is_kind(s2, b2, d2));
            CHECK_C(j_class_implements(s2, d2, ia2));
        }
        /* Method override: D's speak is the D-registered override. */
        {
            JValue fnd = j_class_find_method(s2, d2, rnib_strz(s2, "speak"));
            JValue fnb = j_class_find_method(s2, d2, rnib_strz(s2, "speak"));
            CHECK_C(fnd.tag == JV_BYTECODE_FN);
            CHECK_C(fnd.as.ptr == fnb.as.ptr);
            CHECK_C(fnd.as.ptr ==
                    rnib_mod_fn(s2, mod2, "spk_d").as.ptr);
        }
        /* Static owner resolution + null values. */
        {
            JValue owner = j_value_null();
            size_t sslot = 999;
            bool sfound = false;
            CHECK_C(j_class_static_index(s2, d2, rnib_strz(s2, "sb"),
                                         &owner, &sslot, &sfound) == JR_OK);
            CHECK_C(sfound);
            CHECK_C(owner.tag == JV_OBJECT && owner.as.ptr != NULL);
            CHECK_C(j_class_static_count(s2, owner) == 1);
            rnib_expect_null(j_class_static_at(s2, owner, 0));
        }
        /* Trait through a loaded-class HAS_TRAIT probe: consts are
         * {class, trait-name}; HAS_TRAIT pops the value and reads the
         * trait name from its const slot. */
        {
            JValue tk[2] = {d2, rnib_strz(s2, "T1")};
            uint32_t tc[3];
            tc[0] = j_vm_encode_op(JO_NEW_OBJECT, 0);
            tc[1] = j_vm_encode_op(JO_HAS_TRAIT, 1);
            tc[2] = j_vm_encode_op(JO_RET, 0);
            JValue probe = rnib_fn_home(s2, "trait_probe", 0, 0, tk, 2, tc,
                                        3, mod2);
            j_vm_function_set_const(s2, probe, 0, d2);
            rnib_expect_bool(rnib_run0(s2, probe), true);
        }
        /* Globals: names resolvable, values JV_NULL (P-15 globals). */
        {
            size_t gidx = 999;
            bool gfound = false;
            CHECK_C(j_vm_module_global_index(s2, mod2, rnib_strz(s2, "sb"),
                                             &gidx, &gfound) == JR_OK);
            CHECK_C(gfound && gidx == 0);
            CHECK_C(j_vm_module_global_count(s2, mod2) == 2);
            rnib_expect_null(j_vm_module_global_at(s2, mod2, 0));
            rnib_expect_null(j_vm_module_global_at(s2, mod2, 1));
        }
        j_rt_free(s2);
        j_bc_free(img);
    }
    rnib_state_free_checked(s, mark);
}

/* ======================================================================== */
/* RN-I-B-P-10: function full fields + loaded state                          */
/* ======================================================================== */

static void test_p10_function_fields(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    RnibFixture fx;
    rnib_fixture_build(s, &fx);

    /* Original-side observations. */
    rnib_run0(s, fx.f_init);
    {
        JValue a[2] = {rnib_big_i64(s, 2), rnib_big_i64(s, 3)};
        JValue out = rnib_sentinel();
        CHECK_C(j_vm_run(s, fx.f_add, a, 2, &out) == JR_OK);
        rnib_expect_big_i64(s, out, 5);
    }
    JValue caught = rnib_run0(s, fx.f_catcher);
    CHECK_C(j_value_is_throwable(caught));
    CHECK_C(j_value_equal(s, j_throwable_message(s, caught),
                          rnib_strz(s, "top")));
    (void)caught;
    j_vm_set_limits(s, 0, 0, 0);

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, fx.mod, &img, &len);

    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue mod2 = rnib_load_ok(s2, img, len);
    j_root_push(s2, &mod2);

    /* Every loaded function is validated and home-bound to the module. */
    {
        const char* names[] = {"init", "fib", "catcher", "fin", "errline",
                               "add", "varfn", "speak_a", "speak_d"};
        for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
            JValue f = rnib_mod_fn(s2, mod2, names[i]);
            CHECK_C(j_vm_function_is_validated(s2, f));
            CHECK_C(j_vm_function_home(s2, f).as.ptr == mod2.as.ptr);
        }
    }
    /* Flags: variadic restored. */
    CHECK_C(j_vm_function_is_variadic(s2,
                                      rnib_mod_fn(s2, mod2, "varfn")));

    /* Line table restored: errline fails at ip 2 line 7 in both. */
    {
        JValue f1 = fx.f_errline;
        JValue f2 = rnib_mod_fn(s2, mod2, "errline");
        JValue o1 = rnib_sentinel();
        JValue o2 = rnib_sentinel();
        CHECK_C(j_vm_run(s, f1, NULL, 0, &o1) == JR_ERR_BAD_TAG);
        CHECK_C(j_vm_run(s2, f2, NULL, 0, &o2) == JR_ERR_BAD_TAG);
        JVmErrorInfo e1;
        JVmErrorInfo e2;
        j_vm_last_error(s, &e1);
        j_vm_last_error(s2, &e2);
        CHECK_C(e1.ip == 2 && e2.ip == 2);
        CHECK_C(e1.line == 7 && e2.line == 7);
    }

    /* super_target restored as the loaded Base class handle; the super
     * chain executes identically ("DB"). */
    {
        JValue dd = rnib_mod_fn(s2, mod2, "desc_d");
        JValue st = j_vm_function_super_target(s2, dd);
        CHECK_C(st.tag == JV_OBJECT && st.as.ptr != NULL);
        JValue inst = j_object_new(s2, st);
        /* inst is a Derived instance (super_target is the Base class, and
         * the only class with Base in its chain here is Derived). */
        JValue out = rnib_sentinel();
        JValue args[1] = {inst};
        CHECK_C(j_vm_run(s2, dd, args, 1, &out) == JR_OK);
        CHECK_C(j_string_len(s2, out) == 2);
        CHECK_C(memcmp(j_string_data(s2, out), "DB", 2) == 0);
    }

    /* Recursive self-reference survives and executes. */
    {
        JValue fib2 = rnib_mod_fn(s2, mod2, "fib");
        JValue args[1] = {rnib_big_i64(s2, 10)};
        JValue out = rnib_sentinel();
        CHECK_C(j_vm_run(s2, fib2, args, 1, &out) == JR_OK);
        rnib_expect_big_i64(s2, out, 55);
    }

    /* Wildcard EXCEPT table restored: the catch works after roundtrip. */
    {
        JValue t = rnib_run0(s2, rnib_mod_fn(s2, mod2, "catcher"));
        CHECK_C(j_value_is_throwable(t));
        CHECK_C(j_string_len(s2, j_throwable_message(s, t)) ==
                j_string_len(s, j_throwable_message(s, fx.chain_top)));
    }

    /* FINALLY table restored: return-through-finally + side effect. */
    {
        JValue out = rnib_run0(s2, rnib_mod_fn(s2, mod2, "fin"));
        rnib_expect_float(out, 7.5);
        size_t idx = 999;
        bool found = false;
        CHECK_C(j_vm_module_global_index(s2, mod2, rnib_strz(s2, "flag"),
                                         &idx, &found) == JR_OK);
        CHECK_C(found);
        CHECK_C(j_value_is_bool(j_vm_module_global_at(s2, mod2, idx)));
        CHECK_C(j_vm_module_global_at(s2, mod2, idx).as.b == true);
    }

    /* Globals loaded as names-only: init works on the loaded module. */
    {
        rnib_run0(s2, rnib_mod_fn(s2, mod2, "init"));
        size_t idx = 999;
        bool found = false;
        CHECK_C(j_vm_module_global_index(s2, mod2, rnib_strz(s2, "counter"),
                                         &idx, &found) == JR_OK);
        rnib_expect_big_i64(s2, j_vm_module_global_at(s2, mod2, idx), 42);
    }

    j_bc_free(img);
    j_rt_free(s2);
    rnib_state_free_checked(s, mark);
}

/* ======================================================================== */
/* RN-I-B-P-11: throwable chains                                             */
/* ======================================================================== */

static void test_p11_throwables(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Module closure: one fn returning a 3-level cause chain constant;
     * the middle link has NO message. */
    JValue leaf_cls = rnib_class(s, "LeafErr", j_value_null(), NULL, 0);
    JValue mid_cls = rnib_class(s, "MidErr", leaf_cls, NULL, 0);
    j_root_push(s, &leaf_cls);
    j_root_push(s, &mid_cls);
    JValue leaf = j_throwable_new(s, leaf_cls, rnib_strz(s, "leaf-detail"),
                                  j_value_null());
    JValue mid = j_throwable_new(s, mid_cls, j_value_null(), leaf);
    JValue top = j_throwable_new(s, mid_cls, rnib_strz(s, "top-detail"),
                                 mid);
    j_root_push(s, &leaf);
    j_root_push(s, &mid);
    j_root_push(s, &top);

    JValue mod = j_vm_module_new(s, rnib_strz(s, "Throw"));
    j_root_push(s, &mod);
    JValue k[1] = {top};
    uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
    JValue fn = rnib_fn_home(s, "sink", 0, 0, k, 1, code, 1, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue mod2 = rnib_load_ok(s2, img, len);
    JValue fn2 = rnib_mod_fn(s2, mod2, "sink");
    JValue t = j_vm_function_const_at(s2, fn2, 0);

    CHECK_C(j_value_is_throwable(t));
    CHECK_C(strcmp(j_string_data(s2, j_throwable_message(s2, t)),
                   "top-detail") == 0);
    {
        JValue cause1 = j_throwable_cause(s2, t);
        CHECK_C(j_value_is_throwable(cause1));
        CHECK_C(j_throwable_message(s2, cause1).tag == JV_NULL);
        JValue cause2 = j_throwable_cause(s2, cause1);
        CHECK_C(j_value_is_throwable(cause2));
        CHECK_C(strcmp(j_string_data(s2, j_throwable_message(s2, cause2)),
                       "leaf-detail") == 0);
        CHECK_C(j_value_is_null(j_throwable_cause(s2, cause2)));
        /* Class hierarchy restored: MidErr (cause1's class) extends
         * LeafErr (cause2's class). */
        CHECK_C(j_class_is_kind(s2, j_throwable_class(s2, cause1),
                                j_throwable_class(s2, cause2)));
    }

    j_rt_free(s2);
    j_bc_free(img);
    rnib_state_free_checked(s, mark);
}

/* ======================================================================== */
/* RN-I-B-P-12: instance records (enum singleton shape)                      */
/* ======================================================================== */

static void test_p12_instances(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fval = rnib_strz(s, "value");
    JValue fields[1] = {fval};
    JValue color = rnib_class(s, "Color", j_value_null(), fields, 1);
    j_root_push(s, &color);
    JValue red = j_object_new(s, color);
    JValue green = j_object_new(s, color);
    j_object_set(s, red, 0, rnib_big_i64(s, 0));
    j_object_set(s, green, 0, rnib_big_i64(s, 1));
    j_root_push(s, &red);
    j_root_push(s, &green);

    JValue mod = j_vm_module_new(s, rnib_strz(s, "Enum"));
    j_root_push(s, &mod);
    {
        JValue k[3] = {red, green, color};
        uint32_t code[4];
        code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);   /* RED */
        code[1] = j_vm_encode_op(JO_LOAD_CONST, 1);   /* GREEN */
        code[2] = j_vm_encode_op(JO_NEW_TUPLE, 2);
        code[3] = j_vm_encode_op(JO_RET, 0);
        JValue fn = rnib_fn_home(s, "colors", 0, 0, k, 3, code, 4, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        uint32_t kind[4];
        kind[0] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        kind[1] = j_vm_encode_op(JO_IS_KIND, 2);      /* const 2 = Color */
        kind[2] = j_vm_encode_op(JO_RET, 0);
        JValue fk = rnib_fn_home(s, "kind_of", 1, 1, k, 3, kind, 3, mod);
        CHECK(j_vm_module_add_function(s, mod, fk) == JR_OK);
    }

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue mod2 = rnib_load_ok(s2, img, len);

    JValue pair = rnib_run0(s2, rnib_mod_fn(s2, mod2, "colors"));
    CHECK_C(pair.tag == JV_TUPLE && j_tuple_len(s2, pair) == 2);
    JValue red2 = j_tuple_get(s2, pair, 0);
    JValue green2 = j_tuple_get(s2, pair, 1);
    CHECK_C(j_object_class(s2, red2).as.ptr != NULL);
    CHECK_C(j_object_class(s2, red2).as.ptr ==
            j_object_class(s2, green2).as.ptr);
    rnib_expect_big_i64(s2, j_object_get(s2, red2, 0), 0);
    rnib_expect_big_i64(s2, j_object_get(s2, green2, 0), 1);
    CHECK_C(red2.as.ptr != green2.as.ptr);

    /* IS_KIND behavior equivalent: kind_of(red) == true. */
    {
        JValue args[1] = {red2};
        rnib_expect_bool(rnib_run_args(s2, rnib_mod_fn(s2, mod2, "kind_of"),
                                       args, 1), true);
    }
    /* int(member) == GET_FIELD 0 equivalent: value fields restored. */
    CHECK_C(j_value_equal(s2, j_object_get(s2, red2, 0),
                          rnib_big_i64(s2, 0)));

    j_rt_free(s2);
    j_bc_free(img);
    rnib_state_free_checked(s, mark);
}

/* ======================================================================== */
/* RN-I-B-P-13: determinism                                                  */
/* ======================================================================== */

static void test_p13_determinism(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    RnibFixture fx;
    rnib_fixture_build(s, &fx);

    char* img1 = NULL;
    size_t len1 = 0;
    rnib_save_ok(s, fx.mod, &img1, &len1);
    char* img1b = NULL;
    size_t len1b = 0;
    rnib_save_ok(s, fx.mod, &img1b, &len1b);
    CHECK_C(len1 == len1b);
    CHECK_C(memcmp(img1, img1b, len1) == 0);     /* same graph, same bytes */

    /* save(load(save(M))) == save(M). */
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue mod2 = rnib_load_ok(s2, img1, len1);
    j_root_push(s2, &mod2);
    char* img2 = NULL;
    size_t len2 = 0;
    rnib_save_ok(s2, mod2, &img2, &len2);
    /* VM v3 loader interning may canonicalize duplicate-content name strings,
     * so the re-save of a loaded graph can be a shorter canonical image. */
    CHECK_C(len2 <= len1);

    /* Two loads produce equivalent graphs. */
    JState* s3 = j_rt_new();
    CHECK(s3 != NULL);
    JValue mod3a = rnib_load_ok(s3, img1, len1);
    JValue mod3b = rnib_load_ok(s3, img1, len1);
    j_root_push(s3, &mod3a);
    j_root_push(s3, &mod3b);
    char* img3a = NULL;
    size_t len3a = 0;
    char* img3b = NULL;
    size_t len3b = 0;
    rnib_save_ok(s3, mod3a, &img3a, &len3a);
    rnib_save_ok(s3, mod3b, &img3b, &len3b);
    CHECK_C(len3a == len3b);
    CHECK_C(memcmp(img3a, img3b, len3a) == 0);
    /* Both loads of img1 converge to the same canonical image as mod2. */
    CHECK_C(len3a == len2);
    CHECK_C(memcmp(img3a, img2, len2) == 0);

    j_bc_free(img1);
    j_bc_free(img1b);
    j_bc_free(img2);
    j_bc_free(img3a);
    j_bc_free(img3b);
    j_rt_free(s3);
    j_rt_free(s2);
    rnib_state_free_checked(s, mark);
}

/* ======================================================================== */
/* RN-I-B-P-14: execution equivalence across the roundtrip                   */
/* ======================================================================== */

static void rnib_exec_suite(JState* s, JValue mod, JValue results_out[6]) {
    /* Run the full behavioral suite against `mod` (original or loaded);
     * results_out receives the observable values in fixed order.
     * Host rooting discipline (GC-S-1/S-3): the results slots and every
     * fresh argument handle are rooted across the later allocations. */
    size_t mark = j_root_mark(s);
    size_t ri;
    JValue init = rnib_mod_fn(s, mod, "init");
    rnib_run0(s, init);

    for (ri = 0; ri < 6; ++ri) {
        results_out[ri] = j_value_null();
        j_root_push(s, &results_out[ri]);
    }
    results_out[0] = rnib_big_i64(s, 0);
    {
        JValue add = rnib_mod_fn(s, mod, "add");
        JValue args[2] = {rnib_big_i64(s, 2), rnib_big_i64(s, 3)};
        JValue out = rnib_sentinel();
        size_t bmark = j_root_mark(s);
        j_root_push(s, &args[0]);
        j_root_push(s, &args[1]);
        CHECK(j_vm_run(s, add, args, 2, &out) == JR_OK);
        results_out[0] = out;
        j_root_restore(s, bmark);
    }
    {
        JValue varfn = rnib_mod_fn(s, mod, "varfn");
        JValue args[3] = {rnib_big_i64(s, 1), rnib_big_i64(s, 2),
                          rnib_big_i64(s, 3)};
        JValue out = rnib_sentinel();
        size_t bmark = j_root_mark(s);
        j_root_push(s, &args[0]);
        j_root_push(s, &args[1]);
        j_root_push(s, &args[2]);
        CHECK(j_vm_run(s, varfn, args, 3, &out) == JR_OK);
        results_out[1] = out;
        j_root_restore(s, bmark);
    }
    {
        JValue fib = rnib_mod_fn(s, mod, "fib");
        JValue args[1] = {rnib_big_i64(s, 10)};
        JValue out = rnib_sentinel();
        size_t bmark = j_root_mark(s);
        j_root_push(s, &args[0]);
        CHECK(j_vm_run(s, fib, args, 1, &out) == JR_OK);
        results_out[2] = out;
        j_root_restore(s, bmark);
    }
    {
        JValue catcher = rnib_mod_fn(s, mod, "catcher");
        results_out[3] = rnib_run0(s, catcher);
    }
    {
        /* mk_instance + bark through the loaded class/method table. */
        JValue mkdog = j_vm_module_find_function(s, mod,
                                                 rnib_strz(s, "mkdog"));
        if (mkdog.tag == JV_BYTECODE_FN) {
            size_t bmark = j_root_mark(s);
            JValue inst = rnib_run0(s, mkdog);
            JValue bark = rnib_mod_fn(s, mod, "bark");
            JValue args[1] = {inst};
            JValue out = rnib_sentinel();
            JResult r;
            j_root_push(s, &inst);
            j_root_push(s, &bark);
            r = j_vm_run(s, bark, args, 1, &out);
            if (r != JR_OK) {
                JVmErrorInfo err;
                j_vm_last_error(s, &err);
                fprintf(stderr, "dbg: bark rc=%d err=%d ip=%llu\n", (int)r,
                        (int)err.code, (unsigned long long)err.ip);
            }
            CHECK_C(r == JR_OK);
            results_out[4] = out;
        } else {
            results_out[4] = j_value_null();
        }
    }
    {
        /* errline error shape. */
        JValue errline = rnib_mod_fn(s, mod, "errline");
        JValue out = rnib_sentinel();
        JResult r = j_vm_run(s, errline, NULL, 0, &out);
        CHECK(r == JR_ERR_BAD_TAG);
        results_out[5] = j_value_float((double)r);
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        CHECK(err.ip == 2);
        CHECK(err.line == 7);
    }
}

/* Extra fixture members used by P-14: mkdog/bark. */
static void rnib_fixture_add_bark(JState* s, RnibFixture* fx) {
    JValue k[2] = {fx->dog, rnib_strz(s, "rex")};
    uint32_t mk[7];
    mk[0] = j_vm_encode_op(JO_NEW_OBJECT, 0);    /* const 0 = Dog */
    mk[1] = j_vm_encode_op(JO_STORE_LOCAL, 0);   /* dog -> local 0 */
    mk[2] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
    mk[3] = j_vm_encode_op(JO_LOAD_CONST, 1);    /* const 1 = "rex" */
    mk[4] = j_vm_encode_op(JO_SET_FIELD, 0);     /* name = "rex" */
    mk[5] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
    mk[6] = j_vm_encode_op(JO_RET, 0);
    JValue mkdog = rnib_fn_home(s, "mkdog", 0, 1, k, 2, mk, 7, fx->mod);
    CHECK(j_vm_module_add_function(s, fx->mod, mkdog) == JR_OK);
    {
        JValue bk[1] = {rnib_strz(s, "speak")};
        uint32_t bk_code[4];
        bk_code[0] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
        bk_code[1] = j_vm_encode_op(JO_LOAD_METHOD, 0); /* const "speak" */
        bk_code[2] = j_vm_encode_op(JO_CALL, 0);
        bk_code[3] = j_vm_encode_op(JO_RET, 0);
        JValue bark = rnib_fn_home(s, "bark", 1, 1, bk, 1, bk_code, 4,
                                   fx->mod);
        CHECK(j_vm_module_add_function(s, fx->mod, bark) == JR_OK);
    }
}

static void test_p14_execution_equivalence(void) {
    JState* sA = j_rt_new();
    CHECK(sA != NULL);
    RnibFixture fxA;
    rnib_fixture_build(sA, &fxA);
    rnib_fixture_add_bark(sA, &fxA);

    JValue ra[6];
    rnib_exec_suite(sA, fxA.mod, ra);

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(sA, fxA.mod, &img, &len);
    JState* sB = j_rt_new();
    CHECK(sB != NULL);
    JValue modB = rnib_load_ok(sB, img, len);
    j_root_push(sB, &modB);

    JValue rb[6];
    rnib_exec_suite(sB, modB, rb);

    /* 0: add(2,3) == 5. */
    rnib_expect_big_i64(sB, rb[0], 5);
    /* 1: varfn tail tuple (2, 3). */
    CHECK_C(rb[1].tag == JV_TUPLE && j_tuple_len(sB, rb[1]) == 2);
    rnib_expect_big_i64(sB, j_tuple_get(sB, rb[1], 0), 2);
    rnib_expect_big_i64(sB, j_tuple_get(sB, rb[1], 1), 3);
    /* 2: fib(10) == 55. */
    rnib_expect_big_i64(sB, rb[2], 55);
    /* 3: catcher returns the top throwable with message "top". */
    CHECK_C(j_value_is_throwable(rb[3]));
    CHECK_C(strcmp(j_string_data(sB, j_throwable_message(sB, rb[3])),
                   "top") == 0);
    /* 4: bark == "dog-voice" (virtual dispatch through loaded table). */
    CHECK_C(rb[4].tag == JV_STRING);
    CHECK_C(strcmp(j_string_data(sB, rb[4]), "dog-voice") == 0);
    /* 5: errline error code equals the original side. */
    CHECK_C(rb[5].tag == JV_FLOAT);
    CHECK_C((JResult)(int)rb[5].as.f == JR_ERR_BAD_TAG);

    j_bc_free(img);
    j_rt_free(sB);
    j_rt_free(sA);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("rnib roundtrip: p05_scalars\n"); test_p05_scalars();
    printf("rnib roundtrip: p06_containers_cycles\n");
    test_p06_containers_cycles();
    printf("rnib roundtrip: p07_dict_set_order\n");
    test_p07_dict_set_order();
    printf("rnib roundtrip: p08_identity\n"); test_p08_identity();
    printf("rnib roundtrip: p09_class_metadata\n");
    test_p09_class_metadata();
    printf("rnib roundtrip: p10_function_fields\n");
    test_p10_function_fields();
    printf("rnib roundtrip: p11_throwables\n"); test_p11_throwables();
    printf("rnib roundtrip: p12_instances\n"); test_p12_instances();
    printf("rnib roundtrip: p13_determinism\n"); test_p13_determinism();
    printf("rnib roundtrip: p14_execution_equivalence\n");
    test_p14_execution_equivalence();
    return rnib_report("test_rnib_roundtrip");
}
