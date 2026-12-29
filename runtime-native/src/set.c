#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* JSet: insertion-ordered hash set. Same hashing, probing, growth and
 * compaction rules as JDict (contract sections 4.3 / 5.2). */

#define SET_INITIAL_INDEX_CAP 8u

static JSet* set_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_SET || v.as.ptr == NULL) {
        abort();
    }
    return (JSet*)v.as.ptr;
}

static void set_rebuild_index(JSet* set) {
    for (size_t i = 0; i < set->index_cap; ++i) {
        set->index[i] = J_INDEX_EMPTY;
    }
    size_t mask = set->index_cap - 1;
    for (size_t i = 0; i < set->len; ++i) {
        size_t slot = (size_t)(set->entries[i].hash & (uint64_t)mask);
        while (set->index[slot] != J_INDEX_EMPTY) {
            slot = (slot + 1) & mask;
        }
        set->index[slot] = (uint32_t)i;
    }
}

static void set_rehash(JState* s, JSet* set, size_t new_cap) {
    uint32_t* new_index = (uint32_t*)malloc(new_cap * sizeof(uint32_t));
    if (new_index == NULL) {
        j_rt_oom();
    }
    /* Byte accounting (contract section 4.3 / appendix B): the whole new
     * table; the replaced table is not deducted (monotonic accounting). */
    j_gc_account(s, new_cap * sizeof(uint32_t));
    uint32_t* old_index = set->index;
    set->index = new_index;
    set->index_cap = new_cap;
    set_rebuild_index(set);
    free(old_index);
}

static bool set_lookup(const JSet* set, JState* s, uint64_t hash, JValue key,
                       size_t* out_index) {
    size_t mask = set->index_cap - 1;
    size_t slot = (size_t)(hash & (uint64_t)mask);
    for (;;) {
        uint32_t idx = set->index[slot];
        if (idx == J_INDEX_EMPTY) {
            return false;
        }
        const JSetEntry* e = &set->entries[idx];
        if (e->hash == hash && j_value_equal(s, e->key, key)) {
            *out_index = (size_t)idx;
            return true;
        }
        slot = (slot + 1) & mask;
    }
}

static void set_grow_entries(JState* s, JSet* set) {
    size_t new_cap;
    size_t old_cap = set->cap;
    if (set->cap == 0) {
        new_cap = 4;
    } else if (set->cap <= SIZE_MAX / 2) {
        new_cap = set->cap * 2;
    } else {
        j_rt_oom();
        return;
    }
    if (new_cap > SIZE_MAX / sizeof(JSetEntry)) {
        j_rt_oom();
        return;
    }
    JSetEntry* grown =
        (JSetEntry*)realloc(set->entries, new_cap * sizeof(JSetEntry));
    if (grown == NULL) {
        j_rt_oom();
        return;
    }
    set->entries = grown;
    set->cap = new_cap;
    /* Byte accounting (contract section 4.3 / appendix B): growth only. */
    j_gc_account(s, (new_cap - old_cap) * sizeof(JSetEntry));
}

static void set_grow_index(JState* s, JSet* set) {
    /* D1: u32 bucket slots with the J_INDEX_EMPTY sentinel; cap 2^31. */
    if (set->index_cap > (size_t)UINT32_MAX / 2) {
        j_rt_oom();
        return;
    }
    size_t new_cap = set->index_cap * 2;
    if (new_cap > SIZE_MAX / sizeof(uint32_t)) {
        j_rt_oom();
        return;
    }
    set_rehash(s, set, new_cap);
}

JValue j_set_new(JState* s) {
    if (s == NULL) {
        abort();
    }
    JSet* set = (JSet*)gc_alloc_object(s, OBJ_SET, sizeof(JSet));
    set->len = 0;
    set->cap = 0;
    set->entries = NULL;
    set->index_cap = SET_INITIAL_INDEX_CAP;
    set->index = (uint32_t*)malloc(SET_INITIAL_INDEX_CAP * sizeof(uint32_t));
    if (set->index == NULL) {
        j_rt_oom();
    }
    j_gc_account(s, SET_INITIAL_INDEX_CAP * sizeof(uint32_t));
    for (size_t i = 0; i < SET_INITIAL_INDEX_CAP; ++i) {
        set->index[i] = J_INDEX_EMPTY;
    }

    JValue v;
    v.tag = JV_SET;
    v.as.ptr = set;
    return v;
}

JResult j_set_add(JState* s, JValue setv, JValue key, bool* inserted) {
    JSet* set = set_check(s, setv);
    uint64_t hash = 0;
    if (!j_value_hash(s, key, &hash)) {
        return JR_ERR_UNHASHABLE;
    }

    size_t idx = 0;
    if (set_lookup(set, s, hash, key, &idx)) {
        /* Already present: the set is left completely unchanged. */
        if (inserted != NULL) {
            *inserted = false;
        }
        return JR_OK;
    }

    if (set->len == set->cap) {
        set_grow_entries(s, set);
    }
    if (set->len >= (size_t)UINT32_MAX) {
        /* Unreachable through the 3/4 load rule (index_cap <= 2^31). */
        j_rt_oom();
        return JR_ERR_RANGE;
    }
    if (set->len + 1 > (set->index_cap / 4) * 3) {
        set_grow_index(s, set);
    }

    size_t mask = set->index_cap - 1;
    size_t slot = (size_t)(hash & (uint64_t)mask);
    while (set->index[slot] != J_INDEX_EMPTY) {
        slot = (slot + 1) & mask;
    }

    size_t new_idx = set->len;
    set->entries[new_idx].key = key;
    set->entries[new_idx].hash = hash;
    set->index[slot] = (uint32_t)new_idx;
    set->len = new_idx + 1;
    if (inserted != NULL) {
        *inserted = true;
    }
    return JR_OK;
}

JResult j_set_remove(JState* s, JValue setv, JValue key, bool* removed) {
    JSet* set = set_check(s, setv);
    uint64_t hash = 0;
    if (!j_value_hash(s, key, &hash)) {
        return JR_ERR_UNHASHABLE;
    }

    size_t idx = 0;
    if (!set_lookup(set, s, hash, key, &idx)) {
        if (removed != NULL) {
            *removed = false;
        }
        return JR_OK;
    }

    if (idx + 1 < set->len) {
        memmove(&set->entries[idx], &set->entries[idx + 1],
                (set->len - idx - 1) * sizeof(JSetEntry));
    }
    set->len--;
    /* Restore the full probe-index rebuild after compacting the dense entry
     * array (t9 repair, review finding B1).  The u32 index, J_INDEX_EMPTY,
     * the cached-hash lookup and the insertion order all stay; only the
     * delete-time index maintenance goes back to clear-and-reprobe, which is
     * measurably faster than the former single-pass + backward-shift repair
     * on delete-heavy workloads (Collections lru_cache 4047 -> 1718 ms,
     * sparse_set 2797 -> 1438 ms; see docs/JADEER_VM_V3_T9_REPAIR_REPORT). */
    set_rebuild_index(set);
    if (removed != NULL) {
        *removed = true;
    }
    return JR_OK;
}

JResult j_set_contains(JState* s, JValue setv, JValue key, bool* found) {
    JSet* set = set_check(s, setv);
    uint64_t hash = 0;
    if (!j_value_hash(s, key, &hash)) {
        return JR_ERR_UNHASHABLE;
    }
    size_t idx = 0;
    if (found != NULL) {
        *found = set_lookup(set, s, hash, key, &idx);
    }
    return JR_OK;
}

size_t j_set_len(JState* s, JValue setv) {
    return set_check(s, setv)->len;
}

void j_set_clear(JState* s, JValue setv) {
    JSet* set = set_check(s, setv);
    set->len = 0;
    for (size_t i = 0; i < set->index_cap; ++i) {
        set->index[i] = J_INDEX_EMPTY;
    }
}

JValue j_set_items(JState* s, JValue setv) {
    JSet* set = set_check(s, setv);
    if (set->len > SIZE_MAX / sizeof(JValue)) {
        j_rt_oom();
    }

    /* Keep the source set alive across the allocation in j_array_new. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &setv);

    JValue result = j_array_new(s);
    if (set->len > 0) {
        JArray* arr = (JArray*)result.as.ptr;
        JValue* items = (JValue*)malloc(set->len * sizeof(JValue));
        if (items == NULL) {
            j_rt_oom();
        }
        j_gc_account(s, set->len * sizeof(JValue));
        for (size_t i = 0; i < set->len; ++i) {
            items[i] = set->entries[i].key;
        }
        arr->items = items;
        arr->len = set->len;
        arr->cap = set->len;
    }

    j_root_restore(s, mark);
    return result;
}
