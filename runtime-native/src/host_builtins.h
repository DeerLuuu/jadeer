#ifndef JADEER_HOST_BUILTINS_H
#define JADEER_HOST_BUILTINS_H

/* RN-J internal: frozen core builtin table, registry helpers and binding
 * lookup used by the .jbc loader/saver.  Public consumers use only the
 * declarations in include/jadeer_rt.h. */

#include "runtime_internal.h"

/* Frozen registry descriptor (docs/JADEER_HOST_BUILTINS_CONTRACT.md 2.1). */
typedef struct JHostBuiltinDesc {
    const char* name;      /* canonical "ns.name" (ASCII, NUL-terminated) */
    uint32_t    id;        /* stable numeric id (frozen table order) */
    size_t      arity;     /* fixed argument count */
    bool        variadic;  /* lower-bound argument semantics */
    uint32_t    caps;      /* capability bit mask (descriptive only) */
} JHostBuiltinDesc;

/* The core table, 100 rows in final Appendix A id order (defined in
 * host_builtins.c; the row index + 1 is the frozen id):
 *   ids 1..38   the frozen RN-J rows in their original order (RN-J 1..14,
 *               raw-byte FS 15..16, string/format 17..22, byte/float bits
 *               23..24, byte-sequence 25..26, batch-1 27..35, Exceptions
 *               v1 36..38) -- byte-for-byte unchanged;
 *   ids 39..44  t6 std.fs/std.env rows: fs.is_file, fs.mkdir, fs.remove,
 *               fs.rename, proc.env_has, proc.env_or;
 *   ids 45..63  t5 String methods: str.split .. str.join;
 *   ids 64..70  t4 Range rows: range.new/start/stop/step/size/is_empty/has;
 *   ids 71..89  t7 Array/Dictionary methods: arr.size .. arr.duplicate,
 *               dict.size .. dict.duplicate;
 *   ids 90..96  t6 std.io rows: io.write_line, io.write_err_line,
 *               io.write_bytes, io.write_err_bytes, io.read_line,
 *               io.read_all, io.read_all_bytes.
 *   ids 97..100 signal batch v1 (append-only): signal.connect,
 *               signal.disconnect, signal.is_connected, signal.snapshot.
 *   ids 101..112 Runtime Foundations std.json (append-only): json.parse,
 *               json.is_valid, json.stringify, json.stringify_pretty,
 *               json.kind, json.is_null, json.as_bool, json.as_int,
 *               json.as_float, json.as_string, json.as_array,
 *               json.as_object.
 *   ids 113..114 Runtime Foundations std.process (append-only): proc.run,
 *               proc.run_bytes (synchronous argv execution + capture).
 *   ids 115..123 Runtime Foundations std.path (append-only): path.join,
 *               path.normalize, path.basename, path.dirname, path.extname,
 *               path.stem, path.is_absolute, path.relative,
 *               path.separator (pure lexical functions).
 *   ids 124..129 Runtime Foundations std.fs extensions (append-only):
 *               fs.temp_dir, fs.temp_file, fs.temp_directory, fs.walk,
 *               fs.copy_file, fs.copy_tree.
 *   ids 130..139 Runtime Foundations std.log (append-only):
 *               log.default_logger, log.create, log.set_level, log.log,
 *               log.trace, log.debug, log.info, log.warn, log.error,
 *               log.close.
 *   ids 140..148 Runtime Foundations std.random (append-only):
 *               random.seed, random.randomize, random.next_u64,
 *               random.next_int, random.next_range, random.next_float,
 *               random.next_bool, random.choice, random.shuffle.
 * Binding is always by name; ids are the frozen registry/record ids. */
extern const JHostBuiltinDesc j_host_core_table[148];

/* The Host exception class names, base class first (9 rows; AssertionError
 * appended as index 8 for batch 1). */
extern const char* const j_host_class_names[9];

/* Indices into the Host class half of the registry (contract 2.4 order). */
enum {
    JHOST_CLASS_HOST_ERROR = 0,
    JHOST_CLASS_HOST_NOT_FOUND = 1,
    JHOST_CLASS_HOST_IO = 2,
    JHOST_CLASS_HOST_BAD_ARG = 3,
    JHOST_CLASS_HOST_RANGE = 4,
    JHOST_CLASS_HOST_INVALID_UTF8 = 5,
    JHOST_CLASS_HOST_BAD_STATE = 6,
    JHOST_CLASS_HOST_UNSERIALIZABLE = 7,
    JHOST_CLASS_ASSERTION_ERROR = 8
};

/* ---- Loader-side binding checks (phase 1; allocation-free) ---- */
bool j_host_builtin_exists(const JState* s, const char* name, size_t len);
bool j_host_class_exists(const JState* s, const char* name, size_t len);

/* ---- Loader phase 2: bind a name to the registry handle ----
 * Returns JV_NULL when the name is not registered (phase 1 already rejected
 * such images).  The first successful call creates and caches the handle. */
JValue j_host_bind_builtin(JState* s, const char* name, size_t len);
JValue j_host_bind_class(JState* s, const char* name, size_t len);

/* ---- Save-side reverse lookup (handle identity -> registry slot) ---- */
bool j_host_reverse_builtin(JState* s, const void* fn_ptr, size_t* out_index);
bool j_host_reverse_class(JState* s, const void* cls_ptr, size_t* out_index);

/* Name string of a cached binding / Host class (JV_STRING or JV_NULL). */
JValue j_host_builtin_name(JState* s, size_t index);
JValue j_host_class_name(JState* s, size_t index);

/* Lazily create (and cache) Host class `class_index`; JV_NULL when the
 * registry is not configured CORE.  Intermediate handles stay rooted. */
JValue j_host_class_at(JState* s, size_t class_index);

/* Exact uint64 -> BigInt (high/low 32-bit split; exported for unit tests). */
JValue j_host_u64_to_bigint(JState* s, uint64_t v);

/* Runtime Foundations std.log (contract 6.7): serialize `value` with the
 * exact compact json.stringify rules into a malloc'd buffer.  Returns the
 * shared writer's JR_ERR_UNSERIALIZABLE / JR_ERR_RANGE; *out_data is written
 * only on JR_OK.  Implemented in host_builtins.c for rtf_log.c. */
JResult rtf_json_compact_text(JState* s, JValue value, char** out_data,
                              size_t* out_len);

#endif /* JADEER_HOST_BUILTINS_H */
