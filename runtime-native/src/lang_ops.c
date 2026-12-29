#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* RN-I-A: language-level runtime metadata.
 *
 * This file holds the metadata APIs that are not part of the original
 * RN-C/VM-0 object families: JClass method/static/trait/interface tables,
 * module global slots, JBytecodeFunction home/variadic/super_target,
 * OBJ_METHOD bound methods and deep structural value equality.  The VM
 * dispatch loop lives in vm.c; the bytecode layouts are append-only. */

/* ---- Shared small helpers ---- */

static JClass* lang_class_checked(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_OBJECT || v.as.ptr == NULL) abort();
    if (((JGcObject*)v.as.ptr)->kind != OBJ_CLASS) abort();
    return (JClass*)v.as.ptr;
}

static JModule* lang_module_checked(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_OBJECT || v.as.ptr == NULL) abort();
    if (((JGcObject*)v.as.ptr)->kind != OBJ_MODULE) abort();
    return (JModule*)v.as.ptr;
}

static JBytecodeFunction* lang_function_checked(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_BYTECODE_FN || v.as.ptr == NULL) abort();
    if (((JGcObject*)v.as.ptr)->kind != OBJ_BYTECODE_FN) abort();
    return (JBytecodeFunction*)v.as.ptr;
}

static bool lang_run_active(JState* s) {
    return s->vm.frame_len != 0 || s->vm.running;
}

static bool lang_valid_string(JValue v) {
    return v.tag == JV_STRING && v.as.ptr != NULL &&
           ((JGcObject*)v.as.ptr)->kind == OBJ_STRING;
}

static bool lang_valid_class_handle(JValue v) {
    return v.tag == JV_OBJECT && v.as.ptr != NULL &&
           ((JGcObject*)v.as.ptr)->kind == OBJ_CLASS;
}

static bool lang_valid_module_handle(JValue v) {
    return v.tag == JV_OBJECT && v.as.ptr != NULL &&
           ((JGcObject*)v.as.ptr)->kind == OBJ_MODULE;
}

static bool lang_valid_function_value(JValue v) {
    if (v.tag == JV_FUNCTION) {
        return v.as.ptr != NULL &&
               ((JGcObject*)v.as.ptr)->kind == OBJ_FUNCTION;
    }
    if (v.tag == JV_BYTECODE_FN) {
        return v.as.ptr != NULL &&
               ((JGcObject*)v.as.ptr)->kind == OBJ_BYTECODE_FN;
    }
    return false;
}

/* Validate a name array: every entry must be a JV_STRING and names must be
 * pairwise distinct under j_string_equal.  Aborts on any violation. */
static void lang_require_unique_strings(JState* s, const JValue* names,
                                        size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (!lang_valid_string(names[i])) abort();
        for (size_t j = 0; j < i; ++j) {
            if (j_string_equal(s, names[i], names[j])) abort();
        }
    }
}

/* ---- JClass metadata setters (one-shot; violations abort) ---- */

void j_class_set_method_table(JState* s, JValue cls, const JValue* names,
                              const JValue* fns, size_t count) {
    JClass* c = lang_class_checked(s, cls);
    if (lang_run_active(s)) abort();
    if (c->method_names != NULL || c->method_fns != NULL) abort();
    if (count > 0xFFFFFFu) abort();
    if (count > 0 && (names == NULL || fns == NULL)) abort();
    lang_require_unique_strings(s, names, count);
    for (size_t i = 0; i < count; ++i) {
        if (!lang_valid_function_value(fns[i])) abort();
    }
    size_t slots = (count == 0) ? 1 : count;
    if (slots > SIZE_MAX / sizeof(JValue)) j_rt_oom();
    JString** nn = (JString**)malloc(slots * sizeof(JString*));
    if (nn == NULL) j_rt_oom();
    JValue* ff = (JValue*)malloc(slots * sizeof(JValue));
    if (ff == NULL) j_rt_oom();
    for (size_t i = 0; i < count; ++i) {
        nn[i] = j_intern_string(s, (JString*)names[i].as.ptr);
        ff[i] = fns[i];
    }
    /* Byte accounting (contract section 4.3 / appendix B): slots x (8+16)
     * for the two persistent method-table buffers. */
    j_gc_account(s, slots * sizeof(JString*) + slots * sizeof(JValue));
    /* Keep the non-NULL marker even for an empty table so a second call can
     * be detected as a programming error. */
    if (count == 0) {
        nn[0] = NULL;
        ff[0] = j_value_null();
    }
    c->method_names = nn;
    c->method_fns = ff;
    c->method_count = count;
    /* VM v3: build the own-method open-addressing index once (load <= 0.5). */
    if (count > 0) {
        size_t need = count * 2u;
        size_t cap = 2u;
        uint32_t mask;
        uint32_t* idx;
        while (cap < need) cap *= 2u;
        if (cap > (size_t)UINT32_MAX) j_rt_oom();
        idx = (uint32_t*)calloc(cap, sizeof(uint32_t));
        if (idx == NULL) j_rt_oom();
        mask = (uint32_t)(cap - 1u);
        for (size_t i = 0; i < count; ++i) {
            JValue nv;
            uint64_t h;
            uint32_t slot;
            nv.tag = JV_STRING;
            nv.as.ptr = nn[i];
            h = j_string_hash(s, nv);
            slot = (uint32_t)((h ^ (h >> 32)) & mask);
            while (idx[slot] != 0) {
                slot = (slot + 1u) & mask;
            }
            idx[slot] = (uint32_t)(i + 1u);
        }
        c->method_index = idx;
        c->method_index_cap = (uint32_t)cap;
        j_gc_account(s, cap * sizeof(uint32_t));
    } else {
        c->method_index = NULL;
        c->method_index_cap = 0;
    }
}

void j_class_set_static_table(JState* s, JValue cls, const JValue* names,
                              size_t count) {
    JClass* c = lang_class_checked(s, cls);
    if (lang_run_active(s)) abort();
    if (c->static_names != NULL || c->static_values != NULL) abort();
    if (count > 0 && names == NULL) abort();
    lang_require_unique_strings(s, names, count);
    size_t slots = (count == 0) ? 1 : count;
    if (slots > SIZE_MAX / sizeof(JValue)) j_rt_oom();
    JString** nn = (JString**)malloc(slots * sizeof(JString*));
    if (nn == NULL) j_rt_oom();
    JValue* vv = (JValue*)malloc(slots * sizeof(JValue));
    if (vv == NULL) j_rt_oom();
    for (size_t i = 0; i < count; ++i) {
        nn[i] = j_intern_string(s, (JString*)names[i].as.ptr);
        vv[i] = j_value_null();
    }
    /* Byte accounting (contract section 4.3 / appendix B): slots x (8+16)
     * for the two persistent static-table buffers. */
    j_gc_account(s, slots * sizeof(JString*) + slots * sizeof(JValue));
    if (count == 0) {
        nn[0] = NULL;
        vv[0] = j_value_null();
    }
    c->static_names = nn;
    c->static_values = vv;
    c->static_count = count;
}

void j_class_set_trait_names(JState* s, JValue cls, const JValue* names,
                             size_t count) {
    JClass* c = lang_class_checked(s, cls);
    if (lang_run_active(s)) abort();
    if (c->trait_names != NULL) abort();
    if (count > 0 && names == NULL) abort();
    lang_require_unique_strings(s, names, count);
    size_t slots = (count == 0) ? 1 : count;
    JString** nn = (JString**)malloc(slots * sizeof(JString*));
    if (nn == NULL) j_rt_oom();
    for (size_t i = 0; i < count; ++i) {
        nn[i] = j_intern_string(s, (JString*)names[i].as.ptr);
    }
    if (count == 0) nn[0] = NULL;
    c->trait_names = nn;
    c->trait_count = count;
    /* Byte accounting (contract section 4.3 / appendix B): slots x 8. */
    j_gc_account(s, slots * sizeof(JString*));
}

void j_class_set_interfaces(JState* s, JValue cls, const JValue* ifaces,
                            size_t count) {
    JClass* c = lang_class_checked(s, cls);
    if (lang_run_active(s)) abort();
    if (c->interfaces != NULL) abort();
    if (count > 0 && ifaces == NULL) abort();
    for (size_t i = 0; i < count; ++i) {
        JClass* ic = lang_class_checked(s, ifaces[i]);
        if (!ic->is_interface) abort();
        if (ic == c) abort();
        for (size_t j = 0; j < i; ++j) {
            if (ifaces[j].as.ptr == ifaces[i].as.ptr) abort();
        }
    }
    size_t slots = (count == 0) ? 1 : count;
    JClass** copy = (JClass**)malloc(slots * sizeof(JClass*));
    if (copy == NULL) j_rt_oom();
    for (size_t i = 0; i < count; ++i) {
        copy[i] = (JClass*)ifaces[i].as.ptr;
    }
    if (count == 0) copy[0] = NULL;
    c->interfaces = copy;
    c->interface_count = count;
    /* Byte accounting (contract section 4.3 / appendix B): slots x 8. */
    j_gc_account(s, slots * sizeof(JClass*));
}

void j_class_set_abstract(JState* s, JValue cls) {
    JClass* c = lang_class_checked(s, cls);
    if (lang_run_active(s)) abort();
    if (c->is_abstract) abort();
    c->is_abstract = true;
}

void j_class_set_interface(JState* s, JValue cls) {
    JClass* c = lang_class_checked(s, cls);
    if (lang_run_active(s)) abort();
    if (c->is_interface) abort();
    c->is_interface = true;
}

/* ---- JClass metadata queries ---- */

bool j_class_resolve_method(JState* s, JClass* start, JString* name,
                            JMethodSlot* out) {
    JValue nv;
    uint64_t h;
    if (s == NULL || start == NULL || name == NULL || out == NULL) abort();
    nv.tag = JV_STRING;
    nv.as.ptr = name;
    h = j_string_hash(s, nv);
    JPROF_INC(s, method_lookups);
    for (JClass* k = start; k != NULL; k = k->base) {
        uint32_t mask;
        uint32_t slot;
        if (k->method_count == 0) continue;
        mask = k->method_index_cap - 1u;
        slot = (uint32_t)((h ^ (h >> 32)) & (uint64_t)mask);
        for (;;) {
            uint32_t e = k->method_index[slot];
            size_t i;
            if (e == 0) break; /* this class has no such name */
            i = (size_t)(e - 1u);
            JPROF_INC(s, method_lookup_probes);
            if (k->method_names[i] == name) {
                JPROF_INC(s, intern_hits);
                out->owner = k;
                out->own_index = i;
                out->fn = k->method_fns[i];
                return true;
            }
            {
                JValue a;
                JValue b;
                a.tag = JV_STRING;
                a.as.ptr = k->method_names[i];
                b.tag = JV_STRING;
                b.as.ptr = name;
                if (j_string_equal(s, a, b)) {
                    out->owner = k;
                    out->own_index = i;
                    out->fn = k->method_fns[i];
                    return true;
                }
            }
            slot = (slot + 1u) & mask;
        }
    }
    JPROF_INC(s, method_lookup_misses);
    return false;
}

JValue j_class_find_method(JState* s, JValue cls, JValue name) {
    JClass* c = lang_class_checked(s, cls);
    JMethodSlot slot;
    if (!lang_valid_string(name)) abort();
    if (j_class_resolve_method(s, c, (JString*)name.as.ptr, &slot)) {
        return slot.fn;
    }
    return j_value_null();
}

JResult j_class_static_index(JState* s, JValue cls, JValue name,
                             JValue* owner_out, size_t* out, bool* found) {
    JClass* c = lang_class_checked(s, cls);
    if (!lang_valid_string(name)) return JR_ERR_BAD_TAG;
    if (owner_out == NULL || out == NULL || found == NULL) abort();
    for (const JClass* k = c; k != NULL; k = k->base) {
        for (size_t i = 0; i < k->static_count; ++i) {
            JValue sn;
            sn.tag = JV_STRING;
            sn.as.ptr = k->static_names[i];
            if (j_string_equal(s, name, sn)) {
                JValue owner;
                owner.tag = JV_OBJECT;
                owner.as.ptr = (void*)k;
                *owner_out = owner;
                *out = i;
                *found = true;
                return JR_OK;
            }
        }
    }
    *found = false;
    return JR_OK;
}

size_t j_class_static_count(JState* s, JValue cls) {
    return lang_class_checked(s, cls)->static_count;
}

JValue j_class_static_at(JState* s, JValue cls, size_t slot) {
    JClass* c = lang_class_checked(s, cls);
    if (slot >= c->static_count) abort();
    return c->static_values[slot];
}

void j_class_set_static_value(JState* s, JValue cls, size_t slot, JValue v) {
    JClass* c = lang_class_checked(s, cls);
    if (slot >= c->static_count) abort();
    c->static_values[slot] = v;
}

static bool lang_iface_closure_has(const JClass* iface, const JClass* want,
                                   size_t depth) {
    if (depth > 256) return false;
    for (size_t i = 0; i < iface->interface_count; ++i) {
        const JClass* p = iface->interfaces[i];
        if (p == want) return true;
        if (p == iface) continue; /* defensive: self-cyclic interface */
        if (lang_iface_closure_has(p, want, depth + 1)) return true;
    }
    return false;
}

bool j_class_implements(JState* s, JValue cls, JValue iface) {
    JClass* c = lang_class_checked(s, cls);
    JClass* want = lang_class_checked(s, iface);
    if (!want->is_interface) abort();
    for (const JClass* k = c; k != NULL; k = k->base) {
        for (size_t i = 0; i < k->interface_count; ++i) {
            const JClass* p = k->interfaces[i];
            if (p == want) return true;
            if (lang_iface_closure_has(p, want, 1)) return true;
        }
    }
    return false;
}

bool j_class_is_abstract(JState* s, JValue cls) {
    return lang_class_checked(s, cls)->is_abstract;
}

bool j_class_is_interface(JState* s, JValue cls) {
    return lang_class_checked(s, cls)->is_interface;
}

/* ---- JModule global slots ---- */

void j_vm_module_add_global(JState* s, JValue module, JValue name,
                            size_t* out_slot) {
    JModule* m = lang_module_checked(s, module);
    if (!lang_valid_string(name)) abort();
    if (m->global_count >= 0xFFFFFFu) abort();
    for (size_t i = 0; i < m->global_count; ++i) {
        JValue existing;
        existing.tag = JV_STRING;
        existing.as.ptr = m->global_names[i];
        if (j_string_equal(s, name, existing)) abort();
    }
    if (m->global_count == m->global_cap) {
        size_t old_cap = m->global_cap;
        size_t new_cap = (m->global_cap == 0) ? 4 : m->global_cap * 2;
        if (new_cap <= m->global_cap) j_rt_oom();
        if (new_cap > SIZE_MAX / sizeof(JValue)) j_rt_oom();
        JValue* grown = (JValue*)realloc(m->globals,
                                         new_cap * sizeof(JValue));
        if (grown == NULL) j_rt_oom();
        m->globals = grown;
        JString** names = (JString**)realloc(m->global_names,
                                             new_cap * sizeof(JString*));
        if (names == NULL) j_rt_oom();
        m->global_names = names;
        m->global_cap = new_cap;
        /* Byte accounting (contract section 4.3 / appendix B): growth of
         * the two parallel buffers, sizeof(JValue) + sizeof(JString*). */
        j_gc_account(s, (new_cap - old_cap) *
                           (sizeof(JValue) + sizeof(JString*)));
    }
    size_t slot = m->global_count;
    m->globals[slot] = j_value_null();
    m->global_names[slot] = j_intern_string(s, (JString*)name.as.ptr);
    m->global_count++;
    if (out_slot != NULL) *out_slot = slot;
}

JResult j_vm_module_global_index(JState* s, JValue module, JValue name,
                                 size_t* out, bool* found) {
    JModule* m = lang_module_checked(s, module);
    if (!lang_valid_string(name)) return JR_ERR_BAD_TAG;
    if (out == NULL || found == NULL) abort();
    for (size_t i = 0; i < m->global_count; ++i) {
        JValue existing;
        existing.tag = JV_STRING;
        existing.as.ptr = m->global_names[i];
        if (j_string_equal(s, name, existing)) {
            *out = i;
            *found = true;
            return JR_OK;
        }
    }
    *found = false;
    return JR_OK;
}

size_t j_vm_module_global_count(JState* s, JValue module) {
    return lang_module_checked(s, module)->global_count;
}

JValue j_vm_module_global_at(JState* s, JValue module, size_t slot) {
    JModule* m = lang_module_checked(s, module);
    if (slot >= m->global_count) abort();
    return m->globals[slot];
}

void j_vm_module_set_global(JState* s, JValue module, size_t slot, JValue v) {
    JModule* m = lang_module_checked(s, module);
    if (slot >= m->global_count) abort();
    m->globals[slot] = v;
}

/* ---- JBytecodeFunction extension (one-shot setters) ---- */

void j_vm_function_set_home(JState* s, JValue fn, JValue module) {
    JBytecodeFunction* f = lang_function_checked(s, fn);
    if (lang_run_active(s)) abort();
    if (f->home_set) abort();
    if (module.tag != JV_NULL && !lang_valid_module_handle(module)) abort();
    f->home = module;
    f->home_set = true;
}

void j_vm_function_set_variadic(JState* s, JValue fn) {
    JBytecodeFunction* f = lang_function_checked(s, fn);
    if (lang_run_active(s)) abort();
    if (f->variadic) abort();
    if (f->arity == 0) abort();
    f->variadic = true;
}

void j_vm_function_set_super_target(JState* s, JValue fn, JValue cls) {
    JBytecodeFunction* f = lang_function_checked(s, fn);
    if (lang_run_active(s)) abort();
    if (f->super_set) abort();
    if (cls.tag != JV_NULL && !lang_valid_class_handle(cls)) abort();
    f->super_target = cls;
    f->super_set = true;
}

JValue j_vm_function_home(JState* s, JValue fn) {
    return lang_function_checked(s, fn)->home;
}

bool j_vm_function_is_variadic(JState* s, JValue fn) {
    return lang_function_checked(s, fn)->variadic;
}

JValue j_vm_function_super_target(JState* s, JValue fn) {
    return lang_function_checked(s, fn)->super_target;
}

/* ---- OBJ_METHOD bound method ---- */

JValue j_lang_bound_method_new(JState* s, JValue fn, JValue receiver) {
    if (s == NULL) abort();
    if (!lang_valid_function_value(fn)) abort();
    if (receiver.tag == JV_NULL) abort();
    JPROF_INC(s, bound_methods_materialized);
    size_t mark = j_root_mark(s);
    j_root_push(s, &fn);
    j_root_push(s, &receiver);
    JBoundMethod* bm =
        (JBoundMethod*)gc_alloc_object(s, OBJ_METHOD, sizeof(JBoundMethod));
    bm->fn = fn;
    bm->receiver = receiver;
    j_root_restore(s, mark);
    JValue result;
    result.tag = JV_OBJECT;
    result.as.ptr = bm;
    return result;
}

/* ---- Deep structural value equality (JO_VALUE_EQ) ---- */

/* Language equality for an int/FLOAT pair in either int representation
 * (oracle value_equal arms
 * `Int(a), Float(b)` and `Float(a), Int(b)`): promote the integer to binary64
 * exactly like the oracle's bigint_to_f64 (round-to-nearest-even, overflow to
 * +/-infinity) and compare with IEEE ==. This makes 1 == 1.0, +0.0 == -0.0
 * and `9007199254740993 == 9007199254740992.0` true, and any comparison with
 * NaN false.  JV_INT(x) promotes through the same shared magnitude routine
 * as the old BigInt path, so both int representations behave identically.
 * The helper is only reached for an int/FLOAT tag mix.
 *
 * This is intentionally NOT part of j_value_equal: that function is the
 * tag-sensitive key/hash channel shared with JDict/JSet lookup and must stay
 * consistent with j_value_hash (oracle key_eq is tag-sensitive too). */
static bool lang_value_eq_bigint_float(JState* s, JValue bigint,
                                       JValue flt) {
    double promoted = j_bigint_to_double(s, bigint);
    return promoted == flt.as.f;
}

/* True iff the value is a language int in either representation. */
static bool lang_is_int(JValue v) {
    return v.tag == JV_INT || v.tag == JV_BIGINT;
}

JResult j_lang_value_eq(JState* s, JValue a, JValue b, size_t depth,
                        bool* out) {
    if (depth > (size_t)J_VALUE_EQ_MAX_DEPTH) return JR_ERR_RANGE;
    if (a.tag != b.tag) {
        if (lang_is_int(a) && b.tag == JV_FLOAT) {
            *out = lang_value_eq_bigint_float(s, a, b);
            return JR_OK;
        }
        if (a.tag == JV_FLOAT && lang_is_int(b)) {
            *out = lang_value_eq_bigint_float(s, b, a);
            return JR_OK;
        }
        /* Two ints in different representations compare numerically. */
        if (lang_is_int(a) && lang_is_int(b)) {
            *out = (j_bigint_cmp(s, a, b) == 0);
            return JR_OK;
        }
        *out = false;
        return JR_OK;
    }
    switch (a.tag) {
    case JV_NULL:
        *out = true;
        return JR_OK;
    case JV_BOOL:
        *out = (a.as.b == b.as.b);
        return JR_OK;
    case JV_FLOAT:
        /* Numeric == gives NaN != anything (including itself) and +0 == -0. */
        *out = (a.as.f == b.as.f);
        return JR_OK;
    case JV_INT:
        /* Same-tag immediates.  The mixed-representation pair was handled
         * by the cross-tag prelude above; same-tag BigInts go through
         * j_value_equal below. */
        *out = (a.as.i == b.as.i);
        return JR_OK;
    case JV_BIGINT:
    case JV_STRING:
        *out = j_value_equal(s, a, b);
        return JR_OK;
    case JV_RANGE:
        /* t4: Range is a value with structural equality on start/stop/step
         * (native extension; integers compare across representations). */
        *out = j_value_equal(s, a, b);
        return JR_OK;
    case JV_ARRAY: {
        if (a.as.ptr == NULL || b.as.ptr == NULL) {
            *out = false;
            return JR_OK;
        }
        const JArray* x = (const JArray*)a.as.ptr;
        const JArray* y = (const JArray*)b.as.ptr;
        if (x->len != y->len) {
            *out = false;
            return JR_OK;
        }
        for (size_t i = 0; i < x->len; ++i) {
            bool eq = false;
            JResult rc =
                j_lang_value_eq(s, x->items[i], y->items[i], depth + 1, &eq);
            if (rc != JR_OK) return rc;
            if (!eq) {
                *out = false;
                return JR_OK;
            }
        }
        *out = true;
        return JR_OK;
    }
    case JV_TUPLE: {
        if (a.as.ptr == NULL || b.as.ptr == NULL) {
            *out = false;
            return JR_OK;
        }
        const JTuple* x = (const JTuple*)a.as.ptr;
        const JTuple* y = (const JTuple*)b.as.ptr;
        if (x->len != y->len) {
            *out = false;
            return JR_OK;
        }
        for (size_t i = 0; i < x->len; ++i) {
            bool eq = false;
            JResult rc =
                j_lang_value_eq(s, x->items[i], y->items[i], depth + 1, &eq);
            if (rc != JR_OK) return rc;
            if (!eq) {
                *out = false;
                return JR_OK;
            }
        }
        *out = true;
        return JR_OK;
    }
    case JV_DICT: {
        if (a.as.ptr == NULL || b.as.ptr == NULL) {
            *out = false;
            return JR_OK;
        }
        const JDict* x = (const JDict*)a.as.ptr;
        const JDict* y = (const JDict*)b.as.ptr;
        if (x->len != y->len) {
            *out = false;
            return JR_OK;
        }
        for (size_t i = 0; i < x->len; ++i) {
            uint64_t h = 0;
            if (!j_value_hash(s, x->entries[i].key, &h)) {
                *out = false;
                return JR_OK;
            }
            const JValue* other = NULL;
            for (size_t j = 0; j < y->len; ++j) {
                if (y->entries[j].hash == h &&
                    j_value_equal(s, y->entries[j].key,
                                  x->entries[i].key)) {
                    other = &y->entries[j].value;
                    break;
                }
            }
            if (other == NULL) {
                *out = false;
                return JR_OK;
            }
            bool eq = false;
            JResult rc = j_lang_value_eq(s, x->entries[i].value, *other,
                                         depth + 1, &eq);
            if (rc != JR_OK) return rc;
            if (!eq) {
                *out = false;
                return JR_OK;
            }
        }
        *out = true;
        return JR_OK;
    }
    case JV_SET: {
        if (a.as.ptr == NULL || b.as.ptr == NULL) {
            *out = false;
            return JR_OK;
        }
        const JSet* x = (const JSet*)a.as.ptr;
        const JSet* y = (const JSet*)b.as.ptr;
        if (x->len != y->len) {
            *out = false;
            return JR_OK;
        }
        for (size_t i = 0; i < x->len; ++i) {
            uint64_t h = 0;
            if (!j_value_hash(s, x->entries[i].key, &h)) {
                *out = false;
                return JR_OK;
            }
            bool found = false;
            for (size_t j = 0; j < y->len; ++j) {
                if (y->entries[j].hash == h &&
                    j_value_equal(s, y->entries[j].key,
                                  x->entries[i].key)) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                *out = false;
                return JR_OK;
            }
        }
        *out = true;
        return JR_OK;
    }
    case JV_OBJECT: {
        /* Closures batch 6: two bound methods are equal when their target
         * function handles are equal and their receivers are equal (the
         * tag-sensitive identity channel - never a deep structural compare
         * for object receivers). Every other object pair (including
         * closures, plain instances, class/module/throwable handles) keeps
         * the pre-existing pointer-identity rule. */
        if (a.as.ptr != NULL && b.as.ptr != NULL &&
            ((JGcObject*)a.as.ptr)->kind == OBJ_METHOD &&
            ((JGcObject*)b.as.ptr)->kind == OBJ_METHOD) {
            const JBoundMethod* x = (const JBoundMethod*)a.as.ptr;
            const JBoundMethod* y = (const JBoundMethod*)b.as.ptr;
            *out = j_value_equal(s, x->fn, y->fn) &&
                   j_value_equal(s, x->receiver, y->receiver);
            return JR_OK;
        }
        *out = (a.as.ptr == b.as.ptr);
        return JR_OK;
    }
    default:
        /* Everything else (functions, callables, tasks, bytecode functions):
         * pointer identity. */
        *out = (a.as.ptr == b.as.ptr);
        return JR_OK;
    }
}

/* ====================================================================== */
/* t4: Range helpers (JV_RANGE / OBJ_RANGE)                               */
/* ====================================================================== */

JValue j_range_new(JState* s, JValue start, JValue stop, JValue step) {
    JValue out;
    JRange* rg;
    size_t mark;
    if (s == NULL) {
        abort();
    }
    if (!j_value_is_int(start) || !j_value_is_int(stop) ||
        !j_value_is_int(step)) {
        abort();
    }
    /* Normal form: a small BigInt collapses to a JV_INT immediate; a small
     * immediate stays untouched (no boxing). */
    start = j_value_normalize_int(s, start);
    stop = j_value_normalize_int(s, stop);
    step = j_value_normalize_int(s, step);
    /* step == 0 is rejected by the language-level Range(...) lowering with a
     * catchable ValueError before range.new is called; reaching here with a
     * zero step is a programming error. */
    if (j_bigint_cmp(s, step, j_value_int(0)) == 0) {
        abort();
    }
    mark = j_root_mark(s);
    j_root_push(s, &start);
    j_root_push(s, &stop);
    j_root_push(s, &step);
    rg = (JRange*)gc_alloc_object(s, OBJ_RANGE, sizeof(JRange));
    rg->start = start;
    rg->stop = stop;
    rg->step = step;
    j_root_restore(s, mark);
    out.tag = JV_RANGE;
    out.as.ptr = rg;
    return out;
}

JValue j_range_len(JState* s, JValue range) {
    const JRange* rg;
    JValue zero = j_value_int(0);
    JValue one = j_value_int(1);
    JValue diff;
    JValue dec;
    JValue q;
    JValue rem;
    JValue res;
    size_t mark;
    if (s == NULL) {
        abort();
    }
    if (range.tag != JV_RANGE || range.as.ptr == NULL) {
        abort();
    }
    mark = j_root_mark(s);
    j_root_push(s, &range);
    rg = (const JRange*)range.as.ptr;
    if (j_bigint_cmp(s, rg->step, zero) > 0) {
        if (j_bigint_cmp(s, rg->start, rg->stop) >= 0) {
            j_root_restore(s, mark);
            return zero; /* empty: len = 0 (JV_INT 0) */
        }
        diff = j_bigint_sub(s, rg->stop, rg->start);
        j_root_push(s, &diff);
        dec = j_bigint_sub(s, diff, one);
        j_root_push(s, &dec);
        if (j_bigint_divmod(s, dec, rg->step, &q, &rem) != JR_OK) {
            abort();
        }
        j_root_push(s, &q);
        res = j_bigint_add(s, q, one);
    } else {
        JValue den;
        if (j_bigint_cmp(s, rg->start, rg->stop) <= 0) {
            j_root_restore(s, mark);
            return zero; /* empty: len = 0 (JV_INT 0) */
        }
        diff = j_bigint_sub(s, rg->start, rg->stop);
        j_root_push(s, &diff);
        dec = j_bigint_sub(s, diff, one);
        j_root_push(s, &dec);
        den = j_bigint_sub(s, zero, rg->step); /* -step > 0 */
        j_root_push(s, &den);
        if (j_bigint_divmod(s, dec, den, &q, &rem) != JR_OK) {
            abort();
        }
        j_root_push(s, &q);
        res = j_bigint_add(s, q, one);
    }
    j_root_restore(s, mark);
    return res;
}

bool j_range_contains(JState* s, JValue range, JValue value) {
    const JRange* rg;
    JValue zero = j_value_int(0);
    JValue diff;
    JValue rem;
    size_t mark;
    if (s == NULL) {
        abort();
    }
    if (range.tag != JV_RANGE || range.as.ptr == NULL) {
        abort();
    }
    if (!j_value_is_int(value)) {
        return false;
    }
    rg = (const JRange*)range.as.ptr;
    if (j_bigint_cmp(s, rg->step, zero) > 0) {
        if (j_bigint_cmp(s, value, rg->start) < 0) return false;
        if (j_bigint_cmp(s, value, rg->stop) >= 0) return false;
    } else {
        if (j_bigint_cmp(s, value, rg->start) > 0) return false;
        if (j_bigint_cmp(s, value, rg->stop) <= 0) return false;
    }
    /* (value - start) % step == 0 (floor modulo; exact zero test). */
    mark = j_root_mark(s);
    j_root_push(s, &range);
    j_root_push(s, &value);
    diff = j_bigint_sub(s, value, rg->start);
    j_root_push(s, &diff);
    if (j_bigint_mod(s, diff, rg->step, &rem) != JR_OK) {
        j_root_restore(s, mark);
        return false;
    }
    j_root_restore(s, mark);
    return j_bigint_cmp(s, rem, zero) == 0;
}

JResult j_range_index(JState* s, JValue range, JValue idx, JValue* out) {
    const JRange* rg;
    JValue zero = j_value_int(0);
    JValue len;
    JValue prod;
    JValue res;
    size_t mark;
    if (s == NULL || out == NULL) {
        abort();
    }
    if (range.tag != JV_RANGE || range.as.ptr == NULL) {
        abort();
    }
    /* Frozen order: tag -> negative -> out of range (same channel as the
     * array index opcode).  Positive indices are arbitrary precision: any
     * language int below len(r) succeeds (RNG-P-03 §15.1 ruling). */
    if (!j_value_is_int(idx)) {
        return JR_ERR_BAD_TAG;
    }
    if (j_bigint_cmp(s, idx, zero) < 0) {
        return JR_ERR_BAD_VALUE;
    }
    mark = j_root_mark(s);
    j_root_push(s, &range);
    j_root_push(s, &idx);
    len = j_range_len(s, range);
    j_root_push(s, &len);
    if (j_bigint_cmp(s, idx, len) >= 0) {
        j_root_restore(s, mark);
        return JR_ERR_RANGE;
    }
    rg = (const JRange*)range.as.ptr;
    prod = j_bigint_mul(s, idx, rg->step);
    j_root_push(s, &prod);
    res = j_bigint_add(s, rg->start, prod);
    j_root_restore(s, mark);
    *out = res;
    return JR_OK;
}
