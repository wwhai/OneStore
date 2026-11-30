#ifndef ONENB_IMAGE_H
#define ONENB_IMAGE_H

#include "os_native.h"
#include "onenb_verify.h"

typedef struct os_nb_image os_nb_image_t;

typedef int (*os_nb_resolve_fn)(const char *name, size_t len,
                                uintptr_t *address, void *user);
typedef os_err_t (*os_nb_prepare_fn)(const os_nb_meta_t *meta, const uint8_t digest[64],
                                     size_t data_bss_size, void *user);

typedef struct {
    const os_pal_t *pal;
    const uint8_t *public_key;
    bool allow_unsigned;
    const char *const *permissions;
    size_t permission_count;
    size_t pool_remaining;
    os_nb_prepare_fn prepare;
    os_nb_resolve_fn resolve;
    void *user;
} os_nb_image_options_t;

os_err_t os_nb_image_open(const os_nb_image_options_t *options,
                          const uint8_t *data, size_t len, os_nb_image_t **out);
os_err_t os_nb_image_symbol(const os_nb_image_t *image, const char *name,
                            uintptr_t *address);
/* The owner must first stop all execution and callbacks into this image. */
void os_nb_image_close(os_nb_image_t *image);

#endif
