/* Independent RN-J verification: .jbc format unit layer — minimal
 * version emission, v2 HOST record framing (tag | u32 body_len=4 |
 * u32 name_ref -> STRING), load-time binding with zero side effects,
 * roundtrip identity convergence, duplicate same-name records, and the
 * version compatibility matrix (contract
 * docs/JADEER_HOST_BUILTINS_CONTRACT.md 3/12, RN-J-P-04/05/06/12,
 * RN-J-N-02, RN-J-N-09 in-process forms). */
#include "rnj_check.h"

/* Minimal runnable payload: #0 "m" #1 "f" #2 fn(RET) #3 module (frozen
 * record grammar, RN-I-B section 4). */
static void rnj_min_payload(RnjBuf* b) {
    static const unsigned char str_m[] = {0x01, 0x00, 0x00, 0x00, 'm'};
    static const unsigned char str_f[] = {0x01, 0x00, 0x00, 0x00, 'f'};
    unsigned char fn[29];
    unsigned char module[17];
    memset(fn, 0, sizeof fn);
    fn[0] = 1;                                      /* name ref #1 */
    fn[17] = 1; fn[18] = 0; fn[19] = 0; fn[20] = 0; /* code_len = 1 */
    fn[21] = 0x00; fn[22] = 0x00; fn[23] = 0x00; fn[24] = 0x14; /* RET */
    fn[25] = 0; fn[26] = 0; fn[27] = 0; fn[28] = 0; /* ex_count = 0 */
    memset(module, 0, sizeof module);
    module[0] = 0x03;                               /* module subtype */
    module[5] = 1; module[6] = 0; module[7] = 0; module[8] = 0;
    module[9] = 2; module[10] = 0; module[11] = 0; module[12] = 0;
    rnj_rec(b, 0x04, str_m, 5);
    rnj_rec(b, 0x04, str_f, 5);
    rnj_rec(b, 0x0A, fn, 29);
    rnj_rec(b, 0x09, module, 17);
}

/* Minimal payload + one STRING (#4) + one HOST_* record (#5, ref #4). */
static void rnj_host_payload(RnjBuf* b, unsigned char tag, const char* name) {
    unsigned char strrec[5 + 64];
    unsigned char host[4];
    uint32_t nlen = (uint32_t)strlen(name);
    rnj_min_payload(b);
    strrec[0] = (unsigned char)(nlen & 0xFFu);
    strrec[1] = (unsigned char)((nlen >> 8) & 0xFFu);
    strrec[2] = 0;
    strrec[3] = 0;
    memcpy(strrec + 4, name, nlen);
    rnj_rec(b, 0x04, strrec, 4u + nlen);
    host[0] = 4; host[1] = 0; host[2] = 0; host[3] = 0;
    rnj_rec(b, tag, host, 4);
}

/* Builder image of a module whose main references fs.read_text. */
static void rnj_builtin_image(JState* s, char** out, size_t* out_len) {
    size_t mark = j_root_mark(s);
    JValue mod = j_vm_module_new(s, rnj_strz(s, "bindmod"));
    JValue consts[2];
    uint32_t code[5];
    JValue fn;
    j_root_push(s, &mod);
    consts[0] = rnj_bind(s, "fs.read_text");
    consts[1] = rnj_strz(s, "unused.txt");
    code[0] = rnj_u(JO_LOAD_CONST, 0);
    code[1] = rnj_u(JO_LOAD_CONST, 1);
    code[2] = rnj_u(JO_CALL, 1);
    code[3] = rnj_u(JO_POP, 0);
    code[4] = rnj_u(JO_RET, 0);
    fn = rnj_fn(s, "main", 0, 0, consts, 2, code, 5);
    rnj_add(s, mod, fn);
    CHECK(j_bc_save(s, mod, out, out_len) == JR_OK);
    j_root_restore(s, mark);
}

int main(int argc, char** argv) {
    JState* s = j_rt_new();
    char path[300];
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    (void)argc;
    (void)argv;
    j_host_builtins_set(s, J_HOST_SET_CORE);

    /* ---- P-04: minimal version emission + framing white-box ---- */
    {
        char* img = NULL;
        size_t len = 0;
        {
            JState* v1 = j_rt_new();
            size_t mark = j_root_mark(v1);
            JValue mod = j_vm_module_new(v1, rnj_strz(v1, "plain"));
            JValue consts[1];
            uint32_t code[1];
            JValue fn;
            j_root_push(v1, &mod);
            consts[0] = j_bigint_from_i64(v1, 9);
            code[0] = rnj_u(JO_RET, 0);
            fn = rnj_fn(v1, "main", 0, 0, consts, 1, code, 1);
            rnj_add(v1, mod, fn);
            CHECK(j_bc_save(v1, mod, &img, &len) == JR_OK);
            j_root_restore(v1, mark);
            j_rt_free(v1);
        }
        CHECK_C(rnj_rd_u32((const unsigned char*)img + 8) == 1u);
        free(img);
    }
    {
        JValue mod;
        JValue consts[2];
        uint32_t code[5];
        JValue fn;
        size_t mark = j_root_mark(s);
        mod = j_vm_module_new(s, rnj_strz(s, "hostmod"));
        j_root_push(s, &mod);
        consts[0] = rnj_bind(s, "fs.read_text");
        consts[1] = rnj_bind_cls(s, "HostError");
        code[0] = rnj_u(JO_LOAD_CONST, 0);
        code[1] = rnj_u(JO_LOAD_CONST, 1);
        code[2] = rnj_u(JO_RET, 0);
        fn = rnj_fn(s, "main", 0, 0, consts, 2, code, 3);
        rnj_add(s, mod, fn);
        {
            char* img = NULL;
            char* img2 = NULL;
            size_t len = 0;
            size_t len2 = 0;
            const unsigned char* p;
            size_t off;
            uint32_t pool;
            int saw_builtin = 0;
            int saw_class = 0;
            CHECK(j_bc_save(s, mod, &img, &len) == JR_OK);
            CHECK_C(rnj_rd_u32((const unsigned char*)img + 8) == 2u);
            CHECK(j_bc_save(s, mod, &img2, &len2) == JR_OK);
            CHECK_C(len == len2 && memcmp(img, img2, len) == 0);
            p = (const unsigned char*)img;
            pool = rnj_rd_u32(p + 16);
            off = 32;
            for (uint32_t k = 0; k < pool; ++k) {
                unsigned char tag = p[off];
                uint32_t blen = rnj_rd_u32(p + off + 1);
                if (tag == 0x0C || tag == 0x0D) {
                    uint32_t nref = rnj_rd_u32(p + off + 5);
                    size_t q = 32;
                    int hit = 0;
                    CHECK_C(blen == 4u);
                    for (uint32_t m = 0; m < pool; ++m) {
                        uint32_t qlen = rnj_rd_u32(p + q + 1);
                        if (m == nref) {
                            uint32_t slen;
                            CHECK_C(p[q] == 0x04);
                            slen = rnj_rd_u32(p + q + 5);
                            if (tag == 0x0C) {
                                CHECK_C(slen == 12);
                                CHECK_C(memcmp(p + q + 9, "fs.read_text",
                                               12) == 0);
                                saw_builtin = 1;
                            } else {
                                CHECK_C(slen == 9);
                                CHECK_C(memcmp(p + q + 9, "HostError",
                                               9) == 0);
                                saw_class = 1;
                            }
                            hit = 1;
                        }
                        q += 5 + qlen;
                    }
                    CHECK_C(hit);
                }
                off += 5 + blen;
            }
            CHECK_C(saw_builtin && saw_class);
            free(img);
            free(img2);
        }
        j_root_restore(s, mark);
    }

    /* ---- P-12/N-02: binding at load; miss is zero-side-effect ---- */
    {
        JState* builder = j_rt_new();
        char* img = NULL;
        size_t len = 0;
        j_host_builtins_set(builder, J_HOST_SET_CORE);
        rnj_builtin_image(builder, &img, &len);
        {
            JState* bad = j_rt_new();
            size_t count = j_gc_object_count(bad);
            JValue mod = j_value_float(-1.0);
            CHECK_C(j_bc_load(bad, img, len, &mod) == JR_ERR_MISSING_BUILTIN);
            CHECK_C(mod.tag == JV_FLOAT);
            CHECK_C(j_gc_object_count(bad) == count);
            j_host_builtins_set(bad, J_HOST_SET_NONE);
            mod = j_value_float(-1.0);
            CHECK_C(j_bc_load(bad, img, len, &mod) == JR_ERR_MISSING_BUILTIN);
            j_rt_free(bad);
        }
        {
            JState* good = j_rt_new();
            JValue mod = j_value_null();
            JValue mainf;
            j_host_builtins_set(good, J_HOST_SET_CORE);
            CHECK_C(j_bc_load(good, img, len, &mod) == JR_OK);
            mainf = j_vm_module_find_function(good, mod,
                                              rnj_strz(good, "main"));
            /* the pool already holds the registry binding pre-call */
            CHECK_C(j_vm_function_const_at(good, mainf, 0).as.ptr ==
                    rnj_bind(good, "fs.read_text").as.ptr);
            j_rt_free(good);
        }
        j_bc_free(img);
        j_rt_free(builder);
    }

    /* ---- P-05: roundtrip; HOST identity converges, classes rebuild ---- */
    {
        JValue mod;
        JValue consts[3];
        uint32_t code[1];
        JValue fn;
        size_t mark = j_root_mark(s);
        JValue arr = j_array_new(s);
        char* img = NULL;
        char* reimg = NULL;
        size_t len = 0;
        size_t relen = 0;
        JValue mod2 = j_value_null();
        mod = j_vm_module_new(s, rnj_strz(s, "rtmod"));
        j_root_push(s, &mod);
        j_root_push(s, &arr);
        j_array_push(s, arr, rnj_bind_cls(s, "HostNotFound"));
        j_array_push(s, arr, rnj_bind(s, "fs.read_text"));
        consts[0] = arr;
        consts[1] = rnj_class(s, "Plain", j_value_null());
        consts[2] = rnj_bind(s, "stdout.write");
        code[0] = rnj_u(JO_RET, 0);
        fn = rnj_fn(s, "main", 0, 0, consts, 3, code, 1);
        rnj_add(s, mod, fn);
        CHECK(j_bc_save(s, mod, &img, &len) == JR_OK);
        CHECK_C(j_bc_load(s, img, len, &mod2) == JR_OK);
        CHECK(j_bc_save(s, mod2, &reimg, &relen) == JR_OK);
        CHECK_C(relen == len && memcmp(reimg, img, len) == 0);
        {
            JValue mainf = j_vm_module_find_function(s, mod2,
                                                     rnj_strz(s, "main"));
            JValue arr2 = j_vm_function_const_at(s, mainf, 0);
            CHECK_C(j_array_get(s, arr2, 0).as.ptr ==
                    rnj_bind_cls(s, "HostNotFound").as.ptr);
            CHECK_C(j_array_get(s, arr2, 1).as.ptr ==
                    rnj_bind(s, "fs.read_text").as.ptr);
            CHECK_C(j_vm_function_const_at(s, mainf, 2).as.ptr ==
                    rnj_bind(s, "stdout.write").as.ptr);
        }
        free(img);
        free(reimg);
        j_root_restore(s, mark);
    }

    /* ---- crafted duplicates + version matrix (N-09 in-process) ---- */
    {
        /* two HOST_BUILTIN("fs.read_text") records (#5/#6) referenced by
         * fn consts converge to one registry handle (contract 3.2) */
        RnjBuf p;
        unsigned char fnr[37];
        unsigned char modr[17];
        unsigned char host[4];
        static const unsigned char str_m[5] = {1, 0, 0, 0, 'm'};
        static const unsigned char str_f[5] = {1, 0, 0, 0, 'f'};
        static const unsigned char str_name[16] = {12, 0, 0, 0, 'f', 's',
                                                   '.', 'r', 'e', 'a', 'd',
                                                   '_', 't', 'e', 'x', 't'};
        JValue mod = j_value_null();
        JValue mainf;
        memset(&p, 0, sizeof p);
        memset(fnr, 0, sizeof fnr);
        fnr[0] = 1;
        fnr[13] = 2;         /* const_count = 2 */
        fnr[17] = 5;         /* const[0] -> HOST #5 */
        fnr[21] = 6;         /* const[1] -> HOST #6 */
        fnr[25] = 1;         /* code_len */
        fnr[29] = 0x00; fnr[30] = 0x00; fnr[31] = 0x00; fnr[32] = 0x14;
        memset(modr, 0, sizeof modr);
        modr[0] = 0x03;
        modr[5] = 1;
        modr[9] = 2;
        rnj_rec(&p, 0x04, str_m, 5);            /* #0 */
        rnj_rec(&p, 0x04, str_f, 5);            /* #1 */
        rnj_rec(&p, 0x0A, fnr, 37);             /* #2 */
        rnj_rec(&p, 0x09, modr, 17);            /* #3 */
        rnj_rec(&p, 0x04, str_name, 16);        /* #4 */
        host[0] = 4; host[1] = 0; host[2] = 0; host[3] = 0;
        rnj_rec(&p, 0x0C, host, 4);             /* #5 */
        rnj_rec(&p, 0x0C, host, 4);             /* #6 */
        rnj_temp("_dup.jbc", path, sizeof path);
        rnj_write_crafted(path, 2u, 7u, 3u, &p);
        {
            char* bytes = NULL;
            size_t blen = 0;
            JValue b = rnj_bind(s, "fs.read_text");
            JValue c0;
            JValue c1;
            rnj_read_file(path, &bytes, &blen);
            {
                JResult lr = j_bc_load(s, bytes, blen, &mod);
                CHECK_C(lr == JR_OK);
            }
            mainf = j_vm_module_find_function(s, mod, rnj_strz(s, "f"));
            c0 = j_vm_function_const_at(s, mainf, 0);
            c1 = j_vm_function_const_at(s, mainf, 1);
            CHECK_C(c0.tag == JV_FUNCTION && c1.tag == JV_FUNCTION);
            CHECK_C(c0.as.ptr == c1.as.ptr && c0.as.ptr == b.as.ptr);
            free(bytes);
        }
        remove(path);
        free(p.data);
    }
    {
        /* matrix: v2 plain runs; v1+0x0C -> BAD_ENCODING; v3 and v2
         * name_ref->BOOL -> rejected */
        int variant;
        for (variant = 0; variant < 4; ++variant) {
            RnjBuf p;
            char* bytes = NULL;
            size_t blen = 0;
            JValue mod = j_value_float(-1.0);
            JResult expect;
            uint32_t version = 2u;
            uint32_t pool = 4u;
            uint32_t root = 3u;
            memset(&p, 0, sizeof p);
            if (variant == 0) {
                rnj_min_payload(&p);
                expect = JR_OK;
            } else if (variant == 1) {
                rnj_host_payload(&p, 0x0C, "fs.read_text");
                version = 1u; /* v1 header declaring 0x0C */
                pool = 6u;
                expect = JR_ERR_BAD_ENCODING;
            } else if (variant == 2) {
                rnj_min_payload(&p);
                version = 3u;
                expect = JR_ERR_BAD_VERSION;
            } else {
                unsigned char str_f[] = {0x01, 0x00, 0x00, 0x00, 'f'};
                unsigned char boolt[1];
                unsigned char fn[29];
                unsigned char module[17];
                unsigned char host[4];
                boolt[0] = 1;
                memset(fn, 0, sizeof fn);
                fn[0] = 2;
                fn[17] = 1;
                fn[24] = 0x14;
                memset(module, 0, sizeof module);
                module[0] = 0x03;
                module[1] = 1;
                module[5] = 1;
                module[9] = 3;
                rnj_rec(&p, 0x01, boolt, 1);         /* #0 BOOL */
                rnj_rec(&p, 0x04, str_f, 5);         /* #1 "f" */
                rnj_rec(&p, 0x04, str_f, 5);         /* #2 "f" */
                rnj_rec(&p, 0x0A, fn, 29);           /* #3 fn */
                rnj_rec(&p, 0x09, module, 17);       /* #4 module */
                host[0] = 0; host[1] = 0; host[2] = 0; host[3] = 0;
                rnj_rec(&p, 0x0C, host, 4);          /* #5 ref -> BOOL */
                pool = 6u;
                root = 4u;
                expect = JR_ERR_BAD_ENCODING;
            }
            rnj_temp("_m.jbc", path, sizeof path);
            rnj_write_crafted(path, version, pool, root, &p);
            free(p.data);
            rnj_read_file(path, &bytes, &blen);
            CHECK_C(j_bc_load(s, bytes, blen, &mod) == expect);
            (void)mod;
            free(bytes);
            remove(path);
        }
    }

    j_gc_collect(s);
    j_rt_free(s);
    return rnj_report("rnj format");
}
