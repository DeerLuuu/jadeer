#ifndef JADEER_RTF_PATH_H
#define JADEER_RTF_PATH_H

/* Runtime Foundations std.path (contract section 5, ids 115..123).
 *
 * Pure lexical path functions behind the nine host rows path.join ..
 * path.separator.  They never touch the file system, never resolve
 * symlinks, and never fold non-ASCII case (contract 5.1/5.2).  Every
 * routine takes the lexical platform family explicitly (RTP_FAMILY_*)
 * so both rule sets are unit-testable from one process; the host
 * builtins always pass jpl_platform().
 *
 * Inputs are UTF-8 byte buffers (JString data is already valid UTF-8;
 * the embedded-NUL scan still runs here for the white-box callers).
 * Outputs are malloc'd NUL-terminated buffers owned by the caller
 * (free(3) / rtf_path_free).  On any non-JR_OK return *out/*out_len are
 * untouched.  All failures are JR_ERR_BAD_ARG (bad-arg); there is no
 * length limit and no not-found/range channel (contract 5.1). */

#include <stddef.h>

#include "jadeer_rt.h"

/* Lexical rule sets (same values as platform.h families). */
#define RTP_FAMILY_WINDOWS 1
#define RTP_FAMILY_POSIX   2

/* path.normalize / join's final step. */
JResult rtf_path_normalize(int family, const char* path, size_t len,
                           char** out, size_t* out_len);

/* Raw last component; root/empty -> "" (contract 5.3.2). */
JResult rtf_path_basename(int family, const char* path, size_t len,
                          char** out, size_t* out_len);

/* Directory part; relative-with-no-dir -> "." (contract 5.3.3). */
JResult rtf_path_dirname(int family, const char* path, size_t len,
                         char** out, size_t* out_len);

/* Extension with the leading dot; "" when absent (contract 5.3.4). */
JResult rtf_path_extname(int family, const char* path, size_t len,
                         char** out, size_t* out_len);

/* basename minus extname (contract 5.3.4). */
JResult rtf_path_stem(int family, const char* path, size_t len,
                      char** out, size_t* out_len);

/* Platform absoluteness; only NUL inputs fail (contract 5.3.5). */
JResult rtf_path_is_absolute(int family, const char* path, size_t len,
                             bool* out);

/* Lexical relative(from, to); both must normalize to absolute same-root
 * paths (contract 5.3.6). */
JResult rtf_path_relative(int family, const char* from, size_t from_len,
                          const char* to, size_t to_len,
                          char** out, size_t* out_len);

/* "\\" on the Windows family, "/" on POSIX; cannot fail. */
void rtf_path_separator(int family, const char** out, size_t* out_len);

/* free(3) alias so callers do not depend on the allocator choice. */
void rtf_path_free(char* buffer);

#endif /* JADEER_RTF_PATH_H */
