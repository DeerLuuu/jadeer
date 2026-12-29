/* Independent verification: JClass metadata (RN-C contract section 8.2,
 * matrix RN-C-P-01..04). White-box assertions use the frozen JClass layout
 * (contract 1.1). RN-C-N-01 abort cases are documented programming errors
 * and are intentionally not triggered here. */
#include "rnc_check.h"
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* RN-C-P-01: class without base: name / base(JV_NULL) / field_count / own
 * field names resolve to global indices. */
static void test_plain_class(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = rnc_strz(s, "Point");
    JValue fields[2];
    fields[0] = rnc_strz(s, "x");
    fields[1] = rnc_strz(s, "y");
    j_root_push(s, &name);
    j_root_push(s, &fields[0]);
    j_root_push(s, &fields[1]);
    JValue cls = j_class_new(s, name, j_value_null(), fields, 2);
    j_root_push(s, &cls);

    CHECK_C(j_value_tag(cls) == JV_OBJECT);
    /* White-box: frozen layout kind == OBJ_CLASS, prefix counters. */
    const JClass* raw = (const JClass*)cls.as.ptr;
    CHECK_C(raw->header.kind == OBJ_CLASS);
    CHECK_C(raw->base == NULL);
    CHECK_C(raw->field_count == 2);
    CHECK_C(raw->own_field_base == 0);
    CHECK_C(raw->own_field_count == 2);

    JValue nm = j_class_name(s, cls);
    CHECK_C(j_value_tag(nm) == JV_STRING);
    CHECK_C(j_string_len(s, nm) == 5);
    CHECK_C(memcmp(j_string_data(s, nm), "Point", 5) == 0);
    CHECK_C(j_class_base(s, cls).tag == JV_NULL);
    CHECK_C(j_class_field_count(s, cls) == 2);

    /* field_index resolves each own field, by string identity and by equal
     * copies (byte-level comparison). */
    for (size_t i = 0; i < 2; i++) {
        size_t idx = 9999; bool found = true;
        CHECK_C(j_class_field_index(s, cls, fields[i], &idx, &found) == JR_OK);
        CHECK_C(found && idx == i);
        JValue copy = rnc_strz(s, i == 0 ? "x" : "y");
        idx = 9999; found = true;
        CHECK_C(j_class_field_index(s, cls, copy, &idx, &found) == JR_OK);
        CHECK_C(found && idx == i);
    }
    /* Unknown name: JR_OK + found=false, *out untouched. */
    JValue ghost = rnc_strz(s, "nope");
    size_t idx = 4242; bool found = true;
    CHECK_C(j_class_field_index(s, cls, ghost, &idx, &found) == JR_OK);
    CHECK_C(!found && idx == 4242);
    /* name not a string: JR_ERR_BAD_TAG, out/found untouched. */
    found = true; idx = 777;
    CHECK_C(j_class_field_index(s, cls, j_value_float(1.0), &idx, &found)
            == JR_ERR_BAD_TAG);
    CHECK_C(found && idx == 777);   /* both sentinels untouched */
    /* is_kind: itself true, unrelated class false. */
    JValue other = j_class_new(s, rnc_strz(s, "Other"), j_value_null(),
                               NULL, 0);
    j_root_push(s, &other);
    CHECK_C(j_class_is_kind(s, cls, cls));
    CHECK_C(!j_class_is_kind(s, cls, other));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-02: single inheritance: prefix layout, child field_count = base +
 * own, base field indices identical in parent and child. */
static void test_single_inheritance(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue base_name = rnc_strz(s, "Animal");
    JValue bf[1];
    bf[0] = rnc_strz(s, "legs");
    j_root_push(s, &base_name);
    j_root_push(s, &bf[0]);
    JValue base = j_class_new(s, base_name, j_value_null(), bf, 1);
    j_root_push(s, &base);

    JValue child_name = rnc_strz(s, "Dog");
    JValue cf[1];
    cf[0] = rnc_strz(s, "bark");
    j_root_push(s, &child_name);
    j_root_push(s, &cf[0]);
    JValue child = j_class_new(s, child_name, base, cf, 1);
    j_root_push(s, &child);

    /* White-box prefix layout. */
    const JClass* bc = (const JClass*)base.as.ptr;
    const JClass* cc = (const JClass*)child.as.ptr;
    CHECK_C(cc->header.kind == OBJ_CLASS);
    CHECK_C(cc->base == bc);
    CHECK_C(cc->own_field_base == 1 && cc->field_count == 2
            && cc->own_field_count == 1);
    CHECK_C(bc->field_count == 1 && bc->own_field_base == 0);

    CHECK_C(j_class_base(s, child).as.ptr == base.as.ptr);
    CHECK_C(j_class_field_count(s, child) == 2);
    CHECK_C(j_class_name(s, child).as.ptr == child_name.as.ptr);

    /* "legs" has the same global index in parent and child (prefix rule). */
    size_t ib = 0, ic = 0; bool fb = false, fc = false;
    CHECK_C(j_class_field_index(s, base, bf[0], &ib, &fb) == JR_OK && fb);
    CHECK_C(j_class_field_index(s, child, bf[0], &ic, &fc) == JR_OK && fc);
    CHECK_C(fb && fc && ib == 0 && ic == ib);
    /* Own child field starts after the inherited block. */
    size_t idx = 99; bool found = false;
    CHECK_C(j_class_field_index(s, child, cf[0], &idx, &found) == JR_OK);
    CHECK_C(found && idx == 1);
    CHECK_C(j_class_is_kind(s, child, base));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-03: three-level chain: field_index resolves near-to-far along the
 * base chain; is_kind is transitive (self/ancestor true, unrelated false). */
static void test_three_level_chain(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue n1 = rnc_strz(s, "A");
    JValue f1[1];
    f1[0] = rnc_strz(s, "a");
    j_root_push(s, &n1); j_root_push(s, &f1[0]);
    JValue a = j_class_new(s, n1, j_value_null(), f1, 1);
    j_root_push(s, &a);

    JValue n2 = rnc_strz(s, "B");
    JValue f2[1];
    f2[0] = rnc_strz(s, "b");
    j_root_push(s, &n2); j_root_push(s, &f2[0]);
    JValue b = j_class_new(s, n2, a, f2, 1);
    j_root_push(s, &b);

    JValue n3 = rnc_strz(s, "C");
    JValue f3[1];
    f3[0] = rnc_strz(s, "c");
    j_root_push(s, &n3); j_root_push(s, &f3[0]);
    JValue c = j_class_new(s, n3, b, f3, 1);
    j_root_push(s, &c);

    const JClass* cc = (const JClass*)c.as.ptr;
    CHECK_C(cc->field_count == 3 && cc->own_field_base == 2);
    CHECK_C(j_class_field_count(s, c) == 3);

    /* All three fields resolve on the leaf; every global index is unique. */
    size_t ia = 0, ib = 0, ic3 = 0;
    bool fa = false, fb2 = false, fc3 = false;
    CHECK_C(j_class_field_index(s, c, f1[0], &ia, &fa) == JR_OK && fa);
    CHECK_C(j_class_field_index(s, c, f2[0], &ib, &fb2) == JR_OK && fb2);
    CHECK_C(j_class_field_index(s, c, f3[0], &ic3, &fc3) == JR_OK && fc3);
    CHECK_C(ia == 0 && ib == 1 && ic3 == 2);

    /* is_kind transitivity. */
    CHECK_C(j_class_is_kind(s, c, c));
    CHECK_C(j_class_is_kind(s, c, b));
    CHECK_C(j_class_is_kind(s, c, a));
    CHECK_C(j_class_is_kind(s, b, a));
    CHECK_C(!j_class_is_kind(s, a, c));   /* not upward */
    JValue unrelated = j_class_new(s, rnc_strz(s, "Z"), j_value_null(),
                                   NULL, 0);
    j_root_push(s, &unrelated);
    CHECK_C(!j_class_is_kind(s, c, unrelated));
    CHECK_C(!j_class_is_kind(s, unrelated, c));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* RN-C-P-04: empty field class (n == 0, NULL allowed) and field_count == 0
 * field_index resolves to found == false. */
static void test_empty_class(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue name = rnc_strz(s, "Empty");
    j_root_push(s, &name);
    JValue cls = j_class_new(s, name, j_value_null(), NULL, 0);
    j_root_push(s, &cls);

    CHECK_C(j_class_field_count(s, cls) == 0);
    const JClass* raw = (const JClass*)cls.as.ptr;
    CHECK_C(raw->field_count == 0 && raw->own_field_count == 0);
    size_t idx = 5; bool found = true;
    CHECK_C(j_class_field_index(s, cls, name, &idx, &found) == JR_OK);
    CHECK_C(!found && idx == 5);

    /* Derived class of an empty base: own fields start at 0. */
    JValue cn = rnc_strz(s, "NotEmpty");
    JValue cf[1];
    cf[0] = rnc_strz(s, "v");
    j_root_push(s, &cn); j_root_push(s, &cf[0]);
    JValue child = j_class_new(s, cn, cls, cf, 1);
    j_root_push(s, &child);
    CHECK_C(j_class_field_count(s, child) == 1);
    idx = 5; found = false;
    CHECK_C(j_class_field_index(s, child, cf[0], &idx, &found) == JR_OK);
    CHECK_C(found && idx == 0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_plain_class();
    int sub = g_checks;
    test_single_inheritance();
    sub = g_checks;
    test_three_level_chain();
    test_empty_class();
    return rnc_report("test_rnc_class");
}
