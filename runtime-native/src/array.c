#include "runtime_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

JValue j_array_new(JState* s) {
    if (s == NULL) {
        abort();
    }
    JArray* arr = (JArray*)gc_alloc_object(s, OBJ_ARRAY, sizeof(JArray));

    arr->len = 0;
#if J_ARRAY_INLINE_SLOTS > 0
    arr->cap = (size_t)J_ARRAY_INLINE_SLOTS;
    arr->items = arr->inline_items;
#else
    arr->cap = 0;
    arr->items = NULL;
#endif

    JValue v;
    v.tag = JV_ARRAY;
    v.as.ptr = arr;
    return v;
}

/* Grow the items buffer so one more element fits (called with len == cap).
 * Policy (t11, unchanged): a heap array with cap 0 starts at 1 slot and
 * later capacities double.  With C1 inline storage, leaving the inline
 * buffer allocates a heap buffer of 2x the inline capacity and copies the
 * live slots.  Byte accounting: heap growth accounts the new capacity (or
 * the delta); inline slots are already part of sizeof(JArray), and the GC
 * payload estimate is 0 until the switch to heap.  Failures are j_rt_oom. */
static void array_grow_one(JState* s, JArray* arr) {
    size_t old_cap = arr->cap;
    size_t new_cap;
#if J_ARRAY_INLINE_SLOTS > 0
    if (arr->items == arr->inline_items) {
        JValue* grown;
        if (old_cap == 0 || old_cap > (SIZE_MAX / sizeof(JValue)) / 2) {
            j_rt_oom();
            return;
        }
        new_cap = old_cap * 2;
        grown = (JValue*)malloc(new_cap * sizeof(JValue));
        if (grown == NULL) {
            j_rt_oom();
            return;
        }
        if (arr->len > 0) {
            memcpy(grown, arr->items, arr->len * sizeof(JValue));
        }
        arr->items = grown;
        arr->cap = new_cap;
        j_gc_account(s, new_cap * sizeof(JValue));
        return;
    }
#endif
    if (arr->cap == 0) {
        /* t11: the first growth allocates exactly one slot (16 B);
         * larger capacities come from doubling.  Small churn arrays (the
         * hot allocation in container-heavy loops) therefore carry one
         * quarter of the previous first-growth payload, which directly
         * lowers the per-GC-cycle allocation window (t1 §8.3 peak WS). */
        new_cap = 1;
    } else if (arr->cap <= (SIZE_MAX / sizeof(JValue)) / 2) {
        new_cap = arr->cap * 2;
    } else {
        j_rt_oom();
        return;
    }
    {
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
}

void j_array_push(JState* s, JValue array, JValue value) {
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        abort();
    }
    JArray* arr = (JArray*)array.as.ptr;

    if (arr->len == arr->cap) {
        array_grow_one(s, arr);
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
    {
        JValue v = arr->items[arr->len];
        arr->items[arr->len] = j_value_null();
        return v;
    }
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

/* ====================================================================== */
/* t7: Array method helpers (contract section 10.2)                       */
/*                                                                        */
/* Append-only internal helpers used by the arr.* host builtins.  They    */
/* never change the existing public API or the layout of JArray.  Position */
/* arguments are language ints (JV_INT immediate or JV_BIGINT); a value    */
/* outside int64 is always out of range for a container position.          */
/* ====================================================================== */

/* Clamp a language int to [0, len].  Negative -> 0, > len -> len; never   */
/* wraps, so an arbitrary-precision begin/end behaves exactly like the     */
/* contract's clamp(begin, 0, len).  Non-int -> JR_ERR_BAD_TAG.            */
static JResult array_clamp_index(JState* s, JValue v, size_t len,
                                 size_t* out) {
    int64_t idx = 0;
    JResult rc;
    if (!j_value_is_int(v)) {
        return JR_ERR_BAD_TAG;
    }
    if (j_bigint_cmp(s, v, j_value_int(0)) < 0) {
        *out = 0;
        return JR_OK;
    }
    if (len > (size_t)INT64_MAX) {
        /* An int64 value can never exceed such a length. */
        rc = j_value_to_i64(s, v, &idx);
        if (rc != JR_OK) return rc;
        *out = (size_t)idx;
        return JR_OK;
    }
    if (j_bigint_cmp(s, v, j_value_int((int64_t)len)) > 0) {
        *out = len;
        return JR_OK;
    }
    rc = j_value_to_i64(s, v, &idx);
    if (rc != JR_OK) return rc;
    *out = (size_t)idx;
    return JR_OK;
}

JResult j_array_insert(JState* s, JValue array, JValue position,
                       JValue value) {
    JArray* arr;
    int64_t pos = 0;
    JResult rc;
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        return JR_ERR_BAD_TAG;
    }
    arr = (JArray*)array.as.ptr;
    if (!j_value_is_int(position)) return JR_ERR_BAD_TAG;
    rc = j_value_to_i64(s, position, &pos);
    if (rc != JR_OK) return rc;
    /* Legal positions are [0, len]; check everything before modifying. */
    if (pos < 0 || (uint64_t)pos > (uint64_t)arr->len) return JR_ERR_RANGE;
    if (arr->len == arr->cap) {
        array_grow_one(s, arr);
    }
    if ((size_t)pos < arr->len) {
        memmove(&arr->items[(size_t)pos + 1], &arr->items[(size_t)pos],
                (arr->len - (size_t)pos) * sizeof(JValue));
    }
    arr->items[(size_t)pos] = value;
    arr->len++;
    return JR_OK;
}

JResult j_array_erase(JState* s, JValue array, JValue value, bool* removed) {
    JArray* arr;
    size_t i;
    if (removed != NULL) *removed = false;
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        return JR_ERR_BAD_TAG;
    }
    arr = (JArray*)array.as.ptr;
    for (i = 0; i < arr->len; ++i) {
        bool eq = false;
        JResult rc = j_lang_value_eq(s, arr->items[i], value, 0, &eq);
        if (rc != JR_OK) return rc;
        if (eq) {
            if (i + 1 < arr->len) {
                memmove(&arr->items[i], &arr->items[i + 1],
                        (arr->len - i - 1) * sizeof(JValue));
            }
            arr->len--;
            arr->items[arr->len] = j_value_null();
            if (removed != NULL) *removed = true;
            return JR_OK;
        }
    }
    return JR_OK;
}

JResult j_array_pop_at(JState* s, JValue array, JValue position,
                       JValue* out) {
    JArray* arr;
    int64_t pos = 0;
    JResult rc;
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        return JR_ERR_BAD_TAG;
    }
    arr = (JArray*)array.as.ptr;
    if (!j_value_is_int(position)) return JR_ERR_BAD_TAG;
    rc = j_value_to_i64(s, position, &pos);
    if (rc != JR_OK) return rc;
    if (pos < 0 || (uint64_t)pos >= (uint64_t)arr->len) return JR_ERR_RANGE;
    *out = arr->items[(size_t)pos];
    if ((size_t)pos + 1 < arr->len) {
        memmove(&arr->items[(size_t)pos], &arr->items[(size_t)pos + 1],
                (arr->len - (size_t)pos - 1) * sizeof(JValue));
    }
    arr->len--;
    arr->items[arr->len] = j_value_null();
    return JR_OK;
}

JResult j_array_find(JState* s, JValue array, JValue value, JValue* out) {
    JArray* arr;
    size_t i;
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        return JR_ERR_BAD_TAG;
    }
    arr = (JArray*)array.as.ptr;
    for (i = 0; i < arr->len; ++i) {
        bool eq = false;
        JResult rc = j_lang_value_eq(s, arr->items[i], value, 0, &eq);
        if (rc != JR_OK) return rc;
        if (eq) {
            *out = j_value_int((int64_t)i);
            return JR_OK;
        }
    }
    *out = j_value_int(-1);
    return JR_OK;
}

JResult j_array_slice(JState* s, JValue array, JValue begin, JValue end,
                      JValue* out) {
    JArray* arr;
    size_t b = 0;
    size_t e = 0;
    size_t mark;
    JValue result;
    JResult rc;
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        return JR_ERR_BAD_TAG;
    }
    arr = (JArray*)array.as.ptr;
    rc = array_clamp_index(s, begin, arr->len, &b);
    if (rc != JR_OK) return rc;
    rc = array_clamp_index(s, end, arr->len, &e);
    if (rc != JR_OK) return rc;

    /* Keep the source alive across the allocation in j_array_new even when
     * the caller holds it only in a C local. */
    mark = j_root_mark(s);
    j_root_push(s, &array);
    result = j_array_new(s);
    if (b < e) {
        size_t n = e - b;
        JArray* dst = (JArray*)result.as.ptr;
        JValue* copy = (JValue*)malloc(n * sizeof(JValue));
        if (copy == NULL) {
            j_rt_oom();
        }
        memcpy(copy, &arr->items[b], n * sizeof(JValue));
        j_gc_account(s, n * sizeof(JValue));
        dst->items = copy;
        dst->len = n;
        dst->cap = n;
    }
    j_root_restore(s, mark);
    *out = result;
    return JR_OK;
}

JResult j_array_reverse(JState* s, JValue array) {
    JArray* arr;
    size_t i;
    size_t j;
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        return JR_ERR_BAD_TAG;
    }
    arr = (JArray*)array.as.ptr;
    if (arr->len < 2) return JR_OK;
    i = 0;
    j = arr->len - 1;
    while (i < j) {
        JValue tmp = arr->items[i];
        arr->items[i] = arr->items[j];
        arr->items[j] = tmp;
        i++;
        j--;
    }
    return JR_OK;
}

/* Element family used by sort: 1=int (either representation), 2=float,
 * 3=String, 4=bool, 0=not sortable. */
static int array_sort_family(JValue v) {
    if (j_value_is_int(v)) return 1;
    if (v.tag == JV_FLOAT) return 2;
    if (v.tag == JV_STRING) return v.as.ptr != NULL ? 3 : 0;
    if (v.tag == JV_BOOL) return 4;
    return 0;
}

/* Three-way comparator for the four frozen element families.  NaN is
 * greater than every non-NaN and equivalent to NaN; -0.0 == +0.0; strings
 * compare by their UTF-8 bytes (= scalar code point order). */
static int array_sort_cmp(JState* s, int family, JValue a, JValue b) {
    if (family == 1) return j_bigint_cmp(s, a, b);
    if (family == 2) {
        bool an = isnan(a.as.f) != 0;
        bool bn = isnan(b.as.f) != 0;
        if (an || bn) return an == bn ? 0 : (an ? 1 : -1);
        if (a.as.f < b.as.f) return -1;
        if (a.as.f > b.as.f) return 1;
        return 0;
    }
    if (family == 3) return j_string_cmp(s, a, b);
    if (family == 4) {
        if (a.as.b == b.as.b) return 0;
        return a.as.b ? 1 : -1;
    }
    return 0;
}

/* In-place max-heap sift-down (no temporary copy, O(n log n) total). */
static void array_sort_sift(JState* s, int family, JValue* items,
                            size_t root, size_t end) {
    for (;;) {
        size_t child = root * 2 + 1;
        size_t swap;
        if (child > end) break;
        swap = root;
        if (array_sort_cmp(s, family, items[swap], items[child]) < 0) {
            swap = child;
        }
        if (child + 1 <= end &&
            array_sort_cmp(s, family, items[swap], items[child + 1]) < 0) {
            swap = child + 1;
        }
        if (swap == root) break;
        {
            JValue tmp = items[root];
            items[root] = items[swap];
            items[swap] = tmp;
        }
        root = swap;
    }
}

JResult j_array_sort(JState* s, JValue array) {
    JArray* arr;
    size_t n;
    size_t i;
    int family;
    size_t start;
    size_t end;
    if (s == NULL || array.tag != JV_ARRAY || array.as.ptr == NULL) {
        return JR_ERR_BAD_TAG;
    }
    arr = (JArray*)array.as.ptr;
    n = arr->len;
    if (n == 0) return JR_OK;
    /* The runtime carries no element-type metadata: the first element picks
     * the family and every element must belong to that same family.  A
     * static Array[T] only reaches here for an allowed T; an erased/any
     * path with a non-allowed or mixed element family is a BAD_TAG error. */
    family = array_sort_family(arr->items[0]);
    if (family == 0) return JR_ERR_BAD_TAG;
    for (i = 1; i < n; ++i) {
        if (array_sort_family(arr->items[i]) != family) return JR_ERR_BAD_TAG;
    }
    if (n < 2) return JR_OK;
    start = (n - 2) / 2;
    for (;;) {
        array_sort_sift(s, family, arr->items, start, n - 1);
        if (start == 0) break;
        start--;
    }
    end = n - 1;
    while (end > 0) {
        JValue tmp = arr->items[end];
        arr->items[end] = arr->items[0];
        arr->items[0] = tmp;
        end--;
        array_sort_sift(s, family, arr->items, 0, end);
    }
    return JR_OK;
}
