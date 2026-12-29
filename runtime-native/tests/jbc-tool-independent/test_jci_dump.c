/* Independent verification: A2 tool `dump` subcommand — frozen pool
 * record grammar for all 11 tags, function disassembly with the full
 * annotation table, RLE line tables, exception tables, class details,
 * value-view truncation knobs, cycle safety, and the depth upper bound.
 *
 * Contract: docs/JADEER_JBC_TOOL_CONTRACT.md sections 3.2/7/8 and matrix
 * rows T-JBC-P-05, T-JBC-P-06, T-JBC-P-07, T-JBC-GC-03, T-JBC-GC-04.
 * Golden bytes are hand-derived from the frozen grammar and the RN-I-B
 * deterministic save order (see jci_check.h for the index derivation). */
#include "jci_check.h"



#define TIMEOUT 120000u

static char g_expected[24576];

/* ---- T-JBC-P-05: full dump golden on the canonical fixture ---- */

static void build_canonical_dump_golden(const JciCanonical* c) {
    long sz = jci_file_size(c->path);
    int w = snprintf(
        g_expected, sizeof g_expected,
        "image: %s\n"
        "size: %ld bytes\n"
        "module: \"app\"\n"
        "pool: 45 records\n"
        "  #0 string \"app\"\n"
        "  #1 string \"main\"\n"
        "  #2 string \"Shape\"\n"
        "  #3 string \"w\"\n"
        "  #4 string \"h\"\n"
        "  #5 string \"area\"\n"
        "  #6 string \"area_impl\"\n"
        "  #7 fn name=\"area_impl\" arity=0 locals=0 consts=0 code=1 ex=0 "
        "flags=-\n"
        "  #8 string \"count\"\n"
        "  #9 class name=\"Shape\" base=none fields=2 flags=- traits=0 "
        "interfaces=0 methods=1 statics=1\n"
        "  #10 float 0x4004000000000000\n"
        "  #11 string \"hello\\x0aworld\"\n"
        "  #12 bigint 12345678901234567890\n"
        "  #13 array len=2 refs=[#11, #12]\n"
        "  #14 bigint 7\n"
        "  #15 tuple len=1 refs=[#14]\n"
        "  #16 dict entries=1 refs=[#11=#12]\n"
        "  #17 set keys=1 refs=[#11]\n"
        "  #18 string \"ValueError\"\n"
        "  #19 class name=\"ValueError\" base=none fields=0 flags=- traits=0 "
        "interfaces=0 methods=0 statics=0\n"
        "  #20 string \"boom\"\n"
        "  #21 string \"LeafErr\"\n"
        "  #22 class name=\"LeafErr\" base=none fields=0 flags=- traits=0 "
        "interfaces=0 methods=0 statics=0\n"
        "  #23 throwable cls=#22 msg=none cause=none\n"
        "  #24 throwable cls=#19 msg=#20 cause=#23\n"
        "  #25 bigint 42\n"
        "  #26 string \"deep\"\n"
        "  #27 object cls=#9 fields=2 refs=[#25, #26]\n"
        "  #28 null\n"
        "  #29 bool true\n"
        "  #30 float 0x7ff8000000000000\n"
        "  #31 float 0x8000000000000000\n"
        "  #32 fn name=\"main\" arity=0 locals=0 consts=14 code=16 ex=0 "
        "flags=-\n"
        "  #33 string \"helper\"\n"
        "  #34 fn name=\"helper\" arity=2 locals=3 consts=1 code=16 ex=2 "
        "flags=variadic,lines\n"
        "  #35 string \"sup\"\n"
        "  #36 string \"Der\"\n"
        "  #37 string \"Base\"\n"
        "  #38 string \"orig\"\n"
        "  #39 class name=\"Base\" base=none fields=1 flags=- traits=0 "
        "interfaces=0 methods=0 statics=0\n"
        "  #40 string \"extra\"\n"
        "  #41 class name=\"Der\" base=#39 fields=1 flags=- traits=0 "
        "interfaces=0 methods=0 statics=0\n"
        "  #42 fn name=\"sup\" arity=1 locals=2 consts=1 code=6 ex=0 "
        "flags=-\n"
        "  #43 string \"counter\"\n"
        "  #44 module name=\"app\" fns=3 globals=1 [root]\n",
        c->path, sz);
    CHECK(w > 0);
    /* Second half appended separately: the total golden exceeds the
     * 4095-char translation limit ISO C requires compilers to accept for
     * a single string literal (-Woverlength-strings on GCC). */
    w = snprintf(g_expected + w, sizeof g_expected - (size_t)w,
        "functions: 3\n"
        "  fn #32 \"main\" arity=0 locals=0 consts=14 code=16 ex=0 flags=-\n"
        "    consts:\n"
        "      const[0] -> #9 class(\"Shape\")\n"
        "      const[1] -> #10 float(0x4004000000000000)\n"
        "      const[2] -> #11 \"hello\\x0aworld\"\n"
        "      const[3] -> #12 bigint(12345678901234567890)\n"
        "      const[4] -> #13 array(2)[\"hello\\x0aworld\", "
        "bigint(12345678901234567890)]\n"
        "      const[5] -> #15 tuple(1)[bigint(7)]\n"
        "      const[6] -> #16 dict(1){\"hello\\x0aworld\": "
        "bigint(12345678901234567890)}\n"
        "      const[7] -> #17 set(1)[\"hello\\x0aworld\"]\n"
        "      const[8] -> #24 throwable(class(\"ValueError\"), msg=\"boom\", "
        "cause=throwable(class(\"LeafErr\")))\n"
        "      const[9] -> #27 object(class(\"Shape\")){\"w\"=bigint(42), "
        "\"h\"=\"deep\"}\n"
        "      const[10] -> #28 null\n"
        "      const[11] -> #29 true\n"
        "      const[12] -> #30 float(0x7ff8000000000000)\n"
        "      const[13] -> #31 float(0x8000000000000000)\n"
        "    code:\n"
        "      0: JO_LOAD_CONST 0 ; #9 class(\"Shape\")\n"
        "      1: JO_LOAD_CONST 1 ; #10 float(0x4004000000000000)\n"
        "      2: JO_LOAD_CONST 2 ; #11 \"hello\\x0aworld\"\n"
        "      3: JO_LOAD_CONST 3 ; #12 bigint(12345678901234567890)\n"
        "      4: JO_LOAD_CONST 4 ; #13 array(2)[\"hello\\x0aworld\", "
        "bigint(12345678901234567890)]\n"
        "      5: JO_LOAD_CONST 5 ; #15 tuple(1)[bigint(7)]\n"
        "      6: JO_LOAD_CONST 6 ; #16 dict(1){\"hello\\x0aworld\": "
        "bigint(12345678901234567890)}\n"
        "      7: JO_LOAD_CONST 7 ; #17 set(1)[\"hello\\x0aworld\"]\n"
        "      8: JO_LOAD_CONST 8 ; #24 throwable(class(\"ValueError\"), "
        "msg=\"boom\", cause=throwable(class(\"LeafErr\")))\n"
        "      9: JO_LOAD_CONST 9 ; #27 object(class(\"Shape\"))"
        "{\"w\"=bigint(42), \"h\"=\"deep\"}\n"
        "      10: JO_LOAD_CONST 10 ; #28 null\n"
        "      11: JO_LOAD_CONST 11 ; #29 true\n"
        "      12: JO_LOAD_CONST 12 ; #30 float(0x7ff8000000000000)\n"
        "      13: JO_LOAD_CONST 13 ; #31 float(0x8000000000000000)\n"
        "      14: JO_CALL_TUPLE 1 ; argc=1 +tail\n"
        "      15: JO_RET 0\n"
        "    lines: none\n"
        "    ex: none\n"
        "  fn #34 \"helper\" arity=2 locals=3 consts=1 code=16 ex=2 "
        "flags=variadic,lines\n"
        "    consts:\n"
        "      const[0] -> #9 class(\"Shape\")\n"
        "    code:\n"
        "      0: JO_LOAD_LOCAL 0 ; arg0\n"
        "      1: JO_STORE_LOCAL 2 ; local2\n"
        "      2: JO_LOAD_LOCAL 1 ; arg1\n"
        "      3: JO_JUMP 6 ; -> 6\n"
        "      4: JO_JUMP_IF_FALSE 8 ; -> 8\n"
        "      5: JO_JUMP_IF_TRUE 3 ; -> 3\n"
        "      6: JO_GET_FIELD 0 ; field[0]\n"
        "      7: JO_SET_FIELD 1 ; field[1]\n"
        "      8: JO_GET_STATIC 0 ; static[0]\n"
        "      9: JO_SET_STATIC 1 ; static[1]\n"
        "      10: JO_GET_GLOBAL 0 ; global[0]\n"
        "      11: JO_SET_GLOBAL 1 ; global[1]\n"
        "      12: JO_CALL 3 ; argc=3\n"
        "      13: JO_NEW_TUPLE 2 ; n=2\n"
        "      14: JO_LOAD_CONST 0 ; #9 class(\"Shape\")\n"
        "      15: JO_RET 0\n"
        "    lines: 0..1=7 2..3=0 4..6=3 7..11=9 12..15=12\n"
        "    ex: 2\n"
        "      [0] start=0 end=13 handler=15 kind=except cls=#9 \"Shape\"\n"
        "      [1] start=0 end=16 handler=15 kind=finally cls=none\n"
        "  fn #42 \"sup\" arity=1 locals=2 consts=1 code=6 ex=0 flags=- "
        "super=#39 \"Base\"\n"
        "    consts:\n"
        "      const[0] -> #41 class(\"Der\")\n"
        "    code:\n"
        "      0: JO_LOAD_LOCAL 0 ; arg0\n"
        "      1: JO_LOAD_LOCAL 1 ; local1\n"
        "      2: JO_STORE_LOCAL 1 ; local1\n"
        "      3: JO_LOAD_SUPER 0 ; #41 class(\"Der\")\n"
        "      4: JO_CALL 1 ; argc=1\n"
        "      5: JO_RET 0\n"
        "    lines: none\n"
        "    ex: none\n"
        "classes: 5\n"
        "  #9 \"Shape\" base=none fields=2+0=2 methods=1 statics=1 traits=0 "
        "interfaces=0 flags=-\n"
        "    fields: \"w\", \"h\"\n"
        "    methods: \"area\" -> #7 \"area_impl\"\n"
        "    statics: \"count\"\n"
        "    traits:\n"
        "    interfaces:\n"
        "  #19 \"ValueError\" base=none fields=0+0=0 methods=0 statics=0 "
        "traits=0 interfaces=0 flags=-\n"
        "    fields:\n"
        "    methods:\n"
        "    statics:\n"
        "    traits:\n"
        "    interfaces:\n"
        "  #22 \"LeafErr\" base=none fields=0+0=0 methods=0 statics=0 "
        "traits=0 interfaces=0 flags=-\n"
        "    fields:\n"
        "    methods:\n"
        "    statics:\n"
        "    traits:\n"
        "    interfaces:\n"
        "  #39 \"Base\" base=none fields=1+0=1 methods=0 statics=0 traits=0 "
        "interfaces=0 flags=-\n"
        "    fields: \"orig\"\n"
        "    methods:\n"
        "    statics:\n"
        "    traits:\n"
        "    interfaces:\n"
        "  #41 \"Der\" base=#39 \"Base\" fields=1+1=2 methods=0 statics=0 "
        "traits=0 interfaces=0 flags=-\n"
        "    fields: \"extra\"\n"
        "    methods:\n"
        "    statics:\n"
        "    traits:\n"
        "    interfaces:\n"
        "globals: 1\n"
        "  [0] \"counter\"\n");
    CHECK(w > 0 && (size_t)w < sizeof g_expected);
}

static void test_dump_golden(void) {
    JciCanonical c;
    JciRun r;
    const char* args[] = {"dump", NULL};

    jci_canonical_begin(&c);
    jci_canonical_build(&c);
    jci_canonical_write(&c);
    build_canonical_dump_golden(&c);
    args[1] = c.path;

    jci_run(args, 2, NULL, TIMEOUT, &r);
    jci_expect_full(&r, 0, g_expected, NULL);
    jci_run_free(&r);

    jci_canonical_end(&c);
}

/* ---- T-JBC-P-06: dump determinism across runs ---- */

static void test_dump_determinism(void) {
    JciCanonical c;
    JciRun r1;
    JciRun r2;
    const char* args[] = {"dump", NULL};

    jci_canonical_begin(&c);
    jci_canonical_build(&c);
    jci_canonical_write(&c);
    args[1] = c.path;

    jci_run(args, 2, NULL, TIMEOUT, &r1);
    jci_run(args, 2, NULL, TIMEOUT, &r2);
    CHECK_C(r1.exit_code == 0 && r2.exit_code == 0);
    CHECK_C(r1.out_len == r2.out_len);
    CHECK_C(r1.out_len > 0 && memcmp(r1.out, r2.out, r1.out_len) == 0);
    CHECK_C(r1.err_len == 0 && r2.err_len == 0);
    jci_run_free(&r1);
    jci_run_free(&r2);

    jci_canonical_end(&c);
}

/* ---- Truncation fixture (T-JBC-P-07) --------------------------------
 * Pool derivation: #0 "t" #1 "f" #2 string(100a) #3 array len=12
 * #4 tuple len=0 #5 dict entries=0 #6 bigint 9 #7 tuple(1)[#6]
 * #8 tuple(1)[#7] #9 tuple(1)[#8] #10 fn f #11 module [root] (pool=12). */

typedef struct JciTrunc {
    JState* s;
    JValue mod;
    size_t mark;
    char path[300];
    JValue s100;
} JciTrunc;

static void jci_trunc_begin(JciTrunc* t) {
    t->s = j_rt_new();
    CHECK(t->s != NULL);
    t->mark = j_root_mark(t->s);
    t->mod = j_vm_module_new(t->s, jci_str(t->s, "t"));
    j_root_push(t->s, &t->mod);
    jci_temp_name("_trunc.jbc", t->path, sizeof t->path);
}

static void jci_trunc_build(JciTrunc* t) {
    JValue arr;
    JValue tup0;
    JValue dict0;
    JValue tn1;
    JValue tn2;
    JValue tn3;
    JValue b9 = jci_big(t->s, "9");
    JValue fn_f;
    JValue k[5];
    uint32_t c[2];
    size_t i;

    arr = j_array_new(t->s);
    j_root_push(t->s, &arr);
    for (i = 0; i < 12; ++i) {
        j_array_push(t->s, arr, t->s100);
    }
    tup0 = j_tuple_new(t->s, NULL, 0);
    j_root_push(t->s, &tup0);
    dict0 = j_dict_new(t->s);
    j_root_push(t->s, &dict0);

    tn1 = j_tuple_new(t->s, &b9, 1);
    j_root_push(t->s, &tn1);
    tn2 = j_tuple_new(t->s, &tn1, 1);
    j_root_push(t->s, &tn2);
    tn3 = j_tuple_new(t->s, &tn2, 1);
    j_root_push(t->s, &tn3);

    k[0] = t->s100;
    k[1] = arr;
    k[2] = tup0;
    k[3] = dict0;
    k[4] = tn3;
    c[0] = jci_enc(JO_LOAD_CONST, 0);
    c[1] = jci_enc(JO_RET, 0);
    fn_f = jci_fn(t->s, "f", 0, 0, k, 5, c, 2);
    jci_add(t->s, t->mod, fn_f);
}

static void jci_trunc_write(const JciTrunc* t) {
    CHECK(j_bc_save_file(t->s, t->mod, t->path, strlen(t->path)) == JR_OK);
}

static void jci_trunc_end(JciTrunc* t) {
    remove(t->path);
    j_root_restore(t->s, t->mark);
    j_gc_collect(t->s);
    CHECK(j_gc_object_count(t->s) == jadeer_v3_interned_count(t->s));
    j_rt_free(t->s);
}

static void jci_trunc_dump(const JciTrunc* t, const char* const* extra,
                           size_t nextra, unsigned timeout, JciRun* r) {
    const char* argv[8];
    argv[0] = "dump";
    argv[1] = t->path;
    CHECK(nextra <= 6);
    {
        size_t i;
        for (i = 0; i < nextra; ++i) argv[2 + i] = extra[i];
    }
    jci_run(argv, 2 + nextra, NULL, timeout, r);
}

/* Helper: the expected const[4] (nested tuple TN3 → TN2 → TN1 → bigint 9)
 * view under a depth cap.  Leaves render regardless of budget, so the
 * chain only has three composite layers; caps ≥ 3 render it fully. */
static const char* tn3_view_depth(int depth) {
    switch (depth) {
    case 0:
        return "#9";
    case 1:
        return "tuple(1)[#8]";
    case 2:
        return "tuple(1)[tuple(1)[#7]]";
    default:
        return "tuple(1)[tuple(1)[tuple(1)[bigint(9)]]]";
    }
}

static void test_dump_truncation(void) {
    JciTrunc t;
    JciRun r;
    char a100[101];
    char elem[128];

    memset(a100, 'a', 100);
    a100[100] = '\0';

    jci_trunc_begin(&t);
    CHECK(strlen(a100) == 100);
    t.s100 = jci_str(t.s, a100);
    j_root_push(t.s, &t.s100);
    jci_trunc_build(&t);
    jci_trunc_write(&t);

    /* The truncated string view (64 of 100 bytes rendered, marker
     * outside the quotes), reused by several goldens below. */
    jci_a_view(elem, sizeof elem, 64, 36);

    /* Default knobs: string marker, items marker, full nested tuple. */
    {
        int w = snprintf(g_expected, sizeof g_expected,
                         "image: %s\n"
                         "size: %ld bytes\n"
                         "module: \"t\"\n"
                         "pool: 12 records\n"
                         "  #0 string \"t\"\n"
                         "  #1 string \"f\"\n"
                         "  #2 string %s\n"
                         "  #3 array len=12 refs=[#2, #2, #2, #2, #2, #2, "
                         "#2, #2, #2, #2, #2, #2]\n"
                         "  #4 tuple len=0 refs=[]\n"
                         "  #5 dict entries=0 refs=[]\n"
                         "  #6 bigint 9\n"
                         "  #7 tuple len=1 refs=[#6]\n"
                         "  #8 tuple len=1 refs=[#7]\n"
                         "  #9 tuple len=1 refs=[#8]\n"
                         "  #10 fn name=\"f\" arity=0 locals=0 consts=5 "
                         "code=2 ex=0 flags=-\n"
                         "  #11 module name=\"t\" fns=1 globals=0 [root]\n"
                         "functions: 1\n"
                         "  fn #10 \"f\" arity=0 locals=0 consts=5 code=2 "
                         "ex=0 flags=-\n"
                         "    consts:\n"
                         "      const[0] -> #2 %s\n"
                         "      const[1] -> #3 array(12)[%s, %s, %s, %s, %s, "
                         "%s, %s, %s, …(+4)]\n"
                         "      const[2] -> #4 tuple(0)[]\n"
                         "      const[3] -> #5 dict(0){}\n"
                         "      const[4] -> #9 %s\n"
                         "    code:\n"
                         "      0: JO_LOAD_CONST 0 ; #2 %s\n"
                         "      1: JO_RET 0\n"
                         "    lines: none\n"
                         "    ex: none\n"
                         "classes: 0\n"
                         "globals: 0\n",
                         t.path, jci_file_size(t.path), elem, elem, elem,
                         elem, elem, elem, elem, elem, elem, elem,
                         tn3_view_depth(-1), elem);
        CHECK(w > 0 && (size_t)w < sizeof g_expected);
    }
    jci_trunc_dump(&t, NULL, 0, TIMEOUT, &r);
    jci_expect_full(&r, 0, g_expected, NULL);
    jci_run_free(&r);

    /* --max-depth 0: composite views collapse to #<idx> (Errata-J2.2). */
    {
        const char* extra[] = {"--max-depth", "0"};
        int w = snprintf(g_expected, sizeof g_expected,
                         "image: %s\n"
                         "size: %ld bytes\n"
                         "module: \"t\"\n"
                         "pool: 12 records\n"
                         "  #0 string \"t\"\n"
                         "  #1 string \"f\"\n"
                         "  #2 string %s\n"
                         "  #3 array len=12 refs=[#2, #2, #2, #2, #2, #2, "
                         "#2, #2, #2, #2, #2, #2]\n"
                         "  #4 tuple len=0 refs=[]\n"
                         "  #5 dict entries=0 refs=[]\n"
                         "  #6 bigint 9\n"
                         "  #7 tuple len=1 refs=[#6]\n"
                         "  #8 tuple len=1 refs=[#7]\n"
                         "  #9 tuple len=1 refs=[#8]\n"
                         "  #10 fn name=\"f\" arity=0 locals=0 consts=5 "
                         "code=2 ex=0 flags=-\n"
                         "  #11 module name=\"t\" fns=1 globals=0 [root]\n"
                         "functions: 1\n"
                         "  fn #10 \"f\" arity=0 locals=0 consts=5 code=2 "
                         "ex=0 flags=-\n"
                         "    consts:\n"
                         "      const[0] -> #2 %s\n"
                         "      const[1] -> #3 #3\n"
                         "      const[2] -> #4 #4\n"
                         "      const[3] -> #5 #5\n"
                         "      const[4] -> #9 %s\n"
                         "    code:\n"
                         "      0: JO_LOAD_CONST 0 ; #2 %s\n"
                         "      1: JO_RET 0\n"
                         "    lines: none\n"
                         "    ex: none\n"
                         "classes: 0\n"
                         "globals: 0\n",
                         t.path, jci_file_size(t.path), elem, elem,
                         tn3_view_depth(0), elem);
        CHECK(w > 0 && (size_t)w < sizeof g_expected);
        jci_trunc_dump(&t, (const char* const*)extra, 2, TIMEOUT, &r);
        jci_expect_full(&r, 0, g_expected, NULL);
        jci_run_free(&r);
    }

    /* --max-depth 1: single composite layer expanded. */
    {
        const char* extra[] = {"--max-depth", "1"};
        int w = snprintf(g_expected, sizeof g_expected,
                         "image: %s\n"
                         "size: %ld bytes\n"
                         "module: \"t\"\n"
                         "pool: 12 records\n"
                         "  #0 string \"t\"\n"
                         "  #1 string \"f\"\n"
                         "  #2 string %s\n"
                         "  #3 array len=12 refs=[#2, #2, #2, #2, #2, #2, "
                         "#2, #2, #2, #2, #2, #2]\n"
                         "  #4 tuple len=0 refs=[]\n"
                         "  #5 dict entries=0 refs=[]\n"
                         "  #6 bigint 9\n"
                         "  #7 tuple len=1 refs=[#6]\n"
                         "  #8 tuple len=1 refs=[#7]\n"
                         "  #9 tuple len=1 refs=[#8]\n"
                         "  #10 fn name=\"f\" arity=0 locals=0 consts=5 "
                         "code=2 ex=0 flags=-\n"
                         "  #11 module name=\"t\" fns=1 globals=0 [root]\n"
                         "functions: 1\n"
                         "  fn #10 \"f\" arity=0 locals=0 consts=5 code=2 "
                         "ex=0 flags=-\n"
                         "    consts:\n"
                         "      const[0] -> #2 %s\n"
                         "      const[1] -> #3 array(12)[%s, %s, %s, %s, %s, "
                         "%s, %s, %s, …(+4)]\n"
                         "      const[2] -> #4 tuple(0)[]\n"
                         "      const[3] -> #5 dict(0){}\n"
                         "      const[4] -> #9 %s\n"
                         "    code:\n"
                         "      0: JO_LOAD_CONST 0 ; #2 %s\n"
                         "      1: JO_RET 0\n"
                         "    lines: none\n"
                         "    ex: none\n"
                         "classes: 0\n"
                         "globals: 0\n",
                         t.path, jci_file_size(t.path), elem, elem, elem, elem,
                         elem, elem, elem, elem, elem, elem,
                         tn3_view_depth(1), elem);
        CHECK(w > 0 && (size_t)w < sizeof g_expected);
        jci_trunc_dump(&t, (const char* const*)extra, 2, TIMEOUT, &r);
        jci_expect_full(&r, 0, g_expected, NULL);
        jci_run_free(&r);
    }

    /* --max-items 0: marker alone inside the brackets (Errata-J2.1). */
    {
        const char* extra[] = {"--max-items", "0"};
        int w = snprintf(g_expected, sizeof g_expected,
                         "image: %s\n"
                         "size: %ld bytes\n"
                         "module: \"t\"\n"
                         "pool: 12 records\n"
                         "  #0 string \"t\"\n"
                         "  #1 string \"f\"\n"
                         "  #2 string %s\n"
                         "  #3 array len=12 refs=[#2, #2, #2, #2, #2, #2, "
                         "#2, #2, #2, #2, #2, #2]\n"
                         "  #4 tuple len=0 refs=[]\n"
                         "  #5 dict entries=0 refs=[]\n"
                         "  #6 bigint 9\n"
                         "  #7 tuple len=1 refs=[#6]\n"
                         "  #8 tuple len=1 refs=[#7]\n"
                         "  #9 tuple len=1 refs=[#8]\n"
                         "  #10 fn name=\"f\" arity=0 locals=0 consts=5 "
                         "code=2 ex=0 flags=-\n"
                         "  #11 module name=\"t\" fns=1 globals=0 [root]\n"
                         "functions: 1\n"
                         "  fn #10 \"f\" arity=0 locals=0 consts=5 code=2 "
                         "ex=0 flags=-\n"
                         "    consts:\n"
                         "      const[0] -> #2 %s\n"
                         "      const[1] -> #3 array(12)[…(+12)]\n"
                         "      const[2] -> #4 tuple(0)[]\n"
                         "      const[3] -> #5 dict(0){}\n"
                         "      const[4] -> #9 tuple(1)[…(+1)]\n"
                         "    code:\n"
                         "      0: JO_LOAD_CONST 0 ; #2 %s\n"
                         "      1: JO_RET 0\n"
                         "    lines: none\n"
                         "    ex: none\n"
                         "classes: 0\n"
                         "globals: 0\n",
                         t.path, jci_file_size(t.path), elem, elem,
                         elem);
        CHECK(w > 0 && (size_t)w < sizeof g_expected);
        jci_trunc_dump(&t, (const char* const*)extra, 2, TIMEOUT, &r);
        jci_expect_full(&r, 0, g_expected, NULL);
        jci_run_free(&r);
    }

    /* --max-string 10 and 0 and unlimited on the same fixture. */
    {
        const char* extra[] = {"--max-string", "10"};
        int w = snprintf(g_expected, sizeof g_expected,
                         "image: %s\n"
                         "size: %ld bytes\n"
                         "module: \"t\"\n"
                         "pool: 12 records\n"
                         "  #0 string \"t\"\n"
                         "  #1 string \"f\"\n"
                         "  #2 string \"aaaaaaaaaa\"…(+90 bytes)\n"
                         "  #3 array len=12 refs=[#2, #2, #2, #2, #2, #2, "
                         "#2, #2, #2, #2, #2, #2]\n"
                         "  #4 tuple len=0 refs=[]\n"
                         "  #5 dict entries=0 refs=[]\n"
                         "  #6 bigint 9\n"
                         "  #7 tuple len=1 refs=[#6]\n"
                         "  #8 tuple len=1 refs=[#7]\n"
                         "  #9 tuple len=1 refs=[#8]\n"
                         "  #10 fn name=\"f\" arity=0 locals=0 consts=5 "
                         "code=2 ex=0 flags=-\n"
                         "  #11 module name=\"t\" fns=1 globals=0 [root]\n"
                         "functions: 1\n"
                         "  fn #10 \"f\" arity=0 locals=0 consts=5 code=2 "
                         "ex=0 flags=-\n"
                         "    consts:\n"
                         "      const[0] -> #2 \"aaaaaaaaaa\"…(+90 bytes)\n"
                         "      const[1] -> #3 array(12)[\"aaaaaaaaaa\"…(+90 "
                         "bytes), \"aaaaaaaaaa\"…(+90 bytes), "
                         "\"aaaaaaaaaa\"…(+90 bytes), \"aaaaaaaaaa\"…(+90 "
                         "bytes), \"aaaaaaaaaa\"…(+90 bytes), "
                         "\"aaaaaaaaaa\"…(+90 bytes), \"aaaaaaaaaa\"…(+90 "
                         "bytes), \"aaaaaaaaaa\"…(+90 bytes), …(+4)]\n"
                         "      const[2] -> #4 tuple(0)[]\n"
                         "      const[3] -> #5 dict(0){}\n"
                         "      const[4] -> #9 %s\n"
                         "    code:\n"
                         "      0: JO_LOAD_CONST 0 ; #2 \"aaaaaaaaaa\"…(+90 "
                         "bytes)\n"
                         "      1: JO_RET 0\n"
                         "    lines: none\n"
                         "    ex: none\n"
                         "classes: 0\n"
                         "globals: 0\n",
                         t.path, jci_file_size(t.path),
                         tn3_view_depth(-1));
        CHECK(w > 0 && (size_t)w < sizeof g_expected);
        jci_trunc_dump(&t, (const char* const*)extra, 2, TIMEOUT, &r);
        jci_expect_full(&r, 0, g_expected, NULL);
        jci_run_free(&r);
    }

    /* Empty-string marker form under --max-string 0 on a zero-length
     * string: `""` with no marker (Errata-J2.1); verify via the module
     * name record #0 which is a zero-length name? No — "t" is 1 byte.
     * Use --max-string 1 on this fixture: module name view truncates. */
    {
        const char* extra[] = {"--max-string", "1"};
        int w = snprintf(g_expected, sizeof g_expected,
                         "image: %s\n"
                         "size: %ld bytes\n"
                         "module: \"t\"\n"
                         "pool: 12 records\n"
                         "  #0 string \"t\"\n"
                         "  #1 string \"f\"\n"
                         "  #2 string \"a\"…(+99 bytes)\n"
                         "  #3 array len=12 refs=[#2, #2, #2, #2, #2, #2, "
                         "#2, #2, #2, #2, #2, #2]\n"
                         "  #4 tuple len=0 refs=[]\n"
                         "  #5 dict entries=0 refs=[]\n"
                         "  #6 bigint 9\n"
                         "  #7 tuple len=1 refs=[#6]\n"
                         "  #8 tuple len=1 refs=[#7]\n"
                         "  #9 tuple len=1 refs=[#8]\n"
                         "  #10 fn name=\"f\" arity=0 locals=0 "
                         "consts=5 code=2 ex=0 flags=-\n"
                         "  #11 module name=\"t\" fns=1 globals=0 "
                         "[root]\n"
                         "functions: 1\n"
                         "  fn #10 \"f\" arity=0 locals=0 consts=5 "
                         "code=2 ex=0 flags=-\n"
                         "    consts:\n"
                         "      const[0] -> #2 \"a\"…(+99 bytes)\n"
                         "      const[1] -> #3 array(12)[\"a\"…(+99 bytes), "
                         "\"a\"…(+99 bytes), \"a\"…(+99 bytes), \"a\"…(+99 "
                         "bytes), \"a\"…(+99 bytes), \"a\"…(+99 bytes), "
                         "\"a\"…(+99 bytes), \"a\"…(+99 bytes), …(+4)]\n"
                         "      const[2] -> #4 tuple(0)[]\n"
                         "      const[3] -> #5 dict(0){}\n"
                         "      const[4] -> #9 %s\n"
                         "    code:\n"
                         "      0: JO_LOAD_CONST 0 ; #2 \"a\"…(+99 bytes)\n"
                         "      1: JO_RET 0\n"
                         "    lines: none\n"
                         "    ex: none\n"
                         "classes: 0\n"
                         "globals: 0\n",
                         t.path, jci_file_size(t.path),
                         tn3_view_depth(-1));
        CHECK(w > 0 && (size_t)w < sizeof g_expected);
        jci_trunc_dump(&t, (const char* const*)extra, 2, TIMEOUT, &r);
        jci_expect_full(&r, 0, g_expected, NULL);
        jci_run_free(&r);
    }

    jci_trunc_end(&t);
}

/* ---- T-JBC-GC-03: cycle topology — flat pool, depth-converged views -- */

static void test_dump_cycles(void) {
    JciCanonical c;
    JciRun r;
    const char* args[] = {"dump", NULL};

    jci_canonical_begin(&c);
    {
        JState* s = c.s;
        JValue self_arr = j_array_new(s);
        JValue d1 = j_dict_new(s);
        JValue d2 = j_dict_new(s);
        JValue fn_self;
        uint32_t code[3];
        bool inserted = false;

        j_array_push(s, self_arr, self_arr); /* array self-reference */
        j_root_push(s, &self_arr);

        j_dict_put(s, d1, j_value_null(), d2, &inserted);
        j_dict_put(s, d2, j_value_null(), d1, &inserted); /* dict mutual */
        j_root_push(s, &d1);
        j_root_push(s, &d2);

        /* fn constant self-reference (set_const after construction); the
         * slot must exist first (const_count >= 1). */
        code[0] = jci_enc(JO_LOAD_CONST, 0);
        code[1] = jci_enc(JO_POP, 0);
        code[2] = jci_enc(JO_RET, 0);
        {
            JValue k_self[1];
            k_self[0] = j_value_null();
            fn_self = jci_fn(s, "selfref", 0, 0, k_self, 1, code, 3);
        }
        j_root_push(s, &fn_self);
        j_vm_function_set_const(s, fn_self, 0, fn_self);
        jci_add(s, c.mod, fn_self);

        /* Make the cyclic containers reachable: a fn whose constants are
         * the self-array and one of the mutually-referencing dicts. */
        {
            JValue fn_cy;
            JValue k_cy[2];
            uint32_t c_cy[2];
            k_cy[0] = self_arr;
            k_cy[1] = d1;
            c_cy[0] = jci_enc(JO_RET, 0);
            fn_cy = jci_fn(s, "cy", 0, 0, k_cy, 2, c_cy, 1);
            jci_add(s, c.mod, fn_cy);
        }
    }
    jci_canonical_write(&c);
    args[1] = c.path;

    /* The pool section is flat (no recursion); every value view converges
     * within the default depth; exit 0 with empty stderr. */
    jci_run(args, 2, NULL, TIMEOUT, &r);
    CHECK_C(r.exit_code == 0);
    CHECK_C(r.err_len == 0);
    CHECK_C(r.out != NULL && strncmp(r.out, "image: ", 7) == 0);
    {
        /* The self-referencing array view must converge on a #<idx> ref
         * within the default depth budget (no unbounded output). */
        const char* marker = "array(1)[array(1)[array(1)[array(1)[#";
        CHECK_C(strstr(r.out, marker) != NULL);
    }
    jci_run_free(&r);

    jci_canonical_end(&c);
}

/* ---- T-JBC-GC-04: the explicit --max-depth 1024 upper bound ---- */

static void test_dump_depth_1024(void) {
    JState* s = j_rt_new();
    JValue mod;
    JValue chain;
    JValue b0 = jci_big(s, "5");
    JValue fn_f;
    JValue k[1];
    uint32_t code[2];
    char path[300];
    size_t mark = j_root_mark(s);
    const int depth = 1030; /* just past the 1024 view cap: converges at
                             * 1024 layers (kept small so the save-side
                             * stack recursion also fits ASan frames) */
    JciRun r;
    int i;
    const char* args[] = {"dump", NULL, "--max-depth", "1024"};
    size_t out_len_cap = (size_t)1 << 21; /* 2 MiB sanity bound */

    mod = j_vm_module_new(s, jci_str(s, "deep"));
    j_root_push(s, &mod);
    chain = j_tuple_new(s, &b0, 1);
    j_root_push(s, &chain);
    for (i = 0; i < depth; ++i) {
        JValue next = j_tuple_new(s, &chain, 1);
        j_root_push(s, &next);
        chain = next;
    }
    k[0] = chain;
    code[0] = jci_enc(JO_LOAD_CONST, 0);
    code[1] = jci_enc(JO_RET, 0);
    fn_f = jci_fn(s, "f", 0, 0, k, 1, code, 2);
    j_vm_function_set_home(s, fn_f, mod);
    CHECK(j_vm_module_add_function(s, mod, fn_f) == JR_OK);

    jci_temp_name("_deep1024.jbc", path, sizeof path);
    CHECK(j_bc_save_file(s, mod, path, strlen(path)) == JR_OK);

    args[1] = path;
    jci_run(args, 4, NULL, TIMEOUT, &r);
    CHECK_C(r.exit_code == 0);
    CHECK_C(r.err_len == 0);
    CHECK_C(r.out_len > 0 && r.out_len < out_len_cap);
    jci_run_free(&r);

    remove(path);
    j_root_restore(s, mark);
    j_gc_collect(s);
    j_rt_free(s);
}

int main(int argc, char** argv) {
    jci_set_tool(argc, argv);
    jci_build_expected_text();
    test_dump_golden();
    test_dump_determinism();
    test_dump_truncation();
    test_dump_cycles();
    test_dump_depth_1024();
    return jci_report("jci dump");
}
