#include "runtime_internal.h"

#include <stdlib.h>

/* RN-C: native JFunction descriptions and JCallable references.
 *
 * A JFunction stores a host callback (JNativeFn) plus arity/variadic metadata.
 * A JCallable either references a function directly (receiver.tag == JV_NULL)
 * or carries a bound receiver. Dynamic call arity is checked by the caller
 * side before the callback runs; the receiver is never injected into args. */

/* Validate a function handle (programming error on mismatch). */
static JFunction* function_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_FUNCTION || v.as.ptr == NULL) {
        abort();
    }
    JGcObject* header = (JGcObject*)v.as.ptr;
    if (header->kind != OBJ_FUNCTION) {
        abort();
    }
    return (JFunction*)header;
}

/* Validate a callable handle (programming error on mismatch). */
static JCallable* callable_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_CALLABLE || v.as.ptr == NULL) {
        abort();
    }
    JGcObject* header = (JGcObject*)v.as.ptr;
    if (header->kind != OBJ_CALLABLE) {
        abort();
    }
    return (JCallable*)header;
}

/* True when argc satisfies the function's arity/variadic contract. */
static bool function_accepts(const JFunction* f, size_t argc) {
    if (f->variadic) {
        return argc >= f->arity;
    }
    return argc == f->arity;
}

JValue j_function_new(JState* s, JValue name, size_t arity,
                      bool variadic, JNativeFn fn) {
    if (s == NULL) {
        abort();
    }
    if (name.tag != JV_STRING || name.as.ptr == NULL) {
        abort();
    }
    if (fn == NULL) {
        abort();
    }

    /* Keep the function name alive across the stress collection inside
     * gc_alloc_object. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &name);

    JFunction* f = (JFunction*)gc_alloc_object(s, OBJ_FUNCTION, sizeof(JFunction));
    f->name = (JString*)name.as.ptr;
    f->arity = arity;
    f->variadic = variadic;
    f->fn = fn;

    j_root_restore(s, mark);

    JValue result;
    result.tag = JV_FUNCTION;
    result.as.ptr = f;
    return result;
}

JValue j_function_name(JState* s, JValue fn) {
    JFunction* f = function_check(s, fn);
    JValue result;
    result.tag = JV_STRING;
    result.as.ptr = f->name;
    return result;
}

size_t j_function_arity(JState* s, JValue fn) {
    return function_check(s, fn)->arity;
}

bool j_function_is_variadic(JState* s, JValue fn) {
    return function_check(s, fn)->variadic;
}

JResult j_function_call(JState* s, JValue fn,
                        const JValue* args, size_t argc, JValue* out) {
    if (s == NULL) {
        abort();
    }
    /* Recoverable tag error: *out is left untouched and nothing is allocated. */
    if (fn.tag != JV_FUNCTION) {
        return JR_ERR_BAD_TAG;
    }
    JFunction* f = function_check(s, fn);

    /* Recoverable arity error: nothing is allocated and the callback is not
     * entered; *out is left untouched. */
    if (!function_accepts(f, argc)) {
        return JR_ERR_ARITY;
    }
    if (argc > 0 && args == NULL) {
        abort();
    }
    if (out == NULL) {
        abort();
    }

    /* A callback may allocate and therefore trigger a stress collection.
     * Keep the callee and the argument values reachable for its duration.
     * (The callable/function caller is still responsible for rooting the
     * buffers themselves, e.g. args pointing into an object's field buffer.) */
    size_t mark = j_root_mark(s);
    j_root_push(s, &fn);
    for (size_t i = 0; i < argc; ++i) {
        j_root_push(s, (JValue*)&args[i]);
    }

    void* saved_ctx = s->native_ctx;
    s->native_ctx = (void*)f;
    JResult result = f->fn(s, args, argc, out);
    s->native_ctx = saved_ctx;

    j_root_restore(s, mark);
    return result;
}

JValue j_callable_from_function(JState* s, JValue fn) {
    if (s == NULL) {
        abort();
    }
    if (fn.tag != JV_FUNCTION) {
        /* Recoverable error (programming contract section 4.2/6.3). The
         * return type is JValue, so the JR_ERR_BAD_TAG outcome is reported
         * in band as JV_NULL = in-band error (contract clarification: there
         * is no JV_NULL-shaped callable, so JV_NULL is unambiguous here).
         * Zero side effects: nothing is allocated. */
        return j_value_null();
    }
    JFunction* f = function_check(s, fn);

    /* Keep the referenced function alive across the stress collection inside
     * gc_alloc_object. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &fn);

    JCallable* c = (JCallable*)gc_alloc_object(s, OBJ_CALLABLE, sizeof(JCallable));
    c->fn = f;
    c->receiver = j_value_null();

    j_root_restore(s, mark);

    JValue result;
    result.tag = JV_CALLABLE;
    result.as.ptr = c;
    return result;
}

JValue j_callable_bind(JState* s, JValue callable, JValue receiver) {
    if (s == NULL) {
        abort();
    }

    JFunction* f;
    if (callable.tag == JV_FUNCTION) {
        f = function_check(s, callable);
    } else if (callable.tag == JV_CALLABLE) {
        JCallable* c = callable_check(s, callable);
        if (c->receiver.tag != JV_NULL) {
            /* Already bound: re-binding is a programming error. To change the
             * binding, create a new callable from the function instead. */
            abort();
        }
        if (c->fn == NULL) {
            abort();
        }
        f = c->fn;
    } else {
        abort();
    }

    /* Root the source handle (keeps either the function or the unbound
     * callable and, transitively, its function alive) and the receiver across
     * the stress collection inside gc_alloc_object. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &callable);
    j_root_push(s, &receiver);

    JCallable* c = (JCallable*)gc_alloc_object(s, OBJ_CALLABLE, sizeof(JCallable));
    c->fn = f;
    c->receiver = receiver;

    j_root_restore(s, mark);

    JValue result;
    result.tag = JV_CALLABLE;
    result.as.ptr = c;
    return result;
}

JValue j_callable_receiver(JState* s, JValue callable) {
    return callable_check(s, callable)->receiver;
}

JValue j_callable_function(JState* s, JValue callable) {
    JCallable* c = callable_check(s, callable);
    if (c->fn == NULL) {
        abort();
    }
    JValue result;
    result.tag = JV_FUNCTION;
    result.as.ptr = c->fn;
    return result;
}

JResult j_callable_call(JState* s, JValue callable,
                        const JValue* args, size_t argc, JValue* out) {
    if (s == NULL) {
        abort();
    }
    /* Recoverable tag error (JV_NULL included): *out is left untouched and
     * nothing is allocated. */
    if (callable.tag != JV_CALLABLE) {
        return JR_ERR_BAD_TAG;
    }
    JCallable* c = callable_check(s, callable);
    JFunction* f = c->fn;
    if (f == NULL) {
        abort();
    }

    /* Recoverable arity error: nothing is allocated and the callback is not
     * entered; *out is left untouched. */
    if (!function_accepts(f, argc)) {
        return JR_ERR_ARITY;
    }
    if (argc > 0 && args == NULL) {
        abort();
    }
    if (out == NULL) {
        abort();
    }

    /* Keep the callable (and therefore its function and bound receiver) and
     * the argument values alive across a stress collection triggered by the
     * callback. The receiver is NOT prepended to args and argc is unchanged:
     * it is invisible to the callback at this stage. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &callable);
    for (size_t i = 0; i < argc; ++i) {
        j_root_push(s, (JValue*)&args[i]);
    }

    void* saved_ctx = s->native_ctx;
    s->native_ctx = (void*)f;
    JResult result = f->fn(s, args, argc, out);
    s->native_ctx = saved_ctx;

    j_root_restore(s, mark);
    return result;
}
