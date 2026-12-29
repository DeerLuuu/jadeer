#include "runtime_internal.h"
#include "rtf_log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* VM v3 profiling (Phase 0): the public per-kind arrays are sized
 * J_GC_STATS_KINDS and indexed by the internal JObjKind. */
_Static_assert(J_GC_STATS_KINDS == (unsigned)J_GC_KIND_MAX,
               "J_GC_STATS_KINDS must equal J_GC_KIND_MAX");

/* ====================================================================== */
/* Automatic garbage collection — JADEER_AUTO_GC_CONTRACT v1              */
/*                                                                        */
/* Trigger: the only safe point is gc_alloc_object (GC-B-2 / GC-S-1); the  */
/* policy is the frozen double-counter OR rule (GC-B-5) with adaptive      */
/* thresholds recomputed after every collection.  Marking uses an explicit */
/* work stack (R-MARK-2: no unbounded C recursion) with epoch marks so     */
/* sweep needs no pre-clearing pass (R-MARK-1).  Swept fixed-size nodes    */
/* are recycled through per-kind free lists (R-PERF-1) when the build      */
/* enables JADEER_GC_REUSE (R-PERF-2).  GC objects never move (GC-S-5).    */
/* ====================================================================== */

/* Out-of-memory policy (contract section 5.1): report one line and abort. */
void j_rt_oom(void) {
    fputs("jadeer_rt: out of memory\n", stderr);
    abort();
}

/* ---- Build-time node-reuse switch (R-PERF-1 / R-PERF-2) ---------------
 * CMake defines JADEER_GC_REUSE=1/0 for jadeer_rt (ON by default except in
 * Debug configurations).  Without the definition (probes and other
 * out-of-tree builds) reuse stays off, so every swept node is returned to
 * the C allocator for full sanitizer visibility. */
#ifndef JADEER_GC_REUSE
#define JADEER_GC_REUSE 0
#endif
#if JADEER_GC_REUSE
#define GC_REUSE 1
#else
#define GC_REUSE 0
#endif

/* R-ASAN-1: with reuse enabled under a sanitizer, free-list nodes are
 * poisoned while parked so use-after-free stays detectable.  Only the
 * payload region after the JGcObject header is poisoned: the header's
 * next pointer links the free list and must stay readable. */
#if GC_REUSE
#if defined(__SANITIZE_ADDRESS__) || defined(_ADDRESS_SANITIZER)
#define GC_ASAN 1
#else
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define GC_ASAN 1
#else
#define GC_ASAN 0
#endif
#else
#define GC_ASAN 0
#endif
#endif
#else
#define GC_ASAN 0
#endif
#if GC_ASAN
#include <sanitizer/asan_interface.h>
#define GC_POISON(node) \
    __asan_poison_memory_region((uint8_t*)(node) + sizeof(JGcObject), \
                                (size_t)(node)->size - sizeof(JGcObject))
#define GC_UNPOISON(node) \
    __asan_unpoison_memory_region((uint8_t*)(node) + sizeof(JGcObject), \
                                  (size_t)(node)->size - sizeof(JGcObject))
#else
#define GC_POISON(node) ((void)0)
#define GC_UNPOISON(node) ((void)0)
#endif

/* Swept-node parking (R-PERF-1; global-budget errata t8).  The free lists
 * park at most gc_reuse_budget nodes IN TOTAL across all kinds; excess
 * swept nodes go straight back to the allocator.  The effective budget is
 * clamp(threshold_objects + slack, 0, GC_REUSE_HARD_MAX), recomputed
 * whenever the thresholds change: a steady-state inter-collection burst is
 * exactly threshold_objects allocations, so the default floor (65536) and
 * every adaptive threshold up to the hard max are fully served from parked
 * nodes.  Measured amortised cost at a 400,000-node budget: 31-39 ns/obj
 * (t4 diagnostic), far inside the GC-P-7 hard gate of 120 ns/obj.  The
 * total bound also keeps worst-case parked memory ~22 MB regardless of how
 * many kinds churn.  The per-kind 16,384 cap this replaces served only
 * ~6% of the steady-state demand (16384 << 262144), leaving 94% of swept
 * nodes on the malloc/free path (~90 ns round trip) — the measured P-7
 * regression this errata fixes. */
#define GC_REUSE_HARD_MAX ((size_t)400000)
#define GC_REUSE_BUDGET_SLACK ((size_t)64)

/* Recompute the effective parked-node budget from the current object
 * threshold (GC-B-5 state). */
static void gc_update_reuse_budget(JState* s) {
    size_t budget = s->gc_threshold_objects;
    budget = (budget > SIZE_MAX - GC_REUSE_BUDGET_SLACK)
                 ? SIZE_MAX
                 : budget + GC_REUSE_BUDGET_SLACK;
    s->gc_reuse_budget =
        (budget > GC_REUSE_HARD_MAX) ? GC_REUSE_HARD_MAX : budget;
}

/* Collection reasons (statistics buckets; GC-F-9). */
enum { GC_REASON_AUTO = 0, GC_REASON_STRESS = 1, GC_REASON_EXPLICIT = 2 };

/* Forward declarations. */
static void gc_collect_internal(JState* s, int reason);
static size_t gc_payload_estimate(const JGcObject* obj);

/* ---- saturating arithmetic (GC-F-8: no overflow, no UB) ---------------- */

static size_t gc_sat_add(size_t a, size_t b) {
    return (a > SIZE_MAX - b) ? SIZE_MAX : a + b;
}

static uint64_t gc_sat_add_u64(uint64_t a, uint64_t b) {
    return (a > UINT64_MAX - b) ? UINT64_MAX : a + b;
}

static size_t gc_sat_mul(size_t a, size_t b) {
    if (a == 0 || b == 0) return 0;
    if (a > SIZE_MAX / b) return SIZE_MAX;
    return a * b;
}

/* ---- environment configuration (GC-C-1; read once per JState) ---------- */

/* Case-insensitive equality against a lowercase keyword. */
static bool gc_env_word_is(const char* value, const char* word) {
    while (*word != '\0') {
        char c = *value;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != *word) return false;
        value++;
        word++;
    }
    return *value == '\0';
}

/* JADEER_GC_DISABLE: 1/true/on/yes (case-insensitive) disables the
 * automatic policy; empty/unset/anything else keeps it on (GC-C-1). */
static bool gc_env_disables_auto(const char* value) {
    static const char* const words[] = { "1", "true", "on", "yes" };
    size_t i;
    if (value == NULL || value[0] == '\0') return false;
    for (i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        if (gc_env_word_is(value, words[i])) return true;
    }
    return false;
}

/* JADEER_GC_THRESHOLD / JADEER_GC_BYTES: decimal >= 1 with an optional
 * 1024-based K/M/G suffix (case-insensitive).  Returns false on invalid
 * input or overflow; a parsed 0 is handled by the caller as "default". */
static bool gc_parse_count(const char* text, size_t* out) {
    size_t value = 0;
    size_t shift = 0;
    int digits = 0;
    if (text == NULL) return false;
    while (*text >= '0' && *text <= '9') {
        size_t digit = (size_t)(*text - '0');
        if (value > (SIZE_MAX - digit) / 10u) return false;
        value = value * 10u + digit;
        digits = 1;
        text++;
    }
    if (digits == 0) return false;
    if (*text == 'k' || *text == 'K') {
        shift = 10;
    } else if (*text == 'm' || *text == 'M') {
        shift = 20;
    } else if (*text == 'g' || *text == 'G') {
        shift = 30;
    } else if (*text != '\0') {
        return false;
    }
    if (shift > 0) {
        text++;
        if (*text != '\0') return false;
        if (value > (SIZE_MAX >> shift)) return false;
        value = value << shift;
    }
    *out = value;
    return true;
}

/* ---- explicit marking work stack (R-MARK-2) --------------------------- */

/* Queue a value for marking.  Capacity is reused across collections and
 * released by j_rt_free; only realloc is used (GC-F-2) and failure aborts
 * via j_rt_oom (GC-F-1). */
static void gc_work_push(JState* s, JValue v) {
    if (s->gc_work_len == s->gc_work_cap) {
        size_t new_cap = (s->gc_work_cap == 0) ? 256 : s->gc_work_cap * 2;
        JValue* grown;
        if (new_cap > SIZE_MAX / sizeof(JValue)) j_rt_oom();
        grown = (JValue*)realloc(s->gc_work, new_cap * sizeof(JValue));
        if (grown == NULL) j_rt_oom();
        s->gc_work = grown;
        s->gc_work_cap = new_cap;
    }
    s->gc_work[s->gc_work_len] = v;
    s->gc_work_len++;
}

static bool j_value_is_gc_object(const JValue* v) {
    switch (v->tag) {
    /* JV_INT is the unboxed i64 immediate: it is NOT a GC object.  Its
     * payload must never be dereferenced or traced; gc_push_value drops
     * it (the immediate survives by value in whatever JValue slot holds
     * it). */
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
    case JV_RANGE:
        return true;
    case JV_NULL:
    case JV_BOOL:
    case JV_FLOAT:
    case JV_INT:
    default:
        return false;
    }
}

/* Push a value that may reference a GC object (other tags are dropped). */
static void gc_push_value(JState* s, JValue v) {
    if (j_value_is_gc_object(&v)) {
        gc_work_push(s, v);
    }
}

/* Queue every child value of obj for expansion.  This is exactly the child
 * set of the previous recursive gc_mark_object (GC-R-6/7/8): containers,
 * object fields, class metadata, closures/cells, throwables, bytecode
 * functions (constants + home + super_target), modules, tasks and bound
 * methods.  The referents are marked by gc_drain. */
static void gc_push_children(JState* s, JGcObject* obj) {
    switch ((JObjKind)obj->kind) {
    case OBJ_ARRAY: {
        JArray* arr = (JArray*)obj;
        size_t i;
        for (i = 0; i < arr->len; ++i) {
            gc_push_value(s, arr->items[i]);
        }
        break;
    }
    case OBJ_TUPLE: {
        JTuple* tuple = (JTuple*)obj;
        size_t i;
        for (i = 0; i < tuple->len; ++i) {
            gc_push_value(s, tuple->items[i]);
        }
        break;
    }
    case OBJ_DICT: {
        JDict* dict = (JDict*)obj;
        size_t i;
        for (i = 0; i < dict->len; ++i) {
            gc_push_value(s, dict->entries[i].key);
            gc_push_value(s, dict->entries[i].value);
        }
        break;
    }
    case OBJ_SET: {
        JSet* set = (JSet*)obj;
        size_t i;
        for (i = 0; i < set->len; ++i) {
            gc_push_value(s, set->entries[i].key);
        }
        break;
    }
    case OBJ_CLASS: {
        JClass* cls = (JClass*)obj;
        JValue handle;
        size_t i;
        if (cls->name != NULL) {
            handle.tag = JV_STRING;
            handle.as.ptr = cls->name;
            gc_push_value(s, handle);
        }
        if (cls->base != NULL) {
            handle.tag = JV_OBJECT;
            handle.as.ptr = cls->base;
            gc_push_value(s, handle);
        }
        for (i = 0; i < cls->own_field_count; ++i) {
            handle.tag = JV_STRING;
            handle.as.ptr = cls->own_field_names[i];
            gc_push_value(s, handle);
        }
        /* RN-I-A appended metadata buffers. */
        for (i = 0; i < cls->method_count; ++i) {
            handle.tag = JV_STRING;
            handle.as.ptr = cls->method_names[i];
            gc_push_value(s, handle);
            gc_push_value(s, cls->method_fns[i]);
        }
        for (i = 0; i < cls->static_count; ++i) {
            handle.tag = JV_STRING;
            handle.as.ptr = cls->static_names[i];
            gc_push_value(s, handle);
            gc_push_value(s, cls->static_values[i]);
        }
        for (i = 0; i < cls->trait_count; ++i) {
            handle.tag = JV_STRING;
            handle.as.ptr = cls->trait_names[i];
            gc_push_value(s, handle);
        }
        if (cls->interfaces != NULL) {
            for (i = 0; i < cls->interface_count; ++i) {
                handle.tag = JV_OBJECT;
                handle.as.ptr = cls->interfaces[i];
                gc_push_value(s, handle);
            }
        }
        break;
    }
    case OBJ_OBJECT: {
        JObject* inst = (JObject*)obj;
        size_t i;
        if (inst->class != NULL) {
            JValue cls;
            cls.tag = JV_OBJECT;
            cls.as.ptr = inst->class;
            gc_push_value(s, cls);
            for (i = 0; i < inst->class->field_count; ++i) {
                gc_push_value(s, inst->fields[i]);
            }
        }
        /* signal batch v1: the object-owned connection table is an exact
         * child edge of its owner.  Each entry contributes the GC-managed
         * signal-name string and the language-callable handler value; the
         * handler's own kind branch (OBJ_METHOD -> fn + receiver,
         * OBJ_CLOSURE -> fn + captures, JV_BYTECODE_FN -> constants/home)
         * then keeps bound receivers and closure captures alive.  The table
         * is only reached from this (already marked) object, so it is never
         * a root and an unreachable owner lets the whole component be swept;
         * cycles through handler -> receiver/cell -> owner are closed by the
         * epoch mark and reclaimed. */
        if (inst->signals != NULL) {
            const JSignalTable* table = inst->signals;
            for (i = 0; i < table->len; ++i) {
                JValue sname;
                sname.tag = JV_STRING;
                sname.as.ptr = table->entries[i].name;
                gc_push_value(s, sname);
                gc_push_value(s, table->entries[i].handler);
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
            gc_push_value(s, name);
        }
        break;
    }
    case OBJ_CALLABLE: {
        JCallable* cal = (JCallable*)obj;
        if (cal->fn != NULL) {
            JValue fn;
            fn.tag = JV_FUNCTION;
            fn.as.ptr = cal->fn;
            gc_push_value(s, fn);
        }
        gc_push_value(s, cal->receiver);
        break;
    }
    case OBJ_BYTECODE_FN: {
        JBytecodeFunction* fn = (JBytecodeFunction*)obj;
        size_t i;
        if (fn->name != NULL) {
            JValue name;
            name.tag = JV_STRING;
            name.as.ptr = fn->name;
            gc_push_value(s, name);
        }
        if (fn->constants != NULL) {
            for (i = 0; i < fn->const_count; ++i) {
                gc_push_value(s, fn->constants[i]);
            }
        }
        /* RN-I-A appended handles: home module and LOAD_SUPER start class. */
        gc_push_value(s, fn->home);
        gc_push_value(s, fn->super_target);
        break;
    }
    case OBJ_MODULE: {
        JModule* module = (JModule*)obj;
        size_t i;
        if (module->name != NULL) {
            JValue name;
            name.tag = JV_STRING;
            name.as.ptr = module->name;
            gc_push_value(s, name);
        }
        if (module->functions != NULL) {
            for (i = 0; i < module->function_count; ++i) {
                gc_push_value(s, module->functions[i]);
            }
        }
        for (i = 0; i < module->global_count; ++i) {
            JValue global_name;
            gc_push_value(s, module->globals[i]);
            global_name.tag = JV_STRING;
            global_name.as.ptr = module->global_names[i];
            gc_push_value(s, global_name);
        }
        break;
    }
    case OBJ_THROWABLE: {
        JThrowable* th = (JThrowable*)obj;
        if (th->cls != NULL) {
            JValue cls;
            cls.tag = JV_OBJECT;
            cls.as.ptr = th->cls;
            gc_push_value(s, cls);
        }
        if (th->message != NULL) {
            JValue message;
            message.tag = JV_STRING;
            message.as.ptr = th->message;
            gc_push_value(s, message);
        }
        gc_push_value(s, th->cause);
        break;
    }
    case OBJ_TASK: {
        JTask* task = (JTask*)obj;
        size_t i;
        if (task->fn != NULL) {
            JValue fn;
            fn.tag = JV_BYTECODE_FN;
            fn.as.ptr = task->fn;
            gc_push_value(s, fn);
        }
        if (task->args != NULL) {
            for (i = 0; i < task->argc; ++i) {
                gc_push_value(s, task->args[i]);
            }
        }
        gc_push_value(s, task->result);
        gc_push_value(s, task->exception);
        gc_push_value(s, task->wait_target);
        if (task->waiters != NULL) {
            for (i = 0; i < task->waiter_len; ++i) {
                gc_push_value(s, task->waiters[i]);
            }
        }
        gc_push_value(s, task->resume_value);
        break;
    }
    case OBJ_METHOD: {
        JBoundMethod* bm = (JBoundMethod*)obj;
        gc_push_value(s, bm->fn);
        gc_push_value(s, bm->receiver);
        break;
    }
    case OBJ_CLOSURE: {
        /* Closures batch 6: exact tracing of the synthetic function and the
         * captures array (whose single-element Array cells are traced by the
         * OBJ_ARRAY case above, so closure <-> cell <-> container cycles are
         * followed and reclaimed once unreachable). */
        JClosure* cl = (JClosure*)obj;
        gc_push_value(s, cl->fn);
        gc_push_value(s, cl->captures);
        break;
    }
    case OBJ_RANGE: {
        /* t4: the three arbitrary-precision integer components (each a
         * JV_INT immediate or a canonical JV_BIGINT) are the only children. */
        JRange* rg = (JRange*)obj;
        gc_push_value(s, rg->start);
        gc_push_value(s, rg->stop);
        gc_push_value(s, rg->step);
        break;
    }
    default:
        break;
    }
}

/* Expand the work stack until empty: every popped referent that is not yet
 * marked in this epoch is marked, charged to *live_bytes (R-LIVE-1) and has
 * its children queued.  Referents marked here are exactly the survivors of
 * the upcoming sweep. */
static void gc_drain(JState* s, size_t* live_bytes) {
    while (s->gc_work_len > 0) {
        JValue v = s->gc_work[--s->gc_work_len];
        JGcObject* obj;
        if (!j_value_is_gc_object(&v)) continue;
        obj = (JGcObject*)v.as.ptr;
        if (obj == NULL || obj->mark == s->gc_epoch) continue;
        obj->mark = s->gc_epoch;
        *live_bytes = gc_sat_add(*live_bytes, (size_t)obj->size);
        *live_bytes = gc_sat_add(*live_bytes, gc_payload_estimate(obj));
        gc_push_children(s, obj);
    }
}

/* Mark from every root (GC-R-1..GC-R-5), repeating the conditional buffer
 * roots (RN-F task snapshots / waiter lists) to a fixpoint (GC-R-4). */
static void gc_mark_roots(JState* s, size_t* live_bytes) {
    size_t i;
    size_t pass;
    /* VM v3: every interned name string is a GC root (contract INV-10). */
    for (i = 0; i < s->intern.cap; ++i) {
        JString* str = s->intern.slots[i];
        if (str != NULL) {
            JValue sv;
            sv.tag = JV_STRING;
            sv.as.ptr = str;
            gc_push_value(s, sv);
        }
    }
    /* GC-R-1: explicit root stack slots. */
    for (i = 0; i < s->roots.len; ++i) {
        JValue* slot = s->roots.items[i];
        if (slot != NULL) {
            gc_push_value(s, *slot);
        }
    }
    /* GC-R-2/3: unconditional buffer roots (VM stack/frames/pending/act
     * buffers, the ready FIFO and the host registry) mark by count. */
    for (i = 0; i < s->buffer_len; ++i) {
        JRootBuffer* buffer = &s->buffers[i];
        size_t j;
        if (!buffer->used || buffer->base == NULL || buffer->owner != NULL) {
            continue;
        }
        {
            JValue* slots = *buffer->base;
            if (slots == NULL) continue;
            for (j = 0; j < buffer->count; ++j) {
                gc_push_value(s, slots[j]);
            }
        }
    }
    gc_drain(s, live_bytes);
    /* GC-R-4: conditional buffer roots — their values are roots only while
     * the owning task is itself reachable in this epoch.  This keeps parked
     * snapshots alive under stress and still lets an unreachable wait graph
     * (which may cycle through waiter/wait_target edges) be swept.  Repeat
     * to a fixpoint because a conditional buffer may reach another task
     * whose own conditional buffers have not been scanned yet. */
    for (pass = 0; pass <= s->buffer_len; ++pass) {
        for (i = 0; i < s->buffer_len; ++i) {
            JRootBuffer* buffer = &s->buffers[i];
            size_t j;
            if (!buffer->used || buffer->base == NULL ||
                buffer->owner == NULL) {
                continue;
            }
            if (buffer->owner->mark != s->gc_epoch) continue;
            {
                JValue* slots = *buffer->base;
                if (slots == NULL) continue;
                for (j = 0; j < buffer->count; ++j) {
                    gc_push_value(s, slots[j]);
                }
            }
            gc_drain(s, live_bytes);
        }
    }
}

/* ---- live-byte estimation (R-LIVE-1; contract appendix C.3) ----------- */

static size_t gc_payload_estimate(const JGcObject* obj) {
    switch ((JObjKind)obj->kind) {
    case OBJ_ARRAY: {
        const JArray* a = (const JArray*)obj;
#if J_ARRAY_INLINE_SLOTS > 0
        /* C1: inline slots are part of sizeof(JArray); only a heap items
         * buffer is separate payload. */
        if (a->items == a->inline_items) {
            return 0;
        }
#endif
        return gc_sat_mul(a->cap, sizeof(JValue));
    }
    case OBJ_TUPLE:
        /* Items are inline; already counted in the header size. */
        return 0;
    case OBJ_DICT: {
        const JDict* d = (const JDict*)obj;
        return gc_sat_add(gc_sat_mul(d->cap, sizeof(JDictEntry)),
                          gc_sat_mul(d->index_cap, sizeof(uint32_t)));
    }
    case OBJ_SET: {
        const JSet* set = (const JSet*)obj;
        return gc_sat_add(gc_sat_mul(set->cap, sizeof(JSetEntry)),
                          gc_sat_mul(set->index_cap, sizeof(uint32_t)));
    }
    case OBJ_STRING: {
        const JString* str = (const JString*)obj;
        size_t bytes = str->byte_len + 1;
        if (str->cp_offsets != NULL) {
            bytes = gc_sat_add(bytes,
                               gc_sat_mul(str->cp_count + 1,
                                          sizeof(uint32_t)));
        }
        return bytes;
    }
    case OBJ_BIGINT: {
        const JBigInt* big = (const JBigInt*)obj;
        return gc_sat_mul(big->nlimbs, sizeof(uint32_t));
    }
    case OBJ_OBJECT: {
        const JObject* inst = (const JObject*)obj;
        size_t bytes = 0;
        if (inst->class != NULL) {
            bytes = gc_sat_mul(inst->class->field_count, sizeof(JValue));
        }
        /* signal batch v1: optional accounting of the object-owned table
         * storage (never affects object counts or the frozen GC policy). */
        if (inst->signals != NULL) {
            bytes = gc_sat_add(bytes, sizeof(JSignalTable));
            bytes = gc_sat_add(
                bytes, gc_sat_mul(inst->signals->cap, sizeof(JSignalEntry)));
        }
        return bytes;
    }
    case OBJ_CLASS: {
        const JClass* cls = (const JClass*)obj;
        size_t bytes = gc_sat_mul(cls->own_field_count, sizeof(JString*));
        bytes = gc_sat_add(
            bytes, gc_sat_mul((size_t)cls->method_index_cap, sizeof(uint32_t)));
        bytes = gc_sat_add(bytes,
                           gc_sat_mul(cls->method_count,
                                      sizeof(JString*) + sizeof(JValue)));
        bytes = gc_sat_add(bytes,
                           gc_sat_mul(cls->static_count,
                                      sizeof(JString*) + sizeof(JValue)));
        bytes = gc_sat_add(bytes,
                           gc_sat_mul(cls->trait_count, sizeof(JString*)));
        bytes = gc_sat_add(bytes,
                           gc_sat_mul(cls->interface_count,
                                      sizeof(JClass*)));
        return bytes;
    }
    case OBJ_BYTECODE_FN: {
        const JBytecodeFunction* fn = (const JBytecodeFunction*)obj;
        size_t bytes = gc_sat_add(gc_sat_mul(fn->const_count, sizeof(JValue)),
                                  gc_sat_mul(fn->code_len, sizeof(uint32_t)));
        if (fn->line_table != NULL) {
            bytes = gc_sat_add(bytes,
                               gc_sat_mul(fn->code_len, sizeof(uint32_t)));
        }
        return gc_sat_add(bytes, gc_sat_mul(fn->ex_count,
                                            sizeof(JVmExEntry)));
    }
    case OBJ_MODULE: {
        const JModule* m = (const JModule*)obj;
        return gc_sat_add(gc_sat_mul(m->function_cap, sizeof(JValue)),
                          gc_sat_mul(m->global_cap,
                                     sizeof(JValue) + sizeof(JString*)));
    }
    case OBJ_TASK: {
        const JTask* task = (const JTask*)obj;
        size_t bytes = gc_sat_add(gc_sat_mul(task->argc, sizeof(JValue)),
                                  gc_sat_mul(task->waiter_cap,
                                             sizeof(JValue)));
        if (task->snap != NULL) {
            const JTaskSnapshot* snap = task->snap;
            bytes = gc_sat_add(bytes,
                               gc_sat_mul(snap->stack_cap, sizeof(JValue)));
            bytes = gc_sat_add(bytes,
                               gc_sat_mul(snap->frame_cap,
                                          sizeof(JVmFrame) +
                                          2 * sizeof(JValue)));
            bytes = gc_sat_add(bytes,
                               gc_sat_mul(snap->act_cap,
                                          sizeof(JVmActivation) +
                                          sizeof(JValue)));
        }
        return bytes;
    }
    case OBJ_FUNCTION:
    case OBJ_CALLABLE:
    case OBJ_THROWABLE:
    case OBJ_METHOD:
    case OBJ_CLOSURE:
    case OBJ_RANGE:
    default:
        return 0;
    }
}

/* ---- sweep and node reuse --------------------------------------------- */

/* Release any separately allocated payload owned by an object; the node
 * itself is disposed of by the caller.  Called from sweep and from
 * j_rt_free, never from user code (GC-F-2: no user callbacks, no bytecode,
 * no stdout; the only stderr output is the j_rt_free debug line). */
static void gc_destroy_payload(JState* s, JGcObject* obj) {
    switch ((JObjKind)obj->kind) {
    case OBJ_ARRAY: {
        JArray* arr = (JArray*)obj;
#if J_ARRAY_INLINE_SLOTS > 0
        /* C1: an inline items buffer is part of the object itself. */
        if (arr->items != arr->inline_items) {
            free(arr->items);
        }
#else
        free(arr->items);
#endif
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
        /* Items are inline in the tuple allocation; the node disposition
         * below handles the whole object. */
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
        free(cls->method_index);
        break;
    }
    case OBJ_OBJECT: {
        JObject* inst = (JObject*)obj;
        /* signal batch v1: release the object-owned connection table (its
         * handler values are GC objects destroyed through their own list
         * entries; only the malloc table and entry buffer are freed here). */
        j_signal_table_destroy(inst);
        free(inst->fields);
        break;
    }
    case OBJ_FUNCTION:
    case OBJ_CALLABLE:
    case OBJ_THROWABLE:
    case OBJ_METHOD:
    case OBJ_CLOSURE:
    case OBJ_RANGE:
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
            /* Drop the snapshot buffer-roots before the buffers disappear
             * so the registry never keeps a dangling base pointer and the
             * owner never dangles into a reused node (GC-R-10/12). */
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
}

/* Full destroy used by j_rt_free (payload + node, exactly once; GC-F-7). */
static void gc_destroy_object(JState* s, JGcObject* obj) {
    gc_destroy_payload(s, obj);
    free(obj);
}

/* ---- root stack (GC-R-1) and buffer-root registry (GC-R-2..GC-R-4) ---- */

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

/* Resolve a buffer-root handle (1-based) to its registry slot. */
static JRootBuffer* root_buffer_at(JState* s, size_t handle) {
    if (s == NULL || handle == 0) abort();
    {
        size_t idx = handle - 1;
        if (idx >= s->buffer_len || !s->buffers[idx].used) abort();
        return &s->buffers[idx];
    }
}

size_t j_root_buffer(JState* s, JValue** base, size_t count) {
    size_t idx;
    if (s == NULL || base == NULL) abort();

    idx = s->buffer_len;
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
            {
                JRootBuffer* grown = (JRootBuffer*)realloc(
                    s->buffers, new_cap * sizeof(JRootBuffer));
                if (grown == NULL) j_rt_oom();
                s->buffers = grown;
            }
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

/* Sweep disposal: destroy the payload, then park the fixed-size node on its
 * kind's free list (R-PERF-1, global budget t8) or release it to the C
 * allocator.  Only nodes already swept by this collection enter a free
 * list (GC-R-11), so live object addresses never change (GC-S-5). */
static void gc_reclaim_node(JState* s, JGcObject* obj) {
    s->gc_stats.freed_objects =
        gc_sat_add_u64(s->gc_stats.freed_objects, 1);
    gc_destroy_payload(s, obj);
#if GC_REUSE
    if ((JObjKind)obj->kind != OBJ_TUPLE && obj->kind < J_GC_KIND_MAX) {
        uint32_t k = obj->kind;
        if (s->gc_free_total < s->gc_reuse_budget) {
            GC_POISON(obj);
            obj->next = s->gc_free[k];
            s->gc_free[k] = obj;
            s->gc_free_count[k]++;
            s->gc_free_total++;
            return;
        }
    }
#endif
    free(obj);
}

/* Single pass over the object list: survivors keep mark == epoch (R-MARK-1,
 * so no pre-clearing pass exists), dead nodes are unlinked and reclaimed. */
static void gc_sweep(JState* s) {
    JGcObject* pre = NULL;
    JGcObject* obj = s->object;
    size_t live_kind[J_GC_STATS_KINDS];
    uint32_t k;

    for (k = 0; k < J_GC_STATS_KINDS; ++k) {
        live_kind[k] = 0;
    }

    while (obj != NULL) {
        JGcObject* next = obj->next;

        if (obj->mark == s->gc_epoch) {
            pre = obj;
            if (obj->kind < (uint32_t)J_GC_STATS_KINDS) {
                live_kind[obj->kind]++;
            }
        } else {
            if (pre != NULL) {
                pre->next = next;
            } else {
                s->object = next;
            }
            gc_reclaim_node(s, obj);
            if (s->object_count > 0) {
                s->object_count--;
            }
        }
        obj = next;
    }
    /* Survivors of THIS collection, by kind (contract section 13.1). */
    for (k = 0; k < J_GC_STATS_KINDS; ++k) {
        s->gc_stats.live_by_kind[k] = live_kind[k];
    }
}

/* Acquire a zeroed node for a new object: pop a size-matching node from the
 * kind's free list (R-PERF-1) or calloc a fresh one.  The full memset
 * resets mark to 0 (GC-R-11) and every payload field to NULL/0. */
static JGcObject* gc_heap_take(JState* s, uint32_t kind, size_t size) {
#if !GC_REUSE
    /* Without reuse every node comes straight from the allocator. */
    (void)s;
    (void)kind;
#endif
#if GC_REUSE
    if (kind != (uint32_t)OBJ_TUPLE && kind < J_GC_KIND_MAX &&
        s->gc_free[kind] != NULL) {
        JGcObject* node = s->gc_free[kind];
        s->gc_free[kind] = node->next;
        s->gc_free_count[kind]--;
        s->gc_free_total--;
        GC_UNPOISON(node);
        if (node->size == (uint32_t)size) {
            memset(node, 0, size);
            s->gc_stats.reuse_hits =
                gc_sat_add_u64(s->gc_stats.reuse_hits, 1);
            return node;
        }
        /* Unreachable for fixed-size kinds (each call site passes the
         * sizeof of its one struct); drop defensively and fall back. */
        free(node);
    }
#endif
    {
        JGcObject* obj = (JGcObject*)calloc(1, size);
        if (obj == NULL) {
            j_rt_oom();
        }
        s->gc_stats.reuse_misses =
            gc_sat_add_u64(s->gc_stats.reuse_misses, 1);
        return obj;
    }
}

/* ---- allocation safe point (GC-B-2 / GC-S-1) -------------------------- */

/* Allocate an object and insert it at the head of the object list.  The
 * prototype and all 19 call sites are unchanged from the pre-auto-GC
 * contract (section 10.1). */
JGcObject* gc_alloc_object(JState* s, JObjKind kind, size_t size) {
    JGcObject* obj;

    if (s == NULL) {
        abort();
    }
    if (s->gc_active) {
        /* GC-F-3: allocating inside a collection is a programming error. */
        abort();
    }
    if (s->gc_stress) {
        /* GC-B-4: stress keeps the highest priority (GC-F-9). */
        gc_collect_internal(s, GC_REASON_STRESS);
    } else if (s->gc_auto &&
               (s->gc_since_objects >= s->gc_threshold_objects ||
                s->gc_since_bytes >= s->gc_threshold_bytes)) {
        /* GC-B-5: double-counter OR trigger, evaluated only at this safe
         * point; payload accounting is deferred here (GC-D-1). */
        gc_collect_internal(s, GC_REASON_AUTO);
    }

    obj = gc_heap_take(s, (uint32_t)kind, size);

    obj->kind = (uint32_t)kind;
    obj->size = (uint32_t)size;
    obj->mark = 0;
    obj->next = s->object;
    s->object = obj;
    s->object_count++;
    s->gc_since_objects = gc_sat_add(s->gc_since_objects, 1);
    s->gc_since_bytes = gc_sat_add(s->gc_since_bytes, size);
    s->gc_stats.objects_allocated =
        gc_sat_add_u64(s->gc_stats.objects_allocated, 1);
    s->gc_stats.bytes_allocated =
        gc_sat_add_u64(s->gc_stats.bytes_allocated, size);
    if ((uint32_t)kind < (uint32_t)J_GC_STATS_KINDS) {
        s->gc_stats.allocated_by_kind[(uint32_t)kind] =
            gc_sat_add_u64(s->gc_stats.allocated_by_kind[(uint32_t)kind], 1);
    }
    return obj;
}

/* ---- collection core --------------------------------------------------- */

/* Threshold adaptation (GC-B-5 / GC-B-6):
 * T = clamp(max(floor, ceil(GF * live)), 1, SIZE_MAX / 2).
 * v1 freezes J_GC_GROWTH_FACTOR == 2.0, so ceil(GF * live) == 2 * live is
 * computed exactly in size_t. */
static size_t gc_adapt_threshold(size_t live, size_t floor) {
    size_t t = (live <= (SIZE_MAX / 2) / 2) ? live * 2 : SIZE_MAX / 2;
    if (t < floor) t = floor;
    if (t < 1) t = 1;
    if (t > SIZE_MAX / 2) t = SIZE_MAX / 2;
    return t;
}

/* One full, precise, non-moving stop-the-world collection (GC-B-3).  Re-entrancy
 * is impossible by construction; a nested request returns immediately
 * (GC-F-3).  The pause is measured with j_time_monotonic_ms (section 4.2). */
static void gc_collect_internal(JState* s, int reason) {
    uint64_t start_ms;
    uint64_t end_ms;
    uint64_t pause_ms;
    uint64_t start_us;
    uint64_t mark_end_us;
    uint64_t end_us;
    size_t live;
    size_t live_bytes = 0;
    JGcStats* st;

    if (s->gc_active) {
        return;
    }
    s->gc_active = true;
    start_ms = j_time_monotonic_ms();
    start_us = j_time_monotonic_us();

    /* R-MARK-1: advance the epoch, skipping 0 so freshly allocated nodes
     * (mark == 0) can never look marked; the wrap keeps epoch in 1..255. */
    s->gc_epoch = (uint8_t)((s->gc_epoch >= 255u) ? 1u : s->gc_epoch + 1u);
    s->gc_work_len = 0;
    gc_mark_roots(s, &live_bytes);
    mark_end_us = j_time_monotonic_us();
    gc_sweep(s);

    end_ms = j_time_monotonic_ms();
    end_us = j_time_monotonic_us();
    live = s->object_count;
    st = &s->gc_stats;

    /* Phase 0 (contract section 13.1): mark/sweep microsecond breakdown and
     * the per-collection pause histogram.  A clock that steps backwards is
     * clamped to 0 so the counters stay monotonic. */
    st->mark_us = gc_sat_add_u64(
        st->mark_us, (mark_end_us >= start_us) ? (mark_end_us - start_us) : 0);
    st->sweep_us = gc_sat_add_u64(
        st->sweep_us, (end_us >= mark_end_us) ? (end_us - mark_end_us) : 0);
    {
        uint64_t pause_us = (end_us >= start_us) ? (end_us - start_us) : 0;
        uint32_t bucket = 4u;
        if (pause_us <= 1000u) {
            bucket = 0u; /* <= 1 ms */
        } else if (pause_us <= 5000u) {
            bucket = 1u; /* <= 5 ms */
        } else if (pause_us <= 20000u) {
            bucket = 2u; /* <= 20 ms */
        } else if (pause_us <= 100000u) {
            bucket = 3u; /* <= 100 ms */
        }
        if (st->pause_buckets[bucket] != UINT32_MAX) {
            st->pause_buckets[bucket]++;
        }
    }

    s->gc_threshold_objects = gc_adapt_threshold(live, s->gc_min_objects);
    s->gc_threshold_bytes = gc_adapt_threshold(live_bytes, s->gc_min_bytes);
    s->gc_since_objects = 0;
    s->gc_since_bytes = 0;
    gc_update_reuse_budget(s);

    st->collections = gc_sat_add_u64(st->collections, 1);
    switch (reason) {
    case GC_REASON_AUTO:
        st->auto_collections = gc_sat_add_u64(st->auto_collections, 1);
        break;
    case GC_REASON_STRESS:
        st->stress_collections = gc_sat_add_u64(st->stress_collections, 1);
        break;
    default:
        st->explicit_collections =
            gc_sat_add_u64(st->explicit_collections, 1);
        break;
    }
    st->live_objects = live;
    st->live_bytes = live_bytes;
    st->interned_strings = s->intern.len;
    if (live > st->peak_live_objects) st->peak_live_objects = live;
    if (live_bytes > st->peak_live_bytes) st->peak_live_bytes = live_bytes;
    pause_ms = (end_ms >= start_ms) ? (end_ms - start_ms) : 0;
    st->total_pause_ms = gc_sat_add_u64(st->total_pause_ms, pause_ms);
    if (pause_ms > st->max_pause_ms) st->max_pause_ms = pause_ms;
    s->gc_active = false;
}

/* ---- public API --------------------------------------------------------- */

void j_gc_collect(JState* s) {
    if (s == NULL) return;
    /* GC-F-4: explicit collection is available at any time and returns
     * immediately when a collection is already running (GC-F-3). */
    gc_collect_internal(s, GC_REASON_EXPLICIT);
}

void j_gc_set_stress(JState* s, bool enabled) {
    if (s != NULL) {
        s->gc_stress = enabled;
    }
}

void j_gc_set_auto(JState* s, bool enabled) {
    if (s != NULL) {
        /* GC-C-2.1: counters and thresholds are kept; already accumulated
         * since_* counters keep counting when re-enabled. */
        s->gc_auto = enabled;
    }
}

static void gc_recompute_current_thresholds(JState* s) {
    s->gc_threshold_objects =
        gc_adapt_threshold(s->gc_stats.live_objects, s->gc_min_objects);
    s->gc_threshold_bytes =
        gc_adapt_threshold(s->gc_stats.live_bytes, s->gc_min_bytes);
    gc_update_reuse_budget(s);
}

void j_gc_set_threshold(JState* s, size_t min_objects) {
    if (s == NULL) return;
    /* GC-C-2.2: 0 restores the default floor; otherwise set the floor and
     * recompute the current threshold from the last live set. */
    s->gc_min_objects =
        (min_objects == 0) ? J_GC_DEFAULT_MIN_THRESHOLD : min_objects;
    gc_recompute_current_thresholds(s);
}

void j_gc_set_byte_threshold(JState* s, size_t min_bytes) {
    if (s == NULL) return;
    s->gc_min_bytes =
        (min_bytes == 0) ? J_GC_DEFAULT_MIN_BYTES : min_bytes;
    gc_recompute_current_thresholds(s);
}

void j_gc_stats(const JState* s, JGcStats* out) {
    if (s == NULL || out == NULL) abort();
    *out = s->gc_stats;
    out->interned_strings = s->intern.len;
    out->auto_enabled = s->gc_auto;
    out->stress = s->gc_stress;
    out->threshold_objects = s->gc_threshold_objects;
    out->threshold_bytes = s->gc_threshold_bytes;
}

/* Internal: account persistent payload bytes allocated outside
 * gc_alloc_object (contract section 4.3).  Never triggers a collection by
 * itself; the automatic policy is evaluated at the next allocation safe
 * point.  s == NULL aborts; bytes == 0 is a no-op. */
void j_gc_account(JState* s, size_t bytes) {
    if (s == NULL) abort();
    if (bytes == 0) return;
    /* Monotonic accounting only (GC-B-7): a failed/free'd payload never
     * reduces the counters; an overflow saturates (GC-F-8). */
    s->gc_since_bytes = gc_sat_add(s->gc_since_bytes, bytes);
    s->gc_stats.bytes_allocated =
        gc_sat_add_u64(s->gc_stats.bytes_allocated, bytes);
}

size_t j_gc_object_count(const JState* s) {
    return s != NULL ? s->object_count : 0;
}

/* ---- runtime lifecycle --------------------------------------------------- */

JState* j_rt_new(void) {
    JState* s = (JState*)calloc(1, sizeof(JState));
    const char* value;
    size_t parsed;

#if defined(_MSC_VER)
    /* GC-C-1 mandates ISO C getenv here; the CRT's secure-replacement
     * deprecation note does not apply (the value is never mutated). */
#pragma warning(push)
#pragma warning(disable: 4996)
#endif

    if (s == NULL) {
        return NULL;
    }

    /* GC-B-1: the automatic policy is enabled for every new JState. */
    s->gc_auto = true;
    s->gc_min_objects = J_GC_DEFAULT_MIN_THRESHOLD;
    s->gc_min_bytes = J_GC_DEFAULT_MIN_BYTES;
    s->gc_threshold_objects = s->gc_min_objects;
    s->gc_threshold_bytes = s->gc_min_bytes;

    /* GC-C-1: read the environment once per JState with ISO C getenv.
     * Invalid values silently fall back to the defaults; nothing is ever
     * written to stdout/stderr here. */
    value = getenv("JADEER_GC_DISABLE");
    if (gc_env_disables_auto(value)) {
        s->gc_auto = false;
    }
    value = getenv("JADEER_GC_THRESHOLD");
    if (gc_parse_count(value, &parsed) && parsed > 0) {
        s->gc_min_objects = parsed;
        s->gc_threshold_objects = parsed;
    }
    value = getenv("JADEER_GC_BYTES");
    if (gc_parse_count(value, &parsed) && parsed > 0) {
        s->gc_min_bytes = parsed;
        s->gc_threshold_bytes = parsed;
    }
    value = getenv("JADEER_GC_DEBUG");
    if (value != NULL &&
        (strcmp(value, "1") == 0 || strcmp(value, "stats") == 0)) {
        s->gc_debug_stats = true;
    }
    /* VM v3 profiling (Phase 0, contract section 13.2): the one-line
     * VM-PROFILE report is off unless JADEER_VM_PROFILE is exactly one of
     * 1/true/on/yes (any other value is ignored). */
    value = getenv("JADEER_VM_PROFILE");
    if (value != NULL &&
        (strcmp(value, "1") == 0 || strcmp(value, "true") == 0 ||
         strcmp(value, "on") == 0 || strcmp(value, "yes") == 0)) {
        s->vm_profile_enabled = true;
    }
    /* VM v3 intern debugging switch (contract section 8.2): JADEER_INTERN=0
     * disables interning; the index still resolves by content. */
    value = getenv("JADEER_INTERN");
    if (value != NULL && strcmp(value, "0") == 0) {
        s->intern_disabled = true;
    }
    gc_update_reuse_budget(s);
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    return s;
}

void j_rt_free(JState* s) {
    JGcObject* obj;

    if (s == NULL) return;
    if (s->vm.running) {
        /* Freeing the runtime from inside a VM run is a programming error. */
        abort();
    }

    /* Runtime Foundations std.log: close every still-open file sink (errors
     * ignored at teardown) and free the per-JState logger table. */
    rtf_log_state_release(s);

    /* Generic native extension registry: shutdown() exactly once for every
     * successfully initialised extension (load order), then free the
     * registry.  Runs before any runtime data structure is released, as the
     * JExt ABI requires. */
    j_ext_state_release(s);

    /* GC-F-10 / GC-C-1: the JADEER_GC_DEBUG statistics line (one per
     * JState) is printed before anything is released. */
    if (s->gc_debug_stats) {
        const JGcStats* st = &s->gc_stats;
        s->gc_stats.interned_strings = s->intern.len;
        fprintf(stderr,
                "jadeer_rt: gc collections=%llu auto=%llu stress=%llu "
                "explicit=%llu objects=%llu bytes=%llu live=%zu "
                "live_bytes=%zu peak_live=%zu peak_live_bytes=%zu "
                "threshold=%zu threshold_bytes=%zu max_pause_ms=%llu "
                "total_pause_ms=%llu freed=%llu reuse=%llu/%llu "
                "mark_us=%llu sweep_us=%llu buckets=%u,%u,%u,%u,%u "
                "interned=%zu\n",
                (unsigned long long)st->collections,
                (unsigned long long)st->auto_collections,
                (unsigned long long)st->stress_collections,
                (unsigned long long)st->explicit_collections,
                (unsigned long long)st->objects_allocated,
                (unsigned long long)st->bytes_allocated,
                st->live_objects,
                st->live_bytes,
                st->peak_live_objects,
                st->peak_live_bytes,
                s->gc_threshold_objects,
                s->gc_threshold_bytes,
                (unsigned long long)st->max_pause_ms,
                (unsigned long long)st->total_pause_ms,
                (unsigned long long)st->freed_objects,
                (unsigned long long)st->reuse_hits,
                (unsigned long long)st->reuse_misses,
                (unsigned long long)st->mark_us,
                (unsigned long long)st->sweep_us,
                (unsigned)st->pause_buckets[0],
                (unsigned)st->pause_buckets[1],
                (unsigned)st->pause_buckets[2],
                (unsigned)st->pause_buckets[3],
                (unsigned)st->pause_buckets[4],
                st->interned_strings);
    }

    /* VM v3 profiling (Phase 0): the one-line VM-PROFILE report, printed
     * only when JADEER_VM_PROFILE or jadeer-vm --profile enabled it.  It goes
     * to stderr and never affects stdout or the exit status (INV-15). */
    if (s->vm_profile_enabled) {
        j_vm_profile_report(s);
    }

    obj = s->object;
    while (obj != NULL) {
        JGcObject* next = obj->next;
        gc_destroy_object(s, obj);
        obj = next;
    }
    s->object = NULL;
    s->object_count = 0;
    j_intern_release(s);

#if GC_REUSE
    {
        uint32_t k;
        for (k = 0; k < J_GC_KIND_MAX; ++k) {
            JGcObject* node = s->gc_free[k];
            while (node != NULL) {
                JGcObject* next = node->next;
                GC_UNPOISON(node);
                free(node);
                node = next;
            }
            s->gc_free[k] = NULL;
            s->gc_free_count[k] = 0;
        }
        s->gc_free_total = 0;
        s->gc_reuse_budget = 0;
    }
#endif

    free(s->gc_work);
    s->gc_work = NULL;
    s->gc_work_len = 0;
    s->gc_work_cap = 0;

    free(s->vm.stack);
    free(s->vm.frames);
    free(s->vm.pending_ex);
    free(s->vm.pending_ret);
    free(s->vm.acts);
    free(s->vm.act_values);
    free(s->buffers);
    free(s->roots.items);
    free(s->tasks.items);
    free(s->async.timer_items);
    free(s->async.timer_deadlines);
    free(s->async.timer_seqs);
    free(s);
}
