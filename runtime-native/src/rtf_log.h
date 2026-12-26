#ifndef JADEER_RTF_LOG_H
#define JADEER_RTF_LOG_H

/* Runtime Foundations std.log (contract section 6, host rows ids 130..139):
 * default_logger, create, set_level, log, trace, debug, info, warn, error,
 * close.
 *
 * The logger table is per-JState persistent state (JState.rtf_log, lazily
 * allocated by this layer; released by rtf_log_state_release from
 * j_rt_free).  Handles are positive Jadeer ints; 1 is the default logger
 * (stderr, threshold "info"), later create() calls take 2,3,4,... in order
 * and a closed handle is never reused.  All rows are synchronous: a record
 * is fully written (one sink write; file sinks fflush) before log.log
 * returns.
 *
 * Failures use the existing bridge codes (contract 6.8): BAD_ARG for bad
 * handles / level names / sink arguments / file path text, NOT_FOUND for a
 * missing parent directory of a file sink, RANGE for the 64-live-logger cap
 * and for over-limit fields JSON, UNSERIALIZABLE for non-JSON fields values,
 * IO for open/write/flush/close failures.
 *
 * std.log is NOT a cryptographic facility; it formats caller data verbatim
 * (message/module bytes are never escaped). */

#include <stddef.h>
#include <stdint.h>

#include "jadeer_rt.h"

/* Opaque per-JState logger table (definition private to rtf_log.c). */
struct RtfLogState;
typedef struct RtfLogState RtfLogState;

/* Host-row operation selector: values match the frozen row order
 * ids 130..139 minus 130. */
typedef enum RtfLogOp {
    RTF_LOG_OP_DEFAULT_LOGGER = 0,
    RTF_LOG_OP_CREATE = 1,
    RTF_LOG_OP_SET_LEVEL = 2,
    RTF_LOG_OP_LOG = 3,
    RTF_LOG_OP_TRACE = 4,
    RTF_LOG_OP_DEBUG = 5,
    RTF_LOG_OP_INFO = 6,
    RTF_LOG_OP_WARN = 7,
    RTF_LOG_OP_ERROR = 8,
    RTF_LOG_OP_CLOSE = 9
} RtfLogOp;

/* Dispatch one log.* row.  args[0..arity) are the complete positional
 * arguments after lower's default injection (arity is fixed per row:
 * default_logger 0, create 3, set_level 2, log 5, trace..error 3, close 1).
 * *out is written only on JR_OK. */
JResult rtf_log_dispatch(JState* s, int op, const JValue* args, JValue* out);

/* Release every open file sink (fclose, errors ignored) and free the logger
 * table.  Called only from j_rt_free; safe on a NULL/absent table. */
void rtf_log_state_release(JState* s);

/* Pure UTC formatter used by the record writer (also white-box asserted by
 * test_rtf_log.c): unix_ms is milliseconds since 1970-01-01T00:00:00Z (may
 * be negative).  Writes exactly 24 ASCII bytes + NUL to out[25]:
 * YYYY-MM-DDTHH:MM:SS.mmmZ, proleptic Gregorian, no locale/time zone.
 * Years below 0000 clamp to 0000-01-01T00:00:00.000Z, years above 9999 to
 * 9999-12-31T23:59:59.999Z (contract 6.6). */
void rtf_log_format_utc(int64_t unix_ms, char out[25]);

/* White-box test hooks (not used by production rows): number of live
 * loggers and the largest handle ever assigned for this JState. */
int rtf_log_live_count(JState* s);
int64_t rtf_log_max_handle(JState* s);

#endif /* JADEER_RTF_LOG_H */
