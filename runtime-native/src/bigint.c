#include "runtime_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* JBigInt: arbitrary-precision signed integer with base-2^32 magnitude limbs.
 *
 * Invariants for every JBigInt reachable through the public API:
 *   - nlimbs >= 1 and limbs != NULL
 *   - the top limb is non-zero unless the value is zero
 *   - the only zero representation is sign == 0, nlimbs == 1, limbs[0] == 0
 *   - sign is 0 or 1
 *   - the limbs buffer is allocated with exactly nlimbs * sizeof(uint32_t)
 *     bytes (no slack)
 *
 * SI contract (t3): every j_bigint_* entry point accepts the whole int
 * family (JV_INT immediate or JV_BIGINT object) and returns normal-form
 * results: an int64-range result is a JV_INT immediate, anything larger is
 * a canonical JBigInt object.  Mixed / immediate arithmetic runs on
 * non-GC stack views of the operands (rule R2: operands are never
 * GC-boxed); a GC object is allocated only when the result itself cannot
 * be represented in int64 (rule R1).
 */

#define BIGINT_DEC_BASE 1000000000u /* 10^9, fits in uint32_t */

static void* bigint_xmalloc(size_t bytes) {
    void* p = malloc(bytes);
    if (p == NULL) {
        j_rt_oom();
    }
    return p;
}

static void* bigint_xcalloc(size_t count, size_t size) {
    void* p = calloc(count, size);
    if (p == NULL) {
        j_rt_oom();
    }
    return p;
}

/* Validate the state pointer and require a JV_BIGINT object, then return
 * it.  Only entry points that need the object for object-only invariants
 * use this; the arithmetic paths go through int_view_checked. */
static const JBigInt* bigint_obj(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_BIGINT || v.as.ptr == NULL) {
        abort();
    }
    return (const JBigInt*)v.as.ptr;
}

static bool bigint_is_zero(const JBigInt* a) {
    return a->nlimbs == 1 && a->limbs[0] == 0;
}

/* Compare magnitudes: returns -1, 0 or 1. */
static int magnitude_cmp(const uint32_t* a, size_t na,
                         const uint32_t* b, size_t nb) {
    if (na != nb) {
        return na < nb ? -1 : 1;
    }
    for (size_t i = na; i > 0; --i) {
        if (a[i - 1] != b[i - 1]) {
            return a[i - 1] < b[i - 1] ? -1 : 1;
        }
    }
    return 0;
}

/* Forward declarations: the magnitude kernels live below but the SI view
 * layer (int_add / int_floor_divmod) is defined first. */
static uint32_t* magnitude_add(const uint32_t* a, size_t na,
                               const uint32_t* b, size_t nb, size_t* out_n);
static uint32_t* magnitude_sub(const uint32_t* a, size_t na,
                               const uint32_t* b, size_t nb, size_t* out_n);
static uint32_t* magnitude_mul(const uint32_t* a, size_t na,
                               const uint32_t* b, size_t nb, size_t* out_n);
static void magnitude_divmod(const uint32_t* am, size_t an,
                             const uint32_t* bm, size_t bn,
                             uint32_t** q_out, size_t* qn_out,
                             uint32_t** r_out, size_t* rn_out);

/* Build a canonical JBigInt from a magnitude buffer. The magnitude is copied
 * into an exact-size malloc buffer before the GC object is allocated, so the
 * source buffer may alias a (possibly unrooted) operand's limbs. The caller
 * keeps ownership of mag. */
static JValue bigint_make(JState* s, int32_t sign, const uint32_t* mag, size_t n) {
    while (n > 1 && mag[n - 1] == 0) {
        --n;
    }

    bool is_zero = (n == 0) || (n == 1 && mag[0] == 0);
    size_t nlimbs = is_zero ? 1 : n;
    uint32_t* limbs = (uint32_t*)bigint_xmalloc(nlimbs * sizeof(uint32_t));
    /* Byte accounting (contract section 4.3 / appendix B): the persistent
     * limbs payload.  The transient scratch buffers of the arithmetic
     * helpers are exempt (they are released before the call returns). */
    j_gc_account(s, nlimbs * sizeof(uint32_t));

    if (is_zero) {
        limbs[0] = 0;
        sign = 0;
    } else {
        memcpy(limbs, mag, nlimbs * sizeof(uint32_t));
        sign = sign ? 1 : 0;
    }

    JBigInt* obj = (JBigInt*)gc_alloc_object(s, OBJ_BIGINT, sizeof(JBigInt));
    obj->sign = sign;
    obj->nlimbs = nlimbs;
    obj->limbs = limbs;

    JValue v;
    v.tag = JV_BIGINT;
    v.as.ptr = obj;
    return v;
}

/* ================================================================== */
/* SI: int-family views, checked i64 math and normal-form results.     */
/* ================================================================== */

/* |v| as a uint64 without signed-overflow UB (INT64_MIN -> 2^63). */
uint64_t j_int_i64_magnitude(int64_t v) {
    return (v < 0) ? ((uint64_t)(-(v + 1)) + 1u) : (uint64_t)v;
}

/* Rebuild the two's-complement int64 of a magnitude that the caller has
 * proven to fit (INT64_MIN included; no UB). */
int64_t j_int_i64_from_magnitude(int32_t sign, uint64_t mag) {
    if (!sign) {
        return (int64_t)mag;
    }
    return -(int64_t)(mag - 1) - 1;
}

/* True iff the sign/magnitude pair lies in [INT64_MIN, INT64_MAX]. */
bool j_int_magnitude_fits_i64(int32_t sign, uint64_t mag) {
    if (!sign) {
        return mag <= (uint64_t)INT64_MAX;
    }
    return mag <= ((uint64_t)1 << 63);
}

/* Normal-form value of the integer with the given magnitude: fits int64 ->
 * JV_INT immediate (no allocation), otherwise a canonical JBigInt object.
 * This is the single construction point for runtime-produced int results. */
JValue j_int_from_magnitude(JState* s, int32_t sign, const uint32_t* mag,
                            size_t n) {
    while (n > 1 && mag[n - 1] == 0) {
        --n;
    }
    if (n == 0 || (n == 1 && mag[0] == 0)) {
        return j_value_int(0);
    }
    if (n <= 2) {
        uint64_t m = (uint64_t)mag[0];
        if (n == 2) {
            m |= (uint64_t)mag[1] << 32;
        }
        if (j_int_magnitude_fits_i64(sign, m)) {
            return j_value_int(j_int_i64_from_magnitude(sign, m));
        }
    }
    return bigint_make(s, sign, mag, n);
}

/* Sign-magnitude view of a language int (JV_INT or JV_BIGINT) that never
 * allocates and never GC-boxes the operand (R2/R3): an immediate's
 * magnitude lives in the two inline limbs.  nlimbs <= 2 implies
 * view_magnitude_u64 is exact. */
typedef struct IntView {
    int32_t sign;            /* 0 = non-negative (incl. zero), 1 = negative */
    size_t nlimbs;           /* >= 1, canonical (no high zero limb) */
    const uint32_t* limbs;   /* little-endian base-2^32 */
    uint32_t buf[2];         /* inline storage when the source is a JV_INT */
} IntView;

/* View of a JV_INT payload; buf holds the canonical magnitude. */
static void int_view_of_i64(int64_t x, IntView* out) {
    uint64_t mag = j_int_i64_magnitude(x);
    out->sign = (x < 0) ? 1 : 0;
    out->buf[0] = (uint32_t)mag;
    out->buf[1] = (uint32_t)(mag >> 32);
    out->nlimbs = out->buf[1] ? 2 : 1;
    out->limbs = out->buf;
}

/* Checked view of any int-family value (aborts on anything else). */
static void int_view_checked(JState* s, JValue v, IntView* out) {
    if (s == NULL) {
        abort();
    }
    if (v.tag == JV_INT) {
        int_view_of_i64(v.as.i, out);
        return;
    }
    if (v.tag != JV_BIGINT || v.as.ptr == NULL) {
        abort();
    }
    const JBigInt* b = (const JBigInt*)v.as.ptr;
    out->sign = b->sign;
    out->nlimbs = b->nlimbs;
    out->limbs = b->limbs;
    out->buf[0] = 0;
    out->buf[1] = 0;
}

static bool view_is_zero(const IntView* a) {
    return a->nlimbs == 1 && a->limbs[0] == 0;
}

/* Exact magnitude as uint64 (only valid for nlimbs <= 2). */
static uint64_t view_magnitude_u64(const IntView* a) {
    uint64_t m = (uint64_t)a->limbs[0];
    if (a->nlimbs > 1) {
        m |= (uint64_t)a->limbs[1] << 32;
    }
    return m;
}

/* ---- checked int64 arithmetic (unsigned-based, no UB) ---- */

/* *out = a + b when the exact sum fits int64. */
static bool i64_add_checked(int64_t a, int64_t b, int64_t* out) {
    uint64_t ua = (uint64_t)a;
    uint64_t ub = (uint64_t)b;
    uint64_t ur = ua + ub;
    /* Overflow iff the operands share a sign that the result lost. */
    if ((((ua ^ ur) & (ub ^ ur)) >> 63) != 0) {
        return false;
    }
    *out = (int64_t)ur;
    return true;
}

/* *out = a - b when the exact difference fits int64. */
static bool i64_sub_checked(int64_t a, int64_t b, int64_t* out) {
    uint64_t ua = (uint64_t)a;
    uint64_t nb = (uint64_t)0 - (uint64_t)b; /* two's-complement negation */
    uint64_t ur = ua + nb;
    if ((((ua ^ ur) & (nb ^ ur)) >> 63) != 0) {
        return false;
    }
    *out = (int64_t)ur;
    return true;
}

/* *out = a * b when the exact product fits int64. */
static bool i64_mul_checked(int64_t a, int64_t b, int64_t* out) {
    int32_t sa = (a < 0) ? 1 : 0;
    int32_t sb = (b < 0) ? 1 : 0;
    uint64_t ma = j_int_i64_magnitude(a);
    uint64_t mb = j_int_i64_magnitude(b);
    uint64_t r = ma * mb; /* unsigned wraparound is defined */
    if (ma != 0 && r / ma != mb) {
        return false; /* magnitude overflowed 64 bits */
    }
    int32_t rs = sa ^ sb;
    if (!j_int_magnitude_fits_i64(rs, r)) {
        return false;
    }
    *out = j_int_i64_from_magnitude(rs, r);
    return true;
}

/* Number of significant bits of a non-zero uint64. */
static size_t u64_bitlen(uint64_t m) {
    size_t bits = 0;
    while (m != 0) {
        ++bits;
        m >>= 1;
    }
    return bits;
}

/* ---- core add on views (used by add and sub) ---- */

static JValue int_add(JState* s, const IntView* a, const IntView* b) {
    if (view_is_zero(a)) {
        return j_int_from_magnitude(s, b->sign, b->limbs, b->nlimbs);
    }
    if (view_is_zero(b)) {
        return j_int_from_magnitude(s, a->sign, a->limbs, a->nlimbs);
    }
    if (a->sign == b->sign) {
        /* Same-sign magnitude addition: exact u64 fast path when both
         * magnitudes (and the sum) stay inside 64 bits. */
        if (a->nlimbs <= 2 && b->nlimbs <= 2) {
            uint64_t ma = view_magnitude_u64(a);
            uint64_t mb = view_magnitude_u64(b);
            uint64_t r = ma + mb;
            if (r >= ma && j_int_magnitude_fits_i64(a->sign, r)) {
                return j_value_int(j_int_i64_from_magnitude(a->sign, r));
            }
        }
        size_t n = 0;
        uint32_t* mag = magnitude_add(a->limbs, a->nlimbs,
                                      b->limbs, b->nlimbs, &n);
        JValue result = j_int_from_magnitude(s, a->sign, mag, n);
        free(mag);
        return result;
    }
    int c = magnitude_cmp(a->limbs, a->nlimbs, b->limbs, b->nlimbs);
    if (c == 0) {
        return j_value_int(0);
    }
    const IntView* big = (c > 0) ? a : b;
    const IntView* small = (c > 0) ? b : a;
    int32_t sign = (c > 0) ? a->sign : b->sign;
    if (big->nlimbs <= 2 && small->nlimbs <= 2) {
        uint64_t diff = view_magnitude_u64(big) - view_magnitude_u64(small);
        if (j_int_magnitude_fits_i64(sign, diff)) {
            return j_value_int(j_int_i64_from_magnitude(sign, diff));
        }
    }
    size_t n = 0;
    uint32_t* mag = magnitude_sub(big->limbs, big->nlimbs,
                                  small->limbs, small->nlimbs, &n);
    JValue result = j_int_from_magnitude(s, sign, mag, n);
    free(mag);
    return result;
}

/* ---- out = a + b on magnitudes. Returns a malloc buffer with *out_n limbs. */
static uint32_t* magnitude_add(const uint32_t* a, size_t na,
                               const uint32_t* b, size_t nb, size_t* out_n) {
    size_t n = (na > nb ? na : nb) + 1;
    uint32_t* out = (uint32_t*)bigint_xcalloc(n, sizeof(uint32_t));
    uint64_t carry = 0;
    for (size_t i = 0; i < n; ++i) {
        uint64_t sum = carry;
        if (i < na) {
            sum += a[i];
        }
        if (i < nb) {
            sum += b[i];
        }
        out[i] = (uint32_t)sum;
        carry = sum >> 32;
    }
    while (n > 1 && out[n - 1] == 0) {
        --n;
    }
    *out_n = n;
    return out;
}

/* out = a - b for magnitudes with a >= b. */
static uint32_t* magnitude_sub(const uint32_t* a, size_t na,
                               const uint32_t* b, size_t nb, size_t* out_n) {
    size_t n = na;
    uint32_t* out = (uint32_t*)bigint_xcalloc(n, sizeof(uint32_t));
    uint64_t borrow = 0;
    for (size_t i = 0; i < n; ++i) {
        uint64_t ai = a[i];
        uint64_t bi = (i < nb) ? (uint64_t)b[i] : 0;
        uint64_t sub = bi + borrow;
        uint64_t diff;
        if (ai >= sub) {
            diff = ai - sub;
            borrow = 0;
        } else {
            diff = ((uint64_t)1 << 32) + ai - sub;
            borrow = 1;
        }
        out[i] = (uint32_t)diff;
    }
    while (n > 1 && out[n - 1] == 0) {
        --n;
    }
    *out_n = n;
    return out;
}

/* out = a * b on magnitudes (schoolbook, 64-bit intermediates). */
static uint32_t* magnitude_mul(const uint32_t* a, size_t na,
                               const uint32_t* b, size_t nb, size_t* out_n) {
    size_t n = na + nb;
    uint32_t* out = (uint32_t*)bigint_xcalloc(n, sizeof(uint32_t));
    for (size_t i = 0; i < na; ++i) {
        uint64_t carry = 0;
        for (size_t j = 0; j < nb; ++j) {
            uint64_t t = (uint64_t)a[i] * (uint64_t)b[j] + out[i + j] + carry;
            out[i + j] = (uint32_t)t;
            carry = t >> 32;
        }
        out[i + nb] = (uint32_t)carry;
    }
    while (n > 1 && out[n - 1] == 0) {
        --n;
    }
    *out_n = n;
    return out;
}

JValue j_bigint_from_i64(JState* s, int64_t v) {
    if (s == NULL) {
        abort();
    }
    /* Every int64 value is already in normal form: pure immediate. */
    return j_value_int(v);
}

JResult j_bigint_parse(JState* s, const char* text, size_t len, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    if (text == NULL || len == 0) {
        return JR_ERR_BAD_NUMBER;
    }

    size_t pos = 0;
    int32_t sign = 0;
    if (text[0] == '-') {
        sign = 1;
        pos = 1;
    }
    if (pos == len) {
        return JR_ERR_BAD_NUMBER;
    }
    for (size_t i = pos; i < len; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return JR_ERR_BAD_NUMBER;
        }
    }
    while (pos < len && text[pos] == '0') {
        ++pos;
    }
    if (pos == len) {
        *out = j_value_int(0);
        return JR_OK;
    }

    size_t digits = len - pos;
    /* Each chunk of at most 9 decimal digits contributes less than one limb
     * plus a small carry, so digits / 9 + 2 is a safe upper bound. */
    size_t cap = digits / 9 + 2;
    uint32_t* acc = (uint32_t*)bigint_xcalloc(cap, sizeof(uint32_t));
    size_t n = 0;
    size_t i = pos;
    size_t first = digits % 9;
    if (first == 0) {
        first = 9;
    }
    while (i < len) {
        size_t chunk = (i == pos) ? first : 9;
        uint32_t value = 0;
        uint32_t factor = 1;
        for (size_t k = 0; k < chunk; ++k) {
            value = value * 10u + (uint32_t)(text[i + k] - '0');
            factor *= 10u;
        }

        uint64_t carry = value;
        for (size_t j = 0; j < n; ++j) {
            uint64_t t = (uint64_t)acc[j] * (uint64_t)factor + carry;
            acc[j] = (uint32_t)t;
            carry = t >> 32;
        }
        while (carry != 0) {
            if (n == cap) {
                cap = cap * 2 + 1;
                uint32_t* grown = (uint32_t*)realloc(acc, cap * sizeof(uint32_t));
                if (grown == NULL) {
                    j_rt_oom();
                }
                acc = grown;
            }
            acc[n++] = (uint32_t)carry;
            carry >>= 32;
        }
        i += chunk;
    }

    JValue result = j_int_from_magnitude(s, sign, acc, n);
    free(acc);
    *out = result;
    return JR_OK;
}

/* Number of decimal digits in the given canonical magnitude (zero -> 1). */
static size_t magnitude_dec_digits(const uint32_t* limbs, size_t n) {
    if (n == 0 || (n == 1 && limbs[0] == 0)) {
        return 1;
    }
    if (n <= 2) {
        uint64_t m = (uint64_t)limbs[0];
        if (n == 2) {
            m |= (uint64_t)limbs[1] << 32;
        }
        size_t d = 1;
        while (m >= 10) {
            m /= 10;
            ++d;
        }
        return d;
    }

    uint32_t* tmp = (uint32_t*)bigint_xmalloc(n * sizeof(uint32_t));
    memcpy(tmp, limbs, n * sizeof(uint32_t));

    size_t chunks = 0;
    uint32_t top = 0;
    while (n > 0) {
        uint64_t rem = 0;
        for (size_t i = n; i > 0; --i) {
            uint64_t cur = (rem << 32) | (uint64_t)tmp[i - 1];
            tmp[i - 1] = (uint32_t)(cur / BIGINT_DEC_BASE);
            rem = cur % BIGINT_DEC_BASE;
        }
        while (n > 0 && tmp[n - 1] == 0) {
            --n;
        }
        ++chunks;
        top = (uint32_t)rem;
    }
    free(tmp);

    size_t top_digits = 1;
    while (top >= 10) {
        top /= 10;
        ++top_digits;
    }
    return (chunks - 1) * 9 + top_digits;
}

size_t j_bigint_to_str_size(JState* s, JValue v) {
    IntView view;
    int_view_checked(s, v, &view);
    size_t digits = magnitude_dec_digits(view.limbs, view.nlimbs);
    size_t sign_len = view.sign ? 1u : 0u;
    return digits + sign_len + 1; /* trailing NUL */
}

JResult j_bigint_to_str(JState* s, JValue v, char* buf, size_t cap) {
    IntView view;
    int_view_checked(s, v, &view);
    size_t digits = magnitude_dec_digits(view.limbs, view.nlimbs);
    size_t sign_len = view.sign ? 1u : 0u;
    size_t needed = digits + sign_len + 1;

    if (cap < needed) {
        return JR_ERR_RANGE;
    }
    if (buf == NULL) {
        abort();
    }

    if (view.nlimbs <= 2) {
        /* Immediate / small-magnitude path: pure digit emission, no
         * allocation (JV_INT values never touch the heap here). */
        char* p = buf + needed - 1;
        *p = '\0';
        uint64_t m = view_magnitude_u64(&view);
        if (m == 0) {
            *--p = '0';
            return JR_OK;
        }
        do {
            *--p = (char)('0' + (char)(m % 10u));
            m /= 10u;
        } while (m != 0);
        if (view.sign) {
            *--p = '-';
        }
        return JR_OK;
    }

    size_t n = view.nlimbs;
    uint32_t* tmp = (uint32_t*)bigint_xmalloc(n * sizeof(uint32_t));
    memcpy(tmp, view.limbs, n * sizeof(uint32_t));

    char* p = buf + needed - 1;
    *p = '\0';
    while (n > 0) {
        uint64_t rem = 0;
        for (size_t i = n; i > 0; --i) {
            uint64_t cur = (rem << 32) | (uint64_t)tmp[i - 1];
            tmp[i - 1] = (uint32_t)(cur / BIGINT_DEC_BASE);
            rem = cur % BIGINT_DEC_BASE;
        }
        while (n > 0 && tmp[n - 1] == 0) {
            --n;
        }
        if (n > 0) {
            for (int k = 0; k < 9; ++k) {
                *--p = (char)('0' + (char)(rem % 10));
                rem /= 10;
            }
        } else {
            do {
                *--p = (char)('0' + (char)(rem % 10));
                rem /= 10;
            } while (rem != 0);
        }
    }
    free(tmp);

    if (view.sign) {
        *--p = '-';
    }
    return JR_OK;
}

int j_bigint_cmp(JState* s, JValue av, JValue bv) {
    if (s == NULL) {
        abort();
    }
    if (av.tag == JV_INT && bv.tag == JV_INT) {
        return (av.as.i < bv.as.i) ? -1 : ((av.as.i > bv.as.i) ? 1 : 0);
    }
    IntView a;
    IntView b;
    int_view_checked(s, av, &a);
    int_view_checked(s, bv, &b);

    if (a.sign != b.sign) {
        return a.sign ? -1 : 1;
    }
    int mag = magnitude_cmp(a.limbs, a.nlimbs, b.limbs, b.nlimbs);
    return a.sign ? -mag : mag;
}

JValue j_bigint_add(JState* s, JValue av, JValue bv) {
    IntView a;
    IntView b;
    int_view_checked(s, av, &a);
    int_view_checked(s, bv, &b);
    return int_add(s, &a, &b);
}

JValue j_bigint_sub(JState* s, JValue av, JValue bv) {
    IntView a;
    IntView b;
    int_view_checked(s, av, &a);
    int_view_checked(s, bv, &b);
    /* sub(a, b) == add(a, -b); the negated view only flips the sign
     * (kept canonical: a zero magnitude stays sign 0). */
    IntView nb = b;
    if (!view_is_zero(&b)) {
        nb.sign = !b.sign;
    }
    return int_add(s, &a, &nb);
}

JValue j_bigint_mul(JState* s, JValue av, JValue bv) {
    IntView a;
    IntView b;
    int_view_checked(s, av, &a);
    int_view_checked(s, bv, &b);

    if (view_is_zero(&a) || view_is_zero(&b)) {
        return j_value_int(0);
    }
    int32_t sign = a.sign ^ b.sign;
    if (a.nlimbs <= 2 && b.nlimbs <= 2) {
        uint64_t ma = view_magnitude_u64(&a);
        uint64_t mb = view_magnitude_u64(&b);
        uint64_t r = ma * mb; /* ma != 0 and mb != 0 here */
        if (r / ma == mb && j_int_magnitude_fits_i64(sign, r)) {
            return j_value_int(j_int_i64_from_magnitude(sign, r));
        }
    }
    size_t n = 0;
    uint32_t* mag = magnitude_mul(a.limbs, a.nlimbs, b.limbs, b.nlimbs, &n);
    JValue result = j_int_from_magnitude(s, sign, mag, n);
    free(mag);
    return result;
}

/* ================================================================== */
/* RN-H: division/modulo, power, bit operations, shifts, i64 range.    */
/* Helpers below take canonical little-endian base-2^32 magnitudes.    */
/* ================================================================== */

/* Number of significant bits in the magnitude a[0..na). */
static size_t magnitude_bitlen(const uint32_t* a, size_t na) {
    while (na > 0 && a[na - 1] == 0) {
        --na;
    }
    if (na == 0) {
        return 0;
    }
    size_t bits = 0;
    uint32_t top = a[na - 1];
    while (top != 0) {
        ++bits;
        top >>= 1;
    }
    return (na - 1) * 32 + bits;
}

/* Number of leading zero bits of a non-zero 32-bit value. */
static unsigned bigint_clz32(uint32_t v) {
    unsigned n = 0;
    while ((v & 0x80000000u) == 0) {
        v <<= 1;
        ++n;
    }
    return n;
}

/* Compare a canonical magnitude with a uint64_t value: -1, 0 or 1. */
static int magnitude_cmp_u64(const uint32_t* a, size_t na, uint64_t v) {
    uint32_t b[2];
    b[0] = (uint32_t)v;
    b[1] = (uint32_t)(v >> 32);
    size_t nb = (b[1] != 0) ? 2 : 1;
    return magnitude_cmp(a, na, b, nb);
}

/* Convert a magnitude that is known to fit in uint64_t. */
static uint64_t magnitude_to_u64(const uint32_t* a, size_t na) {
    uint64_t v = (uint64_t)a[0];
    if (na > 1) {
        v |= (uint64_t)a[1] << 32;
    }
    return v;
}

/* Schoolbook magnitude division (Knuth algorithm D, base 2^32).
 * Preconditions: bm != 0 and am/bm are canonical magnitudes.  Allocates a
 * fresh malloc buffer for the quotient and the remainder through the
 * *_out parameters; qn_out/rn_out are >= 1 and trimmed. */
static void magnitude_divmod(const uint32_t* am, size_t an,
                             const uint32_t* bm, size_t bn,
                             uint32_t** q_out, size_t* qn_out,
                             uint32_t** r_out, size_t* rn_out) {
    if (magnitude_cmp(am, an, bm, bn) < 0) {
        uint32_t* q = (uint32_t*)bigint_xcalloc(1, sizeof(uint32_t));
        uint32_t* r = (uint32_t*)bigint_xcalloc(an, sizeof(uint32_t));
        memcpy(r, am, an * sizeof(uint32_t));
        *q_out = q;
        *qn_out = 1;
        *r_out = r;
        *rn_out = an;
        return;
    }

    if (bn == 1) {
        uint32_t* q = (uint32_t*)bigint_xcalloc(an, sizeof(uint32_t));
        uint64_t rem = 0;
        for (size_t i = an; i > 0; --i) {
            uint64_t cur = (rem << 32) | (uint64_t)am[i - 1];
            q[i - 1] = (uint32_t)(cur / bm[0]);
            rem = cur % bm[0];
        }
        size_t qn = an;
        while (qn > 1 && q[qn - 1] == 0) {
            --qn;
        }
        uint32_t* r = (uint32_t*)bigint_xcalloc(1, sizeof(uint32_t));
        r[0] = (uint32_t)rem;
        *q_out = q;
        *qn_out = qn;
        *r_out = r;
        *rn_out = 1;
        return;
    }

    /* Normalize so that vn[bn-1] has its top bit set. */
    size_t shift = (size_t)bigint_clz32(bm[bn - 1]);
    uint32_t* un = (uint32_t*)bigint_xcalloc(an + 1, sizeof(uint32_t));
    uint32_t* vn = (uint32_t*)bigint_xcalloc(bn, sizeof(uint32_t));
    if (shift == 0) {
        memcpy(un, am, an * sizeof(uint32_t));
        memcpy(vn, bm, bn * sizeof(uint32_t));
    } else {
        uint32_t carry = 0;
        for (size_t i = 0; i < an; ++i) {
            uint32_t cur = am[i];
            un[i] = (cur << shift) | carry;
            carry = cur >> (32 - shift);
        }
        un[an] = carry;
        carry = 0;
        for (size_t i = 0; i < bn; ++i) {
            uint32_t cur = bm[i];
            vn[i] = (cur << shift) | carry;
            carry = cur >> (32 - shift);
        }
    }

    size_t qn = an - bn + 1;
    uint32_t* q = (uint32_t*)bigint_xcalloc(qn, sizeof(uint32_t));
    const uint64_t base = (uint64_t)1 << 32;
    for (size_t jj = qn; jj > 0; --jj) {
        size_t j = jj - 1;
        uint64_t numer = ((uint64_t)un[j + bn] << 32) | (uint64_t)un[j + bn - 1];
        uint64_t qhat = numer / vn[bn - 1];
        uint64_t rhat = numer % vn[bn - 1];
        while (qhat >= base ||
               qhat * vn[bn - 2] > base * rhat + un[j + bn - 2]) {
            --qhat;
            rhat += vn[bn - 1];
            if (rhat >= base) {
                break;
            }
        }
        /* un[j..j+bn] -= qhat * vn[0..bn). */
        uint64_t borrow = 0;
        for (size_t i = 0; i < bn; ++i) {
            uint64_t p = qhat * vn[i] + borrow;
            uint32_t low = (uint32_t)p;
            uint64_t high = p >> 32;
            uint32_t ui = un[j + i];
            un[j + i] = ui - low;
            borrow = high + (ui < low ? 1u : 0u);
        }
        uint64_t t = (uint64_t)un[j + bn] - borrow;
        un[j + bn] = (uint32_t)t;
        q[j] = (uint32_t)qhat;
        if ((t >> 63) != 0) {
            /* The estimate was one too large: add vn back once. */
            q[j] -= 1;
            uint64_t carry = 0;
            for (size_t i = 0; i < bn; ++i) {
                uint64_t sum = (uint64_t)un[j + i] + vn[i] + carry;
                un[j + i] = (uint32_t)sum;
                carry = sum >> 32;
            }
            un[j + bn] = (uint32_t)((uint64_t)un[j + bn] + carry);
        }
    }

    while (qn > 1 && q[qn - 1] == 0) {
        --qn;
    }
    uint32_t* r = (uint32_t*)bigint_xcalloc(bn, sizeof(uint32_t));
    if (shift == 0) {
        memcpy(r, un, bn * sizeof(uint32_t));
    } else {
        for (size_t i = 0; i < bn; ++i) {
            uint32_t cur = un[i] >> shift;
            if (i + 1 < bn) {
                cur |= un[i + 1] << (32 - shift);
            }
            r[i] = cur;
        }
    }
    size_t rn = bn;
    while (rn > 1 && r[rn - 1] == 0) {
        --rn;
    }
    free(un);
    free(vn);
    *q_out = q;
    *qn_out = qn;
    *r_out = r;
    *rn_out = rn;
}

/* Floor division (Python/SPEC semantics) of two int-family views:
 * q = floor(a/b), r = a - b*q.  Preconditions: b view non-zero.
 * Allocates fresh magnitude buffers for both halves (caller frees). */
static void int_floor_divmod(const IntView* a, const IntView* b,
                             uint32_t** q_out, size_t* qn_out, int32_t* qsign_out,
                             uint32_t** r_out, size_t* rn_out, int32_t* rsign_out) {
    uint32_t* qm = NULL;
    uint32_t* rm = NULL;
    size_t qn = 0;
    size_t rn = 0;
    magnitude_divmod(a->limbs, a->nlimbs, b->limbs, b->nlimbs,
                     &qm, &qn, &rm, &rn);

    int32_t qsign = 0;
    int32_t rsign = b->sign;
    if (a->sign != b->sign) {
        bool rzero = (rn == 1 && rm[0] == 0);
        if (!rzero) {
            /* Truncated quotient/remainder have opposite sign from b here:
             * floor quotient gains one and the remainder becomes |b|-r. */
            uint32_t one = 1;
            size_t qn1 = 0;
            size_t rn1 = 0;
            uint32_t* q1 = magnitude_add(qm, qn, &one, 1, &qn1);
            free(qm);
            qm = q1;
            qn = qn1;
            uint32_t* r1 = magnitude_sub(b->limbs, b->nlimbs, rm, rn, &rn1);
            free(rm);
            rm = r1;
            rn = rn1;
            qsign = 1;
        } else {
            qsign = (qn == 1 && qm[0] == 0) ? 0 : 1;
        }
    }
    *q_out = qm;
    *qn_out = qn;
    *qsign_out = qsign;
    *r_out = rm;
    *rn_out = rn;
    *rsign_out = rsign;
}

/* Exact i64 floor division for the immediate fast path.  Preconditions:
 * b != 0 and not (a == INT64_MIN && b == -1).  C division truncates toward
 * zero; the floor correction applies when the remainder opposes b. */
static void int_divmod_i64(int64_t a, int64_t b, int64_t* q, int64_t* r) {
    int64_t t = a / b;
    int64_t rem = a % b;
    if (rem != 0 && ((rem < 0) != (b < 0))) {
        t -= 1;
        rem += b;
    }
    *q = t;
    *r = rem;
}

/* True when (a, b) is the one i64 pair whose floor quotient does not fit
 * int64 (INT64_MIN // -1 == +2^63). */
static bool int_div_special(int64_t a, int64_t b) {
    return a == INT64_MIN && b == -1;
}

JResult j_bigint_div(JState* s, JValue av, JValue bv, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    if (av.tag == JV_INT && bv.tag == JV_INT) {
        if (bv.as.i == 0) {
            return JR_ERR_DIV_ZERO;
        }
        if (int_div_special(av.as.i, bv.as.i)) {
            /* INT64_MIN // -1 == +2^63 -> promoted BigInt. */
            uint32_t mag[2];
            mag[0] = 0u;
            mag[1] = 0x80000000u;
            *out = j_int_from_magnitude(s, 0, mag, 2);
            return JR_OK;
        }
        int64_t q;
        int64_t r;
        int_divmod_i64(av.as.i, bv.as.i, &q, &r);
        (void)r;
        *out = j_value_int(q);
        return JR_OK;
    }
    IntView a;
    IntView b;
    int_view_checked(s, av, &a);
    int_view_checked(s, bv, &b);
    if (view_is_zero(&b)) {
        return JR_ERR_DIV_ZERO;
    }
    uint32_t* qm = NULL;
    uint32_t* rm = NULL;
    size_t qn = 0;
    size_t rn = 0;
    int32_t qsign = 0;
    int32_t rsign = 0;
    int_floor_divmod(&a, &b, &qm, &qn, &qsign, &rm, &rn, &rsign);
    free(rm);
    JValue result = j_int_from_magnitude(s, qsign, qm, qn);
    free(qm);
    *out = result;
    return JR_OK;
}

JResult j_bigint_mod(JState* s, JValue av, JValue bv, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    if (av.tag == JV_INT && bv.tag == JV_INT) {
        if (bv.as.i == 0) {
            return JR_ERR_DIV_ZERO;
        }
        if (int_div_special(av.as.i, bv.as.i)) {
            /* INT64_MIN % -1 == 0 (|r| < |b| <= 2^63 always fits). */
            *out = j_value_int(0);
            return JR_OK;
        }
        int64_t q;
        int64_t r;
        int_divmod_i64(av.as.i, bv.as.i, &q, &r);
        (void)q;
        *out = j_value_int(r);
        return JR_OK;
    }
    IntView a;
    IntView b;
    int_view_checked(s, av, &a);
    int_view_checked(s, bv, &b);
    if (view_is_zero(&b)) {
        return JR_ERR_DIV_ZERO;
    }
    uint32_t* qm = NULL;
    uint32_t* rm = NULL;
    size_t qn = 0;
    size_t rn = 0;
    int32_t qsign = 0;
    int32_t rsign = 0;
    int_floor_divmod(&a, &b, &qm, &qn, &qsign, &rm, &rn, &rsign);
    free(qm);
    JValue result = j_int_from_magnitude(s, rsign, rm, rn);
    free(rm);
    *out = result;
    return JR_OK;
}

JResult j_bigint_divmod(JState* s, JValue av, JValue bv,
                        JValue* out_q, JValue* out_r) {
    if (s == NULL || out_q == NULL || out_r == NULL) {
        abort();
    }
    if (av.tag == JV_INT && bv.tag == JV_INT) {
        if (bv.as.i == 0) {
            return JR_ERR_DIV_ZERO;
        }
        if (int_div_special(av.as.i, bv.as.i)) {
            uint32_t mag[2];
            mag[0] = 0u;
            mag[1] = 0x80000000u;
            *out_q = j_int_from_magnitude(s, 0, mag, 2);
            *out_r = j_value_int(0);
            return JR_OK;
        }
        int64_t q;
        int64_t r;
        int_divmod_i64(av.as.i, bv.as.i, &q, &r);
        *out_q = j_value_int(q);
        *out_r = j_value_int(r);
        return JR_OK;
    }
    IntView a;
    IntView b;
    int_view_checked(s, av, &a);
    int_view_checked(s, bv, &b);
    if (view_is_zero(&b)) {
        return JR_ERR_DIV_ZERO;
    }
    uint32_t* qm = NULL;
    uint32_t* rm = NULL;
    size_t qn = 0;
    size_t rn = 0;
    int32_t qsign = 0;
    int32_t rsign = 0;
    int_floor_divmod(&a, &b, &qm, &qn, &qsign, &rm, &rn, &rsign);
    JValue qv = j_int_from_magnitude(s, qsign, qm, qn);
    free(qm);
    /* Keep the first result reachable while the second one is allocated
     * (a stress collection can run inside bigint_make). */
    size_t mark = j_root_mark(s);
    j_root_push(s, &qv);
    JValue rv = j_int_from_magnitude(s, rsign, rm, rn);
    free(rm);
    j_root_restore(s, mark);
    *out_q = qv;
    *out_r = rv;
    return JR_OK;
}

/* Shift a canonical non-zero magnitude right by one bit (in place). */
static void magnitude_shr1(uint32_t* a, size_t* an) {
    size_t n = *an;
    uint32_t carry = 0;
    for (size_t i = n; i > 0; --i) {
        uint32_t cur = a[i - 1];
        a[i - 1] = (cur >> 1) | carry;
        carry = cur << 31;
    }
    while (n > 1 && a[n - 1] == 0) {
        --n;
    }
    *an = n;
}

JResult j_bigint_pow(JState* s, JValue basev, JValue expv, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    IntView base;
    IntView exp;
    int_view_checked(s, basev, &base);
    int_view_checked(s, expv, &exp);

    /* 1. Negative exponent is rejected before anything else. */
    if (exp.sign) {
        return JR_ERR_BAD_VALUE;
    }
    /* 2. exp == 0: 1 for every base, including 0**0 and huge bases. */
    if (view_is_zero(&exp)) {
        *out = j_value_int(1);
        return JR_OK;
    }
    /* 3. base == 0 with exp >= 1. */
    if (view_is_zero(&base)) {
        *out = j_value_int(0);
        return JR_OK;
    }
    /* 4. |base| == 1. */
    if (base.nlimbs == 1 && base.limbs[0] == 1) {
        bool odd = (exp.limbs[0] & 1u) != 0;
        *out = j_value_int((base.sign && odd) ? -1 : 1);
        return JR_OK;
    }

    /* 4b. i64 fast path: |base| >= 2, so the result fits int64 iff every
     * partial product fits (the magnitude grows monotonically).  The loop
     * is bounded by ~63 iterations whether it succeeds or overflows. */
    if (base.nlimbs <= 2 && exp.nlimbs <= 2) {
        uint64_t exp64 = view_magnitude_u64(&exp);
        uint64_t bmag = view_magnitude_u64(&base);
        if (j_int_magnitude_fits_i64(base.sign, bmag)) {
            int64_t b64 = j_int_i64_from_magnitude(base.sign, bmag);
            int64_t acc = 1;
            bool fits = true;
            for (uint64_t i = 0; i < exp64; ++i) {
                if (!i64_mul_checked(acc, b64, &acc)) {
                    fits = false;
                    break;
                }
            }
            if (fits) {
                *out = j_value_int(acc);
                return JR_OK;
            }
        }
        /* Fall through: overflow (or a >i64 base) goes to the general
         * magnitude path with its frozen a-priori pre-check. */
    }

    /* 5./6. Frozen a-priori magnitude pre-check (no allocation yet). */
    size_t L = magnitude_bitlen(base.limbs, base.nlimbs); /* >= 2 */
    uint64_t max_exp = (uint64_t)(SIZE_MAX / L);
    if (magnitude_cmp_u64(exp.limbs, exp.nlimbs, max_exp) > 0) {
        return JR_ERR_RANGE;
    }
    uint64_t expval = magnitude_to_u64(exp.limbs, exp.nlimbs);
    size_t total_bits = L * (size_t)expval;
    size_t est_limbs = total_bits / 32 + (total_bits % 32 != 0 ? 1u : 0u);
    if (est_limbs > J_BIGINT_MAX_LIMBS) {
        return JR_ERR_RANGE;
    }

    /* 7. Exact square-and-multiply on raw magnitude buffers.  The square
     * base^(2^i) is only formed when a higher exponent bit remains, so no
     * intermediate exceeds |base|^exp. */
    uint32_t* acc = (uint32_t*)bigint_xcalloc(1, sizeof(uint32_t));
    acc[0] = 1;
    size_t acc_n = 1;
    uint32_t* bp = (uint32_t*)bigint_xmalloc(base.nlimbs * sizeof(uint32_t));
    memcpy(bp, base.limbs, base.nlimbs * sizeof(uint32_t));
    size_t bp_n = base.nlimbs;
    uint32_t* ev = (uint32_t*)bigint_xmalloc(exp.nlimbs * sizeof(uint32_t));
    memcpy(ev, exp.limbs, exp.nlimbs * sizeof(uint32_t));
    size_t ev_n = exp.nlimbs;

    for (;;) {
        if ((ev[0] & 1u) != 0) {
            size_t tn = 0;
            uint32_t* t = magnitude_mul(acc, acc_n, bp, bp_n, &tn);
            free(acc);
            acc = t;
            acc_n = tn;
        }
        magnitude_shr1(ev, &ev_n);
        if (ev_n == 1 && ev[0] == 0) {
            break;
        }
        size_t sqn = 0;
        uint32_t* sq = magnitude_mul(bp, bp_n, bp, bp_n, &sqn);
        free(bp);
        bp = sq;
        bp_n = sqn;
    }
    free(bp);
    free(ev);

    int32_t sign = (base.sign && (exp.limbs[0] & 1u) != 0) ? 1 : 0;
    JValue result = j_int_from_magnitude(s, sign, acc, acc_n);
    free(acc);
    *out = result;
    return JR_OK;
}

JResult j_bigint_shl(JState* s, JValue av, JValue nv, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    IntView a;
    IntView n;
    int_view_checked(s, av, &a);
    int_view_checked(s, nv, &n);
    if (n.sign) {
        return JR_ERR_BAD_VALUE;
    }
    if (view_is_zero(&a)) {
        /* 0 << n == 0 for every representable count. */
        *out = j_value_int(0);
        return JR_OK;
    }
    /* Any count needing more than one limb is >= 2^32, far past the
     * ceiling after division by 32. */
    if (n.nlimbs > 1) {
        return JR_ERR_RANGE;
    }
    uint64_t nval = (uint64_t)n.limbs[0];

    /* i64 fast path: the shifted magnitude must still fit int64.  Compute
     * the shift only when the result is provably inside uint64 (bitlen sum
     * <= 64), then check the signed range on the exact magnitude. */
    if (a.nlimbs <= 2 && nval < 64) {
        uint64_t ma = view_magnitude_u64(&a);
        size_t bl = u64_bitlen(ma);
        if (bl + nval <= 64) {
            uint64_t mag = ma << nval; /* < 2^64 by the bitlen check */
            if (j_int_magnitude_fits_i64(a.sign, mag)) {
                *out = j_value_int(j_int_i64_from_magnitude(a.sign, mag));
                return JR_OK;
            }
        }
        /* Not representable as an immediate: fall through to the general
         * path (which builds the BigInt result and enforces the ceiling). */
    }

    size_t word_shift = (size_t)(nval / 32);
    size_t bit_shift = (size_t)(nval % 32);
    /* est_limbs = nlimbs(a) + n/32 + 1; reject when it exceeds the cap. */
    if (word_shift >= J_BIGINT_MAX_LIMBS) {
        return JR_ERR_RANGE;
    }
    if (a.nlimbs > J_BIGINT_MAX_LIMBS - 1 - word_shift) {
        return JR_ERR_RANGE;
    }
    size_t out_n = a.nlimbs + word_shift + 1;
    uint32_t* mag = (uint32_t*)bigint_xcalloc(out_n, sizeof(uint32_t));
    if (bit_shift == 0) {
        memcpy(mag + word_shift, a.limbs, a.nlimbs * sizeof(uint32_t));
    } else {
        uint64_t carry = 0;
        for (size_t i = 0; i < a.nlimbs; ++i) {
            uint64_t cur = ((uint64_t)a.limbs[i] << bit_shift) | carry;
            mag[word_shift + i] = (uint32_t)cur;
            carry = cur >> 32;
        }
        mag[word_shift + a.nlimbs] = (uint32_t)carry;
    }
    JValue result = j_int_from_magnitude(s, a.sign, mag, out_n);
    free(mag);
    *out = result;
    return JR_OK;
}

JResult j_bigint_shr(JState* s, JValue av, JValue nv, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    IntView a;
    IntView n;
    int_view_checked(s, av, &a);
    int_view_checked(s, nv, &n);
    if (n.sign) {
        return JR_ERR_BAD_VALUE;
    }
    if (view_is_zero(&a)) {
        *out = j_value_int(0);
        return JR_OK;
    }
    uint64_t abits = (uint64_t)magnitude_bitlen(a.limbs, a.nlimbs);
    /* Shifting by at least the bit length collapses a non-zero value to
     * 0 (non-negative) or -1 (negative); never allocates a range failure. */
    if (magnitude_cmp_u64(n.limbs, n.nlimbs, abits) >= 0) {
        *out = a.sign ? j_value_int(-1) : j_value_int(0);
        return JR_OK;
    }
    /* Here n < abits <= 64, so an immediate count is <= 63 and the exact
     * floor result fits int64: pure shift, no allocation.  (Only reachable
     * for magnitudes that fit int64; anything wider keeps the general
     * path below.) */
    if (a.nlimbs <= 2 && n.nlimbs == 1) {
        uint64_t nval = (uint64_t)n.limbs[0];
        uint64_t ma = view_magnitude_u64(&a);
        if (!a.sign && ma <= (uint64_t)INT64_MAX) {
            *out = j_value_int((int64_t)(ma >> nval));
            return JR_OK;
        }
        if (a.sign && ma <= ((uint64_t)1 << 63)) {
            /* Negative source whose magnitude fits int64 (every JV_INT and
             * every small BigInt).  floor(a / 2^n) = -ceil(|a| / 2^n),
             * computed entirely on the unsigned magnitude (no signed
             * shift of a negative value, no UB for any n <= 63:
             * ma + (2^n - 1) <= 2^64 - 1). */
            uint64_t q = (ma + ((((uint64_t)1) << nval) - 1u)) >> nval;
            *out = j_value_int(j_int_i64_from_magnitude(1, q));
            return JR_OK;
        }
        /* Fall through: wide magnitudes use the general limb path. */
    }
    uint64_t nval = magnitude_to_u64(n.limbs, n.nlimbs);
    size_t word_shift = (size_t)(nval / 32);
    size_t bit_shift = (size_t)(nval % 32);
    size_t out_n = a.nlimbs - word_shift;
    uint32_t* mag = (uint32_t*)bigint_xcalloc(out_n + 1, sizeof(uint32_t));
    for (size_t i = 0; i < out_n; ++i) {
        uint64_t cur = (uint64_t)a.limbs[word_shift + i] >> bit_shift;
        if (bit_shift != 0 && word_shift + i + 1 < a.nlimbs) {
            cur |= (uint64_t)a.limbs[word_shift + i + 1] << (32 - bit_shift);
        }
        mag[i] = (uint32_t)cur;
    }
    if (a.sign) {
        /* Did the shift discard any non-zero bit?  Whole limbs below
         * word_shift and (when bit_shift != 0) the low bits of the first
         * kept limb all belong to the remainder. */
        bool nonzero_rem = false;
        for (size_t i = 0; i < word_shift; ++i) {
            if (a.limbs[i] != 0) {
                nonzero_rem = true;
                break;
            }
        }
        if (!nonzero_rem && bit_shift != 0) {
            uint32_t low_mask = ((uint32_t)1 << bit_shift) - 1u;
            if ((a.limbs[word_shift] & low_mask) != 0) {
                nonzero_rem = true;
            }
        }
        if (nonzero_rem) {
            /* Round toward negative infinity: -(|a| >> n) - 1. */
            uint64_t carry = 1;
            for (size_t i = 0; i <= out_n; ++i) {
                uint64_t sum = (uint64_t)mag[i] + carry;
                mag[i] = (uint32_t)sum;
                carry = sum >> 32;
                if (carry == 0) {
                    break;
                }
            }
        }
    }
    JValue result = j_int_from_magnitude(s, a.sign, mag, out_n + 1);
    free(mag);
    *out = result;
    return JR_OK;
}

enum {
    BIGINT_BIT_AND = 0,
    BIGINT_BIT_OR = 1,
    BIGINT_BIT_XOR = 2
};

/* Bitwise operations over the infinite two's-complement bit strings.
 * Operands are sign-extended into n = max(na, nb) + 1 limbs; a negative
 * result is negated back to sign-magnitude.  (i64*i64 results always fit
 * int64 and are handled by the immediate fast paths in the public API.) */
static JValue int_bitop(JState* s, const IntView* a, const IntView* b, int op) {
    size_t n = (a->nlimbs > b->nlimbs ? a->nlimbs : b->nlimbs) + 1;
    uint32_t* x = (uint32_t*)bigint_xcalloc(n, sizeof(uint32_t));
    uint32_t* y = (uint32_t*)bigint_xcalloc(n, sizeof(uint32_t));
    uint32_t* z = (uint32_t*)bigint_xcalloc(n, sizeof(uint32_t));
    for (size_t i = 0; i < n; ++i) {
        x[i] = (i < a->nlimbs) ? a->limbs[i] : 0u;
        y[i] = (i < b->nlimbs) ? b->limbs[i] : 0u;
    }
    /* Negative operands enter as the low n limbs of their two's-complement
     * representation: negate the zero-extended magnitude over n limbs. */
    if (a->sign) {
        uint64_t carry = 1;
        for (size_t i = 0; i < n; ++i) {
            uint64_t sum = (uint64_t)(~x[i]) + carry;
            x[i] = (uint32_t)sum;
            carry = sum >> 32;
        }
    }
    if (b->sign) {
        uint64_t carry = 1;
        for (size_t i = 0; i < n; ++i) {
            uint64_t sum = (uint64_t)(~y[i]) + carry;
            y[i] = (uint32_t)sum;
            carry = sum >> 32;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        if (op == BIGINT_BIT_AND) {
            z[i] = x[i] & y[i];
        } else if (op == BIGINT_BIT_OR) {
            z[i] = x[i] | y[i];
        } else {
            z[i] = x[i] ^ y[i];
        }
    }
    bool neg;
    if (op == BIGINT_BIT_AND) {
        neg = (a->sign != 0) && (b->sign != 0);
    } else if (op == BIGINT_BIT_OR) {
        neg = (a->sign != 0) || (b->sign != 0);
    } else {
        neg = (a->sign != 0) != (b->sign != 0);
    }
    JValue result;
    if (neg) {
        /* Negate the two's-complement result to recover its magnitude. */
        uint64_t carry = 1;
        for (size_t i = 0; i < n; ++i) {
            uint64_t sum = (uint64_t)(~z[i]) + carry;
            z[i] = (uint32_t)sum;
            carry = sum >> 32;
        }
        result = j_int_from_magnitude(s, 1, z, n);
    } else {
        result = j_int_from_magnitude(s, 0, z, n);
    }
    free(x);
    free(y);
    free(z);
    return result;
}

JValue j_bigint_and(JState* s, JValue a, JValue b) {
    if (s == NULL) {
        abort();
    }
    if (a.tag == JV_INT && b.tag == JV_INT) {
        /* Two's-complement bitwise on the 64-bit patterns equals the
         * infinite two's-complement semantics; the result fits int64. */
        uint64_t z = (uint64_t)a.as.i & (uint64_t)b.as.i;
        return j_value_int((int64_t)z);
    }
    IntView av;
    IntView bv;
    int_view_checked(s, a, &av);
    int_view_checked(s, b, &bv);
    return int_bitop(s, &av, &bv, BIGINT_BIT_AND);
}

JValue j_bigint_or(JState* s, JValue a, JValue b) {
    if (s == NULL) {
        abort();
    }
    if (a.tag == JV_INT && b.tag == JV_INT) {
        uint64_t z = (uint64_t)a.as.i | (uint64_t)b.as.i;
        return j_value_int((int64_t)z);
    }
    IntView av;
    IntView bv;
    int_view_checked(s, a, &av);
    int_view_checked(s, b, &bv);
    return int_bitop(s, &av, &bv, BIGINT_BIT_OR);
}

JValue j_bigint_xor(JState* s, JValue a, JValue b) {
    if (s == NULL) {
        abort();
    }
    if (a.tag == JV_INT && b.tag == JV_INT) {
        uint64_t z = (uint64_t)a.as.i ^ (uint64_t)b.as.i;
        return j_value_int((int64_t)z);
    }
    IntView av;
    IntView bv;
    int_view_checked(s, a, &av);
    int_view_checked(s, b, &bv);
    return int_bitop(s, &av, &bv, BIGINT_BIT_XOR);
}

JValue j_bigint_inv(JState* s, JValue av) {
    if (s == NULL) {
        abort();
    }
    if (av.tag == JV_INT) {
        /* inv(x) == -x - 1 == bitwise NOT of the two's-complement pattern;
         * the result always fits int64. */
        return j_value_int((int64_t)(~(uint64_t)av.as.i));
    }
    IntView a;
    int_view_checked(s, av, &a);
    uint32_t one = 1;
    if (!a.sign) {
        /* inv(x) = -(x + 1) for x >= 0. */
        size_t n = 0;
        uint32_t* mag = magnitude_add(a.limbs, a.nlimbs, &one, 1, &n);
        JValue result = j_int_from_magnitude(s, 1, mag, n);
        free(mag);
        return result;
    }
    /* inv(-m) = m - 1 for m >= 1. */
    size_t n = 0;
    uint32_t* mag = magnitude_sub(a.limbs, a.nlimbs, &one, 1, &n);
    JValue result = j_int_from_magnitude(s, 0, mag, n);
    free(mag);
    return result;
}

static bool bigint_fits_i64_internal(const JBigInt* v) {
    if (v->nlimbs > 2) {
        return false;
    }
    uint64_t mag = (uint64_t)v->limbs[0];
    if (v->nlimbs > 1) {
        mag |= (uint64_t)v->limbs[1] << 32;
    }
    return j_int_magnitude_fits_i64(v->sign, mag);
}

bool j_bigint_fits_i64(JState* s, JValue v) {
    if (v.tag == JV_INT) {
        return true;
    }
    return bigint_fits_i64_internal(bigint_obj(s, v));
}

JResult j_bigint_to_i64(JState* s, JValue v, int64_t* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    if (v.tag == JV_INT) {
        *out = v.as.i;
        return JR_OK;
    }
    const JBigInt* a = bigint_obj(s, v);
    if (!bigint_fits_i64_internal(a)) {
        return JR_ERR_RANGE;
    }
    uint64_t mag = (uint64_t)a->limbs[0];
    if (a->nlimbs > 1) {
        mag |= (uint64_t)a->limbs[1] << 32;
    }
    *out = j_int_i64_from_magnitude(a->sign, mag);
    return JR_OK;
}

/* ---- RN-I-A: int family -> double bridge ---- */

/* Number of significant bits of the magnitude (0 for zero). */
static unsigned magnitude_bit_length(const uint32_t* limbs, size_t nlimbs) {
    for (size_t i = nlimbs; i > 0; --i) {
        uint32_t limb = limbs[i - 1];
        if (limb != 0) {
            unsigned bits = 0;
            while (limb != 0) {
                bits++;
                limb >>= 1;
            }
            return (unsigned)((i - 1) * 32 + bits);
        }
    }
    return 0;
}

static bool magnitude_bit_at(const uint32_t* limbs, size_t nlimbs, size_t pos) {
    size_t wi = pos / 32;
    unsigned off = (unsigned)(pos % 32);
    if (wi >= nlimbs) return false;
    return ((limbs[wi] >> off) & 1u) != 0;
}

/* True when any magnitude bit strictly below `pos` is set. */
static bool magnitude_any_below(const uint32_t* limbs, size_t nlimbs, size_t pos) {
    size_t full = pos / 32;
    unsigned rem = (unsigned)(pos % 32);
    for (size_t i = 0; i < full && i < nlimbs; ++i) {
        if (limbs[i] != 0) return true;
    }
    if (rem > 0 && full < nlimbs) {
        uint32_t mask = ((uint32_t)1u << rem) - 1u;
        if ((limbs[full] & mask) != 0) return true;
    }
    return false;
}

/* 64-bit window (magnitude >> shift) & 0xFFFFFFFFFFFFFFFF. */
static uint64_t magnitude_window64(const uint32_t* limbs, size_t nlimbs,
                                   size_t shift) {
    size_t wi = shift / 32;
    unsigned off = (unsigned)(shift % 32);
    uint64_t lo = 0;
    if (wi < nlimbs) lo |= (uint64_t)limbs[wi];
    if (wi + 1 < nlimbs) lo |= (uint64_t)limbs[wi + 1] << 32;
    if (off == 0) return lo;
    uint64_t hi = 0;
    if (wi + 2 < nlimbs) hi |= (uint64_t)limbs[wi + 2];
    if (wi + 3 < nlimbs) hi |= (uint64_t)limbs[wi + 3] << 32;
    return (lo >> off) | (hi << (64 - off));
}

/* The frozen nearest-even conversion.  Both representations share this one
 * algorithm, so a JV_INT result is bit-identical to the old BigInt path. */
static double magnitude_to_double(int32_t sign, const uint32_t* limbs,
                                  size_t nlimbs) {
    unsigned bits = magnitude_bit_length(limbs, nlimbs);
    if (bits == 0) return 0.0;
    double magnitude;
    if (bits <= 53) {
        uint64_t m = 0;
        for (size_t i = nlimbs; i > 0; --i) {
            m = (m << 32) | (uint64_t)limbs[i - 1];
        }
        magnitude = (double)m;
    } else {
        size_t shift = (size_t)bits - 53;
        uint64_t w = magnitude_window64(limbs, nlimbs, shift);
        uint64_t mant = w & ((UINT64_C(1) << 53) - 1);
        bool round_up =
            magnitude_bit_at(limbs, nlimbs, shift - 1) &&
            (magnitude_any_below(limbs, nlimbs, shift - 1) || (mant & 1u) != 0);
        if (round_up) {
            mant++;
            if (mant == (UINT64_C(1) << 53)) {
                mant >>= 1;
                shift++;
            }
        }
        if (shift > 2000) {
            magnitude = INFINITY;
        } else {
            magnitude = ldexp((double)mant, (int)shift);
        }
    }
    return sign ? -magnitude : magnitude;
}

double j_bigint_to_double(JState* s, JValue v) {
    IntView a;
    int_view_checked(s, v, &a);
    return magnitude_to_double(a.sign, a.limbs, a.nlimbs);
}
