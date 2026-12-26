/* Runtime Foundations std.json 鈥?C-layer white-box tests for the twelve
 * append-only host rows ids 101..112 (json.parse .. json.as_object),
 * contract docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md section 3:
 *
 *   - registry anchors (append-only rows, counts 114/9/123 (t2 originally 112/9/121), ABI 1,
 *     J_HOST_CAP_JSON == 1u<<9, frozen J_JSON_* limits)
 *   - parse value model (object/array/string/int/float/bool/null, nesting,
 *     kind, accessors, same-reference as_array/as_object)
 *   - is_valid == parse acceptance over a shared corpus
 *   - syntax errors -> HostBadArg "json.parse: bad-arg"; limits ->
 *     HostRange "json.parse: range" (depth 129, 10001-digit ints,
 *     65537-byte number tokens, >16 MiB input, float overflow)
 *   - stringify / stringify_pretty exact bytes (escapes, numbers, key
 *     order, empty containers, the contract 3.6.6 pretty example), indent
 *     domain 1..8, output cap, NaN/Inf rejection
 *   - unserializable values (Set/Tuple/class instance/bytecode fn, dict
 *     with non-String keys), cycles (ring priority over depth), DAG
 *     sharing allowed
 *   - repeated keys (last value wins, first position kept), escaped-key
 *     equivalence ("\u0061" == "a"), key order preservation
 *   - typed accessors' exact failure channels and *out discipline
 *   - GC stress over success and failure paths, two-JState isolation
 *
 * Style follows test_signal.c: CHECK exits 1 on the first failure; main
 * returns 0 when every group passes.  Non-stress groups run with the
 * automatic GC disabled (unrooted temporaries by design, like
 * test_host_builtins.c); the stress group re-checks full rooting. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "host_builtins.h"

/* ---- compile-time anchors (append-only std.json batch) ---- */

_Static_assert(J_HOST_ABI_VERSION == 1u, "host ABI version stays 1");
_Static_assert(J_HOST_BUILTIN_COUNT == 148u,
               "Runtime Foundations: 100 frozen rows + 12 json + 2 std.process"
               " rows + 9 std.path rows + 6 std.fs rows + 10 std.log rows"
               " + 9 std.random rows");
_Static_assert(J_HOST_CLASS_COUNT == 9u, "no new Host class");
_Static_assert(J_HOST_REGISTRY_SLOTS == 157u, "148 builtins + 9 classes");
_Static_assert(J_HOST_CAP_JSON == (1u << 9), "J_HOST_CAP_JSON bit");
_Static_assert(J_HOST_CAP_SIGNAL == (1u << 8), "earlier cap bit unchanged");
_Static_assert(J_JSON_MAX_INPUT_BYTES == ((size_t)1 << 24),
               "16 MiB input cap");
_Static_assert(J_JSON_MAX_OUTPUT_BYTES == ((size_t)1 << 26),
               "64 MiB output cap");
_Static_assert(J_JSON_MAX_DEPTH == 128, "depth cap 128");
_Static_assert(J_JSON_MAX_INT_DIGITS == 10000, "int digit cap 10000");
_Static_assert(J_JSON_MAX_NUMBER_BYTES == 65536, "number token cap 65536");
_Static_assert(JV_RANGE == 15 && OBJ_RANGE == 17, "no new JTag/JObjKind");
_Static_assert(JO_BIND_METHOD == 0x4E, "no new opcode");

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!!!(cond)) {                                                     \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,         \
                    __LINE__, #cond);                                        \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

static int g_checks = 0;
#define OK(cond)                                                             \
    do {                                                                     \
        CHECK(cond);                                                         \
        g_checks++;                                                          \
    } while (0)

/* ---- state / value helpers ---- */

static JState* new_core_state(bool auto_gc) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_gc_set_auto(s, auto_gc);
    return s;
}

static JValue js(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue jsn(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static JValue jfn(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

static JResult call1(JState* s, const char* name, JValue a, JValue* out) {
    JValue args[1];
    JValue fn = jfn(s, name);
    args[0] = a;
    return j_function_call(s, fn, args, 1, out);
}

static JResult call2(JState* s, const char* name, JValue a, JValue b,
                     JValue* out) {
    JValue args[2];
    JValue fn = jfn(s, name);
    args[0] = a;
    args[1] = b;
    return j_function_call(s, fn, args, 2, out);
}

/* Compact text of a value through json.stringify (roots the input). */
static char* to_json(JState* s, JValue v) {
    size_t mark = j_root_mark(s);
    JValue out = j_value_null();
    char* text;
    j_root_push(s, &v);
    CHECK(call1(s, "json.stringify", v, &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    text = (char*)malloc(j_string_len(s, out) + 1);
    CHECK(text != NULL);
    memcpy(text, j_string_data(s, out), j_string_len(s, out));
    text[j_string_len(s, out)] = '\0';
    j_root_restore(s, mark);
    return text;
}

static JValue parse_ok(JState* s, const char* text) {
    size_t mark = j_root_mark(s);
    JValue t = js(s, text);
    JValue out = j_value_null();
    JResult rc;
    j_root_push(s, &t);
    rc = call1(s, "json.parse", t, &out);
    j_root_restore(s, mark);
    CHECK(rc == JR_OK);
    return out;
}

/* Two-argument throws helper (json.stringify_pretty). */
static bool throws_as2(JState* s, const char* name, JValue a, JValue b,
                       const char* cls_name, const char* msg) {
    JValue args[2];
    JValue fn = jfn(s, name);
    JValue out = j_value_float(-12345.0);
    JResult rc;
    args[0] = a;
    args[1] = b;
    rc = j_function_call(s, fn, args, 2, &out);
    if (rc != JR_ERR_THROWN) return false;
    CHECK(j_value_is_throwable(out));
    {
        JValue cls = j_throwable_class(s, out);
        JValue cn = j_class_name(s, cls);
        if (j_string_len(s, cn) != strlen(cls_name) ||
            memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) != 0) {
            return false;
        }
    }
    {
        JValue m = j_throwable_message(s, out);
        if (j_string_len(s, m) != strlen(msg) ||
            memcmp(j_string_data(s, m), msg, strlen(msg)) != 0) {
            return false;
        }
    }
    g_checks++;
    return true;
}

/* true when calling `name` with one argument produces JR_ERR_THROWN with
 * exactly class `cls_name` and message `msg`. */
static bool throws_as(JState* s, const char* name, JValue arg,
                      const char* cls_name, const char* msg) {
    size_t mark = j_root_mark(s);
    JValue out = j_value_float(-12345.0);
    JResult rc;
    JValue cls;
    JValue cn;
    JValue m;
    bool ok = true;
    j_root_push(s, &arg);
    rc = call1(s, name, arg, &out);
    if (rc != JR_ERR_THROWN) {
        j_root_restore(s, mark);
        return false;
    }
    CHECK(j_value_is_throwable(out));
    cls = j_throwable_class(s, out);
    j_root_push(s, &cls);
    cn = j_class_name(s, cls);
    if (j_string_len(s, cn) != strlen(cls_name) ||
        memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) != 0) {
        ok = false;
    }
    m = j_throwable_message(s, out);
    if (ok &&
        (j_string_len(s, m) != strlen(msg) ||
         memcmp(j_string_data(s, m), msg, strlen(msg)) != 0)) {
        ok = false;
    }
    j_root_restore(s, mark);
    if (ok) g_checks++;
    return ok;
}

/* ---- group 1: registry anchors ---- */

static void test_registry_anchors(void) {
    static const struct {
        const char* name;
        uint32_t id;
        size_t arity;
        uint32_t caps;
    } want[14] = {
        {"json.parse", 101u, 1u, J_HOST_CAP_JSON},
        {"json.is_valid", 102u, 1u, J_HOST_CAP_JSON},
        {"json.stringify", 103u, 1u, J_HOST_CAP_JSON},
        {"json.stringify_pretty", 104u, 2u, J_HOST_CAP_JSON},
        {"json.kind", 105u, 1u, J_HOST_CAP_JSON},
        {"json.is_null", 106u, 1u, J_HOST_CAP_JSON},
        {"json.as_bool", 107u, 1u, J_HOST_CAP_JSON},
        {"json.as_int", 108u, 1u, J_HOST_CAP_JSON},
        {"json.as_float", 109u, 1u, J_HOST_CAP_JSON},
        {"json.as_string", 110u, 1u, J_HOST_CAP_JSON},
        {"json.as_array", 111u, 1u, J_HOST_CAP_JSON},
        {"json.as_object", 112u, 1u, J_HOST_CAP_JSON},
        /* Runtime Foundations std.process: append-only rows 113..114. */
        {"proc.run", 113u, 5u, J_HOST_CAP_PROC},
        {"proc.run_bytes", 114u, 5u, J_HOST_CAP_PROC}
    };
    JState* s = new_core_state(false);
    size_t i;
    /* the frozen prefix keeps ids 1..100 (spot anchors across batches) */
    CHECK(j_host_core_table[0].id == 1u);
    CHECK(strcmp(j_host_core_table[0].name, "fs.read_text") == 0);
    CHECK(j_host_core_table[99].id == 100u);
    CHECK(strcmp(j_host_core_table[99].name, "signal.snapshot") == 0);
    CHECK(j_host_core_table[99].caps == J_HOST_CAP_SIGNAL);
    /* the append-only rows, in frozen order (12 json + 2 std.process) */
    for (i = 0; i < 14; ++i) {
        const JHostBuiltinDesc* d = &j_host_core_table[100u + i];
        CHECK(d->id == want[i].id);
        CHECK(strcmp(d->name, want[i].name) == 0);
        CHECK(d->arity == want[i].arity);
        CHECK(d->variadic == false);
        CHECK(d->caps == want[i].caps);
        CHECK(jfn(s, want[i].name).tag == JV_FUNCTION);
        CHECK(j_function_arity(s, jfn(s, want[i].name)) == want[i].arity);
        CHECK(!j_function_is_variadic(s, jfn(s, want[i].name)));
    }
    j_rt_free(s);
    printf("rtf_json registry anchors: OK\n");
}

/* ---- group 2: kind corpus ---- */

static void expect_kind(JState* s, JValue v, const char* want) {
    size_t mark = j_root_mark(s);
    JValue out = j_value_null();
    j_root_push(s, &v);
    CHECK(call1(s, "json.kind", v, &out) == JR_OK);
    CHECK(out.tag == JV_STRING);
    CHECK(j_string_len(s, out) == strlen(want));
    CHECK(memcmp(j_string_data(s, out), want, strlen(want)) == 0);
    j_root_restore(s, mark);
    g_checks++;
}

static void test_value_model(void) {
    JState* s = new_core_state(false);
    size_t mark = j_root_mark(s);
    JValue root = parse_ok(s,
        "{\"name\":\"Ada\",\"tags\":[\"x\",\"y\",2.5,true,null],"
        "\"meta\":{\"age\":36,\"active\":false,\"none\":null},"
        "\"big\":123456789012345678901234567890,\"neg\":-42,"
        "\"flt\":0.1,\"exp\":1e2}");
    JValue obj = j_value_null();
    JValue tags = j_value_null();
    JValue meta = j_value_null();
    j_root_push(s, &root);
    expect_kind(s, root, "object");
    /* as_object returns the same reference */
    CHECK(call1(s, "json.as_object", root, &obj) == JR_OK);
    OK(obj.tag == JV_DICT);
    OK(obj.as.ptr == root.as.ptr);
    /* string member + as_string */
    {
        size_t rtf_root_mark_295 = j_root_mark(s);
        JValue key = js(s, "name");
        JValue got = j_value_null();
        JValue as = j_value_null();
        j_root_push(s, &key);
        CHECK(j_dict_get(s, obj, key, &got, NULL) == JR_OK);
        j_root_push(s, &got);
        CHECK(got.tag == JV_STRING);
        CHECK(j_string_len(s, got) == 3);
        CHECK(memcmp(j_string_data(s, got), "Ada", 3) == 0);
        expect_kind(s, got, "string");
        CHECK(call1(s, "json.as_string", got, &as) == JR_OK);
        OK(as.as.ptr == got.as.ptr); /* strings keep identity too */
        j_root_restore(s, rtf_root_mark_295);
    }
    /* array member + as_array same-reference mutation */
    {
        size_t rtf_root_mark_310 = j_root_mark(s);
        JValue key = js(s, "tags");
        JValue same = j_value_null();
        j_root_push(s, &key);
        CHECK(j_dict_get(s, obj, key, &tags, NULL) == JR_OK);
        j_root_push(s, &tags);
        OK(tags.tag == JV_ARRAY);
        OK(j_array_len(s, tags) == 5);
        expect_kind(s, tags, "array");
        CHECK(call1(s, "json.as_array", tags, &same) == JR_OK);
        OK(same.as.ptr == tags.as.ptr);
        CHECK(memcmp(j_string_data(s, j_array_get(s, tags, 0)), "x", 1) ==
              0);
        OK(j_array_get(s, tags, 2).tag == JV_FLOAT);
        CHECK(j_array_get(s, tags, 2).as.f == 2.5);
        OK(j_array_get(s, tags, 3).tag == JV_BOOL);
        OK(j_array_get(s, tags, 3).as.b == true);
        OK(j_array_get(s, tags, 4).tag == JV_NULL);
        expect_kind(s, j_array_get(s, tags, 4), "null");
        /* mutate through the accessor: visible through the tree */
        j_array_push(s, same, j_value_int(7));
        OK(j_array_len(s, tags) == 6);
        {
            char* text = to_json(s, root);
            CHECK(strstr(text, "\"y\",2.5,true,null,7]") != NULL);
            free(text);
        }
        j_array_pop(s, tags); /* restore the documented shape */
        OK(j_array_len(s, tags) == 5);
        j_root_restore(s, rtf_root_mark_310);
    }
    /* object member + as_object */
    {
        size_t rtf_root_mark_341 = j_root_mark(s);
        JValue key = js(s, "meta");
        JValue same = j_value_null();
        j_root_push(s, &key);
        CHECK(j_dict_get(s, obj, key, &meta, NULL) == JR_OK);
        j_root_push(s, &meta);
        OK(meta.tag == JV_DICT);
        CHECK(call1(s, "json.as_object", meta, &same) == JR_OK);
        OK(same.as.ptr == meta.as.ptr);
        j_root_restore(s, rtf_root_mark_341);
    }
    /* int / bool / null members and typed accessors */
    {
        size_t rtf_root_mark_352 = j_root_mark(s);
        JValue key = js(s, "age");
        JValue got = j_value_null();
        JValue ai = j_value_null();
        int64_t age = 0;
        j_root_push(s, &key);
        CHECK(j_dict_get(s, meta, key, &got, NULL) == JR_OK);
        expect_kind(s, got, "int");
        CHECK(j_value_is_int(got));
        CHECK(j_value_to_i64(s, got, &age) == JR_OK && age == 36);
        CHECK(call1(s, "json.as_int", got, &ai) == JR_OK);
        CHECK(j_value_to_i64(s, ai, &age) == JR_OK && age == 36);
        j_root_restore(s, rtf_root_mark_352);
    }
    {
        size_t rtf_root_mark_365 = j_root_mark(s);
        JValue key = js(s, "active");
        JValue got = j_value_null();
        JValue ab = j_value_null();
        j_root_push(s, &key);
        CHECK(j_dict_get(s, meta, key, &got, NULL) == JR_OK);
        OK(got.tag == JV_BOOL && got.as.b == false);
        CHECK(call1(s, "json.as_bool", got, &ab) == JR_OK);
        OK(ab.tag == JV_BOOL && ab.as.b == false);
        j_root_restore(s, rtf_root_mark_365);
    }
    {
        size_t rtf_root_mark_375 = j_root_mark(s);
        JValue key = js(s, "none");
        JValue got = j_value_null();
        JValue in = j_value_null();
        j_root_push(s, &key);
        CHECK(j_dict_get(s, meta, key, &got, NULL) == JR_OK);
        OK(got.tag == JV_NULL);
        CHECK(call1(s, "json.is_null", got, &in) == JR_OK);
        OK(in.tag == JV_BOOL && in.as.b == true);
        CHECK(call1(s, "json.is_null", j_value_int(0), &in) == JR_OK);
        OK(in.as.b == false);
        CHECK(call1(s, "json.is_null", js(s, "null"), &in) == JR_OK);
        OK(in.as.b == false);
        CHECK(call1(s, "json.is_null", j_array_new(s), &in) == JR_OK);
        OK(in.as.b == false);
        j_root_restore(s, rtf_root_mark_375);
    }
    /* huge int stays exact through as_int and stringify */
    {
        size_t rtf_root_mark_392 = j_root_mark(s);
        JValue key = js(s, "big");
        JValue got = j_value_null();
        JValue ai = j_value_null();
        char* text;
        j_root_push(s, &key);
        CHECK(j_dict_get(s, obj, key, &got, NULL) == JR_OK);
        j_root_push(s, &got);
        expect_kind(s, got, "int");
        CHECK(call1(s, "json.as_int", got, &ai) == JR_OK);
        CHECK(j_value_is_int(ai));
        text = to_json(s, ai);
        CHECK(strcmp(text, "123456789012345678901234567890") == 0);
        free(text);
        /* as_float on this (10^29) is finite and inexact */
        {
            JValue af = j_value_null();
            CHECK(call1(s, "json.as_float", got, &af) == JR_OK);
            OK(af.tag == JV_FLOAT);
            CHECK(af.as.f == 1.2345678901234568e+29);
        }
        j_root_restore(s, rtf_root_mark_392);
    }
    /* negative int / float members */
    {
        size_t rtf_root_mark_415 = j_root_mark(s);
        JValue key = js(s, "neg");
        JValue got = j_value_null();
        int64_t n = 0;
        j_root_push(s, &key);
        CHECK(j_dict_get(s, obj, key, &got, NULL) == JR_OK);
        CHECK(j_value_to_i64(s, got, &n) == JR_OK && n == -42);
        j_root_restore(s, rtf_root_mark_415);
    }
    {
        size_t rtf_root_mark_423 = j_root_mark(s);
        JValue key = js(s, "flt");
        JValue got = j_value_null();
        JValue af = j_value_null();
        uint64_t b1, b2;
        j_root_push(s, &key);
        CHECK(j_dict_get(s, obj, key, &got, NULL) == JR_OK);
        OK(got.tag == JV_FLOAT);
        CHECK(got.as.f == 0.1);
        expect_kind(s, got, "float");
        CHECK(call1(s, "json.as_float", got, &af) == JR_OK);
        memcpy(&b1, &got.as.f, 8);
        memcpy(&b2, &af.as.f, 8);
        OK(b1 == b2); /* bit-exact float pass-through */
        j_root_restore(s, rtf_root_mark_423);
    }
    {
        size_t rtf_root_mark_438 = j_root_mark(s);
        JValue key = js(s, "exp");
        JValue got = j_value_null();
        j_root_push(s, &key);
        CHECK(j_dict_get(s, obj, key, &got, NULL) == JR_OK);
        /* 1e2 is a float token even though the value is integral */
        OK(got.tag == JV_FLOAT);
        CHECK(got.as.f == 100.0);
        expect_kind(s, got, "float");
        j_root_restore(s, rtf_root_mark_438);
    }
    /* non-JSON runtime values -> kind "other" */
    expect_kind(s, j_set_new(s), "other");
    {
        JValue items[2];
        items[0] = j_value_int(1);
        items[1] = j_value_int(2);
        expect_kind(s, j_tuple_new(s, items, 2), "other");
    }
    expect_kind(s, j_value_null(), "null");
    expect_kind(s, j_value_bool(true), "bool");
    expect_kind(s, j_value_int(7), "int");
    expect_kind(s, j_value_float(0.5), "float");
    /* a dict with a non-String key is "other", not "object" */
    {
        JValue mixed = j_dict_new(s);
        CHECK(j_dict_put(s, mixed, j_value_int(1), j_value_int(2),
                         NULL) == JR_OK);
        expect_kind(s, mixed, "other");
    }
    /* an empty dict is an object; an empty array is an array */
    expect_kind(s, j_dict_new(s), "object");
    expect_kind(s, j_array_new(s), "array");
    j_root_restore(s, mark);
    j_rt_free(s);
    printf("rtf_json value model: OK\n");
}

/* ---- group 3: parse independence / stringify purity ---- */

static void test_identity(void) {
    JState* s = new_core_state(false);
    size_t mark = j_root_mark(s);
    JValue a = parse_ok(s, "[1,2,3]");
    JValue b = parse_ok(s, "[1,2,3]");
    JValue arr = j_value_null();
    j_root_push(s, &a);
    j_root_push(s, &b);
    CHECK(call1(s, "json.as_array", a, &arr) == JR_OK);
    /* mutate through the accessor: visible through the parse result */
    j_array_push(s, arr, j_value_int(4));
    {
        char* text = to_json(s, a);
        CHECK(strcmp(text, "[1,2,3,4]") == 0);
        free(text);
    }
    /* two parses of the same text produce distinct containers */
    OK(a.as.ptr != b.as.ptr);
    /* stringify does not modify its input */
    {
        char* again = to_json(s, a);
        CHECK(strcmp(again, "[1,2,3,4]") == 0);
        free(again);
    }
    j_root_restore(s, mark);
    j_rt_free(s);
    printf("rtf_json identity: OK\n");
}

/* ---- group 4: syntax corpus and is_valid equivalence ---- */

static const char* const syntax_bad[] = {
    "",
    "   ",
    "\t\n\r ",
    "1 2",
    "{} []",
    "truex",
    "[1,]",
    "{,}",
    "{\"a\":1,}",
    "{\"a\" 1}",
    "{\"a\":}",
    "{a:1}",
    "{'a':1}",
    "01",
    "-01",
    "+1",
    ".5",
    "1.",
    "1e",
    "1e+",
    "NaN",
    "Infinity",
    "-Infinity",
    "nan",
    "TRUE",
    "nulll",
    "\"a",
    "\"a\\\"",
    "\"\\x\"",
    "\"\\0\"",
    "\"\\'\"",
    "\"\\u{0041}\"",
    "\"\\u00\"",
    "\"\\u004\"",
    "\"\\uGGGG\"",
    "\"\\uD800\"",
    "\"\\uD800x\"",
    "\"\\uD800\\\\uDE00\"",
    "\"\\uDE00\"",
    "\"\\uD800\\uD800\"",
    "[1 2]",
    "[\"\\uD83D\", \"\\uDE00\"]",
    "\"a\" \"b\"",
    "}{",
    "[],",
    "[\xEF\xBB\xBF" "1]",
    " \xEF\xBB\xBF" "1",
    "1\x0B",
    NULL
};

static const char* const syntax_good[] = {
    "0",
    "-0",
    "1",
    "-1",
    "123456789012345678901234567890",
    "1.0",
    "-0.0",
    "1e2",
    "1E+00",
    "1e-2",
    "2.5e10",
    "5e-324",
    "\"\"",
    "\"a\"",
    "\"\\u0041\"",
    "\"\\uD83D\\uDE00\"",
    "\"\\u0000\"",
    "\"\\u0061\"",
    "true",
    "false",
    "null",
    "[]",
    "{}",
    "[[]]",
    "{\"\":1}",
    "[1, [2, [3]], {\"k\": [null]}]",
    NULL
};

static void test_syntax_corpus(void) {
    JState* s = new_core_state(false);
    size_t i;
    for (i = 0; syntax_bad[i] != NULL; ++i) {
        JValue t = js(s, syntax_bad[i]);
        JValue valid = j_value_null();
        size_t mark = j_root_mark(s);
        j_root_push(s, &t);
        OK(throws_as(s, "json.parse", t, "HostBadArg",
                     "json.parse: bad-arg"));
        CHECK(call1(s, "json.is_valid", t, &valid) == JR_OK);
        OK(valid.tag == JV_BOOL && valid.as.b == false);
        j_root_restore(s, mark);
    }
    for (i = 0; syntax_good[i] != NULL; ++i) {
        JValue t = js(s, syntax_good[i]);
        JValue out = j_value_null();
        JValue valid = j_value_null();
        size_t mark = j_root_mark(s);
        j_root_push(s, &t);
        CHECK(call1(s, "json.parse", t, &out) == JR_OK);
        CHECK(call1(s, "json.is_valid", t, &valid) == JR_OK);
        OK(valid.tag == JV_BOOL && valid.as.b == true);
        j_root_restore(s, mark);
    }
    j_rt_free(s);
    printf("rtf_json syntax corpus: OK\n");
}

/* ---- group 5: whitespace / BOM placement ---- */

static void test_ws_and_bom(void) {
    JState* s = new_core_state(false);
    /* leading/trailing whitespace of all four kinds */
    {
        JValue v = parse_ok(s, " \t\r\n [ 1 , 2 ] \t\n ");
        char* text = to_json(s, v);
        CHECK(strcmp(text, "[1,2]") == 0);
        free(text);
    }
    /* exactly one BOM at byte 0 is skipped */
    {
        JValue t = jsn(s, "\xEF\xBB\xBF" "[1]", 6);
        JValue out = j_value_null();
        CHECK(call1(s, "json.parse", t, &out) == JR_OK);
        {
            char* text = to_json(s, out);
            CHECK(strcmp(text, "[1]") == 0);
            free(text);
        }
    }
    /* two BOMs: the second is a syntax error */
    {
        JValue t = jsn(s, "\xEF\xBB\xBF\xEF\xBB\xBF[1]", 9);
        JValue valid;
        OK(throws_as(s, "json.parse", t, "HostBadArg",
                     "json.parse: bad-arg"));
        CHECK(call1(s, "json.is_valid", t, &valid) == JR_OK);
        OK(valid.as.b == false);
    }
    /* BOM inside a string is ordinary data (kept byte-identically) */
    {
        JValue t = jsn(s, "\"\xEF\xBB\xBF\"", 5);
        JValue out = j_value_null();
        CHECK(call1(s, "json.parse", t, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 3);
        CHECK(memcmp(j_string_data(s, out), "\xEF\xBB\xBF", 3) == 0);
    }
    /* only BOM + whitespace: no value */
    {
        JValue t = jsn(s, "\xEF\xBB\xBF  ", 5);
        OK(throws_as(s, "json.parse", t, "HostBadArg",
                     "json.parse: bad-arg"));
    }
    /* a second BOM at the top level (after a complete value) is garbage */
    {
        JValue t = jsn(s, "1\x0C", 2); /* FF is not whitespace either */
        OK(throws_as(s, "json.parse", t, "HostBadArg",
                     "json.parse: bad-arg"));
    }
    j_rt_free(s);
    printf("rtf_json ws/bom: OK\n");
}

/* ---- group 6: escapes and surrogate pairs ---- */

static void test_strings(void) {
    JState* s = new_core_state(false);
    static const unsigned char emoji[4] = {0xF0u, 0x9Fu, 0x98u, 0x80u};
    struct {
        const char* src;
        const char* want;
        size_t want_len;
    } cases[] = {
        {"\"\\\"\"", "\"", 1},
        {"\"\\\\\"", "\\", 1},
        {"\"\\/\"", "/", 1},
        {"\"\\b\"", "\b", 1},
        {"\"\\f\"", "\f", 1},
        {"\"\\n\"", "\n", 1},
        {"\"\\r\"", "\r", 1},
        {"\"\\t\"", "\t", 1},
        {"\"\\u0000\"", "\0", 1},
        {"\"\\u0041\"", "A", 1},
        {"\"\\u00e9\"", "\xC3\xA9", 2},
        {"\"\\u4E2D\"", "\xE4\xB8\xAD", 3},
        {"\"\\uD83D\\uDE00\"", "\xF0\x9F\x98\x80", 4},
        {"\"\\uD834\\uDD1E\"", "\xF0\x9D\x84\x9E", 4},
        {"\"\\ud83d\\ude00\"", "\xF0\x9F\x98\x80", 4}, /* lowercase hex */
        {"\"\xE4\xB8\xAD\"", "\xE4\xB8\xAD", 3},       /* raw CJK */
        {"\"\xF0\x9F\x98\x80\"", "\xF0\x9F\x98\x80", 4}, /* raw emoji */
        {"\"\xE2\x80\xA8\"", "\xE2\x80\xA8", 3},       /* raw U+2028 */
        {"\"\x7F\"", "\x7F", 1},                       /* raw U+007F */
        {"\"\xE4\xB8\xAD\xF0\x9F\x98\x80\"", "\xE4\xB8\xAD\xF0\x9F\x98\x80",
         7} /* mixed raw, no normalization */
    };
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        JValue t = js(s, cases[i].src);
        JValue out = j_value_null();
        size_t mark = j_root_mark(s);
        j_root_push(s, &t);
        CHECK(call1(s, "json.parse", t, &out) == JR_OK);
        OK(out.tag == JV_STRING);
        CHECK(j_string_len(s, out) == cases[i].want_len);
        CHECK(memcmp(j_string_data(s, out), cases[i].want,
                     cases[i].want_len) == 0);
        j_root_restore(s, mark);
    }
    /* a key may contain NUL and the value stays retrievable */
    {
        JValue v = parse_ok(s, "{\"a\\u0000b\":7}");
        JValue k = jsn(s, "a\0b", 3);
        JValue got = j_value_null();
        j_root_push(s, &v);
        j_root_push(s, &k);
        CHECK(j_dict_get(s, v, k, &got, NULL) == JR_OK);
        OK(j_value_is_int(got));
        /* stringify escapes the raw NUL byte in the key (\u0000) */
        {
            size_t mark = j_root_mark(s);
            JValue out = j_value_null();
            j_root_push(s, &v);
            CHECK(call1(s, "json.stringify", v, &out) == JR_OK);
            CHECK(j_string_len(s, out) == 14);
            CHECK(memcmp(j_string_data(s, out),
                         "{\"a\\u0000b\":7}", 14) == 0);
            j_root_restore(s, mark);
        }
    }
    /* escape-shape equivalence: "\u0061" and "a" are the same key */
    {
        JValue v = parse_ok(s, "{\"a\":1,\"\\u0061\":2}");
        char* text = to_json(s, v);
        CHECK(strcmp(text, "{\"a\":2}") == 0);
        free(text);
    }
    /* emoji sanity via generated bytes */
    {
        JValue t = jsn(s, "\"\xF0\x9F\x98\x80\"", 6);
        JValue out = j_value_null();
        CHECK(call1(s, "json.parse", t, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 4);
        CHECK(memcmp(j_string_data(s, out), emoji, 4) == 0);
    }
    j_rt_free(s);
    printf("rtf_json strings: OK\n");
}

/* ---- group 7: numbers ---- */

static void test_numbers(void) {
    JState* s = new_core_state(false);
    struct {
        const char* src;
        const char* want; /* stringify text */
        bool want_float;
    } roundtrips[] = {
        {"0", "0", false},
        {"-0", "0", false}, /* -0 parses to int 0 */
        {"100", "100", false},
        {"-1", "-1", false},
        {"10000000000000000000", "10000000000000000000", false},
        {"9007199254740993", "9007199254740993", false},
        {"-9007199254740993", "-9007199254740993", false},
        {"12345678901234567890123456789012345678901234567890",
         "12345678901234567890123456789012345678901234567890", false},
        {"1.0", "1.0", true},
        {"-0.0", "-0.0", true},
        {"0.0", "0.0", true},
        {"0.1", "0.1", true},
        {"1e2", "100.0", true},
        {"1E+00", "1.0", true},
        {"1e-2", "0.01", true},
        {"-1e-400", "-0.0", true}, /* underflow keeps the sign */
        {"5e-324", "5e-324", true}, /* smallest subnormal */
        {"1e308", "1e308", true},
        {"2.5", "2.5", true},
        {"-2.5E-3", "-0.0025", true}
    };
    size_t i;
    for (i = 0; i < sizeof(roundtrips) / sizeof(roundtrips[0]); ++i) {
        JValue v = parse_ok(s, roundtrips[i].src);
        char* text;
        if (roundtrips[i].want_float) {
            OK(v.tag == JV_FLOAT);
        } else {
            /* 10^19 exceeds int64: still the language int (JV_BIGINT). */
            OK(j_value_is_int(v));
            expect_kind(s, v, "int");
        }
        text = to_json(s, v);
        CHECK(strcmp(text, roundtrips[i].want) == 0);
        free(text);
    }
    /* huge ints keep the int family (kind "int" either representation) */
    {
        JValue v = parse_ok(s, "9007199254740993");
        OK(j_value_is_int(v));
        expect_kind(s, v, "int");
        v = parse_ok(s, "-9007199254740993");
        expect_kind(s, v, "int");
    }
    /* float values are bit-exact after round trip */
    {
        JValue v = parse_ok(s, "0.1");
        JValue back = parse_ok(s, "0.1");
        uint64_t b1, b2;
        memcpy(&b1, &v.as.f, 8);
        memcpy(&b2, &back.as.f, 8);
        OK(b1 == b2);
        /* -0.0 keeps its sign bit */
        v = parse_ok(s, "-0.0");
        memcpy(&b1, &v.as.f, 8);
        OK(b1 == UINT64_C(0x8000000000000000));
    }
    /* float overflow -> range; underflow stays finite */
    OK(throws_as(s, "json.parse", js(s, "1e400"), "HostRange",
                 "json.parse: range"));
    OK(throws_as(s, "json.parse", js(s, "-1e400"), "HostRange",
                 "json.parse: range"));
    {
        JValue v = parse_ok(s, "1e-400");
        OK(v.tag == JV_FLOAT);
        CHECK(v.as.f == 0.0);
    }
    /* as_float: int -> nearest-even binary64 */
    {
        JValue af = j_value_null();
        CHECK(call1(s, "json.as_float", j_value_int(3), &af) == JR_OK);
        OK(af.tag == JV_FLOAT);
        CHECK(af.as.f == 3.0);
        CHECK(call1(s, "json.as_float", parse_ok(s, "9007199254740993"),
                    &af) == JR_OK);
        CHECK(af.as.f == 9007199254740992.0); /* rounds to even */
        CHECK(call1(s, "json.as_float", parse_ok(s, "9007199254740994"),
                    &af) == JR_OK);
        CHECK(af.as.f == 9007199254740994.0);
        /* a 401-digit int (about 10^400) -> +-Inf -> range */
        {
            char big[402];
            memset(big, '1', 401);
            big[401] = '\0';
            OK(throws_as(s, "json.as_float", parse_ok(s, big), "HostRange",
                         "json.as_float: range"));
        }
    }
    /* exact 100-digit int survives parse -> stringify */
    {
        char src[104];
        char* text;
        memset(src, '9', 100);
        src[100] = '\0';
        text = to_json(s, parse_ok(s, src));
        CHECK(strcmp(text, src) == 0);
        free(text);
    }
    j_rt_free(s);
    printf("rtf_json numbers: OK\n");
}

/* ---- group 8: keys, order, repeated keys, arrays ---- */

static void test_keys_and_order(void) {
    JState* s = new_core_state(false);
    /* last value wins, first position kept */
    {
        JValue v = parse_ok(s, "{\"a\":1,\"b\":2,\"a\":3}");
        char* text = to_json(s, v);
        CHECK(strcmp(text, "{\"a\":3,\"b\":2}") == 0);
        free(text);
    }
    /* escaped-key equivalence keeps position too */
    {
        JValue v = parse_ok(s, "{\"\\u0062\":1,\"a\":2,\"b\":3}");
        char* text = to_json(s, v);
        CHECK(strcmp(text, "{\"b\":3,\"a\":2}") == 0);
        free(text);
    }
    /* non-ASCII keys keep insertion order; no sorting */
    {
        JValue v = parse_ok(
            s, "{\"z\":1,\"\xE4\xB8\xAD\":2,\"A\":3,\"a\":4}");
        char* text = to_json(s, v);
        CHECK(strcmp(text,
                     "{\"z\":1,\"\xE4\xB8\xAD\":2,\"A\":3,\"a\":4}") == 0);
        free(text);
    }
    /* arrays keep index order, including nested */
    {
        JValue v = parse_ok(s, "[3,1,[2,0],[\"b\",\"a\"]]");
        char* text = to_json(s, v);
        CHECK(strcmp(text, "[3,1,[2,0],[\"b\",\"a\"]]") == 0);
        free(text);
    }
    j_rt_free(s);
    printf("rtf_json keys/order: OK\n");
}

/* ---- group 9: stringify exact bytes (compact + pretty) ---- */

static void test_stringify_exact(void) {
    JState* s = new_core_state(false);
    /* escape table: \b \f \n \r \t \" \\ ; C0 -> lowercase \u00xx */
    {
        size_t mark = j_root_mark(s);
        static const unsigned char want[] = {
            '"',
            '\\', 'b',
            '\\', 'f',
            '\\', 'n',
            '\\', 'r',
            '\\', 't',
            '\\', '"',
            '\\', '\\',
            '\\', 'u', '0', '0', '0', '1',
            '\\', 'u', '0', '0', '1', 'f',
            '"'};
        JValue str;
        char bytes[9];
        bytes[0] = '\b';
        bytes[1] = '\f';
        bytes[2] = '\n';
        bytes[3] = '\r';
        bytes[4] = '\t';
        bytes[5] = '"';
        bytes[6] = '\\';
        bytes[7] = (char)0x01u;
        bytes[8] = (char)0x1Fu;
        str = jsn(s, bytes, 9);
        j_root_push(s, &str);
        {
            JValue out = j_value_null();
            CHECK(call1(s, "json.stringify", str, &out) == JR_OK);
            CHECK(j_string_len(s, out) == sizeof(want));
            CHECK(memcmp(j_string_data(s, out), want, sizeof(want)) == 0);
        }
        j_root_restore(s, mark);
    }
    /* raw non-escapes pass through byte-identically: / < > & U+2028 DEL */
    {
        size_t mark = j_root_mark(s);
        static const unsigned char raw[8] = {'/',   '<',   '>',   '&',
                                             (unsigned char)0xE2u,
                                             (unsigned char)0x80u,
                                             (unsigned char)0xA8u,
                                             0x7Fu};
        static const unsigned char want2[10] = {'"', '/',   '<',   '>',
                                                '&', (unsigned char)0xE2u,
                                                (unsigned char)0x80u,
                                                (unsigned char)0xA8u,
                                                0x7Fu, '"'};
        JValue str2 = jsn(s, (const char*)raw, 8);
        JValue out = j_value_null();
        j_root_push(s, &str2);
        CHECK(call1(s, "json.stringify", str2, &out) == JR_OK);
        CHECK(j_string_len(s, out) == sizeof(want2));
        CHECK(memcmp(j_string_data(s, out), want2, sizeof(want2)) == 0);
        j_root_restore(s, mark);
    }
    /* empty containers and scalars */
    {
        char* text;
        text = to_json(s, parse_ok(s, "[]"));
        CHECK(strcmp(text, "[]") == 0);
        free(text);
        text = to_json(s, parse_ok(s, "{}"));
        CHECK(strcmp(text, "{}") == 0);
        free(text);
        text = to_json(s, parse_ok(s, "true"));
        CHECK(strcmp(text, "true") == 0);
        free(text);
        text = to_json(s, parse_ok(s, "null"));
        CHECK(strcmp(text, "null") == 0);
        free(text);
        text = to_json(s, parse_ok(s, "\"x\""));
        CHECK(strcmp(text, "\"x\"") == 0);
        free(text);
    }
    /* compact has no extra whitespace anywhere */
    {
        char* text = to_json(s, parse_ok(s, "{ \"a\" : [ 1 , { } ] }"));
        CHECK(strcmp(text, "{\"a\":[1,{}]}") == 0);
        free(text);
    }
    /* contract 3.6.6 pretty example: indent 2 / 4 / 8 / 1 */
    {
        size_t mark = j_root_mark(s);
        JValue v = parse_ok(s, "{\"a\":[1,{}],\"b\":[]}");
        JValue out = j_value_null();
        static const char want[] = "{\n"
                                   "  \"a\": [\n"
                                   "    1,\n"
                                   "    {}\n"
                                   "  ],\n"
                                   "  \"b\": []\n"
                                   "}";
        static const char want4[] = "{\n"
                                    "    \"a\": [\n"
                                    "        1,\n"
                                    "        {}\n"
                                    "    ],\n"
                                    "    \"b\": []\n"
                                    "}";
        j_root_push(s, &v);
        CHECK(call2(s, "json.stringify_pretty", v, j_value_int(2),
                    &out) == JR_OK);
        CHECK(j_string_len(s, out) == sizeof(want) - 1);
        CHECK(memcmp(j_string_data(s, out), want, sizeof(want) - 1) == 0);
        CHECK(call2(s, "json.stringify_pretty", v, j_value_int(4),
                    &out) == JR_OK);
        CHECK(j_string_len(s, out) == sizeof(want4) - 1);
        CHECK(memcmp(j_string_data(s, out), want4, sizeof(want4) - 1) == 0);
        CHECK(call2(s, "json.stringify_pretty", v, j_value_int(8),
                    &out) == JR_OK);
        CHECK(j_string_len(s, out) > 0);
        CHECK(call2(s, "json.stringify_pretty", v, j_value_int(1),
                    &out) == JR_OK);
        CHECK(j_string_len(s, out) > 0);
        /* pretty scalars and empty containers stay compact */
        CHECK(call2(s, "json.stringify_pretty", j_value_int(42),
                    j_value_int(2), &out) == JR_OK);
        CHECK(j_string_equal(s, out, js(s, "42")));
        CHECK(call2(s, "json.stringify_pretty", j_array_new(s),
                    j_value_int(2), &out) == JR_OK);
        CHECK(j_string_equal(s, out, js(s, "[]")));
        CHECK(call2(s, "json.stringify_pretty", j_dict_new(s),
                    j_value_int(2), &out) == JR_OK);
        CHECK(j_string_equal(s, out, js(s, "{}")));
        /* pretty nested: object in array in object */
        {
            size_t rtf_root_mark_1040 = j_root_mark(s);
            JValue v2 = parse_ok(s, "{\"x\":{\"y\":[{\"z\":1}]}}");
            static const char want5[] = "{\n"
                                        "  \"x\": {\n"
                                        "    \"y\": [\n"
                                        "      {\n"
                                        "        \"z\": 1\n"
                                        "      }\n"
                                        "    ]\n"
                                        "  }\n"
                                        "}";
            j_root_push(s, &v2);
            CHECK(call2(s, "json.stringify_pretty", v2, j_value_int(2),
                        &out) == JR_OK);
            CHECK(j_string_len(s, out) == sizeof(want5) - 1);
            CHECK(memcmp(j_string_data(s, out), want5,
                         sizeof(want5) - 1) == 0);
            j_root_restore(s, rtf_root_mark_1040);
        }
        j_root_restore(s, mark);
    }
    /* pretty strings keep escaping identical to compact */
    {
        JValue v = parse_ok(s, "{\"k\":\"a\\nb\"}");
        JValue out = j_value_null();
        static const char want[] = "{\n  \"k\": \"a\\nb\"\n}";
        CHECK(call2(s, "json.stringify_pretty", v, j_value_int(2),
                    &out) == JR_OK);
        CHECK(j_string_len(s, out) == sizeof(want) - 1);
        CHECK(memcmp(j_string_data(s, out), want, sizeof(want) - 1) == 0);
    }
    /* no trailing newline in either mode */
    {
        JValue v = parse_ok(s, "[1]");
        JValue out = j_value_null();
        CHECK(call1(s, "json.stringify", v, &out) == JR_OK);
        CHECK(j_string_len(s, out) == 3);
        CHECK(j_string_data(s, out)[2] == ']');
    }
    j_rt_free(s);
    printf("rtf_json stringify exact: OK\n");
}

/* ---- group 10: unserializable values, cycles, depth, caps ---- */

static void test_stringify_errors(void) {
    JState* s = new_core_state(false);
    /* NaN / +-Inf (bit-crafted) are outside the serializable set */
    {
        double nan_bits, inf_bits, ninf_bits;
        uint64_t b = UINT64_C(0x7FF8DEADBEEFCAFE);
        memcpy(&nan_bits, &b, 8);
        inf_bits = HUGE_VAL;
        ninf_bits = -HUGE_VAL;
        OK(throws_as(s, "json.stringify", j_value_float(nan_bits),
                     "HostUnserializable", "json.stringify: unserializable"));
        OK(throws_as(s, "json.stringify", j_value_float(inf_bits),
                     "HostUnserializable", "json.stringify: unserializable"));
        OK(throws_as(s, "json.stringify", j_value_float(ninf_bits),
                     "HostUnserializable", "json.stringify: unserializable"));
    }
    /* Set / Tuple / class instance / bytecode fn */
    {
        size_t rtf_root_mark_1101 = j_root_mark(s);
        JValue set = j_set_new(s);
        JValue items[1];
        JValue cls;
        JValue inst;
        JValue noop;
        uint32_t code[2];
        JValue nested;
        JValue consts[1];
        OK(throws_as(s, "json.stringify", set, "HostUnserializable",
                     "json.stringify: unserializable"));
        items[0] = j_value_int(1);
        OK(throws_as(s, "json.stringify", j_tuple_new(s, items, 1),
                     "HostUnserializable", "json.stringify: unserializable"));
        cls = j_class_new(s, js(s, "C"), j_value_null(), NULL, 0);
        j_root_push(s, &cls);
        inst = j_object_new(s, cls);
        j_root_push(s, &inst);
        OK(throws_as(s, "json.stringify", inst, "HostUnserializable",
                     "json.stringify: unserializable"));
        consts[0] = j_value_null();
        code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        code[1] = j_vm_encode_op(JO_RET, 0);
        CHECK(j_vm_function_new(s, js(s, "f"), 0, 0, consts, 1, code, 2,
                                &noop) == JR_OK);
        j_root_push(s, &noop);
        OK(throws_as(s, "json.stringify", noop, "HostUnserializable",
                     "json.stringify: unserializable"));
        /* nested inside an array still fails with no partial output */
        nested = j_array_new(s);
        j_root_push(s, &nested);
        j_array_push(s, nested, j_value_int(1));
        j_array_push(s, nested, set);
        OK(throws_as(s, "json.stringify", nested, "HostUnserializable",
                     "json.stringify: unserializable"));
        j_root_restore(s, rtf_root_mark_1101);
    }
    /* non-String dict keys */
    {
        size_t rtf_root_mark_1138 = j_root_mark(s);
        JValue d = j_dict_new(s);
        j_root_push(s, &d);
        CHECK(j_dict_put(s, d, j_value_int(1), j_value_int(2), NULL) ==
              JR_OK);
        OK(throws_as(s, "json.stringify", d, "HostUnserializable",
                     "json.stringify: unserializable"));
        /* as_object rejects it with bad-arg (not unserializable) */
        OK(throws_as(s, "json.as_object", d, "HostBadArg",
                     "json.as_object: bad-arg"));
        j_root_restore(s, rtf_root_mark_1138);
    }
    /* cycles: self-referencing array / dict; ring wins over depth */
    {
        JValue a = j_array_new(s);
        JValue d = j_dict_new(s);
        j_root_push(s, &a);
        j_root_push(s, &d);
        j_array_push(s, a, j_value_int(1));
        j_array_push(s, a, a);
        OK(throws_as(s, "json.stringify", a, "HostUnserializable",
                     "json.stringify: unserializable"));
        CHECK(j_dict_put(s, d, js(s, "self"), d, NULL) == JR_OK);
        OK(throws_as(s, "json.stringify", d, "HostUnserializable",
                     "json.stringify: unserializable"));
        /* ring priority over depth: a self-referencing array nested at
         * depth 128 鈥?entering its self-child would be depth 129 (range
         * territory), but the identity is already on the path, so the
         * ring (unserializable) is reported first (contract 3.6.5). */
        {
            size_t mark = j_root_mark(s);
            JValue root = j_array_new(s);
            JValue cur = root;
            int i;
            j_root_push(s, &root);
            j_root_push(s, &cur);
            for (i = 0; i < 127; ++i) {
                JValue next = j_array_new(s);
                j_root_push(s, &next);
                j_array_push(s, cur, next);
                cur = next;
            }
            j_array_push(s, cur, cur);
            OK(throws_as(s, "json.stringify", root, "HostUnserializable",
                         "json.stringify: unserializable"));
            j_root_restore(s, mark);
        }
    }
    /* DAG sharing is allowed: the same array twice in one parent */
    {
        size_t rtf_root_mark_1186 = j_root_mark(s);
        JValue shared = j_array_new(s);
        JValue parent = j_array_new(s);
        j_root_push(s, &shared);
        j_root_push(s, &parent);
        j_array_push(s, shared, j_value_int(9));
        j_array_push(s, parent, shared);
        j_array_push(s, parent, shared);
        {
            char* text = to_json(s, parent);
            CHECK(strcmp(text, "[[9],[9]]") == 0);
            free(text);
        }
        j_root_restore(s, rtf_root_mark_1186);
    }
    /* depth: 128 parseable; 129 -> range (arrays, objects, empty ones) */
    {
        size_t i;
        size_t n = 129;
        char* buf;
        JValue t;
        JValue v = j_value_null();
        /* good: 128 nested arrays */
        buf = (char*)malloc(2 * 129);
        CHECK(buf != NULL);
        for (i = 0; i < 128; ++i) buf[i] = '[';
        buf[128] = '1';
        for (i = 129; i < 2 * 129 - 1; ++i) buf[i] = ']';
        CHECK(call1(s, "json.parse", jsn(s, buf, 2 * 129 - 1), &v) ==
              JR_OK);
        CHECK(v.tag == JV_ARRAY); /* 128 nesting levels parse fine */
        free(buf);
        /* bad: 129 nested arrays -> parse range */
        buf = (char*)malloc(2 * n + 1);
        CHECK(buf != NULL);
        for (i = 0; i < n; ++i) buf[i] = '[';
        buf[n] = '1';
        for (i = n + 1; i < 2 * n + 1; ++i) buf[i] = ']';
        t = jsn(s, buf, 2 * n + 1);
        OK(throws_as(s, "json.parse", t, "HostRange", "json.parse: range"));
        free(buf);
        /* bad: 129 nested objects -> range */
        buf = (char*)malloc(5 * n + 1 + n + 1);
        CHECK(buf != NULL);
        for (i = 0; i < n; ++i) memcpy(buf + 5 * i, "{\"a\":", 5);
        buf[5 * n] = '1';
        for (i = 0; i < n; ++i) buf[5 * n + 1 + i] = '}';
        t = jsn(s, buf, 5 * n + 1 + n);
        OK(throws_as(s, "json.parse", t, "HostRange", "json.parse: range"));
        free(buf);
        /* empty containers count towards depth: 129 '[' -> range */
        buf = (char*)malloc(2 * n);
        CHECK(buf != NULL);
        for (i = 0; i < n; ++i) buf[i] = '[';
        for (i = 0; i < n; ++i) buf[n + i] = ']';
        t = jsn(s, buf, 2 * n);
        OK(throws_as(s, "json.parse", t, "HostRange", "json.parse: range"));
        free(buf);
        /* a constructed 129-deep tree fails stringify with range */
        {
            size_t mark = j_root_mark(s);
            JValue root = j_array_new(s);
            JValue cur = root;
            j_root_push(s, &root);
            j_root_push(s, &cur);
            for (i = 0; i < 129; ++i) {
                JValue next = j_array_new(s);
                j_root_push(s, &next);
                j_array_push(s, cur, next);
                cur = next;
            }
            OK(throws_as(s, "json.stringify", root, "HostRange",
                         "json.stringify: range"));
            j_root_restore(s, mark);
        }
        /* a 128-deep constructed tree serializes fine */
        {
            size_t mark = j_root_mark(s);
            JValue root = j_array_new(s);
            JValue cur = root;
            JValue out = j_value_null();
            j_root_push(s, &root);
            j_root_push(s, &cur);
            for (i = 0; i < 127; ++i) {
                JValue next = j_array_new(s);
                j_root_push(s, &next);
                j_array_push(s, cur, next);
                cur = next;
            }
            CHECK(call1(s, "json.stringify", root, &out) == JR_OK);
            CHECK(j_string_len(s, out) == 256);
            j_root_restore(s, mark);
        }
    }
    /* stringify_pretty indent domain: 0 / 9 / -1 / huge -> range */
    {
        size_t rtf_root_mark_1280 = j_root_mark(s);
        JValue v = parse_ok(s, "[1]");
        j_root_push(s, &v);
        OK(throws_as2(s, "json.stringify_pretty", v, j_value_int(0),
                      "HostRange", "json.stringify_pretty: range"));
        OK(throws_as2(s, "json.stringify_pretty", v, j_value_int(9),
                      "HostRange", "json.stringify_pretty: range"));
        OK(throws_as2(s, "json.stringify_pretty", v, j_value_int(-1),
                      "HostRange", "json.stringify_pretty: range"));
        OK(throws_as2(s, "json.stringify_pretty", v,
                      parse_ok(s, "100000000000000000000"), "HostRange",
                      "json.stringify_pretty: range"));
        j_root_restore(s, rtf_root_mark_1280);
    }
    /* input byte cap: 16 MiB exactly parses, +1 byte -> range */
    {
        size_t cap = (size_t)J_JSON_MAX_INPUT_BYTES;
        char* big = (char*)malloc(cap + 1);
        CHECK(big != NULL);
        /* a quoted string filling exactly cap bytes */
        big[0] = '"';
        memset(big + 1, 'a', cap - 2);
        big[cap - 1] = '"';
        {
            JValue t = jsn(s, big, cap);
            JValue v = j_value_null();
            CHECK(call1(s, "json.parse", t, &v) == JR_OK);
            CHECK(v.tag == JV_STRING);
            CHECK(j_string_len(s, v) == cap - 2);
        }
        {
            /* cap+1 byte input: quotes + cap-1 content */
            big[0] = '"';
            memset(big + 1, 'a', cap - 1);
            big[cap] = '"';
            JValue t = jsn(s, big, cap + 1);
            JValue valid;
            OK(throws_as(s, "json.parse", t, "HostRange",
                         "json.parse: range"));
            CHECK(call1(s, "json.is_valid", t, &valid) == JR_OK);
            OK(valid.as.b == false); /* is_valid returns false, no throw */
        }
        free(big);
    }
    /* int digit cap: 10000 ok / 10001 -> range; float tokens are exempt
     * from the digit cap but bounded by the token byte cap */
    {
        char* big = (char*)malloc(20016);
        CHECK(big != NULL);
        memset(big, '9', 20016);
        {
            JValue t = jsn(s, big, 10000);
            JValue v = j_value_null();
            CHECK(call1(s, "json.parse", t, &v) == JR_OK);
            CHECK(j_value_is_int(v));
        }
        {
            JValue t = jsn(s, big, 10001);
            OK(throws_as(s, "json.parse", t, "HostRange",
                         "json.parse: range"));
        }
        /* float with 10001 digits: legal (byte cap is the only bound) */
        memset(big, '1', 10001);
        memcpy(big + 10001, "e-10000", 7);
        {
            JValue t = jsn(s, big, 10008);
            JValue v = j_value_null();
            CHECK(call1(s, "json.parse", t, &v) == JR_OK);
            OK(v.tag == JV_FLOAT);
        }
        free(big);
    }
    /* number token byte cap: 65536 ok / 65537 -> range */
    {
        size_t i;
        char* buf = (char*)malloc(65539);
        CHECK(buf != NULL);
        buf[0] = '0';
        buf[1] = '.';
        for (i = 2; i < 65539; ++i) buf[i] = '1';
        {
            JValue t = jsn(s, buf, 65536);
            JValue v = j_value_null();
            CHECK(call1(s, "json.parse", t, &v) == JR_OK);
            OK(v.tag == JV_FLOAT);
        }
        {
            JValue t = jsn(s, buf, 65537);
            OK(throws_as(s, "json.parse", t, "HostRange",
                         "json.parse: range"));
        }
        free(buf);
        /* an int token with 65536 digits hits the digit cap -> range */
        {
            char* ibuf = (char*)malloc(65536);
            CHECK(ibuf != NULL);
            memset(ibuf, '1', 65536);
            {
                JValue t = jsn(s, ibuf, 65536);
                OK(throws_as(s, "json.parse", t, "HostRange",
                             "json.parse: range"));
            }
            free(ibuf);
        }
    }
    /* output cap: a 64 MiB + 1 byte result -> range, no partial string */
    {
        size_t rtf_root_mark_1385 = j_root_mark(s);
        size_t n = (size_t)J_JSON_MAX_OUTPUT_BYTES - 1;
        char* big = (char*)malloc(n);
        JValue t;
        JValue out = j_value_float(-12345.0);
        JResult rc;
        CHECK(big != NULL);
        memset(big, 'a', n);
        t = jsn(s, big, n);
        j_root_push(s, &t);
        rc = call1(s, "json.stringify", t, &out);
        CHECK(rc == JR_ERR_THROWN);
        {
            JValue m = j_throwable_message(s, out);
            CHECK(strcmp(j_string_data(s, m), "json.stringify: range") == 0);
        }
        OK(out.tag != JV_STRING); /* no partial result */
        free(big);
        j_root_restore(s, rtf_root_mark_1385);
    }
    j_rt_free(s);
    printf("rtf_json stringify errors: OK\n");
}

/* ---- group 11: accessor failure channels and *out discipline ---- */

static void test_accessors(void) {
    JState* s = new_core_state(false);
    JValue arr = parse_ok(s, "[1]");
    JValue obj = parse_ok(s, "{\"k\":1}");
    j_root_push(s, &arr);
    j_root_push(s, &obj);
    /* same-reference positives */
    {
        JValue out = j_value_null();
        CHECK(call1(s, "json.as_array", arr, &out) == JR_OK);
        OK(out.as.ptr == arr.as.ptr);
        CHECK(call1(s, "json.as_object", obj, &out) == JR_OK);
        OK(out.as.ptr == obj.as.ptr);
    }
    /* exact bad-arg set from contract 3.9 */
    OK(throws_as(s, "json.as_int", j_value_float(1.0), "HostBadArg",
                 "json.as_int: bad-arg"));
    OK(throws_as(s, "json.as_int", j_value_bool(true), "HostBadArg",
                 "json.as_int: bad-arg"));
    OK(throws_as(s, "json.as_int", js(s, "1"), "HostBadArg",
                 "json.as_int: bad-arg"));
    OK(throws_as(s, "json.as_int", j_value_null(), "HostBadArg",
                 "json.as_int: bad-arg"));
    OK(throws_as(s, "json.as_int", j_array_new(s), "HostBadArg",
                 "json.as_int: bad-arg"));
    OK(throws_as(s, "json.as_string", j_value_int(1), "HostBadArg",
                 "json.as_string: bad-arg"));
    OK(throws_as(s, "json.as_string", j_value_null(), "HostBadArg",
                 "json.as_string: bad-arg"));
    OK(throws_as(s, "json.as_bool", j_value_int(0), "HostBadArg",
                 "json.as_bool: bad-arg"));
    OK(throws_as(s, "json.as_bool", js(s, "true"), "HostBadArg",
                 "json.as_bool: bad-arg"));
    OK(throws_as(s, "json.as_bool", j_value_float(1.0), "HostBadArg",
                 "json.as_bool: bad-arg"));
    OK(throws_as(s, "json.as_array", j_value_null(), "HostBadArg",
                 "json.as_array: bad-arg"));
    OK(throws_as(s, "json.as_array", j_dict_new(s), "HostBadArg",
                 "json.as_array: bad-arg"));
    OK(throws_as(s, "json.as_array", js(s, "x"), "HostBadArg",
                 "json.as_array: bad-arg"));
    OK(throws_as(s, "json.as_object", j_array_new(s), "HostBadArg",
                 "json.as_object: bad-arg"));
    OK(throws_as(s, "json.as_object", j_value_null(), "HostBadArg",
                 "json.as_object: bad-arg"));
    OK(throws_as(s, "json.as_object", js(s, "x"), "HostBadArg",
                 "json.as_object: bad-arg"));
    OK(throws_as(s, "json.as_float", js(s, "x"), "HostBadArg",
                 "json.as_float: bad-arg"));
    OK(throws_as(s, "json.as_float", j_value_bool(false), "HostBadArg",
                 "json.as_float: bad-arg"));
    OK(throws_as(s, "json.as_float", j_value_null(), "HostBadArg",
                 "json.as_float: bad-arg"));
    OK(throws_as(s, "json.as_float", js(s, "x"), "HostBadArg",
                 "json.as_float: bad-arg"));
    OK(throws_as(s, "json.as_float", parse_ok(s, "\"x\""), "HostBadArg",
                 "json.as_float: bad-arg"));
    /* *out discipline: the internal BAD_TAG/ARITY channels never touch the
     * caller's slot; bridged failures deliver the throwable in *out. */
    {
        JValue out = j_value_float(-12345.0);
        JResult rc = call1(s, "json.parse", j_value_int(5), &out);
        CHECK(rc == JR_ERR_BAD_TAG);
        OK(out.tag == JV_FLOAT && out.as.f == -12345.0);
    }
    {
        JValue out = j_value_float(-12345.0);
        JValue fn = jfn(s, "json.kind");
        CHECK(j_function_call(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
        OK(out.tag == JV_FLOAT && out.as.f == -12345.0);
        CHECK(j_function_call(s, fn, NULL, 2, &out) == JR_ERR_ARITY);
        OK(out.tag == JV_FLOAT && out.as.f == -12345.0);
    }
    {
        struct {
            const char* name;
            JValue arg;
            const char* cls;
            const char* msg;
        } cases[] = {
            {"json.stringify", j_set_new(s), "HostUnserializable",
             "json.stringify: unserializable"},
            {"json.as_bool", j_value_int(0), "HostBadArg",
             "json.as_bool: bad-arg"},
            {"json.as_int", j_value_float(1.0), "HostBadArg",
             "json.as_int: bad-arg"},
            {"json.as_float", js(s, "x"), "HostBadArg",
             "json.as_float: bad-arg"},
            {"json.as_string", j_value_int(1), "HostBadArg",
             "json.as_string: bad-arg"},
            {"json.as_array", j_value_null(), "HostBadArg",
             "json.as_array: bad-arg"},
            {"json.as_object", j_array_new(s), "HostBadArg",
             "json.as_object: bad-arg"}
        };
        size_t i;
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            JValue out = j_value_float(-12345.0);
            JResult rc = call1(s, cases[i].name, cases[i].arg, &out);
            JValue cls;
            JValue m;
            CHECK(rc == JR_ERR_THROWN);
            CHECK(j_value_is_throwable(out));
            cls = j_throwable_class(s, out);
            CHECK(j_string_equal(s, j_class_name(s, cls),
                                 js(s, cases[i].cls)));
            m = j_throwable_message(s, out);
            CHECK(j_string_equal(s, m, js(s, cases[i].msg)));
            g_checks++;
        }
        {
            JValue out = j_value_float(-12345.0);
            JResult rc = call2(s, "json.stringify_pretty", j_value_null(),
                               j_value_int(0), &out);
            CHECK(rc == JR_ERR_THROWN);
            OK(out.tag == JV_OBJECT); /* the throwable */
        }
    }
    /* arity: wrong argument counts stay on the internal ARITY channel */
    {
        JValue out = j_value_null();
        JValue fn = jfn(s, "json.kind");
        CHECK(j_function_call(s, fn, NULL, 0, &out) == JR_ERR_ARITY);
        CHECK(j_function_call(s, fn, NULL, 2, &out) == JR_ERR_ARITY);
    }
    j_rt_free(s);
    printf("rtf_json accessors: OK\n");
}

/* ---- group 12: round trips ---- */

static void test_roundtrip(void) {
    JState* s = new_core_state(false);
    const char* docs[] = {
        "null",
        "true",
        "false",
        "0",
        "-0",
        "42",
        "-7",
        "100000000000000000000",
        "1.5",
        "-0.0",
        "1e300",
        "5e-324",
        "\"hi\"",
        "\"\\u0000\\uD83D\\uDE00\"",
        "[]",
        "{}",
        "[1,[2,[3]],{\"a\":[true,null]}]",
        "{\"b\":{\"c\":[1.25,-2e-3]},\"a\":\"x\"}"
    };
    size_t i;
    for (i = 0; i < sizeof(docs) / sizeof(docs[0]); ++i) {
        JValue v1 = parse_ok(s, docs[i]);
        char* text1 = to_json(s, v1);
        JValue v2 = parse_ok(s, text1);
        char* text2 = to_json(s, v2);
        /* stringify(parse(x)) is a fixed point of stringify */
        CHECK(strcmp(text1, text2) == 0);
        free(text1);
        free(text2);
    }
    j_rt_free(s);
    printf("rtf_json roundtrip: OK\n");
}

/* ---- group 13: GC stress (auto GC on + stress) ---- */

static void test_gc_stress(void) {
    JState* s = new_core_state(true);
    size_t mark;
    JValue root;
    char* text;
    j_gc_set_stress(s, true);
    mark = j_root_mark(s);
    root = parse_ok(s,
        "{\"a\":[1,2.5,\"x\\n\",true,null,{\"b\":[-9223372036854775808,"
        "123456789012345678901234567890]}],\"c\":[[[]]]}");
    j_root_push(s, &root);
    /* accessors under stress: root a fresh key before dict lookups */
    {
        size_t rtf_root_mark_1592 = j_root_mark(s);
        JValue key = js(s, "a");
        JValue a = j_value_null();
        JValue arr = j_value_null();
        j_root_push(s, &key);
        CHECK(j_dict_get(s, root, key, &a, NULL) == JR_OK);
        j_root_push(s, &a);
        CHECK(call1(s, "json.as_array", a, &arr) == JR_OK);
        OK(j_array_len(s, arr) == 6);
        /* kind of a nested value under stress */
        expect_kind(s, j_array_get(s, arr, 5), "object");
        j_root_restore(s, rtf_root_mark_1592);
    }
    /* stringify under stress */
    text = to_json(s, root);
    CHECK(strstr(text, "123456789012345678901234567890") != NULL);
    free(text);
    /* pretty under stress */
    {
        JValue out = j_value_null();
        CHECK(call2(s, "json.stringify_pretty", root, j_value_int(2),
                    &out) == JR_OK);
        CHECK(j_string_len(s, out) > 0);
    }
    /* is_valid under stress */
    {
        size_t rtf_root_mark_1616 = j_root_mark(s);
        JValue t = js(s, "{\"k\":[1,2,3]}");
        JValue valid = j_value_null();
        j_root_push(s, &t);
        CHECK(call1(s, "json.is_valid", t, &valid) == JR_OK);
        OK(valid.as.b == true);
        j_root_restore(s, rtf_root_mark_1616);
    }
    /* failure paths under stress: no dangling, no crash */
    OK(throws_as(s, "json.parse", js(s, "[1,]"), "HostBadArg",
                 "json.parse: bad-arg"));
    OK(throws_as(s, "json.stringify", j_tuple_new(s, NULL, 0),
                 "HostUnserializable", "json.stringify: unserializable"));
    {
        size_t rtf_root_mark_1628 = j_root_mark(s);
        JValue cyc = j_array_new(s);
        j_root_push(s, &cyc);
        j_array_push(s, cyc, cyc);
        OK(throws_as(s, "json.stringify", cyc, "HostUnserializable",
                     "json.stringify: unserializable"));
        j_root_restore(s, rtf_root_mark_1628);
    }
    {
        char big[402];
        memset(big, '1', 400);
        big[400] = '\0';
        OK(throws_as(s, "json.as_float", parse_ok(s, big), "HostRange",
                     "json.as_float: range"));
    }
    OK(throws_as(s, "json.as_object", j_array_new(s), "HostBadArg",
                 "json.as_object: bad-arg"));
    /* repeated parse/stringify churn under stress stays stable */
    {
        int i;
        for (i = 0; i < 30; ++i) {
            char* t = to_json(s, root);
            CHECK(t != NULL);
            free(t);
        }
    }
    /* a 16 MiB-boundary parse under stress keeps every element */
    {
        size_t n = 200000;
        char* buf = (char*)malloc(2 * n + 3);
        size_t i;
        JValue t;
        JValue v = j_value_null();
        CHECK(buf != NULL);
        buf[0] = '[';
        for (i = 0; i < n; ++i) {
            buf[1 + 2 * i] = '9';
            buf[2 + 2 * i] = ',';
        }
        buf[1 + 2 * n - 1] = '9';
        buf[1 + 2 * n] = ']';
        t = jsn(s, buf, 1 + 2 * n + 1);
        j_root_push(s, &t);
        CHECK(call1(s, "json.parse", t, &v) == JR_OK);
        OK(v.tag == JV_ARRAY);
        CHECK(j_array_len(s, v) == n);
        {
            JValue out = j_value_null();
            CHECK(call1(s, "json.stringify", v, &out) == JR_OK);
            CHECK(j_string_len(s, out) == 1 + 2 * n + 1);
        }
        j_root_restore(s, mark);
        mark = j_root_mark(s);
        j_root_push(s, &root);
        free(buf);
    }
    j_gc_set_stress(s, false);
    j_root_restore(s, mark);
    /* a second JState in the same process is fully independent */
    {
        JState* s2 = new_core_state(true);
        JValue v = parse_ok(s2, "{\"only\":1}");
        char* t = to_json(s2, v);
        CHECK(strcmp(t, "{\"only\":1}") == 0);
        free(t);
        j_rt_free(s2);
    }
    j_rt_free(s);
    printf("rtf_json gc stress: OK\n");
}

int main(void) {
    test_registry_anchors();
    test_value_model();
    test_identity();
    test_syntax_corpus();
    test_ws_and_bom();
    test_strings();
    test_numbers();
    test_keys_and_order();
    test_stringify_exact();
    test_stringify_errors();
    test_accessors();
    test_roundtrip();
    test_gc_stress();
    printf("rtf_json: all groups passed (%d checks)\n", g_checks);
    return 0;
}
