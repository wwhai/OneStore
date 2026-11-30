#ifndef OS_LUA_RT_H
#define OS_LUA_RT_H

#include "onenb.h"
#include "lvgl.h"

typedef struct os_lua_rt os_lua_rt_t;

os_lua_rt_t *os_rt_create(const os_pal_t *pal, lv_obj_t *screen, size_t heap_limit);
/* The key is copied. A zero pool size selects the 64 KiB default. */
os_err_t os_rt_configure_native(os_lua_rt_t *runtime, const uint8_t public_key[32],
                                bool allow_unsigned, size_t pool_bytes);
os_err_t os_rt_destroy(os_lua_rt_t *runtime);
os_err_t os_rt_start(os_lua_rt_t *runtime, const char *id);
os_err_t os_rt_stop(os_lua_rt_t *runtime);
void os_rt_loop(os_lua_rt_t *runtime, uint32_t dt_ms);
void os_rt_touch(os_lua_rt_t *runtime, int x, int y, const char *event);
void os_rt_key(os_lua_rt_t *runtime, const char *key);
bool os_rt_running(const os_lua_rt_t *runtime);
const char *os_rt_error(const os_lua_rt_t *runtime);
const char *os_rt_app_id(const os_lua_rt_t *runtime);
/* Call on the runtime thread. Unregister revokes retained Lua closures, but
   the owner must still stop tasks and wait for active calls before freeing code. */
os_err_t os_rt_register_module(os_lua_rt_t *runtime, const char *name,
                               const one_lua_module_t *module);
os_err_t os_rt_unregister_module(os_lua_rt_t *runtime, const char *name);

#endif
