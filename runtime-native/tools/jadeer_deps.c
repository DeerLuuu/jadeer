/* Offline, vendored-first package manager for `jadeer deps`.
 *
 * Included by jadeer.c after the shared path/JSON/file helpers.  It never
 * downloads anything: packages must already exist under <project>/vendor/<name>.
 */
#include <stdint.h>

typedef struct DepRequirement {
    char* name;
    char* version;
} DepRequirement;

typedef struct DepPackage {
    char* name;
    char* version;
    char* dir_rel;
    char* source_root;
    unsigned char* manifest_raw;
    size_t manifest_len;
    DepRequirement* dependencies;
    size_t dep_count;
    char** export_keys;
    char** export_targets;
    size_t export_count;
    int state; /* 0 = new, 1 = resolving, 2 = resolved */
} DepPackage;

typedef struct DepsContext {
    char* project_dir;
    DepPackage** packages;
    size_t count;
    size_t cap;
    DepRequirement* root_deps;
    size_t root_dep_count;
    char error[1024];
} DepsContext;

static void deps_error(DepsContext* ctx, const char* msg) {
    if (ctx->error[0] == '\0') {
        (void)snprintf(ctx->error, sizeof(ctx->error), "%s", msg);
    }
}

static uint64_t deps_fnv_bytes(uint64_t h, const unsigned char* data, size_t len) {
    size_t i;
    for (i = 0; i < len; ++i) {
        h ^= (uint64_t)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void deps_hash_hex(char out[32], uint64_t h) {
    (void)snprintf(out, 32, "%016llx", (unsigned long long)h);
}

static char* deps_xstrndup(const char* s, size_t n) {
    char* r = (char*)malloc(n + 1u);
    if (r == NULL) {
        return NULL;
    }
    if (n > 0) {
        memcpy(r, s, n);
    }
    r[n] = '\0';
    return r;
}

static bool deps_is_safe_name(const char* name) {
    size_t i;
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    for (i = 0; name[i] != '\0'; ++i) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

static bool deps_is_safe_relpath(const char* path) {
    const char* p;
    if (path == NULL || path[0] == '\0' || path[0] == '/' || path[0] == '\\') {
        return false;
    }
    if ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) {
        if (path[1] == ':') {
            return false;
        }
    }
    p = path;
    while (*p != '\0') {
        if (p[0] == '.' && p[1] == '.') {
            if (p[1] == '\0' || p[2] == '/' || p[2] == '\\' || p[2] == '\0') {
                return false;
            }
        }
        ++p;
    }
    return true;
}

static char* deps_namespace(const char* name) {
    char* r = xstrdup(name);
    char* p;
    if (r == NULL) {
        return NULL;
    }
    for (p = r; *p != '\0'; ++p) {
        if (*p == '-') {
            *p = '_';
        }
    }
    return r;
}

static JsonValue* deps_parse_json_file(DepsContext* ctx, const char* path,
                                       unsigned char** out_raw, size_t* out_len) {
    unsigned char* data = NULL;
    size_t len = 0;
    const unsigned char* json_data;
    size_t json_len;
    JsonValue* root = NULL;
    char jerr[256];
    if (!plat_read_file(path, &data, &len)) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "cannot read %s: %s", path, os_error_text());
        deps_error(ctx, buf);
        return NULL;
    }
    json_data = data;
    json_len = len;
    if (json_len >= 3u && json_data[0] == 0xEFu && json_data[1] == 0xBBu && json_data[2] == 0xBFu) {
        json_data += 3u;
        json_len -= 3u;
    }
    jerr[0] = '\0';
    if (!json_parse(json_data, json_len, &root, jerr, sizeof(jerr))) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "invalid JSON %s: %s", path, jerr);
        free(data);
        deps_error(ctx, buf);
        return NULL;
    }
    if (root == NULL || root->type != JSON_OBJECT) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "invalid %s: top-level value must be an object", path);
        json_free(root);
        free(data);
        deps_error(ctx, buf);
        return NULL;
    }
    if (out_raw != NULL) {
        *out_raw = data;
    } else {
        free(data);
    }
    if (out_len != NULL) {
        *out_len = len;
    }
    return root;
}

static void deps_free_package(DepPackage* p) {
    size_t i;
    if (p == NULL) {
        return;
    }
    free(p->name);
    free(p->version);
    free(p->dir_rel);
    free(p->source_root);
    free(p->manifest_raw);
    for (i = 0; i < p->dep_count; ++i) {
        free(p->dependencies[i].name);
        free(p->dependencies[i].version);
    }
    free(p->dependencies);
    for (i = 0; i < p->export_count; ++i) {
        free(p->export_keys[i]);
        free(p->export_targets[i]);
    }
    free(p->export_keys);
    free(p->export_targets);
    free(p);
}

static void deps_free_context(DepsContext* ctx) {
    size_t i;
    for (i = 0; i < ctx->count; ++i) {
        deps_free_package(ctx->packages[i]);
    }
    free(ctx->packages);
    for (i = 0; i < ctx->root_dep_count; ++i) {
        free(ctx->root_deps[i].name);
        free(ctx->root_deps[i].version);
    }
    free(ctx->root_deps);
    free(ctx->project_dir);
}

static DepPackage* deps_find_package(DepsContext* ctx, const char* name) {
    size_t i;
    for (i = 0; i < ctx->count; ++i) {
        if (strcmp(ctx->packages[i]->name, name) == 0) {
            return ctx->packages[i];
        }
    }
    return NULL;
}

static bool deps_read_requirements(DepsContext* ctx, JsonValue* root, const char* manifest_path,
                                   DepRequirement** out_deps, size_t* out_count) {
    const JsonValue* deps = obj_get(root, "dependencies");
    DepRequirement* result = NULL;
    size_t count = 0;
    size_t i;
    *out_deps = NULL;
    *out_count = 0;
    if (deps == NULL) {
        return true;
    }
    if (deps->type != JSON_OBJECT) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "%s: dependencies must be an object", manifest_path);
        deps_error(ctx, buf);
        return false;
    }
    count = deps->as.object.count;
    if (count > 0) {
        result = (DepRequirement*)calloc(count, sizeof(DepRequirement));
        if (result == NULL) {
            deps_error(ctx, "out of memory");
            return false;
        }
    }
    for (i = 0; i < count; ++i) {
        const JStr* name = &deps->as.object.keys[i];
        const JsonValue* value = deps->as.object.values[i];
        const JsonValue* ver = NULL;
        char* nm = deps_xstrndup(name->data, name->len);
        if (nm == NULL || !deps_is_safe_name(nm)) {
            char buf[1024];
            (void)snprintf(buf, sizeof(buf), "%s: invalid dependency name '%s'", manifest_path, nm == NULL ? "" : nm);
            free(nm);
            deps_error(ctx, buf);
            goto fail;
        }
        if (value->type != JSON_OBJECT) {
            char buf[1024];
            (void)snprintf(buf, sizeof(buf), "%s: dependency '%s' must be an object like { \"version\": \"0.1.0\" }", manifest_path, nm);
            free(nm);
            deps_error(ctx, buf);
            goto fail;
        }
        if (obj_get(value, "path") != NULL) {
            char buf[1024];
            (void)snprintf(buf, sizeof(buf), "%s: path dependencies are not supported; place '%s' under vendor/", manifest_path, nm);
            free(nm);
            deps_error(ctx, buf);
            goto fail;
        }
        if (obj_get(value, "git") != NULL || obj_get(value, "registry") != NULL || obj_get(value, "version") == NULL) {
            char buf[1024];
            (void)snprintf(buf, sizeof(buf), "%s: dependency '%s' must use a vendored version (only { \"version\": \"...\" } is supported)", manifest_path, nm);
            free(nm);
            deps_error(ctx, buf);
            goto fail;
        }
        ver = obj_get(value, "version");
        if (!jv_is_string(ver)) {
            char buf[1024];
            (void)snprintf(buf, sizeof(buf), "%s: dependency '%s'.version must be a string", manifest_path, nm);
            free(nm);
            deps_error(ctx, buf);
            goto fail;
        }
        result[i].name = nm;
        result[i].version = deps_xstrndup(ver->as.string.data, ver->as.string.len);
        if (result[i].version == NULL) {
            deps_error(ctx, "out of memory");
            goto fail;
        }
    }
    *out_deps = result;
    *out_count = count;
    return true;
fail:
    for (i = 0; i < count; ++i) {
        free(result[i].name);
        free(result[i].version);
    }
    free(result);
    return false;
}

static bool deps_add_package(DepsContext* ctx, DepPackage* pkg) {
    if (ctx->count == ctx->cap) {
        size_t new_cap = ctx->cap == 0 ? 8 : ctx->cap * 2;
        DepPackage** next = (DepPackage**)realloc(ctx->packages, new_cap * sizeof(DepPackage*));
        if (next == NULL) {
            deps_error(ctx, "out of memory");
            return false;
        }
        ctx->packages = next;
        ctx->cap = new_cap;
    }
    ctx->packages[ctx->count++] = pkg;
    return true;
}

static bool deps_resolve(DepsContext* ctx, const char* name, const char* version_spec) {
    DepPackage* existing;
    char dir_rel_buf[1024];
    char package_dir_buf[2048];
    char manifest_path[2048];
    JsonValue* root = NULL;
    unsigned char* raw = NULL;
    size_t raw_len = 0;
    DepPackage* pkg;
    const JsonValue* v;
    size_t i;

    existing = deps_find_package(ctx, name);
    if (existing != NULL) {
        if (existing->state == 1) {
            char buf[1024];
            (void)snprintf(buf, sizeof(buf), "dependency cycle detected at '%s'", name);
            deps_error(ctx, buf);
            return false;
        }
        if (version_spec != NULL && strcmp(existing->version, version_spec) != 0) {
            char buf[1024];
            (void)snprintf(buf, sizeof(buf), "version conflict for '%s': requested %s, vendored %s", name, version_spec, existing->version);
            deps_error(ctx, buf);
            return false;
        }
        return true;
    }
    if (!deps_is_safe_name(name)) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "invalid package name '%s'", name);
        deps_error(ctx, buf);
        return false;
    }
    (void)snprintf(dir_rel_buf, sizeof(dir_rel_buf), "vendor/%s", name);
    (void)snprintf(manifest_path, sizeof(manifest_path), "%s/%s/jadeer.json", ctx->project_dir, dir_rel_buf);
    (void)snprintf(package_dir_buf, sizeof(package_dir_buf), "%s/%s", ctx->project_dir, dir_rel_buf);
    if (!plat_is_directory(package_dir_buf) || !plat_is_regular_file(manifest_path)) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "missing vendored package '%s'; expected vendor/%s/jadeer.json (download/extract it manually)", name, name);
        deps_error(ctx, buf);
        return false;
    }
    root = deps_parse_json_file(ctx, manifest_path, &raw, &raw_len);
    if (root == NULL) {
        return false;
    }
    v = obj_get(root, "name");
    if (v != NULL && !jv_is_string(v)) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "%s: package name must be a string", manifest_path);
        deps_error(ctx, buf);
        json_free(root);
        free(raw);
        return false;
    }
    if (v != NULL && !jstr_is(&v->as.string, name)) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "%s: package name does not match vendor directory '%s'", manifest_path, name);
        deps_error(ctx, buf);
        json_free(root);
        free(raw);
        return false;
    }
    v = obj_get(root, "version");
    if (v != NULL && !jv_is_string(v)) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "%s: package version must be a string", manifest_path);
        deps_error(ctx, buf);
        json_free(root);
        free(raw);
        return false;
    }
    if (v != NULL && version_spec != NULL && !jstr_is(&v->as.string, version_spec)) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "version mismatch for '%s': manifest has %.*s, dependency requires %s", name, (int)v->as.string.len, v->as.string.data, version_spec);
        deps_error(ctx, buf);
        json_free(root);
        free(raw);
        return false;
    }
    if (v == NULL && version_spec == NULL) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "%s: package version is missing and no required version was supplied", manifest_path);
        deps_error(ctx, buf);
        json_free(root);
        free(raw);
        return false;
    }
    pkg = (DepPackage*)calloc(1, sizeof(DepPackage));
    if (pkg == NULL) {
        deps_error(ctx, "out of memory");
        json_free(root);
        free(raw);
        return false;
    }
    pkg->name = xstrdup(name);
    if (v != NULL) {
        pkg->version = deps_xstrndup(v->as.string.data, v->as.string.len);
    } else {
        pkg->version = xstrdup(version_spec);
    }
    pkg->dir_rel = xstrdup(dir_rel_buf);
    pkg->source_root = xstrdup(".");
    pkg->manifest_raw = raw;
    pkg->manifest_len = raw_len;
    pkg->state = 1;
    if (pkg->name == NULL || pkg->version == NULL || pkg->dir_rel == NULL || pkg->source_root == NULL) {
        deps_error(ctx, "out of memory");
        deps_free_package(pkg);
        json_free(root);
        return false;
    }
    v = obj_get(root, "sourceRoot");
    if (v != NULL) {
        if (!jv_is_string(v)) {
            char buf[1024];
            (void)snprintf(buf, sizeof(buf), "%s: sourceRoot must be a string", manifest_path);
            deps_error(ctx, buf);
            deps_free_package(pkg);
            json_free(root);
            return false;
        }
        {
            char* sr = deps_xstrndup(v->as.string.data, v->as.string.len);
            if (sr == NULL || !deps_is_safe_relpath(sr)) {
                char buf[1024];
                (void)snprintf(buf, sizeof(buf), "%s: sourceRoot must stay inside the package root", manifest_path);
                free(sr);
                deps_error(ctx, buf);
                deps_free_package(pkg);
                json_free(root);
                return false;
            }
            free(pkg->source_root);
            pkg->source_root = sr;
        }
    }
    v = obj_get(root, "exports");
    if (v != NULL) {
        if (v->type != JSON_OBJECT) {
            char buf[1024];
            (void)snprintf(buf, sizeof(buf), "%s: exports must be an object", manifest_path);
            deps_error(ctx, buf);
            deps_free_package(pkg);
            json_free(root);
            return false;
        }
        pkg->export_count = v->as.object.count;
        if (pkg->export_count > 0) {
            pkg->export_keys = (char**)calloc(pkg->export_count, sizeof(char*));
            pkg->export_targets = (char**)calloc(pkg->export_count, sizeof(char*));
            if (pkg->export_keys == NULL || pkg->export_targets == NULL) {
                deps_error(ctx, "out of memory");
                deps_free_package(pkg);
                json_free(root);
                return false;
            }
            for (i = 0; i < pkg->export_count; ++i) {
                const JStr* key = &v->as.object.keys[i];
                const JsonValue* target = v->as.object.values[i];
                char* target_str;
                if (!jv_is_string(target)) {
                    char buf[1024];
                    (void)snprintf(buf, sizeof(buf), "%s: export '%s' must map to a string path", manifest_path, key->data);
                    deps_error(ctx, buf);
                    deps_free_package(pkg);
                    json_free(root);
                    return false;
                }
                target_str = deps_xstrndup(target->as.string.data, target->as.string.len);
                pkg->export_keys[i] = deps_xstrndup(key->data, key->len);
                pkg->export_targets[i] = target_str;
                if (pkg->export_keys[i] == NULL || target_str == NULL || !deps_is_safe_relpath(target_str)) {
                    char buf[1024];
                    (void)snprintf(buf, sizeof(buf), "%s: invalid export target for '%s'", manifest_path, key->data);
                    deps_error(ctx, buf);
                    deps_free_package(pkg);
                    json_free(root);
                    return false;
                }
            }
        }
    }
    if (!deps_add_package(ctx, pkg)) {
        deps_free_package(pkg);
        json_free(root);
        return false;
    }
    if (!deps_read_requirements(ctx, root, manifest_path, &pkg->dependencies, &pkg->dep_count)) {
        json_free(root);
        return false;
    }
    json_free(root);
    for (i = 0; i < pkg->dep_count; ++i) {
        if (!deps_resolve(ctx, pkg->dependencies[i].name, pkg->dependencies[i].version)) {
            return false;
        }
    }
    pkg->state = 2;
    return true;
}

static bool deps_load_project(DepsContext* ctx, const char* start_dir, char** out_root_path) {
    ProjectManifest mf;
    char* root_manifest;
    JsonValue* root;
    unsigned char* raw = NULL;
    size_t raw_len = 0;
    size_t i;
    char* cwd;
    char* start_abs;
    int st;

    manifest_init(&mf);
    cwd = plat_get_cwd();
    if (cwd == NULL) {
        deps_error(ctx, "cannot determine current directory");
        return false;
    }
    start_abs = normalize_abs(cwd, start_dir != NULL ? start_dir : ".");
    free(cwd);
    if (start_abs == NULL) {
        deps_error(ctx, "out of memory");
        return false;
    }
    st = load_project_manifest(start_abs, &mf);
    free(start_abs);
    if (st != 1) {
        if (st == 0) {
            deps_error(ctx, "cannot find jadeer.json in this directory or its ancestors");
        } else {
            deps_error(ctx, "cannot load project jadeer.json");
        }
        manifest_free(&mf);
        return false;
    }
    ctx->project_dir = xstrdup(mf.dir);
    manifest_free(&mf);
    if (ctx->project_dir == NULL) {
        deps_error(ctx, "out of memory");
        return false;
    }
    root_manifest = path_join(ctx->project_dir, "jadeer.json");
    if (root_manifest == NULL) {
        deps_error(ctx, "out of memory");
        return false;
    }
    root = deps_parse_json_file(ctx, root_manifest, &raw, &raw_len);
    free(root_manifest);
    if (root == NULL) {
        return false;
    }
    free(raw);
    if (!deps_read_requirements(ctx, root, "jadeer.json", &ctx->root_deps, &ctx->root_dep_count)) {
        json_free(root);
        return false;
    }
    json_free(root);
    for (i = 0; i < ctx->root_dep_count; ++i) {
        if (!deps_resolve(ctx, ctx->root_deps[i].name, ctx->root_deps[i].version)) {
            return false;
        }
    }
    if (out_root_path != NULL) {
        *out_root_path = ctx->project_dir;
    }
    return true;
}

static int deps_package_compare(const void* a, const void* b) {
    const DepPackage* pa = *(const DepPackage* const*)a;
    const DepPackage* pb = *(const DepPackage* const*)b;
    return strcmp(pa->name, pb->name);
}

static void deps_put_export_object(Buf* b, const DepPackage* pkg) {
    size_t i;
    buf_puts(b, "{");
    for (i = 0; i < pkg->export_count; ++i) {
        if (i > 0) {
            buf_puts(b, ",");
        }
        project_json_put_string(b, pkg->export_keys[i]);
        buf_puts(b, ":");
        project_json_put_string(b, pkg->export_targets[i]);
    }
    buf_puts(b, "}");
}

static bool deps_build_module_map(DepsContext* ctx, Buf* out) {
    size_t i;
    qsort(ctx->packages, ctx->count, sizeof(DepPackage*), deps_package_compare);
    buf_init(out);
    buf_puts(out, "{\n  \"schemaVersion\": 1,\n  \"packages\": {");
    for (i = 0; i < ctx->count; ++i) {
        char* ns = deps_namespace(ctx->packages[i]->name);
        if (ns == NULL) {
            deps_error(ctx, "out of memory");
            buf_free(out);
            return false;
        }
        if (i > 0) {
            buf_puts(out, ",");
        }
        buf_puts(out, "\n    ");
        project_json_put_string(out, ns);
        buf_puts(out, ": {\"root\": ");
        project_json_put_string(out, ctx->packages[i]->dir_rel);
        buf_puts(out, ", \"sourceRoot\": ");
        project_json_put_string(out, ctx->packages[i]->source_root);
        buf_puts(out, ", \"exports\": ");
        deps_put_export_object(out, ctx->packages[i]);
        buf_puts(out, "}");
        free(ns);
    }
    if (ctx->count > 0) {
        buf_puts(out, "\n  ");
    }
    buf_puts(out, "}\n}\n");
    if (out->oom) {
        deps_error(ctx, "out of memory");
        buf_free(out);
        return false;
    }
    return true;
}

static bool deps_build_lock(DepsContext* ctx, Buf* out) {
    size_t i;
    size_t j;
    qsort(ctx->packages, ctx->count, sizeof(DepPackage*), deps_package_compare);
    buf_init(out);
    buf_puts(out, "{\n  \"lockVersion\": 1,\n  \"packages\": {");
    for (i = 0; i < ctx->count; ++i) {
        DepPackage* pkg = ctx->packages[i];
        uint64_t manifest_hash = 1469598103934665603ULL;
        uint64_t source_hash = 1469598103934665603ULL;
        char manifest_hex[32];
        char source_hex[32];
        manifest_hash = deps_fnv_bytes(manifest_hash, pkg->manifest_raw, pkg->manifest_len);
        source_hash = deps_fnv_bytes(source_hash, pkg->manifest_raw, pkg->manifest_len);
        for (j = 0; j < pkg->export_count; ++j) {
            char path[2048];
            unsigned char* data = NULL;
            size_t len = 0;
            (void)snprintf(path, sizeof(path), "%s/%s/%s", ctx->project_dir, pkg->dir_rel, pkg->export_targets[j]);
            if (!plat_read_file(path, &data, &len)) {
                char buf[1024];
                (void)snprintf(buf, sizeof(buf), "cannot read exported file %s", path);
                deps_error(ctx, buf);
                buf_free(out);
                return false;
            }
            source_hash = deps_fnv_bytes(source_hash, data, len);
            free(data);
        }
        deps_hash_hex(manifest_hex, manifest_hash);
        deps_hash_hex(source_hex, source_hash);
        if (i > 0) {
            buf_puts(out, ",");
        }
        buf_puts(out, "\n    ");
        project_json_put_string(out, pkg->name);
        buf_puts(out, ": {\n      \"name\": ");
        project_json_put_string(out, pkg->name);
        buf_puts(out, ",\n      \"version\": ");
        project_json_put_string(out, pkg->version);
        buf_puts(out, ",\n      \"source\": \"vendored\",\n      \"path\": ");
        project_json_put_string(out, pkg->dir_rel);
        buf_puts(out, ",\n      \"manifestHash\": \"fnv1a64:");
        buf_puts(out, manifest_hex);
        buf_puts(out, "\",\n      \"sourceHash\": \"fnv1a64:");
        buf_puts(out, source_hex);
        buf_puts(out, "\",\n      \"dependencies\": [");
        for (j = 0; j < pkg->dep_count; ++j) {
            if (j > 0) {
                buf_puts(out, ", ");
            }
            project_json_put_string(out, pkg->dependencies[j].name);
        }
        buf_puts(out, "]\n    }");
    }
    if (ctx->count > 0) {
        buf_puts(out, "\n  ");
    }
    buf_puts(out, "}\n}\n");
    if (out->oom) {
        deps_error(ctx, "out of memory");
        buf_free(out);
        return false;
    }
    return true;
}

static bool deps_write_atomic(DepsContext* ctx, const char* path, const char* data, size_t len) {
    Buf tmp;
    buf_init(&tmp);
    buf_puts(&tmp, path);
    buf_puts(&tmp, ".tmp");
    if (tmp.oom) {
        buf_free(&tmp);
        deps_error(ctx, "out of memory");
        return false;
    }
    plat_remove_file(tmp.data);
    if (!plat_write_new_file(tmp.data, (const unsigned char*)data, len)) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "cannot write %s: %s", path, os_error_text());
        deps_error(ctx, buf);
        buf_free(&tmp);
        return false;
    }
    if (!plat_move_replace(tmp.data, path)) {
        char buf[1024];
        (void)snprintf(buf, sizeof(buf), "cannot replace %s: %s", path, os_error_text());
        deps_error(ctx, buf);
        plat_remove_file(tmp.data);
        buf_free(&tmp);
        return false;
    }
    buf_free(&tmp);
    return true;
}

static bool deps_ensure_jadeer_dir(DepsContext* ctx) {
    char* dir = path_join(ctx->project_dir, ".jadeer");
    if (dir == NULL) {
        deps_error(ctx, "out of memory");
        return false;
    }
    if (!plat_is_directory(dir)) {
        if (!plat_mkdir(dir) && !plat_is_directory(dir)) {
            char buf[1024];
            (void)snprintf(buf, sizeof(buf), "cannot create .jadeer directory: %s", os_error_text());
            deps_error(ctx, buf);
            free(dir);
            return false;
        }
    }
    free(dir);
    return true;
}

static void deps_print_tree_rec(DepsContext* ctx, const char* name, int depth, int* visited) {
    DepPackage* pkg = deps_find_package(ctx, name);
    size_t i;
    int j;
    if (pkg == NULL) {
        return;
    }
    for (j = 0; j < depth; ++j) {
        out_puts("  ");
    }
    out_puts(pkg->name);
    out_puts(" ");
    out_puts(pkg->version);
    out_puts("\n");
    if (depth > 32) {
        return;
    }
    for (i = 0; i < pkg->dep_count; ++i) {
        deps_print_tree_rec(ctx, pkg->dependencies[i].name, depth + 1, visited);
    }
}

static int deps_print_tree(DepsContext* ctx) {
    size_t i;
    for (i = 0; i < ctx->root_dep_count; ++i) {
        deps_print_tree_rec(ctx, ctx->root_deps[i].name, 0, NULL);
    }
    return 0;
}

static bool deps_find_path(DepsContext* ctx, const char* current, const char* target,
                           char*** path, size_t* path_len, size_t* path_cap, int depth) {
    DepPackage* pkg;
    size_t i;
    if (depth > 64) {
        return false;
    }
    pkg = deps_find_package(ctx, current);
    if (pkg == NULL) {
        return false;
    }
    if (*path_len == *path_cap) {
        size_t nc = *path_cap == 0 ? 8 : *path_cap * 2;
        char** np = (char**)realloc(*path, nc * sizeof(char*));
        if (np == NULL) {
            return false;
        }
        *path = np;
        *path_cap = nc;
    }
    (*path)[(*path_len)++] = pkg->name;
    if (strcmp(pkg->name, target) == 0) {
        return true;
    }
    for (i = 0; i < pkg->dep_count; ++i) {
        if (deps_find_path(ctx, pkg->dependencies[i].name, target, path, path_len, path_cap, depth + 1)) {
            return true;
        }
    }
    --*path_len;
    return false;
}

static int deps_run_command(int argc, char** argv) {
    DepsContext ctx;
    const char* sub = NULL;
    const char* project_arg = NULL;
    bool locked = false;
    const char* target = NULL;
    Buf module_map;
    Buf lock;
    int i;
    int rc = 3;

    memset(&ctx, 0, sizeof(ctx));
    if (argc < 1) {
        print_usage_error("jadeer deps requires a subcommand (install, check, tree, list, why)");
        return 2;
    }
    sub = argv[0];
    if (strcmp(sub, "--help") == 0 || strcmp(sub, "-h") == 0) {
        out_puts("Usage: jadeer deps <install|check|tree|list|why> [--project <dir>]\n"
                 "  install   Resolve vendor packages and write jadeer.lock.json + .jadeer/modules.json\n"
                 "  check     Validate vendored packages, lockfile and module map (offline)\n"
                 "  tree      Print the local dependency tree\n"
                 "  list      List resolved vendored packages\n"
                 "  why <pkg> Print why a package is in the dependency graph\n");
        return 0;
    }
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--project") == 0 && i + 1 < argc) {
            project_arg = argv[++i];
        } else if (strcmp(argv[i], "--locked") == 0) {
            locked = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            out_puts("Usage: jadeer deps <install|check|tree|list|why> [--project <dir>]\n"
                     "  install   Resolve vendor packages and write jadeer.lock.json + .jadeer/modules.json\n"
                     "  check     Validate vendored packages, lockfile and module map (offline)\n"
                     "  tree      Print the local dependency tree\n"
                     "  list      List resolved vendored packages\n"
                     "  why <pkg> Print why a package is in the dependency graph\n");
            return 0;
        } else if (strcmp(sub, "why") == 0 && argv[i][0] != '-') {
            target = argv[i];
        } else {
            char detail[512];
            (void)snprintf(detail, sizeof(detail), "unknown deps argument: %s", argv[i]);
            print_usage_error(detail);
            return 2;
        }
    }
    if (strcmp(sub, "install") != 0 && strcmp(sub, "check") != 0 &&
        strcmp(sub, "tree") != 0 && strcmp(sub, "list") != 0 && strcmp(sub, "why") != 0) {
        char detail[512];
        (void)snprintf(detail, sizeof(detail), "unknown deps subcommand: %s", sub);
        print_usage_error(detail);
        return 2;
    }
    if (strcmp(sub, "why") == 0 && target == NULL) {
        print_usage_error("jadeer deps why requires a package name");
        return 2;
    }
    if (!deps_load_project(&ctx, project_arg, NULL)) {
        err_printf("%s", ctx.error[0] != '\0' ? ctx.error : "deps failed");
        deps_free_context(&ctx);
        return 3;
    }

    if (strcmp(sub, "install") == 0) {
        char* mm_path;
        char* lock_path;
        if (!deps_build_module_map(&ctx, &module_map)) {
            err_printf("%s", ctx.error[0] != '\0' ? ctx.error : "deps failed");
            deps_free_context(&ctx);
            return 3;
        }
        if (!deps_build_lock(&ctx, &lock)) {
            buf_free(&module_map);
            err_printf("%s", ctx.error[0] != '\0' ? ctx.error : "deps failed");
            deps_free_context(&ctx);
            return 3;
        }
        mm_path = path_join(ctx.project_dir, ".jadeer/modules.json");
        lock_path = path_join(ctx.project_dir, "jadeer.lock.json");
        if (mm_path == NULL || lock_path == NULL ||
            !deps_ensure_jadeer_dir(&ctx) ||
            !deps_write_atomic(&ctx, mm_path, module_map.data, strlen(module_map.data)) ||
            !deps_write_atomic(&ctx, lock_path, lock.data, strlen(lock.data))) {
            err_printf("%s", ctx.error[0] != '\0' ? ctx.error : "cannot write package metadata");
            free(mm_path);
            free(lock_path);
            buf_free(&module_map);
            buf_free(&lock);
            deps_free_context(&ctx);
            return 3;
        }
        free(mm_path);
        free(lock_path);
        out_puts("deps: installed ");
        buf_free(&module_map);
        buf_free(&lock);
        {
            char num[32];
            (void)snprintf(num, sizeof(num), "%lu", (unsigned long)ctx.count);
            out_puts(num);
        }
        out_puts(" vendored package(s)\nwrote .jadeer/modules.json\nwrote jadeer.lock.json\n");
        deps_free_context(&ctx);
        return 0;
    }
    if (strcmp(sub, "check") == 0) {
        char* mm_path;
        char* lock_path;
        unsigned char* got = NULL;
        size_t got_len = 0;
        bool ok = true;
        if (!deps_build_module_map(&ctx, &module_map)) {
            err_printf("%s", ctx.error[0] != '\0' ? ctx.error : "deps failed");
            deps_free_context(&ctx);
            return 3;
        }
        if (!deps_build_lock(&ctx, &lock)) {
            buf_free(&module_map);
            err_printf("%s", ctx.error[0] != '\0' ? ctx.error : "deps failed");
            deps_free_context(&ctx);
            return 3;
        }
        mm_path = path_join(ctx.project_dir, ".jadeer/modules.json");
        lock_path = path_join(ctx.project_dir, "jadeer.lock.json");
        if (mm_path == NULL || lock_path == NULL) {
            ok = false;
        }
        if (ok) {
            if (!plat_read_file(mm_path, &got, &got_len) || got_len != strlen(module_map.data) || memcmp(got, module_map.data, got_len) != 0) {
                err_printf(".jadeer/modules.json is missing or out of date; run `jadeer deps install`");
                ok = false;
            }
            free(got);
            got = NULL;
            got_len = 0;
            if (ok && (locked || true)) {
                if (!plat_read_file(lock_path, &got, &got_len) || got_len != strlen(lock.data) || memcmp(got, lock.data, got_len) != 0) {
                    err_printf("jadeer.lock.json is missing or out of date; run `jadeer deps install`");
                    ok = false;
                }
            }
            free(got);
        }
        free(mm_path);
        free(lock_path);
        buf_free(&module_map);
        buf_free(&lock);
        if (ok) {
            char num[32];
            (void)snprintf(num, sizeof(num), "%lu", (unsigned long)ctx.count);
            out_puts("deps: check ok (");
            out_puts(num);
            out_puts(" vendored package(s))\n");
            rc = 0;
        }
        deps_free_context(&ctx);
        return rc;
    }
    if (strcmp(sub, "tree") == 0) {
        deps_print_tree(&ctx);
        deps_free_context(&ctx);
        return 0;
    }
    if (strcmp(sub, "list") == 0) {
        qsort(ctx.packages, ctx.count, sizeof(DepPackage*), deps_package_compare);
        for (i = 0; i < (int)ctx.count; ++i) {
            out_puts(ctx.packages[i]->name);
            out_puts(" ");
            out_puts(ctx.packages[i]->version);
            out_puts(" ");
            out_puts(ctx.packages[i]->dir_rel);
            out_puts("\n");
        }
        deps_free_context(&ctx);
        return 0;
    }
    if (strcmp(sub, "why") == 0) {
        size_t r;
        bool found = false;
        size_t path_len = 0;
        size_t path_cap = 0;
        char** path = NULL;
        for (r = 0; r < ctx.root_dep_count; ++r) {
            path_len = 0;
            if (deps_find_path(&ctx, ctx.root_deps[r].name, target, &path, &path_len, &path_cap, 0)) {
                size_t k;
                for (k = 0; k < path_len; ++k) {
                    if (k > 0) {
                        out_puts(" -> ");
                    }
                    out_puts(path[k]);
                }
                out_puts("\n");
                found = true;
                break;
            }
        }
        free(path);
        if (!found) {
            err_printf("package '%s' is not in the vendored dependency graph", target);
            deps_free_context(&ctx);
            return 3;
        }
        deps_free_context(&ctx);
        return 0;
    }
    deps_free_context(&ctx);
    return 3;
}
