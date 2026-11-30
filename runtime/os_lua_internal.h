#ifndef OS_LUA_INTERNAL_H
#define OS_LUA_INTERNAL_H

#include "os_lua_rt.h"
#include "onenb_loader.h"
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

#define OS_RT_MAX_TIMERS 16
#define OS_RT_MAX_NATIVE_LIBS 32

typedef struct {
    bool active;
    bool repeat;
    uint32_t period;
    uint64_t due;
    int function_ref;
} os_lua_timer_t;

typedef struct os_lua_net_job os_lua_net_job_t;

struct os_lua_rt {
    const os_pal_t *pal;
    lua_State *lua;
    lv_obj_t *screen;
    lv_obj_t *root;
    char id[OS_ID_SIZE];
    char error[1024];
    int app_ref;
    size_t heap_used;
    size_t heap_limit;
    uint64_t time_ms;
    bool running;
    bool failed;
    bool allow_net;
    bool allow_adc;
    bool native_has_key;
    bool native_allow_unsigned;
    uint8_t native_key[32];
    size_t native_pool_bytes;
    char native_permissions[OS_MAX_PERMISSIONS][24];
    size_t native_permission_count;
    os_nb_loader_t *native_loader;
    os_nb_library_t *native_libraries[OS_RT_MAX_NATIVE_LIBS];
    size_t native_library_count;
    os_lua_timer_t timers[OS_RT_MAX_TIMERS];
    void *mutex;
    unsigned active_jobs;
    unsigned outstanding_jobs;
    os_lua_net_job_t *done_head;
    os_lua_net_job_t *done_tail;
};

int os_lua_pcall(os_lua_rt_t *rt, int args, int results);
void os_lua_set_error(os_lua_rt_t *rt, const char *message);
os_err_t os_lua_read_file(os_lua_rt_t *rt, const char *path, size_t limit,
                           uint8_t **data, size_t *len);
void os_lua_register_api(os_lua_rt_t *rt);
void os_lua_timers_poll(os_lua_rt_t *rt);
void os_lua_timers_clear(os_lua_rt_t *rt);
void os_lua_net_poll(os_lua_rt_t *rt);
void os_lua_net_clear(os_lua_rt_t *rt);
void os_lua_populate_native_api(one_api_t *api);
os_err_t os_rt_register_owned_module(os_lua_rt_t *rt, const char *name,
                                     const one_lua_module_t *module);
os_err_t os_rt_unregister_owned_module(os_lua_rt_t *rt, const char *name);

#endif
