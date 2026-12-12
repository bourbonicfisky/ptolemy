// One bounded x86-64 register loop -> an ARM64 function void(uint64_t *gpr).
// Guest register i lives in Xi+1. X0 holds the state pointer throughout.
// Arithmetic flags are dead before the final SUB, whose ZF feeds JNZ.
#include <stdint.h>
#include <stddef.h>

static int host_reg(unsigned r) {
    return r == 0 || r == 1 || r == 2 || r == 3 || r == 8 || r == 9;
}

// Accept only a straight-line body followed by SUB RCX,1 and JNZ to byte 0.
// Caller supplies RCX > 0. Only GPRs are live out. Return zero on rejection.
size_t translate(const uint8_t *p, size_t len, uint32_t *out, size_t capacity) {
    if (len < 8 || len > 128 || capacity < len + 15)
        return 0;
    size_t end = len - 6;
    if (p[end] != 0x48 || p[end+1] != 0x83 || p[end+2] != 0xe9 ||
        p[end+3] != 1 || p[end+4] != 0x75 || p[end+5] != 256 - len)
        return 0;
    size_t n = 0;
    for (unsigned r = 0; r < 16; r++)
        if (host_reg(r))
            out[n++] = 0xf9400000 | (r << 10) | (r + 1); // LDR
    size_t loop = n;
    for (size_t i = 0; i < end;) {
        unsigned rex = 0;
        if ((p[i] & 0xf0) == 0x40)
            rex = p[i++];
        if (end - i < 2 || (rex & 2))
            return 0;
        unsigned op = p[i++], modrm = p[i++];
        if ((modrm & 0xc0) != 0xc0)
            return 0;
        unsigned dst = (modrm & 7) | ((rex & 1) << 3);
        unsigned src = ((modrm >> 3) & 7) | ((rex & 4) << 1);
        if (!host_reg(dst) || !host_reg(src) || dst == 1)
            return 0;
        unsigned base, lhs = dst + 1;
        switch (op) {
        case 0x01: base = 0x0b000000; break; // ADD
        case 0x29: base = 0x4b000000; break; // SUB
        case 0x31: base = 0x4a000000; break; // EOR
        case 0x21: base = 0x0a000000; break; // AND
        case 0x09: base = 0x2a000000; break; // ORR
        case 0x89: base = 0x2a000000; lhs = 31; break; // MOV via ORR zero
        default: return 0;
        }
        // W-register writes zero the upper half on both architectures.
        out[n++] = base | ((rex & 8) ? 0x80000000u : 0) |
                   ((src + 1) << 16) | (lhs << 5) | (dst + 1);
    }
    out[n++] = 0xf1000442; // SUBS X2,X2,#1
    unsigned delta = (unsigned)(loop - n) & 0x7ffff;
    out[n++] = 0x54000001 | (delta << 5); // B.NE
    for (unsigned r = 0; r < 16; r++)
        if (host_reg(r))
            out[n++] = 0xf9000000 | (r << 10) | (r + 1); // STR
    out[n++] = 0xd65f03c0; // RET
    return n;
}
