#ifndef JADEER_RTF_FS_EXT_H
#define JADEER_RTF_FS_EXT_H

/* Runtime Foundations std.fs extensions (contract section 5, ids 124..129):
 * fs.temp_dir / fs.temp_file / fs.temp_directory / fs.walk / fs.copy_file /
 * fs.copy_tree.  The eleven legacy std.fs rows are untouched by this layer.
 *
 * Path text rule (contract 5.7): empty, embedded NUL, or UTF-8 byte length
 * > J_PLATFORM_MAX_TEXT_BYTES -> JR_ERR_BAD_ARG; the text goes to the OS
 * verbatim (no lexical normalization, no separator translation).
 * Error classes: caller-shape violations -> BAD_ARG, missing objects ->
 * NOT_FOUND, limits -> RANGE, invalid UTF-8 names/values -> INVALID_UTF8,
 * every other OS failure -> IO.  Nothing is written through *out unless
 * JR_OK is returned. */

#include <stddef.h>
#include <stdint.h>

#include "jadeer_rt.h"

/* Path text precheck shared by the new rows (empty/NUL/>4096 -> false). */
bool rtf_fs_text_ok(const char* path, size_t len);

/* fs.temp_dir() -> String: OS temp directory text, trailing separators
 * trimmed unless the result is a root ("C:\" or "/"). */
JResult rtf_fs_temp_dir(JState* s, JValue* out);

/* fs.temp_file(prefix) / fs.temp_directory(prefix): prefix validation and
 * the exclusive create loop live here; is_dir != 0 creates a directory. */
JResult rtf_fs_temp_create(JState* s, const char* prefix, size_t prefix_len,
                           int is_dir, JValue* out);

/* fs.walk(root, max_depth) -> Array[String]; max_depth is -1 or 0..256. */
JResult rtf_fs_walk(JState* s, const char* root, size_t root_len,
                    int64_t max_depth, JValue* out);

/* fs.copy_file(from, to, overwrite) -> void. */
JResult rtf_fs_copy_file(JState* s, const char* from, size_t from_len,
                         const char* to, size_t to_len, int overwrite);

/* fs.copy_tree(from, to, overwrite) -> void. */
JResult rtf_fs_copy_tree(JState* s, const char* from, size_t from_len,
                         const char* to, size_t to_len, int overwrite);

#endif /* JADEER_RTF_FS_EXT_H */
