#include "os_manifest.h"
#include "os_package.h"
#include "os_sha256.h"

#include <stdio.h>
#include <string.h>

#define OS_INDEX_LIMIT (128u * 1024u)
#define OS_DETAIL_LIMIT (32u * 1024u)
#define OS_INDEX_STAGING "/store/cache/index.tmp"
#define OS_DETAIL_STAGING "/store/cache/detail.tmp"

typedef struct {
    char id[OS_ID_SIZE];
    uint8_t digest[32];
    uint64_t updated;
    size_t ordinal;
} os_index_entry_t;

typedef struct os_detail_job {
    struct os_detail_job *next;
    os_app_info_t info;
    os_app_detail_t detail;
    os_detail_cb callback;
    void *user;
    os_err_t result;
} os_detail_job_t;

typedef struct {
    const os_pal_t *pal;
    os_config_t config;
    char repo_url[OS_PATH_SIZE];
    uint8_t repo_key[32];
    uint8_t native_key[32];
    void *mutex;
    os_state_t state;
    os_index_entry_t *index;
    unsigned index_slot;
    bool has_index;
    bool refresh_busy;
    bool detail_busy;
    unsigned active_jobs;
    bool package_busy;
    bool lifecycle_busy;
    bool shutting_down;
    os_detail_job_t *done_head;
    os_detail_job_t *done_tail;
    char running_id[OS_ID_SIZE];
} os_context_t;

typedef struct {
    const os_pal_t *pal;
    uint8_t *data;
    size_t len;
    size_t capacity;
    size_t limit;
    os_err_t error;
} os_buffer_t;

static os_context_t os_context;
static const char *const os_index_paths[] = {
    "/store/cache/index-0.bin", "/store/cache/index-1.bin"
};

static os_err_t os_stop_id(const char *id);

static bool os_pal_valid(const os_pal_t *pal)
{
    return pal != NULL && pal->http_get != NULL && pal->fs_write != NULL &&
           pal->fs_read != NULL && pal->fs_exists != NULL && pal->fs_delete != NULL &&
           pal->fs_append != NULL && pal->fs_mkdir != NULL && pal->fs_list != NULL &&
           pal->fs_rename != NULL && pal->fs_open_read != NULL &&
           pal->fs_read_chunk != NULL && pal->fs_close_read != NULL &&
           pal->mem_alloc != NULL && pal->mem_free != NULL &&
           pal->task_create != NULL && pal->arch != NULL && pal->log != NULL &&
           pal->mutex_create != NULL && pal->mutex_lock != NULL &&
           pal->mutex_unlock != NULL && pal->mutex_destroy != NULL &&
           pal->delay_ms != NULL;
}

static bool os_ready(void)
{
    return os_context.pal != NULL && !os_context.shutting_down;
}

static void os_lock(void)
{
    os_context.pal->mutex_lock(os_context.mutex);
}

static void os_unlock(void)
{
    os_context.pal->mutex_unlock(os_context.mutex);
}

static os_err_t os_lifecycle_begin(void)
{
    bool available;
    os_lock();
    available = !os_context.lifecycle_busy;
    if (available) os_context.lifecycle_busy = true;
    os_unlock();
    return available ? OS_OK : OS_ERR_BUSY;
}

static void os_lifecycle_end(void)
{
    os_lock();
    os_context.lifecycle_busy = false;
    os_unlock();
}

static bool os_package_begin(void)
{
    bool available;
    os_lock();
    available = !os_context.package_busy &&
                os_context.state.download != OS_DOWNLOAD_DOWNLOADING;
    if (available) os_context.package_busy = true;
    os_unlock();
    return available;
}

static void os_package_end(void)
{
    os_lock();
    os_context.package_busy = false;
    os_unlock();
}

static bool os_detail_begin(void)
{
    for (;;) {
        os_lock();
        if (os_context.shutting_down) {
            os_unlock();
            return false;
        }
        if (!os_context.detail_busy) {
            os_context.detail_busy = true;
            os_unlock();
            return true;
        }
        os_unlock();
        os_context.pal->delay_ms(1);
    }
}

static void os_detail_end(void)
{
    os_lock();
    os_context.detail_busy = false;
    os_unlock();
}

static bool os_format(char *out, size_t size, const char *format,
                      const char *a, const char *b)
{
    int n = snprintf(out, size, format, a, b);
    return n >= 0 && (size_t)n < size;
}

static int os_buffer_append(const uint8_t *data, size_t len, size_t total, void *user)
{
    os_buffer_t *buffer = (os_buffer_t *)user;
    size_t needed, capacity;
    uint8_t *new_data;
    if ((total != 0 && total > buffer->limit) || len > buffer->limit - buffer->len) {
        buffer->error = OS_ERR_LIMIT;
        return OS_ERR_LIMIT;
    }
    if (len == 0) return OS_OK;
    if (data == NULL) {
        buffer->error = OS_ERR_NETWORK;
        return OS_ERR_NETWORK;
    }
    needed = buffer->len + len;
    if (needed > buffer->capacity) {
        capacity = buffer->capacity == 0
                       ? (buffer->limit < 1024 ? buffer->limit : 1024)
                       : buffer->capacity;
        while (capacity < needed) {
            if (capacity > buffer->limit / 2) {
                capacity = buffer->limit;
                break;
            }
            capacity *= 2;
        }
        new_data = (uint8_t *)buffer->pal->mem_alloc(capacity);
        if (new_data == NULL) {
            buffer->error = OS_ERR_NO_MEMORY;
            return OS_ERR_NO_MEMORY;
        }
        if (buffer->len != 0) memcpy(new_data, buffer->data, buffer->len);
        if (buffer->data != NULL) buffer->pal->mem_free(buffer->data);
        buffer->data = new_data;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->len, data, len);
    buffer->len += len;
    return OS_OK;
}

static os_err_t os_fetch(const char *url, size_t limit, os_buffer_t *buffer)
{
    int result;
    memset(buffer, 0, sizeof(*buffer));
    buffer->pal = os_context.pal;
    buffer->limit = limit;
    result = buffer->pal->http_get(url, os_buffer_append, buffer);
    if (result != OS_OK || buffer->error != OS_OK) {
        os_err_t error = buffer->error != OS_OK ? buffer->error : OS_ERR_NETWORK;
        if (buffer->data != NULL) buffer->pal->mem_free(buffer->data);
        buffer->data = NULL;
        return error;
    }
    if (buffer->len == 0) {
        if (buffer->data != NULL) buffer->pal->mem_free(buffer->data);
        buffer->data = NULL;
        return OS_ERR_BAD_FORMAT;
    }
    return OS_OK;
}

typedef struct {
    const os_pal_t *pal;
    void *handle;
    os_sha256_t *hash;
    size_t bytes;
    size_t limit;
    bool eof;
} os_file_reader_t;

typedef struct {
    const os_pal_t *pal;
    const char *path;
    size_t limit;
    size_t received;
    os_sha256_t hash;
    os_err_t error;
} os_file_download_t;

typedef struct {
    const os_pal_t *pal;
    const char *path;
    os_index_entry_t *entries;
    bool trusted;
} os_index_writer_t;

static int os_file_read(void *user, uint8_t *data, size_t capacity, size_t *len)
{
    os_file_reader_t *reader = (os_file_reader_t *)user;
    int result = reader->pal->fs_read_chunk(reader->handle, data, capacity, len);
    if (result != OS_OK) return result;
    if (*len > capacity || *len > SIZE_MAX - reader->bytes) return OS_ERR_IO;
    if (reader->limit != 0 &&
        (reader->bytes > reader->limit || *len > reader->limit - reader->bytes))
        return OS_ERR_LIMIT;
    if (reader->hash != NULL) os_sha256_update(reader->hash, data, *len);
    reader->bytes += *len;
    if (*len == 0) reader->eof = true;
    return OS_OK;
}

static os_err_t os_file_close(os_file_reader_t *reader, os_err_t result)
{
    if (reader->pal->fs_close_read(reader->handle) != OS_OK) {
        if (result == OS_OK) result = OS_ERR_IO;
        else reader->pal->log(2, "store", "Closing file failed (%d)", OS_ERR_IO);
    }
    return result;
}

static void os_index_digest(const os_app_info_t *app, uint8_t digest[32])
{
    os_sha256_t sha;
    os_sha256_init(&sha);
    os_sha256_update(&sha, (const uint8_t *)app, sizeof(*app));
    os_sha256_final(&sha, digest);
}

static int os_file_download_chunk(const uint8_t *data, size_t len, size_t total,
                                  void *user)
{
    os_file_download_t *download = (os_file_download_t *)user;
    if (download->error != OS_OK) return download->error;
    if ((total != 0 && total > download->limit) ||
        len > download->limit - download->received) {
        download->error = OS_ERR_LIMIT;
    } else if (len != 0 && data == NULL) {
        download->error = OS_ERR_NETWORK;
    } else if (len != 0 && download->pal->fs_append(download->path, data, len) != OS_OK) {
        download->error = OS_ERR_STORAGE;
    } else {
        if (len != 0) os_sha256_update(&download->hash, data, len);
        download->received += len;
    }
    return download->error;
}

static os_err_t os_fetch_file(const char *url, const char *path, size_t limit,
                              bool *created, uint8_t digest[32], size_t *length)
{
    os_file_download_t download;
    int result;
    memset(&download, 0, sizeof(download));
    download.pal = os_context.pal;
    download.path = path;
    download.limit = limit;
    os_sha256_init(&download.hash);
    *created = true;
    if (download.pal->fs_write(path, NULL, 0) != OS_OK)
        return OS_ERR_STORAGE;
    result = download.pal->http_get(url, os_file_download_chunk, &download);
    if (download.error != OS_OK) return download.error;
    if (result != OS_OK) return OS_ERR_NETWORK;
    if (download.received == 0) return OS_ERR_BAD_FORMAT;
    os_sha256_final(&download.hash, digest);
    *length = download.received;
    return OS_OK;
}

static os_err_t os_fetch_signature(const char *url, os_buffer_t *signature)
{
    char signature_url[OS_PATH_SIZE * 2];
    os_err_t result;
    memset(signature, 0, sizeof(*signature));
    if (os_context.config.repo_public_key == NULL) return OS_OK;
    if (!os_format(signature_url, sizeof(signature_url), "%s%s", url, ".sig"))
        return OS_ERR_LIMIT;
    result = os_fetch(signature_url, 64, signature);
    if (result != OS_OK) return result == OS_ERR_NO_MEMORY ? result : OS_ERR_SIGNATURE;
    if (signature->len != 64) {
        os_context.pal->mem_free(signature->data);
        signature->data = NULL;
        return OS_ERR_SIGNATURE;
    }
    return OS_OK;
}

static os_err_t os_verify_file(const char *path, size_t limit,
                               const uint8_t *signature, size_t signature_len,
                               const uint8_t *expected, size_t expected_length,
                               uint8_t digest[32], size_t *length, bool *trusted)
{
    os_file_reader_t reader;
    os_sha256_t hash;
    uint8_t buffer[512];
    os_err_t result = OS_OK;
    int checked, opened;
    size_t count;
    *trusted = false;
    if (os_context.config.repo_public_key == NULL) {
        if (!os_context.config.allow_unsigned_repo) return OS_ERR_SIGNATURE;
        if (expected != NULL) {
            memcpy(digest, expected, 32);
            *length = expected_length;
            return OS_OK;
        }
    } else if (signature == NULL || signature_len != 64) return OS_ERR_SIGNATURE;
    memset(&reader, 0, sizeof(reader));
    reader.pal = os_context.pal;
    reader.hash = &hash;
    reader.limit = limit;
    os_sha256_init(&hash);
    opened = reader.pal->fs_open_read(path, &reader.handle);
    if (opened != OS_OK) return opened < OS_OK ? (os_err_t)opened : OS_ERR_IO;
    if (os_context.config.repo_public_key != NULL) {
        checked = reader.pal->ed25519_verify_stream(os_context.repo_key, signature,
                                                    os_file_read, &reader);
        result = checked <= OS_OK ? (os_err_t)checked : OS_ERR_SIGNATURE;
    } else {
        do {
            count = 0;
            checked = os_file_read(&reader, buffer, sizeof(buffer), &count);
            if (checked != OS_OK) {
                result = checked < 0 ? (os_err_t)checked : OS_ERR_IO;
                break;
            }
        } while (count != 0);
    }
    result = os_file_close(&reader, result);
    if (result == OS_OK) {
        os_sha256_final(&hash, digest);
        if (!reader.eof ||
            (expected != NULL &&
             (reader.bytes != expected_length || memcmp(digest, expected, 32) != 0)))
            result = OS_ERR_CHECKSUM;
        else {
            *length = reader.bytes;
            *trusted = os_context.config.repo_public_key != NULL;
        }
    }
    return result;
}

static os_err_t os_index_verify(const char *url, const uint8_t expected[32],
                                size_t length, bool *trusted)
{
    os_buffer_t signature;
    uint8_t digest[32];
    size_t verified_length;
    os_err_t result = os_fetch_signature(url, &signature);
    if (result == OS_OK)
        result = os_verify_file(OS_INDEX_STAGING, OS_INDEX_LIMIT,
                                signature.data, signature.len, expected, length,
                                digest, &verified_length, trusted);
    if (signature.data != NULL) os_context.pal->mem_free(signature.data);
    return result;
}

static os_err_t os_index_write_app(os_app_info_t *app, size_t index, void *user)
{
    os_index_writer_t *writer = (os_index_writer_t *)user;
    os_index_entry_t *entry = &writer->entries[index];
    if (!writer->trusted) app->publisher_verified = false;
    memcpy(entry->id, app->id, strlen(app->id) + 1);
    entry->updated = app->updated;
    entry->ordinal = index;
    os_index_digest(app, entry->digest);
    if (writer->pal->fs_append(writer->path, (const uint8_t *)app, sizeof(*app)) != OS_OK)
        return OS_ERR_STORAGE;
    return OS_OK;
}

static os_err_t os_index_parse(unsigned slot, bool trusted, const uint8_t expected[32],
                               size_t length,
                               os_index_entry_t **output, size_t *count)
{
    const os_pal_t *pal = os_context.pal;
    os_index_entry_t *entries;
    char (*seen)[OS_ID_SIZE];
    os_index_writer_t writer;
    os_file_reader_t reader;
    os_sha256_t hash;
    uint8_t digest[32];
    os_json_t json;
    os_err_t result;
    entries = (os_index_entry_t *)pal->mem_alloc(sizeof(*entries) * OS_MAX_APPS);
    if (entries == NULL) return OS_ERR_NO_MEMORY;
    seen = (char (*)[OS_ID_SIZE])pal->mem_alloc(OS_ID_SIZE * OS_MAX_APPS);
    if (seen == NULL) {
        pal->mem_free(entries);
        return OS_ERR_NO_MEMORY;
    }
    memset(entries, 0, sizeof(*entries) * OS_MAX_APPS);
    writer.pal = pal;
    writer.path = os_index_paths[slot];
    writer.entries = entries;
    writer.trusted = trusted;
    memset(&reader, 0, sizeof(reader));
    reader.pal = pal;
    reader.hash = &hash;
    reader.limit = OS_INDEX_LIMIT;
    os_sha256_init(&hash);
    if (pal->fs_write(writer.path, NULL, 0) != OS_OK) result = OS_ERR_STORAGE;
    else if (pal->fs_open_read(OS_INDEX_STAGING, &reader.handle) != OS_OK)
        result = OS_ERR_IO;
    else {
        os_json_init_stream(&json, os_file_read, &reader);
        result = os_manifest_parse_index(&json, seen, OS_MAX_APPS,
                                         os_index_write_app, &writer, count);
        result = os_file_close(&reader, result);
        if (result == OS_OK) {
            os_sha256_final(&hash, digest);
            if (!reader.eof || reader.bytes != length ||
                memcmp(digest, expected, sizeof(digest)) != 0)
                result = OS_ERR_CHECKSUM;
        }
    }
    pal->mem_free(seen);
    if (result != OS_OK) pal->mem_free(entries);
    else *output = entries;
    return result;
}

static os_err_t os_file_read_exact(os_file_reader_t *reader, uint8_t *data, size_t len)
{
    while (len != 0) {
        size_t count = 0;
        int result = os_file_read(reader, data, len, &count);
        if (result != OS_OK) return result < OS_OK ? (os_err_t)result : OS_ERR_IO;
        if (count == 0 || count > len) return OS_ERR_CHECKSUM;
        data += count;
        len -= count;
    }
    return OS_OK;
}

static os_err_t os_index_read_locked(size_t index, os_app_info_t *app)
{
    const os_index_entry_t *entry;
    os_file_reader_t reader;
    uint8_t scratch[512], digest[32];
    size_t remaining;
    os_err_t result = OS_OK;
    if (!os_context.has_index || index >= os_context.state.app_count)
        return OS_ERR_NOT_FOUND;
    entry = &os_context.index[index];
    if (entry->ordinal >= OS_MAX_APPS) return OS_ERR_CHECKSUM;
    memset(&reader, 0, sizeof(reader));
    reader.pal = os_context.pal;
    if (reader.pal->fs_open_read(os_index_paths[os_context.index_slot], &reader.handle) != OS_OK)
        return OS_ERR_IO;
    remaining = entry->ordinal * sizeof(*app);
    while (result == OS_OK && remaining != 0) {
        size_t chunk = remaining < sizeof(scratch) ? remaining : sizeof(scratch);
        result = os_file_read_exact(&reader, scratch, chunk);
        remaining -= chunk;
    }
    if (result == OS_OK) result = os_file_read_exact(&reader, (uint8_t *)app, sizeof(*app));
    result = os_file_close(&reader, result);
    if (result == OS_OK) {
        os_index_digest(app, digest);
        if (memcmp(digest, entry->digest, sizeof(digest)) != 0 ||
            strcmp(app->id, entry->id) != 0) result = OS_ERR_CHECKSUM;
    }
    return result;
}

static os_err_t os_find_app(const char *id, os_app_info_t *app)
{
    size_t i;
    for (i = 0; i < os_context.state.app_count; i++) {
        if (!strcmp(os_context.index[i].id, id)) return os_index_read_locked(i, app);
    }
    return OS_ERR_NOT_FOUND;
}

static void os_sort_apps(os_index_entry_t *apps, size_t count)
{
    size_t i;
    for (i = 1; i < count; i++) {
        os_index_entry_t item = apps[i];
        size_t j = i;
        while (j > 0 && apps[j - 1].updated < item.updated) {
            apps[j] = apps[j - 1];
            j--;
        }
        apps[j] = item;
    }
}

static os_err_t os_parse_checked_detail(const os_app_info_t *info, os_json_t *json,
                                        bool trusted, os_app_detail_t *detail)
{
    os_err_t result = os_manifest_parse_detail(json, detail);
    if (result != OS_OK) return result;
    if (strcmp(info->id, detail->info.id) ||
        strcmp(info->version, detail->info.version) ||
        info->build != detail->info.build ||
        info->size != detail->info.size ||
        strcmp(info->publisher_id, detail->info.publisher_id)) {
        return OS_ERR_MANIFEST_INVALID;
    }
    if (trusted && detail->package_sha256[0] == '\0') return OS_ERR_MANIFEST_INVALID;
    detail->metadata_trusted = trusted;
    if (!trusted) detail->info.publisher_verified = false;
    return OS_OK;
}

static os_err_t os_detail_read(const os_app_info_t *info, const char *path,
                               const uint8_t expected[32], size_t length,
                               bool trusted, os_app_detail_t *detail)
{
    os_file_reader_t reader;
    os_sha256_t hash;
    os_json_t json;
    uint8_t digest[32];
    os_err_t result;
    int opened;
    memset(&reader, 0, sizeof(reader));
    reader.pal = os_context.pal;
    reader.hash = &hash;
    reader.limit = OS_DETAIL_LIMIT;
    os_sha256_init(&hash);
    opened = reader.pal->fs_open_read(path, &reader.handle);
    if (opened != OS_OK) return opened < OS_OK ? (os_err_t)opened : OS_ERR_IO;
    os_json_init_stream(&json, os_file_read, &reader);
    result = os_parse_checked_detail(info, &json, trusted, detail);
    result = os_file_close(&reader, result);
    if (result == OS_OK) {
        os_sha256_final(&hash, digest);
        if (!reader.eof || reader.bytes != length || memcmp(digest, expected, 32) != 0)
            result = OS_ERR_CHECKSUM;
    }
    return result;
}

static os_err_t os_read_signature(const char *path, uint8_t signature[64])
{
    os_file_reader_t reader;
    uint8_t extra;
    size_t count = 0;
    os_err_t result;
    int opened;
    memset(&reader, 0, sizeof(reader));
    reader.pal = os_context.pal;
    reader.limit = 65;
    opened = reader.pal->fs_open_read(path, &reader.handle);
    if (opened != OS_OK) {
        if (opened == OS_ERR_NOT_FOUND) return OS_ERR_SIGNATURE;
        return opened < OS_OK ? (os_err_t)opened : OS_ERR_IO;
    }
    result = os_file_read_exact(&reader, signature, 64);
    if (result == OS_OK) {
        int read_result = os_file_read(&reader, &extra, 1, &count);
        if (read_result != OS_OK)
            result = read_result < OS_OK ? (os_err_t)read_result : OS_ERR_IO;
        else if (count != 0) result = OS_ERR_SIGNATURE;
    } else if (result == OS_ERR_CHECKSUM) result = OS_ERR_SIGNATURE;
    return os_file_close(&reader, result);
}

static os_err_t os_detail_cache(const os_app_info_t *info, os_app_detail_t *detail)
{
    char path[OS_PATH_SIZE], sig_path[OS_PATH_SIZE];
    uint8_t signature[64], digest[32];
    size_t length = 0, signature_len = 0;
    bool trusted;
    os_err_t result;
    const os_pal_t *pal = os_context.pal;
    if (!os_format(path, sizeof(path), "/store/cache/detail/%s%s", info->id, ".json") ||
        !os_format(sig_path, sizeof(sig_path), "%s%s", path, ".sig")) return OS_ERR_LIMIT;
    os_lock();
    result = pal->fs_exists(path) ? OS_OK : OS_ERR_NOT_FOUND;
    if (result == OS_OK && os_context.config.repo_public_key != NULL) {
        result = os_read_signature(sig_path, signature);
        if (result == OS_OK) signature_len = sizeof(signature);
    }
    if (result == OS_OK)
        result = os_verify_file(path, OS_DETAIL_LIMIT, signature, signature_len, NULL, 0,
                                digest, &length, &trusted);
    if (result == OS_OK)
        result = os_detail_read(info, path, digest, length, trusted, detail);
    os_unlock();
    return result;
}

static os_err_t os_detail_network(const os_app_info_t *info, os_app_detail_t *detail)
{
    char url[OS_PATH_SIZE * 2], path[OS_PATH_SIZE], sig_path[OS_PATH_SIZE];
    os_buffer_t signature = {0};
    uint8_t downloaded[32], verified[32];
    size_t downloaded_length = 0, verified_length = 0;
    bool trusted = false, created = false;
    os_err_t result;
    const os_pal_t *pal = os_context.pal;
    if (!os_format(url, sizeof(url), "%s/%s", os_context.repo_url, info->detail) ||
        !os_format(path, sizeof(path), "/store/cache/detail/%s%s", info->id, ".json") ||
        !os_format(sig_path, sizeof(sig_path), "%s%s", path, ".sig")) return OS_ERR_LIMIT;
    if (!os_detail_begin()) return OS_ERR_NOT_INITIALIZED;
    result = os_fetch_file(url, OS_DETAIL_STAGING, OS_DETAIL_LIMIT, &created,
                           downloaded, &downloaded_length);
    if (result == OS_OK) result = os_fetch_signature(url, &signature);
    if (result == OS_OK)
        result = os_verify_file(OS_DETAIL_STAGING, OS_DETAIL_LIMIT,
                                signature.data, signature.len, downloaded, downloaded_length,
                                verified, &verified_length, &trusted);
    if (result == OS_OK)
        result = os_detail_read(info, OS_DETAIL_STAGING, verified, verified_length,
                                trusted, detail);
    if (result == OS_OK) {
        os_lock();
        if (trusted && pal->fs_write(sig_path, signature.data, signature.len) != OS_OK)
            result = OS_ERR_STORAGE;
        if (result == OS_OK && pal->fs_exists(path) && pal->fs_delete(path) != OS_OK)
            result = OS_ERR_STORAGE;
        if (result == OS_OK && pal->fs_rename(OS_DETAIL_STAGING, path) != OS_OK)
            result = OS_ERR_STORAGE;
        else if (result == OS_OK) created = false;
        os_unlock();
    }
    if (signature.data != NULL) pal->mem_free(signature.data);
    if (created && pal->fs_exists(OS_DETAIL_STAGING) &&
        pal->fs_delete(OS_DETAIL_STAGING) != OS_OK)
        pal->log(2, "store", "Could not remove temporary detail (%d)", OS_ERR_STORAGE);
    os_detail_end();
    return result;
}

static void os_detail_worker(void *arg)
{
    os_detail_job_t *job = (os_detail_job_t *)arg;
    job->result = os_detail_network(&job->info, &job->detail);
    os_lock();
    job->next = NULL;
    if (os_context.done_tail == NULL) os_context.done_head = job;
    else os_context.done_tail->next = job;
    os_context.done_tail = job;
    os_context.active_jobs--;
    os_unlock();
}

os_err_t os_init(const os_config_t *config)
{
    const os_pal_t *pal;
    os_err_t result;
    size_t len;
    if (config == NULL || config->repo_url == NULL) return OS_ERR_INVALID_ARG;
    if (os_context.pal != NULL) return OS_ERR_BUSY;
    pal = config->pal != NULL ? config->pal : os_pal_default();
    if (!os_pal_valid(pal)) return OS_ERR_INVALID_ARG;
    if ((!config->allow_unsigned_repo && config->repo_public_key == NULL) ||
        (config->repo_public_key != NULL &&
         (pal->ed25519_verify == NULL || pal->ed25519_verify_stream == NULL)))
        return OS_ERR_SIGNATURE;
    if (strncmp(config->repo_url, "https://", 8) &&
        (!config->allow_unsigned_repo || strncmp(config->repo_url, "http://", 7)))
        return OS_ERR_INVALID_ARG;
    len = strlen(config->repo_url);
    while (len > 0 && config->repo_url[len - 1] == '/') len--;
    if (len == 0 || len >= sizeof(os_context.repo_url)) return OS_ERR_LIMIT;
    memset(&os_context, 0, sizeof(os_context));
    os_context.pal = pal;
    os_context.config = *config;
    memcpy(os_context.repo_url, config->repo_url, len);
    os_context.repo_url[len] = '\0';
    os_context.config.repo_url = os_context.repo_url;
    if (config->repo_public_key != NULL) {
        memcpy(os_context.repo_key, config->repo_public_key, sizeof(os_context.repo_key));
        os_context.config.repo_public_key = os_context.repo_key;
    }
    if (config->native_public_key != NULL) {
        memcpy(os_context.native_key, config->native_public_key, sizeof(os_context.native_key));
        os_context.config.native_public_key = os_context.native_key;
    }
    os_context.mutex = pal->mutex_create();
    if (os_context.mutex == NULL) {
        memset(&os_context, 0, sizeof(os_context));
        return OS_ERR_NO_MEMORY;
    }
    if (pal->fs_mkdir("/store/apps") != OS_OK ||
        pal->fs_mkdir("/store/cache/detail") != OS_OK ||
        pal->fs_mkdir("/store/libs") != OS_OK ||
        pal->fs_mkdir("/store/staging") != OS_OK ||
        pal->fs_mkdir("/store/backup") != OS_OK ||
        pal->fs_mkdir("/store/transactions") != OS_OK) {
        pal->mutex_destroy(os_context.mutex);
        memset(&os_context, 0, sizeof(os_context));
        return OS_ERR_STORAGE;
    }
    result = os_package_recover(pal);
    if (result != OS_OK) {
        pal->mutex_destroy(os_context.mutex);
        memset(&os_context, 0, sizeof(os_context));
        return result;
    }
    os_context.state.download = OS_DOWNLOAD_IDLE;
    return OS_OK;
}

os_err_t os_deinit(void)
{
    const os_pal_t *pal;
    os_detail_job_t *job, *next;
    unsigned active;
    os_err_t result;
    if (os_context.pal == NULL) return OS_OK;
    result = os_lifecycle_begin();
    if (result != OS_OK) return result;
    pal = os_context.pal;
    os_lock();
    os_context.shutting_down = true;
    os_unlock();
    do {
        os_lock();
        active = os_context.active_jobs;
        os_unlock();
        if (active != 0) pal->delay_ms(1);
    } while (active != 0);
    result = os_stop_id(NULL);
    if (result != OS_OK) {
        os_lock();
        os_context.shutting_down = false;
        os_unlock();
        os_lifecycle_end();
        return result;
    }
    for (job = os_context.done_head; job != NULL; job = next) {
        next = job->next;
        pal->mem_free(job);
    }
    if (os_context.index != NULL) pal->mem_free(os_context.index);
    pal->mutex_destroy(os_context.mutex);
    memset(&os_context, 0, sizeof(os_context));
    return OS_OK;
}

os_err_t os_open(void)
{
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    os_lock();
    os_context.state.open = true;
    os_unlock();
    return OS_OK;
}

void os_close(void)
{
    if (!os_ready()) return;
    os_lock();
    os_context.state.open = false;
    os_unlock();
}

os_err_t os_refresh(void)
{
    char url[OS_PATH_SIZE * 2];
    os_index_entry_t *entries = NULL, *old_entries;
    uint8_t digest[32];
    size_t count = 0, length = 0;
    unsigned slot;
    bool trusted = false, created = false;
    os_err_t result;
    const os_pal_t *pal;
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    pal = os_context.pal;
    os_lock();
    if (os_context.refresh_busy) {
        os_unlock();
        return OS_ERR_BUSY;
    }
    os_context.refresh_busy = true;
    slot = os_context.has_index ? 1u - os_context.index_slot : 0u;
    os_unlock();
    result = os_format(url, sizeof(url), "%s/%s", os_context.repo_url, "index.json")
                 ? OS_OK : OS_ERR_LIMIT;
    if (result == OS_OK)
        result = os_fetch_file(url, OS_INDEX_STAGING, OS_INDEX_LIMIT, &created, digest, &length);
    if (result == OS_OK) result = os_index_verify(url, digest, length, &trusted);
    if (result == OS_OK)
        result = os_index_parse(slot, trusted, digest, length, &entries, &count);
    if (result == OS_OK) {
        os_sort_apps(entries, count);
        os_lock();
        old_entries = os_context.index;
        os_context.index = entries;
        os_context.index_slot = slot;
        os_context.has_index = true;
        os_context.state.app_count = count;
        os_unlock();
        if (old_entries != NULL) pal->mem_free(old_entries);
    }
    if (created && pal->fs_exists(OS_INDEX_STAGING) &&
        pal->fs_delete(OS_INDEX_STAGING) != OS_OK)
        pal->log(2, "store", "Could not remove temporary index (%d)", OS_ERR_STORAGE);
    os_lock();
    os_context.refresh_busy = false;
    os_unlock();
    return result;
}

os_err_t os_get_app_detail(const char *id, os_detail_cb cb, void *user)
{
    os_detail_job_t *job;
    const os_pal_t *pal;
    os_app_info_t app;
    os_err_t result;
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    if (!os_manifest_valid_id(id) || cb == NULL) return OS_ERR_INVALID_ARG;
    pal = os_context.pal;
    os_lock();
    result = os_find_app(id, &app);
    if (result != OS_OK) {
        os_unlock();
        return result;
    }
    job = (os_detail_job_t *)os_context.pal->mem_alloc(sizeof(*job));
    if (job == NULL) {
        os_unlock();
        return OS_ERR_NO_MEMORY;
    }
    memset(job, 0, sizeof(*job));
    job->info = app;
    job->callback = cb;
    job->user = user;
    os_unlock();
    result = os_detail_cache(&job->info, &job->detail);
    if (result == OS_OK) {
        cb(OS_OK, &job->detail, user);
        pal->mem_free(job);
        return OS_OK;
    }
    if (result != OS_ERR_NOT_FOUND)
        os_context.pal->log(2, "store", "Ignoring invalid detail cache for %s: %s",
                            id, os_error_string(result));
    os_lock();
    os_context.active_jobs++;
    os_unlock();
    if (os_context.pal->task_create(os_detail_worker, "os_detail", 8192, 2, job) != OS_OK) {
        os_lock();
        os_context.active_jobs--;
        os_unlock();
        os_context.pal->mem_free(job);
        return OS_ERR_NO_MEMORY;
    }
    return OS_OK;
}

void os_poll(void)
{
    const os_pal_t *pal;
    os_detail_job_t *job;
    if (!os_ready()) return;
    pal = os_context.pal;
    for (;;) {
        os_lock();
        job = os_context.done_head;
        if (job != NULL) {
            os_context.done_head = job->next;
            if (os_context.done_head == NULL) os_context.done_tail = NULL;
        }
        os_unlock();
        if (job == NULL) return;
        job->callback(job->result, job->result == OS_OK ? &job->detail : NULL, job->user);
        pal->mem_free(job);
        if (!os_ready()) return;
    }
}

typedef struct {
    char path[OS_PATH_SIZE];
    os_progress_cb callback;
    void *user;
    size_t received;
    os_err_t error;
} os_download_ctx_t;

static int os_download_chunk(const uint8_t *data, size_t len, size_t total, void *user)
{
    os_download_ctx_t *download = (os_download_ctx_t *)user;
    if (len > SIZE_MAX - download->received ||
        os_context.pal->fs_append(download->path, data, len) != OS_OK) {
        download->error = OS_ERR_STORAGE;
        return download->error;
    }
    download->received += len;
    os_lock();
    os_context.state.downloaded = download->received;
    os_context.state.download_total = total;
    os_unlock();
    if (download->callback != NULL) download->callback(download->received, total, download->user);
    return OS_OK;
}

static os_err_t os_download_impl(const char *id, os_progress_cb cb, void *user,
                                 bool installing)
{
    char url[OS_PATH_SIZE * 2], rel[OS_PATH_SIZE], final_path[OS_PATH_SIZE];
    os_download_ctx_t download;
    os_app_info_t info;
    os_err_t result = OS_OK;
    int network;
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    if (!os_manifest_valid_id(id)) return OS_ERR_INVALID_ARG;
    os_lock();
    result = os_find_app(id, &info);
    if (result != OS_OK) {
        os_unlock();
        return result;
    }
    if (os_context.state.download == OS_DOWNLOAD_DOWNLOADING ||
        (os_context.package_busy && !installing)) {
        os_unlock();
        return OS_ERR_BUSY;
    }
    os_context.state.download = OS_DOWNLOAD_DOWNLOADING;
    os_context.state.downloaded = 0;
    os_context.state.download_total = 0;
    os_context.state.last_error = OS_OK;
    os_unlock();
    memset(&download, 0, sizeof(download));
    download.callback = cb;
    download.user = user;
    if (!os_format(rel, sizeof(rel), "apps/%s/%s.onepkg", id, id) ||
        !os_format(url, sizeof(url), "%s/%s", os_context.repo_url, rel) ||
        !os_format(download.path, sizeof(download.path), "/store/apps/%s%s", id, ".part") ||
        !os_format(final_path, sizeof(final_path), "/store/apps/%s%s", id, ".onepkg")) {
        result = OS_ERR_LIMIT;
    } else if (os_context.pal->fs_write(download.path, NULL, 0) != OS_OK) {
        result = OS_ERR_STORAGE;
    } else {
        network = os_context.pal->http_get(url, os_download_chunk, &download);
        if (download.error != OS_OK) result = download.error;
        else if (network != OS_OK) result = OS_ERR_NETWORK;
        else if (download.received != info.size) result = OS_ERR_BAD_FORMAT;
        else if (os_context.pal->fs_exists(final_path) &&
                 os_context.pal->fs_delete(final_path) != OS_OK)
            result = OS_ERR_STORAGE;
        else if (os_context.pal->fs_rename(download.path, final_path) != OS_OK)
            result = OS_ERR_STORAGE;
    }
    if (result != OS_OK && download.path[0] != '\0' &&
        os_context.pal->fs_exists(download.path) &&
        os_context.pal->fs_delete(download.path) != OS_OK) {
        os_context.pal->log(3, "store", "Failed to remove incomplete download %s", download.path);
    }
    os_lock();
    os_context.state.download = result == OS_OK ? OS_DOWNLOAD_DONE : OS_DOWNLOAD_ERROR;
    os_context.state.last_error = result;
    os_unlock();
    return result;
}

os_err_t os_download(const char *id, os_progress_cb cb, void *user)
{
    return os_download_impl(id, cb, user, false);
}

os_err_t os_get_state(os_state_t *state)
{
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    if (state == NULL) return OS_ERR_INVALID_ARG;
    os_lock();
    *state = os_context.state;
    os_unlock();
    return OS_OK;
}

os_err_t os_get_app(size_t index, os_app_info_t *app)
{
    os_err_t result;
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    if (app == NULL) return OS_ERR_INVALID_ARG;
    os_lock();
    result = os_index_read_locked(index, app);
    os_unlock();
    return result;
}

typedef struct {
    os_fs_entry_cb callback;
    void *user;
} os_installed_list_ctx_t;

static int os_installed_entry(const char *name, bool is_dir, void *user)
{
    os_installed_list_ctx_t *ctx = (os_installed_list_ctx_t *)user;
    if (!is_dir || !os_manifest_valid_id(name)) return OS_OK;
    return ctx->callback(name, true, ctx->user);
}

os_err_t os_get_installed_list(os_fs_entry_cb cb, void *user)
{
    os_installed_list_ctx_t ctx;
    int result;
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    if (cb == NULL) return OS_ERR_INVALID_ARG;
    ctx.callback = cb;
    ctx.user = user;
    result = os_context.pal->fs_list("/store/apps", os_installed_entry, &ctx);
    return result == OS_OK ? OS_OK : OS_ERR_IO;
}

os_err_t os_install(const char *id, os_confirm_cb confirm,
                    os_progress_cb progress, void *user)
{
    os_app_detail_t *detail;
    os_app_info_t info;
    const os_pal_t *pal;
    char package_path[OS_PATH_SIZE];
    os_err_t result;
    size_t i;
    bool arch = false;
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    if (!os_manifest_valid_id(id) || confirm == NULL) return OS_ERR_INVALID_ARG;
    if (!os_package_begin()) return OS_ERR_BUSY;
    pal = os_context.pal;
    result = os_package_recover(pal);
    if (result != OS_OK) {
        os_package_end();
        return result;
    }
    os_lock();
    result = os_find_app(id, &info);
    if (result != OS_OK) {
        os_unlock();
        os_package_end();
        return result;
    }
    os_unlock();
    detail = (os_app_detail_t *)pal->mem_alloc(sizeof(*detail));
    if (detail == NULL) {
        os_package_end();
        return OS_ERR_NO_MEMORY;
    }
    result = os_detail_cache(&info, detail);
    if (result != OS_OK) result = os_detail_network(&info, detail);
    if (result == OS_OK) {
        for (i = 0; i < detail->arch_count; i++) {
            if (!strcmp(detail->arch[i], pal->arch)) arch = true;
        }
        if (!arch) result = OS_ERR_ARCH;
        else if (os_version_cmp(OS_SDK_VERSION, detail->min_sdk) < 0)
            result = OS_ERR_MANIFEST_VERSION;
        else if (pal->mem_available != NULL && pal->mem_available() < 48u * 1024u)
            result = OS_ERR_NO_MEMORY;
    }
    if (result == OS_OK) {
        for (i = 0; i < detail->dep_count; i++) {
            if (!detail->deps[i].optional) {
                pal->log(2, "store", "Required component %s is not installed",
                         detail->deps[i].id);
                result = OS_ERR_DEPENDENCY;
                break;
            }
        }
    }
    if (result == OS_OK && !confirm(detail, user)) result = OS_ERR_CANCELLED;
    if (result == OS_OK) result = os_download_impl(id, progress, user, true);
    if (result == OS_OK &&
        !os_format(package_path, sizeof(package_path), "/store/apps/%s%s", id, ".onepkg"))
        result = OS_ERR_LIMIT;
    if (result == OS_OK) {
        result = os_lifecycle_begin();
        if (result == OS_OK) {
            result = os_stop_id(id);
            if (result == OS_OK) result = os_package_install(pal, package_path, detail);
            if (result == OS_OK && pal->fs_delete(package_path) != OS_OK)
                pal->log(2, "store", "Could not remove downloaded package %s", package_path);
            os_lifecycle_end();
        }
    }
    pal->mem_free(detail);
    os_package_end();
    return result;
}

os_err_t os_uninstall(const char *id)
{
    os_err_t result;
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    if (!os_manifest_valid_id(id)) return OS_ERR_INVALID_ARG;
    if (!os_package_begin()) return OS_ERR_BUSY;
    result = os_package_recover(os_context.pal);
    if (result == OS_OK) {
        result = os_lifecycle_begin();
        if (result == OS_OK) {
            result = os_stop_id(id);
            if (result == OS_OK) result = os_package_remove(os_context.pal, id);
            os_lifecycle_end();
        }
    }
    os_package_end();
    return result;
}

os_err_t os_launch(const char *id)
{
    char path[OS_PATH_SIZE];
    int result;
    os_err_t stopped;
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    if (!os_manifest_valid_id(id)) return OS_ERR_INVALID_ARG;
    if (!os_format(path, sizeof(path), "/store/apps/%s/%s", id, "app.lua")) return OS_ERR_LIMIT;
    if (!os_context.pal->fs_exists(path)) return OS_ERR_NOT_FOUND;
    if (os_context.config.launch == NULL) return OS_ERR_UNSUPPORTED;
    stopped = os_lifecycle_begin();
    if (stopped != OS_OK) return stopped;
    stopped = os_stop_id(NULL);
    if (stopped != OS_OK) {
        os_lifecycle_end();
        return stopped;
    }
    result = os_context.config.launch(id, os_context.config.runtime_user);
    if (result == OS_OK || result == OS_ERR_BUSY) {
        os_lock();
        memcpy(os_context.running_id, id, strlen(id) + 1);
        os_unlock();
    } else if (result > OS_OK) {
        os_context.pal->log(3, "store", "Launch callback returned invalid error %d", result);
        result = OS_ERR_NATIVE;
    }
    os_lifecycle_end();
    return (os_err_t)result;
}

static os_err_t os_stop_id(const char *id)
{
    bool stop;
    int result;
    os_lock();
    stop = os_context.running_id[0] != '\0' &&
           (id == NULL || !strcmp(os_context.running_id, id));
    os_unlock();
    if (!stop) return OS_OK;
    if (os_context.config.stop == NULL) return OS_ERR_UNSUPPORTED;
    result = os_context.config.stop(os_context.config.runtime_user);
    if (result != OS_OK) {
        if (result < OS_OK) return (os_err_t)result;
        os_context.pal->log(3, "store", "Stop callback returned invalid error %d", result);
        return OS_ERR_NATIVE;
    }
    os_lock();
    os_context.running_id[0] = '\0';
    os_unlock();
    return OS_OK;
}

os_err_t os_stop(void)
{
    os_err_t result;
    if (!os_ready()) return OS_ERR_NOT_INITIALIZED;
    result = os_lifecycle_begin();
    if (result == OS_OK) {
        result = os_stop_id(NULL);
        os_lifecycle_end();
    }
    return result;
}

void os_set_home_button(int gpio)
{
    if (!os_ready()) return;
    if (os_context.pal->set_home_button == NULL ||
        os_context.pal->set_home_button(gpio) != OS_OK) {
        os_context.pal->log(2, "store", "Could not register home button GPIO %d", gpio);
    }
}

const char *os_error_string(os_err_t error)
{
    switch (error) {
    case OS_OK: return "success";
    case OS_ERR_INVALID_ARG: return "invalid argument";
    case OS_ERR_NOT_INITIALIZED: return "not initialized";
    case OS_ERR_NO_MEMORY: return "out of memory";
    case OS_ERR_IO: return "filesystem error";
    case OS_ERR_NETWORK: return "network error";
    case OS_ERR_MANIFEST_INVALID: return "invalid manifest";
    case OS_ERR_MANIFEST_VERSION: return "SDK version not supported";
    case OS_ERR_NOT_FOUND: return "not found";
    case OS_ERR_BUSY: return "busy";
    case OS_ERR_CANCELLED: return "cancelled";
    case OS_ERR_ARCH: return "architecture not supported";
    case OS_ERR_PERMISSION: return "permission denied";
    case OS_ERR_DEPENDENCY: return "dependency error";
    case OS_ERR_STORAGE: return "storage error";
    case OS_ERR_BAD_FORMAT: return "invalid binary format";
    case OS_ERR_CHECKSUM: return "checksum mismatch";
    case OS_ERR_SIGNATURE: return "signature verification failed";
    case OS_ERR_UNRESOLVED_SYM: return "unresolved symbol";
    case OS_ERR_RELOCATION: return "invalid relocation";
    case OS_ERR_NATIVE: return "native library error";
    case OS_ERR_LUA: return "Lua error";
    case OS_ERR_UNSUPPORTED: return "not supported";
    case OS_ERR_LIMIT: return "resource limit exceeded";
    case OS_ERR_ALREADY_EXISTS: return "already exists";
    default: return "unknown error";
    }
}
