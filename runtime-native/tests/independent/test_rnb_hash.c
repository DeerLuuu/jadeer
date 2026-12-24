/* Independent verification: j_value_equal / j_value_hash (RN-B contract
 * sections 1 and 8, matrix RN-B-P-01/02/03). */
#include <math.h>
#include "rnb_check.h"
#include "runtime_internal.h"

/* RN-B-P-01: equality semantics across all tags. */
static void test_equal_matrix(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue n = j_value_null();
    JValue bt = j_value_bool(true);
    JValue bf = j_value_bool(false);
    JValue f1 = j_value_float(1.5);
    JValue f2 = j_value_float(1.5);
    JValue bi1 = rnb_bigint(s, "123456789012345678901234567890");
    j_root_push(s, &bi1);
    JValue bi2 = rnb_bigint(s, "123456789012345678901234567890"); /* different object */
    j_root_push(s, &bi2);
    JValue bi3 = rnb_bigint(s, "-123456789012345678901234567890");
    j_root_push(s, &bi3);
    JValue bi_small1 = rnb_bigint(s, "42");
    JValue bi_small2 = rnb_bigint(s, "42");
    j_root_push(s, &bi_small1);
    j_root_push(s, &bi_small2);
    static const char t1[] = "a\xC3\xA9";
    static const char t2[] = "\x61\xC3\xA9";                 /* same bytes */
    JValue s1 = rnb_str(s, t1, sizeof t1 - 1);
    JValue s2 = rnb_str(s, t2, sizeof t2 - 1);
    JValue s3 = rnb_str(s, "other", 5);
    j_root_push(s, &s1);
    j_root_push(s, &s2);
    j_root_push(s, &s3);

    /* Same-tag value paths. */
    CHECK_C(j_value_equal(s, n, j_value_null()));
    CHECK_C(j_value_equal(s, bt, bt));
    CHECK_C(j_value_equal(s, bt, bf) == false);
    CHECK_C(j_value_equal(s, f1, f2));
    CHECK_C(j_value_equal(s, bi1, bi2));                 /* numeric, not identity */
    CHECK_C(j_value_equal(s, bi_small1, bi_small2));
    CHECK_C(j_value_equal(s, bi1, bi3) == false);
    CHECK_C(j_value_equal(s, s1, s2));                   /* same bytes, different objects */
    CHECK_C(j_value_equal(s, s1, s3) == false);

    /* NULL vs everything else, cross-tag. */
    JValue all[] = {bt, f1, bi1, s1};
    for (size_t i = 0; i < 4; i++) {
        CHECK_C(j_value_equal(s, n, all[i]) == false);
        CHECK_C(j_value_equal(s, all[i], n) == false);
    }
    CHECK_C(j_value_equal(s, bt, f1) == false);
    CHECK_C(j_value_equal(s, f1, bi1) == false);         /* no implicit conversion */
    CHECK_C(j_value_equal(s, s1, bi1) == false);

    /* NaN: unequal to itself. */
    JValue nan1 = j_value_float(NAN);
    JValue nan2 = j_value_float(NAN);
    CHECK_C(j_value_equal(s, nan1, nan2) == false);
    CHECK_C(j_value_equal(s, nan1, nan1) == false);

    /* +0.0 == -0.0. */
    double negz = -0.0;
    JValue pz = j_value_float(0.0);
    JValue nz = j_value_float(negz);
    CHECK_C(j_value_equal(s, pz, nz));

    /* Containers: identity equality. */
    JValue a1 = j_array_new(s);
    j_root_push(s, &a1);
    j_array_push(s, a1, bt);
    JValue a2 = j_array_new(s);
    j_root_push(s, &a2);
    j_array_push(s, a2, bt);                             /* same content */
    JValue t = j_array_clone(s, a1);
    j_root_push(s, &t);
    JValue d = j_dict_new(s);
    j_root_push(s, &d);
    JValue st = j_set_new(s);
    j_root_push(s, &st);
    JValue items[1] = {bt};
    JValue tp = j_tuple_new(s, items, 1);
    j_root_push(s, &tp);

    CHECK_C(j_value_equal(s, a1, a1));                   /* same object */
    CHECK_C(j_value_equal(s, a1, a2) == false);          /* same content, different object */
    CHECK_C(j_value_equal(s, a1, t) == false);           /* clone is a new object */
    CHECK_C(j_value_equal(s, a1, d) == false);
    CHECK_C(j_value_equal(s, d, d));
    CHECK_C(j_value_equal(s, tp, tp));
    CHECK_C(j_value_equal(s, tp, a1) == false);
    CHECK_C(j_value_equal(s, st, st));
    CHECK_C(j_value_equal(s, st, d) == false);

    /* Container vs scalar never equal. */
    CHECK_C(j_value_equal(s, a1, bt) == false);
    CHECK_C(j_value_equal(s, d, n) == false);

    /* JV_INT is a language int: equality is by VALUE, across both
     * representations (the old pointer-identity path is gone). */
    JValue iv1 = j_value_int(7);
    JValue iv2 = j_value_int(7);
    JValue iv3 = j_value_int(8);
    CHECK_C(j_value_equal(s, iv1, iv2));             /* equal values */
    CHECK_C(j_value_equal(s, iv1, iv3) == false);
    {
        JValue b7 = rnb_bigint(s, "7");              /* same value, BigInt */
        CHECK_C(j_value_equal(s, iv1, b7));          /* cross representation */
    }
    CHECK_C(j_value_equal(s, iv1, n) == false);

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-P-02: hash coverage, equal=>equal-hash invariant, unhashable. */
static void test_hash_invariants(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    uint64_t h1, h2;

    /* Hashable tags accept; unhashable reject. */
    CHECK_C(j_value_hash(s, j_value_null(), &h1));
    CHECK_C(j_value_hash(s, j_value_bool(true), &h1));
    CHECK_C(j_value_hash(s, j_value_bool(false), &h1));
    CHECK_C(j_value_hash(s, j_value_float(2.5), &h1));
    CHECK_C(j_value_hash(s, j_value_float(0.0), &h1));

    JValue bi = rnb_bigint(s, "-999999999999999999999999999999");
    j_root_push(s, &bi);
    CHECK_C(j_value_hash(s, bi, &h1));
    JValue st = rnb_str(s, "\xE4\xB8\xAD\xE6\x96\x87", 6);
    j_root_push(s, &st);
    CHECK_C(j_value_hash(s, st, &h1));

    JValue unhash[] = {
        j_value_float(NAN),                       /* NaN unhashable */
    };
    for (size_t i = 0; i < 1; i++) {
        bool ok = true;
        CHECK_C(j_value_hash(s, unhash[i], &h1) == false);
        (void)ok;
    }
    JValue a = j_array_new(s);
    JValue tp;
    JValue one[1] = {j_value_null()};
    tp = j_tuple_new(s, one, 1);
    JValue d = j_dict_new(s);
    JValue set = j_set_new(s);
    /* JV_INT is hashable since the SI contract; the unhashable tag family
     * is the containers (+ the NaN above). */
    JValue unhash_tags[] = {a, tp, d, set};
    for (size_t i = 0; i < 4; i++) {
        CHECK_C(j_value_hash(s, unhash_tags[i], &h1) == false);
    }
    /* JV_INT hashes with the frozen BigInt formula: identical to the equal
     * BigInt value's hash. */
    {
        JValue im = j_value_int(-3);
        uint64_t hi = 0;
        JValue b3 = rnb_bigint(s, "-3");
        CHECK_C(j_value_hash(s, im, &hi));
        CHECK_C(j_value_hash(s, b3, &h1));
        CHECK_C(hi == h1);
    }

    /* equal => equal hash, sampled pairs. */
    JValue pz = j_value_float(0.0);
    double negzd = -0.0;
    JValue nz = j_value_float(negzd);
    CHECK_C(j_value_equal(s, pz, nz));
    CHECK_C(j_value_hash(s, pz, &h1));
    CHECK_C(j_value_hash(s, nz, &h2));
    CHECK_C(h1 == h2);

    JValue biA = rnb_bigint(s, "170141183460469231731687303715884105728");
    JValue biB = rnb_bigint(s, "170141183460469231731687303715884105728");
    j_root_push(s, &biA);
    j_root_push(s, &biB);
    CHECK_C(j_value_equal(s, biA, biB));
    CHECK_C(j_value_hash(s, biA, &h1));
    CHECK_C(j_value_hash(s, biB, &h2));
    CHECK_C(h1 == h2);

    static const char b1[] = "k\x00m";
    static const char b2[] = "\x6B\x00\x6D";
    JValue sA = rnb_str(s, b1, 3);
    JValue sB = rnb_str(s, b2, 3);
    j_root_push(s, &sA);
    j_root_push(s, &sB);
    CHECK_C(j_value_equal(s, sA, sB));
    CHECK_C(j_value_hash(s, sA, &h1));
    CHECK_C(j_value_hash(s, sB, &h2));
    CHECK_C(h1 == h2);

    /* Differing values should (with overwhelming probability) differ; use
     * fixed simple cases where a difference is forced by the encoding. */
    CHECK_C(j_value_hash(s, j_value_bool(true), &h1));
    CHECK_C(j_value_hash(s, j_value_bool(false), &h2));
    CHECK_C(h1 != h2);
    /* NULL and BOOL(false) both encode as the single byte 0x00, so their
     * hashes are intentionally identical per contract 1.2; not asserted. */

    j_root_restore(s, mark);
    j_rt_free(s);
}

/* RN-B-P-03: FNV-1a reference comparison on fixed values. */
static void test_fnv_reference(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    uint64_t h;

    /* NULL and BOOLs. */
    CHECK_C(j_value_hash(s, j_value_null(), &h) && h == ref_hash_null());
    CHECK_C(j_value_hash(s, j_value_bool(true), &h) && h == ref_hash_bool(1));
    CHECK_C(j_value_hash(s, j_value_bool(false), &h) && h == ref_hash_bool(0));

    /* FLOATs: +0.0 (and -0.0 must normalize to the same encoding). */
    CHECK_C(j_value_hash(s, j_value_float(0.0), &h) && h == ref_hash_float(0.0));
    CHECK_C(j_value_hash(s, j_value_float(1.5), &h) && h == ref_hash_float(1.5));
    double negzd = -0.0;
    CHECK_C(j_value_hash(s, j_value_float(negzd), &h) && h == ref_hash_float(0.0));
    CHECK_C(j_value_hash(s, j_value_float(-2.75), &h) && h == ref_hash_float(-2.75));

    /* BIGINTs: verify against limb encodings derived from to_str-independent
     * construction: 42 = single limb; -42 = sign 1; multi-limb 2^96. */
    JValue b42 = rnb_bigint(s, "42");
    j_root_push(s, &b42);
    {
        uint32_t limbs[1] = {42};
        CHECK_C(j_value_hash(s, b42, &h) && h == ref_hash_bigint(0, limbs, 1));
    }
    JValue bm42 = rnb_bigint(s, "-42");
    j_root_push(s, &bm42);
    {
        uint32_t limbs[1] = {42};
        CHECK_C(j_value_hash(s, bm42, &h) && h == ref_hash_bigint(1, limbs, 1));
    }
    JValue b96 = rnb_bigint(s, "79228162514264337593543950336"); /* 2^96 */
    j_root_push(s, &b96);
    {
        uint32_t limbs[4] = {0u, 0u, 0u, 1u};
        CHECK_C(j_value_hash(s, b96, &h) && h == ref_hash_bigint(0, limbs, 4));
    }

    /* STRINGs: empty, short ASCII, multibyte. */
    JValue se = rnb_str(s, "", 0);
    j_root_push(s, &se);
    CHECK_C(j_value_hash(s, se, &h) && h == ref_hash_string("", 0));
    static const char sa[] = "hello";
    JValue sas = rnb_str(s, sa, 5);
    j_root_push(s, &sas);
    CHECK_C(j_value_hash(s, sas, &h) && h == ref_hash_string(sa, 5));
    static const char sm[] = "\xE4\xB8\xAD\xF4\x8F\xBF\xBF";
    JValue sms = rnb_str(s, sm, sizeof sm - 1);
    j_root_push(s, &sms);
    CHECK_C(j_value_hash(s, sms, &h) && h == ref_hash_string(sm, sizeof sm - 1));

    j_root_restore(s, mark);
    j_rt_free(s);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_equal_matrix();
    test_hash_invariants();
    test_fnv_reference();
    printf("test_rnb_hash: %d checks passed\n", g_checks);
    return 0;
}
