#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* JDict: insertion-ordered hash dictionary with a dense entry array and an
 * open-addressing index of power-of-two size (linear probing). */

#define DICT_INITIAL_INDEX_CAP 8u

static JDict* dict_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_DICT || v.as.ptr == NULL) {
        abort();
    }
    return (JDict*)v.as.ptr;
}

/* Fill the index of d from the active entries, reusing its current buffer. */
static void dict_rebuild_index(JDict* d) {
    for (size_t i = 0; i < d->index_cap; ++i) {
        d->index[i] = SIZE_MAX;
    }
    size_t mask = d->index_cap - 1;
    for (size_t i = 0; i < d->len; ++i) {
        size_t slot = (size_t)(d->entries[i].hash & (uint64_t)mask);
        while (d->index[slot] != SIZE_MAX) {
            slot = (slot + 1) & mask;
        }
        d->index[slot] = i;
    }
}

/* Replace the index with a fresh table of new_cap buckets and rehash. */
static void dict_rehash(JState* s, JDict* d, size_t new_cap) {
    size_t* new_index = (size_t*)malloc(new_cap * sizeof(size_t));
    if (new_index == NULL) {
        j_rt_oom();
    }
    /* Byte accounting (contract section 4.3 / appendix B): the whole new
     * table; the replaced table is not deducted (monotonic accounting). */
    j_gc_account(s, new_cap * sizeof(size_t));
    size_t* old_index = d->index;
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
        size_t idx = d->index[slot];
        if (idx == SIZE_MAX) {
            return false;
        }
        const JDictEntry* e = &d->entries[idx];
        if (e->hash == hash && j_value_equal(s, e->key, key)) {
            *out_index = idx;
            return true;
        }
        slot = (slot + 1) & mask;
    }
}

static void dict_grow_entries(JState* s, JDict* d) {
    size_t new_cap;
    size_t old_cap = d->cap;
    if (d->cap == 0) {
        new_cap = 4;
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
    if (d->index_cap > SIZE_MAX / 2) {
        j_rt_oom();
        return;
    }
    size_t new_cap = d->index_cap * 2;
    if (new_cap > SIZE_MAX / sizeof(size_t)) {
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
    d->index = (size_t*)malloc(DICT_INITIAL_INDEX_CAP * sizeof(size_t));
    if (d->index == NULL) {
        j_rt_oom();
    }
    j_gc_account(s, DICT_INITIAL_INDEX_CAP * sizeof(size_t));
    for (size_t i = 0; i < DICT_INITIAL_INDEX_CAP; ++i) {
        d->index[i] = SIZE_MAX;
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
    if (d->len + 1 > (d->index_cap / 4) * 3) {
        dict_grow_index(s, d);
    }

    size_t mask = d->index_cap - 1;
    size_t slot = (size_t)(hash & (uint64_t)mask);
    while (d->index[slot] != SIZE_MAX) {
        slot = (slot + 1) & mask;
    }

    size_t new_idx = d->len;
    d->entries[new_idx].key = key;
    d->entries[new_idx].value = value;
    d->entries[new_idx].hash = hash;
    d->index[slot] = new_idx;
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

    /* Compact the dense entry array to preserve insertion order, then rebuild
     * the probe index from scratch so all chains stay correct. */
    if (idx + 1 < d->len) {
        memmove(&d->entries[idx], &d->entries[idx + 1],
                (d->len - idx - 1) * sizeof(JDictEntry));
    }
    d->len--;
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
        d->index[i] = SIZE_MAX;
    }
}
