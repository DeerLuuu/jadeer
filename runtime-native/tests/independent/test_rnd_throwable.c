/* Independent verification: RN-D JThrowable object model, matching, value
 * interop, immutability, frozen layouts and abort-class programming errors.
 *
 * Contract: docs/RUNTIME_NATIVE_EXCEPTIONS_CONTRACT.md sections 2/3.1/5.1/
 * 7 and matrix rows RN-D-P-01..05, RN-D-P-31, RN-D-N-01, RN-D-N-02.
 * Built on the public API plus the frozen internal layouts named by the
 * contract (white-box size/offset assertions). */
#include "rnd_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* ---- RN-D-P-31: frozen x64 layouts (contract 2.1/3.1/5.1) ---- */

_Static_assert(JV_OBJECT == 9 && JV_TASK == 12 && JV_BIGINT == 13 &&
                   JV_BYTECODE_FN == 14,
               "no new JTag: throwable uses JV_OBJECT");
_Static_assert(OBJ_THROWABLE == 14, "OBJ_THROWABLE appended as kind 14");
_Static_assert(sizeof(JValue) == 16, "JValue size unchanged on x64");
_Static_assert(sizeof(JVmExEntry) == 20, "JVmExEntry size on x64");

#if defined(_M_X64) || defined(_M_AMD64) || defined(__x86_64__)
_Static_assert(sizeof(JThrowable) == 56, "JThrowable size on x64");
_Static_assert(offsetof(JThrowable, cls) == 24, "JThrowable.cls offset");
_Static_assert(offsetof(JThrowable, message) == 32,
               "JThrowable.message offset");
_Static_assert(offsetof(JThrowable, cause) == 40, "JThrowable.cause offset");
_Static_assert(sizeof(JVmFrame) == 24, "JVmFrame size on x64");
_Static_assert(offsetof(JVmFrame, base) == 0 &&
                   offsetof(JVmFrame, ip) == 8 &&
                   offsetof(JVmFrame, ret_pending) == 16,
               "JVmFrame appended ret_pending after ip");
_Static_assert(sizeof(JVm) == 240, "JVm size on x64 (RN-F + Exceptions v1 E-05)");
_Static_assert(offsetof(JVm, stack_root) == 128,
               "JVm.stack_root offset unchanged");
_Static_assert(offsetof(JVm, pending_ex) == 136 &&
                   offsetof(JVm, pending_ret) == 144 &&
                   offsetof(JVm, ex_root) == 152 &&
                   offsetof(JVm, ret_root) == 160 &&
                   offsetof(JVm, scan_frame) == 168 &&
                   offsetof(JVm, scan_entry) == 176 &&
                   offsetof(JVm, scan_ip) == 184,
               "JVm seven appended fields follow stack_root");
_Static_assert(offsetof(JVm, owner) == 192,
               "JVm.owner appended by RN-F at 192");
_Static_assert(sizeof(JBytecodeFunction) == 152,
                "JBytecodeFunction size on x64 (RN-I-A appends "
                "home/variadic/super_target)");
_Static_assert(offsetof(JBytecodeFunction, validated) == 88 &&
                   offsetof(JBytecodeFunction, ex_table) == 96 &&
                   offsetof(JBytecodeFunction, ex_count) == 104,
               "JBytecodeFunction ex_table/ex_count appended after validated");
#endif

static void test_layout_runtime(void) {
    CHECK_C(sizeof(JThrowable) == 56);
    CHECK_C(sizeof(JVmExEntry) == 20);
    CHECK_C(sizeof(JVmFrame) == 24);
    CHECK_C(sizeof(JVm) == 240);
    CHECK_C(sizeof(JBytecodeFunction) == 152);
    CHECK_C(sizeof(JValue) == 16);
}

/* ---- RN-D-P-01: three construction shapes, handle, identity roundtrip ---- */

static void test_construction(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "BaseErr", j_value_null());
    JValue sub = rnd_class(s, "SubErr", base);
    JValue msg = rnd_strz(s, "boom");
    JValue bare = j_throwable_new(s, base, j_value_null(), j_value_null());
    JValue with_msg = j_throwable_new(s, sub, msg, j_value_null());
    JValue with_cause = j_throwable_new(s, sub, msg, bare);

    /* Handles: tag JV_OBJECT, non-NULL, white-box kind == OBJ_THROWABLE. */
    CHECK_C(bare.tag == JV_OBJECT && bare.as.ptr != NULL);
    CHECK_C(((const JGcObject*)bare.as.ptr)->kind == OBJ_THROWABLE);
    CHECK_C(with_msg.tag == JV_OBJECT && with_msg.as.ptr != NULL);
    CHECK_C(((const JGcObject*)with_msg.as.ptr)->kind == OBJ_THROWABLE);
    CHECK_C(with_cause.tag == JV_OBJECT && with_cause.as.ptr != NULL);
    CHECK_C(((const JGcObject*)with_cause.as.ptr)->kind == OBJ_THROWABLE);
    CHECK_C(j_value_is_throwable(bare));
    CHECK_C(j_value_is_throwable(with_msg));
    CHECK_C(j_value_is_throwable(with_cause));

    /* Bare: class only; message/cause default to JV_NULL. */
    JValue got = j_throwable_class(s, bare);
    CHECK_C(got.tag == JV_OBJECT && got.as.ptr == base.as.ptr);
    CHECK_C(j_value_is_null(j_throwable_message(s, bare)));
    CHECK_C(j_value_is_null(j_throwable_cause(s, bare)));

    /* With message: class/message identity roundtrip. */
    got = j_throwable_class(s, with_msg);
    CHECK_C(got.tag == JV_OBJECT && got.as.ptr == sub.as.ptr);
    JValue gm = j_throwable_message(s, with_msg);
    CHECK_C(gm.tag == JV_STRING && gm.as.ptr == msg.as.ptr);
    CHECK_C(j_string_len(s, gm) == 4);
    CHECK_C(memcmp(j_string_data(s, gm), "boom", 4) == 0);
    CHECK_C(j_value_is_null(j_throwable_cause(s, with_msg)));

    /* With cause: all three fields roundtrip by identity. */
    CHECK_C(j_throwable_class(s, with_cause).as.ptr == sub.as.ptr);
    CHECK_C(j_throwable_message(s, with_cause).as.ptr == msg.as.ptr);
    JValue gc = j_throwable_cause(s, with_cause);
    CHECK_C(gc.tag == JV_OBJECT && gc.as.ptr == bare.as.ptr);

    /* White-box field view agrees with the accessors. */
    const JThrowable* tp = (const JThrowable*)with_cause.as.ptr;
    {
        JValue wbcls;
        wbcls.tag = JV_OBJECT;
        wbcls.as.ptr = (void*)tp->cls;
        CHECK_C(wbcls.as.ptr == sub.as.ptr);
    }
    CHECK_C(tp->message != NULL &&
            (void*)tp->message == msg.as.ptr);
    CHECK_C(tp->cause.as.ptr == bare.as.ptr);

    /* Message keeps arbitrary bytes, including an embedded NUL. */
    {
        JValue raw;
        CHECK(j_string_new(s, "a\0b", 3, &raw) == JR_OK);
        JValue traw = j_throwable_new(s, base, raw, j_value_null());
        JValue mraw = j_throwable_message(s, traw);
        CHECK_C(mraw.tag == JV_STRING && mraw.as.ptr == raw.as.ptr);
        CHECK_C(j_string_len(s, mraw) == 3);
        CHECK_C(memcmp(j_string_data(s, mraw), "a\0b", 3) == 0);
    }

    /* j_value_is_throwable never aborts and rejects every non-throwable. */
    CHECK_C(!j_value_is_throwable(j_value_null()));
    CHECK_C(!j_value_is_throwable(j_value_bool(true)));
    CHECK_C(!j_value_is_throwable(j_value_float(1.5)));
    CHECK_C(!j_value_is_throwable(msg));
    CHECK_C(!j_value_is_throwable(base));
    CHECK_C(!j_value_is_throwable(sub));
    {
        JValue mod = j_vm_module_new(s, rnd_strz(s, "m"));
        CHECK_C(!j_value_is_throwable(mod));
        JValue obj = j_object_new(s, base);
        CHECK_C(!j_value_is_throwable(obj));
        JValue arr = j_array_new(s);
        CHECK_C(!j_value_is_throwable(arr));
        uint32_t code[1] = {rnd_u(JO_RET, 0)};
        JValue fn = rnd_fn(s, "f", 0, 0, NULL, 0, code, 1);
        CHECK_C(!j_value_is_throwable(fn));
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-02: four-level acyclic cause chain ---- */

static void test_cause_chain(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "ChainErr", j_value_null());
    JValue chain[4];
    for (int i = 0; i < 4; ++i) {
        char text[16];
        snprintf(text, sizeof text, "level%d", i);
        JValue msg = rnd_strz(s, text);
        chain[i] = j_throwable_new(s, base, msg,
                                   i == 0 ? j_value_null() : chain[i - 1]);
        CHECK_C(j_value_is_throwable(chain[i]));
    }

    /* Root only the top; the whole family must stay reachable through it. */
    JValue top = chain[3];
    j_root_push(s, &top);
    size_t live = j_gc_object_count(s);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == live);

    /* Walk the chain from the top and prove it terminates at JV_NULL. */
    JValue cur = top;
    for (int i = 3; i >= 0; --i) {
        char text[16];
        snprintf(text, sizeof text, "level%d", i);
        CHECK_C(j_value_is_throwable(cur));
        CHECK_C(cur.as.ptr == chain[i].as.ptr);
        CHECK_C(j_throwable_class(s, cur).as.ptr == base.as.ptr);
        JValue m = j_throwable_message(s, cur);
        CHECK_C(m.tag == JV_STRING);
        CHECK_C(j_string_len(s, m) == strlen(text));
        CHECK_C(memcmp(j_string_data(s, m), text, strlen(text)) == 0);
        cur = j_throwable_cause(s, cur);
        if (i > 0) {
            CHECK_C(cur.tag == JV_OBJECT && cur.as.ptr != NULL);
        }
    }
    CHECK_C(j_value_is_null(cur));

    /* Each link is an independent GC object: family is reclaimable as a whole
     * once the single top root is gone (no cycle, no hidden root). */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-03: matches() and VM dispatch agree ---- */

static bool vm_throw_caught(JState* s, JValue ex, JValue candidate) {
    JValue k[2];
    k[0] = ex;
    k[1] = candidate;
    uint32_t code[4];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_THROW, 0);
    code[2] = rnd_u(JO_NOP, 0);
    code[3] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "matchprobe", 0, 0, k, 2, code, 4);
    JVmExEntry e = rnd_ex(0, 2, 3, JVX_EXCEPT, 1);
    j_vm_function_set_ex_table(s, fn, &e, 1);
    JValue out = j_value_float(-1.0);
    JResult rc = j_vm_run(s, fn, NULL, 0, &out);
    CHECK_C(j_value_equal(s, out, ex));
    if (rc == JR_OK) {
        CHECK_C(out.as.ptr == ex.as.ptr);
        return true;
    }
    CHECK_C(rc == JR_ERR_UNCAUGHT);
    CHECK_C(out.as.ptr == ex.as.ptr);
    JVmErrorInfo err;
    j_vm_last_error(s, &err);
    CHECK_C(err.code == JR_ERR_UNCAUGHT);
    return false;
}

static void test_matches(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "BaseErr", j_value_null());
    JValue mid = rnd_class(s, "MidErr", base);
    JValue leaf = rnd_class(s, "LeafErr", mid);
    JValue other = rnd_class(s, "OtherErr", j_value_null());
    JValue t = j_throwable_new(s, leaf, rnd_strz(s, "leaf"), j_value_null());

    CHECK_C(j_throwable_matches(s, t, leaf));
    CHECK_C(j_throwable_matches(s, t, mid));
    CHECK_C(j_throwable_matches(s, t, base)); /* three-level transitive */
    CHECK_C(!j_throwable_matches(s, t, other));
    CHECK_C(j_throwable_matches(s, t, j_value_null())); /* wildcard */

    /* Unrelated hierarchy, to make sure matching is by ancestry only. */
    JValue other_base = rnd_class(s, "OtherBase", j_value_null());
    JValue other_sub = rnd_class(s, "OtherSub", other_base);
    CHECK_C(!j_throwable_matches(s, t, other_base));
    CHECK_C(!j_throwable_matches(s, t, other_sub));

    /* Dispatch uses the very same relation. */
    CHECK_C(vm_throw_caught(s, t, leaf));
    CHECK_C(vm_throw_caught(s, t, mid));
    CHECK_C(vm_throw_caught(s, t, base));
    CHECK_C(!vm_throw_caught(s, t, other));
    CHECK_C(!vm_throw_caught(s, t, other_base));
    CHECK_C(vm_throw_caught(s, t, j_value_null()));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-04: throwable as an ordinary JV_OBJECT value ---- */

static bool eq_via_vm(JState* s, JValue a, JValue b) {
    JValue k[2];
    k[0] = a;
    k[1] = b;
    uint32_t code[4];
    code[0] = rnd_u(JO_LOAD_CONST, 0);
    code[1] = rnd_u(JO_LOAD_CONST, 1);
    code[2] = rnd_u(JO_EQ, 0);
    code[3] = rnd_u(JO_RET, 0);
    JValue fn = rnd_fn(s, "eqprobe", 0, 0, k, 2, code, 4);
    JValue out = rnd_run_ok(s, fn, NULL, 0);
    CHECK(out.tag == JV_BOOL);
    return out.as.b;
}

static void test_value_interop(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = rnd_class(s, "ValErr", j_value_null());
    JValue t1 = j_throwable_new(s, cls, rnd_strz(s, "same"), j_value_null());
    JValue t2 = j_throwable_new(s, cls, rnd_strz(s, "same"), j_value_null());

    /* Array element. */
    JValue arr = j_array_new(s);
    j_array_push(s, arr, t1);
    CHECK_C(j_array_len(s, arr) == 1);
    CHECK_C(j_array_get(s, arr, 0).as.ptr == t1.as.ptr);
    CHECK_C(j_array_contains(s, arr, t1));
    CHECK_C(!j_array_contains(s, arr, t2));

    /* Tuple element. */
    JValue items[2];
    items[0] = t1;
    items[1] = j_value_float(1.0);
    JValue tup = j_tuple_new(s, items, 2);
    CHECK_C(j_tuple_len(s, tup) == 2);
    CHECK_C(j_tuple_get(s, tup, 0).as.ptr == t1.as.ptr);

    /* Object field. */
    JValue fname = rnd_strz(s, "f");
    JValue holder_cls = j_class_new(s, rnd_strz(s, "Holder"), j_value_null(),
                                    &fname, 1);
    JValue obj = j_object_new(s, holder_cls);
    j_object_set(s, obj, 0, t1);
    CHECK_C(j_object_get(s, obj, 0).as.ptr == t1.as.ptr);

    /* Constant pool / return value: the same handle comes back. */
    {
        JValue k[1];
        k[0] = t1;
        uint32_t code[2];
        code[0] = rnd_u(JO_LOAD_CONST, 0);
        code[1] = rnd_u(JO_RET, 0);
        JValue fn = rnd_fn(s, "retconst", 0, 0, k, 1, code, 2);
        JValue out = rnd_run_ok(s, fn, NULL, 0);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == t1.as.ptr);
    }

    /* Function argument and return value: id(t1) returns the same handle. */
    {
        uint32_t idcode[2];
        idcode[0] = rnd_u(JO_LOAD_LOCAL, 0);
        idcode[1] = rnd_u(JO_RET, 0);
        JValue id = rnd_fn(s, "id", 1, 1, NULL, 0, idcode, 2);
        JValue ck[2];
        ck[0] = id;
        ck[1] = t1;
        uint32_t ccode[4];
        ccode[0] = rnd_u(JO_LOAD_CONST, 0);
        ccode[1] = rnd_u(JO_LOAD_CONST, 1);
        ccode[2] = rnd_u(JO_CALL, 1);
        ccode[3] = rnd_u(JO_RET, 0);
        JValue caller = rnd_fn(s, "caller", 0, 0, ck, 2, ccode, 4);
        JValue out = rnd_run_ok(s, caller, NULL, 0);
        CHECK_C(out.tag == JV_OBJECT && out.as.ptr == t1.as.ptr);
    }

    /* Identity equality (same handle true; two equal-looking objects false). */
    CHECK_C(j_value_equal(s, t1, t1));
    CHECK_C(!j_value_equal(s, t1, t2));
    CHECK_C(eq_via_vm(s, t1, t1));
    CHECK_C(!eq_via_vm(s, t1, t2));

    /* Unhashable, exactly like every other JV_OBJECT handle. */
    {
        uint64_t hash = 0;
        CHECK_C(!j_value_hash(s, t1, &hash));
        JValue dict = j_dict_new(s);
        bool inserted = true;
        CHECK_C(j_dict_put(s, dict, t1, j_value_float(1.0), &inserted) ==
                JR_ERR_UNHASHABLE);
        JValue set = j_set_new(s);
        inserted = true;
        CHECK_C(j_set_add(s, set, t1, &inserted) == JR_ERR_UNHASHABLE);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-D-P-05: immutable fields survive GC churn ---- */

static void test_immutability(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base = rnd_class(s, "ChurnErr", j_value_null());
    JValue sub = rnd_class(s, "ChurnSub", base);
    JValue msg = rnd_strz(s, "stable-message");
    JValue cause = j_throwable_new(s, base, rnd_strz(s, "root-cause"),
                                   j_value_null());
    JValue t = j_throwable_new(s, sub, msg, cause);
    j_root_push(s, &t); /* only the throwable is rooted */

    const void* cls_before = j_throwable_class(s, t).as.ptr;
    const void* msg_before = j_throwable_message(s, t).as.ptr;
    const void* cause_before = j_throwable_cause(s, t).as.ptr;

    /* The API surface has no setter: j_throwable_new/class/message/cause/
     * matches plus j_value_is_throwable are the whole RN-D throwable API.
     * Run many stress collections while the single root keeps the family. */
    j_gc_set_stress(s, true);
    for (int i = 0; i < 100; ++i) {
        JValue a = j_array_new(s);
        j_array_push(s, a, t);
        if ((i % 10) == 0) j_gc_collect(s);
    }
    j_gc_set_stress(s, false);
    j_gc_collect(s);

    CHECK_C(j_throwable_class(s, t).as.ptr == cls_before);
    CHECK_C(j_throwable_message(s, t).as.ptr == msg_before);
    CHECK_C(j_throwable_cause(s, t).as.ptr == cause_before);
    CHECK_C(j_throwable_class(s, t).as.ptr == sub.as.ptr);
    CHECK_C(j_throwable_message(s, t).as.ptr == msg.as.ptr);
    CHECK_C(j_string_len(s, j_throwable_message(s, t)) == 14);
    CHECK_C(memcmp(j_string_data(s, j_throwable_message(s, t)),
                   "stable-message", 14) == 0);
    JValue c = j_throwable_cause(s, t);
    CHECK_C(j_string_len(s, j_throwable_message(s, c)) == 10);
    CHECK_C(memcmp(j_string_data(s, j_throwable_message(s, c)),
                   "root-cause", 10) == 0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_layout(void) {
    test_layout_runtime();
}

/* ---- RN-D-N-01 / RN-D-N-02: abort-class programming errors ---- */

static void throwable_abort_child(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue cls = rnd_class(s, "AbortErr", j_value_null());
    JValue str = rnd_strz(s, "msg");
    JValue t = j_throwable_new(s, cls, str, j_value_null());
    JValue mod;
    JValue obj;
    {
        JValue mname = rnd_strz(s, "abortmod");
        mod = j_vm_module_new(s, mname);
        obj = j_object_new(s, cls);
    }

    if (strcmp(mode, "new-null-state") == 0) {
        (void)j_throwable_new(NULL, cls, str, t);
    } else if (strcmp(mode, "new-cls-string") == 0) {
        (void)j_throwable_new(s, str, j_value_null(), j_value_null());
    } else if (strcmp(mode, "new-cls-null") == 0) {
        (void)j_throwable_new(s, j_value_null(), j_value_null(),
                              j_value_null());
    } else if (strcmp(mode, "new-cls-module") == 0) {
        (void)j_throwable_new(s, mod, j_value_null(), j_value_null());
    } else if (strcmp(mode, "new-cls-object") == 0) {
        (void)j_throwable_new(s, obj, j_value_null(), j_value_null());
    } else if (strcmp(mode, "new-cls-bool") == 0) {
        (void)j_throwable_new(s, j_value_bool(true), j_value_null(),
                              j_value_null());
    } else if (strcmp(mode, "new-msg-bool") == 0) {
        (void)j_throwable_new(s, cls, j_value_bool(true), j_value_null());
    } else if (strcmp(mode, "new-msg-float") == 0) {
        (void)j_throwable_new(s, cls, j_value_float(1.0), j_value_null());
    } else if (strcmp(mode, "new-msg-class") == 0) {
        (void)j_throwable_new(s, cls, cls, j_value_null());
    } else if (strcmp(mode, "new-msg-throwable") == 0) {
        (void)j_throwable_new(s, cls, t, j_value_null());
    } else if (strcmp(mode, "new-cause-string") == 0) {
        (void)j_throwable_new(s, cls, j_value_null(), str);
    } else if (strcmp(mode, "new-cause-class") == 0) {
        (void)j_throwable_new(s, cls, j_value_null(), cls);
    } else if (strcmp(mode, "new-cause-object") == 0) {
        (void)j_throwable_new(s, cls, j_value_null(), obj);
    } else if (strcmp(mode, "accessor-class-bad-class") == 0) {
        (void)j_throwable_class(s, cls);
    } else if (strcmp(mode, "accessor-class-bad-null") == 0) {
        (void)j_throwable_class(s, j_value_null());
    } else if (strcmp(mode, "accessor-class-bad-module") == 0) {
        (void)j_throwable_class(s, mod);
    } else if (strcmp(mode, "accessor-message-bad-null") == 0) {
        (void)j_throwable_message(s, j_value_null());
    } else if (strcmp(mode, "accessor-message-bad-string") == 0) {
        (void)j_throwable_message(s, str);
    } else if (strcmp(mode, "accessor-message-bad-object") == 0) {
        (void)j_throwable_message(s, obj);
    } else if (strcmp(mode, "accessor-cause-bad-class") == 0) {
        (void)j_throwable_cause(s, cls);
    } else if (strcmp(mode, "accessor-cause-bad-float") == 0) {
        (void)j_throwable_cause(s, j_value_float(2.0));
    } else if (strcmp(mode, "accessor-cause-bad-module") == 0) {
        (void)j_throwable_cause(s, mod);
    } else if (strcmp(mode, "matches-bad-t-float") == 0) {
        (void)j_throwable_matches(s, j_value_float(2.0), j_value_null());
    } else if (strcmp(mode, "matches-bad-t-null") == 0) {
        (void)j_throwable_matches(s, j_value_null(), j_value_null());
    } else if (strcmp(mode, "matches-bad-t-class") == 0) {
        (void)j_throwable_matches(s, cls, j_value_null());
    } else if (strcmp(mode, "matches-bad-t-object") == 0) {
        (void)j_throwable_matches(s, obj, j_value_null());
    } else if (strcmp(mode, "matches-bad-cls-float") == 0) {
        (void)j_throwable_matches(s, t, j_value_float(2.0));
    } else if (strcmp(mode, "matches-bad-cls-string") == 0) {
        (void)j_throwable_matches(s, t, str);
    } else if (strcmp(mode, "matches-bad-cls-module") == 0) {
        (void)j_throwable_matches(s, t, mod);
    } else if (strcmp(mode, "matches-bad-cls-object") == 0) {
        (void)j_throwable_matches(s, t, obj);
    } else {
        /* Unknown child mode: exit cleanly so the parent reports failure. */
        j_rt_free(s);
        exit(0);
    }
    /* Reaching this line means the aborting API did not abort. */
    j_rt_free(s);
    exit(0);
}

static void test_abort_cases(const char* argv0) {
    static const char* const modes[] = {
        "new-null-state", "new-cls-string", "new-cls-null",
        "new-cls-module", "new-cls-object", "new-cls-bool",
        "new-msg-bool", "new-msg-float", "new-msg-class",
        "new-msg-throwable", "new-cause-string", "new-cause-class",
        "new-cause-object",
        "accessor-class-bad-class", "accessor-class-bad-null",
        "accessor-class-bad-module", "accessor-message-bad-null",
        "accessor-message-bad-string", "accessor-message-bad-object",
        "accessor-cause-bad-class", "accessor-cause-bad-float",
        "accessor-cause-bad-module", "matches-bad-t-float",
        "matches-bad-t-null", "matches-bad-t-class", "matches-bad-t-object",
        "matches-bad-cls-float", "matches-bad-cls-string",
        "matches-bad-cls-module", "matches-bad-cls-object"
    };
    rnd_expect_aborts(argv0, modes, sizeof modes / sizeof modes[0],
                      "throwable");
    printf("abort_cases: OK (%zu modes)\n",
           sizeof modes / sizeof modes[0]);
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc > 1) {
        throwable_abort_child(argv[1]);
        return 0;
    }
    test_layout();
    test_construction();
    test_cause_chain();
    test_matches();
    test_value_interop();
    test_immutability();
    test_abort_cases(argv[0]);
    return rnd_report("test_rnd_throwable");
}
