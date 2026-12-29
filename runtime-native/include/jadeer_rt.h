#ifndef JADEER_RT_H
#define JADEER_RT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum JTag {
    JV_NULL = 0,
    JV_BOOL,
    JV_FLOAT,
    JV_INT,                    /* unboxed int64 immediate (JValue.as.i) */
    JV_STRING,
    JV_ARRAY,
    JV_TUPLE,
    JV_DICT,
    JV_SET,
    JV_OBJECT,
    JV_FUNCTION,
    JV_CALLABLE,
    JV_TASK,
    JV_BIGINT = 13,
    JV_BYTECODE_FN = 14,
    JV_RANGE = 15              /* t4: immutable Range value (OBJ_RANGE, append-only) */
} JTag;

typedef enum JResult {
    JR_OK = 0,
    JR_ERR_BAD_TAG = 1,        /* accessor tag mismatch */
    JR_ERR_INVALID_UTF8 = 2,   /* byte sequence is not valid UTF-8 */
    JR_ERR_BAD_NUMBER = 3,     /* BigInt parse: empty/invalid/empty limbs */
    JR_ERR_RANGE = 4,          /* buffer too small and similar capacity errors */
    JR_ERR_UNHASHABLE = 5,     /* dict/set key is NaN or an unhashable tag */
    JR_ERR_ARITY = 6,          /* RN-C: dynamic call argument count mismatch */
    JR_ERR_VM_STACK_OVERFLOW = 7, /* VM-0: operand stack violation or call depth */
    JR_ERR_STEP_LIMIT = 8,        /* VM-0: instruction step budget exhausted */
    JR_ERR_BAD_ENCODING = 9,      /* VM-0: bytecode structural validation failed */
    JR_ERR_THROWN = 10,           /* RN-D: native callback threw a language exception */
    JR_ERR_UNCAUGHT = 11,         /* RN-D: language exception escaped the VM run */
    JR_ERR_CANCELLED = 12,        /* RN-E: awaited task was cancelled */
    JR_ERR_BAD_STATE = 13,        /* RN-E: operation does not match task state */
    JR_ERR_DEADLOCK = 14,         /* RN-F: await cycle or host await stuck */
    JR_ERR_NOT_FOUND = 15,        /* RN-G: OS entity does not exist (missing path,
                                   * list target is a regular file, missing parent) */
    JR_ERR_IO = 16,               /* RN-G: any other OS-level failure (permissions,
                                   * open/read/write/flush/close, enumeration, ...) */
    JR_ERR_BAD_ARG = 17,          /* RN-G: malformed textual OS key (path or env
                                   * name): empty, embedded NUL, invalid UTF-8, over
                                   * J_PLATFORM_MAX_TEXT_BYTES, '=' inside an env name */
    JR_ERR_DIV_ZERO = 18,         /* RN-H: integer division/modulo/divmod by zero
                                   * (maps to the language ZeroDivisionError) */
    JR_ERR_BAD_VALUE = 19,        /* RN-H: argument value outside the valid domain
                                   * (negative pow exponent, negative shift count) */
    JR_ERR_BAD_VERSION = 20,      /* RN-I-B: image magic/version/flag bits rejected */
    JR_ERR_UNSERIALIZABLE = 21,   /* RN-I-B: save met a value/structure outside the
                                   * serializable set (native fn, callable, bound
                                   * method, task, foreign-module fn, ...) */
    JR_ERR_MISSING_BUILTIN = 22,  /* RN-J: image references a host builtin or
                                   * host class name not present in this
                                   * JState's registry (load-time binding) */
    /* ---- generic native extension ABI v1 (append-only; contract 7.2) ---- */
    JR_ERR_MISSING_EXTENSION = 23, /* .jbc load: name bound by neither the
                                   * core table nor a loaded extension */
    JR_ERR_EXTENSION_LOAD = 24,    /* explicit loader: manifest library could
                                   * not be loaded (missing / LoadLibrary /
                                   * GetProcAddress failure) */
    JR_ERR_EXTENSION_ABI = 25,     /* explicit loader: manifest / descriptor
                                   * ABI mismatch, duplicate module, ... */
    JR_ERR_EXTENSION_INIT = 26     /* explicit loader: init() returned non-0 */
} JResult;

typedef struct JState JState;

typedef struct JValue {
    JTag tag;
    union {
        bool b;
        double f;
        int64_t i;    /* JV_INT payload: two's complement, all 64 bits valid */
        void* ptr;
    } as;
} JValue;

/* ---- Native function callback (RN-C) ---- */

typedef JResult (*JNativeFn)(JState* s, const JValue* args, size_t argc,
                             JValue* out);

/* Create a runtime instance; returns NULL on allocation failure. */
JState* j_rt_new(void);

/* Destroy a runtime instance, including all GC objects still on its list. */
void j_rt_free(JState* s);

/* Root stack: save the current depth, root a JValue slot, or restore depth. */
size_t j_root_mark(JState* s);
void j_root_push(JState* s, JValue* slot);
void j_root_restore(JState* s, size_t mark);

/* Force a stop-the-world mark-and-sweep collection. */
void j_gc_collect(JState* s);

/* Make allocation trigger a collection (test stress option). */
void j_gc_set_stress(JState* s, bool enabled);

/* Number of GC objects currently on the object list. */
size_t j_gc_object_count(const JState* s);

/* ---- Automatic garbage collection (JADEER_AUTO_GC_CONTRACT v1) ---- */
/* Default object-threshold floor.  Errata (t8, measured): lowered from
 * 2^18 to 2^16 so the worst churn pause at live<=100K stays inside the
 * GC-P-6 hard gate of 20 ms with margin; the floor semantics (GC-B-6,
 * GC-C-2.2) and everything else are unchanged.
 * Errata (t11, measured): lowered again from 2^16 (65,536) to 53,000.
 * After the small-int fast path (t3) a 65,536-object trigger window
 * accumulates ~2.1x more container payload bytes per cycle (fewer, larger
 * objects per iteration), which pushed the default peak working set past
 * the t1 §8.3 hard gate (1.05x baseline) on 4/6 benchmark workloads.  The
 * floor semantics (GC-B-6, GC-C-2.2) are unchanged: the adaptive rule
 * stays T = max(floor, 2 * last-live).  53,000 keeps every t1 §8.3
 * collection-count gate satisfiable (pure-BigInt reference <= 38 cycles,
 * string <= 20) while cutting the per-cycle allocation window enough for
 * the default peak WS gates.
 * Errata (t5, measured; docs/JADEER_VM_V3_T5_GC_TUNING_REPORT_2026-12-26.md):
 * raised from 53,000 to 98,304 after the v3 call-centric + t4 representation
 * changes shrank the per-cycle allocation set.  Frozen candidate matrix
 * {53,000, 65,536, 98,304, 131,072}: 98,304 is the largest T_min passing the
 * gates -- Collections GC cycles 50 -> 31, total_pause_ms mean 611 -> 570,
 * peak WS 165.37 -> 161.32 MiB (0.976x of the 53,000 baseline), self-host
 * stage1->stage2 wall 30.59 -> 30.49 s and fixed point SHA unchanged,
 * reference collection-count gates BigInt 2 <= 38 / string 10 <= 20,
 * GC-P-7 39.2 ns/obj <= 120.  65,536 and 131,072 fail the peak-WS <= 1.05x
 * gate (1.149x / 1.272x) and show a larger low-live GC-P-6 pause.
 * Floor semantics (GC-B-6, GC-C-2.2) unchanged: T = max(floor, 2*last-live). */
#define J_GC_DEFAULT_MIN_THRESHOLD ((size_t)98304)
#define J_GC_DEFAULT_MIN_BYTES     ((size_t)1 << 28)   /* 256 MiB */
#define J_GC_GROWTH_FACTOR         2.0                 /* fixed in v1 */

/* Number of GC object kinds tracked per kind.  Must equal the internal
 * J_GC_KIND_MAX (static assert in gc.c). */
#define J_GC_STATS_KINDS 18u

typedef struct JGcStats {
    uint64_t collections;         /* every completed collection: auto + stress + explicit */
    uint64_t auto_collections;    /* subset triggered by the automatic policy */
    uint64_t stress_collections;  /* subset triggered by j_gc_set_stress */
    uint64_t explicit_collections;/* subset triggered by j_gc_collect */
    uint64_t objects_allocated;   /* gc_alloc_object calls since j_rt_new */
    uint64_t bytes_allocated;     /* accounted bytes since j_rt_new (headers + payload hooks) */
    uint64_t total_pause_ms;      /* sum of collection wall times (j_time_monotonic_ms) */
    uint64_t max_pause_ms;        /* longest single collection */
    size_t   live_objects;        /* survivors of the last collection (0 before the first) */
    size_t   live_bytes;          /* estimated header + payload bytes of live_objects */
    size_t   peak_live_objects;   /* max live_objects over all collections */
    size_t   peak_live_bytes;     /* max live_bytes over all collections */
    size_t   threshold_objects;   /* current automatic trigger (objects) */
    size_t   threshold_bytes;     /* current automatic trigger (bytes) */
    bool     auto_enabled;        /* automatic policy on */
    bool     stress;              /* stress option on */
    /* ---- VM v3 profiling (Phase 0; append-only) -------------------------
     * Contract: docs/JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md
     * section 13.1.  Every field is monotonic and saturates. */
    uint64_t freed_objects;                  /* objects reclaimed by sweep */
    uint64_t reuse_hits, reuse_misses;       /* gc_heap_take: parked node hit / allocator path */
    uint64_t mark_us, sweep_us;              /* accumulated mark / sweep time (j_time_monotonic_us) */
    uint32_t pause_buckets[5];               /* per collection pause_us: <=1ms, <=5ms, <=20ms, <=100ms, >100ms */
    uint64_t allocated_by_kind[J_GC_STATS_KINDS]; /* gc_alloc_object calls per kind */
    size_t   live_by_kind[J_GC_STATS_KINDS];      /* survivors of the last collection per kind */
    size_t   interned_strings;               /* intern table size (0 until the table exists) */
} JGcStats;

/* Enable/disable the automatic policy. Counters and thresholds are kept. */
void j_gc_set_auto(JState* s, bool enabled);
/* Lower bounds of the adaptive thresholds; 0 restores the default. The
 * current thresholds become max(new floor, GF * last live set). */
void j_gc_set_threshold(JState* s, size_t min_objects);
void j_gc_set_byte_threshold(JState* s, size_t min_bytes);
/* Copy the statistics block. s == NULL or out == NULL aborts. */
void j_gc_stats(const JState* s, JGcStats* out);

/* Minimal array API used to exercise the garbage collector. */
JValue j_array_new(JState* s);
void j_array_push(JState* s, JValue array, JValue value);
size_t j_array_len(JState* s, JValue array);
JValue j_array_get(JState* s, JValue array, size_t index);

/* ---- JValue helpers (RN-A) ---- */

JValue j_value_null(void);
JValue j_value_bool(bool b);
JValue j_value_float(double f);

/* JV_INT: unboxed int64 immediate (two's complement, all 64 bits valid).
 * Pure: never allocates, never touches the GC. */
JValue j_value_int(int64_t v);

/* True iff v is a language int in either representation (JV_INT or
 * JV_BIGINT).  The language type int keeps arbitrary precision: values
 * inside int64 are carried as JV_INT immediates and only results outside
 * int64 are canonical JV_BIGINT objects. */
bool j_value_is_int(JValue v);

/* Checked int64 accessor.  Non-int -> JR_ERR_BAD_TAG.  JV_INT -> *out =
 * as.i, JR_OK.  JV_BIGINT -> JR_OK iff it fits int64, else JR_ERR_RANGE
 * (like j_bigint_to_i64).  out must be non-NULL (abort otherwise); *out is
 * only written on JR_OK.  Never allocates for JV_INT. */
JResult j_value_to_i64(JState* s, JValue v, int64_t* out);

/* Canonicalise an int value (normal form): a JV_BIGINT that fits int64
 * becomes JV_INT(value); JV_INT, out-of-range BigInt and every non-int are
 * returned unchanged.  Pure: never allocates.  s may be NULL (unused). */
JValue j_value_normalize_int(JState* s, JValue v);

bool j_value_is_null(JValue v);
bool j_value_is_bool(JValue v);
bool j_value_is_float(JValue v);
/* Representation predicate only: true iff v.tag == JV_BIGINT.  Use
 * j_value_is_int to test the language type int (a JV_INT immediate is an
 * equally valid int value). */
bool j_value_is_bigint(JValue v);
bool j_value_is_string(JValue v);
JTag j_value_tag(JValue v);

JResult j_value_as_bool(JValue v, bool* out);
JResult j_value_as_float(JValue v, double* out);

/* ---- JBigInt (RN-A) ---- */

/* Returns JV_INT(v) for every int64 v: immediate, no allocation, no GC
 * accounting (every int64 value is already in normal form). */
JValue j_bigint_from_i64(JState* s, int64_t v);

/* Parses decimal text; text/error rules unchanged.  The result is in
 * normal form: values inside int64 are JV_INT immediates, larger values
 * are canonical JV_BIGINT objects. */
JResult j_bigint_parse(JState* s, const char* text, size_t len, JValue* out);

/* The remaining j_bigint_* arithmetic/shift/bit/comparison/conversion
 * functions accept the whole int family (JV_INT or JV_BIGINT) in every
 * argument and return normal-form results (int64-range results are JV_INT
 * immediates).  Non-int arguments remain a programming error (abort).
 * Semantics, error codes and their priorities are unchanged. */
size_t j_bigint_to_str_size(JState* s, JValue v);
JResult j_bigint_to_str(JState* s, JValue v, char* buf, size_t cap);
int j_bigint_cmp(JState* s, JValue a, JValue b);
JValue j_bigint_add(JState* s, JValue a, JValue b);
JValue j_bigint_sub(JState* s, JValue a, JValue b);
JValue j_bigint_mul(JState* s, JValue a, JValue b);

/* ---- JBigInt arithmetic (RN-H) ---- */

/* Every RN-H function below accepts the whole int family (JV_INT immediate
 * or JV_BIGINT) in each int argument and returns a normal-form result:
 * an int64-range value is a JV_INT immediate, anything larger is a
 * canonical JV_BIGINT object.  Error codes and priorities are unchanged. */

/* Frozen result-magnitude ceiling: RN-H operations refuse results needing
 * more limbs. 2^24 limbs = 64 MiB magnitude buffer on all platforms
 * (~1.616e8 decimal digits). */
#define J_BIGINT_MAX_LIMBS ((size_t)1 << 24)

/* Floor division (SPEC `//`): q = floor(a/b), rounding toward negative
 * infinity. b == 0 -> JR_ERR_DIV_ZERO. Never returns JR_ERR_RANGE
 * (|q| <= |a|). *out is written only on JR_OK. */
JResult j_bigint_div(JState* s, JValue a, JValue b, JValue* out);

/* Modulo (SPEC `%`): r = a - b*floor(a/b); r == 0 or sign(r) == sign(b);
 * |r| < |b|. b == 0 -> JR_ERR_DIV_ZERO. Never returns JR_ERR_RANGE.
 * *out is written only on JR_OK. */
JResult j_bigint_mod(JState* s, JValue a, JValue b, JValue* out);

/* Both halves in one call: a == b*q + r with q == floor(a/b).
 * divmod(a,b) == (div(a,b), mod(a,b)) exactly. b == 0 -> JR_ERR_DIV_ZERO;
 * on any error neither *out_q nor *out_r is written. */
JResult j_bigint_divmod(JState* s, JValue a, JValue b,
                        JValue* out_q, JValue* out_r);

/* Power (SPEC `**`): base^exp with a BigInt exponent that must be >= 0;
 * 0**0 == 1. exp < 0 -> JR_ERR_BAD_VALUE; the frozen a-priori magnitude
 * pre-check (contract 9.2) exceeding J_BIGINT_MAX_LIMBS -> JR_ERR_RANGE.
 * *out is written only on JR_OK. */
JResult j_bigint_pow(JState* s, JValue base, JValue exp, JValue* out);

/* Left shift (SPEC `<<`): a * 2^n with a BigInt count that must be >= 0.
 * n < 0 -> JR_ERR_BAD_VALUE; pre-check over the limit -> JR_ERR_RANGE
 * (a == 0 succeeds with 0 for any n). *out is written only on JR_OK. */
JResult j_bigint_shl(JState* s, JValue a, JValue n, JValue* out);

/* Arithmetic right shift (SPEC `>>`): floor(a / 2^n) with a BigInt count
 * that must be >= 0. n < 0 -> JR_ERR_BAD_VALUE; never JR_ERR_RANGE.
 * *out is written only on JR_OK. */
JResult j_bigint_shr(JState* s, JValue a, JValue n, JValue* out);

/* Bitwise AND over the infinite two's-complement representations
 * (contract 5.1): negative iff both operands negative. Always succeeds
 * (OOM aborts); returns the normal form (i64*64 results are immediates). */
JValue j_bigint_and(JState* s, JValue a, JValue b);

/* Bitwise OR: negative iff either operand negative. Always succeeds. */
JValue j_bigint_or(JState* s, JValue a, JValue b);

/* Bitwise XOR: negative iff exactly one operand negative. Always succeeds. */
JValue j_bigint_xor(JState* s, JValue a, JValue b);

/* Bitwise invert (SPEC unary `~`): inv(x) == -x - 1. Always succeeds. */
JValue j_bigint_inv(JState* s, JValue a);

/* True iff v's value lies in [INT64_MIN, INT64_MAX].  JV_INT is always
 * true.  No allocation. */
bool j_bigint_fits_i64(JState* s, JValue v);

/* Exact conversion: JR_OK and *out set iff fits_i64(v); otherwise
 * JR_ERR_RANGE with *out untouched.  JV_INT writes as.i directly.  The
 * INT64_MIN path must not go through int64 negation (same discipline as
 * j_bigint_from_i64). */
JResult j_bigint_to_i64(JState* s, JValue v, int64_t* out);

/* ---- JString (RN-A) ---- */

JResult j_string_new(JState* s, const char* bytes, size_t len, JValue* out);
size_t j_string_len(JState* s, JValue v);
size_t j_string_codepoint_count(JState* s, JValue v);
const char* j_string_data(JState* s, JValue v);
bool j_string_equal(JState* s, JValue a, JValue b);
int j_string_cmp(JState* s, JValue a, JValue b);
JValue j_string_concat(JState* s, JValue a, JValue b);

/* ---- Value equality and hashing (RN-B) ---- */

/* Tag-sensitive key/identity channel.  The int family is one key family:
 * JV_INT(x) and JV_BIGINT(x) are equal and hash identically; int vs float
 * (and every other cross-tag pair) stays unequal. */
bool j_value_equal(JState* s, JValue a, JValue b);

/* JV_INT is hashable: hash(JV_INT x) == hash(JV_BIGINT x) for every int64
 * value (same frozen FNV-1a sign/limb formula). */
bool j_value_hash(JState* s, JValue v, uint64_t* out);

/* ---- Complete JArray (RN-B) ---- */

JValue j_array_pop(JState* s, JValue array);
void j_array_set(JState* s, JValue array, size_t i, JValue v);
void j_array_clear(JState* s, JValue array);
bool j_array_contains(JState* s, JValue array, JValue v);
JValue j_array_clone(JState* s, JValue array);

/* ---- JTuple (RN-B) ---- */

JValue j_tuple_new(JState* s, const JValue* items, size_t n);
size_t j_tuple_len(JState* s, JValue tuple);
JValue j_tuple_get(JState* s, JValue tuple, size_t i);

/* ---- JDict (RN-B) ---- */

JValue j_dict_new(JState* s);
JResult j_dict_put(JState* s, JValue dict, JValue key, JValue value, bool* inserted);
JResult j_dict_get(JState* s, JValue dict, JValue key, JValue* out, bool* found);
JResult j_dict_remove(JState* s, JValue dict, JValue key, bool* removed);
JResult j_dict_contains(JState* s, JValue dict, JValue key, bool* found);
JValue j_dict_keys(JState* s, JValue dict);
JValue j_dict_values(JState* s, JValue dict);
size_t j_dict_len(JState* s, JValue dict);
void j_dict_clear(JState* s, JValue dict);

/* ---- JSet (RN-B) ---- */

JValue j_set_new(JState* s);
JResult j_set_add(JState* s, JValue set, JValue key, bool* inserted);
JResult j_set_remove(JState* s, JValue set, JValue key, bool* removed);
JResult j_set_contains(JState* s, JValue set, JValue key, bool* found);
size_t j_set_len(JState* s, JValue set);
void j_set_clear(JState* s, JValue set);
JValue j_set_items(JState* s, JValue set);

/* ---- JClass (RN-C) ---- */

JValue  j_class_new(JState* s, JValue name, JValue base,
                    const JValue* field_names, size_t n);
JValue  j_class_name(JState* s, JValue cls);
JValue  j_class_base(JState* s, JValue cls);
size_t  j_class_field_count(JState* s, JValue cls);
JResult j_class_field_index(JState* s, JValue cls, JValue name,
                            size_t* out, bool* found);
bool    j_class_is_kind(JState* s, JValue cls, JValue ancestor);

/* ---- JObject (RN-C) ---- */

JValue j_object_new(JState* s, JValue cls);
JValue j_object_class(JState* s, JValue obj);
size_t j_object_field_count(JState* s, JValue obj);
JValue j_object_get(JState* s, JValue obj, size_t i);
void   j_object_set(JState* s, JValue obj, size_t i, JValue v);

/* ---- JFunction (RN-C) ---- */

JValue j_function_new(JState* s, JValue name, size_t arity,
                      bool variadic, JNativeFn fn);
JValue j_function_name(JState* s, JValue fn);
size_t j_function_arity(JState* s, JValue fn);
bool   j_function_is_variadic(JState* s, JValue fn);
JResult j_function_call(JState* s, JValue fn,
                        const JValue* args, size_t argc, JValue* out);

/* ---- JCallable (RN-C) ---- */

JValue  j_callable_from_function(JState* s, JValue fn);
JValue  j_callable_bind(JState* s, JValue callable, JValue receiver);
JValue  j_callable_receiver(JState* s, JValue callable);
JValue  j_callable_function(JState* s, JValue callable);
JResult j_callable_call(JState* s, JValue callable,
                        const JValue* args, size_t argc, JValue* out);

/* ---- JThrowable (RN-D) ---- */

/* True when v carries the JV_OBJECT tag and points at an OBJ_THROWABLE
 * object. Never aborts and never allocates. */
bool j_value_is_throwable(JValue v);

/* Construct an immutable throwable. cls must be a class handle, message
 * must be JV_NULL or a string handle, cause must be JV_NULL or another
 * throwable handle; any other input aborts (programming error). */
JValue j_throwable_new(JState* s, JValue cls, JValue message, JValue cause);

/* Accessors: an invalid handle aborts; missing message/cause is JV_NULL. */
JValue j_throwable_class(JState* s, JValue t);
JValue j_throwable_message(JState* s, JValue t);
JValue j_throwable_cause(JState* s, JValue t);

/* Matching: cls == JV_NULL is a wildcard, a class handle matches the
 * throwable's class or any of its ancestors with j_class_is_kind. */
bool j_throwable_matches(JState* s, JValue t, JValue cls);

/* ---- JTask and the cooperative single-threaded scheduler (RN-E) ---- */

typedef enum JTaskState {
    JT_PENDING   = 0,   /* created, not started */
    JT_READY     = 1,   /* started, waiting in the ready FIFO */
    JT_RUNNING   = 2,   /* being executed by j_task_drive */
    JT_COMPLETED = 3,   /* finished normally; result is valid */
    JT_FAILED    = 4,   /* failed; error is valid */
    JT_CANCELLED = 5,   /* cancelled; never executed */
    JT_WAITING   = 6,   /* RN-F: await-suspended, registered on a target */
    JT_TIMED     = 7    /* async v1: timer task armed in the timer queue;
                           not in the ready FIFO; not language-cancellable */
} JTaskState;

/* Create a PENDING task. Recoverable failures leave *out untouched and the
 * object list unchanged: JR_ERR_ARITY, JR_ERR_BAD_ENCODING. */
JResult j_task_new(JState* s, JValue fn, const JValue* args, size_t argc,
                   JValue* out);

/* PENDING -> READY (append to the ready FIFO tail). */
JResult j_task_start(JState* s, JValue task);

/* PENDING, READY, TIMED or WAITING -> CANCELLED; a READY task is removed
 * from the FIFO, a TIMED task leaves the timer queue, a WAITING task leaves
 * its target's waiter list. Any snapshot held by the cancelled task is
 * discarded (RN-F).  A TIMED task is removed from the timer queue before its
 * state changes, so it can never be promoted afterwards. */
JResult j_task_cancel(JState* s, JValue task);

JTaskState j_task_state(JState* s, JValue task);

/* COMPLETED -> JR_OK and *out = result; otherwise JR_ERR_BAD_STATE. */
JResult j_task_result(JState* s, JValue task, JValue* out);

/* FAILED with a language exception -> JR_OK and *out = throwable. */
JResult j_task_exception(JState* s, JValue task, JValue* out);

/* Dequeue and run one slice of the head of the ready FIFO; returns the task
 * handle (the task may be READY/WAITING again after a yield/await), or
 * JV_NULL when the FIFO is empty.  A non-bytecode helper task (IMMEDIATE /
 * TIMER) is completed in zero VM steps with result JV_NULL instead of
 * invoking the VM.  Never advances timers or the virtual clock.  Aborts
 * during an active VM run. */
JValue j_task_drive(JState* s);

/* Start a PENDING task, then drive the FIFO until the target reaches a
 * terminal state and deliver its outcome.  Between slices it promotes due
 * timers and, when the ready FIFO is empty but timers remain, advances the
 * virtual clock to the earliest deadline (async v1).  Without timers the
 * behaviour is the RN-F one verbatim.  Returns JR_ERR_DEADLOCK (without
 * touching last_error) when neither a ready task nor a timer remains while
 * the target is still non-terminal. Aborts during an active VM run. */
JResult j_task_await(JState* s, JValue task, JValue* out);

/* ---- async v1 event loop entry (append-only; contract section 6) ----
 * Run `fn(args...)` as a task and drive the single-threaded event loop until
 * the entry outcome is decided, then drain background work.  The entry
 * result is adopted once when it is a Task; the adopted task decides the
 * program outcome.  main success drains the ready FIFO and timer queue;
 * main failure stops without draining.  max_steps is read once and applied
 * as a whole-program instruction budget while this loop is active.
 * *out follows j_vm_run conventions (JR_OK / JR_ERR_UNCAUGHT).
 * Aborts if called while s->vm.running or s->async.loop_active. */
JResult j_async_run_main(JState* s, JValue fn, const JValue* args,
                         size_t argc, JValue* out);

/* ---- Bytecode VM core (VM-0) ---- */

/* Frozen VM-0 opcode values (one 32-bit instruction unit: op:8 | operand:24). */
typedef enum JOp {
    JO_NOP = 0x00,
    JO_LOAD_NULL = 0x01,
    JO_LOAD_TRUE = 0x02,
    JO_LOAD_FALSE = 0x03,
    JO_LOAD_CONST = 0x04,
    JO_POP = 0x05,
    JO_DUP = 0x06,
    JO_LOAD_LOCAL = 0x07,
    JO_STORE_LOCAL = 0x08,
    JO_JUMP = 0x09,
    JO_JUMP_IF_FALSE = 0x0A,
    JO_JUMP_IF_TRUE = 0x0B,
    JO_ADD = 0x0C,
    JO_SUB = 0x0D,
    JO_MUL = 0x0E,
    JO_EQ = 0x0F,
    JO_CMP_LT = 0x10,
    JO_CMP_GT = 0x11,
    JO_NOT = 0x12,
    JO_CALL = 0x13,
    JO_RET = 0x14,
    JO_THROW = 0x15,
    JO_END_FINALLY = 0x16,
    JO_AWAIT = 0x17,   /* RN-F: await the task on top of the stack */
    JO_YIELD = 0x18,   /* RN-F: cooperative yield (void) */
    /* ---- RN-I-A language-level opcodes (append-only 0x19..0x46;
     *      Exceptions v1 appends JO_CLEAR_PENDING = 0x47) ---- */
    JO_NEW_ARRAY = 0x19,
    JO_ARRAY_PUSH = 0x1A,
    JO_ARRAY_POP = 0x1B,
    /* [array][int] -> [value]; t4 append-only extension: a JV_RANGE receiver
     * is accepted for GET (r[i] = start + i*step, arbitrary-precision index
     * < len; negative -> BAD_VALUE, >= len -> RANGE, non-int -> BAD_TAG).
     * SET never accepts a Range receiver (BAD_TAG). */
    JO_ARRAY_GET = 0x1C,
    JO_ARRAY_SET = 0x1D,
    JO_NEW_TUPLE = 0x1E,
    JO_TUPLE_GET = 0x1F,
    JO_NEW_DICT = 0x20,
    JO_DICT_PUT = 0x21,
    JO_DICT_GET = 0x22,
    JO_DICT_TRY_GET = 0x23,
    JO_DICT_REMOVE = 0x24,
    JO_DICT_CONTAINS = 0x25,
    JO_DICT_KEYS = 0x26,
    JO_DICT_VALUES = 0x27,
    JO_NEW_SET = 0x28,
    JO_SET_ADD = 0x29,
    JO_SET_REMOVE = 0x2A,
    JO_SET_CONTAINS = 0x2B,
    JO_SET_ITEMS = 0x2C,
    /* [value] -> [int]; t4 append-only extension: JV_RANGE -> exact arbitrary
     * precision length (JV_INT in i64 range, canonical JV_BIGINT otherwise).
     * String stays the scalar count only on the str.len builtin path; JO_LEN
     * on String is the unchanged byte length. */
    JO_LEN = 0x2D,
    JO_SEQ_CONTAINS = 0x2E,
    JO_STR_CONCAT = 0x2F,
    JO_VALUE_EQ = 0x30,
    JO_DIV = 0x31,
    JO_FLOORDIV = 0x32,
    JO_MOD = 0x33,
    JO_POW = 0x34,
    JO_BIT_AND = 0x35,
    JO_BIT_OR = 0x36,
    JO_BIT_XOR = 0x37,
    JO_BIT_INV = 0x38,
    JO_SHL = 0x39,
    JO_SHR = 0x3A,
    JO_NEW_OBJECT = 0x3B,
    JO_GET_FIELD = 0x3C,
    JO_SET_FIELD = 0x3D,
    JO_IS_KIND = 0x3E,
    JO_HAS_TRAIT = 0x3F,
    JO_GET_STATIC = 0x40,
    JO_SET_STATIC = 0x41,
    JO_LOAD_METHOD = 0x42,
    JO_LOAD_SUPER = 0x43,
    JO_GET_GLOBAL = 0x44,
    JO_SET_GLOBAL = 0x45,
    JO_CALL_TUPLE = 0x46,
    /* Exceptions v1: discard the current frame's pending exception/return
     * and idle the dispatch cursor (operand must be 0). */
    JO_CLEAR_PENDING = 0x47,
    /* Call-syntax batch 3: [array] -> [tuple] (same length/order; operand
     * must be 0). Non-array tag -> JR_ERR_BAD_TAG. */
    JO_TUPLE_FROM_ARRAY = 0x48,
    /* Match/case batch 4: [value] -> [bool], operand selects the runtime
     * tag: 0 = Array, 1 = Tuple, 2 = Dictionary.
     * Closures batch 6 (errata: selector range extended to 0..6):
     * 3 = int (JV_INT or JV_BIGINT), 4 = float (JV_FLOAT), 5 = bool (JV_BOOL),
     * 6 = String (JV_STRING). Never fails on any value tag; any other
     * operand is rejected by structural validation. */
    JO_IS_TAG = 0x49,
    /* With/resource-cleanup batch 5: push the current frame's pending
     * exception (or JV_NULL when there is none / only a pending return).
     * Read-only: never clears or changes the pending state; operand must
     * be 0; exactly one step; allocates nothing. appended after JO_IS_TAG. */
    JO_GET_PENDING = 0x4A,
    /* ---- Closures batch 6 (append-only 0x4B..0x4E; operand must be 0) ----
     * See docs/JADEER_CLOSURES_CONTRACT.md section 6.2. */
    /* [v] -> [bool]: true iff v is a language callable representation
     * (JV_BYTECODE_FN, or JV_OBJECT of kind OBJ_METHOD / OBJ_CLOSURE).
     * Allocates nothing; never fails on any value. */
    JO_IS_CALLABLE = 0x4B,
    /* [fn][captures_array] -> [closure]: allocate one OBJ_CLOSURE holding a
     * JV_BYTECODE_FN and a JV_ARRAY of capture cells (single-element
     * Arrays). fn must be a valid bytecode-function handle. */
    JO_MAKE_CLOSURE = 0x4C,
    /* [v] -> [int]: expected positional argument count of a dynamic call:
     * bytecode fn -> arity; bound method -> arity - 1 (receiver not
     * counted); closure -> its fn's arity. Other values -> JR_ERR_BAD_TAG. */
    JO_CALLABLE_ARITY = 0x4D,
    /* [receiver][fn] -> [bound method]: bind a statically resolved bytecode
     * function handle to a non-null receiver (no runtime class lookup). */
    JO_BIND_METHOD = 0x4E,
    /* ---- VM v3 call-centric (append-only 0x4F..0x50) ----
     * [receiver][arg0..arg(argc-1)] -> [result]
     * operand = (argc << 16) | name_ci ; argc in 0..255 ; name_ci < const_count
     * and constants[name_ci] must be a JV_STRING (validated).  Resolves the
     * name on the receiver's runtime class (base chain, hashed method tables),
     * enters the bytecode frame in place (no JBoundMethod, no malloc) or calls
     * a native method with the declared args only (receiver never injected). */
    JO_CALL_METHOD = 0x4F,
    /* Same shape; lookup starts at the current function's super_target class
     * (inclusive) instead of the receiver's class.  BAD_STATE when
     * super_target is unset. */
    JO_CALL_SUPER = 0x50
} JOp;

typedef struct JVmErrorInfo {
    JResult  code;   /* JR_OK = no error since the last run */
    JValue   fn;     /* failing bytecode function; JV_NULL when not applicable */
    size_t   ip;     /* failing instruction unit index; 0 when not applicable */
    uint32_t line;   /* line table value; 0 without a table or when unknown */
} JVmErrorInfo;

/* ---- Exception table entries (RN-D) ---- */

typedef enum JVmExKind {
    JVX_EXCEPT = 0,   /* except entry: class-matched handler */
    JVX_FINALLY = 1   /* finally entry: unconditional handler */
} JVmExKind;

/* One handler region [start, end) with handler entry index. All fields are
 * u32 indices; the class reference is a constant-pool slot. */
typedef struct JVmExEntry {
    uint32_t start;
    uint32_t end;
    uint32_t handler;
    uint32_t kind;
    uint32_t cls_const;
} JVmExEntry;

/* Instruction encoding helper: op > 0xFF or operand > 0xFFFFFF aborts. */
uint32_t j_vm_encode_op(JOp op, uint32_t operand);

/* Bytecode function construction / mutation / introspection. */
JResult j_vm_function_new(JState* s, JValue name, size_t arity,
                          size_t local_count, const JValue* constants,
                          size_t const_count, const uint32_t* code,
                          size_t code_len, JValue* out);
void j_vm_function_set_const(JState* s, JValue fn, size_t index, JValue value);
void j_vm_function_set_line_table(JState* s, JValue fn, const uint32_t* lines);
void j_vm_function_set_ex_table(JState* s, JValue fn,
                                const JVmExEntry* entries, size_t count);
JResult j_vm_validate(JState* s, JValue fn);
JValue j_vm_function_name(JState* s, JValue fn);
size_t j_vm_function_arity(JState* s, JValue fn);
size_t j_vm_function_local_count(JState* s, JValue fn);
size_t j_vm_function_const_count(JState* s, JValue fn);
JValue j_vm_function_const_at(JState* s, JValue fn, size_t index);
size_t j_vm_function_code_len(JState* s, JValue fn);
bool j_vm_function_is_validated(JState* s, JValue fn);

/* Bytecode module registry (JV_OBJECT handle whose kind is OBJ_MODULE). */
JValue j_vm_module_new(JState* s, JValue name);
JResult j_vm_module_add_function(JState* s, JValue module, JValue fn);
JValue j_vm_module_find_function(JState* s, JValue module, JValue name);
size_t j_vm_module_function_count(JState* s, JValue module);
JValue j_vm_module_function_at(JState* s, JValue module, size_t i);

/* VM entry point, persistent limits and last-run diagnostics.
 *
 * Host rule H-1 (JADEER_AUTO_GC_CONTRACT section 6.1 GC-S-7): after
 * j_vm_run (or j_vm_task_slice) returns anything other than JR_OK, the
 * failing function handle recorded for j_vm_last_error is NOT rooted by
 * the runtime any more.  The host must not allocate (directly or
 * indirectly through any jadeer_rt API) until it has read
 * j_vm_last_error: with the automatic garbage collection enabled by
 * default, an allocation could trigger a collection that sweeps the
 * recorded handle while it is still unread, leaving info.fn dangling.
 * The same rule applies to *out on JR_ERR_UNCAUGHT: treat it like an
 * unrooted handle until it has been stored in a rooted location.
 * tools/vm_runner.c follows this rule by reading j_vm_last_error before
 * any further allocation. */
JResult j_vm_run(JState* s, JValue fn, const JValue* args, size_t argc,
                 JValue* out);
void j_vm_set_limits(JState* s, uint64_t max_steps, size_t max_depth,
                     size_t max_stack_slots);
void j_vm_last_error(const JState* s, JVmErrorInfo* out);

/* ---- VM profiling (Phase 0; append-only) --------------------------------
 * Contract: docs/JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md
 * section 13.2.  Counters live in JState and are always compiled in (cheap
 * saturating increments); only the per-instruction increment is controlled
 * by the JADEER_VM_PROFILE_INST build option (CMake default ON).  The
 * one-line stderr report is OFF by default and is switched on by
 * JADEER_VM_PROFILE=1|true|on|yes or by jadeer-vm --profile; enabling the
 * report never changes stdout, exit codes or VM behaviour.
 *
 * Field order is the report order.  The trailing frame_bind_* fields are
 * Phase 0 baseline-only counters for the pre-v3 vm_bind_bytecode_frame
 * malloc path (Commit A removes that path; they then stay 0). */
typedef struct JVmProfileStats {
    uint64_t instructions;               /* executed instruction units (JADEER_VM_PROFILE_INST) */
    uint64_t calls_method, calls_super;  /* CALL_METHOD / CALL_SUPER (0 before Commit B) */
    uint64_t calls_function;             /* CALL/CALL_TUPLE whose callee is JV_BYTECODE_FN */
    uint64_t calls_bound;                /* callee is OBJ_METHOD (materialized bound method) */
    uint64_t calls_closure, calls_native;
    uint64_t bound_methods_materialized; /* j_lang_bound_method_new calls */
    uint64_t frames_fast_pushed;         /* non-entry bytecode frames: ex_count==0 && !variadic */
    uint64_t frames_slow_pushed;         /* non-entry bytecode frames: ex_count>0 || variadic */
    uint64_t frames_popped;              /* non-entry frames left by return or exception unwind */
    uint64_t method_lookups;             /* j_class_find_method calls */
    uint64_t method_lookup_probes;       /* method-name entries examined by j_class_find_method */
    uint64_t method_lookup_misses;       /* j_class_find_method calls returning JV_NULL */
    uint64_t intern_hits;                /* intern-table hits (0 until intern exists) */
    uint64_t arg_shifts;                 /* argument shifts in vm_enter_frame (0 before Commit A) */
    uint64_t variadic_packs;             /* variadic JTuple packs while entering a frame */
    uint64_t stack_reallocs;             /* successful vm stack buffer reallocs */
    uint64_t frame_reallocs;             /* successful frame buffer reallocs */
    uint64_t exceptions_dispatched;      /* vm_start_dispatch entries (language exceptions) */
    uint64_t task_suspensions;           /* task snapshots taken at AWAIT/YIELD */
    /* ---- Phase 0 baseline-only (appended after the frozen v3 layout) ---- */
    uint64_t frame_bind_mallocs;         /* malloc calls in vm_bind_bytecode_frame (m > 0) */
    uint64_t frame_bind_malloc_bytes;    /* bytes requested by those malloc calls */
} JVmProfileStats;

/* Copy the VM profiling counters.  s == NULL or out == NULL aborts. */
void j_vm_profile_stats(const JState* s, JVmProfileStats* out);
/* Enable (true) or disable (false) the one-line "VM-PROFILE ..." report
 * written to stderr by j_rt_free.  s == NULL aborts. */
void j_vm_profile_set_enabled(JState* s, bool enabled);

/* Buffer roots: base points at a host buffer pointer variable (two-level
 * indirection) so marking follows reallocations. */
size_t j_root_buffer(JState* s, JValue** base, size_t count);
void j_root_buffer_set(JState* s, size_t handle, size_t count);
void j_root_buffer_drop(JState* s, size_t handle);

/* ---- Platform layer (RN-G): filesystem ---- */

/* Frozen textual-key byte limits (UTF-8 bytes, excluding any NUL). */
#define J_PLATFORM_MAX_TEXT_BYTES ((size_t)4096)  /* path / env name */
#define J_FS_MAX_FILE_BYTES ((size_t)1 << 24)     /* whole-file read cap */

/* Read an entire file into a new JString. The file content must be valid
 * UTF-8 (same frozen rules as j_string_new): otherwise JR_ERR_INVALID_UTF8
 * with no object created. *out is written only on JR_OK. */
JResult j_fs_read_string(JState* s, const char* path, size_t path_len,
                         JValue* out);

/* Read an entire file into a new Array[int] with one BigInt element per raw
 * byte (0..255).  The content is not UTF-8 validated: arbitrary binary data
 * (including 0x00 and 0x80..0xFF) is accepted.  Missing -> JR_ERR_NOT_FOUND,
 * directory/other OS failure -> JR_ERR_IO, malformed key -> JR_ERR_BAD_ARG,
 * final length over J_FS_MAX_FILE_BYTES -> JR_ERR_RANGE.  *out is written
 * only on JR_OK.  Allocation failure aborts via j_rt_oom (no object is
 * created on any recoverable failure). */
JResult j_fs_read_bytes(JState* s, const char* path, size_t path_len,
                        JValue* out);

/* Create or overwrite (truncate) a file with len raw bytes. bytes may be
 * NULL iff len == 0 (empty file). The file is closed before return. */
JResult j_fs_write_file(JState* s, const char* path, size_t path_len,
                        const char* bytes, size_t len);

/* Metadata queries (follow symlinks, stat semantics). A missing entity is
 * JR_OK with *out == false, NOT an error; *out is written only on JR_OK. */
JResult j_fs_exists(JState* s, const char* path, size_t path_len, bool* out);
JResult j_fs_is_dir(JState* s, const char* path, size_t path_len, bool* out);

/* List a directory: entry names (no path prefix, no "." / "..") as a new
 * Array[String]. Entry names must be valid UTF-8; any invalid name fails the
 * whole call with JR_ERR_INVALID_UTF8 and zero side effects. */
JResult j_fs_list_dir(JState* s, const char* path, size_t path_len,
                      JValue* out);

/* ---- Platform layer (RN-G): stdout / stderr ---- */

/* Write sink (test injection). Returns JR_OK on success; any other JResult
 * is propagated verbatim by j_io_write_*. */
typedef JResult (*JIoSinkFn)(void* ctx, const char* bytes, size_t len);

JResult j_io_write_stdout(JState* s, const char* bytes, size_t len);
JResult j_io_write_stderr(JState* s, const char* bytes, size_t len);
JResult j_io_flush_stdout(JState* s);
JResult j_io_flush_stderr(JState* s);
void j_io_set_stdout_sink(JState* s, JIoSinkFn fn, void* ctx); /* fn==NULL: default */
void j_io_set_stderr_sink(JState* s, JIoSinkFn fn, void* ctx);

/* ---- Platform layer (RN-G): process ---- */

/* Register the process argument vector, once per process. Deep-copies all
 * entries immediately; the host may release argv after this returns. */
JResult j_process_set_args(int argc, const char* const* argv);
JValue  j_process_args(JState* s);   /* Array[String]; empty until set */

/* Read one environment variable. Found: JR_OK + *out = value JString.
 * Missing: JR_OK + *out = JV_NULL. *out is written only on JR_OK. */
JResult j_process_env(JState* s, const char* name, size_t name_len,
                      JValue* out);

/* ---- Platform layer (RN-G): clocks (no JState: cannot fail or allocate) */

uint64_t j_time_monotonic_ms(void);  /* non-decreasing; arbitrary origin */
uint64_t j_time_monotonic_us(void);  /* non-decreasing, microsecond resolution, arbitrary origin */
int64_t  j_time_unix_ms(void);       /* wall clock, Unix epoch milliseconds */

/* ---- t6: std.fs mutations / std.env existence / std.io (append-only) ----
 * All functions follow the same path/name validation and JResult error
 * mapping as the existing filesystem and environment wrappers. */

/* Follow symlinks; true iff the target exists and is not a directory. */
JResult j_fs_is_file(JState* s, const char* path, size_t path_len, bool* out);
/* recursive=false: single-level mkdir (missing parent -> NOT_FOUND, existing
 * target -> IO).  recursive=true: create missing parents; an existing
 * directory is a no-op, an existing non-directory at any level -> IO. */
JResult j_fs_mkdir(JState* s, const char* path, size_t path_len, bool recursive);
/* Remove a file, an empty directory or a symlink/junction itself (never
 * follows links).  Non-empty directory -> IO; missing -> NOT_FOUND. */
JResult j_fs_remove(JState* s, const char* path, size_t path_len);
/* Rename/move on the same volume.  Existing destination directories are
 * never overwritten; an existing file is replaced only when the source is a
 * file; same item (same text / OS identity) is a successful no-op.  Neither
 * path is modified on JR_ERR_BAD_ARG. */
JResult j_fs_rename(JState* s, const char* from, size_t from_len,
                    const char* to, size_t to_len);

/* Environment existence without materializing the value (empty values exist). */
JResult j_process_env_has(JState* s, const char* name, size_t name_len,
                          bool* out);
/* Environment value or the default String when the variable is missing. */
JResult j_process_env_or(JState* s, const char* name, size_t name_len,
                         const char* def, size_t def_len, JValue* out);

/* std.io limits (native extension constants; 16 MiB). */
#define J_STDIO_MAX_LINE_BYTES ((size_t)1 << 24)
#define J_STDIO_MAX_READ_BYTES ((size_t)1 << 24)

/* stdin line: trailing LF consumed; a CR immediately before that LF is also
 * stripped.  Immediate EOF with zero bytes -> JV_NULL; an unterminated final
 * line is returned once and EOF null comes on the next call.  Exceeding
 * J_STDIO_MAX_LINE_BYTES -> RANGE, invalid UTF-8 -> INVALID_UTF8, IO failure
 * -> IO (already-consumed bytes stay consumed). */
JResult j_io_read_line(JState* s, JValue* out);
/* Everything left on stdin (no newline translation).  Empty -> "". */
JResult j_io_read_all(JState* s, JValue* out);
/* Everything left on stdin as raw bytes (Array[int], 0..255 JV_INT). */
JResult j_io_read_all_bytes(JState* s, JValue* out);
/* Raw byte writes: no CRLF translation.  On Windows the first non-empty raw
 * write flushes the stream and switches it to _O_BINARY (the switch is
 * sticky for the rest of the process on that stream); an injected JIT sink
 * is called directly with no mode switch. */
JResult j_io_write_stdout_bytes(JState* s, const char* bytes, size_t len);
JResult j_io_write_stderr_bytes(JState* s, const char* bytes, size_t len);

/* ---- RN-I-A language-level VM opcode API ---- */

/* Deep value equality recursion limit for JO_VALUE_EQ (frozen constant). */
#define J_VALUE_EQ_MAX_DEPTH 256u

/* JClass metadata extension (one-shot setters; violations abort). */
void j_class_set_method_table(JState* s, JValue cls, const JValue* names,
                              const JValue* fns, size_t count);
void j_class_set_static_table(JState* s, JValue cls, const JValue* names,
                              size_t count);
void j_class_set_trait_names(JState* s, JValue cls, const JValue* names,
                             size_t count);
void j_class_set_interfaces(JState* s, JValue cls, const JValue* ifaces,
                            size_t count);
void j_class_set_abstract(JState* s, JValue cls);
void j_class_set_interface(JState* s, JValue cls);
JValue j_class_find_method(JState* s, JValue cls, JValue name);
JResult j_class_static_index(JState* s, JValue cls, JValue name,
                             JValue* owner_out, size_t* out, bool* found);
size_t j_class_static_count(JState* s, JValue cls);
JValue j_class_static_at(JState* s, JValue cls, size_t slot);
void j_class_set_static_value(JState* s, JValue cls, size_t slot, JValue v);
bool j_class_implements(JState* s, JValue cls, JValue iface);
bool j_class_is_abstract(JState* s, JValue cls);
bool j_class_is_interface(JState* s, JValue cls);

/* JModule global slots. */
void j_vm_module_add_global(JState* s, JValue module, JValue name,
                            size_t* out_slot);
JResult j_vm_module_global_index(JState* s, JValue module, JValue name,
                                 size_t* out, bool* found);
size_t j_vm_module_global_count(JState* s, JValue module);
JValue j_vm_module_global_at(JState* s, JValue module, size_t slot);
void j_vm_module_set_global(JState* s, JValue module, size_t slot, JValue v);

/* JBytecodeFunction extension (one-shot setters; violations abort). */
void j_vm_function_set_home(JState* s, JValue fn, JValue module);
void j_vm_function_set_variadic(JState* s, JValue fn);
void j_vm_function_set_super_target(JState* s, JValue fn, JValue cls);
JValue j_vm_function_home(JState* s, JValue fn);
bool j_vm_function_is_variadic(JState* s, JValue fn);
JValue j_vm_function_super_target(JState* s, JValue fn);

/* Int family to IEEE 754 double (nearest-even; overflow -> +-Inf; no
 * alloc).  JV_INT(x) yields exactly the same bit pattern as the old
 * BigInt path of the same value. */
double j_bigint_to_double(JState* s, JValue v);

/* ---- RN-I-B bytecode image (.jbc) format ---- */

/* 8-byte image magic: 'J','A','D','E','E','R','B','C'. */
#define J_BC_MAGIC "JADEERBC"
#define J_BC_FORMAT_VERSION 1u

/* Frozen resource ceilings (all load-time pre-checked; see contract 2.4). */
#define J_BC_MAX_IMAGE_BYTES   ((size_t)1 << 26)   /* 64 MiB whole image */
#define J_BC_MAX_POOL          ((size_t)1 << 24)   /* pool entries */
#define J_BC_MAX_STRING_BYTES  ((size_t)1 << 24)   /* per string record */
#define J_BC_MAX_EX_ENTRIES    ((size_t)1 << 20)   /* per function */

/* Serialize the module closure (module + registered functions + constants +
 * class/value graph) into a malloc byte buffer. The module graph is not
 * modified; no GC object is created and no collection is triggered. On any
 * recoverable failure *out_bytes/*out_len are untouched and no memory is
 * returned. out_bytes is released with j_bc_free. */
JResult j_bc_save(JState* s, JValue module, char** out_bytes, size_t* out_len);

/* Free a j_bc_save output buffer or any buffer documented as j_bc_free-owned.
 * bytes == NULL is a no-op. Never frees GC memory. */
void j_bc_free(char* bytes);

/* Parse and validate an image, then build a fresh JModule (+ functions,
 * classes, values) in the runtime. The input buffer is only read (never
 * retained or aliased); the caller may free it immediately after the call.
 * Any recoverable failure leaves the runtime unchanged (no new GC objects,
 * *out_module untouched). The loaded functions pass full j_vm_validate
 * semantics at load. */
JResult j_bc_load(JState* s, const char* bytes, size_t len, JValue* out_module);

/* File wrappers over the RN-G port layer (identical textual-key rules and
 * error mapping as j_fs_*). save_file serializes first, then performs a
 * single truncate-write; load_file reads the whole file, then parses. */
JResult j_bc_save_file(JState* s, JValue module,
                       const char* path, size_t path_len);
JResult j_bc_load_file(JState* s, const char* path, size_t path_len,
                       JValue* out_module);

/* ---- RN-J host builtins ---- */

/* Frozen ABI version: identity of the core table's name/signature/semantics
 * set.  An incompatible change increments this and the .jbc format version. */
#define J_HOST_ABI_VERSION 1u

/* Capability bits (descriptive metadata, not an enforcement mechanism). */
#define J_HOST_CAP_FS   (1u << 0)   /* file / directory read-write */
#define J_HOST_CAP_IO   (1u << 1)   /* stdout / stderr write and flush */
#define J_HOST_CAP_PROC (1u << 2)   /* argv / env reads */
#define J_HOST_CAP_TIME (1u << 3)   /* clocks */
#define J_HOST_CAP_BC   (1u << 4)   /* .jbc image saving */
#define J_HOST_CAP_STR  (1u << 5)   /* pure string / formatting helpers (no I/O) */
#define J_HOST_CAP_NUM  (1u << 6)   /* pure numeric helpers (no I/O) */
#define J_HOST_CAP_BYTES (1u << 7)  /* pure byte-sequence helpers (no I/O) */
/* signal batch v1 (append-only metadata bit): the four signal.* host
 * builtin rows ids 97..100 (descriptive only, not an enforcement
 * mechanism).  Every earlier cap bit and J_HOST_ABI_VERSION stay unchanged. */
#define J_HOST_CAP_SIGNAL (1u << 8)
/* Runtime Foundations std.json (append-only metadata bit): the twelve
 * json.* host builtin rows ids 101..112 (descriptive only, not an
 * enforcement mechanism).  Every earlier cap bit and J_HOST_ABI_VERSION
 * stay unchanged. */
#define J_HOST_CAP_JSON (1u << 9)
/* Runtime Foundations std.path (append-only metadata bit): the nine
 * path.* host builtin rows ids 115..123 (descriptive only, not an
 * enforcement mechanism).  Every earlier cap bit and J_HOST_ABI_VERSION
 * stay unchanged. */
#define J_HOST_CAP_PATH (1u << 10)
/* Runtime Foundations std.random (append-only metadata bit): the nine
 * random.* host builtin rows ids 140..148 (descriptive only, not an
 * enforcement mechanism).  Every earlier cap bit and J_HOST_ABI_VERSION
 * stay unchanged. */
#define J_HOST_CAP_RANDOM (1u << 11)
/* Runtime Foundations std.log (append-only metadata bit): the ten log.*
 * host builtin rows ids 130..139 (descriptive only, not an enforcement
 * mechanism).  Every earlier cap bit and J_HOST_ABI_VERSION stay
 * unchanged. */
#define J_HOST_CAP_LOG (1u << 12)
/* async v1 (append-only metadata bit): the four async.* host builtin rows
 * ids 149..152 (async.new_task / async.try_start / async.sleep /
 * async.yield_now; descriptive only, not an enforcement mechanism).  Every
 * earlier cap bit and J_HOST_ABI_VERSION stay unchanged. */
#define J_HOST_CAP_ASYNC (1u << 13)

/* Second accepted .jbc format version (v1 stays J_BC_FORMAT_VERSION). */
#define J_BC_FORMAT_VERSION_2 2u
/* VM v3: the only accepted .jbc format version. */
#define J_BC_FORMAT_VERSION_3 3u
#define J_BC_CURRENT_FORMAT_VERSION J_BC_FORMAT_VERSION_3

/* Configure the host builtin registry for this JState, exactly once.
 * J_HOST_SET_CORE installs the core table (38 builtins of
 * J_HOST_ABI_VERSION: the frozen RN-J rows 1..14, the appended raw-byte FS
 * rows 15..16, the appended pure string/format rows 17..22 and the appended
 * pure UTF-8-bytes / float-bits rows 23..24 and the appended pure
 * byte-sequence rows 25..26 and the appended batch-1 rows 27..35:
 * conv.int / conv.float / conv.bool / conv.string / num.abs / num.min /
 * num.max / print.render / assert.fail and the appended Exceptions v1 rows
 * 36..38 exception.new / exception.message / exception.with_cause;
 * Host exception class AssertionError
 * is appended as Host class index 8);
 * J_HOST_SET_NONE installs an empty registry.
 * A JState that was never configured behaves identically to NONE.
 * Violations abort (programming error): s == NULL; second call (regardless
 * of argument); set outside the enum domain; an active VM run
 * (vm.frame_len != 0 || vm.running).  Returns JR_OK. */
typedef enum JHostBuiltinSet {
    J_HOST_SET_NONE = 0,
    J_HOST_SET_CORE = 1
} JHostBuiltinSet;
void j_host_builtins_set(JState* s, JHostBuiltinSet set);

/* ---- Runtime Foundations frozen JSON limits (contract 2.7) ----
 * Appendix-on constants for the std.json host rows ids 101..112.  Exceeding
 * a limit is a value-domain/resource failure (HostRange), never a syntax
 * failure (HostBadArg). */

/* json.parse / json.is_valid: input JString UTF-8 byte cap (16 MiB). */
#define J_JSON_MAX_INPUT_BYTES ((size_t)1 << 24)
/* json.stringify / json.stringify_pretty: result byte cap (64 MiB); a
 * overflowing result fails without producing a partial string. */
#define J_JSON_MAX_OUTPUT_BYTES ((size_t)1 << 26)
/* Container nesting cap (root scalar = depth 0; every array/object +1). */
#define J_JSON_MAX_DEPTH 128
/* Integer token decimal-digit cap (excluding the '-' sign). */
#define J_JSON_MAX_INT_DIGITS 10000
/* Any number token byte cap (sign, fraction, exponent all counted). */
#define J_JSON_MAX_NUMBER_BYTES 65536

/* ---- Runtime Foundations frozen std.process limits (contract 2.7/4.8) ----
 * Appendix-on constants for the std.process host rows ids 113..114
 * (proc.run / proc.run_bytes).  Exceeding a limit is a HostRange failure;
 * the stdin/argv/env limits are checked before any OS side effect. */
/* argv element count cap (including argv[0]). */
#define J_PROC_MAX_ARGS 4096
/* Sum of all argv element UTF-8 byte lengths (not counting terminators). */
#define J_PROC_MAX_ARGV_BYTES ((size_t)1 << 20)
/* env dictionary (env != null): sum(len(key) + len(value)) + one byte per pair. */
#define J_PROC_MAX_ENV_BYTES ((size_t)1 << 20)
/* stdin byte count cap (String for run / Array[int] for run_bytes). */
#define J_PROC_MAX_STDIN_BYTES ((size_t)1 << 24)
/* Capture cap PER stream (stdout and stderr each); exceeding kills+reaps. */
#define J_PROC_MAX_CAPTURE_BYTES ((size_t)1 << 24)
/* timeout_ms legal range is 0..J_PROC_TIMEOUT_MAX_MS (0 = no timeout). */
#define J_PROC_TIMEOUT_MAX_MS 2147483647

/* ---- Runtime Foundations frozen std.fs walk limits (contract 2.7/5.9)
 * ---- Appendix-on constants for the std.fs extension rows ids 124..129.
 * Exceeding a limit is a HostRange failure; the walk depth domain is
 * -1 (unlimited up to the hard cap) or 0..J_FS_WALK_MAX_DEPTH. */
/* fs.walk output entries / fs.copy_tree visited source entries cap. */
#define J_FS_WALK_MAX_ENTRIES 200000
/* Hard depth cap (root = depth 0); walk max_depth legal domain is
 * -1 or 0..this value. */
#define J_FS_WALK_MAX_DEPTH 256

/* ---- Runtime Foundations frozen std.log limit (contract 2.7/6.3) ----
 * Maximum number of live (not yet closed) loggers per JState, including
 * the default logger when it is open.  log.create beyond the cap ->
 * HostRange; log.close frees a live slot (the handle number is never
 * reused). */
#define J_LOG_MAX_LOGGERS 64

/* Look up the callable binding for a builtin name (exact byte match).
 * Returns the registry's JV_FUNCTION handle, or JV_NULL when the name is
 * not registered (unconfigured/empty registry, unknown name, empty name,
 * invalid UTF-8).  Never fails; allocates only on the first lookup hit
 * (creates and caches the binding, stress-safe). */
JValue j_host_builtin(JState* s, const char* name, size_t name_len);

/* ---- Generic native extension registry (JExt ABI v1, extension.c) --------
 * Product-agnostic: this section knows only manifests, the JExt* ABI from
 * jadeer_ext.h and canonical "module.function" names.  Every JState owns its
 * own registry; nothing is loaded unless a host asks for it.
 *
 * Discovery reads JADEER_EXTENSION_PATH (';' separated, in order) and then
 * <cwd>/extensions; a manifest is <root>/<dir>/jadeer-extension.json for
 * direct child directories of a root, sorted by directory name. */

/* Discover and validate manifests only (no DLL is loaded).  Idempotent;
 * invalid manifests are recorded as soft failures.  Returns JR_OK. */
JResult j_ext_discover(JState* s);

/* Discover (if needed) and then load every valid, not yet attempted manifest:
 * LoadLibraryExW -> "jadeer_extension_v1" -> descriptor validation ->
 * init().  Failures are per-extension and soft (recorded, never fatal).
 * Returns JR_OK; per-extension results are visible through the accessors
 * below and through j_bc_load's JR_ERR_MISSING_EXTENSION.  Idempotent. */
JResult j_ext_load_all(JState* s);

/* Explicit loader for ONE manifest file (absolute or cwd-relative path).
 * Validates the manifest and loads its library; returns JR_OK or
 * JR_ERR_EXTENSION_LOAD (24) / JR_ERR_EXTENSION_ABI (25) /
 * JR_ERR_EXTENSION_INIT (26).  A failed extension stays recorded as
 * unavailable.  Calling it twice for the same manifest is a no-op returning
 * the recorded result. */
JResult j_ext_load_manifest(JState* s, const char* manifest_path);

/* Registry hooks for the .jbc loader (allocation-free existence test, and
 * lazy handle creation for phase 2).  Names are canonical "module.function"
 * of a loaded extension. */
bool j_ext_function_exists(const JState* s, const char* name, size_t len);
JValue j_ext_bind_function(JState* s, const char* name, size_t len);
/* Manifest-declared arity of a loaded extension function (false if none). */
bool j_ext_function_arity_for(const JState* s, const char* name, size_t len,
                              uint32_t* out_arity);

/* Number of extensions whose init() succeeded on this JState. */
size_t j_ext_loaded_count(const JState* s);

/* Diagnostics for the most recent JR_ERR_MISSING_EXTENSION returned by
 * j_bc_load: the missing canonical name and a human-readable detail line
 * (unavailable reason such as "library not found: ...", "ABI mismatch: ...",
 * "init failed: ...", or "no manifest declares ...").  NUL-terminated,
 * owned by the JState; "" when nothing is recorded. */
const char* j_ext_missing_name(const JState* s);
const char* j_ext_missing_detail(const JState* s);

#ifdef __cplusplus
}

#endif

#endif /* JADEER_RT_H */
