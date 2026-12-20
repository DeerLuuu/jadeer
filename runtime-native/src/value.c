#include "jadeer_rt.h"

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
