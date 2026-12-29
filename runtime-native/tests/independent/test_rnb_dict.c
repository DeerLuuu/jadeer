/* Independent verification: JDict (RN-B matrix P-10..P-15, N-02).
 * White-box assertions use the frozen JDict layout (contract 4.1). */
#include <math.h>
#include "rnb_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


static JValue make_dict(JState* s) {
    JValue d = j_dict_new(s);
    CHECK(j_value_tag(d) == JV_DICT);
    CHECK(j_dict_len(s, d) == 0);
    g_checks++;
    return d;
}

static void put_ok(JState* s, JValue d, JValue k, JValue v, bool expect_inserted) {
    bool inserted = !expect_inserted;                /* sentinel differs */
    CHECK(j_dict_put(s, d, k, v, &inserted) == JR_OK);
    CHECK(inserted == expect_inserted);
    g_checks++;
}

/* Verify keys order equals expected via the values array and dict get. */
static void check_keys_snapshot(JState* s, JValue d, JValue* expected, size_t n) {
    JValue keys = j_dict_keys(s, d);
    CHECK(j_array_len(s, keys) == n);
    JValue values = j_dict_values(s, d);
    CHECK(j_array_len(s, values) == n);
    for (size_t i = 0; i < n; i++) {
        CHECK(j_array_get(s, keys, i).as.ptr == expected[i].as.ptr);
        CHECK(j_value_equal(s, j_array_get(s, keys, i), expected[i]));
        JValue got;
        bool found = false;
        CHECK(j_dict_get(s, d, expected[i], &got, &found) == JR_OK);
        CHECK(found);
        CHECK(j_value_equal(s, got, j_array_get(s, values, i)));
    }
    g_checks++;
}
#define CHECK_KEYS(s, d, expected, n) check_keys_snapshot((s), (d), (expected), (n))

/* RN-B-P-10 + RN-B-P-15: put/get/contains, duplicate update in place, key
 * identity rules (-0.0, duplicate strings, equal bigints). */
static void test_put_get_update(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue d = make_dict(s);
    j_root_push(s, &d);

    JValue k1 = rnb_str(s, "one", 3);
    JValue k2 = rnb_str(s, "two", 3);
    JValue k3 = rnb_str(s, "three", 5);
    j_root_push(s, &k1);
    j_root_push(s, &k2);
    j_root_push(s, &k3);

    JValue v1 = rnb_str(s, "v1", 2);
    JValue v2 = rnb_str(s, "v2", 2);
    JValue v3 = rnb_str(s, "v3", 2);
    j_root_push(s, &v1);
    j_root_push(s, &v2);
    j_root_push(s, &v3);

    put_ok(s, d, k1, v1, true);
    put_ok(s, d, k2, v2, true);
    put_ok(s, d, k3, v3, true);
    CHECK_C(j_dict_len(s, d) == 3);

    /* Duplicate key: value updated in place, insertion position kept. */
    JValue v2b = rnb_str(s, "V2!", 3);
    j_root_push(s, &v2b);
    put_ok(s, d, k2, v2b, false);
    CHECK_C(j_dict_len(s, d) == 3);
    JValue got;
    bool found = false;
    CHECK_C(j_dict_get(s, d, k2, &got, &found) == JR_OK && found);
    CHECK_C(got.as.ptr == v2b.as.ptr);
    JValue expected_order[3] = {k1, k2, k3};
    CHECK_KEYS(s, d, expected_order, 3);

    /* contains. */
    bool has = false;
    CHECK_C(j_dict_contains(s, d, k1, &has) == JR_OK && has);
    JValue kmiss = rnb_str(s, "zzz", 3);
    j_root_push(s, &kmiss);
    CHECK_C(j_dict_contains(s, d, kmiss, &has) == JR_OK && has == false);

    /* get miss: found=false, *out untouched (sentinel). */
    got.as.ptr = (void*)&mark;
    void* sent = got.as.ptr;
    CHECK_C(j_dict_get(s, d, kmiss, &got, &found) == JR_OK);
    CHECK_C(found == false);
    CHECK_C(got.as.ptr == sent);

    /* RN-B-P-15: -0.0 and 0.0 are the same key. */
    JValue dz = j_dict_new(s);
    j_root_push(s, &dz);
    double negzd = -0.0;
    JValue pz = j_value_float(0.0);
    JValue nz = j_value_float(negzd);
    JValue val_a = rnb_str(s, "a", 1);
    j_root_push(s, &val_a);
    put_ok(s, dz, pz, val_a, true);
    put_ok(s, dz, nz, v2b, false);                   /* same key! */
    CHECK_C(j_dict_len(s, dz) == 1);
    CHECK_C(j_dict_get(s, dz, nz, &got, &found) == JR_OK && found);
    CHECK_C(got.as.ptr == v2b.as.ptr);

    /* Two distinct String objects with identical bytes are one key. */
    JValue dupk = rnb_str(s, "one", 3);              /* equal to k1, new object */
    j_root_push(s, &dupk);
    put_ok(s, d, dupk, val_a, false);
    CHECK_C(j_dict_len(s, d) == 3);
    CHECK_C(j_dict_get(s, d, k1, &got, &found) == JR_OK && found);
    CHECK_C(got.as.ptr == val_a.as.ptr);

    /* Two numerically equal BigInt objects are one key (007 canonicalizes
     * to 7; small values are JV_INT immediates -- equal by value). */
    JValue dbi = j_dict_new(s);
    j_root_push(s, &dbi);
    JValue ba = rnb_bigint(s, "007");                /* canonical 7 (immediate) */
    JValue bb = rnb_bigint(s, "7");
    j_root_push(s, &ba);
    j_root_push(s, &bb);
    CHECK_C(j_value_equal(s, ba, bb));
    put_ok(s, dbi, ba, v1, true);
    put_ok(s, dbi, bb, v3, false);
    CHECK_C(j_dict_len(s, dbi) == 1);

    /* BIGINT key vs STRING key never cross-equal. */
    JValue scross = rnb_str(s, "7", 1);
    j_root_push(s, &scross);
    put_ok(s, dbi, scross, v1, true);
    CHECK_C(j_dict_len(s, dbi) == 2);

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-P-11: remove hit/miss, compaction preserves relative order, index
 * rebuilt so all gets still work. */
static void test_remove_order(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue d = make_dict(s);
    j_root_push(s, &d);
    JValue ks[4], vs[4];
    static const char* names[4] = {"k1", "k2", "k3", "k4"};
    for (int i = 0; i < 4; i++) {
        ks[i] = rnb_str(s, names[i], 2);
        j_root_push(s, &ks[i]);
        vs[i] = j_value_float((double)i);
    }
    for (int i = 0; i < 4; i++) put_ok(s, d, ks[i], vs[i], true);

    /* remove miss. */
    JValue miss = rnb_str(s, "no", 2);
    j_root_push(s, &miss);
    bool removed = true;
    CHECK_C(j_dict_remove(s, d, miss, &removed) == JR_OK && removed == false);
    CHECK_C(j_dict_len(s, d) == 4);

    /* remove k2: remaining relative order k1,k3,k4. */
    CHECK_C(j_dict_remove(s, d, ks[1], &removed) == JR_OK && removed);
    CHECK_C(j_dict_len(s, d) == 3);
    JValue expect[3] = {ks[0], ks[2], ks[3]};
    CHECK_KEYS(s, d, expect, 3);

    /* Full get sweep after compaction (index rebuilt correctly). */
    bool found = false;
    JValue got;
    CHECK_C(j_dict_get(s, d, ks[0], &got, &found) == JR_OK && found);
    CHECK_C(j_dict_get(s, d, ks[2], &got, &found) == JR_OK && found);
    CHECK_C(j_dict_get(s, d, ks[3], &got, &found) == JR_OK && found);
    CHECK_C(j_dict_get(s, d, ks[1], &got, &found) == JR_OK && found == false);
    CHECK_C(j_dict_remove(s, d, ks[1], &removed) == JR_OK && removed == false);

    /* Remove the tail and the head too; order must stay stable. */
    CHECK_C(j_dict_remove(s, d, ks[3], &removed) == JR_OK && removed);
    JValue expect2[2] = {ks[0], ks[2]};
    CHECK_KEYS(s, d, expect2, 2);
    CHECK_C(j_dict_remove(s, d, ks[0], &removed) == JR_OK && removed);
    CHECK_KEYS(s, d, &ks[2], 1);
    CHECK_C(j_dict_remove(s, d, ks[2], &removed) == JR_OK && removed);
    CHECK_C(j_dict_len(s, d) == 0);

    /* Reuse after emptying. */
    put_ok(s, d, ks[0], vs[0], true);
    CHECK_C(j_dict_get(s, d, ks[0], &got, &found) == JR_OK && found);

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-P-12: rehash threshold white-box: 6 entries keep index_cap 8, the 7th
 * grows it to 16; all keys still found and order preserved. */
static void test_rehash_threshold(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue d = make_dict(s);
    j_root_push(s, &d);
    JValue ks[10];
    JValue expect[10];
    static const char* names[10] = {"n0","n1","n2","n3","n4","n5","n6","n7","n8","n9"};
    for (int i = 0; i < 10; i++) {
        ks[i] = rnb_str(s, names[i], 2);
        j_root_push(s, &ks[i]);
        expect[i] = ks[i];
    }
    for (int i = 0; i < 6; i++) put_ok(s, d, ks[i], ks[i], true);

    const JDict* dd = (const JDict*)d.as.ptr;
    CHECK_C(dd->header.kind == (uint32_t)OBJ_DICT);
    CHECK_C(dd->index_cap == 8);                     /* 6 <= 0.75*8 */

    put_ok(s, d, ks[6], ks[6], true);                /* (6+1)*4 > 8*3 */
    CHECK_C(dd->index_cap == 16);
    CHECK_C(j_dict_len(s, d) == 7);
    CHECK_KEYS(s, d, expect, 7);

    for (int i = 7; i < 10; i++) put_ok(s, d, ks[i], ks[i], true);
    CHECK_C(j_dict_len(s, d) == 10);
    CHECK_KEYS(s, d, expect, 10);
    bool found = false;
    JValue got;
    for (int i = 0; i < 10; i++) {
        CHECK_C(j_dict_get(s, d, ks[i], &got, &found) == JR_OK && found);
    }

    /* Snapshot isolation: keys() is a snapshot, later mutation invisible. */
    JValue snap = j_dict_keys(s, d);
    j_root_push(s, &snap);
    CHECK_C(j_array_len(s, snap) == 10);
    CHECK_C(j_dict_remove(s, d, ks[0], &found) == JR_OK && found);
    CHECK_C(j_array_len(s, snap) == 10);             /* snapshot unchanged */
    CHECK_C(j_dict_len(s, d) == 9);

    /* clear: len 0, reusable, snapshot still intact. */
    j_dict_clear(s, d);
    CHECK_C(j_dict_len(s, d) == 0);
    CHECK_C(j_dict_contains(s, d, ks[1], &found) == JR_OK && found == false);
    put_ok(s, d, ks[1], ks[1], true);
    CHECK_C(j_dict_len(s, d) == 1);
    CHECK_C(j_array_len(s, snap) == 10);

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-P-13: forced same-bucket collision pairs (white-box adjacent slots in
 * the index); probing stays correct after removing a middle chain entry. */
static void test_collisions(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Brute-force two string keys whose hashes collide modulo 8. */
    JValue c1, c2;
    {
        char buf[16];
        JValue found1 = {JV_NULL, {0}};
        JValue found2 = {JV_NULL, {0}};
        uint64_t h1 = 0, h;
        size_t markf = j_root_mark(s);
        for (int i = 0; i < 2000; i++) {
            int n = sprintf(buf, "c%d", i);
            JValue v;
            CHECK_C(j_string_new(s, buf, (size_t)n, &v) == JR_OK);
            CHECK_C(j_value_hash(s, v, &h));
            if (j_value_is_null(found1)) {
                found1 = v;
                h1 = h % 8;
            } else if (h % 8 == h1 && v.as.ptr != found1.as.ptr) {
                found2 = v;
                break;
            } else {
                /* keep first only */
            }
        }
        c1 = found1;
        c2 = found2;
        j_root_push(s, &c1);
        j_root_push(s, &c2);
        j_root_restore(s, markf);
        j_root_push(s, &c1);
        j_root_push(s, &c2);
    }
    CHECK_C(!j_value_is_null(c2));                   /* a colliding pair exists */

    uint64_t h;
    CHECK_C(j_value_hash(s, c1, &h));
    CHECK_C((h % 8) < 8 && (h % 8) >= 0);            /* bucket sanity */

    JValue d = make_dict(s);
    j_root_push(s, &d);
    JValue v1 = rnb_str(s, "f1", 2);
    JValue v2 = rnb_str(s, "f2", 2);
    JValue other = rnb_str(s, "other-key", 9);
    j_root_push(s, &v1);
    j_root_push(s, &v2);
    j_root_push(s, &other);

    put_ok(s, d, c1, v1, true);
    put_ok(s, d, c2, v2, true);                      /* collides with c1 */
    put_ok(s, d, other, v1, true);

    /* White-box: both entries occupy the index, linear probing used. */
    const JDict* dd = (const JDict*)d.as.ptr;
    CHECK_C(dd->index_cap == 4);
    CHECK_C(dd->len == 3);
    CHECK_C(j_value_hash(s, c1, &h));
    size_t bucket = (size_t)(h % 4);
    CHECK_C(dd->index[bucket] != (uint32_t)J_INDEX_EMPTY);
    size_t occupied = 0;
    for (size_t i = 0; i < dd->index_cap; i++) {
        if (dd->index[i] != (uint32_t)J_INDEX_EMPTY) occupied++;
    }
    CHECK_C(occupied == 3);

    /* Both keys retrievable despite collision. */
    bool found = false;
    JValue got;
    CHECK_C(j_dict_get(s, d, c1, &got, &found) == JR_OK && found);
    CHECK_C(got.as.ptr == v1.as.ptr);
    CHECK_C(j_dict_get(s, d, c2, &got, &found) == JR_OK && found);
    CHECK_C(got.as.ptr == v2.as.ptr);
    CHECK_C(j_dict_contains(s, d, other, &found) == JR_OK && found);

    /* Remove the first-of-chain key: probing chain must not break. */
    CHECK_C(j_dict_remove(s, d, c1, &found) == JR_OK && found);
    CHECK_C(j_dict_get(s, d, c2, &got, &found) == JR_OK && found);
    CHECK_C(got.as.ptr == v2.as.ptr);
    CHECK_C(j_dict_get(s, d, other, &got, &found) == JR_OK && found);
    CHECK_C(j_dict_len(s, d) == 2);

    /* Remove the other chain member; bucket now empty or re-settled. */
    CHECK_C(j_dict_remove(s, d, c2, &found) == JR_OK && found);
    CHECK_C(j_dict_get(s, d, other, &got, &found) == JR_OK && found);
    CHECK_C(j_dict_len(s, d) == 1);

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-N-02: every unhashable key class -> JR_ERR_UNHASHABLE with zero side
 * effects (len unchanged, out/inserted/removed/found sentinels untouched, no
 * new GC objects). */
static void test_unhashable_keys(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue d = make_dict(s);
    j_root_push(s, &d);
    JValue set = j_set_new(s);
    j_root_push(s, &set);
    JValue k_ok = rnb_str(s, "k", 1);
    JValue v_ok = rnb_str(s, "v", 1);
    j_root_push(s, &k_ok);
    j_root_push(s, &v_ok);
    put_ok(s, d, k_ok, v_ok, true);

    JValue arr = j_array_new(s);
    JValue one[1] = {j_value_null()};
    JValue tp = j_tuple_new(s, one, 1);
    JValue nan_v = j_value_float(NAN);
    /* JV_INT is hashable since the SI contract (positive check below);
     * the unhashable family is containers + NaN. */
    JValue bad[] = {arr, tp, d, set, nan_v};
    size_t base_count = j_gc_object_count(s);        /* after bad objects exist */
    const char* why[] = {"array", "tuple", "dict", "set", "NaN"};
    (void)why;

    for (size_t i = 0; i < 5; i++) {
        bool removed;                            /* declared per iteration */
        /* put */
        bool inserted = true;
        JResult r = j_dict_put(s, d, bad[i], v_ok, &inserted);
        CHECK_C(r == JR_ERR_UNHASHABLE);
        CHECK_C(inserted == true);                   /* not written */
        /* contains */
        bool found = false;
        CHECK_C(j_dict_contains(s, d, bad[i], &found) == JR_ERR_UNHASHABLE);
        CHECK_C(found == false);                     /* not written */
        /* get */
        JValue out;
        out.as.ptr = (void*)&mark;
        void* sent = out.as.ptr;
        CHECK_C(j_dict_get(s, d, bad[i], &out, &found) == JR_ERR_UNHASHABLE);
        CHECK_C(out.as.ptr == sent);
        CHECK_C(found == false);
        /* remove */
        removed = true;
        CHECK_C(j_dict_remove(s, d, bad[i], &removed) == JR_ERR_UNHASHABLE);
        CHECK_C(removed == true);                    /* not written */
        CHECK_C(j_dict_len(s, d) == 1);              /* unchanged */
        CHECK_C(j_gc_object_count(s) == base_count); /* no new objects */
    }

    /* Hashable-key types sanity after all the rejections. */
    bool found = false;
    JValue got;
    CHECK_C(j_dict_get(s, d, k_ok, &got, &found) == JR_OK && found);
    CHECK_C(got.as.ptr == v_ok.as.ptr);

    /* JV_INT keys are hashable and cross-representation equal. */
    {
        bool inserted = true;
        JValue iv = j_value_int(5);
        CHECK_C(j_dict_put(s, d, iv, v_ok, &inserted) == JR_OK);
        CHECK_C(inserted == true);
        bool found_i = false;
        JValue out_i;
        JValue bv = rnb_bigint(s, "5");
        CHECK_C(j_dict_get(s, d, bv, &out_i, &found_i) == JR_OK);
        CHECK_C(found_i == true);
        CHECK_C(out_i.as.ptr == v_ok.as.ptr);
    }

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-P-GC1 style: dict values (unrooted children) survive while the dict is
 * rooted, under stress collection. */
static void test_dict_gc_children(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    JValue d = j_dict_new(s);
    j_root_push(s, &d);
    JValue child = j_array_new(s);
    j_root_push(s, &child);                          /* root before next alloc */
    JValue inner = rnb_str(s, "in-array", 8);        /* allocates (stress GC) */
    j_root_push(s, &inner);
    j_array_push(s, child, inner);                   /* push does not allocate */
    JValue key = rnb_str(s, "key", 3);
    j_root_push(s, &key);                            /* caller roots parameters */
    bool ins = false;
    CHECK_C(j_dict_put(s, d, key, child, &ins) == JR_OK);
    CHECK_C(ins == true);
    fprintf(stderr, "[gc-children] put done, count=%zu\n", j_gc_object_count(s));

    j_gc_collect(s);
    CHECK_C(j_dict_len(s, d) == 1);
    JValue keys = j_dict_keys(s, d);
    j_root_push(s, &keys);
    CHECK_C(j_array_len(s, keys) == 1);
    bool found = false;
    JValue out;
    CHECK_C(j_dict_contains(s, d, key, &found) == JR_OK && found);
    CHECK_C(j_dict_get(s, d, key, &out, &found) == JR_OK && found);
    CHECK_C(out.as.ptr == child.as.ptr);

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
    test_put_get_update();
    test_remove_order();
    test_rehash_threshold();
    test_collisions();
    test_unhashable_keys();
    test_dict_gc_children();
    printf("test_rnb_dict: %d checks passed\n", g_checks);
    return 0;
}
