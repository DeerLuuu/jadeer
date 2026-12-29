/* Self-tests for RN-I-B: .jbc bytecode image save / load / validation.
 *
 * Contract: docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md.
 * Covers header/checksum framing, scalar/container/class/function/throwable
 * roundtrips, identity topology, determinism, load/save negatives, file API
 * mapping, VM execution equivalence and GC stress/root/churn behaviour. */
#include "runtime_internal.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                        \
            exit(1);                                                   \
        }                                                              \
    } while (0)

/* ---- rooted builder helpers ---- */

static JValue g_keep[16384];
static size_t g_keep_n = 0;

static JValue keep(JState* s, JValue v) {
    CHECK(g_keep_n < sizeof(g_keep) / sizeof(g_keep[0]));
    g_keep[g_keep_n] = v;
    j_root_push(s, &g_keep[g_keep_n]);
    g_keep_n++;
    return v;
}

static uint32_t U(JOp op, uint32_t operand) {
    return j_vm_encode_op(op, operand);
}

static JValue mkstr(JState* s, const char* text) {
    JValue v;
    CHECK(j_string_new(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static JValue mkstrn(JState* s, const char* text, size_t len) {
    JValue v;
    CHECK(j_string_new(s, text, len, &v) == JR_OK);
    return v;
}

static JValue S(JState* s, const char* text) {
    return keep(s, mkstr(s, text));
}

static JValue B(JState* s, int64_t n) {
    return keep(s, j_bigint_from_i64(s, n));
}

static JValue P(JState* s, const char* text) {
    JValue v;
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return keep(s, v);
}

static JValue mkfn(JState* s, const char* name, size_t arity,
                   size_t local_count, const JValue* constants,
                   size_t const_count, const uint32_t* code,
                   size_t code_len) {
    JValue nm = mkstr(s, name);
    JValue fn;
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants,
                            const_count, code, code_len, &fn) == JR_OK);
    CHECK(fn.tag == JV_BYTECODE_FN);
    return fn;
}

static void add_fn(JState* s, JValue mod, JValue fn) {
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
}

static JValue sentinel_value(void) {
    JValue v;
    v.tag = JV_BOOL;
    v.as.b = true;
    return v;
}

static uint32_t rd32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const unsigned char* p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void wr32(unsigned char* p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static uint64_t test_fnv(const unsigned char* p, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

static void fix_checksum(unsigned char* p, size_t len) {
    CHECK(len >= 40);
    {
        uint64_t h = test_fnv(p, len - 8);
        for (int i = 0; i < 8; ++i) {
            p[len - 8 + i] = (unsigned char)((h >> (8 * i)) & 0xFF);
        }
    }
}

/* Load must fail with `code`, leave the object count unchanged and leave the
 * output sentinel unwritten. */
static void load_fails(JState* s, const char* bytes, size_t len,
                       JResult code) {
    size_t before = j_gc_object_count(s);
    JValue out = sentinel_value();
    JResult rc = j_bc_load(s, bytes, len, &out);
    if (rc != code) {
        fprintf(stderr, "load error: got %d want %d (len=%zu)\n", (int)rc,
                (int)code, len);
    }
    CHECK(rc == code);
    CHECK(j_gc_object_count(s) == before);
    CHECK(out.tag == JV_BOOL && out.as.b == true);
}

/* Walk the pool records of a well-formed image and return the image offset of
 * the `want_ord`-th (0-based) record with the given tag; its body is at
 * offset+5. Returns 0 when not found. */
static size_t find_record(const unsigned char* p, size_t len, unsigned tag,
                          size_t want_ord) {
    uint32_t pc = rd32(p + 16);
    uint32_t flags = rd32(p + 12);
    size_t end = len - ((flags & 1u) ? 8 : 0);
    size_t pos = 32;
    size_t seen = 0;
    for (uint32_t i = 0; i < pc; ++i) {
        unsigned t = p[pos];
        uint32_t bl = rd32(p + pos + 1);
        if (t == tag) {
            if (seen == want_ord) return pos;
            seen++;
        }
        pos += 5 + (size_t)bl;
        CHECK(pos <= end);
    }
    return 0;
}

static void keep_bytes(char** bytes, size_t* len, JState* s, JValue mod) {
    JResult rc;
    *bytes = NULL;
    *len = 0;
    rc = j_bc_save(s, mod, bytes, len);
    if (rc != JR_OK) fprintf(stderr, "save failed rc=%d\n", (int)rc);
    CHECK(rc == JR_OK);
    CHECK(*bytes != NULL && *len >= 40);
}

static void expect_roundtrip_bytes(JState* s, JValue mod, char** bytes,
                                   size_t* len) {
    char* b2 = NULL;
    size_t l2 = 0;
    keep_bytes(&b2, &l2, s, mod);
    CHECK(l2 == *len && memcmp(b2, *bytes, *len) == 0);
    j_bc_free(b2);
}

/* VM v3 loader interning canonicalizes duplicate-content name strings, so a
 * hand-built module (which may hold two distinct equal strings) can re-save
 * to a shorter canonical image.  The contract's save/load invariant for the
 * canonicalized graph is that the next save is byte-identical. */
static void expect_saved_bytes_equivalent(JState* s, JValue loaded,
                                          const char* b3, size_t l3,
                                          const char* bytes, size_t len) {
    if (l3 == len && memcmp(b3, bytes, len) == 0) return;
    {
        JValue l2 = sentinel_value();
        char* b4 = NULL;
        size_t l4 = 0;
        CHECK(j_bc_load(s, b3, l3, &l2) == JR_OK);
        CHECK(j_bc_save(s, l2, &b4, &l4) == JR_OK);
        CHECK(l4 == l3 && memcmp(b4, b3, l3) == 0);
        keep(s, l2);
        j_bc_free(b4);
    }
}

/* ---- Header, framing, checksum and minimal module ---- */

static void test_header_minimal(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "minmod")));
    char* bytes = NULL;
    size_t len = 0;
    keep_bytes(&bytes, &len, s, mod);

    CHECK(len >= 40);
    CHECK(memcmp(bytes, "JADEERBC", 8) == 0);
    CHECK(rd32((const unsigned char*)bytes + 8) == 3);
    CHECK(rd32((const unsigned char*)bytes + 12) == 1);
    {
        uint32_t pc = rd32((const unsigned char*)bytes + 16);
        uint32_t ri = rd32((const unsigned char*)bytes + 20);
        CHECK(pc >= 2);
        CHECK(ri == pc - 1); /* post-order: module record emitted last */
        CHECK(rd32((const unsigned char*)bytes + 24) == 0);
        CHECK(rd32((const unsigned char*)bytes + 28) == 0);
        CHECK(rd64((const unsigned char*)bytes + len - 8) ==
              test_fnv((const unsigned char*)bytes, len - 8));
    }
    expect_roundtrip_bytes(s, mod, &bytes, &len);

    /* Load returns an ordinary module handle whose name/registries match. */
    {
        JValue loaded = sentinel_value();
        CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
        CHECK(loaded.tag == JV_OBJECT && loaded.as.ptr != NULL);
        CHECK(((JGcObject*)loaded.as.ptr)->kind == OBJ_MODULE);
        CHECK(j_vm_module_function_count(s, loaded) == 0);
        CHECK(j_vm_module_global_count(s, loaded) == 0);
        {
            JModule* m = (JModule*)loaded.as.ptr;
            JValue want = mkstr(s, "minmod");
            CHECK(m->name != NULL);
            JValue got;
            got.tag = JV_STRING;
            got.as.ptr = m->name;
            CHECK(j_string_equal(s, got, want));
        }
        char* b3 = NULL;
        size_t l3 = 0;
        CHECK(j_bc_save(s, loaded, &b3, &l3) == JR_OK);
        expect_saved_bytes_equivalent(s, loaded, b3, l3, bytes, len);
        j_bc_free(b3);
        keep(s, loaded);
    }

    /* flags.bit0 == 0 is accepted by the loader. */
    {
        size_t nlen = len - 8;
        unsigned char* no_cs = (unsigned char*)malloc(nlen);
        CHECK(no_cs != NULL);
        memcpy(no_cs, bytes, nlen);
        wr32(no_cs + 12, 0);
        {
            JValue l = sentinel_value();
            CHECK(j_bc_load(s, (const char*)no_cs, nlen, &l) == JR_OK);
            CHECK(l.tag == JV_OBJECT);
            keep(s, l);
        }
        /* Unknown flag bit -> BAD_VERSION. */
        wr32(no_cs + 12, 2);
        load_fails(s, (const char*)no_cs, nlen, JR_ERR_BAD_VERSION);
        wr32(no_cs + 12, 0);
        /* Reserved header words must be zero. */
        wr32(no_cs + 24, 1);
        load_fails(s, (const char*)no_cs, nlen, JR_ERR_BAD_VERSION);
        wr32(no_cs + 24, 0);
        wr32(no_cs + 28, 1);
        load_fails(s, (const char*)no_cs, nlen, JR_ERR_BAD_VERSION);
        wr32(no_cs + 28, 0);
        /* Magic, version and short header are BAD_VERSION. */
        no_cs[0] ^= 1;
        load_fails(s, (const char*)no_cs, nlen, JR_ERR_BAD_VERSION);
        no_cs[0] ^= 1;
        /* VM v3 (D-01): only version 3 is accepted; v0/v1/v2 are rejected. */
        wr32(no_cs + 8, 2);
        load_fails(s, (const char*)no_cs, nlen, JR_ERR_BAD_VERSION);
        wr32(no_cs + 8, 1);
        load_fails(s, (const char*)no_cs, nlen, JR_ERR_BAD_VERSION);
        wr32(no_cs + 8, 0);
        load_fails(s, (const char*)no_cs, nlen, JR_ERR_BAD_VERSION);
        wr32(no_cs + 8, 3);
        {
            char tiny[31];
            memset(tiny, 0, sizeof tiny);
            memcpy(tiny, "JADEERBC", 8);
            load_fails(s, tiny, 20, JR_ERR_BAD_VERSION);
            load_fails(s, tiny, 31, JR_ERR_BAD_VERSION);
        }
        /* pool_count over the ceiling and truncated framing. */
        wr32(no_cs + 16, (uint32_t)(J_BC_MAX_POOL + 1));
        load_fails(s, (const char*)no_cs, nlen, JR_ERR_BAD_ENCODING);
        wr32(no_cs + 16, rd32((const unsigned char*)bytes + 16));
        wr32(no_cs + 20, rd32((const unsigned char*)bytes + 16));
        load_fails(s, (const char*)no_cs, nlen, JR_ERR_BAD_ENCODING);
        wr32(no_cs + 20, rd32((const unsigned char*)bytes + 20));
        /* Trailing garbage (with the no-checksum form the region must be
         * exactly filled by pool_count records). */
        {
            unsigned char* with_garbage =
                (unsigned char*)malloc(nlen + 3);
            CHECK(with_garbage != NULL);
            memcpy(with_garbage, no_cs, nlen);
            with_garbage[nlen] = 0;
            with_garbage[nlen + 1] = 0;
            with_garbage[nlen + 2] = 0;
            load_fails(s, (const char*)with_garbage, nlen + 3,
                       JR_ERR_BAD_ENCODING);
            free(with_garbage);
        }
        free(no_cs);
    }
    /* Corrupt checksum byte -> BAD_ENCODING (before record parsing). */
    {
        char* copy = (char*)malloc(len);
        CHECK(copy != NULL);
        memcpy(copy, bytes, len);
        copy[len - 1] ^= 0x01;
        load_fails(s, copy, len, JR_ERR_BAD_ENCODING);
        memcpy(copy, bytes, len);
        copy[len - 9] ^= 0x01; /* payload byte without fixing checksum */
        load_fails(s, copy, len, JR_ERR_BAD_ENCODING);
        /* Truncated image: checksum flag set but bytes missing. */
        load_fails(s, bytes, len - 1, JR_ERR_BAD_ENCODING);
        load_fails(s, bytes, len - 8, JR_ERR_BAD_ENCODING);
        load_fails(s, bytes, 32, JR_ERR_BAD_ENCODING);
        /* Missing checksum entirely: len<40 with bit0 -> BAD_ENCODING. */
        load_fails(s, bytes, 36, JR_ERR_BAD_ENCODING);
        free(copy);
    }
    /* Body length off by one and unknown tags. */
    {
        unsigned char* copy = (unsigned char*)malloc(len);
        CHECK(copy != NULL);
        memcpy(copy, bytes, len);
        /* First record starts at offset 32: tag | u32 body_len. */
        wr32(copy + 33, rd32(copy + 33) + 1);
        fix_checksum(copy, len);
        load_fails(s, (const char*)copy, len, JR_ERR_BAD_ENCODING);
        memcpy(copy, bytes, len);
        copy[32] = 0x0B;
        fix_checksum(copy, len);
        load_fails(s, (const char*)copy, len, JR_ERR_BAD_ENCODING);
        memcpy(copy, bytes, len);
        copy[32] = 0xFF;
        fix_checksum(copy, len);
        load_fails(s, (const char*)copy, len, JR_ERR_BAD_ENCODING);
        free(copy);
    }
    /* Memory load over the image ceiling reports RANGE before parsing, and a
     * NULL buffer with len 0 is just a short (BAD_VERSION) image. */
    {
        size_t before = j_gc_object_count(s);
        JValue out = sentinel_value();
        char dummy = 0;
        CHECK(j_bc_load(s, &dummy, J_BC_MAX_IMAGE_BYTES + 1, &out) ==
              JR_ERR_RANGE);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(j_gc_object_count(s) == before);
        CHECK(j_bc_load(s, NULL, 0, &out) == JR_ERR_BAD_VERSION);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
    }
    j_bc_free(bytes);
    j_rt_free(s);
    printf("header_minimal: OK\n");
}

/* ---- Scalars, containers, cycles and identity topology ---- */

static void test_values_roundtrip(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue k[32];
    size_t nk = 0;

    /* Scalars. */
    k[nk++] = j_value_null();
    k[nk++] = j_value_bool(true);
    k[nk++] = j_value_bool(false);
    {
        uint64_t bits = UINT64_C(0x7FF8000000001234);
        double d;
        memcpy(&d, &bits, sizeof d);
        k[nk++] = j_value_float(d); /* NaN with a payload */
    }
    k[nk++] = j_value_float(-0.0);
    k[nk++] = j_value_float(1.5);
    k[nk++] = B(s, 0);
    k[nk++] = B(s, 1);
    k[nk++] = B(s, -1);
    k[nk++] = P(s, "2147483648");
    k[nk++] = P(s, "1000000000000000000000000000000");
    k[nk++] = keep(s, mkstrn(s, "a\0b", 3));
    k[nk++] = keep(s, mkstr(s, "h\xC3\xA9llo"));

    /* Containers, cycles and shared identities. */
    JValue shared = keep(s, mkstr(s, "shared"));
    JValue twin = keep(s, mkstr(s, "shared")); /* equal bytes, other object */
    JValue arr_self = keep(s, j_array_new(s));
    j_array_push(s, arr_self, arr_self);
    JValue dict = keep(s, j_dict_new(s));
    {
        bool ins = false;
        CHECK(j_dict_put(s, dict, B(s, 2), arr_self, &ins) == JR_OK);
        CHECK(j_dict_put(s, dict, shared, B(s, 9), &ins) == JR_OK);
        CHECK(j_dict_put(s, dict, B(s, 1), twin, &ins) == JR_OK);
    }
    JValue setv = keep(s, j_set_new(s));
    {
        bool ins = false;
        CHECK(j_set_add(s, setv, B(s, 3), &ins) == JR_OK);
        CHECK(j_set_add(s, setv, B(s, 1), &ins) == JR_OK);
        CHECK(j_set_add(s, setv, B(s, 2), &ins) == JR_OK);
    }
    JValue empty_t = keep(s, j_tuple_new(s, NULL, 0));
    {
        JValue items[2];
        items[0] = empty_t;
        items[1] = arr_self;
        JValue t = keep(s, j_tuple_new(s, items, 2));
        JValue arr2 = keep(s, j_array_new(s));
        j_array_push(s, arr2, t);
        JValue ar3 = keep(s, j_array_new(s));
        JValue cyc_items[1];
        cyc_items[0] = ar3;
        {
            JValue cyc = keep(s, j_tuple_new(s, cyc_items, 1));
            j_array_push(s, ar3, cyc); /* tuple -> array -> same tuple */
            k[nk++] = cyc;
        }
    }
    k[nk++] = arr_self;
    k[nk++] = shared;
    k[nk++] = shared; /* same pointer twice */
    k[nk++] = twin;
    k[nk++] = dict;
    k[nk++] = setv;
    k[nk++] = empty_t;
    {
        JValue items[2];
        items[0] = empty_t;
        items[1] = arr_self;
        k[nk++] = keep(s, j_tuple_new(s, items, 2));
    }
    CHECK(nk <= 32);

    uint32_t code[2];
    code[0] = U(JO_LOAD_CONST, 0);
    code[1] = U(JO_RET, 0);
    JValue fn = keep(s, mkfn(s, "values", 0, 0, k, nk, code, 2));
    JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "vals")));
    j_vm_function_set_home(s, fn, mod);
    add_fn(s, mod, fn);

    char* bytes = NULL;
    size_t len = 0;
    keep_bytes(&bytes, &len, s, mod);
    expect_roundtrip_bytes(s, mod, &bytes, &len);

    JValue loaded = sentinel_value();
    CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
    keep(s, loaded);
    CHECK(j_vm_module_function_count(s, loaded) == 1);
    JValue lfn = j_vm_module_function_at(s, loaded, 0);
    CHECK(j_vm_function_const_count(s, lfn) == nk);
    /* Scalars. */
    for (size_t i = 0; i < 6; ++i) {
        JValue got = j_vm_function_const_at(s, lfn, i);
        CHECK(got.tag == k[i].tag);
        if (k[i].tag == JV_FLOAT) {
            uint64_t a, b;
            memcpy(&a, &k[i].as.f, 8);
            memcpy(&b, &got.as.f, 8);
            CHECK(a == b);
        } else if (k[i].tag == JV_BOOL) {
            CHECK(got.as.b == k[i].as.b);
        }
    }
    for (size_t i = 6; i < 13; ++i) {
        JValue got = j_vm_function_const_at(s, lfn, i);
        CHECK(got.tag == k[i].tag);
        CHECK(j_value_equal(s, got, k[i]));
        if (k[i].tag == JV_STRING) {
            CHECK(j_string_len(s, got) == j_string_len(s, k[i]));
            CHECK(memcmp(j_string_data(s, got), j_string_data(s, k[i]),
                         j_string_len(s, k[i])) == 0);
        }
    }
    /* Index map: 13 is the cycle tuple; 14 arr_self; 15 shared; 16 shared;
     * 17 twin; 18 dict; 19 set; 20 empty tuple; 21 tuple(empty,arr). */
    {
        JValue ctup = j_vm_function_const_at(s, lfn, 13);
        CHECK(ctup.tag == JV_TUPLE && j_tuple_len(s, ctup) == 1);
        JValue arr2 = j_tuple_get(s, ctup, 0);
        CHECK(arr2.tag == JV_ARRAY && j_array_len(s, arr2) == 1);
        JValue t2 = j_array_get(s, arr2, 0);
        CHECK(t2.tag == JV_TUPLE && t2.as.ptr == ctup.as.ptr);
    }
    {
        JValue a = j_vm_function_const_at(s, lfn, 14);
        CHECK(a.tag == JV_ARRAY && j_array_len(s, a) == 1);
        CHECK(j_array_get(s, a, 0).tag == JV_ARRAY);
        CHECK(j_array_get(s, a, 0).as.ptr == a.as.ptr);
    }
    {
        JValue sh1 = j_vm_function_const_at(s, lfn, 15);
        JValue sh2 = j_vm_function_const_at(s, lfn, 16);
        JValue tw = j_vm_function_const_at(s, lfn, 17);
        CHECK(sh1.as.ptr == sh2.as.ptr);
        CHECK(sh1.as.ptr != tw.as.ptr);
        CHECK(j_string_equal(s, sh1, tw));
    }
    {
        JValue d = j_vm_function_const_at(s, lfn, 18);
        JValue keys = keep(s, j_dict_keys(s, d));
        CHECK(d.tag == JV_DICT && j_dict_len(s, d) == 3);
        CHECK(j_array_len(s, keys) == 3);
        {
            JValue k0 = j_array_get(s, keys, 0);
            JValue k1 = j_array_get(s, keys, 1);
            JValue k2 = j_array_get(s, keys, 2);
            JValue two = B(s, 2);
            CHECK(j_value_equal(s, k0, two));
            CHECK(j_string_equal(s, k1,
                                 j_vm_function_const_at(s, lfn, 15)));
            CHECK(j_value_equal(s, k2, B(s, 1)));
        }
        {
            JValue v0, v1, v2;
            bool found = false;
            CHECK(j_dict_get(s, d, B(s, 2), &v0, &found) == JR_OK && found);
            CHECK(v0.tag == JV_ARRAY &&
                  v0.as.ptr == j_vm_function_const_at(s, lfn, 14).as.ptr);
            CHECK(j_dict_get(s, d, j_vm_function_const_at(s, lfn, 15),
                             &v1, &found) == JR_OK && found);
            CHECK(j_value_equal(s, v1, B(s, 9)));
            CHECK(j_dict_get(s, d, B(s, 1), &v2, &found) == JR_OK && found);
            CHECK(v2.as.ptr == j_vm_function_const_at(s, lfn, 17).as.ptr);
        }
    }
    {
        JValue st = j_vm_function_const_at(s, lfn, 19);
        JValue items = keep(s, j_set_items(s, st));
        CHECK(st.tag == JV_SET && j_set_len(s, st) == 3);
        {
            /* Insertion order 3,1,2 (bigints). */
            const char* want[3] = {"3", "1", "2"};
            for (size_t i = 0; i < 3; ++i) {
                int64_t v = 0;
                CHECK(j_bigint_to_i64(s, j_array_get(s, items, i), &v) ==
                      JR_OK);
                char buf[16];
                snprintf(buf, sizeof buf, "%lld", (long long)v);
                CHECK(strcmp(buf, want[i]) == 0);
            }
        }
    }
    {
        JValue tup = j_vm_function_const_at(s, lfn, 21);
        JValue emp = j_vm_function_const_at(s, lfn, 20);
        CHECK(tup.tag == JV_TUPLE && j_tuple_len(s, tup) == 2);
        CHECK(j_tuple_get(s, tup, 0).as.ptr == emp.as.ptr);
        CHECK(j_tuple_get(s, tup, 0).tag == JV_TUPLE &&
              j_tuple_len(s, j_tuple_get(s, tup, 0)) == 0);
        CHECK(j_tuple_get(s, tup, 1).as.ptr ==
              j_vm_function_const_at(s, lfn, 14).as.ptr);
    }
    /* Roundtrip of the loaded module is byte-identical. */
    {
        char* b3 = NULL;
        size_t l3 = 0;
        CHECK(j_bc_save(s, loaded, &b3, &l3) == JR_OK);
        CHECK(l3 == len && memcmp(b3, bytes, len) == 0);
        j_bc_free(b3);
    }
    j_bc_free(bytes);
    j_rt_free(s);
    printf("values_roundtrip: OK\n");
}

static JValue run_fn_ok(JState* s, JValue fn, const JValue* args,
                        size_t argc) {
    JValue out;
    out.tag = JV_INT;
    out.as.ptr = NULL;
    {
        JResult rc = j_vm_run(s, fn, args, argc, &out);
        if (rc != JR_OK) {
            JVmErrorInfo e;
            j_vm_last_error(s, &e);
            fprintf(stderr, "j_vm_run rc=%d ip=%zu\n", (int)rc, e.ip);
            if (e.fn.tag == JV_BYTECODE_FN) {
                JValue nn = j_vm_function_name(s, e.fn);
                fprintf(stderr, "  fn=%.*s\n", (int)j_string_len(s, nn),
                        j_string_data(s, nn));
            }
        }
        CHECK(rc == JR_OK);
    }
    return out;
}

static JValue make_class(JState* s, const char* name, JValue base,
                         const char* const* fields, size_t nf) {
    JValue names[16];
    JValue nm = mkstr(s, name);
    CHECK(nf <= 16);
    for (size_t i = 0; i < nf; ++i) names[i] = S(s, fields[i]);
    return keep(s, j_class_new(s, nm, base, names, nf));
}

/* ---- Classes, methods, traits, interfaces, statics, globals ---- */

static void test_classes_methods(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "cmod")));
    JValue iface = make_class(s, "IFace", j_value_null(), NULL, 0);
    j_class_set_interface(s, iface);
    {
        const char* f[1] = {"x"};
        JValue base = make_class(s, "CBase", j_value_null(), f, 1);
        JValue tn[1];
        tn[0] = S(s, "T1");
        j_class_set_trait_names(s, base, tn, 1);
        JValue sn[2];
        sn[0] = S(s, "s1");
        sn[1] = S(s, "s2");
        j_class_set_static_table(s, base, sn, 2);
        j_class_set_static_value(s, base, 0, B(s, 5));
        const char* f2[1] = {"y"};
        JValue der = make_class(s, "CDer", base, f2, 1);
        JValue ifs[1];
        ifs[0] = iface;
        j_class_set_interfaces(s, der, ifs, 1);
        JValue tn2[1];
        tn2[0] = S(s, "T2");
        j_class_set_trait_names(s, der, tn2, 1);
        JValue sn2[1];
        sn2[0] = S(s, "own");
        j_class_set_static_table(s, der, sn2, 1);
        JValue abs = make_class(s, "CAbs", j_value_null(), NULL, 0);
        j_class_set_abstract(s, abs);

        /* Bytecode methods. */
        uint32_t rc1[2];
        rc1[0] = U(JO_LOAD_CONST, 0);
        rc1[1] = U(JO_RET, 0);
        JValue k1[1];
        k1[0] = B(s, 1);
        JValue bm = keep(s, mkfn(s, "CBase::m", 1, 1, k1, 1, rc1, 2));
        j_vm_function_set_home(s, bm, mod);
        JValue k2[1];
        k2[0] = B(s, 2);
        JValue dm = keep(s, mkfn(s, "CDer::m", 1, 1, k2, 1, rc1, 2));
        j_vm_function_set_home(s, dm, mod);
        JValue sk[1];
        sk[0] = S(s, "m");
        uint32_t sc[4];
        sc[0] = U(JO_LOAD_LOCAL, 0);
        sc[1] = U(JO_LOAD_METHOD, 0);
        sc[2] = U(JO_CALL, 0);
        sc[3] = U(JO_RET, 0);
        uint32_t smc[4];
        smc[0] = U(JO_LOAD_LOCAL, 0);
        smc[1] = U(JO_LOAD_SUPER, 0);
        smc[2] = U(JO_CALL, 0);
        smc[3] = U(JO_RET, 0);
        JValue sm = keep(s, mkfn(s, "CDer::sm", 1, 1, sk, 1, smc, 4));
        j_vm_function_set_super_target(s, sm, base);
        j_vm_function_set_home(s, sm, mod);
        {
            JValue bn[1];
            JValue bf[1];
            bn[0] = S(s, "m");
            bf[0] = bm;
            j_class_set_method_table(s, base, bn, bf, 1);
            JValue dn[2];
            JValue df[2];
            dn[0] = S(s, "m");
            dn[1] = S(s, "sm");
            df[0] = dm;
            df[1] = sm;
            j_class_set_method_table(s, der, dn, df, 2);
        }
        /* Module registry functions. */
        JValue mk[1];
        mk[0] = S(s, "m");
        uint32_t ec[4];
        ec[0] = U(JO_LOAD_LOCAL, 0);
        ec[1] = U(JO_LOAD_METHOD, 0);
        ec[2] = U(JO_CALL, 0);
        ec[3] = U(JO_RET, 0);
        JValue entry =
            keep(s, mkfn(s, "call_m_entry", 1, 1, mk, 1, ec, 4));
        j_vm_function_set_home(s, entry, mod);
        add_fn(s, mod, entry);
        JValue sk2[1];
        sk2[0] = S(s, "sm");
        JValue sentry =
            keep(s, mkfn(s, "call_sm_entry", 1, 1, sk2, 1, ec, 4));
        j_vm_function_set_home(s, sentry, mod);
        add_fn(s, mod, sentry);
        JValue ck[2];
        ck[0] = der;
        ck[1] = S(s, "m");
        uint32_t cc[5];
        cc[0] = U(JO_LOAD_CONST, 0);
        cc[1] = U(JO_NEW_OBJECT, 0);
        cc[2] = U(JO_LOAD_METHOD, 1);
        cc[3] = U(JO_CALL, 0);
        cc[4] = U(JO_RET, 0);
        JValue make_der =
            keep(s, mkfn(s, "make_der", 0, 0, ck, 2, cc, 5));
        j_vm_function_set_home(s, make_der, mod);
        add_fn(s, mod, make_der);
        JValue rk[9];
        rk[0] = base;
        rk[1] = der;
        rk[2] = iface;
        rk[3] = abs;
        rk[4] = bm;
        rk[5] = dm;
        rk[6] = sm;
        rk[7] = entry;
        rk[8] = sentry;
        uint32_t nr[2];
        nr[0] = U(JO_LOAD_NULL, 0);
        nr[1] = U(JO_RET, 0);
        JValue refs_fn =
            keep(s, mkfn(s, "refs", 0, 0, rk, 9, nr, 2));
        j_vm_function_set_home(s, refs_fn, mod);
        add_fn(s, mod, refs_fn);
        /* Globals: values are NOT serialized. */
        {
            size_t slot = 0;
            j_vm_module_add_global(s, mod, S(s, "g1"), &slot);
            CHECK(slot == 0);
            j_vm_module_add_global(s, mod, S(s, "g2"), &slot);
            CHECK(slot == 1);
            j_vm_module_set_global(s, mod, 1, B(s, 99));
        }

        /* Pre-save execution reference. */
        JValue bobj = keep(s, j_object_new(s, base));
        JValue dobj = keep(s, j_object_new(s, der));
        {
            JValue args[1];
            JValue got;
            args[0] = bobj;
            got = run_fn_ok(s, entry, args, 1);
            CHECK(got.tag == JV_INT);
            {
                int64_t v = 0;
                CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 1);
            }
            args[0] = dobj;
            got = run_fn_ok(s, entry, args, 1);
            CHECK(got.tag == JV_INT);
            {
                int64_t v = 0;
                CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 2);
            }
            got = run_fn_ok(s, sentry, args, 1);
            CHECK(got.tag == JV_INT);
            {
                int64_t v = 0;
                CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 1);
            }
        }
        char* bytes = NULL;
        size_t len = 0;
        keep_bytes(&bytes, &len, s, mod);
        expect_roundtrip_bytes(s, mod, &bytes, &len);
        JValue loaded = sentinel_value();
        CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
        keep(s, loaded);
        CHECK(j_vm_module_function_count(s, loaded) == 4);
        {
            JValue l_entry = j_vm_module_function_at(s, loaded, 0);
            JValue l_sentry = j_vm_module_function_at(s, loaded, 1);
            JValue l_make = j_vm_module_function_at(s, loaded, 2);
            JValue l_refs = j_vm_module_function_at(s, loaded, 3);
            JValue l_base = j_vm_function_const_at(s, l_refs, 0);
            JValue l_der = j_vm_function_const_at(s, l_refs, 1);
            JValue l_iface = j_vm_function_const_at(s, l_refs, 2);
            JValue l_abs = j_vm_function_const_at(s, l_refs, 3);
            JValue l_bm = j_vm_function_const_at(s, l_refs, 4);
            JValue l_dm = j_vm_function_const_at(s, l_refs, 5);
            JValue l_sm = j_vm_function_const_at(s, l_refs, 6);
            /* Class metadata. */
            CHECK(j_class_field_count(s, l_base) == 1);
            CHECK(j_class_field_count(s, l_der) == 2);
            CHECK(j_class_is_abstract(s, l_abs));
            CHECK(j_class_is_interface(s, l_iface));
            CHECK(j_class_is_kind(s, l_der, l_base));
            CHECK(j_class_implements(s, l_der, l_iface));
            CHECK(j_class_find_method(s, l_base, S(s, "m")).as.ptr ==
                  l_bm.as.ptr);
            CHECK(j_class_find_method(s, l_der, S(s, "m")).as.ptr ==
                  l_dm.as.ptr);
            CHECK(j_class_find_method(s, l_der, S(s, "sm")).as.ptr ==
                  l_sm.as.ptr);
            CHECK(j_vm_function_super_target(s, l_sm).as.ptr ==
                  l_base.as.ptr);
            CHECK(j_vm_function_home(s, l_dm).as.ptr == loaded.as.ptr);
            {
                JClass* cb = (JClass*)l_base.as.ptr;
                JClass* cd = (JClass*)l_der.as.ptr;
                CHECK(cb->trait_count == 1 && cd->trait_count == 1);
                {
                    JValue tb;
                    JValue td;
                    tb.tag = JV_STRING;
                    tb.as.ptr = cb->trait_names[0];
                    td.tag = JV_STRING;
                    td.as.ptr = cd->trait_names[0];
                    CHECK(j_string_equal(s, tb, mkstr(s, "T1")));
                    CHECK(j_string_equal(s, td, mkstr(s, "T2")));
                }
                CHECK(cb->static_count == 2 && cd->static_count == 1);
            }
            {
                JValue owner = j_value_null();
                size_t slot = 999;
                bool found = false;
                CHECK(j_class_static_index(s, l_der, S(s, "s1"), &owner,
                                           &slot, &found) == JR_OK);
                CHECK(found && owner.as.ptr == l_base.as.ptr && slot == 0);
                CHECK(j_class_static_at(s, l_base, 0).tag == JV_NULL);
                CHECK(j_class_static_at(s, l_base, 1).tag == JV_NULL);
                CHECK(j_class_static_at(s, l_der, 0).tag == JV_NULL);
            }
            /* Globals: names survive, values are JV_NULL. */
            CHECK(j_vm_module_global_count(s, loaded) == 2);
            {
                size_t os = 999;
                bool found = false;
                CHECK(j_vm_module_global_index(s, loaded, S(s, "g1"), &os,
                                               &found) == JR_OK);
                CHECK(found && os == 0);
                CHECK(j_vm_module_global_index(s, loaded, S(s, "g2"), &os,
                                               &found) == JR_OK);
                CHECK(found && os == 1);
                CHECK(j_vm_module_global_at(s, loaded, 0).tag == JV_NULL);
                CHECK(j_vm_module_global_at(s, loaded, 1).tag == JV_NULL);
            }
            /* Loaded classes execute equivalently through the loaded bytecode. */
            {
                JValue lb = keep(s, j_object_new(s, l_base));
                JValue ld = keep(s, j_object_new(s, l_der));
                JValue args[1];
                JValue got;
                args[0] = lb;
                got = run_fn_ok(s, l_entry, args, 1);
                CHECK(got.tag == JV_INT);
                {
                    int64_t v = 0;
                    CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 1);
                }
                args[0] = ld;
                got = run_fn_ok(s, l_entry, args, 1);
                {
                    int64_t v = 0;
                    CHECK(got.tag == JV_INT);
                    CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 2);
                }
                got = run_fn_ok(s, l_sentry, args, 1);
                {
                    int64_t v = 0;
                    CHECK(got.tag == JV_INT);
                    CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 1);
                }
                got = run_fn_ok(s, l_make, NULL, 0);
                CHECK(got.tag == JV_INT);
                {
                    int64_t v = 0;
                    CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 2);
                }
            }
            /* save(load(save(M))) == save(M) */
            {
                char* b3 = NULL;
                size_t l3 = 0;
                CHECK(j_bc_save(s, loaded, &b3, &l3) == JR_OK);
                expect_saved_bytes_equivalent(s, loaded, b3, l3, bytes, len);
                j_bc_free(b3);
            }
        }
        j_bc_free(bytes);
    }
    j_rt_free(s);
    printf("classes_methods: OK\n");
}

/* ---- Function full field roundtrip, recursion, variadic, line/ex tables ---- */

static void test_functions_full(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "fmod")));
    JValue cls = make_class(s, "FCls", j_value_null(), NULL, 0);

    /* full: arity 2, 4 locals, line table, EXCEPT + FINALLY entries. */
    JValue kf[3];
    kf[0] = j_value_null();
    kf[1] = cls;
    kf[2] = B(s, 0);
    uint32_t cf[2];
    cf[0] = U(JO_LOAD_CONST, 2);
    cf[1] = U(JO_RET, 0);
    JValue full = keep(s, mkfn(s, "full", 2, 4, kf, 3, cf, 2));
    {
        uint32_t lines[2];
        lines[0] = 7;
        lines[1] = 8;
        j_vm_function_set_line_table(s, full, lines);
    }
    {
        JVmExEntry ex[2];
        memset(ex, 0, sizeof ex);
        ex[0].start = 0;
        ex[0].end = 1;
        ex[0].handler = 1;
        ex[0].kind = (uint32_t)JVX_EXCEPT;
        ex[0].cls_const = 0; /* null wildcard */
        ex[1].start = 1;
        ex[1].end = 2;
        ex[1].handler = 1;
        ex[1].kind = (uint32_t)JVX_FINALLY;
        ex[1].cls_const = 0;
        j_vm_function_set_ex_table(s, full, ex, 2);
    }
    j_vm_function_set_home(s, full, mod);
    add_fn(s, mod, full);

    /* supfn: super_target carries a class reference. */
    {
        JValue ks[1];
        uint32_t nr[2];
        ks[0] = cls;
        nr[0] = U(JO_LOAD_NULL, 0);
        nr[1] = U(JO_RET, 0);
        JValue sup = keep(s, mkfn(s, "supfn", 1, 1, ks, 1, nr, 2));
        j_vm_function_set_super_target(s, sup, cls);
        j_vm_function_set_home(s, sup, mod);
        add_fn(s, mod, sup);
    }
    /* varfn: variadic tail slot [arity-1]. */
    {
        uint32_t cv[2];
        cv[0] = U(JO_LOAD_LOCAL, 1);
        cv[1] = U(JO_RET, 0);
        JValue var = keep(s, mkfn(s, "varfn", 2, 2, NULL, 0, cv, 2));
        j_vm_function_set_variadic(s, var);
        j_vm_function_set_home(s, var, mod);
        add_fn(s, mod, var);
    }
    /* rec: constant 0 is the function itself (self-recursive constant pool). */
    {
        JValue kr[3];
        uint32_t cr[14];
        kr[0] = j_value_null();
        kr[1] = B(s, 0);
        kr[2] = B(s, 1);
        cr[0] = U(JO_LOAD_LOCAL, 0);
        cr[1] = U(JO_LOAD_CONST, 1);
        cr[2] = U(JO_CMP_GT, 0);
        cr[3] = U(JO_JUMP_IF_FALSE, 12);
        cr[4] = U(JO_LOAD_LOCAL, 0);
        cr[5] = U(JO_LOAD_CONST, 2);
        cr[6] = U(JO_SUB, 0);
        cr[7] = U(JO_STORE_LOCAL, 0);
        cr[8] = U(JO_LOAD_CONST, 0);
        cr[9] = U(JO_LOAD_LOCAL, 0);
        cr[10] = U(JO_CALL, 1);
        cr[11] = U(JO_RET, 0);
        cr[12] = U(JO_LOAD_CONST, 2);
        cr[13] = U(JO_RET, 0);
        JValue rec = keep(s, mkfn(s, "rec", 1, 1, kr, 3, cr, 14));
        j_vm_function_set_const(s, rec, 0, rec);
        j_vm_function_set_home(s, rec, mod);
        add_fn(s, mod, rec);
    }
    /* Pre-save execution. */
    {
        JValue args[3];
        JValue got;
        args[0] = B(s, 4);
        got = run_fn_ok(s, j_vm_module_function_at(s, mod, 3), args, 1);
        {
            int64_t v = 0;
            CHECK(got.tag == JV_INT);
            CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 1);
        }
        args[0] = B(s, 1);
        args[1] = B(s, 2);
        args[2] = B(s, 3);
        got = run_fn_ok(s, j_vm_module_function_at(s, mod, 2), args, 3);
        CHECK(got.tag == JV_TUPLE && j_tuple_len(s, got) == 2);
        {
            int64_t a = 0;
            int64_t b = 0;
            CHECK(j_bigint_to_i64(s, j_tuple_get(s, got, 0), &a) == JR_OK &&
                  a == 2);
            CHECK(j_bigint_to_i64(s, j_tuple_get(s, got, 1), &b) == JR_OK &&
                  b == 3);
        }
    }
    char* bytes = NULL;
    size_t len = 0;
    keep_bytes(&bytes, &len, s, mod);
    expect_roundtrip_bytes(s, mod, &bytes, &len);
    JValue loaded = sentinel_value();
    CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
    keep(s, loaded);
    CHECK(j_vm_module_function_count(s, loaded) == 4);
    {
        JValue lf = j_vm_module_function_at(s, loaded, 0);
        JValue ls = j_vm_module_function_at(s, loaded, 1);
        JValue lv = j_vm_module_function_at(s, loaded, 2);
        JValue lr = j_vm_module_function_at(s, loaded, 3);
        JValue lcls;
        CHECK(j_vm_function_arity(s, lf) == 2);
        CHECK(j_vm_function_local_count(s, lf) == 4);
        CHECK(j_vm_function_const_count(s, lf) == 3);
        CHECK(j_vm_function_code_len(s, lf) == 2);
        CHECK(!j_vm_function_is_variadic(s, lf));
        CHECK(j_vm_function_is_validated(s, lf));
        CHECK(j_vm_function_home(s, lf).as.ptr == loaded.as.ptr);
        CHECK(j_vm_function_super_target(s, lf).tag == JV_NULL);
        CHECK(j_vm_function_const_at(s, lf, 0).tag == JV_NULL);
        lcls = j_vm_function_const_at(s, lf, 1);
        CHECK(lcls.tag == JV_OBJECT);
        CHECK(((JGcObject*)lcls.as.ptr)->kind == OBJ_CLASS);
        {
            JValue nm = j_class_name(s, lcls);
            CHECK(j_string_equal(s, nm, mkstr(s, "FCls")));
        }
        {
            int64_t v = 0;
            CHECK(j_bigint_to_i64(s, j_vm_function_const_at(s, lf, 2), &v) ==
                  JR_OK);
            CHECK(v == 0);
        }
        {
            JBytecodeFunction* bf = (JBytecodeFunction*)lf.as.ptr;
            CHECK(bf->code != NULL && bf->code_len == 2);
            CHECK(bf->code[0] == U(JO_LOAD_CONST, 2));
            CHECK(bf->code[1] == U(JO_RET, 0));
            CHECK(bf->line_table != NULL);
            CHECK(bf->line_table[0] == 7 && bf->line_table[1] == 8);
            CHECK(bf->ex_count == 2 && bf->ex_table != NULL);
            CHECK(bf->ex_table[0].start == 0 &&
                  bf->ex_table[0].end == 1 &&
                  bf->ex_table[0].handler == 1 &&
                  bf->ex_table[0].kind == 0 &&
                  bf->ex_table[0].cls_const == 0);
            CHECK(bf->ex_table[1].start == 1 &&
                  bf->ex_table[1].end == 2 &&
                  bf->ex_table[1].handler == 1 &&
                  bf->ex_table[1].kind == 1 &&
                  bf->ex_table[1].cls_const == 0);
        }
        /* super_target is restored and points at the loaded class handle. */
        CHECK(!j_vm_function_is_variadic(s, ls));
        CHECK(j_vm_function_is_validated(s, ls));
        CHECK(j_vm_function_home(s, ls).as.ptr == loaded.as.ptr);
        CHECK(j_vm_function_super_target(s, ls).as.ptr == lcls.as.ptr);
        CHECK(j_vm_function_const_at(s, ls, 0).as.ptr == lcls.as.ptr);
        /* Variadic flag and execution. */
        CHECK(j_vm_function_is_variadic(s, lv));
        CHECK(j_vm_function_is_validated(s, lv));
        CHECK(j_vm_function_home(s, lv).as.ptr == loaded.as.ptr);
        {
            JValue args[3];
            JValue got;
            args[0] = B(s, 1);
            args[1] = B(s, 2);
            args[2] = B(s, 3);
            got = run_fn_ok(s, lv, args, 3);
            CHECK(got.tag == JV_TUPLE && j_tuple_len(s, got) == 2);
        }
        /* Recursive self-reference survives as identity and stays callable. */
        CHECK(j_vm_function_const_at(s, lr, 0).as.ptr == lr.as.ptr);
        CHECK(j_vm_function_is_validated(s, lr));
        {
            JValue arg = B(s, 4);
            JValue got = run_fn_ok(s, lr, &arg, 1);
            int64_t v = 0;
            CHECK(got.tag == JV_INT);
            CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 1);
        }
        {
            char* b3 = NULL;
            size_t l3 = 0;
            CHECK(j_bc_save(s, loaded, &b3, &l3) == JR_OK);
            expect_saved_bytes_equivalent(s, loaded, b3, l3, bytes, len);
            j_bc_free(b3);
        }
    }
    j_bc_free(bytes);
    j_rt_free(s);
    printf("functions_full: OK\n");
}

/* ---- Throwable chains and instance (enum singleton) identity ---- */

static void test_throwables_instances(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "tmod")));
    const char* f[2] = {"a", "b"};
    JValue cls = make_class(s, "TCls", j_value_null(), f, 2);
    JValue e1 = keep(s, j_object_new(s, cls));
    JValue e2 = keep(s, j_object_new(s, cls));
    j_object_set(s, e1, 0, B(s, 1));
    j_object_set(s, e1, 1, S(s, "x"));
    j_object_set(s, e2, 0, e1);
    JValue t3 = keep(s, j_throwable_new(s, cls, j_value_null(),
                                        j_value_null()));
    JValue t2 = keep(s, j_throwable_new(s, cls, S(s, "m2"), t3));
    JValue t1 = keep(s, j_throwable_new(s, cls, j_value_null(), t2));
    JValue k[9];
    k[0] = t1;
    k[1] = t2;
    k[2] = t3;
    k[3] = e1;
    k[4] = e2;
    k[5] = cls;
    k[6] = S(s, "m2");
    k[7] = e1;
    k[8] = t2;
    uint32_t code[2];
    code[0] = U(JO_LOAD_NULL, 0);
    code[1] = U(JO_RET, 0);
    JValue fn = keep(s, mkfn(s, "tvals", 0, 0, k, 9, code, 2));
    j_vm_function_set_home(s, fn, mod);
    add_fn(s, mod, fn);
    char* bytes = NULL;
    size_t len = 0;
    keep_bytes(&bytes, &len, s, mod);
    expect_roundtrip_bytes(s, mod, &bytes, &len);
    JValue loaded = sentinel_value();
    CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
    keep(s, loaded);
    JValue lfn = j_vm_module_function_at(s, loaded, 0);
    {
        JValue lt1 = j_vm_function_const_at(s, lfn, 0);
        JValue lt2 = j_vm_function_const_at(s, lfn, 1);
        JValue lt3 = j_vm_function_const_at(s, lfn, 2);
        JValue le1 = j_vm_function_const_at(s, lfn, 3);
        JValue le2 = j_vm_function_const_at(s, lfn, 4);
        JValue lcls = j_vm_function_const_at(s, lfn, 5);
        JValue lmsg = j_vm_function_const_at(s, lfn, 6);
        JValue le1b = j_vm_function_const_at(s, lfn, 7);
        JValue lt2b = j_vm_function_const_at(s, lfn, 8);
        CHECK(j_value_is_throwable(lt1));
        CHECK(j_value_is_throwable(lt2));
        CHECK(j_value_is_throwable(lt3));
        CHECK(j_throwable_class(s, lt1).as.ptr == lcls.as.ptr);
        CHECK(j_throwable_class(s, lt2).as.ptr == lcls.as.ptr);
        CHECK(j_throwable_class(s, lt3).as.ptr == lcls.as.ptr);
        CHECK(j_throwable_message(s, lt1).tag == JV_NULL);
        CHECK(j_string_equal(s, j_throwable_message(s, lt2), lmsg));
        CHECK(j_throwable_message(s, lt3).tag == JV_NULL);
        CHECK(j_throwable_cause(s, lt1).as.ptr == lt2.as.ptr);
        CHECK(j_throwable_cause(s, lt2).as.ptr == lt3.as.ptr);
        CHECK(j_throwable_cause(s, lt3).tag == JV_NULL);
        CHECK(lt2.as.ptr == lt2b.as.ptr);
        /* Instances: fields, shared identity, cycles via field references. */
        CHECK(le1.tag == JV_OBJECT && le2.tag == JV_OBJECT);
        CHECK(((JGcObject*)le1.as.ptr)->kind == OBJ_OBJECT);
        CHECK(j_object_class(s, le1).as.ptr == lcls.as.ptr);
        CHECK(j_object_field_count(s, le1) == 2);
        {
            int64_t v = 0;
            CHECK(j_bigint_to_i64(s, j_object_get(s, le1, 0), &v) == JR_OK);
            CHECK(v == 1);
        }
        CHECK(j_string_equal(s, j_object_get(s, le1, 1), mkstr(s, "x")));
        CHECK(j_object_get(s, le2, 0).as.ptr == le1.as.ptr);
        CHECK(le1.as.ptr == le1b.as.ptr);
        CHECK(((JClass*)lcls.as.ptr)->field_count == 2);
    }
    {
        char* b3 = NULL;
        size_t l3 = 0;
        CHECK(j_bc_save(s, loaded, &b3, &l3) == JR_OK);
        expect_saved_bytes_equivalent(s, loaded, b3, l3, bytes, len);
        j_bc_free(b3);
    }
    j_bc_free(bytes);
    j_rt_free(s);
    printf("throwables_instances: OK\n");
}

/* ---- Save: serializable-set rejections, zero side effects ---- */

static JResult native_noop(JState* s, const JValue* args, size_t argc,
                           JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_null();
    return JR_OK;
}

static JValue module_with_const(JState* s, JValue value) {
    JValue mod = j_vm_module_new(s, mkstr(s, "emod"));
    JValue k[1];
    uint32_t code[2];
    JValue fn;
    JValue nm;
    k[0] = value;
    code[0] = U(JO_LOAD_NULL, 0);
    code[1] = U(JO_RET, 0);
    nm = mkstr(s, "holder");
    CHECK(j_vm_function_new(s, nm, 0, 0, k, 1, code, 2, &fn) == JR_OK);
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    return mod;
}

static void expect_save_unserializable(JState* s, JValue mod) {
    size_t before = j_gc_object_count(s);
    char* sentinel = (char*)&before;
    char* out = sentinel;
    size_t out_len = (size_t)0x12345678u;
    JResult rc = j_bc_save(s, mod, &out, &out_len);
    CHECK(rc == JR_ERR_UNSERIALIZABLE);
    CHECK(out == sentinel);
    CHECK(out_len == (size_t)0x12345678u);
    CHECK(j_gc_object_count(s) == before);
}

static void test_save_errors(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* Native function, callable, bound method and task constants stay
     * unserializable; JV_INT is a scalar now (positive case below). */
    {
        JValue nf = keep(s, j_function_new(
                                s, mkstr(s, "native"), 0, false, native_noop));
        expect_save_unserializable(s, keep(s, module_with_const(s, nf)));
        {
            JValue cal = keep(s, j_callable_from_function(s, nf));
            expect_save_unserializable(s, keep(s, module_with_const(s, cal)));
        }
        {
            uint32_t code[2];
            code[0] = U(JO_LOAD_NULL, 0);
            code[1] = U(JO_RET, 0);
            JValue bfn = keep(s, mkfn(s, "bmeth", 0, 0, NULL, 0, code, 2));
            JValue bm = keep(s, j_lang_bound_method_new(s, bfn, B(s, 1)));
            expect_save_unserializable(s, keep(s, module_with_const(s, bm)));
        }
        {
            uint32_t code[2];
            JValue tfn;
            JValue nmm = mkstr(s, "taskfn");
            JValue task;
            code[0] = U(JO_LOAD_NULL, 0);
            code[1] = U(JO_RET, 0);
            CHECK(j_vm_function_new(s, nmm, 0, 0, NULL, 0, code, 2, &tfn) ==
                  JR_OK);
            CHECK(j_task_new(s, tfn, NULL, 0, &task) == JR_OK);
            expect_save_unserializable(
                s, keep(s, module_with_const(s, task)));
        }
        {
            /* JV_INT constant: saves per occurrence as a 0x03 record and
             * loads back as the immediate (same value). */
            JValue iv = j_value_int((int64_t)-42);
            char* b2 = NULL;
            size_t l2 = 0;
            JValue m2 = keep(s, module_with_const(s, iv));
            CHECK(j_bc_save(s, m2, &b2, &l2) == JR_OK);
            JValue lm2 = sentinel_value();
            CHECK(j_bc_load(s, b2, l2, &lm2) == JR_OK);
            keep(s, lm2);
            JValue lfn = j_vm_module_function_at(s, lm2, 0);
            CHECK(j_vm_function_const_at(s, lfn, 0).tag == JV_INT);
            CHECK(j_vm_function_const_at(s, lfn, 0).as.i == -42);
            j_bc_free(b2);
        }
    }
    /* A native method in a class method table makes the class unserializable. */
    {
        JValue nf = keep(s, j_function_new(
                                s, mkstr(s, "nmeth"), 0, false, native_noop));
        JValue cls = make_class(s, "NCls", j_value_null(), NULL, 0);
        JValue nm[1];
        nm[0] = S(s, "m");
        j_class_set_method_table(s, cls, nm, &nf, 1);
        expect_save_unserializable(s, keep(s, module_with_const(s, cls)));
    }
    /* Function with home == JV_NULL, and a function owned by another module. */
    {
        JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "hm1")));
        uint32_t code[2];
        code[0] = U(JO_LOAD_NULL, 0);
        code[1] = U(JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "nohome", 0, 0, NULL, 0, code, 2));
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        expect_save_unserializable(s, mod);
    }
    {
        JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "hm2")));
        JValue other = keep(s, j_vm_module_new(s, mkstr(s, "other")));
        uint32_t code[2];
        code[0] = U(JO_LOAD_NULL, 0);
        code[1] = U(JO_RET, 0);
        JValue fn = keep(s, mkfn(s, "foreign", 0, 0, NULL, 0, code, 2));
        j_vm_function_set_home(s, fn, other);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        expect_save_unserializable(s, mod);
    }
    /* A rejected save does not poison later saves; j_bc_free(NULL) is a no-op. */
    {
        JValue good = keep(s, j_vm_module_new(s, mkstr(s, "good")));
        char* b = NULL;
        size_t l = 0;
        CHECK(j_bc_save(s, good, &b, &l) == JR_OK);
        CHECK(b != NULL && l >= 40);
        j_bc_free(b);
        j_bc_free(NULL);
    }
    j_rt_free(s);
    printf("save_errors: OK\n");
}

/* ---- Load negatives by mutating a valid image ---- */

static size_t record_index_at(const unsigned char* p, size_t len, size_t off) {
    uint32_t pc = rd32(p + 16);
    uint32_t flags = rd32(p + 12);
    size_t end = len - ((flags & 1u) ? 8 : 0);
    size_t pos = 32;
    for (uint32_t i = 0; i < pc; ++i) {
        size_t bl;
        if (pos == off) return (size_t)i;
        bl = rd32(p + pos + 1);
        pos += 5 + bl;
        CHECK(pos <= end);
    }
    return (size_t)-1;
}

static void test_load_errors(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "lierr")));
    JValue cls;
    {
        const char* f[1] = {"a"};
        cls = make_class(s, "LC", j_value_null(), f, 1);
    }
    JValue k[5];
    k[0] = cls;
    k[1] = B(s, 7);
    k[2] = S(s, "abc");
    k[3] = j_value_bool(true);
    k[4] = keep(s, j_array_new(s));
    {
        JValue items[1];
        items[0] = B(s, 9);
        k[4] = keep(s, j_tuple_new(s, items, 1));
    }
    JValue fn;
    {
        uint32_t code[2];
        code[0] = U(JO_LOAD_CONST, 1);
        code[1] = U(JO_RET, 0);
        JValue nm = mkstr(s, "lf");
        CHECK(j_vm_function_new(s, nm, 1, 1, k, 5, code, 2, &fn) == JR_OK);
        j_vm_function_set_home(s, fn, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    }
    char* bytes = NULL;
    size_t len = 0;
    keep_bytes(&bytes, &len, s, mod);
    const unsigned char* ub = (const unsigned char*)bytes;
    {
        JValue loaded = sentinel_value();
        CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
        keep(s, loaded);
        /* A valid load still roundtrips after all the negative probes below. */
    }
    /* Header/checksum mutations. */
    {
        unsigned char* c = (unsigned char*)malloc(len);
        CHECK(c != NULL);
        memcpy(c, bytes, len);
        /* version 0 / 1 / 2 are all rejected in VM v3 */
        wr32(c + 8, 0);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_VERSION);
        wr32(c + 8, 1);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_VERSION);
        wr32(c + 8, 2);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_VERSION);
        wr32(c + 8, 3);
        /* unknown flag bit */
        wr32(c + 12, rd32(c + 12) | 2u);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_VERSION);
        wr32(c + 12, 1);
        /* reserved word */
        wr32(c + 28, 0x80000000u);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_VERSION);
        wr32(c + 28, 0);
        /* corrupt checksum */
        c[len - 3] ^= 0x80;
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        /* wrong magic */
        c[7] ^= 0x01;
        load_fails(s, (const char*)c, len, JR_ERR_BAD_VERSION);
        memcpy(c, bytes, len);
        /* Truncation */
        load_fails(s, (const char*)c, len - 1, JR_ERR_BAD_ENCODING);
        load_fails(s, (const char*)c, len - 9, JR_ERR_BAD_ENCODING);
        free(c);
    }

    /* Structural mutations with a repaired checksum. */
    {
        size_t off;
        unsigned char* c = (unsigned char*)malloc(len);
        CHECK(c != NULL);
        memcpy(c, bytes, len);
        /* unknown pool tag */
        c[32] = 0x0B;
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        /* record body_len increased by one (framing no longer adds up) */
        wr32(c + 33, rd32(c + 33) + 1);
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        /* declared string length larger than the record remaining bytes */
        off = find_record(c, len, 0x04, 0);
        CHECK(off != 0);
        wr32(c + off + 5, 0xFFFFFFFFu);
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        /* invalid UTF-8 in a string record */
        wr32(c + off + 5,
             rd32((const unsigned char*)bytes + off + 5));
        c[off + 5 + 4] = 0xFF;
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        /* BOOL body value 2 */
        off = find_record(c, len, 0x01, 0);
        CHECK(off != 0);
        c[off + 5] = 2;
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        /* BIGINT sign 2 and nlimbs 0 */
        off = find_record(c, len, 0x03, 0);
        CHECK(off != 0);
        c[off + 5] = 2;
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        c[off + 5] = 0;
        wr32(c + off + 6, 0);
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        /* Function name_ref out of range and of the wrong record type. */
        off = find_record(c, len, 0x0A, 0);
        CHECK(off != 0);
        {
            size_t big_off = find_record(c, len, 0x03, 0);
            size_t big_idx = record_index_at(c, len, big_off);
            CHECK(big_idx != (size_t)-1);
            wr32(c + off + 5, (uint32_t)big_idx);
            fix_checksum(c, len);
            load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
            memcpy(c, bytes, len);
        }
        wr32(c + off + 5, 0xFFFFFFFEu);
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        /* Function local_count < arity. */
        wr32(c + off + 5 + 8, 0);
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        /* Function flags unknown bit (bit3). */
        c[off + 5 + 12] |= 8;
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        /* Unknown OBJECT subtype and class flags unknown bits. */
        {
            size_t clo = find_record(c, len, 0x09, 0);
            CHECK(clo != 0);
            c[clo + 5] = 0x7F;
            fix_checksum(c, len);
            load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
            memcpy(c, bytes, len);
            c[clo + 5 + 17] |= 8; /* class flags bit3..7 must be zero */
            fix_checksum(c, len);
            load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
            memcpy(c, bytes, len);
            /* Base chain cycle: a class whose base is itself. */
            {
                size_t cidx = record_index_at(c, len, clo);
                CHECK(cidx != (size_t)-1);
                wr32(c + clo + 5 + 4, (uint32_t)cidx);
                fix_checksum(c, len);
                load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
                memcpy(c, bytes, len);
            }
        }
        /* root_index must point at the (single) module record. */
        wr32(c + 20, 0);
        fix_checksum(c, len);
        load_fails(s, (const char*)c, len, JR_ERR_BAD_ENCODING);
        memcpy(c, bytes, len);
        free(c);
    }
    /* Immutable tuple self-cycle (L11) and a legal mutable cycle comparison. */
    {
        JValue tmod = keep(s, j_vm_module_new(s, mkstr(s, "tupleimg")));
        JValue arr = keep(s, j_array_new(s));
        JValue tup = keep(s, j_tuple_new(s, &arr, 1));
        j_array_push(s, arr, tup); /* legal cycle: tuple -> array -> tuple */
        JValue tk[1];
        uint32_t tc[2];
        tk[0] = tup;
        tc[0] = U(JO_LOAD_NULL, 0);
        tc[1] = U(JO_RET, 0);
        JValue tfn = keep(s, mkfn(s, "tfn", 0, 0, tk, 1, tc, 2));
        j_vm_function_set_home(s, tfn, tmod);
        add_fn(s, tmod, tfn);
        char* tb = NULL;
        size_t tl = 0;
        keep_bytes(&tb, &tl, s, tmod);
        {
            JValue l = sentinel_value();
            CHECK(j_bc_load(s, tb, tl, &l) == JR_OK);
            keep(s, l);
        }
        {
            size_t toff = find_record((const unsigned char*)tb, tl, 0x06, 0);
            size_t tidx = record_index_at((const unsigned char*)tb, tl, toff);
            unsigned char* c = (unsigned char*)malloc(tl);
            CHECK(toff != 0 && tidx != (size_t)-1);
            CHECK(c != NULL);
            memcpy(c, tb, tl);
            wr32(c + toff + 5 + 4, (uint32_t)tidx); /* tuple element = itself */
            fix_checksum(c, tl);
            load_fails(s, (const char*)c, tl, JR_ERR_BAD_ENCODING);
            free(c);
        }
        {
            /* variadic flag on an arity-0 function is rejected (a variadic
             * function needs a tail slot, arity >= 1). */
            size_t foff = find_record((const unsigned char*)tb, tl, 0x0A, 0);
            unsigned char* c = (unsigned char*)malloc(tl);
            CHECK(foff != 0 && c != NULL);
            memcpy(c, tb, tl);
            c[foff + 5 + 12] |= 1; /* flags.bit0 = variadic on arity 0 */
            fix_checksum(c, tl);
            load_fails(s, (const char*)c, tl, JR_ERR_BAD_ENCODING);
            free(c);
        }
        j_bc_free(tb);
    }
    /* Non-canonical BIGINT limbs (high zero limb) are silently normalized. */
    {
        size_t off = find_record(ub, len, 0x03, 0);
        CHECK(off != 0);
        {
            uint32_t bl = rd32(ub + off + 1);
            size_t nlen = len + 4;
            unsigned char* c = (unsigned char*)malloc(nlen);
            size_t body = off + 5;
            CHECK(bl == 9); /* sign + nlimbs + one 32-bit limb */
            CHECK(c != NULL);
            memcpy(c, bytes, body);
            wr32(c + off + 1, bl + 4);
            c[body] = 0;
            wr32(c + body + 1, 2);
            memcpy(c + body + 5, ub + body + 5, 4); /* limb 7 */
            wr32(c + body + 9, 0);                  /* high zero limb */
            memcpy(c + body + 13, ub + body + 9, len - (body + 9));
            fix_checksum(c, nlen);
            {
                JValue l = sentinel_value();
                CHECK(j_bc_load(s, (const char*)c, nlen, &l) == JR_OK);
                keep(s, l);
                {
                    JValue lfn = j_vm_module_function_at(s, l, 0);
                    JValue got = j_vm_function_const_at(s, lfn, 1);
                    int64_t v = 0;
                    CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 7);
                }
                {
                    char* nb = NULL;
                    size_t nl = 0;
                    CHECK(j_bc_save(s, l, &nb, &nl) == JR_OK);
                    CHECK(nl == len && memcmp(nb, bytes, len) == 0);
                    j_bc_free(nb);
                }
            }
            free(c);
        }
    }
    /* Invalid VM code hidden inside the image is caught by equivalent
     * validation (L12) while slot operands are deliberately not checked (V9). */
    {
        /* 0x51 is the first reserved opcode after CALL_SUPER (0x50). */
        const uint32_t bad_v1[1] = {0x51000000u};
        const uint32_t bad_v2[1] = {U(JO_ARRAY_PUSH, 1)};
        const uint32_t bad_v3[1] = {U(JO_LOAD_CONST, 0)};
        const uint32_t ok_v9[2] = {U(JO_GET_FIELD, 0x00FFFFFFu),
                                   U(JO_RET, 0)};
        for (int which = 0; which < 4; ++which) {
            JValue m2 = keep(s, j_vm_module_new(s, mkstr(s, "vcode")));
            const uint32_t* bad = bad_v1;
            size_t badn = 1;
            JValue badfn;
            if (which == 1) bad = bad_v2;
            if (which == 2) bad = bad_v3;
            if (which == 3) {
                bad = ok_v9;
                badn = 2;
            }
            badfn = keep(s, mkfn(s, "badfn", 0, 0, NULL, 0, bad, badn));
            j_vm_function_set_home(s, badfn, m2);
            if (which == 3) {
                CHECK(j_vm_module_add_function(s, m2, badfn) == JR_OK);
            } else {
                /* Reachable through a constant; not registered (add_function
                 * would validate and reject it). */
                JValue okk[1];
                uint32_t okc[2];
                okk[0] = badfn;
                okc[0] = U(JO_LOAD_NULL, 0);
                okc[1] = U(JO_RET, 0);
                JValue outer = keep(s, mkfn(s, "outer", 0, 0, okk, 1, okc, 2));
                j_vm_function_set_home(s, outer, m2);
                add_fn(s, m2, outer);
            }
            {
                char* b2 = NULL;
                size_t l2 = 0;
                keep_bytes(&b2, &l2, s, m2);
                if (which == 3) {
                    JValue l = sentinel_value();
                    CHECK(j_bc_load(s, b2, l2, &l) == JR_OK);
                    keep(s, l);
                } else {
                    load_fails(s, b2, l2, JR_ERR_BAD_ENCODING);
                }
                j_bc_free(b2);
            }
        }
    }
    j_bc_free(bytes);
    j_rt_free(s);
    printf("load_errors: OK\n");
}

/* ---- File API and RN-G error mapping ---- */

static void test_file_api(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);
    const char* path = "rnib_tmp_test.jbc";
    remove(path);
    JValue mod = keep(s, j_vm_module_new(s, mkstr(s, "filemod")));
    {
        /* one function + one global so the file roundtrip is non-empty */
        uint32_t code[2];
        JValue k[1];
        JValue fn;
        JValue nm = mkstr(s, "ff");
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_RET, 0);
        k[0] = B(s, 42);
        CHECK(j_vm_function_new(s, nm, 0, 0, k, 1, code, 2, &fn) == JR_OK);
        j_vm_function_set_home(s, fn, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        {
            size_t slot = 0;
            j_vm_module_add_global(s, mod, S(s, "g"), &slot);
            CHECK(slot == 0);
        }
    }
    {
        char* bytes = NULL;
        size_t len = 0;
        keep_bytes(&bytes, &len, s, mod);
        CHECK(j_bc_save_file(s, mod, path, strlen(path)) == JR_OK);
        /* The written file is byte-identical to the memory image. */
        {
            FILE* fp = fopen(path, "rb");
            long fsize;
            CHECK(fp != NULL);
            CHECK(fseek(fp, 0, SEEK_END) == 0);
            fsize = ftell(fp);
            CHECK(fsize >= 0 && (size_t)fsize == len);
            CHECK(fseek(fp, 0, SEEK_SET) == 0);
            {
                char* fbuf = (char*)malloc(len);
                CHECK(fbuf != NULL);
                CHECK(fread(fbuf, 1, len, fp) == len);
                CHECK(memcmp(fbuf, bytes, len) == 0);
                free(fbuf);
            }
            fclose(fp);
        }
        /* load_file returns a fresh module equivalent to the memory path. */
        {
            JValue lf = sentinel_value();
            CHECK(j_bc_load_file(s, path, strlen(path), &lf) == JR_OK);
            CHECK(lf.tag == JV_OBJECT && lf.as.ptr != NULL);
            CHECK(j_vm_module_function_count(s, lf) == 1);
            CHECK(j_vm_module_global_count(s, lf) == 1);
            keep(s, lf);
            {
                JValue got = run_fn_ok(s, j_vm_module_function_at(s, lf, 0),
                                       NULL, 0);
                int64_t v = 0;
                CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 42);
            }
            {
                char* b2 = NULL;
                size_t l2 = 0;
                CHECK(j_bc_save(s, lf, &b2, &l2) == JR_OK);
                expect_saved_bytes_equivalent(s, lf, b2, l2, bytes, len);
                j_bc_free(b2);
            }
        }
        j_bc_free(bytes);
    }
    /* Path-key violations are BAD_ARG (before any OS call) for both APIs. */
    {
        JValue out = sentinel_value();
        size_t before = j_gc_object_count(s);
        static const char emb[3] = {'a', '\0', 'b'};
        static const unsigned char invu[2] = {0xFFu, 0xFEu};
        const char* inv = (const char*)invu;
        CHECK(j_bc_load_file(s, "", 0, &out) == JR_ERR_BAD_ARG);
        CHECK(j_bc_load_file(s, emb, 3, &out) == JR_ERR_BAD_ARG);
        CHECK(j_bc_load_file(s, inv, 2, &out) == JR_ERR_BAD_ARG);
        CHECK(j_bc_save_file(s, mod, "", 0) == JR_ERR_BAD_ARG);
        CHECK(j_bc_save_file(s, mod, emb, 3) == JR_ERR_BAD_ARG);
        CHECK(j_bc_save_file(s, mod, inv, 2) == JR_ERR_BAD_ARG);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(j_gc_object_count(s) == before);
        {
            char* longpath = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 1);
            CHECK(longpath != NULL);
            memset(longpath, 'a', J_PLATFORM_MAX_TEXT_BYTES + 1);
            CHECK(j_bc_load_file(s, longpath, J_PLATFORM_MAX_TEXT_BYTES + 1,
                                 &out) == JR_ERR_BAD_ARG);
            CHECK(j_bc_save_file(s, mod, longpath,
                                 J_PLATFORM_MAX_TEXT_BYTES + 1) ==
                  JR_ERR_BAD_ARG);
            CHECK(out.tag == JV_BOOL && out.as.b == true);
            free(longpath);
        }
        /* A bad path is reported before save's unserializable error. */
        {
            JValue nf = keep(s, j_function_new(
                                    s, mkstr(s, "native"), 0, false, native_noop));
            JValue badmod = keep(s, module_with_const(s, nf));
            CHECK(j_bc_save_file(s, badmod, "", 0) == JR_ERR_BAD_ARG);
        }
    }
    /* Missing file -> NOT_FOUND; write to a directory -> IO. */
    {
        JValue out = sentinel_value();
        const char* missing = "rnib_definitely_missing_98765.jbc";
        CHECK(j_bc_load_file(s, missing, strlen(missing), &out) ==
              JR_ERR_NOT_FOUND);
        CHECK(out.tag == JV_BOOL && out.as.b == true);
        CHECK(j_bc_save_file(s, mod, ".", 1) == JR_ERR_IO);
    }
    /* Corrupt file -> BAD_ENCODING; a >64MiB file -> RANGE. */
    {
        char* bytes = NULL;
        size_t len = 0;
        keep_bytes(&bytes, &len, s, mod);
        bytes[len - 2] ^= 0x40;
        CHECK(j_fs_write_file(s, "rnib_tmp_bad.jbc",
                              strlen("rnib_tmp_bad.jbc"), bytes, len) ==
              JR_OK);
        {
            JValue out = sentinel_value();
            CHECK(j_bc_load_file(s, "rnib_tmp_bad.jbc",
                                 strlen("rnib_tmp_bad.jbc"), &out) ==
                  JR_ERR_BAD_ENCODING);
            CHECK(out.tag == JV_BOOL && out.as.b == true);
        }
        remove("rnib_tmp_bad.jbc");
        j_bc_free(bytes);
        {
            size_t big = J_BC_MAX_IMAGE_BYTES + 1;
            char* zeros = (char*)calloc(big, 1);
            CHECK(zeros != NULL);
            CHECK(j_fs_write_file(s, "rnib_tmp_big.jbc", 16, zeros, big) ==
                  JR_OK);
            free(zeros);
            {
                JValue out = sentinel_value();
                CHECK(j_bc_load_file(s, "rnib_tmp_big.jbc", 16, &out) ==
                      JR_ERR_RANGE);
                CHECK(out.tag == JV_BOOL && out.as.b == true);
            }
            remove("rnib_tmp_big.jbc");
        }
    }
    remove(path);
    j_rt_free(s);
    printf("file_api: OK\n");
}

/* ---- GC: stress load, zero-allocation save, roots, churn ---- */

static void build_gc_image(JState* s, char** out_bytes, size_t* out_len) {
    JValue mod = j_vm_module_new(s, mkstr(s, "gcimg"));
    JValue cls = make_class(s, "GCCls", j_value_null(), NULL, 0);
    JValue nm[1];
    JValue m;
    JValue arr;
    JValue fn;
    nm[0] = S(s, "m");
    {
        JValue k[1];
        uint32_t code[2];
        k[0] = B(s, 5);
        code[0] = U(JO_LOAD_CONST, 0);
        code[1] = U(JO_RET, 0);
        m = mkfn(s, "GCCls::m", 1, 1, k, 1, code, 2);
        j_vm_function_set_home(s, m, mod);
        j_class_set_method_table(s, cls, nm, &m, 1);
    }
    arr = j_array_new(s);
    j_array_push(s, arr, arr); /* self cycle */
    {
        JValue k[3];
        uint32_t code[2];
        k[0] = cls;
        k[1] = arr;
        k[2] = S(s, "label");
        code[0] = U(JO_LOAD_NULL, 0);
        code[1] = U(JO_RET, 0);
        fn = mkfn(s, "gcfn", 0, 0, k, 3, code, 2);
        j_vm_function_set_home(s, fn, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        CHECK(j_bc_save(s, mod, out_bytes, out_len) == JR_OK);
    }
}

static JValue method_caller_gc(JState* s) {
    JValue k[1];
    uint32_t code[4];
    JValue fn;
    k[0] = S(s, "m");
    code[0] = U(JO_LOAD_LOCAL, 0);
    code[1] = U(JO_LOAD_METHOD, 0);
    code[2] = U(JO_CALL, 0);
    code[3] = U(JO_RET, 0);
    fn = mkfn(s, "gc_call", 1, 1, k, 1, code, 4);
    return keep(s, fn);
}

static void test_gc(void) {
    char* bytes = NULL;
    size_t len = 0;
    {
        g_keep_n = 0;
        JState* a = j_rt_new();
        CHECK(a != NULL);
        build_gc_image(a, &bytes, &len);
        j_rt_free(a);
    }
    /* Stress-on load of the whole graph. */
    {
        g_keep_n = 0;
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue loaded = sentinel_value();
        j_gc_set_stress(s, true);
        CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
        j_gc_set_stress(s, false);
        keep(s, loaded);
        CHECK(loaded.tag == JV_OBJECT && loaded.as.ptr != NULL);
        CHECK(((JGcObject*)loaded.as.ptr)->kind == OBJ_MODULE);
        {
            JValue fn = j_vm_module_function_at(s, loaded, 0);
            JValue k0 = j_vm_function_const_at(s, fn, 0);
            JValue k1 = j_vm_function_const_at(s, fn, 1);
            CHECK(k0.tag == JV_OBJECT);
            CHECK(((JGcObject*)k0.as.ptr)->kind == OBJ_CLASS);
            CHECK(j_class_find_method(s, k0, S(s, "m")).tag == JV_BYTECODE_FN);
            CHECK(k1.tag == JV_ARRAY && j_array_len(s, k1) == 1);
            CHECK(j_array_get(s, k1, 0).as.ptr == k1.as.ptr);
            {
                JValue obj = keep(s, j_object_new(s, k0));
                JValue got = run_fn_ok(s, method_caller_gc(s), &obj, 1);
                int64_t v = 0;
                CHECK(got.tag == JV_INT);
                CHECK(j_bigint_to_i64(s, got, &v) == JR_OK && v == 5);
            }
        }
        /* Repeated collects are idempotent while the module is rooted. */
        j_gc_collect(s);
        {
            size_t c1 = j_gc_object_count(s);
            CHECK(c1 > 0);
            j_gc_collect(s);
            CHECK(j_gc_object_count(s) == c1);
        }
        /* Saving is pure malloc: no GC object is created and object_count is
         * unchanged even with stress enabled. */
        j_gc_set_stress(s, true);
        {
            size_t before = j_gc_object_count(s);
            char* b2 = NULL;
            size_t l2 = 0;
            CHECK(j_bc_save(s, loaded, &b2, &l2) == JR_OK);
            CHECK(j_gc_object_count(s) == before);
            expect_saved_bytes_equivalent(s, loaded, b2, l2, bytes, len);
            j_bc_free(b2);
        }
        j_gc_set_stress(s, false);
        j_rt_free(s);
    }
    /* Unrooted loaded graph is fully reclaimable (including its cycle). */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        {
            JValue loaded = sentinel_value();
            CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
            CHECK(j_gc_object_count(s) > 0);
        }
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* 5000 load -> drop root -> collect -> free rounds, no leak/crash. */
    for (int it = 0; it < 5000; ++it) {
        JState* s = j_rt_new();
        JValue loaded = sentinel_value();
        CHECK(s != NULL);
        CHECK(j_bc_load(s, bytes, len, &loaded) == JR_OK);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }
    /* Stress-on load of a larger graph built from many functions. */
    {
        char* bigbytes = NULL;
        size_t biglen = 0;
        {
            JState* a = j_rt_new();
            size_t mark;
            CHECK(a != NULL);
            JValue mod = j_vm_module_new(a, mkstr(a, "bigimg"));
            j_root_push(a, &mod);
            mark = j_root_mark(a);
            for (int i = 0; i < 150; ++i) {
                char nmbuf[32];
                JValue k[3];
                uint32_t code[2];
                JValue fn;
                snprintf(nmbuf, sizeof nmbuf, "f%d", i);
                /* Root each constant as it is created: every line below
                 * allocates, and the automatic policy may collect at each
                 * safe point (aggressive configuration). */
                k[0] = j_bigint_from_i64(a, i);
                j_root_push(a, &k[0]);
                k[1] = mkstr(a, nmbuf);
                j_root_push(a, &k[1]);
                k[2] = j_array_new(a);
                j_root_push(a, &k[2]);
                code[0] = U(JO_LOAD_CONST, 0);
                code[1] = U(JO_RET, 0);
                fn = mkfn(a, nmbuf, 0, 0, k, 3, code, 2);
                j_root_push(a, &fn);
                j_vm_function_set_home(a, fn, mod);
                CHECK(j_vm_module_add_function(a, mod, fn) == JR_OK);
                j_root_restore(a, mark);
            }
            CHECK(j_bc_save(a, mod, &bigbytes, &biglen) == JR_OK);
            j_rt_free(a);
        }
        {
            JState* s = j_rt_new();
            JValue loaded = sentinel_value();
            CHECK(s != NULL);
            j_gc_set_stress(s, true);
            CHECK(j_bc_load(s, bigbytes, biglen, &loaded) == JR_OK);
            j_gc_set_stress(s, false);
            CHECK(j_vm_module_function_count(s, loaded) == 150);
            j_gc_collect(s);
            j_rt_free(s);
        }
        j_bc_free(bigbytes);
    }
    j_bc_free(bytes);
    printf("gc: OK\n");
}

/* ---- Deep immutable chains: iterative validation/build (no C recursion) ---- */

typedef struct TestImg {
    unsigned char* p;
    size_t len;
    size_t cap;
    uint32_t rec_count;
} TestImg;

static void ti_reserve(TestImg* b, size_t extra) {
    size_t need;
    size_t cap;
    unsigned char* np;
    if (extra > SIZE_MAX - b->len) j_rt_oom();
    need = b->len + extra;
    if (need <= b->cap) return;
    cap = (b->cap == 0) ? 256 : b->cap;
    while (cap < need) cap *= 2;
    np = (unsigned char*)realloc(b->p, cap);
    if (np == NULL) j_rt_oom();
    b->p = np;
    b->cap = cap;
}

static void ti_u8(TestImg* b, unsigned v) {
    ti_reserve(b, 1);
    b->p[b->len++] = (unsigned char)v;
}

static void ti_u32(TestImg* b, uint32_t v) {
    ti_reserve(b, 4);
    wr32(b->p + b->len, v);
    b->len += 4;
}

static void ti_bytes(TestImg* b, const void* src, size_t n) {
    if (n == 0) return;
    ti_reserve(b, n);
    memcpy(b->p + b->len, src, n);
    b->len += n;
}

static void ti_init(TestImg* b) {
    memset(b, 0, sizeof *b);
    ti_reserve(b, 32);
    memset(b->p, 0, 32);
    b->len = 32;
}

static size_t ti_rec_begin(TestImg* b, unsigned tag) {
    size_t lp;
    ti_u8(b, tag);
    lp = b->len;
    ti_u32(b, 0);
    return lp;
}

static void ti_rec_end(TestImg* b, size_t lp) {
    wr32(b->p + lp, (uint32_t)(b->len - (lp + 4)));
    b->rec_count++;
}

static void ti_finish(TestImg* b, uint32_t root_index) {
    uint64_t h;
    memcpy(b->p, "JADEERBC", 8);
    wr32(b->p + 8, 3);
    wr32(b->p + 12, 1); /* checksum flag */
    wr32(b->p + 16, b->rec_count);
    wr32(b->p + 20, root_index);
    wr32(b->p + 24, 0);
    wr32(b->p + 28, 0);
    ti_u32(b, 0);
    ti_u32(b, 0);
    h = test_fnv(b->p, b->len - 8);
    for (int i = 0; i < 8; ++i) {
        b->p[b->len - 8 + (size_t)i] =
            (unsigned char)((h >> (8 * i)) & 0xFFu);
    }
}

/* Common prefix records 0..3: module name, module record (one function at
 * index 2), function record whose single constant is `const_ref`, and the
 * function name string.  The caller then appends records starting at index 4
 * and computes const_ref accordingly. */
static void ti_prefix(TestImg* b, uint32_t const_ref) {
    size_t lp;
    /* 0: STRING "deepmod" */
    lp = ti_rec_begin(b, 0x04);
    ti_u32(b, 7);
    ti_bytes(b, "deepmod", 7);
    ti_rec_end(b, lp);
    /* 1: OBJECT module { name_ref=0, fc=1, fn_ref=2, gc=0 } */
    lp = ti_rec_begin(b, 0x09);
    ti_u8(b, 0x03);
    ti_u32(b, 0);
    ti_u32(b, 1);
    ti_u32(b, 2);
    ti_u32(b, 0);
    ti_rec_end(b, lp);
    /* 2: BYTECODE_FN f() { LOAD_CONST 0; RET } constants = [const_ref] */
    lp = ti_rec_begin(b, 0x0A);
    ti_u32(b, 3);
    ti_u32(b, 0);
    ti_u32(b, 0);
    ti_u8(b, 0);
    ti_u32(b, 1);
    ti_u32(b, const_ref);
    ti_u32(b, 2);
    ti_u32(b, U(JO_LOAD_CONST, 0));
    ti_u32(b, U(JO_RET, 0));
    ti_u32(b, 0);
    ti_rec_end(b, lp);
    /* 3: STRING "f" */
    lp = ti_rec_begin(b, 0x04);
    ti_u32(b, 1);
    ti_bytes(b, "f", 1);
    ti_rec_end(b, lp);
}

static TestImg ti_build_tuple_chain(uint32_t n, bool self_cycle) {
    TestImg b;
    uint32_t k;
    ti_init(&b);
    ti_prefix(&b, 4u + n); /* top tuple index */
    {
        size_t lp = ti_rec_begin(&b, 0x06);
        if (self_cycle) {
            ti_u32(&b, 1);
            ti_u32(&b, 4); /* T0 contains itself */
        } else {
            ti_u32(&b, 0);
        }
        ti_rec_end(&b, lp);
    }
    for (k = 1; k <= n; ++k) {
        size_t lp = ti_rec_begin(&b, 0x06);
        ti_u32(&b, 1);
        ti_u32(&b, 4u + k - 1u);
        ti_rec_end(&b, lp);
    }
    ti_finish(&b, 1);
    return b;
}

static TestImg ti_build_class_chain(uint32_t d, bool cycle) {
    TestImg b;
    uint32_t k;
    ti_init(&b);
    ti_prefix(&b, 4u + d); /* top class index */
    for (k = 0; k <= d; ++k) {
        size_t lp = ti_rec_begin(&b, 0x09);
        ti_u8(&b, 0x01);
        ti_u32(&b, 0); /* class name: shared "deepmod" string */
        if (k == 0) {
            ti_u32(&b, cycle ? (4u + d) : 0xFFFFFFFFu);
        } else {
            ti_u32(&b, 4u + k - 1u);
        }
        ti_u32(&b, 0); /* own_field_count */
        ti_u8(&b, 0);  /* abstract/interface flags */
        ti_u32(&b, 0); /* trait_count */
        ti_u32(&b, 0); /* interface_count */
        ti_u32(&b, 0); /* method_count */
        ti_u32(&b, 0); /* static_count */
        ti_rec_end(&b, lp);
    }
    ti_finish(&b, 1);
    return b;
}

static TestImg ti_build_throwable_chain(uint32_t d, bool cycle) {
    TestImg b;
    uint32_t k;
    ti_init(&b);
    ti_prefix(&b, 5u + d); /* top throwable index */
    {
        /* 4: a plain class used as the exception class */
        size_t lp = ti_rec_begin(&b, 0x09);
        ti_u8(&b, 0x01);
        ti_u32(&b, 0);
        ti_u32(&b, 0xFFFFFFFFu);
        ti_u32(&b, 0);
        ti_u8(&b, 0);
        ti_u32(&b, 0);
        ti_u32(&b, 0);
        ti_u32(&b, 0);
        ti_u32(&b, 0);
        ti_rec_end(&b, lp);
    }
    for (k = 0; k <= d; ++k) {
        size_t lp = ti_rec_begin(&b, 0x09);
        ti_u8(&b, 0x02);
        ti_u32(&b, 4); /* cls_ref */
        ti_u32(&b, 0xFFFFFFFFu);
        if (k == 0) {
            ti_u32(&b, cycle ? (5u + d) : 0xFFFFFFFFu);
        } else {
            ti_u32(&b, 5u + k - 1u);
        }
        ti_rec_end(&b, lp);
    }
    ti_finish(&b, 1);
    return b;
}

static void test_deep_chains(void) {
    g_keep_n = 0;
    JState* s = j_rt_new();
    CHECK(s != NULL);

    /* >100k-deep legal tuple chain: must load without C-stack recursion and
     * rebuild every tuple level. */
    {
        const uint32_t n = 120000u;
        TestImg b = ti_build_tuple_chain(n, false);
        JValue loaded = sentinel_value();
        CHECK(j_bc_load(s, (const char*)b.p, b.len, &loaded) == JR_OK);
        CHECK(loaded.tag == JV_OBJECT && loaded.as.ptr != NULL);
        CHECK(j_vm_module_function_count(s, loaded) == 1);
        {
            JValue fn = j_vm_module_function_at(s, loaded, 0);
            JValue t;
            uint32_t k;
            CHECK(j_vm_function_const_count(s, fn) == 1);
            t = j_vm_function_const_at(s, fn, 0);
            for (k = 0; k < n; ++k) {
                CHECK(t.tag == JV_TUPLE && j_tuple_len(s, t) == 1);
                t = j_tuple_get(s, t, 0);
            }
            CHECK(t.tag == JV_TUPLE && j_tuple_len(s, t) == 0);
        }
        keep(s, loaded);
        j_bc_free((char*)b.p);
    }
    /* >100k-deep tuple chain whose innermost tuple points back to itself:
     * rejected by the iterative phase-1 cycle check, without crashing. */
    {
        const uint32_t n = 120000u;
        TestImg b = ti_build_tuple_chain(n, true);
        load_fails(s, (const char*)b.p, b.len, JR_ERR_BAD_ENCODING);
        j_bc_free((char*)b.p);
    }
    /* Deep class base chain (depth 5000; j_class_new's own acyclic check is
     * O(depth) per class, so this exercises the loader's iterative build
     * without making the builder quadratic at 100k). */
    {
        const uint32_t d = 5000u;
        TestImg b = ti_build_class_chain(d, false);
        JValue loaded = sentinel_value();
        CHECK(j_bc_load(s, (const char*)b.p, b.len, &loaded) == JR_OK);
        {
            JValue fn = j_vm_module_function_at(s, loaded, 0);
            JValue top = j_vm_function_const_at(s, fn, 0);
            const JClass* cur;
            uint32_t k;
            CHECK(top.tag == JV_OBJECT);
            CHECK(((JGcObject*)top.as.ptr)->kind == OBJ_CLASS);
            CHECK(j_class_field_count(s, top) == 0);
            cur = (const JClass*)top.as.ptr;
            for (k = 0; k < d; ++k) {
                CHECK(cur != NULL && cur->base != NULL);
                cur = cur->base;
            }
            CHECK(cur != NULL && cur->base == NULL);
            CHECK(j_class_is_kind(s, top,
                                  j_vm_function_const_at(s, fn, 0)));
        }
        keep(s, loaded);
        /* Base-cycle negative for the class worklist (same depth). */
        j_bc_free((char*)b.p);
        {
            TestImg cb = ti_build_class_chain(d, true);
            load_fails(s, (const char*)cb.p, cb.len, JR_ERR_BAD_ENCODING);
            j_bc_free((char*)cb.p);
        }
    }
    /* >100k-deep legal throwable cause chain: iterative validation/build. */
    {
        const uint32_t d = 120000u;
        TestImg b = ti_build_throwable_chain(d, false);
        JValue loaded = sentinel_value();
        CHECK(j_bc_load(s, (const char*)b.p, b.len, &loaded) == JR_OK);
        {
            JValue fn = j_vm_module_function_at(s, loaded, 0);
            JValue t = j_vm_function_const_at(s, fn, 0);
            uint32_t k;
            CHECK(j_value_is_throwable(t));
            for (k = 0; k < d; ++k) {
                JValue c;
                CHECK(j_value_is_throwable(t));
                c = j_throwable_cause(s, t);
                CHECK(j_value_is_throwable(c));
                t = c;
            }
            CHECK(j_throwable_cause(s, t).tag == JV_NULL);
        }
        keep(s, loaded);
        j_bc_free((char*)b.p);
        /* Cause-cycle negative at the same depth. */
        {
            TestImg cb = ti_build_throwable_chain(d, true);
            load_fails(s, (const char*)cb.p, cb.len, JR_ERR_BAD_ENCODING);
            j_bc_free((char*)cb.p);
        }
    }
    j_rt_free(s);
    printf("deep_chains: OK\n");
}

int main(void) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    test_header_minimal();
    test_values_roundtrip();
    test_classes_methods();
    test_functions_full();
    test_throwables_instances();
    test_save_errors();
    test_load_errors();
    test_file_api();
    test_gc();
    test_deep_chains();
    printf("all RN-I-B bytecode format tests passed (partial)\n");
    return 0;
}
