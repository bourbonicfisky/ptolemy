// Little-endian RGBA runs and literals. Full-size payloads are always raw.
#pragma once
#include "gl-wire.h"
#include <string.h>
enum { FRAME_BYTES = WIDTH * HEIGHT * 4 };
#define PT_LITERAL UINT32_C(0x80000000)

static inline uint32_t packFrame(uint8_t *dst, const uint8_t *src, int literals) {
    uint32_t used = 0, pending = 0;
    for (uint32_t i = 0; i < FRAME_BYTES;) {
        uint32_t start = i;
        do { i += 4; } while (i < FRAME_BYTES && !memcmp(src + start, src + i, 4));
        uint32_t count = (i - start) / 4;
        // Keep short runs together so smooth gradients use bulk copies.
        if (literals && count <= 2) {
            pending += i - start;
            if (i < FRAME_BYTES) continue;
        }
        if (pending) {
            if (used + 4 + pending >= FRAME_BYTES) goto raw;
            uint32_t tag = PT_LITERAL | (pending / 4);
            uint32_t end = count <= 2 ? i : start;
            memcpy(dst + used, &tag, 4);
            memcpy(dst + used + 4, src + end - pending, pending);
            used += 4 + pending;
            pending = 0;
            if (count <= 2) continue;
        }
        if (used + 8 >= FRAME_BYTES) goto raw;
        memcpy(dst + used, &count, 4);
        memcpy(dst + used + 4, src + start, 4);
        used += 8;
    }
    return used;
raw:
    memcpy(dst, src, FRAME_BYTES);
    return FRAME_BYTES;
}

static inline int unpackFrame(uint8_t *dst, const uint8_t *src, uint32_t size) {
    if (size == FRAME_BYTES) {
        memcpy(dst, src, size);
        return 1;
    }
    if (size > FRAME_BYTES || size % 4) return 0;
    uint32_t out = 0;
    for (uint32_t i = 0; i < size;) {
        uint32_t tag;
        memcpy(&tag, src + i, 4);
        i += 4;
        uint32_t count = tag & ~PT_LITERAL;
        if (!count || count > (FRAME_BYTES - out) / 4) return 0;
        uint32_t bytes = count * 4;
        if (tag & PT_LITERAL) {
            if (bytes > size - i) return 0;
            memcpy(dst + out, src + i, bytes);
            i += bytes;
        } else {
            if (size - i < 4) return 0;
            memset_pattern4(dst + out, src + i, bytes);
            i += 4;
        }
        out += bytes;
    }
    return out == FRAME_BYTES;
}
