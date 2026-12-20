/* Independent RN-G verification: stdout/stderr sinks -- contract matrix
 * RN-G-P-11..RN-G-P-14 and abort classes RN-G-N-02 / RN-G-N-03 (child
 * processes; plus the remaining s==NULL programming errors of 10.1 for the
 * io family).
 *
 * Contract: docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md (frozen round 1). */
#include "rng_check.h"

/* RN-G-P-11: default sinks write and flush with JR_OK and never allocate. */
static void p11_default_sinks(JState* s) {
    size_t before = j_gc_object_count(s);

    CHECK_RESULT(j_io_write_stdout(s, "stdout-default", 14), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, "stderr-default", 14), JR_OK);
    /* bytes == NULL with len == 0 is a JR_OK no-op on the default path. */
    CHECK_RESULT(j_io_write_stdout(s, NULL, 0), JR_OK);
    CHECK_RESULT(j_io_write_stdout(s, "x", 0), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, NULL, 0), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, "y", 0), JR_OK);
    CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
    CHECK_RESULT(j_io_flush_stderr(s), JR_OK);
    CHECK_C(j_gc_object_count(s) == before);
    /* Fresh default state: the registry is all-NULL (zero-init contract). */
    CHECK_C(s->platform.stdout_fn == NULL);
    CHECK_C(s->platform.stdout_ctx == NULL);
    CHECK_C(s->platform.stderr_fn == NULL);
    CHECK_C(s->platform.stderr_ctx == NULL);

    printf("RN-G-P-11 default sinks: OK\n");
}

/* RN-G-P-12: injected sinks -- call-order concatenation of raw bytes, ctx
 * passthrough, len==0 never calls the sink, sink return codes propagated
 * verbatim, stdout/stderr independent, per-JState registry isolation, and
 * zero GC allocation across every call. */
static void p12_injected_sinks(JState* s, JState* s2) {
    RngSink out_sink;
    RngSink err_sink;
    RngSink sink2;
    static const char nulseg[3] = {'x', '\0', 'y'};
    size_t before;
    size_t before2;

    rng_sink_init(&out_sink);
    rng_sink_init(&err_sink);
    rng_sink_init(&sink2);
    before = j_gc_object_count(s);
    before2 = j_gc_object_count(s2);

    j_io_set_stdout_sink(s, rng_capture_sink, &out_sink);
    j_io_set_stderr_sink(s, rng_capture_sink, &err_sink);
    CHECK_C(s->platform.stdout_fn == rng_capture_sink);
    CHECK_C(s->platform.stdout_ctx == &out_sink);
    CHECK_C(s->platform.stderr_fn == rng_capture_sink);
    CHECK_C(s->platform.stderr_ctx == &err_sink);

    /* len == 0: JR_OK and the sink is never invoked. */
    CHECK_RESULT(j_io_write_stdout(s, NULL, 0), JR_OK);
    CHECK_RESULT(j_io_write_stdout(s, "ignored", 0), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, NULL, 0), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, "ignored", 0), JR_OK);
    CHECK_C(out_sink.calls == 0);
    CHECK_C(err_sink.calls == 0);

    /* Multiple writes concatenate in exact call order, raw bytes incl. NUL;
     * each write reaches the sink exactly once (no runtime buffering). */
    CHECK_RESULT(j_io_write_stdout(s, "ab", 2), JR_OK);
    CHECK_RESULT(j_io_write_stdout(s, "c", 1), JR_OK);
    CHECK_RESULT(j_io_write_stdout(s, nulseg, 3), JR_OK);
    for (int i = 0; i < 4; ++i) {
        CHECK_RESULT(j_io_write_stdout(s, "w~", 2), JR_OK);
    }
    CHECK_C(out_sink.calls == 7);
    CHECK_C(out_sink.len == 6 + 8);
    CHECK_C(memcmp(out_sink.data, "abcx\0y", 6) == 0);
    CHECK_C(memcmp(out_sink.data + 6, "w~w~w~w~", 8) == 0);
    CHECK_C(err_sink.calls == 0);

    /* stderr is an independent sink. */
    CHECK_RESULT(j_io_write_stderr(s, "err", 3), JR_OK);
    CHECK_C(err_sink.calls == 1);
    CHECK_C(err_sink.len == 3);
    CHECK_C(memcmp(err_sink.data, "err", 3) == 0);
    CHECK_C(out_sink.len == 14); /* stdout untouched */

    /* Injected flush is a JR_OK no-op: no sink invocation. */
    CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
    CHECK_RESULT(j_io_flush_stderr(s), JR_OK);
    CHECK_C(out_sink.calls == 7);
    CHECK_C(err_sink.calls == 1);

    /* Sink return codes are propagated verbatim (incl. a JResult a default
     * write could never produce). */
    out_sink.fail_code = (int)JR_ERR_IO;
    CHECK_RESULT(j_io_write_stdout(s, "z", 1), JR_ERR_IO);
    out_sink.fail_code = (int)JR_ERR_RANGE;
    CHECK_RESULT(j_io_write_stdout(s, "z", 1), JR_ERR_RANGE);
    err_sink.fail_code = (int)JR_ERR_BAD_STATE;
    CHECK_RESULT(j_io_write_stderr(s, "z", 1), JR_ERR_BAD_STATE);
    out_sink.fail_code = 0;
    err_sink.fail_code = 0;
    CHECK_C(out_sink.calls == 9); /* the sink WAS invoked and refused */
    CHECK_C(err_sink.calls == 2);
    CHECK_C(out_sink.len == 14); /* refused bytes are not captured */

    /* The sink registry is per JState (2.4): s2's sink is independent. */
    j_io_set_stdout_sink(s2, rng_capture_sink, &sink2);
    CHECK_RESULT(j_io_write_stdout(s2, "S2", 2), JR_OK);
    CHECK_C(sink2.calls == 1);
    CHECK_C(sink2.len == 2);
    CHECK_C(memcmp(sink2.data, "S2", 2) == 0);
    CHECK_C(out_sink.calls == 9); /* s's sink untouched by s2's writes */
    CHECK_RESULT(j_io_write_stdout(s, "s1", 2), JR_OK);
    CHECK_C(sink2.calls == 1);

    /* Writes and flushes never allocate. */
    CHECK_C(j_gc_object_count(s) == before);
    CHECK_C(j_gc_object_count(s2) == before2);

    printf("RN-G-P-12 injected sinks: OK\n");
}

/* RN-G-P-13: restoring the default clears fn AND ctx (white-box) and the
 * default write/flush path works again without touching the old sink. */
static void p13_restore_default(JState* s) {
    RngSink sink;

    rng_sink_init(&sink);
    j_io_set_stdout_sink(s, rng_capture_sink, &sink);
    j_io_set_stderr_sink(s, rng_capture_sink, &sink);
    CHECK_RESULT(j_io_write_stdout(s, "inj", 3), JR_OK);
    CHECK_RESULT(j_io_flush_stdout(s), JR_OK); /* no-op: calls stay 1 */
    CHECK_C(sink.calls == 1);

    /* Restore with a stale non-NULL ctx: both fields must clear. */
    j_io_set_stdout_sink(s, NULL, &sink);
    CHECK_C(s->platform.stdout_fn == NULL);
    CHECK_C(s->platform.stdout_ctx == NULL);
    j_io_set_stderr_sink(s, NULL, &sink);
    CHECK_C(s->platform.stderr_fn == NULL);
    CHECK_C(s->platform.stderr_ctx == NULL);

    CHECK_RESULT(j_io_write_stdout(s, "back", 4), JR_OK);
    CHECK_RESULT(j_io_write_stderr(s, "back", 4), JR_OK);
    CHECK_RESULT(j_io_flush_stdout(s), JR_OK);
    CHECK_RESULT(j_io_flush_stderr(s), JR_OK);
    CHECK_C(sink.calls == 1); /* the default path never sees the old sink */

    printf("RN-G-P-13 restore default / flush no-op: OK\n");
}

/* RN-G-P-14: rebinding A -> B is immediately effective; a NULL fn restores
 * the default even with a non-NULL ctx; ctx may itself be NULL. */
static void p14_rebind(JState* s) {
    RngSink a;
    RngSink b;

    rng_sink_init(&a);
    rng_sink_init(&b);
    j_io_set_stdout_sink(s, rng_capture_sink, &a);
    CHECK_RESULT(j_io_write_stdout(s, "A", 1), JR_OK);
    j_io_set_stdout_sink(s, rng_capture_sink, &b);
    CHECK_RESULT(j_io_write_stdout(s, "B", 1), JR_OK);
    CHECK_C(a.calls == 1 && a.len == 1 && a.data[0] == 'A');
    CHECK_C(b.calls == 1 && b.len == 1 && b.data[0] == 'B');
    CHECK_C(s->platform.stdout_ctx == &b);

    /* A NULL ctx is stored as-is; the sink proves it received NULL by
     * returning JR_ERR_BAD_ARG, which must be propagated verbatim. */
    j_io_set_stdout_sink(s, rng_capture_sink, NULL);
    CHECK_C(s->platform.stdout_fn == rng_capture_sink);
    CHECK_C(s->platform.stdout_ctx == NULL);
    CHECK_RESULT(j_io_write_stdout(s, "N", 1), JR_ERR_BAD_ARG);
    CHECK_C(b.calls == 1); /* the bound-but-unreachable ctx is not used */

    j_io_set_stdout_sink(s, NULL, NULL);
    CHECK_C(s->platform.stdout_fn == NULL);
    CHECK_C(s->platform.stdout_ctx == NULL);
    j_io_set_stderr_sink(s, NULL, NULL);
    CHECK_C(s->platform.stderr_fn == NULL);
    CHECK_C(s->platform.stderr_ctx == NULL);

    printf("RN-G-P-14 sink rebinding: OK\n");
}

/* ---- Abort-class child modes (N-02, N-03 and the 10.1 io set) ---- */

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    if (strcmp(mode, "stdout-null-state") == 0) {           /* RN-G-N-02 */
        (void)j_io_write_stdout(NULL, "x", 1);
    } else if (strcmp(mode, "stderr-null-state") == 0) {
        (void)j_io_write_stderr(NULL, "x", 1);
    } else if (strcmp(mode, "flush-null-state") == 0) {
        (void)j_io_flush_stdout(NULL);
    } else if (strcmp(mode, "flush-stderr-null-state") == 0) {
        (void)j_io_flush_stderr(NULL);
    } else if (strcmp(mode, "set-stdout-null-state") == 0) {
        j_io_set_stdout_sink(NULL, NULL, NULL);
    } else if (strcmp(mode, "set-stderr-null-state") == 0) {
        j_io_set_stderr_sink(NULL, NULL, NULL);
    } else if (strcmp(mode, "stdout-null-bytes") == 0) {    /* RN-G-N-03 */
        (void)j_io_write_stdout(s, NULL, 1);
    } else if (strcmp(mode, "stderr-null-bytes") == 0) {
        (void)j_io_write_stderr(s, NULL, 1);
    } else if (strcmp(mode, "fs-write-null-bytes") == 0) {  /* RN-G-N-03 */
        (void)j_fs_write_file(s, "p", 1, NULL, 1);
    }
    j_rt_free(s);
    exit(0);
}

int main(int argc, char** argv) {
    JState* s = NULL;
    JState* s2 = NULL;
    static const char* const modes[] = {
        "stdout-null-state",     "stderr-null-state",
        "flush-null-state",      "flush-stderr-null-state",
        "set-stdout-null-state", "set-stderr-null-state",
        "stdout-null-bytes",     "stderr-null-bytes",
        "fs-write-null-bytes"};

#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1) {
        abort_child_mode(argv[1]);
        return 0;
    }

    s = j_rt_new();
    CHECK(s != NULL);
    s2 = j_rt_new();
    CHECK(s2 != NULL);

    p11_default_sinks(s);
    p12_injected_sinks(s, s2);
    p13_restore_default(s);
    p14_rebind(s);

    rng_expect_aborts(argv[0], modes,
                      sizeof(modes) / sizeof(modes[0]), "RN-G io");

    j_rt_free(s2);
    j_rt_free(s);
    return rng_report("test_rng_stdio");
}
