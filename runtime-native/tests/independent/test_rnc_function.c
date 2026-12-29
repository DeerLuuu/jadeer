/* Independent verification: JFunction native callbacks (RN-C contract
 * section 8.2, matrix RN-C-P-08..10, RN-C-N-03). White-box assertions use
 * the frozen JFunction layout (contract 3.1). */
#include "rnc_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* Callbacks used across the suite. */

static size_t g_last_argc = 999;
static JValue g_last_sum;   /* set for float adds; reset before use */

static JResult cb_add(JState* s, const JValue* args, size_t argc,
                      JValue* out) {
    (void)s;
    g_last_argc = argc;
    double sum = 0.0;
    for (size_t i = 0; i < argc; i++) {
        double d = 0.0;
        CHECK(j_value_as_float(args[i], &d) == JR_OK);
        sum += d;
    }
    g_last_sum = j_value_float(sum);
    *out = g_last_sum;
    return JR_OK;
}

static JResult cb_fail(JState* s, const JValue* args, size_t argc,
                       JValue* out) {
    (void)s; (void)args; (void)out;
    g_last_argc = argc;
    return JR_ERR_RANGE;   /* arbitrary non-OK error code, passed through */
}

static JResult cb_sum_varargs(JState* s, const JValue* args, size_t argc,
                              JValue* out) {
    (void)args;
    /* Allocates a GC string to prove allocation inside the callback works. */
    JValue marker;
    CHECK(j_string_new(s, "cb", 2, &marker) == JR_OK);
    (void)marker;
    *out = j_value_float((double)argc);
    return JR_OK;
}

/* RN-C-P-08: new/name/arity/is_variadic accessors; tag == JV_FUNCTION;
 * white-box frozen layout. */
static void test_accessors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue n1 = rnc_strz(s, "fixed2");
    j_root_push(s, &n1);
    JValue f1 = j_function_new(s, n1, 2, false, cb_add);
    j_root_push(s, &f1);
    CHECK_C(j_value_tag(f1) == JV_FUNCTION);
    const JFunction* raw = (const JFunction*)f1.as.ptr;
    CHECK_C(raw->header.kind == OBJ_FUNCTION);
    CHECK_C(raw->arity == 2 && raw->variadic == false);
    CHECK_C(raw->fn == cb_add);
    CHECK_C(j_function_name(s, f1).as.ptr == n1.as.ptr);
    CHECK_C(j_function_arity(s, f1) == 2);
    CHECK_C(!j_function_is_variadic(s, f1));

    JValue n2 = rnc_strz(s, "var1");
    j_root_push(s, &n2);
    JValue f2 = j_function_new(s, n2, 1, true, cb_sum_varargs);
    j_root_push(s, &f2);
    CHECK_C(j_value_tag(f2) == JV_FUNCTION);
    CHECK_C(j_function_arity(s, f2) == 1);
    CHECK_C(j_function_is_variadic(s, f2));

    /* Identity: same name/arity but separate objects are not equal. */
    CHECK_C(!j_value_equal(s, f1, f2));
    CHECK_C(j_value_equal(s, f1, f1));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-09: successful callback: args/argc pass-through, *out result,
 * JR_OK. */
static void test_call_success(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = rnc_strz(s, "add");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 2, false, cb_add);
    j_root_push(s, &fn);

    JValue a1 = j_value_float(1.5);
    JValue a2 = j_value_float(2.25);
    JValue out;
    JResult r = j_function_call(s, fn, (JValue[]){a1, a2}, 2, &out);
    CHECK_C(r == JR_OK);
    CHECK_C(out.tag == JV_FLOAT);
    double got = 0.0;
    CHECK_C(j_value_as_float(out, &got) == JR_OK);
    bool near = (got > 3.749999 && got < 3.750001);
    CHECK_C(near);
    CHECK_C(g_last_argc == 2);

    /* Zero-arity fixed function. */
    JValue zname = rnc_strz(s, "zero");
    j_root_push(s, &zname);
    JValue zf = j_function_new(s, zname, 0, false, cb_fail);
    j_root_push(s, &zf);
    g_last_argc = 999;
    JValue out2;
    r = j_function_call(s, zf, NULL, 0, &out2);
    CHECK_C(r == JR_ERR_RANGE);      /* error code passes through */
    CHECK_C(g_last_argc == 0);       /* callback was entered with argc 0 */

    /* Callback that allocates GC objects while running. */
    JValue vname = rnc_strz(s, "vsum");
    j_root_push(s, &vname);
    JValue vf = j_function_new(s, vname, 1, true, cb_sum_varargs);
    j_root_push(s, &vf);
    JValue arg = j_value_float(9.0);
    JValue out3;
    r = j_function_call(s, vf, &arg, 1, &out3);
    CHECK_C(r == JR_OK);
    double n = -1.0;
    CHECK_C(j_value_as_float(out3, &n) == JR_OK);
    CHECK_C(n == 1.0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-10 / RN-C-N-03: arity mismatch -> JR_ERR_ARITY with out sentinel
 * unwritten and no new GC objects; bad tag -> JR_ERR_BAD_TAG. */
static void test_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = rnc_strz(s, "fixed2");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 2, false, cb_add);
    j_root_push(s, &fn);
    size_t base_count = j_gc_object_count(s);

    /* Fixed arity: too few and too many. */
    JValue out; const JValue SENT = j_value_float(-12345.0);
    out = SENT;
    JValue one = j_value_float(1.0);
    g_last_argc = 999;
    CHECK_C(j_function_call(s, fn, &one, 1, &out) == JR_ERR_ARITY);
    CHECK_C(out.tag == JV_FLOAT && out.as.f == -12345.0);  /* out untouched */
    CHECK_C(g_last_argc == 999);                            /* not entered */
    CHECK_C(j_gc_object_count(s) == base_count);            /* no allocation */

    JValue three[3] = {one, one, one};
    out = SENT;
    CHECK_C(j_function_call(s, fn, three, 3, &out) == JR_ERR_ARITY);
    CHECK_C(out.as.f == -12345.0);
    CHECK_C(g_last_argc == 999);
    CHECK_C(j_gc_object_count(s) == base_count);

    /* Variadic boundary: argc == arity OK, argc < arity -> ARITY. */
    JValue vname = rnc_strz(s, "var1");
    j_root_push(s, &vname);
    JValue vf = j_function_new(s, vname, 1, true, cb_sum_varargs);
    j_root_push(s, &vf);
    out = SENT;
    CHECK_C(j_function_call(s, vf, NULL, 0, &out) == JR_ERR_ARITY);
    CHECK_C(out.as.f == -12345.0);
    out = j_value_null();
    CHECK_C(j_function_call(s, vf, &one, 1, &out) == JR_OK);
    CHECK_C(out.tag == JV_FLOAT);

    /* Bad tag: JV_NULL and a wrong-tag value -> BAD_TAG, out unwritten. */
    out = SENT;
    CHECK_C(j_function_call(s, j_value_null(), &one, 1, &out)
            == JR_ERR_BAD_TAG);
    CHECK_C(out.as.f == -12345.0);
    out = SENT;
    JValue strv = rnc_strz(s, "not a function");
    CHECK_C(j_function_call(s, strv, &one, 1, &out) == JR_ERR_BAD_TAG);
    CHECK_C(out.as.f == -12345.0);
    /* + vname and vf, + the "cb" marker allocated inside the variadic
     * callback, + strv above. */
    CHECK_C(j_gc_object_count(s) == base_count + 4);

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
    test_accessors();
    test_call_success();
    test_errors();
    return rnc_report("test_rnc_function");
}
