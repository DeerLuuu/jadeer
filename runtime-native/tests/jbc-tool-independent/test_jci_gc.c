/* Independent verification: A2 tool resource safety — 120000-level deep
 * chains, the 50000-record pool, the 16 MiB single string, and the
 * frozen output-error path (broken stdout pipe).
 *
 * Contract: docs/JADEER_JBC_TOOL_CONTRACT.md sections 7.3/8.3/10 and
 * matrix rows T-JBC-P-08, T-JBC-P-09, T-JBC-GC-02, T-JBC-GC-05. */
#include "jci_check.h"



#define TIMEOUT_LONG 300000u

/* ---- T-JBC-P-08: 120000-level tuple and throwable-cause chains ----
 *
 * The corpus is crafted directly in the frozen RN-I-B record grammar
 * (header + framed pool records + recomputed FNV-1a checksum): the public
 * serializer j_bc_save handles shallow chains (verified: 2500 levels save
 * and reload cleanly) but stack-recurses beyond ~2500 nesting, so a
 * 120000-level image cannot be produced through it.  The frozen format is
 * exactly what the crafted bytes encode, and the object under test — the
 * tool's gate load plus info/dump traversal — is exercised end to end. */

static void jci_deep_tuple_payload(JciBuf* b) {
    uint32_t i;
    /* #0 "deep" #1 "f" #2 bigint 1 */
    {
        unsigned char sb[16];
        sb[0] = 4; sb[1] = 0; sb[2] = 0; sb[3] = 0;
        memcpy(sb + 4, "deep", 4);
        jci_rec(b, 0x04, sb, 8);
        sb[0] = 1;
        memcpy(sb + 4, "f", 1);
        jci_rec(b, 0x04, sb, 5);
    }
    {
        /* bigint: sign=0, nlimbs=1, limb=1 */
        unsigned char bb[9];
        bb[0] = 0;
        bb[1] = 1; bb[2] = 0; bb[3] = 0; bb[4] = 0;
        bb[5] = 1; bb[6] = 0; bb[7] = 0; bb[8] = 0;
        jci_rec(b, 0x03, bb, 9);
    }
    /* #3..#120002: tuple(len 1, ref previous).  The i-th tuple sits at
     * pool #(3+i) and references the previous record #(2+i). */
    for (i = 0; i < 120000; ++i) {
        unsigned char tb[8];
        uint32_t ref = (i == 0) ? 2u : (i + 2u);
        tb[0] = 1; tb[1] = 0; tb[2] = 0; tb[3] = 0;
        tb[4] = (unsigned char)(ref & 0xFFu);
        tb[5] = (unsigned char)((ref >> 8) & 0xFFu);
        tb[6] = (unsigned char)((ref >> 16) & 0xFFu);
        tb[7] = (unsigned char)((ref >> 24) & 0xFFu);
        jci_rec(b, 0x06, tb, 8);
    }
    /* #120003: fn(name #1, arity 0, locals 0, flags 0, consts [#120002],
     * code [JO_RET], ex 0).  Body layout: u32 name, u32 arity, u32 local,
     * u8 flags, u32 const_count, const refs, u32 code_len, code units,
     * u32 ex_count (the u8 flags shifts every later field by one). */
    {
        unsigned char fb[33];
        uint32_t const_ref = 120002u;
        memset(fb, 0, sizeof fb);
        fb[0] = 1;                                     /* name #1 */
        fb[13] = 1;                                    /* consts = 1 */
        fb[17] = (unsigned char)(const_ref & 0xFFu);
        fb[18] = (unsigned char)((const_ref >> 8) & 0xFFu);
        fb[19] = (unsigned char)((const_ref >> 16) & 0xFFu);
        fb[20] = (unsigned char)((const_ref >> 24) & 0xFFu);
        fb[21] = 1; fb[22] = 0; fb[23] = 0; fb[24] = 0; /* code_len = 1 */
        fb[25] = 0x00; fb[26] = 0x00; fb[27] = 0x00; fb[28] = 0x14;
        /* JO_RET */
        fb[29] = 0; fb[30] = 0; fb[31] = 0; fb[32] = 0; /* ex_count = 0 */
        jci_rec(b, 0x0A, fb, 33);
    }
    /* #120004: module(name #0, fns [#120003], globals 0). */
    {
        unsigned char mb[17];
        uint32_t fn_ref = 120003u;
        memset(mb, 0, sizeof mb);
        mb[0] = 0x03;
        mb[5] = 1;                                     /* fns = 1 */
        mb[9] = (unsigned char)(fn_ref & 0xFFu);
        mb[10] = (unsigned char)((fn_ref >> 8) & 0xFFu);
        mb[11] = (unsigned char)((fn_ref >> 16) & 0xFFu);
        mb[12] = (unsigned char)((fn_ref >> 24) & 0xFFu);
        mb[13] = 0; mb[14] = 0; mb[15] = 0; mb[16] = 0; /* globals = 0 */
        jci_rec(b, 0x09, mb, 17);
    }
}

static void jci_deep_cause_payload(JciBuf* b) {
    uint32_t i;
    {
        unsigned char sb[16];
        sb[0] = 5; sb[1] = 0; sb[2] = 0; sb[3] = 0;
        memcpy(sb + 4, "deepc", 5);
        jci_rec(b, 0x04, sb, 9);
        sb[0] = 1;
        memcpy(sb + 4, "g", 1);
        jci_rec(b, 0x04, sb, 5);
        sb[0] = 8;
        memcpy(sb + 4, "ChainErr", 8);
        jci_rec(b, 0x04, sb, 12);
    }
    /* #3: class ChainErr (no base, no members).  Body = subtype u8 +
     * name u32 + base u32 + own_fields u32 + flags u8 + traits u32 +
     * interfaces u32 + methods u32 + statics u32 = 30 bytes. */
    {
        unsigned char cb[30];
        memset(cb, 0, sizeof cb);
        cb[0] = 0x01;                                  /* subtype class */
        cb[1] = 2; cb[2] = 0; cb[3] = 0; cb[4] = 0;    /* name #2 */
        cb[5] = 0xFF; cb[6] = 0xFF; cb[7] = 0xFF; cb[8] = 0xFF;
        jci_rec(b, 0x09, cb, 30);
    }
    /* #4..#120003: throwable(cls #3, msg none, cause prev-or-none).
     * The leaf (i == 0) ends the chain with cause = none. */
    for (i = 0; i < 120000; ++i) {
        unsigned char tb[13];
        uint32_t prev = (i == 0) ? 0xFFFFFFFFu : (i + 3u);
        tb[0] = 0x02;                                  /* subtype throwable */
        tb[1] = 3; tb[2] = 0; tb[3] = 0; tb[4] = 0;    /* cls #3 */
        tb[5] = 0xFF; tb[6] = 0xFF; tb[7] = 0xFF; tb[8] = 0xFF;
        tb[9] = (unsigned char)(prev & 0xFFu);
        tb[10] = (unsigned char)((prev >> 8) & 0xFFu);
        tb[11] = (unsigned char)((prev >> 16) & 0xFFu);
        tb[12] = (unsigned char)((prev >> 24) & 0xFFu);
        jci_rec(b, 0x09, tb, 13);
    }
    /* #120004: fn(name #1, consts [#120003], code [JO_RET], ex 0). */
    {
        unsigned char fb[33];
        uint32_t const_ref = 120003u;
        memset(fb, 0, sizeof fb);
        fb[0] = 1;
        fb[13] = 1;
        fb[17] = (unsigned char)(const_ref & 0xFFu);
        fb[18] = (unsigned char)((const_ref >> 8) & 0xFFu);
        fb[19] = (unsigned char)((const_ref >> 16) & 0xFFu);
        fb[20] = (unsigned char)((const_ref >> 24) & 0xFFu);
        fb[21] = 1; fb[22] = 0; fb[23] = 0; fb[24] = 0;
        fb[25] = 0x00; fb[26] = 0x00; fb[27] = 0x00; fb[28] = 0x14;
        fb[29] = 0; fb[30] = 0; fb[31] = 0; fb[32] = 0;
        jci_rec(b, 0x0A, fb, 33);
    }
    /* #120005: module(name #0, fns [#120004], globals 0). */
    {
        unsigned char mb[17];
        uint32_t fn_ref = 120004u;
        memset(mb, 0, sizeof mb);
        mb[0] = 0x03;
        mb[5] = 1; mb[6] = 0; mb[7] = 0; mb[8] = 0;
        mb[9] = (unsigned char)(fn_ref & 0xFFu);
        mb[10] = (unsigned char)((fn_ref >> 8) & 0xFFu);
        mb[11] = (unsigned char)((fn_ref >> 16) & 0xFFu);
        mb[12] = (unsigned char)((fn_ref >> 24) & 0xFFu);
        mb[13] = 0; mb[14] = 0; mb[15] = 0; mb[16] = 0;
        jci_rec(b, 0x09, mb, 17);
    }
}

static void test_deep_chains(void) {
    char path_tuple[300];
    char path_cause[300];
    JciRun r;
    int round;
    const uint32_t tuple_pool = 120005u;
    const uint32_t cause_pool = 120006u;

    jci_temp_name("_deeptune.jbc", path_tuple, sizeof path_tuple);
    jci_temp_name("_deepcause.jbc", path_cause, sizeof path_cause);
    {
        JciBuf p;
        memset(&p, 0, sizeof p);
        jci_deep_tuple_payload(&p);
        jci_write_crafted(path_tuple, 3u, 1u, tuple_pool, tuple_pool - 1u,
                          0u, 0u, &p, 1, 0);
        free(p.data);
    }
    {
        JciBuf p;
        memset(&p, 0, sizeof p);
        jci_deep_cause_payload(&p);
        jci_write_crafted(path_cause, 3u, 1u, cause_pool, cause_pool - 1u,
                          0u, 0u, &p, 1, 0);
        free(p.data);
    }

    /* All three subcommands on both deep images: exit 0, bounded output,
     * empty stderr (the iterative-traversal obligation).  The first
     * validate uses the full byte-exact expectation so any rejection
     * prints its diagnostic. */
    for (round = 0; round < 6; ++round) {
        const char* sub = (round % 3 == 0) ? "validate"
                                           : ((round % 3 == 1) ? "info"
                                                               : "dump");
        const char* target = (round < 3) ? path_tuple : path_cause;
        const char* argv[2];
        char expect[600];
        argv[0] = sub;
        argv[1] = target;
        jci_run(argv, 2, NULL, TIMEOUT_LONG, &r);
        if (round == 0) {
            CHECK(snprintf(expect, sizeof expect, "valid %s\n",
                           target) >= 0);
            jci_expect_full(&r, 0, expect, NULL);
        } else {
            if (r.timed_out != 0 || r.exit_code != 0 || r.err_len != 0) {
                fprintf(stderr, "jci deep round %d: timed_out=%d code=%d "
                                "err=[%.*s]\n", round, r.timed_out,
                        r.exit_code, (int)(r.err_len > 200 ? 200 : r.err_len),
                        r.err);
            }
            CHECK_C(r.timed_out == 0);
            CHECK_C(r.exit_code == 0);
            CHECK_C(r.err_len == 0);
            if (round % 3 != 0) {
                /* Product output present and bounded (< 16 MiB). */
                CHECK_C(r.out_len > 0 && r.out_len < ((size_t)1 << 24));
                CHECK_C(r.out[0] == 'i' || r.out[0] == 'v');
            } else {
                CHECK(snprintf(expect, sizeof expect, "valid %s\n",
                               target) >= 0);
                CHECK_C(r.out_len == strlen(expect));
                CHECK_C(memcmp(r.out, expect, r.out_len) == 0);
            }
        }
        jci_run_free(&r);
    }

    remove(path_tuple);
    remove(path_cause);
}

/* ---- T-JBC-P-09: 50000-record pool ---- */

static void test_big_pool(void) {
    JState* s = j_rt_new();
    JValue mod;
    JValue arr;
    JValue fn;
    JValue k[1];
    uint32_t code[2];
    char path[300];
    char name[32];
    size_t mark = j_root_mark(s);
    uint32_t pool_count = 0;
    uint32_t root_index = 0;
    int i;
    JciRun r;
    char expected_head[256];

    mod = j_vm_module_new(s, jci_str(s, "big"));
    j_root_push(s, &mod);
    arr = j_array_new(s);
    j_root_push(s, &arr);
    for (i = 0; i < 50000; ++i) {
        JValue sv;
        CHECK(snprintf(name, sizeof name, "s%05d", i) >= 0);
        sv = jci_str(s, name);
        j_array_push(s, arr, sv);
    }
    k[0] = arr;
    code[0] = jci_enc(JO_LOAD_CONST, 0);
    code[1] = jci_enc(JO_RET, 0);
    fn = jci_fn(s, "f", 0, 0, k, 1, code, 2);
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);

    jci_temp_name("_bigpool.jbc", path, sizeof path);
    CHECK(j_bc_save_file(s, mod, path, strlen(path)) == JR_OK);
    jci_header_fields(path, &pool_count, &root_index);
    CHECK(pool_count >= 50003); /* 50000 strings + array + "f" + fn + module */

    /* info: exit 0 and the pool line matches the frozen header count. */
    {
        const char* argv[] = {"info", path};
        jci_run(argv, 2, NULL, TIMEOUT_LONG, &r);
        CHECK_C(r.exit_code == 0);
        CHECK_C(r.err_len == 0);
        CHECK(snprintf(expected_head, sizeof expected_head,
                       "image: %s\nsize: %ld bytes\nformat: JADEERBC v3\n"
                       "flags: checksum\nchecksum: present\npool: %u records\n",
                       path, jci_file_size(path), pool_count) >= 0);
        CHECK_C(r.out_len >= strlen(expected_head));
        CHECK_C(memcmp(r.out, expected_head, strlen(expected_head)) == 0);
        jci_run_free(&r);
    }

    /* dump: exit 0; the pool section carries exactly pool_count rows. */
    {
        const char* argv[] = {"dump", path};
        size_t rows = 0;
        const char* pool_start;
        const char* pool_end;
        const char* p;
        const char* needle = "\n  #";
        jci_run(argv, 2, NULL, TIMEOUT_LONG, &r);
        CHECK_C(r.exit_code == 0);
        CHECK_C(r.err_len == 0);
        pool_start = strstr(r.out, "\npool:");
        pool_end = strstr(r.out, "\nfunctions:");
        CHECK(pool_start != NULL && pool_end != NULL);
        p = pool_start;
        while (p != NULL && p < pool_end) {
            p = strstr(p, needle);
            if (p == NULL || p >= pool_end) {
                break;
            }
            rows++;
            p += 1; /* move past the newline so the next search advances */
        }
        CHECK(rows == (size_t)pool_count);
        if (rows != (size_t)pool_count) {
            fprintf(stderr, "jci bigpool: rows=%lu pool_count=%u "
                            "out_len=%lu\n", (unsigned long)rows,
                    pool_count, (unsigned long)r.out_len);
        }
        jci_run_free(&r);
    }

    remove(path);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- T-JBC-GC-02: 16 MiB single string ---- */

static void test_16mib_string(void) {
    JState* s = j_rt_new();
    JValue mod;
    JValue big_str;
    JValue fn;
    JValue k[1];
    uint32_t code[2];
    char* text;
    char path[300];
    size_t mark = j_root_mark(s);
    const size_t n = (size_t)1 << 24; /* J_BC_MAX_STRING_BYTES */
    JciRun r;

    text = (char*)malloc(n);
    CHECK(text != NULL);
    memset(text, 'a', n);
    CHECK(j_string_new(s, text, n, &big_str) == JR_OK);
    j_root_push(s, &big_str);

    mod = j_vm_module_new(s, jci_str(s, "huge"));
    j_root_push(s, &mod);
    k[0] = big_str;
    code[0] = jci_enc(JO_LOAD_CONST, 0);
    code[1] = jci_enc(JO_RET, 0);
    fn = jci_fn(s, "f", 0, 0, k, 1, code, 2);
    j_vm_function_set_home(s, fn, mod);
    CHECK(j_vm_module_add_function(s, mod, fn) == JR_OK);

    jci_temp_name("_huge.jbc", path, sizeof path);
    CHECK(j_bc_save_file(s, mod, path, strlen(path)) == JR_OK);

    /* validate / info: exit 0. */
    {
        const char* argv[] = {"validate", path};
        char expect[600];
        jci_run(argv, 2, NULL, TIMEOUT_LONG, &r);
        CHECK(snprintf(expect, sizeof expect, "valid %s\n", path) >= 0);
        jci_expect_full(&r, 0, expect, NULL);
        jci_run_free(&r);
        argv[0] = "info";
        jci_run(argv, 2, NULL, TIMEOUT_LONG, &r);
        CHECK_C(r.exit_code == 0);
        CHECK_C(r.err_len == 0);
        jci_run_free(&r);
    }

    /* dump with the default cap: the pool string line carries the
     * 64-byte view plus the frozen marker (truncated, bounded output). */
    {
        const char* argv[] = {"dump", path};
        char marker_view[128];
        jci_run(argv, 2, NULL, TIMEOUT_LONG, &r);
        CHECK_C(r.exit_code == 0);
        CHECK_C(r.err_len == 0);
        jci_a_view(marker_view, sizeof marker_view, 64, n - 64);
        CHECK_C(strstr(r.out, marker_view) != NULL);
        /* Bounded: the marker replaced the rest of the 16 MiB string. */
        CHECK_C(r.out_len < ((size_t)1 << 20));
        jci_run_free(&r);
    }

    /* dump --max-string unlimited: the full 16 MiB string is rendered
     * inside quotes (output ~16.8 MB). */
    {
        const char* argv[] = {"dump", path, "--max-string", "unlimited"};
        char expect_head[256];
        size_t expect_body = 2 * n + (size_t)strlen("");
        jci_run(argv, 4, NULL, TIMEOUT_LONG, &r);
        CHECK_C(r.exit_code == 0);
        CHECK_C(r.err_len == 0);
        CHECK(snprintf(expect_head, sizeof expect_head,
                       "image: %s\nsize: %ld bytes\nmodule: \"huge\"\n",
                       path, jci_file_size(path)) >= 0);
        CHECK_C(r.out_len >= strlen(expect_head));
        CHECK_C(memcmp(r.out, expect_head, strlen(expect_head)) == 0);
        /* The rendered pool string line is quote + n a's + quote. */
        {
            const char* p = strstr(r.out, "\n  #2 string \"");
            CHECK_C(p != NULL);
            CHECK_C(r.out_len > (size_t)(p - r.out) + 14 + n + 2);
            CHECK_C(memcmp(p + 14, text, 4096) == 0); /* spot bytes */
            CHECK_C(p[14 + n] == '"' && p[14 + n + 1] == '\n');
            CHECK_C(expect_body > 0);
        }
        jci_run_free(&r);
    }

    remove(path);
    free(text);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- T-JBC-GC-05: stdout write failure -> exit 5, one stderr line --- */

static void test_output_error(void) {
    JciCanonical c;
    JciRun r;

    jci_canonical_begin(&c);
    jci_canonical_build(&c);
    jci_canonical_write(&c);

    /* dump (~5 KB of output) into a pipe nobody reads: the write fails
     * and the tool must stop with `output error` (contract 8.3). */
    {
        const char* argv[] = {"dump", c.path};
        jci_run_ex(argv, 2, NULL, TIMEOUT_LONG, 1, &r);
        CHECK_C(r.timed_out == 0);
        CHECK_C(r.exit_code == 5);
        CHECK_C(r.err_len == strlen("jadeer-jbc: output error\n"));
        CHECK_C(memcmp(r.err, "jadeer-jbc: output error\n", r.err_len) == 0);
        jci_run_free(&r);
    }
    /* info on the same broken channel. */
    {
        const char* argv[] = {"info", c.path};
        jci_run_ex(argv, 2, NULL, TIMEOUT_LONG, 1, &r);
        CHECK_C(r.exit_code == 5);
        CHECK_C(r.err_len == strlen("jadeer-jbc: output error\n"));
        jci_run_free(&r);
    }

    jci_canonical_end(&c);
}

int main(int argc, char** argv) {
    jci_set_tool(argc, argv);
    jci_build_expected_text();
    test_deep_chains();
    test_big_pool();
    test_16mib_string();
    test_output_error();
    return jci_report("jci gc");
}
