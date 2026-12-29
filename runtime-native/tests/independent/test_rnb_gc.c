/* Independent verification: GC integration for RN-B containers
 * (contract section 7, matrix RN-B-P-GC1/GC2/GC3).
 * White-box assertions use frozen layouts (contract 4.1/5.1). */
#include "rnb_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* RN-B-P-GC1: rooted containers keep every child alive without individual
 * roots; unrooting the container reclaims the whole family. */
static void test_root_children(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    JValue set = j_set_new(s);
    j_root_push(s, &set);
    JValue leaf_items[1] = {j_value_null()};
    JValue tuple = j_tuple_new(s, leaf_items, 1);
    j_root_push(s, &tuple);
    size_t mark_roots = j_root_mark(s);

    /* Children (strings, bigints, arrays) are never rooted directly. */
    JValue sa = rnb_str(s, "arr-child", 9);
    j_array_push(s, arr, sa);
    JValue bi = rnb_bigint(s, "31415926535897932384626433832");
    j_array_push(s, arr, bi);

    JValue kd = rnb_str(s, "dict-key", 8);
    j_root_push(s, &kd);                             /* parameters must be rooted */
    JValue vd = rnb_str(s, "dict-value", 10);
    j_root_push(s, &vd);
    bool ins = false;
    CHECK_C(j_dict_put(s, dict, kd, vd, &ins) == JR_OK && ins);

    JValue ks = rnb_str(s, "set-key", 7);
    j_root_push(s, &ks);
    CHECK_C(j_set_add(s, set, ks, &ins) == JR_OK && ins);

    JValue tuple_items[2] = {sa, bi};
    JValue t2 = j_tuple_new(s, tuple_items, 2);      /* internal rooting by impl */
    j_root_push(s, &t2);

    /* After churny allocations, everything reachable from the roots survives. */
    for (int i = 0; i < 50; i++) {
        JValue tmp = j_array_clone(s, arr);
        j_root_push(s, &tmp);
        CHECK_C(j_array_len(s, tmp) == 2);
        j_root_restore(s, mark_roots);
        j_root_push(s, &arr);
        j_root_push(s, &dict);
        j_root_push(s, &set);
        j_root_push(s, &tuple);
        j_root_push(s, &t2);
    }
    j_gc_collect(s);

    CHECK_C(j_array_len(s, arr) == 2);
    CHECK_C(j_array_get(s, arr, 0).as.ptr == sa.as.ptr);
    CHECK_C(j_array_get(s, arr, 1).as.ptr == bi.as.ptr);
    CHECK_C(j_dict_len(s, dict) == 1);
    CHECK_C(j_set_len(s, set) == 1);
    CHECK_C(j_tuple_len(s, t2) == 2);
    CHECK_C(j_tuple_get(s, t2, 1).as.ptr == bi.as.ptr);

    /* Unroot everything: the whole family is reclaimed together. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-B-P-GC2: 5000-round churn of containers with children under stress GC,
 * plus j_rt_free with live rooted containers (no leak / crash / double-free). */
static void test_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_stress(s, true);

    JValue seed_k = rnb_str(s, "k", 1);
    j_root_push(s, &seed_k);
    JValue seed_bi = rnb_bigint(s, "1000003");
    j_root_push(s, &seed_bi);
    size_t mark_seeds = j_root_mark(s);
    /* seed_bi is the JV_INT immediate; only seed_k is a live object. */

    for (int i = 0; i < 5000; i++) {
        /* array with a child */
        JValue a = j_array_new(s);
        j_root_push(s, &a);
        j_array_push(s, a, seed_bi);
        CHECK_C(j_array_len(s, a) == 1);
        /* tuple with a child */
        JValue ti[2] = {seed_k, seed_bi};
        JValue t = j_tuple_new(s, ti, 2);
        j_root_push(s, &t);
        CHECK_C(j_tuple_len(s, t) == 2);
        /* dict with a child value */
        JValue d = j_dict_new(s);
        j_root_push(s, &d);
        bool ins = false;
        CHECK_C(j_dict_put(s, d, seed_k, seed_bi, &ins) == JR_OK && ins);
        /* set with a child key */
        JValue st = j_set_new(s);
        j_root_push(s, &st);
        CHECK_C(j_set_add(s, st, seed_bi, &ins) == JR_OK && ins);
        /* drop all four, keep the seeds rooted */
        j_root_restore(s, mark_seeds);
        j_root_push(s, &seed_k);
        j_root_push(s, &seed_bi);
    }
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == 1);              /* only the string seed */

    /* Live rooted containers freed by j_rt_free. */
    JValue d = j_dict_new(s);
    j_root_push(s, &d);
    bool ins = false;
    CHECK_C(j_dict_put(s, d, seed_k, seed_bi, &ins) == JR_OK && ins);
    JValue st = j_set_new(s);
    j_root_push(s, &st);
    CHECK_C(j_set_add(s, st, seed_bi, &ins) == JR_OK && ins);
    j_rt_free(s);                                    /* frees entries+index */

    /* The runtime is still usable afterwards. */
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue d2 = j_dict_new(s2);
    CHECK_C(j_dict_len(s2, d2) == 0);
    j_rt_free(s2);
}

/* RN-B-P-GC3: nested containers including a real reference cycle are
 * reclaimed without roots (mark recursion handles cycles; no double-free).
 * Note: a cycle passing *through* a set is impossible under the frozen rules
 * (set keys must be hashable, containers are not), so the cycle here runs
 * array <-> dict <-> tuple with the set nested as a child. */
static void test_cyclic_nesting(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Cycle: dict --value--> array --item--> dict (mutual reachability). */
    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    bool ins = false;
    JValue key = rnb_str(s, "cycle", 5);
    j_root_push(s, &key);
    CHECK_C(j_dict_put(s, dict, key, arr, &ins) == JR_OK && ins);
    j_array_push(s, arr, dict);                      /* cycle closed */

    /* Deeper nesting on top of the cycle: array -> tuple -> set. */
    JValue leaf_items[1] = {j_value_null()};
    JValue tuple = j_tuple_new(s, leaf_items, 1);
    j_root_push(s, &tuple);
    JValue set = j_set_new(s);
    j_root_push(s, &set);
    JValue sk = rnb_str(s, "set-member", 10);
    j_root_push(s, &sk);
    CHECK_C(j_set_add(s, set, sk, &ins) == JR_OK && ins);
    JValue tuple_items[1] = {set};
    JValue t2 = j_tuple_new(s, tuple_items, 1);      /* tuple -> set */
    j_root_push(s, &t2);
    j_array_push(s, arr, t2);                        /* array -> tuple -> set */

    CHECK_C(j_gc_object_count(s) >= 6);
    j_gc_collect(s);                                 /* rooted: all survive */
    CHECK_C(j_dict_len(s, dict) == 1);
    CHECK_C(j_array_len(s, arr) == 2);
    CHECK_C(j_array_get(s, arr, 0).as.ptr == dict.as.ptr);
    CHECK_C(j_set_len(s, set) == 1);
    CHECK_C(j_tuple_len(s, t2) == 1);

    /* Shared references: the same child under multiple parents. */
    JValue shared = rnb_str(s, "shared", 6);
    j_root_push(s, &shared);
    j_array_push(s, arr, shared);
    CHECK_C(j_set_add(s, set, shared, &ins) == JR_OK && ins);
    JValue t_share = j_tuple_new(s, &shared, 1);
    j_root_push(s, &t_share);
    j_gc_collect(s);
    CHECK_C(j_array_get(s, arr, 2).as.ptr == shared.as.ptr);
    bool found = false;
    CHECK_C(j_set_contains(s, set, shared, &found) == JR_OK && found);
    CHECK_C(j_tuple_get(s, t_share, 0).as.ptr == shared.as.ptr);

    /* Unroot everything: cycle + shared refs swept exactly once. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    j_gc_collect(s);                                 /* repeated: no-op */
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-B-P-GC2 supplement: DICT/SET buffers freed on destroy (white-box: fresh
 * objects start with the initial index caps after reuse pattern — dict 4
 * since the t11 peak-WS repair, set 8 unchanged). */
static void test_dict_set_destroy(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    for (int round = 0; round < 200; round++) {
        JValue d = j_dict_new(s);
        j_root_push(s, &d);
        JValue set = j_set_new(s);
        j_root_push(s, &set);
        const JDict* dd = (const JDict*)d.as.ptr;
        CHECK_C(dd->index_cap == 4);
        const JSet* ss = (const JSet*)set.as.ptr;
        CHECK_C(ss->index_cap == 8);
        static const char* names[8] = {"d0","d1","d2","d3","d4","d5","d6","d7"};
        JValue keys[8];
        for (int i = 0; i < 8; i++) {
            keys[i] = rnb_str(s, names[i], 2);
            j_root_push(s, &keys[i]);
            bool ins = false;
            CHECK_C(j_dict_put(s, d, keys[i], keys[i], &ins) == JR_OK && ins);
            CHECK_C(j_set_add(s, set, keys[i], &ins) == JR_OK && ins);
        }
        CHECK_C(j_dict_len(s, d) == 8);
        CHECK_C(j_set_len(s, set) == 8);
        j_root_restore(s, mark);                     /* drop everything */
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));          /* entries+index freed */
    }
    j_rt_free(s);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_root_children();
    test_churn();
    test_cyclic_nesting();
    test_dict_set_destroy();
    printf("test_rnb_gc: %d checks passed\n", g_checks);
    return 0;
}
