#include "one_api.h"
#include "onenb_verify.h"

#include <limits.h>
#include <stddef.h>
#include <string.h>

enum {
    OS_NB_MEM = 1u << 0,
    OS_NB_GPIO = 1u << 1,
    OS_NB_I2C = 1u << 2,
    OS_NB_SPI = 1u << 3,
    OS_NB_UART = 1u << 4,
    OS_NB_TIMER = 1u << 5,
    OS_NB_NET = 1u << 6,
    OS_NB_TASK = 1u << 7,
    OS_NB_LUA = 1u << 8
};

typedef struct {
    os_pal_native_context_t base;
    os_nb_context_t *owner;
    bool runtime_task;
    unsigned lua_depth;
} os_nb_frame_t;

typedef union os_nb_allocation os_nb_allocation_t;
union os_nb_allocation {
    struct {
        os_nb_allocation_t *next;
        size_t size;
    } item;
    long double align_number;
    void *align_pointer;
    uint64_t align_integer;
};

typedef struct os_nb_task {
    struct os_nb_task *next;
    os_nb_frame_t frame;
    one_task_func_t function;
    void *argument;
    void *handle;
    size_t stack;
    bool creating;
    bool stop_sent;
} os_nb_task_t;

typedef struct os_nb_timer {
    struct os_nb_timer *next;
    one_task_func_t function;
    void *argument;
    uint32_t due;
    uint32_t period;
} os_nb_timer_t;

typedef struct os_nb_module {
    struct os_nb_module *next;
    char name[1];
} os_nb_module_t;

struct os_nb_context {
    const os_pal_t *pal;
    os_nb_frame_t runtime_frame;
    one_api_t api;
    void *mutex;
    unsigned permissions;
    size_t heap_limit;
    size_t heap_used;
    size_t task_stack_limit;
    size_t task_stack_used;
    bool stopping;
    struct lua_State *lua;
    void *user;
    int (*register_module)(void *, const char *, const one_lua_module_t *);
    int (*unregister_module)(void *, const char *);
    os_nb_allocation_t *allocations;
    os_nb_task_t *tasks;
    os_nb_timer_t *timers;
    os_nb_module_t *modules;
};

static os_nb_frame_t *os_nb_current_frame(void)
{
    const os_pal_t *provider = os_pal_default();
    if (provider == NULL || provider->thread_context_get == NULL) return NULL;
    return (os_nb_frame_t *)provider->thread_context_get();
}

static void os_nb_no_context(void)
{
    const os_pal_t *provider = os_pal_default();
    if (provider != NULL && provider->log != NULL)
        provider->log(3, "OneNB", "Missing native context (%d)", OS_ERR_NOT_INITIALIZED);
}

static os_nb_context_t *os_nb_current(unsigned permission, int *error)
{
    os_nb_frame_t *frame = os_nb_current_frame();
    if (frame == NULL) {
        os_nb_no_context();
        *error = OS_ERR_NOT_INITIALIZED;
        return NULL;
    }
    if (permission != 0 && (frame->owner->permissions & permission) == 0) {
        *error = OS_ERR_PERMISSION;
        return NULL;
    }
    *error = OS_OK;
    return frame->owner;
}

static bool os_nb_lua_frame_valid(const os_nb_frame_t *frame, struct lua_State *lua)
{
    return frame->runtime_task && (frame->owner->permissions & OS_NB_LUA) &&
           frame->owner->lua != NULL && frame->owner->lua == lua;
}

os_err_t os_nb_context_lua_begin(struct lua_State *lua)
{
    os_nb_frame_t *frame = os_nb_current_frame();
    if (frame == NULL) {
        os_nb_no_context();
        return OS_ERR_NOT_INITIALIZED;
    }
    if (!os_nb_lua_frame_valid(frame, lua)) {
        frame->owner->pal->log(3, "OneNB", "Lua access denied (%d)", OS_ERR_PERMISSION);
        return OS_ERR_PERMISSION;
    }
    if (frame->lua_depth == UINT_MAX) return OS_ERR_LIMIT;
    frame->lua_depth++;
    return OS_OK;
}

void os_nb_context_lua_end(void)
{
    os_nb_frame_t *frame = os_nb_current_frame();
    if (frame == NULL) os_nb_no_context();
    else if (frame->lua_depth == 0)
        frame->owner->pal->log(3, "OneNB", "Invalid Lua callback state (%d)", OS_ERR_NATIVE);
    else frame->lua_depth--;
}

bool os_nb_context_lua_access(struct lua_State *lua)
{
    os_nb_frame_t *frame = os_nb_current_frame();
    if (frame == NULL) {
        os_nb_no_context();
        return false;
    }
    if (!os_nb_lua_frame_valid(frame, lua) || frame->lua_depth == 0) {
        frame->owner->pal->log(3, "OneNB", "Lua access denied (%d)", OS_ERR_PERMISSION);
        return false;
    }
    return true;
}

static void *ONENB_CALL os_nb_mem_alloc(size_t size)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_MEM, &error);
    os_nb_allocation_t *allocation;
    if (context == NULL) {
        if (error == OS_ERR_PERMISSION) {
            os_nb_frame_t *frame = os_nb_current_frame();
            frame->owner->pal->log(3, "OneNB", "Memory permission denied (%d)", error);
        }
        return NULL;
    }
    context->pal->mutex_lock(context->mutex);
    if (size > SIZE_MAX - sizeof(*allocation) || context->heap_used > context->heap_limit ||
        size > context->heap_limit - context->heap_used) {
        context->pal->mutex_unlock(context->mutex);
        context->pal->log(2, "OneNB", "Native memory quota exceeded (%d)", OS_ERR_NO_MEMORY);
        return NULL;
    }
    allocation = (os_nb_allocation_t *)context->pal->mem_alloc(sizeof(*allocation) + size);
    if (allocation != NULL) {
        allocation->item.size = size;
        allocation->item.next = context->allocations;
        context->allocations = allocation;
        context->heap_used += size;
    }
    context->pal->mutex_unlock(context->mutex);
    if (allocation == NULL)
        context->pal->log(3, "OneNB", "Native memory allocation failed (%d)", OS_ERR_NO_MEMORY);
    return allocation != NULL ? (void *)(allocation + 1) : NULL;
}

static void ONENB_CALL os_nb_mem_free(void *pointer)
{
    int error;
    os_nb_context_t *context;
    os_nb_allocation_t **link, *allocation = NULL;
    if (pointer == NULL) return;
    context = os_nb_current(OS_NB_MEM, &error);
    if (context == NULL) {
        if (error == OS_ERR_PERMISSION) {
            os_nb_frame_t *frame = os_nb_current_frame();
            frame->owner->pal->log(3, "OneNB", "Memory permission denied (%d)", error);
        }
        return;
    }
    context->pal->mutex_lock(context->mutex);
    for (link = &context->allocations; *link != NULL; link = &(*link)->item.next) {
        if ((void *)(*link + 1) == pointer) {
            allocation = *link;
            *link = allocation->item.next;
            context->heap_used -= allocation->item.size;
            break;
        }
    }
    context->pal->mutex_unlock(context->mutex);
    if (allocation == NULL)
        context->pal->log(3, "OneNB", "Invalid native allocation (%d)", OS_ERR_INVALID_ARG);
    else
        context->pal->mem_free(allocation);
}

static int ONENB_CALL os_nb_gpio_config(int pin, int mode)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_GPIO, &error);
    if (context == NULL) return error;
    return context->pal->native_gpio_config != NULL
        ? context->pal->native_gpio_config(pin, mode) : OS_ERR_UNSUPPORTED;
}

static int ONENB_CALL os_nb_gpio_write(int pin, int value)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_GPIO, &error);
    if (context == NULL) return error;
    return context->pal->native_gpio_write != NULL
        ? context->pal->native_gpio_write(pin, value) : OS_ERR_UNSUPPORTED;
}

static int ONENB_CALL os_nb_gpio_read(int pin)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_GPIO, &error);
    if (context == NULL) return error;
    return context->pal->native_gpio_read != NULL
        ? context->pal->native_gpio_read(pin) : OS_ERR_UNSUPPORTED;
}

static int ONENB_CALL os_nb_i2c(int port, uint8_t address, const uint8_t *write_data,
                                size_t write_len, uint8_t *read_data, size_t read_len)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_I2C, &error);
    if (context == NULL) return error;
    if ((write_data == NULL && write_len != 0) || (read_data == NULL && read_len != 0))
        return OS_ERR_INVALID_ARG;
    return context->pal->native_i2c_write_read != NULL
        ? context->pal->native_i2c_write_read(port, address, write_data, write_len,
                                               read_data, read_len)
        : OS_ERR_UNSUPPORTED;
}

static int ONENB_CALL os_nb_spi(int port, const uint8_t *tx, uint8_t *rx, size_t len)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_SPI, &error);
    if (context == NULL) return error;
    if (len != 0 && tx == NULL && rx == NULL) return OS_ERR_INVALID_ARG;
    return context->pal->native_spi_transfer != NULL
        ? context->pal->native_spi_transfer(port, tx, rx, len) : OS_ERR_UNSUPPORTED;
}

static int ONENB_CALL os_nb_uart_write(int port, const uint8_t *data, size_t len)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_UART, &error);
    if (context == NULL) return error;
    if (data == NULL && len != 0) return OS_ERR_INVALID_ARG;
    return context->pal->native_uart_write != NULL
        ? context->pal->native_uart_write(port, data, len) : OS_ERR_UNSUPPORTED;
}

static int ONENB_CALL os_nb_uart_read(int port, uint8_t *data, size_t len)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_UART, &error);
    if (context == NULL) return error;
    if (data == NULL && len != 0) return OS_ERR_INVALID_ARG;
    return context->pal->native_uart_read != NULL
        ? context->pal->native_uart_read(port, data, len) : OS_ERR_UNSUPPORTED;
}

static void ONENB_CALL os_nb_delay(uint32_t ms)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_TIMER, &error);
    if (context == NULL) {
        if (error == OS_ERR_PERMISSION) {
            os_nb_frame_t *frame = os_nb_current_frame();
            frame->owner->pal->log(3, "OneNB", "Timer permission denied (%d)", error);
        }
    } else if (context->pal->delay_ms == NULL) {
        context->pal->log(3, "OneNB", "Delay unavailable (%d)", OS_ERR_UNSUPPORTED);
    } else context->pal->delay_ms(ms);
}

static uint32_t ONENB_CALL os_nb_time(void)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_TIMER, &error);
    if (context == NULL) {
        if (error == OS_ERR_PERMISSION) {
            os_nb_frame_t *frame = os_nb_current_frame();
            frame->owner->pal->log(3, "OneNB", "Timer permission denied (%d)", error);
        }
        return 0;
    }
    if (context->pal->time_ms == NULL) {
        context->pal->log(3, "OneNB", "Clock unavailable (%d)", OS_ERR_UNSUPPORTED);
        return 0;
    }
    return context->pal->time_ms();
}

static int ONENB_CALL os_nb_timer_alloc(one_task_func_t callback, void *argument,
                                         uint32_t period)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_TIMER, &error);
    os_nb_timer_t *timer;
    if (context == NULL) return error;
    if (callback == NULL || period == 0 || period > INT32_MAX) return OS_ERR_INVALID_ARG;
    if (context->pal->time_ms == NULL) return OS_ERR_UNSUPPORTED;
    timer = (os_nb_timer_t *)context->pal->mem_alloc(sizeof(*timer));
    if (timer == NULL) return OS_ERR_NO_MEMORY;
    timer->function = callback;
    timer->argument = argument;
    timer->period = period;
    timer->due = context->pal->time_ms() + period;
    context->pal->mutex_lock(context->mutex);
    if (context->stopping) {
        context->pal->mutex_unlock(context->mutex);
        context->pal->mem_free(timer);
        return OS_ERR_BUSY;
    }
    timer->next = context->timers;
    context->timers = timer;
    context->pal->mutex_unlock(context->mutex);
    return OS_OK;
}

typedef struct {
    one_http_resp_cb callback;
    void *user;
} os_nb_http_callback_t;

static int os_nb_http_receive(const uint8_t *data, size_t len, size_t total, void *user)
{
    os_nb_http_callback_t *callback = (os_nb_http_callback_t *)user;
    return callback->callback(data, len, total, callback->user);
}

static int ONENB_CALL os_nb_http(const char *url, const char *method,
                                 const uint8_t *body, size_t len,
                                 one_http_resp_cb callback, void *user)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_NET, &error);
    os_nb_http_callback_t bridge = { callback, user };
    if (context == NULL) return error;
    if (url == NULL || method == NULL || callback == NULL || (body == NULL && len != 0))
        return OS_ERR_INVALID_ARG;
    if (context->pal->native_http_request != NULL)
        return context->pal->native_http_request(url, method, body, len,
                                                  os_nb_http_receive, &bridge);
    if (!strcmp(method, "GET") && len == 0 && context->pal->http_get != NULL)
        return context->pal->http_get(url, os_nb_http_receive, &bridge);
    return OS_ERR_UNSUPPORTED;
}

static int ONENB_CALL os_nb_mqtt(const char *topic, const uint8_t *data, size_t len)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_NET, &error);
    if (context == NULL) return error;
    if (topic == NULL || (data == NULL && len != 0)) return OS_ERR_INVALID_ARG;
    return context->pal->native_mqtt_publish != NULL
        ? context->pal->native_mqtt_publish(topic, data, len) : OS_ERR_UNSUPPORTED;
}

static void os_nb_task_entry(void *argument)
{
    os_nb_task_t *task = (os_nb_task_t *)argument;
    os_nb_context_t *context = task->frame.owner;
    void *previous = context->pal->thread_context_get();
    int result = context->pal->thread_context_set(&task->frame);
    if (result == OS_OK) {
        task->function(task->argument);
        result = context->pal->thread_context_set(previous);
    }
    if (result != OS_OK)
        context->pal->log(3, "OneNB", "Task context switch failed (%d)", result);
}

static int ONENB_CALL os_nb_task_spawn(one_task_func_t entry, void *argument,
                                        uint32_t stack, int priority, const char *name)
{
    int error, result;
    os_nb_context_t *context = os_nb_current(OS_NB_TASK, &error);
    os_nb_task_t *task, **link;
    void *handle = NULL;
    if (context == NULL) return error;
    if (entry == NULL || name == NULL || stack == 0 || priority < 0) return OS_ERR_INVALID_ARG;
    if (context->pal->task_create_tracked == NULL || context->pal->task_request_stop == NULL ||
        context->pal->task_stop_requested == NULL || context->pal->task_join == NULL)
        return OS_ERR_UNSUPPORTED;
    task = (os_nb_task_t *)context->pal->mem_alloc(sizeof(*task));
    if (task == NULL) return OS_ERR_NO_MEMORY;
    memset(task, 0, sizeof(*task));
    task->frame.base.pal = context->pal;
    task->frame.owner = context;
    task->function = entry;
    task->argument = argument;
    task->stack = stack;
    task->creating = true;
    context->pal->mutex_lock(context->mutex);
    if (context->stopping) {
        context->pal->mutex_unlock(context->mutex);
        context->pal->mem_free(task);
        return OS_ERR_BUSY;
    }
    if (context->task_stack_used > context->task_stack_limit ||
        stack > context->task_stack_limit - context->task_stack_used) {
        context->pal->mutex_unlock(context->mutex);
        context->pal->mem_free(task);
        return OS_ERR_NO_MEMORY;
    }
    context->task_stack_used += stack;
    task->next = context->tasks;
    context->tasks = task;
    context->pal->mutex_unlock(context->mutex);
    result = context->pal->task_create_tracked(os_nb_task_entry, name, stack, priority,
                                                task, &handle);
    context->pal->mutex_lock(context->mutex);
    task->creating = false;
    task->handle = handle;
    if (result != OS_OK && handle == NULL) {
        for (link = &context->tasks; *link != NULL; link = &(*link)->next) {
            if (*link == task) {
                *link = task->next;
                context->task_stack_used -= task->stack;
                break;
            }
        }
    }
    context->pal->mutex_unlock(context->mutex);
    if (result != OS_OK && handle == NULL) context->pal->mem_free(task);
    if (result == OS_OK && handle == NULL) {
        context->pal->log(3, "OneNB", "Tracked task has no handle (%d)", OS_ERR_NATIVE);
        return OS_ERR_NATIVE;
    }
    if (result != OS_OK && handle != NULL) {
        context->pal->log(3, "OneNB", "Failed task returned a handle (%d)", OS_ERR_NATIVE);
        return OS_ERR_NATIVE;
    }
    return result > OS_OK ? OS_ERR_NATIVE : result;
}

static bool ONENB_CALL os_nb_task_stop_requested(void)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_TASK, &error);
    os_nb_frame_t *frame;
    bool stopping;
    if (context == NULL) {
        if (error == OS_ERR_PERMISSION) {
            frame = os_nb_current_frame();
            frame->owner->pal->log(3, "OneNB", "Task permission denied (%d)", error);
        }
        return true;
    }
    frame = os_nb_current_frame();
    context->pal->mutex_lock(context->mutex);
    stopping = context->stopping;
    context->pal->mutex_unlock(context->mutex);
    return stopping || (!frame->runtime_task && context->pal->task_stop_requested != NULL &&
                        context->pal->task_stop_requested());
}

static bool os_nb_module_name(const char *name)
{
    size_t i;
    if (name == NULL || name[0] == '\0') return false;
    for (i = 0; name[i] != '\0'; i++) {
        char ch = name[i];
        if (i >= 128) return false;
        if (ch == '.') {
            if (i == 0 || name[i - 1] == '.' || name[i + 1] == '\0') return false;
        } else if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                     (ch >= '0' && ch <= '9') || ch == '_')) return false;
    }
    return true;
}

static int ONENB_CALL os_nb_register_module(const char *name, const one_lua_module_t *module)
{
    int error, result;
    os_nb_context_t *context = os_nb_current(OS_NB_LUA, &error);
    os_nb_frame_t *frame;
    os_nb_module_t *record;
    bool new_record = false, stopping;
    size_t len;
    if (context == NULL) return error;
    frame = os_nb_current_frame();
    if (!frame->runtime_task) return OS_ERR_BUSY;
    if (!os_nb_module_name(name) || module == NULL) return OS_ERR_INVALID_ARG;
    if (context->register_module == NULL || context->unregister_module == NULL)
        return OS_ERR_UNSUPPORTED;
    context->pal->mutex_lock(context->mutex);
    stopping = context->stopping;
    context->pal->mutex_unlock(context->mutex);
    if (stopping) return OS_ERR_BUSY;
    for (record = context->modules; record != NULL; record = record->next)
        if (!strcmp(record->name, name)) break;
    if (record == NULL) {
        len = strlen(name);
        record = (os_nb_module_t *)context->pal->mem_alloc(
            offsetof(os_nb_module_t, name) + len + 1);
        if (record == NULL) return OS_ERR_NO_MEMORY;
        memcpy(record->name, name, len + 1);
        new_record = true;
    }
    result = context->register_module(context->user, name, module);
    if (result == OS_OK && new_record) {
        record->next = context->modules;
        context->modules = record;
    } else if (result != OS_OK && new_record) context->pal->mem_free(record);
    return result > OS_OK ? OS_ERR_NATIVE : result;
}

static void ONENB_CALL os_nb_unregister_module(const char *name)
{
    int error, result;
    os_nb_context_t *context = os_nb_current(OS_NB_LUA, &error);
    os_nb_frame_t *frame;
    os_nb_module_t **link, *record;
    if (context == NULL) {
        if (error == OS_ERR_PERMISSION) {
            frame = os_nb_current_frame();
            frame->owner->pal->log(3, "OneNB", "Lua permission denied (%d)", error);
        }
        return;
    }
    frame = os_nb_current_frame();
    if (!frame->runtime_task || !os_nb_module_name(name)) {
        context->pal->log(3, "OneNB", "Invalid module unregistration (%d)", OS_ERR_INVALID_ARG);
        return;
    }
    for (link = &context->modules; *link != NULL; link = &(*link)->next) {
        if (!strcmp((*link)->name, name)) {
            record = *link;
            result = context->unregister_module(context->user, name);
            if (result != OS_OK) {
                context->pal->log(3, "OneNB", "Module unregistration failed (%d)", result);
                return;
            }
            *link = record->next;
            context->pal->mem_free(record);
            return;
        }
    }
    context->pal->log(3, "OneNB", "Native module not registered (%d)", OS_ERR_NOT_FOUND);
}

static void ONENB_CALL os_nb_log_unavailable(int level, const char *format, ...)
{
    os_nb_frame_t *frame = os_nb_current_frame();
    (void)level; (void)format;
    if (frame == NULL) os_nb_no_context();
    else frame->owner->pal->log(3, "OneNB", "Native logging unavailable (%d)", OS_ERR_UNSUPPORTED);
}

static int os_nb_lua_unavailable(void)
{
    int error;
    os_nb_context_t *context = os_nb_current(OS_NB_LUA, &error);
    if (context == NULL) {
        if (error == OS_ERR_PERMISSION) {
            os_nb_frame_t *frame = os_nb_current_frame();
            frame->owner->pal->log(3, "OneNB", "Lua permission denied (%d)", error);
        }
        return error;
    }
    context->pal->log(3, "OneNB", "Lua bridge unavailable (%d)", OS_ERR_UNSUPPORTED);
    return OS_ERR_UNSUPPORTED;
}

static int ONENB_CALL os_nb_lua_unavailable_gettop(struct lua_State *lua)
{ (void)lua; return os_nb_lua_unavailable(); }
static void ONENB_CALL os_nb_lua_unavailable_settop(struct lua_State *lua, int index)
{ (void)lua; (void)index; (void)os_nb_lua_unavailable(); }
static int ONENB_CALL os_nb_lua_unavailable_checkstack(struct lua_State *lua, int slots)
{ (void)lua; (void)slots; (void)os_nb_lua_unavailable(); return 0; }
static int ONENB_CALL os_nb_lua_unavailable_type(struct lua_State *lua, int index)
{ (void)lua; (void)index; return os_nb_lua_unavailable(); }
static int ONENB_CALL os_nb_lua_unavailable_boolean(struct lua_State *lua, int index)
{ (void)lua; (void)index; (void)os_nb_lua_unavailable(); return 0; }
static int32_t ONENB_CALL os_nb_lua_unavailable_integer(struct lua_State *lua, int index,
                                                        int *is_number)
{
    (void)lua; (void)index; (void)os_nb_lua_unavailable();
    if (is_number != NULL) *is_number = 0;
    return 0;
}
static float ONENB_CALL os_nb_lua_unavailable_number(struct lua_State *lua, int index,
                                                     int *is_number)
{
    (void)lua; (void)index; (void)os_nb_lua_unavailable();
    if (is_number != NULL) *is_number = 0;
    return 0;
}
static const char *ONENB_CALL os_nb_lua_unavailable_string(struct lua_State *lua, int index,
                                                           size_t *len)
{
    (void)lua; (void)index; (void)os_nb_lua_unavailable();
    if (len != NULL) *len = 0;
    return NULL;
}
static void ONENB_CALL os_nb_lua_unavailable_pushnil(struct lua_State *lua)
{ (void)lua; (void)os_nb_lua_unavailable(); }
static void ONENB_CALL os_nb_lua_unavailable_pushboolean(struct lua_State *lua, int value)
{ (void)lua; (void)value; (void)os_nb_lua_unavailable(); }
static void ONENB_CALL os_nb_lua_unavailable_pushinteger(struct lua_State *lua, int32_t value)
{ (void)lua; (void)value; (void)os_nb_lua_unavailable(); }
static void ONENB_CALL os_nb_lua_unavailable_pushnumber(struct lua_State *lua, float value)
{ (void)lua; (void)value; (void)os_nb_lua_unavailable(); }
static const char *ONENB_CALL os_nb_lua_unavailable_pushstring(struct lua_State *lua,
                                                               const char *value, size_t len)
{
    (void)lua; (void)value; (void)len; (void)os_nb_lua_unavailable();
    return NULL;
}
static void ONENB_CALL os_nb_lua_unavailable_table(struct lua_State *lua, int array, int records)
{ (void)lua; (void)array; (void)records; (void)os_nb_lua_unavailable(); }
static int ONENB_CALL os_nb_lua_unavailable_getfield(struct lua_State *lua, int index,
                                                       const char *key)
{ (void)lua; (void)index; (void)key; return os_nb_lua_unavailable(); }
static void ONENB_CALL os_nb_lua_unavailable_setfield(struct lua_State *lua, int index,
                                                        const char *key)
{ (void)lua; (void)index; (void)key; (void)os_nb_lua_unavailable(); }

static unsigned os_nb_permissions(const os_nb_context_options_t *options)
{
    unsigned permissions = options->provides_lua ? OS_NB_LUA : 0;
    size_t i;
    for (i = 0; i < options->permission_count; i++) {
        const char *name = options->permissions[i];
        if (!strcmp(name, "mem") || !strncmp(name, "mem_", 4)) permissions |= OS_NB_MEM;
        else if (!strcmp(name, "gpio")) permissions |= OS_NB_GPIO;
        else if (!strcmp(name, "i2c")) permissions |= OS_NB_I2C;
        else if (!strcmp(name, "spi")) permissions |= OS_NB_SPI;
        else if (!strcmp(name, "uart")) permissions |= OS_NB_UART;
        else if (!strcmp(name, "timer")) permissions |= OS_NB_TIMER;
        else if (!strcmp(name, "net")) permissions |= OS_NB_NET;
        else if (!strcmp(name, "task")) permissions |= OS_NB_TASK;
        else if (!strcmp(name, "lua")) permissions |= OS_NB_LUA;
    }
    return permissions;
}

os_err_t os_nb_context_create(const os_nb_context_options_t *options, os_nb_context_t **out)
{
    const os_pal_t *pal, *provider;
    os_nb_context_t *context;
    size_t i, quota;
    os_err_t quota_result;
    if (out != NULL) *out = NULL;
    if (options == NULL || out == NULL || options->pal == NULL ||
        (options->permission_count != 0 && options->permissions == NULL) ||
        options->permission_count > OS_MAX_PERMISSIONS)
        return OS_ERR_INVALID_ARG;
    for (i = 0; i < options->permission_count; i++)
        if (options->permissions[i] == NULL) return OS_ERR_INVALID_ARG;
    quota_result = os_nb_heap_quota(options->permissions, options->permission_count, &quota);
    if (quota_result != OS_OK) return quota_result;
    if (options->heap_limit > quota) return OS_ERR_INVALID_ARG;
    pal = options->pal;
    provider = os_pal_default();
    if (!ONENB_CALL_SUPPORTED || provider == NULL || provider->thread_context_get == NULL ||
        provider->thread_context_set == NULL ||
        pal->thread_context_get != provider->thread_context_get ||
        pal->thread_context_set != provider->thread_context_set)
        return OS_ERR_UNSUPPORTED;
    if (pal->mem_alloc == NULL || pal->mem_free == NULL || pal->log == NULL ||
        pal->mutex_create == NULL || pal->mutex_lock == NULL ||
        pal->mutex_unlock == NULL || pal->mutex_destroy == NULL)
        return OS_ERR_INVALID_ARG;
    context = (os_nb_context_t *)pal->mem_alloc(sizeof(*context));
    if (context == NULL) return OS_ERR_NO_MEMORY;
    memset(context, 0, sizeof(*context));
    context->pal = pal;
    context->runtime_frame.base.pal = pal;
    context->runtime_frame.owner = context;
    context->runtime_frame.runtime_task = true;
    context->permissions = os_nb_permissions(options);
    context->heap_limit = options->heap_limit;
    context->task_stack_limit = options->task_stack_limit;
    context->lua = options->lua;
    context->user = options->user;
    context->register_module = options->register_module;
    context->unregister_module = options->unregister_module;
    context->mutex = pal->mutex_create();
    if (context->mutex == NULL) {
        pal->mem_free(context);
        return OS_ERR_NO_MEMORY;
    }
    context->api.mem_alloc = os_nb_mem_alloc;
    context->api.mem_free = os_nb_mem_free;
    context->api.gpio_config = os_nb_gpio_config;
    context->api.gpio_write = os_nb_gpio_write;
    context->api.gpio_read = os_nb_gpio_read;
    context->api.i2c_write_read = os_nb_i2c;
    context->api.spi_transfer = os_nb_spi;
    context->api.uart_write = os_nb_uart_write;
    context->api.uart_read = os_nb_uart_read;
    context->api.delay_ms = os_nb_delay;
    context->api.time_ms = os_nb_time;
    context->api.timer_alloc = os_nb_timer_alloc;
    context->api.http_request = os_nb_http;
    context->api.mqtt_publish = os_nb_mqtt;
    context->api.task_spawn = os_nb_task_spawn;
    context->api.lua_register_module = os_nb_register_module;
    context->api.lua_unregister_module = os_nb_unregister_module;
    context->api.log = pal->native_log != NULL ? pal->native_log : os_nb_log_unavailable;
    context->api.lua_gettop = os_nb_lua_unavailable_gettop;
    context->api.lua_settop = os_nb_lua_unavailable_settop;
    context->api.lua_checkstack = os_nb_lua_unavailable_checkstack;
    context->api.lua_type = os_nb_lua_unavailable_type;
    context->api.lua_toboolean = os_nb_lua_unavailable_boolean;
    context->api.lua_tointegerx = os_nb_lua_unavailable_integer;
    context->api.lua_tonumberx = os_nb_lua_unavailable_number;
    context->api.lua_tolstring = os_nb_lua_unavailable_string;
    context->api.lua_pushnil = os_nb_lua_unavailable_pushnil;
    context->api.lua_pushboolean = os_nb_lua_unavailable_pushboolean;
    context->api.lua_pushinteger = os_nb_lua_unavailable_pushinteger;
    context->api.lua_pushnumber = os_nb_lua_unavailable_pushnumber;
    context->api.lua_pushlstring = os_nb_lua_unavailable_pushstring;
    context->api.lua_createtable = os_nb_lua_unavailable_table;
    context->api.lua_getfield = os_nb_lua_unavailable_getfield;
    context->api.lua_setfield = os_nb_lua_unavailable_setfield;
    context->api.lua_error = os_nb_lua_unavailable_gettop;
    context->api.task_stop_requested = os_nb_task_stop_requested;
    *out = context;
    return OS_OK;
}

one_api_t *os_nb_context_api(os_nb_context_t *context)
{
    return context != NULL ? &context->api : NULL;
}

os_err_t os_nb_context_enter(os_nb_context_t *context, void **previous)
{
    int result;
    if (context == NULL || previous == NULL) return OS_ERR_INVALID_ARG;
    *previous = context->pal->thread_context_get();
    result = context->pal->thread_context_set(&context->runtime_frame);
    return result > OS_OK ? OS_ERR_NATIVE : (os_err_t)result;
}

os_err_t os_nb_context_restore(os_nb_context_t *context, void *previous)
{
    int result;
    if (context == NULL) return OS_ERR_INVALID_ARG;
    result = context->pal->thread_context_set(previous);
    return result > OS_OK ? OS_ERR_NATIVE : (os_err_t)result;
}

os_err_t os_nb_context_poll(os_nb_context_t *context)
{
    os_nb_timer_t *timer;
    uint32_t now;
    if (context == NULL) return OS_ERR_INVALID_ARG;
    context->pal->mutex_lock(context->mutex);
    if (context->stopping) {
        context->pal->mutex_unlock(context->mutex);
        return OS_ERR_BUSY;
    }
    timer = context->timers;
    context->pal->mutex_unlock(context->mutex);
    if (timer == NULL) return OS_OK;
    if (context->pal->time_ms == NULL) return OS_ERR_UNSUPPORTED;
    now = context->pal->time_ms();
    while (timer != NULL) {
        one_task_func_t callback = NULL;
        void *argument = NULL, *previous;
        os_nb_timer_t *next;
        os_err_t result;
        context->pal->mutex_lock(context->mutex);
        next = timer->next;
        if (!context->stopping && (uint32_t)(now - timer->due) <= INT32_MAX) {
            callback = timer->function;
            argument = timer->argument;
            timer->due = now + timer->period;
        }
        context->pal->mutex_unlock(context->mutex);
        if (callback != NULL) {
            result = os_nb_context_enter(context, &previous);
            if (result != OS_OK) return result;
            callback(argument);
            result = os_nb_context_restore(context, previous);
            if (result != OS_OK) return result;
        }
        timer = next;
    }
    return OS_OK;
}

void os_nb_context_begin_unload(os_nb_context_t *context)
{
    if (context == NULL) return;
    context->pal->mutex_lock(context->mutex);
    context->stopping = true;
    context->pal->mutex_unlock(context->mutex);
}

os_err_t os_nb_context_destroy(os_nb_context_t *context, uint32_t timeout_ms)
{
    const os_pal_t *pal;
    os_nb_task_t *task;
    os_nb_timer_t *timer;
    os_nb_allocation_t *allocation;
    if (context == NULL) return OS_OK;
    pal = context->pal;
    os_nb_context_begin_unload(context);
    pal->mutex_lock(context->mutex);
    for (task = context->tasks; task != NULL; task = task->next) {
        if (task->creating || task->handle == NULL) {
            pal->mutex_unlock(context->mutex);
            return OS_ERR_BUSY;
        }
    }
    pal->mutex_unlock(context->mutex);
    for (task = context->tasks; task != NULL; task = task->next) {
        if (!task->stop_sent) {
            int result = pal->task_request_stop(task->handle);
            if (result != OS_OK) return result > OS_OK ? OS_ERR_NATIVE : (os_err_t)result;
            task->stop_sent = true;
        }
    }
    while ((task = context->tasks) != NULL) {
        int result = pal->task_join(task->handle, timeout_ms);
        if (result != OS_OK) return result > OS_OK ? OS_ERR_NATIVE : (os_err_t)result;
        context->tasks = task->next;
        context->task_stack_used -= task->stack;
        pal->mem_free(task);
    }
    while (context->modules != NULL) {
        os_nb_module_t *record = context->modules;
        void *previous;
        os_err_t entered = os_nb_context_enter(context, &previous);
        int result, restored;
        if (entered != OS_OK) return entered;
        result = context->unregister_module(context->user, record->name);
        restored = os_nb_context_restore(context, previous);
        if (restored != OS_OK) return (os_err_t)restored;
        if (result != OS_OK) return result > OS_OK ? OS_ERR_NATIVE : (os_err_t)result;
        context->modules = record->next;
        pal->mem_free(record);
    }
    while ((timer = context->timers) != NULL) {
        context->timers = timer->next;
        pal->mem_free(timer);
    }
    while ((allocation = context->allocations) != NULL) {
        context->allocations = allocation->item.next;
        pal->mem_free(allocation);
    }
    pal->mutex_destroy(context->mutex);
    pal->mem_free(context);
    return OS_OK;
}
