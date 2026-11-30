#ifndef _WIN32
#define _DEFAULT_SOURCE
#endif

#include "os_pal_sdl.h"
#include "os_ed25519.h"
#include "os_native_log.h"
#include "onenb.h"
#include "os_store.h"

#include <SDL.h>
#include <curl/curl.h>
#include <monocypher-ed25519.h>

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#include <wchar.h>
#define OS_SEPARATOR '\\'
#else
#include <sys/mman.h>
#include <unistd.h>
#define OS_SEPARATOR '/'
#endif

#define OS_NATIVE_PATH_SIZE 1024

static char os_sdl_root[OS_NATIVE_PATH_SIZE] = "simroot";
static SDL_atomic_t os_sdl_offline;
static bool os_sdl_curl_ready;
static SDL_TLSID os_sdl_context_slot;
static SDL_SpinLock os_sdl_context_lock;
static SDL_SpinLock os_sdl_gpio_lock;
static struct {
    bool configured;
    int mode;
    int value;
} os_sdl_gpio[64];

static int os_sdl_gpio_config(int pin, int mode)
{
    if (pin < 0 || pin >= 64 ||
        (mode != ONE_GPIO_INPUT && mode != ONE_GPIO_OUTPUT &&
         mode != ONE_GPIO_INPUT_OUTPUT)) return OS_ERR_INVALID_ARG;
    SDL_AtomicLock(&os_sdl_gpio_lock);
    os_sdl_gpio[pin].configured = true;
    os_sdl_gpio[pin].mode = mode;
    SDL_AtomicUnlock(&os_sdl_gpio_lock);
    return OS_OK;
}

static int os_sdl_gpio_write(int pin, int value)
{
    int result = OS_OK;
    if (pin < 0 || pin >= 64 || (value != 0 && value != 1)) return OS_ERR_INVALID_ARG;
    SDL_AtomicLock(&os_sdl_gpio_lock);
    if (!os_sdl_gpio[pin].configured) result = OS_ERR_NOT_INITIALIZED;
    else if (os_sdl_gpio[pin].mode == ONE_GPIO_INPUT) result = OS_ERR_PERMISSION;
    else os_sdl_gpio[pin].value = value;
    SDL_AtomicUnlock(&os_sdl_gpio_lock);
    return result;
}

static int os_sdl_gpio_read(int pin)
{
    int result;
    if (pin < 0 || pin >= 64) return OS_ERR_INVALID_ARG;
    SDL_AtomicLock(&os_sdl_gpio_lock);
    result = os_sdl_gpio[pin].configured ? os_sdl_gpio[pin].value : OS_ERR_NOT_INITIALIZED;
    SDL_AtomicUnlock(&os_sdl_gpio_lock);
    return result;
}

static void *os_sdl_thread_context_get(void)
{
    SDL_TLSID slot;
    SDL_AtomicLock(&os_sdl_context_lock);
    slot = os_sdl_context_slot;
    SDL_AtomicUnlock(&os_sdl_context_lock);
    return slot != 0 ? SDL_TLSGet(slot) : NULL;
}

static int os_sdl_thread_context_set(void *context)
{
    SDL_TLSID slot;
    SDL_AtomicLock(&os_sdl_context_lock);
    if (os_sdl_context_slot == 0 && context != NULL)
        os_sdl_context_slot = SDL_TLSCreate();
    slot = os_sdl_context_slot;
    SDL_AtomicUnlock(&os_sdl_context_lock);
    if (slot == 0) return context == NULL ? OS_OK : OS_ERR_NO_MEMORY;
    return SDL_TLSSet(slot, context, NULL) == 0 ? OS_OK : OS_ERR_NO_MEMORY;
}

#ifdef _WIN32
static bool os_sdl_wide(const char *path, wchar_t wide[OS_NATIVE_PATH_SIZE])
{
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
                               wide, OS_NATIVE_PATH_SIZE) > 0;
}

static FILE *os_sdl_native_open(const char *path, const char *mode)
{
    wchar_t wide[OS_NATIVE_PATH_SIZE], wide_mode[8];
    if (!os_sdl_wide(path, wide) ||
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, mode, -1, wide_mode, 8) == 0) {
        errno = EINVAL;
        return NULL;
    }
    return _wfopen(wide, wide_mode);
}

static int os_sdl_native_status(const char *path, bool *is_dir)
{
    wchar_t wide[OS_NATIVE_PATH_SIZE];
    DWORD attributes;
    if (!os_sdl_wide(path, wide)) return -1;
    attributes = GetFileAttributesW(wide);
    if (attributes == INVALID_FILE_ATTRIBUTES) return -1;
    *is_dir = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return 0;
}

static int os_sdl_native_mkdir_one(const char *path)
{
    wchar_t wide[OS_NATIVE_PATH_SIZE];
    if (!os_sdl_wide(path, wide)) { errno = EINVAL; return -1; }
    return _wmkdir(wide);
}

static int os_sdl_native_delete(const char *path, bool is_dir)
{
    wchar_t wide[OS_NATIVE_PATH_SIZE];
    if (!os_sdl_wide(path, wide)) return -1;
    return is_dir ? _wrmdir(wide) : _wremove(wide);
}
#else
static FILE *os_sdl_native_open(const char *path, const char *mode) { return fopen(path, mode); }
static int os_sdl_native_status(const char *path, bool *is_dir)
{
    struct stat status;
    if (stat(path, &status) != 0) return -1;
    *is_dir = S_ISDIR(status.st_mode);
    return 0;
}
static int os_sdl_native_mkdir_one(const char *path) { return mkdir(path, 0775); }
static int os_sdl_native_delete(const char *path, bool is_dir)
{
    return is_dir ? rmdir(path) : remove(path);
}
#endif

static int os_sdl_native_mkdir(const char *path)
{
    char copy[OS_NATIVE_PATH_SIZE];
    size_t i, length = strlen(path);
    bool is_dir;
    if (length == 0 || length >= sizeof(copy)) return OS_ERR_LIMIT;
    memcpy(copy, path, length + 1);
    for (i = 1; i <= length; i++) {
        if (copy[i] == OS_SEPARATOR || copy[i] == '\0') {
            char save = copy[i];
            copy[i] = '\0';
#ifdef _WIN32
            if (!(i == 2 && copy[1] == ':'))
#endif
            {
                if (os_sdl_native_mkdir_one(copy) != 0 && errno != EEXIST) return OS_ERR_STORAGE;
                if (os_sdl_native_status(copy, &is_dir) != 0 || !is_dir) return OS_ERR_STORAGE;
            }
            copy[i] = save;
        }
    }
    return OS_OK;
}

static bool os_sdl_is_link(const char *path)
{
#ifdef _WIN32
    wchar_t wide[OS_NATIVE_PATH_SIZE];
    DWORD attributes;
    if (!os_sdl_wide(path, wide)) return true;
    attributes = GetFileAttributesW(wide);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    struct stat status;
    return lstat(path, &status) == 0 && S_ISLNK(status.st_mode);
#endif
}

static int os_sdl_resolve(const char *path, char output[OS_NATIVE_PATH_SIZE])
{
    size_t root_len = strlen(os_sdl_root), used = root_len;
    const char *part, *p;
    if (path == NULL || path[0] != '/' || path[1] == '\0' ||
        root_len + strlen(path) >= OS_NATIVE_PATH_SIZE) return OS_ERR_INVALID_ARG;
    memcpy(output, os_sdl_root, root_len);
    output[used] = '\0';
    part = path + 1;
    for (p = part;; p++) {
        if (*p == '\\' || *p == ':' || *p == '%' ||
            (*p != '\0' && (unsigned char)*p < 0x20)) return OS_ERR_INVALID_ARG;
        if (*p == '/' || *p == '\0') {
            size_t len = (size_t)(p - part);
            if (len == 0 || (len == 1 && part[0] == '.') ||
                (len == 2 && part[0] == '.' && part[1] == '.')) return OS_ERR_INVALID_ARG;
            output[used++] = OS_SEPARATOR;
            memcpy(output + used, part, len);
            used += len;
            output[used] = '\0';
            if (os_sdl_is_link(output)) return OS_ERR_PERMISSION;
            if (*p == '\0') return OS_OK;
            part = p + 1;
        }
    }
}

int os_pal_sdl_configure(const char *root, bool offline)
{
    size_t len;
    if (root == NULL || (len = strlen(root)) == 0 || len >= sizeof(os_sdl_root) - 1)
        return OS_ERR_INVALID_ARG;
    memcpy(os_sdl_root, root, len + 1);
    while (len > 1 && (os_sdl_root[len - 1] == '/' || os_sdl_root[len - 1] == '\\'))
        os_sdl_root[--len] = '\0';
    if (os_sdl_native_mkdir(os_sdl_root) != OS_OK) return OS_ERR_STORAGE;
    if (!os_sdl_curl_ready) {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return OS_ERR_NETWORK;
        os_sdl_curl_ready = true;
    }
    SDL_AtomicSet(&os_sdl_offline, offline ? 1 : 0);
    return OS_OK;
}

void os_pal_sdl_set_offline(bool offline)
{
    SDL_AtomicSet(&os_sdl_offline, offline ? 1 : 0);
}

void os_pal_sdl_shutdown(void)
{
    if (os_sdl_curl_ready) {
        curl_global_cleanup();
        os_sdl_curl_ready = false;
    }
}

typedef struct {
    CURL *curl;
    http_resp_cb callback;
    void *user;
} os_sdl_http_t;

static size_t os_sdl_http_write(char *data, size_t size, size_t nmemb, void *user)
{
    os_sdl_http_t *request = (os_sdl_http_t *)user;
    curl_off_t total = -1;
    size_t len;
    if (size != 0 && nmemb > SIZE_MAX / size) return 0;
    len = size * nmemb;
    if (curl_easy_getinfo(request->curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &total) != CURLE_OK)
        total = -1;
    if (request->callback((const uint8_t *)data, len, total < 0 ? 0 : (size_t)total,
                          request->user) != OS_OK) return 0;
    return len;
}

static int os_sdl_http_get(const char *url, http_resp_cb cb, void *user)
{
    os_sdl_http_t request;
    CURLcode result;
    long status = 0;
    if (url == NULL || cb == NULL) return OS_ERR_INVALID_ARG;
    if (!os_sdl_curl_ready || SDL_AtomicGet(&os_sdl_offline)) return OS_ERR_NETWORK;
    request.curl = curl_easy_init();
    if (request.curl == NULL) return OS_ERR_NO_MEMORY;
    request.callback = cb;
    request.user = user;
    curl_easy_setopt(request.curl, CURLOPT_URL, url);
    curl_easy_setopt(request.curl, CURLOPT_WRITEFUNCTION, os_sdl_http_write);
    curl_easy_setopt(request.curl, CURLOPT_WRITEDATA, &request);
    curl_easy_setopt(request.curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(request.curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(request.curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(request.curl, CURLOPT_REDIR_PROTOCOLS_STR,
                     !strncmp(url, "https://", 8) ? "https" : "http,https");
    curl_easy_setopt(request.curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(request.curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(request.curl, CURLOPT_NOSIGNAL, 1L);
    result = curl_easy_perform(request.curl);
    if (result == CURLE_OK)
        result = curl_easy_getinfo(request.curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(request.curl);
    return result == CURLE_OK && status >= 200 && status < 300 ? OS_OK : OS_ERR_NETWORK;
}

static int os_sdl_write_mode(const char *path, const uint8_t *data, size_t len,
                             const char *mode)
{
    char native[OS_NATIVE_PATH_SIZE];
    FILE *file;
    bool ok;
    int result = os_sdl_resolve(path, native);
    if (result != OS_OK || (data == NULL && len != 0)) return OS_ERR_INVALID_ARG;
    file = os_sdl_native_open(native, mode);
    if (file == NULL) return OS_ERR_STORAGE;
    ok = len == 0 || fwrite(data, 1, len, file) == len;
    if (fclose(file) != 0) ok = false;
    return ok ? OS_OK : OS_ERR_STORAGE;
}

static int os_sdl_write(const char *path, const uint8_t *data, size_t len)
{
    return os_sdl_write_mode(path, data, len, "wb");
}

static int os_sdl_append(const char *path, const uint8_t *data, size_t len)
{
    return os_sdl_write_mode(path, data, len, "ab");
}

static int os_sdl_read(const char *path, uint8_t **data, size_t *len)
{
    char native[OS_NATIVE_PATH_SIZE];
    FILE *file;
    long length;
    uint8_t *buffer;
    bool ok;
    if (data == NULL || len == NULL || os_sdl_resolve(path, native) != OS_OK)
        return OS_ERR_INVALID_ARG;
    *data = NULL;
    *len = 0;
    file = os_sdl_native_open(native, "rb");
    if (file == NULL) return errno == ENOENT ? OS_ERR_NOT_FOUND : OS_ERR_IO;
    if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return OS_ERR_IO;
    }
    buffer = (uint8_t *)malloc(length > 0 ? (size_t)length : 1);
    if (buffer == NULL) {
        fclose(file);
        return OS_ERR_NO_MEMORY;
    }
    ok = fread(buffer, 1, (size_t)length, file) == (size_t)length;
    if (fclose(file) != 0) ok = false;
    if (!ok) {
        free(buffer);
        return OS_ERR_IO;
    }
    *data = buffer;
    *len = (size_t)length;
    return OS_OK;
}

static bool os_sdl_exists(const char *path)
{
    char native[OS_NATIVE_PATH_SIZE];
    bool is_dir;
    return os_sdl_resolve(path, native) == OS_OK && os_sdl_native_status(native, &is_dir) == 0;
}

static int os_sdl_delete(const char *path)
{
    char native[OS_NATIVE_PATH_SIZE];
    bool is_dir;
    if (os_sdl_resolve(path, native) != OS_OK) return OS_ERR_INVALID_ARG;
    if (os_sdl_native_status(native, &is_dir) != 0) return OS_ERR_NOT_FOUND;
    return os_sdl_native_delete(native, is_dir) == 0 ? OS_OK : OS_ERR_STORAGE;
}

static int os_sdl_mkdir(const char *path)
{
    char native[OS_NATIVE_PATH_SIZE];
    int result = os_sdl_resolve(path, native);
    return result == OS_OK ? os_sdl_native_mkdir(native) : result;
}

static int os_sdl_list(const char *path, os_fs_entry_cb cb, void *user)
{
#ifdef _WIN32
    char native[OS_NATIVE_PATH_SIZE], name[OS_NATIVE_PATH_SIZE];
    wchar_t search[OS_NATIVE_PATH_SIZE];
    WIN32_FIND_DATAW entry;
    HANDLE dir;
    size_t length;
    DWORD error;
    int result = OS_OK;
    bool is_dir;
    if (cb == NULL || os_sdl_resolve(path, native) != OS_OK ||
        !os_sdl_wide(native, search)) return OS_ERR_INVALID_ARG;
    if (os_sdl_native_status(native, &is_dir) != 0 || !is_dir) return OS_ERR_IO;
    length = wcslen(search);
    if (length + 3 > OS_NATIVE_PATH_SIZE) return OS_ERR_LIMIT;
    search[length++] = L'\\'; search[length++] = L'*'; search[length] = L'\0';
    dir = FindFirstFileW(search, &entry);
    if (dir == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? OS_OK : OS_ERR_IO;
    do {
        if (!wcscmp(entry.cFileName, L".") || !wcscmp(entry.cFileName, L"..")) continue;
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, entry.cFileName, -1,
                                name, sizeof(name), NULL, NULL) == 0) {
            result = OS_ERR_IO;
            break;
        }
        result = cb(name, (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, user);
        if (result != OS_OK) break;
    } while (FindNextFileW(dir, &entry));
    error = GetLastError();
    if (result == OS_OK && error != ERROR_NO_MORE_FILES) result = OS_ERR_IO;
    if (!FindClose(dir) && result == OS_OK) result = OS_ERR_IO;
    return result;
#else
    char native[OS_NATIVE_PATH_SIZE], item[OS_NATIVE_PATH_SIZE];
    DIR *dir;
    struct dirent *entry;
    int result = OS_OK;
    if (cb == NULL || os_sdl_resolve(path, native) != OS_OK) return OS_ERR_INVALID_ARG;
    dir = opendir(native);
    if (dir == NULL) return OS_ERR_IO;
    while ((entry = readdir(dir)) != NULL) {
        struct stat status;
        int written;
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        written = snprintf(item, sizeof(item), "%s%c%s", native, OS_SEPARATOR, entry->d_name);
        if (written < 0 || (size_t)written >= sizeof(item) || os_sdl_is_link(item) ||
            stat(item, &status) != 0) {
            result = OS_ERR_IO;
            break;
        }
        result = cb(entry->d_name, S_ISDIR(status.st_mode), user);
        if (result != OS_OK) break;
    }
    if (closedir(dir) != 0 && result == OS_OK) result = OS_ERR_IO;
    return result;
#endif
}

static int os_sdl_rename(const char *from, const char *to)
{
    char old_path[OS_NATIVE_PATH_SIZE], new_path[OS_NATIVE_PATH_SIZE];
    if (os_sdl_resolve(from, old_path) != OS_OK ||
        os_sdl_resolve(to, new_path) != OS_OK) return OS_ERR_INVALID_ARG;
#ifdef _WIN32
    wchar_t old_wide[OS_NATIVE_PATH_SIZE], new_wide[OS_NATIVE_PATH_SIZE];
    if (!os_sdl_wide(old_path, old_wide) || !os_sdl_wide(new_path, new_wide))
        return OS_ERR_INVALID_ARG;
    return MoveFileExW(old_wide, new_wide, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
               ? OS_OK : OS_ERR_STORAGE;
#else
    return rename(old_path, new_path) == 0 ? OS_OK : OS_ERR_STORAGE;
#endif
}

static int os_sdl_open_read(const char *path, void **handle)
{
    char native[OS_NATIVE_PATH_SIZE];
    FILE *file;
    if (handle == NULL || os_sdl_resolve(path, native) != OS_OK) return OS_ERR_INVALID_ARG;
    file = os_sdl_native_open(native, "rb");
    if (file == NULL) return errno == ENOENT ? OS_ERR_NOT_FOUND : OS_ERR_IO;
    *handle = file;
    return OS_OK;
}

static int os_sdl_read_chunk(void *handle, uint8_t *data, size_t capacity, size_t *len)
{
    FILE *file = (FILE *)handle;
    if (file == NULL || data == NULL || len == NULL) return OS_ERR_INVALID_ARG;
    *len = fread(data, 1, capacity, file);
    return ferror(file) ? OS_ERR_IO : OS_OK;
}

static int os_sdl_close_read(void *handle)
{
    return handle != NULL && fclose((FILE *)handle) == 0 ? OS_OK : OS_ERR_IO;
}

static size_t os_sdl_mem_available(void)
{
#ifdef _WIN32
    MEMORYSTATUSEX memory;
    memset(&memory, 0, sizeof(memory));
    memory.dwLength = sizeof(memory);
    if (!GlobalMemoryStatusEx(&memory)) return 0;
    return memory.ullAvailPhys > SIZE_MAX ? SIZE_MAX : (size_t)memory.ullAvailPhys;
#else
    long pages = sysconf(_SC_AVPHYS_PAGES), page_size = sysconf(_SC_PAGESIZE);
    if (pages <= 0 || page_size <= 0) return 0;
    if ((size_t)pages > SIZE_MAX / (size_t)page_size) return SIZE_MAX;
    return (size_t)pages * (size_t)page_size;
#endif
}

static void *os_sdl_alloc_exec(size_t size)
{
#ifdef _WIN32
    return VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
    size_t *base;
    if (size > SIZE_MAX - 2 * sizeof(size_t)) return NULL;
    base = mmap(NULL, size + 2 * sizeof(size_t), PROT_READ | PROT_WRITE | PROT_EXEC,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) return NULL;
    base[0] = size + 2 * sizeof(size_t);
    return base + 2;
#endif
}

static void *os_sdl_alloc_exec_near(size_t size, const void *anchor, size_t max_distance)
{
    uintptr_t center = (uintptr_t)anchor;
    if (size == 0 || anchor == NULL) return NULL;
#ifdef _WIN32
    SYSTEM_INFO system;
    uintptr_t low, high, cursor;
    size_t granularity;
    GetSystemInfo(&system);
    granularity = system.dwAllocationGranularity;
    if (granularity == 0) return NULL;
    low = center > max_distance ? center - max_distance : 0;
    high = max_distance > UINTPTR_MAX - center ? UINTPTR_MAX : center + max_distance;
    cursor = low;
    while (cursor <= high) {
        MEMORY_BASIC_INFORMATION region;
        uintptr_t start, end, candidate, padding;
        void *allocated;
        if (VirtualQuery((const void *)cursor, &region, sizeof(region)) == 0) break;
        start = (uintptr_t)region.BaseAddress;
        end = region.RegionSize > UINTPTR_MAX - start ? UINTPTR_MAX : start + region.RegionSize;
        if (region.State == MEM_FREE && end > cursor) {
            candidate = start > cursor ? start : cursor;
            padding = (granularity - candidate % granularity) % granularity;
            if (padding <= UINTPTR_MAX - candidate) {
                candidate += padding;
                if (candidate <= high && candidate < end && size <= end - candidate) {
                    allocated = VirtualAlloc((void *)candidate, size, MEM_COMMIT | MEM_RESERVE,
                                             PAGE_EXECUTE_READWRITE);
                    if (allocated != NULL) return allocated;
                }
            }
        }
        if (end <= cursor || end == UINTPTR_MAX) break;
        cursor = end;
    }
#else
    const size_t step = 16u * 1024u * 1024u;
    long page = sysconf(_SC_PAGESIZE);
    size_t distance = 0;
    if (page <= 0 || size > SIZE_MAX - 2 * sizeof(size_t)) return NULL;
    for (;;) {
        unsigned direction;
        for (direction = 0; direction < (distance == 0 ? 1u : 2u); direction++) {
            uintptr_t hint, actual, delta;
            size_t *base;
            if (direction == 0) {
                if (distance > center) continue;
                hint = center - distance;
            } else {
                if (distance > UINTPTR_MAX - center) continue;
                hint = center + distance;
            }
            hint -= hint % (uintptr_t)page;
            base = mmap((void *)hint, size + 2 * sizeof(size_t),
                        PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (base == MAP_FAILED) continue;
            actual = (uintptr_t)(base + 2);
            delta = actual >= center ? actual - center : center - actual;
            if (delta <= max_distance) {
                base[0] = size + 2 * sizeof(size_t);
                return base + 2;
            }
            munmap(base, size + 2 * sizeof(size_t));
        }
        if (max_distance - distance < step) break;
        distance += step;
    }
#endif
    return NULL;
}

static void os_sdl_free_exec(void *ptr)
{
    if (ptr == NULL) return;
#ifdef _WIN32
    VirtualFree(ptr, 0, MEM_RELEASE);
#else
    {
        size_t *base = (size_t *)ptr - 2;
        munmap(base, base[0]);
    }
#endif
}

static int os_sdl_write_exec(void *dest, size_t capacity,
                             const uint8_t *source, size_t len)
{
    size_t padded;
    if (dest == NULL || (source == NULL && len != 0) ||
        ((uintptr_t)dest & 3u) != 0 || (capacity & 3u) != 0 ||
        len > capacity) return OS_ERR_INVALID_ARG;
    padded = (len + 3u) & ~(size_t)3u;
    if (len != 0) memcpy(dest, source, len);
    if (padded > len) memset((uint8_t *)dest + len, 0, padded - len);
#ifdef _WIN32
    if (!FlushInstructionCache(GetCurrentProcess(), dest, padded)) return OS_ERR_IO;
#else
    __builtin___clear_cache((char *)dest, (char *)dest + padded);
#endif
    return OS_OK;
}

typedef struct {
    void (*fn)(void *);
    void *arg;
} os_sdl_task_t;

static int os_sdl_task_entry(void *arg)
{
    os_sdl_task_t *task = (os_sdl_task_t *)arg;
    void (*fn)(void *) = task->fn;
    void *user = task->arg;
    free(task);
    fn(user);
    return 0;
}

static int os_sdl_task_create(void (*fn)(void *), const char *name,
                              uint32_t stack, int prio, void *arg)
{
    os_sdl_task_t *task;
    SDL_Thread *thread;
    (void)stack;
    (void)prio;
    if (fn == NULL || name == NULL) return OS_ERR_INVALID_ARG;
    task = (os_sdl_task_t *)malloc(sizeof(*task));
    if (task == NULL) return OS_ERR_NO_MEMORY;
    task->fn = fn;
    task->arg = arg;
    thread = SDL_CreateThread(os_sdl_task_entry, name, task);
    if (thread == NULL) {
        free(task);
        return OS_ERR_NO_MEMORY;
    }
    SDL_DetachThread(thread);
    return OS_OK;
}

typedef struct os_sdl_tracked_task {
    struct os_sdl_tracked_task *next;
    SDL_Thread *thread;
    SDL_threadID thread_id;
    SDL_mutex *mutex;
    SDL_cond *finished;
    SDL_atomic_t stop_requested;
    void (*fn)(void *);
    void *arg;
    bool done;
} os_sdl_tracked_task_t;

static os_sdl_tracked_task_t *os_sdl_tracked_tasks;
static SDL_SpinLock os_sdl_tracked_lock;

static void os_sdl_tracked_remove(os_sdl_tracked_task_t *task)
{
    os_sdl_tracked_task_t **link;
    SDL_AtomicLock(&os_sdl_tracked_lock);
    for (link = &os_sdl_tracked_tasks; *link != NULL; link = &(*link)->next) {
        if (*link == task) {
            *link = task->next;
            break;
        }
    }
    SDL_AtomicUnlock(&os_sdl_tracked_lock);
}

static int os_sdl_tracked_entry(void *arg)
{
    os_sdl_tracked_task_t *task = (os_sdl_tracked_task_t *)arg;
    SDL_AtomicLock(&os_sdl_tracked_lock);
    task->thread_id = SDL_ThreadID();
    SDL_AtomicUnlock(&os_sdl_tracked_lock);
    task->fn(task->arg);
    SDL_AtomicLock(&os_sdl_tracked_lock);
    task->thread_id = 0;
    SDL_AtomicUnlock(&os_sdl_tracked_lock);
    SDL_LockMutex(task->mutex);
    task->done = true;
    SDL_CondBroadcast(task->finished);
    SDL_UnlockMutex(task->mutex);
    return 0;
}

static int os_sdl_task_create_tracked(void (*fn)(void *), const char *name,
                                      uint32_t stack, int prio, void *arg, void **out)
{
    os_sdl_tracked_task_t *task;
    if (out != NULL) *out = NULL;
    if (fn == NULL || name == NULL || out == NULL || stack == 0 || prio < 0)
        return OS_ERR_INVALID_ARG;
    task = (os_sdl_tracked_task_t *)calloc(1, sizeof(*task));
    if (task == NULL) return OS_ERR_NO_MEMORY;
    task->mutex = SDL_CreateMutex();
    task->finished = SDL_CreateCond();
    if (task->mutex == NULL || task->finished == NULL) {
        if (task->finished != NULL) SDL_DestroyCond(task->finished);
        if (task->mutex != NULL) SDL_DestroyMutex(task->mutex);
        free(task);
        return OS_ERR_NO_MEMORY;
    }
    task->fn = fn;
    task->arg = arg;
    SDL_AtomicLock(&os_sdl_tracked_lock);
    task->next = os_sdl_tracked_tasks;
    os_sdl_tracked_tasks = task;
    SDL_AtomicUnlock(&os_sdl_tracked_lock);
    task->thread = SDL_CreateThreadWithStackSize(os_sdl_tracked_entry, name, stack, task);
    if (task->thread == NULL) {
        os_sdl_tracked_remove(task);
        SDL_DestroyCond(task->finished);
        SDL_DestroyMutex(task->mutex);
        free(task);
        return OS_ERR_NO_MEMORY;
    }
    *out = task;
    return OS_OK;
}

static int os_sdl_task_request_stop(void *handle)
{
    os_sdl_tracked_task_t *task = (os_sdl_tracked_task_t *)handle;
    if (task == NULL) return OS_ERR_INVALID_ARG;
    SDL_AtomicSet(&task->stop_requested, 1);
    return OS_OK;
}

static bool os_sdl_task_stop_requested(void)
{
    os_sdl_tracked_task_t *task;
    SDL_threadID current = SDL_ThreadID();
    bool requested = false;
    SDL_AtomicLock(&os_sdl_tracked_lock);
    for (task = os_sdl_tracked_tasks; task != NULL; task = task->next) {
        if (task->thread_id == current) {
            requested = SDL_AtomicGet(&task->stop_requested) != 0;
            break;
        }
    }
    SDL_AtomicUnlock(&os_sdl_tracked_lock);
    return requested;
}

static int os_sdl_task_join(void *handle, uint32_t timeout_ms)
{
    os_sdl_tracked_task_t *task = (os_sdl_tracked_task_t *)handle;
    uint32_t start;
    SDL_threadID thread_id;
    int result = OS_OK;
    if (task == NULL) return OS_ERR_INVALID_ARG;
    SDL_AtomicLock(&os_sdl_tracked_lock);
    thread_id = task->thread_id;
    SDL_AtomicUnlock(&os_sdl_tracked_lock);
    if (thread_id != 0 && thread_id == SDL_ThreadID()) return OS_ERR_BUSY;
    if (SDL_LockMutex(task->mutex) != 0) return OS_ERR_IO;
    start = SDL_GetTicks();
    while (!task->done) {
        uint32_t elapsed = SDL_GetTicks() - start;
        int waited;
        if (elapsed >= timeout_ms) { result = OS_ERR_BUSY; break; }
        waited = SDL_CondWaitTimeout(task->finished, task->mutex, timeout_ms - elapsed);
        if (waited != 0 && waited != SDL_MUTEX_TIMEDOUT) { result = OS_ERR_IO; break; }
    }
    SDL_UnlockMutex(task->mutex);
    if (result != OS_OK) return result;
    SDL_WaitThread(task->thread, NULL);
    os_sdl_tracked_remove(task);
    SDL_DestroyCond(task->finished);
    SDL_DestroyMutex(task->mutex);
    free(task);
    return OS_OK;
}

static void os_sdl_log(int level, const char *tag, const char *format, ...)
{
    static const char *colors[] = { "\033[0m", "\033[36m", "\033[33m", "\033[31m" };
    va_list args;
    if (level < 0 || level > 3) level = 0;
    fprintf(stderr, "%s[%s] ", colors[level], tag);
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputs("\033[0m\n", stderr);
}

static void *os_sdl_mutex_create(void) { return SDL_CreateMutex(); }
static void os_sdl_mutex_lock(void *mutex) { SDL_LockMutex((SDL_mutex *)mutex); }
static void os_sdl_mutex_unlock(void *mutex) { SDL_UnlockMutex((SDL_mutex *)mutex); }
static void os_sdl_mutex_destroy(void *mutex) { SDL_DestroyMutex((SDL_mutex *)mutex); }

static int os_sdl_verify(const uint8_t public_key[32], const uint8_t *message,
                         size_t len, const uint8_t signature[64])
{
    return crypto_ed25519_check(signature, public_key, message, len);
}

static int os_sdl_adc_read(int *millivolts, bool *simulated)
{
    if (millivolts == NULL || simulated == NULL) return OS_ERR_INVALID_ARG;
    *millivolts = 1650;
    *simulated = true;
    return OS_OK;
}

static const os_pal_t os_sdl_pal = {
    .http_get = os_sdl_http_get,
    .fs_write = os_sdl_write,
    .fs_read = os_sdl_read,
    .fs_exists = os_sdl_exists,
    .fs_delete = os_sdl_delete,
    .mem_alloc = malloc,
    .mem_free = free,
    .task_create = os_sdl_task_create,
    .arch = "x86_64",
    .log = os_sdl_log,
    .fs_append = os_sdl_append,
    .fs_mkdir = os_sdl_mkdir,
    .fs_list = os_sdl_list,
    .fs_rename = os_sdl_rename,
    .fs_open_read = os_sdl_open_read,
    .fs_read_chunk = os_sdl_read_chunk,
    .fs_close_read = os_sdl_close_read,
    .mem_available = os_sdl_mem_available,
    .mem_alloc_exec = os_sdl_alloc_exec,
    .mem_free_exec = os_sdl_free_exec,
    .time_ms = SDL_GetTicks,
    .delay_ms = SDL_Delay,
    .mutex_create = os_sdl_mutex_create,
    .mutex_lock = os_sdl_mutex_lock,
    .mutex_unlock = os_sdl_mutex_unlock,
    .mutex_destroy = os_sdl_mutex_destroy,
    .ed25519_verify = os_sdl_verify,
    .ed25519_verify_stream = os_ed25519_verify_stream,
    .task_create_tracked = os_sdl_task_create_tracked,
    .task_request_stop = os_sdl_task_request_stop,
    .task_stop_requested = os_sdl_task_stop_requested,
    .task_join = os_sdl_task_join,
    .mem_write_exec = os_sdl_write_exec,
    .thread_context_get = os_sdl_thread_context_get,
    .thread_context_set = os_sdl_thread_context_set,
    .native_log = os_pal_native_log,
    .native_gpio_config = os_sdl_gpio_config,
    .native_gpio_write = os_sdl_gpio_write,
    .native_gpio_read = os_sdl_gpio_read,
    .mem_alloc_exec_near = os_sdl_alloc_exec_near,
    .adc_read_mv = os_sdl_adc_read
};

const os_pal_t *os_pal_default(void)
{
#if defined(__x86_64__) || defined(_M_X64)
    return &os_sdl_pal;
#else
    return NULL;
#endif
}
