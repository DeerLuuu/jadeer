/* Runtime Foundations std.fs extensions - platform layer behind host rows
 * 124..129 (fs.temp_dir / fs.temp_file / fs.temp_directory / fs.walk /
 * fs.copy_file / fs.copy_tree), contract sections 5.7..5.12.
 *
 * Shared driver logic (UTF-8 byte sort order, depth-first pre-order,
 * identity visited sets, staging-based atomic file copy) is
 * platform-neutral; the #ifdef branches implement the OS primitives:
 *   Windows: CreateFileW / FindFirstFileW / CreateDirectoryW /
 *            MoveFileExW / GetTempPathW / GetFinalPathNameByHandleW; a
 *            symlink or junction is any reparse point and is never
 *            followed inside a tree; identity = volume serial + file id.
 *   POSIX:   lstat / stat / opendir / mkdir / rename / realpath; identity
 *            = (st_dev, st_ino); entry names must be valid UTF-8 (the
 *            whole call fails with INVALID_UTF8 otherwise).
 * No unbounded C recursion: both tree walks use explicit stacks (GC rule
 * 2.6.4, hard depth cap J_FS_WALK_MAX_DEPTH = 256). */

#ifndef _CRT_RAND_S
#define _CRT_RAND_S
#endif

#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "rtf_fs_ext.h"

#include "platform.h"
#include "rtf_path.h"
#include "runtime_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#if defined(_WIN32)
#define FS_PATH_SEP '\\'
#define FS_FAMILY RTP_FAMILY_WINDOWS
#else
#define FS_PATH_SEP '/'
#define FS_FAMILY RTP_FAMILY_POSIX
#endif

/* ------------------------------------------------------------------ */
/* Path text rule (contract 5.7)                                      */
/* ------------------------------------------------------------------ */

bool rtf_fs_text_ok(const char* path, size_t len) {
    if (path == NULL) return false;
    if (len == 0 || len > (size_t)J_PLATFORM_MAX_TEXT_BYTES) return false;
    if (memchr(path, '\0', len) != NULL) return false;
    return true;
}

/* Strict RFC 3629 UTF-8 validation for POSIX entry names (the runtime's
 * j_string_new rules; local copy because platform.c's validator is
 * private to that translation unit). */
static bool fs_utf8_valid(const unsigned char* p, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = p[i];
        if (c <= 0x7Fu) {
            ++i;
            continue;
        }
        if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1 >= len || (p[i + 1] & 0xC0u) != 0x80u) return false;
            i += 2;
            continue;
        }
        if (c == 0xE0u) {
            if (i + 2 >= len || p[i + 1] < 0xA0u || p[i + 1] > 0xBFu ||
                (p[i + 2] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
            continue;
        }
        if ((c >= 0xE1u && c <= 0xECu) || c == 0xEEu || c == 0xEFu) {
            if (i + 2 >= len || (p[i + 1] & 0xC0u) != 0x80u ||
                (p[i + 2] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c == 0xEDu) {
            if (i + 2 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x9Fu ||
                (p[i + 2] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
            continue;
        }
        if (c == 0xF0u) {
            if (i + 3 >= len || p[i + 1] < 0x90u || p[i + 1] > 0xBFu ||
                (p[i + 2] & 0xC0u) != 0x80u ||
                (p[i + 3] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
            continue;
        }
        if (c >= 0xF1u && c <= 0xF3u) {
            if (i + 3 >= len || (p[i + 1] & 0xC0u) != 0x80u ||
                (p[i + 2] & 0xC0u) != 0x80u ||
                (p[i + 3] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
            continue;
        }
        if (c == 0xF4u) {
            if (i + 3 >= len || p[i + 1] < 0x80u || p[i + 1] > 0x8Fu ||
                (p[i + 2] & 0xC0u) != 0x80u ||
                (p[i + 3] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

/* Strips trailing separators from a path prefix (either kind). */
static size_t strip_trailing_seps(const char* p, size_t len) {
    while (len > 0 && (p[len - 1] == '/' || p[len - 1] == '\\')) --len;
    return len;
}

/* parent/child joined OS text: parent (trailing separators stripped) +
 * one native separator + child.  *out_len is optional. */
static char* fs_join_child(const char* parent, size_t plen,
                           const char* name, size_t nlen, size_t* out_len) {
    size_t base;
    char* out;
    plen = strip_trailing_seps(parent, plen);
    base = plen + 1u;
    out = (char*)malloc(base + nlen + 1u);
    if (out == NULL) return NULL;
    memcpy(out, parent, plen);
    out[plen] = FS_PATH_SEP;
    memcpy(out + base, name, nlen);
    out[base + nlen] = '\0';
    if (out_len != NULL) *out_len = base + nlen;
    return out;
}

/* ------------------------------------------------------------------ */
/* Identity + entry classification                                    */
/* ------------------------------------------------------------------ */

typedef struct FsIdent {
    uint64_t a;
    uint64_t b;
} FsIdent;

static bool ident_eq(FsIdent x, FsIdent y) {
    return x.a == y.a && x.b == y.b;
}

typedef struct FsInfo {
    int is_dir;       /* a real (non-reparse) directory */
    int is_link;      /* symlink / junction / any reparse point */
    int is_regular;   /* regular file */
    FsIdent ident;
} FsInfo;

typedef enum FsStatKind {
    FS_STAT_MISSING = 0, /* nothing at the path (ENOENT family) */
    FS_STAT_ERROR = 1,   /* any other OS failure (incl. unresolvable) */
    FS_STAT_OK = 2
} FsStatKind;

#if defined(_WIN32)

/* Wide conversions: allocation failures follow the runtime OOM abort
 * discipline; conversion failures return NULL (mapped by the caller). */
static wchar_t* fs_win_utf8_to_wide(const char* bytes, size_t len) {
    int wlen;
    wchar_t* out;
    if (len > 0x7FFFFFFFu) return NULL;
    wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                               bytes, (int)len, NULL, 0);
    if (wlen <= 0) return NULL;
    out = (wchar_t*)malloc(((size_t)wlen + 1u) * sizeof(wchar_t));
    if (out == NULL) j_rt_oom();
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                            bytes, (int)len, out, wlen) <= 0) {
        free(out);
        return NULL;
    }
    out[wlen] = L'\0';
    return out;
}

static char* fs_win_wide_to_utf8(const wchar_t* wide, int wlen) {
    int blen;
    char* out;
    blen = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, wlen, NULL,
                               0, NULL, NULL);
    if (blen <= 0) return NULL;
    out = (char*)malloc((size_t)blen + 1u);
    if (out == NULL) j_rt_oom();
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, wlen, out,
                            blen, NULL, NULL) <= 0) {
        free(out);
        return NULL;
    }
    out[blen] = '\0';
    return out;
}

/* Opens a path for attribute reads; follow == 0 keeps reparse points
 * unexpanded. */
static HANDLE fs_open_path(const wchar_t* wpath, int follow) {
    DWORD flags = FILE_FLAG_BACKUP_SEMANTICS;
    if (!follow) flags |= FILE_FLAG_OPEN_REPARSE_POINT;
    return CreateFileW(wpath, FILE_READ_ATTRIBUTES,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, flags, NULL);
}

static JResult fs_win_ident(HANDLE h, FsIdent* id) {
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h, &fi)) return JR_ERR_IO;
    id->a = (uint64_t)fi.dwVolumeSerialNumber;
    id->b = ((uint64_t)fi.nFileIndexHigh << 32) | (uint64_t)fi.nFileIndexLow;
    return JR_OK;
}

static FsStatKind fs_stat_impl(const char* path, size_t len, int follow,
                               FsInfo* info) {
    wchar_t* wp;
    HANDLE h;
    FILE_ATTRIBUTE_TAG_INFO tag;
    FsStatKind kind = FS_STAT_ERROR;
    memset(info, 0, sizeof(*info));
    wp = fs_win_utf8_to_wide(path, len);
    if (wp == NULL) return FS_STAT_ERROR;
    h = fs_open_path(wp, follow);
    free(wp);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
            return FS_STAT_MISSING;
        }
        return FS_STAT_ERROR;
    }
    if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag,
                                      sizeof(tag))) {
        CloseHandle(h);
        return FS_STAT_ERROR;
    }
    kind = FS_STAT_OK;
    {
        DWORD attrs = tag.FileAttributes;
        if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && !follow) {
            info->is_link = 1;
        } else if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            info->is_dir = 1;
        } else {
            info->is_regular = 1;
        }
        if (fs_win_ident(h, &info->ident) != JR_OK) kind = FS_STAT_ERROR;
    }
    CloseHandle(h);
    return kind;
}

#else /* POSIX */

static FsStatKind fs_stat_impl(const char* path, size_t len, int follow,
                               FsInfo* info) {
    struct stat st;
    char* cpath;
    int rc;
    memset(info, 0, sizeof(*info));
    cpath = (char*)malloc(len + 1u);
    if (cpath == NULL) j_rt_oom();
    memcpy(cpath, path, len);
    cpath[len] = '\0';
    rc = follow ? stat(cpath, &st) : lstat(cpath, &st);
    free(cpath);
    if (rc != 0) {
        return (errno == ENOENT || errno == ENOTDIR) ? FS_STAT_MISSING
                                                     : FS_STAT_ERROR;
    }
    if (S_ISLNK(st.st_mode)) {
        info->is_link = 1;
    } else if (S_ISDIR(st.st_mode)) {
        info->is_dir = 1;
    } else if (S_ISREG(st.st_mode)) {
        info->is_regular = 1;
    }
    info->ident.a = (uint64_t)st.st_dev;
    info->ident.b = (uint64_t)st.st_ino;
    return FS_STAT_OK;
}

#endif /* platform */

static FsStatKind fs_lstat(const char* path, size_t len, FsInfo* info) {
    return fs_stat_impl(path, len, 0, info);
}

static FsStatKind fs_stat_follow(const char* path, size_t len,
                                 FsInfo* info) {
    return fs_stat_impl(path, len, 1, info);
}

/* Resolve the OS identity of a real (non-reparse) directory.  This is done
 * LAZILY, only when a directory has to be descended (walk_collect after the
 * may_descend decision; copy_tree before its visited-set checks): listing a
 * directory only needs its enumeration attributes.  A directory that is
 * emitted at the depth boundary is never opened, so a DACL that allows
 * enumeration but denies even FILE_READ_ATTRIBUTES (Windows e.g.
 * C:\System Volume Information) cannot fail the walk listing (R-F1b).
 * Windows: attribute open (reparse points not followed) + volume/file index;
 * POSIX: lstat (only needs search permission on the parent directory).
 * Failure -> JR_ERR_IO; the caller treats it as a listing/descent failure. */
static JResult fs_dir_identity(const char* path, size_t path_len,
                               FsIdent* out) {
#if defined(_WIN32)
    wchar_t* wp = fs_win_utf8_to_wide(path, path_len);
    HANDLE h;
    JResult rc;
    if (wp == NULL) return JR_ERR_IO;
    h = fs_open_path(wp, 0);
    free(wp);
    if (h == INVALID_HANDLE_VALUE) return JR_ERR_IO;
    rc = fs_win_ident(h, out);
    CloseHandle(h);
    return rc;
#else
    FsInfo info;
    FsStatKind sk = fs_lstat(path, path_len, &info);
    if (sk != FS_STAT_OK) return JR_ERR_IO;
    *out = info.ident;
    return JR_OK;
#endif
}

/* ------------------------------------------------------------------ */
/* Identity visited set (open addressing)                             */
/* ------------------------------------------------------------------ */

typedef struct IdentSet {
    FsIdent* keys;
    unsigned char* used;
    size_t cap;
    size_t len;
} IdentSet;

static uint64_t ident_hash(FsIdent id) {
    uint64_t h = id.a * 0x9E3779B97F4A7C15ULL;
    h ^= id.b + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
    return h;
}

static void identset_free(IdentSet* set) {
    free(set->keys);
    free(set->used);
    memset(set, 0, sizeof(*set));
}

static bool identset_init(IdentSet* set, size_t cap0) {
    size_t cap = 16u;
    while (cap < cap0 * 2u) cap *= 2u;
    set->keys = (FsIdent*)calloc(cap, sizeof(FsIdent));
    set->used = (unsigned char*)calloc(cap, 1u);
    set->cap = cap;
    set->len = 0;
    return set->keys != NULL && set->used != NULL;
}

static bool identset_grow(IdentSet* set) {
    IdentSet next;
    size_t i;
    if (!identset_init(&next, set->cap * 2u)) return false;
    for (i = 0; i < set->cap; ++i) {
        size_t slot;
        if (!set->used[i]) continue;
        slot = (size_t)(ident_hash(set->keys[i]) & (uint64_t)(next.cap - 1u));
        while (next.used[slot]) slot = (slot + 1u) & (next.cap - 1u);
        next.used[slot] = 1u;
        next.keys[slot] = set->keys[i];
        next.len++;
    }
    identset_free(set);
    *set = next;
    return true;
}

static bool identset_contains(const IdentSet* set, FsIdent id) {
    size_t slot = (size_t)(ident_hash(id) & (uint64_t)(set->cap - 1u));
    while (set->used[slot]) {
        if (ident_eq(set->keys[slot], id)) return true;
        slot = (slot + 1u) & (set->cap - 1u);
    }
    return false;
}

/* Returns false only on allocation failure (OOM discipline at callers). */
static bool identset_add(IdentSet* set, FsIdent id) {
    size_t slot;
    if (set->len * 4u >= set->cap * 3u) {
        if (!identset_grow(set)) return false;
    }
    slot = (size_t)(ident_hash(id) & (uint64_t)(set->cap - 1u));
    while (set->used[slot]) {
        if (ident_eq(set->keys[slot], id)) return true; /* already there */
        slot = (slot + 1u) & (set->cap - 1u);
    }
    set->used[slot] = 1u;
    set->keys[slot] = id;
    set->len++;
    return true;
}

/* ------------------------------------------------------------------ */
/* Sorted directory listing (shared by walk / copy_tree)              */
/* ------------------------------------------------------------------ */

typedef struct DirEntry {
    char* name;         /* malloc'd UTF-8 (NUL-terminated) */
    size_t len;
    int is_real_dir;    /* lstat: a directory that is not a reparse point */
    int ident_ok;       /* ident holds a resolved directory identity */
    FsIdent ident;      /* valid when is_real_dir && ident_ok */
} DirEntry;

typedef struct DirList {
    DirEntry* items;
    size_t len;
    size_t cap;
} DirList;

static void dirlist_free(DirList* dl) {
    size_t i;
    for (i = 0; i < dl->len; ++i) free(dl->items[i].name);
    free(dl->items);
    memset(dl, 0, sizeof(*dl));
}

static int direntry_cmp(const void* pa, const void* pb) {
    const DirEntry* a = (const DirEntry*)pa;
    const DirEntry* b = (const DirEntry*)pb;
    size_t m = a->len < b->len ? a->len : b->len;
    int c = m == 0 ? 0 : memcmp(a->name, b->name, m);
    if (c != 0) return c;
    if (a->len != b->len) return a->len < b->len ? -1 : 1;
    return 0;
}

static bool dirlist_push(DirList* dl, DirEntry e) {
    if (dl->len == dl->cap) {
        size_t ncap = dl->cap == 0 ? 8u : dl->cap * 2u;
        DirEntry* ni = (DirEntry*)realloc(dl->items, ncap * sizeof(DirEntry));
        if (ni == NULL) return false;
        dl->items = ni;
        dl->cap = ncap;
    }
    dl->items[dl->len++] = e;
    return true;
}

#if defined(_WIN32)

/* Lists `dir` (UTF-8) via FindFirstFileExW; reparse points become plain
 * entries without identity resolution.  Hidden / system entries are
 * naturally included; "." / ".." are skipped (contract 5.9). */
static JResult fs_list_dir_entries(const char* dir, size_t len,
                                   DirList* out) {
    wchar_t* wdir = NULL;
    wchar_t* wpat = NULL;
    size_t dlen;
    HANDLE find;
    WIN32_FIND_DATAW fd;
    DirList dl;
    JResult rc = JR_OK;
    memset(&dl, 0, sizeof(dl));
    dlen = strip_trailing_seps(dir, len);
    wdir = fs_win_utf8_to_wide(dir, dlen);
    if (wdir == NULL) return JR_ERR_INVALID_UTF8;
    {
        size_t wl = wcslen(wdir);
        wpat = (wchar_t*)malloc((wl + 3u) * sizeof(wchar_t));
        if (wpat == NULL) j_rt_oom();
        memcpy(wpat, wdir, wl * sizeof(wchar_t));
        wpat[wl] = L'\\';
        wpat[wl + 1] = L'*';
        wpat[wl + 2] = L'\0';
    }
    find = FindFirstFileExW(wpat, FindExInfoBasic, &fd,
                            FindExSearchNameMatch, NULL,
                            FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE) {
        free(wdir);
        free(wpat);
        return JR_ERR_IO;
    }
    for (;;) {
        if (!(fd.cFileName[0] == L'.' &&
              (fd.cFileName[1] == L'\0' ||
               (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))) {
            DirEntry e;
            memset(&e, 0, sizeof(e));
            e.name = fs_win_wide_to_utf8(fd.cFileName,
                                         (int)wcslen(fd.cFileName));
            if (e.name == NULL) {
                rc = JR_ERR_INVALID_UTF8;
                break;
            }
            e.len = strlen(e.name);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                e.is_real_dir = 0; /* link / junction: output, never descend */
            } else if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                /* Classification only: the directory attribute is enough.
                 * The OS identity is resolved lazily (fs_dir_identity) by
                 * walk_collect after may_descend, or by copy_tree before its
                 * visited-set checks.  Listing must never open a child
                 * directory: a DACL that allows enumeration but denies even
                 * FILE_READ_ATTRIBUTES (e.g. C:\System Volume Information)
                 * must not fail walk(root, 0/1) (t11 R-F1b). */
                e.is_real_dir = 1;
                e.ident_ok = 0;
            }
            if (!dirlist_push(&dl, e)) {
                free(e.name);
                rc = JR_ERR_IO;
                break;
            }
        }
        if (!FindNextFileW(find, &fd)) {
            if (GetLastError() == ERROR_NO_MORE_FILES) break;
            rc = JR_ERR_IO;
            break;
        }
    }
    FindClose(find);
    free(wdir);
    free(wpat);
    if (rc != JR_OK) {
        dirlist_free(&dl);
        return rc;
    }
    qsort(dl.items, dl.len, sizeof(DirEntry), direntry_cmp);
    *out = dl;
    return JR_OK;
}

#else /* POSIX */

/* lstat per entry (the contract's "lstat / directory attributes" rule;
 * entry targets are never stat'ed, so dangling links list fine). */
static JResult fs_list_dir_entries(const char* dir, size_t len,
                                   DirList* out) {
    char* cdir = NULL;
    DIR* d = NULL;
    struct dirent* de;
    DirList dl;
    JResult rc = JR_OK;
    memset(&dl, 0, sizeof(dl));
    cdir = (char*)malloc(len + 1u);
    if (cdir == NULL) j_rt_oom();
    memcpy(cdir, dir, len);
    cdir[len] = '\0';
    d = opendir(cdir);
    if (d == NULL) {
        free(cdir);
        return errno == ENOENT ? JR_ERR_NOT_FOUND : JR_ERR_IO;
    }
    for (;;) {
        size_t nlen;
        errno = 0;
        de = readdir(d);
        if (de == NULL) {
            if (errno != 0) rc = JR_ERR_IO;
            break;
        }
        nlen = strlen(de->d_name);
        DirEntry e;
        if (nlen == 1 && de->d_name[0] == '.') continue;
        if (nlen == 2 && de->d_name[0] == '.' && de->d_name[1] == '.') {
            continue;
        }
        if (!fs_utf8_valid((const unsigned char*)de->d_name, nlen)) {
            rc = JR_ERR_INVALID_UTF8;
            break;
        }
        memset(&e, 0, sizeof(e));
        e.name = (char*)malloc(nlen + 1u);
        if (e.name == NULL) j_rt_oom();
        memcpy(e.name, de->d_name, nlen);
        e.name[nlen] = '\0';
        e.len = nlen;
        {
            char* child = fs_join_child(dir, len, de->d_name, nlen, NULL);
            FsInfo ci;
            FsStatKind sk;
            if (child == NULL) {
                rc = JR_ERR_IO;
                free(e.name);
                break;
            }
            sk = fs_lstat(child, strlen(child), &ci);
            free(child);
            if (sk != FS_STAT_OK) {
                rc = JR_ERR_IO;
                free(e.name);
                break;
            }
            e.is_real_dir = ci.is_dir;
            /* Identity is NOT recorded here: it is resolved lazily by
             * walk_collect only when the directory is about to be descended
             * (mirrors the Windows deferred identity).  fs_lstat is still
             * needed in this loop to classify real directories. */
            e.ident_ok = 0;
        }
        if (!dirlist_push(&dl, e)) {
            free(e.name);
            rc = JR_ERR_IO;
            break;
        }
    }
    closedir(d);
    free(cdir);
    if (rc != JR_OK) {
        dirlist_free(&dl);
        return rc;
    }
    qsort(dl.items, dl.len, sizeof(DirEntry), direntry_cmp);
    *out = dl;
    return JR_OK;
}

#endif /* platform */

/* ------------------------------------------------------------------ */
/* walk (contract 5.9)                                                */
/* ------------------------------------------------------------------ */

typedef struct WalkFrame {
    char* dir;            /* directory path as constructed (malloc) */
    size_t dir_len;
    char* rel;            /* relative-to-root text (malloc, never NULL) */
    size_t rel_len;
    int depth;            /* depth of this directory (root = 0) */
    DirList entries;
    size_t cursor;
} WalkFrame;

static void walkframe_free(WalkFrame* f) {
    free(f->dir);
    free(f->rel);
    dirlist_free(&f->entries);
    memset(f, 0, sizeof(*f));
}

/* rel = parent_rel + separator + name (or just name at the root). */
static char* walk_rel_child(const char* rel, size_t rel_len,
                            const char* name, size_t nlen, size_t* out_len) {
    size_t base = rel_len == 0 ? 0u : rel_len + 1u;
    char* out = (char*)malloc(base + nlen + 1u);
    if (out == NULL) return NULL;
    if (rel_len > 0) {
        memcpy(out, rel, rel_len);
        out[rel_len] = FS_PATH_SEP;
    }
    memcpy(out + base, name, nlen);
    out[base + nlen] = '\0';
    if (out_len != NULL) *out_len = base + nlen;
    return out;
}

static JResult walk_push_string(JState* s, JValue arr, const char* bytes,
                                size_t len) {
    JValue str = j_value_null();
    JResult rc = j_string_new(s, bytes, len, &str);
    if (rc != JR_OK) return rc;
    j_array_push(s, arr, str);
    return JR_OK;
}

static JResult walk_collect(JState* s, JValue arr, const char* root,
                            size_t root_len, int64_t max_depth) {
    WalkFrame* stack = NULL;
    size_t slen = 0;
    size_t scap = 0;
    IdentSet visited;
    size_t out_count = 0;
    JResult rc = JR_OK;
    FsInfo ri;
    WalkFrame f0;

    if (!identset_init(&visited, 1u)) return JR_ERR_IO;
    /* Root classification: follow the symlink (contract 5.9 root rule). */
    {
        FsStatKind sk = fs_stat_follow(root, root_len, &ri);
        if (sk == FS_STAT_MISSING) {
            identset_free(&visited);
            return JR_ERR_NOT_FOUND;
        }
        if (sk != FS_STAT_OK) {
            identset_free(&visited);
            return JR_ERR_IO;
        }
        if (!ri.is_dir) {
            identset_free(&visited);
            return JR_ERR_BAD_ARG;
        }
    }
    if (!identset_add(&visited, ri.ident)) {
        identset_free(&visited);
        return JR_ERR_IO;
    }
    memset(&f0, 0, sizeof(f0));
    f0.dir = (char*)malloc(root_len + 1u);
    if (f0.dir == NULL) {
        identset_free(&visited);
        return JR_ERR_IO;
    }
    memcpy(f0.dir, root, root_len);
    f0.dir[root_len] = '\0';
    f0.dir_len = root_len;
    f0.rel = (char*)calloc(1u, 1u);
    if (f0.rel == NULL) j_rt_oom();
    f0.rel_len = 0;
    f0.depth = 0;
    rc = fs_list_dir_entries(root, root_len, &f0.entries);
    if (rc != JR_OK) {
        walkframe_free(&f0);
        identset_free(&visited);
        return rc;
    }
    {
        size_t ncap = 16u;
        WalkFrame* ns = (WalkFrame*)malloc(ncap * sizeof(WalkFrame));
        if (ns == NULL) {
            walkframe_free(&f0);
            identset_free(&visited);
            return JR_ERR_IO;
        }
        stack = ns;
        scap = ncap;
    }
    stack[slen++] = f0;
    while (slen > 0 && rc == JR_OK) {
        WalkFrame* f = &stack[slen - 1];
        DirEntry* e;
        int child_depth;
        int visible;
        char* rel = NULL;
        size_t rel_len = 0;
        if (f->cursor >= f->entries.len) {
            walkframe_free(f);
            --slen;
            continue;
        }
        e = &f->entries.items[f->cursor++];
        child_depth = f->depth + 1;
        if (max_depth < 0 && child_depth > (int)J_FS_WALK_MAX_DEPTH) {
            /* contract 5.9: with max_depth = -1 no entry deeper than the
             * hard cap (256; root = 0) may be emitted: whole call fails. */
            rc = JR_ERR_RANGE;
            break;
        }
        visible = max_depth < 0 || child_depth <= (int)max_depth;
        if (!visible) {
            continue; /* deeper than an explicit max_depth: not visited */
        }
        rel = walk_rel_child(f->rel, f->rel_len, e->name, e->len, &rel_len);
        if (rel == NULL) {
            rc = JR_ERR_IO;
            break;
        }
        out_count++;
        if (out_count > (size_t)J_FS_WALK_MAX_ENTRIES) {
            rc = JR_ERR_RANGE;
            free(rel);
            break;
        }
        rc = walk_push_string(s, arr, rel, rel_len);
        if (rc != JR_OK) {
            free(rel);
            break;
        }
        if (e->is_real_dir) {
            /* Contract 5.9: a directory entry at depth == max_depth is
             * emitted but NOT listed ("深度可等于 max_depth 的目录条目被
             * 输出但不下降").  Only child_depth < max_depth descends; with
             * max_depth == -1 the hard 256 cap is the only bound. */
            int may_descend = max_depth < 0
                                  ? 1
                                  : child_depth < (int)max_depth;
            if (may_descend) {
                char* child = fs_join_child(f->dir, f->dir_len,
                                            e->name, e->len, NULL);
                FsIdent cid;
                JResult idrc;
                DirList cl;
                WalkFrame nf;
                if (child == NULL) {
                    rc = JR_ERR_IO;
                    free(rel);
                    break;
                }
                /* R-F1b: resolve the directory identity ONLY now, after the
                 * may_descend decision.  A boundary-depth directory is never
                 * opened.  Failure to resolve an identity for a directory
                 * that must be listed is a descent/listing failure -> IO. */
                if (e->ident_ok) {
                    cid = e->ident;
                } else {
                    idrc = fs_dir_identity(child, strlen(child), &cid);
                    if (idrc != JR_OK) {
                        free(child);
                        free(rel);
                        rc = JR_ERR_IO;
                        break;
                    }
                    e->ident = cid;
                    e->ident_ok = 1;
                }
                if (identset_contains(&visited, cid)) {
                    /* Identity already visited: output the entry, do not
                     * descend (cycle protection, contract 5.9). */
                    free(child);
                    free(rel);
                    continue;
                }
                memset(&nf, 0, sizeof(nf));
                rc = fs_list_dir_entries(child, strlen(child), &cl);
                if (rc != JR_OK) {
                    free(child);
                    free(rel);
                    if (rc == JR_ERR_NOT_FOUND) rc = JR_ERR_IO;
                    break;
                }
                if (!identset_add(&visited, cid)) {
                    dirlist_free(&cl);
                    free(child);
                    rc = JR_ERR_IO;
                    free(rel);
                    break;
                }
                nf.dir = child;
                nf.dir_len = strlen(child);
                nf.rel = rel; /* ownership moves into the frame */
                nf.rel_len = rel_len;
                nf.depth = child_depth;
                nf.entries = cl;
                nf.cursor = 0;
                rel = NULL;
                if (slen == scap) {
                    size_t ncap = scap * 2u;
                    WalkFrame* ns =
                        (WalkFrame*)realloc(stack, ncap * sizeof(WalkFrame));
                    if (ns == NULL) {
                        walkframe_free(&nf);
                        rc = JR_ERR_IO;
                        break;
                    }
                    stack = ns;
                    scap = ncap;
                }
                stack[slen++] = nf;
                continue;
            }
        }
        free(rel);
    }
    while (slen > 0) {
        walkframe_free(&stack[slen - 1]);
        --slen;
    }
    free(stack);
    identset_free(&visited);
    return rc;
}

JResult rtf_fs_walk(JState* s, const char* root, size_t root_len,
                    int64_t max_depth, JValue* out) {
    JValue arr;
    size_t mark;
    JResult rc;
    if (!rtf_fs_text_ok(root, root_len)) return JR_ERR_BAD_ARG;
    if (max_depth < -1 || max_depth > (int64_t)J_FS_WALK_MAX_DEPTH) {
        return JR_ERR_BAD_ARG;
    }
    mark = j_root_mark(s);
    arr = j_array_new(s);
    j_root_push(s, &arr);
    rc = walk_collect(s, arr, root, root_len, max_depth);
    j_root_restore(s, mark);
    if (rc != JR_OK) return rc;
    *out = arr;
    return JR_OK;
}

/* ------------------------------------------------------------------ */
/* Atomic file copy through a staging file (contract 5.10)            */
/* ------------------------------------------------------------------ */

/* Parent-directory text of `path` ("." when there is no separator). */
static char* fs_parent_text(const char* path, size_t len) {
    size_t i = len;
    char* out;
    while (i > 0 && path[i - 1] != '/' && path[i - 1] != '\\') --i;
    if (i == 0) {
        out = (char*)malloc(2u);
        if (out == NULL) j_rt_oom();
        out[0] = '.';
        out[1] = '\0';
        return out;
    }
    out = (char*)malloc(i + 1u);
    if (out == NULL) j_rt_oom();
    memcpy(out, path, i);
    out[i] = '\0';
    return out;
}

/* Parent must exist and be a directory (contract 5.10 / 5.11). */
static JResult fs_check_parent(const char* path, size_t len) {
    char* parent = fs_parent_text(path, len);
    size_t plen;
    FsInfo pi;
    FsStatKind sk;
    /* fs_parent_text keeps one trailing separator ("dir/"); stat'ing a
     * FILE parent with that trailing separator yields ERROR_DIRECTORY,
     * so strip it (root forms "C:\", "/", "\" stay intact) — the parent
     * check then sees the file and maps to bad-arg per contract 5.10. */
    plen = strlen(parent);
    while (plen > 1u && (parent[plen - 1] == '/' || parent[plen - 1] == '\\')) {
        if (plen == 3u && parent[1] == ':') break; /* "C:\" drive root */
        if (plen == 1u) break;                     /* "/" or "\" root */
        --plen;
    }
    parent[plen] = '\0';
    sk = fs_stat_follow(parent, plen, &pi);
    free(parent);
    if (sk == FS_STAT_MISSING) return JR_ERR_NOT_FOUND;
    if (sk != FS_STAT_OK) return JR_ERR_IO;
    if (!pi.is_dir) return JR_ERR_BAD_ARG;
    return JR_OK;
}

/* 64-bit OS entropy.  Windows rand_s (RtlGenRandom); POSIX /dev/urandom. */
static JResult fs_entropy64(uint64_t* out) {
#if defined(_WIN32)
    unsigned int v0 = 0;
    unsigned int v1 = 0;
    rand_s(&v0);
    rand_s(&v1);
    *out = ((uint64_t)v0 << 32) | (uint64_t)v1;
    return JR_OK;
#else
    char buf[8];
    size_t got = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return JR_ERR_IO;
    while (got < sizeof(buf)) {
        ssize_t n = read(fd, buf + got, sizeof(buf) - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return JR_ERR_IO;
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (got != sizeof(buf)) return JR_ERR_IO;
    memcpy(out, buf, sizeof(buf));
    return JR_OK;
#endif
}

/* 16 lowercase hex digits (contract 5.8 naming). */
static void fs_hex16(char* out, uint64_t v) {
    static const char digits[] = "0123456789abcdef";
    int i;
    for (i = 15; i >= 0; --i) {
        out[i] = digits[(int)(v & 0xFu)];
        v >>= 4;
    }
}

#if defined(_WIN32)

typedef struct FsSrcFile {
    HANDLE h;
} FsSrcFile;

static JResult fs_src_open(const char* path, size_t len, FsSrcFile* src) {
    wchar_t* wp = fs_win_utf8_to_wide(path, len);
    if (wp == NULL) return JR_ERR_IO;
    src->h = CreateFileW(wp, GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wp);
    if (src->h == INVALID_HANDLE_VALUE) {
        src->h = NULL;
        return JR_ERR_IO;
    }
    return JR_OK;
}

static JResult fs_src_read(FsSrcFile* src, unsigned char* buf, size_t cap,
                           size_t* got) {
    DWORD n = 0;
    if (cap > 0x40000000u) cap = 0x40000000u;
    if (!ReadFile(src->h, buf, (DWORD)cap, &n, NULL)) return JR_ERR_IO;
    *got = (size_t)n;
    return JR_OK;
}

static void fs_src_close(FsSrcFile* src) {
    if (src->h != NULL) CloseHandle(src->h);
    src->h = NULL;
}

typedef struct FsStaging {
    HANDLE h;
    char* path;
} FsStaging;

/* Exclusive staging file inside `dir`; fresh random suffix on collision
 * (16 attempts), any other failure is JR_ERR_IO. */
static JResult fs_staging_create(const char* dir, size_t dlen,
                                 FsStaging* st) {
    int attempt;
    memset(st, 0, sizeof(*st));
    for (attempt = 0; attempt < 16; ++attempt) {
        uint64_t rnd = 0;
        char hex[16];
        char* full;
        size_t flen;
        wchar_t* wfull;
        HANDLE h;
        if (fs_entropy64(&rnd) != JR_OK) return JR_ERR_IO;
        fs_hex16(hex, rnd);
        {
            size_t pl = strip_trailing_seps(dir, dlen);
            full = (char*)malloc(pl + 1u + 11u + 16u + 1u);
            if (full == NULL) j_rt_oom();
            memcpy(full, dir, pl);
            flen = pl;
            full[flen++] = FS_PATH_SEP;
            memcpy(full + flen, "~jadeer_cp_", 11u);
            flen += 11u;
            memcpy(full + flen, hex, 16u);
            flen += 16u;
            full[flen] = '\0';
        }
        wfull = fs_win_utf8_to_wide(full, flen);
        if (wfull == NULL) {
            free(full);
            return JR_ERR_IO;
        }
        h = CreateFileW(wfull, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        free(wfull);
        if (h != INVALID_HANDLE_VALUE) {
            st->h = h;
            st->path = full;
            return JR_OK;
        }
        if (GetLastError() != ERROR_FILE_EXISTS) {
            free(full);
            return JR_ERR_IO;
        }
        free(full);
    }
    return JR_ERR_IO;
}

static JResult fs_staging_write(FsStaging* st, const unsigned char* buf,
                                size_t len) {
    size_t off = 0;
    while (off < len) {
        DWORD n = 0;
        DWORD chunk = (len - off > 0x40000000u) ? 0x40000000u
                                                : (DWORD)(len - off);
        if (!WriteFile(st->h, buf + off, chunk, &n, NULL)) return JR_ERR_IO;
        off += (size_t)n;
    }
    return JR_OK;
}

static void fs_staging_close(FsStaging* st) {
    if (st->h != NULL) CloseHandle(st->h);
    st->h = NULL;
}

static void fs_staging_discard(FsStaging* st) {
    if (st->h != NULL) {
        CloseHandle(st->h);
        st->h = NULL;
    }
    if (st->path != NULL) {
        wchar_t* wp = fs_win_utf8_to_wide(st->path, strlen(st->path));
        if (wp != NULL) {
            DeleteFileW(wp);
            free(wp);
        }
        free(st->path);
        st->path = NULL;
    }
}

/* MoveFileExW(REPLACE_EXISTING): the atomic replace of the target entry. */
static JResult fs_atomic_replace(const FsStaging* st, const char* to,
                                 size_t to_len) {
    wchar_t* wto = fs_win_utf8_to_wide(to, to_len);
    wchar_t* wsrc;
    JResult rc = JR_OK;
    if (wto == NULL) return JR_ERR_IO;
    wsrc = fs_win_utf8_to_wide(st->path, strlen(st->path));
    if (wsrc == NULL) {
        free(wto);
        return JR_ERR_IO;
    }
    if (!MoveFileExW(wsrc, wto, MOVEFILE_REPLACE_EXISTING)) rc = JR_ERR_IO;
    free(wsrc);
    free(wto);
    return rc;
}

#else /* POSIX */

typedef struct FsSrcFile {
    int fd;
} FsSrcFile;

static JResult fs_src_open(const char* path, size_t len, FsSrcFile* src) {
    char* cpath = (char*)malloc(len + 1u);
    if (cpath == NULL) j_rt_oom();
    memcpy(cpath, path, len);
    cpath[len] = '\0';
    src->fd = open(cpath, O_RDONLY);
    free(cpath);
    if (src->fd < 0) {
        src->fd = -1;
        return JR_ERR_IO;
    }
    return JR_OK;
}

static JResult fs_src_read(FsSrcFile* src, unsigned char* buf, size_t cap,
                           size_t* got) {
    ssize_t n;
    *got = 0;
    do {
        n = read(src->fd, buf, cap);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return JR_ERR_IO;
    *got = (size_t)n;
    return JR_OK;
}

static void fs_src_close(FsSrcFile* src) {
    if (src->fd >= 0) close(src->fd);
    src->fd = -1;
}

typedef struct FsStaging {
    int fd;
    char* path;
} FsStaging;

static JResult fs_staging_create(const char* dir, size_t dlen,
                                 FsStaging* st) {
    int attempt;
    memset(st, 0, sizeof(*st));
    st->fd = -1;
    for (attempt = 0; attempt < 16; ++attempt) {
        uint64_t rnd = 0;
        char hex[16];
        char* full;
        size_t pl;
        int fd;
        if (fs_entropy64(&rnd) != JR_OK) return JR_ERR_IO;
        fs_hex16(hex, rnd);
        pl = strip_trailing_seps(dir, dlen);
        full = (char*)malloc(pl + 1u + 11u + 16u + 1u);
        if (full == NULL) j_rt_oom();
        memcpy(full, dir, pl);
        {
            size_t flen = pl;
            full[flen++] = '/';
            memcpy(full + flen, "~jadeer_cp_", 11u);
            flen += 11u;
            memcpy(full + flen, hex, 16u);
            flen += 16u;
            full[flen] = '\0';
        }
        /* Default creation mode 0666; umask applies (contract 5.10). */
        fd = open(full, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd >= 0) {
            st->fd = fd;
            st->path = full;
            return JR_OK;
        }
        if (errno != EEXIST) {
            free(full);
            return JR_ERR_IO;
        }
        free(full);
    }
    return JR_ERR_IO;
}

static JResult fs_staging_write(FsStaging* st, const unsigned char* buf,
                                size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(st->fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return JR_ERR_IO;
        }
        off += (size_t)n;
    }
    return JR_OK;
}

static void fs_staging_close(FsStaging* st) {
    if (st->fd >= 0) close(st->fd);
    st->fd = -1;
}

static void fs_staging_discard(FsStaging* st) {
    if (st->fd >= 0) {
        close(st->fd);
        st->fd = -1;
    }
    if (st->path != NULL) {
        (void)unlink(st->path);
        free(st->path);
        st->path = NULL;
    }
}

/* POSIX rename: the atomic replace of the target entry. */
static JResult fs_atomic_replace(const FsStaging* st, const char* to,
                                 size_t to_len) {
    char* cto = (char*)malloc(to_len + 1u);
    JResult rc = JR_OK;
    if (cto == NULL) j_rt_oom();
    memcpy(cto, to, to_len);
    cto[to_len] = '\0';
    if (rename(st->path, cto) != 0) rc = JR_ERR_IO;
    free(cto);
    return rc;
}

#endif /* platform */

/* Copies `from` -> staging inside to's directory, then atomically renames
 * onto `to`.  Any failure leaves the target entry untouched and removes
 * the staging file (contract 5.10 failure guarantee). */
static JResult fs_copy_via_staging(const char* from, size_t from_len,
                                   const char* to, size_t to_len) {
    char* parent = NULL;
    size_t plen = 0;
    FsSrcFile src;
    FsStaging st;
    unsigned char* buf = NULL;
    JResult rc;
    memset(&src, 0, sizeof(src));
    memset(&st, 0, sizeof(st));
    parent = fs_parent_text(to, to_len);
    if (parent == NULL) return JR_ERR_IO;
    plen = strlen(parent);
    rc = fs_staging_create(parent, plen, &st);
    free(parent);
    if (rc != JR_OK) return rc;
    rc = fs_src_open(from, from_len, &src);
    if (rc != JR_OK) {
        fs_staging_discard(&st);
        return rc;
    }
    buf = (unsigned char*)malloc(65536u);
    if (buf == NULL) j_rt_oom();
    for (;;) {
        size_t got = 0;
        rc = fs_src_read(&src, buf, 65536u, &got);
        if (rc != JR_OK) break;
        if (got == 0) {
            rc = JR_OK;
            break;
        }
        rc = fs_staging_write(&st, buf, got);
        if (rc != JR_OK) break;
    }
    free(buf);
    fs_src_close(&src);
    if (rc != JR_OK) {
        fs_staging_discard(&st);
        return rc;
    }
    fs_staging_close(&st);
    rc = fs_atomic_replace(&st, to, to_len);
    if (rc != JR_OK) {
        fs_staging_discard(&st);
        return rc;
    }
    free(st.path);
    st.path = NULL;
    return JR_OK;
}

JResult rtf_fs_copy_file(JState* s, const char* from, size_t from_len,
                         const char* to, size_t to_len, int overwrite) {
    FsInfo fi;
    FsInfo ti;
    FsInfo ri;
    FsStatKind sk;
    (void)s;
    if (!rtf_fs_text_ok(from, from_len) || !rtf_fs_text_ok(to, to_len)) {
        return JR_ERR_BAD_ARG;
    }
    /* Source: follow links; must exist and be a regular file. */
    sk = fs_stat_follow(from, from_len, &fi);
    if (sk == FS_STAT_MISSING) return JR_ERR_NOT_FOUND;
    if (sk != FS_STAT_OK) return JR_ERR_IO;
    if (!fi.is_regular) return JR_ERR_BAD_ARG;
    /* Target existence by directory entry (lstat semantics, ENOENT only). */
    sk = fs_lstat(to, to_len, &ti);
    if (sk == FS_STAT_ERROR) return JR_ERR_IO;
    if (sk == FS_STAT_OK) {
        FsStatKind rk = fs_stat_follow(to, to_len, &ri);
        if (rk != FS_STAT_OK) {
            /* Exists as an entry but does not resolve: dangling link ->
             * bad-arg (contract 5.10 dangling-link rule). */
            return JR_ERR_BAD_ARG;
        }
        /* Same file identity (hardlink / symlink-to-source / same text /
         * case variant): a no-op whatever overwrite says. */
        if (ident_eq(ri.ident, fi.ident)) return JR_OK;
        if (ri.is_dir || !ri.is_regular) return JR_ERR_BAD_ARG;
        if (!overwrite) return JR_ERR_BAD_ARG;
        return fs_copy_via_staging(from, from_len, to, to_len);
    }
    /* Target absent: the parent must exist and be a directory. */
    {
        JResult rc = fs_check_parent(to, to_len);
        if (rc != JR_OK) return rc;
    }
    return fs_copy_via_staging(from, from_len, to, to_len);
}

/* ------------------------------------------------------------------ */
/* realpath + lexical absolute path (contract 5.11 containment)       */
/* ------------------------------------------------------------------ */

#if defined(_WIN32)

/* Canonical real path of an existing entry; strips the "\\?\" /
 * "\\?\UNC\" device prefixes.  NULL on failure (caller -> JR_ERR_IO). */
static char* fs_realpath_any(const char* path, size_t len, size_t* out_len) {
    wchar_t* wp = fs_win_utf8_to_wide(path, len);
    wchar_t* wfinal = NULL;
    DWORD n;
    char* out = NULL;
    if (wp == NULL) return NULL;
    {
        HANDLE h = fs_open_path(wp, 1);
        free(wp);
        if (h == INVALID_HANDLE_VALUE) return NULL;
        n = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED);
        if (n > 0) {
            wfinal = (wchar_t*)malloc(((size_t)n + 1u) * sizeof(wchar_t));
            if (wfinal == NULL) j_rt_oom();
            if (GetFinalPathNameByHandleW(h, wfinal, n,
                                          FILE_NAME_NORMALIZED) > 0) {
                wchar_t* cur = wfinal;
                if (cur[0] == L'\\' && cur[1] == L'\\' && cur[2] == L'?' &&
                    cur[3] == L'\\') {
                    cur += 4;
                    if (cur[0] == L'U' && cur[1] == L'N' && cur[2] == L'C' &&
                        cur[3] == L'\\') {
                        out = fs_win_wide_to_utf8(cur + 3,
                                                  (int)wcslen(cur + 3));
                    } else {
                        out = fs_win_wide_to_utf8(cur, (int)wcslen(cur));
                    }
                } else {
                    out = fs_win_wide_to_utf8(cur, (int)wcslen(cur));
                }
            }
            free(wfinal);
        }
        CloseHandle(h);
    }
    if (out != NULL && out_len != NULL) *out_len = strlen(out);
    return out;
}

#else

static char* fs_realpath_any(const char* path, size_t len, size_t* out_len) {
    char* cpath = (char*)malloc(len + 1u);
    char* res;
    if (cpath == NULL) j_rt_oom();
    memcpy(cpath, path, len);
    cpath[len] = '\0';
    res = realpath(cpath, NULL);
    free(cpath);
    if (res == NULL) return NULL;
    if (out_len != NULL) *out_len = strlen(res);
    return res;
}

#endif

/* Absolute lexical path of a possibly missing text: realpath of the
 * longest existing prefix + the lexical remainder, dot-resolved through
 * the std.path normalize rules.  NULL on failure. */
static char* fs_lexical_abs(const char* path, size_t len, size_t* out_len) {
    char* work = NULL;
    char* prefix_real = NULL;
    size_t prefix_real_len = 0;
    const char* rest = NULL;
    size_t rest_len = 0;
    char* joined = NULL;
    char* out = NULL;
    size_t cut;
    work = (char*)malloc(len + 1u);
    if (work == NULL) j_rt_oom();
    memcpy(work, path, len);
    work[len] = '\0';
    cut = len;
    for (;;) {
        size_t wlen = strlen(work);
        FsInfo info;
        FsStatKind sk = fs_lstat(work, wlen, &info);
        if (sk == FS_STAT_OK) {
            prefix_real = fs_realpath_any(work, wlen, &prefix_real_len);
            rest = path + wlen;
            rest_len = len - wlen;
            break;
        }
        if (sk == FS_STAT_ERROR) {
            free(work);
            return NULL;
        }
        /* Missing: strip one trailing component.  Trailing separators are
         * dropped together with the component (otherwise a text ending
         * in a separator would not shorten and the loop would spin);
         * a root form ("/", "C:\", "\\") survives as the lstat prefix. */
        cut = wlen;
        while (cut > 0 && (work[cut - 1] == '/' || work[cut - 1] == '\\')) {
            --cut;
        }
        while (cut > 0 && work[cut - 1] != '/' && work[cut - 1] != '\\') {
            --cut;
        }
        if (cut == 0) {
            /* A bare relative name: the existing prefix is the cwd. */
            prefix_real = fs_realpath_any(".", 1u, &prefix_real_len);
            rest = path;
            rest_len = len;
            break;
        }
        work[cut] = '\0'; /* keep the trailing separator in `work` */
    }
    free(work);
    if (prefix_real == NULL) return NULL;
    {
        size_t jlen = prefix_real_len + 1u + rest_len;
        joined = (char*)malloc(jlen + 1u);
        if (joined == NULL) j_rt_oom();
        memcpy(joined, prefix_real, prefix_real_len);
        joined[prefix_real_len] = FS_PATH_SEP;
        memcpy(joined + prefix_real_len + 1u, rest, rest_len);
        joined[jlen] = '\0';
    }
    {
        size_t nl = 0;
        JResult rc = rtf_path_normalize(FS_FAMILY, joined,
                                        prefix_real_len + 1u + rest_len,
                                        &out, &nl);
        free(joined);
        free(prefix_real);
        if (rc != JR_OK) return NULL;
        if (out_len != NULL) *out_len = nl;
        return out;
    }
}

/* ASCII case fold on Windows, exact bytes on POSIX (contract 5.11). */
static bool fs_same_real_text(const char* a, size_t al, const char* b,
                              size_t bl) {
    if (al != bl) return false;
#if defined(_WIN32)
    {
        size_t i;
        for (i = 0; i < al; ++i) {
            char ca = a[i];
            char cb = b[i];
            if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
            if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
            if (ca != cb) return false;
        }
        return true;
    }
#else
    return memcmp(a, b, al) == 0;
#endif
}

/* True when `inner` is strictly inside `outer` (component boundary). */
static bool fs_contains(const char* outer, size_t ol, const char* inner,
                        size_t il) {
    size_t ol2 = strip_trailing_seps(outer, ol);
    if (il <= ol2) return false;
#if defined(_WIN32)
    /* contract 5.11: the containment compare folds ASCII case on Windows. */
    if (!fs_same_real_text(outer, ol2, inner, ol2)) return false;
#else
    if (memcmp(outer, inner, ol2) != 0) return false;
#endif
    return inner[ol2] == '/' || inner[ol2] == '\\';
}

/* ------------------------------------------------------------------ */
/* copy_tree (contract 5.11)                                          */
/* ------------------------------------------------------------------ */

typedef struct CopyFrame {
    char* src;            /* source directory path (malloc) */
    size_t src_len;
    char* rel;            /* relative-to-from text (malloc) */
    size_t rel_len;
    int depth;
    DirList entries;
    size_t cursor;
} CopyFrame;

static void copyframe_free(CopyFrame* f) {
    free(f->src);
    free(f->rel);
    dirlist_free(&f->entries);
    memset(f, 0, sizeof(*f));
}

static JResult copy_push_frame(CopyFrame** stack, size_t* slen,
                               size_t* scap, CopyFrame f) {
    if (*slen == *scap) {
        size_t ncap = *scap == 0 ? 16u : *scap * 2u;
        CopyFrame* ns = (CopyFrame*)realloc(*stack, ncap * sizeof(CopyFrame));
        if (ns == NULL) return JR_ERR_IO;
        *stack = ns;
        *scap = ncap;
    }
    (*stack)[(*slen)++] = f;
    return JR_OK;
}

/* Target text = to + separator + rel (rel empty -> to itself). */
static char* copy_target_text(const char* to, size_t to_len,
                              const char* rel, size_t rel_len,
                              size_t* out_len) {
    size_t base;
    char* out;
    if (rel_len == 0) {
        out = (char*)malloc(to_len + 1u);
        if (out == NULL) j_rt_oom();
        memcpy(out, to, to_len);
        out[to_len] = '\0';
        *out_len = to_len;
        return out;
    }
    to_len = strip_trailing_seps(to, to_len);
    base = to_len + 1u;
    out = (char*)malloc(base + rel_len + 1u);
    if (out == NULL) j_rt_oom();
    memcpy(out, to, to_len);
    out[to_len] = FS_PATH_SEP;
    memcpy(out + base, rel, rel_len);
    out[base + rel_len] = '\0';
    *out_len = base + rel_len;
    return out;
}

#if defined(_WIN32)
static JResult fs_mkdir_default(const char* path, size_t len) {
    wchar_t* wp = fs_win_utf8_to_wide(path, len);
    if (wp == NULL) return JR_ERR_INVALID_UTF8;
    if (!CreateDirectoryW(wp, NULL)) {
        free(wp);
        return JR_ERR_IO;
    }
    free(wp);
    return JR_OK;
}
#else
static JResult fs_mkdir_default(const char* path, size_t len) {
    char* cpath = (char*)malloc(len + 1u);
    if (cpath == NULL) j_rt_oom();
    memcpy(cpath, path, len);
    cpath[len] = '\0';
    if (mkdir(cpath, 0777) != 0) {
        free(cpath);
        return JR_ERR_IO;
    }
    free(cpath);
    return JR_OK;
}
#endif

JResult rtf_fs_copy_tree(JState* s, const char* from, size_t from_len,
                         const char* to, size_t to_len, int overwrite) {
    FsInfo fi;
    FsInfo ti;
    FsStatKind sk;
    int to_exists;
    char* from_real = NULL;
    char* to_real = NULL;
    size_t from_real_len = 0;
    size_t to_real_len = 0;
    IdentSet visited;
    CopyFrame* stack = NULL;
    size_t slen = 0;
    size_t scap = 0;
    size_t visited_count = 0;
    JResult rc = JR_OK;
    CopyFrame f0;

    (void)s;
    if (!rtf_fs_text_ok(from, from_len) || !rtf_fs_text_ok(to, to_len)) {
        return JR_ERR_BAD_ARG;
    }
    if (!identset_init(&visited, 1u)) return JR_ERR_IO;

    /* Source must exist and be a directory (follows links). */
    sk = fs_stat_follow(from, from_len, &fi);
    if (sk == FS_STAT_MISSING) {
        identset_free(&visited);
        return JR_ERR_NOT_FOUND;
    }
    if (sk != FS_STAT_OK) {
        identset_free(&visited);
        return JR_ERR_IO;
    }
    if (!fi.is_dir) {
        identset_free(&visited);
        return JR_ERR_BAD_ARG;
    }
    /* Target root classification (no modification yet). */
    sk = fs_lstat(to, to_len, &ti);
    if (sk == FS_STAT_ERROR) {
        identset_free(&visited);
        return JR_ERR_IO;
    }
    to_exists = sk == FS_STAT_OK;
    if (to_exists && !ti.is_dir) {
        /* file / symlink / junction / dangling reparse -> bad-arg */
        identset_free(&visited);
        return JR_ERR_BAD_ARG;
    }
    /* Same-path / containment decision happens before any modification. */
    from_real = fs_realpath_any(from, from_len, &from_real_len);
    if (from_real == NULL) {
        identset_free(&visited);
        return JR_ERR_IO;
    }
    if (to_exists) {
        to_real = fs_realpath_any(to, to_len, &to_real_len);
    } else {
        to_real = fs_lexical_abs(to, to_len, &to_real_len);
    }
    if (to_real == NULL) {
        free(from_real);
        identset_free(&visited);
        return JR_ERR_IO;
    }
    if (fs_same_real_text(from_real, from_real_len, to_real, to_real_len)) {
        /* Equal roots: a successful no-op; nothing is created. */
        free(from_real);
        free(to_real);
        identset_free(&visited);
        return JR_OK;
    }
    if (fs_contains(from_real, from_real_len, to_real, to_real_len) ||
        fs_contains(to_real, to_real_len, from_real, from_real_len)) {
        free(from_real);
        free(to_real);
        identset_free(&visited);
        return JR_ERR_BAD_ARG;
    }
    free(from_real);
    free(to_real);
    from_real = NULL;
    to_real = NULL;
    /* Create the target root (contract 5.11 target root, after the
     * containment decision). */
    if (!to_exists) {
        JResult prc = fs_check_parent(to, to_len);
        if (prc != JR_OK) {
            identset_free(&visited);
            return prc;
        }
        prc = fs_mkdir_default(to, to_len);
        if (prc != JR_OK) {
            identset_free(&visited);
            return prc;
        }
    }
    /* The identity visited set starts at the real source root. */
    if (!identset_add(&visited, fi.ident)) {
        identset_free(&visited);
        return JR_ERR_IO;
    }
    memset(&f0, 0, sizeof(f0));
    f0.src = (char*)malloc(from_len + 1u);
    if (f0.src == NULL) {
        identset_free(&visited);
        return JR_ERR_IO;
    }
    memcpy(f0.src, from, from_len);
    f0.src[from_len] = '\0';
    f0.src_len = from_len;
    f0.rel = (char*)calloc(1u, 1u);
    if (f0.rel == NULL) j_rt_oom();
    f0.rel_len = 0;
    f0.depth = 0;
    rc = fs_list_dir_entries(from, from_len, &f0.entries);
    if (rc != JR_OK) {
        copyframe_free(&f0);
        identset_free(&visited);
        return rc;
    }
    rc = copy_push_frame(&stack, &slen, &scap, f0);
    if (rc != JR_OK) {
        copyframe_free(&f0);
        identset_free(&visited);
        return rc;
    }
    while (slen > 0 && rc == JR_OK) {
        CopyFrame* f = &stack[slen - 1];
        const DirEntry* e;
        char* rel = NULL;
        size_t rel_len = 0;
        char* src_child = NULL;
        size_t src_child_len = 0;
        char* dst = NULL;
        size_t dst_len = 0;
        FsInfo si;
        FsStatKind skk;
        if (f->cursor >= f->entries.len) {
            copyframe_free(f);
            --slen;
            continue;
        }
        e = &f->entries.items[f->cursor++];
        visited_count++;
        if (visited_count > (size_t)J_FS_WALK_MAX_ENTRIES) {
            rc = JR_ERR_RANGE;
            break;
        }
        if (f->depth + 1 > (int)J_FS_WALK_MAX_DEPTH) {
            rc = JR_ERR_RANGE; /* source depth over the hard cap */
            break;
        }
        rel = walk_rel_child(f->rel, f->rel_len, e->name, e->len, &rel_len);
        if (rel == NULL) {
            rc = JR_ERR_IO;
            break;
        }
        src_child = fs_join_child(f->src, f->src_len, e->name, e->len,
                                  &src_child_len);
        if (src_child == NULL) {
            rc = JR_ERR_IO;
            free(rel);
            break;
        }
        dst = copy_target_text(to, to_len, rel, rel_len, &dst_len);
        if (dst == NULL) {
            rc = JR_ERR_IO;
            free(rel);
            free(src_child);
            break;
        }
        /* Re-classify the entry from its own lstat (the lister only
         * promises real-dir vs everything else). */
        skk = fs_lstat(src_child, src_child_len, &si);
        if (skk != FS_STAT_OK) {
            rc = JR_ERR_IO;
        } else if (si.is_dir) {
            FsInfo di;
            FsStatKind dk = fs_lstat(dst, dst_len, &di);
            if (dk == FS_STAT_ERROR) {
                rc = JR_ERR_IO;
            } else if (dk == FS_STAT_OK && !di.is_dir) {
                rc = JR_ERR_BAD_ARG; /* type conflict, even with overwrite */
            } else if (dk == FS_STAT_MISSING) {
                rc = fs_mkdir_default(dst, dst_len);
            }
            if (rc == JR_OK) {
                /* Identity comes from this entry's own lstat (si), taken
                 * above before the visited-set checks: copy_tree descends
                 * every real directory, so it never relies on DirEntry.ident
                 * (which is lazily unresolved for Windows listings). */
                if (identset_contains(&visited, si.ident)) {
                    rc = JR_ERR_IO; /* repeated identity: io, never skip */
                } else {
                    CopyFrame nf;
                    DirList cl;
                    memset(&nf, 0, sizeof(nf));
                    rc = fs_list_dir_entries(src_child, src_child_len, &cl);
                    if (rc == JR_OK) {
                        if (!identset_add(&visited, si.ident)) {
                            dirlist_free(&cl);
                            rc = JR_ERR_IO;
                        } else {
                            nf.src = src_child;
                            src_child = NULL; /* ownership moves */
                            nf.src_len = strlen(nf.src);
                            nf.rel = rel;
                            rel = NULL; /* ownership moves */
                            nf.rel_len = rel_len;
                            nf.depth = f->depth + 1;
                            nf.entries = cl;
                            nf.cursor = 0;
                            rc = copy_push_frame(&stack, &slen, &scap, nf);
                            if (rc != JR_OK) copyframe_free(&nf);
                        }
                    }
                }
            }
        } else if (!si.is_regular) {
            /* symlink / junction / FIFO / socket / device: skipped, but
             * the entry still counts toward the visit budget. */
        } else {
            /* Regular file. */
            FsInfo dgi;
            FsStatKind gk = fs_lstat(dst, dst_len, &dgi);
            if (gk == FS_STAT_ERROR) {
                rc = JR_ERR_IO;
            } else if (gk == FS_STAT_MISSING) {
                rc = fs_copy_via_staging(src_child, src_child_len,
                                         dst, dst_len);
            } else {
                FsInfo dsi;
                FsStatKind rk2 = fs_stat_follow(dst, dst_len, &dsi);
                if (rk2 != FS_STAT_OK) {
                    rc = JR_ERR_BAD_ARG; /* dangling target entry */
                } else if (ident_eq(dsi.ident, si.ident)) {
                    /* same identity: no-op */
                } else if (dsi.is_dir || !dsi.is_regular) {
                    rc = JR_ERR_BAD_ARG;
                } else if (!overwrite) {
                    rc = JR_ERR_BAD_ARG;
                } else {
                    rc = fs_copy_via_staging(src_child, src_child_len,
                                             dst, dst_len);
                }
            }
        }
        free(rel);
        free(src_child);
        free(dst);
    }
    while (slen > 0) {
        copyframe_free(&stack[slen - 1]);
        --slen;
    }
    free(stack);
    identset_free(&visited);
    return rc;
}

/* ------------------------------------------------------------------ */
/* temp_dir / temp_file / temp_directory (contract 5.8)               */
/* ------------------------------------------------------------------ */

#if defined(_WIN32)

static bool fs_ascii_letter(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/* GetTempPathW text, trailing separators trimmed unless the result is a
 * drive root "X:\".  malloc'd UTF-8; NULL on OS / conversion failure. */
static char* fs_temp_dir_text(size_t* out_len, int* utf8_ok) {
    DWORD n = GetTempPathW(0, NULL);
    wchar_t* wbuf;
    char* utf8;
    size_t ulen;
    *utf8_ok = 1;
    if (n == 0) return NULL;
    wbuf = (wchar_t*)malloc(((size_t)n + 1u) * sizeof(wchar_t));
    if (wbuf == NULL) j_rt_oom();
    if (GetTempPathW(n, wbuf) == 0) {
        free(wbuf);
        return NULL;
    }
    utf8 = fs_win_wide_to_utf8(wbuf, (int)wcslen(wbuf));
    free(wbuf);
    if (utf8 == NULL) {
        *utf8_ok = 0; /* wide -> UTF-8 conversion failure (contract 5.8) */
        return NULL;
    }
    ulen = strlen(utf8);
    while (ulen > 0 && (utf8[ulen - 1] == '/' || utf8[ulen - 1] == '\\')) {
        --ulen;
    }
    if (ulen == 2u && utf8[1] == ':' && fs_ascii_letter(utf8[0])) {
        utf8[ulen++] = '\\'; /* keep the "C:\" root form */
    }
    utf8[ulen] = '\0';
    *out_len = ulen;
    return utf8;
}

JResult rtf_fs_temp_dir(JState* s, JValue* out) {
    char* text = NULL;
    size_t tlen = 0;
    int utf8_ok = 1;
    JResult rc;
    JValue str;
    text = fs_temp_dir_text(&tlen, &utf8_ok);
    if (text == NULL) {
        return utf8_ok ? JR_ERR_IO : JR_ERR_INVALID_UTF8;
    }
    rc = j_string_new(s, text, tlen, &str);
    free(text);
    if (rc != JR_OK) return rc;
    *out = str;
    return JR_OK;
}

#else

/* TMPDIR when set and non-empty, else "/tmp"; trailing '/' trimmed unless
 * the result is "/".  malloc'd; NULL with *utf8_ok == 0 marks an invalid
 * UTF-8 TMPDIR (caller -> JR_ERR_INVALID_UTF8), NULL with *utf8_ok != 0
 * marks OOM (aborted inside) - this function returns NULL only for the
 * UTF-8 case since allocation failures abort. */
static char* fs_temp_dir_text(size_t* out_len, int* utf8_ok) {
    const char* env = getenv("TMPDIR");
    const char* src = (env != NULL && env[0] != '\0') ? env : "/tmp";
    size_t n = strlen(src);
    char* out;
    *utf8_ok = 1;
    if (!fs_utf8_valid((const unsigned char*)src, n)) {
        *utf8_ok = 0;
        return NULL;
    }
    out = (char*)malloc(n + 1u);
    if (out == NULL) j_rt_oom();
    memcpy(out, src, n);
    out[n] = '\0';
    while (n > 1u && out[n - 1] == '/') --n;
    out[n] = '\0';
    *out_len = n;
    return out;
}

JResult rtf_fs_temp_dir(JState* s, JValue* out) {
    char* text = NULL;
    size_t tlen = 0;
    int utf8_ok = 1;
    JResult rc;
    JValue str;
    text = fs_temp_dir_text(&tlen, &utf8_ok);
    if (text == NULL) {
        return utf8_ok ? JR_ERR_IO : JR_ERR_INVALID_UTF8;
    }
    rc = j_string_new(s, text, tlen, &str);
    free(text);
    if (rc != JR_OK) return rc;
    *out = str;
    return JR_OK;
}

#endif

/* prefix: non-empty, <= 200 UTF-8 bytes, no '/' / '\' / NUL (both
 * separator kinds are rejected on both platforms for portability). */
static bool fs_prefix_ok(const char* prefix, size_t len) {
    size_t i;
    if (len == 0 || len > 200u) return false;
    if (memchr(prefix, '\0', len) != NULL) return false;
    for (i = 0; i < len; ++i) {
        if (prefix[i] == '/' || prefix[i] == '\\') return false;
    }
    return true;
}

JResult rtf_fs_temp_create(JState* s, const char* prefix, size_t prefix_len,
                           int is_dir, JValue* out) {
    char* temp = NULL;
    size_t tlen = 0;
    char* full = NULL;
    size_t flen = 0;
    size_t hex_off;
    int attempt;
    JResult rc;
    (void)s;
    if (!fs_prefix_ok(prefix, prefix_len)) return JR_ERR_BAD_ARG;
#if defined(_WIN32)
    {
        int utf8_ok = 1;
        temp = fs_temp_dir_text(&tlen, &utf8_ok);
        if (temp == NULL) {
            return utf8_ok ? JR_ERR_IO : JR_ERR_INVALID_UTF8;
        }
    }
#else
    {
        int utf8_ok = 1;
        temp = fs_temp_dir_text(&tlen, &utf8_ok);
        if (temp == NULL) {
            return utf8_ok ? JR_ERR_IO : JR_ERR_INVALID_UTF8;
        }
    }
#endif
    /* full = temp + separator (unless temp already ends with one) +
     * prefix + 16 lowercase hex digits.  The length check happens before
     * any create (contract 5.8); retries only refill the hex suffix. */
    {
        size_t seplen = (tlen > 0 && (temp[tlen - 1] == '/' ||
                                      temp[tlen - 1] == '\\')) ? 0u : 1u;
        flen = tlen + seplen + prefix_len + 16u;
        if (flen > (size_t)J_PLATFORM_MAX_TEXT_BYTES) {
            free(temp);
            return JR_ERR_RANGE;
        }
        full = (char*)malloc(flen + 1u);
        if (full == NULL) j_rt_oom();
        memcpy(full, temp, tlen);
        if (seplen == 1u) full[tlen] = FS_PATH_SEP;
        memcpy(full + tlen + seplen, prefix, prefix_len);
        full[flen] = '\0'; /* NUL-terminate: POSIX open() reads a c-string */
        free(temp);
    }
    hex_off = flen - 16u;
    for (attempt = 0; attempt < 128; ++attempt) {
        uint64_t rnd = 0;
        if (fs_entropy64(&rnd) != JR_OK) {
            free(full);
            return JR_ERR_IO;
        }
        fs_hex16(full + hex_off, rnd);
#if defined(_WIN32)
        if (is_dir) {
            wchar_t* wfull = fs_win_utf8_to_wide(full, flen);
            if (wfull == NULL) {
                free(full);
                return JR_ERR_IO;
            }
            if (CreateDirectoryW(wfull, NULL)) {
                free(wfull);
                break; /* success */
            }
            {
                DWORD e = GetLastError();
                free(wfull);
                if (e != ERROR_ALREADY_EXISTS) {
                    free(full);
                    return JR_ERR_IO;
                }
            }
        } else {
            wchar_t* wfull = fs_win_utf8_to_wide(full, flen);
            HANDLE h;
            if (wfull == NULL) {
                free(full);
                return JR_ERR_IO;
            }
            h = CreateFileW(wfull, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, NULL);
            free(wfull);
            if (h != INVALID_HANDLE_VALUE) {
                CloseHandle(h);
                break; /* success */
            }
            if (GetLastError() != ERROR_FILE_EXISTS) {
                free(full);
                return JR_ERR_IO;
            }
        }
#else
        if (is_dir) {
            if (mkdir(full, 0700) == 0) break; /* success */
            if (errno != EEXIST) {
                free(full);
                return JR_ERR_IO;
            }
        } else {
            int fd = open(full, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd >= 0) {
                close(fd);
                break; /* success */
            }
            if (errno != EEXIST) {
                free(full);
                return JR_ERR_IO;
            }
        }
#endif
        if (attempt == 127) {
            free(full); /* 128 collisions: io (contract 5.8) */
            return JR_ERR_IO;
        }
    }
    rc = j_string_new(s, full, flen, out);
    free(full);
    return rc;
}
