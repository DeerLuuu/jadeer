/* Self-tests for RN-C callable values: JFunction (native callbacks and arity)
 * and JCallable (plain references and bound receivers), including dynamic-call
 * error paths and identity equality / unhashability.
 * Contract: docs/RUNTIME_NATIVE_OBJECT_TYPES_CONTRACT.md sections 3, 4, 6, 7. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}
#include "../src/runtime_internal.h"


#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

/* ---- White-box ABI assertions (frozen RN-C layouts) ---- */

_Static_assert(JR_ERR_ARITY == 6, "RN-C arity error");
_Static_assert(JV_FUNCTION == 10 && JV_CALLABLE == 11,
               "RN-C function/callable tags");
_Static_assert(OBJ_FUNCTION == 8 && OBJ_CALLABLE == 9 && OBJ_CLASS == 11,
               "RN-C object kinds");
_Static_assert(offsetof(JFunction, name) == sizeof(JGcObject),
               "JFunction.name offset");
_Static_assert(offsetof(JCallable, fn) == sizeof(JGcObject),
               "JCallable.fn offset");
#if defined(_WIN64)
_Static_assert(sizeof(JFunction) == 56, "JFunction size on x64");
_Static_assert(sizeof(JCallable) == 48, "JCallable size on x64");
_Static_assert(offsetof(JFunction, arity) == 32, "JFunction.arity offset");
_Static_assert(offsetof(JFunction, variadic) == 40, "JFunction.variadic offset");
_Static_assert(offsetof(JFunction, fn) == 48, "JFunction.fn offset");
_Static_assert(offsetof(JCallable, receiver) == 32, "JCallable.receiver offset");
#endif

/* ---- Helpers and recording callbacks ---- */

static JValue make_string(JState* s, const char* text) {
    JValue out;
    out.tag = JV_NULL;
    out.as.ptr = NULL;
    CHECK(j_string_new(s, text, strlen(text), &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    return out;
}

#define RECORD_MAX 8
static int g_calls = 0;
static size_t g_argc = SIZE_MAX;
static JValue g_args[RECORD_MAX];

static void reset_recorder(void) {
    g_calls = 0;
    g_argc = SIZE_MAX;
    for (size_t i = 0; i < RECORD_MAX; ++i) {
        g_args[i] = j_value_null();
    }
}

/* Records the exact args buffer contents and returns their float sum. */
static JResult record_sum(JState* s, const JValue* args, size_t argc, JValue* out) {
    (void)s;
    g_calls++;
    g_argc = argc;
    double sum = 0.0;
    for (size_t i = 0; i < argc && i < RECORD_MAX; ++i) {
        g_args[i] = args[i];
        if (args[i].tag == JV_FLOAT) {
            double d = 0.0;
            CHECK(j_value_as_float(args[i], &d) == JR_OK);
            sum += d;
        }
    }
    *out = j_value_float(sum);
    return JR_OK;
}

/* Always fails with a caller-visible JResult and does not touch *out. */
static JResult fail_fn(JState* s, const JValue* args, size_t argc, JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    (void)out;
    g_calls++;
    return JR_ERR_RANGE;
}

/* Allocates a fresh GC string inside the callback (used under stress). */
static JResult allocate_string_fn(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    g_calls++;
    g_argc = argc;
    for (size_t i = 0; i < argc && i < RECORD_MAX; ++i) {
        g_args[i] = args[i];
    }
    CHECK(j_string_new(s, "allocated", 9, out) == JR_OK);
    return JR_OK;
}

static JValue sentinel_value(void) {
    return j_value_float(12345.5);
}

/* ---- RN-C-P-08: function metadata ---- */

static void test_function_metadata(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = make_string(s, "add");
    j_root_push(s, &name);

    size_t before = j_gc_object_count(s);
    JValue fn = j_function_new(s, name, 2, false, record_sum);
    CHECK(fn.tag == JV_FUNCTION);
    CHECK(fn.as.ptr != NULL);
    CHECK(j_gc_object_count(s) == before + 1);
    j_root_push(s, &fn);

    JFunction* f = (JFunction*)fn.as.ptr;
    CHECK(f->header.kind == OBJ_FUNCTION);
    CHECK(f->name == (JString*)name.as.ptr);
    CHECK(f->arity == 2);
    CHECK(f->variadic == false);
    CHECK(f->fn == record_sum);

    CHECK(j_function_arity(s, fn) == 2);
    CHECK(j_function_is_variadic(s, fn) == false);
    JValue got_name = j_function_name(s, fn);
    CHECK(got_name.tag == JV_STRING);
    CHECK(got_name.as.ptr == name.as.ptr); /* live reference, same handle */
    CHECK(j_string_equal(s, got_name, name));
    CHECK(j_value_equal(s, fn, fn));

    JValue vname = make_string(s, "variadic");
    j_root_push(s, &vname);
    JValue vfn = j_function_new(s, vname, 1, true, record_sum);
    j_root_push(s, &vfn);
    CHECK(j_function_arity(s, vfn) == 1);
    CHECK(j_function_is_variadic(s, vfn) == true);
    CHECK(j_function_name(s, vfn).as.ptr == vname.as.ptr);
    CHECK(((JFunction*)vfn.as.ptr)->fn == record_sum);

    JValue zfn = j_function_new(s, name, 0, false, record_sum);
    j_root_push(s, &zfn);
    CHECK(j_function_arity(s, zfn) == 0);
    CHECK(j_function_is_variadic(s, zfn) == false);
    CHECK(j_function_name(s, zfn).as.ptr == name.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("function_metadata: OK\n");
}

/* ---- RN-C-P-09 / RN-C-P-10: callback success and error passthrough ---- */

static void test_function_call_success(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    reset_recorder();

    JValue name = make_string(s, "sum");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 2, false, record_sum);
    j_root_push(s, &fn);

    JValue args[2];
    args[0] = j_value_float(1.5);
    args[1] = j_value_float(2.25);
    JValue out = sentinel_value();
    CHECK(j_function_call(s, fn, args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 3.75);
    CHECK(g_calls == 1);
    CHECK(g_argc == 2);
    CHECK(g_args[0].tag == JV_FLOAT && g_args[0].as.f == 1.5);
    CHECK(g_args[1].tag == JV_FLOAT && g_args[1].as.f == 2.25);

    /* Variadic: extra args are passed through unchanged. */
    JValue vname = make_string(s, "vsum");
    j_root_push(s, &vname);
    JValue vfn = j_function_new(s, vname, 1, true, record_sum);
    j_root_push(s, &vfn);
    reset_recorder();
    JValue vargs[4];
    vargs[0] = j_value_float(1.0);
    vargs[1] = j_value_float(2.0);
    vargs[2] = j_value_float(4.0);
    vargs[3] = j_value_float(8.0);
    out = sentinel_value();
    CHECK(j_function_call(s, vfn, vargs, 4, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 15.0);
    CHECK(g_calls == 1);
    CHECK(g_argc == 4);
    for (size_t i = 0; i < 4; ++i) {
        CHECK(g_args[i].tag == JV_FLOAT);
        CHECK(g_args[i].as.f == vargs[i].as.f);
    }

    /* Zero args with args == NULL is legal for an arity-0 function. */
    reset_recorder();
    JValue zfn = j_function_new(s, name, 0, false, record_sum);
    j_root_push(s, &zfn);
    out = sentinel_value();
    CHECK(j_function_call(s, zfn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 0.0);
    CHECK(g_calls == 1);
    CHECK(g_argc == 0);

    /* Pointer-valued arguments arrive untouched (no receiver is injected). */
    reset_recorder();
    JValue sv = make_string(s, "payload");
    j_root_push(s, &sv);
    JValue pargs[1];
    pargs[0] = sv;
    JValue pfn = j_function_new(s, name, 0, true, record_sum);
    j_root_push(s, &pfn);
    out = sentinel_value();
    CHECK(j_function_call(s, pfn, pargs, 1, &out) == JR_OK);
    CHECK(g_calls == 1);
    CHECK(g_argc == 1);
    CHECK(g_args[0].tag == JV_STRING);
    CHECK(g_args[0].as.ptr == sv.as.ptr);
    reset_recorder();

    /* Error passthrough: a non-OK JResult from the callback is returned as is
       and *out is not read by the caller. */
    reset_recorder();
    JValue failf = j_function_new(s, name, 0, false, fail_fn);
    j_root_push(s, &failf);
    out = sentinel_value();
    CHECK(j_function_call(s, failf, NULL, 0, &out) == JR_ERR_RANGE);
    CHECK(g_calls == 1);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 12345.5); /* fail_fn never wrote *out */

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("function_call_success: OK\n");
}

/* ---- RN-C-N-03: arity / tag errors are recoverable and side-effect free ---- */

static void test_function_call_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    reset_recorder();

    JValue name = make_string(s, "fixed2");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 2, false, record_sum);
    j_root_push(s, &fn);
    JValue vfn = j_function_new(s, name, 1, true, record_sum);
    j_root_push(s, &vfn);
    JValue zfn = j_function_new(s, name, 0, false, record_sum);
    j_root_push(s, &zfn);
    JValue v0fn = j_function_new(s, name, 0, true, record_sum);
    j_root_push(s, &v0fn);

    JValue arg = j_value_float(1.0);
    JValue out = sentinel_value();
    size_t count_before = j_gc_object_count(s);

    /* Fixed arity: too few and too many are both JR_ERR_ARITY. */
    CHECK(j_function_call(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
    CHECK(j_function_call(s, fn, &arg, 1, &out) == JR_ERR_ARITY);
    CHECK(j_function_call(s, fn, &arg, 3, &out) == JR_ERR_ARITY);
    /* Variadic: argc < arity is an error; argc == arity is accepted. */
    CHECK(j_function_call(s, vfn, NULL, 0, &out) == JR_ERR_ARITY);
    /* Fixed arity 0: exactly zero args only. */
    CHECK(j_function_call(s, zfn, &arg, 1, &out) == JR_ERR_ARITY);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 12345.5); /* sentinel untouched by every failed call */
    CHECK(g_calls == 0);
    CHECK(j_gc_object_count(s) == count_before);

    /* Variadic arity 0 accepts every argc: zero args, then extras. */
    out = sentinel_value();
    CHECK(j_function_call(s, v0fn, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 0.0);
    CHECK(g_calls == 1);
    CHECK(g_argc == 0);
    JValue many[3];
    many[0] = j_value_float(1.0);
    many[1] = j_value_float(2.0);
    many[2] = j_value_float(4.0);
    out = sentinel_value();
    CHECK(j_function_call(s, v0fn, many, 3, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 7.0);
    CHECK(g_calls == 2);
    CHECK(g_argc == 3);
    reset_recorder();
    out = sentinel_value();

    /* Wrong tags: JR_ERR_BAD_TAG, no callback, no allocation, *out untouched. */
    JValue strv = make_string(s, "not a function");
    j_root_push(s, &strv);
    JValue bad_values[8];
    bad_values[0] = j_value_null();
    bad_values[1] = j_value_bool(true);
    bad_values[2] = j_value_float(1.0);
    bad_values[3] = strv;
    bad_values[4] = fn; /* JV_FUNCTION but passed where... see below */
    bad_values[5].tag = JV_TASK;
    bad_values[5].as.ptr = NULL;
    bad_values[6].tag = JV_INT;
    bad_values[6].as.ptr = NULL;
    bad_values[7] = j_value_bool(false);

    count_before = j_gc_object_count(s);
    for (size_t i = 0; i < 8; ++i) {
        if (bad_values[i].tag == JV_FUNCTION) {
            continue; /* a valid function is tested positively elsewhere */
        }
        out = sentinel_value();
        CHECK(j_function_call(s, bad_values[i], NULL, 0, &out) == JR_ERR_BAD_TAG);
        CHECK(out.tag == JV_FLOAT);
        CHECK(out.as.f == 12345.5);
    }
    CHECK(g_calls == 0);
    CHECK(j_gc_object_count(s) == count_before);

    /* A valid function handle with valid arity still works (sanity). */
    JValue args2[2];
    args2[0] = j_value_float(3.0);
    args2[1] = j_value_float(4.0);
    out = sentinel_value();
    CHECK(j_function_call(s, fn, args2, 2, &out) == JR_OK);
    CHECK(out.as.f == 7.0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("function_call_errors: OK\n");
}

/* ---- RN-C-P-11: callable_from_function and accessors ---- */

static void test_callable_from_function(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = make_string(s, "fn");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 1, false, record_sum);
    j_root_push(s, &fn);

    size_t before = j_gc_object_count(s);
    JValue cal = j_callable_from_function(s, fn);
    CHECK(cal.tag == JV_CALLABLE);
    CHECK(cal.as.ptr != NULL);
    CHECK(j_gc_object_count(s) == before + 1);
    j_root_push(s, &cal);

    JCallable* c = (JCallable*)cal.as.ptr;
    CHECK(c->header.kind == OBJ_CALLABLE);
    CHECK(c->fn == (JFunction*)fn.as.ptr);
    CHECK(c->receiver.tag == JV_NULL);
    CHECK(j_callable_receiver(s, cal).tag == JV_NULL);
    CHECK(j_callable_receiver(s, cal).as.ptr == NULL);
    JValue f = j_callable_function(s, cal);
    CHECK(f.tag == JV_FUNCTION);
    CHECK(f.as.ptr == fn.as.ptr);
    CHECK(j_value_equal(s, f, fn));
    CHECK(j_value_equal(s, cal, cal));
    CHECK(!j_value_equal(s, cal, fn));

    /* A second reference is a distinct callable object. */
    JValue cal2 = j_callable_from_function(s, fn);
    j_root_push(s, &cal2);
    CHECK(cal2.tag == JV_CALLABLE);
    CHECK(cal2.as.ptr != cal.as.ptr);
    CHECK(!j_value_equal(s, cal, cal2));
    CHECK(j_callable_function(s, cal2).as.ptr == fn.as.ptr);

    /* Error path (contract clarification): JV_NULL = in-band error.
       The tag/kind check happens before any allocation, so a bad tag returns
       JV_NULL with zero side effects and no new GC object. */
    JValue strv = make_string(s, "str");
    j_root_push(s, &strv);
    JValue bad_inputs[5];
    bad_inputs[0] = j_value_null();
    bad_inputs[1] = j_value_bool(true);
    bad_inputs[2] = strv;
    bad_inputs[3] = cal; /* JV_CALLABLE is not a JV_FUNCTION */
    bad_inputs[4].tag = JV_TASK;
    bad_inputs[4].as.ptr = NULL;
    size_t count_before = j_gc_object_count(s);
    for (size_t i = 0; i < 5; ++i) {
        JValue bad = j_callable_from_function(s, bad_inputs[i]);
        CHECK(bad.tag == JV_NULL); /* JV_NULL = in-band error (contract clarification) */
        CHECK(bad.as.ptr == NULL);
        CHECK(j_gc_object_count(s) == count_before);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("callable_from_function: OK\n");
}

/* ---- RN-C-P-12: bind and invoke with different receiver kinds ---- */

static void test_bind_and_call(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    reset_recorder();

    JValue name = make_string(s, "sum");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 2, false, record_sum);
    j_root_push(s, &fn);
    JValue unbound = j_callable_from_function(s, fn);
    j_root_push(s, &unbound);

    JValue cn = make_string(s, "Receiver");
    j_root_push(s, &cn);
    JValue cls = j_class_new(s, cn, j_value_null(), NULL, 0);
    j_root_push(s, &cls);
    JValue recv = j_object_new(s, cls);
    j_root_push(s, &recv);

    /* Bind an unbound callable to an object receiver. */
    size_t before = j_gc_object_count(s);
    JValue bound = j_callable_bind(s, unbound, recv);
    CHECK(bound.tag == JV_CALLABLE);
    CHECK(bound.as.ptr != unbound.as.ptr);
    CHECK(j_gc_object_count(s) == before + 1);
    j_root_push(s, &bound);
    CHECK(j_callable_receiver(s, bound).tag == JV_OBJECT);
    CHECK(j_callable_receiver(s, bound).as.ptr == recv.as.ptr);
    CHECK(j_callable_function(s, bound).as.ptr == fn.as.ptr);
    /* The source callable stays unbound. */
    CHECK(j_callable_receiver(s, unbound).tag == JV_NULL);
    CHECK(!j_value_equal(s, bound, unbound));

    /* Calling the bound callable passes only args to the callback: receiver
       is not injected and argc is unchanged. */
    JValue args[2];
    args[0] = j_value_float(1.25);
    args[1] = j_value_float(2.75);
    JValue out = sentinel_value();
    CHECK(j_callable_call(s, bound, args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 4.0);
    CHECK(g_calls == 1);
    CHECK(g_argc == 2);
    CHECK(g_args[0].tag == JV_FLOAT && g_args[0].as.f == 1.25);
    CHECK(g_args[1].tag == JV_FLOAT && g_args[1].as.f == 2.75);
    CHECK(g_args[0].tag != JV_OBJECT);

    /* Calling the unbound callable does not receive a receiver either. */
    reset_recorder();
    out = sentinel_value();
    CHECK(j_callable_call(s, unbound, args, 2, &out) == JR_OK);
    CHECK(out.as.f == 4.0);
    CHECK(g_argc == 2);
    CHECK(g_args[0].tag == JV_FLOAT);

    /* bind accepts a JV_FUNCTION directly as well. */
    reset_recorder();
    JValue bound_direct = j_callable_bind(s, fn, recv);
    j_root_push(s, &bound_direct);
    CHECK(bound_direct.tag == JV_CALLABLE);
    CHECK(j_callable_receiver(s, bound_direct).as.ptr == recv.as.ptr);
    CHECK(j_callable_function(s, bound_direct).as.ptr == fn.as.ptr);
    out = sentinel_value();
    CHECK(j_callable_call(s, bound_direct, args, 2, &out) == JR_OK);
    CHECK(out.as.f == 4.0);

    /* Non-object receivers are allowed: string, callable, bool, null. */
    JValue sv = make_string(s, "receiver-string");
    j_root_push(s, &sv);
    JValue bound_str = j_callable_bind(s, unbound, sv);
    j_root_push(s, &bound_str);
    CHECK(bound_str.tag == JV_CALLABLE);
    JValue got_recv = j_callable_receiver(s, bound_str);
    CHECK(got_recv.tag == JV_STRING);
    CHECK(got_recv.as.ptr == sv.as.ptr);
    reset_recorder();
    out = sentinel_value();
    CHECK(j_callable_call(s, bound_str, args, 2, &out) == JR_OK);
    CHECK(out.as.f == 4.0);
    CHECK(g_argc == 2);
    CHECK(g_args[0].tag == JV_FLOAT); /* the string receiver is not injected */

    JValue bound_cal = j_callable_bind(s, unbound, bound);
    j_root_push(s, &bound_cal);
    CHECK(bound_cal.tag == JV_CALLABLE);
    got_recv = j_callable_receiver(s, bound_cal);
    CHECK(got_recv.tag == JV_CALLABLE);
    CHECK(got_recv.as.ptr == bound.as.ptr);
    out = sentinel_value();
    CHECK(j_callable_call(s, bound_cal, args, 2, &out) == JR_OK);
    CHECK(out.as.f == 4.0);

    JValue bound_bool = j_callable_bind(s, unbound, j_value_bool(false));
    j_root_push(s, &bound_bool);
    got_recv = j_callable_receiver(s, bound_bool);
    CHECK(got_recv.tag == JV_BOOL);
    CHECK(got_recv.as.b == false);

    JValue bound_null = j_callable_bind(s, unbound, j_value_null());
    j_root_push(s, &bound_null);
    CHECK(bound_null.tag == JV_CALLABLE);
    CHECK(j_callable_receiver(s, bound_null).tag == JV_NULL);

    /* Fresh bindings are distinct objects even with the same receiver. */
    JValue bound2 = j_callable_bind(s, unbound, recv);
    j_root_push(s, &bound2);
    CHECK(bound2.as.ptr != bound.as.ptr);
    CHECK(!j_value_equal(s, bound, bound2));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("bind_and_call: OK\n");
}

/* ---- RN-C-P-14 / RN-C-N-04: callable dynamic-call errors ---- */

static void test_callable_call_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    reset_recorder();

    JValue name = make_string(s, "cal");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 2, false, record_sum);
    j_root_push(s, &fn);
    JValue unbound = j_callable_from_function(s, fn);
    j_root_push(s, &unbound);
    JValue failf = j_function_new(s, name, 0, false, fail_fn);
    j_root_push(s, &failf);
    JValue failcal = j_callable_from_function(s, failf);
    j_root_push(s, &failcal);

    JValue args[3];
    args[0] = j_value_float(1.0);
    args[1] = j_value_float(2.0);
    args[2] = j_value_float(3.0);
    JValue out = sentinel_value();
    size_t count_before = j_gc_object_count(s);

    /* arity mismatches: JR_ERR_ARITY, sentinel untouched, no callback. */
    CHECK(j_callable_call(s, unbound, NULL, 0, &out) == JR_ERR_ARITY);
    CHECK(j_callable_call(s, unbound, args, 1, &out) == JR_ERR_ARITY);
    CHECK(j_callable_call(s, unbound, args, 3, &out) == JR_ERR_ARITY);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 12345.5);
    CHECK(g_calls == 0);
    CHECK(j_gc_object_count(s) == count_before);

    /* Callback error passthrough. */
    out = sentinel_value();
    CHECK(j_callable_call(s, failcal, NULL, 0, &out) == JR_ERR_RANGE);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 12345.5);
    CHECK(g_calls == 1);
    reset_recorder();

    /* Wrong-tag callable: JR_ERR_BAD_TAG (JV_NULL included), no callback,
       no allocation, *out untouched. */
    JValue strv = make_string(s, "str");
    j_root_push(s, &strv);
    JValue cls_name = make_string(s, "C");
    j_root_push(s, &cls_name);
    JValue cls = j_class_new(s, cls_name, j_value_null(), NULL, 0);
    j_root_push(s, &cls);
    JValue obj = j_object_new(s, cls);
    j_root_push(s, &obj);

    JValue bad_inputs[8];
    bad_inputs[0] = j_value_null();
    bad_inputs[1] = j_value_bool(true);
    bad_inputs[2] = j_value_float(2.0);
    bad_inputs[3] = strv;
    bad_inputs[4] = fn;   /* function is not directly callable via this API */
    bad_inputs[5] = obj;
    bad_inputs[6].tag = JV_TASK;
    bad_inputs[6].as.ptr = NULL;
    bad_inputs[7] = cls;
    count_before = j_gc_object_count(s);
    for (size_t i = 0; i < 8; ++i) {
        out = sentinel_value();
        CHECK(j_callable_call(s, bad_inputs[i], args, 2, &out) == JR_ERR_BAD_TAG);
        CHECK(out.tag == JV_FLOAT);
        CHECK(out.as.f == 12345.5);
    }
    CHECK(g_calls == 0);
    CHECK(j_gc_object_count(s) == count_before);

    /* A valid call still works after all the error paths. */
    out = sentinel_value();
    CHECK(j_callable_call(s, unbound, args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_FLOAT);
    CHECK(out.as.f == 3.0);
    CHECK(g_calls == 1);
    CHECK(g_argc == 2);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("callable_call_errors: OK\n");
}

/* ---- RN-C-P-13 / RN-C-P-15 for functions and callables ---- */

static void test_callable_identity_and_containers(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = make_string(s, "same");
    j_root_push(s, &name);
    JValue f1 = j_function_new(s, name, 1, true, record_sum);
    j_root_push(s, &f1);
    JValue f2 = j_function_new(s, name, 1, true, record_sum);
    j_root_push(s, &f2);
    CHECK(!j_value_equal(s, f1, f2));

    JValue c1 = j_callable_from_function(s, f1);
    j_root_push(s, &c1);
    JValue c1b = j_callable_from_function(s, f1);
    j_root_push(s, &c1b);
    CHECK(j_value_equal(s, c1, c1));
    CHECK(!j_value_equal(s, c1, c1b));
    CHECK(!j_value_equal(s, c1, c1b) && !j_value_equal(s, c1b, c1));
    CHECK(j_value_equal(s, j_callable_function(s, c1), f1));
    CHECK(!j_value_equal(s, j_callable_function(s, c1), f2));

    uint64_t sentinel = UINT64_C(0xA5A5A5A5A5A5A5A5);
    uint64_t h = sentinel;
    CHECK(!j_value_hash(s, f1, &h));
    CHECK(h == sentinel);
    CHECK(!j_value_hash(s, f2, &h));
    CHECK(h == sentinel);
    CHECK(!j_value_hash(s, c1, &h));
    CHECK(h == sentinel);
    CHECK(!j_value_hash(s, c1b, &h));
    CHECK(h == sentinel);

    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, f1);
    j_array_push(s, arr, c1);
    CHECK(j_array_contains(s, arr, f1));
    CHECK(!j_array_contains(s, arr, f2));
    CHECK(j_array_contains(s, arr, c1));
    CHECK(!j_array_contains(s, arr, c1b));

    JValue items[2];
    items[0] = f1;
    items[1] = c1;
    JValue tup = j_tuple_new(s, items, 2);
    j_root_push(s, &tup);
    CHECK(j_tuple_get(s, tup, 0).as.ptr == f1.as.ptr);
    CHECK(j_tuple_get(s, tup, 1).as.ptr == c1.as.ptr);

    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    JValue set = j_set_new(s);
    j_root_push(s, &set);
    bool inserted = true;
    CHECK(j_dict_put(s, dict, f1, j_value_null(), &inserted) == JR_ERR_UNHASHABLE);
    CHECK(inserted == true);
    CHECK(j_dict_put(s, dict, c1, j_value_null(), &inserted) == JR_ERR_UNHASHABLE);
    CHECK(inserted == true);
    CHECK(j_set_add(s, set, f1, &inserted) == JR_ERR_UNHASHABLE);
    CHECK(inserted == true);
    CHECK(j_set_add(s, set, c1, &inserted) == JR_ERR_UNHASHABLE);
    CHECK(inserted == true);
    CHECK(j_dict_len(s, dict) == 0);
    CHECK(j_set_len(s, set) == 0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("callable_identity_and_containers: OK\n");
}

/* ---- Callback allocation under GC stress (call-time root safety) ---- */

static void test_callable_call_under_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    reset_recorder();

    j_gc_set_stress(s, true);

    JValue name = make_string(s, "alloc");
    j_root_push(s, &name);
    JValue fn = j_function_new(s, name, 2, false, allocate_string_fn);
    j_root_push(s, &fn);
    JValue unbound = j_callable_from_function(s, fn);
    j_root_push(s, &unbound);
    JValue recv_sv = make_string(s, "recv");
    j_root_push(s, &recv_sv);
    JValue bound = j_callable_bind(s, unbound, recv_sv);
    j_root_push(s, &bound);

    size_t count_before = j_gc_object_count(s);
    JValue sargs[2];
    sargs[0] = j_value_float(1.0);
    sargs[1] = j_value_float(2.0);
    JValue out = sentinel_value();
    /* The callback allocates a GC string; each allocation runs a stress
       collection. The callee, its function, receiver and args must survive. */
    CHECK(j_callable_call(s, bound, sargs, 2, &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    CHECK(g_calls == 1);
    CHECK(g_argc == 2); /* receiver not injected */
    CHECK(g_args[0].tag == JV_FLOAT);
    CHECK(g_args[1].tag == JV_FLOAT);
    CHECK(j_string_len(s, out) == 9);
    CHECK(memcmp(j_string_data(s, out), "allocated", 9) == 0);
    CHECK(j_gc_object_count(s) > count_before); /* new string is on the list */
    CHECK(j_callable_receiver(s, bound).as.ptr == recv_sv.as.ptr);
    CHECK(j_callable_function(s, bound).as.ptr == fn.as.ptr);
    CHECK(j_function_name(s, fn).as.ptr == name.as.ptr);

    /* Rooted callable keeps the freshly returned string if we root it too. */
    j_root_push(s, &out);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_string_len(s, out) == 9);

    j_root_restore(s, mark);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_gc_set_stress(s, false);
    j_rt_free(s);
    printf("callable_call_under_stress: OK\n");
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI;
       make an unexpected programming-error abort fail with exit code 3. */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_function_metadata();
    test_function_call_success();
    test_function_call_errors();
    test_callable_from_function();
    test_bind_and_call();
    test_callable_call_errors();
    test_callable_identity_and_containers();
    test_callable_call_under_stress();

    printf("all RN-C callable tests passed\n");
    return 0;
}
