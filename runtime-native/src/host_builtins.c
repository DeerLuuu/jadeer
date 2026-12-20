#include "host_builtins.h"

#include <stdlib.h>
#include <string.h>

/* num.float_bits emits the 8-byte IEEE-754 binary64 bit pattern. */
_Static_assert(sizeof(double) == sizeof(uint64_t),
               "num.float_bits requires a 64-bit double");

/* RN-J: host builtin registry, native call bridge, core builtin
 * implementations and the lazily created Host exception classes.
 *
 * All builtin implementations consume only the frozen public API; the single
 * internal white-box read is bc.save_file consulting the innermost active
 * bytecode frame (contract 5.14). */

/* ======================================================================== */
/* Frozen core table (contract 2.3; row order == stable id order)           */
/* ======================================================================== */

enum {
    HB_FS_READ_TEXT = 0,
    HB_FS_WRITE_TEXT,
    HB_FS_LIST_DIR,
    HB_FS_EXISTS,
    HB_FS_IS_DIR,
    HB_STDOUT_WRITE,
    HB_STDOUT_FLUSH,
    HB_STDERR_WRITE,
    HB_STDERR_FLUSH,
    HB_PROC_ARGS,
    HB_PROC_ENV,
    HB_TIME_MONOTONIC_MS,
    HB_TIME_UNIX_MS,
    HB_BC_SAVE_FILE,
    HB_FS_WRITE_BYTES,
    HB_FS_READ_BYTES,
    HB_STR_LEN,
    HB_STR_AT,
    HB_STR_STARTS_WITH,
    HB_STR_ENDS_WITH,
    HB_STR_FROM_INT,
    HB_STR_FROM_BOOL,
    HB_STR_UTF8_BYTES,
    HB_NUM_FLOAT_BITS,
    HB_BYTES_CONCAT,
    HB_BYTES_FNV1A64
};

const JHostBuiltinDesc j_host_core_table[26] = {
    {"fs.read_text", 1u, 1u, false, J_HOST_CAP_FS},
    {"fs.write_text", 2u, 2u, false, J_HOST_CAP_FS},
    {"fs.list_dir", 3u, 1u, false, J_HOST_CAP_FS},
    {"fs.exists", 4u, 1u, false, J_HOST_CAP_FS},
    {"fs.is_dir", 5u, 1u, false, J_HOST_CAP_FS},
    {"stdout.write", 6u, 1u, false, J_HOST_CAP_IO},
    {"stdout.flush", 7u, 0u, false, J_HOST_CAP_IO},
    {"stderr.write", 8u, 1u, false, J_HOST_CAP_IO},
    {"stderr.flush", 9u, 0u, false, J_HOST_CAP_IO},
    {"proc.args", 10u, 0u, false, J_HOST_CAP_PROC},
    {"proc.env", 11u, 1u, false, J_HOST_CAP_PROC},
    {"time.monotonic_ms", 12u, 0u, false, J_HOST_CAP_TIME},
    {"time.unix_ms", 13u, 0u, false, J_HOST_CAP_TIME},
    {"bc.save_file", 14u, 1u, false, J_HOST_CAP_BC},
    /* Appended raw-byte FS builtins: stable ids 15 and 16. */
    {"fs.write_bytes", 15u, 2u, false, J_HOST_CAP_FS},
    {"fs.read_bytes", 16u, 1u, false, J_HOST_CAP_FS},
    /* Appended pure string/format builtins: stable ids 17..22. */
    {"str.len", 17u, 1u, false, J_HOST_CAP_STR},
    {"str.at", 18u, 2u, false, J_HOST_CAP_STR},
    {"str.starts_with", 19u, 2u, false, J_HOST_CAP_STR},
    {"str.ends_with", 20u, 2u, false, J_HOST_CAP_STR},
    {"str.from_int", 21u, 1u, false, J_HOST_CAP_STR},
    {"str.from_bool", 22u, 1u, false, J_HOST_CAP_STR},
    /* Appended pure byte / bit-view builtins: stable ids 23 and 24. */
    {"str.utf8_bytes", 23u, 1u, false, J_HOST_CAP_STR},
    {"num.float_bits", 24u, 1u, false, J_HOST_CAP_NUM},
    /* Appended pure byte-sequence builtins: stable ids 25 and 26. */
    {"bytes.concat", 25u, 1u, false, J_HOST_CAP_BYTES},
    {"bytes.fnv1a64", 26u, 1u, false, J_HOST_CAP_BYTES}
};

const char* const j_host_class_names[8] = {
    "HostError",
    "HostNotFound",
    "HostIO",
    "HostBadArg",
    "HostRange",
    "HostInvalidUtf8",
    "HostBadState",
    "HostUnserializable"
};

/* ======================================================================== */
/* Small helpers                                                             */
/* ======================================================================== */

/* Strict RFC 3629 UTF-8 validation (same rules as j_string_new). */
static bool host_utf8_valid(const unsigned char* p, size_t len) {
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

/* Frozen textual OS key rules (RN-G 3.1), reproduced before any OS call. */
static bool host_text_key_valid(const char* bytes, size_t len,
                                bool is_env_name) {
    if (bytes == NULL) return false;
    if (len == 0 || len > J_PLATFORM_MAX_TEXT_BYTES) return false;
    if (memchr(bytes, '\0', len) != NULL) return false;
    if (!host_utf8_valid((const unsigned char*)bytes, len)) return false;
    if (is_env_name && memchr(bytes, '=', len) != NULL) return false;
    return true;
}

static bool host_arg_is_string(const JValue* args, size_t i) {
    return args[i].tag == JV_STRING && args[i].as.ptr != NULL;
}

/* UTF-8 scalar width from its lead byte.  JString guarantees valid RFC 3629
 * UTF-8, so callers only use this on bytes of a validated JString. */
static size_t host_utf8_seq_len(unsigned char lead) {
    if (lead < 0x80u) return 1u;
    if (lead < 0xE0u) return 2u;
    if (lead < 0xF0u) return 3u;
    return 4u;
}

static bool host_equal_bytes(const char* a, size_t alen, const char* b) {
    size_t blen = strlen(b);
    return alen == blen && (alen == 0 || memcmp(a, b, alen) == 0);
}

/* A fresh Array[int] with one BigInt 0..255 per supplied byte, in order.
 * The growing array stays rooted across every element allocation (stress
 * collections happen inside j_bigint_from_i64).  The caller stores the
 * result into *out immediately after return. */
static JValue host_byte_array(JState* s, const unsigned char* bytes,
                              size_t len) {
    size_t mark = j_root_mark(s);
    JValue arr = j_array_new(s);
    size_t i;
    j_root_push(s, &arr);
    for (i = 0; i < len; ++i) {
        JValue byte = j_bigint_from_i64(s, (int64_t)bytes[i]);
        j_array_push(s, arr, byte);
    }
    j_root_restore(s, mark);
    return arr;
}

/* ======================================================================== */
/* Host exception classes (lazy, cached, identity-stable)                    */
/* ======================================================================== */

JValue j_host_class_at(JState* s, size_t class_index) {
    JHostRegistry* r;
    size_t slot;
    size_t mark;
    JValue base;
    JValue name;
    JValue cls;

    if (s == NULL) return j_value_null();
    if (class_index >= (size_t)J_HOST_CLASS_COUNT) return j_value_null();
    r = &s->builtins;
    if (!r->configured || !r->core || r->slots == NULL) {
        return j_value_null();
    }
    slot = (size_t)J_HOST_BUILTIN_COUNT + class_index;
    if (r->slots[slot].tag != JV_NULL) {
        return r->slots[slot];
    }

    mark = j_root_mark(s);
    base = j_value_null();
    if (class_index != (size_t)JHOST_CLASS_HOST_ERROR) {
        base = j_host_class_at(s, (size_t)JHOST_CLASS_HOST_ERROR);
        if (base.tag == JV_NULL) {
            j_root_restore(s, mark);
            return j_value_null();
        }
        j_root_push(s, &base);
    }
    if (j_string_new(s, j_host_class_names[class_index],
                     strlen(j_host_class_names[class_index]), &name) !=
        JR_OK) {
        abort(); /* ASCII literals are always valid UTF-8 */
    }
    j_root_push(s, &name);
    cls = j_class_new(s, name, base, NULL, 0);
    j_root_push(s, &cls);
    /* The slot buffer is buffer-rooted (and r never moves), so the cache
     * assignment makes the new class reachable from here on. */
    s->builtins.slots[slot] = cls;
    j_root_restore(s, mark);
    return cls;
}

/* ======================================================================== */
/* Exact uint64 -> BigInt                                                    */
/* ======================================================================== */

JValue j_host_u64_to_bigint(JState* s, uint64_t v) {
    size_t mark;
    JValue high;
    JValue shift;
    JValue shifted;
    JValue low;
    JValue sum;
    uint32_t hi;
    uint32_t lo;

    if (s == NULL) abort();
    if (v <= (uint64_t)INT64_MAX) {
        return j_bigint_from_i64(s, (int64_t)v);
    }
    hi = (uint32_t)(v >> 32);
    lo = (uint32_t)(v & UINT32_C(0xFFFFFFFF));
    mark = j_root_mark(s);
    high = j_bigint_from_i64(s, (int64_t)hi);
    j_root_push(s, &high);
    shift = j_bigint_from_i64(s, (int64_t)32);
    j_root_push(s, &shift);
    shifted = j_value_null();
    if (j_bigint_shl(s, high, shift, &shifted) != JR_OK) {
        abort(); /* hi < 2^31: the shift is always within the range limit */
    }
    j_root_push(s, &shifted);
    low = j_bigint_from_i64(s, (int64_t)lo);
    j_root_push(s, &low);
    sum = j_bigint_add(s, shifted, low);
    j_root_restore(s, mark);
    return sum;
}

/* ======================================================================== */
/* Builtin implementations                                                   */
/* ======================================================================== */

/* Returns JR_OK with *out written, JR_ERR_BAD_TAG (internal channel, *out
 * untouched), or a recoverable failure code with *out untouched. */
static JResult host_dispatch(JState* s, uint32_t index, const JValue* args,
                             JValue* out) {
    switch (index) {
    case HB_FS_READ_TEXT: {
        const char* path;
        size_t plen;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        return j_fs_read_string(s, path, plen, out);
    }
    case HB_FS_WRITE_TEXT: {
        const char* path;
        size_t plen;
        const char* text;
        size_t tlen;
        JResult rc;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        text = j_string_data(s, args[1]);
        tlen = j_string_len(s, args[1]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        rc = j_fs_write_file(s, path, plen, text, tlen);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_FS_LIST_DIR: {
        const char* path;
        size_t plen;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        return j_fs_list_dir(s, path, plen, out);
    }
    case HB_FS_EXISTS: {
        const char* path;
        size_t plen;
        bool exists = false;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        rc = j_fs_exists(s, path, plen, &exists);
        if (rc == JR_OK) *out = j_value_bool(exists);
        return rc;
    }
    case HB_FS_IS_DIR: {
        const char* path;
        size_t plen;
        bool is_dir = false;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        rc = j_fs_is_dir(s, path, plen, &is_dir);
        if (rc == JR_OK) *out = j_value_bool(is_dir);
        return rc;
    }
    case HB_STDOUT_WRITE: {
        const char* bytes;
        size_t len;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        bytes = j_string_data(s, args[0]);
        len = j_string_len(s, args[0]);
        rc = j_io_write_stdout(s, bytes, len);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_STDOUT_FLUSH: {
        JResult rc = j_io_flush_stdout(s);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_STDERR_WRITE: {
        const char* bytes;
        size_t len;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        bytes = j_string_data(s, args[0]);
        len = j_string_len(s, args[0]);
        rc = j_io_write_stderr(s, bytes, len);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_STDERR_FLUSH: {
        JResult rc = j_io_flush_stderr(s);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_PROC_ARGS: {
        *out = j_process_args(s);
        return JR_OK;
    }
    case HB_PROC_ENV: {
        const char* name;
        size_t nlen;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        name = j_string_data(s, args[0]);
        nlen = j_string_len(s, args[0]);
        if (!host_text_key_valid(name, nlen, true)) return JR_ERR_BAD_ARG;
        return j_process_env(s, name, nlen, out);
    }
    case HB_TIME_MONOTONIC_MS: {
        *out = j_host_u64_to_bigint(s, j_time_monotonic_ms());
        return JR_OK;
    }
    case HB_TIME_UNIX_MS: {
        *out = j_bigint_from_i64(s, j_time_unix_ms());
        return JR_OK;
    }
    case HB_BC_SAVE_FILE: {
        const char* path;
        size_t plen;
        JValue home = j_value_null();
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        /* Innermost active bytecode frame -> its fn slot's home module. */
        if (s->vm.frame_len != 0 && s->vm.stack != NULL) {
            size_t fi = s->vm.frame_len - 1;
            size_t base = s->vm.frames[fi].base;
            if (base < s->vm.stack_len) {
                JValue callee = s->vm.stack[base];
                if (callee.tag == JV_BYTECODE_FN && callee.as.ptr != NULL &&
                    ((JGcObject*)callee.as.ptr)->kind == OBJ_BYTECODE_FN) {
                    const JBytecodeFunction* bf =
                        (const JBytecodeFunction*)callee.as.ptr;
                    if (bf->home.tag == JV_OBJECT && bf->home.as.ptr != NULL &&
                        ((JGcObject*)bf->home.as.ptr)->kind == OBJ_MODULE) {
                        home = bf->home;
                    }
                }
            }
        }
        if (home.tag != JV_OBJECT) return JR_ERR_BAD_STATE;
        rc = j_bc_save_file(s, home, path, plen);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_FS_WRITE_BYTES: {
        const char* path;
        size_t plen;
        size_t len;
        size_t i;
        unsigned char* bytes = NULL;
        JResult rc;
        if (!host_arg_is_string(args, 0) || args[1].tag != JV_ARRAY ||
            args[1].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        /* Phase one: validate every element and build the raw byte buffer
         * before any OS call.  A bad element therefore never touches the
         * target file (no partial write, no truncation). */
        len = j_array_len(s, args[1]);
        if (len > 0) {
            bytes = (unsigned char*)malloc(len);
            if (bytes == NULL) j_rt_oom();
        }
        for (i = 0; i < len; ++i) {
            JValue item = j_array_get(s, args[1], i);
            int64_t value = 0;
            if (item.tag != JV_BIGINT || item.as.ptr == NULL) {
                free(bytes);
                return JR_ERR_BAD_ARG;
            }
            if (j_bigint_to_i64(s, item, &value) != JR_OK ||
                value < 0 || value > 255) {
                free(bytes);
                return JR_ERR_RANGE;
            }
            bytes[i] = (unsigned char)value;
        }
        /* Phase two: only a fully validated array reaches the filesystem. */
        rc = j_fs_write_file(s, path, plen, (const char*)bytes, len);
        free(bytes);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_FS_READ_BYTES: {
        const char* path;
        size_t plen;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        return j_fs_read_bytes(s, path, plen, out);
    }
    case HB_STR_LEN: {
        size_t count;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        count = j_string_codepoint_count(s, args[0]);
        /* Defensive: a JString that large cannot exist in practice. */
        if (count > (size_t)INT64_MAX) return JR_ERR_RANGE;
        *out = j_bigint_from_i64(s, (int64_t)count);
        return JR_OK;
    }
    case HB_STR_AT: {
        const char* data;
        int64_t idx = 0;
        size_t count;
        size_t want;
        size_t i;
        size_t off = 0;
        size_t clen;
        JResult rc;
        if (!host_arg_is_string(args, 0) || args[1].tag != JV_BIGINT ||
            args[1].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        /* Any index outside int64 is outside every real string's scalar
         * range; j_bigint_to_i64 reports that as JR_ERR_RANGE. */
        rc = j_bigint_to_i64(s, args[1], &idx);
        if (rc != JR_OK) return JR_ERR_RANGE;
        if (idx < 0) return JR_ERR_RANGE;
        count = j_string_codepoint_count(s, args[0]);
        if ((uint64_t)idx >= (uint64_t)count) return JR_ERR_RANGE;
        want = (size_t)idx;
        data = j_string_data(s, args[0]);
        for (i = 0; i < want; ++i) {
            off += host_utf8_seq_len((unsigned char)data[off]);
        }
        clen = host_utf8_seq_len((unsigned char)data[off]);
        /* Fresh single-scalar JString; j_string_new copies the slice before
         * allocating, so the source stays readable under stress. */
        return j_string_new(s, data + off, clen, out);
    }
    case HB_STR_STARTS_WITH: {
        const char* text;
        const char* prefix;
        size_t tlen;
        size_t plen;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        text = j_string_data(s, args[0]);
        tlen = j_string_len(s, args[0]);
        prefix = j_string_data(s, args[1]);
        plen = j_string_len(s, args[1]);
        *out = j_value_bool(plen <= tlen &&
                            (plen == 0 || memcmp(text, prefix, plen) == 0));
        return JR_OK;
    }
    case HB_STR_ENDS_WITH: {
        const char* text;
        const char* suffix;
        size_t tlen;
        size_t slen;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        text = j_string_data(s, args[0]);
        tlen = j_string_len(s, args[0]);
        suffix = j_string_data(s, args[1]);
        slen = j_string_len(s, args[1]);
        *out = j_value_bool(slen <= tlen &&
                            (slen == 0 ||
                             memcmp(text + (tlen - slen), suffix, slen) == 0));
        return JR_OK;
    }
    case HB_STR_FROM_INT: {
        size_t cap;
        char* buf;
        JResult rc;
        if (args[0].tag != JV_BIGINT || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        /* j_bigint_to_str_size includes the trailing NUL.  Arbitrary
         * precision: no int64 narrowing happens anywhere on this path. */
        cap = j_bigint_to_str_size(s, args[0]);
        if (cap == 0) return JR_ERR_RANGE;
        buf = (char*)malloc(cap);
        if (buf == NULL) j_rt_oom();
        rc = j_bigint_to_str(s, args[0], buf, cap);
        if (rc != JR_OK) {
            free(buf);
            return rc;
        }
        rc = j_string_new(s, buf, cap - 1u, out);
        free(buf);
        return rc;
    }
    case HB_STR_FROM_BOOL: {
        const char* text;
        if (args[0].tag != JV_BOOL) return JR_ERR_BAD_TAG;
        text = args[0].as.b ? "true" : "false";
        return j_string_new(s, text, strlen(text), out);
    }
    case HB_STR_UTF8_BYTES: {
        /* A JString is already stored as its exact RFC 3629 UTF-8 bytes:
         * byte_len bytes, no BOM, embedded NULs preserved.  The result is a
         * fresh Array[int] of those bytes; the source string is only read. */
        const char* data;
        size_t len;
        JValue arr;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        data = j_string_data(s, args[0]);
        len = j_string_len(s, args[0]);
        arr = host_byte_array(s, (const unsigned char*)data, len);
        *out = arr;
        return JR_OK;
    }
    case HB_NUM_FLOAT_BITS: {
        /* IEEE-754 binary64 bits copied without any floating-point
         * arithmetic, then emitted as eight little-endian bytes.  Every bit
         * (including the sign of zero, NaN payloads and subnormals) is
         * preserved.  Non-float arguments are an internal tag error. */
        uint64_t bits = 0;
        unsigned char le[8];
        size_t i;
        JValue arr;
        if (args[0].tag != JV_FLOAT) return JR_ERR_BAD_TAG;
        memcpy(&bits, &args[0].as.f, sizeof bits);
        for (i = 0; i < 8u; ++i) {
            le[i] = (unsigned char)((bits >> (8u * i)) & UINT64_C(0xFF));
        }
        arr = host_byte_array(s, le, 8u);
        *out = arr;
        return JR_OK;
    }
    case HB_BYTES_CONCAT: {
        /* bytes.concat(parts: Array[Array[int]]) -> Array[int].
         * Phase one validates every part and every element (and computes the
         * exact output length) before any GC allocation; phase two builds
         * the fresh flat result, rooted across each BigInt allocation. */
        size_t parts;
        size_t p;
        size_t total = 0;
        size_t j;
        JValue arr;
        size_t mark;
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        parts = j_array_len(s, args[0]);
        for (p = 0; p < parts; ++p) {
            JValue part = j_array_get(s, args[0], p);
            size_t n;
            if (part.tag != JV_ARRAY || part.as.ptr == NULL) {
                return JR_ERR_BAD_ARG;
            }
            n = j_array_len(s, part);
            if (n > SIZE_MAX - total) return JR_ERR_RANGE;
            total += n;
            for (j = 0; j < n; ++j) {
                JValue item = j_array_get(s, part, j);
                int64_t v = 0;
                if (item.tag != JV_BIGINT || item.as.ptr == NULL) {
                    return JR_ERR_BAD_ARG;
                }
                if (j_bigint_to_i64(s, item, &v) != JR_OK ||
                    v < 0 || v > 255) {
                    return JR_ERR_RANGE;
                }
            }
        }
        mark = j_root_mark(s);
        arr = j_array_new(s);
        j_root_push(s, &arr);
        for (p = 0; p < parts; ++p) {
            JValue part = j_array_get(s, args[0], p);
            size_t n = j_array_len(s, part);
            for (j = 0; j < n; ++j) {
                JValue item = j_array_get(s, part, j);
                int64_t v = 0;
                JValue byte;
                (void)j_bigint_to_i64(s, item, &v);
                byte = j_bigint_from_i64(s, v);
                j_array_push(s, arr, byte);
            }
        }
        j_root_restore(s, mark);
        *out = arr;
        return JR_OK;
    }
    case HB_BYTES_FNV1A64: {
        /* bytes.fnv1a64(data: Array[int]) -> int.  64-bit FNV-1a over the
         * bytes 0..255; uint64 wraparound implements the mod-2^64 mask used
         * by the Jadeer-level fnv1a64 exactly.  Pure, read-only scan. */
        uint64_t h = UINT64_C(14695981039346656037);
        size_t len;
        size_t i;
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        len = j_array_len(s, args[0]);
        for (i = 0; i < len; ++i) {
            JValue item = j_array_get(s, args[0], i);
            int64_t v = 0;
            if (item.tag != JV_BIGINT || item.as.ptr == NULL) {
                return JR_ERR_BAD_ARG;
            }
            if (j_bigint_to_i64(s, item, &v) != JR_OK ||
                v < 0 || v > 255) {
                return JR_ERR_RANGE;
            }
            h ^= (uint64_t)(unsigned char)v;
            h *= UINT64_C(1099511628211);
        }
        *out = j_host_u64_to_bigint(s, h);
        return JR_OK;
    }
    default:
        abort();
    }
}

/* ======================================================================== */
/* Error -> language exception bridge (contract 4.4)                         */
/* ======================================================================== */

static void host_map_error(JResult rc, size_t* cls_index,
                           const char** code_name) {
    switch (rc) {
    case JR_ERR_NOT_FOUND:
        *cls_index = (size_t)JHOST_CLASS_HOST_NOT_FOUND;
        *code_name = "not-found";
        break;
    case JR_ERR_BAD_ARG:
        *cls_index = (size_t)JHOST_CLASS_HOST_BAD_ARG;
        *code_name = "bad-arg";
        break;
    case JR_ERR_RANGE:
        *cls_index = (size_t)JHOST_CLASS_HOST_RANGE;
        *code_name = "range";
        break;
    case JR_ERR_INVALID_UTF8:
        *cls_index = (size_t)JHOST_CLASS_HOST_INVALID_UTF8;
        *code_name = "invalid-utf8";
        break;
    case JR_ERR_BAD_STATE:
        *cls_index = (size_t)JHOST_CLASS_HOST_BAD_STATE;
        *code_name = "bad-state";
        break;
    case JR_ERR_UNSERIALIZABLE:
        *cls_index = (size_t)JHOST_CLASS_HOST_UNSERIALIZABLE;
        *code_name = "unserializable";
        break;
    case JR_ERR_IO:
    default:
        /* Explicit fallback: any other non-OK code (e.g. a sink's) is IO. */
        *cls_index = (size_t)JHOST_CLASS_HOST_IO;
        *code_name = "io";
        break;
    }
}

static JResult host_throw(JState* s, uint32_t index, JResult rc,
                          JValue* out) {
    const char* name = j_host_core_table[index].name;
    size_t nlen = strlen(name);
    size_t cls_index = 0;
    const char* code_name = "io";
    char message[128];
    size_t clen;
    size_t total;
    size_t mark;
    JValue cls;
    JValue msg;
    JValue thr;

    host_map_error(rc, &cls_index, &code_name);
    clen = strlen(code_name);
    total = nlen + 2u + clen;
    if (total > sizeof(message)) abort();
    memcpy(message, name, nlen);
    message[nlen] = ':';
    message[nlen + 1u] = ' ';
    memcpy(message + nlen + 2u, code_name, clen);

    mark = j_root_mark(s);
    cls = j_host_class_at(s, cls_index);
    if (cls.tag == JV_NULL) abort(); /* a bound builtin implies CORE */
    j_root_push(s, &cls);
    if (j_string_new(s, message, total, &msg) != JR_OK) abort();
    j_root_push(s, &msg);
    thr = j_throwable_new(s, cls, msg, j_value_null());
    j_root_restore(s, mark);

    *out = thr;
    return JR_ERR_THROWN;
}

static JResult host_call(JState* s, uint32_t index, const JValue* args,
                         size_t argc, JValue* out) {
    const JHostBuiltinDesc* d = &j_host_core_table[index];
    JResult rc;

    /* j_function_call already enforced this (outer arity channel); keep a
     * defensive internal-channel check only. */
    if (d->variadic ? (argc < d->arity) : (argc != d->arity)) {
        return JR_ERR_ARITY;
    }
    rc = host_dispatch(s, index, args, out);
    if (rc == JR_OK) return JR_OK;
    if (rc == JR_ERR_BAD_TAG || rc == JR_ERR_ARITY) return rc;
    return host_throw(s, index, rc, out);
}

#define HOST_DEFINE_THUNK(N)                                                \
    static JResult host_thunk_##N(JState* s, const JValue* args,            \
                                  size_t argc, JValue* out) {               \
        return host_call(s, (uint32_t)(N), args, argc, out);                \
    }

HOST_DEFINE_THUNK(0)
HOST_DEFINE_THUNK(1)
HOST_DEFINE_THUNK(2)
HOST_DEFINE_THUNK(3)
HOST_DEFINE_THUNK(4)
HOST_DEFINE_THUNK(5)
HOST_DEFINE_THUNK(6)
HOST_DEFINE_THUNK(7)
HOST_DEFINE_THUNK(8)
HOST_DEFINE_THUNK(9)
HOST_DEFINE_THUNK(10)
HOST_DEFINE_THUNK(11)
HOST_DEFINE_THUNK(12)
HOST_DEFINE_THUNK(13)
HOST_DEFINE_THUNK(14)
HOST_DEFINE_THUNK(15)
HOST_DEFINE_THUNK(16)
HOST_DEFINE_THUNK(17)
HOST_DEFINE_THUNK(18)
HOST_DEFINE_THUNK(19)
HOST_DEFINE_THUNK(20)
HOST_DEFINE_THUNK(21)
HOST_DEFINE_THUNK(22)
HOST_DEFINE_THUNK(23)
HOST_DEFINE_THUNK(24)
HOST_DEFINE_THUNK(25)

static const JNativeFn host_thunk_table[26] = {
    host_thunk_0, host_thunk_1, host_thunk_2, host_thunk_3,
    host_thunk_4, host_thunk_5, host_thunk_6, host_thunk_7,
    host_thunk_8, host_thunk_9, host_thunk_10, host_thunk_11,
    host_thunk_12, host_thunk_13, host_thunk_14, host_thunk_15,
    host_thunk_16, host_thunk_17, host_thunk_18, host_thunk_19,
    host_thunk_20, host_thunk_21, host_thunk_22, host_thunk_23,
    host_thunk_24, host_thunk_25
};

/* ======================================================================== */
/* Registry: configuration, lookup, binding                                  */
/* ======================================================================== */

void j_host_builtins_set(JState* s, JHostBuiltinSet set) {
    size_t i;
    if (s == NULL) abort();
    if (s->builtins.configured) abort();
    if (set != J_HOST_SET_NONE && set != J_HOST_SET_CORE) abort();
    if (s->vm.frame_len != 0 || s->vm.running) abort();

    s->builtins.configured = true;
    s->builtins.core = (set == J_HOST_SET_CORE);
    for (i = 0; i < (size_t)J_HOST_REGISTRY_SLOTS; ++i) {
        s->builtins.inline_slots[i] = j_value_null();
    }
    s->builtins.slots = s->builtins.inline_slots;
    /* Buffer-root the slot array so every cached handle survives collection.
     * The base (&slots) is a stable field of the JState. */
    s->builtins.slots_root =
        j_root_buffer(s, &s->builtins.slots, (size_t)J_HOST_REGISTRY_SLOTS);
}

static size_t host_find_builtin(const char* name, size_t name_len) {
    size_t i;
    for (i = 0; i < (size_t)J_HOST_BUILTIN_COUNT; ++i) {
        if (host_equal_bytes(name, name_len, j_host_core_table[i].name)) {
            return i;
        }
    }
    return (size_t)J_HOST_BUILTIN_COUNT;
}

static size_t host_find_class(const char* name, size_t name_len) {
    size_t i;
    for (i = 0; i < (size_t)J_HOST_CLASS_COUNT; ++i) {
        if (host_equal_bytes(name, name_len, j_host_class_names[i])) {
            return i;
        }
    }
    return (size_t)J_HOST_CLASS_COUNT;
}

static JValue host_bind_slot(JState* s, size_t index) {
    JHostRegistry* r = &s->builtins;
    const JHostBuiltinDesc* d = &j_host_core_table[index];
    size_t mark;
    JValue name;
    JValue fn;

    if (r->slots[index].tag != JV_NULL) {
        return r->slots[index];
    }
    mark = j_root_mark(s);
    if (j_string_new(s, d->name, strlen(d->name), &name) != JR_OK) {
        abort();
    }
    j_root_push(s, &name);
    fn = j_function_new(s, name, d->arity, d->variadic,
                        host_thunk_table[index]);
    j_root_push(s, &fn);
    s->builtins.slots[index] = fn;
    j_root_restore(s, mark);
    return fn;
}

JValue j_host_builtin(JState* s, const char* name, size_t name_len) {
    size_t index;
    if (s == NULL) abort();
    if (!s->builtins.configured || !s->builtins.core ||
        s->builtins.slots == NULL) {
        return j_value_null();
    }
    if (name == NULL || name_len == 0) return j_value_null();
    index = host_find_builtin(name, name_len);
    if (index >= (size_t)J_HOST_BUILTIN_COUNT) return j_value_null();
    return host_bind_slot(s, index);
}

bool j_host_builtin_exists(const JState* s, const char* name, size_t len) {
    if (s == NULL) return false;
    if (!s->builtins.configured || !s->builtins.core) return false;
    if (name == NULL || len == 0) return false;
    return host_find_builtin(name, len) < (size_t)J_HOST_BUILTIN_COUNT;
}

bool j_host_class_exists(const JState* s, const char* name, size_t len) {
    if (s == NULL) return false;
    if (!s->builtins.configured || !s->builtins.core) return false;
    if (name == NULL || len == 0) return false;
    return host_find_class(name, len) < (size_t)J_HOST_CLASS_COUNT;
}

JValue j_host_bind_builtin(JState* s, const char* name, size_t len) {
    size_t index;
    if (s == NULL) abort();
    if (!s->builtins.configured || !s->builtins.core ||
        s->builtins.slots == NULL || name == NULL || len == 0) {
        return j_value_null();
    }
    index = host_find_builtin(name, len);
    if (index >= (size_t)J_HOST_BUILTIN_COUNT) return j_value_null();
    return host_bind_slot(s, index);
}

JValue j_host_bind_class(JState* s, const char* name, size_t len) {
    size_t index;
    if (s == NULL) abort();
    if (!s->builtins.configured || !s->builtins.core ||
        s->builtins.slots == NULL || name == NULL || len == 0) {
        return j_value_null();
    }
    index = host_find_class(name, len);
    if (index >= (size_t)J_HOST_CLASS_COUNT) return j_value_null();
    return j_host_class_at(s, index);
}

bool j_host_reverse_builtin(JState* s, const void* fn_ptr, size_t* out_index) {
    size_t i;
    if (s == NULL || fn_ptr == NULL || out_index == NULL) return false;
    if (!s->builtins.configured || !s->builtins.core ||
        s->builtins.slots == NULL) {
        return false;
    }
    for (i = 0; i < (size_t)J_HOST_BUILTIN_COUNT; ++i) {
        if (s->builtins.slots[i].tag == JV_FUNCTION &&
            s->builtins.slots[i].as.ptr == fn_ptr) {
            *out_index = i;
            return true;
        }
    }
    return false;
}

bool j_host_reverse_class(JState* s, const void* cls_ptr, size_t* out_index) {
    size_t i;
    if (s == NULL || cls_ptr == NULL || out_index == NULL) return false;
    if (!s->builtins.configured || !s->builtins.core ||
        s->builtins.slots == NULL) {
        return false;
    }
    for (i = 0; i < (size_t)J_HOST_CLASS_COUNT; ++i) {
        size_t slot = (size_t)J_HOST_BUILTIN_COUNT + i;
        if (s->builtins.slots[slot].tag == JV_OBJECT &&
            s->builtins.slots[slot].as.ptr == cls_ptr) {
            *out_index = i;
            return true;
        }
    }
    return false;
}

JValue j_host_builtin_name(JState* s, size_t index) {
    if (s == NULL) abort();
    if (index >= (size_t)J_HOST_BUILTIN_COUNT) return j_value_null();
    if (s->builtins.slots == NULL ||
        s->builtins.slots[index].tag != JV_FUNCTION) {
        return j_value_null();
    }
    return j_function_name(s, s->builtins.slots[index]);
}

JValue j_host_class_name(JState* s, size_t index) {
    if (s == NULL) abort();
    if (index >= (size_t)J_HOST_CLASS_COUNT) return j_value_null();
    {
        size_t slot = (size_t)J_HOST_BUILTIN_COUNT + index;
        if (s->builtins.slots == NULL ||
            s->builtins.slots[slot].tag != JV_OBJECT) {
            return j_value_null();
        }
        return j_class_name(s, s->builtins.slots[slot]);
    }
}
