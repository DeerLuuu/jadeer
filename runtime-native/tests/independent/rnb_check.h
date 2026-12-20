/* Shared helpers for RN-B independent verification tests.
 * Self-contained within tests/independent/; only public API plus the frozen
 * internal layouts (RN-B contract sections 2.1/3.1/4.1/5.1) are used. */
#ifndef RNB_CHECK_H
#define RNB_CHECK_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

#define CHECK(cond)                                                    \
    do {                                                               \
        int check_ok_ = !!(cond);                                      \
        if (!check_ok_) {                                              \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

static int g_checks = 0;
#define CHECK_C(cond) do { CHECK(cond); g_checks++; } while (0)

/* Reference FNV-1a 64 (RN-B contract 1.2): offset/prime below, per byte
 * h ^= b; h *= prime. */
#define FNV_OFFSET 0xcbf29ce484222325ULL
#define FNV_PRIME  0x100000001b3ULL

static uint64_t fnv1a(const unsigned char* bytes, size_t n) {
    uint64_t h = FNV_OFFSET;
    for (size_t i = 0; i < n; i++) {
        h ^= bytes[i];
        h *= FNV_PRIME;
    }
    return h;
}

/* Canonical byte encodings of hashable values (contract 1.2). */
static uint64_t ref_hash_null(void) {
    const unsigned char b = 0x00;
    return fnv1a(&b, 1);
}

static uint64_t ref_hash_bool(int v) {
    const unsigned char b = (unsigned char)(v ? 1 : 0);
    return fnv1a(&b, 1);
}

static uint64_t ref_hash_float(double f) {
    /* -0.0 normalizes to +0.0 before hashing. */
    double z = 0.0;
    if (f == z) f = z + z;                 /* +0.0 */
    unsigned char b[8];
    memcpy(b, &f, 8);                      /* x64: little-endian IEEE */
    return fnv1a(b, 8);
}

/* sign 0/1, then nlimbs little-endian 32-bit limbs. */
static uint64_t ref_hash_bigint(int sign, const uint32_t* limbs, size_t nlimbs) {
    unsigned char b[1 + 4 * 32];
    size_t n = 0;
    b[n++] = (unsigned char)sign;
    for (size_t i = 0; i < nlimbs; i++) {
        for (int k = 0; k < 4; k++) b[n++] = (unsigned char)(limbs[i] >> (8 * k));
    }
    return fnv1a(b, n);
}

/* 8-byte little-endian byte_len, then data bytes. */
static uint64_t ref_hash_string(const char* data, size_t byte_len) {
    unsigned char head[8];
    for (int k = 0; k < 8; k++) head[k] = (unsigned char)(byte_len >> (8 * k));
    uint64_t h = fnv1a(head, 8);
    for (size_t i = 0; i < byte_len; i++) {
        h ^= (unsigned char)data[i];
        h *= FNV_PRIME;
    }
    return h;
}

/* Convenience value makers used by several RN-B tests. */
static JValue rnb_str(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static JValue rnb_bigint(JState* s, const char* text) {
    JValue v;
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return v;
}

#endif /* RNB_CHECK_H */
