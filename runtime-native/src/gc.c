#include "runtime_internal.h"
#include <stdio.h>
#include <stdlib.h>

/* Out-of-memory policy (contract section 5.1): report one line and abort. */
void j_rt_oom(void) {
    fputs("jadeer_rt: out of memory\n", stderr);
    abort();
}

/* Allocate an object and insert it at the head of the object list. */
JGcObject* gc_alloc_object(JState* s, JObjKind kind, size_t size) {
    if (s == NULL) {
        abort();
    }
    /* Under the stress option every allocation first runs a full collection.
     * The new object is created after the collection, so it is not swept. */
    if (s->gc_stress) {
        j_gc_collect(s);
    }

    JGcObject* obj = (JGcObject*)calloc(1, size);
    if (obj == NULL) {
        j_rt_oom();
    }

    obj->kind = (uint32_t)kind;
    obj->size = (uint32_t)size;
    obj->mark = 0;
    obj->next = s->object;
    s->object = obj;
    s->object_count++;
    return obj;
}

/* Release any separately allocated payload owned by an object, then the
 * object itself. The caller is responsible for unlinking it from the list. */
static void gc_destroy_object(JState* s, JGcObject* obj) {
    switch ((JObjKind)obj->kind) {
    case OBJ_ARRAY: {
        JArray* arr = (JArray*)obj;
        free(arr->items);
        break;
    }
    case OBJ_BIGINT: {
        JBigInt* big = (JBigInt*)obj;
        free(big->limbs);
        break;
    }
    case OBJ_STRING: {
        JString* str = (JString*)obj;
        free(str->data);
        free(str->cp_offsets);
        break;
    }
    case OBJ_TUPLE:
        /* Items are inline in the tuple allocation; free(obj) below handles
         * the whole object. */
        break;
    case OBJ_DICT: {
        JDict* dict = (JDict*)obj;
        free(dict->entries);
        free(dict->index);
        break;
    }
    case OBJ_SET: {
        JSet* set = (JSet*)obj;
        free(set->entries);
        free(set->index);
        break;
    }
    case OBJ_CLASS: {
        /* name, base and the field-name JStrings are separate GC objects;
         * the pointer buffers owned by this class are released here. */
        JClass* cls = (JClass*)obj;
        free(cls->own_field_names);
        free(cls->method_names);
        free(cls->method_fns);
        free(cls->static_names);
        free(cls->static_values);
        free(cls->trait_names);
        free(cls->interfaces);
        break;
    }
    case OBJ_OBJECT: {
        JObject* inst = (JObject*)obj;
        free(inst->fields);
        break;
    }
    case OBJ_FUNCTION:
    case OBJ_CALLABLE:
    case OBJ_THROWABLE:
    case OBJ_METHOD:
        /* No additional buffers; all children are GC-managed objects that
         * are destroyed through their own list entries. */
        break;
    case OBJ_BYTECODE_FN: {
        JBytecodeFunction* fn = (JBytecodeFunction*)obj;
        free(fn->constants);
        free(fn->code);
        free(fn->line_table);
        free(fn->ex_table);
        break;
    }
    case OBJ_MODULE: {
        JModule* module = (JModule*)obj;
        free(module->functions);
        free(module->globals);
        free(module->global_names);
        break;
    }
    case OBJ_TASK: {
        JTask* task = (JTask*)obj;
        free(task->args);
        if (task->snap != NULL) {
            JTaskSnapshot* snap = task->snap;
            /* Drop the snapshot buffer-roots before the buffers disappear so
             * the registry never keeps a dangling base pointer. */
            if (snap->stack_root != 0) j_root_buffer_drop(s, snap->stack_root);
            if (snap->ex_root != 0) j_root_buffer_drop(s, snap->ex_root);
            if (snap->ret_root != 0) j_root_buffer_drop(s, snap->ret_root);
            if (snap->act_root != 0) j_root_buffer_drop(s, snap->act_root);
            free(snap->stack);
            free(snap->frames);
            free(snap->pending_ex);
            free(snap->pending_ret);
            free(snap->acts);
            free(snap->act_values);
            free(snap);
        }
        if (task->waiter_root != 0) j_root_buffer_drop(s, task->waiter_root);
        free(task->waiters);
        break;
    }
    default:
        break;
    }
    free(obj);
}

JState* j_rt_new(void) {
    return (JState*)calloc(1, sizeof(JState));
}

void j_rt_free(JState* s) {
    if (s == NULL) return;
    if (s->vm.running) {
        /* Freeing the runtime from inside a VM run is a programming error. */
        abort();
    }

    JGcObject* obj = s->object;
    while (obj != NULL) {
        JGcObject* next = obj->next;
        gc_destroy_object(s, obj);
        obj = next;
    }

    s->object = NULL;
    s->object_count = 0;

    free(s->vm.stack);
    free(s->vm.frames);
    free(s->vm.pending_ex);
    free(s->vm.pending_ret);
    free(s->vm.acts);
    free(s->vm.act_values);
    free(s->buffers);
    free(s->roots.items);
    free(s->tasks.items);
    free(s);
}

size_t j_root_mark(JState* s) {
    return s->roots.len;
}

void j_root_push(JState* s, JValue* slot) {
    if (s->roots.len == s->roots.cap) {
        size_t new_cap = (s->roots.cap == 0) ? 8 : s->roots.cap * 2;
        JValue** new_items =
            (JValue**)realloc(s->roots.items, new_cap * sizeof(JValue*));
        if (new_items == NULL) {
            j_rt_oom();
        }
        s->roots.items = new_items;
        s->roots.cap = new_cap;
    }
    s->roots.items[s->roots.len++] = slot;
}

void j_root_restore(JState* s, size_t mark) {
    if (mark > s->roots.len) {
        abort();
    }
    s->roots.len = mark;
}

static void gc_clear_marks(JState* s) {
    JGcObject* obj = s->object;
    while (obj != NULL) {
        obj->mark = 0;
        obj = obj->next;
    }
}

static void gc_mark_value(JState* s, const JValue* v);

static bool j_value_is_gc_object(const JValue* v) {
    switch (v->tag) {
    case JV_INT:
    case JV_STRING:
    case JV_BIGINT:
    case JV_ARRAY:
    case JV_TUPLE:
    case JV_DICT:
    case JV_SET:
    case JV_OBJECT:
    case JV_FUNCTION:
    case JV_CALLABLE:
    case JV_TASK:
    case JV_BYTECODE_FN:
        return true;
    case JV_NULL:
    case JV_BOOL:
    case JV_FLOAT:
    default:
        return false;
    }
}

static void gc_mark_object(JState* s, JGcObject* obj) {
    if (obj == NULL || obj->mark != 0) return;

    obj->mark = 1;

    switch ((JObjKind)obj->kind) {
    case OBJ_ARRAY: {
        JArray* arr = (JArray*)obj;
        for (size_t i = 0; i < arr->len; ++i) {
            gc_mark_value(s, &arr->items[i]);
        }
        break;
    }
    case OBJ_TUPLE: {
        JTuple* tuple = (JTuple*)obj;
        for (size_t i = 0; i < tuple->len; ++i) {
            gc_mark_value(s, &tuple->items[i]);
        }
        break;
    }
    case OBJ_DICT: {
        JDict* dict = (JDict*)obj;
        for (size_t i = 0; i < dict->len; ++i) {
            gc_mark_value(s, &dict->entries[i].key);
            gc_mark_value(s, &dict->entries[i].value);
        }
        break;
    }
    case OBJ_SET: {
        JSet* set = (JSet*)obj;
        for (size_t i = 0; i < set->len; ++i) {
            gc_mark_value(s, &set->entries[i].key);
        }
        break;
    }
    case OBJ_CLASS: {
        JClass* cls = (JClass*)obj;
        if (cls->name != NULL) {
            JValue name;
            name.tag = JV_STRING;
            name.as.ptr = cls->name;
            gc_mark_value(s, &name);
        }
        if (cls->base != NULL) {
            /* Mark the immediate base only; the base's own mark recursion
             * walks the rest of the chain. */
            JValue base;
            base.tag = JV_OBJECT;
            base.as.ptr = cls->base;
            gc_mark_value(s, &base);
        }
        for (size_t i = 0; i < cls->own_field_count; ++i) {
            JValue field_name;
            field_name.tag = JV_STRING;
            field_name.as.ptr = cls->own_field_names[i];
            gc_mark_value(s, &field_name);
        }
        /* RN-I-A appended metadata buffers. */
        for (size_t i = 0; i < cls->method_count; ++i) {
            JValue method_name;
            method_name.tag = JV_STRING;
            method_name.as.ptr = cls->method_names[i];
            gc_mark_value(s, &method_name);
            gc_mark_value(s, &cls->method_fns[i]);
        }
        for (size_t i = 0; i < cls->static_count; ++i) {
            JValue static_name;
            static_name.tag = JV_STRING;
            static_name.as.ptr = cls->static_names[i];
            gc_mark_value(s, &static_name);
            gc_mark_value(s, &cls->static_values[i]);
        }
        for (size_t i = 0; i < cls->trait_count; ++i) {
            JValue trait_name;
            trait_name.tag = JV_STRING;
            trait_name.as.ptr = cls->trait_names[i];
            gc_mark_value(s, &trait_name);
        }
        if (cls->interfaces != NULL) {
            for (size_t i = 0; i < cls->interface_count; ++i) {
                JValue iface;
                iface.tag = JV_OBJECT;
                iface.as.ptr = cls->interfaces[i];
                gc_mark_value(s, &iface);
            }
        }
        break;
    }
    case OBJ_OBJECT: {
        JObject* inst = (JObject*)obj;
        if (inst->class != NULL) {
            JValue cls;
            cls.tag = JV_OBJECT;
            cls.as.ptr = inst->class;
            gc_mark_value(s, &cls);
            for (size_t i = 0; i < inst->class->field_count; ++i) {
                gc_mark_value(s, &inst->fields[i]);
            }
        }
        break;
    }
    case OBJ_FUNCTION: {
        JFunction* fn = (JFunction*)obj;
        if (fn->name != NULL) {
            JValue name;
            name.tag = JV_STRING;
            name.as.ptr = fn->name;
            gc_mark_value(s, &name);
        }
        break;
    }
    case OBJ_CALLABLE: {
        JCallable* cal = (JCallable*)obj;
        if (cal->fn != NULL) {
            JValue fn;
            fn.tag = JV_FUNCTION;
            fn.as.ptr = cal->fn;
            gc_mark_value(s, &fn);
        }
        gc_mark_value(s, &cal->receiver);
        break;
    }
    case OBJ_BYTECODE_FN: {
        JBytecodeFunction* fn = (JBytecodeFunction*)obj;
        if (fn->name != NULL) {
            JValue name;
            name.tag = JV_STRING;
            name.as.ptr = fn->name;
            gc_mark_value(s, &name);
        }
        if (fn->constants != NULL) {
            for (size_t i = 0; i < fn->const_count; ++i) {
                gc_mark_value(s, &fn->constants[i]);
            }
        }
        /* RN-I-A appended handles: home module and LOAD_SUPER start class. */
        gc_mark_value(s, &fn->home);
        gc_mark_value(s, &fn->super_target);
        break;
    }
    case OBJ_MODULE: {
        JModule* module = (JModule*)obj;
        if (module->name != NULL) {
            JValue name;
            name.tag = JV_STRING;
            name.as.ptr = module->name;
            gc_mark_value(s, &name);
        }
        if (module->functions != NULL) {
            for (size_t i = 0; i < module->function_count; ++i) {
                gc_mark_value(s, &module->functions[i]);
            }
        }
        for (size_t i = 0; i < module->global_count; ++i) {
            gc_mark_value(s, &module->globals[i]);
            JValue global_name;
            global_name.tag = JV_STRING;
            global_name.as.ptr = module->global_names[i];
            gc_mark_value(s, &global_name);
        }
        break;
    }
    case OBJ_THROWABLE: {
        JThrowable* th = (JThrowable*)obj;
        if (th->cls != NULL) {
            JValue cls;
            cls.tag = JV_OBJECT;
            cls.as.ptr = th->cls;
            gc_mark_value(s, &cls);
        }
        if (th->message != NULL) {
            JValue message;
            message.tag = JV_STRING;
            message.as.ptr = th->message;
            gc_mark_value(s, &message);
        }
        gc_mark_value(s, &th->cause);
        break;
    }
    case OBJ_TASK: {
        JTask* task = (JTask*)obj;
        if (task->fn != NULL) {
            JValue fn;
            fn.tag = JV_BYTECODE_FN;
            fn.as.ptr = task->fn;
            gc_mark_value(s, &fn);
        }
        if (task->args != NULL) {
            for (size_t i = 0; i < task->argc; ++i) {
                gc_mark_value(s, &task->args[i]);
            }
        }
        gc_mark_value(s, &task->result);
        gc_mark_value(s, &task->exception);
        gc_mark_value(s, &task->wait_target);
        if (task->waiters != NULL) {
            for (size_t i = 0; i < task->waiter_len; ++i) {
                gc_mark_value(s, &task->waiters[i]);
            }
        }
        gc_mark_value(s, &task->resume_value);
        break;
    }
    case OBJ_METHOD: {
        JBoundMethod* bm = (JBoundMethod*)obj;
        gc_mark_value(s, &bm->fn);
        gc_mark_value(s, &bm->receiver);
        break;
    }
    default:
        break;
    }
}

static void gc_mark_value(JState* s, const JValue* v) {
    if (v == NULL) return;
    if (!j_value_is_gc_object(v)) return;

    JGcObject* obj = (JGcObject*)v->as.ptr;
    gc_mark_object(s, obj);
}

static void gc_mark_roots(JState* s) {
    for (size_t i = 0; i < s->roots.len; ++i) {
        JValue* slot = s->roots.items[i];
        if (slot != NULL) {
            gc_mark_value(s, slot);
        }
    }
    /* Unconditional buffer roots: VM buffers, the ready FIFO and host roots. */
    for (size_t i = 0; i < s->buffer_len; ++i) {
        JRootBuffer* buffer = &s->buffers[i];
        if (!buffer->used || buffer->base == NULL || buffer->owner != NULL) {
            continue;
        }
        JValue* slots = *buffer->base;
        if (slots == NULL) continue;
        for (size_t j = 0; j < buffer->count; ++j) {
            gc_mark_value(s, &slots[j]);
        }
    }
    /* RN-F conditional buffer roots (task snapshots and waiter lists): their
     * values are roots only while the owning task is itself reachable.  This
     * keeps parked snapshots alive under stress and still lets an unreachable
     * wait graph (which may cycle through waiter/wait_target edges) be swept.
     * Repeat to a fixpoint because a conditional buffer may reach another
     * task whose own conditional buffers have not been scanned yet. */
    for (size_t pass = 0; pass <= s->buffer_len; ++pass) {
        for (size_t i = 0; i < s->buffer_len; ++i) {
            JRootBuffer* buffer = &s->buffers[i];
            if (!buffer->used || buffer->base == NULL ||
                buffer->owner == NULL) {
                continue;
            }
            if (buffer->owner->mark == 0) continue;
            JValue* slots = *buffer->base;
            if (slots == NULL) continue;
            for (size_t j = 0; j < buffer->count; ++j) {
                gc_mark_value(s, &slots[j]);
            }
        }
    }
}

/* Resolve a buffer-root handle (1-based) to its registry slot. */
static JRootBuffer* root_buffer_at(JState* s, size_t handle) {
    if (s == NULL || handle == 0) abort();
    size_t idx = handle - 1;
    if (idx >= s->buffer_len || !s->buffers[idx].used) abort();
    return &s->buffers[idx];
}

size_t j_root_buffer(JState* s, JValue** base, size_t count) {
    if (s == NULL || base == NULL) abort();

    size_t idx = s->buffer_len;
    for (size_t i = 0; i < s->buffer_len; ++i) {
        if (!s->buffers[i].used) {
            idx = i;
            break;
        }
    }
    if (idx == s->buffer_len) {
        if (s->buffer_len == s->buffer_cap) {
            size_t new_cap = (s->buffer_cap == 0) ? 4 : s->buffer_cap * 2;
            if (new_cap < s->buffer_cap) j_rt_oom();
            JRootBuffer* grown =
                (JRootBuffer*)realloc(s->buffers, new_cap * sizeof(JRootBuffer));
            if (grown == NULL) j_rt_oom();
            s->buffers = grown;
            s->buffer_cap = new_cap;
        }
        s->buffer_len++;
    }
    s->buffers[idx].base = base;
    s->buffers[idx].count = count;
    s->buffers[idx].used = true;
    s->buffers[idx].owner = NULL;
    return idx + 1;
}

void j_root_buffer_set(JState* s, size_t handle, size_t count) {
    JRootBuffer* buffer = root_buffer_at(s, handle);
    buffer->count = count;
}

void j_root_buffer_drop(JState* s, size_t handle) {
    JRootBuffer* buffer = root_buffer_at(s, handle);
    buffer->base = NULL;
    buffer->count = 0;
    buffer->used = false;
    buffer->owner = NULL;
}

static void gc_sweep(JState* s) {
    JGcObject* pre = NULL;
    JGcObject* obj = s->object;

    while (obj != NULL) {
        JGcObject* next = obj->next;

        if (obj->mark != 0) {
            obj->mark = 0;
            pre = obj;
        } else {
            if (pre != NULL) {
                pre->next = next;
            } else {
                s->object = next;
            }
            gc_destroy_object(s, obj);
            if (s->object_count > 0) {
                s->object_count--;
            }
        }
        obj = next;
    }
}

void j_gc_collect(JState* s) {
    if (s == NULL) return;

    gc_clear_marks(s);
    gc_mark_roots(s);
    gc_sweep(s);
}

void j_gc_set_stress(JState* s, bool enabled) {
    if (s != NULL) {
        s->gc_stress = enabled;
    }
}

size_t j_gc_object_count(const JState* s) {
    return s != NULL ? s->object_count : 0;
}
