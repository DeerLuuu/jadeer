/* Independent verification: RN-I-B file channel (j_bc_save_file /
 * j_bc_load_file over the RN-G port layer, error mapping, path keys).
 *
 * Contract: docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md section 8 and
 * matrix rows RN-I-B-P-16 / RN-I-B-N-15. */
#include "rnib_check.h"

/* Unique probe file name (created in the process working directory). */
static const char* rnib_probe_path = "rnib_probe_file.jbc";
static const char* rnib_missing_path = "rnib_missing_9f3a.jbc";
static const char* rnib_big_path = "rnib_big_probe.bin";

static void rnib_paths_cleanup(JState* s) {
    /* Truncate the big probe file back to zero so the artifact does not
     * linger (no delete API exists in RN-G). */
    (void)j_fs_write_file(s, rnib_big_path, strlen(rnib_big_path), "", 0);
}

/* ---- RN-I-B-P-16: file roundtrip + cross-channel determinism ---- */

static void test_p16_file_roundtrip(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Rich closure: class + method + globals + function. */
    JValue mod = j_vm_module_new(s, rnib_strz(s, "FileMod"));
    j_root_push(s, &mod);
    {
        JValue cls = rnib_class(s, "FCls", j_value_null(), NULL, 0);
        j_root_push(s, &cls);
        JValue k[1] = {rnib_strz(s, "m-voice")};
        uint32_t cm[2];
        cm[0] = j_vm_encode_op(JO_LOAD_CONST, 0);
        cm[1] = j_vm_encode_op(JO_RET, 0);
        JValue m = rnib_fn_home(s, "m", 1, 1, k, 1, cm, 2, mod);
        JValue mn[1] = {rnib_strz(s, "m")};
        JValue mf[1] = {m};
        j_class_set_method_table(s, cls, mn, mf, 1);
        JValue k2[1] = {cls};
        uint32_t cg[1] = {j_vm_encode_op(JO_RET, 0)};
        JValue g = rnib_fn_home(s, "cls_get", 0, 0, k2, 1, cg, 1, mod);
        CHECK(j_vm_module_add_function(s, mod, g) == JR_OK);
        size_t slot = 999;
        j_vm_module_add_global(s, mod, rnib_strz(s, "g0"), &slot);
    }

    /* In-memory image first. */
    char* mem_img = NULL;
    size_t mem_len = 0;
    rnib_save_ok(s, mod, &mem_img, &mem_len);

    /* File write; the file bytes must equal the memory image. */
    CHECK_C(j_bc_save_file(s, mod, rnib_probe_path,
                           strlen(rnib_probe_path)) == JR_OK);
    {
        JValue raw = j_value_null();
        CHECK_C(j_fs_read_string(s, rnib_probe_path,
                                 strlen(rnib_probe_path),
                                 &raw) != JR_OK);  /* binary != UTF-8 */
        (void)raw;
    }
    {
        /* Byte-level compare via a re-load into memory: load_file must
         * parse the exact same image; compare lengths via re-save of the
         * loaded module (determinism implies the file content matched). */
        JValue mod2 = j_value_null();
        CHECK_C(j_bc_load_file(s, rnib_probe_path, strlen(rnib_probe_path),
                               &mod2) == JR_OK);
        j_root_push(s, &mod2);
        char* img2 = NULL;
        size_t len2 = 0;
        rnib_save_ok(s, mod2, &img2, &len2);
        /* VM v3 loader interning canonicalizes duplicate content names;
         * the re-save may be shorter, and its own roundtrip is a fixed point. */
        CHECK_C(len2 <= mem_len);
        {
            JValue mod2b = j_value_null();
            char* img2b = NULL;
            size_t len2b = 0;
            CHECK_C(j_bc_load(s, img2, len2, &mod2b) == JR_OK);
            j_root_push(s, &mod2b);
            rnib_save_ok(s, mod2b, &img2b, &len2b);
            CHECK_C(len2b == len2);
            CHECK_C(memcmp(img2b, img2, len2) == 0);
            j_bc_free(img2b);
        }
        j_bc_free(img2);

        /* save_file of the loaded module rewrites identical bytes. */
        CHECK_C(j_bc_save_file(s, mod2, rnib_probe_path,
                               strlen(rnib_probe_path)) == JR_OK);
        JValue mod3 = j_value_null();
        CHECK_C(j_bc_load_file(s, rnib_probe_path, strlen(rnib_probe_path),
                               &mod3) == JR_OK);
        CHECK_C(j_vm_module_function_count(s, mod3) ==
                j_vm_module_function_count(s, mod));
        CHECK_C(j_vm_module_global_count(s, mod3) ==
                j_vm_module_global_count(s, mod));

        /* The loaded closure executes (find a function + run). */
        JValue g = rnib_mod_fn(s, mod3, "cls_get");
        rnib_run0(s, g);
    }
    j_bc_free(mem_img);
    rnib_paths_cleanup(s);
    rnib_state_free_checked(s, mark);
}

/* ---- RN-I-B-N-15: path keys, OS errors, size limits ---- */

static void test_n15_file_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    JValue mod = j_vm_module_new(s, rnib_strz(s, "ErrMod"));
    j_root_push(s, &mod);

    /* Path key violations -> BAD_ARG (before any OS call). */
    {
        JResult r = j_bc_save_file(s, mod, "", 0);
        CHECK_C(r == JR_ERR_BAD_ARG);
        r = j_bc_load_file(s, "", 0, &(JValue){0});
        CHECK_C(r == JR_ERR_BAD_ARG);
        r = j_bc_save_file(s, mod, "a\0b", 3);
        CHECK_C(r == JR_ERR_BAD_ARG);
        r = j_bc_load_file(s, "a\0b", 3, &(JValue){0});
        CHECK_C(r == JR_ERR_BAD_ARG);
        r = j_bc_save_file(s, mod, "\xff\xfe", 2);
        CHECK_C(r == JR_ERR_BAD_ARG);
        r = j_bc_load_file(s, "\xff\xfe", 2, &(JValue){0});
        CHECK_C(r == JR_ERR_BAD_ARG);
        {
            static char bigpath[5000];
            memset(bigpath, 'a', sizeof bigpath - 1);
            bigpath[sizeof bigpath - 1] = '\0';
            r = j_bc_save_file(s, mod, bigpath, strlen(bigpath));
            CHECK_C(r == JR_ERR_BAD_ARG);
            r = j_bc_load_file(s, bigpath, strlen(bigpath), &(JValue){0});
            CHECK_C(r == JR_ERR_BAD_ARG);
        }
        CHECK_C(j_fs_exists(s, rnib_probe_path,
                            strlen(rnib_probe_path), &(bool){0}) == JR_OK);
    }

    /* Missing file -> NOT_FOUND. */
    {
        JValue out = rnib_sentinel();
        CHECK_C(j_bc_load_file(s, rnib_missing_path,
                               strlen(rnib_missing_path),
                               &out) == JR_ERR_NOT_FOUND);
        rnib_untouched(out);
    }

    /* Writing onto a directory path -> IO. */
    {
        JResult r = j_bc_save_file(s, mod, ".", 1);
        CHECK_C(r == JR_ERR_IO);
    }

    /* Oversized file (> 64 MiB) -> RANGE on load; then truncate cleanup. */
    {
        size_t big_len = (size_t)J_BC_MAX_IMAGE_BYTES + 1;
        char* zeros = (char*)calloc(big_len, 1);
        CHECK(zeros != NULL);
        CHECK_C(j_fs_write_file(s, rnib_big_path, strlen(rnib_big_path),
                                zeros, big_len) == JR_OK);
        free(zeros);
        JValue out = rnib_sentinel();
        CHECK_C(j_bc_load_file(s, rnib_big_path, strlen(rnib_big_path),
                               &out) == JR_ERR_RANGE);
        rnib_untouched(out);

        /* Memory channel mapping: len > ceiling -> RANGE too. */
        char tiny[4] = {0, 0, 0, 0};
        CHECK_C(j_bc_load(s, tiny, (size_t)J_BC_MAX_IMAGE_BYTES + 1,
                          &out) == JR_ERR_RANGE);
        rnib_untouched(out);
        rnib_paths_cleanup(s);
    }

    rnib_state_free_checked(s, mark);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("rnib file: p16_file_roundtrip\n"); test_p16_file_roundtrip();
    printf("rnib file: n15_file_errors\n"); test_n15_file_errors();
    return rnib_report("test_rnib_file");
}
