/* Independent RN-G verification: process context -- argv registry
 * (j_process_set_args / j_process_args), environment reads (j_process_env),
 * clocks (j_time_monotonic_ms / j_time_unix_ms): contract matrix
 * RN-G-P-15..RN-G-P-19 and abort class RN-G-N-04 (child processes).
 *
 * Contract: docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md (frozen round 1).
 * The runtime env API is read-only; the test arranges the process
 * environment itself with OS calls (permitted by contract 8.2/13). */
#include "rng_check.h"

static char g_env_u8[64];
static char g_env_empty[64];
static char g_env_missing[64];
static char g_env_bad[64];
/* "cafe(U+00E9)-U+1F600": non-ASCII value, 10 bytes, 6 code points. */
static const char g_utf8_val[] = "caf\xC3\xA9-\xF0\x9F\x98\x80";

static void init_env_names(void) {
    int n;
    n = snprintf(g_env_u8, sizeof(g_env_u8), "JADEER_RNV_U8_%lu", rng_pid());
    CHECK(n > 0 && (size_t)n < sizeof(g_env_u8));
    n = snprintf(g_env_empty, sizeof(g_env_empty), "JADEER_RNV_EMPTY_%lu",
                 rng_pid());
    CHECK(n > 0 && (size_t)n < sizeof(g_env_empty));
    n = snprintf(g_env_missing, sizeof(g_env_missing),
                 "JADEER_RNV_MISSING_%lu", rng_pid());
    CHECK(n > 0 && (size_t)n < sizeof(g_env_missing));
    n = snprintf(g_env_bad, sizeof(g_env_bad), "JADEER_RNV_BAD_%lu",
                 rng_pid());
    CHECK(n > 0 && (size_t)n < sizeof(g_env_bad));
}

static void copy_cstr(char* dest, size_t cap, const char* src) {
    size_t n = strlen(src);
    CHECK(n + 1 <= cap);
    memcpy(dest, src, n + 1);
}

static void scribble(char* buf, size_t cap) {
    memset(buf, 'Z', cap);
    buf[cap - 1] = '\0';
}

/* RN-G-P-15 + RN-G-P-16 (order matters inside one process: the registry can
 * be set at most once, so the failure case runs before the success case).
 *
 * P-15: set/args round trip exact; deep copy (mutating the host buffers
 * after set_args leaves the registry unchanged); unregistered queries give
 * fresh empty Arrays; each query returns a new Array (mutating one result
 * does not affect later calls).
 * P-16: an invalid-UTF-8 entry fails with INVALID_UTF8, zero side effects,
 * and does NOT consume the single registration opportunity. */
static void p15_p16_argv(JState* s) {
    char host0[32];
    char host1[32];
    char host2[64];
    const char* av[3];
    const char* bad_av[2];
    static char bad_entry[] = "ok\xFF";
    JValue a1;
    JValue a2;
    JValue args;
    JValue second;
    JValue third;
    JValue probe;
    size_t before;

    /* Unregistered: a fresh empty Array per call (both allocate exactly one
     * object; distinct handles prove a new array each time). */
    before = j_gc_object_count(s);
    a1 = j_process_args(s);
    CHECK_C(a1.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, a1) == 0);
    CHECK_C(j_gc_object_count(s) == before + 1);
    a2 = j_process_args(s);
    CHECK_C(a2.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, a2) == 0);
    CHECK_C(a2.as.ptr != a1.as.ptr);
    CHECK_C(j_gc_object_count(s) == before + 2);

    /* Invalid entry: INVALID_UTF8 with zero side effects; the registry
     * stays empty, and the one registration is still available. */
    bad_av[0] = "ok";
    bad_av[1] = bad_entry;
    before = j_gc_object_count(s);
    CHECK_RESULT(j_process_set_args(2, bad_av), JR_ERR_INVALID_UTF8);
    CHECK_C(j_gc_object_count(s) == before);
    probe = j_process_args(s);
    CHECK_C(probe.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, probe) == 0);

    /* Successful registration deep-copies immediately. */
    copy_cstr(host0, sizeof(host0), "prog");
    copy_cstr(host1, sizeof(host1), "arg-one");
    copy_cstr(host2, sizeof(host2), g_utf8_val);
    av[0] = host0;
    av[1] = host1;
    av[2] = host2;
    CHECK_RESULT(j_process_set_args(3, av), JR_OK);
    /* The host may legally scribble its buffers after set_args returns:
     * the registry must hold its own deep copy. */
    scribble(host0, sizeof(host0));
    scribble(host1, sizeof(host1));
    scribble(host2, sizeof(host2));

    args = j_process_args(s);
    CHECK_C(args.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, args) == 3);
    rng_check_jstring(s, j_array_get(s, args, 0), "prog", 4);
    rng_check_jstring(s, j_array_get(s, args, 1), "arg-one", 7);
    rng_check_jstring(s, j_array_get(s, args, 2), g_utf8_val,
                      sizeof(g_utf8_val) - 1);
    CHECK_C(j_string_codepoint_count(s, j_array_get(s, args, 2)) == 6);

    /* Every call returns a NEW Array; mutating one result leaves later
     * results untouched (deep-copy semantics extend to the results). */
    second = j_process_args(s);
    CHECK_C(second.tag == JV_ARRAY);
    CHECK_C(second.as.ptr != args.as.ptr);
    j_array_push(s, args, j_value_null());
    CHECK_C(j_array_len(s, args) == 4);
    third = j_process_args(s);
    CHECK_C(j_array_len(s, third) == 3);
    rng_check_jstring(s, j_array_get(s, third, 2), g_utf8_val,
                      sizeof(g_utf8_val) - 1);

    printf("RN-G-P-15 argv registry: OK\n");
    printf("RN-G-P-16 argv invalid entry: OK\n");
}

/* RN-G-P-17: env hit (non-ASCII value) -> exact JString; empty value -> a
 * len-0 JString (strictly distinct from JV_NULL); missing -> JR_OK +
 * JV_NULL; invalid name classes -> BAD_ARG with *out untouched. */
static void p17_env(JState* s) {
    char nul_name[3];
    static char bad_utf8_name[] = "\xFF" "E";
    char eq_name[3];
    char lead_eq[2];
    char* over_name;
    char* longname;
    const char* names[6];
    size_t lens[6];
    JValue ev;
    size_t before;

    rng_env_set(g_env_u8, g_utf8_val);
    ev = rng_sentinel();
    CHECK_RESULT(j_process_env(s, g_env_u8, strlen(g_env_u8), &ev), JR_OK);
    rng_check_jstring(s, ev, g_utf8_val, sizeof(g_utf8_val) - 1);
    CHECK_C(j_string_codepoint_count(s, ev) == 6);

    rng_env_set(g_env_empty, "");
    ev = rng_sentinel();
    CHECK_RESULT(j_process_env(s, g_env_empty, strlen(g_env_empty), &ev),
                 JR_OK);
    CHECK_C(ev.tag == JV_STRING);
    CHECK_C(j_string_len(s, ev) == 0); /* empty value != JV_NULL */

    before = j_gc_object_count(s);
    ev = rng_sentinel();
    CHECK_RESULT(j_process_env(s, g_env_missing, strlen(g_env_missing), &ev),
                 JR_OK);
    CHECK_C(ev.tag == JV_NULL);
    CHECK_C(j_gc_object_count(s) == before); /* missing: no allocation */

    /* Name classes -> BAD_ARG, *out untouched, zero objects:
     * empty / embedded NUL / invalid UTF-8 / over the limit /
     * '=' inside the name / leading '='. */
    nul_name[0] = 'A';
    nul_name[1] = '\0';
    nul_name[2] = 'B';
    eq_name[0] = 'A';
    eq_name[1] = '=';
    eq_name[2] = 'B';
    lead_eq[0] = '=';
    lead_eq[1] = 'A';
    over_name = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 2);
    CHECK(over_name != NULL);
    memset(over_name, 'E', J_PLATFORM_MAX_TEXT_BYTES + 2);
    names[0] = "";
    lens[0] = 0;
    names[1] = nul_name;
    lens[1] = 3;
    names[2] = bad_utf8_name;
    lens[2] = 2;
    names[3] = over_name;
    lens[3] = J_PLATFORM_MAX_TEXT_BYTES + 1;
    names[4] = eq_name;
    lens[4] = 3;
    names[5] = lead_eq;
    lens[5] = 2;
    for (size_t k = 0; k < 6; ++k) {
        before = j_gc_object_count(s);
        ev = rng_sentinel();
        CHECK_RESULT(j_process_env(s, names[k], lens[k], &ev),
                     JR_ERR_BAD_ARG);
        rng_expect_untouched(ev);
        CHECK_C(j_gc_object_count(s) == before);
    }

    /* A 4096-byte name passes validation (here: missing -> JV_NULL);
     * 4097 -> BAD_ARG. */
    longname = (char*)malloc(J_PLATFORM_MAX_TEXT_BYTES + 2);
    CHECK(longname != NULL);
    memset(longname, 'J', J_PLATFORM_MAX_TEXT_BYTES + 1);
    ev = rng_sentinel();
    CHECK_RESULT(j_process_env(s, longname, J_PLATFORM_MAX_TEXT_BYTES, &ev),
                 JR_OK);
    CHECK_C(ev.tag == JV_NULL);
    ev = rng_sentinel();
    CHECK_RESULT(j_process_env(s, longname, J_PLATFORM_MAX_TEXT_BYTES + 1,
                               &ev),
                 JR_ERR_BAD_ARG);
    rng_expect_untouched(ev);

    free(over_name);
    free(longname);
    printf("RN-G-P-17 env reads: OK\n");
}

/* RN-G-P-18: an OS-produced value that is not valid UTF-8 fails with
 * JR_ERR_INVALID_UTF8, *out untouched, zero objects.
 * Windows: a lone surrogate set via SetEnvironmentVariableW; POSIX: raw
 * invalid bytes via setenv. */
static void p18_env_bad_value(JState* s) {
    size_t before;
    JValue ev;

#if defined(_WIN32)
    {
        wchar_t* wn = rng_utf8_to_wide(g_env_bad);
        wchar_t badw[2];
        badw[0] = (wchar_t)0xD800;
        badw[1] = L'\0';
        CHECK(SetEnvironmentVariableW(wn, badw) != 0);
        free(wn);
    }
#else
    rng_env_set(g_env_bad, "\xFF\xFE");
#endif

    before = j_gc_object_count(s);
    ev = rng_sentinel();
    CHECK_RESULT(j_process_env(s, g_env_bad, strlen(g_env_bad), &ev),
                 JR_ERR_INVALID_UTF8);
    rng_expect_untouched(ev);
    CHECK_C(j_gc_object_count(s) == before);

    printf("RN-G-P-18 env invalid UTF-8 value: OK\n");
}

/* RN-G-P-19: clocks need no JState, cannot fail, and satisfy the frozen
 * property assertions: monotonic non-decreasing across adjacent calls and
 * unix wall time inside the 2026..2100 UTC window (no sleep). */
static void p19_clocks(void) {
    uint64_t prev = j_time_monotonic_ms();
    int64_t wall = j_time_unix_ms();

    for (int i = 0; i < 16; ++i) {
        uint64_t now = j_time_monotonic_ms();
        CHECK_C(now >= prev);
        prev = now;
    }
    CHECK_C(wall >= 1767225600000LL); /* 2026-01-01 UTC */
    CHECK_C(wall <= 4102444800000LL); /* 2100-01-01 UTC */

    printf("RN-G-P-19 clock properties: OK\n");
}

/* ---- Abort-class child modes (N-04 and the 10.1 process set) ---- */

static void abort_child_mode(const char* mode) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    if (strcmp(mode, "set-args-twice") == 0) {                /* RN-G-N-04 */
        const char* av[1];
        av[0] = "x";
        CHECK(j_process_set_args(1, av) == JR_OK);
        (void)j_process_set_args(1, av);
    } else if (strcmp(mode, "set-args-negative") == 0) {
        (void)j_process_set_args(-1, NULL);
    } else if (strcmp(mode, "args-null-state") == 0) {
        (void)j_process_args(NULL);
    } else if (strcmp(mode, "env-null-state") == 0) {
        JValue out = j_value_null();
        (void)j_process_env(NULL, "p", 1, &out);
    } else if (strcmp(mode, "env-out-null") == 0) {
        (void)j_process_env(s, "p", 1, NULL);
    } else if (strcmp(mode, "args-empty-ok") == 0) {
        /* argc == 0 registers an empty argv (argv may be NULL). */
        JValue a;
        CHECK(j_process_set_args(0, NULL) == JR_OK);
        a = j_process_args(s);
        CHECK(a.tag == JV_ARRAY);
        CHECK(j_array_len(s, a) == 0);
        j_rt_free(s);
        exit(0);
    }
    j_rt_free(s);
    exit(0);
}

int main(int argc, char** argv) {
    JState* s = NULL;
    static const char* const abort_modes[] = {
        "set-args-twice", "set-args-negative", "args-null-state",
        "env-null-state", "env-out-null"};
    static const char* const ok_modes[] = {"args-empty-ok"};

#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1) {
        abort_child_mode(argv[1]);
        return 0;
    }

    init_env_names();
    s = j_rt_new();
    CHECK(s != NULL);

    p15_p16_argv(s);
    p17_env(s);
    p18_env_bad_value(s);
    p19_clocks();

    /* N-04: a second registration is a programming error (abort); a
     * negative argc likewise; s==NULL / out==NULL boundaries of 10.1. */
    rng_expect_aborts(argv[0], abort_modes,
                      sizeof(abort_modes) / sizeof(abort_modes[0]),
                      "RN-G process");
    CHECK_C(rng_self_succeeds(argv[0], ok_modes[0]));

    rng_env_unset(g_env_u8);
    rng_env_unset(g_env_empty);
    rng_env_unset(g_env_bad);

    j_rt_free(s);
    return rng_report("test_rng_process");
}
