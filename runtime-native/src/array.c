#include "runtime_internal.h"
#include <stdlib.h>
#include <string.h>

JValue j_array_new(JState* s) {
    if (s == NULL) {
        abort();
    }
    JArray* arr = (JArray*)gc_alloc_object(s, OBJ_ARRAY, sizeof(JArray));

    arr->len = 0;
    arr->cap = 0;
    arr->items = NULL;

    JValue v;
    v.tag = JV_ARRAY;
    v.as.ptr = arr;
    return v;
}

void j_array_push(JState* s, JValue array, JValue value) {
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        abort();
    }
    JArray* arr = (JArray*)array.as.ptr;

    if (arr->len == arr->cap) {
        size_t old_cap = arr->cap;
        size_t new_cap;
        if (arr->cap == 0) {
            new_cap = 4;
        } else if (arr->cap <= (SIZE_MAX / sizeof(JValue)) / 2) {
            new_cap = arr->cap * 2;
        } else {
            j_rt_oom();
            return;
        }
        JValue* new_items =
            (JValue*)realloc(arr->items, new_cap * sizeof(JValue));
        if (new_items == NULL) {
            j_rt_oom();
        }
        arr->items = new_items;
        arr->cap = new_cap;
        /* Byte accounting (contract section 4.3 / appendix B): the growth
         * of the persistent items buffer.  j_gc_account never collects. */
        j_gc_account(s, (new_cap - old_cap) * sizeof(JValue));
    }

    arr->items[arr->len++] = value;
}

size_t j_array_len(JState* s, JValue array) {
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        abort();
    }
    JArray* arr = (JArray*)array.as.ptr;
    return arr->len;
}

JValue j_array_get(JState* s, JValue array, size_t index) {
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        abort();
    }
    JArray* arr = (JArray*)array.as.ptr;
    if (index >= arr->len) {
        abort();
    }
    return arr->items[index];
}

/* ---- Complete JArray API (RN-B) ---- */

static JArray* array_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_ARRAY || v.as.ptr == NULL) {
        abort();
    }
    return (JArray*)v.as.ptr;
}

JValue j_array_pop(JState* s, JValue array) {
    JArray* arr = array_check(s, array);
    if (arr->len == 0) {
        abort();
    }
    arr->len--;
    return arr->items[arr->len];
}

void j_array_set(JState* s, JValue array, size_t i, JValue v) {
    JArray* arr = array_check(s, array);
    if (i >= arr->len) {
        abort();
    }
    arr->items[i] = v;
}

void j_array_clear(JState* s, JValue array) {
    JArray* arr = array_check(s, array);
    arr->len = 0;
}

bool j_array_contains(JState* s, JValue array, JValue v) {
    JArray* arr = array_check(s, array);
    for (size_t i = 0; i < arr->len; ++i) {
        if (j_value_equal(s, arr->items[i], v)) {
            return true;
        }
    }
    return false;
}

JValue j_array_clone(JState* s, JValue array) {
    JArray* src = array_check(s, array);
    if (src->len > SIZE_MAX / sizeof(JValue)) {
        j_rt_oom();
    }

    /* Keep the source array (and therefore its children) alive across the
     * allocation in j_array_new, even under stress collection. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &array);

    JValue* copy = NULL;
    if (src->len > 0) {
        copy = (JValue*)malloc(src->len * sizeof(JValue));
        if (copy == NULL) {
            j_rt_oom();
        }
        memcpy(copy, src->items, src->len * sizeof(JValue));
        j_gc_account(s, src->len * sizeof(JValue));
    }

    JValue result = j_array_new(s);
    JArray* dst = (JArray*)result.as.ptr;
    dst->len = src->len;
    dst->cap = src->len;
    dst->items = copy;

    j_root_restore(s, mark);
    return result;
}
