#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* JTuple: immutable fixed-length sequence stored in one allocation. */

static JTuple* tuple_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_TUPLE || v.as.ptr == NULL) {
        abort();
    }
    return (JTuple*)v.as.ptr;
}

JValue j_tuple_new(JState* s, const JValue* items, size_t n) {
    if (s == NULL) {
        abort();
    }
    if (items == NULL && n > 0) {
        abort();
    }
    if (n > (SIZE_MAX - sizeof(JTuple)) / sizeof(JValue)) {
        j_rt_oom();
    }

    /* The caller's items buffer is not a GC root. Root every incoming slot
     * for the duration of the allocation so a stress collection cannot
     * reclaim children that are about to become tuple elements. */
    size_t mark = j_root_mark(s);
    for (size_t i = 0; i < n; ++i) {
        j_root_push(s, (JValue*)&items[i]);
    }

    size_t bytes = sizeof(JTuple) + n * sizeof(JValue);
    JTuple* t = (JTuple*)gc_alloc_object(s, OBJ_TUPLE, bytes);
    t->len = n;
    if (n > 0) {
        memcpy(t->items, items, n * sizeof(JValue));
    }

    j_root_restore(s, mark);

    JValue v;
    v.tag = JV_TUPLE;
    v.as.ptr = t;
    return v;
}

size_t j_tuple_len(JState* s, JValue tuple) {
    return tuple_check(s, tuple)->len;
}

JValue j_tuple_get(JState* s, JValue tuple, size_t i) {
    JTuple* t = tuple_check(s, tuple);
    if (i >= t->len) {
        abort();
    }
    return t->items[i];
}
