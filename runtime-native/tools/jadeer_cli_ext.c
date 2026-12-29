/* ==========================================================================
 * Generic CLI command extensions (jadeer-cli-extension.json, schema v1).
 *
 * This file is #included by tools/jadeer.c after the shared helpers and is
 * part of the same translation unit.  It knows only generic concepts: a
 * manifest, commands, an executable and this tool's own help/usage format.
 * No product- or plug-in-specific name appears anywhere in this file.
 * ========================================================================== */

#define CLI_EXT_MANIFEST_FILE "jadeer-cli-extension.json"
#define CLI_EXT_MANIFEST_LIMIT (256u * 1024u)

typedef struct CliExtSub {
    char* name;
    char* summary;
    char* usage; /* NULL when the optional field is absent */
} CliExtSub;

typedef struct CliExtCmd {
    char* name;
    char* summary;
    char* usage;
    char* executable; /* raw relative path from the manifest */
    CliExtSub* subs;
    size_t sub_count;
    size_t manifest_index;
} CliExtCmd;

typedef struct CliExtManifest {
    char* manifest_path;
    char* dir;
    char* name;
    char* version;
    CliExtCmd* commands;
    size_t command_count;
} CliExtManifest;

typedef struct CliExtConflict {
    char* name;
    size_t* manifest_indices;
    size_t count;
} CliExtConflict;

typedef struct CliExtSet {
    CliExtManifest* manifests;
    size_t manifest_count;
    size_t manifest_cap;
    StrList warnings; /* message text without the prefix or trailing newline */
    CliExtConflict* conflicts;
    size_t conflict_count;
} CliExtSet;

/* ---- small text helpers -------------------------------------------------- */

static bool cli_ext_is_builtin(const char* name) {
    return strcmp(name, "new") == 0 || strcmp(name, "init") == 0 ||
           strcmp(name, "build") == 0 || strcmp(name, "check") == 0 ||
           strcmp(name, "run") == 0;
}

static void cli_ext_warnf(CliExtSet* set, const char* fmt, ...) {
    va_list ap;
    va_list ap2;
    int n;
    char* text;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return;
    }
    text = (char*)malloc((size_t)n + 1u);
    if (text == NULL) {
        va_end(ap2);
        return;
    }
    (void)vsnprintf(text, (size_t)n + 1u, fmt, ap2);
    va_end(ap2);
    sl_push(&set->warnings, text);
}

static void cli_ext_print_warnings(const CliExtSet* set) {
    size_t i;
    for (i = 0; i < set->warnings.count; ++i) {
        fputs("jadeer: warning: ", g_err);
        fputs(set->warnings.items[i], g_err);
        fputc('\n', g_err);
    }
    (void)fflush(g_err);
}

/* Characters that must not appear in single-line manifest fields: the C0
 * range, DEL and the C1 range (UTF-8 encoded). */
static bool cli_ext_has_control(const char* s, size_t n) {
    size_t i;
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20u || c == 0x7Fu) {
            return true;
        }
        if (c == 0xC2u && i + 1u < n) {
            unsigned char c2 = (unsigned char)s[i + 1u];
            if (c2 >= 0x80u && c2 <= 0x9Fu) {
                return true;
            }
        }
    }
    return false;
}

static bool cli_ext_valid_ext_name(const JStr* s) {
    size_t i;
    if (s->len < 1u || s->len > 64u) {
        return false;
    }
    for (i = 0; i < s->len; ++i) {
        unsigned char c = (unsigned char)s->data[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

static bool cli_ext_valid_cmd_name(const JStr* s) {
    size_t i;
    if (s->len < 1u || s->len > 32u) {
        return false;
    }
    if (s->data[0] < 'a' || s->data[0] > 'z') {
        return false;
    }
    for (i = 1; i < s->len; ++i) {
        unsigned char c = (unsigned char)s->data[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

static bool cli_ext_valid_version(const JStr* s) {
    size_t i;
    if (s->len < 1u || s->len > 64u) {
        return false;
    }
    for (i = 0; i < s->len; ++i) {
        unsigned char c = (unsigned char)s->data[i];
        if (c < 0x20u || c > 0x7Eu) {
            return false;
        }
    }
    return true;
}

static bool cli_ext_valid_description(const JStr* s) {
    return s->len >= 1u && s->len <= 1024u && !cli_ext_has_control(s->data, s->len);
}

static bool cli_ext_valid_line(const JStr* s, size_t max_bytes) {
    return s->len >= 1u && s->len <= max_bytes && !cli_ext_has_control(s->data, s->len);
}

/* Relative executable path: no leading separator, no drive prefix, no ".."
 * segment, no control characters, and at least one real path component. */
static bool cli_ext_valid_executable(const JStr* s) {
    size_t i;
    size_t real_segments = 0;
    if (s->len < 1u || s->len > 260u) {
        return false;
    }
    if (cli_ext_has_control(s->data, s->len)) {
        return false;
    }
    if (s->data[0] == '/' || s->data[0] == '\\') {
        return false;
    }
    if (s->len >= 2u && s->data[1] == ':' &&
        ((s->data[0] >= 'A' && s->data[0] <= 'Z') ||
         (s->data[0] >= 'a' && s->data[0] <= 'z'))) {
        return false;
    }
    i = 0;
    while (i < s->len) {
        size_t start = i;
        size_t n;
        while (i < s->len && s->data[i] != '/' && s->data[i] != '\\') {
            i++;
        }
        n = i - start;
        if (i < s->len) {
            i++;
        }
        if (n == 0 || (n == 1u && s->data[start] == '.')) {
            continue;
        }
        if (n == 2u && s->data[start] == '.' && s->data[start + 1u] == '.') {
            return false;
        }
        real_segments++;
    }
    return real_segments > 0u;
}

static bool cli_ext_str_eq_jstr(const char* a, const JStr* b) {
    size_t n = strlen(a);
    return n == b->len && (n == 0 || memcmp(a, b->data, n) == 0);
}

static void cli_ext_field_path(char* out, size_t cap, const char* prefix, const char* key) {
    if (prefix != NULL && prefix[0] != '\0') {
        (void)snprintf(out, cap, "%s.%s", prefix, key);
    } else {
        (void)snprintf(out, cap, "%s", key);
    }
}

static bool cli_ext_check_fields(const JsonValue* obj, const char* const* allowed,
                                 size_t nallowed, const char* prefix,
                                 char* err, size_t cap) {
    size_t i;
    size_t j;
    for (i = 0; i < obj->as.object.count; ++i) {
        const JStr* k = &obj->as.object.keys[i];
        bool known = false;
        for (j = 0; j < nallowed; ++j) {
            size_t al = strlen(allowed[j]);
            if (k->len == al && (al == 0 || memcmp(k->data, allowed[j], al) == 0)) {
                known = true;
                break;
            }
        }
        if (!known) {
            int klen = (int)(k->len > 120u ? 120u : k->len);
            if (prefix != NULL && prefix[0] != '\0') {
                (void)snprintf(err, cap, "unknown field '%s.%.*s'", prefix, klen, k->data);
            } else {
                (void)snprintf(err, cap, "unknown field '%.*s'", klen, k->data);
            }
            return false;
        }
    }
    return true;
}

static bool cli_ext_req_str(const JsonValue* obj, const char* key, const char* prefix,
                            JStr* out, char* err, size_t cap) {
    const JsonValue* v = obj_get(obj, key);
    char path[200];
    cli_ext_field_path(path, sizeof(path), prefix, key);
    if (v == NULL) {
        (void)snprintf(err, cap, "missing required field '%s'", path);
        return false;
    }
    if (v->type != JSON_STRING) {
        (void)snprintf(err, cap, "field '%s' must be a string", path);
        return false;
    }
    *out = v->as.string;
    return true;
}

/* ---- manifest lifetime --------------------------------------------------- */

static void cli_ext_free_manifest_contents(CliExtManifest* m) {
    size_t i;
    size_t j;
    if (m == NULL) {
        return;
    }
    free(m->manifest_path);
    free(m->dir);
    free(m->name);
    free(m->version);
    if (m->commands != NULL) {
        for (i = 0; i < m->command_count; ++i) {
            CliExtCmd* c = &m->commands[i];
            free(c->name);
            free(c->summary);
            free(c->usage);
            free(c->executable);
            if (c->subs != NULL) {
                for (j = 0; j < c->sub_count; ++j) {
                    free(c->subs[j].name);
                    free(c->subs[j].summary);
                    free(c->subs[j].usage);
                }
                free(c->subs);
            }
        }
        free(m->commands);
    }
    memset(m, 0, sizeof(*m));
}

/* ---- schema v1 validation ------------------------------------------------ */

static bool cli_ext_validate_manifest(const JsonValue* root, CliExtManifest* m,
                                      char* err, size_t cap) {
    static const char* const top_fields[] = {"manifest_version", "name", "version",
                                             "description", "commands"};
    static const char* const cmd_fields[] = {"name", "summary", "usage", "executable",
                                             "subcommands"};
    static const char* const sub_fields[] = {"name", "summary", "usage"};
    const JsonValue* v;
    const JsonValue* cmds;
    JStr s;
    size_t i;
    size_t j;

    if (root == NULL || root->type != JSON_OBJECT) {
        (void)snprintf(err, cap, "manifest root must be an object");
        return false;
    }
    if (!cli_ext_check_fields(root, top_fields, 5u, "", err, cap)) {
        return false;
    }
    v = obj_get(root, "manifest_version");
    if (v == NULL) {
        (void)snprintf(err, cap, "missing required field 'manifest_version'");
        return false;
    }
    if (v->type != JSON_NUMBER || !v->as.number.is_int || v->as.number.integer != 1) {
        (void)snprintf(err, cap, "manifest_version must be integer 1");
        return false;
    }

    if (!cli_ext_req_str(root, "name", "", &s, err, cap)) {
        return false;
    }
    if (!cli_ext_valid_ext_name(&s)) {
        (void)snprintf(err, cap, "field 'name' must match [A-Za-z0-9_-]{1,64}");
        return false;
    }
    m->name = xstrndup(s.data, s.len);
    if (m->name == NULL) {
        goto oom;
    }

    if (!cli_ext_req_str(root, "version", "", &s, err, cap)) {
        return false;
    }
    if (!cli_ext_valid_version(&s)) {
        (void)snprintf(err, cap, "field 'version' must be 1..64 printable ASCII characters");
        return false;
    }
    m->version = xstrndup(s.data, s.len);
    if (m->version == NULL) {
        goto oom;
    }

    if (!cli_ext_req_str(root, "description", "", &s, err, cap)) {
        return false;
    }
    if (!cli_ext_valid_description(&s)) {
        (void)snprintf(err, cap,
                       "field 'description' must be 1..1024 bytes without control characters");
        return false;
    }

    v = obj_get(root, "commands");
    if (v == NULL) {
        (void)snprintf(err, cap, "missing required field 'commands'");
        return false;
    }
    if (v->type != JSON_ARRAY) {
        (void)snprintf(err, cap, "field 'commands' must be an array");
        return false;
    }
    cmds = v;
    if (cmds->as.array.count < 1u || cmds->as.array.count > 64u) {
        (void)snprintf(err, cap, "field 'commands' must contain 1..64 entries");
        return false;
    }
    m->commands = (CliExtCmd*)calloc(cmds->as.array.count, sizeof(CliExtCmd));
    if (m->commands == NULL) {
        goto oom;
    }
    m->command_count = cmds->as.array.count;

    for (i = 0; i < m->command_count; ++i) {
        CliExtCmd* c = &m->commands[i];
        const JsonValue* cv = cmds->as.array.items[i];
        const JsonValue* sv;
        char cprefix[64];
        (void)snprintf(cprefix, sizeof(cprefix), "commands[%lu]", (unsigned long)i);
        if (cv == NULL || cv->type != JSON_OBJECT) {
            (void)snprintf(err, cap, "field '%s' must be an object", cprefix);
            return false;
        }
        if (!cli_ext_check_fields(cv, cmd_fields, 5u, cprefix, err, cap)) {
            return false;
        }

        if (!cli_ext_req_str(cv, "name", cprefix, &s, err, cap)) {
            return false;
        }
        if (!cli_ext_valid_cmd_name(&s)) {
            (void)snprintf(err, cap, "field '%s.name' must match [a-z][a-z0-9-]{0,31}", cprefix);
            return false;
        }
        for (j = 0; j < i; ++j) {
            if (cli_ext_str_eq_jstr(m->commands[j].name, &s)) {
                (void)snprintf(err, cap, "duplicate command name '%.*s'", (int)s.len, s.data);
                return false;
            }
        }
        c->name = xstrndup(s.data, s.len);
        if (c->name == NULL) {
            goto oom;
        }

        if (!cli_ext_req_str(cv, "summary", cprefix, &s, err, cap)) {
            return false;
        }
        if (!cli_ext_valid_line(&s, 160u)) {
            (void)snprintf(err, cap,
                           "field '%s.summary' must be 1..160 bytes on a single line without "
                           "control characters",
                           cprefix);
            return false;
        }
        c->summary = xstrndup(s.data, s.len);
        if (c->summary == NULL) {
            goto oom;
        }

        if (!cli_ext_req_str(cv, "usage", cprefix, &s, err, cap)) {
            return false;
        }
        if (!cli_ext_valid_line(&s, 240u)) {
            (void)snprintf(err, cap,
                           "field '%s.usage' must be 1..240 bytes on a single line without "
                           "control characters",
                           cprefix);
            return false;
        }
        c->usage = xstrndup(s.data, s.len);
        if (c->usage == NULL) {
            goto oom;
        }

        if (!cli_ext_req_str(cv, "executable", cprefix, &s, err, cap)) {
            return false;
        }
        if (!cli_ext_valid_executable(&s)) {
            (void)snprintf(err, cap,
                           "field '%s.executable' must be a relative path without '..'",
                           cprefix);
            return false;
        }
        c->executable = xstrndup(s.data, s.len);
        if (c->executable == NULL) {
            goto oom;
        }

        sv = obj_get(cv, "subcommands");
        if (sv != NULL) {
            size_t sc;
            if (sv->type != JSON_ARRAY) {
                (void)snprintf(err, cap, "field '%s.subcommands' must be an array", cprefix);
                return false;
            }
            sc = sv->as.array.count;
            if (sc > 32u) {
                (void)snprintf(err, cap, "field '%s.subcommands' must contain 0..32 entries",
                               cprefix);
                return false;
            }
            if (sc > 0u) {
                c->subs = (CliExtSub*)calloc(sc, sizeof(CliExtSub));
                if (c->subs == NULL) {
                    goto oom;
                }
                c->sub_count = sc;
                for (j = 0; j < sc; ++j) {
                    CliExtSub* sub = &c->subs[j];
                    const JsonValue* subv = sv->as.array.items[j];
                    const JsonValue* uv;
                    char sprefix[112];
                    size_t k;
                    (void)snprintf(sprefix, sizeof(sprefix), "%s.subcommands[%lu]", cprefix,
                                   (unsigned long)j);
                    if (subv == NULL || subv->type != JSON_OBJECT) {
                        (void)snprintf(err, cap, "field '%s' must be an object", sprefix);
                        return false;
                    }
                    if (!cli_ext_check_fields(subv, sub_fields, 3u, sprefix, err, cap)) {
                        return false;
                    }
                    if (!cli_ext_req_str(subv, "name", sprefix, &s, err, cap)) {
                        return false;
                    }
                    if (!cli_ext_valid_cmd_name(&s)) {
                        (void)snprintf(err, cap,
                                       "field '%s.name' must match [a-z][a-z0-9-]{0,31}",
                                       sprefix);
                        return false;
                    }
                    for (k = 0; k < j; ++k) {
                        if (cli_ext_str_eq_jstr(c->subs[k].name, &s)) {
                            (void)snprintf(err, cap, "duplicate subcommand name '%.*s'",
                                           (int)s.len, s.data);
                            return false;
                        }
                    }
                    sub->name = xstrndup(s.data, s.len);
                    if (sub->name == NULL) {
                        goto oom;
                    }
                    if (!cli_ext_req_str(subv, "summary", sprefix, &s, err, cap)) {
                        return false;
                    }
                    if (!cli_ext_valid_line(&s, 160u)) {
                        (void)snprintf(err, cap,
                                       "field '%s.summary' must be 1..160 bytes on a single line "
                                       "without control characters",
                                       sprefix);
                        return false;
                    }
                    sub->summary = xstrndup(s.data, s.len);
                    if (sub->summary == NULL) {
                        goto oom;
                    }
                    uv = obj_get(subv, "usage");
                    if (uv != NULL) {
                        if (uv->type != JSON_STRING) {
                            (void)snprintf(err, cap, "field '%s.usage' must be a string", sprefix);
                            return false;
                        }
                        if (!cli_ext_valid_line(&uv->as.string, 240u)) {
                            (void)snprintf(err, cap,
                                           "field '%s.usage' must be 1..240 bytes on a single "
                                           "line without control characters",
                                           sprefix);
                            return false;
                        }
                        sub->usage = xstrndup(uv->as.string.data, uv->as.string.len);
                        if (sub->usage == NULL) {
                            goto oom;
                        }
                    }
                }
            }
        }
    }
    return true;

oom:
    (void)snprintf(err, cap, "out of memory");
    return false;
}

/* ---- discovery ----------------------------------------------------------- */

static void cli_ext_add_root(StrList* roots, const char* cwd, const char* path) {
    char* abs;
    size_t i;
    if (path == NULL || path[0] == '\0') {
        return;
    }
    abs = normalize_abs(cwd, path);
    if (abs == NULL) {
        return;
    }
    for (i = 0; i < roots->count; ++i) {
        if (path_equal(roots->items[i], abs)) {
            free(abs);
            return;
        }
    }
    sl_push(roots, abs);
}

static int cli_ext_cmp_names(const void* a, const void* b) {
    const char* sa = *(const char* const*)a;
    const char* sb = *(const char* const*)b;
    return strcmp(sa, sb);
}

/* Enumerate direct child directory names, sorted by UTF-8 bytes.  Returns
 * false on an enumeration error (g_os_error describes it). */
static bool cli_ext_list_subdirs(const char* root, char*** out_names, size_t* out_count) {
    StrList names;
    *out_names = NULL;
    *out_count = 0;
    sl_init(&names);
#if defined(_WIN32)
    {
        Buf pat;
        wchar_t* wpat;
        WIN32_FIND_DATAW fd;
        HANDLE h;
        DWORD last;
        buf_init(&pat);
        buf_puts(&pat, root);
        if (pat.len > 0 && pat.data[pat.len - 1] != '\\' && pat.data[pat.len - 1] != '/') {
            buf_putc(&pat, '\\');
        }
        buf_puts(&pat, "*");
        if (pat.oom) {
            buf_free(&pat);
            return false;
        }
        wpat = win_from_utf8(pat.data);
        buf_free(&pat);
        if (wpat == NULL) {
            return false;
        }
        h = FindFirstFileW(wpat, &fd);
        free(wpat);
        if (h == INVALID_HANDLE_VALUE) {
            capture_os_error();
            return false;
        }
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                continue;
            }
            {
                char* u = win_to_utf8(fd.cFileName);
                if (u != NULL) {
                    sl_push(&names, u);
                }
            }
        } while (FindNextFileW(h, &fd));
        last = GetLastError();
        (void)FindClose(h);
        if (last != ERROR_NO_MORE_FILES) {
            sl_free(&names);
            g_os_error = (unsigned long)last;
            return false;
        }
    }
#else
    {
        DIR* d = opendir(root);
        struct dirent* ent;
        if (d == NULL) {
            capture_os_error();
            return false;
        }
        for (;;) {
            ent = readdir(d);
            if (ent == NULL) {
                break;
            }
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                continue;
            }
            {
                char* full = path_join(root, ent->d_name);
                bool isdir = false;
                if (full != NULL) {
                    struct stat st;
                    if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
                        isdir = true;
                    }
                    free(full);
                }
                if (isdir) {
                    char* u = xstrdup(ent->d_name);
                    if (u != NULL) {
                        sl_push(&names, u);
                    }
                }
            }
        }
        (void)closedir(d);
    }
#endif
    if (names.oom) {
        sl_free(&names);
        return false;
    }
    if (names.count > 1u) {
        qsort(names.items, names.count, sizeof(char*), cli_ext_cmp_names);
    }
    *out_names = names.items;
    *out_count = names.count;
    return true;
}

static bool cli_ext_file_size(const char* path, uint64_t* out) {
#if defined(_WIN32)
    wchar_t* w = win_from_utf8(path);
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (w == NULL) {
        return false;
    }
    if (!GetFileAttributesExW(w, GetFileExInfoStandard, &fad)) {
        capture_os_error();
        free(w);
        return false;
    }
    free(w);
    *out = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    return true;
#else
    struct stat st;
    if (stat(path, &st) != 0) {
        capture_os_error();
        return false;
    }
    *out = (uint64_t)st.st_size;
    return true;
#endif
}

static void cli_ext_load_manifest(CliExtSet* set, const char* dir_abs,
                                  const char* manifest_abs) {
    unsigned char* data = NULL;
    size_t len = 0;
    uint64_t fsize = 0;
    JsonValue* root = NULL;
    char jerr[256];
    char reason[400];
    CliExtManifest m;

    memset(&m, 0, sizeof(m));
    m.manifest_path = xstrdup(manifest_abs);
    m.dir = xstrdup(dir_abs);
    if (m.manifest_path == NULL || m.dir == NULL) {
        cli_ext_warnf(set, "ignoring CLI extension manifest '%s': out of memory", manifest_abs);
        cli_ext_free_manifest_contents(&m);
        return;
    }

    if (!cli_ext_file_size(manifest_abs, &fsize)) {
        (void)snprintf(reason, sizeof(reason), "cannot read manifest");
        goto invalid;
    }
    if (fsize > (uint64_t)CLI_EXT_MANIFEST_LIMIT) {
        (void)snprintf(reason, sizeof(reason), "manifest exceeds 256 KiB");
        goto invalid;
    }
    if (!plat_read_file(manifest_abs, &data, &len)) {
        (void)snprintf(reason, sizeof(reason), "cannot read manifest");
        goto invalid;
    }
    if (len > CLI_EXT_MANIFEST_LIMIT) {
        (void)snprintf(reason, sizeof(reason), "manifest exceeds 256 KiB");
        goto invalid;
    }
    if (!json_parse(data, len, &root, jerr, sizeof(jerr))) {
        (void)snprintf(reason, sizeof(reason), "invalid JSON: %s", jerr);
        goto invalid;
    }
    if (!cli_ext_validate_manifest(root, &m, reason, sizeof(reason))) {
        goto invalid;
    }

    json_free(root);
    free(data);
    {
        size_t k;
        if (set->manifest_count == set->manifest_cap) {
            size_t nc = set->manifest_cap ? set->manifest_cap * 2u : 8u;
            CliExtManifest* grown =
                (CliExtManifest*)realloc(set->manifests, nc * sizeof(CliExtManifest));
            if (grown == NULL) {
                cli_ext_free_manifest_contents(&m);
                return;
            }
            set->manifests = grown;
            set->manifest_cap = nc;
        }
        for (k = 0; k < m.command_count; ++k) {
            m.commands[k].manifest_index = set->manifest_count;
        }
        set->manifests[set->manifest_count++] = m;
    }
    return;

invalid:
    cli_ext_warnf(set, "ignoring CLI extension manifest '%s': %s", manifest_abs, reason);
    json_free(root);
    free(data);
    cli_ext_free_manifest_contents(&m);
}

static int cli_ext_cmp_conflicts(const void* a, const void* b) {
    const CliExtConflict* ca = (const CliExtConflict*)a;
    const CliExtConflict* cb = (const CliExtConflict*)b;
    return strcmp(ca->name, cb->name);
}

static CliExtConflict* cli_ext_find_conflict(const CliExtSet* set, const char* name) {
    size_t i;
    for (i = 0; i < set->conflict_count; ++i) {
        if (strcmp(set->conflicts[i].name, name) == 0) {
            return &set->conflicts[i];
        }
    }
    return NULL;
}

static void cli_ext_build_conflicts(CliExtSet* set) {
    CliExtConflict* all = NULL;
    size_t count = 0;
    size_t cap = 0;
    size_t mi;
    size_t ci;
    size_t i;
    size_t k;

    for (mi = 0; mi < set->manifest_count; ++mi) {
        const CliExtManifest* m = &set->manifests[mi];
        for (ci = 0; ci < m->command_count; ++ci) {
            const CliExtCmd* c = &m->commands[ci];
            CliExtConflict* g = NULL;
            size_t* grown;
            if (cli_ext_is_builtin(c->name)) {
                continue;
            }
            for (k = 0; k < count; ++k) {
                if (strcmp(all[k].name, c->name) == 0) {
                    g = &all[k];
                    break;
                }
            }
            if (g == NULL) {
                if (count == cap) {
                    size_t nc = cap ? cap * 2u : 8u;
                    CliExtConflict* bigger =
                        (CliExtConflict*)realloc(all, nc * sizeof(CliExtConflict));
                    if (bigger == NULL) {
                        goto finish;
                    }
                    all = bigger;
                    cap = nc;
                }
                g = &all[count];
                memset(g, 0, sizeof(*g));
                g->name = xstrdup(c->name);
                if (g->name == NULL) {
                    goto finish;
                }
                count++;
            }
            grown = (size_t*)realloc(g->manifest_indices, (g->count + 1u) * sizeof(size_t));
            if (grown == NULL) {
                goto finish;
            }
            g->manifest_indices = grown;
            g->manifest_indices[g->count++] = mi;
        }
    }

finish:
    {
        size_t outn = 0;
        for (i = 0; i < count; ++i) {
            if (all[i].count >= 2u) {
                all[outn++] = all[i];
            } else {
                free(all[i].name);
                free(all[i].manifest_indices);
            }
        }
        count = outn;
        if (count > 1u) {
            qsort(all, count, sizeof(CliExtConflict), cli_ext_cmp_conflicts);
        }
        set->conflicts = all;
        set->conflict_count = count;
    }
    for (i = 0; i < count; ++i) {
        Buf b;
        buf_init(&b);
        buf_puts(&b, "CLI extension command '");
        buf_puts(&b, all[i].name);
        buf_puts(&b, "' is disabled because it is declared by multiple manifests: ");
        for (k = 0; k < all[i].count; ++k) {
            if (k > 0) {
                buf_puts(&b, ", ");
            }
            buf_puts(&b, set->manifests[all[i].manifest_indices[k]].manifest_path);
        }
        if (!b.oom) {
            sl_push(&set->warnings, buf_take(&b));
        } else {
            buf_free(&b);
        }
    }
}

static void cli_ext_discover(CliExtSet* set) {
    char* cwd;
    StrList roots;
    size_t ri;

    memset(set, 0, sizeof(*set));
    sl_init(&set->warnings);
    sl_init(&roots);
    cwd = plat_get_cwd();

    if (cwd != NULL) {
        char* env = plat_getenv_utf8("JADEER_EXTENSION_PATH");
        if (env != NULL) {
            const char* p = env;
            for (;;) {
                const char* semi = strchr(p, ';');
                size_t n = semi != NULL ? (size_t)(semi - p) : strlen(p);
                if (n > 0) {
                    char* piece = xstrndup(p, n);
                    if (piece != NULL) {
                        cli_ext_add_root(&roots, cwd, piece);
                        free(piece);
                    }
                }
                if (semi == NULL) {
                    break;
                }
                p = semi + 1;
            }
            free(env);
        }
        {
            char* extdir = path_join(cwd, "extensions");
            if (extdir != NULL) {
                cli_ext_add_root(&roots, cwd, extdir);
                free(extdir);
            }
        }
    }

    for (ri = 0; ri < roots.count; ++ri) {
        const char* root = roots.items[ri];
        char** names = NULL;
        size_t n = 0;
        size_t di;
        if (!plat_is_directory(root)) {
            continue;
        }
        if (!cli_ext_list_subdirs(root, &names, &n)) {
            char oserr[640];
            (void)snprintf(oserr, sizeof(oserr), "%s", os_error_text());
            cli_ext_warnf(set, "cannot read CLI extension directory '%s': %s", root, oserr);
            continue;
        }
        for (di = 0; di < n; ++di) {
            char* sub = path_join(root, names[di]);
            if (sub != NULL) {
                char* mp = path_join(sub, CLI_EXT_MANIFEST_FILE);
                if (mp != NULL) {
                    if (plat_is_regular_file(mp)) {
                        cli_ext_load_manifest(set, sub, mp);
                    }
                    free(mp);
                }
                free(sub);
            }
            free(names[di]);
        }
        free(names);
    }

    sl_free(&roots);
    free(cwd);
    cli_ext_build_conflicts(set);
}

static void cli_ext_free_set(CliExtSet* set) {
    size_t i;
    for (i = 0; i < set->manifest_count; ++i) {
        cli_ext_free_manifest_contents(&set->manifests[i]);
    }
    free(set->manifests);
    for (i = 0; i < set->conflict_count; ++i) {
        free(set->conflicts[i].name);
        free(set->conflicts[i].manifest_indices);
    }
    free(set->conflicts);
    sl_free(&set->warnings);
    memset(set, 0, sizeof(*set));
}

/* ---- help ---------------------------------------------------------------- */

typedef struct CliExtHelpEntry {
    const CliExtCmd* cmd;
    const CliExtManifest* manifest;
} CliExtHelpEntry;

static int cli_ext_cmp_help(const void* a, const void* b) {
    const CliExtHelpEntry* ea = (const CliExtHelpEntry*)a;
    const CliExtHelpEntry* eb = (const CliExtHelpEntry*)b;
    return strcmp(ea->cmd->name, eb->cmd->name);
}

static void cli_ext_print_help_section(const CliExtSet* set) {
    CliExtHelpEntry* entries = NULL;
    size_t count = 0;
    size_t cap = 0;
    size_t mi;
    size_t ci;
    size_t i;

    for (mi = 0; mi < set->manifest_count; ++mi) {
        const CliExtManifest* m = &set->manifests[mi];
        for (ci = 0; ci < m->command_count; ++ci) {
            const CliExtCmd* c = &m->commands[ci];
            if (cli_ext_is_builtin(c->name) || cli_ext_find_conflict(set, c->name) != NULL) {
                continue;
            }
            if (count == cap) {
                size_t nc = cap ? cap * 2u : 8u;
                CliExtHelpEntry* bigger =
                    (CliExtHelpEntry*)realloc(entries, nc * sizeof(CliExtHelpEntry));
                if (bigger == NULL) {
                    free(entries);
                    return;
                }
                entries = bigger;
                cap = nc;
            }
            entries[count].cmd = c;
            entries[count].manifest = m;
            count++;
        }
    }
    if (count == 0) {
        free(entries);
        return;
    }
    if (count > 1u) {
        qsort(entries, count, sizeof(CliExtHelpEntry), cli_ext_cmp_help);
    }

    out_puts("\nExtension commands:\n");
    for (i = 0; i < count; ++i) {
        const CliExtCmd* c = entries[i].cmd;
        const CliExtManifest* m = entries[i].manifest;
        size_t s;
        out_puts("  ");
        out_puts(c->name);
        out_puts(" - ");
        out_puts(c->summary);
        out_puts("\n");
        out_puts("      usage: ");
        out_puts(c->usage);
        out_puts("\n");
        out_puts("      source: ");
        out_puts(m->manifest_path);
        out_puts(" (");
        out_puts(m->name);
        out_puts(" ");
        out_puts(m->version);
        out_puts(")\n");
        if (c->sub_count > 0u) {
            out_puts("      subcommands:\n");
            for (s = 0; s < c->sub_count; ++s) {
                out_puts("        ");
                out_puts(c->subs[s].name);
                out_puts(" - ");
                out_puts(c->subs[s].summary);
                out_puts("\n");
            }
        }
    }
    free(entries);
}

static int cli_ext_top_help(void) {
    CliExtSet set;
    cli_ext_discover(&set);
    out_puts(k_top_help);
    cli_ext_print_help_section(&set);
    (void)fflush(g_out);
    cli_ext_print_warnings(&set);
    cli_ext_free_set(&set);
    return 0;
}

/* ---- environment override + child process -------------------------------- */

static bool cli_ext_env_save(const char* name, char** out_old, bool* out_had) {
    *out_old = NULL;
    *out_had = false;
#if defined(_WIN32)
    {
        wchar_t* wn = win_from_utf8(name);
        DWORD n;
        wchar_t* wv;
        if (wn == NULL) {
            return false;
        }
        SetLastError(ERROR_SUCCESS);
        n = GetEnvironmentVariableW(wn, NULL, 0);
        if (n == 0) {
            DWORD e = GetLastError();
            free(wn);
            if (e == ERROR_ENVVAR_NOT_FOUND) {
                return true;
            }
            if (e == ERROR_SUCCESS) {
                *out_old = xstrdup("");
                *out_had = true;
                return *out_old != NULL;
            }
            return false;
        }
        wv = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
        if (wv == NULL) {
            free(wn);
            return false;
        }
        if (GetEnvironmentVariableW(wn, wv, n) != n - 1u) {
            free(wv);
            free(wn);
            return false;
        }
        free(wn);
        *out_old = win_to_utf8(wv);
        free(wv);
        *out_had = true;
        return *out_old != NULL;
    }
#else
    {
        const char* v = getenv(name);
        if (v != NULL) {
            *out_old = xstrdup(v);
            *out_had = true;
            if (*out_old == NULL) {
                return false;
            }
        }
        return true;
    }
#endif
}

static bool cli_ext_env_set(const char* name, const char* value) {
#if defined(_WIN32)
    wchar_t* wn = win_from_utf8(name);
    wchar_t* wv = win_from_utf8(value);
    BOOL ok = 0;
    if (wn != NULL && wv != NULL) {
        ok = SetEnvironmentVariableW(wn, wv);
    }
    free(wn);
    free(wv);
    return ok != 0;
#else
    return setenv(name, value, 1) == 0;
#endif
}

static bool cli_ext_env_restore(const char* name, char* old, bool had_old) {
#if defined(_WIN32)
    wchar_t* wn = win_from_utf8(name);
    BOOL ok = 0;
    if (wn != NULL) {
        if (had_old) {
            wchar_t* wv = win_from_utf8(old != NULL ? old : "");
            if (wv != NULL) {
                ok = SetEnvironmentVariableW(wn, wv);
                free(wv);
            }
        } else {
            ok = SetEnvironmentVariableW(wn, NULL);
        }
        free(wn);
    }
    return ok != 0;
#else
    if (had_old) {
        return setenv(name, old != NULL ? old : "", 1) == 0;
    }
    return unsetenv(name) == 0;
#endif
}

#if defined(_WIN32)

static volatile LONG g_cli_ext_ctrl_seen = 0;

static BOOL WINAPI cli_ext_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT) {
        (void)InterlockedExchange(&g_cli_ext_ctrl_seen, 1);
        return TRUE;
    }
    return FALSE;
}

/* Start the resolved executable with the caller's inherited std handles and
 * wait for it.  Returns false with a reason in errbuf when it cannot start
 * or cannot be waited for. */
static bool cli_ext_spawn_wait(const char* exe, char* const* child_argv, int* out_code,
                               char* errbuf, size_t errcap) {
    wchar_t* wexe = NULL;
    wchar_t* wcwd = NULL;
    wchar_t* wcmd = NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE dup[3];
    HANDLE src[3];
    bool handler_installed = false;
    DWORD code = 0;
    DWORD waitrc;
    bool ok = false;
    char* cwd = plat_get_cwd();
    size_t i;

    for (i = 0; i < 3u; ++i) {
        dup[i] = INVALID_HANDLE_VALUE;
        src[i] = NULL;
    }
    memset(&pi, 0, sizeof(pi));
    if (cwd == NULL) {
        (void)snprintf(errbuf, errcap, "failed to start: cannot read current directory");
        goto cleanup;
    }
    wexe = win_from_utf8(exe);
    wcwd = win_from_utf8(cwd);
    wcmd = win_make_command_line(child_argv);
    if (wexe == NULL || wcwd == NULL || wcmd == NULL) {
        (void)snprintf(errbuf, errcap, "failed to start: out of memory");
        goto cleanup;
    }

    src[0] = GetStdHandle(STD_INPUT_HANDLE);
    src[1] = GetStdHandle(STD_OUTPUT_HANDLE);
    src[2] = GetStdHandle(STD_ERROR_HANDLE);
    for (i = 0; i < 3u; ++i) {
        if (src[i] != NULL && src[i] != INVALID_HANDLE_VALUE) {
            (void)DuplicateHandle(GetCurrentProcess(), src[i], GetCurrentProcess(), &dup[i], 0,
                                  TRUE, DUPLICATE_SAME_ACCESS);
        }
        if (dup[i] == INVALID_HANDLE_VALUE) {
            SECURITY_ATTRIBUTES sa;
            memset(&sa, 0, sizeof(sa));
            sa.nLength = (DWORD)sizeof(sa);
            sa.bInheritHandle = TRUE;
            dup[i] = CreateFileW(L"NUL", (i == 0u) ? GENERIC_READ : GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
        }
        if (dup[i] == INVALID_HANDLE_VALUE) {
            capture_os_error();
            (void)snprintf(errbuf, errcap, "failed to start: cannot prepare standard handles: %s",
                           os_error_text());
            goto cleanup;
        }
    }

    memset(&si, 0, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = dup[0];
    si.hStdOutput = dup[1];
    si.hStdError = dup[2];

    if (!CreateProcessW(wexe, wcmd, NULL, NULL, TRUE, 0, NULL, wcwd, &si, &pi)) {
        capture_os_error();
        (void)snprintf(errbuf, errcap, "failed to start: %s", os_error_text());
        goto cleanup;
    }

    handler_installed = SetConsoleCtrlHandler(cli_ext_ctrl_handler, TRUE) != 0;
    waitrc = WaitForSingleObject(pi.hProcess, INFINITE);
    if (handler_installed) {
        (void)SetConsoleCtrlHandler(cli_ext_ctrl_handler, FALSE);
        handler_installed = false;
    }
    if (waitrc == WAIT_FAILED) {
        capture_os_error();
        (void)snprintf(errbuf, errcap, "failed to wait for child: %s", os_error_text());
        (void)CloseHandle(pi.hThread);
        (void)CloseHandle(pi.hProcess);
        goto cleanup;
    }
    if (!GetExitCodeProcess(pi.hProcess, &code)) {
        capture_os_error();
        (void)snprintf(errbuf, errcap, "failed to query child exit code: %s", os_error_text());
        (void)CloseHandle(pi.hThread);
        (void)CloseHandle(pi.hProcess);
        goto cleanup;
    }
    (void)CloseHandle(pi.hThread);
    (void)CloseHandle(pi.hProcess);
    *out_code = (code == 0xC000013Au) ? 130 : (int)code;
    ok = true;

cleanup:
    if (handler_installed) {
        (void)SetConsoleCtrlHandler(cli_ext_ctrl_handler, FALSE);
    }
    for (i = 0; i < 3u; ++i) {
        if (dup[i] != INVALID_HANDLE_VALUE) {
            (void)CloseHandle(dup[i]);
        }
    }
    free(wexe);
    free(wcwd);
    free(wcmd);
    free(cwd);
    return ok;
}

#else /* POSIX */

static volatile sig_atomic_t g_cli_ext_signal_seen = 0;

static void cli_ext_signal_handler(int sig) {
    (void)sig;
    g_cli_ext_signal_seen = 1;
}

/* Start the resolved executable with execv (no shell), keeping the caller's
 * stdin/stdout/stderr file descriptors, and wait for it. */
static bool cli_ext_spawn_wait(const char* exe, char* const* child_argv, int* out_code,
                               char* errbuf, size_t errcap) {
    int fds[2];
    pid_t pid;
    int status = 0;
    int exec_errno = 0;
    ssize_t got;
    struct sigaction sa;
    struct sigaction old_int;
    struct sigaction old_term;
    struct sigaction old_hup;
    bool have_int = false;
    bool have_term = false;
    bool have_hup = false;
    bool ok = false;

    if (pipe(fds) != 0) {
        (void)snprintf(errbuf, errcap, "failed to start: pipe: %s", strerror(errno));
        return false;
    }
    (void)fcntl(fds[1], F_SETFD, FD_CLOEXEC);

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = cli_ext_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    if (sigaction(SIGINT, &sa, &old_int) == 0) {
        have_int = true;
    }
    if (sigaction(SIGTERM, &sa, &old_term) == 0) {
        have_term = true;
    }
    if (sigaction(SIGHUP, &sa, &old_hup) == 0) {
        have_hup = true;
    }

    pid = fork();
    if (pid < 0) {
        (void)snprintf(errbuf, errcap, "failed to start: fork: %s", strerror(errno));
        (void)close(fds[0]);
        (void)close(fds[1]);
        goto restore_signals;
    }
    if (pid == 0) {
        struct sigaction dfl;
        memset(&dfl, 0, sizeof(dfl));
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        (void)sigaction(SIGINT, &dfl, NULL);
        (void)sigaction(SIGTERM, &dfl, NULL);
        (void)sigaction(SIGHUP, &dfl, NULL);
        (void)close(fds[0]);
        execv(exe, child_argv);
        exec_errno = errno;
        (void)write(fds[1], &exec_errno, sizeof(exec_errno));
        _exit(127);
    }

    (void)close(fds[1]);
    for (;;) {
        got = read(fds[0], &exec_errno, sizeof(exec_errno));
        if (got < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    (void)close(fds[0]);
    if (got == (ssize_t)sizeof(exec_errno)) {
        (void)snprintf(errbuf, errcap, "exec failed: %s", strerror(exec_errno));
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        goto restore_signals;
    }

    for (;;) {
        pid_t w = waitpid(pid, &status, 0);
        if (w == pid) {
            break;
        }
        if (w < 0 && errno == EINTR) {
            continue;
        }
        (void)snprintf(errbuf, errcap, "failed to wait for child: %s", strerror(errno));
        goto restore_signals;
    }
    if (WIFEXITED(status)) {
        *out_code = WEXITSTATUS(status);
        ok = true;
    } else if (WIFSIGNALED(status)) {
        *out_code = 128 + WTERMSIG(status);
        ok = true;
    } else {
        *out_code = 1;
        ok = true;
    }

restore_signals:
    if (have_int) {
        (void)sigaction(SIGINT, &old_int, NULL);
    }
    if (have_term) {
        (void)sigaction(SIGTERM, &old_term, NULL);
    }
    if (have_hup) {
        (void)sigaction(SIGHUP, &old_hup, NULL);
    }
    return ok;
}

#endif

static bool cli_ext_run_child(const CliExtManifest* m, const CliExtCmd* c, const char* exe,
                              char* const* child_argv, int* out_code, char* errbuf,
                              size_t errcap) {
    const char* names[3];
    const char* values[3];
    char* old[3];
    bool had[3];
    bool saved[3];
    int i;
    bool ok = false;

    names[0] = "JADEER_CLI_EXTENSION_ROOT";
    names[1] = "JADEER_CLI_EXTENSION_MANIFEST";
    names[2] = "JADEER_CLI_EXTENSION_COMMAND";
    values[0] = m->dir;
    values[1] = m->manifest_path;
    values[2] = c->name;
    for (i = 0; i < 3; ++i) {
        old[i] = NULL;
        had[i] = false;
        saved[i] = false;
    }
    for (i = 0; i < 3; ++i) {
        if (!cli_ext_env_save(names[i], &old[i], &had[i])) {
            (void)snprintf(errbuf, errcap, "failed to start: cannot read environment");
            goto restore;
        }
        saved[i] = true;
    }
    for (i = 0; i < 3; ++i) {
        if (!cli_ext_env_set(names[i], values[i])) {
            (void)snprintf(errbuf, errcap, "failed to start: cannot set environment");
            goto restore;
        }
    }
    ok = cli_ext_spawn_wait(exe, child_argv, out_code, errbuf, errcap);

restore:
    for (i = 0; i < 3; ++i) {
        if (saved[i]) {
            (void)cli_ext_env_restore(names[i], old[i], had[i]);
        }
        free(old[i]);
    }
    return ok;
}

static char* cli_ext_resolve_executable(const CliExtManifest* m, const CliExtCmd* c) {
    Buf b;
    const char* p;
    buf_init(&b);
    buf_puts(&b, m->dir);
    p = c->executable;
    while (*p != '\0') {
        const char* s = p;
        size_t n;
        while (*p != '\0' && *p != '/' && *p != '\\') {
            p++;
        }
        n = (size_t)(p - s);
        if (*p != '\0') {
            p++;
        }
        if (n == 0 || (n == 1u && s[0] == '.')) {
            continue;
        }
#if defined(_WIN32)
        if (b.len > 0 && b.data[b.len - 1] != '\\' && b.data[b.len - 1] != '/') {
            buf_putc(&b, '\\');
        }
#else
        if (b.len > 0 && b.data[b.len - 1] != '/') {
            buf_putc(&b, '/');
        }
#endif
        buf_append(&b, s, n);
    }
    if (b.oom) {
        buf_free(&b);
        return NULL;
    }
    return buf_take(&b);
}

static const char* cli_ext_check_executable(const char* exe) {
    if (!plat_path_exists(exe)) {
        return "executable not found";
    }
    if (!plat_is_regular_file(exe)) {
        return "executable is not a regular file";
    }
#if !defined(_WIN32)
    if (access(exe, X_OK) != 0) {
        return "executable is not executable";
    }
#endif
    if (!plat_file_readable(exe)) {
        return "executable is not readable";
    }
    return NULL;
}

static void cli_ext_conflict_error(const CliExtSet* set, const CliExtConflict* c) {
    size_t k;
    fputs("jadeer: error: CLI extension command '", g_err);
    fputs(c->name, g_err);
    fputs("' is declared by multiple manifests: ", g_err);
    for (k = 0; k < c->count; ++k) {
        if (k > 0) {
            fputs(", ", g_err);
        }
        fputs(set->manifests[c->manifest_indices[k]].manifest_path, g_err);
    }
    fputc('\n', g_err);
    (void)fflush(g_err);
}

/* Returns true when argv[1] was consumed as an extension command (including a
 * conflict error).  Returns false when it is unknown; discovery warnings have
 * already been written to stderr, and the caller prints the usage error. */
static bool cli_ext_handle_command(int argc, char** argv, int* out_rc) {
    CliExtSet set;
    const char* name = argv[1];
    CliExtConflict* conflict;
    bool handled = false;
    int rc = 2;

    cli_ext_discover(&set);
    conflict = cli_ext_find_conflict(&set, name);
    if (conflict != NULL) {
        cli_ext_conflict_error(&set, conflict);
        rc = 3;
        handled = true;
    } else {
        const CliExtManifest* fm = NULL;
        const CliExtCmd* fc = NULL;
        size_t mi;
        size_t ci;
        int matches = 0;
        for (mi = 0; mi < set.manifest_count; ++mi) {
            const CliExtManifest* m = &set.manifests[mi];
            for (ci = 0; ci < m->command_count; ++ci) {
                const CliExtCmd* c = &m->commands[ci];
                if (strcmp(c->name, name) == 0) {
                    matches++;
                    fm = m;
                    fc = c;
                }
            }
        }
        if (matches == 1 && fm != NULL && fc != NULL) {
            char* exe = cli_ext_resolve_executable(fm, fc);
            if (exe == NULL) {
                err_printf("cannot run CLI extension command '%s': failed to start: out of memory (manifest %s)",
                           name, fm->manifest_path);
                rc = 3;
            } else {
                const char* reason = cli_ext_check_executable(exe);
                if (reason != NULL) {
                    err_printf("cannot run CLI extension command '%s': %s: %s (manifest %s)",
                               name, reason, exe, fm->manifest_path);
                    rc = 3;
                } else {
                    char** child_argv = (char**)calloc((size_t)argc, sizeof(char*));
                    if (child_argv == NULL) {
                        err_printf("cannot run CLI extension command '%s': failed to start: out of memory (manifest %s)",
                                   name, fm->manifest_path);
                        rc = 3;
                    } else {
                        char errbuf[512];
                        int code = 3;
                        int a;
                        bool started;
                        child_argv[0] = exe;
                        for (a = 2; a < argc; ++a) {
                            child_argv[a - 1] = argv[a];
                        }
                        errbuf[0] = '\0';
                        (void)fflush(g_out);
                        (void)fflush(g_err);
                        started = cli_ext_run_child(fm, fc, exe, child_argv, &code, errbuf,
                                                    sizeof(errbuf));
                        if (started) {
                            rc = code;
                        } else {
                            if (errbuf[0] == '\0') {
                                (void)snprintf(errbuf, sizeof(errbuf), "failed to start");
                            }
                            err_printf("cannot run CLI extension command '%s': %s: %s (manifest %s)",
                                       name, errbuf, exe, fm->manifest_path);
                            rc = 3;
                        }
                        free(child_argv);
                    }
                }
                free(exe);
            }
            handled = true;
        } else {
            cli_ext_print_warnings(&set);
            handled = false;
        }
    }

    cli_ext_free_set(&set);
    *out_rc = rc;
    return handled;
}
