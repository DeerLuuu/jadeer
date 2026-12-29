/* JADEER_AUTO_GC_CONTRACT v1 tests for the automatic GC core (t2).
 *
 * Covers contract section 10.2 deliverables I-2.1 (policy/trigger),
 * I-2.2 (epoch marking with an explicit work stack), I-2.3 (sweep/reuse),
 * I-2.4 (configuration), I-2.5 (re-entrancy/OOM guards) and I-2.6
 * (j_gc_account hooks), plus statistics invariants (GC-T-D10) and the
 * stress/auto mix of GC-T-D6 at unit scale.
 *
 * The file is white-box: it includes runtime_internal.h for j_gc_account,
 * gc_alloc_object and the per-JState GC fields. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}
#include "runtime_internal.h"


#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

/* 1,000,000-deep mark stack safety (GC-P-8 / I-2.2). */
#define GC_TEST_DEPTH ((size_t)1000000)

/* Huge floors that can never be reached inside a test. */
#define GC_TEST_NO_LIMIT ((size_t)1 << 40)

#if defined(_MSC_VER)
static void set_env(const char* name, const char* value) {
    char buf[256];
    if (value == NULL) value = "";
    snprintf(buf, sizeof buf, "%s=%s", name, value);
    _putenv(buf);
}
#else
static void set_env(const char* name, const char* value) {
    if (value == NULL) {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
}
#endif

/* The environment is per-process and every JState reads it once, so each
 * test pins the four variables explicitly for determinism (also correct
 * when ctest runs the suite with JADEER_GC_* preset). */
static void clear_gc_env(void) {
    set_env("JADEER_GC_DISABLE", NULL);
    set_env("JADEER_GC_THRESHOLD", NULL);
    set_env("JADEER_GC_BYTES", NULL);
    set_env("JADEER_GC_DEBUG", NULL);
}

static JGcStats stats_of(JState* s) {
    JGcStats st;
    j_gc_stats(s, &st);
    return st;
}

/* ================================================================== */
/* I-2.1 policy: defaults, thresholds, interval, OR trigger, stress    */
/* ================================================================== */

static void test_default_state(void) {
    JState* s;
    JGcStats st;
    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);

    st = stats_of(s);
    CHECK(st.auto_enabled == true);
    CHECK(st.stress == false);
    CHECK(st.collections == 0);
    CHECK(st.auto_collections == 0);
    CHECK(st.stress_collections == 0);
    CHECK(st.explicit_collections == 0);
    CHECK(st.objects_allocated == 0);
    CHECK(st.bytes_allocated == 0);
    CHECK(st.total_pause_ms == 0);
    CHECK(st.max_pause_ms == 0);
    CHECK(st.live_objects == 0);
    CHECK(st.live_bytes == 0);
    CHECK(st.peak_live_objects == 0);
    CHECK(st.peak_live_bytes == 0);
    CHECK(st.threshold_objects == J_GC_DEFAULT_MIN_THRESHOLD);
    CHECK(st.threshold_bytes == J_GC_DEFAULT_MIN_BYTES);

    /* White-box: fresh state has no epoch, no active collection and no
     * debug output enabled. */
    CHECK(s->gc_epoch == 0);
    CHECK(s->gc_active == false);
    CHECK(s->gc_debug_stats == false);
    CHECK(s->gc_since_objects == 0);
    CHECK(s->gc_since_bytes == 0);
    /* Global free-list budget follows the default threshold (t8). */
    CHECK(s->gc_reuse_budget == J_GC_DEFAULT_MIN_THRESHOLD + 64);
    CHECK(s->gc_free_total == 0);

    j_rt_free(s);
    printf("auto_default_state: OK\n");
}

/* Collection interval == max(floor, 2 * live) with a fixed live set,
 * recomputed after every collection; the byte threshold triggers
 * independently (OR); stress keeps priority (I-2.1 / GC-B-4..6). */
static void test_auto_policy_interval(void) {
    enum { LIVE = 100 };
    JState* s;
    JValue slots[LIVE];
    JGcStats st;
    int i;
    size_t mark;
    size_t live_bytes;
    uint64_t collections_before;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    mark = j_root_mark(s);

    /* Fixed live set: LIVE rooted arrays. */
    for (i = 0; i < LIVE; ++i) {
        slots[i] = j_array_new(s);
        j_root_push(s, &slots[i]);
    }
    CHECK(j_gc_object_count(s) == (size_t)LIVE);

    /* Byte threshold must not interfere in the object-interval phase. */
    j_gc_set_byte_threshold(s, GC_TEST_NO_LIMIT);
    /* Small floor so the adaptive part (2 * live) dominates. */
    j_gc_set_threshold(s, 64);

    /* The recompute uses the last live set; before the first collection it
     * is 0, so force one explicit collection to publish live = LIVE. */
    j_gc_collect(s);
    st = stats_of(s);
    CHECK(st.explicit_collections == 1);
    CHECK(st.live_objects == (size_t)LIVE);
    /* T = clamp(max(64, ceil(2.0 * 100))) = 200. */
    CHECK(st.threshold_objects == 2 * (size_t)LIVE);

    /* Exactly T allocations accumulate between collections; the trigger is
     * evaluated at the NEXT allocation safe point, so the (T+1)th garbage
     * allocation performs the collection (interval == max(floor, 2L) +/- 1,
     * contract I-2.1). */
    collections_before = stats_of(s).auto_collections;
    for (i = 0; i < 2 * LIVE; ++i) {
        JValue g = j_array_new(s);
        (void)g; /* unrooted garbage */
    }
    st = stats_of(s);
    CHECK(st.auto_collections == collections_before); /* since == T, no
                                                         evaluation point
                                                         yet */
    CHECK(s->gc_since_objects == 2 * (size_t)LIVE);
    {
        JValue g = j_array_new(s);
        (void)g;
    }
    st = stats_of(s);
    CHECK(st.auto_collections == collections_before + 1);
    CHECK(st.live_objects == (size_t)LIVE);
    CHECK(st.threshold_objects == 2 * (size_t)LIVE);

    /* The interval repeats: 199 more allocations do not trigger. */
    for (i = 0; i < 2 * LIVE - 1; ++i) {
        JValue g = j_array_new(s);
        (void)g;
    }
    CHECK(stats_of(s).auto_collections == collections_before + 1);
    {
        JValue g = j_array_new(s);
        (void)g;
    }
    CHECK(stats_of(s).auto_collections == collections_before + 2);
    /* The garbage is gone (each trigger ran before its own node was
     * created); exactly one fresh unrooted allocation remains. */
    CHECK(j_gc_object_count(s) == (size_t)LIVE + 1);
    for (i = 0; i < LIVE; ++i) {
        CHECK(slots[i].tag == JV_ARRAY);
        CHECK(slots[i].as.ptr != NULL);
    }
    j_gc_collect(s); /* drop the fresh garbage as well */
    CHECK(j_gc_object_count(s) == (size_t)LIVE);

    /* ---- OR trigger: bytes only ---- */
    j_gc_set_threshold(s, GC_TEST_NO_LIMIT); /* objects never trigger */
    live_bytes = (size_t)LIVE * sizeof(JArray);
    j_gc_set_byte_threshold(s, 4096);
    /* Recompute: max(4096, 2 * live_bytes) = 2 * live_bytes here. */
    CHECK(stats_of(s).threshold_bytes == 2 * live_bytes);
    j_gc_collect(s); /* reset since_* counters */
    st = stats_of(s);
    CHECK(st.threshold_objects == GC_TEST_NO_LIMIT);
    CHECK(st.threshold_bytes == 2 * live_bytes);

    j_gc_account(s, 2 * live_bytes - 1);
    {
        JValue g = j_array_new(s);
        (void)g;
    }
    CHECK(stats_of(s).auto_collections == collections_before + 2);
    {
        JValue g = j_array_new(s); /* since_bytes >= threshold now */
        (void)g;
    }
    CHECK(stats_of(s).auto_collections == collections_before + 3);

    /* ---- stress priority (GC-B-4 / GC-F-9) ---- */
    j_gc_set_stress(s, true);
    for (i = 0; i < 5; ++i) {
        JValue g = j_array_new(s);
        (void)g;
    }
    st = stats_of(s);
    CHECK(st.stress_collections == 5);
    CHECK(st.auto_collections == collections_before + 3);
    CHECK(st.collections ==
          st.auto_collections + st.stress_collections + st.explicit_collections);
    j_gc_set_stress(s, false);

    /* After stress the automatic policy resumes from zero counters. */
    /* Drop the fixed live set first: with live = 0 a floor of 1 makes the
     * next allocation interval exactly one (contract test escape hatch). */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_gc_set_threshold(s, 1); /* every allocation collects now */
    CHECK(stats_of(s).threshold_objects == 1);
    {
        JValue g = j_array_new(s); /* check 0 >= 1 fails: since becomes 1 */
        (void)g;
    }
    CHECK(stats_of(s).auto_collections == collections_before + 3);
    {
        JValue g = j_array_new(s); /* since == 1 >= T: triggers here */
        (void)g;
    }
    st = stats_of(s);
    CHECK(st.auto_collections == collections_before + 4);
    /* The garbage is gone (the trigger ran before the node was created),
     * only the fresh unrooted allocation itself is left. */
    CHECK(j_gc_object_count(s) == 1);

    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("auto_policy_interval: OK\n");
}

/* ================================================================== */
/* I-2.6 byte accounting hooks                                         */
/* ================================================================== */

static void test_byte_accounting(void) {
    JState* s;
    JGcStats st;
    size_t mark;
    JValue keep;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    mark = j_root_mark(s);

    CHECK(stats_of(s).bytes_allocated == 0);

    /* j_gc_account adds to bytes_allocated and to the pending counter. */
    j_gc_account(s, 100);
    CHECK(stats_of(s).bytes_allocated == 100);
    CHECK(s->gc_since_bytes == 100);
    j_gc_account(s, 200);
    j_gc_account(s, 50);
    CHECK(stats_of(s).bytes_allocated == 350);
    CHECK(s->gc_since_bytes == 350);

    /* A normal allocation adds its header size on top. */
    keep = j_array_new(s);
    j_root_push(s, &keep);
    CHECK(stats_of(s).bytes_allocated == 350 + sizeof(JArray));
    CHECK(s->gc_since_bytes == 350 + sizeof(JArray));

    /* Zero-byte accounting is a no-op; a collection resets the counter. */
    j_gc_account(s, 0);
    CHECK(s->gc_since_bytes == 350 + sizeof(JArray));
    j_gc_collect(s);
    CHECK(s->gc_since_bytes == 0);
    CHECK(stats_of(s).bytes_allocated == 350 + sizeof(JArray));

    /* Reaching the byte threshold triggers at the next safe point. */
    j_gc_set_threshold(s, GC_TEST_NO_LIMIT);
    j_gc_set_byte_threshold(s, 1024);
    j_gc_collect(s);
    CHECK(stats_of(s).threshold_bytes == 1024);
    j_gc_account(s, 1024);
    CHECK(stats_of(s).auto_collections == 0);
    {
        JValue g = j_array_new(s);
        (void)g;
    }
    st = stats_of(s);
    CHECK(st.auto_collections == 1);
    CHECK(st.bytes_allocated == 350 + 2 * sizeof(JArray) + 1024);
    CHECK(s->gc_since_bytes == sizeof(JArray)); /* only the trigger allocation */

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("auto_byte_accounting: OK\n");
}

/* ================================================================== */
/* GC-C-2.1/2.2/2.4: auto toggle keeps counters, floor 0 = default     */
/* ================================================================== */

static void test_auto_disable_keep_counters(void) {
    JState* s;
    JGcStats st;
    int i;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);

    j_gc_set_threshold(s, 1);
    j_gc_set_byte_threshold(s, GC_TEST_NO_LIMIT);
    /* live == 0 -> T == 1: the second allocation triggers. */
    {
        JValue a = j_array_new(s);
        JValue b = j_array_new(s);
        (void)a;
        (void)b;
    }
    st = stats_of(s);
    CHECK(st.auto_collections == 1);
    CHECK(st.collections == 1);

    /* Disabling keeps every counter and threshold. */
    j_gc_set_auto(s, false);
    st = stats_of(s);
    CHECK(st.auto_enabled == false);
    CHECK(st.collections == 1);
    CHECK(st.auto_collections == 1);

    /* No automatic trigger while disabled: the garbage piles up. */
    for (i = 0; i < 1000; ++i) {
        JValue g = j_array_new(s);
        (void)g;
    }
    st = stats_of(s);
    CHECK(st.auto_enabled == false);
    CHECK(st.auto_collections == 1);
    CHECK(st.collections == 1);
    CHECK(st.objects_allocated == 1002);
    /* b (from the trigger allocation) plus the 1000 unrooted garbage. */
    CHECK(j_gc_object_count(s) == 1001);

    /* Re-enabling continues the kept since_* counters: the very next
     * allocation triggers (GC-C-2.1). */
    j_gc_set_auto(s, true);
    {
        JValue g = j_array_new(s);
        (void)g;
    }
    st = stats_of(s);
    CHECK(st.auto_enabled == true);
    CHECK(st.auto_collections == 2);
    /* The trigger ran before this allocation's node was created, so only
     * the fresh (unrooted) allocation itself is left on the list. */
    CHECK(j_gc_object_count(s) == 1);

    /* Floor 0 restores the default (GC-C-2.2). */
    j_gc_set_threshold(s, 0);
    CHECK(stats_of(s).threshold_objects == J_GC_DEFAULT_MIN_THRESHOLD);
    j_gc_set_byte_threshold(s, 0);
    CHECK(stats_of(s).threshold_bytes == J_GC_DEFAULT_MIN_BYTES);

    /* Explicit collections still work while auto is disabled (GC-C-3). */
    j_gc_set_auto(s, false);
    j_gc_collect(s); /* drop the leftover allocation from the trigger */
    for (i = 0; i < 100; ++i) {
        JValue g = j_array_new(s);
        (void)g;
    }
    CHECK(j_gc_object_count(s) == 100);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    CHECK(stats_of(s).explicit_collections >= 1);

    j_rt_free(s);
    printf("auto_disable_keep_counters: OK\n");
}

/* ================================================================== */
/* I-2.3 sweep / reuse                                                 */
/* ================================================================== */

static void test_reuse_roundtrip(void) {
    JState* s;
    size_t mark;
    void* old_ptrs[3];
    JValue keep[3];
    int i;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    mark = j_root_mark(s);

    for (i = 0; i < 3; ++i) {
        keep[i] = j_array_new(s);
        old_ptrs[i] = keep[i].as.ptr;
    }
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

#if JADEER_TEST_GC_REUSE
    /* The three nodes are parked on the OBJ_ARRAY free list. */
    CHECK(s->gc_free_count[OBJ_ARRAY] == 3);

    /* Fresh allocations pop exactly those nodes (identity of dead nodes is
     * recycled only after sweep, GC-R-11) with all fields cleared. */
    {
        JValue fresh[3];
        for (i = 0; i < 3; ++i) {
            JArray* arr;
            fresh[i] = j_array_new(s);
            arr = (JArray*)fresh[i].as.ptr;
            CHECK(arr->header.mark == 0);
            CHECK(arr->header.kind == (uint32_t)OBJ_ARRAY);
            CHECK(arr->header.size == (uint32_t)sizeof(JArray));
            CHECK(arr->len == 0);
#if J_ARRAY_INLINE_SLOTS > 0
            CHECK(arr->cap == (size_t)J_ARRAY_INLINE_SLOTS);
            CHECK(arr->items == arr->inline_items);
#else
            CHECK(arr->cap == 0);
            CHECK(arr->items == NULL);
#endif
        }
        /* Each fresh pointer is one of the recycled addresses, all distinct. */
        for (i = 0; i < 3; ++i) {
            int found = 0;
            int j;
            int k;
            for (j = 0; j < 3; ++j) {
                if (fresh[i].as.ptr == old_ptrs[j]) found = 1;
            }
            CHECK(found == 1);
            for (k = i + 1; k < 3; ++k) {
                CHECK(fresh[i].as.ptr != fresh[k].as.ptr);
            }
        }
        /* Recycled nodes are fully usable. */
        for (i = 0; i < 3; ++i) {
            j_array_push(s, fresh[i], j_value_null());
            CHECK(j_array_len(s, fresh[i]) == 1);
        }
        /* Live-object identity is never recycled: an explicit collection
         * keeps every address stable (GC-S-5). */
        for (i = 0; i < 3; ++i) j_root_push(s, &fresh[i]);
        j_gc_collect(s);
        for (i = 0; i < 3; ++i) {
            CHECK(fresh[i].as.ptr != NULL);
        }
        for (i = 0; i < 3; ++i) {
            CHECK(fresh[i].as.ptr == old_ptrs[0] ||
                  fresh[i].as.ptr == old_ptrs[1] ||
                  fresh[i].as.ptr == old_ptrs[2]);
        }
        CHECK(j_gc_object_count(s) == 3);
    }

    /* Variable-length tuples are never parked. */
    {
        JValue t = j_tuple_new(s, NULL, 0);
        j_root_restore(s, mark);
        j_root_push(s, &t);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == 1);
        CHECK(s->gc_free_count[OBJ_TUPLE] == 0);
    }

    /* Free lists park under a global budget (t8 errata for GC-P-7):
     * budget = clamp(threshold_objects + 64, 0, 400000).  With the default
     * floor (65536) this loop's dead nodes all fit on the list. */
    {
        enum { STRINGS = 20000 };
        int k;
        j_root_restore(s, mark);
        for (k = 0; k < STRINGS; ++k) {
            JValue g;
            CHECK(j_string_new(s, "x", 1, &g) == JR_OK);
        }
        CHECK(j_gc_object_count(s) == (size_t)STRINGS + 1);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        CHECK(s->gc_free_count[OBJ_STRING] == (size_t)STRINGS);
        /* +3: the OBJ_ARRAY nodes parked by the earlier sections. */
        CHECK(s->gc_free_total == (size_t)STRINGS + 3);

        /* Shrinking the floor shrinks the budget: new parking stops at the
         * budget, while already-parked nodes decay through allocation pops
         * (one pop below). */
        j_gc_set_threshold(s, 1024);
        CHECK(s->gc_reuse_budget == (size_t)1024 + 64);
        CHECK(stats_of(s).threshold_objects == 1024);
        {
            JValue g;
            j_gc_set_auto(s, false);
            CHECK(j_string_new(s, "z", 1, &g) == JR_OK);
            CHECK(s->gc_free_total == (size_t)STRINGS + 2);
            j_gc_set_auto(s, true);
        }
    }

    /* Exact budget cap on a fresh state (t8 errata for GC-P-7). */
    {
        enum { FLOOD = 5000 };
        JState* s2 = j_rt_new();
        int k;
        CHECK(s2 != NULL);
        j_gc_set_auto(s2, false); /* deterministic flood: no mid-loop sweeps */
        j_gc_set_threshold(s2, 1024);
        CHECK(s2->gc_reuse_budget == (size_t)1024 + 64);
        for (k = 0; k < FLOOD; ++k) {
            JValue g;
            CHECK(j_string_new(s2, "y", 1, &g) == JR_OK);
        }
        CHECK(j_gc_object_count(s2) == (size_t)FLOOD);
        j_gc_collect(s2); /* explicit: dead = FLOOD > budget */
        CHECK(j_gc_object_count(s2) == jadeer_v3_interned_count(s2));
        CHECK(s2->gc_free_total == (size_t)1024 + 64);
        CHECK(s2->gc_free_count[OBJ_STRING] == (size_t)1024 + 64);
        /* Parked nodes keep serving allocations. */
        {
            JValue g;
            CHECK(j_string_new(s2, "z", 1, &g) == JR_OK);
            CHECK(s2->gc_free_total == (size_t)1024 + 63);
        }
        j_rt_free(s2);
    }
#else
    /* Without reuse the sweep simply releases everything. */
    {
        JValue t = j_tuple_new(s, NULL, 0);
        j_root_push(s, &t);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == 1);
        CHECK(t.as.ptr != NULL);
    }
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
#endif

    j_rt_free(s);
    printf("auto_reuse_roundtrip: OK\n");
}

/* ================================================================== */
/* I-2.2 / GC-P-8: 1,000,000-deep chain through the explicit work stack */
/* ================================================================== */

static void test_deep_chain(void) {
    JState* s;
    size_t mark;
    JValue head;
    JTuple* head_ptr;
    size_t depth;
    JGcStats st;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    /* Keep the automatic policy off this build path: the chain is grown
     * deliberately so the deep-mark obligation is measured exactly. */
    j_gc_set_threshold(s, GC_TEST_NO_LIMIT);
    j_gc_set_byte_threshold(s, GC_TEST_NO_LIMIT);

    mark = j_root_mark(s);
    head = j_value_null();
    j_root_push(s, &head);

    {
        size_t i;
        for (i = 0; i < GC_TEST_DEPTH; ++i) {
            /* The current chain head is rooted; j_tuple_new additionally
             * roots its items argument, so the allocation safe point holds
             * (GC-S-1/3). */
            head = j_tuple_new(s, &head, 1);
        }
    }
    CHECK(j_gc_object_count(s) == GC_TEST_DEPTH);

    head_ptr = (JTuple*)head.as.ptr;
    j_gc_collect(s);

    /* Object identity survives (GC-S-5) and every node is reachable. */
    CHECK(head.as.ptr == (void*)head_ptr);
    depth = 0;
    {
        JGcObject* cur = (JGcObject*)head_ptr;
        while (cur != NULL) {
            JTuple* t = (JTuple*)cur;
            depth++;
            CHECK(t->header.kind == (uint32_t)OBJ_TUPLE);
            if (t->len == 1 && t->items[0].tag == JV_TUPLE) {
                cur = (JGcObject*)t->items[0].as.ptr;
            } else {
                CHECK(t->len == 1);
                CHECK(t->items[0].tag == JV_NULL);
                cur = NULL;
            }
        }
    }
    CHECK(depth == GC_TEST_DEPTH);

    st = stats_of(s);
    CHECK(st.collections == 1);
    CHECK(st.explicit_collections == 1);
    CHECK(st.auto_collections == 0);
    CHECK(st.live_objects == GC_TEST_DEPTH);
    /* Tuple nodes carry their inline items in the allocation size and
     * have no separately allocated payload (R-LIVE-1). */
    CHECK(st.live_bytes ==
          GC_TEST_DEPTH * (sizeof(JTuple) + sizeof(JValue)));
    CHECK(st.peak_live_objects == GC_TEST_DEPTH);
    CHECK(st.peak_live_bytes ==
          GC_TEST_DEPTH * (sizeof(JTuple) + sizeof(JValue)));
    CHECK(st.max_pause_ms <= st.total_pause_ms);
    /* Threshold adaptation at a 1M live set (floor stays dominant here). */
    CHECK(st.threshold_objects == GC_TEST_NO_LIMIT);
    CHECK(st.threshold_bytes == GC_TEST_NO_LIMIT);

    /* Drop the root: the whole million-node chain is reclaimed. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_gc_collect(s); /* idempotent */
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    CHECK(stats_of(s).live_objects == 0);

    j_rt_free(s);
    printf("auto_deep_chain: OK (depth=%lu)\n", (unsigned long)depth);
}

/* ================================================================== */
/* GC-T-D6 (unit scale): stress + auto + explicit mixed with cycles    */
/* ================================================================== */

static JResult mix_dummy_fn(JState* s, const JValue* args, size_t argc,
                            JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_null();
    return JR_OK;
}

static void test_stress_auto_mix(void) {
    enum { ROUNDS = 3000 };
    JState* s;
    size_t mark;
    JGcStats st;
    int round;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_threshold(s, 64);
    j_gc_set_byte_threshold(s, 65536);
    mark = j_root_mark(s);

    for (round = 0; round < ROUNDS; ++round) {
        JValue cname;
        JValue fname;
        JValue fields[1];
        JValue cls;
        JValue obj;
        JValue fn_name;
        JValue fn;
        JValue unbound;
        JValue bound;

        /* Toggle stress across rounds so stress, auto and explicit
         * collections interleave: stress holds for 5 rounds, then the
         * automatic policy runs alone for 25 rounds (7 allocations each,
         * enough to cross the object threshold at least once per window). */
        if (round % 30 == 0) j_gc_set_stress(s, true);
        if (round % 30 == 5) j_gc_set_stress(s, false);
        if (round % 97 == 0) j_gc_collect(s);

        /* Build object <-> callable cycle with every handle rooted at the
         * allocation safe points (GC-S-1). */
        CHECK(j_string_new(s, "MixClass", 8, &cname) == JR_OK);
        j_root_push(s, &cname);
        CHECK(j_string_new(s, "f", 1, &fname) == JR_OK);
        j_root_push(s, &fname);
        fields[0] = fname;
        cls = j_class_new(s, cname, j_value_null(), fields, 1);
        j_root_push(s, &cls);
        obj = j_object_new(s, cls);
        j_root_push(s, &obj);
        CHECK(j_string_new(s, "mixFn", 5, &fn_name) == JR_OK);
        j_root_push(s, &fn_name);
        fn = j_function_new(s, fn_name, 0, false, mix_dummy_fn);
        j_root_push(s, &fn);
        unbound = j_callable_from_function(s, fn);
        j_root_push(s, &unbound);
        bound = j_callable_bind(s, unbound, obj);
        j_root_push(s, &bound);
        j_object_set(s, obj, 0, bound); /* cycle */

        /* Drop the round's roots; the next collection reclaims the cycle. */
        j_root_restore(s, mark);
    }

    /* Statistics stay consistent: collections == auto + stress + explicit
     * and every bucket was exercised. */
    st = stats_of(s);
    CHECK(st.collections ==
          st.auto_collections + st.stress_collections +
          st.explicit_collections);
    CHECK(st.auto_collections > 0);
    CHECK(st.stress_collections > 0);
    CHECK(st.explicit_collections > 0);
    CHECK(st.max_pause_ms <= st.total_pause_ms);

    j_gc_set_stress(s, false);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    /* VM v3: interned name strings are permanent GC roots. */
    CHECK(stats_of(s).live_objects == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("auto_stress_mix: OK\n");
}

/* ================================================================== */
/* GC-T-D10 (bounded): statistics invariants under random operation     */
/* ================================================================== */

static void test_stats_invariants(void) {
    enum { STEPS = 10000, SLOTS = 64 };
    JState* s;
    JValue slots[SLOTS];
    size_t mark;
    uint64_t prev_collections = 0;
    uint64_t prev_auto = 0;
    uint64_t prev_stress = 0;
    uint64_t prev_explicit = 0;
    uint64_t prev_objects = 0;
    uint64_t prev_bytes = 0;
    uint64_t prev_total_pause = 0;
    size_t prev_peak_o = 0;
    size_t prev_peak_b = 0;
    uint32_t rng = 12345u;
    int step;
    bool stress_on = false;
    bool auto_on = true;
    int i;

    clear_gc_env();
    s = j_rt_new();
    CHECK(s != NULL);
    mark = j_root_mark(s);

    for (i = 0; i < SLOTS; ++i) {
        slots[i] = j_value_null();
        j_root_push(s, &slots[i]);
    }

    for (step = 0; step < STEPS; ++step) {
        int op;
        rng = rng * 1664525u + 1013904223u;
        op = (int)((rng >> 16) % 10u);
        switch (op) {
        case 0:
        case 1: {
            JValue v = j_array_new(s);
            slots[rng % SLOTS] = v;
            break;
        }
        case 2: {
            JValue v = j_value_null();
            CHECK(j_string_new(s, "inv", 3, &v) == JR_OK);
            slots[rng % SLOTS] = v;
            break;
        }
        case 3:
            j_gc_collect(s);
            break;
        case 4:
            stress_on = !stress_on;
            j_gc_set_stress(s, stress_on);
            break;
        case 5:
            auto_on = !auto_on;
            j_gc_set_auto(s, auto_on);
            break;
        case 6:
            j_gc_set_threshold(s, 1u + (rng >> 8) % 5000u);
            break;
        case 7:
            j_gc_set_byte_threshold(s, 1u + (rng >> 8) % 65536u);
            break;
        case 8:
            j_gc_account(s, (size_t)((rng >> 8) % 1024u));
            break;
        default:
            slots[rng % SLOTS] = j_value_null();
            break;
        }

        {
            JGcStats st = stats_of(s);
            CHECK(st.collections ==
                  st.auto_collections + st.stress_collections +
                  st.explicit_collections);
            CHECK(st.max_pause_ms <= st.total_pause_ms);
            CHECK(st.live_objects <= st.peak_live_objects);
            CHECK(st.live_bytes <= st.peak_live_bytes);
            CHECK(st.threshold_objects >= s->gc_min_objects);
            CHECK(st.threshold_bytes >= s->gc_min_bytes);
            CHECK(st.threshold_objects <= SIZE_MAX / 2);
            CHECK(st.threshold_bytes <= SIZE_MAX / 2);
            CHECK(st.auto_enabled == auto_on);
            CHECK(st.stress == stress_on);
            CHECK(st.collections >= prev_collections);
            CHECK(st.auto_collections >= prev_auto);
            CHECK(st.stress_collections >= prev_stress);
            CHECK(st.explicit_collections >= prev_explicit);
            CHECK(st.objects_allocated >= prev_objects);
            CHECK(st.bytes_allocated >= prev_bytes);
            CHECK(st.total_pause_ms >= prev_total_pause);
            CHECK(st.peak_live_objects >= prev_peak_o);
            CHECK(st.peak_live_bytes >= prev_peak_b);
            prev_collections = st.collections;
            prev_auto = st.auto_collections;
            prev_stress = st.stress_collections;
            prev_explicit = st.explicit_collections;
            prev_objects = st.objects_allocated;
            prev_bytes = st.bytes_allocated;
            prev_total_pause = st.total_pause_ms;
            prev_peak_o = st.peak_live_objects;
            prev_peak_b = st.peak_live_bytes;
        }
    }

    j_root_restore(s, mark);
    j_gc_set_stress(s, false);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("auto_stats_invariants: OK (steps=%d)\n", STEPS);
}

/* ================================================================== */
/* I-2.4 environment configuration (GC-C-1)                            */
/* ================================================================== */

static void expect_env_auto(const char* value, bool want_enabled) {
    JState* s;
    set_env("JADEER_GC_THRESHOLD", NULL);
    set_env("JADEER_GC_BYTES", NULL);
    set_env("JADEER_GC_DEBUG", NULL);
    set_env("JADEER_GC_DISABLE", value);
    s = j_rt_new();
    CHECK(s != NULL);
    CHECK(stats_of(s).auto_enabled == want_enabled);
    j_rt_free(s);
}

static void expect_env_threshold(const char* value, size_t want) {
    JState* s;
    set_env("JADEER_GC_DISABLE", NULL);
    set_env("JADEER_GC_BYTES", NULL);
    set_env("JADEER_GC_DEBUG", NULL);
    set_env("JADEER_GC_THRESHOLD", value);
    s = j_rt_new();
    CHECK(s != NULL);
    CHECK(stats_of(s).threshold_objects == want);
    CHECK(s->gc_min_objects == want);
    j_rt_free(s);
}

static void expect_env_bytes(const char* value, size_t want) {
    JState* s;
    set_env("JADEER_GC_DISABLE", NULL);
    set_env("JADEER_GC_THRESHOLD", NULL);
    set_env("JADEER_GC_DEBUG", NULL);
    set_env("JADEER_GC_BYTES", value);
    s = j_rt_new();
    CHECK(s != NULL);
    CHECK(stats_of(s).threshold_bytes == want);
    CHECK(s->gc_min_bytes == want);
    j_rt_free(s);
}

static void expect_env_debug(const char* value, bool want_debug) {
    JState* s;
    set_env("JADEER_GC_DISABLE", NULL);
    set_env("JADEER_GC_THRESHOLD", NULL);
    set_env("JADEER_GC_BYTES", NULL);
    set_env("JADEER_GC_DEBUG", value);
    s = j_rt_new();
    CHECK(s != NULL);
    CHECK(s->gc_debug_stats == want_debug);
    j_rt_free(s);
}

static void test_env_parsing(void) {
    JState* s;

    /* ---- JADEER_GC_DISABLE ---- */
    expect_env_auto("1", false);
    expect_env_auto("true", false);
    expect_env_auto("TRUE", false);
    expect_env_auto("True", false);
    expect_env_auto("on", false);
    expect_env_auto("ON", false);
    expect_env_auto("yes", false);
    expect_env_auto("YeS", false);
    expect_env_auto("0", true);
    expect_env_auto("no", true);
    expect_env_auto("", true);
    expect_env_auto("garbage", true);
    expect_env_auto(NULL, true); /* unset */

    /* ---- JADEER_GC_THRESHOLD ---- */
    expect_env_threshold("64", 64);
    expect_env_threshold("1", 1);
    expect_env_threshold("128k", 131072);
    expect_env_threshold("2M", 2097152);
    expect_env_threshold("1g", 1073741824);
    expect_env_threshold("1G", 1073741824);
    /* 0 / invalid / unset fall back to the default. */
    expect_env_threshold("0", J_GC_DEFAULT_MIN_THRESHOLD);
    expect_env_threshold("", J_GC_DEFAULT_MIN_THRESHOLD);
    expect_env_threshold("abc", J_GC_DEFAULT_MIN_THRESHOLD);
    expect_env_threshold("-5", J_GC_DEFAULT_MIN_THRESHOLD);
    expect_env_threshold("1.5", J_GC_DEFAULT_MIN_THRESHOLD);
    expect_env_threshold("12x", J_GC_DEFAULT_MIN_THRESHOLD);
    expect_env_threshold("64KB", J_GC_DEFAULT_MIN_THRESHOLD);
    expect_env_threshold("99999999999999999999999",
                         J_GC_DEFAULT_MIN_THRESHOLD); /* overflow */
    expect_env_threshold(NULL, J_GC_DEFAULT_MIN_THRESHOLD);

    /* ---- JADEER_GC_BYTES ---- */
    expect_env_bytes("65536", 65536);
    expect_env_bytes("256M", 268435456);
    expect_env_bytes("1G", 1073741824);
    expect_env_bytes("256m", 268435456);
    expect_env_bytes("abc", J_GC_DEFAULT_MIN_BYTES);
    expect_env_bytes("0", J_GC_DEFAULT_MIN_BYTES);
    expect_env_bytes(NULL, J_GC_DEFAULT_MIN_BYTES);

    /* ---- JADEER_GC_DEBUG ---- */
    expect_env_debug("1", true);
    expect_env_debug("stats", true);
    expect_env_debug("Stats", false);
    expect_env_debug("2", false);
    expect_env_debug("", false);
    expect_env_debug(NULL, false);

    /* ---- combined ---- */
    set_env("JADEER_GC_DISABLE", "YES");
    set_env("JADEER_GC_THRESHOLD", "4K");
    set_env("JADEER_GC_BYTES", "2M");
    set_env("JADEER_GC_DEBUG", "stats");
    s = j_rt_new();
    CHECK(s != NULL);
    CHECK(stats_of(s).auto_enabled == false);
    CHECK(stats_of(s).threshold_objects == 4096);
    CHECK(stats_of(s).threshold_bytes == 2097152);
    CHECK(s->gc_debug_stats == true);
    j_rt_free(s);

    clear_gc_env();
    printf("auto_env_parsing: OK\n");
}

/* ================================================================== */
/* I-2.5 re-entrancy guards: child-process modes                       */
/* ================================================================== */

/* Allocating inside a collection must abort (GC-F-3). */
static int child_alloc_during_collect(void) {
    JState* s = j_rt_new();
    if (s == NULL) return 2;
    s->gc_active = true; /* simulate re-entry into a running collection */
    gc_alloc_object(s, OBJ_ARRAY, sizeof(JArray)); /* must abort */
    return 0; /* not reached */
}

/* NULL-state aborts in the accounting/stats API (section 10.1 / GC-C-2). */
static int child_api_null(void) {
    JGcStats st;
    j_gc_account(NULL, 8); /* must abort */
    j_gc_stats(NULL, &st); /* must abort */
    return 0; /* not reached */
}

/* Prints the JADEER_GC_DEBUG statistics line at j_rt_free (GC-F-10). */
static int child_debug_line(void) {
    JState* s = j_rt_new();
    size_t mark;
    JValue a;
    if (s == NULL) return 2;
    mark = j_root_mark(s);
    a = j_array_new(s);
    j_root_push(s, &a);
    j_gc_collect(s);
    j_root_restore(s, mark);
    j_rt_free(s); /* prints one stats line to stderr */
    return 0;
}

static void run_expect_abort(const char* self, const char* mode) {
    char cmd[1024];
    int rc;
#if defined(_MSC_VER)
    snprintf(cmd, sizeof cmd, "\"\"%s\" %s > NUL 2>&1\"", self, mode);
#else
    snprintf(cmd, sizeof cmd, "\"%s\" %s > /dev/null 2>&1", self, mode);
#endif
    rc = system(cmd);
    if (rc == 0) {
        fprintf(stderr, "child mode %s unexpectedly succeeded\n", mode);
        exit(1);
    }
}

static void run_expect_debug_line(const char* self) {
    FILE* pipe;
    char cmd[1024];
    static char out[16384];
    size_t len = 0;
    /* The frozen field order of the GC-C-1 debug line. */
    static const char* const tokens[] = {
        "jadeer_rt: gc collections=", " auto=", " stress=", " explicit=",
        " objects=", " bytes=", " live=", " live_bytes=", " peak_live=",
        " peak_live_bytes=", " threshold=", " threshold_bytes=",
        " max_pause_ms=", " total_pause_ms="
    };
    /* Expected values for the deterministic fields (the child performs one
     * explicit collection over one rooted array).  The two pause fields are
     * clock-dependent and checked relationally. */
    static const unsigned long long want_values[] = {
        1u, 0u, 0u, 1u, 1u, (unsigned long long)sizeof(JArray), 1u,
        (unsigned long long)sizeof(JArray), 1u,
        (unsigned long long)sizeof(JArray),
        (unsigned long long)J_GC_DEFAULT_MIN_THRESHOLD,
        (unsigned long long)J_GC_DEFAULT_MIN_BYTES
    };
    const char* cursor;
    char* line_start;
    char* nl;
    unsigned long long max_pause = 0;
    unsigned long long total_pause = 1;
    size_t i;

    /* Pin the child's configuration: clear any preset JADEER_GC_* (e.g.
     * when ctest runs the suite in the aggressive configuration) so the
     * default floors are asserted, then enable the debug line. */
    clear_gc_env();
    set_env("JADEER_GC_DEBUG", "1");
    snprintf(cmd, sizeof cmd, "\"\"%s\" --gc-debug-line 2>&1\"", self);
#if defined(_MSC_VER)
    pipe = _popen(cmd, "r");
#else
    pipe = popen(cmd, "r");
#endif
    CHECK(pipe != NULL);
    while (len < sizeof(out) - 1) {
        size_t n = fread(out + len, 1, sizeof(out) - 1 - len, pipe);
        if (n == 0) break;
        len += n;
    }
    out[len] = '\0';
#if defined(_MSC_VER)
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    set_env("JADEER_GC_DEBUG", NULL);

    /* Exactly one stats line, LF terminated. */
    line_start = strstr(out, "jadeer_rt: gc collections=");
    CHECK(line_start != NULL);
    CHECK(strstr(line_start + 1, "jadeer_rt: gc collections=") == NULL);
    nl = strchr(line_start, '\n');
    CHECK(nl != NULL);

    /* Field names in the frozen order with the expected values. */
    cursor = line_start;
    for (i = 0; i < sizeof(tokens) / sizeof(tokens[0]); ++i) {
        char* hit = strstr(cursor, tokens[i]);
        char* endp;
        unsigned long long value;
        CHECK(hit != NULL);
        if (i > 0) {
            /* Every token stays on the same line (one line per JState). */
            CHECK((size_t)(hit - line_start) < (size_t)(nl - line_start));
        }
        value = strtoull(hit + strlen(tokens[i]), &endp, 10);
        CHECK(endp != hit + strlen(tokens[i]));
        if (i == 12) {
            max_pause = value;
        } else if (i == 13) {
            total_pause = value;
        } else {
            CHECK(value == want_values[i]);
        }
        cursor = hit + strlen(tokens[i]);
    }
    /* GC-C-2.3 invariant on the printed fields. */
    CHECK(max_pause <= total_pause);

    /* VM v3 profiling (Phase 0, contract section 13.1): the line continues
     * with freed=, reuse=hits/misses, mark_us=, sweep_us=, buckets=b0..b4,
     * interned= and ends right after interned's value (LF). */
    {
        char* endp;
        const char* p = cursor;
        unsigned long long freed, hits, misses, mark_us, sweep_us;
        unsigned long long bk[5];
        unsigned long long interned;
        int k;

        (void)strtoull(p, &endp, 10); /* total_pause_ms value (already read) */
        CHECK(endp != p);
        p = endp;
        CHECK(strncmp(p, " freed=", 7) == 0);
        p += 7;
        freed = strtoull(p, &endp, 10);
        CHECK(endp != p);
        p = endp;
        CHECK(strncmp(p, " reuse=", 7) == 0);
        p += 7;
        hits = strtoull(p, &endp, 10);
        CHECK(endp != p);
        p = endp;
        CHECK(*p == '/');
        p++;
        misses = strtoull(p, &endp, 10);
        CHECK(endp != p);
        p = endp;
        CHECK(strncmp(p, " mark_us=", 9) == 0);
        p += 9;
        mark_us = strtoull(p, &endp, 10);
        CHECK(endp != p);
        p = endp;
        CHECK(strncmp(p, " sweep_us=", 10) == 0);
        p += 10;
        sweep_us = strtoull(p, &endp, 10);
        CHECK(endp != p);
        p = endp;
        CHECK(strncmp(p, " buckets=", 9) == 0);
        p += 9;
        for (k = 0; k < 5; ++k) {
            bk[k] = strtoull(p, &endp, 10);
            CHECK(endp != p);
            p = endp;
            if (k < 4) {
                CHECK(*p == ',');
                p++;
            }
        }
        CHECK(strncmp(p, " interned=", 10) == 0);
        p += 10;
        interned = strtoull(p, &endp, 10);
        CHECK(endp != p);
        p = endp;
        CHECK(*p == '\n');
        CHECK(p == nl);

        /* One rooted array survives one explicit collection. */
        CHECK(freed == 0u);
        CHECK(hits == 0u && misses == 1u); /* first allocation: no parked node */
        CHECK(bk[0] + bk[1] + bk[2] + bk[3] + bk[4] == 1u);
        CHECK(interned == 0u); /* no intern table before Commit A */
        (void)mark_us;
        (void)sweep_us;
    }
}

/* ================================================================== */

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI. */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc >= 2 && strcmp(argv[1], "--gc-alloc-during-collect") == 0) {
        return child_alloc_during_collect();
    }
    if (argc >= 2 && strcmp(argv[1], "--gc-api-null") == 0) {
        return child_api_null();
    }
    if (argc >= 2 && strcmp(argv[1], "--gc-debug-line") == 0) {
        return child_debug_line();
    }
    if (argc < 2) {
        /* Parent: run the suite plus the child-process guard checks. */
        CHECK(argv[0] != NULL);
        run_expect_abort(argv[0], "--gc-alloc-during-collect");
        run_expect_abort(argv[0], "--gc-api-null");
        run_expect_debug_line(argv[0]);
        printf("auto_reentrancy_guards: OK\n");
    }

    test_default_state();
    test_auto_policy_interval();
    test_byte_accounting();
    test_auto_disable_keep_counters();
    test_reuse_roundtrip();
    test_deep_chain();
    test_stress_auto_mix();
    test_stats_invariants();
    test_env_parsing();

    clear_gc_env();
    printf("all auto GC tests passed\n");
    return 0;
}
