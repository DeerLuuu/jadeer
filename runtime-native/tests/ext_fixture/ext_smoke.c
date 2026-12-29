/* ext_smoke.c — generic, product-neutral Native Extension ABI v1 fixture.
 *
 * NOT a product adapter: this is the product-neutral smoke module of the core
 * acceptance test.  It exports the frozen generic entry
 * "jadeer_extension_v1" and a small test-control surface used only by
 * runtime-native/tests/test_extension.c.
 *
 * Module: std.extsmoke   extension name: jadeer-ext-smoke   version: 0.1.0
 */
#include "jadeer_ext.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define EXT_EXPORT __declspec(dllexport)
#else
#define EXT_EXPORT
#endif

typedef struct ExtSmokeTestState {
    int init_count;
    int shutdown_count;
    int dispatch_count;
    int ping_count;
    int fail_init; /* set by the test only via env var at init time */
} ExtSmokeTestState;

static ExtSmokeTestState g_test = {0, 0, 0, 0, 0};
static const JExtHostApi* g_host = NULL;

EXT_EXPORT ExtSmokeTestState* jadeer_ext_test_state(void) {
    return &g_test;
}

static int32_t emit_string(JExtValue* out, const char* a, size_t alen,
                           const char* b, size_t blen) {
    size_t n = alen + blen;
    char* p;
    if (g_host == NULL || g_host->alloc == NULL) return JEXT_ERR_INTERNAL;
    p = (char*)g_host->alloc(g_host->host_ctx, n == 0 ? (size_t)1 : n);
    if (p == NULL) return JEXT_ERR_OUT_OF_MEMORY;
    if (alen > 0) memcpy(p, a, alen);
    if (blen > 0) memcpy(p + alen, b, blen);
    out->tag = JEXT_STRING;
    out->reserved = 0;
    out->as.s.data = p;
    out->as.s.len = n;
    return JEXT_OK;
}

static void set_err(JExtError* err, int32_t code, const char* msg) {
    if (err == NULL) return;
    err->code = code;
    err->reserved = 0;
    memset(err->message, 0, sizeof(err->message));
    if (msg != NULL) {
        size_t n = strlen(msg);
        if (n > sizeof(err->message) - 1u) n = sizeof(err->message) - 1u;
        memcpy(err->message, msg, n);
        err->message[n] = '\0';
    }
}

static int32_t ext_init(const JExtHostApi* host, void** out_user,
                        JExtError* err) {
    const char* fail = getenv("JADEER_EXT_SMOKE_INIT_FAIL");
    g_test.init_count += 1;
    if (fail != NULL && fail[0] != '\0') {
        g_test.fail_init = 1;
        set_err(err, JEXT_ERR_ENGINE, "init refused by JADEER_EXT_SMOKE_INIT_FAIL");
        return JEXT_ERR_ENGINE;
    }
    if (host == NULL || out_user == NULL || err == NULL) return JEXT_ERR_INTERNAL;
    if (host->abi_version != JADEER_EXTENSION_ABI_VERSION) {
        set_err(err, JEXT_ERR_INTERNAL, "host abi_version mismatch");
        return JEXT_ERR_INTERNAL;
    }
    if (host->struct_size != (uint32_t)sizeof(JExtHostApi)) {
        set_err(err, JEXT_ERR_INTERNAL, "host struct_size mismatch");
        return JEXT_ERR_INTERNAL;
    }
    if (host->alloc == NULL || host->free == NULL) {
        set_err(err, JEXT_ERR_INTERNAL, "host alloc/free missing");
        return JEXT_ERR_INTERNAL;
    }
    g_host = host;
    *out_user = (void*)&g_test;
    return JEXT_OK;
}

static int32_t ext_shutdown(void* user, JExtError* err) {
    (void)err;
    if (user != (void*)&g_test) return JEXT_ERR_BAD_ARG;
    g_test.shutdown_count += 1;
    return JEXT_OK;
}

/* ---- dispatch implementation ------------------------------------------- */

static int32_t ext_dispatch(void* user, uint32_t index, const JExtValue* args,
                            uint32_t argc, JExtValue* out, JExtError* err) {
    (void)user;
    (void)argc;
    g_test.dispatch_count += 1;
    switch (index) {
    case 0: /* i64 add(i64 a, i64 b) */
        out->tag = JEXT_I64;
        out->as.i = args[0].as.i + args[1].as.i;
        return JEXT_OK;
    case 1: /* String greet(String name) */
        return emit_string(out, "hello, ", 7u, args[0].as.s.data,
                           args[0].as.s.len);
    case 2: /* bool is_even(i64 v) */
        out->tag = JEXT_BOOL;
        out->as.b = (args[0].as.i % 2 == 0) ? 1 : 0;
        return JEXT_OK;
    case 3: /* f64 half(f64 v) */
        out->tag = JEXT_F64;
        out->as.f = args[0].as.f * 0.5;
        return JEXT_OK;
    case 4: /* void ping() */
        g_test.ping_count += 1;
        out->tag = JEXT_VOID;
        return JEXT_OK;
    case 5:
        set_err(err, JEXT_ERR_BAD_ARG, "synthetic bad-arg from ext");
        return JEXT_ERR_BAD_ARG;
    case 6:
        set_err(err, JEXT_ERR_BAD_STATE, "synthetic bad-state from ext");
        return JEXT_ERR_BAD_STATE;
    case 7:
        set_err(err, JEXT_ERR_UNSUPPORTED, "synthetic unsupported from ext");
        return JEXT_ERR_UNSUPPORTED;
    case 8:
        set_err(err, JEXT_ERR_ENGINE, "synthetic engine failure (code 4)");
        return JEXT_ERR_ENGINE;
    case 9:
        set_err(err, JEXT_ERR_OUT_OF_MEMORY, "synthetic out-of-memory");
        return JEXT_ERR_OUT_OF_MEMORY;
    case 10:
        set_err(err, JEXT_ERR_INTERNAL, "synthetic internal error");
        return JEXT_ERR_INTERNAL;
    case 11: /* i64 bad_return_tag(): wrong tag */
        out->tag = JEXT_STRING;
        return JEXT_OK;
    case 12: /* i64 bad_return_reserved(): reserved != 0 */
        out->tag = JEXT_I64;
        out->reserved = 7u;
        out->as.i = 1;
        return JEXT_OK;
    case 13: /* String bad_return_string(): NULL data with len > 0 */
        out->tag = JEXT_STRING;
        out->as.s.data = NULL;
        out->as.s.len = 3u;
        return JEXT_OK;
    case 14: { /* String bad_return_utf8(): invalid UTF-8 from host->alloc */
        static const unsigned char bad[2] = {0xFFu, 0xFEu};
        char* p = (char*)g_host->alloc(g_host->host_ctx, (size_t)2);
        if (p == NULL) return JEXT_ERR_OUT_OF_MEMORY;
        memcpy(p, bad, 2u);
        out->tag = JEXT_STRING;
        out->as.s.data = p;
        out->as.s.len = 2u;
        return JEXT_OK;
    }
    case 15: /* String echo_string(String s): exact UTF-8 byte copy */
        return emit_string(out, args[0].as.s.data, args[0].as.s.len, "", 0u);
    case 16: { /* String concat3(String a, String b, String c) */
        size_t n = args[0].as.s.len + args[1].as.s.len + args[2].as.s.len;
        char* p = (char*)g_host->alloc(g_host->host_ctx,
                                       n == 0 ? (size_t)1 : n);
        if (p == NULL) return JEXT_ERR_OUT_OF_MEMORY;
        if (args[0].as.s.len > 0)
            memcpy(p, args[0].as.s.data, args[0].as.s.len);
        if (args[1].as.s.len > 0)
            memcpy(p + args[0].as.s.len, args[1].as.s.data, args[1].as.s.len);
        if (args[2].as.s.len > 0)
            memcpy(p + args[0].as.s.len + args[1].as.s.len, args[2].as.s.data,
                   args[2].as.s.len);
        out->tag = JEXT_STRING;
        out->as.s.data = p;
        out->as.s.len = n;
        return JEXT_OK;
    }
    case 17: { /* i64 sum_to(i64 n): 1 + ... + n (loop for GC/perf stress) */
        int64_t n = args[0].as.i;
        int64_t i;
        int64_t acc = 0;
        if (n < 0) n = 0;
        for (i = 1; i <= n; ++i) acc += i;
        out->tag = JEXT_I64;
        out->as.i = acc;
        return JEXT_OK;
    }
    default:
        set_err(err, JEXT_ERR_INTERNAL, "unknown function index");
        return JEXT_ERR_INTERNAL;
    }
}

/* ---- frozen descriptor / function table --------------------------------- */

static const JExtFunctionDesc g_functions[] = {
    {"add", "i64(i64,i64)", 0, 0},
    {"greet", "String(String)", 0, 0},
    {"is_even", "bool(i64)", 0, 0},
    {"half", "f64(f64)", 0, 0},
    {"ping", "void()", 0, 0},
    {"fail_bad_arg", "void()", 0, 0},
    {"fail_bad_state", "void()", 0, 0},
    {"fail_unsupported", "void()", 0, 0},
    {"fail_engine", "void()", 0, 0},
    {"fail_oom", "void()", 0, 0},
    {"fail_internal", "void()", 0, 0},
    {"bad_return_tag", "i64()", 0, 0},
    {"bad_return_reserved", "i64()", 0, 0},
    {"bad_return_string", "String()", 0, 0},
    {"bad_return_utf8", "String()", 0, 0},
    {"echo_string", "String(String)", 0, 0},
    {"concat3", "String(String,String,String)", 0, 0},
    {"sum_to", "i64(i64)", 0, 0}
};

static const JExtDescriptor g_descriptor = {
    JADEER_EXTENSION_ABI_VERSION,
    (uint32_t)sizeof(JExtDescriptor),
    "jadeer-ext-smoke",
    "0.1.0",
    (uint32_t)(sizeof(g_functions) / sizeof(g_functions[0])),
    0u,
    g_functions,
    ext_init,
    ext_shutdown,
    ext_dispatch
};

EXT_EXPORT const JExtDescriptor* jadeer_extension_v1(void) {
    return &g_descriptor;
}
