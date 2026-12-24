#include "runtime_internal.h"

#include <stdlib.h>

/* RN-C: JObject instances. An object holds a class pointer and a malloc'd
 * buffer of class->field_count JValue slots, all initialised to JV_NULL. */

/* Validate a class handle (programming error on mismatch). */
static JClass* class_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_OBJECT || v.as.ptr == NULL) {
        abort();
    }
    JGcObject* header = (JGcObject*)v.as.ptr;
    if (header->kind != OBJ_CLASS) {
        abort();
    }
    return (JClass*)header;
}

/* Validate an object handle (programming error on mismatch). */
static JObject* object_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_OBJECT || v.as.ptr == NULL) {
        abort();
    }
    JGcObject* header = (JGcObject*)v.as.ptr;
    if (header->kind != OBJ_OBJECT) {
        abort();
    }
    return (JObject*)header;
}

JValue j_object_new(JState* s, JValue cls) {
    if (s == NULL) {
        abort();
    }
    JClass* c = class_check(s, cls);
    size_t count = c->field_count;

    JValue* fields = NULL;
    if (count > 0) {
        if (count > SIZE_MAX / sizeof(JValue)) {
            j_rt_oom();
        }
        fields = (JValue*)malloc(count * sizeof(JValue));
        if (fields == NULL) {
            j_rt_oom();
        }
        for (size_t i = 0; i < count; ++i) {
            fields[i] = j_value_null();
        }
        j_gc_account(s, count * sizeof(JValue));
    }

    /* The class must outlive the stress collection inside gc_alloc_object, or
     * the new instance would record a dangling class pointer. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &cls);

    JObject* obj = (JObject*)gc_alloc_object(s, OBJ_OBJECT, sizeof(JObject));
    obj->class = c;
    obj->fields = fields;
    /* signal batch v1: a freshly created (or free-list recycled) object owns
     * no signal connections.  gc_alloc_object already zeroes the node; this
     * explicit reset documents the invariant for both allocation paths. */
    obj->signals = NULL;

    j_root_restore(s, mark);

    JValue result;
    result.tag = JV_OBJECT;
    result.as.ptr = obj;
    return result;
}

JValue j_object_class(JState* s, JValue obj) {
    JObject* o = object_check(s, obj);
    JValue result;
    result.tag = JV_OBJECT;
    result.as.ptr = o->class;
    return result;
}

size_t j_object_field_count(JState* s, JValue obj) {
    return object_check(s, obj)->class->field_count;
}

JValue j_object_get(JState* s, JValue obj, size_t i) {
    JObject* o = object_check(s, obj);
    if (i >= o->class->field_count) {
        abort();
    }
    return o->fields[i];
}

void j_object_set(JState* s, JValue obj, size_t i, JValue v) {
    JObject* o = object_check(s, obj);
    if (i >= o->class->field_count) {
        abort();
    }
    o->fields[i] = v;
}
