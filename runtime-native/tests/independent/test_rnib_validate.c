/* Independent verification: RN-I-B load/save negatives (L0..L12 rules,
 * UNSERIALIZABLE closure cases, zero-side-effect aggregate, resource
 * limits, abort-class API misuse in child processes).
 *
 * Contract: docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md sections 5.4/
 * 6/7 and matrix rows RN-I-B-N-01..14. Handwritten image bytes are the
 * contract's legitimate negative channel (section 11). */
#include "rnib_check.h"

/* Per-call fresh state for load negatives. */
static JState* rnib_probe_state(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    return s;
}

/* ---- image assembly helpers ---- */

/* Minimal valid fn body: name ref + arity/local + const 0 + [RET]. */
static unsigned char* rnib_nfn_body(uint32_t name_ref, uint32_t arity,
                                    uint32_t local_count, uint32_t* bl) {
    uint32_t code = j_vm_encode_op(JO_RET, 0);
    return rnib_body_fn(name_ref, arity, local_count, NULL, 0, &code, 1,
                        NULL, 0, NULL, 0, 0, 0, bl);
}

/* [0] STRING "fn" | [1] fn record | [2] STRING "M" | [3] MODULE(root=3) */
static char* rnib_img_one_fn(unsigned char* fn_body, uint32_t fn_bl,
                             size_t* len) {
    uint32_t name_bl = 0;
    unsigned char* nfn = rnib_body_string("fn", 2, &name_bl);
    uint32_t modname_bl = 0;
    unsigned char* nmod = rnib_body_string("M", 1, &modname_bl);
    uint32_t modbl = 0;
    unsigned char* nmodule = rnib_body_module(2, (uint32_t[1]){1}, 1, NULL,
                                              0, &modbl);
    RnibHandRec recs[4] = {
        {0x04, nfn, name_bl},
        {0x0A, fn_body, fn_bl},
        {0x04, nmod, modname_bl},
        {0x09, nmodule, modbl},
    };
    RnibHandOpts o = rnib_hand_opts(3);
    char* img = rnib_hand_image(recs, 4, o, len);
    free(nfn);
    free(nmod);
    free(nmodule);
    return img;
}

/* [0] STRING "M" | [1] MODULE(root=1) */
static char* rnib_img_plain_module(size_t* len) {
    uint32_t name_bl = 0;
    unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
    uint32_t modbl = 0;
    unsigned char* module = rnib_nmodule_body(0, &modbl);
    RnibHandRec recs[2] = {
        {0x04, nmod, name_bl},
        {0x09, module, modbl},
    };
    RnibHandOpts o = rnib_hand_opts(1);
    char* img = rnib_hand_image(recs, 2, o, len);
    free(nmod);
    free(module);
    return img;
}

/* Insert extra bytes before the trailer and re-fix the checksum. */
static void rnib_append_before_trailer(char** img, size_t* len,
                                       const void* extra, size_t n) {
    unsigned char* grown = (unsigned char*)malloc(*len + n);
    CHECK(grown != NULL);
    size_t payload = *len - 8;
    memcpy(grown, *img, payload);
    memcpy(grown + payload, extra, n);
    memcpy(grown + payload + n, *img + payload, 8);
    free(*img);
    *img = (char*)grown;
    *len += n;
    rnib_fix_checksum(*img, *len);
}

/* ---- RN-I-B-N-01: L0 version-class rejections ---- */

static void test_n01_l0(void) {
    size_t len = 0;
    char* img = rnib_img_plain_module(&len);

    /* Magic byte flip. */
    img[0] = (char)(img[0] ^ 0xFF);
    rnib_expect_load(img, len, JR_ERR_BAD_VERSION);
    img = rnib_img_plain_module(&len);
    img[7] = 'X';
    rnib_expect_load(img, len, JR_ERR_BAD_VERSION);

    /* Version drift. */
    img = rnib_img_plain_module(&len);
    rnib_wr_u32((unsigned char*)img + 8, 0u);
    rnib_fix_checksum(img, len);
    rnib_expect_load(img, len, JR_ERR_BAD_VERSION);
    /* VM v3 (D-01): only version 3 is accepted; v1/v2 are BAD_VERSION too. */
    img = rnib_img_plain_module(&len);
    rnib_wr_u32((unsigned char*)img + 8, 2u);
    rnib_fix_checksum(img, len);
    rnib_expect_load(img, len, JR_ERR_BAD_VERSION);
    img = rnib_img_plain_module(&len);
    rnib_wr_u32((unsigned char*)img + 8, 1u);
    rnib_fix_checksum(img, len);
    rnib_expect_load(img, len, JR_ERR_BAD_VERSION);

    /* Unknown flag bits. */
    img = rnib_img_plain_module(&len);
    rnib_wr_u32((unsigned char*)img + 12, 2u);
    rnib_fix_checksum(img, len);
    rnib_expect_load(img, len, JR_ERR_BAD_VERSION);
    img = rnib_img_plain_module(&len);
    rnib_wr_u32((unsigned char*)img + 12, 0xFFFFFFFFu);
    rnib_expect_load(img, len, JR_ERR_BAD_VERSION);

    /* Reserved fields non-zero. */
    img = rnib_img_plain_module(&len);
    rnib_wr_u32((unsigned char*)img + 24, 1u);
    rnib_fix_checksum(img, len);
    rnib_expect_load(img, len, JR_ERR_BAD_VERSION);
    img = rnib_img_plain_module(&len);
    rnib_wr_u32((unsigned char*)img + 28, 0xDEADu);
    rnib_fix_checksum(img, len);
    rnib_expect_load(img, len, JR_ERR_BAD_VERSION);

    /* Truncated header. */
    rnib_expect_load(img, 31, JR_ERR_BAD_VERSION);
    j_bc_free(img);
}

/* ---- RN-I-B-N-02: checksum mismatch ---- */

static void test_n02_checksum(void) {
    size_t len = 0;
    char* img = rnib_img_plain_module(&len);
    img[len - 8] = (char)(img[len - 8] ^ 0x01);  /* flip, no fix-up */
    rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
    j_bc_free(img);
}

/* ---- RN-I-B-N-03: L2 structure/limits ---- */

static void test_n03_l2(void) {
    /* Unknown value tag. */
    {
        uint32_t bl = 0;
        unsigned char* body = rnib_body_null(&bl);
        RnibHandRec recs[3] = {
            {0x0B, body, 0},
            {0x04, NULL, 0},
            {0x09, NULL, 0},
        };
        recs[1] = (RnibHandRec){0x04, rnib_body_string("M", 1, &bl), bl};
        recs[2] = (RnibHandRec){0x09, rnib_nmodule_body(1, &bl), bl};
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Unknown OBJECT subtype 0x05. */
    {
        unsigned char body[5] = {0x05};
        rnib_wr_u32(body + 1, 0u);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[3] = {
            {0x04, nmod, name_bl},
            {0x09, body, 5},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* body_len one byte too many on a STRING record. */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        RnibRec recs[4];
        rnib_walk(img, len, recs, 4);
        rnib_wr_u32((unsigned char*)img + recs[0].rec_off + 1,
                    recs[0].body_len + 1);
        rnib_fix_checksum(img, len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* body_len one byte too few. */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        RnibRec recs[4];
        rnib_walk(img, len, recs, 4);
        rnib_wr_u32((unsigned char*)img + recs[0].rec_off + 1,
                    recs[0].body_len - 1);
        rnib_fix_checksum(img, len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Trailing garbage after the last record. */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        const unsigned char junk[3] = {0xDEu, 0xADu, 0x00u};
        rnib_append_before_trailer(&img, &len, junk, 3);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Truncated final record (strip checksum so the cut bites a record). */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        rnib_strip_checksum(img, &len);
        rnib_expect_load(img, len - 2, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Declared element count with an impossible byte multiple. */
    {
        unsigned char arrbody[8];
        rnib_wr_u32(arrbody, 0xFFFFFFFFu);           /* n x 4 overflows */
        rnib_wr_u32(arrbody + 4, 0u);
        uint32_t arrbl = 8;
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[3] = {
            {0x04, nmod, name_bl},
            {0x05, arrbody, arrbl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* pool_count absurdly large (payload/5 guard). */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        rnib_wr_u32((unsigned char*)img + 16, 0xFFFFFFFFu);
        rnib_fix_checksum(img, len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* pool_count over the frozen ceiling by one. */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        rnib_wr_u32((unsigned char*)img + 16,
                    (uint32_t)J_BC_MAX_POOL + 1u);
        rnib_fix_checksum(img, len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Function record count limits: arity / local / const / code / ex. */
    {
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0x1000000u, 0x1000000u, NULL,
                                           0, NULL, 0, NULL, 0, NULL, 0, 0,
                                           0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    {
        uint32_t bigcode[2] = {j_vm_encode_op(JO_RET, 0), 0x12345678u};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, bigcode, 1,
                                           NULL, 0, NULL, 0, 0, 0, &bl);
        /* Patch code_len to 0x1000001 via a wrapper record rebuild is
         * complex; instead exceed via a second bogus unit count: reuse the
         * shape rule by setting code_len beyond 2^24 directly. */
        rnib_wr_u32(body + 17, 0x1000001u);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    {
        uint32_t ex[10] = {0};
        ex[4] = 0;                                    /* EXCEPT cls 0 */
        ex[0] = 0;
        ex[1] = 1;
        ex[2] = 0;
        ex[3] = 0;                                    /* valid V6 shape */
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, NULL, 0,
                                           NULL, 0, ex, 1, 0, 0, &bl);
        rnib_wr_u32(body + 25, (uint32_t)J_BC_MAX_EX_ENTRIES + 1u);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* STRING nbytes over the frozen ceiling. */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        RnibRec recs[4];
        rnib_walk(img, len, recs, 4);
        rnib_wr_u32((unsigned char*)img + recs[0].body_off,
                    (uint32_t)J_BC_MAX_STRING_BYTES + 1u);
        rnib_fix_checksum(img, len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
}

/* ---- RN-I-B-N-04: reference rules ---- */

static void test_n04_refs(void) {
    /* Module name ref = pool_count (out of range). */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        RnibRec recs[4];
        rnib_walk(img, len, recs, 4);
        rnib_wr_u32((unsigned char*)img + recs[1].body_off + 1, 2u);
        rnib_fix_checksum(img, len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Module name ref = 0xFFFFFFFE. */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        RnibRec recs[4];
        rnib_walk(img, len, recs, 4);
        rnib_wr_u32((unsigned char*)img + recs[1].body_off + 1,
                    0xFFFFFFFEu);
        rnib_fix_checksum(img, len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* NULL_REF where a value is required (module name ref). */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        RnibRec recs[4];
        rnib_walk(img, len, recs, 4);
        rnib_wr_u32((unsigned char*)img + recs[1].body_off + 1,
                    0xFFFFFFFFu);
        rnib_fix_checksum(img, len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Type mismatch: module name ref points at a BOOL record. */
    {
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t boolbl = 0;
        unsigned char* boolb = rnib_body_bool(1, &boolbl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(1, &modbl);
        RnibHandRec recs[3] = {
            {0x04, nmod, name_bl},
            {0x01, boolb, boolbl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Type mismatch: fn name ref points at an ARRAY record. */
    {
        uint32_t refs[1] = {0};
        uint32_t arrbl = 0;
        unsigned char* arrb = rnib_body_refs(0x05, refs, 1, &arrbl);
        uint32_t fnbl = 0;
        unsigned char* fnb = rnib_body_fn(1, 0, 0, NULL, 0, NULL, 0, NULL,
                                          0, NULL, 0, 0, 0, &fnbl);
        size_t len = 0;
        uint32_t modname_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* nmodule = rnib_body_module(2, (uint32_t[1]){1}, 1,
                                                  NULL, 0, &modbl);
        uint32_t s2bl = 0;
        unsigned char* s2 = rnib_body_string("M2", 2, &s2bl);
        RnibHandRec recs[5] = {
            {0x04, nmod, modname_bl},
            {0x05, arrb, arrbl},
            {0x0A, fnb, fnbl},
            {0x04, s2, s2bl},
            {0x09, nmodule, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(4);
        char* img = rnib_hand_image(recs, 5, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Type mismatch: throwable cause ref points at a class record. */
    {
        uint32_t cbl = 0;
        unsigned char* cb = rnib_nclass_body(0, 0, &cbl);
        uint32_t tbl = 0;
        unsigned char* tb = rnib_body_throwable(1, 0xFFFFFFFFu, 1, &tbl);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[4] = {
            {0x04, nmod, name_bl},
            {0x09, cb, cbl},
            {0x09, tb, tbl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(3);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 4, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
}

/* ---- RN-I-B-N-05: flags and string rules ---- */

static void test_n05_flags_strings(void) {
    /* BOOL body value 2. */
    {
        uint32_t boolbl = 0;
        unsigned char* boolb = rnib_body_bool(2, &boolbl);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[3] = {
            {0x04, nmod, name_bl},
            {0x01, boolb, boolbl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Class flags unknown bit (bit2). */
    {
        uint32_t name_bl = 0;
        unsigned char* cname = rnib_body_string("C", 1, &name_bl);
        uint32_t cbl = 0;
        unsigned char* cb = rnib_body_class(0, 0xFFFFFFFFu, NULL, 0, 0x04,
                                            NULL, 0, NULL, 0, NULL, 0,
                                            NULL, 0, &cbl);
        uint32_t modname_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[4] = {
            {0x04, cname, name_bl},
            {0x09, cb, cbl},
            {0x04, nmod, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(3);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 4, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Function flags unknown bit (bit3). */
    {
        uint32_t code = j_vm_encode_op(JO_RET, 0);
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, &code, 1, NULL,
                                           0, NULL, 0, 0, 0, &bl);
        body[12] |= 0x08u;
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Invalid UTF-8: truncated multibyte. */
    {
        uint32_t sbl = 0;
        unsigned char* sb = rnib_body_string("\xc3", 1, &sbl);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[3] = {
            {0x04, sb, sbl},
            {0x04, nmod, name_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Invalid UTF-8: CESU-8 style lone surrogate (ED A0 80). */
    {
        uint32_t sbl = 0;
        unsigned char* sb = rnib_body_string("\xed\xa0\x80", 3, &sbl);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[3] = {
            {0x04, sb, sbl},
            {0x04, nmod, name_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* STRING nbytes over the ceiling with a tiny body. */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        RnibRec recs[4];
        rnib_walk(img, len, recs, 4);
        rnib_wr_u32((unsigned char*)img + recs[0].body_off,
                    (uint32_t)J_BC_MAX_STRING_BYTES + 1u);
        rnib_fix_checksum(img, len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
}

/* ---- RN-I-B-N-06: BigInt rules incl. silent renormalization ---- */

static void test_n06_bigint(void) {
    /* nlimbs = 0. */
    {
        uint32_t bbl = 0;
        unsigned char* bb = rnib_body_bigint(0, NULL, 0, &bbl);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[3] = {
            {0x04, nmod, name_bl},
            {0x03, bb, bbl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* sign = 2. */
    {
        uint32_t limbs[1] = {7};
        uint32_t bbl = 0;
        unsigned char* bb = rnib_body_bigint(2, limbs, 1, &bbl);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[3] = {
            {0x04, nmod, name_bl},
            {0x03, bb, bbl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* nlimbs > J_BIGINT_MAX_LIMBS (declared; body tiny). */
    {
        uint32_t one = 1;
        uint32_t bbl = 0;
        unsigned char* bb = rnib_body_bigint(0, &one, 1, &bbl);
        rnib_wr_u32(bb + 1, (uint32_t)J_BIGINT_MAX_LIMBS + 1u);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[3] = {
            {0x04, nmod, name_bl},
            {0x03, bb, bbl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Non-canonical limbs (high zero limbs) are silently renormalized. */
    {
        uint32_t limbs[2] = {5, 0};
        uint32_t bbl = 0;
        unsigned char* bb = rnib_body_bigint(0, limbs, 2, &bbl);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[3] = {
            {0x04, nmod, name_bl},
            {0x03, bb, bbl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        {
            JState* s = rnib_probe_state();
            JValue mod = rnib_sentinel();
            CHECK_C(j_bc_load(s, img, len, &mod) == JR_OK);
            /* The value is reachable only if referenced; here it is not,
             * so verify canonicalization via a re-save of a module that
             * holds it: the bigint record body in a re-save must be the
             * canonical 1-limb form.  Simplest observable: load ok (done)
             * and the value 5 written through a function const below. */
            (void)mod;
            j_rt_free(s);
        }
        /* Roundtrip through a const: fn holds the bigint. */
        {
            uint32_t bref = 1;
            uint32_t fnbl = 0;
            unsigned char* fnb = rnib_body_fn(0, 0, 0, &bref, 1, NULL, 0,
                                              NULL, 0, NULL, 0, 0, 0,
                                              &fnbl);
            RnibHandRec recs2[4] = {
                {0x04, NULL, 0},
                {0x03, bb, bbl},
                {0x0A, fnb, fnbl},
                {0x09, NULL, 0},
            };
            {
                uint32_t fnname_bl = 0;
                recs2[0] = (RnibHandRec){0x04,
                                         rnib_body_string("f", 1,
                                                          &fnname_bl),
                                         fnname_bl};
            }
            uint32_t modbl2 = 0;
            unsigned char* nm22 = rnib_body_module(4, (uint32_t[1]){2}, 1,
                                                   NULL, 0, &modbl2);
            recs2[3] = (RnibHandRec){0x09, nm22, modbl2};
            uint32_t mname_bl2 = 0;
            unsigned char* mn22 = rnib_body_string("M", 1, &mname_bl2);
            RnibHandRec recs2b[5] = {
                recs2[0], recs2[1], recs2[2], recs2[3],
                {0x04, mn22, mname_bl2},
            };
            RnibHandOpts o2 = rnib_hand_opts(3);
            size_t len2 = 0;
            char* img2 = rnib_hand_image(recs2b, 5, o2, &len2);
            JState* s = rnib_probe_state();
            JValue mod = rnib_sentinel();
            CHECK_C(j_bc_load(s, img2, len2, &mod) == JR_OK);
            JValue fn = rnib_mod_fn(s, mod, "f");
            JValue v = j_vm_function_const_at(s, fn, 0);
            rnib_expect_big_i64(s, v, 5);
            /* Canonical after roundtrip: 1 limb. */
            char* out = NULL;
            size_t olen = 0;
            CHECK_C(j_bc_save(s, mod, &out, &olen) == JR_OK);
            RnibRec recs3[32];
            size_t n = rnib_walk(out, olen, recs3, 32);
            int saw_big = 0;
            for (size_t i = 0; i < n; ++i) {
                if (recs3[i].tag == 0x03) {
                    const unsigned char* b = (const unsigned char*)out +
                                             recs3[i].body_off;
                    CHECK_C(rnib_rd_u32(b + 1) == 1u);
                    saw_big = 1;
                }
            }
            CHECK_C(saw_big);
            j_bc_free(out);
            j_rt_free(s);
            j_bc_free(img2);
        }
        j_bc_free(img);
    }
}

/* ---- RN-I-B-N-07: function table/code rules ---- */

static void test_n07_fn_rules(void) {
    /* local_count < arity. */
    {
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 2, 1, NULL, 0, NULL, 0, NULL,
                                           0, NULL, 0, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Line table count != code_len (bit1 set; line section short). */
    {
        uint32_t code[2] = {j_vm_encode_op(JO_NOP, 0),
                            j_vm_encode_op(JO_RET, 0)};
        uint32_t lines[2] = {1, 2};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 2, lines,
                                           1, NULL, 0, 0, 0, &bl);
        /* Drop the last line entry: shrink the body by 4. */
        bl -= 4;
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* EXCEPT kind = 2. */
    {
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        uint32_t ex[5] = {0, 1, 0, 2, 0};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 1, NULL,
                                           0, ex, 1, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* EXCEPT start >= end. */
    {
        uint32_t code[2] = {j_vm_encode_op(JO_NOP, 0),
                            j_vm_encode_op(JO_RET, 0)};
        uint32_t ex[5] = {1, 1, 0, 0, 0};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 2, NULL,
                                           0, ex, 1, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* EXCEPT end > code_len. */
    {
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        uint32_t ex[5] = {0, 2, 0, 0, 0};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 1, NULL,
                                           0, ex, 1, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* EXCEPT handler >= code_len. */
    {
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        uint32_t ex[5] = {0, 1, 1, 0, 0};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 1, NULL,
                                           0, ex, 1, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* EXCEPT cls_const >= const_count. */
    {
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        uint32_t ex[5] = {0, 1, 0, 0, 0};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 1, NULL,
                                           0, ex, 1, 0, 0, &bl);
        /* EXCEPT needs cls_const < const_count; const_count is 0 here. */
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* EXCEPT slot constant is a FLOAT record (not null/class). */
    {
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        uint32_t ex[5] = {0, 1, 0, 0, 0};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, (uint32_t[1]){1}, 1,
                                           code, 1, NULL, 0, ex, 1, 0, 0,
                                           &bl);
        size_t len = 0;
        uint32_t fbl = 0;
        unsigned char* fb = rnib_body_float(0, &fbl);
        uint32_t name_bl = 0;
        unsigned char* nfn = rnib_body_string("fn", 2, &name_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* nmodule = rnib_body_module(2, (uint32_t[1]){2}, 1,
                                                  NULL, 0, &modbl);
        RnibHandRec recs[5] = {
            {0x04, nfn, name_bl},
            {0x02, fb, fbl},
            {0x0A, body, bl},
            {0x04, nmod, modname_bl},
            {0x09, nmodule, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(4);
        char* img = rnib_hand_image(recs, 5, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* FINALLY with cls_const != 0. */
    {
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        uint32_t ex[5] = {0, 1, 0, 1, 0};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, (uint32_t[1]){0}, 1,
                                           code, 1, NULL, 0, ex, 1, 0, 0,
                                           &bl);
        size_t len = 0;
        uint32_t nullbl = 0;
        unsigned char* nullb = rnib_body_null(&nullbl);
        uint32_t name_bl = 0;
        unsigned char* nfn = rnib_body_string("fn", 2, &name_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* nmodule = rnib_body_module(2, (uint32_t[1]){2}, 1,
                                                  NULL, 0, &modbl);
        RnibHandRec recs[6] = {
            {0x04, nfn, name_bl},
            {0x00, nullb, nullbl},
            {0x0A, body, bl},
            {0x04, nmod, modname_bl},
            {0x09, nmodule, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(4);
        size_t len2 = 0;
        char* img = rnib_hand_image(recs, 5, o, &len2);
        (void)len;
        rnib_expect_load(img, len2, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
}

/* ---- RN-I-B-N-11: L12 equivalence validate classes ---- */

static void test_n11_validate_eq(void) {
    /* V1: opcode 0x4F (reserved; 0x00..0x4E are defined after closures batch 6). */
    {
        uint32_t code[1] = {0x4F000000u};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 1, NULL,
                                           0, NULL, 0, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* V2: operand-less opcode with operand != 0. */
    {
        uint32_t code[1] = {j_vm_encode_op(JO_NOP, 5)};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 1, NULL,
                                           0, NULL, 0, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* V3: LOAD_CONST slot out of range. */
    {
        uint32_t code[1] = {j_vm_encode_op(JO_LOAD_CONST, 3)};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 1, NULL,
                                           0, NULL, 0, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* V5: JUMP target out of range. */
    {
        uint32_t code[2] = {j_vm_encode_op(JO_JUMP, 9),
                            j_vm_encode_op(JO_RET, 0)};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 2, NULL,
                                           0, NULL, 0, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* V4: LOAD_LOCAL index out of range. */
    {
        uint32_t code[2] = {j_vm_encode_op(JO_LOAD_LOCAL, 9),
                            j_vm_encode_op(JO_RET, 0)};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 2, NULL,
                                           0, NULL, 0, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* V9: oversized GET_GLOBAL slot passes the loader (positive control). */
    {
        uint32_t code[2] = {j_vm_encode_op(JO_GET_GLOBAL, 0xFFFFFFu),
                            j_vm_encode_op(JO_RET, 0)};
        uint32_t bl = 0;
        unsigned char* body = rnib_body_fn(0, 0, 0, NULL, 0, code, 2, NULL,
                                           0, NULL, 0, 0, 0, &bl);
        size_t len = 0;
        char* img = rnib_img_one_fn(body, bl, &len);
        {
            JState* s = rnib_probe_state();
            JValue mod = rnib_sentinel();
            CHECK_C(j_bc_load(s, img, len, &mod) == JR_OK);
            JValue fn = rnib_mod_fn(s, mod, "fn");
            CHECK_C(j_vm_function_is_validated(s, fn));
            j_rt_free(s);
        }
        j_bc_free(img);
    }
}

int rnib_validate_entry(void); /* defined below main-dispatch file end */

/* ---- RN-I-B-N-08: module/class name rules ---- */

static void test_n08_names(void) {
    /* root_index points at a non-module record. */
    {
        size_t len = 0;
        char* img = rnib_img_plain_module(&len);
        rnib_wr_u32((unsigned char*)img + 20, 0u);   /* root = STRING */
        rnib_fix_checksum(img, len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Two module records. */
    {
        uint32_t bl1 = 0;
        unsigned char* m1 = rnib_nmodule_body(0, &bl1);
        uint32_t bl2 = 0;
        unsigned char* m2 = rnib_nmodule_body(0, &bl2);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t name2_bl = 0;
        unsigned char* nmod2 = rnib_body_string("M2", 2, &name2_bl);
        RnibHandRec recs[4] = {
            {0x04, nmod, name_bl},
            {0x09, m1, bl1},
            {0x04, nmod2, name2_bl},
            {0x09, m2, bl2},
        };
        RnibHandOpts o = rnib_hand_opts(1);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 4, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Duplicate global names in the module record. */
    {
        uint32_t modbl = 0;
        unsigned char* module = rnib_body_module(1, NULL, 0,
                                                 (uint32_t[2]){0, 0}, 2,
                                                 &modbl);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("g", 1, &name_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        RnibHandRec recs[3] = {
            {0x04, nmod, name_bl},               /* shared global name */
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Duplicate own field names in a class (both refs -> the "f" record). */
    {
        uint32_t cbl = 0;
        unsigned char* cb = rnib_body_class(1, 0xFFFFFFFFu,
                                            (uint32_t[2]){0, 0}, 2, 0,
                                            NULL, 0, NULL, 0, NULL, 0,
                                            NULL, 0, &cbl);
        uint32_t name_bl = 0;
        unsigned char* cn = rnib_body_string("f", 1, &name_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(2, &modbl);
        RnibHandRec recs[4] = {
            {0x04, cn, name_bl},                 /* "f" (x2 refs) */
            {0x09, cb, cbl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(3);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 4, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Base-chain field-name conflict (B extends G, both own "g1"). */
    {
        uint32_t gbl = 0;
        unsigned char* gb = rnib_body_class(2, 0xFFFFFFFFu,
                                            (uint32_t[1]){0}, 1, 0, NULL,
                                            0, NULL, 0, NULL, 0, NULL, 0,
                                            &gbl);
        uint32_t bbl = 0;
        unsigned char* bb = rnib_body_class(2, 2, (uint32_t[1]){0}, 1, 0,
                                            NULL, 0, NULL, 0, NULL, 0,
                                            NULL, 0, &bbl);
        uint32_t cnbl = 0;
        unsigned char* cn = rnib_body_string("g1", 2, &cnbl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(4, &modbl);
        RnibHandRec recs[5] = {
            {0x04, cn, cnbl},                    /* "g1" shared by both */
            {0x09, gb, gbl},
            {0x09, bb, bbl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(4);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 5, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Duplicate method names in a class. */
    {
        uint32_t code = j_vm_encode_op(JO_RET, 0);
        uint32_t fnbl = 0;
        unsigned char* fnb = rnib_body_fn(0, 0, 0, NULL, 0, &code, 1, NULL,
                                          0, NULL, 0, 0, 0, &fnbl);
        uint32_t cbl = 0;
        unsigned char* cb = rnib_body_class(1, 0xFFFFFFFFu, NULL, 0, 0,
                                            NULL, 0, NULL, 0,
                                            (uint32_t[4]){0, 2, 0, 2}, 2,
                                            NULL, 0, &cbl);
        uint32_t name_bl = 0;
        unsigned char* cn = rnib_body_string("m", 1, &name_bl);
        uint32_t fnname_bl = 0;
        unsigned char* fnn = rnib_body_string("fn", 2, &fnname_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(3, &modbl);
        RnibHandRec recs[6] = {
            {0x04, cn, name_bl},                 /* "m" (x2 method refs) */
            {0x04, fnn, fnname_bl},              /* "fn" */
            {0x0A, fnb, fnbl},
            {0x09, cb, cbl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(5);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 6, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Duplicate static names in a class (both refs -> the "s" record). */
    {
        uint32_t cbl = 0;
        unsigned char* cb = rnib_body_class(1, 0xFFFFFFFFu, NULL, 0, 0,
                                            NULL, 0, NULL, 0, NULL, 0,
                                            (uint32_t[2]){0, 0}, 2, &cbl);
        uint32_t name_bl = 0;
        unsigned char* cn = rnib_body_string("s", 1, &name_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(2, &modbl);
        RnibHandRec recs[5] = {
            {0x04, cn, name_bl},
            {0x04, cn, name_bl},                 /* same record reused */
            {0x09, cb, cbl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(4);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 5, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
        j_bc_free((char*)cb);
    }
    /* Interface list entry is not an interface-marked class. */
    {
        uint32_t cbl = 0;
        unsigned char* plain = rnib_nclass_body(0, 0, &cbl);
        uint32_t dbl = 0;
        unsigned char* db = rnib_body_class(2, 0xFFFFFFFFu, NULL, 0, 0,
                                            NULL, 0, (uint32_t[1]){1}, 1,
                                            NULL, 0, NULL, 0, &dbl);
        uint32_t plain_name_bl = 0;
        unsigned char* pn = rnib_body_string("P", 1, &plain_name_bl);
        uint32_t dname_bl = 0;
        unsigned char* dn = rnib_body_string("D", 1, &dname_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(3, &modbl);
        RnibHandRec recs[6] = {
            {0x04, pn, plain_name_bl},
            {0x09, plain, cbl},                  /* plain class */
            {0x04, dn, dname_bl},
            {0x09, db, dbl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(5);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 6, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Interface list entry is the class itself (pool index 1). */
    {
        uint32_t dbl = 0;
        unsigned char* db = rnib_body_class(0, 0xFFFFFFFFu, NULL, 0, 2,
                                            NULL, 0, (uint32_t[1]){1}, 1,
                                            NULL, 0, NULL, 0, &dbl);
        uint32_t dname_bl = 0;
        unsigned char* dn = rnib_body_string("D", 1, &dname_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(2, &modbl);
        RnibHandRec recs[4] = {
            {0x04, dn, dname_bl},
            {0x09, db, dbl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(3);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 4, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* DICT key is a NaN FLOAT record. */
    {
        volatile double vf = 1.0;
        double nan_v = (vf - vf) / (vf - vf);
        uint64_t bits = 0;
        memcpy(&bits, &nan_v, sizeof bits);
        uint32_t fbl = 0;
        unsigned char* fb = rnib_body_float(bits, &fbl);
        uint32_t dbl = 0;
        unsigned char* db = rnib_body_dict((uint32_t[2]){1, 0}, 1, &dbl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(2, &modbl);
        RnibHandRec recs[4] = {
            {0x02, fb, fbl},
            {0x07, db, dbl},                     /* key = NaN float */
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(3);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 4, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* SET key is an ARRAY record (containers are not hashable). */
    {
        uint32_t refs[1] = {1};
        uint32_t abl = 0;
        unsigned char* ab = rnib_body_refs(0x05, refs, 1, &abl);
        uint32_t sbl = 0;
        unsigned char* sb = rnib_body_refs(0x08, (uint32_t[1]){1}, 1, &sbl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(2, &modbl);
        RnibHandRec recs[4] = {
            {0x05, ab, abl},
            {0x08, sb, sbl},                     /* key = ARRAY */
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(3);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 4, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
}

/* ---- RN-I-B-N-09 / N-10: instance cross-check + immutable cycles ---- */

static void test_n09_n10_structures(void) {
    /* Instance field_count != class total (L10). */
    {
        uint32_t cbl = 0;
        unsigned char* cb = rnib_body_class(1, 0xFFFFFFFFu,
                                            (uint32_t[1]){2}, 1, 0, NULL,
                                            0, NULL, 0, NULL, 0, NULL, 0,
                                            &cbl);
        uint32_t ibl = 0;
        unsigned char* ib = rnib_body_instance(1, (uint32_t[2]){3, 3}, 2,
                                               &ibl);
        uint32_t cname_bl = 0;
        unsigned char* cn = rnib_body_string("C", 1, &cname_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(3, &modbl);
        RnibHandRec recs[6] = {
            {0x04, cn, cname_bl},                /* "C" field name */
            {0x09, cb, cbl},
            {0x04, cn, cname_bl},                /* instance field values */
            {0x09, ib, ibl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(5);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 6, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Method fn ref points at a non-function record (L10). */
    {
        /* Pool: [0]="m" | [1]=FN | [2]=CLASS(m->fn ref 5) | [3]="M" |
         * [4]=MODULE | [5]=INSTANCE (fn ref target). */
        uint32_t code = j_vm_encode_op(JO_RET, 0);
        uint32_t fnbl = 0;
        unsigned char* fnb = rnib_body_fn(0, 0, 0, NULL, 0, &code, 1, NULL,
                                          0, NULL, 0, 0, 0, &fnbl);
        uint32_t cbl = 0;
        unsigned char* cb = rnib_body_class(2, 0xFFFFFFFFu, NULL, 0, 0,
                                            NULL, 0, NULL, 0,
                                            (uint32_t[2]){0, 5}, 1, NULL,
                                            0, &cbl);
        uint32_t mname_bl = 0;
        unsigned char* mn = rnib_body_string("m", 1, &mname_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(3, &modbl);
        uint32_t ibl = 0;
        unsigned char* ib = rnib_body_instance(2, NULL, 0, &ibl);
        RnibHandRec recs[6] = {
            {0x04, mn, mname_bl},
            {0x0A, fnb, fnbl},
            {0x09, cb, cbl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
            {0x09, ib, ibl},
        };
        RnibHandOpts o = rnib_hand_opts(5);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 6, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Tuple direct self-reference (immutable cycle, L11). */
    {
        uint32_t refs[1] = {0};                  /* pool ref to itself */
        uint32_t tbl = 0;
        unsigned char* tb = rnib_body_refs(0x06, refs, 1, &tbl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(1, &modbl);
        RnibHandRec recs[3] = {
            {0x06, tb, tbl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Class base 2-cycle: A base B, B base A. */
    {
        uint32_t abl = 0;
        unsigned char* ab = rnib_body_class(0, 1, NULL, 0, 0, NULL, 0,
                                            NULL, 0, NULL, 0, NULL, 0,
                                            &abl);
        uint32_t bbl = 0;
        unsigned char* bb = rnib_body_class(1, 0, NULL, 0, 0, NULL, 0,
                                            NULL, 0, NULL, 0, NULL, 0,
                                            &bbl);
        uint32_t aname_bl = 0;
        unsigned char* an = rnib_body_string("A", 1, &aname_bl);
        uint32_t bname_bl = 0;
        unsigned char* bn = rnib_body_string("B", 1, &bname_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(4, &modbl);
        RnibHandRec recs[6] = {
            {0x04, an, aname_bl},
            {0x04, bn, bname_bl},
            {0x09, ab, abl},
            {0x09, bb, bbl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(5);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 6, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Class base 3-cycle. */
    {
        uint32_t abl = 0;
        unsigned char* ab = rnib_body_class(0, 1, NULL, 0, 0, NULL, 0,
                                            NULL, 0, NULL, 0, NULL, 0,
                                            &abl);
        uint32_t bbl = 0;
        unsigned char* bb = rnib_body_class(1, 2, NULL, 0, 0, NULL, 0,
                                            NULL, 0, NULL, 0, NULL, 0,
                                            &bbl);
        uint32_t cbl = 0;
        unsigned char* cb = rnib_body_class(2, 0, NULL, 0, 0, NULL, 0,
                                            NULL, 0, NULL, 0, NULL, 0,
                                            &cbl);
        uint32_t aname_bl = 0;
        unsigned char* an = rnib_body_string("A", 1, &aname_bl);
        uint32_t bname_bl = 0;
        unsigned char* bn = rnib_body_string("B", 1, &bname_bl);
        uint32_t cname_bl = 0;
        unsigned char* cn = rnib_body_string("C2", 2, &cname_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(5, &modbl);
        RnibHandRec recs[8] = {
            {0x04, an, aname_bl},
            {0x04, bn, bname_bl},
            {0x04, cn, cname_bl},
            {0x09, ab, abl},
            {0x09, bb, bbl},
            {0x09, cb, cbl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(7);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 8, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Throwable cause cycle. */
    {
        uint32_t t1bl = 0;
        unsigned char* t1 = rnib_body_throwable(1, 0xFFFFFFFFu, 2, &t1bl);
        uint32_t t2bl = 0;
        unsigned char* t2 = rnib_body_throwable(1, 0xFFFFFFFFu, 1, &t2bl);
        uint32_t cbl = 0;
        unsigned char* cb = rnib_nclass_body(0, 0, &cbl);
        uint32_t cname_bl = 0;
        unsigned char* cn = rnib_body_string("E", 1, &cname_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(3, &modbl);
        RnibHandRec recs[6] = {
            {0x04, cn, cname_bl},
            {0x09, cb, cbl},
            {0x09, t1, t1bl},
            {0x09, t2, t2bl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(5);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 6, o, &len);
        rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
        j_bc_free(img);
    }
    /* Control: ARRAY self-cycle (mutable) is accepted. */
    {
        uint32_t refs[1] = {0};
        uint32_t abl = 0;
        unsigned char* ab = rnib_body_refs(0x05, refs, 1, &abl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M", 1, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(1, &modbl);
        RnibHandRec recs[3] = {
            {0x05, ab, abl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(2);
        size_t len = 0;
        char* img = rnib_hand_image(recs, 3, o, &len);
        {
            JState* s = j_rt_new();
            CHECK(s != NULL);
            JValue mod = rnib_sentinel();
            CHECK_C(j_bc_load(s, img, len, &mod) == JR_OK);
            j_rt_free(s);
        }
        j_bc_free(img);
    }
}

/* ---- RN-I-B-N-12: save UNSERIALIZABLE closure cases ---- */

/* Trivial native callback for the UNSERIALIZABLE probes. */
static JResult rnib_probe_native(JState* s, const JValue* args, size_t argc,
                                 JValue* out) {
    (void)s;
    (void)args;
    (void)argc;
    *out = j_value_null();
    return JR_OK;
}

static JValue rnib_unser_module(JState* s) {
    JValue mod = j_vm_module_new(s, rnib_strz(s, "Save"));
    j_root_push(s, &mod);
    return mod;
}

static void test_n12_unserializable(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Each save attempt must return JR_ERR_UNSERIALIZABLE with zero side
     * effects (no output buffer, sentinel untouched, object count stable). */
    {
        /* (a) const JV_FUNCTION. */
        JValue mod = rnib_unser_module(s);
        JValue nat = j_function_new(s, rnib_strz(s, "nat"), 0, false,
                                    rnib_probe_native);
        j_root_push(s, &nat);
        JValue k[1] = {nat};
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue fn = rnib_fn_home(s, "f", 0, 0, k, 1, code, 1, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        char* bytes = NULL;
        size_t blen = 0;
        JValue out = rnib_sentinel();
        size_t before = j_gc_object_count(s);
        CHECK_C(j_bc_save(s, mod, &bytes, &blen) == JR_ERR_UNSERIALIZABLE);
        CHECK_C(bytes == NULL && blen == 0);
        rnib_untouched(out);
        CHECK_C(j_gc_object_count(s) == before);
        (void)out;
    }
    {
        /* (b) const JV_CALLABLE. */
        JValue mod = rnib_unser_module(s);
        JValue nat = j_function_new(s, rnib_strz(s, "nat2"), 0, false,
                                    rnib_probe_native);
        j_root_push(s, &nat);
        JValue cb = j_callable_from_function(s, nat);
        j_root_push(s, &cb);
        JValue k[1] = {cb};
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue fn = rnib_fn_home(s, "f2", 0, 0, k, 1, code, 1, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        char* bytes = NULL;
        size_t blen = 0;
        size_t before = j_gc_object_count(s);
        CHECK_C(j_bc_save(s, mod, &bytes, &blen) == JR_ERR_UNSERIALIZABLE);
        CHECK_C(bytes == NULL);
        CHECK_C(j_gc_object_count(s) == before);
    }
    {
        /* (c) const JBoundMethod (captured at runtime via LOAD_METHOD). */
        JValue cls = rnib_class(s, "BmCls", j_value_null(), NULL, 0);
        j_root_push(s, &cls);
        {
            JValue km[1] = {rnib_strz(s, "m-voice")};
            uint32_t cm[2];
            cm[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
            cm[1] = j_vm_encode_op(JO_RET, 0);
            /* Method fn home stays JV_NULL (a class handle is not a valid
             * home; the abort-class check is covered elsewhere). */
            JValue m = rnib_fn_home(s, "m", 1, 1, km, 1, cm, 2,
                                    j_value_null());
            JValue mn[1] = {rnib_strz(s, "m")};
            JValue mf[1] = {m};
            j_class_set_method_table(s, cls, mn, mf, 1);
        }
        /* Driver fn: consts {cls, "m"}: NEW_OBJECT cls; LOAD_METHOD "m";
         * RET -> bound method handle. */
        uint32_t dc2[3];
        dc2[0] = j_vm_encode_op(JO_NEW_OBJECT, 0);
        dc2[1] = j_vm_encode_op(JO_LOAD_METHOD, 1);
        dc2[2] = j_vm_encode_op(JO_RET, 0);
        JValue driver = rnib_fn_home(s, "getbm", 0, 0,
                                     (JValue[2]){cls, rnib_strz(s, "m")},
                                     2, dc2, 3, j_value_null());
        JValue bm = rnib_run0(s, driver);
        j_root_push(s, &bm);

        JValue mod = rnib_unser_module(s);
        JValue k[1] = {bm};
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue fn = rnib_fn_home(s, "f3", 0, 0, k, 1, code, 1, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        char* bytes = NULL;
        size_t blen = 0;
        size_t before = j_gc_object_count(s);
        CHECK_C(j_bc_save(s, mod, &bytes, &blen) == JR_ERR_UNSERIALIZABLE);
        CHECK_C(bytes == NULL);
        CHECK_C(j_gc_object_count(s) == before);
    }
    {
        /* (d) const JTask. */
        JValue mod = rnib_unser_module(s);
        JValue any = rnib_fn_home(s, "any", 0, 0, NULL, 0,
                                  (uint32_t[1]){j_vm_encode_op(JO_RET, 0)},
                                  1, mod);
        CHECK(j_vm_module_add_function(s, mod, any) == JR_OK);
        JValue task = j_value_null();
        CHECK_C(j_task_new(s, any, NULL, 0, &task) == JR_OK);
        j_root_push(s, &task);
        JValue mod2 = rnib_unser_module(s);
        JValue k[1] = {task};
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue fn = rnib_fn_home(s, "f4", 0, 0, k, 1, code, 1, mod2);
        CHECK(j_vm_module_add_function(s, mod2, fn) == JR_OK);
        char* bytes = NULL;
        size_t blen = 0;
        CHECK_C(j_bc_save(s, mod2, &bytes, &blen) ==
                JR_ERR_UNSERIALIZABLE);
        CHECK_C(bytes == NULL);
    }
    {
        /* (f) class method table with a native fn item. */
        JValue cls = rnib_class(s, "NatCls", j_value_null(), NULL, 0);
        j_root_push(s, &cls);
        {
            JValue nat = j_function_new(s, rnib_strz(s, "natm"), 0, false,
                                        rnib_probe_native);
            j_root_push(s, &nat);
            JValue mn[1] = {rnib_strz(s, "natm")};
            JValue mf[1] = {nat};
            j_class_set_method_table(s, cls, mn, mf, 1);
        }
        JValue mod = rnib_unser_module(s);
        JValue k[1] = {cls};
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue fn = rnib_fn_home(s, "f5", 0, 0, k, 1, code, 1, mod);
        CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
        char* bytes = NULL;
        size_t blen = 0;
        CHECK_C(j_bc_save(s, mod, &bytes, &blen) ==
                JR_ERR_UNSERIALIZABLE);
        CHECK_C(bytes == NULL);
    }
    {
        /* (g) referenced function home = foreign module. */
        JValue mod1 = rnib_unser_module(s);
        JValue mod2 = j_vm_module_new(s, rnib_strz(s, "Other"));
        j_root_push(s, &mod2);
        JValue fnB = rnib_fn_home(s, "foreign", 0, 0, NULL, 0,
                                  (uint32_t[1]){j_vm_encode_op(JO_RET, 0)},
                                  1, mod2);
        j_root_push(s, &fnB);
        JValue k[1] = {fnB};
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue fnA = rnib_fn_home(s, "uses", 0, 0, k, 1, code, 1, mod1);
        CHECK(j_vm_module_add_function(s, mod1, fnA) == JR_OK);
        char* bytes = NULL;
        size_t blen = 0;
        CHECK_C(j_bc_save(s, mod1, &bytes, &blen) ==
                JR_ERR_UNSERIALIZABLE);
        CHECK_C(bytes == NULL);
    }
    {
        /* (h) referenced function home = JV_NULL. */
        JValue mod1 = rnib_unser_module(s);
        JValue fnB = rnib_fn_home(s, "homeless", 0, 0, NULL, 0,
                                  (uint32_t[1]){j_vm_encode_op(JO_RET, 0)},
                                  1, j_value_null());
        j_root_push(s, &fnB);
        JValue k[1] = {fnB};
        uint32_t code[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue fnA = rnib_fn_home(s, "uses2", 0, 0, k, 1, code, 1, mod1);
        CHECK(j_vm_module_add_function(s, mod1, fnA) == JR_OK);
        char* bytes = NULL;
        size_t blen = 0;
        CHECK_C(j_bc_save(s, mod1, &bytes, &blen) ==
                JR_ERR_UNSERIALIZABLE);
        CHECK_C(bytes == NULL);
    }

    rnib_state_free_checked(s, mark);
}

/* ---- RN-I-B-N-13: aggregate zero-side-effect regression ---- */

static void test_n13_zero_side_effects(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    size_t baseline = j_gc_object_count(s);

    /* A barrage of corrupt images leaves the runtime untouched. */
    size_t len = 0;
    char* img = rnib_img_plain_module(&len);
    rnib_wr_u32((unsigned char*)img + 8, 7u);        /* version */
    rnib_expect_load(img, len, JR_ERR_BAD_VERSION);
    rnib_wr_u32((unsigned char*)img + 8, J_BC_FORMAT_VERSION_3);
    rnib_fix_checksum(img, len);
    rnib_wr_u32((unsigned char*)img + 16, 0xFFFFFFu); /* pool count */
    rnib_fix_checksum(img, len);
    rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
    img[len - 1] ^= 0xFF;                             /* checksum flip */
    rnib_expect_load(img, len, JR_ERR_BAD_ENCODING);
    CHECK_C(j_gc_object_count(s) == baseline);
    j_bc_free(img);

    /* A subsequent legal load/run works normally. */
    JValue mod = j_vm_module_new(s, rnib_strz(s, "Post"));
    j_root_push(s, &mod);
    JValue k[2] = {rnib_big_i64(s, 20), rnib_big_i64(s, 22)};
    uint32_t code[4];
    code[0] = j_vm_encode_op(JO_LOAD_LOCAL, 0);
    code[1] = j_vm_encode_op(JO_LOAD_LOCAL, 1);
    code[2] = j_vm_encode_op(JO_ADD, 0);
    code[3] = j_vm_encode_op(JO_RET, 0);
    JValue fn = rnib_fn_home(s, "add22", 2, 2, k, 2, code, 4, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);
    char* img2 = NULL;
    size_t len2 = 0;
    rnib_save_ok(s, mod, &img2, &len2);
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue mod2 = rnib_load_ok(s2, img2, len2);
    JValue add2 = rnib_mod_fn(s2, mod2, "add22");
    JValue args[2] = {rnib_big_i64(s2, 20), rnib_big_i64(s2, 22)};
    JValue out = rnib_sentinel();
    CHECK_C(j_vm_run(s2, add2, args, 2, &out) == JR_OK);
    rnib_expect_big_i64(s2, out, 42);

    j_bc_free(img2);
    j_rt_free(s2);
    rnib_state_free_checked(s, mark);
}

/* ---- RN-I-B-N-14: resource limits + abort-class API misuse ---- */

static void test_n14_limits(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    /* len > J_BC_MAX_IMAGE_BYTES -> RANGE before any parsing. The buffer
     * pointer is never dereferenced for this check. */
    char tiny[4] = {0, 0, 0, 0};
    JValue out = rnib_sentinel();
    CHECK_C(j_bc_load(s, tiny, (size_t)J_BC_MAX_IMAGE_BYTES + 1,
                      &out) == JR_ERR_RANGE);
    rnib_untouched(out);
    j_rt_free(s);
}

/* ---- child-process abort modes (RN-I-B-N-14 / contract 1.1 aborts) ---- */

static void abort_mode_load_null(void) {
    JState* s = j_rt_new();
    JValue out;
    (void)j_bc_load(s, NULL, 5, &out);               /* bytes NULL, len>0 */
    j_rt_free(s);
}

static void abort_mode_load_out_null(void) {
    JState* s = j_rt_new();
    char img[40];
    memcpy(img, J_BC_MAGIC, 8);
    (void)j_bc_load(s, img, sizeof img, NULL);       /* out NULL */
    j_rt_free(s);
}

static void abort_mode_save_out_null(void) {
    JState* s = j_rt_new();
    JValue mod = j_vm_module_new(s, rnib_strz(s, "A"));
    size_t len = 0;
    (void)j_bc_save(s, mod, NULL, &len);             /* out_bytes NULL */
    j_rt_free(s);
}

static void abort_mode_save_bad_module(void) {
    JState* s = j_rt_new();
    char* bytes = NULL;
    size_t len = 0;
    (void)j_bc_save(s, j_value_float(1.0), &bytes, &len);
    j_rt_free(s);
}

static void abort_mode_load_null_state(void) {
    char img[40];
    memcpy(img, J_BC_MAGIC, 8);
    JValue out;
    (void)j_bc_load(NULL, img, sizeof img, &out);    /* s NULL */
    (void)out;
}

int main(int argc, char* argv[]) {
    rnib_quiet_abort();
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1) {
        const char* m = argv[1];
        if (strcmp(m, "load-null") == 0) abort_mode_load_null();
        else if (strcmp(m, "load-out-null") == 0) abort_mode_load_out_null();
        else if (strcmp(m, "save-out-null") == 0) abort_mode_save_out_null();
        else if (strcmp(m, "save-bad-module") == 0)
            abort_mode_save_bad_module();
        else if (strcmp(m, "load-null-state") == 0)
            abort_mode_load_null_state();
        else {
            fprintf(stderr, "unknown mode '%s'\n", m);
            return 1;
        }
        return 0;                                    /* unreachable on abort */
    }

    test_n01_l0();
    test_n02_checksum();
    test_n03_l2();
    test_n04_refs();
    test_n05_flags_strings();
    test_n06_bigint();
    test_n07_fn_rules();
    test_n11_validate_eq();
    test_n08_names();
    test_n09_n10_structures();
    test_n12_unserializable();
    test_n13_zero_side_effects();
    test_n14_limits();
    {
        static const char* const modes[] = {
            "load-null", "load-out-null", "save-out-null",
            "save-bad-module", "load-null-state",
        };
        rnib_expect_aborts(argv[0], modes,
                           sizeof modes / sizeof modes[0],
                           "RN-I-B-N-14 bc API abort boundary");
    }
    return rnib_report("test_rnib_validate");
}
