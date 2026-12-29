#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* VM v3 name interning table (contract section 8.2).
 *
 * The table only holds already-created JString objects; inserting a string
 * allocates table storage with malloc/calloc but never a GC object.  The
 * table is part of the GC root set (gc.c marks every slot), so a canonical
 * string cannot be collected while it is interned.  Lookup compares content
 * (j_string_equal) and only falls back to that on a hash-bucket candidate;
 * the cached hash makes the common non-match cheap. */

static size_t intern_hash(JState* s, const JString* str) {
    JValue v;
    uint64_t h;
    v.tag = JV_STRING;
    v.as.ptr = (void*)str;
    h = j_string_hash(s, v);
    return (size_t)(h ^ (h >> 32));
}

static void intern_grow(JState* s, size_t new_cap) {
    JInternTable* t = &s->intern;
    JString** slots = (JString**)calloc(new_cap, sizeof(JString*));
    if (slots == NULL) j_rt_oom();
    for (size_t i = 0; i < t->cap; ++i) {
        JString* str = t->slots[i];
        if (str == NULL) continue;
        {
            size_t mask = new_cap - 1;
            size_t slot = intern_hash(s, str) & mask;
            while (slots[slot] != NULL) {
                slot = (slot + 1) & mask;
            }
            slots[slot] = str;
        }
    }
    free(t->slots);
    t->slots = slots;
    t->cap = new_cap;
}

JString* j_intern_string(JState* s, JString* str) {
    JInternTable* t;
    size_t mask;
    size_t slot;
    if (s == NULL || str == NULL) abort();
    if (s->intern_disabled) return str;
    t = &s->intern;
    if (t->cap == 0 || (t->len + 1) * 2 > t->cap) {
        size_t new_cap = (t->cap == 0) ? 16u : t->cap * 2u;
        while ((t->len + 1) * 2 > new_cap) new_cap *= 2u;
        intern_grow(s, new_cap);
    }
    mask = t->cap - 1;
    slot = intern_hash(s, str) & mask;
    for (;;) {
        JString* cur = t->slots[slot];
        if (cur == NULL) {
            t->slots[slot] = str;
            t->len++;
            return str;
        }
        if (cur == str) return cur;
        {
            JValue a;
            JValue b;
            a.tag = JV_STRING;
            a.as.ptr = cur;
            b.tag = JV_STRING;
            b.as.ptr = str;
            if (j_string_equal(s, a, b)) return cur;
        }
        slot = (slot + 1) & mask;
    }
}

void j_intern_release(JState* s) {
    if (s == NULL) abort();
    free(s->intern.slots);
    s->intern.slots = NULL;
    s->intern.cap = 0;
    s->intern.len = 0;
}
