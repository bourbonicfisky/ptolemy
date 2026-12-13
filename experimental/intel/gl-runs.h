// Little-endian RGBA run pairs. A full-size payload is always raw pixels.
#pragma once
#include "gl-wire.h"
#include <string.h>
enum { FRAME_BYTES = WIDTH * HEIGHT * 4 };

static inline uint32_t packFrame(uint8_t *dst, const uint8_t *src) {
    uint32_t used = 0;
    for (uint32_t i = 0; i < FRAME_BYTES;) {
        if (used + 8 >= FRAME_BYTES) {
            memcpy(dst, src, FRAME_BYTES);
            return FRAME_BYTES;
        }
        uint32_t start = i;
        do { i += 4; } while (i < FRAME_BYTES && !memcmp(src + start, src + i, 4));
        uint32_t count = (i - start) / 4;
        memcpy(dst + used, &count, 4);
        memcpy(dst + used + 4, src + start, 4);
        used += 8;
    }
    return used;
}

static inline int unpackFrame(uint8_t *dst, const uint8_t *src, uint32_t size) {
    if (size == FRAME_BYTES) {
        memcpy(dst, src, size);
        return 1;
    }
    if (size > FRAME_BYTES || size % 8) return 0;
    uint32_t out = 0;
    for (uint32_t i = 0; i < size; i += 8) {
        uint32_t count;
        memcpy(&count, src + i, 4);
        if (!count || count > (FRAME_BYTES - out) / 4) return 0;
        // Most scanlines include long runs of the clear color.
        memset_pattern4(dst + out, src + i + 4, count * 4);
        out += count * 4;
    }
    return out == FRAME_BYTES;
}
