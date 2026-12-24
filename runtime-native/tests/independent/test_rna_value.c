/* Independent verification: JValue helpers (contract RN-A-P-01/02, RN-A-N-01).
 * Uses only the public API in include/jadeer_rt.h. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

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

/* RN-A-P-01: constructors, as_* round-trips, tag queries, NaN bit round-trip. */
static void test_construct_roundtrip(void) {
    CHECK_C(sizeof(JValue) == 16);

    JValue n = j_value_null();
    CHECK_C(n.tag == JV_NULL);
    CHECK_C(j_value_is_null(n));
    CHECK_C(!j_value_is_bool(n));
    CHECK_C(!j_value_is_float(n));
    CHECK_C(!j_value_is_bigint(n));
    CHECK_C(!j_value_is_string(n));
    CHECK_C(j_value_tag(n) == JV_NULL);
    CHECK_C(n.as.ptr == NULL);

    JValue t = j_value_bool(true);
    CHECK_C(t.tag == JV_BOOL && j_value_is_bool(t) && j_value_tag(t) == JV_BOOL);
    bool b = true;
    CHECK_C(j_value_as_bool(t, &b) == JR_OK && b == true);
    b = true;
    CHECK_C(j_value_as_bool(j_value_bool(false), &b) == JR_OK && b == false);

    JValue f = j_value_float(1.5);
    CHECK_C(f.tag == JV_FLOAT && j_value_is_float(f) && j_value_tag(f) == JV_FLOAT);
    double d = 0.0;
    CHECK_C(j_value_as_float(f, &d) == JR_OK && d == 1.5);
    CHECK_C(j_value_as_float(j_value_float(0.0), &d) == JR_OK && d == 0.0);

    /* NaN/Inf stored verbatim, compared by bits. */
    double nan_bits = 0.0;
    unsigned char nan_pat[8] = {0x00,0x00,0x00,0x00,0x00,0x00,0xF8,0x7F};
    double nan_in;
    memcpy(&nan_in, nan_pat, 8);
    CHECK_C(j_value_as_float(j_value_float(nan_in), &nan_bits) == JR_OK);
    CHECK_C(memcmp(&nan_bits, &nan_in, 8) == 0);

    double inf = HUGE_VAL;                              /* +Inf */
    double inf_out = 0.0;
    CHECK_C(j_value_as_float(j_value_float(inf), &inf_out) == JR_OK);
    CHECK_C(memcmp(&inf_out, &inf, 8) == 0);

    /* Cross-tag queries reject each other. */
    CHECK_C(!j_value_is_null(t) && !j_value_is_bool(f) && !j_value_is_float(n));
    CHECK_C(j_value_is_bigint((JValue){JV_BIGINT, {0}}) == true);
}

/* RN-A-P-02: constructors must not allocate (no GC object created). */
static void test_constructors_do_not_allocate(void) {
    JState* s = j_rt_new();
    CHECK(s != NULL);
    size_t before = j_gc_object_count(s);
    CHECK_C(before == 0);

    (void)j_value_null();
    (void)j_value_bool(true);
    (void)j_value_bool(false);
    (void)j_value_float(3.25);
    CHECK_C(j_gc_object_count(s) == before);
    j_rt_free(s);
}

/* RN-A-N-01: cross-tag as_* returns JR_ERR_BAD_TAG and leaves *out untouched. */
static void test_bad_tag(void) {
    JValue n = j_value_null();
    JValue b = j_value_bool(true);
    JValue f = j_value_float(2.5);

    bool sent_b = true;
    CHECK_C(j_value_as_bool(n, &sent_b) == JR_ERR_BAD_TAG);
    CHECK_C(sent_b == true);                    /* sentinel untouched */
    CHECK_C(j_value_as_bool(f, &sent_b) == JR_ERR_BAD_TAG);
    CHECK_C(sent_b == true);

    double sent_d = 42.0;
    CHECK_C(j_value_as_float(n, &sent_d) == JR_ERR_BAD_TAG);
    CHECK_C(sent_d == 42.0);
    CHECK_C(j_value_as_float(b, &sent_d) == JR_ERR_BAD_TAG);
    CHECK_C(sent_d == 42.0);

    /* JResult enum values are frozen. */
    CHECK_C(JR_OK == 0 && JR_ERR_BAD_TAG == 1 && JR_ERR_INVALID_UTF8 == 2);
    CHECK_C(JR_ERR_BAD_NUMBER == 3 && JR_ERR_RANGE == 4);

    /* Frozen JTag numbering. */
    CHECK_C((int)JV_NULL == 0 && (int)JV_BOOL == 1 && (int)JV_FLOAT == 2);
    CHECK_C((int)JV_STRING == 4 && (int)JV_ARRAY == 5 && (int)JV_TASK == 12);
    CHECK_C((int)JV_BIGINT == 13);
}

int main(void) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    test_construct_roundtrip();
    test_constructors_do_not_allocate();
    test_bad_tag();
    printf("test_rna_value: %d checks passed\n", g_checks);
    return 0;
}
