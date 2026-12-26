/* Runtime Foundations std.path — pure lexical layer behind host rows
 * 115..123 (path.join .. path.separator), contract section 5.
 *
 * Windows lexical model (contract 5.2), detected in this exact order
 * (sep = '/' or '\'):
 *   DRIVE_ABS     "[A-Za-z]:" + sep                 root "X:\"
 *   DRIVE_REL     "[A-Za-z]:" + (end | non-sep)     unsupported shape
 *   DEVICE        exactly 2 seps + ('?'|'.') + sep  unsupported shape
 *   UNC           exactly 2 seps + server + share   root "\\server\share"
 *   UNC_MALFORMED empty server / missing share / >=3 leading seps
 *   ROOT_REL      exactly 1 leading sep             prefix "\"
 *   NONE          anything else                     relative
 *   ("\\?x" / "\\." without a following separator falls to NONE: the
 *   contract's UNC rule only applies when the character after the two
 *   leading separators is not '?' / '.', and the device rule needs the
 *   separator, so rule 6 "other -> relative" wins.)
 * Components compare ASCII-case-insensitively on Windows (A-Z folds to
 * a-z); non-ASCII compares by exact code point.  POSIX: '/' is the only
 * separator, '\ ' is an ordinary character, absolute iff the text starts
 * with '/', consecutive separators collapse.
 *
 * normalize / relative resolve "." / ".." over a component stack;
 * basename / dirname / extname / stem use the raw components. */

#include "rtf_path.h"

#include "runtime_internal.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Small buffer helper: append bytes, growing exponentially.          */
/* ------------------------------------------------------------------ */

typedef struct PathBuf {
    char* data;
    size_t len;
    size_t cap;
} PathBuf;

static void pathbuf_free(PathBuf* b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

/* Grows so that len + extra + 1 bytes fit (the +1 keeps room for NUL). */
static bool pathbuf_reserve(PathBuf* b, size_t extra) {
    size_t need = b->len + extra + 1u;
    if (b->cap >= need) return true;
    {
        size_t ncap = b->cap == 0 ? 32u : b->cap;
        char* nd;
        while (ncap < need) ncap *= 2u;
        nd = (char*)realloc(b->data, ncap);
        if (nd == NULL) return false;
        b->data = nd;
        b->cap = ncap;
    }
    return true;
}

static bool pathbuf_put(PathBuf* b, const char* bytes, size_t n) {
    if (n == 0) return true;
    if (!pathbuf_reserve(b, n)) return false;
    memcpy(b->data + b->len, bytes, n);
    b->len += n;
    return true;
}

static bool pathbuf_putc(PathBuf* b, char c) {
    return pathbuf_put(b, &c, 1u);
}

/* Terminates the buffer and hands the allocation to the caller. */
static bool pathbuf_finish(PathBuf* b, char** out, size_t* out_len) {
    if (!pathbuf_reserve(b, 0)) return false;
    b->data[b->len] = '\0';
    *out = b->data;
    *out_len = b->len;
    b->data = NULL;
    b->cap = 0;
    b->len = 0;
    return true;
}

void rtf_path_free(char* buffer) {
    free(buffer);
}

/* ------------------------------------------------------------------ */
/* Shared lexical predicates                                          */
/* ------------------------------------------------------------------ */

static bool is_sep(int family, char c) {
    if (c == '/') return true;
    if (family == RTP_FAMILY_WINDOWS && c == '\\') return true;
    return false;
}

static char sep_char(int family) {
    return family == RTP_FAMILY_WINDOWS ? '\\' : '/';
}

/* ASCII letters only; case-insensitive drive detection (contract 5.2). */
static bool is_ascii_letter(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

/* Component compare: Windows folds ASCII case, POSIX exact bytes. */
static int comp_cmp(int family, const char* a, size_t al,
                    const char* b, size_t bl) {
    size_t i;
    size_t m = al < bl ? al : bl;
    for (i = 0; i < m; ++i) {
        int ca = (unsigned char)a[i];
        int cb = (unsigned char)b[i];
        if (family == RTP_FAMILY_WINDOWS) {
            ca = (unsigned char)ascii_lower((char)ca);
            cb = (unsigned char)ascii_lower((char)cb);
        }
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    if (al != bl) return al < bl ? -1 : 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Windows prefix kinds                                               */
/* ------------------------------------------------------------------ */

enum {
    RTPW_NONE = 0,        /* relative, empty prefix */
    RTPW_ROOT_REL,        /* one leading sep; prefix "\" (not absolute) */
    RTPW_DRIVE_ABS,       /* "X:\" (drive letter verbatim) */
    RTPW_DRIVE_REL,       /* unsupported shape; is_absolute == false */
    RTPW_DEVICE,          /* "\\?\" / "\\.\\"; is_absolute == true */
    RTPW_UNC,             /* "\\server\share" (both non-empty, absolute) */
    RTPW_UNC_MALFORMED    /* unsupported shape; is_absolute == false */
};

typedef struct WinPrefix {
    int kind;
    size_t body;          /* byte offset where components start */
    PathBuf text;         /* canonical prefix text ("X:\", "\\server\share",
                           * "\" or empty) */
} WinPrefix;

/* Detects the prefix of a Windows path per contract 5.2 order.  Returns
 * false only on allocation failure (OOM -> abort at the caller). */
static bool win_prefix_parse(const char* p, size_t n, WinPrefix* wp) {
    memset(wp, 0, sizeof(*wp));
    wp->kind = RTPW_NONE;
    wp->body = 0;
    if (n >= 2 && is_ascii_letter(p[0]) && p[1] == ':') {
        if (n >= 3 && is_sep(RTP_FAMILY_WINDOWS, p[2])) {
            wp->kind = RTPW_DRIVE_ABS;
            wp->body = 3;
            if (!pathbuf_putc(&wp->text, p[0]) ||
                !pathbuf_putc(&wp->text, ':') ||
                !pathbuf_putc(&wp->text, '\\')) {
                return false;
            }
            return true;
        }
        wp->kind = RTPW_DRIVE_REL; /* "C:foo" / bare "C:" */
        wp->body = n;
        return true;
    }
    if (n >= 2 && is_sep(RTP_FAMILY_WINDOWS, p[0]) &&
        is_sep(RTP_FAMILY_WINDOWS, p[1])) {
        size_t i = 2;
        if (i < n && (p[i] == '?' || p[i] == '.')) {
            if (i + 1 < n && is_sep(RTP_FAMILY_WINDOWS, p[i + 1])) {
                wp->kind = RTPW_DEVICE; /* "\\?\" / "\\.\", mixed seps too */
                wp->body = n;
                return true;
            }
            /* '?' / '.' without a following separator: contract rule 6
             * "other -> relative" (the leading separators collapse). */
            wp->kind = RTPW_NONE;
            wp->body = 0;
            return true;
        }
        if (i < n && is_sep(RTP_FAMILY_WINDOWS, p[i])) {
            wp->kind = RTPW_UNC_MALFORMED; /* >= 3 leading separators */
            wp->body = n;
            return true;
        }
        {
            size_t server_start = i;
            size_t server_end;
            size_t share_start;
            size_t share_end;
            while (i < n && !is_sep(RTP_FAMILY_WINDOWS, p[i])) ++i;
            server_end = i;
            if (server_end == server_start) {
                wp->kind = RTPW_UNC_MALFORMED; /* empty server */
                wp->body = n;
                return true;
            }
            if (i >= n) {
                wp->kind = RTPW_UNC_MALFORMED; /* server only, no share */
                wp->body = n;
                return true;
            }
            ++i; /* skip the separator after server */
            share_start = i;
            while (i < n && !is_sep(RTP_FAMILY_WINDOWS, p[i])) ++i;
            share_end = i;
            if (share_end == share_start) {
                wp->kind = RTPW_UNC_MALFORMED; /* empty share */
                wp->body = n;
                return true;
            }
            wp->kind = RTPW_UNC;
            wp->body = share_end;
            if (!pathbuf_putc(&wp->text, '\\') ||
                !pathbuf_putc(&wp->text, '\\') ||
                !pathbuf_put(&wp->text, p + server_start,
                             server_end - server_start) ||
                !pathbuf_putc(&wp->text, '\\') ||
                !pathbuf_put(&wp->text, p + share_start,
                             share_end - share_start)) {
                return false;
            }
            return true;
        }
    }
    if (n >= 1 && is_sep(RTP_FAMILY_WINDOWS, p[0])) {
        wp->kind = RTPW_ROOT_REL;
        wp->body = 1;
        if (!pathbuf_putc(&wp->text, '\\')) return false;
        return true;
    }
    return true;
}

typedef struct PosixPrefix {
    bool rooted;          /* leading '/' */
    size_t body;          /* components start offset */
} PosixPrefix;

static void posix_prefix_parse(const char* p, size_t n, PosixPrefix* pp) {
    pp->rooted = n >= 1 && p[0] == '/';
    pp->body = pp->rooted ? 1u : 0u;
}

/* Unsupported shapes: every path function except is_absolute rejects
 * them with bad-arg (contract 5.1/5.2). */
static bool win_shape_supported(int kind) {
    return kind == RTPW_NONE || kind == RTPW_ROOT_REL ||
           kind == RTPW_DRIVE_ABS || kind == RTPW_UNC;
}

/* Is the path lexically absolute on the family?  Never allocates for
 * POSIX; on Windows the prefix parse may allocate (free below). */
static bool is_absolute_parsed(int family, const char* p, size_t n) {
    if (family == RTP_FAMILY_POSIX) {
        return n >= 1 && p[0] == '/';
    }
    {
        WinPrefix wp;
        bool abs;
        if (!win_prefix_parse(p, n, &wp)) j_rt_oom(); /* OOM discipline */
        abs = wp.kind == RTPW_DRIVE_ABS || wp.kind == RTPW_UNC ||
              wp.kind == RTPW_DEVICE;
        pathbuf_free(&wp.text);
        return abs;
    }
}

/* ------------------------------------------------------------------ */
/* Component list (raw segments, empty segments dropped)              */
/* ------------------------------------------------------------------ */

typedef struct Comp {
    const char* p;
    size_t len;
} Comp;

typedef struct CompList {
    Comp* items;
    size_t len;
    size_t cap;
} CompList;

static void complist_free(CompList* cl) {
    free(cl->items);
    cl->items = NULL;
    cl->len = 0;
    cl->cap = 0;
}

static void complist_push(CompList* cl, const char* p, size_t len) {
    if (cl->len == cl->cap) {
        size_t ncap = cl->cap == 0 ? 8u : cl->cap * 2u;
        Comp* ni = (Comp*)realloc(cl->items, ncap * sizeof(Comp));
        if (ni == NULL) j_rt_oom();
        cl->items = ni;
        cl->cap = ncap;
    }
    cl->items[cl->len].p = p;
    cl->items[cl->len].len = len;
    ++cl->len;
}

/* Splits [start, n) on separators, dropping empty segments. */
static void complist_split(int family, const char* p, size_t start, size_t n,
                           CompList* cl) {
    size_t i = start;
    memset(cl, 0, sizeof(*cl));
    while (i < n) {
        size_t s;
        while (i < n && is_sep(family, p[i])) ++i;
        if (i >= n) break;
        s = i;
        while (i < n && !is_sep(family, p[i])) ++i;
        complist_push(cl, p + s, i - s);
    }
}

/* ------------------------------------------------------------------ */
/* Validation + the NUL rule                                          */
/* ------------------------------------------------------------------ */

static bool text_ok(const char* p, size_t n) {
    if (p == NULL && n != 0) return false;
    if (n != 0 && memchr(p, '\0', n) != NULL) return false;
    return true;
}

/* ------------------------------------------------------------------ */
/* normalize (contract 5.3.1)                                         */
/* ------------------------------------------------------------------ */

JResult rtf_path_normalize(int family, const char* path, size_t len,
                           char** out, size_t* out_len) {
    PathBuf outb;
    CompList cl;
    Comp* stack = NULL;
    size_t slen = 0;
    size_t body = 0;
    bool rooted = false;
    bool unc = false;
    size_t i;

    memset(&outb, 0, sizeof(outb));
    memset(&cl, 0, sizeof(cl));
    if (!text_ok(path, len)) return JR_ERR_BAD_ARG;
    if (family == RTP_FAMILY_WINDOWS) {
        WinPrefix wp;
        if (!win_prefix_parse(path, len, &wp)) j_rt_oom();
        if (!win_shape_supported(wp.kind)) {
            pathbuf_free(&wp.text);
            return JR_ERR_BAD_ARG;
        }
        rooted = wp.kind != RTPW_NONE;
        unc = wp.kind == RTPW_UNC;
        body = wp.body;
        if (!pathbuf_put(&outb, wp.text.data, wp.text.len)) j_rt_oom();
        pathbuf_free(&wp.text);
    } else {
        PosixPrefix pp;
        posix_prefix_parse(path, len, &pp);
        rooted = pp.rooted;
        body = pp.body;
        if (rooted && !pathbuf_putc(&outb, '/')) j_rt_oom();
    }
    complist_split(family, path, body, len, &cl);
    stack = (Comp*)calloc(cl.len > 0 ? cl.len : 1u, sizeof(Comp));
    if (stack == NULL) j_rt_oom();
    for (i = 0; i < cl.len; ++i) {
        const Comp c = cl.items[i];
        if (c.len == 1 && c.p[0] == '.') continue;
        if (c.len == 2 && c.p[0] == '.' && c.p[1] == '.') {
            if (slen > 0 && !(stack[slen - 1].len == 2 &&
                              stack[slen - 1].p[0] == '.' &&
                              stack[slen - 1].p[1] == '.')) {
                --slen;
            } else if (!rooted) {
                stack[slen++] = c;
            }
            /* rooted: ".." cannot cross the root -> ignored */
            continue;
        }
        stack[slen++] = c;
    }
    /* Drive-abs / root-relative / POSIX-root prefixes already end with a
     * separator; only the UNC root ("\\server\share") needs the joining
     * backslash before its first component. */
    for (i = 0; i < slen; ++i) {
        bool need_sep = (i > 0) || unc;
        if (need_sep && !pathbuf_putc(&outb, sep_char(family))) j_rt_oom();
        if (!pathbuf_put(&outb, stack[i].p, stack[i].len)) j_rt_oom();
    }
    if (outb.len == 0 && !pathbuf_putc(&outb, '.')) j_rt_oom();
    if (!pathbuf_finish(&outb, out, out_len)) j_rt_oom();
    free(stack);
    complist_free(&cl);
    return JR_OK;
}

/* ------------------------------------------------------------------ */
/* basename / dirname / extname / stem                                */
/* ------------------------------------------------------------------ */

/* Shared prefix validation + component split for the slice functions. */
static bool slice_prepare(int family, const char* path, size_t len,
                          size_t* body_out, CompList* cl, bool* rooted_out,
                          bool* unc_out, PathBuf* prefix_out) {
    memset(cl, 0, sizeof(*cl));
    memset(prefix_out, 0, sizeof(*prefix_out));
    if (!text_ok(path, len)) return false;
    if (family == RTP_FAMILY_WINDOWS) {
        WinPrefix wp;
        if (!win_prefix_parse(path, len, &wp)) return false;
        if (!win_shape_supported(wp.kind)) {
            pathbuf_free(&wp.text);
            return false;
        }
        *rooted_out = wp.kind != RTPW_NONE;
        *unc_out = wp.kind == RTPW_UNC;
        *body_out = wp.body;
        *prefix_out = wp.text; /* ownership moves to the caller */
        complist_split(family, path, wp.body, len, cl);
        return true;
    }
    {
        PosixPrefix pp;
        posix_prefix_parse(path, len, &pp);
        *rooted_out = pp.rooted;
        *unc_out = false;
        *body_out = pp.body;
        if (pp.rooted && !pathbuf_putc(prefix_out, '/')) return false;
        complist_split(family, path, pp.body, len, cl);
        return true;
    }
}

JResult rtf_path_basename(int family, const char* path, size_t len,
                          char** out, size_t* out_len) {
    CompList cl;
    size_t body = 0;
    bool rooted = false;
    bool unc = false;
    PathBuf prefix;
    PathBuf outb;
    JResult rc = JR_OK;

    memset(&outb, 0, sizeof(outb));
    if (!slice_prepare(family, path, len, &body, &cl, &rooted, &unc,
                       &prefix)) {
        pathbuf_free(&prefix);
        return JR_ERR_BAD_ARG;
    }
    if (cl.len > 0) {
        const Comp* last = &cl.items[cl.len - 1];
        if (!pathbuf_put(&outb, last->p, last->len)) j_rt_oom();
    }
    if (!pathbuf_finish(&outb, out, out_len)) j_rt_oom();
    pathbuf_free(&prefix);
    complist_free(&cl);
    return rc;
}

JResult rtf_path_dirname(int family, const char* path, size_t len,
                         char** out, size_t* out_len) {
    CompList cl;
    size_t body = 0;
    bool rooted = false;
    bool unc = false;
    PathBuf prefix;
    PathBuf outb;
    JResult rc = JR_OK;
    size_t i;

    memset(&outb, 0, sizeof(outb));
    if (!slice_prepare(family, path, len, &body, &cl, &rooted, &unc,
                       &prefix)) {
        pathbuf_free(&prefix);
        return JR_ERR_BAD_ARG;
    }
    if (!pathbuf_put(&outb, prefix.data, prefix.len)) j_rt_oom();
    if (cl.len > 0) {
        char sep = sep_char(family);
        for (i = 0; i + 1 < cl.len; ++i) {
            bool need_sep = (i > 0) || unc;
            if (need_sep && !pathbuf_putc(&outb, sep)) j_rt_oom();
            if (!pathbuf_put(&outb, cl.items[i].p, cl.items[i].len)) {
                j_rt_oom();
            }
        }
    }
    if (outb.len == 0 && !pathbuf_putc(&outb, '.')) j_rt_oom();
    if (!pathbuf_finish(&outb, out, out_len)) j_rt_oom();
    pathbuf_free(&prefix);
    complist_free(&cl);
    return rc;
}

/* Splits the basename into stem/ext per contract 5.3.4.  ext_off is the
 * byte offset of the extension inside the basename (== len when absent). */
static void base_split_ext(const char* b, size_t bl, size_t* stem_len,
                           size_t* ext_off) {
    size_t i;
    bool all_dots = bl > 0;
    for (i = 0; i < bl; ++i) {
        if (b[i] != '.') {
            all_dots = false;
            break;
        }
    }
    if (bl == 0 || all_dots) {
        *stem_len = bl;
        *ext_off = bl;
        return;
    }
    for (i = bl; i > 0; --i) {
        if (b[i - 1] == '.') {
            if (i - 1 == 0) {
                *stem_len = bl; /* leading dot is not an extension */
                *ext_off = bl;
            } else {
                *stem_len = i - 1;
                *ext_off = i - 1;
            }
            return;
        }
    }
    *stem_len = bl;
    *ext_off = bl;
}

static JResult base_ext_impl(int family, const char* path, size_t len,
                             int want_ext, char** out, size_t* out_len) {
    CompList cl;
    size_t body = 0;
    bool rooted = false;
    bool unc = false;
    PathBuf prefix;
    PathBuf outb;
    JResult rc = JR_OK;

    memset(&outb, 0, sizeof(outb));
    if (!slice_prepare(family, path, len, &body, &cl, &rooted, &unc,
                       &prefix)) {
        pathbuf_free(&prefix);
        return JR_ERR_BAD_ARG;
    }
    if (cl.len > 0) {
        const Comp* last = &cl.items[cl.len - 1];
        size_t stem_len = 0;
        size_t ext_off = 0;
        base_split_ext(last->p, last->len, &stem_len, &ext_off);
        if (want_ext) {
            if (ext_off < last->len &&
                !pathbuf_put(&outb, last->p + ext_off,
                             last->len - ext_off)) {
                j_rt_oom();
            }
        } else {
            if (!pathbuf_put(&outb, last->p, stem_len)) j_rt_oom();
        }
    }
    if (!pathbuf_finish(&outb, out, out_len)) j_rt_oom();
    pathbuf_free(&prefix);
    complist_free(&cl);
    return rc;
}

JResult rtf_path_extname(int family, const char* path, size_t len,
                         char** out, size_t* out_len) {
    return base_ext_impl(family, path, len, 1, out, out_len);
}

JResult rtf_path_stem(int family, const char* path, size_t len,
                      char** out, size_t* out_len) {
    return base_ext_impl(family, path, len, 0, out, out_len);
}

/* ------------------------------------------------------------------ */
/* is_absolute (contract 5.3.5)                                       */
/* ------------------------------------------------------------------ */

JResult rtf_path_is_absolute(int family, const char* path, size_t len,
                             bool* out) {
    if (!text_ok(path, len)) return JR_ERR_BAD_ARG;
    *out = is_absolute_parsed(family, path, len);
    return JR_OK;
}

/* ------------------------------------------------------------------ */
/* relative (contract 5.3.6)                                          */
/* ------------------------------------------------------------------ */

JResult rtf_path_relative(int family, const char* from, size_t from_len,
                          const char* to, size_t to_len,
                          char** out, size_t* out_len) {
    char* nfrom = NULL;
    char* nto = NULL;
    size_t nfl = 0;
    size_t ntl = 0;
    size_t fbody = 0;
    size_t tbody = 0;
    CompList fcl;
    CompList tcl;
    PathBuf outb;
    size_t k = 0;
    size_t i;
    JResult rc = JR_OK;

    memset(&fcl, 0, sizeof(fcl));
    memset(&tcl, 0, sizeof(tcl));
    memset(&outb, 0, sizeof(outb));
    if (!text_ok(from, from_len) || !text_ok(to, to_len)) {
        return JR_ERR_BAD_ARG;
    }
    rc = rtf_path_normalize(family, from, from_len, &nfrom, &nfl);
    if (rc != JR_OK) return rc;
    rc = rtf_path_normalize(family, to, to_len, &nto, &ntl);
    if (rc != JR_OK) {
        rtf_path_free(nfrom);
        return rc;
    }
    /* Step 1: both results must be absolute. */
    if (!is_absolute_parsed(family, nfrom, nfl) ||
        !is_absolute_parsed(family, nto, ntl)) {
        rc = JR_ERR_BAD_ARG;
        goto done;
    }
    if (family == RTP_FAMILY_POSIX) {
        fbody = 1;
        tbody = 1;
    } else {
        /* Step 2: same root kind and same root text (ASCII case fold).
         * Drive vs UNC, or different drives / server+share, -> bad-arg. */
        WinPrefix wfp;
        WinPrefix wtp;
        memset(&wfp, 0, sizeof(wfp));
        memset(&wtp, 0, sizeof(wtp));
        if (!win_prefix_parse(nfrom, nfl, &wfp)) j_rt_oom();
        if (!win_prefix_parse(nto, ntl, &wtp)) {
            pathbuf_free(&wfp.text);
            j_rt_oom();
        }
        if (wfp.kind != wtp.kind ||
            comp_cmp(RTP_FAMILY_WINDOWS, wfp.text.data, wfp.text.len,
                     wtp.text.data, wtp.text.len) != 0) {
            rc = JR_ERR_BAD_ARG;
        } else {
            fbody = wfp.body;
            tbody = wtp.body;
        }
        pathbuf_free(&wfp.text);
        pathbuf_free(&wtp.text);
        if (rc != JR_OK) goto done;
    }
    complist_split(family, nfrom, fbody, nfl, &fcl);
    complist_split(family, nto, tbody, ntl, &tcl);
    /* Longest common component prefix (platform compare rules). */
    while (k < fcl.len && k < tcl.len &&
           comp_cmp(family, fcl.items[k].p, fcl.items[k].len,
                    tcl.items[k].p, tcl.items[k].len) == 0) {
        ++k;
    }
    {
        char sep = sep_char(family);
        bool first = true;
        for (i = k; i < fcl.len; ++i) {
            if (!first && !pathbuf_putc(&outb, sep)) j_rt_oom();
            first = false;
            if (!pathbuf_put(&outb, "..", 2u)) j_rt_oom();
        }
        for (i = k; i < tcl.len; ++i) {
            if (!first && !pathbuf_putc(&outb, sep)) j_rt_oom();
            first = false;
            if (!pathbuf_put(&outb, tcl.items[i].p, tcl.items[i].len)) {
                j_rt_oom();
            }
        }
    }
    if (outb.len == 0 && !pathbuf_putc(&outb, '.')) j_rt_oom();
    if (!pathbuf_finish(&outb, out, out_len)) j_rt_oom();

done:
    rtf_path_free(nfrom);
    rtf_path_free(nto);
    complist_free(&fcl);
    complist_free(&tcl);
    pathbuf_free(&outb);
    return rc;
}

/* ------------------------------------------------------------------ */
/* separator (contract 5.3.7)                                         */
/* ------------------------------------------------------------------ */

void rtf_path_separator(int family, const char** out, size_t* out_len) {
    if (family == RTP_FAMILY_WINDOWS) {
        *out = "\\";
        *out_len = 1u;
    } else {
        *out = "/";
        *out_len = 1u;
    }
}
