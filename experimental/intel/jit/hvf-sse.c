// SPDX-License-Identifier: GPL-2.0-or-later
#include "hvf-sse.h"
#include "pt-scalar.h"
#include <string.h>

static uint32_t word(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static unsigned immediate(uint32_t *out, unsigned reg, uint32_t value)
{
    out[0] = 0x52800000 | ((value & 65535) << 5) | reg;
    if (value < 65536)
        return 1;
    out[1] = 0x72a00000 | ((value >> 16) << 5) | reg;
    return 2;
}

// Only the low 64 bits of each XMM register are observable. Round after
// every SSE2 operation. Never contract an addition with a multiplication.
// Compare and branch form one unit so a jump cannot inherit stale flags.
size_t translate_hvf_scalar(const uint8_t *p, size_t size, unsigned literals,
                            uint32_t *out, HVFFault *sites)
{
    if (!p || !out || !sites || !size || size > HVF_REGION_BYTES || literals < size)
        return 0;
    unsigned offset[HVF_REGION_BYTES + 1] = {0}, n = 0, edges = 0;
    struct { unsigned at, target; } branch[HVF_REGION_BYTES];
    // Hoist the immutable literal pool outside all guest loops.
    for (unsigned j = 0; j < 5; ++j)
        out[n++] = 0xfd400000 | (j << 10) | (13 << 5) | (16 + j);
    for (unsigned pc = 0; pc < size;) {
        if (n + 12 > MAX_WORDS)
            return 0;
        offset[pc] = n;
        unsigned op = p[pc++];
        bool fp_compare = false;
        if (op >= 0xb8 && op <= 0xbf) {
            if (size - pc < 4)
                return 0;
            n += immediate(out+n, (op & 7) + 1, word(p+pc));
            pc += 4;
            continue;
        }
        if (op == 0x66 || op == 0xf2) {
            if (size - pc < 3 || p[pc++] != 0x0f)
                return 0;
            unsigned f = p[pc++], m = p[pc++], dst = (m >> 3) & 7, src = m & 7;
            if (m < 0xc0) {
                if ((m & 0xc7) != 5 || size - pc < 4)
                    return 0;
                int64_t addr = (int64_t)pc + 4 + (int32_t)word(p+pc) - literals;
                if (addr < 0 || addr >= 40 || (addr & 7))
                    return 0;
                src = 16 + addr / 8;
                pc += 4;
            }
            if (op == 0x66 && f == 0x2e) {
                out[n++] = 0x1e602000 | (src << 16) | (dst << 5); // FCMP
                fp_compare = true;
            } else if (op == 0xf2 && f == 0x2a && m >= 0xc0) {
                out[n++] = 0x1e620000 | ((src + 1) << 5) | dst; // SCVTF Dd,Wn
                continue;
            } else if (op == 0x66 && f == 0x28 && m >= 0xc0) {
                // Fold MOVAPD + scalar ALU into one three-register ARM
                // instruction. An edge into the folded operation is rejected.
                if (size - pc >= 4 && p[pc] == 0xf2 && p[pc+1] == 0x0f &&
                    pt_scalar_base(p[pc+2]) && (p[pc+3] & 0xf8) == (0xc0 | (dst << 3))) {
                    unsigned rhs = p[pc+3] & 7;
                    if (rhs == dst)
                        rhs = src;
                    out[n++] = pt_scalar_word(p[pc+2], dst, src, rhs);
                    pc += 4;
                } else {
                    out[n++] = 0x1e604000 | (src << 5) | dst; // FMOV Dd,Dn
                }
                continue;
            } else if (op == 0xf2 && pt_scalar_base(f)) {
                out[n++] = pt_scalar_word(f, dst, dst, src);
                continue;
            } else {
                return 0;
            }
        } else {
            if (pc == size)
                return 0;
            unsigned m = p[pc++], dst = (m & 7) + 1, src = ((m >> 3) & 7) + 1;
            if (op == 0x89 && m == 0x37) { // MOV [RDI],ESI
                out[n++] = 0xd140410c; // SUB X12,X8,#16,LSL #12
                out[n++] = 0xeb0e019f; // CMP X12,X14
                out[n++] = 0x54000043; // B.LO +8
                out[n++] = 0xd4200040;
                out[n++] = 0xb82c6807; // STR W7,[X0,X12]
                continue;
            }
            if (m < 0xc0)
                return 0;
            if (op == 0x31) {
                out[n++] = 0x4a000000 | (src << 16) | (dst << 5) | dst;
                continue;
            }
            if (op == 0xff && src == 1) {
                out[n++] = 0x11000400 | (dst << 5) | dst;
                continue;
            }
            if (op == 0x69 && size - pc >= 4) {
                n += immediate(out+n, 12, word(p+pc));
                pc += 4;
                out[n++] = 0x1b0c7c00 | (dst << 5) | src;
                continue;
            }
            if ((op != 0x81 && op != 0x83) || size - pc < (op == 0x81 ? 4u : 1u))
                return 0;
            uint32_t imm = op == 0x81 ? word(p+pc) : (uint32_t)(int8_t)p[pc];
            pc += op == 0x81 ? 4 : 1;
            if (imm >= 4096)
                return 0;
            if (src == 1) {
                out[n++] = 0x11000000 | (imm << 10) | (dst << 5) | dst;
                continue;
            }
            if (src != 8)
                return 0;
            out[n++] = 0x7100001f | (imm << 10) | (dst << 5); // CMP Wd,#imm
        }
        if (size - pc < 2)
            return 0;
        unsigned cc = p[pc++];
        int64_t target;
        if (cc == 0x0f) {
            if (size - pc < 5)
                return 0;
            unsigned second = p[pc++];
            if (second != 0x82 && second != 0x87)
                return 0;
            cc = second - 0x10;
            target = (int64_t)pc + 4 + (int32_t)word(p+pc);
            pc += 4;
        } else {
            target = (int64_t)pc + 1 + (int8_t)p[pc];
            ++pc;
        }
        if (target < 0 || target > (int64_t)size || (cc != 0x77 && (fp_compare || cc != 0x72)))
            return 0;
        if (target < pc) {
            out[n++] = 0xd1000610; // SUB X16,X16,#1, preserving flags
            out[n++] = 0xb5000050; // CBNZ X16,+8
            out[n++] = 0xd4200020;
        }
        branch[edges].at = n;
        branch[edges++].target = (unsigned)target;
        // GT excludes unordered after FCMP. Integer JB uses inverted C.
        out[n++] = 0x54000000 | (fp_compare ? 12 : cc == 0x72 ? 3 : 8);
    }
    offset[size] = n;
    for (unsigned i = 0; i < edges; ++i) {
        unsigned to = offset[branch[i].target], from = branch[i].at;
        if (!to)
            return 0;
        out[from] |= ((to - from) & 0x7ffff) << 5;
    }
    out[n++] = 0xd4200000;
    memset(sites, 0, n * sizeof(*sites));
    return n;
}
