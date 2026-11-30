#include "os_pal_esp32.h"
#include "os_ed25519.h"
#include "os_native_log.h"
#include "os_manifest.h"
#include "monocypher-ed25519.h"

#include "esp_crt_bundle.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_idf_version.h"
#include "esp_ipc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if !defined(CONFIG_FATFS_LFN_HEAP) && !defined(CONFIG_FATFS_LFN_STACK)
#error "OneStore requires FATFS long filename support"
#endif
#if !defined(CONFIG_FATFS_API_ENCODING_UTF_8)
#error "OneStore requires FATFS UTF-8 filenames"
#endif

#if defined(CONFIG_IDF_TARGET_ARCH_XTENSA)
#define OS_ESP_ARCH "xtensa"
#elif defined(CONFIG_IDF_TARGET_ARCH_RISCV)
#define OS_ESP_ARCH "riscv32"
#else
#error "Unsupported ESP-IDF architecture"
#endif

static wl_handle_t os_esp_wl = WL_INVALID_HANDLE;
static __thread void *os_esp_thread_context;
static int os_esp_adc_channel = -1;

/* ESP-IDF renamed this attenuation in 5.2 without changing its value. */
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
#define OS_ADC_ATTENUATION ADC_ATTEN_DB_12
#else
#define OS_ADC_ATTENUATION ADC_ATTEN_DB_11
#endif

static int os_esp_adc_result(esp_err_t error)
{
    int result = OS_ERR_IO;
    if (error == ESP_OK) return OS_OK;
    if (error == ESP_ERR_NO_MEM) result = OS_ERR_NO_MEMORY;
    else if (error == ESP_ERR_INVALID_ARG) result = OS_ERR_INVALID_ARG;
    else if (error == ESP_ERR_NOT_SUPPORTED) result = OS_ERR_UNSUPPORTED;
    else if (error == ESP_ERR_INVALID_STATE || error == ESP_ERR_TIMEOUT) result = OS_ERR_BUSY;
    ESP_LOGE("OneStore", "ADC failed: %s (%d)", esp_err_to_name(error), result);
    return result;
}

int os_pal_esp32_configure_adc(int gpio)
{
    adc_unit_t unit;
    adc_channel_t channel;
    esp_err_t result;
    if (gpio == -1) {
        os_esp_adc_channel = -1;
        return OS_OK;
    }
    result = adc_oneshot_io_to_channel(gpio, &unit, &channel);
    if (result != ESP_OK) return os_esp_adc_result(result);
    if (unit != ADC_UNIT_1) return os_esp_adc_result(ESP_ERR_NOT_SUPPORTED);
    os_esp_adc_channel = (int)channel;
    return OS_OK;
}

static int os_esp_adc_read(int *millivolts, bool *simulated)
{
    adc_oneshot_unit_handle_t unit = NULL;
    adc_cali_handle_t calibration = NULL;
    adc_oneshot_unit_init_cfg_t unit_config = { .unit_id = ADC_UNIT_1 };
    adc_oneshot_chan_cfg_t channel_config = {
        .atten = OS_ADC_ATTENUATION, .bitwidth = ADC_BITWIDTH_DEFAULT
    };
    esp_err_t result, cleanup;
    int raw, voltage, error, cleanup_error = OS_OK;
    if (millivolts == NULL || simulated == NULL) return OS_ERR_INVALID_ARG;
    if (os_esp_adc_channel < 0) return OS_ERR_NOT_INITIALIZED;
    result = adc_oneshot_new_unit(&unit_config, &unit);
    if (result != ESP_OK) return os_esp_adc_result(result);
    result = adc_oneshot_config_channel(unit, (adc_channel_t)os_esp_adc_channel, &channel_config);
    if (result == ESP_OK) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_curve_fitting_config_t config = {
            .unit_id = ADC_UNIT_1, .chan = (adc_channel_t)os_esp_adc_channel,
            .atten = OS_ADC_ATTENUATION, .bitwidth = ADC_BITWIDTH_DEFAULT
        };
        result = adc_cali_create_scheme_curve_fitting(&config, &calibration);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
        adc_cali_line_fitting_config_t config = {
            .unit_id = ADC_UNIT_1, .atten = OS_ADC_ATTENUATION,
            .bitwidth = ADC_BITWIDTH_DEFAULT, .default_vref = 0
        };
        result = adc_cali_create_scheme_line_fitting(&config, &calibration);
#else
        result = ESP_ERR_NOT_SUPPORTED;
#endif
    }
    if (result == ESP_OK)
        result = adc_oneshot_read(unit, (adc_channel_t)os_esp_adc_channel, &raw);
    if (result == ESP_OK) result = adc_cali_raw_to_voltage(calibration, raw, &voltage);
    error = os_esp_adc_result(result);
    if (calibration != NULL) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        cleanup = adc_cali_delete_scheme_curve_fitting(calibration);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
        cleanup = adc_cali_delete_scheme_line_fitting(calibration);
#else
        cleanup = ESP_ERR_NOT_SUPPORTED;
#endif
        cleanup_error = os_esp_adc_result(cleanup);
    }
    cleanup = adc_oneshot_del_unit(unit);
    if (cleanup != ESP_OK) cleanup_error = os_esp_adc_result(cleanup);
    if (error != OS_OK) return error;
    if (cleanup_error != OS_OK) return cleanup_error;
    *millivolts = voltage;
    *simulated = false;
    return OS_OK;
}

static void *os_esp_thread_context_get(void)
{
    return os_esp_thread_context;
}

static int os_esp_thread_context_set(void *context)
{
    os_esp_thread_context = context;
    return OS_OK;
}

int os_pal_esp32_mount(bool format_if_mount_failed)
{
    esp_vfs_fat_mount_config_t config = {
        .format_if_mount_failed = format_if_mount_failed,
        .max_files = 16,
        .allocation_unit_size = 4096
    };
    esp_err_t result;
    if (os_esp_wl != WL_INVALID_HANDLE) return OS_ERR_ALREADY_EXISTS;
    result = esp_vfs_fat_spiflash_mount_rw_wl("/store", "store", &config, &os_esp_wl);
    if (result != ESP_OK) {
        os_esp_wl = WL_INVALID_HANDLE;
        ESP_LOGE("OneStore", "Mount failed: %s", esp_err_to_name(result));
        return OS_ERR_STORAGE;
    }
    return OS_OK;
}

int os_pal_esp32_unmount(void)
{
    esp_err_t result;
    if (os_esp_wl == WL_INVALID_HANDLE) return OS_ERR_NOT_INITIALIZED;
    result = esp_vfs_fat_spiflash_unmount_rw_wl("/store", os_esp_wl);
    if (result != ESP_OK) {
        ESP_LOGE("OneStore", "Unmount failed: %s", esp_err_to_name(result));
        return OS_ERR_STORAGE;
    }
    os_esp_wl = WL_INVALID_HANDLE;
    return OS_OK;
}

static bool os_esp_path(const char *path)
{
    return os_esp_wl != WL_INVALID_HANDLE && path != NULL &&
           strlen(path) < OS_PATH_SIZE &&
           (!strcmp(path, "/store") ||
            (!strncmp(path, "/store/", 7) && os_manifest_valid_path(path + 7)));
}

static int os_esp_http(const char *url, http_resp_cb callback, void *user)
{
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 30000,
        .buffer_size = 4096,
        .disable_auto_redirect = true
    };
    esp_http_client_handle_t client;
    uint8_t *buffer;
    int64_t content_length;
    size_t total = 0;
    int status, count, result = OS_ERR_NETWORK;
    if (url == NULL || callback == NULL ||
        (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)))
        return OS_ERR_INVALID_ARG;
#if defined(CONFIG_MBEDTLS_CERTIFICATE_BUNDLE)
    config.crt_bundle_attach = esp_crt_bundle_attach;
#else
    if (!strncmp(url, "https://", 8)) {
        ESP_LOGE("OneStore", "HTTPS requires the ESP certificate bundle");
        return OS_ERR_UNSUPPORTED;
    }
#endif
    buffer = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_8BIT);
    if (buffer == NULL) return OS_ERR_NO_MEMORY;
    client = esp_http_client_init(&config);
    if (client == NULL) { result = OS_ERR_NO_MEMORY; goto cleanup_buffer; }
    if (esp_http_client_open(client, 0) != ESP_OK) goto cleanup_client;
    content_length = esp_http_client_fetch_headers(client);
    status = esp_http_client_get_status_code(client);
    if (content_length < 0 || status < 200 || status >= 300) goto cleanup_client;
    if ((uint64_t)content_length > SIZE_MAX) { result = OS_ERR_LIMIT; goto cleanup_client; }
    total = (size_t)content_length;
    result = OS_OK;
    while ((count = esp_http_client_read(client, (char *)buffer, 4096)) > 0) {
        result = callback(buffer, (size_t)count, total, user);
        if (result != OS_OK) break;
    }
    if (result == OS_OK && (count < 0 || !esp_http_client_is_complete_data_received(client)))
        result = OS_ERR_NETWORK;
cleanup_client:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
cleanup_buffer:
    heap_caps_free(buffer);
    return result;
}

static int os_esp_write_mode(const char *path, const uint8_t *data, size_t len,
                             const char *mode)
{
    FILE *file;
    size_t written;
    int closed;
    if (!os_esp_path(path) || (data == NULL && len != 0)) return OS_ERR_INVALID_ARG;
    file = fopen(path, mode);
    if (file == NULL) return OS_ERR_STORAGE;
    written = len != 0 ? fwrite(data, 1, len, file) : 0;
    closed = fclose(file);
    return written == len && closed == 0 ? OS_OK : OS_ERR_STORAGE;
}

static int os_esp_write(const char *path, const uint8_t *data, size_t len)
{
    return os_esp_write_mode(path, data, len, "wb");
}

static int os_esp_append(const char *path, const uint8_t *data, size_t len)
{
    return os_esp_write_mode(path, data, len, "ab");
}

static int os_esp_read(const char *path, uint8_t **data, size_t *len)
{
    FILE *file;
    long length;
    uint8_t *buffer;
    size_t count;
    int closed;
    if (!os_esp_path(path) || data == NULL || len == NULL) return OS_ERR_INVALID_ARG;
    file = fopen(path, "rb");
    if (file == NULL) return errno == ENOENT ? OS_ERR_NOT_FOUND : OS_ERR_IO;
    if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return OS_ERR_IO;
    }
    buffer = (uint8_t *)heap_caps_malloc(length != 0 ? (size_t)length : 1, MALLOC_CAP_8BIT);
    if (buffer == NULL) { fclose(file); return OS_ERR_NO_MEMORY; }
    count = fread(buffer, 1, (size_t)length, file);
    closed = fclose(file);
    if (count != (size_t)length || closed != 0) {
        heap_caps_free(buffer);
        return OS_ERR_IO;
    }
    *data = buffer;
    *len = count;
    return OS_OK;
}

static bool os_esp_exists(const char *path)
{
    struct stat status;
    return os_esp_path(path) && stat(path, &status) == 0;
}

static int os_esp_delete(const char *path)
{
    struct stat status;
    if (!os_esp_path(path) || !strcmp(path, "/store")) return OS_ERR_INVALID_ARG;
    if (stat(path, &status) != 0) return errno == ENOENT ? OS_ERR_NOT_FOUND : OS_ERR_IO;
    return (S_ISDIR(status.st_mode) ? rmdir(path) : unlink(path)) == 0
               ? OS_OK : OS_ERR_STORAGE;
}

static int os_esp_mkdir(const char *path)
{
    char copy[OS_PATH_SIZE];
    char *p;
    struct stat status;
    if (!os_esp_path(path)) return OS_ERR_INVALID_ARG;
    if (!strcmp(path, "/store")) return OS_OK;
    memcpy(copy, path, strlen(path) + 1);
    for (p = copy + 7;; p++) {
        if (*p == '/' || *p == '\0') {
            char save = *p;
            *p = '\0';
            if (mkdir(copy, 0777) != 0 && errno != EEXIST) return OS_ERR_STORAGE;
            if (stat(copy, &status) != 0 || !S_ISDIR(status.st_mode)) return OS_ERR_STORAGE;
            *p = save;
            if (save == '\0') break;
        }
    }
    return OS_OK;
}

static int os_esp_list(const char *path, os_fs_entry_cb callback, void *user)
{
    DIR *dir;
    struct dirent *entry;
    int result = OS_OK;
    if (!os_esp_path(path) || callback == NULL) return OS_ERR_INVALID_ARG;
    dir = opendir(path);
    if (dir == NULL) return errno == ENOENT ? OS_ERR_NOT_FOUND : OS_ERR_IO;
    errno = 0;
    while ((entry = readdir(dir)) != NULL) {
        char child[OS_PATH_SIZE];
        struct stat status;
        int length;
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        length = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (length < 0 || (size_t)length >= sizeof(child) || stat(child, &status) != 0) {
            result = OS_ERR_IO;
            break;
        }
        result = callback(entry->d_name, S_ISDIR(status.st_mode), user);
        if (result != OS_OK) break;
        errno = 0;
    }
    if (entry == NULL && errno != 0 && result == OS_OK) result = OS_ERR_IO;
    if (closedir(dir) != 0 && result == OS_OK) result = OS_ERR_IO;
    return result;
}

static int os_esp_rename(const char *from, const char *to)
{
    if (!os_esp_path(from) || !os_esp_path(to) ||
        !strcmp(from, "/store") || !strcmp(to, "/store")) return OS_ERR_INVALID_ARG;
    return rename(from, to) == 0 ? OS_OK : OS_ERR_STORAGE;
}

static int os_esp_open_read(const char *path, void **handle)
{
    FILE *file;
    if (!os_esp_path(path) || handle == NULL) return OS_ERR_INVALID_ARG;
    file = fopen(path, "rb");
    if (file == NULL) return errno == ENOENT ? OS_ERR_NOT_FOUND : OS_ERR_IO;
    *handle = file;
    return OS_OK;
}

static int os_esp_read_chunk(void *handle, uint8_t *data, size_t capacity, size_t *len)
{
    FILE *file = (FILE *)handle;
    if (file == NULL || data == NULL || len == NULL) return OS_ERR_INVALID_ARG;
    *len = fread(data, 1, capacity, file);
    return ferror(file) ? OS_ERR_IO : OS_OK;
}

static int os_esp_close_read(void *handle)
{
    return handle != NULL && fclose((FILE *)handle) == 0 ? OS_OK : OS_ERR_IO;
}

typedef struct {
    void (*function)(void *);
    void *argument;
} os_esp_task_t;

static void os_esp_task_entry(void *arg)
{
    os_esp_task_t *task = (os_esp_task_t *)arg;
    void (*function)(void *) = task->function;
    void *argument = task->argument;
    heap_caps_free(task);
    function(argument);
    vTaskDelete(NULL);
}

static int os_esp_task_create(void (*fn)(void *), const char *name,
                               uint32_t stack, int priority, void *arg)
{
    os_esp_task_t *task;
    if (fn == NULL || name == NULL || priority < 0) return OS_ERR_INVALID_ARG;
    task = (os_esp_task_t *)heap_caps_malloc(sizeof(*task), MALLOC_CAP_8BIT);
    if (task == NULL) return OS_ERR_NO_MEMORY;
    task->function = fn;
    task->argument = arg;
    if (xTaskCreate(os_esp_task_entry, name, stack, task, (UBaseType_t)priority, NULL) != pdPASS) {
        heap_caps_free(task);
        return OS_ERR_NO_MEMORY;
    }
    return OS_OK;
}

typedef struct os_esp_tracked_task {
    struct os_esp_tracked_task *next;
    TaskHandle_t thread;
    void (*fn)(void *);
    void *arg;
    bool stop_requested;
    bool done;
} os_esp_tracked_task_t;

static os_esp_tracked_task_t *os_esp_tracked_tasks;
static portMUX_TYPE os_esp_tracked_lock = portMUX_INITIALIZER_UNLOCKED;

static void os_esp_tracked_remove(os_esp_tracked_task_t *task)
{
    os_esp_tracked_task_t **link;
    portENTER_CRITICAL(&os_esp_tracked_lock);
    for (link = &os_esp_tracked_tasks; *link != NULL; link = &(*link)->next) {
        if (*link == task) {
            *link = task->next;
            break;
        }
    }
    portEXIT_CRITICAL(&os_esp_tracked_lock);
}

static void os_esp_tracked_entry(void *arg)
{
    os_esp_tracked_task_t *task = (os_esp_tracked_task_t *)arg;
    portENTER_CRITICAL(&os_esp_tracked_lock);
    task->thread = xTaskGetCurrentTaskHandle();
    portEXIT_CRITICAL(&os_esp_tracked_lock);
    task->fn(task->arg);
    portENTER_CRITICAL(&os_esp_tracked_lock);
    task->thread = NULL;
    task->done = true;
    portEXIT_CRITICAL(&os_esp_tracked_lock);
    vTaskDelete(NULL);
}

static int os_esp_task_create_tracked(void (*fn)(void *), const char *name,
                                      uint32_t stack, int priority, void *arg, void **out)
{
    os_esp_tracked_task_t *task;
    if (out != NULL) *out = NULL;
    if (fn == NULL || name == NULL || out == NULL || priority < 0 ||
        priority >= configMAX_PRIORITIES || stack == 0)
        return OS_ERR_INVALID_ARG;
    task = (os_esp_tracked_task_t *)heap_caps_calloc(1, sizeof(*task), MALLOC_CAP_8BIT);
    if (task == NULL) return OS_ERR_NO_MEMORY;
    task->fn = fn;
    task->arg = arg;
    portENTER_CRITICAL(&os_esp_tracked_lock);
    task->next = os_esp_tracked_tasks;
    os_esp_tracked_tasks = task;
    portEXIT_CRITICAL(&os_esp_tracked_lock);
    if (xTaskCreate(os_esp_tracked_entry, name, stack, task,
                    (UBaseType_t)priority, NULL) != pdPASS) {
        os_esp_tracked_remove(task);
        heap_caps_free(task);
        return OS_ERR_NO_MEMORY;
    }
    *out = task;
    return OS_OK;
}

static int os_esp_task_request_stop(void *handle)
{
    os_esp_tracked_task_t *task = (os_esp_tracked_task_t *)handle;
    if (task == NULL) return OS_ERR_INVALID_ARG;
    portENTER_CRITICAL(&os_esp_tracked_lock);
    task->stop_requested = true;
    portEXIT_CRITICAL(&os_esp_tracked_lock);
    return OS_OK;
}

static bool os_esp_task_stop_requested(void)
{
    os_esp_tracked_task_t *task;
    TaskHandle_t current = xTaskGetCurrentTaskHandle();
    bool requested = false;
    portENTER_CRITICAL(&os_esp_tracked_lock);
    for (task = os_esp_tracked_tasks; task != NULL; task = task->next) {
        if (task->thread == current) {
            requested = task->stop_requested;
            break;
        }
    }
    portEXIT_CRITICAL(&os_esp_tracked_lock);
    return requested;
}

static int os_esp_task_join(void *handle, uint32_t timeout_ms)
{
    os_esp_tracked_task_t *task = (os_esp_tracked_task_t *)handle;
    TickType_t start;
    TaskHandle_t thread;
    bool done;
    uint64_t ticks;
    if (task == NULL) return OS_ERR_INVALID_ARG;
    ticks = ((uint64_t)timeout_ms * configTICK_RATE_HZ + 999u) / 1000u;
    if (ticks >= portMAX_DELAY) ticks = portMAX_DELAY - 1u;
    start = xTaskGetTickCount();
    for (;;) {
        portENTER_CRITICAL(&os_esp_tracked_lock);
        thread = task->thread;
        done = task->done;
        portEXIT_CRITICAL(&os_esp_tracked_lock);
        if (thread == xTaskGetCurrentTaskHandle()) return OS_ERR_BUSY;
        if (done) break;
        if ((TickType_t)(xTaskGetTickCount() - start) >= (TickType_t)ticks)
            return OS_ERR_BUSY;
        vTaskDelay(1);
    }
    os_esp_tracked_remove(task);
    heap_caps_free(task);
    return OS_OK;
}

static void *os_esp_alloc(size_t size) { return heap_caps_malloc(size, MALLOC_CAP_8BIT); }
static void os_esp_free(void *ptr) { heap_caps_free(ptr); }
static size_t os_esp_available(void) { return heap_caps_get_free_size(MALLOC_CAP_8BIT); }
static void *os_esp_exec(size_t size)
{
#ifdef MALLOC_CAP_EXEC
    return heap_caps_malloc(size, MALLOC_CAP_EXEC);
#else
    (void)size;
    ESP_LOGE("OneStore", "Executable heap unavailable (OS_ERR_UNSUPPORTED)");
    return NULL;
#endif
}

static void os_esp_sync_instructions(void *arg)
{
    (void)arg;
#if defined(CONFIG_IDF_TARGET_ARCH_XTENSA)
    __asm__ __volatile__("isync" ::: "memory");
#elif defined(CONFIG_IDF_TARGET_ARCH_RISCV)
    __asm__ __volatile__("fence.i" ::: "memory");
#endif
}

static int os_esp_write_exec(void *dest, size_t capacity,
                             const uint8_t *source, size_t len)
{
    volatile uint32_t *words = (volatile uint32_t *)dest;
    size_t offset;
    if (dest == NULL || (source == NULL && len != 0) ||
        ((uintptr_t)dest & 3u) != 0 || (capacity & 3u) != 0 ||
        len > capacity) return OS_ERR_INVALID_ARG;
    for (offset = 0; offset < len; offset += 4) {
        uint32_t value = 0;
        size_t byte;
        for (byte = 0; byte < 4 && byte < len - offset; byte++)
            value |= (uint32_t)source[offset + byte] << (byte * 8);
        words[offset / 4] = value;
    }
#if defined(CONFIG_IDF_TARGET_ARCH_XTENSA)
    __asm__ __volatile__("memw" ::: "memory");
#elif defined(CONFIG_IDF_TARGET_ARCH_RISCV)
    __asm__ __volatile__("fence rw, rw" ::: "memory");
#endif
#if defined(CONFIG_FREERTOS_UNICORE) && CONFIG_FREERTOS_UNICORE
    os_esp_sync_instructions(NULL);
#elif ESP_IDF_VERSION_MAJOR < 6 || (defined(CONFIG_ESP_IPC_ENABLE) && CONFIG_ESP_IPC_ENABLE)
    {
        uint32_t core;
        for (core = 0; core < 2; core++) {
            esp_err_t error = esp_ipc_call_blocking(core, os_esp_sync_instructions, NULL);
            if (error != ESP_OK) {
                ESP_LOGE("OneStore", "Instruction sync failed: %s (%d)",
                         esp_err_to_name(error), OS_ERR_IO);
                return OS_ERR_IO;
            }
        }
    }
#else
    ESP_LOGE("OneStore", "Cross-core instruction sync unavailable (%d)", OS_ERR_UNSUPPORTED);
    return OS_ERR_UNSUPPORTED;
#endif
    return OS_OK;
}

static uint32_t os_esp_time(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static void os_esp_delay(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1); }
static void *os_esp_mutex_create(void) { return xSemaphoreCreateMutex(); }
static void os_esp_mutex_lock(void *mutex) { xSemaphoreTake((SemaphoreHandle_t)mutex, portMAX_DELAY); }
static void os_esp_mutex_unlock(void *mutex) { xSemaphoreGive((SemaphoreHandle_t)mutex); }
static void os_esp_mutex_destroy(void *mutex) { vSemaphoreDelete((SemaphoreHandle_t)mutex); }

static int os_esp_verify(const uint8_t key[32], const uint8_t *message,
                          size_t len, const uint8_t signature[64])
{
    return crypto_ed25519_check(signature, key, message, len);
}

static void os_esp_log(int level, const char *tag, const char *format, ...)
{
    va_list args;
    esp_log_level_t severity = level >= 3 ? ESP_LOG_ERROR :
                               level == 2 ? ESP_LOG_WARN : ESP_LOG_INFO;
    va_start(args, format);
    esp_log_writev(severity, tag, format, args);
    va_end(args);
    esp_log_write(severity, tag, "\n");
}

static int os_esp_home_button(int gpio)
{
    (void)gpio;
    return OS_ERR_UNSUPPORTED;
}

static const os_pal_t os_esp_pal = {
    .http_get = os_esp_http,
    .fs_write = os_esp_write,
    .fs_read = os_esp_read,
    .fs_exists = os_esp_exists,
    .fs_delete = os_esp_delete,
    .mem_alloc = os_esp_alloc,
    .mem_free = os_esp_free,
    .task_create = os_esp_task_create,
    .arch = OS_ESP_ARCH,
    .log = os_esp_log,
    .fs_append = os_esp_append,
    .fs_mkdir = os_esp_mkdir,
    .fs_list = os_esp_list,
    .fs_rename = os_esp_rename,
    .fs_open_read = os_esp_open_read,
    .fs_read_chunk = os_esp_read_chunk,
    .fs_close_read = os_esp_close_read,
    .mem_available = os_esp_available,
    .mem_alloc_exec = os_esp_exec,
    .mem_free_exec = os_esp_free,
    .time_ms = os_esp_time,
    .delay_ms = os_esp_delay,
    .mutex_create = os_esp_mutex_create,
    .mutex_lock = os_esp_mutex_lock,
    .mutex_unlock = os_esp_mutex_unlock,
    .mutex_destroy = os_esp_mutex_destroy,
    .ed25519_verify = os_esp_verify,
    .set_home_button = os_esp_home_button,
    .ed25519_verify_stream = os_ed25519_verify_stream,
    .task_create_tracked = os_esp_task_create_tracked,
    .task_request_stop = os_esp_task_request_stop,
    .task_stop_requested = os_esp_task_stop_requested,
    .task_join = os_esp_task_join,
    .mem_write_exec = os_esp_write_exec,
    .thread_context_get = os_esp_thread_context_get,
    .thread_context_set = os_esp_thread_context_set,
    .native_log = os_pal_native_log,
    .mem_alloc_exec_near = NULL,
    .adc_read_mv = os_esp_adc_read
};

const os_pal_t *os_pal_default(void) { return &os_esp_pal; }
