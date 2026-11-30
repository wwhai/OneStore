#include "os_package.h"
#include "os_crc32.h"
#include "os_manifest.h"
#include "os_sha256.h"

#include <stdio.h>
#include <string.h>

#define OS_PACKAGE_MAX_FILES 128

typedef struct {
    const os_pal_t *pal;
    void *handle;
    os_sha256_t sha;
    size_t read;
    size_t limit;
} os_package_reader_t;

typedef struct {
    const os_pal_t *pal;
    const char *parent;
    unsigned depth;
    os_err_t error;
} os_remove_ctx_t;

static bool os_path_join(char *out, size_t size, const char *a, const char *b)
{
    int written = snprintf(out, size, "%s/%s", a, b);
    return written >= 0 && (size_t)written < size;
}

static os_err_t os_remove_tree(const os_pal_t *pal, const char *path, unsigned depth);

static int os_remove_child(const char *name, bool is_dir, void *user)
{
    os_remove_ctx_t *ctx = (os_remove_ctx_t *)user;
    char path[OS_PATH_SIZE];
    if (!os_manifest_valid_path(name) || strchr(name, '/') != NULL ||
        !os_path_join(path, sizeof(path), ctx->parent, name)) {
        ctx->error = OS_ERR_BAD_FORMAT;
    } else if (is_dir) {
        ctx->error = os_remove_tree(ctx->pal, path, ctx->depth + 1);
    } else if (ctx->pal->fs_delete(path) != OS_OK) {
        ctx->error = OS_ERR_STORAGE;
    }
    return ctx->error;
}

static os_err_t os_remove_tree(const os_pal_t *pal, const char *path, unsigned depth)
{
    os_remove_ctx_t ctx;
    if (depth > 16) return OS_ERR_LIMIT;
    if (!pal->fs_exists(path)) return OS_OK;
    ctx.pal = pal;
    ctx.parent = path;
    ctx.depth = depth;
    ctx.error = OS_OK;
    if (pal->fs_list(path, os_remove_child, &ctx) != OS_OK)
        return ctx.error != OS_OK ? ctx.error : OS_ERR_STORAGE;
    return pal->fs_delete(path) == OS_OK ? OS_OK : OS_ERR_STORAGE;
}

static os_err_t os_package_read(os_package_reader_t *reader, uint8_t *buffer, size_t len)
{
    while (len > 0) {
        size_t count = 0;
        if (reader->read > reader->limit || len > reader->limit - reader->read)
            return OS_ERR_BAD_FORMAT;
        if (reader->pal->fs_read_chunk(reader->handle, buffer, len, &count) != OS_OK)
            return OS_ERR_IO;
        if (count == 0 || count > len) return OS_ERR_BAD_FORMAT;
        os_sha256_update(&reader->sha, buffer, count);
        reader->read += count;
        buffer += count;
        len -= count;
    }
    return OS_OK;
}

static uint16_t os_u16(const uint8_t *data)
{
    return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t os_u32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static os_err_t os_read_padding(os_package_reader_t *reader, size_t len)
{
    uint8_t padding[3];
    size_t count = (4 - (len & 3)) & 3, i;
    if (count == 0) return OS_OK;
    if (os_package_read(reader, padding, count) != OS_OK) return OS_ERR_BAD_FORMAT;
    for (i = 0; i < count; i++) {
        if (padding[i] != 0) return OS_ERR_BAD_FORMAT;
    }
    return OS_OK;
}

static bool os_metadata_equal(const os_app_detail_t *a, const os_app_detail_t *b)
{
    size_t i;
    if (strcmp(a->info.id, b->info.id) || strcmp(a->info.name, b->info.name) ||
        strcmp(a->info.version, b->info.version) || a->info.build != b->info.build ||
        strcmp(a->info.category, b->info.category) || strcmp(a->info.type, b->info.type) ||
        strcmp(a->info.summary, b->info.summary) ||
        strcmp(a->info.publisher_id, b->info.publisher_id) ||
        strcmp(a->description, b->description) || strcmp(a->whats_new, b->whats_new) ||
        strcmp(a->min_sdk, b->min_sdk) || a->info.updated != b->info.updated ||
        a->created != b->created || a->arch_count != b->arch_count ||
        a->permission_count != b->permission_count || a->dep_count != b->dep_count)
        return false;
    for (i = 0; i < a->arch_count; i++) {
        if (strcmp(a->arch[i], b->arch[i])) return false;
    }
    for (i = 0; i < a->permission_count; i++) {
        if (strcmp(a->permissions[i], b->permissions[i])) return false;
    }
    for (i = 0; i < a->dep_count; i++) {
        if (strcmp(a->deps[i].uuid, b->deps[i].uuid) ||
            strcmp(a->deps[i].id, b->deps[i].id) ||
            strcmp(a->deps[i].version, b->deps[i].version) ||
            a->deps[i].optional != b->deps[i].optional) return false;
    }
    return true;
}

typedef struct {
    os_package_reader_t *reader;
    const char *path;
    size_t remaining;
} os_package_manifest_stream_t;

static int os_package_manifest_read(void *user, uint8_t *data, size_t capacity, size_t *len)
{
    os_package_manifest_stream_t *stream = (os_package_manifest_stream_t *)user;
    size_t count = stream->remaining < capacity ? stream->remaining : capacity;
    os_err_t result;
    *len = 0;
    if (count == 0) return OS_OK;
    result = os_package_read(stream->reader, data, count);
    if (result != OS_OK) return result;
    if (stream->reader->pal->fs_append(stream->path, data, count) != OS_OK)
        return OS_ERR_STORAGE;
    stream->remaining -= count;
    *len = count;
    return OS_OK;
}

static os_err_t os_package_manifest(os_package_reader_t *reader, uint32_t len,
                                    const os_app_detail_t *expected, const char *path)
{
    os_app_detail_t *parsed;
    os_package_manifest_stream_t stream;
    os_json_t json;
    os_err_t result;
    if (len == 0 || len > OS_MANIFEST_LIMIT) return OS_ERR_LIMIT;
    parsed = (os_app_detail_t *)reader->pal->mem_alloc(sizeof(*parsed));
    if (parsed == NULL) return OS_ERR_NO_MEMORY;
    if (reader->pal->fs_write(path, NULL, 0) != OS_OK) result = OS_ERR_STORAGE;
    else {
        stream.reader = reader;
        stream.path = path;
        stream.remaining = len;
        os_json_init_stream(&json, os_package_manifest_read, &stream);
        result = os_manifest_parse_package(&json, parsed);
        if (result == OS_OK && stream.remaining != 0) result = OS_ERR_BAD_FORMAT;
    }
    if (result == OS_OK && !os_metadata_equal(expected, parsed))
        result = OS_ERR_MANIFEST_INVALID;
    reader->pal->mem_free(parsed);
    return result;
}

static os_err_t os_package_file(os_package_reader_t *reader, uint32_t len, const char *path)
{
    uint8_t chunk[1024];
    if (reader->pal->fs_write(path, NULL, 0) != OS_OK) return OS_ERR_STORAGE;
    while (len > 0) {
        size_t count = len < sizeof(chunk) ? len : sizeof(chunk);
        os_err_t result = os_package_read(reader, chunk, count);
        if (result != OS_OK) return result;
        if (reader->pal->fs_append(path, chunk, count) != OS_OK) return OS_ERR_STORAGE;
        len -= (uint32_t)count;
    }
    return OS_OK;
}

static os_err_t os_package_extract(const os_pal_t *pal, const char *package_path,
                                   const os_app_detail_t *detail, const char *stage)
{
    static const uint8_t magic[8] = { 'O', 'N', 'E', 'P', 'K', 'G', '1', 0 };
    os_package_reader_t reader;
    uint8_t header[8], digest[32], extra;
    char relative[OS_PATH_SIZE], path[OS_PATH_SIZE], parent[OS_PATH_SIZE], hex[65];
    os_err_t result = OS_OK;
    size_t file_count = 0, count = 0;
    bool has_app = false;
    memset(&reader, 0, sizeof(reader));
    reader.pal = pal;
    reader.limit = detail->info.size;
    if (detail->package_sha256[0] == '\0') return OS_ERR_MANIFEST_INVALID;
    if (pal->fs_open_read(package_path, &reader.handle) != OS_OK) return OS_ERR_IO;
    os_sha256_init(&reader.sha);
    result = os_package_read(&reader, header, sizeof(header));
    if (result == OS_OK && memcmp(header, magic, sizeof(magic))) result = OS_ERR_BAD_FORMAT;
    while (result == OS_OK) {
        uint16_t name_len, reserved;
        uint32_t file_len;
        char *slash;
        result = os_package_read(&reader, header, sizeof(header));
        if (result != OS_OK) break;
        name_len = os_u16(header);
        reserved = os_u16(header + 2);
        file_len = os_u32(header + 4);
        if (name_len == 0) {
            if (reserved != 0 || file_len != 0 || file_count == 0)
                result = OS_ERR_BAD_FORMAT;
            break;
        }
        if (reserved != 0 || name_len >= sizeof(relative) ||
            file_count >= OS_PACKAGE_MAX_FILES) {
            result = OS_ERR_LIMIT;
            break;
        }
        result = os_package_read(&reader, (uint8_t *)relative, name_len);
        if (result != OS_OK) break;
        relative[name_len] = '\0';
        if (strlen(relative) != name_len || !os_manifest_valid_path(relative) ||
            !strcmp(relative, "data") || !strncmp(relative, "data/", 5) ||
            (file_count == 0 && strcmp(relative, "manifest.json")) ||
            !os_path_join(path, sizeof(path), stage, relative)) {
            result = OS_ERR_BAD_FORMAT;
            break;
        }
        result = os_read_padding(&reader, name_len);
        if (result != OS_OK) break;
        if (pal->fs_exists(path)) {
            result = OS_ERR_BAD_FORMAT;
            break;
        }
        memcpy(parent, path, strlen(path) + 1);
        slash = strrchr(parent, '/');
        if (slash == NULL) {
            result = OS_ERR_BAD_FORMAT;
            break;
        }
        *slash = '\0';
        if (pal->fs_mkdir(parent) != OS_OK) {
            result = OS_ERR_STORAGE;
            break;
        }
        if (file_count == 0)
            result = os_package_manifest(&reader, file_len, detail, path);
        else
            result = os_package_file(&reader, file_len, path);
        if (result != OS_OK) break;
        result = os_read_padding(&reader, file_len);
        if (!strcmp(relative, "app.lua")) has_app = true;
        file_count++;
    }
    if (result == OS_OK && strcmp(detail->info.type, "driver") && !has_app)
        result = OS_ERR_BAD_FORMAT;
    if (result == OS_OK &&
        (pal->fs_read_chunk(reader.handle, &extra, 1, &count) != OS_OK || count != 0 ||
         reader.read != reader.limit)) result = OS_ERR_BAD_FORMAT;
    if (result == OS_OK) {
        os_sha256_final(&reader.sha, digest);
        os_sha256_hex(digest, hex);
        if (strcmp(hex, detail->package_sha256)) result = OS_ERR_CHECKSUM;
    }
    if (pal->fs_close_read(reader.handle) != OS_OK && result == OS_OK) result = OS_ERR_IO;
    return result;
}

static os_err_t os_existing_app_matches(const os_pal_t *pal, const char *directory,
                                         const char *id)
{
    char path[OS_PATH_SIZE];
    os_app_detail_t *detail;
    os_err_t result;
    if (!os_path_join(path, sizeof(path), directory, "manifest.json")) return OS_ERR_LIMIT;
    detail = (os_app_detail_t *)pal->mem_alloc(sizeof(*detail));
    if (detail == NULL) return OS_ERR_NO_MEMORY;
    result = os_manifest_read_package_file(pal, path, detail);
    if (result == OS_ERR_NOT_FOUND) result = OS_ERR_IO;
    if (result == OS_OK && strcmp(detail->info.id, id)) result = OS_ERR_ALREADY_EXISTS;
    pal->mem_free(detail);
    return result;
}

static os_err_t os_journal_path(char *path, size_t size, const char *id,
                                const char *extension)
{
    int n = snprintf(path, size, "/store/transactions/%s.%s", id, extension);
    return n >= 0 && (size_t)n < size ? OS_OK : OS_ERR_LIMIT;
}

static os_err_t os_journal_read(const os_pal_t *pal, const char *path, const char *id,
                                bool *had_old, bool *had_data)
{
    uint8_t record[OS_ID_SIZE + 10];
    void *handle = NULL;
    size_t len = 0, count, id_len = strlen(id);
    os_err_t result = OS_OK;
    if (pal->fs_open_read(path, &handle) != OS_OK) return OS_ERR_IO;
    while (len < sizeof(record)) {
        count = 0;
        if (pal->fs_read_chunk(handle, record + len, sizeof(record) - len, &count) != OS_OK ||
            count > sizeof(record) - len) {
            result = OS_ERR_IO;
            break;
        }
        if (count == 0) break;
        len += count;
    }
    if (pal->fs_close_read(handle) != OS_OK && result == OS_OK) result = OS_ERR_IO;
    if (result != OS_OK) return result;
    if (len != id_len + 10 || memcmp(record, "OST1", 4) != 0 ||
        record[5] != id_len || memcmp(record + 6, id, id_len) != 0 ||
        (record[4] & ~3u) != 0 || (record[4] & 3u) == 2u ||
        os_u32(record + 6 + id_len) != os_crc32(record, 6 + id_len))
        return OS_ERR_BAD_FORMAT;
    *had_old = (record[4] & 1u) != 0;
    *had_data = (record[4] & 2u) != 0;
    return OS_OK;
}

static os_err_t os_journal_write(const os_pal_t *pal, const char *id,
                                 bool had_old, bool had_data)
{
    char journal[OS_PATH_SIZE], temporary[OS_PATH_SIZE];
    uint8_t record[OS_ID_SIZE + 10];
    size_t id_len = strlen(id), len = 6 + id_len;
    uint32_t crc;
    bool read_old, read_data;
    os_err_t result;
    result = os_journal_path(journal, sizeof(journal), id, "txn");
    if (result == OS_OK) result = os_journal_path(temporary, sizeof(temporary), id, "tmp");
    if (result != OS_OK) return result;
    if (pal->fs_exists(journal)) return OS_ERR_BUSY;
    if (pal->fs_exists(temporary) && pal->fs_delete(temporary) != OS_OK)
        return OS_ERR_STORAGE;
    memcpy(record, "OST1", 4);
    record[4] = (uint8_t)((had_old ? 1u : 0u) | (had_data ? 2u : 0u));
    record[5] = (uint8_t)id_len;
    memcpy(record + 6, id, id_len);
    crc = os_crc32(record, len);
    record[len++] = (uint8_t)crc;
    record[len++] = (uint8_t)(crc >> 8);
    record[len++] = (uint8_t)(crc >> 16);
    record[len++] = (uint8_t)(crc >> 24);
    result = pal->fs_write(temporary, record, len) == OS_OK ? OS_OK : OS_ERR_STORAGE;
    if (result == OS_OK)
        result = os_journal_read(pal, temporary, id, &read_old, &read_data);
    if (result == OS_OK && (read_old != had_old || read_data != had_data))
        result = OS_ERR_BAD_FORMAT;
    if (result == OS_OK && pal->fs_rename(temporary, journal) != OS_OK)
        result = OS_ERR_STORAGE;
    if (result != OS_OK && pal->fs_exists(temporary) &&
        pal->fs_delete(temporary) != OS_OK)
        pal->log(3, "package", "Cannot remove temporary journal %s (%d)", temporary,
                 OS_ERR_STORAGE);
    return result;
}

static os_err_t os_recover_install(const os_pal_t *pal, const char *id,
                                   bool had_old, bool had_data)
{
    char stage[OS_PATH_SIZE], destination[OS_PATH_SIZE], backup[OS_PATH_SIZE];
    char old_data[OS_PATH_SIZE], new_data[OS_PATH_SIZE], journal[OS_PATH_SIZE];
    bool staged, installed, backed_up, data_in_backup, data_installed;
    os_err_t result;
    if (!os_path_join(stage, sizeof(stage), "/store/staging", id) ||
        !os_path_join(destination, sizeof(destination), "/store/apps", id) ||
        !os_path_join(backup, sizeof(backup), "/store/backup", id) ||
        !os_path_join(old_data, sizeof(old_data), backup, "data") ||
        !os_path_join(new_data, sizeof(new_data), destination, "data"))
        return OS_ERR_LIMIT;
    result = os_journal_path(journal, sizeof(journal), id, "txn");
    if (result != OS_OK) return result;
    staged = pal->fs_exists(stage);
    installed = pal->fs_exists(destination);
    backed_up = pal->fs_exists(backup);
    data_in_backup = pal->fs_exists(old_data);
    data_installed = pal->fs_exists(new_data);

    if (!had_old) {
        if (backed_up || (staged && installed)) return OS_ERR_BAD_FORMAT;
        if (installed) {
            if (!data_installed) return OS_ERR_BAD_FORMAT;
            result = os_existing_app_matches(pal, destination, id);
            if (result != OS_OK) return result;
        }
    } else if (!backed_up) {
        if (!installed || (had_data && !data_installed)) return OS_ERR_BAD_FORMAT;
        result = os_existing_app_matches(pal, destination, id);
        if (result != OS_OK) return result;
    } else if (!installed) {
        if (had_data != data_in_backup) return OS_ERR_BAD_FORMAT;
        result = os_existing_app_matches(pal, backup, id);
        if (result != OS_OK) return result;
        if (pal->fs_rename(backup, destination) != OS_OK) return OS_ERR_STORAGE;
    } else {
        if (staged) return OS_ERR_BAD_FORMAT;
        if (had_data && data_in_backup && !data_installed) {
            result = os_existing_app_matches(pal, backup, id);
            if (result != OS_OK) return result;
            result = os_remove_tree(pal, destination, 0);
            if (result != OS_OK) return result;
            if (pal->fs_rename(backup, destination) != OS_OK) return OS_ERR_STORAGE;
        } else if (!data_in_backup && data_installed) {
            result = os_existing_app_matches(pal, destination, id);
            if (result != OS_OK) return result;
            result = os_remove_tree(pal, backup, 0);
            if (result != OS_OK) return result;
        } else {
            return OS_ERR_BAD_FORMAT;
        }
    }
    if (staged) {
        result = os_remove_tree(pal, stage, 0);
        if (result != OS_OK) return result;
    }
    return pal->fs_delete(journal) == OS_OK ? OS_OK : OS_ERR_STORAGE;
}

typedef struct {
    char id[OS_ID_SIZE];
    bool temporary;
    bool found;
} os_journal_entry_t;

static int os_journal_find(const char *name, bool is_dir, void *user)
{
    os_journal_entry_t *entry = (os_journal_entry_t *)user;
    size_t len = strlen(name), id_len;
    if (is_dir || len <= 4 || (strcmp(name + len - 4, ".txn") &&
                               strcmp(name + len - 4, ".tmp")))
        return OS_ERR_BAD_FORMAT;
    id_len = len - 4;
    if (id_len >= sizeof(entry->id)) return OS_ERR_BAD_FORMAT;
    memcpy(entry->id, name, id_len);
    entry->id[id_len] = '\0';
    if (!os_manifest_valid_id(entry->id)) return OS_ERR_BAD_FORMAT;
    entry->temporary = !strcmp(name + len - 4, ".tmp");
    entry->found = true;
    return OS_ERR_CANCELLED;
}

static int os_orphan_backup(const char *name, bool is_dir, void *user)
{
    const os_pal_t *pal = (const os_pal_t *)user;
    (void)is_dir;
    pal->log(3, "package", "Backup without journal: %s (%d)", name, OS_ERR_STORAGE);
    return OS_ERR_STORAGE;
}

os_err_t os_package_recover(const os_pal_t *pal)
{
    os_journal_entry_t entry;
    char path[OS_PATH_SIZE];
    bool had_old, had_data;
    int listed;
    os_err_t result;
    if (pal == NULL) return OS_ERR_INVALID_ARG;
    for (;;) {
        memset(&entry, 0, sizeof(entry));
        listed = pal->fs_list("/store/transactions", os_journal_find, &entry);
        if (listed == OS_OK && !entry.found) break;
        if (listed != OS_ERR_CANCELLED || !entry.found) {
            result = listed == OS_ERR_BAD_FORMAT ? OS_ERR_BAD_FORMAT : OS_ERR_IO;
            pal->log(3, "package", "Cannot enumerate install journals (%d)", result);
            return result;
        }
        result = os_journal_path(path, sizeof(path), entry.id,
                                 entry.temporary ? "tmp" : "txn");
        if (result == OS_OK && entry.temporary) {
            result = pal->fs_delete(path) == OS_OK ? OS_OK : OS_ERR_STORAGE;
        } else if (result == OS_OK) {
            result = os_journal_read(pal, path, entry.id, &had_old, &had_data);
            if (result == OS_OK)
                result = os_recover_install(pal, entry.id, had_old, had_data);
        }
        if (result != OS_OK) {
            pal->log(3, "package", "Cannot recover install for %s (%d)", entry.id, result);
            return result;
        }
    }
    listed = pal->fs_list("/store/backup", os_orphan_backup, (void *)pal);
    if (listed == OS_ERR_STORAGE) return OS_ERR_STORAGE;
    return listed == OS_OK ? OS_OK : OS_ERR_IO;
}

os_err_t os_package_install(const os_pal_t *pal, const char *package_path,
                            const os_app_detail_t *detail)
{
    char stage[OS_PATH_SIZE], destination[OS_PATH_SIZE], backup[OS_PATH_SIZE];
    char old_data[OS_PATH_SIZE], new_data[OS_PATH_SIZE], stage_data[OS_PATH_SIZE];
    bool had_old, had_old_data;
    os_err_t result;
    if (pal == NULL || package_path == NULL || detail == NULL ||
        !os_manifest_valid_id(detail->info.id)) return OS_ERR_INVALID_ARG;
    if (!os_path_join(stage, sizeof(stage), "/store/staging", detail->info.id) ||
        !os_path_join(destination, sizeof(destination), "/store/apps", detail->info.id) ||
        !os_path_join(backup, sizeof(backup), "/store/backup", detail->info.id) ||
        !os_path_join(old_data, sizeof(old_data), backup, "data") ||
        !os_path_join(new_data, sizeof(new_data), destination, "data") ||
        !os_path_join(stage_data, sizeof(stage_data), stage, "data")) return OS_ERR_LIMIT;
    if (pal->fs_exists(backup)) {
        pal->log(3, "package", "Backup %s requires recovery before installing", backup);
        return OS_ERR_BUSY;
    }
    result = os_remove_tree(pal, stage, 0);
    if (result != OS_OK) return result;
    if (pal->fs_mkdir(stage) != OS_OK) return OS_ERR_STORAGE;
    result = os_package_extract(pal, package_path, detail, stage);
    if (result != OS_OK) {
        if (os_remove_tree(pal, stage, 0) != OS_OK)
            pal->log(3, "package", "Failed to clean staging directory %s", stage);
        return result;
    }
    had_old = pal->fs_exists(destination);
    if (had_old) {
        result = os_existing_app_matches(pal, destination, detail->info.id);
        if (result != OS_OK) {
            if (os_remove_tree(pal, stage, 0) != OS_OK)
                pal->log(3, "package", "Failed to clean staging directory %s", stage);
            return result;
        }
    }
    had_old_data = had_old && pal->fs_exists(new_data);
    if (!had_old_data && pal->fs_mkdir(stage_data) != OS_OK) {
        if (os_remove_tree(pal, stage, 0) != OS_OK)
            pal->log(3, "package", "Failed to clean staging directory %s", stage);
        return OS_ERR_STORAGE;
    }
    result = os_journal_write(pal, detail->info.id, had_old, had_old_data);
    if (result != OS_OK) {
        char journal[OS_PATH_SIZE];
        if (os_journal_path(journal, sizeof(journal), detail->info.id, "txn") == OS_OK &&
            !pal->fs_exists(journal) && os_remove_tree(pal, stage, 0) != OS_OK)
            pal->log(3, "package", "Failed to clean staging directory %s (%d)",
                     stage, OS_ERR_STORAGE);
        return result;
    }
    if (had_old && pal->fs_rename(destination, backup) != OS_OK) result = OS_ERR_STORAGE;
    if (result == OS_OK && pal->fs_rename(stage, destination) != OS_OK)
        result = OS_ERR_STORAGE;
    if (result == OS_OK && had_old_data && pal->fs_rename(old_data, new_data) != OS_OK)
        result = OS_ERR_STORAGE;
    {
        os_err_t recovered = os_recover_install(pal, detail->info.id, had_old, had_old_data);
        if (recovered != OS_OK) {
            pal->log(3, "package", "Install recovery failed for %s (%d)",
                     detail->info.id, recovered);
            if (result == OS_OK) result = recovered;
        }
    }
    return result;
}

os_err_t os_package_remove(const os_pal_t *pal, const char *id)
{
    char path[OS_PATH_SIZE], manifest[OS_PATH_SIZE];
    os_app_detail_t *detail;
    os_err_t result;
    if (pal == NULL || !os_manifest_valid_id(id)) return OS_ERR_INVALID_ARG;
    if (!os_path_join(path, sizeof(path), "/store/apps", id) ||
        !os_path_join(manifest, sizeof(manifest), path, "manifest.json")) return OS_ERR_LIMIT;
    if (!pal->fs_exists(path)) return OS_ERR_NOT_FOUND;
    detail = (os_app_detail_t *)pal->mem_alloc(sizeof(*detail));
    if (detail == NULL) return OS_ERR_NO_MEMORY;
    result = os_manifest_read_package_file(pal, manifest, detail);
    if (result == OS_ERR_NOT_FOUND) result = OS_ERR_IO;
    if (result == OS_OK && strcmp(detail->info.id, id)) result = OS_ERR_MANIFEST_INVALID;
    if (result == OS_OK && !strcmp(detail->info.type, "system")) result = OS_ERR_PERMISSION;
    pal->mem_free(detail);
    if (result != OS_OK) return result;
    return os_remove_tree(pal, path, 0);
}
