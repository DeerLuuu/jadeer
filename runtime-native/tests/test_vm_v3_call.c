/* VM v3 call-centric: CALL_METHOD / CALL_SUPER / method index / interning /
 * fast-slow frames (contract docs/JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md).
 *
 * Covers: layout additions, cached string hash, intern canonicalization and GC
 * roots, hashed method resolution against a linear-scan oracle, in-place
 * bytecode frames (no BoundMethod, no argument malloc), native methods
 * (receiver not injected), CALL_SUPER, variadic slow frames, error codes,
 * V1'/V3' validation and the v1/v2 BAD_VERSION gate. */
#include "closure_test_helpers.h"

static JValue g_keep[512];
static size_t g_keep_n = 0;

static JValue keep(JState* s, JValue v) {
    CHECK(g_keep_n < sizeof(g_keep) / sizeof(g_keep[0]));
    g_keep[g_keep_n] = v;
    j_root_push(s, &g_keep[g_keep_n]);
    g_keep_n++;
    return v;
}

/* A canonical interned name string (as the loader produces for name operands). */
static JValue interned(JState* s, const char* text) {
    JValue v = cstr(s, text);
    JString* canon = j_intern_string(s, (JString*)v.as.ptr);
    v.as.ptr = canon;
    return v;
}

static void set_env(const char* name, const char* value) {
#if defined(_MSC_VER)
    CHECK(_putenv_s(name, value == NULL ? "" : value) == 0);
#else
    if (value == NULL) {
        CHECK(unsetenv(name) == 0);
    } else {
        CHECK(setenv(name, value, 1) == 0);
    }
#endif
}

/* Linear-scan oracle (the pre-v3 j_class_find_method algorithm). */
static JValue oracle_find(JState* s, JClass* start, JString* name) {
    for (JClass* k = start; k != NULL; k = k->base) {
        for (size_t i = 0; i < k->method_count; ++i) {
            JValue a;
            JValue b;
            a.tag = JV_STRING;
            a.as.ptr = k->method_names[i];
            b.tag = JV_STRING;
            b.as.ptr = name;
            if (j_string_equal(s, a, b)) return k->method_fns[i];
        }
    }
    return j_value_null();
}

static void check_layout_and_hash(void) {
    JState* s = j_rt_new();
    JValue a;
    JValue b;
    JValue c;
    JValue d;
    uint64_t h1 = 0;
    uint64_t h2 = 0;
    CHECK(s != NULL);
    g_keep_n = 0;

    _Static_assert(sizeof(JClass) == 176, "JClass v3 method index fields");
    _Static_assert(sizeof(JString) == 72, "JString v3 hash cache fields");
    _Static_assert(sizeof(JBytecodeFunction) == 152, "JBytecodeFunction unchanged");
    _Static_assert(offsetof(JBytecodeFunction, frame_flags) == 89,
                   "frame_flags lives in the pre-existing padding at offset 89");

    a = cstr(s, "alpha");
    b = cstr(s, "alpha");
    j_root_push(s, &a);
    j_root_push(s, &b);
    /* The cached hash equals the frozen RN-B j_value_hash formula. */
    CHECK(j_value_hash(s, a, &h1) == true);
    CHECK(j_string_hash(s, a) == h1);
    CHECK(j_string_hash(s, b) == h1);
    CHECK(j_string_hash(s, a) == j_string_hash(s, a)); /* cached, stable */
    CHECK(j_value_hash(s, b, &h2) == true && h2 == h1);
    {
        JValue e1 = cstr(s, "");
        JValue e2 = cstr(s, "");
        uint64_t eh = 0;
        j_root_push(s, &e1);
        j_root_push(s, &e2);
        CHECK(j_string_hash(s, e1) == j_string_hash(s, e2));
        CHECK(j_value_hash(s, e1, &eh) == true && eh == j_string_hash(s, e1));
    }
    c = a;
    c.as.ptr = j_intern_string(s, (JString*)a.as.ptr);
    d = b;
    d.as.ptr = j_intern_string(s, (JString*)b.as.ptr);
    CHECK(c.as.ptr == d.as.ptr);
    CHECK(c.as.ptr == a.as.ptr); /* first inserted object becomes canonical */
    CHECK(s->intern.len == 1);
    { size_t len=0; (void)len; }
    j_root_restore(s, 0);
    j_gc_collect(s);
    /* The intern table keeps exactly the canonical string alive. */
    CHECK(j_gc_object_count(s) == s->intern.len);
    CHECK(j_gc_object_count(s) == 1);
    CHECK(j_string_len(s, c) == 5);
    CHECK(memcmp(j_string_data(s, c), "alpha", 5) == 0);
    j_rt_free(s);
    printf("v3 layout/hash/intern roots: OK\n");
}

static void check_intern_disabled(void) {
    JState* s;
    JValue nm;
    JValue orig;
    JValue cls;
    g_keep_n = 0;
    set_env("JADEER_INTERN", "0");
    s = j_rt_new();
    CHECK(s != NULL);
    nm = cstr(s, "NoIntern");
    orig = nm;
    j_root_push(s, &nm);
    cls = j_class_new(s, nm, j_value_null(), NULL, 0);
    CHECK(s->intern.len == 0);
    CHECK(((JClass*)cls.as.ptr)->name == (JString*)orig.as.ptr);
    j_gc_collect(s);
    j_rt_free(s);
    set_env("JADEER_INTERN", NULL);
    {
        JState* s2 = j_rt_new();
        JValue nm2 = cstr(s2, "InternOn");
        JValue cls2;
        CHECK(s2 != NULL);
        j_root_push(s2, &nm2);
        cls2 = j_class_new(s2, nm2, j_value_null(), NULL, 0);
        CHECK(s2->intern.len == 1);
        CHECK(((JClass*)cls2.as.ptr)->name == j_intern_string(s2, (JString*)nm2.as.ptr));
        j_rt_free(s2);
    }
    printf("JADEER_INTERN=0 switch: OK\n");
}

static JValue make_method_base(JState* s) {
    JValue k[1];
    uint32_t code[4];
    k[0] = j_value_int(100);
    code[0] = cu(JO_LOAD_LOCAL, 1);
    code[1] = cu(JO_LOAD_CONST, 0);
    code[2] = cu(JO_ADD, 0);
    code[3] = cu(JO_RET, 0);
    return keep(s, cfn(s, "Base.m", 2, 2, k, 1, code, 4));
}

static JValue make_method_derived(JState* s) {
    JValue k[1];
    uint32_t code[4];
    k[0] = j_value_int(1);
    code[0] = cu(JO_LOAD_LOCAL, 1);
    code[1] = cu(JO_LOAD_CONST, 0);
    code[2] = cu(JO_ADD, 0);
    code[3] = cu(JO_RET, 0);
    return keep(s, cfn(s, "Derived.m", 2, 2, k, 1, code, 4));
}

static JValue make_selfid(JState* s, const char* label) {
    uint32_t code[2];
    code[0] = cu(JO_LOAD_LOCAL, 0);
    code[1] = cu(JO_RET, 0);
    return keep(s, cfn(s, label, 1, 1, NULL, 0, code, 2));
}

static JResult native_one(JState* s, const JValue* args, size_t argc,
                          JValue* out) {
    (void)s;
    /* The receiver is NOT injected for a native method. */
    if (argc != 1 || args == NULL || args[0].tag != JV_INT ||
        args[0].as.i != 3) {
        return JR_ERR_BAD_ARG;
    }
    *out = j_value_int(33);
    return JR_OK;
}

static void check_method_index_and_calls(void) {
    JState* s = j_rt_new();
    JValue bname;
    JValue dname;
    JValue mname;
    JValue wname;
    JValue oname;
    JValue base_cls;
    JValue der_cls;
    JValue bm;
    JValue dm;
    JValue who;
    JValue only;
    JValue obj;
    JValue n1[1];
    JValue n2[2];
    JMethodSlot slot;
    JVmProfileStats p0;
    JVmProfileStats p1;
    CHECK(s != NULL);
    g_keep_n = 0;

    bname = keep(s, interned(s, "V3Base"));
    dname = keep(s, interned(s, "V3Derived"));
    mname = keep(s, interned(s, "m"));
    wname = keep(s, interned(s, "who"));
    oname = keep(s, interned(s, "only"));
    base_cls = keep(s, j_class_new(s, bname, j_value_null(), NULL, 0));
    der_cls = keep(s, j_class_new(s, dname, base_cls, NULL, 0));
    bm = make_method_base(s);
    dm = make_method_derived(s);
    who = make_selfid(s, "V3Derived.who");
    only = make_selfid(s, "V3Derived.only");
    n1[0] = mname;
    j_class_set_method_table(s, base_cls, n1, &bm, 1);
    n2[0] = mname;
    n2[1] = wname;
    {
        JValue fns[2];
        fns[0] = dm;
        fns[1] = who;
        j_class_set_method_table(s, der_cls, n2, fns, 2);
    }
    obj = keep(s, j_object_new(s, der_cls));

    /* -------- hashed resolution equals the linear-scan oracle -------- */
    {
        JValue names[4];
        JValue cls[2];
        names[0] = mname;
        names[1] = wname;
        names[2] = oname;
        names[3] = interned(s, "absent");
        cls[0] = base_cls;
        cls[1] = der_cls;
        for (size_t ci = 0; ci < 2; ++ci) {
            JClass* c = (JClass*)cls[ci].as.ptr;
            for (size_t ni = 0; ni < 4; ++ni) {
                JString* nm = (JString*)names[ni].as.ptr;
                JValue want = oracle_find(s, c, nm);
                bool found = j_class_resolve_method(s, c, nm, &slot);
                CHECK(found == (want.tag != JV_NULL));
                if (found) {
                    CHECK(slot.owner != NULL);
                    CHECK(slot.own_index < slot.owner->method_count);
                    CHECK(slot.fn.as.ptr == want.as.ptr);
                    CHECK(slot.owner->method_names[slot.own_index] == nm);
                }
            }
        }
        CHECK(j_class_resolve_method(s, (JClass*)der_cls.as.ptr,
                                     (JString*)mname.as.ptr, &slot));
        CHECK(slot.owner == (JClass*)der_cls.as.ptr && slot.own_index == 0);
        CHECK(j_class_resolve_method(s, (JClass*)der_cls.as.ptr,
                                     (JString*)oname.as.ptr, &slot) == false);
        /* 'only' is resolved from Derived after adding it to its own table. */
        {
            JValue names2[3];
            JValue fns2[3];
            JValue only_cls = keep(s, j_class_new(s,
                interned(s, "V3Only"), j_value_null(), NULL, 0));
            names2[0] = oname;
            fns2[0] = only;
            j_class_set_method_table(s, only_cls, names2, fns2, 1);
            CHECK(j_class_resolve_method(s, (JClass*)only_cls.as.ptr,
                                         (JString*)oname.as.ptr, &slot));
            CHECK(slot.owner == (JClass*)only_cls.as.ptr && slot.own_index == 0);
        }
    }

    /* -------- CALL_METHOD: derived override, in place, zero allocation --- */
    {
        JValue k[3];
        uint32_t code[4];
        JValue caller;
        JValue out = j_value_null();
        int64_t iv = 0;
        k[0] = obj;
        k[1] = j_value_int(5);
        k[2] = mname;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_LOAD_CONST, 1);
        code[2] = cu(JO_CALL_METHOD, (1u << 16) | 2u);
        code[3] = cu(JO_RET, 0);
        caller = keep(s, cfn(s, "v3_caller_m", 0, 0, k, 3, code, 4));
        j_vm_profile_stats(s, &p0);
        CHECK(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
        j_vm_profile_stats(s, &p1);
        CHECK(out.tag == JV_INT);
        CHECK(j_bigint_to_i64(s, out, &iv) == JR_OK && iv == 6);
        CHECK(p1.calls_method == p0.calls_method + 1u);
        CHECK(p1.calls_super == p0.calls_super);
        CHECK(p1.bound_methods_materialized == p0.bound_methods_materialized);
        CHECK(p1.frame_bind_mallocs == p0.frame_bind_mallocs);
        CHECK(p1.arg_shifts == p0.arg_shifts + 1u);
        CHECK(p1.frames_fast_pushed == p0.frames_fast_pushed + 1u);
        CHECK(p1.frames_slow_pushed == p0.frames_slow_pushed);
        CHECK(p1.intern_hits > p0.intern_hits);
    }

    /* -------- receiver lands in local slot 0 -------- */
    {
        JValue k[2];
        uint32_t code[3];
        JValue caller;
        JValue out = j_value_null();
        k[0] = obj;
        k[1] = wname;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_CALL_METHOD, 1u);
        code[2] = cu(JO_RET, 0);
        caller = keep(s, cfn(s, "v3_caller_who", 0, 0, k, 2, code, 3));
        CHECK(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
        CHECK(out.tag == JV_OBJECT && out.as.ptr == obj.as.ptr);
    }

    /* -------- CALL_SUPER starts at super_target (base implementation) --- */
    {
        JValue k[3];
        uint32_t code[4];
        JValue caller;
        JValue out = j_value_null();
        int64_t iv = 0;
        k[0] = obj;
        k[1] = j_value_int(7);
        k[2] = mname;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_LOAD_CONST, 1);
        code[2] = cu(JO_CALL_SUPER, (1u << 16) | 2u);
        code[3] = cu(JO_RET, 0);
        caller = keep(s, cfn(s, "v3_caller_super", 0, 0, k, 3, code, 4));
        j_vm_function_set_super_target(s, caller, base_cls);
        j_vm_profile_stats(s, &p0);
        CHECK(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
        j_vm_profile_stats(s, &p1);
        CHECK(out.tag == JV_INT);
        CHECK(j_bigint_to_i64(s, out, &iv) == JR_OK && iv == 107);
        CHECK(p1.calls_super == p0.calls_super + 1u);
        CHECK(p1.bound_methods_materialized == p0.bound_methods_materialized);
    }

    /* -------- native method: declared args only, receiver not injected --- */
    {
        JValue nname = keep(s, interned(s, "n"));
        JValue native_name = cstr(s, "native_n");
        JValue native_fn = keep(s, j_function_new(s, native_name, 1, false,
                                                  native_one));
        JValue ncls_name = keep(s, interned(s, "V3Native"));
        JValue ncls = keep(s, j_class_new(s, ncls_name, j_value_null(), NULL, 0));
        JValue nobj;
        JValue names[1];
        JValue fns[1];
        JValue k[3];
        uint32_t code[4];
        JValue caller;
        JValue out = j_value_null();
        int64_t iv = 0;
        names[0] = nname;
        fns[0] = native_fn;
        j_class_set_method_table(s, ncls, names, fns, 1);
        nobj = keep(s, j_object_new(s, ncls));
        k[0] = nobj;
        k[1] = j_value_int(3);
        k[2] = nname;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_LOAD_CONST, 1);
        code[2] = cu(JO_CALL_METHOD, (1u << 16) | 2u);
        code[3] = cu(JO_RET, 0);
        caller = keep(s, cfn(s, "v3_caller_native", 0, 0, k, 3, code, 4));
        j_vm_profile_stats(s, &p0);
        CHECK(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
        j_vm_profile_stats(s, &p1);
        CHECK(out.tag == JV_INT);
        CHECK(j_bigint_to_i64(s, out, &iv) == JR_OK && iv == 33);
        CHECK(p1.calls_method == p0.calls_method + 1u);
        CHECK(p1.calls_native == p0.calls_native); /* census is CALL-only */
        CHECK(p1.bound_methods_materialized == p0.bound_methods_materialized);
    }

    /* -------- variadic method -> slow frame + packed tail -------- */
    {
        JValue vname = keep(s, interned(s, "v"));
        JValue vcls_name = keep(s, interned(s, "V3Var"));
        JValue vcls = keep(s, j_class_new(s, vcls_name, j_value_null(), NULL, 0));
        JValue vfn;
        JValue vobj;
        JValue names[1];
        JValue fns[1];
        JValue k[4];
        uint32_t vcode[2];
        uint32_t code[5];
        JValue caller;
        JValue out = j_value_null();
        vcode[0] = cu(JO_LOAD_LOCAL, 1);
        vcode[1] = cu(JO_RET, 0);
        vfn = keep(s, cfn(s, "V3Var.v", 2, 2, NULL, 0, vcode, 2));
        j_vm_function_set_variadic(s, vfn);
        names[0] = vname;
        fns[0] = vfn;
        j_class_set_method_table(s, vcls, names, fns, 1);
        vobj = keep(s, j_object_new(s, vcls));
        k[0] = vobj;
        k[1] = j_value_int(11);
        k[2] = j_value_int(22);
        k[3] = vname;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_LOAD_CONST, 1);
        code[2] = cu(JO_LOAD_CONST, 2);
        code[3] = cu(JO_CALL_METHOD, (2u << 16) | 3u);
        code[4] = cu(JO_RET, 0);
        caller = keep(s, cfn(s, "v3_caller_var", 0, 0, k, 4, code, 5));
        j_vm_profile_stats(s, &p0);
        CHECK(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
        j_vm_profile_stats(s, &p1);
        CHECK(out.tag == JV_TUPLE && out.as.ptr != NULL);
        {
            JTuple* tp = (JTuple*)out.as.ptr;
            CHECK(tp->len == 2);
            CHECK(tp->items[0].tag == JV_INT && tp->items[0].as.i == 11);
            CHECK(tp->items[1].tag == JV_INT && tp->items[1].as.i == 22);
        }
        CHECK(p1.frames_slow_pushed == p0.frames_slow_pushed + 1u);
        CHECK(p1.frames_fast_pushed == p0.frames_fast_pushed);
        CHECK(p1.variadic_packs > p0.variadic_packs);
        CHECK(p1.arg_shifts == p0.arg_shifts + 1u);
        CHECK(p1.bound_methods_materialized == p0.bound_methods_materialized);
    }

    /* -------- error codes and their unit location -------- */
    {
        JValue k[2];
        uint32_t code[3];
        JValue caller;
        JValue out;
        k[0] = obj;
        k[1] = interned(s, "absent");
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_CALL_METHOD, 1u);
        code[2] = cu(JO_RET, 0);
        caller = keep(s, cfn(s, "v3_err_notfound", 0, 0, k, 2, code, 3));
        out = j_value_null();
        CHECK(j_vm_run(s, caller, NULL, 0, &out) == JR_ERR_NOT_FOUND);
        {
            JVmErrorInfo info;
            j_vm_last_error(s, &info);
            CHECK(info.code == JR_ERR_NOT_FOUND);
            CHECK(info.ip == 1);
            CHECK(info.fn.as.ptr == caller.as.ptr);
        }
        k[0] = j_value_int(1);
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_CALL_METHOD, 1u);
        caller = keep(s, cfn(s, "v3_err_badtag", 0, 0, k, 2, code, 3));
        CHECK(j_vm_run(s, caller, NULL, 0, &out) == JR_ERR_BAD_TAG);
        k[0] = obj;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_CALL_SUPER, 1u);
        caller = keep(s, cfn(s, "v3_err_nosuper", 0, 0, k, 2, code, 3));
        CHECK(j_vm_run(s, caller, NULL, 0, &out) == JR_ERR_BAD_STATE);
        /* Valid name constant but empty operand area -> stack overflow. */
        k[0] = mname;
        code[0] = cu(JO_CALL_METHOD, 0u);
        code[1] = cu(JO_RET, 0);
        caller = keep(s, cfn(s, "v3_err_empty", 0, 0, k, 1, code, 2));
        CHECK(j_vm_run(s, caller, NULL, 0, &out) == JR_ERR_VM_STACK_OVERFLOW);
    }

    /* -------- V3' constant-tag validation and V1' reserved opcode -------- */
    {
        JValue k[1];
        uint32_t code[2];
        JValue bad;
        k[0] = j_value_int(42);
        code[0] = cu(JO_CALL_METHOD, 0u);
        code[1] = cu(JO_RET, 0);
        bad = keep(s, cfn(s, "v3_bad_const", 0, 0, k, 1, code, 2));
        CHECK(j_vm_validate(s, bad) == JR_ERR_BAD_ENCODING);
        {
            uint32_t badop[2];
            badop[0] = 0x51000000u; /* first reserved opcode after CALL_SUPER */
            badop[1] = cu(JO_RET, 0);
            bad = keep(s, cfn(s, "v3_bad_op", 0, 0, NULL, 0, badop, 2));
            CHECK(j_vm_validate(s, bad) == JR_ERR_BAD_ENCODING);
        }
        {
            /* Out-of-range name_ci for CALL_METHOD. */
            uint32_t badci[2];
            badci[0] = cu(JO_CALL_METHOD, 5u); /* const_count == 0 */
            badci[1] = cu(JO_RET, 0);
            bad = keep(s, cfn(s, "v3_bad_ci", 0, 0, NULL, 0, badci, 2));
            CHECK(j_vm_validate(s, bad) == JR_ERR_BAD_ENCODING);
        }
    }

    /* -------- v1/v2 images are rejected with BAD_VERSION, zero side effects */
    {
        JValue mod = keep(s, j_vm_module_new(s, interned(s, "v3_mod")));
        uint32_t mcode[2];
        JValue mfn;
        char* bytes = NULL;
        size_t len = 0;
        unsigned char* buf;
        mcode[0] = cu(JO_LOAD_NULL, 0);
        mcode[1] = cu(JO_RET, 0);
        mfn = keep(s, cfn(s, "v3_main", 0, 0, NULL, 0, mcode, 2));
        j_vm_function_set_home(s, mfn, mod);
        CHECK(j_vm_module_add_function(s, mod, mfn) == JR_OK);
        CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
        CHECK(len >= 40 && memcmp(bytes, "JADEERBC", 8) == 0);
        CHECK((bytes[8] & 0xFF) == 3 && bytes[9] == 0 && bytes[10] == 0 && bytes[11] == 0);
        buf = (unsigned char*)malloc(len);
        CHECK(buf != NULL);
        for (unsigned v = 1; v <= 2; ++v) {
            JValue out = j_value_int(777);
            memcpy(buf, bytes, len);
            buf[8] = (unsigned char)v;
            buf[9] = buf[10] = buf[11] = 0;
            CHECK(j_bc_load(s, (const char*)buf, len, &out) == JR_ERR_BAD_VERSION);
            CHECK(out.tag == JV_INT && out.as.i == 777);
        }
        free(buf);
        j_bc_free(bytes);
    }

    j_rt_free(s);
    printf("v3 CALL_METHOD/CALL_SUPER/method index: OK\n");
}

/* A1 (contract section 12.3): JO_ARRAY_POP clears the vacated slot. */
static void check_array_pop_clears_slot(void) {
    JState* s = j_rt_new();
    JValue k[2];
    uint32_t code[8];
    JValue arr;
    JValue elem;
    JValue caller;
    JValue out = j_value_null();
    CHECK(s != NULL);
    g_keep_n = 0;
    arr = keep(s, j_array_new(s));
    elem = keep(s, cstr(s, "pop-elem"));
    k[0] = arr;
    k[1] = elem;
    code[0] = cu(JO_LOAD_CONST, 0);
    code[1] = cu(JO_LOAD_CONST, 1);
    code[2] = cu(JO_ARRAY_PUSH, 0);
    code[3] = cu(JO_LOAD_CONST, 0);
    code[4] = cu(JO_ARRAY_POP, 0);
    code[5] = cu(JO_POP, 0);
    code[6] = cu(JO_LOAD_NULL, 0);
    code[7] = cu(JO_RET, 0);
    caller = keep(s, cfn(s, "v3_array_pop", 0, 0, k, 2, code, 8));
    CHECK(j_vm_run(s, caller, NULL, 0, &out) == JR_OK);
    CHECK(((JArray*)arr.as.ptr)->len == 0);
    CHECK(((JArray*)arr.as.ptr)->items[0].tag == JV_NULL);
    CHECK(out.tag == JV_NULL);
    j_rt_free(s);
    printf("v3 Array pop clears slot: OK\n");
}

int main(void) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    set_env("JADEER_INTERN", NULL);
    check_layout_and_hash();
    check_intern_disabled();
    check_method_index_and_calls();
    check_array_pop_clears_slot();
    printf("test_vm_v3_call: all VM v3 call-centric checks passed\n");
    return 0;
}
