/* extension.c — Jadeer generic Native Extension ABI v1: manifest discovery,
 * validation, dynamic loading, registry, binding and dispatch.
 *
 * Product-agnostic by construction: this file knows only manifests, the
 * JExt* ABI from include/jadeer_ext.h and canonical "module.function" names.
 * It contains no product-specific identifiers, libraries or special cases.
 *
 * Lifecycle (generic Native Extension ABI v1 contract, sections 4/5/7):
 *   j_ext_discover     read + validate every manifest under the roots
 *   j_ext_load_all     discover, then per manifest:
 *                        LoadLibraryExW -> GetProcAddress("jadeer_extension_v1")
 *                        -> descriptor validation -> init()
 *                      every failure is a per-extension soft failure
 *   j_bc_load          binds canonical names through j_ext_function_exists /
 *                      j_ext_bind_function; missing ones become
 *                      JR_ERR_MISSING_EXTENSION (records diagnostics)
 *   dispatch           a JV_FUNCTION thunk converts JValue <-> JExtValue,
 *                      validates arguments/returns and maps JExtStatus to
 *                      the frozen Host* exception classes
 *   j_rt_free          j_ext_state_release calls shutdown() exactly once per
 *                      successfully initialised extension (no FreeLibrary).
 */
#include "runtime_internal.h"
#include "jadeer_ext.h"
#include "host_builtins.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

/* ======================================================================== */
/* small utilities                                                           */
/* ======================================================================== */

static void ext_oom(void) {
    abort();
}

static void* ext_malloc(size_t n) {
    void* p = malloc(n == 0 ? 1u : n);
    if (p == NULL) ext_oom();
    return p;
}

static void* ext_calloc(size_t n, size_t size) {
    void* p = calloc(n == 0 ? 1u : n, size == 0 ? 1u : size);
    if (p == NULL) ext_oom();
    return p;
}

static char* ext_strndup(const char* s, size_t n) {
    char* out = (char*)ext_malloc(n + 1u);
    if (n > 0) memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

static char* ext_strdup(const char* s) {
    return ext_strndup(s == NULL ? "" : s, s == NULL ? 0 : strlen(s));
}

static bool ext_bytes_equal(const char* a, size_t alen, const char* b) {
    size_t blen;
    if (a == NULL || b == NULL) return false;
    blen = strlen(b);
    return alen == blen && (alen == 0 || memcmp(a, b, alen) == 0);
}

/* growable byte buffer */
typedef struct ExtBuf {
    char* data;
    size_t len;
    size_t cap;
} ExtBuf;

static void xb_init(ExtBuf* b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void xb_free(ExtBuf* b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void xb_reserve(ExtBuf* b, size_t extra) {
    size_t need = b->len + extra + 1u;
    if (need <= b->cap) return;
    {
        size_t cap = b->cap == 0 ? 64u : b->cap;
        while (cap < need) {
            if (cap > ((size_t)-1) / 2u) ext_oom();
            cap *= 2u;
        }
        b->data = (char*)realloc(b->data, cap);
        if (b->data == NULL) ext_oom();
        b->cap = cap;
    }
}

static void xb_append(ExtBuf* b, const char* s, size_t n) {
    if (n == 0) return;
    xb_reserve(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void xb_puts(ExtBuf* b, const char* s) {
    if (s != NULL) xb_append(b, s, strlen(s));
}

static void xb_putc(ExtBuf* b, char c) {
    xb_append(b, &c, 1u);
}

static void xb_appendf(ExtBuf* b, const char* fmt, ...) {
    va_list ap;
    va_list ap2;
    int n;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        xb_reserve(b, (size_t)n);
        (void)vsnprintf(b->data + b->len, (size_t)n + 1u, fmt, ap2);
        b->len += (size_t)n;
    }
    va_end(ap2);
}

/* UTF-8 validation (strict: no overlongs, no surrogates, <= U+10FFFF). */
static bool ext_utf8_valid(const char* s, size_t n) {
    const unsigned char* p = (const unsigned char*)s;
    size_t i = 0;
    while (i < n) {
        unsigned char c = p[i];
        if (c <= 0x7Fu) {
            i += 1u;
            continue;
        }
        if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1u >= n || (p[i + 1u] & 0xC0u) != 0x80u) return false;
            i += 2u;
            continue;
        }
        if (c == 0xE0u) {
            if (i + 2u >= n || p[i + 1u] < 0xA0u || p[i + 1u] > 0xBFu ||
                (p[i + 2u] & 0xC0u) != 0x80u)
                return false;
            i += 3u;
            continue;
        }
        if ((c >= 0xE1u && c <= 0xECu) || c == 0xEEu || c == 0xEFu) {
            if (i + 2u >= n || (p[i + 1u] & 0xC0u) != 0x80u ||
                (p[i + 2u] & 0xC0u) != 0x80u)
                return false;
            i += 3u;
            continue;
        }
        if (c == 0xEDu) {
            if (i + 2u >= n || p[i + 1u] < 0x80u || p[i + 1u] > 0x9Fu ||
                (p[i + 2u] & 0xC0u) != 0x80u)
                return false;
            i += 3u;
            continue;
        }
        if (c == 0xF0u) {
            if (i + 3u >= n || p[i + 1u] < 0x90u || p[i + 1u] > 0xBFu ||
                (p[i + 2u] & 0xC0u) != 0x80u || (p[i + 3u] & 0xC0u) != 0x80u)
                return false;
            i += 4u;
            continue;
        }
        if (c >= 0xF1u && c <= 0xF3u) {
            if (i + 3u >= n || (p[i + 1u] & 0xC0u) != 0x80u ||
                (p[i + 2u] & 0xC0u) != 0x80u || (p[i + 3u] & 0xC0u) != 0x80u)
                return false;
            i += 4u;
            continue;
        }
        if (c == 0xF4u) {
            if (i + 3u >= n || p[i + 1u] < 0x80u || p[i + 1u] > 0x8Fu ||
                (p[i + 2u] & 0xC0u) != 0x80u || (p[i + 3u] & 0xC0u) != 0x80u)
                return false;
            i += 4u;
            continue;
        }
        return false;
    }
    return true;
}

/* Append at most `cap` bytes of `s` as a readable single-line reason, always
 * NUL-terminated.  Non-printable bytes become '?'. */
static void ext_copy_reason(char* dst, size_t cap, const char* s) {
    size_t i = 0;
    if (cap == 0) return;
    if (s != NULL) {
        while (s[i] != '\0' && i + 1u < cap) {
            unsigned char c = (unsigned char)s[i];
            dst[i] = (c >= 0x20u && c != 0x7Fu) ? (char)c : '?';
            i += 1u;
        }
    }
    dst[i] = '\0';
}

/* ======================================================================== */
/* minimal strict JSON parser (manifests only)                               */
/* ======================================================================== */

typedef enum ExtJxKind {
    EJX_NULL = 0,
    EJX_BOOL,
    EJX_NUM,
    EJX_STR,
    EJX_ARR,
    EJX_OBJ
} ExtJxKind;

typedef struct ExtJxVal {
    ExtJxKind kind;
    bool boolean;
    bool is_int;          /* number token without fraction/exponent */
    char* text;           /* STR: decoded bytes; NUM: literal text */
    size_t text_len;
    struct ExtJxVal** items; /* ARR */
    char** keys;             /* OBJ */
    struct ExtJxVal** vals;  /* OBJ */
    size_t count;
} ExtJxVal;

typedef struct ExtJx {
    const char* s;
    size_t n;
    size_t pos;
    int depth;
    char err[160];
} ExtJx;

static void jx_fail(ExtJx* p, const char* what) {
    if (p->err[0] == '\0') {
        snprintf(p->err, sizeof(p->err), "%s at byte %lu", what,
                 (unsigned long)p->pos);
    }
}

static ExtJxVal* jx_new(ExtJxKind kind) {
    ExtJxVal* v = (ExtJxVal*)ext_calloc(1u, sizeof(ExtJxVal));
    v->kind = kind;
    return v;
}

static void jx_free(ExtJxVal* v) {
    size_t i;
    if (v == NULL) return;
    for (i = 0; i < v->count; ++i) {
        if (v->kind == EJX_ARR) jx_free(v->items[i]);
        if (v->kind == EJX_OBJ) {
            free(v->keys[i]);
            jx_free(v->vals[i]);
        }
    }
    free(v->items);
    free(v->keys);
    free(v->vals);
    free(v->text);
    free(v);
}

static void jx_ws(ExtJx* p) {
    while (p->pos < p->n) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            p->pos += 1u;
        } else {
            break;
        }
    }
}

static bool jx_hex4(ExtJx* p, unsigned* out) {
    unsigned v = 0;
    size_t i;
    if (p->n - p->pos < 4u) return false;
    for (i = 0; i < 4u; ++i) {
        char c = p->s[p->pos + i];
        unsigned d;
        if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
        else return false;
        v = v * 16u + d;
    }
    p->pos += 4u;
    *out = v;
    return true;
}

/* Append one code point as UTF-8. */
static void xb_cp(ExtBuf* b, unsigned cp) {
    if (cp < 0x80u) {
        xb_putc(b, (char)cp);
    } else if (cp < 0x800u) {
        xb_putc(b, (char)(0xC0u | (cp >> 6)));
        xb_putc(b, (char)(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        xb_putc(b, (char)(0xE0u | (cp >> 12)));
        xb_putc(b, (char)(0x80u | ((cp >> 6) & 0x3Fu)));
        xb_putc(b, (char)(0x80u | (cp & 0x3Fu)));
    } else {
        xb_putc(b, (char)(0xF0u | (cp >> 18)));
        xb_putc(b, (char)(0x80u | ((cp >> 12) & 0x3Fu)));
        xb_putc(b, (char)(0x80u | ((cp >> 6) & 0x3Fu)));
        xb_putc(b, (char)(0x80u | (cp & 0x3Fu)));
    }
}

/* Parse a JSON string starting at the opening quote.  Returns malloc'd
 * decoded bytes, *out_len set; NULL on error. */
static char* jx_string(ExtJx* p, size_t* out_len) {
    ExtBuf b;
    if (p->pos >= p->n || p->s[p->pos] != '"') {
        jx_fail(p, "expected string");
        return NULL;
    }
    p->pos += 1u;
    xb_init(&b);
    xb_reserve(&b, 1u);
    b.data[0] = '\0';
    for (;;) {
        unsigned char c;
        if (p->pos >= p->n) {
            jx_fail(p, "unterminated string");
            xb_free(&b);
            return NULL;
        }
        c = (unsigned char)p->s[p->pos];
        if (c == '"') {
            p->pos += 1u;
            break;
        }
        if (c < 0x20u) {
            jx_fail(p, "raw control character in string");
            xb_free(&b);
            return NULL;
        }
        if (c == '\\') {
            p->pos += 1u;
            if (p->pos >= p->n) {
                jx_fail(p, "unterminated escape");
                xb_free(&b);
                return NULL;
            }
            c = (unsigned char)p->s[p->pos++];
            switch (c) {
            case '"': xb_putc(&b, '"'); break;
            case '\\': xb_putc(&b, '\\'); break;
            case '/': xb_putc(&b, '/'); break;
            case 'b': xb_putc(&b, '\b'); break;
            case 'f': xb_putc(&b, '\f'); break;
            case 'n': xb_putc(&b, '\n'); break;
            case 'r': xb_putc(&b, '\r'); break;
            case 't': xb_putc(&b, '\t'); break;
            case 'u': {
                unsigned cp;
                if (!jx_hex4(p, &cp)) {
                    jx_fail(p, "bad \\u escape");
                    xb_free(&b);
                    return NULL;
                }
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    unsigned lo;
                    if (p->n - p->pos < 2u || p->s[p->pos] != '\\' ||
                        p->s[p->pos + 1u] != 'u') {
                        jx_fail(p, "lone high surrogate");
                        xb_free(&b);
                        return NULL;
                    }
                    p->pos += 2u;
                    if (!jx_hex4(p, &lo) || lo < 0xDC00u || lo > 0xDFFFu) {
                        jx_fail(p, "bad low surrogate");
                        xb_free(&b);
                        return NULL;
                    }
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    jx_fail(p, "lone low surrogate");
                    xb_free(&b);
                    return NULL;
                }
                xb_cp(&b, cp);
                break;
            }
            default:
                jx_fail(p, "invalid escape");
                xb_free(&b);
                return NULL;
            }
            continue;
        }
        xb_putc(&b, (char)c);
        p->pos += 1u;
    }
    *out_len = b.len;
    return b.data;
}

static ExtJxVal* jx_value(ExtJx* p);

static ExtJxVal* jx_number(ExtJx* p) {
    size_t start = p->pos;
    size_t digits = 0;
    bool is_int = true;
    ExtJxVal* v;
    if (p->pos < p->n && p->s[p->pos] == '-') p->pos += 1u;
    if (p->pos >= p->n) {
        jx_fail(p, "bad number");
        return NULL;
    }
    if (p->s[p->pos] == '0') {
        p->pos += 1u;
        digits = 1u;
    } else if (p->s[p->pos] >= '1' && p->s[p->pos] <= '9') {
        while (p->pos < p->n && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') {
            p->pos += 1u;
            digits += 1u;
        }
    } else {
        jx_fail(p, "bad number");
        return NULL;
    }
    if (p->pos < p->n && p->s[p->pos] == '.') {
        size_t frac = 0;
        is_int = false;
        p->pos += 1u;
        while (p->pos < p->n && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') {
            p->pos += 1u;
            frac += 1u;
        }
        if (frac == 0) {
            jx_fail(p, "bad fraction");
            return NULL;
        }
    }
    if (p->pos < p->n && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
        size_t expd = 0;
        is_int = false;
        p->pos += 1u;
        if (p->pos < p->n && (p->s[p->pos] == '+' || p->s[p->pos] == '-'))
            p->pos += 1u;
        while (p->pos < p->n && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') {
            p->pos += 1u;
            expd += 1u;
        }
        if (expd == 0) {
            jx_fail(p, "bad exponent");
            return NULL;
        }
    }
    (void)digits;
    v = jx_new(EJX_NUM);
    v->is_int = is_int;
    v->text_len = p->pos - start;
    v->text = ext_strndup(p->s + start, v->text_len);
    return v;
}

static void jx_add_item(ExtJx* p, ExtJxVal* container, char* key, ExtJxVal* val) {
    size_t n = container->count;
    if (container->kind == EJX_ARR) {
        if ((n & (n + 1u)) == 0u) { /* n == 0,1,3,7,... grow */
            size_t cap = n == 0 ? 4u : (n + 1u) * 2u;
            container->items = (ExtJxVal**)realloc(
                container->items, cap * sizeof(ExtJxVal*));
            if (container->items == NULL) ext_oom();
        }
        container->items[n] = val;
    } else {
        if ((n & (n + 1u)) == 0u) {
            size_t cap = n == 0 ? 4u : (n + 1u) * 2u;
            container->keys =
                (char**)realloc(container->keys, cap * sizeof(char*));
            container->vals = (ExtJxVal**)realloc(
                container->vals, cap * sizeof(ExtJxVal*));
            if (container->keys == NULL || container->vals == NULL) ext_oom();
        }
        container->keys[n] = key;
        container->vals[n] = val;
    }
    (void)p;
    container->count = n + 1u;
}

static ExtJxVal* jx_value(ExtJx* p) {
    char c;
    jx_ws(p);
    if (p->pos >= p->n) {
        jx_fail(p, "unexpected end of input");
        return NULL;
    }
    c = p->s[p->pos];
    if (c == '{') {
        ExtJxVal* v = jx_new(EJX_OBJ);
        if (++p->depth > 32) {
            jx_fail(p, "nesting too deep");
            jx_free(v);
            return NULL;
        }
        p->pos += 1u;
        jx_ws(p);
        if (p->pos < p->n && p->s[p->pos] == '}') {
            p->pos += 1u;
            p->depth -= 1;
            return v;
        }
        for (;;) {
            char* key;
            size_t klen = 0;
            ExtJxVal* val;
            size_t i;
            jx_ws(p);
            key = jx_string(p, &klen);
            if (key == NULL) {
                jx_free(v);
                return NULL;
            }
            /* reject duplicate keys (deterministic manifests) */
            for (i = 0; i < v->count; ++i) {
                if (strlen(v->keys[i]) == klen &&
                    memcmp(v->keys[i], key, klen) == 0) {
                    free(key);
                    jx_fail(p, "duplicate object key");
                    jx_free(v);
                    return NULL;
                }
            }
            jx_ws(p);
            if (p->pos >= p->n || p->s[p->pos] != ':') {
                free(key);
                jx_fail(p, "expected ':'");
                jx_free(v);
                return NULL;
            }
            p->pos += 1u;
            val = jx_value(p);
            if (val == NULL) {
                free(key);
                jx_free(v);
                return NULL;
            }
            jx_add_item(p, v, key, val);
            jx_ws(p);
            if (p->pos < p->n && p->s[p->pos] == ',') {
                p->pos += 1u;
                continue;
            }
            if (p->pos < p->n && p->s[p->pos] == '}') {
                p->pos += 1u;
                break;
            }
            jx_fail(p, "expected ',' or '}'");
            jx_free(v);
            return NULL;
        }
        p->depth -= 1;
        return v;
    }
    if (c == '[') {
        ExtJxVal* v = jx_new(EJX_ARR);
        if (++p->depth > 32) {
            jx_fail(p, "nesting too deep");
            jx_free(v);
            return NULL;
        }
        p->pos += 1u;
        jx_ws(p);
        if (p->pos < p->n && p->s[p->pos] == ']') {
            p->pos += 1u;
            p->depth -= 1;
            return v;
        }
        for (;;) {
            ExtJxVal* item = jx_value(p);
            if (item == NULL) {
                jx_free(v);
                return NULL;
            }
            jx_add_item(p, v, NULL, item);
            jx_ws(p);
            if (p->pos < p->n && p->s[p->pos] == ',') {
                p->pos += 1u;
                continue;
            }
            if (p->pos < p->n && p->s[p->pos] == ']') {
                p->pos += 1u;
                break;
            }
            jx_fail(p, "expected ',' or ']'");
            jx_free(v);
            return NULL;
        }
        p->depth -= 1;
        return v;
    }
    if (c == '"') {
        ExtJxVal* v = jx_new(EJX_STR);
        v->text = jx_string(p, &v->text_len);
        if (v->text == NULL) {
            jx_free(v);
            return NULL;
        }
        return v;
    }
    if (c == '-' || (c >= '0' && c <= '9')) return jx_number(p);
    if (p->n - p->pos >= 4u && memcmp(p->s + p->pos, "true", 4u) == 0) {
        ExtJxVal* v = jx_new(EJX_BOOL);
        v->boolean = true;
        p->pos += 4u;
        return v;
    }
    if (p->n - p->pos >= 5u && memcmp(p->s + p->pos, "false", 5u) == 0) {
        ExtJxVal* v = jx_new(EJX_BOOL);
        v->boolean = false;
        p->pos += 5u;
        return v;
    }
    if (p->n - p->pos >= 4u && memcmp(p->s + p->pos, "null", 4u) == 0) {
        ExtJxVal* v = jx_new(EJX_NULL);
        p->pos += 4u;
        return v;
    }
    jx_fail(p, "unexpected token");
    return NULL;
}

/* Parse one whole JSON document.  Returns NULL and fills err on failure. */
static ExtJxVal* ext_json_parse(const char* text, size_t len, char* err,
                                size_t errcap) {
    ExtJx p;
    ExtJxVal* root;
    if (len > 0 && !ext_utf8_valid(text, len)) {
        ext_copy_reason(err, errcap, "manifest is not valid UTF-8");
        return NULL;
    }
    memset(&p, 0, sizeof(p));
    p.s = text;
    p.n = len;
    root = jx_value(&p);
    if (root == NULL) {
        ext_copy_reason(err, errcap, p.err[0] != '\0' ? p.err : "invalid JSON");
        return NULL;
    }
    jx_ws(&p);
    if (p.pos != p.n) {
        jx_fail(&p, "trailing data after JSON value");
        ext_copy_reason(err, errcap, p.err);
        jx_free(root);
        return NULL;
    }
    return root;
}

static ExtJxVal* jx_obj_get(const ExtJxVal* obj, const char* key) {
    size_t i;
    if (obj == NULL || obj->kind != EJX_OBJ) return NULL;
    for (i = 0; i < obj->count; ++i) {
        if (strcmp(obj->keys[i], key) == 0) return obj->vals[i];
    }
    return NULL;
}

/* ======================================================================== */
/* manifest model                                                            */
/* ======================================================================== */

typedef struct JExtFunctionEntry {
    char* name;        /* unqualified */
    char* signature;   /* canonical */
    char* canonical;   /* "<module>.<name>" */
    uint32_t arity;
    uint8_t ret_type;      /* JExtType */
    uint8_t param_types[8];/* JExtType */
    JValue handle;         /* cached JV_FUNCTION once bound (JV_NULL before) */
    bool bound;
} JExtFunctionEntry;

typedef struct JExtManifest {
    char* path;       /* absolute manifest path */
    char* dir;        /* absolute manifest directory */
    char* name;
    char* version;
    char* module;
    char* library;    /* as written in the manifest */
    char* library_abs;
    JExtFunctionEntry* functions;
    uint32_t function_count;
    /* validation / load state */
    int state;        /* 0 = manifest only, 1 = active, 2 = unavailable */
    JResult result;   /* JR_OK or 24/25/26 when state == 2 */
    char reason[512]; /* unavailable reason ("library not found: ...") */
#if defined(_WIN32)
    HMODULE dll;
#endif
    const JExtDescriptor* desc;
    void* user;
    JExtHostApi host;
    bool shutdown_called;
} JExtManifest;

typedef struct JExtRegistry {
    bool discovered;
    JExtManifest** manifests;
    size_t manifest_count;
    size_t manifest_cap;
    char** roots;       /* absolute root directories, in search order */
    size_t root_count;
    char* roots_text;   /* "; "-joined roots for diagnostics */
    char** invalid;     /* "<path>: <reason>" validation failures */
    size_t invalid_count;
    size_t invalid_cap;
    JValue* handles;    /* GC-rooted extension function handles */
    size_t handle_count;
    size_t handle_cap;
    size_t handles_root; /* j_root_buffer handle (0 = none) */
    char missing_name[192];
    char missing_detail[512];
} JExtRegistry;

static void ext_registry_free(JState* s, JExtRegistry* r) {
    size_t i;
    if (r == NULL) return;
    for (i = 0; i < r->manifest_count; ++i) {
        JExtManifest* m = r->manifests[i];
        uint32_t j;
        free(m->path);
        free(m->dir);
        free(m->name);
        free(m->version);
        free(m->module);
        free(m->library);
        free(m->library_abs);
        for (j = 0; j < m->function_count; ++j) {
            free(m->functions[j].name);
            free(m->functions[j].signature);
            free(m->functions[j].canonical);
        }
        free(m->functions);
        free(m);
    }
    free(r->manifests);
    for (i = 0; i < r->root_count; ++i) free(r->roots[i]);
    free(r->roots);
    free(r->roots_text);
    for (i = 0; i < r->invalid_count; ++i) free(r->invalid[i]);
    free(r->invalid);
    if (s != NULL && r->handles_root != 0) {
        j_root_buffer_drop(s, r->handles_root);
        r->handles_root = 0;
    }
    free(r->handles);
    free(r);
}

static JExtRegistry* ext_registry_get(JState* s, bool create) {
    if (s == NULL) return NULL;
    if (s->ext == NULL && create) {
        JExtRegistry* r = (JExtRegistry*)ext_calloc(1u, sizeof(JExtRegistry));
        s->ext = r;
    }
    return s->ext;
}

static void ext_invalid_add(JExtRegistry* r, const char* path,
                            const char* reason) {
    ExtBuf b;
    if (r == NULL) return;
    if (r->invalid_count == r->invalid_cap) {
        size_t cap = r->invalid_cap == 0 ? 4u : r->invalid_cap * 2u;
        r->invalid = (char**)realloc(r->invalid, cap * sizeof(char*));
        if (r->invalid == NULL) ext_oom();
        r->invalid_cap = cap;
    }
    xb_init(&b);
    xb_puts(&b, path == NULL ? "(manifest)" : path);
    xb_puts(&b, ": ");
    xb_puts(&b, reason == NULL ? "invalid manifest" : reason);
    r->invalid[r->invalid_count++] = b.data;
}

/* ---- grammar helpers ---------------------------------------------------- */

static bool ext_is_alpha(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}
static bool ext_is_digit(char c) { return c >= '0' && c <= '9'; }
static bool ext_is_alnum_us(char c) {
    return ext_is_alpha(c) || ext_is_digit(c) || c == '-';
}
static bool ext_is_lower_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || c == '_';
}
static bool ext_is_lower_ident_continue(char c) {
    return (c >= 'a' && c <= 'z') || ext_is_digit(c) || c == '_';
}

/* Identifier rules for manifest `name`: 1..64 chars [A-Za-z0-9_-]+ */
static bool ext_valid_ext_name(const char* s, size_t n) {
    size_t i;
    if (n < 1u || n > 64u) return false;
    for (i = 0; i < n; ++i) {
        if (!ext_is_alnum_us(s[i])) return false;
    }
    return true;
}

/* Function identifier: 1..64 chars [A-Za-z_][A-Za-z0-9_]* */
static bool ext_valid_fn_name(const char* s, size_t n) {
    size_t i;
    if (n < 1u || n > 64u) return false;
    if (!ext_is_alpha(s[0])) return false;
    for (i = 1; i < n; ++i) {
        if (!ext_is_alpha(s[i]) && !ext_is_digit(s[i])) return false;
    }
    return true;
}

static bool ext_valid_version(const char* s, size_t n) {
    size_t i;
    if (n < 1u || n > 64u) return false;
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20u || c > 0x7Eu) return false;
    }
    return true;
}

/* Frozen core synthetic std modules: an extension manifest module must not
 * claim any of these names. */
static bool ext_is_core_std_module(const char* s, size_t n) {
    static const char* const core[] = {
        "std.fs",   "std.env",    "std.text",  "std.num",  "std.bytes",
        "std.io",   "std.time",   "std.json",  "std.process", "std.path",
        "std.log",  "std.random", "std.async"
    };
    size_t i;
    for (i = 0; i < sizeof(core) / sizeof(core[0]); ++i) {
        if (ext_bytes_equal(s, n, core[i])) return true;
    }
    return false;
}

/* module: "std." + 1..4 dot separated lowercase identifiers, <= 128 bytes. */
static bool ext_valid_module(const char* s, size_t n) {
    size_t i = 4u;
    int segs = 0;
    if (n > 128u || n < 6u) return false;
    if (memcmp(s, "std.", 4u) != 0) return false;
    if (!ext_is_lower_ident_start(s[i])) return false;
    while (i < n) {
        char c = s[i];
        if (c == '.') {
            segs += 1;
            if (segs >= 4) return false; /* would exceed 4 segments */
            i += 1u;
            if (i >= n || !ext_is_lower_ident_start(s[i])) return false;
        } else if (ext_is_lower_ident_continue(c)) {
            i += 1u;
        } else {
            return false;
        }
    }
    if (ext_is_core_std_module(s, n)) return false;
    return true;
}

/* library: relative path, <=260 bytes, / or \ separators, no drive/UNC, no
 * ".." segment, ends with ".dll" (case-insensitive). */
static bool ext_valid_library_rel(const char* s, size_t n, char* why,
                                  size_t whycap) {
    size_t i = 0;
    size_t seglen = 0;
    if (n < 1u || n > 260u) {
        ext_copy_reason(why, whycap, "library path length must be 1..260");
        return false;
    }
    if (s[0] == '/' || s[0] == '\\') {
        ext_copy_reason(why, whycap, "library path must be relative");
        return false;
    }
    if (n >= 4u) {
        size_t l = n;
        if (!((s[l - 4u] == '.' &&
               (s[l - 3u] == 'd' || s[l - 3u] == 'D') &&
               (s[l - 2u] == 'l' || s[l - 2u] == 'L') &&
               (s[l - 1u] == 'l' || s[l - 1u] == 'L')))) {
            ext_copy_reason(why, whycap, "library path must end with .dll");
            return false;
        }
    } else {
        ext_copy_reason(why, whycap, "library path must end with .dll");
        return false;
    }
    for (i = 0; i < n; ++i) {
        char c = s[i];
        if (c == ':') {
            ext_copy_reason(why, whycap,
                            "library path must not contain a drive letter or ':'");
            return false;
        }
        if (c == '/' || c == '\\') {
            if (seglen == 0) {
                ext_copy_reason(why, whycap, "library path has an empty segment");
                return false;
            }
            seglen = 0;
            continue;
        }
        if (c == '\0') {
            ext_copy_reason(why, whycap, "library path contains NUL");
            return false;
        }
        if (seglen == 0 && c == '.' && i + 1u < n &&
            (s[i + 1u] == '.' || s[i + 1u] == '/' || s[i + 1u] == '\\')) {
            if (s[i + 1u] == '.') {
                ext_copy_reason(why, whycap,
                                "library path must not contain '..' segments");
                return false;
            }
        }
        seglen += 1u;
    }
    return true;
}

static const char* ext_type_name(uint32_t t) {
    switch (t) {
    case JEXT_VOID: return "void";
    case JEXT_BOOL: return "bool";
    case JEXT_I64: return "i64";
    case JEXT_F64: return "f64";
    case JEXT_STRING: return "String";
    default: return "?";
    }
}

static bool ext_type_from_name(const char* s, size_t n, bool allow_void,
                               uint32_t* out) {
    if (ext_bytes_equal(s, n, "bool")) { *out = JEXT_BOOL; return true; }
    if (ext_bytes_equal(s, n, "i64")) { *out = JEXT_I64; return true; }
    if (ext_bytes_equal(s, n, "f64")) { *out = JEXT_F64; return true; }
    if (ext_bytes_equal(s, n, "String")) { *out = JEXT_STRING; return true; }
    if (allow_void && ext_bytes_equal(s, n, "void")) {
        *out = JEXT_VOID;
        return true;
    }
    return false;
}

/* signature: "ret(t0,t1,...)" canonical, no spaces, at most 8 parameters. */
static bool ext_parse_signature(const char* s, size_t n, uint32_t* out_arity,
                                uint8_t* out_ret, uint8_t* out_params,
                                char* why, size_t whycap) {
    size_t pos = 0;
    size_t start;
    uint32_t arity = 0;
    uint32_t ret = JEXT_VOID;
    if (n == 0) {
        ext_copy_reason(why, whycap, "empty signature");
        return false;
    }
    start = pos;
    while (pos < n && s[pos] != '(') pos += 1u;
    if (pos >= n) {
        ext_copy_reason(why, whycap, "signature has no '('");
        return false;
    }
    if (!ext_type_from_name(s + start, pos - start, true, &ret) ||
        ret == JEXT_VOID) {
        if (ret != JEXT_VOID) {
            ext_copy_reason(why, whycap, "signature return type invalid");
            return false;
        }
        /* void is allowed as a return type only */
        if (!ext_bytes_equal(s + start, pos - start, "void")) {
            ext_copy_reason(why, whycap, "signature return type invalid");
            return false;
        }
        ret = JEXT_VOID;
    }
    pos += 1u; /* '(' */
    if (pos < n && s[pos] == ')') {
        pos += 1u;
        if (pos != n) {
            ext_copy_reason(why, whycap, "trailing characters after ')'");
            return false;
        }
        *out_arity = 0;
        *out_ret = (uint8_t)ret;
        return true;
    }
    for (;;) {
        size_t tstart = pos;
        uint32_t t = 0;
        while (pos < n && s[pos] != ',' && s[pos] != ')') pos += 1u;
        if (pos >= n) {
            ext_copy_reason(why, whycap, "signature missing ')'");
            return false;
        }
        if (!ext_type_from_name(s + tstart, pos - tstart, false, &t)) {
            ext_copy_reason(why, whycap, "signature parameter type invalid");
            return false;
        }
        if (arity >= 8u) {
            ext_copy_reason(why, whycap, "signature has more than 8 parameters");
            return false;
        }
        out_params[arity] = (uint8_t)t;
        arity += 1u;
        if (s[pos] == ')') {
            pos += 1u;
            if (pos != n) {
                ext_copy_reason(why, whycap, "trailing characters after ')'");
                return false;
            }
            break;
        }
        pos += 1u; /* ',' */
        if (pos >= n) {
            ext_copy_reason(why, whycap, "signature ends after ','");
            return false;
        }
    }
    *out_arity = arity;
    *out_ret = (uint8_t)ret;
    return true;
}

/* Read an integer field that must be a JSON integer literal equal to `want`. */
static bool ext_json_int_equals(const ExtJxVal* v, long long want) {
    char* end = NULL;
    long long got;
    if (v == NULL || v->kind != EJX_NUM || !v->is_int) return false;
    got = strtoll(v->text, &end, 10);
    if (end == NULL || *end != '\0') return false;
    return got == want;
}

static bool ext_json_string_field(const ExtJxVal* obj, const char* key,
                                  const char** out, size_t* out_len,
                                  char* why, size_t whycap) {
    ExtJxVal* v = jx_obj_get(obj, key);
    if (v == NULL) {
        snprintf(why, whycap, "missing field '%s'", key);
        return false;
    }
    if (v->kind != EJX_STR) {
        snprintf(why, whycap, "field '%s' must be a string", key);
        return false;
    }
    if (strlen(v->text) != v->text_len) {
        snprintf(why, whycap, "field '%s' contains NUL", key);
        return false;
    }
    *out = v->text;
    *out_len = v->text_len;
    return true;
}

/* Validate a parsed manifest document and fill `m` (name/version/module/
 * library/functions).  On failure returns false and fills why. */
static bool ext_manifest_from_json(JExtManifest* m, const ExtJxVal* root,
                                   char* why, size_t whycap) {
    const char* s = NULL;
    size_t n = 0;
    ExtJxVal* funcs;
    size_t i;
    if (root == NULL || root->kind != EJX_OBJ) {
        ext_copy_reason(why, whycap, "manifest root must be a JSON object");
        return false;
    }
    if (!ext_json_int_equals(jx_obj_get(root, "manifest_version"), 1)) {
        ext_copy_reason(why, whycap,
                        "unsupported manifest_version (expected integer 1)");
        return false;
    }
    if (!ext_json_int_equals(jx_obj_get(root, "abi_version"), 1)) {
        ext_copy_reason(why, whycap,
                        "unsupported abi_version (expected integer 1)");
        return false;
    }
    if (!ext_json_string_field(root, "name", &s, &n, why, whycap)) return false;
    if (!ext_valid_ext_name(s, n)) {
        ext_copy_reason(why, whycap,
                        "invalid 'name' (1..64 of [A-Za-z0-9_-])");
        return false;
    }
    m->name = ext_strndup(s, n);
    if (!ext_json_string_field(root, "version", &s, &n, why, whycap)) return false;
    if (!ext_valid_version(s, n)) {
        ext_copy_reason(why, whycap,
                        "invalid 'version' (1..64 printable ASCII)");
        return false;
    }
    m->version = ext_strndup(s, n);
    if (!ext_json_string_field(root, "module", &s, &n, why, whycap)) return false;
    if (!ext_valid_module(s, n)) {
        ext_copy_reason(why, whycap,
                        "invalid 'module' (std.<lower ident>, 1..4 segments, <=128, not a core std module)");
        return false;
    }
    m->module = ext_strndup(s, n);
    if (!ext_json_string_field(root, "library", &s, &n, why, whycap)) return false;
    if (!ext_valid_library_rel(s, n, why, whycap)) return false;
    m->library = ext_strndup(s, n);

    funcs = jx_obj_get(root, "functions");
    if (funcs == NULL || funcs->kind != EJX_ARR) {
        ext_copy_reason(why, whycap, "field 'functions' must be an array");
        return false;
    }
    if (funcs->count < 1u || funcs->count > 256u) {
        ext_copy_reason(why, whycap,
                        "field 'functions' must have 1..256 entries");
        return false;
    }
    m->function_count = (uint32_t)funcs->count;
    m->functions = (JExtFunctionEntry*)ext_calloc(funcs->count,
                                                  sizeof(JExtFunctionEntry));
    for (i = 0; i < funcs->count; ++i) {
        ExtJxVal* f = funcs->items[i];
        JExtFunctionEntry* e = &m->functions[i];
        const char* fs = NULL;
        size_t fn = 0;
        const char* ss = NULL;
        size_t sn = 0;
        size_t j;
        char sub[160];
        if (f == NULL || f->kind != EJX_OBJ) {
            snprintf(why, whycap, "functions[%lu] must be an object",
                     (unsigned long)i);
            return false;
        }
        if (!ext_json_string_field(f, "name", &fs, &fn, sub, sizeof(sub))) {
            snprintf(why, whycap, "functions[%lu]: %s", (unsigned long)i, sub);
            return false;
        }
        if (!ext_valid_fn_name(fs, fn)) {
            snprintf(why, whycap,
                     "functions[%lu]: invalid name (1..64 of [A-Za-z_][A-Za-z0-9_]*)",
                     (unsigned long)i);
            return false;
        }
        for (j = 0; j < i; ++j) {
            if (strcmp(m->functions[j].name, fs) == 0) {
                snprintf(why, whycap, "functions[%lu]: duplicate name '%s'",
                         (unsigned long)i, fs);
                return false;
            }
        }
        if (strlen(m->module) + 1u + fn > 160u) {
            snprintf(why, whycap,
                     "functions[%lu]: canonical name longer than 160", (unsigned long)i);
            return false;
        }
        if (!ext_json_string_field(f, "signature", &ss, &sn, sub, sizeof(sub))) {
            snprintf(why, whycap, "functions[%lu]: %s", (unsigned long)i, sub);
            return false;
        }
        {
            uint32_t arity = 0;
            uint8_t ret = 0;
            uint8_t params[8];
            memset(params, 0, sizeof(params));
            if (!ext_parse_signature(ss, sn, &arity, &ret, params, sub,
                                     sizeof(sub))) {
                snprintf(why, whycap, "functions[%lu] ('%s'): %s",
                         (unsigned long)i, fs, sub);
                return false;
            }
            e->arity = arity;
            e->ret_type = ret;
            memcpy(e->param_types, params, sizeof(params));
        }
        e->name = ext_strndup(fs, fn);
        e->signature = ext_strndup(ss, sn);
        {
            size_t ml = strlen(m->module);
            e->canonical = (char*)ext_malloc(ml + 1u + fn + 1u);
            memcpy(e->canonical, m->module, ml);
            e->canonical[ml] = '.';
            memcpy(e->canonical + ml + 1u, fs, fn);
            e->canonical[ml + 1u + fn] = '\0';
        }
        e->handle = j_value_null();
        e->bound = false;
    }
    return true;
}

/* ======================================================================== */
/* platform layer: discovery + DLL loading (Windows x64)                     */
/* ======================================================================== */

#if defined(_WIN32)

static wchar_t* ext_utf8_to_wide(const char* s) {
    int need;
    wchar_t* w;
    if (s == NULL) return NULL;
    need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (need <= 0) return NULL;
    w = (wchar_t*)ext_malloc((size_t)need * sizeof(wchar_t));
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, need) !=
        need) {
        free(w);
        return NULL;
    }
    return w;
}

static char* ext_wide_to_utf8(const wchar_t* w) {
    int need;
    char* out;
    if (w == NULL) return NULL;
    need = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (need <= 0) return NULL;
    out = (char*)ext_malloc((size_t)need);
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, need, NULL, NULL) != need) {
        free(out);
        return NULL;
    }
    return out;
}

/* Absolute UTF-8 form of `path` via GetFullPathNameW; NULL on failure. */
static char* ext_full_path(const char* path) {
    wchar_t* wp = ext_utf8_to_wide(path);
    wchar_t* full;
    DWORD need;
    char* out;
    if (wp == NULL) return NULL;
    need = GetFullPathNameW(wp, 0, NULL, NULL);
    if (need == 0) {
        free(wp);
        return NULL;
    }
    full = (wchar_t*)ext_malloc(((size_t)need + 1u) * sizeof(wchar_t));
    if (GetFullPathNameW(wp, need, full, NULL) == 0) {
        free(full);
        free(wp);
        return NULL;
    }
    free(wp);
    out = ext_wide_to_utf8(full);
    free(full);
    return out;
}

/* Strip trailing backslashes (but keep a drive root like "C:\"). */
static void ext_strip_trailing_sep(char* s) {
    size_t n = strlen(s);
    while (n > 1u && (s[n - 1u] == '\\' || s[n - 1u] == '/')) {
        if (n == 3u && s[1] == ':') break;
        s[n - 1u] = '\0';
        n -= 1u;
    }
}

static char* ext_path_join(const char* a, const char* b) {
    size_t al = strlen(a);
    size_t bl = strlen(b);
    bool sep = al > 0 && a[al - 1u] != '\\' && a[al - 1u] != '/';
    char* out = (char*)ext_malloc(al + (sep ? 1u : 0u) + bl + 1u);
    memcpy(out, a, al);
    if (sep) out[al] = '\\';
    memcpy(out + al + (sep ? 1u : 0u), b, bl);
    out[al + (sep ? 1u : 0u) + bl] = '\0';
    return out;
}

static bool ext_wide_path_equal(const char* a, const char* b) {
    wchar_t* wa = ext_utf8_to_wide(a);
    wchar_t* wb = ext_utf8_to_wide(b);
    bool eq = false;
    if (wa != NULL && wb != NULL) eq = _wcsicmp(wa, wb) == 0;
    free(wa);
    free(wb);
    return eq;
}

static char* ext_get_cwd(void) {
    DWORD need = GetCurrentDirectoryW(0, NULL);
    wchar_t* w;
    char* out;
    if (need == 0) return NULL;
    w = (wchar_t*)ext_malloc(((size_t)need + 1u) * sizeof(wchar_t));
    if (GetCurrentDirectoryW(need, w) == 0) {
        free(w);
        return NULL;
    }
    out = ext_wide_to_utf8(w);
    free(w);
    return out;
}

static char* ext_get_env_utf8(const char* name) {
    wchar_t* wn = ext_utf8_to_wide(name);
    DWORD need;
    wchar_t* wv;
    char* out;
    if (wn == NULL) return NULL;
    need = GetEnvironmentVariableW(wn, NULL, 0);
    if (need == 0) {
        free(wn);
        return NULL;
    }
    wv = (wchar_t*)ext_malloc(((size_t)need + 1u) * sizeof(wchar_t));
    if (GetEnvironmentVariableW(wn, wv, need) == 0) {
        free(wv);
        free(wn);
        return NULL;
    }
    free(wn);
    out = ext_wide_to_utf8(wv);
    free(wv);
    return out;
}

static int ext_cmp_utf8(const void* a, const void* b) {
    const char* sa = *(const char* const*)a;
    const char* sb = *(const char* const*)b;
    return strcmp(sa, sb);
}

static bool ext_dir_entry_is_dir(const wchar_t* dir, const wchar_t* name) {
    wchar_t* full;
    size_t dl = wcslen(dir);
    size_t nl = wcslen(name);
    DWORD attrs;
    full = (wchar_t*)ext_malloc((dl + 1u + nl + 1u) * sizeof(wchar_t));
    memcpy(full, dir, dl * sizeof(wchar_t));
    full[dl] = L'\\';
    memcpy(full + dl + 1u, name, (nl + 1u) * sizeof(wchar_t));
    attrs = GetFileAttributesW(full);
    free(full);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

/* Enumerate direct child directory names of `root` (UTF-8, sorted ordinal).
 * Returns count; *out is a malloc'd array (may be NULL when count == 0). */
static size_t ext_list_subdirs(const char* root, char*** out) {
    wchar_t* wr = ext_utf8_to_wide(root);
    wchar_t* pattern;
    size_t wl;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    char** names = NULL;
    size_t count = 0;
    size_t cap = 0;
    *out = NULL;
    if (wr == NULL) return 0;
    wl = wcslen(wr);
    pattern = (wchar_t*)ext_malloc((wl + 3u) * sizeof(wchar_t));
    memcpy(pattern, wr, wl * sizeof(wchar_t));
    pattern[wl] = L'\\';
    pattern[wl + 1u] = L'*';
    pattern[wl + 2u] = L'\0';
    h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        free(pattern);
        free(wr);
        return 0;
    }
    do {
        char* u;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        u = ext_wide_to_utf8(fd.cFileName);
        if (u == NULL) continue;
        if (count == cap) {
            size_t ncap = cap == 0 ? 8u : cap * 2u;
            names = (char**)realloc(names, ncap * sizeof(char*));
            if (names == NULL) ext_oom();
            cap = ncap;
        }
        names[count++] = u;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    free(pattern);
    free(wr);
    if (count > 1u) qsort(names, count, sizeof(char*), ext_cmp_utf8);
    *out = names;
    return count;
}

static bool ext_regular_file(const char* path) {
    wchar_t* wp = ext_utf8_to_wide(path);
    DWORD attrs;
    bool ok;
    if (wp == NULL) return false;
    attrs = GetFileAttributesW(wp);
    free(wp);
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    ok = (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
    return ok;
}

/* Read a whole file (<= max_bytes) into malloc'd bytes.  Returns false when
 * unreadable / too large; *too_large is set when the cap was exceeded. */
static bool ext_read_file(const char* path, size_t max_bytes, char** out,
                          size_t* out_len, bool* too_large) {
    FILE* f;
    long size;
    char* data;
    size_t got;
    *out = NULL;
    *out_len = 0;
    if (too_large != NULL) *too_large = false;
    f = fopen(path, "rb");
    if (f == NULL) return false;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    size = ftell(f);
    if (size < 0) {
        fclose(f);
        return false;
    }
    if ((unsigned long long)size > (unsigned long long)max_bytes) {
        if (too_large != NULL) *too_large = true;
        fclose(f);
        return false;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    data = (char*)ext_malloc((size_t)size + 1u);
    got = fread(data, 1u, (size_t)size, f);
    fclose(f);
    if (got != (size_t)size) {
        free(data);
        return false;
    }
    data[size] = '\0';
    *out = data;
    *out_len = (size_t)size;
    return true;
}

#endif /* _WIN32 */

/* ======================================================================== */
/* discovery                                                                 */
/* ======================================================================== */

#define EXT_MANIFEST_MAX_BYTES (256u * 1024u)

static void ext_registry_add_root(JExtRegistry* r, const char* abs_root) {
    size_t i;
    for (i = 0; i < r->root_count; ++i) {
        if (ext_wide_path_equal(r->roots[i], abs_root)) return;
    }
    r->roots = (char**)realloc(r->roots, (r->root_count + 1u) * sizeof(char*));
    if (r->roots == NULL) ext_oom();
    r->roots[r->root_count++] = ext_strdup(abs_root);
}

static void ext_build_roots_text(JExtRegistry* r) {
    ExtBuf b;
    size_t i;
    xb_init(&b);
    for (i = 0; i < r->root_count; ++i) {
        if (i > 0) xb_puts(&b, "; ");
        xb_puts(&b, r->roots[i]);
    }
    if (b.data == NULL) {
        r->roots_text = ext_strdup("");
    } else {
        r->roots_text = b.data;
    }
}

/* Record the reason a manifest is unusable at discovery time: the entry is
 * kept as unavailable (state 2, JR_ERR_EXTENSION_ABI) so that a later name
 * lookup can report "ABI mismatch: ...". */
static void ext_manifest_invalid(JExtRegistry* r, JExtManifest* m,
                                 const char* path, const char* why) {
    ext_invalid_add(r, path, why);
    if (m != NULL && m->state == 0) {
        m->state = 2;
        m->result = JR_ERR_EXTENSION_ABI;
        snprintf(m->reason, sizeof(m->reason), "ABI mismatch: %s: %s",
                 m->path != NULL ? m->path : path, why);
    }
}

/* Append a manifest entry (owned by the registry). */
static JExtManifest* ext_registry_add_manifest(JExtRegistry* r) {
    JExtManifest* m = (JExtManifest*)ext_calloc(1u, sizeof(JExtManifest));
    if (r->manifest_count == r->manifest_cap) {
        size_t cap = r->manifest_cap == 0 ? 8u : r->manifest_cap * 2u;
        r->manifests =
            (JExtManifest**)realloc(r->manifests, cap * sizeof(JExtManifest*));
        if (r->manifests == NULL) ext_oom();
        r->manifest_cap = cap;
    }
    r->manifests[r->manifest_count++] = m;
    return m;
}

/* Parse + validate one manifest file.  Returns the manifest entry (valid or
 * marked unavailable) or NULL when the file could not even be read (an
 * invalid entry is recorded in that case too). */
static JExtManifest* ext_discover_manifest(JExtRegistry* r,
                                           const char* manifest_path) {
    ExtJx* parsed = NULL;
    ExtJxVal* root = NULL;
    char why[384];
    char* text = NULL;
    size_t len = 0;
    bool too_large = false;
    JExtManifest* m;
    why[0] = '\0';
    if (!ext_read_file(manifest_path, EXT_MANIFEST_MAX_BYTES, &text, &len,
                       &too_large)) {
        if (too_large) {
            ext_invalid_add(r, manifest_path,
                            "manifest exceeds 256 KiB (262144 bytes)");
        } else {
            ext_invalid_add(r, manifest_path, "cannot read manifest file");
        }
        return NULL;
    }
    root = ext_json_parse(text, len, why, sizeof(why));
    free(text);
    if (root == NULL) {
        ext_invalid_add(r, manifest_path, why);
        return NULL;
    }
    parsed = NULL; /* the parse context is not needed after success */
    (void)parsed;
    m = ext_registry_add_manifest(r);
    m->path = ext_strdup(manifest_path);
    m->result = JR_OK;
    {
        /* manifest directory = dirname(path) */
        char* slash = strrchr(m->path, '\\');
        char* slash2 = strrchr(m->path, '/');
        char* cut = slash != NULL ? slash : slash2;
        if (slash2 != NULL && (slash == NULL || slash2 > slash)) cut = slash2;
        m->dir = cut != NULL ? ext_strndup(m->path, (size_t)(cut - m->path))
                             : ext_strdup(".");
    }
    if (!ext_manifest_from_json(m, root, why, sizeof(why))) {
        jx_free(root);
        ext_manifest_invalid(r, m, manifest_path, why);
        return m;
    }
    jx_free(root);
    /* library_abs = manifest dir + '/' + library (both separators accepted) */
    {
        ExtBuf b;
        size_t i;
        xb_init(&b);
        xb_puts(&b, m->dir);
        xb_putc(&b, '\\');
        for (i = 0; m->library[i] != '\0'; ++i) {
            xb_putc(&b, m->library[i] == '/' ? '\\' : m->library[i]);
        }
        m->library_abs = b.data;
    }
    return m;
}

/* Detect duplicate module declarations among valid entries and mark every
 * participant unavailable. */
static void ext_mark_duplicate_modules(JExtRegistry* r) {
    size_t i, j;
    for (i = 0; i < r->manifest_count; ++i) {
        JExtManifest* a = r->manifests[i];
        if (a->module == NULL) continue;
        for (j = i + 1u; j < r->manifest_count; ++j) {
            JExtManifest* b = r->manifests[j];
            if (b->module == NULL) continue;
            if (strcmp(a->module, b->module) != 0) continue;
            if (a->state == 0) {
                a->state = 2;
                a->result = JR_ERR_EXTENSION_ABI;
                snprintf(a->reason, sizeof(a->reason),
                         "ABI mismatch: duplicate module '%s' declared by %s and %s",
                         a->module, a->path, b->path);
            }
            if (b->state == 0) {
                b->state = 2;
                b->result = JR_ERR_EXTENSION_ABI;
                snprintf(b->reason, sizeof(b->reason),
                         "ABI mismatch: duplicate module '%s' declared by %s and %s",
                         b->module, a->path, b->path);
            }
        }
    }
}

static void ext_discover(JState* s) {
    JExtRegistry* r = ext_registry_get(s, true);
    char* cwd;
    char* env;
    if (r == NULL || r->discovered) return;
    r->discovered = true;

    cwd = ext_get_cwd();
    if (cwd != NULL) ext_strip_trailing_sep(cwd);
    env = ext_get_env_utf8("JADEER_EXTENSION_PATH");
    if (env != NULL) {
        char* p = env;
        while (*p != '\0') {
            char* semi = strchr(p, ';');
            size_t n = semi != NULL ? (size_t)(semi - p) : strlen(p);
            if (n > 0) {
                char* piece = ext_strndup(p, n);
                char* full = ext_full_path(piece);
                if (full != NULL) {
                    ext_strip_trailing_sep(full);
                    ext_registry_add_root(r, full);
                    free(full);
                }
                free(piece);
            }
            if (semi == NULL) break;
            p = semi + 1u;
        }
        free(env);
    }
    if (cwd != NULL) {
        char* extdir = ext_path_join(cwd, "extensions");
        char* full = ext_full_path(extdir);
        if (full != NULL) {
            ext_strip_trailing_sep(full);
            ext_registry_add_root(r, full);
            free(full);
        }
        free(extdir);
    }
    free(cwd);
    ext_build_roots_text(r);

    {
        size_t ri;
        for (ri = 0; ri < r->root_count; ++ri) {
            char** dirs = NULL;
            size_t dc = ext_list_subdirs(r->roots[ri], &dirs);
            size_t di;
            for (di = 0; di < dc; ++di) {
                char* sub = ext_path_join(r->roots[ri], dirs[di]);
                char* mp = ext_path_join(sub, "jadeer-extension.json");
                if (ext_regular_file(mp)) {
                    (void)ext_discover_manifest(r, mp);
                }
                free(mp);
                free(sub);
                free(dirs[di]);
            }
            free(dirs);
        }
    }
    ext_mark_duplicate_modules(r);
}

/* ======================================================================== */
/* loading (Windows x64)                                                     */
/* ======================================================================== */

static void* ext_host_alloc(void* host_ctx, size_t size) {
    (void)host_ctx;
    return malloc(size == 0 ? 1u : size);
}

static void ext_host_free(void* host_ctx, void* ptr) {
    (void)host_ctx;
    free(ptr);
}

static void ext_manifest_fail(JExtManifest* m, JResult code,
                              const char* reason) {
    m->state = 2;
    m->result = code;
    ext_copy_reason(m->reason, sizeof(m->reason), reason);
}

static void ext_manifest_failf(JExtManifest* m, JResult code, const char* fmt,
                               ...) {
    char buf[480];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ext_manifest_fail(m, code, buf);
}

#if defined(_WIN32)
static void ext_load_windows(JExtManifest* m) {
    wchar_t* wlib;
    HMODULE dll;
    JExtGetDescriptorFn get_desc;
    const JExtDescriptor* d;
    JExtError err;
    uint32_t i;
    void* user = NULL;
    int32_t rc;

    wlib = ext_utf8_to_wide(m->library_abs);
    if (wlib == NULL) {
        ext_manifest_fail(m, JR_ERR_EXTENSION_LOAD, "invalid library path");
        return;
    }
    if (GetFileAttributesW(wlib) == INVALID_FILE_ATTRIBUTES) {
        ext_manifest_failf(m, JR_ERR_EXTENSION_LOAD, "library not found: %s",
                           m->library_abs);
        free(wlib);
        return;
    }
    dll = LoadLibraryExW(wlib,
                         NULL,
                         LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                             LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    free(wlib);
    if (dll == NULL) {
        ext_manifest_failf(m, JR_ERR_EXTENSION_LOAD,
                           "LoadLibrary failed: %s (win32 error %lu)",
                           m->library_abs, (unsigned long)GetLastError());
        return;
    }
    m->dll = dll;
    get_desc = (JExtGetDescriptorFn)(void*)GetProcAddress(
        dll, JADEER_EXTENSION_ENTRY_V1);
    if (get_desc == NULL) {
        ext_manifest_failf(m, JR_ERR_EXTENSION_LOAD,
                           "missing export '%s': %s", JADEER_EXTENSION_ENTRY_V1,
                           m->library_abs);
        return;
    }
    d = get_desc();
    if (d == NULL) {
        ext_manifest_fail(m, JR_ERR_EXTENSION_ABI,
                          "ABI mismatch: extension entry returned NULL");
        return;
    }
    if (d->abi_version != JADEER_EXTENSION_ABI_VERSION) {
        ext_manifest_failf(m, JR_ERR_EXTENSION_ABI,
                           "ABI mismatch: descriptor abi_version %lu (expected %u)",
                           (unsigned long)d->abi_version,
                           (unsigned)JADEER_EXTENSION_ABI_VERSION);
        return;
    }
    if (d->struct_size != (uint32_t)sizeof(JExtDescriptor)) {
        ext_manifest_failf(m, JR_ERR_EXTENSION_ABI,
                           "ABI mismatch: descriptor struct_size %lu (expected %zu)",
                           (unsigned long)d->struct_size,
                           sizeof(JExtDescriptor));
        return;
    }
    if (d->reserved != 0u) {
        ext_manifest_fail(m, JR_ERR_EXTENSION_ABI,
                          "ABI mismatch: descriptor reserved != 0");
        return;
    }
    if (d->name == NULL || strcmp(d->name, m->name) != 0) {
        ext_manifest_fail(m, JR_ERR_EXTENSION_ABI,
                          "ABI mismatch: descriptor name differs from manifest");
        return;
    }
    if (d->version == NULL || strcmp(d->version, m->version) != 0) {
        ext_manifest_fail(m, JR_ERR_EXTENSION_ABI,
                          "ABI mismatch: descriptor version differs from manifest");
        return;
    }
    if (d->function_count != m->function_count) {
        ext_manifest_failf(m, JR_ERR_EXTENSION_ABI,
                           "ABI mismatch: descriptor function_count %lu (manifest %lu)",
                           (unsigned long)d->function_count,
                           (unsigned long)m->function_count);
        return;
    }
    if (d->functions == NULL) {
        ext_manifest_fail(m, JR_ERR_EXTENSION_ABI,
                          "ABI mismatch: descriptor functions is NULL");
        return;
    }
    for (i = 0; i < m->function_count; ++i) {
        const JExtFunctionDesc* fd = &d->functions[i];
        const JExtFunctionEntry* me = &m->functions[i];
        if (fd->flags != 0u || fd->reserved != 0u) {
            ext_manifest_failf(m, JR_ERR_EXTENSION_ABI,
                               "ABI mismatch: functions[%lu] flags/reserved != 0",
                               (unsigned long)i);
            return;
        }
        if (fd->name == NULL || strcmp(fd->name, me->name) != 0) {
            ext_manifest_failf(m, JR_ERR_EXTENSION_ABI,
                               "ABI mismatch: functions[%lu] name differs from manifest",
                               (unsigned long)i);
            return;
        }
        if (fd->signature == NULL ||
            strcmp(fd->signature, me->signature) != 0) {
            ext_manifest_failf(m, JR_ERR_EXTENSION_ABI,
                               "ABI mismatch: functions[%lu] signature differs from manifest",
                               (unsigned long)i);
            return;
        }
    }
    if (d->init == NULL || d->shutdown == NULL || d->dispatch == NULL) {
        ext_manifest_fail(m, JR_ERR_EXTENSION_ABI,
                          "ABI mismatch: NULL init/shutdown/dispatch");
        return;
    }
    m->desc = d;
    m->host.abi_version = JADEER_EXTENSION_ABI_VERSION;
    m->host.struct_size = (uint32_t)sizeof(JExtHostApi);
    m->host.host_ctx = NULL;
    m->host.alloc = ext_host_alloc;
    m->host.free = ext_host_free;
    memset(&err, 0, sizeof(err));
    rc = d->init(&m->host, &user, &err);
    if (rc != JEXT_OK) {
        char msg[256];
        size_t n = 0;
        while (n < sizeof(err.message) && err.message[n] != '\0') n += 1u;
        if (n == sizeof(err.message)) n -= 1u;
        memcpy(msg, err.message, n);
        msg[n] = '\0';
        ext_manifest_failf(m, JR_ERR_EXTENSION_INIT,
                           "init failed: %s (status %ld)",
                           msg[0] != '\0' ? msg : "extension init returned non-zero",
                           (long)rc);
        return;
    }
    m->user = user;
    m->state = 1;
    m->result = JR_OK;
    m->reason[0] = '\0';
}

static void ext_unload_windows(JExtManifest* m) {
    JExtError err;
    if (m->state != 1 || m->shutdown_called) return;
    m->shutdown_called = true;
    memset(&err, 0, sizeof(err));
    if (m->desc != NULL && m->desc->shutdown != NULL) {
        (void)m->desc->shutdown(m->user, &err);
    }
}
#endif /* _WIN32 */

static bool ext_try_load(JState* s, JExtManifest* m) {
    (void)s;
    if (m->state == 1) return true;
    if (m->state == 2) return false;
#if defined(_WIN32)
    ext_load_windows(m);
#else
    ext_manifest_fail(m, JR_ERR_EXTENSION_LOAD,
                      "native extension loading is only supported on Windows x64");
#endif
    return m->state == 1;
}

/* ======================================================================== */
/* registry lookup / binding                                                 */
/* ======================================================================== */

static JExtFunctionEntry* ext_find_entry(JExtRegistry* r, const char* name,
                                         size_t len, JExtManifest** out_m) {
    size_t i;
    if (r == NULL || name == NULL || len == 0) return NULL;
    for (i = 0; i < r->manifest_count; ++i) {
        JExtManifest* m = r->manifests[i];
        uint32_t j;
        if (m->state != 1) continue;
        for (j = 0; j < m->function_count; ++j) {
            JExtFunctionEntry* e = &m->functions[j];
            if (ext_bytes_equal(name, len, e->canonical)) {
                if (out_m != NULL) *out_m = m;
                return e;
            }
        }
    }
    return NULL;
}

/* Entry of a manifest that *declares* the name but is not active (used for
 * missing-extension diagnostics only). */
static JExtFunctionEntry* ext_find_claimed(JExtRegistry* r, const char* name,
                                           size_t len, JExtManifest** out_m) {
    size_t i;
    if (r == NULL || name == NULL || len == 0) return NULL;
    for (i = 0; i < r->manifest_count; ++i) {
        JExtManifest* m = r->manifests[i];
        uint32_t j;
        if (m->module == NULL) continue;
        for (j = 0; j < m->function_count; ++j) {
            JExtFunctionEntry* e = &m->functions[j];
            if (e->canonical == NULL) continue;
            if (ext_bytes_equal(name, len, e->canonical)) {
                if (out_m != NULL) *out_m = m;
                return e;
            }
        }
    }
    return NULL;
}

static void ext_set_missing(JExtRegistry* r, const char* name, size_t len,
                            const char* detail) {
    size_t ncopy;
    if (r == NULL) return;
    ncopy = len < sizeof(r->missing_name) - 1u ? len
                                               : sizeof(r->missing_name) - 1u;
    memcpy(r->missing_name, name, ncopy);
    r->missing_name[ncopy] = '\0';
    ext_copy_reason(r->missing_detail, sizeof(r->missing_detail), detail);
}

/* ======================================================================== */
/* dispatch thunk: JValue <-> JExtValue and error mapping                    */
/* ======================================================================== */

static const char* ext_jtag_name(JTag t) {
    switch (t) {
    case JV_NULL: return "null";
    case JV_BOOL: return "bool";
    case JV_FLOAT: return "float";
    case JV_INT: return "int";
    case JV_STRING: return "String";
    case JV_ARRAY: return "Array";
    case JV_TUPLE: return "Tuple";
    case JV_DICT: return "Dictionary";
    case JV_SET: return "Set";
    case JV_OBJECT: return "Object";
    case JV_FUNCTION: return "Function";
    case JV_CALLABLE: return "Callable";
    case JV_TASK: return "Task";
    case JV_BIGINT: return "BigInt";
    case JV_BYTECODE_FN: return "bytecode-function";
    case JV_RANGE: return "Range";
    default: return "unknown";
    }
}

static const char* ext_jtag_to_expected(JTag t) {
    switch (t) {
    case JV_BOOL: return "bool";
    case JV_INT: return "i64";
    case JV_FLOAT: return "f64";
    case JV_STRING: return "String";
    default: return ext_jtag_name(t);
    }
}

/* Create a Host* throwable with message `msg` and return JR_ERR_THROWN.
 * `class_index` is an index into the frozen host class table. */
static JResult ext_throw(JState* s, size_t class_index, const char* msg,
                         size_t msg_len, JValue* out) {
    size_t mark;
    JValue cls;
    JValue str;
    JValue thr;
    if (s->builtins.slots == NULL || !s->builtins.configured ||
        !s->builtins.core) {
        return JR_ERR_BAD_STATE;
    }
    mark = j_root_mark(s);
    cls = j_host_class_at(s, class_index);
    if (cls.tag == JV_NULL) {
        j_root_restore(s, mark);
        return JR_ERR_BAD_STATE;
    }
    j_root_push(s, &cls);
    if (j_string_new(s, msg, msg_len, &str) != JR_OK) {
        j_root_restore(s, mark);
        return JR_ERR_BAD_STATE;
    }
    j_root_push(s, &str);
    thr = j_throwable_new(s, cls, str, j_value_null());
    j_root_restore(s, mark);
    *out = thr;
    return JR_ERR_THROWN;
}

/* Map a non-OK JExtStatus to (host class, message token) per contract 7.3. */
static void ext_status_map(int32_t status, size_t* cls_index,
                           const char** token) {
    switch (status) {
    case JEXT_ERR_BAD_ARG:
        *cls_index = (size_t)JHOST_CLASS_HOST_BAD_ARG;
        *token = "bad-arg";
        break;
    case JEXT_ERR_BAD_STATE:
        *cls_index = (size_t)JHOST_CLASS_HOST_BAD_STATE;
        *token = "bad-state";
        break;
    case JEXT_ERR_UNSUPPORTED:
        *cls_index = (size_t)JHOST_CLASS_HOST_BAD_ARG;
        *token = "unsupported";
        break;
    case JEXT_ERR_ENGINE:
        *cls_index = (size_t)JHOST_CLASS_HOST_ERROR;
        *token = "engine";
        break;
    case JEXT_ERR_OUT_OF_MEMORY:
        *cls_index = (size_t)JHOST_CLASS_HOST_ERROR;
        *token = "out-of-memory";
        break;
    case JEXT_ERR_INTERNAL:
        *cls_index = (size_t)JHOST_CLASS_HOST_ERROR;
        *token = "internal";
        break;
    default:
        *cls_index = (size_t)JHOST_CLASS_HOST_ERROR;
        *token = "engine";
        break;
    }
}

/* Truncate `s` to at most `cap` bytes without splitting a UTF-8 sequence. */
static size_t ext_utf8_prefix(const char* s, size_t len, size_t cap) {
    size_t n;
    if (len <= cap) return len;
    n = cap;
    while (n > 0 && (((unsigned char)s[n]) & 0xC0u) == 0x80u) n -= 1u;
    return n;
}

/* Build "<canonical>: <token>: <detail>" (<= 512 bytes) and throw a Host*
 * throwable of class `cls_index`. */
static JResult ext_throw_host(JState* s, const JExtFunctionEntry* e,
                              size_t cls_index, const char* token,
                              const char* detail, size_t detail_len,
                              JValue* out) {
    char msg[512];
    size_t pos = 0;
    size_t clen = strlen(e->canonical);
    size_t tlen;
    size_t dlen;
    tlen = strlen(token);
    if (clen > sizeof(msg) - 8u) clen = sizeof(msg) - 8u;
    memcpy(msg, e->canonical, clen);
    pos = clen;
    msg[pos++] = ':';
    msg[pos++] = ' ';
    if (pos + tlen + 2u > sizeof(msg)) tlen = sizeof(msg) - pos - 2u;
    memcpy(msg + pos, token, tlen);
    pos += tlen;
    msg[pos++] = ':';
    msg[pos++] = ' ';
    dlen = ext_utf8_prefix(detail, detail_len, sizeof(msg) - 1u - pos);
    memcpy(msg + pos, detail, dlen);
    pos += dlen;
    msg[pos] = '\0';
    return ext_throw(s, cls_index, msg, pos, out);
}

/* Map a non-OK JExtStatus to the frozen Host* class and token, then throw. */
static JResult ext_throw_status(JState* s, const JExtFunctionEntry* e,
                                int32_t status, const char* detail,
                                size_t detail_len, JValue* out) {
    size_t cls_index = 0;
    const char* token = "engine";
    ext_status_map(status, &cls_index, &token);
    return ext_throw_host(s, e, cls_index, token, detail, detail_len, out);
}

static JResult ext_dispatch_thunk(JState* s, const JValue* args, size_t argc,
                                  JValue* out) {
    JFunction* cur_fn = (JFunction*)s->native_ctx;
    JExtFunctionEntry* e = NULL;
    JExtManifest* m;
    JExtValue cargs[8];
    JExtValue ret;
    JExtError err;
    uint32_t i;
    int32_t rc;
    char detail[300];
    size_t pos;

    if (cur_fn == NULL || cur_fn->name == NULL) return JR_ERR_BAD_STATE;
    m = NULL;
    {
        /* Resolve the registry entry from the innermost native function's
         * canonical name (JState.native_ctx is the JFunction* saved/restored
         * around every native call by j_function_call / j_callable_call). */
        JExtRegistry* r = s->ext;
        size_t mi;
        JValue nm;
        const char* cname;
        size_t clen;
        nm.tag = JV_STRING;
        nm.as.ptr = cur_fn->name;
        cname = j_string_data(s, nm);
        clen = j_string_len(s, nm);
        if (r != NULL) {
            for (mi = 0; mi < r->manifest_count; ++mi) {
                JExtManifest* cand = r->manifests[mi];
                uint32_t fj;
                if (cand->state != 1) continue;
                for (fj = 0; fj < cand->function_count; ++fj) {
                    if (ext_bytes_equal(cname, clen,
                                        cand->functions[fj].canonical)) {
                        e = &cand->functions[fj];
                        break;
                    }
                }
                if (e != NULL) {
                    m = cand;
                    break;
                }
            }
        }
    }
    if (m == NULL || m->state != 1 || m->desc == NULL ||
        m->desc->dispatch == NULL) {
        return JR_ERR_BAD_STATE;
    }
    if (argc != (size_t)e->arity) {
        pos = 0;
        pos += (size_t)snprintf(detail + pos, sizeof(detail) - pos,
                                "arity mismatch: expected %lu, got %lu",
                                (unsigned long)e->arity, (unsigned long)argc);
        return ext_throw_status(s, e, JEXT_ERR_BAD_ARG, detail, pos, out);
    }
    memset(cargs, 0, sizeof(cargs));
    for (i = 0; i < e->arity; ++i) {
        uint32_t want = e->param_types[i];
        JValue v = args[i];
        cargs[i].reserved = 0u;
        switch (want) {
        case JEXT_BOOL:
            if (v.tag != JV_BOOL) goto bad_arg;
            cargs[i].tag = JEXT_BOOL;
            cargs[i].as.b = v.as.b ? 1 : 0;
            break;
        case JEXT_I64:
            if (v.tag != JV_INT) goto bad_arg;
            cargs[i].tag = JEXT_I64;
            cargs[i].as.i = v.as.i;
            break;
        case JEXT_F64:
            if (v.tag != JV_FLOAT) goto bad_arg;
            cargs[i].tag = JEXT_F64;
            cargs[i].as.f = v.as.f;
            break;
        case JEXT_STRING:
            if (v.tag != JV_STRING) goto bad_arg;
            cargs[i].tag = JEXT_STRING;
            cargs[i].as.s.data = j_string_data(s, v);
            cargs[i].as.s.len = j_string_len(s, v);
            break;
        default:
            goto bad_arg;
        }
        continue;
    bad_arg:
        pos = 0;
        pos += (size_t)snprintf(detail + pos, sizeof(detail) - pos,
                                "argument %lu: expected %s, got %s",
                                (unsigned long)(i + 1u), ext_type_name(want),
                                ext_jtag_to_expected(v.tag));
        return ext_throw_status(s, e, JEXT_ERR_BAD_ARG, detail, pos, out);
    }

    memset(&ret, 0, sizeof(ret));
    ret.tag = JEXT_VOID;
    memset(&err, 0, sizeof(err));
    rc = m->desc->dispatch(m->user, (uint32_t)(e - m->functions), cargs,
                           (uint32_t)e->arity, &ret, &err);
    if (rc != JEXT_OK) {
        size_t n = 0;
        /* err.message must be NUL-terminated inside its 256-byte buffer */
        while (n < sizeof(err.message) && err.message[n] != '\0') n += 1u;
        if (n == sizeof(err.message)) {
            return ext_throw_host(s, e, (size_t)JHOST_CLASS_HOST_ERROR,
                                  "bad-return",
                                  "err.message is not NUL-terminated", 34u, out);
        }
        return ext_throw_status(s, e, rc, err.message, n, out);
    }

    /* success: validate the returned JExtValue against the manifest type */
    if (ret.reserved != 0u) {
        return ext_throw_host(s, e, (size_t)JHOST_CLASS_HOST_ERROR,
                              "bad-return", "out.reserved != 0", 18u, out);
    }
    if (ret.tag != (uint32_t)e->ret_type) {
        pos = 0;
        pos += (size_t)snprintf(detail + pos, sizeof(detail) - pos,
                                "out.tag %lu does not match declared return type %s",
                                (unsigned long)ret.tag,
                                ext_type_name(e->ret_type));
        return ext_throw_host(s, e, (size_t)JHOST_CLASS_HOST_ERROR,
                              "bad-return", detail, pos, out);
    }
    switch (e->ret_type) {
    case JEXT_VOID:
        *out = j_value_null();
        return JR_OK;
    case JEXT_BOOL:
        *out = j_value_bool(ret.as.b != 0);
        return JR_OK;
    case JEXT_I64:
        *out = j_value_int(ret.as.i);
        return JR_OK;
    case JEXT_F64:
        *out = j_value_float(ret.as.f);
        return JR_OK;
    case JEXT_STRING: {
        JExtString js = ret.as.s;
        JValue str;
        if (js.len > 0 && js.data == NULL) {
            return ext_throw_host(s, e, (size_t)JHOST_CLASS_HOST_ERROR,
                                  "bad-return",
                                  "string data is NULL with len > 0", 33u, out);
        }
        if (js.len > 0 && !ext_utf8_valid(js.data, js.len)) {
            /* still owned by us: free the transferred buffer below */
            m->host.free(m->host.host_ctx, (void*)js.data);
            return ext_throw_host(s, e, (size_t)JHOST_CLASS_HOST_ERROR,
                                  "bad-return",
                                  "string is not valid UTF-8", 27u, out);
        }
        if (j_string_new(s, js.data == NULL ? "" : js.data, js.len, &str) !=
            JR_OK) {
            m->host.free(m->host.host_ctx, (void*)js.data);
            return JR_ERR_BAD_STATE;
        }
        m->host.free(m->host.host_ctx, (void*)js.data);
        *out = str;
        return JR_OK;
    }
    default:
        return ext_throw_host(s, e, (size_t)JHOST_CLASS_HOST_ERROR,
                              "bad-return",
                              "unsupported declared return type", 32u, out);
    }
}

/* ======================================================================== */
/* public API                                                                */
/* ======================================================================== */

JResult j_ext_discover(JState* s) {
    if (s == NULL) return JR_ERR_BAD_ARG;
    ext_discover(s);
    return JR_OK;
}

JResult j_ext_load_manifest(JState* s, const char* manifest_path) {
    JExtRegistry* r;
    char* abs;
    JExtManifest* m = NULL;
    size_t i;
    if (s == NULL || manifest_path == NULL || manifest_path[0] == '\0')
        return JR_ERR_BAD_ARG;
    r = ext_registry_get(s, true);
    ext_discover(s);
    abs = ext_full_path(manifest_path);
    if (abs == NULL) return JR_ERR_EXTENSION_LOAD;
    for (i = 0; i < r->manifest_count; ++i) {
        if (strcmp(r->manifests[i]->path, abs) == 0) {
            m = r->manifests[i];
            break;
        }
    }
    if (m == NULL) {
        if (!ext_regular_file(abs)) {
            ext_invalid_add(r, abs, "manifest not found or not a regular file");
            free(abs);
            return JR_ERR_EXTENSION_ABI;
        }
        m = ext_discover_manifest(r, abs);
        if (m == NULL) {
            free(abs);
            return JR_ERR_EXTENSION_ABI;
        }
        /* a newly added manifest may collide with an existing module */
        ext_mark_duplicate_modules(r);
    }
    free(abs);
    if (m->state == 0) (void)ext_try_load(s, m);
    return m->state == 1 ? JR_OK : (m->result != JR_OK ? m->result
                                                       : JR_ERR_EXTENSION_ABI);
}

/* Attempt to load every manifest that is still in state 0.  Idempotent. */
static void ext_load_pending(JState* s) {
    JExtRegistry* r = ext_registry_get(s, true);
    size_t i;
    if (r == NULL) return;
    for (i = 0; i < r->manifest_count; ++i) {
        JExtManifest* m = r->manifests[i];
        if (m->state == 0) (void)ext_try_load(s, m);
    }
}

JResult j_ext_load_all(JState* s) {
    if (s == NULL) return JR_ERR_BAD_ARG;
    ext_discover(s);
    ext_load_pending(s);
    return JR_OK;
}

bool j_ext_function_exists(const JState* s, const char* name, size_t len) {
    if (s == NULL) return false;
    return ext_find_entry(s->ext, name, len, NULL) != NULL;
}

bool j_ext_function_arity_for(const JState* s, const char* name, size_t len,
                              uint32_t* out_arity) {
    JExtFunctionEntry* e;
    if (s == NULL) return false;
    e = ext_find_entry(s->ext, name, len, NULL);
    if (e == NULL) return false;
    if (out_arity != NULL) *out_arity = e->arity;
    return true;
}

JValue j_ext_bind_function(JState* s, const char* name, size_t len) {
    JExtRegistry* r;
    JExtFunctionEntry* e;
    JExtManifest* m = NULL;
    JValue fn;
    JValue fname;
    size_t mark;
    if (s == NULL) return j_value_null();
    r = s->ext;
    e = ext_find_entry(r, name, len, &m);
    if (e == NULL || m == NULL) return j_value_null();
    if (e->bound) return e->handle;
    mark = j_root_mark(s);
    if (j_string_new(s, e->canonical, strlen(e->canonical), &fname) != JR_OK) {
        j_root_restore(s, mark);
        return j_value_null();
    }
    j_root_push(s, &fname);
    fn = j_function_new(s, fname, (size_t)e->arity, false, ext_dispatch_thunk);
    j_root_push(s, &fn);
    /* root the handle in the registry's GC-rooted handle buffer */
    if (r->handle_count == r->handle_cap) {
        size_t cap = r->handle_cap == 0 ? 16u : r->handle_cap * 2u;
        JValue* grown = (JValue*)realloc(r->handles, cap * sizeof(JValue));
        if (grown == NULL) ext_oom();
        r->handles = grown;
        r->handle_cap = cap;
        if (r->handles_root == 0) {
            r->handles_root = j_root_buffer(s, &r->handles, cap);
        } else {
            j_root_buffer_set(s, r->handles_root, r->handle_count);
        }
    }
    r->handles[r->handle_count++] = fn;
    j_root_buffer_set(s, r->handles_root, r->handle_count);
    e->handle = fn;
    e->bound = true;
    j_root_restore(s, mark);
    return fn;
}

size_t j_ext_loaded_count(const JState* s) {
    size_t i;
    size_t n = 0;
    JExtRegistry* r;
    if (s == NULL) return 0;
    r = s->ext;
    if (r == NULL) return 0;
    for (i = 0; i < r->manifest_count; ++i) {
        if (r->manifests[i]->state == 1) n += 1u;
    }
    return n;
}

const char* j_ext_missing_name(const JState* s) {
    if (s == NULL || s->ext == NULL) return "";
    return s->ext->missing_name;
}

const char* j_ext_missing_detail(const JState* s) {
    if (s == NULL || s->ext == NULL) return "";
    return s->ext->missing_detail;
}

/* ---- internal hooks used by bc_format.c --------------------------------- */

/* Returns true when the unknown canonical name must be reported as
 * JR_ERR_MISSING_EXTENSION (and records the diagnostics); false means the
 * caller keeps the frozen JR_ERR_MISSING_BUILTIN classification. */
bool j_ext_claim_missing(JState* s, const char* name, size_t len) {
    JExtRegistry* r;
    JExtManifest* m = NULL;
    JExtFunctionEntry* e;
    ExtBuf detail;
    bool is_std_ext_name;
    size_t i;
    if (s == NULL || name == NULL) return false;
    r = s->ext;
    e = ext_find_claimed(r, name, len, &m);
    if (e != NULL && m != NULL) {
        xb_init(&detail);
        if (m->state == 1) {
            /* loaded but the name was not found above: defensive, treat as
             * unavailable so a broken registry can never be silently OK */
            xb_puts(&detail, "declared by extension '");
            xb_puts(&detail, m->name);
            xb_puts(&detail, "' but not bound");
        } else {
            xb_puts(&detail, "declared by extension '");
            xb_puts(&detail, m->name);
            xb_puts(&detail, "': ");
            xb_puts(&detail, m->state == 2 && m->reason[0] != '\0'
                                 ? m->reason
                                 : "extension is not loaded");
        }
        ext_set_missing(r, name, len, detail.data);
        xb_free(&detail);
        return true;
    }
    is_std_ext_name = len >= 4u && memcmp(name, "std.", 4u) == 0;
    if (!is_std_ext_name) return false;
    xb_init(&detail);
    xb_puts(&detail, "no manifest declares '");
    xb_append(&detail, name, len);
    xb_puts(&detail, "' (searched: ");
    xb_puts(&detail, r != NULL && r->roots_text != NULL ? r->roots_text : "");
    if (r != NULL && r->invalid_count > 0) {
        xb_puts(&detail, "; invalid manifest ");
        xb_puts(&detail, r->invalid[0]);
        if (r->invalid_count > 1) {
            xb_appendf(&detail, " (+%lu more)",
                       (unsigned long)(r->invalid_count - 1u));
        }
    }
    xb_puts(&detail, ")");
    if (r == NULL) {
        /* no registry yet (host never asked to discover): allocate an empty
         * one so the missing-name diagnostics can still be recorded */
        r = ext_registry_get(s, true);
        if (r == NULL) return true;
    }
    ext_set_missing(r, name, len, detail.data);
    xb_free(&detail);
    (void)i;
    return true;
}

/* Release the registry at j_rt_free: call shutdown() once per successfully
 * initialised extension (load order), then free all registry memory.  The
 * DLLs stay loaded on purpose (v0 does not FreeLibrary). */
void j_ext_state_release(JState* s) {
    JExtRegistry* r;
    size_t i;
    if (s == NULL) return;
    r = s->ext;
    if (r == NULL) return;
    for (i = 0; i < r->manifest_count; ++i) {
        JExtManifest* m = r->manifests[i];
#if defined(_WIN32)
        ext_unload_windows(m);
#endif
    }
    s->ext = NULL;
    ext_registry_free(s, r);
}
