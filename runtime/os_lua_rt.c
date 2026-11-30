#include "os_lua_internal.h"
#include "one_api.h"
#include "os_manifest.h"

#include <stdio.h>
#include <stddef.h>
#include <string.h>

#define OS_RT_DEFAULT_HEAP (96u * 1024u)
#define OS_RT_FILE_LIMIT (64u * 1024u)
#define OS_RT_NATIVE_FILE_LIMIT (4u * 1024u * 1024u)

typedef char os_lua_integer_size_check[sizeof(lua_Integer) == sizeof(int32_t) ? 1 : -1];
typedef char os_lua_number_size_check[sizeof(lua_Number) == sizeof(float) ? 1 : -1];

static void *os_lua_alloc(void *user, void *ptr, size_t old_size, size_t new_size)
{
    os_lua_rt_t *rt = (os_lua_rt_t *)user;
    void *next;
    size_t previous = ptr != NULL ? old_size : 0;
    size_t remaining;
    if (previous > rt->heap_used) return NULL;
    remaining = rt->heap_used - previous;
    if (new_size == 0) {
        rt->pal->mem_free(ptr);
        rt->heap_used = remaining;
        return NULL;
    }
    if (remaining > rt->heap_limit || new_size > rt->heap_limit - remaining)
        return NULL;
    next = rt->pal->mem_alloc(new_size);
    if (next == NULL) return NULL;
    if (ptr != NULL) {
        memcpy(next, ptr, previous < new_size ? previous : new_size);
        rt->pal->mem_free(ptr);
    }
    rt->heap_used = remaining + new_size;
    return next;
}

static int os_lua_traceback(lua_State *lua)
{
    const char *message = lua_tostring(lua, 1);
    luaL_traceback(lua, lua, message != NULL ? message : "Lua error", 1);
    return 1;
}

void os_lua_set_error(os_lua_rt_t *rt, const char *message)
{
    const char *text = message != NULL ? message : "Lua error";
    if (!rt->failed) snprintf(rt->error, sizeof(rt->error), "%s", text);
    rt->failed = true;
    rt->pal->log(3, "OneRT", "%s", text);
}

int os_lua_pcall(os_lua_rt_t *rt, int args, int results)
{
    lua_State *lua = rt->lua;
    int function = lua_gettop(lua) - args;
    int result;
    lua_pushcfunction(lua, os_lua_traceback);
    lua_insert(lua, function);
    result = lua_pcall(lua, args, results, function);
    lua_remove(lua, function);
    if (result != LUA_OK) {
        os_lua_set_error(rt, lua_tostring(lua, -1));
        lua_pop(lua, 1);
    }
    return result;
}

os_err_t os_lua_read_file(os_lua_rt_t *rt, const char *path, size_t limit,
                           uint8_t **data, size_t *len)
{
    void *file = NULL;
    uint8_t *buffer = NULL;
    size_t used = 0, capacity = 0;
    os_err_t result = OS_OK;
    int opened = rt->pal->fs_open_read(path, &file);
    if (opened != OS_OK) return (os_err_t)opened;
    for (;;) {
        size_t count = 0;
        if (used == capacity) {
            size_t next = capacity == 0 ? 1024 : capacity * 2;
            uint8_t *grown;
            if (next > limit + 1) next = limit + 1;
            if (next <= capacity) { result = OS_ERR_LIMIT; break; }
            grown = (uint8_t *)rt->pal->mem_alloc(next);
            if (grown == NULL) { result = OS_ERR_NO_MEMORY; break; }
            if (buffer != NULL) {
                memcpy(grown, buffer, used);
                rt->pal->mem_free(buffer);
            }
            buffer = grown;
            capacity = next;
        }
        if (rt->pal->fs_read_chunk(file, buffer + used, capacity - used, &count) != OS_OK) {
            result = OS_ERR_IO;
            break;
        }
        if (count == 0) break;
        used += count;
        if (used > limit) { result = OS_ERR_LIMIT; break; }
    }
    if (rt->pal->fs_close_read(file) != OS_OK && result == OS_OK) result = OS_ERR_IO;
    if (result != OS_OK) {
        rt->pal->mem_free(buffer);
        return result;
    }
    *data = buffer;
    *len = used;
    return OS_OK;
}

typedef enum {
    OS_LUA_START,
    OS_LUA_LOOP,
    OS_LUA_TOUCH,
    OS_LUA_KEY,
    OS_LUA_STOP
} os_lua_event_t;

typedef struct {
    os_lua_rt_t *rt;
    os_lua_event_t event;
    uint32_t dt;
    int x;
    int y;
    const char *text;
} os_lua_call_t;

static int os_lua_dispatch(lua_State *lua)
{
    static const char *const names[] = { "onStart", "onLoop", "onTouch", "onKey", "onStop" };
    os_lua_call_t *call = (os_lua_call_t *)lua_touserdata(lua, 1);
    const char *name = names[call->event];
    int args = 1;
    lua_rawgeti(lua, LUA_REGISTRYINDEX, call->rt->app_ref);
    lua_getfield(lua, -1, name);
    if (lua_isnil(lua, -1)) return 0;
    if (!lua_isfunction(lua, -1))
        return luaL_error(lua, "Lifecycle field '%s' must be a function", name);
    lua_pushvalue(lua, -2);
    lua_remove(lua, -3);
    if (call->event == OS_LUA_START) {
        lua_newtable(lua);
        lua_pushstring(lua, call->rt->id);
        lua_setfield(lua, -2, "id");
        args++;
    } else if (call->event == OS_LUA_LOOP) {
        lua_pushinteger(lua, (lua_Integer)call->dt);
        args++;
    } else if (call->event == OS_LUA_TOUCH) {
        lua_pushinteger(lua, call->x);
        lua_pushinteger(lua, call->y);
        lua_pushstring(lua, call->text);
        args += 3;
    } else if (call->event == OS_LUA_KEY) {
        lua_pushstring(lua, call->text);
        args++;
    }
    lua_call(lua, args, 0);
    return 0;
}

static int os_lua_call(os_lua_rt_t *rt, os_lua_event_t event, uint32_t dt,
                       int x, int y, const char *text)
{
    os_lua_call_t call = { rt, event, dt, x, y, text };
    lua_pushcfunction(rt->lua, os_lua_dispatch);
    lua_pushlightuserdata(rt->lua, &call);
    return os_lua_pcall(rt, 1, 0);
}

static int os_lua_save_app(lua_State *lua)
{
    os_lua_rt_t *rt = (os_lua_rt_t *)lua_touserdata(lua, 1);
    lua_pushvalue(lua, 2);
    rt->app_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    return 0;
}

static void os_lua_open_safe_libraries(lua_State *lua)
{
    luaL_requiref(lua, "_G", luaopen_base, 1); lua_pop(lua, 1);
    luaL_requiref(lua, LUA_MATHLIBNAME, luaopen_math, 1); lua_pop(lua, 1);
    luaL_requiref(lua, LUA_STRLIBNAME, luaopen_string, 1); lua_pop(lua, 1);
    luaL_requiref(lua, LUA_TABLIBNAME, luaopen_table, 1); lua_pop(lua, 1);
    lua_pushnil(lua); lua_setglobal(lua, "dofile");
    lua_pushnil(lua); lua_setglobal(lua, "loadfile");
}

static int os_lua_setup(lua_State *lua)
{
    os_lua_rt_t *rt = (os_lua_rt_t *)lua_touserdata(lua, 1);
    os_lua_open_safe_libraries(lua);
    os_lua_register_api(rt);
    return 0;
}

os_lua_rt_t *os_rt_create(const os_pal_t *pal, lv_obj_t *screen, size_t heap_limit)
{
    os_lua_rt_t *rt;
    if (pal == NULL || screen == NULL || pal->mem_alloc == NULL || pal->mem_free == NULL ||
        pal->fs_open_read == NULL || pal->fs_read_chunk == NULL ||
        pal->fs_close_read == NULL || pal->fs_exists == NULL || pal->fs_list == NULL ||
        pal->arch == NULL || pal->mutex_create == NULL ||
        pal->mutex_lock == NULL || pal->mutex_unlock == NULL ||
        pal->mutex_destroy == NULL || pal->log == NULL)
        return NULL;
    rt = (os_lua_rt_t *)pal->mem_alloc(sizeof(*rt));
    if (rt == NULL) return NULL;
    memset(rt, 0, sizeof(*rt));
    rt->pal = pal;
    rt->screen = screen;
    rt->heap_limit = heap_limit != 0 ? heap_limit : OS_RT_DEFAULT_HEAP;
    rt->app_ref = LUA_NOREF;
    rt->mutex = pal->mutex_create();
    if (rt->mutex == NULL) {
        pal->mem_free(rt);
        return NULL;
    }
    return rt;
}

os_err_t os_rt_configure_native(os_lua_rt_t *rt, const uint8_t public_key[32],
                                bool allow_unsigned, size_t pool_bytes)
{
    if (rt == NULL) return OS_ERR_INVALID_ARG;
    if (rt->running || rt->lua != NULL || rt->native_loader != NULL) return OS_ERR_BUSY;
    rt->native_has_key = public_key != NULL;
    if (public_key != NULL) memcpy(rt->native_key, public_key, sizeof(rt->native_key));
    else memset(rt->native_key, 0, sizeof(rt->native_key));
    rt->native_allow_unsigned = allow_unsigned;
    rt->native_pool_bytes = pool_bytes;
    return OS_OK;
}

typedef struct os_rt_native_file {
    struct os_rt_native_file *next;
    char name[1];
} os_rt_native_file_t;

typedef struct {
    os_lua_rt_t *rt;
    os_rt_native_file_t *files;
    size_t count;
} os_rt_native_list_t;

static int os_rt_native_entry(const char *name, bool is_dir, void *user)
{
    os_rt_native_list_t *list = (os_rt_native_list_t *)user;
    os_rt_native_file_t *entry, **link;
    size_t len;
    if (name == NULL) return OS_ERR_INVALID_ARG;
    len = strlen(name);
    if (is_dir || len < 6 || strcmp(name + len - 6, ".onenb")) return OS_OK;
    if (!os_manifest_valid_path(name) || strchr(name, '/') != NULL) return OS_ERR_BAD_FORMAT;
    if (list->count >= OS_RT_MAX_NATIVE_LIBS) return OS_ERR_LIMIT;
    entry = (os_rt_native_file_t *)list->rt->pal->mem_alloc(
        offsetof(os_rt_native_file_t, name) + len + 1);
    if (entry == NULL) return OS_ERR_NO_MEMORY;
    memcpy(entry->name, name, len + 1);
    for (link = &list->files; *link != NULL && strcmp((*link)->name, name) < 0;
         link = &(*link)->next) {}
    entry->next = *link;
    *link = entry;
    list->count++;
    return OS_OK;
}

static int os_rt_native_register(void *user, const char *name, const one_lua_module_t *module)
{
    return os_rt_register_owned_module((os_lua_rt_t *)user, name, module);
}

static int os_rt_native_unregister(void *user, const char *name)
{
    return os_rt_unregister_owned_module((os_lua_rt_t *)user, name);
}

static os_err_t os_rt_load_native(os_lua_rt_t *rt)
{
    char directory[OS_PATH_SIZE], path[OS_PATH_SIZE];
    const char *permissions[OS_MAX_PERMISSIONS];
    os_rt_native_list_t list = { rt, NULL, 0 };
    os_rt_native_file_t *file;
    os_nb_loader_options_t options;
    os_err_t result = OS_OK;
    size_t i;
    int status = snprintf(directory, sizeof(directory), "/store/apps/%s/libs/%s",
                          rt->id, rt->pal->arch);
    if (status < 0 || (size_t)status >= sizeof(directory)) return OS_ERR_LIMIT;
    if (!rt->pal->fs_exists(directory)) return OS_OK;
    status = rt->pal->fs_list(directory, os_rt_native_entry, &list);
    if (status != OS_OK) result = status < OS_OK ? (os_err_t)status : OS_ERR_IO;
    if (result == OS_OK && list.count != 0) {
        memset(&options, 0, sizeof(options));
        options.pal = rt->pal;
        options.public_key = rt->native_has_key ? rt->native_key : NULL;
        options.allow_unsigned = rt->native_allow_unsigned;
        options.pool_bytes = rt->native_pool_bytes;
        options.lua = rt->lua;
        options.user = rt;
        options.register_module = os_rt_native_register;
        options.unregister_module = os_rt_native_unregister;
        options.populate_api = os_lua_populate_native_api;
        result = os_nb_loader_create(&options, &rt->native_loader);
    }
    for (i = 0; i < rt->native_permission_count; i++)
        permissions[i] = rt->native_permissions[i];
    for (file = list.files; file != NULL && result == OS_OK; file = file->next) {
        uint8_t *bytes = NULL;
        size_t len = 0;
        os_nb_library_t *library = NULL;
        status = snprintf(path, sizeof(path), "%s/%s", directory, file->name);
        if (status < 0 || (size_t)status >= sizeof(path)) {
            result = OS_ERR_LIMIT;
            break;
        }
        result = os_lua_read_file(rt, path, OS_RT_NATIVE_FILE_LIMIT, &bytes, &len);
        if (result == OS_OK)
            result = os_nb_load(rt->native_loader, bytes, len, permissions,
                                rt->native_permission_count, NULL, &library);
        rt->pal->mem_free(bytes);
        if (library != NULL) rt->native_libraries[rt->native_library_count++] = library;
    }
    while ((file = list.files) != NULL) {
        list.files = file->next;
        rt->pal->mem_free(file);
    }
    return result;
}

static os_err_t os_rt_manifest(os_lua_rt_t *rt)
{
    char path[OS_PATH_SIZE];
    size_t i;
    os_app_detail_t *detail;
    os_err_t result;
    snprintf(path, sizeof(path), "/store/apps/%s/manifest.json", rt->id);
    detail = (os_app_detail_t *)rt->pal->mem_alloc(sizeof(*detail));
    if (detail == NULL) return OS_ERR_NO_MEMORY;
    result = os_manifest_read_package_file(rt->pal, path, detail);
    if (result == OS_OK && strcmp(detail->info.id, rt->id) != 0)
        result = OS_ERR_MANIFEST_INVALID;
    rt->allow_net = false;
    rt->allow_adc = false;
    rt->native_permission_count = 0;
    if (result == OS_OK) {
        for (i = 0; i < detail->permission_count; i++) {
            if (strcmp(detail->permissions[i], "net") == 0) rt->allow_net = true;
            if (strcmp(detail->permissions[i], "adc") == 0) rt->allow_adc = true;
            memcpy(rt->native_permissions[i], detail->permissions[i],
                   sizeof(rt->native_permissions[i]));
        }
        rt->native_permission_count = detail->permission_count;
        for (i = 0; i < detail->dep_count; i++)
            if (!detail->deps[i].optional) { result = OS_ERR_DEPENDENCY; break; }
    }
    rt->pal->mem_free(detail);
    return result;
}

static os_err_t os_rt_start_abort(os_lua_rt_t *rt, os_err_t error)
{
    os_err_t stopped = os_rt_stop(rt);
    if (stopped == OS_OK) return error;
    rt->pal->log(3, "OneRT", "Startup cleanup failed: %s (%d)",
                 os_error_string(stopped), (int)stopped);
    return OS_ERR_BUSY;
}

os_err_t os_rt_start(os_lua_rt_t *rt, const char *id)
{
    char path[OS_PATH_SIZE];
    char chunk[OS_PATH_SIZE + 2];
    uint8_t *source = NULL;
    size_t len = 0;
    os_err_t result;
    int status;
    if (rt == NULL || !os_manifest_valid_id(id)) return OS_ERR_INVALID_ARG;
    if (rt->running || rt->lua != NULL) return OS_ERR_BUSY;
    rt->error[0] = '\0';
    rt->failed = false;
    snprintf(rt->id, sizeof(rt->id), "%s", id);
    result = os_rt_manifest(rt);
    if (result != OS_OK) {
        snprintf(rt->error, sizeof(rt->error), "Cannot load app manifest: %s", os_error_string(result));
        return result;
    }
    snprintf(path, sizeof(path), "/store/apps/%s/app.lua", id);
    result = os_lua_read_file(rt, path, OS_RT_FILE_LIMIT, &source, &len);
    if (result != OS_OK) {
        snprintf(rt->error, sizeof(rt->error), "Cannot load app.lua: %s", os_error_string(result));
        return result;
    }
    rt->lua = lua_newstate(os_lua_alloc, rt);
    if (rt->lua == NULL) {
        rt->pal->mem_free(source);
        snprintf(rt->error, sizeof(rt->error), "Cannot allocate Lua state");
        return OS_ERR_NO_MEMORY;
    }
    rt->root = lv_obj_create(rt->screen);
    if (rt->root == NULL) {
        rt->pal->mem_free(source);
        snprintf(rt->error, sizeof(rt->error), "Cannot allocate app screen");
        return os_rt_start_abort(rt, OS_ERR_NO_MEMORY);
    }
    lv_obj_set_size(rt->root, lv_pct(100), lv_pct(100));
    lv_obj_set_pos(rt->root, 0, 0);
    lv_obj_set_style_pad_all(rt->root, 0, 0);
    lv_obj_clear_flag(rt->root, LV_OBJ_FLAG_SCROLLABLE);
    lua_pushcfunction(rt->lua, os_lua_setup);
    lua_pushlightuserdata(rt->lua, rt);
    if (os_lua_pcall(rt, 1, 0) != LUA_OK) {
        rt->pal->mem_free(source);
        return os_rt_start_abort(rt, OS_ERR_LUA);
    }
    result = os_rt_load_native(rt);
    if (result != OS_OK) {
        rt->pal->mem_free(source);
        snprintf(rt->error, sizeof(rt->error), "Cannot load native library: %s (%d)",
                 os_error_string(result), (int)result);
        return os_rt_start_abort(rt, result);
    }
    snprintf(chunk, sizeof(chunk), "@%s", path);
    status = luaL_loadbufferx(rt->lua, (const char *)source, len, chunk, "t");
    rt->pal->mem_free(source);
    if (status != LUA_OK) {
        os_lua_set_error(rt, lua_tostring(rt->lua, -1));
        lua_pop(rt->lua, 1);
        return os_rt_start_abort(rt, OS_ERR_LUA);
    }
    if (os_lua_pcall(rt, 0, 1) != LUA_OK) {
        return os_rt_start_abort(rt, OS_ERR_LUA);
    }
    if (!lua_istable(rt->lua, -1)) {
        lua_pop(rt->lua, 1);
        os_lua_set_error(rt, "app.lua must return a lifecycle table");
        return os_rt_start_abort(rt, OS_ERR_LUA);
    }
    lua_pushcfunction(rt->lua, os_lua_save_app);
    lua_pushlightuserdata(rt->lua, rt);
    lua_pushvalue(rt->lua, -3);
    if (os_lua_pcall(rt, 2, 0) != LUA_OK) {
        return os_rt_start_abort(rt, OS_ERR_LUA);
    }
    lua_pop(rt->lua, 1);
    rt->running = true;
    if (os_lua_call(rt, OS_LUA_START, 0, 0, 0, NULL) != LUA_OK) {
        return os_rt_start_abort(rt, OS_ERR_LUA);
    }
    return OS_OK;
}

os_err_t os_rt_stop(os_lua_rt_t *rt)
{
    os_err_t result;
    if (rt == NULL) return OS_ERR_INVALID_ARG;
    if (rt->lua != NULL && rt->running)
        (void)os_lua_call(rt, OS_LUA_STOP, 0, 0, 0, NULL);
    rt->running = false;
    os_lua_net_clear(rt);
    while (rt->native_library_count != 0) {
        size_t index = rt->native_library_count - 1;
        result = os_nb_release(rt->native_libraries[index], 50);
        if (result != OS_OK) {
            rt->pal->log(3, "OneRT", "Native unload failed (%d)", (int)result);
            return result;
        }
        rt->native_libraries[index] = NULL;
        rt->native_library_count--;
    }
    result = os_nb_loader_destroy(rt->native_loader);
    if (result != OS_OK) return result;
    rt->native_loader = NULL;
    if (rt->lua != NULL) {
        os_lua_timers_clear(rt);
        if (rt->root != NULL) { lv_obj_del(rt->root); rt->root = NULL; }
        lua_close(rt->lua);
        rt->lua = NULL;
    }
    rt->app_ref = LUA_NOREF;
    rt->heap_used = 0;
    rt->time_ms = 0;
    return OS_OK;
}

os_err_t os_rt_destroy(os_lua_rt_t *rt)
{
    const os_pal_t *pal;
    os_err_t result;
    if (rt == NULL) return OS_OK;
    pal = rt->pal;
    result = os_rt_stop(rt);
    if (result != OS_OK) return result;
    pal->mutex_destroy(rt->mutex);
    pal->mem_free(rt);
    return OS_OK;
}

void os_rt_loop(os_lua_rt_t *rt, uint32_t dt_ms)
{
    os_err_t result;
    if (rt == NULL || !rt->running || rt->failed) return;
    rt->time_ms += dt_ms;
    if (rt->native_loader != NULL) {
        result = os_nb_poll(rt->native_loader);
        if (result != OS_OK) {
            char message[96];
            snprintf(message, sizeof(message), "Native poll failed: %s (%d)",
                     os_error_string(result), (int)result);
            os_lua_set_error(rt, message);
            return;
        }
    }
    os_lua_net_poll(rt);
    if (rt->failed) return;
    os_lua_timers_poll(rt);
    if (rt->failed) return;
    (void)os_lua_call(rt, OS_LUA_LOOP, dt_ms, 0, 0, NULL);
}

void os_rt_touch(os_lua_rt_t *rt, int x, int y, const char *event)
{
    if (rt == NULL || !rt->running || rt->failed || event == NULL) return;
    (void)os_lua_call(rt, OS_LUA_TOUCH, 0, x, y, event);
}

void os_rt_key(os_lua_rt_t *rt, const char *key)
{
    if (rt == NULL || !rt->running || rt->failed || key == NULL) return;
    (void)os_lua_call(rt, OS_LUA_KEY, 0, 0, 0, key);
}

bool os_rt_running(const os_lua_rt_t *rt) { return rt != NULL && rt->running; }
const char *os_rt_error(const os_lua_rt_t *rt) { return rt != NULL ? rt->error : "Invalid runtime"; }
const char *os_rt_app_id(const os_lua_rt_t *rt) { return rt != NULL ? rt->id : ""; }

typedef struct {
    const char *name;
    const one_lua_module_t *module;
    size_t count;
    const os_pal_t *pal;
    void *context;
    bool owned;
    os_err_t result;
} os_lua_module_registration_t;

typedef struct {
    bool active;
    bool owned;
    const os_pal_t *pal;
    void *context;
} os_lua_native_owner_t;

static int os_lua_native_invoke(lua_State *lua)
{
    one_lua_func_t *func = (one_lua_func_t *)lua_touserdata(lua, lua_upvalueindex(1));
    return (*func)(lua);
}

static int os_lua_native_dispatch(lua_State *lua)
{
    os_lua_native_owner_t *owner =
        (os_lua_native_owner_t *)lua_touserdata(lua, lua_upvalueindex(1));
    void *previous;
    int arguments = lua_gettop(lua), status, restored;
    if (!owner->active) return luaL_error(lua, "native module has been unloaded");
    lua_pushvalue(lua, lua_upvalueindex(2));
    lua_pushcclosure(lua, os_lua_native_invoke, 1);
    lua_insert(lua, 1);
    previous = owner->pal->thread_context_get();
    status = owner->pal->thread_context_set(owner->context);
    if (status != OS_OK) return luaL_error(lua, "native context setup failed: %d", status);
    if (owner->owned) {
        status = os_nb_context_lua_begin(lua);
        if (status != OS_OK) {
            restored = owner->pal->thread_context_set(previous);
            if (restored != OS_OK)
                return luaL_error(lua, "native context restoration failed: %d", restored);
            return luaL_error(lua, "native Lua context denied: %d", status);
        }
    }
    status = lua_pcall(lua, arguments, LUA_MULTRET, 0);
    if (owner->owned) os_nb_context_lua_end();
    restored = owner->pal->thread_context_set(previous);
    if (restored != OS_OK)
        return luaL_error(lua, "native context restoration failed: %d", restored);
    if (status != LUA_OK) return lua_error(lua);
    return lua_gettop(lua);
}

static void os_lua_revoke_native(lua_State *lua, int entry, const char *name)
{
    os_lua_native_owner_t *owner;
    int loaded;
    bool cached;
    entry = lua_absindex(lua, entry);
    lua_rawgeti(lua, entry, 2);
    owner = (os_lua_native_owner_t *)lua_touserdata(lua, -1);
    if (owner == NULL) luaL_error(lua, "invalid native module state");
    owner->active = false;
    lua_getfield(lua, LUA_REGISTRYINDEX, "OneRT.loaded");
    loaded = lua_gettop(lua);
    lua_getfield(lua, loaded, name);
    lua_rawgeti(lua, entry, 1);
    cached = lua_rawequal(lua, -1, -2) != 0;
    lua_pop(lua, 2);
    if (cached) {
        lua_pushnil(lua);
        lua_setfield(lua, loaded, name);
    }
    lua_pop(lua, 2);
}

static int os_lua_register_native(lua_State *lua)
{
    os_lua_module_registration_t *registration =
        (os_lua_module_registration_t *)lua_touserdata(lua, 1);
    os_lua_native_owner_t *owner;
    int modules, previous, entry, module, owner_index;
    size_t i;
    lua_getfield(lua, LUA_REGISTRYINDEX, "OneRT.modules");
    modules = lua_gettop(lua);
    lua_getfield(lua, modules, registration->name);
    previous = lua_gettop(lua);
    if (registration->owned && lua_istable(lua, previous)) {
        lua_rawgeti(lua, previous, 2);
        owner = (os_lua_native_owner_t *)lua_touserdata(lua, -1);
        if (owner == NULL) return luaL_error(lua, "invalid native module state");
        if (owner->context != registration->context) {
            registration->result = OS_ERR_ALREADY_EXISTS;
            return 0;
        }
        lua_pop(lua, 1);
    }
    lua_newtable(lua);
    entry = lua_gettop(lua);
    lua_newtable(lua);
    module = lua_gettop(lua);
    owner = (os_lua_native_owner_t *)lua_newuserdata(lua, sizeof(*owner));
    owner->active = true;
    owner->owned = registration->owned;
    owner->pal = registration->pal;
    owner->context = registration->context;
    owner_index = lua_gettop(lua);
    for (i = 0; i < registration->count; i++) {
        one_lua_func_t *func;
        lua_pushvalue(lua, owner_index);
        func = (one_lua_func_t *)lua_newuserdata(lua, sizeof(*func));
        *func = registration->module[i].func;
        lua_pushcclosure(lua, os_lua_native_dispatch, 2);
        lua_setfield(lua, module, registration->module[i].name);
    }
    lua_pushvalue(lua, module);
    lua_rawseti(lua, entry, 1);
    lua_pushvalue(lua, owner_index);
    lua_rawseti(lua, entry, 2);
    if (lua_istable(lua, previous))
        os_lua_revoke_native(lua, previous, registration->name);
    lua_pushvalue(lua, entry);
    lua_setfield(lua, modules, registration->name);
    return 0;
}

static int os_lua_unregister_native(lua_State *lua)
{
    os_lua_module_registration_t *registration =
        (os_lua_module_registration_t *)lua_touserdata(lua, 1);
    const char *name = registration->name;
    lua_getfield(lua, LUA_REGISTRYINDEX, "OneRT.modules");
    lua_getfield(lua, -1, name);
    if (lua_istable(lua, -1)) {
        if (registration->owned) {
            os_lua_native_owner_t *owner;
            lua_rawgeti(lua, -1, 2);
            owner = (os_lua_native_owner_t *)lua_touserdata(lua, -1);
            if (owner == NULL) return luaL_error(lua, "invalid native module state");
            if (owner->context != registration->context) {
                registration->result = OS_ERR_PERMISSION;
                return 0;
            }
            lua_pop(lua, 1);
        }
        os_lua_revoke_native(lua, -1, name);
        lua_pop(lua, 1);
        lua_pushnil(lua);
        lua_setfield(lua, -2, name);
    }
    return 0;
}

static os_err_t os_rt_register_module_impl(os_lua_rt_t *rt, const char *name,
                                           const one_lua_module_t *module, bool owned)
{
    size_t i;
    os_lua_module_registration_t registration = {0};
    if (rt == NULL || rt->lua == NULL || name == NULL || module == NULL)
        return OS_ERR_INVALID_ARG;
    if (!ONENB_CALL_SUPPORTED || rt->pal->thread_context_get == NULL ||
        rt->pal->thread_context_set == NULL) return OS_ERR_UNSUPPORTED;
    for (i = 0; i < 128 && module[i].name != NULL; i++)
        if (module[i].func == NULL) return OS_ERR_INVALID_ARG;
    if (i == 128) return OS_ERR_LIMIT;
    registration.name = name;
    registration.module = module;
    registration.count = i;
    registration.pal = rt->pal;
    registration.context = rt->pal->thread_context_get();
    registration.owned = owned;
    if (owned && registration.context == NULL) return OS_ERR_NOT_INITIALIZED;
    lua_pushcfunction(rt->lua, os_lua_register_native);
    lua_pushlightuserdata(rt->lua, &registration);
    return os_lua_pcall(rt, 1, 0) == LUA_OK ? registration.result : OS_ERR_LUA;
}

os_err_t os_rt_register_module(os_lua_rt_t *rt, const char *name,
                               const one_lua_module_t *module)
{
    return os_rt_register_module_impl(rt, name, module, false);
}

os_err_t os_rt_register_owned_module(os_lua_rt_t *rt, const char *name,
                                     const one_lua_module_t *module)
{
    return os_rt_register_module_impl(rt, name, module, true);
}

static os_err_t os_rt_unregister_module_impl(os_lua_rt_t *rt, const char *name, bool owned)
{
    os_lua_module_registration_t registration = {0};
    if (rt == NULL || rt->lua == NULL || name == NULL) return OS_ERR_INVALID_ARG;
    registration.name = name;
    registration.owned = owned;
    if (owned) {
        if (rt->pal->thread_context_get == NULL) return OS_ERR_UNSUPPORTED;
        registration.context = rt->pal->thread_context_get();
        if (registration.context == NULL) return OS_ERR_NOT_INITIALIZED;
    }
    lua_pushcfunction(rt->lua, os_lua_unregister_native);
    lua_pushlightuserdata(rt->lua, &registration);
    return os_lua_pcall(rt, 1, 0) == LUA_OK ? registration.result : OS_ERR_LUA;
}

os_err_t os_rt_unregister_module(os_lua_rt_t *rt, const char *name)
{
    return os_rt_unregister_module_impl(rt, name, false);
}

os_err_t os_rt_unregister_owned_module(os_lua_rt_t *rt, const char *name)
{
    return os_rt_unregister_module_impl(rt, name, true);
}

static int ONENB_CALL os_lua_native_gettop(lua_State *lua)
{
    return os_nb_context_lua_access(lua) ? lua_gettop(lua) : OS_ERR_PERMISSION;
}
static void ONENB_CALL os_lua_native_settop(lua_State *lua, int index)
{
    if (os_nb_context_lua_access(lua)) lua_settop(lua, index);
}
static int ONENB_CALL os_lua_native_checkstack(lua_State *lua, int slots)
{
    return os_nb_context_lua_access(lua) && slots >= 0 && lua_checkstack(lua, slots);
}
static int ONENB_CALL os_lua_native_type(lua_State *lua, int index)
{
    return os_nb_context_lua_access(lua) ? lua_type(lua, index) : OS_ERR_PERMISSION;
}
static int ONENB_CALL os_lua_native_toboolean(lua_State *lua, int index)
{
    return os_nb_context_lua_access(lua) && lua_toboolean(lua, index);
}
static int32_t ONENB_CALL os_lua_native_tointegerx(lua_State *lua, int index, int *is_number)
{
    if (!os_nb_context_lua_access(lua)) {
        if (is_number != NULL) *is_number = 0;
        return 0;
    }
    return (int32_t)lua_tointegerx(lua, index, is_number);
}
static float ONENB_CALL os_lua_native_tonumberx(lua_State *lua, int index, int *is_number)
{
    if (!os_nb_context_lua_access(lua)) {
        if (is_number != NULL) *is_number = 0;
        return 0;
    }
    return (float)lua_tonumberx(lua, index, is_number);
}
static const char *ONENB_CALL os_lua_native_tolstring(lua_State *lua, int index, size_t *len)
{
    if (!os_nb_context_lua_access(lua)) {
        if (len != NULL) *len = 0;
        return NULL;
    }
    return lua_tolstring(lua, index, len);
}
static void ONENB_CALL os_lua_native_pushnil(lua_State *lua)
{
    if (os_nb_context_lua_access(lua)) lua_pushnil(lua);
}
static void ONENB_CALL os_lua_native_pushboolean(lua_State *lua, int value)
{
    if (os_nb_context_lua_access(lua)) lua_pushboolean(lua, value);
}
static void ONENB_CALL os_lua_native_pushinteger(lua_State *lua, int32_t value)
{
    if (os_nb_context_lua_access(lua)) lua_pushinteger(lua, (lua_Integer)value);
}
static void ONENB_CALL os_lua_native_pushnumber(lua_State *lua, float value)
{
    if (os_nb_context_lua_access(lua)) lua_pushnumber(lua, (lua_Number)value);
}
static const char *ONENB_CALL os_lua_native_pushlstring(lua_State *lua,
                                                        const char *value, size_t len)
{
    if (!os_nb_context_lua_access(lua)) return NULL;
    if (value == NULL && len != 0) luaL_error(lua, "invalid native string");
    return lua_pushlstring(lua, value != NULL ? value : "", len);
}
static void ONENB_CALL os_lua_native_createtable(lua_State *lua, int array, int records)
{
    if (!os_nb_context_lua_access(lua)) return;
    if (array < 0 || records < 0) luaL_error(lua, "invalid native table size");
    lua_createtable(lua, array, records);
}
static int ONENB_CALL os_lua_native_getfield(lua_State *lua, int index, const char *key)
{
    if (!os_nb_context_lua_access(lua)) return OS_ERR_PERMISSION;
    if (key == NULL) return luaL_error(lua, "invalid native field name");
    return lua_getfield(lua, index, key);
}
static void ONENB_CALL os_lua_native_setfield(lua_State *lua, int index, const char *key)
{
    if (!os_nb_context_lua_access(lua)) return;
    if (key == NULL) luaL_error(lua, "invalid native field name");
    lua_setfield(lua, index, key);
}
static int ONENB_CALL os_lua_native_error(lua_State *lua)
{
    return os_nb_context_lua_access(lua) ? lua_error(lua) : OS_ERR_PERMISSION;
}

void os_lua_populate_native_api(one_api_t *api)
{
    api->lua_gettop = os_lua_native_gettop;
    api->lua_settop = os_lua_native_settop;
    api->lua_checkstack = os_lua_native_checkstack;
    api->lua_type = os_lua_native_type;
    api->lua_toboolean = os_lua_native_toboolean;
    api->lua_tointegerx = os_lua_native_tointegerx;
    api->lua_tonumberx = os_lua_native_tonumberx;
    api->lua_tolstring = os_lua_native_tolstring;
    api->lua_pushnil = os_lua_native_pushnil;
    api->lua_pushboolean = os_lua_native_pushboolean;
    api->lua_pushinteger = os_lua_native_pushinteger;
    api->lua_pushnumber = os_lua_native_pushnumber;
    api->lua_pushlstring = os_lua_native_pushlstring;
    api->lua_createtable = os_lua_native_createtable;
    api->lua_getfield = os_lua_native_getfield;
    api->lua_setfield = os_lua_native_setfield;
    api->lua_error = os_lua_native_error;
}
