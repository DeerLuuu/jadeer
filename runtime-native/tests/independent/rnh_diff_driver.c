/* rnh_diff_driver.c -- DEV-ONLY differential driver (verifier tooling).
 *
 * NOT registered in CMakeLists.txt and NOT part of the ctest suite
 * (contract RN-H 12.0.4: the differential harness is verifier tooling,
 * not a deliverable). Reads test vectors from a plain text file, one case
 * per non-empty line:
 *
 *     <op> <a> <b>
 *
 * where <op> is one of div|mod|divmod|pow|and|or|xor|inv|shl|shr (inv
 * ignores <b>, which must still be present, e.g. "0"). For each case it
 * writes one output line with the exact decimal result ("ERR:<code>" for
 * recoverable errors); divmod writes "<q> <r>". Pair with
 * rnh_fresh_diff.py, which generates the vectors and compares against
 * CPython.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

static void die(const char* msg) {
    fprintf(stderr, "rnh_diff_driver: %s\n", msg);
    exit(2);
}

static void print_jresult_error(JResult rr) {
    printf("ERR:%d\n", (int)rr);
}

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    /* A debug-CRT abort would otherwise open a modal dialog and stall CI
     * under the automatic-GC configurations (JADEER_AUTO_GC GC-T-D3). */
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    FILE* f;
    char line[512];
    JState* s;
    if (argc < 2) {
        die("usage: rnh_diff_driver <vectors.txt>");
    }
    f = fopen(argv[1], "rb");
    if (f == NULL) {
        die("cannot open vector file");
    }
    s = j_rt_new();
    if (s == NULL) {
        die("j_rt_new failed");
    }
    while (fgets(line, sizeof line, f) != NULL) {
        char op[16];
        char abuf[224];
        char bbuf[224];
        char out1[1100];
        char out2[1100];
        JValue a, b, r, r2;
        if (line[0] == '\0' || line[0] == '\n' || line[0] == '#' ||
            line[0] == '\r') {
            continue;
        }
        if (sscanf(line, "%15s %223s %223s", op, abuf, bbuf) != 3) {
            die("malformed vector line");
        }
        if (j_bigint_parse(s, abuf, strlen(abuf), &a) != JR_OK) {
            die("operand a failed to parse");
        }
        if (j_bigint_parse(s, bbuf, strlen(bbuf), &b) != JR_OK) {
            die("operand b failed to parse");
        }
        j_root_push(s, &a);
        j_root_push(s, &b);
        if (strcmp(op, "div") == 0 || strcmp(op, "mod") == 0) {
            JResult rr = (op[0] == 'd') ? j_bigint_div(s, a, b, &r)
                                        : j_bigint_mod(s, a, b, &r);
            if (rr != JR_OK) {
                print_jresult_error(rr);
                continue;
            }
            if (j_bigint_to_str(s, r, out1, sizeof out1) != JR_OK) {
                die("to_str failed");
            }
            printf("%s\n", out1);
        } else if (strcmp(op, "divmod") == 0) {
            JResult rr = j_bigint_divmod(s, a, b, &r, &r2);
            if (rr != JR_OK) {
                print_jresult_error(rr);
                continue;
            }
            if (j_bigint_to_str(s, r, out1, sizeof out1) != JR_OK ||
                j_bigint_to_str(s, r2, out2, sizeof out2) != JR_OK) {
                die("to_str failed");
            }
            printf("%s %s\n", out1, out2);
        } else if (strcmp(op, "pow") == 0 || strcmp(op, "shl") == 0 ||
                   strcmp(op, "shr") == 0) {
            JResult rr;
            if (strcmp(op, "pow") == 0) {
                rr = j_bigint_pow(s, a, b, &r);
            } else if (op[0] == 's' && op[1] == 'h' && op[2] == 'l') {
                rr = j_bigint_shl(s, a, b, &r);
            } else {
                rr = j_bigint_shr(s, a, b, &r);
            }
            if (rr != JR_OK) {
                print_jresult_error(rr);
                continue;
            }
            if (j_bigint_to_str(s, r, out1, sizeof out1) != JR_OK) {
                die("to_str failed");
            }
            printf("%s\n", out1);
        } else if (strcmp(op, "and") == 0 || strcmp(op, "or") == 0 ||
                   strcmp(op, "xor") == 0) {
            if (op[0] == 'a') {
                r = j_bigint_and(s, a, b);
            } else if (op[0] == 'o') {
                r = j_bigint_or(s, a, b);
            } else {
                r = j_bigint_xor(s, a, b);
            }
            if (j_bigint_to_str(s, r, out1, sizeof out1) != JR_OK) {
                die("to_str failed");
            }
            printf("%s\n", out1);
        } else if (strcmp(op, "inv") == 0) {
            r = j_bigint_inv(s, a);
            if (j_bigint_to_str(s, r, out1, sizeof out1) != JR_OK) {
                die("to_str failed");
            }
            printf("%s\n", out1);
        } else {
            die("unknown op");
        }
    }
    fclose(f);
    j_rt_free(s);
    return 0;
}
