// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { CF = 1, PF = 4, AF = 16, ZF = 64, SF = 128, DF = 1024, OF = 2048 };

static inline uint64_t width_mask(unsigned bytes)
{
    return UINT64_MAX >> (64 - bytes * 8);
}

static inline uint64_t arithmetic_flags(uint64_t old, uint64_t a, uint64_t b,
                                 uint64_t result, unsigned bytes, bool sub)
{
    uint64_t sign = UINT64_C(1) << (bytes * 8 - 1);
    uint64_t mask = sign | (sign - 1);
    result &= mask;
    bool carry = sub ? (a & mask) < (b & mask) : result < (a & mask);
    bool overflow = ((a ^ result) & (sub ? a ^ b : ~(a ^ b)) & sign) != 0;
    return (old & ~(uint64_t)(CF | PF | AF | ZF | SF | OF)) |
           (carry ? CF : 0) | (__builtin_parity((uint8_t)result) ? 0 : PF) |
           ((a ^ b ^ result) & AF) | (result ? 0 : ZF) |
           ((result & sign) ? SF : 0) | (overflow ? OF : 0);
}

static inline bool condition(unsigned cc, uint64_t flags)
{
    bool less = !!(flags & SF) != !!(flags & OF);
    bool take;
    switch (cc & 14) {
    case 0:  take = flags & OF; break;
    case 2:  take = flags & CF; break;
    case 4:  take = flags & ZF; break;
    case 6:  take = flags & (CF | ZF); break;
    case 8:  take = flags & SF; break;
    case 10: take = flags & PF; break;
    case 12: take = less; break;
    default: take = less || (flags & ZF); break;
    }
    return take != (cc & 1);
}
