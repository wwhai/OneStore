#ifndef OS_CRC32_H
#define OS_CRC32_H

#include <stddef.h>
#include <stdint.h>

uint32_t os_crc32(const uint8_t *data, size_t len);

#endif
