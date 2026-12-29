/* Shared helpers for the independent RN-I-B verification tests (.jbc image
 * save / load / validation / file / GC).
 *
 * Contract: docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md (frozen round 1).
 * Style follows rnia_check.h: CHECK/CHECK_C macros, main returns 0 on pass,
 * abort-class programming errors are exercised in child processes via argv
 * mode dispatch (rnib_self_aborts follows rnd_self_aborts).
 *
 * Everything here is built on the public runtime API (jadeer_rt.h). The
 * .jbc byte layout IS the frozen public contract (sections 2/3/4), so the
 * white-box image parsing/walking helpers below verify contract-level
 * structure, not implementation internals.
 *
 * Shared helpers are `static inline` so each translation unit only keeps
 * the ones it calls (no unused-function diagnostics at /W4). */
#ifndef RNIB_CHECK_H
#define RNIB_CHECK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}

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

/* ---- Frozen public constants (contract 1.1 / 1.2 / 2.4) ---- */

_Static_assert(JR_ERR_BAD_VERSION == 20 && JR_ERR_UNSERIALIZABLE == 21,
               "RN-I-B JResult codes appended at 20/21");
_Static_assert(JR_ERR_BAD_VALUE == 19 && JR_ERR_DIV_ZERO == 18,
               "pre-RN-I-B JResult tail unchanged");
_Static_assert(J_BC_FORMAT_VERSION == 1u, "image format version is 1");
_Static_assert(J_BC_MAX_IMAGE_BYTES == ((size_t)1 << 26),
               "64 MiB whole-image ceiling");
_Static_assert(J_BC_MAX_POOL == ((size_t)1 << 24), "pool ceiling");
_Static_assert(J_BC_MAX_STRING_BYTES == ((size_t)1 << 24),
               "per-string ceiling");
_Static_assert(J_BC_MAX_EX_ENTRIES == ((size_t)1 << 20),
               "per-function ex-table ceiling");
_Static_assert(sizeof(J_BC_MAGIC) == 9, "8-byte magic + NUL");
_Static_assert(sizeof(JValue) == 16, "JValue layout unchanged (P-00)");

/* ---- CHECK / CHECK_C macros (rnia_check.h style) ---- */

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

/* ---- Convenience value makers ---- */

static inline JValue rnib_str(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static inline JValue rnib_strz(JState* s, const char* text) {
    return rnib_str(s, text, strlen(text));
}

static inline JValue rnib_big_i64(JState* s, int64_t v) {
    return j_bigint_from_i64(s, v);
}

static inline JValue rnib_big(JState* s, const char* text) {
    JValue v;
    CHECK(j_bigint_parse(s, text, strlen(text), &v) == JR_OK);
    return v;
}

static inline JValue rnib_sentinel(void) {
    return j_value_float(-12345.75);
}

static inline void rnib_untouched(JValue out) {
    CHECK_C(out.tag == JV_FLOAT);
    CHECK_C(out.as.f == -12345.75);
}

static inline JValue rnib_run0(JState* s, JValue fn) {
    JValue out = rnib_sentinel();
    JResult r = j_vm_run(s, fn, NULL, 0, &out);
    if (r != JR_OK) {
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        fprintf(stderr, "CHECK failed at %s:%d: rnib_run0 got %d "
                "(last_error %d ip %llu)\n", __FILE__, __LINE__, (int)r,
                (int)err.code, (unsigned long long)err.ip);
        exit(1);
    }
    return out;
}

static inline void rnib_expect_bool(JValue v, bool expected) {
    CHECK_C(v.tag == JV_BOOL);
    CHECK_C(v.as.b == expected);
}

static inline void rnib_expect_null(JValue v) {
    if (!j_value_is_null(v)) {
        fprintf(stderr, "CHECK failed at %s:%d: expect_null got tag=%d\n",
                __FILE__, __LINE__, (int)v.tag);
        exit(1);
    }
    g_checks++;
}

static inline void rnib_expect_big_i64(JState* s, JValue v, int64_t iv) {
    CHECK_C(j_value_is_int(v));
    CHECK_C(j_bigint_fits_i64(s, v));
    int64_t got = 0;
    CHECK_C(j_bigint_to_i64(s, v, &got) == JR_OK);
    if (got != iv) {
        fprintf(stderr, "CHECK failed at %s:%d: bigint got %lld, "
                "expected %lld\n", __FILE__, __LINE__, (long long)got,
                (long long)iv);
        exit(1);
    }
    g_checks++;
}

static inline void rnib_expect_float(JValue v, double expected) {
    CHECK_C(v.tag == JV_FLOAT);
    if (!(v.as.f == expected)) {
        fprintf(stderr, "CHECK failed at %s:%d: float mismatch\n",
                __FILE__, __LINE__);
        exit(1);
    }
    g_checks++;
}

/* Run a function with arguments; asserts JR_OK and returns the result. */
static inline JValue rnib_run_args(JState* s, JValue fn, const JValue* args,
                                   size_t argc) {
    JValue out = rnib_sentinel();
    JResult r = j_vm_run(s, fn, args, argc, &out);
    if (r != JR_OK) {
        JVmErrorInfo err;
        j_vm_last_error(s, &err);
        fprintf(stderr, "CHECK failed at %s:%d: rnib_run_args got %d "
                "(last_error %d ip %llu)\n", __FILE__, __LINE__, (int)r,
                (int)err.code, (unsigned long long)err.ip);
        exit(1);
    }
    return out;
}

/* ---- Builders (the contract's "programmatic builder" channel) ---- */

/* Bytecode function with home already bound to `home`.
 * Host rooting discipline (JADEER_AUTO_GC_CONTRACT GC-S-1/S-3): the
 * helper roots the caller's home handle and constant slots, and its own
 * fresh name, across every internal allocation safe point.  The caller
 * must still root the returned handle before its next allocation. */
static inline JValue rnib_fn_home(JState* s, const char* name, size_t arity,
                                  size_t local_count, const JValue* constants,
                                  size_t const_count, const uint32_t* code,
                                  size_t code_len, JValue home) {
    size_t mark = j_root_mark(s);
    size_t ci;
    JValue nm;
    JValue fn;
    if (!j_value_is_null(home)) {
        j_root_push(s, &home);
    }
    for (ci = 0; ci < const_count; ++ci) {
        j_root_push(s, (JValue*)&constants[ci]);
    }
    nm = rnib_strz(s, name);
    j_root_push(s, &nm);
    CHECK(j_vm_function_new(s, nm, arity, local_count, constants, const_count,
                            code, code_len, &fn) == JR_OK);
    if (!j_value_is_null(home)) {
        j_vm_function_set_home(s, fn, home);
    }
    j_root_restore(s, mark);
    return fn;
}

/* Class builder with the same internal rooting for the base handle, the
 * caller's field-name slots and the fresh name. */
static inline JValue rnib_class(JState* s, const char* name, JValue base,
                                const JValue* fields, size_t n) {
    size_t mark = j_root_mark(s);
    size_t fi;
    JValue nm;
    JValue c;
    if (!j_value_is_null(base)) {
        j_root_push(s, &base);
    }
    for (fi = 0; fi < n; ++fi) {
        j_root_push(s, (JValue*)&fields[fi]);
    }
    nm = rnib_strz(s, name);
    j_root_push(s, &nm);
    c = j_class_new(s, nm, base, fields, n);
    CHECK(c.tag == JV_OBJECT);
    j_root_restore(s, mark);
    return c;
}

/* ---- LE byte helpers (images are little-endian by contract 2.2) ---- */

static inline uint32_t rnib_rd_u32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint64_t rnib_rd_u64(const unsigned char* p) {
    return (uint64_t)rnib_rd_u32(p) | ((uint64_t)rnib_rd_u32(p + 4) << 32);
}

static inline void rnib_wr_u32(unsigned char* p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static inline void rnib_wr_u64(unsigned char* p, uint64_t v) {
    rnib_wr_u32(p, (uint32_t)(v & 0xFFFFFFFFu));
    rnib_wr_u32(p + 4, (uint32_t)(v >> 32));
}

/* Independent FNV-1a 64 reference implementation (contract 2.1). */
static inline uint64_t rnib_fnv1a(const unsigned char* p, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

/* ---- Save / load wrappers ---- */

static inline void rnib_save_ok(JState* s, JValue module, char** out_bytes,
                                size_t* out_len) {
    *out_bytes = NULL;
    *out_len = 0;
    CHECK(j_bc_save(s, module, out_bytes, out_len) == JR_OK);
    CHECK(*out_bytes != NULL && *out_len >= 40);
}

static inline JValue rnib_load_ok(JState* s, const char* img, size_t len) {
    JValue module = rnib_sentinel();
    CHECK(j_bc_load(s, img, len, &module) == JR_OK);
    CHECK(module.tag == JV_OBJECT);
    return module;
}

/* Look up a module function by name (must exist).  The module handle and
 * the fresh name stay rooted across the lookup. */
static inline JValue rnib_mod_fn(JState* s, JValue mod, const char* name) {
    size_t mark = j_root_mark(s);
    JValue nm = rnib_strz(s, name);
    JValue f;
    j_root_push(s, &mod);
    j_root_push(s, &nm);
    f = j_vm_module_find_function(s, mod, nm);
    CHECK(f.tag == JV_BYTECODE_FN);
    j_root_restore(s, mark);
    return f;
}

/* Load into a throwaway fresh state; asserts the expected recoverable
 * code and the zero-side-effect promise (out sentinel untouched, no GC
 * objects survive a collection afterwards). */
static inline void rnib_expect_load(const char* img, size_t len,
                                    JResult expected) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    JValue out = rnib_sentinel();
    JResult r = j_bc_load(s, img, len, &out);
    ++g_checks;
    if (r != expected) {
        fprintf(stderr, "CHECK failed at %s:%d: j_bc_load returned %d, "
                "expected %d\n", __FILE__, __LINE__, (int)r, (int)expected);
        exit(1);
    }
    rnib_untouched(out);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- Checksum maintenance on saved images ---- */

static inline void rnib_fix_checksum(char* img, size_t len) {
    rnib_wr_u64((unsigned char*)img + len - 8,
                rnib_fnv1a((const unsigned char*)img, len - 8));
}

/* Clear flags.bit0 and drop the trailer: bit0=0 accepted form. */
static inline void rnib_strip_checksum(char* img, size_t* len) {
    rnib_wr_u32((unsigned char*)img + 12, 0u);
    *len -= 8;
}

/* ---- Pool record walker (contract 2.3 layout) ---- */

typedef struct RnibRec {
    unsigned char tag;
    uint32_t rec_off;  /* offset of the tag byte */
    uint32_t body_off; /* offset of the body (rec_off + 5) */
    uint32_t body_len;
} RnibRec;

static inline size_t rnib_walk(const char* img, size_t len, RnibRec* out,
                               size_t cap) {
    uint32_t flags = rnib_rd_u32((const unsigned char*)img + 12);
    size_t end = ((flags & 1u) != 0) ? len - 8 : len;
    uint32_t pool = rnib_rd_u32((const unsigned char*)img + 16);
    size_t pos = 32;
    size_t n = 0;
    for (uint32_t i = 0; i < pool; ++i) {
        CHECK(pos + 5 <= end);
        if (n < cap) {
            out[n].tag = (unsigned char)img[pos];
            out[n].rec_off = (uint32_t)pos;
            out[n].body_off = (uint32_t)(pos + 5);
            out[n].body_len = rnib_rd_u32((const unsigned char*)img + pos + 1);
            ++n;
        }
        pos += 5 + rnib_rd_u32((const unsigned char*)img + pos + 1);
    }
    CHECK(pos == end);
    return n;
}

/* Find the first pool record with the given tag (and, for OBJECT records,
 * the given subtype byte when sub >= 0). Returns the record index into recs
 * or (size_t)-1. */
static inline size_t rnib_find(const RnibRec* recs, size_t n,
                               const char* img, unsigned char tag, int sub) {
    for (size_t i = 0; i < n; ++i) {
        if (recs[i].tag != tag) continue;
        if (tag == 0x09) {
            if (recs[i].body_len < 1) continue;
            if ((int)(unsigned char)img[recs[i].body_off] != sub) continue;
        }
        return i;
    }
    return (size_t)-1;
}

/* ---- Hand-built image assembly (contract section 11: handwritten image
 * bytes are the legitimate authoring channel for negatives) ---- */

typedef struct RnibHandRec {
    unsigned char tag;
    const unsigned char* body;
    uint32_t bl;
} RnibHandRec;

typedef struct RnibHandOpts {
    uint32_t version;      /* normally J_BC_FORMAT_VERSION */
    uint32_t flags;        /* normally 1 (checksum present) */
    uint32_t reserved0;    /* normally 0 */
    uint32_t reserved1;    /* normally 0 */
    uint32_t pool_count;   /* 0 = record count */
    uint32_t root_index;
    int with_checksum;     /* append/verify trailer */
} RnibHandOpts;

static inline RnibHandOpts rnib_hand_opts(uint32_t root_index) {
    RnibHandOpts o;
    o.version = J_BC_FORMAT_VERSION_3;
    o.flags = 1u;
    o.reserved0 = 0;
    o.reserved1 = 0;
    o.pool_count = 0;
    o.root_index = root_index;
    o.with_checksum = 1;
    return o;
}

static inline char* rnib_hand_image(const RnibHandRec* recs, size_t nrec,
                                    RnibHandOpts o, size_t* out_len) {
    uint32_t pool = (o.pool_count != 0) ? o.pool_count : (uint32_t)nrec;
    size_t len = 32;
    for (size_t i = 0; i < nrec; ++i) {
        len += 5 + recs[i].bl;
    }
    if (o.flags & 1u) len += 8;
    char* img = (char*)malloc(len);
    CHECK(img != NULL);
    memset(img, 0, len);
    memcpy(img, J_BC_MAGIC, 8);
    rnib_wr_u32((unsigned char*)img + 8, o.version);
    rnib_wr_u32((unsigned char*)img + 12, o.flags);
    rnib_wr_u32((unsigned char*)img + 16, pool);
    rnib_wr_u32((unsigned char*)img + 20, o.root_index);
    rnib_wr_u32((unsigned char*)img + 24, o.reserved0);
    rnib_wr_u32((unsigned char*)img + 28, o.reserved1);
    size_t pos = 32;
    for (size_t i = 0; i < nrec; ++i) {
        img[pos] = (char)recs[i].tag;
        rnib_wr_u32((unsigned char*)img + pos + 1, recs[i].bl);
        if (recs[i].bl != 0) {
            memcpy(img + pos + 5, recs[i].body, recs[i].bl);
        }
        pos += 5 + recs[i].bl;
    }
    if (o.flags & 1u) {
        rnib_wr_u64((unsigned char*)img + pos,
                    rnib_fnv1a((const unsigned char*)img, pos));
        pos += 8;
    }
    CHECK(pos == len);
    *out_len = len;
    return img;
}

/* ---- Body builders for hand images ---- */

/* STRING record body: u32 nbytes + raw bytes. */
static inline unsigned char* rnib_body_string(const char* bytes, size_t n,
                                              uint32_t* bl) {
    unsigned char* b = (unsigned char*)malloc(4 + n);
    CHECK(b != NULL);
    rnib_wr_u32(b, (uint32_t)n);
    if (n != 0) memcpy(b + 4, bytes, n);
    *bl = (uint32_t)(4 + n);
    return b;
}

/* NULL record body (empty). */
static inline unsigned char* rnib_body_null(uint32_t* bl) {
    unsigned char* b = (unsigned char*)malloc(1);
    CHECK(b != NULL);
    *bl = 0;
    return b;
}

/* BOOL record body. */
static inline unsigned char* rnib_body_bool(unsigned v, uint32_t* bl) {
    unsigned char* b = (unsigned char*)malloc(1);
    CHECK(b != NULL);
    b[0] = (unsigned char)v;
    *bl = 1;
    return b;
}

/* FLOAT record body (raw IEEE bit pattern). */
static inline unsigned char* rnib_body_float(uint64_t bits, uint32_t* bl) {
    unsigned char* b = (unsigned char*)malloc(8);
    CHECK(b != NULL);
    rnib_wr_u64(b, bits);
    *bl = 8;
    return b;
}

/* BIGINT record body: sign + nlimbs LE limbs. */
static inline unsigned char* rnib_body_bigint(unsigned sign,
                                              const uint32_t* limbs,
                                              uint32_t nlimbs, uint32_t* bl) {
    unsigned char* b = (unsigned char*)malloc(5 + (size_t)nlimbs * 4);
    CHECK(b != NULL);
    b[0] = (unsigned char)sign;
    rnib_wr_u32(b + 1, nlimbs);
    for (uint32_t i = 0; i < nlimbs; ++i) {
        rnib_wr_u32(b + 5 + 4 * i, limbs[i]);
    }
    *bl = 5 + nlimbs * 4;
    return b;
}

/* ARRAY/TUPLE/SET record body: u32 n + n refs. */
static inline unsigned char* rnib_body_refs(unsigned char tag, const uint32_t* ref,
                                            uint32_t n, uint32_t* bl) {
    (void)tag;
    unsigned char* b = (unsigned char*)malloc(4 + (size_t)n * 4);
    CHECK(b != NULL);
    rnib_wr_u32(b, n);
    for (uint32_t i = 0; i < n; ++i) {
        rnib_wr_u32(b + 4 + 4 * i, ref[i]);
    }
    *bl = 4 + n * 4;
    return b;
}

/* DICT record body: u32 n + n pairs. */
static inline unsigned char* rnib_body_dict(const uint32_t* kv, uint32_t n,
                                            uint32_t* bl) {
    unsigned char* b = (unsigned char*)malloc(4 + (size_t)n * 8);
    CHECK(b != NULL);
    rnib_wr_u32(b, n);
    for (uint32_t i = 0; i < n; ++i) {
        rnib_wr_u32(b + 4 + 8 * i, kv[2 * i]);
        rnib_wr_u32(b + 8 + 8 * i, kv[2 * i + 1]);
    }
    *bl = 4 + n * 8;
    return b;
}

/* MODULE record body (subtype 0x03): name + fns + global name refs. */
static inline unsigned char* rnib_body_module(uint32_t name_ref,
                                              const uint32_t* fns,
                                              uint32_t nfn,
                                              const uint32_t* globals,
                                              uint32_t nglob, uint32_t* bl) {
    unsigned char* b = (unsigned char*)malloc(1 + 4 + 4 + (size_t)nfn * 4 + 4 +
                                              (size_t)nglob * 4);
    CHECK(b != NULL);
    b[0] = 0x03;
    rnib_wr_u32(b + 1, name_ref);
    rnib_wr_u32(b + 5, nfn);
    for (uint32_t i = 0; i < nfn; ++i) {
        rnib_wr_u32(b + 9 + 4 * i, fns[i]);
    }
    rnib_wr_u32(b + 9 + 4 * (size_t)nfn, nglob);
    for (uint32_t i = 0; i < nglob; ++i) {
        rnib_wr_u32(b + 13 + 4 * (size_t)nfn + 4 * i, globals[i]);
    }
    *bl = (uint32_t)(13 + 4 * (size_t)nfn + 4 * (size_t)nglob);
    return b;
}

/* Minimal valid module body (name ref, no fns, no globals). */
static inline unsigned char* rnib_nmodule_body(uint32_t name_ref,
                                               uint32_t* bl);

/* Minimal valid class body (name ref, no base, no fields, given flags). */
static inline unsigned char* rnib_nclass_body(uint32_t name_ref,
                                              unsigned flags, uint32_t* bl);

/* CLASS record body (subtype 0x01). */
static inline unsigned char* rnib_body_class(uint32_t name_ref,
                                             uint32_t base_ref,
                                             const uint32_t* fields,
                                             uint32_t nfields, unsigned flags,
                                             const uint32_t* traits,
                                             uint32_t ntraits,
                                             const uint32_t* ifaces,
                                             uint32_t nifaces,
                                             const uint32_t* methods,
                                             uint32_t nmethods,
                                             const uint32_t* statics,
                                             uint32_t nstatics, uint32_t* bl) {
    size_t cap = 1 + 4 * 3 + (size_t)nfields * 4 + 1 + 4 * 4 +
                 (size_t)nmethods * 8 + (size_t)nstatics * 4 + 16;
    unsigned char* b = (unsigned char*)malloc(cap);
    CHECK(b != NULL);
    size_t pos = 0;
    b[pos++] = 0x01;
    rnib_wr_u32(b + pos, name_ref); pos += 4;
    rnib_wr_u32(b + pos, base_ref); pos += 4;
    rnib_wr_u32(b + pos, nfields); pos += 4;
    for (uint32_t i = 0; i < nfields; ++i) {
        rnib_wr_u32(b + pos, fields[i]); pos += 4;
    }
    b[pos++] = (unsigned char)flags;
    rnib_wr_u32(b + pos, ntraits); pos += 4;
    for (uint32_t i = 0; i < ntraits; ++i) {
        rnib_wr_u32(b + pos, traits[i]); pos += 4;
    }
    rnib_wr_u32(b + pos, nifaces); pos += 4;
    for (uint32_t i = 0; i < nifaces; ++i) {
        rnib_wr_u32(b + pos, ifaces[i]); pos += 4;
    }
    rnib_wr_u32(b + pos, nmethods); pos += 4;
    for (uint32_t i = 0; i < nmethods; ++i) {
        rnib_wr_u32(b + pos, methods[2 * i]); pos += 4;
        rnib_wr_u32(b + pos, methods[2 * i + 1]); pos += 4;
    }
    rnib_wr_u32(b + pos, nstatics); pos += 4;
    for (uint32_t i = 0; i < nstatics; ++i) {
        rnib_wr_u32(b + pos, statics[i]); pos += 4;
    }
    *bl = (uint32_t)pos;
    return b;
}

/* Minimal valid module body (name ref, no fns, no globals). */
static inline unsigned char* rnib_nmodule_body(uint32_t name_ref,
                                               uint32_t* bl) {
    return rnib_body_module(name_ref, NULL, 0, NULL, 0, bl);
}

/* Minimal valid class body (name ref, no base, no fields, given flags). */
static inline unsigned char* rnib_nclass_body(uint32_t name_ref,
                                              unsigned flags, uint32_t* bl) {
    return rnib_body_class(name_ref, 0xFFFFFFFFu, NULL, 0, flags, NULL, 0,
                           NULL, 0, NULL, 0, NULL, 0, bl);
}

/* THROWABLE record body (subtype 0x02). */
static inline unsigned char* rnib_body_throwable(uint32_t cls_ref,
                                                 uint32_t msg_ref,
                                                 uint32_t cause_ref,
                                                 uint32_t* bl) {
    unsigned char* b = (unsigned char*)malloc(13);
    CHECK(b != NULL);
    b[0] = 0x02;
    rnib_wr_u32(b + 1, cls_ref);
    rnib_wr_u32(b + 5, msg_ref);
    rnib_wr_u32(b + 9, cause_ref);
    *bl = 13;
    return b;
}

/* INSTANCE record body (subtype 0x04). */
static inline unsigned char* rnib_body_instance(uint32_t cls_ref,
                                                const uint32_t* fields,
                                                uint32_t nfields,
                                                uint32_t* bl) {
    unsigned char* b = (unsigned char*)malloc(9 + (size_t)nfields * 4);
    CHECK(b != NULL);
    b[0] = 0x04;
    rnib_wr_u32(b + 1, cls_ref);
    rnib_wr_u32(b + 5, nfields);
    for (uint32_t i = 0; i < nfields; ++i) {
        rnib_wr_u32(b + 9 + 4 * i, fields[i]);
    }
    *bl = 9 + nfields * 4;
    return b;
}

/* FUNCTION record body (tag 0x0A; contract 4.5 + the trailing
 * super_target ref when flags.bit2 is set). */
static inline unsigned char* rnib_body_fn(uint32_t name_ref, uint32_t arity,
                                          uint32_t local_count,
                                          const uint32_t* consts,
                                          uint32_t nconst,
                                          const uint32_t* code, uint32_t ncode,
                                          const uint32_t* lines, int has_line,
                                          const uint32_t* ex, uint32_t nex,
                                          int has_super, uint32_t super_ref,
                                          uint32_t* bl) {
    unsigned flags = 0;
    if (has_line) flags |= 2u;
    if (has_super) flags |= 4u;
    size_t cap = 4 * 4 + 1 + 4 + (size_t)nconst * 4 + 4 +
                 (size_t)ncode * 4 * (has_line ? 2 : 1) + 4 +
                 (size_t)nex * 20 + 4 + 16;
    unsigned char* b = (unsigned char*)malloc(cap);
    CHECK(b != NULL);
    size_t pos = 0;
    rnib_wr_u32(b + pos, name_ref); pos += 4;
    rnib_wr_u32(b + pos, arity); pos += 4;
    rnib_wr_u32(b + pos, local_count); pos += 4;
    b[pos++] = (unsigned char)flags;
    rnib_wr_u32(b + pos, nconst); pos += 4;
    for (uint32_t i = 0; i < nconst; ++i) {
        rnib_wr_u32(b + pos, consts[i]); pos += 4;
    }
    rnib_wr_u32(b + pos, ncode); pos += 4;
    for (uint32_t i = 0; i < ncode; ++i) {
        rnib_wr_u32(b + pos, code[i]); pos += 4;
    }
    if (has_line) {
        for (uint32_t i = 0; i < ncode; ++i) {
            rnib_wr_u32(b + pos, lines[i]); pos += 4;
        }
    }
    rnib_wr_u32(b + pos, nex); pos += 4;
    for (uint32_t i = 0; i < nex; ++i) {
        for (uint32_t k = 0; k < 5; ++k) {
            rnib_wr_u32(b + pos, ex[5 * i + k]); pos += 4;
        }
    }
    if (has_super) {
        rnib_wr_u32(b + pos, super_ref); pos += 4;
    }
    *bl = (uint32_t)pos;
    return b;
}

/* ---- Abort-in-child-process harness (rnd_check.h style) ---- */

static inline void rnib_quiet_abort(void) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
}

static inline bool rnib_self_aborts(const char* argv0, const char* mode) {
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

static inline void rnib_expect_aborts(const char* argv0,
                                      const char* const* modes,
                                      size_t nmodes, const char* what) {
    for (size_t i = 0; i < nmodes; ++i) {
        if (!rnib_self_aborts(argv0, modes[i])) {
            fprintf(stderr, "expected abort for %s mode '%s'\n", what,
                    modes[i]);
            CHECK(false);
        }
        g_checks++;
    }
}

static inline int rnib_report(const char* name) {
    printf("%-24s OK (%d checks)\n", name, g_checks);
    return 0;
}

/* State teardown: restore roots, reclaim everything, free. In suites that
 * only load/save (no long-lived side graphs) the post-collect object count
 * must return to the pre-test baseline of zero. */
static inline void rnib_state_free_checked(JState* s, size_t mark) {
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

#endif /* RNIB_CHECK_H */
