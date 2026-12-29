#include "runtime_internal.h"
#include "platform.h"
#include "host_builtins.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* RN-I-B: .jbc bytecode image save / load / validation.
 *
 * The image format is frozen by docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md.
 * All serialization state here is plain malloc memory: saving never creates a
 * GC object or triggers a collection, and load phase 1 performs no GC
 * allocation at all.  Load phase 2 builds the graph in dependency order and
 * keeps every constructed object on the root stack while allocations may
 * trigger stress collections.
 *
 * One layout point is implicit in the contract: a function record with
 * flags.bit2 (has_super_target) carries one trailing u32 super_target class ref
 * after the exception-table entries.  Every other function field is laid out
 * exactly as listed in contract 4.5.
 */

/* ======================================================================== */
/* Small byte helpers                                                        */
/* ======================================================================== */

static uint32_t bc_rd_u32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t bc_rd_u64(const unsigned char* p) {
    return (uint64_t)bc_rd_u32(p) | ((uint64_t)bc_rd_u32(p + 4) << 32);
}

static void bc_wr_u32(unsigned char* p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static void bc_wr_u64(unsigned char* p, uint64_t v) {
    bc_wr_u32(p, (uint32_t)(v & 0xFFFFFFFFu));
    bc_wr_u32(p + 4, (uint32_t)(v >> 32));
}

static uint64_t bc_fnv1a(const unsigned char* p, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

/* Strict RFC 3629 UTF-8 validation, same rules as j_string_new. */
static bool bc_utf8_valid(const unsigned char* p, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = p[i];
        if (c <= 0x7Fu) {
            ++i;
            continue;
        }
        if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1 >= len || (p[i + 1] & 0xC0u) != 0x80u) return false;
            i += 2;
            continue;
        }
        if (c == 0xE0u) {
            if (i + 2 >= len || p[i + 1] < 0xA0u || p[i + 1] > 0xBFu ||
                (p[i + 2] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
            continue;
        }
        if ((c >= 0xE1u && c <= 0xECu) || c == 0xEEu || c == 0xEFu) {
            if (i + 2 >= len || (p[i + 1] & 0xC0u) != 0x80u ||
                (p[i + 2] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c == 0xEDu) {
            if (i + 2 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x9Fu ||
                (p[i + 2] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c == 0xF0u) {
            if (i + 3 >= len || p[i + 1] < 0x90u || p[i + 1] > 0xBFu ||
                (p[i + 2] & 0xC0u) != 0x80u ||
                (p[i + 3] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
            continue;
        }
        if (c >= 0xF1u && c <= 0xF3u) {
            if (i + 3 >= len || (p[i + 1] & 0xC0u) != 0x80u ||
                (p[i + 2] & 0xC0u) != 0x80u ||
                (p[i + 3] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
            continue;
        }
        if (c == 0xF4u) {
            if (i + 3 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x8Fu ||
                (p[i + 2] & 0xC0u) != 0x80u ||
                (p[i + 3] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

/* Textual path-key rule identical to the RN-G fs wrappers. */
static bool bc_text_key_valid(const char* bytes, size_t len) {
    if (len == 0 || len > J_PLATFORM_MAX_TEXT_BYTES) return false;
    if (bytes == NULL) return false;
    if (memchr(bytes, '\0', len) != NULL) return false;
    return bc_utf8_valid((const unsigned char*)bytes, len);
}

/* ---- Growable byte buffer (malloc only) ---- */

typedef struct BcBuf {
    unsigned char* data;
    size_t len;
    size_t cap;
} BcBuf;

static void bc_buf_reserve(BcBuf* b, size_t extra) {
    if (extra > SIZE_MAX - b->len) j_rt_oom();
    size_t need = b->len + extra;
    if (need <= b->cap) return;
    size_t cap = (b->cap == 0) ? 256 : b->cap;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    unsigned char* p = (unsigned char*)realloc(b->data, cap);
    if (p == NULL) j_rt_oom();
    b->data = p;
    b->cap = cap;
}

static void bc_buf_put(BcBuf* b, const void* src, size_t n) {
    if (n == 0) return;
    bc_buf_reserve(b, n);
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void bc_buf_u8(BcBuf* b, unsigned v) {
    unsigned char c = (unsigned char)v;
    bc_buf_put(b, &c, 1);
}

static void bc_buf_u32(BcBuf* b, uint32_t v) {
    unsigned char t[4];
    bc_wr_u32(t, v);
    bc_buf_put(b, t, 4);
}

static void bc_buf_u64(BcBuf* b, uint64_t v) {
    unsigned char t[8];
    bc_wr_u64(t, v);
    bc_buf_put(b, t, 8);
}

static void bc_buf_patch_u32(BcBuf* b, size_t pos, uint32_t v) {
    bc_wr_u32(b->data + pos, v);
}

/* ======================================================================== */
/* SAVE                                                                      */
/* ======================================================================== */

enum BcSaveKind {
    BCK_STRING = 0,
    BCK_BIGINT,
    BCK_ARRAY,
    BCK_TUPLE,
    BCK_DICT,
    BCK_SET,
    BCK_CLASS,
    BCK_THROWABLE,
    BCK_MODULE,
    BCK_INSTANCE,
    BCK_FUNCTION,
    BCK_HOST_BUILTIN,
    BCK_HOST_CLASS
};

typedef struct BcSaveNode {
    void* ptr;
    uint8_t kind;
    uint8_t plan;
    uint8_t emitted;
    uint32_t pool_index;
} BcSaveNode;

typedef struct BcPtrMap {
    void** keys;      /* NULL = empty slot; valid GC pointers are non-NULL */
    uint32_t* vals;   /* node id */
    size_t cap;
    size_t len;
} BcPtrMap;

typedef struct BcSaveCtx {
    JState* s;
    void* root_module;
    BcSaveNode* nodes;
    size_t node_len;
    size_t node_cap;
    BcPtrMap map;
    size_t emit_index;
    bool has_host;   /* RN-J: closure references a HOST_* record -> v2 */
} BcSaveCtx;

static size_t bc_ptr_hash(const void* p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 33;
    x *= UINT64_C(0xff51afd7ed558ccd);
    x ^= x >> 33;
    x *= UINT64_C(0xc4ceb9fe1a85ec53);
    x ^= x >> 33;
    return (size_t)x;
}

static void bc_map_init(BcPtrMap* m) {
    m->cap = 64;
    m->len = 0;
    m->keys = (void**)calloc(m->cap, sizeof(void*));
    m->vals = (uint32_t*)malloc(m->cap * sizeof(uint32_t));
    if (m->keys == NULL || m->vals == NULL) j_rt_oom();
}

static void bc_map_free(BcPtrMap* m) {
    free(m->keys);
    free(m->vals);
    m->keys = NULL;
    m->vals = NULL;
    m->cap = 0;
    m->len = 0;
}

static bool bc_map_get(const BcPtrMap* m, const void* key, size_t* out) {
    size_t mask = m->cap - 1;
    size_t i = bc_ptr_hash(key) & mask;
    for (;;) {
        if (m->keys[i] == NULL) return false;
        if (m->keys[i] == key) {
            *out = (size_t)m->vals[i];
            return true;
        }
        i = (i + 1) & mask;
    }
}

static void bc_map_put(BcPtrMap* m, void* key, uint32_t val) {
    if (m->len * 10 >= m->cap * 7) {
        size_t new_cap = m->cap * 2;
        void** nk = (void**)calloc(new_cap, sizeof(void*));
        uint32_t* nv = (uint32_t*)malloc(new_cap * sizeof(uint32_t));
        if (nk == NULL || nv == NULL) j_rt_oom();
        for (size_t i = 0; i < m->cap; ++i) {
            if (m->keys[i] == NULL) continue;
            size_t j = bc_ptr_hash(m->keys[i]) & (new_cap - 1);
            while (nk[j] != NULL) j = (j + 1) & (new_cap - 1);
            nk[j] = m->keys[i];
            nv[j] = m->vals[i];
        }
        free(m->keys);
        free(m->vals);
        m->keys = nk;
        m->vals = nv;
        m->cap = new_cap;
    }
    {
        size_t mask = m->cap - 1;
        size_t i = bc_ptr_hash(key) & mask;
        while (m->keys[i] != NULL && m->keys[i] != key) {
            i = (i + 1) & mask;
        }
        if (m->keys[i] == NULL) m->len++;
        m->keys[i] = key;
        m->vals[i] = val;
    }
}

static JValue bc_strv(const void* p) {
    JValue v;
    v.tag = JV_STRING;
    v.as.ptr = (void*)p;
    return v;
}

static JValue bc_objv(const void* p) {
    JValue v;
    v.tag = JV_OBJECT;
    v.as.ptr = (void*)p;
    return v;
}

static JValue bc_bytecodev(const void* p) {
    JValue v;
    v.tag = JV_BYTECODE_FN;
    v.as.ptr = (void*)p;
    return v;
}

static size_t bc_save_child_count(const BcSaveNode* n) {
    switch (n->kind) {
    case BCK_STRING:
    case BCK_BIGINT:
        return 0;
    case BCK_ARRAY:
        return ((const JArray*)n->ptr)->len;
    case BCK_TUPLE:
        return ((const JTuple*)n->ptr)->len;
    case BCK_DICT:
        return ((const JDict*)n->ptr)->len * 2;
    case BCK_SET:
        return ((const JSet*)n->ptr)->len;
    case BCK_CLASS: {
        const JClass* c = (const JClass*)n->ptr;
        return 1 + (c->base != NULL ? 1 : 0) + c->own_field_count +
               c->trait_count + c->interface_count + c->method_count * 2 +
               c->static_count;
    }
    case BCK_THROWABLE: {
        const JThrowable* t = (const JThrowable*)n->ptr;
        return 1 + (t->message != NULL ? 1 : 0) +
               (t->cause.tag != JV_NULL ? 1 : 0);
    }
    case BCK_MODULE: {
        const JModule* m = (const JModule*)n->ptr;
        return 1 + m->function_count + m->global_count;
    }
    case BCK_INSTANCE: {
        const JObject* o = (const JObject*)n->ptr;
        return 1 + o->class->field_count;
    }
    case BCK_FUNCTION: {
        const JBytecodeFunction* f = (const JBytecodeFunction*)n->ptr;
        return 1 + f->const_count +
               (f->super_target.tag != JV_NULL ? 1 : 0);
    }
    case BCK_HOST_BUILTIN:
    case BCK_HOST_CLASS:
        return 1; /* the bound handle's name STRING record */
    default:
        break;
    }
    return 0;
}

static JValue bc_save_child(const BcSaveNode* n, size_t i) {
    switch (n->kind) {
    case BCK_ARRAY: {
        const JArray* a = (const JArray*)n->ptr;
        return a->items[i];
    }
    case BCK_TUPLE: {
        const JTuple* t = (const JTuple*)n->ptr;
        return t->items[i];
    }
    case BCK_DICT: {
        const JDict* d = (const JDict*)n->ptr;
        size_t e = i / 2;
        return ((i % 2) == 0) ? d->entries[e].key : d->entries[e].value;
    }
    case BCK_SET: {
        const JSet* st = (const JSet*)n->ptr;
        return st->entries[i].key;
    }
    case BCK_CLASS: {
        const JClass* c = (const JClass*)n->ptr;
        if (i == 0) return bc_strv(c->name);
        size_t k = i - 1;
        if (c->base != NULL) {
            if (k == 0) return bc_objv(c->base);
            k--;
        }
        if (k < c->own_field_count) return bc_strv(c->own_field_names[k]);
        k -= c->own_field_count;
        if (k < c->trait_count) return bc_strv(c->trait_names[k]);
        k -= c->trait_count;
        if (k < c->interface_count) return bc_objv(c->interfaces[k]);
        k -= c->interface_count;
        if (k < c->method_count * 2) {
            size_t m = k / 2;
            return ((k % 2) == 0) ? bc_strv(c->method_names[m])
                                  : c->method_fns[m];
        }
        k -= c->method_count * 2;
        return bc_strv(c->static_names[k]);
    }
    case BCK_THROWABLE: {
        const JThrowable* t = (const JThrowable*)n->ptr;
        if (i == 0) return bc_objv(t->cls);
        size_t k = i - 1;
        if (t->message != NULL) {
            if (k == 0) return bc_strv(t->message);
            k--;
        }
        return t->cause;
    }
    case BCK_MODULE: {
        const JModule* m = (const JModule*)n->ptr;
        if (i == 0) return bc_strv(m->name);
        size_t k = i - 1;
        if (k < m->function_count) return m->functions[k];
        k -= m->function_count;
        return bc_strv(m->global_names[k]);
    }
    case BCK_INSTANCE: {
        const JObject* o = (const JObject*)n->ptr;
        if (i == 0) return bc_objv(o->class);
        return o->fields[i - 1];
    }
    case BCK_FUNCTION: {
        const JBytecodeFunction* f = (const JBytecodeFunction*)n->ptr;
        if (i == 0) return bc_strv(f->name);
        size_t k = i - 1;
        if (k < f->const_count) return f->constants[k];
        return f->super_target;
    }
    case BCK_HOST_BUILTIN: {
        const JFunction* f = (const JFunction*)n->ptr;
        return bc_strv(f->name);
    }
    case BCK_HOST_CLASS: {
        const JClass* c = (const JClass*)n->ptr;
        return bc_strv(c->name);
    }
    default:
        break;
    }
    return j_value_null();
}

/* Node-local representability check; child values are checked by discovery. */
static bool bc_save_node_ok(const BcSaveCtx* c, const BcSaveNode* n) {
    switch (n->kind) {
    case BCK_STRING: {
        const JString* str = (const JString*)n->ptr;
        if (str->data == NULL && str->byte_len != 0) return false;
        return str->byte_len <= J_BC_MAX_STRING_BYTES;
    }
    case BCK_BIGINT: {
        const JBigInt* b = (const JBigInt*)n->ptr;
        return b->limbs != NULL && b->nlimbs >= 1 &&
               b->nlimbs <= J_BIGINT_MAX_LIMBS &&
               (b->sign == 0 || b->sign == 1);
    }
    case BCK_ARRAY: {
        const JArray* a = (const JArray*)n->ptr;
        return a->len <= UINT32_MAX;
    }
    case BCK_TUPLE: {
        const JTuple* t = (const JTuple*)n->ptr;
        return t->len <= UINT32_MAX;
    }
    case BCK_DICT: {
        const JDict* d = (const JDict*)n->ptr;
        return d->len <= UINT32_MAX / 2;
    }
    case BCK_SET: {
        const JSet* st = (const JSet*)n->ptr;
        return st->len <= UINT32_MAX;
    }
    case BCK_CLASS: {
        const JClass* cl = (const JClass*)n->ptr;
        if (cl->name == NULL) return false;
        if (cl->own_field_count > 0xFFFFFFu ||
            cl->field_count > 0xFFFFFFu || cl->method_count > 0xFFFFFFu ||
            cl->static_count > 0xFFFFFFu || cl->trait_count > 0xFFFFFFu ||
            cl->interface_count > 0xFFFFFFu) {
            return false;
        }
        return true;
    }
    case BCK_THROWABLE: {
        const JThrowable* t = (const JThrowable*)n->ptr;
        return t->cls != NULL;
    }
    case BCK_MODULE: {
        const JModule* m = (const JModule*)n->ptr;
        if ((void*)m != c->root_module) return false;
        if (m->name == NULL) return false;
        return m->function_count <= 0xFFFFFFu &&
               m->global_count <= 0xFFFFFFu;
    }
    case BCK_INSTANCE: {
        const JObject* o = (const JObject*)n->ptr;
        return o->class != NULL && o->class->field_count <= 0xFFFFFFu;
    }
    case BCK_FUNCTION: {
        const JBytecodeFunction* f = (const JBytecodeFunction*)n->ptr;
        if (f->home.tag != JV_OBJECT || f->home.as.ptr != c->root_module) {
            return false;
        }
        if (f->name == NULL) return false;
        if (f->arity > 0xFFFFFFu || f->local_count > 0xFFFFFFu ||
            f->local_count < f->arity || f->const_count > 0xFFFFFFu ||
            f->code_len > 0x1000000u ||
            f->ex_count > J_BC_MAX_EX_ENTRIES) {
            return false;
        }
        if (f->code_len > 0 && f->code == NULL) return false;
        if (f->const_count > 0 && f->constants == NULL) return false;
        if (f->ex_count > 0 && f->ex_table == NULL) return false;
        return true;
    }
    case BCK_HOST_BUILTIN: {
        const JFunction* f = (const JFunction*)n->ptr;
        return f->name != NULL;
    }
    case BCK_HOST_CLASS: {
        const JClass* cl = (const JClass*)n->ptr;
        return cl->name != NULL;
    }
    default:
        break;
    }
    return true;
}

static JResult bc_save_discover(BcSaveCtx* c, JValue v) {
    /* JV_INT is a scalar: emitted per occurrence as a 0x03 record
     * (immediates have no identity, so there is nothing to dedupe). */
    if (v.tag == JV_NULL || v.tag == JV_BOOL || v.tag == JV_FLOAT ||
        v.tag == JV_INT) {
        return JR_OK;
    }
    int kind;
    switch (v.tag) {
    case JV_BIGINT:
        kind = BCK_BIGINT;
        break;
    case JV_STRING:
        kind = BCK_STRING;
        break;
    case JV_ARRAY:
        kind = BCK_ARRAY;
        break;
    case JV_TUPLE:
        kind = BCK_TUPLE;
        break;
    case JV_DICT:
        kind = BCK_DICT;
        break;
    case JV_SET:
        kind = BCK_SET;
        break;
    case JV_BYTECODE_FN:
        kind = BCK_FUNCTION;
        break;
    case JV_FUNCTION: {
        size_t hit = 0;
        if (v.as.ptr == NULL ||
            !j_host_reverse_builtin(c->s, v.as.ptr, &hit)) {
            return JR_ERR_UNSERIALIZABLE;
        }
        c->has_host = true;
        kind = BCK_HOST_BUILTIN;
        break;
    }
    case JV_OBJECT: {
        if (v.as.ptr == NULL) return JR_ERR_UNSERIALIZABLE;
        JObjKind k = (JObjKind)((JGcObject*)v.as.ptr)->kind;
        if (k == OBJ_CLASS) {
            size_t hit = 0;
            if (j_host_reverse_class(c->s, v.as.ptr, &hit)) {
                c->has_host = true;
                kind = BCK_HOST_CLASS;
            } else {
                kind = BCK_CLASS;
            }
        } else if (k == OBJ_THROWABLE) {
            kind = BCK_THROWABLE;
        } else if (k == OBJ_MODULE) {
            if (v.as.ptr != c->root_module) return JR_ERR_UNSERIALIZABLE;
            kind = BCK_MODULE;
        } else if (k == OBJ_OBJECT) {
            kind = BCK_INSTANCE;
        } else {
            /* OBJ_METHOD and every other object kind cannot be serialized. */
            return JR_ERR_UNSERIALIZABLE;
        }
        break;
    }
    default:
        /* JV_CALLABLE / JV_TASK, JV_RANGE (t4: Range values are not
         * serializable into .jbc, like callables/tasks) and unknown tags. */
        return JR_ERR_UNSERIALIZABLE;
    }
    if (v.as.ptr == NULL) return JR_ERR_UNSERIALIZABLE;
    {
        size_t found = 0;
        if (bc_map_get(&c->map, v.as.ptr, &found)) return JR_OK;
    }
    if (c->node_len == c->node_cap) {
        size_t new_cap = (c->node_cap == 0) ? 64 : c->node_cap * 2;
        BcSaveNode* grown =
            (BcSaveNode*)realloc(c->nodes, new_cap * sizeof(BcSaveNode));
        if (grown == NULL) j_rt_oom();
        c->nodes = grown;
        c->node_cap = new_cap;
    }
    {
        size_t id = c->node_len++;
        BcSaveNode* n = &c->nodes[id];
        n->ptr = v.as.ptr;
        n->kind = (uint8_t)kind;
        n->plan = 0;
        n->emitted = 0;
        n->pool_index = 0;
        bc_map_put(&c->map, v.as.ptr, (uint32_t)id);
        if (!bc_save_node_ok(c, n)) return JR_ERR_UNSERIALIZABLE;
        {
            size_t cc = bc_save_child_count(n);
            for (size_t i = 0; i < cc; ++i) {
                JValue ch = bc_save_child(&c->nodes[id], i);
                JResult rc = bc_save_discover(c, ch);
                if (rc != JR_OK) return rc;
            }
        }
    }
    return JR_OK;
}

static void bc_save_plan(BcSaveCtx* c, uint32_t id, size_t* next) {
    BcSaveNode* n = &c->nodes[id];
    if (n->plan != 0) return;
    n->plan = 1;
    size_t cc = bc_save_child_count(n);
    for (size_t i = 0; i < cc; ++i) {
        JValue ch = bc_save_child(&c->nodes[id], i);
        if (ch.tag == JV_NULL || ch.tag == JV_BOOL || ch.tag == JV_FLOAT ||
            ch.tag == JV_INT) {
            (*next)++;
        } else {
            size_t cid = 0;
            if (!bc_map_get(&c->map, ch.as.ptr, &cid)) abort();
            bc_save_plan(c, (uint32_t)cid, next);
        }
    }
    c->nodes[id].plan = 2;
    c->nodes[id].pool_index = (uint32_t)(*next);
    (*next)++;
}

static uint32_t bc_emit_scalar(BcSaveCtx* c, BcBuf* out, JValue v) {
    uint32_t ref = (uint32_t)c->emit_index;
    if (v.tag == JV_NULL) {
        bc_buf_u8(out, 0x00);
        bc_buf_u32(out, 0);
    } else if (v.tag == JV_BOOL) {
        bc_buf_u8(out, 0x01);
        bc_buf_u32(out, 1);
        bc_buf_u8(out, v.as.b ? 1u : 0u);
    } else if (v.tag == JV_INT) {
        /* Same byte encoding as the canonical BigInt of the same value
         * (sign, nlimbs, little-endian u32 limbs).  The magnitude is
         * computed without signed overflow (INT64_MIN -> 2^63). */
        int64_t x = v.as.i;
        unsigned neg = (x < 0) ? 1u : 0u;
        uint64_t mag = j_int_i64_magnitude(x);
        uint32_t l0 = (uint32_t)mag;
        uint32_t l1 = (uint32_t)(mag >> 32);
        uint32_t nl = (l1 != 0) ? 2u : 1u;
        bc_buf_u8(out, 0x03);
        bc_buf_u32(out, 5u + 4u * nl);
        bc_buf_u8(out, neg);
        bc_buf_u32(out, nl);
        bc_buf_u32(out, l0);
        if (nl == 2u) {
            bc_buf_u32(out, l1);
        }
    } else {
        uint64_t bits;
        memcpy(&bits, &v.as.f, sizeof bits);
        bc_buf_u8(out, 0x02);
        bc_buf_u32(out, 8);
        bc_buf_u64(out, bits);
    }
    c->emit_index++;
    return ref;
}

/* Begin a pool record; records the body-length patch position. */
static size_t bc_record_begin(BcBuf* out, unsigned char tag) {
    bc_buf_u8(out, tag);
    size_t len_pos = out->len;
    bc_buf_u32(out, 0);
    return len_pos;
}

static void bc_record_end(BcBuf* out, size_t len_pos) {
    size_t body_start = len_pos + 4;
    uint32_t bl = (uint32_t)(out->len - body_start);
    bc_buf_patch_u32(out, len_pos, bl);
}

static void bc_save_emit_record(BcSaveCtx* c, uint32_t id, BcBuf* out,
                                const uint32_t* refs) {
    const BcSaveNode* n = &c->nodes[id];
    switch (n->kind) {
    case BCK_STRING: {
        const JString* str = (const JString*)n->ptr;
        size_t lp = bc_record_begin(out, 0x04);
        bc_buf_u32(out, (uint32_t)str->byte_len);
        bc_buf_put(out, str->data, str->byte_len);
        bc_record_end(out, lp);
        break;
    }
    case BCK_BIGINT: {
        const JBigInt* b = (const JBigInt*)n->ptr;
        size_t lp = bc_record_begin(out, 0x03);
        bc_buf_u8(out, (unsigned)(b->sign ? 1 : 0));
        bc_buf_u32(out, (uint32_t)b->nlimbs);
        for (size_t i = 0; i < b->nlimbs; ++i) {
            bc_buf_u32(out, b->limbs[i]);
        }
        bc_record_end(out, lp);
        break;
    }
    case BCK_ARRAY:
    case BCK_TUPLE: {
        const JArray* a = (const JArray*)n->ptr;
        size_t len = (n->kind == BCK_ARRAY)
                         ? a->len
                         : ((const JTuple*)n->ptr)->len;
        size_t lp = bc_record_begin(out, n->kind == BCK_ARRAY ? 0x05 : 0x06);
        bc_buf_u32(out, (uint32_t)len);
        for (size_t i = 0; i < len; ++i) bc_buf_u32(out, refs[i]);
        bc_record_end(out, lp);
        break;
    }
    case BCK_DICT: {
        const JDict* d = (const JDict*)n->ptr;
        size_t lp = bc_record_begin(out, 0x07);
        bc_buf_u32(out, (uint32_t)d->len);
        for (size_t i = 0; i < d->len; ++i) {
            bc_buf_u32(out, refs[2 * i]);
            bc_buf_u32(out, refs[2 * i + 1]);
        }
        bc_record_end(out, lp);
        break;
    }
    case BCK_SET: {
        const JSet* st = (const JSet*)n->ptr;
        size_t lp = bc_record_begin(out, 0x08);
        bc_buf_u32(out, (uint32_t)st->len);
        for (size_t i = 0; i < st->len; ++i) bc_buf_u32(out, refs[i]);
        bc_record_end(out, lp);
        break;
    }
    case BCK_CLASS: {
        const JClass* cl = (const JClass*)n->ptr;
        size_t r = 0;
        uint32_t name_ref = refs[r++];
        uint32_t base_ref = (cl->base != NULL) ? refs[r++] : 0xFFFFFFFFu;
        size_t lp = bc_record_begin(out, 0x09);
        bc_buf_u8(out, 0x01);
        bc_buf_u32(out, name_ref);
        bc_buf_u32(out, base_ref);
        bc_buf_u32(out, (uint32_t)cl->own_field_count);
        for (size_t i = 0; i < cl->own_field_count; ++i) {
            bc_buf_u32(out, refs[r++]);
        }
        bc_buf_u8(out, (unsigned)((cl->is_abstract ? 1u : 0u) |
                                  (cl->is_interface ? 2u : 0u)));
        bc_buf_u32(out, (uint32_t)cl->trait_count);
        for (size_t i = 0; i < cl->trait_count; ++i) {
            bc_buf_u32(out, refs[r++]);
        }
        bc_buf_u32(out, (uint32_t)cl->interface_count);
        for (size_t i = 0; i < cl->interface_count; ++i) {
            bc_buf_u32(out, refs[r++]);
        }
        bc_buf_u32(out, (uint32_t)cl->method_count);
        for (size_t i = 0; i < cl->method_count; ++i) {
            bc_buf_u32(out, refs[r++]);
            bc_buf_u32(out, refs[r++]);
        }
        bc_buf_u32(out, (uint32_t)cl->static_count);
        for (size_t i = 0; i < cl->static_count; ++i) {
            bc_buf_u32(out, refs[r++]);
        }
        bc_record_end(out, lp);
        break;
    }
    case BCK_THROWABLE: {
        const JThrowable* t = (const JThrowable*)n->ptr;
        size_t r = 0;
        uint32_t cls_ref = refs[r++];
        uint32_t msg_ref = (t->message != NULL) ? refs[r++] : 0xFFFFFFFFu;
        uint32_t cause_ref =
            (t->cause.tag != JV_NULL) ? refs[r++] : 0xFFFFFFFFu;
        size_t lp = bc_record_begin(out, 0x09);
        bc_buf_u8(out, 0x02);
        bc_buf_u32(out, cls_ref);
        bc_buf_u32(out, msg_ref);
        bc_buf_u32(out, cause_ref);
        bc_record_end(out, lp);
        break;
    }
    case BCK_MODULE: {
        const JModule* m = (const JModule*)n->ptr;
        size_t r = 0;
        uint32_t name_ref = refs[r++];
        size_t lp = bc_record_begin(out, 0x09);
        bc_buf_u8(out, 0x03);
        bc_buf_u32(out, name_ref);
        bc_buf_u32(out, (uint32_t)m->function_count);
        for (size_t i = 0; i < m->function_count; ++i) {
            bc_buf_u32(out, refs[r++]);
        }
        bc_buf_u32(out, (uint32_t)m->global_count);
        for (size_t i = 0; i < m->global_count; ++i) {
            bc_buf_u32(out, refs[r++]);
        }
        bc_record_end(out, lp);
        break;
    }
    case BCK_INSTANCE: {
        const JObject* o = (const JObject*)n->ptr;
        size_t lp = bc_record_begin(out, 0x09);
        bc_buf_u8(out, 0x04);
        bc_buf_u32(out, refs[0]);
        bc_buf_u32(out, (uint32_t)o->class->field_count);
        for (size_t i = 0; i < o->class->field_count; ++i) {
            bc_buf_u32(out, refs[1 + i]);
        }
        bc_record_end(out, lp);
        break;
    }
    case BCK_FUNCTION: {
        const JBytecodeFunction* f = (const JBytecodeFunction*)n->ptr;
        size_t r = 0;
        uint32_t name_ref = refs[r++];
        uint32_t flags = 0;
        if (f->variadic) flags |= 1u;
        if (f->line_table != NULL) flags |= 2u;
        bool has_super = (f->super_target.tag != JV_NULL);
        if (has_super) flags |= 4u;
        size_t lp = bc_record_begin(out, 0x0A);
        bc_buf_u32(out, name_ref);
        bc_buf_u32(out, (uint32_t)f->arity);
        bc_buf_u32(out, (uint32_t)f->local_count);
        bc_buf_u8(out, (unsigned)flags);
        bc_buf_u32(out, (uint32_t)f->const_count);
        for (size_t i = 0; i < f->const_count; ++i) {
            bc_buf_u32(out, refs[r++]);
        }
        bc_buf_u32(out, (uint32_t)f->code_len);
        for (size_t i = 0; i < f->code_len; ++i) {
            bc_buf_u32(out, f->code[i]);
        }
        if (f->line_table != NULL) {
            for (size_t i = 0; i < f->code_len; ++i) {
                bc_buf_u32(out, f->line_table[i]);
            }
        }
        bc_buf_u32(out, (uint32_t)f->ex_count);
        for (size_t i = 0; i < f->ex_count; ++i) {
            const JVmExEntry* e = &f->ex_table[i];
            bc_buf_u32(out, e->start);
            bc_buf_u32(out, e->end);
            bc_buf_u32(out, e->handler);
            bc_buf_u32(out, e->kind);
            bc_buf_u32(out, e->cls_const);
        }
        if (has_super) {
            bc_buf_u32(out, refs[r++]);
        }
        bc_record_end(out, lp);
        break;
    }
    case BCK_HOST_BUILTIN:
    case BCK_HOST_CLASS: {
        size_t lp = bc_record_begin(
            out, n->kind == BCK_HOST_BUILTIN ? 0x0Cu : 0x0Du);
        bc_buf_u32(out, refs[0]); /* name_ref -> STRING record */
        bc_record_end(out, lp);
        break;
    }
    default:
        abort();
    }
}

static void bc_save_emit_node(BcSaveCtx* c, uint32_t id, BcBuf* out) {
    if (c->nodes[id].emitted) return;
    c->nodes[id].emitted = 1;
    size_t cc = bc_save_child_count(&c->nodes[id]);
    uint32_t refs_stack[32];
    uint32_t* refs = refs_stack;
    if (cc > 32) {
        refs = (uint32_t*)malloc(cc * sizeof(uint32_t));
        if (refs == NULL) j_rt_oom();
    }
    for (size_t i = 0; i < cc; ++i) {
        JValue ch = bc_save_child(&c->nodes[id], i);
        if (ch.tag == JV_NULL || ch.tag == JV_BOOL || ch.tag == JV_FLOAT ||
            ch.tag == JV_INT) {
            refs[i] = bc_emit_scalar(c, out, ch);
        } else {
            size_t cid = 0;
            if (!bc_map_get(&c->map, ch.as.ptr, &cid)) abort();
            bc_save_emit_node(c, (uint32_t)cid, out);
            refs[i] = c->nodes[cid].pool_index;
        }
    }
    bc_save_emit_record(c, id, out, refs);
    c->emit_index++;
    if (refs != refs_stack) free(refs);
}

static JResult bc_save_internal(JState* s, JValue module, char** out_bytes,
                                size_t* out_len) {
    BcSaveCtx c;
    memset(&c, 0, sizeof c);
    c.s = s;
    c.root_module = module.as.ptr;
    bc_map_init(&c.map);

    JResult rc = bc_save_discover(&c, module);
    if (rc != JR_OK) {
        bc_map_free(&c.map);
        free(c.nodes);
        return rc;
    }
    size_t next = 0;
    bc_save_plan(&c, 0u, &next);
    if (next > J_BC_MAX_POOL || next > (size_t)UINT32_MAX) {
        bc_map_free(&c.map);
        free(c.nodes);
        return JR_ERR_UNSERIALIZABLE;
    }
    {
        BcBuf out;
        memset(&out, 0, sizeof out);
        unsigned char hdr[32];
        memset(hdr, 0, sizeof hdr);
        memcpy(hdr, J_BC_MAGIC, 8);
        /* VM v3: the single accepted format; saving always writes version 3. */
        bc_wr_u32(hdr + 8, J_BC_FORMAT_VERSION_3);
        bc_wr_u32(hdr + 12, 1u); /* flags.bit0: checksum present */
        bc_wr_u32(hdr + 16, (uint32_t)next);
        bc_wr_u32(hdr + 20, c.nodes[0].pool_index);
        bc_buf_put(&out, hdr, 32);
        bc_save_emit_node(&c, 0u, &out);
        if (c.emit_index != next) abort();
        {
            uint64_t sum = bc_fnv1a(out.data, out.len);
            bc_buf_u64(&out, sum);
        }
        bc_map_free(&c.map);
        free(c.nodes);
        if (out.len > J_BC_MAX_IMAGE_BYTES) {
            free(out.data);
            return JR_ERR_UNSERIALIZABLE;
        }
        *out_bytes = (char*)out.data;
        *out_len = out.len;
        return JR_OK;
    }
}

/* ======================================================================== */
/* LOAD: phase 1 parsing and validation                                      */
/* ======================================================================== */

#define BC_NULL_REF 0xFFFFFFFFu

typedef struct BcImage {
    const unsigned char* data;
    size_t len;
    size_t end; /* payload end (before an optional checksum) */
    uint32_t version; /* RN-J: 1 or 2 (accepted header version) */
    uint32_t pool_count;
    uint32_t root_index;
    uint32_t* rec_off; /* record start offset (tag byte) per pool index */
} BcImage;

typedef struct BcFnInfo {
    uint32_t name_ref;
    uint32_t arity;
    uint32_t local_count;
    uint32_t flags;
    uint32_t const_count;
    uint32_t code_len;
    uint32_t ex_count;
    uint32_t super_ref;
    size_t const_off; /* offsets in image->data */
    size_t code_off;
    size_t line_off;
    size_t ex_off;
    bool has_line;
    bool has_super;
} BcFnInfo;

typedef struct BcClassInfo {
    uint32_t name_ref;
    uint32_t base_ref;
    uint32_t own_count;
    uint32_t flags;
    uint32_t trait_count;
    uint32_t interface_count;
    uint32_t method_count;
    uint32_t static_count;
    size_t fields_off;
    size_t traits_off;
    size_t ifaces_off;
    size_t methods_off;
    size_t statics_off;
} BcClassInfo;

typedef struct BcCur {
    const unsigned char* p;
    size_t left;
    bool bad;
} BcCur;

static uint32_t bc_cur_u32(BcCur* c) {
    if (c->left < 4) {
        c->bad = true;
        return 0;
    }
    {
        uint32_t v = bc_rd_u32(c->p);
        c->p += 4;
        c->left -= 4;
        return v;
    }
}

static unsigned bc_cur_u8(BcCur* c) {
    if (c->left < 1) {
        c->bad = true;
        return 0;
    }
    {
        unsigned v = c->p[0];
        c->p += 1;
        c->left -= 1;
        return v;
    }
}

static void bc_cur_skip(BcCur* c, size_t n) {
    if (c->left < n) {
        c->bad = true;
        return;
    }
    c->p += n;
    c->left -= n;
}

static size_t bc_cur_pos(const BcImage* im, const BcCur* c) {
    return (size_t)(c->p - im->data);
}

static const unsigned char* bc_body(const BcImage* im, uint32_t i,
                                    uint32_t* len) {
    uint32_t ro = im->rec_off[i];
    *len = bc_rd_u32(im->data + ro + 1);
    return im->data + ro + 5;
}

static uint8_t bc_tag(const BcImage* im, uint32_t i) {
    return im->data[im->rec_off[i]];
}

static bool bc_is_obj_sub(const BcImage* im, uint32_t i, unsigned sub) {
    if (bc_tag(im, i) != 0x09) return false;
    {
        uint32_t bl = 0;
        const unsigned char* b = bc_body(im, i, &bl);
        return bl >= 1 && b[0] == (unsigned char)sub;
    }
}

static bool bc_ref_is_string(const BcImage* im, uint32_t ref) {
    return ref < im->pool_count && bc_tag(im, ref) == 0x04;
}

static bool bc_ref_is_class(const BcImage* im, uint32_t ref) {
    return ref < im->pool_count && bc_is_obj_sub(im, ref, 1);
}

static bool bc_ref_is_throwable(const BcImage* im, uint32_t ref) {
    return ref < im->pool_count && bc_is_obj_sub(im, ref, 2);
}

static bool bc_ref_is_module(const BcImage* im, uint32_t ref) {
    return ref < im->pool_count && bc_is_obj_sub(im, ref, 3);
}

static bool bc_ref_is_instance(const BcImage* im, uint32_t ref) {
    return ref < im->pool_count && bc_is_obj_sub(im, ref, 4);
}

static bool bc_ref_is_fn(const BcImage* im, uint32_t ref) {
    return ref < im->pool_count && bc_tag(im, ref) == 0x0A;
}

/* ---- RN-J v2 HOST record predicates ---- */

static bool bc_ref_is_host_builtin(const BcImage* im, uint32_t ref) {
    return ref < im->pool_count && bc_tag(im, ref) == 0x0C;
}

static bool bc_ref_is_host_class(const BcImage* im, uint32_t ref) {
    return ref < im->pool_count && bc_tag(im, ref) == 0x0D;
}

/* v2 class-method fn_ref: BYTECODE_FN or HOST_BUILTIN (v1: BYTECODE_FN only). */
static bool bc_ref_is_method_fn(const BcImage* im, uint32_t ref) {
    if (bc_ref_is_fn(im, ref)) return true;
    return im->version == J_BC_FORMAT_VERSION_3 &&
           bc_ref_is_host_builtin(im, ref);
}

/* v2 ex-table cls_const / throwable cls: class record or HOST_CLASS. */
static bool bc_ref_is_host_or_class(const BcImage* im, uint32_t ref) {
    if (bc_ref_is_class(im, ref)) return true;
    return im->version == J_BC_FORMAT_VERSION_3 &&
           bc_ref_is_host_class(im, ref);
}

/* ---- Body shape checks (record-local; no reference access) ---- */

static bool bc_take_u32(const unsigned char* b, size_t bl, size_t* pos,
                        uint32_t* out) {
    if (*pos > bl || bl - *pos < 4) return false;
    *out = bc_rd_u32(b + *pos);
    *pos += 4;
    return true;
}

static bool bc_take_u8(const unsigned char* b, size_t bl, size_t* pos,
                       unsigned* out) {
    if (*pos >= bl) return false;
    *out = b[*pos];
    *pos += 1;
    return true;
}

static bool bc_take_skip(const unsigned char* b, size_t bl, size_t* pos,
                         size_t n) {
    (void)b;
    if (*pos > bl || bl - *pos < n) return false;
    *pos += n;
    return true;
}

static bool bc_class_shape(const unsigned char* b, size_t bl) {
    size_t pos = 1; /* subtype already checked */
    uint32_t v;
    unsigned fl;
    if (!bc_take_u32(b, bl, &pos, &v) || !bc_take_u32(b, bl, &pos, &v) ||
        !bc_take_u32(b, bl, &pos, &v)) {
        return false;
    }
    if (v > 0xFFFFFFu) return false;
    if (!bc_take_skip(b, bl, &pos, (size_t)v * 4)) return false;
    if (!bc_take_u8(b, bl, &pos, &fl)) return false;
    if ((fl & ~3u) != 0) return false;
    if (!bc_take_u32(b, bl, &pos, &v) || v > 0xFFFFFFu ||
        !bc_take_skip(b, bl, &pos, (size_t)v * 4)) {
        return false;
    }
    if (!bc_take_u32(b, bl, &pos, &v) || v > 0xFFFFFFu ||
        !bc_take_skip(b, bl, &pos, (size_t)v * 4)) {
        return false;
    }
    if (!bc_take_u32(b, bl, &pos, &v) || v > 0xFFFFFFu ||
        !bc_take_skip(b, bl, &pos, (size_t)v * 8)) {
        return false;
    }
    if (!bc_take_u32(b, bl, &pos, &v) || v > 0xFFFFFFu ||
        !bc_take_skip(b, bl, &pos, (size_t)v * 4)) {
        return false;
    }
    return pos == bl;
}

static bool bc_object_shape(const unsigned char* b, size_t bl) {
    if (bl < 1) return false;
    {
        unsigned sub = b[0];
        if (sub == 1) return bc_class_shape(b, bl);
        if (sub == 2) return bl == 1 + 12;
        if (sub == 3 || sub == 4) {
            size_t pos = 1;
            uint32_t v;
            if (!bc_take_u32(b, bl, &pos, &v)) return false;
            if (!bc_take_u32(b, bl, &pos, &v) || v > 0xFFFFFFu) return false;
            if (!bc_take_skip(b, bl, &pos, (size_t)v * 4)) return false;
            if (sub == 3) {
                if (!bc_take_u32(b, bl, &pos, &v) || v > 0xFFFFFFu) {
                    return false;
                }
                if (!bc_take_skip(b, bl, &pos, (size_t)v * 4)) return false;
            }
            return pos == bl;
        }
        return false;
    }
}

static bool bc_fn_shape(const unsigned char* b, size_t bl) {
    size_t pos = 0;
    uint32_t v;
    uint32_t arity;
    uint32_t local;
    unsigned flags;
    if (!bc_take_u32(b, bl, &pos, &v)) return false; /* name_ref */
    if (!bc_take_u32(b, bl, &pos, &arity) || arity > 0xFFFFFFu) return false;
    if (!bc_take_u32(b, bl, &pos, &local) || local > 0xFFFFFFu) return false;
    if (local < arity) return false;
    if (!bc_take_u8(b, bl, &pos, &flags)) return false;
    if ((flags & ~7u) != 0) return false;
    if ((flags & 1u) != 0 && arity == 0) return false;
    if (!bc_take_u32(b, bl, &pos, &v) || v > 0xFFFFFFu) return false;
    if (!bc_take_skip(b, bl, &pos, (size_t)v * 4)) return false;
    if (!bc_take_u32(b, bl, &pos, &v) || v > 0x1000000u) return false;
    if (!bc_take_skip(b, bl, &pos, (size_t)v * 4)) return false;
    if ((flags & 2u) != 0) {
        if (!bc_take_skip(b, bl, &pos, (size_t)v * 4)) return false;
    }
    if (!bc_take_u32(b, bl, &pos, &v) || v > J_BC_MAX_EX_ENTRIES) {
        return false;
    }
    if (!bc_take_skip(b, bl, &pos, (size_t)v * 20)) return false;
    if ((flags & 4u) != 0) {
        if (!bc_take_u32(b, bl, &pos, &v)) return false;
    }
    return pos == bl;
}

static bool bc_value_shape(const unsigned char* b, size_t bl,
                           unsigned char tag) {
    uint32_t v;
    switch (tag) {
    case 0x00:
        return bl == 0;
    case 0x01:
        return bl == 1 && (b[0] == 0 || b[0] == 1);
    case 0x02:
        return bl == 8;
    case 0x03: {
        if (bl < 5) return false;
        if (b[0] > 1) return false;
        v = bc_rd_u32(b + 1);
        if (v < 1 || v > J_BIGINT_MAX_LIMBS) return false;
        return (size_t)v * 4 == bl - 5;
    }
    case 0x04: {
        if (bl < 4) return false;
        v = bc_rd_u32(b);
        if (v > J_BC_MAX_STRING_BYTES) return false;
        if ((size_t)v != bl - 4) return false;
        return bc_utf8_valid(b + 4, (size_t)v);
    }
    case 0x05:
    case 0x06:
    case 0x08: {
        if (bl < 4) return false;
        v = bc_rd_u32(b);
        return (size_t)v * 4 == bl - 4;
    }
    case 0x07: {
        if (bl < 4) return false;
        v = bc_rd_u32(b);
        return (size_t)v * 8 == bl - 4;
    }
    case 0x09:
        return bc_object_shape(b, bl);
    case 0x0A:
        return bc_fn_shape(b, bl);
    case 0x0C: /* RN-J v2 HOST_BUILTIN */
    case 0x0D: /* RN-J v2 HOST_CLASS */
        return bl == 4;
    default:
        return false;
    }
}

static bool bc_parse_fn(const BcImage* im, uint32_t i, BcFnInfo* f) {
    uint32_t bl = 0;
    const unsigned char* b = bc_body(im, i, &bl);
    BcCur c;
    c.p = b;
    c.left = bl;
    c.bad = false;
    memset(f, 0, sizeof *f);
    f->name_ref = bc_cur_u32(&c);
    f->arity = bc_cur_u32(&c);
    f->local_count = bc_cur_u32(&c);
    f->flags = bc_cur_u8(&c);
    f->const_count = bc_cur_u32(&c);
    f->const_off = bc_cur_pos(im, &c);
    bc_cur_skip(&c, (size_t)f->const_count * 4);
    f->code_len = bc_cur_u32(&c);
    f->code_off = bc_cur_pos(im, &c);
    bc_cur_skip(&c, (size_t)f->code_len * 4);
    if ((f->flags & 2u) != 0) {
        f->has_line = true;
        f->line_off = bc_cur_pos(im, &c);
        bc_cur_skip(&c, (size_t)f->code_len * 4);
    }
    f->ex_count = bc_cur_u32(&c);
    f->ex_off = bc_cur_pos(im, &c);
    bc_cur_skip(&c, (size_t)f->ex_count * 20);
    if ((f->flags & 4u) != 0) {
        f->has_super = true;
        f->super_ref = bc_cur_u32(&c);
    }
    return !c.bad && c.left == 0;
}

static bool bc_parse_class(const BcImage* im, uint32_t i, BcClassInfo* ci) {
    uint32_t bl = 0;
    const unsigned char* b = bc_body(im, i, &bl);
    BcCur c;
    if (bl < 1) return false;
    c.p = b + 1;
    c.left = (size_t)bl - 1;
    c.bad = false;
    memset(ci, 0, sizeof *ci);
    ci->name_ref = bc_cur_u32(&c);
    ci->base_ref = bc_cur_u32(&c);
    ci->own_count = bc_cur_u32(&c);
    ci->fields_off = bc_cur_pos(im, &c);
    bc_cur_skip(&c, (size_t)ci->own_count * 4);
    ci->flags = bc_cur_u8(&c);
    ci->trait_count = bc_cur_u32(&c);
    ci->traits_off = bc_cur_pos(im, &c);
    bc_cur_skip(&c, (size_t)ci->trait_count * 4);
    ci->interface_count = bc_cur_u32(&c);
    ci->ifaces_off = bc_cur_pos(im, &c);
    bc_cur_skip(&c, (size_t)ci->interface_count * 4);
    ci->method_count = bc_cur_u32(&c);
    ci->methods_off = bc_cur_pos(im, &c);
    bc_cur_skip(&c, (size_t)ci->method_count * 8);
    ci->static_count = bc_cur_u32(&c);
    ci->statics_off = bc_cur_pos(im, &c);
    bc_cur_skip(&c, (size_t)ci->static_count * 4);
    return !c.bad && c.left == 0;
}

static uint32_t bc_ref_at(const BcImage* im, size_t off, size_t k) {
    return bc_rd_u32(im->data + off + 4 * k);
}

static bool bc_str_rec_equal(const BcImage* im, uint32_t a, uint32_t b) {
    uint32_t la = 0;
    uint32_t lb = 0;
    const unsigned char* ba = bc_body(im, a, &la);
    const unsigned char* bb = bc_body(im, b, &lb);
    uint32_t na = bc_rd_u32(ba);
    uint32_t nb = bc_rd_u32(bb);
    if (na != nb) return false;
    return na == 0 || memcmp(ba + 4, bb + 4, na) == 0;
}

/* Class base reference from a validated class record. */
static uint32_t bc_class_base_ref(const BcImage* im, uint32_t idx) {
    return bc_rd_u32(im->data + im->rec_off[idx] + 10);
}

static uint32_t bc_class_own_count(const BcImage* im, uint32_t idx) {
    return bc_rd_u32(im->data + im->rec_off[idx] + 14);
}

static size_t bc_class_fields_off(const BcImage* im, uint32_t idx) {
    return (size_t)im->rec_off[idx] + 18;
}

/* Compute the inherited+own field total of every class and reject base-chain
 * cycles.  Base edges form a functional graph (each class has at most one
 * base), so an explicit path worklist visits every class once without C
 * recursion.  totals[i] is 0xFFFFFFFF until the class has been resolved. */
static bool bc_class_totals_ok(const BcImage* im, uint32_t* totals) {
    uint8_t* state = (uint8_t*)calloc(im->pool_count, 1);
    uint32_t* path = NULL;
    size_t sp = 0;
    size_t cap = 0;
    bool ok = true;
    if (state == NULL) j_rt_oom();
    for (uint32_t i = 0; i < im->pool_count && ok; ++i) {
        uint32_t cur;
        if (!bc_ref_is_class(im, i)) continue;
        if (state[i] != 0) continue;
        sp = 0;
        cur = i;
        while (cur != BC_NULL_REF && state[cur] == 0) {
            if (!bc_ref_is_class(im, cur)) {
                ok = false;
                break;
            }
            state[cur] = 1;
            if (sp == cap) {
                size_t new_cap = (cap == 0) ? 64 : cap * 2;
                uint32_t* grown =
                    (uint32_t*)realloc(path, new_cap * sizeof(uint32_t));
                if (grown == NULL) j_rt_oom();
                path = grown;
                cap = new_cap;
            }
            path[sp++] = cur;
            cur = bc_class_base_ref(im, cur);
        }
        if (ok && cur != BC_NULL_REF) {
            if (!bc_ref_is_class(im, cur)) {
                ok = false;
            } else if (state[cur] == 1) {
                ok = false; /* base cycle */
            } else if (state[cur] != 2) {
                ok = false;
            }
        }
        if (ok) {
            uint32_t base_total =
                (cur == BC_NULL_REF) ? 0u : totals[cur];
            for (size_t k = sp; k > 0; --k) {
                uint32_t id = path[k - 1];
                uint32_t own = bc_class_own_count(im, id);
                if (own > 0xFFFFFFu || base_total > 0xFFFFFFu - own) {
                    ok = false;
                    break;
                }
                base_total += own;
                totals[id] = base_total;
            }
        }
        for (size_t k = 0; k < sp; ++k) state[path[k]] = 2;
    }
    free(path);
    free(state);
    return ok;
}

static bool bc_check_class(const BcImage* im, uint32_t idx) {
    BcClassInfo c;
    if (!bc_parse_class(im, idx, &c)) return false;
    if (!bc_ref_is_string(im, c.name_ref)) return false;
    if (c.base_ref != BC_NULL_REF && !bc_ref_is_class(im, c.base_ref)) {
        return false;
    }
    /* Own field names: strings, unique within the class and not colliding
     * with any ancestor's own field names.  Base-chain cycles were rejected
     * by bc_class_totals_ok before this pass. */
    for (size_t i = 0; i < c.own_count; ++i) {
        uint32_t a = bc_ref_at(im, c.fields_off, i);
        if (!bc_ref_is_string(im, a)) return false;
        for (size_t j = 0; j < i; ++j) {
            uint32_t b = bc_ref_at(im, c.fields_off, j);
            if (bc_str_rec_equal(im, a, b)) return false;
        }
    }
    if (c.own_count > 0) {
        uint32_t base = c.base_ref;
        size_t steps = 0;
        while (base != BC_NULL_REF) {
            uint32_t aown;
            size_t aoff;
            if (!bc_ref_is_class(im, base)) return false;
            aown = bc_class_own_count(im, base);
            aoff = bc_class_fields_off(im, base);
            for (size_t i = 0; i < c.own_count; ++i) {
                uint32_t fa = bc_ref_at(im, c.fields_off, i);
                for (size_t j = 0; j < aown; ++j) {
                    if (bc_str_rec_equal(im, fa,
                                         bc_ref_at(im, aoff, j))) {
                        return false;
                    }
                }
            }
            base = bc_class_base_ref(im, base);
            if (++steps > im->pool_count) return false;
        }
    }
    /* Trait names: strings, unique within the class. */
    for (size_t i = 0; i < c.trait_count; ++i) {
        uint32_t a = bc_ref_at(im, c.traits_off, i);
        if (!bc_ref_is_string(im, a)) return false;
        for (size_t j = 0; j < i; ++j) {
            uint32_t b = bc_ref_at(im, c.traits_off, j);
            if (bc_str_rec_equal(im, a, b)) return false;
        }
    }
    /* Interfaces: class records marked is_interface, never self, no repeats. */
    for (size_t i = 0; i < c.interface_count; ++i) {
        uint32_t a = bc_ref_at(im, c.ifaces_off, i);
        BcClassInfo ic;
        if (!bc_ref_is_class(im, a)) return false;
        if (a == idx) return false;
        if (!bc_parse_class(im, a, &ic)) return false;
        if ((ic.flags & 2u) == 0) return false;
        for (size_t j = 0; j < i; ++j) {
            if (bc_ref_at(im, c.ifaces_off, j) == a) return false;
        }
    }
    /* Methods: unique names within the class; fn refs are bytecode functions. */
    for (size_t i = 0; i < c.method_count; ++i) {
        uint32_t nm = bc_ref_at(im, c.methods_off, 2 * i);
        uint32_t fn = bc_ref_at(im, c.methods_off, 2 * i + 1);
        if (!bc_ref_is_string(im, nm)) return false;
        if (!bc_ref_is_method_fn(im, fn)) return false;
        for (size_t j = 0; j < i; ++j) {
            uint32_t other = bc_ref_at(im, c.methods_off, 2 * j);
            if (bc_str_rec_equal(im, nm, other)) return false;
        }
    }
    /* Static field names: strings, unique within the class. */
    for (size_t i = 0; i < c.static_count; ++i) {
        uint32_t a = bc_ref_at(im, c.statics_off, i);
        if (!bc_ref_is_string(im, a)) return false;
        for (size_t j = 0; j < i; ++j) {
            uint32_t b = bc_ref_at(im, c.statics_off, j);
            if (bc_str_rec_equal(im, a, b)) return false;
        }
    }
    return true;
}

/* Pass before any class name comparison: make sure every metadata reference
 * of every class has the expected record kind.  This keeps the later
 * duplicate/base-chain checks from treating a non-STRING body as a string. */
static bool bc_class_shallow_ok(const BcImage* im, uint32_t idx) {
    BcClassInfo c;
    if (!bc_parse_class(im, idx, &c)) return false;
    if (!bc_ref_is_string(im, c.name_ref)) return false;
    if (c.base_ref != BC_NULL_REF && !bc_ref_is_class(im, c.base_ref)) {
        return false;
    }
    for (size_t i = 0; i < c.own_count; ++i) {
        if (!bc_ref_is_string(im, bc_ref_at(im, c.fields_off, i))) {
            return false;
        }
    }
    for (size_t i = 0; i < c.trait_count; ++i) {
        if (!bc_ref_is_string(im, bc_ref_at(im, c.traits_off, i))) {
            return false;
        }
    }
    for (size_t i = 0; i < c.interface_count; ++i) {
        if (!bc_ref_is_class(im, bc_ref_at(im, c.ifaces_off, i))) {
            return false;
        }
    }
    for (size_t i = 0; i < c.method_count; ++i) {
        if (!bc_ref_is_string(im, bc_ref_at(im, c.methods_off, 2 * i))) {
            return false;
        }
        if (!bc_ref_is_method_fn(im, bc_ref_at(im, c.methods_off, 2 * i + 1))) {
            return false;
        }
    }
    for (size_t i = 0; i < c.static_count; ++i) {
        if (!bc_ref_is_string(im, bc_ref_at(im, c.statics_off, i))) {
            return false;
        }
    }
    return true;
}

/* Mirrors the opcode checks of j_vm_validate (V1..V9). */
static bool bc_check_code(const BcImage* im, const BcFnInfo* f) {
    for (size_t i = 0; i < f->code_len; ++i) {
        uint32_t unit = bc_rd_u32(im->data + f->code_off + 4 * i);
        uint32_t op = unit >> 24;
        uint32_t arg = unit & 0x00FFFFFFu;
        bool bad = false;
        switch (op) {
        case 0x00: /* NOP */
        case 0x01: /* LOAD_NULL */
        case 0x02: /* LOAD_TRUE */
        case 0x03: /* LOAD_FALSE */
        case 0x05: /* POP */
        case 0x06: /* DUP */
        case 0x0C: /* ADD */
        case 0x0D: /* SUB */
        case 0x0E: /* MUL */
        case 0x0F: /* EQ */
        case 0x10: /* CMP_LT */
        case 0x11: /* CMP_GT */
        case 0x12: /* NOT */
        case 0x14: /* RET */
        case 0x15: /* THROW */
        case 0x17: /* AWAIT */
        case 0x18: /* YIELD */
        case 0x19: /* NEW_ARRAY */
        case 0x1A: /* ARRAY_PUSH */
        case 0x1B: /* ARRAY_POP */
        case 0x1C: /* ARRAY_GET */
        case 0x1D: /* ARRAY_SET */
        case 0x1F: /* TUPLE_GET */
        case 0x20: /* NEW_DICT */
        case 0x21: /* DICT_PUT */
        case 0x22: /* DICT_GET */
        case 0x23: /* DICT_TRY_GET */
        case 0x24: /* DICT_REMOVE */
        case 0x25: /* DICT_CONTAINS */
        case 0x26: /* DICT_KEYS */
        case 0x27: /* DICT_VALUES */
        case 0x28: /* NEW_SET */
        case 0x29: /* SET_ADD */
        case 0x2A: /* SET_REMOVE */
        case 0x2B: /* SET_CONTAINS */
        case 0x2C: /* SET_ITEMS */
        case 0x2D: /* LEN */
        case 0x2E: /* SEQ_CONTAINS */
        case 0x2F: /* STR_CONCAT */
        case 0x30: /* VALUE_EQ */
        case 0x31: /* DIV */
        case 0x32: /* FLOORDIV */
        case 0x33: /* MOD */
        case 0x34: /* POW */
        case 0x35: /* BIT_AND */
        case 0x36: /* BIT_OR */
        case 0x37: /* BIT_XOR */
        case 0x38: /* BIT_INV */
        case 0x39: /* SHL */
        case 0x3A: /* SHR */
            bad = (arg != 0);
            break;
        case 0x16: /* END_FINALLY: operand tags the fin_entry (0 = legacy) */
            bad = false;
            break;
        case 0x04: /* LOAD_CONST */
        case 0x3B: /* NEW_OBJECT */
        case 0x3E: /* IS_KIND */
        case 0x3F: /* HAS_TRAIT */
        case 0x42: /* LOAD_METHOD */
        case 0x43: /* LOAD_SUPER */
            bad = ((size_t)arg >= f->const_count);
            break;
        case 0x07: /* LOAD_LOCAL */
        case 0x08: /* STORE_LOCAL */
            bad = ((size_t)arg >= f->local_count);
            break;
        case 0x09: /* JUMP */
        case 0x0A: /* JUMP_IF_FALSE */
        case 0x0B: /* JUMP_IF_TRUE */
            bad = ((size_t)arg >= f->code_len);
            break;
        case 0x13: /* CALL */
        case 0x1E: /* NEW_TUPLE */
        case 0x3C: /* GET_FIELD */
        case 0x3D: /* SET_FIELD */
        case 0x40: /* GET_STATIC */
        case 0x41: /* SET_STATIC */
        case 0x44: /* GET_GLOBAL */
        case 0x45: /* SET_GLOBAL */
        case 0x46: /* CALL_TUPLE */
            bad = false;
            break;
        case 0x47: /* CLEAR_PENDING: operand must be 0 (Exceptions v1) */
        case 0x48: /* TUPLE_FROM_ARRAY: operand must be 0 (call-syntax batch 3) */
            bad = (arg != 0);
            break;
        case 0x4A: /* GET_PENDING: operand must be 0 (with batch 5) */
        /* Closures batch 6: operand-less opcodes 0x4B..0x4E. */
        case 0x4B: /* IS_CALLABLE */
        case 0x4C: /* MAKE_CLOSURE */
        case 0x4D: /* CALLABLE_ARITY */
        case 0x4E: /* BIND_METHOD */
            bad = (arg != 0);
            break;
        case 0x4F: /* CALL_METHOD: name_ci = arg & 0xFFFF must be a STRING */
        case 0x50: /* CALL_SUPER  */
        {
            uint32_t nci = arg & 0xFFFFu;
            if ((size_t)nci >= f->const_count) {
                bad = true;
            } else if (!bc_ref_is_string(
                           im, bc_ref_at(im, f->const_off, nci))) {
                bad = true;
            } else {
                bad = false;
            }
            break;
        }
        case 0x49: /* IS_TAG: selector 0..6 (match/case batch 4: 0..2;
                    * closures batch 6 appends int/float/bool/String) */
            bad = (arg > 6);
            break;
        default:
            bad = true;
            break;
        }
        if (bad) return false;
    }
    return true;
}

static bool bc_check_fn(const BcImage* im, uint32_t idx) {
    BcFnInfo f;
    if (!bc_parse_fn(im, idx, &f)) return false;
    if (!bc_ref_is_string(im, f.name_ref)) return false;
    for (size_t i = 0; i < f.const_count; ++i) {
        uint32_t ref = bc_ref_at(im, f.const_off, i);
        if (ref >= im->pool_count) return false;
    }
    if (f.has_super && !bc_ref_is_class(im, f.super_ref)) return false;
    for (size_t e = 0; e < f.ex_count; ++e) {
        const unsigned char* p = im->data + f.ex_off + 20 * e;
        uint32_t start = bc_rd_u32(p);
        uint32_t end = bc_rd_u32(p + 4);
        uint32_t handler = bc_rd_u32(p + 8);
        uint32_t kind = bc_rd_u32(p + 12);
        uint32_t cls_const = bc_rd_u32(p + 16);
        if (kind != 0 && kind != 1) return false;
        if (start >= end || (size_t)end > f.code_len ||
            (size_t)handler >= f.code_len) {
            return false;
        }
        if (kind == 0) {
            uint32_t cref;
            if ((size_t)cls_const >= f.const_count) return false;
            cref = bc_ref_at(im, f.const_off, cls_const);
            if (cref >= im->pool_count) return false;
            if (bc_tag(im, cref) == 0x00) {
                /* explicit null wildcard */
            } else if (bc_ref_is_host_or_class(im, cref)) {
                /* class handle */
            } else {
                return false;
            }
        } else if (cls_const != 0) {
            return false;
        }
    }
    return bc_check_code(im, &f);
}

typedef struct BcDfsFrame {
    uint32_t node;
    uint32_t next;
} BcDfsFrame;

static void bc_dfs_push(BcDfsFrame** stack, size_t* sp, size_t* cap,
                        uint32_t node) {
    if (*sp == *cap) {
        size_t new_cap = (*cap == 0) ? 64 : *cap * 2;
        BcDfsFrame* grown =
            (BcDfsFrame*)realloc(*stack, new_cap * sizeof(BcDfsFrame));
        if (grown == NULL) j_rt_oom();
        *stack = grown;
        *cap = new_cap;
    }
    (*stack)[*sp].node = node;
    (*stack)[*sp].next = 0;
    (*sp)++;
}

/* Iterative DFS over the immutable TUPLE -> TUPLE edges.  state is
 * frame-parallel 0 = unseen, 1 = on the explicit stack, 2 = done. */
static bool bc_tuple_dfs(const BcImage* im, uint32_t idx, uint8_t* state) {
    BcDfsFrame* stack = NULL;
    size_t sp = 0;
    size_t cap = 0;
    if (state[idx] == 1) return false;
    if (state[idx] == 2) return true;
    state[idx] = 1;
    bc_dfs_push(&stack, &sp, &cap, idx);
    while (sp > 0) {
        BcDfsFrame* f = &stack[sp - 1];
        uint32_t bl = 0;
        const unsigned char* b = bc_body(im, f->node, &bl);
        uint32_t n = bc_rd_u32(b);
        bool pushed = false;
        while (f->next < n) {
            uint32_t ref = bc_rd_u32(b + 4 + 4 * (size_t)f->next);
            f->next++;
            if (ref >= im->pool_count) {
                free(stack);
                return false;
            }
            if (bc_tag(im, ref) == 0x06) {
                if (state[ref] == 1) {
                    free(stack);
                    return false;
                }
                if (state[ref] == 0) {
                    state[ref] = 1;
                    /* May realloc the frame array; f is not used after this
                     * push (the outer loop re-reads stack[sp - 1]). */
                    bc_dfs_push(&stack, &sp, &cap, ref);
                    pushed = true;
                    break;
                }
            }
        }
        if (pushed) continue;
        state[f->node] = 2;
        sp--;
    }
    free(stack);
    return true;
}

static bool bc_check_throwable(const BcImage* im, uint32_t idx) {
    uint32_t bl = 0;
    const unsigned char* b = bc_body(im, idx, &bl);
    uint32_t cls_ref = bc_rd_u32(b + 1);
    uint32_t msg_ref = bc_rd_u32(b + 5);
    uint32_t cause_ref = bc_rd_u32(b + 9);
    if (!bc_ref_is_host_or_class(im, cls_ref)) return false;
    if (msg_ref != BC_NULL_REF && !bc_ref_is_string(im, msg_ref)) {
        return false;
    }
    if (cause_ref != BC_NULL_REF && !bc_ref_is_throwable(im, cause_ref)) {
        return false;
    }
    return true;
}

/* Iterative cause-chain cycle detection (out-degree one; explicit path). */
static bool bc_throwable_cycle_ok(const BcImage* im) {
    uint8_t* state = (uint8_t*)calloc(im->pool_count, 1);
    uint32_t* path = NULL;
    size_t cap = 0;
    bool ok = true;
    if (state == NULL) j_rt_oom();
    for (uint32_t i = 0; i < im->pool_count && ok; ++i) {
        uint32_t cur;
        size_t sp = 0;
        if (!bc_ref_is_throwable(im, i)) continue;
        if (state[i] != 0) continue;
        cur = i;
        while (cur != BC_NULL_REF && state[cur] == 0) {
            uint32_t cbl = 0;
            const unsigned char* cb;
            if (!bc_ref_is_throwable(im, cur)) {
                ok = false;
                break;
            }
            state[cur] = 1;
            if (sp == cap) {
                size_t new_cap = (cap == 0) ? 64 : cap * 2;
                uint32_t* grown =
                    (uint32_t*)realloc(path, new_cap * sizeof(uint32_t));
                if (grown == NULL) j_rt_oom();
                path = grown;
                cap = new_cap;
            }
            path[sp++] = cur;
            cb = bc_body(im, cur, &cbl);
            cur = bc_rd_u32(cb + 9);
        }
        if (ok && cur != BC_NULL_REF && state[cur] == 1) {
            ok = false; /* cause cycle */
        }
        for (size_t k = 0; k < sp; ++k) state[path[k]] = 2;
    }
    free(path);
    free(state);
    return ok;
}

static bool bc_check_instance(const BcImage* im, uint32_t idx,
                              const uint32_t* totals) {
    uint32_t bl = 0;
    const unsigned char* b = bc_body(im, idx, &bl);
    uint32_t cls_ref = bc_rd_u32(b + 1);
    uint32_t field_count = bc_rd_u32(b + 5);
    uint32_t total;
    if (!bc_ref_is_class(im, cls_ref)) return false;
    total = totals[cls_ref];
    if (total == 0xFFFFFFFFu) return false;
    if (field_count != total) return false;
    for (size_t i = 0; i < field_count; ++i) {
        uint32_t ref = bc_rd_u32(b + 9 + 4 * i);
        if (ref >= im->pool_count) return false;
    }
    return true;
}

static bool bc_float_record_is_nan(const BcImage* im, uint32_t idx) {
    uint32_t bl = 0;
    const unsigned char* b = bc_body(im, idx, &bl);
    uint64_t bits = bc_rd_u64(b);
    if ((bits & UINT64_C(0x7FF0000000000000)) !=
        UINT64_C(0x7FF0000000000000)) {
        return false;
    }
    return (bits & UINT64_C(0x000FFFFFFFFFFFFF)) != 0;
}

static bool bc_key_record_ok(const BcImage* im, uint32_t ref) {
    if (ref >= im->pool_count) return false;
    switch (bc_tag(im, ref)) {
    case 0x00:
    case 0x01:
    case 0x03:
    case 0x04:
        return true;
    case 0x02:
        return !bc_float_record_is_nan(im, ref);
    default:
        return false;
    }
}

static bool bc_check_module(const BcImage* im, uint32_t idx) {
    uint32_t bl = 0;
    const unsigned char* b = bc_body(im, idx, &bl);
    uint32_t name_ref = bc_rd_u32(b + 1);
    uint32_t fc = bc_rd_u32(b + 5);
    size_t pos = 9;
    if (!bc_ref_is_string(im, name_ref)) return false;
    for (size_t i = 0; i < fc; ++i) {
        uint32_t ref = bc_rd_u32(b + pos + 4 * i);
        if (!bc_ref_is_fn(im, ref)) return false;
    }
    pos += (size_t)fc * 4;
    {
        uint32_t gc = bc_rd_u32(b + pos);
        size_t goff = pos + 4;
        for (size_t i = 0; i < gc; ++i) {
            uint32_t a = bc_rd_u32(b + goff + 4 * i);
            if (!bc_ref_is_string(im, a)) return false;
            for (size_t j = 0; j < i; ++j) {
                uint32_t c = bc_rd_u32(b + goff + 4 * j);
                if (bc_str_rec_equal(im, a, c)) return false;
            }
        }
    }
    return true;
}

static bool bc_semantic_validate(const BcImage* im) {
    uint32_t mod_count = 0;
    uint32_t mod_idx = 0;
    uint32_t* totals;
    bool ok = true;
    for (uint32_t i = 0; i < im->pool_count; ++i) {
        if (bc_is_obj_sub(im, i, 3)) {
            mod_count++;
            mod_idx = i;
        }
    }
    if (mod_count != 1) return false;
    if (!bc_ref_is_module(im, im->root_index)) return false;
    (void)mod_idx;
    /* Classes: first type-check every metadata reference (so the later
     * name-comparing passes only ever read STRING bodies), then check
     * duplicates, base chains and field-count limits. */
    for (uint32_t i = 0; i < im->pool_count; ++i) {
        if (bc_is_obj_sub(im, i, 1)) {
            if (!bc_class_shallow_ok(im, i)) return false;
        }
    }
    totals = (uint32_t*)malloc((size_t)im->pool_count * sizeof(uint32_t));
    if (totals == NULL) j_rt_oom();
    for (uint32_t i = 0; i < im->pool_count; ++i) totals[i] = 0xFFFFFFFFu;
    /* Base-chain cycles and per-class total field counts (iterative). */
    if (!bc_class_totals_ok(im, totals)) {
        free(totals);
        return false;
    }
    for (uint32_t i = 0; i < im->pool_count && ok; ++i) {
        if (bc_is_obj_sub(im, i, 1)) {
            if (!bc_check_class(im, i)) ok = false;
        }
    }
    /* Functions: refs, V6/V7 tables and the equivalent V1..V9 code check. */
    for (uint32_t i = 0; i < im->pool_count && ok; ++i) {
        if (bc_tag(im, i) == 0x0A) {
            if (!bc_check_fn(im, i)) ok = false;
        }
    }
    /* Tuple immutable cycles (tuple -> tuple edges only). */
    if (ok) {
        uint8_t* state = (uint8_t*)calloc(im->pool_count, 1);
        if (state == NULL) j_rt_oom();
        for (uint32_t i = 0; i < im->pool_count && ok; ++i) {
            if (bc_tag(im, i) == 0x06) {
                if (!bc_tuple_dfs(im, i, state)) ok = false;
            }
        }
        free(state);
    }
    /* Throwables, instances, containers and keys. */
    for (uint32_t i = 0; i < im->pool_count && ok; ++i) {
        unsigned char tag = bc_tag(im, i);
        if (tag == 0x09) {
            if (bc_is_obj_sub(im, i, 2)) {
                if (!bc_check_throwable(im, i)) ok = false;
            } else if (bc_is_obj_sub(im, i, 4)) {
                if (!bc_check_instance(im, i, totals)) ok = false;
            }
        } else if (tag == 0x05 || tag == 0x06) {
            uint32_t bl = 0;
            const unsigned char* b = bc_body(im, i, &bl);
            uint32_t n = bc_rd_u32(b);
            for (size_t k = 0; k < n; ++k) {
                if (bc_rd_u32(b + 4 + 4 * k) >= im->pool_count) {
                    ok = false;
                    break;
                }
            }
        } else if (tag == 0x07) {
            uint32_t bl = 0;
            const unsigned char* b = bc_body(im, i, &bl);
            uint32_t n = bc_rd_u32(b);
            for (size_t k = 0; k < n; ++k) {
                uint32_t kr = bc_rd_u32(b + 4 + 8 * k);
                uint32_t vr = bc_rd_u32(b + 8 + 8 * k);
                if (!bc_key_record_ok(im, kr)) {
                    ok = false;
                    break;
                }
                if (vr >= im->pool_count) {
                    ok = false;
                    break;
                }
            }
        } else if (tag == 0x08) {
            uint32_t bl = 0;
            const unsigned char* b = bc_body(im, i, &bl);
            uint32_t n = bc_rd_u32(b);
            for (size_t k = 0; k < n; ++k) {
                if (!bc_key_record_ok(im, bc_rd_u32(b + 4 + 4 * k))) {
                    ok = false;
                    break;
                }
            }
        } else if (tag == 0x0C || tag == 0x0D) {
            /* RN-J L3: the HOST_* name_ref must resolve to a STRING record. */
            uint32_t bl = 0;
            const unsigned char* b = bc_body(im, i, &bl);
            uint32_t name_ref = bc_rd_u32(b);
            if (bl != 4 || !bc_ref_is_string(im, name_ref)) ok = false;
        }
    }
    /* Throwable cause chains: out-degree one, iterative path worklist. */
    if (ok && !bc_throwable_cycle_ok(im)) ok = false;
    if (ok && !bc_check_module(im, im->root_index)) ok = false;
    free(totals);
    return ok;
}

static void bc_image_free(BcImage* im) {
    free(im->rec_off);
    im->rec_off = NULL;
}

/* Returns JR_OK for a fully validated image, otherwise the frozen load error
 * code.  On any failure the only allocation made (rec_off) is released by the
 * caller via bc_image_free. */
static JResult bc_scan_image(JState* s, const char* bytes, size_t len,
                             BcImage* im) {
    memset(im, 0, sizeof *im);
    im->data = (const unsigned char*)bytes;
    im->len = len;
    if (len < 32) return JR_ERR_BAD_VERSION;
    if (memcmp(im->data, J_BC_MAGIC, 8) != 0) return JR_ERR_BAD_VERSION;
    im->version = bc_rd_u32(im->data + 8);
    if (im->version != J_BC_FORMAT_VERSION_3) {
        return JR_ERR_BAD_VERSION;
    }
    {
        uint32_t flags = bc_rd_u32(im->data + 12);
        if ((flags & ~1u) != 0) return JR_ERR_BAD_VERSION;
        if (bc_rd_u32(im->data + 24) != 0 || bc_rd_u32(im->data + 28) != 0) {
            return JR_ERR_BAD_VERSION;
        }
        if ((flags & 1u) != 0) {
            if (len < 40) return JR_ERR_BAD_ENCODING;
            im->end = len - 8;
            {
                uint64_t got = bc_rd_u64(im->data + im->end);
                uint64_t calc = bc_fnv1a(im->data, im->end);
                if (got != calc) return JR_ERR_BAD_ENCODING;
            }
        } else {
            im->end = len;
        }
    }
    im->pool_count = bc_rd_u32(im->data + 16);
    im->root_index = bc_rd_u32(im->data + 20);
    if (im->pool_count == 0 || im->pool_count > J_BC_MAX_POOL) {
        return JR_ERR_BAD_ENCODING;
    }
    if (im->root_index >= im->pool_count) return JR_ERR_BAD_ENCODING;
    {
        size_t payload = im->end - 32;
        if ((uint64_t)im->pool_count > (uint64_t)(payload / 5)) {
            return JR_ERR_BAD_ENCODING;
        }
        if ((size_t)im->pool_count > SIZE_MAX / sizeof(uint32_t)) {
            j_rt_oom();
        }
        im->rec_off = (uint32_t*)malloc((size_t)im->pool_count * 4);
        if (im->rec_off == NULL) j_rt_oom();
    }
    {
        size_t pos = 32;
        for (uint32_t i = 0; i < im->pool_count; ++i) {
            uint8_t tag;
            uint32_t bl;
            if (im->end - pos < 5) return JR_ERR_BAD_ENCODING;
            tag = im->data[pos];
            bl = bc_rd_u32(im->data + pos + 1);
            /* VM v3 tag set == the former v2 set: 0x00..0x0D with 0x0B and
             * 0x0E..0xFF reserved/rejected (bc_value_shape rejects 0x0B). */
            if (tag > 0x0D) return JR_ERR_BAD_ENCODING;
            pos += 5;
            if ((size_t)bl > im->end - pos) return JR_ERR_BAD_ENCODING;
            if (!bc_value_shape(im->data + pos, (size_t)bl, tag)) {
                return JR_ERR_BAD_ENCODING;
            }
            im->rec_off[i] = (uint32_t)(pos - 5);
            pos += (size_t)bl;
        }
        if (pos != im->end) return JR_ERR_BAD_ENCODING;
    }
    if (!bc_semantic_validate(im)) return JR_ERR_BAD_ENCODING;
    /* RN-J B rule (v2 only, phase 1): every HOST_* record's name must be
     * present in the target JState's registry.  Miss -> MISSING_BUILTIN with
     * zero side effects; the lookup here is allocation-free. */
    if (s != NULL) {
        for (uint32_t i = 0; i < im->pool_count; ++i) {
            uint8_t tag = bc_tag(im, i);
            if (tag == 0x0C || tag == 0x0D) {
                uint32_t blen = 0;
                const unsigned char* body = bc_body(im, i, &blen);
                uint32_t name_ref = bc_rd_u32(body);
                uint32_t sblen = 0;
                const unsigned char* sbody = bc_body(im, name_ref, &sblen);
                uint32_t nbytes = bc_rd_u32(sbody);
                const char* nbytes_ptr = (const char*)(sbody + 4);
                bool hit;
                if (sblen < 4 || (size_t)nbytes > (size_t)(sblen - 4)) {
                    return JR_ERR_BAD_ENCODING; /* defensive: shape checked */
                }
                if (tag == 0x0C) {
                    hit = j_host_builtin_exists(s, nbytes_ptr, nbytes);
                    /* generic native extensions: a canonical name bound by a
                     * successfully initialised extension is in the registry
                     * (core table first, then extensions).  A name declared
                     * by an unavailable extension, or a "std.*"-shaped name
                     * nobody declares, is JR_ERR_MISSING_EXTENSION; every
                     * other unknown name keeps JR_ERR_MISSING_BUILTIN. */
                    if (!hit) hit = j_ext_function_exists(s, nbytes_ptr, nbytes);
                    if (!hit) {
                        if (j_ext_claim_missing(s, nbytes_ptr, nbytes)) {
                            return JR_ERR_MISSING_EXTENSION;
                        }
                        return JR_ERR_MISSING_BUILTIN;
                    }
                } else {
                    hit = j_host_class_exists(s, nbytes_ptr, nbytes);
                    if (!hit) return JR_ERR_MISSING_BUILTIN;
                }
            }
        }
    }
    return JR_OK;
}

/* ======================================================================== */
/* LOAD: phase 2 build (all dependences pre-validated; failures abort)       */
/* ======================================================================== */

typedef struct BcBuild {
    JState* s;
    const BcImage* im;
    JValue* built;
} BcBuild;

static bool bc_is_built(const BcBuild* b, uint32_t idx) {
    return b->built[idx].tag != JV_NULL;
}

static void bc_store(BcBuild* b, uint32_t idx, JValue v) {
    b->built[idx] = v;
    j_root_push(b->s, &b->built[idx]);
}

static void bc_build_class(BcBuild* b, uint32_t idx) {
    uint32_t* path = NULL;
    size_t sp = 0;
    size_t cap = 0;
    uint32_t cur;
    if (bc_is_built(b, idx)) return;
    cur = idx;
    for (;;) {
        BcClassInfo ci;
        if (bc_is_built(b, cur)) break;
        if (sp == cap) {
            size_t new_cap = (cap == 0) ? 64 : cap * 2;
            uint32_t* grown =
                (uint32_t*)realloc(path, new_cap * sizeof(uint32_t));
            if (grown == NULL) j_rt_oom();
            path = grown;
            cap = new_cap;
        }
        path[sp++] = cur;
        if (!bc_parse_class(b->im, cur, &ci)) abort();
        if (ci.base_ref == BC_NULL_REF) break;
        if (sp > b->im->pool_count) abort(); /* cycles were rejected in phase 1 */
        cur = ci.base_ref;
    }
    /* Build from the deepest unbuilt ancestor down to idx. */
    while (sp > 0) {
        uint32_t id = path[--sp];
        BcClassInfo ci;
        JValue base = j_value_null();
        JValue* fields = NULL;
        JValue cls;
        if (bc_is_built(b, id)) continue;
        if (!bc_parse_class(b->im, id, &ci)) abort();
        if (ci.base_ref != BC_NULL_REF) base = b->built[ci.base_ref];
        if (ci.own_count > 0) {
            fields = (JValue*)malloc((size_t)ci.own_count * sizeof(JValue));
            if (fields == NULL) j_rt_oom();
            for (size_t i = 0; i < ci.own_count; ++i) {
                fields[i] = b->built[bc_ref_at(b->im, ci.fields_off, i)];
            }
        }
        cls = j_class_new(b->s, b->built[ci.name_ref], base, fields,
                          ci.own_count);
        free(fields);
        bc_store(b, id, cls);
        if ((ci.flags & 1u) != 0) j_class_set_abstract(b->s, cls);
        if ((ci.flags & 2u) != 0) j_class_set_interface(b->s, cls);
    }
    free(path);
}

static void bc_build_throwable(BcBuild* b, uint32_t idx) {
    uint32_t* path = NULL;
    size_t sp = 0;
    size_t cap = 0;
    uint32_t cur;
    if (bc_is_built(b, idx)) return;
    cur = idx;
    for (;;) {
        uint32_t bl = 0;
        const unsigned char* body;
        uint32_t cause_ref;
        if (bc_is_built(b, cur)) break;
        if (sp == cap) {
            size_t new_cap = (cap == 0) ? 64 : cap * 2;
            uint32_t* grown =
                (uint32_t*)realloc(path, new_cap * sizeof(uint32_t));
            if (grown == NULL) j_rt_oom();
            path = grown;
            cap = new_cap;
        }
        path[sp++] = cur;
        body = bc_body(b->im, cur, &bl);
        cause_ref = bc_rd_u32(body + 9);
        if (cause_ref == BC_NULL_REF) break;
        if (sp > b->im->pool_count) abort(); /* cycles were rejected in phase 1 */
        cur = cause_ref;
    }
    /* Build from the deepest cause up to idx. */
    while (sp > 0) {
        uint32_t id = path[--sp];
        uint32_t bl = 0;
        const unsigned char* body;
        uint32_t cls_ref;
        uint32_t msg_ref;
        uint32_t cause_ref;
        JValue msg = j_value_null();
        JValue cause = j_value_null();
        JValue thr;
        if (bc_is_built(b, id)) continue;
        body = bc_body(b->im, id, &bl);
        cls_ref = bc_rd_u32(body + 1);
        msg_ref = bc_rd_u32(body + 5);
        cause_ref = bc_rd_u32(body + 9);
        if (msg_ref != BC_NULL_REF) msg = b->built[msg_ref];
        if (cause_ref != BC_NULL_REF) cause = b->built[cause_ref];
        thr = j_throwable_new(b->s, b->built[cls_ref], msg, cause);
        bc_store(b, id, thr);
    }
    free(path);
}

static void bc_build_tuple(BcBuild* b, uint32_t idx) {
    BcDfsFrame* stack = NULL;
    size_t sp = 0;
    size_t cap = 0;
    if (bc_is_built(b, idx)) return;
    bc_dfs_push(&stack, &sp, &cap, idx);
    while (sp > 0) {
        BcDfsFrame* f = &stack[sp - 1];
        uint32_t bl = 0;
        const unsigned char* body = bc_body(b->im, f->node, &bl);
        uint32_t n = bc_rd_u32(body);
        bool pushed = false;
        while (f->next < n) {
            uint32_t ref = bc_rd_u32(body + 4 + 4 * (size_t)f->next);
            f->next++;
            if (bc_tag(b->im, ref) == 0x06 && !bc_is_built(b, ref)) {
                if (sp > b->im->pool_count) abort(); /* tuple cycles rejected */
                bc_dfs_push(&stack, &sp, &cap, ref);
                pushed = true;
                break;
            }
        }
        if (pushed) continue;
        {
            uint32_t id = f->node;
            JValue* items = NULL;
            JValue tup;
            if (!bc_is_built(b, id)) {
                uint32_t n2 = bc_rd_u32(body);
                if (n2 > 0) {
                    items =
                        (JValue*)malloc((size_t)n2 * sizeof(JValue));
                    if (items == NULL) j_rt_oom();
                    for (size_t k = 0; k < n2; ++k) {
                        items[k] =
                            b->built[bc_rd_u32(body + 4 + 4 * k)];
                    }
                }
                tup = j_tuple_new(b->s, items, n2);
                free(items);
                bc_store(b, id, tup);
            }
        }
        sp--;
    }
    free(stack);
}

static void bc_build_fn_shell(BcBuild* b, uint32_t idx) {
    BcFnInfo f;
    JValue* placeholder = NULL;
    uint32_t* code = NULL;
    JValue fnv;
    if (bc_is_built(b, idx)) return;
    if (!bc_parse_fn(b->im, idx, &f)) abort();
    {
        /* VM v3: function names are interned at load time. */
        JValue nm = b->built[f.name_ref];
        if (nm.tag == JV_STRING && nm.as.ptr != NULL) {
            nm.as.ptr = j_intern_string(b->s, (JString*)nm.as.ptr);
            b->built[f.name_ref] = nm;
        }
    }
    if (f.const_count > 0) {
        placeholder =
            (JValue*)malloc((size_t)f.const_count * sizeof(JValue));
        if (placeholder == NULL) j_rt_oom();
        for (size_t i = 0; i < f.const_count; ++i) {
            placeholder[i] = j_value_null();
        }
    }
    if (f.code_len > 0) {
        code = (uint32_t*)malloc((size_t)f.code_len * sizeof(uint32_t));
        if (code == NULL) j_rt_oom();
        for (size_t i = 0; i < f.code_len; ++i) {
            code[i] = bc_rd_u32(b->im->data + f.code_off + 4 * i);
        }
    }
    if (j_vm_function_new(b->s, b->built[f.name_ref], f.arity,
                          f.local_count, placeholder, f.const_count, code,
                          f.code_len, &fnv) != JR_OK) {
        abort();
    }
    free(placeholder);
    free(code);
    bc_store(b, idx, fnv);
}

static void bc_fill_fn(BcBuild* b, uint32_t idx) {
    BcFnInfo f;
    JValue fnv = b->built[idx];
    if (!bc_parse_fn(b->im, idx, &f)) abort();
    for (size_t i = 0; i < f.const_count; ++i) {
        j_vm_function_set_const(b->s, fnv, i,
                                b->built[bc_ref_at(b->im, f.const_off, i)]);
    }
    if (f.has_line) {
        if (f.code_len > 0) {
            uint32_t* lines =
                (uint32_t*)malloc((size_t)f.code_len * sizeof(uint32_t));
            if (lines == NULL) j_rt_oom();
            for (size_t i = 0; i < f.code_len; ++i) {
                lines[i] = bc_rd_u32(b->im->data + f.line_off + 4 * i);
            }
            j_vm_function_set_line_table(b->s, fnv, lines);
            free(lines);
        } else {
            uint32_t dummy = 0;
            j_vm_function_set_line_table(b->s, fnv, &dummy);
        }
    }
    {
        JVmExEntry* ex = NULL;
        if (f.ex_count > 0) {
            ex = (JVmExEntry*)malloc((size_t)f.ex_count * sizeof(JVmExEntry));
            if (ex == NULL) j_rt_oom();
            for (size_t e = 0; e < f.ex_count; ++e) {
                const unsigned char* p = b->im->data + f.ex_off + 20 * e;
                ex[e].start = bc_rd_u32(p);
                ex[e].end = bc_rd_u32(p + 4);
                ex[e].handler = bc_rd_u32(p + 8);
                ex[e].kind = bc_rd_u32(p + 12);
                ex[e].cls_const = bc_rd_u32(p + 16);
            }
        }
        j_vm_function_set_ex_table(b->s, fnv, ex, f.ex_count);
        free(ex);
    }
    if ((f.flags & 1u) != 0) j_vm_function_set_variadic(b->s, fnv);
    if (f.has_super) {
        j_vm_function_set_super_target(b->s, fnv, b->built[f.super_ref]);
    }
    j_vm_function_set_home(b->s, fnv, b->built[b->im->root_index]);
    /* VM v3: intern the STRING constants referenced by name-keyed opcodes
     * (CALL_METHOD/CALL_SUPER/LOAD_METHOD/LOAD_SUPER/HAS_TRAIT). */
    for (size_t i = 0; i < f.code_len; ++i) {
        uint32_t unit = bc_rd_u32(b->im->data + f.code_off + 4 * i);
        uint32_t op = unit >> 24;
        uint32_t nci = 0;
        bool is_name = false;
        if (op == 0x4Fu || op == 0x50u) {
            nci = unit & 0xFFFFu;
            is_name = true;
        } else if (op == 0x42u || op == 0x43u || op == 0x3Fu) {
            nci = unit & 0x00FFFFFFu;
            is_name = true;
        }
        if (is_name && (size_t)nci < f.const_count) {
            JValue kv = b->built[bc_ref_at(b->im, f.const_off, nci)];
            if (kv.tag == JV_STRING && kv.as.ptr != NULL) {
                JString* canon = j_intern_string(b->s, (JString*)kv.as.ptr);
                if ((void*)canon != kv.as.ptr) {
                    JValue cv;
                    cv.tag = JV_STRING;
                    cv.as.ptr = canon;
                    j_vm_function_set_const(b->s, fnv, nci, cv);
                }
            }
        }
    }
    if (j_vm_validate(b->s, fnv) != JR_OK) abort();
}

static void bc_fill_class(BcBuild* b, uint32_t idx) {
    BcClassInfo ci;
    JValue cls = b->built[idx];
    if (!bc_parse_class(b->im, idx, &ci)) abort();
    if (ci.trait_count > 0) {
        JValue* names =
            (JValue*)malloc((size_t)ci.trait_count * sizeof(JValue));
        if (names == NULL) j_rt_oom();
        for (size_t i = 0; i < ci.trait_count; ++i) {
            names[i] = b->built[bc_ref_at(b->im, ci.traits_off, i)];
        }
        j_class_set_trait_names(b->s, cls, names, ci.trait_count);
        free(names);
    }
    if (ci.interface_count > 0) {
        JValue* ifs =
            (JValue*)malloc((size_t)ci.interface_count * sizeof(JValue));
        if (ifs == NULL) j_rt_oom();
        for (size_t i = 0; i < ci.interface_count; ++i) {
            ifs[i] = b->built[bc_ref_at(b->im, ci.ifaces_off, i)];
        }
        j_class_set_interfaces(b->s, cls, ifs, ci.interface_count);
        free(ifs);
    }
    if (ci.method_count > 0) {
        JValue* names =
            (JValue*)malloc((size_t)ci.method_count * sizeof(JValue));
        JValue* fns =
            (JValue*)malloc((size_t)ci.method_count * sizeof(JValue));
        if (names == NULL || fns == NULL) j_rt_oom();
        for (size_t i = 0; i < ci.method_count; ++i) {
            names[i] = b->built[bc_ref_at(b->im, ci.methods_off, 2 * i)];
            fns[i] = b->built[bc_ref_at(b->im, ci.methods_off, 2 * i + 1)];
        }
        j_class_set_method_table(b->s, cls, names, fns, ci.method_count);
        free(names);
        free(fns);
    }
    if (ci.static_count > 0) {
        JValue* names =
            (JValue*)malloc((size_t)ci.static_count * sizeof(JValue));
        if (names == NULL) j_rt_oom();
        for (size_t i = 0; i < ci.static_count; ++i) {
            names[i] = b->built[bc_ref_at(b->im, ci.statics_off, i)];
        }
        j_class_set_static_table(b->s, cls, names, ci.static_count);
        free(names);
    }
}

static void bc_build(JState* s, const BcImage* im, JValue* out) {
    BcBuild b;
    uint32_t n = im->pool_count;
    size_t root_mark = j_root_mark(s);
    b.s = s;
    b.im = im;
    b.built = (JValue*)calloc(n, sizeof(JValue));
    if (b.built == NULL) j_rt_oom();

    /* Phase A: scalar values (no dependencies). */
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t bl = 0;
        const unsigned char* body = bc_body(im, i, &bl);
        switch (bc_tag(im, i)) {
        case 0x00:
            bc_store(&b, i, j_value_null());
            break;
        case 0x01:
            bc_store(&b, i, j_value_bool(body[0] != 0));
            break;
        case 0x02: {
            uint64_t bits = bc_rd_u64(body);
            double d;
            memcpy(&d, &bits, sizeof d);
            bc_store(&b, i, j_value_float(d));
            break;
        }
        case 0x03: {
            unsigned sign = body[0];
            uint32_t nl = bc_rd_u32(body + 1);
            uint32_t orig_nl = nl;
            uint32_t* limbs =
                (uint32_t*)malloc((size_t)nl * sizeof(uint32_t));
            JBigInt* obj;
            JValue bv;
            if (limbs == NULL) j_rt_oom();
            for (size_t k = 0; k < nl; ++k) {
                limbs[k] = bc_rd_u32(body + 5 + 4 * k);
            }
            while (nl > 1 && limbs[nl - 1] == 0) nl--;
            if (nl == 1 && limbs[0] == 0) sign = 0;
            /* SI rule (load-time normalization): a constant whose value
             * fits int64 becomes the JV_INT immediate -- no OBJ_BIGINT
             * allocation, no j_gc_account, no objects_allocated/bytes
             * delta.  The disk format stays the 0x03 BigInt record. */
            if (nl <= 2) {
                uint64_t mag = (uint64_t)limbs[0];
                if (nl == 2) {
                    mag |= (uint64_t)limbs[1] << 32;
                }
                if (j_int_magnitude_fits_i64((int32_t)sign, mag)) {
                    bc_store(&b, i,
                             j_value_int(j_int_i64_from_magnitude((int32_t)sign,
                                                                  mag)));
                    free(limbs);
                    break;
                }
            }
            if (nl < orig_nl) {
                /* Keep the exact-size limb-buffer invariant after stripping
                 * non-canonical high zero limbs. */
                uint32_t* shrunk =
                    (uint32_t*)realloc(limbs, (size_t)nl * sizeof(uint32_t));
                if (shrunk != NULL) limbs = shrunk;
            }
            /* Byte accounting (contract section 4.3 / appendix B): the
             * persistent limbs payload at its final nlimbs (the optional
             * shrink realloc is not accounted; only one entry per BigInt). */
            j_gc_account(s, (size_t)nl * sizeof(uint32_t));
            obj = (JBigInt*)gc_alloc_object(s, OBJ_BIGINT,
                                            sizeof(JBigInt));
            obj->sign = (int32_t)sign;
            obj->nlimbs = nl;
            obj->limbs = limbs;
            bv.tag = JV_BIGINT;
            bv.as.ptr = obj;
            bc_store(&b, i, bv);
            break;
        }
        case 0x04: {
            uint32_t nbytes = bc_rd_u32(body);
            JValue sv;
            if (j_string_new(s, (const char*)body + 4, nbytes, &sv) !=
                JR_OK) {
                abort();
            }
            bc_store(&b, i, sv);
            break;
        }
        default:
            break;
        }
    }
    /* Phase A2 (RN-J v2): HOST_* records bind by name to this JState's
     * registry.  Phase 1 already proved every name is registered; a JV_NULL
     * here is an internal inconsistency.  Binding happens at load time (the
     * constant pool holds the live handle before any code runs). */
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t tag = bc_tag(im, i);
        if (tag == 0x0C || tag == 0x0D) {
            uint32_t bl = 0;
            const unsigned char* body = bc_body(im, i, &bl);
            uint32_t name_ref = bc_rd_u32(body);
            JValue name = b.built[name_ref];
            JValue handle;
            if (name.tag != JV_STRING) abort();
            if (tag == 0x0C) {
                handle = j_host_bind_builtin(
                    s, j_string_data(s, name), j_string_len(s, name));
                if (handle.tag == JV_NULL) {
                    /* not a core builtin: must be a loaded extension */
                    handle = j_ext_bind_function(
                        s, j_string_data(s, name), j_string_len(s, name));
                }
            } else {
                handle = j_host_bind_class(
                    s, j_string_data(s, name), j_string_len(s, name));
            }
            if (handle.tag == JV_NULL) abort();
            bc_store(&b, i, handle);
        }
    }
    /* Phase B: class shells in base-topological order. */
    for (uint32_t i = 0; i < n; ++i) {
        if (bc_is_obj_sub(im, i, 1)) bc_build_class(&b, i);
    }
    /* Phase C: module shell (the single module record is the root). */
    {
        uint32_t bl = 0;
        const unsigned char* body = bc_body(im, im->root_index, &bl);
        uint32_t name_ref = bc_rd_u32(body + 1);
        JValue mname = b.built[name_ref];
        if (mname.tag == JV_STRING && mname.as.ptr != NULL) {
            mname.as.ptr = j_intern_string(s, (JString*)mname.as.ptr);
            b.built[name_ref] = mname;
        }
        JValue mod = j_vm_module_new(s, mname);
        bc_store(&b, im->root_index, mod);
    }
    /* Phase D: function shells (constants left as JV_NULL placeholders). */
    for (uint32_t i = 0; i < n; ++i) {
        if (bc_tag(im, i) == 0x0A) bc_build_fn_shell(&b, i);
    }
    /* Phase E: instance shells. */
    for (uint32_t i = 0; i < n; ++i) {
        if (bc_is_obj_sub(im, i, 4)) {
            uint32_t bl = 0;
            const unsigned char* body = bc_body(im, i, &bl);
            uint32_t cls_ref = bc_rd_u32(body + 1);
            JValue obj = j_object_new(s, b.built[cls_ref]);
            bc_store(&b, i, obj);
        }
    }
    /* Phase F: mutable container shells. */
    for (uint32_t i = 0; i < n; ++i) {
        switch (bc_tag(im, i)) {
        case 0x05:
            bc_store(&b, i, j_array_new(s));
            break;
        case 0x07:
            bc_store(&b, i, j_dict_new(s));
            break;
        case 0x08:
            bc_store(&b, i, j_set_new(s));
            break;
        default:
            break;
        }
    }
    /* Phase G: throwables in cause-topological order. */
    for (uint32_t i = 0; i < n; ++i) {
        if (bc_is_obj_sub(im, i, 2)) bc_build_throwable(&b, i);
    }
    /* Phase H: tuples in tuple-topological order (cycles were rejected). */
    for (uint32_t i = 0; i < n; ++i) {
        if (bc_tag(im, i) == 0x06) bc_build_tuple(&b, i);
    }
    /* Phase I: fill mutable contents. */
    for (uint32_t i = 0; i < n; ++i) {
        if (bc_tag(im, i) == 0x0A) bc_fill_fn(&b, i);
    }
    for (uint32_t i = 0; i < n; ++i) {
        if (bc_is_obj_sub(im, i, 1)) bc_fill_class(&b, i);
    }
    {
        uint32_t bl = 0;
        const unsigned char* body = bc_body(im, im->root_index, &bl);
        uint32_t name_ref = bc_rd_u32(body + 1);
        uint32_t fc = bc_rd_u32(body + 5);
        size_t pos = 9;
        JValue mod = b.built[im->root_index];
        (void)name_ref;
        for (size_t i = 0; i < fc; ++i) {
            uint32_t ref = bc_rd_u32(body + pos + 4 * i);
            if (j_vm_module_add_function(s, mod, b.built[ref]) != JR_OK) {
                abort();
            }
        }
        pos += (size_t)fc * 4;
        {
            uint32_t gc = bc_rd_u32(body + pos);
            size_t goff = pos + 4;
            for (size_t i = 0; i < gc; ++i) {
                uint32_t ref = bc_rd_u32(body + goff + 4 * i);
                j_vm_module_add_global(s, mod, b.built[ref], NULL);
            }
        }
    }
    for (uint32_t i = 0; i < n; ++i) {
        unsigned char tag = bc_tag(im, i);
        if (tag == 0x05) {
            uint32_t bl = 0;
            const unsigned char* body = bc_body(im, i, &bl);
            uint32_t cnt = bc_rd_u32(body);
            for (size_t k = 0; k < cnt; ++k) {
                j_array_push(s, b.built[i],
                             b.built[bc_rd_u32(body + 4 + 4 * k)]);
            }
        } else if (tag == 0x07) {
            uint32_t bl = 0;
            const unsigned char* body = bc_body(im, i, &bl);
            uint32_t cnt = bc_rd_u32(body);
            for (size_t k = 0; k < cnt; ++k) {
                bool inserted = false;
                uint32_t kr = bc_rd_u32(body + 4 + 8 * k);
                uint32_t vr = bc_rd_u32(body + 8 + 8 * k);
                if (j_dict_put(s, b.built[i], b.built[kr], b.built[vr],
                               &inserted) != JR_OK) {
                    abort();
                }
            }
        } else if (tag == 0x08) {
            uint32_t bl = 0;
            const unsigned char* body = bc_body(im, i, &bl);
            uint32_t cnt = bc_rd_u32(body);
            for (size_t k = 0; k < cnt; ++k) {
                bool inserted = false;
                uint32_t kr = bc_rd_u32(body + 4 + 4 * k);
                if (j_set_add(s, b.built[i], b.built[kr], &inserted) !=
                    JR_OK) {
                    abort();
                }
            }
        } else if (bc_is_obj_sub(im, i, 4)) {
            uint32_t bl = 0;
            const unsigned char* body = bc_body(im, i, &bl);
            uint32_t cls_ref = bc_rd_u32(body + 1);
            uint32_t cnt = bc_rd_u32(body + 5);
            for (size_t k = 0; k < cnt; ++k) {
                uint32_t ref = bc_rd_u32(body + 9 + 4 * k);
                j_object_set(s, b.built[i], k, b.built[ref]);
            }
            (void)cls_ref;
        }
    }
    *out = b.built[im->root_index];
    j_root_restore(s, root_mark);
    free(b.built);
}

/* ======================================================================== */
/* Public API                                                                */
/* ======================================================================== */

JResult j_bc_save(JState* s, JValue module, char** out_bytes, size_t* out_len) {
    if (s == NULL || out_bytes == NULL || out_len == NULL) abort();
    if (module.tag != JV_OBJECT || module.as.ptr == NULL ||
        ((JGcObject*)module.as.ptr)->kind != OBJ_MODULE) {
        abort();
    }
    return bc_save_internal(s, module, out_bytes, out_len);
}

void j_bc_free(char* bytes) {
    free(bytes);
}

JResult j_bc_load(JState* s, const char* bytes, size_t len,
                  JValue* out_module) {
    BcImage im;
    JResult rc;
    if (s == NULL || out_module == NULL) abort();
    if (bytes == NULL && len > 0) abort();
    if (len > J_BC_MAX_IMAGE_BYTES) return JR_ERR_RANGE;
    memset(&im, 0, sizeof im);
    rc = bc_scan_image(s, bytes, len, &im);
    if (rc != JR_OK) {
        bc_image_free(&im);
        return rc;
    }
    bc_build(s, &im, out_module);
    bc_image_free(&im);
    return JR_OK;
}

JResult j_bc_save_file(JState* s, JValue module, const char* path,
                       size_t path_len) {
    char* bytes = NULL;
    size_t len = 0;
    JResult rc;
    if (s == NULL) abort();
    if (module.tag != JV_OBJECT || module.as.ptr == NULL ||
        ((JGcObject*)module.as.ptr)->kind != OBJ_MODULE) {
        abort();
    }
    if (!bc_text_key_valid(path, path_len)) return JR_ERR_BAD_ARG;
    rc = bc_save_internal(s, module, &bytes, &len);
    if (rc != JR_OK) return rc;
    rc = jpl_write_file(path, path_len, bytes, len);
    free(bytes);
    return rc;
}

JResult j_bc_load_file(JState* s, const char* path, size_t path_len,
                       JValue* out_module) {
    char* bytes = NULL;
    size_t len = 0;
    JResult rc;
    if (s == NULL || out_module == NULL) abort();
    if (!bc_text_key_valid(path, path_len)) return JR_ERR_BAD_ARG;
    rc = jpl_read_file(path, path_len, J_BC_MAX_IMAGE_BYTES, &bytes, &len);
    if (rc != JR_OK) return rc;
    rc = j_bc_load(s, bytes, len, out_module);
    free(bytes);
    return rc;
}
