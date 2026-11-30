#include "one_api.h"
#include "onenb_verify.h"
#include "os_native_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; \
} } while (0)

typedef struct {
    void (*fn)(void *);
    void *arg;
    bool stop;
    bool done;
} os_test_task_t;

typedef struct {
    one_api_t *api;
    bool stopped;
    bool allocated;
} os_test_task_arg_t;

static void *os_test_slot;
static os_test_task_t *os_test_task;
static os_test_task_t *os_test_current_task;
static size_t os_test_alloc_a, os_test_alloc_b;
static unsigned os_test_unregistered, os_test_timer_calls;
static int os_test_unregister_result;
static uint32_t os_test_time;
static char os_test_log[256];
static int os_test_mutex;
static os_pal_t os_test_default_pal;

static void *os_test_alloc_a_fn(size_t size)
{
    void *ptr = malloc(size);
    if (ptr != NULL) os_test_alloc_a++;
    return ptr;
}

static void os_test_free_a_fn(void *ptr)
{
    if (ptr != NULL) os_test_alloc_a--;
    free(ptr);
}

static void *os_test_alloc_b_fn(size_t size)
{
    void *ptr = malloc(size);
    if (ptr != NULL) os_test_alloc_b++;
    return ptr;
}

static void os_test_free_b_fn(void *ptr)
{
    if (ptr != NULL) os_test_alloc_b--;
    free(ptr);
}

static void *os_test_context_get(void) { return os_test_slot; }
static void *os_test_other_context_get(void) { return NULL; }
static int os_test_context_set(void *value) { os_test_slot = value; return OS_OK; }
static void *os_test_mutex_create(void) { return &os_test_mutex; }
static void os_test_mutex_op(void *mutex) { (void)mutex; }
static uint32_t os_test_time_ms(void) { return os_test_time; }
static void os_test_delay_ms(uint32_t ms) { os_test_time += ms; }
static int os_test_gpio_a(int pin) { return pin == 4 ? 1 : OS_ERR_INVALID_ARG; }
static int os_test_gpio_b(int pin) { return pin == 4 ? 0 : OS_ERR_INVALID_ARG; }

static int os_test_i2c(int port, uint8_t address, const uint8_t *write_data,
                       size_t write_len, uint8_t *read_data, size_t read_len)
{
    if (port != 2 || address != 0x40 || write_len != 1 || read_len != 1 ||
        write_data == NULL || read_data == NULL) return OS_ERR_INVALID_ARG;
    read_data[0] = (uint8_t)(write_data[0] ^ 0x55);
    return OS_OK;
}

static int os_test_spi(int port, const uint8_t *tx, uint8_t *rx, size_t len)
{
    if (port != 1 || tx == NULL || rx == NULL || len != 1) return OS_ERR_INVALID_ARG;
    rx[0] = (uint8_t)(tx[0] + 1);
    return OS_OK;
}

static int os_test_uart_write(int port, const uint8_t *data, size_t len)
{
    return port == 3 && data != NULL && len == 1 && data[0] == 7 ? 1 : OS_ERR_INVALID_ARG;
}

static int os_test_uart_read(int port, uint8_t *data, size_t len)
{
    if (port != 3 || data == NULL || len != 1) return OS_ERR_INVALID_ARG;
    data[0] = 9;
    return 1;
}

static int os_test_http(const char *url, const char *method, const uint8_t *body,
                        size_t len, http_resp_cb callback, void *user)
{
    static const uint8_t response[] = {4, 5};
    if (strcmp(url, "https://example.invalid") || strcmp(method, "POST") ||
        len != 1 || body == NULL || body[0] != 7) return OS_ERR_INVALID_ARG;
    return callback(response, sizeof(response), sizeof(response), user);
}

static int ONENB_CALL os_test_http_callback(const uint8_t *data, size_t len,
                                            size_t total, void *user)
{
    bool *called = (bool *)user;
    if (len != 2 || total != 2 || data[0] != 4 || data[1] != 5) return OS_ERR_BAD_FORMAT;
    *called = true;
    return OS_OK;
}

static int os_test_mqtt(const char *topic, const uint8_t *data, size_t len)
{
    return !strcmp(topic, "sensor") && len == 1 && data != NULL && data[0] == 7
        ? OS_OK : OS_ERR_INVALID_ARG;
}

static void os_test_log_fn(int level, const char *tag, const char *format, ...)
{
    va_list args;
    (void)level; (void)tag;
    va_start(args, format);
    vsnprintf(os_test_log, sizeof(os_test_log), format, args);
    va_end(args);
}

static int os_test_task_create(void (*fn)(void *), const char *name,
                               uint32_t stack, int priority, void *arg, void **out)
{
    os_test_task_t *task;
    (void)name; (void)stack; (void)priority;
    task = (os_test_task_t *)calloc(1, sizeof(*task));
    if (task == NULL) return OS_ERR_NO_MEMORY;
    task->fn = fn;
    task->arg = arg;
    os_test_task = task;
    *out = task;
    return OS_OK;
}

static int os_test_task_request_stop(void *handle)
{
    ((os_test_task_t *)handle)->stop = true;
    return OS_OK;
}

static bool os_test_task_stop_requested(void)
{
    return os_test_current_task != NULL && os_test_current_task->stop;
}

static int os_test_task_join(void *handle, uint32_t timeout_ms)
{
    os_test_task_t *task = (os_test_task_t *)handle;
    (void)timeout_ms;
    if (!task->done) return OS_ERR_BUSY;
    free(task);
    os_test_task = NULL;
    return OS_OK;
}

static void os_test_run_task(void)
{
    void *previous = os_test_slot;
    os_test_slot = NULL;
    os_test_current_task = os_test_task;
    os_test_task->fn(os_test_task->arg);
    os_test_task->done = true;
    os_test_current_task = NULL;
    os_test_slot = previous;
}

static void ONENB_CALL os_test_worker(void *arg)
{
    os_test_task_arg_t *task = (os_test_task_arg_t *)arg;
    void *memory;
    task->stopped = task->api->task_stop_requested();
    memory = task->api->mem_alloc(4);
    task->allocated = memory != NULL;
    task->api->mem_free(memory);
}

static void ONENB_CALL os_test_timer(void *arg)
{
    one_api_t *api = (one_api_t *)arg;
    os_test_timer_calls++;
    api->log(1, "timer %u", os_test_timer_calls);
}

static int os_test_register(void *user, const char *name, const one_lua_module_t *module)
{
    (void)user;
    return !strcmp(name, "probe") && module != NULL ? OS_OK : OS_ERR_INVALID_ARG;
}

static int os_test_unregister(void *user, const char *name)
{
    (void)user; (void)name;
    os_test_unregistered++;
    return os_test_unregister_result;
}

const os_pal_t *os_pal_default(void) { return &os_test_default_pal; }

int main(void)
{
    const char *permissions_a[] = { "mem_8k", "task", "timer", "lua", "gpio", "i2c" };
    const char *permissions_b[] = { "mem_8k", "gpio" };
    one_lua_module_t module[] = { { NULL, NULL } };
    os_nb_context_options_t options;
    os_nb_context_t *a = NULL, *b = NULL, *bad = NULL;
    os_pal_t pal_a, pal_b, wrong;
    one_api_t *api_a, *api_b;
    os_test_task_arg_t task_arg;
    void *previous, *nested, *allocation_a, *allocation_b;
    size_t quota;
    int marker;
    {
        const char *plain[] = { "mem" };
        const char *sized[] = { "mem", "mem_16k" };
        const char *multiple[] = { "mem_8k", "mem_16k" };
        const char *invalid[] = { "mem_0k", "mem_8", "mem_xk", "mem_4194304k" };
        size_t i;
        CHECK(os_nb_heap_quota(NULL, 0, &quota) == OS_OK && quota == 0);
        CHECK(os_nb_heap_quota(plain, 1, &quota) == OS_OK && quota == 8192);
        CHECK(os_nb_heap_quota(sized, 2, &quota) == OS_OK && quota == 16384);
        CHECK(os_nb_heap_quota(multiple, 2, &quota) == OS_ERR_MANIFEST_INVALID);
        for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++)
            CHECK(os_nb_heap_quota(&invalid[i], 1, &quota) == OS_ERR_MANIFEST_INVALID);
    }

    memset(&os_test_default_pal, 0, sizeof(os_test_default_pal));
    os_test_default_pal.mem_alloc = os_test_alloc_a_fn;
    os_test_default_pal.mem_free = os_test_free_a_fn;
    os_test_default_pal.log = os_test_log_fn;
    os_test_default_pal.thread_context_get = os_test_context_get;
    os_test_default_pal.thread_context_set = os_test_context_set;
    os_test_default_pal.native_log = os_pal_native_log;
    os_test_default_pal.mutex_create = os_test_mutex_create;
    os_test_default_pal.mutex_lock = os_test_mutex_op;
    os_test_default_pal.mutex_unlock = os_test_mutex_op;
    os_test_default_pal.mutex_destroy = os_test_mutex_op;
    os_test_default_pal.time_ms = os_test_time_ms;
    os_test_default_pal.delay_ms = os_test_delay_ms;
    os_test_default_pal.task_create_tracked = os_test_task_create;
    os_test_default_pal.task_request_stop = os_test_task_request_stop;
    os_test_default_pal.task_stop_requested = os_test_task_stop_requested;
    os_test_default_pal.task_join = os_test_task_join;
    pal_a = os_test_default_pal;
    pal_b = os_test_default_pal;
    pal_a.native_gpio_read = os_test_gpio_a;
    pal_b.native_gpio_read = os_test_gpio_b;
    pal_b.mem_alloc = os_test_alloc_b_fn;
    pal_b.mem_free = os_test_free_b_fn;
    pal_b.time_ms = NULL;
    memset(&options, 0, sizeof(options));
    options.pal = &pal_a;
    options.permissions = permissions_a;
    options.permission_count = 6;
    options.heap_limit = 16;
    options.task_stack_limit = 64;
    options.register_module = os_test_register;
    options.unregister_module = os_test_unregister;
    CHECK(os_nb_context_create(&options, &a) == OS_OK);
    options.pal = &pal_b;
    options.permissions = permissions_b;
    options.permission_count = 2;
    options.heap_limit = 8;
    CHECK(os_nb_context_create(&options, &b) == OS_OK);
    CHECK(os_nb_context_poll(b) == OS_OK);
    wrong = pal_b;
    wrong.thread_context_get = os_test_other_context_get;
    options.pal = &wrong;
    CHECK(os_nb_context_create(&options, &bad) == OS_ERR_UNSUPPORTED && bad == NULL);
    api_a = os_nb_context_api(a);
    api_b = os_nb_context_api(b);
    CHECK(api_a != NULL && api_b != NULL);

    CHECK(os_test_context_set(&marker) == OS_OK);
    CHECK(os_nb_context_enter(a, &previous) == OS_OK && previous == &marker);
    CHECK(api_a->lua_gettop != NULL && api_a->lua_pushinteger != NULL);
    CHECK(api_a->lua_gettop(NULL) == OS_ERR_UNSUPPORTED);
    CHECK(strstr(os_test_log, "Lua bridge unavailable") != NULL);
    CHECK(api_a->gpio_read(4) == 1);
    CHECK(api_a->i2c_write_read(0, 0x40, NULL, 0, NULL, 0) == OS_ERR_UNSUPPORTED);
    allocation_a = api_a->mem_alloc(16);
    CHECK(allocation_a != NULL && api_a->mem_alloc(1) == NULL);
    CHECK(os_nb_context_enter(b, &nested) == OS_OK);
    CHECK(api_b->lua_gettop(NULL) == OS_ERR_PERMISSION);
    CHECK(api_a->gpio_read(4) == 0);
    CHECK(api_b->i2c_write_read(0, 0x40, NULL, 0, NULL, 0) == OS_ERR_PERMISSION);
    allocation_b = api_b->mem_alloc(8);
    CHECK(allocation_b != NULL && api_b->mem_alloc(1) == NULL);
    api_b->mem_free(allocation_a);
    CHECK(strstr(os_test_log, "Invalid native allocation") != NULL);
    CHECK(api_b->task_spawn(os_test_worker, NULL, 64, 1, "denied") == OS_ERR_PERMISSION);
    CHECK(os_nb_context_restore(b, nested) == OS_OK);
    CHECK(api_a->mem_alloc(1) == NULL);
    api_a->mem_free(allocation_a);
    api_a->log(1, "test %d %lld %.2f %s", -7, 5000000000LL, 3.25, "ok");
    CHECK(!strcmp(os_test_log, "test -7 5000000000 3.25 ok"));
    CHECK(api_a->lua_register_module("probe", module) == OS_OK);
    CHECK(api_a->timer_alloc(os_test_timer, api_a, 10) == OS_OK);
    os_test_time = 9;
    CHECK(os_nb_context_poll(a) == OS_OK && os_test_timer_calls == 0);
    os_test_time = 10;
    CHECK(os_nb_context_poll(a) == OS_OK && os_test_timer_calls == 1);
    CHECK(!strcmp(os_test_log, "timer 1"));
    task_arg.api = api_a;
    task_arg.stopped = false;
    task_arg.allocated = false;
    CHECK(api_a->task_spawn(os_test_worker, &task_arg, 65, 1, "too-large") ==
          OS_ERR_NO_MEMORY);
    CHECK(api_a->task_spawn(os_test_worker, &task_arg, 64, 1, "worker") == OS_OK);
    CHECK(api_a->task_spawn(os_test_worker, &task_arg, 1, 1, "second") ==
          OS_ERR_NO_MEMORY);
    CHECK(os_nb_context_restore(a, previous) == OS_OK && os_test_slot == &marker);

    os_nb_context_begin_unload(a);
    CHECK(os_nb_context_enter(a, &previous) == OS_OK);
    CHECK(api_a->task_spawn(os_test_worker, &task_arg, 64, 1, "late") == OS_ERR_BUSY);
    CHECK(os_nb_context_restore(a, previous) == OS_OK);
    CHECK(os_nb_context_destroy(a, 0) == OS_ERR_BUSY);
    CHECK(os_test_task != NULL && os_test_task->stop && os_test_unregistered == 0);
    os_test_run_task();
    CHECK(task_arg.stopped && task_arg.allocated && os_test_slot == &marker);
    os_test_unregister_result = OS_ERR_LUA;
    CHECK(os_nb_context_destroy(a, 0) == OS_ERR_LUA && os_test_unregistered == 1);
    os_test_unregister_result = OS_OK;
    CHECK(os_nb_context_destroy(a, 0) == OS_OK && os_test_unregistered == 2);

    CHECK(os_nb_context_enter(b, &previous) == OS_OK);
    api_b->mem_free(allocation_b);
    CHECK(os_nb_context_restore(b, previous) == OS_OK);
    CHECK(os_nb_context_destroy(b, 0) == OS_OK);
    {
        const char *permissions[] = { "i2c", "spi", "uart", "net" };
        os_nb_context_t *injected = NULL;
        os_pal_t custom = pal_a;
        one_api_t *api;
        uint8_t sent = 7, received = 0;
        bool called = false;
        custom.native_i2c_write_read = os_test_i2c;
        custom.native_spi_transfer = os_test_spi;
        custom.native_uart_write = os_test_uart_write;
        custom.native_uart_read = os_test_uart_read;
        custom.native_http_request = os_test_http;
        custom.native_mqtt_publish = os_test_mqtt;
        memset(&options, 0, sizeof(options));
        options.pal = &custom;
        options.permissions = permissions;
        options.permission_count = sizeof(permissions) / sizeof(permissions[0]);
        CHECK(os_nb_context_create(&options, &injected) == OS_OK);
        api = os_nb_context_api(injected);
        CHECK(os_nb_context_enter(injected, &previous) == OS_OK);
        CHECK(api->i2c_write_read(2, 0x40, &sent, 1, &received, 1) == OS_OK &&
              received == (7 ^ 0x55));
        CHECK(api->spi_transfer(1, &sent, &received, 1) == OS_OK && received == 8);
        CHECK(api->uart_write(3, &sent, 1) == 1);
        CHECK(api->uart_read(3, &received, 1) == 1 && received == 9);
        CHECK(api->http_request("https://example.invalid", "POST", &sent, 1,
                                os_test_http_callback, &called) == OS_OK && called);
        CHECK(api->mqtt_publish("sensor", &sent, 1) == OS_OK);
        CHECK(api->i2c_write_read(2, 0x40, NULL, 1, &received, 1) == OS_ERR_INVALID_ARG);
        CHECK(os_nb_context_restore(injected, previous) == OS_OK);
        CHECK(os_nb_context_destroy(injected, 0) == OS_OK);
    }
    CHECK(os_test_alloc_a == 0 && os_test_alloc_b == 0);
    CHECK(os_test_context_set(NULL) == OS_OK);
    return 0;
}
