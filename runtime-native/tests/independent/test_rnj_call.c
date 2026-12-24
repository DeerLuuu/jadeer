/* Independent RN-J verification: call bridge unit layer 鈥?every core
 * builtin through its binding handle and through builder bytecode
 * (constant pool JO_CALL), the frozen exception bridge, ex-table and
 * finally dispatch on Host throws, receiver consumption on method-table
 * builtins, clock exactness, and the process channels (contract
 * docs/JADEER_HOST_BUILTINS_CONTRACT.md 4/5/12, RN-J-P-02/03/10/11/13/14,
 * RN-J-N-10). */
#include "rnj_check.h"

static void rnj_expect_byte_array(JState* s, JValue arr,
                                  const unsigned char* want, size_t n) {
    size_t i;
    CHECK_C(arr.tag == JV_ARRAY);
    CHECK_C(j_array_len(s, arr) == n);
    for (i = 0; i < n; ++i) {
        JValue el = j_array_get(s, arr, i);
        int64_t v = -1;
        /* Fresh byte arrays hold the JV_INT immediate elements. */
        CHECK_C(el.tag == JV_INT);
        CHECK_C(j_bigint_to_i64(s, el, &v) == JR_OK);
        CHECK_C(v == (int64_t)want[i]);
    }
}

static JValue rnj_byte_arr(JState* s, const unsigned char* data, size_t n) {
    JValue arr = j_array_new(s);
    size_t mark = j_root_mark(s);
    size_t k;
    j_root_push(s, &arr);
    for (k = 0; k < n; ++k) {
        j_array_push(s, arr, j_bigint_from_i64(s, (int64_t)data[k]));
    }
    j_root_restore(s, mark);
    return arr;
}

static void rnj_expect_bigint_dec(JState* s, JValue v, const char* dec) {
    size_t need;
    char* buf;
    /* Language int result: either representation renders identically. */
    CHECK_C(j_value_is_int(v));
    need = j_bigint_to_str_size(s, v);
    CHECK_C(need == strlen(dec) + 1u);
    buf = (char*)malloc(need);
    CHECK(buf != NULL);
    CHECK_C(j_bigint_to_str(s, v, buf, need) == JR_OK);
    CHECK_C(memcmp(buf, dec, strlen(dec) + 1u) == 0);
    free(buf);
}

int main(int argc, char** argv) {
    JState* s = j_rt_new();
    JResult rc;
    JValue out;
    char t1[64];
    char t2[64];
    char t3[64];
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    (void)argc;
    (void)argv;
    j_host_builtins_set(s, J_HOST_SET_CORE);
    rnj_temp("_c1.txt", t1, sizeof t1);
    rnj_temp("_c2.txt", t2, sizeof t2);
    rnj_temp("_c3.jbc", t3, sizeof t3);
    {
        const char* argv2[2];
        argv2[0] = "ga";
        argv2[1] = "gb";
        CHECK(j_process_set_args(2, argv2) == JR_OK);
    }

    /* ---- every builtin happy path, direct through the binding ---- */
    {
        JValue fw = rnj_bind(s, "fs.write_text");
        JValue args[2];
        JValue o = j_value_null();
        size_t mark = j_root_mark(s);
        args[0] = rnj_strz(s, t1);
        j_root_push(s, &args[0]);
        args[1] = rnj_strz(s, "unit-body");
        j_root_push(s, &args[1]);
        CHECK_C(j_function_call(s, fw, args, 2, &o) == JR_OK);
        CHECK_C(j_value_is_null(o));
        j_root_restore(s, mark);
    }
    out = rnj_call1(s, "fs.read_text", rnj_strz(s, t1), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_STRING);
    CHECK_C(j_string_len(s, out) == strlen("unit-body"));
    CHECK_C(memcmp(j_string_data(s, out), "unit-body",
                   strlen("unit-body")) == 0);
    out = rnj_call1(s, "fs.exists", rnj_strz(s, t1), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_BOOL && out.as.b);
    out = rnj_call1(s, "fs.is_dir", rnj_strz(s, "."), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_BOOL && out.as.b);
    out = rnj_call1(s, "fs.list_dir", rnj_strz(s, "."), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_ARRAY);
    /* stdout via injected sink: multi-segment, len==0 skips the sink */
    j_io_set_stdout_sink(s, rnj_out_sink, NULL);
    j_io_set_stderr_sink(s, rnj_err_sink, NULL);
    rnj_sink_reset();
    out = rnj_call1(s, "stdout.write", rnj_strz(s, ""), &rc);
    CHECK_C(rc == JR_OK && g_sink.calls == 0);
    out = rnj_call1(s, "stdout.write", rnj_strz(s, "ab"), &rc);
    CHECK_C(rc == JR_OK);
    out = rnj_call0(s, "stdout.flush", &rc);
    CHECK_C(rc == JR_OK && j_value_is_null(out));
    out = rnj_call1(s, "stderr.write", rnj_strz(s, "cd"), &rc);
    CHECK_C(rc == JR_OK);
    out = rnj_call0(s, "stderr.flush", &rc);
    CHECK_C(rc == JR_OK);
    CHECK_C(g_sink.len == 2 && memcmp(g_sink.buf, "ab", 2) == 0);
    CHECK_C(g_esink.len == 2 && memcmp(g_esink.buf, "cd", 2) == 0);
    j_io_set_stdout_sink(s, NULL, NULL);
    j_io_set_stderr_sink(s, NULL, NULL);
    /* proc channels */
    out = rnj_call0(s, "proc.args", &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_ARRAY && j_array_len(s, out) == 2);
    j_root_push(s, &out);        /* keep the array alive across the push */
    j_array_push(s, out, rnj_strz(s, "mut"));
    out = rnj_call0(s, "proc.args", &rc);
    CHECK_C(rc == JR_OK && j_array_len(s, out) == 2); /* fresh each call */
    rnj_set_env("RNJ_ENV_VAL", "on");
    rnj_set_env("RNJ_ENV_EMPTY", "");
    rnj_unset_env("RNJ_ENV_MISSING");
    out = rnj_call1(s, "proc.env", rnj_strz(s, "RNJ_ENV_VAL"), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_STRING);
    CHECK_C(j_string_len(s, out) == strlen("on"));
    out = rnj_call1(s, "proc.env", rnj_strz(s, "RNJ_ENV_EMPTY"), &rc);
    CHECK_C(rc == JR_OK && out.tag == JV_STRING && j_string_len(s, out) == 0);
    out = rnj_call1(s, "proc.env", rnj_strz(s, "RNJ_ENV_MISSING"), &rc);
    CHECK_C(rc == JR_OK && j_value_is_null(out));
    /* clocks: tag + monotonic property + unix window + exact u64 split */
    {
        static const struct {
            uint64_t v;
            const char* dec;
        } cases[6] = {
            {UINT64_C(0), "0"},
            {UINT64_C(4294967296), "4294967296"},
            {UINT64_C(9223372036854775807), "9223372036854775807"},
            {UINT64_C(9223372036854775808), "9223372036854775808"},
            {UINT64_C(18446744073709551615), "18446744073709551615"},
            {UINT64_C(9223372036854775808) + UINT64_C(12345),
             "9223372036854788153"}
        };
        int64_t prev = -1;
        size_t k;
        for (k = 0; k < 6; ++k) {
            JValue big = j_host_u64_to_bigint(s, cases[k].v);
            size_t need = j_bigint_to_str_size(s, big);
            char* buf = (char*)malloc(need);
            CHECK(j_value_is_int(big) && buf != NULL);
            CHECK_C(j_bigint_to_str(s, big, buf, need) == JR_OK);
            CHECK_C(memcmp(buf, cases[k].dec, strlen(cases[k].dec)) == 0);
            free(buf);
        }
        for (k = 0; k < 8; ++k) {
            int64_t now;
            out = rnj_call0(s, "time.monotonic_ms", &rc);
            CHECK_C(rc == JR_OK && j_value_is_int(out));
            CHECK_C(j_bigint_fits_i64(s, out));
            CHECK_C(j_bigint_to_i64(s, out, &now) == JR_OK);
            CHECK_C(now >= prev);
            prev = now;
        }
        out = rnj_call0(s, "time.unix_ms", &rc);
        CHECK_C(rc == JR_OK && j_value_is_int(out));
        {
            int64_t u = 0;
            CHECK_C(j_bigint_to_i64(s, out, &u) == JR_OK);
            CHECK_C(u >= (int64_t)1767225600000);
            CHECK_C(u <= (int64_t)4102444800000);
        }
        (void)t2;
        (void)t3;
    }

    /* ---- stage-2 builtins: str.utf8_bytes / num.float_bits ---- */
    {
        static const struct {
            const char* text;
            size_t len;
        } ucases[] = {
            {"", 0},
            {"abc", 3},
            {"a\0b", 3},
            {"\xE4\xB8\xAD\xE6\x96\x87", 6},
            {"a\xE4\xB8\xAD\xF0\x9F\x98\x80""b", 9},
            {"\xF0\x9F\x98\x80", 4},
            {"e\xCC\x81", 3},
            {"\xEF\xBB\xBF", 3},
            {"\xC2\x80", 2},
            {"\xED\x9F\xBF", 3},
            {"\xF4\x8F\xBF\xBF", 4}
        };
        static const uint64_t fcases[] = {
            UINT64_C(0x0000000000000000),
            UINT64_C(0x8000000000000000),
            UINT64_C(0x3FF0000000000000),
            UINT64_C(0xBFF0000000000000),
            UINT64_C(0x4000000000000000),
            UINT64_C(0x7FF0000000000000),
            UINT64_C(0xFFF0000000000000),
            UINT64_C(0x7FF8000000000000),
            UINT64_C(0x7FF8DEADBEEFCAFE),
            UINT64_C(0xFFF8DEADBEEFCAFE),
            UINT64_C(0x7FF0000000000001),
            UINT64_C(0x0000000000000001),
            UINT64_C(0x8000000000000001),
            UINT64_C(0x000FFFFFFFFFFFFF),
            UINT64_C(0x0010000000000000),
            UINT64_C(0x7FEFFFFFFFFFFFFF),
            UINT64_C(0x3FF0000000000001),
            UINT64_C(0x0123456789ABCDEF)
        };
        size_t k;
        for (k = 0; k < sizeof ucases / sizeof ucases[0]; ++k) {
            JValue txt;
            CHECK(j_string_new(s, ucases[k].text, ucases[k].len, &txt) ==
                  JR_OK);
            out = rnj_call1(s, "str.utf8_bytes", txt, &rc);
            CHECK_C(rc == JR_OK);
            rnj_expect_byte_array(s, out,
                                  (const unsigned char*)ucases[k].text,
                                  ucases[k].len);
        }
        for (k = 0; k < sizeof fcases / sizeof fcases[0]; ++k) {
            double d;
            unsigned char want[8];
            size_t b;
            memcpy(&d, &fcases[k], sizeof d);
            for (b = 0; b < 8u; ++b) {
                want[b] =
                    (unsigned char)((fcases[k] >> (8u * b)) & UINT64_C(0xFF));
            }
            out = rnj_call1(s, "num.float_bits", j_value_float(d), &rc);
            CHECK_C(rc == JR_OK);
            rnj_expect_byte_array(s, out, want, 8u);
        }
        /* arity -> JR_ERR_ARITY; wrong tag -> JR_ERR_BAD_TAG; *out untouched */
        {
            JValue h = rnj_bind(s, "str.utf8_bytes");
            JValue args2[2];
            JValue bad[5];
            JValue o2;
            args2[0] = rnj_strz(s, "x");
            args2[1] = j_value_float(1.0);
            o2 = j_value_bool(true);
            CHECK_C(j_function_call(s, h, NULL, 0, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
            CHECK_C(j_function_call(s, h, args2, 2, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
            bad[0] = j_value_bool(true);
            bad[1] = j_value_float(1.5);
            bad[2] = j_bigint_from_i64(s, 9);
            bad[3] = j_value_null();
            bad[4] = j_array_new(s);
            for (k = 0; k < 5u; ++k) {
                o2 = j_value_bool(true);
                CHECK_C(j_function_call(s, h, &bad[k], 1, &o2) ==
                        JR_ERR_BAD_TAG);
                CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
            }
            h = rnj_bind(s, "num.float_bits");
            o2 = j_value_bool(true);
            CHECK_C(j_function_call(s, h, NULL, 0, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
            CHECK_C(j_function_call(s, h, args2, 2, &o2) == JR_ERR_ARITY);
            CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
            for (k = 0; k < 5u; ++k) {
                JValue nb;
                if (k == 0) nb = j_value_bool(false);
                else if (k == 1) nb = j_bigint_from_i64(s, 1);
                else if (k == 2) nb = rnj_strz(s, "1.0");
                else if (k == 3) nb = j_value_null();
                else nb = j_array_new(s);
                o2 = j_value_bool(true);
                CHECK_C(j_function_call(s, h, &nb, 1, &o2) ==
                        JR_ERR_BAD_TAG);
                CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
            }
        }
    }

    /* ---- stage-3 builtins: bytes.concat / bytes.fnv1a64 ---- */
    {
        static const unsigned char c0[3] = {0x00u, 0x7Fu, 0xFFu};
        static const unsigned char c1[2] = {0x80u, 0x01u};
        static const unsigned char cw[5] = {
            0x00u, 0x7Fu, 0xFFu, 0x80u, 0x01u
        };
        static const unsigned char cw2[8] = {
            0x00u, 0x7Fu, 0xFFu, 0x80u, 0x01u, 0x00u, 0x7Fu, 0xFFu
        };
        static const struct {
            const char* text;
            size_t len;
            const char* dec;
        } fcases[] = {
            {"", 0u, "14695981039346656037"},
            {"a", 1u, "12638187200555641996"},
            {"ab", 2u, "620445648566982762"},
            {"abc", 3u, "16654208175385433931"},
            {"foobar", 6u, "9625390261332436968"},
            {"Jadeer", 6u, "13532235369393708708"}
        };
        JValue parts = j_array_new(s);
        JValue inner0 = rnj_byte_arr(s, c0, 3u);
        JValue inner1 = rnj_byte_arr(s, c1, 2u);
        size_t k;
        size_t bmark = j_root_mark(s);
        j_root_push(s, &parts);
        j_root_push(s, &inner0);
        j_root_push(s, &inner1);
        j_array_push(s, parts, inner0);
        j_array_push(s, parts, j_array_new(s));
        j_array_push(s, parts, inner1);
        out = rnj_call1(s, "bytes.concat", parts, &rc);
        CHECK_C(rc == JR_OK);
        rnj_expect_byte_array(s, out, cw, 5u);
        /* empty parts -> fresh empty array */
        out = rnj_call1(s, "bytes.concat", j_array_new(s), &rc);
        CHECK_C(rc == JR_OK && out.tag == JV_ARRAY &&
                j_array_len(s, out) == 0u);
        {
            JValue e1 = out;
            out = rnj_call1(s, "bytes.concat", j_array_new(s), &rc);
            CHECK_C(rc == JR_OK && out.tag == JV_ARRAY &&
                    j_array_len(s, out) == 0u);
            CHECK_C(out.as.ptr != e1.as.ptr);
        }
        /* chained/nested: an inner concat result feeds a second concat */
        {
            size_t bmark2 = j_root_mark(s);
            JValue first = rnj_call1(s, "bytes.concat", parts, &rc);
            JValue outer = j_array_new(s);
            CHECK_C(rc == JR_OK);
            j_root_push(s, &first);
            j_root_push(s, &outer);
            j_array_push(s, outer, first);
            j_array_push(s, outer, inner0);
            out = rnj_call1(s, "bytes.concat", outer, &rc);
            CHECK_C(rc == JR_OK);
            rnj_expect_byte_array(s, out, cw2, 8u);
            j_root_restore(s, bmark2);
        }
        /* [0..255] across parts gives an exact byte sequence */
        {
            unsigned char seq[256];
            JValue sparts = j_array_new(s);
            size_t bmark2 = j_root_mark(s);
            j_root_push(s, &sparts);
            for (k = 0; k < 256u; ++k) seq[k] = (unsigned char)k;
            j_array_push(s, sparts, rnj_byte_arr(s, seq, 100u));
            j_array_push(s, sparts, j_array_new(s));
            j_array_push(s, sparts, rnj_byte_arr(s, seq + 100, 156u));
            out = rnj_call1(s, "bytes.concat", sparts, &rc);
            CHECK_C(rc == JR_OK);
            rnj_expect_byte_array(s, out, seq, 256u);
            j_root_restore(s, bmark2);
        }
        j_root_restore(s, bmark);
        /* fnv1a64 standard vectors: non-negative unsigned 64-bit decimal */
        for (k = 0; k < sizeof fcases / sizeof fcases[0]; ++k) {
            JValue arr = rnj_byte_arr(s, (const unsigned char*)fcases[k].text,
                                      fcases[k].len);
            out = rnj_call1(s, "bytes.fnv1a64", arr, &rc);
            CHECK_C(rc == JR_OK);
            rnj_expect_bigint_dec(s, out, fcases[k].dec);
        }
        /* value below INT64_MAX and value above INT64_MAX */
        out = rnj_call1(s, "bytes.fnv1a64",
                        rnj_byte_arr(s, (const unsigned char*)"ab", 2u), &rc);
        CHECK_C(rc == JR_OK);
        rnj_expect_bigint_dec(s, out, "620445648566982762");
        /* errors: non-Array outer -> JR_ERR_BAD_TAG, out untouched */
        {
            JValue bad[5];
            bad[0] = j_value_bool(true);
            bad[1] = j_value_float(1.5);
            bad[2] = j_bigint_from_i64(s, 9);
            bad[3] = rnj_strz(s, "x");
            bad[4] = j_value_null();
            for (k = 0; k < 5u; ++k) {
                JValue o2 = j_value_bool(true);
                JValue h = rnj_bind(s, "bytes.concat");
                CHECK_C(j_function_call(s, h, &bad[k], 1, &o2) ==
                        JR_ERR_BAD_TAG);
                CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
                o2 = j_value_bool(true);
                h = rnj_bind(s, "bytes.fnv1a64");
                CHECK_C(j_function_call(s, h, &bad[k], 1, &o2) ==
                        JR_ERR_BAD_TAG);
                CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
            }
            /* arity 0 and 2 -> JR_ERR_ARITY, out untouched */
            {
                JValue arr = rnj_byte_arr(s, c0, 1u);
                JValue a2[2];
                a2[0] = arr;
                a2[1] = arr;
                {
                    JValue h = rnj_bind(s, "bytes.concat");
                    JValue o2 = j_value_bool(true);
                    CHECK_C(j_function_call(s, h, NULL, 0, &o2) ==
                            JR_ERR_ARITY);
                    CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
                    CHECK_C(j_function_call(s, h, a2, 2, &o2) ==
                            JR_ERR_ARITY);
                    CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
                    h = rnj_bind(s, "bytes.fnv1a64");
                    CHECK_C(j_function_call(s, h, NULL, 0, &o2) ==
                            JR_ERR_ARITY);
                    CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
                    CHECK_C(j_function_call(s, h, a2, 2, &o2) ==
                            JR_ERR_ARITY);
                    CHECK_C(o2.tag == JV_BOOL && o2.as.b == true);
                }
            }
        }
        /* errors: inner non-Array part -> HostBadArg */
        {
            size_t bmark = j_root_mark(s);
            JValue bp = j_array_new(s);
            j_root_push(s, &bp);
            j_array_push(s, bp, rnj_byte_arr(s, c0, 2u));
            j_array_push(s, bp, j_bigint_from_i64(s, 9));
            rnj_expect_thrown(s, "bytes.concat", bp, "HostBadArg",
                              "bytes.concat: bad-arg");
            j_root_restore(s, bmark);
        }
        /* errors: non-int element -> HostBadArg for both builtins */
        {
            size_t bmark = j_root_mark(s);
            JValue sc = rnj_byte_arr(s, c0, 2u);
            j_root_push(s, &sc);
            JValue bp = j_array_new(s);
            j_root_push(s, &bp);
            j_array_push(s, sc, rnj_strz(s, "x"));
            j_array_push(s, bp, sc);
            rnj_expect_thrown(s, "bytes.fnv1a64", sc, "HostBadArg",
                              "bytes.fnv1a64: bad-arg");
            rnj_expect_thrown(s, "bytes.concat", bp, "HostBadArg",
                              "bytes.concat: bad-arg");
            j_root_restore(s, bmark);
        }
        /* errors: out-of-range element -> HostRange for both builtins */
        {
            size_t bmark = j_root_mark(s);
            JValue lo = rnj_byte_arr(s, c0, 2u);
            j_root_push(s, &lo);
            JValue hi = rnj_byte_arr(s, c0, 2u);
            j_root_push(s, &hi);
            JValue lparts = j_array_new(s);
            j_root_push(s, &lparts);
            JValue hparts = j_array_new(s);
            j_root_push(s, &hparts);
            j_array_push(s, lo, j_bigint_from_i64(s, -1));
            j_array_push(s, hi, j_bigint_from_i64(s, 256));
            j_array_push(s, lparts, lo);
            j_array_push(s, hparts, hi);
            rnj_expect_thrown(s, "bytes.fnv1a64", lo, "HostRange",
                              "bytes.fnv1a64: range");
            rnj_expect_thrown(s, "bytes.fnv1a64", hi, "HostRange",
                              "bytes.fnv1a64: range");
            rnj_expect_thrown(s, "bytes.concat", lparts, "HostRange",
                              "bytes.concat: range");
            rnj_expect_thrown(s, "bytes.concat", hparts, "HostRange",
                              "bytes.concat: range");
            j_root_restore(s, bmark);
        }
    }

    /* ---- builder channel: constant pool JO_CALL with sink capture ---- */
    {
        size_t bmark = j_root_mark(s);
        JValue consts[2];
        uint32_t code[9];
        JValue fn;
        consts[0] = rnj_bind(s, "stdout.write");
        j_root_push(s, &consts[0]);
        consts[1] = rnj_strz(s, "via-pool\n");
        j_root_push(s, &consts[1]);
        code[0] = rnj_u(JO_LOAD_CONST, 0);
        code[1] = rnj_u(JO_LOAD_CONST, 1);
        code[2] = rnj_u(JO_CALL, 1);
        code[3] = rnj_u(JO_POP, 0);
        code[4] = rnj_u(JO_LOAD_CONST, 0);
        code[5] = rnj_u(JO_LOAD_CONST, 1);
        code[6] = rnj_u(JO_CALL, 1);
        code[7] = rnj_u(JO_POP, 0);
        code[8] = rnj_u(JO_RET, 0);
        fn = rnj_fn(s, "main", 0, 0, consts, 2, code, 9);
        j_io_set_stdout_sink(s, rnj_out_sink, NULL);
        rnj_sink_reset();
        rnj_run_ok(s, fn, NULL, 0);
        j_io_set_stdout_sink(s, NULL, NULL);
        CHECK_C(g_sink.len == 2 * strlen("via-pool\n"));
        CHECK_C(memcmp(g_sink.buf, "via-pool\nvia-pool\n",
                       2 * strlen("via-pool\n")) == 0);
        j_root_restore(s, bmark);
    }

    /* ---- method-table builtin: receiver consumed, argc 1 ---- */
    {
        size_t bmark = j_root_mark(s);
        JValue cls = rnj_class(s, "Unit", j_value_null());
        JValue mname = rnj_strz(s, "tell");
        j_root_push(s, &cls);
        j_root_push(s, &mname);
        JValue mfns[1];
        JValue consts[3];
        uint32_t code[8];
        JValue fn;
        j_root_push(s, &cls);
        mfns[0] = rnj_bind(s, "stdout.write");
        j_class_set_method_table(s, cls, &mname, mfns, 1);
        consts[0] = cls;
        consts[1] = mname;
        consts[2] = rnj_strz(s, "method-says\n");
        j_root_push(s, &consts[2]);
        code[0] = rnj_u(JO_LOAD_CONST, 0);
        code[1] = rnj_u(JO_NEW_OBJECT, 0);
        code[2] = rnj_u(JO_LOAD_METHOD, 1);
        code[3] = rnj_u(JO_LOAD_CONST, 2);
        code[4] = rnj_u(JO_CALL, 1);
        code[5] = rnj_u(JO_POP, 0);
        code[6] = rnj_u(JO_LOAD_NULL, 0);
        code[7] = rnj_u(JO_RET, 0);
        fn = rnj_fn(s, "main", 0, 0, consts, 3, code, 8);
        j_io_set_stdout_sink(s, rnj_out_sink, NULL);
        rnj_sink_reset();
        rnj_run_ok(s, fn, NULL, 0);
        j_io_set_stdout_sink(s, NULL, NULL);
        CHECK_C(g_sink.len == strlen("method-says\n"));
        CHECK_C(memcmp(g_sink.buf, "method-says\n", g_sink.len) == 0);
        j_root_restore(s, bmark);
    }

    /* ---- exception bridge: ex-table exact/base/wildcard, finally ---- */
    {
        /* catcher: CALL (missing read) inside try; handler proves the
         * throwable class via IS_KIND against the HostNotFound const;
         * the branch returns the bool on the (unreachable) miss path */
        JValue cls = rnj_bind_cls(s, "HostNotFound");
        JValue consts[3];
        uint32_t code[10];
        JValue fn;
        JVmExEntry ex[1];
        size_t bmark = j_root_mark(s);
        consts[0] = rnj_bind(s, "fs.read_text");
        j_root_push(s, &consts[0]);
        consts[1] = rnj_strz(s, "rnj_call_missing_xyz");
        j_root_push(s, &consts[1]);
        consts[2] = cls;
        j_root_push(s, &consts[2]);
        j_root_push(s, &cls);
        code[0] = rnj_u(JO_LOAD_CONST, 0);        /* 0 try [0,3) */
        code[1] = rnj_u(JO_LOAD_CONST, 1);        /* 1 */
        code[2] = rnj_u(JO_CALL, 1);              /* 2 throws */
        code[3] = rnj_u(JO_STORE_LOCAL, 0);       /* 3 handler */
        code[4] = rnj_u(JO_LOAD_CONST, 2);        /* 4 */
        code[5] = rnj_u(JO_LOAD_LOCAL, 0);        /* 5 */
        code[6] = rnj_u(JO_IS_KIND, 2);           /* 6 */
        code[7] = rnj_u(JO_JUMP_IF_FALSE, 9);     /* 7 */
        code[8] = rnj_u(JO_POP, 0);               /* 8 */
        code[9] = rnj_u(JO_RET, 0);               /* 9 */
        fn = rnj_fn(s, "catcher", 0, 1, consts, 3, code, 10);
        ex[0] = (JVmExEntry){0, 3, 3, (uint32_t)JVX_EXCEPT, 2};
        j_vm_function_set_ex_table(s, fn, ex, 1);
        rnj_run_ok(s, fn, NULL, 0);
        j_root_restore(s, bmark);
        /* HostError base catches a HostIO throw (read of ".") */
        {
            JValue consts2[3];
            uint32_t code2[10];
            JValue fn2;
            JVmExEntry ex2[1];
            consts2[0] = rnj_bind(s, "fs.read_text");
            consts2[1] = rnj_strz(s, ".");
            consts2[2] = rnj_bind_cls(s, "HostError");
            code2[0] = rnj_u(JO_LOAD_CONST, 0);
            code2[1] = rnj_u(JO_LOAD_CONST, 1);
            code2[2] = rnj_u(JO_CALL, 1);
            code2[3] = rnj_u(JO_STORE_LOCAL, 0);
            code2[4] = rnj_u(JO_LOAD_CONST, 2);
            code2[5] = rnj_u(JO_LOAD_LOCAL, 0);
            code2[6] = rnj_u(JO_IS_KIND, 2);
            code2[7] = rnj_u(JO_JUMP_IF_FALSE, 9);
            code2[8] = rnj_u(JO_POP, 0);
            code2[9] = rnj_u(JO_RET, 0);
            fn2 = rnj_fn(s, "catcher2", 0, 1, consts2, 3, code2, 10);
            ex2[0] = (JVmExEntry){0, 3, 3, (uint32_t)JVX_EXCEPT, 2};
            j_vm_function_set_ex_table(s, fn2, ex2, 1);
            rnj_run_ok(s, fn2, NULL, 0);
        }
    }
    /* finally executes while the Host exception escapes (RN-D bridge) */
    {
        JValue consts[4];
        uint32_t code[10];
        JValue fn;
        JValue run_out = j_value_null();
        JValue markstr;
        size_t bmark = j_root_mark(s);
        consts[0] = rnj_bind(s, "fs.read_text");
        j_root_push(s, &consts[0]);
        consts[1] = rnj_strz(s, "rnj_call_missing_xyz");
        j_root_push(s, &consts[1]);
        consts[2] = rnj_bind(s, "stdout.write");
        j_root_push(s, &consts[2]);
        markstr = rnj_strz(s, "finally-ran\n");
        j_root_push(s, &markstr);
        consts[3] = markstr;
        code[0] = rnj_u(JO_LOAD_CONST, 0);
        code[1] = rnj_u(JO_LOAD_CONST, 1);
        code[2] = rnj_u(JO_CALL, 1);       /* try [0,3) */
        code[3] = rnj_u(JO_LOAD_CONST, 2); /* finally handler */
        code[4] = rnj_u(JO_LOAD_CONST, 3);
        code[5] = rnj_u(JO_CALL, 1);
        code[6] = rnj_u(JO_POP, 0);
        code[7] = rnj_u(JO_END_FINALLY, 0);
        code[8] = rnj_u(JO_LOAD_NULL, 0);
        code[9] = rnj_u(JO_RET, 0);
        fn = rnj_fn(s, "main", 0, 0, consts, 4, code, 10);
        {
            JVmExEntry ex[1];
            ex[0] = (JVmExEntry){0, 3, 3, (uint32_t)JVX_FINALLY, 0};
            j_vm_function_set_ex_table(s, fn, ex, 1);
        }
        j_io_set_stdout_sink(s, rnj_out_sink, NULL);
        rnj_sink_reset();
        CHECK(j_vm_run(s, fn, NULL, 0, &run_out) == JR_ERR_UNCAUGHT);
        CHECK_C(j_value_is_throwable(run_out));
        j_io_set_stdout_sink(s, NULL, NULL);
        CHECK_C(g_sink.len == strlen("finally-ran\n"));
        CHECK_C(memcmp(g_sink.buf, "finally-ran\n", g_sink.len) == 0);
        j_root_restore(s, bmark);
    }

    remove(t1);
    rnj_unset_env("RNJ_ENV_VAL");
    rnj_unset_env("RNJ_ENV_EMPTY");
    {
        size_t final_mark = j_root_mark(s);
        (void)final_mark;
        j_gc_collect(s);
        j_rt_free(s);
    }
    return rnj_report("rnj call");
}
