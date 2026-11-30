#ifndef OS_NATIVE_H
#define OS_NATIVE_H

#include "onenb.h"

#ifdef __cplusplus
extern "C" {
#endif

os_err_t os_nb_verify(const os_pal_t *pal, const uint8_t *data, size_t len,
                      const uint8_t public_key[32], bool allow_unsigned);

#ifdef __cplusplus
}
#endif
#endif
