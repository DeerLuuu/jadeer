/* Runtime Foundations std.random - xoshiro256** with SplitMix64 seeding,
 * behind the nine append-only host rows ids 140..148 (contract section 7).
 *
 *   seed(seed: int)                 -> void
 *   randomize()                     -> int      (OS entropy, returns the seed)
 *   next_u64()                      -> int      0..2^64-1
 *   next_int(bound: int)            -> int      [0, bound), 1 <= bound <= 2^64
 *   next_range(lo: int, hi: int)    -> int      [lo, hi), 1 <= hi-lo <= 2^64
 *   next_float()                    -> float    [0,1) with 53-bit precision
 *   next_bool()                     -> bool
 *   choice(xs: Array[any])          -> any      same reference
 *   shuffle(xs: Array[any])         -> void     in-place Fisher-Yates
 *
 * State (contract 7.1): four uint64 words + a seeded flag, per JState
 * (JState.rtf_rng_state / rtf_rng_seeded).  No process-level static state.
 * The first draw seeds from OS entropy when no seed()/randomize() has run;
 * every draw function reports an entropy failure under its own builtin name
 * because the host bridge builds "<invoked builtin>: io" from the row.
 *
 * Rejection sampling (contract 7.4): threshold = (2^64 - bound) mod bound;
 * draw x = next_u64(); accept when x >= threshold and return x mod bound.
 * No error path consumes randomness or changes the generator state.
 *
 * SECURITY: this is a statistical PRNG, NOT a CSPRNG.  xoshiro256** output
 * is predictable; its state can be recovered from enough output, and
 * SplitMix64 seeding adds no unpredictability.  Never use it for keys,
 * passwords, tokens/nonces/salts, signatures, encryption randomness or any
 * security decision.  For cryptographic randomness use the OS CSPRNG.
 * The value returned by randomize() reveals the seed (reproducible by
 * design) and must not be treated as a secret. */

#if defined(_WIN32)
#ifndef _CRT_RAND_S
#define _CRT_RAND_S
#endif
#else
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#endif

#include "rtf_random.h"

#include "host_builtins.h"
#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#endif
#endif

/* Compile-time guard for the binary64 assumption of next_float. */
_Static_assert(sizeof(double) == sizeof(uint64_t),
               "std.random next_float requires a 64-bit IEEE-754 double");

/* ------------------------------------------------------------------ */
/* Algorithm (frozen, contract 7.1 / appendix C)                      */
/* ------------------------------------------------------------------ */

static uint64_t rtf_rng_rotl64(uint64_t x, unsigned k) {
    return (x << k) | (x >> (64u - k));
}

static uint64_t rtf_rng_splitmix_next(uint64_t* st) {
    uint64_t z = (*st += UINT64_C(0x9E3779B97F4A7C15));
    z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
    return z ^ (z >> 31);
}

void rtf_rng_seed_u64(uint64_t st[4], uint64_t seed) {
    uint64_t sm = seed;
    st[0] = rtf_rng_splitmix_next(&sm);
    st[1] = rtf_rng_splitmix_next(&sm);
    st[2] = rtf_rng_splitmix_next(&sm);
    st[3] = rtf_rng_splitmix_next(&sm);
    /* sm is discarded: the generator only uses the four xoshiro words. */
}

uint64_t rtf_rng_next_u64(uint64_t st[4]) {
    uint64_t* s = st;
    uint64_t result = rtf_rng_rotl64(s[1] * UINT64_C(5), 7u) * UINT64_C(9);
    uint64_t t = s[1] << 17;
    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rtf_rng_rotl64(s[3], 45u);
    return result;
}

uint64_t rtf_rng_below_u64(uint64_t st[4], uint64_t bound) {
    /* (2^64 - bound) mod bound, computed with unsigned wraparound. */
    uint64_t threshold = (uint64_t)((UINT64_C(0) - bound) % bound);
    for (;;) {
        uint64_t x = rtf_rng_next_u64(st);
        if (x >= threshold) return x % bound;
    }
}

uint64_t rtf_rng_int_low64(JValue v) {
    uint64_t mag;
    if (v.tag == JV_INT) return (uint64_t)v.as.i;
    {
        const JBigInt* b = (const JBigInt*)v.as.ptr;
        mag = 0;
        if (b->nlimbs >= 1u) mag = (uint64_t)b->limbs[0];
        if (b->nlimbs >= 2u) mag |= (uint64_t)b->limbs[1] << 32;
        /* Two's-complement low 64 bits of a negative sign-magnitude int. */
        if (b->sign) mag = UINT64_C(0) - mag;
        return mag;
    }
}

/* ------------------------------------------------------------------ */
/* OS entropy (contract 7.3: randomize / implicit first seed)         */
/* ------------------------------------------------------------------ */

#if defined(_WIN32)
/* rand_s is the UCRT wrapper around the OS RNG (RtlGenRandom /
 * SystemFunction036): every call returns 32 fresh OS CSPRNG bits.  Two
 * calls are combined little-endian into the 64-bit seed.  Chosen because
 * it needs no extra import library (bcrypt.lib is not linked). */
static bool rtf_random_os_entropy(uint64_t* out) {
    unsigned int lo = 0;
    unsigned int hi = 0;
    if (rand_s(&lo) != 0) return false;
    if (rand_s(&hi) != 0) return false;
    *out = (uint64_t)lo | ((uint64_t)hi << 32);
    return true;
}
#else
static bool rtf_random_from_dev_urandom(unsigned char* buf, size_t need) {
    int fd = open("/dev/urandom", O_RDONLY);
    size_t got = 0;
    if (fd < 0) return false;
    while (got < need) {
        ssize_t n = read(fd, buf + got, need - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    (void)close(fd);
    return got == need;
}

static bool rtf_random_os_entropy(uint64_t* out) {
    unsigned char buf[8];
    bool ok = false;
    size_t got = 0;
#if defined(__linux__)
    while (got < sizeof buf) {
        ssize_t n = getrandom(buf + got, sizeof buf - got, 0u);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    ok = (got == sizeof buf);
#endif
    if (!ok) {
        /* Fallback (also the only path on non-Linux POSIX): /dev/urandom.
         * The whole 8-byte buffer is re-read from the start. */
        ok = rtf_random_from_dev_urandom(buf, sizeof buf);
    }
    if (!ok) return false;
    /* Little-endian interpretation of the 8 entropy bytes. */
    *out = (uint64_t)buf[0] |
           ((uint64_t)buf[1] << 8) |
           ((uint64_t)buf[2] << 16) |
           ((uint64_t)buf[3] << 24) |
           ((uint64_t)buf[4] << 32) |
           ((uint64_t)buf[5] << 40) |
           ((uint64_t)buf[6] << 48) |
           ((uint64_t)buf[7] << 56);
    return true;
}
#endif

/* ------------------------------------------------------------------ */
/* State helpers                                                      */
/* ------------------------------------------------------------------ */

static bool rtf_random_is_int(JValue v) {
    return j_value_is_int(v) && !(v.tag == JV_BIGINT && v.as.ptr == NULL);
}

/* Implicit first seed: only when seed()/randomize() never succeeded.
 * Failure leaves the state untouched (still unseeded). */
static JResult rtf_random_ensure_seeded(JState* s) {
    uint64_t seed = 0;
    if (s->rtf_rng_seeded) return JR_OK;
    if (!rtf_random_os_entropy(&seed)) return JR_ERR_IO;
    rtf_rng_seed_u64(s->rtf_rng_state, seed);
    s->rtf_rng_seeded = 1;
    return JR_OK;
}

/* Classify a bound / span language int: BAD (outside [1, 2^64]),
 * U64 (1..2^64-1, *bits = value) or TWO64 (exactly 2^64). */
enum {
    RTF_BOUND_BAD = 0,
    RTF_BOUND_U64 = 1,
    RTF_BOUND_TWO64 = 2
};

static int rtf_random_bound_class(JValue v, uint64_t* bits) {
    if (v.tag == JV_INT) {
        if (v.as.i < 1) return RTF_BOUND_BAD;
        *bits = (uint64_t)v.as.i;
        return RTF_BOUND_U64;
    }
    if (v.tag != JV_BIGINT || v.as.ptr == NULL) return RTF_BOUND_BAD;
    {
        const JBigInt* b = (const JBigInt*)v.as.ptr;
        if (b->sign) return RTF_BOUND_BAD;
        if (b->nlimbs <= 2u) {
            uint64_t m = b->limbs[0];
            if (b->nlimbs == 2u) m |= (uint64_t)b->limbs[1] << 32;
            if (m == 0u) return RTF_BOUND_BAD;
            *bits = m;
            return RTF_BOUND_U64;
        }
        /* Canonical magnitude with >= 3 limbs is >= 2^64; only exactly
         * 2^64 (limbs 0,0,1) is a legal bound. */
        if (b->nlimbs == 3u && b->limbs[0] == 0u && b->limbs[1] == 0u &&
            b->limbs[2] == 1u) {
            return RTF_BOUND_TWO64;
        }
        return RTF_BOUND_BAD;
    }
}

/* ------------------------------------------------------------------ */
/* Dispatch                                                           */
/* ------------------------------------------------------------------ */

JResult rtf_random_dispatch(JState* s, int op, const JValue* args,
                            JValue* out) {
    JResult rc;
    if (s == NULL || out == NULL) abort();

    switch (op) {
    case RTF_RANDOM_OP_SEED: {
        /* Any language int is a legal seed: low 64 bits, two's complement. */
        if (!rtf_random_is_int(args[0])) return JR_ERR_BAD_TAG;
        rtf_rng_seed_u64(s->rtf_rng_state, rtf_rng_int_low64(args[0]));
        s->rtf_rng_seeded = 1;
        *out = j_value_null();
        return JR_OK;
    }

    case RTF_RANDOM_OP_RANDOMIZE: {
        uint64_t seed = 0;
        if (!rtf_random_os_entropy(&seed)) return JR_ERR_IO;
        rtf_rng_seed_u64(s->rtf_rng_state, seed);
        s->rtf_rng_seeded = 1;
        /* 0..2^64-1 as a non-negative Jadeer int (BigInt above INT64_MAX). */
        *out = j_host_u64_to_bigint(s, seed);
        return JR_OK;
    }

    case RTF_RANDOM_OP_NEXT_U64: {
        uint64_t x;
        rc = rtf_random_ensure_seeded(s);
        if (rc != JR_OK) return rc;
        x = rtf_rng_next_u64(s->rtf_rng_state);
        *out = j_host_u64_to_bigint(s, x);
        return JR_OK;
    }

    case RTF_RANDOM_OP_NEXT_INT: {
        uint64_t bound = 0;
        uint64_t x;
        int cls;
        if (!rtf_random_is_int(args[0])) return JR_ERR_BAD_TAG;
        /* Parameter domain is checked BEFORE any seeding or drawing. */
        cls = rtf_random_bound_class(args[0], &bound);
        if (cls == RTF_BOUND_BAD) return JR_ERR_RANGE;
        rc = rtf_random_ensure_seeded(s);
        if (rc != JR_OK) return rc;
        if (cls == RTF_BOUND_TWO64) {
            x = rtf_rng_next_u64(s->rtf_rng_state);
        } else {
            x = rtf_rng_below_u64(s->rtf_rng_state, bound);
        }
        *out = j_host_u64_to_bigint(s, x);
        return JR_OK;
    }

    case RTF_RANDOM_OP_NEXT_RANGE: {
        JValue span;
        JValue rv;
        JValue result;
        uint64_t bound = 0;
        uint64_t r;
        size_t mark;
        int cls;
        if (!rtf_random_is_int(args[0]) || !rtf_random_is_int(args[1])) {
            return JR_ERR_BAD_TAG;
        }
        /* Exact arbitrary-precision span = hi - lo (may allocate). */
        mark = j_root_mark(s);
        span = j_bigint_sub(s, args[1], args[0]);
        j_root_push(s, &span);
        cls = rtf_random_bound_class(span, &bound);
        if (cls == RTF_BOUND_BAD) {
            j_root_restore(s, mark);
            return JR_ERR_RANGE;
        }
        rc = rtf_random_ensure_seeded(s);
        if (rc != JR_OK) {
            j_root_restore(s, mark);
            return rc;
        }
        if (cls == RTF_BOUND_TWO64) {
            r = rtf_rng_next_u64(s->rtf_rng_state);
        } else {
            r = rtf_rng_below_u64(s->rtf_rng_state, bound);
        }
        rv = (r <= (uint64_t)INT64_MAX)
                 ? j_value_int((int64_t)r)
                 : j_host_u64_to_bigint(s, r);
        j_root_push(s, &rv);
        result = j_bigint_add(s, args[0], rv);
        j_root_restore(s, mark);
        *out = result;
        return JR_OK;
    }

    case RTF_RANDOM_OP_NEXT_FLOAT: {
        uint64_t x;
        double d;
        rc = rtf_random_ensure_seeded(s);
        if (rc != JR_OK) return rc;
        x = rtf_rng_next_u64(s->rtf_rng_state);
        /* 53 high bits as an integer, scaled by 2^-53 (exact binary64). */
        d = (double)(x >> 11) * (1.0 / 9007199254740992.0);
        *out = j_value_float(d);
        return JR_OK;
    }

    case RTF_RANDOM_OP_NEXT_BOOL: {
        uint64_t x;
        rc = rtf_random_ensure_seeded(s);
        if (rc != JR_OK) return rc;
        x = rtf_rng_next_u64(s->rtf_rng_state);
        *out = j_value_bool((x >> 63) != 0u);
        return JR_OK;
    }

    case RTF_RANDOM_OP_CHOICE: {
        size_t n;
        uint64_t idx;
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        n = j_array_len(s, args[0]);
        /* Empty array: error before seeding/drawing (no state change). */
        if (n == 0u) return JR_ERR_RANGE;
        rc = rtf_random_ensure_seeded(s);
        if (rc != JR_OK) return rc;
        idx = rtf_rng_below_u64(s->rtf_rng_state, (uint64_t)n);
        /* Same element reference, array not copied or modified. */
        *out = j_array_get(s, args[0], (size_t)idx);
        return JR_OK;
    }

    case RTF_RANDOM_OP_SHUFFLE: {
        JArray* arr;
        size_t n;
        size_t i;
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        n = j_array_len(s, args[0]);
        /* Length 0/1: no seeding, no draw, no change. */
        if (n > 1u) {
            rc = rtf_random_ensure_seeded(s);
            if (rc != JR_OK) return rc;
            arr = (JArray*)args[0].as.ptr;
            /* In-place Fisher-Yates: i = n-1 .. 1, j = next_int(i+1). */
            for (i = n - 1u; i >= 1u; --i) {
                uint64_t j = rtf_rng_below_u64(s->rtf_rng_state,
                                               (uint64_t)i + 1u);
                size_t jj = (size_t)j;
                JValue tmp = arr->items[i];
                arr->items[i] = arr->items[jj];
                arr->items[jj] = tmp;
            }
        }
        *out = j_value_null();
        return JR_OK;
    }

    default:
        abort();
    }
}
