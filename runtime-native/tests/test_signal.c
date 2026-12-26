/* t4 signal runtime tests (docs/JADEER_SIGNAL_CONTRACT.md sections 5, 6, 8.3).
 *
 * Covers, at the runtime layer:
 *   - ABI anchors: host builtin counts 148 / class count 9 / registry 157,
 *     J_HOST_CAP_SIGNAL == 1u<<8, rows 97..100 (id/name/arity/variadic/caps),
 *     unchanged earlier rows, NONE registry misses, wrong-arity channel.
 *   - Per-object / per-name connection lists: append order, duplicate
 *     connects, content-equal name strings, first-match disconnect only,
 *     no-match no-op, is_connected any-match, fresh snapshot Array copies,
 *     instance isolation, mutating a snapshot does not touch the table.
 *   - Handler kinds and equality: bytecode function identity, bound method
 *     (fn, receiver identity), closure object identity, cross-kind never
 *     equal (closures-contract section 2.4).
 *   - Defensive errors: bad receiver / name tags (JR_ERR_BAD_TAG), non
 *     language-callable handlers (HostBadArg through the existing bridge,
 *     JR_ERR_THROWN + throwable, no side effects), wrong argument count.
 *   - GC liveness and collection: a table does not keep its owner alive;
 *     a bound handler keeps its receiver alive through the table and
 *     disconnect releases it; object -> table -> closure -> cell -> object
 *     cycles (and object -> table -> bound method -> owner cycles) are
 *     reclaimed exactly; free-list reuse leaves a fresh object with NULL
 *     signal storage; j_rt_free releases live tables.
 *   - Stress GC: connect/disconnect/snapshot/is_connected under
 *     j_gc_set_stress(true) with allocate-on-every-step helpers; the
 *     snapshot Array is the only root for handlers already disconnected from
 *     the table and must survive; closure capture cells and bound-method
 *     receivers stay valid; a bytecode driver mirrors the emitter's
 *     snapshot loop (snapshot -> loop -> CALL -> POP) to exercise the same
 *     GC safe points through real VM frames.
 */
#include "closure_test_helpers.h"
#include "host_builtins.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- compile-time anchors (append-only signal batch v1) ---- */

_Static_assert(J_HOST_BUILTIN_COUNT == 148u,
               "100 frozen rows + 4 signal rows + 12 json rows + 2 std.process"
               " rows + 9 std.path rows + 6 std.fs rows + 10 std.log rows"
               " + 9 std.random rows");
_Static_assert(J_HOST_CLASS_COUNT == 9u, "Host class count unchanged");
_Static_assert(J_HOST_REGISTRY_SLOTS == 157u, "148 builtins + 9 classes");
_Static_assert(J_HOST_ABI_VERSION == 1u, "host ABI version unchanged");
_Static_assert(J_HOST_CAP_SIGNAL == (1u << 8), "J_HOST_CAP_SIGNAL bit");
_Static_assert(J_HOST_CAP_BYTES == (1u << 7), "earlier cap bit unchanged");
_Static_assert(J_BC_FORMAT_VERSION == 1u && J_BC_FORMAT_VERSION_2 == 2u,
               ".jbc accepted versions unchanged");
_Static_assert(J_GC_KIND_MAX == 18 && OBJ_RANGE == 17,
               "no new JObjKind (max stays OBJ_RANGE=17, J_GC_KIND_MAX=18)");
_Static_assert(JV_RANGE == 15, "no new JTag (max stays JV_RANGE=15)");
_Static_assert(JO_BIND_METHOD == 0x4E, "no new opcode (last stays 0x4E)");
_Static_assert(offsetof(JObject, signals) == sizeof(JGcObject) + 2 * sizeof(void*),
               "JObject.signals is appended after the frozen fields");
_Static_assert(offsetof(JObject, class) == sizeof(JGcObject) &&
                   offsetof(JObject, fields) == sizeof(JGcObject) + sizeof(void*),
               "existing JObject field offsets unchanged");

/* ---- rooted keeper for values that must survive stress collections ---- */

static JValue g_keep[8192];
static size_t g_keep_n = 0;

static JValue keep(JState* s, JValue v) {
    CHECK(g_keep_n < sizeof(g_keep) / sizeof(g_keep[0]));
    g_keep[g_keep_n] = v;
    j_root_push(s, &g_keep[g_keep_n]);
    g_keep_n++;
    return v;
}

/* ---- small helpers ---- */

static JState* signal_state(bool auto_on) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_CORE);
    j_gc_set_auto(s, auto_on);
    return s;
}

static JValue host_fn(JState* s, const char* name) {
    JValue h = j_host_builtin(s, name, strlen(name));
    CHECK(h.tag == JV_FUNCTION);
    return h;
}

typedef struct SigFns {
    JValue connect;
    JValue disconnect;
    JValue is_connected;
    JValue snapshot;
} SigFns;

static SigFns sig_fns(JState* s) {
    SigFns f;
    f.connect = host_fn(s, "signal.connect");
    f.disconnect = host_fn(s, "signal.disconnect");
    f.is_connected = host_fn(s, "signal.is_connected");
    f.snapshot = host_fn(s, "signal.snapshot");
    CHECK(j_function_arity(s, f.connect) == 3u);
    CHECK(j_function_arity(s, f.disconnect) == 3u);
    CHECK(j_function_arity(s, f.is_connected) == 3u);
    CHECK(j_function_arity(s, f.snapshot) == 2u);
    return f;
}

static JResult sig3_call(JState* s, JValue fn, JValue a, JValue b, JValue c,
                         JValue* out) {
    JValue args[3];
    args[0] = a;
    args[1] = b;
    args[2] = c;
    *out = j_value_int(0);
    return j_function_call(s, fn, args, 3u, out);
}

static JResult sig2_call(JState* s, JValue fn, JValue a, JValue b,
                         JValue* out) {
    JValue args[2];
    args[0] = a;
    args[1] = b;
    *out = j_value_int(0);
    return j_function_call(s, fn, args, 2u, out);
}

static bool connected(JState* s, JValue is_conn_fn, JValue obj, JValue name,
                      JValue handler) {
    JValue out;
    CHECK(sig3_call(s, is_conn_fn, obj, name, handler, &out) == JR_OK);
    CHECK(out.tag == JV_BOOL);
    return out.as.b;
}

static JValue mk_signal_class(JState* s, const char* name) {
    JValue nm = cstr(s, name);
    return j_class_new(s, nm, j_value_null(), NULL, 0);
}

/* A valid bytecode function value used as a handler handle (never called in
 * the identity tests): arity `arity`, returns null. */
static JValue mk_noop(JState* s, const char* name, size_t arity) {
    uint32_t code[2];
    code[0] = cu(JO_LOAD_NULL, 0);
    code[1] = cu(JO_RET, 0);
    return cfn(s, name, arity, arity, NULL, 0, code, 2);
}

/* Closure body (arity 0, one capture cell at local 0): return cell[0]. */
static JValue mk_capture_read(JState* s) {
    JValue k[1];
    uint32_t code[4];
    k[0] = j_value_int(0);
    code[0] = cu(JO_LOAD_LOCAL, 0);
    code[1] = cu(JO_LOAD_CONST, 0);
    code[2] = cu(JO_ARRAY_GET, 0);
    code[3] = cu(JO_RET, 0);
    return cfn(s, "signal$capture-read", 0, 1, k, 1, code, 4);
}

/* Bound-method target: the receiver is local 0, the argument is local 1;
 * return the argument.  Used as a bound handler (arity-1 bytecode fn). */
static JValue mk_arg_return(JState* s) {
    uint32_t code[2];
    code[0] = cu(JO_LOAD_LOCAL, 1);
    code[1] = cu(JO_RET, 0);
    return cfn(s, "signal$method", 1, 1, NULL, 0, code, 2);
}

/* Handler (arity 1, no captures) that allocates an Array on every call:
 * NEW_ARRAY; LOAD_CONST 0; ARRAY_PUSH; LOAD_NULL; RET.  The allocation is a
 * GC safe point (full collection under stress) inside a handler frame. */
static JValue mk_alloc_handler(JState* s) {
    JValue k[1];
    uint32_t code[5];
    k[0] = j_value_int(4);
    code[0] = cu(JO_NEW_ARRAY, 0);
    code[1] = cu(JO_LOAD_CONST, 0);
    code[2] = cu(JO_ARRAY_PUSH, 0);
    code[3] = cu(JO_LOAD_NULL, 0);
    code[4] = cu(JO_RET, 0);
    return cfn(s, "signal$alloc-handler", 1, 1, k, 1, code, 5);
}

/* Closure body (arity 1, local 1 = captured cell): allocate an Array (GC safe
 * point), then cell[0] = cell[0] + 1; return null.  constant 0 = index 0,
 * constant 1 = the integer one. */
static JValue mk_count_handler_fn(JState* s) {
    JValue k[2];
    uint32_t code[12];
    size_t n = 0;
    k[0] = j_value_int(0);
    k[1] = j_value_int(1);
    code[n++] = cu(JO_NEW_ARRAY, 0);
    code[n++] = cu(JO_POP, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 1);
    code[n++] = cu(JO_LOAD_CONST, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 1);
    code[n++] = cu(JO_LOAD_CONST, 0);
    code[n++] = cu(JO_ARRAY_GET, 0);
    code[n++] = cu(JO_LOAD_CONST, 1);
    code[n++] = cu(JO_ADD, 0);
    code[n++] = cu(JO_ARRAY_SET, 0);
    code[n++] = cu(JO_LOAD_NULL, 0);
    code[n++] = cu(JO_RET, 0);
    return cfn(s, "signal$count-handler", 1, 2, k, 2, code, n);
}

/* Bytecode driver mirroring the emitter's emit template closely enough to
 * hit the same GC safe points through real VM frames:
 *
 *   snap = signal.snapshot(obj, name)
 *   len  = LEN(snap); i = 0
 *   while i < len: h = snap[i]; signal.disconnect(obj, name, h);
 *                  NEW_ARRAY; POP; i = i + 1
 *   i = 0
 *   while i < len: h = snap[i]; CALL 1(h, 7); POP;
 *                  NEW_ARRAY; POP; i = i + 1
 *   LOAD_NULL; RET
 *
 * The first loop removes every table entry while the snapshot Array is the
 * only remaining reference to the not-yet-fetched handlers; the second loop
 * calls each snapshotted handler.  Both loops allocate (stress GC) on every
 * iteration.  Constants:
 *   0 snapshot builtin, 1 obj, 2 name string, 3 disconnect builtin,
 *   4 int argument (7), 5 int one, 6 int zero.  Locals: snap(0), len(1),
 *   i(2), h(3). */
static JValue mk_emit_driver(JState* s, JValue snapshot_fn, JValue obj,
                             JValue name, JValue disconnect_fn) {
    JValue k[7];
    uint32_t code[80];
    size_t n = 0;
    size_t loop_a, seg_b, loop_b, end_a, end_b, j_end_a, j_back_a, j_end_b,
        j_back_b;
    JValue driver;

    k[0] = snapshot_fn;
    k[1] = obj;
    k[2] = name;
    k[3] = disconnect_fn;
    k[4] = j_value_int(7);
    k[5] = j_value_int(1);
    k[6] = j_value_int(0);

    code[n++] = cu(JO_LOAD_CONST, 0);
    code[n++] = cu(JO_LOAD_CONST, 1);
    code[n++] = cu(JO_LOAD_CONST, 2);
    code[n++] = cu(JO_CALL, 2);
    code[n++] = cu(JO_STORE_LOCAL, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 0);
    code[n++] = cu(JO_LEN, 0);
    code[n++] = cu(JO_STORE_LOCAL, 1);
    code[n++] = cu(JO_LOAD_CONST, 6);
    code[n++] = cu(JO_STORE_LOCAL, 2);

    loop_a = n;
    code[n++] = cu(JO_LOAD_LOCAL, 2);
    code[n++] = cu(JO_LOAD_LOCAL, 1);
    code[n++] = cu(JO_CMP_LT, 0);
    j_end_a = n;
    code[n++] = cu(JO_JUMP_IF_FALSE, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 2);
    code[n++] = cu(JO_ARRAY_GET, 0);
    code[n++] = cu(JO_STORE_LOCAL, 3);
    code[n++] = cu(JO_LOAD_CONST, 3);
    code[n++] = cu(JO_LOAD_CONST, 1);
    code[n++] = cu(JO_LOAD_CONST, 2);
    code[n++] = cu(JO_LOAD_LOCAL, 3);
    code[n++] = cu(JO_CALL, 3);
    code[n++] = cu(JO_POP, 0);
    code[n++] = cu(JO_NEW_ARRAY, 0);
    code[n++] = cu(JO_POP, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 2);
    code[n++] = cu(JO_LOAD_CONST, 5);
    code[n++] = cu(JO_ADD, 0);
    code[n++] = cu(JO_STORE_LOCAL, 2);
    j_back_a = n;
    code[n++] = cu(JO_JUMP, 0);

    seg_b = n;
    code[n++] = cu(JO_LOAD_CONST, 6);
    code[n++] = cu(JO_STORE_LOCAL, 2);

    loop_b = n;
    code[n++] = cu(JO_LOAD_LOCAL, 2);
    code[n++] = cu(JO_LOAD_LOCAL, 1);
    code[n++] = cu(JO_CMP_LT, 0);
    j_end_b = n;
    code[n++] = cu(JO_JUMP_IF_FALSE, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 2);
    code[n++] = cu(JO_ARRAY_GET, 0);
    code[n++] = cu(JO_STORE_LOCAL, 3);
    code[n++] = cu(JO_LOAD_LOCAL, 3);
    code[n++] = cu(JO_LOAD_CONST, 4);
    code[n++] = cu(JO_CALL, 1);
    code[n++] = cu(JO_POP, 0);
    code[n++] = cu(JO_NEW_ARRAY, 0);
    code[n++] = cu(JO_POP, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 2);
    code[n++] = cu(JO_LOAD_CONST, 5);
    code[n++] = cu(JO_ADD, 0);
    code[n++] = cu(JO_STORE_LOCAL, 2);
    j_back_b = n;
    code[n++] = cu(JO_JUMP, 0);

    end_b = n;
    code[n++] = cu(JO_LOAD_NULL, 0);
    code[n++] = cu(JO_RET, 0);
    CHECK(n <= sizeof(code) / sizeof(code[0]));

    end_a = seg_b;
    code[j_end_a] = cu(JO_JUMP_IF_FALSE, (uint32_t)end_a);
    code[j_back_a] = cu(JO_JUMP, (uint32_t)loop_a);
    code[j_end_b] = cu(JO_JUMP_IF_FALSE, (uint32_t)end_b);
    code[j_back_b] = cu(JO_JUMP, (uint32_t)loop_b);

    driver = cfn(s, "signal$emit-driver", 0, 4, k, 7, code, n);
    return driver;
}

static void snap_is(JState* s, JValue snap, const JValue* want, size_t n) {
    size_t i;
    CHECK(snap.tag == JV_ARRAY && snap.as.ptr != NULL);
    if (j_array_len(s, snap) != n) {
        fprintf(stderr, "snap_is: want %lu entries, got %lu\n",
                (unsigned long)n, (unsigned long)j_array_len(s, snap));
    }
    CHECK(j_array_len(s, snap) == n);
    for (i = 0; i < n; ++i) {
        JValue got = j_array_get(s, snap, i);
        CHECK(got.tag == want[i].tag && got.as.ptr == want[i].as.ptr);
    }
}

/* Check the first n entries only (for prefix checks of a longer snapshot). */
static void snap_prefix_is(JState* s, JValue snap, const JValue* want,
                           size_t n) {
    size_t i;
    CHECK(snap.tag == JV_ARRAY && snap.as.ptr != NULL);
    CHECK(j_array_len(s, snap) >= n);
    for (i = 0; i < n; ++i) {
        JValue got = j_array_get(s, snap, i);
        CHECK(got.tag == want[i].tag && got.as.ptr == want[i].as.ptr);
    }
}

/* ======================================================================== */
/* t4-SIG-ABI: host registry anchors (contract section 8.3)                  */
/* ======================================================================== */

static void test_abi_anchors(void) {
    static const struct {
        const char* name;
        uint32_t id;
        size_t arity;
    } want[4] = {
        {"signal.connect", 97u, 3u},
        {"signal.disconnect", 98u, 3u},
        {"signal.is_connected", 99u, 3u},
        {"signal.snapshot", 100u, 2u}
    };
    JState* s;
    size_t i;

    CHECK(J_HOST_BUILTIN_COUNT == 148u);
    CHECK(J_HOST_CLASS_COUNT == 9u);
    CHECK(J_HOST_REGISTRY_SLOTS == 157u);
    CHECK(J_HOST_ABI_VERSION == 1u);
    CHECK(J_HOST_CAP_SIGNAL == (1u << 8));
    /* the earlier 96 rows keep their ids/names (spot anchors) */
    CHECK(j_host_core_table[0].id == 1u);
    CHECK(strcmp(j_host_core_table[0].name, "fs.read_text") == 0);
    CHECK(j_host_core_table[37].id == 38u);
    CHECK(strcmp(j_host_core_table[37].name, "exception.with_cause") == 0);
    CHECK(j_host_core_table[95].id == 96u);
    CHECK(strcmp(j_host_core_table[95].name, "io.read_all_bytes") == 0);
    /* the four append-only rows */
    for (i = 0; i < 4u; ++i) {
        const JHostBuiltinDesc* d = &j_host_core_table[96u + i];
        CHECK(d->id == want[i].id);
        CHECK(strcmp(d->name, want[i].name) == 0);
        CHECK(d->arity == want[i].arity);
        CHECK(d->variadic == false);
        CHECK(d->caps == J_HOST_CAP_SIGNAL);
    }

    /* J_HOST_SET_NONE: the four names are not registered (existing channel) */
    s = j_rt_new();
    CHECK(s != NULL);
    j_host_builtins_set(s, J_HOST_SET_NONE);
    for (i = 0; i < 4u; ++i) {
        CHECK(j_host_builtin(s, want[i].name, strlen(want[i].name)).tag ==
              JV_NULL);
    }
    j_rt_free(s);

    /* CORE: every new name binds to a JV_FUNCTION with the frozen arity and
     * name; a wrong argument count stays the existing JR_ERR_ARITY channel. */
    g_keep_n = 0;
    s = signal_state(false);
    for (i = 0; i < 4u; ++i) {
        JValue h = j_host_builtin(s, want[i].name, strlen(want[i].name));
        JValue nm;
        JValue out = j_value_int(0);
        CHECK(h.tag == JV_FUNCTION);
        CHECK(j_function_arity(s, h) == want[i].arity);
        CHECK(!j_function_is_variadic(s, h));
        nm = j_function_name(s, h);
        CHECK(j_string_len(s, nm) == strlen(want[i].name));
        CHECK(memcmp(j_string_data(s, nm), want[i].name,
                     strlen(want[i].name)) == 0);
        CHECK(j_function_call(s, h, NULL, want[i].arity - 1u, &out) ==
              JR_ERR_ARITY);
        CHECK(j_function_call(s, h, NULL, want[i].arity + 1u, &out) ==
              JR_ERR_ARITY);
    }
    j_rt_free(s);
    printf("t4-SIG-ABI: host table 148/9/157, rows 97..100: OK\n");
}

/* ======================================================================== */
/* t4-SIG-TABLE: connect / disconnect / is_connected / snapshot              */
/* ======================================================================== */

static void test_connect_snapshot_semantics(void) {
    JState* s;
    SigFns f;
    JValue nm1, nm1b, nm2, nm3, cls, o1, o2, f1, f2, f3, out, snap, snap2;
    JValue want[3];

    g_keep_n = 0;
    s = signal_state(false);
    f = sig_fns(s);

    nm1 = keep(s, cstr(s, "sig"));
    nm1b = keep(s, cstr(s, "sig"));
    nm2 = keep(s, cstr(s, "other"));
    nm3 = keep(s, cstr(s, "absent"));
    CHECK(nm1.as.ptr != nm1b.as.ptr); /* content equality, not identity */
    cls = keep(s, mk_signal_class(s, "SignalTableObject"));
    o1 = keep(s, j_object_new(s, cls));
    o2 = keep(s, j_object_new(s, cls));
    f1 = keep(s, mk_noop(s, "h1", 0));
    f2 = keep(s, mk_noop(s, "h2", 0));
    f3 = keep(s, mk_noop(s, "h3", 0));

    /* Empty state: fresh empty snapshot Array, false is_connected, silent
     * disconnect no-op returning void (JV_NULL). */
    out = j_value_int(123);
    CHECK(sig2_call(s, f.snapshot, o1, nm1, &out) == JR_OK);
    snap = out;
    CHECK(snap.tag == JV_ARRAY && snap.as.ptr != NULL &&
          j_array_len(s, snap) == 0u);
    CHECK(!connected(s, f.is_connected, o1, nm1, f1));
    out = j_value_int(123);
    CHECK(sig3_call(s, f.disconnect, o1, nm1, f1, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    /* a second object's first connection is isolated from o1 */
    CHECK(sig3_call(s, f.connect, o2, nm2, f3, &out) == JR_OK &&
          out.tag == JV_NULL);
    want[0] = f3;
    CHECK(sig2_call(s, f.snapshot, o2, nm2, &out) == JR_OK);
    snap_is(s, out, want, 1u);

    /* connect appends at the tail; duplicates and content-equal names share
     * the list; different names are independent lists on the same object. */
    CHECK(sig3_call(s, f.connect, o1, nm1, f1, &out) == JR_OK &&
          out.tag == JV_NULL);
    CHECK(sig3_call(s, f.connect, o1, nm1, f2, &out) == JR_OK);
    CHECK(sig3_call(s, f.connect, o1, nm1b, f1, &out) == JR_OK);
    CHECK(sig3_call(s, f.connect, o1, nm2, f3, &out) == JR_OK);
    CHECK(sig3_call(s, f.connect, o2, nm1, f1, &out) == JR_OK);

    want[0] = f1;
    want[1] = f2;
    want[2] = f1;
    CHECK(sig2_call(s, f.snapshot, o1, nm1, &out) == JR_OK);
    snap = out;
    snap_is(s, snap, want, 3u);
    /* a separately built name with the same bytes selects the same list */
    CHECK(sig2_call(s, f.snapshot, o1, nm1b, &out) == JR_OK);
    snap2 = out;
    snap_is(s, snap2, want, 3u);
    CHECK(snap.as.ptr != snap2.as.ptr); /* fresh Array per snapshot */
    /* the snapshot is a copy: mutating it does not change the table */
    j_array_push(s, snap, j_value_int(0));
    CHECK(j_array_len(s, snap) == 4u);
    CHECK(sig2_call(s, f.snapshot, o1, nm1, &out) == JR_OK);
    snap_is(s, out, want, 3u);

    /* other name list / other object list stay separate */
    want[0] = f3;
    CHECK(sig2_call(s, f.snapshot, o1, nm2, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    want[0] = f1;
    CHECK(sig2_call(s, f.snapshot, o2, nm1, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    CHECK(sig2_call(s, f.snapshot, o2, nm3, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0u);
    CHECK(sig2_call(s, f.snapshot, o1, nm3, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0u);

    /* is_connected: any matching entry -> true, reflecting the current table */
    CHECK(connected(s, f.is_connected, o1, nm1, f1));
    CHECK(connected(s, f.is_connected, o1, nm1b, f2));
    CHECK(!connected(s, f.is_connected, o1, nm1, f3));
    CHECK(!connected(s, f.is_connected, o1, nm2, f1));
    CHECK(connected(s, f.is_connected, o1, nm2, f3));
    CHECK(!connected(s, f.is_connected, o1, nm3, f1));
    CHECK(connected(s, f.is_connected, o2, nm1, f1));
    CHECK(connected(s, f.is_connected, o2, nm2, f3));
    CHECK(!connected(s, f.is_connected, o2, nm2, f1));

    /* disconnect removes exactly the first matching entry in connect order */
    CHECK(sig3_call(s, f.disconnect, o1, nm1b, f1, &out) == JR_OK &&
          out.tag == JV_NULL);
    want[0] = f2;
    want[1] = f1;
    CHECK(sig2_call(s, f.snapshot, o1, nm1, &out) == JR_OK);
    snap_is(s, out, want, 2u);
    CHECK(connected(s, f.is_connected, o1, nm1, f1));
    CHECK(connected(s, f.is_connected, o1, nm2, f3));
    CHECK(sig3_call(s, f.disconnect, o1, nm1, f1, &out) == JR_OK);
    want[0] = f2;
    CHECK(sig2_call(s, f.snapshot, o1, nm1, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    CHECK(!connected(s, f.is_connected, o1, nm1, f1));
    CHECK(connected(s, f.is_connected, o1, nm1, f2));
    /* non-matching handler / non-matching name: silent no-op */
    CHECK(sig3_call(s, f.disconnect, o1, nm1, f1, &out) == JR_OK);
    CHECK(sig3_call(s, f.disconnect, o1, nm2, f2, &out) == JR_OK);
    CHECK(sig3_call(s, f.disconnect, o1, nm3, f2, &out) == JR_OK);
    CHECK(sig2_call(s, f.snapshot, o1, nm1, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    want[0] = f3;
    CHECK(sig2_call(s, f.snapshot, o1, nm2, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    /* disconnect on nm2 leaves nm1 and the other object untouched */
    CHECK(sig3_call(s, f.disconnect, o1, nm2, f3, &out) == JR_OK);
    CHECK(sig2_call(s, f.snapshot, o1, nm2, &out) == JR_OK);
    CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0u);
    want[0] = f2;
    CHECK(sig2_call(s, f.snapshot, o1, nm1, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    want[0] = f1;
    CHECK(sig2_call(s, f.snapshot, o2, nm1, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    /* disconnect on a signal with no entries is a no-op returning void */
    out = j_value_int(123);
    CHECK(sig3_call(s, f.disconnect, o2, nm2, f1, &out) == JR_OK);
    CHECK(out.tag == JV_NULL);
    CHECK(sig2_call(s, f.snapshot, o2, nm1, &out) == JR_OK);
    snap_is(s, out, want, 1u);

    j_rt_free(s);
    printf("t4-SIG-TABLE: connect/disconnect/is_connected/snapshot: OK\n");
}

/* ======================================================================== */
/* t4-SIG-HANDLER: handler kinds and equality (closures contract 2.4)        */
/* ======================================================================== */

static void test_handler_kinds_equality(void) {
    JState* s;
    SigFns f;
    JValue nm, cls, oa, ob, hf1, hf2, bm_a1, bm_a2, bm_b, bm_f2;
    JValue lam, c1, c2, c3, out, snap;
    JValue want[3];

    g_keep_n = 0;
    s = signal_state(false);
    f = sig_fns(s);
    nm = keep(s, cstr(s, "ev"));
    cls = keep(s, mk_signal_class(s, "HandlerObject"));
    oa = keep(s, j_object_new(s, cls));
    ob = keep(s, j_object_new(s, cls));
    hf1 = keep(s, mk_noop(s, "hf1", 0));
    hf2 = keep(s, mk_noop(s, "hf2", 0));

    /* Bound methods: equal iff fn handle and receiver are both the same. */
    bm_a1 = keep(s, j_lang_bound_method_new(s, hf1, oa));
    bm_a2 = keep(s, j_lang_bound_method_new(s, hf1, oa));
    bm_b = keep(s, j_lang_bound_method_new(s, hf1, ob));
    bm_f2 = keep(s, j_lang_bound_method_new(s, hf2, oa));
    CHECK(bm_a1.tag == JV_OBJECT && bm_a1.as.ptr != bm_a2.as.ptr);
    CHECK(sig3_call(s, f.connect, oa, nm, bm_a1, &out) == JR_OK &&
          out.tag == JV_NULL);
    want[0] = bm_a1;
    CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    CHECK(connected(s, f.is_connected, oa, nm, bm_a2)); /* same fn + receiver */
    CHECK(!connected(s, f.is_connected, oa, nm, bm_b)); /* other receiver */
    CHECK(!connected(s, f.is_connected, oa, nm, bm_f2)); /* other fn */
    CHECK(!connected(s, f.is_connected, oa, nm, hf1));  /* different kind */
    CHECK(sig3_call(s, f.disconnect, oa, nm, bm_a2, &out) == JR_OK);
    CHECK(!connected(s, f.is_connected, oa, nm, bm_a1));
    CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK &&
          j_array_len(s, out) == 0u);

    /* Closures: identity is the closure object; the same lambda evaluated
     * twice yields two unequal closure values. */
    lam = keep(s, mk_noop(s, "lambda", 0));
    c1 = keep(s, cmake_closure(s, lam, j_array_new(s)));
    c2 = keep(s, cmake_closure(s, lam, j_array_new(s)));
    CHECK(c1.tag == JV_OBJECT && c2.tag == JV_OBJECT &&
          c1.as.ptr != c2.as.ptr);
    CHECK(sig3_call(s, f.connect, oa, nm, c1, &out) == JR_OK);
    CHECK(connected(s, f.is_connected, oa, nm, c1));
    CHECK(!connected(s, f.is_connected, oa, nm, c2));
    CHECK(sig3_call(s, f.disconnect, oa, nm, c2, &out) == JR_OK);
    want[0] = c1;
    CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    CHECK(sig3_call(s, f.connect, oa, nm, c2, &out) == JR_OK);
    CHECK(sig3_call(s, f.connect, oa, nm, c1, &out) == JR_OK);
    want[0] = c1;
    want[1] = c2;
    want[2] = c1;
    CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK);
    snap_is(s, out, want, 3u);
    /* duplicate entries: one disconnect removes one equal value only */
    CHECK(sig3_call(s, f.disconnect, oa, nm, c1, &out) == JR_OK);
    want[0] = c2;
    want[1] = c1;
    CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK);
    snap_is(s, out, want, 2u);
    CHECK(connected(s, f.is_connected, oa, nm, c1));
    CHECK(sig3_call(s, f.disconnect, oa, nm, c1, &out) == JR_OK);
    want[0] = c2;
    CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    CHECK(!connected(s, f.is_connected, oa, nm, c1));
    CHECK(sig3_call(s, f.disconnect, oa, nm, c2, &out) == JR_OK);
    CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK &&
          j_array_len(s, out) == 0u);

    /* Cross-kind equality: a bytecode function, a bound method and a closure
     * with the same underlying fn are never equal to each other. */
    c3 = keep(s, cmake_closure(s, hf1, j_array_new(s)));
    CHECK(sig3_call(s, f.connect, oa, nm, hf1, &out) == JR_OK);
    CHECK(connected(s, f.is_connected, oa, nm, hf1));
    CHECK(!connected(s, f.is_connected, oa, nm, bm_a1));
    CHECK(!connected(s, f.is_connected, oa, nm, c3));
    CHECK(sig3_call(s, f.connect, oa, nm, bm_a1, &out) == JR_OK);
    CHECK(connected(s, f.is_connected, oa, nm, bm_a2));
    CHECK(connected(s, f.is_connected, oa, nm, hf1));
    CHECK(!connected(s, f.is_connected, oa, nm, c3));
    want[0] = hf1;
    want[1] = bm_a1;
    CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK);
    snap_is(s, out, want, 2u);
    /* a non-matching bound method does not remove anything */
    CHECK(sig3_call(s, f.disconnect, oa, nm, bm_b, &out) == JR_OK);
    CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK);
    snap_is(s, out, want, 2u);
    CHECK(sig3_call(s, f.disconnect, oa, nm, hf1, &out) == JR_OK);
    CHECK(!connected(s, f.is_connected, oa, nm, hf1));
    CHECK(connected(s, f.is_connected, oa, nm, bm_a2));

    (void)snap;
    j_rt_free(s);
    printf("t4-SIG-HANDLER: handler kinds and equality: OK\n");
}

/* ======================================================================== */
/* t4-SIG-DEFEND: defensive errors, no side effects, arity channel           */
/* ======================================================================== */

static void test_defensive_errors(void) {
    JState* s;
    SigFns f;
    JValue nm, cls, obj, hf, native, callable, out, want[1];
    JValue bad[5];
    size_t i;

    g_keep_n = 0;
    s = signal_state(false);
    f = sig_fns(s);
    nm = keep(s, cstr(s, "defensive"));
    cls = keep(s, mk_signal_class(s, "DefensiveObject"));
    obj = keep(s, j_object_new(s, cls));
    hf = keep(s, mk_noop(s, "real", 0));
    native = keep(s, host_fn(s, "signal.connect"));
    callable = keep(s, j_callable_from_function(s, native));

    CHECK(sig3_call(s, f.connect, obj, nm, hf, &out) == JR_OK);
    want[0] = hf;

    /* bad receiver tags -> JR_ERR_BAD_TAG, never an abort */
    CHECK(sig3_call(s, f.connect, j_value_int(1), nm, hf, &out) ==
          JR_ERR_BAD_TAG);
    CHECK(sig3_call(s, f.connect, j_value_null(), nm, hf, &out) ==
          JR_ERR_BAD_TAG);
    CHECK(sig3_call(s, f.connect, nm, nm, hf, &out) == JR_ERR_BAD_TAG);
    CHECK(sig3_call(s, f.connect, cls, nm, hf, &out) == JR_ERR_BAD_TAG);
    CHECK(sig3_call(s, f.connect, hf, nm, hf, &out) == JR_ERR_BAD_TAG);
    CHECK(sig3_call(s, f.disconnect, j_value_int(1), nm, hf, &out) ==
          JR_ERR_BAD_TAG);
    CHECK(sig3_call(s, f.is_connected, j_value_int(1), nm, hf, &out) ==
          JR_ERR_BAD_TAG);
    CHECK(sig2_call(s, f.snapshot, j_value_int(1), nm, &out) ==
          JR_ERR_BAD_TAG);
    /* bad name tags -> JR_ERR_BAD_TAG */
    CHECK(sig3_call(s, f.connect, obj, j_value_int(1), hf, &out) ==
          JR_ERR_BAD_TAG);
    CHECK(sig3_call(s, f.connect, obj, j_value_null(), hf, &out) ==
          JR_ERR_BAD_TAG);
    CHECK(sig3_call(s, f.connect, obj, obj, hf, &out) == JR_ERR_BAD_TAG);
    CHECK(sig3_call(s, f.disconnect, obj, j_value_int(1), hf, &out) ==
          JR_ERR_BAD_TAG);
    CHECK(sig3_call(s, f.is_connected, obj, j_value_int(1), hf, &out) ==
          JR_ERR_BAD_TAG);
    CHECK(sig2_call(s, f.snapshot, obj, j_value_int(1), &out) ==
          JR_ERR_BAD_TAG);

    /* Non language-callable handlers -> JR_ERR_BAD_ARG inside the primitive;
     * the existing host bridge maps it to a throwable (JR_ERR_THROWN + a
     * throwable result), with no side effect on the table.  JV_FUNCTION and
     * JV_CALLABLE host values are not language callables. */
    bad[0] = j_value_int(7);
    bad[1] = j_value_null();
    bad[2] = nm;
    bad[3] = native;
    bad[4] = callable;
    for (i = 0; i < 5u; ++i) {
        CHECK(sig3_call(s, f.connect, obj, nm, bad[i], &out) == JR_ERR_THROWN);
        CHECK(j_value_is_throwable(out));
        CHECK(sig3_call(s, f.disconnect, obj, nm, bad[i], &out) ==
              JR_ERR_THROWN);
        CHECK(j_value_is_throwable(out));
        CHECK(sig3_call(s, f.is_connected, obj, nm, bad[i], &out) ==
              JR_ERR_THROWN);
        CHECK(j_value_is_throwable(out));
    }
    /* none of the rejected calls changed the table */
    CHECK(sig2_call(s, f.snapshot, obj, nm, &out) == JR_OK);
    snap_is(s, out, want, 1u);
    CHECK(connected(s, f.is_connected, obj, nm, hf));

    /* wrong argument counts are the outer JR_ERR_ARITY channel, untouched */
    {
        JValue a2[2];
        JValue a3[3];
        JValue a4[4];
        a2[0] = obj;
        a2[1] = nm;
        a3[0] = obj;
        a3[1] = nm;
        a3[2] = hf;
        a4[0] = obj;
        a4[1] = nm;
        a4[2] = hf;
        a4[3] = hf;
        out = j_value_int(5);
        CHECK(j_function_call(s, f.connect, a3, 2u, &out) == JR_ERR_ARITY);
        CHECK(j_function_call(s, f.connect, a4, 4u, &out) == JR_ERR_ARITY);
        CHECK(j_function_call(s, f.disconnect, a3, 2u, &out) == JR_ERR_ARITY);
        CHECK(j_function_call(s, f.disconnect, a4, 4u, &out) == JR_ERR_ARITY);
        CHECK(j_function_call(s, f.is_connected, a3, 2u, &out) ==
              JR_ERR_ARITY);
        CHECK(j_function_call(s, f.is_connected, a4, 4u, &out) ==
              JR_ERR_ARITY);
        CHECK(j_function_call(s, f.snapshot, a2, 1u, &out) == JR_ERR_ARITY);
        CHECK(j_function_call(s, f.snapshot, a3, 3u, &out) == JR_ERR_ARITY);
        CHECK(j_function_call(s, f.snapshot, a2, 2u, &out) == JR_OK);
        CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 1u);
    }

    j_rt_free(s);
    printf("t4-SIG-DEFEND: defensive errors, no side effects, arity: OK\n");
}

/* ======================================================================== */
/* t4-SIG-GC1: liveness, cycles, free-list reuse, j_rt_free                 */
/* ======================================================================== */

static void test_gc_liveness_and_cycles(void) {
    JState* s;
    SigFns f;
    JValue cls, name, hf1, mfn, out, snap;
    size_t base;
    size_t mark;
    size_t n0;

    g_keep_n = 0;
    s = signal_state(false);
    f = sig_fns(s);

    /* Long-lived fixtures, rooted before the baseline count. */
    cls = keep(s, mk_signal_class(s, "GcNode"));
    name = keep(s, cstr(s, "edge"));
    hf1 = keep(s, mk_noop(s, "free1", 0));
    mfn = keep(s, mk_arg_return(s));
    j_gc_collect(s);
    base = j_gc_object_count(s);

    /* (A) A connection table does not keep its owner alive: a plain function
     * handler on an otherwise unreachable object is reclaimed with the
     * owner (table + name string + handler edge all go). */
    {
        JValue o = j_object_new(s, cls);
        CHECK(sig3_call(s, f.connect, o, name, hf1, &out) == JR_OK);
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == base);

    /* Free-list reuse leaves fresh signal storage empty (no stale pointer). */
    {
        JValue o2 = j_object_new(s, cls);
        CHECK(sig2_call(s, f.snapshot, o2, name, &out) == JR_OK);
        CHECK(out.tag == JV_ARRAY && j_array_len(s, out) == 0u);
        CHECK(!connected(s, f.is_connected, o2, name, hf1));
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == base);

    /* (B) a.sig.connect(b.m): dropping b keeps it alive through the table;
     * disconnecting releases it (object -> bound method -> receiver). */
    mark = j_root_mark(s);
    n0 = g_keep_n;
    {
        JValue a = keep(s, j_object_new(s, cls));
        JValue b = j_object_new(s, cls); /* intentionally not rooted */
        JValue bm = j_lang_bound_method_new(s, mfn, b); /* not rooted */
        JValue got;
        JValue bm2;
        CHECK(sig3_call(s, f.connect, a, name, bm, &out) == JR_OK);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base + 3u); /* a, b, bound method */
        CHECK(sig2_call(s, f.snapshot, a, name, &out) == JR_OK);
        CHECK(j_array_len(s, out) == 1u);
        got = j_array_get(s, out, 0);
        CHECK(got.tag == JV_OBJECT && got.as.ptr == bm.as.ptr);
        CHECK(((JBoundMethod*)got.as.ptr)->receiver.as.ptr == b.as.ptr);
        /* b is alive: reading its class (no allocation) must not abort. */
        CHECK(j_object_class(s, b).as.ptr == cls.as.ptr);
        j_gc_collect(s); /* the unrooted snapshot Array is collected */
        CHECK(j_gc_object_count(s) == base + 3u);
        /* disconnect with a freshly bound equal method value */
        bm2 = j_lang_bound_method_new(s, mfn, b);
        CHECK(sig3_call(s, f.disconnect, a, name, bm2, &out) == JR_OK);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base + 1u); /* only rooted a remains */
        CHECK(sig2_call(s, f.snapshot, a, name, &out) == JR_OK &&
              j_array_len(s, out) == 0u);
        j_gc_collect(s);
        /* drop a and its (now empty) table */
        j_root_restore(s, mark);
        g_keep_n = n0;
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base);
    }

    /* (C) cycle: object -> table -> closure -> captures Array -> cell ->
     * object, with no external root, is reclaimed as one component. */
    {
        JValue o = j_object_new(s, cls);
        JValue cell = j_array_new(s);
        JValue caps = j_array_new(s);
        JValue lam = mk_capture_read(s);
        JValue cl;
        j_array_push(s, cell, o);
        j_array_push(s, caps, cell);
        cl = cmake_closure(s, lam, caps);
        CHECK(sig3_call(s, f.connect, o, name, cl, &out) == JR_OK);
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == base);

    /* (C2) cycle: object -> table -> bound method -> receiver (the owner). */
    {
        JValue o = j_object_new(s, cls);
        JValue bm = j_lang_bound_method_new(s, mfn, o);
        CHECK(sig3_call(s, f.connect, o, name, bm, &out) == JR_OK);
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == base);

    /* (D) churn: grow, shrink, drop the owner; repeated tables and buffers
     * are released with the object (ASan/leak check in the sanitizer build). */
    {
        size_t k;
        JValue o = j_object_new(s, cls);
        for (k = 0; k < 64u; ++k) {
            CHECK(sig3_call(s, f.connect, o, name, hf1, &out) == JR_OK);
        }
        CHECK(sig2_call(s, f.snapshot, o, name, &out) == JR_OK);
        snap = out;
        CHECK(j_array_len(s, snap) == 64u);
        for (k = 0; k < 32u; ++k) {
            CHECK(sig3_call(s, f.disconnect, o, name, hf1, &out) == JR_OK);
        }
        CHECK(sig2_call(s, f.snapshot, o, name, &out) == JR_OK);
        CHECK(j_array_len(s, out) == 32u);
        CHECK(connected(s, f.is_connected, o, name, hf1));
    }
    j_gc_collect(s);
    CHECK(j_gc_object_count(s) == base);

    /* (E) j_rt_free with live connection tables must release them exactly
     * once together with the owning objects. */
    {
        size_t k;
        JValue o = j_object_new(s, cls);
        JValue bm = j_lang_bound_method_new(s, mfn, o);
        for (k = 0; k < 16u; ++k) {
            CHECK(sig3_call(s, f.connect, o, name, hf1, &out) == JR_OK);
            CHECK(sig3_call(s, f.connect, o, name, bm, &out) == JR_OK);
        }
    }
    j_rt_free(s);
    printf("t4-SIG-GC1: liveness, cycles, reuse, free with live tables: OK\n");
}

/* ======================================================================== */
/* t4-SIG-GC2: stress GC around snapshot / handlers / capture cells          */
/* ======================================================================== */

static void test_gc_stress_snapshot(void) {
    JState* s;
    SigFns f;
    JValue nm, cls, oa, ob, mfn, hf, captured, cell, caps, lam, cl, bm;
    JValue out, snap, driver, want[2];
    size_t k;

    g_keep_n = 0;
    s = signal_state(false);
    f = sig_fns(s);
    nm = keep(s, cstr(s, "stress.sig"));
    cls = keep(s, mk_signal_class(s, "StressObject"));
    oa = keep(s, j_object_new(s, cls));
    ob = keep(s, j_object_new(s, cls));
    mfn = keep(s, mk_arg_return(s));
    hf = keep(s, mk_noop(s, "stress-free", 0));

    /* The closure capture graph is reachable ONLY through the handler: cell,
     * caps, lam and captured are deliberately not rooted. */
    captured = cstr(s, "captured-value");
    cell = j_array_new(s);
    j_array_push(s, cell, captured);
    caps = j_array_new(s);
    j_array_push(s, caps, cell);
    lam = mk_capture_read(s);
    cl = cmake_closure(s, lam, caps);
    bm = j_lang_bound_method_new(s, mfn, ob);
    CHECK(sig3_call(s, f.connect, oa, nm, cl, &out) == JR_OK);
    CHECK(sig3_call(s, f.connect, oa, nm, bm, &out) == JR_OK);
    want[0] = cl;
    want[1] = bm;

    /* Phase 1: stress GC on every allocation; oa is rooted but its two
     * handlers are not rooted anywhere else.  The table must retain cl/bm. */
    j_gc_set_stress(s, true);
    for (k = 0; k < 16u; ++k) {
        size_t mark;
        CHECK(sig2_call(s, f.snapshot, oa, nm, &snap) == JR_OK);
        mark = j_root_mark(s);
        j_root_push(s, &snap); /* snapshot is a live Array while inspected */
        snap_is(s, snap, want, 2u);
        j_root_restore(s, mark);
    }
    j_gc_set_stress(s, false);

    /* Build (with auto/stress off, no collection in between) the call driver
     * for the closure handler and the emit driver for the second phase. */
    {
        uint32_t code[3];
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_CALL, 0);
        code[2] = cu(JO_RET, 0);
        driver = keep(s, cfn(s, "signal$call-driver", 0, 0, &cl, 1, code, 3));
    }

    {
        JValue hname = cstr(s, "emit.stress");
        JValue obj = j_object_new(s, cls);
        JValue h_cell = j_array_new(s);
        JValue h_caps = j_array_new(s);
        JValue count_fn, h_other, h_alloc, h_driver, h_out;
        int64_t count_value = 0;
        j_array_push(s, h_cell, j_value_int(0));
        count_fn = mk_count_handler_fn(s);
        j_array_push(s, h_caps, h_cell);
        h_other = cmake_closure(s, count_fn, h_caps);
        h_alloc = mk_alloc_handler(s);
        CHECK(sig3_call(s, f.connect, obj, hname, h_alloc, &out) == JR_OK);
        CHECK(sig3_call(s, f.connect, obj, hname, h_other, &out) == JR_OK);
        h_driver = mk_emit_driver(s, f.snapshot, obj, hname, f.disconnect);

        /* Phase 2: call the closure handler through its captured cell under
         * stress; the captured String must still be the same live object. */
        j_gc_set_stress(s, true);
        for (k = 0; k < 8u; ++k) {
            JValue res = j_value_null();
            CHECK(j_vm_run(s, driver, NULL, 0, &res) == JR_OK);
            CHECK(res.tag == JV_STRING && res.as.ptr == captured.as.ptr);
        }

        /* Phase 3: the bytecode emit driver snapshots, disconnects every
         * table entry, then calls each snapshotted handler; every allocation
         * (including those in handler bodies) triggers a full GC.  After the
         * first loop the snapshot Array is the ONLY root for not-yet-called
         * handlers, so this fails loudly if snapshot edge tracing is wrong. */
        CHECK(j_vm_run(s, h_driver, NULL, 0, &h_out) == JR_OK);
        CHECK(h_out.tag == JV_NULL);
        /* h_other (a closure) ran exactly once from the snapshot after its
         * table entry was disconnected; its captured cell survived. */
        CHECK(j_bigint_to_i64(s, j_array_get(s, h_cell, 0), &count_value) ==
              JR_OK);
        CHECK(count_value == 1);
        CHECK(!connected(s, f.is_connected, obj, hname, h_alloc));
        CHECK(!connected(s, f.is_connected, obj, hname, h_other));
        CHECK(sig2_call(s, f.snapshot, obj, hname, &h_out) == JR_OK);
        CHECK(h_out.tag == JV_ARRAY && j_array_len(s, h_out) == 0u);

        /* Phase 4: grow the original table to 66 entries, snapshot under
         * stress, then disconnect the 64 duplicate entries one by one. */
        for (k = 0; k < 64u; ++k) {
            CHECK(sig3_call(s, f.connect, oa, nm, hf, &out) == JR_OK);
        }
        CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK);
        {
            size_t mark = j_root_mark(s);
            j_root_push(s, &out);
            CHECK(j_array_len(s, out) == 66u);
            snap_prefix_is(s, out, want, 2u);
            for (k = 0; k < 64u; ++k) {
                JValue item = j_array_get(s, out, 2u + k);
                CHECK(item.tag == hf.tag && item.as.ptr == hf.as.ptr);
            }
            j_root_restore(s, mark);
        }
        for (k = 0; k < 64u; ++k) {
            CHECK(sig3_call(s, f.disconnect, oa, nm, hf, &out) == JR_OK);
        }
        j_gc_set_stress(s, false);
    }

    /* After all stress phases: the original table still holds cl and bm, the
     * closure capture value is still readable, and the table owns them. */
    j_gc_collect(s);
    CHECK(sig2_call(s, f.snapshot, oa, nm, &out) == JR_OK);
    snap = out;
    {
        size_t mark = j_root_mark(s);
        j_root_push(s, &snap);
        snap_is(s, snap, want, 2u);
        j_root_restore(s, mark);
    }
    CHECK(connected(s, f.is_connected, oa, nm, cl));
    CHECK(connected(s, f.is_connected, oa, nm, bm));
    {
        JValue res = j_value_null();
        CHECK(j_vm_run(s, driver, NULL, 0, &res) == JR_OK);
        CHECK(res.tag == JV_STRING && res.as.ptr == captured.as.ptr);
    }

    j_rt_free(s);
    printf("t4-SIG-GC2: stress GC snapshot / handlers / captures: OK\n");
}

int main(void) {
    test_abi_anchors();
    test_connect_snapshot_semantics();
    test_handler_kinds_equality();
    test_defensive_errors();
    test_gc_liveness_and_cycles();
    test_gc_stress_snapshot();
    printf("test_signal: all t4 signal runtime tests passed\n");
    return 0;
}
