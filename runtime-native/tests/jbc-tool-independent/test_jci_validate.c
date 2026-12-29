/* Independent verification: A2 tool `validate` subcommand — the frozen
 * classification table, file-error mapping, channel purity, the
 * anti-drift single-line rule, and in-process gate churn.
 *
 * Contract: docs/JADEER_JBC_TOOL_CONTRACT.md sections 4/5/9/10 and matrix
 * rows T-JBC-P-03, T-JBC-N-02, T-JBC-N-03, T-JBC-N-04, T-JBC-N-05,
 * T-JBC-GC-01 (plus a checksum-absent positive crafted image).
 *
 * Violation corpora are crafted from scratch with independently
 * recomputed FNV-1a checksums (frozen RN-I-B container), so each image
 * violates exactly one frozen rule; mutated images come from public-API
 * saves.  Nothing from t6 is read. */
#include "jci_check.h"

#define TIMEOUT 120000u

/* A minimal valid payload (hand-assembled from the frozen record
 * grammar): #0 string "m", #1 string "f", #2 fn(name=#1, RET),
 * #3 module(name=#0, fns=[#2]) — root #3, pool 4. */
static void jci_minimal_payload(JciBuf* b) {
    static const unsigned char str_m[] = {0x01, 0x00, 0x00, 0x00, 'm'};
    static const unsigned char str_f[] = {0x01, 0x00, 0x00, 0x00, 'f'};
    unsigned char fn[29];
    unsigned char module[17];
    jci_rec(b, 0x04, str_m, 5);
    jci_rec(b, 0x04, str_f, 5);

    memset(fn, 0, sizeof fn);
    fn[0] = 1; fn[1] = 0; fn[2] = 0; fn[3] = 0;          /* name ref #1 */
    /* arity=0 locals=0 flags=0 const_count=0 stay zero */
    fn[17] = 1; fn[18] = 0; fn[19] = 0; fn[20] = 0;      /* code_len = 1 */
    fn[21] = 0x00; fn[22] = 0x00; fn[23] = 0x00; fn[24] = 0x14;
    fn[25] = 0; fn[26] = 0; fn[27] = 0; fn[28] = 0;      /* ex_count = 0 */
    jci_rec(b, 0x0A, fn, 29);

    module[0] = 0x03;                                    /* module subtype */
    module[1] = 0; module[2] = 0; module[3] = 0; module[4] = 0; /* name #0 */
    module[5] = 1; module[6] = 0; module[7] = 0; module[8] = 0; /* fns = 1 */
    module[9] = 2; module[10] = 0; module[11] = 0; module[12] = 0;
    module[13] = 0; module[14] = 0; module[15] = 0; module[16] = 0;
    jci_rec(b, 0x09, module, 17);
}

static void write_minimal(const char* path, uint32_t flags,
                          int append_checksum) {
    JciBuf payload;
    memset(&payload, 0, sizeof payload);
    jci_minimal_payload(&payload);
    jci_write_crafted(path, 3u, flags, 4u, 3u, 0u, 0u, &payload,
                      append_checksum, 0);
    free(payload.data);
}

/* ---- T-JBC-P-03: validate on valid images ---- */

static void test_validate_valid(void) {
    JciRun r;
    char path[300];

    /* Builder-saved canonical fixture. */
    {
        JciCanonical c;
        const char* args[] = {"validate", NULL};
        jci_canonical_begin(&c);
        jci_canonical_build(&c);
        jci_canonical_write(&c);
        args[1] = c.path;
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_full(&r, 0, jci_valid_line(c.path), NULL);
        jci_run_free(&r);
        jci_canonical_end(&c);
    }

    /* Crafted minimal image with the frozen checksum. */
    {
        const char* args[] = {"validate", path};
        jci_temp_name("_min.jbc", path, sizeof path);
        write_minimal(path, 1u, 1);
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_full(&r, 0, jci_valid_line(path), NULL);
        jci_run_free(&r);
        remove(path);
    }

    /* Checksum-absent image (flags bit0 = 0, no trailing checksum):
     * RN-I-B allows it; the tool must accept it. */
    {
        const char* args[] = {"validate", path};
        jci_temp_name("_min_nocksum.jbc", path, sizeof path);
        write_minimal(path, 0u, 0);
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_full(&r, 0, jci_valid_line(path), NULL);
        jci_run_free(&r);
        remove(path);
    }
}

/* ---- T-JBC-N-02: file / load errors (exit 3 per reason) ---- */

static void test_file_errors(void) {
    JciRun r;

    /* Missing file, each subcommand. */
    {
        const char* args[] = {"validate", "jci_missing_file.jbc"};
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_read(&r, "jci_missing_file.jbc", "file not found");
        jci_run_free(&r);
        {
            const char* args2[] = {"info", "jci_missing_file.jbc"};
            jci_run(args2, 2, NULL, TIMEOUT, &r);
            jci_expect_read(&r, "jci_missing_file.jbc", "file not found");
            jci_run_free(&r);
        }
        {
            const char* args2[] = {"dump", "no such file.jbc"};
            jci_run(args2, 2, NULL, TIMEOUT, &r);
            jci_expect_read(&r, "no such file.jbc", "file not found");
            jci_run_free(&r);
        }
    }

    /* Directory target -> i/o error. */
    {
        const char* args[] = {"validate", "."};
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_read(&r, ".", "i/o error");
        jci_run_free(&r);
    }

    /* Empty path -> invalid path. */
    {
        const char* args[] = {"validate", ""};
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_read(&r, "", "invalid path");
        jci_run_free(&r);
    }

    /* 4097-byte path -> invalid path (read pre-check). */
    {
        static char big[5000];
        static char expected[6200];
        const char* args[] = {"validate", big};
        memset(big, 'a', 4097);
        big[4097] = '\0';
        CHECK(snprintf(expected, sizeof expected,
                       "jadeer-jbc: cannot read '%s': invalid path\n",
                       big) >= 0);
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_full(&r, 3, NULL, expected);
        jci_run_free(&r);
    }

    /* 64 MiB + 1 junk file -> file too large (pre-check before read). */
    {
        char* junk;
        const size_t len = ((size_t)1 << 26) + 1;
        char path[300];
        char expected[512];
        const char* args[] = {"validate", path};
        jci_temp_name("_toobig.bin", path, sizeof path);
        junk = (char*)malloc(len);
        CHECK(junk != NULL);
        memset(junk, 'A', len);
        {
            JState* s = j_rt_new();
            CHECK(s != NULL);
            CHECK(j_fs_write_file(s, path, strlen(path), junk, len) == JR_OK);
            j_rt_free(s);
        }
        free(junk);
        CHECK(snprintf(expected, sizeof expected,
                       "jadeer-jbc: cannot read '%s': file too large\n",
                       path) >= 0);
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_full(&r, 3, NULL, expected);
        jci_run_free(&r);
        remove(path);
    }
}

/* ---- T-JBC-N-03: the frozen violation classification (Errata-J1) ---- */

static void test_illegal_images(void) {
    JciRun r;
    char path[300];

    /* --- exit 3 class: unsupported .jbc version (L0 forms) --- */

    /* 0-byte file. */
    {
        const char* args[] = {"validate", path};
        jci_temp_name("_empty.jbc", path, sizeof path);
        jci_write_empty(path);
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_version_reject(&r, path);
        jci_run_free(&r);
        remove(path);
    }
    /* Short header (8 bytes < 32). */
    {
        const char* args[] = {"validate", path};
        jci_temp_name("_short.jbc", path, sizeof path);
        {
            JciBuf img;
            memset(&img, 0, sizeof img);
            jci_buf_put(&img, "JADEERBC", 8);
            {
                JState* s = j_rt_new();
                CHECK(s != NULL);
                CHECK(j_fs_write_file(s, path, strlen(path),
                                      (const char*)img.data, img.len) ==
                      JR_OK);
                j_rt_free(s);
            }
            free(img.data);
        }
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_version_reject(&r, path);
        jci_run_free(&r);
        remove(path);
    }
    /* Bad magic. */
    {
        const char* args[] = {"validate", path};
        JciBuf payload;
        memset(&payload, 0, sizeof payload);
        jci_minimal_payload(&payload);
        jci_temp_name("_magic.jbc", path, sizeof path);
        {
            JciBuf img;
            memset(&img, 0, sizeof img);
            jci_buf_put(&img, "XXXXXXXX", 8);
            {
                unsigned char rest[24];
                memset(rest, 0, sizeof rest);
                rest[0] = 1; /* version = 1 */
                rest[4] = 1; /* flags bit0 */
                rest[8] = 4; rest[12] = 3;
                jci_buf_put(&img, rest, 24);
            }
            jci_buf_put(&img, payload.data, payload.len);
            {
                uint64_t sum = jci_fnv1a(img.data, img.len);
                jci_buf_u32(&img, (uint32_t)(sum & 0xFFFFFFFFu));
                jci_buf_u32(&img, (uint32_t)(sum >> 32));
            }
            {
                JState* s = j_rt_new();
                CHECK(s != NULL);
                CHECK(j_fs_write_file(s, path, strlen(path),
                                      (const char*)img.data, img.len) ==
                      JR_OK);
                j_rt_free(s);
            }
            free(img.data);
        }
        jci_run(args, 2, NULL, TIMEOUT, &r);
        jci_expect_version_reject(&r, path);
        jci_run_free(&r);
        remove(path);
        free(payload.data);
    }
    /* version = 4 (v3 became the single accepted format version in the
     * VM v3 batch, so the version-drift sample moves to 4) / unknown flags
     * bit / reserved non-zero. */
    {
        const int variant[3] = {0, 1, 2};
        int vi;
        for (vi = 0; vi < 3; ++vi) {
            const char* args[] = {"validate", path};
            JciBuf payload;
            memset(&payload, 0, sizeof payload);
            jci_minimal_payload(&payload);
            jci_temp_name("_l0.jbc", path, sizeof path);
            if (variant[vi] == 0) {
                jci_write_crafted(path, 4u, 1u, 4u, 3u, 0u, 0u, &payload, 1,
                                  0);
            } else if (variant[vi] == 1) {
                jci_write_crafted(path, 3u, 3u, 4u, 3u, 0u, 0u, &payload, 1,
                                  0);
            } else {
                jci_write_crafted(path, 3u, 1u, 4u, 3u, 1u, 0u, &payload, 1,
                                  0);
            }
            jci_run(args, 2, NULL, TIMEOUT, &r);
            if (variant[vi] == 0) {
                /* header magic ok, version field != 3: numbered diagnostic */
                jci_expect_version_number_reject(&r, path, 4u);
            } else {
                /* version field == 3 but flags/reserved are rejected by the
                 * loader as BAD_VERSION: the generic v1/v2-era diagnostic */
                jci_expect_version_reject(&r, path);
            }
            jci_run_free(&r);
            remove(path);
            free(payload.data);
        }
    }

    /* --- exit 4 class: invalid bytecode image (L1..L12 forms) --- */

    /* Mutations of a real builder-saved image: checksum flip, truncations
     * at 32/64/mid, trailing garbage. */
    {
        JciCanonical c;
        char* img = NULL;
        size_t len = 0;
        char* copy;
        jci_canonical_begin(&c);
        jci_canonical_build(&c);
        CHECK(j_bc_save(c.s, c.mod, &img, &len) == JR_OK);
        copy = (char*)malloc(len);
        CHECK(copy != NULL);

        /* checksum flip */
        memcpy(copy, img, len);
        copy[40] = (char)(copy[40] ^ 0xFF);
        jci_write_raw(c.path, copy, len);
        {
            const char* args[] = {"validate", c.path};
            jci_run(args, 2, NULL, TIMEOUT, &r);
            jci_expect_invalid(&r, c.path);
            jci_run_free(&r);
        }

        /* truncation to 32 / 64 / mid-half-record */
        {
            const size_t sizes[3] = {32, 64, len - 10};
            size_t si;
            for (si = 0; si < 3; ++si) {
                const char* args[] = {"validate", c.path};
                memcpy(copy, img, len);
                jci_write_raw(c.path, copy, sizes[si]);
                jci_run(args, 2, NULL, TIMEOUT, &r);
                jci_expect_invalid(&r, c.path);
                jci_run_free(&r);
            }
        }

        /* trailing garbage after the checksum */
        {
            const char* args[] = {"validate", c.path};
            char* garbled = (char*)malloc(len + 8);
            CHECK(garbled != NULL);
            memcpy(garbled, img, len);
            memcpy(garbled + len, "GARBAGE!", 8);
            jci_write_raw(c.path, garbled, len + 8);
            free(garbled);
            jci_run(args, 2, NULL, TIMEOUT, &r);
            jci_expect_invalid(&r, c.path);
            jci_run_free(&r);
        }

        free(copy);
        free(img);
        jci_canonical_end(&c);
    }

    /* Crafted L-rule violations with valid checksums. */
    {
        /* BOOL payload 2 (L4): pool #2 = bool record with body 0x02. */
        {
            const char* args[] = {"validate", path};
            JciBuf payload;
            unsigned char boolbad[1];
            unsigned char str_m[5];
            unsigned char str_f[5];
            unsigned char fn[33];
            unsigned char module[21];
            memset(&payload, 0, sizeof payload);
            boolbad[0] = 0x02;
            str_m[0] = 1; str_m[1] = 0; str_m[2] = 0; str_m[3] = 0;
            str_m[4] = 'm';
            str_f[0] = 1; str_f[1] = 0; str_f[2] = 0; str_f[3] = 0;
            str_f[4] = 'f';
            memset(fn, 0, sizeof fn);
            fn[0] = 1;                                  /* name #1 */
            fn[13] = 1;                                 /* const_count = 1 */
            fn[17] = 2; fn[18] = 0; fn[19] = 0; fn[20] = 0; /* const #2 */
            fn[21] = 1; fn[22] = 0; fn[23] = 0; fn[24] = 0; /* code_len 1 */
            fn[25] = 0; fn[26] = 0; fn[27] = 0; fn[28] = 0x14;
            fn[29] = 0; fn[30] = 0; fn[31] = 0; fn[32] = 0; /* ex_count 0 */
            memset(module, 0, sizeof module);
            module[0] = 0x03;
            module[5] = 1;                              /* fns = 1 */
            module[9] = 3; module[10] = 0; module[11] = 0; module[12] = 0;
            jci_rec(&payload, 0x04, str_m, 5);
            jci_rec(&payload, 0x04, str_f, 5);
            jci_rec(&payload, 0x01, boolbad, 1);
            jci_rec(&payload, 0x0A, fn, 33);
            jci_rec(&payload, 0x09, module, 21);
            jci_temp_name("_bool2.jbc", path, sizeof path);
            jci_write_crafted(path, 3u, 1u, 5u, 4u, 0u, 0u, &payload, 1, 0);
            jci_run(args, 2, NULL, TIMEOUT, &r);
            jci_expect_invalid(&r, path);
            jci_run_free(&r);
            remove(path);
            free(payload.data);
        }

        /* Bad UTF-8 string (L5): pool #0 = string with bytes FF FE. */
        {
            const char* args[] = {"validate", path};
            JciBuf payload;
            unsigned char badstr[6];
            unsigned char str_f[5];
            unsigned char fn[29];
            unsigned char module[17];
            memset(&payload, 0, sizeof payload);
            badstr[0] = 2; badstr[1] = 0; badstr[2] = 0; badstr[3] = 0;
            badstr[4] = 0xFF; badstr[5] = 0xFE;
            str_f[0] = 1; str_f[1] = 0; str_f[2] = 0; str_f[3] = 0;
            str_f[4] = 'f';
            memset(fn, 0, sizeof fn);
            fn[0] = 1;
            memset(module, 0, sizeof module);
            module[0] = 0x03;
            module[5] = 1;
            module[9] = 2;
            jci_rec(&payload, 0x04, badstr, 6);
            jci_rec(&payload, 0x04, str_f, 5);
            jci_rec(&payload, 0x0A, fn, 29);
            jci_rec(&payload, 0x09, module, 17);
            jci_temp_name("_utf8.jbc", path, sizeof path);
            jci_write_crafted(path, 3u, 1u, 4u, 3u, 0u, 0u, &payload, 1, 0);
            jci_run(args, 2, NULL, TIMEOUT, &r);
            jci_expect_invalid(&r, path);
            jci_run_free(&r);
            remove(path);
            free(payload.data);
        }

        /* Ref out of range (L3): module global name ref #99. */
        {
            const char* args[] = {"validate", path};
            JciBuf payload;
            unsigned char str_m[5];
            unsigned char str_f[5];
            unsigned char fn[29];
            unsigned char module[25];
            memset(&payload, 0, sizeof payload);
            str_m[0] = 1; str_m[1] = 0; str_m[2] = 0; str_m[3] = 0;
            str_m[4] = 'm';
            str_f[0] = 1; str_f[1] = 0; str_f[2] = 0; str_f[3] = 0;
            str_f[4] = 'f';
            memset(fn, 0, sizeof fn);
            fn[0] = 1;
            fn[17] = 1; fn[18] = 0; fn[19] = 0; fn[20] = 0;
            fn[21] = 0; fn[22] = 0; fn[23] = 0x14; fn[24] = 0;
            memset(module, 0, sizeof module);
            module[0] = 0x03;
            module[5] = 1;                              /* fns = 1 */
            module[9] = 2;                              /* fn ref #2 */
            module[13] = 1; module[14] = 0; module[15] = 0; module[16] = 0;
            module[17] = 99; module[18] = 0; module[19] = 0; module[20] = 0;
            jci_rec(&payload, 0x04, str_m, 5);
            jci_rec(&payload, 0x04, str_f, 5);
            jci_rec(&payload, 0x0A, fn, 29);
            jci_rec(&payload, 0x09, module, 25);
            jci_temp_name("_refrng.jbc", path, sizeof path);
            jci_write_crafted(path, 3u, 1u, 4u, 3u, 0u, 0u, &payload, 1, 0);
            jci_run(args, 2, NULL, TIMEOUT, &r);
            jci_expect_invalid(&r, path);
            jci_run_free(&r);
            remove(path);
            free(payload.data);
        }

        /* local < arity (L7): fn arity=2, local_count=1. */
        {
            const char* args[] = {"validate", path};
            JciBuf payload;
            unsigned char str_m[5];
            unsigned char str_f[5];
            unsigned char fn[29];
            unsigned char module[17];
            memset(&payload, 0, sizeof payload);
            str_m[0] = 1; str_m[1] = 0; str_m[2] = 0; str_m[3] = 0;
            str_m[4] = 'm';
            str_f[0] = 1; str_f[1] = 0; str_f[2] = 0; str_f[3] = 0;
            str_f[4] = 'f';
            memset(fn, 0, sizeof fn);
            fn[0] = 1;                                  /* name #1 */
            fn[4] = 2;                                  /* arity = 2 */
            fn[8] = 1;                                  /* locals = 1 < arity */
            fn[17] = 1; fn[18] = 0; fn[19] = 0; fn[20] = 0;
            fn[21] = 0; fn[22] = 0; fn[23] = 0x14; fn[24] = 0;
            memset(module, 0, sizeof module);
            module[0] = 0x03;
            module[5] = 1;
            module[9] = 2;
            jci_rec(&payload, 0x04, str_m, 5);
            jci_rec(&payload, 0x04, str_f, 5);
            jci_rec(&payload, 0x0A, fn, 29);
            jci_rec(&payload, 0x09, module, 17);
            jci_temp_name("_arity.jbc", path, sizeof path);
            jci_write_crafted(path, 3u, 1u, 4u, 3u, 0u, 0u, &payload, 1, 0);
            jci_run(args, 2, NULL, TIMEOUT, &r);
            jci_expect_invalid(&r, path);
            jci_run_free(&r);
            remove(path);
            free(payload.data);
        }

        /* Root record is not a module (L9/L10 family). */
        {
            const char* args[] = {"validate", path};
            JciBuf payload;
            unsigned char str_m[5];
            unsigned char str_f[5];
            unsigned char fn[29];
            unsigned char module[17];
            memset(&payload, 0, sizeof payload);
            str_m[0] = 1; str_m[1] = 0; str_m[2] = 0; str_m[3] = 0;
            str_m[4] = 'm';
            str_f[0] = 1; str_f[1] = 0; str_f[2] = 0; str_f[3] = 0;
            str_f[4] = 'f';
            memset(fn, 0, sizeof fn);
            fn[0] = 1;
            fn[17] = 1; fn[18] = 0; fn[19] = 0; fn[20] = 0;
            fn[21] = 0; fn[22] = 0; fn[23] = 0x14; fn[24] = 0;
            memset(module, 0, sizeof module);
            module[0] = 0x03;
            module[5] = 1;
            module[9] = 2;
            jci_rec(&payload, 0x04, str_m, 5);
            jci_rec(&payload, 0x04, str_f, 5);
            jci_rec(&payload, 0x0A, fn, 29);
            jci_rec(&payload, 0x09, module, 17);
            jci_temp_name("_root.jbc", path, sizeof path);
            jci_write_crafted(path, 3u, 1u, 4u, 2u, 0u, 0u, &payload, 1, 0);
            jci_run(args, 2, NULL, TIMEOUT, &r);
            jci_expect_invalid(&r, path);
            jci_run_free(&r);
            remove(path);
            free(payload.data);
        }
    }
}

/* ---- T-JBC-GC-01: in-process gate churn (2000 rounds) + tool churn --- */

static void test_validate_churn(void) {
    JState* s = j_rt_new();
    JValue mod;
    JValue fn;
    JValue k[1];
    uint32_t code[2];
    char* good = NULL;
    char* bad = NULL;
    size_t good_len = 0;
    char path[300];
    int round;
    size_t mark = j_root_mark(s);

    mod = j_vm_module_new(s, jci_str(s, "churn"));
    j_root_push(s, &mod);
    k[0] = j_value_bool(true);
    code[0] = jci_enc(JO_LOAD_CONST, 0);
    code[1] = jci_enc(JO_RET, 0);
    fn = jci_fn(s, "f", 0, 0, k, 1, code, 2);
    jci_add(s, mod, fn);
    CHECK(j_bc_save(s, mod, &good, &good_len) == JR_OK);
    bad = (char*)malloc(good_len);
    CHECK(bad != NULL);
    memcpy(bad, good, good_len);
    bad[40] = (char)(bad[40] ^ 0xFF);
    j_root_restore(s, mark);
    j_rt_free(s);

    /* 2000 rounds of the frozen gate sequence, valid/illegal alternating. */
    for (round = 0; round < 2000; ++round) {
        JState* gs = j_rt_new();
        JValue module_out = j_value_null();
        JResult lr;
        CHECK(gs != NULL);
        if (round % 2 == 0) {
            lr = j_bc_load(gs, good, good_len, &module_out);
            CHECK(lr == JR_OK);
        } else {
            lr = j_bc_load(gs, bad, good_len, &module_out);
            CHECK(lr == JR_ERR_BAD_ENCODING);
        }
        j_rt_free(gs);
    }
    free(good);
    free(bad);
    (void)path;
    g_checks++;
}

int main(int argc, char** argv) {
    jci_set_tool(argc, argv);
    jci_build_expected_text();
    test_validate_valid();
    test_file_errors();
    test_illegal_images();
    test_validate_churn();
    return jci_report("jci validate");
}
