#include "os_manifest.h"
#include "os_json.h"

#include <limits.h>
#include <string.h>

enum {
    OS_FIELD_ID = 1u << 0,
    OS_FIELD_NAME = 1u << 1,
    OS_FIELD_VERSION = 1u << 2,
    OS_FIELD_BUILD = 1u << 3,
    OS_FIELD_CATEGORY = 1u << 4,
    OS_FIELD_TYPE = 1u << 5,
    OS_FIELD_SUMMARY = 1u << 6,
    OS_FIELD_SIZE = 1u << 7,
    OS_FIELD_ICON = 1u << 8,
    OS_FIELD_PUBLISHER = 1u << 9,
    OS_FIELD_UPDATED = 1u << 10,
    OS_FIELD_DETAIL = 1u << 11,
    OS_FIELD_DESCRIPTION = 1u << 12,
    OS_FIELD_MIN_SDK = 1u << 13,
    OS_FIELD_ARCH = 1u << 14,
    OS_FIELD_PERMISSIONS = 1u << 15,
    OS_FIELD_CREATED = 1u << 16,
    OS_FIELD_WHATS_NEW = 1u << 17,
    OS_FIELD_DEPS = 1u << 18,
    OS_FIELD_PACKAGE_SHA256 = 1u << 19
};

#define OS_INFO_REQUIRED (OS_FIELD_ID | OS_FIELD_NAME | OS_FIELD_VERSION | \
    OS_FIELD_BUILD | OS_FIELD_CATEGORY | OS_FIELD_TYPE | OS_FIELD_SUMMARY | \
    OS_FIELD_SIZE | OS_FIELD_PUBLISHER | OS_FIELD_UPDATED)
#define OS_INDEX_REQUIRED (OS_INFO_REQUIRED | OS_FIELD_ICON | OS_FIELD_DETAIL)
#define OS_DETAIL_REQUIRED (OS_INFO_REQUIRED | OS_FIELD_DESCRIPTION | \
    OS_FIELD_MIN_SDK | OS_FIELD_ARCH | OS_FIELD_PERMISSIONS | OS_FIELD_CREATED)

static bool os_is_id_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
}

static bool os_portable_component(const char *part, size_t len)
{
    char base[5];
    size_t i, base_len = 0;
    if (len == 0 || part[len - 1] == '.' || part[len - 1] == ' ') return false;
    while (base_len < len && part[base_len] != '.') base_len++;
    if (base_len > 4) return true;
    for (i = 0; i < base_len; i++) {
        char c = part[i];
        base[i] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
    }
    base[base_len] = '\0';
    if (!strcmp(base, "CON") || !strcmp(base, "PRN") ||
        !strcmp(base, "AUX") || !strcmp(base, "NUL")) return false;
    if (base_len == 4 && base[3] >= '1' && base[3] <= '9' &&
        (!strncmp(base, "COM", 3) || !strncmp(base, "LPT", 3))) return false;
    return true;
}

bool os_manifest_valid_id(const char *id)
{
    size_t i;
    if (id == NULL || id[0] == '\0' || !strcmp(id, ".") || !strcmp(id, ".."))
        return false;
    for (i = 0; id[i] != '\0'; i++) {
        if (i >= OS_ID_SIZE - 1 || !os_is_id_char(id[i])) return false;
    }
    return os_portable_component(id, i);
}

bool os_manifest_valid_path(const char *path)
{
    const char *part = path, *p;
    unsigned depth = 1;
    if (path == NULL || *path == '\0' || *path == '/') return false;
    for (p = path;; p++) {
        if (*p == '\\' || *p == ':' || *p == '%' || *p == '<' || *p == '>' ||
            *p == '"' || *p == '|' || *p == '?' || *p == '*' ||
            (*p != '\0' && (unsigned char)*p < 0x20)) return false;
        if (*p == '/' || *p == '\0') {
            size_t len = (size_t)(p - part);
            if (!os_portable_component(part, len)) return false;
            if (*p == '\0') return true;
            if (++depth > 16) return false;
            part = p + 1;
        }
    }
}

static bool os_in_list(const char *value, const char *const *list, size_t count)
{
    size_t i;
    for (i = 0; i < count; i++) {
        if (!strcmp(value, list[i])) return true;
    }
    return false;
}

static bool os_category_valid(const char *category)
{
    static const char *const categories[] = {
        "tools", "game", "dashboard", "sensor", "automation", "social",
        "music", "education", "system", "driver", "demo"
    };
    return os_in_list(category, categories, sizeof(categories) / sizeof(categories[0]));
}

static bool os_type_valid(const char *type)
{
    static const char *const types[] = { "app", "widget", "driver", "game", "system" };
    return os_in_list(type, types, sizeof(types) / sizeof(types[0]));
}

static bool os_arch_valid(const char *arch)
{
    static const char *const arches[] = { "xtensa", "riscv32", "x86_64" };
    return os_in_list(arch, arches, sizeof(arches) / sizeof(arches[0]));
}

static bool os_string_nonempty(os_json_t *json, char *out, size_t size)
{
    return os_json_string(json, out, size, NULL) && out[0] != '\0';
}

static bool os_uint32(os_json_t *json, uint32_t *value)
{
    uint64_t n;
    if (!os_json_uint(json, &n) || n > UINT32_MAX) return false;
    *value = (uint32_t)n;
    return true;
}

typedef struct {
    os_app_info_t *info;
    os_app_detail_t *detail;
    uint32_t fields;
    bool package;
} os_info_ctx_t;

typedef struct {
    os_info_ctx_t *parent;
    unsigned fields;
} os_publisher_ctx_t;

static bool os_publisher_member(os_json_t *json, const char *key, void *user)
{
    os_publisher_ctx_t *ctx = (os_publisher_ctx_t *)user;
    if (!strcmp(key, "id")) {
        if (ctx->fields & 1u) return false;
        ctx->fields |= 1u;
        return os_string_nonempty(json, ctx->parent->info->publisher_id, OS_ID_SIZE) &&
               os_manifest_valid_id(ctx->parent->info->publisher_id);
    }
    if (!strcmp(key, "verified")) {
        if (ctx->parent->package) return false;
        if (ctx->fields & 2u) return false;
        ctx->fields |= 2u;
        return os_json_bool(json, &ctx->parent->info->publisher_verified);
    }
    if (!strcmp(key, "name") && ctx->parent->detail != NULL) {
        if (ctx->fields & 4u) return false;
        ctx->fields |= 4u;
        return os_string_nonempty(json, ctx->parent->detail->publisher_name, OS_NAME_SIZE);
    }
    return os_json_skip(json);
}

static int os_info_member(os_json_t *json, const char *key, os_info_ctx_t *ctx)
{
    uint32_t bit = 0;
    bool ok = false;
    os_app_info_t *app = ctx->info;
    if (!strcmp(key, "id")) bit = OS_FIELD_ID;
    else if (!strcmp(key, "name")) bit = OS_FIELD_NAME;
    else if (!strcmp(key, "version")) bit = OS_FIELD_VERSION;
    else if (!strcmp(key, "build")) bit = OS_FIELD_BUILD;
    else if (!strcmp(key, "category")) bit = OS_FIELD_CATEGORY;
    else if (!strcmp(key, "type")) bit = OS_FIELD_TYPE;
    else if (!strcmp(key, "summary")) bit = OS_FIELD_SUMMARY;
    else if (!strcmp(key, "size")) bit = OS_FIELD_SIZE;
    else if (!strcmp(key, "icon") && ctx->detail == NULL) bit = OS_FIELD_ICON;
    else if (!strcmp(key, "publisher")) bit = OS_FIELD_PUBLISHER;
    else if (!strcmp(key, "updated")) bit = OS_FIELD_UPDATED;
    else if (!strcmp(key, "detail") && ctx->detail == NULL) bit = OS_FIELD_DETAIL;
    else return 0;
    if (ctx->fields & bit) return -1;
    ctx->fields |= bit;
    switch (bit) {
    case OS_FIELD_ID:
        ok = os_string_nonempty(json, app->id, sizeof(app->id)) &&
             os_manifest_valid_id(app->id);
        break;
    case OS_FIELD_NAME:
        ok = os_string_nonempty(json, app->name, sizeof(app->name));
        break;
    case OS_FIELD_VERSION:
        ok = os_string_nonempty(json, app->version, sizeof(app->version)) &&
             os_version_valid(app->version);
        break;
    case OS_FIELD_BUILD:
        ok = os_uint32(json, &app->build);
        break;
    case OS_FIELD_CATEGORY:
        ok = os_string_nonempty(json, app->category, sizeof(app->category)) &&
             os_category_valid(app->category);
        break;
    case OS_FIELD_TYPE:
        ok = os_string_nonempty(json, app->type, sizeof(app->type)) &&
             os_type_valid(app->type);
        break;
    case OS_FIELD_SUMMARY: {
        size_t characters = 0;
        ok = os_json_string(json, app->summary, sizeof(app->summary), &characters) &&
             characters > 0 && characters <= 30;
        break;
    }
    case OS_FIELD_SIZE:
        ok = os_uint32(json, &app->size);
        break;
    case OS_FIELD_ICON:
        ok = os_string_nonempty(json, app->icon, sizeof(app->icon)) &&
             os_manifest_valid_path(app->icon);
        break;
    case OS_FIELD_PUBLISHER: {
        os_publisher_ctx_t publisher = { ctx, 0 };
        ok = os_json_object(json, os_publisher_member, &publisher) &&
             (publisher.fields & (ctx->package ? 1u : 3u)) == (ctx->package ? 1u : 3u);
        break;
    }
    case OS_FIELD_UPDATED:
        ok = os_json_uint(json, &app->updated);
        break;
    case OS_FIELD_DETAIL:
        ok = os_string_nonempty(json, app->detail, sizeof(app->detail)) &&
             os_manifest_valid_path(app->detail);
        break;
    default:
        break;
    }
    return ok ? 1 : -1;
}

static bool os_index_app_member(os_json_t *json, const char *key, void *user)
{
    int result = os_info_member(json, key, (os_info_ctx_t *)user);
    return result == 0 ? os_json_skip(json) : result > 0;
}

typedef struct {
    char (*seen)[OS_ID_SIZE];
    size_t capacity;
    size_t count;
    os_manifest_index_cb callback;
    void *user;
    unsigned fields;
    os_err_t error;
} os_index_ctx_t;

static bool os_index_app(os_json_t *json, size_t index, void *user)
{
    os_index_ctx_t *ctx = (os_index_ctx_t *)user;
    os_app_info_t app;
    os_info_ctx_t info;
    size_t i;
    if (index >= ctx->capacity) {
        ctx->error = OS_ERR_LIMIT;
        return false;
    }
    memset(&app, 0, sizeof(app));
    info.info = &app;
    info.detail = NULL;
    info.fields = 0;
    info.package = false;
    if (!os_json_object(json, os_index_app_member, &info) ||
        (info.fields & OS_INDEX_REQUIRED) != OS_INDEX_REQUIRED) return false;
    for (i = 0; i < index; i++) {
        if (!strcmp(ctx->seen[i], app.id)) return false;
    }
    memcpy(ctx->seen[index], app.id, strlen(app.id) + 1);
    ctx->error = ctx->callback(&app, index, ctx->user);
    if (ctx->error != OS_OK) return false;
    ctx->error = OS_ERR_MANIFEST_INVALID;
    ctx->count++;
    return true;
}

static bool os_index_category(os_json_t *json, size_t index, void *user)
{
    char category[16];
    (void)index;
    (void)user;
    return os_string_nonempty(json, category, sizeof(category)) &&
           os_category_valid(category);
}

static bool os_index_member(os_json_t *json, const char *key, void *user)
{
    os_index_ctx_t *ctx = (os_index_ctx_t *)user;
    uint64_t generated;
    if (!strcmp(key, "generated")) {
        if (ctx->fields & 1u) return false;
        ctx->fields |= 1u;
        return os_json_uint(json, &generated);
    }
    if (!strcmp(key, "categories")) {
        if (ctx->fields & 2u) return false;
        ctx->fields |= 2u;
        return os_json_array(json, os_index_category, NULL);
    }
    if (!strcmp(key, "apps")) {
        if (ctx->fields & 4u) return false;
        ctx->fields |= 4u;
        return os_json_array(json, os_index_app, ctx);
    }
    return os_json_skip(json);
}

static bool os_detail_arch(os_json_t *json, size_t index, void *user)
{
    os_app_detail_t *detail = (os_app_detail_t *)user;
    size_t i;
    if (index >= sizeof(detail->arch) / sizeof(detail->arch[0]) ||
        !os_string_nonempty(json, detail->arch[index], sizeof(detail->arch[index])) ||
        !os_arch_valid(detail->arch[index])) return false;
    for (i = 0; i < index; i++) {
        if (!strcmp(detail->arch[i], detail->arch[index])) return false;
    }
    detail->arch_count++;
    return true;
}

bool os_manifest_valid_permission(const char *permission)
{
    size_t i;
    if (permission == NULL || permission[0] == '\0') return false;
    for (i = 0; permission[i] != '\0'; i++) {
        char ch = permission[i];
        if (i >= 23 || !((ch >= 'a' && ch <= 'z') ||
                         (ch >= '0' && ch <= '9') || ch == '_'))
            return false;
    }
    return true;
}

static bool os_detail_permission(os_json_t *json, size_t index, void *user)
{
    os_app_detail_t *detail = (os_app_detail_t *)user;
    size_t i;
    if (index >= OS_MAX_PERMISSIONS ||
        !os_string_nonempty(json, detail->permissions[index],
                            sizeof(detail->permissions[index])) ||
        !os_manifest_valid_permission(detail->permissions[index])) return false;
    for (i = 0; i < index; i++) {
        if (!strcmp(detail->permissions[i], detail->permissions[index])) return false;
    }
    detail->permission_count++;
    return true;
}

bool os_manifest_valid_uuid(const char *uuid)
{
    size_t i;
    if (uuid == NULL || strlen(uuid) != 36) return false;
    for (i = 0; i < 36; i++) {
        char ch = uuid[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (ch != '-') return false;
        } else if (!((ch >= '0' && ch <= '9') ||
                     (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'))) {
            return false;
        }
    }
    return true;
}

typedef struct {
    os_dependency_t *dep;
    unsigned fields;
} os_dep_ctx_t;

static bool os_dep_member(os_json_t *json, const char *key, void *user)
{
    os_dep_ctx_t *ctx = (os_dep_ctx_t *)user;
    if (!strcmp(key, "uuid")) {
        if (ctx->fields & 1u) return false;
        ctx->fields |= 1u;
        return os_string_nonempty(json, ctx->dep->uuid, sizeof(ctx->dep->uuid)) &&
               os_manifest_valid_uuid(ctx->dep->uuid);
    }
    if (!strcmp(key, "id")) {
        if (ctx->fields & 2u) return false;
        ctx->fields |= 2u;
        return os_string_nonempty(json, ctx->dep->id, sizeof(ctx->dep->id)) &&
               os_manifest_valid_id(ctx->dep->id);
    }
    if (!strcmp(key, "version")) {
        const char *version;
        if (ctx->fields & 4u) return false;
        ctx->fields |= 4u;
        if (!os_string_nonempty(json, ctx->dep->version, sizeof(ctx->dep->version)))
            return false;
        version = ctx->dep->version;
        if (*version == '^') version++;
        return os_version_valid(version);
    }
    if (!strcmp(key, "optional")) {
        if (ctx->fields & 8u) return false;
        ctx->fields |= 8u;
        return os_json_bool(json, &ctx->dep->optional);
    }
    return os_json_skip(json);
}

static bool os_detail_dep(os_json_t *json, size_t index, void *user)
{
    os_app_detail_t *detail = (os_app_detail_t *)user;
    os_dep_ctx_t dep;
    size_t i;
    if (index >= OS_MAX_DEPS) return false;
    dep.dep = &detail->deps[index];
    dep.fields = 0;
    if (!os_json_object(json, os_dep_member, &dep) || (dep.fields & 7u) != 7u)
        return false;
    for (i = 0; i < index; i++) {
        if (!strcmp(detail->deps[i].uuid, dep.dep->uuid) ||
            !strcmp(detail->deps[i].id, dep.dep->id)) return false;
    }
    detail->dep_count++;
    return true;
}

static bool os_detail_member(os_json_t *json, const char *key, void *user)
{
    os_info_ctx_t *ctx = (os_info_ctx_t *)user;
    os_app_detail_t *detail = ctx->detail;
    uint32_t bit;
    int result = os_info_member(json, key, ctx);
    if (result != 0) return result > 0;
    if (!strcmp(key, "description")) bit = OS_FIELD_DESCRIPTION;
    else if (!strcmp(key, "min_sdk")) bit = OS_FIELD_MIN_SDK;
    else if (!strcmp(key, "arch")) bit = OS_FIELD_ARCH;
    else if (!strcmp(key, "permissions")) bit = OS_FIELD_PERMISSIONS;
    else if (!strcmp(key, "created")) bit = OS_FIELD_CREATED;
    else if (!strcmp(key, "whats_new")) bit = OS_FIELD_WHATS_NEW;
    else if (!strcmp(key, "deps")) bit = OS_FIELD_DEPS;
    else if (!strcmp(key, "package_sha256")) {
        if (ctx->package) return false;
        bit = OS_FIELD_PACKAGE_SHA256;
    }
    else return os_json_skip(json);
    if (ctx->fields & bit) return false;
    ctx->fields |= bit;
    switch (bit) {
    case OS_FIELD_DESCRIPTION:
        return os_json_string(json, detail->description, sizeof(detail->description), NULL);
    case OS_FIELD_MIN_SDK:
        return os_string_nonempty(json, detail->min_sdk, sizeof(detail->min_sdk)) &&
               os_version_valid(detail->min_sdk);
    case OS_FIELD_ARCH:
        return os_json_array(json, os_detail_arch, detail) && detail->arch_count > 0;
    case OS_FIELD_PERMISSIONS:
        return os_json_array(json, os_detail_permission, detail);
    case OS_FIELD_CREATED:
        return os_json_uint(json, &detail->created);
    case OS_FIELD_WHATS_NEW:
        return os_json_string(json, detail->whats_new, sizeof(detail->whats_new), NULL);
    case OS_FIELD_DEPS:
        return os_json_array(json, os_detail_dep, detail);
    case OS_FIELD_PACKAGE_SHA256: {
        size_t i;
        if (!os_json_string(json, detail->package_sha256, sizeof(detail->package_sha256), NULL) ||
            strlen(detail->package_sha256) != 64) return false;
        for (i = 0; i < 64; i++) {
            char ch = detail->package_sha256[i];
            if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
        }
        return true;
    }
    default:
        return false;
    }
}

os_err_t os_manifest_parse_index(os_json_t *json, char (*seen)[OS_ID_SIZE],
                                 size_t capacity, os_manifest_index_cb callback,
                                 void *user, size_t *count)
{
    os_index_ctx_t ctx;
    if (json == NULL || callback == NULL || count == NULL ||
        (capacity != 0 && seen == NULL))
        return OS_ERR_INVALID_ARG;
    memset(&ctx, 0, sizeof(ctx));
    ctx.seen = seen;
    ctx.capacity = capacity;
    ctx.callback = callback;
    ctx.user = user;
    ctx.error = OS_ERR_MANIFEST_INVALID;
    *count = 0;
    if (!os_json_object(json, os_index_member, &ctx) ||
        ctx.fields != 7u || !os_json_done(json)) {
        int error = os_json_error(json);
        return error != OS_OK ? (os_err_t)error : ctx.error;
    }
    *count = ctx.count;
    return OS_OK;
}

static os_err_t os_manifest_parse_full(os_json_t *json, os_app_detail_t *detail,
                                       bool package)
{
    os_info_ctx_t ctx;
    if (json == NULL || detail == NULL) return OS_ERR_INVALID_ARG;
    memset(detail, 0, sizeof(*detail));
    ctx.info = &detail->info;
    ctx.detail = detail;
    ctx.fields = 0;
    ctx.package = package;
    if (!os_json_object(json, os_detail_member, &ctx) ||
        (ctx.fields & OS_DETAIL_REQUIRED) != OS_DETAIL_REQUIRED ||
        !os_json_done(json)) {
        int error = os_json_error(json);
        return error != OS_OK ? (os_err_t)error : OS_ERR_MANIFEST_INVALID;
    }
    return OS_OK;
}

os_err_t os_manifest_parse_detail(os_json_t *json, os_app_detail_t *detail)
{
    return os_manifest_parse_full(json, detail, false);
}

bool os_manifest_confirmation_matches(const os_app_detail_t *a, const os_app_detail_t *b)
{
    size_t i;
    if (strcmp(a->info.id, b->info.id) ||
        strcmp(a->info.name, b->info.name) ||
        strcmp(a->info.version, b->info.version) ||
        a->info.build != b->info.build ||
        a->info.size != b->info.size ||
        strcmp(a->whats_new, b->whats_new) ||
        strcmp(a->package_sha256, b->package_sha256) ||
        a->metadata_trusted != b->metadata_trusted ||
        a->info.publisher_verified != b->info.publisher_verified ||
        strcmp(a->info.publisher_id, b->info.publisher_id) ||
        a->permission_count != b->permission_count ||
        a->dep_count != b->dep_count) return false;
    for (i = 0; i < a->permission_count; i++)
        if (strcmp(a->permissions[i], b->permissions[i])) return false;
    for (i = 0; i < a->dep_count; i++) {
        if (strcmp(a->deps[i].uuid, b->deps[i].uuid) ||
            strcmp(a->deps[i].id, b->deps[i].id) ||
            strcmp(a->deps[i].version, b->deps[i].version) ||
            a->deps[i].optional != b->deps[i].optional) return false;
    }
    return true;
}

os_err_t os_manifest_parse_package(os_json_t *json, os_app_detail_t *detail)
{
    return os_manifest_parse_full(json, detail, true);
}

typedef struct {
    const os_pal_t *pal;
    void *handle;
    size_t read;
} os_manifest_file_t;

static int os_manifest_file_read(void *user, uint8_t *data, size_t capacity, size_t *len)
{
    os_manifest_file_t *file = (os_manifest_file_t *)user;
    int result = file->pal->fs_read_chunk(file->handle, data, capacity, len);
    if (result != OS_OK) return result;
    if (*len > capacity) return OS_ERR_IO;
    if (file->read > OS_MANIFEST_LIMIT || *len > OS_MANIFEST_LIMIT - file->read)
        return OS_ERR_LIMIT;
    file->read += *len;
    return OS_OK;
}

os_err_t os_manifest_read_package_file(const os_pal_t *pal, const char *path,
                                       os_app_detail_t *detail)
{
    os_manifest_file_t file;
    os_json_t json;
    os_err_t result;
    int opened;
    if (pal == NULL || path == NULL || detail == NULL) return OS_ERR_INVALID_ARG;
    memset(&file, 0, sizeof(file));
    file.pal = pal;
    opened = pal->fs_open_read(path, &file.handle);
    if (opened != OS_OK) return opened < 0 ? (os_err_t)opened : OS_ERR_IO;
    os_json_init_stream(&json, os_manifest_file_read, &file);
    result = os_manifest_parse_package(&json, detail);
    if (pal->fs_close_read(file.handle) != OS_OK) {
        if (result == OS_OK) result = OS_ERR_IO;
        else pal->log(2, "manifest", "Closing manifest failed (%d)", OS_ERR_IO);
    }
    return result;
}
