/* Closures batch 6 native tests: calling closures (JO_CALL dispatch of
 * OBJ_CLOSURE, vm_call_dispatch), capture cells and GC stress/leaks.
 *
 * Contract: docs/JADEER_CLOSURES_CONTRACT.md sections 6.1, 6.2, 6.5.
 * Covers: capture slots written after the parameters ([0..arity) params,
 * [arity..arity+captures.len) cells), shared cells between closures,
 * per-frame cells, multi-capture lambdas, mutation seen by the outer frame,
 * closure recursion through a captured self cell, arity error paths (body
 * not executed), validation of an unvalidated target fn, defensive
 * local_count / captures checks, exceptions propagating through a closure
 * frame into a caller handler, the CALL_TUPLE path, GC stress, a closure
 * cycle reclaimed after roots are dropped, churn without leaks, and the
 * bound-method call path staying untouched. */
#include "closure_test_helpers.h"

_Static_assert(JO_CALL == 0x13 && JO_MAKE_CLOSURE == 0x4C &&
                   JO_IS_CALLABLE == 0x4B && JO_BIND_METHOD == 0x4E,
               "opcode values");
_Static_assert(OBJ_CLOSURE == 16 && OBJ_METHOD == 15,
               "object kind values");

static JValue g_keep[2048];
static size_t g_keep_n = 0;

static JValue keep(JState* s, JValue v) {
    CHECK(g_keep_n < sizeof(g_keep) / sizeof(g_keep[0]));
    g_keep[g_keep_n] = v;
    j_root_push(s, &g_keep[g_keep_n]);
    g_keep_n++;
    return v;
}

/* driver: LOAD_CONST closure; LOAD_CONST arg; CALL 1; RET */
static JResult run_call1(JState* s, JValue closure, JValue arg, JValue* out) {
    JValue k[2];
    uint32_t code[4];
    JValue driver;
    size_t mark = j_root_mark(s);
    JResult rc;
    j_root_push(s, &closure);
    j_root_push(s, &arg);
    k[0] = closure;
    k[1] = arg;
    code[0] = cu(JO_LOAD_CONST, 0);
    code[1] = cu(JO_LOAD_CONST, 1);
    code[2] = cu(JO_CALL, 1);
    code[3] = cu(JO_RET, 0);
    driver = cfn(s, "closure-call-driver", 0, 0, k, 2, code, 4);
    *out = j_value_null();
    rc = j_vm_run(s, driver, NULL, 0, out);
    j_root_restore(s, mark);
    return rc;
}

static void check_int(JState* s, JValue v, int64_t want) {
    int64_t got = 0;
    /* Closure results are language ints in normal form (JV_INT immediate
     * when inside int64). */
    CHECK(j_value_is_int(v));
    CHECK(j_bigint_to_i64(s, v, &got) == JR_OK);
    if (got != want) {
        fprintf(stderr, "int mismatch: got %lld want %lld\n",
                (long long)got, (long long)want);
        exit(1);
    }
}

/* ---- lambda bytecode shapes used by the tests ------------------------- */

/* arity 1, locals [x, cell]: return cell[0] */
static JValue lam_read(JState* s, const char* name) {
    JValue k[1];
    uint32_t code[4];
    k[0] = j_bigint_from_i64(s, 0);
    code[0] = cu(JO_LOAD_LOCAL, 1);
    code[1] = cu(JO_LOAD_CONST, 0);
    code[2] = cu(JO_ARRAY_GET, 0);
    code[3] = cu(JO_RET, 0);
    return cfn(s, name, 1, 2, k, 1, code, 4);
}

/* arity 1, locals [x, cell]: return x + cell[0] */
static JValue lam_add(JState* s, const char* name) {
    JValue k[1];
    uint32_t code[7];
    k[0] = j_bigint_from_i64(s, 0);
    code[0] = cu(JO_LOAD_LOCAL, 1);
    code[1] = cu(JO_LOAD_CONST, 0);
    code[2] = cu(JO_ARRAY_GET, 0);
    code[3] = cu(JO_LOAD_LOCAL, 0);
    code[4] = cu(JO_ADD, 0);
    code[5] = cu(JO_RET, 0);
    code[6] = cu(JO_NOP, 0);
    return cfn(s, name, 1, 2, k, 1, code, 6);
}

/* arity 1, locals [x, cell]: cell[0] = x; return cell[0] */
static JValue lam_write(JState* s, const char* name) {
    JValue k[1];
    uint32_t code[8];
    k[0] = j_bigint_from_i64(s, 0);
    code[0] = cu(JO_LOAD_LOCAL, 1);
    code[1] = cu(JO_LOAD_CONST, 0);
    code[2] = cu(JO_LOAD_LOCAL, 0);
    code[3] = cu(JO_ARRAY_SET, 0);
    code[4] = cu(JO_LOAD_LOCAL, 1);
    code[5] = cu(JO_LOAD_CONST, 0);
    code[6] = cu(JO_ARRAY_GET, 0);
    code[7] = cu(JO_RET, 0);
    return cfn(s, name, 1, 2, k, 1, code, 8);
}

/* arity 1, locals [x, cell0, cell1]: capture slots are locals[arity+i], so
 * cell0 is local 1 and cell1 is local 2.  Returns x + cell0[0] + cell1[0]. */
static JValue lam_add2(JState* s, const char* name) {
    JValue k[1];
    uint32_t code[12];
    size_t n = 0;
    k[0] = j_bigint_from_i64(s, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 1);
    code[n++] = cu(JO_LOAD_CONST, 0);
    code[n++] = cu(JO_ARRAY_GET, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 2);
    code[n++] = cu(JO_LOAD_CONST, 0);
    code[n++] = cu(JO_ARRAY_GET, 0);
    code[n++] = cu(JO_ADD, 0);
    code[n++] = cu(JO_LOAD_LOCAL, 0);
    code[n++] = cu(JO_ADD, 0);
    code[n++] = cu(JO_RET, 0);
    return cfn(s, name, 1, 4, k, 1, code, n);
}

/* arity 1, locals [n, cell]: factorial via the captured closure in cell[0].
 * constants: [0]=0, [1]=1 */
static JValue lam_fact(JState* s, const char* name) {
    JValue k[2];
    uint32_t code[16];
    size_t n = 0;
    k[0] = j_bigint_from_i64(s, 0);
    k[1] = j_bigint_from_i64(s, 1);
    code[n++] = cu(JO_LOAD_LOCAL, 0);   /* 0: n */
    code[n++] = cu(JO_LOAD_CONST, 1);   /* 1: 1 */
    code[n++] = cu(JO_CMP_GT, 0);       /* 2: n > 1 */
    code[n++] = cu(JO_JUMP_IF_FALSE, 14); /* 3 -> base */
    code[n++] = cu(JO_LOAD_LOCAL, 0);   /* 4: n */
    code[n++] = cu(JO_LOAD_LOCAL, 1);   /* 5: cell */
    code[n++] = cu(JO_LOAD_CONST, 0);   /* 6: 0 */
    code[n++] = cu(JO_ARRAY_GET, 0);    /* 7: closure */
    code[n++] = cu(JO_LOAD_LOCAL, 0);   /* 8: n */
    code[n++] = cu(JO_LOAD_CONST, 1);   /* 9: 1 */
    code[n++] = cu(JO_SUB, 0);          /* 10: n - 1 */
    code[n++] = cu(JO_CALL, 1);         /* 11: fact(n-1) */
    code[n++] = cu(JO_MUL, 0);          /* 12 */
    code[n++] = cu(JO_RET, 0);          /* 13 */
    code[n++] = cu(JO_LOAD_CONST, 1);   /* 14: base */
    code[n++] = cu(JO_RET, 0);          /* 15 */
    CHECK(n == 16);
    return cfn(s, name, 1, 2, k, 2, code, n);
}

static JValue mk_reader(JState* s, const char* name, JValue cell) {
    JValue caps = j_array_new(s);
    j_array_push(s, caps, cell);
    return cmake_closure(s, lam_read(s, name), caps);
}

static void test_basic_calls(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    JValue cell = keep(s, j_array_new(s));
    j_array_push(s, cell, j_bigint_from_i64(s, 42));
    JValue caps = keep(s, j_array_new(s));
    j_array_push(s, caps, cell);

    /* reader closure returns the captured value; the parameter slot 0 is
     * still a normal parameter (unused by lam_read). */
    {
        JValue lam = keep(s, lam_read(s, "main$lambda$0"));
        JValue clo = keep(s, cmake_closure(s, lam, caps));
        JValue out = j_value_null();
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 7), &out) == JR_OK);
        check_int(s, out, 42);
    }
    /* add closure: x + captured. */
    {
        JValue lam = keep(s, lam_add(s, "main$lambda$1"));
        JValue clo = keep(s, cmake_closure(s, lam, caps));
        JValue out = j_value_null();
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 7), &out) == JR_OK);
        check_int(s, out, 49);
    }
    /* zero captures: identity(9) == 9 */
    {
        uint32_t code[2];
        JValue lam;
        JValue empty = keep(s, j_array_new(s));
        JValue clo;
        JValue out = j_value_null();
        code[0] = cu(JO_LOAD_LOCAL, 0);
        code[1] = cu(JO_RET, 0);
        lam = keep(s, cfn(s, "main$lambda$id", 1, 1, NULL, 0, code, 2));
        clo = keep(s, cmake_closure(s, lam, empty));
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 9), &out) == JR_OK);
        check_int(s, out, 9);
        /* a second call with a different argument returns that argument */
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 123), &out) == JR_OK);
        check_int(s, out, 123);
    }
    /* multi-capture: x + c0 + c1 (capture slots 1 and 2 after param 0). */
    {
        JValue c0 = keep(s, j_array_new(s));
        JValue c1 = keep(s, j_array_new(s));
        JValue caps2 = keep(s, j_array_new(s));
        JValue lam = keep(s, lam_add2(s, "main$lambda$2"));
        JValue clo;
        JValue out = j_value_null();
        j_array_push(s, c0, j_bigint_from_i64(s, 10));
        j_array_push(s, c1, j_bigint_from_i64(s, 20));
        j_array_push(s, caps2, c0);
        j_array_push(s, caps2, c1);
        clo = keep(s, cmake_closure(s, lam, caps2));
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 5), &out) == JR_OK);
        check_int(s, out, 35);
    }

    /* Bound-method call path stays untouched: bind a receiver-taking fn then
     * call it through JO_CALL 1; local0 is the receiver (prefix), and the
     * receiver is not passed again as an argument. */
    {
        uint32_t code[2];
        JValue fn;
        JValue k[2];
        uint32_t bcode[4];
        JValue recv = keep(s, j_bigint_from_i64(s, 1000));
        JValue out = j_value_null();
        code[0] = cu(JO_LOAD_LOCAL, 0);
        code[1] = cu(JO_RET, 0);
        fn = keep(s, cfn(s, "Base.m", 1, 1, NULL, 0, code, 2));
        k[0] = recv;
        k[1] = fn;
        bcode[0] = cu(JO_LOAD_CONST, 0);
        bcode[1] = cu(JO_LOAD_CONST, 1);
        bcode[2] = cu(JO_BIND_METHOD, 0);
        bcode[3] = cu(JO_RET, 0);
        {
            JValue binder = keep(s, cfn(s, "binder", 0, 0, k, 2, bcode, 4));
            JValue bm = j_value_null();
            CHECK(j_vm_run(s, binder, NULL, 0, &bm) == JR_OK);
            CHECK(bm.tag == JV_OBJECT && ((JGcObject*)bm.as.ptr)->kind == OBJ_METHOD);
            keep(s, bm);
            /* driver: LOAD_CONST bm; CALL 0; RET */
            {
                JValue kk[1];
                uint32_t c2[3];
                kk[0] = bm;
                c2[0] = cu(JO_LOAD_CONST, 0);
                c2[1] = cu(JO_CALL, 0);
                c2[2] = cu(JO_RET, 0);
                {
                    JValue driver = keep(s, cfn(s, "bm-driver", 0, 0, kk, 1, c2, 3));
                    CHECK(j_vm_run(s, driver, NULL, 0, &out) == JR_OK);
                    check_int(s, out, 1000);
                }
            }
        }
    }

    j_rt_free(s);
    printf("closure basic calls: OK\n");
}

static void test_shared_cells(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    JValue cell = keep(s, j_array_new(s));
    j_array_push(s, cell, j_bigint_from_i64(s, 1));
    JValue caps = keep(s, j_array_new(s));
    j_array_push(s, caps, cell);
    JValue wlam = keep(s, lam_write(s, "main$lambda$w"));
    JValue rlam = keep(s, lam_read(s, "main$lambda$r"));
    JValue addlam = keep(s, lam_add(s, "main$lambda$a"));
    JValue wclo = keep(s, cmake_closure(s, wlam, caps));
    JValue rclo = keep(s, cmake_closure(s, rlam, caps));
    JValue addclo = keep(s, cmake_closure(s, addlam, caps));
    JValue out = j_value_null();

    /* The closure's captures array shared the very same cell object. */
    CHECK(j_array_get(s, caps, 0).as.ptr == cell.as.ptr);

    CHECK(run_call1(s, wclo, j_bigint_from_i64(s, 100), &out) == JR_OK);
    check_int(s, out, 100);
    /* the outer frame's cell sees the mutation */
    check_int(s, j_array_get(s, cell, 0), 100);
    /* two closures over the same cell observe each other's writes */
    CHECK(run_call1(s, rclo, j_bigint_from_i64(s, 0), &out) == JR_OK);
    check_int(s, out, 100);
    CHECK(run_call1(s, addclo, j_bigint_from_i64(s, 1), &out) == JR_OK);
    check_int(s, out, 101);

    /* A later call copies the (same) cell handle into the new frame again:
     * writes through the frame persist and are shared across calls. */
    CHECK(run_call1(s, wclo, j_bigint_from_i64(s, -7), &out) == JR_OK);
    check_int(s, out, -7);
    CHECK(run_call1(s, addclo, j_bigint_from_i64(s, 7), &out) == JR_OK);
    check_int(s, out, 0);

    /* Replacing the captures array's item changes what the next call sees. */
    {
        JValue cell2 = keep(s, j_array_new(s));
        j_array_push(s, cell2, j_bigint_from_i64(s, 55));
        j_array_set(s, caps, 0, cell2);
        CHECK(run_call1(s, rclo, j_bigint_from_i64(s, 0), &out) == JR_OK);
        check_int(s, out, 55);
        /* restore for the next blocks */
        j_array_set(s, caps, 0, cell);
    }

    /* Independent frames: two closures with separate cells never share. */
    {
        JValue cellA = keep(s, j_array_new(s));
        JValue cellB = keep(s, j_array_new(s));
        JValue capsA = keep(s, j_array_new(s));
        JValue capsB = keep(s, j_array_new(s));
        JValue cloA;
        JValue cloB;
        j_array_push(s, cellA, j_bigint_from_i64(s, 0));
        j_array_push(s, cellB, j_bigint_from_i64(s, 0));
        j_array_push(s, capsA, cellA);
        j_array_push(s, capsB, cellB);
        cloA = keep(s, cmake_closure(s, wlam, capsA));
        cloB = keep(s, cmake_closure(s, wlam, capsB));
        CHECK(run_call1(s, cloA, j_bigint_from_i64(s, 11), &out) == JR_OK);
        check_int(s, out, 11);
        CHECK(run_call1(s, cloB, j_bigint_from_i64(s, 22), &out) == JR_OK);
        check_int(s, out, 22);
        check_int(s, j_array_get(s, cellA, 0), 11);
        check_int(s, j_array_get(s, cellB, 0), 22);
    }

    /* Two calls of the same closure start from fresh frames but share the
     * captured cell (restored above to `cell`, whose current value is -7
     * from the writer call): the reader observes the writer's value. */
    CHECK(run_call1(s, rclo, j_bigint_from_i64(s, 0), &out) == JR_OK);
    check_int(s, out, -7);

    j_rt_free(s);
    printf("closure shared cells: OK\n");
}

static void test_recursion(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    JValue cell = keep(s, j_array_new(s));
    JValue caps = keep(s, j_array_new(s));
    j_array_push(s, caps, cell);
    JValue lam = keep(s, lam_fact(s, "main$lambda$fact"));
    JValue clo = keep(s, cmake_closure(s, lam, caps));
    JValue out = j_value_null();

    /* Close the cycle: cell[0] = the closure itself. */
    j_array_push(s, cell, clo);
    CHECK(j_array_get(s, cell, 0).as.ptr == clo.as.ptr);

    CHECK(run_call1(s, clo, j_bigint_from_i64(s, 0), &out) == JR_OK);
    check_int(s, out, 1);
    CHECK(run_call1(s, clo, j_bigint_from_i64(s, 1), &out) == JR_OK);
    check_int(s, out, 1);
    CHECK(run_call1(s, clo, j_bigint_from_i64(s, 5), &out) == JR_OK);
    check_int(s, out, 120);
    CHECK(run_call1(s, clo, j_bigint_from_i64(s, 10), &out) == JR_OK);
    check_int(s, out, 3628800);

    /* Under GC stress the self-captured cycle must survive every collection
     * triggered by recursion allocations. */
    j_gc_set_stress(s, true);
    CHECK(run_call1(s, clo, j_bigint_from_i64(s, 6), &out) == JR_OK);
    check_int(s, out, 720);
    j_gc_set_stress(s, false);
    j_gc_collect(s);
    CHECK(run_call1(s, clo, j_bigint_from_i64(s, 7), &out) == JR_OK);
    check_int(s, out, 5040);

    j_rt_free(s);
    printf("closure recursion: OK\n");
}

static void test_arity_and_validation_errors(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    JValue cell = keep(s, j_array_new(s));
    j_array_push(s, cell, j_bigint_from_i64(s, 5));
    JValue caps = keep(s, j_array_new(s));
    j_array_push(s, caps, cell);
    JValue wlam = keep(s, lam_write(s, "main$lambda$arity"));
    JValue clo = keep(s, cmake_closure(s, wlam, caps));

    /* Too few arguments: ARITY and the body did not run (cell unchanged). */
    {
        JValue k[1];
        uint32_t code[3];
        JValue out = j_value_null();
        JVmErrorInfo info;
        k[0] = clo;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_CALL, 0);
        code[2] = cu(JO_RET, 0);
        JValue driver = cfn(s, "arity-0-driver", 0, 0, k, 1, code, 3);
        CHECK(j_vm_run(s, driver, NULL, 0, &out) == JR_ERR_ARITY);
        j_vm_last_error(s, &info);
        CHECK(info.code == JR_ERR_ARITY);
        check_int(s, j_array_get(s, cell, 0), 5);
        CHECK(out.tag == JV_NULL);
    }
    /* Too many arguments: ARITY and the body did not run. */
    {
        JValue k[3];
        uint32_t code[5];
        JValue out = j_value_null();
        JVmErrorInfo info;
        k[0] = clo;
        k[1] = j_bigint_from_i64(s, 1);
        k[2] = j_bigint_from_i64(s, 2);
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_LOAD_CONST, 1);
        code[2] = cu(JO_LOAD_CONST, 2);
        code[3] = cu(JO_CALL, 2);
        code[4] = cu(JO_RET, 0);
        JValue driver = cfn(s, "arity-2-driver", 0, 0, k, 3, code, 5);
        CHECK(j_vm_run(s, driver, NULL, 0, &out) == JR_ERR_ARITY);
        j_vm_last_error(s, &info);
        CHECK(info.code == JR_ERR_ARITY);
        check_int(s, j_array_get(s, cell, 0), 5);
    }
    /* The same closure still works with the right arity afterwards. */
    {
        JValue out = j_value_null();
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 9), &out) == JR_OK);
        check_int(s, out, 9);
        check_int(s, j_array_get(s, cell, 0), 9);
    }

    /* Malformed closure handles -> JR_ERR_BAD_TAG (no crash). */
    {
        JClosure* clp = (JClosure*)clo.as.ptr;
        JValue saved_fn = clp->fn;
        JValue saved_caps = clp->captures;
        JValue out = j_value_null();

        clp->fn = j_value_null();
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 1), &out) == JR_ERR_BAD_TAG);
        clp->fn = saved_fn;

        clp->captures = j_value_null();
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 1), &out) == JR_ERR_BAD_TAG);
        clp->captures = saved_caps;
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 1), &out) == JR_OK);
        check_int(s, out, 1);

        /* captures array longer than the local budget: arity 1 + len 2 >
         * local_count 2 -> JR_ERR_BAD_TAG. */
        {
            JValue big_caps = j_array_new(s);
            j_array_push(s, big_caps, cell);
            j_array_push(s, big_caps, cell);
            clp->captures = big_caps;
            CHECK(run_call1(s, clo, j_bigint_from_i64(s, 1), &out) == JR_ERR_BAD_TAG);
            clp->captures = saved_caps;
        }
        /* non-array captures object -> BAD_TAG */
        {
            clp->captures = j_bigint_from_i64(s, 3);
            CHECK(run_call1(s, clo, j_bigint_from_i64(s, 1), &out) == JR_ERR_BAD_TAG);
            clp->captures = saved_caps;
        }
        /* null captures with the array tag -> BAD_TAG */
        {
            JValue bad;
            bad.tag = JV_ARRAY;
            bad.as.ptr = NULL;
            clp->captures = bad;
            CHECK(run_call1(s, clo, j_bigint_from_i64(s, 1), &out) == JR_ERR_BAD_TAG);
            clp->captures = saved_caps;
        }
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 2), &out) == JR_OK);
        check_int(s, out, 2);
    }

    /* An unvalidated target fn on the closure is validated by the dispatch. */
    {
        JValue fresh = keep(s, lam_write(s, "main$lambda$unvalidated"));
        j_vm_validate(s, fresh); /* discard: can't un-validate after... */
        /* build a genuinely unvalidated fn: lam_write returns a new fn */
        {
            JValue f2 = keep(s, lam_write(s, "main$lambda$unvalidated2"));
            CHECK(!j_vm_function_is_validated(s, f2));
            {
                JClosure* clp = (JClosure*)clo.as.ptr;
                JValue saved_fn = clp->fn;
                JValue out = j_value_null();
                clp->fn = f2;
                /* f2 has the same shape: arity 1, local_count 2 */
                CHECK(run_call1(s, clo, j_bigint_from_i64(s, 31), &out) == JR_OK);
                check_int(s, out, 31);
                CHECK(j_vm_function_is_validated(s, f2));
                clp->fn = saved_fn;
            }
        }
    }

    /* A malformed (unvalidatable) target fn -> JR_ERR_BAD_ENCODING. */
    {
        uint32_t badcode[2];
        JValue badfn;
        JClosure* clp = (JClosure*)clo.as.ptr;
        JValue saved_fn = clp->fn;
        JValue out = j_value_null();
        badcode[0] = cu((JOp)0x4F, 0);
        badcode[1] = cu(JO_RET, 0);
        badfn = keep(s, cfn(s, "bad-target", 1, 2, NULL, 0, badcode, 2));
        clp->fn = badfn;
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 1), &out) == JR_ERR_BAD_ENCODING);
        clp->fn = saved_fn;
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 3), &out) == JR_OK);
        check_int(s, out, 3);
    }

    j_rt_free(s);
    printf("closure arity/validation errors: OK\n");
}

static void test_exceptions_and_call_tuple(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    /* A closure that throws a language exception. */
    JValue exc_cls = keep(s, j_class_new(s, cstr(s, "Boom"), j_value_null(),
                                         NULL, 0));
    JValue thr = keep(s, j_throwable_new(s, exc_cls, cstr(s, "from closure"),
                                         j_value_null()));
    JValue throw_fn;
    {
        JValue k[1];
        uint32_t code[4];
        k[0] = thr;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_THROW, 0);
        code[2] = cu(JO_LOAD_NULL, 0);
        code[3] = cu(JO_RET, 0);
        throw_fn = cfn(s, "main$lambda$throw", 0, 0, k, 1, code, 4);
    }
    JValue empty_caps = j_array_new(s);
    JValue throw_clo = cmake_closure(s, throw_fn, empty_caps);
    keep(s, throw_clo);
    keep(s, empty_caps);

    /* Caller has an EXCEPT handler covering the CALL at ip 1 (wildcard
     * class constant).  The closure frame unwinds; the handler runs. */
    {
        JValue k[3];
        uint32_t code[6];
        JVmExEntry e;
        JValue driver;
        JValue out = j_value_null();
        k[0] = throw_clo;
        k[1] = j_value_null(); /* wildcard cls_const */
        k[2] = j_bigint_from_i64(s, 777);
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_CALL, 0);
        code[2] = cu(JO_LOAD_NULL, 0);
        code[3] = cu(JO_RET, 0);
        code[4] = cu(JO_LOAD_CONST, 2);
        code[5] = cu(JO_RET, 0);
        driver = cfn(s, "caller-catch-driver", 0, 0, k, 3, code, 6);
        e.start = 0;
        e.end = 3;
        e.handler = 4;
        e.kind = (uint32_t)JVX_EXCEPT;
        e.cls_const = 1;
        j_vm_function_set_ex_table(s, driver, &e, 1);
        CHECK(j_vm_run(s, driver, NULL, 0, &out) == JR_OK);
        check_int(s, out, 777);
    }
    /* Without a handler the closure's exception is uncaught (JR_ERR_UNCAUGHT)
     * and carries the thrown throwable. */
    {
        JValue k[1];
        uint32_t code[3];
        JValue out = j_value_null();
        JVmErrorInfo info;
        k[0] = throw_clo;
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_CALL, 0);
        code[2] = cu(JO_RET, 0);
        JValue driver = keep(s, cfn(s, "caller-uncaught-driver", 0, 0, k, 1,
                                   code, 3));
        CHECK(j_vm_run(s, driver, NULL, 0, &out) == JR_ERR_UNCAUGHT);
        j_vm_last_error(s, &info);
        CHECK(info.code == JR_ERR_UNCAUGHT);
        /* returned throwable is our object (out receives the throwable) */
        CHECK(out.tag == JV_OBJECT && out.as.ptr == thr.as.ptr);
    }

    /* JO_CALL_TUPLE path also dispatches to the closure branch. */
    {
        uint32_t lam_code[4];
        JValue lam;
        JValue zero = j_bigint_from_i64(s, 0);
        JValue k1[1];
        JValue cell = j_array_new(s);
        JValue caps = j_array_new(s);
        JValue clo;
        JValue k[2];
        uint32_t code[4];
        JValue out = j_value_null();
        lam_code[0] = cu(JO_LOAD_LOCAL, 1);
        lam_code[1] = cu(JO_LOAD_CONST, 0);
        lam_code[2] = cu(JO_ARRAY_GET, 0);
        lam_code[3] = cu(JO_RET, 0);
        k1[0] = zero;
        lam = cfn(s, "main$lambda$tuple", 1, 2, k1, 1, lam_code, 4);
        keep(s, lam);
        j_array_push(s, cell, j_bigint_from_i64(s, 64));
        keep(s, cell);
        j_array_push(s, caps, cell);
        keep(s, caps);
        clo = cmake_closure(s, lam, caps);
        keep(s, clo);
        /* driver: LOAD const closure; LOAD const argv tuple; CALL_TUPLE 0 */
        k[0] = clo;
        k[1] = j_tuple_new(s, &zero, 1); /* one argument: anything (unused) */
        keep(s, k[1]);
        code[0] = cu(JO_LOAD_CONST, 0);
        code[1] = cu(JO_LOAD_CONST, 1);
        code[2] = cu(JO_CALL_TUPLE, 0);
        code[3] = cu(JO_RET, 0);
        {
            JValue driver = keep(s, cfn(s, "call-tuple-driver", 0, 0, k, 2, code, 4));
            CHECK(j_vm_run(s, driver, NULL, 0, &out) == JR_OK);
            check_int(s, out, 64);
        }
    }

    j_rt_free(s);
    printf("closure exceptions / CALL_TUPLE: OK\n");
}

static void test_gc_cycle_and_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;

    /* (1) closure <-> cell cycle reclaimed after roots are dropped. */
    {
        size_t base = j_gc_object_count(s);
        size_t mark = j_root_mark(s);
        uint32_t lc[2];
        JValue lam;
        JValue cell;
        JValue caps;
        JValue clo;
        lc[0] = cu(JO_LOAD_LOCAL, 1);
        lc[1] = cu(JO_RET, 0);
        lam = cfn(s, "cycle$lambda$0", 1, 2, NULL, 0, lc, 2);
        j_root_push(s, &lam);
        cell = j_array_new(s);
        j_root_push(s, &cell);
        caps = j_array_new(s);
        j_root_push(s, &caps);
        j_array_push(s, caps, cell);
        clo = cmake_closure(s, lam, caps);
        j_root_push(s, &clo);
        /* close the cycle: cell[0] = closure */
        j_array_push(s, cell, clo);
        CHECK(((JGcObject*)clo.as.ptr)->kind == OBJ_CLOSURE);
        CHECK(j_gc_object_count(s) > base);
        j_root_restore(s, mark);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base);
        /* a second collection is a no-op */
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base);
    }

    /* (2) churn under GC stress: create + call + drop many closures. */
    {
        uint32_t lc[7];
        size_t const_mark = j_root_mark(s);
        JValue zero = j_bigint_from_i64(s, 0);
        JValue k1[1];
        size_t base;
        k1[0] = zero;
        j_root_push(s, &zero); /* lambda constant survives the stress loop */
        base = j_gc_object_count(s);
        lc[0] = cu(JO_LOAD_LOCAL, 1);
        lc[1] = cu(JO_LOAD_CONST, 0);
        lc[2] = cu(JO_ARRAY_GET, 0);
        lc[3] = cu(JO_LOAD_LOCAL, 0);
        lc[4] = cu(JO_ADD, 0);
        lc[5] = cu(JO_RET, 0);
        j_gc_set_stress(s, true);
        for (int i = 0; i < 80; ++i) {
            size_t mark = j_root_mark(s);
            JValue lam;
            JValue cell;
            JValue caps;
            JValue clo;
            JValue out = j_value_null();
            lam = cfn(s, "churn$lambda$0", 1, 2, k1, 1, lc, 6);
            j_root_push(s, &lam);
            cell = j_array_new(s);
            j_root_push(s, &cell);
            j_array_push(s, cell, j_bigint_from_i64(s, i));
            caps = j_array_new(s);
            j_root_push(s, &caps);
            j_array_push(s, caps, cell);
            clo = cmake_closure(s, lam, caps);
            j_root_push(s, &clo);
            CHECK(run_call1(s, clo, j_bigint_from_i64(s, 10), &out) == JR_OK);
            check_int(s, out, i + 10);
            j_root_restore(s, mark);
        }
        j_gc_set_stress(s, false);
        j_gc_collect(s);
        CHECK(j_gc_object_count(s) == base);
        j_root_restore(s, const_mark);
    }

    /* (3) rooted closure survives stress while junk is allocated. */
    {
        JValue cell = keep(s, j_array_new(s));
        j_array_push(s, cell, j_bigint_from_i64(s, 8));
        JValue caps = keep(s, j_array_new(s));
        j_array_push(s, caps, cell);
        JValue lam = keep(s, lam_add(s, "survive$lambda$0"));
        JValue clo = keep(s, cmake_closure(s, lam, caps));
        JValue out = j_value_null();
        j_gc_set_stress(s, true);
        for (int i = 0; i < 40; ++i) {
            JValue junk = j_bigint_from_i64(s, (int64_t)i);
            (void)junk;
            CHECK(run_call1(s, clo, j_bigint_from_i64(s, 100), &out) == JR_OK);
            check_int(s, out, 108);
        }
        j_gc_set_stress(s, false);
        j_gc_collect(s);
        CHECK(run_call1(s, clo, j_bigint_from_i64(s, 1000), &out) == JR_OK);
        check_int(s, out, 1008);
        CHECK(((JGcObject*)clo.as.ptr)->kind == OBJ_CLOSURE);
        CHECK(((JClosure*)clo.as.ptr)->fn.as.ptr == lam.as.ptr);
    }

    j_rt_free(s);
    printf("closure GC cycle/churn: OK\n");
}

static void check_str_eq(JState* s, JValue v, const char* want) {
    size_t want_len = strlen(want);
    CHECK(v.tag == JV_STRING);
    CHECK(j_string_len(s, v) == want_len);
    if (memcmp(j_string_data(s, v), want, want_len) != 0) {
        fprintf(stderr, "string mismatch: got '%.*s' want '%s'\n",
                (int)j_string_len(s, v), j_string_data(s, v), want);
        exit(1);
    }
}

static JValue render_with(JState* s, JValue host, JValue v) {
    JValue args[1];
    JValue out = j_value_null();
    args[0] = v;
    CHECK(j_function_call(s, host, args, 1, &out) == JR_OK);
    return out;
}

/* print.render for the three callable representations (closely tied to the
 * closure objects created here) including the project-mode "module::"
 * prefix stripping for function and bound-method names. */
static void test_print_render(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    g_keep_n = 0;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    JValue host = keep(s, j_host_builtin(s, "print.render",
                                         strlen("print.render")));
    CHECK(host.tag == JV_FUNCTION);

    /* bare top-level function and project-qualified function names */
    {
        uint32_t c[2];
        c[0] = cu(JO_LOAD_NULL, 0);
        c[1] = cu(JO_RET, 0);
        JValue f_plain = keep(s, cfn(s, "add", 0, 0, NULL, 0, c, 2));
        JValue f_proj = keep(s, cfn(s, "lib::add", 0, 0, NULL, 0, c, 2));
        JValue f_static = keep(s, cfn(s, "lib::Player.make", 0, 0, NULL, 0, c, 2));
        check_str_eq(s, render_with(s, host, f_plain), "<function add>");
        check_str_eq(s, render_with(s, host, f_proj), "<function add>");
        check_str_eq(s, render_with(s, host, f_static),
                     "<static method Player.make>");
    }
    /* bound method: project prefix stripped from the target fn name */
    {
        uint32_t c[2];
        JValue cls;
        JValue obj;
        JValue f_proj;
        JValue bm;
        JValue k[2];
        uint32_t bcode[4];
        c[0] = cu(JO_LOAD_NULL, 0);
        c[1] = cu(JO_RET, 0);
        cls = keep(s, j_class_new(s, cstr(s, "Player"), j_value_null(), NULL, 0));
        obj = keep(s, j_object_new(s, cls));
        f_proj = keep(s, cfn(s, "lib::Player.hit", 1, 1, NULL, 0, c, 2));
        k[0] = obj;
        k[1] = f_proj;
        bcode[0] = cu(JO_LOAD_CONST, 0);
        bcode[1] = cu(JO_LOAD_CONST, 1);
        bcode[2] = cu(JO_BIND_METHOD, 0);
        bcode[3] = cu(JO_RET, 0);
        {
            JValue binder = keep(s, cfn(s, "binder", 0, 0, k, 2, bcode, 4));
            JValue out = j_value_null();
            CHECK(j_vm_run(s, binder, NULL, 0, &out) == JR_OK);
            bm = keep(s, out);
        }
        check_str_eq(s, render_with(s, host, bm), "<bound method Player.hit>");
    }
    /* closure: full lambda name (module$lambda$N) kept, inside containers */
    {
        uint32_t c[2];
        JValue lam;
        JValue caps;
        JValue clo;
        c[0] = cu(JO_LOAD_NULL, 0);
        c[1] = cu(JO_RET, 0);
        lam = keep(s, cfn(s, "lib$lambda$0", 0, 0, NULL, 0, c, 2));
        caps = keep(s, j_array_new(s));
        clo = keep(s, cmake_closure(s, lam, caps));
        check_str_eq(s, render_with(s, host, clo), "<closure lib$lambda$0>");
        {
            JValue arr = keep(s, j_array_new(s));
            JValue out;
            j_array_push(s, arr, clo);
            j_array_push(s, arr, lam);
            CHECK(j_array_get(s, arr, 0).as.ptr == clo.as.ptr);
            out = render_with(s, host, arr);
            check_str_eq(s, out,
                         "[<closure lib$lambda$0>, <function lib$lambda$0>]");
        }
    }
    /* plain values render unchanged next to callables */
    check_str_eq(s, render_with(s, host, j_value_null()), "null");

    j_rt_free(s);
    printf("closure print.render: OK\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_basic_calls();
    test_shared_cells();
    test_recursion();
    test_arity_and_validation_errors();
    test_exceptions_and_call_tuple();
    test_gc_cycle_and_churn();
    test_print_render();
    printf("all closure-call native tests passed\n");
    return 0;
}
