/* Independent verification: complete JArray (RN-B matrix P-04..P-07). */
#include <math.h>
#include "rnb_check.h"
#include "runtime_internal.h"

static JValue make_ints_array(JState* s, size_t n) {
    JValue a = j_array_new(s);
    for (size_t i = 0; i < n; i++) {
        j_array_push(s, a, j_value_float((double)i));
    }
    return a;
}

/* RN-B-P-04: growth across 4/8/16, pop LIFO, set. */
static void test_push_pop_set(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue a = j_array_new(s);
    j_root_push(s, &a);
    CHECK_C(j_array_len(s, a) == 0);
    CHECK_C(j_value_tag(a) == JV_ARRAY);

    for (size_t i = 0; i < 20; i++) {                /* crosses cap 4/8/16 */
        j_array_push(s, a, j_value_float((double)i));
        CHECK_C(j_array_len(s, a) == i + 1);
    }
    for (size_t i = 0; i < 20; i++) {
        double d = 0.0;
        CHECK_C(j_value_as_float(j_array_get(s, a, i), &d) == JR_OK);
        CHECK_C(d == (double)i);
    }

    /* set overwrite and read back. */
    j_array_set(s, a, 0, j_value_float(99.0));
    j_array_set(s, a, 19, j_value_float(-99.0));
    double d = 0.0;
    CHECK_C(j_value_as_float(j_array_get(s, a, 0), &d) == JR_OK && d == 99.0);
    CHECK_C(j_value_as_float(j_array_get(s, a, 19), &d) == JR_OK && d == -99.0);
    CHECK_C(j_array_len(s, a) == 20);

    /* pop LIFO order. */
    for (int i = 19; i >= 0; i--) {
        JValue p = j_array_pop(s, a);
        CHECK_C(j_value_as_float(p, &d) == JR_OK);
        /* account for the two set overwrites */
        double expected = (i == 19) ? -99.0 : (i == 0 ? 99.0 : (double)i);
        CHECK_C(d == expected);
        CHECK_C(j_array_len(s, a) == (size_t)i);
    }
    CHECK_C(j_array_len(s, a) == 0);

    /* Repopulate works after full pop-down. */
    j_array_push(s, a, j_value_float(7.0));
    CHECK_C(j_value_as_float(j_array_get(s, a, 0), &d) == JR_OK && d == 7.0);

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-P-05: clear semantics, contains. */
static void test_clear_contains(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue a = make_ints_array(s, 10);
    j_root_push(s, &a);
    const JArray* ia = (const JArray*)a.as.ptr;
    size_t cap_before = ia->cap;

    j_array_clear(s, a);
    CHECK_C(j_array_len(s, a) == 0);
    CHECK_C(ia->cap == cap_before);                  /* buffer retained */
    CHECK_C(j_array_contains(s, a, j_value_float(3.0)) == false); /* empty */

    /* Push after clear reuses the buffer and behaves normally. */
    j_array_push(s, a, j_value_float(11.0));
    j_array_push(s, a, j_value_float(22.0));
    double d = 0.0;
    CHECK_C(j_array_len(s, a) == 2);
    CHECK_C(j_value_as_float(j_array_get(s, a, 1), &d) == JR_OK && d == 22.0);
    CHECK_C(ia->cap == cap_before);                  /* no realloc */

    /* Contains hit/miss by value equality. */
    JValue key = rnb_str(s, "key", 3);
    j_root_push(s, &key);
    JValue dup = rnb_str(s, "key", 3);               /* different object, equal */
    j_root_push(s, &dup);
    j_array_set(s, a, 0, key);
    CHECK_C(j_array_contains(s, a, dup));            /* equal => hit */
    CHECK_C(j_array_contains(s, a, j_value_float(11.0)) == false);

    /* NaN as element: contains never matches (NaN != anything). */
    j_array_push(s, a, j_value_float(NAN));
    CHECK_C(j_array_contains(s, a, j_value_float(NAN)) == false);
    CHECK_C(j_array_contains(s, a, j_value_float(22.0)));

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-P-06: clone semantics; RN-B-P-07: reference semantics. */
static void test_clone_and_reference(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue elem = rnb_str(s, "e", 1);
    j_root_push(s, &elem);
    JValue a = j_array_new(s);
    j_root_push(s, &a);
    j_array_push(s, a, elem);

    JValue b = j_array_clone(s, a);                  /* shallow copy */
    j_root_push(s, &b);
    CHECK_C(b.as.ptr != a.as.ptr);
    CHECK_C(j_value_equal(s, a, b) == false);        /* identity, not content */
    CHECK_C(j_array_len(s, b) == 1);
    CHECK_C(j_array_get(s, b, 0).as.ptr == elem.as.ptr); /* same element handle */

    /* Modifying the clone does not affect the original. */
    j_array_pop(s, b);
    CHECK_C(j_array_len(s, b) == 0);
    CHECK_C(j_array_len(s, a) == 1);

    /* Reference semantics: two handles, one object. */
    JValue a2 = a;
    j_array_push(s, a2, elem);
    CHECK_C(j_array_len(s, a) == 2);                 /* visible via other handle */
    j_array_set(s, a, 0, j_value_null());
    CHECK_C(j_value_is_null(j_array_get(s, a2, 0)));

    j_root_restore(s, mark);
    j_rt_free(s);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_push_pop_set();
    test_clear_contains();
    test_clone_and_reference();
    printf("test_rnb_array: %d checks passed\n", g_checks);
    return 0;
}
