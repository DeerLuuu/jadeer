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

/* Validate the state pointer and the JValue tag, then return the object. */
static JBigInt* bigint_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_BIGINT || v.as.ptr == NULL) {
        abort();
    }
    return (JBigInt*)v.as.ptr;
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

static JValue bigint_zero(JState* s) {
    uint32_t zero = 0;
    return bigint_make(s, 0, &zero, 1);
}

/* out = a + b on magnitudes. Returns a malloc buffer with *out_n limbs. */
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

    uint32_t mag[2];
    int32_t sign;
    uint64_t magnitude;
    if (v < 0) {
        sign = 1;
        /* Avoid signed overflow for INT64_MIN. */
        magnitude = (uint64_t)(-(v + 1)) + 1u;
    } else {
        sign = 0;
        magnitude = (uint64_t)v;
    }
    mag[0] = (uint32_t)magnitude;
    mag[1] = (uint32_t)(magnitude >> 32);
    return bigint_make(s, sign, mag, 2);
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
        uint32_t zero = 0;
        *out = bigint_make(s, 0, &zero, 1);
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

    JValue result = bigint_make(s, sign, acc, n);
    free(acc);
    *out = result;
    return JR_OK;
}

/* Number of decimal digits in the magnitude of a (non-zero handled too). */
static size_t bigint_magnitude_digits(const JBigInt* a) {
    if (bigint_is_zero(a)) {
        return 1;
    }

    size_t n = a->nlimbs;
    uint32_t* tmp = (uint32_t*)bigint_xmalloc(n * sizeof(uint32_t));
    memcpy(tmp, a->limbs, n * sizeof(uint32_t));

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
    const JBigInt* a = bigint_check(s, v);
    size_t digits = bigint_magnitude_digits(a);
    size_t sign_len = a->sign ? 1u : 0u;
    return digits + sign_len + 1; /* trailing NUL */
}

JResult j_bigint_to_str(JState* s, JValue v, char* buf, size_t cap) {
    const JBigInt* a = bigint_check(s, v);
    size_t digits = bigint_magnitude_digits(a);
    size_t sign_len = a->sign ? 1u : 0u;
    size_t needed = digits + sign_len + 1;

    if (cap < needed) {
        return JR_ERR_RANGE;
    }
    if (buf == NULL) {
        abort();
    }

    if (bigint_is_zero(a)) {
        buf[0] = '0';
        buf[1] = '\0';
        return JR_OK;
    }

    size_t n = a->nlimbs;
    uint32_t* tmp = (uint32_t*)bigint_xmalloc(n * sizeof(uint32_t));
    memcpy(tmp, a->limbs, n * sizeof(uint32_t));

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

    if (a->sign) {
        *--p = '-';
    }
    return JR_OK;
}

int j_bigint_cmp(JState* s, JValue av, JValue bv) {
    const JBigInt* a = bigint_check(s, av);
    const JBigInt* b = bigint_check(s, bv);

    if (a->sign != b->sign) {
        return a->sign ? -1 : 1;
    }
    int mag = magnitude_cmp(a->limbs, a->nlimbs, b->limbs, b->nlimbs);
    return a->sign ? -mag : mag;
}

JValue j_bigint_add(JState* s, JValue av, JValue bv) {
    const JBigInt* a = bigint_check(s, av);
    const JBigInt* b = bigint_check(s, bv);

    if (bigint_is_zero(a)) {
        return bigint_make(s, b->sign, b->limbs, b->nlimbs);
    }
    if (bigint_is_zero(b)) {
        return bigint_make(s, a->sign, a->limbs, a->nlimbs);
    }

    if (a->sign == b->sign) {
        size_t n = 0;
        uint32_t* mag = magnitude_add(a->limbs, a->nlimbs,
                                      b->limbs, b->nlimbs, &n);
        JValue result = bigint_make(s, a->sign, mag, n);
        free(mag);
        return result;
    }

    int c = magnitude_cmp(a->limbs, a->nlimbs, b->limbs, b->nlimbs);
    if (c == 0) {
        return bigint_zero(s);
    }
    if (c > 0) {
        size_t n = 0;
        uint32_t* mag = magnitude_sub(a->limbs, a->nlimbs,
                                      b->limbs, b->nlimbs, &n);
        JValue result = bigint_make(s, a->sign, mag, n);
        free(mag);
        return result;
    } else {
        size_t n = 0;
        uint32_t* mag = magnitude_sub(b->limbs, b->nlimbs,
                                      a->limbs, a->nlimbs, &n);
        JValue result = bigint_make(s, b->sign, mag, n);
        free(mag);
        return result;
    }
}

JValue j_bigint_sub(JState* s, JValue av, JValue bv) {
    const JBigInt* a = bigint_check(s, av);
    const JBigInt* b = bigint_check(s, bv);

    if (bigint_is_zero(b)) {
        return bigint_make(s, a->sign, a->limbs, a->nlimbs);
    }
    if (bigint_is_zero(a)) {
        return bigint_make(s, b->sign ? 0 : 1, b->limbs, b->nlimbs);
    }

    if (a->sign != b->sign) {
        size_t n = 0;
        uint32_t* mag = magnitude_add(a->limbs, a->nlimbs,
                                      b->limbs, b->nlimbs, &n);
        JValue result = bigint_make(s, a->sign, mag, n);
        free(mag);
        return result;
    }

    int c = magnitude_cmp(a->limbs, a->nlimbs, b->limbs, b->nlimbs);
    if (c == 0) {
        return bigint_zero(s);
    }
    if (c > 0) {
        size_t n = 0;
        uint32_t* mag = magnitude_sub(a->limbs, a->nlimbs,
                                      b->limbs, b->nlimbs, &n);
        JValue result = bigint_make(s, a->sign, mag, n);
        free(mag);
        return result;
    } else {
        size_t n = 0;
        uint32_t* mag = magnitude_sub(b->limbs, b->nlimbs,
                                      a->limbs, a->nlimbs, &n);
        JValue result = bigint_make(s, a->sign ? 0 : 1, mag, n);
        free(mag);
        return result;
    }
}

JValue j_bigint_mul(JState* s, JValue av, JValue bv) {
    const JBigInt* a = bigint_check(s, av);
    const JBigInt* b = bigint_check(s, bv);

    if (bigint_is_zero(a) || bigint_is_zero(b)) {
        return bigint_zero(s);
    }
    size_t n = 0;
    uint32_t* mag = magnitude_mul(a->limbs, a->nlimbs,
                                  b->limbs, b->nlimbs, &n);
    JValue result = bigint_make(s, a->sign ^ b->sign, mag, n);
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

/* Floor division (Python/SPEC semantics) of two BigInts: q = floor(a/b),
 * r = a - b*q.  Preconditions: a/b canonical and b != 0.  Allocates fresh
 * magnitude buffers for both halves (caller frees them). */
static void bigint_floor_divmod(const JBigInt* a, const JBigInt* b,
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

JResult j_bigint_div(JState* s, JValue av, JValue bv, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    const JBigInt* a = bigint_check(s, av);
    const JBigInt* b = bigint_check(s, bv);
    if (bigint_is_zero(b)) {
        return JR_ERR_DIV_ZERO;
    }
    uint32_t* qm = NULL;
    uint32_t* rm = NULL;
    size_t qn = 0;
    size_t rn = 0;
    int32_t qsign = 0;
    int32_t rsign = 0;
    bigint_floor_divmod(a, b, &qm, &qn, &qsign, &rm, &rn, &rsign);
    free(rm);
    JValue result = bigint_make(s, qsign, qm, qn);
    free(qm);
    *out = result;
    return JR_OK;
}

JResult j_bigint_mod(JState* s, JValue av, JValue bv, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    const JBigInt* a = bigint_check(s, av);
    const JBigInt* b = bigint_check(s, bv);
    if (bigint_is_zero(b)) {
        return JR_ERR_DIV_ZERO;
    }
    uint32_t* qm = NULL;
    uint32_t* rm = NULL;
    size_t qn = 0;
    size_t rn = 0;
    int32_t qsign = 0;
    int32_t rsign = 0;
    bigint_floor_divmod(a, b, &qm, &qn, &qsign, &rm, &rn, &rsign);
    free(qm);
    JValue result = bigint_make(s, rsign, rm, rn);
    free(rm);
    *out = result;
    return JR_OK;
}

JResult j_bigint_divmod(JState* s, JValue av, JValue bv,
                        JValue* out_q, JValue* out_r) {
    if (s == NULL || out_q == NULL || out_r == NULL) {
        abort();
    }
    const JBigInt* a = bigint_check(s, av);
    const JBigInt* b = bigint_check(s, bv);
    if (bigint_is_zero(b)) {
        return JR_ERR_DIV_ZERO;
    }
    uint32_t* qm = NULL;
    uint32_t* rm = NULL;
    size_t qn = 0;
    size_t rn = 0;
    int32_t qsign = 0;
    int32_t rsign = 0;
    bigint_floor_divmod(a, b, &qm, &qn, &qsign, &rm, &rn, &rsign);
    JValue qv = bigint_make(s, qsign, qm, qn);
    free(qm);
    /* Keep the first result reachable while the second one is allocated
     * (a stress collection can run inside bigint_make). */
    size_t mark = j_root_mark(s);
    j_root_push(s, &qv);
    JValue rv = bigint_make(s, rsign, rm, rn);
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
    const JBigInt* base = bigint_check(s, basev);
    const JBigInt* exp = bigint_check(s, expv);

    /* 1. Negative exponent is rejected before anything else. */
    if (exp->sign) {
        return JR_ERR_BAD_VALUE;
    }
    /* 2. exp == 0: 1 for every base, including 0**0 and huge bases. */
    if (bigint_is_zero(exp)) {
        uint32_t one = 1;
        *out = bigint_make(s, 0, &one, 1);
        return JR_OK;
    }
    /* 3. base == 0 with exp >= 1. */
    if (bigint_is_zero(base)) {
        *out = bigint_zero(s);
        return JR_OK;
    }
    /* 4. |base| == 1. */
    if (base->nlimbs == 1 && base->limbs[0] == 1) {
        int32_t sign = (base->sign && (exp->limbs[0] & 1u) != 0) ? 1 : 0;
        uint32_t one = 1;
        *out = bigint_make(s, sign, &one, 1);
        return JR_OK;
    }
    /* 5./6. Frozen a-priori magnitude pre-check (no allocation yet). */
    size_t L = magnitude_bitlen(base->limbs, base->nlimbs); /* >= 2 */
    uint64_t max_exp = (uint64_t)(SIZE_MAX / L);
    if (magnitude_cmp_u64(exp->limbs, exp->nlimbs, max_exp) > 0) {
        return JR_ERR_RANGE;
    }
    uint64_t expval = magnitude_to_u64(exp->limbs, exp->nlimbs);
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
    uint32_t* bp = (uint32_t*)bigint_xmalloc(base->nlimbs * sizeof(uint32_t));
    memcpy(bp, base->limbs, base->nlimbs * sizeof(uint32_t));
    size_t bp_n = base->nlimbs;
    uint32_t* ev = (uint32_t*)bigint_xmalloc(exp->nlimbs * sizeof(uint32_t));
    memcpy(ev, exp->limbs, exp->nlimbs * sizeof(uint32_t));
    size_t ev_n = exp->nlimbs;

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

    int32_t sign = (base->sign && (exp->limbs[0] & 1u) != 0) ? 1 : 0;
    JValue result = bigint_make(s, sign, acc, acc_n);
    free(acc);
    *out = result;
    return JR_OK;
}

JResult j_bigint_shl(JState* s, JValue av, JValue nv, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    const JBigInt* a = bigint_check(s, av);
    const JBigInt* n = bigint_check(s, nv);
    if (n->sign) {
        return JR_ERR_BAD_VALUE;
    }
    if (bigint_is_zero(a)) {
        *out = bigint_zero(s);
        return JR_OK;
    }
    /* Any count needing more than one limb is >= 2^32, far past the
     * ceiling after division by 32. */
    if (n->nlimbs > 1) {
        return JR_ERR_RANGE;
    }
    size_t nval = (size_t)n->limbs[0];
    size_t word_shift = nval / 32;
    size_t bit_shift = nval % 32;
    /* est_limbs = nlimbs(a) + n/32 + 1; reject when it exceeds the cap. */
    if (word_shift >= J_BIGINT_MAX_LIMBS) {
        return JR_ERR_RANGE;
    }
    if (a->nlimbs > J_BIGINT_MAX_LIMBS - 1 - word_shift) {
        return JR_ERR_RANGE;
    }
    size_t out_n = a->nlimbs + word_shift + 1;
    uint32_t* mag = (uint32_t*)bigint_xcalloc(out_n, sizeof(uint32_t));
    if (bit_shift == 0) {
        memcpy(mag + word_shift, a->limbs, a->nlimbs * sizeof(uint32_t));
    } else {
        uint64_t carry = 0;
        for (size_t i = 0; i < a->nlimbs; ++i) {
            uint64_t cur = ((uint64_t)a->limbs[i] << bit_shift) | carry;
            mag[word_shift + i] = (uint32_t)cur;
            carry = cur >> 32;
        }
        mag[word_shift + a->nlimbs] = (uint32_t)carry;
    }
    JValue result = bigint_make(s, a->sign, mag, out_n);
    free(mag);
    *out = result;
    return JR_OK;
}

JResult j_bigint_shr(JState* s, JValue av, JValue nv, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    const JBigInt* a = bigint_check(s, av);
    const JBigInt* n = bigint_check(s, nv);
    if (n->sign) {
        return JR_ERR_BAD_VALUE;
    }
    if (bigint_is_zero(a)) {
        *out = bigint_zero(s);
        return JR_OK;
    }
    size_t abits = magnitude_bitlen(a->limbs, a->nlimbs);
    /* Shifting by at least the bit length collapses a non-zero value to
     * 0 (non-negative) or -1 (negative); never allocates a range failure. */
    if (magnitude_cmp_u64(n->limbs, n->nlimbs, (uint64_t)abits) >= 0) {
        if (!a->sign) {
            *out = bigint_zero(s);
            return JR_OK;
        }
        uint32_t one = 1;
        *out = bigint_make(s, 1, &one, 1);
        return JR_OK;
    }
    uint64_t nval = magnitude_to_u64(n->limbs, n->nlimbs);
    size_t word_shift = (size_t)(nval / 32);
    size_t bit_shift = (size_t)(nval % 32);
    size_t out_n = a->nlimbs - word_shift;
    uint32_t* mag = (uint32_t*)bigint_xcalloc(out_n + 1, sizeof(uint32_t));
    for (size_t i = 0; i < out_n; ++i) {
        uint64_t cur = (uint64_t)a->limbs[word_shift + i] >> bit_shift;
        if (bit_shift != 0 && word_shift + i + 1 < a->nlimbs) {
            cur |= (uint64_t)a->limbs[word_shift + i + 1] << (32 - bit_shift);
        }
        mag[i] = (uint32_t)cur;
    }
    if (a->sign) {
        /* Did the shift discard any non-zero bit?  Whole limbs below
         * word_shift and (when bit_shift != 0) the low bits of the first
         * kept limb all belong to the remainder. */
        bool nonzero_rem = false;
        for (size_t i = 0; i < word_shift; ++i) {
            if (a->limbs[i] != 0) {
                nonzero_rem = true;
                break;
            }
        }
        if (!nonzero_rem && bit_shift != 0) {
            uint32_t low_mask = ((uint32_t)1 << bit_shift) - 1u;
            if ((a->limbs[word_shift] & low_mask) != 0) {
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
    JValue result = bigint_make(s, a->sign, mag, out_n + 1);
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
 * result is negated back to sign-magnitude. */
static JValue bigint_bitop(JState* s, JValue av, JValue bv, int op) {
    const JBigInt* a = bigint_check(s, av);
    const JBigInt* b = bigint_check(s, bv);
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
        result = bigint_make(s, 1, z, n);
    } else {
        result = bigint_make(s, 0, z, n);
    }
    free(x);
    free(y);
    free(z);
    return result;
}

JValue j_bigint_and(JState* s, JValue a, JValue b) {
    return bigint_bitop(s, a, b, BIGINT_BIT_AND);
}

JValue j_bigint_or(JState* s, JValue a, JValue b) {
    return bigint_bitop(s, a, b, BIGINT_BIT_OR);
}

JValue j_bigint_xor(JState* s, JValue a, JValue b) {
    return bigint_bitop(s, a, b, BIGINT_BIT_XOR);
}

JValue j_bigint_inv(JState* s, JValue av) {
    const JBigInt* a = bigint_check(s, av);
    uint32_t one = 1;
    if (!a->sign) {
        /* inv(x) = -(x + 1) for x >= 0. */
        size_t n = 0;
        uint32_t* mag = magnitude_add(a->limbs, a->nlimbs, &one, 1, &n);
        JValue result = bigint_make(s, 1, mag, n);
        free(mag);
        return result;
    }
    /* inv(-m) = m - 1 for m >= 1. */
    size_t n = 0;
    uint32_t* mag = magnitude_sub(a->limbs, a->nlimbs, &one, 1, &n);
    JValue result = bigint_make(s, 0, mag, n);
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
    if (v->sign) {
        return mag <= ((uint64_t)1 << 63);
    }
    return mag <= (uint64_t)INT64_MAX;
}

bool j_bigint_fits_i64(JState* s, JValue v) {
    const JBigInt* a = bigint_check(s, v);
    return bigint_fits_i64_internal(a);
}

JResult j_bigint_to_i64(JState* s, JValue v, int64_t* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    const JBigInt* a = bigint_check(s, v);
    if (!bigint_fits_i64_internal(a)) {
        return JR_ERR_RANGE;
    }
    uint64_t mag = (uint64_t)a->limbs[0];
    if (a->nlimbs > 1) {
        mag |= (uint64_t)a->limbs[1] << 32;
    }
    if (!a->sign) {
        *out = (int64_t)mag;
    } else {
        /* Avoid signed overflow: -(mag - 1) - 1 covers INT64_MIN exactly. */
        *out = -(int64_t)(mag - 1) - 1;
    }
    return JR_OK;
}

/* ---- RN-I-A: BigInt -> double bridge ---- */

/* Number of significant bits of the magnitude (0 for zero). */
static unsigned bigint_bit_length(const JBigInt* a) {
    for (size_t i = a->nlimbs; i > 0; --i) {
        uint32_t limb = a->limbs[i - 1];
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

static bool bigint_bit_at(const JBigInt* a, size_t pos) {
    size_t wi = pos / 32;
    unsigned off = (unsigned)(pos % 32);
    if (wi >= a->nlimbs) return false;
    return ((a->limbs[wi] >> off) & 1u) != 0;
}

/* True when any magnitude bit strictly below `pos` is set. */
static bool bigint_any_below(const JBigInt* a, size_t pos) {
    size_t full = pos / 32;
    unsigned rem = (unsigned)(pos % 32);
    for (size_t i = 0; i < full && i < a->nlimbs; ++i) {
        if (a->limbs[i] != 0) return true;
    }
    if (rem > 0 && full < a->nlimbs) {
        uint32_t mask = ((uint32_t)1u << rem) - 1u;
        if ((a->limbs[full] & mask) != 0) return true;
    }
    return false;
}

/* 64-bit window (magnitude >> shift) & 0xFFFFFFFFFFFFFFFF. */
static uint64_t bigint_window64(const JBigInt* a, size_t shift) {
    size_t wi = shift / 32;
    unsigned off = (unsigned)(shift % 32);
    uint64_t lo = 0;
    if (wi < a->nlimbs) lo |= (uint64_t)a->limbs[wi];
    if (wi + 1 < a->nlimbs) lo |= (uint64_t)a->limbs[wi + 1] << 32;
    if (off == 0) return lo;
    uint64_t hi = 0;
    if (wi + 2 < a->nlimbs) hi |= (uint64_t)a->limbs[wi + 2];
    if (wi + 3 < a->nlimbs) hi |= (uint64_t)a->limbs[wi + 3] << 32;
    return (lo >> off) | (hi << (64 - off));
}

double j_bigint_to_double(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_BIGINT || v.as.ptr == NULL) abort();
    const JBigInt* a = (const JBigInt*)v.as.ptr;
    unsigned bits = bigint_bit_length(a);
    if (bits == 0) return 0.0;
    double magnitude;
    if (bits <= 53) {
        uint64_t m = 0;
        for (size_t i = a->nlimbs; i > 0; --i) {
            m = (m << 32) | (uint64_t)a->limbs[i - 1];
        }
        magnitude = (double)m;
    } else {
        size_t shift = (size_t)bits - 53;
        uint64_t w = bigint_window64(a, shift);
        uint64_t mant = w & ((UINT64_C(1) << 53) - 1);
        bool round_up =
            bigint_bit_at(a, shift - 1) &&
            (bigint_any_below(a, shift - 1) || (mant & 1u) != 0);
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
    return a->sign ? -magnitude : magnitude;
}
