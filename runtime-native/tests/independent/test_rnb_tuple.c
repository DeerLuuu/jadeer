/* Independent verification: JTuple (RN-B matrix P-08/P-09, N-01 documented). */
#include "rnb_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* RN-B-P-08: construction with n=0, n=1, n>1, container/BigInt/String items. */
static void test_tuple_basic(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* n = 0: empty tuple is a real GC object. */
    JValue e = j_tuple_new(s, NULL, 0);
    j_root_push(s, &e);
    CHECK_C(j_value_tag(e) == JV_TUPLE);
    CHECK_C(j_tuple_len(s, e) == 0);
    CHECK_C(j_gc_object_count(s) == 1);

    /* n = 1. */
    JValue one[1] = {j_value_bool(true)};
    JValue t1 = j_tuple_new(s, one, 1);
    j_root_push(s, &t1);
    CHECK_C(j_tuple_len(s, t1) == 1);
    bool b = false;
    CHECK_C(j_value_as_bool(j_tuple_get(s, t1, 0), &b) == JR_OK && b == true);

    /* n > 1 with heterogeneous items, including containers. */
    JValue bi = rnb_bigint(s, "123456789012345678901234567890");
    j_root_push(s, &bi);
    static const char nb[] = "a\x00" "b";            /* embedded NUL, 3 bytes */
    JValue st = rnb_str(s, nb, 3);
    j_root_push(s, &st);
    JValue inner = j_array_new(s);
    j_root_push(s, &inner);
    JValue tp = j_tuple_new(s, NULL, 0);
    j_root_push(s, &tp);
    JValue items[5] = {j_value_null(), bi, st, inner, tp};
    JValue t5 = j_tuple_new(s, items, 5);
    j_root_push(s, &t5);
    CHECK_C(j_tuple_len(s, t5) == 5);
    CHECK_C(j_value_is_null(j_tuple_get(s, t5, 0)));
    CHECK_C(j_tuple_get(s, t5, 1).as.ptr == bi.as.ptr);
    CHECK_C(j_tuple_get(s, t5, 2).as.ptr == st.as.ptr);
    CHECK_C(j_tuple_get(s, t5, 3).as.ptr == inner.as.ptr);
    CHECK_C(j_tuple_get(s, t5, 4).as.ptr == tp.as.ptr);
    CHECK_C(j_string_len(s, j_tuple_get(s, t5, 2)) == 3); /* embedded NUL kept */

    /* Frozen layout: kind OBJ_TUPLE, len, items follow header (FAM, one alloc). */
    const JTuple* tj = (const JTuple*)t5.as.ptr;
    CHECK_C(tj->header.kind == (uint32_t)OBJ_TUPLE);
    CHECK_C(tj->len == 5);

    /* Immutability by API surface: only new/len/get exist; contents unchanged. */
    CHECK_C(j_tuple_get(s, t5, 1).as.ptr == bi.as.ptr);
    (void)0;

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-P-09: copy semantics (stack buffer out of scope) and empty tuple collect. */
static void test_tuple_copy_and_collect(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue big = rnb_bigint(s, "999999999999999999999999999999");
    JValue str;
    {
        char stack_bytes[8];
        memcpy(stack_bytes, "\xE6\xB5\x8B\xE8\xAF\x95", 6);
        CHECK_C(j_string_new(s, stack_bytes, 6, &str) == JR_OK);
    }                                                /* buffer out of scope */
    JValue arr = j_array_new(s);
    JValue items[3] = {big, str, arr};
    JValue t = j_tuple_new(s, items, 3);
    j_root_push(s, &t);
    j_gc_collect(s);                                 /* inputs were stack temporaries */
    CHECK_C(j_tuple_len(s, t) == 3);
    CHECK_C(j_tuple_get(s, t, 0).as.ptr == big.as.ptr);
    CHECK_C(j_string_len(s, j_tuple_get(s, t, 1)) == 6);
    CHECK_C(j_tuple_get(s, t, 2).as.ptr == arr.as.ptr);

    /* n=0 tuple survives rooted collection, is swept after unroot. */
    JValue e = j_tuple_new(s, NULL, 0);
    j_root_push(s, &e);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == 5);              /* big,str,arr,t,e */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-B-N-01 (documentation, not executed): j_tuple_new(items==NULL, n>0) and
 * j_tuple_get out of range are frozen programming errors and must abort() per
 * contract 3.2/6.2. This test intentionally stays on the normal path. */

/* Tuples under stress GC: creation of many tuples with rooted seeds. */
static void test_tuple_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    JValue seed = rnb_str(s, "s", 1);
    j_root_push(s, &seed);
    JValue bi = rnb_bigint(s, "7");
    j_root_push(s, &bi);
    size_t mark_seeds = j_root_mark(s);

    for (int i = 0; i < 3000; i++) {
        JValue items[2] = {seed, bi};
        JValue t = j_tuple_new(s, items, 2);
        j_root_push(s, &t);
        CHECK_C(j_tuple_len(s, t) == 2);
        /* The int child is the JV_INT immediate: equal by value. */
        CHECK_C(j_tuple_get(s, t, 1).as.i == bi.as.i);
        j_root_restore(s, mark_seeds);
        j_root_push(s, &seed);
        j_root_push(s, &bi);
    }
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == 1);              /* only the string seed */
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
    test_tuple_basic();
    test_tuple_copy_and_collect();
    test_tuple_churn();
    printf("test_rnb_tuple: %d checks passed\n", g_checks);
    return 0;
}
