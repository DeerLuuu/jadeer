/* Independent verification: RN-J adaptation of the A2 inspector tool
 * (jadeer-jbc) — v2 counts/record-line/value-view grammar, v1 output
 * byte-invariance, the CORE gate injection (missing builtin -> exit 3,
 * stdout empty), and the crafted HOST-record negative corpora (contract
 * docs/JADEER_HOST_BUILTINS_CONTRACT.md sections 9/12, matrix rows
 * RN-J-P-09, RN-J-N-08, RN-J-N-09 tool-side subset).  All expected output
 * bytes are derived from the frozen A2 grammar (docs/JADEER_JBC_TOOL_
 * CONTRACT.md 6/7) as amended by RN-J 9.4. */
#include "hbi_check.h"

#define TIMEOUT 120000u

/* ---- Crafted payload builders (frozen RN-I-B record grammar) -------------- */

/* Minimal runnable payload: #0 "m" #1 "f" #2 fn(RET) #3 module. */
static void minimal_payload(HbiBuf* b) {
    static const unsigned char str_m[] = {0x01, 0x00, 0x00, 0x00, 'm'};
    static const unsigned char str_f[] = {0x01, 0x00, 0x00, 0x00, 'f'};
    unsigned char fn[29];
    unsigned char module[17];
    memset(fn, 0, sizeof fn);
    fn[0] = 1; fn[1] = 0; fn[2] = 0; fn[3] = 0;     /* name ref #1 */
    fn[17] = 1; fn[18] = 0; fn[19] = 0; fn[20] = 0; /* code_len = 1 */
    fn[21] = 0x00; fn[22] = 0x00; fn[23] = 0x00; fn[24] = 0x14; /* RET */
    fn[25] = 0; fn[26] = 0; fn[27] = 0; fn[28] = 0; /* ex_count = 0 */
    memset(module, 0, sizeof module);
    module[0] = 0x03;
    module[5] = 1; module[6] = 0; module[7] = 0; module[8] = 0;
    module[9] = 2; module[10] = 0; module[11] = 0; module[12] = 0;
    hbi_rec(b, 0x04, str_m, 5);
    hbi_rec(b, 0x04, str_f, 5);
    hbi_rec(b, 0x0A, fn, 29);
    hbi_rec(b, 0x09, module, 17);
}

/* Minimal payload + one STRING (#4) + one HOST_* record (#5, name_ref #4). */
static void host_payload(HbiBuf* b, unsigned char host_tag, const char* name) {
    unsigned char strrec[5 + 64];
    unsigned char host[4];
    uint32_t nlen = (uint32_t)strlen(name);
    minimal_payload(b);
    strrec[0] = (unsigned char)(nlen & 0xFFu);
    strrec[1] = (unsigned char)((nlen >> 8) & 0xFFu);
    strrec[2] = 0;
    strrec[3] = 0;
    memcpy(strrec + 4, name, nlen);
    hbi_rec(b, 0x04, strrec, 4u + nlen);
    host[0] = 4; /* name_ref = pool #4 */
    host[1] = 0;
    host[2] = 0;
    host[3] = 0;
    hbi_rec(b, host_tag, host, 4);
}

/* ---- Builder fixtures ------------------------------------------------------ */

/* Tiny v1 module: name "m", fn "f" with one bigint const. */
static void build_v1_fixture(HbiFixture* f) {
    HbiProg p;
    JValue big;
    hbi_prog_reset(&p);
    CHECK(j_bigint_parse(f->s, "42", 2, &big) == JR_OK);
    {
        size_t ci = hbi_p_const(&p, big);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)ci);
        hbi_p_op(&p, JO_RET, 0);
    }
    {
        JValue nm = hbi_str(f->s, "m");
        f->mod = j_vm_module_new(f->s, nm);
        j_root_push(f->s, &f->mod);
    }
    hbi_p_fn(&p, f, "f", 0, 0);
}

/* v2 module: fn "go" whose constants reference three builtin bindings and
 * two Host classes (contract 3.4: closure with HOST refs -> version 2). */
static void build_v2_fixture(HbiFixture* f) {
    HbiProg p;
    JValue cls_err;
    JValue cls_nf;
    hbi_prog_reset(&p);
    cls_err = j_host_bind_class(f->s, "HostError", 9);
    cls_nf = j_host_bind_class(f->s, "HostNotFound", 12);
    CHECK(cls_err.tag == JV_OBJECT && cls_nf.tag == JV_OBJECT);
    j_root_push(f->s, &cls_err);
    j_root_push(f->s, &cls_nf);
    {
        size_t c0 = hbi_p_const(&p, hbi_builtin(f->s, "fs.read_text"));
        size_t c1 = hbi_p_const(&p, hbi_builtin(f->s, "stdout.write"));
        size_t c2 = hbi_p_const(&p, hbi_builtin(f->s, "bc.save_file"));
        size_t c3 = hbi_p_const(&p, cls_err);
        size_t c4 = hbi_p_const(&p, cls_nf);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)c0);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)c1);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)c2);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)c3);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)c4);
        hbi_p_op(&p, JO_RET, 0);
    }
    {
        JValue nm = hbi_str(f->s, "v2mod");
        f->mod = j_vm_module_new(f->s, nm);
        j_root_push(f->s, &f->mod);
    }
    hbi_p_fn(&p, f, "go", 0, 0);
}

/* ---- RN-J-P-09 (v1 half): A2-era info/dump output byte-identical ---------- */

static void test_v1_grammar_unchanged(void) {
    HbiFixture f;
    HbiRun r;
    char expected[2000];
    char* first_dump = NULL;
    size_t first_len = 0;
    char* second_dump = NULL;
    size_t second_len = 0;
    const char* args[3];

    hbi_fixture_begin(&f, "_v1tiny.jbc");
    build_v1_fixture(&f);
    hbi_fixture_write(&f);
    {
        HbiHeader h;
        long sz = hbi_file_size(f.path);
        hbi_read_header(f.path, &h);
        CHECK_C(h.version == 3u); /* VM v3: the single accepted format */
        CHECK_C(h.pool_count == 5u);
        CHECK_C(h.root_index == 4u);

        args[0] = "info";
        args[1] = f.path;
        args[2] = NULL;
        CHECK(snprintf(expected, sizeof expected,
                       "image: %s\n"
                       "size: %ld bytes\n"
                       "format: JADEERBC v3\n"
                       "flags: checksum\n"
                       "checksum: present\n"
                       "pool: 5 records\n"
                       "root: #4 module \"m\"\n"
                       "module: \"m\" functions=1 globals=0\n"
                       "counts: null=0 bool=0 float=0 bigint=1 string=2 "
                       "array=0 tuple=0 dict=0 set=0 class=0 throwable=0 "
                       "object=0 fn=1 builtin=0 hostclass=0\n"
                       "functions:\n"
                       "  #3 \"f\" arity=0 locals=0 consts=1 code=2 ex=0 "
                       "flags=-\n"
                       "classes:\n"
                       "globals:\n",
                       f.path, sz) >= 0);
        hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
        hbi_expect_full(&r, 0, expected, NULL);
        hbi_run_free(&r);

        args[0] = "dump";
        CHECK(snprintf(expected, sizeof expected,
                       "image: %s\n"
                       "size: %ld bytes\n"
                       "module: \"m\"\n"
                       "pool: 5 records\n"
                       "  #0 string \"m\"\n"
                       "  #1 string \"f\"\n"
                       "  #2 bigint 42\n"
                       "  #3 fn name=\"f\" arity=0 locals=0 consts=1 code=2 "
                       "ex=0 flags=-\n"
                       "  #4 module name=\"m\" fns=1 globals=0 [root]\n"
                       "functions: 1\n"
                       "  fn #3 \"f\" arity=0 locals=0 consts=1 code=2 ex=0 "
                       "flags=-\n"
                       "    consts:\n"
                       "      const[0] -> #2 bigint(42)\n"
                       "    code:\n"
                       "      0: JO_LOAD_CONST 0 ; #2 bigint(42)\n"
                       "      1: JO_RET 0\n"
                       "    lines: none\n"
                       "    ex: none\n"
                       "classes: 0\n"
                       "globals: 0\n",
                       f.path, sz) >= 0);
        hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
        hbi_expect_full(&r, 0, expected, NULL);
        first_dump = (char*)malloc(r.out_len + 1);
        CHECK(first_dump != NULL);
        memcpy(first_dump, r.out, r.out_len);
        first_len = r.out_len;
        first_dump[first_len] = '\0';
        hbi_run_free(&r);

        /* Determinism: the second dump is byte-identical. */
        hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
        second_dump = (char*)malloc(r.out_len + 1);
        CHECK(second_dump != NULL);
        memcpy(second_dump, r.out, r.out_len);
        second_len = r.out_len;
        second_dump[second_len] = '\0';
        hbi_run_free(&r);
        CHECK_C(first_len == second_len);
        CHECK_C(memcmp(first_dump, second_dump, first_len) == 0);

        args[0] = "validate";
        hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
        hbi_expect_full(&r, 0, hbi_valid_line(f.path), NULL);
        hbi_run_free(&r);
    }
    free(first_dump);
    free(second_dump);
    hbi_fixture_end(&f);
}

/* ---- RN-J-P-09 (v2 half): counts / record lines / value views -------------- */

static void test_v2_grammar(void) {
    HbiFixture f;
    HbiRun r;
    char* dump_a = NULL;
    char* dump_b = NULL;
    size_t len_a = 0;
    size_t len_b = 0;
    const char* args[3];

    hbi_fixture_begin(&f, "_v2rich.jbc");
    build_v2_fixture(&f);
    hbi_fixture_write(&f);
    {
        HbiHeader h;
        hbi_read_header(f.path, &h);
        CHECK_C(h.version == 3u);
    }

    args[0] = "info";
    args[1] = f.path;
    hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
    CHECK_C(r.exit_code == 0 && r.err_len == 0);
    hbi_expect_out_prefix(&r, "image: ");
    hbi_expect_out_contains(&r, "format: JADEERBC v3\n");
    hbi_expect_out_contains(
        &r,
        "counts: null=0 bool=0 float=0 bigint=0 string=7 array=0 tuple=0 "
        "dict=0 set=0 class=0 throwable=0 object=0 fn=1 builtin=3 "
        "hostclass=2\n");
    hbi_expect_out_contains(&r, "arity=0 locals=0 consts=5 code=6 ex=0 "
                                "flags=-");
    hbi_expect_out_contains(&r, "classes:\n");
    hbi_run_free(&r);

    args[0] = "dump";
    hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
    CHECK_C(r.exit_code == 0 && r.err_len == 0);
    hbi_expect_out_contains(&r, " builtin \"fs.read_text\"\n");
    hbi_expect_out_contains(&r, " builtin \"stdout.write\"\n");
    hbi_expect_out_contains(&r, " builtin \"bc.save_file\"\n");
    hbi_expect_out_contains(&r, " hostclass \"HostError\"\n");
    hbi_expect_out_contains(&r, " hostclass \"HostNotFound\"\n");
    /* each view appears twice: const[i] view + opcode annotation */
    hbi_expect_out_count(&r, "builtin(\"fs.read_text\")", 2);
    hbi_expect_out_count(&r, "builtin(\"stdout.write\")", 2);
    hbi_expect_out_count(&r, "builtin(\"bc.save_file\")", 2);
    hbi_expect_out_count(&r, "hostclass(\"HostError\")", 2);
    hbi_expect_out_count(&r, "hostclass(\"HostNotFound\")", 2);
    hbi_expect_out_contains(&r, "classes: 0\n");
    dump_a = (char*)malloc(r.out_len + 1);
    CHECK(dump_a != NULL);
    memcpy(dump_a, r.out, r.out_len);
    len_a = r.out_len;
    dump_a[len_a] = '\0';
    hbi_run_free(&r);

    hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
    dump_b = (char*)malloc(r.out_len + 1);
    CHECK(dump_b != NULL);
    memcpy(dump_b, r.out, r.out_len);
    len_b = r.out_len;
    dump_b[len_b] = '\0';
    hbi_run_free(&r);
    CHECK_C(len_a == len_b);
    CHECK_C(memcmp(dump_a, dump_b, len_a) == 0);
    free(dump_a);
    free(dump_b);

    args[0] = "validate";
    hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
    hbi_expect_full(&r, 0, hbi_valid_line(f.path), NULL);
    hbi_run_free(&r);
    hbi_fixture_end(&f);
}

/* ---- RN-J-P-04 (tool-visible slice): minimal v2 crafted image is valid ---- */

static void test_crafted_v2_valid(void) {
    HbiRun r;
    char path[300];
    HbiBuf payload;
    const char* args[3];

    memset(&payload, 0, sizeof payload);
    minimal_payload(&payload);
    hbi_temp_name("_minv2.jbc", path, sizeof path);
    hbi_write_crafted(path, 3u, 1u, 4u, 3u, 0u, 0u, &payload, 1, 0);
    args[0] = "validate";
    args[1] = path;
    hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
    hbi_expect_full(&r, 0, hbi_valid_line(path), NULL);
    hbi_run_free(&r);
    args[0] = "info";
    hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
    CHECK_C(r.exit_code == 0);
    hbi_expect_out_contains(&r, "format: JADEERBC v3\n");
    hbi_expect_out_contains(
        &r, "counts: null=0 bool=0 float=0 bigint=0 string=2 array=0 tuple=0 "
            "dict=0 set=0 class=0 throwable=0 object=0 fn=1 builtin=0 "
            "hostclass=0\n");
    hbi_run_free(&r);
    remove(path);
    free(payload.data);
}

/* ---- RN-J-N-08/09: the crafted HOST-record negative corpora ---------------- */

static void expect_jbc_missing_builtin(const HbiRun* r, const char* path) {
    char expected[600];
    CHECK(snprintf(expected, sizeof expected,
                   "jadeer-jbc: missing builtin '%s'\n", path) >= 0);
    hbi_expect_full(r, 3, NULL, expected);
}

static void expect_jbc_version(const HbiRun* r, const char* path) {
    char expected[600];
    CHECK(snprintf(expected, sizeof expected,
                   "jadeer-jbc: unsupported .jbc version '%s'\n", path) >= 0);
    hbi_expect_full(r, 3, NULL, expected);
}

/* VM v3 contract 4.4: numbered diagnostic when the magic is JADEERBC and the
 * version word is not 3 (this tool reads .jbc v3 only). */
static void expect_jbc_version_number(const HbiRun* r, const char* path,
                                      unsigned long version) {
    char expected[600];
    CHECK(snprintf(expected, sizeof expected,
                   "jadeer-jbc: %s: unsupported .jbc version %lu "
                   "(this tool reads .jbc v3 only)\n",
                   path, version) >= 0);
    hbi_expect_full(r, 3, NULL, expected);
}

static void expect_jbc_invalid(const HbiRun* r, const char* path) {
    char expected[600];
    CHECK(snprintf(expected, sizeof expected,
                   "jadeer-jbc: invalid bytecode image '%s'\n", path) >= 0);
    hbi_expect_full(r, 4, NULL, expected);
}

static void test_negatives(void) {
    HbiRun r;
    char path[300];
    HbiBuf payload;
    const char* args[3];
    int variant;

    for (variant = 0; variant < 7; ++variant) {
        memset(&payload, 0, sizeof payload);
        hbi_temp_name("_neg.jbc", path, sizeof path);
        args[0] = "validate";
        args[1] = path;
        switch (variant) {
        case 0: /* v2 + unregistered builtin name */
            host_payload(&payload, 0x0C, "fs.nope");
            hbi_write_crafted(path, 3u, 1u, 6u, 3u, 0u, 0u, &payload, 1, 0);
            hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
            expect_jbc_missing_builtin(&r, path);
            break;
        case 1: /* v2 + unregistered Host class name (same S9 mapping) */
            host_payload(&payload, 0x0D, "NopeClass");
            hbi_write_crafted(path, 3u, 1u, 6u, 3u, 0u, 0u, &payload, 1, 0);
            hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
            expect_jbc_missing_builtin(&r, path);
            break;
        case 2: /* HOST name_ref resolves to a BOOL record */
        {
            unsigned char boolt[1];
            unsigned char str_f[] = {0x01, 0x00, 0x00, 0x00, 'f'};
            unsigned char fn[29];
            unsigned char module[17];
            unsigned char host[4];
            boolt[0] = 1;
            memset(fn, 0, sizeof fn);
            fn[0] = 2;
            fn[17] = 1;
            fn[21] = 0x00; fn[22] = 0x00; fn[23] = 0x00; fn[24] = 0x14;
            memset(module, 0, sizeof module);
            module[0] = 0x03;
            module[1] = 1;
            module[5] = 1;
            module[9] = 3;
            hbi_rec(&payload, 0x01, boolt, 1);   /* #0 BOOL */
            hbi_rec(&payload, 0x04, str_f, 5);   /* #1 "f" */
            hbi_rec(&payload, 0x04, str_f, 5);   /* #2 "f" */
            hbi_rec(&payload, 0x0A, fn, 29);     /* #3 fn */
            hbi_rec(&payload, 0x09, module, 17); /* #4 module */
            host[0] = 0; host[1] = 0; host[2] = 0; host[3] = 0;
            hbi_rec(&payload, 0x0C, host, 4);    /* #5 HOST -> BOOL */
            hbi_write_crafted(path, 3u, 1u, 6u, 4u, 0u, 0u, &payload, 1, 0);
            hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
            expect_jbc_invalid(&r, path);
            break;
        }
        case 3: /* HOST body_len != 4 */
            minimal_payload(&payload);
            {
                unsigned char host[5];
                memset(host, 0xAA, sizeof host);
                hbi_rec(&payload, 0x0D, host, 5);
            }
            hbi_write_crafted(path, 3u, 1u, 5u, 3u, 0u, 0u, &payload, 1, 0);
            hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
            expect_jbc_invalid(&r, path);
            break;
        case 4: /* v1 header (the old accepted format) -> v3-only version reject */
            host_payload(&payload, 0x0C, "fs.read_text");
            hbi_write_crafted(path, 1u, 1u, 6u, 3u, 0u, 0u, &payload, 1, 0);
            hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
            expect_jbc_version_number(&r, path, 1ul);
            break;
        case 5: /* HOST_CLASS name_ref -> non-STRING */
        {
            unsigned char str_f[] = {0x01, 0x00, 0x00, 0x00, 'f'};
            unsigned char fn[29];
            unsigned char module[17];
            unsigned char host[4];
            memset(fn, 0, sizeof fn);
            fn[0] = 2;
            fn[17] = 1;
            fn[21] = 0x00; fn[22] = 0x00; fn[23] = 0x00; fn[24] = 0x14;
            memset(module, 0, sizeof module);
            module[0] = 0x03;
            module[1] = 1;
            module[5] = 1;
            module[9] = 3;
            hbi_rec(&payload, 0x01, NULL, 0);    /* #0 NULL (scalar, body 0) */
            hbi_rec(&payload, 0x04, str_f, 5);   /* #1 "f" */
            hbi_rec(&payload, 0x04, str_f, 5);   /* #2 "f" */
            hbi_rec(&payload, 0x0A, fn, 29);     /* #3 fn */
            hbi_rec(&payload, 0x09, module, 17); /* #4 module */
            host[0] = 0; host[1] = 0; host[2] = 0; host[3] = 0;
            hbi_rec(&payload, 0x0D, host, 4);    /* #5 HOST_CLASS -> NULL */
            hbi_write_crafted(path, 3u, 1u, 6u, 4u, 0u, 0u, &payload, 1, 0);
            hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
            expect_jbc_invalid(&r, path);
            break;
        }
        default: /* version 4 (version 3 is now the accepted format) */
            minimal_payload(&payload);
            hbi_write_crafted(path, 4u, 1u, 4u, 3u, 0u, 0u, &payload, 1, 0);
            hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
            expect_jbc_version_number(&r, path, 4ul);
            break;
        }
        hbi_run_free(&r);
        remove(path);
        free(payload.data);
    }

    /* The missing-builtin classification covers all three subcommands with
     * stdout pinned empty by the byte-exact expectations. */
    {
        memset(&payload, 0, sizeof payload);
        host_payload(&payload, 0x0C, "fs.nope");
        hbi_temp_name("_miss3.jbc", path, sizeof path);
        hbi_write_crafted(path, 3u, 1u, 6u, 3u, 0u, 0u, &payload, 1, 0);
        args[1] = path;
        args[0] = "info";
        hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
        expect_jbc_missing_builtin(&r, path);
        hbi_run_free(&r);
        args[0] = "dump";
        hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
        expect_jbc_missing_builtin(&r, path);
        hbi_run_free(&r);
        args[0] = "validate";
        hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
        expect_jbc_missing_builtin(&r, path);
        hbi_run_free(&r);
        remove(path);
        free(payload.data);
    }

    /* File-level errors still map through the A2 text (unchanged). */
    {
        args[0] = "validate";
        args[1] = "hbi_no_such_tool_file.jbc";
        hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
        hbi_expect_full(&r, 3,
                        NULL,
                        "jadeer-jbc: cannot read 'hbi_no_such_tool_file.jbc':"
                        " file not found\n");
        hbi_run_free(&r);
    }
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    hbi_init(argc, argv);
    test_v1_grammar_unchanged();
    test_v2_grammar();
    test_crafted_v2_valid();
    test_negatives();
    return hbi_report("hbi tool");
}
