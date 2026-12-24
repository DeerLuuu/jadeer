/* Independent verification: RN-I-A method tables and dispatch (LOAD_METHOD/
 * LOAD_SUPER/OBJ_METHOD bound methods/CALL_TUPLE/variadics/native methods,
 * method-call exception paths, frozen call conventions).
 *
 * Contract: docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md sections 6/8 and
 * matrix rows RN-I-A-P-17..24 / RN-I-A-N-10..13. Handwritten bytecode +
 * builder setters (set_method_table/set_super_target/set_variadic/set_home
 * is exercised in test_rnia_global.c). The "method table rejects callable"
 * abort mode lives in test_rnia_object.c (RN-I-A-P-23). */
#include "rnia_check.h"

/* Receiver probe: records the object identity of the first argument. */
static void* g_probe_recv = NULL;
static size_t g_probe_argc = 999;
static JValue g_probe_arg0;
static JValue g_probe_take;
static size_t g_nvar_argc = 999;

static void probe_reset(void) {
    g_probe_recv = NULL;
    g_probe_argc = 999;
    g_probe_arg0 = j_value_null();
    g_probe_take = j_value_null();
    g_nvar_argc = 999;
}

static JResult cb_probe(JState* s, const JValue* args, size_t argc,
                        JValue* out) {
    (void)s;
    g_probe_argc = argc;
    g_probe_arg0 = (argc > 0) ? args[0] : j_value_null();
    *out = j_value_null();
    return JR_OK;
}

/* Native method: receives exactly its declared argument (the receiver is
 * never injected; contract 6.3 case 2). */
static JResult cb_getx(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)s;
    g_probe_argc = argc;
    g_probe_arg0 = (argc > 0) ? args[0] : j_value_null();
    *out = j_value_float(42.5);
    return JR_OK;
}

/* Native variadic method (records the raw argc it was handed). */
static JResult cb_nvar(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)s;
    (void)args;
    g_nvar_argc = argc;
    *out = j_value_null();
    return JR_OK;
}

/* Native method that throws a language exception through the JR_ERR_THROWN
 * bridge (contract 6.6). */
static JValue g_boom_throwable;

static JResult cb_boom(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = g_boom_throwable;
    return JR_ERR_THROWN;
}

/* Log helper for the finally-through-method-chain case. */
static char g_log[16];
static size_t g_log_len = 0;

static void log_reset(void) {
    g_log_len = 0;
    g_log[0] = '\0';
}

static void log_expect(const char* expected) {
    CHECK_C(g_log_len == strlen(expected));
    CHECK_C(strcmp(g_log, expected) == 0);
}

static JResult cb_mark(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)s;
    CHECK(argc == 1);
    CHECK(args[0].tag == JV_FLOAT);
    CHECK(g_log_len + 1 < sizeof g_log);
    g_log[g_log_len++] = (char)(int)args[0].as.f;
    g_log[g_log_len] = '\0';
    *out = j_value_null();
    return JR_OK;
}

/* ---- shared class graph for speak/describe ----
 * Grand(name) <- Base(touched) <- Derived; each level overrides speak;
 * describe exists on Grand/Base/Derived with per-level super targets. */

static JValue make_graph(JState* s, JValue* out_grand, JValue* out_base,
                         JValue* out_der, JValue* out_dspeak,
                         JValue* out_bdesc, JValue* out_ddesc,
                         JValue* out_gdesc) {
    JValue fname = rnia_strz(s, "name");
    JValue ftouch = rnia_strz(s, "touched");
    JValue grand_fields[1] = {fname};
    JValue base_fields[1] = {ftouch};

    JValue grand = j_class_new(s, rnia_strz(s, "Grand"), j_value_null(),
                               grand_fields, 1);
    JValue base = j_class_new(s, rnia_strz(s, "Base"), grand, base_fields, 1);
    JValue der = j_class_new(s, rnia_strz(s, "Derived"), base, NULL, 0);

    /* speak: returns a level marker string. */
    struct {
        const char* cls_name;
        const char* ret;
    } sp[3] = {
        {"Grand", "g"},
        {"Base", "b"},
        {"Derived", "d"},
    };
    JValue speak_fns[3];
    for (size_t i = 0; i < 3; ++i) {
        JValue k[1];
        k[0] = rnia_strz(s, sp[i].ret);
        uint32_t code[2];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_RET, 0);
        char name[24];
        (void)snprintf(name, sizeof name, "speak_%s", sp[i].cls_name);
        speak_fns[i] = rnia_fn(s, name, 1, 1, k, 1, code, 2);
    }

    /* Grand.describe: "G". */
    JValue gk[1];
    gk[0] = rnia_strz(s, "G");
    uint32_t gcode[2];
    gcode[0] = rnia_u(JO_LOAD_CONST, 0);
    gcode[1] = rnia_u(JO_RET, 0);
    JValue gdesc = rnia_fn(s, "describe_Grand", 1, 1, gk, 1, gcode, 2);

    /* Base.describe: touches self (receiver injection proof), then
     * "B" + super.  super target = Grand. */
    JValue bk[2];
    bk[0] = j_value_bool(true);
    bk[1] = rnia_strz(s, "B");
    JValue name_const = rnia_strz(s, "describe");
    JValue speak_name = rnia_strz(s, "speak");
    JValue bkk[3] = {bk[0], bk[1], name_const};
    uint32_t bcode[9];
    bcode[0] = rnia_u(JO_LOAD_LOCAL, 0);         /* self */
    bcode[1] = rnia_u(JO_LOAD_CONST, 0);         /* true */
    bcode[2] = rnia_u(JO_SET_FIELD, 1);          /* self.touched = true */
    bcode[3] = rnia_u(JO_LOAD_CONST, 1);         /* "B" */
    bcode[4] = rnia_u(JO_LOAD_LOCAL, 0);         /* self */
    bcode[5] = rnia_u(JO_LOAD_SUPER, 2);         /* const "describe" */
    bcode[6] = rnia_u(JO_CALL, 0);               /* -> "G" */
    bcode[7] = rnia_u(JO_STR_CONCAT, 0);         /* "BG" */
    bcode[8] = rnia_u(JO_RET, 0);
    JValue bdesc = rnia_fn(s, "describe_Base", 1, 1, bkk, 3, bcode, 9);
    j_vm_function_set_super_target(s, bdesc, grand);

    /* Derived.describe: "D" + super (target = Base). */
    JValue dk[2];
    dk[0] = rnia_strz(s, "D");
    dk[1] = name_const;
    uint32_t dcode[6];
    dcode[0] = rnia_u(JO_LOAD_CONST, 0);         /* "D" */
    dcode[1] = rnia_u(JO_LOAD_LOCAL, 0);         /* self */
    dcode[2] = rnia_u(JO_LOAD_SUPER, 1);         /* const "describe" */
    dcode[3] = rnia_u(JO_CALL, 0);               /* -> "BG" */
    dcode[4] = rnia_u(JO_STR_CONCAT, 0);         /* "DBG" */
    dcode[5] = rnia_u(JO_RET, 0);
    JValue ddesc = rnia_fn(s, "describe_Derived", 1, 1, dk, 2, dcode, 6);
    j_vm_function_set_super_target(s, ddesc, base);

    /* Method tables: chain lookup is by class position, not entry order. */
    {
        JValue dname = rnia_strz(s, "describe");
        JValue gn3[2];
        gn3[0] = speak_name;
        gn3[1] = dname;
        JValue gf3[2];
        gf3[0] = speak_fns[0];
        gf3[1] = gdesc;
        j_class_set_method_table(s, grand, gn3, gf3, 2);
    }
    {
        JValue dname = rnia_strz(s, "describe");
        JValue bn[2];
        bn[0] = speak_name;
        bn[1] = dname;
        JValue bf[2];
        bf[0] = speak_fns[1];
        bf[1] = bdesc;
        j_class_set_method_table(s, base, bn, bf, 2);
    }
    {
        JValue dname = rnia_strz(s, "describe");
        JValue dn[2];
        dn[0] = speak_name;
        dn[1] = dname;
        JValue df[2];
        df[0] = speak_fns[2];
        df[1] = ddesc;
        j_class_set_method_table(s, der, dn, df, 2);
    }

    *out_grand = grand;
    *out_base = base;
    *out_der = der;
    if (out_dspeak) *out_dspeak = speak_fns[2];
    if (out_bdesc) *out_bdesc = bdesc;
    if (out_ddesc) *out_ddesc = ddesc;
    if (out_gdesc) *out_gdesc = gdesc;
    return der;
}

/* ---- RN-I-A-P-17: virtual dispatch through the runtime class ---- */

static void test_p17_virtual_dispatch(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    probe_reset();

    JValue grand, base, der;
    JValue der_cls = make_graph(s, &grand, &base, &der, NULL, NULL, NULL,
                                NULL);
    j_root_push(s, &grand);
    j_root_push(s, &base);
    j_root_push(s, &der);

    JValue inst_d = j_object_new(s, der_cls);
    JValue inst_b = j_object_new(s, base);
    JValue inst_g = j_object_new(s, grand);
    j_root_push(s, &inst_d);
    j_root_push(s, &inst_b);
    j_root_push(s, &inst_g);

    uint32_t code[4];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_LOAD_METHOD, 1);
    code[2] = rnia_u(JO_CALL, 0);
    code[3] = rnia_u(JO_RET, 0);
    JValue speak_name = rnia_strz(s, "speak");

    struct {
        JValue inst;
        const char* expected;
        const char* name;
    } cases[3] = {
        {inst_d, "d", "vs_d"},
        {inst_b, "b", "vs_b"},
        {inst_g, "g", "vs_g"},
    };
    for (size_t i = 0; i < 3; ++i) {
        JValue k[2];
        k[0] = cases[i].inst;
        k[1] = speak_name;
        JValue fn = rnia_fn(s, cases[i].name, 0, 0, k, 2, code, 4);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.tag == JV_STRING);
        CHECK_C(strcmp(j_string_data(s, out), cases[i].expected) == 0);
    }

    /* Chain lookup nearest-first: a fresh three-level chain where only
     * Base defines "b_only"; the derived instance finds it through the
     * chain, and the derived instance's "speak" resolves to the nearest
     * owner (Base), shadowing Grand. */
    {
        JValue bonly_name = rnia_strz(s, "b_only");
        JValue gk[1];
        gk[0] = rnia_strz(s, "G2");
        JValue bkk[1];
        bkk[0] = rnia_strz(s, "B2");
        JValue bok[1];
        bok[0] = rnia_strz(s, "BONLY");
        uint32_t ccode[2];
        ccode[0] = rnia_u(JO_LOAD_CONST, 0);
        ccode[1] = rnia_u(JO_RET, 0);
        JValue grand2 = j_class_new(s, rnia_strz(s, "G2"), j_value_null(),
                                    NULL, 0);
        JValue base2 = j_class_new(s, rnia_strz(s, "B2"), grand2, NULL, 0);
        JValue der2 = j_class_new(s, rnia_strz(s, "D2"), base2, NULL, 0);
        JValue gspeak = rnia_fn(s, "speak_g2", 1, 1, gk, 1, ccode, 2);
        JValue bspeak = rnia_fn(s, "speak_b2", 1, 1, bkk, 1, ccode, 2);
        JValue bonly = rnia_fn(s, "b_only", 1, 1, bok, 1, ccode, 2);
        JValue gn[1];
        gn[0] = rnia_strz(s, "speak");
        JValue gf[1];
        gf[0] = gspeak;
        j_class_set_method_table(s, grand2, gn, gf, 1);
        JValue speak_name2 = rnia_strz(s, "speak");
        JValue bn[2];
        bn[0] = speak_name2;
        bn[1] = bonly_name;
        JValue bf[2];
        bf[0] = bspeak;
        bf[1] = bonly;
        j_class_set_method_table(s, base2, bn, bf, 2);
        JValue dinst2 = j_object_new(s, der2);
        j_root_push(s, &dinst2);
        JValue k[2];
        k[0] = dinst2;
        k[1] = bonly_name;
        JValue fn = rnia_fn(s, "vs_bonly", 0, 0, k, 2, code, 4);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.tag == JV_STRING);
        CHECK_C(strcmp(j_string_data(s, out), "BONLY") == 0);
        /* Derived2 inherits Base2.speak (no own override). */
        k[1] = speak_name2;
        JValue fn2 = rnia_fn(s, "vs_inherit", 0, 0, k, 2, code, 4);
        out = rnia_run0(s, fn2);
        CHECK_C(strcmp(j_string_data(s, out), "B2") == 0);
        /* Derived2's speak resolves to the NEAREST table (Base2), not the
         * Grand2 one. */
        JValue ginst2 = j_object_new(s, grand2);
        j_root_push(s, &ginst2);
        k[0] = ginst2;
        JValue fn3 = rnia_fn(s, "vs_shadow", 0, 0, k, 2, code, 4);
        out = rnia_run0(s, fn3);
        CHECK_C(strcmp(j_string_data(s, out), "G2") == 0);
    }

    /* Receiver lands in the callee's local slot 0: the probe method passes
     * self to a native callback that records its identity. */
    {
        JValue pcls = j_class_new(s, rnia_strz(s, "ProbeCls"),
                                  j_value_null(), NULL, 0);
        JValue probefn = rnia_native(s, "probe", 1, cb_probe);
        JValue k[2];
        k[0] = probefn;
        k[1] = rnia_strz(s, "probe");
        uint32_t mcode[5];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);     /* probe native */
        mcode[1] = rnia_u(JO_LOAD_LOCAL, 0);     /* self (slot 0) */
        mcode[2] = rnia_u(JO_CALL, 1);
        mcode[3] = rnia_u(JO_POP, 0);
        mcode[4] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "probe_m", 1, 1, k, 2, mcode, 5);
        JValue names[1] = {k[1]};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, pcls, names, fns, 1);
        JValue i1 = j_object_new(s, pcls);
        JValue i2 = j_object_new(s, pcls);
        j_root_push(s, &i1);
        j_root_push(s, &i2);
        JValue dk[2];
        dk[0] = i1;
        dk[1] = k[1];
        JValue drv = rnia_fn(s, "call_probe", 0, 0, dk, 2, code, 4);
        rnia_run0(s, drv);
        CHECK_C(g_probe_argc == 1);
        CHECK_C(g_probe_recv == NULL);
        CHECK_C(g_probe_arg0.as.ptr == i1.as.ptr);
        dk[0] = i2;
        JValue drv2 = rnia_fn(s, "call_probe2", 0, 0, dk, 2, code, 4);
        rnia_run0(s, drv2);
        CHECK_C(g_probe_arg0.as.ptr == i2.as.ptr);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-18: LOAD_SUPER chain with per-level super targets ---- */

static void test_p18_super_chain(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue grand, base, der;
    JValue der_cls = make_graph(s, &grand, &base, &der, NULL, NULL, NULL,
                                NULL);
    j_root_push(s, &der);

    JValue inst = j_object_new(s, der_cls);
    j_root_push(s, &inst);

    uint32_t code[4];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_LOAD_METHOD, 1);
    code[2] = rnia_u(JO_CALL, 0);
    code[3] = rnia_u(JO_RET, 0);
    JValue k[2];
    k[0] = inst;
    k[1] = rnia_strz(s, "describe");
    JValue fn = rnia_fn(s, "super_chain", 0, 0, k, 2, code, 4);
    JValue out = rnia_run0(s, fn);
    CHECK_C(out.tag == JV_STRING);
    CHECK_C(strcmp(j_string_data(s, out), "DBG") == 0);

    /* Receiver injection through super: Base.describe touched the DERIVED
     * instance's own "touched" field (global slot 1). */
    CHECK_C(j_object_get(s, inst, 1).tag == JV_BOOL);
    CHECK_C(j_object_get(s, inst, 1).as.b == true);

    /* A Grand instance describes with plain "G" (no super). */
    JValue ginst = j_object_new(s, grand);
    k[0] = ginst;
    JValue fn2 = rnia_fn(s, "super_leaf", 0, 0, k, 2, code, 4);
    out = rnia_run0(s, fn2);
    CHECK_C(strcmp(j_string_data(s, out), "G") == 0);

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-19: native methods; JR_ERR_THROWN bridge ---- */

static void test_p19_native_methods(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    probe_reset();

    JValue excls = rnia_class(s, "BoomErr", j_value_null(), NULL, 0);
    j_root_push(s, &excls);
    g_boom_throwable = j_throwable_new(s, excls, rnia_strz(s, "boom"),
                                       j_value_null());
    j_root_push(s, &g_boom_throwable);

    JValue ncls = j_class_new(s, rnia_strz(s, "NatCls"), j_value_null(),
                              NULL, 0);
    JValue getx = rnia_native(s, "getx", 1, cb_getx);
    JValue boom = rnia_native(s, "boom", 0, cb_boom);
    j_root_push(s, &ncls);
    {
        JValue n1 = rnia_strz(s, "getx");
        JValue n2 = rnia_strz(s, "boom");
        JValue names[2] = {n1, n2};
        JValue fns[2] = {getx, boom};
        j_class_set_method_table(s, ncls, names, fns, 2);
    }
    JValue inst = j_object_new(s, ncls);
    j_root_push(s, &inst);

    /* Declared args only: the callback sees exactly one bigint argument. */
    {
        JValue k[3];
        k[0] = inst;
        k[1] = rnia_strz(s, "getx");
        k[2] = rnia_big_i64(s, 7);
        uint32_t code[6];
        code[0] = rnia_u(JO_LOAD_CONST, 0);      /* receiver */
        code[1] = rnia_u(JO_LOAD_METHOD, 1);     /* bound native */
        code[2] = rnia_u(JO_LOAD_CONST, 2);      /* declared arg */
        code[3] = rnia_u(JO_CALL, 1);
        code[4] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "nat_call", 0, 0, k, 3, code, 5);
        JValue out = rnia_run0(s, fn);
        rnia_expect_float(out, 42.5);
        CHECK_C(g_probe_argc == 1);              /* receiver NOT injected */
        CHECK_C(g_probe_arg0.as.ptr == k[2].as.ptr);
    }

    /* Throwing native method: the exception is dispatched at the caller's
     * CALL unit and caught with its identity intact. */
    {
        JValue k[3];
        k[0] = inst;
        k[1] = rnia_strz(s, "boom");
        k[2] = excls;
        uint32_t code[7];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_CALL, 0);            /* covered [0,3) */
        code[3] = rnia_u(JO_RET, 0);
        code[4] = rnia_u(JO_STORE_LOCAL, 0);     /* handler */
        code[5] = rnia_u(JO_LOAD_LOCAL, 0);
        code[6] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "nat_throw", 0, 1, k, 3, code, 7);
        JVmExEntry entry;
        entry.start = 0;
        entry.end = 3;
        entry.handler = 4;
        entry.kind = (uint32_t)JVX_EXCEPT;
        entry.cls_const = 2;
        j_vm_function_set_ex_table(s, fn, &entry, 1);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.tag == JV_OBJECT);
        CHECK_C(out.as.ptr == g_boom_throwable.as.ptr);
        CHECK_C(j_throwable_message(s, out).as.ptr ==
                j_throwable_message(s, g_boom_throwable).as.ptr);
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-20: bound methods as first-class values ---- */

static void test_p20_bound_values(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    probe_reset();

    JValue mcls = j_class_new(s, rnia_strz(s, "ValCls"), j_value_null(),
                              NULL, 0);
    {
        JValue mk[1];
        mk[0] = rnia_strz(s, "M");
        uint32_t mcode[2];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "vm", 1, 1, mk, 1, mcode, 2);
        JValue names[1] = {rnia_strz(s, "m")};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, mcls, names, fns, 1);
    }
    JValue inst = j_object_new(s, mcls);
    j_root_push(s, &mcls);
    j_root_push(s, &inst);

    uint32_t lm[2] = {rnia_u(JO_LOAD_CONST, 0), rnia_u(JO_LOAD_METHOD, 1)};

    /* Stored in a local, then called through the stored handle. */
    {
        JValue k[2];
        k[0] = inst;
        k[1] = rnia_strz(s, "m");
        uint32_t code[6];
        code[0] = lm[0];
        code[1] = lm[1];
        code[2] = rnia_u(JO_STORE_LOCAL, 0);
        code[3] = rnia_u(JO_LOAD_LOCAL, 0);
        code[4] = rnia_u(JO_CALL, 0);
        code[5] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "bm_local", 0, 1, k, 2, code, 6);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.tag == JV_STRING);
        CHECK_C(strcmp(j_string_data(s, out), "M") == 0);
    }

    /* Stored in a field, read back, called. */
    {
        JValue fields[1] = {rnia_strz(s, "slot")};
        JValue fcls = j_class_new(s, rnia_strz(s, "SlotCls"),
                                  j_value_null(), fields, 1);
        JValue holder = j_object_new(s, fcls);
        j_root_push(s, &holder);
        JValue k[3];
        k[0] = inst;
        k[1] = rnia_strz(s, "m");
        k[2] = holder;
        uint32_t code[10];
        code[0] = lm[0];                          /* inst */
        code[1] = lm[1];                          /* bm */
        code[2] = rnia_u(JO_STORE_LOCAL, 0);
        code[3] = rnia_u(JO_LOAD_CONST, 2);       /* holder */
        code[4] = rnia_u(JO_LOAD_LOCAL, 0);       /* bm */
        code[5] = rnia_u(JO_SET_FIELD, 0);        /* holder.slot = bm */
        code[6] = rnia_u(JO_LOAD_CONST, 2);
        code[7] = rnia_u(JO_GET_FIELD, 0);        /* -> bm */
        code[8] = rnia_u(JO_CALL, 0);
        code[9] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "bm_field", 0, 1, k, 3, code, 10);
        JValue out = rnia_run0(s, fn);
        CHECK_C(strcmp(j_string_data(s, out), "M") == 0);
    }

    /* Stored in an array element, read back, called. */
    {
        JValue arr = j_array_new(s);
        j_array_push(s, arr, j_value_null());    /* pre-sized slot 0 */
        j_root_push(s, &arr);
        JValue k2[4];
        k2[0] = inst;
        k2[1] = rnia_strz(s, "m");
        k2[2] = arr;
        k2[3] = rnia_big_i64(s, 0);
        uint32_t code3[13];
        code3[0] = lm[0];
        code3[1] = lm[1];
        code3[2] = rnia_u(JO_STORE_LOCAL, 0);     /* bm in local */
        code3[3] = rnia_u(JO_LOAD_CONST, 2);      /* arr */
        code3[4] = rnia_u(JO_LOAD_CONST, 3);      /* idx 0 */
        code3[5] = rnia_u(JO_LOAD_LOCAL, 0);      /* bm */
        code3[6] = rnia_u(JO_ARRAY_SET, 0);       /* arr[0] = bm */
        code3[7] = rnia_u(JO_LOAD_CONST, 2);
        code3[8] = rnia_u(JO_LOAD_CONST, 3);
        code3[9] = rnia_u(JO_ARRAY_GET, 0);       /* -> bm */
        code3[10] = rnia_u(JO_CALL, 0);           /* -> "M" */
        code3[11] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "bm_array", 0, 1, k2, 4, code3, 12);
        JValue out = rnia_run0(s, fn);
        CHECK_C(strcmp(j_string_data(s, out), "M") == 0);
    }

    /* Identity: two LOAD_METHODs produce different bound objects; DUP'd
     * handle equals itself (EQ identity channel, RN-B). */
    {
        JValue k[2];
        k[0] = inst;
        k[1] = rnia_strz(s, "m");
        uint32_t code[8];
        code[0] = lm[0];
        code[1] = lm[1];
        code[2] = lm[0];
        code[3] = lm[1];
        code[4] = rnia_u(JO_EQ, 0);
        code[5] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "bm_eq_fresh", 0, 0, k, 2, code, 6);
        rnia_expect_bool(rnia_run0(s, fn), false);

        uint32_t code2[6];
        code2[0] = lm[0];
        code2[1] = lm[1];
        code2[2] = rnia_u(JO_DUP, 0);
        code2[3] = rnia_u(JO_EQ, 0);
        code2[4] = rnia_u(JO_RET, 0);
        JValue fn2 = rnia_fn(s, "bm_eq_self", 0, 0, k, 2, code2, 5);
        rnia_expect_bool(rnia_run0(s, fn2), true);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-21: CALL_TUPLE unpacking channels ---- */

static void test_p21_call_tuple(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    probe_reset();

    /* Callee returning its argument tuple (order proof). */
    JValue tup3;
    {
        uint32_t code[7];
        code[0] = rnia_u(JO_LOAD_LOCAL, 0);
        code[1] = rnia_u(JO_LOAD_LOCAL, 1);
        code[2] = rnia_u(JO_LOAD_LOCAL, 2);
        code[3] = rnia_u(JO_NEW_TUPLE, 3);
        code[4] = rnia_u(JO_RET, 0);
        tup3 = rnia_fn(s, "tup3", 3, 3, NULL, 0, code, 5);
    }
    j_root_push(s, &tup3);

    JValue a1 = rnia_strz(s, "a1");
    JValue a2 = rnia_big_i64(s, 2);
    JValue a3 = j_value_bool(true);
    j_root_push(s, &a1);
    j_root_push(s, &a2);
    j_root_push(s, &a3);

    /* Array tail. */
    {
        JValue tail_items[2] = {a2, a3};
        JValue tail = j_tuple_new(s, tail_items, 2);  /* tuple container */
        j_root_push(s, &tail);
        JValue k[3];
        k[0] = tup3;
        k[1] = a1;
        k[2] = tail;
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_CONST, 0);      /* callee */
        code[1] = rnia_u(JO_LOAD_CONST, 1);      /* leading a1 */
        code[2] = rnia_u(JO_LOAD_CONST, 2);      /* tail */
        code[3] = rnia_u(JO_CALL_TUPLE, 1);      /* 1 leading arg */
        code[4] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "ct_tuple", 0, 0, k, 3, code, 5);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 3);
        rnia_expect_same(j_tuple_get(s, out, 0), a1);
        rnia_expect_same(j_tuple_get(s, out, 1), a2);
        rnia_expect_same(j_tuple_get(s, out, 2), a3);
    }

    /* Array tail with the same unpack order. */
    {
        JValue tail = j_array_new(s);
        j_array_push(s, tail, a2);
        j_array_push(s, tail, a3);
        j_root_push(s, &tail);
        JValue k[3];
        k[0] = tup3;
        k[1] = a1;
        k[2] = tail;
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_LOAD_CONST, 2);
        code[3] = rnia_u(JO_CALL_TUPLE, 1);
        code[4] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "ct_array", 0, 0, k, 3, code, 5);
        JValue out = rnia_run0(s, fn);
        CHECK_C(j_tuple_len(s, out) == 3);
        rnia_expect_same(j_tuple_get(s, out, 1), a2);
        rnia_expect_same(j_tuple_get(s, out, 2), a3);
    }

    /* Empty tail == plain call (three leading args). */
    {
        JValue tail = j_array_new(s);
        j_root_push(s, &tail);
        JValue k[5];
        k[0] = tup3;
        k[1] = a1;
        k[2] = a2;
        k[3] = a3;
        k[4] = tail;
        uint32_t code[8];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_LOAD_CONST, 2);
        code[3] = rnia_u(JO_LOAD_CONST, 3);
        code[4] = rnia_u(JO_LOAD_CONST, 4);
        code[5] = rnia_u(JO_CALL_TUPLE, 3);
        code[6] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "ct_empty", 0, 0, k, 5, code, 7);
        JValue out = rnia_run0(s, fn);
        CHECK_C(j_tuple_len(s, out) == 3);
        rnia_expect_same(j_tuple_get(s, out, 0), a1);
    }

    /* OBJ_METHOD callee: receiver injected, leading+tail become args. */
    {
        JValue fields[1] = {rnia_strz(s, "v")};
        JValue scls = j_class_new(s, rnia_strz(s, "SumCls"),
                                  j_value_null(), fields, 1);
        uint32_t mcode[4];
        mcode[0] = rnia_u(JO_LOAD_LOCAL, 1);
        mcode[1] = rnia_u(JO_LOAD_LOCAL, 2);
        mcode[2] = rnia_u(JO_ADD, 0);
        mcode[3] = rnia_u(JO_RET, 0);
        /* sum2(self, a, b): the receiver occupies local slot 0, so the
         * declared-arity slot count is 3 for two arithmetic operands. */
        JValue sum2 = rnia_fn(s, "sum2", 3, 3, NULL, 0, mcode, 4);
        JValue names[1] = {rnia_strz(s, "sum2")};
        JValue fns[1] = {sum2};
        j_class_set_method_table(s, scls, names, fns, 1);
        JValue inst = j_object_new(s, scls);
        j_root_push(s, &inst);
        JValue tail = j_array_new(s);
        j_array_push(s, tail, rnia_big_i64(s, 22));
        j_root_push(s, &tail);
        JValue k2[4];
        k2[0] = inst;
        k2[1] = rnia_strz(s, "sum2");
        k2[2] = rnia_big_i64(s, 20);
        k2[3] = tail;
        uint32_t code2[7];
        code2[0] = rnia_u(JO_LOAD_CONST, 0);     /* obj */
        code2[1] = rnia_u(JO_LOAD_METHOD, 1);    /* "sum2" */
        code2[2] = rnia_u(JO_LOAD_CONST, 2);     /* leading 20 */
        code2[3] = rnia_u(JO_LOAD_CONST, 3);     /* tail */
        code2[4] = rnia_u(JO_CALL_TUPLE, 1);
        code2[5] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "ct_method", 0, 0, k2, 4, code2, 6);
        rnia_expect_big_i64(s, rnia_run0(s, fn), 42);
    }

    /* Native callee through CALL_TUPLE. */
    {
        JValue nat = rnia_native(s, "ctnat", 1, cb_probe);
        JValue tail = j_array_new(s);
        j_array_push(s, tail, rnia_big_i64(s, 5));
        j_root_push(s, &tail);
        JValue k[2];
        k[0] = nat;
        k[1] = tail;
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_CALL_TUPLE, 0);
        code[3] = rnia_u(JO_POP, 0);
        code[4] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "ct_native", 0, 0, k, 2, code, 5);
        rnia_expect_null(rnia_run0(s, fn));
        CHECK_C(g_probe_argc == 1);
        rnia_expect_big_i64(s, g_probe_arg0, 5);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-22: variadic packing + out-parameter copy-out ---- */

static void test_p22_variadic_out(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    probe_reset();

    /* Variadic callee arity 2: slot 0 = a, slot 1 = packed tail tuple. */
    JValue vargs;
    {
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_LOCAL, 0);
        code[1] = rnia_u(JO_LOAD_LOCAL, 1);
        code[2] = rnia_u(JO_NEW_TUPLE, 2);
        code[3] = rnia_u(JO_RET, 0);
        vargs = rnia_fn(s, "vargs", 2, 2, NULL, 0, code, 4);
        j_vm_function_set_variadic(s, vargs);
        CHECK_C(j_vm_function_is_variadic(s, vargs));
    }
    j_root_push(s, &vargs);

    JValue va = rnia_strz(s, "A");
    JValue vb = rnia_strz(s, "B");
    JValue vc = rnia_strz(s, "C");
    j_root_push(s, &va);
    j_root_push(s, &vb);
    j_root_push(s, &vc);

    /* argc == arity-1: empty tail tuple. */
    {
        JValue k[2];
        k[0] = vargs;
        k[1] = va;
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_CALL, 1);
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "var_min", 0, 0, k, 2, code, 4);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 2);
        rnia_expect_same(j_tuple_get(s, out, 0), va);
        CHECK_C(j_tuple_get(s, out, 1).tag == JV_TUPLE);
        CHECK_C(j_tuple_len(s, j_tuple_get(s, out, 1)) == 0);
    }

    /* argc > arity-1: packing order follows the logical argument list. */
    {
        JValue k[4];
        k[0] = vargs;
        k[1] = va;
        k[2] = vb;
        k[3] = vc;
        uint32_t code[6];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_LOAD_CONST, 2);
        code[3] = rnia_u(JO_LOAD_CONST, 3);
        code[4] = rnia_u(JO_CALL, 3);
        code[5] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "var_more", 0, 0, k, 4, code, 6);
        JValue out = rnia_run0(s, fn);
        CHECK_C(j_tuple_len(s, out) == 2);
        JValue tail = j_tuple_get(s, out, 1);
        CHECK_C(j_tuple_len(s, tail) == 2);
        rnia_expect_same(j_tuple_get(s, tail, 0), vb);
        rnia_expect_same(j_tuple_get(s, tail, 1), vc);
    }

    /* CALL_TUPLE packing: leading 1 + tail [B, C]. */
    {
        JValue tail = j_array_new(s);
        j_array_push(s, tail, vb);
        j_array_push(s, tail, vc);
        j_root_push(s, &tail);
        JValue k[3];
        k[0] = vargs;
        k[1] = va;
        k[2] = tail;
        uint32_t code[6];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_LOAD_CONST, 2);
        code[3] = rnia_u(JO_CALL_TUPLE, 1);
        code[4] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "var_ct", 0, 0, k, 3, code, 5);
        JValue out = rnia_run0(s, fn);
        JValue t = j_tuple_get(s, out, 1);
        CHECK_C(j_tuple_len(s, t) == 2);
        rnia_expect_same(j_tuple_get(s, t, 0), vb);
        rnia_expect_same(j_tuple_get(s, t, 1), vc);
    }

    /* Below the variadic lower bound -> ARITY (zero side effects). */
    {
        JValue k[1];
        k[0] = vargs;
        uint32_t code[3];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_CALL, 0);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "var_low", 0, 0, k, 1, code, 3);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_ARITY);
        CHECK_C(err.ip == 1);
        rnia_vm_idle(s);
    }

    /* Direct j_vm_run of a variadic entry (preflight 4 revision). */
    {
        JValue args[2] = {va, vb};
        JValue out = rnia_sentinel();
        CHECK_C(j_vm_run(s, vargs, args, 2, &out) == JR_OK);
        CHECK_C(j_tuple_len(s, out) == 2);
        JValue t = j_tuple_get(s, out, 1);
        CHECK_C(j_tuple_len(s, t) == 1);
        rnia_expect_same(j_tuple_get(s, t, 0), vb);
        out = rnia_sentinel();                   /* fresh sentinel */
        CHECK_C(j_vm_run(s, vargs, NULL, 0, &out) == JR_ERR_ARITY);
        rnia_untouched(out);
    }

    /* out-parameter boxed copy-out: normal path writes the box before
     * RET; the caller reads it back after CALL returns. */
    {
        JValue thr_cls = rnia_class(s, "OutErr", j_value_null(), NULL, 0);
        JValue thr = j_throwable_new(s, thr_cls, rnia_strz(s, "no-write"),
                                     j_value_null());
        j_root_push(s, &thr);

        /* Callee: setout(a, box): box[0] = a * 2.  ARRAY_SET pops
         * [arr][idx][value] with the value on top (contract 2.5). */
        JValue ck[2];
        ck[0] = rnia_big_i64(s, 2);
        ck[1] = rnia_big_i64(s, 0);
        uint32_t ccode[9];
        ccode[0] = rnia_u(JO_LOAD_LOCAL, 1);     /* box */
        ccode[1] = rnia_u(JO_LOAD_CONST, 1);     /* idx 0 */
        ccode[2] = rnia_u(JO_LOAD_LOCAL, 0);     /* a */
        ccode[3] = rnia_u(JO_LOAD_CONST, 0);     /* 2 */
        ccode[4] = rnia_u(JO_MUL, 0);            /* a * 2 */
        ccode[5] = rnia_u(JO_ARRAY_SET, 0);      /* box[0] = 2a */
        ccode[6] = rnia_u(JO_LOAD_LOCAL, 1);     /* return the box */
        ccode[7] = rnia_u(JO_RET, 0);
        JValue setout = rnia_fn(s, "setout", 2, 2, ck, 2, ccode, 8);

        /* Caller A: NEW_ARRAY box (one null placeholder slot); setout(21,
         * box); LEN(box) -> 1.  The box convention pre-creates one slot so
         * the callee's ARRAY_SET writes into an existing element. */
        JValue pk[2];
        pk[0] = setout;
        pk[1] = rnia_big_i64(s, 21);
        uint32_t pcode2[13];
        pcode2[0] = rnia_u(JO_NEW_ARRAY, 0);
        pcode2[1] = rnia_u(JO_STORE_LOCAL, 0);   /* box -> local 0 */
        pcode2[2] = rnia_u(JO_LOAD_LOCAL, 0);
        pcode2[3] = rnia_u(JO_LOAD_NULL, 0);
        pcode2[4] = rnia_u(JO_ARRAY_PUSH, 0);    /* box[0] = null */
        pcode2[5] = rnia_u(JO_LOAD_CONST, 0);    /* callee */
        pcode2[6] = rnia_u(JO_LOAD_CONST, 1);    /* 21 */
        pcode2[7] = rnia_u(JO_LOAD_LOCAL, 0);    /* box */
        pcode2[8] = rnia_u(JO_CALL, 2);
        pcode2[9] = rnia_u(JO_POP, 0);           /* callee result */
        pcode2[10] = rnia_u(JO_LOAD_LOCAL, 0);   /* box */
        pcode2[11] = rnia_u(JO_LEN, 0);
        pcode2[12] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "out_ok", 0, 1, pk, 2, pcode2, 13);
        rnia_expect_big_i64(s, rnia_run0(s, fn), 1);

        /* Caller B: full value proof 鈥?read box[0] after the call. */
        JValue pk3[3];
        pk3[0] = setout;
        pk3[1] = rnia_big_i64(s, 21);
        pk3[2] = rnia_big_i64(s, 0);
        uint32_t p4[14];
        p4[0] = rnia_u(JO_NEW_ARRAY, 0);
        p4[1] = rnia_u(JO_STORE_LOCAL, 0);
        p4[2] = rnia_u(JO_LOAD_LOCAL, 0);
        p4[3] = rnia_u(JO_LOAD_NULL, 0);
        p4[4] = rnia_u(JO_ARRAY_PUSH, 0);
        p4[5] = rnia_u(JO_LOAD_CONST, 0);
        p4[6] = rnia_u(JO_LOAD_CONST, 1);
        p4[7] = rnia_u(JO_LOAD_LOCAL, 0);
        p4[8] = rnia_u(JO_CALL, 2);
        p4[9] = rnia_u(JO_POP, 0);
        p4[10] = rnia_u(JO_LOAD_LOCAL, 0);
        p4[11] = rnia_u(JO_LOAD_CONST, 2);       /* idx 0 */
        p4[12] = rnia_u(JO_ARRAY_GET, 0);        /* -> 42 */
        p4[13] = rnia_u(JO_RET, 0);
        JValue fn3 = rnia_fn(s, "out_val", 0, 1, pk3, 3, p4, 14);
        rnia_expect_big_i64(s, rnia_run0(s, fn3), 42);

        /* Exception path: the callee throws before writing the box; the
         * caller's handler returns the box with the caller-created
         * placeholder slot untouched (the write-back never happened). */
        JValue xk[2];
        xk[0] = thr;
        xk[1] = rnia_strz(s, "boomout");
        uint32_t xcode[3];
        xcode[0] = rnia_u(JO_LOAD_CONST, 0);     /* thr */
        xcode[1] = rnia_u(JO_THROW, 0);
        xcode[2] = rnia_u(JO_RET, 0);
        JValue boomout = rnia_fn(s, "boomout", 2, 2, xk, 2, xcode, 3);

        JValue yk[3];
        yk[0] = boomout;
        yk[1] = rnia_big_i64(s, 5);
        yk[2] = thr_cls;
        uint32_t ycode[12];
        ycode[0] = rnia_u(JO_NEW_ARRAY, 0);
        ycode[1] = rnia_u(JO_STORE_LOCAL, 0);
        ycode[2] = rnia_u(JO_LOAD_LOCAL, 0);
        ycode[3] = rnia_u(JO_LOAD_NULL, 0);
        ycode[4] = rnia_u(JO_ARRAY_PUSH, 0);     /* placeholder slot */
        ycode[5] = rnia_u(JO_LOAD_CONST, 0);     /* callee */
        ycode[6] = rnia_u(JO_LOAD_CONST, 1);     /* 5 */
        ycode[7] = rnia_u(JO_LOAD_LOCAL, 0);     /* box */
        ycode[8] = rnia_u(JO_CALL, 2);           /* covered [0,9) */
        ycode[9] = rnia_u(JO_RET, 0);
        ycode[10] = rnia_u(JO_LOAD_LOCAL, 0);    /* handler: return box */
        ycode[11] = rnia_u(JO_RET, 0);
        JValue fn2 = rnia_fn(s, "out_exc", 0, 1, yk, 3, ycode, 12);
        JVmExEntry entry;
        entry.start = 0;
        entry.end = 9;
        entry.handler = 10;
        entry.kind = (uint32_t)JVX_EXCEPT;
        entry.cls_const = 2;
        j_vm_function_set_ex_table(s, fn2, &entry, 1);
        JValue out = rnia_run0(s, fn2);
        CHECK_C(out.tag == JV_ARRAY);
        CHECK_C(j_array_len(s, out) == 1);       /* box kept its slot */
        rnia_expect_null(j_array_get(s, out, 0)); /* never written back */
    }

    /* Variadic bound method: receiver + packed declared args. */
    {
        JValue vcls = j_class_new(s, rnia_strz(s, "VMethod"),
                                  j_value_null(), NULL, 0);
        uint32_t mcode[2];
        mcode[0] = rnia_u(JO_LOAD_LOCAL, 1);     /* tail slot */
        mcode[1] = rnia_u(JO_RET, 0);
        JValue vfn = rnia_fn(s, "vsum", 2, 2, NULL, 0, mcode, 2);
        j_vm_function_set_variadic(s, vfn);
        JValue names[1] = {rnia_strz(s, "vsum")};
        JValue fns[1] = {vfn};
        j_class_set_method_table(s, vcls, names, fns, 1);
        JValue inst = j_object_new(s, vcls);
        j_root_push(s, &inst);
        JValue k[2];
        k[0] = inst;
        k[1] = rnia_strz(s, "vsum");
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_CALL, 0);            /* no declared args */
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "vmet0", 0, 0, k, 2, code, 4);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 0);

        code[2] = rnia_u(JO_LOAD_CONST, 2);      /* x */
        uint32_t code2[7];
        code2[0] = rnia_u(JO_LOAD_CONST, 0);
        code2[1] = rnia_u(JO_LOAD_METHOD, 1);
        code2[2] = rnia_u(JO_LOAD_CONST, 2);
        code2[3] = rnia_u(JO_LOAD_CONST, 3);
        code2[4] = rnia_u(JO_CALL, 2);
        code2[5] = rnia_u(JO_RET, 0);
        JValue k2[4];
        k2[0] = inst;
        k2[1] = k[1];
        k2[2] = rnia_strz(s, "x");
        k2[3] = rnia_strz(s, "y");
        JValue fn2 = rnia_fn(s, "vmet2", 0, 0, k2, 4, code2, 6);
        out = rnia_run0(s, fn2);
        CHECK_C(j_tuple_len(s, out) == 2);
        CHECK_C(strcmp(j_string_data(s, j_tuple_get(s, out, 0)), "x") == 0);
        CHECK_C(strcmp(j_string_data(s, j_tuple_get(s, out, 1)), "y") == 0);
    }

    /* Native variadic method: raw declared argc reaches the callback. */
    {
        JValue nvcls = j_class_new(s, rnia_strz(s, "NVariCls"),
                                   j_value_null(), NULL, 0);
        JValue nvar = j_function_new(s, rnia_strz(s, "nvar"), 1, true,
                                     cb_nvar);
        CHECK_C(nvar.tag == JV_FUNCTION);
        CHECK_C(j_function_is_variadic(s, nvar));
        JValue names[1] = {rnia_strz(s, "nvar")};
        JValue fns[1] = {nvar};
        j_class_set_method_table(s, nvcls, names, fns, 1);
        JValue inst = j_object_new(s, nvcls);
        j_root_push(s, &inst);
        JValue k[4];
        k[0] = inst;
        k[1] = rnia_strz(s, "nvar");
        k[2] = rnia_big_i64(s, 1);
        k[3] = rnia_big_i64(s, 2);
        uint32_t code[7];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_LOAD_CONST, 2);
        code[3] = rnia_u(JO_LOAD_CONST, 3);
        code[4] = rnia_u(JO_CALL, 2);
        code[5] = rnia_u(JO_POP, 0);
        code[6] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "nvar_call", 0, 0, k, 4, code, 7);
        rnia_expect_null(rnia_run0(s, fn));
        CHECK_C(g_nvar_argc == 2);               /* declared only */
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-23: JCallable interop regression ---- */

static void test_p23_callable_interop(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    probe_reset();

    JValue nf = rnia_native(s, "cbfn", 0, cb_probe);
    JValue cb = j_callable_from_function(s, nf);
    CHECK_C(cb.tag == JV_CALLABLE);
    j_root_push(s, &cb);

    /* Const-pool callable called with CALL. */
    {
        JValue k[1];
        k[0] = cb;
        uint32_t code[3];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_CALL, 0);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "cb_call", 0, 0, k, 1, code, 3);
        rnia_expect_null(rnia_run0(s, fn));
        CHECK_C(g_probe_argc == 0);
    }

    /* Bound callable: RN-C freezes that the receiver is never injected
     * into args (it stays invisible to the callback). */
    {
        JValue recv = j_value_float(7.75);
        JValue bound = j_callable_bind(s, cb, recv);
        CHECK_C(bound.tag == JV_CALLABLE);
        j_root_push(s, &bound);
        JValue k[1];
        k[0] = bound;
        uint32_t code[3];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_CALL, 0);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "cb_bound", 0, 0, k, 1, code, 3);
        rnia_expect_null(rnia_run0(s, fn));
        CHECK_C(g_probe_argc == 0);              /* receiver NOT injected */
    }

    /* "Method table rejects callable" is exercised as the child-process
     * mode "mt-callable" of test_rnia_object.c (RN-I-A-N-09 harness). */

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-24: exceptions across method calls ---- */

static void test_p24_method_exceptions(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    log_reset();

    JValue excls = rnia_class(s, "MetErr", j_value_null(), NULL, 0);
    JValue thr = j_throwable_new(s, excls, rnia_strz(s, "m-throw"),
                                 j_value_null());
    j_root_push(s, &excls);
    j_root_push(s, &thr);

    /* Throwing method caught at the caller's CALL unit. */
    {
        JValue tcls = j_class_new(s, rnia_strz(s, "ThrowCls"),
                                  j_value_null(), NULL, 0);
        JValue k[1];
        k[0] = thr;
        uint32_t mcode[3];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_THROW, 0);
        mcode[2] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "mboom", 1, 1, k, 1, mcode, 3);
        JValue names[1] = {rnia_strz(s, "boom")};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, tcls, names, fns, 1);
        JValue inst = j_object_new(s, tcls);
        j_root_push(s, &inst);

        JValue k2[3];
        k2[0] = inst;
        k2[1] = rnia_strz(s, "boom");
        k2[2] = excls;
        uint32_t code[7];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_CALL, 0);            /* covered [0,3) */
        code[3] = rnia_u(JO_RET, 0);
        code[4] = rnia_u(JO_STORE_LOCAL, 0);
        code[5] = rnia_u(JO_LOAD_LOCAL, 0);
        code[6] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "met_catch", 0, 1, k2, 3, code, 7);
        JVmExEntry entry;
        entry.start = 0;
        entry.end = 3;
        entry.handler = 4;
        entry.kind = (uint32_t)JVX_EXCEPT;
        entry.cls_const = 2;
        j_vm_function_set_ex_table(s, fn, &entry, 1);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.as.ptr == thr.as.ptr);       /* cross-frame identity */
        rnia_vm_idle(s);
    }

    /* Finally inside the method runs before the caller's handler. */
    {
        JValue markfn = rnia_native(s, "mark", 1, cb_mark);
        JValue fcls = j_class_new(s, rnia_strz(s, "FinCls"),
                                  j_value_null(), NULL, 0);
        JValue k[3];
        k[0] = thr;
        k[1] = markfn;
        k[2] = j_value_float((double)(unsigned char)'F');
        uint32_t mcode[10];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_THROW, 0);          /* covered [0,2) */
        mcode[2] = rnia_u(JO_RET, 0);
        mcode[3] = rnia_u(JO_LOAD_CONST, 1);     /* finally handler */
        mcode[4] = rnia_u(JO_LOAD_CONST, 2);
        mcode[5] = rnia_u(JO_CALL, 1);
        mcode[6] = rnia_u(JO_POP, 0);
        mcode[7] = rnia_u(JO_END_FINALLY, 0);
        mcode[8] = rnia_u(JO_NOP, 0);
        mcode[9] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "mf", 1, 1, k, 3, mcode, 10);
        JVmExEntry fe;
        fe.start = 0;
        fe.end = 2;
        fe.handler = 3;
        fe.kind = (uint32_t)JVX_FINALLY;
        fe.cls_const = 0;
        j_vm_function_set_ex_table(s, mfn, &fe, 1);
        JValue mname = rnia_strz(s, "f");
        JValue names[1] = {mname};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, fcls, names, fns, 1);
        JValue inst = j_object_new(s, fcls);
        j_root_push(s, &inst);

        JValue k2[3];
        k2[0] = inst;
        k2[1] = mname;
        k2[2] = excls;
        uint32_t code[7];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_CALL, 0);
        code[3] = rnia_u(JO_RET, 0);
        code[4] = rnia_u(JO_STORE_LOCAL, 0);
        code[5] = rnia_u(JO_LOAD_LOCAL, 0);
        code[6] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "met_fin", 0, 1, k2, 3, code, 7);
        JVmExEntry entry;
        entry.start = 0;
        entry.end = 3;
        entry.handler = 4;
        entry.kind = (uint32_t)JVX_EXCEPT;
        entry.cls_const = 2;
        j_vm_function_set_ex_table(s, fn, &entry, 1);
        JValue out = rnia_run0(s, fn);
        log_expect("F");
        CHECK_C(out.as.ptr == thr.as.ptr);
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-10: LOAD_METHOD negative classes ---- */

static void test_n10_load_method_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = j_class_new(s, rnia_strz(s, "N10Cls"), j_value_null(),
                             NULL, 0);
    {
        JValue mk[1];
        mk[0] = rnia_strz(s, "have");
        uint32_t mcode[2];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "n10m", 1, 1, mk, 1, mcode, 2);
        JValue names[1] = {rnia_strz(s, "have")};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, cls, names, fns, 1);
    }
    JValue inst = j_object_new(s, cls);
    j_root_push(s, &cls);
    j_root_push(s, &inst);

    /* Name miss -> NOT_FOUND. */
    {
        JValue k[2];
        k[0] = inst;
        k[1] = rnia_strz(s, "nope");
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "lm_miss", 0, 0, k, 2, code, 3);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_NOT_FOUND);
        CHECK_C(err.ip == 1);
        rnia_vm_idle(s);
    }

    /* Receiver not an instance -> BAD_TAG. */
    {
        JValue k[2];
        k[0] = j_value_float(2.5);
        k[1] = rnia_strz(s, "have");
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "lm_recv", 0, 0, k, 2, code, 3);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        rnia_vm_idle(s);
    }

    /* Const slot not a string -> BAD_ENCODING at consumption. */
    {
        JValue k[2];
        k[0] = inst;
        k[1] = j_value_float(1.0);
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "lm_const", 0, 0, k, 2, code, 3);
        CHECK_C(j_vm_validate(s, fn) == JR_OK);
        JVmErrorInfo err =
            rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_ENCODING);
        CHECK_C(err.ip == 1);
    }

    /* Qualified-key convention: only the registered key resolves. */
    {
        JValue iface = rnia_class(s, "IDraw", j_value_null(), NULL, 0);
        j_class_set_interface(s, iface);
        JValue impl = j_class_new(s, rnia_strz(s, "DrawImpl"),
                                  j_value_null(), NULL, 0);
        JValue ifaces[1] = {iface};
        j_class_set_interfaces(s, impl, ifaces, 1);
        JValue mk[1];
        mk[0] = rnia_strz(s, "drew");
        uint32_t mcode[2];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "draw_impl", 1, 1, mk, 1, mcode, 2);
        JValue names[1] = {rnia_strz(s, "IDraw.draw")};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, impl, names, fns, 1);
        JValue dinst = j_object_new(s, impl);
        j_root_push(s, &dinst);
        JValue k[2];
        k[0] = dinst;
        k[1] = rnia_strz(s, "IFoo.draw");        /* WRONG prefix -> miss */
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_CALL, 0);
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "lm_qual_miss", 0, 0, k, 2, code, 4);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_NOT_FOUND);
        k[1] = names[0];
        JValue fn2 = rnia_fn(s, "lm_qual_hit", 0, 0, k, 2, code, 4);
        JValue out = rnia_run0(s, fn2);
        CHECK_C(strcmp(j_string_data(s, out), "drew") == 0);
        (void)iface;
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-11: LOAD_SUPER error classes ---- */

static void test_n11_super_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue grand = j_class_new(s, rnia_strz(s, "SGrand"), j_value_null(),
                               NULL, 0);
    JValue base = j_class_new(s, rnia_strz(s, "SBase"), grand, NULL, 0);
    j_root_push(s, &grand);
    j_root_push(s, &base);

    /* super_target missing (JV_NULL default) -> BAD_STATE. */
    {
        JValue cls = j_class_new(s, rnia_strz(s, "SNone"), base, NULL, 0);
        j_root_push(s, &cls);
        JValue name_const = rnia_strz(s, "f");
        JValue k[2];
        k[0] = name_const;
        uint32_t mcode[4];
        mcode[0] = rnia_u(JO_LOAD_LOCAL, 0);
        mcode[1] = rnia_u(JO_LOAD_SUPER, 0);
        mcode[2] = rnia_u(JO_POP, 0);
        mcode[3] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "sup_none", 1, 1, k, 1, mcode, 4);
        CHECK_C(j_value_is_null(j_vm_function_super_target(s, mfn)));
        JValue names[1] = {name_const};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, cls, names, fns, 1);
        JValue inst = j_object_new(s, cls);
        j_root_push(s, &inst);
        JValue dk[2];
        dk[0] = inst;
        dk[1] = name_const;
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_CALL, 0);
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "sup_none_drv", 0, 0, dk, 2, code, 4);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_STATE);
        CHECK_C(err.ip == 1);
        rnia_vm_idle(s);
    }

    /* super chain miss -> NOT_FOUND (Grand has no "fly"). */
    {
        JValue cls = j_class_new(s, rnia_strz(s, "SMiss"), base, NULL, 0);
        j_root_push(s, &cls);
        JValue fly = rnia_strz(s, "fly");
        JValue k[1];
        k[0] = fly;
        uint32_t mcode[3];
        mcode[0] = rnia_u(JO_LOAD_LOCAL, 0);
        mcode[1] = rnia_u(JO_LOAD_SUPER, 0);
        mcode[2] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "sup_miss", 1, 1, k, 1, mcode, 3);
        j_vm_function_set_super_target(s, mfn, grand);
        CHECK_C(j_vm_function_super_target(s, mfn).as.ptr ==
                grand.as.ptr);
        JValue names[1] = {fly};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, cls, names, fns, 1);
        JValue inst = j_object_new(s, cls);
        j_root_push(s, &inst);
        JValue dk[2];
        dk[0] = inst;
        dk[1] = fly;
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_CALL, 0);
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "sup_miss_drv", 0, 0, dk, 2, code, 4);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_NOT_FOUND);
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-12: arity families ---- */

static void test_n12_arity(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    probe_reset();

    JValue cls = j_class_new(s, rnia_strz(s, "AriCls"), j_value_null(),
                             NULL, 0);
    {
        JValue mk[1];
        mk[0] = rnia_strz(s, "one");
        uint32_t mcode[2];
        mcode[0] = rnia_u(JO_LOAD_CONST, 0);
        mcode[1] = rnia_u(JO_RET, 0);
        JValue mfn = rnia_fn(s, "arim", 1, 1, mk, 1, mcode, 2);
        JValue names[1] = {rnia_strz(s, "m")};
        JValue fns[1] = {mfn};
        j_class_set_method_table(s, cls, names, fns, 1);
    }
    JValue inst = j_object_new(s, cls);
    j_root_push(s, &cls);
    j_root_push(s, &inst);

    /* Bound bytecode method: declared argc + 1 (receiver) must equal
     * arity.  "m" has arity 1: CALL 1 -> 1 + 1 != 1 -> ARITY. */
    {
        JValue k[2];
        k[0] = inst;
        k[1] = rnia_strz(s, "m");
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_LOAD_CONST, 2);      /* extra arg */
        code[3] = rnia_u(JO_CALL, 1);
        code[4] = rnia_u(JO_RET, 0);
        JValue k3[3];
        k3[0] = k[0];
        k3[1] = k[1];
        k3[2] = rnia_strz(s, "x");
        JValue fn = rnia_fn(s, "ari_met", 0, 0, k3, 3, code, 5);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_ARITY);
        CHECK_C(err.ip == 3);
        rnia_vm_idle(s);
    }

    /* CALL_TUPLE total mismatch: callee arity 2, logical args 1. */
    {
        uint32_t ccode[4];
        ccode[0] = rnia_u(JO_LOAD_LOCAL, 0);
        ccode[1] = rnia_u(JO_LOAD_LOCAL, 1);
        ccode[2] = rnia_u(JO_ADD, 0);
        ccode[3] = rnia_u(JO_RET, 0);
        JValue add2 = rnia_fn(s, "add2", 2, 2, NULL, 0, ccode, 4);
        j_root_push(s, &add2);
        JValue tail = j_array_new(s);
        j_array_push(s, tail, rnia_big_i64(s, 1));
        j_root_push(s, &tail);
        JValue k[2];
        k[0] = add2;
        k[1] = tail;
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_CALL_TUPLE, 0);      /* 0 leading + 1 tail */
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "ari_ct", 0, 0, k, 2, code, 4);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_ARITY);
        rnia_vm_idle(s);
    }

    /* Native passthrough: bound native arity 1, CALL 2 -> ARITY. */
    {
        JValue nat1 = rnia_native(s, "nat1", 1, cb_probe);
        JValue ncls = j_class_new(s, rnia_strz(s, "ANatCls"),
                                  j_value_null(), NULL, 0);
        JValue names[1] = {rnia_strz(s, "n")};
        JValue fns[1] = {nat1};
        j_class_set_method_table(s, ncls, names, fns, 1);
        JValue ninst = j_object_new(s, ncls);
        j_root_push(s, &ninst);
        JValue k[4];
        k[0] = ninst;
        k[1] = rnia_strz(s, "n");
        k[2] = rnia_big_i64(s, 1);
        k[3] = rnia_big_i64(s, 2);
        uint32_t code[6];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_METHOD, 1);
        code[2] = rnia_u(JO_LOAD_CONST, 2);
        code[3] = rnia_u(JO_LOAD_CONST, 3);
        code[4] = rnia_u(JO_CALL, 2);
        code[5] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "ari_nat", 0, 0, k, 4, code, 6);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_ARITY);
        CHECK_C(g_probe_argc == 999);            /* never invoked */
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-13: CALL_TUPLE structural errors ---- */

static void test_n13_call_tuple_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    uint32_t ccode[1];
    ccode[0] = rnia_u(JO_RET, 0);
    JValue callee = rnia_fn(s, "n13c", 0, 0, NULL, 0, ccode, 1);
    j_root_push(s, &callee);

    /* Tail not ARRAY/TUPLE -> BAD_TAG. */
    {
        JValue k[2];
        k[0] = callee;
        k[1] = j_value_float(1.5);
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_CALL_TUPLE, 0);
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "ct_tail", 0, 0, k, 2, code, 4);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        CHECK_C(err.ip == 2);
        rnia_vm_idle(s);
    }

    /* Leading underflow -> VM_STACK_OVERFLOW. */
    {
        JValue tail = j_array_new(s);
        j_root_push(s, &tail);
        JValue k[2];
        k[0] = callee;
        k[1] = tail;
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_CALL_TUPLE, 2);      /* needs callee + 2 args */
        code[3] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "ct_under", 0, 0, k, 2, code, 4);
        JVmErrorInfo err =
            rnia_run_err(s, fn, NULL, 0, JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(err.ip == 2);
        rnia_vm_idle(s);

        /* Only the tail present: fewer than 2 operand slots. */
        uint32_t code2[3];
        code2[0] = rnia_u(JO_LOAD_CONST, 1);
        code2[1] = rnia_u(JO_CALL_TUPLE, 0);
        code2[2] = rnia_u(JO_RET, 0);
        JValue fn2 = rnia_fn(s, "ct_under2", 0, 0, k, 2, code2, 3);
        rnia_run_err(s, fn2, NULL, 0, JR_ERR_VM_STACK_OVERFLOW);
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    /* Unbuffered progress lines survive a kill() during diagnosis. */
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("rnia method: p17_virtual_dispatch\n"); test_p17_virtual_dispatch();
    printf("rnia method: p18_super_chain\n"); test_p18_super_chain();
    printf("rnia method: p19_native_methods\n"); test_p19_native_methods();
    printf("rnia method: p20_bound_values\n"); test_p20_bound_values();
    printf("rnia method: p21_call_tuple\n"); test_p21_call_tuple();
    printf("rnia method: p22_variadic_out\n"); test_p22_variadic_out();
    printf("rnia method: p23_callable_interop\n"); test_p23_callable_interop();
    printf("rnia method: p24_method_exceptions\n");
    test_p24_method_exceptions();
    printf("rnia method: n10_load_method_errors\n");
    test_n10_load_method_errors();
    printf("rnia method: n11_super_errors\n"); test_n11_super_errors();
    printf("rnia method: n12_arity\n"); test_n12_arity();
    printf("rnia method: n13_call_tuple_errors\n");
    test_n13_call_tuple_errors();
    return rnia_report("test_rnia_method");
}
