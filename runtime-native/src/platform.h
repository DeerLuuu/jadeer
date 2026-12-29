#ifndef JADEER_PLATFORM_H
#define JADEER_PLATFORM_H

/* RN-G internal platform port layer (contract section 2.2).
 *
 * This header is internal. It is included by src/platform.c (and by white-box
 * tests). Only src/platform.c may include OS headers; this header must stay
 * free of them. The jpl_* names are frozen by the contract. Every function
 * below never allocates a GC object and never triggers a collection: buffers
 * returned to the caller are malloc memory that the public wrappers free. */

#define JPL_PLATFORM_WINDOWS 1
#define JPL_PLATFORM_POSIX   2

#if defined(_WIN32)
#define JPL_PLATFORM_FAMILY JPL_PLATFORM_WINDOWS
#elif defined(__unix__) || defined(__APPLE__) || defined(__linux__) || defined(__FreeBSD__)
#define JPL_PLATFORM_FAMILY JPL_PLATFORM_POSIX
#else
#error "jadeer_rt: unsupported platform (RN-G defines the Windows and POSIX families only)"
#endif

#include "jadeer_rt.h"

/* Returns JPL_PLATFORM_FAMILY. */
int jpl_platform(void);

/* Read a whole file into a malloc buffer. On JR_OK, *out_bytes is malloc
 * memory (owned by the caller) and *out_len its length. On failure both
 * outputs are untouched. JR_ERR_RANGE when the final length exceeds
 * max_bytes (pre-checked before allocating). */
JResult jpl_read_file(const char* path, size_t path_len, size_t max_bytes,
                      char** out_bytes, size_t* out_len);

/* Create/overwrite/truncate a file with len raw bytes. The handle is closed
 * before return. bytes may be NULL only when len == 0. */
JResult jpl_write_file(const char* path, size_t path_len,
                       const char* bytes, size_t len);

/* stat-style metadata query (follows symlinks). JR_OK with *exists == false
 * for a missing entity; *is_dir is then false too. JR_ERR_IO for other OS
 * failures (never collapsed into "missing"). Outputs untouched on error. */
JResult jpl_stat(const char* path, size_t path_len, bool* exists, bool* is_dir);

/* Enumerate a directory. On JR_OK, *out_names is a malloc array of *out_count
 * malloc'd NUL-terminated UTF-8 entry names (no "." / "..", no path prefix).
 * The whole call fails with no outputs written on any error; the caller frees
 * every name and the array. */
JResult jpl_list_dir(const char* path, size_t path_len,
                     char*** out_names, size_t* out_count);

/* Look up one environment variable. On JR_OK, *out_value is NULL when the
 * variable is missing, otherwise a malloc'd NUL-terminated UTF-8 value
 * (distinguish the empty value: a non-NULL one-byte "" buffer). On error
 * *out_value is untouched. Windows conversion failures for an OS-produced
 * value report JR_ERR_INVALID_UTF8. */
JResult jpl_env_get(const char* name, size_t name_len, char** out_value);

/* Clocks. They cannot fail and never allocate; a failed OS clock query is a
 * defensive abort. */
uint64_t jpl_monotonic_ms(void);
uint64_t jpl_monotonic_us(void);
int64_t jpl_unix_ms(void);

/* Default stdout/stderr sinks and flushes are static functions in
 * platform.c with the frozen names:
 *   jpl_default_write_stdout, jpl_default_write_stderr,
 *   jpl_default_flush_stdout, jpl_default_flush_stderr.
 */

#endif /* JADEER_PLATFORM_H */
