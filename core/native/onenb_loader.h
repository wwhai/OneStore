#ifndef ONENB_LOADER_H
#define ONENB_LOADER_H

#include "onenb.h"

typedef struct os_nb_loader os_nb_loader_t;
typedef struct os_nb_library os_nb_library_t;

typedef struct {
    const os_pal_t *pal;
    const uint8_t *public_key;
    bool allow_unsigned;
    size_t pool_bytes;
    struct lua_State *lua;
    void *user;
    int (*register_module)(void *user, const char *name, const one_lua_module_t *module);
    int (*unregister_module)(void *user, const char *name);
    void (*populate_api)(one_api_t *api);
} os_nb_loader_options_t;

/* Loader operations, polling and calls into native exports must be serialized
   on the runtime task. A successful final release invalidates the handle and
   every export address obtained from it. */
os_err_t os_nb_loader_create(const os_nb_loader_options_t *options, os_nb_loader_t **out);
os_err_t os_nb_loader_destroy(os_nb_loader_t *loader);
/* OS_ERR_BUSY with a non-NULL handle means cleanup must be retried with release. */
os_err_t os_nb_load(os_nb_loader_t *loader, const uint8_t *data, size_t len,
                    const char *const *permissions, size_t permission_count,
                    const char *args, os_nb_library_t **out);
os_err_t os_nb_retain(os_nb_library_t *library);
os_err_t os_nb_release(os_nb_library_t *library, uint32_t timeout_ms);
os_err_t os_nb_symbol(os_nb_library_t *library, const char *name, uintptr_t *address);
os_err_t os_nb_poll(os_nb_loader_t *loader);

#endif
