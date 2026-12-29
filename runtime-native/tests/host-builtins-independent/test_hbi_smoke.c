/* Independent verification: bootstrap-like end-to-end smoke (RN-J-P-08) 鈥? * a builder-generated self-copying program that reads a source file,
 * writes it to stdout and to a second file, and saves its own module
 * image; the saved copy is byte-identical to the original image (fixed
 * point) and re-running the copy reproduces the fixed point in a fresh
 * working directory.  The jbc tool reports the product as JADEERBC v2
 * with the expected builtin counts (contract
 * docs/JADEER_HOST_BUILTINS_CONTRACT.md 5.14/12, RN-J-P-08). */
#include "hbi_check.h"

#define TIMEOUT 120000u

static const char* const k_src_bytes =
    "# bootstrap smoke source\n"
    "line two with h\xc3\xa9llo utf-8\n";

/* main() of the self-copy program:
 *   text = fs.read_text(src)
 *   stdout.write(text)
 *   fs.write_text(out, text)
 *   bc.save_file(copy) */
static void build_selfcopy_program(HbiFixture* f, const char* src,
                                   const char* out, const char* copy) {
    HbiProg p;
    hbi_prog_reset(&p);
    {
        size_t bf = hbi_p_const(&p, hbi_builtin(f->s, "bc.save_file"));
        size_t cp = hbi_p_const(&p, hbi_str(f->s, copy));
        size_t fr = hbi_p_const(&p, hbi_builtin(f->s, "fs.read_text"));
        size_t sp = hbi_p_const(&p, hbi_str(f->s, src));
        size_t cw = hbi_p_const(&p, hbi_builtin(f->s, "stdout.write"));
        size_t fw = hbi_p_const(&p, hbi_builtin(f->s, "fs.write_text"));
        size_t op = hbi_p_const(&p, hbi_str(f->s, out));

        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)fr);   /* 0 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)sp);   /* 1 */
        hbi_p_op(&p, JO_CALL, 1);                    /* 2 -> text */
        hbi_p_op(&p, JO_STORE_LOCAL, 0);             /* 3 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);   /* 4 */
        hbi_p_op(&p, JO_LOAD_LOCAL, 0);              /* 5 */
        hbi_p_op(&p, JO_CALL, 1);                    /* 6 */
        hbi_p_op(&p, JO_POP, 0);                     /* 7 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)fw);   /* 8 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)op);   /* 9 */
        hbi_p_op(&p, JO_LOAD_LOCAL, 0);              /* 10 */
        hbi_p_op(&p, JO_CALL, 2);                    /* 11 */
        hbi_p_op(&p, JO_POP, 0);                     /* 12 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)bf);   /* 13 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cp);   /* 14 */
        hbi_p_op(&p, JO_CALL, 1);                    /* 15 */
        hbi_p_op(&p, JO_POP, 0);                     /* 16 */
        hbi_p_op(&p, JO_LOAD_NULL, 0);               /* 17 */
        hbi_p_op(&p, JO_RET, 0);                     /* 18 */
    }
    hbi_p_fn(&p, f, "main", 0, 1);
}

int main(int argc, char** argv) {
/* Suppress the MSVC Debug CRT abort dialog (unexpected aborts must fail
 * fast; precedent: main-repo test mains). */
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    HbiFixture f;
    HbiRun r;
    char src[64];
    char out[64];
    char copy[64];
    char dir[64];
    char round2_src[200];
    char round2_copy[200];
    char* original = NULL;
    size_t original_len = 0;
    char* copy_bytes = NULL;
    size_t copy_len = 0;
    char* out_bytes = NULL;
    size_t out_len = 0;
    char* r2_bytes = NULL;
    size_t r2_len = 0;
    const char* args[2];
    const char* vm_args[3];

    hbi_init(argc, argv);

    hbi_temp_name("_src.txt", src, sizeof src);
    hbi_temp_name("_out.txt", out, sizeof out);
    hbi_temp_name("_copy.jbc", copy, sizeof copy);
    hbi_temp_name("_r2", dir, sizeof dir);

    /* Fixture: the source file the program reads. */
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        CHECK(j_fs_write_file(s, src, strlen(src), k_src_bytes,
                              strlen(k_src_bytes)) == JR_OK);
        j_rt_free(s);
    }

    /* Round 1: build, save, run. */
    hbi_fixture_begin(&f, "_selfcopy.jbc");
    build_selfcopy_program(&f, src, out, copy);
    hbi_fixture_write(&f);
    hbi_read_file_bytes(f.path, &original, &original_len);
    {
        HbiHeader h;
        hbi_read_header(f.path, &h);
        CHECK_C(h.version == 3u); /* VM v3: single accepted format (builtins -> HOST records) */
    }
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 0, k_src_bytes, NULL);
    hbi_run_free(&r);
    hbi_fixture_end(&f);

    /* The program's side channels match the source bytes. */
    hbi_read_file_bytes(out, &out_bytes, &out_len);
    CHECK_C(out_len == strlen(k_src_bytes));
    CHECK_C(memcmp(out_bytes, k_src_bytes, out_len) == 0);

    /* Fixed point: bc.save_file(copy) == the loaded image, byte for byte. */
    hbi_read_file_bytes(copy, &copy_bytes, &copy_len);
    CHECK_C(copy_len == original_len);
    CHECK_C(memcmp(copy_bytes, original, original_len) == 0);

    /* The tool sees the product as a v2 image with builtin=3. */
    args[0] = "info";
    args[1] = copy;
    hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
    CHECK_C(r.exit_code == 0 && r.err_len == 0);
    hbi_expect_out_contains(&r, "format: JADEERBC v3\n");
    hbi_expect_out_contains(&r, " builtin=4 hostclass=0\n");
    hbi_run_free(&r);
    args[0] = "validate";
    hbi_run_jbc(args, 2, NULL, TIMEOUT, &r);
    hbi_expect_full(&r, 0, hbi_valid_line(copy), NULL);
    hbi_run_free(&r);

    /* Round 2: run the copy itself in a fresh directory; it must reproduce
     * the fixed point there (reading a fresh copy of the source). */
    hbi_mkdir(dir);
    /* The program's path constants are bare leaf names, so the round-2
     * source file must carry the same leaf inside the child CWD. */
    CHECK(snprintf(round2_src, sizeof round2_src, "%s\\%s", dir, src) >= 0);
#if !defined(_WIN32)
    CHECK(snprintf(round2_src, sizeof round2_src, "%s/%s", dir, src) >= 0);
#endif
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        CHECK(j_fs_write_file(s, round2_src, strlen(round2_src), k_src_bytes,
                              strlen(k_src_bytes)) == JR_OK);
        j_rt_free(s);
    }
    /* The copy program writes copy/out with its own relative leaf names
     * (path constants are bare file names in round 2's CWD).  Re-run the
     * ORIGINAL program bytes (the copy), which reference the same leaf
     * names used at build time; run it with cwd = dir and an absolute
     * module path (the runner resolves the module against the child CWD). */
    {
        char abs_copy[400];
        hbi_abs_path(copy, abs_copy, sizeof abs_copy);
        vm_args[0] = abs_copy;
        vm_args[1] = NULL;
    }
    hbi_run_ex(g_vm, vm_args, 1, dir, TIMEOUT, &r);
    /* the copy program writes the source text again (same program bytes) */
    hbi_expect_full(&r, 0, k_src_bytes, NULL);
    hbi_run_free(&r);
    CHECK(snprintf(round2_copy, sizeof round2_copy, "%s\\%s", dir,
                   (strrchr(copy, '\\') != NULL ? strrchr(copy, '\\') + 1
                                                : copy)) >= 0);
#if !defined(_WIN32)
    CHECK(snprintf(round2_copy, sizeof round2_copy, "%s/%s", dir,
                   (strrchr(copy, '/') != NULL ? strrchr(copy, '/') + 1
                                               : copy)) >= 0);
#endif
    hbi_read_file_bytes(round2_copy, &r2_bytes, &r2_len);
    CHECK_C(r2_len == original_len);
    CHECK_C(memcmp(r2_bytes, original, original_len) == 0);

    /* Cleanup. */
    remove(round2_copy);
    {
        char round2_out[200];
        CHECK(snprintf(round2_out, sizeof round2_out, "%s\\%s", dir,
                       (strrchr(out, '\\') != NULL ? strrchr(out, '\\') + 1
                                                   : out)) >= 0);
#if !defined(_WIN32)
        CHECK(snprintf(round2_out, sizeof round2_out, "%s/%s", dir,
                       (strrchr(out, '/') != NULL ? strrchr(out, '/') + 1
                                                  : out)) >= 0);
#endif
        remove(round2_out);
        remove(round2_src);
        hbi_rmdir(dir);
    }
    free(r2_bytes);
    free(out_bytes);
    free(copy_bytes);
    free(original);
    remove(src);
    remove(out);
    remove(copy);
    return hbi_report("hbi smoke");
}
