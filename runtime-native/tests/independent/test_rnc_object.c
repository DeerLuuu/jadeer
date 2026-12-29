/* Independent verification: JObject instances (RN-C contract section 8.2,
 * matrix RN-C-P-05..07). White-box assertions use the frozen JObject layout
 * (contract 2.1). RN-C-N-02 (out-of-range get/set abort) is a documented
 * programming error and is intentionally not triggered here. */
#include "rnc_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* RN-C-P-05: all field slots default JV_NULL; field_count matches the class;
 * white-box: header kind, class pointer, fields buffer size. */
static void test_default_fields(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = rnc_strz(s, "Rec");
    JValue fn[2];
    fn[0] = rnc_strz(s, "x");
    fn[1] = rnc_strz(s, "y");
    j_root_push(s, &name);
    j_root_push(s, &fn[0]); j_root_push(s, &fn[1]);
    JValue cls = j_class_new(s, name, j_value_null(), fn, 2);
    j_root_push(s, &cls);

    JValue obj = j_object_new(s, cls);
    j_root_push(s, &obj);

    CHECK_C(j_value_tag(obj) == JV_OBJECT);
    const JObject* raw = (const JObject*)obj.as.ptr;
    CHECK_C(raw->header.kind == OBJ_OBJECT);
    CHECK_C(raw->class == (const JClass*)cls.as.ptr);
    CHECK_C(j_object_field_count(s, obj) == 2);
    CHECK_C(j_object_class(s, obj).as.ptr == cls.as.ptr);
    for (size_t i = 0; i < 2; i++) {
        JValue d = j_object_get(s, obj, i);
        CHECK_C(d.tag == JV_NULL);
    }

    /* Zero-field class object: count 0. */
    JValue en = rnc_strz(s, "Zero");
    j_root_push(s, &en);
    JValue ecls = j_class_new(s, en, j_value_null(), NULL, 0);
    j_root_push(s, &ecls);
    JValue eobj = j_object_new(s, ecls);
    j_root_push(s, &eobj);
    CHECK_C(j_object_field_count(s, eobj) == 0);
    CHECK_C(((const JObject*)eobj.as.ptr)->class == ecls.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-06: set/get round-trip including inherited indices; field slots
 * hold string/array/object/function/callable values. */
static JResult test_cb_ok(JState* s, const JValue* args, size_t argc,
                          JValue* out) {
    (void)s; (void)args; (void)argc;
    *out = j_value_bool(true);
    return JR_OK;
}

static void test_set_get_roundtrip(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Base: [a], child: [a, b, c]. */
    JValue bn = rnc_strz(s, "Base");
    JValue bf[1];
    bf[0] = rnc_strz(s, "a");
    j_root_push(s, &bn); j_root_push(s, &bf[0]);
    JValue base = j_class_new(s, bn, j_value_null(), bf, 1);
    j_root_push(s, &base);

    JValue cn = rnc_strz(s, "Child");
    JValue cf[2];
    cf[0] = rnc_strz(s, "b");
    cf[1] = rnc_strz(s, "c");
    j_root_push(s, &cn); j_root_push(s, &cf[0]); j_root_push(s, &cf[1]);
    JValue child = j_class_new(s, cn, base, cf, 2);
    j_root_push(s, &child);

    JValue obj = j_object_new(s, child);
    j_root_push(s, &obj);
    CHECK_C(j_object_field_count(s, obj) == 3);

    /* Values of every storable tag. */
    JValue strv = rnc_strz(s, "hello");
    JValue arrv = j_array_new(s);
    j_root_push(s, &strv); j_root_push(s, &arrv);
    JValue inner = j_object_new(s, base);
    JValue fnc = j_function_new(s, rnc_strz(s, "cb"), 0, false, test_cb_ok);
    j_root_push(s, &fnc);
    JValue cal = j_callable_from_function(s, fnc);
    j_root_push(s, &cal);

    j_object_set(s, obj, 0, strv);         /* inherited slot */
    j_object_set(s, obj, 1, arrv);         /* own slot 1 */
    j_object_set(s, obj, 2, inner);        /* own slot 2 */
    /* Overwrite inherited slot with a function, then with the callable. */
    j_object_set(s, obj, 0, fnc);
    CHECK_C(j_object_get(s, obj, 0).as.ptr == fnc.as.ptr);
    j_object_set(s, obj, 0, cal);
    CHECK_C(j_object_get(s, obj, 0).as.ptr == cal.as.ptr);

    CHECK_C(j_object_get(s, obj, 1).as.ptr == arrv.as.ptr);
    CHECK_C(j_object_get(s, obj, 2).as.ptr == inner.as.ptr);
    CHECK_C(j_value_tag(j_object_get(s, obj, 0)) == JV_CALLABLE);

    /* The referenced array is reachable through the field: push survives
     * an explicit collection because the rooted object marks it. */
    j_array_push(s, arrv, strv);
    j_gc_collect(s);
    JValue back = j_object_get(s, obj, 1);
    CHECK_C(j_array_len(s, back) == 1);
    CHECK_C(j_array_get(s, back, 0).as.ptr == strv.as.ptr);
    /* Callable call through the stored slot still works. */
    JValue out; JValue dummy = j_value_null();
    CHECK_C(j_callable_call(s, j_object_get(s, obj, 0), &dummy, 0, &out)
            == JR_OK);
    CHECK_C(out.tag == JV_BOOL && out.as.b);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-07: reference semantics: two handles observe the same storage;
 * j_object_class returns the same class handle. */
static void test_reference_semantics(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = rnc_strz(s, "Box");
    JValue fn[1];
    fn[0] = rnc_strz(s, "v");
    j_root_push(s, &name); j_root_push(s, &fn[0]);
    JValue cls = j_class_new(s, name, j_value_null(), fn, 1);
    j_root_push(s, &cls);

    JValue h1 = j_object_new(s, cls);
    j_root_push(s, &h1);
    /* Reference semantics: copying the handle still names one object. */
    JValue h2 = h1;
    JValue other_obj = j_object_new(s, cls);
    j_root_push(s, &other_obj);

    /* Identity: same pointer, equal, distinct from a second instance. */
    CHECK_C(h1.as.ptr == h2.as.ptr);
    CHECK_C(j_value_equal(s, h1, h2));
    JValue h3 = other_obj;
    CHECK_C(h1.as.ptr != h3.as.ptr);
    CHECK_C(!j_value_equal(s, h1, h3));

    /* Writes through h2 are visible via h1. */
    JValue sv = rnc_strz(s, "payload");
    j_object_set(s, h2, 0, sv);
    CHECK_C(j_object_get(s, h1, 0).as.ptr == sv.as.ptr);
    CHECK_C(j_object_class(s, h2).as.ptr == cls.as.ptr);

    /* Class handle vs instance handle: same JV_OBJECT tag, equal false
     * (pointer-identity equality, contract section 7). */
    CHECK_C(!j_value_equal(s, h1, cls));
    CHECK_C(!j_value_equal(s, cls, j_value_null()));
    CHECK_C(j_value_equal(s, cls, cls));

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
    test_default_fields();
    test_set_get_roundtrip();
    test_reference_semantics();
    return rnc_report("test_rnc_object");
}
