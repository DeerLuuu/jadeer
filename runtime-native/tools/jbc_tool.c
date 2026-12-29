/* jadeer-jbc - read-only inspector for Jadeer .jbc bytecode images (format v1).
 *
 * Contract: docs/JADEER_JBC_TOOL_CONTRACT.md, version 1.0.
 *
 * Subcommands: info, validate, dump.  The tool is a pure consumer of the
 * frozen public API in include/jadeer_rt.h plus a self-contained read-only v1
 * image parser.  The authoritative validity verdict is always j_bc_load's:
 * the tool reads the file itself, asks the runtime to load the same bytes
 * (which validates them and never runs anything), drops the loaded graph,
 * and only then prints the structural view from its own parser.
 *
 * The tool never executes bytecode: it never calls j_vm_run, any task API or
 * any callable API, never installs a sink, never registers argv, never reads
 * environment variables or clocks, and never enables GC stress.
 *
 * Exit codes: 0 success; 1 reserved (never used); 2 usage error;
 * 3 file/load error; 4 invalid bytecode image; 5 tool internal error
 * (out of memory / output error / defensive internal error).
 */
#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS 1
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jadeer_rt.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#endif

#define NULL_REF UINT32_C(0xFFFFFFFF)

/* Tool-wide soft-failure flags.  They let deeply nested printers bail out
 * without threading a status through every helper. */
static bool g_out_failed = false; /* stdout write failed (or ferror set) */
static bool g_oom = false;        /* any malloc failure */
static bool g_internal = false;   /* defensive image-view inconsistency */

#define OUT_LIT(text) out_bytes((const char*)(text), sizeof(text) - 1u)

/* ======================================================================== */
/* Raw byte output (stdout = product output, stderr = diagnostics)          */
/* ======================================================================== */

static void out_bytes(const char* bytes, size_t len) {
    if (g_out_failed || len == 0) {
        return;
    }
    if (fwrite(bytes, 1, len, stdout) != len) {
        g_out_failed = true;
        return;
    }
    if (ferror(stdout)) {
        g_out_failed = true;
    }
}

static void out_cstr(const char* text) {
    out_bytes(text, strlen(text));
}

static void out_u64(uint64_t value) {
    char buf[24];
    size_t n = 0;
    do {
        buf[n++] = (char)('0' + (unsigned)(value % 10u));
        value /= 10u;
    } while (value != 0 && n < sizeof(buf));
    while (n > 0) {
        n -= 1;
        out_bytes(&buf[n], 1);
    }
}

static void out_hash_ref(uint32_t ref) {
    OUT_LIT("#");
    out_u64((uint64_t)ref);
}

static void out_lit_bool(bool value) {
    if (value) {
        OUT_LIT("true");
    } else {
        OUT_LIT("false");
    }
}

static void out_lit_indent(unsigned n) {
    unsigned i;
    for (i = 0; i < n; ++i) {
        OUT_LIT(" ");
    }
}

static void err_bytes(const char* bytes, size_t len) {
    if (len > 0) {
        (void)fwrite(bytes, 1, len, stderr);
    }
}

static void err_cstr(const char* text) {
    err_bytes(text, strlen(text));
}

#define ERR_LIT(text) err_bytes((const char*)(text), sizeof(text) - 1u)

/* ======================================================================== */
/* Frozen help / version text (contract 3.4)                                 */
/* ======================================================================== */

static const char k_help_text[] =
    "jadeer-jbc <subcommand> <module.jbc> [options]\n"
    "\n"
    "Inspect a Jadeer .jbc bytecode image (format v3 only). The tool never\n"
    "executes bytecode.\n"
    "\n"
    "Subcommands:\n"
    "  info        Header, pool counts and key module/function/class metadata.\n"
    "  validate    Authoritatively validate the image (loads it, never runs it).\n"
    "  dump        Full pool listing, function disassembly and all metadata.\n"
    "\n"
    "Options:\n"
    "  --max-depth <n>      Inline value-view depth cap, 0..1024 (dump only;\n"
    "                       default 4).\n"
    "  --max-items <n>      Container elements rendered inline, 0..1048576\n"
    "                       (dump only; default 8).\n"
    "  --max-string <n|unlimited>\n"
    "                       String bytes rendered (dump only; default 64).\n"
    "  --help               Print this help and exit 0.\n"
    "  --version            Print the version and exit 0.\n"
    "\n"
    "Exit codes:\n"
    "  0 success (validate: image is valid); 1 reserved (unused); 2 usage\n"
    "  error; 3 file or load error; 4 invalid bytecode image; 5 tool\n"
    "  internal error (output failure or out of memory).\n";

static const char k_version_text[] = "jadeer-jbc 0.3.0\n";

/* ======================================================================== */
/* Usage diagnostics (contract 3.3 / 9)                                      */
/* ======================================================================== */

static void usage_try_line(void) {
    ERR_LIT("Try 'jadeer-jbc --help' for more information.\n");
}

static void usage_expected_subcommand(void) {
    ERR_LIT("jadeer-jbc: expected subcommand 'info', 'validate' or 'dump'\n");
    usage_try_line();
}

static void usage_no_module(void) {
    ERR_LIT("jadeer-jbc: no module path given\n");
    usage_try_line();
}

static void usage_unexpected(const char* token) {
    ERR_LIT("jadeer-jbc: unexpected argument '");
    err_cstr(token);
    ERR_LIT("'\n");
    usage_try_line();
}

static void usage_unknown(const char* token) {
    ERR_LIT("jadeer-jbc: unknown option '");
    err_cstr(token);
    ERR_LIT("'\n");
    usage_try_line();
}

static void usage_requires_value(const char* option) {
    ERR_LIT("jadeer-jbc: option '");
    err_cstr(option);
    ERR_LIT("' requires a value\n");
    usage_try_line();
}

static void usage_duplicate(const char* option) {
    ERR_LIT("jadeer-jbc: duplicate option '");
    err_cstr(option);
    ERR_LIT("'\n");
    usage_try_line();
}

static void usage_invalid_value(const char* value, const char* option) {
    ERR_LIT("jadeer-jbc: invalid value '");
    err_cstr(value);
    ERR_LIT("' for option '");
    err_cstr(option);
    ERR_LIT("'\n");
    usage_try_line();
}

static void usage_not_valid_for(const char* option, const char* subcommand) {
    ERR_LIT("jadeer-jbc: option '");
    err_cstr(option);
    ERR_LIT("' is not valid for subcommand '");
    err_cstr(subcommand);
    ERR_LIT("'\n");
    usage_try_line();
}

/* ======================================================================== */
/* CLI (contract 3 + A1 section 16 Errata-C1)                                */
/* ======================================================================== */

enum {
    SUB_NONE = 0,
    SUB_INFO,
    SUB_VALIDATE,
    SUB_DUMP
};

typedef struct Cli {
    int subcommand;
    const char* module_path;
    uint32_t max_depth; /* dump only, 0..1024, default 4 */
    uint32_t max_items; /* dump only, 0..1048576, default 8 */
    size_t max_string;  /* dump only, 0..J_BC_MAX_STRING_BYTES, or SIZE_MAX; default 64 */
    bool seen_depth;
    bool seen_items;
    bool seen_string;
} Cli;

typedef enum ParseResult {
    PARSE_RUN = 0,
    PARSE_HELP,
    PARSE_VERSION,
    PARSE_ERROR
} ParseResult;

static const char* subcommand_name(int sub) {
    switch (sub) {
    case SUB_INFO:
        return "info";
    case SUB_VALIDATE:
        return "validate";
    case SUB_DUMP:
        return "dump";
    default:
        return "";
    }
}

static bool is_dump_option(const char* token) {
    return strcmp(token, "--max-depth") == 0 ||
           strcmp(token, "--max-items") == 0 ||
           strcmp(token, "--max-string") == 0;
}

/* Errata-C1 same-name repeat lookahead.  There is no `--` separator in this
 * tool, so the whole remaining token stream is scanned; the value token of a
 * recognized value-taking option is skipped. */
static bool same_option_recurs(char** argv, int argc, int from,
                               const char* option) {
    int j = from;
    while (j < argc) {
        const char* token = argv[j];
        if (is_dump_option(token)) {
            j += 2;
            continue;
        }
        if (strcmp(token, option) == 0) {
            return true;
        }
        j += 1;
    }
    return false;
}

/* Strict unsigned decimal: non-empty, digits only (leading zeros allowed),
 * no sign/space/hex, must fit in `max`. */
static bool parse_decimal(const char* text, uint64_t max, uint64_t* out) {
    uint64_t accum = 0;
    size_t i;
    if (text[0] == '\0') {
        return false;
    }
    for (i = 0; text[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)text[i];
        uint64_t digit;
        if (c < (unsigned char)'0' || c > (unsigned char)'9') {
            return false;
        }
        digit = (uint64_t)(c - (unsigned char)'0');
        if (accum > (max - digit) / 10u) {
            return false;
        }
        accum = accum * 10u + digit;
    }
    *out = accum;
    return true;
}

static ParseResult parse_cli(int argc, char** argv, Cli* out) {
    int i;

    memset(out, 0, sizeof(*out));
    out->subcommand = SUB_NONE;
    out->module_path = NULL;
    out->max_depth = 4u;
    out->max_items = 8u;
    out->max_string = 64u;

    for (i = 1; i < argc; ++i) {
        char* token = argv[i];

        if (out->subcommand == SUB_NONE) {
            if (strcmp(token, "--help") == 0 ||
                strcmp(token, "--version") == 0) {
                bool is_help = (strcmp(token, "--help") == 0);
                if (same_option_recurs(argv, argc, i + 1, token)) {
                    usage_duplicate(token);
                    return PARSE_ERROR;
                }
                return is_help ? PARSE_HELP : PARSE_VERSION;
            }
            if (strcmp(token, "info") == 0) {
                out->subcommand = SUB_INFO;
                continue;
            }
            if (strcmp(token, "validate") == 0) {
                out->subcommand = SUB_VALIDATE;
                continue;
            }
            if (strcmp(token, "dump") == 0) {
                out->subcommand = SUB_DUMP;
                continue;
            }
            /* First non help/version token is anything else (including an
             * option-shaped token): expected-subcommand usage error. */
            usage_expected_subcommand();
            return PARSE_ERROR;
        }

        if (strcmp(token, "--help") == 0 ||
            strcmp(token, "--version") == 0) {
            bool is_help = (strcmp(token, "--help") == 0);
            if (same_option_recurs(argv, argc, i + 1, token)) {
                usage_duplicate(token);
                return PARSE_ERROR;
            }
            return is_help ? PARSE_HELP : PARSE_VERSION;
        }

        if (token[0] == '-') {
            if (!is_dump_option(token)) {
                usage_unknown(token);
                return PARSE_ERROR;
            }
            if (strcmp(token, "--max-depth") == 0) {
                if (out->seen_depth) {
                    usage_duplicate(token);
                    return PARSE_ERROR;
                }
                if (out->subcommand != SUB_DUMP) {
                    usage_not_valid_for(token, subcommand_name(out->subcommand));
                    return PARSE_ERROR;
                }
                if (i + 1 >= argc) {
                    usage_requires_value(token);
                    return PARSE_ERROR;
                }
                {
                    const char* value = argv[++i];
                    uint64_t parsed = 0;
                    if (!parse_decimal(value, 1024u, &parsed)) {
                        usage_invalid_value(value, token);
                        return PARSE_ERROR;
                    }
                    out->max_depth = (uint32_t)parsed;
                    out->seen_depth = true;
                }
            } else if (strcmp(token, "--max-items") == 0) {
                if (out->seen_items) {
                    usage_duplicate(token);
                    return PARSE_ERROR;
                }
                if (out->subcommand != SUB_DUMP) {
                    usage_not_valid_for(token, subcommand_name(out->subcommand));
                    return PARSE_ERROR;
                }
                if (i + 1 >= argc) {
                    usage_requires_value(token);
                    return PARSE_ERROR;
                }
                {
                    const char* value = argv[++i];
                    uint64_t parsed = 0;
                    if (!parse_decimal(value, 1048576u, &parsed)) {
                        usage_invalid_value(value, token);
                        return PARSE_ERROR;
                    }
                    out->max_items = (uint32_t)parsed;
                    out->seen_items = true;
                }
            } else {
                /* --max-string */
                if (out->seen_string) {
                    usage_duplicate(token);
                    return PARSE_ERROR;
                }
                if (out->subcommand != SUB_DUMP) {
                    usage_not_valid_for(token, subcommand_name(out->subcommand));
                    return PARSE_ERROR;
                }
                if (i + 1 >= argc) {
                    usage_requires_value(token);
                    return PARSE_ERROR;
                }
                {
                    const char* value = argv[++i];
                    if (strcmp(value, "unlimited") == 0) {
                        out->max_string = SIZE_MAX;
                        out->seen_string = true;
                    } else {
                        uint64_t parsed = 0;
                        if (!parse_decimal(value, (uint64_t)J_BC_MAX_STRING_BYTES,
                                           &parsed)) {
                            usage_invalid_value(value, token);
                            return PARSE_ERROR;
                        }
                        out->max_string = (size_t)parsed;
                        out->seen_string = true;
                    }
                }
            }
        } else if (out->module_path == NULL) {
            out->module_path = token;
        } else {
            usage_unexpected(token);
            return PARSE_ERROR;
        }
    }

    if (out->subcommand == SUB_NONE) {
        usage_expected_subcommand();
        return PARSE_ERROR;
    }
    if (out->module_path == NULL) {
        usage_no_module();
        return PARSE_ERROR;
    }
    return PARSE_RUN;
}

/* ======================================================================== */
/* File reading (contract 4.1.1; own C stdio, binary mode)                   */
/* ======================================================================== */

typedef enum ReadStatus {
    READ_OK = 0,
    READ_INVALID_PATH,
    READ_NOT_FOUND,
    READ_IO,
    READ_TOO_LARGE,
    READ_OOM
} ReadStatus;

#if defined(_WIN32)
#define TOOL_FSEEK(f, off, whence) _fseeki64((f), (off), (whence))
#define TOOL_FTELL(f) _ftelli64(f)
#else
#define TOOL_FSEEK(f, off, whence) fseeko((f), (off), (whence))
#define TOOL_FTELL(f) ftello(f)
#endif

static ReadStatus read_image_file(const char* path, unsigned char** out_bytes,
                                  size_t* out_len) {
    size_t path_len = strlen(path);
    FILE* f;
    long long size = 0;
    unsigned char* buffer;

    *out_bytes = NULL;
    *out_len = 0;

    if (path_len == 0 || path_len > J_PLATFORM_MAX_TEXT_BYTES) {
        return READ_INVALID_PATH;
    }

#if defined(_WIN32)
    {
        wchar_t wpath[4100];
        int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 4100);
        DWORD attrs;
        if (n <= 0) {
            return READ_NOT_FOUND;
        }
        attrs = GetFileAttributesW(wpath);
        if (attrs != INVALID_FILE_ATTRIBUTES &&
            (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return READ_IO;
        }
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
                return READ_NOT_FOUND;
            }
            if (e == ERROR_INVALID_NAME) {
                return READ_NOT_FOUND;
            }
            return READ_IO;
        }
        f = _wfopen(wpath, L"rb");
    }
#else
    {
        struct stat st;
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
            return READ_IO;
        }
    }
    f = fopen(path, "rb");
#endif
    if (f == NULL) {
#if defined(_WIN32)
        return READ_NOT_FOUND;
#else
        if (errno == ENOENT || errno == ENOTDIR) {
            return READ_NOT_FOUND;
        }
        return READ_IO;
#endif
    }

    if (TOOL_FSEEK(f, 0, SEEK_END) != 0) {
        (void)fclose(f);
        return READ_IO;
    }
    size = (long long)TOOL_FTELL(f);
    if (size < 0) {
        (void)fclose(f);
        return READ_IO;
    }
    if ((uint64_t)size > (uint64_t)J_BC_MAX_IMAGE_BYTES) {
        (void)fclose(f);
        return READ_TOO_LARGE;
    }
    if (TOOL_FSEEK(f, 0, SEEK_SET) != 0) {
        (void)fclose(f);
        return READ_IO;
    }

    buffer = (unsigned char*)malloc((size_t)size + 1u);
    if (buffer == NULL) {
        (void)fclose(f);
        return READ_OOM;
    }
    if (size > 0) {
        size_t got = fread(buffer, 1, (size_t)size, f);
        if (got != (size_t)size) {
            free(buffer);
            (void)fclose(f);
            return READ_IO;
        }
    }
    if (ferror(f)) {
        free(buffer);
        (void)fclose(f);
        return READ_IO;
    }
    (void)fclose(f);
    *out_bytes = buffer;
    *out_len = (size_t)size;
    return READ_OK;
}

/* ======================================================================== */
/* Read-only v1/v2 image view (defensive: every read is bounds checked)      */
/* ======================================================================== */

static uint32_t rd_u32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64(const unsigned char* p) {
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}

typedef struct ImageView {
    const unsigned char* data;
    size_t len;
    uint32_t version;
    uint32_t flags;
    uint32_t pool_count;
    uint32_t root_index;
    bool has_checksum;
    uint32_t* starts; /* pool_count: byte offset of each record's tag byte */
} ImageView;

/* Advances a bounded reader over one record body. */
typedef struct BodyCur {
    const unsigned char* p;
    uint32_t len;
    uint32_t pos;
    bool bad;
} BodyCur;

static void cur_init(BodyCur* c, const unsigned char* body, uint32_t len) {
    c->p = body;
    c->len = len;
    c->pos = 0;
    c->bad = false;
}

static uint8_t cur_u8(BodyCur* c) {
    if (c->bad || c->len - c->pos < 1u) {
        c->bad = true;
        return 0;
    }
    return c->p[c->pos++];
}

static uint32_t cur_u32(BodyCur* c) {
    uint32_t v;
    if (c->bad || c->len - c->pos < 4u) {
        c->bad = true;
        return 0;
    }
    v = rd_u32(c->p + c->pos);
    c->pos += 4u;
    return v;
}

static void cur_skip(BodyCur* c, uint64_t n) {
    if (c->bad) {
        return;
    }
    if (n > (uint64_t)(c->len - c->pos)) {
        c->bad = true;
        return;
    }
    c->pos += (uint32_t)n;
}

static bool body_u32_at(const unsigned char* body, uint32_t blen, uint32_t off,
                        uint32_t* out) {
    if (off > blen || blen - off < 4u) {
        g_internal = true;
        return false;
    }
    *out = rd_u32(body + off);
    return true;
}

static bool rec_offset(const ImageView* im, uint32_t idx, uint32_t* out) {
    if (idx >= im->pool_count) {
        g_internal = true;
        return false;
    }
    *out = im->starts[idx];
    return true;
}

static bool rec_body(const ImageView* im, uint32_t idx,
                     const unsigned char** body, uint32_t* blen) {
    uint32_t off;
    if (!rec_offset(im, idx, &off)) {
        return false;
    }
    *blen = rd_u32(im->data + off + 1u);
    *body = im->data + off + 5u;
    return true;
}

static bool rec_tag(const ImageView* im, uint32_t idx, uint8_t* tag) {
    uint32_t off;
    if (!rec_offset(im, idx, &off)) {
        return false;
    }
    *tag = im->data[off];
    return true;
}

/* Build the pool index: every record is tag|u32 body_len|body and the
 * records must exactly fill [32, len - checksum).  Only called after the
 * loader gate succeeded, so a failure here is a defensive internal error. */
static bool image_build(ImageView* im) {
    size_t end;
    size_t pos;
    uint32_t i;

    im->starts = NULL;
    im->has_checksum = (im->flags & 1u) != 0;
    if (im->len < 32u) {
        g_internal = true;
        return false;
    }
    end = im->len - (im->has_checksum ? 8u : 0u);
    if (im->pool_count > 0) {
        im->starts = (uint32_t*)malloc((size_t)im->pool_count * sizeof(uint32_t));
        if (im->starts == NULL) {
            g_oom = true;
            return false;
        }
    }
    pos = 32u;
    for (i = 0; i < im->pool_count; ++i) {
        uint32_t blen;
        if (pos > end || end - pos < 5u) {
            g_internal = true;
            return false;
        }
        blen = rd_u32(im->data + pos + 1u);
        if ((uint64_t)blen > (uint64_t)(end - pos - 5u)) {
            g_internal = true;
            return false;
        }
        im->starts[i] = (uint32_t)pos;
        pos += 5u + (size_t)blen;
    }
    if (pos != end) {
        g_internal = true;
        return false;
    }
    return true;
}

/* ======================================================================== */
/* Record field parsers (layouts: RN-I-B contract sections 3 and 4)          */
/* ======================================================================== */

typedef struct FnInfo {
    const unsigned char* body;
    uint32_t blen;
    uint32_t name_ref;
    uint32_t arity;
    uint32_t local_count;
    uint8_t flags;
    uint32_t const_count;
    uint32_t consts_off;
    uint32_t code_len;
    uint32_t code_off;
    uint32_t line_off; /* UINT32_MAX when has_line_table is clear */
    uint32_t ex_count;
    uint32_t ex_off;
    uint32_t super_ref; /* NULL_REF when has_super_target is clear */
} FnInfo;

typedef struct ClassInfo {
    const unsigned char* body;
    uint32_t blen;
    uint32_t name_ref;
    uint32_t base_ref;
    uint32_t own_count;
    uint32_t fields_off;
    uint8_t flags;
    uint32_t trait_count;
    uint32_t traits_off;
    uint32_t iface_count;
    uint32_t ifaces_off;
    uint32_t method_count;
    uint32_t methods_off;
    uint32_t static_count;
    uint32_t statics_off;
} ClassInfo;

typedef struct ModuleInfo {
    const unsigned char* body;
    uint32_t blen;
    uint32_t name_ref;
    uint32_t function_count;
    uint32_t fns_off;
    uint32_t global_count;
    uint32_t globals_off;
} ModuleInfo;

static bool parse_fn_record(const ImageView* im, uint32_t idx, FnInfo* out) {
    const unsigned char* body;
    uint32_t blen;
    BodyCur c;
    uint8_t tag;
    if (!rec_tag(im, idx, &tag) || tag != 0x0Au) {
        g_internal = true;
        return false;
    }
    if (!rec_body(im, idx, &body, &blen)) {
        return false;
    }
    out->body = body;
    out->blen = blen;
    cur_init(&c, body, blen);
    out->name_ref = cur_u32(&c);
    out->arity = cur_u32(&c);
    out->local_count = cur_u32(&c);
    out->flags = cur_u8(&c);
    out->const_count = cur_u32(&c);
    out->consts_off = c.pos;
    cur_skip(&c, (uint64_t)out->const_count * 4u);
    out->code_len = cur_u32(&c);
    out->code_off = c.pos;
    cur_skip(&c, (uint64_t)out->code_len * 4u);
    if ((out->flags & 2u) != 0) {
        out->line_off = c.pos;
        cur_skip(&c, (uint64_t)out->code_len * 4u);
    } else {
        out->line_off = UINT32_MAX;
    }
    out->ex_count = cur_u32(&c);
    out->ex_off = c.pos;
    cur_skip(&c, (uint64_t)out->ex_count * 20u);
    if ((out->flags & 4u) != 0) {
        out->super_ref = cur_u32(&c);
    } else {
        out->super_ref = NULL_REF;
    }
    if (c.bad || c.pos != c.len || (out->flags & ~7u) != 0) {
        g_internal = true;
        return false;
    }
    return true;
}

static bool parse_class_record(const ImageView* im, uint32_t idx,
                               ClassInfo* out) {
    const unsigned char* body;
    uint32_t blen;
    BodyCur c;
    uint8_t tag;
    uint8_t subtype;
    if (!rec_tag(im, idx, &tag) || tag != 0x09u) {
        g_internal = true;
        return false;
    }
    if (!rec_body(im, idx, &body, &blen)) {
        return false;
    }
    out->body = body;
    out->blen = blen;
    cur_init(&c, body, blen);
    subtype = cur_u8(&c);
    if (subtype != 0x01u) {
        g_internal = true;
        return false;
    }
    out->name_ref = cur_u32(&c);
    out->base_ref = cur_u32(&c);
    out->own_count = cur_u32(&c);
    out->fields_off = c.pos;
    cur_skip(&c, (uint64_t)out->own_count * 4u);
    out->flags = cur_u8(&c);
    out->trait_count = cur_u32(&c);
    out->traits_off = c.pos;
    cur_skip(&c, (uint64_t)out->trait_count * 4u);
    out->iface_count = cur_u32(&c);
    out->ifaces_off = c.pos;
    cur_skip(&c, (uint64_t)out->iface_count * 4u);
    out->method_count = cur_u32(&c);
    out->methods_off = c.pos;
    cur_skip(&c, (uint64_t)out->method_count * 8u);
    out->static_count = cur_u32(&c);
    out->statics_off = c.pos;
    cur_skip(&c, (uint64_t)out->static_count * 4u);
    if (c.bad || c.pos != c.len || (out->flags & ~3u) != 0) {
        g_internal = true;
        return false;
    }
    return true;
}

static bool parse_module_record(const ImageView* im, uint32_t idx,
                                ModuleInfo* out) {
    const unsigned char* body;
    uint32_t blen;
    BodyCur c;
    uint8_t tag;
    uint8_t subtype;
    if (!rec_tag(im, idx, &tag) || tag != 0x09u) {
        g_internal = true;
        return false;
    }
    if (!rec_body(im, idx, &body, &blen)) {
        return false;
    }
    out->body = body;
    out->blen = blen;
    cur_init(&c, body, blen);
    subtype = cur_u8(&c);
    if (subtype != 0x03u) {
        g_internal = true;
        return false;
    }
    out->name_ref = cur_u32(&c);
    out->function_count = cur_u32(&c);
    out->fns_off = c.pos;
    cur_skip(&c, (uint64_t)out->function_count * 4u);
    out->global_count = cur_u32(&c);
    out->globals_off = c.pos;
    cur_skip(&c, (uint64_t)out->global_count * 4u);
    if (c.bad || c.pos != c.len) {
        g_internal = true;
        return false;
    }
    return true;
}

/* Object record: returns subtype plus parsed body cursor geometry. */
static bool object_record_head(const ImageView* im, uint32_t idx,
                               uint8_t* subtype, const unsigned char** body,
                               uint32_t* blen) {
    uint8_t tag;
    if (!rec_tag(im, idx, &tag) || tag != 0x09u) {
        g_internal = true;
        return false;
    }
    if (!rec_body(im, idx, body, blen) || *blen < 1u) {
        g_internal = true;
        return false;
    }
    *subtype = (*body)[0];
    return true;
}

/* Numeric value of a class record: own + all inherited fields. */
static bool class_total_fields(const ImageView* im, uint32_t class_ref,
                               uint32_t* out) {
    uint64_t total = 0;
    uint32_t cur = class_ref;
    uint64_t guard = 0;
    while (cur != NULL_REF) {
        ClassInfo ci;
        if (!parse_class_record(im, cur, &ci)) {
            return false;
        }
        total += (uint64_t)ci.own_count;
        if (total > (uint64_t)UINT32_MAX) {
            g_internal = true;
            return false;
        }
        cur = ci.base_ref;
        guard += 1;
        if (guard > (uint64_t)im->pool_count) {
            g_internal = true;
            return false;
        }
    }
    *out = (uint32_t)total;
    return true;
}

/* Build per-class total field counts once (iterative, with memoisation).
 * Non-class records keep the UINT32_MAX sentinel. */
static uint32_t* g_class_totals = NULL;

static bool compute_class_totals(const ImageView* im) {
    uint32_t* totals;
    uint32_t* chain = NULL;
    size_t chain_cap = 0;
    uint32_t ci;

    totals = (uint32_t*)malloc((size_t)im->pool_count * sizeof(uint32_t) + 1u);
    if (totals == NULL) {
        g_oom = true;
        return false;
    }
    for (ci = 0; ci < im->pool_count; ++ci) {
        totals[ci] = UINT32_MAX;
    }
    for (ci = 0; ci < im->pool_count; ++ci) {
        const unsigned char* body;
        uint32_t blen;
        uint8_t subtype;
        size_t n = 0;
        uint32_t cur = ci;
        uint64_t running = 0;
        bool is_class = false;

        {
            uint8_t ci_tag = 0;
            if (!rec_tag(im, ci, &ci_tag)) {
                goto fail;
            }
            if (ci_tag != 0x09u) {
                continue; /* not an object record: never a class */
            }
        }
        if (!object_record_head(im, ci, &subtype, &body, &blen)) {
            goto fail;
        }
        is_class = (subtype == 0x01u);
        if (!is_class || totals[ci] != UINT32_MAX) {
            continue;
        }
        while (cur != NULL_REF) {
            ClassInfo c;
            if (cur >= im->pool_count) {
                g_internal = true;
                goto fail;
            }
            if (totals[cur] != UINT32_MAX) {
                running = (uint64_t)totals[cur];
                break;
            }
            if (n == chain_cap) {
                size_t new_cap = (chain_cap == 0) ? 16u : chain_cap * 2u;
                uint32_t* grown =
                    (uint32_t*)realloc(chain, new_cap * sizeof(uint32_t));
                if (grown == NULL) {
                    g_oom = true;
                    goto fail;
                }
                chain = grown;
                chain_cap = new_cap;
            }
            chain[n++] = cur;
            if (!parse_class_record(im, cur, &c)) {
                goto fail;
            }
            cur = c.base_ref;
            if (n > (size_t)im->pool_count) {
                g_internal = true;
                goto fail;
            }
        }
        while (n > 0) {
            ClassInfo c;
            n -= 1;
            if (!parse_class_record(im, chain[n], &c)) {
                goto fail;
            }
            running += (uint64_t)c.own_count;
            if (running > (uint64_t)UINT32_MAX) {
                g_internal = true;
                goto fail;
            }
            totals[chain[n]] = (uint32_t)running;
        }
    }
    free(chain);
    g_class_totals = totals;
    return true;

fail:
    free(chain);
    free(totals);
    return false;
}

/* ======================================================================== */
/* Strings, bigints, floats                                                  */
/* ======================================================================== */

static size_t g_string_limit = 64u; /* 64 for info; --max-string for dump */

static bool string_record_bytes(const ImageView* im, uint32_t ref,
                                const unsigned char** bytes, uint32_t* nbytes) {
    const unsigned char* body;
    uint32_t blen;
    uint8_t tag;
    uint32_t n;
    if (!rec_tag(im, ref, &tag) || tag != 0x04u) {
        g_internal = true;
        return false;
    }
    if (!rec_body(im, ref, &body, &blen) || blen < 4u) {
        g_internal = true;
        return false;
    }
    n = rd_u32(body);
    if ((uint64_t)n > (uint64_t)(blen - 4u)) {
        g_internal = true;
        return false;
    }
    *bytes = body + 4u;
    *nbytes = n;
    return true;
}

/* string-view: quoted, escaped, byte-truncated at g_string_limit with the
 * `…(+<N> bytes)` marker outside the closing quote. */
static void emit_string_view_bytes(const unsigned char* bytes, uint32_t n) {
    uint64_t limit = (uint64_t)g_string_limit;
    uint32_t shown;
    uint32_t i;
    static const char hex_digits[] = "0123456789abcdef";

    shown = (limit < (uint64_t)n) ? (uint32_t)limit : n;
    OUT_LIT("\"");
    {
        uint32_t run_start = 0;
        for (i = 0; i < shown; ++i) {
            unsigned c = bytes[i];
            if (c == (unsigned)'\\' || c == (unsigned)'"' || c <= 0x1Fu ||
                c == 0x7Fu) {
                /* Flush the pending run of bytes that need no escape. */
                if (i > run_start) {
                    out_bytes((const char*)bytes + run_start, i - run_start);
                }
                if (c == (unsigned)'\\') {
                    OUT_LIT("\\\\");
                } else if (c == (unsigned)'"') {
                    OUT_LIT("\\\"");
                } else {
                    char esc[4];
                    esc[0] = '\\';
                    esc[1] = 'x';
                    esc[2] = hex_digits[(c >> 4) & 0xFu];
                    esc[3] = hex_digits[c & 0xFu];
                    out_bytes(esc, 4u);
                }
                run_start = i + 1u;
            }
        }
        if (shown > run_start) {
            out_bytes((const char*)bytes + run_start, shown - run_start);
        }
    }
    OUT_LIT("\"");
    if ((uint64_t)n > limit) {
        OUT_LIT("\xE2\x80\xA6(+");
        out_u64((uint64_t)n - limit);
        OUT_LIT(" bytes)");
    }
}

static bool emit_string_ref(const ImageView* im, uint32_t ref) {
    const unsigned char* bytes;
    uint32_t n;
    if (!string_record_bytes(im, ref, &bytes, &n)) {
        return false;
    }
    emit_string_view_bytes(bytes, n);
    return true;
}

static void emit_float_bits_view(uint64_t bits) {
    char buf[40];
    int n = snprintf(buf, sizeof(buf), "float(0x%016llx)",
                     (unsigned long long)bits);
    if (n > 0) {
        out_bytes(buf, (size_t)n);
    }
}

/* bigint(<decimal>): value semantics, canonical (high zero limbs ignored;
 * numeric zero prints 0 without a sign).  Iterative base-1e9 conversion. */
static bool emit_bigint_ref(const ImageView* im, uint32_t ref) {
    const unsigned char* body;
    uint32_t blen;
    uint8_t tag;
    uint32_t nlimbs;
    const unsigned char* limbs;
    size_t n;
    uint32_t* work;
    uint32_t* chunks;
    size_t chunk_cap;
    size_t chunk_count = 0;
    bool negative;

    if (!rec_tag(im, ref, &tag) || tag != 0x03u) {
        g_internal = true;
        return false;
    }
    if (!rec_body(im, ref, &body, &blen) || blen < 5u) {
        g_internal = true;
        return false;
    }
    negative = (body[0] != 0);
    nlimbs = rd_u32(body + 1u);
    if (nlimbs == 0 || (uint64_t)nlimbs * 4u > (uint64_t)(blen - 5u)) {
        g_internal = true;
        return false;
    }
    limbs = body + 5u;
    n = nlimbs;
    while (n > 0 && rd_u32(limbs + (size_t)(n - 1u) * 4u) == 0) {
        n -= 1;
    }
    if (n == 0) {
        OUT_LIT("0");
        return true;
    }
    work = (uint32_t*)malloc(n * sizeof(uint32_t));
    if (work == NULL) {
        g_oom = true;
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        work[i] = rd_u32(limbs + i * 4u);
    }
    chunk_cap = n * 2u + 4u;
    chunks = (uint32_t*)malloc(chunk_cap * sizeof(uint32_t));
    if (chunks == NULL) {
        free(work);
        g_oom = true;
        return false;
    }
    while (n > 0) {
        uint64_t rem = 0;
        for (size_t i = n; i > 0; --i) {
            uint64_t cur = (rem << 32) | (uint64_t)work[i - 1u];
            work[i - 1u] = (uint32_t)(cur / 1000000000u);
            rem = cur % 1000000000u;
        }
        chunks[chunk_count++] = (uint32_t)rem;
        while (n > 0 && work[n - 1u] == 0) {
            n -= 1;
        }
    }
    free(work);

    if (negative) {
        OUT_LIT("-");
    }
    {
        char buf[16];
        int printed = snprintf(buf, sizeof(buf), "%u", chunks[chunk_count - 1u]);
        if (printed > 0) {
            out_bytes(buf, (size_t)printed);
        }
        for (size_t k = chunk_count - 1u; k > 0; --k) {
            printed = snprintf(buf, sizeof(buf), "%09u", chunks[k - 1u]);
            if (printed > 0) {
                out_bytes(buf, (size_t)printed);
            }
        }
    }
    free(chunks);
    return true;
}

/* ======================================================================== */
/* Value view (contract 7.3): explicit task stack, depth-bounded, no visited */
/* ======================================================================== */

enum {
    VT_VALUE = 0,
    VT_LIT,
    VT_TRUNC,
    VT_STRING,
    VT_FIELD
};

typedef struct VTask {
    uint8_t kind;
    uint32_t ref;
    uint32_t aux; /* VALUE: depth; TRUNC: count; FIELD: field index */
    const char* lit;
    size_t lit_len;
} VTask;

typedef struct VStack {
    VTask* items;
    size_t len;
    size_t cap;
} VStack;

static bool vs_push(VStack* st, uint8_t kind, uint32_t ref, uint32_t aux,
                    const char* lit, size_t lit_len) {
    if (st->len == st->cap) {
        size_t new_cap = (st->cap == 0) ? 64u : st->cap * 2u;
        VTask* grown = (VTask*)realloc(st->items, new_cap * sizeof(VTask));
        if (grown == NULL) {
            g_oom = true;
            return false;
        }
        st->items = grown;
        st->cap = new_cap;
    }
    st->items[st->len].kind = kind;
    st->items[st->len].ref = ref;
    st->items[st->len].aux = aux;
    st->items[st->len].lit = lit;
    st->items[st->len].lit_len = lit_len;
    st->len += 1;
    return true;
}

#define PUSH_LIT(st, text) vs_push((st), VT_LIT, 0u, 0u, (text), sizeof(text) - 1u)

static bool push_value(VStack* st, uint32_t ref, uint32_t depth) {
    return vs_push(st, VT_VALUE, ref, depth, NULL, 0u);
}

/* Resolves the field name ref for global field index `index` of the class
 * `class_ref` (inherited fields first, then own fields: RN-C prefix layout). */
static bool field_name_ref(const ImageView* im, uint32_t class_ref,
                           uint32_t index, uint32_t* name_ref) {
    uint32_t total = 0;
    uint32_t remaining;
    uint32_t cur = class_ref;
    uint64_t guard = 0;

    if (g_class_totals != NULL && class_ref < im->pool_count &&
        g_class_totals[class_ref] != UINT32_MAX) {
        total = g_class_totals[class_ref];
    } else if (!class_total_fields(im, class_ref, &total)) {
        return false;
    }
    remaining = total;
    while (cur != NULL_REF) {
        ClassInfo ci;
        uint32_t base_total;
        if (!parse_class_record(im, cur, &ci)) {
            return false;
        }
        if (ci.own_count > remaining) {
            g_internal = true;
            return false;
        }
        base_total = remaining - ci.own_count;
        if (index >= base_total && index < remaining) {
            return body_u32_at(ci.body, ci.blen,
                               ci.fields_off + (index - base_total) * 4u,
                               name_ref);
        }
        remaining = base_total;
        cur = ci.base_ref;
        guard += 1;
        if (guard > (uint64_t)im->pool_count) {
            g_internal = true;
            return false;
        }
    }
    g_internal = true;
    return false;
}

static bool push_record_refs(VStack* st, const unsigned char* body,
                             uint32_t blen, uint32_t off, uint32_t n,
                             uint32_t depth) {
    uint32_t i;
    for (i = n; i > 0; --i) {
        uint32_t r;
        if (!body_u32_at(body, blen, off + (i - 1u) * 4u, &r)) {
            return false;
        }
        if (!push_value(st, r, depth)) {
            return false;
        }
        if (i > 1u && !PUSH_LIT(st, ", ")) {
            return false;
        }
    }
    return true;
}

/* Renders one value view at `root_ref` with the given budgets. */
static void emit_value_view(const ImageView* im, uint32_t root_ref,
                            uint32_t max_depth, uint32_t max_items) {
    VStack st;
    st.items = NULL;
    st.len = 0;
    st.cap = 0;
    if (!push_value(&st, root_ref, max_depth)) {
        free(st.items);
        return;
    }

    while (st.len > 0) {
        VTask t;
        uint32_t off;
        uint8_t tag;

        if (g_out_failed || g_internal || g_oom) {
            break;
        }
        st.len -= 1;
        t = st.items[st.len];

        if (t.kind == VT_LIT) {
            out_bytes(t.lit, t.lit_len);
            continue;
        }
        if (t.kind == VT_TRUNC) {
            /* Errata-J2.1: with zero shown items the marker sits alone in
             * the brackets, without the leading ", " separator. */
            if (t.ref != 0u) {
                OUT_LIT("\xE2\x80\xA6(+");
            } else {
                OUT_LIT(", \xE2\x80\xA6(+");
            }
            out_u64((uint64_t)t.aux);
            OUT_LIT(")");
            continue;
        }
        if (t.kind == VT_STRING) {
            (void)emit_string_ref(im, t.ref);
            continue;
        }
        if (t.kind == VT_FIELD) {
            uint32_t name_ref = 0;
            if (field_name_ref(im, t.ref, t.aux, &name_ref)) {
                (void)emit_string_ref(im, name_ref);
                OUT_LIT("=");
            }
            continue;
        }

        /* VT_VALUE */
        if (t.ref >= im->pool_count) {
            g_internal = true;
            break;
        }
        off = im->starts[t.ref];
        tag = im->data[off];
        switch (tag) {
        case 0x00u:
            OUT_LIT("null");
            break;
        case 0x01u: {
            const unsigned char* body;
            uint32_t blen;
            if (!rec_body(im, t.ref, &body, &blen) || blen != 1u ||
                body[0] > 1u) {
                g_internal = true;
                break;
            }
            out_lit_bool(body[0] != 0);
            break;
        }
        case 0x02u: {
            const unsigned char* body;
            uint32_t blen;
            if (!rec_body(im, t.ref, &body, &blen) || blen != 8u) {
                g_internal = true;
                break;
            }
            emit_float_bits_view(rd_u64(body));
            break;
        }
        case 0x03u:
            OUT_LIT("bigint(");
            (void)emit_bigint_ref(im, t.ref);
            OUT_LIT(")");
            break;
        case 0x04u:
            (void)emit_string_ref(im, t.ref);
            break;
        case 0x05u:
        case 0x06u:
        case 0x08u: {
            const unsigned char* body;
            uint32_t blen;
            uint32_t n;
            uint32_t m;
            if (!rec_body(im, t.ref, &body, &blen) || blen < 4u) {
                g_internal = true;
                break;
            }
            n = rd_u32(body);
            if ((uint64_t)n * 4u > (uint64_t)(blen - 4u)) {
                g_internal = true;
                break;
            }
            if (t.aux == 0) {
                out_hash_ref(t.ref);
                break;
            }
            if (tag == 0x05u) {
                OUT_LIT("array(");
            } else if (tag == 0x06u) {
                OUT_LIT("tuple(");
            } else {
                OUT_LIT("set(");
            }
            out_u64((uint64_t)n);
            OUT_LIT(")[");
            m = (n > max_items) ? max_items : n;
            if (!PUSH_LIT(&st, "]")) {
                break;
            }
            if (n > m &&
                !vs_push(&st, VT_TRUNC, m == 0u ? 1u : 0u, n - m, NULL, 0u)) {
                break;
            }
            (void)push_record_refs(&st, body, blen, 4u, m, t.aux - 1u);
            break;
        }
        case 0x07u: {
            const unsigned char* body;
            uint32_t blen;
            uint32_t n;
            uint32_t m;
            uint32_t i;
            if (!rec_body(im, t.ref, &body, &blen) || blen < 4u) {
                g_internal = true;
                break;
            }
            n = rd_u32(body);
            if ((uint64_t)n * 8u > (uint64_t)(blen - 4u)) {
                g_internal = true;
                break;
            }
            if (t.aux == 0) {
                out_hash_ref(t.ref);
                break;
            }
            OUT_LIT("dict(");
            out_u64((uint64_t)n);
            OUT_LIT("){");
            m = (n > max_items) ? max_items : n;
            if (!PUSH_LIT(&st, "}")) {
                break;
            }
            if (n > m &&
                !vs_push(&st, VT_TRUNC, m == 0u ? 1u : 0u, n - m, NULL, 0u)) {
                break;
            }
            for (i = m; i > 0; --i) {
                uint32_t pair = (i - 1u) * 8u;
                uint32_t kr = 0;
                uint32_t vr = 0;
                if (!body_u32_at(body, blen, 4u + pair, &kr) ||
                    !body_u32_at(body, blen, 4u + pair + 4u, &vr)) {
                    break;
                }
                if (!push_value(&st, vr, t.aux - 1u) ||
                    !PUSH_LIT(&st, ": ") ||
                    !push_value(&st, kr, t.aux - 1u)) {
                    break;
                }
                if (i > 1u && !PUSH_LIT(&st, ", ")) {
                    break;
                }
            }
            break;
        }
        case 0x09u: {
            const unsigned char* body;
            uint32_t blen;
            uint8_t subtype;
            if (!object_record_head(im, t.ref, &subtype, &body, &blen)) {
                break;
            }
            if (t.aux == 0) {
                out_hash_ref(t.ref);
                break;
            }
            if (subtype == 0x01u) {
                ClassInfo ci;
                if (!parse_class_record(im, t.ref, &ci)) {
                    break;
                }
                OUT_LIT("class(");
                if (!PUSH_LIT(&st, ")") ||
                    !vs_push(&st, VT_STRING, ci.name_ref, 0u, NULL, 0u)) {
                    break;
                }
            } else if (subtype == 0x02u) {
                uint32_t cls_ref = 0;
                uint32_t msg_ref = 0;
                uint32_t cause_ref = 0;
                if (blen != 13u ||
                    !body_u32_at(body, blen, 1u, &cls_ref) ||
                    !body_u32_at(body, blen, 5u, &msg_ref) ||
                    !body_u32_at(body, blen, 9u, &cause_ref)) {
                    g_internal = true;
                    break;
                }
                OUT_LIT("throwable(");
                if (!PUSH_LIT(&st, ")")) {
                    break;
                }
                if (cause_ref != NULL_REF) {
                    if (!push_value(&st, cause_ref, t.aux - 1u) ||
                        !PUSH_LIT(&st, ", cause=")) {
                        break;
                    }
                }
                if (msg_ref != NULL_REF) {
                    if (!vs_push(&st, VT_STRING, msg_ref, 0u, NULL, 0u) ||
                        !PUSH_LIT(&st, ", msg=")) {
                        break;
                    }
                }
                if (!push_value(&st, cls_ref, t.aux - 1u)) {
                    break;
                }
            } else if (subtype == 0x03u) {
                uint32_t name_ref = 0;
                if (!body_u32_at(body, blen, 1u, &name_ref)) {
                    break;
                }
                OUT_LIT("module(");
                if (!PUSH_LIT(&st, ")") ||
                    !vs_push(&st, VT_STRING, name_ref, 0u, NULL, 0u)) {
                    break;
                }
            } else if (subtype == 0x04u) {
                uint32_t cls_ref = 0;
                uint32_t field_count = 0;
                uint32_t m;
                uint32_t i;
                if (blen < 9u || !body_u32_at(body, blen, 1u, &cls_ref) ||
                    !body_u32_at(body, blen, 5u, &field_count)) {
                    g_internal = true;
                    break;
                }
                if ((uint64_t)field_count * 4u > (uint64_t)(blen - 9u)) {
                    g_internal = true;
                    break;
                }
                OUT_LIT("object(");
                m = (field_count > max_items) ? max_items : field_count;
                if (!PUSH_LIT(&st, "}")) {
                    break;
                }
                if (field_count > m &&
                    !vs_push(&st, VT_TRUNC, m == 0u ? 1u : 0u,
                             field_count - m, NULL, 0u)) {
                    break;
                }
                for (i = m; i > 0; --i) {
                    uint32_t fr = 0;
                    if (!body_u32_at(body, blen,
                                     9u + (i - 1u) * 4u, &fr)) {
                        break;
                    }
                    if (!push_value(&st, fr, t.aux - 1u) ||
                        !vs_push(&st, VT_FIELD, cls_ref, i - 1u, NULL, 0u)) {
                        break;
                    }
                    if (i > 1u && !PUSH_LIT(&st, ", ")) {
                        break;
                    }
                }
                if (!PUSH_LIT(&st, "){") ||
                    !push_value(&st, cls_ref, t.aux - 1u)) {
                    break;
                }
            } else {
                g_internal = true;
            }
            break;
        }
        case 0x0Au: {
            const unsigned char* body;
            uint32_t blen;
            uint32_t name_ref = 0;
            if (!rec_body(im, t.ref, &body, &blen) || blen < 4u ||
                !body_u32_at(body, blen, 0u, &name_ref)) {
                g_internal = true;
                break;
            }
            if (t.aux == 0) {
                out_hash_ref(t.ref);
                break;
            }
            OUT_LIT("fn(");
            if (!PUSH_LIT(&st, ")") ||
                !vs_push(&st, VT_STRING, name_ref, 0u, NULL, 0u)) {
                break;
            }
            break;
        }
        case 0x0Cu: /* RN-J v2 HOST_BUILTIN */
        case 0x0Du: /* RN-J v2 HOST_CLASS */
        {
            const unsigned char* body;
            uint32_t blen;
            uint32_t name_ref = 0;
            if (!rec_body(im, t.ref, &body, &blen) || blen != 4u ||
                !body_u32_at(body, blen, 0u, &name_ref)) {
                g_internal = true;
                break;
            }
            if (tag == 0x0Cu) {
                OUT_LIT("builtin(");
            } else {
                OUT_LIT("hostclass(");
            }
            if (!PUSH_LIT(&st, ")") ||
                !vs_push(&st, VT_STRING, name_ref, 0u, NULL, 0u)) {
                break;
            }
            break;
        }
        default:
            g_internal = true;
            break;
        }
    }
    free(st.items);
}

/* ======================================================================== */
/* Shared emitters                                                           */
/* ======================================================================== */

static void emit_fn_flags(unsigned flags) {
    bool first = true;
    if ((flags & 1u) != 0) {
        OUT_LIT("variadic");
        first = false;
    }
    if ((flags & 2u) != 0) {
        if (!first) {
            OUT_LIT(",");
        }
        OUT_LIT("lines");
        first = false;
    }
    if (first) {
        OUT_LIT("-");
    }
}

static void emit_class_flags(unsigned flags) {
    bool first = true;
    if ((flags & 1u) != 0) {
        OUT_LIT("abstract");
        first = false;
    }
    if ((flags & 2u) != 0) {
        if (!first) {
            OUT_LIT(",");
        }
        OUT_LIT("interface");
        first = false;
    }
    if (first) {
        OUT_LIT("-");
    }
}

static bool emit_class_name_view(const ImageView* im, uint32_t class_ref) {
    ClassInfo ci;
    if (!parse_class_record(im, class_ref, &ci)) {
        return false;
    }
    return emit_string_ref(im, ci.name_ref);
}

static void emit_ref_list(const unsigned char* body, uint32_t blen,
                          uint32_t off, uint32_t n, bool bracketed) {
    uint32_t i;
    if (bracketed) {
        OUT_LIT("[");
    }
    for (i = 0; i < n; ++i) {
        uint32_t r = 0;
        if (!body_u32_at(body, blen, off + i * 4u, &r)) {
            return;
        }
        if (i > 0) {
            OUT_LIT(", ");
        }
        out_hash_ref(r);
    }
    if (bracketed) {
        OUT_LIT("]");
    }
}

/* `  #<idx> <name-view> base=... fields=own+inh=total methods= statics=
 *  traits= interfaces= flags=...` (info classes: line and dump class header) */
static void emit_class_summary(const ImageView* im, uint32_t idx,
                               const ClassInfo* ci) {
    uint32_t total = g_class_totals != NULL ? g_class_totals[idx] : UINT32_MAX;
    out_lit_indent(2u);
    OUT_LIT("#");
    out_u64((uint64_t)idx);
    OUT_LIT(" ");
    (void)emit_string_ref(im, ci->name_ref);
    OUT_LIT(" base=");
    if (ci->base_ref == NULL_REF) {
        OUT_LIT("none");
    } else {
        OUT_LIT("#");
        out_u64((uint64_t)ci->base_ref);
        OUT_LIT(" ");
        (void)emit_class_name_view(im, ci->base_ref);
    }
    OUT_LIT(" fields=");
    out_u64((uint64_t)ci->own_count);
    OUT_LIT("+");
    if (total == UINT32_MAX) {
        g_internal = true;
        return;
    }
    out_u64((uint64_t)(total - ci->own_count));
    OUT_LIT("=");
    out_u64((uint64_t)total);
    OUT_LIT(" methods=");
    out_u64((uint64_t)ci->method_count);
    OUT_LIT(" statics=");
    out_u64((uint64_t)ci->static_count);
    OUT_LIT(" traits=");
    out_u64((uint64_t)ci->trait_count);
    OUT_LIT(" interfaces=");
    out_u64((uint64_t)ci->iface_count);
    OUT_LIT(" flags=");
    emit_class_flags(ci->flags);
    OUT_LIT("\n");
}

/* Function attributes shared by info lines and dump headers (without the
 * `#idx`/name prefix). */
static void emit_fn_attributes(const FnInfo* f) {
    OUT_LIT(" arity=");
    out_u64((uint64_t)f->arity);
    OUT_LIT(" locals=");
    out_u64((uint64_t)f->local_count);
    OUT_LIT(" consts=");
    out_u64((uint64_t)f->const_count);
    OUT_LIT(" code=");
    out_u64((uint64_t)f->code_len);
    OUT_LIT(" ex=");
    out_u64((uint64_t)f->ex_count);
    OUT_LIT(" flags=");
    emit_fn_flags(f->flags);
}

/* ======================================================================== */
/* Opcodes (contract 7.4)                                                    */
/* ======================================================================== */

static const char* const k_opcode_names[0x51] = {
    "JO_NOP",          "JO_LOAD_NULL",     "JO_LOAD_TRUE",
    "JO_LOAD_FALSE",   "JO_LOAD_CONST",    "JO_POP",
    "JO_DUP",          "JO_LOAD_LOCAL",    "JO_STORE_LOCAL",
    "JO_JUMP",         "JO_JUMP_IF_FALSE", "JO_JUMP_IF_TRUE",
    "JO_ADD",          "JO_SUB",           "JO_MUL",
    "JO_EQ",           "JO_CMP_LT",        "JO_CMP_GT",
    "JO_NOT",          "JO_CALL",          "JO_RET",
    "JO_THROW",        "JO_END_FINALLY",   "JO_AWAIT",
    "JO_YIELD",        "JO_NEW_ARRAY",     "JO_ARRAY_PUSH",
    "JO_ARRAY_POP",    "JO_ARRAY_GET",     "JO_ARRAY_SET",
    "JO_NEW_TUPLE",    "JO_TUPLE_GET",     "JO_NEW_DICT",
    "JO_DICT_PUT",     "JO_DICT_GET",      "JO_DICT_TRY_GET",
    "JO_DICT_REMOVE",  "JO_DICT_CONTAINS", "JO_DICT_KEYS",
    "JO_DICT_VALUES",  "JO_NEW_SET",       "JO_SET_ADD",
    "JO_SET_REMOVE",   "JO_SET_CONTAINS",  "JO_SET_ITEMS",
    "JO_LEN",          "JO_SEQ_CONTAINS",  "JO_STR_CONCAT",
    "JO_VALUE_EQ",     "JO_DIV",           "JO_FLOORDIV",
    "JO_MOD",          "JO_POW",           "JO_BIT_AND",
    "JO_BIT_OR",       "JO_BIT_XOR",       "JO_BIT_INV",
    "JO_SHL",          "JO_SHR",           "JO_NEW_OBJECT",
    "JO_GET_FIELD",    "JO_SET_FIELD",     "JO_IS_KIND",
    "JO_HAS_TRAIT",    "JO_GET_STATIC",    "JO_SET_STATIC",
    "JO_LOAD_METHOD",  "JO_LOAD_SUPER",    "JO_GET_GLOBAL",
    "JO_SET_GLOBAL",   "JO_CALL_TUPLE",    "JO_CLEAR_PENDING",
    "JO_TUPLE_FROM_ARRAY", "JO_IS_TAG",    "JO_GET_PENDING",
    "JO_IS_CALLABLE",  "JO_MAKE_CLOSURE",  "JO_CALLABLE_ARITY",
    "JO_BIND_METHOD", "JO_CALL_METHOD", "JO_CALL_SUPER"};

static void emit_mnemonic(unsigned op) {
    if (op <= 0x50u) {
        out_cstr(k_opcode_names[op]);
    } else {
        char buf[12];
        int n = snprintf(buf, sizeof(buf), "JO_0x%02X", op);
        if (n > 0) {
            out_bytes(buf, (size_t)n);
        }
    }
}

static bool fn_const_ref(const ImageView* im, const FnInfo* f, uint32_t k,
                         uint32_t* out) {
    (void)im;
    return body_u32_at(f->body, f->blen, f->consts_off + k * 4u, out);
}

/* operand annotation after " ;" for the seven annotated operand classes */
static void emit_instruction_annotation(const ImageView* im, const FnInfo* f,
                                        unsigned op, uint32_t operand,
                                        const Cli* cli) {
    switch (op) {
    case 0x04u: /* JO_LOAD_CONST */
    case 0x3Bu: /* JO_NEW_OBJECT */
    case 0x3Eu: /* JO_IS_KIND */
    case 0x3Fu: /* JO_HAS_TRAIT */
    case 0x42u: /* JO_LOAD_METHOD */
    case 0x43u: /* JO_LOAD_SUPER */
    {
        uint32_t ref = 0;
        if (operand >= f->const_count) {
            g_internal = true;
            return;
        }
        if (!fn_const_ref(im, f, operand, &ref)) {
            return;
        }
        OUT_LIT(" ; ");
        out_hash_ref(ref);
        OUT_LIT(" ");
        emit_value_view(im, ref, cli->max_depth, cli->max_items);
        break;
    }
    case 0x4Fu: /* JO_CALL_METHOD */
    case 0x50u: /* JO_CALL_SUPER */
    {
        uint32_t nci = operand & 0xFFFFu;
        uint32_t ref = 0;
        OUT_LIT(" ; argc=");
        out_u64((uint64_t)(operand >> 16));
        OUT_LIT(" name=");
        if (nci >= f->const_count) {
            g_internal = true;
            return;
        }
        if (!fn_const_ref(im, f, nci, &ref)) {
            return;
        }
        out_hash_ref(ref);
        OUT_LIT(" ");
        emit_value_view(im, ref, cli->max_depth, cli->max_items);
        break;
    }
    case 0x07u: /* JO_LOAD_LOCAL */
    case 0x08u: /* JO_STORE_LOCAL */
        OUT_LIT(" ; ");
        if (operand < f->arity) {
            OUT_LIT("arg");
        } else {
            OUT_LIT("local");
        }
        out_u64((uint64_t)operand);
        break;
    case 0x09u: /* JO_JUMP */
    case 0x0Au: /* JO_JUMP_IF_FALSE */
    case 0x0Bu: /* JO_JUMP_IF_TRUE */
        OUT_LIT(" ; -> ");
        out_u64((uint64_t)operand);
        break;
    case 0x13u: /* JO_CALL */
        OUT_LIT(" ; argc=");
        out_u64((uint64_t)operand);
        break;
    case 0x1Eu: /* JO_NEW_TUPLE */
        OUT_LIT(" ; n=");
        out_u64((uint64_t)operand);
        break;
    case 0x46u: /* JO_CALL_TUPLE */
        OUT_LIT(" ; argc=");
        out_u64((uint64_t)operand);
        OUT_LIT(" +tail");
        break;
    case 0x3Cu: /* JO_GET_FIELD */
    case 0x3Du: /* JO_SET_FIELD */
        OUT_LIT(" ; field[");
        out_u64((uint64_t)operand);
        OUT_LIT("]");
        break;
    case 0x40u: /* JO_GET_STATIC */
    case 0x41u: /* JO_SET_STATIC */
        OUT_LIT(" ; static[");
        out_u64((uint64_t)operand);
        OUT_LIT("]");
        break;
    case 0x44u: /* JO_GET_GLOBAL */
    case 0x45u: /* JO_SET_GLOBAL */
        OUT_LIT(" ; global[");
        out_u64((uint64_t)operand);
        OUT_LIT("]");
        break;
    case 0x49u: /* JO_IS_TAG */
        OUT_LIT(" ; tag=");
        if (operand == 0u) {
            OUT_LIT("Array");
        } else if (operand == 1u) {
            OUT_LIT("Tuple");
        } else if (operand == 2u) {
            OUT_LIT("Dictionary");
        } else if (operand == 3u) {
            OUT_LIT("int");
        } else if (operand == 4u) {
            OUT_LIT("float");
        } else if (operand == 5u) {
            OUT_LIT("bool");
        } else if (operand == 6u) {
            OUT_LIT("String");
        } else {
            OUT_LIT("?");
            out_u64((uint64_t)operand);
        }
        break;
    default:
        break;
    }
}

/* ======================================================================== */
/* Pool record lines (contract 7.2)                                          */
/* ======================================================================== */

static void emit_record_line(const ImageView* im, uint32_t idx, const Cli* cli) {
    uint32_t off = im->starts[idx];
    const unsigned char* body;
    uint32_t blen;
    uint8_t tag = im->data[off];
    uint32_t blen_local;
    uint32_t body_off = off + 5u;

    (void)cli; /* value views use g_string_limit (set from cli by emit_dump) */
    body = im->data + body_off;
    blen = blen_local = rd_u32(im->data + off + 1u);

    out_lit_indent(2u);
    OUT_LIT("#");
    out_u64((uint64_t)idx);
    OUT_LIT(" ");

    switch (tag) {
    case 0x00u:
        OUT_LIT("null");
        break;
    case 0x01u:
        if (blen != 1u || body[0] > 1u) {
            g_internal = true;
            return;
        }
        OUT_LIT("bool ");
        out_lit_bool(body[0] != 0);
        break;
    case 0x02u:
        if (blen != 8u) {
            g_internal = true;
            return;
        }
        OUT_LIT("float 0x");
        {
            char buf[24];
            int n = snprintf(buf, sizeof(buf), "%016llx",
                             (unsigned long long)rd_u64(body));
            if (n > 0) {
                out_bytes(buf, (size_t)n);
            }
        }
        break;
    case 0x03u: {
        OUT_LIT("bigint ");
        (void)emit_bigint_ref(im, idx);
        break;
    }
    case 0x04u: {
        OUT_LIT("string ");
        (void)emit_string_ref(im, idx);
        break;
    }
    case 0x05u:
    case 0x06u: {
        uint32_t n;
        if (blen < 4u) {
            g_internal = true;
            return;
        }
        n = rd_u32(body);
        if ((uint64_t)n * 4u > (uint64_t)(blen - 4u)) {
            g_internal = true;
            return;
        }
        out_cstr(tag == 0x05u ? "array len=" : "tuple len=");
        out_u64((uint64_t)n);
        OUT_LIT(" refs=[");
        emit_ref_list(body, blen, 4u, n, false);
        OUT_LIT("]");
        break;
    }
    case 0x07u: {
        uint32_t n;
        uint32_t i;
        if (blen < 4u) {
            g_internal = true;
            return;
        }
        n = rd_u32(body);
        if ((uint64_t)n * 8u > (uint64_t)(blen - 4u)) {
            g_internal = true;
            return;
        }
        OUT_LIT("dict entries=");
        out_u64((uint64_t)n);
        OUT_LIT(" refs=[");
        for (i = 0; i < n; ++i) {
            uint32_t kr = 0;
            uint32_t vr = 0;
            if (!body_u32_at(body, blen, 4u + i * 8u, &kr) ||
                !body_u32_at(body, blen, 4u + i * 8u + 4u, &vr)) {
                return;
            }
            if (i > 0) {
                OUT_LIT(", ");
            }
            out_hash_ref(kr);
            OUT_LIT("=");
            out_hash_ref(vr);
        }
        OUT_LIT("]");
        break;
    }
    case 0x08u: {
        uint32_t n;
        if (blen < 4u) {
            g_internal = true;
            return;
        }
        n = rd_u32(body);
        if ((uint64_t)n * 4u > (uint64_t)(blen - 4u)) {
            g_internal = true;
            return;
        }
        OUT_LIT("set keys=");
        out_u64((uint64_t)n);
        OUT_LIT(" refs=[");
        emit_ref_list(body, blen, 4u, n, false);
        OUT_LIT("]");
        break;
    }
    case 0x09u: {
        uint8_t subtype;
        if (blen < 1u) {
            g_internal = true;
            return;
        }
        subtype = body[0];
        if (subtype == 0x01u) {
            ClassInfo ci;
            if (!parse_class_record(im, idx, &ci)) {
                return;
            }
            OUT_LIT("class name=");
            (void)emit_string_ref(im, ci.name_ref);
            OUT_LIT(" base=");
            if (ci.base_ref == NULL_REF) {
                OUT_LIT("none");
            } else {
                OUT_LIT("#");
                out_u64((uint64_t)ci.base_ref);
            }
            OUT_LIT(" fields=");
            out_u64((uint64_t)ci.own_count);
            OUT_LIT(" flags=");
            emit_class_flags(ci.flags);
            OUT_LIT(" traits=");
            out_u64((uint64_t)ci.trait_count);
            OUT_LIT(" interfaces=");
            out_u64((uint64_t)ci.iface_count);
            OUT_LIT(" methods=");
            out_u64((uint64_t)ci.method_count);
            OUT_LIT(" statics=");
            out_u64((uint64_t)ci.static_count);
        } else if (subtype == 0x02u) {
            uint32_t cls_ref;
            uint32_t msg_ref;
            uint32_t cause_ref;
            if (blen != 13u) {
                g_internal = true;
                return;
            }
            cls_ref = rd_u32(body + 1u);
            msg_ref = rd_u32(body + 5u);
            cause_ref = rd_u32(body + 9u);
            OUT_LIT("throwable cls=#");
            out_u64((uint64_t)cls_ref);
            OUT_LIT(" msg=");
            if (msg_ref == NULL_REF) {
                OUT_LIT("none");
            } else {
                OUT_LIT("#");
                out_u64((uint64_t)msg_ref);
            }
            OUT_LIT(" cause=");
            if (cause_ref == NULL_REF) {
                OUT_LIT("none");
            } else {
                OUT_LIT("#");
                out_u64((uint64_t)cause_ref);
            }
        } else if (subtype == 0x03u) {
            ModuleInfo mi;
            if (!parse_module_record(im, idx, &mi)) {
                return;
            }
            OUT_LIT("module name=");
            (void)emit_string_ref(im, mi.name_ref);
            OUT_LIT(" fns=");
            out_u64((uint64_t)mi.function_count);
            OUT_LIT(" globals=");
            out_u64((uint64_t)mi.global_count);
            OUT_LIT(" [root]");
        } else if (subtype == 0x04u) {
            uint32_t cls_ref;
            uint32_t field_count;
            if (blen < 9u) {
                g_internal = true;
                return;
            }
            cls_ref = rd_u32(body + 1u);
            field_count = rd_u32(body + 5u);
            if ((uint64_t)field_count * 4u > (uint64_t)(blen - 9u)) {
                g_internal = true;
                return;
            }
            OUT_LIT("object cls=#");
            out_u64((uint64_t)cls_ref);
            OUT_LIT(" fields=");
            out_u64((uint64_t)field_count);
            OUT_LIT(" refs=[");
            emit_ref_list(body, blen, 9u, field_count, false);
            OUT_LIT("]");
        } else {
            g_internal = true;
            return;
        }
        break;
    }
    case 0x0Au: {
        FnInfo f;
        if (!parse_fn_record(im, idx, &f)) {
            return;
        }
        OUT_LIT("fn name=");
        (void)emit_string_ref(im, f.name_ref);
        emit_fn_attributes(&f);
        break;
    }
    case 0x0Cu:
    case 0x0Du: {
        uint32_t name_ref;
        if (blen != 4u) {
            g_internal = true;
            return;
        }
        name_ref = rd_u32(body);
        if (tag == 0x0Cu) {
            OUT_LIT("builtin ");
        } else {
            OUT_LIT("hostclass ");
        }
        (void)emit_string_ref(im, name_ref);
        break;
    }
    default:
        g_internal = true;
        return;
    }
    OUT_LIT("\n");
}

/* ======================================================================== */
/* info (contract 6)                                                         */
/* ======================================================================== */

static void emit_img_header_common(const ImageView* im, const char* path) {
    OUT_LIT("image: ");
    out_cstr(path);
    OUT_LIT("\n");
    OUT_LIT("size: ");
    out_u64((uint64_t)im->len);
    OUT_LIT(" bytes\n");
}

static void emit_info(const ImageView* im, const Cli* cli) {
    ModuleInfo mi;
    uint32_t i;
    uint32_t k;

    g_string_limit = 64u;

    emit_img_header_common(im, cli->module_path);
    OUT_LIT("format: JADEERBC v");
    out_u64((uint64_t)im->version);
    OUT_LIT("\n");
    OUT_LIT("flags: ");
    if (im->has_checksum) {
        OUT_LIT("checksum");
    } else {
        OUT_LIT("-");
    }
    OUT_LIT("\n");
    OUT_LIT("checksum: ");
    if (im->has_checksum) {
        OUT_LIT("present");
    } else {
        OUT_LIT("absent");
    }
    OUT_LIT("\n");
    OUT_LIT("pool: ");
    out_u64((uint64_t)im->pool_count);
    OUT_LIT(" records\n");

    if (!parse_module_record(im, im->root_index, &mi)) {
        return;
    }
    OUT_LIT("root: #");
    out_u64((uint64_t)im->root_index);
    OUT_LIT(" module ");
    (void)emit_string_ref(im, mi.name_ref);
    OUT_LIT("\n");
    OUT_LIT("module: ");
    (void)emit_string_ref(im, mi.name_ref);
    OUT_LIT(" functions=");
    out_u64((uint64_t)mi.function_count);
    OUT_LIT(" globals=");
    out_u64((uint64_t)mi.global_count);
    OUT_LIT("\n");

    {
        uint64_t c_null = 0, c_bool = 0, c_float = 0, c_bigint = 0;
        uint64_t c_string = 0, c_array = 0, c_tuple = 0, c_dict = 0;
        uint64_t c_set = 0, c_class = 0, c_throw = 0, c_object = 0;
        uint64_t c_fn = 0;
        uint64_t c_builtin = 0, c_hostclass = 0;
        for (i = 0; i < im->pool_count; ++i) {
            uint32_t off = im->starts[i];
            uint8_t tag = im->data[off];
            switch (tag) {
            case 0x00u: c_null += 1; break;
            case 0x01u: c_bool += 1; break;
            case 0x02u: c_float += 1; break;
            case 0x03u: c_bigint += 1; break;
            case 0x04u: c_string += 1; break;
            case 0x05u: c_array += 1; break;
            case 0x06u: c_tuple += 1; break;
            case 0x07u: c_dict += 1; break;
            case 0x08u: c_set += 1; break;
            case 0x0Au: c_fn += 1; break;
            case 0x0Cu: c_builtin += 1; break;
            case 0x0Du: c_hostclass += 1; break;
            case 0x09u: {
                const unsigned char* body;
                uint32_t blen;
                uint8_t subtype;
                if (!object_record_head(im, i, &subtype, &body, &blen)) {
                    return;
                }
                if (subtype == 0x01u) {
                    c_class += 1;
                } else if (subtype == 0x02u) {
                    c_throw += 1;
                } else if (subtype == 0x04u) {
                    c_object += 1;
                } else if (subtype != 0x03u) {
                    g_internal = true;
                    return;
                }
                break;
            }
            default:
                g_internal = true;
                return;
            }
        }
        OUT_LIT("counts: null="); out_u64(c_null);
        OUT_LIT(" bool="); out_u64(c_bool);
        OUT_LIT(" float="); out_u64(c_float);
        OUT_LIT(" bigint="); out_u64(c_bigint);
        OUT_LIT(" string="); out_u64(c_string);
        OUT_LIT(" array="); out_u64(c_array);
        OUT_LIT(" tuple="); out_u64(c_tuple);
        OUT_LIT(" dict="); out_u64(c_dict);
        OUT_LIT(" set="); out_u64(c_set);
        OUT_LIT(" class="); out_u64(c_class);
        OUT_LIT(" throwable="); out_u64(c_throw);
        OUT_LIT(" object="); out_u64(c_object);
        OUT_LIT(" fn="); out_u64(c_fn);
        if (im->version == 3u) {
            OUT_LIT(" builtin="); out_u64(c_builtin);
            OUT_LIT(" hostclass="); out_u64(c_hostclass);
        }
        OUT_LIT("\n");
    }

    OUT_LIT("functions:\n");
    for (k = 0; k < mi.function_count; ++k) {
        uint32_t ref = 0;
        FnInfo f;
        if (!body_u32_at(mi.body, mi.blen, mi.fns_off + k * 4u, &ref)) {
            return;
        }
        if (!parse_fn_record(im, ref, &f)) {
            return;
        }
        out_lit_indent(2u);
        OUT_LIT("#");
        out_u64((uint64_t)ref);
        OUT_LIT(" ");
        (void)emit_string_ref(im, f.name_ref);
        emit_fn_attributes(&f);
        if (f.super_ref != NULL_REF) {
            OUT_LIT(" super=#");
            out_u64((uint64_t)f.super_ref);
            OUT_LIT(" ");
            (void)emit_class_name_view(im, f.super_ref);
        }
        OUT_LIT("\n");
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }

    OUT_LIT("classes:\n");
    for (i = 0; i < im->pool_count; ++i) {
        uint32_t off = im->starts[i];
        if (im->data[off] == 0x09u) {
            const unsigned char* body;
            uint32_t blen;
            uint8_t subtype;
            if (!object_record_head(im, i, &subtype, &body, &blen)) {
                return;
            }
            if (subtype == 0x01u) {
                ClassInfo ci;
                if (!parse_class_record(im, i, &ci)) {
                    return;
                }
                emit_class_summary(im, i, &ci);
                if (g_internal || g_oom || g_out_failed) {
                    return;
                }
            }
        }
    }

    OUT_LIT("globals:\n");
    for (k = 0; k < mi.global_count; ++k) {
        uint32_t name_ref = 0;
        if (!body_u32_at(mi.body, mi.blen, mi.globals_off + k * 4u,
                         &name_ref)) {
            return;
        }
        out_lit_indent(2u);
        OUT_LIT("[");
        out_u64((uint64_t)k);
        OUT_LIT("] ");
        (void)emit_string_ref(im, name_ref);
        OUT_LIT("\n");
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }
}

/* ======================================================================== */
/* dump (contract 7)                                                         */
/* ======================================================================== */

static void emit_rle_lines(const ImageView* im, const FnInfo* f) {
    uint32_t i;
    uint32_t run_start = 0;
    uint32_t prev = 0;

    (void)im; /* line data is read through the bounded body helpers */
    if (f->code_len == 0) {
        /* A present-but-empty line table: RLE string is empty. */
        return;
    }
    if (!body_u32_at(f->body, f->blen, f->line_off, &prev)) {
        return;
    }
    for (i = 1; i < f->code_len; ++i) {
        uint32_t cur = 0;
        if (!body_u32_at(f->body, f->blen, f->line_off + i * 4u, &cur)) {
            return;
        }
        if (cur != prev) {
            out_u64((uint64_t)run_start);
            OUT_LIT("..");
            out_u64((uint64_t)(i - 1u));
            OUT_LIT("=");
            out_u64((uint64_t)prev);
            OUT_LIT(" ");
            run_start = i;
            prev = cur;
        }
    }
    out_u64((uint64_t)run_start);
    OUT_LIT("..");
    out_u64((uint64_t)(f->code_len - 1u));
    OUT_LIT("=");
    out_u64((uint64_t)prev);
}

static void emit_fn_details(const ImageView* im, const Cli* cli,
                            const FnInfo* f) {
    uint32_t k;
    uint32_t ip;

    OUT_LIT("    consts:\n");
    for (k = 0; k < f->const_count; ++k) {
        uint32_t ref = 0;
        if (!fn_const_ref(im, f, k, &ref)) {
            return;
        }
        out_lit_indent(6u);
        OUT_LIT("const[");
        out_u64((uint64_t)k);
        OUT_LIT("] -> #");
        out_u64((uint64_t)ref);
        OUT_LIT(" ");
        emit_value_view(im, ref, cli->max_depth, cli->max_items);
        OUT_LIT("\n");
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }

    OUT_LIT("    code:\n");
    for (ip = 0; ip < f->code_len; ++ip) {
        uint32_t unit = 0;
        unsigned op;
        uint32_t operand;
        if (!body_u32_at(f->body, f->blen, f->code_off + ip * 4u, &unit)) {
            return;
        }
        op = (unsigned)(unit >> 24);
        operand = unit & 0x00FFFFFFu;
        out_lit_indent(6u);
        out_u64((uint64_t)ip);
        OUT_LIT(": ");
        emit_mnemonic(op);
        OUT_LIT(" ");
        out_u64((uint64_t)operand);
        emit_instruction_annotation(im, f, op, operand, cli);
        OUT_LIT("\n");
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }

    if ((f->flags & 2u) == 0) {
        OUT_LIT("    lines: none\n");
    } else if (f->code_len == 0) {
        /* Errata-J2.4: a present-but-empty line table is the bare label,
         * distinct from `none`; no trailing whitespace. */
        OUT_LIT("    lines:\n");
    } else {
        OUT_LIT("    lines: ");
        emit_rle_lines(im, f);
        OUT_LIT("\n");
        if (g_internal) {
            return;
        }
    }

    if (f->ex_count == 0) {
        OUT_LIT("    ex: none\n");
    } else {
        OUT_LIT("    ex: ");
        out_u64((uint64_t)f->ex_count);
        OUT_LIT("\n");
        for (k = 0; k < f->ex_count; ++k) {
            uint32_t base = f->ex_off + k * 20u;
            uint32_t start = 0;
            uint32_t end = 0;
            uint32_t handler = 0;
            uint32_t kind = 0;
            uint32_t cls_const = 0;
            if (!body_u32_at(f->body, f->blen, base, &start) ||
                !body_u32_at(f->body, f->blen, base + 4u, &end) ||
                !body_u32_at(f->body, f->blen, base + 8u, &handler) ||
                !body_u32_at(f->body, f->blen, base + 12u, &kind) ||
                !body_u32_at(f->body, f->blen, base + 16u, &cls_const)) {
                return;
            }
            out_lit_indent(6u);
            OUT_LIT("[");
            out_u64((uint64_t)k);
            OUT_LIT("] start=");
            out_u64((uint64_t)start);
            OUT_LIT(" end=");
            out_u64((uint64_t)end);
            OUT_LIT(" handler=");
            out_u64((uint64_t)handler);
            OUT_LIT(" kind=");
            if (kind == (uint32_t)JVX_EXCEPT) {
                OUT_LIT("except");
            } else if (kind == (uint32_t)JVX_FINALLY) {
                OUT_LIT("finally");
            } else {
                g_internal = true;
                return;
            }
            OUT_LIT(" cls=");
            if (kind == (uint32_t)JVX_EXCEPT) {
                uint32_t cref = 0;
                uint8_t ctag = 0;
                if (cls_const >= f->const_count) {
                    g_internal = true;
                    return;
                }
                if (!fn_const_ref(im, f, cls_const, &cref)) {
                    return;
                }
                if (!rec_tag(im, cref, &ctag)) {
                    return;
                }
                if (ctag == 0x00u) {
                    OUT_LIT("none");
                } else if (ctag == 0x09u) {
                    OUT_LIT("#");
                    out_u64((uint64_t)cref);
                    OUT_LIT(" ");
                    (void)emit_class_name_view(im, cref);
                } else if (ctag == 0x0Du) {
                    /* RN-J v2: HOST_CLASS exception class constant. */
                    const unsigned char* hbody;
                    uint32_t hblen = 0;
                    uint32_t hname_ref = 0;
                    if (!rec_body(im, cref, &hbody, &hblen) || hblen != 4u ||
                        !body_u32_at(hbody, hblen, 0u, &hname_ref)) {
                        g_internal = true;
                        return;
                    }
                    OUT_LIT("#");
                    out_u64((uint64_t)cref);
                    OUT_LIT(" ");
                    (void)emit_string_ref(im, hname_ref);
                } else {
                    g_internal = true;
                    return;
                }
            } else {
                OUT_LIT("none");
            }
            OUT_LIT("\n");
            if (g_internal || g_oom || g_out_failed) {
                return;
            }
        }
    }
}

static void emit_class_details(const ImageView* im, uint32_t idx,
                               const ClassInfo* ci) {
    uint32_t i;

    /* fields: own field names */
    OUT_LIT("    fields:");
    for (i = 0; i < ci->own_count; ++i) {
        uint32_t nref = 0;
        if (!body_u32_at(ci->body, ci->blen, ci->fields_off + i * 4u,
                         &nref)) {
            return;
        }
        out_cstr(i == 0 ? " " : ", ");
        (void)emit_string_ref(im, nref);
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }
    OUT_LIT("\n");

    /* methods: one "methods: <name> -> #<fn> <fn-name>" line per table row */
    if (ci->method_count == 0) {
        OUT_LIT("    methods:\n");
    } else {
        for (i = 0; i < ci->method_count; ++i) {
            uint32_t nref = 0;
            uint32_t fref = 0;
            uint32_t fn_name_ref = 0;
            uint8_t ftag = 0;
            if (!body_u32_at(ci->body, ci->blen,
                             ci->methods_off + i * 8u, &nref) ||
                !body_u32_at(ci->body, ci->blen,
                             ci->methods_off + i * 8u + 4u, &fref) ||
                !rec_tag(im, fref, &ftag)) {
                return;
            }
            if (ftag == 0x0Au) {
                FnInfo f;
                if (!parse_fn_record(im, fref, &f)) {
                    return;
                }
                fn_name_ref = f.name_ref;
            } else if (ftag == 0x0Cu) {
                /* RN-J v2: HOST_BUILTIN fn ref renders with the same
                 * `methods: "name" -> #<fnr> <fn-name-view>` grammar. */
                const unsigned char* hbody;
                uint32_t hblen;
                if (!rec_body(im, fref, &hbody, &hblen) || hblen != 4u ||
                    !body_u32_at(hbody, hblen, 0u, &fn_name_ref)) {
                    return;
                }
            } else {
                g_internal = true;
                return;
            }
            OUT_LIT("    methods: ");
            (void)emit_string_ref(im, nref);
            OUT_LIT(" -> #");
            out_u64((uint64_t)fref);
            OUT_LIT(" ");
            (void)emit_string_ref(im, fn_name_ref);
            OUT_LIT("\n");
            if (g_internal || g_oom || g_out_failed) {
                return;
            }
        }
    }

    /* statics: single comma-separated list of static names */
    OUT_LIT("    statics:");
    for (i = 0; i < ci->static_count; ++i) {
        uint32_t nref = 0;
        if (!body_u32_at(ci->body, ci->blen,
                         ci->statics_off + i * 4u, &nref)) {
            return;
        }
        out_cstr(i == 0 ? " " : ", ");
        (void)emit_string_ref(im, nref);
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }
    OUT_LIT("\n");

    /* traits: single comma-separated list of trait names */
    OUT_LIT("    traits:");
    for (i = 0; i < ci->trait_count; ++i) {
        uint32_t nref = 0;
        if (!body_u32_at(ci->body, ci->blen,
                         ci->traits_off + i * 4u, &nref)) {
            return;
        }
        out_cstr(i == 0 ? " " : ", ");
        (void)emit_string_ref(im, nref);
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }
    OUT_LIT("\n");

    /* interfaces: #<ref> <class name view> list */
    OUT_LIT("    interfaces:");
    for (i = 0; i < ci->iface_count; ++i) {
        uint32_t iref = 0;
        if (!body_u32_at(ci->body, ci->blen,
                         ci->ifaces_off + i * 4u, &iref)) {
            return;
        }
        out_cstr(i == 0 ? " #" : ", #");
        out_u64((uint64_t)iref);
        OUT_LIT(" ");
        (void)emit_class_name_view(im, iref);
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }
    OUT_LIT("\n");
    (void)idx;
}

static void emit_dump(const ImageView* im, const Cli* cli) {
    ModuleInfo mi;
    uint32_t i;
    uint32_t k;
    uint32_t class_count = 0;

    g_string_limit = cli->max_string;

    emit_img_header_common(im, cli->module_path);
    if (!parse_module_record(im, im->root_index, &mi)) {
        return;
    }
    OUT_LIT("module: ");
    (void)emit_string_ref(im, mi.name_ref);
    OUT_LIT("\n");
    OUT_LIT("pool: ");
    out_u64((uint64_t)im->pool_count);
    OUT_LIT(" records\n");

    for (i = 0; i < im->pool_count; ++i) {
        emit_record_line(im, i, cli);
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }

    for (i = 0; i < im->pool_count; ++i) {
        uint32_t off = im->starts[i];
        if (im->data[off] == 0x09u) {
            const unsigned char* body;
            uint32_t blen;
            uint8_t subtype;
            if (!object_record_head(im, i, &subtype, &body, &blen)) {
                return;
            }
            if (subtype == 0x01u) {
                class_count += 1;
            }
        }
    }

    OUT_LIT("functions: ");
    out_u64((uint64_t)mi.function_count);
    OUT_LIT("\n");
    for (k = 0; k < mi.function_count; ++k) {
        uint32_t ref = 0;
        FnInfo f;
        if (!body_u32_at(mi.body, mi.blen, mi.fns_off + k * 4u, &ref)) {
            return;
        }
        if (!parse_fn_record(im, ref, &f)) {
            return;
        }
        out_lit_indent(2u);
        OUT_LIT("fn #");
        out_u64((uint64_t)ref);
        OUT_LIT(" ");
        (void)emit_string_ref(im, f.name_ref);
        emit_fn_attributes(&f);
        if (f.super_ref != NULL_REF) {
            OUT_LIT(" super=#");
            out_u64((uint64_t)f.super_ref);
            OUT_LIT(" ");
            (void)emit_class_name_view(im, f.super_ref);
        }
        OUT_LIT("\n");
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
        emit_fn_details(im, cli, &f);
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }

    OUT_LIT("classes: ");
    out_u64((uint64_t)class_count);
    OUT_LIT("\n");
    for (i = 0; i < im->pool_count; ++i) {
        uint32_t off = im->starts[i];
        if (im->data[off] == 0x09u) {
            const unsigned char* body;
            uint32_t blen;
            uint8_t subtype;
            if (!object_record_head(im, i, &subtype, &body, &blen)) {
                return;
            }
            if (subtype == 0x01u) {
                ClassInfo ci;
                if (!parse_class_record(im, i, &ci)) {
                    return;
                }
                emit_class_summary(im, i, &ci);
                if (g_internal || g_oom || g_out_failed) {
                    return;
                }
                emit_class_details(im, i, &ci);
                if (g_internal || g_oom || g_out_failed) {
                    return;
                }
            }
        }
    }

    OUT_LIT("globals: ");
    out_u64((uint64_t)mi.global_count);
    OUT_LIT("\n");
    for (k = 0; k < mi.global_count; ++k) {
        uint32_t name_ref = 0;
        if (!body_u32_at(mi.body, mi.blen, mi.globals_off + k * 4u,
                         &name_ref)) {
            return;
        }
        out_lit_indent(2u);
        OUT_LIT("[");
        out_u64((uint64_t)k);
        OUT_LIT("] ");
        (void)emit_string_ref(im, name_ref);
        OUT_LIT("\n");
        if (g_internal || g_oom || g_out_failed) {
            return;
        }
    }
}

/* ======================================================================== */
/* Execution: read -> gate (authoritative load) -> output                    */
/* ======================================================================== */

static void diag_cannot_read(const char* path, const char* reason) {
    ERR_LIT("jadeer-jbc: cannot read '");
    err_cstr(path);
    ERR_LIT("': ");
    err_cstr(reason);
    ERR_LIT("\n");
}

static void diag_version(const char* path) {
    ERR_LIT("jadeer-jbc: unsupported .jbc version '");
    err_cstr(path);
    ERR_LIT("'\n");
}

static void diag_version_number(const char* path, uint32_t version) {
    char buf[24];
    int n = snprintf(buf, sizeof(buf), "%lu", (unsigned long)version);
    ERR_LIT("jadeer-jbc: ");
    err_cstr(path);
    ERR_LIT(": unsupported .jbc version ");
    if (n > 0) err_cstr(buf);
    ERR_LIT(" (this tool reads .jbc v3 only)\n");
}

static void diag_invalid_image(const char* path) {
    ERR_LIT("jadeer-jbc: invalid bytecode image '");
    err_cstr(path);
    ERR_LIT("'\n");
}

static void diag_missing_builtin(const char* path) {
    ERR_LIT("jadeer-jbc: missing builtin '");
    err_cstr(path);
    ERR_LIT("'\n");
}

static void diag_missing_extension(const char* path, const char* name,
                                   const char* detail) {
    ERR_LIT("jadeer-jbc: missing extension");
    if (name != NULL && name[0] != '\0') {
        ERR_LIT(" '");
        err_cstr(name);
        ERR_LIT("'");
    }
    ERR_LIT(" in '");
    err_cstr(path);
    ERR_LIT("'");
    if (detail != NULL && detail[0] != '\0') {
        ERR_LIT(" (");
        err_cstr(detail);
        ERR_LIT(")");
    }
    ERR_LIT("\n");
}

static int execute_cli(const Cli* cli) {
    unsigned char* bytes = NULL;
    size_t len = 0;
    char ext_name[192];
    char ext_detail[512];
    ReadStatus rs = read_image_file(cli->module_path, &bytes, &len);
    JState* s;
    JValue module;
    JResult lr;

    if (rs != READ_OK) {
        switch (rs) {
        case READ_INVALID_PATH:
            diag_cannot_read(cli->module_path, "invalid path");
            return 3;
        case READ_NOT_FOUND:
            diag_cannot_read(cli->module_path, "file not found");
            return 3;
        case READ_IO:
            diag_cannot_read(cli->module_path, "i/o error");
            return 3;
        case READ_TOO_LARGE:
            diag_cannot_read(cli->module_path, "file too large");
            return 3;
        case READ_OOM:
        default:
            ERR_LIT("jadeer-jbc: out of memory\n");
            return 5;
        }
    }

    /* Authoritative gate: j_bc_load validates the very same bytes and never
     * executes anything.  The loaded graph is dropped immediately. */
    s = j_rt_new();
    if (s == NULL) {
        free(bytes);
        ERR_LIT("jadeer-jbc: out of memory\n");
        return 5;
    }
    /* RN-J 9.1: the gate injects the core registry exactly once, after
     * j_rt_new and before j_bc_load, so v2 images bind their HOST records. */
    j_host_builtins_set(s, J_HOST_SET_CORE);
    ext_name[0] = '\0';
    ext_detail[0] = '\0';
    module = j_value_null();
    lr = j_bc_load(s, (const char*)bytes, len, &module);
    if (lr == JR_ERR_MISSING_EXTENSION) {
        const char* n = j_ext_missing_name(s);
        const char* d = j_ext_missing_detail(s);
        if (n != NULL) snprintf(ext_name, sizeof(ext_name), "%s", n);
        if (d != NULL) snprintf(ext_detail, sizeof(ext_detail), "%s", d);
    }
    j_rt_free(s);

    if (lr != JR_OK) {
        if (lr == JR_ERR_BAD_VERSION) {
            if (len >= 12u &&
                memcmp(bytes, "JADEERBC", 8) == 0) {
                uint32_t badver = rd_u32(bytes + 8u);
                if (badver != 3u) {
                    free(bytes);
                    diag_version_number(cli->module_path, badver);
                    return 3;
                }
            }
            free(bytes);
            diag_version(cli->module_path);
            return 3;
        }
        free(bytes);
        if (lr == JR_ERR_MISSING_BUILTIN) {
            diag_missing_builtin(cli->module_path);
            return 3;
        }
        if (lr == JR_ERR_MISSING_EXTENSION) {
            diag_missing_extension(cli->module_path, ext_name, ext_detail);
            return 3;
        }
        diag_invalid_image(cli->module_path);
        return 4;
    }

    if (cli->subcommand == SUB_VALIDATE) {
        OUT_LIT("valid ");
        out_cstr(cli->module_path);
        OUT_LIT("\n");
        free(bytes);
        return 0;
    }

    /* info / dump: structural view from the tool's own read-only parser over
     * the same gate-approved bytes. */
    {
        ImageView im;
        memset(&im, 0, sizeof(im));
        im.data = bytes;
        im.len = len;
        im.version = rd_u32(bytes + 8u);
        im.flags = rd_u32(bytes + 12u);
        im.pool_count = rd_u32(bytes + 16u);
        im.root_index = rd_u32(bytes + 20u);

        if (image_build(&im) && compute_class_totals(&im)) {
            if (cli->subcommand == SUB_INFO) {
                emit_info(&im, cli);
            } else {
                emit_dump(&im, cli);
            }
        }
        free(g_class_totals);
        g_class_totals = NULL;
        free(im.starts);
        im.starts = NULL;
    }
    free(bytes);
    return 0;
}

/* ======================================================================== */
/* Final flushing / exit classification                                      */
/* ======================================================================== */

/* Every exit path funnels through here: flush stdout exactly once, then
 * stderr exactly once; a stdout flush failure turns into `output error`. */
static int tool_finish(int exit_code) {
    int out_bad = g_out_failed ? 1 : 0;
    if (fflush(stdout) != 0) {
        out_bad = 1;
    }
    if (out_bad) {
        ERR_LIT("jadeer-jbc: output error\n");
        exit_code = 5;
    } else if (g_oom) {
        ERR_LIT("jadeer-jbc: out of memory\n");
        exit_code = 5;
    } else if (g_internal) {
        ERR_LIT("jadeer-jbc: internal error\n");
        exit_code = 5;
    }
    (void)fflush(stderr);
    return exit_code;
}

static int tool_main(int argc, char** argv) {
    Cli cli;
    ParseResult pr = parse_cli(argc, argv, &cli);

    if (pr == PARSE_HELP) {
        out_bytes(k_help_text, sizeof(k_help_text) - 1u);
        return tool_finish(0);
    }
    if (pr == PARSE_VERSION) {
        out_bytes(k_version_text, sizeof(k_version_text) - 1u);
        return tool_finish(0);
    }
    if (pr == PARSE_ERROR) {
        return tool_finish(2);
    }
    return tool_finish(execute_cli(&cli));
}

/* ======================================================================== */
/* Platform entry                                                            */
/* ======================================================================== */

#if defined(_WIN32)

static char* wide_to_utf8(const wchar_t* wide) {
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    char* buffer;
    if (needed <= 0) {
        return NULL;
    }
    buffer = (char*)malloc((size_t)needed);
    if (buffer == NULL) {
        return NULL;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, buffer, needed, NULL, NULL) !=
        needed) {
        free(buffer);
        return NULL;
    }
    return buffer;
}

int wmain(int argc, wchar_t** argv) {
    char** utf8_argv;
    int i;
    int exit_code;

    (void)_setmode(_fileno(stdout), _O_BINARY);
    (void)_setmode(_fileno(stderr), _O_BINARY);

    if (argc < 0) {
        return 2;
    }
    utf8_argv = (char**)calloc((size_t)argc + 1u, sizeof(char*));
    if (utf8_argv == NULL) {
        ERR_LIT("jadeer-jbc: out of memory\n");
        (void)fflush(stderr);
        return 5;
    }
    for (i = 0; i < argc; ++i) {
        utf8_argv[i] = wide_to_utf8(argv[i]);
        if (utf8_argv[i] == NULL) {
            int j;
            for (j = 0; j < i; ++j) {
                free(utf8_argv[j]);
            }
            free(utf8_argv);
            ERR_LIT("jadeer-jbc: out of memory\n");
            (void)fflush(stderr);
            return 5;
        }
    }

    exit_code = tool_main(argc, utf8_argv);

    for (i = 0; i < argc; ++i) {
        free(utf8_argv[i]);
    }
    free(utf8_argv);
    return exit_code;
}

#else

int main(int argc, char** argv) {
    return tool_main(argc, argv);
}

#endif
