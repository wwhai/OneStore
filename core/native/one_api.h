#ifndef ONE_API_H
#define ONE_API_H

#include "onenb.h"

typedef struct os_nb_context os_nb_context_t;

typedef struct {
    const os_pal_t *pal;
    const char *const *permissions;
    size_t permission_count;
    size_t heap_limit;
    size_t task_stack_limit;
    bool provides_lua;
    struct lua_State *lua;
    void *user;
    int (*register_module)(void *user, const char *name, const one_lua_module_t *module);
    int (*unregister_module)(void *user, const char *name);
} os_nb_context_options_t;

os_err_t os_nb_context_create(const os_nb_context_options_t *options, os_nb_context_t **out);
one_api_t *os_nb_context_api(os_nb_context_t *context);
os_err_t os_nb_context_enter(os_nb_context_t *context, void **previous);
os_err_t os_nb_context_restore(os_nb_context_t *context, void *previous);
os_err_t os_nb_context_lua_begin(struct lua_State *lua);
void os_nb_context_lua_end(void);
bool os_nb_context_lua_access(struct lua_State *lua);
os_err_t os_nb_context_poll(os_nb_context_t *context);
void os_nb_context_begin_unload(os_nb_context_t *context);
/* Serialize entry, polling and destroy on the runtime task. A failed destroy
   retains the context and all code/resources still needed for a retry. */
os_err_t os_nb_context_destroy(os_nb_context_t *context, uint32_t timeout_ms);

#endif
