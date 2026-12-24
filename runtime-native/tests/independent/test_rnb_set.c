/* Independent verification: JSet (RN-B matrix P-16/P-17; shares Dict rules).
 * White-box assertions use the frozen JSet layout (contract 5.1). */
#include <math.h>
#include "rnb_check.h"
#include "runtime_internal.h"

static void add_ok(JState* s, JValue set, JValue k, bool expect_inserted) {
    bool inserted = !expect_inserted;
    CHECK(j_set_add(s, set, k, &inserted) == JR_OK);
    CHECK(inserted == expect_inserted);
    g_checks++;
}

/* RN-B-P-16: add/duplicate/remove/contains/len/clear/items snapshot order. */
static void test_set_basic(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue set = j_set_new(s);
    CHECK(j_value_tag(set) == JV_SET);
    CHECK(j_set_len(s, set) == 0);
    j_root_push(s, &set);
    g_checks++;

    JValue k1 = rnb_str(s, "alpha", 5);
    JValue k2 = rnb_str(s, "beta", 4);
    JValue k3 = rnb_str(s, "gamma", 5);
    j_root_push(s, &k1);
    j_root_push(s, &k2);
    j_root_push(s, &k3);

    add_ok(s, set, k1, true);
    add_ok(s, set, k2, true);
    add_ok(s, set, k3, true);
    CHECK_C(j_set_len(s, set) == 3);

    /* Duplicate add: inserted=false, set unchanged (no overwrite, no move). */
    JValue k1dup = rnb_str(s, "alpha", 5);           /* new object, equal bytes */
    j_root_push(s, &k1dup);
    add_ok(s, set, k1dup, false);
    CHECK_C(j_set_len(s, set) == 3);

    bool found = false;
    CHECK_C(j_set_contains(s, set, k1, &found) == JR_OK && found);
    CHECK_C(j_set_contains(s, set, k1dup, &found) == JR_OK && found);
    JValue miss = rnb_str(s, "delta", 5);
    j_root_push(s, &miss);
    CHECK_C(j_set_contains(s, set, miss, &found) == JR_OK && found == false);
    CHECK_C(j_set_remove(s, set, miss, &found) == JR_OK && found == false);

    /* items snapshot in insertion order; isolated from later mutation. */
    JValue items = j_set_items(s, set);
    j_root_push(s, &items);
    CHECK_C(j_array_len(s, items) == 3);
    CHECK_C(j_array_get(s, items, 0).as.ptr == k1.as.ptr);
    CHECK_C(j_array_get(s, items, 1).as.ptr == k2.as.ptr);
    CHECK_C(j_array_get(s, items, 2).as.ptr == k3.as.ptr);

    /* Remove middle: remaining relative order preserved. */
    CHECK_C(j_set_remove(s, set, k2, &found) == JR_OK && found);
    CHECK_C(j_set_len(s, set) == 2);
    CHECK_C(j_set_contains(s, set, k2, &found) == JR_OK && found == false);
    JValue items2 = j_set_items(s, set);
    j_root_push(s, &items2);
    CHECK_C(j_array_len(s, items2) == 2);
    CHECK_C(j_array_get(s, items2, 0).as.ptr == k1.as.ptr);
    CHECK_C(j_array_get(s, items2, 1).as.ptr == k3.as.ptr);
    CHECK_C(j_array_len(s, items) == 3);             /* old snapshot untouched */

    /* clear: len 0, reusable, snapshot untouched. */
    j_set_clear(s, set);
    CHECK_C(j_set_len(s, set) == 0);
    CHECK_C(j_set_contains(s, set, k1, &found) == JR_OK && found == false);
    add_ok(s, set, k3, true);
    CHECK_C(j_set_len(s, set) == 1);
    CHECK_C(j_array_len(s, items) == 3);

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-P-17: rules shared with Dict 鈥?unhashable rejection, rehash threshold,
 * key identity (-0.0, duplicate String, equal BigInt), NaN unhashable. */
static void test_set_shared_rules(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue set = j_set_new(s);
    j_root_push(s, &set);

    /* Unhashable keys: containers and NaN -> UNHASHABLE, no effects.
     * (JV_INT is hashable since the SI contract; positive check below.) */
    JValue arr = j_array_new(s);
    JValue one[1] = {j_value_null()};
    JValue tp = j_tuple_new(s, one, 1);
    JValue d = j_dict_new(s);
    JValue nan_v = j_value_float(NAN);
    JValue bad[] = {arr, tp, d, set, nan_v};
    for (size_t i = 0; i < 5; i++) {
        bool inserted = true;
        bool found = true;
        CHECK_C(j_set_add(s, set, bad[i], &inserted) == JR_ERR_UNHASHABLE);
        CHECK_C(inserted == true);
        CHECK_C(j_set_contains(s, set, bad[i], &found) == JR_ERR_UNHASHABLE);
        CHECK_C(found == true);
        CHECK_C(j_set_remove(s, set, bad[i], &found) == JR_ERR_UNHASHABLE);
        CHECK_C(found == true);
        CHECK_C(j_set_len(s, set) == 0);
    }

    /* JV_INT keys are hashable and cross-representation identical (own set,
     * so the rehash-threshold count below stays exactly 10). */
    {
        size_t imark = j_root_mark(s);
        JValue iset = j_set_new(s);
        j_root_push(s, &iset);
        JValue iv = j_value_int(11);
        add_ok(s, iset, iv, true);
        bool found = false;
        CHECK_C(j_set_contains(s, iset, rnb_bigint(s, "11"), &found) == JR_OK);
        CHECK_C(found == true);
        j_root_restore(s, imark);
    }

    /* Rehash threshold: 6 entries at index_cap 8, 7th -> 16 (white-box). */
    JValue ks[10];
    static const char* names[10] = {"s0","s1","s2","s3","s4","s5","s6","s7","s8","s9"};
    for (int i = 0; i < 10; i++) {
        ks[i] = rnb_str(s, names[i], 2);
        j_root_push(s, &ks[i]);
        add_ok(s, set, ks[i], true);
    }
    const JSet* ss = (const JSet*)set.as.ptr;
    /* At 6 entries the cap was still 8; after 10 it must have grown. */
    CHECK_C(ss->index_cap >= 16);
    CHECK_C(ss->header.kind == (uint32_t)OBJ_SET);
    CHECK_C(j_set_len(s, set) == 10);

    /* Duplicate keys via value identity. */
    JValue dz = j_set_new(s);
    j_root_push(s, &dz);
    double negzd = -0.0;
    add_ok(s, dz, j_value_float(0.0), true);
    add_ok(s, dz, j_value_float(negzd), false);      /* -0.0 == 0.0 key */
    CHECK_C(j_set_len(s, dz) == 1);

    JValue ba = rnb_bigint(s, "000123");
    JValue bb = rnb_bigint(s, "123");
    j_root_push(s, &ba);
    j_root_push(s, &bb);
    add_ok(s, dz, ba, true);
    add_ok(s, dz, bb, false);
    CHECK_C(j_set_len(s, dz) == 2);

    /* Contains works across equal-but-distinct objects. */
    bool found = false;
    CHECK_C(j_set_contains(s, dz, bb, &found) == JR_OK && found);
    CHECK_C(j_set_remove(s, dz, ba, &found) == JR_OK && found);
    CHECK_C(j_set_len(s, dz) == 1);
    CHECK_C(j_set_contains(s, dz, bb, &found) == JR_OK && found == false);

    j_root_restore(s, mark);
    j_rt_free(s);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_set_basic();
    test_set_shared_rules();
    printf("test_rnb_set: %d checks passed\n", g_checks);
    return 0;
}
