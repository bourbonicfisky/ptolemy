// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>

// Legacy scalar SSE2 opcode -> A64 scalar instruction. Callers establish
// rounding and exception preconditions and decide which lanes are live.
static inline uint32_t pt_scalar_base(unsigned opcode)
{
    switch (opcode) {
    case 0x58: return 0x1e602800; // FADD
    case 0x59: return 0x1e600800; // FMUL
    case 0x5c: return 0x1e603800; // FSUB
    default: return 0;
    }
}

static inline uint32_t pt_scalar_word(unsigned opcode,
                                      unsigned dst, unsigned a, unsigned b)
{
    uint32_t base = pt_scalar_base(opcode);
    return base ? base | (b << 16) | (a << 5) | dst : 0;
}
