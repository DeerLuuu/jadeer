#ifndef JADEER_RTF_RANDOM_H
#define JADEER_RTF_RANDOM_H

/* Runtime Foundations std.random (contract section 7, host rows ids
 * 140..148): seed, randomize, next_u64, next_int, next_range, next_float,
 * next_bool, choice, shuffle.
 *
 * Algorithm (frozen): xoshiro256** with SplitMix64 seeding.  The generator
 * state is four uint64 words in JState.rtf_rng_state plus the
 * JState.rtf_rng_seeded flag - one global generator per JState, no
 * process-level static, no handles/instances.  Integer arithmetic uses
 * uint64_t wraparound only (no signed overflow, no platform byte order).
 *
 * SECURITY: std.random is a statistical pseudo-random generator and is NOT
 * a cryptographically secure PRNG.  xoshiro256** output is predictable and
 * SplitMix64 seeding adds no unpredictability; outputs must not be used for
 * keys, passwords, tokens, nonces, salts, signatures or any security
 * decision.  The implicit first-seed / randomize() OS entropy only makes
 * the initial seed unpredictable; it does not make the generator a CSPRNG.
 * The seed returned by randomize() is not secret. */

#include <stddef.h>
#include <stdint.h>

#include "jadeer_rt.h"

/* Host-row operation selector: values equal the frozen ids 140..148 minus
 * 140. */
typedef enum RtfRandomOp {
    RTF_RANDOM_OP_SEED = 0,
    RTF_RANDOM_OP_RANDOMIZE = 1,
    RTF_RANDOM_OP_NEXT_U64 = 2,
    RTF_RANDOM_OP_NEXT_INT = 3,
    RTF_RANDOM_OP_NEXT_RANGE = 4,
    RTF_RANDOM_OP_NEXT_FLOAT = 5,
    RTF_RANDOM_OP_NEXT_BOOL = 6,
    RTF_RANDOM_OP_CHOICE = 7,
    RTF_RANDOM_OP_SHUFFLE = 8
} RtfRandomOp;

/* Dispatch one random.* row (complete positional arguments after lower's
 * default injection; arity per contract appendix B).  *out is written only
 * on JR_OK.  Recoverable failures: RANGE for out-of-domain bounds / empty
 * choice, IO for an OS entropy failure (state unchanged), internal BAD_TAG
 * for a wrong dynamically-erased argument tag. */
JResult rtf_random_dispatch(JState* s, int op, const JValue* args, JValue* out);

/* ---- pure algorithm helpers (white-box asserted by test_rtf_random.c) ---- */

/* SplitMix64 seeding: fills st[0..3] in order from seed (mod 2^64). */
void rtf_rng_seed_u64(uint64_t st[4], uint64_t seed);

/* xoshiro256** next_u64: advances st in place and returns the output. */
uint64_t rtf_rng_next_u64(uint64_t st[4]);

/* Unbiased residue below bound, 1 <= bound <= 2^64-1: rejection sampling
 * with threshold = (2^64 - bound) mod bound.  bound == 0 is a caller bug
 * (division by zero); bound == 2^64 is special-cased by the caller as one
 * plain next_u64 draw. */
uint64_t rtf_rng_below_u64(uint64_t st[4], uint64_t bound);

/* Low 64 bits of a language int (two's complement; JV_INT or canonical
 * JV_BIGINT). */
uint64_t rtf_rng_int_low64(JValue v);

#endif /* JADEER_RTF_RANDOM_H */
