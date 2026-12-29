#include "runtime_internal.h"

#include <stdlib.h>

/* RN-C: immutable JClass metadata objects.
 *
 * A class is carried around as a JValue handle with tag JV_OBJECT whose
 * pointer refers to an OBJ_CLASS GC object. Class metadata is immutable once
 * published: there are no APIs that modify the name, base or field names. */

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

/* Defensive base-chain cycle check (Floyd). The immutable API cannot build a
 * cycle, but an incoming chain that already loops is a programming error and
 * must abort rather than hang the resolver below. */
static void class_require_acyclic(const JClass* cls) {
    const JClass* slow = cls;
    const JClass* fast = cls;
    while (fast != NULL && fast->base != NULL) {
        slow = slow->base;
        fast = fast->base->base;
        if (slow == fast) {
            abort();
        }
    }
}

/* True if cls has a field with the given name among its own fields. */
static bool class_owns_name(JState* s, const JClass* cls, JValue name) {
    for (size_t i = 0; i < cls->own_field_count; ++i) {
        JValue existing;
        existing.tag = JV_STRING;
        existing.as.ptr = cls->own_field_names[i];
        if (j_string_equal(s, existing, name)) {
            return true;
        }
    }
    return false;
}

/* True if any class along the base chain starting at cls declares name. */
static bool class_chain_has_name(JState* s, const JClass* cls, JValue name) {
    for (const JClass* cur = cls; cur != NULL; cur = cur->base) {
        if (class_owns_name(s, cur, name)) {
            return true;
        }
    }
    return false;
}

JValue j_class_new(JState* s, JValue name, JValue base,
                   const JValue* field_names, size_t n) {
    if (s == NULL) {
        abort();
    }
    if (name.tag != JV_STRING || name.as.ptr == NULL) {
        abort();
    }

    JClass* base_cls = NULL;
    if (base.tag == JV_NULL) {
        base_cls = NULL;
    } else if (base.tag == JV_OBJECT) {
        base_cls = class_check(s, base);
    } else {
        abort();
    }

    if (n > 0 && field_names == NULL) {
        abort();
    }
    for (size_t i = 0; i < n; ++i) {
        if (field_names[i].tag != JV_STRING || field_names[i].as.ptr == NULL) {
            abort();
        }
    }

    if (base_cls != NULL) {
        class_require_acyclic(base_cls);
    }

    /* Field names must be unique along the whole base chain (including the
     * new class's own list); duplicates are a programming error. */
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (j_string_equal(s, field_names[i], field_names[j])) {
                abort();
            }
        }
        if (base_cls != NULL &&
            class_chain_has_name(s, base_cls, field_names[i])) {
            abort();
        }
    }

    size_t own_base = base_cls != NULL ? base_cls->field_count : 0;
    if (n > SIZE_MAX - own_base) {
        j_rt_oom();
    }

    /* Keep the name, the base class and every field-name string alive across
     * the collection that gc_alloc_object may run in stress mode. The
     * temporary JValue view gives the root stack non-const slots for the
     * caller's const field-name buffer. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &name);
    j_root_push(s, &base);

    JValue* name_view = NULL;
    if (n > 0) {
        if (n > SIZE_MAX / sizeof(JValue)) {
            j_rt_oom();
        }
        name_view = (JValue*)malloc(n * sizeof(JValue));
        if (name_view == NULL) {
            j_rt_oom();
        }
        for (size_t i = 0; i < n; ++i) {
            name_view[i] = field_names[i];
            j_root_push(s, &name_view[i]);
        }
    }

    JString** names = NULL;
    if (n > 0) {
        if (n > SIZE_MAX / sizeof(JString*)) {
            j_rt_oom();
        }
        names = (JString**)malloc(n * sizeof(JString*));
        if (names == NULL) {
            j_rt_oom();
        }
        /* Byte accounting (contract section 4.3 / appendix B): the
         * persistent field-name table.  name_view is a temporary root view
         * and stays exempt. */
        j_gc_account(s, n * sizeof(JString*));
        for (size_t i = 0; i < n; ++i) {
            names[i] = (JString*)name_view[i].as.ptr;
            names[i] = j_intern_string(s, names[i]);
        }
    }
    name.as.ptr = j_intern_string(s, (JString*)name.as.ptr);

    JClass* cls = (JClass*)gc_alloc_object(s, OBJ_CLASS, sizeof(JClass));
    cls->name = (JString*)name.as.ptr;
    cls->base = base_cls;
    cls->field_count = own_base + n;
    cls->own_field_base = own_base;
    cls->own_field_count = n;
    cls->own_field_names = names;
    /* RN-I-A appended metadata: empty until explicitly configured. */
    cls->method_names = NULL;
    cls->method_fns = NULL;
    cls->method_count = 0;
    cls->static_names = NULL;
    cls->static_values = NULL;
    cls->static_count = 0;
    cls->trait_names = NULL;
    cls->trait_count = 0;
    cls->interfaces = NULL;
    cls->interface_count = 0;
    cls->is_abstract = false;
    cls->is_interface = false;
    cls->method_index = NULL;
    cls->method_index_cap = 0;

    j_root_restore(s, mark);
    free(name_view);

    JValue result;
    result.tag = JV_OBJECT;
    result.as.ptr = cls;
    return result;
}

JValue j_class_name(JState* s, JValue cls) {
    JClass* c = class_check(s, cls);
    JValue result;
    result.tag = JV_STRING;
    result.as.ptr = c->name;
    return result;
}

JValue j_class_base(JState* s, JValue cls) {
    JClass* c = class_check(s, cls);
    if (c->base == NULL) {
        return j_value_null();
    }
    JValue result;
    result.tag = JV_OBJECT;
    result.as.ptr = c->base;
    return result;
}

size_t j_class_field_count(JState* s, JValue cls) {
    return class_check(s, cls)->field_count;
}

JResult j_class_field_index(JState* s, JValue cls, JValue name,
                            size_t* out, bool* found) {
    JClass* c = class_check(s, cls);
    if (name.tag != JV_STRING || name.as.ptr == NULL) {
        return JR_ERR_BAD_TAG;
    }
    if (out == NULL || found == NULL) {
        abort();
    }

    /* Resolve from the most-derived class towards the root. The frozen
     * layout places inherited fields first, so a class's own field i has
     * global index own_field_base + i. */
    for (const JClass* cur = c; cur != NULL; cur = cur->base) {
        for (size_t i = 0; i < cur->own_field_count; ++i) {
            JValue existing;
            existing.tag = JV_STRING;
            existing.as.ptr = cur->own_field_names[i];
            if (j_string_equal(s, existing, name)) {
                *out = cur->own_field_base + i;
                *found = true;
                return JR_OK;
            }
        }
    }

    *found = false;
    return JR_OK;
}

bool j_class_is_kind(JState* s, JValue cls, JValue ancestor) {
    const JClass* c = class_check(s, cls);
    const JClass* a = class_check(s, ancestor);
    for (const JClass* cur = c; cur != NULL; cur = cur->base) {
        if (cur == a) {
            return true;
        }
    }
    return false;
}
