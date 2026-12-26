/* Runtime Foundations std.random - C-layer white-box tests for the nine
 * append-only host rows ids 140..148 (random.seed .. random.shuffle),
 * contract docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md section 7:
 *
 *   - registry anchors (append-only rows 140..148, counts 148/9/157, ABI 1,
 *     J_HOST_CAP_RANDOM == 1u<<11, no new JTag/JObjKind/JOp)
 *   - frozen algorithm vectors: SplitMix64 state words, xoshiro256**
 *     next_u64 x8 for seeds 0/1/42; next_int(10) x8, next_float x5 (exact
 *     binary64 bit equality), next_bool x16, choice x5, shuffle; the mixed
 *     seed(42) sequence; next_int(7) and next_range(-3,4) vectors
 *   - negative / wraparound seeds: seed(-1) == seed(2^64-1) starts with
 *     0x8f5520d52a7ead08; seed(2^64+7) == seed(7); seed(2^64) == seed(0)
 *   - next_int / next_range domains (1..2^64 inclusive), boundary draws,
 *     next_int(1) consumes exactly one next_u64, rejection threshold
 *   - error paths: HostRange messages, state unchanged, and argument errors
 *     before implicit seeding (still unseeded afterwards)
 *   - choice/shuffle: empty/singleton no-consume rules, same-reference
 *     choice result, in-place alias-visible shuffle, length-2 draw
 *   - implicit first seed from OS entropy; randomize() -> return value
 *     reproducible via seed(): randomize(); a=next_u64(); seed(s); b=next_u64(); a==b
 *   - JState isolation (independent states / generators / seed flags)
 *   - GC stress over success and failure paths (j_gc_set_stress)
 *   - internal channel: wrong erased tag -> JR_ERR_BAD_TAG, wrong arity ->
 *     JR_ERR_ARITY, *out untouched
 *
 * Style follows test_rtf_json.c: CHECK exits 1 on the first failure; main
 * returns 0 when every group passes.  Non-stress groups run with automatic
 * GC disabled (unrooted temporaries by design); the stress group roots
 * everything it keeps across allocations. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "host_builtins.h"
#include "runtime_internal.h"
#include "rtf_random.h"

/* ---- compile-time anchors (append-only std.log + std.random batch) ---- */

_Static_assert(J_HOST_ABI_VERSION == 1u, "host ABI version stays 1");
_Static_assert(J_HOST_BUILTIN_COUNT == 148u,
               "Runtime Foundations: 100 frozen rows + 12 json + 2 process"
               " + 9 path + 6 fs + 10 log + 9 random");
_Static_assert(J_HOST_CLASS_COUNT == 9u, "no new Host class");
_Static_assert(J_HOST_REGISTRY_SLOTS == 157u, "148 builtins + 9 classes");
_Static_assert(J_HOST_CAP_RANDOM == (1u << 11), "J_HOST_CAP_RANDOM bit");
_Static_assert(J_HOST_CAP_LOG == (1u << 12), "J_HOST_CAP_LOG bit");
_Static_assert(J_HOST_CAP_PATH == (1u << 10), "earlier cap bit unchanged");
_Static_assert(J_HOST_CAP_SIGNAL == (1u << 8), "earlier cap bit unchanged");
_Static_assert(J_LOG_MAX_LOGGERS == 64, "frozen logger cap");
_Static_assert(sizeof(double) == 8, "binary64 double required");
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

static JValue jfn(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

static JResult call0(JState* s, const char* name, JValue* out) {
    JValue fn = jfn(s, name);
    return j_function_call(s, fn, NULL, 0, out);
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

/* Parse a decimal literal into a language int (JV_INT or JV_BIGINT). */
static JValue big(JState* s, const char* dec) {
    JValue v = j_value_null();
    CHECK(j_bigint_parse(s, dec, strlen(dec), &v) == JR_OK);
    CHECK(j_value_is_int(v));
    return v;
}

static int64_t i64_of(JState* s, JValue v) {
    int64_t x = 0;
    CHECK(j_value_to_i64(s, v, &x) == JR_OK);
    return x;
}

/* Non-negative int in [0, 2^64): JV_INT or a positive <=2-limb BigInt. */
static uint64_t u64_of(JState* s, JValue v) {
    (void)s;
    CHECK(j_value_is_int(v));
    if (v.tag == JV_INT) {
        CHECK(v.as.i >= 0);
        return (uint64_t)v.as.i;
    }
    {
        const JBigInt* b = (const JBigInt*)v.as.ptr;
        uint64_t m;
        CHECK(b != NULL);
        CHECK(b->sign == 0);
        CHECK(b->nlimbs >= 1u && b->nlimbs <= 2u);
        m = (uint64_t)b->limbs[0];
        if (b->nlimbs >= 2u) m |= (uint64_t)b->limbs[1] << 32;
        return m;
    }
}

/* Compare a language int with a decimal literal via j_bigint_to_str. */
static bool int_is_decimal(JState* s, JValue v, const char* want) {
    size_t cap;
    char* buf;
    bool same;
    if (!j_value_is_int(v)) return false;
    if (v.tag == JV_BIGINT && v.as.ptr == NULL) return false;
    cap = j_bigint_to_str_size(s, v);
    buf = (char*)malloc(cap);
    CHECK(buf != NULL);
    CHECK(j_bigint_to_str(s, v, buf, cap) == JR_OK);
    same = (strlen(want) == cap - 1u) &&
           memcmp(buf, want, cap - 1u) == 0;
    free(buf);
    return same;
}

static uint64_t double_bits(double d) {
    uint64_t bits = 0;
    memcpy(&bits, &d, sizeof bits);
    return bits;
}

/* `name` with one argument must throw cls_name with exactly msg. */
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
    j_root_push(s, &out);
    cls = j_throwable_class(s, out);
    j_root_push(s, &cls);
    cn = j_class_name(s, cls);
    if (j_string_len(s, cn) != strlen(cls_name) ||
        memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) != 0) {
        ok = false;
    }
    m = j_throwable_message(s, out);
    if (ok && (j_string_len(s, m) != strlen(msg) ||
               memcmp(j_string_data(s, m), msg, strlen(msg)) != 0)) {
        ok = false;
    }
    j_root_restore(s, mark);
    if (ok) g_checks++;
    return ok;
}

static bool throws_as2(JState* s, const char* name, JValue a, JValue b,
                       const char* cls_name, const char* msg) {
    size_t mark = j_root_mark(s);
    JValue args[2];
    JValue fn = jfn(s, name);
    JValue out = j_value_float(-12345.0);
    JResult rc;
    JValue cls;
    JValue cn;
    JValue m;
    bool ok = true;
    args[0] = a;
    args[1] = b;
    j_root_push(s, &args[0]);
    j_root_push(s, &args[1]);
    rc = j_function_call(s, fn, args, 2, &out);
    if (rc != JR_ERR_THROWN) {
        j_root_restore(s, mark);
        return false;
    }
    CHECK(j_value_is_throwable(out));
    j_root_push(s, &out);
    cls = j_throwable_class(s, out);
    j_root_push(s, &cls);
    cn = j_class_name(s, cls);
    if (j_string_len(s, cn) != strlen(cls_name) ||
        memcmp(j_string_data(s, cn), cls_name, strlen(cls_name)) != 0) {
        ok = false;
    }
    m = j_throwable_message(s, out);
    if (ok && (j_string_len(s, m) != strlen(msg) ||
               memcmp(j_string_data(s, m), msg, strlen(msg)) != 0)) {
        ok = false;
    }
    j_root_restore(s, mark);
    if (ok) g_checks++;
    return ok;
}

/* Build an Array[any] of the given small integer values (fresh, unrooted;
 * callers use it with automatic GC disabled or root it). */
static JValue int_array(JState* s, const int* values, size_t n) {
    JValue arr = j_array_new(s);
    size_t i;
    for (i = 0; i < n; ++i) {
        j_array_push(s, arr, j_value_int((int64_t)values[i]));
    }
    return arr;
}

static void seed_with(JState* s, int64_t v) {
    JValue out = j_value_float(-1.0);
    CHECK(call1(s, "random.seed", j_value_int(v), &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
}

static void seed_with_big(JState* s, const char* dec) {
    JValue arg = big(s, dec);
    size_t mark = j_root_mark(s);
    JValue out = j_value_float(-1.0);
    j_root_push(s, &arg);
    CHECK(call1(s, "random.seed", arg, &out) == JR_OK);
    j_root_restore(s, mark);
}

/* ---- frozen vectors (contract 7.5, Python reference) ---- */

static const uint64_t k_state[3][4] = {
    {UINT64_C(0xe220a8397b1dcdaf), UINT64_C(0x6e789e6aa1b965f4),
     UINT64_C(0x06c45d188009454f), UINT64_C(0xf88bb8a8724c81ec)},
    {UINT64_C(0x910a2dec89025cc1), UINT64_C(0xbeeb8da1658eec67),
     UINT64_C(0xf893a2eefb32555e), UINT64_C(0x71c18690ee42c90b)},
    {UINT64_C(0xbdd732262feb6e95), UINT64_C(0x28efe333b266f103),
     UINT64_C(0x47526757130f9f52), UINT64_C(0x581ce1ff0e4ae394)}
};

static const uint64_t k_u64[3][8] = {
    {UINT64_C(0x99ec5f36cb75f2b4), UINT64_C(0xbf6e1f784956452a),
     UINT64_C(0x1a5f849d4933e6e0), UINT64_C(0x6aa594f1262d2d2c),
     UINT64_C(0xbba5ad4a1f842e59), UINT64_C(0xffef8375d9ebcaca),
     UINT64_C(0x6c160deed2f54c98), UINT64_C(0x8920ad648fc30a3f)},
    {UINT64_C(0xb3f2af6d0fc710c5), UINT64_C(0x853b559647364cea),
     UINT64_C(0x92f89756082a4514), UINT64_C(0x642e1c7bc266a3a7),
     UINT64_C(0xb27a48e29a233673), UINT64_C(0x24c123126ffda722),
     UINT64_C(0x123004ef8df510e6), UINT64_C(0x61954dcc47b1e89d)},
    {UINT64_C(0x15780b2e0c2ec716), UINT64_C(0x6104d9866d113a7e),
     UINT64_C(0xae17533239e499a1), UINT64_C(0xecb8ad4703b360a1),
     UINT64_C(0xfde6dc7fe2ec5e64), UINT64_C(0xc50da53101795238),
     UINT64_C(0xb82154855a65ddb2), UINT64_C(0xd99a2743ebe60087)}
};

static const int k_int10[3][8] = {
    {0, 2, 8, 2, 7, 8, 4, 3},
    {7, 2, 0, 3, 1, 2, 6, 9},
    {2, 2, 9, 3, 6, 4, 4, 7}
};

static const uint64_t k_float_bits[3][5] = {
    {UINT64_C(0x3fe33d8be6d96ebe), UINT64_C(0x3fe7edc3ef092ac8),
     UINT64_C(0x3fba5f849d4933e0), UINT64_C(0x3fdaa9653c498b4a),
     UINT64_C(0x3fe774b5a943f085)},
    {UINT64_C(0x3fe67e55eda1f8e2), UINT64_C(0x3fe0a76ab2c8e6c9),
     UINT64_C(0x3fe25f12eac10548), UINT64_C(0x3fd90b871ef099a8),
     UINT64_C(0x3fe64f491c534466)},
    {UINT64_C(0x3fb5780b2e0c2ec0), UINT64_C(0x3fd84136619b444e),
     UINT64_C(0x3fe5c2ea66473c93), UINT64_C(0x3fed9715a8e0766c),
     UINT64_C(0x3fefbcdb8ffc5d8b)}
};

/* 1 = true (top bit of next_u64 is 1). */
static const unsigned char k_bool[3][16] = {
    {1, 1, 0, 0, 1, 1, 0, 1, 1, 1, 0, 0, 0, 1, 0, 0},
    {1, 1, 1, 0, 1, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1},
    {0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0, 1, 1}
};

static const int k_choice[3][5] = {
    {10, 30, 10, 10, 20},
    {20, 30, 10, 40, 40},
    {30, 30, 20, 20, 10}
};

static const int k_shuffle[3][10] = {
    {4, 2, 1, 7, 5, 6, 3, 9, 8, 0},
    {3, 8, 0, 9, 2, 5, 6, 4, 1, 7},
    {7, 3, 8, 9, 5, 6, 4, 1, 0, 2}
};

static const int k_int7[3][8] = {
    {4, 5, 2, 3, 2, 4, 5, 2},
    {3, 6, 4, 6, 1, 6, 0, 0},
    {2, 1, 5, 4, 4, 1, 2, 0}
};

static const int k_range_m3_4[3][8] = {
    {1, 2, -1, 0, -1, 1, 2, -1},
    {0, 3, 1, 3, -2, 3, -3, -3},
    {-1, -2, 2, 1, 1, -2, -1, -3}
};

/* ---- group 1: registry anchors ---- */

static void test_registry_anchors(void) {
    static const struct {
        const char* name;
        uint32_t id;
        size_t arity;
        uint32_t caps;
    } want[19] = {
        {"log.default_logger", 130u, 0u, J_HOST_CAP_LOG},
        {"log.create", 131u, 3u, J_HOST_CAP_LOG},
        {"log.set_level", 132u, 2u, J_HOST_CAP_LOG},
        {"log.log", 133u, 5u, J_HOST_CAP_LOG},
        {"log.trace", 134u, 3u, J_HOST_CAP_LOG},
        {"log.debug", 135u, 3u, J_HOST_CAP_LOG},
        {"log.info", 136u, 3u, J_HOST_CAP_LOG},
        {"log.warn", 137u, 3u, J_HOST_CAP_LOG},
        {"log.error", 138u, 3u, J_HOST_CAP_LOG},
        {"log.close", 139u, 1u, J_HOST_CAP_LOG},
        {"random.seed", 140u, 1u, J_HOST_CAP_RANDOM},
        {"random.randomize", 141u, 0u, J_HOST_CAP_RANDOM},
        {"random.next_u64", 142u, 0u, J_HOST_CAP_RANDOM},
        {"random.next_int", 143u, 1u, J_HOST_CAP_RANDOM},
        {"random.next_range", 144u, 2u, J_HOST_CAP_RANDOM},
        {"random.next_float", 145u, 0u, J_HOST_CAP_RANDOM},
        {"random.next_bool", 146u, 0u, J_HOST_CAP_RANDOM},
        {"random.choice", 147u, 1u, J_HOST_CAP_RANDOM},
        {"random.shuffle", 148u, 1u, J_HOST_CAP_RANDOM}
    };
    JState* s = new_core_state(false);
    size_t i;
    /* the frozen prefix keeps ids 1..100 and every earlier appended row */
    CHECK(j_host_core_table[0].id == 1u);
    CHECK(strcmp(j_host_core_table[0].name, "fs.read_text") == 0);
    CHECK(j_host_core_table[99].id == 100u);
    CHECK(strcmp(j_host_core_table[99].name, "signal.snapshot") == 0);
    CHECK(j_host_core_table[111].id == 112u);
    CHECK(strcmp(j_host_core_table[111].name, "json.as_object") == 0);
    CHECK(j_host_core_table[128].id == 129u);
    CHECK(strcmp(j_host_core_table[128].name, "fs.copy_tree") == 0);
    for (i = 0; i < 19; ++i) {
        const JHostBuiltinDesc* d = &j_host_core_table[129u + i];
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
    printf("rtf_random registry anchors: OK\n");
}

/* ---- group 2: algorithm vectors (contract 7.5) ---- */

static void test_algorithm_vectors(void) {
    JState* s = new_core_state(false);
    static const uint64_t seeds[3] = {0u, 1u, 42u};
    int k;
    int i;

    /* white-box: 4 state words right after SplitMix64 seeding */
    for (k = 0; k < 3; ++k) {
        uint64_t st[4];
        rtf_rng_seed_u64(st, seeds[k]);
        for (i = 0; i < 4; ++i) OK(st[i] == k_state[k][i]);
        /* white-box: 8 consecutive next_u64 values */
        for (i = 0; i < 8; ++i) OK(rtf_rng_next_u64(st) == k_u64[k][i]);
    }

    /* host rows: seed -> next_u64 x8 (ints above INT64_MAX are positive
     * BigInts, never negative) */
    for (k = 0; k < 3; ++k) {
        seed_with(s, (int64_t)seeds[k]);
        for (i = 0; i < 8; ++i) {
            JValue out = j_value_null();
            CHECK(call0(s, "random.next_u64", &out) == JR_OK);
            OK(u64_of(s, out) == k_u64[k][i]);
        }
        CHECK(s->rtf_rng_seeded == 1);
    }

    /* seed 0/1/42 first u64 decimals (contract 7.5 decimal equivalents) */
    seed_with(s, 0);
    {
        JValue out = j_value_null();
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        CHECK(int_is_decimal(s, out, "11091344671253066420"));
        CHECK(j_value_is_int(out));
        CHECK(out.tag == JV_BIGINT && out.as.ptr != NULL);
    }
    seed_with(s, 1);
    {
        JValue out = j_value_null();
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        CHECK(int_is_decimal(s, out, "12966619160104079557"));
    }
    seed_with(s, 42);
    {
        JValue out = j_value_null();
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        CHECK(int_is_decimal(s, out, "1546998764402558742"));
    }

    /* next_int(10) x8 */
    for (k = 0; k < 3; ++k) {
        seed_with(s, (int64_t)seeds[k]);
        for (i = 0; i < 8; ++i) {
            JValue out = j_value_null();
            CHECK(call1(s, "random.next_int", j_value_int(10), &out) == JR_OK);
            OK(i64_of(s, out) == (int64_t)k_int10[k][i]);
        }
    }

    /* next_float x5: binary64 bit equality */
    for (k = 0; k < 3; ++k) {
        seed_with(s, (int64_t)seeds[k]);
        for (i = 0; i < 5; ++i) {
            JValue out = j_value_null();
            CHECK(call0(s, "random.next_float", &out) == JR_OK);
            CHECK(out.tag == JV_FLOAT);
            OK(double_bits(out.as.f) == k_float_bits[k][i]);
            CHECK(out.as.f >= 0.0 && out.as.f < 1.0);
        }
    }

    /* next_bool x16 */
    for (k = 0; k < 3; ++k) {
        seed_with(s, (int64_t)seeds[k]);
        for (i = 0; i < 16; ++i) {
            JValue out = j_value_null();
            CHECK(call0(s, "random.next_bool", &out) == JR_OK);
            CHECK(out.tag == JV_BOOL);
            OK(out.as.b == (k_bool[k][i] != 0));
        }
    }

    /* choice([10,20,30,40]) x5, same-reference array elements */
    for (k = 0; k < 3; ++k) {
        int vals[4] = {10, 20, 30, 40};
        JValue xs = int_array(s, vals, 4u);
        size_t mark = j_root_mark(s);
        j_root_push(s, &xs);
        seed_with(s, (int64_t)seeds[k]);
        for (i = 0; i < 5; ++i) {
            JValue out = j_value_null();
            CHECK(call1(s, "random.choice", xs, &out) == JR_OK);
            OK(i64_of(s, out) == (int64_t)k_choice[k][i]);
        }
        j_root_restore(s, mark);
    }

    /* shuffle([0..9]) result */
    for (k = 0; k < 3; ++k) {
        int vals[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
        JValue xs = int_array(s, vals, 10u);
        size_t mark = j_root_mark(s);
        JValue out = j_value_float(-1.0);
        j_root_push(s, &xs);
        seed_with(s, (int64_t)seeds[k]);
        CHECK(call1(s, "random.shuffle", xs, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        for (i = 0; i < 10; ++i) {
            OK(i64_of(s, j_array_get(s, xs, (size_t)i)) ==
               (int64_t)k_shuffle[k][i]);
        }
        j_root_restore(s, mark);
    }

    /* mixed sequence (consumption order), seed 42 */
    {
        static const int mixed_int10[4] = {9, 3, 6, 4};
        static const int mixed_range[4] = {-1, 2, 3, 0};
        static const uint64_t mixed_float_bits[4] = {
            UINT64_C(0x3fe5d6a766818207), UINT64_C(0x3fd29a76e61cebe2),
            UINT64_C(0x3fe9a1fdb52600d8), UINT64_C(0x3fd4920219692d08)
        };
        JValue out = j_value_null();
        seed_with(s, 42);
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        OK(u64_of(s, out) == k_u64[2][0]);
        out = j_value_null();
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        OK(u64_of(s, out) == k_u64[2][1]);
        for (i = 0; i < 4; ++i) {
            out = j_value_null();
            CHECK(call1(s, "random.next_int", j_value_int(10), &out) == JR_OK);
            OK(i64_of(s, out) == (int64_t)mixed_int10[i]);
        }
        for (i = 0; i < 4; ++i) {
            out = j_value_null();
            CHECK(call2(s, "random.next_range", j_value_int(-5),
                        j_value_int(5), &out) == JR_OK);
            OK(i64_of(s, out) == (int64_t)mixed_range[i]);
        }
        for (i = 0; i < 4; ++i) {
            out = j_value_null();
            CHECK(call0(s, "random.next_float", &out) == JR_OK);
            CHECK(out.tag == JV_FLOAT);
            OK(double_bits(out.as.f) == mixed_float_bits[i]);
        }
        for (i = 0; i < 8; ++i) {
            static const unsigned char mixed_bool[8] = {1, 1, 1, 1, 1, 1, 0, 0};
            out = j_value_null();
            CHECK(call0(s, "random.next_bool", &out) == JR_OK);
            CHECK(out.tag == JV_BOOL);
            OK(out.as.b == (mixed_bool[i] != 0));
        }
    }

    /* next_int(7) x8 and next_range(-3,4) x8 */
    for (k = 0; k < 3; ++k) {
        seed_with(s, (int64_t)seeds[k]);
        for (i = 0; i < 8; ++i) {
            JValue out = j_value_null();
            CHECK(call1(s, "random.next_int", j_value_int(7), &out) == JR_OK);
            OK(i64_of(s, out) == (int64_t)k_int7[k][i]);
        }
        seed_with(s, (int64_t)seeds[k]);
        for (i = 0; i < 8; ++i) {
            JValue out = j_value_null();
            CHECK(call2(s, "random.next_range", j_value_int(-3),
                        j_value_int(4), &out) == JR_OK);
            OK(i64_of(s, out) == (int64_t)k_range_m3_4[k][i]);
        }
    }

    /* negative / wraparound seeds */
    {
        JValue out = j_value_null();
        seed_with(s, -1);
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        OK(u64_of(s, out) == UINT64_C(0x8f5520d52a7ead08));
        CHECK(int_is_decimal(s, out, "10328197420357168392"));

        seed_with_big(s, "18446744073709551615"); /* 2^64-1 */
        out = j_value_null();
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        OK(u64_of(s, out) == UINT64_C(0x8f5520d52a7ead08));
    }
    {
        /* seed(2^64+7) == seed(7): identical 4-value sequences */
        uint64_t a[4];
        uint64_t b[4];
        JValue out = j_value_null();
        seed_with_big(s, "18446744073709551623");
        for (i = 0; i < 4; ++i) {
            CHECK(call0(s, "random.next_u64", &out) == JR_OK);
            a[i] = u64_of(s, out);
        }
        seed_with(s, 7);
        for (i = 0; i < 4; ++i) {
            CHECK(call0(s, "random.next_u64", &out) == JR_OK);
            b[i] = u64_of(s, out);
        }
        for (i = 0; i < 4; ++i) OK(a[i] == b[i]);
    }
    {
        /* seed(2^64) reduces to 0 == seed(0) */
        JValue out = j_value_null();
        seed_with_big(s, "18446744073709551616");
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        OK(u64_of(s, out) == k_u64[0][0]);
    }
    /* white-box: rtf_rng_int_low64 on JV_INT and negative BigInt values */
    {
        JValue neg = big(s, "-1");
        OK(rtf_rng_int_low64(j_value_int(-1)) == UINT64_C(0xFFFFFFFFFFFFFFFF));
        OK(rtf_rng_int_low64(neg) == UINT64_C(0xFFFFFFFFFFFFFFFF));
        {
            JValue neg2 = big(s, "-18446744073709551616"); /* -2^64 */
            OK(rtf_rng_int_low64(neg2) == 0u);
        }
        {
            JValue pos = big(s, "18446744073709551617"); /* 2^64+1 */
            OK(rtf_rng_int_low64(pos) == 1u);
        }
    }

    j_rt_free(s);
    printf("rtf_random algorithm vectors: OK\n");
}

/* ---- group 3: ranges, boundaries, errors and consumption ---- */

static void test_ranges_and_errors(void) {
    JState* s = new_core_state(false);
    JValue out;
    int i;

    /* invalid bounds: HostRange, state untouched */
    seed_with(s, 42);
    CHECK(throws_as(s, "random.next_int", j_value_int(0), "HostRange",
                    "random.next_int: range"));
    CHECK(throws_as(s, "random.next_int", j_value_int(-1), "HostRange",
                    "random.next_int: range"));
    {
        JValue too_big = big(s, "18446744073709551617"); /* 2^64+1 */
        size_t mark = j_root_mark(s);
        j_root_push(s, &too_big);
        CHECK(throws_as(s, "random.next_int", too_big, "HostRange",
                        "random.next_int: range"));
        j_root_restore(s, mark);
    }
    out = j_value_null();
    CHECK(call0(s, "random.next_u64", &out) == JR_OK);
    OK(u64_of(s, out) == k_u64[2][0]); /* no draw was consumed */

    /* invalid ranges: HostRange; state still at k_u64[2][1] */
    CHECK(throws_as2(s, "random.next_range", j_value_int(5), j_value_int(5),
                     "HostRange", "random.next_range: range"));
    CHECK(throws_as2(s, "random.next_range", j_value_int(6), j_value_int(5),
                     "HostRange", "random.next_range: range"));
    {
        JValue z = j_value_int(0);
        JValue big_hi = big(s, "18446744073709551617"); /* 2^64+1 */
        size_t mark = j_root_mark(s);
        j_root_push(s, &big_hi);
        CHECK(throws_as2(s, "random.next_range", z, big_hi, "HostRange",
                         "random.next_range: range"));
        j_root_restore(s, mark);
    }
    out = j_value_null();
    CHECK(call0(s, "random.next_u64", &out) == JR_OK);
    OK(u64_of(s, out) == k_u64[2][1]);

    /* boundary legal bounds */
    seed_with(s, 42);
    {
        JValue bound_two64 = big(s, "18446744073709551616"); /* 2^64 */
        size_t mark = j_root_mark(s);
        j_root_push(s, &bound_two64);
        out = j_value_null();
        CHECK(call1(s, "random.next_int", bound_two64, &out) == JR_OK);
        OK(u64_of(s, out) == k_u64[2][0]); /* one plain next_u64 draw */
        j_root_restore(s, mark);
    }
    seed_with(s, 42);
    {
        JValue bound_m1 = big(s, "18446744073709551615"); /* 2^64-1 */
        size_t mark = j_root_mark(s);
        j_root_push(s, &bound_m1);
        out = j_value_null();
        CHECK(call1(s, "random.next_int", bound_m1, &out) == JR_OK);
        /* threshold = 1; the first x (1546998764402558742) is accepted */
        OK(u64_of(s, out) == k_u64[2][0]);
        j_root_restore(s, mark);
    }
    seed_with(s, 42);
    {
        JValue bound = big(s, "4294967296"); /* 2^32 fits int64 */
        out = j_value_null();
        CHECK(call1(s, "random.next_int", bound, &out) == JR_OK);
        OK(u64_of(s, out) == (k_u64[2][0] % UINT64_C(4294967296)));
    }

    /* bound == 1 consumes exactly one next_u64 and returns 0 */
    seed_with(s, 42);
    out = j_value_null();
    CHECK(call1(s, "random.next_int", j_value_int(1), &out) == JR_OK);
    OK(i64_of(s, out) == 0);
    out = j_value_null();
    CHECK(call0(s, "random.next_u64", &out) == JR_OK);
    OK(u64_of(s, out) == k_u64[2][1]);

    /* next_range boundaries: lo inclusive, hi exclusive; negative lo; big
     * values; span == 2^64 (one plain draw) */
    seed_with(s, 42);
    {
        JValue lo = big(s, "-9223372036854775808"); /* -2^63 */
        JValue hi = big(s, "9223372036854775808");  /* 2^63 */
        size_t mark = j_root_mark(s);
        j_root_push(s, &lo);
        j_root_push(s, &hi);
        out = j_value_null();
        CHECK(call2(s, "random.next_range", lo, hi, &out) == JR_OK);
        /* -2^63 + 1546998764402558742 = -7676373272452217066 */
        CHECK(int_is_decimal(s, out, "-7676373272452217066"));
        j_root_restore(s, mark);
    }
    seed_with(s, 42);
    {
        JValue lo = big(s, "18446744073709551623"); /* 2^64+7 */
        JValue hi = big(s, "18446744073709551633"); /* 2^64+17 */
        size_t mark = j_root_mark(s);
        j_root_push(s, &lo);
        j_root_push(s, &hi);
        out = j_value_null();
        CHECK(call2(s, "random.next_range", lo, hi, &out) == JR_OK);
        /* span 10, first next_int(10) for seed 42 is 2 */
        CHECK(int_is_decimal(s, out, "18446744073709551625"));
        j_root_restore(s, mark);
    }
    seed_with(s, 42);
    {
        JValue hi = big(s, "18446744073709551616"); /* 2^64 */
        size_t mark = j_root_mark(s);
        j_root_push(s, &hi);
        out = j_value_null();
        CHECK(call2(s, "random.next_range", j_value_int(0), hi, &out) == JR_OK);
        OK(u64_of(s, out) == k_u64[2][0]);
        j_root_restore(s, mark);
    }
    seed_with(s, 1);
    for (i = 0; i < 16; ++i) {
        out = j_value_null();
        CHECK(call2(s, "random.next_range", j_value_int(-5),
                    j_value_int(5), &out) == JR_OK);
        CHECK(i64_of(s, out) >= -5 && i64_of(s, out) < 5);
    }

    /* wrong erased tags -> internal BAD_TAG, *out untouched */
    {
        JValue sentinel = j_value_float(9876.5);
        JValue bad = j_value_bool(true);
        JValue h = jfn(s, "random.next_int");
        CHECK(j_function_call(s, h, &bad, 1, &sentinel) == JR_ERR_BAD_TAG);
        CHECK(sentinel.tag == JV_FLOAT && sentinel.as.f == 9876.5);
        h = jfn(s, "random.seed");
        CHECK(j_function_call(s, h, &bad, 1, &sentinel) == JR_ERR_BAD_TAG);
        h = jfn(s, "random.next_range");
        {
            JValue rr[2];
            rr[0] = bad;
            rr[1] = j_value_int(5);
            CHECK(j_function_call(s, h, rr, 2, &sentinel) ==
                  JR_ERR_BAD_TAG);
            rr[0] = j_value_int(0);
            rr[1] = bad;
            CHECK(j_function_call(s, h, rr, 2, &sentinel) ==
                  JR_ERR_BAD_TAG);
        }
        h = jfn(s, "random.choice");
        CHECK(j_function_call(s, h, &bad, 1, &sentinel) == JR_ERR_BAD_TAG);
        h = jfn(s, "random.shuffle");
        CHECK(j_function_call(s, h, &bad, 1, &sentinel) == JR_ERR_BAD_TAG);
        CHECK(sentinel.tag == JV_FLOAT && sentinel.as.f == 9876.5);
        /* wrong arity -> internal ARITY channel, *out untouched */
        h = jfn(s, "random.next_u64");
        CHECK(j_function_call(s, h, &bad, 1, &sentinel) == JR_ERR_ARITY);
        h = jfn(s, "random.next_int");
        CHECK(j_function_call(s, h, NULL, 0, &sentinel) == JR_ERR_ARITY);
        CHECK(j_function_call(s, h, &bad, 2, &sentinel) == JR_ERR_ARITY);
        CHECK(sentinel.tag == JV_FLOAT && sentinel.as.f == 9876.5);
    }

    j_rt_free(s);
    printf("rtf_random ranges/errors: OK\n");
}

/* ---- group 4: choice / shuffle semantics ---- */

static void test_choice_shuffle(void) {
    JState* s = new_core_state(false);
    JValue out;
    size_t mark;

    /* empty choice -> HostRange, no draw, no seeding */
    {
        JState* fresh = new_core_state(false);
        JValue empty = j_array_new(fresh);
        CHECK(fresh->rtf_rng_seeded == 0);
        CHECK(throws_as(fresh, "random.choice", empty, "HostRange",
                        "random.choice: range"));
        CHECK(fresh->rtf_rng_seeded == 0); /* argument error: no seeding */
        j_rt_free(fresh);
    }
    seed_with(s, 42);
    {
        JValue empty = j_array_new(s);
        mark = j_root_mark(s);
        j_root_push(s, &empty);
        CHECK(throws_as(s, "random.choice", empty, "HostRange",
                        "random.choice: range"));
        j_root_restore(s, mark);
    }
    out = j_value_null();
    CHECK(call0(s, "random.next_u64", &out) == JR_OK);
    OK(u64_of(s, out) == k_u64[2][0]);

    /* singleton choice still consumes one next_int(1) draw */
    seed_with(s, 42);
    {
        int vals[1] = {99};
        JValue one = int_array(s, vals, 1u);
        mark = j_root_mark(s);
        j_root_push(s, &one);
        out = j_value_null();
        CHECK(call1(s, "random.choice", one, &out) == JR_OK);
        OK(i64_of(s, out) == 99);
        out = j_value_null();
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        OK(u64_of(s, out) == k_u64[2][1]);
        j_root_restore(s, mark);
    }

    /* choice returns the SAME reference (no copy), array unchanged */
    seed_with(s, 42);
    {
        JValue inner_a = j_array_new(s);
        JValue inner_b = j_array_new(s);
        JValue xs = j_array_new(s);
        void* pa;
        void* pb;
        int i;
        mark = j_root_mark(s);
        j_root_push(s, &inner_a);
        j_root_push(s, &inner_b);
        j_array_push(s, inner_a, j_value_int(1));
        j_array_push(s, inner_b, j_value_int(2));
        j_array_push(s, xs, inner_a);
        j_array_push(s, xs, inner_b);
        j_root_push(s, &xs);
        pa = inner_a.as.ptr;
        pb = inner_b.as.ptr;
        /* seed 42 first next_int(2) = first x mod 2 = 0 */
        out = j_value_null();
        CHECK(call1(s, "random.choice", xs, &out) == JR_OK);
        CHECK(out.tag == JV_ARRAY && out.as.ptr == pa);
        OK(j_array_len(s, xs) == 2u);
        for (i = 0; i < 2; ++i) {
            JValue e = j_array_get(s, xs, (size_t)i);
            CHECK(e.tag == JV_ARRAY);
            CHECK(e.as.ptr == (i == 0 ? pa : pb));
        }
        /* elements are untouched (still one item each) */
        OK(j_array_len(s, inner_a) == 1u && j_array_len(s, inner_b) == 1u);
        j_root_restore(s, mark);
    }

    /* shuffle on length 0 / 1: no seeding, no consumption, no change */
    {
        JState* fresh = new_core_state(false);
        JValue empty = j_array_new(fresh);
        int vals1[1] = {7};
        JValue one = int_array(fresh, vals1, 1u);
        size_t m2;
        CHECK(fresh->rtf_rng_seeded == 0);
        out = j_value_float(-1.0);
        CHECK(call1(fresh, "random.shuffle", empty, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        out = j_value_float(-1.0);
        CHECK(call1(fresh, "random.shuffle", one, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        CHECK(fresh->rtf_rng_seeded == 0); /* no implicit seed happened */
        CHECK(j_array_len(fresh, empty) == 0u);
        CHECK(j_array_len(fresh, one) == 1u);
        m2 = j_root_mark(fresh);
        j_root_push(fresh, &one);
        OK(i64_of(fresh, j_array_get(fresh, one, 0u)) == 7);
        j_root_restore(fresh, m2);
        j_rt_free(fresh);
    }
    seed_with(s, 42);
    {
        JValue empty = j_array_new(s);
        int vals1[1] = {7};
        JValue one = int_array(s, vals1, 1u);
        mark = j_root_mark(s);
        j_root_push(s, &empty);
        j_root_push(s, &one);
        out = j_value_float(-1.0);
        CHECK(call1(s, "random.shuffle", empty, &out) == JR_OK);
        out = j_value_float(-1.0);
        CHECK(call1(s, "random.shuffle", one, &out) == JR_OK);
        out = j_value_null();
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        OK(u64_of(s, out) == k_u64[2][0]); /* nothing consumed */
        j_root_restore(s, mark);
    }

    /* length-2 shuffle uses exactly j = next_int(2): for seed 42 the first
     * next_int(2) is 0 (x even) -> swap [0,1] -> [1,0]; consumes one draw */
    seed_with(s, 42);
    {
        int vals2[2] = {100, 200};
        JValue two = int_array(s, vals2, 2u);
        mark = j_root_mark(s);
        j_root_push(s, &two);
        out = j_value_null();
        CHECK(call1(s, "random.shuffle", two, &out) == JR_OK);
        OK(i64_of(s, j_array_get(s, two, 0u)) == 200);
        OK(i64_of(s, j_array_get(s, two, 1u)) == 100);
        out = j_value_null();
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        OK(u64_of(s, out) == k_u64[2][1]);
        j_root_restore(s, mark);
    }

    /* shuffle is in-place on the same Array object (alias sees the order),
     * moves references without copying, and the multiset is preserved */
    seed_with(s, 42);
    {
        int i;
        int seen[10];
        int vals[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
        JValue xs = int_array(s, vals, 10u);
        JValue alias;
        void* before;
        mark = j_root_mark(s);
        j_root_push(s, &xs);
        alias = xs;
        before = xs.as.ptr;
        out = j_value_float(-1.0);
        CHECK(call1(s, "random.shuffle", xs, &out) == JR_OK);
        CHECK(out.tag == JV_NULL);
        CHECK(xs.as.ptr == before);
        CHECK(alias.as.ptr == before);
        for (i = 0; i < 10; ++i) {
            seen[i] = 0;
            OK(i64_of(s, j_array_get(s, xs, (size_t)i)) ==
               (int64_t)k_shuffle[2][i]);
        }
        for (i = 0; i < 10; ++i) {
            int v = (int)i64_of(s, j_array_get(s, xs, (size_t)i));
            CHECK(v >= 0 && v < 10);
            seen[v]++;
        }
        for (i = 0; i < 10; ++i) OK(seen[i] == 1);
        j_root_restore(s, mark);
    }

    /* larger shuffle: permutation of 0..99, deterministic for seed 0 */
    seed_with(s, 0);
    {
        int vals[100];
        int i;
        int count[100];
        JValue xs;
        for (i = 0; i < 100; ++i) vals[i] = i;
        xs = int_array(s, vals, 100u);
        mark = j_root_mark(s);
        j_root_push(s, &xs);
        out = j_value_null();
        CHECK(call1(s, "random.shuffle", xs, &out) == JR_OK);
        for (i = 0; i < 100; ++i) count[i] = 0;
        for (i = 0; i < 100; ++i) {
            int v = (int)i64_of(s, j_array_get(s, xs, (size_t)i));
            CHECK(v >= 0 && v < 100);
            count[v]++;
        }
        for (i = 0; i < 100; ++i) OK(count[i] == 1);
        j_root_restore(s, mark);
    }

    j_rt_free(s);
    printf("rtf_random choice/shuffle: OK\n");
}

/* ---- group 5: seeding, implicit seed, randomize reproducibility ---- */

static void test_seeding_and_randomize(void) {
    /* implicit first seed: only a real draw seeds */
    {
        JState* s = new_core_state(false);
        CHECK(s->rtf_rng_seeded == 0);
        CHECK(throws_as(s, "random.next_int", j_value_int(0), "HostRange",
                        "random.next_int: range"));
        CHECK(s->rtf_rng_seeded == 0);
        CHECK(throws_as2(s, "random.next_range", j_value_int(3),
                         j_value_int(3), "HostRange",
                         "random.next_range: range"));
        CHECK(s->rtf_rng_seeded == 0);
        {
            JValue empty = j_array_new(s);
            size_t mark = j_root_mark(s);
            j_root_push(s, &empty);
            CHECK(throws_as(s, "random.choice", empty, "HostRange",
                            "random.choice: range"));
            CHECK(s->rtf_rng_seeded == 0);
            j_root_restore(s, mark);
        }
        {
            int v1[1] = {5};
            JValue one = int_array(s, v1, 1u);
            JValue out = j_value_float(-1.0);
            size_t mark = j_root_mark(s);
            j_root_push(s, &one);
            CHECK(call1(s, "random.shuffle", one, &out) == JR_OK);
            CHECK(s->rtf_rng_seeded == 0);
            j_root_restore(s, mark);
        }
        {
            JValue out = j_value_null();
            CHECK(call0(s, "random.next_u64", &out) == JR_OK);
            CHECK(s->rtf_rng_seeded == 1);
            CHECK(u64_of(s, out) != 0u || true); /* just a real u64 */
        }
        /* every JState has its own generator: re-seeding one does not touch
         * another one's seeded flag/state */
        {
            JState* b = new_core_state(false);
            JValue out = j_value_null();
            CHECK(b->rtf_rng_seeded == 0);
            seed_with(s, 42);
            CHECK(b->rtf_rng_seeded == 0);
            CHECK(call0(b, "random.next_u64", &out) == JR_OK);
            CHECK(b->rtf_rng_seeded == 1);
            j_rt_free(b);
        }
        j_rt_free(s);
    }

    /* seed() fully resets: unrelated to the previous state */
    {
        JState* s = new_core_state(false);
        JValue out = j_value_null();
        int i;
        seed_with(s, 42);
        for (i = 0; i < 3; ++i) {
            CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        }
        seed_with(s, 0);
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        OK(u64_of(s, out) == k_u64[0][0]);
        CHECK(call0(s, "random.next_u64", &out) == JR_OK);
        OK(u64_of(s, out) == k_u64[0][1]);
        j_rt_free(s);
    }

    /* randomize(): returns a non-negative seed in 0..2^64-1 and replays */
    {
        JState* s = new_core_state(false);
        JValue sv = j_value_null();
        JValue a = j_value_null();
        JValue b = j_value_null();
        uint64_t sval;
        CHECK(s->rtf_rng_seeded == 0);
        CHECK(call0(s, "random.randomize", &sv) == JR_OK);
        CHECK(s->rtf_rng_seeded == 1);
        CHECK(j_value_is_int(sv));
        if (sv.tag == JV_BIGINT) {
            const JBigInt* bb = (const JBigInt*)sv.as.ptr;
            CHECK(bb != NULL && bb->sign == 0);
            CHECK(bb->nlimbs <= 2u);
        } else {
            CHECK(sv.as.i >= 0);
        }
        sval = u64_of(s, sv);
        CHECK(call0(s, "random.next_u64", &a) == JR_OK);
        seed_with_big(s, "0"); /* deliberately unrelated seed */
        {
            JValue sdec = j_value_null();
            /* re-seed with the exact returned seed via a BigInt literal */
            char dec[32];
            snprintf(dec, sizeof dec, "%llu", (unsigned long long)sval);
            sdec = big(s, dec);
            {
                size_t mark = j_root_mark(s);
                JValue out2 = j_value_null();
                j_root_push(s, &sdec);
                CHECK(call1(s, "random.seed", sdec, &out2) == JR_OK);
                j_root_restore(s, mark);
            }
        }
        CHECK(call0(s, "random.next_u64", &b) == JR_OK);
        OK(u64_of(s, a) == u64_of(s, b));
        j_rt_free(s);
    }

    /* randomize twice gives independent-looking seeds / no fixed value
     * assertion (non-deterministic by contract); each return replays. */
    {
        JState* s = new_core_state(false);
        int i;
        for (i = 0; i < 3; ++i) {
            JValue sv = j_value_null();
            JValue a = j_value_null();
            JValue b = j_value_null();
            uint64_t sval;
            char dec[32];
            JValue sdec;
            size_t mark;
            CHECK(call0(s, "random.randomize", &sv) == JR_OK);
            sval = u64_of(s, sv);
            CHECK(call0(s, "random.next_u64", &a) == JR_OK);
            snprintf(dec, sizeof dec, "%llu", (unsigned long long)sval);
            sdec = big(s, dec);
            mark = j_root_mark(s);
            j_root_push(s, &sdec);
            {
                JValue o = j_value_null();
                CHECK(call1(s, "random.seed", sdec, &o) == JR_OK);
            }
            CHECK(call0(s, "random.next_u64", &b) == JR_OK);
            OK(u64_of(s, a) == u64_of(s, b));
            j_root_restore(s, mark);
        }
        j_rt_free(s);
    }

    printf("rtf_random seeding/randomize: OK\n");
    (void)0;
}

/* ---- group 6: GC stress over success and failure paths ---- */

static void stress_next_u64(JState* s, uint64_t* out_bits) {
    JValue out = j_value_null();
    size_t mark = j_root_mark(s);
    j_root_push(s, &out);
    CHECK(call0(s, "random.next_u64", &out) == JR_OK);
    *out_bits = u64_of(s, out);
    j_root_restore(s, mark);
}

static void test_gc_stress(void) {
    JState* s = new_core_state(false);
    size_t mark = j_root_mark(s);
    int vals[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    JValue xs;
    JValue bigarr;
    JValue out;
    int i;
    uint64_t bits;

    xs = int_array(s, vals, 10u);
    j_root_push(s, &xs);
    /* a 1000-element array for the stress shuffle (built before stress) */
    bigarr = j_array_new(s);
    for (i = 0; i < 1000; ++i) {
        j_array_push(s, bigarr, j_value_int((int64_t)i));
    }
    j_root_push(s, &bigarr);

    /* Build every binding/function handle before enabling stress, so the
     * only allocations under stress are the rows' own results. */
    CHECK(jfn(s, "random.seed").tag == JV_FUNCTION && xs.tag == JV_ARRAY);

    j_gc_set_auto(s, true);
    j_gc_set_stress(s, true);

    /* seed(42) then the 8 u64 vector values (positive BigInts under stress) */
    seed_with(s, 42);
    for (i = 0; i < 8; ++i) {
        bits = 0;
        stress_next_u64(s, &bits);
        OK(bits == k_u64[2][i]);
    }

    /* deterministic re-seed + next_int / next_float / next_bool under stress */
    seed_with(s, 0);
    for (i = 0; i < 8; ++i) {
        size_t m2 = j_root_mark(s);
        JValue o = j_value_null();
        j_root_push(s, &o);
        CHECK(call1(s, "random.next_int", j_value_int(10), &o) == JR_OK);
        OK(i64_of(s, o) == (int64_t)k_int10[0][i]);
        j_root_restore(s, m2);
    }
    seed_with(s, 1);
    for (i = 0; i < 5; ++i) {
        size_t m2 = j_root_mark(s);
        JValue o = j_value_null();
        j_root_push(s, &o);
        CHECK(call0(s, "random.next_float", &o) == JR_OK);
        CHECK(o.tag == JV_FLOAT);
        OK(double_bits(o.as.f) == k_float_bits[1][i]);
        j_root_restore(s, m2);
    }
    seed_with(s, 42);
    for (i = 0; i < 16; ++i) {
        size_t m2 = j_root_mark(s);
        JValue o = j_value_null();
        j_root_push(s, &o);
        CHECK(call0(s, "random.next_bool", &o) == JR_OK);
        CHECK(o.tag == JV_BOOL);
        OK(o.as.b == (k_bool[2][i] != 0));
        j_root_restore(s, m2);
    }

    /* next_range with big values (allocates span/result BigInts) */
    seed_with(s, 42);
    {
        size_t m2 = j_root_mark(s);
        JValue lo = j_value_null();
        JValue hi = j_value_null();
        JValue o = j_value_null();
        j_root_push(s, &lo);
        j_root_push(s, &hi);
        j_root_push(s, &o);
        lo = big(s, "18446744073709551623");
        hi = big(s, "18446744073709551633");
        CHECK(call2(s, "random.next_range", lo, hi, &o) == JR_OK);
        CHECK(int_is_decimal(s, o, "18446744073709551625"));
        j_root_restore(s, m2);
    }

    /* choice and shuffle under stress: values stay the deterministic ones */
    seed_with(s, 2);
    {
        size_t m2 = j_root_mark(s);
        JValue o = j_value_null();
        j_root_push(s, &o);
        CHECK(call1(s, "random.choice", xs, &o) == JR_OK);
        CHECK(j_value_is_int(o));
        CHECK(i64_of(s, o) >= 0 && i64_of(s, o) < 10);
        j_root_restore(s, m2);
    }
    seed_with(s, 42);
    {
        size_t m2 = j_root_mark(s);
        JValue o = j_value_null();
        j_root_push(s, &o);
        CHECK(call1(s, "random.shuffle", xs, &o) == JR_OK);
        CHECK(o.tag == JV_NULL);
        for (i = 0; i < 10; ++i) {
            OK(i64_of(s, j_array_get(s, xs, (size_t)i)) ==
               (int64_t)k_shuffle[2][i]);
        }
        j_root_restore(s, m2);
    }

    /* shuffle a 1000-element array: permutation is preserved under stress */
    seed_with(s, 0);
    {
        size_t m2 = j_root_mark(s);
        JValue o = j_value_null();
        int count[1000];
        int k;
        j_root_push(s, &o);
        CHECK(call1(s, "random.shuffle", bigarr, &o) == JR_OK);
        for (k = 0; k < 1000; ++k) count[k] = 0;
        for (k = 0; k < 1000; ++k) {
            int v = (int)i64_of(s, j_array_get(s, bigarr, (size_t)k));
            CHECK(v >= 0 && v < 1000);
            count[v]++;
        }
        for (k = 0; k < 1000; ++k) OK(count[k] == 1);
        j_root_restore(s, m2);
    }

    /* next_int(2^64-1) through the host row under stress: the result is
     * 0..2^64-2 as a positive int (seed 42 first draw is accepted) */
    seed_with(s, 42);
    {
        size_t m2 = j_root_mark(s);
        JValue bm1 = j_value_null();
        JValue o = j_value_null();
        j_root_push(s, &bm1);
        j_root_push(s, &o);
        bm1 = big(s, "18446744073709551615");
        CHECK(call1(s, "random.next_int", bm1, &o) == JR_OK);
        OK(u64_of(s, o) == k_u64[2][0]);
        j_root_restore(s, m2);
    }

    /* error paths under stress: HostRange must unwind cleanly and leave the
     * state unchanged */
    seed_with(s, 42);
    CHECK(throws_as(s, "random.next_int", j_value_int(0), "HostRange",
                    "random.next_int: range"));
    seed_with(s, 42);
    CHECK(throws_as2(s, "random.next_range", j_value_int(9), j_value_int(9),
                     "HostRange", "random.next_range: range"));
    seed_with(s, 42);
    {
        /* empty array: allocate only the array (rooted) */
        size_t m2 = j_root_mark(s);
        JValue empty = j_array_new(s);
        j_root_push(s, &empty);
        CHECK(throws_as(s, "random.choice", empty, "HostRange",
                        "random.choice: range"));
        j_root_restore(s, m2);
    }
    out = j_value_null();
    CHECK(call0(s, "random.next_u64", &out) == JR_OK);
    OK(u64_of(s, out) == k_u64[2][0]);

    /* randomize under stress then replay */
    {
        size_t m2 = j_root_mark(s);
        JValue sv = j_value_null();
        JValue a = j_value_null();
        JValue b = j_value_null();
        JValue sdec = j_value_null();
        uint64_t sval;
        char dec[32];
        j_root_push(s, &sv);
        j_root_push(s, &a);
        j_root_push(s, &b);
        j_root_push(s, &sdec);
        CHECK(call0(s, "random.randomize", &sv) == JR_OK);
        sval = u64_of(s, sv);
        CHECK(call0(s, "random.next_u64", &a) == JR_OK);
        snprintf(dec, sizeof dec, "%llu", (unsigned long long)sval);
        sdec = big(s, dec);
        {
            JValue o = j_value_null();
            CHECK(call1(s, "random.seed", sdec, &o) == JR_OK);
        }
        CHECK(call0(s, "random.next_u64", &b) == JR_OK);
        OK(u64_of(s, a) == u64_of(s, b));
        j_root_restore(s, m2);
    }

    j_gc_set_stress(s, false);
    j_root_restore(s, mark);
    j_rt_free(s);
    printf("rtf_random gc stress: OK\n");
}

/* ---- group 7: two-JState isolation ---- */

static void test_state_isolation(void) {
    JState* a = new_core_state(false);
    JState* b = new_core_state(false);
    JValue out = j_value_null();
    int i;

    seed_with(a, 42);
    seed_with(b, 0);
    for (i = 0; i < 8; ++i) {
        out = j_value_null();
        CHECK(call0(a, "random.next_u64", &out) == JR_OK);
        OK(u64_of(a, out) == k_u64[2][i]);
        out = j_value_null();
        CHECK(call0(b, "random.next_u64", &out) == JR_OK);
        OK(u64_of(b, out) == k_u64[0][i]);
    }
    /* b is seeded; a randomize must not alter b; both have seeded flags */
    CHECK(a->rtf_rng_seeded == 1 && b->rtf_rng_seeded == 1);
    {
        JValue tmp = j_value_null();
        CHECK(call0(a, "random.randomize", &tmp) == JR_OK);
    }
    /* re-seed b to 0 and check its sequence again (a's calls had no effect) */
    seed_with(b, 0);
    out = j_value_null();
    CHECK(call0(b, "random.next_u64", &out) == JR_OK);
    OK(u64_of(b, out) == k_u64[0][0]);
    j_rt_free(a);
    /* freeing a must not disturb b */
    out = j_value_null();
    CHECK(call0(b, "random.next_u64", &out) == JR_OK);
    OK(u64_of(b, out) == k_u64[0][1]);
    j_rt_free(b);

    /* a fresh state starts unseeded independent of previously freed states */
    {
        JState* c = new_core_state(false);
        CHECK(c->rtf_rng_seeded == 0);
        for (i = 0; i < 4; ++i) CHECK(c->rtf_rng_state[i] == 0u);
        j_rt_free(c);
    }
    printf("rtf_random state isolation: OK\n");
}

/* ---- group 8: rejection-sampling white-box, uniformity smoke, small
 * shuffle coverage (R-08 / R-10 / rejection path) ---- */

static void test_rejection_and_smoke(void) {
    /* A state whose first xoshiro256** output is 0 (s[1] == 0): for
     * bound == 2^64-1 the threshold is 1, so that first draw must be
     * rejected and the next draw is returned as x mod bound. */
    {
        uint64_t a[4] = {1u, 0u, 0u, 0u};
        uint64_t b[4] = {1u, 0u, 0u, 0u};
        uint64_t x1 = rtf_rng_next_u64(a);
        uint64_t x2 = rtf_rng_next_u64(b);
        uint64_t want;
        uint64_t got;
        int i;
        OK(x1 == 0u);
        x2 = rtf_rng_next_u64(b);
        want = x2 % UINT64_MAX;
        got = rtf_rng_below_u64(a, UINT64_MAX);
        OK(got == want);
        /* exactly two draws were consumed (the 0 was rejected) */
        for (i = 0; i < 4; ++i) OK(a[i] == b[i]);
    }

    /* Uniformity smoke with a fixed seed and generous bands (never flaky:
     * the values are deterministic for the seed). */
    {
        JState* s = new_core_state(false);
        int counts[10];
        int i;
        int trues = 0;
        double sum = 0.0;
        int bad = 0;
        for (i = 0; i < 10; ++i) counts[i] = 0;
        seed_with(s, 20261225);
        for (i = 0; i < 20000; ++i) {
            JValue out = j_value_null();
            int64_t b;
            CHECK(call1(s, "random.next_int", j_value_int(10), &out) == JR_OK);
            b = i64_of(s, out);
            CHECK(b >= 0 && b < 10);
            counts[b]++;
        }
        for (i = 0; i < 10; ++i) {
            if (counts[i] < 1700 || counts[i] > 2300) bad = 1;
        }
        OK(bad == 0);
        seed_with(s, 20261225);
        for (i = 0; i < 20000; ++i) {
            JValue out = j_value_null();
            CHECK(call0(s, "random.next_bool", &out) == JR_OK);
            CHECK(out.tag == JV_BOOL);
            if (out.as.b) trues++;
        }
        OK(trues >= 9000 && trues <= 11000);
        seed_with(s, 20261225);
        for (i = 0; i < 20000; ++i) {
            JValue out = j_value_null();
            CHECK(call0(s, "random.next_float", &out) == JR_OK);
            CHECK(out.tag == JV_FLOAT);
            sum += out.as.f;
        }
        OK(sum / 20000.0 >= 0.48 && sum / 20000.0 <= 0.52);
        j_rt_free(s);
    }

    /* shuffle length 2 / 3 over deterministic seeds: both length-2 orders
     * occur and at least five of the six length-3 permutations occur. */
    {
        JState* s = new_core_state(false);
        int seen2[2];
        int seen3[6];
        int i;
        for (i = 0; i < 2; ++i) seen2[i] = 0;
        for (i = 0; i < 6; ++i) seen3[i] = 0;
        for (i = 0; i < 32; ++i) {
            int vals[2] = {0, 1};
            JValue arr = int_array(s, vals, 2u);
            size_t mark = j_root_mark(s);
            JValue out = j_value_null();
            int a;
            int b;
            j_root_push(s, &arr);
            seed_with(s, i);
            CHECK(call1(s, "random.shuffle", arr, &out) == JR_OK);
            a = (int)i64_of(s, j_array_get(s, arr, 0u));
            b = (int)i64_of(s, j_array_get(s, arr, 1u));
            CHECK((a == 0 && b == 1) || (a == 1 && b == 0));
            seen2[a]++;
            j_root_restore(s, mark);
        }
        OK(seen2[0] > 0 && seen2[1] > 0);
        for (i = 0; i < 60; ++i) {
            int vals[3] = {0, 1, 2};
            JValue arr = int_array(s, vals, 3u);
            size_t mark = j_root_mark(s);
            JValue out = j_value_null();
            int a;
            int b;
            int c;
            int code;
            j_root_push(s, &arr);
            seed_with(s, i);
            CHECK(call1(s, "random.shuffle", arr, &out) == JR_OK);
            a = (int)i64_of(s, j_array_get(s, arr, 0u));
            b = (int)i64_of(s, j_array_get(s, arr, 1u));
            c = (int)i64_of(s, j_array_get(s, arr, 2u));
            CHECK(a != b && a != c && b != c && a >= 0 && a < 3 && b >= 0 &&
                  b < 3 && c >= 0 && c < 3);
            code = a * 9 + b * 3 + c;
            if (code == 5) seen3[0]++;       /* 0,1,2 */
            else if (code == 7) seen3[1]++;  /* 0,2,1 */
            else if (code == 11) seen3[2]++; /* 1,0,2 */
            else if (code == 15) seen3[3]++; /* 1,2,0 */
            else if (code == 19) seen3[4]++; /* 2,0,1 */
            else if (code == 21) seen3[5]++; /* 2,1,0 */
            j_root_restore(s, mark);
        }
        {
            int distinct = 0;
            for (i = 0; i < 6; ++i) {
                if (seen3[i] > 0) distinct++;
            }
            OK(distinct >= 5);
        }
        j_rt_free(s);
    }
    printf("rtf_random rejection / uniformity smoke / shuffle coverage: OK\n");
}

int main(void) {
    test_registry_anchors();
    test_algorithm_vectors();
    test_ranges_and_errors();
    test_choice_shuffle();
    test_seeding_and_randomize();
    test_gc_stress();
    test_state_isolation();
    test_rejection_and_smoke();
    printf("rtf_random: all groups OK (%d checks)\n", g_checks);
    return 0;
}
