#ifndef OS_STORE_CLI_H
#define OS_STORE_CLI_H

#include "os_store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct os_store_cli os_store_cli_t;
typedef int (*os_store_cli_write_cb)(const char *text, size_t len, void *user);

/* Commands and os_poll must run on one thread; destroy before os_deinit. */
os_store_cli_t *os_store_cli_create(const os_pal_t *pal,
                                    os_store_cli_write_cb write, void *user);
void os_store_cli_destroy(os_store_cli_t *cli);
os_err_t os_store_cli_command(os_store_cli_t *cli, const char *line);

#ifdef __cplusplus
}
#endif
#endif
