#ifndef JADEER_RUNTIME_INTERNAL_H
#define JADEER_RUNTIME_INTERNAL_H

#include "jadeer_rt.h"

#if defined(_MSC_VER)
/* RN-E freezes the JTask field names (args/argc/result/exception/error...).
 * MSVC C mode treats those member names as file-scope declarations and
 * raises C4459 at every local variable with the same name in every
 * translation unit that includes this internal header. They are harmless
 * separate-namespace names, so suppress that diagnostic here. */
#pragma warning(disable: 4459)
#endif

/* GC object kinds. Stored in JGcObject.kind. */
typedef enum JObjKind {
    OBJ_BIGINT = 1,
    OBJ_STRING,
    OBJ_ARRAY,
    OBJ_TUPLE,
    OBJ_DICT,
    OBJ_SET,
    OBJ_OBJECT,
    OBJ_FUNCTION,
    OBJ_CALLABLE,
    OBJ_TASK,
    OBJ_CLASS = 11,
    OBJ_BYTECODE_FN = 12,
    OBJ_MODULE = 13,
    OBJ_THROWABLE = 14,
    OBJ_METHOD = 15,         /* RN-I-A: JBoundMethod */
    OBJ_CLOSURE = 16,        /* Closures batch 6: JClosure (append-only) */
    OBJ_RANGE = 17           /* t4: JRange (append-only, immutable value) */
} JObjKind;

/* One past the largest JObjKind value; bounds the per-kind GC arrays. */
#define J_GC_KIND_MAX 18

/* Common header at the beginning of every GC-managed object. */
typedef struct JGcObject {
    struct JGcObject* next;
    uint32_t kind;
    uint32_t size;
    uint8_t mark;
} JGcObject;

/* Minimal array object used by the first GC tests.
 *
 * VM v3 C1 (contract section 12.4, Phase C conditional): optional inline
 * storage for up to J_ARRAY_INLINE_SLOTS elements.  0 (the frozen default)
 * keeps the original 48-byte JArray.  When > 0 a fresh array starts with
 * cap == J_ARRAY_INLINE_SLOTS and items == inline_items; growing past the
 * inline capacity moves the items to a heap buffer with the usual doubling.
 * Invariant: items == inline_items <=> inline mode.  The inline slots live
 * inside the (non-moving) GC object, so the pointer stays valid. */
#ifndef J_ARRAY_INLINE_SLOTS
/* t4: Phase C candidate enabled after the gate data (allocated_by_kind
 * [OBJ_ARRAY] is 11.05% / 10.35% of allocated objects on Collections /
 * compiler self-host; items-buffer malloc calls 1.20M / 1.22M).  Build with
 * -DJ_ARRAY_INLINE_SLOTS=0 to return to the 48-byte heap-only JArray. */
#define J_ARRAY_INLINE_SLOTS 2
#endif
typedef struct JArray {
    JGcObject header;   /* must be the first member */
    size_t len;
    size_t cap;
    JValue* items;
#if J_ARRAY_INLINE_SLOTS > 0
    JValue inline_items[J_ARRAY_INLINE_SLOTS];
#endif
} JArray;

/* Arbitrary-precision integer (RN-A). Magnitude limbs are little-endian and
 * allocated with malloc; capacity is always exactly nlimbs. */
typedef struct JBigInt {
    JGcObject header;      /* must be the first member; kind == OBJ_BIGINT */
    int32_t sign;          /* 0 = non-negative (including zero), 1 = negative */
    size_t nlimbs;         /* >= 1 */
    uint32_t* limbs;       /* limbs[0] is the least significant 32 bits */
} JBigInt;

/* UTF-8 string (RN-A). data is a malloc buffer of byte_len bytes. */
typedef struct JString {
    JGcObject header;      /* must be the first member; kind == OBJ_STRING */
    size_t byte_len;       /* byte count, not including a trailing NUL */
    char* data;
    /* Lazily computed caches. A JString is immutable, so they never go stale:
     *   cp_count   : number of Unicode scalars; J_STRING_CP_UNKNOWN until counted.
     *   cp_offsets : NULL, or cp_count+1 byte offsets (scalar i, plus byte_len).
     *                Table entries are uint32_t; a table is only built for
     *                strings of at most UINT32_MAX bytes (see string.c). */
    size_t cp_count;
    uint32_t* cp_offsets;
    /* ---- VM v3 appended (sizeof 56 -> 72 on x64) ---- */
    uint64_t hash;        /* j_string_hash() cache; valid iff hash_valid */
    bool     hash_valid;
} JString;

#define J_STRING_CP_UNKNOWN ((size_t)-1)

/* Immutable fixed-length tuple (RN-B). Items follow the header in the same
 * allocation; the object is freed with a single free(). */
#if defined(_MSC_VER)
/* MSVC in C mode implements a C11 flexible array member as a zero-sized
 * array extension and warns C4200 at /W4; the layout is the frozen one. */
#pragma warning(push)
#pragma warning(disable: 4200)
#endif
typedef struct JTuple {
    JGcObject header;      /* must be the first member; kind == OBJ_TUPLE */
    size_t len;
    JValue items[];        /* C11 flexible array member */
} JTuple;
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

/* Insertion-ordered hash dictionary (RN-B). entries[0..len) are dense in
 * insertion order. index is an open-addressing bucket array of power-of-two
 * size; a slot holds an entries index or UINT32_MAX for an empty slot.
 *
 * VM v3 D1 (contract section 12.2): the bucket array is uint32_t instead of
 * size_t (halves the index footprint / cache pressure).  The bucket count is
 * capped at 2^31 entries (growth to 2^32 buckets would exceed UINT32_MAX and
 * calls j_rt_oom), so an entry index always fits uint32_t.  sizeof(JDict) is
 * unchanged on x64. */
typedef struct JDictEntry {
    JValue key;
    JValue value;
    uint64_t hash;         /* cached j_value_hash of key */
} JDictEntry;

#define J_INDEX_EMPTY UINT32_MAX   /* empty bucket sentinel (u32 index) */

typedef struct JDict {
    JGcObject header;      /* must be the first member; kind == OBJ_DICT */
    size_t len;            /* active entries */
    size_t cap;            /* entries capacity: 0 -> 4 -> x2 */
    JDictEntry* entries;   /* dense array in insertion order */
    uint32_t* index;       /* bucket array; J_INDEX_EMPTY = empty slot */
    size_t index_cap;      /* initial 4; always a power of two, <= 2^31 */
} JDict;

/* Insertion-ordered hash set (RN-B); same hashing / probing rules as JDict. */
typedef struct JSetEntry {
    JValue key;
    uint64_t hash;
} JSetEntry;

typedef struct JSet {
    JGcObject header;      /* must be the first member; kind == OBJ_SET */
    size_t len;
    size_t cap;            /* entries capacity: 0 -> 4 -> x2 */
    JSetEntry* entries;    /* dense array in insertion order */
    uint32_t* index;       /* bucket array; J_INDEX_EMPTY = empty slot */
    size_t index_cap;      /* initial 8; always a power of two, <= 2^31 */
} JSet;

/* ---- RN-C runtime objects ---- */

/* Immutable class metadata. The layout is frozen by the RN-C contract
 * (section 1.1): inherited fields precede own fields in the global index
 * space, so an instance described by a derived class is a prefix extension
 * of its base's layout. */
typedef struct JClass {
    JGcObject header;          /* must be first; kind == OBJ_CLASS */
    JString*  name;            /* GC-managed class name */
    struct JClass* base;       /* base class; NULL when there is none */
    size_t    field_count;     /* total fields = inherited + own */
    size_t    own_field_base;  /* == base != NULL ? base->field_count : 0 */
    size_t    own_field_count; /* number of own fields */
    JString** own_field_names; /* malloc buffer; index i maps to global
                                  index own_field_base + i */
    /* ---- RN-I-A appended (after own_field_names) ---- */
    JString** method_names;    /* own method table names (method_count) */
    JValue*   method_fns;      /* parallel method implementations */
    size_t    method_count;    /* number of own method table entries */
    JString** static_names;    /* own static field names */
    JValue*   static_values;   /* parallel static slots (initially JV_NULL) */
    size_t    static_count;    /* number of own static fields */
    JString** trait_names;     /* directly used trait names */
    size_t    trait_count;
    struct JClass** interfaces; /* directly implemented interface classes */
    size_t    interface_count;
    bool      is_abstract;     /* abstract class: NEW_OBJECT refused */
    bool      is_interface;    /* interface declaration: NEW_OBJECT refused */
    /* ---- VM v3 appended (sizeof 160 -> 176 on x64) ---- */
    uint32_t* method_index;     /* own-method open-addressing index; NULL if 0 methods */
    uint32_t  method_index_cap; /* power of two, >= 2*method_count, >= 2 */
} JClass;

/* ---- signal batch v1 (t4; docs/JADEER_SIGNAL_CONTRACT.md section 6) ----
 * Per-object signal connection storage.  The table is an internal, non-GC
 * allocation owned exclusively by its JObject: NULL until the first
 * successful connect, never registered as a root, and released exactly once
 * by the object's GC payload destructor (sweep or j_rt_free).
 *
 * entries[0..len) keep the order in which connections were made.  Each entry
 * pairs the GC-managed signal-name string (looked up by content with
 * j_string_equal, so separately interned constants for the same name hit the
 * same list) with the language-callable handler value.  The GC traces both
 * fields from OBJ_OBJECT, so a live owner keeps its handlers (and, through
 * them, bound receivers and closure captures) alive; an unreachable owner
 * takes the whole table and every handler edge with it. */
typedef struct JSignalEntry {
    JString* name;      /* signal-name string (JV_STRING, OBJ_STRING) */
    JValue   handler;   /* JV_BYTECODE_FN / OBJ_METHOD / OBJ_CLOSURE handle */
} JSignalEntry;

typedef struct JSignalTable {
    JSignalEntry* entries;  /* malloc buffer, entries[0..len) in connect order */
    size_t        len;      /* live entry count */
    size_t        cap;      /* 0 -> 4 -> x2 */
} JSignalTable;

/* Instance of a JClass (RN-C). fields is a malloc buffer of
 * class->field_count JValue slots, all JV_NULL at creation. */
typedef struct JObject {
    JGcObject header;   /* must be first; kind == OBJ_OBJECT */
    JClass*   class;    /* owning class; never NULL */
    JValue*   fields;   /* malloc buffer of class->field_count slots */
    /* ---- signal batch v1 appended (after fields; existing offsets stay) ----
     * Object-owned signal connection table; NULL until the first successful
     * connect.  Never a GC object and never a root by itself. */
    JSignalTable* signals;
} JObject;

/* Native function description (RN-C). */
typedef struct JFunction {
    JGcObject header;   /* must be first; kind == OBJ_FUNCTION */
    JString*  name;     /* GC-managed function name */
    size_t    arity;    /* fixed required argument count */
    bool      variadic; /* true: accepts argc >= arity */
    JNativeFn fn;       /* host callback; never NULL */
} JFunction;

/* Callable reference (RN-C): either a plain reference to a native function
 * (receiver.tag == JV_NULL) or a bound method carrying a receiver. */
typedef struct JCallable {
    JGcObject header;   /* must be first; kind == OBJ_CALLABLE */
    JFunction* fn;      /* referenced native function; never NULL */
    JValue     receiver;/* bound receiver; JV_NULL when unbound */
} JCallable;

/* Immutable exception object (RN-D). cls is always a non-NULL JClass;
 * message is NULL or a GC-managed JString; cause is JV_NULL or another
 * throwable handle. */
typedef struct JThrowable {
    JGcObject header;    /* must be first; kind == OBJ_THROWABLE */
    JClass*   cls;       /* exception class; never NULL */
    JString*  message;   /* NULL = no message */
    JValue    cause;     /* root cause; JV_NULL or throwable handle */
} JThrowable;

/* ---- VM-0 bytecode functions, modules and VM state (frozen layouts) ---- */

typedef struct JBytecodeFunction {
    JGcObject header;        /* must be first; kind == OBJ_BYTECODE_FN */
    JString*  name;          /* GC-managed function name */
    size_t    arity;         /* fixed parameter count */
    size_t    local_count;   /* total local slots >= arity; [0,arity) args */
    JValue*   constants;     /* malloc buffer, const_count JValue slots */
    size_t    const_count;
    uint32_t* code;          /* malloc buffer, code_len instruction units */
    size_t    code_len;
    uint32_t* line_table;    /* optional: code_len entries, NULL = none */
    bool      validated;     /* structural validation cache */
    uint8_t   frame_flags;   /* VM v3: J_FN_FF_* cached by the validator (offset 89) */
    JVmExEntry* ex_table;    /* RN-D: exception table (malloc buffer) */
    size_t    ex_count;      /* RN-D: number of entries */
    /* ---- RN-I-A appended (after ex_count) ---- */
    JValue    home;          /* owning module handle or JV_NULL */
    bool      variadic;      /* tail slot [arity-1] receives a packed JTuple */
    /* Internal one-time setter markers for the nullable handles above; they
     * live in the pre-existing tail padding so the frozen offsets and
     * sizeof(JBytecodeFunction) == 152 are unchanged. */
    bool      home_set;
    bool      super_set;
    JValue    super_target;  /* LOAD_SUPER lookup start class or JV_NULL */
} JBytecodeFunction;

#define J_FN_FF_SLOW        0x01u   /* ex_count>0 || variadic */
#define J_FN_FF_MAY_SUSPEND 0x02u   /* code contains JO_AWAIT / JO_YIELD */

typedef struct JModule {
    JGcObject header;         /* must be first; kind == OBJ_MODULE */
    JString*  name;           /* GC-managed module name */
    JValue*   functions;      /* malloc buffer, function_count bytecode handles */
    size_t    function_count;
    size_t    function_cap;   /* 0 -> 4 -> x2 */
    /* ---- RN-I-A appended (after function_cap) ---- */
    JValue*   globals;        /* global value slots (global_count) */
    JString** global_names;   /* parallel global names in registration order */
    size_t    global_count;
    size_t    global_cap;     /* 0 -> 4 -> x2 */
} JModule;

/* RN-I-A bound method (kind == OBJ_METHOD), carried as a JV_OBJECT handle.
 * fn is a JV_BYTECODE_FN or JV_FUNCTION table entry; receiver is never
 * JV_NULL. */
typedef struct JBoundMethod {
    JGcObject header;        /* must be first; kind == OBJ_METHOD */
    JValue    fn;            /* bound implementation */
    JValue    receiver;      /* bound receiver; never JV_NULL */
} JBoundMethod;

/* Closures batch 6: closure object (kind == OBJ_CLOSURE), carried as a
 * JV_OBJECT handle.  fn is the lambda's synthetic JV_BYTECODE_FN (home ==
 * module); captures is a JV_ARRAY of capture cells in capture order (each
 * cell is a single-element Array holding the variable's current value). */
typedef struct JClosure {
    JGcObject header;        /* must be first; kind == OBJ_CLOSURE */
    JValue    fn;            /* JV_BYTECODE_FN */
    JValue    captures;      /* JV_ARRAY of capture cells */
} JClosure;

/* Range type (t4, append-only kind == OBJ_RANGE, value tag JV_RANGE).  An
 * immutable value carrying three arbitrary-precision integers in normal form
 * (JV_INT immediate inside int64, canonical JV_BIGINT outside).  step is never
 * zero: the language-level Range(...) constructor raises ValueError before
 * range.new is called.  All three fields are GC-traced by gc.c. */
typedef struct JRange {
    JGcObject header;        /* must be first; kind == OBJ_RANGE */
    JValue    start;         /* int (normal form) */
    JValue    stop;          /* int (normal form) */
    JValue    step;          /* int (normal form), != 0 */
} JRange;

/* ---- RN-F suspending tasks: snapshot and resume context ---- */

typedef struct JVmFrame JVmFrame;

typedef enum JTaskResumeKind {
    JTRK_NONE   = 0,   /* yield-style resume / never suspended: no delivery */
    JTRK_RESULT = 1,   /* await target COMPLETED: push resume_value */
    JTRK_THROW  = 2,   /* await target FAILED-UNCAUGHT: dispatch resume_value */
    JTRK_ERROR  = 3    /* await target FAILED-internal / CANCELLED: vm_fail */
} JTaskResumeKind;

/* Exceptions v1 (errata E-05): one suspended finally activation, i.e. a
 * pending exception/return completion parked while its FINALLY handler body
 * runs.  Activations are kept on a stack so nested try statements inside a
 * finally body cannot overwrite an outer suspended completion.  Metadata and
 * values live in parallel arrays (JValue values stay a contiguous rooted
 * buffer).  kind: 0 = pending exception, 1 = pending return. */
typedef struct JVmActivation {
    size_t   frame;        /* owning frame index */
    uint32_t kind;         /* 0 = exception, 1 = return */
    size_t   handler;      /* FINALLY entry / fin_entry address; 0 = legacy */
    size_t   end_ip;       /* matching JO_END_FINALLY ip, SIZE_MAX if untagged */
    size_t   scan_frame;   /* saved dispatch cursor to resume after END_FINALLY */
    size_t   scan_entry;
    size_t   scan_ip;
} JVmActivation;

typedef struct JTaskSnapshot {
    JValue*   stack;        /* suspended value buffer (fn slots/locals/operands) */
    size_t    stack_len;    /* in-use slots at suspension time */
    size_t    stack_cap;    /* capacity of that buffer */
    JVmFrame* frames;       /* frame array (base/ip/ret_pending) */
    size_t    frame_len;
    size_t    frame_cap;
    JValue*   pending_ex;   /* frame-parallel suspended exceptions */
    JValue*   pending_ret;  /* frame-parallel suspended returns */
    size_t    scan_frame;   /* saved dispatch cursor (RN-D three cursors) */
    size_t    scan_entry;
    size_t    scan_ip;
    size_t    stack_root;   /* buffer-root handle for stack while suspended */
    size_t    ex_root;      /* buffer-root handle for pending_ex */
    size_t    ret_root;     /* buffer-root handle for pending_ret */
    JVmActivation* acts;    /* Exceptions v1: suspended finally activations */
    JValue*   act_values;   /* parallel activation values (buffer-rooted) */
    size_t    act_len;
    size_t    act_cap;
    size_t    act_root;     /* buffer-root handle for act_values */
} JTaskSnapshot;

/* async v1: task kind (contract section 4.4 / 5.1).  The kind is a plain
 * scalar; it is written explicitly by every creation entry point so GC node
 * reuse can never leak a stale value into a fresh task. */
typedef enum JTaskKind {
    JTASK_BYTECODE  = 0,   /* j_task_new: fn != NULL, driven through VM slices */
    JTASK_IMMEDIATE = 1,   /* yield_now helper: fn == NULL, argc == 0 */
    JTASK_TIMER     = 2    /* sleep timer task: fn == NULL, argc == 0 */
} JTaskKind;

/* Cooperative task object (RN-E), extended by RN-F and async v1. */
typedef struct JTask {
    JGcObject header;          /* must be first; kind == OBJ_TASK */
    JBytecodeFunction* fn;     /* entry function; never NULL */
    JValue*   args;            /* malloc copy of argc arguments (or NULL) */
    size_t    argc;            /* == fn->arity */
    JTaskState state;          /* current state */
    JValue    result;          /* COMPLETED value; otherwise JV_NULL */
    JValue    exception;       /* FAILED language exception; otherwise JV_NULL */
    JResult   error;           /* terminal error code */
    JTaskSnapshot* snap;       /* RN-F: suspension snapshot; NULL = none */
    JValue    wait_target;     /* RN-F: awaited target while WAITING */
    JValue*   waiters;         /* RN-F: FIFO of task handles awaiting us */
    size_t    waiter_len;      /* registered waiters */
    size_t    waiter_cap;      /* 0 -> 4 -> x2 */
    size_t    waiter_root;     /* buffer-root handle for waiters (0 = none) */
    JValue    resume_value;    /* RN-F: wake delivery value/throwable */
    JResult   resume_error;    /* RN-F: wake delivery internal error code */
    JTaskResumeKind resume_kind; /* RN-F: wake delivery shape */
    /* ---- async v1 (append-only; contract section 4.4) ----
     * Scalars only: not GC references.  Offsets 176 / 184 / 192 on x64. */
    JTaskKind kind;            /* @176: task kind; every factory writes it */
    /* compiler-inserted 4-byte padding @180 */
    uint64_t  timer_deadline;  /* @184: JTASK_TIMER virtual-ms deadline, else 0 */
    uint64_t  timer_seq;       /* @192: JTASK_TIMER creation ordinal, else 0 */
} JTask;

/* Per-runtime ready FIFO (RN-E). */
typedef struct JTaskQueue {
    JValue* items;   /* dense queue; items[0] is the head */
    size_t  len;
    size_t  cap;     /* 0 -> 4 -> x2 */
    size_t  root;    /* buffer-root handle for items (0 = not registered) */
} JTaskQueue;

/* ---- async v1 event-loop state (append-only; contract section 4.4) ----
 * calloc zero-init is the valid "loop never ran" state.  now_ms is the
 * virtual monotonic clock; it only advances when the ready FIFO is empty.
 * The three timer arrays are parallel and sorted by (deadline, seq)
 * ascending.  timer_items is an unconditional buffer root (lazily
 * registered; count always == timer_len). */
typedef struct JAsyncState {
    uint64_t  now_ms;            /* virtual monotonic clock in milliseconds */
    uint64_t  next_seq;          /* timer creation ordinal (strictly increasing) */
    JValue*   timer_items;       /* timer task handles; buffer-root base */
    uint64_t* timer_deadlines;   /* parallel array: deadline per entry */
    uint64_t* timer_seqs;        /* parallel array: creation seq per entry */
    size_t    timer_len;
    size_t    timer_cap;         /* 0 -> 4 -> x2 */
    size_t    timer_root;        /* buffer-root handle for timer_items (0=unregistered) */
    bool      loop_active;       /* inside j_async_run_main */
    uint64_t  steps_left;        /* whole-program instruction budget while active */
} JAsyncState;

struct JVmFrame {
    size_t base;   /* index of this frame's fn slot in vm.stack */
    size_t ip;     /* next instruction unit to execute */
    bool   ret_pending; /* a return suspended in a finally handler */
};

typedef struct JVm {
    JValue*   stack;           /* single value buffer: fn + locals + operands */
    size_t    stack_len;
    size_t    stack_cap;       /* 0 -> 64 -> x2; bounded by max_stack_slots */
    JVmFrame* frames;          /* 0 -> 8 -> x2; malloc buffer */
    size_t    frame_len;
    size_t    frame_cap;
    uint64_t  steps_left;      /* reset to the effective budget on each run */
    uint64_t  max_steps;       /* 0 = default 10,000,000; UINT64_MAX = unlimited */
    size_t    max_depth;       /* 0 = default 256; SIZE_MAX = unlimited */
    size_t    max_stack_slots; /* 0 = default 1<<20; SIZE_MAX = unlimited */
    bool      running;         /* nested entry guard */
    JVmErrorInfo last_error;   /* last run / validation diagnostics */
    size_t    stack_root;      /* active stack buffer-root handle (0 = none) */
    JValue*   pending_ex;      /* per-frame pending exception (JV_NULL = none) */
    JValue*   pending_ret;     /* per-frame suspended return value */
    size_t    ex_root;         /* pending_ex buffer-root handle (0 = none) */
    size_t    ret_root;        /* pending_ret buffer-root handle (0 = none) */
    size_t    scan_frame;      /* dispatch cursor: frame being scanned */
    size_t    scan_entry;      /* dispatch cursor: next table entry */
    size_t    scan_ip;         /* dispatch cursor: covered instruction unit */
    struct JTask* owner;       /* RN-F: task of the active slice (NULL for j_vm_run) */
    /* Exceptions v1 (errata E-05): append-only activation stack.  Existing
     * field offsets above are unchanged. */
    JVmActivation* acts;       /* suspended finally activation stack metadata */
    JValue*   act_values;      /* parallel activation values (buffer-rooted) */
    size_t    act_len;
    size_t    act_cap;
    size_t    act_root;        /* act_values buffer-root handle (0 = none) */
} JVm;

/* GC root bookkeeping shared between gc.c and the VM implementation.  The
 * JState definition lives here (instead of being private to gc.c) so that
 * VM-0 white-box tests and vm.c can observe the embedded JVm state. */
typedef struct JRootStack {
    JValue** items;
    size_t len;
    size_t cap;
} JRootStack;

typedef struct JRootBuffer {
    JValue** base;  /* address of a host buffer pointer variable */
    size_t count;   /* number of in-use slots to mark */
    bool used;      /* slot in the registry is active */
    /* RN-F conditional root: when non-NULL the buffer's values are marked
     * only while this owning GC object is itself marked.  NULL = a normal
     * unconditional buffer root.  Task snapshot/waiter roots use this so an
     * unreachable wait graph (including waiter/wait_target cycles) can be
     * reclaimed by sweep. */
    JGcObject* owner;
} JRootBuffer;

/* VM v3 name interning table (intern.c).  slots[0..cap) is an open-addressing
 * set of canonical JString pointers; every element is a GC root. */
typedef struct JInternTable {
    JString** slots;
    size_t cap;
    size_t len;
} JInternTable;

/* ---- RN-G: per-JState stdout/stderr sink registry (frozen layout) ----
 * The contract freezes the four sink fields at byte offsets 0/8/16/24 and
 * sizeof(JPlatform) == 40 on x64. Four pointer-sized members only occupy 32
 * bytes, so a trailing reserved pointer slot keeps the frozen total size
 * while leaving the four named fields at their frozen offsets. */
typedef struct JPlatform {
    JIoSinkFn stdout_fn;   /* @0  : NULL = default real stdout */
    void*     stdout_ctx;  /* @8  */
    JIoSinkFn stderr_fn;   /* @16 : NULL = default real stderr */
    void*     stderr_ctx;  /* @24 */
    void*     reserved;    /* @32 : reserved; keeps x64 sizeof == 40 */
} JPlatform;

/* ---- RN-J: per-JState host builtin registry (internal layout) ----
 * Zero-initialization by calloc is the valid "never configured" state.
 * slots[0..J_HOST_BUILTIN_COUNT-1] hold the lazily created JV_FUNCTION
 * bindings of the core builtin table in the final Appendix A id order
 * (J_HOST_BUILTIN_COUNT == 152):
 *   rows  1..38  the frozen RN-J rows plus the appended builtins of the
 *                earlier batches (raw-byte FS 15..16, string/format 17..22,
 *                UTF-8-bytes/float-bits 23..24, byte-sequence 25..26,
 *                batch-1 conv/num/print/assert 27..35, Exceptions v1 36..38);
 *   rows 39..44  std.fs / std.env: fs.is_file, fs.mkdir, fs.remove,
 *                fs.rename, proc.env_has, proc.env_or;
 *   rows 45..63  t5 String methods: str.split .. str.join;
 *   rows 64..70  t4 Range builtins: range.new/start/stop/step/size/
 *                is_empty/has;
 *   rows 71..89  t7 Array/Dictionary methods: arr.size .. arr.duplicate,
 *                dict.size .. dict.duplicate;
 *   rows 90..96  t6 std.io: io.write_line, io.write_err_line, io.write_bytes,
 *                io.write_err_bytes, io.read_line, io.read_all,
 *                io.read_all_bytes.
 *   rows 97..100 signal batch v1 (append-only): signal.connect,
 *                signal.disconnect, signal.is_connected, signal.snapshot.
 *   rows 101..112 Runtime Foundations std.json (append-only): json.parse,
 *                json.is_valid, json.stringify, json.stringify_pretty,
 *                json.kind, json.is_null, json.as_bool, json.as_int,
 *                json.as_float, json.as_string, json.as_array,
 *                json.as_object.
 *   rows 113..114 Runtime Foundations std.process (append-only):
 *                proc.run, proc.run_bytes.
 *   rows 115..123 Runtime Foundations std.path (append-only): path.join,
 *                path.normalize, path.basename, path.dirname,
 *                path.extname, path.stem, path.is_absolute,
 *                path.relative, path.separator.
 *   rows 124..129 Runtime Foundations std.fs extensions (append-only):
 *                fs.temp_dir, fs.temp_file, fs.temp_directory, fs.walk,
 *                fs.copy_file, fs.copy_tree.
 *   rows 130..139 Runtime Foundations std.log (append-only):
 *                log.default_logger, log.create, log.set_level, log.log,
 *                log.trace, log.debug, log.info, log.warn, log.error,
 *                log.close.
 *   rows 140..148 Runtime Foundations std.random (append-only):
 *                random.seed, random.randomize, random.next_u64,
 *                random.next_int, random.next_range, random.next_float,
 *                random.next_bool, random.choice, random.shuffle.
 *   rows 149..152 async v1 (append-only): async.new_task, async.try_start,
 *                async.sleep, async.yield_now.
 * The slots after the builtins hold the lazily created Host class handles.
 * slots is rooted through the buffer-root registry (base == &slots). */
#define J_HOST_BUILTIN_COUNT 152u
#define J_HOST_CLASS_COUNT 9u
#define J_HOST_REGISTRY_SLOTS (J_HOST_BUILTIN_COUNT + J_HOST_CLASS_COUNT)

/* t5 (contract section 2.5 / 5): output-size cap for the amplifying String
 * methods repeat / join / replace (16 MiB, aligned with
 * J_BC_MAX_STRING_BYTES / J_FS_MAX_FILE_BYTES).  Exceeding it maps to
 * JR_ERR_RANGE -> HostRange without producing a partial result. */
#ifndef J_STD_STRING_MAX_BYTES
#define J_STD_STRING_MAX_BYTES ((size_t)1 << 24)
#endif

typedef struct JHostRegistry {
    bool    configured;                     /* j_host_builtins_set ran */
    bool    core;                           /* J_HOST_SET_CORE installed */
    JValue* slots;                          /* == inline_slots once configured */
    JValue  inline_slots[J_HOST_REGISTRY_SLOTS]; /* bindings then Host classes */
    size_t  slots_root;                     /* buffer-root handle (0 = none) */
} JHostRegistry;

struct JState {
    JGcObject* object;      /* head of the GC object list */
    size_t object_count;
    bool gc_stress;
    JRootStack roots;
    JVm vm;                 /* VM-0 state; calloc zero-init is a valid start */
    JRootBuffer* buffers;   /* buffer-root registry */
    size_t buffer_len;
    size_t buffer_cap;
    JTaskQueue tasks;       /* RN-E: the single cooperative ready FIFO */
    JPlatform platform;     /* RN-G: per-state stdout/stderr sinks (zero-init = default) */
    JHostRegistry builtins; /* RN-J: host builtin registry (zero-init = unconfigured) */
    /* ---- JADEER_AUTO_GC_CONTRACT v1: automatic GC state.  Append-only:
     * every existing field offset above is frozen (section 10.1). ---- */
    bool     gc_auto;       /* automatic policy enabled (GC-B-1, default true) */
    bool     gc_active;     /* inside gc_collect_internal (GC-F-3 guard) */
    bool     gc_debug_stats;/* JADEER_GC_DEBUG=1|stats (GC-C-1) */
    uint8_t  gc_epoch;      /* current mark epoch, 1..255 (R-MARK-1) */
    size_t   gc_min_objects;          /* object threshold floor (T_min) */
    size_t   gc_min_bytes;            /* byte threshold floor (B_min) */
    size_t   gc_threshold_objects;    /* current automatic trigger (objects) */
    size_t   gc_threshold_bytes;      /* current automatic trigger (bytes) */
    size_t   gc_since_objects;        /* allocations since the last collection */
    size_t   gc_since_bytes;          /* accounted bytes since the last collection */
    JGcStats gc_stats;                /* statistics block (GC-C-2.3) */
    JValue*  gc_work;       /* marking work stack (R-MARK-2), reused */
    size_t   gc_work_len;
    size_t   gc_work_cap;
    /* Swept-node free lists, one per fixed-size kind (R-PERF-1).  Tuple
     * nodes are variable-length and always returned to the allocator. */
    JGcObject* gc_free[J_GC_KIND_MAX];
    size_t     gc_free_count[J_GC_KIND_MAX];
    /* Global parked-node budget (t8 errata for GC-P-7): the free lists
     * keep at most gc_reuse_budget nodes in total across all kinds;
     * excess swept nodes go straight back to the allocator.  The budget
     * is recomputed as clamp(threshold_objects + slack, 0, hard max)
     * whenever the thresholds change, so a steady-state inter-collection
     * allocation burst (== the object threshold) is served entirely from
     * parked nodes, and worst-case parked memory stays bounded
     * (400,000 nodes x ~56 B avg ~= 22 MB) no matter how many kinds
     * churn.  gc_free_total is the current parked count. */
    size_t     gc_free_total;
    size_t     gc_reuse_budget;
    /* ---- Runtime Foundations std.log / std.random state (append-only;
     * calloc zero-init is the valid "not yet used" start).
     * rtf_log: lazily allocated logger table owned by rtf_log.c (NULL until
     * the first log.* call; released by rtf_log_state_release from
     * j_rt_free).  rtf_rng_state + rtf_rng_seeded: the single per-JState
     * xoshiro256** generator used by std.random (seeded = false initially;
     * the first draw seeds from OS entropy unless seed()/randomize() ran). */
    struct RtfLogState* rtf_log;
    uint64_t rtf_rng_state[4];
    uint8_t  rtf_rng_seeded;
    /* ---- VM v3 profiling (Phase 0; append-only, calloc zero-init) ----
     * vm_profile holds the always-compiled counters (contract section 13.2);
     * vm_profile_enabled switches the one-line stderr report printed by
     * j_rt_free (JADEER_VM_PROFILE or jadeer-vm --profile). */
    JVmProfileStats vm_profile;
    bool     vm_profile_enabled;
    /* ---- VM v3 call-centric (append-only) ---- */
    JInternTable intern;
    bool     intern_disabled;   /* JADEER_INTERN=0 debug switch */
    /* ---- async v1 event loop (append-only, contract section 4.4) ---- */
    JAsyncState async;
    /* ---- generic native extension registry (JExt ABI v1; append-only) ----
     * ext is NULL until the host explicitly discovers/loads extensions
     * (jadeer-vm does so after j_host_builtins_set(CORE)); a host that never
     * asks keeps a completely empty registry.  native_ctx is the JFunction*
     * of the innermost native callback (saved/restored around each call);
     * the generic extension thunk resolves its registry entry from that
     * function's canonical name. */
    struct JExtRegistry* ext;
    void* native_ctx;
};

/* Saturating add for profiling counters (INV-15: monotonic uint64_t).
 * Kept inline and branch-predictable so the always-on counters stay cheap. */
static inline void jprof_add_u64(uint64_t* slot, uint64_t amount) {
    if (UINT64_MAX - *slot < amount) {
        *slot = UINT64_MAX;
    } else {
        *slot += amount;
    }
}

#define JPROF_INC(s, field) jprof_add_u64(&(s)->vm_profile.field, 1u)

/* Print the one-line "VM-PROFILE ..." report to stderr (vm.c). */
void j_vm_profile_report(const JState* s);

/* ---- VM v3 call-centric internal helpers (intern.c / string.c / lang_ops.c) ---- */

/* Cached FNV-1a 64 over (u64 LE byte_len) ++ bytes, exactly the RN-B
 * JV_STRING formula.  Never allocates and never triggers GC. */
uint64_t j_string_hash(JState* s, JValue v);

/* Return the canonical JString with the same content as str, inserting str
 * if absent.  Caller must keep str rooted.  Only the table itself is
 * allocated (no GC object); a no-op returning str when interning is disabled. */
JString* j_intern_string(JState* s, JString* str);

/* Release the intern table (j_rt_free). */
void j_intern_release(JState* s);

/* A resolved own-method slot (VM v3 CALL_METHOD protocol). */
typedef struct JMethodSlot {
    JClass* owner;      /* class whose own method table matched */
    size_t  own_index;  /* index into owner->method_names / method_fns */
    JValue  fn;         /* owner->method_fns[own_index] */
} JMethodSlot;

/* Resolve name along start's base chain using the hashed method tables.
 * Never allocates and never triggers GC. */
bool j_class_resolve_method(JState* s, JClass* start, JString* name,
                            JMethodSlot* out);

/* Allocate an object, link it at the head of s->object, and increment
 * s->object_count. Implemented in gc.c. */
JGcObject* gc_alloc_object(JState* s, JObjKind kind, size_t size);

/* Internal: account persistent payload bytes allocated outside
 * gc_alloc_object (contract section 4.3).  Never triggers a collection by
 * itself; the automatic policy is evaluated at the next allocation safe
 * point.  s == NULL aborts; bytes == 0 is a no-op. Implemented in gc.c. */
void j_gc_account(JState* s, size_t bytes);

/* Report an out-of-memory condition on stderr and abort. Implemented in gc.c. */
void j_rt_oom(void);

/* ---- RN-F internal entry points shared between vm.c and task.c ---- */

/* Append a task handle to the ready FIFO tail (task.c). */
void task_enqueue_ready(JState* s, JValue task);

/* Append a waiter task handle to a target task's waiter FIFO (task.c). */
void task_waiter_append(JState* s, JValue target, JValue waiter);

/* Execute one slice of a dequeued RUNNING task: first slice or snapshot
 * resume. Only task.c calls this. Implemented in vm.c. */
JResult j_vm_task_slice(JState* s, JValue task, JValue* out);

/* ---- async v1 event-loop helpers (task.c; contract section 4.4) ---- */

/* Create a PENDING JTASK_IMMEDIATE helper task (yield_now).  Never starts. */
JResult j_async_task_new_immediate(JState* s, JValue* out);

/* Create a JTASK_TIMER task in state JT_TIMED, armed for now_ms + delay_ms
 * (saturating) with the next timer creation ordinal, inserted in the timer
 * queue at its (deadline, seq) position.  Never starts. */
JResult j_async_task_new_timer(JState* s, uint64_t delay_ms, JValue* out);

/* Move every TIMED timer whose deadline <= now_ms to READY at the tail of
 * the ready FIFO, in (deadline, seq) order.  Zero VM steps. */
void j_async_promote_timers(JState* s);

/* True when the timer queue currently holds at least one entry. */
bool j_async_has_timers(const JState* s);

/* Remove t's entry from the timer queue (j_task_cancel of a TIMED task). */
void j_async_remove_timer(JState* s, JTask* t);

/* ---- RN-I-A internal helpers shared between vm.c and lang_ops.c ---- */

/* Allocate a fresh OBJ_METHOD bound-method object (both inputs stay rooted
 * through the caller's stack; this helper does not allocate anything else). */
JValue j_lang_bound_method_new(JState* s, JValue fn, JValue receiver);

/* Deep structural (language) value equality used by JO_VALUE_EQ and
 * JO_SEQ_CONTAINS. Follows oracle value_equal: BIGINT/FLOAT cross-tag pairs
 * compare by numeric value (bigint promoted to binary64), including inside
 * containers. JDict/JSet key lookup stays on the tag-sensitive RN-B
 * j_value_equal/j_value_hash channel (oracle key_eq). depth starts at 0; *out
 * is written only on JR_OK (JR_ERR_RANGE when the recursion exceeds
 * J_VALUE_EQ_MAX_DEPTH). Pure read-only recursion. */
JResult j_lang_value_eq(JState* s, JValue a, JValue b, size_t depth,
                        bool* out);

/* Lazily built table of scalar byte offsets for a JString (perf cache used by
 * the host str.at builtin): returns cp_count+1 entries, offsets[i] is the byte
 * offset of scalar i and offsets[cp_count] == byte_len. *out_count receives
 * cp_count when non-NULL. The table lives in the (immutable) JString until the
 * string is freed. Implemented in string.c. */
const uint32_t* j_string_scalar_offsets(JState* s, JValue v, size_t* out_count);

/* ---- SI shared helpers: JV_INT immediate + BigInt promotion ----
 * Implemented in bigint.c.  All helpers are allocation-free unless the
 * result itself must be a BigInt object (contract rule R1/R2: operands
 * are never GC-boxed; only a result outside int64 allocates). */

/* |v| as a uint64 without any signed-overflow UB (INT64_MIN -> 2^63). */
uint64_t j_int_i64_magnitude(int64_t v);

/* Rebuild the two's-complement int64 of a magnitude that the caller has
 * proven to fit (INT64_MIN included, via the -(mag-1)-1 discipline). */
int64_t j_int_i64_from_magnitude(int32_t sign, uint64_t mag);

/* True iff the sign/magnitude pair lies in [INT64_MIN, INT64_MAX]:
 * sign 0 -> mag <= INT64_MAX, sign 1 -> mag <= 2^63. */
bool j_int_magnitude_fits_i64(int32_t sign, uint64_t mag);

/* Normal-form value of the integer with the given canonical magnitude
 * (little-endian base-2^32 limbs): fits int64 -> JV_INT immediate,
 * otherwise a canonical JV_BIGINT object (allocation only then).  High
 * zero limbs are stripped and a zero magnitude normalizes to sign 0.
 * This is the single construction point for every runtime-produced int
 * result (loader, arithmetic slow paths, host builtins). */
JValue j_int_from_magnitude(JState* s, int32_t sign, const uint32_t* mag,
                            size_t n);

/* ---- t4: Range helpers (implemented in lang_ops.c) ----
 * All helpers take/return JValue handles; a Range's three components are
 * always canonical ints (JV_INT inside i64, canonical JV_BIGINT outside),
 * so the int operands/results below stay in normal form and never box a
 * small immediate. */

/* Allocate one OBJ_RANGE.  start/stop/step must be language ints (either
 * representation) and step must be non-zero (the language constructor raises
 * the catchable ValueError before calling range.new).  The inputs are rooted
 * across the allocation, so callers may pass freshly computed temporaries. */
JValue j_range_new(JState* s, JValue start, JValue stop, JValue step);

/* Exact length of a Range as a normal-form int (JV_INT in i64 range, else a
 * canonical JV_BIGINT).  Uses arbitrary-precision floor division; never
 * wraps.  `range` must be a JV_RANGE (programming error otherwise: abort). */
JValue j_range_len(JState* s, JValue range);

/* True iff value is a member of the sequence (value must be a language int;
 * otherwise false is returned - the host builtin validates the tag first). */
bool j_range_contains(JState* s, JValue range, JValue value);

/* r[i] = start + i*step with arbitrary-precision i.  Frozen error order:
 * non-int index -> JR_ERR_BAD_TAG; i < 0 -> JR_ERR_BAD_VALUE;
 * i >= len(r) -> JR_ERR_RANGE.  On success *out receives the normal-form
 * int result (only written on JR_OK). */
JResult j_range_index(JState* s, JValue range, JValue idx, JValue* out);

/* ---- t7: Array / Dictionary method helpers ----
 * Append-only internal API used by the arr.* / dict.* host builtins
 * (contract section 10).  The public API and the JArray/JDict layouts are
 * unchanged.  Languages ints are accepted in either representation through
 * the t1 helpers (never by testing for JV_BIGINT directly). */

/* Insert value before index position.  Legal 0 <= position <= len;
 * non-int -> JR_ERR_BAD_TAG, outside int64 or out of [0,len] -> JR_ERR_RANGE
 * with the array unchanged.  On success len grows by one (in place). */
JResult j_array_insert(JState* s, JValue array, JValue position, JValue value);

/* Erase the first language-equal (j_lang_value_eq) element in place.  A
 * missing value is a no-op.  *removed (when non-NULL) reports actual
 * removal; an equality depth error is propagated before any change. */
JResult j_array_erase(JState* s, JValue array, JValue value, bool* removed);

/* Remove and return the element at position (legal 0 <= position < len);
 * invalid positions -> JR_ERR_RANGE and the array is unchanged.  *out is
 * written only on JR_OK. */
JResult j_array_pop_at(JState* s, JValue array, JValue position, JValue* out);

/* First language-equal index as a normal-form int, or -1. */
JResult j_array_find(JState* s, JValue array, JValue value, JValue* out);

/* Fresh shallow array of a[clamp(begin,0,len) .. clamp(end,0,len)); empty
 * when the clamped begin >= end.  The source array is unchanged. */
JResult j_array_slice(JState* s, JValue array, JValue begin, JValue end,
                      JValue* out);

/* Reverse the elements in place. */
JResult j_array_reverse(JState* s, JValue array);

/* In-place ascending sort.  The element family is taken from the first
 * element (all int-family, all float, all String or all bool); an empty
 * array is a no-op, anything else (mixed families, non-sortable elements)
 * is JR_ERR_BAD_TAG with the array unchanged.  Not stable. */
JResult j_array_sort(JState* s, JValue array);

/* In-place merge of other into dict in other's insertion order.  Missing
 * keys are appended, existing keys are overwritten only when overwrite; an
 * existing key keeps its position.  other == dict is safe.  A key that is
 * not hashable at runtime yields JR_ERR_UNHASHABLE. */
JResult j_dict_merge(JState* s, JValue dict, JValue other, bool overwrite);

/* Fresh shallow Dictionary copy (same keys/values references, same
 * insertion order).  `dict` must be a JV_DICT (abort otherwise, like the
 * other complete JDict helpers). */
JValue j_dict_clone(JState* s, JValue dict);

/* ---- signal batch v1 (t4): object-owned connection tables ----
 * Implemented in signal.c.  All four operations validate their operands
 * defensively and never abort on bad handles:
 *   obj must be a JV_OBJECT handle of kind OBJ_OBJECT,
 *   name must be a JV_STRING handle of kind OBJ_STRING,
 *   handler must be one of the three language callable representations
 *   (JV_BYTECODE_FN, OBJ_METHOD, OBJ_CLOSURE) - the same predicate as
 *   JO_IS_CALLABLE.
 * A bad obj/name yields JR_ERR_BAD_TAG; a non-callable handler yields
 * JR_ERR_BAD_ARG with no side effect; the host bridge maps non-OK codes to
 * its existing defensive error channel.  Names compare by content
 * (j_string_equal).  Equality of handlers is the closures-contract identity
 * equality (j_lang_value_eq): bytecode function identity, bound-method
 * (fn, receiver identity), closure identity, never equal across kinds. */

/* Append (name, handler) at the tail of obj's connection list. */
JResult j_signal_connect(JState* s, JValue obj, JValue name, JValue handler);

/* Remove the first entry (in connect order) whose name matches by content
 * and whose handler equals `handler`; no match is a silent JR_OK no-op. */
JResult j_signal_disconnect(JState* s, JValue obj, JValue name,
                            JValue handler);

/* *out = JV_BOOL whether any entry matches (name content, handler equality).
 * *out is written only on JR_OK. */
JResult j_signal_is_connected(JState* s, JValue obj, JValue name,
                              JValue handler, JValue* out);

/* *out = a fresh JV_ARRAY holding the matching handlers in connect order
 * (a snapshot copy; empty when no entry matches).  Allocates one GC Array
 * and roots it while it is filled, so the allocation is stress-GC safe.
 * *out is written only on JR_OK. */
JResult j_signal_snapshot(JState* s, JValue obj, JValue name, JValue* out);

/* Release obj's connection table and its entry buffer (exactly once; safe on
 * a NULL table).  Called only from the GC payload destructor (sweep and
 * j_rt_free); never touches any GC object. */
void j_signal_table_destroy(JObject* obj);

/* ---- generic native extension registry internal hooks (extension.c) ----
 * j_ext_claim_missing is called by the .jbc loader phase 1 for a canonical
 * name that is in neither the core host table nor a loaded extension:
 * returns true when the name must be classified as
 * JR_ERR_MISSING_EXTENSION (declared by an unavailable manifest, or a
 * "std.*"-shaped canonical name nobody declares) and records the
 * diagnostics; false keeps the frozen JR_ERR_MISSING_BUILTIN result.
 * j_ext_state_release runs at j_rt_free: shutdown() once per initialised
 * extension, then frees the registry. */
bool j_ext_claim_missing(JState* s, const char* name, size_t len);
void j_ext_state_release(JState* s);

#endif /* JADEER_RUNTIME_INTERNAL_H */
