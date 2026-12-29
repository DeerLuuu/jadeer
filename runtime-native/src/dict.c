#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* JDict: insertion-ordered hash dictionary with a dense entry array and an
 * open-addressing index of power-of-two size (linear probing). */

/* t11: the initial index table starts at 4 buckets (32 B) instead of 8
 * (64 B).  Small churn dictionaries (the hot allocation in
 * container-heavy loops) grow 4 -> 8 -> ... on the 3/4 fill rule, so the
 * per-GC-cycle allocation window shrinks accordingly (t1 §8.3 peak WS);
 * larger dictionaries pay one extra doubling at most. */
#define DICT_INITIAL_INDEX_CAP 4u

static JDict* dict_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_DICT || v.as.ptr == NULL) {
        abort();
    }
    return (JDict*)v.as.ptr;
}

/* Fill the index of d from the active entries, reusing its current buffer. */
static void dict_rebuild_index(JDict* d) {
    for (size_t i = 0; i < d->index_cap; ++i) {
        d->index[i] = J_INDEX_EMPTY;
    }
    size_t mask = d->index_cap - 1;
    for (size_t i = 0; i < d->len; ++i) {
        size_t slot = (size_t)(d->entries[i].hash & (uint64_t)mask);
        while (d->index[slot] != J_INDEX_EMPTY) {
            slot = (slot + 1) & mask;
        }
        d->index[slot] = (uint32_t)i;
    }
}

/* Replace the index with a fresh table of new_cap buckets and rehash. */
static void dict_rehash(JState* s, JDict* d, size_t new_cap) {
    uint32_t* new_index = (uint32_t*)malloc(new_cap * sizeof(uint32_t));
    if (new_index == NULL) {
        j_rt_oom();
    }
    /* Byte accounting (contract section 4.3 / appendix B): the whole new
     * table; the replaced table is not deducted (monotonic accounting). */
    j_gc_account(s, new_cap * sizeof(uint32_t));
    uint32_t* old_index = d->index;
    d->index = new_index;
    d->index_cap = new_cap;
    dict_rebuild_index(d);
    free(old_index);
}

/* Probe for an entry whose cached hash and key match. Returns true and the
 * entries index on success. */
static bool dict_lookup(const JDict* d, JState* s, uint64_t hash, JValue key,
                        size_t* out_index) {
    size_t mask = d->index_cap - 1;
    size_t slot = (size_t)(hash & (uint64_t)mask);
    for (;;) {
        uint32_t idx = d->index[slot];
        if (idx == J_INDEX_EMPTY) {
            return false;
        }
        const JDictEntry* e = &d->entries[idx];
        if (e->hash == hash && j_value_equal(s, e->key, key)) {
            *out_index = (size_t)idx;
            return true;
        }
        slot = (slot + 1) & mask;
    }
}

static void dict_grow_entries(JState* s, JDict* d) {
    size_t new_cap;
    size_t old_cap = d->cap;
    if (d->cap == 0) {
        /* t11: first entries growth allocates one slot (32 B) instead of
         * four (128 B); larger capacities come from doubling (same
         * rationale as the array first-growth policy in array.c). */
        new_cap = 1;
    } else if (d->cap <= SIZE_MAX / 2) {
        new_cap = d->cap * 2;
    } else {
        j_rt_oom();
        return;
    }
    if (new_cap > SIZE_MAX / sizeof(JDictEntry)) {
        j_rt_oom();
        return;
    }
    JDictEntry* grown =
        (JDictEntry*)realloc(d->entries, new_cap * sizeof(JDictEntry));
    if (grown == NULL) {
        j_rt_oom();
        return;
    }
    d->entries = grown;
    d->cap = new_cap;
    /* Byte accounting (contract section 4.3 / appendix B): growth only. */
    j_gc_account(s, (new_cap - old_cap) * sizeof(JDictEntry));
}

static void dict_grow_index(JState* s, JDict* d) {
    /* D1: the sentinel is UINT32_MAX and bucket slots are uint32_t, so the
     * bucket count may grow up to 2^31 (a 2^32-bucket table would only be
     * reachable at 16 GiB and is refused with j_rt_oom). */
    if (d->index_cap > (size_t)UINT32_MAX / 2) {
        j_rt_oom();
        return;
    }
    size_t new_cap = d->index_cap * 2;
    if (new_cap > SIZE_MAX / sizeof(uint32_t)) {
        j_rt_oom();
        return;
    }
    dict_rehash(s, d, new_cap);
}

JValue j_dict_new(JState* s) {
    if (s == NULL) {
        abort();
    }
    JDict* d = (JDict*)gc_alloc_object(s, OBJ_DICT, sizeof(JDict));
    d->len = 0;
    d->cap = 0;
    d->entries = NULL;
    d->index_cap = DICT_INITIAL_INDEX_CAP;
    d->index = (uint32_t*)malloc(DICT_INITIAL_INDEX_CAP * sizeof(uint32_t));
    if (d->index == NULL) {
        j_rt_oom();
    }
    j_gc_account(s, DICT_INITIAL_INDEX_CAP * sizeof(uint32_t));
    for (size_t i = 0; i < DICT_INITIAL_INDEX_CAP; ++i) {
        d->index[i] = J_INDEX_EMPTY;
    }

    JValue v;
    v.tag = JV_DICT;
    v.as.ptr = d;
    return v;
}

JResult j_dict_put(JState* s, JValue dict, JValue key, JValue value,
                   bool* inserted) {
    JDict* d = dict_check(s, dict);
    uint64_t hash = 0;
    if (!j_value_hash(s, key, &hash)) {
        return JR_ERR_UNHASHABLE;
    }

    size_t idx = 0;
    if (dict_lookup(d, s, hash, key, &idx)) {
        /* Duplicate key: update the value in place, keeping insertion order. */
        d->entries[idx].value = value;
        if (inserted != NULL) {
            *inserted = false;
        }
        return JR_OK;
    }

    if (d->len == d->cap) {
        dict_grow_entries(s, d);
    }
    if (d->len >= (size_t)UINT32_MAX) {
        /* Unreachable through the 3/4 load rule (index_cap <= 2^31). */
        j_rt_oom();
        return JR_ERR_RANGE;
    }
    if (d->len + 1 > (d->index_cap / 4) * 3) {
        dict_grow_index(s, d);
    }

    size_t mask = d->index_cap - 1;
    size_t slot = (size_t)(hash & (uint64_t)mask);
    while (d->index[slot] != J_INDEX_EMPTY) {
        slot = (slot + 1) & mask;
    }

    size_t new_idx = d->len;
    d->entries[new_idx].key = key;
    d->entries[new_idx].value = value;
    d->entries[new_idx].hash = hash;
    d->index[slot] = (uint32_t)new_idx;
    d->len = new_idx + 1;
    if (inserted != NULL) {
        *inserted = true;
    }
    return JR_OK;
}

JResult j_dict_get(JState* s, JValue dict, JValue key, JValue* out,
                   bool* found) {
    JDict* d = dict_check(s, dict);
    uint64_t hash = 0;
    if (!j_value_hash(s, key, &hash)) {
        return JR_ERR_UNHASHABLE;
    }

    size_t idx = 0;
    if (dict_lookup(d, s, hash, key, &idx)) {
        if (out != NULL) {
            *out = d->entries[idx].value;
        }
        if (found != NULL) {
            *found = true;
        }
    } else if (found != NULL) {
        *found = false;
    }
    return JR_OK;
}

JResult j_dict_remove(JState* s, JValue dict, JValue key, bool* removed) {
    JDict* d = dict_check(s, dict);
    uint64_t hash = 0;
    if (!j_value_hash(s, key, &hash)) {
        return JR_ERR_UNHASHABLE;
    }

    size_t idx = 0;
    if (!dict_lookup(d, s, hash, key, &idx)) {
        if (removed != NULL) {
            *removed = false;
        }
        return JR_OK;
    }

    /* Compact the dense entry array to preserve insertion order. */
    if (idx + 1 < d->len) {
        memmove(&d->entries[idx], &d->entries[idx + 1],
                (d->len - idx - 1) * sizeof(JDictEntry));
    }
    d->len--;
    /* Restore the full probe-index rebuild after compacting the dense entry
     * array (t9 repair, review finding B1).  The u32 index, J_INDEX_EMPTY,
     * the cached-hash lookup and the insertion order all stay; only the
     * delete-time index maintenance goes back to clear-and-reprobe, which is
     * measurably faster than the former single-pass + backward-shift repair
     * on delete-heavy workloads (Collections lru_cache 4047 -> 1718 ms,
     * sparse_set 2797 -> 1438 ms; see docs/JADEER_VM_V3_T9_REPAIR_REPORT). */
    dict_rebuild_index(d);
    if (removed != NULL) {
        *removed = true;
    }
    return JR_OK;
}

JResult j_dict_contains(JState* s, JValue dict, JValue key, bool* found) {
    JDict* d = dict_check(s, dict);
    uint64_t hash = 0;
    if (!j_value_hash(s, key, &hash)) {
        return JR_ERR_UNHASHABLE;
    }
    size_t idx = 0;
    if (found != NULL) {
        *found = dict_lookup(d, s, hash, key, &idx);
    }
    return JR_OK;
}

static JValue dict_snapshot(JState* s, JValue dict, bool want_keys) {
    JDict* d = dict_check(s, dict);
    if (d->len > SIZE_MAX / sizeof(JValue)) {
        j_rt_oom();
    }

    /* Keep the source container alive across the allocation in j_array_new
     * even when the caller has not rooted it. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &dict);

    JValue result = j_array_new(s);
    if (d->len > 0) {
        JArray* arr = (JArray*)result.as.ptr;
        JValue* items = (JValue*)malloc(d->len * sizeof(JValue));
        if (items == NULL) {
            j_rt_oom();
        }
        j_gc_account(s, d->len * sizeof(JValue));
        for (size_t i = 0; i < d->len; ++i) {
            items[i] = want_keys ? d->entries[i].key : d->entries[i].value;
        }
        arr->items = items;
        arr->len = d->len;
        arr->cap = d->len;
    }

    j_root_restore(s, mark);
    return result;
}

JValue j_dict_keys(JState* s, JValue dict) {
    return dict_snapshot(s, dict, true);
}

JValue j_dict_values(JState* s, JValue dict) {
    return dict_snapshot(s, dict, false);
}

size_t j_dict_len(JState* s, JValue dict) {
    return dict_check(s, dict)->len;
}

void j_dict_clear(JState* s, JValue dict) {
    JDict* d = dict_check(s, dict);
    d->len = 0;
    for (size_t i = 0; i < d->index_cap; ++i) {
        d->index[i] = J_INDEX_EMPTY;
    }
}

/* ====================================================================== */
/* t7: Dictionary method helpers (contract section 10.3)                  */
/* Append-only; the existing public API, layout and semantics above are   */
/* untouched.  Both helpers read the other dictionary in its insertion    */
/* order and never allocate GC objects while iterating.                   */
/* ====================================================================== */

JResult j_dict_merge(JState* s, JValue dict, JValue other, bool overwrite) {
    JDict* src;
    size_t i;
    if (s == NULL || dict.tag != JV_DICT || dict.as.ptr == NULL ||
        other.tag != JV_DICT || other.as.ptr == NULL) {
        return JR_ERR_BAD_TAG;
    }
    src = (JDict*)other.as.ptr;
    for (i = 0; i < src->len; ++i) {
        JValue key = src->entries[i].key;
        JValue value = src->entries[i].value;
        bool exists = false;
        JResult rc = j_dict_contains(s, dict, key, &exists);
        if (rc != JR_OK) return rc;
        if (exists && !overwrite) continue;
        /* An absent key is appended at the end of self; an existing key is
         * overwritten in place (its position in self is unchanged).  With
         * other == self every key exists, so neither call can reallocate or
         * change the iteration bounds of src. */
        rc = j_dict_put(s, dict, key, value, NULL);
        if (rc != JR_OK) return rc;
    }
    return JR_OK;
}

JValue j_dict_clone(JState* s, JValue dict) {
    JDict* src = dict_check(s, dict);
    size_t mark = j_root_mark(s);
    JValue result;
    size_t i;
    j_root_push(s, &dict);
    result = j_dict_new(s);
    j_root_push(s, &result);
    for (i = 0; i < src->len; ++i) {
        JResult rc = j_dict_put(s, result, src->entries[i].key,
                                src->entries[i].value, NULL);
        if (rc != JR_OK) {
            /* Keys of a live dictionary are already hashable; this would be
             * an internal invariant violation. */
            abort();
        }
    }
    j_root_restore(s, mark);
    return result;
}
