/* Independent verification: RN-I-A numeric opcodes (DIV/FLOORDIV/MOD/POW
 * RN-H channeling, BIT_AND/OR/XOR/INV, SHL/SHR) and the j_bigint_to_double
 * bridge.
 *
 * Contract: docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md section 4 and
 * matrix rows RN-I-A-P-29..33 / RN-I-A-N-15. */
#include "rnia_check.h"

#include <math.h>

/* Build [lhs][rhs] op RET with a two-slot constant pool. */
static JValue rnia_bin_prog(JState* s, const char* name, JValue lhs,
                            JValue rhs, JOp op) {
    JValue k[2];
    k[0] = lhs;
    k[1] = rhs;
    uint32_t code[4];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(JO_LOAD_CONST, 1);
    code[2] = rnia_u(op, 0);
    code[3] = rnia_u(JO_RET, 0);
    return rnia_fn(s, name, 0, 0, k, 2, code, 4);
}

static JValue rnia_un_prog(JState* s, const char* name, JValue a, JOp op) {
    JValue k[1];
    k[0] = a;
    uint32_t code[3];
    code[0] = rnia_u(JO_LOAD_CONST, 0);
    code[1] = rnia_u(op, 0);
    code[2] = rnia_u(JO_RET, 0);
    return rnia_fn(s, name, 0, 0, k, 1, code, 3);
}

/* Rooted BIGINT,BIGINT program builders (JADEER_AUTO_GC GC-S-1/S-3): the
 * first fresh operand would otherwise be swept by the second allocation
 * before the program roots the constant slots. */
static JValue rnia_bin_prog_i64(JState* s, const char* name, int64_t a,
                                int64_t b, JOp op) {
    size_t mark = j_root_mark(s);
    JValue lhs = rnia_big_i64(s, a);
    j_root_push(s, &lhs);
    JValue rhs = rnia_big_i64(s, b);
    j_root_push(s, &rhs);
    JValue fn = rnia_bin_prog(s, name, lhs, rhs, op);
    j_root_restore(s, mark);
    return fn;
}

static JValue rnia_bin_prog_ibig(JState* s, const char* name, int64_t a,
                                 const char* b, JOp op) {
    size_t mark = j_root_mark(s);
    JValue lhs = rnia_big_i64(s, a);
    j_root_push(s, &lhs);
    JValue rhs = rnia_big(s, b);
    j_root_push(s, &rhs);
    JValue fn = rnia_bin_prog(s, name, lhs, rhs, op);
    j_root_restore(s, mark);
    return fn;
}

/* ---- RN-I-A-P-29: DIV semantics ---- */

static void test_p29_div(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Float pair. */
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "div_f",
                                                 j_value_float(7.5),
                                                 j_value_float(2.5),
                                                 JO_DIV)),
                      3.0);

    /* BIGINT pair -> FLOAT via the to_double bridge (exact public
     * comparison against the same bridge). */
    {
        JValue a = rnia_big(s, "10000000000000000000000000000000000000000");
        j_root_push(s, &a);
        JValue b = rnia_big(s, "3");
        j_root_push(s, &b);
        JValue r = rnia_run0(s, rnia_bin_prog(s, "div_big", a, b, JO_DIV));
        CHECK_C(r.tag == JV_FLOAT);
        CHECK_C(r.as.f == j_bigint_to_double(s, a) /
                           j_bigint_to_double(s, b));
    }

    /* Signs; mixed promotion BIGINT -> FLOAT only. */
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "div_neg",
                                                 rnia_big_i64(s, -7),
                                                 rnia_big_i64(s, 2),
                                                 JO_DIV)),
                      -3.5);
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "div_mix1",
                                                 rnia_big_i64(s, 7),
                                                 j_value_float(2.0),
                                                 JO_DIV)),
                      3.5);
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "div_mix2",
                                                 j_value_float(7.0),
                                                 rnia_big_i64(s, 2),
                                                 JO_DIV)),
                      3.5);

    /* Zero divisors -> DIV_ZERO (both channels), zero side effects. */
    {
        JValue fn = rnia_bin_prog_i64(s, "div_bz", 5, 0, JO_DIV);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_DIV_ZERO);
        CHECK_C(err.ip == 2);
        rnia_vm_idle(s);
        fn = rnia_bin_prog(s, "div_fz", j_value_float(1.0),
                           j_value_float(0.0), JO_DIV);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_DIV_ZERO);
        rnia_vm_idle(s);
        fn = rnia_bin_prog(s, "div_fnz", j_value_float(1.0),
                           j_value_float(-0.0), JO_DIV);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_DIV_ZERO);
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-30: FLOORDIV/MOD floor semantics ---- */

static void test_p30_floordiv_mod(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* BIGINT floor: 7//-2==-4, -7//2==-4; remainder sign follows the
     * divisor (7%-2==-1, -7%2==-1); exact cases. */
    {
        JValue r = rnia_run0(s, rnia_bin_prog_i64(s, "fd1", 7, -2,
                                                  JO_FLOORDIV));
        rnia_expect_big_i64(s, r, -4);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "fd2", -7, 2, JO_FLOORDIV));
        rnia_expect_big_i64(s, r, -4);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "md1", 7, -2, JO_MOD));
        rnia_expect_big_i64(s, r, -1);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "md2", -7, 2, JO_MOD));
        rnia_expect_big_i64(s, r, 1);            /* sign follows the +2
                                                    divisor (floor: -7%2==1) */
        r = rnia_run0(s, rnia_bin_prog_i64(s, "fd3", 6, 3, JO_FLOORDIV));
        rnia_expect_big_i64(s, r, 2);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "md3", 6, 3, JO_MOD));
        rnia_expect_big_i64(s, r, 0);
        /* Floor identity: a == b*q + r holds (7 == -2*-4 + -1). */
    }

    /* FLOAT channels: floor(x/y) and x - y*floor(x/y). */
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "ffd1",
                                                 j_value_float(7.5),
                                                 j_value_float(2.0),
                                                 JO_FLOORDIV)),
                      3.0);
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "ffd2",
                                                 j_value_float(-7.5),
                                                 j_value_float(2.0),
                                                 JO_FLOORDIV)),
                      -4.0);
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "fmd1",
                                                 j_value_float(7.5),
                                                 j_value_float(2.0),
                                                 JO_MOD)),
                      1.5);
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "fmd2",
                                                 j_value_float(-7.5),
                                                 j_value_float(2.0),
                                                 JO_MOD)),
                      0.5);
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "fmd3",
                                                 j_value_float(7.5),
                                                 j_value_float(-2.0),
                                                 JO_MOD)),
                      -0.5);

    /* Mixed promotion. */
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "fmd4",
                                                 rnia_big_i64(s, 7),
                                                 j_value_float(2.0),
                                                 JO_FLOORDIV)),
                      3.0);
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "fmd5",
                                                 j_value_float(7.0),
                                                 rnia_big_i64(s, -2),
                                                 JO_MOD)),
                      -1.0);

    /* Float zero divisor -> DIV_ZERO; BIGINT zero divisor too. */
    {
        JValue fn = rnia_bin_prog(s, "ffd_z", j_value_float(1.0),
                                  j_value_float(0.0), JO_FLOORDIV);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_DIV_ZERO);
        fn = rnia_bin_prog(s, "fmd_z", j_value_float(1.0),
                           j_value_float(0.0), JO_MOD);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_DIV_ZERO);
        fn = rnia_bin_prog_i64(s, "bfd_z", 9, 0, JO_FLOORDIV);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_DIV_ZERO);
        fn = rnia_bin_prog_i64(s, "bmd_z", 9, 0, JO_MOD);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_DIV_ZERO);
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-31: POW semantics ---- */

static void test_p31_pow(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* 0**0 == 1; positive BIGINT powers stay BIGINT. */
    {
        JValue r = rnia_run0(s, rnia_bin_prog_i64(s, "pw0", 0, 0, JO_POW));
        rnia_expect_big_i64(s, r, 1);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "pw1", 2, 10, JO_POW));
        rnia_expect_big_i64(s, r, 1024);
    }

    /* Negative exponent -> BAD_VALUE (BIGINT pair). */
    {
        JValue fn = rnia_bin_prog_i64(s, "pw_neg", 2, -1, JO_POW);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_VALUE);
        CHECK_C(err.ip == 2);
        rnia_vm_idle(s);
    }

    /* Magnitude pre-check -> RANGE. */
    {
        JValue fn = rnia_bin_prog(s, "pw_range", rnia_big_i64(s, 2),
                                  rnia_big(s, "4000000000"), JO_POW);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_RANGE);
        rnia_vm_idle(s);
    }

    /* FLOAT channels: pow() semantics incl. NaN propagation and negative
     * base with fractional exponent. */
    {
        JValue r = rnia_run0(s, rnia_bin_prog(s, "pwf1", j_value_float(2.0),
                                              j_value_float(0.5), JO_POW));
        rnia_expect_float(r, 1.4142135623730951);
        r = rnia_run0(s, rnia_bin_prog(s, "pwf2", j_value_float(3.5),
                                       j_value_float(0.0), JO_POW));
        rnia_expect_float(r, 1.0);
        volatile double vf = 1.0;
        double nan_v = (vf - vf) / (vf - vf);
        r = rnia_run0(s, rnia_bin_prog(s, "pwf3", j_value_float(nan_v),
                                       j_value_float(1.0), JO_POW));
        CHECK_C(r.tag == JV_FLOAT && r.as.f != r.as.f);
        r = rnia_run0(s, rnia_bin_prog(s, "pwf4", j_value_float(-8.0),
                                       j_value_float(1.0 / 3.0), JO_POW));
        CHECK_C(r.tag == JV_FLOAT && r.as.f != r.as.f);
        r = rnia_run0(s, rnia_bin_prog(s, "pwf5", j_value_float(2.0),
                                       j_value_float(nan_v), JO_POW));
        CHECK_C(r.tag == JV_FLOAT && r.as.f != r.as.f);
    }

    /* Mixed: BIGINT base, FLOAT exponent -> FLOAT. */
    rnia_expect_float(rnia_run0(s, rnia_bin_prog(s, "pwmix",
                                                 rnia_big_i64(s, 2),
                                                 j_value_float(0.5),
                                                 JO_POW)),
                      1.4142135623730951);

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-32: bit ops and shifts ---- */

static void test_p32_bits_shifts(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Two's-complement semantics with sign rules. */
    {
        JValue r = rnia_run0(s, rnia_bin_prog_i64(s, "and1", -8, 12,
                                                  JO_BIT_AND));
        rnia_expect_big_i64(s, r, 8);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "or1", -8, 12, JO_BIT_OR));
        rnia_expect_big_i64(s, r, -4);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "xor1", -8, 12, JO_BIT_XOR));
        rnia_expect_big_i64(s, r, -12);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "and2", 6, 12, JO_BIT_AND));
        rnia_expect_big_i64(s, r, 4);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "or2", 6, 12, JO_BIT_OR));
        rnia_expect_big_i64(s, r, 14);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "xor2", 6, 12, JO_BIT_XOR));
        rnia_expect_big_i64(s, r, 10);
        /* inv(x) == -x-1. */
        r = rnia_run0(s, rnia_un_prog(s, "inv1", rnia_big_i64(s, -8),
                                      JO_BIT_INV));
        rnia_expect_big_i64(s, r, 7);
        r = rnia_run0(s, rnia_un_prog(s, "inv0", rnia_big_i64(s, 0),
                                      JO_BIT_INV));
        rnia_expect_big_i64(s, r, -1);
        /* Alias safety: the same handle as both operands. */
        r = rnia_run0(s, rnia_bin_prog_i64(s, "alias", 5, 5, JO_BIT_AND));
        rnia_expect_big_i64(s, r, 5);
    }

    /* Shifts: exact big shift, floor right shift on negatives, large-count
     * convergence. */
    {
        JValue r = rnia_run0(s, rnia_bin_prog_i64(s, "shl1", 1, 100,
                                                  JO_SHL));
        rnia_expect_big(s, r, "1267650600228229401496703205376");
        r = rnia_run0(s, rnia_bin_prog_i64(s, "shr1", -7, 1, JO_SHR));
        rnia_expect_big_i64(s, r, -4);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "shr2", 7, 1, JO_SHR));
        rnia_expect_big_i64(s, r, 3);
        r = rnia_run0(s, rnia_bin_prog_ibig(s, "shr3", 5, "100000",
                                            JO_SHR));
        rnia_expect_big_i64(s, r, 0);
        r = rnia_run0(s, rnia_bin_prog_ibig(s, "shr4", -5, "100000",
                                            JO_SHR));
        rnia_expect_big_i64(s, r, -1);
        r = rnia_run0(s, rnia_bin_prog_i64(s, "shl0", 3, 0, JO_SHL));
        rnia_expect_big_i64(s, r, 3);
        /* 0 << huge succeeds (a == 0 fast path). */
        r = rnia_run0(s, rnia_bin_prog_ibig(s, "shl_zero", 0, "4000000000",
                                            JO_SHL));
        rnia_expect_big_i64(s, r, 0);
    }

    /* Negative counts -> BAD_VALUE; SHL magnitude -> RANGE. */
    {
        JValue fn = rnia_bin_prog_i64(s, "shl_neg", 1, -1, JO_SHL);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_VALUE);
        CHECK_C(err.ip == 2);
        fn = rnia_bin_prog_i64(s, "shr_neg", 1, -1, JO_SHR);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_VALUE);
        fn = rnia_bin_prog_ibig(s, "shl_range", 1, "4000000000", JO_SHL);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_RANGE);
        rnia_vm_idle(s);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-P-33: j_bigint_to_double bridge ---- */

static void test_p33_to_double(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* Zero maps to +0.0 (no negative zero concept). */
    {
        JValue z = rnia_big_i64(s, 0);
        double d = j_bigint_to_double(s, z);
        CHECK_C(d == 0.0);
        CHECK_C(1.0 / d > 0.0);                  /* +0, not -0 */
        double dz = j_bigint_to_double(s, rnia_big(s, "-0"));
        CHECK_C(dz == 0.0);
        CHECK_C(1.0 / dz > 0.0);
    }

    /* Small integers exact. */
    CHECK_C(j_bigint_to_double(s, rnia_big_i64(s, 5)) == 5.0);
    CHECK_C(j_bigint_to_double(s, rnia_big_i64(s, -7)) == -7.0);
    CHECK_C(j_bigint_to_double(s, rnia_big(s, "9007199254740992")) ==
            9007199254740992.0);                 /* 2^53 exact */
    CHECK_C(j_bigint_to_double(s, rnia_big(s, "-9007199254740992")) ==
            -9007199254740992.0);
    CHECK_C(j_bigint_to_double(s, rnia_big(s, "1000000000000000000000000000000"))
            == 1e30);                            /* exactly representable */

    /* Rounding: 2^64 + 1 rounds to nearest-even (2^64). */
    CHECK_C(j_bigint_to_double(s, rnia_big(s, "18446744073709551617")) ==
            18446744073709551616.0);

    /* Overflow -> +-Inf. */
    {
        JValue huge = rnia_big(s,
            "10000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000000000000");
        CHECK_C(j_bigint_to_double(s, huge) ==
                (double)INFINITY);
        /* Negate via the VM SUB channel-free host API: parse minus. */
        JValue neg = rnia_big(s,
            "-10000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000000000000000000"
            "00000000000000000000000000000000000000000000000000000");
        CHECK_C(j_bigint_to_double(s, neg) ==
                -(double)INFINITY);
    }

    /* No allocation, no failure: repeated calls agree. */
    {
        JValue v = rnia_big(s, "123456789012345678901234567890");
        double d1 = j_bigint_to_double(s, v);
        double d2 = j_bigint_to_double(s, v);
        CHECK_C(d1 == d2);
    }

    rnia_state_free(s, mark);
}

/* ---- RN-I-A-N-15: non-numeric operands -> BAD_TAG ---- */

static void test_n15_bad_tags(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    /* bool is not numeric (SPEC 3.7): bit ops reject it. */
    {
        JValue fn = rnia_bin_prog(s, "bit_bool", j_value_bool(true),
                                  j_value_bool(false), JO_BIT_AND);
        JVmErrorInfo err = rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        CHECK_C(err.ip == 2);
        fn = rnia_bin_prog(s, "bit_bf", j_value_bool(true),
                           j_value_float(1.0), JO_BIT_OR);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        fn = rnia_un_prog(s, "inv_float", j_value_float(1.0), JO_BIT_INV);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        rnia_vm_idle(s);
    }

    /* Strings reject DIV/FLOORDIV/MOD/POW. */
    {
        JValue sa = rnia_strz(s, "a");
        j_root_push(s, &sa);
        JValue sb = rnia_strz(s, "b");
        j_root_push(s, &sb);
        JOp ops[4] = {JO_DIV, JO_FLOORDIV, JO_MOD, JO_POW};
        static const char* const names[4] = {"dvs", "fds", "mds", "pws"};
        for (int i = 0; i < 4; ++i) {
            JValue fn = rnia_bin_prog(s, names[i], sa, sb, ops[i]);
            rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
            rnia_vm_idle(s);
        }
    }

    /* ADD on strings stays BAD_TAG: concatenation is STR_CONCAT only. */
    {
        size_t bmark = j_root_mark(s);
        JValue sa = rnia_strz(s, "a");
        j_root_push(s, &sa);
        JValue sb = rnia_strz(s, "b");
        j_root_push(s, &sb);
        JValue fn = rnia_bin_prog(s, "addstr", sa, sb, JO_ADD);
        rnia_run_err(s, fn, NULL, 0, JR_ERR_BAD_TAG);
        rnia_vm_idle(s);
        j_root_restore(s, bmark);
    }

    rnia_state_free(s, mark);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    printf("rnia arith: p29_div\n"); test_p29_div();
    printf("rnia arith: p30_floordiv_mod\n"); test_p30_floordiv_mod();
    printf("rnia arith: p31_pow\n"); test_p31_pow();
    printf("rnia arith: p32_bits_shifts\n"); test_p32_bits_shifts();
    printf("rnia arith: p33_to_double\n"); test_p33_to_double();
    printf("rnia arith: n15_bad_tags\n"); test_n15_bad_tags();
    return rnia_report("test_rnia_arith");
}
