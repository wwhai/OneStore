#include "scale.h"

void os_demo_scale_rows(const uint16_t *source, uint8_t *output, size_t rows)
{
    size_t x, y;
    for (y = 0; y < rows; y++) {
        for (x = 0; x < 160; x++) {
            const uint16_t *p = source + y * 640 + x * 2;
            unsigned r = (p[0] >> 11) + (p[1] >> 11) + (p[320] >> 11) + (p[321] >> 11);
            unsigned g = ((p[0] >> 5) & 63) + ((p[1] >> 5) & 63) +
                         ((p[320] >> 5) & 63) + ((p[321] >> 5) & 63);
            unsigned b = (p[0] & 31) + (p[1] & 31) + (p[320] & 31) + (p[321] & 31);
            uint16_t pixel = (uint16_t)((((r + 2) / 4) << 11) |
                                      (((g + 2) / 4) << 5) | ((b + 2) / 4));
            *output++ = (uint8_t)(pixel >> 8);
            *output++ = (uint8_t)pixel;
        }
    }
}
