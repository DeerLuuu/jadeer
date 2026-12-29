#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* JString: immutable UTF-8 byte string with an explicit length. */

static JString* string_check(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_STRING || v.as.ptr == NULL) {
        abort();
    }
    return (JString*)v.as.ptr;
}

/* VM v3: cached frozen RN-B string hash.  Formula is exactly the old
 * j_value_hash JV_STRING branch: FNV-1a 64 over the little-endian u64
 * byte_len followed by the raw bytes.  Never allocates, never triggers GC. */
uint64_t j_string_hash(JState* s, JValue v) {
    const uint64_t offset = UINT64_C(0xcbf29ce484222325);
    const uint64_t prime = UINT64_C(0x100000001b3);
    JString* str = string_check(s, v);
    if (str->hash_valid) {
        return str->hash;
    }
    {
        uint64_t h = offset;
        uint64_t n = (uint64_t)str->byte_len;
        for (int i = 0; i < 8; ++i) {
            h ^= (uint64_t)(unsigned char)(n & UINT64_C(0xFF));
            h *= prime;
            n >>= 8;
        }
        for (size_t i = 0; i < str->byte_len; ++i) {
            h ^= (uint64_t)(unsigned char)str->data[i];
            h *= prime;
        }
        str->hash = h;
        str->hash_valid = true;
        return h;
    }
}

/* UTF-8 scalar width from its lead byte. JString guarantees valid RFC 3629
 * UTF-8, so callers only use this on bytes of a validated JString. */
static size_t utf8_seq_len(unsigned char lead) {
    if (lead < 0x80u) return 1u;
    if (lead < 0xE0u) return 2u;
    if (lead < 0xF0u) return 3u;
    return 4u;
}

static bool utf8_is_continuation(unsigned char c) {
    return (c & 0xC0u) == 0x80u;
}

/* Strict RFC 3629 UTF-8 validation (no overlong forms, no surrogates, no
 * code points above U+10FFFF, no truncated or stray continuation bytes). */
static bool utf8_is_valid(const char* bytes, size_t len) {
    const unsigned char* p = (const unsigned char*)bytes;
    size_t i = 0;
    while (i < len) {
        unsigned char c = p[i];
        if (c <= 0x7Fu) {
            ++i;
            continue;
        }
        if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1 >= len || !utf8_is_continuation(p[i + 1])) {
                return false;
            }
            i += 2;
            continue;
        }
        if (c == 0xE0u) {
            if (i + 2 >= len || p[i + 1] < 0xA0u || p[i + 1] > 0xBFu ||
                !utf8_is_continuation(p[i + 2])) {
                return false;
            }
            i += 3;
            continue;
        }
        if ((c >= 0xE1u && c <= 0xECu) || c == 0xEEu || c == 0xEFu) {
            if (i + 2 >= len || !utf8_is_continuation(p[i + 1]) ||
                !utf8_is_continuation(p[i + 2])) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c == 0xEDu) {
            /* ED A0..BF would encode the surrogate range U+D800..U+DFFF. */
            if (i + 2 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x9Fu ||
                !utf8_is_continuation(p[i + 2])) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c == 0xF0u) {
            if (i + 3 >= len || p[i + 1] < 0x90u || p[i + 1] > 0xBFu ||
                !utf8_is_continuation(p[i + 2]) ||
                !utf8_is_continuation(p[i + 3])) {
                return false;
            }
            i += 4;
            continue;
        }
        if (c >= 0xF1u && c <= 0xF3u) {
            if (i + 3 >= len || !utf8_is_continuation(p[i + 1]) ||
                !utf8_is_continuation(p[i + 2]) ||
                !utf8_is_continuation(p[i + 3])) {
                return false;
            }
            i += 4;
            continue;
        }
        if (c == 0xF4u) {
            /* F4 90..BF would encode code points above U+10FFFF. */
            if (i + 3 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x8Fu ||
                !utf8_is_continuation(p[i + 2]) ||
                !utf8_is_continuation(p[i + 3])) {
                return false;
            }
            i += 4;
            continue;
        }
        /* 0x80..0xBF stray continuation, 0xC0/0xC1 overlong lead, 0xF5..0xFF. */
        return false;
    }
    return true;
}

JResult j_string_new(JState* s, const char* bytes, size_t len, JValue* out) {
    if (s == NULL || out == NULL) {
        abort();
    }
    if (len > 0) {
        if (bytes == NULL) {
            abort();
        }
        if (!utf8_is_valid(bytes, len)) {
            return JR_ERR_INVALID_UTF8;
        }
    }
    if (len == SIZE_MAX) {
        j_rt_oom();
    }

    /* Allocate and copy before creating the GC object; the caller's buffer is
     * never retained. One extra byte holds a trailing NUL for convenience. */
    char* data = (char*)malloc(len + 1);
    if (data == NULL) {
        j_rt_oom();
    }
    if (len > 0) {
        memcpy(data, bytes, len);
    }
    data[len] = '\0';

    JString* str = (JString*)gc_alloc_object(s, OBJ_STRING, sizeof(JString));
    str->byte_len = len;
    str->data = data;
    str->cp_count = J_STRING_CP_UNKNOWN;
    str->cp_offsets = NULL;
    str->hash = 0;
    str->hash_valid = false;
    /* Byte accounting (contract section 4.3 / appendix B): len + 1. */
    j_gc_account(s, len + 1);

    JValue v;
    v.tag = JV_STRING;
    v.as.ptr = str;
    *out = v;
    return JR_OK;
}

size_t j_string_len(JState* s, JValue v) {
    return string_check(s, v)->byte_len;
}

size_t j_string_codepoint_count(JState* s, JValue v) {
    JString* str = string_check(s, v);
    if (str->cp_count != J_STRING_CP_UNKNOWN) {
        return str->cp_count;
    }
    size_t count = 0;
    for (size_t i = 0; i < str->byte_len; ++i) {
        unsigned char c = (unsigned char)str->data[i];
        if ((c & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    str->cp_count = count;
    return count;
}

const uint32_t* j_string_scalar_offsets(JState* s, JValue v, size_t* out_count) {
    JString* str = string_check(s, v);
    if (out_count != NULL) {
        *out_count = j_string_codepoint_count(s, v);
    }
    if (str->byte_len > (size_t)UINT32_MAX) {
        /* Unrepresentable table; the caller keeps its linear-scan fallback. */
        return NULL;
    }
    if (str->cp_offsets == NULL) {
        size_t count = str->cp_count;
        /* count+1 entries; a JString cannot be large enough to overflow this
         * in practice, but keep the multiplication guarded. */
        if (count > SIZE_MAX / sizeof(uint32_t) - 1) {
            j_rt_oom();
        }
        uint32_t* offsets = (uint32_t*)malloc((count + 1) * sizeof(uint32_t));
        if (offsets == NULL) {
            j_rt_oom();
        }
        j_gc_account(s, (count + 1) * sizeof(uint32_t));
        size_t off = 0;
        size_t i = 0;
        while (off < str->byte_len) {
            offsets[i++] = (uint32_t)off;
            off += utf8_seq_len((unsigned char)str->data[off]);
        }
        offsets[count] = (uint32_t)str->byte_len;
        str->cp_offsets = offsets;
    }
    return str->cp_offsets;
}

const char* j_string_data(JState* s, JValue v) {
    return string_check(s, v)->data;
}

bool j_string_equal(JState* s, JValue av, JValue bv) {
    const JString* a = string_check(s, av);
    const JString* b = string_check(s, bv);
    if (a == b) {
        return true;
    }
    if (a->byte_len != b->byte_len) {
        return false;
    }
    if (a->byte_len == 0) {
        return true;
    }
    return memcmp(a->data, b->data, a->byte_len) == 0;
}

int j_string_cmp(JState* s, JValue av, JValue bv) {
    const JString* a = string_check(s, av);
    const JString* b = string_check(s, bv);
    size_t common = a->byte_len < b->byte_len ? a->byte_len : b->byte_len;
    if (common > 0) {
        int c = memcmp(a->data, b->data, common);
        if (c != 0) {
            return c < 0 ? -1 : 1;
        }
    }
    if (a->byte_len < b->byte_len) {
        return -1;
    }
    if (a->byte_len > b->byte_len) {
        return 1;
    }
    return 0;
}

JValue j_string_concat(JState* s, JValue av, JValue bv) {
    const JString* a = string_check(s, av);
    const JString* b = string_check(s, bv);

    /* Reject lengths that could overflow the addition or the +1 for NUL. */
    if (a->byte_len > SIZE_MAX / 2) {
        abort();
    }
    if (b->byte_len > SIZE_MAX / 2 - a->byte_len) {
        abort();
    }
    size_t total = a->byte_len + b->byte_len;

    char* data = (char*)malloc(total + 1);
    if (data == NULL) {
        j_rt_oom();
    }
    if (a->byte_len > 0) {
        memcpy(data, a->data, a->byte_len);
    }
    if (b->byte_len > 0) {
        memcpy(data + a->byte_len, b->data, b->byte_len);
    }
    data[total] = '\0';

    JString* str = (JString*)gc_alloc_object(s, OBJ_STRING, sizeof(JString));
    str->byte_len = total;
    str->data = data;
    str->cp_count = J_STRING_CP_UNKNOWN;
    str->cp_offsets = NULL;
    str->hash = 0;
    str->hash_valid = false;
    /* Byte accounting (contract section 4.3 / appendix B): total + 1. */
    j_gc_account(s, total + 1);

    JValue v;
    v.tag = JV_STRING;
    v.as.ptr = str;
    return v;
}
