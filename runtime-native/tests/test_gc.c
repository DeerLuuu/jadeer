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


#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

/* An array that is never rooted must be reclaimed by a collection. */
static void test_unrooted_collected(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue a = j_array_new(s);
    (void)a; /* deliberately not pushed as a root */
    CHECK(j_gc_object_count(s) == 1);

    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("unrooted_collected: OK\n");
}

/* An array held by a root slot must survive a collection. */
static void test_rooted_survives(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    size_t mark = j_root_mark(s);
    JValue a = j_array_new(s);
    j_root_push(s, &a);
    CHECK(j_gc_object_count(s) == 1);

    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 1);
    CHECK(a.tag == JV_ARRAY);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("rooted_survives: OK\n");
}

/* A child object reachable only through an array element must be marked by
 * gc_mark_object(OBJ_ARRAY), not only by gc_mark_roots. */
static void test_child_marked(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    size_t mark = j_root_mark(s);
    JValue outer = j_array_new(s);
    j_root_push(s, &outer);

    JValue inner = j_array_new(s);
    j_array_push(s, outer, inner);

    CHECK(j_array_len(s, outer) == 1);
    CHECK(j_gc_object_count(s) == 2);

    /* outer is a root; outer.items[0] is inner. Both must survive. */
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 2);

    JValue got = j_array_get(s, outer, 0);
    CHECK(got.tag == JV_ARRAY);
    CHECK(got.as.ptr == inner.as.ptr);

    /* Remove the only root: now outer and inner are both unreachable. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("child_marked: OK\n");
}

/* A cycle with no roots is unreachable and must be reclaimed as well. */
static void test_cycle_collected(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    size_t mark = j_root_mark(s);
    JValue a = j_array_new(s);
    j_root_push(s, &a); /* keep a alive only while creating b */

    JValue b = j_array_new(s);
    j_array_push(s, a, b); /* a -> b */
    j_array_push(s, b, a); /* b -> a (cycle) */
    CHECK(j_gc_object_count(s) == 2);

    j_root_restore(s, mark); /* neither a nor b is a root now */
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("cycle_collected: OK\n");
}

/* Calling collect repeatedly must be safe and must not double-free. */
static void test_repeated_collect(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    size_t mark = j_root_mark(s);
    JValue a = j_array_new(s);
    j_root_push(s, &a);

    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == 1);

    j_root_restore(s, mark);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("repeated_collect: OK\n");
}

/* ================================================================== */
/* RN-C GC tests: JClass / JObject / JFunction / JCallable            */
/* ================================================================== */

static JValue make_string(JState* s, const char* text) {
    JValue out;
    out.tag = JV_NULL;
    out.as.ptr = NULL;
    CHECK(j_string_new(s, text, strlen(text), &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    return out;
}

static void gc_expect_index(JState* s, JValue cls, JValue name, size_t want) {
    size_t idx = SIZE_MAX;
    bool found = false;
    CHECK(j_class_field_index(s, cls, name, &idx, &found) == JR_OK);
    CHECK(found);
    CHECK(idx == want);
}

static JResult gc_dummy_fn(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_null();
    return JR_OK;
}

/* Allocates a fresh GC string inside the callback (used under stress). */
static JResult gc_alloc_fn(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)args;
    (void)argc;
    CHECK(j_string_new(s, "from-callback", 13, out) == JR_OK);
    return JR_OK;
}

/* RN-C-P-GC1 (object family): a rooted object keeps its class chain, class
 * names, field-name strings and field children (array/string) alive; none of
 * those children is rooted on its own. Dropping the only root reclaims the
 * whole family. */
static void test_rnc_rooted_object_family(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue bname = make_string(s, "GCBase");
    j_root_push(s, &bname);
    JValue fa = make_string(s, "a");
    j_root_push(s, &fa);
    JValue bf[1];
    bf[0] = fa;
    JValue B = j_class_new(s, bname, j_value_null(), bf, 1);
    j_root_push(s, &B);

    JValue cname = make_string(s, "GCChild");
    j_root_push(s, &cname);
    JValue fb = make_string(s, "b");
    j_root_push(s, &fb);
    JValue cf[1];
    cf[0] = fb;
    JValue C = j_class_new(s, cname, B, cf, 1);
    j_root_push(s, &C);

    JValue obj = j_object_new(s, C);
    j_root_push(s, &obj);

    JValue payload = make_string(s, "payload");
    j_root_push(s, &payload);
    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, payload);
    j_object_set(s, obj, 0, arr);
    j_object_set(s, obj, 1, payload);

    /* bname, fa, B, cname, fb, C, obj, payload, arr */
    size_t total = j_gc_object_count(s);
    CHECK(total == 9);

    /* Leave only `obj` rooted: class, names and fields are reachable through
       it alone. */
    j_root_restore(s, mark);
    j_root_push(s, &obj);

    /* Allocate under stress: the collection inside gc_alloc_object must keep
       the whole family alive through mark recursion. */
    j_gc_set_stress(s, true);
    JValue temp = make_string(s, "temp");
    CHECK(temp.tag == JV_STRING);
    j_gc_collect(s); /* temp is unrooted and reclaimed */
    CHECK(j_gc_object_count(s) == total);

    CHECK(j_object_class(s, obj).as.ptr == C.as.ptr);
    CHECK(j_object_field_count(s, obj) == 2);
    CHECK(j_class_name(s, C).as.ptr == cname.as.ptr);
    CHECK(j_class_name(s, B).as.ptr == bname.as.ptr);
    CHECK(j_class_base(s, C).as.ptr == B.as.ptr);
    CHECK(j_class_name(s, B).tag == JV_STRING);
    CHECK(strcmp(j_string_data(s, j_class_name(s, C)), "GCChild") == 0);
    CHECK(strcmp(j_string_data(s, j_class_name(s, B)), "GCBase") == 0);
    CHECK(j_class_field_count(s, B) == 1);
    CHECK(j_class_field_count(s, C) == 2);
    gc_expect_index(s, C, fa, 0);
    gc_expect_index(s, C, fb, 1);
    CHECK(j_class_is_kind(s, C, B));
    CHECK(j_class_is_kind(s, C, C));

    CHECK(j_object_get(s, obj, 0).tag == JV_ARRAY);
    CHECK(j_object_get(s, obj, 0).as.ptr == arr.as.ptr);
    CHECK(j_object_get(s, obj, 1).as.ptr == payload.as.ptr);
    CHECK(j_array_len(s, arr) == 1);
    CHECK(j_array_get(s, arr, 0).as.ptr == payload.as.ptr);
    CHECK(strcmp(j_string_data(s, payload), "payload") == 0);

    /* Repeated collect with the root still held is idempotent. */
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == total);

    /* Drop the only root: the whole family is reclaimed. */
    j_root_restore(s, mark);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_gc_set_stress(s, false);
    j_rt_free(s);
    printf("rnc_rooted_object_family: OK\n");
}

/* RN-C-P-GC1 (callable family): a rooted callable keeps its function, function
 * name, bound receiver, receiver class and class name alive; calling it under
 * stress (the callback allocates) must not collect any of them. */
static void test_rnc_rooted_callable_family(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fname = make_string(s, "gc-callable-fn");
    j_root_push(s, &fname);
    JValue fn = j_function_new(s, fname, 0, false, gc_alloc_fn);
    j_root_push(s, &fn);

    JValue rname = make_string(s, "Receiver");
    j_root_push(s, &rname);
    JValue cls = j_class_new(s, rname, j_value_null(), NULL, 0);
    j_root_push(s, &cls);
    JValue recv = j_object_new(s, cls);
    j_root_push(s, &recv);

    JValue unbound = j_callable_from_function(s, fn);
    j_root_push(s, &unbound);
    JValue bound = j_callable_bind(s, unbound, recv);
    j_root_push(s, &bound);

    /* fname, fn, rname, cls, recv, unbound, bound */
    size_t total = j_gc_object_count(s);
    CHECK(total == 7);

    /* Drop the separate roots of fn / receiver / class / names: only the
       callable handles stay rooted. */
    j_root_restore(s, mark);
    j_root_push(s, &unbound);
    j_root_push(s, &bound);

    j_gc_set_stress(s, true);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == total);

    CHECK(j_callable_function(s, bound).as.ptr == fn.as.ptr);
    CHECK(j_callable_receiver(s, bound).tag == JV_OBJECT);
    CHECK(j_callable_receiver(s, bound).as.ptr == recv.as.ptr);
    CHECK(j_callable_receiver(s, unbound).tag == JV_NULL);
    CHECK(j_callable_function(s, unbound).as.ptr == fn.as.ptr);

    CHECK(j_function_name(s, fn).as.ptr == fname.as.ptr);
    CHECK(strcmp(j_string_data(s, j_function_name(s, fn)), "gc-callable-fn") == 0);
    CHECK(j_function_arity(s, fn) == 0);
    CHECK(j_function_is_variadic(s, fn) == false);
    CHECK(j_object_class(s, recv).as.ptr == cls.as.ptr);
    CHECK(j_class_name(s, cls).as.ptr == rname.as.ptr);
    CHECK(strcmp(j_string_data(s, j_class_name(s, cls)), "Receiver") == 0);

    /* Calling under stress: the callback allocates a string, so every
       allocation inside the call triggers a collection. */
    JValue out = j_value_null();
    CHECK(j_callable_call(s, bound, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    CHECK(j_string_len(s, out) == 13);
    CHECK(strcmp(j_string_data(s, out), "from-callback") == 0);

    /* The freshly returned string survives only once rooted. */
    j_root_push(s, &out);
    CHECK(j_gc_object_count(s) == total + 1);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == total + 1);
    CHECK(strcmp(j_string_data(s, out), "from-callback") == 0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_gc_set_stress(s, false);
    j_rt_free(s);
    printf("rnc_rooted_callable_family: OK\n");
}

/* RN-C-P-GC1 (class alone): a rooted derived class keeps the base class, the
 * class names and all field-name strings alive across stress collections. */
static void test_rnc_rooted_class_chain(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue bname = make_string(s, "ClsBase");
    j_root_push(s, &bname);
    JValue fa = make_string(s, "a");
    j_root_push(s, &fa);
    JValue bf[1];
    bf[0] = fa;
    JValue B = j_class_new(s, bname, j_value_null(), bf, 1);
    j_root_push(s, &B);

    JValue cname = make_string(s, "ClsChild");
    j_root_push(s, &cname);
    JValue fb = make_string(s, "b");
    j_root_push(s, &fb);
    JValue cf[1];
    cf[0] = fb;
    JValue C = j_class_new(s, cname, B, cf, 1);
    j_root_push(s, &C);

    /* bname, fa, B, cname, fb, C */
    size_t total = j_gc_object_count(s);
    CHECK(total == 6);

    j_root_restore(s, mark);
    j_root_push(s, &C);

    j_gc_set_stress(s, true);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == total);

    CHECK(j_class_name(s, C).as.ptr == cname.as.ptr);
    CHECK(j_class_name(s, B).as.ptr == bname.as.ptr);
    CHECK(j_class_base(s, C).as.ptr == B.as.ptr);
    CHECK(j_class_base(s, B).tag == JV_NULL);
    CHECK(j_class_field_count(s, C) == 2);
    CHECK(j_class_field_count(s, B) == 1);
    gc_expect_index(s, C, fa, 0);
    gc_expect_index(s, C, fb, 1);
    CHECK(j_class_is_kind(s, C, B));

    j_root_restore(s, mark);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_gc_set_stress(s, false);
    j_rt_free(s);
    printf("rnc_rooted_class_chain: OK\n");
}

/* RN-C-P-GC2: unreachable object graphs with cycles are reclaimed. */
static void test_rnc_cycles(void) {
    /* (a) object.field -> itself */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);

        JValue cname = make_string(s, "SelfClass");
        j_root_push(s, &cname);
        JValue fname = make_string(s, "me");
        j_root_push(s, &fname);
        JValue fields[1];
        fields[0] = fname;
        JValue cls = j_class_new(s, cname, j_value_null(), fields, 1);
        j_root_push(s, &cls);
        JValue obj = j_object_new(s, cls);
        j_root_push(s, &obj);

        j_object_set(s, obj, 0, obj); /* self reference */
        CHECK(j_object_get(s, obj, 0).as.ptr == obj.as.ptr);
        CHECK(j_gc_object_count(s) == 4);

        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* (b) object <-> object */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);

        JValue cname = make_string(s, "PeerClass");
        j_root_push(s, &cname);
        JValue fname = make_string(s, "peer");
        j_root_push(s, &fname);
        JValue fields[1];
        fields[0] = fname;
        JValue cls = j_class_new(s, cname, j_value_null(), fields, 1);
        j_root_push(s, &cls);
        JValue a = j_object_new(s, cls);
        j_root_push(s, &a);
        JValue b = j_object_new(s, cls);
        j_root_push(s, &b);

        j_object_set(s, a, 0, b);
        j_object_set(s, b, 0, a);
        CHECK(j_gc_object_count(s) == 5);

        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* (c) callable.receiver -> object whose field -> callable */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        size_t mark = j_root_mark(s);

        JValue cname = make_string(s, "Holder");
        j_root_push(s, &cname);
        JValue fname = make_string(s, "cb");
        j_root_push(s, &fname);
        JValue fields[1];
        fields[0] = fname;
        JValue cls = j_class_new(s, cname, j_value_null(), fields, 1);
        j_root_push(s, &cls);
        JValue obj = j_object_new(s, cls);
        j_root_push(s, &obj);

        JValue fn_name = make_string(s, "cyclicFn");
        j_root_push(s, &fn_name);
        JValue fn = j_function_new(s, fn_name, 0, false, gc_dummy_fn);
        j_root_push(s, &fn);
        JValue unbound = j_callable_from_function(s, fn);
        j_root_push(s, &unbound);
        JValue bound = j_callable_bind(s, unbound, obj);
        j_root_push(s, &bound);

        j_object_set(s, obj, 0, bound);

        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    printf("rnc_cycles: OK\n");
}

/* RN-C-P-GC3: 5000 rounds of class/object/function/callable churn, each round
 * dropping its roots and collecting (including an object <-> callable cycle).
 * Any double free in the new destroy cases would crash here. */
static void test_rnc_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    for (int round = 0; round < 5000; ++round) {
        size_t mark = j_root_mark(s);

        JValue cname = make_string(s, "ChurnClass");
        j_root_push(s, &cname);
        JValue fname = make_string(s, "churnField");
        j_root_push(s, &fname);
        JValue fields[1];
        fields[0] = fname;
        JValue cls = j_class_new(s, cname, j_value_null(), fields, 1);
        j_root_push(s, &cls);

        JValue obj = j_object_new(s, cls);
        j_root_push(s, &obj);

        JValue fn_name = make_string(s, "churnFn");
        j_root_push(s, &fn_name);
        JValue fn = j_function_new(s, fn_name, 0, false, gc_dummy_fn);
        j_root_push(s, &fn);

        JValue unbound = j_callable_from_function(s, fn);
        j_root_push(s, &unbound);
        JValue bound = j_callable_bind(s, unbound, obj);
        j_root_push(s, &bound);

        j_object_set(s, obj, 0, bound); /* cycle: obj -> bound -> obj */

        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }

    j_rt_free(s);
    printf("rnc_churn: OK\n");
}

/* RN-C-P-GC3 (j_rt_free path): leave many fully-built objects live on the
 * list without collecting, then destroy the runtime: every OBJ_CLASS
 * own_field_names buffer and every OBJ_OBJECT fields buffer must be freed
 * exactly once by j_rt_free's sweep.
 * The test counts unrooted garbage, so the automatic policy is turned off
 * here (this exercises the pre-auto-GC behavior, JADEER_AUTO_GC_CONTRACT
 * GC-T-E1); everything else in this file roots what it holds. */
static void test_rnc_bulk_free_without_collect(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_auto(s, false);

    for (int round = 0; round < 300; ++round) {
        JValue cname = make_string(s, "BulkClass");
        JValue fname = make_string(s, "bulkField");
        JValue fields[1];
        fields[0] = fname;
        JValue cls = j_class_new(s, cname, j_value_null(), fields, 1);
        JValue obj = j_object_new(s, cls);
        JValue fn_name = make_string(s, "bulkFn");
        JValue fn = j_function_new(s, fn_name, 1, true, gc_alloc_fn);
        JValue cal = j_callable_bind(s, fn, obj);
        j_object_set(s, obj, 0, cal);
    }

    /* 3 strings + class + object + function + callable per round, all live. */
    CHECK(j_gc_object_count(s) == 300u * 7u);
    j_rt_free(s);
    printf("rnc_bulk_free_without_collect: OK\n");
}

/* RN-C-P-GC4: build class -> object -> set field -> function -> callable ->
 * bind with GC stress enabled for the whole chain. Every allocation performs
 * a collection; intermediate objects must never be lost. */
static void test_rnc_stress_chain(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    j_gc_set_stress(s, true);

    JValue bname = make_string(s, "StressBase");
    j_root_push(s, &bname);
    JValue f1 = make_string(s, "f1");
    j_root_push(s, &f1);
    JValue f2 = make_string(s, "f2");
    j_root_push(s, &f2);
    JValue bfields[2];
    bfields[0] = f1;
    bfields[1] = f2;
    JValue cls = j_class_new(s, bname, j_value_null(), bfields, 2);
    j_root_push(s, &cls);

    JValue cname = make_string(s, "StressChild");
    j_root_push(s, &cname);
    JValue f3 = make_string(s, "f3");
    j_root_push(s, &f3);
    JValue cfields[1];
    cfields[0] = f3;
    JValue child = j_class_new(s, cname, cls, cfields, 1);
    j_root_push(s, &child);

    CHECK(j_class_field_count(s, child) == 3);
    CHECK(j_class_is_kind(s, child, cls));
    CHECK(strcmp(j_string_data(s, j_class_name(s, child)), "StressChild") == 0);
    CHECK(strcmp(j_string_data(s, j_class_name(s, cls)), "StressBase") == 0);

    JValue obj = j_object_new(s, child);
    j_root_push(s, &obj);
    CHECK(j_object_field_count(s, obj) == 3);
    CHECK(j_object_get(s, obj, 0).tag == JV_NULL);
    CHECK(j_object_get(s, obj, 1).tag == JV_NULL);
    CHECK(j_object_get(s, obj, 2).tag == JV_NULL);

    JValue payload = make_string(s, "stress-payload");
    j_root_push(s, &payload);
    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, payload);
    j_object_set(s, obj, 0, payload);
    j_object_set(s, obj, 2, arr);

    JValue fname = make_string(s, "stressFn");
    j_root_push(s, &fname);
    JValue fn = j_function_new(s, fname, 0, false, gc_alloc_fn);
    j_root_push(s, &fn);
    JValue unbound = j_callable_from_function(s, fn);
    j_root_push(s, &unbound);
    JValue bound = j_callable_bind(s, unbound, obj);
    j_root_push(s, &bound);

    CHECK(j_callable_receiver(s, unbound).tag == JV_NULL);
    CHECK(j_callable_receiver(s, bound).as.ptr == obj.as.ptr);
    CHECK(j_callable_function(s, bound).as.ptr == fn.as.ptr);
    CHECK(j_function_name(s, fn).as.ptr == fname.as.ptr);
    CHECK(j_function_arity(s, fn) == 0);

    /* Everything must still be intact after the whole stress build. */
    CHECK(j_object_class(s, obj).as.ptr == child.as.ptr);
    CHECK(j_class_base(s, child).as.ptr == cls.as.ptr);
    CHECK(j_class_field_count(s, child) == 3);
    CHECK(j_object_get(s, obj, 0).as.ptr == payload.as.ptr);
    CHECK(j_object_get(s, obj, 2).as.ptr == arr.as.ptr);
    CHECK(j_array_get(s, arr, 0).as.ptr == payload.as.ptr);
    CHECK(strcmp(j_string_data(s, payload), "stress-payload") == 0);

    /* Mid-chain explicit collects while stress is enabled. */
    j_gc_collect(s);
    CHECK(j_object_class(s, obj).as.ptr == child.as.ptr);
    CHECK(j_object_get(s, obj, 0).as.ptr == payload.as.ptr);

    /* Call the bound callable under stress: the callback allocates. */
    JValue out = j_value_null();
    CHECK(j_callable_call(s, bound, NULL, 0, &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    CHECK(strcmp(j_string_data(s, out), "from-callback") == 0);
    CHECK(j_callable_receiver(s, bound).as.ptr == obj.as.ptr);

    /* The callback's string is only alive because the local out holds it;
       root it so it survives until the end of the test. */
    j_root_push(s, &out);
    j_gc_collect(s);
    CHECK(strcmp(j_string_data(s, out), "from-callback") == 0);

    /* Disable stress, release every root and reclaim the whole graph. */
    j_gc_set_stress(s, false);
    j_root_restore(s, mark);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));

    j_rt_free(s);
    printf("rnc_stress_chain: OK\n");
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI. */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_unrooted_collected();
    test_rooted_survives();
    test_child_marked();
    test_cycle_collected();
    test_repeated_collect();

    test_rnc_rooted_object_family();
    test_rnc_rooted_callable_family();
    test_rnc_rooted_class_chain();
    test_rnc_cycles();
    test_rnc_churn();
    test_rnc_bulk_free_without_collect();
    test_rnc_stress_chain();

    printf("all GC tests passed\n");
    return 0;
}
