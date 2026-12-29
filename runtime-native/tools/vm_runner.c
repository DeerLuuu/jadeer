/* jadeer-vm - native runner for Jadeer .jbc bytecode images.
 *
 * Contract: docs/JADEER_VM_RUNNER_CONTRACT.md, version 1.0, including the
 * authoritative errata of its section 16 (Errata-C1 CLI precedence,
 * Errata-C2 pre-JState output channels).
 *
 * This file is a pure consumer of the frozen public API in
 * include/jadeer_rt.h.  It never includes a src/ internal header and never
 * adds bytecode semantics of its own: loading, validation, execution and
 * exception handling all belong to the runtime.
 *
 * Exit codes: 0 success / help / version, 1 uncaught throwable,
 * 2 usage error, 3 module load failure, 4 entry resolution failure,
 * 5 runtime error (including j_rt_new returning NULL).
 */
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
#endif

/* ---- Frozen help / version text (RN-J contract 8.3, supersedes A1) ---- */

static const char k_help_text[] =
    "jadeer-vm <module.jbc> [options] [-- <args>...]\n"
    "\n"
    "Run a Jadeer .jbc bytecode module with the native runtime (jadeer_rt).\n"
    "\n"
    "Options:\n"
    "  --entry <name>               Entry function name (default: main).\n"
    "  --max-steps <n|unlimited>    VM step budget; 0 = default (10000000).\n"
    "  --max-depth <n|unlimited>    VM call depth limit; 0 = default (256).\n"
    "  --max-stack-slots <n|unlimited>\n"
    "                               VM stack slot limit; 0 = default (1048576).\n"
    "  --no-builtins                Run without host builtins; v3 images that\n"
    "                               reference builtins fail to load.\n"
    "  --profile                    Print a one-line VM-PROFILE summary to\n"
    "                               stderr at exit (like JADEER_VM_PROFILE=1).\n"
    "  --help                       Print this help and exit 0.\n"
    "  --version                    Print the version and exit 0.\n"
    "\n"
    "Arguments after -- are registered for the program (visible via the\n"
    "process argument registry); the runner's own options are not visible\n"
    "to the program. Host builtins (fs/stdout/stderr/proc/time/bc/str/num/bytes) are\n"
    "injected by default; --no-builtins injects none.\n"
    "\n"
    "Exit codes:\n"
    "  0 success; 1 uncaught exception; 2 usage error; 3 module load\n"
    "  failure; 4 entry resolution failure; 5 runtime error.\n";

static const char k_version_text[] = "jadeer-vm 0.3.0\n";

/* ---- Raw byte output helpers ------------------------------------------------
 *
 * Every piece is written as raw bytes (LF only), so the diagnostics are
 * byte-identical whether they travel through j_io_write_* (state exists) or
 * through the C streams before a JState is created (errata C2). */

#define LIT(text) ((const char*)(text)), (sizeof(text) - 1u)

static void raw_write(FILE* stream, const char* bytes, size_t len) {
    if (len > 0) {
        (void)fwrite(bytes, 1, len, stream);
    }
}

/* stderr diagnostic piece: the runtime sink once the state exists, the raw C
 * stream before that (usage errors and --help/--version are decided with no
 * JState, contract 7.1 stage 1). */
static void diag_bytes(JState* s, const char* bytes, size_t len) {
    if (len == 0) {
        return;
    }
    if (s != NULL) {
        (void)j_io_write_stderr(s, bytes, len);
    } else {
        raw_write(stderr, bytes, len);
    }
}

static void diag_u64(JState* s, uint64_t value) {
    char digits[24];
    size_t n = 0;
    do {
        digits[n++] = (char)('0' + (unsigned)(value % 10u));
        value /= 10u;
    } while (value != 0 && n < sizeof(digits));
    while (n > 0) {
        n -= 1;
        diag_bytes(s, &digits[n], 1);
    }
}

/* ---- Usage diagnostics (contract 8.3) ------------------------------------- */

static void usage_try_line(JState* s) {
    diag_bytes(s, LIT("Try 'jadeer-vm --help' for more information.\n"));
}

static int usage_unknown_option(JState* s, const char* token) {
    diag_bytes(s, LIT("jadeer-vm: unknown option '"));
    diag_bytes(s, token, strlen(token));
    diag_bytes(s, LIT("'\n"));
    usage_try_line(s);
    return 2;
}

static int usage_missing_value(JState* s, const char* option) {
    diag_bytes(s, LIT("jadeer-vm: option '"));
    diag_bytes(s, option, strlen(option));
    diag_bytes(s, LIT("' requires a value\n"));
    usage_try_line(s);
    return 2;
}

static int usage_duplicate(JState* s, const char* option) {
    diag_bytes(s, LIT("jadeer-vm: duplicate option '"));
    diag_bytes(s, option, strlen(option));
    diag_bytes(s, LIT("'\n"));
    usage_try_line(s);
    return 2;
}

static int usage_invalid_value(JState* s, const char* value,
                               const char* option) {
    diag_bytes(s, LIT("jadeer-vm: invalid value '"));
    diag_bytes(s, value, strlen(value));
    diag_bytes(s, LIT("' for option '"));
    diag_bytes(s, option, strlen(option));
    diag_bytes(s, LIT("'\n"));
    usage_try_line(s);
    return 2;
}

static int usage_invalid_entry(JState* s) {
    diag_bytes(s, LIT("jadeer-vm: invalid value for option '--entry'\n"));
    usage_try_line(s);
    return 2;
}

static int usage_no_module(JState* s) {
    diag_bytes(s, LIT("jadeer-vm: no module path given\n"));
    usage_try_line(s);
    return 2;
}

static int usage_unexpected_argument(JState* s, const char* token) {
    diag_bytes(s, LIT("jadeer-vm: unexpected argument '"));
    diag_bytes(s, token, strlen(token));
    diag_bytes(s, LIT("'\n"));
    usage_try_line(s);
    return 2;
}

static int usage_bad_program_argument(JState* s, uint64_t ordinal) {
    diag_bytes(s, LIT("jadeer-vm: program argument "));
    diag_u64(s, ordinal);
    diag_bytes(s, LIT(" is not valid UTF-8\n"));
    usage_try_line(s);
    return 2;
}

/* ---- Other diagnostics (contract 8.3) ------------------------------------- */

static const char* load_failure_reason(JResult result) {
    switch (result) {
    case JR_ERR_BAD_ARG:
        return "invalid path";
    case JR_ERR_NOT_FOUND:
        return "file not found";
    case JR_ERR_IO:
        return "i/o error";
    case JR_ERR_RANGE:
        return "file too large";
    case JR_ERR_BAD_VERSION:
        return "unsupported .jbc version";
    case JR_ERR_MISSING_BUILTIN:
        return "missing builtin";
    case JR_ERR_MISSING_EXTENSION:
        return "missing extension";
    case JR_ERR_EXTENSION_LOAD:
        return "extension load failed";
    case JR_ERR_EXTENSION_ABI:
        return "extension ABI mismatch";
    case JR_ERR_EXTENSION_INIT:
        return "extension initialization failed";
    case JR_ERR_BAD_ENCODING:
    case JR_ERR_UNSERIALIZABLE:
    default:
        return "invalid bytecode image";
    }
}

static int report_load_failure(JState* s, const char* path,
                               JResult result) {
    const char* reason = load_failure_reason(result);
    /* VM v3 contract section 4.4: BAD_VERSION gets a dedicated diagnostic
     * that names the image's version and points at the v3 compiler. */
    if (result == JR_ERR_BAD_VERSION) {
        FILE* f = fopen(path, "rb");
        if (f != NULL) {
            unsigned char hdr[12];
            size_t n = fread(hdr, 1, 12, f);
            (void)fclose(f);
            if (n == 12 && memcmp(hdr, "JADEERBC", 8) == 0) {
                uint32_t ver = (uint32_t)hdr[8] |
                               ((uint32_t)hdr[9] << 8) |
                               ((uint32_t)hdr[10] << 16) |
                               ((uint32_t)hdr[11] << 24);
                if (ver == 3u) {
                    /* version 3 but rejected by another header rule: keep
                     * the generic load-failure diagnostic. */
                    goto generic_failure;
                }
                diag_bytes(s, LIT("jadeer-vm: "));
                diag_bytes(s, path, strlen(path));
                diag_bytes(s, LIT(": unsupported .jbc version "));
                diag_u64(s, (uint64_t)ver);
                diag_bytes(s, LIT(" (this runtime reads .jbc v3 only; "
                                  "rebuild the image with the v3 compiler)\n"));
                return 3;
            }
        }
    }
generic_failure:
    diag_bytes(s, LIT("jadeer-vm: cannot load module '"));
    diag_bytes(s, path, strlen(path));
    diag_bytes(s, LIT("': "));
    diag_bytes(s, reason, strlen(reason));
    diag_bytes(s, LIT("\n"));
    if (result == JR_ERR_MISSING_EXTENSION) {
        /* Generic missing-extension detail recorded by the runtime: the
         * missing canonical name plus why it is unavailable (unavailable
         * manifest reason, or the roots that were searched). */
        const char* mname = j_ext_missing_name(s);
        const char* mdetail = j_ext_missing_detail(s);
        if (mname != NULL && mname[0] != '\0') {
            diag_bytes(s, LIT("jadeer-vm: missing extension: "));
            diag_bytes(s, mname, strlen(mname));
            if (mdetail != NULL && mdetail[0] != '\0') {
                diag_bytes(s, LIT(" ("));
                diag_bytes(s, mdetail, strlen(mdetail));
                diag_bytes(s, LIT(")"));
            }
            diag_bytes(s, LIT("\n"));
        }
    }
    return 3;
}

static int report_missing_entry(JState* s, const char* name,
                                const char* path) {
    diag_bytes(s, LIT("jadeer-vm: no function named '"));
    diag_bytes(s, name, strlen(name));
    diag_bytes(s, LIT("' in '"));
    diag_bytes(s, path, strlen(path));
    diag_bytes(s, LIT("'\n"));
    return 4;
}

static int report_entry_arity(JState* s, const char* name, size_t arity) {
    diag_bytes(s, LIT("jadeer-vm: entry function '"));
    diag_bytes(s, name, strlen(name));
    diag_bytes(s, LIT("' has arity "));
    diag_u64(s, (uint64_t)arity);
    diag_bytes(s, LIT("; the runner requires arity 0\n"));
    return 4;
}

/* JResult -> frozen code-name table (contract 8.4). */
static const char* result_code_name(JResult result) {
    switch (result) {
    case JR_ERR_BAD_TAG:
        return "bad-tag";
    case JR_ERR_INVALID_UTF8:
        return "invalid-utf8";
    case JR_ERR_BAD_NUMBER:
        return "bad-number";
    case JR_ERR_RANGE:
        return "range";
    case JR_ERR_UNHASHABLE:
        return "unhashable";
    case JR_ERR_ARITY:
        return "arity";
    case JR_ERR_VM_STACK_OVERFLOW:
        return "vm-stack-overflow";
    case JR_ERR_STEP_LIMIT:
        return "step-limit";
    case JR_ERR_BAD_ENCODING:
        return "bad-encoding";
    case JR_ERR_THROWN:
        return "thrown";
    case JR_ERR_UNCAUGHT:
        return "uncaught";
    case JR_ERR_CANCELLED:
        return "cancelled";
    case JR_ERR_BAD_STATE:
        return "bad-state";
    case JR_ERR_DEADLOCK:
        return "deadlock";
    case JR_ERR_NOT_FOUND:
        return "not-found";
    case JR_ERR_IO:
        return "io";
    case JR_ERR_BAD_ARG:
        return "bad-arg";
    case JR_ERR_DIV_ZERO:
        return "div-zero";
    case JR_ERR_BAD_VALUE:
        return "bad-value";
    case JR_ERR_BAD_VERSION:
        return "bad-version";
    case JR_ERR_UNSERIALIZABLE:
        return "unserializable";
    case JR_ERR_MISSING_BUILTIN:
        return "missing-builtin";
    case JR_ERR_MISSING_EXTENSION:
        return "missing-extension";
    case JR_ERR_EXTENSION_LOAD:
        return "extension-load";
    case JR_ERR_EXTENSION_ABI:
        return "extension-abi";
    case JR_ERR_EXTENSION_INIT:
        return "extension-init";
    case JR_OK:
    default:
        return "unknown";
    }
}

/* `<fn-name>:<line>` from a last_error record.  JV_NULL (or, defensively, a
 * non-function handle) prints `?`; the line is the raw decimal value. */
static void diag_location(JState* s, const JVmErrorInfo* info) {
    if (info->fn.tag == JV_BYTECODE_FN) {
        JValue name = j_vm_function_name(s, info->fn);
        if (name.tag == JV_STRING) {
            diag_bytes(s, j_string_data(s, name), j_string_len(s, name));
        } else {
            diag_bytes(s, LIT("?"));
        }
    } else {
        diag_bytes(s, LIT("?"));
    }
    diag_bytes(s, LIT(":"));
    diag_u64(s, (uint64_t)info->line);
}

/* `<ClassName>[: <message>]` of one throwable, without a newline. */
static void diag_throwable_head(JState* s, JValue throwable) {
    JValue cls = j_throwable_class(s, throwable);
    JValue cls_name = j_class_name(s, cls);
    if (cls_name.tag == JV_STRING) {
        diag_bytes(s, j_string_data(s, cls_name), j_string_len(s, cls_name));
    }
    {
        JValue message = j_throwable_message(s, throwable);
        if (message.tag != JV_NULL) {
            diag_bytes(s, LIT(": "));
            diag_bytes(s, j_string_data(s, message),
                       j_string_len(s, message));
        }
    }
}

/* Uncaught throwable display block (contract 8.3): no `jadeer-vm: ` prefix,
 * origin from last_error, and one `Caused by:` line per cause level. */
static int report_uncaught(JState* s, JValue throwable,
                           const JVmErrorInfo* info) {
    JValue current = throwable;
    j_root_push(s, &current);
    diag_bytes(s, LIT("Uncaught "));
    diag_throwable_head(s, current);
    diag_bytes(s, LIT("\n  at "));
    diag_location(s, info);
    diag_bytes(s, LIT("\n"));
    for (;;) {
        JValue cause = j_throwable_cause(s, current);
        if (cause.tag == JV_NULL) {
            break;
        }
        diag_bytes(s, LIT("Caused by: "));
        diag_throwable_head(s, cause);
        diag_bytes(s, LIT("\n"));
        current = cause;
    }
    return 1;
}

/* ---- CLI (contract 3 + errata C1) ----------------------------------------- */

typedef enum ParseOutcome {
    PARSE_RUN = 0,
    PARSE_HELP,
    PARSE_VERSION,
    PARSE_ERROR
} ParseOutcome;

typedef struct CliOptions {
    const char* module_path;
    const char* entry_name;
    char** prog_argv;
    int prog_argc;
    uint64_t max_steps;
    size_t max_depth;
    size_t max_stack_slots;
    bool seen_entry;
    bool seen_max_steps;
    bool seen_max_depth;
    bool seen_max_stack_slots;
    bool limits_seen;
    bool no_builtins;
    bool seen_no_builtins;
    bool profile;
    bool seen_profile;
} CliOptions;

static bool is_limit_option(const char* token) {
    return strcmp(token, "--max-steps") == 0 ||
           strcmp(token, "--max-depth") == 0 ||
           strcmp(token, "--max-stack-slots") == 0;
}

static bool option_takes_value(const char* token) {
    return strcmp(token, "--entry") == 0 || is_limit_option(token);
}

/* Errata C1 step 2: does the SAME help/version option recur later in the
 * option stream (before the first `--`)?  The next token of a recognized
 * value-taking option is its value and is therefore skipped. */
static bool same_option_recurs(char** argv, int argc, int from,
                               const char* option) {
    int j = from;
    while (j < argc) {
        const char* token = argv[j];
        if (strcmp(token, "--") == 0) {
            break;
        }
        if (option_takes_value(token)) {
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

/* Decimal digits only (leading zeros allowed), or the exact literal
 * `unlimited`; the value must fit in `width`.  No sign, no whitespace, no
 * empty string, no hexadecimal. */
static bool parse_limit_value(const char* value, uint64_t width,
                              uint64_t* out) {
    uint64_t accum;
    size_t i;

    if (strcmp(value, "unlimited") == 0) {
        *out = width;
        return true;
    }
    if (value[0] == '\0') {
        return false;
    }
    accum = 0;
    for (i = 0; value[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)value[i];
        uint64_t digit;
        if (c < (unsigned char)'0' || c > (unsigned char)'9') {
            return false;
        }
        digit = (uint64_t)(c - (unsigned char)'0');
        if (accum > (width - digit) / 10u) {
            return false;
        }
        accum = accum * 10u + digit;
    }
    *out = accum;
    return true;
}

/* Single left-to-right pass over argv[1..argc).  Usage diagnostics are
 * emitted immediately (no JState exists at this stage). */
static ParseOutcome parse_cli(int argc, char** argv, CliOptions* out) {
    int i;

    memset(out, 0, sizeof(*out));
    out->entry_name = "main";
    out->prog_argv = NULL;
    out->prog_argc = 0;
    /* Unspecified limit fields take the VM's frozen default when any one of
     * --max-* is present (the three-in-one j_vm_set_limits call).  An
     * explicit CLI value of 0 is passed through as 0 ("runtime default"). */
    out->max_steps = UINT64_C(10000000);
    out->max_depth = 256u;
    out->max_stack_slots = (size_t)1u << 20;

    for (i = 1; i < argc; ++i) {
        char* token = argv[i];
        if (strcmp(token, "--") == 0) {
            out->prog_argv = argv + i + 1;
            out->prog_argc = argc - i - 1;
            break;
        }
        if (token[0] == '-') {
            if (strcmp(token, "--entry") == 0) {
                if (out->seen_entry) {
                    (void)usage_duplicate(NULL, token);
                    return PARSE_ERROR;
                }
                if (i + 1 >= argc) {
                    (void)usage_missing_value(NULL, token);
                    return PARSE_ERROR;
                }
                out->seen_entry = true;
                out->entry_name = argv[++i];
            } else if (is_limit_option(token)) {
                bool* seen;
                uint64_t width;
                uint64_t parsed;
                const char* value;

                if (strcmp(token, "--max-steps") == 0) {
                    seen = &out->seen_max_steps;
                    width = UINT64_MAX;
                } else if (strcmp(token, "--max-depth") == 0) {
                    seen = &out->seen_max_depth;
                    width = (uint64_t)SIZE_MAX;
                } else {
                    seen = &out->seen_max_stack_slots;
                    width = (uint64_t)SIZE_MAX;
                }
                if (*seen) {
                    (void)usage_duplicate(NULL, token);
                    return PARSE_ERROR;
                }
                if (i + 1 >= argc) {
                    (void)usage_missing_value(NULL, token);
                    return PARSE_ERROR;
                }
                value = argv[++i];
                if (!parse_limit_value(value, width, &parsed)) {
                    (void)usage_invalid_value(NULL, value, token);
                    return PARSE_ERROR;
                }
                *seen = true;
                out->limits_seen = true;
                if (strcmp(token, "--max-steps") == 0) {
                    out->max_steps = parsed;
                } else if (strcmp(token, "--max-depth") == 0) {
                    out->max_depth = (size_t)parsed;
                } else {
                    out->max_stack_slots = (size_t)parsed;
                }
            } else if (strcmp(token, "--no-builtins") == 0) {
                if (out->seen_no_builtins) {
                    (void)usage_duplicate(NULL, token);
                    return PARSE_ERROR;
                }
                out->seen_no_builtins = true;
                out->no_builtins = true;
            } else if (strcmp(token, "--profile") == 0) {
                if (out->seen_profile) {
                    (void)usage_duplicate(NULL, token);
                    return PARSE_ERROR;
                }
                out->seen_profile = true;
                out->profile = true;
            } else if (strcmp(token, "--help") == 0 ||
                       strcmp(token, "--version") == 0) {
                bool is_help = (strcmp(token, "--help") == 0);
                if (same_option_recurs(argv, argc, i + 1, token)) {
                    (void)usage_duplicate(NULL, token);
                    return PARSE_ERROR;
                }
                return is_help ? PARSE_HELP : PARSE_VERSION;
            } else {
                (void)usage_unknown_option(NULL, token);
                return PARSE_ERROR;
            }
        } else if (out->module_path == NULL) {
            out->module_path = token;
        } else {
            (void)usage_unexpected_argument(NULL, token);
            return PARSE_ERROR;
        }
    }

    if (out->module_path == NULL) {
        (void)usage_no_module(NULL);
        return PARSE_ERROR;
    }
    return PARSE_RUN;
}

/* ---- Program-argument UTF-8 validation ------------------------------------
 *
 * j_process_set_args reports only JR_ERR_INVALID_UTF8, while the runner must
 * name the first offending entry (1-based).  This is the same strict UTF-8
 * profile the runtime uses for textual keys. */
static bool utf8_is_continuation(unsigned char c) {
    return (c & 0xC0u) == 0x80u;
}

static bool utf8_valid_string(const char* text) {
    const unsigned char* p = (const unsigned char*)text;
    size_t len = strlen(text);
    size_t i = 0;

    while (i < len) {
        unsigned char c = p[i];
        if (c <= 0x7Fu) {
            i += 1;
            continue;
        }
        if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1 >= len || !utf8_is_continuation(p[i + 1])) {
                return false;
            }
            i += 2;
            continue;
        }
        if (c == 0xE0u) {
            if (i + 2 >= len || p[i + 1] < 0xA0u || p[i + 1] > 0xBFu ||
                !utf8_is_continuation(p[i + 2])) {
                return false;
            }
            i += 3;
            continue;
        }
        if ((c >= 0xE1u && c <= 0xECu) || c == 0xEEu || c == 0xEFu) {
            if (i + 2 >= len || !utf8_is_continuation(p[i + 1]) ||
                !utf8_is_continuation(p[i + 2])) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c == 0xEDu) {
            if (i + 2 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x9Fu ||
                !utf8_is_continuation(p[i + 2])) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c == 0xF0u) {
            if (i + 3 >= len || p[i + 1] < 0x90u || p[i + 1] > 0xBFu ||
                !utf8_is_continuation(p[i + 2]) ||
                !utf8_is_continuation(p[i + 3])) {
                return false;
            }
            i += 4;
            continue;
        }
        if (c >= 0xF1u && c <= 0xF3u) {
            if (i + 3 >= len || !utf8_is_continuation(p[i + 1]) ||
                !utf8_is_continuation(p[i + 2]) ||
                !utf8_is_continuation(p[i + 3])) {
                return false;
            }
            i += 4;
            continue;
        }
        if (c == 0xF4u) {
            if (i + 3 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x8Fu ||
                !utf8_is_continuation(p[i + 2]) ||
                !utf8_is_continuation(p[i + 3])) {
                return false;
            }
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

/* 1-based ordinal of the first invalid program argument, or 0. */
static int first_invalid_program_argument(char** prog_argv, int prog_argc) {
    int i;
    for (i = 0; i < prog_argc; ++i) {
        if (!utf8_valid_string(prog_argv[i])) {
            return i + 1;
        }
    }
    return 0;
}

/* ---- Execution lifecycle (contract 7) ------------------------------------- */

/* Runs one loaded module.  Returns the process exit code; the caller owns
 * the common teardown (flush x2, j_rt_free). */
static int run_with_state(JState* s, const CliOptions* cli) {
    JValue module = j_value_null();
    JValue entry = j_value_null();
    JValue result = j_value_null();
    JValue entry_name;
    JResult load_result;
    JResult args_result;
    JResult name_result;
    JResult run_result;
    JVmErrorInfo info;
    size_t arity;

    /* Stage 3: root the module slot before loading into it. */
    j_root_push(s, &module);

    /* Stage 4: the only loading channel. */
    load_result = j_bc_load_file(s, cli->module_path,
                                 strlen(cli->module_path), &module);
    if (load_result != JR_OK) {
        return report_load_failure(s, cli->module_path, load_result);
    }

    /* Stage 5: exactly one registration call, also for zero program args. */
    args_result = j_process_set_args(cli->prog_argc,
                                     (const char* const*)cli->prog_argv);
    if (args_result != JR_OK) {
        int ordinal =
            first_invalid_program_argument(cli->prog_argv, cli->prog_argc);
        if (ordinal == 0) {
            ordinal = 1; /* defensive: JR_ERR_INVALID_UTF8 without an index */
        }
        return usage_bad_program_argument(s, (uint64_t)ordinal);
    }

    /* Stage 6: the entry name string and lookup.  An invalid UTF-8 --entry
     * value is rejected here by j_string_new (usage error, exit 2). */
    name_result = j_string_new(s, cli->entry_name, strlen(cli->entry_name),
                               &entry_name);
    if (name_result != JR_OK) {
        return usage_invalid_entry(s);
    }
    entry = j_vm_module_find_function(s, module, entry_name);
    if (entry.tag == JV_NULL) {
        return report_missing_entry(s, cli->entry_name, cli->module_path);
    }
    j_root_push(s, &entry);
    arity = j_vm_function_arity(s, entry);
    if (arity != 0) {
        return report_entry_arity(s, cli->entry_name, arity);
    }

    /* Stage 7: one three-in-one call only when any --max-* was given. */
    if (cli->limits_seen) {
        j_vm_set_limits(s, cli->max_steps, cli->max_depth,
                        cli->max_stack_slots);
    }

    /* Stage 9: exactly one event-loop run, no arguments, return value
     * discarded.  async v1 (contract section 8.1): the entry function always
     * runs as a task; a coroutine main wrapper's returned Task is adopted
     * once, and a successful main drains background tasks/timers to idle.
     * The result dispatch below is unchanged. */
    run_result = j_async_run_main(s, entry, NULL, 0, &result);
    if (run_result == JR_OK) {
        return 0;
    }

    j_vm_last_error(s, &info);
    if (run_result == JR_ERR_UNCAUGHT && j_value_is_throwable(result)) {
        return report_uncaught(s, result, &info);
    }

    /* Every other JResult, and the defensive UNCAUGHT-without-throwable
     * case: runtime error line, exit 5. */
    j_root_push(s, &info.fn);
    diag_bytes(s, LIT("jadeer-vm: runtime error "));
    {
        const char* code_name = result_code_name(run_result);
        diag_bytes(s, code_name, strlen(code_name));
    }
    diag_bytes(s, LIT(" at "));
    diag_location(s, &info);
    diag_bytes(s, LIT("\n"));
    return 5;
}

static int runner_main(int argc, char** argv) {
    CliOptions cli;
    ParseOutcome outcome = parse_cli(argc, argv, &cli);
    JState* s;
    int exit_code;

    if (outcome == PARSE_HELP) {
        raw_write(stdout, k_help_text, sizeof(k_help_text) - 1u);
        (void)fflush(stdout);
        return 0;
    }
    if (outcome == PARSE_VERSION) {
        raw_write(stdout, k_version_text, sizeof(k_version_text) - 1u);
        (void)fflush(stdout);
        return 0;
    }
    if (outcome == PARSE_ERROR) {
        (void)fflush(stderr);
        return 2;
    }

    /* Stage 2: the first runtime call. */
    s = j_rt_new();
    if (s == NULL) {
        raw_write(stderr, LIT("jadeer-vm: out of memory\n"));
        (void)fflush(stderr);
        return 5;
    }
    /* Stage 2.5 (RN-J 8.1): inject the host builtin registry exactly once,
     * before loading.  --no-builtins installs the empty registry. */
    j_host_builtins_set(s, cli.no_builtins ? J_HOST_SET_NONE
                                           : J_HOST_SET_CORE);
    /* Generic native extensions: discover the manifests under
     * JADEER_EXTENSION_PATH / <cwd>/extensions and load every valid one
     * after the core host table is installed and before the image loads.
     * Soft failures are recorded; only an image that actually references a
     * missing extension name fails (JR_ERR_MISSING_EXTENSION, exit 3).
     * --no-builtins skips discovery/loading entirely. */
    if (!cli.no_builtins) {
        (void)j_ext_load_all(s);
    }
    /* VM profiling (Phase 0): --profile turns on the one-line VM-PROFILE
     * report printed to stderr by j_rt_free (same switch as the
     * JADEER_VM_PROFILE=1 environment variable).  It never changes stdout or
     * the exit code. */
    if (cli.profile) {
        j_vm_profile_set_enabled(s, true);
    }
    exit_code = run_with_state(s, &cli);

    /* Stage 10: identical teardown on every exit path; flush results are
     * intentionally ignored and never change the exit classification. */
    (void)j_io_flush_stdout(s);
    (void)j_io_flush_stderr(s);
    j_rt_free(s);
    return exit_code;
}

/* ---- Platform entry -------------------------------------------------------
 *
 * Windows: argv arrives through the wide-character channel and every
 * argument is converted with WideCharToMultiByte(CP_UTF8) (default flags);
 * stdout/stderr are switched to binary mode so the raw byte channel uses LF
 * line endings with no CRLF translation (contract 8.2 / 10.2). */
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
        return 2; /* defensive: the CRT never produces a negative argc */
    }
    utf8_argv = (char**)calloc((size_t)argc + 1u, sizeof(char*));
    if (utf8_argv == NULL) {
        raw_write(stderr, LIT("jadeer-vm: out of memory\n"));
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
            raw_write(stderr, LIT("jadeer-vm: out of memory\n"));
            (void)fflush(stderr);
            return 5;
        }
    }

    exit_code = runner_main(argc, utf8_argv);

    for (i = 0; i < argc; ++i) {
        free(utf8_argv[i]);
    }
    free(utf8_argv);
    return exit_code;
}

#else

int main(int argc, char** argv) {
    return runner_main(argc, argv);
}

#endif
