#include "onenb_loader.h"
#include "one_api.h"
#include "onenb_image.h"

#include <limits.h>
#include <string.h>

#define OS_NB_DEFAULT_POOL (64u * 1024u)
#define OS_NB_MAX_ARGS 1024u

typedef int (ONENB_CALL *os_nb_entry_fn)(one_api_t *, const char *);
typedef void (ONENB_CALL *os_nb_unload_fn)(void);

typedef enum {
    OS_NB_STARTING,
    OS_NB_RUNNING,
    OS_NB_UNLOADING
} os_nb_state_t;

struct os_nb_loader {
    const os_pal_t *pal;
    uint8_t public_key[32];
    bool has_key;
    bool allow_unsigned;
    bool operating;
    size_t pool_bytes;
    size_t pool_used;
    struct lua_State *lua;
    void *user;
    int (*register_module)(void *, const char *, const one_lua_module_t *);
    int (*unregister_module)(void *, const char *);
    void (*populate_api)(one_api_t *);
    os_nb_library_t *libraries;
};

struct os_nb_library {
    os_nb_loader_t *loader;
    os_nb_library_t *next;
    os_nb_image_t *image;
    os_nb_context_t *context;
    os_nb_unload_fn unload;
    char uuid[37];
    char version[OS_VERSION_SIZE];
    uint8_t digest[64];
    char *args;
    size_t reserved;
    unsigned references;
    os_nb_state_t state;
    bool linked;
    bool entry_called;
    bool unload_called;
    bool restore_pending;
    void *restore_target;
};

typedef struct {
    os_nb_library_t *library;
    os_nb_library_t *reused;
} os_nb_request_t;

static bool os_nb_same_args(const char *a, const char *b)
{
    return (a == NULL && b == NULL) ||
           (a != NULL && b != NULL && !strcmp(a, b));
}

static void os_nb_uuid_lower(char out[37], const char *uuid)
{
    size_t i;
    for (i = 0; i < 37; i++) {
        char ch = uuid[i];
        out[i] = ch >= 'A' && ch <= 'F' ? (char)(ch - 'A' + 'a') : ch;
    }
}

static os_err_t os_nb_prepare_library(const os_nb_meta_t *meta, const uint8_t digest[64],
                                      size_t data_bss_size, void *user)
{
    os_nb_request_t *request = (os_nb_request_t *)user;
    os_nb_library_t *library = request->library, *existing;
    os_nb_loader_t *loader = library->loader;
    const char *permissions[OS_MAX_PERMISSIONS];
    os_nb_context_options_t options;
    char uuid[37];
    size_t i, quota, reserved;
    os_err_t result;
    os_nb_uuid_lower(uuid, meta->uuid);
    for (existing = loader->libraries; existing != NULL; existing = existing->next) {
        if (strcmp(existing->uuid, uuid) || strcmp(existing->version, meta->version)) continue;
        if (existing->state != OS_NB_RUNNING) return OS_ERR_BUSY;
        if (memcmp(existing->digest, digest, sizeof(existing->digest)) ||
            !os_nb_same_args(existing->args, library->args)) return OS_ERR_ALREADY_EXISTS;
        if (existing->references == UINT_MAX) return OS_ERR_LIMIT;
        existing->references++;
        request->reused = existing;
        return OS_ERR_ALREADY_EXISTS;
    }
    for (i = 0; i < meta->permission_count; i++) permissions[i] = meta->permissions[i];
    result = os_nb_heap_quota(permissions, meta->permission_count, &quota);
    if (result != OS_OK) return result;
    if (data_bss_size > meta->ram || quota > SIZE_MAX - meta->ram)
        return OS_ERR_NO_MEMORY;
    reserved = (size_t)meta->ram + quota;
    if (loader->pool_used > loader->pool_bytes ||
        reserved > loader->pool_bytes - loader->pool_used) return OS_ERR_NO_MEMORY;
    memset(&options, 0, sizeof(options));
    options.pal = loader->pal;
    options.permissions = permissions;
    options.permission_count = meta->permission_count;
    options.heap_limit = quota;
    options.task_stack_limit = meta->ram - data_bss_size;
    options.provides_lua = meta->provides_count != 0;
    options.lua = loader->lua;
    options.user = loader->user;
    options.register_module = loader->register_module;
    options.unregister_module = loader->unregister_module;
    result = os_nb_context_create(&options, &library->context);
    if (result != OS_OK) return result;
    if (loader->populate_api != NULL)
        loader->populate_api(os_nb_context_api(library->context));
    memcpy(library->uuid, uuid, sizeof(library->uuid));
    memcpy(library->version, meta->version, sizeof(library->version));
    memcpy(library->digest, digest, sizeof(library->digest));
    library->reserved = reserved;
    library->references = 1;
    library->state = OS_NB_STARTING;
    library->next = loader->libraries;
    library->linked = true;
    loader->libraries = library;
    loader->pool_used += reserved;
    return OS_OK;
}

static int os_nb_resolve_api(const char *name, size_t len, uintptr_t *address, void *user)
{
    os_nb_request_t *request = (os_nb_request_t *)user;
    one_api_t *api = os_nb_context_api(request->library->context);
    if (api == NULL) return OS_ERR_NOT_INITIALIZED;
#define OS_NB_API_SYMBOL(symbol, field) \
    if (len == sizeof(symbol) - 1u && !memcmp(name, symbol, sizeof(symbol) - 1u)) { \
        if (api->field == NULL || sizeof(api->field) != sizeof(*address)) \
            return OS_ERR_UNSUPPORTED; \
        memcpy(address, &api->field, sizeof(*address)); \
        return OS_OK; \
    }
    OS_NB_API_SYMBOL("es_mem_alloc", mem_alloc)
    OS_NB_API_SYMBOL("es_mem_free", mem_free)
    OS_NB_API_SYMBOL("es_gpio_config", gpio_config)
    OS_NB_API_SYMBOL("es_gpio_write", gpio_write)
    OS_NB_API_SYMBOL("es_gpio_read", gpio_read)
    OS_NB_API_SYMBOL("es_i2c_write_read", i2c_write_read)
    OS_NB_API_SYMBOL("es_spi_transfer", spi_transfer)
    OS_NB_API_SYMBOL("es_uart_write", uart_write)
    OS_NB_API_SYMBOL("es_uart_read", uart_read)
    OS_NB_API_SYMBOL("es_delay_ms", delay_ms)
    OS_NB_API_SYMBOL("es_time_ms", time_ms)
    OS_NB_API_SYMBOL("es_timer_alloc", timer_alloc)
    OS_NB_API_SYMBOL("es_http_request", http_request)
    OS_NB_API_SYMBOL("es_mqtt_publish", mqtt_publish)
    OS_NB_API_SYMBOL("es_task_spawn", task_spawn)
    OS_NB_API_SYMBOL("es_lua_register_module", lua_register_module)
    OS_NB_API_SYMBOL("es_lua_unregister_module", lua_unregister_module)
    OS_NB_API_SYMBOL("es_log", log)
    OS_NB_API_SYMBOL("es_lua_gettop", lua_gettop)
    OS_NB_API_SYMBOL("es_lua_settop", lua_settop)
    OS_NB_API_SYMBOL("es_lua_checkstack", lua_checkstack)
    OS_NB_API_SYMBOL("es_lua_type", lua_type)
    OS_NB_API_SYMBOL("es_lua_toboolean", lua_toboolean)
    OS_NB_API_SYMBOL("es_lua_tointegerx", lua_tointegerx)
    OS_NB_API_SYMBOL("es_lua_tonumberx", lua_tonumberx)
    OS_NB_API_SYMBOL("es_lua_tolstring", lua_tolstring)
    OS_NB_API_SYMBOL("es_lua_pushnil", lua_pushnil)
    OS_NB_API_SYMBOL("es_lua_pushboolean", lua_pushboolean)
    OS_NB_API_SYMBOL("es_lua_pushinteger", lua_pushinteger)
    OS_NB_API_SYMBOL("es_lua_pushnumber", lua_pushnumber)
    OS_NB_API_SYMBOL("es_lua_pushlstring", lua_pushlstring)
    OS_NB_API_SYMBOL("es_lua_createtable", lua_createtable)
    OS_NB_API_SYMBOL("es_lua_getfield", lua_getfield)
    OS_NB_API_SYMBOL("es_lua_setfield", lua_setfield)
    OS_NB_API_SYMBOL("es_lua_error", lua_error)
    OS_NB_API_SYMBOL("es_task_stop_requested", task_stop_requested)
#undef OS_NB_API_SYMBOL
    return OS_ERR_UNRESOLVED_SYM;
}

static os_err_t os_nb_cleanup_library(os_nb_library_t *library, uint32_t timeout_ms)
{
    os_nb_loader_t *loader = library->loader;
    const os_pal_t *pal = loader->pal;
    os_nb_library_t **link;
    os_err_t result;
    library->state = OS_NB_UNLOADING;
    if (library->context != NULL) {
        if (library->restore_pending) {
            result = os_nb_context_restore(library->context, library->restore_target);
            if (result != OS_OK) return result;
            library->restore_pending = false;
        }
        os_nb_context_begin_unload(library->context);
        if (library->entry_called && !library->unload_called) {
            if (library->unload != NULL) {
                void *previous;
                result = os_nb_context_enter(library->context, &previous);
                if (result != OS_OK) return result;
                library->unload_called = true;
                library->unload();
                result = os_nb_context_restore(library->context, previous);
                if (result != OS_OK) {
                    library->restore_pending = true;
                    library->restore_target = previous;
                    return result;
                }
            } else {
                library->unload_called = true;
            }
        }
        result = os_nb_context_destroy(library->context, timeout_ms);
        if (result != OS_OK) return result;
        library->context = NULL;
    }
    os_nb_image_close(library->image);
    if (library->linked) {
        for (link = &loader->libraries; *link != NULL; link = &(*link)->next) {
            if (*link == library) {
                *link = library->next;
                break;
            }
        }
        loader->pool_used -= library->reserved;
    }
    if (library->args != NULL) pal->mem_free(library->args);
    pal->mem_free(library);
    return OS_OK;
}

os_err_t os_nb_loader_create(const os_nb_loader_options_t *options, os_nb_loader_t **out)
{
    os_nb_loader_t *loader;
    if (out != NULL) *out = NULL;
    if (options == NULL || out == NULL || options->pal == NULL ||
        options->pal->mem_alloc == NULL || options->pal->mem_free == NULL ||
        options->pal->log == NULL ||
        ((options->register_module == NULL) != (options->unregister_module == NULL)))
        return OS_ERR_INVALID_ARG;
    loader = (os_nb_loader_t *)options->pal->mem_alloc(sizeof(*loader));
    if (loader == NULL) return OS_ERR_NO_MEMORY;
    memset(loader, 0, sizeof(*loader));
    loader->pal = options->pal;
    if (options->public_key != NULL) {
        memcpy(loader->public_key, options->public_key, sizeof(loader->public_key));
        loader->has_key = true;
    }
    loader->allow_unsigned = options->allow_unsigned;
    loader->pool_bytes = options->pool_bytes != 0 ? options->pool_bytes : OS_NB_DEFAULT_POOL;
    loader->lua = options->lua;
    loader->user = options->user;
    loader->register_module = options->register_module;
    loader->unregister_module = options->unregister_module;
    loader->populate_api = options->populate_api;
    *out = loader;
    return OS_OK;
}

os_err_t os_nb_loader_destroy(os_nb_loader_t *loader)
{
    if (loader == NULL) return OS_OK;
    if (loader->operating || loader->libraries != NULL) return OS_ERR_BUSY;
    loader->pal->mem_free(loader);
    return OS_OK;
}

os_err_t os_nb_load(os_nb_loader_t *loader, const uint8_t *data, size_t len,
                    const char *const *permissions, size_t permission_count,
                    const char *args, os_nb_library_t **out)
{
    os_nb_library_t *library;
    os_nb_request_t request;
    os_nb_image_options_t options;
    os_nb_entry_fn entry;
    uintptr_t address;
    os_err_t result, cleanup;
    size_t args_len = 0;
    if (out != NULL) *out = NULL;
    if (loader == NULL || data == NULL || out == NULL ||
        (permission_count != 0 && permissions == NULL)) return OS_ERR_INVALID_ARG;
    if (loader->operating) return OS_ERR_BUSY;
    if (args != NULL) {
        while (args_len <= OS_NB_MAX_ARGS && args[args_len] != '\0') args_len++;
        if (args_len > OS_NB_MAX_ARGS) return OS_ERR_LIMIT;
    }
    library = (os_nb_library_t *)loader->pal->mem_alloc(sizeof(*library));
    if (library == NULL) return OS_ERR_NO_MEMORY;
    memset(library, 0, sizeof(*library));
    library->loader = loader;
    if (args != NULL) {
        library->args = (char *)loader->pal->mem_alloc(args_len + 1);
        if (library->args == NULL) {
            loader->pal->mem_free(library);
            return OS_ERR_NO_MEMORY;
        }
        memcpy(library->args, args, args_len + 1);
    }
    request.library = library;
    request.reused = NULL;
    memset(&options, 0, sizeof(options));
    options.pal = loader->pal;
    options.public_key = loader->has_key ? loader->public_key : NULL;
    options.allow_unsigned = loader->allow_unsigned;
    options.permissions = permissions;
    options.permission_count = permission_count;
    options.pool_remaining = loader->pool_bytes;
    options.prepare = os_nb_prepare_library;
    options.resolve = os_nb_resolve_api;
    options.user = &request;
    loader->operating = true;
    result = os_nb_image_open(&options, data, len, &library->image);
    if (request.reused != NULL) {
        if (library->args != NULL) loader->pal->mem_free(library->args);
        loader->pal->mem_free(library);
        loader->operating = false;
        *out = request.reused;
        return OS_OK;
    }
    if (result == OS_OK) result = os_nb_image_symbol(library->image, "esnb_main", &address);
    if (result == OS_OK && sizeof(entry) != sizeof(address)) result = OS_ERR_UNSUPPORTED;
    if (result == OS_OK) memcpy(&entry, &address, sizeof(entry));
    if (result == OS_OK) {
        result = os_nb_image_symbol(library->image, "esnb_on_unload", &address);
        if (result == OS_ERR_NOT_FOUND) result = OS_OK;
        else if (result == OS_OK && sizeof(library->unload) != sizeof(address))
            result = OS_ERR_UNSUPPORTED;
        else if (result == OS_OK) memcpy(&library->unload, &address, sizeof(library->unload));
    }
    if (result == OS_OK) {
        void *previous;
        result = os_nb_context_enter(library->context, &previous);
        if (result == OS_OK) {
            int entry_result;
            library->entry_called = true;
            entry_result = entry(os_nb_context_api(library->context), library->args);
            result = os_nb_context_restore(library->context, previous);
            if (result != OS_OK) {
                library->restore_pending = true;
                library->restore_target = previous;
            } else if (entry_result != OS_OK) {
                loader->pal->log(3, "OneNB", "Native entry failed (%d)", entry_result);
                result = OS_ERR_NATIVE;
            }
        }
    }
    if (result == OS_OK) {
        library->state = OS_NB_RUNNING;
        *out = library;
    } else {
        cleanup = os_nb_cleanup_library(library, 0);
        if (cleanup != OS_OK) {
            loader->pal->log(3, "OneNB", "Load failed (%d); cleanup pending (%d)",
                             (int)result, (int)cleanup);
            *out = library;
            result = OS_ERR_BUSY;
        }
    }
    loader->operating = false;
    return result;
}

os_err_t os_nb_retain(os_nb_library_t *library)
{
    if (library == NULL) return OS_ERR_INVALID_ARG;
    if (library->loader->operating || library->state != OS_NB_RUNNING) return OS_ERR_BUSY;
    if (library->references == UINT_MAX) return OS_ERR_LIMIT;
    library->references++;
    return OS_OK;
}

os_err_t os_nb_release(os_nb_library_t *library, uint32_t timeout_ms)
{
    os_nb_loader_t *loader;
    os_err_t result;
    if (library == NULL) return OS_ERR_INVALID_ARG;
    loader = library->loader;
    if (loader->operating || library->state == OS_NB_STARTING) return OS_ERR_BUSY;
    if (library->state == OS_NB_RUNNING && library->references > 1) {
        library->references--;
        return OS_OK;
    }
    loader->operating = true;
    result = os_nb_cleanup_library(library, timeout_ms);
    loader->operating = false;
    return result;
}

os_err_t os_nb_symbol(os_nb_library_t *library, const char *name, uintptr_t *address)
{
    if (library == NULL || name == NULL || address == NULL) return OS_ERR_INVALID_ARG;
    *address = 0;
    if (library->loader->operating || library->state != OS_NB_RUNNING) return OS_ERR_BUSY;
    return os_nb_image_symbol(library->image, name, address);
}

os_err_t os_nb_poll(os_nb_loader_t *loader)
{
    os_nb_library_t *library;
    os_err_t result = OS_OK;
    if (loader == NULL) return OS_ERR_INVALID_ARG;
    if (loader->operating) return OS_ERR_BUSY;
    loader->operating = true;
    for (library = loader->libraries; library != NULL; library = library->next) {
        if (library->state != OS_NB_RUNNING) { result = OS_ERR_BUSY; break; }
        result = os_nb_context_poll(library->context);
        if (result != OS_OK) break;
    }
    loader->operating = false;
    return result;
}
