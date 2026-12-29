#include "runtime_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* VM-0: minimal bytecode VM core (see docs/RUNTIME_NATIVE_VM_CORE_CONTRACT.md).
 *
 * The VM owns one value buffer (vm.stack) partitioned into call frames:
 *   [fn slot][local slots][operand slots]
 * and an array of index-only frames (base, ip).  The whole value buffer is
 * published to the GC through one buffer root, so reallocations of the stack
 * are followed automatically by the marker.  Dispatch is iterative; native
 * callbacks run with the VM stack frozen and all in-use stack slots rooted. */

#define VM_MAX_CODE_LEN ((size_t)0x1000000u)
#define VM_DEFAULT_MAX_STEPS UINT64_C(10000000)
#define VM_DEFAULT_MAX_DEPTH ((size_t)256u)
#define VM_DEFAULT_MAX_STACK_SLOTS ((size_t)1u << 20)
/* Internal-only slice result: the dispatch loop parked the task in a snapshot.
 * Never returned by the public j_vm_run (which runs with owner == NULL, so the
 * suspend opcodes yield JR_ERR_BAD_STATE instead). */
#define VM_RESULT_SUSPENDED ((JResult)1000)

/* VM profiling (Phase 0, contract section 13.2).  Counters live in JState and
 * are always compiled in; only the per-instruction increment is controlled
 * by the CMake option JADEER_VM_PROFILE_INST (default ON).  Out-of-tree
 * builds that do not define the macro count no instructions but keep every
 * other counter. */
#ifndef JADEER_VM_PROFILE_INST
#define JADEER_VM_PROFILE_INST 0
#endif

#define VM_PROF_INC(s, field) jprof_add_u64(&(s)->vm_profile.field, 1u)
#define VM_PROF_ADD(s, field, n) jprof_add_u64(&(s)->vm_profile.field, (n))

/* ---- Handle helpers ---- */

/* True when v carries the JV_BYTECODE_FN tag AND points at an OBJ_BYTECODE_FN
 * header.  Never aborts; used for recoverable tag checks. */
static bool vm_handle_ok(JValue v) {
    if (v.tag != JV_BYTECODE_FN || v.as.ptr == NULL) return false;
    return ((JGcObject*)v.as.ptr)->kind == OBJ_BYTECODE_FN;
}

/* Match/case batch 4: true when cls is one of the 19 builtin exception class
 * records or derives from one (a user exception class). Only the JO_IS_KIND
 * throwable branch consults this, so exception class patterns can test a
 * throwable handle while plain class heads and the JV_NULL wildcard keep the
 * frozen "object instances only" JO_IS_KIND semantics. */
static bool vm_class_is_exception_class(const JClass* cls) {
    static const char* const names[19] = {
        "BaseException", "Exception", "ValueError", "TypeError", "KeyError",
        "IndexError", "RuntimeError", "StopIteration", "ZeroDivisionError",
        "OSError", "AssertionError", "AttributeError", "NameError", "EOFError",
        "FileNotFoundError", "TimeoutError", "ConnectionError",
        "PermissionError", "NotImplementedError"};
    const JClass* k;
    for (k = cls; k != NULL; k = k->base) {
        size_t i;
        if (k->name == NULL) continue;
        for (i = 0; i < 19; ++i) {
            size_t n = strlen(names[i]);
            if (k->name->byte_len == n &&
                memcmp(k->name->data, names[i], n) == 0) {
                return true;
            }
        }
    }
    return false;
}

/* Strict handle check for APIs whose contract says invalid handles abort. */
static JBytecodeFunction* vm_function_checked(JState* s, JValue fn) {
    if (s == NULL) abort();
    if (!vm_handle_ok(fn)) abort();
    return (JBytecodeFunction*)fn.as.ptr;
}

static JModule* vm_module_checked(JState* s, JValue v) {
    if (s == NULL || v.tag != JV_OBJECT || v.as.ptr == NULL) abort();
    JGcObject* header = (JGcObject*)v.as.ptr;
    if (header->kind != OBJ_MODULE) abort();
    return (JModule*)header;
}

/* A value stored into a constant slot: any JValue is legal, but a value that
 * carries the VM's own handle tag must be a well-formed bytecode function. */
static bool vm_const_value_ok(JValue v) {
    if (v.tag == JV_BYTECODE_FN) return vm_handle_ok(v);
    return true;
}

static uint32_t vm_line_at(const JBytecodeFunction* fn, size_t ip) {
    if (fn->line_table == NULL || ip >= fn->code_len) return 0;
    return fn->line_table[ip];
}

/* ---- Function construction / introspection ---- */

uint32_t j_vm_encode_op(JOp op, uint32_t operand) {
    uint32_t uop = (uint32_t)op;
    if (uop > 0xFFu || operand > 0x00FFFFFFu) abort();
    return (uop << 24) | (operand & 0x00FFFFFFu);
}

JValue j_vm_function_name(JState* s, JValue fn) {
    JBytecodeFunction* f = vm_function_checked(s, fn);
    JValue result;
    result.tag = JV_STRING;
    result.as.ptr = f->name;
    return result;
}

size_t j_vm_function_arity(JState* s, JValue fn) {
    return vm_function_checked(s, fn)->arity;
}

size_t j_vm_function_local_count(JState* s, JValue fn) {
    return vm_function_checked(s, fn)->local_count;
}

size_t j_vm_function_const_count(JState* s, JValue fn) {
    return vm_function_checked(s, fn)->const_count;
}

JValue j_vm_function_const_at(JState* s, JValue fn, size_t index) {
    JBytecodeFunction* f = vm_function_checked(s, fn);
    if (index >= f->const_count) abort();
    return f->constants[index];
}

size_t j_vm_function_code_len(JState* s, JValue fn) {
    return vm_function_checked(s, fn)->code_len;
}

bool j_vm_function_is_validated(JState* s, JValue fn) {
    return vm_function_checked(s, fn)->validated;
}

JResult j_vm_function_new(JState* s, JValue name, size_t arity,
                          size_t local_count, const JValue* constants,
                          size_t const_count, const uint32_t* code,
                          size_t code_len, JValue* out) {
    if (s == NULL || out == NULL) abort();
    if (name.tag != JV_STRING || name.as.ptr == NULL) abort();
    if (local_count < arity) abort();
    if (constants == NULL && const_count > 0) abort();
    if (code == NULL && code_len > 0) abort();
    if (code_len > VM_MAX_CODE_LEN) abort();
    if (const_count > SIZE_MAX / sizeof(JValue)) j_rt_oom();
    if (code_len > SIZE_MAX / sizeof(uint32_t)) j_rt_oom();

    /* The incoming slots are about to become children of the new GC object;
     * keep them alive across the (possibly stress-triggered) collection made
     * by gc_alloc_object.  This mirrors j_tuple_new's rooting approach. */
    size_t mark = j_root_mark(s);
    j_root_push(s, &name);
    for (size_t i = 0; i < const_count; ++i) {
        j_root_push(s, (JValue*)&constants[i]);
    }

    JBytecodeFunction* f = (JBytecodeFunction*)gc_alloc_object(
        s, OBJ_BYTECODE_FN, sizeof(JBytecodeFunction));

    JValue* const_copy = NULL;
    if (const_count > 0) {
        const_copy = (JValue*)malloc(const_count * sizeof(JValue));
        if (const_copy == NULL) j_rt_oom();
        memcpy(const_copy, constants, const_count * sizeof(JValue));
    }
    uint32_t* code_copy = NULL;
    if (code_len > 0) {
        code_copy = (uint32_t*)malloc(code_len * sizeof(uint32_t));
        if (code_copy == NULL) j_rt_oom();
        memcpy(code_copy, code, code_len * sizeof(uint32_t));
    }
    /* Byte accounting (contract section 4.3 / appendix B): the persistent
     * constants and code buffers of the bytecode function. */
    j_gc_account(s, const_count * sizeof(JValue) +
                        code_len * sizeof(uint32_t));

    f->name = (JString*)name.as.ptr;
    f->arity = arity;
    f->local_count = local_count;
    f->constants = const_copy;
    f->const_count = const_count;
    f->code = code_copy;
    f->code_len = code_len;
    f->line_table = NULL;
    f->validated = false;
    f->frame_flags = 0;
    f->ex_table = NULL;
    f->ex_count = 0;
    f->home = j_value_null();
    f->variadic = false;
    f->home_set = false;
    f->super_set = false;
    f->super_target = j_value_null();

    j_root_restore(s, mark);

    JValue result;
    result.tag = JV_BYTECODE_FN;
    result.as.ptr = f;
    *out = result;
    return JR_OK;
}

void j_vm_function_set_const(JState* s, JValue fn, size_t index, JValue value) {
    JBytecodeFunction* f = vm_function_checked(s, fn);
    /* Constant slots may only be rewritten while no VM run is active. */
    if (s->vm.frame_len != 0 || s->vm.running) abort();
    if (index >= f->const_count) abort();
    if (!vm_const_value_ok(value)) abort();
    f->constants[index] = value;
}

void j_vm_function_set_line_table(JState* s, JValue fn, const uint32_t* lines) {
    JBytecodeFunction* f = vm_function_checked(s, fn);
    if (s->vm.frame_len != 0 || s->vm.running) abort();
    if (lines == NULL) return; /* equivalent to not setting a table */
    if (f->line_table != NULL) abort(); /* at most once */

    size_t slots = (f->code_len == 0) ? 1 : f->code_len;
    uint32_t* copy = (uint32_t*)malloc(slots * sizeof(uint32_t));
    if (copy == NULL) j_rt_oom();
    if (f->code_len > 0) {
        memcpy(copy, lines, f->code_len * sizeof(uint32_t));
    } else {
        copy[0] = 0;
    }
    f->line_table = copy;
    /* Byte accounting (contract section 4.3 / appendix B): slots x 4. */
    j_gc_account(s, slots * sizeof(uint32_t));
}

void j_vm_function_set_ex_table(JState* s, JValue fn,
                                const JVmExEntry* entries, size_t count) {
    JBytecodeFunction* f = vm_function_checked(s, fn);
    if (s->vm.frame_len != 0 || s->vm.running) abort();
    if (f->ex_table != NULL) abort(); /* at most once */
    if (entries == NULL && count > 0) abort();
    if (count > SIZE_MAX / sizeof(JVmExEntry)) j_rt_oom();

    /* Even an explicitly empty table is remembered (non-NULL marker), so a
     * second call is detected as a programming error. */
    size_t slots = (count == 0) ? 1 : count;
    JVmExEntry* copy = (JVmExEntry*)malloc(slots * sizeof(JVmExEntry));
    if (copy == NULL) j_rt_oom();
    if (count > 0) {
        memcpy(copy, entries, count * sizeof(JVmExEntry));
    } else {
        memset(copy, 0, sizeof(JVmExEntry));
    }
    f->ex_table = copy;
    f->ex_count = count;
    /* Byte accounting (contract section 4.3 / appendix B): slots x
     * sizeof(JVmExEntry). */
    j_gc_account(s, slots * sizeof(JVmExEntry));
    /* The table participates in validation; force a fresh validation pass. */
    f->validated = false;
}

/* ---- Structural validation (V1-V5) ---- */

static void vm_set_error(JVm* vm, JResult code, JValue fn, size_t ip,
                         uint32_t line) {
    vm->last_error.code = code;
    vm->last_error.fn = fn;
    vm->last_error.ip = ip;
    vm->last_error.line = line;
}

JResult j_vm_validate(JState* s, JValue fn) {
    if (s == NULL) abort();
    if (!vm_handle_ok(fn)) return JR_ERR_BAD_TAG; /* zero side effects */
    JBytecodeFunction* f = (JBytecodeFunction*)fn.as.ptr;
    if (f->validated) return JR_OK;

    bool may_suspend = false;
    for (size_t i = 0; i < f->code_len; ++i) {
        uint32_t unit = f->code[i];
        uint32_t op = unit >> 24;
        uint32_t arg = unit & 0x00FFFFFFu;
        bool bad = false;

        switch (op) {
        case JO_NOP:
        case JO_LOAD_NULL:
        case JO_LOAD_TRUE:
        case JO_LOAD_FALSE:
        case JO_POP:
        case JO_DUP:
        case JO_ADD:
        case JO_SUB:
        case JO_MUL:
        case JO_EQ:
        case JO_CMP_LT:
        case JO_CMP_GT:
        case JO_NOT:
        case JO_RET:
        case JO_THROW:
        case JO_CLEAR_PENDING:
        case JO_AWAIT:
        case JO_YIELD:
        case JO_TUPLE_FROM_ARRAY:
        case JO_GET_PENDING:
            /* V2: operand-less opcodes must encode operand == 0. */
            bad = (arg != 0);
            if (op == JO_AWAIT || op == JO_YIELD) may_suspend = true;
            break;
        /* ---- Closures batch 6: operand-less opcodes (0x4B..0x4E) ---- */
        case JO_IS_CALLABLE:
        case JO_MAKE_CLOSURE:
        case JO_CALLABLE_ARITY:
        case JO_BIND_METHOD:
            bad = (arg != 0);
            break;
        case JO_END_FINALLY:
            /* Exceptions v1 errata E-05: a nonzero operand tags the finally
             * prologue address and must be matched against the suspended
             * activation; 0 selects the legacy top-activation behaviour. */
            bad = false;
            break;
        /* ---- RN-I-A V2 additions: 33 operand-less opcodes ---- */
        case JO_NEW_ARRAY:
        case JO_ARRAY_PUSH:
        case JO_ARRAY_POP:
        case JO_ARRAY_GET:
        case JO_ARRAY_SET:
        case JO_TUPLE_GET:
        case JO_NEW_DICT:
        case JO_DICT_PUT:
        case JO_DICT_GET:
        case JO_DICT_TRY_GET:
        case JO_DICT_REMOVE:
        case JO_DICT_CONTAINS:
        case JO_DICT_KEYS:
        case JO_DICT_VALUES:
        case JO_NEW_SET:
        case JO_SET_ADD:
        case JO_SET_REMOVE:
        case JO_SET_CONTAINS:
        case JO_SET_ITEMS:
        case JO_LEN:
        case JO_SEQ_CONTAINS:
        case JO_STR_CONCAT:
        case JO_VALUE_EQ:
        case JO_DIV:
        case JO_FLOORDIV:
        case JO_MOD:
        case JO_POW:
        case JO_BIT_AND:
        case JO_BIT_OR:
        case JO_BIT_XOR:
        case JO_BIT_INV:
        case JO_SHL:
        case JO_SHR:
            bad = (arg != 0);
            break;
        case JO_LOAD_CONST:
        case JO_NEW_OBJECT:
        case JO_IS_KIND:
        case JO_HAS_TRAIT:
        case JO_LOAD_METHOD:
        case JO_LOAD_SUPER:
            /* V3: constant index must exist. */
            bad = ((size_t)arg >= f->const_count);
            break;
        case JO_CALL_METHOD:
        case JO_CALL_SUPER: {
            /* V3' (VM v3): name_ci = arg & 0xFFFF must exist and be a
             * JV_STRING constant; argc = arg >> 16 is naturally <= 255. */
            size_t name_ci = (size_t)(arg & 0xFFFFu);
            bad = (name_ci >= f->const_count ||
                   f->constants[name_ci].tag != JV_STRING);
            break;
        }
        case JO_LOAD_LOCAL:
        case JO_STORE_LOCAL:
            /* V4: local index must exist. */
            bad = ((size_t)arg >= f->local_count);
            break;
        case JO_JUMP:
        case JO_JUMP_IF_FALSE:
        case JO_JUMP_IF_TRUE:
            /* V5: absolute target must be inside the code. */
            bad = ((size_t)arg >= f->code_len);
            break;
        case JO_CALL:
        case JO_CALL_TUPLE:
        case JO_NEW_TUPLE:
        case JO_GET_FIELD:
        case JO_SET_FIELD:
        case JO_GET_STATIC:
        case JO_SET_STATIC:
        case JO_GET_GLOBAL:
        case JO_SET_GLOBAL:
            /* V9: slot operands and call/tuple counts are only checked at
             * run time; no static range analysis is done. */
            bad = false;
            break;
        case JO_IS_TAG:
            /* Match/case batch 4: selector 0 = Array, 1 = Tuple,
             * 2 = Dictionary. Closures batch 6 appends 3 = int (BIGINT),
             * 4 = float, 5 = bool, 6 = String; anything else is an
             * invalid encoding. */
            bad = (arg > 6);
            break;
        default:
            /* V1 (RN-I-A, Exceptions v1, call-syntax batch 3, match/case
             * batch 4, with batch 5, closures batch 6): opcode outside
             * 0x00..0x4E (0x4F..0xFF reserved). */
            bad = true;
            break;
        }

        if (bad) {
            vm_set_error(&s->vm, JR_ERR_BAD_ENCODING, fn, i, vm_line_at(f, i));
            return JR_ERR_BAD_ENCODING;
        }
    }

    /* V6/V7: exception table rules. Table-entry violations have no unit
     * identity, so they are reported at ip 0, line 0. */
    for (size_t i = 0; i < f->ex_count; ++i) {
        const JVmExEntry* e = &f->ex_table[i];
        bool bad = false;
        if (e->kind != (uint32_t)JVX_EXCEPT &&
            e->kind != (uint32_t)JVX_FINALLY) {
            bad = true;
        } else if (e->start >= e->end || (size_t)e->end > f->code_len ||
                   (size_t)e->handler >= f->code_len) {
            bad = true;
        } else if (e->kind == (uint32_t)JVX_EXCEPT) {
            if ((size_t)e->cls_const >= f->const_count) {
                bad = true;
            } else {
                JValue c = f->constants[e->cls_const];
                if (c.tag == JV_NULL) {
                    /* wildcard */
                } else if (c.tag == JV_OBJECT && c.as.ptr != NULL &&
                           ((JGcObject*)c.as.ptr)->kind == OBJ_CLASS) {
                    /* class handle */
                } else {
                    bad = true;
                }
            }
        } else {
            /* FINALLY: the class slot must be encoded as 0. */
            if (e->cls_const != 0) bad = true;
        }
        if (bad) {
            vm_set_error(&s->vm, JR_ERR_BAD_ENCODING, fn, 0, 0);
            return JR_ERR_BAD_ENCODING;
        }
    }

    f->frame_flags = (uint8_t)(
        ((f->ex_count > 0 || f->variadic) ? J_FN_FF_SLOW : 0u) |
        (may_suspend ? J_FN_FF_MAY_SUSPEND : 0u));
    f->validated = true;
    return JR_OK;
}

/* ---- Module registry ---- */

JValue j_vm_module_new(JState* s, JValue name) {
    if (s == NULL) abort();
    if (name.tag != JV_STRING || name.as.ptr == NULL) abort();

    size_t mark = j_root_mark(s);
    j_root_push(s, &name);

    JModule* m = (JModule*)gc_alloc_object(s, OBJ_MODULE, sizeof(JModule));
    m->name = (JString*)name.as.ptr;
    m->functions = NULL;
    m->function_count = 0;
    m->function_cap = 0;
    m->globals = NULL;
    m->global_names = NULL;
    m->global_count = 0;
    m->global_cap = 0;

    j_root_restore(s, mark);

    JValue result;
    result.tag = JV_OBJECT;
    result.as.ptr = m;
    return result;
}

JResult j_vm_module_add_function(JState* s, JValue module, JValue fn) {
    JModule* m = vm_module_checked(s, module);
    if (!vm_handle_ok(fn)) return JR_ERR_BAD_TAG; /* zero side effects */

    JResult vr = j_vm_validate(s, fn);
    if (vr != JR_OK) {
        /* Invalid program: validation already recorded the first violation;
         * the module is left untouched and the function is not registered. */
        return JR_ERR_BAD_ENCODING;
    }

    if (m->function_count == m->function_cap) {
        size_t old_cap = m->function_cap;
        size_t new_cap = (m->function_cap == 0) ? 4 : m->function_cap * 2;
        if (new_cap <= m->function_cap) j_rt_oom();
        if (new_cap > SIZE_MAX / sizeof(JValue)) j_rt_oom();
        JValue* grown =
            (JValue*)realloc(m->functions, new_cap * sizeof(JValue));
        if (grown == NULL) j_rt_oom();
        m->functions = grown;
        m->function_cap = new_cap;
        /* Byte accounting (contract section 4.3 / appendix B): growth of
         * the persistent function table. */
        j_gc_account(s, (new_cap - old_cap) * sizeof(JValue));
    }
    m->functions[m->function_count++] = fn;
    return JR_OK;
}

JValue j_vm_module_find_function(JState* s, JValue module, JValue name) {
    JModule* m = vm_module_checked(s, module);
    if (name.tag != JV_STRING || name.as.ptr == NULL) abort();

    for (size_t i = 0; i < m->function_count; ++i) {
        JBytecodeFunction* f = (JBytecodeFunction*)m->functions[i].as.ptr;
        JValue fname;
        fname.tag = JV_STRING;
        fname.as.ptr = f->name;
        if (j_string_equal(s, name, fname)) {
            return m->functions[i];
        }
    }
    return j_value_null();
}

size_t j_vm_module_function_count(JState* s, JValue module) {
    return vm_module_checked(s, module)->function_count;
}

JValue j_vm_module_function_at(JState* s, JValue module, size_t i) {
    JModule* m = vm_module_checked(s, module);
    if (i >= m->function_count) abort();
    return m->functions[i];
}

/* ---- VM stack / frame helpers ---- */

static size_t vm_effective_depth(const JVm* vm) {
    return vm->max_depth == 0 ? VM_DEFAULT_MAX_DEPTH : vm->max_depth;
}

static size_t vm_effective_slots(const JVm* vm) {
    return vm->max_stack_slots == 0 ? VM_DEFAULT_MAX_STACK_SLOTS
                                    : vm->max_stack_slots;
}

static uint64_t vm_effective_steps(const JVm* vm) {
    return vm->max_steps == 0 ? VM_DEFAULT_MAX_STEPS : vm->max_steps;
}

/* Make room for at least `need` value slots.  Returns false (without changing
 * the VM) when `need` exceeds the configured slot limit; allocation failure is
 * an OOM abort.  The buffer root registered for &vm->stack follows realloc. */
static bool vm_stack_reserve(JState* s, JVm* vm, size_t need) {
    size_t limit = vm_effective_slots(vm);
    if (need > limit) return false;
    if (need <= vm->stack_cap) return true;

    size_t cap = (vm->stack_cap == 0) ? 64u : vm->stack_cap;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    if (cap > limit) cap = limit;
    if (cap < need) cap = need;
    if (cap > SIZE_MAX / sizeof(JValue)) j_rt_oom();

    {
        size_t old_cap = vm->stack_cap;
        JValue* grown = (JValue*)realloc(vm->stack, cap * sizeof(JValue));
        if (grown == NULL) j_rt_oom();
        vm->stack = grown;
        vm->stack_cap = cap;
        VM_PROF_INC(s, stack_reallocs);
        /* Byte accounting (contract section 4.3 / appendix B): growth of
         * the persistent VM value stack (16 bytes per slot on x64). */
        j_gc_account(s, (cap - old_cap) * sizeof(JValue));
    }
    return true;
}

static void vm_frames_reserve(JState* s, JVm* vm, size_t need) {
    if (need <= vm->frame_cap) return;
    size_t cap = (vm->frame_cap == 0) ? 8u : vm->frame_cap;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    if (cap > SIZE_MAX / sizeof(JVmFrame)) j_rt_oom();
    {
        size_t old_cap = vm->frame_cap;
        JVmFrame* grown = (JVmFrame*)realloc(vm->frames, cap * sizeof(JVmFrame));
        if (grown == NULL) j_rt_oom();
        vm->frames = grown;
        /* The two pending buffers grow in lockstep with the frame array. */
        if (cap > SIZE_MAX / sizeof(JValue)) j_rt_oom();
        JValue* ex = (JValue*)realloc(vm->pending_ex, cap * sizeof(JValue));
        if (ex == NULL) j_rt_oom();
        vm->pending_ex = ex;
        JValue* ret = (JValue*)realloc(vm->pending_ret, cap * sizeof(JValue));
        if (ret == NULL) j_rt_oom();
        vm->pending_ret = ret;
        for (size_t i = vm->frame_cap; i < cap; ++i) {
            vm->frames[i].base = 0;
            vm->frames[i].ip = 0;
            vm->frames[i].ret_pending = false;
            vm->pending_ex[i] = j_value_null();
            vm->pending_ret[i] = j_value_null();
        }
        vm->frame_cap = cap;
        VM_PROF_INC(s, frame_reallocs);
        /* Byte accounting (contract section 4.3 / appendix B): growth of
         * the three lockstep buffers (frames + pending_ex + pending_ret),
         * i.e. growth x (sizeof(JVmFrame) + 2 x sizeof(JValue)). */
        j_gc_account(s, (cap - old_cap) *
                           (sizeof(JVmFrame) + 2 * sizeof(JValue)));
    }
}

/* Hot-path sync of the VM stack buffer root.  j_root_buffer_set() validates
 * the handle on every call; during a run the stack root handle is stable
 * (registered in vm_begin/vm_restore and dropped only by vm_reset_run), so
 * the common case is a direct store into the registry slot.  The registry
 * array may be reallocated by host code, so it is re-indexed from s each
 * time.  Handle 0 keeps the original (aborting) j_root_buffer_set path. */
static void vm_sync_stack_root(JState* s, JVm* vm) {
    if (vm->stack_root == 0) {
        j_root_buffer_set(s, 0, vm->stack_len);
        return;
    }
    s->buffers[vm->stack_root - 1].count = vm->stack_len;
}

/* Push one operand.  Returns false on a programmatic slot-limit overflow. */
static bool vm_push(JState* s, JVm* vm, JValue v) {
    size_t idx = vm->stack_len;
    if (idx == SIZE_MAX) return false;
    /* The slot limit can be lowered between runs by j_vm_set_limits even when
     * the already-grown buffer is large enough, so check it explicitly just
     * like vm_stack_reserve does.  vm_effective_slots() is a tiny inline. */
    if (idx >= vm->stack_cap || idx + 1 > vm_effective_slots(vm)) {
        if (!vm_stack_reserve(s, vm, idx + 1)) return false;
    }
    vm->stack[idx] = v;
    vm->stack_len = idx + 1;
    vm_sync_stack_root(s, vm);
    return true;
}

/* Keep the frame-parallel exception buffer roots' counts equal to the
 * number of live frames. */
static void vm_frame_roots_sync(JState* s, JVm* vm) {
    if (vm->ex_root != 0) s->buffers[vm->ex_root - 1].count = vm->frame_len;
    if (vm->ret_root != 0) {
        s->buffers[vm->ret_root - 1].count = vm->frame_len;
    }
}

/* ---- Exceptions v1 errata E-05: suspended-finally activation stack ----
 *
 * Each FINALLY handler entered for a pending exception/return pushes one
 * activation record holding the suspended value and the dispatch cursor to
 * resume at its matching JO_END_FINALLY.  Nested try statements inside the
 * finally body therefore never overwrite an outer suspended completion:
 * inner END_FINALLY only consumes the activation whose handler address equals
 * its operand tag (0 remains the legacy "consume the top activation" form),
 * and an inner throw/EXCEPT only supersedes the activations whose finally
 * body does not contain the matched handler.
 *
 * pending_ex/pending_ret/ret_pending and scan_* remain as a mirror of the
 * topmost activation per frame / overall, so GC roots, snapshots and existing
 * white-box observations keep their previous shape.  The authoritative state
 * is the activation stack. */

#define VM_ACT_KIND_EXCEPTION 0u
#define VM_ACT_KIND_RETURN 1u

static void vm_act_root_sync(JState* s, JVm* vm) {
    if (vm->act_root != 0) j_root_buffer_set(s, vm->act_root, vm->act_len);
}

/* Locate the tagged JO_END_FINALLY that closes the finally body entered at
 * `handler` (the fin_entry address).  Returns SIZE_MAX for legacy hand-authored
 * bytecode whose END_FINALLY operand is 0: such activations keep the old
 * "consume the top activation" semantics and are never interval-restricted. */
static size_t vm_finally_end(const JBytecodeFunction* wf, size_t handler) {
    if (handler >= wf->code_len) return SIZE_MAX;
    for (size_t i = handler; i < wf->code_len; ++i) {
        uint32_t unit = wf->code[i];
        if ((unit >> 24) == (uint32_t)JO_END_FINALLY &&
            (size_t)(unit & 0x00FFFFFFu) == handler) {
            return i;
        }
    }
    return SIZE_MAX;
}

static void vm_act_reserve(JState* s, JVm* vm, size_t need) {
    if (need <= vm->act_cap) return;
    size_t cap = (vm->act_cap == 0) ? 8u : vm->act_cap;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    if (cap > SIZE_MAX / sizeof(JVmActivation)) j_rt_oom();
    {
        size_t old_cap = vm->act_cap;
        JVmActivation* grown =
            (JVmActivation*)realloc(vm->acts, cap * sizeof(JVmActivation));
        if (grown == NULL) j_rt_oom();
        vm->acts = grown;
        if (cap > SIZE_MAX / sizeof(JValue)) j_rt_oom();
        JValue* vals = (JValue*)realloc(vm->act_values, cap * sizeof(JValue));
        if (vals == NULL) j_rt_oom();
        vm->act_values = vals;
        vm->act_cap = cap;
        /* Byte accounting (contract section 4.3 / appendix B): growth of
         * the two lockstep buffers (acts + act_values), i.e. growth x
         * (sizeof(JVmActivation) + sizeof(JValue)). */
        j_gc_account(s, (cap - old_cap) *
                           (sizeof(JVmActivation) + sizeof(JValue)));
    }
}

static bool vm_act_top_for_frame(const JVm* vm, size_t frame, size_t* out_idx) {
    for (size_t i = vm->act_len; i > 0; --i) {
        if (vm->acts[i - 1].frame == frame) {
            *out_idx = i - 1;
            return true;
        }
    }
    return false;
}

/* Push the activation for a FINALLY handler entered at `handler`.  The cursor
 * saved is (frame, next_entry, covered_ip): exactly where exception dispatch
 * (or return resuming) continues once this finally body completes. */
static void vm_act_push(JState* s, JVm* vm, size_t frame, uint32_t kind,
                        JValue value, size_t handler, size_t next_entry,
                        size_t covered_ip) {
    vm_act_reserve(s, vm, vm->act_len + 1);
    JValue fnv = vm->stack[vm->frames[frame].base];
    const JBytecodeFunction* wf = (const JBytecodeFunction*)fnv.as.ptr;
    JVmActivation* a = &vm->acts[vm->act_len];
    a->frame = frame;
    a->kind = kind;
    a->handler = handler;
    a->end_ip = vm_finally_end(wf, handler);
    a->scan_frame = frame;
    a->scan_entry = next_entry;
    a->scan_ip = covered_ip;
    vm->act_values[vm->act_len] = value;
    vm->act_len++;
    vm_act_root_sync(s, vm);
}

static void vm_act_pop(JState* s, JVm* vm) {
    if (vm->act_len == 0) abort();
    vm->act_len--;
    vm_act_root_sync(s, vm);
}

/* Remove every activation owned by `frame` (compaction preserves order). */
static void vm_act_clear_frame(JState* s, JVm* vm, size_t frame) {
    size_t out = 0;
    for (size_t i = 0; i < vm->act_len; ++i) {
        if (vm->acts[i].frame == frame) continue;
        if (out != i) {
            vm->acts[out] = vm->acts[i];
            vm->act_values[out] = vm->act_values[i];
        }
        out++;
    }
    if (out != vm->act_len) {
        vm->act_len = out;
        vm_act_root_sync(s, vm);
    }
    if (frame < vm->frame_cap) {
        vm->pending_ex[frame] = j_value_null();
        vm->pending_ret[frame] = j_value_null();
        vm->frames[frame].ret_pending = false;
    }
}

/* A fresh exception (or a resumed pending return walking enclosing FINALLY
 * entries) matched a handler at `handler_addr` in frame `frame`.  Suspended
 * activations whose finally body does not contain that handler are abandoned
 * (the new completion supersedes them).  Tagged activations keep the
 * containing outer finallys; legacy untagged activations always yield, which
 * reproduces the old per-frame supersede behaviour for hand-authored code. */
static void vm_act_supersede_for_handler(JState* s, JVm* vm, size_t frame,
                                         size_t handler_addr) {
    size_t out = 0;
    for (size_t i = 0; i < vm->act_len; ++i) {
        bool keep = true;
        if (vm->acts[i].frame == frame) {
            keep = false;
            if (vm->acts[i].end_ip != SIZE_MAX) {
                keep = (handler_addr >= vm->acts[i].handler &&
                        handler_addr < vm->acts[i].end_ip);
            }
        }
        if (!keep) continue;
        if (out != i) {
            vm->acts[out] = vm->acts[i];
            vm->act_values[out] = vm->act_values[i];
        }
        out++;
    }
    if (out != vm->act_len) {
        vm->act_len = out;
        vm_act_root_sync(s, vm);
    }
}

/* Mirror the activation stack into the legacy per-frame pending/scan fields.
 * vm_act_sync_pending does not touch scan_* because vm_walk uses the scan
 * cursor as a working cursor mid-walk; vm_act_sync_scan publishes the saved
 * cursor of the topmost activation at stable execution points. */
static void vm_act_sync_pending(JState* s, JVm* vm) {
    (void)s;
    for (size_t fi = 0; fi < vm->frame_len; ++fi) {
        size_t idx = 0;
        if (vm_act_top_for_frame(vm, fi, &idx)) {
            if (vm->acts[idx].kind == VM_ACT_KIND_EXCEPTION) {
                vm->pending_ex[fi] = vm->act_values[idx];
                vm->pending_ret[fi] = j_value_null();
                vm->frames[fi].ret_pending = false;
            } else {
                vm->pending_ex[fi] = j_value_null();
                vm->pending_ret[fi] = vm->act_values[idx];
                vm->frames[fi].ret_pending = true;
            }
        } else {
            vm->pending_ex[fi] = j_value_null();
            vm->pending_ret[fi] = j_value_null();
            vm->frames[fi].ret_pending = false;
        }
    }
}

static void vm_act_sync_scan(JVm* vm) {
    if (vm->act_len > 0) {
        const JVmActivation* a = &vm->acts[vm->act_len - 1];
        vm->scan_frame = a->scan_frame;
        vm->scan_entry = a->scan_entry;
        vm->scan_ip = a->scan_ip;
    } else {
        vm->scan_frame = 0;
        vm->scan_entry = 0;
        vm->scan_ip = 0;
    }
}

static void vm_act_sync_all(JState* s, JVm* vm) {
    vm_act_sync_pending(s, vm);
    vm_act_sync_scan(vm);
}

/* Common run teardown: drop every live frame's pending exception/return
 * state, empty the value stack and unregister all buffer roots. The caller
 * owns last_error and running. */
static void vm_reset_run(JState* s, JVm* vm) {
    for (size_t i = 0; i < vm->frame_cap; ++i) {
        vm->pending_ex[i] = j_value_null();
        vm->pending_ret[i] = j_value_null();
        vm->frames[i].ret_pending = false;
    }
    vm->act_len = 0;
    vm->frame_len = 0;
    vm->stack_len = 0;
    vm->steps_left = 0;
    if (vm->stack_root != 0) {
        j_root_buffer_set(s, vm->stack_root, 0);
        j_root_buffer_drop(s, vm->stack_root);
        vm->stack_root = 0;
    }
    if (vm->ex_root != 0) {
        j_root_buffer_set(s, vm->ex_root, 0);
        j_root_buffer_drop(s, vm->ex_root);
        vm->ex_root = 0;
    }
    if (vm->ret_root != 0) {
        j_root_buffer_set(s, vm->ret_root, 0);
        j_root_buffer_drop(s, vm->ret_root);
        vm->ret_root = 0;
    }
    if (vm->act_root != 0) {
        j_root_buffer_set(s, vm->act_root, 0);
        j_root_buffer_drop(s, vm->act_root);
        vm->act_root = 0;
    }
    vm->scan_frame = 0;
    vm->scan_entry = 0;
    vm->scan_ip = 0;
    vm->owner = NULL;
}

static JResult vm_fail(JState* s, JResult code, JValue fn, size_t ip,
                       uint32_t line) {
    JVm* vm = &s->vm;
    vm_reset_run(s, vm);
    vm->running = false;
    vm_set_error(vm, code, fn, ip, line);
    return code;
}

static JResult vm_ok(JState* s, JValue retval, JValue* out) {
    JVm* vm = &s->vm;
    *out = retval;
    vm_reset_run(s, vm);
    vm->running = false;
    vm_set_error(vm, JR_OK, j_value_null(), 0, 0);
    return JR_OK;
}

/* VM v3 fast/slow frame classification cache (contract section 11).
 * The frame's function handle sits at stack[frames[fi].base]. */
static bool vm_frame_is_slow(const JVm* vm, size_t fi) {
    JValue fv = vm->stack[vm->frames[fi].base];
    const JBytecodeFunction* f = (const JBytecodeFunction*)fv.as.ptr;
    return (f->frame_flags & J_FN_FF_SLOW) != 0;
}

/* Complete a return: VM-0 vm_do_return semantics. The entry frame
 * completes the run (*finished = true); a nested frame hands the value back
 * to its caller by pushing it onto the caller's operand area. No exception
 * table is consulted here. */
static JResult vm_complete_return(JState* s, JValue retval, JValue* out,
                                  bool* finished) {
    JVm* vm = &s->vm;
    size_t fi = vm->frame_len - 1;
    *finished = false;
    if (fi == 0) {
        *finished = true;
        return vm_ok(s, retval, out);
    }
    size_t base = vm->frames[fi].base;
    vm_act_clear_frame(s, vm, fi);
    /* A slow frame's pending slots and ret_pending are reset when it is
     * popped (INV-07); a fast frame never reads or writes them. */
    if (vm_frame_is_slow(vm, fi)) {
        vm->pending_ex[fi] = j_value_null();
        vm->pending_ret[fi] = j_value_null();
        vm->frames[fi].ret_pending = false;
    }
    vm->stack_len = base;
    vm->frame_len = fi;
    VM_PROF_INC(s, frames_popped); /* non-entry frame left by return */
    vm_frame_roots_sync(s, vm);
    if (!vm_push(s, vm, retval)) return JR_ERR_VM_STACK_OVERFLOW;
    /* Refresh mirror fields for the caller frame (it may be executing inside
     * its own finally body with a suspended activation). */
    vm_act_sync_all(s, vm);
    return JR_OK;
}

/* Record a runtime error located at the current (failing) instruction. */
static JResult vm_error(JState* s, JValue fn, size_t ip, JResult code) {
    JBytecodeFunction* f = (JBytecodeFunction*)fn.as.ptr;
    return vm_fail(s, code, fn, ip, vm_line_at(f, ip));
}

/* ---- RN-D exception dispatch ---- */

/* Record a dispatch-time VM internal error located at the scanned frame's
 * covered unit (W.fn, scan_ip, line(scan_ip)). */
static JResult vm_dispatch_fail(JState* s, JResult code, JValue wfn,
                                size_t ip, const JBytecodeFunction* wf) {
    return vm_fail(s, code, wfn, ip, vm_line_at(wf, ip));
}

/* Walk the exception table of the frame at the dispatch cursor, starting at
 * scan_entry, for the pending exception value exv. On return JR_OK a handler
 * has been entered (frame ip updated); JR_ERR_UNCAUGHT has completed the
 * uncaught teardown and written *out; any other code is an internal error
 * that has already been recorded by vm_fail. */
static JResult vm_walk(JState* s, JValue exv, JValue* out) {
    JVm* vm = &s->vm;
    for (;;) {
        size_t fi = vm->scan_frame;
        JVmFrame* fr = &vm->frames[fi];
        JValue wfn = vm->stack[fr->base];
        JBytecodeFunction* wf = (JBytecodeFunction*)wfn.as.ptr;
        size_t op_base = fr->base + 1 + wf->local_count;
        bool entered = false;

        for (size_t k = vm->scan_entry; k < wf->ex_count; ++k) {
            const JVmExEntry* e = &wf->ex_table[k];
            if ((size_t)e->start > vm->scan_ip ||
                vm->scan_ip >= (size_t)e->end) {
                continue; /* window does not cover scan_ip */
            }
            if (e->kind == (uint32_t)JVX_FINALLY) {
                vm->stack_len = op_base;
                vm_sync_stack_root(s, vm);
                /* The new exception enters this finally; any suspended
                 * activation whose finally body does not contain this
                 * handler is superseded (legacy untagged activations yield). */
                vm_act_supersede_for_handler(s, vm, fi, (size_t)e->handler);
                vm_act_push(s, vm, fi, VM_ACT_KIND_EXCEPTION, exv,
                            (size_t)e->handler, k + 1, vm->scan_ip);
                fr->ip = (size_t)e->handler;
                entered = true;
                break;
            }
            /* JVX_EXCEPT: class match (JV_NULL = wildcard). */
            if ((size_t)e->cls_const >= wf->const_count) {
                return vm_dispatch_fail(s, JR_ERR_BAD_ENCODING, wfn,
                                        vm->scan_ip, wf);
            }
            JValue c = wf->constants[e->cls_const];
            if (c.tag != JV_NULL) {
                if (c.tag != JV_OBJECT || c.as.ptr == NULL ||
                    ((JGcObject*)c.as.ptr)->kind != OBJ_CLASS) {
                    return vm_dispatch_fail(s, JR_ERR_BAD_ENCODING, wfn,
                                            vm->scan_ip, wf);
                }
                if (!j_throwable_matches(s, exv, c)) continue;
            }
            /* A matching EXCEPT entry consumes the pending exception. */
            vm->stack_len = op_base;
            vm_sync_stack_root(s, vm);
            /* Keep suspended activations whose finally body contains this
             * handler (the inner exception is caught inside that finally);
             * drop the ones the new completion escapes. */
            vm_act_supersede_for_handler(s, vm, fi, (size_t)e->handler);
            if (!vm_push(s, vm, exv)) {
                return vm_dispatch_fail(s, JR_ERR_VM_STACK_OVERFLOW, wfn,
                                        vm->scan_ip, wf);
            }
            fr->ip = (size_t)e->handler;
            entered = true;
            break;
        }
        if (entered) {
            vm_act_sync_all(s, vm);
            return JR_OK;
        }

        if (vm->scan_frame == 0) {
            /* uncaught_teardown: the entry frame has no consumer. */
            JValue uncaught = exv;
            vm_reset_run(s, vm);
            vm->running = false;
            *out = uncaught;
            return JR_ERR_UNCAUGHT;
        }

        /* Pop the frame and continue the walk in its caller; the covered
         * unit of the caller is its JO_CALL instruction. */
        size_t old = vm->scan_frame;
        if (vm_frame_is_slow(vm, old)) {
            vm->pending_ex[old] = j_value_null();
            vm->pending_ret[old] = j_value_null();
            vm->frames[old].ret_pending = false;
        }
        vm->stack_len = vm->frames[old].base;
        vm_act_clear_frame(s, vm, old);
        vm->frame_len = old;
        VM_PROF_INC(s, frames_popped);
        vm->scan_frame = old - 1;
        vm->scan_entry = 0;
        vm->scan_ip = vm->frames[old - 1].ip - 1;
        vm_frame_roots_sync(s, vm);
        if (vm->stack_root != 0) {
            vm_sync_stack_root(s, vm);
        }
        /* Keep the working scan cursor; only refresh the per-frame mirror. */
        vm_act_sync_pending(s, vm);
    }
}

/* Start a new exception dispatch for the validated throwable v at the top
 * frame. Any older pending dispatch in ancestor frames is superseded; the
 * new dispatch's origin diagnostic is written immediately. */
static JResult vm_start_dispatch(JState* s, JValue v, JValue* out) {
    JVm* vm = &s->vm;
    size_t top = vm->frame_len - 1;
    VM_PROF_INC(s, exceptions_dispatched);
    JValue tfn = vm->stack[vm->frames[top].base];
    JBytecodeFunction* tf = (JBytecodeFunction*)tfn.as.ptr;
    size_t cover = vm->frames[top].ip - 1;
    /* The new exception does not erase outer suspended activations up front:
     * vm_walk drops only those whose finally body the exception escapes.  The
     * in-flight throwable is rooted on the C root stack while dispatch runs. */
    size_t root_mark = j_root_mark(s);
    j_root_push(s, &v);
    vm->scan_frame = top;
    vm->scan_entry = 0;
    vm->scan_ip = cover;
    vm_set_error(vm, JR_ERR_UNCAUGHT, tfn, cover, vm_line_at(tf, cover));
    JResult dr = vm_walk(s, v, out);
    j_root_restore(s, root_mark);
    return dr;
}

/* JO_RET / implicit-end return path: consult the top frame's finally entries
 * covering the returning unit and suspend the return when one is found. */
static JResult vm_do_return(JState* s, JValue retval, JValue* out,
                            bool* finished) {
    JVm* vm = &s->vm;
    size_t fi = vm->frame_len - 1;
    JVmFrame* fr = &vm->frames[fi];
    *finished = false;

    {
        size_t aidx = 0;
        if (vm_act_top_for_frame(vm, fi, &aidx)) {
            if (vm->acts[aidx].kind == VM_ACT_KIND_EXCEPTION) {
                /* Legacy RET inside a finally body (without the emitter's
                 * JO_CLEAR_PENDING override) swallows the suspended exception
                 * and completes the return immediately (no table consult). */
                vm_act_clear_frame(s, vm, fi);
                vm_act_sync_scan(vm);
                return vm_complete_return(s, retval, out, finished);
            }
            /* RET inside a finally body overrides a suspended return: discard
             * the pending activation(s), then consult the table as usual so
             * enclosing finally bodies still run. */
            vm_act_clear_frame(s, vm, fi);
            vm_act_sync_scan(vm);
        }
    }

    size_t cover = fr->ip - 1;
    JValue fv = vm->stack[fr->base];
    JBytecodeFunction* wf = (JBytecodeFunction*)fv.as.ptr;
    for (size_t k = 0; k < wf->ex_count; ++k) {
        const JVmExEntry* e = &wf->ex_table[k];
        if ((size_t)e->start <= cover && cover < (size_t)e->end &&
            e->kind == (uint32_t)JVX_FINALLY) {
            vm->stack_len = fr->base + 1 + wf->local_count;
            vm_sync_stack_root(s, vm);
            vm_act_supersede_for_handler(s, vm, fi, (size_t)e->handler);
            vm_act_push(s, vm, fi, VM_ACT_KIND_RETURN, retval,
                        (size_t)e->handler, k + 1, cover);
            fr->ip = (size_t)e->handler;
            vm_act_sync_all(s, vm);
            return JR_OK;
        }
    }
    return vm_complete_return(s, retval, out, finished);
}

/* ---- RN-F slice support: snapshot transfer and resume delivery ---- */

/* Move the four live VM buffers into a fresh snapshot owned by self, register
 * the snapshot's three buffer roots and reset s->vm to its empty state.  This
 * is the zero-copy suspension handoff (RN-F section 5.2); OOM aborts. */
static void vm_snapshot_take(JState* s, JTask* self) {
    JVm* vm = &s->vm;
    if (self->snap != NULL) abort();
    JTaskSnapshot* snap = (JTaskSnapshot*)malloc(sizeof(JTaskSnapshot));
    if (snap == NULL) j_rt_oom();
    /* Byte accounting (contract section 4.3 / appendix B): the snapshot
     * shell only; its buffers were accounted as VM buffers while they grew
     * and are not double-counted here. */
    j_gc_account(s, sizeof(JTaskSnapshot));
    snap->stack = vm->stack;
    snap->stack_len = vm->stack_len;
    snap->stack_cap = vm->stack_cap;
    snap->frames = vm->frames;
    snap->frame_len = vm->frame_len;
    snap->frame_cap = vm->frame_cap;
    snap->pending_ex = vm->pending_ex;
    snap->pending_ret = vm->pending_ret;
    snap->acts = vm->acts;
    snap->act_values = vm->act_values;
    snap->act_len = vm->act_len;
    snap->act_cap = vm->act_cap;
    snap->scan_frame = vm->scan_frame;
    snap->scan_entry = vm->scan_entry;
    snap->scan_ip = vm->scan_ip;
    snap->stack_root = 0;
    snap->ex_root = 0;
    snap->ret_root = 0;
    snap->act_root = 0;

    /* Unregister the VM's roots, then root the parked buffers through the
     * snapshot fields (whose addresses stay stable inside the JTask). */
    if (vm->stack_root != 0) {
        j_root_buffer_set(s, vm->stack_root, 0);
        j_root_buffer_drop(s, vm->stack_root);
        vm->stack_root = 0;
    }
    if (vm->ex_root != 0) {
        j_root_buffer_set(s, vm->ex_root, 0);
        j_root_buffer_drop(s, vm->ex_root);
        vm->ex_root = 0;
    }
    if (vm->ret_root != 0) {
        j_root_buffer_set(s, vm->ret_root, 0);
        j_root_buffer_drop(s, vm->ret_root);
        vm->ret_root = 0;
    }
    if (vm->act_root != 0) {
        j_root_buffer_set(s, vm->act_root, 0);
        j_root_buffer_drop(s, vm->act_root);
        vm->act_root = 0;
    }
    snap->stack_root = j_root_buffer(s, &snap->stack, snap->stack_len);
    snap->ex_root = j_root_buffer(s, &snap->pending_ex, snap->frame_len);
    snap->ret_root = j_root_buffer(s, &snap->pending_ret, snap->frame_len);
    snap->act_root = j_root_buffer(s, &snap->act_values, snap->act_len);
    /* These three roots belong to self: they are conditional on the owning
     * task being reachable (an unreachable snapshot must not pin its values,
     * or cycle through wait_target/waiter edges forever). */
    s->buffers[snap->stack_root - 1].owner = &self->header;
    s->buffers[snap->ex_root - 1].owner = &self->header;
    s->buffers[snap->ret_root - 1].owner = &self->header;
    s->buffers[snap->act_root - 1].owner = &self->header;

    vm->stack = NULL;
    vm->stack_len = 0;
    vm->stack_cap = 0;
    vm->frames = NULL;
    vm->frame_len = 0;
    vm->frame_cap = 0;
    vm->pending_ex = NULL;
    vm->pending_ret = NULL;
    vm->acts = NULL;
    vm->act_values = NULL;
    vm->act_len = 0;
    vm->act_cap = 0;
    vm->scan_frame = 0;
    vm->scan_entry = 0;
    vm->scan_ip = 0;
    vm->steps_left = 0;
    vm->running = false;
    vm->owner = NULL;
    self->snap = snap;
}

/* Reverse transfer of a snapshot back into s->vm (RN-F section 5.3 step 1)
 * with the structural defensive assertions of section 4.5.  Any violation is
 * a programming error: abort. */
static void vm_restore(JState* s, JTask* t) {
    JVm* vm = &s->vm;
    JTaskSnapshot* snap = t->snap;
    if (snap == NULL) abort();
    if (snap->frame_len < 1) abort();
    if (snap->stack == NULL || snap->frames == NULL ||
        snap->pending_ex == NULL || snap->pending_ret == NULL) {
        abort();
    }
    if (snap->act_len > snap->act_cap) abort();
    if (snap->act_len > 0 &&
        (snap->acts == NULL || snap->act_values == NULL)) {
        abort();
    }
    if (snap->stack_len > snap->stack_cap) abort();
    if (snap->frame_len > snap->frame_cap) abort();
    if (snap->frames[0].base != 0) abort();
    for (size_t i = 0; i < snap->frame_len; ++i) {
        size_t base = snap->frames[i].base;
        if (base >= snap->stack_len) abort();
        if (!vm_handle_ok(snap->stack[base])) abort();
        JBytecodeFunction* ff = (JBytecodeFunction*)snap->stack[base].as.ptr;
        if (snap->frames[i].ip > ff->code_len) abort();
    }
    {
        size_t top = snap->frame_len - 1;
        size_t base = snap->frames[top].base;
        JBytecodeFunction* tf =
            (JBytecodeFunction*)snap->stack[base].as.ptr;
        if (tf->local_count > SIZE_MAX - base - 1) abort();
        if (snap->stack_len < base + 1 + tf->local_count) abort();
    }
    if (vm->running || vm->owner != NULL) abort();
    if (vm->stack_root != 0 || vm->ex_root != 0 || vm->ret_root != 0 ||
        vm->act_root != 0) {
        abort();
    }
    /* s->vm may still hold empty buffers retained from an earlier completed
     * run; they are not part of this snapshot, so release them before the
     * reverse transfer overwrites the four pointers. */
    free(vm->stack);
    free(vm->frames);
    free(vm->pending_ex);
    free(vm->pending_ret);
    free(vm->acts);
    free(vm->act_values);

    vm->stack = snap->stack;
    vm->stack_len = snap->stack_len;
    vm->stack_cap = snap->stack_cap;
    vm->frames = snap->frames;
    vm->frame_len = snap->frame_len;
    vm->frame_cap = snap->frame_cap;
    vm->pending_ex = snap->pending_ex;
    vm->pending_ret = snap->pending_ret;
    vm->acts = snap->acts;
    vm->act_values = snap->act_values;
    vm->act_len = snap->act_len;
    vm->act_cap = snap->act_cap;
    vm->scan_frame = snap->scan_frame;
    vm->scan_entry = snap->scan_entry;
    vm->scan_ip = snap->scan_ip;

    if (snap->stack_root == 0 || snap->ex_root == 0 || snap->ret_root == 0 ||
        snap->act_root == 0) {
        abort();
    }
    j_root_buffer_drop(s, snap->stack_root);
    j_root_buffer_drop(s, snap->ex_root);
    j_root_buffer_drop(s, snap->ret_root);
    j_root_buffer_drop(s, snap->act_root);
    snap->stack = NULL;
    snap->frames = NULL;
    snap->pending_ex = NULL;
    snap->pending_ret = NULL;
    snap->acts = NULL;
    snap->act_values = NULL;
    snap->act_len = 0;
    snap->act_cap = 0;
    snap->stack_root = 0;
    snap->ex_root = 0;
    snap->ret_root = 0;
    snap->act_root = 0;
    free(snap);
    t->snap = NULL;

    vm->stack_root = j_root_buffer(s, &vm->stack, vm->stack_len);
    vm->ex_root = j_root_buffer(s, &vm->pending_ex, vm->frame_len);
    vm->ret_root = j_root_buffer(s, &vm->pending_ret, vm->frame_len);
    vm->act_root = j_root_buffer(s, &vm->act_values, vm->act_len);
    vm->running = true;
    vm->owner = t;
    vm->steps_left = vm_effective_steps(vm);
}

/* Delivery stage of a resume slice (RN-F section 5.3 step 2): consumes no
 * steps.  The delivery context is cleared as it is consumed. */
static JResult vm_resume_deliver(JState* s, JTask* t, JValue* out) {
    JVm* vm = &s->vm;
    JTaskResumeKind kind = t->resume_kind;
    JValue rv = t->resume_value;
    JResult re = t->resume_error;
    t->resume_kind = JTRK_NONE;
    t->resume_value = j_value_null();
    t->resume_error = JR_OK;
    if (kind == JTRK_NONE) return JR_OK;

    size_t top = vm->frame_len - 1;
    size_t base = vm->frames[top].base;
    JValue tfn = vm->stack[base];
    JBytecodeFunction* tf = (JBytecodeFunction*)tfn.as.ptr;
    size_t cover = vm->frames[top].ip - 1;

    if (kind == JTRK_RESULT) {
        if (!vm_push(s, vm, rv)) {
            return vm_fail(s, JR_ERR_VM_STACK_OVERFLOW, tfn, cover,
                           vm_line_at(tf, cover));
        }
        return JR_OK;
    }
    if (kind == JTRK_THROW) {
        return vm_start_dispatch(s, rv, out);
    }
    if (kind == JTRK_ERROR) {
        return vm_fail(s, re, tfn, cover, vm_line_at(tf, cover));
    }
    abort(); /* unknown resume kind */
}

/* ---- Entry point and dispatch loop ---- */

/* Preflight 1-6 shared by j_vm_run and the first slice of a task.  On JR_OK
 * the entry frame is built, the VM is running and roots are registered.
 * owner is reset to NULL; j_vm_task_slice sets it to the running task. */
static JResult vm_begin(JState* s, JValue fn, const JValue* args,
                        size_t argc) {
    /* Preflight 1: programming-error argument checks. */
    if (s == NULL) abort();
    if (argc > 0 && args == NULL) abort();

    JVm* vm = &s->vm;

    /* Preflight 2: no nested entry (including from native callbacks). */
    if (vm->running) abort();

    /* Preflight 3: entry handle tag. */
    if (!vm_handle_ok(fn)) {
        vm_set_error(vm, JR_ERR_BAD_TAG, fn, 0, 0);
        return JR_ERR_BAD_TAG;
    }
    JBytecodeFunction* entry = (JBytecodeFunction*)fn.as.ptr;

    /* Preflight 4: entry arity.  A variadic bytecode function accepts a
     * logical argument list of at least arity-1 items and packs the tail
     * into a JTuple in slot [arity-1] (RN-I-A contract 6.4). */
    if (entry->variadic) {
        if (entry->arity == 0 || argc < entry->arity - 1) {
            vm_set_error(vm, JR_ERR_ARITY, fn, 0, 0);
            return JR_ERR_ARITY;
        }
    } else if (argc != entry->arity) {
        vm_set_error(vm, JR_ERR_ARITY, fn, 0, 0);
        return JR_ERR_ARITY;
    }

    /* Preflight 5: structural validation.  On failure the validator has
     * already recorded the first offending unit (fn/ip/line). */
    {
        JResult vr = j_vm_validate(s, fn);
        if (vr != JR_OK) return JR_ERR_BAD_ENCODING;
    }

    /* Preflight 6: formal run. */
    vm_set_error(vm, JR_OK, j_value_null(), 0, 0);
    vm->owner = NULL;
    vm->steps_left = vm_effective_steps(vm);
    vm->stack_root = j_root_buffer(s, &vm->stack, 0);
    vm->ex_root = j_root_buffer(s, &vm->pending_ex, 0);
    vm->ret_root = j_root_buffer(s, &vm->pending_ret, 0);
    vm->act_root = j_root_buffer(s, &vm->act_values, 0);
    vm->running = true;

    /* Build the entry frame: [fn][args...][null locals...]. */
    if (entry->local_count == SIZE_MAX ||
        entry->local_count + 1 < entry->local_count) {
        return vm_fail(s, JR_ERR_VM_STACK_OVERFLOW, fn, 0, vm_line_at(entry, 0));
    }
    size_t needed = entry->local_count + 1;
    if (!vm_stack_reserve(s, vm, needed)) {
        return vm_fail(s, JR_ERR_VM_STACK_OVERFLOW, fn, 0, vm_line_at(entry, 0));
    }
    vm_frames_reserve(s, vm, 1);

    JValue packed_tail = j_value_null();
    if (entry->variadic) {
        size_t tail_n = argc - (entry->arity - 1);
        VM_PROF_INC(s, variadic_packs);
        const JValue* tail_items =
            (tail_n == 0) ? NULL : (const JValue*)&args[entry->arity - 1];
        /* The incoming argument buffer is not a GC root; keep the callee and
         * every logical argument alive across the tuple allocation. */
        size_t mark = j_root_mark(s);
        j_root_push(s, &fn);
        for (size_t i = 0; i < argc; ++i) {
            j_root_push(s, (JValue*)&args[i]);
        }
        packed_tail = j_tuple_new(s, tail_items, tail_n);
        j_root_restore(s, mark);
    }
    vm->stack[0] = fn;
    if (entry->variadic) {
        size_t fixed = entry->arity - 1;
        for (size_t i = 0; i < fixed; ++i) {
            vm->stack[1 + i] = args[i];
        }
        vm->stack[1 + fixed] = packed_tail;
        for (size_t i = entry->arity; i < entry->local_count; ++i) {
            vm->stack[1 + i] = j_value_null();
        }
    } else {
        for (size_t i = 0; i < argc; ++i) {
            vm->stack[1 + i] = args[i];
        }
        for (size_t i = argc; i < entry->local_count; ++i) {
            vm->stack[1 + i] = j_value_null();
        }
    }
    vm->stack_len = needed;
    vm_sync_stack_root(s, vm);
    vm->frames[0].base = 0;
    vm->frames[0].ip = 0;
    vm->frames[0].ret_pending = false;
    vm->pending_ex[0] = j_value_null();
    vm->pending_ret[0] = j_value_null();
    vm->frame_len = 1;
    vm_frame_roots_sync(s, vm);
    return JR_OK;
}

/* ---- RN-I-A language opcode helpers ---- */

/* True when the current operand area holds at least n values. */
static bool vm_operands_at_least(const JVm* vm, size_t op_base, size_t n) {
    return vm->stack_len >= op_base && vm->stack_len - op_base >= n;
}

/* Validate a stack index value (int family: JV_INT or JV_BIGINT) against a
 * sequence length.  Frozen order: tag -> negative -> out of range.  No
 * side effects on failure. */
static JResult vm_stack_index(JState* s, JValue idx, size_t len,
                              size_t* out) {
    if (idx.tag == JV_INT) {
        if (idx.as.i < 0) return JR_ERR_BAD_VALUE;
        if ((uint64_t)idx.as.i >= (uint64_t)len) return JR_ERR_RANGE;
        *out = (size_t)idx.as.i;
        return JR_OK;
    }
    if (idx.tag != JV_BIGINT || idx.as.ptr == NULL) return JR_ERR_BAD_TAG;
    const JBigInt* b = (const JBigInt*)idx.as.ptr;
    if (b->sign != 0) return JR_ERR_BAD_VALUE;
    int64_t iv = 0;
    if (j_bigint_to_i64(s, idx, &iv) != JR_OK) return JR_ERR_RANGE;
    if (iv < 0) return JR_ERR_BAD_VALUE;
    if ((uint64_t)iv >= (uint64_t)len) return JR_ERR_RANGE;
    *out = (size_t)iv;
    return JR_OK;
}

static bool vm_numeric_value(JValue v) {
    return v.tag == JV_INT || v.tag == JV_BIGINT || v.tag == JV_FLOAT;
}

static double vm_to_double(JState* s, JValue v) {
    /* j_bigint_to_double accepts the whole int family and returns exactly
     * the old BigInt-path bit pattern for JV_INT payloads. */
    return (v.tag == JV_FLOAT) ? v.as.f : j_bigint_to_double(s, v);
}

/* Enter the bytecode frame of cf in place at stack slot frame_base (VM v3
 * contract sections 6.2 and 10).
 *
 * The logical argument list is prefix (when prefix_n == 1) followed by the
 * `argc` stack items at stack[frame_base+1 .. frame_base+argc].  CALL passes
 * prefix_n == 0; a materialized bytecode bound method and CALL_METHOD pass
 * the receiver as the single prefix item so that it lands in local slot 0.
 * Arguments are moved in place with memmove after vm_stack_reserve, so no
 * per-call malloc/free and no temporary argument list exist.  The only
 * allocation point is the variadic tail tuple, taken while every operand is
 * already reachable from the rooted value stack. */
static JResult vm_enter_frame(JState* s, JValue caller, size_t ip,
                              JBytecodeFunction* cf, JValue callee,
                              size_t frame_base, JValue prefix,
                              size_t prefix_n, size_t argc) {
    JVm* vm = &s->vm;
    size_t m;
    size_t new_len;
    size_t work_len;
    if (!cf->validated) {
        JResult vr = j_vm_validate(s, callee);
        if (vr != JR_OK) {
            return vm_error(s, caller, ip, JR_ERR_BAD_ENCODING);
        }
    }
    if (prefix_n > 1) abort();
    if (prefix_n > SIZE_MAX - argc) {
        return vm_error(s, caller, ip, JR_ERR_VM_STACK_OVERFLOW);
    }
    m = prefix_n + argc;
    if (cf->variadic) {
        if (cf->arity == 0 || m < cf->arity - 1) {
            return vm_error(s, caller, ip, JR_ERR_ARITY);
        }
    } else if (m != cf->arity) {
        return vm_error(s, caller, ip, JR_ERR_ARITY);
    }
    if (vm->frame_len >= vm_effective_depth(vm)) {
        return vm_error(s, caller, ip, JR_ERR_VM_STACK_OVERFLOW);
    }
    if (cf->local_count > SIZE_MAX - frame_base - 1) {
        return vm_error(s, caller, ip, JR_ERR_VM_STACK_OVERFLOW);
    }
    new_len = frame_base + 1 + cf->local_count;
    if (new_len > vm_effective_slots(vm)) {
        return vm_error(s, caller, ip, JR_ERR_VM_STACK_OVERFLOW);
    }
    /* Work high-water mark: the one-slot shift for a prefix receiver and the
     * variadic tail operands must fit both the slot limit and the buffer. */
    work_len = new_len;
    if (frame_base + 1 + m > work_len) work_len = frame_base + 1 + m;
    if (work_len > vm_effective_slots(vm)) {
        return vm_error(s, caller, ip, JR_ERR_VM_STACK_OVERFLOW);
    }
    if (!vm_stack_reserve(s, vm, work_len)) {
        return vm_error(s, caller, ip, JR_ERR_VM_STACK_OVERFLOW);
    }
    vm_frames_reserve(s, vm, vm->frame_len + 1);

    /* vm_stack_reserve may have reallocated vm->stack: re-read every pointer
     * through vm->stack from here on. */
    if (prefix_n == 1 && argc > 0) {
        memmove(&vm->stack[frame_base + 2], &vm->stack[frame_base + 1],
                argc * sizeof(JValue));
        VM_PROF_INC(s, arg_shifts);
    }
    vm->stack[frame_base] = callee;
    if (prefix_n == 1) vm->stack[frame_base + 1] = prefix;

    if (cf->variadic) {
        size_t fixed = cf->arity - 1;
        size_t tail_n = m - fixed;
        JValue packed;
        /* Root every operand across the (possibly collecting) tuple alloc. */
        if (frame_base + 1 + m > vm->stack_len) {
            vm->stack_len = frame_base + 1 + m;
            vm_sync_stack_root(s, vm);
        }
        VM_PROF_INC(s, variadic_packs);
        packed = j_tuple_new(s, tail_n == 0 ? NULL
                                            : &vm->stack[frame_base + 1 + fixed],
                             tail_n);
        vm->stack[frame_base + 1 + fixed] = packed;
    }
    for (size_t i = cf->arity; i < cf->local_count; ++i) {
        vm->stack[frame_base + 1 + i] = j_value_null();
    }

    vm->stack_len = new_len;
    vm_sync_stack_root(s, vm);
    vm->frames[vm->frame_len].base = frame_base;
    vm->frames[vm->frame_len].ip = 0;
    vm->frames[vm->frame_len].ret_pending = false;
    /* Derived fast/slow classification (contract section 11.1): only a slow
     * frame initializes its pending slots; a fast frame never writes them. */
    if ((cf->frame_flags & J_FN_FF_SLOW) != 0) {
        vm->pending_ex[vm->frame_len] = j_value_null();
        vm->pending_ret[vm->frame_len] = j_value_null();
        VM_PROF_INC(s, frames_slow_pushed);
    } else {
        VM_PROF_INC(s, frames_fast_pushed);
    }
    vm->frame_len++;
    vm_frame_roots_sync(s, vm);
    return JR_OK;
}

/* Dispatch one completed call with `argc_logical` contiguous logical
 * arguments at stack[callee_index + 1 ..].  On JR_OK the VM has either
 * entered a new bytecode frame or replaced the callee+args with the native
 * result (or started exception dispatch); the caller simply continues. */
static JResult vm_call_dispatch(JState* s, JValue caller, size_t ip,
                                size_t callee_index, size_t argc_logical,
                                JValue* out) {
    JVm* vm = &s->vm;
    JValue callee = vm->stack[callee_index];
    const JValue* args = &vm->stack[callee_index + 1];

    /* Phase 0 call-site census: one dispatch per JO_CALL / JO_CALL_TUPLE.
     * The category is chosen by the callee value seen here. */
    if (callee.tag == JV_BYTECODE_FN) {
        VM_PROF_INC(s, calls_function);
    } else if (callee.tag == JV_OBJECT && callee.as.ptr != NULL) {
        uint32_t ckind = ((JGcObject*)callee.as.ptr)->kind;
        if (ckind == OBJ_METHOD) {
            VM_PROF_INC(s, calls_bound);
        } else if (ckind == OBJ_CLOSURE) {
            VM_PROF_INC(s, calls_closure);
        }
    } else if (callee.tag == JV_FUNCTION || callee.tag == JV_CALLABLE) {
        VM_PROF_INC(s, calls_native);
    }

    if (callee.tag == JV_BYTECODE_FN) {
        if (!vm_handle_ok(callee)) {
            return vm_error(s, caller, ip, JR_ERR_BAD_TAG);
        }
        return vm_enter_frame(
            s, caller, ip, (JBytecodeFunction*)callee.as.ptr, callee,
            callee_index, j_value_null(), 0, argc_logical);
    }

    if (callee.tag == JV_OBJECT && callee.as.ptr != NULL &&
        ((JGcObject*)callee.as.ptr)->kind == OBJ_METHOD) {
        JBoundMethod* bm = (JBoundMethod*)callee.as.ptr;
        if (bm->fn.tag == JV_BYTECODE_FN) {
            if (!vm_handle_ok(bm->fn)) {
                return vm_error(s, caller, ip, JR_ERR_BAD_TAG);
            }
            JValue recv = bm->receiver;
            return vm_enter_frame(
                s, caller, ip, (JBytecodeFunction*)bm->fn.as.ptr, bm->fn,
                callee_index, recv, 1, argc_logical);
        }
        if (bm->fn.tag == JV_FUNCTION) {
            JValue result = j_value_null();
            JResult rc = j_function_call(s, bm->fn, args, argc_logical,
                                         &result);
            if (rc != JR_OK) {
                if (rc == JR_ERR_THROWN) {
                    if (!j_value_is_throwable(result)) {
                        return vm_error(s, caller, ip, JR_ERR_BAD_TAG);
                    }
                    JResult dr = vm_start_dispatch(s, result, out);
                    if (dr != JR_OK) return dr;
                    return JR_OK;
                }
                return vm_error(s, caller, ip, rc);
            }
            /* The bound method and declared args are replaced by the result;
             * the receiver is consumed and never injected into native args. */
            vm->stack[callee_index] = result;
            vm->stack_len = callee_index + 1;
            vm_sync_stack_root(s, vm);
            return JR_OK;
        }
        return vm_error(s, caller, ip, JR_ERR_BAD_TAG);
    }

    if (callee.tag == JV_OBJECT && callee.as.ptr != NULL &&
        ((JGcObject*)callee.as.ptr)->kind == OBJ_CLOSURE) {
        /* Closures batch 6: dynamic call of a closure value.
         * Layout of the target lambda frame (frozen): locals[0..arity) are
         * the declared parameters and locals[arity..arity+captures.len) are
         * the capture cells copied from the closure's captures array.  The
         * frame's fn slot receives cl->fn (JV_BYTECODE_FN) - vm_exec reads
         * it as a JBytecodeFunction*, exactly like the bound-method branch
         * passes bm->fn. */
        JClosure* cl = (JClosure*)callee.as.ptr;
        JValue fn = cl->fn;
        if (!vm_handle_ok(fn)) {
            return vm_error(s, caller, ip, JR_ERR_BAD_TAG);
        }
        JBytecodeFunction* cf = (JBytecodeFunction*)fn.as.ptr;
        if (!cf->validated) {
            JResult vr = j_vm_validate(s, fn);
            if (vr != JR_OK) {
                return vm_error(s, caller, ip, JR_ERR_BAD_ENCODING);
            }
        }
        if (argc_logical != cf->arity) {
            return vm_error(s, caller, ip, JR_ERR_ARITY);
        }
        if (cl->captures.tag != JV_ARRAY || cl->captures.as.ptr == NULL) {
            return vm_error(s, caller, ip, JR_ERR_BAD_TAG);
        }
        JArray* caps = (JArray*)cl->captures.as.ptr;
        if (cf->arity > cf->local_count ||
            caps->len > cf->local_count - cf->arity) {
            return vm_error(s, caller, ip, JR_ERR_BAD_TAG);
        }
        /* Keep the closure handle (and through it the captures array and
         * every capture cell) rooted while vm_enter_frame builds the new
         * frame; the callee stack slot is overwritten with the plain fn
         * handle by that call. */
        size_t root_mark = j_root_mark(s);
        JValue clo = callee;
        j_root_push(s, &clo);
        JResult br = vm_enter_frame(s, caller, ip, cf, fn, callee_index,
                                    j_value_null(), 0, argc_logical);
        if (br != JR_OK) {
            j_root_restore(s, root_mark);
            return br;
        }
        /* vm_enter_frame may have reallocated vm->stack: re-derive cl/caps
         * from the rooted handle (GC objects never move). */
        cl = (JClosure*)clo.as.ptr;
        caps = (JArray*)cl->captures.as.ptr;
        {
            size_t cap_base = callee_index + 1 + cf->arity;
            for (size_t i = 0; i < caps->len; ++i) {
                vm->stack[cap_base + i] = caps->items[i];
            }
        }
        j_root_restore(s, root_mark);
        vm_sync_stack_root(s, vm);
        return JR_OK;
    }

    if (callee.tag == JV_FUNCTION || callee.tag == JV_CALLABLE) {
        JValue result = j_value_null();
        JResult rc;
        if (callee.tag == JV_FUNCTION) {
            rc = j_function_call(s, callee, args, argc_logical, &result);
        } else {
            rc = j_callable_call(s, callee, args, argc_logical, &result);
        }
        if (rc != JR_OK) {
            if (rc == JR_ERR_THROWN) {
                if (!j_value_is_throwable(result)) {
                    return vm_error(s, caller, ip, JR_ERR_BAD_TAG);
                }
                JResult dr = vm_start_dispatch(s, result, out);
                if (dr != JR_OK) return dr;
                return JR_OK;
            }
            return vm_error(s, caller, ip, rc);
        }
        vm->stack[callee_index] = result;
        vm->stack_len = callee_index + 1;
        vm_sync_stack_root(s, vm);
        return JR_OK;
    }

    return vm_error(s, caller, ip, JR_ERR_BAD_TAG);
}

/* Dispatch loop.  `instructions` is a local counter owned by the vm_exec
 * wrapper below: incrementing it costs a register add instead of a
 * load-add-store into JState on every dispatched unit.  The wrapper folds it
 * into the saturating JState counter once per vm_exec call. */
static JResult vm_exec_loop(JState* s, JValue* out, uint64_t* instructions) {
    JVm* vm = &s->vm;
    (void)instructions;
    for (;;) {
        size_t fi = vm->frame_len - 1;
        size_t base = vm->frames[fi].base;
        JValue cur_val = vm->stack[base];
        JBytecodeFunction* cur = (JBytecodeFunction*)cur_val.as.ptr;
        size_t ip = vm->frames[fi].ip;
        size_t op_base = base + 1 + cur->local_count;

        /* Reaching code_len is an implicit RET with an empty operand area.
         * A window can never cover the implicit return unit, so no finally
         * entry is consulted. A still-pending exception is swallowed and
         * the implicit return value JV_NULL is delivered (RN-D section
         * 5.8 trap semantics). */
        if (ip >= cur->code_len) {
            bool finished = false;
            /* Legacy implicit-end trap semantics: any suspended completion in
             * this frame is swallowed; clear its activations before returning. */
            vm_act_clear_frame(s, vm, fi);
            JResult rr = vm_complete_return(s, j_value_null(), out, &finished);
            if (rr != JR_OK) return vm_error(s, cur_val, ip, rr);
            if (finished) return JR_OK;
            continue;
        }

        if (vm->steps_left == 0) {
            return vm_error(s, cur_val, ip, JR_ERR_STEP_LIMIT);
        }
        vm->steps_left--;
        if (s->async.loop_active) {                 /* async v1: global total budget */
            if (s->async.steps_left == 0) {
                return vm_error(s, cur_val, ip, JR_ERR_STEP_LIMIT);
            }
            s->async.steps_left--;
        }

#if JADEER_VM_PROFILE_INST
        /* VM profiling: one executed instruction unit.  Compiled out when
         * the JADEER_VM_PROFILE_INST option is OFF. */
        (*instructions)++;
#endif
        uint32_t unit = cur->code[ip];
        uint32_t op = unit >> 24;
        uint32_t arg = unit & 0x00FFFFFFu;
        vm->frames[fi].ip = ip + 1;
        size_t argc_call = (size_t)arg;

        switch (op) {
        case JO_NOP:
            break;

        case JO_LOAD_NULL:
            if (!vm_push(s, vm, j_value_null())) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;

        case JO_LOAD_TRUE:
            if (!vm_push(s, vm, j_value_bool(true))) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;

        case JO_LOAD_FALSE:
            if (!vm_push(s, vm, j_value_bool(false))) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;

        case JO_LOAD_CONST: {
            JValue k = cur->constants[arg];
            /* SI rule N1/R6: the constant slot itself is never rewritten,
             * but a small BigInt constant is pushed as its JV_INT
             * immediate normal form.  A malformed (NULL) BigInt constant
             * keeps the old pass-through behavior. */
            if (k.tag == JV_BIGINT && k.as.ptr != NULL &&
                j_bigint_fits_i64(s, k)) {
                int64_t iv = 0;
                (void)j_bigint_to_i64(s, k, &iv);
                k = j_value_int(iv);
            }
            if (!vm_push(s, vm, k)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;
        }

        case JO_POP:
            if (vm->stack_len <= op_base) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;

        case JO_DUP:
            if (vm->stack_len <= op_base) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            if (!vm_push(s, vm, vm->stack[vm->stack_len - 1])) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;

        case JO_LOAD_LOCAL: {
            JValue local = vm->stack[base + 1 + arg];
            if (!vm_push(s, vm, local)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;
        }

        case JO_STORE_LOCAL: {
            if (vm->stack_len <= op_base) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue value = vm->stack[vm->stack_len - 1];
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            vm->stack[base + 1 + arg] = value;
            break;
        }

        case JO_JUMP:
            vm->frames[fi].ip = (size_t)arg;
            break;

        case JO_JUMP_IF_FALSE:
        case JO_JUMP_IF_TRUE: {
            if (vm->stack_len <= op_base) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue cond = vm->stack[vm->stack_len - 1];
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            if (cond.tag != JV_BOOL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            bool take = (op == JO_JUMP_IF_TRUE) ? cond.as.b : !cond.as.b;
            if (take) vm->frames[fi].ip = (size_t)arg;
            break;
        }

        case JO_ADD:
        case JO_SUB:
        case JO_MUL: {
            if (vm->stack_len - op_base < 2) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            /* The operands stay on the stack (and therefore rooted) while the
             * arithmetic helper may allocate and trigger a collection. */
            JValue lhs = vm->stack[vm->stack_len - 2];
            JValue rhs = vm->stack[vm->stack_len - 1];
            JValue result;
            if (j_value_is_int(lhs) && j_value_is_int(rhs)) {
                if (op == JO_ADD) {
                    result = j_bigint_add(s, lhs, rhs);
                } else if (op == JO_SUB) {
                    result = j_bigint_sub(s, lhs, rhs);
                } else {
                    result = j_bigint_mul(s, lhs, rhs);
                }
            } else if (lhs.tag == JV_FLOAT && rhs.tag == JV_FLOAT) {
                double a = lhs.as.f;
                double b = rhs.as.f;
                double r = (op == JO_ADD) ? (a + b)
                                          : ((op == JO_SUB) ? (a - b) : (a * b));
                result = j_value_float(r);
            } else {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            vm->stack[vm->stack_len - 2] = result;
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_EQ: {
            if (vm->stack_len - op_base < 2) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue lhs = vm->stack[vm->stack_len - 2];
            JValue rhs = vm->stack[vm->stack_len - 1];
            bool equal = j_value_equal(s, lhs, rhs);
            vm->stack[vm->stack_len - 2] = j_value_bool(equal);
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_CMP_LT:
        case JO_CMP_GT: {
            if (vm->stack_len - op_base < 2) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue lhs = vm->stack[vm->stack_len - 2];
            JValue rhs = vm->stack[vm->stack_len - 1];
            bool less = false;
            if (j_value_is_int(lhs) && j_value_is_int(rhs)) {
                int c = j_bigint_cmp(s, lhs, rhs);
                less = (op == JO_CMP_LT) ? (c < 0) : (c > 0);
            } else if (lhs.tag == JV_FLOAT && rhs.tag == JV_FLOAT) {
                less = (op == JO_CMP_LT) ? (lhs.as.f < rhs.as.f)
                                          : (lhs.as.f > rhs.as.f);
            } else if (lhs.tag == JV_STRING && rhs.tag == JV_STRING) {
                int c = j_string_cmp(s, lhs, rhs);
                less = (op == JO_CMP_LT) ? (c < 0) : (c > 0);
            } else {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            vm->stack[vm->stack_len - 2] = j_value_bool(less);
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_NOT: {
            if (vm->stack_len <= op_base) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue c = vm->stack[vm->stack_len - 1];
            if (c.tag != JV_BOOL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            vm->stack[vm->stack_len - 1] = j_value_bool(!c.as.b);
            break;
        }

        case JO_CALL: {
            size_t avail = vm->stack_len - op_base;
            if (argc_call + 1 > avail) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            size_t callee_index = vm->stack_len - argc_call - 1;
            JResult cr = vm_call_dispatch(s, cur_val, ip, callee_index,
                                          argc_call, out);
            if (cr != JR_OK) return cr;
            break;
        }

        /* ---- VM v3 call-centric: CALL_METHOD / CALL_SUPER (0x4F / 0x50) ---- */
        case JO_CALL_METHOD:
        case JO_CALL_SUPER: {
            size_t m_argc = (size_t)(arg >> 16);
            uint32_t m_name_ci = arg & 0xFFFFu;
            JValue m_name;
            JValue m_recv;
            JClass* m_start;
            JMethodSlot m_slot;
            JValue m_fn;
            size_t m_callee_index;
            if (op == JO_CALL_METHOD) {
                VM_PROF_INC(s, calls_method);
            } else {
                VM_PROF_INC(s, calls_super);
            }
            if (!vm_operands_at_least(vm, op_base, m_argc + 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            if ((size_t)m_name_ci >= cur->const_count) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_ENCODING);
            }
            m_name = cur->constants[m_name_ci];
            if (m_name.tag != JV_STRING || m_name.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_ENCODING);
            }
            m_callee_index = vm->stack_len - m_argc - 1;
            m_recv = vm->stack[m_callee_index];
            if (m_recv.tag != JV_OBJECT || m_recv.as.ptr == NULL ||
                ((JGcObject*)m_recv.as.ptr)->kind != OBJ_OBJECT) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            if (op == JO_CALL_METHOD) {
                m_start = ((JObject*)m_recv.as.ptr)->class;
            } else {
                if (cur->super_target.tag != JV_OBJECT ||
                    cur->super_target.as.ptr == NULL ||
                    ((JGcObject*)cur->super_target.as.ptr)->kind !=
                        OBJ_CLASS) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_STATE);
                }
                m_start = (JClass*)cur->super_target.as.ptr;
            }
            if (!j_class_resolve_method(s, m_start,
                                        (JString*)m_name.as.ptr, &m_slot)) {
                return vm_error(s, cur_val, ip, JR_ERR_NOT_FOUND);
            }
            m_fn = m_slot.fn;
            if (m_fn.tag == JV_BYTECODE_FN && vm_handle_ok(m_fn)) {
                JResult er = vm_enter_frame(
                    s, cur_val, ip, (JBytecodeFunction*)m_fn.as.ptr, m_fn,
                    m_callee_index, m_recv, 1, m_argc);
                if (er != JR_OK) return er;
                break;
            }
            if (m_fn.tag == JV_FUNCTION) {
                /* Native method: only the declared args are passed; the
                 * receiver is consumed and never injected. */
                JValue result = j_value_null();
                const JValue* nargs =
                    (m_argc == 0) ? NULL : &vm->stack[m_callee_index + 1];
                JResult rc = j_function_call(s, m_fn, nargs, m_argc,
                                             &result);
                if (rc != JR_OK) {
                    if (rc == JR_ERR_THROWN) {
                        if (!j_value_is_throwable(result)) {
                            return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
                        }
                        {
                            JResult dr = vm_start_dispatch(s, result, out);
                            if (dr != JR_OK) return dr;
                        }
                        break;
                    }
                    return vm_error(s, cur_val, ip, rc);
                }
                vm->stack[m_callee_index] = result;
                vm->stack_len = m_callee_index + 1;
                vm_sync_stack_root(s, vm);
                break;
            }
            return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
        }

        /* ---- RN-I-A container / value opcodes ---- */

        case JO_NEW_ARRAY: {
            JValue arr = j_array_new(s);
            if (!vm_push(s, vm, arr)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;
        }

        case JO_ARRAY_PUSH: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue arr = vm->stack[vm->stack_len - 2];
            JValue v = vm->stack[vm->stack_len - 1];
            if (arr.tag != JV_ARRAY || arr.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            j_array_push(s, arr, v);
            vm->stack_len -= 2;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_ARRAY_POP: {
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue arr = vm->stack[vm->stack_len - 1];
            if (arr.tag != JV_ARRAY || arr.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JArray* a = (JArray*)arr.as.ptr;
            if (a->len == 0) {
                return vm_error(s, cur_val, ip, JR_ERR_RANGE);
            }
            a->len--;
            vm->stack[vm->stack_len - 1] = a->items[a->len];
            a->items[a->len] = j_value_null();
            break;
        }

        case JO_ARRAY_GET:
        case JO_ARRAY_SET: {
            size_t need = (op == JO_ARRAY_GET) ? 2 : 3;
            if (!vm_operands_at_least(vm, op_base, need)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue arr = vm->stack[vm->stack_len - need];
            if (arr.tag == JV_RANGE) {
                /* t4 append-only extension: reading through a Range receiver
                 * computes start + i*step with arbitrary-precision index i
                 * (same VM error channel/order as an array index).  Ranges are
                 * immutable: JO_ARRAY_SET on a Range stays JR_ERR_BAD_TAG. */
                if (op == JO_ARRAY_GET) {
                    JValue rres;
                    JResult rir = j_range_index(
                        s, arr, vm->stack[vm->stack_len - need + 1], &rres);
                    if (rir != JR_OK) {
                        return vm_error(s, cur_val, ip, rir);
                    }
                    vm->stack[vm->stack_len - 2] = rres;
                    vm->stack_len--;
                    vm_sync_stack_root(s, vm);
                    break;
                }
            }
            if (arr.tag != JV_ARRAY || arr.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JArray* a = (JArray*)arr.as.ptr;
            size_t idx = 0;
            JResult ir = vm_stack_index(s, vm->stack[vm->stack_len - need + 1],
                                        a->len, &idx);
            if (ir != JR_OK) return vm_error(s, cur_val, ip, ir);
            if (op == JO_ARRAY_GET) {
                vm->stack[vm->stack_len - 2] = a->items[idx];
                vm->stack_len--;
            } else {
                a->items[idx] = vm->stack[vm->stack_len - 1];
                vm->stack_len -= 3;
            }
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_NEW_TUPLE: {
            size_t n = (size_t)arg;
            if (!vm_operands_at_least(vm, op_base, n)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            size_t start = vm->stack_len - n;
            JValue tup = j_tuple_new(s, n == 0 ? NULL : &vm->stack[start], n);
            if (n == 0) {
                if (!vm_push(s, vm, tup)) {
                    return vm_error(s, cur_val, ip,
                                    JR_ERR_VM_STACK_OVERFLOW);
                }
            } else {
                vm->stack[start] = tup;
                vm->stack_len = start + 1;
                vm_sync_stack_root(s, vm);
            }
            break;
        }

        case JO_TUPLE_GET: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue tv = vm->stack[vm->stack_len - 2];
            if (tv.tag != JV_TUPLE || tv.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JTuple* tp = (JTuple*)tv.as.ptr;
            size_t idx = 0;
            JResult ir = vm_stack_index(s, vm->stack[vm->stack_len - 1],
                                        tp->len, &idx);
            if (ir != JR_OK) return vm_error(s, cur_val, ip, ir);
            vm->stack[vm->stack_len - 2] = tp->items[idx];
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_NEW_DICT: {
            JValue d = j_dict_new(s);
            if (!vm_push(s, vm, d)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;
        }

        case JO_DICT_PUT: {
            if (!vm_operands_at_least(vm, op_base, 3)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue d = vm->stack[vm->stack_len - 3];
            if (d.tag != JV_DICT || d.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            bool inserted = false;
            JResult rc = j_dict_put(s, d, vm->stack[vm->stack_len - 2],
                                    vm->stack[vm->stack_len - 1], &inserted);
            if (rc != JR_OK) return vm_error(s, cur_val, ip, rc);
            vm->stack_len -= 3;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_DICT_GET:
        case JO_DICT_TRY_GET: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue d = vm->stack[vm->stack_len - 2];
            if (d.tag != JV_DICT || d.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JValue outv = j_value_null();
            bool found = false;
            JResult rc = j_dict_get(s, d, vm->stack[vm->stack_len - 1],
                                    &outv, &found);
            if (rc != JR_OK) return vm_error(s, cur_val, ip, rc);
            if (op == JO_DICT_GET) {
                if (!found) {
                    return vm_error(s, cur_val, ip, JR_ERR_NOT_FOUND);
                }
                vm->stack[vm->stack_len - 2] = outv;
                vm->stack_len--;
                vm_sync_stack_root(s, vm);
            } else {
                vm->stack[vm->stack_len - 2] =
                    found ? outv : j_value_null();
                vm->stack[vm->stack_len - 1] = j_value_bool(found);
            }
            break;
        }

        case JO_DICT_REMOVE: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue d = vm->stack[vm->stack_len - 2];
            if (d.tag != JV_DICT || d.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            bool removed = false;
            JResult rc = j_dict_remove(s, d, vm->stack[vm->stack_len - 1],
                                       &removed);
            if (rc != JR_OK) return vm_error(s, cur_val, ip, rc);
            if (!removed) {
                return vm_error(s, cur_val, ip, JR_ERR_NOT_FOUND);
            }
            vm->stack_len -= 2;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_DICT_CONTAINS: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue d = vm->stack[vm->stack_len - 2];
            if (d.tag != JV_DICT || d.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            bool found = false;
            JResult rc = j_dict_contains(s, d, vm->stack[vm->stack_len - 1],
                                         &found);
            if (rc != JR_OK) return vm_error(s, cur_val, ip, rc);
            vm->stack[vm->stack_len - 2] = j_value_bool(found);
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_DICT_KEYS:
        case JO_DICT_VALUES: {
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue d = vm->stack[vm->stack_len - 1];
            if (d.tag != JV_DICT || d.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JValue arr = (op == JO_DICT_KEYS) ? j_dict_keys(s, d)
                                              : j_dict_values(s, d);
            vm->stack[vm->stack_len - 1] = arr;
            break;
        }

        case JO_NEW_SET: {
            JValue setv = j_set_new(s);
            if (!vm_push(s, vm, setv)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;
        }

        case JO_SET_ADD: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue setv = vm->stack[vm->stack_len - 2];
            if (setv.tag != JV_SET || setv.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            bool inserted = false;
            JResult rc = j_set_add(s, setv, vm->stack[vm->stack_len - 1],
                                   &inserted);
            if (rc != JR_OK) return vm_error(s, cur_val, ip, rc);
            vm->stack_len -= 2;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_SET_REMOVE: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue setv = vm->stack[vm->stack_len - 2];
            if (setv.tag != JV_SET || setv.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            bool removed = false;
            JResult rc = j_set_remove(s, setv, vm->stack[vm->stack_len - 1],
                                      &removed);
            if (rc != JR_OK) return vm_error(s, cur_val, ip, rc);
            if (!removed) {
                return vm_error(s, cur_val, ip, JR_ERR_NOT_FOUND);
            }
            vm->stack_len -= 2;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_SET_CONTAINS: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue setv = vm->stack[vm->stack_len - 2];
            if (setv.tag != JV_SET || setv.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            bool found = false;
            JResult rc = j_set_contains(s, setv, vm->stack[vm->stack_len - 1],
                                        &found);
            if (rc != JR_OK) return vm_error(s, cur_val, ip, rc);
            vm->stack[vm->stack_len - 2] = j_value_bool(found);
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_SET_ITEMS: {
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue setv = vm->stack[vm->stack_len - 1];
            if (setv.tag != JV_SET || setv.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JValue arr = j_set_items(s, setv);
            vm->stack[vm->stack_len - 1] = arr;
            break;
        }

        case JO_LEN: {
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue x = vm->stack[vm->stack_len - 1];
            if (x.tag == JV_RANGE) {
                /* t4 append-only extension: exact arbitrary-precision Range
                 * length (JV_INT inside i64, canonical JV_BIGINT beyond).
                 * The String case below keeps its byte-length meaning; the
                 * language-level len(String) uses the str.len builtin. */
                if (x.as.ptr == NULL) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
                }
                vm->stack[vm->stack_len - 1] = j_range_len(s, x);
                vm_sync_stack_root(s, vm);
                break;
            }
            /* SI rule: dispatch on the tag first.  Non-pointer tags
             * (JV_INT / float / bool / null / ...) must never have their
             * payload read through as.ptr; a NULL pointer in one of the
             * five measurable tags stays a BAD_TAG error. */
            size_t len = 0;
            switch (x.tag) {
            case JV_ARRAY:
                if (x.as.ptr == NULL) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
                }
                len = ((JArray*)x.as.ptr)->len;
                break;
            case JV_TUPLE:
                if (x.as.ptr == NULL) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
                }
                len = ((JTuple*)x.as.ptr)->len;
                break;
            case JV_DICT:
                if (x.as.ptr == NULL) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
                }
                len = ((JDict*)x.as.ptr)->len;
                break;
            case JV_SET:
                if (x.as.ptr == NULL) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
                }
                len = ((JSet*)x.as.ptr)->len;
                break;
            case JV_STRING:
                if (x.as.ptr == NULL) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
                }
                len = ((JString*)x.as.ptr)->byte_len;
                break;
            default:
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            /* Lengths are structural counts: always the JV_INT immediate
             * (no allocation, no GC interaction). */
            JValue n = j_value_int((int64_t)len);
            vm->stack[vm->stack_len - 1] = n;
            break;
        }

        case JO_SEQ_CONTAINS: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue seq = vm->stack[vm->stack_len - 2];
            JValue x = vm->stack[vm->stack_len - 1];
            const JValue* items = NULL;
            size_t n = 0;
            /* Dispatch on the tag first: only pointer-bearing tags may have
             * as.ptr read (non-pointer operands must not touch the inactive
             * union member). */
            if (seq.tag == JV_ARRAY) {
                JArray* a = (JArray*)seq.as.ptr;
                if (a == NULL) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
                }
                items = a->items;
                n = a->len;
            } else if (seq.tag == JV_TUPLE) {
                JTuple* tp = (JTuple*)seq.as.ptr;
                if (tp == NULL) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
                }
                items = tp->items;
                n = tp->len;
            } else {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            bool found = false;
            for (size_t i = 0; i < n; ++i) {
                bool eq = false;
                JResult er = j_lang_value_eq(s, items[i], x, 0, &eq);
                if (er != JR_OK) return vm_error(s, cur_val, ip, er);
                if (eq) {
                    found = true;
                    break;
                }
            }
            vm->stack[vm->stack_len - 2] = j_value_bool(found);
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_STR_CONCAT: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue a = vm->stack[vm->stack_len - 2];
            JValue b = vm->stack[vm->stack_len - 1];
            if (a.tag != JV_STRING || b.tag != JV_STRING ||
                a.as.ptr == NULL || b.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JValue res = j_string_concat(s, a, b);
            vm->stack[vm->stack_len - 2] = res;
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_VALUE_EQ: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            bool eq = false;
            JResult er = j_lang_value_eq(s, vm->stack[vm->stack_len - 2],
                                         vm->stack[vm->stack_len - 1], 0,
                                         &eq);
            if (er != JR_OK) return vm_error(s, cur_val, ip, er);
            vm->stack[vm->stack_len - 2] = j_value_bool(eq);
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        /* ---- RN-I-A numeric opcodes (RN-H pass-through wrappers) ---- */

        case JO_DIV:
        case JO_FLOORDIV:
        case JO_MOD:
        case JO_POW: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue a = vm->stack[vm->stack_len - 2];
            JValue b = vm->stack[vm->stack_len - 1];
            if (!vm_numeric_value(a) || !vm_numeric_value(b)) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JValue res;
            if (j_value_is_int(a) && j_value_is_int(b)) {
                if (op == JO_DIV) {
                    /* int / int is true division on the frozen nearest-even
                     * doubles; the zero check happens before the division
                     * (mathematical zero -> DIV_ZERO in both
                     * representations; a nonzero integer never converts to
                     * 0.0). */
                    double y = j_bigint_to_double(s, b);
                    if (y == 0.0) {
                        return vm_error(s, cur_val, ip, JR_ERR_DIV_ZERO);
                    }
                    res = j_value_float(j_bigint_to_double(s, a) / y);
                } else {
                    JResult rc;
                    if (op == JO_FLOORDIV) {
                        rc = j_bigint_div(s, a, b, &res);
                    } else if (op == JO_MOD) {
                        rc = j_bigint_mod(s, a, b, &res);
                    } else {
                        rc = j_bigint_pow(s, a, b, &res);
                    }
                    if (rc != JR_OK) return vm_error(s, cur_val, ip, rc);
                }
            } else {
                double x = vm_to_double(s, a);
                double y = vm_to_double(s, b);
                if (op == JO_POW) {
                    res = j_value_float(pow(x, y));
                } else {
                    if (y == 0.0) {
                        return vm_error(s, cur_val, ip, JR_ERR_DIV_ZERO);
                    }
                    if (op == JO_DIV) {
                        res = j_value_float(x / y);
                    } else if (op == JO_FLOORDIV) {
                        res = j_value_float(floor(x / y));
                    } else {
                        res = j_value_float(x - y * floor(x / y));
                    }
                }
            }
            vm->stack[vm->stack_len - 2] = res;
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_BIT_AND:
        case JO_BIT_OR:
        case JO_BIT_XOR: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue a = vm->stack[vm->stack_len - 2];
            JValue b = vm->stack[vm->stack_len - 1];
            if (!j_value_is_int(a) || !j_value_is_int(b)) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JValue res;
            if (op == JO_BIT_AND) {
                res = j_bigint_and(s, a, b);
            } else if (op == JO_BIT_OR) {
                res = j_bigint_or(s, a, b);
            } else {
                res = j_bigint_xor(s, a, b);
            }
            vm->stack[vm->stack_len - 2] = res;
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_BIT_INV: {
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue a = vm->stack[vm->stack_len - 1];
            if (!j_value_is_int(a)) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            vm->stack[vm->stack_len - 1] = j_bigint_inv(s, a);
            break;
        }

        case JO_SHL:
        case JO_SHR: {
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue a = vm->stack[vm->stack_len - 2];
            JValue b = vm->stack[vm->stack_len - 1];
            if (!j_value_is_int(a) || !j_value_is_int(b)) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JValue res;
            JResult rc = (op == JO_SHL) ? j_bigint_shl(s, a, b, &res)
                                        : j_bigint_shr(s, a, b, &res);
            if (rc != JR_OK) return vm_error(s, cur_val, ip, rc);
            vm->stack[vm->stack_len - 2] = res;
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        /* ---- RN-I-A object / class / metadata opcodes ---- */

        case JO_NEW_OBJECT: {
            JValue c = cur->constants[arg];
            if (c.tag != JV_OBJECT || c.as.ptr == NULL ||
                ((JGcObject*)c.as.ptr)->kind != OBJ_CLASS) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_ENCODING);
            }
            JClass* cls = (JClass*)c.as.ptr;
            if (cls->is_abstract || cls->is_interface) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JValue obj = j_object_new(s, c);
            if (!vm_push(s, vm, obj)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;
        }

        case JO_GET_FIELD:
        case JO_SET_FIELD: {
            size_t need = (op == JO_GET_FIELD) ? 1 : 2;
            if (!vm_operands_at_least(vm, op_base, need)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue ov = vm->stack[vm->stack_len - need];
            if (ov.tag != JV_OBJECT || ov.as.ptr == NULL ||
                ((JGcObject*)ov.as.ptr)->kind != OBJ_OBJECT) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JObject* o = (JObject*)ov.as.ptr;
            if ((size_t)arg >= o->class->field_count) {
                return vm_error(s, cur_val, ip, JR_ERR_RANGE);
            }
            if (op == JO_GET_FIELD) {
                vm->stack[vm->stack_len - 1] = o->fields[arg];
            } else {
                o->fields[arg] = vm->stack[vm->stack_len - 1];
                vm->stack_len -= 2;
                vm_sync_stack_root(s, vm);
            }
            break;
        }

        case JO_IS_KIND: {
            JValue c = cur->constants[arg];
            bool c_is_class = c.tag == JV_OBJECT && c.as.ptr != NULL &&
                              ((JGcObject*)c.as.ptr)->kind == OBJ_CLASS;
            if (!(c.tag == JV_NULL || c_is_class)) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_ENCODING);
            }
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue v = vm->stack[vm->stack_len - 1];
            bool result = false;
            if (v.tag == JV_OBJECT && v.as.ptr != NULL &&
                ((JGcObject*)v.as.ptr)->kind == OBJ_OBJECT) {
                if (c.tag == JV_NULL) {
                    result = true;
                } else {
                    JObject* o = (JObject*)v.as.ptr;
                    JValue ocls;
                    ocls.tag = JV_OBJECT;
                    ocls.as.ptr = o->class;
                    result = j_class_is_kind(s, ocls, c);
                    if (!result && ((JClass*)c.as.ptr)->is_interface) {
                        result = j_class_implements(s, ocls, c);
                    }
                }
            } else if (v.tag == JV_OBJECT && v.as.ptr != NULL &&
                       ((JGcObject*)v.as.ptr)->kind == OBJ_THROWABLE) {
                /* Match/case batch 4: a throwable handle tests as an instance
                 * of an exception class (base chain included). Only exception
                 * class heads qualify: the JV_NULL wildcard and plain class
                 * heads stay false for throwables, preserving the frozen
                 * object-instance-only JO_IS_KIND contract anchors. */
                if (c.tag != JV_NULL &&
                    vm_class_is_exception_class((JClass*)c.as.ptr)) {
                    result = j_throwable_matches(s, v, c);
                }
            }
            vm->stack[vm->stack_len - 1] = j_value_bool(result);
            break;
        }

        case JO_HAS_TRAIT: {
            JValue c = cur->constants[arg];
            if (c.tag != JV_STRING || c.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_ENCODING);
            }
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue v = vm->stack[vm->stack_len - 1];
            bool result = false;
            if (v.tag == JV_OBJECT && v.as.ptr != NULL &&
                ((JGcObject*)v.as.ptr)->kind == OBJ_OBJECT) {
                JObject* o = (JObject*)v.as.ptr;
                for (const JClass* k = o->class; k != NULL && !result;
                     k = k->base) {
                    for (size_t i = 0; i < k->trait_count; ++i) {
                        JValue tn;
                        tn.tag = JV_STRING;
                        tn.as.ptr = k->trait_names[i];
                        if (j_string_equal(s, c, tn)) {
                            result = true;
                            break;
                        }
                    }
                }
            }
            vm->stack[vm->stack_len - 1] = j_value_bool(result);
            break;
        }

        case JO_GET_STATIC:
        case JO_SET_STATIC: {
            size_t need = (op == JO_GET_STATIC) ? 1 : 2;
            if (!vm_operands_at_least(vm, op_base, need)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue cv = vm->stack[vm->stack_len - need];
            if (cv.tag != JV_OBJECT || cv.as.ptr == NULL ||
                ((JGcObject*)cv.as.ptr)->kind != OBJ_CLASS) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JClass* cls = (JClass*)cv.as.ptr;
            if ((size_t)arg >= cls->static_count) {
                return vm_error(s, cur_val, ip, JR_ERR_RANGE);
            }
            if (op == JO_GET_STATIC) {
                vm->stack[vm->stack_len - 1] = cls->static_values[arg];
            } else {
                cls->static_values[arg] = vm->stack[vm->stack_len - 1];
                vm->stack_len -= 2;
                vm_sync_stack_root(s, vm);
            }
            break;
        }

        case JO_LOAD_METHOD:
        case JO_LOAD_SUPER: {
            JValue c = cur->constants[arg];
            if (c.tag != JV_STRING || c.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_ENCODING);
            }
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue recv = vm->stack[vm->stack_len - 1];
            if (recv.tag != JV_OBJECT || recv.as.ptr == NULL ||
                ((JGcObject*)recv.as.ptr)->kind != OBJ_OBJECT) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JValue start;
            if (op == JO_LOAD_METHOD) {
                start.tag = JV_OBJECT;
                start.as.ptr = ((JObject*)recv.as.ptr)->class;
            } else {
                if (cur->super_target.tag != JV_OBJECT ||
                    cur->super_target.as.ptr == NULL ||
                    ((JGcObject*)cur->super_target.as.ptr)->kind !=
                        OBJ_CLASS) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_STATE);
                }
                start = cur->super_target;
            }
            JValue fn = j_class_find_method(s, start, c);
            if (fn.tag == JV_NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_NOT_FOUND);
            }
            if (!(fn.tag == JV_FUNCTION ||
                  (fn.tag == JV_BYTECODE_FN && vm_handle_ok(fn)))) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JValue bm = j_lang_bound_method_new(s, fn, recv);
            vm->stack[vm->stack_len - 1] = bm;
            break;
        }

        case JO_GET_GLOBAL:
        case JO_SET_GLOBAL: {
            if (op == JO_SET_GLOBAL &&
                !vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue home = cur->home;
            if (home.tag != JV_OBJECT || home.as.ptr == NULL ||
                ((JGcObject*)home.as.ptr)->kind != OBJ_MODULE) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_STATE);
            }
            JModule* m = (JModule*)home.as.ptr;
            if ((size_t)arg >= m->global_count) {
                return vm_error(s, cur_val, ip, JR_ERR_RANGE);
            }
            if (op == JO_GET_GLOBAL) {
                if (!vm_push(s, vm, m->globals[arg])) {
                    return vm_error(s, cur_val, ip,
                                    JR_ERR_VM_STACK_OVERFLOW);
                }
            } else {
                m->globals[arg] = vm->stack[vm->stack_len - 1];
                vm->stack_len--;
                vm_sync_stack_root(s, vm);
            }
            break;
        }

        case JO_CALL_TUPLE: {
            size_t avail = vm->stack_len - op_base;
            /* [callee][leading args x argc][tail] needs argc + 2 slots. */
            if (avail < 2 || argc_call > avail - 2) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            size_t len_before = vm->stack_len;
            JValue tail = vm->stack[len_before - 1];
            size_t tail_len = 0;
            if (tail.tag == JV_ARRAY && tail.as.ptr != NULL) {
                tail_len = ((JArray*)tail.as.ptr)->len;
            } else if (tail.tag == JV_TUPLE && tail.as.ptr != NULL) {
                tail_len = ((JTuple*)tail.as.ptr)->len;
            } else {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            size_t callee_index = len_before - 2 - argc_call;
            /* The enlarged logical argument list replaces the tail slot and
             * grows into newly appended slots: [callee][leading][tail...]. */
            if (tail_len > SIZE_MAX - (len_before - 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            size_t final_len = len_before - 1 + tail_len;
            if (!vm_stack_reserve(s, vm, final_len)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            if (tail.tag == JV_ARRAY) {
                JArray* a = (JArray*)tail.as.ptr;
                for (size_t i = 0; i < tail_len; ++i) {
                    vm->stack[len_before - 1 + i] = a->items[i];
                }
            } else {
                JTuple* tp = (JTuple*)tail.as.ptr;
                for (size_t i = 0; i < tail_len; ++i) {
                    vm->stack[len_before - 1 + i] = tp->items[i];
                }
            }
            vm->stack_len = final_len;
            vm_sync_stack_root(s, vm);
            JResult cr = vm_call_dispatch(s, cur_val, ip, callee_index,
                                          argc_call + tail_len, out);
            if (cr != JR_OK) return cr;
            break;
        }

        case JO_RET: {
            JValue retval = j_value_null();
            if (vm->stack_len > op_base) {
                retval = vm->stack[vm->stack_len - 1];
                vm->stack_len--;
                vm_sync_stack_root(s, vm);
            }
            bool finished = false;
            JResult rr = vm_do_return(s, retval, out, &finished);
            if (rr != JR_OK) return vm_error(s, cur_val, ip, rr);
            if (finished) return JR_OK;
            break;
        }

        case JO_THROW: {
            if (vm->stack_len <= op_base) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue t = vm->stack[vm->stack_len - 1];
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            if (!j_value_is_throwable(t)) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JResult dr = vm_start_dispatch(s, t, out);
            if (dr != JR_OK) return dr;
            break;
        }

        case JO_END_FINALLY: {
            /* Exceptions v1 errata E-05: consume exactly this finally body's
             * suspended activation.  Compiler-emitted END_FINALLY carries the
             * fin_entry address as operand; 0 is the legacy top-activation
             * form used by hand-authored RN-D bytecode.  Inner finally bodies
             * that never pushed an activation simply fall through to their
             * action-dispatch code without touching an outer activation. */
            size_t aidx = 0;
            bool have = vm_act_top_for_frame(vm, fi, &aidx);
            bool matches = false;
            if (have) {
                if (arg == 0 || vm->acts[aidx].handler == (size_t)arg) {
                    matches = true;
                }
            }
            if (!matches) break;
            if (aidx != vm->act_len - 1) abort();
            uint32_t akind = vm->acts[aidx].kind;
            JValue aval = vm->act_values[aidx];
            size_t saved_frame = vm->acts[aidx].scan_frame;
            size_t saved_entry = vm->acts[aidx].scan_entry;
            size_t saved_ip = vm->acts[aidx].scan_ip;
            vm_act_pop(s, vm);
            vm->scan_frame = saved_frame;
            vm->scan_entry = saved_entry;
            vm->scan_ip = saved_ip;
            if (akind == VM_ACT_KIND_EXCEPTION) {
                JValue exv = aval;
                size_t root_mark = j_root_mark(s);
                j_root_push(s, &exv);
                JResult dr = vm_walk(s, exv, out);
                j_root_restore(s, root_mark);
                if (dr != JR_OK) return dr;
                break;
            }
            /* Suspended return: resume scanning the top frame's table from
             * scan_entry for another FINALLY covering the covered unit. */
            vm_act_sync_pending(s, vm);
            JBytecodeFunction* wf =
                (JBytecodeFunction*)vm->stack[base].as.ptr;
            size_t covered_ip = saved_ip;
            bool found = false;
            for (size_t k = saved_entry; k < wf->ex_count; ++k) {
                const JVmExEntry* e = &wf->ex_table[k];
                if ((size_t)e->start <= covered_ip &&
                    covered_ip < (size_t)e->end &&
                    e->kind == (uint32_t)JVX_FINALLY) {
                    vm->stack_len = op_base;
                    vm_sync_stack_root(s, vm);
                    vm_act_supersede_for_handler(s, vm, fi,
                                                 (size_t)e->handler);
                    vm_act_push(s, vm, fi, VM_ACT_KIND_RETURN, aval,
                                (size_t)e->handler, k + 1, covered_ip);
                    vm->frames[fi].ip = (size_t)e->handler;
                    vm_act_sync_all(s, vm);
                    found = true;
                    break;
                }
            }
            if (found) break;
            {
                bool finished = false;
                JResult rr = vm_complete_return(s, aval, out, &finished);
                if (rr != JR_OK) return vm_error(s, cur_val, ip, rr);
                if (finished) return JR_OK;
            }
            break;
        }

        case JO_CLEAR_PENDING: {
            /* Exceptions v1: discard the top frame's suspended exception /
             * return and idle the dispatch cursor. No stack effect, no
             * allocation, no GC trigger; exactly one step (already charged
             * before the switch). Only the current frame is affected. */
            vm_act_clear_frame(s, vm, fi);
            vm_act_sync_all(s, vm);
            break;
        }

        case JO_AWAIT: {
            /* RN-F section 6.1: checks in the frozen order. */
            if (vm->stack_len <= op_base) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JTask* self = vm->owner;
            if (self == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_STATE);
            }
            JValue targetv = vm->stack[vm->stack_len - 1];
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            if (targetv.tag != JV_TASK || targetv.as.ptr == NULL ||
                ((JGcObject*)targetv.as.ptr)->kind != OBJ_TASK) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JTask* target = (JTask*)targetv.as.ptr;
            if (target == self) {
                return vm_error(s, cur_val, ip, JR_ERR_DEADLOCK);
            }
            /* Cycle detection: walk the wait_target chain from the target. */
            {
                JTask* chain = target;
                for (size_t hops = 0;; ++hops) {
                    if (chain == self) {
                        return vm_error(s, cur_val, ip, JR_ERR_DEADLOCK);
                    }
                    if (chain->state != JT_WAITING) break;
                    if (chain->wait_target.tag != JV_TASK ||
                        chain->wait_target.as.ptr == NULL) {
                        break; /* defensive: WAITING always has a target */
                    }
                    if (hops >= ((size_t)1u << 24)) {
                        return vm_error(s, cur_val, ip, JR_ERR_DEADLOCK);
                    }
                    chain = (JTask*)chain->wait_target.as.ptr;
                }
            }
            if (target->state == JT_PENDING) {
                /* Auto-start: j_task_start semantics (append to FIFO tail). */
                task_enqueue_ready(s, targetv);
                target->state = JT_READY;
            }
            if (target->state == JT_COMPLETED) {
                /* Immediate delivery: t -> r. */
                if (!vm_push(s, vm, target->result)) {
                    return vm_error(s, cur_val, ip,
                                    JR_ERR_VM_STACK_OVERFLOW);
                }
                break;
            }
            if (target->state == JT_FAILED) {
                if (target->error == JR_ERR_UNCAUGHT) {
                    /* Re-inject the throwable at the await point. */
                    JResult dr = vm_start_dispatch(s, target->exception, out);
                    if (dr != JR_OK) return dr;
                    break;
                }
                /* Internal error codes never consult the exception table. */
                return vm_error(s, cur_val, ip, target->error);
            }
            if (target->state == JT_CANCELLED) {
                return vm_error(s, cur_val, ip, JR_ERR_CANCELLED);
            }
            /* Non-terminal target: register the waiter, remember the target
             * and take the snapshot. */
            {
                JValue selfv;
                selfv.tag = JV_TASK;
                selfv.as.ptr = self;
                task_waiter_append(s, targetv, selfv);
                self->wait_target = targetv;
            }
            VM_PROF_INC(s, task_suspensions);
            vm_snapshot_take(s, self);
            self->state = JT_WAITING;
            return VM_RESULT_SUSPENDED;
        }

        case JO_YIELD: {
            JTask* self = vm->owner;
            if (self == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_STATE);
            }
            JValue selfv;
            selfv.tag = JV_TASK;
            selfv.as.ptr = self;
            VM_PROF_INC(s, task_suspensions);
            vm_snapshot_take(s, self);
            task_enqueue_ready(s, selfv);
            self->state = JT_READY;
            self->resume_kind = JTRK_NONE;
            return VM_RESULT_SUSPENDED;
        }

        case JO_TUPLE_FROM_ARRAY: {
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue av = vm->stack[vm->stack_len - 1];
            if (av.tag != JV_ARRAY || av.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JArray* arr = (JArray*)av.as.ptr;
            JValue tup = j_tuple_new(s, arr->len == 0 ? NULL : &arr->items[0],
                                     arr->len);
            vm->stack[vm->stack_len - 1] = tup;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_IS_TAG: {
            /* Match/case batch 4: pure run-time tag predicate. Never fails
             * on any value tag; allocates nothing and cannot throw.
             * Closures batch 6 appends the scalar selectors 3 = int
             * (either int representation: JV_INT or JV_BIGINT),
             * 4 = float (JV_FLOAT), 5 = bool (JV_BOOL),
             * 6 = String (JV_STRING); 0..2 keep their original meaning. */
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue v = vm->stack[vm->stack_len - 1];
            static const JTag tags[7] = {
                JV_ARRAY, JV_TUPLE, JV_DICT, JV_BIGINT,
                JV_FLOAT, JV_BOOL, JV_STRING};
            if (arg > 6) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_ENCODING);
            }
            bool yes = (arg == 3) ? (v.tag == JV_INT || v.tag == JV_BIGINT)
                                  : (v.tag == tags[arg]);
            vm->stack[vm->stack_len - 1] = j_value_bool(yes);
            break;
        }

        case JO_GET_PENDING: {
            /* With/resource-cleanup batch 5: [] -> [pending_ex or null].
             * Read-only: does not touch pending_ex / pending_ret /
             * ret_pending / scan cursors or the activation stack; allocates
             * nothing, cannot throw a language exception, and is charged
             * exactly one step by the normal fetch loop.  The pushed value
             * lives on the operand stack and therefore participates in GC
             * rooting through the normal stack buffer root. */
            JValue pending = j_value_null();
            size_t aidx = 0;
            if (vm->frame_len > 0 &&
                vm_act_top_for_frame(vm, fi, &aidx)) {
                if (vm->acts[aidx].kind == VM_ACT_KIND_EXCEPTION) {
                    pending = vm->act_values[aidx];
                }
            }
            if (!vm_push(s, vm, pending)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            break;
        }

        /* ---- Closures batch 6 opcodes (append-only 0x4B..0x4E) ---- */

        case JO_IS_CALLABLE: {
            /* [v] -> [bool]. Pure predicate: allocates nothing and never
             * fails on any value tag. true iff v is one of the three
             * language callable representations. */
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue v = vm->stack[vm->stack_len - 1];
            bool yes = false;
            if (v.tag == JV_BYTECODE_FN) {
                yes = true;
            } else if (v.tag == JV_OBJECT && v.as.ptr != NULL) {
                uint32_t kind = ((JGcObject*)v.as.ptr)->kind;
                yes = (kind == OBJ_METHOD || kind == OBJ_CLOSURE);
            }
            vm->stack[vm->stack_len - 1] = j_value_bool(yes);
            break;
        }

        case JO_MAKE_CLOSURE: {
            /* [fn][caps_array] -> [closure]. */
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue fn = vm->stack[vm->stack_len - 2];
            JValue caps = vm->stack[vm->stack_len - 1];
            if (!vm_handle_ok(fn)) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            if (caps.tag != JV_ARRAY || caps.as.ptr == NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            JBytecodeFunction* cf = (JBytecodeFunction*)fn.as.ptr;
            if (!cf->validated) {
                JResult vr = j_vm_validate(s, fn);
                if (vr != JR_OK) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_ENCODING);
                }
            }
            {
                JArray* ca = (JArray*)caps.as.ptr;
                /* Defensive frame-layout check (arity + cap_count must fit
                 * into the lambda's local slots). */
                if (cf->arity > cf->local_count ||
                    ca->len > cf->local_count - cf->arity) {
                    return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
                }
            }
            /* Both operands stay on the stack (rooted) while
             * gc_alloc_object may run a stress collection. */
            JClosure* cl =
                (JClosure*)gc_alloc_object(s, OBJ_CLOSURE, sizeof(JClosure));
            cl->fn = fn;
            cl->captures = caps;
            {
                JValue clo;
                clo.tag = JV_OBJECT;
                clo.as.ptr = cl;
                vm->stack[vm->stack_len - 2] = clo;
            }
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        case JO_CALLABLE_ARITY: {
            /* [v] -> [int]: expected positional argument count for a
             * dynamic call (a bound method does not count its receiver). */
            if (!vm_operands_at_least(vm, op_base, 1)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue v = vm->stack[vm->stack_len - 1];
            size_t expected = 0;
            bool ok = false;
            if (v.tag == JV_BYTECODE_FN) {
                if (vm_handle_ok(v)) {
                    expected = ((JBytecodeFunction*)v.as.ptr)->arity;
                    ok = true;
                }
            } else if (v.tag == JV_OBJECT && v.as.ptr != NULL) {
                uint32_t kind = ((JGcObject*)v.as.ptr)->kind;
                if (kind == OBJ_METHOD) {
                    JBoundMethod* bm = (JBoundMethod*)v.as.ptr;
                    if (bm->fn.tag == JV_BYTECODE_FN && vm_handle_ok(bm->fn)) {
                        size_t a = ((JBytecodeFunction*)bm->fn.as.ptr)->arity;
                        if (a > 0) {
                            expected = a - 1;
                            ok = true;
                        }
                    }
                } else if (kind == OBJ_CLOSURE) {
                    JClosure* cl = (JClosure*)v.as.ptr;
                    if (cl->fn.tag == JV_BYTECODE_FN && vm_handle_ok(cl->fn)) {
                        expected = ((JBytecodeFunction*)cl->fn.as.ptr)->arity;
                        ok = true;
                    }
                }
            }
            if (!ok || expected > (size_t)INT64_MAX) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            /* Structural count: the JV_INT immediate, no allocation. */
            JValue cnt = j_bigint_from_i64(s, (int64_t)expected);
            vm->stack[vm->stack_len - 1] = cnt;
            break;
        }

        case JO_BIND_METHOD: {
            /* [receiver][fn] -> [bound method]. The statically resolved
             * function handle is bound directly; no class-table lookup. */
            if (!vm_operands_at_least(vm, op_base, 2)) {
                return vm_error(s, cur_val, ip, JR_ERR_VM_STACK_OVERFLOW);
            }
            JValue receiver = vm->stack[vm->stack_len - 2];
            JValue fn = vm->stack[vm->stack_len - 1];
            if (!vm_handle_ok(fn) || receiver.tag == JV_NULL) {
                return vm_error(s, cur_val, ip, JR_ERR_BAD_TAG);
            }
            /* j_lang_bound_method_new roots both inputs across its
             * allocation while the stack slots above keep them alive. */
            JValue bm = j_lang_bound_method_new(s, fn, receiver);
            vm->stack[vm->stack_len - 2] = bm;
            vm->stack_len--;
            vm_sync_stack_root(s, vm);
            break;
        }

        default:
            /* Unreachable for validated code; kept as a defensive error. */
            return vm_error(s, cur_val, ip, JR_ERR_BAD_ENCODING);
        }
    }
}

/* Fold this run's local instruction count into the JState counter with a
 * saturating add (INV-15).  The local counter can only wrap after 2^64
 * dispatched units inside a single vm_exec call, which is unreachable. */
static JResult vm_exec(JState* s, JValue* out) {
    uint64_t instructions = 0;
    JResult rc = vm_exec_loop(s, out, &instructions);
#if JADEER_VM_PROFILE_INST
    jprof_add_u64(&s->vm_profile.instructions, instructions);
#else
    (void)instructions;
#endif
    return rc;
}

JResult j_vm_task_slice(JState* s, JValue task, JValue* out) {
    if (s == NULL || out == NULL) abort();
    if (task.tag != JV_TASK || task.as.ptr == NULL) abort();
    JGcObject* header = (JGcObject*)task.as.ptr;
    if (header->kind != OBJ_TASK) abort();
    JTask* t = (JTask*)header;
    JVm* vm = &s->vm;
    if (t->state != JT_RUNNING) abort();
    if (vm->running) abort();

    if (t->snap == NULL) {
        /* First slice: the j_vm_run preflight sequence over the task's
         * entry function and arguments. */
        JValue fn;
        fn.tag = JV_BYTECODE_FN;
        fn.as.ptr = t->fn;
        JResult br = vm_begin(s, fn, t->args, t->argc);
        if (br != JR_OK) return br;
        vm->owner = t;
        JResult rc = vm_exec(s, out);
        if (rc == VM_RESULT_SUSPENDED) return JR_OK;
        return rc;
    }

    /* Resume slice: reverse transfer, then the 0-step delivery stage. */
    vm_restore(s, t);
    vm_set_error(vm, JR_OK, j_value_null(), 0, 0);
    {
        JResult dr = vm_resume_deliver(s, t, out);
        if (dr != JR_OK) return dr;
    }
    {
        JResult rc = vm_exec(s, out);
        if (rc == VM_RESULT_SUSPENDED) return JR_OK;
        return rc;
    }
}

JResult j_vm_run(JState* s, JValue fn, const JValue* args, size_t argc,
                 JValue* out) {
    if (s == NULL || out == NULL) abort();
    {
        JResult br = vm_begin(s, fn, args, argc);
        if (br != JR_OK) return br;
    }
    return vm_exec(s, out);
}

void j_vm_set_limits(JState* s, uint64_t max_steps, size_t max_depth,
                     size_t max_stack_slots) {
    if (s == NULL) abort();
    s->vm.max_steps = max_steps;
    s->vm.max_depth = max_depth;
    s->vm.max_stack_slots = max_stack_slots;
}

void j_vm_last_error(const JState* s, JVmErrorInfo* out) {
    if (s == NULL || out == NULL) abort();
    *out = s->vm.last_error;
}

/* ---- VM profiling (Phase 0, contract section 13.2) ---------------------- */

void j_vm_profile_stats(const JState* s, JVmProfileStats* out) {
    if (s == NULL || out == NULL) abort();
    *out = s->vm_profile;
}

void j_vm_profile_set_enabled(JState* s, bool enabled) {
    if (s == NULL) abort();
    s->vm_profile_enabled = enabled;
}

/* One line on stderr, fields in JVmProfileStats order.  The values are read
 * straight from the always-compiled JState counters; printing happens only
 * at teardown (j_rt_free) and only when explicitly enabled. */
void j_vm_profile_report(const JState* s) {
    const JVmProfileStats* p;
    if (s == NULL) abort();
    p = &s->vm_profile;
    fprintf(stderr,
            "VM-PROFILE instructions=%llu calls_method=%llu calls_super=%llu "
            "calls_function=%llu calls_bound=%llu calls_closure=%llu "
            "calls_native=%llu bound_methods_materialized=%llu "
            "frames_fast_pushed=%llu frames_slow_pushed=%llu "
            "frames_popped=%llu method_lookups=%llu "
            "method_lookup_probes=%llu method_lookup_misses=%llu "
            "intern_hits=%llu arg_shifts=%llu variadic_packs=%llu "
            "stack_reallocs=%llu frame_reallocs=%llu "
            "exceptions_dispatched=%llu task_suspensions=%llu "
            "frame_bind_mallocs=%llu frame_bind_malloc_bytes=%llu\n",
            (unsigned long long)p->instructions,
            (unsigned long long)p->calls_method,
            (unsigned long long)p->calls_super,
            (unsigned long long)p->calls_function,
            (unsigned long long)p->calls_bound,
            (unsigned long long)p->calls_closure,
            (unsigned long long)p->calls_native,
            (unsigned long long)p->bound_methods_materialized,
            (unsigned long long)p->frames_fast_pushed,
            (unsigned long long)p->frames_slow_pushed,
            (unsigned long long)p->frames_popped,
            (unsigned long long)p->method_lookups,
            (unsigned long long)p->method_lookup_probes,
            (unsigned long long)p->method_lookup_misses,
            (unsigned long long)p->intern_hits,
            (unsigned long long)p->arg_shifts,
            (unsigned long long)p->variadic_packs,
            (unsigned long long)p->stack_reallocs,
            (unsigned long long)p->frame_reallocs,
            (unsigned long long)p->exceptions_dispatched,
            (unsigned long long)p->task_suspensions,
            (unsigned long long)p->frame_bind_mallocs,
            (unsigned long long)p->frame_bind_malloc_bytes);
}
