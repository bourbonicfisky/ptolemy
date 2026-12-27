// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <os/lock.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

// Live AVIVO hardware cursor state shared between the vCPU thread and the
// Metal display presenter. Position and visibility live in one atomic word so
// cursor motion renders at display VSync with zero locking.
typedef struct {
    // bits 0..15: int16_t left, bits 16..31: int16_t top,
    // bit 32: visible, bit 33: premultiplied (AVIVO mode 2 = 1, mode 3 = 0).
    _Atomic uint64_t pos;
    os_unfair_lock lock;
    uint32_t gen;
    uint32_t width, height;
    uint8_t pixels[64 * 64 * 4]; // 64-pixel stride (256 bytes/row), BGRA
} SnowCursorState;

static inline uint64_t snow_cursor_pack(int left, int top, bool visible, bool premult)
{
    return (uint64_t)(uint16_t)(int16_t)left |
           ((uint64_t)(uint16_t)(int16_t)top << 16) |
           ((uint64_t)(visible ? 1u : 0u) << 32) |
           ((uint64_t)(premult ? 1u : 0u) << 33);
}
