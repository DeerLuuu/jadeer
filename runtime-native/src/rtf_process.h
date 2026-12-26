#ifndef JADEER_RTF_PROCESS_H
#define JADEER_RTF_PROCESS_H

/* Runtime Foundations std.process (contract section 4, ids 113..114).
 *
 * rtf_proc_run() is the platform layer behind the two host rows proc.run /
 * proc.run_bytes.  It validates every argument (contract 4.3), resolves the
 * program (contract 4.4), runs it synchronously with three pipes and
 * timeout/kill/reap handling (contract 4.5/4.6), and returns the raw captured
 * bytes.  Text decoding / UTF-8 validation and the result tuple are built by
 * the host thunk in host_builtins.c (so the declared JResult codes map
 * through the existing Host* bridge with the proc.run / proc.run_bytes
 * builtin name).
 *
 * All buffers in RtfProcResult are malloc'd and owned by the caller; use
 * rtf_proc_free_result().  On any non-JR_OK return *res is untouched. */

#include <stddef.h>
#include <stdint.h>

#include "jadeer_rt.h"

typedef struct RtfProcResult {
    int64_t exit_code;          /* -1 when timed_out */
    int timed_out;              /* 1 = timeout kill path */
    unsigned char* out;         /* stdout bytes (never NULL on JR_OK) */
    size_t out_len;
    unsigned char* err;         /* stderr bytes (never NULL on JR_OK) */
    size_t err_len;
} RtfProcResult;

/* args = the five evaluated host arguments:
 *   args[0] argv Array[String]
 *   args[1] cwd String? (or null)
 *   args[2] env Dictionary[String, String]? (or null)
 *   args[3] stdin String? (bytes_mode == 0) / Array[int]? (bytes_mode != 0)
 *   args[4] timeout_ms int
 * bytes_mode == 0 -> proc.run (text stdin); != 0 -> proc.run_bytes. */
JResult rtf_proc_run(JState* s, const JValue* args, int bytes_mode,
                     RtfProcResult* res);

/* Free the malloc'd capture buffers and reset the struct. */
void rtf_proc_free_result(RtfProcResult* res);

#endif /* JADEER_RTF_PROCESS_H */
