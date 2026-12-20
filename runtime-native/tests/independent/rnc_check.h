/* Shared helpers for RN-C independent verification tests.
 * Self-contained within tests/independent/; only the public API plus the
 * frozen internal layouts (RN-C contract sections 1.1/2.1/3.1/4.1) are used. */
#ifndef RNC_CHECK_H
#define RNC_CHECK_H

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

/* Convenience string maker (all tests share it). */
static JValue rnc_str(JState* s, const char* bytes, size_t len) {
    JValue v;
    CHECK(j_string_new(s, bytes, len, &v) == JR_OK);
    return v;
}

static JValue rnc_strz(JState* s, const char* text) {
    return rnc_str(s, text, strlen(text));
}

static int rnc_report(const char* name) {
    printf("%-24s OK (%d checks)\n", name, g_checks);
    return 0;
}

#endif /* RNC_CHECK_H */
