/* Independent verification: GC integration for RN-A value types
 * (contract section 4): destruction of limbs/data, root survival for
 * JV_BIGINT, repeated collects, mass churn, j_rt_free with live objects. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

/* VM v3: interned name strings are GC roots and intentionally outlive the
 * dropped caller roots; only those objects may remain after collection. */
static size_t jadeer_v3_interned_count(JState* s) {
    JGcStats v3_stats;
    j_gc_stats(s, &v3_stats);
    return v3_stats.interned_strings;
}
#include "runtime_internal.h"


#define CHECK(cond)                                                    \
    do {                                                               \
        int check_ok_ = !!(cond);                                      \
        if (!check_ok_) {                                              \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n",             \
                    __FILE__, __LINE__, #cond);                         \
            exit(1);                                                   \
        }                                                              \
    } while (0)

static int g_checks = 0;
#define CHECK_C(cond) do { CHECK(cond); g_checks++; } while (0)

/* White-box: headers use the right OBJ_* kinds (contract 4.1/搂2.1/搂3.1). */
static void check_kinds(void) {
    CHECK_C((int)OBJ_BIGINT == 1 && (int)OBJ_STRING == 2);
    CHECK_C(sizeof(JGcObject) == 24);                /* x64: 8+4+4+1+pad */

    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue bi;
    CHECK_C(j_bigint_parse(s, "123456789012345678901234567890", 30, &bi) == JR_OK);
    j_root_push(s, &bi);
    const JBigInt* b = (const JBigInt*)bi.as.ptr;
    CHECK_C(b->header.kind == (uint32_t)OBJ_BIGINT);
    CHECK_C(b->limbs != NULL && b->nlimbs == 4);     /* 30 digits ~ 2^99.7 -> 4 limbs */

    static const char txt[] = "k\xC3\xA9";
    JValue st;
    CHECK_C(j_string_new(s, txt, sizeof txt - 1, &st) == JR_OK);
    j_root_push(s, &st);
    const JString* t = (const JString*)st.as.ptr;
    CHECK_C(t->header.kind == (uint32_t)OBJ_STRING);
    CHECK_C(t->byte_len == 3 && t->data != NULL);

    j_gc_collect(s);                                  /* rooted: survive */
    CHECK_C(j_gc_object_count(s) == 2);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));               /* limbs/data freed */
    j_rt_free(s);
}

/* Repeated collect is idempotent with mixed live and dead objects. */
static void test_repeated_collect(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);

    JValue ks = j_bigint_from_i64(s, -42);
    j_root_push(s, &ks);
    JValue sa;
    CHECK_C(j_string_new(s, "abc", 3, &sa) == JR_OK);
    j_root_push(s, &sa);
    JValue sb;
    CHECK_C(j_string_new(s, "def", 3, &sb) == JR_OK);
    j_root_push(s, &sb);

    for (int i = 0; i < 20; i++) {
        JValue d1 = j_bigint_add(s, ks, j_bigint_from_i64(s, i));
        JValue d2 = j_string_concat(s, sa, sb);
        (void)d1;
        (void)d2;                                     /* deliberately unrooted */
    }
    j_gc_collect(s);
    /* ks is now the JV_INT immediate: only the two strings are objects. */
    CHECK_C(j_gc_object_count(s) == 2);               /* sa, sb survive */
    j_gc_collect(s);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == 2);               /* idempotent */

    CHECK_C(j_bigint_cmp(s, ks, j_bigint_from_i64(s, -42)) == 0);
    CHECK_C(j_string_cmp(s, sa, sb) == -1);

    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* Mass churn across all RN-A kinds with stress collection on. */
static void test_mass_churn(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t mark = j_root_mark(s);
    j_gc_set_stress(s, true);

    JValue seed_bi = j_bigint_from_i64(s, 1000003);
    j_root_push(s, &seed_bi);
    JValue seed_st;
    CHECK_C(j_string_new(s, "z", 1, &seed_st) == JR_OK);
    j_root_push(s, &seed_st);
    size_t mark_seeds = j_root_mark(s);

    for (int i = 0; i < 3000; i++) {
        JValue bi = j_bigint_mul(s, seed_bi, seed_bi);
        j_root_push(s, &bi);
        CHECK_C(j_value_is_int(bi));
        JValue st = j_string_concat(s, seed_st, seed_st);
        j_root_push(s, &st);
        CHECK_C(j_string_len(s, st) == 2);
        j_root_restore(s, mark_seeds);                /* drop bi and st */
        j_root_push(s, &seed_bi);                     /* re-root the seeds */
        j_root_push(s, &seed_st);
    }
    j_gc_collect(s);                                 /* sweep last iteration's garbage */
    /* seed_bi is the JV_INT immediate: only the string seed is an object. */
    CHECK_C(j_gc_object_count(s) == 1);
    j_root_restore(s, mark);
    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == jadeer_v3_interned_count(s));
    j_rt_free(s);
}

/* Mixed object graph: bigints and strings inside arrays are swept together;
 * j_rt_free with live rooted objects must not crash or double-free. */
static void test_arrays_and_rt_free(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);

    JValue arr = j_array_new(s);
    j_root_push(s, &arr);
    JValue bi;
    CHECK_C(j_bigint_parse(s, "99999999999999999999999999999999999999", 38, &bi) == JR_OK);
    j_root_push(s, &bi);
    JValue st;
    CHECK_C(j_string_new(s, "\xE4\xB8\xAD\xE6\x96\x87", 6, &st) == JR_OK);
    j_root_push(s, &st);
    j_array_push(s, arr, bi);
    j_array_push(s, arr, st);
    CHECK_C(j_array_len(s, arr) == 2);

    j_gc_collect(s);
    CHECK_C(j_gc_object_count(s) == 3);               /* all reachable */
    CHECK_C(j_array_get(s, arr, 0).as.ptr == bi.as.ptr);
    CHECK_C(j_array_get(s, arr, 1).as.ptr == st.as.ptr);

    /* Contract 4.5: free the state while objects are still live/rooted. */
    j_rt_free(s);
    g_checks++;

    /* Fresh state afterwards still works. */
    JState* s2 = j_rt_new();
    CHECK(s2 != NULL);
    JValue v;
    CHECK_C(j_bigint_parse(s2, "1", 1, &v) == JR_OK);
    CHECK_C(j_value_is_int(v));
    j_gc_collect(s2);
    CHECK_C(j_gc_object_count(s2) == jadeer_v3_interned_count(s2));
    j_rt_free(s2);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    check_kinds();
    test_repeated_collect();
    test_mass_churn();
    test_arrays_and_rt_free();
    printf("test_rna_gc: %d checks passed\n", g_checks);
    return 0;
}
