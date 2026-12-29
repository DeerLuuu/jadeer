/* Self-tests for RN-C objects: JClass metadata and JObject instances, plus
 * identity equality / unhashability / container storage for the RN-C tags.
 * Contract: docs/RUNTIME_NATIVE_OBJECT_TYPES_CONTRACT.md sections 1, 2, 4.4, 7. */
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

_Static_assert(JR_ERR_ARITY == 6, "JR_ERR_ARITY value");
_Static_assert(JV_OBJECT == 9 && JV_FUNCTION == 10 && JV_CALLABLE == 11 &&
                   JV_TASK == 12 && JV_BIGINT == 13,
               "RN-C reuses reserved JTag values without renumbering");
_Static_assert(OBJ_BIGINT == 1 && OBJ_STRING == 2 && OBJ_ARRAY == 3 &&
                   OBJ_TUPLE == 4 && OBJ_DICT == 5 && OBJ_SET == 6 &&
                   OBJ_OBJECT == 7 && OBJ_FUNCTION == 8 &&
                   OBJ_CALLABLE == 9 && OBJ_TASK == 10 && OBJ_CLASS == 11,
               "existing JObjKind values unchanged; OBJ_CLASS appended as 11");
_Static_assert(offsetof(JClass, name) == sizeof(JGcObject), "JClass.name offset");
_Static_assert(offsetof(JClass, base) == sizeof(JGcObject) + sizeof(JString*),
               "JClass.base offset");
_Static_assert(offsetof(JObject, class) == sizeof(JGcObject),
               "JObject.class offset");
_Static_assert(offsetof(JObject, fields) == sizeof(JGcObject) + sizeof(void*),
               "JObject.fields offset");
/* signal batch v1: append-only internal field after the frozen fields; the
 * existing JObject offsets above stay unchanged (the runtime-internal layout
 * is not part of the public header). */
_Static_assert(offsetof(JObject, signals) == sizeof(JGcObject) + 2 * sizeof(void*),
               "JObject.signals offset (append-only signal batch v1)");
_Static_assert(offsetof(JFunction, name) == sizeof(JGcObject),
               "JFunction.name offset");
_Static_assert(offsetof(JCallable, fn) == sizeof(JGcObject),
               "JCallable.fn offset");
#if defined(_WIN64)
_Static_assert(sizeof(JClass) == 176, "JClass size on x64 (VM v3 appended)");
_Static_assert(sizeof(JObject) == 48,
               "JObject size on x64 (RN-I-A 40 + appended signals pointer)");
_Static_assert(sizeof(JFunction) == 56, "JFunction size on x64");
_Static_assert(sizeof(JCallable) == 48, "JCallable size on x64");
_Static_assert(offsetof(JClass, field_count) == 40, "JClass.field_count offset");
_Static_assert(offsetof(JClass, own_field_base) == 48, "JClass.own_field_base offset");
_Static_assert(offsetof(JClass, own_field_count) == 56, "JClass.own_field_count offset");
_Static_assert(offsetof(JClass, own_field_names) == 64, "JClass.own_field_names offset");
_Static_assert(offsetof(JClass, method_names) == 72, "JClass.method_names offset (RN-I-A)");
_Static_assert(offsetof(JClass, method_fns) == 80, "JClass.method_fns offset (RN-I-A)");
_Static_assert(offsetof(JClass, method_count) == 88, "JClass.method_count offset (RN-I-A)");
_Static_assert(offsetof(JClass, static_names) == 96, "JClass.static_names offset (RN-I-A)");
_Static_assert(offsetof(JClass, static_values) == 104, "JClass.static_values offset (RN-I-A)");
_Static_assert(offsetof(JClass, static_count) == 112, "JClass.static_count offset (RN-I-A)");
_Static_assert(offsetof(JClass, trait_names) == 120, "JClass.trait_names offset (RN-I-A)");
_Static_assert(offsetof(JClass, trait_count) == 128, "JClass.trait_count offset (RN-I-A)");
_Static_assert(offsetof(JClass, interfaces) == 136, "JClass.interfaces offset (RN-I-A)");
_Static_assert(offsetof(JClass, interface_count) == 144, "JClass.interface_count offset (RN-I-A)");
_Static_assert(offsetof(JClass, is_abstract) == 152, "JClass.is_abstract offset (RN-I-A)");
_Static_assert(offsetof(JClass, is_interface) == 153, "JClass.is_interface offset (RN-I-A)");
_Static_assert(sizeof(JBoundMethod) == 56, "JBoundMethod size on x64 (RN-I-A)");
_Static_assert(offsetof(JBoundMethod, fn) == 24 && offsetof(JBoundMethod, receiver) == 40,
               "JBoundMethod layout (RN-I-A)");
_Static_assert(offsetof(JFunction, arity) == 32, "JFunction.arity offset");
_Static_assert(offsetof(JFunction, variadic) == 40, "JFunction.variadic offset");
_Static_assert(offsetof(JFunction, fn) == 48, "JFunction.fn offset");
_Static_assert(offsetof(JCallable, receiver) == 32, "JCallable.receiver offset");
#endif

/* ---- Helpers ---- */

static JValue make_string(JState* s, const char* text) {
    JValue out;
    out.tag = JV_NULL;
    out.as.ptr = NULL;
    CHECK(j_string_new(s, text, strlen(text), &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    return out;
}

static JResult dummy_fn(JState* s, const JValue* args, size_t argc, JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_bool(true);
    return JR_OK;
}

static void expect_index(JState* s, JValue cls, JValue name, size_t want) {
    size_t idx = SIZE_MAX;
    bool found = false;
    CHECK(j_class_field_index(s, cls, name, &idx, &found) == JR_OK);
    CHECK(found);
    CHECK(idx == want);
}

static void expect_missing(JState* s, JValue cls, JValue name) {
    size_t idx = SIZE_MAX;
    bool found = true;
    CHECK(j_class_field_index(s, cls, name, &idx, &found) == JR_OK);
    CHECK(!found);
    CHECK(idx == SIZE_MAX);
}

/* ---- JClass basics (RN-C-P-01, RN-C-P-04 / RN-C-N recoverable paths) ---- */

static void test_class_basics(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = make_string(s, "Point");
    j_root_push(s, &name);
    JValue x = make_string(s, "x");
    j_root_push(s, &x);
    JValue y = make_string(s, "y");
    j_root_push(s, &y);
    JValue fields[2];
    fields[0] = x;
    fields[1] = y;

    size_t before = j_gc_object_count(s);
    JValue cls = j_class_new(s, name, j_value_null(), fields, 2);
    CHECK(cls.tag == JV_OBJECT);
    CHECK(cls.as.ptr != NULL);
    CHECK(j_gc_object_count(s) == before + 1);
    j_root_push(s, &cls);

    JClass* c = (JClass*)cls.as.ptr;
    CHECK(c->header.kind == OBJ_CLASS);
    CHECK(c->base == NULL);
    CHECK(c->field_count == 2);
    CHECK(c->own_field_base == 0);
    CHECK(c->own_field_count == 2);
    CHECK(c->own_field_names != NULL);
    CHECK(c->name == (JString*)name.as.ptr);
    CHECK(c->own_field_names[0] == (JString*)x.as.ptr);
    CHECK(c->own_field_names[1] == (JString*)y.as.ptr);
    CHECK(c->own_field_names[0] != c->own_field_names[1]);

    CHECK(j_class_field_count(s, cls) == 2);
    JValue got = j_class_name(s, cls);
    CHECK(got.tag == JV_STRING);
    CHECK(got.as.ptr == name.as.ptr);
    CHECK(j_string_equal(s, got, name));
    CHECK(strcmp(j_string_data(s, got), "Point") == 0);
    CHECK(j_class_base(s, cls).tag == JV_NULL);

    expect_index(s, cls, x, 0);
    expect_index(s, cls, y, 1);

    JValue missing = make_string(s, "z");
    j_root_push(s, &missing);
    expect_missing(s, cls, missing);

    /* Non-string name: JR_ERR_BAD_TAG, out/found untouched, no allocation. */
    size_t count_before = j_gc_object_count(s);
    size_t sentinel_idx = 555;
    bool sentinel_found = true;
    CHECK(j_class_field_index(s, cls, j_value_null(), &sentinel_idx,
                              &sentinel_found) == JR_ERR_BAD_TAG);
    CHECK(sentinel_idx == 555);
    CHECK(sentinel_found == true);
    CHECK(j_class_field_index(s, cls, j_value_bool(true), &sentinel_idx,
                              &sentinel_found) == JR_ERR_BAD_TAG);
    CHECK(sentinel_idx == 555);
    CHECK(sentinel_found == true);
    CHECK(j_class_field_index(s, cls, cls, &sentinel_idx,
                              &sentinel_found) == JR_ERR_BAD_TAG);
    CHECK(sentinel_idx == 555);
    CHECK(sentinel_found == true);
    CHECK(j_gc_object_count(s) == count_before);

    CHECK(j_class_is_kind(s, cls, cls));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("class_basics: OK\n");
}

/* ---- RN-C-P-02, RN-C-P-03: prefix inheritance, multi-level resolution ---- */

static void test_class_inheritance(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue an = make_string(s, "A");
    j_root_push(s, &an);
    JValue a1 = make_string(s, "a1");
    j_root_push(s, &a1);
    JValue a2 = make_string(s, "a2");
    j_root_push(s, &a2);
    JValue af[2];
    af[0] = a1;
    af[1] = a2;
    JValue A = j_class_new(s, an, j_value_null(), af, 2);
    j_root_push(s, &A);

    JValue bn = make_string(s, "B");
    j_root_push(s, &bn);
    JValue b1 = make_string(s, "b1");
    j_root_push(s, &b1);
    JValue bf[1];
    bf[0] = b1;
    JValue B = j_class_new(s, bn, A, bf, 1);
    j_root_push(s, &B);

    JValue cn = make_string(s, "C");
    j_root_push(s, &cn);
    JValue c1 = make_string(s, "c1");
    j_root_push(s, &c1);
    JValue c2 = make_string(s, "c2");
    j_root_push(s, &c2);
    JValue cf[2];
    cf[0] = c1;
    cf[1] = c2;
    JValue C = j_class_new(s, cn, B, cf, 2);
    j_root_push(s, &C);

    JValue dn = make_string(s, "D");
    j_root_push(s, &dn);
    JValue D = j_class_new(s, dn, j_value_null(), NULL, 0);
    j_root_push(s, &D);

    /* field_count = inherited + own; own fields start right after the base. */
    CHECK(j_class_field_count(s, A) == 2);
    CHECK(j_class_field_count(s, B) == 3);
    CHECK(j_class_field_count(s, C) == 5);
    CHECK(j_class_field_count(s, D) == 0);

    JClass* ca = (JClass*)A.as.ptr;
    JClass* cb = (JClass*)B.as.ptr;
    JClass* cc = (JClass*)C.as.ptr;
    CHECK(cb->own_field_base == 2);
    CHECK(cb->own_field_count == 1);
    CHECK(cb->field_count == 3);
    CHECK(cc->own_field_base == 3);
    CHECK(cc->own_field_count == 2);
    CHECK(cc->field_count == 5);
    CHECK(cb->base == ca);
    CHECK(cc->base == cb);
    CHECK(cb->own_field_names[0] == (JString*)b1.as.ptr);
    CHECK(cc->own_field_names[0] == (JString*)c1.as.ptr);
    CHECK(cc->own_field_names[1] == (JString*)c2.as.ptr);

    CHECK(j_class_base(s, B).tag == JV_OBJECT);
    CHECK(j_class_base(s, B).as.ptr == A.as.ptr);
    CHECK(j_class_base(s, C).tag == JV_OBJECT);
    CHECK(j_class_base(s, C).as.ptr == B.as.ptr);
    CHECK(j_class_base(s, A).tag == JV_NULL);

    /* Prefix layout: a base field keeps the same global index in every
     * derived class. */
    expect_index(s, A, a1, 0);
    expect_index(s, A, a2, 1);
    expect_index(s, B, a1, 0);
    expect_index(s, B, a2, 1);
    expect_index(s, C, a1, 0);
    expect_index(s, C, a2, 1);
    /* Own fields follow the inherited block. */
    expect_index(s, B, b1, 2);
    expect_index(s, C, b1, 2);
    expect_index(s, C, c1, 3);
    expect_index(s, C, c2, 4);

    /* Names are resolved through the whole base chain... */
    expect_missing(s, A, b1);
    expect_missing(s, A, c1);
    expect_missing(s, B, c1);
    expect_missing(s, B, c2);
    /* ...and unrelated classes do not see each other's fields. */
    expect_missing(s, D, a1);

    /* is_kind is reflexive and transitive. */
    CHECK(j_class_is_kind(s, A, A));
    CHECK(j_class_is_kind(s, B, B));
    CHECK(j_class_is_kind(s, C, C));
    CHECK(j_class_is_kind(s, D, D));
    CHECK(j_class_is_kind(s, B, A));
    CHECK(j_class_is_kind(s, C, A));
    CHECK(j_class_is_kind(s, C, B));
    CHECK(!j_class_is_kind(s, A, B));
    CHECK(!j_class_is_kind(s, A, C));
    CHECK(!j_class_is_kind(s, B, C));
    CHECK(!j_class_is_kind(s, C, D));
    CHECK(!j_class_is_kind(s, D, C));
    CHECK(!j_class_is_kind(s, D, A));

    /* Base/name accessors return live references, not copies. */
    CHECK(j_class_name(s, C).as.ptr == cn.as.ptr);
    CHECK(j_class_name(s, A).as.ptr == an.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("class_inheritance: OK\n");
}

/* ---- RN-C-P-04: zero-field classes ---- */

static void test_empty_class(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue en = make_string(s, "Empty");
    j_root_push(s, &en);
    JValue E = j_class_new(s, en, j_value_null(), NULL, 0);
    j_root_push(s, &E);
    CHECK(E.tag == JV_OBJECT);
    CHECK(j_class_field_count(s, E) == 0);
    JClass* ce = (JClass*)E.as.ptr;
    CHECK(ce->own_field_names == NULL);
    CHECK(ce->own_field_count == 0);
    CHECK(ce->own_field_base == 0);
    CHECK(ce->field_count == 0);
    CHECK(ce->base == NULL);

    JValue probe = make_string(s, "anything");
    j_root_push(s, &probe);
    size_t idx = 1234;
    bool found = true;
    CHECK(j_class_field_index(s, E, probe, &idx, &found) == JR_OK);
    CHECK(!found);
    CHECK(idx == 1234); /* *out is not written when the name is absent */

    /* n == 0 with a non-NULL (ignored) field_names pointer is legal. */
    JValue ignored_slot[1];
    ignored_slot[0] = j_value_null();
    JValue en2 = make_string(s, "EmptyDerived");
    j_root_push(s, &en2);
    JValue E2 = j_class_new(s, en2, E, ignored_slot, 0);
    j_root_push(s, &E2);
    CHECK(j_class_field_count(s, E2) == 0);
    JClass* ce2 = (JClass*)E2.as.ptr;
    CHECK(ce2->own_field_base == 0);
    CHECK(ce2->own_field_count == 0);
    CHECK(ce2->own_field_names == NULL);
    CHECK(ce2->base == ce);
    CHECK(j_class_is_kind(s, E2, E));
    CHECK(j_class_is_kind(s, E, E2) == false);

    /* A zero-field class yields a zero-field object with no field buffer. */
    JValue obj = j_object_new(s, E);
    j_root_push(s, &obj);
    CHECK(j_object_field_count(s, obj) == 0);
    JObject* o = (JObject*)obj.as.ptr;
    CHECK(o->fields == NULL);
    CHECK(j_object_class(s, obj).as.ptr == E.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("empty_class: OK\n");
}

/* ---- RN-C-P-05..07: JObject default fields, get/set, reference semantics ---- */

static void test_object_fields(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue bn = make_string(s, "Shape");
    j_root_push(s, &bn);
    JValue fx = make_string(s, "x");
    j_root_push(s, &fx);
    JValue fy = make_string(s, "y");
    j_root_push(s, &fy);
    JValue bf[2];
    bf[0] = fx;
    bf[1] = fy;
    JValue Base = j_class_new(s, bn, j_value_null(), bf, 2);
    j_root_push(s, &Base);

    JValue cn = make_string(s, "Point3");
    j_root_push(s, &cn);
    JValue fz = make_string(s, "z");
    j_root_push(s, &fz);
    JValue cf[1];
    cf[0] = fz;
    JValue Cls = j_class_new(s, cn, Base, cf, 1);
    j_root_push(s, &Cls);

    JValue obj = j_object_new(s, Cls);
    j_root_push(s, &obj);
    CHECK(obj.tag == JV_OBJECT);
    CHECK(obj.as.ptr != NULL);
    CHECK(((JGcObject*)obj.as.ptr)->kind == OBJ_OBJECT);

    JObject* o = (JObject*)obj.as.ptr;
    CHECK(o->class == (JClass*)Cls.as.ptr);
    CHECK(o->fields != NULL);
    CHECK(j_object_class(s, obj).tag == JV_OBJECT);
    CHECK(j_object_class(s, obj).as.ptr == Cls.as.ptr);
    CHECK(j_value_equal(s, j_object_class(s, obj), Cls));
    CHECK(j_object_field_count(s, obj) == 3);
    CHECK(j_class_field_count(s, Cls) == 3);

    /* Every slot defaults to JV_NULL. */
    for (size_t i = 0; i < 3; ++i) {
        JValue got = j_object_get(s, obj, i);
        CHECK(got.tag == JV_NULL);
        CHECK(got.as.ptr == NULL);
    }

    /* Inherited slots use the same global indices as in the base class. */
    expect_index(s, Cls, fx, 0);
    expect_index(s, Cls, fy, 1);
    expect_index(s, Cls, fz, 2);
    expect_index(s, Base, fx, 0);
    expect_index(s, Base, fy, 1);
    expect_missing(s, Base, fz);

    JValue str = make_string(s, "hello");
    j_root_push(s, &str);
    j_object_set(s, obj, 0, str);
    JValue got = j_object_get(s, obj, 0);
    CHECK(got.tag == JV_STRING);
    CHECK(got.as.ptr == str.as.ptr);

    j_object_set(s, obj, 1, j_value_float(2.5));
    got = j_object_get(s, obj, 1);
    CHECK(got.tag == JV_FLOAT);
    CHECK(got.as.f == 2.5);

    /* Fields may store any JValue: array, object, function, callable. */
    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, str);
    j_object_set(s, obj, 1, arr);
    CHECK(j_object_get(s, obj, 1).tag == JV_ARRAY);
    CHECK(j_object_get(s, obj, 1).as.ptr == arr.as.ptr);

    JValue child = j_object_new(s, Base);
    j_root_push(s, &child);
    j_object_set(s, obj, 1, child);
    got = j_object_get(s, obj, 1);
    CHECK(got.tag == JV_OBJECT);
    CHECK(got.as.ptr == child.as.ptr);
    CHECK(j_object_field_count(s, child) == 2);
    CHECK(j_object_get(s, child, 0).tag == JV_NULL);

    JValue fnv = j_function_new(s, bn, 0, false, dummy_fn);
    j_root_push(s, &fnv);
    j_object_set(s, obj, 1, fnv);
    got = j_object_get(s, obj, 1);
    CHECK(got.tag == JV_FUNCTION);
    CHECK(got.as.ptr == fnv.as.ptr);

    JValue cal = j_callable_from_function(s, fnv);
    j_root_push(s, &cal);
    j_object_set(s, obj, 1, cal);
    got = j_object_get(s, obj, 1);
    CHECK(got.tag == JV_CALLABLE);
    CHECK(got.as.ptr == cal.as.ptr);

    /* Reference semantics: aliases observe each other's writes. */
    JValue alias = obj;
    JValue child_alias = child;
    j_object_set(s, alias, 2, str);
    CHECK(j_object_get(s, obj, 2).as.ptr == str.as.ptr);
    CHECK(j_object_get(s, child_alias, 0).tag == JV_NULL);
    j_object_set(s, obj, 2, j_value_bool(true));
    got = j_object_get(s, alias, 2);
    CHECK(got.tag == JV_BOOL);
    CHECK(got.as.b == true);
    j_object_set(s, alias, 2, j_value_null());
    CHECK(j_object_get(s, obj, 2).tag == JV_NULL);
    CHECK(j_value_equal(s, alias, obj));
    CHECK(!j_value_equal(s, obj, child));
    CHECK(!j_value_equal(s, obj, Cls)); /* same JV_OBJECT tag, different identity */

    /* Writes through a by-name resolved index are visible to plain get. */
    size_t idx = SIZE_MAX;
    bool found = false;
    CHECK(j_class_field_index(s, Cls, fz, &idx, &found) == JR_OK);
    CHECK(found);
    CHECK(idx == 2);
    j_object_set(s, obj, idx, str);
    CHECK(j_object_get(s, obj, 2).as.ptr == str.as.ptr);

    /* Everything reachable through `obj` survives a collection; after the
     * root is released the whole family is reclaimed. */
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_object_get(s, obj, 0).as.ptr == str.as.ptr);
    CHECK(j_object_class(s, obj).as.ptr == Cls.as.ptr);
    CHECK(j_class_name(s, Cls).as.ptr == cn.as.ptr);

    j_root_restore(s, mark);
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("object_fields: OK\n");
}

/* ---- RN-C-P-13 / RN-C-P-15: identity equality, unhashable, containers ---- */

static void test_identity_hash_and_containers(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue fn_name = make_string(s, "idfn");
    j_root_push(s, &fn_name);
    JValue cls_name = make_string(s, "K");
    j_root_push(s, &cls_name);
    JValue cls = j_class_new(s, cls_name, j_value_null(), NULL, 0);
    j_root_push(s, &cls);
    JValue obj = j_object_new(s, cls);
    j_root_push(s, &obj);
    JValue f1 = j_function_new(s, fn_name, 1, false, dummy_fn);
    j_root_push(s, &f1);
    JValue f2 = j_function_new(s, fn_name, 1, false, dummy_fn);
    j_root_push(s, &f2);
    JValue c1 = j_callable_from_function(s, f1);
    j_root_push(s, &c1);
    JValue c1b = j_callable_from_function(s, f1);
    j_root_push(s, &c1b);
    JValue c2 = j_callable_bind(s, f1, obj);
    j_root_push(s, &c2);

    /* Functions and callables compare by pointer identity only. */
    CHECK(j_value_equal(s, f1, f1));
    CHECK(!j_value_equal(s, f1, f2));
    CHECK(j_value_equal(s, c1, c1));
    CHECK(!j_value_equal(s, c1, c1b));
    CHECK(!j_value_equal(s, c1, c2));
    CHECK(!j_value_equal(s, c1, f1));

    /* Objects (including class handles, which share JV_OBJECT) compare by
     * pointer identity; a class handle is not equal to an instance. */
    CHECK(j_value_equal(s, obj, obj));
    CHECK(j_value_equal(s, cls, cls));
    CHECK(!j_value_equal(s, obj, cls));
    CHECK(!j_value_equal(s, c2, c1b));
    CHECK(!j_value_equal(s, c2, f1));

    /* None of the RN-C tags is hashable; *out is left untouched. */
    uint64_t sentinel = UINT64_C(0x5A5A5A5A5A5A5A5A);
    uint64_t h = sentinel;
    CHECK(!j_value_hash(s, obj, &h));
    CHECK(h == sentinel);
    CHECK(!j_value_hash(s, cls, &h));
    CHECK(h == sentinel);
    CHECK(!j_value_hash(s, f1, &h));
    CHECK(h == sentinel);
    CHECK(!j_value_hash(s, c1, &h));
    CHECK(h == sentinel);
    CHECK(!j_value_hash(s, c2, &h));
    CHECK(h == sentinel);
    h = sentinel;
    CHECK(j_value_hash(s, j_value_null(), &h));
    CHECK(h != sentinel); /* null remains hashable (RN-A/RN-B regression) */

    /* Arrays and tuples hold the values and contains() uses identity. */
    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, obj);
    j_array_push(s, arr, f1);
    j_array_push(s, arr, c1);
    j_array_push(s, arr, cls);
    CHECK(j_array_len(s, arr) == 4);
    CHECK(j_array_contains(s, arr, obj));
    CHECK(j_array_contains(s, arr, cls));
    CHECK(j_array_contains(s, arr, f1));
    CHECK(!j_array_contains(s, arr, f2));
    CHECK(j_array_contains(s, arr, c1));
    CHECK(!j_array_contains(s, arr, c1b));
    CHECK(!j_array_contains(s, arr, c2));
    CHECK(!j_array_contains(s, arr, j_value_null()));
    CHECK(j_value_equal(s, j_array_get(s, arr, 0), obj));
    CHECK(j_array_get(s, arr, 1).as.ptr == f1.as.ptr);
    CHECK(j_array_get(s, arr, 2).as.ptr == c1.as.ptr);
    CHECK(j_array_get(s, arr, 3).as.ptr == cls.as.ptr);

    JValue items[3];
    items[0] = obj;
    items[1] = f1;
    items[2] = c1;
    JValue tup = j_tuple_new(s, items, 3);
    j_root_push(s, &tup);
    CHECK(j_tuple_len(s, tup) == 3);
    CHECK(j_value_equal(s, j_tuple_get(s, tup, 0), obj));
    CHECK(j_tuple_get(s, tup, 1).as.ptr == f1.as.ptr);
    CHECK(j_tuple_get(s, tup, 2).as.ptr == c1.as.ptr);

    /* Unhashable keys are still rejected by dict/set exactly as in RN-B. */
    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    JValue set = j_set_new(s);
    j_root_push(s, &set);
    JValue keys[4];
    keys[0] = obj;
    keys[1] = cls;
    keys[2] = f1;
    keys[3] = c1;
    for (size_t i = 0; i < 4; ++i) {
        bool inserted = true;
        CHECK(j_dict_put(s, dict, keys[i], j_value_bool(true), &inserted) ==
              JR_ERR_UNHASHABLE);
        CHECK(inserted == true); /* error path leaves `inserted` untouched */
        CHECK(j_set_add(s, set, keys[i], &inserted) == JR_ERR_UNHASHABLE);
        CHECK(inserted == true);
    }
    CHECK(j_dict_len(s, dict) == 0);
    CHECK(j_set_len(s, set) == 0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
    printf("identity_hash_and_containers: OK\n");
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI;
       make an unexpected programming-error abort fail with exit code 3. */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_class_basics();
    test_class_inheritance();
    test_empty_class();
    test_object_fields();
    test_identity_hash_and_containers();

    printf("all RN-C object tests passed\n");
    return 0;
}
