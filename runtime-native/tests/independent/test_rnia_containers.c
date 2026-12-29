/* Independent verification: RN-I-A container/value opcodes (0x19..0x30).
 * Array/Tuple/Dict/Set construction and access, LEN/SEQ_CONTAINS/STR_CONCAT,
 * the deep VALUE_EQ channel, plus the negative classes (tag/range/domain/
 * unhashable/not-found/underflow/depth) with zero-side-effect evidence.
 *
 * Contract: docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md sections 2.4/2.5/3
 * and matrix rows RN-I-A-P-01..08 / RN-I-A-N-01..05. Hand-written bytecode
 * (raw uint32 arrays + j_vm_encode_op) with class/handle constants; the
 * builder channel is exercised in test_rnia_global.c. */
#include "rnia_check.h"


#include <signal.h>


/* Trivial native for the VALUE_EQ identity probes. */
static JResult rnia_veq_null_cb(JState* s, const JValue* args, size_t argc,
                                JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_null();
    return JR_OK;
}

/* ---- RN-I-A-P-01: NEW_ARRAY/PUSH/POP/LEN LIFO, reference semantics ---- */

static void test_p01_array_lifo(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Reference semantics: two handles to one array, PUSH through one is
     * visible through the other; PUSH consumes both operands. */
    {
        JValue k[1];
        k[0] = rnia_big_i64(s, 7);
        uint32_t code[8];
        code[0] = rnia_u(JO_NEW_ARRAY, 0);
        code[1] = rnia_u(JO_STORE_LOCAL, 0);
        code[2] = rnia_u(JO_LOAD_LOCAL, 0);          /* handle A */
        code[3] = rnia_u(JO_LOAD_LOCAL, 0);          /* handle B (same) */
        code[4] = rnia_u(JO_LOAD_CONST, 0);
        code[5] = rnia_u(JO_ARRAY_PUSH, 0);          /* push through B */
        code[6] = rnia_u(JO_LEN, 0);                 /* LEN through A */
        code[7] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "refvis", 0, 1, k, 1, code, 8);
        JValue out = rnia_run0(s, fn);
        rnia_expect_big_i64(s, out, 1);
    }

    /* LIFO: pushes 1,2,3 then pops -> (3,2,1); each POP consumed the array
     * and produced the removed element. */
    {
        JValue k[3];
        k[0] = rnia_big_i64(s, 1);
        k[1] = rnia_big_i64(s, 2);
        k[2] = rnia_big_i64(s, 3);
        uint32_t code[16];
        size_t ci = 0;
        code[ci++] = rnia_u(JO_NEW_ARRAY, 0);
        code[ci++] = rnia_u(JO_STORE_LOCAL, 0);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 0);
        code[ci++] = rnia_u(JO_LOAD_CONST, 0);
        code[ci++] = rnia_u(JO_ARRAY_PUSH, 0);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 0);
        code[ci++] = rnia_u(JO_LOAD_CONST, 1);
        code[ci++] = rnia_u(JO_ARRAY_PUSH, 0);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 0);
        code[ci++] = rnia_u(JO_LOAD_CONST, 2);
        code[ci++] = rnia_u(JO_ARRAY_PUSH, 0);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 0);
        code[ci++] = rnia_u(JO_ARRAY_POP, 0);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 0);
        code[ci++] = rnia_u(JO_ARRAY_POP, 0);
        code[ci++] = rnia_u(JO_LOAD_LOCAL, 0);
        CHECK(ci == 16);
        uint32_t code2[20];
        memcpy(code2, code, ci * sizeof(uint32_t));
        code2[ci++] = rnia_u(JO_ARRAY_POP, 0);
        code2[ci++] = rnia_u(JO_NEW_TUPLE, 3);
        code2[ci++] = rnia_u(JO_RET, 0);
        CHECK(ci == 19);
        JValue fn = rnia_fn(s, "lifo", 0, 1, k, 3, code2, ci);
        JValue out = rnia_run0(s, fn);
        CHECK_C(out.tag == JV_TUPLE);
        CHECK_C(j_tuple_len(s, out) == 3);
        rnia_expect_big_i64(s, j_tuple_get(s, out, 0), 3);
        rnia_expect_big_i64(s, j_tuple_get(s, out, 1), 2);
        rnia_expect_big_i64(s, j_tuple_get(s, out, 2), 1);
    }

    /* LEN returns JV_BIGINT (no JV_INT; contract 3.3). */
    {
        uint32_t code[3];
        code[0] = rnia_u(JO_NEW_ARRAY, 0);
        code[1] = rnia_u(JO_LEN, 0);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "len0", 0, 0, NULL, 0, code, 3);
        JValue out = rnia_run0(s, fn);
        CHECK_C(j_value_is_int(out));
        rnia_expect_big_i64(s, out, 0);
    }

    /* Empty-array POP: the C API abort path is a recoverable JR_ERR_RANGE
     * in the VM channel (contract 3.1 POP channel difference). */
    {
        uint32_t lines[3] = {11, 12, 13};
        uint32_t code[3];
        code[0] = rnia_u(JO_NEW_ARRAY, 0);
        code[1] = rnia_u(JO_ARRAY_POP, 0);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "emptypop", 0, 0, NULL, 0, code, 3);
        j_vm_function_set_line_table(s, fn, lines);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_RANGE);
        CHECK_C(err.fn.as.ptr == fn.as.ptr);
        CHECK_C(err.ip == 1);
        CHECK_C(err.line == 12);
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-02 / N-02: GET/SET, nesting, visibility, bounds ---- */

static void test_p02_get_set(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Host-built nested array: outer = [inner]; inner = [10, 20]. */
    JValue inner = j_array_new(s);
    j_root_push(s, &inner);
    j_array_push(s, inner, rnia_big_i64(s, 10));
    j_array_push(s, inner, rnia_big_i64(s, 20));
    JValue outer = j_array_new(s);
    j_array_push(s, outer, inner);
    j_root_push(s, &outer);

    /* GET through the parent returns the child handle; SET through the
     * retrieved handle is visible via a fresh parent GET; GET/SET roundtrip
     * in range; the old value snapshot stays intact. */
    JValue k[4];
    k[0] = outer;
    j_root_push(s, &k[0]);
    k[1] = rnia_big_i64(s, 0);
    j_root_push(s, &k[1]);
    k[2] = rnia_big_i64(s, 1);
    j_root_push(s, &k[2]);
    k[3] = rnia_big_i64(s, 99);
    j_root_push(s, &k[3]);
    uint32_t code[16];
    size_t ci = 0;
    code[ci++] = rnia_u(JO_LOAD_CONST, 0);       /* outer */
    code[ci++] = rnia_u(JO_LOAD_CONST, 1);
    code[ci++] = rnia_u(JO_ARRAY_GET, 0);        /* -> inner */
    code[ci++] = rnia_u(JO_STORE_LOCAL, 0);
    code[ci++] = rnia_u(JO_LOAD_LOCAL, 0);
    code[ci++] = rnia_u(JO_LOAD_CONST, 2);
    code[ci++] = rnia_u(JO_ARRAY_GET, 0);        /* -> 20 */
    code[ci++] = rnia_u(JO_STORE_LOCAL, 1);      /* old snapshot */
    code[ci++] = rnia_u(JO_LOAD_LOCAL, 0);
    code[ci++] = rnia_u(JO_LOAD_CONST, 2);
    code[ci++] = rnia_u(JO_LOAD_CONST, 3);
    code[ci++] = rnia_u(JO_ARRAY_SET, 0);        /* inner[1] = 99 */
    code[ci++] = rnia_u(JO_LOAD_CONST, 0);       /* fresh parent GET */
    code[ci++] = rnia_u(JO_LOAD_CONST, 1);
    code[ci++] = rnia_u(JO_ARRAY_GET, 0);
    CHECK(ci == 15);
    uint32_t code2[20];
    memcpy(code2, code, ci * sizeof(uint32_t));
    code2[ci++] = rnia_u(JO_LOAD_CONST, 2);
    code2[ci++] = rnia_u(JO_ARRAY_GET, 0);       /* -> 99 (visible) */
    code2[ci++] = rnia_u(JO_LOAD_LOCAL, 1);      /* old value 20 */
    code2[ci++] = rnia_u(JO_NEW_TUPLE, 2);
    code2[ci++] = rnia_u(JO_RET, 0);
    CHECK(ci == 20);
    JValue fn = rnia_fn(s, "getset", 0, 2, k, 4, code2, ci);
    JValue out = rnia_run0(s, fn);
    CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 2);
    rnia_expect_big_i64(s, j_tuple_get(s, out, 0), 99);
    rnia_expect_big_i64(s, j_tuple_get(s, out, 1), 20);
    /* Host view through the original handles agrees. */
    rnia_expect_big_i64(s, j_array_get(s, inner, 1), 99);

    /* Out of range GET/SET -> RANGE; container unchanged (zero side
     * effects). */
    {
        uint32_t gcode[4];
        gcode[0] = rnia_u(JO_LOAD_CONST, 0);     /* outer (len 1) */
        gcode[1] = rnia_u(JO_LOAD_CONST, 2);     /* idx 1 */
        gcode[2] = rnia_u(JO_ARRAY_GET, 0);
        gcode[3] = rnia_u(JO_RET, 0);
        JValue fg = rnia_fn(s, "getoob", 0, 0, k, 4, gcode, 4);
        rnia_run_err(s, fg, NULL, 0, JR_ERR_RANGE);
        CHECK_C(j_array_len(s, outer) == 1);
        rnia_vm_idle(s);

        uint32_t scode[5];
        scode[0] = rnia_u(JO_LOAD_CONST, 0);
        scode[1] = rnia_u(JO_LOAD_CONST, 2);
        scode[2] = rnia_u(JO_LOAD_CONST, 3);
        scode[3] = rnia_u(JO_ARRAY_SET, 0);
        scode[4] = rnia_u(JO_RET, 0);
        JValue fs = rnia_fn(s, "setoob", 0, 0, k, 4, scode, 5);
        rnia_run_err(s, fs, NULL, 0, JR_ERR_RANGE);
        CHECK_C(j_array_len(s, outer) == 1);
        rnia_vm_idle(s);
    }

    {
        JValue kk[2];
        kk[0] = outer;
        j_root_push(s, &kk[0]);
        kk[1] = rnia_big_i64(s, -1);
        j_root_push(s, &kk[1]);
        uint32_t ncode[4];
        ncode[0] = rnia_u(JO_LOAD_CONST, 0);
        ncode[1] = rnia_u(JO_LOAD_CONST, 1);
        ncode[2] = rnia_u(JO_ARRAY_GET, 0);
        ncode[3] = rnia_u(JO_RET, 0);
        JValue fnn = rnia_fn(s, "getneg", 0, 0, kk, 2, ncode, 4);
        rnia_run_err(s, fnn, NULL, 0, JR_ERR_BAD_VALUE);

        JValue kh[2];
        kh[0] = outer;
        j_root_push(s, &kh[0]);
        kh[1] = rnia_big(s, "18446744073709551616");  /* 2^64 > INT64_MAX */
        j_root_push(s, &kh[1]);
        JValue fnh = rnia_fn(s, "gethuge", 0, 0, kh, 2, ncode, 4);
        rnia_run_err(s, fnh, NULL, 0, JR_ERR_RANGE);
    }

    /* TUPLE_GET obeys the same domain order (tag -> negative -> range). */
    {
        JValue items[1];
        items[0] = rnia_big_i64(s, 5);
        JValue tup = j_tuple_new(s, items, 1);
        j_root_push(s, &tup);
        JValue kt[2];
        kt[0] = tup;
        j_root_push(s, &kt[0]);
        kt[1] = rnia_big_i64(s, -3);
        j_root_push(s, &kt[1]);
        uint32_t tcode[4];
        tcode[0] = rnia_u(JO_LOAD_CONST, 0);
        tcode[1] = rnia_u(JO_LOAD_CONST, 1);
        tcode[2] = rnia_u(JO_TUPLE_GET, 0);
        tcode[3] = rnia_u(JO_RET, 0);
        JValue ftn = rnia_fn(s, "tupneg", 0, 0, kt, 2, tcode, 4);
        rnia_run_err(s, ftn, NULL, 0, JR_ERR_BAD_VALUE);
        kt[1] = rnia_big_i64(s, 1);
        j_root_push(s, &kt[1]);
        JValue ftr = rnia_fn(s, "tupoor", 0, 0, kt, 2, tcode, 4);
        rnia_run_err(s, ftr, NULL, 0, JR_ERR_RANGE);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- RN-I-A-P-03: NEW_TUPLE order, n=0/1/3, operand consumption ---- */

static void test_p03_new_tuple(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue k[3];
    k[0] = rnia_big_i64(s, 10);
    j_root_push(s, &k[0]);
    k[1] = rnia_big_i64(s, 20);
    j_root_push(s, &k[1]);
    k[2] = rnia_strz(s, "x");
    j_root_push(s, &k[2]);

    /* n=3: the first value pushed is index 0 (source stack order is tuple
     * order); TUPLE_GET takes its BIGINT index from the operand stack. */
    JValue k4[4];
    k4[0] = k[0];
    k4[1] = k[1];
    k4[2] = k[2];
    k4[3] = rnia_big_i64(s, 0);
    j_root_push(s, &k4[3]);
    uint32_t code[7];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_LOAD_CONST, 1);
    code[2] = rnia_u(JO_LOAD_CONST, 2);
    code[3] = rnia_u(JO_NEW_TUPLE, 3);
    code[4] = rnia_u(JO_LOAD_CONST, 3);          /* index 0 */
    code[5] = rnia_u(JO_TUPLE_GET, 0);
    code[6] = rnia_u(JO_RET, 0);
    JValue fn = rnia_fn(s, "tup3", 0, 0, k4, 4, code, 7);
    JValue out = rnia_run0(s, fn);
    rnia_expect_big_i64(s, out, 10);

    /* TUPLE_GET 2 -> "x" (identity). */
    k4[3] = rnia_big_i64(s, 2);
    j_root_push(s, &k4[3]);
    JValue fn2 = rnia_fn(s, "tup3b", 0, 0, k4, 4, code, 7);
    out = rnia_run0(s, fn2);
    CHECK_C(out.tag == JV_STRING && out.as.ptr == k[2].as.ptr);

    /* n=1 and n=0. */
    uint32_t c1[3];
    c1[0] = rnia_u(JO_LOAD_CONST, 0);
    c1[1] = rnia_u(JO_NEW_TUPLE, 1);
    c1[2] = rnia_u(JO_RET, 0);
    JValue f1 = rnia_fn(s, "tup1", 0, 0, k, 3, c1, 3);
    out = rnia_run0(s, f1);
    CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 1);
    rnia_expect_same(j_tuple_get(s, out, 0), k[0]);

    uint32_t c0[2];
    c0[0] = rnia_u(JO_NEW_TUPLE, 0);
    c0[1] = rnia_u(JO_RET, 0);
    JValue f0 = rnia_fn(s, "tup0", 0, 0, NULL, 0, c0, 2);
    out = rnia_run0(s, f0);
    CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 0);

    /* NEW_TUPLE is immutable-copy: two runs give distinct tuple objects
     * with equal contents. */
    out = rnia_run0(s, f1);
    JValue out2 = rnia_run0(s, f1);
    CHECK_C(out.as.ptr != out2.as.ptr);

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-04: dict put/get/try_get/keys/values ---- */

static void test_p04_dict(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue key_a = rnia_strz(s, "a");
    j_root_push(s, &key_a);
    JValue key_b = rnia_strz(s, "b");
    j_root_push(s, &key_b);
    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);

    /* PUT two keys, then re-PUT "a" with a NEW value: len stays 2, the
     * insertion order is preserved (in-place update) and GET returns the
     * updated value. */
    JValue k[5];
    k[0] = dict;
    k[1] = key_a;
    k[2] = key_b;
    k[3] = rnia_big_i64(s, 1);
    j_root_push(s, &k[3]);
    k[4] = rnia_big_i64(s, 2);
    j_root_push(s, &k[4]);
    uint32_t code[16];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_LOAD_CONST, 1);
    code[2] = rnia_u(JO_LOAD_CONST, 3);
    code[3] = rnia_u(JO_DICT_PUT, 0);            /* a -> 1 */
    code[4] = rnia_u(JO_LOAD_CONST, 0);
    code[5] = rnia_u(JO_LOAD_CONST, 2);
    code[6] = rnia_u(JO_LOAD_CONST, 3);
    code[7] = rnia_u(JO_DICT_PUT, 0);            /* b -> 1 */
    code[8] = rnia_u(JO_LOAD_CONST, 0);
    code[9] = rnia_u(JO_LOAD_CONST, 1);
    code[10] = rnia_u(JO_LOAD_CONST, 4);
    code[11] = rnia_u(JO_DICT_PUT, 0);           /* a -> 2 in place */
    code[12] = rnia_u(JO_LOAD_CONST, 0);
    code[13] = rnia_u(JO_LOAD_CONST, 1);
    code[14] = rnia_u(JO_DICT_GET, 0);           /* read a -> 2 */
    code[15] = rnia_u(JO_RET, 0);
    JValue fn = rnia_fn(s, "dput", 0, 0, k, 5, code, 16);
    rnia_expect_big_i64(s, rnia_run0(s, fn), 2);
    CHECK_C(j_dict_len(s, dict) == 2);

    /* KEYS snapshot: order [a, b]; updating a in place keeps the order;
     * snapshots are isolated from later modification. */
    uint32_t kcode[3];
    kcode[0] = rnia_u(JO_LOAD_CONST, 0);
    kcode[1] = rnia_u(JO_DICT_KEYS, 0);
    kcode[2] = rnia_u(JO_RET, 0);
    JValue fkeys = rnia_fn(s, "dkeys", 0, 0, k, 4, kcode, 3);
    JValue snap = rnia_run0(s, fkeys);
    j_root_push(s, &snap);
    CHECK_C(j_array_len(s, snap) == 2);
    rnia_expect_same(j_array_get(s, snap, 0), key_a);
    rnia_expect_same(j_array_get(s, snap, 1), key_b);

    /* Host updates the dict after the snapshot: snapshot unchanged. */
    JValue key_c = rnia_strz(s, "c");
    j_root_push(s, &key_c);
    bool inserted = false;
    CHECK_C(j_dict_put(s, dict, key_c, rnia_big_i64(s, 3), &inserted) ==
            JR_OK);
    CHECK_C(inserted);
    CHECK_C(j_array_len(s, snap) == 2);          /* isolation */
    CHECK_C(j_dict_len(s, dict) == 3);
    JValue snap2 = rnia_run0(s, fkeys);
    CHECK_C(j_array_len(s, snap2) == 3);
    rnia_expect_same(j_array_get(s, snap2, 2), key_c);

    /* VALUES: same order as KEYS; values[i] is the value of keys[i]. */
    uint32_t vcode[3];
    vcode[0] = rnia_u(JO_LOAD_CONST, 0);
    vcode[1] = rnia_u(JO_DICT_VALUES, 0);
    vcode[2] = rnia_u(JO_RET, 0);
    JValue fvals = rnia_fn(s, "dvals", 0, 0, k, 4, vcode, 3);
    JValue vals = rnia_run0(s, fvals);
    j_root_push(s, &vals);
    JValue keys3 = rnia_run0(s, fkeys);
    j_root_push(s, &keys3);
    CHECK_C(j_array_len(s, vals) == j_array_len(s, keys3));
    for (size_t i = 0; i < j_array_len(s, keys3); ++i) {
        JValue kk = j_array_get(s, keys3, i);
        JValue vv = j_array_get(s, vals, i);
        JValue expect;
        bool found = false;
        CHECK_C(j_dict_get(s, dict, kk, &expect, &found) == JR_OK);
        CHECK_C(found);
        CHECK_C(vv.as.ptr == expect.as.ptr);
    }

    /* GET hit: value identity. */
    uint32_t getcode[4];
    getcode[0] = rnia_u(JO_LOAD_CONST, 0);
    getcode[1] = rnia_u(JO_LOAD_CONST, 1);
    getcode[2] = rnia_u(JO_DICT_GET, 0);
    getcode[3] = rnia_u(JO_RET, 0);
    JValue fget = rnia_fn(s, "dget", 0, 0, k, 4, getcode, 4);
    JValue got = rnia_run0(s, fget);
    JValue expect_a;
    bool found_a = false;
    CHECK_C(j_dict_get(s, dict, key_a, &expect_a, &found_a) == JR_OK);
    CHECK_C(got.as.ptr == expect_a.as.ptr);

    /* TRY_GET: hit -> [value][true]; miss -> [JV_NULL][false] with the
     * frozen two-value layout (v below, f on top). */
    {
        uint32_t tcode[7];
        tcode[0] = rnia_u(JO_LOAD_CONST, 0);
        tcode[1] = rnia_u(JO_LOAD_CONST, 1);     /* "a" present */
        tcode[2] = rnia_u(JO_DICT_TRY_GET, 0);
        tcode[3] = rnia_u(JO_STORE_LOCAL, 0);    /* f (TOS) */
        tcode[4] = rnia_u(JO_STORE_LOCAL, 1);    /* v */
        tcode[5] = rnia_u(JO_LOAD_LOCAL, 1);
        tcode[6] = rnia_u(JO_LOAD_LOCAL, 0);
        uint32_t tcode2[10];
        memcpy(tcode2, tcode, sizeof tcode);
        tcode2[7] = rnia_u(JO_NEW_TUPLE, 2);
        tcode2[8] = rnia_u(JO_RET, 0);
        JValue ftry = rnia_fn(s, "dtry_hit", 0, 2, k, 4, tcode2, 9);
        JValue out = rnia_run0(s, ftry);
        CHECK_C(out.tag == JV_TUPLE && j_tuple_len(s, out) == 2);
        CHECK_C(j_tuple_get(s, out, 1).tag == JV_BOOL &&
                j_tuple_get(s, out, 1).as.b == true);
        CHECK_C(j_tuple_get(s, out, 0).as.ptr == expect_a.as.ptr);

        /* miss channel: the const pool holds only the dict and a missing
         * key "zz". */
        JValue kz[2];
        kz[0] = dict;
        kz[1] = rnia_strz(s, "zz");
        uint32_t tcode3[9];
        tcode3[0] = rnia_u(JO_LOAD_CONST, 0);
        tcode3[1] = rnia_u(JO_LOAD_CONST, 1);    /* "zz" missing */
        tcode3[2] = rnia_u(JO_DICT_TRY_GET, 0);
        tcode3[3] = rnia_u(JO_STORE_LOCAL, 0);
        tcode3[4] = rnia_u(JO_STORE_LOCAL, 1);
        tcode3[5] = rnia_u(JO_LOAD_LOCAL, 1);
        tcode3[6] = rnia_u(JO_LOAD_LOCAL, 0);
        tcode3[7] = rnia_u(JO_NEW_TUPLE, 2);
        tcode3[8] = rnia_u(JO_RET, 0);
        JValue ftry2 = rnia_fn(s, "dtry_miss", 0, 2, kz, 2, tcode3, 9);
        JValue out2 = rnia_run0(s, ftry2);
        CHECK_C(out2.tag == JV_TUPLE && j_tuple_len(s, out2) == 2);
        CHECK_C(j_tuple_get(s, out2, 1).tag == JV_BOOL &&
                j_tuple_get(s, out2, 1).as.b == false);
        rnia_expect_null(j_tuple_get(s, out2, 0));   /* deterministic */
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-05 / N-04: remove/contains channels, set semantics ---- */

static void test_p05_remove_contains(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue ka = rnia_strz(s, "k1");
    j_root_push(s, &ka);
    JValue kb = rnia_strz(s, "k2");
    j_root_push(s, &kb);
    JValue kc = rnia_strz(s, "k3");
    j_root_push(s, &kc);
    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    bool bflag = false;
    CHECK_C(j_dict_put(s, dict, ka, rnia_big_i64(s, 1), &bflag) == JR_OK);
    CHECK_C(j_dict_put(s, dict, kb, rnia_big_i64(s, 2), &bflag) == JR_OK);
    CHECK_C(j_dict_put(s, dict, kc, rnia_big_i64(s, 3), &bflag) == JR_OK);
    j_root_push(s, &dict);

    JValue k[4];
    k[0] = dict;
    k[1] = ka;
    k[2] = kb;
    k[3] = kc;

    /* REMOVE the middle key: dense order of the rest is preserved. */
    uint32_t rcode[4];
    rcode[0] = rnia_u(JO_LOAD_CONST, 0);
    rcode[1] = rnia_u(JO_LOAD_CONST, 2);         /* k2 */
    rcode[2] = rnia_u(JO_DICT_REMOVE, 0);
    rcode[3] = rnia_u(JO_RET, 0);
    JValue frem = rnia_fn(s, "drem", 0, 0, k, 4, rcode, 4);
    rnia_expect_null(rnia_run0(s, frem));
    CHECK_C(j_dict_len(s, dict) == 2);
    JValue keys = j_dict_keys(s, dict);
    CHECK_C(j_array_len(s, keys) == 2);
    rnia_expect_same(j_array_get(s, keys, 0), ka);
    rnia_expect_same(j_array_get(s, keys, 1), kc);

    /* REMOVE miss -> NOT_FOUND (zero side effects). */
    JValue kmiss[2];
    kmiss[0] = dict;
    kmiss[1] = rnia_strz(s, "nope");
    uint32_t rmcode[3];
    rmcode[0] = rnia_u(JO_LOAD_CONST, 0);
    rmcode[1] = rnia_u(JO_LOAD_CONST, 1);
    rmcode[2] = rnia_u(JO_DICT_REMOVE, 0);
    JValue frem2 = rnia_fn(s, "drem2", 0, 0, kmiss, 2, rmcode, 3);
    rnia_run_err(s, frem2, NULL, 0, JR_ERR_NOT_FOUND);
    CHECK_C(j_dict_len(s, dict) == 2);
    rnia_vm_idle(s);

    /* CONTAINS hit/miss in-band. */
    uint32_t ccode[4];
    ccode[0] = rnia_u(JO_LOAD_CONST, 0);
    ccode[1] = rnia_u(JO_LOAD_CONST, 1);
    ccode[2] = rnia_u(JO_DICT_CONTAINS, 0);
    ccode[3] = rnia_u(JO_RET, 0);
    JValue fcon = rnia_fn(s, "dcon", 0, 0, k, 4, ccode, 4);
    rnia_expect_bool(rnia_run0(s, fcon), true);
    JValue fcon2 = rnia_fn(s, "dcon2", 0, 0, kmiss, 2, ccode, 4);
    rnia_expect_bool(rnia_run0(s, fcon2), false);

    /* DICT_GET miss -> NOT_FOUND. */
    uint32_t gcode[3];
    gcode[0] = rnia_u(JO_LOAD_CONST, 0);
    gcode[1] = rnia_u(JO_LOAD_CONST, 1);
    gcode[2] = rnia_u(JO_DICT_GET, 0);
    JValue fgm = rnia_fn(s, "dgm", 0, 0, kmiss, 2, gcode, 3);
    rnia_run_err(s, fgm, NULL, 0, JR_ERR_NOT_FOUND);

    /* Set: ADD duplicate ignored, REMOVE miss NOT_FOUND, CONTAINS, ITEMS
     * snapshot isolation. */
    JValue setv = j_set_new(s);
    j_root_push(s, &setv);
    uint32_t sacode[4];
    sacode[0] = rnia_u(JO_LOAD_CONST, 0);
    sacode[1] = rnia_u(JO_LOAD_CONST, 1);
    sacode[2] = rnia_u(JO_SET_ADD, 0);
    sacode[3] = rnia_u(JO_RET, 0);
    JValue ks[2];
    ks[0] = setv;
    ks[1] = ka;
    JValue fsa = rnia_fn(s, "sadd", 0, 0, ks, 2, sacode, 4);
    rnia_run0(s, fsa);
    rnia_run0(s, fsa);                           /* duplicate ignored */
    CHECK_C(j_set_len(s, setv) == 1);

    uint32_t srcode[3];
    srcode[0] = rnia_u(JO_LOAD_CONST, 0);
    srcode[1] = rnia_u(JO_LOAD_CONST, 1);
    srcode[2] = rnia_u(JO_SET_REMOVE, 0);
    /* Two pools: the const array is snapshotted at fn creation. */
    JValue ks_miss[2];
    ks_miss[0] = setv;
    ks_miss[1] = kb;                             /* kb is not in the set */
    JValue fsr = rnia_fn(s, "srem_miss", 0, 0, ks_miss, 2, srcode, 3);
    rnia_run_err(s, fsr, NULL, 0, JR_ERR_NOT_FOUND);
    JValue ks_hit[2];
    ks_hit[0] = setv;
    ks_hit[1] = ka;
    JValue fsr2 = rnia_fn(s, "srem_hit", 0, 0, ks_hit, 2, srcode, 3);
    rnia_run0(s, fsr2);                          /* remove the element */
    CHECK_C(j_set_len(s, setv) == 0);
    rnia_run0(s, fsa);                           /* put it back */

    uint32_t sccode[4];
    sccode[0] = rnia_u(JO_LOAD_CONST, 0);
    sccode[1] = rnia_u(JO_LOAD_CONST, 1);
    sccode[2] = rnia_u(JO_SET_CONTAINS, 0);
    sccode[3] = rnia_u(JO_RET, 0);
    JValue fsc = rnia_fn(s, "scon", 0, 0, ks, 2, sccode, 4);
    rnia_expect_bool(rnia_run0(s, fsc), true);
    ks[1] = kb;
    JValue fsc2 = rnia_fn(s, "scon2", 0, 0, ks, 2, sccode, 4);
    rnia_expect_bool(rnia_run0(s, fsc2), false);

    uint32_t sicode[3];
    sicode[0] = rnia_u(JO_LOAD_CONST, 0);
    sicode[1] = rnia_u(JO_SET_ITEMS, 0);
    sicode[2] = rnia_u(JO_RET, 0);
    ks[1] = ka;
    JValue fsi = rnia_fn(s, "sitems", 0, 0, ks, 2, sicode, 3);
    JValue items = rnia_run0(s, fsi);
    j_root_push(s, &items);
    CHECK_C(j_array_len(s, items) == 1);
    rnia_expect_same(j_array_get(s, items, 0), ka);
    CHECK_C(j_set_add(s, setv, kb, &bflag) == JR_OK);
    CHECK_C(j_array_len(s, items) == 1);         /* snapshot isolation */

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-06: LEN over the five tags, SEQ_CONTAINS via VALUE_EQ ---- */

static void test_p06_len_seq_contains(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* LEN of the five acceptable tags (string length is byte length). */
    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    j_array_push(s, arr, rnia_big_i64(s, 1));
    JValue items[2];
    items[0] = rnia_big_i64(s, 1);
    items[1] = j_value_bool(true);
    JValue tup = j_tuple_new(s, items, 2);
    j_root_push(s, &tup);
    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    JValue setv = j_set_new(s);
    j_root_push(s, &setv);
    JValue strv = rnia_str(s, "a\0b!", 5);
    JValue five[5];
    five[0] = arr;
    five[1] = tup;
    five[2] = dict;
    five[3] = setv;
    five[4] = strv;
    j_root_push(s, &arr);
    j_root_push(s, &tup);
    j_root_push(s, &dict);
    j_root_push(s, &setv);
    j_root_push(s, &strv);
    int64_t lens[5] = {1, 2, 0, 0, 5};
    uint32_t lcode[3];
    lcode[0] = rnia_u(JO_LOAD_CONST, 0);
    lcode[1] = rnia_u(JO_LEN, 0);
    lcode[2] = rnia_u(JO_RET, 0);
    for (int i = 0; i < 5; ++i) {
        JValue one[1];
        one[0] = five[i];
        char name[16];
        (void)snprintf(name, sizeof name, "len%d", i);
        JValue fl = rnia_fn(s, name, 0, 0, one, 1, lcode, 3);
        rnia_expect_big_i64(s, rnia_run0(s, fl), lens[i]);
    }

    /* SEQ_CONTAINS uses the deep VALUE_EQ channel: a structurally equal
     * nested container element is found even though it is a distinct
     * object; a tuple needle inside an array is not (cross tag). */
    JValue needle = j_array_new(s);
    j_root_push(s, &needle);
    j_array_push(s, needle, rnia_big_i64(s, 2));
    j_array_push(s, needle, rnia_big_i64(s, 3));
    JValue needle2 = j_array_new(s);
    j_root_push(s, &needle2);
    j_array_push(s, needle2, rnia_big_i64(s, 2));
    j_array_push(s, needle2, rnia_big_i64(s, 3));
    JValue seq = j_array_new(s);
    j_root_push(s, &seq);
    j_array_push(s, seq, rnia_big_i64(s, 1));
    j_array_push(s, seq, needle);
    j_array_push(s, seq, rnia_strz(s, "x"));
    j_root_push(s, &seq);
    j_root_push(s, &needle);
    j_root_push(s, &needle2);

    JValue kq[2];
    kq[0] = seq;
    kq[1] = needle2;
    uint32_t qcode[4];
    qcode[0] = rnia_u(JO_LOAD_CONST, 0);
    qcode[1] = rnia_u(JO_LOAD_CONST, 1);
    qcode[2] = rnia_u(JO_SEQ_CONTAINS, 0);
    qcode[3] = rnia_u(JO_RET, 0);
    JValue fq = rnia_fn(s, "seqhit", 0, 0, kq, 2, qcode, 4);
    rnia_expect_bool(rnia_run0(s, fq), true);    /* deep eq hit */

    JValue tup_needle_items[2];
    tup_needle_items[0] = rnia_big_i64(s, 2);
    tup_needle_items[1] = rnia_big_i64(s, 3);
    JValue tup_needle = j_tuple_new(s, tup_needle_items, 2);
    kq[1] = tup_needle;
    JValue fq2 = rnia_fn(s, "seqmiss", 0, 0, kq, 2, qcode, 4);
    rnia_expect_bool(rnia_run0(s, fq2), false);  /* array != tuple */

    /* Empty sequence -> false. */
    JValue empty = j_array_new(s);
    j_root_push(s, &empty);
    kq[0] = empty;
    kq[1] = rnia_big_i64(s, 1);
    JValue fq3 = rnia_fn(s, "seqempty", 0, 0, kq, 2, qcode, 4);
    rnia_expect_bool(rnia_run0(s, fq3), false);

    /* Tuple sequence; NaN element never matches itself (VALUE_EQ rule). */
    JValue nan_seq_items[1];
    volatile double vf = 1.0;
    JValue nan_v = j_value_float((vf - vf) / (vf - vf));
    nan_seq_items[0] = nan_v;
    JValue nan_seq = j_tuple_new(s, nan_seq_items, 1);
    kq[0] = nan_seq;
    kq[1] = nan_v;
    JValue fq4 = rnia_fn(s, "seqnan", 0, 0, kq, 2, qcode, 4);
    rnia_expect_bool(rnia_run0(s, fq4), false);

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-07: STR_CONCAT bytes, embedded NUL, chaining, LEN ---- */

static void test_p07_str_concat(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue a = rnia_str(s, "ab\0z", 4);
    j_root_push(s, &a);
    JValue b = rnia_strz(s, "cd");
    j_root_push(s, &b);

    /* (a + b) + c chain; the result is a fresh immutable string that keeps
     * the embedded NUL byte. */
    JValue k[3];
    k[0] = a;
    k[1] = b;
    k[2] = rnia_strz(s, "!");
    j_root_push(s, &k[2]);

    uint32_t code[6];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_LOAD_CONST, 1);
    code[2] = rnia_u(JO_STR_CONCAT, 0);
    code[3] = rnia_u(JO_LOAD_CONST, 2);
    code[4] = rnia_u(JO_STR_CONCAT, 0);
    code[5] = rnia_u(JO_RET, 0);
    JValue fn = rnia_fn(s, "cat3", 0, 0, k, 3, code, 6);
    JValue out = rnia_run0(s, fn);
    CHECK_C(out.tag == JV_STRING);
    CHECK_C(j_string_len(s, out) == 7);
    CHECK_C(memcmp(j_string_data(s, out), "ab\0zcd!", 7) == 0);
    CHECK_C(out.as.ptr != a.as.ptr && out.as.ptr != b.as.ptr);

    /* LEN(STRING) counts bytes (4 for "ab\0z"). */
    uint32_t lcode[3];
    lcode[0] = rnia_u(JO_LOAD_CONST, 0);
    lcode[1] = rnia_u(JO_LEN, 0);
    lcode[2] = rnia_u(JO_RET, 0);
    JValue fl = rnia_fn(s, "slen", 0, 0, k, 3, lcode, 3);
    rnia_expect_big_i64(s, rnia_run0(s, fl), 4);

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-08: VALUE_EQ matrix (deep structural equality) ---- */

static JValue rnia_veq_prog(JState* s, const char* name, JValue a, JValue b) {
    JValue k[2];
    k[0] = a;
    k[1] = b;
    uint32_t code[4];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_LOAD_CONST, 1);
    code[2] = rnia_u(JO_VALUE_EQ, 0);
    code[3] = rnia_u(JO_RET, 0);
    return rnia_fn(s, name, 0, 0, k, 2, code, 4);
}

static void test_p08_value_eq(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    volatile double vf = 1.0;
    double nan_v = (vf - vf) / (vf - vf);
    JValue pos0 = j_value_float(0.0);
    JValue neg0 = j_value_float(-0.0);

    /* Scalars. */
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "ve1", j_value_null(),
                                                j_value_null())), true);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "ve2", j_value_null(),
                                                j_value_bool(false))),
                     false);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "ve3",
                                                j_value_bool(true),
                                                j_value_bool(true))), true);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "ve4",
                                                j_value_bool(true),
                                                j_value_bool(false))),
                     false);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "ve5",
                                                j_value_float(1.5),
                                                j_value_float(1.5))), true);
    {
        /* Fresh GC handles are materialized and rooted pairwise before the
         * program is built (the second allocation could sweep the first). */
        JValue b5a = rnia_big_i64(s, 5);
        j_root_push(s, &b5a);
        JValue b5b = rnia_big_i64(s, 5);
        j_root_push(s, &b5b);
        JValue b6 = rnia_big_i64(s, 6);
        j_root_push(s, &b6);
        JValue ab1 = rnia_strz(s, "ab");
        j_root_push(s, &ab1);
        JValue ab2 = rnia_strz(s, "ab");
        j_root_push(s, &ab2);
        JValue abc = rnia_strz(s, "abc");
        j_root_push(s, &abc);
        rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "ve6", b5a, b5b)),
                         true);
        rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "ve7", b5a, b6)),
                         false);
        rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "ve8", ab1, ab2)),
                         true);
        rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "ve9", ab1, abc)),
                         false);
        j_root_restore(s, mark);
        mark = j_root_mark(s);
    }
    /* NaN never equals NaN; +0 == -0 (normalized bit compare). */
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vn1",
                                                j_value_float(nan_v),
                                                j_value_float(nan_v))),
                     false);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vn2", pos0, neg0)),
                     true);
    /* BIGINT/FLOAT is the numeric cross-tag exception (oracle value_equal):
     * bigint 1 equals float 1.0 in both directions. Non-numeric cross-tag
     * pairs stay false (covered by vx2/vx3 below). */
    {
        JValue one = rnia_big_i64(s, 1);
        j_root_push(s, &one);
        rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vx1", one,
                                                    j_value_float(1.0))),
                         true);
        rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vx1r",
                                                    j_value_float(1.0),
                                                    one)),
                         true);
    }

    /* Arrays/tuples: element-wise, identity of distinct equal structures. */
    JValue a_items[2];
    a_items[0] = rnia_big_i64(s, 1);
    j_root_push(s, &a_items[0]);
    a_items[1] = rnia_strz(s, "q");
    j_root_push(s, &a_items[1]);
    JValue a1 = j_tuple_new(s, a_items, 2);
    j_root_push(s, &a1);
    JValue a2 = j_tuple_new(s, a_items, 2);
    j_root_push(s, &a2);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vt1", a1, a1)), true);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vt2", a1, a2)), true);
    a_items[1] = rnia_strz(s, "r");
    j_root_push(s, &a_items[1]);
    JValue a3 = j_tuple_new(s, a_items, 2);
    j_root_push(s, &a3);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vt3", a1, a3)), false);

    JValue arr1 = j_array_new(s);
    j_root_push(s, &arr1);
    j_array_push(s, arr1, rnia_big_i64(s, 1));
    JValue nest1 = j_array_new(s);
    j_root_push(s, &nest1);
    j_array_push(s, nest1, rnia_big_i64(s, 2));
    j_array_push(s, nest1, j_array_new(s));
    j_array_push(s, arr1, nest1);
    JValue arr2 = j_array_new(s);
    j_root_push(s, &arr2);
    j_array_push(s, arr2, rnia_big_i64(s, 1));
    JValue nest2 = j_array_new(s);
    j_root_push(s, &nest2);
    j_array_push(s, nest2, rnia_big_i64(s, 2));
    j_array_push(s, nest2, j_array_new(s));
    j_array_push(s, arr2, nest2);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "va1", arr1, arr2)),
                     true);                       /* deep nested */
    j_array_push(s, nest2, rnia_big_i64(s, 9));
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "va2", arr1, arr2)),
                     false);                      /* len differs */

    /* Dicts: insertion order irrelevant; key sets and values compared. */
    JValue d1 = j_dict_new(s);
    j_root_push(s, &d1);
    JValue d2 = j_dict_new(s);
    j_root_push(s, &d2);
    bool flag = false;
    JValue dk1 = rnia_strz(s, "k1");
    j_root_push(s, &dk1);
    JValue dk2 = rnia_strz(s, "k2");
    j_root_push(s, &dk2);
    CHECK_C(j_dict_put(s, d1, dk1, rnia_big_i64(s, 1), &flag) == JR_OK);
    CHECK_C(j_dict_put(s, d1, dk2, rnia_big_i64(s, 2), &flag) == JR_OK);
    CHECK_C(j_dict_put(s, d2, dk2, rnia_big_i64(s, 2), &flag) == JR_OK);
    CHECK_C(j_dict_put(s, d2, dk1, rnia_big_i64(s, 1), &flag) == JR_OK);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vd1", d1, d2)), true);
    CHECK_C(j_dict_remove(s, d2, dk2, &flag) == JR_OK);
    CHECK_C(j_dict_put(s, d2, dk2, rnia_big_i64(s, 3), &flag) == JR_OK);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vd2", d1, d2)),
                     false);                      /* value differs */
    CHECK_C(j_dict_remove(s, d2, dk2, &flag) == JR_OK);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vd3", d1, d2)),
                     false);                      /* len differs */

    /* Sets: element sets compared (order irrelevant). */
    JValue s1 = j_set_new(s);
    j_root_push(s, &s1);
    JValue s2 = j_set_new(s);
    j_root_push(s, &s2);
    CHECK_C(j_set_add(s, s1, dk1, &flag) == JR_OK);
    CHECK_C(j_set_add(s, s1, dk2, &flag) == JR_OK);
    CHECK_C(j_set_add(s, s2, dk2, &flag) == JR_OK);
    CHECK_C(j_set_add(s, s2, dk1, &flag) == JR_OK);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vs1", s1, s2)), true);
    CHECK_C(j_set_add(s, s2, rnia_strz(s, "z"), &flag) == JR_OK);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vs2", s1, s2)), false);

    /* Identity branch: objects/functions by pointer, not structure. */
    JValue cls = rnia_class(s, "VEqCls", j_value_null(), NULL, 0);
    j_root_push(s, &cls);
    JValue o1 = j_object_new(s, cls);
    j_root_push(s, &o1);
    JValue o2 = j_object_new(s, cls);
    j_root_push(s, &o2);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vo1", o1, o1)), true);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vo2", o1, o2)), false);
    JValue nf1 = rnia_native(s, "veqf", 0, rnia_veq_null_cb);
    j_root_push(s, &nf1);
    JValue nf2 = rnia_native(s, "veqf", 0, rnia_veq_null_cb);
    j_root_push(s, &nf2);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vf1", nf1, nf1)), true);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vf2", nf1, nf2)),
                     false);
    /* Cross-kind containers vs objects: false. */
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vx2", arr1, o1)),
                     false);
    rnia_expect_bool(rnia_run0(s, rnia_veq_prog(s, "vx3", j_value_null(),
                                                arr1)),
                     false);

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-01: type errors -> BAD_TAG with last_error location ---- */

static void test_n01_bad_tags(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue cls = rnia_class(s, "TagCls", j_value_null(), NULL, 0);
    j_root_push(s, &cls);
    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    JValue tup_items[1];
    tup_items[0] = rnia_big_i64(s, 9);
    JValue tup = j_tuple_new(s, tup_items, 1);
    j_root_push(s, &dict);
    j_root_push(s, &tup);

    struct {
        const char* name;
        JValue k[4];
        size_t nconst;
        uint32_t code[7];
        size_t clen;
        size_t bad_ip;
        uint32_t line;
    } cases[6];
    size_t n = 0;

    /* PUSH to a float: [float][v] PUSH. */
    {
        JValue k[2];
        k[0] = j_value_float(1.5);
        k[1] = rnia_big_i64(s, 7);
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_ARRAY_PUSH, 0);
        code[3] = rnia_u(JO_RET, 0);
        cases[n].name = "pushfloat";
        cases[n].k[0] = k[0];
        cases[n].k[1] = k[1];
        cases[n].nconst = 2;
        memcpy(cases[n].code, code, sizeof code);
        cases[n].clen = 4;
        cases[n].bad_ip = 2;
        cases[n].line = 100 + (uint32_t)n;
        n++;
    }
    /* ARRAY_GET on a dict. */
    {
        JValue k[2];
        k[0] = dict;
        k[1] = rnia_big_i64(s, 0);
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_ARRAY_GET, 0);
        code[3] = rnia_u(JO_RET, 0);
        cases[n].name = "getdict";
        cases[n].k[0] = k[0];
        cases[n].k[1] = k[1];
        cases[n].nconst = 2;
        memcpy(cases[n].code, code, sizeof code);
        cases[n].clen = 4;
        cases[n].bad_ip = 2;
        cases[n].line = 100 + (uint32_t)n;
        n++;
    }
    /* LEN on an object instance. */
    {
        JValue obj = j_object_new(s, cls);
        uint32_t code[3];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LEN, 0);
        code[2] = rnia_u(JO_RET, 0);
        cases[n].name = "lenobj";
        cases[n].k[0] = obj;
        cases[n].nconst = 1;
        memcpy(cases[n].code, code, sizeof code);
        cases[n].clen = 3;
        cases[n].bad_ip = 1;
        cases[n].line = 100 + (uint32_t)n;
        n++;
    }
    /* SEQ_CONTAINS on a dict. */
    {
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_SEQ_CONTAINS, 0);
        code[3] = rnia_u(JO_RET, 0);
        cases[n].name = "seqdict";
        cases[n].k[0] = dict;
        cases[n].k[1] = rnia_big_i64(s, 1);
        cases[n].nconst = 2;
        memcpy(cases[n].code, code, sizeof code);
        cases[n].clen = 4;
        cases[n].bad_ip = 2;
        cases[n].line = 100 + (uint32_t)n;
        n++;
    }
    /* STR_CONCAT with a non-string pair. */
    {
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_STR_CONCAT, 0);
        code[3] = rnia_u(JO_RET, 0);
        cases[n].name = "catfloat";
        cases[n].k[0] = j_value_float(2.5);
        cases[n].k[1] = rnia_strz(s, "s");
        cases[n].nconst = 2;
        memcpy(cases[n].code, code, sizeof code);
        cases[n].clen = 4;
        cases[n].bad_ip = 2;
        cases[n].line = 100 + (uint32_t)n;
        n++;
    }
    /* TUPLE_GET with a non-BIGINT index (frozen order: tag first). */
    {
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(JO_TUPLE_GET, 0);
        code[3] = rnia_u(JO_RET, 0);
        cases[n].name = "tupfloat";
        cases[n].k[0] = tup;
        cases[n].k[1] = j_value_float(0.0);
        cases[n].nconst = 2;
        memcpy(cases[n].code, code, sizeof code);
        cases[n].clen = 4;
        cases[n].bad_ip = 2;
        cases[n].line = 100 + (uint32_t)n;
        n++;
    }

    for (size_t i = 0; i < n; ++i) {
        uint32_t lines[7];
        for (size_t u = 0; u < cases[i].clen; ++u) {
            lines[u] = cases[i].line + (uint32_t)u;
        }
        JValue fn = rnia_fn(s, cases[i].name, 0, 0, cases[i].k,
                            cases[i].nconst, cases[i].code, cases[i].clen);
        j_vm_function_set_line_table(s, fn, lines);
        JVmErrorInfo err =
            rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        CHECK_C(err.fn.as.ptr == fn.as.ptr);
        CHECK_C(err.ip == cases[i].bad_ip);
        CHECK_C(err.line == cases[i].line + cases[i].bad_ip);
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-03: unhashable channels with zero side effects ---- */

static void test_n03_unhashable(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue dict = j_dict_new(s);
    j_root_push(s, &dict);
    JValue setv = j_set_new(s);
    j_root_push(s, &setv);
    bool flag = false;
    {
        JValue ka = rnia_strz(s, "a");
        j_root_push(s, &ka);
        CHECK_C(j_dict_put(s, dict, ka, rnia_big_i64(s, 1),
                           &flag) == JR_OK);
        CHECK_C(j_set_add(s, setv, ka, &flag) == JR_OK);
    }

    JValue bad_container = j_array_new(s);       /* unhashable key */
    j_root_push(s, &bad_container);
    volatile double vf = 1.0;
    JValue nan_key = j_value_float((vf - vf) / (vf - vf));
    j_root_push(s, &nan_key);

    struct {
        const char* name;
        JOp op;
        JValue key;
    } chans[8] = {
        {"uh_put_arr", JO_DICT_PUT, bad_container},
        {"uh_put_nan", JO_DICT_PUT, nan_key},
        {"uh_get_arr", JO_DICT_GET, bad_container},
        {"uh_try_arr", JO_DICT_TRY_GET, bad_container},
        {"uh_rem_arr", JO_DICT_REMOVE, bad_container},
        {"uh_con_arr", JO_DICT_CONTAINS, bad_container},
        {"uh_sadd_arr", JO_SET_ADD, bad_container},
        {"uh_srem_nan", JO_SET_REMOVE, nan_key},
    };

    for (size_t i = 0; i < 8; ++i) {
        JValue k[2];
        k[0] = chans[i].op == JO_SET_ADD || chans[i].op == JO_SET_REMOVE
                   ? setv
                   : dict;
        k[1] = chans[i].key;
        uint32_t code[5];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_LOAD_CONST, 1);
        code[2] = rnia_u(chans[i].op, 0);
        code[3] = rnia_u(JO_RET, 0);
        /* PUT/TRY_GET need a value operand: insert LOAD_CONST before the
         * op unit and shift the rest. */
        uint32_t rcode[6];
        uint32_t* use = code;
        size_t clen = 4;
        if (chans[i].op == JO_DICT_PUT) {
            rcode[0] = code[0];
            rcode[1] = code[1];
            rcode[2] = rnia_u(JO_LOAD_CONST, 0); /* value = key itself */
            rcode[3] = rnia_u(JO_DICT_PUT, 0);
            rcode[4] = code[3];
            use = rcode;
            clen = 5;
        }
        JValue fn = rnia_fn(s, chans[i].name, 0, 0, k, 2, use, clen);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_UNHASHABLE);
        CHECK_C(err.fn.as.ptr == fn.as.ptr);
        /* Zero side effects: container lens unchanged, VM fully unwound. */
        CHECK_C(j_dict_len(s, dict) == 1);
        CHECK_C(j_set_len(s, setv) == 1);
        rnia_vm_idle(s);
    }

    /* JV_INT is the enabled immediate int representation since the SI
     * contract: it is hashable, equal to the same-value BigInt, and the
     * container/NaN channels above cover the remaining unhashable family
     * observable from C. */

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-05: NEW_TUPLE underflow, VALUE_EQ depth, residue ---- */

static void test_n05_underflow_depth(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* NEW_TUPLE 3 with one operand -> VM_STACK_OVERFLOW (whole-pop check
     * before any pop; contract 2.2). */
    {
        JValue k[1];
        k[0] = rnia_big_i64(s, 1);
        uint32_t code[4];
        code[0] = rnia_u(JO_LOAD_CONST, 0);
        code[1] = rnia_u(JO_NEW_TUPLE, 3);
        code[2] = rnia_u(JO_RET, 0);
        JValue fn = rnia_fn(s, "tupunder", 0, 0, k, 1, code, 3);
        JVmErrorInfo err =
            rnia_run_err(s, fn, NULL, 0, JR_ERR_VM_STACK_OVERFLOW);
        CHECK_C(err.ip == 1);
        rnia_vm_idle(s);
    }

    /* VALUE_EQ on a self-referential array -> RANGE (frozen limit, not
     * undefined behavior). */
    {
        JValue cyc = j_array_new(s);
        j_array_push(s, cyc, cyc);
        j_root_push(s, &cyc);
        JValue fn = rnia_veq_prog(s, "veself", cyc, cyc);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_RANGE);
        CHECK_C(err.ip == 2);
        rnia_vm_idle(s);
    }

    /* Two distinct 300-deep chains: structurally equal but over the
     * J_VALUE_EQ_MAX_DEPTH ceiling -> RANGE. */
    {
        size_t bmark = j_root_mark(s);
        JValue leaf = rnia_big_i64(s, 7);
        JValue cur = leaf;
        JValue tmp = j_value_null();
        JValue deep_a;
        JValue deep_b;
        j_root_push(s, &cur);
        j_root_push(s, &tmp);
        for (int i = 0; i < 300; ++i) {
            tmp = j_array_new(s);
            j_array_push(s, tmp, cur);
            cur = tmp;
        }
        deep_a = cur;
        j_root_push(s, &deep_a);                 /* keep chain A alive */
        cur = leaf;                              /* twin chain from scratch */
        for (int i = 0; i < 300; ++i) {
            tmp = j_array_new(s);
            j_array_push(s, tmp, cur);
            cur = tmp;
        }
        deep_b = cur;
        j_root_push(s, &deep_b);
        {
            JValue fn = rnia_veq_prog(s, "vedeep", deep_a, deep_b);
            rnia_run_err(s, fn, NULL, 0, JR_ERR_RANGE);
        }
        j_root_restore(s, bmark);
    }

    /* Residue: after a failed run the VM is fully unwound and a following
     * run on the same state behaves normally (operand area reset). */
    {
        size_t bmark = j_root_mark(s);
        JValue d = j_dict_new(s);
        j_root_push(s, &d);
        JValue k[2];
        k[0] = d;
        k[1] = j_array_new(s);                   /* unhashable key */
        j_root_push(s, &k[1]);
        uint32_t bad[4];
        bad[0] = rnia_u(JO_LOAD_CONST, 0);
        bad[1] = rnia_u(JO_LOAD_CONST, 1);
        bad[2] = rnia_u(JO_LOAD_CONST, 1);       /* value operand */
        bad[3] = rnia_u(JO_DICT_PUT, 0);
        {
            JValue fbad = rnia_fn(s, "residue_bad", 0, 0, k, 2, bad, 4);
            rnia_run_err(s, fbad, NULL, 0, JR_ERR_UNHASHABLE);
        }
        uint32_t good[3];
        good[0] = rnia_u(JO_LOAD_CONST, 0);
        good[1] = rnia_u(JO_RET, 0);
        JValue k2[1];
        k2[0] = rnia_big_i64(s, 42);
        j_root_push(s, &k2[0]);
        {
            JValue fgood = rnia_fn(s, "residue_ok", 0, 0, k2, 1, good, 2);
            rnia_expect_big_i64(s, rnia_run0(s, fgood), 42);
        }
        rnia_vm_idle(s);
        j_root_restore(s, bmark);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-04: NOT_FOUND channels; TRY_GET/CONTAINS stay in band ---- */

static void test_n04_not_found(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue dict = j_dict_new(s);
    JValue setv = j_set_new(s);
    bool flag = false;
    CHECK_C(j_dict_put(s, dict, rnia_strz(s, "a"), rnia_big_i64(s, 1),
                       &flag) == JR_OK);
    CHECK_C(j_set_add(s, setv, rnia_strz(s, "a"), &flag) == JR_OK);
    j_root_push(s, &dict);
    j_root_push(s, &setv);

    JValue miss = rnia_strz(s, "missing");
    JValue kd[2];
    kd[0] = dict;
    kd[1] = miss;
    JValue ks[2];
    ks[0] = setv;
    ks[1] = miss;

    uint32_t dcode[3];
    dcode[0] = rnia_u(JO_LOAD_CONST, 0);
    dcode[1] = rnia_u(JO_LOAD_CONST, 1);
    dcode[2] = rnia_u(JO_DICT_GET, 0);
    JValue fdg = rnia_fn(s, "nf_dget", 0, 0, kd, 2, dcode, 3);
    rnia_run_err(s, fdg, NULL, 0, JR_ERR_NOT_FOUND);
    CHECK_C(j_dict_len(s, dict) == 1);

    dcode[2] = rnia_u(JO_DICT_REMOVE, 0);
    JValue fdr = rnia_fn(s, "nf_drem", 0, 0, kd, 2, dcode, 3);
    rnia_run_err(s, fdr, NULL, 0, JR_ERR_NOT_FOUND);
    CHECK_C(j_dict_len(s, dict) == 1);

    uint32_t scode[3];
    scode[0] = rnia_u(JO_LOAD_CONST, 0);
    scode[1] = rnia_u(JO_LOAD_CONST, 1);
    scode[2] = rnia_u(JO_SET_REMOVE, 0);
    JValue fsr = rnia_fn(s, "nf_srem", 0, 0, ks, 2, scode, 3);
    rnia_run_err(s, fsr, NULL, 0, JR_ERR_NOT_FOUND);
    CHECK_C(j_set_len(s, setv) == 1);

    /* The in-band channels return values instead of raising. */
    uint32_t tcode[4];
    tcode[0] = rnia_u(JO_LOAD_CONST, 0);
    tcode[1] = rnia_u(JO_LOAD_CONST, 1);
    tcode[2] = rnia_u(JO_DICT_TRY_GET, 0);
    tcode[3] = rnia_u(JO_RET, 0);
    JValue fty = rnia_fn(s, "nf_try", 0, 0, kd, 2, tcode, 4);
    rnia_expect_bool(rnia_run0(s, fty), false);  /* f on top: false */

    tcode[2] = rnia_u(JO_DICT_CONTAINS, 0);
    JValue fdc = rnia_fn(s, "nf_dcon", 0, 0, kd, 2, tcode, 4);
    rnia_expect_bool(rnia_run0(s, fdc), false);
    tcode[2] = rnia_u(JO_SET_CONTAINS, 0);
    JValue fsc2 = rnia_fn(s, "nf_scon", 0, 0, ks, 2, tcode, 4);
    rnia_expect_bool(rnia_run0(s, fsc2), false);

    rnia_state_free(s, mark);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("rnia containers: p01_array_lifo\n"); test_p01_array_lifo();
    printf("rnia containers: p02_get_set\n"); test_p02_get_set();
    printf("rnia containers: p03_new_tuple\n"); test_p03_new_tuple();
    printf("rnia containers: p04_dict\n"); test_p04_dict();
    printf("rnia containers: p05_remove_contains\n");
    test_p05_remove_contains();
    printf("rnia containers: p06_len_seq_contains\n");
    test_p06_len_seq_contains();
    printf("rnia containers: p07_str_concat\n"); test_p07_str_concat();
    printf("rnia containers: p08_value_eq\n"); test_p08_value_eq();
    printf("rnia containers: n01_bad_tags\n"); test_n01_bad_tags();
    printf("rnia containers: n03_unhashable\n"); test_n03_unhashable();
    printf("rnia containers: n04_not_found\n"); test_n04_not_found();
    printf("rnia containers: n05_underflow_depth\n");
    test_n05_underflow_depth();
    return rnia_report("test_rnia_containers");
}
