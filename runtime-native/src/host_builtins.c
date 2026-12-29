#if !defined(_WIN32)
/* strtod_l / newlocale / freelocale (POSIX) need the POSIX.1-2008 / GNU
 * declarations; feature macros must precede every system header. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#endif

#include "host_builtins.h"

#include <errno.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Runtime Foundations std.process platform layer (contract section 4). */
#include "rtf_process.h"

/* Runtime Foundations std.path / std.fs extensions (contract section 5). */
#include "platform.h"
#include "rtf_path.h"
#include "rtf_fs_ext.h"

/* Runtime Foundations std.log / std.random (contract sections 6 and 7). */
#include "rtf_log.h"
#include "rtf_random.h"

/* num.float_bits emits the 8-byte IEEE-754 binary64 bit pattern. */
_Static_assert(sizeof(double) == sizeof(uint64_t),
               "num.float_bits requires a 64-bit double");

/* Locale-independent decimal -> binary64 (contract 2.5: the decimal point
 * is always '.' and the result must not depend on the host process locale).
 * R-F6 hardening: instead of the locale-sensitive strtod(), use the "C"
 * numeric locale explicitly (Windows _strtod_l, POSIX strtod_l).  A private
 * locale object is created and freed per call, so no process-global locale
 * state is read or modified.  The numeric text is pre-validated by the
 * callers (JSON number grammar / conv.float), so the C locale is exact. */
static double host_strtod_c(const char* s) {
#if defined(_WIN32)
    _locale_t loc = _create_locale(LC_NUMERIC, "C");
    double d;
    if (loc == NULL) return strtod(s, NULL); /* locale alloc failure fallback */
    d = _strtod_l(s, NULL, loc);
    _free_locale(loc);
    return d;
#else
    locale_t loc = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    double d;
    if (loc == (locale_t)0) return strtod(s, NULL);
    d = strtod_l(s, NULL, loc);
    freelocale(loc);
    return d;
#endif
}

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
    HB_BYTES_FNV1A64,
    HB_CONV_INT,
    HB_CONV_FLOAT,
    HB_CONV_BOOL,
    HB_CONV_STRING,
    HB_NUM_ABS,
    HB_NUM_MIN,
    HB_NUM_MAX,
    HB_PRINT_RENDER,
    HB_ASSERT_FAIL,
    HB_EXCEPTION_NEW,
    HB_EXCEPTION_MESSAGE,
    HB_EXCEPTION_WITH_CAUSE,
    /* ---- Appendix A final order: ids 39..96 (0-based enum index 38..95) ---- */
    HB_FS_IS_FILE,
    HB_FS_MKDIR,
    HB_FS_REMOVE,
    HB_FS_RENAME,
    HB_PROC_ENV_HAS,
    HB_PROC_ENV_OR,
    HB_STR_SPLIT,
    HB_STR_TRIM,
    HB_STR_TRIM_START,
    HB_STR_TRIM_END,
    HB_STR_TRIM_CHARS,
    HB_STR_TRIM_START_CHARS,
    HB_STR_TRIM_END_CHARS,
    HB_STR_STRIP_EDGES,
    HB_STR_CONTAINS,
    HB_STR_FIND,
    HB_STR_RFIND,
    HB_STR_REPLACE,
    HB_STR_TO_UPPER,
    HB_STR_TO_LOWER,
    HB_STR_SUBSTR,
    HB_STR_LEFT,
    HB_STR_RIGHT,
    HB_STR_REPEAT,
    HB_STR_JOIN,
    HB_RANGE_NEW,
    HB_RANGE_START,
    HB_RANGE_STOP,
    HB_RANGE_STEP,
    HB_RANGE_SIZE,
    HB_RANGE_IS_EMPTY,
    HB_RANGE_HAS,
    HB_ARR_SIZE,
    HB_ARR_IS_EMPTY,
    HB_ARR_INSERT,
    HB_ARR_ERASE,
    HB_ARR_POP_AT,
    HB_ARR_CLEAR,
    HB_ARR_HAS,
    HB_ARR_FIND,
    HB_ARR_SLICE,
    HB_ARR_REVERSE,
    HB_ARR_SORT,
    HB_ARR_DUPLICATE,
    HB_DICT_SIZE,
    HB_DICT_IS_EMPTY,
    HB_DICT_HAS,
    HB_DICT_ERASE,
    HB_DICT_CLEAR,
    HB_DICT_MERGE,
    HB_DICT_DUPLICATE,
    HB_IO_WRITE_LINE,
    HB_IO_WRITE_ERR_LINE,
    HB_IO_WRITE_BYTES,
    HB_IO_WRITE_ERR_BYTES,
    HB_IO_READ_LINE,
    HB_IO_READ_ALL,
    HB_IO_READ_ALL_BYTES,
    /* ---- signal batch v1: Appendix A ids 97..100 (append-only) ---- */
    HB_SIGNAL_CONNECT,
    HB_SIGNAL_DISCONNECT,
    HB_SIGNAL_IS_CONNECTED,
    HB_SIGNAL_SNAPSHOT,
    /* ---- Runtime Foundations std.json: Appendix A ids 101..112
     * (append-only; row order frozen by the foundations contract
     * appendix A / section 3). ---- */
    HB_JSON_PARSE,
    HB_JSON_IS_VALID,
    HB_JSON_STRINGIFY,
    HB_JSON_STRINGIFY_PRETTY,
    HB_JSON_KIND,
    HB_JSON_IS_NULL,
    HB_JSON_AS_BOOL,
    HB_JSON_AS_INT,
    HB_JSON_AS_FLOAT,
    HB_JSON_AS_STRING,
    HB_JSON_AS_ARRAY,
    HB_JSON_AS_OBJECT,
    /* ---- Runtime Foundations std.process: Appendix A ids 113..114
     * (append-only; row order frozen by the foundations contract
     * appendix A / section 4). ---- */
    HB_PROC_RUN,
    HB_PROC_RUN_BYTES,
    /* ---- Runtime Foundations std.path: Appendix A ids 115..123
     * (append-only; row order frozen by the foundations contract
     * appendix A / section 5). ---- */
    HB_PATH_JOIN,
    HB_PATH_NORMALIZE,
    HB_PATH_BASENAME,
    HB_PATH_DIRNAME,
    HB_PATH_EXTNAME,
    HB_PATH_STEM,
    HB_PATH_IS_ABSOLUTE,
    HB_PATH_RELATIVE,
    HB_PATH_SEPARATOR,
    /* ---- Runtime Foundations std.fs extensions: Appendix A ids 124..129
     * (append-only; row order frozen by the foundations contract
     * appendix A / section 5.7). ---- */
    HB_FS_TEMP_DIR,
    HB_FS_TEMP_FILE,
    HB_FS_TEMP_DIRECTORY,
    HB_FS_WALK,
    HB_FS_COPY_FILE,
    HB_FS_COPY_TREE,
    /* ---- Runtime Foundations std.log: Appendix A ids 130..139
     * (append-only; row order frozen by the foundations contract
     * appendix A / section 6). ---- */
    HB_LOG_DEFAULT_LOGGER,
    HB_LOG_CREATE,
    HB_LOG_SET_LEVEL,
    HB_LOG_LOG,
    HB_LOG_TRACE,
    HB_LOG_DEBUG,
    HB_LOG_INFO,
    HB_LOG_WARN,
    HB_LOG_ERROR,
    HB_LOG_CLOSE,
    /* ---- Runtime Foundations std.random: Appendix A ids 140..148
     * (append-only; row order frozen by the foundations contract
     * appendix A / section 7). ---- */
    HB_RANDOM_SEED,
    HB_RANDOM_RANDOMIZE,
    HB_RANDOM_NEXT_U64,
    HB_RANDOM_NEXT_INT,
    HB_RANDOM_NEXT_RANGE,
    HB_RANDOM_NEXT_FLOAT,
    HB_RANDOM_NEXT_BOOL,
    HB_RANDOM_CHOICE,
    HB_RANDOM_SHUFFLE,
    /* ---- async v1: Appendix A ids 149..152 (append-only; contract
     * section 4.2).  Compiler-internal names; users see only
     * std.async.spawn / sleep / yield_now. ---- */
    HB_ASYNC_NEW_TASK,
    HB_ASYNC_TRY_START,
    HB_ASYNC_SLEEP,
    HB_ASYNC_YIELD_NOW
};

const JHostBuiltinDesc j_host_core_table[152] = {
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
    {"fs.write_bytes", 15u, 2u, false, J_HOST_CAP_FS},
    {"fs.read_bytes", 16u, 1u, false, J_HOST_CAP_FS},
    {"str.len", 17u, 1u, false, J_HOST_CAP_STR},
    {"str.at", 18u, 2u, false, J_HOST_CAP_STR},
    {"str.starts_with", 19u, 2u, false, J_HOST_CAP_STR},
    {"str.ends_with", 20u, 2u, false, J_HOST_CAP_STR},
    {"str.from_int", 21u, 1u, false, J_HOST_CAP_STR},
    {"str.from_bool", 22u, 1u, false, J_HOST_CAP_STR},
    {"str.utf8_bytes", 23u, 1u, false, J_HOST_CAP_STR},
    {"num.float_bits", 24u, 1u, false, J_HOST_CAP_NUM},
    {"bytes.concat", 25u, 1u, false, J_HOST_CAP_BYTES},
    {"bytes.fnv1a64", 26u, 1u, false, J_HOST_CAP_BYTES},
    {"conv.int", 27u, 1u, false, J_HOST_CAP_STR},
    {"conv.float", 28u, 1u, false, J_HOST_CAP_STR},
    {"conv.bool", 29u, 1u, false, J_HOST_CAP_STR},
    {"conv.string", 30u, 1u, false, J_HOST_CAP_STR},
    {"num.abs", 31u, 1u, false, J_HOST_CAP_NUM},
    {"num.min", 32u, 2u, true, J_HOST_CAP_NUM},
    {"num.max", 33u, 2u, true, J_HOST_CAP_NUM},
    {"print.render", 34u, 1u, false, J_HOST_CAP_STR},
    {"assert.fail", 35u, 1u, false, J_HOST_CAP_STR},
    {"exception.new", 36u, 2u, false, J_HOST_CAP_STR},
    {"exception.message", 37u, 1u, false, J_HOST_CAP_STR},
    {"exception.with_cause", 38u, 2u, false, J_HOST_CAP_STR},
    /* t6 std.fs rows: Appendix A ids 39..42. */
    {"fs.is_file", 39u, 1u, false, J_HOST_CAP_FS},
    {"fs.mkdir", 40u, 2u, false, J_HOST_CAP_FS},
    {"fs.remove", 41u, 1u, false, J_HOST_CAP_FS},
    {"fs.rename", 42u, 2u, false, J_HOST_CAP_FS},
    /* t6 std.env rows: Appendix A ids 43..44. */
    {"proc.env_has", 43u, 1u, false, J_HOST_CAP_PROC},
    {"proc.env_or", 44u, 2u, false, J_HOST_CAP_PROC},
    /* t5 String-method rows: Appendix A ids 45..63. */
    {"str.split", 45u, 2u, false, J_HOST_CAP_STR},
    {"str.trim", 46u, 1u, false, J_HOST_CAP_STR},
    {"str.trim_start", 47u, 1u, false, J_HOST_CAP_STR},
    {"str.trim_end", 48u, 1u, false, J_HOST_CAP_STR},
    {"str.trim_chars", 49u, 2u, false, J_HOST_CAP_STR},
    {"str.trim_start_chars", 50u, 2u, false, J_HOST_CAP_STR},
    {"str.trim_end_chars", 51u, 2u, false, J_HOST_CAP_STR},
    {"str.strip_edges", 52u, 3u, false, J_HOST_CAP_STR},
    {"str.contains", 53u, 2u, false, J_HOST_CAP_STR},
    {"str.find", 54u, 2u, false, J_HOST_CAP_STR},
    {"str.rfind", 55u, 2u, false, J_HOST_CAP_STR},
    {"str.replace", 56u, 3u, false, J_HOST_CAP_STR},
    {"str.to_upper", 57u, 1u, false, J_HOST_CAP_STR},
    {"str.to_lower", 58u, 1u, false, J_HOST_CAP_STR},
    {"str.substr", 59u, 3u, false, J_HOST_CAP_STR},
    {"str.left", 60u, 2u, false, J_HOST_CAP_STR},
    {"str.right", 61u, 2u, false, J_HOST_CAP_STR},
    {"str.repeat", 62u, 2u, false, J_HOST_CAP_STR},
    {"str.join", 63u, 2u, false, J_HOST_CAP_STR},
    /* t4 Range rows: Appendix A ids 64..70. */
    {"range.new", 64u, 3u, false, J_HOST_CAP_NUM},
    {"range.start", 65u, 1u, false, J_HOST_CAP_NUM},
    {"range.stop", 66u, 1u, false, J_HOST_CAP_NUM},
    {"range.step", 67u, 1u, false, J_HOST_CAP_NUM},
    {"range.size", 68u, 1u, false, J_HOST_CAP_NUM},
    {"range.is_empty", 69u, 1u, false, J_HOST_CAP_NUM},
    {"range.has", 70u, 2u, false, J_HOST_CAP_NUM},
    /* t7 Array/Dictionary method rows: Appendix A ids 71..89. */
    {"arr.size", 71u, 1u, false, J_HOST_CAP_NUM},
    {"arr.is_empty", 72u, 1u, false, J_HOST_CAP_NUM},
    {"arr.insert", 73u, 3u, false, J_HOST_CAP_NUM},
    {"arr.erase", 74u, 2u, false, J_HOST_CAP_NUM},
    {"arr.pop_at", 75u, 2u, false, J_HOST_CAP_NUM},
    {"arr.clear", 76u, 1u, false, J_HOST_CAP_NUM},
    {"arr.has", 77u, 2u, false, J_HOST_CAP_NUM},
    {"arr.find", 78u, 2u, false, J_HOST_CAP_NUM},
    {"arr.slice", 79u, 3u, false, J_HOST_CAP_NUM},
    {"arr.reverse", 80u, 1u, false, J_HOST_CAP_NUM},
    {"arr.sort", 81u, 1u, false, J_HOST_CAP_NUM},
    {"arr.duplicate", 82u, 1u, false, J_HOST_CAP_NUM},
    {"dict.size", 83u, 1u, false, J_HOST_CAP_NUM},
    {"dict.is_empty", 84u, 1u, false, J_HOST_CAP_NUM},
    {"dict.has", 85u, 2u, false, J_HOST_CAP_NUM},
    {"dict.erase", 86u, 2u, false, J_HOST_CAP_NUM},
    {"dict.clear", 87u, 1u, false, J_HOST_CAP_NUM},
    {"dict.merge", 88u, 3u, false, J_HOST_CAP_NUM},
    {"dict.duplicate", 89u, 1u, false, J_HOST_CAP_NUM},
    /* t6 std.io rows: Appendix A ids 90..96. */
    {"io.write_line", 90u, 1u, false, J_HOST_CAP_IO},
    {"io.write_err_line", 91u, 1u, false, J_HOST_CAP_IO},
    {"io.write_bytes", 92u, 1u, false, J_HOST_CAP_IO},
    {"io.write_err_bytes", 93u, 1u, false, J_HOST_CAP_IO},
    {"io.read_line", 94u, 0u, false, J_HOST_CAP_IO},
    {"io.read_all", 95u, 0u, false, J_HOST_CAP_IO},
    {"io.read_all_bytes", 96u, 0u, false, J_HOST_CAP_IO},
    /* signal batch v1 rows: Appendix A ids 97..100 (append-only; id order
     * frozen by docs/JADEER_SIGNAL_CONTRACT.md section 8.3).  The rows are
     * bound by name through the existing v2 HOST_BUILTIN record; the
     * emitter is the only user-visible entry point. */
    {"signal.connect", 97u, 3u, false, J_HOST_CAP_SIGNAL},
    {"signal.disconnect", 98u, 3u, false, J_HOST_CAP_SIGNAL},
    {"signal.is_connected", 99u, 3u, false, J_HOST_CAP_SIGNAL},
    {"signal.snapshot", 100u, 2u, false, J_HOST_CAP_SIGNAL},
    /* Runtime Foundations std.json rows: Appendix A ids 101..112
     * (append-only; pure, J_HOST_CAP_JSON descriptive metadata). */
    {"json.parse", 101u, 1u, false, J_HOST_CAP_JSON},
    {"json.is_valid", 102u, 1u, false, J_HOST_CAP_JSON},
    {"json.stringify", 103u, 1u, false, J_HOST_CAP_JSON},
    {"json.stringify_pretty", 104u, 2u, false, J_HOST_CAP_JSON},
    {"json.kind", 105u, 1u, false, J_HOST_CAP_JSON},
    {"json.is_null", 106u, 1u, false, J_HOST_CAP_JSON},
    {"json.as_bool", 107u, 1u, false, J_HOST_CAP_JSON},
    {"json.as_int", 108u, 1u, false, J_HOST_CAP_JSON},
    {"json.as_float", 109u, 1u, false, J_HOST_CAP_JSON},
    {"json.as_string", 110u, 1u, false, J_HOST_CAP_JSON},
    {"json.as_array", 111u, 1u, false, J_HOST_CAP_JSON},
    {"json.as_object", 112u, 1u, false, J_HOST_CAP_JSON},
    /* Runtime Foundations std.process rows: Appendix A ids 113..114
     * (append-only; the two synchronous run/capture rows; J_HOST_CAP_PROC
     * is the existing descriptive capability bit). */
    {"proc.run", 113u, 5u, false, J_HOST_CAP_PROC},
    {"proc.run_bytes", 114u, 5u, false, J_HOST_CAP_PROC},
    /* Runtime Foundations std.path rows: Appendix A ids 115..123
     * (append-only; pure lexical functions, J_HOST_CAP_PATH descriptive
     * metadata). */
    {"path.join", 115u, 1u, false, J_HOST_CAP_PATH},
    {"path.normalize", 116u, 1u, false, J_HOST_CAP_PATH},
    {"path.basename", 117u, 1u, false, J_HOST_CAP_PATH},
    {"path.dirname", 118u, 1u, false, J_HOST_CAP_PATH},
    {"path.extname", 119u, 1u, false, J_HOST_CAP_PATH},
    {"path.stem", 120u, 1u, false, J_HOST_CAP_PATH},
    {"path.is_absolute", 121u, 1u, false, J_HOST_CAP_PATH},
    {"path.relative", 122u, 2u, false, J_HOST_CAP_PATH},
    {"path.separator", 123u, 0u, false, J_HOST_CAP_PATH},
    /* Runtime Foundations std.fs extension rows: Appendix A ids 124..129
     * (append-only; the six temp/walk/copy rows; J_HOST_CAP_FS is the
     * existing descriptive capability bit). */
    {"fs.temp_dir", 124u, 0u, false, J_HOST_CAP_FS},
    {"fs.temp_file", 125u, 1u, false, J_HOST_CAP_FS},
    {"fs.temp_directory", 126u, 1u, false, J_HOST_CAP_FS},
    {"fs.walk", 127u, 2u, false, J_HOST_CAP_FS},
    {"fs.copy_file", 128u, 3u, false, J_HOST_CAP_FS},
    {"fs.copy_tree", 129u, 3u, false, J_HOST_CAP_FS},
    /* Runtime Foundations std.log rows: Appendix A ids 130..139
     * (append-only; J_HOST_CAP_LOG is descriptive metadata only). */
    {"log.default_logger", 130u, 0u, false, J_HOST_CAP_LOG},
    {"log.create", 131u, 3u, false, J_HOST_CAP_LOG},
    {"log.set_level", 132u, 2u, false, J_HOST_CAP_LOG},
    {"log.log", 133u, 5u, false, J_HOST_CAP_LOG},
    {"log.trace", 134u, 3u, false, J_HOST_CAP_LOG},
    {"log.debug", 135u, 3u, false, J_HOST_CAP_LOG},
    {"log.info", 136u, 3u, false, J_HOST_CAP_LOG},
    {"log.warn", 137u, 3u, false, J_HOST_CAP_LOG},
    {"log.error", 138u, 3u, false, J_HOST_CAP_LOG},
    {"log.close", 139u, 1u, false, J_HOST_CAP_LOG},
    /* Runtime Foundations std.random rows: Appendix A ids 140..148
     * (append-only; J_HOST_CAP_RANDOM is descriptive metadata only). */
    {"random.seed", 140u, 1u, false, J_HOST_CAP_RANDOM},
    {"random.randomize", 141u, 0u, false, J_HOST_CAP_RANDOM},
    {"random.next_u64", 142u, 0u, false, J_HOST_CAP_RANDOM},
    {"random.next_int", 143u, 1u, false, J_HOST_CAP_RANDOM},
    {"random.next_range", 144u, 2u, false, J_HOST_CAP_RANDOM},
    {"random.next_float", 145u, 0u, false, J_HOST_CAP_RANDOM},
    {"random.next_bool", 146u, 0u, false, J_HOST_CAP_RANDOM},
    {"random.choice", 147u, 1u, false, J_HOST_CAP_RANDOM},
    {"random.shuffle", 148u, 1u, false, J_HOST_CAP_RANDOM},
    /* async v1 rows: Appendix A ids 149..152 (append-only;
     * J_HOST_CAP_ASYNC is descriptive metadata only).  async.new_task is
     * variadic (minimum arity 1: fn + all arguments); it never starts the
     * task. */
    {"async.new_task", 149u, 1u, true, J_HOST_CAP_ASYNC},
    {"async.try_start", 150u, 1u, false, J_HOST_CAP_ASYNC},
    {"async.sleep", 151u, 1u, false, J_HOST_CAP_ASYNC},
    {"async.yield_now", 152u, 0u, false, J_HOST_CAP_ASYNC}
};

const char* const j_host_class_names[9] = {
    "HostError",
    "HostNotFound",
    "HostIO",
    "HostBadArg",
    "HostRange",
    "HostInvalidUtf8",
    "HostBadState",
    "HostUnserializable",
    "AssertionError"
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

/* t4: a language int argument in either representation (a NULL BigInt handle
 * is not a valid int). */
static bool host_arg_is_int(const JValue* args, size_t i) {
    return j_value_is_int(args[i]) &&
           !(args[i].tag == JV_BIGINT && args[i].as.ptr == NULL);
}

static bool host_arg_is_range(const JValue* args, size_t i) {
    return args[i].tag == JV_RANGE && args[i].as.ptr != NULL;
}

/* UTF-8 scalar width from its lead byte.  JString guarantees valid RFC 3629
 * UTF-8, so callers only use this on bytes of a validated JString.  Only the
 * >4GB fallback of HB_STR_AT needs it now. */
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

/* A fresh Array[int] with one language int 0..255 per supplied byte, in
 * order.  Every element is the JV_INT immediate (no allocation, no GC
 * object per byte); only the array object itself allocates.  The growing
 * array stays rooted across the element pushes.  The caller stores the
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
/* Batch-1 helpers: print formatting, conversions, math and assert          */
/* ======================================================================== */

typedef struct HostBuf {
    char* data;
    size_t len;
    size_t cap;
} HostBuf;

static void host_buf_reserve(HostBuf* b, size_t extra) {
    size_t need;
    size_t cap;
    char* grown;
    if (extra > SIZE_MAX - b->len) j_rt_oom();
    need = b->len + extra;
    if (need <= b->cap) return;
    cap = b->cap == 0 ? 64u : b->cap;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap = cap * 2u;
    }
    grown = (char*)realloc(b->data, cap);
    if (grown == NULL) j_rt_oom();
    b->data = grown;
    b->cap = cap;
}

static void host_buf_append(HostBuf* b, const char* s, size_t n) {
    if (n == 0) return;
    host_buf_reserve(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
}

static void host_buf_putc(HostBuf* b, char c) {
    host_buf_reserve(b, 1u);
    b->data[b->len] = c;
    b->len += 1u;
}

static void host_buf_puts(HostBuf* b, const char* s) {
    host_buf_append(b, s, strlen(s));
}

/* 0 = finite, 1 = infinity, 2 = NaN. */
static int host_float_kind(double x) {
    uint64_t bits;
    memcpy(&bits, &x, sizeof bits);
    if ((bits & UINT64_C(0x7ff0000000000000)) !=
        UINT64_C(0x7ff0000000000000)) {
        return 0;
    }
    if ((bits & UINT64_C(0x000fffffffffffff)) != 0) return 2;
    return 1;
}

/* ------------------------------------------------------------------------
 * Exact shortest round-trip decimal search (Rust f64 Debug formatting).
 *
 * Rust prints the shortest decimal inside the round-to-nearest-even interval
 *   [x - ulp_down/2, x + ulp_up/2]
 * (endpoints included iff the binary significand is even), nearest to x; on
 * an exact tie the LARGER magnitude wins (rustc 1.98.1 verified: "110000000000000.12"
 * -> "110000000000000.13", "-...125" -> "-...13").  The interval is asymmetric
 * at a binade bottom (ulp_down = ulp_up / 2), so printf's "nearest p-digit
 * decimal" heuristic misses the shorter candidate there (e.g. 2^-25, 2^-24,
 * 2^-788).  We therefore test candidate decimals exactly with a small fixed
 * base-1e9 unsigned integer (at most ~342 digits occur here).
 *
 * With x = m * 2^e (m = 53-bit significand, e in [-1074, 971]) the interval
 * in units of 2^(e-2) is [L, U] = [4m - (m==2^52 ? 1 : 2), 4m + 2] and x is
 * 4m.  A candidate d * 10^q is checked against [L, U] by scaling both sides
 * with non-negative powers of 10 and 2 only:
 *   d * 10^max(q,0) * 2^max(2-e,0)   vs.   C * 2^max(e-2,0) * 10^max(-q,0).
 * --------------------------------------------------------------------- */

#define HOST_B10_LIMBS 64 /* 576 decimal digits: ample for all binary64 cases */

typedef struct HostB10 {
    uint32_t w[HOST_B10_LIMBS]; /* base 1e9, little-endian */
    int n;
} HostB10;

static const uint64_t host_pow10_u64[19] = {
    1ULL, 10ULL, 100ULL, 1000ULL, 10000ULL, 100000ULL, 1000000ULL,
    10000000ULL, 100000000ULL, 1000000000ULL, 10000000000ULL,
    100000000000ULL, 1000000000000ULL, 10000000000000ULL,
    100000000000000ULL, 1000000000000000ULL, 10000000000000000ULL,
    100000000000000000ULL, 1000000000000000000ULL
};

static void hb10_set_u64(HostB10* b, uint64_t v) {
    int i;
    for (i = 0; i < HOST_B10_LIMBS; ++i) b->w[i] = 0;
    b->n = 0;
    while (v != 0) {
        b->w[b->n] = (uint32_t)(v % 1000000000ULL);
        b->n = b->n + 1;
        v = v / 1000000000ULL;
    }
}

static void hb10_trim(HostB10* b) {
    while (b->n > 0 && b->w[b->n - 1] == 0) b->n = b->n - 1;
}

static int hb10_cmp(const HostB10* a, const HostB10* b) {
    int i;
    if (a->n != b->n) return a->n < b->n ? -1 : 1;
    for (i = a->n - 1; i >= 0; --i) {
        if (a->w[i] != b->w[i]) return a->w[i] < b->w[i] ? -1 : 1;
    }
    return 0;
}

static void hb10_mul_small(HostB10* b, uint32_t k) {
    uint64_t carry = 0;
    int i;
    if (k == 1u) return;
    for (i = 0; i < b->n; ++i) {
        uint64_t t = (uint64_t)b->w[i] * (uint64_t)k + carry;
        b->w[i] = (uint32_t)(t % 1000000000ULL);
        carry = t / 1000000000ULL;
    }
    while (carry != 0) {
        if (b->n < HOST_B10_LIMBS) {
            b->w[b->n] = (uint32_t)(carry % 1000000000ULL);
            b->n = b->n + 1;
        }
        carry = carry / 1000000000ULL;
    }
}

static void hb10_mul_pow10(HostB10* b, int k) {
    static const uint32_t p10[9] = {
        1u, 10u, 100u, 1000u, 10000u, 100000u, 1000000u, 10000000u, 100000000u
    };
    int whole;
    int rem;
    int i;
    if (k <= 0 || b->n == 0) return;
    whole = k / 9;
    rem = k % 9;
    if (whole > 0) {
        for (i = b->n - 1; i >= 0; --i) {
            if (i + whole < HOST_B10_LIMBS) b->w[i + whole] = b->w[i];
        }
        for (i = 0; i < whole && i < HOST_B10_LIMBS; ++i) b->w[i] = 0;
        b->n = b->n + whole;
        if (b->n > HOST_B10_LIMBS) b->n = HOST_B10_LIMBS;
    }
    if (rem > 0) hb10_mul_small(b, p10[rem]);
}

static void hb10_mul_pow2(HostB10* b, int k) {
    while (k > 0) {
        int c = k > 29 ? 29 : k;
        hb10_mul_small(b, (uint32_t)1u << c);
        k = k - c;
    }
}

/* out = a - b, assuming a >= b. */
static void hb10_sub(const HostB10* a, const HostB10* b, HostB10* out) {
    int i;
    int64_t borrow = 0;
    out->n = a->n;
    for (i = 0; i < a->n; ++i) {
        int64_t t = (int64_t)a->w[i] - borrow - (i < b->n ? (int64_t)b->w[i] : 0);
        if (t < 0) {
            t = t + 1000000000;
            borrow = 1;
        } else {
            borrow = 0;
        }
        out->w[i] = (uint32_t)t;
    }
    hb10_trim(out);
}

/* Build the two scaled integers for comparing d*10^q with c*2^(e-2). */
static void host_b10_scaled(uint64_t d, int q, uint64_t c, int e,
                            HostB10* dec, HostB10* bin) {
    int qpos = q > 0 ? q : 0;
    int qneg = q < 0 ? -q : 0;
    int e2 = e - 2;
    int s2 = e2 < 0 ? -e2 : 0;
    int sb = e2 > 0 ? e2 : 0;
    hb10_set_u64(dec, d);
    if (qpos > 0) hb10_mul_pow10(dec, qpos);
    if (s2 > 0) hb10_mul_pow2(dec, s2);
    hb10_set_u64(bin, c);
    if (sb > 0) hb10_mul_pow2(bin, sb);
    if (qneg > 0) hb10_mul_pow10(bin, qneg);
}

/* compare d*10^q with c*2^(e-2): -1 / 0 / 1 */
static int host_b10_cmp_dec_bin(uint64_t d, int q, uint64_t c, int e) {
    HostB10 a;
    HostB10 b;
    host_b10_scaled(d, q, c, e, &a, &b);
    return hb10_cmp(&a, &b);
}

/* compare decimal values d1*10^q1 and d2*10^q2 exactly */
static int host_b10_cmp_dec_dec(uint64_t d1, int q1, uint64_t d2, int q2) {
    HostB10 a;
    HostB10 b;
    hb10_set_u64(&a, d1);
    hb10_set_u64(&b, d2);
    if (q1 > q2) hb10_mul_pow10(&a, q1 - q2);
    else if (q2 > q1) hb10_mul_pow10(&b, q2 - q1);
    return hb10_cmp(&a, &b);
}

/* compare |d1*10^q1 - x| with |d2*10^q2 - x| where x = X*2^(e-2) */
static int host_b10_cmp_dist(uint64_t d1, int q1, uint64_t d2, int q2,
                             uint64_t X, int e) {
    int qmin = q1 < q2 ? q1 : q2;
    int qneg = qmin < 0 ? -qmin : 0;
    int e2 = e - 2;
    int s2 = e2 < 0 ? -e2 : 0;
    int sb = e2 > 0 ? e2 : 0;
    HostB10 y1;
    HostB10 y2;
    HostB10 xs;
    HostB10 dist1;
    HostB10 dist2;
    hb10_set_u64(&y1, d1);
    if (q1 + qneg > 0) hb10_mul_pow10(&y1, q1 + qneg);
    if (s2 > 0) hb10_mul_pow2(&y1, s2);
    hb10_set_u64(&y2, d2);
    if (q2 + qneg > 0) hb10_mul_pow10(&y2, q2 + qneg);
    if (s2 > 0) hb10_mul_pow2(&y2, s2);
    hb10_set_u64(&xs, X);
    if (sb > 0) hb10_mul_pow2(&xs, sb);
    if (qneg > 0) hb10_mul_pow10(&xs, qneg);
    if (hb10_cmp(&y1, &xs) >= 0) hb10_sub(&y1, &xs, &dist1);
    else hb10_sub(&xs, &y1, &dist1);
    if (hb10_cmp(&y2, &xs) >= 0) hb10_sub(&y2, &xs, &dist2);
    else hb10_sub(&xs, &y2, &dist2);
    return hb10_cmp(&dist1, &dist2);
}

static void host_format_f64(double x, char* out) {
    char sci[64];
    char digits[32];
    int kind = host_float_kind(x);
    uint64_t bits;
    int neg;
    double ax;
    int nd;
    int i;
    int e10;
    char* p;

    if (kind == 2) {
        memcpy(out, "NaN", 4);
        return;
    }
    memcpy(&bits, &x, sizeof bits);
    neg = (bits >> 63) != 0;
    if (kind == 1) {
        const char* lit = neg ? "-inf" : "inf";
        memcpy(out, lit, strlen(lit) + 1u);
        return;
    }
    ax = neg ? -x : x;
    if (ax == 0.0) {
        const char* lit = neg ? "-0.0" : "0.0";
        memcpy(out, lit, strlen(lit) + 1u);
        return;
    }
    {
        int expbits = (int)((bits >> 52) & 0x7ffu);
        uint64_t frac = bits & UINT64_C(0x000fffffffffffff);
        uint64_t m;
        int e;
        uint64_t L;
        uint64_t U;
        uint64_t X;
        int incl;
        uint64_t d17 = 0;
        int ep = 0;
        int j;
        int n;
        int best_n = 0;
        int best_e = 0;
        int best_q = 0;
        uint64_t best_d = 0;
        int found = 0;

        if (expbits == 0) {
            m = frac;
            e = -1074;
        } else {
            m = (UINT64_C(1) << 52) | frac;
            e = expbits - 1075;
        }
        if (m == (UINT64_C(1) << 52)) L = 4u * m - 1u;
        else L = 4u * m - 2u;
        U = 4u * m + 2u;
        X = 4u * m;
        incl = (m & 1u) == 0u;

        /* 17-digit correctly-rounded decimal gives the candidate windows:
         * the true nearest n-digit integers are within +-2 of these
         * truncations, so testing +-4 is conservative. */
        snprintf(sci, sizeof sci, "%.16e", ax);
        j = 0;
        while (sci[j] != '\0' && sci[j] != 'e' && sci[j] != 'E') {
            if (sci[j] >= '0' && sci[j] <= '9') {
                d17 = d17 * 10u + (uint64_t)(sci[j] - '0');
            }
            j = j + 1;
        }
        if (sci[j] == 'e' || sci[j] == 'E') {
            int esign = 1;
            j = j + 1;
            if (sci[j] == '-') {
                esign = -1;
                j = j + 1;
            } else if (sci[j] == '+') {
                j = j + 1;
            }
            while (sci[j] >= '0' && sci[j] <= '9') {
                ep = ep * 10 + (sci[j] - '0');
                j = j + 1;
            }
            ep = ep * esign;
        }
        for (n = 1; n <= 17 && !found; ++n) {
            uint64_t min_d = host_pow10_u64[n - 1];
            uint64_t max_d = host_pow10_u64[n] - 1u;
            int have = 0;
            int k;
            for (k = 0; k < 3; ++k) {
                int ee = ep - 1 + k;
                int q = ee - n + 1;
                int shift = n - 17 + (ep - ee);
                uint64_t dest;
                int64_t dd;
                if (shift >= 0) dest = d17 * host_pow10_u64[shift];
                else dest = d17 / host_pow10_u64[-shift];
                for (dd = (int64_t)dest - 4; dd <= (int64_t)dest + 4; ++dd) {
                    uint64_t d;
                    int cl;
                    int cu;
                    if (dd < 0) continue;
                    d = (uint64_t)dd;
                    if (d < min_d || d > max_d) continue;
                    cl = host_b10_cmp_dec_bin(d, q, L, e);
                    cu = host_b10_cmp_dec_bin(d, q, U, e);
                    if (incl) {
                        if (!(cl >= 0 && cu <= 0)) continue;
                    } else {
                        if (!(cl > 0 && cu < 0)) continue;
                    }
                    if (!have) {
                        have = 1;
                        best_d = d;
                        best_e = ee;
                        best_q = q;
                    } else {
                        int cdist = host_b10_cmp_dist(d, q, best_d, best_q, X, e);
                        if (cdist < 0 ||
                            (cdist == 0 &&
                             host_b10_cmp_dec_dec(d, q, best_d, best_q) > 0)) {
                            best_d = d;
                            best_e = ee;
                            best_q = q;
                        }
                    }
                }
            }
            if (have) {
                best_n = n;
                found = 1;
            }
        }
        if (found) {
            nd = best_n;
            for (i = nd - 1; i >= 0; --i) {
                digits[i] = (char)('0' + (int)(best_d % 10u));
                best_d = best_d / 10u;
            }
            e10 = best_e;
        } else {
            /* Defensive fallback (never reached for binary64): the 17-digit
             * printf text itself. */
            nd = 17;
            for (i = nd - 1; i >= 0; --i) {
                digits[i] = (char)('0' + (int)(d17 % 10u));
                d17 = d17 / 10u;
            }
            e10 = ep;
        }
        while (nd > 1 && digits[nd - 1] == '0') nd = nd - 1;
    }
    p = out;
    if (neg) {
        *p = '-';
        p = p + 1;
    }
    if (e10 >= -4 && e10 <= 15) {
        if (e10 >= 0) {
            int intlen = e10 + 1;
            if (nd <= intlen) {
                for (i = 0; i < nd; i = i + 1) {
                    *p = digits[i];
                    p = p + 1;
                }
                for (i = nd; i < intlen; i = i + 1) {
                    *p = '0';
                    p = p + 1;
                }
                *p = '.';
                p = p + 1;
                *p = '0';
                p = p + 1;
            } else {
                for (i = 0; i < intlen; i = i + 1) {
                    *p = digits[i];
                    p = p + 1;
                }
                *p = '.';
                p = p + 1;
                for (i = intlen; i < nd; i = i + 1) {
                    *p = digits[i];
                    p = p + 1;
                }
            }
        } else {
            *p = '0';
            p = p + 1;
            *p = '.';
            p = p + 1;
            for (i = 0; i < (-e10) - 1; i = i + 1) {
                *p = '0';
                p = p + 1;
            }
            for (i = 0; i < nd; i = i + 1) {
                *p = digits[i];
                p = p + 1;
            }
        }
    } else {
        char eb[16];
        int en = 0;
        int e = e10;
        *p = digits[0];
        p = p + 1;
        if (nd > 1) {
            *p = '.';
            p = p + 1;
            for (i = 1; i < nd; i = i + 1) {
                *p = digits[i];
                p = p + 1;
            }
        }
        *p = 'e';
        p = p + 1;
        if (e < 0) {
            *p = '-';
            p = p + 1;
            e = -e;
        }
        if (e == 0) {
            eb[en] = '0';
            en = en + 1;
        }
        while (e > 0) {
            eb[en] = (char)('0' + (e % 10));
            en = en + 1;
            e = e / 10;
        }
        while (en > 0) {
            en = en - 1;
            *p = eb[en];
            p = p + 1;
        }
    }
    *p = '\0';
}

static void host_render_bigint(JState* s, JValue v, HostBuf* b) {
    size_t cap = j_bigint_to_str_size(s, v);
    char* buf;
    if (cap == 0) return;
    buf = (char*)malloc(cap);
    if (buf == NULL) j_rt_oom();
    if (j_bigint_to_str(s, v, buf, cap) == JR_OK) {
        host_buf_append(b, buf, cap - 1u);
    }
    free(buf);
}

/* JV_INT renders the same decimal text as the identical BigInt value
 * (sign + digits, no leading zeros); no allocation and no BigInt object. */
static void host_render_i64(JValue v, HostBuf* b) {
    char tmp[24];
    int k = 0;
    int64_t x = v.as.i;
    uint64_t mag = j_int_i64_magnitude(x);
    if (mag == 0) {
        host_buf_putc(b, '0');
        return;
    }
    while (mag != 0) {
        tmp[k] = (char)('0' + (char)(mag % 10u));
        mag /= 10u;
        k = k + 1;
    }
    if (x < 0) {
        host_buf_putc(b, '-');
    }
    while (k > 0) {
        k = k - 1;
        host_buf_putc(b, tmp[k]);
    }
}

static void host_render_string(JState* s, JValue v, int nested, HostBuf* b) {
    const char* data = j_string_data(s, v);
    size_t len = j_string_len(s, v);
    size_t i;
    if (!nested) {
        host_buf_append(b, data, len);
        return;
    }
    host_buf_putc(b, '\'');
    for (i = 0; i < len; ++i) {
        char c = data[i];
        if (c == '\\') {
            host_buf_puts(b, "\\\\");
        } else if (c == '\'') {
            host_buf_puts(b, "\\'");
        } else if (c == '\n') {
            host_buf_puts(b, "\\n");
        } else if (c == '\r') {
            host_buf_puts(b, "\\r");
        } else if (c == '\t') {
            host_buf_puts(b, "\\t");
        } else {
            host_buf_putc(b, c);
        }
    }
    host_buf_putc(b, '\'');
}

/* t4: render a normal-form int value (JV_INT immediate or canonical BigInt)
 * with the same decimal text print(int) already uses. */
static void host_render_int_value(JState* s, JValue v, HostBuf* b) {
    if (v.tag == JV_INT) {
        host_render_i64(v, b);
    } else {
        host_render_bigint(s, v, b);
    }
}

/* Closures batch 6: in project mode the native function records carry the
 * canonical module-qualified name ("lib::add", "lib::Player.make"). print
 * renders the source-level name without that prefix (oracle program.function
 * names / class names are unqualified): return the offset after the last
 * "::" (0 when there is no qualifier). Lambda names ("lib$lambda$N") have
 * no "::" and are unaffected. */
static size_t host_callable_name_offset(const JString* name) {
    size_t i;
    size_t start = 0;
    if (name == NULL || name->data == NULL) return 0;
    for (i = 0; i + 1 < name->byte_len; ++i) {
        if (name->data[i] == ':' && name->data[i + 1] == ':') {
            start = i + 2;
            i++; /* skip the second colon */
        }
    }
    return start;
}

/* Returns 1 on success, 0 for an unsupported run-time value tag. */
static int host_render_value(JState* s, JValue v, int nested, int depth,
                             HostBuf* b) {
    if (depth > 1024) {
        host_buf_puts(b, "<...>");
        return 1;
    }
    switch (v.tag) {
    case JV_NULL:
        host_buf_puts(b, "null");
        return 1;
    case JV_BOOL:
        host_buf_puts(b, v.as.b ? "true" : "false");
        return 1;
    case JV_FLOAT: {
        char tmp[64];
        host_format_f64(v.as.f, tmp);
        host_buf_puts(b, tmp);
        return 1;
    }
    case JV_BIGINT:
        if (v.as.ptr == NULL) return 0;
        host_render_bigint(s, v, b);
        return 1;
    case JV_INT:
        host_render_i64(v, b);
        return 1;
    case JV_RANGE: {
        /* t4: range(start, stop) when step == 1, else range(start, stop, step);
         * components are decimal arbitrary-precision ints.  Top-level and
         * nested-in-container rendering use this same branch. */
        const JRange* rg = (const JRange*)v.as.ptr;
        if (rg == NULL) return 0;
        host_buf_puts(b, "range(");
        host_render_int_value(s, rg->start, b);
        host_buf_puts(b, ", ");
        host_render_int_value(s, rg->stop, b);
        if (!(rg->step.tag == JV_INT && rg->step.as.i == 1)) {
            host_buf_puts(b, ", ");
            host_render_int_value(s, rg->step, b);
        }
        host_buf_putc(b, ')');
        return 1;
    }
    case JV_STRING:
        if (v.as.ptr == NULL) return 0;
        host_render_string(s, v, nested, b);
        return 1;
    case JV_ARRAY: {
        const JArray* a = (const JArray*)v.as.ptr;
        size_t i;
        if (a == NULL) return 0;
        host_buf_putc(b, '[');
        for (i = 0; i < a->len; ++i) {
            if (i > 0) host_buf_puts(b, ", ");
            if (!host_render_value(s, a->items[i], 1, depth + 1, b)) {
                return 0;
            }
        }
        host_buf_putc(b, ']');
        return 1;
    }
    case JV_TUPLE: {
        const JTuple* t = (const JTuple*)v.as.ptr;
        size_t i;
        if (t == NULL) return 0;
        host_buf_putc(b, '(');
        for (i = 0; i < t->len; ++i) {
            if (i > 0) host_buf_puts(b, ", ");
            if (!host_render_value(s, t->items[i], 1, depth + 1, b)) {
                return 0;
            }
        }
        if (t->len == 1) host_buf_putc(b, ',');
        host_buf_putc(b, ')');
        return 1;
    }
    case JV_DICT: {
        const JDict* d = (const JDict*)v.as.ptr;
        size_t i;
        if (d == NULL) return 0;
        host_buf_putc(b, '{');
        for (i = 0; i < d->len; ++i) {
            if (i > 0) host_buf_puts(b, ", ");
            if (!host_render_value(s, d->entries[i].key, 1, depth + 1,
                                   b)) {
                return 0;
            }
            host_buf_puts(b, ": ");
            if (!host_render_value(s, d->entries[i].value, 1, depth + 1,
                                   b)) {
                return 0;
            }
        }
        host_buf_putc(b, '}');
        return 1;
    }
    case JV_SET: {
        const JSet* st = (const JSet*)v.as.ptr;
        size_t i;
        if (st == NULL) return 0;
        if (st->len == 0) {
            host_buf_puts(b, "set()");
            return 1;
        }
        host_buf_putc(b, '{');
        for (i = 0; i < st->len; ++i) {
            if (i > 0) host_buf_puts(b, ", ");
            if (!host_render_value(s, st->entries[i].key, 1, depth + 1,
                                   b)) {
                return 0;
            }
        }
        host_buf_putc(b, '}');
        return 1;
    }
    case JV_BYTECODE_FN: {
        /* Closures batch 6: a bare function value renders like the oracle's
         * print: names containing '.' are methods (Owner.name) and print as
         * <static method NAME>, every other name as <function NAME>. */
        const JBytecodeFunction* f;
        size_t i;
        size_t off;
        size_t name_len;
        int is_method = 0;
        if (v.as.ptr == NULL ||
            ((const JGcObject*)v.as.ptr)->kind != OBJ_BYTECODE_FN) {
            return 0;
        }
        f = (const JBytecodeFunction*)v.as.ptr;
        if (f->name == NULL) return 0;
        off = host_callable_name_offset(f->name);
        name_len = f->name->byte_len - off;
        for (i = off; i < f->name->byte_len; ++i) {
            if (f->name->data[i] == '.') {
                is_method = 1;
                break;
            }
        }
        host_buf_puts(b, is_method ? "<static method " : "<function ");
        host_buf_append(b, f->name->data + off, name_len);
        host_buf_putc(b, '>');
        return 1;
    }
    case JV_OBJECT: {
        const JGcObject* hdr;
        if (v.as.ptr == NULL) return 0;
        hdr = (const JGcObject*)v.as.ptr;
        if (hdr->kind == OBJ_THROWABLE) {
            /* Match/case batch 4: print.render also renders exception values
             * exactly like the oracle's `print(e)`: "Class: message" when the
             * throwable carries a message, "Class" otherwise. Previously the
             * throwable tag was unsupported (JR_ERR_BAD_TAG); this is a pure
             * append-only extension - every previously supported value renders
             * byte-identically. */
            const JThrowable* th = (const JThrowable*)v.as.ptr;
            if (th->cls == NULL || th->cls->name == NULL) return 0;
            host_buf_append(b, th->cls->name->data, th->cls->name->byte_len);
            if (th->message != NULL) {
                host_buf_puts(b, ": ");
                host_buf_append(b, th->message->data, th->message->byte_len);
            }
            return 1;
        }
        if (hdr->kind == OBJ_OBJECT) {
            /* Plain class instance: the oracle renders "<ClassName>". */
            const JObject* o = (const JObject*)v.as.ptr;
            if (o->class == NULL || o->class->name == NULL) return 0;
            host_buf_putc(b, '<');
            host_buf_append(b, o->class->name->data, o->class->name->byte_len);
            host_buf_putc(b, '>');
            return 1;
        }
        if (hdr->kind == OBJ_METHOD) {
            /* Closures batch 6: <bound method <target fn name>>. The target
             * is a bytecode function for language bound methods; host
             * function targets are also named for completeness. */
            const JBoundMethod* bm = (const JBoundMethod*)v.as.ptr;
            const JString* nm = NULL;
            if (bm->fn.tag == JV_BYTECODE_FN && bm->fn.as.ptr != NULL &&
                ((const JGcObject*)bm->fn.as.ptr)->kind == OBJ_BYTECODE_FN) {
                nm = ((const JBytecodeFunction*)bm->fn.as.ptr)->name;
            } else if (bm->fn.tag == JV_FUNCTION && bm->fn.as.ptr != NULL &&
                       ((const JGcObject*)bm->fn.as.ptr)->kind == OBJ_FUNCTION) {
                nm = ((const JFunction*)bm->fn.as.ptr)->name;
            }
            if (nm == NULL) return 0;
            {
                size_t off = host_callable_name_offset(nm);
                host_buf_puts(b, "<bound method ");
                host_buf_append(b, nm->data + off, nm->byte_len - off);
                host_buf_putc(b, '>');
            }
            return 1;
        }
        if (hdr->kind == OBJ_CLOSURE) {
            /* Closures batch 6: <closure <lambda fn name>>. */
            const JClosure* cl = (const JClosure*)v.as.ptr;
            const JBytecodeFunction* f;
            if (cl->fn.tag != JV_BYTECODE_FN || cl->fn.as.ptr == NULL ||
                ((const JGcObject*)cl->fn.as.ptr)->kind != OBJ_BYTECODE_FN) {
                return 0;
            }
            f = (const JBytecodeFunction*)cl->fn.as.ptr;
            if (f->name == NULL) return 0;
            host_buf_puts(b, "<closure ");
            host_buf_append(b, f->name->data, f->name->byte_len);
            host_buf_putc(b, '>');
            return 1;
        }
        return 0;
    }
    case JV_TASK:
        /* async v1: task handles render as the frozen oracle format. */
        host_buf_puts(b, "<task>");
        return 1;
    default:
        return 0;
    }
}

static int host_is_ascii_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
           c == '\f';
}

static int host_lower_eq(const char* s, size_t n, const char* lit) {
    size_t i;
    if (strlen(lit) != n) return 0;
    for (i = 0; i < n; ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != lit[i]) return 0;
    }
    return 1;
}

/* int(String): ws* [+-]? digit+ ws* (ASCII whitespace only). */
static int host_parse_int_string(JState* s, const char* data, size_t len,
                                 JValue* out) {
    size_t a = 0;
    size_t b = len;
    size_t p;
    size_t q;
    size_t start;
    size_t n;
    char* buf;
    JResult rc;
    while (a < b && host_is_ascii_ws(data[a])) a = a + 1;
    while (b > a && host_is_ascii_ws(data[b - 1])) b = b - 1;
    if (a >= b) return 0;
    p = a;
    if (data[p] == '+' || data[p] == '-') p = p + 1;
    if (p >= b) return 0;
    q = p;
    while (q < b) {
        if (data[q] < '0' || data[q] > '9') return 0;
        q = q + 1;
    }
    start = a;
    if (data[start] == '+') start = start + 1;
    n = b - start;
    buf = (char*)malloc(n + 1u);
    if (buf == NULL) j_rt_oom();
    memcpy(buf, data + start, n);
    buf[n] = '\0';
    rc = j_bigint_parse(s, buf, n, out);
    free(buf);
    return rc == JR_OK;
}

/* float(String): ws* [+-]? (inf|infinity|nan|decimal) ws*.  Returns 1 and
 * writes *out on success; the parsed NaN is always 0x7ff8000000000000. */
static int host_parse_float_string(const char* data, size_t len, double* out) {
    size_t a = 0;
    size_t b = len;
    size_t n;
    size_t p;
    size_t q;
    char* buf;
    int neg = 0;
    int ok = 1;
    int rc = 0;
    while (a < b && host_is_ascii_ws(data[a])) a = a + 1;
    while (b > a && host_is_ascii_ws(data[b - 1])) b = b - 1;
    if (a >= b) return 0;
    n = b - a;
    buf = (char*)malloc(n + 1u);
    if (buf == NULL) j_rt_oom();
    memcpy(buf, data + a, n);
    buf[n] = '\0';
    p = 0;
    if (buf[p] == '+' || buf[p] == '-') {
        neg = buf[p] == '-';
        p = p + 1;
    }
    if (host_lower_eq(buf + p, n - p, "inf") ||
        host_lower_eq(buf + p, n - p, "infinity")) {
        *out = neg ? -INFINITY : INFINITY;
        rc = 1;
    } else if (host_lower_eq(buf + p, n - p, "nan")) {
        uint64_t bits = UINT64_C(0x7ff8000000000000);
        memcpy(out, &bits, sizeof bits);
        rc = 1;
    } else {
        int before = 0;
        int after = 0;
        int ed = 0;
        q = p;
        while (q < n && buf[q] >= '0' && buf[q] <= '9') {
            q = q + 1;
            before = before + 1;
        }
        if (before == 0) {
            if (q < n && buf[q] == '.') {
                q = q + 1;
                while (q < n && buf[q] >= '0' && buf[q] <= '9') {
                    q = q + 1;
                    after = after + 1;
                }
                if (after == 0) ok = 0;
            } else {
                ok = 0;
            }
        } else if (q < n && buf[q] == '.') {
            q = q + 1;
            while (q < n && buf[q] >= '0' && buf[q] <= '9') q = q + 1;
        }
        if (ok && q < n && (buf[q] == 'e' || buf[q] == 'E')) {
            q = q + 1;
            if (q < n && (buf[q] == '+' || buf[q] == '-')) q = q + 1;
            while (q < n && buf[q] >= '0' && buf[q] <= '9') {
                q = q + 1;
                ed = ed + 1;
            }
            if (ed == 0) ok = 0;
        }
        if (ok && q == n) {
            *out = host_strtod_c(buf);
            rc = 1;
        }
    }
    free(buf);
    return rc;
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
/* Exact uint64 -> normal-form int (i64 -> JV_INT, above -> BigInt)          */
/* ======================================================================== */

JValue j_host_u64_to_bigint(JState* s, uint64_t v) {
    if (s == NULL) abort();
    if (v <= (uint64_t)INT64_MAX) {
        /* Every value inside int64 is the JV_INT immediate. */
        return j_value_int((int64_t)v);
    }
    /* v > INT64_MAX: exactly two magnitude limbs, built on the stack; the
     * normal-form constructor allocates the one BigInt result object. */
    uint32_t mag[2];
    mag[0] = (uint32_t)v;
    mag[1] = (uint32_t)(v >> 32);
    return j_int_from_magnitude(s, 0, mag, 2);
}

/* ======================================================================== */
/* Builtin implementations                                                   */
/* ======================================================================== */

/* ---- VM-provided Unicode scalar table (JADEER_UNICODE_RESOURCE_ADR, C') ----
 *
 * The self-hosted compiler's lexer lazily reads the repository-relative file
 * "compiler/src/lexer/unicode_scalars.txt" the first time it decodes a \x, \u
 * or \U string escape.  So that the three-file distribution (jadeer.exe,
 * jadeer-vm.exe, stage1.jbc) works without any source tree, the VM treats
 * exactly that path as a read-only virtual resource: when the real read_text
 * fails with JR_ERR_NOT_FOUND, the table is synthesized here and returned as
 * an ordinary GC string.  A real file always wins; every other error and
 * every other builtin keeps its old behaviour.  No new builtin id, signature
 * or opcode is involved. */

#define J_UNICODE_SCALARS_PATH "compiler/src/lexer/unicode_scalars.txt"
#define J_UNICODE_SCALARS_PATH_LEN (sizeof(J_UNICODE_SCALARS_PATH) - 1u)

/* 0x80*1 + 0x780*2 + (0xD000+0x2000)*3 + 0x100000*4 = 128+1920+61440+1048576. */
#define J_UNICODE_SCALARS_BYTES (0x80u * 1u + 0x780u * 2u + 0xF000u * 3u + 0x100000u * 4u)

_Static_assert(J_UNICODE_SCALARS_PATH_LEN == 38u, "the virtual resource path is 38 bytes");
_Static_assert(J_UNICODE_SCALARS_BYTES == 4382592u, "the scalar table is 4,382,592 bytes");

/* True iff `path` is byte-for-byte the one virtualized resource path.  Length
 * plus memcmp: Jadeer strings may contain embedded NULs, so no strcmp. */
static bool host_is_unicode_scalars_path(const char* path, size_t plen) {
    return plen == J_UNICODE_SCALARS_PATH_LEN &&
           memcmp(path, J_UNICODE_SCALARS_PATH, J_UNICODE_SCALARS_PATH_LEN) == 0;
}

/* Write the UTF-8 encoding of every Unicode scalar value, in code point order
 * (U+0000..U+D7FF, then U+E000..U+10FFFF), to `out`.  Returns the byte count.
 * Pure integer C: no platform API, no locale, no dependency on Unicode data
 * files or version.  The result is byte-identical to the repository file
 * compiler/src/lexer/unicode_scalars.txt (SHA-256 e0a7693f...6847e). */
static size_t host_unicode_scalars_generate(unsigned char* out) {
    size_t n = 0;
    uint32_t cp;
    for (cp = 0; cp <= 0x10FFFFu; ++cp) {
        if (cp >= 0xD800u && cp <= 0xDFFFu) {
            continue; /* surrogates are not Unicode scalar values */
        }
        if (cp <= 0x7Fu) {
            out[n++] = (unsigned char)cp;
        } else if (cp <= 0x7FFu) {
            out[n++] = (unsigned char)(0xC0u | (cp >> 6));
            out[n++] = (unsigned char)(0x80u | (cp & 0x3Fu));
        } else if (cp <= 0xFFFFu) {
            out[n++] = (unsigned char)(0xE0u | (cp >> 12));
            out[n++] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
            out[n++] = (unsigned char)(0x80u | (cp & 0x3Fu));
        } else {
            out[n++] = (unsigned char)(0xF0u | (cp >> 18));
            out[n++] = (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu));
            out[n++] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
            out[n++] = (unsigned char)(0x80u | (cp & 0x3Fu));
        }
    }
    return n;
}

/* The read_text fallback: a fresh, ordinary GC String per missing read, just
 * like reading a real file would produce.  The synthesized bytes are copied
 * into the GC heap by j_string_new; the temporary buffer is released here and
 * never escapes.  No cache or global state is kept across calls/states. */
static JResult host_unicode_scalars_fallback(JState* s, JValue* out) {
    unsigned char* bytes = (unsigned char*)malloc(J_UNICODE_SCALARS_BYTES);
    size_t len;
    JResult rc;
    if (bytes == NULL) {
        j_rt_oom();
    }
    len = host_unicode_scalars_generate(bytes);
    rc = j_string_new(s, (const char*)bytes, len, out);
    free(bytes);
    return rc;
}

/* ======================================================================== */
/* t5 helpers: String methods (stdlib contract section 5).  All index/length */
/* units are Unicode scalars (code points); the whitespace set for the trim  */
/* family is the six ASCII bytes; repeat/join/replace share the 16 MiB       */
/* amplification cap.  Result JStrings are built with j_string_new (copy     */
/* before allocation, stress-GC safe); temporary buffers are malloc'd and    */
/* never escape the call.                                                    */
/* ======================================================================== */

/* The amplification cap J_STD_STRING_MAX_BYTES (16 MiB) is defined once in
 * runtime_internal.h.  Non-amplifying operations (split/trim/substr/left/right/
 * case) never exceed the input size and gain no new cap; the empty-needle /
 * empty-what identity results return the receiver itself. */

/* Byte offset of scalar index idx (0 <= idx <= count) inside a validated
 * UTF-8 JString.  offsets is the count+1 entry j_string_scalar_offsets
 * table (NULL only for the practically impossible >4 GiB fallback). */
static size_t host_scalar_byte_at(const char* data, const uint32_t* offsets,
                                  size_t idx) {
    size_t off = 0;
    size_t i;
    if (offsets != NULL) return (size_t)offsets[idx];
    for (i = 0; i < idx; ++i) {
        off += host_utf8_seq_len((unsigned char)data[off]);
    }
    return off;
}

/* First byte offset >= from at a scalar boundary of hay that starts a match
 * of ned (byte-exact; both sides are valid UTF-8, so a byte match can never
 * begin in the middle of a hay scalar).  An empty ned matches at `from`.
 * Returns SIZE_MAX when there is no match. */
static size_t host_str_find_byte(const char* hay, size_t hlen,
                                 const char* ned, size_t nlen, size_t from) {
    if (nlen == 0) return from;
    if (nlen > hlen) return (size_t)-1;
    while (from + nlen <= hlen) {
        if (hay[from] == ned[0] && memcmp(hay + from, ned, nlen) == 0) {
            return from;
        }
        from += host_utf8_seq_len((unsigned char)hay[from]);
    }
    return (size_t)-1;
}

/* Scalar-index domain find/rfind over one string.  hay/hlen/offsets/count
 * describe the receiver (hlen is its byte length); ned/nlen the needle.
 * Returns the scalar index of the first (find) / last (rfind) boundary
 * starting a match, or -1.  Empty needle: find -> 0, rfind -> count (frozen
 * convention).
 *
 * A candidate match starts at a scalar boundary, but the scalar count check
 * (i + ncount <= count) does not prove that nlen bytes are readable at
 * `off`: a multi-byte needle can occupy more bytes than the remaining
 * receiver bytes (e.g. "ab".find(two U+00E9 scalars, 4 bytes)).  A match
 * therefore also requires
 * nlen <= hlen - off.  find stops at the first boundary where the byte
 * range does not fit (later boundaries are even closer to the end); rfind
 * skips that boundary and continues with --i. */
static int64_t host_str_find_scalar(const char* hay, size_t hlen,
                                    const uint32_t* offsets, size_t count,
                                    const char* ned, size_t nlen,
                                    bool last) {
    size_t ncount;
    size_t i;
    if (nlen == 0) return last ? (int64_t)count : 0;
    if (nlen > hlen) return -1;
    ncount = 0;
    {
        size_t off = 0;
        while (off < nlen) {
            ncount++;
            off += host_utf8_seq_len((unsigned char)ned[off]);
        }
    }
    if (ncount > count) return -1;
    if (!last) {
        for (i = 0; i + ncount <= count; ++i) {
            size_t off = host_scalar_byte_at(hay, offsets, i);
            if (nlen > hlen - off) break;
            if (memcmp(hay + off, ned, nlen) == 0) return (int64_t)i;
        }
        return -1;
    }
    i = count - ncount;
    for (;;) {
        size_t off = host_scalar_byte_at(hay, offsets, i);
        if (nlen <= hlen - off && memcmp(hay + off, ned, nlen) == 0) {
            return (int64_t)i;
        }
        if (i == 0) return -1;
        --i;
    }
}

/* Scalar set for the trim_chars family: the receiver `chars` string viewed
 * as a set of whole scalars (duplicates ignored, order irrelevant). */
typedef struct HostScalarSet {
    const char* data;
    const uint32_t* offsets; /* scalar offsets of the chars string */
    size_t count;
} HostScalarSet;

static bool host_scalar_set_has(const HostScalarSet* set, const char* data,
                                const uint32_t* offsets, size_t idx) {
    size_t off;
    size_t len;
    size_t k;
    if (set->count == 0) return false;
    off = host_scalar_byte_at(data, offsets, idx);
    len = host_scalar_byte_at(data, offsets, idx + 1) - off;
    for (k = 0; k < set->count; ++k) {
        size_t soff = host_scalar_byte_at(set->data, set->offsets, k);
        size_t slen = host_scalar_byte_at(set->data, set->offsets, k + 1) - soff;
        if (slen == len && memcmp(set->data + soff, data + off, slen) == 0) {
            return true;
        }
    }
    return false;
}

/* Shared trim core: keeps [a, b) bytes of data (count scalars).  ASCII
 * whitespace is a single-byte scalar set, so byte-domain scanning equals
 * scalar-domain scanning; trim_chars works in the scalar domain. */
static void host_str_trim_range(const char* data, const uint32_t* offsets,
                                size_t count, const HostScalarSet* set,
                                bool left, bool right, size_t* out_a,
                                size_t* out_b) {
    if (set != NULL) {
        size_t a = 0;
        size_t b = count;
        if (left) {
            while (a < b && host_scalar_set_has(set, data, offsets, a)) ++a;
        }
        if (right) {
            while (b > a && host_scalar_set_has(set, data, offsets, b - 1)) --b;
        }
        *out_a = host_scalar_byte_at(data, offsets, a);
        *out_b = host_scalar_byte_at(data, offsets, b);
        return;
    }
    {
        size_t a = 0;
        size_t b = host_scalar_byte_at(data, offsets, count);
        if (left) {
            while (a < b && host_is_ascii_ws(data[a])) ++a;
        }
        if (right) {
            while (b > a && host_is_ascii_ws(data[b - 1])) --b;
        }
        *out_a = a;
        *out_b = b;
    }
}

/* str.trim / trim_start / trim_end / trim_chars / trim_start_chars /
 * trim_end_chars / strip_edges.  argc==1: whitespace set; argc==2: scalar
 * set from args[1]; strip_edges passes left/right flags (args[1]/args[2]
 * validated as bool by the dispatch case). */
static JResult host_str_trim_impl(JState* s, const JValue* args, size_t argc,
                                  bool left, bool right, JValue* out) {
    const char* data = j_string_data(s, args[0]);
    size_t len = j_string_len(s, args[0]);
    size_t count = 0;
    const uint32_t* offsets = j_string_scalar_offsets(s, args[0], &count);
    size_t a = 0;
    size_t b = len;
    HostScalarSet set;
    HostScalarSet* setp = NULL;
    if (argc >= 2) {
        set.data = j_string_data(s, args[1]);
        set.count = 0;
        set.offsets = j_string_scalar_offsets(s, args[1], &set.count);
        setp = &set;
    }
    host_str_trim_range(data, offsets, count, setp, left, right, &a, &b);
    if (a == 0 && b == len) {
        *out = args[0]; /* unchanged content; identity is unobservable */
        return JR_OK;
    }
    return j_string_new(s, data + a, b - a, out);
}

/* str.to_upper / str.to_lower: ASCII-only A-Z/a-z byte mapping (ASCII bytes
 * never occur as UTF-8 continuation bytes, so byte mapping == scalar
 * mapping).  Non-ASCII scalars are byte-identical. */
static JResult host_str_case_impl(JState* s, const JValue* args, bool upper,
                                  JValue* out) {
    const char* data = j_string_data(s, args[0]);
    size_t len = j_string_len(s, args[0]);
    char* buf;
    size_t i;
    bool changed = false;
    for (i = 0; i < len; ++i) {
        char c = data[i];
        if (upper ? (c >= 'a' && c <= 'z') : (c >= 'A' && c <= 'Z')) {
            changed = true;
            break;
        }
    }
    if (!changed) {
        *out = args[0];
        return JR_OK;
    }
    buf = (char*)malloc(len);
    if (buf == NULL) j_rt_oom();
    for (i = 0; i < len; ++i) {
        char c = data[i];
        if (upper) {
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        } else {
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        }
        buf[i] = c;
    }
    {
        JResult rc = j_string_new(s, buf, len, out);
        free(buf);
        return rc;
    }
}

/* Int-family argument read: BAD_TAG for a non-int (or NULL BigInt),
 * JR_ERR_RANGE when the value does not fit int64 (the caller decides the
 * out-of-range meaning, e.g. a huge substr `from` is simply past the end). */
static bool host_str_arg_is_int(const JValue* arg) {
    return arg->tag == JV_INT ||
           (arg->tag == JV_BIGINT && arg->as.ptr != NULL);
}

/* ======================================================================== */
/* Runtime Foundations std.json (append-only; contract section 3)           */
/*                                                                          */
/* Twelve pure host rows ids 101..112.  The JSON value model is the          */
/* existing dynamic value tree: object = JDict with JString keys, array =   */
/* JArray, string = JString, int = the int family, float = JV_FLOAT,        */
/* bool/null = the immediates.  Syntax failures are JR_ERR_BAD_ARG;         */
/* value-domain/resource limits are JR_ERR_RANGE; non-JSON runtime values   */
/* are JR_ERR_UNSERIALIZABLE.  No OS access, no new tags/ops/records.       */
/* ======================================================================== */

/* ---- shared output buffer with the frozen 64 MiB result cap ---- */

typedef struct JsonOut {
    char* data;
    size_t len;
    size_t cap;
    bool overflow; /* set once len would exceed J_JSON_MAX_OUTPUT_BYTES */
} JsonOut;

static void json_out_append(JsonOut* b, const char* bytes, size_t n) {
    size_t need;
    size_t cap;
    char* grown;
    if (b->overflow) return;
    if (n > J_JSON_MAX_OUTPUT_BYTES || b->len + n > J_JSON_MAX_OUTPUT_BYTES) {
        b->overflow = true; /* fail without keeping a partial result */
        return;
    }
    need = b->len + n;
    if (need <= b->cap) {
        memcpy(b->data + b->len, bytes, n);
        b->len = need;
        return;
    }
    cap = b->cap == 0 ? 64u : b->cap;
    while (cap < need) {
        if (cap > J_JSON_MAX_OUTPUT_BYTES / 2u) {
            cap = need;
            break;
        }
        cap = cap * 2u;
    }
    grown = (char*)realloc(b->data, cap);
    if (grown == NULL) j_rt_oom();
    b->data = grown;
    b->cap = cap;
    memcpy(b->data + b->len, bytes, n);
    b->len = need;
}

static void json_out_puts(JsonOut* b, const char* s) {
    json_out_append(b, s, strlen(s));
}

static void json_out_putc(JsonOut* b, char c) {
    json_out_append(b, &c, 1u);
}

static void json_out_spaces(JsonOut* b, int count) {
    static const char pad[] = "                ";
    while (count > 0) {
        int chunk = count > 16 ? 16 : count;
        json_out_append(b, pad, (size_t)chunk);
        count = count - chunk;
    }
}

/* Canonical decimal i64 (zero "0", '-' for negatives, no leading zeros). */
static void json_out_i64(JsonOut* b, int64_t x) {
    char tmp[24];
    uint64_t m;
    int n = 0;
    int i;
    if (x < 0) {
        /* Unsigned negation keeps INT64_MIN exact. */
        m = (uint64_t)(~(uint64_t)x) + 1u;
    } else {
        m = (uint64_t)x;
    }
    do {
        tmp[n] = (char)('0' + (char)(m % 10u));
        n = n + 1;
        m = m / 10u;
    } while (m != 0);
    if (x < 0) json_out_putc(b, '-');
    for (i = n - 1; i >= 0; --i) json_out_putc(b, tmp[i]);
}

/* Whole int family (JV_INT or JV_BIGINT) in canonical decimal text. */
static JResult json_out_int_value(JState* s, JsonOut* b, JValue v) {
    size_t cap;
    char* buf;
    JResult rc;
    cap = j_bigint_to_str_size(s, v); /* exact need incl. trailing NUL */
    buf = (char*)malloc(cap);
    if (buf == NULL) j_rt_oom();
    rc = j_bigint_to_str(s, v, buf, cap);
    if (rc == JR_OK) {
        json_out_append(b, buf, cap - 1u);
    }
    free(buf);
    return rc;
}

/* ---- string escaping (contract 3.6.2; input is valid UTF-8) ---- */

static void json_out_escaped_string(JsonOut* b, const char* data, size_t len) {
    static const char hex[] = "0123456789abcdef";
    static const char esc_hex[6] = "\\u00";
    size_t i = 0;
    json_out_putc(b, '"');
    while (i < len) {
        unsigned char c = (unsigned char)data[i];
        if (c == '"') {
            json_out_puts(b, "\\\"");
        } else if (c == '\\') {
            json_out_puts(b, "\\\\");
        } else if (c == 0x08u) {
            json_out_puts(b, "\\b");
        } else if (c == 0x0Cu) {
            json_out_puts(b, "\\f");
        } else if (c == 0x0Au) {
            json_out_puts(b, "\\n");
        } else if (c == 0x0Du) {
            json_out_puts(b, "\\r");
        } else if (c == 0x09u) {
            json_out_puts(b, "\\t");
        } else if (c < 0x20u) {
            json_out_append(b, esc_hex, 4u);
            json_out_putc(b, hex[c >> 4]);
            json_out_putc(b, hex[c & 0x0Fu]);
        } else {
            /* U+0020 and up: raw UTF-8 bytes ("/", '<', '&', U+007F,
             * U+2028/2029, non-ASCII stay unescaped). */
            json_out_putc(b, (char)c);
        }
        i = i + 1;
    }
    json_out_putc(b, '"');
}

/* ---- serializer (stringify / stringify_pretty) ---- */

#define JSON_PATH_CAP (J_JSON_MAX_DEPTH + 2u)

/* Writes one value; depth = nesting depth of v (root scalar 0); path holds
 * the container identities on the current recursion path. */
static JResult json_write_value(JState* s, JsonOut* b, JValue v, int depth,
                                const void** path, int path_len,
                                int indent) {
    switch (v.tag) {
    case JV_NULL:
        json_out_puts(b, "null");
        return JR_OK;
    case JV_BOOL:
        json_out_puts(b, v.as.b ? "true" : "false");
        return JR_OK;
    case JV_INT:
        json_out_i64(b, v.as.i);
        return JR_OK;
    case JV_BIGINT:
        if (v.as.ptr == NULL) return JR_ERR_BAD_TAG;
        return json_out_int_value(s, b, v);
    case JV_FLOAT: {
        int kind = host_float_kind(v.as.f);
        char tmp[64];
        if (kind != 0) {
            /* NaN and both infinities are outside the serializable set. */
            return JR_ERR_UNSERIALIZABLE;
        }
        host_format_f64(v.as.f, tmp); /* == String(float) text, valid JSON */
        json_out_puts(b, tmp);
        return JR_OK;
    }
    case JV_STRING:
        json_out_escaped_string(b, j_string_data(s, v), j_string_len(s, v));
        return JR_OK;
    case JV_ARRAY: {
        JArray* arr = (JArray*)v.as.ptr;
        size_t n;
        size_t i;
        int new_depth;
        if (arr == NULL) return JR_ERR_BAD_TAG;
        /* Cycle check first: a ring reports unserializable even when the
         * depth limit is exceeded at the same container (contract 3.6.5). */
        {
            int k;
            for (k = 0; k < path_len; ++k) {
                if (path[k] == (const void*)arr) return JR_ERR_UNSERIALIZABLE;
            }
        }
        new_depth = depth + 1;
        if (new_depth > J_JSON_MAX_DEPTH) return JR_ERR_RANGE;
        n = j_array_len(s, v);
        if (n == 0) {
            json_out_puts(b, "[]");
            return JR_OK;
        }
        path[path_len] = (const void*)arr;
        if (indent <= 0) {
            json_out_putc(b, '[');
            for (i = 0; i < n; ++i) {
                JResult rc;
                if (i > 0) json_out_putc(b, ',');
                rc = json_write_value(s, b, j_array_get(s, v, i), new_depth,
                                      path, path_len + 1, indent);
                if (rc != JR_OK) return rc;
            }
            json_out_putc(b, ']');
            return JR_OK;
        }
        json_out_putc(b, '[');
        json_out_putc(b, '\n');
        for (i = 0; i < n; ++i) {
            JResult rc;
            json_out_spaces(b, new_depth * indent);
            rc = json_write_value(s, b, j_array_get(s, v, i), new_depth,
                                  path, path_len + 1, indent);
            if (rc != JR_OK) return rc;
            if (i + 1 < n) json_out_putc(b, ',');
            json_out_putc(b, '\n');
        }
        json_out_spaces(b, depth * indent);
        json_out_putc(b, ']');
        return JR_OK;
    }
    case JV_DICT: {
        JDict* d = (JDict*)v.as.ptr;
        size_t n;
        size_t i;
        int new_depth;
        bool all_string_keys = true;
        if (d == NULL) return JR_ERR_BAD_TAG;
        {
            int k;
            for (k = 0; k < path_len; ++k) {
                if (path[k] == (const void*)d) return JR_ERR_UNSERIALIZABLE;
            }
        }
        new_depth = depth + 1;
        if (new_depth > J_JSON_MAX_DEPTH) return JR_ERR_RANGE;
        n = j_dict_len(s, v);
        for (i = 0; i < n; ++i) {
            if (d->entries[i].key.tag != JV_STRING) {
                all_string_keys = false;
                break;
            }
        }
        if (!all_string_keys) return JR_ERR_UNSERIALIZABLE;
        if (n == 0) {
            json_out_puts(b, "{}");
            return JR_OK;
        }
        path[path_len] = (const void*)d;
        if (indent <= 0) {
            json_out_putc(b, '{');
            for (i = 0; i < n; ++i) {
                JResult rc;
                if (i > 0) json_out_putc(b, ',');
                json_out_escaped_string(b, j_string_data(s, d->entries[i].key),
                                        j_string_len(s, d->entries[i].key));
                json_out_putc(b, ':');
                rc = json_write_value(s, b, d->entries[i].value, new_depth,
                                      path, path_len + 1, indent);
                if (rc != JR_OK) return rc;
            }
            json_out_putc(b, '}');
            return JR_OK;
        }
        json_out_putc(b, '{');
        json_out_putc(b, '\n');
        for (i = 0; i < n; ++i) {
            JResult rc;
            json_out_spaces(b, new_depth * indent);
            json_out_escaped_string(b, j_string_data(s, d->entries[i].key),
                                    j_string_len(s, d->entries[i].key));
            json_out_puts(b, ": ");
            rc = json_write_value(s, b, d->entries[i].value, new_depth,
                                  path, path_len + 1, indent);
            if (rc != JR_OK) return rc;
            if (i + 1 < n) json_out_putc(b, ',');
            json_out_putc(b, '\n');
        }
        json_out_spaces(b, depth * indent);
        json_out_putc(b, '}');
        return JR_OK;
    }
    default:
        /* Set/Tuple/Range/class instance/callable/task/... are not JSON. */
        return JR_ERR_UNSERIALIZABLE;
    }
}

static JResult json_stringify_impl(JState* s, JValue v, bool pretty,
                                   int64_t indent_in, JValue* out) {
    JsonOut b;
    const void* path[JSON_PATH_CAP];
    JResult rc;
    int indent = 0;
    if (pretty) {
        if (indent_in < 1 || indent_in > 8) return JR_ERR_RANGE;
        indent = (int)indent_in;
    }
    b.data = NULL;
    b.len = 0;
    b.cap = 0;
    b.overflow = false;
    rc = json_write_value(s, &b, v, 0, path, 0, indent);
    if (rc == JR_OK && b.overflow) rc = JR_ERR_RANGE;
    if (rc == JR_OK) {
        rc = j_string_new(s, b.data, b.len, out);
    }
    free(b.data);
    return rc;
}

/* Runtime Foundations std.log (contract 6.7): the shared compact JSON writer
 * for the structured-fields suffix.  Exactly the json.stringify rules/limits
 * (insertion order, escaping, numbers, DAG sharing allowed, cycle ->
 * UNSERIALIZABLE, depth > J_JSON_MAX_DEPTH / output > J_JSON_MAX_OUTPUT_BYTES
 * -> RANGE).  On JR_OK *out_data is malloc memory owned by the caller. */
JResult rtf_json_compact_text(JState* s, JValue value, char** out_data,
                              size_t* out_len) {
    JsonOut b;
    const void* path[JSON_PATH_CAP];
    JResult rc;
    b.data = NULL;
    b.len = 0;
    b.cap = 0;
    b.overflow = false;
    rc = json_write_value(s, &b, value, 0, path, 0, 0);
    if (rc == JR_OK && b.overflow) rc = JR_ERR_RANGE;
    if (rc != JR_OK) {
        free(b.data);
        return rc;
    }
    *out_data = b.data;
    *out_len = b.len;
    return JR_OK;
}

/* ---- parser (parse / is_valid share one accepted set) ---- */

typedef struct JsonParser {
    JState* s;
    const unsigned char* p;
    size_t len;
    size_t pos;
    bool validate_only;
} JsonParser;

static void json_skip_ws(JsonParser* ps) {
    while (ps->pos < ps->len) {
        unsigned char c = ps->p[ps->pos];
        if (c == 0x20u || c == 0x09u || c == 0x0Au || c == 0x0Du) {
            ps->pos = ps->pos + 1;
        } else {
            break;
        }
    }
}

static bool json_hex_digit(unsigned char c, int* out) {
    if (c >= '0' && c <= '9') {
        *out = c - '0';
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        *out = c - 'a' + 10;
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        *out = c - 'A' + 10;
        return true;
    }
    return false;
}

static void json_utf8_encode(HostBuf* buf, uint32_t cp) {
    char tmp[4];
    int n;
    if (cp < 0x80u) {
        tmp[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800u) {
        tmp[0] = (char)(0xC0u | (cp >> 6));
        tmp[1] = (char)(0x80u | (cp & 0x3Fu));
        n = 2;
    } else if (cp < 0x10000u) {
        tmp[0] = (char)(0xE0u | (cp >> 12));
        tmp[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[2] = (char)(0x80u | (cp & 0x3Fu));
        n = 3;
    } else {
        tmp[0] = (char)(0xF0u | (cp >> 18));
        tmp[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        tmp[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[3] = (char)(0x80u | (cp & 0x3Fu));
        n = 4;
    }
    host_buf_append(buf, tmp, (size_t)n);
}

/* Parses exactly one \uXXXX escape; a high surrogate must pair with the
 * immediately following \uDC00..\uDFFF escape (no tolerance).  Returns
 * JR_OK with the decoded scalar in *out_cp. */
static JResult json_parse_u_escape(JsonParser* ps, uint32_t* out_cp) {
    int hi = 0;
    int lo = 0;
    int i;
    if (ps->pos + 4u > ps->len) return JR_ERR_BAD_ARG;
    for (i = 0; i < 4; ++i) {
        int d;
        if (!json_hex_digit(ps->p[ps->pos + (size_t)i], &d)) {
            return JR_ERR_BAD_ARG;
        }
        hi = hi * 16 + d;
    }
    ps->pos = ps->pos + 4u;
    if (hi >= 0xD800 && hi <= 0xDBFF) {
        if (ps->pos + 6u > ps->len || ps->p[ps->pos] != '\\' ||
            ps->p[ps->pos + 1u] != 'u') {
            return JR_ERR_BAD_ARG;
        }
        for (i = 0; i < 4; ++i) {
            int d;
            if (!json_hex_digit(ps->p[ps->pos + 2u + (size_t)i], &d)) {
                return JR_ERR_BAD_ARG;
            }
            lo = lo * 16 + d;
        }
        if (lo < 0xDC00 || lo > 0xDFFF) return JR_ERR_BAD_ARG;
        ps->pos = ps->pos + 6u;
        *out_cp = 0x10000u + (((uint32_t)(hi - 0xD800)) << 10) +
                  (uint32_t)(lo - 0xDC00);
        return JR_OK;
    }
    if (hi >= 0xDC00 && hi <= 0xDFFF) {
        return JR_ERR_BAD_ARG; /* lone low surrogate */
    }
    *out_cp = (uint32_t)hi;
    return JR_OK;
}

/* Parses one JSON string body (after the opening quote was consumed).
 * Builds the decoded bytes either way; only build mode materializes the
 * JString (is_valid stays observation-free). */
static JResult json_parse_string(JsonParser* ps, JValue* out) {
    HostBuf buf;
    JResult rc = JR_OK;
    buf.data = NULL;
    buf.len = 0;
    buf.cap = 0;
    while (ps->pos < ps->len) {
        unsigned char c = ps->p[ps->pos];
        if (c == '"') {
            ps->pos = ps->pos + 1u;
            if (!ps->validate_only) {
                rc = j_string_new(ps->s, buf.data, buf.len, out);
            }
            free(buf.data);
            return rc;
        }
        if (c == '\\') {
            unsigned char e;
            ps->pos = ps->pos + 1u;
            if (ps->pos >= ps->len) {
                rc = JR_ERR_BAD_ARG;
                break;
            }
            e = ps->p[ps->pos];
            ps->pos = ps->pos + 1u;
            if (e == '"') {
                host_buf_putc(&buf, '"');
            } else if (e == '\\') {
                host_buf_putc(&buf, '\\');
            } else if (e == '/') {
                host_buf_putc(&buf, '/');
            } else if (e == 'b') {
                host_buf_putc(&buf, '\b');
            } else if (e == 'f') {
                host_buf_putc(&buf, '\f');
            } else if (e == 'n') {
                host_buf_putc(&buf, '\n');
            } else if (e == 'r') {
                host_buf_putc(&buf, '\r');
            } else if (e == 't') {
                host_buf_putc(&buf, '\t');
            } else if (e == 'u') {
                uint32_t cp = 0;
                rc = json_parse_u_escape(ps, &cp);
                if (rc != JR_OK) break;
                json_utf8_encode(&buf, cp);
            } else {
                rc = JR_ERR_BAD_ARG; /* \x, \0, \', \u{...}, ... */
                break;
            }
        } else if (c < 0x20u) {
            rc = JR_ERR_BAD_ARG; /* unescaped C0 control (incl. raw NUL) */
            break;
        } else {
            /* Raw byte >= 0x20 (JString guarantees RFC 3629 UTF-8, so any
             * multi-byte scalar passes through byte-identically). */
            host_buf_putc(&buf, (char)c);
            ps->pos = ps->pos + 1u;
        }
    }
    if (rc == JR_OK) rc = JR_ERR_BAD_ARG; /* EOF inside the string */
    free(buf.data);
    return rc;
}

/* Scans one number token per the frozen grammar.  Returns JR_OK with the
 * token bounds; JR_ERR_BAD_ARG on syntax, JR_ERR_RANGE on the digit/byte
 * caps (value-domain failures are never misreported as syntax errors). */
static JResult json_scan_number(JsonParser* ps, size_t* out_start,
                                size_t* out_end, bool* out_is_float,
                                size_t* out_digits) {
    size_t start = ps->pos;
    size_t digits = 0;
    bool is_float = false;
    if (ps->pos < ps->len && ps->p[ps->pos] == '-') {
        ps->pos = ps->pos + 1u;
    }
    if (ps->pos >= ps->len) return JR_ERR_BAD_ARG;
    if (ps->p[ps->pos] == '0') {
        ps->pos = ps->pos + 1u;
        digits = 1;
    } else if (ps->p[ps->pos] >= '1' && ps->p[ps->pos] <= '9') {
        while (ps->pos < ps->len && ps->p[ps->pos] >= '0' &&
               ps->p[ps->pos] <= '9') {
            ps->pos = ps->pos + 1u;
            digits = digits + 1;
        }
    } else {
        return JR_ERR_BAD_ARG;
    }
    if (ps->pos < ps->len && ps->p[ps->pos] == '.') {
        size_t frac = 0;
        ps->pos = ps->pos + 1u;
        while (ps->pos < ps->len && ps->p[ps->pos] >= '0' &&
               ps->p[ps->pos] <= '9') {
            ps->pos = ps->pos + 1u;
            frac = frac + 1;
        }
        if (frac == 0) return JR_ERR_BAD_ARG; /* "1." / "1.e5" */
        is_float = true;
    }
    if (ps->pos < ps->len &&
        (ps->p[ps->pos] == 'e' || ps->p[ps->pos] == 'E')) {
        size_t expd = 0;
        ps->pos = ps->pos + 1u;
        if (ps->pos < ps->len &&
            (ps->p[ps->pos] == '+' || ps->p[ps->pos] == '-')) {
            ps->pos = ps->pos + 1u;
        }
        while (ps->pos < ps->len && ps->p[ps->pos] >= '0' &&
               ps->p[ps->pos] <= '9') {
            ps->pos = ps->pos + 1u;
            expd = expd + 1;
        }
        if (expd == 0) return JR_ERR_BAD_ARG; /* "1e" / "1e+" */
        is_float = true;
    }
    if (ps->pos - start > J_JSON_MAX_NUMBER_BYTES) return JR_ERR_RANGE;
    if (!is_float && digits > (size_t)J_JSON_MAX_INT_DIGITS) {
        return JR_ERR_RANGE;
    }
    *out_start = start;
    *out_end = ps->pos;
    *out_is_float = is_float;
    *out_digits = digits;
    return JR_OK;
}

/* Literal keywords (case-sensitive, exact bytes). */
static bool json_keyword(JsonParser* ps, const char* kw) {
    size_t n = strlen(kw);
    if (ps->pos + n <= ps->len &&
        memcmp(ps->p + ps->pos, kw, n) == 0) {
        ps->pos = ps->pos + n;
        return true;
    }
    return false;
}

/* One JSON value; depth = nesting depth of this value (root call 0). */
static JResult json_parse_value(JsonParser* ps, int depth, JValue* out) {
    json_skip_ws(ps);
    if (ps->pos >= ps->len) return JR_ERR_BAD_ARG;
    {
        unsigned char c = ps->p[ps->pos];
        if (c == '{') {
            JValue dict = j_value_null();
            size_t mark;
            int new_depth = depth + 1;
            if (new_depth > J_JSON_MAX_DEPTH) return JR_ERR_RANGE;
            ps->pos = ps->pos + 1u;
            mark = j_root_mark(ps->s);
            if (!ps->validate_only) {
                /* Build mode: the growing container stays rooted across
                 * every key/value allocation (contract 2.6 discipline). */
                dict = j_dict_new(ps->s);
                j_root_push(ps->s, &dict);
            }
            json_skip_ws(ps);
            if (ps->pos < ps->len && ps->p[ps->pos] == '}') {
                ps->pos = ps->pos + 1u;
                j_root_restore(ps->s, mark);
                *out = dict;
                return JR_OK;
            }
            for (;;) {
                JValue key = j_value_null();
                JValue value = j_value_null();
                size_t pair_mark;
                JResult rc;
                json_skip_ws(ps);
                if (ps->pos >= ps->len || ps->p[ps->pos] != '"') {
                    j_root_restore(ps->s, mark);
                    return JR_ERR_BAD_ARG;
                }
                ps->pos = ps->pos + 1u;
                pair_mark = j_root_mark(ps->s);
                rc = json_parse_string(ps, &key);
                if (rc != JR_OK) {
                    j_root_restore(ps->s, pair_mark);
                    j_root_restore(ps->s, mark);
                    return rc;
                }
                j_root_push(ps->s, &key); /* null in validate mode */
                json_skip_ws(ps);
                if (ps->pos >= ps->len || ps->p[ps->pos] != ':') {
                    j_root_restore(ps->s, pair_mark);
                    j_root_restore(ps->s, mark);
                    return JR_ERR_BAD_ARG;
                }
                ps->pos = ps->pos + 1u;
                rc = json_parse_value(ps, new_depth, &value);
                if (rc != JR_OK) {
                    j_root_restore(ps->s, pair_mark);
                    j_root_restore(ps->s, mark);
                    return rc;
                }
                j_root_push(ps->s, &value); /* null in validate mode */
                if (!ps->validate_only) {
                    /* Duplicate keys keep the first position and take the
                     * last value (JDict insertion-order semantics). */
                    rc = j_dict_put(ps->s, dict, key, value, NULL);
                    if (rc != JR_OK) {
                        j_root_restore(ps->s, pair_mark);
                        j_root_restore(ps->s, mark);
                        return rc; /* defensive; keys are hashable strings */
                    }
                }
                j_root_restore(ps->s, pair_mark);
                json_skip_ws(ps);
                if (ps->pos < ps->len && ps->p[ps->pos] == ',') {
                    ps->pos = ps->pos + 1u;
                    continue;
                }
                if (ps->pos < ps->len && ps->p[ps->pos] == '}') {
                    ps->pos = ps->pos + 1u;
                    j_root_restore(ps->s, mark);
                    *out = dict;
                    return JR_OK;
                }
                j_root_restore(ps->s, mark);
                return JR_ERR_BAD_ARG; /* missing '}' / trailing comma */
            }
        }
        if (c == '[') {
            JValue arr = j_value_null();
            size_t mark;
            int new_depth = depth + 1;
            if (new_depth > J_JSON_MAX_DEPTH) return JR_ERR_RANGE;
            ps->pos = ps->pos + 1u;
            mark = j_root_mark(ps->s);
            if (!ps->validate_only) {
                arr = j_array_new(ps->s);
                j_root_push(ps->s, &arr);
            }
            json_skip_ws(ps);
            if (ps->pos < ps->len && ps->p[ps->pos] == ']') {
                ps->pos = ps->pos + 1u;
                j_root_restore(ps->s, mark);
                *out = arr;
                return JR_OK;
            }
            for (;;) {
                JValue value = j_value_null();
                size_t elem_mark;
                JResult rc;
                elem_mark = j_root_mark(ps->s);
                rc = json_parse_value(ps, new_depth, &value);
                if (rc != JR_OK) {
                    j_root_restore(ps->s, mark);
                    return rc;
                }
                j_root_push(ps->s, &value); /* null in validate mode */
                if (!ps->validate_only) {
                    j_array_push(ps->s, arr, value);
                }
                j_root_restore(ps->s, elem_mark);
                json_skip_ws(ps);
                if (ps->pos < ps->len && ps->p[ps->pos] == ',') {
                    ps->pos = ps->pos + 1u;
                    continue;
                }
                if (ps->pos < ps->len && ps->p[ps->pos] == ']') {
                    ps->pos = ps->pos + 1u;
                    j_root_restore(ps->s, mark);
                    *out = arr;
                    return JR_OK;
                }
                j_root_restore(ps->s, mark);
                return JR_ERR_BAD_ARG; /* missing ']' / trailing comma */
            }
        }
        if (c == '"') {
            ps->pos = ps->pos + 1u;
            return json_parse_string(ps, out);
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            size_t start = 0;
            size_t end = 0;
            size_t digits = 0;
            bool is_float = false;
            JResult rc = json_scan_number(ps, &start, &end, &is_float,
                                          &digits);
            if (rc != JR_OK) return rc;
            if (is_float) {
                double d;
                char* tmp = (char*)malloc(end - start + 1u);
                if (tmp == NULL) j_rt_oom();
                memcpy(tmp, ps->p + start, end - start);
                tmp[end - start] = '\0';
                d = host_strtod_c(tmp); /* explicit "C" numeric locale */
                free(tmp);
                if (host_float_kind(d) == 1) {
                    return JR_ERR_RANGE; /* rounded to +-infinity */
                }
                if (!ps->validate_only) {
                    *out = j_value_float(d);
                }
                return JR_OK;
            }
            if (!ps->validate_only) {
                /* Exact decimal -> int family (normal form; "-0" -> 0). */
                return j_bigint_parse(ps->s, (const char*)(ps->p + start),
                                      end - start, out);
            }
            return JR_OK;
        }
        if (json_keyword(ps, "true")) {
            if (!ps->validate_only) *out = j_value_bool(true);
            return JR_OK;
        }
        if (json_keyword(ps, "false")) {
            if (!ps->validate_only) *out = j_value_bool(false);
            return JR_OK;
        }
        if (json_keyword(ps, "null")) {
            if (!ps->validate_only) *out = j_value_null();
            return JR_OK;
        }
        return JR_ERR_BAD_ARG;
    }
}

static JResult json_parse_impl(JState* s, JValue text, bool validate_only,
                               JValue* out) {
    JsonParser ps;
    JResult rc;
    const unsigned char* data;
    size_t len;
    if (text.tag != JV_STRING || text.as.ptr == NULL) return JR_ERR_BAD_TAG;
    data = (const unsigned char*)j_string_data(s, text);
    len = j_string_len(s, text);
    if (len > J_JSON_MAX_INPUT_BYTES) return JR_ERR_RANGE;
    ps.s = s;
    ps.p = data;
    ps.len = len;
    ps.pos = 0;
    ps.validate_only = validate_only;
    /* Exactly one leading U+FEFF (EF BB BF) at byte 0 is skipped; any other
     * BOM position is a syntax error (BOM is not whitespace). */
    if (len >= 3u && data[0] == 0xEFu && data[1] == 0xBBu &&
        data[2] == 0xBFu) {
        ps.pos = 3u;
    }
    rc = json_parse_value(&ps, 0, out);
    if (rc != JR_OK) return rc;
    json_skip_ws(&ps);
    if (ps.pos != ps.len) return JR_ERR_BAD_ARG; /* trailing garbage */
    return JR_OK;
}

/* ---- kind / is_null / typed accessors ---- */

static JResult json_kind_impl(JState* s, JValue v, JValue* out) {
    const char* name;
    size_t n;
    switch (v.tag) {
    case JV_NULL:
        name = "null";
        n = 4;
        break;
    case JV_BOOL:
        name = "bool";
        n = 4;
        break;
    case JV_INT:
    case JV_BIGINT:
        name = "int";
        n = 3;
        break;
    case JV_FLOAT:
        name = "float";
        n = 5;
        break;
    case JV_STRING:
        name = "string";
        n = 6;
        break;
    case JV_ARRAY:
        name = "array";
        n = 5;
        break;
    case JV_DICT: {
        JDict* d = (JDict*)v.as.ptr;
        size_t i;
        bool all_string = d != NULL;
        if (d == NULL) return JR_ERR_BAD_TAG;
        for (i = 0; i < d->len; ++i) {
            if (d->entries[i].key.tag != JV_STRING) {
                all_string = false;
                break;
            }
        }
        name = all_string ? "object" : "other";
        n = all_string ? 6 : 5;
        break;
    }
    default:
        name = "other";
        n = 5;
        break;
    }
    return j_string_new(s, name, n, out);
}

/* ---- Runtime Foundations std.process result construction (contract 4.1) ----
 * The platform layer (rtf_process.c) has already validated the arguments,
 * run the program, reaped the child and closed every handle.  These helpers
 * only turn the raw captured bytes into the frozen 4-tuple
 *   (exit_code, timed_out, stdout, stderr).
 * For proc.run the caller has already checked strict UTF-8 on both streams.
 * All containers are freshly allocated and rooted while they are filled. */

static JResult host_proc_text_tuple(JState* s, const RtfProcResult* pres,
                                    JValue* out) {
    size_t mark = j_root_mark(s);
    JValue so;
    JValue se;
    JValue items[4];
    JValue tup;
    JResult rc;
    rc = j_string_new(s, (const char*)pres->out, pres->out_len, &so);
    if (rc != JR_OK) {
        j_root_restore(s, mark);
        return rc;
    }
    j_root_push(s, &so);
    rc = j_string_new(s, (const char*)pres->err, pres->err_len, &se);
    if (rc != JR_OK) {
        j_root_restore(s, mark);
        return rc;
    }
    j_root_push(s, &se);
    items[0] = j_value_int(pres->exit_code);
    items[1] = j_value_bool(pres->timed_out != 0);
    items[2] = so;
    items[3] = se;
    tup = j_tuple_new(s, items, 4);
    j_root_restore(s, mark);
    *out = tup;
    return JR_OK;
}

static JResult host_proc_bytes_tuple(JState* s, const RtfProcResult* pres,
                                     JValue* out) {
    size_t mark = j_root_mark(s);
    JValue ao;
    JValue ae;
    JValue items[4];
    JValue tup;
    size_t i;
    ao = j_array_new(s);
    j_root_push(s, &ao);
    for (i = 0; i < pres->out_len; ++i) {
        j_array_push(s, ao, j_value_int((int64_t)pres->out[i]));
    }
    ae = j_array_new(s);
    j_root_push(s, &ae);
    for (i = 0; i < pres->err_len; ++i) {
        j_array_push(s, ae, j_value_int((int64_t)pres->err[i]));
    }
    items[0] = j_value_int(pres->exit_code);
    items[1] = j_value_bool(pres->timed_out != 0);
    items[2] = ao;
    items[3] = ae;
    tup = j_tuple_new(s, items, 4);
    j_root_restore(s, mark);
    *out = tup;
    return JR_OK;
}

/* Returns JR_OK with *out written, JR_ERR_BAD_TAG (internal channel, *out
 * untouched), or a recoverable failure code with *out untouched. */
static JResult host_dispatch(JState* s, uint32_t index, const JValue* args,
                             size_t argc, JValue* out) {
    switch (index) {
    case HB_FS_READ_TEXT: {
        const char* path;
        size_t plen;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        rc = j_fs_read_string(s, path, plen, out);
        /* Real file first: only a genuine "not found" on the exact path falls
         * back to the synthesized table.  Other errors stay untouched. */
        if (rc == JR_ERR_NOT_FOUND && host_is_unicode_scalars_path(path, plen)) {
            return host_unicode_scalars_fallback(s, out);
        }
        return rc;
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
            /* Elements are the language int family: JV_INT immediate or
             * canonical BigInt; a malformed NULL BigInt stays BAD_ARG. */
            if (!j_value_is_int(item) ||
                (item.tag == JV_BIGINT && item.as.ptr == NULL)) {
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
        const uint32_t* offsets;
        int64_t idx = 0;
        size_t count = 0;
        size_t want;
        size_t i;
        size_t off = 0;
        size_t clen;
        JResult rc;
        if (!host_arg_is_string(args, 0) || !j_value_is_int(args[1]) ||
            (args[1].tag == JV_BIGINT && args[1].as.ptr == NULL)) {
            return JR_ERR_BAD_TAG;
        }
        /* Any index outside int64 is outside every real string's scalar
         * range; j_bigint_to_i64 reports that as JR_ERR_RANGE. */
        rc = j_bigint_to_i64(s, args[1], &idx);
        if (rc != JR_OK) return JR_ERR_RANGE;
        if (idx < 0) return JR_ERR_RANGE;
        /* O(1) after the one-time lazy scalar-offset table is built; this
         * replaces the previous per-call codepoint scan + offset walk. */
        offsets = j_string_scalar_offsets(s, args[0], &count);
        if ((uint64_t)idx >= (uint64_t)count) return JR_ERR_RANGE;
        want = (size_t)idx;
        data = j_string_data(s, args[0]);
        if (offsets != NULL) {
            off = (size_t)offsets[want];
            clen = (size_t)offsets[want + 1] - off;
        } else {
            /* Fallback for (practically impossible) strings > UINT32_MAX. */
            for (i = 0; i < want; ++i) {
                off += host_utf8_seq_len((unsigned char)data[off]);
            }
            clen = host_utf8_seq_len((unsigned char)data[off]);
        }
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
        if (!j_value_is_int(args[0]) ||
            (args[0].tag == JV_BIGINT && args[0].as.ptr == NULL)) {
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
                if (!j_value_is_int(item) ||
                    (item.tag == JV_BIGINT && item.as.ptr == NULL)) {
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
                /* Fresh byte element: the JV_INT immediate (never a
                 * BigInt allocation). */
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
            if (!j_value_is_int(item) ||
                (item.tag == JV_BIGINT && item.as.ptr == NULL)) {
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
    case HB_CONV_INT: {
        JValue a = args[0];
        /* int family: the normal form of the value itself (immediate
         * stays immediate, small BigInt -> JV_INT, big BigInt unchanged).
         * A malformed NULL BigInt keeps the old BAD_TAG. */
        if (j_value_is_int(a)) {
            if (a.tag == JV_BIGINT && a.as.ptr == NULL) {
                return JR_ERR_BAD_TAG;
            }
            *out = j_value_normalize_int(s, a);
            return JR_OK;
        }
        if (a.tag == JV_BOOL) {
            *out = j_value_int(a.as.b ? 1 : 0);
            return JR_OK;
        }
        if (a.tag == JV_FLOAT) {
            char buf[400];
            double t;
            int k = host_float_kind(a.as.f);
            if (k != 0) return JR_ERR_BAD_ARG;
            t = a.as.f;
            if (t < 0.0) t = -trunc(-t);
            else t = trunc(t);
            if (t == 0.0) {
                buf[0] = '0';
                buf[1] = '\0';
            } else {
                snprintf(buf, sizeof buf, "%.0f", t);
            }
            if (j_bigint_parse(s, buf, strlen(buf), out) != JR_OK) {
                return JR_ERR_BAD_ARG;
            }
            return JR_OK;
        }
        if (a.tag == JV_STRING && a.as.ptr != NULL) {
            if (!host_parse_int_string(s, j_string_data(s, a),
                                       j_string_len(s, a), out)) {
                return JR_ERR_BAD_ARG;
            }
            return JR_OK;
        }
        return JR_ERR_BAD_TAG;
    }
    case HB_CONV_FLOAT: {
        JValue a = args[0];
        if (a.tag == JV_FLOAT) {
            *out = a;
            return JR_OK;
        }
        if (j_value_is_int(a) &&
            (a.tag != JV_BIGINT || a.as.ptr != NULL)) {
            *out = j_value_float(j_bigint_to_double(s, a));
            return JR_OK;
        }
        if (a.tag == JV_BOOL) {
            *out = j_value_float(a.as.b ? 1.0 : 0.0);
            return JR_OK;
        }
        if (a.tag == JV_STRING && a.as.ptr != NULL) {
            double d = 0.0;
            if (!host_parse_float_string(j_string_data(s, a),
                                         j_string_len(s, a), &d)) {
                return JR_ERR_BAD_ARG;
            }
            *out = j_value_float(d);
            return JR_OK;
        }
        return JR_ERR_BAD_TAG;
    }
    case HB_CONV_BOOL: {
        JValue a = args[0];
        if (a.tag == JV_BOOL) {
            *out = a;
            return JR_OK;
        }
        if (a.tag == JV_INT) {
            *out = j_value_bool(a.as.i != 0);
            return JR_OK;
        }
        if (a.tag == JV_BIGINT && a.as.ptr != NULL) {
            const JBigInt* bi = (const JBigInt*)a.as.ptr;
            bool nz = false;
            size_t i;
            for (i = 0; i < bi->nlimbs; ++i) {
                if (bi->limbs[i] != 0) nz = true;
            }
            *out = j_value_bool(nz);
            return JR_OK;
        }
        if (a.tag == JV_FLOAT) {
            *out = j_value_bool(a.as.f != 0.0);
            return JR_OK;
        }
        if (a.tag == JV_STRING && a.as.ptr != NULL) {
            *out = j_value_bool(j_string_len(s, a) > 0);
            return JR_OK;
        }
        return JR_ERR_BAD_TAG;
    }
    case HB_CONV_STRING: {
        JValue a = args[0];
        if (a.tag == JV_STRING && a.as.ptr != NULL) {
            *out = a;
            return JR_OK;
        }
        if (j_value_is_int(a) &&
            (a.tag != JV_BIGINT || a.as.ptr != NULL)) {
            size_t cap = j_bigint_to_str_size(s, a);
            char* buf;
            JResult rc;
            if (cap == 0) return JR_ERR_RANGE;
            buf = (char*)malloc(cap);
            if (buf == NULL) j_rt_oom();
            rc = j_bigint_to_str(s, a, buf, cap);
            if (rc != JR_OK) {
                free(buf);
                return rc;
            }
            rc = j_string_new(s, buf, cap - 1u, out);
            free(buf);
            return rc;
        }
        if (a.tag == JV_BOOL) {
            const char* text = a.as.b ? "true" : "false";
            return j_string_new(s, text, strlen(text), out);
        }
        if (a.tag == JV_FLOAT) {
            char tmp[64];
            host_format_f64(a.as.f, tmp);
            return j_string_new(s, tmp, strlen(tmp), out);
        }
        return JR_ERR_BAD_TAG;
    }
    case HB_NUM_ABS: {
        JValue a = args[0];
        if (a.tag == JV_FLOAT) {
            /* fabs: clear the sign bit; keeps -0.0 -> +0.0 and NaN payloads. */
            uint64_t bits;
            double ax;
            memcpy(&bits, &a.as.f, sizeof bits);
            bits = bits & UINT64_C(0x7fffffffffffffff);
            memcpy(&ax, &bits, sizeof ax);
            *out = j_value_float(ax);
            return JR_OK;
        }
        if (a.tag == JV_INT) {
            /* |immediate|: non-negative stays the same immediate; only
             |INT64_MIN| = 2^63 is promoted to the BigInt result object. */
            if (a.as.i >= 0) {
                *out = a;
                return JR_OK;
            }
            if (a.as.i == INT64_MIN) {
                uint32_t mag[2];
                mag[0] = 0u;
                mag[1] = 0x80000000u;
                *out = j_int_from_magnitude(s, 0, mag, 2);
                return JR_OK;
            }
            *out = j_value_int(-a.as.i);
            return JR_OK;
        }
        if (a.tag == JV_BIGINT && a.as.ptr != NULL) {
            const JBigInt* bi = (const JBigInt*)a.as.ptr;
            if (bi->sign == 0) {
                /* Non-negative result is normal form: a small BigInt
                 * argument collapses to its immediate. */
                *out = j_value_normalize_int(s, a);
                return JR_OK;
            }
            {
                size_t mark = j_root_mark(s);
                /* The immediate zero never allocates; j_bigint_sub
                 * accepts the int family and returns the normal form of
                 * |a| (allocating only the BigInt result itself). */
                JValue zero = j_value_int(0);
                JValue neg;
                j_root_push(s, &zero);
                neg = j_bigint_sub(s, zero, a);
                j_root_restore(s, mark);
                *out = neg;
                return JR_OK;
            }
        }
        return JR_ERR_BAD_TAG;
    }
    case HB_NUM_MIN:
    case HB_NUM_MAX: {
        JValue best = args[0];
        bool want_min = index == HB_NUM_MIN;
        size_t i;
        /* The domain is uniform: all int family (immediates and BigInts
         * mixed freely) or all float; int mixed with float is BAD_TAG. */
        bool best_is_float = (best.tag == JV_FLOAT);
        if (!best_is_float && !j_value_is_int(best)) {
            return JR_ERR_BAD_TAG;
        }
        for (i = 1; i < argc; ++i) {
            if (best_is_float) {
                if (args[i].tag != JV_FLOAT) return JR_ERR_BAD_TAG;
                if (want_min ? (args[i].as.f < best.as.f)
                             : (args[i].as.f > best.as.f)) {
                    best = args[i];
                }
            } else {
                if (!j_value_is_int(args[i])) return JR_ERR_BAD_TAG;
                int c = j_bigint_cmp(s, args[i], best);
                if (want_min ? (c < 0) : (c > 0)) best = args[i];
            }
        }
        /* The winner is returned in normal form (a winning small BigInt
         * collapses to the JV_INT immediate). */
        *out = j_value_normalize_int(s, best);
        return JR_OK;
    }
    case HB_PRINT_RENDER: {
        HostBuf b;
        JResult rc;
        b.data = NULL;
        b.len = 0;
        b.cap = 0;
        if (!host_render_value(s, args[0], 0, 0, &b)) {
            free(b.data);
            return JR_ERR_BAD_TAG;
        }
        rc = j_string_new(s, b.data, b.len, out);
        free(b.data);
        return rc;
    }
    case HB_ASSERT_FAIL: {
        size_t mark;
        JValue cls;
        JValue thr;
        if (args[0].tag != JV_STRING || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        mark = j_root_mark(s);
        cls = j_host_class_at(s, (size_t)JHOST_CLASS_ASSERTION_ERROR);
        if (cls.tag == JV_NULL) abort();
        j_root_push(s, &cls);
        thr = j_throwable_new(s, cls, args[0], j_value_null());
        j_root_restore(s, mark);
        *out = thr;
        return JR_ERR_THROWN;
    }
    case HB_EXCEPTION_NEW: {
        /* exception.new(class handle, String message) -> Throwable.
         * The class argument is a class-record handle from the constants;
         * an empty message is normalized to JV_NULL so rendering omits the
         * `: <message>` suffix. */
        JValue msg = args[1];
        if (args[0].tag != JV_OBJECT || args[0].as.ptr == NULL ||
            ((JGcObject*)args[0].as.ptr)->kind != OBJ_CLASS) {
            return JR_ERR_BAD_TAG;
        }
        if (args[1].tag != JV_STRING || args[1].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        if (j_string_len(s, args[1]) == 0) {
            msg = j_value_null();
        }
        *out = j_throwable_new(s, args[0], msg, j_value_null());
        return JR_OK;
    }
    case HB_EXCEPTION_MESSAGE: {
        /* exception.message(Throwable) -> String; NULL message -> "". */
        JValue m;
        if (!j_value_is_throwable(args[0])) return JR_ERR_BAD_TAG;
        m = j_throwable_message(s, args[0]);
        if (m.tag == JV_NULL) {
            JValue empty = j_value_null();
            JResult rc = j_string_new(s, "", 0, &empty);
            if (rc != JR_OK) return rc;
            *out = empty;
            return JR_OK;
        }
        *out = m;
        return JR_OK;
    }
    case HB_EXCEPTION_WITH_CAUSE: {
        /* exception.with_cause(Throwable exc, Throwable|null cause) -> a NEW
         * Throwable with the same class/message and the given cause; the
         * original exc is not modified (D-05). */
        JValue cls;
        JValue msg;
        if (!j_value_is_throwable(args[0])) return JR_ERR_BAD_TAG;
        if (args[1].tag != JV_NULL && !j_value_is_throwable(args[1])) {
            return JR_ERR_BAD_TAG;
        }
        cls = j_throwable_class(s, args[0]);
        msg = j_throwable_message(s, args[0]);
        *out = j_throwable_new(s, cls, msg, args[1]);
        return JR_OK;
    }
    /* ---- t4: Range builtins (range.new/start/stop/step/size/is_empty/has) ---- */
    case HB_RANGE_NEW: {
        /* range.new(start, stop, step): language-level lowering has already
         * evaluated all arguments and raised the catchable ValueError for
         * step == 0; the host row itself accepts only int-family arguments
         * and validates step != 0 (BAD_ARG -> HostBadArg on a dynamic path). */
        if (!host_arg_is_int(args, 0) || !host_arg_is_int(args, 1) ||
            !host_arg_is_int(args, 2)) {
            return JR_ERR_BAD_TAG;
        }
        if (j_bigint_cmp(s, args[2], j_value_int(0)) == 0) {
            return JR_ERR_BAD_ARG;
        }
        *out = j_range_new(s, args[0], args[1], args[2]);
        return JR_OK;
    }
    case HB_RANGE_START:
    case HB_RANGE_STOP:
    case HB_RANGE_STEP: {
        const JRange* rg;
        if (!host_arg_is_range(args, 0)) return JR_ERR_BAD_TAG;
        rg = (const JRange*)args[0].as.ptr;
        if (index == HB_RANGE_START) {
            *out = rg->start;
        } else if (index == HB_RANGE_STOP) {
            *out = rg->stop;
        } else {
            *out = rg->step;
        }
        return JR_OK;
    }
    case HB_RANGE_SIZE: {
        if (!host_arg_is_range(args, 0)) return JR_ERR_BAD_TAG;
        *out = j_range_len(s, args[0]);
        return JR_OK;
    }
    case HB_RANGE_IS_EMPTY: {
        const JRange* rg;
        if (!host_arg_is_range(args, 0)) return JR_ERR_BAD_TAG;
        rg = (const JRange*)args[0].as.ptr;
        /* Empty iff the first element already reaches or crosses stop.  step
         * is never zero (range.new rejects it); comparing the endpoints is
         * exactly equivalent to len == 0 and avoids the arbitrary-precision
         * floor division j_range_len would perform. */
        if (j_bigint_cmp(s, rg->step, j_value_int(0)) > 0) {
            *out = j_value_bool(j_bigint_cmp(s, rg->start, rg->stop) >= 0);
        } else {
            *out = j_value_bool(j_bigint_cmp(s, rg->start, rg->stop) <= 0);
        }
        return JR_OK;
    }
    case HB_RANGE_HAS: {
        if (!host_arg_is_range(args, 0) || !host_arg_is_int(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        *out = j_value_bool(j_range_contains(s, args[0], args[1]));
        return JR_OK;
    }
    /* ---- t5: String methods (frozen stdlib contract section 5) ---- */
    case HB_STR_SPLIT: {
        const char* data;
        const char* ddata;
        size_t len;
        size_t dlen;
        size_t count = 0;
        const uint32_t* offsets;
        JValue arr;
        JValue piece;
        JResult rc;
        size_t seg;
        size_t o;
        size_t mark;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        data = j_string_data(s, args[0]);
        len = j_string_len(s, args[0]);
        ddata = j_string_data(s, args[1]);
        dlen = j_string_len(s, args[1]);
        offsets = j_string_scalar_offsets(s, args[0], &count);
        mark = j_root_mark(s);
        arr = j_array_new(s);
        j_root_push(s, &arr);
        rc = JR_OK;
        if (dlen == 0) {
            /* Empty delimiter: one single-scalar String per Unicode scalar
             * (not per byte, not per grapheme); "" splits to []. */
            size_t i;
            for (i = 0; rc == JR_OK && i < count; ++i) {
                size_t off = host_scalar_byte_at(data, offsets, i);
                size_t elen = host_scalar_byte_at(data, offsets, i + 1) - off;
                rc = j_string_new(s, data + off, elen, &piece);
                if (rc == JR_OK) j_array_push(s, arr, piece);
            }
        } else {
            /* Non-overlapping left-to-right delimiter matches; every empty
             * segment (leading/trailing/adjacent delimiters) is kept; no
             * match at all -> [s] (including s == "" -> [""]). */
            seg = 0;
            o = 0;
            while (rc == JR_OK) {
                size_t m = host_str_find_byte(data, len, ddata, dlen, o);
                if (m == (size_t)-1) {
                    rc = j_string_new(s, data + seg, len - seg, &piece);
                    if (rc == JR_OK) j_array_push(s, arr, piece);
                    break;
                }
                rc = j_string_new(s, data + seg, m - seg, &piece);
                if (rc == JR_OK) {
                    j_array_push(s, arr, piece);
                    seg = m + dlen;
                    o = seg;
                }
            }
        }
        j_root_restore(s, mark);
        if (rc != JR_OK) return rc;
        *out = arr;
        return JR_OK;
    }
    case HB_STR_TRIM:
    case HB_STR_TRIM_START:
    case HB_STR_TRIM_END: {
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        return host_str_trim_impl(s, args, 1, index != HB_STR_TRIM_END,
                                  index != HB_STR_TRIM_START, out);
    }
    case HB_STR_TRIM_CHARS:
    case HB_STR_TRIM_START_CHARS:
    case HB_STR_TRIM_END_CHARS: {
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        return host_str_trim_impl(s, args, 2, index != HB_STR_TRIM_END_CHARS,
                                  index != HB_STR_TRIM_START_CHARS, out);
    }
    case HB_STR_STRIP_EDGES: {
        if (!host_arg_is_string(args, 0) || args[1].tag != JV_BOOL ||
            args[2].tag != JV_BOOL) {
            return JR_ERR_BAD_TAG;
        }
        return host_str_trim_impl(s, args, 1, args[1].as.b, args[2].as.b,
                                  out);
    }
    case HB_STR_CONTAINS: {
        const char* hay;
        const char* ned;
        size_t count = 0;
        const uint32_t* offsets;
        int64_t at;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        hay = j_string_data(s, args[0]);
        offsets = j_string_scalar_offsets(s, args[0], &count);
        ned = j_string_data(s, args[1]);
        at = host_str_find_scalar(hay, j_string_len(s, args[0]), offsets,
                                  count, ned,
                                  j_string_len(s, args[1]), false);
        *out = j_value_bool(at >= 0);
        return JR_OK;
    }
    case HB_STR_FIND:
    case HB_STR_RFIND: {
        const char* hay;
        const char* ned;
        size_t count = 0;
        const uint32_t* offsets;
        int64_t at;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        hay = j_string_data(s, args[0]);
        offsets = j_string_scalar_offsets(s, args[0], &count);
        ned = j_string_data(s, args[1]);
        at = host_str_find_scalar(hay, j_string_len(s, args[0]), offsets,
                                  count, ned,
                                  j_string_len(s, args[1]),
                                  index == HB_STR_RFIND);
        *out = j_bigint_from_i64(s, at);
        return JR_OK;
    }
    case HB_STR_REPLACE: {
        const char* data;
        const char* what;
        const char* with;
        size_t len;
        size_t wlen;
        size_t rlen;
        size_t matches = 0;
        size_t o = 0;
        size_t kept;
        size_t total;
        char* buf;
        size_t used = 0;
        JResult rc;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1) ||
            !host_arg_is_string(args, 2)) {
            return JR_ERR_BAD_TAG;
        }
        data = j_string_data(s, args[0]);
        len = j_string_len(s, args[0]);
        what = j_string_data(s, args[1]);
        wlen = j_string_len(s, args[1]);
        with = j_string_data(s, args[2]);
        rlen = j_string_len(s, args[2]);
        if (wlen == 0) {
            /* Frozen: what == "" returns the receiver content unchanged. */
            *out = args[0];
            return JR_OK;
        }
        /* Pass one: count non-overlapping left-to-right matches (the scan
         * cursor always sits on a scalar boundary; a match consumes exactly
         * its own bytes). */
        while (o + wlen <= len) {
            if (data[o] == what[0] && memcmp(data + o, what, wlen) == 0) {
                matches++;
                o += wlen;
            } else {
                o += host_utf8_seq_len((unsigned char)data[o]);
            }
        }
        kept = len - matches * wlen;
        if (rlen != 0 && matches > (SIZE_MAX - kept) / rlen) {
            return JR_ERR_RANGE;
        }
        total = kept + matches * rlen;
        if (total > J_STD_STRING_MAX_BYTES) return JR_ERR_RANGE;
        buf = (char*)malloc(total == 0 ? 1u : total);
        if (buf == NULL) j_rt_oom();
        o = 0;
        while (o < len) {
            if (o + wlen <= len && data[o] == what[0] &&
                memcmp(data + o, what, wlen) == 0) {
                if (rlen != 0) memcpy(buf + used, with, rlen);
                used += rlen;
                o += wlen;
            } else {
                size_t sl = host_utf8_seq_len((unsigned char)data[o]);
                memcpy(buf + used, data + o, sl);
                used += sl;
                o += sl;
            }
        }
        rc = j_string_new(s, buf, total, out);
        free(buf);
        return rc;
    }
    case HB_STR_TO_UPPER:
    case HB_STR_TO_LOWER: {
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        return host_str_case_impl(s, args, index == HB_STR_TO_UPPER, out);
    }
    case HB_STR_SUBSTR: {
        const char* data;
        size_t len;
        size_t count = 0;
        const uint32_t* offsets;
        int64_t from = 0;
        int64_t want = 0;
        size_t ufrom;
        size_t avail;
        size_t take;
        size_t off0;
        size_t off1;
        if (!host_arg_is_string(args, 0) || !host_str_arg_is_int(&args[1]) ||
            !host_str_arg_is_int(&args[2])) {
            return JR_ERR_BAD_TAG;
        }
        data = j_string_data(s, args[0]);
        len = j_string_len(s, args[0]);
        offsets = j_string_scalar_offsets(s, args[0], &count);
        /* from < 0, from > n (incl. values beyond int64) -> "". */
        if (j_bigint_to_i64(s, args[1], &from) != JR_OK || from < 0 ||
            from > (int64_t)count) {
            return j_string_new(s, "", 0, out);
        }
        ufrom = (size_t)from;
        avail = count - ufrom;
        if (j_bigint_to_i64(s, args[2], &want) != JR_OK) {
            take = avail; /* a value beyond int64 is >= avail or < 0 */
        } else if (want < 0) {
            take = avail; /* negative len (default -1): through the end */
        } else {
            take = ((uint64_t)want >= (uint64_t)avail) ? avail
                                                       : (size_t)want;
        }
        off0 = host_scalar_byte_at(data, offsets, ufrom);
        off1 = host_scalar_byte_at(data, offsets, ufrom + take);
        if (off1 == off0) return j_string_new(s, "", 0, out);
        return j_string_new(s, data + off0, off1 - off0, out);
    }
    case HB_STR_LEFT:
    case HB_STR_RIGHT: {
        const char* data;
        size_t len;
        size_t count = 0;
        const uint32_t* offsets;
        int64_t n = 0;
        size_t un;
        if (!host_arg_is_string(args, 0) || !host_str_arg_is_int(&args[1])) {
            return JR_ERR_BAD_TAG;
        }
        data = j_string_data(s, args[0]);
        len = j_string_len(s, args[0]);
        offsets = j_string_scalar_offsets(s, args[0], &count);
        if (j_bigint_to_i64(s, args[1], &n) != JR_OK) {
            /* Beyond int64: negative -> "", positive -> the whole string. */
            if (j_bigint_cmp(s, args[1], j_value_int(0)) < 0) {
                return j_string_new(s, "", 0, out);
            }
            *out = args[0];
            return JR_OK;
        }
        if (n <= 0) return j_string_new(s, "", 0, out);
        if (n >= (int64_t)count) {
            *out = args[0];
            return JR_OK;
        }
        un = (size_t)n;
        if (index == HB_STR_LEFT) {
            size_t off = host_scalar_byte_at(data, offsets, un);
            if (off == 0) return j_string_new(s, "", 0, out);
            return j_string_new(s, data, off, out);
        }
        {
            size_t off = host_scalar_byte_at(data, offsets, count - un);
            if (len - off == 0) return j_string_new(s, "", 0, out);
            return j_string_new(s, data + off, len - off, out);
        }
    }
    case HB_STR_REPEAT: {
        const char* data;
        size_t len;
        int64_t n = 0;
        size_t total;
        char* buf;
        size_t i;
        JResult rc;
        if (!host_arg_is_string(args, 0) || !host_str_arg_is_int(&args[1])) {
            return JR_ERR_BAD_TAG;
        }
        data = j_string_data(s, args[0]);
        len = j_string_len(s, args[0]);
        if (len == 0) return j_string_new(s, "", 0, out);
        if (j_bigint_to_i64(s, args[1], &n) != JR_OK) {
            /* Beyond int64: negative/zero -> "", positive -> over the cap
             * (a non-empty receiver repeated that often cannot fit). */
            if (j_bigint_cmp(s, args[1], j_value_int(0)) < 0) {
                return j_string_new(s, "", 0, out);
            }
            return JR_ERR_RANGE;
        }
        if (n <= 0) return j_string_new(s, "", 0, out);
        if ((uint64_t)n > J_STD_STRING_MAX_BYTES / len) return JR_ERR_RANGE;
        total = len * (size_t)n;
        buf = (char*)malloc(total);
        if (buf == NULL) j_rt_oom();
        for (i = 0; i < (size_t)n; ++i) {
            memcpy(buf + i * len, data, len);
        }
        rc = j_string_new(s, buf, total, out);
        free(buf);
        return rc;
    }
    case HB_STR_JOIN: {
        const char* sep;
        size_t seplen;
        size_t plen;
        size_t total = 0;
        size_t used = 0;
        size_t i;
        char* tmp;
        JResult rc;
        if (!host_arg_is_string(args, 0) || args[1].tag != JV_ARRAY ||
            args[1].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        sep = j_string_data(s, args[0]);
        seplen = j_string_len(s, args[0]);
        plen = j_array_len(s, args[1]);
        /* Pass one: validate every element (non-String -> BAD_TAG) and
         * compute the exact result size; any cap overflow fails before any
         * buffer exists (no partial result). */
        for (i = 0; i < plen; ++i) {
            JValue elem = j_array_get(s, args[1], i);
            if (!host_arg_is_string(&elem, 0)) return JR_ERR_BAD_TAG;
            {
                size_t elen = j_string_len(s, elem);
                if (elen > J_STD_STRING_MAX_BYTES - total) {
                    return JR_ERR_RANGE;
                }
                total += elen;
            }
        }
        if (plen > 1 && seplen != 0) {
            if (plen - 1 > (J_STD_STRING_MAX_BYTES - total) / seplen) {
                return JR_ERR_RANGE;
            }
            total += (plen - 1) * seplen;
        }
        tmp = (char*)malloc(total == 0 ? 1u : total);
        if (tmp == NULL) j_rt_oom();
        for (i = 0; i < plen; ++i) {
            JValue elem;
            const char* edata;
            size_t elen;
            if (i > 0 && seplen != 0) {
                memcpy(tmp + used, sep, seplen);
                used += seplen;
            }
            elem = j_array_get(s, args[1], i);
            edata = j_string_data(s, elem);
            elen = j_string_len(s, elem);
            if (elen != 0) {
                memcpy(tmp + used, edata, elen);
                used += elen;
            }
        }
        rc = j_string_new(s, tmp, total, out);
        free(tmp);
        return rc;
    }
    /* ---- t6: std.fs / std.env / std.io (contract sections 6..8) ---- */
    case HB_FS_IS_FILE: {
        const char* path;
        size_t plen;
        bool is_file = false;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        rc = j_fs_is_file(s, path, plen, &is_file);
        if (rc == JR_OK) *out = j_value_bool(is_file);
        return rc;
    }
    case HB_FS_MKDIR: {
        const char* path;
        size_t plen;
        JResult rc;
        if (!host_arg_is_string(args, 0) || args[1].tag != JV_BOOL) {
            return JR_ERR_BAD_TAG;
        }
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        rc = j_fs_mkdir(s, path, plen, args[1].as.b);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_FS_REMOVE: {
        const char* path;
        size_t plen;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        path = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        if (!host_text_key_valid(path, plen, false)) return JR_ERR_BAD_ARG;
        rc = j_fs_remove(s, path, plen);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_FS_RENAME: {
        const char* from;
        const char* to;
        size_t flen;
        size_t tlen;
        JResult rc;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        from = j_string_data(s, args[0]);
        flen = j_string_len(s, args[0]);
        to = j_string_data(s, args[1]);
        tlen = j_string_len(s, args[1]);
        /* Both path texts are validated before any OS call. */
        if (!host_text_key_valid(from, flen, false) ||
            !host_text_key_valid(to, tlen, false)) {
            return JR_ERR_BAD_ARG;
        }
        rc = j_fs_rename(s, from, flen, to, tlen);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_PROC_ENV_HAS: {
        const char* name;
        size_t nlen;
        bool exists = false;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        name = j_string_data(s, args[0]);
        nlen = j_string_len(s, args[0]);
        if (!host_text_key_valid(name, nlen, true)) return JR_ERR_BAD_ARG;
        rc = j_process_env_has(s, name, nlen, &exists);
        if (rc == JR_OK) *out = j_value_bool(exists);
        return rc;
    }
    case HB_PROC_ENV_OR: {
        const char* name;
        const char* def;
        size_t nlen;
        size_t dlen;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        name = j_string_data(s, args[0]);
        nlen = j_string_len(s, args[0]);
        def = j_string_data(s, args[1]);
        dlen = j_string_len(s, args[1]);
        if (!host_text_key_valid(name, nlen, true)) return JR_ERR_BAD_ARG;
        return j_process_env_or(s, name, nlen, def, dlen, out);
    }
    case HB_IO_WRITE_LINE: {
        const char* bytes;
        size_t len;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        bytes = j_string_data(s, args[0]);
        len = j_string_len(s, args[0]);
        rc = j_io_write_stdout(s, bytes, len);
        if (rc == JR_OK) {
            rc = j_io_write_stdout(s, "\n", 1);
        }
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_IO_WRITE_ERR_LINE: {
        const char* bytes;
        size_t len;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        bytes = j_string_data(s, args[0]);
        len = j_string_len(s, args[0]);
        rc = j_io_write_stderr(s, bytes, len);
        if (rc == JR_OK) {
            rc = j_io_write_stderr(s, "\n", 1);
        }
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_IO_WRITE_BYTES:
    case HB_IO_WRITE_ERR_BYTES: {
        size_t len;
        size_t i;
        unsigned char* bytes = NULL;
        JResult rc;
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        len = j_array_len(s, args[0]);
        if (len > 0) {
            bytes = (unsigned char*)malloc(len);
            if (bytes == NULL) j_rt_oom();
        }
        for (i = 0; i < len; ++i) {
            JValue item = j_array_get(s, args[0], i);
            int64_t value = 0;
            if (!j_value_is_int(item) ||
                (item.tag == JV_BIGINT && item.as.ptr == NULL)) {
                free(bytes);
                return JR_ERR_BAD_ARG;
            }
            if (j_bigint_to_i64(s, item, &value) != JR_OK || value < 0 ||
                value > 255) {
                free(bytes);
                return JR_ERR_RANGE;
            }
            bytes[i] = (unsigned char)value;
        }
        if (index == HB_IO_WRITE_BYTES) {
            rc = j_io_write_stdout_bytes(s, (const char*)bytes, len);
        } else {
            rc = j_io_write_stderr_bytes(s, (const char*)bytes, len);
        }
        free(bytes);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_IO_READ_LINE:
        return j_io_read_line(s, out);
    case HB_IO_READ_ALL:
        return j_io_read_all(s, out);
    case HB_IO_READ_ALL_BYTES:
        return j_io_read_all_bytes(s, out);
    /* ---- t7: Array / Dictionary methods (frozen contract section 10) ----
     * Receiver tag is validated here before calling the internal helper;
     * position/type failures are returned as JResult so host_call maps
     * RANGE -> HostRange and keeps BAD_TAG as an uncatchable tag error. */
    case HB_ARR_SIZE: {
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        *out = j_value_int((int64_t)j_array_len(s, args[0]));
        return JR_OK;
    }
    case HB_ARR_IS_EMPTY: {
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        *out = j_value_bool(j_array_len(s, args[0]) == 0);
        return JR_OK;
    }
    case HB_ARR_INSERT: {
        JResult rc = j_array_insert(s, args[0], args[1], args[2]);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_ARR_ERASE: {
        bool removed = false;
        JResult rc = j_array_erase(s, args[0], args[1], &removed);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_ARR_POP_AT:
        return j_array_pop_at(s, args[0], args[1], out);
    case HB_ARR_CLEAR: {
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        j_array_clear(s, args[0]);
        *out = j_value_null();
        return JR_OK;
    }
    case HB_ARR_HAS: {
        JValue idx;
        JResult rc = j_array_find(s, args[0], args[1], &idx);
        if (rc != JR_OK) return rc;
        *out = j_value_bool(idx.tag == JV_INT && idx.as.i >= 0);
        return JR_OK;
    }
    case HB_ARR_FIND: {
        JValue idx;
        JResult rc = j_array_find(s, args[0], args[1], &idx);
        if (rc != JR_OK) return rc;
        *out = idx;
        return JR_OK;
    }
    case HB_ARR_SLICE:
        return j_array_slice(s, args[0], args[1], args[2], out);
    case HB_ARR_REVERSE: {
        JResult rc = j_array_reverse(s, args[0]);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_ARR_SORT: {
        JResult rc = j_array_sort(s, args[0]);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_ARR_DUPLICATE: {
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        *out = j_array_clone(s, args[0]);
        return JR_OK;
    }
    case HB_DICT_SIZE: {
        if (args[0].tag != JV_DICT || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        *out = j_value_int((int64_t)j_dict_len(s, args[0]));
        return JR_OK;
    }
    case HB_DICT_IS_EMPTY: {
        if (args[0].tag != JV_DICT || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        *out = j_value_bool(j_dict_len(s, args[0]) == 0);
        return JR_OK;
    }
    case HB_DICT_HAS: {
        bool found = false;
        JResult rc;
        if (args[0].tag != JV_DICT || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        rc = j_dict_contains(s, args[0], args[1], &found);
        if (rc != JR_OK) return rc;
        *out = j_value_bool(found);
        return JR_OK;
    }
    case HB_DICT_ERASE: {
        bool removed = false;
        JResult rc;
        if (args[0].tag != JV_DICT || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        rc = j_dict_remove(s, args[0], args[1], &removed);
        if (rc != JR_OK) return rc;
        *out = j_value_bool(removed);
        return JR_OK;
    }
    case HB_DICT_CLEAR: {
        if (args[0].tag != JV_DICT || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        j_dict_clear(s, args[0]);
        *out = j_value_null();
        return JR_OK;
    }
    case HB_DICT_MERGE: {
        JResult rc;
        if (args[2].tag != JV_BOOL) return JR_ERR_BAD_TAG;
        rc = j_dict_merge(s, args[0], args[1], args[2].as.b);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_DICT_DUPLICATE: {
        if (args[0].tag != JV_DICT || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        *out = j_dict_clone(s, args[0]);
        return JR_OK;
    }
    /* ---- signal batch v1 (frozen contract sections 5.1-5.3 and 8.3) ----
     * The four append-only primitives live in signal.c.  Tag/shape
     * validation is defensive only (the emitter already guards Callable
     * handlers); a non-callable handler is JR_ERR_BAD_ARG with no side
     * effect, a bad object/name handle is JR_ERR_BAD_TAG.  Host bridge maps
     * BAD_ARG to the existing HostBadArg exception and leaves BAD_TAG on the
     * existing internal error channel. */
    case HB_SIGNAL_CONNECT: {
        JResult rc = j_signal_connect(s, args[0], args[1], args[2]);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_SIGNAL_DISCONNECT: {
        JResult rc = j_signal_disconnect(s, args[0], args[1], args[2]);
        if (rc == JR_OK) *out = j_value_null();
        return rc;
    }
    case HB_SIGNAL_IS_CONNECTED:
        return j_signal_is_connected(s, args[0], args[1], args[2], out);
    case HB_SIGNAL_SNAPSHOT:
        return j_signal_snapshot(s, args[0], args[1], out);
    /* ---- Runtime Foundations std.json (frozen contract section 3;
     * ids 101..112, append-only).  All rows are pure (no OS access, no
     * new tags/ops/records).  Value-level failures use the bridge codes
     * from contract 3.9; tag mismatches on the statically-typed String
     * arguments stay on the internal BAD_TAG channel. ---- */
    case HB_JSON_PARSE: {
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        return json_parse_impl(s, args[0], false, out);
    }
    case HB_JSON_IS_VALID: {
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        /* true iff parse(text) would succeed; syntax and limit failures
         * (bad-arg/range) become false, never a Host error. */
        rc = json_parse_impl(s, args[0], true, out);
        if (rc == JR_OK) {
            *out = j_value_bool(true);
            return JR_OK;
        }
        if (rc == JR_ERR_BAD_ARG || rc == JR_ERR_RANGE) {
            *out = j_value_bool(false);
            return JR_OK;
        }
        return rc;
    }
    case HB_JSON_STRINGIFY:
        return json_stringify_impl(s, args[0], false, 0, out);
    case HB_JSON_STRINGIFY_PRETTY: {
        int64_t indent;
        if (!host_arg_is_int(args, 1)) return JR_ERR_BAD_TAG;
        /* An int outside int64 cannot be in 1..8 -> value-domain range. */
        if (j_value_to_i64(s, args[1], &indent) != JR_OK) {
            return JR_ERR_RANGE;
        }
        return json_stringify_impl(s, args[0], true, indent, out);
    }
    case HB_JSON_KIND:
        return json_kind_impl(s, args[0], out);
    case HB_JSON_IS_NULL:
        *out = j_value_bool(args[0].tag == JV_NULL);
        return JR_OK;
    case HB_JSON_AS_BOOL:
        if (args[0].tag != JV_BOOL) return JR_ERR_BAD_ARG;
        *out = args[0];
        return JR_OK;
    case HB_JSON_AS_INT:
        /* Exact int family only: no truncation, no float/bool acceptance. */
        if (!host_arg_is_int(args, 0)) return JR_ERR_BAD_ARG;
        *out = args[0];
        return JR_OK;
    case HB_JSON_AS_FLOAT: {
        double d;
        if (args[0].tag == JV_FLOAT) {
            *out = args[0]; /* -0.0/NaN/Inf pass through unchanged */
            return JR_OK;
        }
        if (!host_arg_is_int(args, 0)) return JR_ERR_BAD_ARG;
        /* Correctly-rounded int -> binary64 (nearest-even); an out-of-range
         * value rounds to +-infinity -> value-domain range error. */
        d = j_bigint_to_double(s, args[0]);
        if (host_float_kind(d) == 1) return JR_ERR_RANGE;
        *out = j_value_float(d);
        return JR_OK;
    }
    case HB_JSON_AS_STRING:
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_ARG;
        *out = args[0];
        return JR_OK;
    case HB_JSON_AS_ARRAY:
        /* Same-reference accessor: returns the caller's array unchanged. */
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_ARG;
        }
        *out = args[0];
        return JR_OK;
    case HB_JSON_AS_OBJECT: {
        JDict* d;
        size_t i;
        if (args[0].tag != JV_DICT || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_ARG;
        }
        d = (JDict*)args[0].as.ptr;
        /* A dictionary with any non-String key is not a JSON object. */
        for (i = 0; i < d->len; ++i) {
            if (d->entries[i].key.tag != JV_STRING) return JR_ERR_BAD_ARG;
        }
        *out = args[0];
        return JR_OK;
    }
    /* ---- Runtime Foundations std.process (frozen contract section 4;
     * ids 113..114, append-only).  All argument validation, program
     * resolution, pipe I/O, timeout kill/reap and resource cleanup live in
     * rtf_process.c; these cases only apply the run text-decode rule and
     * build the result tuple.  Recoverable failures use the code names of
     * contract 4.7 through the existing host_throw bridge. ---- */
    case HB_PROC_RUN: {
        RtfProcResult pres;
        JResult prc;
        memset(&pres, 0, sizeof(pres));
        prc = rtf_proc_run(s, args, 0, &pres);
        if (prc != JR_OK) return prc;
        /* proc.run: strict RFC 3629 UTF-8 on the whole captured stream.
         * One invalid stream fails the call after the child has already
         * been reaped and the pipes closed (even when exit_code == 0). */
        if (!host_utf8_valid(pres.out, pres.out_len) ||
            !host_utf8_valid(pres.err, pres.err_len)) {
            rtf_proc_free_result(&pres);
            return JR_ERR_INVALID_UTF8;
        }
        prc = host_proc_text_tuple(s, &pres, out);
        rtf_proc_free_result(&pres);
        return prc;
    }
    case HB_PROC_RUN_BYTES: {
        RtfProcResult pres;
        JResult prc;
        memset(&pres, 0, sizeof(pres));
        prc = rtf_proc_run(s, args, 1, &pres);
        if (prc != JR_OK) return prc;
        prc = host_proc_bytes_tuple(s, &pres, out);
        rtf_proc_free_result(&pres);
        return prc;
    }
    /* ---- Runtime Foundations std.path (frozen contract section 5;
     * ids 115..123, append-only).  All rows are pure lexical functions:
     * no file-system access, no symlink resolution, no case folding
     * beyond the Windows ASCII rule.  Platform family comes from
     * jpl_platform(); the underlying rtf_path_* routines are family
     * parameterized so the C tests can exercise both rule sets.  Only
     * bad-arg failures exist (NUL bytes, unsupported Windows shapes,
     * relative/non-absolute relative() operands); tag mismatches on the
     * statically-typed arguments stay on the internal BAD_TAG channel. */
    case HB_PATH_JOIN: {
        JArray* a;
        size_t i;
        const char* sep_bytes;
        size_t sep_len;
        HostBuf joined;
        char* result = NULL;
        size_t result_len = 0;
        JValue str;
        JResult rc;
        int any = 0;
        if (args[0].tag != JV_ARRAY || args[0].as.ptr == NULL) {
            return JR_ERR_BAD_TAG;
        }
        a = (JArray*)args[0].as.ptr;
        rtf_path_separator(jpl_platform(), &sep_bytes, &sep_len);
        memset(&joined, 0, sizeof(joined));
        for (i = 0; i < a->len; ++i) {
            JValue it = a->items[i];
            const char* d;
            size_t n;
            if (it.tag != JV_STRING || it.as.ptr == NULL) {
                free(joined.data);
                return JR_ERR_BAD_TAG;
            }
            d = j_string_data(s, it);
            n = j_string_len(s, it);
            if (memchr(d, '\0', n) != NULL) {
                free(joined.data);
                return JR_ERR_BAD_ARG;
            }
            if (n == 0) continue; /* empty parts are skipped */
            if (!any) {
                host_buf_append(&joined, d, n);
                any = 1;
            } else {
                host_buf_append(&joined, sep_bytes, sep_len);
                host_buf_append(&joined, d, n);
            }
        }
        if (!any) {
            /* All-empty parts: "" without normalization (contract 5.1). */
            JValue empty = j_value_null();
            rc = j_string_new(s, "", 0u, &empty);
            if (rc != JR_OK) return rc;
            *out = empty;
            return JR_OK;
        }
        rc = rtf_path_normalize(jpl_platform(), joined.data, joined.len,
                                &result, &result_len);
        free(joined.data);
        if (rc != JR_OK) return rc;
        rc = j_string_new(s, result, result_len, &str);
        rtf_path_free(result);
        if (rc != JR_OK) return rc;
        *out = str;
        return JR_OK;
    }
    case HB_PATH_NORMALIZE:
    case HB_PATH_BASENAME:
    case HB_PATH_DIRNAME:
    case HB_PATH_EXTNAME:
    case HB_PATH_STEM: {
        const char* p;
        size_t plen;
        char* rp = NULL;
        size_t rl = 0;
        JValue str;
        JResult rc;
        int family;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        p = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        family = jpl_platform();
        switch (index) {
        case HB_PATH_NORMALIZE:
            rc = rtf_path_normalize(family, p, plen, &rp, &rl);
            break;
        case HB_PATH_BASENAME:
            rc = rtf_path_basename(family, p, plen, &rp, &rl);
            break;
        case HB_PATH_DIRNAME:
            rc = rtf_path_dirname(family, p, plen, &rp, &rl);
            break;
        case HB_PATH_EXTNAME:
            rc = rtf_path_extname(family, p, plen, &rp, &rl);
            break;
        default:
            rc = rtf_path_stem(family, p, plen, &rp, &rl);
            break;
        }
        if (rc != JR_OK) return rc;
        rc = j_string_new(s, rp, rl, &str);
        rtf_path_free(rp);
        if (rc != JR_OK) return rc;
        *out = str;
        return JR_OK;
    }
    case HB_PATH_IS_ABSOLUTE: {
        const char* p;
        size_t plen;
        bool absolute = false;
        JResult rc;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        p = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        rc = rtf_path_is_absolute(jpl_platform(), p, plen, &absolute);
        if (rc != JR_OK) return rc;
        *out = j_value_bool(absolute);
        return JR_OK;
    }
    case HB_PATH_RELATIVE: {
        const char* from;
        const char* to;
        size_t flen;
        size_t tlen;
        char* rp = NULL;
        size_t rl = 0;
        JValue str;
        JResult rc;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        from = j_string_data(s, args[0]);
        flen = j_string_len(s, args[0]);
        to = j_string_data(s, args[1]);
        tlen = j_string_len(s, args[1]);
        rc = rtf_path_relative(jpl_platform(), from, flen, to, tlen,
                               &rp, &rl);
        if (rc != JR_OK) return rc;
        rc = j_string_new(s, rp, rl, &str);
        rtf_path_free(rp);
        if (rc != JR_OK) return rc;
        *out = str;
        return JR_OK;
    }
    case HB_PATH_SEPARATOR: {
        const char* sep_bytes;
        size_t sep_len;
        JResult rc;
        rtf_path_separator(jpl_platform(), &sep_bytes, &sep_len);
        rc = j_string_new(s, sep_bytes, sep_len, out);
        return rc;
    }
    /* ---- Runtime Foundations std.fs extensions (frozen contract
     * sections 5.7..5.12; ids 124..129, append-only).  Argument
     * validation lives in rtf_fs_ext.c; these cases only check the
     * statically-typed tags and apply the *out discipline. ---- */
    case HB_FS_TEMP_DIR:
        return rtf_fs_temp_dir(s, out);
    case HB_FS_TEMP_FILE:
    case HB_FS_TEMP_DIRECTORY: {
        const char* prefix;
        size_t plen;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        prefix = j_string_data(s, args[0]);
        plen = j_string_len(s, args[0]);
        return rtf_fs_temp_create(s, prefix, plen,
                                  index == HB_FS_TEMP_DIRECTORY ? 1 : 0, out);
    }
    case HB_FS_WALK: {
        const char* root;
        size_t rlen;
        int64_t max_depth = 0;
        if (!host_arg_is_string(args, 0)) return JR_ERR_BAD_TAG;
        if (!host_arg_is_int(args, 1)) return JR_ERR_BAD_TAG;
        /* Legal domain: -1 or 0..J_FS_WALK_MAX_DEPTH (contract 5.9). */
        if (j_value_to_i64(s, args[1], &max_depth) != JR_OK) {
            return JR_ERR_BAD_ARG;
        }
        root = j_string_data(s, args[0]);
        rlen = j_string_len(s, args[0]);
        return rtf_fs_walk(s, root, rlen, max_depth, out);
    }
    case HB_FS_COPY_FILE:
    case HB_FS_COPY_TREE: {
        const char* from;
        const char* to;
        size_t flen;
        size_t tlen;
        int overwrite;
        if (!host_arg_is_string(args, 0) || !host_arg_is_string(args, 1)) {
            return JR_ERR_BAD_TAG;
        }
        if (args[2].tag != JV_BOOL) return JR_ERR_BAD_TAG;
        from = j_string_data(s, args[0]);
        flen = j_string_len(s, args[0]);
        to = j_string_data(s, args[1]);
        tlen = j_string_len(s, args[1]);
        overwrite = args[2].as.b ? 1 : 0;
        if (index == HB_FS_COPY_FILE) {
            return rtf_fs_copy_file(s, from, flen, to, tlen, overwrite);
        }
        return rtf_fs_copy_tree(s, from, flen, to, tlen, overwrite);
    }
    /* ---- Runtime Foundations std.log (frozen contract section 6;
     * ids 130..139, append-only).  All logger handles, sinks, thresholds and
     * record formatting live in rtf_log.c; these cases only forward the
     * row selection (op == id - 130).  Recoverable failures use the bridge
     * classes of contract 6.8 (bad-arg, not-found, range, unserializable,
     * io). ---- */
    case HB_LOG_DEFAULT_LOGGER:
    case HB_LOG_CREATE:
    case HB_LOG_SET_LEVEL:
    case HB_LOG_LOG:
    case HB_LOG_TRACE:
    case HB_LOG_DEBUG:
    case HB_LOG_INFO:
    case HB_LOG_WARN:
    case HB_LOG_ERROR:
    case HB_LOG_CLOSE:
        return rtf_log_dispatch(s, (int)(index - (uint32_t)HB_LOG_DEFAULT_LOGGER),
                                args, out);
    /* ---- Runtime Foundations std.random (frozen contract section 7;
     * ids 140..148, append-only).  The per-JState xoshiro256** generator and
     * its exact arithmetic live in rtf_random.c; these cases only forward
     * the row selection (op == id - 140).  Recoverable failures: range and
     * io (OS entropy); wrong dynamic tags stay on the internal BAD_TAG
     * channel. ---- */
    case HB_RANDOM_SEED:
    case HB_RANDOM_RANDOMIZE:
    case HB_RANDOM_NEXT_U64:
    case HB_RANDOM_NEXT_INT:
    case HB_RANDOM_NEXT_RANGE:
    case HB_RANDOM_NEXT_FLOAT:
    case HB_RANDOM_NEXT_BOOL:
    case HB_RANDOM_CHOICE:
    case HB_RANDOM_SHUFFLE:
        return rtf_random_dispatch(s,
                                   (int)(index - (uint32_t)HB_RANDOM_SEED),
                                   args, out);
    /* ---- async v1 (append-only rows 149..152; contract section 4.2) ---- */
    case HB_ASYNC_NEW_TASK: {
        /* args[0] must be a bytecode function handle; the rest are the
         * arguments of the new PENDING task.  Never starts it. */
        if (args[0].tag != JV_BYTECODE_FN || args[0].as.ptr == NULL ||
            ((const JGcObject*)args[0].as.ptr)->kind != OBJ_BYTECODE_FN) {
            return JR_ERR_BAD_TAG;
        }
        return j_task_new(s, args[0], argc > 1u ? &args[1] : NULL,
                          argc - 1u, out);
    }
    case HB_ASYNC_TRY_START: {
        /* Read-only decision: only a PENDING task handle starts (READY at the
         * FIFO tail -> true).  Every other value/state -> false, never throw,
         * never abort, no allocation. */
        JValue v = args[0];
        bool started = false;
        if (v.tag == JV_TASK && v.as.ptr != NULL &&
            ((const JGcObject*)v.as.ptr)->kind == OBJ_TASK &&
            ((const JTask*)v.as.ptr)->state == JT_PENDING) {
            if (j_task_start(s, v) == JR_OK) started = true;
        }
        *out = j_value_bool(started);
        return JR_OK;
    }
    case HB_ASYNC_SLEEP: {
        /* Language int only (JV_INT or JV_BIGINT).  Clamp negative to 0 and
         * values above INT64_MAX to INT64_MAX; creates an unstarted TIMED
         * task for now_ms + delay (uint64 saturating). */
        uint64_t delay;
        if (!j_value_is_int(args[0])) return JR_ERR_BAD_TAG;
        if (args[0].tag == JV_INT) {
            delay = (args[0].as.i <= 0) ? UINT64_C(0)
                                        : (uint64_t)args[0].as.i;
        } else if (j_bigint_cmp(s, args[0], j_value_int(0)) <= 0) {
            delay = UINT64_C(0);
        } else if (j_bigint_cmp(s, args[0],
                                j_bigint_from_i64(s, INT64_MAX)) > 0) {
            delay = (uint64_t)INT64_MAX;
        } else {
            int64_t ms = 0;
            (void)j_value_to_i64(s, args[0], &ms);
            delay = (uint64_t)ms;
        }
        return j_async_task_new_timer(s, delay, out);
    }
    case HB_ASYNC_YIELD_NOW:
        return j_async_task_new_immediate(s, out);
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
    rc = host_dispatch(s, index, args, argc, out);
    if (rc == JR_OK) return JR_OK;
    /* t7: a dictionary key that is unhashable at runtime (e.g. an Array or
     * NaN reaching dict.has/erase through an erased/any key) stays the
     * native JR_ERR_UNHASHABLE runtime error, exactly like the existing
     * Dictionary opcode path; it is not wrapped into a catchable language
     * exception.  No pre-t7 host row ever returns this code. */
    if (rc == JR_ERR_UNHASHABLE) return rc;
    if (rc == JR_ERR_BAD_TAG || rc == JR_ERR_ARITY ||
        rc == JR_ERR_THROWN) {
        return rc;
    }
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
HOST_DEFINE_THUNK(26)
HOST_DEFINE_THUNK(27)
HOST_DEFINE_THUNK(28)
HOST_DEFINE_THUNK(29)
HOST_DEFINE_THUNK(30)
HOST_DEFINE_THUNK(31)
HOST_DEFINE_THUNK(32)
HOST_DEFINE_THUNK(33)
HOST_DEFINE_THUNK(34)
HOST_DEFINE_THUNK(35)
HOST_DEFINE_THUNK(36)
HOST_DEFINE_THUNK(37)
HOST_DEFINE_THUNK(38)
HOST_DEFINE_THUNK(39)
HOST_DEFINE_THUNK(40)
HOST_DEFINE_THUNK(41)
HOST_DEFINE_THUNK(42)
HOST_DEFINE_THUNK(43)
HOST_DEFINE_THUNK(44)
HOST_DEFINE_THUNK(45)
HOST_DEFINE_THUNK(46)
HOST_DEFINE_THUNK(47)
HOST_DEFINE_THUNK(48)
HOST_DEFINE_THUNK(49)
HOST_DEFINE_THUNK(50)
HOST_DEFINE_THUNK(51)
HOST_DEFINE_THUNK(52)
HOST_DEFINE_THUNK(53)
HOST_DEFINE_THUNK(54)
HOST_DEFINE_THUNK(55)
HOST_DEFINE_THUNK(56)
HOST_DEFINE_THUNK(57)
HOST_DEFINE_THUNK(58)
HOST_DEFINE_THUNK(59)
HOST_DEFINE_THUNK(60)
HOST_DEFINE_THUNK(61)
HOST_DEFINE_THUNK(62)
HOST_DEFINE_THUNK(63)
HOST_DEFINE_THUNK(64)
HOST_DEFINE_THUNK(65)
HOST_DEFINE_THUNK(66)
HOST_DEFINE_THUNK(67)
HOST_DEFINE_THUNK(68)
HOST_DEFINE_THUNK(69)
HOST_DEFINE_THUNK(70)
HOST_DEFINE_THUNK(71)
HOST_DEFINE_THUNK(72)
HOST_DEFINE_THUNK(73)
HOST_DEFINE_THUNK(74)
HOST_DEFINE_THUNK(75)
HOST_DEFINE_THUNK(76)
HOST_DEFINE_THUNK(77)
HOST_DEFINE_THUNK(78)
HOST_DEFINE_THUNK(79)
HOST_DEFINE_THUNK(80)
HOST_DEFINE_THUNK(81)
HOST_DEFINE_THUNK(82)
HOST_DEFINE_THUNK(83)
HOST_DEFINE_THUNK(84)
HOST_DEFINE_THUNK(85)
HOST_DEFINE_THUNK(86)
HOST_DEFINE_THUNK(87)
HOST_DEFINE_THUNK(88)
HOST_DEFINE_THUNK(89)
HOST_DEFINE_THUNK(90)
HOST_DEFINE_THUNK(91)
HOST_DEFINE_THUNK(92)
HOST_DEFINE_THUNK(93)
HOST_DEFINE_THUNK(94)
HOST_DEFINE_THUNK(95)
/* signal batch v1: append-only thunks for ids 97..100 (0-based 96..99). */
HOST_DEFINE_THUNK(96)
HOST_DEFINE_THUNK(97)
HOST_DEFINE_THUNK(98)
HOST_DEFINE_THUNK(99)
/* Runtime Foundations std.json: append-only thunks for ids 101..112
 * (0-based 100..111). */
HOST_DEFINE_THUNK(100)
HOST_DEFINE_THUNK(101)
HOST_DEFINE_THUNK(102)
HOST_DEFINE_THUNK(103)
HOST_DEFINE_THUNK(104)
HOST_DEFINE_THUNK(105)
HOST_DEFINE_THUNK(106)
HOST_DEFINE_THUNK(107)
HOST_DEFINE_THUNK(108)
HOST_DEFINE_THUNK(109)
HOST_DEFINE_THUNK(110)
HOST_DEFINE_THUNK(111)
/* Runtime Foundations std.process: append-only thunks for ids 113..114
 * (0-based 112..113). */
HOST_DEFINE_THUNK(112)
HOST_DEFINE_THUNK(113)
/* Runtime Foundations std.path: append-only thunks for ids 115..123
 * (0-based 114..122). */
HOST_DEFINE_THUNK(114)
HOST_DEFINE_THUNK(115)
HOST_DEFINE_THUNK(116)
HOST_DEFINE_THUNK(117)
HOST_DEFINE_THUNK(118)
HOST_DEFINE_THUNK(119)
HOST_DEFINE_THUNK(120)
HOST_DEFINE_THUNK(121)
HOST_DEFINE_THUNK(122)
/* Runtime Foundations std.fs extensions: append-only thunks for ids
 * 124..129 (0-based 123..128). */
HOST_DEFINE_THUNK(123)
HOST_DEFINE_THUNK(124)
HOST_DEFINE_THUNK(125)
HOST_DEFINE_THUNK(126)
HOST_DEFINE_THUNK(127)
HOST_DEFINE_THUNK(128)
/* Runtime Foundations std.log: append-only thunks for ids 130..139
 * (0-based 129..138). */
HOST_DEFINE_THUNK(129)
HOST_DEFINE_THUNK(130)
HOST_DEFINE_THUNK(131)
HOST_DEFINE_THUNK(132)
HOST_DEFINE_THUNK(133)
HOST_DEFINE_THUNK(134)
HOST_DEFINE_THUNK(135)
HOST_DEFINE_THUNK(136)
HOST_DEFINE_THUNK(137)
HOST_DEFINE_THUNK(138)
/* Runtime Foundations std.random: append-only thunks for ids 140..148
 * (0-based 139..147). */
HOST_DEFINE_THUNK(139)
HOST_DEFINE_THUNK(140)
HOST_DEFINE_THUNK(141)
HOST_DEFINE_THUNK(142)
HOST_DEFINE_THUNK(143)
HOST_DEFINE_THUNK(144)
HOST_DEFINE_THUNK(145)
HOST_DEFINE_THUNK(146)
HOST_DEFINE_THUNK(147)
/* async v1: append-only thunks for ids 149..152 (0-based 148..151). */
HOST_DEFINE_THUNK(148)
HOST_DEFINE_THUNK(149)
HOST_DEFINE_THUNK(150)
HOST_DEFINE_THUNK(151)

static const JNativeFn host_thunk_table[152] = {
    host_thunk_0, host_thunk_1, host_thunk_2, host_thunk_3,
    host_thunk_4, host_thunk_5, host_thunk_6, host_thunk_7,
    host_thunk_8, host_thunk_9, host_thunk_10, host_thunk_11,
    host_thunk_12, host_thunk_13, host_thunk_14, host_thunk_15,
    host_thunk_16, host_thunk_17, host_thunk_18, host_thunk_19,
    host_thunk_20, host_thunk_21, host_thunk_22, host_thunk_23,
    host_thunk_24, host_thunk_25, host_thunk_26, host_thunk_27,
    host_thunk_28, host_thunk_29, host_thunk_30, host_thunk_31,
    host_thunk_32, host_thunk_33, host_thunk_34, host_thunk_35,
    host_thunk_36, host_thunk_37, host_thunk_38, host_thunk_39,
    host_thunk_40, host_thunk_41, host_thunk_42, host_thunk_43,
    host_thunk_44, host_thunk_45, host_thunk_46, host_thunk_47,
    host_thunk_48, host_thunk_49, host_thunk_50, host_thunk_51,
    host_thunk_52, host_thunk_53, host_thunk_54, host_thunk_55,
    host_thunk_56, host_thunk_57, host_thunk_58, host_thunk_59,
    host_thunk_60, host_thunk_61, host_thunk_62, host_thunk_63,
    host_thunk_64, host_thunk_65, host_thunk_66, host_thunk_67,
    host_thunk_68, host_thunk_69, host_thunk_70, host_thunk_71,
    host_thunk_72, host_thunk_73, host_thunk_74, host_thunk_75,
    host_thunk_76, host_thunk_77, host_thunk_78, host_thunk_79,
    host_thunk_80, host_thunk_81, host_thunk_82, host_thunk_83,
    host_thunk_84, host_thunk_85, host_thunk_86, host_thunk_87,
    host_thunk_88, host_thunk_89, host_thunk_90, host_thunk_91,
    host_thunk_92, host_thunk_93, host_thunk_94, host_thunk_95,
    host_thunk_96, host_thunk_97, host_thunk_98, host_thunk_99,
    host_thunk_100, host_thunk_101, host_thunk_102, host_thunk_103,
    host_thunk_104, host_thunk_105, host_thunk_106, host_thunk_107,
    host_thunk_108, host_thunk_109, host_thunk_110, host_thunk_111,
    host_thunk_112, host_thunk_113,
    host_thunk_114, host_thunk_115, host_thunk_116, host_thunk_117,
    host_thunk_118, host_thunk_119, host_thunk_120, host_thunk_121,
    host_thunk_122, host_thunk_123, host_thunk_124, host_thunk_125,
    host_thunk_126, host_thunk_127, host_thunk_128,
    host_thunk_129, host_thunk_130, host_thunk_131, host_thunk_132,
    host_thunk_133, host_thunk_134, host_thunk_135, host_thunk_136,
    host_thunk_137, host_thunk_138, host_thunk_139, host_thunk_140,
    host_thunk_141, host_thunk_142, host_thunk_143, host_thunk_144,
    host_thunk_145, host_thunk_146, host_thunk_147,
    host_thunk_148, host_thunk_149, host_thunk_150, host_thunk_151
};

/* Compile-time guard: the thunk table must stay parallel to the core table,
 * so an appended row can never silently index past the thunks. */
_Static_assert(sizeof(host_thunk_table) / sizeof(host_thunk_table[0]) ==
                   sizeof(j_host_core_table) / sizeof(j_host_core_table[0]),
               "thunk table must have one entry per core builtin row");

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
