/* Independent verification: VM-0 hand-written bytecode execution 閳? * arithmetic, locals/operand stack, branches/loops, comparisons/logic.
 *
 * Contract: docs/RUNTIME_NATIVE_VM_CORE_CONTRACT.md sections 4.2/4.4/5.3,
 * matrix rows VM-0-P-05..08. Built only on the public API. */
#include "vm0_check.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}


/* Native callback returning null (identity probes). */
static JResult vm0_native_null(JState* s, const JValue* args, size_t argc,
                               JValue* out) {
    (void)s; (void)args; (void)argc;
    *out = j_value_null();
    return JR_OK;
}

/* Program shape: push constant 0 (lhs), push constant 1 (rhs), apply a
 * binary opcode, return. Contract 4.4: rhs is popped first, i.e. the stack
 * holds [lhs][rhs] with rhs on top. */
static JValue vm0_bin_prog(JState* s, const char* name, JValue lhs, JValue rhs,
                           JOp op) {
    JValue k[2];
    k[0] = lhs;
    k[1] = rhs;
    uint32_t code[4];
    code[0] = vm0_u(JO_LOAD_CONST, 0);
    code[1] = vm0_u(JO_LOAD_CONST, 1);
    code[2] = vm0_u(op, 0);
    code[3] = vm0_u(JO_RET, 0);
    return vm0_fn(s, name, 0, 0, k, 2, code, 4);
}

/* Run a zero-arity function and hand back its return value. */
static JValue vm0_run0(JState* s, JValue fn) {
    JValue out;
    CHECK(j_vm_run(s, fn, NULL, 0, &out) == JR_OK);
    return out;
}

static void vm0_expect_big(JState* s, JValue out, const char* expected) {
    CHECK_C(j_value_is_int(out));
    CHECK_C(vm0_big_is(s, out, expected));
}

static void vm0_expect_bool(JValue out, bool expected) {
    if (!(out.tag == JV_BOOL && out.as.b == expected)) {
        fprintf(stderr, "BOOL MISMATCH: tag=%d got=%d expected=%d\n",
                (int)out.tag, (int)out.as.b, (int)expected);
    }
    CHECK_C(out.tag == JV_BOOL && out.as.b == expected);
}

static void vm0_expect_float(JValue out, double expected) {
    CHECK_C(out.tag == JV_FLOAT);
    CHECK_C(out.as.f == expected);
}

static void vm0_expect_null(JValue out) {
    CHECK_C(j_value_is_null(out));
}

/* ---- VM-0-P-05: BIGINT and FLOAT arithmetic ---- */

static void test_bigint_arithmetic(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* 999999999 + 1 crosses a 32-bit limb. */
    JValue r = vm0_run0(s, vm0_bin_prog(s, "add", vm0_big(s, "999999999"),
                                        vm0_big(s, "1"), JO_ADD));
    vm0_expect_big(s, r, "1000000000");

    /* 10^20 - 1 borrows across limbs. */
    r = vm0_run0(s, vm0_bin_prog(s, "sub", vm0_big(s, "100000000000000000000"),
                                 vm0_big(s, "1"), JO_SUB));
    vm0_expect_big(s, r, "99999999999999999999");

    /* >= 128-bit product: 2^64 * 2^64. */
    r = vm0_run0(s, vm0_bin_prog(s, "mul", vm0_big(s, "18446744073709551616"),
                                 vm0_big(s, "18446744073709551616"), JO_MUL));
    vm0_expect_big(s, r, "340282366920938463463374607431768211456");

    /* Negative operands: (-7) + (-5) = -12, (-7) - (-5) = -2. */
    r = vm0_run0(s, vm0_bin_prog(s, "negadd", vm0_big(s, "-7"),
                                 vm0_big(s, "-5"), JO_ADD));
    vm0_expect_big(s, r, "-12");
    r = vm0_run0(s, vm0_bin_prog(s, "negsub", vm0_big(s, "-7"),
                                 vm0_big(s, "-5"), JO_SUB));
    vm0_expect_big(s, r, "-2");

    /* Arithmetic results are normal-form language ints: equal by value
     * (2+3 == 5+0); a BigInt result would additionally be a fresh object,
     * while an i64-range result is the JV_INT immediate (no identity). */
    JValue sum1 = vm0_run0(s, vm0_bin_prog(s, "s1", vm0_big(s, "2"),
                                           vm0_big(s, "3"), JO_ADD));
    JValue sum2 = vm0_run0(s, vm0_bin_prog(s, "s2", vm0_big(s, "5"),
                                           vm0_big(s, "0"), JO_ADD));
    CHECK_C(j_value_equal(s, sum1, sum2));
    if (sum1.tag == JV_BIGINT) {
        CHECK_C(sum1.as.ptr != sum2.as.ptr);
    } else {
        CHECK_C(sum1.as.i == sum2.as.i);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_float_arithmetic(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue r = vm0_run0(s, vm0_bin_prog(s, "fadd", j_value_float(1.5),
                                        j_value_float(2.25), JO_ADD));
    vm0_expect_float(r, 3.75);
    r = vm0_run0(s, vm0_bin_prog(s, "fsub", j_value_float(10.5),
                                 j_value_float(4.25), JO_SUB));
    vm0_expect_float(r, 6.25);
    r = vm0_run0(s, vm0_bin_prog(s, "fmul", j_value_float(3.0),
                                 j_value_float(2.5), JO_MUL));
    vm0_expect_float(r, 7.5);

    /* IEEE specials propagate unchanged (contract 4.2 ADD row). */
    volatile double vf = 1.0;
    double inf = vf / vf - vf;   /* +Inf without compile-time division */
    inf = vf / (vf - vf);        /* 1.0 / 0.0 */
    r = vm0_run0(s, vm0_bin_prog(s, "finf", j_value_float(inf),
                                 j_value_float(1.0), JO_ADD));
    CHECK_C(r.tag == JV_FLOAT);
    CHECK_C(r.as.f > 0 && r.as.f == r.as.f);    /* +Inf, not NaN */
    double nan_v = (vf - vf) / (vf - vf);       /* 0.0 / 0.0 */
    r = vm0_run0(s, vm0_bin_prog(s, "fnan", j_value_float(nan_v),
                                 j_value_float(1.0), JO_ADD));
    CHECK_C(r.tag == JV_FLOAT);
    CHECK_C(r.as.f != r.as.f);                  /* NaN self-test */

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* Contract 4.4 frozen order: [lhs][rhs], rhs popped first. SUB is
 * non-commutative, so the result pins the order. */
static void test_operand_order(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue r = vm0_run0(s, vm0_bin_prog(s, "ord_sub", vm0_big_i64(s, 10),
                                        vm0_big_i64(s, 3), JO_SUB));
    vm0_expect_big(s, r, "7");                     /* 10 - 3, not 3 - 10 */
    r = vm0_run0(s, vm0_bin_prog(s, "ord_mul", vm0_big_i64(s, 6),
                                 vm0_big_i64(s, 7), JO_MUL));
    vm0_expect_big(s, r, "42");
    r = vm0_run0(s, vm0_bin_prog(s, "ord_lt", vm0_big_i64(s, 5),
                                 vm0_big_i64(s, 3), JO_CMP_LT));
    vm0_expect_bool(r, false);                  /* 5 < 3 is false */
    r = vm0_run0(s, vm0_bin_prog(s, "ord_lt2", vm0_big_i64(s, 3),
                                 vm0_big_i64(s, 5), JO_CMP_LT));
    vm0_expect_bool(r, true);                   /* 3 < 5 */
    r = vm0_run0(s, vm0_bin_prog(s, "ord_gt", vm0_big_i64(s, 5),
                                 vm0_big_i64(s, 3), JO_CMP_GT));
    vm0_expect_bool(r, true);                   /* 5 > 3 */
    r = vm0_run0(s, vm0_bin_prog(s, "ord_gt2", vm0_big_i64(s, 3),
                                 vm0_big_i64(s, 5), JO_CMP_GT));
    vm0_expect_bool(r, false);                  /* 3 > 5 */

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-06: locals, operand stack shuffling, returns ---- */

static void test_locals_and_args(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* STORE_LOCAL then LOAD_LOCAL reads the value back. */
    JValue k5[1];
    k5[0] = vm0_big_i64(s, 5);
    uint32_t c_store[4];
    c_store[0] = vm0_u(JO_LOAD_CONST, 0);
    c_store[1] = vm0_u(JO_STORE_LOCAL, 1);
    c_store[2] = vm0_u(JO_LOAD_LOCAL, 1);
    c_store[3] = vm0_u(JO_RET, 0);
    JValue fn = vm0_fn(s, "store", 0, 3, k5, 1, c_store, 4);
    vm0_expect_big(s, vm0_run0(s, fn), "5");

    /* Entry assembly: args land in locals [0, argc); untouched slots are
     * JV_NULL (contract 5.3). fn(a, b) with 4 slots: return local 1 (b). */
    JValue k1[1];
    k1[0] = vm0_big_i64(s, 1);
    uint32_t c_b[2];
    c_b[0] = vm0_u(JO_LOAD_LOCAL, 1);
    c_b[1] = vm0_u(JO_RET, 0);
    JValue fnb = vm0_fn(s, "getb", 2, 4, k1, 1, c_b, 2);
    {
        JValue args[2];
        args[0] = vm0_big_i64(s, 10);
        args[1] = vm0_big_i64(s, 20);
        JValue out;
        CHECK_C(j_vm_run(s, fnb, args, 2, &out) == JR_OK);
        vm0_expect_big(s, out, "20");
    }

    /* a + b through the operand stack. */
    uint32_t c_add[4];
    c_add[0] = vm0_u(JO_LOAD_LOCAL, 0);
    c_add[1] = vm0_u(JO_LOAD_LOCAL, 1);
    c_add[2] = vm0_u(JO_ADD, 0);
    c_add[3] = vm0_u(JO_RET, 0);
    JValue fadd = vm0_fn(s, "addab", 2, 2, NULL, 0, c_add, 4);
    {
        JValue args[2];
        args[0] = vm0_big(s, "11111111111111111111");
        args[1] = vm0_big(s, "1");
        JValue out;
        CHECK_C(j_vm_run(s, fadd, args, 2, &out) == JR_OK);
        vm0_expect_big(s, out, "11111111111111111112");
    }

    /* Untouched local slot (index 3 of 4) reads JV_NULL. */
    uint32_t c_l3[2];
    c_l3[0] = vm0_u(JO_LOAD_LOCAL, 3);
    c_l3[1] = vm0_u(JO_RET, 0);
    JValue fl3 = vm0_fn(s, "getl3", 1, 4, NULL, 0, c_l3, 2);
    {
        JValue args[1];
        args[0] = vm0_big_i64(s, 9);
        JValue out;
        CHECK_C(j_vm_run(s, fl3, args, 1, &out) == JR_OK);
        vm0_expect_null(out);
    }

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_stack_ops_and_returns(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* POP drops the top; the value below survives. */
    JValue k2[2];
    k2[0] = vm0_strz(s, "bottom");
    k2[1] = vm0_big_i64(s, 99);
    uint32_t c_pop[4];
    c_pop[0] = vm0_u(JO_LOAD_CONST, 0);
    c_pop[1] = vm0_u(JO_LOAD_CONST, 1);
    c_pop[2] = vm0_u(JO_POP, 0);
    c_pop[3] = vm0_u(JO_RET, 0);
    JValue fpop = vm0_fn(s, "pop", 0, 0, k2, 2, c_pop, 4);
    {
        JValue out = vm0_run0(s, fpop);
        CHECK_C(out.tag == JV_STRING && out.as.ptr == k2[0].as.ptr);
    }

    /* DUP duplicates the top; EQ on the pair is true. */
    uint32_t c_dup[4];
    c_dup[0] = vm0_u(JO_LOAD_CONST, 0);
    c_dup[1] = vm0_u(JO_DUP, 0);
    c_dup[2] = vm0_u(JO_EQ, 0);
    c_dup[3] = vm0_u(JO_RET, 0);
    JValue fdup = vm0_fn(s, "dupeq", 0, 0, k2, 2, c_dup, 4);
    vm0_expect_bool(vm0_run0(s, fdup), true);

    /* NOP executes as one instruction and changes nothing. */
    uint32_t c_nop[3];
    c_nop[0] = vm0_u(JO_LOAD_CONST, 1);
    c_nop[1] = vm0_u(JO_NOP, 0);
    c_nop[2] = vm0_u(JO_RET, 0);
    JValue fnop = vm0_fn(s, "nop", 0, 0, k2, 2, c_nop, 3);
    vm0_expect_big(s, vm0_run0(s, fnop), "99");

    /* Implicit end of code (ip reaches code_len) returns JV_NULL even with
     * values still on the operand stack (contract 5.4). */
    uint32_t c_impl[2];
    c_impl[0] = vm0_u(JO_LOAD_CONST, 1);
    c_impl[1] = vm0_u(JO_NOP, 0);
    JValue fimpl = vm0_fn(s, "impl", 0, 0, k2, 2, c_impl, 2);
    vm0_expect_null(vm0_run0(s, fimpl));

    /* RET with an empty operand area also returns JV_NULL. */
    uint32_t c_ret0[2];
    c_ret0[0] = vm0_u(JO_LOAD_NULL, 0);
    c_ret0[1] = vm0_u(JO_RET, 0);
    JValue fret0 = vm0_fn(s, "ret0", 0, 0, k2, 2, c_ret0, 2);
    vm0_expect_null(vm0_run0(s, fret0));

    /* LOAD_NULL / LOAD_TRUE / LOAD_FALSE literal pushes. */
    uint32_t c_lits[2];
    c_lits[0] = vm0_u(JO_LOAD_TRUE, 0);
    c_lits[1] = vm0_u(JO_RET, 0);
    JValue ftrue = vm0_fn(s, "ltrue", 0, 0, NULL, 0, c_lits, 2);
    vm0_expect_bool(vm0_run0(s, ftrue), true);
    c_lits[0] = vm0_u(JO_LOAD_FALSE, 0);
    JValue ffalse = vm0_fn(s, "lfalse", 0, 0, NULL, 0, c_lits, 2);
    vm0_expect_bool(vm0_run0(s, ffalse), false);
    c_lits[0] = vm0_u(JO_LOAD_NULL, 0);
    JValue fnull = vm0_fn(s, "lnull", 0, 0, NULL, 0, c_lits, 2);
    vm0_expect_null(vm0_run0(s, fnull));

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-07: branches and a backward-jump loop ---- */

static void test_branches(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* if (c) "then" else "else": LOAD c; JUMP_IF_FALSE 4; LOAD then; RET;
     * LOAD else; RET. */
    JValue arms[2];
    arms[0] = vm0_strz(s, "then-arm");
    arms[1] = vm0_strz(s, "else-arm");
    uint32_t c_if[6];
    c_if[0] = vm0_u(JO_LOAD_FALSE, 0);
    c_if[1] = vm0_u(JO_JUMP_IF_FALSE, 4);
    c_if[2] = vm0_u(JO_LOAD_CONST, 0);          /* then arm */
    c_if[3] = vm0_u(JO_RET, 0);
    c_if[4] = vm0_u(JO_LOAD_CONST, 1);          /* else arm */
    c_if[5] = vm0_u(JO_RET, 0);
    JValue fif_f = vm0_fn(s, "if_f", 0, 0, arms, 2, c_if, 6);
    {
        JValue out = vm0_run0(s, fif_f);
        CHECK_C(out.tag == JV_STRING && out.as.ptr == arms[1].as.ptr);
    }
    /* Same program with true falls through to the then arm. */
    c_if[0] = vm0_u(JO_LOAD_TRUE, 0);
    JValue fif_t = vm0_fn(s, "if_t", 0, 0, arms, 2, c_if, 6);
    {
        JValue out = vm0_run0(s, fif_t);
        CHECK_C(out.tag == JV_STRING && out.as.ptr == arms[0].as.ptr);
    }

    /* JUMP_IF_TRUE: true jumps, false falls through. */
    c_if[0] = vm0_u(JO_LOAD_TRUE, 0);
    c_if[1] = vm0_u(JO_JUMP_IF_TRUE, 4);
    JValue jit_t = vm0_fn(s, "jit_t", 0, 0, arms, 2, c_if, 6);
    {
        JValue out = vm0_run0(s, jit_t);
        CHECK_C(out.tag == JV_STRING && out.as.ptr == arms[1].as.ptr);
    }
    c_if[0] = vm0_u(JO_LOAD_FALSE, 0);
    JValue jit_f = vm0_fn(s, "jit_f", 0, 0, arms, 2, c_if, 6);
    {
        JValue out = vm0_run0(s, jit_f);
        CHECK_C(out.tag == JV_STRING && out.as.ptr == arms[0].as.ptr);
    }

    /* Plain JUMP skips an instruction. */
    uint32_t c_jump[4];
    c_jump[0] = vm0_u(JO_JUMP, 2);
    c_jump[1] = vm0_u(JO_LOAD_FALSE, 0);        /* skipped */
    c_jump[2] = vm0_u(JO_LOAD_TRUE, 0);
    c_jump[3] = vm0_u(JO_RET, 0);
    JValue fjump = vm0_fn(s, "jump", 0, 0, NULL, 0, c_jump, 4);
    vm0_expect_bool(vm0_run0(s, fjump), true);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_backward_loop_sum(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* sum = 0; for i in 1..10: sum += i  ->  55 (contract 4.2: loop = a
     * backward jump). locals: 0 = acc, 1 = i. */
    JValue k[3];
    k[0] = vm0_big_i64(s, 0);
    k[1] = vm0_big_i64(s, 1);
    k[2] = vm0_big_i64(s, 11);
    uint32_t code[19];
    size_t ci = 0;
    code[ci++] = vm0_u(JO_LOAD_CONST, 0);        /* 0  */
    code[ci++] = vm0_u(JO_STORE_LOCAL, 0);       /* 1  */
    code[ci++] = vm0_u(JO_LOAD_CONST, 1);        /* 2  */
    code[ci++] = vm0_u(JO_STORE_LOCAL, 1);       /* 3  */
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 1);        /* 4  loop head */
    code[ci++] = vm0_u(JO_LOAD_CONST, 2);        /* 5  */
    code[ci++] = vm0_u(JO_CMP_LT, 0);            /* 6  i < 11 */
    code[ci++] = vm0_u(JO_JUMP_IF_FALSE, 17);    /* 7  exit */
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 0);        /* 8  */
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 1);        /* 9  */
    code[ci++] = vm0_u(JO_ADD, 0);               /* 10 */
    code[ci++] = vm0_u(JO_STORE_LOCAL, 0);       /* 11 acc += i */
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 1);        /* 12 */
    code[ci++] = vm0_u(JO_LOAD_CONST, 1);        /* 13 */
    code[ci++] = vm0_u(JO_ADD, 0);               /* 14 */
    code[ci++] = vm0_u(JO_STORE_LOCAL, 1);       /* 15 i += 1 */
    code[ci++] = vm0_u(JO_JUMP, 4);              /* 16 backward edge */
    code[ci++] = vm0_u(JO_LOAD_LOCAL, 0);        /* 17 exit: push acc */
    code[ci++] = vm0_u(JO_RET, 0);               /* 18 */
    CHECK_C(ci == 19);

    JValue fn = vm0_fn(s, "sum1to10", 0, 2, k, 3, code, 19);
    vm0_expect_big(s, vm0_run0(s, fn), "55");

    /* Same loop shape over FLOAT constants (ADD/CMP_LT are tag-symmetric;
     * only the pool differs): 1.0 + 2.0 + 3.0 = 6.0. */
    JValue kf[3];
    kf[0] = j_value_float(0.0);
    kf[1] = j_value_float(1.0);
    kf[2] = j_value_float(4.0);
    JValue ffn = vm0_fn(s, "fsum", 0, 2, kf, 3, code, 19);
    vm0_expect_float(vm0_run0(s, ffn), 6.0);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* ---- VM-0-P-08: EQ matrix, CMP_LT/GT, NOT, composed <= ---- */

static JValue vm0_eq_prog(JState* s, const char* name, JValue a, JValue b) {
    return vm0_bin_prog(s, name, a, b, JO_EQ);
}

static void test_eq_matrix(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Scalars. */
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "e1", j_value_null(),
                                            j_value_null())), true);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "e2", j_value_null(),
                                            j_value_bool(false))), false);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "e3", j_value_bool(true),
                                            j_value_bool(true))), true);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "e4", j_value_bool(true),
                                            j_value_bool(false))), false);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "e5", j_value_float(1.5),
                                            j_value_float(1.5))), true);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "e6", vm0_big(s, "5"),
                                            vm0_big(s, "5"))), true);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "e7", vm0_big(s, "5"),
                                            vm0_big(s, "6"))), false);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "e8", vm0_strz(s, "ab"),
                                            vm0_strz(s, "ab"))), true);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "e9", vm0_strz(s, "ab"),
                                            vm0_strz(s, "abc"))), false);

    /* Cross-tag comparisons are false with no error (frozen j_value_equal
     * semantics; contract 4.2 EQ row). */
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "x1", vm0_big(s, "1"),
                                            j_value_float(1.0))), false);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "x2", vm0_strz(s, "s"),
                                            j_value_null())), false);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "x3", j_value_bool(true),
                                            vm0_big(s, "1"))), false);

    /* NaN never equals NaN, and does not equal 1.0. */
    volatile double vf = 1.0;
    double nan_v = (vf - vf) / (vf - vf);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "n1", j_value_float(nan_v),
                                            j_value_float(nan_v))), false);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "n2", j_value_float(nan_v),
                                            j_value_float(1.0))), false);

    /* Containers: identity equality, not structural. */
    JValue a1 = j_array_new(s);
    j_array_push(s, a1, vm0_big_i64(s, 1));
    JValue a2 = j_array_new(s);
    j_array_push(s, a2, vm0_big_i64(s, 1));
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "c1", a1, a1)), true);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "c2", a1, a2)), false);

    JValue items[2];
    items[0] = vm0_big_i64(s, 1);
    items[1] = j_value_bool(false);
    JValue t1 = j_tuple_new(s, items, 2);
    JValue t2 = j_tuple_new(s, items, 2);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "c3", t1, t1)), true);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "c4", t1, t2)), false);

    /* Function / callable / bytecode function / module: identity. */
    JValue nname = vm0_strz(s, "nf");
    JValue f1 = j_function_new(s, nname, 0, false, vm0_native_null);
    JValue f2 = j_function_new(s, nname, 0, false, vm0_native_null);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "f1", f1, f1)), true);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "f2", f1, f2)), false);

    JValue cb1 = j_callable_from_function(s, f1);
    JValue cb2 = j_callable_from_function(s, f1);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "b1", cb1, cb1)), true);
    /* Two wrappers around the same native function are distinct objects. */
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "b2", cb1, cb2)), false);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "b3", cb1, f1)), false);

    uint32_t ret1[1];
    ret1[0] = vm0_u(JO_RET, 0);
    JValue bc1 = vm0_fn(s, "bc", 0, 0, NULL, 0, ret1, 1);
    JValue bc2 = vm0_fn(s, "bc", 0, 0, NULL, 0, ret1, 1);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "v1", bc1, bc1)), true);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "v2", bc1, bc2)), false);

    JValue mname = vm0_strz(s, "mm");
    JValue md1 = j_vm_module_new(s, mname);
    JValue md2 = j_vm_module_new(s, mname);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "m1", md1, md1)), true);
    vm0_expect_bool(vm0_run0(s, vm0_eq_prog(s, "m2", md1, md2)), false);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static void test_cmp_matrix(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* BIGINT ordering, including negatives and equal values. */
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "lt1", vm0_big(s, "3"),
                                             vm0_big(s, "5"), JO_CMP_LT)),
                    true);
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "lt2", vm0_big(s, "5"),
                                             vm0_big(s, "3"), JO_CMP_LT)),
                    false);
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "lt3", vm0_big(s, "5"),
                                             vm0_big(s, "5"), JO_CMP_LT)),
                    false);
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "lt4", vm0_big(s, "-5"),
                                             vm0_big(s, "3"), JO_CMP_LT)),
                    true);
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "gt1", vm0_big(s, "5"),
                                             vm0_big(s, "3"), JO_CMP_GT)),
                    true);
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "gt2", vm0_big(s, "3"),
                                             vm0_big(s, "5"), JO_CMP_GT)),
                    false);
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "gt3", vm0_big(s, "5"),
                                             vm0_big(s, "5"), JO_CMP_GT)),
                    false);

    /* FLOAT ordering. */
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "flt", j_value_float(1.5),
                                             j_value_float(2.5), JO_CMP_LT)),
                    true);
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "fgt", j_value_float(2.5),
                                             j_value_float(2.5), JO_CMP_GT)),
                    false);

    /* STRING ordering uses byte order (j_string_cmp). */
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "slt", vm0_strz(s, "abc"),
                                             vm0_strz(s, "abd"), JO_CMP_LT)),
                    true);
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "slt2", vm0_strz(s, "abd"),
                                             vm0_strz(s, "abc"), JO_CMP_LT)),
                    false);
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "sgt", vm0_strz(s, "b"),
                                             vm0_strz(s, "a"), JO_CMP_GT)),
                    true);
    vm0_expect_bool(vm0_run0(s, vm0_bin_prog(s, "sgt2", vm0_strz(s, "abc"),
                                             vm0_strz(s, "abc"), JO_CMP_GT)),
                    false);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

static JValue vm0_not_prog(JState* s, JValue c) {
    JValue k[1];
    k[0] = c;
    uint32_t code[3];
    code[0] = vm0_u(JO_LOAD_CONST, 0);
    code[1] = vm0_u(JO_NOT, 0);
    code[2] = vm0_u(JO_RET, 0);
    return vm0_fn(s, "not", 0, 0, k, 1, code, 3);
}

static void test_not_and_le(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    vm0_expect_bool(vm0_run0(s, vm0_not_prog(s, j_value_bool(true))), false);
    vm0_expect_bool(vm0_run0(s, vm0_not_prog(s, j_value_bool(false))), true);
    /* Double negation round-trips. */
    JValue k1[1];
    k1[0] = j_value_bool(true);
    uint32_t dcode[4];
    dcode[0] = vm0_u(JO_LOAD_CONST, 0);
    dcode[1] = vm0_u(JO_NOT, 0);
    dcode[2] = vm0_u(JO_NOT, 0);
    dcode[3] = vm0_u(JO_RET, 0);
    JValue fdouble = vm0_fn(s, "notnot", 0, 0, k1, 1, dcode, 4);
    vm0_expect_bool(vm0_run0(s, fdouble), true);

    /* a <= b composed per contract 4.2 completeness note: push a, push b,
     * CMP_GT (lhs=a > rhs=b per contract 4.4 pop order), NOT. */
    JValue le[2];
    le[0] = vm0_big_i64(s, 5);                   /* lhs = a */
    le[1] = vm0_big_i64(s, 5);                   /* rhs = b */
    uint32_t lcode[5];
    lcode[0] = vm0_u(JO_LOAD_CONST, 0);          /* a (pushed first) */
    lcode[1] = vm0_u(JO_LOAD_CONST, 1);          /* b */
    lcode[2] = vm0_u(JO_CMP_GT, 0);              /* a > b */
    lcode[3] = vm0_u(JO_NOT, 0);                 /* !(a > b) == a <= b */
    lcode[4] = vm0_u(JO_RET, 0);
    JValue fle = vm0_fn(s, "le", 0, 0, le, 2, lcode, 5);
    vm0_expect_bool(vm0_run0(s, fle), true);     /* 5 <= 5 */

    le[0] = vm0_big_i64(s, 3);                   /* a */
    le[1] = vm0_big_i64(s, 5);                   /* b */
    JValue fle2 = vm0_fn(s, "le2", 0, 0, le, 2, lcode, 5);
    vm0_expect_bool(vm0_run0(s, fle2), true);    /* 3 <= 5 */

    le[0] = vm0_big_i64(s, 7);                   /* a */
    le[1] = vm0_big_i64(s, 5);                   /* b */
    JValue fle3 = vm0_fn(s, "le3", 0, 0, le, 2, lcode, 5);
    vm0_expect_bool(vm0_run0(s, fle3), false);   /* 7 <= 5 is false */

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    printf("exec: bigint_arithmetic\n"); test_bigint_arithmetic();
    printf("exec: float_arithmetic\n"); test_float_arithmetic();
    printf("exec: operand_order\n"); test_operand_order();
    printf("exec: locals_and_args\n"); test_locals_and_args();
    printf("exec: stack_ops_and_returns\n"); test_stack_ops_and_returns();
    printf("exec: branches\n"); test_branches();
    printf("exec: backward_loop_sum\n"); test_backward_loop_sum();
    printf("exec: eq_matrix\n"); test_eq_matrix();
    printf("exec: cmp_matrix\n"); test_cmp_matrix();
    printf("exec: not_and_le\n"); test_not_and_le();
    return vm0_report("test_vm0_exec");
}
