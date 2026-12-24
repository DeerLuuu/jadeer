#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* RN-B value equality and FNV-1a 64 hashing. */

#define FNV1A_64_OFFSET UINT64_C(0xcbf29ce484222325)
#define FNV1A_64_PRIME UINT64_C(0x100000001b3)

static uint64_t fnv1a_byte(uint64_t h, unsigned char byte) {
    h ^= (uint64_t)byte;
    h *= FNV1A_64_PRIME;
    return h;
}

/* Feed an unsigned 64-bit value as 8 little-endian bytes. */
static uint64_t fnv1a_u64_le(uint64_t h, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        h = fnv1a_byte(h, (unsigned char)(value & UINT64_C(0xFF)));
        value >>= 8;
    }
    return h;
}

/* RN-B value equality is the tag-sensitive key/identity channel: cross-tag
 * pairs are always unequal so it stays consistent with j_value_hash and the
 * oracle's key_eq -- with exactly one frozen exception: the language type
 * int has two representations (JV_INT immediate and JV_BIGINT), and they
 * are the same key/value in every respect.  Language equality (`==` on
 * containers, Array/Tuple membership) uses j_lang_value_eq in lang_ops.c,
 * which additionally compares int/FLOAT across tags numerically.  Do not
 * add further numeric coercion here without also reworking j_value_hash
 * (the oracle keys stay tag-sensitive beyond the int-family rule). */
bool j_value_equal(JState* s, JValue a, JValue b) {
    if (s == NULL) {
        abort();
    }
    if (a.tag != b.tag) {
        /* The two int representations are one language type: compare by
         * numeric value.  Every other cross-tag pair stays unequal. */
        if ((a.tag == JV_INT && b.tag == JV_BIGINT) ||
            (a.tag == JV_BIGINT && b.tag == JV_INT)) {
            return j_bigint_cmp(s, a, b) == 0;
        }
        return false;
    }

    switch (a.tag) {
    case JV_NULL:
        return true;
    case JV_BOOL:
        return a.as.b == b.as.b;
    case JV_FLOAT:
        return a.as.f == b.as.f;
    case JV_INT:
        return a.as.i == b.as.i;
    case JV_BIGINT: {
        if (a.as.ptr == b.as.ptr) {
            return true;
        }
        if (a.as.ptr == NULL || b.as.ptr == NULL) {
            return false;
        }
        const JBigInt* x = (const JBigInt*)a.as.ptr;
        const JBigInt* y = (const JBigInt*)b.as.ptr;
        if (x->sign != y->sign || x->nlimbs != y->nlimbs) {
            return false;
        }
        return x->nlimbs == 0 ||
               memcmp(x->limbs, y->limbs, x->nlimbs * sizeof(uint32_t)) == 0;
    }
    case JV_STRING: {
        if (a.as.ptr == b.as.ptr) {
            return true;
        }
        if (a.as.ptr == NULL || b.as.ptr == NULL) {
            return false;
        }
        const JString* x = (const JString*)a.as.ptr;
        const JString* y = (const JString*)b.as.ptr;
        if (x->byte_len != y->byte_len) {
            return false;
        }
        return x->byte_len == 0 || memcmp(x->data, y->data, x->byte_len) == 0;
    }
    case JV_RANGE: {
        /* t4: Range is an immutable value with structural equality:
         * start/stop/step all equal (integers compare across the JV_INT /
         * JV_BIGINT representations).  Different object identities with the
         * same three components are equal; a Range is never equal to any
         * other tag (the a.tag != b.tag prelude above already returned). */
        if (a.as.ptr == b.as.ptr) {
            return true;
        }
        if (a.as.ptr == NULL || b.as.ptr == NULL) {
            return false;
        }
        const JRange* x = (const JRange*)a.as.ptr;
        const JRange* y = (const JRange*)b.as.ptr;
        return j_value_equal(s, x->start, y->start) &&
               j_value_equal(s, x->stop, y->stop) &&
               j_value_equal(s, x->step, y->step);
    }
    case JV_ARRAY:
    case JV_TUPLE:
    case JV_DICT:
    case JV_SET:
    case JV_OBJECT:
    case JV_FUNCTION:
    case JV_CALLABLE:
    case JV_TASK:
    case JV_BYTECODE_FN:
        return a.as.ptr == b.as.ptr;
    default:
        return false;
    }
}

bool j_value_hash(JState* s, JValue v, uint64_t* out) {
    if (s == NULL || out == NULL) {
        abort();
    }

    uint64_t h = FNV1A_64_OFFSET;
    switch (v.tag) {
    case JV_NULL:
        h = fnv1a_byte(h, 0x00u);
        break;
    case JV_BOOL:
        h = fnv1a_byte(h, v.as.b ? 0x01u : 0x00u);
        break;
    case JV_FLOAT: {
        double d = v.as.f;
        if (d != d) {
            return false; /* NaN is not hashable */
        }
        uint64_t bits;
        if (d == 0.0) {
            /* Normalize -0.0 to +0.0 so equal values hash equally. */
            bits = 0;
        } else {
            memcpy(&bits, &d, sizeof bits);
        }
        h = fnv1a_u64_le(h, bits);
        break;
    }
    case JV_INT: {
        /* Same frozen formula as the canonical BigInt of the same value:
         * FNV-1a over the sign byte, then every 32-bit magnitude limb in
         * little-endian byte order.  The canonical form of an int64 value
         * has at most two limbs; they are built on the stack. */
        int64_t x = v.as.i;
        int32_t sign = (x < 0) ? 1 : 0;
        uint64_t mag = j_int_i64_magnitude(x);
        uint32_t limbs[2];
        limbs[0] = (uint32_t)mag;
        limbs[1] = (uint32_t)(mag >> 32);
        size_t nl = limbs[1] ? 2 : 1;
        h = fnv1a_byte(h, (unsigned char)sign);
        for (size_t i = 0; i < nl; ++i) {
            h = fnv1a_byte(h, (unsigned char)(limbs[i] & 0xFFu));
            h = fnv1a_byte(h, (unsigned char)((limbs[i] >> 8) & 0xFFu));
            h = fnv1a_byte(h, (unsigned char)((limbs[i] >> 16) & 0xFFu));
            h = fnv1a_byte(h, (unsigned char)((limbs[i] >> 24) & 0xFFu));
        }
        break;
    }
    case JV_BIGINT: {
        const JBigInt* b = (const JBigInt*)v.as.ptr;
        if (b == NULL) {
            return false;
        }
        h = fnv1a_byte(h, (unsigned char)(b->sign ? 1 : 0));
        for (size_t i = 0; i < b->nlimbs; ++i) {
            uint32_t limb = b->limbs[i];
            h = fnv1a_byte(h, (unsigned char)(limb & 0xFFu));
            h = fnv1a_byte(h, (unsigned char)((limb >> 8) & 0xFFu));
            h = fnv1a_byte(h, (unsigned char)((limb >> 16) & 0xFFu));
            h = fnv1a_byte(h, (unsigned char)((limb >> 24) & 0xFFu));
        }
        break;
    }
    case JV_STRING: {
        const JString* str = (const JString*)v.as.ptr;
        if (str == NULL) {
            return false;
        }
        h = fnv1a_u64_le(h, (uint64_t)str->byte_len);
        for (size_t i = 0; i < str->byte_len; ++i) {
            h = fnv1a_byte(h, (unsigned char)str->data[i]);
        }
        break;
    }
    /* NaNs were handled above; containers and the remaining tags are not
     * hashable (JV_INT now hashes via its BigInt-equal formula above).
     * *out is only written on success. */
    case JV_RANGE:
        /* t4: Range is unhashable (compile-time UnhashableDictionaryKey /
         * UnhashableSetElement; a dynamic/erased path gets the normal
         * unhashable error, never a crash). */
        return false;
    default:
        return false;
    }

    *out = h;
    return true;
}
