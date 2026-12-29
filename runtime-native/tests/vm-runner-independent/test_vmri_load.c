/* Independent verification: A1 runner .jbc loading and error mapping —
 * missing files, directories, path keys, corrupted images of every frozen
 * reason class, the 64 MiB ceiling, plus large/cyclic module sanity.
 *
 * Contract: docs/JADEER_VM_RUNNER_CONTRACT.md sections 4/8.3/9 and matrix
 * rows A1-N-02, A1-N-07, A1-P-09, A1-GC-01. */
#include "vmri_check.h"

#define VMRI_TIMEOUT 120000u

/* A minimal valid module used as the corruption base and the baseline run. */
static void build_plain_module(VmriFixture* f) {
    vmri_module_ok_main(f);
}

static void run_expect_load(const char* path, const char* reason) {
    VmriRun r;
    const char* args[] = {path};
    vmri_run(args, 1, NULL, VMRI_TIMEOUT, &r);
    vmri_expect_load(&r, path, reason);
    vmri_run_free(&r);
}

/* ---- Baseline: a valid module loads and runs (exit 0) ---- */

static void test_valid_baseline(void) {
    VmriFixture f;
    VmriRun r;

    vmri_fixture_begin(&f, "_valid.jbc");
    build_plain_module(&f);
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);
    vmri_fixture_end(&f);
}

/* ---- A1-N-02 (path classes): not found / i/o / invalid path ---- */

static void test_path_error_classes(void) {
    VmriRun r;
    const char* empty[] = {""};

    /* Missing entity -> file not found (also echoes a path with spaces). */
    run_expect_load("vmri_missing_quite_long_name_.jbc", "file not found");
    run_expect_load("no such file here.jbc", "file not found");

    /* Directory target -> i/o error. */
    run_expect_load(".", "i/o error");

    /* Empty path token -> BAD_ARG channel -> invalid path (exit 3). */
    vmri_run(empty, 1, NULL, VMRI_TIMEOUT, &r);
    vmri_expect_load(&r, "", "invalid path");
    vmri_run_free(&r);
}

/* ---- A1-N-02 / A1-N-07: every corrupted-image class, no crash ---- */

static void test_bad_images(void) {
    VmriFixture f;
    char bad_path[400];
    size_t k;

    vmri_fixture_begin(&f, "_badimg.jbc");
    build_plain_module(&f);

    for (k = 0; k < (size_t)VMRI_BAD_KIND_COUNT; ++k) {
        VmriRun r;
        VmriBadKind kind = (VmriBadKind)k;
        const char* args[] = {bad_path};
        CHECK(snprintf(bad_path, sizeof bad_path, "%s_%02u.jbc", f.path,
                       (unsigned)k) >= 0);
        vmri_write_bad_image(f.s, f.mod, bad_path, kind);
        vmri_run(args, 1, NULL, VMRI_TIMEOUT, &r);
        if (kind == VMRI_BAD_VERSION4) {
            /* v3-only numbered diagnostic naming the image's version */
            vmri_expect_version_number_reject(&r, bad_path, 4u);
        } else {
            vmri_expect_load(&r, bad_path, vmri_bad_reason(kind));
        }
        vmri_run_free(&r);
        remove(bad_path);
    }

    vmri_fixture_end(&f);
}

/* ---- A1-N-02: file too large (JR_ERR_RANGE, 64 MiB ceiling) ---- */

static void test_file_too_large(void) {
    VmriRun r;
    char path[300];
    char* junk;
    const size_t len = ((size_t)1 << 26) + 1; /* 64 MiB + 1 */
    const char* args[] = {path};

    vmri_temp_name("_toobig.jbc", path, sizeof path);
    junk = (char*)malloc(len);
    CHECK(junk != NULL);
    memset(junk, 'A', len);
    vmri_write_bytes(path, junk, len);
    free(junk);

    vmri_run(args, 1, NULL, VMRI_TIMEOUT, &r);
    vmri_expect_load(&r, path, "file too large");
    vmri_run_free(&r);
    remove(path);
}

/* ---- A1-P-09: large module (2500 functions) loads and runs ---- */

static void test_large_module(void) {
    VmriFixture f;
    VmriRun r;
    enum { NFUNCS = 2500 };
    static JValue funs[NFUNCS];
    static JValue main_consts[NFUNCS];
    static uint32_t main_code[3 * NFUNCS + 2];
    static uint32_t leaf_code[4];
    JValue shared_str;
    size_t i;
    size_t ci = 0;

    vmri_fixture_begin(&f, "_big.jbc");

    shared_str = vmri_str(f.s, "shared-payload");
    j_root_push(f.s, &shared_str);

    leaf_code[0] = vmri_enc(JO_LOAD_CONST, 0); /* shared string */
    leaf_code[1] = vmri_enc(JO_POP, 0);
    leaf_code[2] = vmri_enc(JO_RET, 0);
    leaf_code[3] = vmri_enc(JO_NOP, 0);

    for (i = 0; i < NFUNCS; ++i) {
        char name[32];
        JValue k[1];
        CHECK(snprintf(name, sizeof name, "f%04u", (unsigned)i) >= 0);
        k[0] = shared_str;
        funs[i] = vmri_fn(f.s, name, 0, 0, k, 1, leaf_code, 4);
        vmri_add(f.s, f.mod, funs[i]);
        main_consts[i] = funs[i];
        main_code[ci++] = vmri_enc(JO_LOAD_CONST, (uint32_t)i);
        main_code[ci++] = vmri_enc(JO_CALL, 0);
        main_code[ci++] = vmri_enc(JO_POP, 0);
    }
    main_code[ci++] = vmri_enc(JO_LOAD_NULL, 0);
    main_code[ci++] = vmri_enc(JO_RET, 0);
    vmri_add(f.s, f.mod,
             vmri_fn(f.s, "main", 0, 0, main_consts, NFUNCS, main_code, ci));

    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);
    vmri_fixture_end(&f);
}

/* ---- A1-GC-01: cyclic / shared topology end to end ---- */

static void test_cycle_module(void) {
    VmriFixture f;
    VmriRun r;
    JValue fn_a;
    JValue fn_b;
    JValue cls;
    JValue shared_str;
    JValue leaf_cls;
    JValue mid_cls;
    JValue leaf;
    JValue mid;
    JValue k_a[1];
    JValue k_b[4];
    uint32_t c_a[3];
    uint32_t c_b[2];
    uint32_t c_main[7];
    JValue main_consts[2];

    vmri_fixture_begin(&f, "_cycle.jbc");

    shared_str = vmri_str(f.s, "shared");
    j_root_push(f.s, &shared_str);
    cls = vmri_class(f.s, "Shared", j_value_null());
    j_root_push(f.s, &cls);

    /* fn_a references itself (constant cycle through set_const). */
    k_a[0] = j_value_null();
    c_a[0] = vmri_enc(JO_LOAD_CONST, 0);
    c_a[1] = vmri_enc(JO_POP, 0);
    c_a[2] = vmri_enc(JO_RET, 0);
    fn_a = vmri_fn(f.s, "a", 0, 0, k_a, 1, c_a, 3);
    j_root_push(f.s, &fn_a);
    j_vm_function_set_const(f.s, fn_a, 0, fn_a); /* self-reference */
    vmri_add(f.s, f.mod, fn_a);

    /* fn_b shares the string and class constants and carries a three-level
     * throwable chain (loaded, unused — proves object-graph serialization).
     * The b/chain subgraph is cycle-free in itself (chain ends at leaf). */
    leaf_cls = vmri_class(f.s, "LeafErr", j_value_null());
    mid_cls = vmri_class(f.s, "MidErr", leaf_cls);
    leaf = j_throwable_new(f.s, leaf_cls, vmri_str(f.s, "leaf"),
                           j_value_null());
    mid = j_throwable_new(f.s, mid_cls, vmri_str(f.s, "mid"), leaf);
    j_root_push(f.s, &mid);
    k_b[0] = shared_str;
    k_b[1] = cls;
    k_b[2] = mid;
    k_b[3] = j_value_null();
    c_b[0] = vmri_enc(JO_RET, 0);
    c_b[1] = vmri_enc(JO_NOP, 0);
    fn_b = vmri_fn(f.s, "b", 0, 0, k_b, 3, c_b, 1);
    vmri_add(f.s, f.mod, fn_b);

    main_consts[0] = fn_a;
    main_consts[1] = fn_b;
    c_main[0] = vmri_enc(JO_LOAD_CONST, 0);
    c_main[1] = vmri_enc(JO_CALL, 0);
    c_main[2] = vmri_enc(JO_POP, 0);
    c_main[3] = vmri_enc(JO_LOAD_CONST, 1);
    c_main[4] = vmri_enc(JO_CALL, 0);
    c_main[5] = vmri_enc(JO_POP, 0);
    c_main[6] = vmri_enc(JO_RET, 0);
    vmri_add(f.s, f.mod,
             vmri_fn(f.s, "main", 0, 0, main_consts, 2, c_main, 7));

    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);
    vmri_fixture_end(&f);
}

/* ---- Corrupted image with a real program body: load failure must not
 * execute anything (the module would exit 1 if it ran). ---- */

static void test_bad_image_never_executes(void) {
    VmriFixture f;
    VmriRun r;
    char bad_path[400];
    const char* args[] = {bad_path};

    vmri_fixture_begin(&f, "_badexec.jbc");
    {
        JValue cls = vmri_class(f.s, "Boom", j_value_null());
        JValue thr = j_throwable_new(f.s, cls, vmri_str(f.s, "x"),
                                     j_value_null());
        j_root_push(f.s, &thr);
        vmri_module_thrower(&f, thr);
    }
    CHECK(snprintf(bad_path, sizeof bad_path, "%s.corrupt", f.path) >= 0);
    vmri_write_bad_image(f.s, f.mod, bad_path, VMRI_BAD_CHECKSUM);
    vmri_run(args, 1, NULL, VMRI_TIMEOUT, &r);
    vmri_expect_load(&r, bad_path, "invalid bytecode image");
    vmri_run_free(&r);
    remove(bad_path);
    vmri_fixture_end(&f);
}

/* ---- A1-N-07 wrap-up: a final valid run after all corrupted inputs ---- */

static void test_main_regression(void) {
    VmriFixture f;
    VmriRun r;

    vmri_fixture_begin(&f, "_final.jbc");
    build_plain_module(&f);
    vmri_fixture_write(&f);
    vmri_run_fixture(&f, NULL, 0, VMRI_TIMEOUT, &r);
    vmri_expect_ok(&r);
    vmri_run_free(&r);
    vmri_fixture_end(&f);
}

int main(int argc, char** argv) {
    vmri_set_runner(argc, argv);
    test_valid_baseline();
    test_path_error_classes();
    test_bad_images();
    test_file_too_large();
    test_large_module();
    test_cycle_module();
    test_bad_image_never_executes();
    test_main_regression();
    return vmri_report("vmri load");
}
