#ifndef ONENB_VERIFY_H
#define ONENB_VERIFY_H

#include "os_native.h"

#define OS_NB_MAX_IMPORTS 128u
#define OS_NB_MAX_PROVIDES 32u

typedef struct {
    unsigned fields;
    uint32_t flags;
    uint32_t ram;
    uint32_t abi;
    char name[OS_NAME_SIZE];
    char version[OS_VERSION_SIZE];
    char uuid[37];
    char permissions[OS_MAX_PERMISSIONS][24];
    char provides[OS_NB_MAX_PROVIDES][129];
    size_t permission_count;
    size_t provides_count;
} os_nb_meta_t;

os_err_t os_nb_heap_quota(const char *const *permissions, size_t count, size_t *quota);

/* When requested, the caller owns the verified metadata through pal->mem_free. */
os_err_t os_nb_verify_details(const os_pal_t *pal, const uint8_t *data, size_t len,
                              const uint8_t public_key[32], bool allow_unsigned,
                              os_nb_meta_t **meta);

#endif
