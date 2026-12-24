/* Shared helpers for the independent RN-H verification tests (JBigInt
 * arithmetic: floor div/mod, pow, infinite two's-complement bit ops, shifts,
 * i64 range conversion; error paths, limits, GC integration).
 *
 * Contract: docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md (frozen round
 * 1). Style follows rng_check.h: CHECK/CHECK_C/CHECK_RESULT macros, main
 * returns 0 on pass, abort-class programming errors are exercised in child
 * processes by test_rnh_errors.c (rnh_self_aborts follows rng_self_aborts).
 *
 * RN-H-N-06 compile-time criteria live here as _Static_asserts. White-box
 * canonical-form assertions use the frozen internal layout (contract 2.1)
 * exactly like the RN-A predecessor tests.
 *
 * Shared helpers are `static inline` so that each translation unit only
 * keeps the ones it actually calls (no unused-function diagnostics at /W4).
 * The generated CPython anchor corpus (rnh_python_anchors.h) is included so
 * every RN-H test sees the same differential data; translation units that do
 * not use a given array incur no MSVC diagnostics for unused const data. */
#ifndef RNH_CHECK_H
#define RNH_CHECK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"
#include "runtime_internal.h"
#include "rnh_python_anchors.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <process.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

/* ---- RN-H-N-06: frozen compile-time criteria ---- */

_Static_assert(JR_ERR_DIV_ZERO == 18 && JR_ERR_BAD_VALUE == 19,
               "RN-H JResult codes appended at 18/19");
_Static_assert(JR_ERR_BAD_ARG == 17 && JR_ERR_IO == 16 &&
                   JR_ERR_NOT_FOUND == 15,
               "RN-G JResult codes are still the pre-RN-H tail");
_Static_assert(JR_ERR_DEADLOCK == 14 && JR_ERR_BAD_STATE == 13 &&
                   JR_ERR_CANCELLED == 12 && JR_ERR_RANGE == 4 &&
                   JR_ERR_BAD_NUMBER == 3 && JR_ERR_INVALID_UTF8 == 2,
               "pre-RN-H JResult codes unchanged");
_Static_assert(JV_NULL == 0 && JV_STRING == 4 && JV_TASK == 12 &&
                   JV_BIGINT == 13 && JV_BYTECODE_FN == 14,
               "JTag sample values unchanged (no new tags)");
_Static_assert(OBJ_BIGINT == 1 && OBJ_STRING == 2 && OBJ_BYTECODE_FN == 12 &&
                   OBJ_THROWABLE == 14,
               "JObjKind sample values unchanged (no new kinds)");
_Static_assert(J_BIGINT_MAX_LIMBS == ((size_t)1 << 24) &&
                   J_BIGINT_MAX_LIMBS == (size_t)16777216,
               "frozen result-magnitude ceiling (2^24 limbs = 64 MiB)");
/* JBigInt ABI (RN-A 2.1): header first, then sign/nlimbs/limbs, no new
 * fields, x64 total size unchanged (same assertions as test_rna_bigint.c). */
_Static_assert(sizeof(JBigInt) == sizeof(JGcObject) + 24,
               "JBigInt frozen x64 size");
_Static_assert(offsetof(JBigInt, sign) == sizeof(JGcObject),
               "JBigInt.sign directly after the GC header");
_Static_assert(offsetof(JBigInt, nlimbs) ==
                   sizeof(JGcObject) + sizeof(int32_t) + 4,
               "JBigInt.nlimbs frozen offset");
_Static_assert(offsetof(JBigInt, limbs) == sizeof(JGcObject) + 16,
               "JBigInt.limbs frozen offset");

/* ---- CHECK / CHECK_C macros (rng_check.h style) ---- */

#define CHECK(cond)                                                     \
    do {                                                                \
        int check_ok_ = !!(cond);                                       \
        if (!check_ok_) {                                               \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",              \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                    \
        }                                                               \
    } while (0)

static int g_checks = 0;
#define CHECK_C(cond) do { CHECK(cond); g_checks++; } while (0)

#define CHECK_RESULT(expr, expected)                                    \
    do {                                                                \
        JResult check_r_ = (expr);                                      \
        ++g_checks;                                                     \
        if (check_r_ != (expected)) {                                   \
            fprintf(stderr, "CHECK failed at %s:%d: %s returned %d, "   \
                    "expected %d\n", __FILE__, __LINE__, #expr,         \
                    (int)check_r_, (int)(expected));                    \
            exit(1);                                                    \
        }                                                               \
    } while (0)

static inline int rnh_report(const char* name) {
    printf("%-24s OK (%d checks)\n", name, g_checks);
    return 0;
}

/* ---- White-box canonical-form helpers (contract 2.1) ---- */

/* Rules 1-3 of contract 2.1: top limb nonzero; unique zero representation;
 * sign in {0,1} with limbs != NULL; capacity exactly nlimbs is observable
 * only via allocation behavior, so it is not asserted here.
 * SI normal form (t3): an i64-range value is the JV_INT immediate, so a
 * BigInt result must NOT fit int64. */
static inline void rnh_canonical(JValue v) {
    const JBigInt* x;
    if (v.tag == JV_INT) {
        return;
    }
    CHECK_C(j_value_is_bigint(v));
    CHECK_C(v.as.ptr != NULL);
    x = (const JBigInt*)v.as.ptr;
    CHECK_C(x->header.kind == (uint32_t)OBJ_BIGINT);
    CHECK_C(offsetof(JBigInt, sign) == sizeof(JGcObject));
    CHECK_C(offsetof(JBigInt, nlimbs) == sizeof(JGcObject) + 8);
    CHECK_C(offsetof(JBigInt, limbs) == sizeof(JGcObject) + 16);
    CHECK_C(sizeof(JBigInt) == sizeof(JGcObject) + 24);
    CHECK_C(x->nlimbs >= 1);
    CHECK_C(x->limbs != NULL);
    if (x->nlimbs > 1) CHECK_C(x->limbs[x->nlimbs - 1] != 0);
    if (x->nlimbs == 1 && x->limbs[0] == 0) {
        CHECK_C(x->sign == 0);          /* zero: canonical +0, single limb */
    } else {
        CHECK_C(x->sign == 0 || x->sign == 1);
    }
}

static inline bool rnh_is_zero(JValue v) {
    if (v.tag == JV_INT) {
        return v.as.i == 0;
    }
    {
        const JBigInt* x = (const JBigInt*)v.as.ptr;
        return x->nlimbs == 1 && x->limbs[0] == 0;
    }
}

/* sign_of(x) (contract 2.2): 0 for zero, -1 negative, +1 positive. */
static inline int rnh_sign_of(JValue v) {
    if (v.tag == JV_INT) {
        return (v.as.i < 0) ? -1 : ((v.as.i == 0) ? 0 : 1);
    }
    {
        const JBigInt* x = (const JBigInt*)v.as.ptr;
        if (x->nlimbs == 1 && x->limbs[0] == 0) return 0;
        return x->sign == 1 ? -1 : 1;
    }
}

/* Magnitude comparison |a| vs |b|: -1, 0, +1 (any int representation;
 * pure, never allocates). */
static inline int rnh_mag_cmp(JValue va, JValue vb) {
    if (va.tag == JV_INT && vb.tag == JV_INT) {
        uint64_t ma = j_int_i64_magnitude(va.as.i);
        uint64_t mb = j_int_i64_magnitude(vb.as.i);
        return (ma < mb) ? -1 : ((ma > mb) ? 1 : 0);
    }
    if (va.tag == JV_BIGINT && vb.tag == JV_BIGINT) {
        const JBigInt* x = (const JBigInt*)va.as.ptr;
        const JBigInt* y = (const JBigInt*)vb.as.ptr;
        size_t i;
        if (x->nlimbs != y->nlimbs) return x->nlimbs < y->nlimbs ? -1 : 1;
        for (i = x->nlimbs; i-- > 0;) {
            if (x->limbs[i] != y->limbs[i]) {
                return x->limbs[i] < y->limbs[i] ? -1 : 1;
            }
        }
        return 0;
    }
    /* Mixed: the immediate contributes at most two limbs. */
    {
        JValue imv = (va.tag == JV_INT) ? va : vb;
        JValue objv = (va.tag == JV_INT) ? vb : va;
        const JBigInt* obj = (const JBigInt*)objv.as.ptr;
        uint64_t im = j_int_i64_magnitude(imv.as.i);
        uint64_t om;
        int wide;
        if (obj->nlimbs > 2) {
            wide = 1;
        } else {
            om = (uint64_t)obj->limbs[0];
            if (obj->nlimbs > 1) om |= (uint64_t)obj->limbs[1] << 32;
            wide = 0;
        }
        if (wide) return (va.tag == JV_INT) ? -1 : 1;
        return (im < om) ? -1 : ((im > om) ? 1 : 0);
    }
}

/* ---- Parse / format / fresh-object helpers ---- */

/* Parse a decimal string; aborts the test on failure. The caller must root
 * the returned handle before the next allocation. */
static inline JValue rnh_parse(JState* s, const char* text) {
    JValue v;
    CHECK_RESULT(j_bigint_parse(s, text, strlen(text), &v), JR_OK);
    rnh_canonical(v);
    return v;
}

static inline JValue rnh_from_i64(JState* s, int64_t v) {
    JValue r = j_bigint_from_i64(s, v);
    rnh_canonical(r);
    return r;
}

/* Full value check against a decimal expected string: canonical form,
 * cmp against the parsed expectation == 0, and the two-stage to_str output
 * exactly equal to the expected characters (contract 8). `expected` must be
 * shorter than 4096 characters (all RN-H anchors are). */
static inline void rnh_check_value_str(JState* s, JValue v,
                                       const char* expected) {
    char buf[4096];
    size_t need;
    JValue e;
    size_t mark = j_root_mark(s);
    rnh_canonical(v);
    e = rnh_parse(s, expected);
    need = j_bigint_to_str_size(s, v);
    CHECK_C(need < sizeof buf);
    CHECK_RESULT(j_bigint_to_str(s, v, buf, need), JR_OK);
    if (j_bigint_cmp(s, v, e) != 0 || strcmp(buf, expected) != 0 ||
        need != strlen(expected) + 1) {
        fprintf(stderr,
                "value mismatch at %s:%d:\n  expected \"%s\"\n  got      "
                "\"%s\"\n",
                __FILE__, __LINE__, expected, buf);
        exit(1);
    }
    g_checks += 4;
    j_root_restore(s, mark);
}

/* BigInt results are always freshly allocated objects (contract 9.4):
 * never an alias of either operand handle.  An i64-range result is the
 * JV_INT immediate and carries no object identity at all. */
static inline void rnh_check_fresh(JValue r, JValue a, JValue b) {
    if (r.tag == JV_BIGINT) {
        CHECK_C(r.as.ptr != a.as.ptr);
        CHECK_C(r.as.ptr != b.as.ptr);
    }
}

/* ---- Immutability snapshots (contract 9.4) ---- */

typedef struct RnhSnap {
    int32_t sign;
    size_t nlimbs;
    uint32_t* limbs;
} RnhSnap;

static inline void rnh_snap(JValue v, RnhSnap* out) {
    if (v.tag == JV_INT) {
        /* Immediate: capture the value as a canonical 1-2 limb magnitude. */
        uint64_t mag = j_int_i64_magnitude(v.as.i);
        out->sign = (v.as.i < 0) ? 1 : 0;
        out->nlimbs = (mag >> 32) ? 2u : 1u;
        if (out->nlimbs == 1 && mag == 0) out->nlimbs = 1u;
        out->limbs = (uint32_t*)malloc(out->nlimbs * sizeof(uint32_t));
        CHECK(out->limbs != NULL);
        out->limbs[0] = (uint32_t)mag;
        if (out->nlimbs > 1) out->limbs[1] = (uint32_t)(mag >> 32);
        return;
    }
    {
        const JBigInt* x = (const JBigInt*)v.as.ptr;
        out->sign = x->sign;
        out->nlimbs = x->nlimbs;
        out->limbs = (uint32_t*)malloc(x->nlimbs * sizeof(uint32_t));
        CHECK(out->limbs != NULL);
        memcpy(out->limbs, x->limbs, x->nlimbs * sizeof(uint32_t));
    }
}

static inline bool rnh_snap_eq(const RnhSnap* t, JValue v) {
    if (v.tag == JV_INT) {
        uint64_t mag = j_int_i64_magnitude(v.as.i);
        int32_t sign = (v.as.i < 0) ? 1 : 0;
        size_t nl = (mag >> 32) ? 2u : 1u;
        if (sign != t->sign || nl != t->nlimbs) return false;
        if (t->limbs[0] != (uint32_t)mag) return false;
        if (nl > 1 && t->limbs[1] != (uint32_t)(mag >> 32)) return false;
        return true;
    }
    {
        const JBigInt* x = (const JBigInt*)v.as.ptr;
        if (x->sign != t->sign || x->nlimbs != t->nlimbs) return false;
        return memcmp(x->limbs, t->limbs, t->nlimbs * sizeof(uint32_t)) == 0;
    }
}

static inline void rnh_snap_free(RnhSnap* t) {
    free(t->limbs);
    t->limbs = NULL;
}

static inline void rnh_check_same(JValue a, JValue b) {
    CHECK_C(rnh_mag_cmp(a, b) == 0 && rnh_sign_of(a) == rnh_sign_of(b));
}

/* ---- Out-sentinel helpers (contract 9.3) ---- */

static inline JValue rnh_sentinel(void) {
    return j_value_float(-12345.75);
}

/* *out must keep exactly the sentinel value after a recoverable failure. */
static inline void rnh_expect_untouched(JValue out) {
    CHECK_C(out.tag == JV_FLOAT);
    CHECK_C(out.as.f == -12345.75);
}

/* ---- Fixed-seed deterministic PRNG (contract 12: test-side only) ----
 * xorshift64*; never reseeded from the environment. */
static inline uint64_t rnh_prng_next(uint64_t* st) {
    uint64_t x = *st;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *st = x;
    return x * UINT64_C(2685821657736338717);
}

static inline size_t rnh_prng_below(uint64_t* st, size_t n) {
    return (size_t)(rnh_prng_next(st) % n);
}

/* Random signed decimal string with 1..max_digits digits (first digit 1..9,
 * so never zero) written into buf (cap >= max_digits + 2). Returns length. */
static inline size_t rnh_rand_decimal(uint64_t* st, char* buf,
                                      size_t max_digits, bool allow_sign) {
    size_t len = 1 + rnh_prng_below(st, max_digits);
    size_t pos = 0;
    size_t i;
    if (allow_sign && (rnh_prng_next(st) & 1)) buf[pos++] = '-';
    buf[pos++] = (char)('1' + rnh_prng_below(st, 9));
    for (i = 1; i < len; ++i) {
        buf[pos++] = (char)('0' + rnh_prng_below(st, 10));
    }
    buf[pos] = '\0';
    return pos;
}

/* ---- Floor-division property bundle (contract 3.1) ----
 * a == b*q + r, |r| < |b|, r == 0 or sign(r) == sign(b), |q| <= |a|.
 * a, b, q, r must be rooted by the caller (the helper allocates). */
static inline void rnh_check_divmod_props(JState* s, JValue a, JValue b,
                                          JValue q, JValue r) {
    size_t mark = j_root_mark(s);
    JValue bq;
    JValue bqr;
    int rs;
    int bs;
    rnh_canonical(q);
    rnh_canonical(r);
    bq = j_bigint_mul(s, b, q);
    j_root_push(s, &bq);
    bqr = j_bigint_add(s, bq, r);
    j_root_push(s, &bqr);
    CHECK_C(j_bigint_cmp(s, a, bqr) == 0);         /* a == b*q + r */
    CHECK_C(rnh_mag_cmp(r, b) < 0);                /* |r| < |b| */
    rs = rnh_sign_of(r);
    bs = rnh_sign_of(b);
    CHECK_C(rs == 0 || rs == bs);                  /* sign(r) follows b */
    CHECK_C(rnh_mag_cmp(q, a) <= 0);               /* |q| <= |a| */
    j_root_restore(s, mark);
}

/* ---- Abort-in-child-process harness (rnh_* follows rng_self_aborts) ----
 * Windows: the child exits with a code != 0/1 when it terminates abnormally
 * (CRT abort -> 3; structured exceptions likewise non-0/1); the parent maps
 * 0 = clean exit and 1 = CHECK failure to "did not abort". POSIX: SIGABRT
 * delivery is observed directly. Used only for the frozen abort-class
 * boundary of contract 10.3 (optional per contract 12, RN-H-N-08).
 * On MSVC the Debug CRT would otherwise open the "Debug Error!" dialog (and
 * a Watson report) on abort(), hanging the child forever -- the same
 * suppression discipline as test_rng_error.c main(). */
static inline void rnh_quiet_abort(void) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
}

static inline bool rnh_self_aborts(const char* argv0, const char* mode) {
#if defined(_WIN32)
    char exe[1024];
    const char* use = argv0;
    intptr_t rc;
    if (_fullpath(exe, argv0, sizeof(exe)) != NULL) {
        use = exe;
    }
    rc = _spawnl(_P_WAIT, use, use, mode, (char*)NULL);
    return rc != 0 && rc != 1;
#else
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        execl(argv0, argv0, mode, (char*)NULL);
        _exit(127);
    }
    {
        int status = 0;
        if (waitpid(pid, &status, 0) < 0) return false;
        return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
    }
#endif
}

static inline void rnh_expect_aborts(const char* argv0,
                                     const char* const* modes,
                                     size_t nmodes, const char* what) {
    size_t i;
    for (i = 0; i < nmodes; ++i) {
        if (!rnh_self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for %s mode '%s'\n", what,
                    modes[i]);
            CHECK(false);
        }
        g_checks++;
    }
}

#endif /* RNH_CHECK_H */
