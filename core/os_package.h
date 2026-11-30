#ifndef OS_PACKAGE_H
#define OS_PACKAGE_H

#include "os_store.h"

os_err_t os_package_install(const os_pal_t *pal, const char *package_path,
                            const os_app_detail_t *detail);
os_err_t os_package_remove(const os_pal_t *pal, const char *id);
os_err_t os_package_recover(const os_pal_t *pal);

#endif
