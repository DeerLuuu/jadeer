#include "runtime_internal.h"

#include <stdlib.h>

/* RN-D: immutable JThrowable objects.
 *
 * A throwable is carried as a JValue handle with tag JV_OBJECT whose
 * pointer refers to an OBJ_THROWABLE GC object (the same handle pattern as
 * JClass and JModule). The class, message string and cause are ordinary GC
 * children; the throwable holds no malloc buffer of its own. */

/* True when v is a well-formed throwable handle. Never aborts. */
bool j_value_is_throwable(JValue v) {
    if (v.tag != JV_OBJECT || v.as.ptr == NULL) return false;
    return ((JGcObject*)v.as.ptr)->kind == OBJ_THROWABLE;
}

/* Strict handle check: a non-throwable argument is a programming error. */
static JThrowable* throwable_check(JState* s, JValue t) {
    if (s == NULL) abort();
    if (!j_value_is_throwable(t)) abort();
    return (JThrowable*)t.as.ptr;
}

/* Validate a class handle (programming error on mismatch). */
static JClass* throwable_class_checked(JState* s, JValue cls) {
    if (s == NULL || cls.tag != JV_OBJECT || cls.as.ptr == NULL) abort();
    JGcObject* header = (JGcObject*)cls.as.ptr;
    if (header->kind != OBJ_CLASS) abort();
    return (JClass*)header;
}

/* Validate a message argument: JV_NULL or a string handle. */
static JString* throwable_message_checked(JState* s, JValue message) {
    if (message.tag == JV_NULL) return NULL;
    if (message.tag != JV_STRING || message.as.ptr == NULL) abort();
    JGcObject* header = (JGcObject*)message.as.ptr;
    if (header->kind != OBJ_STRING) abort();
    (void)s;
    return (JString*)header;
}

JValue j_throwable_new(JState* s, JValue cls, JValue message, JValue cause) {
    if (s == NULL) abort();
    JClass* cls_obj = throwable_class_checked(s, cls);
    JString* msg_obj = throwable_message_checked(s, message);
    if (cause.tag != JV_NULL && !j_value_is_throwable(cause)) abort();

    /* Root the three input handles before the allocation, because the
     * allocation may trigger a stress collection. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &cls);
    j_root_push(s, &message);
    j_root_push(s, &cause);

    JThrowable* t = (JThrowable*)gc_alloc_object(s, OBJ_THROWABLE,
                                                 sizeof(JThrowable));
    t->cls = cls_obj;
    t->message = msg_obj;
    t->cause = cause;

    j_root_restore(s, mark);

    JValue result;
    result.tag = JV_OBJECT;
    result.as.ptr = t;
    return result;
}

JValue j_throwable_class(JState* s, JValue t) {
    JThrowable* th = throwable_check(s, t);
    JValue result;
    result.tag = JV_OBJECT;
    result.as.ptr = th->cls;
    return result;
}

JValue j_throwable_message(JState* s, JValue t) {
    JThrowable* th = throwable_check(s, t);
    if (th->message == NULL) return j_value_null();
    JValue result;
    result.tag = JV_STRING;
    result.as.ptr = th->message;
    return result;
}

JValue j_throwable_cause(JState* s, JValue t) {
    JThrowable* th = throwable_check(s, t);
    return th->cause;
}

bool j_throwable_matches(JState* s, JValue t, JValue cls) {
    JThrowable* th = throwable_check(s, t);
    if (cls.tag == JV_NULL) return true;
    (void)throwable_class_checked(s, cls);

    JValue own;
    own.tag = JV_OBJECT;
    own.as.ptr = th->cls;
    return j_class_is_kind(s, own, cls);
}
