/* Independent verification: RN-J runner (jadeer-vm) end-to-end surface 鈥? * builtin happy paths with byte-exact streams, the frozen exception bridge
 * through the runner, receiver consumption on method-table builtins, the
 * one-step-per-call rule, --no-builtins, bc.save_file end to end, and the
 * version-compatibility matrix (contract
 * docs/JADEER_HOST_BUILTINS_CONTRACT.md sections 4/8/12, matrix rows
 * RN-J-P-02/03/07/08/11/13, RN-J-N-04/07/09 runner-side subset). */
#include "hbi_check.h"

#define TIMEOUT 120000u
static const char* const k_missing = "hbi_no_such_file_for_bridge.jbc";

/* ---- Program-shape helpers ------------------------------------------------ */

/* main() { f(strs...); } 鈥?builtin call with k string args, result popped. */
static void prog_call_strings(HbiProg* p, HbiFixture* f, const char* builtin,
                              const char* const* strs, size_t nstrs) {
    size_t bi;
    size_t si[8];
    size_t i;
    CHECK(nstrs <= 8);
    bi = hbi_p_const(p, hbi_builtin(f->s, builtin));
    for (i = 0; i < nstrs; ++i) {
        si[i] = hbi_p_const(p, hbi_str(f->s, strs[i]));
    }
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)bi);
    for (i = 0; i < nstrs; ++i) {
        hbi_p_op(p, JO_LOAD_CONST, (uint32_t)si[i]);
    }
    hbi_p_op(p, JO_CALL, (uint32_t)nstrs);
    hbi_p_op(p, JO_POP, 0);
    hbi_p_op(p, JO_LOAD_NULL, 0);
    hbi_p_op(p, JO_RET, 0);
}

/* main() { try { f(arg) } catch (cls) { write marker } } 鈥?the ex table
 * does the class matching; the handler stores the throwable and writes a
 * marker.  CALL at unit 2 is inside the region [0,3); the handler at 3 is
 * also the normal-path fallthrough (RN-D authoring protocol). */
static void prog_catch_marker(HbiProg* p, HbiFixture* f, const char* builtin,
                              JValue arg, JValue cls, const char* marker) {
    size_t bi = hbi_p_const(p, hbi_builtin(f->s, builtin));
    size_t ai = hbi_p_const(p, arg);
    size_t ci = hbi_p_const(p, cls);
    size_t mi = hbi_p_const(p, hbi_str(f->s, marker));
    size_t wi = hbi_p_const(p, hbi_builtin(f->s, "stdout.write"));
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)bi);   /* 0 */
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)ai);   /* 1 */
    hbi_p_op(p, JO_CALL, 1);                    /* 2 throws inside [0,3) */
    hbi_p_op(p, JO_STORE_LOCAL, 0);             /* 3 handler: throwable */
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)wi);   /* 4 */
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)mi);   /* 5 */
    hbi_p_op(p, JO_CALL, 1);                    /* 6 */
    hbi_p_op(p, JO_POP, 0);                     /* 7 */
    hbi_p_op(p, JO_RET, 0);                     /* 8 */
    hbi_p_ex(p, 0, 3, 3, JVX_EXCEPT, (uint32_t)ci);
}

/* main() { try { f(arg) } finally { write marker } }. */
static void prog_finally_marker(HbiProg* p, HbiFixture* f, const char* builtin,
                                JValue arg, const char* marker) {
    size_t bi = hbi_p_const(p, hbi_builtin(f->s, builtin));
    size_t ai = hbi_p_const(p, arg);
    size_t mi = hbi_p_const(p, hbi_str(f->s, marker));
    size_t wi = hbi_p_const(p, hbi_builtin(f->s, "stdout.write"));
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)bi);   /* 0 */
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)ai);   /* 1 */
    hbi_p_op(p, JO_CALL, 1);                    /* 2 throws inside [0,3) */
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)wi);   /* 3 handler */
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)mi);   /* 4 */
    hbi_p_op(p, JO_CALL, 1);                    /* 5 */
    hbi_p_op(p, JO_POP, 0);                     /* 6 */
    hbi_p_op(p, JO_END_FINALLY, 0);             /* 7 rethrow on ex entry */
    hbi_p_op(p, JO_LOAD_NULL, 0);               /* 8 */
    hbi_p_op(p, JO_RET, 0);                     /* 9 */
    hbi_p_ex(p, 0, 3, 3, JVX_FINALLY, 0);
}

/* main() { f(arg); } 鈥?the CALL sits at unit 2; whole body is 5 units
 * (step-budget probe and uncaught-origin probe). */
static void prog_bare_call(HbiProg* p, HbiFixture* f, const char* builtin,
                           JValue arg) {
    size_t bi = hbi_p_const(p, hbi_builtin(f->s, builtin));
    size_t ai = hbi_p_const(p, arg);
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)bi);
    hbi_p_op(p, JO_LOAD_CONST, (uint32_t)ai);
    hbi_p_op(p, JO_CALL, 1);
    hbi_p_op(p, JO_POP, 0);
    hbi_p_op(p, JO_RET, 0);
}

/* ---- RN-J-P-02/11: byte-exact stream passthrough -------------------------- */

static void test_streams(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;
    static const char* const writes[] = {
        "",                        /* len == 0: legal no-op              */
        "Hello, RN-J!\n",
        "h\xc3\xa9llo ",           /* UTF-8 bytes pass through untouched */
        "a\rb\n",                  /* no CRLF translation                */
        "tab\tand\x01\x02\n"       /* C0 control bytes pass through      */
    };
    size_t i;

    hbi_fixture_begin(&f, "_streams.jbc");
    hbi_prog_reset(&p);
    {
        size_t cw = hbi_p_const(&p, hbi_builtin(f.s, "stdout.write"));
        size_t cf = hbi_p_const(&p, hbi_builtin(f.s, "stdout.flush"));
        size_t ew = hbi_p_const(&p, hbi_builtin(f.s, "stderr.write"));
        size_t ef = hbi_p_const(&p, hbi_builtin(f.s, "stderr.flush"));
        size_t si[5];
        for (i = 0; i < 5; ++i) {
            si[i] = hbi_p_const(&p, hbi_str(f.s, writes[i]));
        }
        for (i = 0; i < 5; ++i) {
            hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);
            hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)si[i]);
            hbi_p_op(&p, JO_CALL, 1);
            hbi_p_op(&p, JO_POP, 0);
        }
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cf);
        hbi_p_op(&p, JO_CALL, 0);
        hbi_p_op(&p, JO_POP, 0);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)ew);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)si[1]);
        hbi_p_op(&p, JO_CALL, 1);
        hbi_p_op(&p, JO_POP, 0);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)ef);
        hbi_p_op(&p, JO_CALL, 0);
        hbi_p_op(&p, JO_POP, 0);
        hbi_p_op(&p, JO_LOAD_NULL, 0);
        hbi_p_op(&p, JO_RET, 0);
    }
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 0,
                    "Hello, RN-J!\nh\xc3\xa9llo a\rb\ntab\tand\x01\x02\n",
                    "Hello, RN-J!\n");
    hbi_run_free(&r);
    hbi_fixture_end(&f);
}

/* ---- RN-J-P-07/P-14: fs write/exists/read/is_dir roundtrip ---------------- */

static void test_fs_roundtrip(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;
    char path[64];

    hbi_temp_name(".txt", path, sizeof path);
    hbi_fixture_begin(&f, "_fsrt.jbc");
    hbi_prog_reset(&p);
    {
        size_t fw = hbi_p_const(&p, hbi_builtin(f.s, "fs.write_text"));
        size_t fr = hbi_p_const(&p, hbi_builtin(f.s, "fs.read_text"));
        size_t fe = hbi_p_const(&p, hbi_builtin(f.s, "fs.exists"));
        size_t fd = hbi_p_const(&p, hbi_builtin(f.s, "fs.is_dir"));
        size_t cw = hbi_p_const(&p, hbi_builtin(f.s, "stdout.write"));
        size_t pi = hbi_p_const(&p, hbi_str(f.s, path));
        size_t ci = hbi_p_const(&p, hbi_str(f.s, "payload-123"));
        size_t dot = hbi_p_const(&p, hbi_str(f.s, "."));
        size_t bt = hbi_p_const(&p, j_value_bool(true));
        size_t bad = hbi_p_const(&p, hbi_str(f.s, "fs-flow-bad\n"));

        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)fw);       /* 0 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)pi);       /* 1 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)ci);       /* 2 */
        hbi_p_op(&p, JO_CALL, 2);                        /* 3 */
        hbi_p_op(&p, JO_POP, 0);                         /* 4 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)fe);       /* 5 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)pi);       /* 6 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 7 -> true */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)bt);       /* 8 */
        hbi_p_op(&p, JO_VALUE_EQ, 0);                    /* 9 */
        hbi_p_op(&p, JO_JUMP_IF_FALSE, 27);              /* 10 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)fd);       /* 11 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)dot);      /* 12 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 13 -> true */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)bt);       /* 14 */
        hbi_p_op(&p, JO_VALUE_EQ, 0);                    /* 15 */
        hbi_p_op(&p, JO_JUMP_IF_FALSE, 27);              /* 16 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)fr);       /* 17 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)pi);       /* 18 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 19 -> text */
        hbi_p_op(&p, JO_STORE_LOCAL, 0);                 /* 20 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 21 */
        hbi_p_op(&p, JO_LOAD_LOCAL, 0);                  /* 22 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 23 */
        hbi_p_op(&p, JO_POP, 0);                         /* 24 */
        hbi_p_op(&p, JO_LOAD_NULL, 0);                   /* 25 */
        hbi_p_op(&p, JO_RET, 0);                         /* 26 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 27 bad path */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)bad);      /* 28 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 29 */
        hbi_p_op(&p, JO_POP, 0);                         /* 30 */
        hbi_p_op(&p, JO_RET, 0);                         /* 31 */
    }
    hbi_p_fn(&p, &f, "main", 0, 1);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 0, "payload-123", NULL);
    hbi_run_free(&r);
    hbi_fixture_end(&f);
    {
        char* bytes = NULL;
        size_t blen = 0;
        hbi_read_file_bytes(path, &bytes, &blen);
        CHECK_C(blen == strlen("payload-123"));
        CHECK_C(memcmp(bytes, "payload-123", blen) == 0);
        free(bytes);
    }
    remove(path);
}

/* ---- RN-J-P-07: fs.list_dir of a one-entry directory ---------------------- */

static void test_list_dir(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;
    char dir[64];
    char inner[128];

    hbi_temp_name("_d", dir, sizeof dir);
    hbi_mkdir(dir);
    CHECK(snprintf(inner, sizeof inner, "%s%s", dir, "/only.txt") >= 0);
    {
        JState* s = j_rt_new();
        CHECK(s != NULL);
        CHECK(j_fs_write_file(s, inner, strlen(inner), "x", 1) == JR_OK);
        j_rt_free(s);
    }
    hbi_fixture_begin(&f, "_lsdir.jbc");
    hbi_prog_reset(&p);
    {
        size_t ld = hbi_p_const(&p, hbi_builtin(f.s, "fs.list_dir"));
        size_t di = hbi_p_const(&p, hbi_str(f.s, dir));
        size_t zero = hbi_p_const(&p, j_bigint_from_i64(f.s, 0));
        size_t cw = hbi_p_const(&p, hbi_builtin(f.s, "stdout.write"));
        size_t bad = hbi_p_const(&p, hbi_str(f.s, "list-bad\n"));

        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)ld);       /* 0 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)di);       /* 1 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 2 -> arr */
        hbi_p_op(&p, JO_LEN, 0);                         /* 3 -> bigint 1 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)zero);     /* 4 */
        hbi_p_op(&p, JO_CMP_GT, 0);                      /* 5: len > 0 */
        hbi_p_op(&p, JO_JUMP_IF_FALSE, 18);              /* 6 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)ld);       /* 7 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)di);       /* 8 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 9 -> arr */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)zero);     /* 10 */
        hbi_p_op(&p, JO_ARRAY_GET, 0);                   /* 11 -> entry */
        hbi_p_op(&p, JO_STORE_LOCAL, 0);                 /* 12 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 13 */
        hbi_p_op(&p, JO_LOAD_LOCAL, 0);                  /* 14 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 15 */
        hbi_p_op(&p, JO_POP, 0);                         /* 16 */
        hbi_p_op(&p, JO_RET, 0);                         /* 17 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 18 bad */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)bad);      /* 19 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 20 */
        hbi_p_op(&p, JO_POP, 0);                         /* 21 */
        hbi_p_op(&p, JO_RET, 0);                         /* 22 */
    }
    hbi_p_fn(&p, &f, "main", 0, 1);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 0, "only.txt", NULL);
    hbi_run_free(&r);
    hbi_fixture_end(&f);
    remove(inner);
    hbi_rmdir(dir);
}

/* ---- RN-J-P-07: proc.args via -- tokens (empty token included) ------------ */

static void test_proc_args(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;
    const char* args[] = {"--", "one", "b two", ""};

    hbi_fixture_begin(&f, "_args.jbc");
    hbi_prog_reset(&p);
    {
        size_t pa = hbi_p_const(&p, hbi_builtin(f.s, "proc.args"));
        size_t one = hbi_p_const(&p, j_bigint_from_i64(f.s, 1));
        size_t three = hbi_p_const(&p, j_bigint_from_i64(f.s, 3));
        size_t cw = hbi_p_const(&p, hbi_builtin(f.s, "stdout.write"));
        size_t bad = hbi_p_const(&p, hbi_str(f.s, "args-bad\n"));

        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)pa);       /* 0 */
        hbi_p_op(&p, JO_CALL, 0);                        /* 1 -> arr */
        hbi_p_op(&p, JO_LEN, 0);                         /* 2 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)three);    /* 3 */
        hbi_p_op(&p, JO_EQ, 0);                          /* 4 */
        hbi_p_op(&p, JO_JUMP_IF_FALSE, 16);              /* 5 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)pa);       /* 6 */
        hbi_p_op(&p, JO_CALL, 0);                        /* 7 -> fresh arr */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)one);      /* 8 */
        hbi_p_op(&p, JO_ARRAY_GET, 0);                   /* 9 -> "b two" */
        hbi_p_op(&p, JO_STORE_LOCAL, 0);                 /* 10 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 11 */
        hbi_p_op(&p, JO_LOAD_LOCAL, 0);                  /* 12 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 13 */
        hbi_p_op(&p, JO_POP, 0);                         /* 14 */
        hbi_p_op(&p, JO_RET, 0);                         /* 15 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 16 bad */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)bad);      /* 17 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 18 */
        hbi_p_op(&p, JO_POP, 0);                         /* 19 */
        hbi_p_op(&p, JO_RET, 0);                         /* 20 */
    }
    hbi_p_fn(&p, &f, "main", 0, 1);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, args, 4, TIMEOUT, &r);
    hbi_expect_full(&r, 0, "b two", NULL);
    hbi_run_free(&r);
    hbi_fixture_end(&f);
}

/* ---- RN-J-P-07/P-14: proc.env hit / empty / missing three-state ----------- */

static void test_proc_env(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;

    hbi_set_env("HBI_PROBE_VAL", "env value works\n");
    hbi_set_env("HBI_PROBE_EMPTY", "");
    hbi_unset_env("HBI_PROBE_MISSING");

    hbi_fixture_begin(&f, "_env.jbc");
    hbi_prog_reset(&p);
    {
        size_t pe = hbi_p_const(&p, hbi_builtin(f.s, "proc.env"));
        size_t n1 = hbi_p_const(&p, hbi_str(f.s, "HBI_PROBE_VAL"));
        size_t ne = hbi_p_const(&p, hbi_str(f.s, "HBI_PROBE_EMPTY"));
        size_t nm = hbi_p_const(&p, hbi_str(f.s, "HBI_PROBE_MISSING"));
        size_t nul = hbi_p_const(&p, j_value_null());
        size_t cw = hbi_p_const(&p, hbi_builtin(f.s, "stdout.write"));
        size_t m_len0 = hbi_p_const(&p, hbi_str(f.s, "env-empty-len0\n"));
        size_t m_null = hbi_p_const(&p, hbi_str(f.s, "missing-is-null\n"));
        size_t m_bad1 = hbi_p_const(&p, hbi_str(f.s, "env-empty-is-null\n"));
        size_t m_bad2 = hbi_p_const(&p, hbi_str(f.s, "missing-not-null\n"));
        (void)m_bad2;

        /* hit */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)pe);       /* 0 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)n1);       /* 1 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 2 */
        hbi_p_op(&p, JO_STORE_LOCAL, 0);                 /* 3 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 4 */
        hbi_p_op(&p, JO_LOAD_LOCAL, 0);                  /* 5 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 6 */
        hbi_p_op(&p, JO_POP, 0);                         /* 7 */
        /* empty: strict len-0 string vs JV_NULL distinction */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)pe);       /* 8 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)ne);       /* 9 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 10 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)nul);      /* 11 */
        hbi_p_op(&p, JO_VALUE_EQ, 0);                    /* 12 */
        hbi_p_op(&p, JO_JUMP_IF_TRUE, 29);               /* 13 -> bad1 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 14 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)m_len0);   /* 15 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 16 */
        hbi_p_op(&p, JO_POP, 0);                         /* 17 */
        /* missing: JV_NULL */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)pe);       /* 18 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)nm);       /* 19 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 20 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)nul);      /* 21 */
        hbi_p_op(&p, JO_VALUE_EQ, 0);                    /* 22 */
        hbi_p_op(&p, JO_JUMP_IF_FALSE, 33);              /* 23 -> bad2 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 24 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)m_null);   /* 25 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 26 */
        hbi_p_op(&p, JO_POP, 0);                         /* 27 */
        hbi_p_op(&p, JO_RET, 0);                         /* 28 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 29 bad1 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)m_bad1);   /* 30 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 31 */
        hbi_p_op(&p, JO_RET, 0);                         /* 32 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 33 bad2 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)m_bad2);   /* 34 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 35 */
        hbi_p_op(&p, JO_RET, 0);                         /* 36 */
    }
    hbi_p_fn(&p, &f, "main", 0, 1);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 0,
                    "env value works\nenv-empty-len0\nmissing-is-null\n",
                    NULL);
    hbi_run_free(&r);
    hbi_fixture_end(&f);
    hbi_unset_env("HBI_PROBE_VAL");
    hbi_unset_env("HBI_PROBE_EMPTY");
}

/* ---- RN-J-P-10 (runner-side property form): clocks ------------------------ */

static void test_clocks(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;

    hbi_fixture_begin(&f, "_clocks.jbc");
    hbi_prog_reset(&p);
    {
        size_t tm = hbi_p_const(&p, hbi_builtin(f.s, "time.monotonic_ms"));
        size_t tu = hbi_p_const(&p, hbi_builtin(f.s, "time.unix_ms"));
        size_t lo;
        size_t hi;
        size_t cw = hbi_p_const(&p, hbi_builtin(f.s, "stdout.write"));
        size_t okm = hbi_p_const(&p, hbi_str(f.s, "mono-ok\ntime-ok\n"));
        size_t badm = hbi_p_const(&p, hbi_str(f.s, "clocks-bad\n"));
        JValue lo_big;
        JValue hi_big;
        CHECK(j_bigint_parse(f.s, "1767225600000", 13, &lo_big) == JR_OK);
        CHECK(j_bigint_parse(f.s, "4102444800000", 13, &hi_big) == JR_OK);
        lo = hbi_p_const(&p, lo_big);
        hi = hbi_p_const(&p, hi_big);

        /* monotonic non-decreasing: bad iff t1 > t2 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)tm);       /* 0 */
        hbi_p_op(&p, JO_CALL, 0);                        /* 1 -> t1 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)tm);       /* 2 */
        hbi_p_op(&p, JO_CALL, 0);                        /* 3 -> t2 */
        hbi_p_op(&p, JO_CMP_GT, 0);                      /* 4: t1 > t2? */
        hbi_p_op(&p, JO_JUMP_IF_TRUE, 20);               /* 5 -> bad */
        /* unix_ms >= lo: bad iff u < lo */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)tu);       /* 6 */
        hbi_p_op(&p, JO_CALL, 0);                        /* 7 -> u */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)lo);       /* 8 */
        hbi_p_op(&p, JO_CMP_LT, 0);                      /* 9: u < lo? */
        hbi_p_op(&p, JO_JUMP_IF_TRUE, 20);               /* 10 -> bad */
        /* unix_ms <= hi: bad iff u2 > hi */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)tu);       /* 11 */
        hbi_p_op(&p, JO_CALL, 0);                        /* 12 -> u2 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)hi);       /* 13 */
        hbi_p_op(&p, JO_CMP_GT, 0);                      /* 14: u2 > hi? */
        hbi_p_op(&p, JO_JUMP_IF_TRUE, 20);               /* 15 -> bad */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 16 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)okm);      /* 17 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 18 */
        hbi_p_op(&p, JO_RET, 0);                         /* 19 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cw);       /* 20 bad */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)badm);     /* 21 */
        hbi_p_op(&p, JO_CALL, 1);                        /* 22 */
        hbi_p_op(&p, JO_RET, 0);                         /* 23 */
    }
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 0, "mono-ok\ntime-ok\n", NULL);
    hbi_run_free(&r);
    hbi_fixture_end(&f);
}

/* ---- RN-J-P-03: the exception bridge through the runner ------------------- */

static void test_bridge_uncaught(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;

    /* HostNotFound with a line table (CALL at unit 2 -> table line 9). */
    hbi_fixture_begin(&f, "_uncaught_lines.jbc");
    hbi_prog_reset(&p);
    prog_bare_call(&p, &f, "fs.read_text", hbi_str(f.s, k_missing));
    {
        JValue fn = hbi_p_fn(&p, &f, "main", 0, 0);
        uint32_t lines[5];
        size_t i;
        for (i = 0; i < 5; ++i) {
            lines[i] = (uint32_t)i + 7;
        }
        j_vm_function_set_line_table(f.s, fn, lines);
    }
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 1, NULL,
                    hbi_uncaught_msg("HostNotFound", "fs.read_text: not-found",
                                     "main", 9));
    hbi_run_free(&r);
    hbi_fixture_end(&f);

    /* Without a line table the origin line prints as 0. */
    hbi_fixture_begin(&f, "_uncaught_nolines.jbc");
    hbi_prog_reset(&p);
    prog_bare_call(&p, &f, "fs.read_text", hbi_str(f.s, k_missing));
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 1, NULL,
                    hbi_uncaught_msg("HostNotFound", "fs.read_text: not-found",
                                     "main", 0));
    hbi_run_free(&r);
    hbi_fixture_end(&f);

    /* HostBadArg: a path constant with an embedded NUL (the textual-key
     * rule fires before any OS call). */
    hbi_fixture_begin(&f, "_uncaught_badarg.jbc");
    hbi_prog_reset(&p);
    prog_bare_call(&p, &f, "fs.read_text", hbi_str_bytes(f.s, "bad\0path", 8));
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 1, NULL,
                    hbi_uncaught_msg("HostBadArg", "fs.read_text: bad-arg",
                                     "main", 0));
    hbi_run_free(&r);
    hbi_fixture_end(&f);

    /* HostRange: reading a 16 MiB + 1 byte file (frozen read cap). */
    {
        char big[64];
        hbi_temp_name("_toobig.bin", big, sizeof big);
        {
            JState* s = j_rt_new();
            char* junk = (char*)malloc(((size_t)1 << 24) + 2);
            CHECK(s != NULL && junk != NULL);
            memset(junk, 'A', ((size_t)1 << 24) + 1);
            CHECK(j_fs_write_file(s, big, strlen(big), junk,
                                  ((size_t)1 << 24) + 1) == JR_OK);
            j_rt_free(s);
            free(junk);
        }
        hbi_fixture_begin(&f, "_uncaught_range.jbc");
        hbi_prog_reset(&p);
        prog_bare_call(&p, &f, "fs.read_text", hbi_str(f.s, big));
        hbi_p_fn(&p, &f, "main", 0, 0);
        hbi_fixture_write(&f);
        hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
        hbi_expect_full(&r, 1, NULL,
                        hbi_uncaught_msg("HostRange", "fs.read_text: range",
                                         "main", 0));
        hbi_run_free(&r);
        hbi_fixture_end(&f);
        remove(big);
    }

    /* HostInvalidUtf8: file content bytes FF FE. */
    {
        char bad[64];
        hbi_temp_name("_badutf.bin", bad, sizeof bad);
        {
            JState* s = j_rt_new();
            CHECK(s != NULL);
            CHECK(j_fs_write_file(s, bad, strlen(bad), "\xff\xfe", 2) ==
                  JR_OK);
            j_rt_free(s);
        }
        hbi_fixture_begin(&f, "_uncaught_utf8.jbc");
        hbi_prog_reset(&p);
        prog_bare_call(&p, &f, "fs.read_text", hbi_str(f.s, bad));
        hbi_p_fn(&p, &f, "main", 0, 0);
        hbi_fixture_write(&f);
        hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
        hbi_expect_full(
            &r, 1, NULL,
            hbi_uncaught_msg("HostInvalidUtf8", "fs.read_text: invalid-utf8",
                             "main", 0));
        hbi_run_free(&r);
        hbi_fixture_end(&f);
        remove(bad);
    }

    /* HostIO: reading a directory target. */
    hbi_fixture_begin(&f, "_uncaught_io.jbc");
    hbi_prog_reset(&p);
    prog_bare_call(&p, &f, "fs.read_text", hbi_str(f.s, "."));
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 1, NULL,
                    hbi_uncaught_msg("HostIO", "fs.read_text: io", "main", 0));
    hbi_run_free(&r);
    hbi_fixture_end(&f);
}

static void test_bridge_caught(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;
    JValue hnf;

    /* Exact-class catch: except HostNotFound around a missing read.  The
     * program-visible class handle comes from this fixture state's own
     * registry (contract 2.4 program channel). */
    hbi_fixture_begin(&f, "_caught_exact.jbc");
    hnf = j_host_bind_class(f.s, "HostNotFound", 12);
    CHECK(hnf.tag == JV_OBJECT);
    j_root_push(f.s, &hnf);
    hbi_prog_reset(&p);
    prog_catch_marker(&p, &f, "fs.read_text", hbi_str(f.s, k_missing), hnf,
                      "caught-hostnotfound\n");
    hbi_p_fn(&p, &f, "main", 0, 1);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 0, "caught-hostnotfound\n", NULL);
    hbi_run_free(&r);
    hbi_fixture_end(&f);

    /* Base-class catch: HostError catches the HostIO of reading "." */
    hbi_fixture_begin(&f, "_caught_base.jbc");
    {
        JValue herr = j_host_bind_class(f.s, "HostError", 9);
        CHECK(herr.tag == JV_OBJECT);
        j_root_push(f.s, &herr);
        hbi_prog_reset(&p);
        prog_catch_marker(&p, &f, "fs.read_text", hbi_str(f.s, "."), herr,
                          "caught-hostio-via-base\n");
    }
    hbi_p_fn(&p, &f, "main", 0, 1);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 0, "caught-hostio-via-base\n", NULL);
    hbi_run_free(&r);
    hbi_fixture_end(&f);

    /* Wrong class does NOT catch: except HostBadArg around HostNotFound
     * escapes uncaught (exact-class matching, contract 2.4). */
    hbi_fixture_begin(&f, "_caught_mismatch.jbc");
    {
        JValue hba = j_host_bind_class(f.s, "HostBadArg", 10);
        CHECK(hba.tag == JV_OBJECT);
        j_root_push(f.s, &hba);
        hbi_prog_reset(&p);
        prog_catch_marker(&p, &f, "fs.read_text", hbi_str(f.s, k_missing),
                          hba, "wrongly-caught\n");
    }
    hbi_p_fn(&p, &f, "main", 0, 1);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(
        &r, 1, NULL,
        hbi_uncaught_msg("HostNotFound", "fs.read_text: not-found", "main",
                         0));
    hbi_run_free(&r);
    hbi_fixture_end(&f);
}

static void test_finally_and_stderr_order(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;

    /* finally executes while the Host exception continues to escape. */
    hbi_fixture_begin(&f, "_finally.jbc");
    hbi_prog_reset(&p);
    prog_finally_marker(&p, &f, "fs.read_text", hbi_str(f.s, k_missing),
                        "finally-ran\n");
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(
        &r, 1, "finally-ran\n",
        hbi_uncaught_msg("HostNotFound", "fs.read_text: not-found", "main",
                         0));
    hbi_run_free(&r);
    hbi_fixture_end(&f);

    /* stderr.write bytes precede the runner's Uncaught block (single
     * stream, call order frozen by RN-J 5.8). */
    hbi_fixture_begin(&f, "_stderr_order.jbc");
    hbi_prog_reset(&p);
    {
        size_t ew = hbi_p_const(&p, hbi_builtin(f.s, "stderr.write"));
        size_t sm = hbi_p_const(&p, hbi_str(f.s, "before-crash\n"));
        size_t fr = hbi_p_const(&p, hbi_builtin(f.s, "fs.read_text"));
        size_t fm = hbi_p_const(&p, hbi_str(f.s, k_missing));
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)ew);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)sm);
        hbi_p_op(&p, JO_CALL, 1);
        hbi_p_op(&p, JO_POP, 0);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)fr);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)fm);
        hbi_p_op(&p, JO_CALL, 1);
        hbi_p_op(&p, JO_POP, 0);
        hbi_p_op(&p, JO_RET, 0);
    }
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 1, NULL,
                    "before-crash\n"
                    "Uncaught HostNotFound: fs.read_text: not-found\n"
                    "  at main:0\n");
    hbi_run_free(&r);
    hbi_fixture_end(&f);
}

/* ---- RN-J-P-13: builtin as class method (receiver consumed, v2 class
 * method table with a HOST_BUILTIN fn_ref) ---------------------------------- */

static void test_method_table(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;

    hbi_fixture_begin(&f, "_method.jbc");
    {
        JValue cls = hbi_class(f.s, "Announcer", j_value_null());
        JValue mname = hbi_str(f.s, "tell");
        JValue mfns[1];
        size_t cls_i;
        size_t tell_i;
        size_t msg_i;
        j_root_push(f.s, &cls);
        mfns[0] = hbi_builtin(f.s, "stdout.write");
        j_class_set_method_table(f.s, cls, &mname, mfns, 1);
        hbi_prog_reset(&p);
        cls_i = hbi_p_const(&p, cls);
        tell_i = hbi_p_const(&p, mname);
        msg_i = hbi_p_const(&p, hbi_str(f.s, "via-method\n"));
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)cls_i); /* 0 */
        hbi_p_op(&p, JO_NEW_OBJECT, 0);               /* 1 -> obj */
        hbi_p_op(&p, JO_LOAD_METHOD, (uint32_t)tell_i); /* 2 -> bm */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)msg_i); /* 3 */
        hbi_p_op(&p, JO_CALL, 1);                     /* 4: argc 1 only */
        hbi_p_op(&p, JO_POP, 0);                      /* 5 */
        hbi_p_op(&p, JO_LOAD_NULL, 0);                /* 6 */
        hbi_p_op(&p, JO_RET, 0);                      /* 7 */
    }
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    /* argc == 1: receiver consumed, not injected.  An injected receiver
     * would make the native arity check fail (exit 5). */
    hbi_expect_full(&r, 0, "via-method\n", NULL);
    hbi_run_free(&r);
    hbi_fixture_end(&f);
}

/* ---- RN-J 4.2: one step per builtin call (thunk work not counted) --------- */

static void test_step_accounting(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;
    char path[64];
    const char* args6[] = {"--max-steps", "6"};
    const char* args5[] = {"--max-steps", "5"};

    hbi_temp_name(".txt", path, sizeof path);
    hbi_fixture_begin(&f, "_steps.jbc");
    hbi_prog_reset(&p);
    {
        size_t fw = hbi_p_const(&p, hbi_builtin(f.s, "fs.write_text"));
        size_t pi = hbi_p_const(&p, hbi_str(f.s, path));
        size_t ci = hbi_p_const(&p, hbi_str(f.s, "written-in-6-steps"));
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)fw); /* 0 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)pi); /* 1 */
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)ci); /* 2 */
        hbi_p_op(&p, JO_CALL, 2);                  /* 3: the 4th step */
        hbi_p_op(&p, JO_POP, 0);                   /* 4 */
        hbi_p_op(&p, JO_RET, 0);                   /* 5: the 6th step */
    }
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    /* Exactly 6 steps: the whole body including the file-writing CALL. */
    hbi_run_fixture(&f, args6, 2, TIMEOUT, &r);
    hbi_expect_ok(&r);
    hbi_run_free(&r);
    CHECK_C(hbi_file_size(path) == (long)strlen("written-in-6-steps"));
    /* 5 steps run the CALL (step 4) but stop before RET: the thunk's file
     * work happened inside the CALL's single step and cannot be undone by
     * the budget (RN-J 4.2 frozen stance). */
    remove(path);
    hbi_run_fixture(&f, args5, 2, TIMEOUT, &r);
    hbi_expect_full(&r, 5, NULL,
                    "jadeer-vm: runtime error step-limit at main:0\n");
    hbi_run_free(&r);
    {
        char* bytes = NULL;
        size_t blen = 0;
        hbi_read_file_bytes(path, &bytes, &blen);
        CHECK_C(blen == strlen("written-in-6-steps"));
        CHECK_C(memcmp(bytes, "written-in-6-steps", blen) == 0);
        free(bytes);
    }
    remove(path);
    hbi_fixture_end(&f);
}

/* ---- RN-J-N-07: --no-builtins ---------------------------------------------- */

static void test_no_builtins(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;
    const char* nb[] = {"--no-builtins"};
    const char* nb_dup[] = {"--no-builtins", "--no-builtins"};
    const char* nb_help[] = {"--no-builtins", "m.jbc", "--help"};

    /* v2 builtin program: load fails with the frozen missing-builtin line. */
    hbi_fixture_begin(&f, "_nb_v2.jbc");
    hbi_prog_reset(&p);
    prog_bare_call(&p, &f, "fs.read_text", hbi_str(f.s, k_missing));
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, nb, 1, TIMEOUT, &r);
    hbi_expect_load(&r, f.path, "missing builtin");
    hbi_run_free(&r);
    /* Without the option the same program exits 1 (uncaught HostNotFound):
     * the option, not the image, makes the difference. */
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(
        &r, 1, NULL,
        hbi_uncaught_msg("HostNotFound", "fs.read_text: not-found", "main",
                         0));
    hbi_run_free(&r);
    hbi_fixture_end(&f);

    /* v1 program: --no-builtins must not hurt it. */
    hbi_fixture_begin(&f, "_nb_v1.jbc");
    hbi_module_ok_main(&f);
    hbi_fixture_write(&f);
    {
        HbiHeader h;
        hbi_read_header(f.path, &h);
        CHECK_C(h.version == 3u); /* VM v3: single accepted format */
    }
    hbi_run_fixture(&f, nb, 1, TIMEOUT, &r);
    hbi_expect_ok(&r);
    hbi_run_free(&r);
    hbi_fixture_end(&f);

    /* Duplicate option -> frozen usage error. */
    hbi_run_vm(nb_dup, 2, NULL, TIMEOUT, &r);
    hbi_expect_usage(&r, "duplicate option '--no-builtins'");
    hbi_run_free(&r);

    /* Help precedence survives the new option (Errata-C1 unchanged). */
    hbi_run_vm(nb_help, 3, NULL, TIMEOUT, &r);
    CHECK_C(r.exit_code == 0 && r.err_len == 0 && r.timed_out == 0);
    hbi_expect_out_contains(&r, "  --no-builtins                Run without "
                                 "host builtins; ");
    hbi_run_free(&r);
}

/* ---- RN-J-N-09/3.6: version-compatibility matrix (runner side) ------------ */

/* Minimal runnable payload (v1 grammar): #0 "m" #1 "f" #2 fn(RET) #3 module.
 * Hand-assembled from the frozen record grammar (RN-I-B 4), so the same
 * bytes are a valid v1 (version=1) or v2 (version=2, no HOST records). */
static void minimal_payload(HbiBuf* b) {
    static const unsigned char str_m[] = {0x01, 0x00, 0x00, 0x00, 'm'};
    static const unsigned char str_f[] = {0x01, 0x00, 0x00, 0x00, 'f'};
    unsigned char fn[29];
    unsigned char module[17];
    memset(fn, 0, sizeof fn);
    fn[0] = 1; fn[1] = 0; fn[2] = 0; fn[3] = 0;     /* name ref #1 */
    fn[17] = 1; fn[18] = 0; fn[19] = 0; fn[20] = 0; /* code_len = 1 */
    fn[21] = 0x00; fn[22] = 0x00; fn[23] = 0x00; fn[24] = 0x14; /* RET */
    fn[25] = 0; fn[26] = 0; fn[27] = 0; fn[28] = 0; /* ex_count = 0 */
    memset(module, 0, sizeof module);
    module[0] = 0x03;                               /* module subtype */
    module[5] = 1; module[6] = 0; module[7] = 0; module[8] = 0; /* fns = 1 */
    module[9] = 2; module[10] = 0; module[11] = 0; module[12] = 0; /* fn #2 */
    hbi_rec(b, 0x04, str_m, 5);
    hbi_rec(b, 0x04, str_f, 5);
    hbi_rec(b, 0x0A, fn, 29);
    hbi_rec(b, 0x09, module, 17);
}

/* Minimal payload plus an extra STRING and a HOST_* record referring to a
 * given name (used for the missing-builtin / missing-class negatives). */
static void host_payload(HbiBuf* b, unsigned char host_tag,
                         const char* name) {
    unsigned char strrec[5 + 64];
    unsigned char host[4];
    uint32_t nlen = (uint32_t)strlen(name);
    minimal_payload(b);
    strrec[0] = (unsigned char)(nlen & 0xFFu);
    strrec[1] = (unsigned char)((nlen >> 8) & 0xFFu);
    strrec[2] = 0;
    strrec[3] = 0;
    memcpy(strrec + 4, name, nlen);
    hbi_rec(b, 0x04, strrec, 4u + nlen);
    host[0] = 4; /* name_ref = pool #4 (after the 4 base records) */
    host[1] = 0;
    host[2] = 0;
    host[3] = 0;
    hbi_rec(b, host_tag, host, 4);
}

static void test_version_matrix(void) {
    HbiRun r;
    char path[300];
    char name[64];
    HbiBuf payload;
    int variant;

    /* v1-compatible bytes marked version 3: the v3 runner loads and runs
     * them (no HOST records; v3 is the single accepted format). */
    memset(&payload, 0, sizeof payload);
    minimal_payload(&payload);
    hbi_temp_name("_v2plain.jbc", path, sizeof path);
    hbi_write_crafted(path, 3u, 1u, 4u, 3u, 0u, 0u, &payload, 1, 0);
    {
        char argv1[320];
        const char* args[] = {argv1, "--entry", "f"};
        CHECK(snprintf(argv1, sizeof argv1, "%s", path) >= 0);
        hbi_run_vm(args, 3, NULL, TIMEOUT, &r);
        hbi_expect_ok(&r);
        hbi_run_free(&r);
    }
    remove(path);
    free(payload.data);

    for (variant = 0; variant < 7; ++variant) {
        const char* args[1];
        memset(&payload, 0, sizeof payload);
        CHECK(snprintf(name, sizeof name, "%s_%02d.jbc", "hbi_matrix",
                       variant) >= 0);
        args[0] = name;
        switch (variant) {
        case 0: /* v3 with an unregistered builtin name -> missing builtin */
            host_payload(&payload, 0x0C, "fs.nope");
            hbi_write_crafted(name, 3u, 1u, 6u, 3u, 0u, 0u, &payload, 1, 0);
            hbi_run_vm(args, 1, NULL, TIMEOUT, &r);
            hbi_expect_load(&r, name, "missing builtin");
            break;
        case 1: /* v3 with an unregistered Host class name -> same channel */
            host_payload(&payload, 0x0D, "NopeClass");
            hbi_write_crafted(name, 3u, 1u, 6u, 3u, 0u, 0u, &payload, 1, 0);
            hbi_run_vm(args, 1, NULL, TIMEOUT, &r);
            hbi_expect_load(&r, name, "missing builtin");
            break;
        case 2: /* v3 with a registered builtin name -> loads and runs */
            host_payload(&payload, 0x0C, "fs.read_text");
            hbi_write_crafted(name, 3u, 1u, 6u, 3u, 0u, 0u, &payload, 1, 0);
            {
                const char* rargs[] = {name, "--entry", "f"};
                hbi_run_vm(rargs, 3, NULL, TIMEOUT, &r);
            }
            hbi_expect_ok(&r);
            break;
        case 3: /* v1 header (old accepted format) -> v3-only version reject */
            host_payload(&payload, 0x0C, "fs.read_text");
            hbi_write_crafted(name, 1u, 1u, 6u, 3u, 0u, 0u, &payload, 1, 0);
            hbi_run_vm(args, 1, NULL, TIMEOUT, &r);
            hbi_expect_version_number_reject(&r, name, 1u);
            break;
        case 4: /* v3 HOST name_ref resolves to a non-STRING record */
            {
                unsigned char boolt[1];
                unsigned char str_f[] = {0x01, 0x00, 0x00, 0x00, 'f'};
                unsigned char fn[29];
                unsigned char module[17];
                unsigned char host[4];
                boolt[0] = 1;
                memset(fn, 0, sizeof fn);
                fn[0] = 2; /* name ref #2 ("f") */
                fn[17] = 1; fn[21] = 0x00; fn[22] = 0x00; fn[23] = 0x00;
                fn[24] = 0x14;
                memset(module, 0, sizeof module);
                module[0] = 0x03;
                module[1] = 1; /* name ref #1 ("f") */
                module[5] = 1;
                module[9] = 3; /* fn #3 */
                hbi_rec(&payload, 0x01, boolt, 1);      /* #0 BOOL */
                hbi_rec(&payload, 0x04, str_f, 5);      /* #1 "m"? no: "f" */
                hbi_rec(&payload, 0x04, str_f, 5);      /* #2 "f" */
                hbi_rec(&payload, 0x0A, fn, 29);        /* #3 fn */
                hbi_rec(&payload, 0x09, module, 17);    /* #4 module */
                host[0] = 0;                            /* name_ref -> BOOL */
                host[1] = 0; host[2] = 0; host[3] = 0;
                hbi_rec(&payload, 0x0C, host, 4);       /* #5 HOST_BUILTIN */
                hbi_write_crafted(name, 3u, 1u, 6u, 4u, 0u, 0u, &payload, 1,
                                  0);
            }
            hbi_run_vm(args, 1, NULL, TIMEOUT, &r);
            hbi_expect_load(&r, name, "invalid bytecode image");
            break;
        case 5: /* HOST body_len != 4 -> BAD_ENCODING */
            minimal_payload(&payload);
            {
                unsigned char host[5];
                memset(host, 0xAA, sizeof host);
                hbi_rec(&payload, 0x0C, host, 5);
            }
            hbi_write_crafted(name, 3u, 1u, 5u, 3u, 0u, 0u, &payload, 1, 0);
            hbi_run_vm(args, 1, NULL, TIMEOUT, &r);
            hbi_expect_load(&r, name, "invalid bytecode image");
            break;
        default: /* version 4 -> BAD_VERSION (version 3 is now accepted) */
            minimal_payload(&payload);
            hbi_write_crafted(name, 4u, 1u, 4u, 3u, 0u, 0u, &payload, 1, 0);
            hbi_run_vm(args, 1, NULL, TIMEOUT, &r);
            hbi_expect_version_number_reject(&r, name, 4u);
            break;
        }
        hbi_run_free(&r);
        remove(name);
        free(payload.data);
    }

    /* Bad magic -> the same unsupported-version classification. */
    {
        static const unsigned char str_m[] = {0x01, 0x00, 0x00, 0x00, 'm'};
        static const unsigned char str_f[] = {0x01, 0x00, 0x00, 0x00, 'f'};
        unsigned char fn[29];
        unsigned char module[17];
        unsigned char hdr[32];
        uint64_t sum;
        HbiBuf img;
        memset(fn, 0, sizeof fn);
        fn[0] = 1;
        fn[17] = 1; fn[24] = 0x14;
        memset(module, 0, sizeof module);
        module[0] = 0x03;
        module[5] = 1;
        module[9] = 2;
        memset(&img, 0, sizeof img);
        memcpy(hdr, "XXXXXXXX", 8);
        hdr[8] = 1;
        hdr[12] = 1;
        hdr[16] = 4;
        hdr[20] = 3;
        hbi_buf_put(&img, hdr, 32);
        hbi_rec(&img, 0x04, str_m, 5);
        hbi_rec(&img, 0x04, str_f, 5);
        hbi_rec(&img, 0x0A, fn, 29);
        hbi_rec(&img, 0x09, module, 17);
        sum = hbi_fnv1a(img.data, img.len);
        hbi_buf_u32(&img, (uint32_t)(sum & 0xFFFFFFFFu));
        hbi_buf_u32(&img, (uint32_t)(sum >> 32));
        hbi_temp_name("_badmagic.jbc", path, sizeof path);
        hbi_write_raw(path, (const char*)img.data, img.len);
        {
            const char* args[] = {path};
            hbi_run_vm(args, 1, NULL, TIMEOUT, &r);
            hbi_expect_load(&r, path, "unsupported .jbc version");
            hbi_run_free(&r);
        }
        remove(path);
        free(img.data);
    }
}

/* ---- RN-J-P-08 (runner slice): bc.save_file writes the caller module ------ */

static void test_bc_save_e2e(void) {
    HbiFixture f;
    HbiRun r;
    HbiProg p;
    char out[64];

    hbi_temp_name(".jbc", out, sizeof out);
    hbi_fixture_begin(&f, "_selfsave.jbc");
    hbi_prog_reset(&p);
    {
        size_t bf = hbi_p_const(&p, hbi_builtin(f.s, "bc.save_file"));
        size_t oi = hbi_p_const(&p, hbi_str(f.s, out));
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)bf);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)oi);
        hbi_p_op(&p, JO_CALL, 1);
        hbi_p_op(&p, JO_POP, 0);
        hbi_p_op(&p, JO_RET, 0);
    }
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_ok(&r);
    hbi_run_free(&r);
    /* The product is the caller module's own image, byte-identical to the
     * fixture file (the runner loaded exactly that closure). */
    {
        char* a = NULL;
        char* b = NULL;
        size_t alen = 0;
        size_t blen = 0;
        hbi_read_file_bytes(f.path, &a, &alen);
        hbi_read_file_bytes(out, &b, &blen);
        CHECK_C(alen == blen);
        CHECK_C(alen > 0 && memcmp(a, b, alen) == 0);
        free(a);
        free(b);
    }
    remove(out);
    hbi_fixture_end(&f);

    /* Empty path -> HostBadArg escape (frozen message via the runner). */
    hbi_fixture_begin(&f, "_selfsave_bad.jbc");
    hbi_prog_reset(&p);
    {
        size_t bf = hbi_p_const(&p, hbi_builtin(f.s, "bc.save_file"));
        size_t oi = hbi_p_const(&p, hbi_str(f.s, ""));
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)bf);
        hbi_p_op(&p, JO_LOAD_CONST, (uint32_t)oi);
        hbi_p_op(&p, JO_CALL, 1);
        hbi_p_op(&p, JO_POP, 0);
        hbi_p_op(&p, JO_RET, 0);
    }
    hbi_p_fn(&p, &f, "main", 0, 0);
    hbi_fixture_write(&f);
    hbi_run_fixture(&f, NULL, 0, TIMEOUT, &r);
    hbi_expect_full(&r, 1, NULL,
                    hbi_uncaught_msg("HostBadArg", "bc.save_file: bad-arg",
                                     "main", 0));
    hbi_run_free(&r);
    hbi_fixture_end(&f);
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    hbi_init(argc, argv);
    test_streams();
    test_fs_roundtrip();
    test_list_dir();
    test_proc_args();
    test_proc_env();
    test_clocks();
    test_bridge_uncaught();
    test_bridge_caught();
    test_finally_and_stderr_order();
    test_method_table();
    test_step_accounting();
    test_no_builtins();
    test_version_matrix();
    test_bc_save_e2e();
    return hbi_report("hbi runner");
}
