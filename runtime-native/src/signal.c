#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* ======================================================================== */
/* signal batch v1 (t4) - object-owned signal connection tables            */
/*                                                                          */
/* Contract: docs/JADEER_SIGNAL_CONTRACT.md sections 5.1-5.3, 6 and 8.3.   */
/*                                                                          */
/* The four primitives below back the four append-only host builtins        */
/* signal.connect (97), signal.disconnect (98), signal.is_connected (99)     */
/* and signal.snapshot (100).  They never create a GC object except for a    */
/* snapshot's result Array, never add a JTag/JObjKind/opcode, and never      */
/* install a global root: connection state is reachable only through its     */
/* owning JObject (gc.c traces it from the OBJ_OBJECT branch).               */
/* ======================================================================== */

/* A handle is a usable object receiver iff it is a JV_OBJECT whose GC header
 * says OBJ_OBJECT.  Anything else is a defensive error, never an abort. */
static bool signal_object_ok(JValue v) {
    if (v.tag != JV_OBJECT || v.as.ptr == NULL) {
        return false;
    }
    return ((JGcObject*)v.as.ptr)->kind == OBJ_OBJECT;
}

/* A signal name must be a valid JString handle. */
static bool signal_name_ok(JValue v) {
    if (v.tag != JV_STRING || v.as.ptr == NULL) {
        return false;
    }
    return ((JGcObject*)v.as.ptr)->kind == OBJ_STRING;
}

/* The language callable representations (identical to JO_IS_CALLABLE):
 * a bytecode-function value, a bound method (OBJ_METHOD) or a closure
 * (OBJ_CLOSURE).  Host JV_FUNCTION / JV_CALLABLE values are not language
 * callables and are rejected.  Never dereferences an invalid pointer beyond
 * the GC header. */
static bool signal_handler_ok(JValue v) {
    if (v.tag == JV_BYTECODE_FN) {
        if (v.as.ptr == NULL) {
            return false;
        }
        return ((JGcObject*)v.as.ptr)->kind == OBJ_BYTECODE_FN;
    }
    if (v.tag == JV_OBJECT && v.as.ptr != NULL) {
        uint32_t kind = ((JGcObject*)v.as.ptr)->kind;
        return kind == OBJ_METHOD || kind == OBJ_CLOSURE;
    }
    return false;
}

/* Wrap the stored name pointer as a JV_STRING handle for j_string_equal. */
static JValue signal_name_handle(const JSignalEntry* entry) {
    JValue name;
    name.tag = JV_STRING;
    name.as.ptr = entry->name;
    return name;
}

/* Closures-contract equality for two handler values: bytecode-function
 * identity, bound-method (fn, receiver identity), closure object identity,
 * and never equal across kinds.  j_lang_value_eq is the same deep language
 * equality used by JO_VALUE_EQ, so signal matching and `==` agree.  For
 * handler values it only ever inspects object handles, so the depth-0 call
 * cannot fail; a defensive non-OK code is propagated to the caller. */
static JResult signal_handler_equal(JState* s, JValue a, JValue b,
                                    bool* out) {
    return j_lang_value_eq(s, a, b, (size_t)0, out);
}

/* Make room for at least `need` entries.  The table and its buffer are plain
 * malloc storage accounted like other persistent payloads (j_gc_account only
 * updates counters; it never triggers a collection).  On failure abort via
 * the runtime's standard OOM path. */
static void signal_table_reserve(JState* s, JObject* obj, size_t need) {
    JSignalTable* table = obj->signals;
    size_t new_cap;
    JSignalEntry* grown;

    if (table == NULL) {
        table = (JSignalTable*)malloc(sizeof(JSignalTable));
        if (table == NULL) {
            j_rt_oom();
        }
        table->entries = NULL;
        table->len = 0;
        table->cap = 0;
        obj->signals = table;
        j_gc_account(s, sizeof(JSignalTable));
    }
    if (need <= table->cap) {
        return;
    }
    new_cap = (table->cap == 0) ? 4u : table->cap;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2u) {
            j_rt_oom();
        }
        new_cap *= 2u;
    }
    if (new_cap > SIZE_MAX / sizeof(JSignalEntry)) {
        j_rt_oom();
    }
    grown = (JSignalEntry*)realloc(table->entries,
                                   new_cap * sizeof(JSignalEntry));
    if (grown == NULL) {
        j_rt_oom();
    }
    j_gc_account(s, (new_cap - table->cap) * sizeof(JSignalEntry));
    table->entries = grown;
    table->cap = new_cap;
}

JResult j_signal_connect(JState* s, JValue obj, JValue name, JValue handler) {
    JObject* inst;
    JSignalTable* table;

    if (s == NULL) {
        abort();
    }
    if (!signal_object_ok(obj) || !signal_name_ok(name)) {
        return JR_ERR_BAD_TAG;
    }
    if (!signal_handler_ok(handler)) {
        return JR_ERR_BAD_ARG;
    }
    inst = (JObject*)obj.as.ptr;
    signal_table_reserve(s, inst, (inst->signals != NULL ? inst->signals->len
                                                          : 0u) + 1u);
    table = inst->signals;
    table->entries[table->len].name = (JString*)name.as.ptr;
    table->entries[table->len].handler = handler;
    table->len++;
    return JR_OK;
}

JResult j_signal_disconnect(JState* s, JValue obj, JValue name, JValue handler) {
    JObject* inst;
    JSignalTable* table;
    size_t i;

    if (s == NULL) {
        abort();
    }
    if (!signal_object_ok(obj) || !signal_name_ok(name)) {
        return JR_ERR_BAD_TAG;
    }
    if (!signal_handler_ok(handler)) {
        return JR_ERR_BAD_ARG;
    }
    inst = (JObject*)obj.as.ptr;
    table = inst->signals;
    if (table == NULL) {
        return JR_OK;
    }
    for (i = 0; i < table->len; ++i) {
        bool equal = false;
        JResult rc;
        if (!j_string_equal(s, signal_name_handle(&table->entries[i]), name)) {
            continue;
        }
        rc = signal_handler_equal(s, table->entries[i].handler, handler,
                                  &equal);
        if (rc != JR_OK) {
            return rc;
        }
        if (!equal) {
            continue;
        }
        /* Remove exactly the first match, keeping the relative order of all
         * remaining entries (both of this signal and of every other name). */
        if (i + 1u < table->len) {
            memmove(&table->entries[i], &table->entries[i + 1u],
                    (table->len - i - 1u) * sizeof(JSignalEntry));
        }
        table->len--;
        return JR_OK;
    }
    return JR_OK;
}

JResult j_signal_is_connected(JState* s, JValue obj, JValue name,
                              JValue handler, JValue* out) {
    JObject* inst;
    JSignalTable* table;
    size_t i;

    if (s == NULL || out == NULL) {
        abort();
    }
    if (!signal_object_ok(obj) || !signal_name_ok(name)) {
        return JR_ERR_BAD_TAG;
    }
    if (!signal_handler_ok(handler)) {
        return JR_ERR_BAD_ARG;
    }
    inst = (JObject*)obj.as.ptr;
    table = inst->signals;
    if (table != NULL) {
        for (i = 0; i < table->len; ++i) {
            bool equal = false;
            JResult rc;
            if (!j_string_equal(s, signal_name_handle(&table->entries[i]),
                                name)) {
                continue;
            }
            rc = signal_handler_equal(s, table->entries[i].handler, handler,
                                      &equal);
            if (rc != JR_OK) {
                return rc;
            }
            if (equal) {
                *out = j_value_bool(true);
                return JR_OK;
            }
        }
    }
    *out = j_value_bool(false);
    return JR_OK;
}

JResult j_signal_snapshot(JState* s, JValue obj, JValue name, JValue* out) {
    JObject* inst;
    JSignalTable* table;
    JValue snapshot;
    size_t mark;
    size_t i;

    if (s == NULL || out == NULL) {
        abort();
    }
    if (!signal_object_ok(obj) || !signal_name_ok(name)) {
        return JR_ERR_BAD_TAG;
    }
    inst = (JObject*)obj.as.ptr;
    table = inst->signals;

    /* The fresh Array is the only allocation.  j_array_new runs its stress /
     * automatic collection BEFORE allocating the node, and j_array_push only
     * grows the C item buffer (never a GC safe point); rooting the Array
     * right after creation nevertheless keeps the window safe against any
     * future change that allocates while the snapshot is being filled.  The
     * obj/name arguments are rooted by j_function_call for the whole host
     * call, so every handler read out of the table stays reachable. */
    mark = j_root_mark(s);
    snapshot = j_array_new(s);
    j_root_push(s, &snapshot);
    if (table != NULL) {
        for (i = 0; i < table->len; ++i) {
            if (j_string_equal(s, signal_name_handle(&table->entries[i]),
                               name)) {
                j_array_push(s, snapshot, table->entries[i].handler);
            }
        }
    }
    j_root_restore(s, mark);
    *out = snapshot;
    return JR_OK;
}

void j_signal_table_destroy(JObject* obj) {
    JSignalTable* table;
    if (obj == NULL) {
        abort();
    }
    table = obj->signals;
    if (table == NULL) {
        return;
    }
    free(table->entries);
    free(table);
    obj->signals = NULL;
}
