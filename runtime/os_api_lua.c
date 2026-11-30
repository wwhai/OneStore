#include "os_lua_internal.h"
#include "os_manifest.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#define OS_LUA_OBJECT "OneRT.object"
#define OS_LUA_FILE_LIMIT (64u * 1024u)
#define OS_LUA_NET_LIMIT (32u * 1024u)
#define OS_LUA_NET_JOBS 4

typedef struct {
    os_lua_rt_t *rt;
    lv_obj_t *object;
    lv_obj_t *text;
    int click_ref;
    uint8_t *pixels;
    lv_img_dsc_t image;
} os_lua_object_t;

struct os_lua_net_job {
    os_lua_net_job_t *next;
    os_lua_rt_t *rt;
    int callback;
    int result;
    int receive_error;
    char url[OS_PATH_SIZE];
    uint8_t *data;
    size_t size;
    size_t capacity;
};

static os_lua_rt_t *os_lua_context(lua_State *lua)
{
    return (os_lua_rt_t *)lua_touserdata(lua, lua_upvalueindex(1));
}

static void os_lua_bind(lua_State *lua, os_lua_rt_t *rt, const char *name,
                        lua_CFunction function)
{
    lua_pushlightuserdata(lua, rt);
    lua_pushcclosure(lua, function, 1);
    lua_setfield(lua, -2, name);
}

static int os_lua_io_error(lua_State *lua, os_err_t error)
{
    lua_pushnil(lua);
    lua_pushstring(lua, os_error_string(error));
    return 2;
}

static const char *os_lua_checked_path(lua_State *lua, int index)
{
    size_t len;
    const char *path = luaL_checklstring(lua, index, &len);
    if (strlen(path) != len || !os_manifest_valid_path(path))
        luaL_error(lua, "invalid relative path");
    return path;
}

static bool os_lua_app_path(os_lua_rt_t *rt, char path[OS_PATH_SIZE],
                            const char *relative, bool data)
{
    int len = snprintf(path, OS_PATH_SIZE, "/store/apps/%s/%s%s", rt->id,
                       data ? "data/" : "", relative);
    return len >= 0 && len < OS_PATH_SIZE;
}

static int os_lua_push_buffer(lua_State *lua)
{
    const char *data = (const char *)lua_touserdata(lua, 1);
    size_t len = (size_t)lua_tointeger(lua, 2);
    lua_pushlstring(lua, data, len);
    return 1;
}

static int os_lua_fs_read(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    const char *relative = os_lua_checked_path(lua, 1);
    char path[OS_PATH_SIZE];
    uint8_t *data;
    size_t len;
    os_err_t result;
    int status;
    if (!os_lua_app_path(rt, path, relative, true)) return luaL_error(lua, "path too long");
    result = os_lua_read_file(rt, path, OS_LUA_FILE_LIMIT, &data, &len);
    if (result != OS_OK) return os_lua_io_error(lua, result);
    lua_pushcfunction(lua, os_lua_push_buffer);
    lua_pushlightuserdata(lua, data);
    lua_pushinteger(lua, (lua_Integer)len);
    status = lua_pcall(lua, 2, 1, 0);
    rt->pal->mem_free(data);
    if (status != LUA_OK) return lua_error(lua);
    return 1;
}

static int os_lua_fs_write(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    const char *relative = os_lua_checked_path(lua, 1);
    size_t len;
    const char *data = luaL_checklstring(lua, 2, &len);
    char path[OS_PATH_SIZE], *p;
    if (len > OS_LUA_FILE_LIMIT) return os_lua_io_error(lua, OS_ERR_LIMIT);
    if (rt->pal->fs_write == NULL || rt->pal->fs_mkdir == NULL ||
        rt->pal->fs_exists == NULL) return os_lua_io_error(lua, OS_ERR_UNSUPPORTED);
    if (!os_lua_app_path(rt, path, relative, true)) return luaL_error(lua, "path too long");
    p = path + strlen("/store/apps/") + strlen(rt->id);
    while ((p = strchr(p + 1, '/')) != NULL) {
        *p = '\0';
        if (!rt->pal->fs_exists(path) && rt->pal->fs_mkdir(path) != OS_OK) {
            *p = '/';
            return os_lua_io_error(lua, OS_ERR_STORAGE);
        }
        *p = '/';
    }
    if (rt->pal->fs_write(path, (const uint8_t *)data, len) != OS_OK)
        return os_lua_io_error(lua, OS_ERR_STORAGE);
    lua_pushboolean(lua, 1);
    return 1;
}

static int os_lua_log_print(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    const char *message = luaL_tolstring(lua, 1, NULL);
    rt->pal->log(1, rt->id, "%s", message);
    return 0;
}

static int os_lua_adc_read(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    int millivolts, result;
    bool simulated;
    if (!rt->allow_adc) return os_lua_io_error(lua, OS_ERR_PERMISSION);
    if (rt->pal->adc_read_mv == NULL) return os_lua_io_error(lua, OS_ERR_UNSUPPORTED);
    result = rt->pal->adc_read_mv(&millivolts, &simulated);
    if (result != OS_OK) return os_lua_io_error(lua, (os_err_t)result);
    if (millivolts < 0) return os_lua_io_error(lua, OS_ERR_IO);
    lua_pushinteger(lua, millivolts);
    lua_pushboolean(lua, simulated);
    return 2;
}

static os_lua_object_t *os_lua_object(lua_State *lua, int index)
{
    os_lua_object_t *object = (os_lua_object_t *)luaL_checkudata(lua, index, OS_LUA_OBJECT);
    if (object->object == NULL) luaL_error(lua, "UI object has been destroyed");
    return object;
}

static void os_lua_ui_event(lv_event_t *event)
{
    os_lua_object_t *object = (os_lua_object_t *)lv_event_get_user_data(event);
    os_lua_rt_t *rt = object->rt;
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_DELETE) {
        lua_getfield(rt->lua, LUA_REGISTRYINDEX, "OneRT.objects");
        lua_pushnil(rt->lua);
        lua_rawsetp(rt->lua, -2, object->object);
        lua_pop(rt->lua, 1);
        object->object = NULL;
        object->text = NULL;
        if (object->click_ref != LUA_NOREF) {
            luaL_unref(rt->lua, LUA_REGISTRYINDEX, object->click_ref);
            object->click_ref = LUA_NOREF;
        }
    } else if (code == LV_EVENT_CLICKED && object->click_ref != LUA_NOREF &&
               rt->running && !rt->failed) {
        lua_rawgeti(rt->lua, LUA_REGISTRYINDEX, object->click_ref);
        (void)os_lua_pcall(rt, 0, 0);
    }
}

static int os_lua_ui_gc(lua_State *lua)
{
    os_lua_object_t *object = (os_lua_object_t *)luaL_checkudata(lua, 1, OS_LUA_OBJECT);
    if (object->object != NULL) lv_obj_del(object->object);
    if (object->pixels != NULL) {
        object->rt->pal->mem_free(object->pixels);
        object->pixels = NULL;
    }
    return 0;
}

static lv_obj_t *os_lua_ui_parent(lua_State *lua, os_lua_rt_t *rt)
{
    lv_obj_t *parent = rt->root;
    lua_getfield(lua, 1, "parent");
    if (!lua_isnil(lua, -1)) {
        os_lua_object_t *object = os_lua_object(lua, -1);
        if (object->rt != rt) luaL_error(lua, "parent belongs to another app");
        parent = object->object;
    }
    lua_pop(lua, 1);
    return parent;
}

static lua_Integer os_lua_option_int(lua_State *lua, const char *name, lua_Integer fallback)
{
    lua_Integer value;
    lua_getfield(lua, 1, name);
    value = luaL_optinteger(lua, -1, fallback);
    lua_pop(lua, 1);
    if (value < -32767 || value > 32767) luaL_error(lua, "UI coordinate out of range");
    return value;
}

static const char *os_lua_option_text(lua_State *lua)
{
    const char *text;
    lua_getfield(lua, 1, "text");
    text = luaL_optstring(lua, -1, "");
    return text;
}

static os_lua_object_t *os_lua_new_object(lua_State *lua, os_lua_rt_t *rt)
{
    os_lua_object_t *object = (os_lua_object_t *)lua_newuserdata(lua, sizeof(*object));
    memset(object, 0, sizeof(*object));
    object->rt = rt;
    object->click_ref = LUA_NOREF;
    luaL_setmetatable(lua, OS_LUA_OBJECT);
    return object;
}

static void os_lua_ui_finish(lua_State *lua, os_lua_object_t *object)
{
    lua_Integer x, y, width, height;
    if (object->object == NULL) luaL_error(lua, "cannot allocate UI object");
    x = os_lua_option_int(lua, "x", 0);
    y = os_lua_option_int(lua, "y", 0);
    width = os_lua_option_int(lua, "width", 0);
    height = os_lua_option_int(lua, "height", 0);
    if (width < 0 || height < 0) luaL_error(lua, "negative UI size");
    lv_obj_set_pos(object->object, (lv_coord_t)x, (lv_coord_t)y);
    if (width > 0) lv_obj_set_width(object->object, (lv_coord_t)width);
    if (height > 0) lv_obj_set_height(object->object, (lv_coord_t)height);
    lv_obj_add_event_cb(object->object, os_lua_ui_event, LV_EVENT_DELETE, object);
    lua_getfield(lua, LUA_REGISTRYINDEX, "OneRT.objects");
    lua_pushvalue(lua, -2);
    lua_rawsetp(lua, -2, object->object);
    lua_pop(lua, 1);
}

static int os_lua_ui_label(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    os_lua_object_t *object;
    lv_obj_t *parent;
    const char *text;
    luaL_checktype(lua, 1, LUA_TTABLE);
    parent = os_lua_ui_parent(lua, rt);
    object = os_lua_new_object(lua, rt);
    object->object = lv_label_create(parent);
    object->text = object->object;
    if (object->object == NULL) return luaL_error(lua, "cannot allocate label");
    lua_getfield(lua, 1, "monospace");
    if (lua_toboolean(lua, -1))
        lv_obj_set_style_text_font(object->object, &lv_font_unscii_16, 0);
    lua_pop(lua, 1);
    text = os_lua_option_text(lua);
    lv_label_set_text(object->text, text);
    lua_pop(lua, 1);
    os_lua_ui_finish(lua, object);
    return 1;
}

static int os_lua_ui_button(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    os_lua_object_t *object;
    lv_obj_t *parent;
    const char *text;
    luaL_checktype(lua, 1, LUA_TTABLE);
    parent = os_lua_ui_parent(lua, rt);
    object = os_lua_new_object(lua, rt);
    object->object = lv_btn_create(parent);
    if (object->object == NULL) return luaL_error(lua, "cannot allocate button");
    object->text = lv_label_create(object->object);
    if (object->text == NULL) return luaL_error(lua, "cannot allocate button label");
    text = os_lua_option_text(lua);
    lv_label_set_text(object->text, text);
    lua_pop(lua, 1);
    lv_obj_center(object->text);
    lua_getfield(lua, 1, "onClick");
    if (!lua_isnil(lua, -1)) {
        luaL_checktype(lua, -1, LUA_TFUNCTION);
        object->click_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
        lv_obj_add_event_cb(object->object, os_lua_ui_event, LV_EVENT_CLICKED, object);
    } else {
        lua_pop(lua, 1);
    }
    os_lua_ui_finish(lua, object);
    return 1;
}

static int os_lua_ui_container(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    os_lua_object_t *object;
    lv_obj_t *parent;
    luaL_checktype(lua, 1, LUA_TTABLE);
    parent = os_lua_ui_parent(lua, rt);
    object = os_lua_new_object(lua, rt);
    object->object = lv_obj_create(parent);
    os_lua_ui_finish(lua, object);
    return 1;
}

static int os_lua_ui_image(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    os_lua_object_t *object;
    lv_obj_t *parent;
    const char *relative;
    char path[OS_PATH_SIZE];
    size_t len;
    lua_Integer width, height;
    os_err_t result;
    luaL_checktype(lua, 1, LUA_TTABLE);
    parent = os_lua_ui_parent(lua, rt);
    width = os_lua_option_int(lua, "width", 0);
    height = os_lua_option_int(lua, "height", 0);
    if (width <= 0 || width > 320 || height <= 0 || height > 240)
        return luaL_error(lua, "image dimensions must be within 320x240");
    lua_getfield(lua, 1, "path");
    relative = os_lua_checked_path(lua, -1);
    if (!os_lua_app_path(rt, path, relative, false)) return luaL_error(lua, "path too long");
    lua_pop(lua, 1);
    object = os_lua_new_object(lua, rt);
    result = os_lua_read_file(rt, path, 320u * 240u * 2u, &object->pixels, &len);
    if (result != OS_OK) return luaL_error(lua, "image read failed: %s", os_error_string(result));
    if (len != (size_t)width * (size_t)height * 2u)
        return luaL_error(lua, "invalid RGB565 image size");
    object->image.header.cf = LV_IMG_CF_TRUE_COLOR;
    object->image.header.w = (uint32_t)width;
    object->image.header.h = (uint32_t)height;
    object->image.data_size = (uint32_t)len;
    object->image.data = object->pixels;
    object->object = lv_img_create(parent);
    if (object->object == NULL) return luaL_error(lua, "cannot allocate image");
    lv_img_set_src(object->object, &object->image);
    os_lua_ui_finish(lua, object);
    return 1;
}

static int os_lua_ui_set_text(lua_State *lua)
{
    os_lua_object_t *object = os_lua_object(lua, 1);
    const char *text = luaL_checkstring(lua, 2);
    if (object->text == NULL) return luaL_error(lua, "object has no text");
    lv_label_set_text(object->text, text);
    return 0;
}

static int os_lua_ui_destroy(lua_State *lua)
{
    os_lua_object_t *object = os_lua_object(lua, 1);
    lv_obj_del(object->object);
    return 0;
}

static int os_lua_ui_set_pos(lua_State *lua)
{
    os_lua_object_t *object = os_lua_object(lua, 1);
    lua_Integer x = luaL_checkinteger(lua, 2), y = luaL_checkinteger(lua, 3);
    if (x < -32767 || x > 32767 || y < -32767 || y > 32767)
        return luaL_error(lua, "UI coordinate out of range");
    lv_obj_set_pos(object->object, (lv_coord_t)x, (lv_coord_t)y);
    return 0;
}

static int os_lua_timer_start(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    lua_Integer period = luaL_checkinteger(lua, 1);
    size_t i;
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    if (period <= 0 || period > 86400000) return luaL_error(lua, "invalid timer interval");
    for (i = 0; i < OS_RT_MAX_TIMERS && rt->timers[i].active; i++) {}
    if (i == OS_RT_MAX_TIMERS) return luaL_error(lua, "too many timers");
    rt->timers[i].active = true;
    rt->timers[i].repeat = lua_toboolean(lua, 3) != 0;
    rt->timers[i].period = (uint32_t)period;
    rt->timers[i].due = rt->time_ms + (uint32_t)period;
    lua_pushvalue(lua, 2);
    rt->timers[i].function_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
    lua_pushinteger(lua, (lua_Integer)i + 1);
    return 1;
}

static int os_lua_timer_cancel(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    lua_Integer id = luaL_checkinteger(lua, 1);
    os_lua_timer_t *timer;
    if (id < 1 || id > OS_RT_MAX_TIMERS) return luaL_error(lua, "invalid timer id");
    timer = &rt->timers[(size_t)id - 1];
    if (timer->active) {
        luaL_unref(lua, LUA_REGISTRYINDEX, timer->function_ref);
        timer->active = false;
    }
    return 0;
}

void os_lua_timers_poll(os_lua_rt_t *rt)
{
    size_t i;
    for (i = 0; i < OS_RT_MAX_TIMERS && !rt->failed; i++) {
        os_lua_timer_t *timer = &rt->timers[i];
        if (!timer->active || timer->due > rt->time_ms) continue;
        lua_rawgeti(rt->lua, LUA_REGISTRYINDEX, timer->function_ref);
        if (timer->repeat) timer->due = rt->time_ms + timer->period;
        else {
            luaL_unref(rt->lua, LUA_REGISTRYINDEX, timer->function_ref);
            timer->active = false;
        }
        (void)os_lua_pcall(rt, 0, 0);
    }
}

void os_lua_timers_clear(os_lua_rt_t *rt)
{
    size_t i;
    for (i = 0; i < OS_RT_MAX_TIMERS; i++) {
        if (rt->timers[i].active)
            luaL_unref(rt->lua, LUA_REGISTRYINDEX, rt->timers[i].function_ref);
    }
    memset(rt->timers, 0, sizeof(rt->timers));
}

static int os_lua_net_receive(const uint8_t *data, size_t len, size_t total, void *user)
{
    os_lua_net_job_t *job = (os_lua_net_job_t *)user;
    size_t needed, capacity;
    uint8_t *grown;
    (void)total;
    if (len > OS_LUA_NET_LIMIT - job->size) {
        job->receive_error = OS_ERR_LIMIT;
        return OS_ERR_LIMIT;
    }
    needed = job->size + len;
    if (needed > job->capacity) {
        capacity = job->capacity == 0 ? 1024 : job->capacity;
        while (capacity < needed) capacity *= 2;
        if (capacity > OS_LUA_NET_LIMIT) capacity = OS_LUA_NET_LIMIT;
        grown = (uint8_t *)job->rt->pal->mem_alloc(capacity);
        if (grown == NULL) {
            job->receive_error = OS_ERR_NO_MEMORY;
            return OS_ERR_NO_MEMORY;
        }
        if (job->data != NULL) {
            memcpy(grown, job->data, job->size);
            job->rt->pal->mem_free(job->data);
        }
        job->data = grown;
        job->capacity = capacity;
    }
    if (len > 0) memcpy(job->data + job->size, data, len);
    job->size += len;
    return OS_OK;
}

static void os_lua_net_worker(void *arg)
{
    os_lua_net_job_t *job = (os_lua_net_job_t *)arg;
    os_lua_rt_t *rt = job->rt;
    job->result = rt->pal->http_get(job->url, os_lua_net_receive, job);
    if (job->receive_error != OS_OK) job->result = job->receive_error;
    rt->pal->mutex_lock(rt->mutex);
    if (rt->done_tail != NULL) rt->done_tail->next = job;
    else rt->done_head = job;
    rt->done_tail = job;
    rt->active_jobs--;
    rt->pal->mutex_unlock(rt->mutex);
}

static int os_lua_net_get(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    size_t len;
    const char *url = luaL_checklstring(lua, 1, &len);
    os_lua_net_job_t *job;
    int result, callback;
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    if (!rt->allow_net) return luaL_error(lua, "net permission not granted");
    if (rt->pal->http_get == NULL || rt->pal->task_create == NULL ||
        rt->pal->delay_ms == NULL) return luaL_error(lua, "network API unavailable");
    if (len >= OS_PATH_SIZE || strlen(url) != len ||
        (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)))
        return luaL_error(lua, "invalid HTTP URL");
    if (rt->outstanding_jobs >= OS_LUA_NET_JOBS)
        return luaL_error(lua, "too many network requests");
    lua_pushvalue(lua, 2);
    callback = luaL_ref(lua, LUA_REGISTRYINDEX);
    job = (os_lua_net_job_t *)rt->pal->mem_alloc(sizeof(*job));
    if (job == NULL) {
        luaL_unref(lua, LUA_REGISTRYINDEX, callback);
        return luaL_error(lua, "out of memory");
    }
    memset(job, 0, sizeof(*job));
    job->rt = rt;
    memcpy(job->url, url, len + 1);
    job->callback = callback;
    rt->outstanding_jobs++;
    rt->pal->mutex_lock(rt->mutex);
    rt->active_jobs++;
    rt->pal->mutex_unlock(rt->mutex);
    result = rt->pal->task_create(os_lua_net_worker, "one-http", 4096, 1, job);
    if (result != OS_OK) {
        luaL_unref(lua, LUA_REGISTRYINDEX, job->callback);
        rt->pal->mem_free(job);
        rt->outstanding_jobs--;
        rt->pal->mutex_lock(rt->mutex);
        rt->active_jobs--;
        rt->pal->mutex_unlock(rt->mutex);
        return luaL_error(lua, "cannot start network request: %s",
                          os_error_string((os_err_t)result));
    }
    return 0;
}

static os_lua_net_job_t *os_lua_net_take(os_lua_rt_t *rt)
{
    os_lua_net_job_t *job;
    rt->pal->mutex_lock(rt->mutex);
    job = rt->done_head;
    if (job != NULL) {
        rt->done_head = job->next;
        if (rt->done_head == NULL) rt->done_tail = NULL;
    }
    rt->pal->mutex_unlock(rt->mutex);
    return job;
}

static void os_lua_net_free(os_lua_rt_t *rt, os_lua_net_job_t *job)
{
    if (rt->lua != NULL) luaL_unref(rt->lua, LUA_REGISTRYINDEX, job->callback);
    rt->pal->mem_free(job->data);
    rt->pal->mem_free(job);
    rt->outstanding_jobs--;
}

static int os_lua_net_dispatch(lua_State *lua)
{
    os_lua_net_job_t *job = (os_lua_net_job_t *)lua_touserdata(lua, 1);
    lua_rawgeti(lua, LUA_REGISTRYINDEX, job->callback);
    if (job->result == OS_OK) {
        lua_pushlstring(lua, job->data != NULL ? (const char *)job->data : "", job->size);
        lua_pushnil(lua);
    } else {
        lua_pushnil(lua);
        lua_pushstring(lua, os_error_string((os_err_t)job->result));
    }
    lua_call(lua, 2, 0);
    return 0;
}

void os_lua_net_poll(os_lua_rt_t *rt)
{
    os_lua_net_job_t *job;
    while (!rt->failed && (job = os_lua_net_take(rt)) != NULL) {
        lua_pushcfunction(rt->lua, os_lua_net_dispatch);
        lua_pushlightuserdata(rt->lua, job);
        (void)os_lua_pcall(rt, 1, 0);
        os_lua_net_free(rt, job);
    }
}

void os_lua_net_clear(os_lua_rt_t *rt)
{
    os_lua_net_job_t *job;
    unsigned active;
    do {
        rt->pal->mutex_lock(rt->mutex);
        active = rt->active_jobs;
        rt->pal->mutex_unlock(rt->mutex);
        if (active > 0) rt->pal->delay_ms(5);
    } while (active > 0);
    while ((job = os_lua_net_take(rt)) != NULL) os_lua_net_free(rt, job);
}

static int os_lua_require(lua_State *lua)
{
    os_lua_rt_t *rt = os_lua_context(lua);
    size_t len, i;
    const char *name = luaL_checklstring(lua, 1, &len);
    char relative[OS_PATH_SIZE], path[OS_PATH_SIZE], chunk[OS_PATH_SIZE + 2];
    uint8_t *source = NULL;
    size_t source_len = 0;
    os_err_t result;
    int status;
    if (len == 0 || len > 128 || strlen(name) != len) return luaL_error(lua, "invalid module name");
    for (i = 0; i < len; i++) {
        char c = name[i];
        if (c == '.') {
            if (i == 0 || i + 1 == len || name[i - 1] == '.') return luaL_error(lua, "invalid module name");
            relative[i] = '/';
        } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '_') {
            relative[i] = c;
        } else return luaL_error(lua, "invalid module name");
    }
    memcpy(relative + len, ".lua", 5);
    lua_getfield(lua, LUA_REGISTRYINDEX, "OneRT.loaded");
    lua_getfield(lua, -1, name);
    if (!lua_isnil(lua, -1)) return 1;
    lua_pop(lua, 1);
    if (!os_lua_app_path(rt, path, relative, true)) return luaL_error(lua, "module path too long");
    result = os_lua_read_file(rt, path, OS_LUA_FILE_LIMIT, &source, &source_len);
    if (result == OS_ERR_NOT_FOUND) {
        if (!os_lua_app_path(rt, path, relative, false)) return luaL_error(lua, "module path too long");
        result = os_lua_read_file(rt, path, OS_LUA_FILE_LIMIT, &source, &source_len);
    }
    if (result == OS_OK) {
        snprintf(chunk, sizeof(chunk), "@%s", path);
        status = luaL_loadbufferx(lua, (const char *)source, source_len, chunk, "t");
        rt->pal->mem_free(source);
        if (status != LUA_OK) return lua_error(lua);
        lua_call(lua, 0, 1);
        if (lua_isnil(lua, -1)) { lua_pop(lua, 1); lua_pushboolean(lua, 1); }
    } else if (result == OS_ERR_NOT_FOUND) {
        lua_getfield(lua, LUA_REGISTRYINDEX, "OneRT.modules");
        lua_getfield(lua, -1, name);
        if (lua_istable(lua, -1)) {
            lua_rawgeti(lua, -1, 1);
            lua_remove(lua, -2);
        }
        lua_remove(lua, -2);
        if (lua_isnil(lua, -1) &&
            (!strcmp(name, "math") || !strcmp(name, "string") || !strcmp(name, "table"))) {
            lua_pop(lua, 1);
            lua_getglobal(lua, name);
        }
        if (lua_isnil(lua, -1)) return luaL_error(lua, "module '%s' not found", name);
    } else return luaL_error(lua, "cannot read module '%s': %s", name, os_error_string(result));
    lua_pushvalue(lua, -1);
    lua_setfield(lua, -3, name);
    return 1;
}

void os_lua_register_api(os_lua_rt_t *rt)
{
    lua_State *lua = rt->lua;
    lua_newtable(lua); lua_setfield(lua, LUA_REGISTRYINDEX, "OneRT.objects");
    lua_newtable(lua); lua_setfield(lua, LUA_REGISTRYINDEX, "OneRT.modules");
    lua_newtable(lua); lua_setfield(lua, LUA_REGISTRYINDEX, "OneRT.loaded");
    luaL_newmetatable(lua, OS_LUA_OBJECT);
    lua_pushcfunction(lua, os_lua_ui_gc); lua_setfield(lua, -2, "__gc");
    lua_pop(lua, 1);
    lua_newtable(lua);
    lua_newtable(lua);
    os_lua_bind(lua, rt, "label", os_lua_ui_label);
    os_lua_bind(lua, rt, "button", os_lua_ui_button);
    os_lua_bind(lua, rt, "image", os_lua_ui_image);
    os_lua_bind(lua, rt, "container", os_lua_ui_container);
    os_lua_bind(lua, rt, "set_text", os_lua_ui_set_text);
    os_lua_bind(lua, rt, "set_pos", os_lua_ui_set_pos);
    os_lua_bind(lua, rt, "destroy", os_lua_ui_destroy);
    lua_setfield(lua, -2, "ui");
    lua_newtable(lua);
    os_lua_bind(lua, rt, "start", os_lua_timer_start);
    os_lua_bind(lua, rt, "cancel", os_lua_timer_cancel);
    lua_setfield(lua, -2, "timer");
    lua_newtable(lua);
    os_lua_bind(lua, rt, "read", os_lua_fs_read);
    os_lua_bind(lua, rt, "write", os_lua_fs_write);
    lua_setfield(lua, -2, "fs");
    lua_newtable(lua);
    os_lua_bind(lua, rt, "http_get", os_lua_net_get);
    lua_setfield(lua, -2, "net");
    lua_newtable(lua);
    os_lua_bind(lua, rt, "print", os_lua_log_print);
    lua_setfield(lua, -2, "log");
    lua_newtable(lua);
    os_lua_bind(lua, rt, "read", os_lua_adc_read);
    lua_setfield(lua, -2, "adc");
    lua_setglobal(lua, "os");
    lua_pushlightuserdata(lua, rt);
    lua_pushcclosure(lua, os_lua_require, 1);
    lua_setglobal(lua, "require");
}
