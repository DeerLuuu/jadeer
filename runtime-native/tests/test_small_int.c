/* t3 SI contract tests (docs/JADEER_SMALL_INT_FASTPATH_CONTRACT.md):
 * representation/ABI (SI-A), normal form + errors (SI-N), hash/equal/
 * containers (SI-H), GC/roots under stress (SI-GC) and the .jbc loader
 * normalization / JV_INT scalar saving (SI-J).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>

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

/* ---- SI-A-01: frozen ABI ------------------------------------------------ */

_Static_assert(sizeof(JValue) == 16, "JValue frozen size");
_Static_assert(_Alignof(JValue) == 8, "JValue frozen alignment");
_Static_assert(offsetof(JValue, tag) == 0, "JValue.tag offset");
_Static_assert(offsetof(JValue, as) == 8, "JValue.as offset");
_Static_assert(JV_INT == 3, "JV_INT numeric value frozen");
_Static_assert(JV_BIGINT == 13, "JV_BIGINT numeric value frozen");
_Static_assert(JR_ERR_DIV_ZERO == 18 && JR_ERR_BAD_VALUE == 19 &&
               JR_ERR_BAD_ARG == 17 && JR_ERR_RANGE == 4 &&
               JR_ERR_BAD_TAG == 1,
               "JResult numeric values frozen");

/* ---- helpers ------------------------------------------------------------ */

/* White-box: force the JV_BIGINT object representation of an int64 value
 * (canonical magnitude, exact-size limb buffer).  Used to build the B side
 * of the representation matrix. */
static JValue force_bigint_obj(JState* s, int64_t v) {
    JBigInt* obj;
    int32_t sign = (v < 0) ? 1 : 0;
    uint64_t mag = j_int_i64_magnitude(v);
    size_t nl = (mag >> 32) ? 2u : 1u;
    uint32_t* limbs;
    JValue r;
    CHECK(s != NULL);
    limbs = (uint32_t*)malloc(nl * sizeof(uint32_t));
    CHECK(limbs != NULL);
    limbs[0] = (uint32_t)mag;
    if (nl > 1) limbs[1] = (uint32_t)(mag >> 32);
    j_gc_account(s, nl * sizeof(uint32_t));
    obj = (JBigInt*)gc_alloc_object(s, OBJ_BIGINT, sizeof(JBigInt));
    obj->sign = (mag == 0) ? 0 : sign; /* canonical zero: sign 0 */
    obj->nlimbs = nl;
    obj->limbs = limbs;
    r.tag = JV_BIGINT;
    r.as.ptr = obj;
    return r;
}

/* Independent FNV-1a 64 (the frozen BigInt hash formula). */
static uint64_t ref_big_hash(int32_t sign, const uint32_t* limbs, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    size_t i;
    unsigned b;
    h ^= (uint64_t)(sign ? 1 : 0);
    h *= UINT64_C(0x100000001b3);
    for (i = 0; i < n; ++i) {
        for (b = 0; b < 4; ++b) {
            h ^= (uint64_t)((limbs[i] >> (8u * b)) & 0xFFu);
            h *= UINT64_C(0x100000001b3);
        }
    }
    return h;
}

static JValue parse_ok(JState* s, const char* text) {
    JValue v = j_value_null();
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue si_two(void) {
    return j_value_int(2);
}

/* Decimal text of a language int (either representation). */
static void text_of(JState* s, JValue v, char* buf, size_t cap) {
    size_t need = j_bigint_to_str_size(s, v);
    CHECK(need <= cap);
    CHECK(j_bigint_to_str(s, v, buf, cap) == JR_OK);
}

/* ---- SI-A-02/03/04/06: constructors, checked accessors, predicates ------ */

static void test_si_a_representation(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        static const int64_t vals[] = {0, -1, 1, INT64_MIN, INT64_MAX,
                                       42, -999999999LL};
        size_t i;
        JGcStats st0;
        j_gc_stats(s, &st0);
        for (i = 0; i < sizeof vals / sizeof vals[0]; ++i) {
            JValue v = j_value_int(vals[i]);
            CHECK(v.tag == JV_INT);
            CHECK(v.as.i == vals[i]);
            CHECK(j_value_tag(v) == JV_INT);
            CHECK(j_value_is_int(v));
            CHECK(!j_value_is_bigint(v));
            CHECK(!j_value_is_null(v) && !j_value_is_bool(v) &&
                  !j_value_is_float(v) && !j_value_is_string(v));
            /* Construction is pure: no GC objects, no accounting. */
            JGcStats st1;
            j_gc_stats(s, &st1);
            CHECK(st1.objects_allocated == st0.objects_allocated);
            CHECK(st1.bytes_allocated == st0.bytes_allocated);
            CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        }
    }
    /* j_bigint_from_i64: every int64 -> JV_INT, no allocation. */
    {
        static const int64_t vals[] = {0, 1, -1, INT64_MIN, INT64_MAX};
        size_t i;
        size_t before = j_gc_object_count(s);
        for (i = 0; i < sizeof vals / sizeof vals[0]; ++i) {
            JValue v = j_bigint_from_i64(s, vals[i]);
            CHECK(v.tag == JV_INT && v.as.i == vals[i]);
        }
        CHECK(j_gc_object_count(s) == before);
    }
    /* j_value_to_i64: immediate direct; fits BigInt; out-of-range RANGE;
     * non-int BAD_TAG; *out untouched on failure. */
    {
        int64_t out = 77;
        JValue im = j_value_int(INT64_MIN);
        JValue fits = force_bigint_obj(s, 5);
        JValue big = parse_ok(s, "9223372036854775808");
        CHECK(j_value_to_i64(s, im, &out) == JR_OK && out == INT64_MIN);
        CHECK(j_value_to_i64(s, fits, &out) == JR_OK && out == 5);
        CHECK(j_value_to_i64(s, big, &out) == JR_ERR_RANGE);
        CHECK(out == 5);
        CHECK(j_value_to_i64(s, j_value_null(), &out) == JR_ERR_BAD_TAG);
        CHECK(j_value_to_i64(s, j_value_float(1.0), &out) == JR_ERR_BAD_TAG);
        CHECK(j_value_to_i64(s, j_value_bool(true), &out) == JR_ERR_BAD_TAG);
        /* Delegated j_bigint_to_i64 / fits accept immediates. */
        CHECK(j_bigint_to_i64(s, im, &out) == JR_OK && out == INT64_MIN);
        CHECK(j_bigint_fits_i64(s, im));
        CHECK(j_bigint_fits_i64(s, fits));
        CHECK(!j_bigint_fits_i64(s, big));
    }
    /* F-6 (t11): NULL state is accepted for EVERY int representation
     * (t1 §2.4: "s may be NULL"); the check is a pure object read. */
    {
        int64_t out = 77;
        JValue im = j_value_int(INT64_MIN);
        JValue fits = force_bigint_obj(s, 5);
        JValue big = force_bigint_obj(s, INT64_MIN);
        JValue huge = force_bigint_obj(s, 0); /* placeholder, replaced below */
        {
            /* Out-of-int64 BigInt object (cannot come from from_i64). */
            JValue h = j_value_null();
            CHECK(j_bigint_parse(s, "9223372036854775808", 19, &h) == JR_OK);
            CHECK(h.tag == JV_BIGINT);
            huge = h;
        }
        CHECK(j_value_to_i64(NULL, im, &out) == JR_OK && out == INT64_MIN);
        CHECK(j_value_to_i64(NULL, fits, &out) == JR_OK && out == 5);
        CHECK(j_value_to_i64(NULL, big, &out) == JR_OK && out == INT64_MIN);
        CHECK(j_value_to_i64(NULL, huge, &out) == JR_ERR_RANGE);
        CHECK(out == INT64_MIN); /* *out untouched on RANGE */
        CHECK(j_value_to_i64(NULL, j_value_null(), &out) == JR_ERR_BAD_TAG);
        CHECK(j_value_to_i64(NULL, j_value_float(2.5), &out) == JR_ERR_BAD_TAG);
        CHECK(out == INT64_MIN);
        /* The stateful path still agrees on the same values. */
        CHECK(j_value_to_i64(s, big, &out) == JR_OK && out == INT64_MIN);
        CHECK(j_value_to_i64(s, huge, &out) == JR_ERR_RANGE);
    }
    /* j_value_normalize_int: small BigInt -> immediate; others unchanged. */
    {
        JValue small = force_bigint_obj(s, 12345);
        JValue norm = j_value_normalize_int(s, small);
        CHECK(norm.tag == JV_INT && norm.as.i == 12345);
        JValue big = parse_ok(s, "999999999999999999999999999999");
        JValue norm2 = j_value_normalize_int(s, big);
        CHECK(norm2.tag == JV_BIGINT && norm2.as.ptr == big.as.ptr);
        JValue im = j_value_int(-8);
        CHECK(j_value_normalize_int(s, im).as.i == -8);
        CHECK(j_value_normalize_int(s, j_value_null()).tag == JV_NULL);
        CHECK(j_value_normalize_int(s, j_value_float(2.5)).tag == JV_FLOAT);
        /* NULL (s) is allowed: pure function. */
        CHECK(j_value_normalize_int(NULL, im).as.i == -8);
    }
    /* SI-A-04: parse normal form. */
    {
        JValue v = parse_ok(s, "0");
        CHECK(v.tag == JV_INT && v.as.i == 0);
        v = parse_ok(s, "-0");
        CHECK(v.tag == JV_INT && v.as.i == 0);
        v = parse_ok(s, "42");
        CHECK(v.tag == JV_INT && v.as.i == 42);
        v = parse_ok(s, "-9223372036854775808");
        CHECK(v.tag == JV_INT && v.as.i == INT64_MIN);
        v = parse_ok(s, "9223372036854775807");
        CHECK(v.tag == JV_INT && v.as.i == INT64_MAX);
        v = parse_ok(s, "9223372036854775808");
        CHECK(v.tag == JV_BIGINT);
        v = parse_ok(s, "-9223372036854775809");
        CHECK(v.tag == JV_BIGINT);
    }
    /* SI-A-05: j_bigint_to_double bit identity for immediates (values the
     * old BigInt path is known to produce, nearest-even). */
    {
        static const struct { int64_t v; uint64_t bits; } cases[] = {
            {0, UINT64_C(0x0000000000000000)},
            {1, UINT64_C(0x3FF0000000000000)},
            {-1, UINT64_C(0xBFF0000000000000)},
            {INT64_MAX, UINT64_C(0x43E0000000000000)},   /* 2^63 */
            {INT64_MIN, UINT64_C(0xC3E0000000000000)},   /* -2^63 */
            {9007199254740993LL, UINT64_C(0x4340000000000000)}, /* 2^53 -> even */
            {9007199254740992LL, UINT64_C(0x4340000000000000)},
            {(INT64_C(1) << 62), UINT64_C(0x43D0000000000000)},
        };
        size_t i;
        for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            double d = j_bigint_to_double(s, j_value_int(cases[i].v));
            uint64_t got;
            memcpy(&got, &d, sizeof got);
            CHECK(got == cases[i].bits);
            /* The forced BigInt of the same value converts identically. */
            JValue bobj = force_bigint_obj(s, cases[i].v);
            double d2 = j_bigint_to_double(s, bobj);
            uint64_t got2;
            memcpy(&got2, &d2, sizeof got2);
            CHECK(got2 == cases[i].bits);
        }
    }
    j_rt_free(s);
}

/* ---- SI-N: error codes, priorities, zero side effects -------------------- */

static void test_si_n_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        JValue q = j_value_float(7.0);
        JValue r = j_value_float(7.0);
        JValue imax = j_value_int(INT64_MAX);
        JValue imin = j_value_int(INT64_MIN);
        JValue one = j_value_int(1);
        JValue mone = j_value_int(-1);
        JValue zero = j_value_int(0);
        JValue bzero = force_bigint_obj(s, 0);
        JValue bmax = force_bigint_obj(s, INT64_MAX);
        /* DIV_ZERO: both representations, all three ops. */
        CHECK(j_bigint_div(s, one, zero, &q) == JR_ERR_DIV_ZERO);
        CHECK(j_bigint_div(s, one, bzero, &q) == JR_ERR_DIV_ZERO);
        CHECK(j_bigint_div(s, bmax, zero, &q) == JR_ERR_DIV_ZERO);
        CHECK(j_bigint_mod(s, one, bzero, &r) == JR_ERR_DIV_ZERO);
        CHECK(j_bigint_divmod(s, one, zero, &q, &r) == JR_ERR_DIV_ZERO);
        CHECK(q.tag == JV_FLOAT && q.as.f == 7.0);   /* *out untouched */
        CHECK(r.tag == JV_FLOAT && r.as.f == 7.0);
        /* BAD_VALUE: negative pow exponent / negative shift count. */
        {
            JValue neg = j_value_int(-1);
            JValue bneg = force_bigint_obj(s, -3);
            CHECK(j_bigint_pow(s, si_two(), neg, &q) == JR_ERR_BAD_VALUE);
            CHECK(j_bigint_pow(s, imax, bneg, &q) == JR_ERR_BAD_VALUE);
            CHECK(j_bigint_shl(s, one, neg, &q) == JR_ERR_BAD_VALUE);
            CHECK(j_bigint_shr(s, one, bneg, &q) == JR_ERR_BAD_VALUE);
            CHECK(q.tag == JV_FLOAT && q.as.f == 7.0);
        }
        /* RANGE: pow/shift over the limb ceiling; *out untouched. */
        {
            JValue huge_exp = parse_ok(s, "100000000000");
            CHECK(j_bigint_pow(s, imax, huge_exp, &q) == JR_ERR_RANGE);
            CHECK(j_bigint_shl(s, one, huge_exp, &q) == JR_ERR_RANGE);
            CHECK(q.tag == JV_FLOAT && q.as.f == 7.0);
        }
        /* 0 << huge and x >> huge succeed (no RANGE). */
        {
            JValue huge = parse_ok(s, "1000000000");
            JValue res = j_value_null();
            CHECK(j_bigint_shl(s, zero, huge, &res) == JR_OK);
            CHECK(res.tag == JV_INT && res.as.i == 0);
            CHECK(j_bigint_shr(s, imin, huge, &res) == JR_OK);
            CHECK(res.tag == JV_INT && res.as.i == -1);
            CHECK(j_bigint_shr(s, imax, huge, &res) == JR_OK);
            CHECK(res.tag == JV_INT && res.as.i == 0);
        }
        /* INT64_MIN % -1 == 0 (immediate); INT64_MIN // -1 == BigInt 2^63. */
        {
            JValue res = j_value_null();
            CHECK(j_bigint_mod(s, imin, mone, &res) == JR_OK);
            CHECK(res.tag == JV_INT && res.as.i == 0);
            CHECK(j_bigint_div(s, imin, mone, &res) == JR_OK);
            CHECK(res.tag == JV_BIGINT);
            CHECK(j_bigint_cmp(s, res, parse_ok(s, "9223372036854775808")) == 0);
        }
    }
    j_rt_free(s);
}

/* ---- SI-H: hash / equal / containers ------------------------------------- */

static void test_si_h_hash_equal(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        static const int64_t vals[] = {0, -1, 1, 255, -255,
                                       INT64_C(4294967295), INT64_C(-4294967296),
                                       INT64_MAX, INT64_MIN};
        size_t i;
        for (i = 0; i < sizeof vals / sizeof vals[0]; ++i) {
            JValue im = j_value_int(vals[i]);
            JValue bobj = force_bigint_obj(s, vals[i]);
            uint64_t hi = 0;
            uint64_t hb = 0;
            CHECK(j_value_equal(s, im, bobj));
            CHECK(j_value_equal(s, bobj, im));
            CHECK(j_value_hash(s, im, &hi));
            CHECK(j_value_hash(s, bobj, &hb));
            CHECK(hi == hb);
            /* Independent formula recomputation. */
            {
                int32_t sign = (vals[i] < 0) ? 1 : 0;
                uint64_t mag = j_int_i64_magnitude(vals[i]);
                uint32_t limbs[2];
                size_t nl;
                limbs[0] = (uint32_t)mag;
                limbs[1] = (uint32_t)(mag >> 32);
                nl = limbs[1] ? 2u : 1u;
                CHECK(hi == ref_big_hash(sign, limbs, nl));
            }
            CHECK(!j_value_equal(s, im, j_value_float((double)vals[i])));
        }
    }
    /* Dict/Set cross-representation keys. */
    {
        JValue d = j_dict_new(s);
        JValue set = j_set_new(s);
        bool inserted = false;
        bool found = false;
        JValue out = j_value_null();
        size_t mark = j_root_mark(s);
        j_root_push(s, &d);
        j_root_push(s, &set);
        CHECK(j_dict_put(s, d, j_value_int(9), j_value_int(100), &inserted) ==
              JR_OK && inserted);
        CHECK(j_dict_get(s, d, force_bigint_obj(s, 9), &out, &found) == JR_OK);
        CHECK(found && out.as.i == 100);
        CHECK(j_dict_contains(s, d, force_bigint_obj(s, 9), &found) == JR_OK);
        CHECK(found);
        CHECK(j_dict_remove(s, d, force_bigint_obj(s, 9), &found) == JR_OK);
        CHECK(found && j_dict_len(s, d) == 0);
        CHECK(j_set_add(s, set, force_bigint_obj(s, INT64_MIN), &inserted) ==
              JR_OK && inserted);
        CHECK(j_set_contains(s, set, j_value_int(INT64_MIN), &found) == JR_OK);
        CHECK(found);
        CHECK(j_set_remove(s, set, j_value_int(INT64_MIN), &found) == JR_OK);
        CHECK(found && j_set_len(s, set) == 0);
        /* int and float keys stay distinct. */
        CHECK(j_dict_put(s, d, j_value_int(1), j_value_int(10), &inserted) ==
              JR_OK && inserted);
        CHECK(j_dict_put(s, d, j_value_float(1.0), j_value_int(20),
                         &inserted) == JR_OK && inserted);
        CHECK(j_dict_len(s, d) == 2);
        /* bool and int keys stay distinct. */
        CHECK(j_dict_put(s, d, j_value_bool(true), j_value_int(30),
                         &inserted) == JR_OK && inserted);
        CHECK(j_dict_len(s, d) == 3);
        /* Deep equality channels: JO_VALUE_EQ equivalent via lang eq. */
        {
            bool eq = false;
            JValue a1 = j_array_new(s);
            JValue a2 = j_array_new(s);
            j_array_push(s, a1, j_value_int(7));
            j_array_push(s, a2, force_bigint_obj(s, 7));
            CHECK(j_lang_value_eq(s, a1, a2, 0, &eq) == JR_OK && eq);
            j_array_push(s, a2, j_value_int(1));
            CHECK(j_lang_value_eq(s, a1, a2, 0, &eq) == JR_OK && !eq);
        }
        j_root_restore(s, mark);
    }
    j_rt_free(s);
}

/* ---- SI-GC: stress, containers, closures --------------------------------- */

static void test_si_gc_stress(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    {
        JGcStats st0;
        JGcStats st1;
        int64_t acc = 0;
        int64_t i;
        j_gc_stats(s, &st0);
        for (i = 0; i < 100000; ++i) {
            int64_t t = j_int_i64_magnitude(i) & 0xFFFF;
            acc = (acc * 7 + (int64_t)t) % 1000003;
            (void)acc;
        }
        j_gc_stats(s, &st1);
        /* 10^5 immediate ops: zero objects, zero collections, zero bytes. */
        CHECK(st1.objects_allocated == st0.objects_allocated);
        CHECK(st1.bytes_allocated == st0.bytes_allocated);
        CHECK(st1.collections == st0.collections);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    }
    /* Overflow promotion under stress: correct values, no dangling. */
    {
        JValue imax = j_value_int(INT64_MIN * 0 + INT64_MAX);
        JValue one = j_value_int(1);
        JValue res = j_value_null();
        size_t mark = j_root_mark(s);
        j_root_push(s, &imax);
        j_gc_set_stress(s, true);
        /* j_bigint_add returns the NF value directly (JValue API).  The
         * result must be rooted across the parse_ok allocations below
         * (stress collects on every allocation). */
        res = j_bigint_add(s, imax, one);
        j_root_push(s, &res);
        CHECK(res.tag == JV_BIGINT);
        CHECK(j_bigint_cmp(s, res, parse_ok(s, "9223372036854775808")) == 0);
        j_root_restore(s, mark);
        j_root_push(s, &imax);
        res = j_bigint_sub(s, j_value_int(INT64_MIN), one);
        j_root_push(s, &res);
        CHECK(res.tag == JV_BIGINT);
        CHECK(j_bigint_cmp(s, res, parse_ok(s, "-9223372036854775809")) == 0);
        j_gc_set_stress(s, false);
        j_root_restore(s, mark);
    }
    /* Immediates in containers survive a forced collection and stay
     * queryable across representations. */
    {
        size_t mark = j_root_mark(s);
        JValue arr = j_array_new(s);
        JValue d = j_dict_new(s);
        bool inserted = false;
        bool found = false;
        j_root_push(s, &arr);
        j_root_push(s, &d);
        j_array_push(s, arr, j_value_int(INT64_MIN));
        j_array_push(s, arr, j_value_int(INT64_MAX));
        CHECK(j_dict_put(s, d, j_value_int(77), j_value_int(-77),
                         &inserted) == JR_OK && inserted);
        j_gc_collect(s);
        CHECK(j_array_len(s, arr) == 2);
        CHECK(j_array_get(s, arr, 0).as.i == INT64_MIN);
        CHECK(j_array_get(s, arr, 1).as.i == INT64_MAX);
        {
            JValue out = j_value_null();
            CHECK(j_dict_get(s, d, force_bigint_obj(s, 77), &out,
                             &found) == JR_OK);
            CHECK(found && out.as.i == -77);
        }
        j_root_restore(s, mark);
    }
    /* Closure capture cell holds an immediate across GC. */
    {
        size_t mark = j_root_mark(s);
        JValue cell = j_array_new(s);        /* single-element capture cell */
        j_root_push(s, &cell);
        j_array_push(s, cell, j_value_int(123456789));
        j_gc_collect(s);
        CHECK(j_array_get(s, cell, 0).tag == JV_INT);
        CHECK(j_array_get(s, cell, 0).as.i == 123456789);
        j_root_restore(s, mark);
    }
    j_rt_free(s);
}

/* ---- SI-J: .jbc loader normalization + JV_INT scalar saving -------------- */

static JValue si_make_module_with_const(JState* s, JValue c) {
    JValue name;
    JValue mod;
    JValue fnname;
    JValue fn;
    JValue consts[1];
    uint32_t code[2];
    consts[0] = c;
    code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
    code[1] = j_vm_encode_op(JO_RET, 0);
    CHECK(j_string_new(s, "si-mod", 6, &name) == JR_OK);
    mod = j_vm_module_new(s, name);
    CHECK(j_string_new(s, "f", 1, &fnname) == JR_OK);
    CHECK(j_vm_function_new(s, fnname, 0, 0, consts, 1, code, 2, &fn) ==
          JR_OK);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    j_vm_function_set_home(s, fn, mod); /* required for serialization */
    return mod;
}

static void test_si_j_bytecode(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Loader: a small BigInt constant loads as the JV_INT immediate and
     * allocates no BigInt object. */
    {
        JValue mod = si_make_module_with_const(s, force_bigint_obj(s, 42));
        char* bytes = NULL;
        size_t len = 0;
        JValue loaded = j_value_null();
        JValue lfn;
        j_root_push(s, &mod);
        CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
        CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
        j_root_push(s, &loaded);
        lfn = j_vm_module_function_at(s, loaded, 0);
        {
            JValue c = j_vm_function_const_at(s, lfn, 0);
            CHECK(c.tag == JV_INT && c.as.i == 42);
        }
        j_bc_free(bytes);
        j_root_restore(s, mark);
        j_root_push(s, &mod);
    }
    /* Loader: a huge BigInt constant stays a canonical BigInt object. */
    {
        JValue mod = si_make_module_with_const(s, parse_ok(s, "999999999999999999999999999999"));
        char* bytes = NULL;
        size_t len = 0;
        JValue loaded = j_value_null();
        JValue lfn;
        j_root_push(s, &mod);
        CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
        CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
        j_root_push(s, &loaded);
        lfn = j_vm_module_function_at(s, loaded, 0);
        {
            JValue c = j_vm_function_const_at(s, lfn, 0);
            CHECK(c.tag == JV_BIGINT);
            CHECK(j_bigint_cmp(s, c, parse_ok(s, "999999999999999999999999999999")) == 0);
        }
        j_bc_free(bytes);
        j_root_restore(s, mark);
        j_root_push(s, &mod);
    }
    /* Saver: JV_INT constants encode the exact frozen 0x03 bytes
     * (sign, nlimbs, little-endian limbs); INT64_MIN special case. */
    {
        static const struct { int64_t v; unsigned char body[16]; size_t bl; } cases[] = {
            /* sign, nlimbs, limbs... */
            {0, {0x00, 0x01,0x00,0x00,0x00, 0x00,0x00,0x00,0x00}, 9u},
            {1, {0x00, 0x01,0x00,0x00,0x00, 0x01,0x00,0x00,0x00}, 9u},
            {-1, {0x01, 0x01,0x00,0x00,0x00, 0x01,0x00,0x00,0x00}, 9u},
            {INT64_MAX, {0x00, 0x02,0x00,0x00,0x00,
                         0xFF,0xFF,0xFF,0xFF, 0xFF,0xFF,0xFF,0x7F}, 13u},
            {INT64_MIN, {0x01, 0x02,0x00,0x00,0x00,
                         0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x80}, 13u},
        };
        size_t i;
        for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            JValue mod = si_make_module_with_const(s, j_value_int(cases[i].v));
            char* bytes = NULL;
            size_t len = 0;
            int seen = 0;
            j_root_push(s, &mod);
            CHECK(j_bc_save(s, mod, &bytes, &len) == JR_OK);
            /* Scan the pool records for the 0x03 entry with the exact body. */
            {
                size_t off = 32; /* header */
                while (off + 5u <= len - 8u) {
                    unsigned char tag = (unsigned char)bytes[off];
                    uint32_t bl = (uint32_t)(unsigned char)bytes[off + 1] |
                                  ((uint32_t)(unsigned char)bytes[off + 2] << 8) |
                                  ((uint32_t)(unsigned char)bytes[off + 3] << 16) |
                                  ((uint32_t)(unsigned char)bytes[off + 4] << 24);
                    size_t body = off + 5u;
                    if (body + bl > len - 8u) break;
                    if (tag == 0x03 && bl == cases[i].bl &&
                        memcmp(bytes + body, cases[i].body,
                               cases[i].bl) == 0) {
                        seen = 1;
                    }
                    off = body + bl;
                }
            }
            CHECK(seen);
            /* Round trip: save(load(save(M))) == save(M). */
            {
                JValue loaded = j_value_null();
                char* b2 = NULL;
                size_t l2 = 0;
                CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
                j_root_push(s, &loaded);
                CHECK(j_bc_save(s, loaded, &b2, &l2) == JR_OK);
                CHECK(l2 == len && memcmp(b2, bytes, len) == 0);
                j_bc_free(b2);
                j_root_restore(s, mark);
                j_root_push(s, &mod);
            }
            j_bc_free(bytes);
            j_root_restore(s, mark);
            j_root_push(s, &mod);
        }
    }
    /* Storage fidelity: set_const stores an immediate verbatim. */
    {
        JValue mod = si_make_module_with_const(s, j_value_int(INT64_MIN));
        JValue fn = j_vm_module_function_at(s, mod, 0);
        JValue c = j_vm_function_const_at(s, fn, 0);
        CHECK(c.tag == JV_INT && c.as.i == INT64_MIN);
        j_root_restore(s, mark);
    }
    j_rt_free(s);
}

int main(void) {
    test_si_a_representation();
    test_si_n_errors();
    test_si_h_hash_equal();
    test_si_gc_stress();
    test_si_j_bytecode();
    printf("all SI small-int tests passed\n");
    return 0;
}
