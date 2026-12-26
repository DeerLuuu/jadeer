/* t7 Array / Dictionary method runtime tests (append-only target).
 *
 * Covers the 12 Array methods (size, is_empty, insert, erase, pop_at, clear,
 * has, find, slice, reverse, sort, duplicate) and the 7 Dictionary methods
 * (size, is_empty, has, erase, clear, merge, duplicate) added by
 * docs/JADEER_RANGE_STDLIB_CONTRACT.md section 10, through both the internal
 * helpers (runtime_internal.h) and the 19 arr.* / dict.* host builtins.
 *
 * End-to-end language behaviour (Sema signatures, diagnostics, default
 * argument filling for merge, lowering order, old bytecode) is covered by
 * the compiler/fixtures/arr_methods_t7_*, dict_methods_t7_* fixtures.
 */

#include "runtime_internal.h"
#include "host_builtins.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_fail = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_fail++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

/* ---- small helpers ------------------------------------------------------ */

static JState* new_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_gc_set_auto(s, false);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    return s;
}

static JValue bind_name(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

static JResult call_b(JState* s, const char* name, const JValue* args,
                      size_t argc, JValue* out) {
    JValue h = bind_name(s, name);
    return j_function_call(s, h, args, argc, out);
}

static JValue mk_str(JState* s, const char* text) {
    JValue v = j_value_null();
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue mk_strn(JState* s, const char* text, size_t len) {
    JValue v = j_value_null();
    CHECK(j_string_new(s, text, len, &v) == JR_OK);
    return v;
}

static JValue mk_big(JState* s, const char* text) {
    JValue v = j_value_null();
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    CHECK(j_value_is_int(v));
    return v;
}

/* White-box: force the JV_BIGINT object representation of a small int64
 * value so the two-representation equality paths can be exercised. */
static JValue force_bigint_obj(JState* s, int64_t v) {
    JBigInt* obj;
    int32_t sign = (v < 0) ? 1 : 0;
    uint64_t mag = j_int_i64_magnitude(v);
    size_t nl = (mag >> 32) ? 2u : 1u;
    uint32_t* limbs;
    JValue r;
    limbs = (uint32_t*)malloc(nl * sizeof(uint32_t));
    CHECK(limbs != NULL);
    limbs[0] = (uint32_t)mag;
    if (nl > 1) limbs[1] = (uint32_t)(mag >> 32);
    j_gc_account(s, nl * sizeof(uint32_t));
    obj = (JBigInt*)gc_alloc_object(s, OBJ_BIGINT, sizeof(JBigInt));
    obj->sign = (mag == 0) ? 0 : sign;
    obj->nlimbs = nl;
    obj->limbs = limbs;
    r.tag = JV_BIGINT;
    r.as.ptr = obj;
    return r;
}

static bool int_is(JState* s, JValue v, int64_t want) {
    return j_value_is_int(v) && j_bigint_cmp(s, v, j_value_int(want)) == 0;
}

static bool str_is(JState* s, JValue v, const char* want) {
    size_t n = strlen(want);
    if (!j_value_is_string(v) || v.as.ptr == NULL) return false;
    if (j_string_len(s, v) != n) return false;
    return n == 0 || memcmp(j_string_data(s, v), want, n) == 0;
}

static bool arr_is_ints(JState* s, JValue a, const int64_t* want, size_t n) {
    JArray* p;
    size_t i;
    if (a.tag != JV_ARRAY || a.as.ptr == NULL) return false;
    p = (JArray*)a.as.ptr;
    if (p->len != n) return false;
    for (i = 0; i < n; ++i) {
        if (!int_is(s, p->items[i], want[i])) return false;
    }
    return true;
}

static bool arr_is_strs(JState* s, JValue a, const char* const* want,
                        size_t n) {
    JArray* p;
    size_t i;
    if (a.tag != JV_ARRAY || a.as.ptr == NULL) return false;
    p = (JArray*)a.as.ptr;
    if (p->len != n) return false;
    for (i = 0; i < n; ++i) {
        if (!str_is(s, p->items[i], want[i])) return false;
    }
    return true;
}

static bool arr_is_bools(JState* s, JValue a, const bool* want, size_t n) {
    JArray* p;
    size_t i;
    (void)s;
    if (a.tag != JV_ARRAY || a.as.ptr == NULL) return false;
    p = (JArray*)a.as.ptr;
    if (p->len != n) return false;
    for (i = 0; i < n; ++i) {
        if (p->items[i].tag != JV_BOOL || p->items[i].as.b != want[i]) {
            return false;
        }
    }
    return true;
}

static bool arr_is_floats(JState* s, JValue a, const double* want,
                          size_t n) {
    JArray* p;
    size_t i;
    (void)s;
    if (a.tag != JV_ARRAY || a.as.ptr == NULL) return false;
    p = (JArray*)a.as.ptr;
    if (p->len != n) return false;
    for (i = 0; i < n; ++i) {
        if (p->items[i].tag != JV_FLOAT) return false;
        if (isnan(want[i])) {
            if (!isnan(p->items[i].as.f)) return false;
        } else if (p->items[i].as.f != want[i]) {
            return false;
        }
    }
    return true;
}

static JValue arr_from_ints(JState* s, const int64_t* vs, size_t n) {
    JValue a = j_array_new(s);
    size_t i;
    for (i = 0; i < n; ++i) {
        j_array_push(s, a, j_value_int(vs[i]));
    }
    return a;
}

static JValue arr_from_strs(JState* s, const char* const* vs, size_t n) {
    JValue a = j_array_new(s);
    size_t i;
    for (i = 0; i < n; ++i) {
        j_array_push(s, a, mk_str(s, vs[i]));
    }
    return a;
}

static bool is_host_error(JState* s, JValue thrown, const char* msg) {
    JValue m;
    size_t n;
    if (!j_value_is_throwable(thrown)) return false;
    m = j_throwable_message(s, thrown);
    if (m.tag != JV_STRING || m.as.ptr == NULL) return false;
    n = strlen(msg);
    return j_string_len(s, m) == n &&
           (n == 0 || memcmp(j_string_data(s, m), msg, n) == 0);
}

static bool dict_has_str(JState* s, JValue d, const char* key) {
    bool found = false;
    JValue k = mk_str(s, key);
    JResult rc = j_dict_contains(s, d, k, &found);
    CHECK(rc == JR_OK);
    return found;
}

static bool dict_str_is(JState* s, JValue d, const char* key, int64_t want) {
    JValue k = mk_str(s, key);
    JValue v;
    bool found = false;
    JResult rc = j_dict_get(s, d, k, &v, &found);
    return rc == JR_OK && found && int_is(s, v, want);
}

/* ---- registry: the 19 new rows at the current table tail ---------------- */

static void test_registry(void) {
    static const struct {
        const char* name;
        size_t arity;
    } rows[19] = {
        {"arr.size", 1u},        {"arr.is_empty", 1u},
        {"arr.insert", 3u},      {"arr.erase", 2u},
        {"arr.pop_at", 2u},      {"arr.clear", 1u},
        {"arr.has", 2u},         {"arr.find", 2u},
        {"arr.slice", 3u},       {"arr.reverse", 1u},
        {"arr.sort", 1u},        {"arr.duplicate", 1u},
        {"dict.size", 1u},       {"dict.is_empty", 1u},
        {"dict.has", 2u},        {"dict.erase", 2u},
        {"dict.clear", 1u},      {"dict.merge", 3u},
        {"dict.duplicate", 1u}
    };
    JState* s = new_state();
    int i;
    CHECK(J_HOST_ABI_VERSION == 1u);
    CHECK(J_HOST_BUILTIN_COUNT == 148u);
    CHECK(J_HOST_CLASS_COUNT == 9u);
    CHECK(J_HOST_REGISTRY_SLOTS == 157u);
    for (i = 0; i < 19; ++i) {
        JValue h = bind_name(s, rows[i].name);
        const JHostBuiltinDesc* d = &j_host_core_table[70 + i];
        CHECK(j_function_arity(s, h) == rows[i].arity);
        CHECK(!j_function_is_variadic(s, h));
        /* Appendix A final rows 71..89 (0-based table index 70..88). */
        CHECK(d->id == (uint32_t)(71 + i));
        CHECK(strcmp(d->name, rows[i].name) == 0);
        CHECK(d->arity == rows[i].arity);
        CHECK(!d->variadic);
        CHECK(d->caps == J_HOST_CAP_NUM);
        CHECK(j_host_builtin(s, rows[i].name, strlen(rows[i].name)).as.ptr ==
              h.as.ptr);
    }
    /* byte-exact lookup: near misses stay misses */
    CHECK(j_host_builtin(s, "arr.siz", 7).tag == JV_NULL);
    CHECK(j_host_builtin(s, "arr.sortx", 9).tag == JV_NULL);
    CHECK(j_host_builtin(s, "dict.merg", 9).tag == JV_NULL);
    CHECK(j_host_builtin(s, "ARR.SIZE", 8).tag == JV_NULL);
    /* existing rows keep their ids/names/arity (spot checks across all
     * previous batches: the table prefix up to 77 is unchanged) */
    CHECK(j_host_core_table[0].id == 1u);
    CHECK(strcmp(j_host_core_table[0].name, "fs.read_text") == 0);
    CHECK(j_host_core_table[37].id == 38u);
    CHECK(strcmp(j_host_core_table[37].name, "exception.with_cause") == 0);
    CHECK(j_host_core_table[70].id == 71u);
    CHECK(strcmp(j_host_core_table[70].name, "arr.size") == 0);
    CHECK(j_host_core_table[88].id == 89u);
    CHECK(strcmp(j_host_core_table[88].name, "dict.duplicate") == 0);
    CHECK(j_host_core_table[38].id == 39u);
    CHECK(strcmp(j_host_core_table[38].name, "fs.is_file") == 0);
    CHECK(j_host_core_table[95].id == 96u);
    CHECK(strcmp(j_host_core_table[95].name, "io.read_all_bytes") == 0);
    /* signal batch v1: appended rows 97..100 keep the earlier 96 rows intact. */
    CHECK(j_host_core_table[96].id == 97u);
    CHECK(strcmp(j_host_core_table[96].name, "signal.connect") == 0);
    CHECK(j_host_core_table[97].id == 98u);
    CHECK(strcmp(j_host_core_table[97].name, "signal.disconnect") == 0);
    CHECK(j_host_core_table[98].id == 99u);
    CHECK(strcmp(j_host_core_table[98].name, "signal.is_connected") == 0);
    CHECK(j_host_core_table[99].id == 100u);
    CHECK(strcmp(j_host_core_table[99].name, "signal.snapshot") == 0);
    /* Runtime Foundations std.json: appended rows 101..112 (first/last). */
    CHECK(j_host_core_table[100].id == 101u);
    CHECK(strcmp(j_host_core_table[100].name, "json.parse") == 0);
    CHECK(j_host_core_table[100].caps == J_HOST_CAP_JSON);
    CHECK(j_host_core_table[111].id == 112u);
    CHECK(strcmp(j_host_core_table[111].name, "json.as_object") == 0);
    /* Runtime Foundations std.process: appended rows 113..114 (first/last). */
    CHECK(j_host_core_table[112].id == 113u);
    CHECK(strcmp(j_host_core_table[112].name, "proc.run") == 0);
    CHECK(j_host_core_table[112].arity == 5u);
    CHECK(j_host_core_table[112].caps == J_HOST_CAP_PROC);
    CHECK(j_host_core_table[113].id == 114u);
    CHECK(strcmp(j_host_core_table[113].name, "proc.run_bytes") == 0);
    CHECK(j_host_core_table[113].arity == 5u);
    CHECK(j_host_core_table[113].caps == J_HOST_CAP_PROC);
    /* Runtime Foundations std.path: appended rows 115..123 (first/last). */
    CHECK(j_host_core_table[114].id == 115u);
    CHECK(strcmp(j_host_core_table[114].name, "path.join") == 0);
    CHECK(j_host_core_table[114].caps == J_HOST_CAP_PATH);
    CHECK(j_host_core_table[122].id == 123u);
    CHECK(strcmp(j_host_core_table[122].name, "path.separator") == 0);
    CHECK(j_host_core_table[122].arity == 0u);
    /* Runtime Foundations std.fs extensions: rows 124..129 (first/last). */
    CHECK(j_host_core_table[123].id == 124u);
    CHECK(strcmp(j_host_core_table[123].name, "fs.temp_dir") == 0);
    CHECK(j_host_core_table[123].arity == 0u);
    CHECK(j_host_core_table[123].caps == J_HOST_CAP_FS);
    CHECK(j_host_core_table[128].id == 129u);
    CHECK(strcmp(j_host_core_table[128].name, "fs.copy_tree") == 0);
    CHECK(j_host_core_table[128].arity == 3u);
    CHECK(j_host_core_table[128].caps == J_HOST_CAP_FS);
    /* Runtime Foundations std.log: rows 130..139 (first/last). */
    CHECK(j_host_core_table[129].id == 130u);
    CHECK(strcmp(j_host_core_table[129].name, "log.default_logger") == 0);
    CHECK(j_host_core_table[129].arity == 0u);
    CHECK(j_host_core_table[129].caps == J_HOST_CAP_LOG);
    CHECK(j_host_core_table[132].id == 133u);
    CHECK(strcmp(j_host_core_table[132].name, "log.log") == 0);
    CHECK(j_host_core_table[132].arity == 5u);
    CHECK(j_host_core_table[138].id == 139u);
    CHECK(strcmp(j_host_core_table[138].name, "log.close") == 0);
    CHECK(j_host_core_table[138].arity == 1u);
    CHECK(j_host_core_table[138].caps == J_HOST_CAP_LOG);
    /* Runtime Foundations std.random: rows 140..148 (first/last). */
    CHECK(j_host_core_table[139].id == 140u);
    CHECK(strcmp(j_host_core_table[139].name, "random.seed") == 0);
    CHECK(j_host_core_table[139].arity == 1u);
    CHECK(j_host_core_table[139].caps == J_HOST_CAP_RANDOM);
    CHECK(j_host_core_table[147].id == 148u);
    CHECK(strcmp(j_host_core_table[147].name, "random.shuffle") == 0);
    CHECK(j_host_core_table[147].arity == 1u);
    CHECK(j_host_core_table[147].caps == J_HOST_CAP_RANDOM);
    j_rt_free(s);
    printf("t7 registry: OK\n");
}

/* ---- Array: empty container and size/is_empty --------------------------- */

static void test_array_empty_basics(void) {
    JState* s = new_state();
    JValue a = j_array_new(s);
    JValue out = j_value_null();
    JValue args[3];
    args[0] = a;
    CHECK(call_b(s, "arr.size", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 0);
    CHECK(call_b(s, "arr.is_empty", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    args[1] = j_value_int(1);
    CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == -1);
    CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(j_array_len(s, a) == 0);
    CHECK(call_b(s, "arr.clear", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(call_b(s, "arr.reverse", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(j_array_len(s, a) == 0);
    /* duplicate: fresh empty array, independent */
    CHECK(call_b(s, "arr.duplicate", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && out.as.ptr != NULL);
    CHECK(out.as.ptr != a.as.ptr);
    CHECK(j_array_len(s, out) == 0);
    {
        JValue dup = out;
        j_array_push(s, dup, j_value_int(1));
        CHECK(j_array_len(s, dup) == 1);
        CHECK(j_array_len(s, a) == 0);
    }
    /* slice of empty: fresh empty array for any begin/end */
    args[1] = j_value_int(0);
    args[2] = j_value_int(5);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && out.as.ptr != a.as.ptr);
    CHECK(j_array_len(s, out) == 0);
    args[1] = j_value_int(-5);
    args[2] = j_value_int(-1);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0);
    /* insert into empty at 0 (== len), then pop_at(0) */
    args[1] = j_value_int(0);
    args[2] = j_value_int(42);
    CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(j_array_len(s, a) == 1);
    CHECK(int_is(s, j_array_get(s, a, 0), 42));
    args[1] = j_value_int(0);
    CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_OK);
    CHECK(int_is(s, out, 42));
    CHECK(j_array_len(s, a) == 0);
    /* empty pop_at: HostRange, no change */
    args[1] = j_value_int(0);
    CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_ERR_THROWN);
    CHECK(is_host_error(s, out, "arr.pop_at: range"));
    CHECK(j_array_len(s, a) == 0);
    /* insert position out of range on empty: HostRange */
    args[1] = j_value_int(1);
    args[2] = j_value_int(7);
    CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_ERR_THROWN);
    CHECK(is_host_error(s, out, "arr.insert: range"));
    CHECK(j_array_len(s, a) == 0);
    j_rt_free(s);
    printf("t7 array empty basics: OK\n");
}

/* ---- Array: size/is_empty/has/find on non-empty ------------------------- */

static void test_array_size_has_find(void) {
    JState* s = new_state();
    static const int64_t vs[5] = {10, 20, 30, 40, 20};
    JValue a = arr_from_ints(s, vs, 5);
    JValue out = j_value_null();
    JValue args[3];
    args[0] = a;
    CHECK(call_b(s, "arr.size", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 5);
    CHECK(call_b(s, "arr.is_empty", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    args[1] = j_value_int(20);
    CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 1); /* first occurrence */
    args[1] = j_value_int(40);
    CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 3);
    args[1] = j_value_int(10);
    CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 0);
    args[1] = j_value_int(99);
    CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == -1);
    /* int family: BigInt value and forced BigInt representation of a small
     * int match/are found identically */
    {
        JValue b = j_array_new(s);
        JValue big = mk_big(s, "100000000000000000000000000");
        j_array_push(s, b, big);
        j_array_push(s, b, force_bigint_obj(s, 5));
        args[0] = b;
        args[1] = mk_big(s, "100000000000000000000000000");
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 0);
        args[1] = j_value_int(5);
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 1);
        args[1] = j_value_int(6);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == -1);
    }
    /* strings compare by value, not identity */
    {
        static const char* const sv[3] = {"alpha", "beta", "gamma"};
        JValue sa = arr_from_strs(s, sv, 3);
        args[0] = sa;
        args[1] = mk_str(s, "beta");
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 1);
        args[1] = mk_str(s, "delta");
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == -1);
        /* empty string element and NUL-containing string */
        {
            JValue na = j_array_new(s);
            j_array_push(s, na, mk_str(s, ""));
            j_array_push(s, na, mk_strn(s, "a\0b", 3));
            args[0] = na;
            args[1] = mk_str(s, "");
            CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
            CHECK(out.tag == JV_INT && out.as.i == 0);
            args[1] = mk_strn(s, "a\0b", 3);
            CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
            CHECK(out.tag == JV_INT && out.as.i == 1);
        }
    }
    j_rt_free(s);
    printf("t7 array size/has/find: OK\n");
}

/* ---- Array: insert ------------------------------------------------------ */

static void test_array_insert(void) {
    JState* s = new_state();
    static const int64_t w0[4] = {0, 1, 2, 3};
    static const int64_t w1[5] = {0, 1, 9, 2, 3};
    static const int64_t w2[6] = {0, 1, 9, 2, 3, 7};
    JValue a = arr_from_ints(s, w0, 4);
    JValue alias = a;
    JValue out = j_value_null();
    JValue args[3];
    args[0] = a;
    args[1] = j_value_int(0);
    args[2] = j_value_int(0);
    /* insert duplicate value at the front: [0,0,1,2,3] */
    CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    {
        static const int64_t wf[5] = {0, 0, 1, 2, 3};
        CHECK(arr_is_ints(s, a, wf, 5));
        CHECK(arr_is_ints(s, alias, wf, 5));
        CHECK(j_array_len(s, alias) == 5);
    }
    /* reset by popping front; then the middle / end / front matrix */
    {
        JValue b = arr_from_ints(s, w0, 4);
        args[0] = b;
        args[1] = j_value_int(2);
        args[2] = j_value_int(9);
        CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_OK);
        CHECK(arr_is_ints(s, b, w1, 5));
        args[1] = j_value_int(5);
        args[2] = j_value_int(7);
        CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_OK);
        CHECK(arr_is_ints(s, b, w2, 6));
        CHECK(call_b(s, "arr.size", args, 1, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 6);
        /* position == len appended */
        args[0] = b;
        args[1] = j_value_int(6);
        args[2] = j_value_int(8);
        CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_OK);
        {
            static const int64_t w3[7] = {0, 1, 9, 2, 3, 7, 8};
            CHECK(arr_is_ints(s, b, w3, 7));
        }
        /* insert at 0 grows and shifts everything */
        args[1] = j_value_int(0);
        args[2] = j_value_int(-1);
        CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_OK);
        {
            static const int64_t w4[8] = {-1, 0, 1, 9, 2, 3, 7, 8};
            CHECK(arr_is_ints(s, b, w4, 8));
        }
    }
    /* invalid positions: HostRange, and the array is NOT modified */
    {
        JValue b = arr_from_ints(s, w0, 4);
        int64_t bad_positions[5];
        int k;
        bad_positions[0] = -1;
        bad_positions[1] = 5;
        bad_positions[2] = INT64_MIN;
        bad_positions[3] = INT64_MAX;
        /* read-only probe for "len + 1" via a fresh generated value */
        for (k = 0; k < 4; ++k) {
            args[0] = b;
            args[1] = j_value_int(bad_positions[k]);
            args[2] = j_value_int(77);
            CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_ERR_THROWN);
            CHECK(is_host_error(s, out, "arr.insert: range"));
            CHECK(arr_is_ints(s, b, w0, 4));
            CHECK(j_array_len(s, b) == 4);
        }
        args[1] = mk_big(s, "1000000000000000000000000000000");
        CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_ERR_THROWN);
        CHECK(is_host_error(s, out, "arr.insert: range"));
        CHECK(arr_is_ints(s, b, w0, 4));
        args[1] = mk_big(s, "-1000000000000000000000000000000");
        CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_ERR_THROWN);
        CHECK(is_host_error(s, out, "arr.insert: range"));
        CHECK(arr_is_ints(s, b, w0, 4));
        /* a BigInt position inside int64 is accepted */
        args[1] = force_bigint_obj(s, 1);
        args[2] = j_value_int(55);
        CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_OK);
        {
            static const int64_t wb[5] = {0, 55, 1, 2, 3};
            CHECK(arr_is_ints(s, b, wb, 5));
        }
    }
    /* non-int positions: uncatchable BAD_TAG */
    {
        JValue b = arr_from_ints(s, w0, 4);
        JValue bad[5];
        int k;
        bad[0] = mk_str(s, "1");
        bad[1] = j_value_float(1.0);
        bad[2] = j_value_bool(true);
        bad[3] = j_value_null();
        bad[4] = j_array_new(s);
        for (k = 0; k < 5; ++k) {
            args[0] = b;
            args[1] = bad[k];
            args[2] = j_value_int(9);
            CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_ERR_BAD_TAG);
            CHECK(arr_is_ints(s, b, w0, 4));
        }
    }
    /* growth under many inserts at the front and back */
    {
        JValue b = j_array_new(s);
        int i;
        args[0] = b;
        for (i = 0; i < 100; ++i) {
            args[1] = j_value_int(0);
            args[2] = j_value_int(i);
            CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_OK);
        }
        CHECK(j_array_len(s, b) == 100);
        for (i = 0; i < 100; ++i) {
            CHECK(int_is(s, j_array_get(s, b, (size_t)i), 99 - i));
        }
        for (i = 0; i < 50; ++i) {
            args[1] = j_value_int((int64_t)j_array_len(s, b));
            args[2] = j_value_int(1000 + i);
            CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_OK);
        }
        CHECK(j_array_len(s, b) == 150);
        CHECK(int_is(s, j_array_get(s, b, 149), 1049));
        CHECK(int_is(s, j_array_get(s, b, 100), 1000));
        CHECK(int_is(s, j_array_get(s, b, 0), 99));
    }
    /* invalid receiver tag */
    {
        args[0] = j_value_int(1);
        args[1] = j_value_int(0);
        args[2] = j_value_int(0);
        CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_ERR_BAD_TAG);
    }
    j_rt_free(s);
    printf("t7 array insert: OK\n");
}

/* ---- Array: erase ------------------------------------------------------- */

static void test_array_erase(void) {
    JState* s = new_state();
    JValue out = j_value_null();
    JValue args[3];
    static const int64_t w0[4] = {1, 2, 2, 3};
    JValue a = arr_from_ints(s, w0, 4);
    args[0] = a;
    args[1] = j_value_int(2);
    CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    {
        static const int64_t w1[3] = {1, 2, 3};
        CHECK(arr_is_ints(s, a, w1, 3));
    }
    CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
    {
        static const int64_t w2[2] = {1, 3};
        CHECK(arr_is_ints(s, a, w2, 2));
    }
    /* not present: no-op */
    CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
    {
        static const int64_t w2[2] = {1, 3};
        CHECK(arr_is_ints(s, a, w2, 2));
    }
    /* erase first and last */
    args[1] = j_value_int(1);
    CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
    {
        static const int64_t w3[1] = {3};
        CHECK(arr_is_ints(s, a, w3, 1));
    }
    args[1] = j_value_int(3);
    CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
    CHECK(j_array_len(s, a) == 0);
    /* strings */
    {
        static const char* const sv[3] = {"a", "b", "a"};
        JValue sa = arr_from_strs(s, sv, 3);
        args[0] = sa;
        args[1] = mk_str(s, "a");
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
        {
            static const char* const sw[2] = {"b", "a"};
            CHECK(arr_is_strs(s, sa, sw, 2));
        }
        args[1] = mk_str(s, "z");
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
        {
            static const char* const sw[2] = {"b", "a"};
            CHECK(arr_is_strs(s, sa, sw, 2));
        }
    }
    /* internal helper: *removed report */
    {
        bool removed = true;
        JValue b = arr_from_ints(s, w0, 4);
        CHECK(j_array_erase(s, b, j_value_int(9), &removed) == JR_OK);
        CHECK(removed == false);
        CHECK(j_array_erase(s, b, j_value_int(2), &removed) == JR_OK);
        CHECK(removed == true);
        CHECK(j_array_len(s, b) == 3);
    }
    /* NaN is never equal to itself */
    {
        JValue na = j_array_new(s);
        j_array_push(s, na, j_value_float(NAN));
        j_array_push(s, na, j_value_float(1.0));
        args[0] = na;
        args[1] = j_value_float(NAN);
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == false);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == -1);
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
        CHECK(j_array_len(s, na) == 2);
        args[1] = j_value_float(1.0);
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
    }
    /* language equality: int 1 equals float 1.0 (Array[any] shape) */
    {
        JValue xa = j_array_new(s);
        j_array_push(s, xa, j_value_float(1.0));
        j_array_push(s, xa, j_value_int(2));
        args[0] = xa;
        args[1] = j_value_int(1);
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 0);
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
        CHECK(j_array_len(s, xa) == 1);
        CHECK(int_is(s, j_array_get(s, xa, 0), 2));
    }
    /* two representations of the same int are language-equal */
    {
        JValue ba = j_array_new(s);
        JValue five = force_bigint_obj(s, 5);
        j_array_push(s, ba, five);
        j_array_push(s, ba, j_value_int(6));
        args[0] = ba;
        args[1] = j_value_int(5);
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 0);
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
        CHECK(j_array_len(s, ba) == 1);
        CHECK(int_is(s, j_array_get(s, ba, 0), 6));
    }
    /* BigInt values beyond i64 */
    {
        JValue biga = j_array_new(s);
        j_array_push(s, biga, mk_big(s, "100000000000000000000000000"));
        j_array_push(s, biga, j_value_int(7));
        args[0] = biga;
        args[1] = mk_big(s, "100000000000000000000000000");
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
        CHECK(j_array_len(s, biga) == 1);
        CHECK(int_is(s, j_array_get(s, biga, 0), 7));
    }
    /* containers: deep structural equality (nested arrays and tuples) */
    {
        JValue inner1 = j_array_new(s);
        JValue inner2 = j_array_new(s);
        JValue outer = j_array_new(s);
        JValue probe;
        JValue tupv;
        j_array_push(s, inner1, j_value_int(1));
        j_array_push(s, inner1, j_value_int(2));
        j_array_push(s, inner2, j_value_int(1));
        j_array_push(s, inner2, j_value_int(2));
        j_array_push(s, outer, inner1);
        j_array_push(s, outer, mk_str(s, "tail"));
        args[0] = outer;
        args[1] = inner2;
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 0);
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
        CHECK(j_array_len(s, outer) == 1);
        CHECK(str_is(s, j_array_get(s, outer, 0), "tail"));
        /* the inner arrays themselves are unchanged */
        CHECK(j_array_len(s, inner1) == 2);
        CHECK(j_array_len(s, inner2) == 2);
        /* equal tuple matches */
        {
            JValue tv[2];
            tv[0] = j_value_int(1);
            tv[1] = mk_str(s, "x");
            tupv = j_tuple_new(s, tv, 2);
            probe = j_tuple_new(s, tv, 2);
            args[0] = outer;
            args[1] = probe;
            CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
            CHECK(out.tag == JV_BOOL && out.as.b == false);
            j_array_push(s, outer, tupv);
            CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
            CHECK(out.tag == JV_BOOL && out.as.b == true);
            CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
            CHECK(out.tag == JV_INT && out.as.i == 1);
            CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
            CHECK(j_array_len(s, outer) == 1);
        }
    }
    /* Dictionary / Set / Range elements: language equality is structural */
    {
        JValue d1 = j_dict_new(s);
        JValue d2 = j_dict_new(s);
        JValue s1 = j_set_new(s);
        JValue s2 = j_set_new(s);
        JValue r1 = j_range_new(s, j_value_int(0), j_value_int(5),
                               j_value_int(1));
        JValue r2 = j_range_new(s, j_value_int(0), j_value_int(5),
                               j_value_int(1));
        JValue r3 = j_range_new(s, j_value_int(0), j_value_int(6),
                               j_value_int(1));
        JValue holder = j_array_new(s);
        bool ins = false;
        CHECK(j_dict_put(s, d1, mk_str(s, "a"), j_value_int(1), &ins) ==
              JR_OK);
        CHECK(j_dict_put(s, d2, mk_str(s, "a"), j_value_int(1), &ins) ==
              JR_OK);
        CHECK(j_set_add(s, s1, j_value_int(7), &ins) == JR_OK);
        CHECK(j_set_add(s, s2, j_value_int(7), &ins) == JR_OK);
        j_array_push(s, holder, d1);
        j_array_push(s, holder, s1);
        j_array_push(s, holder, r1);
        args[0] = holder;
        args[1] = d2;
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 0);
        args[1] = s2;
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 1);
        args[1] = r2;
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_INT && out.as.i == 2);
        args[1] = r3;
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == false);
        args[1] = r2;
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
        CHECK(j_array_len(s, holder) == 2);
        args[1] = d2;
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
        CHECK(j_array_len(s, holder) == 1);
        /* the original nested values are unchanged */
        CHECK(j_dict_len(s, d1) == 1 && j_dict_len(s, d2) == 1);
        CHECK(j_set_contains(s, s1, j_value_int(7), &ins) == JR_OK && ins);
    }
    /* equality depth limit: comparison error -> HostRange, no modification */
    {
        JValue deep = j_array_new(s);
        JValue cur = deep;
        JValue probe;
        int i;
        for (i = 0; i < 258; ++i) {
            JValue next = j_array_new(s);
            j_array_push(s, cur, next);
            cur = next;
        }
        probe = j_array_new(s);
        cur = probe;
        for (i = 0; i < 258; ++i) {
            JValue next = j_array_new(s);
            j_array_push(s, cur, next);
            cur = next;
        }
        args[0] = deep;
        args[1] = probe;
        CHECK(call_b(s, "arr.has", args, 2, &out) == JR_ERR_THROWN);
        CHECK(is_host_error(s, out, "arr.has: range"));
        /* erase must not modify on the comparison error */
        args[0] = deep;
        args[1] = probe;
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_ERR_THROWN);
        CHECK(is_host_error(s, out, "arr.erase: range"));
        CHECK(j_array_len(s, deep) == 1);
    }
    /* invalid receiver */
    {
        args[0] = mk_str(s, "x");
        args[1] = j_value_int(1);
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_ERR_BAD_TAG);
    }
    /* erase everything one by one (first occurrence per call) */
    {
        static const int64_t dv[6] = {7, 7, 7, 7, 7, 7};
        JValue d = arr_from_ints(s, dv, 6);
        int i;
        args[0] = d;
        args[1] = j_value_int(7);
        for (i = 0; i < 6; ++i) {
            CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
            CHECK(j_array_len(s, d) == (size_t)(5 - i));
        }
        CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
        CHECK(j_array_len(s, d) == 0);
    }
    j_rt_free(s);
    printf("t7 array erase: OK\n");
}

/* ---- Array: pop_at ------------------------------------------------------ */

static void test_array_pop_at(void) {
    JState* s = new_state();
    JValue out = j_value_null();
    JValue args[3];
    int64_t pos;
    {
        static const int64_t v1[1] = {5};
        static const int64_t v4[4] = {10, 20, 30, 40};
        static const int64_t v7[7] = {1, 2, 3, 4, 5, 6, 7};
        int64_t vals[7];
        JValue a;
        /* first */
        a = arr_from_ints(s, v4, 4);
        args[0] = a;
        args[1] = j_value_int(0);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 10));
        vals[0] = 20; vals[1] = 30; vals[2] = 40;
        CHECK(arr_is_ints(s, a, vals, 3));
        /* middle */
        args[1] = j_value_int(1);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 30));
        vals[0] = 20; vals[1] = 40;
        CHECK(arr_is_ints(s, a, vals, 2));
        /* last */
        args[1] = j_value_int(1);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 40));
        CHECK(arr_is_ints(s, a, vals, 1));
        /* single */
        args[1] = j_value_int(0);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 20));
        CHECK(j_array_len(s, a) == 0);
        /* single-element array */
        a = arr_from_ints(s, v1, 1);
        args[0] = a;
        args[1] = j_value_int(0);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 5));
        CHECK(j_array_len(s, a) == 0);
        /* every position of a 7-element array */
        for (pos = 0; pos < 7; ++pos) {
            int64_t want[6];
            int k;
            int w = 0;
            a = arr_from_ints(s, v7, 7);
            for (k = 0; k < 7; ++k) {
                if (k != (int)pos) want[w++] = v7[k];
            }
            args[0] = a;
            args[1] = j_value_int(pos);
            CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_OK);
            CHECK(int_is(s, out, v7[pos]));
            CHECK(arr_is_ints(s, a, want, 6));
        }
    }
    /* errors: HostRange, array unchanged */
    {
        static const int64_t v3[3] = {1, 2, 3};
        JValue a = arr_from_ints(s, v3, 3);
        args[0] = a;
        args[1] = j_value_int(-1);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_ERR_THROWN);
        CHECK(is_host_error(s, out, "arr.pop_at: range"));
        CHECK(arr_is_ints(s, a, v3, 3));
        args[1] = j_value_int(3);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_ERR_THROWN);
        CHECK(arr_is_ints(s, a, v3, 3));
        args[1] = j_value_int(INT64_MIN);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_ERR_THROWN);
        CHECK(arr_is_ints(s, a, v3, 3));
        args[1] = j_value_int(INT64_MAX);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_ERR_THROWN);
        CHECK(arr_is_ints(s, a, v3, 3));
        args[1] = mk_big(s, "1000000000000000000000000000000");
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_ERR_THROWN);
        CHECK(arr_is_ints(s, a, v3, 3));
        args[1] = mk_big(s, "-1000000000000000000000000000000");
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_ERR_THROWN);
        CHECK(arr_is_ints(s, a, v3, 3));
        /* non-int position: BAD_TAG */
        args[1] = mk_str(s, "0");
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_ERR_BAD_TAG);
        args[1] = j_value_float(0.0);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_ERR_BAD_TAG);
        CHECK(arr_is_ints(s, a, v3, 3));
        /* BigInt representation of an in-range position works */
        args[1] = force_bigint_obj(s, 1);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_OK);
        CHECK(int_is(s, out, 2));
        {
            static const int64_t w[2] = {1, 3};
            CHECK(arr_is_ints(s, a, w, 2));
        }
    }
    /* strings: pop_at returns the same value, no copy mutation concerns */
    {
        static const char* const sv[2] = {"a", "b"};
        JValue sa = arr_from_strs(s, sv, 2);
        args[0] = sa;
        args[1] = j_value_int(1);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_OK);
        CHECK(str_is(s, out, "b"));
        CHECK(j_array_len(s, sa) == 1);
        CHECK(str_is(s, j_array_get(s, sa, 0), "a"));
    }
    /* invalid receiver */
    {
        args[0] = j_value_int(1);
        args[1] = j_value_int(0);
        CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_ERR_BAD_TAG);
    }
    j_rt_free(s);
    printf("t7 array pop_at: OK\n");
}

/* ---- Array: clear ------------------------------------------------------- */

static void test_array_clear(void) {
    JState* s = new_state();
    static const int64_t v[4] = {1, 2, 3, 4};
    JValue a = arr_from_ints(s, v, 4);
    JValue alias = a;
    JValue out = j_value_null();
    JValue args[2];
    /* grows first so the clear path is exercised on a grown backing buffer */
    j_array_push(s, a, j_value_int(5));
    j_array_push(s, a, j_value_int(6));
    j_array_push(s, a, j_value_int(7));
    j_array_push(s, a, j_value_int(8));
    args[0] = a;
    CHECK(call_b(s, "arr.clear", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(j_array_len(s, a) == 0);
    CHECK(j_array_len(s, alias) == 0);
    CHECK(j_array_len(s, a) == 0);
    CHECK(call_b(s, "arr.is_empty", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    /* same object (aliases see the clear); can be reused */
    j_array_push(s, alias, j_value_int(9));
    CHECK(j_array_len(s, a) == 1);
    CHECK(int_is(s, j_array_get(s, a, 0), 9));
    /* clear on empty is a no-op, repeated clear is fine */
    CHECK(call_b(s, "arr.clear", args, 1, &out) == JR_OK);
    CHECK(call_b(s, "arr.clear", args, 1, &out) == JR_OK);
    CHECK(j_array_len(s, a) == 0);
    /* invalid receiver */
    args[0] = mk_str(s, "x");
    CHECK(call_b(s, "arr.clear", args, 1, &out) == JR_ERR_BAD_TAG);
    j_rt_free(s);
    printf("t7 array clear: OK\n");
}

/* ---- Array: slice ------------------------------------------------------- */

static void test_array_slice(void) {
    JState* s = new_state();
    static const int64_t v[5] = {10, 20, 30, 40, 50};
    JValue a = arr_from_ints(s, v, 5);
    JValue out = j_value_null();
    JValue args[3];
    static const int64_t w_mid[2] = {20, 30};
    static const int64_t w_all[5] = {10, 20, 30, 40, 50};
    args[0] = a;
    /* middle */
    args[1] = j_value_int(1);
    args[2] = j_value_int(3);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && out.as.ptr != a.as.ptr);
    CHECK(arr_is_ints(s, out, w_mid, 2));
    /* original unchanged, full copy */
    CHECK(arr_is_ints(s, a, w_all, 5));
    args[1] = j_value_int(0);
    args[2] = j_value_int(5);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(arr_is_ints(s, out, w_all, 5));
    /* clamp: negative begin -> 0; end > len -> len */
    args[1] = j_value_int(-7);
    args[2] = j_value_int(99);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(arr_is_ints(s, out, w_all, 5));
    args[1] = j_value_int(2);
    args[2] = j_value_int(99);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    {
        static const int64_t w[3] = {30, 40, 50};
        CHECK(arr_is_ints(s, out, w, 3));
    }
    args[1] = j_value_int(-9);
    args[2] = j_value_int(2);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    {
        static const int64_t w[2] = {10, 20};
        CHECK(arr_is_ints(s, out, w, 2));
    }
    /* begin >= end -> empty new array (not an error) */
    args[1] = j_value_int(3);
    args[2] = j_value_int(3);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && out.as.ptr != a.as.ptr &&
          j_array_len(s, out) == 0);
    args[1] = j_value_int(4);
    args[2] = j_value_int(2);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 0);
    args[1] = j_value_int(0);
    args[2] = j_value_int(0);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 0);
    args[1] = j_value_int(0);
    args[2] = j_value_int(-1);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(j_array_len(s, out) == 0);
    /* huge BigInt begin/end clamp without wrapping */
    args[1] = mk_big(s, "1000000000000000000000000000000");
    args[2] = mk_big(s, "-1000000000000000000000000000000");
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0);
    args[1] = mk_big(s, "-1000000000000000000000000000000");
    args[2] = mk_big(s, "1000000000000000000000000000000");
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    CHECK(arr_is_ints(s, out, w_all, 5));
    /* returned array is independent: push / set / pop_at on the copy */
    args[1] = j_value_int(1);
    args[2] = j_value_int(3);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    {
        JValue cp = out;
        j_array_push(s, cp, j_value_int(99));
        j_array_set(s, cp, 0, j_value_int(-1));
        CHECK(arr_is_ints(s, a, w_all, 5));
        CHECK(j_array_get(s, cp, 0).as.i == -1);
        CHECK(j_array_len(s, cp) == 3);
    }
    /* BigInt in-range indices */
    args[1] = force_bigint_obj(s, 1);
    args[2] = force_bigint_obj(s, 4);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    {
        static const int64_t w[3] = {20, 30, 40};
        CHECK(arr_is_ints(s, out, w, 3));
    }
    /* non-int indices -> BAD_TAG (both begin and end) */
    args[1] = mk_str(s, "0");
    args[2] = j_value_int(1);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_ERR_BAD_TAG);
    args[1] = j_value_int(0);
    args[2] = mk_str(s, "1");
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_ERR_BAD_TAG);
    args[1] = j_value_float(0.0);
    args[2] = j_value_int(1);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_ERR_BAD_TAG);
    args[1] = j_value_null();
    args[2] = j_value_int(1);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_ERR_BAD_TAG);
    CHECK(arr_is_ints(s, a, w_all, 5));
    /* nested elements are shared by reference (shallow copy) */
    {
        JValue inner = j_array_new(s);
        JValue outer = j_array_new(s);
        JValue got;
        JValue sl;
        j_array_push(s, inner, j_value_int(123));
        j_array_push(s, outer, inner);
        j_array_push(s, outer, mk_str(s, "x"));
        args[0] = outer;
        args[1] = j_value_int(0);
        args[2] = j_value_int(2);
        CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
        sl = out;
        got = j_array_get(s, sl, 0);
        CHECK(got.tag == JV_ARRAY && got.as.ptr == inner.as.ptr);
        /* mutating the shared inner via the slice is visible in the original */
        j_array_push(s, got, j_value_int(456));
        CHECK(j_array_len(s, inner) == 2);
        CHECK(j_array_len(s, outer) == 2);
        CHECK(j_array_len(s, sl) == 2);
    }
    /* invalid receiver */
    args[0] = mk_str(s, "x");
    args[1] = j_value_int(0);
    args[2] = j_value_int(1);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_ERR_BAD_TAG);
    j_rt_free(s);
    printf("t7 array slice: OK\n");
}

/* ---- Array: reverse ----------------------------------------------------- */

static void test_array_reverse(void) {
    JState* s = new_state();
    JValue out = j_value_null();
    JValue args[2];
    size_t n;
    for (n = 0; n <= 7; ++n) {
        JValue a = j_array_new(s);
        JValue alias = a;
        size_t i;
        int64_t expect[7];
        for (i = 0; i < n; ++i) {
            j_array_push(s, a, j_value_int((int64_t)i));
            expect[i] = (int64_t)(n - 1 - i);
        }
        args[0] = a;
        CHECK(call_b(s, "arr.reverse", args, 1, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        CHECK(arr_is_ints(s, alias, expect, n));
        /* reverse twice is identity */
        CHECK(call_b(s, "arr.reverse", args, 1, &out) == JR_OK);
        for (i = 0; i < n; ++i) expect[i] = (int64_t)i;
        CHECK(arr_is_ints(s, a, expect, n));
    }
    /* strings + null values */
    {
        static const char* const sv[4] = {"a", "", "c", "b"};
        static const char* const sw[4] = {"b", "c", "", "a"};
        JValue sa = arr_from_strs(s, sv, 4);
        JValue nulls = j_array_new(s);
        args[0] = sa;
        CHECK(call_b(s, "arr.reverse", args, 1, &out) == JR_OK);
        CHECK(arr_is_strs(s, sa, sw, 4));
        j_array_push(s, nulls, j_value_null());
        j_array_push(s, nulls, j_value_int(1));
        j_array_push(s, nulls, j_value_null());
        args[0] = nulls;
        CHECK(call_b(s, "arr.reverse", args, 1, &out) == JR_OK);
        CHECK(j_array_get(s, nulls, 0).tag == JV_NULL);
        CHECK(int_is(s, j_array_get(s, nulls, 1), 1));
        CHECK(j_array_get(s, nulls, 2).tag == JV_NULL);
    }
    /* invalid receiver */
    args[0] = j_value_int(0);
    CHECK(call_b(s, "arr.reverse", args, 1, &out) == JR_ERR_BAD_TAG);
    j_rt_free(s);
    printf("t7 array reverse: OK\n");
}

/* ---- Array: sort -------------------------------------------------------- */

static bool ints_nondecreasing(JState* s, JValue a) {
    JArray* p = (JArray*)a.as.ptr;
    size_t i;
    for (i = 1; i < p->len; ++i) {
        if (j_bigint_cmp(s, p->items[i - 1], p->items[i]) > 0) return false;
    }
    return true;
}

static void test_array_sort_int(void) {
    JState* s = new_state();
    JValue out = j_value_null();
    JValue args[2];
    {
        static const int64_t v[6] = {3, -1, 2, 0, -7, 5};
        static const int64_t w[6] = {-7, -1, 0, 2, 3, 5};
        JValue a = arr_from_ints(s, v, 6);
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        CHECK(arr_is_ints(s, a, w, 6));
    }
    /* reverse-sorted input, already sorted, duplicates, single, empty */
    {
        static const int64_t rv[8] = {8, 7, 6, 5, 4, 3, 2, 1};
        static const int64_t rw[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        static const int64_t sv[5] = {1, 2, 3, 4, 5};
        static const int64_t dv[9] = {5, 5, 1, 5, 2, 2, 1, 5, 2};
        static const int64_t dw[9] = {1, 1, 2, 2, 2, 5, 5, 5, 5};
        JValue a = arr_from_ints(s, rv, 8);
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(arr_is_ints(s, a, rw, 8));
        a = arr_from_ints(s, sv, 5);
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(arr_is_ints(s, a, sv, 5));
        a = arr_from_ints(s, dv, 9);
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(arr_is_ints(s, a, dw, 9));
        a = arr_from_ints(s, sv, 1);
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(arr_is_ints(s, a, sv, 1));
        a = j_array_new(s);
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(j_array_len(s, a) == 0);
    }
    /* boundaries around int64 and BigInt values (both representations) */
    {
        JValue a = j_array_new(s);
        j_array_push(s, a, mk_big(s, "170141183460469231731687303715884105727"));
        j_array_push(s, a, j_value_int(INT64_MAX));
        j_array_push(s, a, j_value_int(INT64_MIN));
        j_array_push(s, a, mk_big(s, "-170141183460469231731687303715884105728"));
        j_array_push(s, a, j_value_int(0));
        j_array_push(s, a, force_bigint_obj(s, -1));
        j_array_push(s, a, mk_big(s,
            "99999999999999999999999999999999999999999999999999"));
        j_array_push(s, a, mk_big(s,
            "-99999999999999999999999999999999999999999999999999"));
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(ints_nondecreasing(s, a));
        CHECK(int_is(s, j_array_get(s, a, 0), 0) == false);
        CHECK(j_bigint_cmp(s, j_array_get(s, a, 0),
            mk_big(s, "-99999999999999999999999999999999999999999999999999")) == 0);
        CHECK(j_bigint_cmp(s, j_array_get(s, a, 7),
            mk_big(s, "99999999999999999999999999999999999999999999999999")) == 0);
        /* the int64 extremes are positions 2 and 5 after the two big values */
        CHECK(j_bigint_cmp(s, j_array_get(s, a, 1),
            mk_big(s, "-170141183460469231731687303715884105728")) == 0);
        CHECK(j_array_get(s, a, 2).tag == JV_INT &&
              j_array_get(s, a, 2).as.i == INT64_MIN);
        CHECK(int_is(s, j_array_get(s, a, 3), -1));
        CHECK(j_array_get(s, a, 4).tag == JV_INT &&
              j_array_get(s, a, 4).as.i == 0);
        CHECK(j_array_get(s, a, 5).tag == JV_INT &&
              j_array_get(s, a, 5).as.i == INT64_MAX);
        CHECK(j_bigint_cmp(s, j_array_get(s, a, 6),
            mk_big(s, "170141183460469231731687303715884105727")) == 0);
    }
    /* larger pseudo-random permutation: sorted and multiset preserved */
    {
        enum { N = 513 };
        JValue a = j_array_new(s);
        unsigned state = 0x1234567u;
        int i;
        int64_t sum_before = 0;
        int64_t sum_after = 0;
        for (i = 0; i < N; ++i) {
            state = state * 1664525u + 1013904223u;
            {
                int64_t v = (int64_t)((state >> 8) % 2001u) - 1000;
                j_array_push(s, a, j_value_int(v));
                sum_before += v;
            }
        }
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(j_array_len(s, a) == (size_t)N);
        CHECK(ints_nondecreasing(s, a));
        for (i = 0; i < N; ++i) {
            JValue x = j_array_get(s, a, (size_t)i);
            CHECK(x.tag == JV_INT);
            sum_after += x.as.i;
        }
        CHECK(sum_before == sum_after);
    }
    j_rt_free(s);
    printf("t7 array sort int: OK\n");
}

static void test_array_sort_float(void) {
    JState* s = new_state();
    JValue out = j_value_null();
    JValue args[2];
    {
        JValue a = j_array_new(s);
        j_array_push(s, a, j_value_float(3.5));
        j_array_push(s, a, j_value_float(NAN));
        j_array_push(s, a, j_value_float(-2.0));
        j_array_push(s, a, j_value_float(0.0));
        j_array_push(s, a, j_value_float(NAN));
        j_array_push(s, a, j_value_float(1.25));
        j_array_push(s, a, j_value_float(-0.0));
        j_array_push(s, a, j_value_float(INFINITY));
        j_array_push(s, a, j_value_float(-INFINITY));
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        {
            static const double w[9] = {-INFINITY, -2.0, 0.0, 0.0, 1.25, 3.5,
                                        INFINITY, NAN, NAN};
            /* arr_is_floats treats NaN==NaN; -0.0 compares equal to 0.0 */
            CHECK(arr_is_floats(s, a, w, 9));
        }
        /* NaN count preserved, and all NaNs after every non-NaN */
        {
            JArray* p = (JArray*)a.as.ptr;
            size_t i;
            bool seen_nan = false;
            int nans = 0;
            for (i = 0; i < p->len; ++i) {
                CHECK(p->items[i].tag == JV_FLOAT);
                if (isnan(p->items[i].as.f)) {
                    seen_nan = true;
                    nans++;
                } else {
                    CHECK(!seen_nan);
                }
            }
            CHECK(nans == 2);
        }
    }
    /* all-NaN, single NaN, single value, empty */
    {
        JValue a = j_array_new(s);
        j_array_push(s, a, j_value_float(NAN));
        j_array_push(s, a, j_value_float(NAN));
        j_array_push(s, a, j_value_float(NAN));
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        {
            JArray* p = (JArray*)a.as.ptr;
            CHECK(p->len == 3);
            CHECK(isnan(p->items[0].as.f) && isnan(p->items[1].as.f) &&
                  isnan(p->items[2].as.f));
        }
        a = j_array_new(s);
        j_array_push(s, a, j_value_float(NAN));
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(isnan(j_array_get(s, a, 0).as.f));
        a = j_array_new(s);
        j_array_push(s, a, j_value_float(-4.5));
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(j_array_get(s, a, 0).as.f == -4.5);
        a = j_array_new(s);
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
    }
    /* duplicates and negative zero */
    {
        static const double v[6] = {2.5, -0.0, 2.5, 0.0, -3.0, 0.0};
        JValue a = j_array_new(s);
        int i;
        for (i = 0; i < 6; ++i) j_array_push(s, a, j_value_float(v[i]));
        args[0] = a;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        {
            JArray* p = (JArray*)a.as.ptr;
            CHECK(p->len == 6);
            CHECK(p->items[0].as.f == -3.0);
            CHECK(p->items[1].as.f == 0.0 && p->items[2].as.f == 0.0 &&
                  p->items[3].as.f == 0.0);
            CHECK(p->items[4].as.f == 2.5 && p->items[5].as.f == 2.5);
        }
    }
    j_rt_free(s);
    printf("t7 array sort float: OK\n");
}

static void test_array_sort_string_bool(void) {
    JState* s = new_state();
    JValue out = j_value_null();
    JValue args[2];
    {
        static const char* const sv[8] = {"pear", "", "apple", "app",
                                          "é", "z", "😀", "a"};
        static const char* const sw[8] = {"", "a", "app", "apple", "pear",
                                          "z", "é", "😀"};
        JValue sa = arr_from_strs(s, sv, 8);
        args[0] = sa;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(arr_is_strs(s, sa, sw, 8));
        /* prefixes, embedded NUL and duplicates */
        {
            JValue na = j_array_new(s);
            static const char* const nv[5] = {"b", "a\0z", "a", "a", "a\0a"};
            j_array_push(s, na, mk_str(s, nv[0]));
            j_array_push(s, na, mk_strn(s, nv[1], 3));
            j_array_push(s, na, mk_str(s, nv[2]));
            j_array_push(s, na, mk_str(s, nv[3]));
            j_array_push(s, na, mk_strn(s, nv[4], 3));
            args[0] = na;
            CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
            {
                /* UTF-8 byte order: "a" < "a\0a" < "a\0z" < "a"?? No:
                 * "a" is a prefix of both NUL strings, so "a" sorts first;
                 * the NUL strings compare byte 2 ('\0' vs '\0'), then
                 * 'a' (0x61) < 'z' (0x7a); "b" last. */
                JArray* p = (JArray*)na.as.ptr;
                CHECK(p->len == 5);
                CHECK(str_is(s, p->items[0], "a"));
                CHECK(str_is(s, p->items[1], "a"));
                CHECK(j_string_len(s, p->items[2]) == 3 &&
                      memcmp(j_string_data(s, p->items[2]), "a\0a", 3) == 0);
                CHECK(j_string_len(s, p->items[3]) == 3 &&
                      memcmp(j_string_data(s, p->items[3]), "a\0z", 3) == 0);
                CHECK(str_is(s, p->items[4], "b"));
            }
        }
    }
    {
        static const bool bv[6] = {true, false, true, false, false, true};
        static const bool bw[6] = {false, false, false, true, true, true};
        JValue ba = j_array_new(s);
        int i;
        for (i = 0; i < 6; ++i) j_array_push(s, ba, j_value_bool(bv[i]));
        args[0] = ba;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        CHECK(arr_is_bools(s, ba, bw, 6));
        /* single / sorted / already sorted */
        j_array_push(s, ba, j_value_bool(true));
        args[0] = ba;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
        {
            size_t i2;
            JArray* p = (JArray*)ba.as.ptr;
            for (i2 = 0; i2 < p->len; ++i2) {
                CHECK(p->items[i2].tag == JV_BOOL);
            }
            CHECK(p->len == 7 && p->items[6].as.b == true);
        }
    }
    /* dynamic sort errors: non-sortable / mixed families -> BAD_TAG, no
     * rearrangement of a family-invalid array */
    {
        JValue bad = j_array_new(s);
        JValue inner = j_array_new(s);
        j_array_push(s, bad, inner);
        j_array_push(s, bad, j_value_int(1));
        args[0] = bad;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_ERR_BAD_TAG);
        CHECK(j_array_get(s, bad, 0).tag == JV_ARRAY);
        CHECK(int_is(s, j_array_get(s, bad, 1), 1));
    }
    {
        JValue bad = j_array_new(s);
        j_array_push(s, bad, j_value_int(1));
        j_array_push(s, bad, j_value_float(2.0));
        args[0] = bad;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_ERR_BAD_TAG);
        CHECK(int_is(s, j_array_get(s, bad, 0), 1));
    }
    {
        JValue bad = j_array_new(s);
        j_array_push(s, bad, mk_str(s, "1"));
        j_array_push(s, bad, j_value_int(2));
        args[0] = bad;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_ERR_BAD_TAG);
    }
    {
        JValue bad = j_array_new(s);
        j_array_push(s, bad, j_value_null());
        args[0] = bad;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_ERR_BAD_TAG);
    }
    {
        JValue bad = j_array_new(s);
        j_array_push(s, bad, j_value_bool(true));
        j_array_push(s, bad, j_value_bool(false));
        j_array_push(s, bad, j_value_int(1));
        args[0] = bad;
        CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_ERR_BAD_TAG);
    }
    /* invalid receiver */
    args[0] = mk_str(s, "x");
    CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_ERR_BAD_TAG);
    j_rt_free(s);
    printf("t7 array sort string/bool: OK\n");
}

/* ---- Array: duplicate --------------------------------------------------- */

static void test_array_duplicate(void) {
    JState* s = new_state();
    static const int64_t v[5] = {4, 1, 3, 1, 2};
    static const int64_t v2[5] = {4, 1, 3, 1, 2};
    JValue a = arr_from_ints(s, v, 5);
    JValue out = j_value_null();
    JValue args[2];
    args[0] = a;
    CHECK(call_b(s, "arr.duplicate", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && out.as.ptr != NULL && out.as.ptr != a.as.ptr);
    CHECK(arr_is_ints(s, out, v2, 5));
    {
        JValue dup = out;
        /* independent list mutation */
        j_array_push(s, dup, j_value_int(99));
        j_array_set(s, dup, 0, j_value_int(-5));
        j_array_erase(s, dup, j_value_int(1), NULL);
        CHECK(j_array_len(s, dup) == 5);
        CHECK(arr_is_ints(s, a, v, 5));
        /* sorting the duplicate leaves the original order */
        CHECK(j_array_sort(s, dup) == JR_OK);
        CHECK(arr_is_ints(s, a, v, 5));
        /* clear the duplicate: original unaffected */
        j_array_clear(s, dup);
        CHECK(j_array_len(s, dup) == 0);
        CHECK(j_array_len(s, a) == 5);
    }
    /* original sorting does not affect the duplicate's list */
    {
        JValue dup;
        CHECK(call_b(s, "arr.duplicate", args, 1, &out) == JR_OK);
        dup = out;
        CHECK(j_array_sort(s, a) == JR_OK);
        CHECK(arr_is_ints(s, dup, v2, 5));
    }
    /* shallow: nested element references are shared */
    {
        JValue inner = j_array_new(s);
        JValue outer = j_array_new(s);
        JValue dup;
        JValue got;
        j_array_push(s, inner, j_value_int(1));
        j_array_push(s, outer, inner);
        j_array_push(s, outer, mk_str(s, "x"));
        args[0] = outer;
        CHECK(call_b(s, "arr.duplicate", args, 1, &out) == JR_OK);
        dup = out;
        got = j_array_get(s, dup, 0);
        CHECK(got.tag == JV_ARRAY && got.as.ptr == inner.as.ptr);
        j_array_push(s, got, j_value_int(2));
        CHECK(j_array_len(s, inner) == 2);
        CHECK(j_array_len(s, j_array_get(s, outer, 0)) == 2);
        CHECK(j_array_len(s, outer) == 2 && j_array_len(s, dup) == 2);
    }
    /* invalid receiver */
    args[0] = j_value_int(1);
    CHECK(call_b(s, "arr.duplicate", args, 1, &out) == JR_ERR_BAD_TAG);
    j_rt_free(s);
    printf("t7 array duplicate: OK\n");
}

/* ---- Dictionary: basics ------------------------------------------------- */

static void test_dict_basic(void) {
    JState* s = new_state();
    JValue d = j_dict_new(s);
    JValue out = j_value_null();
    JValue args[3];
    bool inserted = false;
    bool found = false;
    JValue k1 = mk_str(s, "a");
    JValue k2 = mk_str(s, "b");
    JValue k3 = mk_str(s, "c");
    args[0] = d;
    CHECK(call_b(s, "dict.size", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 0);
    CHECK(call_b(s, "dict.is_empty", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    args[1] = k1;
    CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    CHECK(call_b(s, "dict.erase", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    /* has / erase on a missing key do not insert anything */
    CHECK(j_dict_len(s, d) == 0);
    CHECK(call_b(s, "dict.clear", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(j_dict_len(s, d) == 0);
    /* put three keys; check size / is_empty / has */
    CHECK(j_dict_put(s, d, k1, j_value_int(1), &inserted) == JR_OK);
    CHECK(inserted);
    CHECK(j_dict_put(s, d, k2, j_value_int(2), &inserted) == JR_OK);
    CHECK(inserted);
    CHECK(j_dict_put(s, d, k3, j_value_int(3), &inserted) == JR_OK);
    CHECK(inserted);
    args[0] = d;
    CHECK(call_b(s, "dict.size", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 3);
    CHECK(call_b(s, "dict.is_empty", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    args[1] = mk_str(s, "b");
    CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    args[1] = mk_str(s, "zz");
    CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    CHECK(j_dict_len(s, d) == 3);
    /* erase existing returns true; remaining order preserved */
    args[1] = mk_str(s, "b");
    CHECK(call_b(s, "dict.erase", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(j_dict_len(s, d) == 2);
    {
        static const char* const kw[2] = {"a", "c"};
        JValue keys = j_dict_keys(s, d);
        JValue vals = j_dict_values(s, d);
        CHECK(arr_is_strs(s, keys, kw, 2));
        CHECK(j_array_get(s, vals, 0).as.i == 1);
        CHECK(j_array_get(s, vals, 1).as.i == 3);
    }
    /* erasing again returns false, no side effects */
    CHECK(call_b(s, "dict.erase", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    CHECK(j_dict_len(s, d) == 2);
    /* has does not trigger insertion */
    {
        bool before = false;
        JValue kz = mk_str(s, "zz");
        CHECK(j_dict_contains(s, d, kz, &before) == JR_OK);
        CHECK(before == false);
        CHECK(j_dict_len(s, d) == 2);
    }
    /* get / keys / values regression */
    args[0] = d;
    args[1] = mk_str(s, "a");
    args[2] = j_value_int(-1);
    CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    {
        JValue g;
        CHECK(j_dict_get(s, d, mk_str(s, "a"), &g, &found) == JR_OK);
        CHECK(found && int_is(s, g, 1));
        CHECK(j_dict_get(s, d, mk_str(s, "nope"), &g, &found) == JR_OK);
        CHECK(!found);
    }
    /* clear: len 0, is_empty, aliases see it, reinsertion order restarts */
    CHECK(call_b(s, "dict.clear", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(j_dict_len(s, d) == 0);
    CHECK(call_b(s, "dict.is_empty", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(j_dict_put(s, d, mk_str(s, "z"), j_value_int(9), &inserted) ==
          JR_OK);
    CHECK(inserted);
    {
        static const char* const kw[1] = {"z"};
        CHECK(arr_is_strs(s, j_dict_keys(s, d), kw, 1));
    }
    /* clear on an empty dict: no-op */
    {
        JValue e = j_dict_new(s);
        args[0] = e;
        CHECK(call_b(s, "dict.clear", args, 1, &out) == JR_OK);
        CHECK(j_dict_len(s, e) == 0);
    }
    /* invalid receiver tags for all seven methods */
    {
        JValue notdict = j_array_new(s);
        args[0] = notdict;
        args[1] = mk_str(s, "a");
        args[2] = j_value_int(1);
        CHECK(call_b(s, "dict.size", args, 1, &out) == JR_ERR_BAD_TAG);
        CHECK(call_b(s, "dict.is_empty", args, 1, &out) == JR_ERR_BAD_TAG);
        CHECK(call_b(s, "dict.has", args, 2, &out) == JR_ERR_BAD_TAG);
        CHECK(call_b(s, "dict.erase", args, 2, &out) == JR_ERR_BAD_TAG);
        CHECK(call_b(s, "dict.clear", args, 1, &out) == JR_ERR_BAD_TAG);
        CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_ERR_BAD_TAG);
        CHECK(call_b(s, "dict.duplicate", args, 1, &out) == JR_ERR_BAD_TAG);
    }
    j_rt_free(s);
    printf("t7 dictionary basics: OK\n");
}

/* ---- Dictionary: key channel (int family / int-vs-float / unhashable) --- */

static void test_dict_keys(void) {
    JState* s = new_state();
    JValue d = j_dict_new(s);
    JValue out = j_value_null();
    JValue args[3];
    bool inserted = false;
    /* int family: JV_INT(5) and a forced JV_BIGINT(5) are the same key */
    CHECK(j_dict_put(s, d, j_value_int(5), mk_str(s, "int5"), &inserted) ==
          JR_OK);
    CHECK(inserted);
    args[0] = d;
    args[1] = force_bigint_obj(s, 5);
    CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    args[1] = j_value_int(5);
    CHECK(call_b(s, "dict.erase", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(j_dict_len(s, d) == 0);
    CHECK(j_dict_put(s, d, force_bigint_obj(s, 5), mk_str(s, "big5"),
                     &inserted) == JR_OK);
    args[1] = j_value_int(5);
    CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(j_dict_len(s, d) == 1);
    /* int / float / bool keys are different key families */
    {
        JValue m = j_dict_new(s);
        CHECK(j_dict_put(s, m, j_value_int(1), mk_str(s, "i"), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, m, j_value_float(1.0), mk_str(s, "f"),
                         &inserted) == JR_OK);
        CHECK(j_dict_put(s, m, j_value_bool(true), mk_str(s, "b"),
                         &inserted) == JR_OK);
        CHECK(j_dict_put(s, m, mk_str(s, "1"), mk_str(s, "s"), &inserted) ==
              JR_OK);
        CHECK(j_dict_len(s, m) == 4);
        args[0] = m;
        args[1] = j_value_int(1);
        CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        args[1] = j_value_float(1.0);
        CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        args[1] = j_value_bool(true);
        CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        args[1] = mk_str(s, "1");
        CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        args[1] = j_value_int(2);
        CHECK(call_b(s, "dict.erase", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == false);
        /* erase int 1 leaves the float/bool/String entries */
        args[1] = j_value_int(1);
        CHECK(call_b(s, "dict.erase", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(j_dict_len(s, m) == 3);
        args[1] = j_value_float(1.0);
        CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
    }
    /* string keys by value, including the empty string */
    {
        JValue m = j_dict_new(s);
        CHECK(j_dict_put(s, m, mk_str(s, ""), j_value_int(7), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, m, mk_str(s, "x"), j_value_int(8), &inserted) ==
              JR_OK);
        args[0] = m;
        args[1] = mk_str(s, "");
        CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        args[1] = mk_str(s, "xy");
        CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
        CHECK(out.tag == JV_BOOL && out.as.b == false);
        CHECK(dict_str_is(s, m, "", 7));
    }
    /* NaN and container keys are unhashable at runtime: JR_ERR_UNHASHABLE */
    {
        JValue m = j_dict_new(s);
        CHECK(j_dict_put(s, m, mk_str(s, "k"), j_value_int(1), &inserted) ==
              JR_OK);
        args[0] = m;
        args[1] = j_value_float(NAN);
        CHECK(call_b(s, "dict.has", args, 2, &out) == JR_ERR_UNHASHABLE);
        CHECK(call_b(s, "dict.erase", args, 2, &out) == JR_ERR_UNHASHABLE);
        args[1] = j_array_new(s);
        CHECK(call_b(s, "dict.has", args, 2, &out) == JR_ERR_UNHASHABLE);
        CHECK(call_b(s, "dict.erase", args, 2, &out) == JR_ERR_UNHASHABLE);
        CHECK(j_dict_len(s, m) == 1);
    }
    j_rt_free(s);
    printf("t7 dictionary keys: OK\n");
}

/* ---- Dictionary: merge -------------------------------------------------- */

static void test_dict_merge(void) {
    JState* s = new_state();
    JValue out = j_value_null();
    JValue args[4];
    bool inserted = false;
    /* self = {"a":1, "b":2}; other = {"b":20, "c":3, "d":4} */
    JValue d = j_dict_new(s);
    JValue other = j_dict_new(s);
    CHECK(j_dict_put(s, d, mk_str(s, "a"), j_value_int(1), &inserted) ==
          JR_OK);
    CHECK(j_dict_put(s, d, mk_str(s, "b"), j_value_int(2), &inserted) ==
          JR_OK);
    CHECK(j_dict_put(s, other, mk_str(s, "b"), j_value_int(20), &inserted) ==
          JR_OK);
    CHECK(j_dict_put(s, other, mk_str(s, "c"), j_value_int(3), &inserted) ==
          JR_OK);
    CHECK(j_dict_put(s, other, mk_str(s, "d"), j_value_int(4), &inserted) ==
          JR_OK);
    /* overwrite=false (explicit): keep old b, append c, d in other's order */
    args[0] = d;
    args[1] = other;
    args[2] = j_value_bool(false);
    CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    {
        static const char* const kw[4] = {"a", "b", "c", "d"};
        CHECK(arr_is_strs(s, j_dict_keys(s, d), kw, 4));
        CHECK(dict_str_is(s, d, "a", 1));
        CHECK(dict_str_is(s, d, "b", 2));
        CHECK(dict_str_is(s, d, "c", 3));
        CHECK(dict_str_is(s, d, "d", 4));
        /* other unchanged */
        static const char* const ow[3] = {"b", "c", "d"};
        CHECK(arr_is_strs(s, j_dict_keys(s, other), ow, 3));
        CHECK(dict_str_is(s, other, "b", 20));
        CHECK(j_dict_len(s, other) == 3);
    }
    /* overwrite=true: b updated in place (position stays), new keys appended */
    {
        JValue o2 = j_dict_new(s);
        JValue m = j_dict_new(s);
        static const char* const kw[5] = {"x", "y", "a", "b", "c"};
        CHECK(j_dict_put(s, m, mk_str(s, "x"), j_value_int(1), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, m, mk_str(s, "y"), j_value_int(2), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, m, mk_str(s, "a"), j_value_int(3), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, o2, mk_str(s, "a"), j_value_int(30), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, o2, mk_str(s, "b"), j_value_int(31), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, o2, mk_str(s, "c"), j_value_int(32), &inserted) ==
              JR_OK);
        /* overwrite m["y"] as well to check in-place overwrite of a middle key */
        CHECK(j_dict_put(s, o2, mk_str(s, "y"), j_value_int(99), &inserted) ==
              JR_OK);
        args[0] = m;
        args[1] = o2;
        args[2] = j_value_bool(true);
        CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_OK);
        CHECK(arr_is_strs(s, j_dict_keys(s, m), kw, 5));
        CHECK(dict_str_is(s, m, "x", 1));
        CHECK(dict_str_is(s, m, "y", 99));
        CHECK(dict_str_is(s, m, "a", 30));
        CHECK(dict_str_is(s, m, "b", 31));
        CHECK(dict_str_is(s, m, "c", 32));
    }
    /* overwrite=false via the C helper (as the language default does):
     * existing keys keep old values */
    {
        JValue m = j_dict_new(s);
        JValue o2 = j_dict_new(s);
        CHECK(j_dict_put(s, m, mk_str(s, "a"), j_value_int(1), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, o2, mk_str(s, "a"), j_value_int(100), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, o2, mk_str(s, "b"), j_value_int(2), &inserted) ==
              JR_OK);
        CHECK(j_dict_merge(s, m, o2, false) == JR_OK);
        CHECK(dict_str_is(s, m, "a", 1));
        CHECK(dict_str_is(s, m, "b", 2));
    }
    /* empty other -> no-op; merging into empty self adds all in other order */
    {
        JValue empty = j_dict_new(s);
        static const char* const kw[4] = {"a", "b", "c", "d"};
        size_t before = j_dict_len(s, d);
        CHECK(j_dict_merge(s, d, empty, true) == JR_OK);
        CHECK(j_dict_len(s, d) == before);
        {
            JValue e2 = j_dict_new(s);
            args[0] = e2;
            args[1] = other;
            args[2] = j_value_bool(false);
            CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_OK);
            {
                static const char* const ow[3] = {"b", "c", "d"};
                CHECK(arr_is_strs(s, j_dict_keys(s, e2), ow, 3));
                CHECK(dict_str_is(s, e2, "b", 20));
            }
            (void)kw;
        }
    }
    /* self-merge: both overwrite modes are safe no-ops on the entry set */
    {
        JValue m = j_dict_new(s);
        static const char* const kw[3] = {"a", "b", "c"};
        CHECK(j_dict_put(s, m, mk_str(s, "a"), j_value_int(1), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, m, mk_str(s, "b"), j_value_int(2), &inserted) ==
              JR_OK);
        CHECK(j_dict_put(s, m, mk_str(s, "c"), j_value_int(3), &inserted) ==
              JR_OK);
        CHECK(j_dict_merge(s, m, m, false) == JR_OK);
        CHECK(arr_is_strs(s, j_dict_keys(s, m), kw, 3));
        CHECK(dict_str_is(s, m, "a", 1));
        CHECK(dict_str_is(s, m, "b", 2));
        CHECK(dict_str_is(s, m, "c", 3));
        CHECK(j_dict_merge(s, m, m, true) == JR_OK);
        CHECK(arr_is_strs(s, j_dict_keys(s, m), kw, 3));
        CHECK(dict_str_is(s, m, "a", 1));
        CHECK(dict_str_is(s, m, "b", 2));
        CHECK(dict_str_is(s, m, "c", 3));
        CHECK(j_dict_len(s, m) == 3);
    }
    /* keys equal through the int family across representations */
    {
        JValue m = j_dict_new(s);
        JValue o2 = j_dict_new(s);
        j_dict_put(s, m, force_bigint_obj(s, 5), j_value_int(1), NULL);
        j_dict_put(s, o2, j_value_int(5), j_value_int(2), NULL);
        j_dict_put(s, o2, j_value_int(6), j_value_int(3), NULL);
        CHECK(j_dict_merge(s, m, o2, true) == JR_OK);
        CHECK(j_dict_len(s, m) == 2);
        {
            JValue v;
            bool f = false;
            CHECK(j_dict_get(s, m, j_value_int(5), &v, &f) == JR_OK);
            CHECK(f && int_is(s, v, 2));
            CHECK(j_dict_get(s, m, j_value_int(6), &v, &f) == JR_OK);
            CHECK(f && int_is(s, v, 3));
        }
    }
    /* shallow: merged values keep their identity (Array value shared) */
    {
        JValue m = j_dict_new(s);
        JValue o2 = j_dict_new(s);
        JValue inner = j_array_new(s);
        JValue got;
        bool f = false;
        j_array_push(s, inner, j_value_int(1));
        CHECK(j_dict_put(s, o2, mk_str(s, "k"), inner, &inserted) == JR_OK);
        CHECK(j_dict_merge(s, m, o2, true) == JR_OK);
        CHECK(j_dict_get(s, m, mk_str(s, "k"), &got, &f) == JR_OK);
        CHECK(f && got.tag == JV_ARRAY && got.as.ptr == inner.as.ptr);
    }
    /* errors: other wrong type / overwrite wrong type / invalid self */
    {
        args[0] = d;
        args[1] = j_value_int(1);
        args[2] = j_value_bool(false);
        CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_ERR_BAD_TAG);
        args[1] = j_array_new(s);
        CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_ERR_BAD_TAG);
        args[1] = other;
        args[2] = j_value_int(1);
        CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_ERR_BAD_TAG);
        args[2] = j_value_null();
        CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_ERR_BAD_TAG);
        args[0] = j_value_int(1);
        args[1] = other;
        args[2] = j_value_bool(false);
        CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_ERR_BAD_TAG);
        /* d unchanged by the failed calls */
        CHECK(j_dict_len(s, d) == 4);
        CHECK(dict_str_is(s, d, "b", 2));
    }
    /* merging a dict that contains an unhashable key is impossible through
     * the normal insertion API; an identity merge with an assigned hash
     * simply succeeds. */
    j_rt_free(s);
    printf("t7 dictionary merge: OK\n");
}

/* ---- Dictionary: duplicate ---------------------------------------------- */

static void test_dict_duplicate(void) {
    JState* s = new_state();
    JValue d = j_dict_new(s);
    JValue out = j_value_null();
    JValue args[2];
    bool inserted = false;
    bool f = false;
    JValue inner = j_array_new(s);
    CHECK(j_dict_put(s, d, mk_str(s, "b"), j_value_int(2), &inserted) ==
          JR_OK);
    CHECK(j_dict_put(s, d, mk_str(s, "a"), j_value_int(1), &inserted) ==
          JR_OK);
    CHECK(j_dict_put(s, d, mk_str(s, "c"), inner, &inserted) == JR_OK);
    j_array_push(s, inner, j_value_int(9));
    args[0] = d;
    CHECK(call_b(s, "dict.duplicate", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_DICT && out.as.ptr != NULL && out.as.ptr != d.as.ptr);
    {
        JValue dup = out;
        static const char* const kw[3] = {"b", "a", "c"};
        CHECK(arr_is_strs(s, j_dict_keys(s, dup), kw, 3));
        CHECK(dict_str_is(s, dup, "b", 2));
        CHECK(dict_str_is(s, dup, "a", 1));
        /* independent modifications */
        CHECK(j_dict_put(s, dup, mk_str(s, "d"), j_value_int(4), &inserted) ==
              JR_OK);
        CHECK(j_dict_remove(s, dup, mk_str(s, "a"), &f) == JR_OK);
        CHECK(f);
        CHECK(j_dict_len(s, d) == 3);
        CHECK(dict_has_str(s, d, "d") == false);
        j_dict_clear(s, dup);
        CHECK(j_dict_len(s, dup) == 0);
        CHECK(j_dict_len(s, d) == 3);
        CHECK(dict_str_is(s, d, "a", 1));
        CHECK(dict_str_is(s, d, "b", 2));
    }
    /* shallow: the Array value is the same object in the duplicate */
    {
        JValue dup;
        JValue got;
        CHECK(call_b(s, "dict.duplicate", args, 1, &out) == JR_OK);
        dup = out;
        CHECK(j_dict_get(s, dup, mk_str(s, "c"), &got, &f) == JR_OK);
        CHECK(f && got.tag == JV_ARRAY && got.as.ptr == inner.as.ptr);
        j_array_push(s, got, j_value_int(10));
        CHECK(j_array_len(s, inner) == 2);
        /* clearing the original does not affect the duplicate list */
        j_dict_clear(s, d);
        CHECK(j_dict_len(s, dup) == 3);
    }
    /* empty duplicate: fresh independent object */
    {
        JValue e = j_dict_new(s);
        JValue e2;
        args[0] = e;
        CHECK(call_b(s, "dict.duplicate", args, 1, &out) == JR_OK);
        e2 = out;
        CHECK(e2.tag == JV_DICT && e2.as.ptr != e.as.ptr);
        CHECK(j_dict_len(s, e2) == 0);
        CHECK(j_dict_put(s, e2, mk_str(s, "k"), j_value_int(1), &inserted) ==
              JR_OK);
        CHECK(j_dict_len(s, e) == 0);
    }
    /* invalid receiver */
    args[0] = j_value_int(1);
    CHECK(call_b(s, "dict.duplicate", args, 1, &out) == JR_ERR_BAD_TAG);
    j_rt_free(s);
    printf("t7 dictionary duplicate: OK\n");
}

/* ---- host arity / wrong receiver tag ------------------------------------ */

static void test_arity_and_tags(void) {
    JState* s = new_state();
    JValue a = j_array_new(s);
    JValue d = j_dict_new(s);
    JValue out = j_value_null();
    JValue args[4];
    JValue not = mk_str(s, "nope");
    int i;
    static const struct {
        const char* name;
        int good; /* required arity */
    } n[19] = {
        {"arr.size", 1},        {"arr.is_empty", 1},
        {"arr.insert", 3},      {"arr.erase", 2},
        {"arr.pop_at", 2},      {"arr.clear", 1},
        {"arr.has", 2},         {"arr.find", 2},
        {"arr.slice", 3},       {"arr.reverse", 1},
        {"arr.sort", 1},        {"arr.duplicate", 1},
        {"dict.size", 1},       {"dict.is_empty", 1},
        {"dict.has", 2},        {"dict.erase", 2},
        {"dict.clear", 1},      {"dict.merge", 3},
        {"dict.duplicate", 1}
    };
    args[0] = a;
    args[1] = j_value_int(0);
    args[2] = j_value_int(0);
    args[3] = j_value_bool(false);
    for (i = 0; i < 19; ++i) {
        /* one fewer than the declared arity: JR_ERR_ARITY, nothing written */
        out = j_value_int(12345);
        CHECK(call_b(s, n[i].name, args, (size_t)(n[i].good - 1), &out) ==
              JR_ERR_ARITY);
        CHECK(out.tag == JV_INT && out.as.i == 12345);
        CHECK(call_b(s, n[i].name, args, (size_t)(n[i].good + 1), &out) ==
              JR_ERR_ARITY);
    }
    /* wrong receiver tag for the wrong-family rows */
    for (i = 0; i < 19; ++i) {
        JValue recv;
        if (n[i].name[0] == 'a' && n[i].name[1] == 'r' &&
            n[i].name[2] == 'r') {
            recv = d; /* arr.* called with a Dictionary */
        } else {
            recv = a; /* dict.* called with an Array */
        }
        if (strcmp(n[i].name, "dict.merge") == 0) {
            args[0] = recv;
            args[1] = d;
            args[2] = j_value_bool(false);
            CHECK(call_b(s, n[i].name, args, 3, &out) == JR_ERR_BAD_TAG);
            continue;
        }
        args[0] = recv;
        args[1] = j_value_int(0);
        args[2] = j_value_int(0);
        args[3] = j_value_bool(false);
        if (strcmp(n[i].name, "arr.insert") == 0) {
            args[2] = j_value_int(0);
            CHECK(call_b(s, n[i].name, args, 3, &out) == JR_ERR_BAD_TAG);
            continue;
        }
        if (strcmp(n[i].name, "arr.slice") == 0) {
            args[1] = j_value_int(0);
            args[2] = j_value_int(0);
            CHECK(call_b(s, n[i].name, args, 3, &out) == JR_ERR_BAD_TAG);
            continue;
        }
        if (strcmp(n[i].name, "arr.pop_at") == 0 ||
            strcmp(n[i].name, "arr.has") == 0 ||
            strcmp(n[i].name, "arr.find") == 0 ||
            strcmp(n[i].name, "arr.erase") == 0 ||
            strcmp(n[i].name, "dict.has") == 0 ||
            strcmp(n[i].name, "dict.erase") == 0) {
            args[1] = j_value_int(0);
            CHECK(call_b(s, n[i].name, args, 2, &out) == JR_ERR_BAD_TAG);
            continue;
        }
        CHECK(call_b(s, n[i].name, args, 1, &out) == JR_ERR_BAD_TAG);
    }
    (void)not;
    (void)d;
    j_rt_free(s);
    printf("t7 arity and receiver tags: OK\n");
}

/* ---- GC stress: all methods with String/BigInt/container elements -------- */

static void test_gc_stress(void) {
    static const char* const allnames[19] = {
        "arr.size", "arr.is_empty", "arr.insert", "arr.erase",
        "arr.pop_at", "arr.clear", "arr.has", "arr.find",
        "arr.slice", "arr.reverse", "arr.sort", "arr.duplicate",
        "dict.size", "dict.is_empty", "dict.has", "dict.erase",
        "dict.clear", "dict.merge", "dict.duplicate"
    };
    JState* s = new_state();
    size_t mark = j_root_mark(s);
    JValue out = j_value_null();
    JValue args[4];
    JValue arr = j_value_null();
    JValue arr2 = j_value_null();
    JValue dict = j_value_null();
    JValue dict2 = j_value_null();
    JValue dup = j_value_null();
    JValue probe = j_value_null();
    JValue tmp = j_value_null();
    JValue sl = j_value_null();
    JValue got = j_value_null();
    int i;
    /* Bind all 19 names BEFORE enabling stress: the first binding lazily
     * allocates a name String + JFunction, and that allocation must not
     * collect an unrooted C temporary probe. */
    for (i = 0; i < 19; ++i) {
        JValue h = j_host_builtin(s, allnames[i], strlen(allnames[i]));
        CHECK(h.tag == JV_FUNCTION);
    }
    j_root_push(s, &out);
    j_root_push(s, &arr);
    j_root_push(s, &arr2);
    j_root_push(s, &dict);
    j_root_push(s, &dict2);
    j_root_push(s, &dup);
    j_root_push(s, &probe);
    j_root_push(s, &tmp);
    j_root_push(s, &sl);
    j_root_push(s, &got);
    j_gc_set_stress(s, true);

    /* arr: 24 fresh Strings pushed one by one.  Every string allocation
     * triggers a stress collection; arr/probe are rooted. */
    arr = j_array_new(s);
    for (i = 0; i < 24; ++i) {
        char buf[32];
        snprintf(buf, sizeof buf, "s%02d", (i * 7) % 24);
        CHECK(j_string_new(s, buf, strlen(buf), &probe) == JR_OK);
        j_array_push(s, arr, probe);
    }
    CHECK(j_array_len(s, arr) == 24);
    /* size / is_empty / has / find */
    args[0] = arr;
    CHECK(call_b(s, "arr.size", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 24);
    CHECK(call_b(s, "arr.is_empty", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    probe = mk_str(s, "s00");
    args[1] = probe;
    CHECK(call_b(s, "arr.find", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 0);
    probe = mk_str(s, "s23");
    args[1] = probe;
    CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    /* sort strings (permutation: 00,01,...) */
    args[0] = arr;
    CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
    for (i = 0; i < 24; ++i) {
        char buf[32];
        snprintf(buf, sizeof buf, "s%02d", i);
        CHECK(str_is(s, j_array_get(s, arr, (size_t)i), buf));
    }
    /* insert a fresh String at the front, erase it, reverse, slice, dup */
    args[0] = arr;
    args[1] = j_value_int(0);
    probe = mk_str(s, "zz-fresh");
    args[2] = probe;
    CHECK(call_b(s, "arr.insert", args, 3, &out) == JR_OK);
    CHECK(j_array_len(s, arr) == 25);
    CHECK(str_is(s, j_array_get(s, arr, 0), "zz-fresh"));
    args[1] = probe;
    CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
    CHECK(j_array_len(s, arr) == 24);
    CHECK(str_is(s, j_array_get(s, arr, 0), "s00"));
    args[0] = arr;
    CHECK(call_b(s, "arr.reverse", args, 1, &out) == JR_OK);
    CHECK(str_is(s, j_array_get(s, arr, 0), "s23"));
    CHECK(call_b(s, "arr.reverse", args, 1, &out) == JR_OK);
    CHECK(str_is(s, j_array_get(s, arr, 0), "s00"));
    args[1] = j_value_int(3);
    args[2] = j_value_int(10);
    CHECK(call_b(s, "arr.slice", args, 3, &out) == JR_OK);
    sl = out;
    CHECK(j_array_len(s, sl) == 7);
    for (i = 0; i < 7; ++i) {
        char buf[32];
        snprintf(buf, sizeof buf, "s%02d", i + 3);
        CHECK(str_is(s, j_array_get(s, sl, (size_t)i), buf));
    }
    args[0] = arr;
    CHECK(call_b(s, "arr.duplicate", args, 1, &out) == JR_OK);
    dup = out;
    CHECK(j_array_len(s, dup) == 24);
    args[0] = dup;
    args[1] = j_value_int(0);
    CHECK(call_b(s, "arr.pop_at", args, 2, &out) == JR_OK);
    CHECK(str_is(s, out, "s00"));
    CHECK(j_array_len(s, arr) == 24);
    CHECK(j_array_len(s, dup) == 23);
    CHECK(call_b(s, "arr.clear", args, 1, &out) == JR_OK);
    CHECK(j_array_len(s, dup) == 0);
    CHECK(j_array_len(s, arr) == 24);

    /* arr2: BigInt objects (some beyond i64) and the int fast-path values. */
    arr2 = j_array_new(s);
    for (i = 0; i < 12; ++i) {
        if (i % 2 == 0) {
            probe = mk_big(s, "100000000000000000000000000");
            tmp = j_bigint_add(s, probe, j_value_int(i));
        } else {
            tmp = j_value_int(i - 6);
        }
        j_array_push(s, arr2, tmp);
    }
    args[0] = arr2;
    CHECK(call_b(s, "arr.sort", args, 1, &out) == JR_OK);
    CHECK(j_array_len(s, arr2) == 12);
    for (i = 1; i < 12; ++i) {
        if (j_array_get(s, arr2, (size_t)i - 1).tag == JV_BIGINT &&
            j_array_get(s, arr2, (size_t)i).tag == JV_BIGINT) {
            CHECK(j_bigint_cmp(s, j_array_get(s, arr2, (size_t)i - 1),
                               j_array_get(s, arr2, (size_t)i)) <= 0);
        }
    }
    /* find / erase a BigInt value under stress */
    args[0] = arr2;
    probe = mk_big(s, "100000000000000000000000000");
    tmp = j_bigint_add(s, probe, j_value_int(2));
    args[1] = tmp;
    CHECK(call_b(s, "arr.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(call_b(s, "arr.erase", args, 2, &out) == JR_OK);
    CHECK(j_array_len(s, arr2) == 11);
    j_gc_collect(s);

    /* dict: fresh String keys -> nested Array values (all GC objects). */
    dict = j_dict_new(s);
    for (i = 0; i < 12; ++i) {
        char kbuf[32];
        snprintf(kbuf, sizeof kbuf, "k%02d", i);
        CHECK(j_string_new(s, kbuf, strlen(kbuf), &probe) == JR_OK);
        tmp = j_array_new(s);
        got = mk_big(s, "123456789012345678901234567890");
        j_array_push(s, tmp, got);
        j_array_push(s, tmp, j_value_int(i));
        CHECK(j_dict_put(s, dict, probe, tmp, NULL) == JR_OK);
    }
    CHECK(j_dict_len(s, dict) == 12);
    args[0] = dict;
    CHECK(call_b(s, "dict.size", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_INT && out.as.i == 12);
    CHECK(call_b(s, "dict.is_empty", args, 1, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == false);
    probe = mk_str(s, "k05");
    args[1] = probe;
    CHECK(call_b(s, "dict.has", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    dict2 = j_dict_new(s);
    for (i = 0; i < 6; ++i) {
        char kbuf[32];
        snprintf(kbuf, sizeof kbuf, "m%02d", i);
        CHECK(j_string_new(s, kbuf, strlen(kbuf), &probe) == JR_OK);
        tmp = j_array_new(s);
        j_array_push(s, tmp, j_value_int(1000 + i));
        CHECK(j_dict_put(s, dict2, probe, tmp, NULL) == JR_OK);
    }
    args[0] = dict;
    args[1] = dict2;
    args[2] = j_value_bool(false);
    CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_OK);
    CHECK(j_dict_len(s, dict) == 18);
    args[2] = j_value_bool(true);
    CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_OK);
    CHECK(j_dict_len(s, dict) == 18);
    /* duplicate under stress, then erase / clear the duplicate */
    args[0] = dict;
    CHECK(call_b(s, "dict.duplicate", args, 1, &out) == JR_OK);
    dup = out;
    CHECK(j_dict_len(s, dup) == 18);
    args[0] = dup;
    probe = mk_str(s, "k03");
    args[1] = probe;
    CHECK(call_b(s, "dict.erase", args, 2, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
    CHECK(j_dict_len(s, dup) == 17);
    CHECK(j_dict_len(s, dict) == 18);
    CHECK(call_b(s, "dict.clear", args, 1, &out) == JR_OK);
    CHECK(j_dict_len(s, dup) == 0);
    CHECK(j_dict_len(s, dict) == 18);
    /* self merge under stress */
    args[0] = dict;
    args[1] = dict;
    args[2] = j_value_bool(true);
    CHECK(call_b(s, "dict.merge", args, 3, &out) == JR_OK);
    CHECK(j_dict_len(s, dict) == 18);

    /* force several more collections and re-verify a value is intact */
    j_gc_collect(s);
    {
        bool f = false;
        probe = mk_str(s, "k00");
        CHECK(j_dict_get(s, dict, probe, &got, &f) == JR_OK);
        CHECK(f && got.tag == JV_ARRAY && j_array_len(s, got) == 2);
        CHECK(j_array_get(s, got, 1).tag == JV_INT &&
              j_array_get(s, got, 1).as.i == 0);
    }
    j_gc_collect(s);

    j_gc_set_stress(s, false);
    j_root_restore(s, mark);
    j_rt_free(s);
    printf("t7 GC stress: OK\n");
}

/* ---- direct helper API checks ------------------------------------------- */

static void test_helper_api(void) {
    JState* s = new_state();
    JValue a = j_array_new(s);
    JValue out = j_value_null();
    JValue idx = j_value_null();
    bool removed = false;
    CHECK(j_array_len(s, a) == 0);
    CHECK(j_array_insert(s, a, j_value_int(0), j_value_int(7)) == JR_OK);
    CHECK(j_array_insert(s, a, j_value_int(1), j_value_int(8)) == JR_OK);
    CHECK(j_array_insert(s, a, j_value_int(2), j_value_int(9)) == JR_OK);
    CHECK(j_array_find(s, a, j_value_int(8), &idx) == JR_OK);
    CHECK(idx.tag == JV_INT && idx.as.i == 1);
    CHECK(j_array_find(s, a, j_value_int(99), &idx) == JR_OK);
    CHECK(idx.tag == JV_INT && idx.as.i == -1);
    CHECK(j_array_pop_at(s, a, j_value_int(1), &out) == JR_OK);
    CHECK(int_is(s, out, 8));
    CHECK(j_array_erase(s, a, j_value_int(7), &removed) == JR_OK);
    CHECK(removed);
    CHECK(j_array_len(s, a) == 1);
    CHECK(int_is(s, j_array_get(s, a, 0), 9));
    CHECK(j_array_reverse(s, a) == JR_OK);
    CHECK(j_array_sort(s, a) == JR_OK);
    CHECK(j_array_pop_at(s, a, j_value_int(5), &out) == JR_ERR_RANGE);
    CHECK(j_array_pop_at(s, a, j_value_int(-5), &out) == JR_ERR_RANGE);
    CHECK(j_array_pop_at(s, a, j_value_int(0), &out) == JR_OK);
    CHECK(int_is(s, out, 9));
    CHECK(j_array_len(s, a) == 0);
    /* invalid helper receiver tags are recoverable errors */
    CHECK(j_array_insert(s, j_value_int(1), j_value_int(0), j_value_int(0)) ==
          JR_ERR_BAD_TAG);
    CHECK(j_array_erase(s, j_value_int(1), j_value_int(0), &removed) ==
          JR_ERR_BAD_TAG);
    CHECK(j_array_pop_at(s, j_value_int(1), j_value_int(0), &out) ==
          JR_ERR_BAD_TAG);
    CHECK(j_array_find(s, j_value_int(1), j_value_int(0), &idx) ==
          JR_ERR_BAD_TAG);
    CHECK(j_array_slice(s, j_value_int(1), j_value_int(0), j_value_int(0),
                        &out) == JR_ERR_BAD_TAG);
    CHECK(j_array_reverse(s, j_value_int(1)) == JR_ERR_BAD_TAG);
    CHECK(j_array_sort(s, j_value_int(1)) == JR_ERR_BAD_TAG);
    /* dict clone: fresh object with same inserted order; source untouched */
    {
        JValue d = j_dict_new(s);
        JValue c;
        CHECK(j_dict_put(s, d, mk_str(s, "b"), j_value_int(2), NULL) ==
              JR_OK);
        CHECK(j_dict_put(s, d, mk_str(s, "a"), j_value_int(1), NULL) ==
              JR_OK);
        c = j_dict_clone(s, d);
        CHECK(c.tag == JV_DICT && c.as.ptr != d.as.ptr);
        {
            static const char* const kw[2] = {"b", "a"};
            CHECK(arr_is_strs(s, j_dict_keys(s, c), kw, 2));
            CHECK(arr_is_strs(s, j_dict_keys(s, d), kw, 2));
        }
        CHECK(j_dict_remove(s, c, mk_str(s, "b"), &removed) == JR_OK);
        CHECK(removed);
        CHECK(j_dict_len(s, d) == 2 && j_dict_len(s, c) == 1);
    }
    j_rt_free(s);
    printf("t7 helper API: OK\n");
}

int main(void) {
    test_registry();
    test_array_empty_basics();
    test_array_size_has_find();
    test_array_insert();
    test_array_erase();
    test_array_pop_at();
    test_array_clear();
    test_array_slice();
    test_array_reverse();
    test_array_sort_int();
    test_array_sort_float();
    test_array_sort_string_bool();
    test_array_duplicate();
    test_dict_basic();
    test_dict_keys();
    test_dict_merge();
    test_dict_duplicate();
    test_arity_and_tags();
    test_gc_stress();
    test_helper_api();

    if (g_fail != 0) {
        fprintf(stderr, "test_collection_methods: %d/%d checks FAILED\n",
                g_fail, g_checks);
        return 1;
    }
    printf("test_collection_methods: all %d checks passed\n", g_checks);
    return 0;
}
