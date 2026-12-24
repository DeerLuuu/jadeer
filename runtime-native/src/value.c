#include "runtime_internal.h"

#include <stdlib.h>

/* JValue constructors. These never allocate and never touch the GC. */

JValue j_value_null(void) {
    JValue v;
    v.tag = JV_NULL;
    v.as.ptr = NULL;
    return v;
}

JValue j_value_bool(bool b) {
    JValue v = j_value_null();
    v.tag = JV_BOOL;
    v.as.b = b;
    return v;
}

JValue j_value_float(double f) {
    JValue v = j_value_null();
    v.tag = JV_FLOAT;
    v.as.f = f;
    return v;
}

JValue j_value_int(int64_t v) {
    JValue x;
    x.tag = JV_INT;
    x.as.i = v;
    return x;
}

/* Tag queries. */

bool j_value_is_null(JValue v) {
    return v.tag == JV_NULL;
}

bool j_value_is_bool(JValue v) {
    return v.tag == JV_BOOL;
}

bool j_value_is_float(JValue v) {
    return v.tag == JV_FLOAT;
}

bool j_value_is_bigint(JValue v) {
    return v.tag == JV_BIGINT;
}

bool j_value_is_int(JValue v) {
    return v.tag == JV_INT || v.tag == JV_BIGINT;
}

bool j_value_is_string(JValue v) {
    return v.tag == JV_STRING;
}

JTag j_value_tag(JValue v) {
    return v.tag;
}

/* Checked accessors. On tag mismatch *out is left untouched. */

JResult j_value_as_bool(JValue v, bool* out) {
    if (v.tag != JV_BOOL) {
        return JR_ERR_BAD_TAG;
    }
    *out = v.as.b;
    return JR_OK;
}

JResult j_value_as_float(JValue v, double* out) {
    if (v.tag != JV_FLOAT) {
        return JR_ERR_BAD_TAG;
    }
    *out = v.as.f;
    return JR_OK;
}

JResult j_value_to_i64(JState* s, JValue v, int64_t* out) {
    (void)s; /* pure read: the state is not needed (t1 §2.4: s may be NULL) */
    if (out == NULL) {
        abort();
    }
    if (v.tag == JV_INT) {
        *out = v.as.i;
        return JR_OK;
    }
    if (v.tag == JV_BIGINT) {
        /* Inline the fits/read (same discipline as j_bigint_to_i64) so a
         * NULL state is accepted for every int representation: the check
         * never touches the JState.  A malformed NULL BigInt handle stays
         * a programming error (abort), matching the object accessor. */
        const JBigInt* a = (const JBigInt*)v.as.ptr;
        if (a == NULL) {
            abort();
        }
        if (a->nlimbs > 2) {
            return JR_ERR_RANGE;
        }
        uint64_t mag = (uint64_t)a->limbs[0];
        if (a->nlimbs > 1) {
            mag |= (uint64_t)a->limbs[1] << 32;
        }
        if (!j_int_magnitude_fits_i64(a->sign, mag)) {
            return JR_ERR_RANGE;
        }
        *out = j_int_i64_from_magnitude(a->sign, mag);
        return JR_OK;
    }
    return JR_ERR_BAD_TAG;
}

JValue j_value_normalize_int(JState* s, JValue v) {
    (void)s; /* pure; the state is not needed (s may be NULL) */
    if (v.tag != JV_BIGINT || v.as.ptr == NULL) {
        return v;
    }
    const JBigInt* b = (const JBigInt*)v.as.ptr;
    if (b->nlimbs > 2) {
        return v;
    }
    uint64_t mag = (uint64_t)b->limbs[0];
    if (b->nlimbs > 1) {
        mag |= (uint64_t)b->limbs[1] << 32;
    }
    if (!j_int_magnitude_fits_i64(b->sign, mag)) {
        return v;
    }
    return j_value_int(j_int_i64_from_magnitude(b->sign, mag));
}
