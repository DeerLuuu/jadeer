#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* RN-E/RN-F: JTask objects and the single cooperative ready-FIFO scheduler.
 *
 * RN-F turns j_task_drive into a slice runner: a task may suspend on JO_AWAIT
 * (leaving the FIFO as WAITING and registering on its target's waiter list)
 * or on JO_YIELD (snapshot kept, re-entering the FIFO tail as READY).  The VM
 * snapshot itself is maintained by vm.c through the frozen internal entry
 * point j_vm_task_slice; this file owns task state, FIFO order, waiter lists,
 * the wake protocol and cancellation. */

/* Validate a task handle (programming error on mismatch). */
static JTask* task_checked(JState* s, JValue v) {
    if (s == NULL) abort();
    if (v.tag != JV_TASK || v.as.ptr == NULL) abort();
    JGcObject* header = (JGcObject*)v.as.ptr;
    if (header->kind != OBJ_TASK) abort();
    return (JTask*)header;
}

/* Validate a bytecode-function handle for a new task. */
static JBytecodeFunction* task_fn_checked(JState* s, JValue fn) {
    if (s == NULL) abort();
    if (fn.tag != JV_BYTECODE_FN || fn.as.ptr == NULL) abort();
    JGcObject* header = (JGcObject*)fn.as.ptr;
    if (header->kind != OBJ_BYTECODE_FN) abort();
    return (JBytecodeFunction*)header;
}

/* ======================================================================== */
/* async v1: helper-task factories, timer queue and virtual clock           */
/* (contract sections 4.4 / 5.1 / 6.1 / 6.2 / 7)                            */
/* ======================================================================== */

/* Explicit, complete initialization of a non-bytecode helper task.  GC node
 * reuse (JADEER_GC_REUSE) can hand back a dirty node, so every field is
 * written; no field is left to calloc. */
static void task_init_helper(JTask* t, JTaskKind kind, JTaskState state) {
    t->fn = NULL;
    t->args = NULL;
    t->argc = 0;
    t->state = state;
    t->result = j_value_null();
    t->exception = j_value_null();
    t->error = JR_OK;
    t->snap = NULL;
    t->wait_target = j_value_null();
    t->waiters = NULL;
    t->waiter_len = 0;
    t->waiter_cap = 0;
    t->waiter_root = 0;
    t->resume_value = j_value_null();
    t->resume_error = JR_OK;
    t->resume_kind = JTRK_NONE;
    t->kind = kind;
    t->timer_deadline = 0;
    t->timer_seq = 0;
}

/* Keep the unconditional buffer root's count equal to timer_len.  The root
 * handle is lazy: it is registered on the first timer insertion.  The base
 * is always &s->async.timer_items, so the root follows realloc. */
static void async_timer_root_sync(JState* s) {
    JAsyncState* a = &s->async;
    if (a->timer_root != 0) {
        j_root_buffer_set(s, a->timer_root, a->timer_len);
    }
}

/* Grow the three parallel timer arrays (0 -> 4 -> x2) and account the new
 * persistent bytes.  Failure is an OOM abort (j_rt_oom). */
static void async_timer_reserve(JState* s, size_t need) {
    JAsyncState* a = &s->async;
    size_t new_cap;
    size_t old_cap;
    JValue* items;
    uint64_t* deadlines;
    uint64_t* seqs;
    if (need <= a->timer_cap) return;
    old_cap = a->timer_cap;
    new_cap = (a->timer_cap == 0) ? 4 : a->timer_cap;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = need;
            break;
        }
        new_cap *= 2;
    }
    if (new_cap > SIZE_MAX / sizeof(JValue)) j_rt_oom();
    items = (JValue*)realloc(a->timer_items, new_cap * sizeof(JValue));
    if (items == NULL) j_rt_oom();
    a->timer_items = items;
    deadlines = (uint64_t*)realloc(a->timer_deadlines,
                                   new_cap * sizeof(uint64_t));
    if (deadlines == NULL) j_rt_oom();
    a->timer_deadlines = deadlines;
    seqs = (uint64_t*)realloc(a->timer_seqs, new_cap * sizeof(uint64_t));
    if (seqs == NULL) j_rt_oom();
    a->timer_seqs = seqs;
    a->timer_cap = new_cap;
    j_gc_account(s, (new_cap - old_cap) *
                        (sizeof(JValue) + 2u * sizeof(uint64_t)));
}

JResult j_async_task_new_immediate(JState* s, JValue* out) {
    JTask* t;
    JValue handle;
    size_t mark;
    if (s == NULL || out == NULL) abort();
    /* The freshly created task is still PENDING and is not in any queue
     * yet.  Keep it on the root stack across the remainder of the factory
     * (no GC-triggering allocation happens here, but the discipline is
     * unconditional). */
    t = (JTask*)gc_alloc_object(s, OBJ_TASK, sizeof(JTask));
    task_init_helper(t, JTASK_IMMEDIATE, JT_PENDING);
    handle.tag = JV_TASK;
    handle.as.ptr = t;
    mark = j_root_mark(s);
    j_root_push(s, &handle);
    j_root_restore(s, mark);
    *out = handle;
    return JR_OK;
}

JResult j_async_task_new_timer(JState* s, uint64_t delay_ms, JValue* out) {
    JAsyncState* a;
    JTask* t;
    JValue handle;
    uint64_t deadline;
    uint64_t seq;
    size_t mark;
    size_t pos;
    if (s == NULL || out == NULL) abort();
    a = &s->async;
    /* Saturated add: deadline never wraps past UINT64_MAX. */
    deadline = (delay_ms > UINT64_MAX - a->now_ms) ? UINT64_MAX
                                                   : a->now_ms + delay_ms;
    seq = ++a->next_seq; /* strictly increasing; 1-based first ordinal */

    t = (JTask*)gc_alloc_object(s, OBJ_TASK, sizeof(JTask));
    task_init_helper(t, JTASK_TIMER, JT_TIMED);
    t->timer_deadline = deadline;
    t->timer_seq = seq;

    handle.tag = JV_TASK;
    handle.as.ptr = t;
    mark = j_root_mark(s);
    j_root_push(s, &handle);

    /* Lazily register the unconditional buffer root, then grow the parallel
     * arrays and insert at the first position whose (deadline, seq) key is
     * greater than the new one. */
    if (a->timer_root == 0) {
        a->timer_root = j_root_buffer(s, &a->timer_items, a->timer_len);
    }
    async_timer_reserve(s, a->timer_len + 1u);
    pos = a->timer_len;
    for (size_t i = 0; i < a->timer_len; ++i) {
        if (a->timer_deadlines[i] > deadline ||
            (a->timer_deadlines[i] == deadline && a->timer_seqs[i] > seq)) {
            pos = i;
            break;
        }
    }
    for (size_t i = a->timer_len; i > pos; --i) {
        a->timer_items[i] = a->timer_items[i - 1];
        a->timer_deadlines[i] = a->timer_deadlines[i - 1];
        a->timer_seqs[i] = a->timer_seqs[i - 1];
    }
    a->timer_items[pos] = handle;
    a->timer_deadlines[pos] = deadline;
    a->timer_seqs[pos] = seq;
    a->timer_len++;
    async_timer_root_sync(s);

    j_root_restore(s, mark);
    *out = handle;
    return JR_OK;
}

bool j_async_has_timers(const JState* s) {
    if (s == NULL) abort();
    return s->async.timer_len != 0;
}

void j_async_remove_timer(JState* s, JTask* t) {
    JAsyncState* a;
    size_t idx;
    if (s == NULL || t == NULL) abort();
    a = &s->async;
    idx = a->timer_len;
    for (size_t i = 0; i < a->timer_len; ++i) {
        if (a->timer_items[i].tag == JV_TASK &&
            a->timer_items[i].as.ptr == (void*)t) {
            idx = i;
            break;
        }
    }
    if (idx == a->timer_len) abort(); /* TIMED invariant: present exactly once */
    for (size_t i = idx + 1; i < a->timer_len; ++i) {
        a->timer_items[i - 1] = a->timer_items[i];
        a->timer_deadlines[i - 1] = a->timer_deadlines[i];
        a->timer_seqs[i - 1] = a->timer_seqs[i];
    }
    a->timer_len--;
    async_timer_root_sync(s);
}

void j_async_promote_timers(JState* s) {
    JAsyncState* a;
    if (s == NULL) abort();
    a = &s->async;
    while (a->timer_len > 0 && a->timer_deadlines[0] <= a->now_ms) {
        JValue handle = a->timer_items[0];
        JTask* t = task_checked(s, handle);
        size_t mark;
        if (t->kind != JTASK_TIMER || t->state != JT_TIMED) abort();
        mark = j_root_mark(s);
        j_root_push(s, &handle);
        for (size_t i = 1; i < a->timer_len; ++i) {
            a->timer_items[i - 1] = a->timer_items[i];
            a->timer_deadlines[i - 1] = a->timer_deadlines[i];
            a->timer_seqs[i - 1] = a->timer_seqs[i];
        }
        a->timer_len--;
        async_timer_root_sync(s);
        t->state = JT_READY;
        task_enqueue_ready(s, handle);
        j_root_restore(s, mark);
    }
}

/* Append one task handle to the ready FIFO. The queue buffer is registered
 * as a buffer root lazily on the first enqueue. Shared with vm.c (JO_YIELD,
 * JO_AWAIT auto-start and the wake protocol). */
void task_enqueue_ready(JState* s, JValue task) {
    JTaskQueue* q = &s->tasks;
    if (q->root == 0) {
        q->root = j_root_buffer(s, &q->items, q->len);
    }
    if (q->len == q->cap) {
        size_t old_cap = q->cap;
        size_t new_cap = (q->cap == 0) ? 4 : q->cap * 2;
        if (new_cap <= q->cap) j_rt_oom();
        if (new_cap > SIZE_MAX / sizeof(JValue)) j_rt_oom();
        JValue* grown = (JValue*)realloc(q->items, new_cap * sizeof(JValue));
        if (grown == NULL) j_rt_oom();
        q->items = grown;
        q->cap = new_cap;
        /* Byte accounting (contract section 4.3 / appendix B): growth of
         * the persistent ready-FIFO buffer. */
        j_gc_account(s, (new_cap - old_cap) * sizeof(JValue));
    }
    q->items[q->len++] = task;
    j_root_buffer_set(s, q->root, q->len);
}

/* Remove the task at idx, preserving the relative order of the rest. */
static void task_queue_remove(JState* s, size_t idx) {
    JTaskQueue* q = &s->tasks;
    if (idx >= q->len) abort();
    for (size_t i = idx + 1; i < q->len; ++i) {
        q->items[i - 1] = q->items[i];
    }
    q->len--;
    if (q->root != 0) j_root_buffer_set(s, q->root, q->len);
}

/* Append a waiter task handle to a target task's waiter FIFO. The waiter
 * buffer is a lazy buffer root whose count always equals waiter_len. */
void task_waiter_append(JState* s, JValue target, JValue waiter) {
    JTask* t = task_checked(s, target);
    if (t->waiter_root == 0) {
        t->waiter_root = j_root_buffer(s, &t->waiters, t->waiter_len);
        /* RN-F: the waiter list is rooted through its owning task. */
        s->buffers[t->waiter_root - 1].owner = &t->header;
    }
    if (t->waiter_len == t->waiter_cap) {
        size_t old_cap = t->waiter_cap;
        size_t new_cap = (t->waiter_cap == 0) ? 4 : t->waiter_cap * 2;
        if (new_cap <= t->waiter_cap) j_rt_oom();
        if (new_cap > SIZE_MAX / sizeof(JValue)) j_rt_oom();
        JValue* grown = (JValue*)realloc(t->waiters, new_cap * sizeof(JValue));
        if (grown == NULL) j_rt_oom();
        t->waiters = grown;
        t->waiter_cap = new_cap;
        /* Byte accounting (contract section 4.3 / appendix B): growth of
         * the persistent waiter buffer. */
        j_gc_account(s, (new_cap - old_cap) * sizeof(JValue));
    }
    t->waiters[t->waiter_len++] = waiter;
    j_root_buffer_set(s, t->waiter_root, t->waiter_len);
}

/* Remove one waiter handle from a target's list, preserving order of the
 * remaining waiters.  A WAITING task is always present on its target. */
static void task_waiter_remove(JState* s, JTask* target, JTask* waiter) {
    size_t idx = target->waiter_len;
    for (size_t i = 0; i < target->waiter_len; ++i) {
        if (target->waiters[i].tag == JV_TASK &&
            target->waiters[i].as.ptr == (void*)waiter) {
            idx = i;
            break;
        }
    }
    if (idx == target->waiter_len) abort();
    for (size_t i = idx + 1; i < target->waiter_len; ++i) {
        target->waiters[i - 1] = target->waiters[i];
    }
    target->waiter_len--;
    if (target->waiter_root != 0) {
        j_root_buffer_set(s, target->waiter_root, target->waiter_len);
    }
}

/* Release a task's suspension snapshot: drop the three buffer roots first,
 * then free the four buffers and the shell (RN-F section 9.1/11.2). */
static void task_discard_snapshot(JState* s, JTask* t) {
    JTaskSnapshot* snap = t->snap;
    if (snap == NULL) return;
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
    t->snap = NULL;
}

/* Invalidate a pending wake delivery context. */
static void task_clear_resume(JTask* t) {
    t->resume_value = j_value_null();
    t->resume_error = JR_OK;
    t->resume_kind = JTRK_NONE;
}

/* Wake protocol (RN-F section 6.4): copy the terminal outcome into every
 * registered waiter in registration order, detach it from the target, append
 * it to the ready FIFO tail and mark it READY. Then release the waiter buffer.
 * The target's terminal fields were written just before this call. */
static void task_wake_waiters(JState* s, JValue task) {
    JTask* t = task_checked(s, task);
    for (size_t i = 0; i < t->waiter_len; ++i) {
        JValue wv = t->waiters[i];
        JTask* w = task_checked(s, wv);
        if (w->state != JT_WAITING) abort();
        if (t->state == JT_COMPLETED) {
            w->resume_value = t->result;
            w->resume_error = JR_OK;
            w->resume_kind = JTRK_RESULT;
        } else if (t->state == JT_FAILED) {
            if (t->error == JR_ERR_UNCAUGHT) {
                w->resume_value = t->exception;
                w->resume_error = JR_OK;
                w->resume_kind = JTRK_THROW;
            } else {
                w->resume_value = j_value_null();
                w->resume_error = t->error;
                w->resume_kind = JTRK_ERROR;
            }
        } else if (t->state == JT_CANCELLED) {
            w->resume_value = j_value_null();
            w->resume_error = JR_ERR_CANCELLED;
            w->resume_kind = JTRK_ERROR;
        } else {
            abort(); /* wake is only triggered from a terminal state */
        }
        w->wait_target = j_value_null();
        task_enqueue_ready(s, wv);
        w->state = JT_READY;
    }
    free(t->waiters);
    if (t->waiter_root != 0) j_root_buffer_drop(s, t->waiter_root);
    t->waiters = NULL;
    t->waiter_len = 0;
    t->waiter_cap = 0;
    t->waiter_root = 0;
}

JResult j_task_new(JState* s, JValue fn, const JValue* args, size_t argc,
                   JValue* out) {
    if (s == NULL || out == NULL) abort();
    if (argc > 0 && args == NULL) abort();
    JBytecodeFunction* f = task_fn_checked(s, fn);

    /* Recoverable checks, in the frozen order: arity, then validation.
     * A variadic bytecode function (RN-I-A) receives the logical argument
     * list: its lower bound is arity - 1 (the tail tuple is packed when the
     * first slice builds the entry frame). */
    if (f->variadic) {
        if (f->arity == 0 || argc < f->arity - 1) return JR_ERR_ARITY;
    } else if (argc != f->arity) {
        return JR_ERR_ARITY;
    }
    {
        JResult vr = j_vm_validate(s, fn);
        if (vr != JR_OK) return JR_ERR_BAD_ENCODING;
    }
    if (argc > SIZE_MAX / sizeof(JValue)) j_rt_oom();

    /* Root the function and every argument slot across the allocation. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &fn);
    for (size_t i = 0; i < argc; ++i) {
        j_root_push(s, (JValue*)&args[i]);
    }

    JTask* t = (JTask*)gc_alloc_object(s, OBJ_TASK, sizeof(JTask));
    JValue* arg_copy = NULL;
    if (argc > 0) {
        arg_copy = (JValue*)malloc(argc * sizeof(JValue));
        if (arg_copy == NULL) j_rt_oom();
        memcpy(arg_copy, args, argc * sizeof(JValue));
        j_gc_account(s, argc * sizeof(JValue));
    }
    t->fn = f;
    t->args = arg_copy;
    t->argc = argc;
    t->state = JT_PENDING;
    t->result = j_value_null();
    t->exception = j_value_null();
    t->error = JR_OK;
    t->snap = NULL;
    t->wait_target = j_value_null();
    t->waiters = NULL;
    t->waiter_len = 0;
    t->waiter_cap = 0;
    t->waiter_root = 0;
    t->resume_value = j_value_null();
    t->resume_error = JR_OK;
    t->resume_kind = JTRK_NONE;
    /* async v1: explicit, complete initialization (GC node reuse safety). */
    t->kind = JTASK_BYTECODE;
    t->timer_deadline = 0;
    t->timer_seq = 0;

    j_root_restore(s, mark);

    JValue result;
    result.tag = JV_TASK;
    result.as.ptr = t;
    *out = result;
    return JR_OK;
}

JResult j_task_start(JState* s, JValue task) {
    JTask* t = task_checked(s, task);
    if (t->state != JT_PENDING) return JR_ERR_BAD_STATE;
    task_enqueue_ready(s, task);
    t->state = JT_READY;
    return JR_OK;
}

/* Cancel (RN-E section 3.1 extended by RN-F section 9.1): PENDING, READY and
 * WAITING are cancellable. A READY task is removed from the FIFO; a WAITING
 * task leaves its target's waiter list. Any snapshot is discarded without
 * resuming it and without running finally bodies. Terminal fields are frozen
 * once, then the wake protocol delivers JR_ERR_CANCELLED to our own waiters.
 * RUNNING and terminal states return JR_ERR_BAD_STATE with no side effects. */
JResult j_task_cancel(JState* s, JValue task) {
    JTask* t = task_checked(s, task);
    if (t->state == JT_PENDING) {
        t->state = JT_CANCELLED;
        t->error = JR_ERR_CANCELLED;
        task_wake_waiters(s, task);
        return JR_OK;
    }
    if (t->state == JT_READY) {
        JTaskQueue* q = &s->tasks;
        size_t idx = q->len;
        for (size_t i = 0; i < q->len; ++i) {
            if (q->items[i].tag == JV_TASK &&
                q->items[i].as.ptr == task.as.ptr) {
                idx = i;
                break;
            }
        }
        if (idx == q->len) abort(); /* READY means present in the FIFO */
        task_queue_remove(s, idx);
        task_discard_snapshot(s, t);
        task_clear_resume(t);
        t->state = JT_CANCELLED;
        t->error = JR_ERR_CANCELLED;
        task_wake_waiters(s, task);
        return JR_OK;
    }
    if (t->state == JT_WAITING) {
        if (t->wait_target.tag != JV_TASK || t->wait_target.as.ptr == NULL) {
            abort(); /* WAITING invariant: registered on a target */
        }
        JTask* target = task_checked(s, t->wait_target);
        task_waiter_remove(s, target, t);
        t->wait_target = j_value_null();
        task_discard_snapshot(s, t);
        task_clear_resume(t);
        t->state = JT_CANCELLED;
        t->error = JR_ERR_CANCELLED;
        task_wake_waiters(s, task);
        return JR_OK;
    }
    if (t->state == JT_TIMED) {
        /* async v1: a TIMED timer leaves the timer queue first, so it can
         * never be promoted after cancellation.  It never held a snapshot. */
        if (t->kind != JTASK_TIMER) abort();
        j_async_remove_timer(s, t);
        t->state = JT_CANCELLED;
        t->error = JR_ERR_CANCELLED;
        task_wake_waiters(s, task);
        return JR_OK;
    }
    return JR_ERR_BAD_STATE;
}

JTaskState j_task_state(JState* s, JValue task) {
    return task_checked(s, task)->state;
}

JResult j_task_result(JState* s, JValue task, JValue* out) {
    JTask* t = task_checked(s, task);
    if (out == NULL) abort();
    if (t->state != JT_COMPLETED) return JR_ERR_BAD_STATE;
    *out = t->result;
    return JR_OK;
}

JResult j_task_exception(JState* s, JValue task, JValue* out) {
    JTask* t = task_checked(s, task);
    if (out == NULL) abort();
    if (t->state != JT_FAILED || j_value_is_null(t->exception)) {
        return JR_ERR_BAD_STATE;
    }
    *out = t->exception;
    return JR_OK;
}

JValue j_task_drive(JState* s) {
    if (s == NULL) abort();
    if (s->vm.running) abort();
    JTaskQueue* q = &s->tasks;
    if (q->len == 0) return j_value_null();

    JValue task = q->items[0];
    task_queue_remove(s, 0);
    JTask* t = task_checked(s, task);
    t->state = JT_RUNNING;

    /* The task was dequeued: keep it alive for the whole slice even when the
     * host holds no root of its own. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &task);

    if (t->kind != JTASK_BYTECODE) {
        /* async v1 helper task (IMMEDIATE / TIMER): zero-step completion.
         * It never enters the VM; result is JV_NULL and waiters are woken
         * by the normal wake protocol (COMPLETED -> JTRK_RESULT JV_NULL). */
        if (t->kind != JTASK_IMMEDIATE && t->kind != JTASK_TIMER) abort();
        if (t->snap != NULL) abort(); /* helpers never take a snapshot */
        t->state = JT_COMPLETED;
        t->result = j_value_null();
        t->exception = j_value_null();
        t->error = JR_OK;
        task_wake_waiters(s, task);
        j_root_restore(s, mark);
        return task;
    }

    JValue out = j_value_null();
    JResult rc = j_vm_task_slice(s, task, &out);

    if (t->state == JT_RUNNING) {
        /* Terminal landing: no allocation happens between the slice's return
         * and these writes (RN-E section 4.6). */
        if (rc == JR_OK) {
            t->state = JT_COMPLETED;
            t->result = out;
            t->error = JR_OK;
        } else if (rc == JR_ERR_UNCAUGHT) {
            t->state = JT_FAILED;
            t->exception = out;
            t->error = JR_ERR_UNCAUGHT;
        } else {
            t->state = JT_FAILED;
            t->error = rc;
        }
        /* Wake protocol (RN-F section 6.4); may grow buffers from here on. */
        task_wake_waiters(s, task);
    } else if (t->state != JT_READY && t->state != JT_WAITING) {
        abort(); /* a slice ends suspended (READY/WAITING) or terminal */
    }

    j_root_restore(s, mark);
    return task;
}

JResult j_task_await(JState* s, JValue task, JValue* out) {
    if (s == NULL || out == NULL) abort();
    if (s->vm.running) abort();
    JTask* t = task_checked(s, task);

    /* Root the target for the whole await: while other tasks run, the target
     * can be cancelled out of the FIFO and would otherwise lose its root. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &task);

    if (t->state == JT_PENDING) {
        JResult sr = j_task_start(s, task);
        if (sr != JR_OK) {
            j_root_restore(s, mark);
            return sr;
        }
    }

    JResult result = JR_OK;
    for (;;) {
        if (t->state == JT_COMPLETED) {
            *out = t->result;
            result = JR_OK;
            break;
        }
        if (t->state == JT_FAILED) {
            result = t->error;
            if (t->error == JR_ERR_UNCAUGHT) *out = t->exception;
            break;
        }
        if (t->state == JT_CANCELLED) {
            result = JR_ERR_CANCELLED;
            break;
        }
        /* async v1: promote every timer that is due at the current virtual
         * time, then re-check the target (a promoted timer task may now be
         * READY; terminal delivery is unchanged). */
        j_async_promote_timers(s);
        if (t->state == JT_COMPLETED) {
            *out = t->result;
            result = JR_OK;
            break;
        }
        if (t->state == JT_FAILED) {
            result = t->error;
            if (t->error == JR_ERR_UNCAUGHT) *out = t->exception;
            break;
        }
        if (t->state == JT_CANCELLED) {
            result = JR_ERR_CANCELLED;
            break;
        }
        /* READY, WAITING or (defensively) PENDING: advance the FIFO by one
         * slice.  When the FIFO is empty but timers remain, jump the virtual
         * clock to the earliest deadline and retry (T3).  Only when neither
         * a ready task nor a timer remains is the scheduler stuck; report
         * DEADLOCK without touching last_error (RN-F). */
        if (s->tasks.len != 0) {
            JValue drove = j_task_drive(s);
            if (j_value_is_null(drove)) {
                result = JR_ERR_DEADLOCK;
                break;
            }
            continue;
        }
        if (s->async.timer_len != 0) {
            s->async.now_ms = s->async.timer_deadlines[0];
            continue;
        }
        result = JR_ERR_DEADLOCK;
        break;
    }

    j_root_restore(s, mark);
    return result;
}

/* ======================================================================== */
/* async v1: the single-threaded event loop entry (contract section 6.4)   */
/* ======================================================================== */

JResult j_async_run_main(JState* s, JValue fn, const JValue* args,
                         size_t argc, JValue* out) {
    JValue entry = j_value_null();
    JValue target;
    JValue captured = j_value_null();
    size_t mark;
    bool adopted = false;
    bool draining = false;
    JResult rc;

    if (s == NULL || out == NULL) abort();
    if (s->vm.running || s->async.loop_active) abort();

    /* Recoverable preflight failures (arity / bad encoding) leave *out
     * untouched, return the same code and never enter the loop. */
    rc = j_task_new(s, fn, args, argc, &entry);
    if (rc != JR_OK) return rc;

    /* Root slots: entry, current target (adopted task) and the captured
     * main result.  All three stay rooted for the whole loop, so objects
     * allocated by background tasks during DRAIN cannot collect them. */
    mark = j_root_mark(s);
    j_root_push(s, &entry);
    rc = j_task_start(s, entry);
    if (rc != JR_OK) {
        j_root_restore(s, mark);
        return rc;
    }
    target = entry;
    j_root_push(s, &target);
    j_root_push(s, &captured);

    s->async.loop_active = true;
    /* Read the effective whole-program budget once: max_steps == 0 means the
     * VM default 10,000,000; UINT64_MAX means unlimited. */
    s->async.steps_left =
        (s->vm.max_steps == 0) ? UINT64_C(10000000) : s->vm.max_steps;

    for (;;) {
        j_async_promote_timers(s);

        if (!draining) {
            JTask* t = task_checked(s, target);
            if (t->state == JT_COMPLETED) {
                if (!adopted && t->result.tag == JV_TASK) {
                    /* Adopt the returned Task exactly once and make it the
                     * new target (kept rooted through the target slot). */
                    JTask* nt = task_checked(s, t->result);
                    target = t->result;
                    adopted = true;
                    if (nt->state == JT_PENDING) {
                        JResult sr = j_task_start(s, target);
                        if (sr != JR_OK) {
                            rc = sr;
                            goto finish;
                        }
                    }
                    continue;
                }
                captured = t->result;
                draining = true;
                continue;
            }
            if (t->state == JT_FAILED) {
                if (t->error == JR_ERR_UNCAUGHT) {
                    rc = JR_ERR_UNCAUGHT;
                    captured = t->exception;
                } else {
                    rc = t->error;
                }
                goto finish; /* main failed: do not drain background work */
            }
            if (t->state == JT_CANCELLED) {
                rc = JR_ERR_CANCELLED;
                goto finish;
            }
        }

        if (s->tasks.len != 0) {
            JValue drove = j_task_drive(s);
            if (drove.tag == JV_TASK && drove.as.ptr != NULL) {
                JTask* dt = (JTask*)drove.as.ptr;
                /* The whole-program budget is the one failure that aborts
                 * the loop even during DRAIN. */
                if (dt->state == JT_FAILED &&
                    dt->error == JR_ERR_STEP_LIMIT) {
                    rc = JR_ERR_STEP_LIMIT;
                    goto finish;
                }
            }
            continue;
        }

        if (s->async.timer_len != 0) {
            /* T3: the ready FIFO is empty; jump the virtual clock to the
             * earliest deadline (0 steps) and let T1 promote on retry. */
            s->async.now_ms = s->async.timer_deadlines[0];
            continue;
        }

        /* T4 silent point. */
        if (!draining) {
            s->vm.last_error.code = JR_ERR_DEADLOCK;
            s->vm.last_error.fn = j_value_null();
            s->vm.last_error.ip = 0;
            s->vm.last_error.line = 0;
            rc = JR_ERR_DEADLOCK;
            goto finish;
        }
        rc = JR_OK;
        goto finish;
    }

finish:
    s->async.loop_active = false;
    if (rc == JR_OK || rc == JR_ERR_UNCAUGHT) *out = captured;
    j_root_restore(s, mark);
    return rc;
}
