/* Independent verification: RN-I-B format units (header/trailer layout,
 * per-tag record encoding, FNV-1a checksum, minimal empty module).
 *
 * Contract: docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md sections 2/3/4
 * and matrix rows RN-I-B-P-01..04. The .jbc byte layout is the frozen
 * contract itself, so byte-level inspection here verifies the public
 * format, not implementation internals. */
#include "rnib_check.h"
#include "runtime_internal.h"

/* A minimal empty module: name only, zero functions/globals. */
static JValue rnib_empty_module(JState* s, const char* name) {
    return j_vm_module_new(s, rnib_strz(s, name));
}

/* ---- RN-I-B-P-01: header/trailer byte layout ---- */

static void test_p01_header(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue mod = rnib_empty_module(s, "HdrMod");
    j_root_push(s, &mod);

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);

    CHECK_C(len >= 32 + 8);
    CHECK_C(memcmp(img, J_BC_MAGIC, 8) == 0);
    CHECK_C(rnib_rd_u32((const unsigned char*)img + 8) == 1u);
    CHECK_C(rnib_rd_u32((const unsigned char*)img + 12) == 1u); /* bit0 */
    CHECK_C(rnib_rd_u32((const unsigned char*)img + 24) == 0u);
    CHECK_C(rnib_rd_u32((const unsigned char*)img + 28) == 0u);

    /* Pool: [0] name string, [1] module record; root_index == 1. */
    RnibRec recs[8];
    size_t n = rnib_walk(img, len, recs, 8);
    CHECK_C(n == 2);
    CHECK_C(recs[0].tag == 0x04);
    CHECK_C(recs[1].tag == 0x09);
    CHECK_C(rnib_rd_u32((const unsigned char*)img + 16) == 2u);
    CHECK_C(rnib_rd_u32((const unsigned char*)img + 20) == 1u);
    {
        const unsigned char* body = (const unsigned char*)img + recs[1].body_off;
        CHECK_C(body[0] == 0x03);                        /* module subtype */
        CHECK_C(rnib_rd_u32(body + 1) == 0u);            /* name_ref = 0 */
        CHECK_C(rnib_rd_u32(body + 5) == 0u);            /* fn count */
        CHECK_C(rnib_rd_u32(body + 9) == 0u);            /* global count */
        CHECK_C(recs[1].body_len == 13);
    }
    /* Name string record: "HdrMod" (6 bytes). */
    CHECK_C(recs[0].body_len == 4 + 6);
    CHECK_C(rnib_rd_u32((const unsigned char*)img + recs[0].body_off) == 6u);
    CHECK_C(memcmp(img + recs[0].body_off + 4, "HdrMod", 6) == 0);

    /* Trailer: FNV-1a 64 over everything before the last 8 bytes. */
    CHECK_C(rnib_rd_u64((const unsigned char*)img + len - 8) ==
            rnib_fnv1a((const unsigned char*)img, len - 8));

    j_bc_free(img);
    rnib_state_free_checked(s, mark);
}

/* ---- RN-I-B-P-02: per-tag record encoding units ---- */

static void test_p02_tag_units(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* One function whose constant pool covers every serializable scalar
     * and one of each container; the module closes over all of them. */
    JValue mod = j_vm_module_new(s, rnib_strz(s, "Tags"));
    j_root_push(s, &mod);

    volatile double vf = 1.0;
    double nan_v = (vf - vf) / (vf - vf);
    JValue consts[16];
    size_t nc = 0;
    consts[nc++] = j_value_null();                                   /* null */
    consts[nc++] = j_value_bool(true);
    consts[nc++] = j_value_bool(false);
    consts[nc++] = j_value_float(1.5);
    consts[nc++] = j_value_float(0.0);
    consts[nc++] = j_value_float(-0.0);
    consts[nc++] = j_value_float(nan_v);
    consts[nc++] = rnib_big_i64(s, 0);                               /* 0 */
    consts[nc++] = rnib_big(s, "-1");
    consts[nc++] = rnib_big(s, "4294967296");                        /* 2^32 */
    consts[nc++] = rnib_str(s, "a\0b", 3);                           /* NUL */
    consts[nc++] = rnib_strz(s, "h\xc3\xa9llo");                     /* UTF-8 */
    JValue arr = j_array_new(s);
    j_array_push(s, arr, rnib_big_i64(s, 42));
    consts[nc++] = arr;
    JValue tup_items[2] = {rnib_big_i64(s, 1), rnib_strz(s, "t")};
    JValue tup = j_tuple_new(s, tup_items, 2);
    consts[nc++] = tup;
    JValue dict = j_dict_new(s);
    bool flag = false;
    CHECK_C(j_dict_put(s, dict, rnib_strz(s, "k"), rnib_big_i64(s, 9),
                       &flag) == JR_OK);
    consts[nc++] = dict;
    JValue setv = j_set_new(s);
    CHECK_C(j_set_add(s, setv, rnib_strz(s, "s"), &flag) == JR_OK);
    consts[nc++] = setv;

    /* Function: RET only; all interesting values live in its const pool. */
    uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
    JValue fn = rnib_fn_home(s, "sink", 0, 0, consts, nc, code, 1, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);

    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);

    RnibRec recs[64];
    size_t n = rnib_walk(img, len, recs, 64);
    CHECK_C(n >= 16 + 2);

    /* NULL: tag 0x00, body_len 0. */
    size_t r = (size_t)-1;
    for (size_t i = 0; i < n; ++i) {
        if (recs[i].tag == 0x00 && recs[i].body_len == 0) r = i;
    }
    CHECK_C(r != (size_t)-1);

    /* BOOL: two records, bodies exactly {1} and {0}. */
    {
        int saw1 = 0;
        int saw0 = 0;
        for (size_t i = 0; i < n; ++i) {
            if (recs[i].tag == 0x01 && recs[i].body_len == 1) {
                unsigned char b = (unsigned char)img[recs[i].body_off];
                if (b == 1) saw1 = 1;
                if (b == 0) saw0 = 1;
            }
        }
        CHECK_C(saw1 && saw0);
    }

    /* FLOAT: bit-exact records incl. NaN payload and +-0. */
    {
        int saw_nan = 0;
        int saw_pz = 0;
        int saw_nz = 0;
        int saw_15 = 0;
        for (size_t i = 0; i < n; ++i) {
            if (recs[i].tag != 0x02 || recs[i].body_len != 8) continue;
            uint64_t bits = rnib_rd_u64((const unsigned char*)img +
                                        recs[i].body_off);
            double d;
            memcpy(&d, &bits, sizeof d);
            if (d != d) saw_nan = 1;                          /* NaN */
            if (bits == UINT64_C(0x0000000000000000)) saw_pz = 1;
            if (bits == UINT64_C(0x8000000000000000)) saw_nz = 1;
            if (d == 1.5) saw_15 = 1;
        }
        CHECK_C(saw_nan && saw_pz && saw_nz && saw_15);
    }

    /* BIGINT: zero canonical form {sign 0, nlimbs 1, limb0 0}; negative
     * sign 1; multi-limb LE limbs. */
    {
        int saw_zero = 0;
        int saw_neg = 0;
        int saw_wide = 0;
        for (size_t i = 0; i < n; ++i) {
            if (recs[i].tag != 0x03) continue;
            const unsigned char* b = (const unsigned char*)img +
                                     recs[i].body_off;
            unsigned sign = b[0];
            uint32_t nlimbs = rnib_rd_u32(b + 1);
            if (sign == 0 && nlimbs == 1 && rnib_rd_u32(b + 5) == 0u &&
                recs[i].body_len == 9) {
                saw_zero = 1;
            }
            if (sign == 1) saw_neg = 1;
            if (nlimbs == 2) saw_wide = 1;
        }
        CHECK_C(saw_zero && saw_neg && saw_wide);
    }

    /* STRING: embedded NUL and multibyte UTF-8 preserved byte-exact. */
    {
        int saw_nul = 0;
        int saw_utf8 = 0;
        for (size_t i = 0; i < n; ++i) {
            if (recs[i].tag != 0x04) continue;
            uint32_t nb = rnib_rd_u32((const unsigned char*)img +
                                      recs[i].body_off);
            const char* d = img + recs[i].body_off + 4;
            if (nb == 3 && memcmp(d, "a\0b", 3) == 0) saw_nul = 1;
            if (nb == 6 && memcmp(d, "h\xc3\xa9llo", 6) == 0) saw_utf8 = 1;
        }
        CHECK_C(saw_nul && saw_utf8);
    }

    /* Containers: ARRAY len 1 with one ref; TUPLE len 2; DICT len 1 pair;
     * SET len 1 ref. */
    {
        int saw_arr = 0;
        int saw_tup = 0;
        int saw_dict = 0;
        int saw_set = 0;
        for (size_t i = 0; i < n; ++i) {
            uint32_t cnt;
            if (recs[i].tag == 0x05 &&
                (cnt = rnib_rd_u32((const unsigned char*)img +
                                   recs[i].body_off)) == 1) {
                saw_arr = 1;
            }
            if (recs[i].tag == 0x06 &&
                (cnt = rnib_rd_u32((const unsigned char*)img +
                                   recs[i].body_off)) == 2) {
                saw_tup = 1;
            }
            if (recs[i].tag == 0x07 &&
                (cnt = rnib_rd_u32((const unsigned char*)img +
                                   recs[i].body_off)) == 1) {
                saw_dict = 1;
            }
            if (recs[i].tag == 0x08 &&
                (cnt = rnib_rd_u32((const unsigned char*)img +
                                   recs[i].body_off)) == 1) {
                saw_set = 1;
            }
        }
        CHECK_C(saw_arr && saw_tup && saw_dict && saw_set);
    }

    /* FUNCTION record frame: tag 0x0A, name ref at body+0, arity/local 0,
     * flags, const count 14, code_len 1 == RET. */
    {
        size_t fi = (size_t)-1;
        for (size_t i = 0; i < n; ++i) {
            if (recs[i].tag == 0x0A) fi = i;
        }
        CHECK_C(fi != (size_t)-1);
        const unsigned char* b = (const unsigned char*)img +
                                 recs[fi].body_off;
        CHECK_C(rnib_rd_u32(b) < (uint32_t)n);           /* name ref */
        CHECK_C(rnib_rd_u32(b + 4) == 0u);               /* arity */
        CHECK_C(rnib_rd_u32(b + 8) == 0u);               /* local_count */
        CHECK_C(b[12] == 0u);                            /* flags */
        CHECK_C(rnib_rd_u32(b + 13) == (uint32_t)nc);    /* const count */
        CHECK_C(rnib_rd_u32(b + 17 + (size_t)nc * 4) == 1u); /* code_len */
        CHECK_C(rnib_rd_u32(b + 21 + (size_t)nc * 4) ==
                j_vm_encode_op(JO_RET, 0));
        CHECK_C(rnib_rd_u32(b + 25 + (size_t)nc * 4) == 0u); /* ex_count */
    }

    j_bc_free(img);
    rnib_state_free_checked(s, mark);
}

/* ---- RN-I-B-P-03: FNV-1a checksum reference + accepted forms ---- */

static void test_p03_checksum(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Four distinct fixed images; every trailer matches the reference. */
    JValue mods[4];
    mods[0] = rnib_empty_module(s, "C0");
    mods[1] = rnib_empty_module(s, "ChecksumProbe");
    mods[2] = j_vm_module_new(s, rnib_strz(s, "C2"));
    {
        JValue k[1] = {rnib_big_i64(s, 123456789)};
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue fn = rnib_fn_home(s, "f2", 0, 0, k, 1, code, 1, mods[2]);
        CHECK(j_vm_module_add_function(s, mods[2], fn) == JR_OK);
    }
    mods[3] = j_vm_module_new(s, rnib_strz(s, "C3"));
    {
        JValue g = rnib_strz(s, "gg");
        size_t slot = 999;
        j_vm_module_add_global(s, mods[3], g, &slot);
        JValue k[1] = {rnib_big_i64(s, 7)};
        uint32_t code[3];
        code[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        code[1] = j_vm_encode_op(JO_SET_GLOBAL, 0);
        code[2] = j_vm_encode_op(JO_RET, 0);
        JValue fn = rnib_fn_home(s, "g_set", 0, 0, k, 1, code, 3, mods[3]);
        CHECK(j_vm_module_add_function(s, mods[3], fn) == JR_OK);
    }

    for (int m = 0; m < 4; ++m) {
        j_root_push(s, &mods[m]);
        char* img = NULL;
        size_t len = 0;
        rnib_save_ok(s, mods[m], &img, &len);
        CHECK_C(rnib_rd_u64((const unsigned char*)img + len - 8) ==
                rnib_fnv1a((const unsigned char*)img, len - 8));

        /* bit0 = 0 form (trailer stripped) is accepted by load. */
        rnib_strip_checksum(img, &len);
        CHECK_C(rnib_rd_u32((const unsigned char*)img + 12) == 0u);
        {
            JValue out = rnib_sentinel();
            CHECK_C(j_bc_load(s, img, len, &out) == JR_OK);
        }

        /* bit0 = 1 but only the payload bytes handed over: the checksum is
         * then read from inside the record stream -> rejected. */
        rnib_wr_u32((unsigned char*)img + 12, 1u);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }

    rnib_state_free_checked(s, mark);
}

/* ---- RN-I-B-P-04: minimal empty module roundtrip ---- */

static void test_p04_empty_module(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue mod = rnib_empty_module(s, "Empty");
    j_root_push(s, &mod);
    char* img = NULL;
    size_t len = 0;
    rnib_save_ok(s, mod, &img, &len);

    JValue loaded = rnib_load_ok(s, img, len);
    {
        /* White-box: the loaded module's name string is byte-identical. */
        const JModule* m = (const JModule*)loaded.as.ptr;
        CHECK_C(m->header.kind == (uint32_t)OBJ_MODULE);
        CHECK_C(m->name != NULL);
        CHECK_C(m->name->byte_len == 5);
        CHECK_C(memcmp(m->name->data, "Empty", 5) == 0);
    }
    CHECK_C(j_vm_module_function_count(s, loaded) == 0);
    CHECK_C(j_vm_module_global_count(s, loaded) == 0);

    /* Determinism: saving the loaded empty module reproduces the image. */
    char* img2 = NULL;
    size_t len2 = 0;
    rnib_save_ok(s, loaded, &img2, &len2);
    CHECK_C(len2 == len);
    CHECK_C(memcmp(img2, img, len) == 0);

    j_bc_free(img);
    j_bc_free(img2);
    rnib_state_free_checked(s, mark);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("rnib format: p01_header\n"); test_p01_header();
    printf("rnib format: p02_tag_units\n"); test_p02_tag_units();
    printf("rnib format: p03_checksum\n"); test_p03_checksum();
    printf("rnib format: p04_empty_module\n"); test_p04_empty_module();
    return rnib_report("test_rnib_format");
}
