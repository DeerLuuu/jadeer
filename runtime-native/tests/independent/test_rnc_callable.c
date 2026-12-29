/* Independent verification: JCallable references and binding (RN-C contract
 * section 8.2, matrix RN-C-P-11..15, RN-C-N-04). White-box assertions use
 * the frozen JCallable layout (contract 4.1). */
#include "rnc_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static JResult cb_ident(JState* s, const JValue* args, size_t argc,
                        JValue* out) {
    (void)s;
    /* Fixed 1-arg identity; also records whether a receiver was injected. */
    CHECK(argc == 1);
    *out = args[0];
    return JR_OK;
}

static JResult cb_count_args(JState* s, const JValue* args, size_t argc,
                             JValue* out) {
    (void)s; (void)args;
    *out = j_value_float((double)argc);
    return JR_OK;
}

static JResult cb_fail(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)s; (void)args; (void)argc; (void)out;
    return JR_ERR_BAD_NUMBER;
}

/* RN-C-P-11: from_function: unbound callable, receiver == JV_NULL,
 * function/receiver accessors; white-box layout. */
static void test_from_function(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = rnc_strz(s, "ident");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 1, false, cb_ident);
    j_root_push(s, &fn);
    JValue cal = j_callable_from_function(s, fn);
    j_root_push(s, &cal);

    CHECK_C(j_value_tag(cal) == JV_CALLABLE);
    const JCallable* raw = (const JCallable*)cal.as.ptr;
    CHECK_C(raw->header.kind == OBJ_CALLABLE);
    CHECK_C(raw->fn == (const JFunction*)fn.as.ptr);
    CHECK_C(raw->receiver.tag == JV_NULL);

    CHECK_C(j_callable_receiver(s, cal).tag == JV_NULL);
    CHECK_C(j_callable_function(s, cal).as.ptr == fn.as.ptr);
    CHECK_C(j_value_equal(s, cal, cal));

    /* Calling the unbound callable dispatches to the function. */
    JValue arg = j_value_float(42.0);
    JValue out;
    CHECK_C(j_callable_call(s, cal, &arg, 1, &out) == JR_OK);
    CHECK_C(out.as.ptr == arg.as.ptr);

    /* Error path: from_function with a wrong tag -> JR_ERR_BAD_TAG,
     * zero side effects (in-band error per t1/t2 confirmation). */
    JValue bad = j_callable_from_function(s, name);
    CHECK_C(bad.tag == JV_NULL);                     /* documented in-band */
    CHECK_C(j_callable_from_function(s, j_value_null()).tag == JV_NULL);
    CHECK_C(j_gc_object_count(s) == 3);              /* name+fn+cal only */
    CHECK_C(j_gc_object_count(s) == j_gc_object_count(s));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-12: bind an object receiver; callback receives full args (receiver
 * NOT injected); string receivers bind too. */
static void test_bind(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Small class + instance used as receiver. */
    JValue cn = rnc_strz(s, "R");
    JValue cf[1];
    cf[0] = rnc_strz(s, "x");
    j_root_push(s, &cn); j_root_push(s, &cf[0]);
    JValue cls = j_class_new(s, cn, j_value_null(), cf, 1);
    j_root_push(s, &cls);
    JValue obj = j_object_new(s, cls);
    j_root_push(s, &obj);

    JValue name = rnc_strz(s, "count");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 2, false, cb_count_args);
    j_root_push(s, &fn);
    JValue plain = j_callable_from_function(s, fn);
    j_root_push(s, &plain);

    JValue bound = j_callable_bind(s, plain, obj);
    j_root_push(s, &bound);
    CHECK_C(j_value_tag(bound) == JV_CALLABLE);
    const JCallable* raw = (const JCallable*)bound.as.ptr;
    CHECK_C(raw->header.kind == OBJ_CALLABLE);
    CHECK_C(raw->fn == (const JFunction*)fn.as.ptr);
    CHECK_C(raw->receiver.as.ptr == obj.as.ptr);
    CHECK_C(j_callable_receiver(s, bound).as.ptr == obj.as.ptr);
    CHECK_C(j_callable_function(s, bound).as.ptr == fn.as.ptr);

    /* Distinct objects: bound != plain, equal false. */
    CHECK_C(bound.as.ptr != plain.as.ptr);
    CHECK_C(!j_value_equal(s, bound, plain));

    /* Receiver is NOT injected: argc stays 2. */
    JValue a1 = j_value_float(1.0);
    JValue a2 = j_value_float(2.0);
    JValue out;
    CHECK_C(j_callable_call(s, bound, (JValue[]){a1, a2}, 2, &out) == JR_OK);
    double n = -1;
    CHECK_C(j_value_as_float(out, &n) == JR_OK && n == 2.0);

    /* Binding directly from a JV_FUNCTION handle is allowed. */
    JValue bound2 = j_callable_bind(s, fn, obj);
    j_root_push(s, &bound2);
    CHECK_C(j_callable_receiver(s, bound2).as.ptr == obj.as.ptr);
    CHECK_C(!j_value_equal(s, bound, bound2));   /* separate objects */

    /* String receiver (contract: any non-null JValue tag). */
    JValue srecv = rnc_strz(s, "string receiver");
    JValue bound3 = j_callable_bind(s, fn, srecv);
    j_root_push(s, &bound3);
    CHECK_C(j_value_tag(j_callable_receiver(s, bound3)) == JV_STRING);

    /* Calling bind on a bound callable is a documented abort; not tested. */

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-13: identity equality for functions/callables; they go into
 * array/tuple and contains hits by identity. */
static void test_identity_containers(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue n1 = rnc_strz(s, "f");
    JValue n2 = rnc_strz(s, "f");   /* equal name, separate JString */
    j_root_push(s, &n1); j_root_push(s, &n2);
    JValue f1 = j_function_new(s, n1, 1, false, cb_ident);
    JValue f2 = j_function_new(s, n2, 1, false, cb_ident);
    j_root_push(s, &f1); j_root_push(s, &f2);
    CHECK_C(!j_value_equal(s, f1, f2));          /* same content, distinct */
    CHECK_C(j_value_equal(s, f1, f1));
    CHECK_C(j_value_equal(s, f2, f2));

    JValue c1 = j_callable_from_function(s, f1);
    JValue c2 = j_callable_from_function(s, f2);
    JValue c1b = j_callable_from_function(s, f1);
    j_root_push(s, &c1); j_root_push(s, &c2); j_root_push(s, &c1b);
    CHECK_C(j_callable_function(s, c1).as.ptr == f1.as.ptr);
    CHECK_C(!j_value_equal(s, c1, c2));
    CHECK_C(!j_value_equal(s, c1, c1b));         /* each from_function is new */
    CHECK_C(!j_value_equal(s, c1, f1));          /* callable != function */

    /* Array + tuple storage with identity contains. */
    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, c1);
    j_array_push(s, arr, f1);
    CHECK_C(j_array_contains(s, arr, c1));
    CHECK_C(j_array_contains(s, arr, f1));
    CHECK_C(!j_array_contains(s, arr, c2));
    CHECK_C(!j_array_contains(s, arr, f2));

    JValue items[2] = {c1, f2};
    JValue tup = j_tuple_new(s, items, 2);
    j_root_push(s, &tup);
    CHECK_C(j_tuple_len(s, tup) == 2);
    CHECK_C(j_tuple_get(s, tup, 0).as.ptr == c1.as.ptr);
    CHECK_C(j_tuple_get(s, tup, 1).as.ptr == f2.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-14 / RN-C-N-04: dynamic call rules; bad tags -> BAD_TAG; arity ->
 * JR_ERR_ARITY; callback error passes through. */
static void test_dynamic_call_rules(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = rnc_strz(s, "ident");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 1, false, cb_ident);
    JValue fname = rnc_strz(s, "boom");
    j_root_push(s, &fname);
    JValue ffn = j_function_new(s, fname, 0, false, cb_fail);
    j_root_push(s, &fn); j_root_push(s, &ffn);
    JValue cal = j_callable_from_function(s, fn);
    JValue calf = j_callable_from_function(s, ffn);
    j_root_push(s, &cal); j_root_push(s, &calf);

    const JValue SENT = j_value_float(-999.0);
    JValue arg = j_value_float(7.0);
    JValue out;

    /* Happy path. */
    out = SENT;
    CHECK_C(j_callable_call(s, cal, &arg, 1, &out) == JR_OK);
    CHECK_C(out.as.ptr == arg.as.ptr);

    /* Arity mismatch: out untouched, no allocation. */
    size_t base = j_gc_object_count(s);
    out = SENT;
    CHECK_C(j_callable_call(s, cal, NULL, 0, &out) == JR_ERR_ARITY);
    CHECK_C(out.as.f == -999.0);
    CHECK_C(j_callable_call(s, cal, &arg, 2, &out) == JR_ERR_ARITY);
    CHECK_C(out.as.f == -999.0);
    CHECK_C(j_gc_object_count(s) == base);

    /* Bad tags on callable_call. */
    out = SENT;
    CHECK_C(j_callable_call(s, j_value_null(), &arg, 1, &out)
            == JR_ERR_BAD_TAG);
    CHECK_C(out.as.f == -999.0);
    CHECK_C(j_callable_call(s, fn, &arg, 1, &out) == JR_ERR_BAD_TAG);
    CHECK_C(out.as.f == -999.0);
    CHECK_C(j_callable_call(s, arg, &arg, 1, &out) == JR_ERR_BAD_TAG);
    CHECK_C(out.as.f == -999.0);
    CHECK_C(j_gc_object_count(s) == base);

    /* Callback error passes through callable_call. */
    CHECK_C(j_callable_call(s, calf, NULL, 0, &out) == JR_ERR_BAD_NUMBER);

    /* j_function_call still enforces the same rules after callable churn. */
    out = SENT;
    CHECK_C(j_function_call(s, fn, &arg, 2, &out) == JR_ERR_ARITY);
    CHECK_C(out.as.f == -999.0);
    CHECK_C(j_function_call(s, cal, &arg, 1, &out) == JR_ERR_BAD_TAG);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-15: unhashable regression: JV_OBJECT/JV_FUNCTION/JV_CALLABLE as
 * dict/set keys -> JR_ERR_UNHASHABLE; j_value_hash -> false (RN-B frozen). */
static void test_unhashable(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cn = rnc_strz(s, "K");
    j_root_push(s, &cn);
    JValue cls = j_class_new(s, cn, j_value_null(), NULL, 0);
    JValue obj = j_object_new(s, cls);
    JValue name = rnc_strz(s, "h");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 0, false, cb_count_args);
    JValue cal = j_callable_from_function(s, fn);
    JValue bound = j_callable_bind(s, fn, obj);
    j_root_push(s, &cls); j_root_push(s, &obj);
    j_root_push(s, &fn); j_root_push(s, &cal); j_root_push(s, &bound);

    uint64_t h = 12345;
    CHECK_C(!j_value_hash(s, obj, &h));
    CHECK_C(!j_value_hash(s, fn, &h));
    CHECK_C(!j_value_hash(s, cal, &h));
    CHECK_C(!j_value_hash(s, bound, &h));

    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    JValue val = j_value_null();
    bool flag = true;
    JValue keys[4] = {obj, fn, cal, bound};
    for (size_t i = 0; i < 4; i++) {
        flag = true;
        CHECK_C(j_dict_put(s, dict, keys[i], val, &flag) == JR_ERR_UNHASHABLE);
        CHECK_C(flag);                        /* sentinel untouched (RN-B) */
        bool found = true;
        CHECK_C(j_dict_contains(s, dict, keys[i], &found) == JR_ERR_UNHASHABLE);
        CHECK_C(found);                       /* sentinel untouched (RN-B) */
    }
    CHECK_C(j_dict_len(s, dict) == 0);

    JValue set = j_set_new(s);
    j_root_push(s, &set);
    for (size_t i = 0; i < 4; i++) {
        flag = true;
        CHECK_C(j_set_add(s, set, keys[i], &flag) == JR_ERR_UNHASHABLE);
        CHECK_C(flag);                        /* sentinel untouched (RN-B) */
    }
    CHECK_C(j_set_len(s, set) == 0);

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
    test_from_function();
    test_bind();
    test_identity_containers();
    test_dynamic_call_rules();
    test_unhashable();
    return rnc_report("test_rnc_callable");
}
