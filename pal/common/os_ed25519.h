#ifndef OS_ED25519_H
#define OS_ED25519_H

#include "os_pal.h"

int os_ed25519_verify_stream(const uint8_t public_key[32],
                             const uint8_t signature[64],
                             os_stream_read_cb read, void *user);

#endif
