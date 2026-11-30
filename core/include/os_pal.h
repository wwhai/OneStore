#ifndef OS_PAL_H
#define OS_PAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* x86-64 OneNB uses the ELF System V ABI, including callbacks. */
#if defined(_WIN64) && defined(__GNUC__) && !defined(__clang__)
#define ONENB_CALL __attribute__((sysv_abi))
#define ONENB_CALL_SUPPORTED 1
#elif defined(_WIN64)
#define ONENB_CALL
#define ONENB_CALL_SUPPORTED 0
#else
#define ONENB_CALL
#define ONENB_CALL_SUPPORTED 1
#endif

typedef int (*http_resp_cb)(const uint8_t *data, size_t len,
                            size_t total, void *user);
typedef int (*os_fs_entry_cb)(const char *name, bool is_dir, void *user);
/* A successful read with *len == 0 marks end of stream. */
typedef int (*os_stream_read_cb)(void *user, uint8_t *data,
                                 size_t capacity, size_t *len);

typedef struct os_pal os_pal_t;

struct os_pal {
    int (*http_get)(const char *url, http_resp_cb cb, void *user);
    int (*fs_write)(const char *path, const uint8_t *data, size_t len);
    int (*fs_read)(const char *path, uint8_t **buf, size_t *len);
    bool (*fs_exists)(const char *path);
    int (*fs_delete)(const char *path);
    void *(*mem_alloc)(size_t size);
    void (*mem_free)(void *ptr);
    int (*task_create)(void (*fn)(void *), const char *name,
                       uint32_t stack, int prio, void *arg);
    const char *arch;
    void (*log)(int level, const char *tag, const char *fmt, ...);

    int (*fs_append)(const char *path, const uint8_t *data, size_t len);
    int (*fs_mkdir)(const char *path);
    int (*fs_list)(const char *path, os_fs_entry_cb cb, void *user);
    int (*fs_rename)(const char *from, const char *to);
    int (*fs_open_read)(const char *path, void **handle);
    int (*fs_read_chunk)(void *handle, uint8_t *data, size_t capacity, size_t *len);
    int (*fs_close_read)(void *handle);
    size_t (*mem_available)(void);
    void *(*mem_alloc_exec)(size_t size);
    void (*mem_free_exec)(void *ptr);
    uint32_t (*time_ms)(void);
    void (*delay_ms)(uint32_t ms);
    void *(*mutex_create)(void);
    void (*mutex_lock)(void *mutex);
    void (*mutex_unlock)(void *mutex);
    void (*mutex_destroy)(void *mutex);
    int (*ed25519_verify)(const uint8_t public_key[32], const uint8_t *message,
                          size_t len, const uint8_t signature[64]);
    int (*set_home_button)(int gpio);
    /* Return OS_OK, OS_ERR_SIGNATURE, or a read error. */
    int (*ed25519_verify_stream)(const uint8_t public_key[32],
                                 const uint8_t signature[64],
                                 os_stream_read_cb read, void *user);
    /* Stop is cooperative; the task checks task_stop_requested from its own thread. */
    int (*task_create_tracked)(void (*fn)(void *), const char *name,
                               uint32_t stack, int prio, void *arg, void **task);
    int (*task_request_stop)(void *task);
    bool (*task_stop_requested)(void);
    /* A successful join consumes the handle; a timeout returns OS_ERR_BUSY.
       The owner must serialize operations on each handle. */
    int (*task_join)(void *task, uint32_t timeout_ms);
    /* Called from a task: destination and capacity are 4-byte aligned and not
       executing. Copies len bytes, zero-pads to 4, and syncs all CPU cores. */
    int (*mem_write_exec)(void *dest, size_t capacity,
                          const uint8_t *source, size_t len);
    /* OneNB PALs use the default PAL's task-local slot functions. New tasks
       begin with NULL. Failure leaves the previous value unchanged; after a
       successful set, subsequent sets on that task must not fail. */
    void *(*thread_context_get)(void);
    int (*thread_context_set)(void *context);
    void (ONENB_CALL *native_log)(int level, const char *format, ...);
    int (*native_gpio_config)(int pin, int mode);
    int (*native_gpio_write)(int pin, int value);
    int (*native_gpio_read)(int pin);
    int (*native_i2c_write_read)(int port, uint8_t address, const uint8_t *write_data,
                                 size_t write_len, uint8_t *read_data, size_t read_len);
    int (*native_spi_transfer)(int port, const uint8_t *tx, uint8_t *rx, size_t len);
    int (*native_uart_write)(int port, const uint8_t *data, size_t len);
    int (*native_uart_read)(int port, uint8_t *data, size_t len);
    /* Synchronous; response callbacks run on the calling task. */
    int (*native_http_request)(const char *url, const char *method,
                               const uint8_t *body, size_t len,
                               http_resp_cb callback, void *user);
    int (*native_mqtt_publish)(const char *topic, const uint8_t *data, size_t len);
    /* Optional executable allocation within max_distance bytes of anchor.
       The returned allocation is released with mem_free_exec. */
    void *(*mem_alloc_exec_near)(size_t size, const void *anchor, size_t max_distance);
    /* Read the host-selected analog input in calibrated millivolts. On OS_OK,
       both outputs are set; simulated explicitly identifies synthetic data.
       Configure and read on the host's serialized runtime task. */
    int (*adc_read_mv)(int *millivolts, bool *simulated);
};

/* First member of every value stored in the OneNB-reserved slot. */
typedef struct {
    const os_pal_t *pal;
} os_pal_native_context_t;

const os_pal_t *os_pal_default(void);

#ifdef __cplusplus
}
#endif
#endif
