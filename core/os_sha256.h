#ifndef OS_SHA256_H
#define OS_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[8];
    uint64_t bytes;
    uint8_t block[64];
    size_t used;
} os_sha256_t;

void os_sha256_init(os_sha256_t *ctx);
void os_sha256_update(os_sha256_t *ctx, const uint8_t *data, size_t len);
void os_sha256_final(os_sha256_t *ctx, uint8_t digest[32]);
void os_sha256_hex(const uint8_t digest[32], char output[65]);

#endif
