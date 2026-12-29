/* Independent verification: GC integration for RN-C objects (RN-C contract
 * section 8.2, matrix RN-C-P-GC1..GC4). White-box assertions use the frozen
 * layouts (contract 1.1/2.1/3.1/4.1). */
#include "rnc_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static JResult cb_noop(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)s; (void)args; (void)argc;
    *out = j_value_null();
    return JR_OK;
}

/* RN-C-P-GC1: rooted object -> class/name/field children survive stress
 * without individual roots; rooted callable -> fn/receiver survive; unroot
 * reclaims the whole family. */
static void test_root_family(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    /* Stress is already on: root every handle right after creation. */
    JValue cn = j_value_null();
    CHECK(j_string_new(s, "Fam", 3, &cn) == JR_OK);
    j_root_push(s, &cn);
    JValue cf[1];
    CHECK(j_string_new(s, "data", 4, &cf[0]) == JR_OK);
    j_root_push(s, &cf[0]);
    JValue cls = j_class_new(s, cn, j_value_null(), cf, 1);
    j_root_push(s, &cls);
    JValue obj = j_object_new(s, cls);
    j_root_push(s, &obj);

    /* Field holds a string child that is never rooted directly. */
    JValue child = j_value_null();
    CHECK(j_string_new(s, "field-value", 11, &child) == JR_OK);
    j_object_set(s, obj, 0, child);

    JValue fname = j_value_null();
    CHECK(j_string_new(s, "cb", 2, &fname) == JR_OK);
    j_root_push(s, &fname);
    JValue fn = j_function_new(s, fname, 0, false, cb_noop);
    j_root_push(s, &fn);
    JValue cal = j_callable_from_function(s, fn);
    j_root_push(s, &cal);
    JValue bound = j_callable_bind(s, fn, obj);   /* receiver: the object */
    j_root_push(s, &bound);

    /* Churny allocations under stress; roots above keep families alive. */
    for (int i = 0; i < 200; i++) {
        JValue tmp = j_array_new(s);
        j_array_push(s, tmp, j_value_float((double)i));
        JValue to = j_object_new(s, cls);       /* garbage object */
        (void)to;
    }
    j_gc_collect(s);

    /* Rooted object's class, class name, field names, field string alive. */
    CHECK_C(j_object_get(s, obj, 0).as.ptr == child.as.ptr);
    CHECK_C(j_string_len(s, j_class_name(s, cls)) == 3);
    CHECK_C(j_object_class(s, obj).as.ptr == cls.as.ptr);
    /* Rooted callables' fn / receiver alive. */
    CHECK_C(j_callable_function(s, cal).as.ptr == fn.as.ptr);
    CHECK_C(j_callable_receiver(s, bound).as.ptr == obj.as.ptr);
    CHECK_C(j_callable_function(s, bound).as.ptr == fn.as.ptr);
    size_t live = j_gc_object_count(s);
    /* cn, cf[0], cls, obj, child, fname, fn, cal, bound = 9 objects. */
    CHECK_C(live == 9);
    (void)live;

    /* Unroot everything: the whole family is reclaimed together. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-GC2: cycles (object->self, object<->object, callable.receiver ->
 * object, object -> class -> base chain) are reclaimed without roots;
 * repeated collect is idempotent. */
static void test_cycles(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cn = rnc_strz(s, "Node");
    JValue cf[2];
    j_root_push(s, &cn);                      /* root at creation */
    cf[0] = rnc_strz(s, "next");
    j_root_push(s, &cf[0]);
    cf[1] = rnc_strz(s, "peer");
    j_root_push(s, &cf[1]);
    JValue cls = j_class_new(s, cn, j_value_null(), cf, 2);
    j_root_push(s, &cls);

    /* Build: self-cycle object and a 2-object cycle. */
    JValue a = j_object_new(s, cls);
    j_root_push(s, &a);
    JValue b = j_object_new(s, cls);
    j_root_push(s, &b);
    j_object_set(s, a, 0, a);                 /* a.next -> a */
    j_object_set(s, b, 0, a);                 /* b.next -> a */
    j_object_set(s, a, 1, b);                 /* a.peer -> b (a<->b cycle) */

    size_t with_cycles = j_gc_object_count(s);
    CHECK_C(with_cycles == 6);                /* cn cf0 cf1 + cls + a + b */

    /* Unroot: the cycle must be fully reclaimed. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));       /* repeated collect idempotent */

    /* Second pass: callable.receiver -> object cycle plus class chain. */
    size_t mark2 = j_root_mark(s);
    JValue base_name = rnc_strz(s, "B0");
    j_root_push(s, &base_name);
    JValue base_cls = j_class_new(s, base_name, j_value_null(), NULL, 0);
    j_root_push(s, &base_cls);
    JValue child_name = rnc_strz(s, "C0");
    j_root_push(s, &child_name);
    JValue child_cls = j_class_new(s, child_name, base_cls, NULL, 0);
    j_root_push(s, &child_cls);
    JValue o = j_object_new(s, child_cls);
    j_root_push(s, &o);
    JValue fname = rnc_strz(s, "cb2");
    j_root_push(s, &fname);
    JValue fn = j_function_new(s, fname, 0, false, cb_noop);
    j_root_push(s, &fn);
    JValue cal = j_callable_from_function(s, fn);
    j_root_push(s, &cal);
    JValue bnd = j_callable_bind(s, fn, o);   /* bound receiver -> object */
    j_root_push(s, &bnd);
    /* Make a cycle through a field: o.field -> bound callable -> o. */
    JValue cn2 = rnc_strz(s, "Hold");
    JValue cf2[1];
    j_root_push(s, &cn2);                     /* root at creation */
    cf2[0] = rnc_strz(s, "fn");
    j_root_push(s, &cf2[0]);
    JValue hold_cls = j_class_new(s, cn2, j_value_null(), cf2, 1);
    j_root_push(s, &hold_cls);
    JValue hold = j_object_new(s, hold_cls);
    j_root_push(s, &hold);
    j_object_set(s, hold, 0, bnd);

    /* Drop all roots (restore to mark2 level, then to empty). */
    j_root_restore(s, mark2);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-GC3: 5000 churn rounds creating class/object/function/callable and
 * dropping roots, ending with j_rt_free carrying live rooted objects: no
 * leak, crash, or double-free. */
static void test_churn_and_rt_free(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    (void)mark;   /* roots intentionally stay live for j_rt_free below. */

    /* Keep live rooted objects across j_rt_free (contract: free destroys
     * everything on the list; buffers must free exactly once). */
    /* Root each handle right after creation (explicit discipline). */
    JValue keep_name = j_value_null();
    CHECK(j_string_new(s, "Keep", 4, &keep_name) == JR_OK);
    j_root_push(s, &keep_name);
    JValue keep_fields[2];
    CHECK(j_string_new(s, "k0", 2, &keep_fields[0]) == JR_OK);
    j_root_push(s, &keep_fields[0]);
    CHECK(j_string_new(s, "k1", 2, &keep_fields[1]) == JR_OK);
    j_root_push(s, &keep_fields[1]);
    JValue keep_cls = j_class_new(s, keep_name, j_value_null(),
                                  keep_fields, 2);
    j_root_push(s, &keep_cls);
    JValue keep_obj = j_object_new(s, keep_cls);
    j_root_push(s, &keep_obj);
    JValue payload = j_value_null();
    CHECK(j_string_new(s, "payload", 7, &payload) == JR_OK);
    j_object_set(s, keep_obj, 0, payload);
    JValue keep_fn_name = j_value_null();
    CHECK(j_string_new(s, "keep_fn", 7, &keep_fn_name) == JR_OK);
    j_root_push(s, &keep_fn_name);
    JValue keep_fn = j_function_new(s, keep_fn_name, 0, false, cb_noop);
    j_root_push(s, &keep_fn);
    JValue keep_cal = j_callable_from_function(s, keep_fn);
    j_root_push(s, &keep_cal);

    size_t peak = 0;
    for (int i = 0; i < 5000; i++) {
        size_t m = j_root_mark(s);
        JValue name = j_value_null();
        CHECK(j_string_new(s, "T", 1, &name) == JR_OK);
        j_root_push(s, &name);
        JValue fld = j_value_null();
        CHECK(j_string_new(s, "t", 1, &fld) == JR_OK);
        j_root_push(s, &fld);
        JValue cls = j_class_new(s, name, j_value_null(), &fld, 1);
        j_root_push(s, &cls);
        JValue obj = j_object_new(s, cls);
        j_root_push(s, &obj);
        j_object_set(s, obj, 0, j_value_float((double)i));
        JValue fn = j_function_new(s, name, 1, true, cb_noop);
        j_root_push(s, &fn);
        JValue cal = j_callable_from_function(s, fn);
        j_root_push(s, &cal);
        JValue bnd = j_callable_bind(s, fn, obj);
        j_root_push(s, &bnd);
        CHECK_C(j_callable_receiver(s, bnd).as.ptr == obj.as.ptr);
        CHECK_C(j_callable_function(s, cal).as.ptr == fn.as.ptr);
        /* Drop all of it (nothing rooted beyond the loop mark). */
        j_root_restore(s, m);
        if (i % 500 == 0) {
            j_gc_collect(s);
            size_t c = j_gc_object_count(s);
            if (c > peak) peak = c;
        }
    }
    j_gc_collect(s);
    /* Only the kept family remains: keep_name k0 k1 keep_cls keep_obj
     * payload keep_fn_name keep_fn keep_cal = 9 objects. */
    /* VM v3: interned names ("Keep", "k0", "k1", "T", "t") are extra GC
     * roots; 6 non-interned kept objects (+ 5 interned names) remain. */
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s) + 6);
    CHECK_C(j_object_get(s, keep_obj, 0).tag == JV_STRING);
    JValue out;
    CHECK_C(j_callable_call(s, keep_cal, NULL, 0, &out) == JR_OK);
    /* j_rt_free with live rooted objects: exercise full destruction. */
    j_rt_free(s);
}

/* RN-C-P-GC4: stress-enabled creation chain class -> object -> set field ->
 * bind callable; collections mid-chain never corrupt surviving objects. */
static void test_stress_chain(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    /* Stress is on: root every handle right after creation. */
    JValue base_name = j_value_null();
    CHECK(j_string_new(s, "SBase", 5, &base_name) == JR_OK);
    j_root_push(s, &base_name);
    JValue bf[1];
    CHECK(j_string_new(s, "sb", 2, &bf[0]) == JR_OK);
    j_root_push(s, &bf[0]);
    JValue base = j_class_new(s, base_name, j_value_null(), bf, 1);
    j_root_push(s, &base);

    JValue child_name = j_value_null();
    CHECK(j_string_new(s, "SChild", 6, &child_name) == JR_OK);
    j_root_push(s, &child_name);              /* root at creation */
    JValue cf[1];
    CHECK(j_string_new(s, "sc", 2, &cf[0]) == JR_OK);
    j_root_push(s, &cf[0]);
    JValue child = j_class_new(s, child_name, base, cf, 1);
    j_root_push(s, &child);

    JValue obj = j_object_new(s, child);
    j_root_push(s, &obj);
    JValue payload = j_value_null();
    CHECK(j_string_new(s, "survives stress", 14, &payload) == JR_OK);
    j_object_set(s, obj, 0, payload);                 /* inherited slot 0 */
    j_object_set(s, obj, 1, payload);                 /* own slot 1 */

    JValue fname = rnc_strz(s, "scb");
    j_root_push(s, &fname);
    JValue fn = j_function_new(s, fname, 1, false, cb_noop);
    j_root_push(s, &fn);
    JValue plain = j_callable_from_function(s, fn);
    j_root_push(s, &plain);
    JValue bound = j_callable_bind(s, plain, obj);
    j_root_push(s, &bound);

    /* Interleave garbage allocation; everything rooted above must survive
     * every stress-triggered collection. */
    for (int i = 0; i < 300; i++) {
        size_t jm = j_root_mark(s);
        JValue junk_cls_name = j_value_null();
        CHECK(j_string_new(s, "junk", 4, &junk_cls_name) == JR_OK);
        j_root_push(s, &junk_cls_name);
        JValue junk_cls = j_class_new(s, junk_cls_name, j_value_null(),
                                      NULL, 0);
        j_root_push(s, &junk_cls);
        JValue junk = j_object_new(s, child);
        j_root_push(s, &junk);
        CHECK_C(j_string_len(s, j_object_get(s, obj, 1)) == 14);
        CHECK_C(j_callable_receiver(s, bound).as.ptr == obj.as.ptr);
        CHECK_C(j_class_field_count(s, child) == 2);
        j_root_restore(s, jm);
    }
    j_gc_collect(s);
    CHECK_C(j_object_get(s, obj, 0).as.ptr == payload.as.ptr);
    CHECK_C(j_callable_function(s, bound).as.ptr == fn.as.ptr);
    JValue out;
    JValue arg = j_value_null();
    CHECK_C(j_callable_call(s, bound, &arg, 1, &out) == JR_OK);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_root_family();
    test_cycles();
    test_churn_and_rt_free();
    test_stress_chain();
    return rnc_report("test_rnc_gc");
}
