/* jadeer_ext.h — Jadeer generic Native Extension ABI v1 (Windows x64).
 * Frozen generic Native Extension ABI v1 contract (project docs).
 * An extension DLL exports:  const JExtDescriptor* jadeer_extension_v1(void);
 * Keep product-specific names out of this header and out of core sources. */
#ifndef JADEER_EXT_H
#define JADEER_EXT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JADEER_EXTENSION_ABI_VERSION 1u
#define JADEER_EXTENSION_ENTRY_V1    "jadeer_extension_v1"

/* ---- status codes: every extension callback returns one of these ---- */
typedef enum JExtStatus {
    JEXT_OK                 = 0,  /* success; out is valid per manifest return type */
    JEXT_ERR_BAD_ARG        = 1,  /* bad argument value/type; caller/target domain */
    JEXT_ERR_BAD_STATE      = 2,  /* operation not valid in the current state     */
    JEXT_ERR_UNSUPPORTED    = 3,  /* valid request but unsupported by this version*/
    JEXT_ERR_ENGINE         = 4,  /* underlying engine/library call failed        */
    JEXT_ERR_OUT_OF_MEMORY  = 5,  /* allocation failed                            */
    JEXT_ERR_INTERNAL       = 6   /* unexpected internal inconsistency            */
} JExtStatus;

/* ---- value tags: the complete v1 type vocabulary ---- */
typedef enum JExtType {
    JEXT_VOID   = 0,
    JEXT_BOOL   = 1,
    JEXT_I64    = 2,
    JEXT_F64    = 3,
    JEXT_STRING = 4
} JExtType;

typedef struct JExtString {
    const char* data;   /* UTF-8 bytes; NOT NUL-terminated on input; may be NULL iff len == 0 */
    size_t      len;    /* byte length, excluding any NUL                         */
} JExtString;

typedef struct JExtValue {
    uint32_t tag;       /* JExtType                                                */
    uint32_t reserved;  /* MUST be 0                                               */
    union {
        int32_t   b;    /* JEXT_BOOL: 0 or 1 (input); nonzero normalized to 1      */
        int64_t   i;    /* JEXT_I64                                                */
        double    f;    /* JEXT_F64                                                */
        JExtString s;   /* JEXT_STRING                                             */
    } as;
} JExtValue;

typedef struct JExtError {
    int32_t code;                 /* JExtStatus value (0..6)                  */
    int32_t reserved;             /* MUST be 0                                */
    char    message[256];         /* UTF-8, NUL-terminated, truncated safely  */
} JExtError;

/* Host-provided services.  Pointer is valid from init() through shutdown(). */
typedef struct JExtHostApi {
    uint32_t abi_version;         /* == JADEER_EXTENSION_ABI_VERSION (1)      */
    uint32_t struct_size;         /* == sizeof(JExtHostApi) (32 on x64)       */
    void*    host_ctx;            /* opaque; pass back to alloc/free only     */
    void*  (*alloc)(void* host_ctx, size_t size);
    void   (*free)(void* host_ctx, void* ptr);
} JExtHostApi;

typedef struct JExtFunctionDesc {
    const char* name;      /* unqualified identifier, e.g. "init"            */
    const char* signature; /* canonical: "ret(t0,t1,...)" no spaces, §4.4    */
    uint32_t    flags;     /* MUST be 0 in v1                                */
    uint32_t    reserved;  /* MUST be 0 in v1                                */
} JExtFunctionDesc;

typedef int32_t (*JExtInitFn)(const JExtHostApi* host, void** out_user, JExtError* err);
typedef int32_t (*JExtShutdownFn)(void* user, JExtError* err);
typedef int32_t (*JExtDispatchFn)(void* user, uint32_t function_index,
                                  const JExtValue* args, uint32_t argc,
                                  JExtValue* out, JExtError* err);

typedef struct JExtDescriptor {
    uint32_t abi_version;                 /* == 1                                  */
    uint32_t struct_size;                 /* == sizeof(JExtDescriptor) (64 on x64) */
    const char* name;                     /* extension name, <= 64 chars [A-Za-z0-9_-]+ */
    const char* version;                  /* NUL-terminated ASCII, <= 64 chars     */
    uint32_t function_count;              /* 1..256 (0.5.0: was 1..64)            */
    uint32_t reserved;                    /* MUST be 0                             */
    const JExtFunctionDesc* functions;    /* function_count entries; order frozen  */
    JExtInitFn     init;
    JExtShutdownFn shutdown;
    JExtDispatchFn dispatch;
} JExtDescriptor;

typedef const JExtDescriptor* (*JExtGetDescriptorFn)(void);
/* The DLL MUST export:  jadeer_extension_v1  of type JExtGetDescriptorFn. */

/* ---- frozen x64 layout (contract 4.2); checked in C11 and C++ ---- */
#if defined(__cplusplus)
#define JEXT_LAYOUT_ASSERT(cond, msg) static_assert(cond, msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define JEXT_LAYOUT_ASSERT(cond, msg) _Static_assert(cond, msg)
#else
#define JEXT_LAYOUT_ASSERT(cond, msg)
#endif
JEXT_LAYOUT_ASSERT(sizeof(JExtString) == 16, "JExtString size");
JEXT_LAYOUT_ASSERT(offsetof(JExtString, data) == 0 && offsetof(JExtString, len) == 8,
                   "JExtString layout");
JEXT_LAYOUT_ASSERT(sizeof(JExtValue) == 24, "JExtValue size");
JEXT_LAYOUT_ASSERT(offsetof(JExtValue, tag) == 0 && offsetof(JExtValue, reserved) == 4 &&
                       offsetof(JExtValue, as) == 8,
                   "JExtValue layout");
JEXT_LAYOUT_ASSERT(sizeof(JExtError) == 264, "JExtError size");
JEXT_LAYOUT_ASSERT(offsetof(JExtError, code) == 0 && offsetof(JExtError, reserved) == 4 &&
                       offsetof(JExtError, message) == 8,
                   "JExtError layout");
JEXT_LAYOUT_ASSERT(sizeof(JExtHostApi) == 32, "JExtHostApi size");
JEXT_LAYOUT_ASSERT(offsetof(JExtHostApi, host_ctx) == 8 &&
                       offsetof(JExtHostApi, alloc) == 16 &&
                       offsetof(JExtHostApi, free) == 24,
                   "JExtHostApi layout");
JEXT_LAYOUT_ASSERT(sizeof(JExtFunctionDesc) == 24, "JExtFunctionDesc size");
JEXT_LAYOUT_ASSERT(offsetof(JExtFunctionDesc, name) == 0 &&
                       offsetof(JExtFunctionDesc, signature) == 8 &&
                       offsetof(JExtFunctionDesc, flags) == 16 &&
                       offsetof(JExtFunctionDesc, reserved) == 20,
                   "JExtFunctionDesc layout");
JEXT_LAYOUT_ASSERT(sizeof(JExtDescriptor) == 64, "JExtDescriptor size");
JEXT_LAYOUT_ASSERT(offsetof(JExtDescriptor, name) == 8 &&
                       offsetof(JExtDescriptor, version) == 16 &&
                       offsetof(JExtDescriptor, function_count) == 24 &&
                       offsetof(JExtDescriptor, functions) == 32 &&
                       offsetof(JExtDescriptor, init) == 40 &&
                       offsetof(JExtDescriptor, shutdown) == 48 &&
                       offsetof(JExtDescriptor, dispatch) == 56,
                   "JExtDescriptor layout");
#undef JEXT_LAYOUT_ASSERT

#ifdef __cplusplus
}
#endif
#endif /* JADEER_EXT_H */
