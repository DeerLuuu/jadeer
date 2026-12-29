/* Independent verification: RN-I-B deep-chain load regression (t8 H1).
 *
 * The .jbc loader must handle >100k-deep LEGAL chains (tuples, throwable
 * cause chains, class base chains) and their cycle negatives without
 * stack overflow (t10 replaced the recursive walks with explicit
 * stacks/worklists). Images here are hand-assembled from the frozen
 * format (contract sections 2/3/4) 鈥?the same authoring channel the
 * contract sanctions for negatives 鈥?so the regression is fully
 * independent of the save path.
 *
 * Contract: docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md sections 3/4,
 * L10/L11 rules; H1 regression per t8 review. */
#include "rnib_check.h"



#define RNIB_DEEP_TUPLES   120000u
#define RNIB_DEEP_THROWN   120000u
#define RNIB_DEEP_CLASSES  5001u

/* ---- tuple-chain image:
 * [0]="M" [1]=MODULE [2]=NULL scalar [3..3+depth) 1-element tuples,
 * tuple_i -> tuple_{i-1} (tuple_0 -> the NULL scalar) ---- */
static char* rnib_deep_tuple_image(uint32_t depth, int self_loop_tail,
                                   size_t* out_len) {
    unsigned char* bodies = (unsigned char*)malloc((size_t)depth * 8);
    RnibHandRec* recs = (RnibHandRec*)malloc((size_t)(depth + 3) *
                                             sizeof(RnibHandRec));
    CHECK(bodies != NULL && recs != NULL);

    uint32_t name_bl = 0;
    unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
    uint32_t nullbl = 0;
    unsigned char* nullb = rnib_body_null(&nullbl);
    uint32_t modbl = 0;
    unsigned char* module = rnib_nmodule_body(0, &modbl);

    recs[0] = (RnibHandRec){0x04, nmod, name_bl};
    recs[1] = (RnibHandRec){0x09, module, modbl};
    recs[2] = (RnibHandRec){0x00, nullb, nullbl};
    for (uint32_t i = 0; i < depth; ++i) {
        unsigned char* b = bodies + (size_t)i * 8;
        uint32_t ref;
        if (i == 0) {
            ref = 2u;                            /* innermost: NULL scalar */
        } else {
            ref = 3 + (i - 1);                   /* previous tuple */
            if (self_loop_tail && i == depth - 1) ref = 3 + i;
        }
        rnib_wr_u32(b, 1u);                      /* one element */
        rnib_wr_u32(b + 4, ref);                 /* element ref */
        recs[3 + i] = (RnibHandRec){0x06, b, 8};
    }

    RnibHandOpts o = rnib_hand_opts(1);          /* root = module */
    char* img = rnib_hand_image(recs, depth + 3, o, out_len);
    free(nmod);
    free(nullb);
    free(module);
    free(bodies);
    free(recs);
    return img;
}

/* ---- throwable-cause-chain image:
 * [0]="M" [1]="E" [2]=CLASS [3]=MODULE [4..4+depth) throwables ---- */
static char* rnib_deep_throwable_image(uint32_t depth, int cycle_tail,
                                       size_t* out_len) {
    uint32_t name_bl = 0;
    unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
    uint32_t ebl = 0;
    unsigned char* ename = rnib_body_string("E", 1, &ebl);
    uint32_t cbl = 0;
    unsigned char* cbody = rnib_nclass_body(1, 0, &cbl);
    uint32_t modbl = 0;
    unsigned char* module = rnib_nmodule_body(0, &modbl);

    /* throwable body: subtype u8 + cls u32 + msg u32 + cause u32 = 13. */
    unsigned char* bodies = (unsigned char*)malloc((size_t)depth * 13);
    RnibHandRec* recs = (RnibHandRec*)malloc((size_t)(depth + 4) *
                                             sizeof(RnibHandRec));
    CHECK(bodies != NULL && recs != NULL);

    recs[0] = (RnibHandRec){0x04, nmod, name_bl};
    recs[1] = (RnibHandRec){0x04, ename, ebl};
    recs[2] = (RnibHandRec){0x09, cbody, cbl};
    recs[3] = (RnibHandRec){0x09, module, modbl};
    for (uint32_t i = 0; i < depth; ++i) {
        unsigned char* b = bodies + (size_t)i * 13;
        b[0] = 0x02;
        rnib_wr_u32(b + 1, 2u);                  /* shared class record */
        rnib_wr_u32(b + 5, 0xFFFFFFFFu);         /* no message */
        uint32_t cause;
        if (i == 0) {
            cause = 0xFFFFFFFFu;                 /* root cause: no cause */
        } else {
            cause = 4 + (i - 1);                 /* previous throwable */
            if (cycle_tail && i == depth - 1) cause = 4 + i;   /* self-loop */
        }
        rnib_wr_u32(b + 9, cause);
        recs[4 + i] = (RnibHandRec){0x09, b, 13};
    }

    RnibHandOpts o = rnib_hand_opts(3);          /* root = module */
    char* img = rnib_hand_image(recs, depth + 4, o, out_len);
    free(nmod);
    free(ename);
    free(cbody);
    free(module);
    free(bodies);
    free(recs);
    return img;
}

/* ---- class-base-chain image:
 * [0]="M" [1]="C" [2]=MODULE [3..3+depth) classes ---- */
static char* rnib_deep_class_image(uint32_t depth, int cycle_tail,
                                   size_t* out_len) {
    uint32_t name_bl = 0;
    unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
    uint32_t cbl = 0;
    unsigned char* cname = rnib_body_string("C", 1, &cbl);
    uint32_t modbl = 0;
    unsigned char* module = rnib_nmodule_body(0, &modbl);

    /* class body: subtype + name u32 + base u32 + nfields u32 + flags u8
     * + trait/ifaces/method/static counts = 30 bytes (all extras empty). */
    unsigned char* bodies = (unsigned char*)malloc((size_t)depth * 30);
    RnibHandRec* recs = (RnibHandRec*)malloc((size_t)(depth + 3) *
                                             sizeof(RnibHandRec));
    CHECK(bodies != NULL && recs != NULL);

    recs[0] = (RnibHandRec){0x04, nmod, name_bl};
    recs[1] = (RnibHandRec){0x04, cname, cbl};
    recs[2] = (RnibHandRec){0x09, module, modbl};
    for (uint32_t i = 0; i < depth; ++i) {
        unsigned char* b = bodies + (size_t)i * 30;
        memset(b, 0, 30);
        b[0] = 0x01;
        rnib_wr_u32(b + 1, 1u);                  /* shared name record */
        uint32_t base;
        if (i == 0) {
            base = 0xFFFFFFFFu;                  /* root class */
        } else {
            base = 3 + (i - 1);                  /* previous class */
            if (cycle_tail && i == depth - 1) base = 3 + i;    /* self-loop */
        }
        rnib_wr_u32(b + 5, base);
        /* own_field_count u32 = 0 (at +9), flags u8 = 0 (+13),
         * trait/ifaces/method/static counts all 0 (+14..+30). */
        recs[3 + i] = (RnibHandRec){0x09, b, 30};
    }

    RnibHandOpts o = rnib_hand_opts(2);          /* root = module */
    char* img = rnib_hand_image(recs, depth + 3, o, out_len);
    free(nmod);
    free(cname);
    free(module);
    free(bodies);
    free(recs);
    return img;
}

/* ---- deep-chain load positives + cycle negatives (H1 regression) ---- */

static void test_deep_tuple_chain(void) {
    size_t len = 0;
    char* img = rnib_deep_tuple_image(RNIB_DEEP_TUPLES, 0, &len);
    CHECK_C(len > 32);

    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue mod = rnib_sentinel();
        CHECK_C(j_bc_load(s, img, len, &mod) == JR_OK);
        CHECK_C(mod.tag == JV_OBJECT);
        /* The chain is unrooted garbage after load: reclaim check. */
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* Self-loop tail at full depth -> immutable cycle -> rejected. */
    {
        size_t clen = 0;
        char* cimg = rnib_deep_tuple_image(RNIB_DEEP_TUPLES, 1, &clen);
        rnib_expect_load(cimg, clen, JR_ERR_BAD_ENCODING);
        j_bc_free(cimg);
    }
    /* Small explicit 2-cycle -> rejected. */
    {
        uint32_t refs_a[1] = {2};                /* A -> B */
        uint32_t refs_b[1] = {1};                /* B -> A */
        uint32_t abl = 0;
        unsigned char* ab = rnib_body_refs(0x06, refs_a, 1, &abl);
        uint32_t bbl2 = 0;
        unsigned char* bb = rnib_body_refs(0x06, refs_b, 1, &bbl2);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(0, &modbl);
        RnibHandRec recs[4] = {
            {0x04, nmod, name_bl},
            {0x06, ab, abl},
            {0x06, bb, bbl2},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(1);
        size_t clen = 0;
        char* cimg = rnib_hand_image(recs, 4, o, &clen);
        rnib_expect_load(cimg, clen, JR_ERR_BAD_ENCODING);
        j_bc_free(cimg);
        free(ab);
        free(bb);
    }
    j_bc_free(img);
}

static void test_deep_throwable_chain(void) {
    size_t len = 0;
    char* img = rnib_deep_throwable_image(RNIB_DEEP_THROWN, 0, &len);

    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue mod = rnib_sentinel();
        CHECK_C(j_bc_load(s, img, len, &mod) == JR_OK);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* Cause cycle at full depth -> rejected. */
    {
        size_t clen = 0;
        char* cimg = rnib_deep_throwable_image(RNIB_DEEP_THROWN, 1, &clen);
        rnib_expect_load(cimg, clen, JR_ERR_BAD_ENCODING);
        j_bc_free(cimg);
    }
    /* Small 2-throwable cause cycle -> rejected. */
    {
        uint32_t cbl = 0;
        unsigned char* cb = rnib_nclass_body(0, 0, &cbl);
        uint32_t t1bl = 0;
        unsigned char* t1 = rnib_body_throwable(1, 0xFFFFFFFFu, 4, &t1bl);
        uint32_t t2bl = 0;
        unsigned char* t2 = rnib_body_throwable(1, 0xFFFFFFFFu, 5, &t2bl);
        uint32_t name_bl = 0;
        unsigned char* nmod = rnib_body_string("M", 1, &name_bl);
        uint32_t cname_bl = 0;
        unsigned char* cname = rnib_body_string("E", 1, &cname_bl);
        uint32_t modname_bl = 0;
        unsigned char* nmodname = rnib_body_string("M2", 2, &modname_bl);
        uint32_t modbl = 0;
        unsigned char* module = rnib_nmodule_body(5, &modbl);
        RnibHandRec recs[7] = {
            {0x04, nmod, name_bl},
            {0x04, cname, cname_bl},
            {0x09, cb, cbl},
            {0x09, t1, t1bl},
            {0x09, t2, t2bl},
            {0x04, nmodname, modname_bl},
            {0x09, module, modbl},
        };
        RnibHandOpts o = rnib_hand_opts(5);
        size_t clen = 0;
        char* cimg = rnib_hand_image(recs, 7, o, &clen);
        rnib_expect_load(cimg, clen, JR_ERR_BAD_ENCODING);
        j_bc_free(cimg);
        free(cb);
        free(t1);
        free(t2);
    }
    j_bc_free(img);
}

static void test_deep_class_chain(void) {
    size_t len = 0;
    char* img = rnib_deep_class_image(RNIB_DEEP_CLASSES, 0, &len);

    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        JValue mod = rnib_sentinel();
        CHECK_C(j_bc_load(s, img, len, &mod) == JR_OK);
        j_gc_collect(s);
        CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
        j_rt_free(s);
    }

    /* Base ring at full depth -> rejected. */
    {
        size_t clen = 0;
        char* cimg = rnib_deep_class_image(RNIB_DEEP_CLASSES, 1, &clen);
        rnib_expect_load(cimg, clen, JR_ERR_BAD_ENCODING);
        j_bc_free(cimg);
    }
    /* Small 2-class base ring -> rejected. */
    {
        uint32_t abl = 0;
        unsigned char* ab = rnib_body_class(0, 3, NULL, 0, 0, NULL, 0,
                                            NULL, 0, NULL, 0, NULL, 0,
                                            &abl);
        uint32_t bbl = 0;
        unsigned char* bb = rnib_body_class(1, 2, NULL, 0, 0, NULL, 0,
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
        size_t clen = 0;
        char* cimg = rnib_hand_image(recs, 6, o, &clen);
        rnib_expect_load(cimg, clen, JR_ERR_BAD_ENCODING);
        j_bc_free(cimg);
        free(ab);
        free(bb);
    }
    j_bc_free(img);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("rnib deep: tuple_chain\n"); test_deep_tuple_chain();
    printf("rnib deep: throwable_chain\n"); test_deep_throwable_chain();
    printf("rnib deep: class_chain\n"); test_deep_class_chain();
    return rnib_report("test_rnib_deep");
}
