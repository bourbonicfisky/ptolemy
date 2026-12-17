// Shared XMM lowering for the standalone translator and private QEMU.
#pragma once
#include <stdint.h>

static inline unsigned pt_neon_opcode(unsigned op) {
    switch (op) {
    case 0xfc: return 0x4e208400; // PADDB
    case 0xfd: return 0x4e608400; // PADDW
    case 0xfe: return 0x4ea08400; // PADDD
    case 0xd4: return 0x4ee08400; // PADDQ
    case 0xf8: return 0x6e208400; // PSUBB
    case 0xf9: return 0x6e608400; // PSUBW
    case 0xfa: return 0x6ea08400; // PSUBD
    case 0xfb: return 0x6ee08400; // PSUBQ
    case 0xef: return 0x6e201c00; // PXOR
    case 0xdb: return 0x4e201c00; // PAND
    case 0xeb: return 0x4ea01c00; // POR
    case 0x60: return 0x4e003800; // PUNPCKLBW -> ZIP1
    case 0x61: return 0x4e403800;
    case 0x62: return 0x4e803800;
    case 0x6c: return 0x4ec03800;
    case 0x68: return 0x4e007800; // PUNPCKHBW -> ZIP2
    case 0x69: return 0x4e407800;
    case 0x6a: return 0x4e807800;
    case 0x6d: return 0x4ec07800;
    case 0xe0: return 0x6e201400; // PAVGB -> URHADD
    case 0xe3: return 0x6e601400; // PAVGW
    case 0x3800: return 0x4e000000; // PSHUFB -> TBL
    default: return 0;
    }
}

static inline uint32_t pt_neon_mask(unsigned reg) {
    return 0x4f04e5e0 | reg; // MOVI .16B, #0x8f
}

// Physical vector register numbers, 0..31. Scratch may alias the mask,
// but never an input. Either input can alias the destination.
static inline unsigned pt_neon_emit(uint32_t *out, unsigned op, unsigned dst,
                                    unsigned lhs, unsigned rhs, unsigned tmp,
                                    unsigned mask) {
    unsigned word = pt_neon_opcode(op);
    unsigned n = 0;
    if (!word)
        return 0;
    if (op == 0x3800) {
        // Ignore bits 4..6. Bit 7 selects TBL out-of-range zeroing.
        out[n++] = 0x4e201c00 | (mask << 16) | (rhs << 5) | tmp;
        rhs = tmp;
    }
    out[n++] = word | (rhs << 16) | (lhs << 5) | dst;
    return n;
}

// Legacy XMM operations with an immediate or multiple output instructions.
// The upper 16 bits identify the operation, the low byte holds imm8.
enum {
    PT_SHUFPD = 1, PT_SHUFPS, PT_PSHUFD, PT_PSHUFLW, PT_PSHUFHW,
    PT_PALIGNR, PT_PSRLDQ, PT_PSLLDQ, PT_PACKUSWB, PT_PMULHUW,
    PT_PMADDWD, PT_PMULHW, PT_PACKSSDW, PT_MOVSS, PT_PACKSSWB, PT_PMULUDQ
};

static inline uint32_t pt_neon_copy(unsigned dst, unsigned src) {
    return 0x4ea01c00 | (src << 16) | (src << 5) | dst;
}

static inline uint32_t pt_neon_ext(unsigned dst, unsigned a, unsigned b, unsigned bytes) {
    return 0x6e000000 | (b << 16) | (bytes << 11) | (a << 5) | dst;
}

// Use the reserved scratch register until both inputs have been consumed.
// Up to six instructions. No integer flags or guest memory are touched.
static inline unsigned pt_neon_xmm(uint32_t *out, unsigned code, unsigned dst,
                                   unsigned a, unsigned b, unsigned tmp) {
    unsigned op = code >> 16, imm = code & 255, n = 0;
    switch (op) {
    case 0:
        if (code == 0x3800)
            out[n++] = pt_neon_mask(tmp);
        return n + pt_neon_emit(out+n, code, dst, a, b, tmp, tmp);
    case PT_MOVSS:
        // Preserve the top three lanes even when the allocator reuses b.
        out[n++] = pt_neon_copy(tmp, a);
        out[n++] = 0x6e040400 | (b << 5) | tmp; // INS .S[0]
        out[n++] = pt_neon_copy(dst, tmp);
        break;
    case PT_PMULUDQ:
        // Multiply unsigned even lanes. Consume a before overwriting dst.
        out[n++] = 0x4e801800 | (a << 16) | (a << 5) | tmp;
        out[n++] = 0x4e801800 | (b << 16) | (b << 5) | dst;
        out[n++] = 0x2ea0c000 | (dst << 16) | (tmp << 5) | dst;
        break;
    case PT_SHUFPS:
        if (a == b && imm == (imm & 3) * 0x55) {
            out[n++] = 0x4e040400 | ((imm & 3) << 19) | (a << 5) | dst;
            break;
        }
        // Select two words from each input. Keep both sources live until
        // the final write, even if the allocator reuses one for dst.
        switch (imm) {
        case 0x44: case 0xee: // ZIP1/ZIP2 .2D
            out[n++] = (imm == 0x44 ? 0x4ec03800 : 0x4ec07800) | (b << 16) | (a << 5) | dst;
            break;
        case 0x88: case 0xdd: // UZP1/UZP2 .4S
            out[n++] = (imm == 0x88 ? 0x4e801800 : 0x4e805800) | (b << 16) | (a << 5) | dst;
            break;
        case 0x4e: case 0x1b:
            out[n++] = pt_neon_ext(dst, a, b, 8);
            if (imm == 0x1b)
                out[n++] = 0x4ea00800 | (dst << 5) | dst; // REV64 .4S
            break;
        default:
            // DUP the first lane, then INS just the differing words.
            out[n++] = 0x4e040400 | ((imm & 3) << 19) | (a << 5) | tmp;
            for (unsigned i = 1; i < 4; ++i) {
                unsigned lane = (imm >> (2*i)) & 3;
                if (i == 1 && lane == (imm & 3))
                    continue;
                out[n++] = 0x6e040400 | (i << 19) | (lane << 13) |
                           ((i < 2 ? a : b) << 5) | tmp;
            }
            out[n++] = pt_neon_copy(dst, tmp);
            break;
        }
        break;
    case PT_SHUFPD:
        switch (imm & 3) {
        case 0: case 3: // ZIP1 or ZIP2
            out[n++] = (imm & 1 ? 0x4ec07800 : 0x4ec03800) | (b << 16) | (a << 5) | dst;
            break;
        case 1:
            out[n++] = pt_neon_ext(dst, a, b, 8);
            break;
        case 2:
            out[n++] = pt_neon_copy(tmp, a);
            out[n++] = 0x6e184400 | (b << 5) | tmp;
            out[n++] = pt_neon_copy(dst, tmp);
            break;
        }
        break;
    case PT_PSHUFD:
    case PT_PSHUFLW:
    case PT_PSHUFHW: {
        unsigned word = op != PT_PSHUFD;
        unsigned base = op == PT_PSHUFHW ? 4 : 0;
        unsigned size = word ? 1 : 2;
        if (imm == 0xe4) {
            out[n++] = pt_neon_copy(dst, a);
        } else if (!word && imm == 0x4e) {
            out[n++] = pt_neon_ext(dst, a, a, 8);
        } else if (!word && imm == 0xb1) {
            out[n++] = 0x4ea00800 | (a << 5) | dst;
        } else if (imm == (imm & 3)*0x55) {
            // Broadcast a single lane, preserving the other half for words.
            unsigned lane = base + (imm & 3);
            out[n++] = 0x4e000400 | ((2*lane+1) << (16+size)) | (a << 5) | (word ? tmp : dst);
            if (word) {
                out[n++] = (base ? 0x6e080400 : 0x6e184400) | (a << 5) | tmp;
                out[n++] = pt_neon_copy(dst, tmp);
            }
        } else {
            out[n++] = pt_neon_copy(tmp, a);
            for (unsigned i = 0; i < 4; ++i) {
                unsigned lane = (imm >> (2*i)) & 3;
                if (lane != i) {
                    out[n++] = 0x6e000400 | ((2*(base+i)+1) << (16+size)) |
                               ((base+lane) << (11+size)) | (a << 5) | tmp;
                }
            }
            out[n++] = pt_neon_copy(dst, tmp);
        }
        break;
    }
    case PT_PALIGNR:
    case PT_PSRLDQ:
    case PT_PSLLDQ:
        if (op == PT_PALIGNR && imm < 16) {
            out[n++] = pt_neon_ext(dst, b, a, imm);
            break;
        }
        if (op == PT_PALIGNR)
            imm -= 16;
        if (!imm) {
            out[n++] = pt_neon_copy(dst, a);
        } else if (imm >= 16) {
            out[n++] = 0x4f00e400 | dst;
        } else {
            out[n++] = 0x4f00e400 | tmp;
            out[n++] = op == PT_PSLLDQ ? pt_neon_ext(dst, tmp, a, 16-imm) :
                                         pt_neon_ext(dst, a, tmp, imm);
        }
        break;
    case PT_PACKUSWB:
    case PT_PACKSSWB:
    case PT_PACKSSDW: {
        unsigned narrow = op == PT_PACKUSWB ? 0x2e212800 :
                          op == PT_PACKSSWB ? 0x0e214800 : 0x0e614800;
        out[n++] = narrow | (a << 5) | tmp; // SQXTUN or SQXTN
        out[n++] = narrow | (1u << 30) | (b << 5) | tmp;
        out[n++] = pt_neon_copy(dst, tmp);
        break;
    }
    case PT_PMULHUW:
    case PT_PMULHW:
    case PT_PMADDWD: {
        unsigned mul = (op == PT_PMULHUW ? 0x2e60c000 : 0x0e60c000) | (b << 16) | (a << 5);
        out[n++] = mul | tmp;
        out[n++] = mul | (1u << 30) | dst;
        // ADDP wraps the -32768 * -32768 pair to INT32_MIN as x86 requires.
        unsigned reduce = op == PT_PMADDWD ? 0x4ea0bc00 : 0x4e405800; // ADDP or UZP2
        out[n++] = reduce | (dst << 16) | (tmp << 5) | dst;
        break;
    }
    }
    return n;
}

// Extract XMM sign bits into a 32-bit general register. USRA combines
// adjacent groups without a carry because their live bits are disjoint.
static inline unsigned pt_neon_movmask(uint32_t *out, unsigned bits,
                                       unsigned dst, unsigned src, unsigned tmp) {
    unsigned n = 0;
    unsigned input = (src << 5) | tmp, pair = (tmp << 5) | tmp;
    unsigned result = (tmp << 5) | dst;
    if (bits == 8) {
        out[n++] = 0x6f090400 | input; // USHR .16B, #7
        out[n++] = 0x6f191400 | pair;  // USRA .8H, #7
        out[n++] = 0x6f321400 | pair;  // USRA .4S, #14
        out[n++] = 0x6f641400 | pair;  // USRA .2D, #28
        out[n++] = 0x6e034400 | pair;  // INS B[1], B[8]
        out[n++] = 0x0e023c00 | result; // UMOV H[0]
    } else if (bits == 32 || bits == 64) {
        out[n++] = (bits == 32 ? 0x6f210400 : 0x6f410400) | input;
        if (bits == 32)
            out[n++] = 0x6f611400 | pair; // USRA .2D, #31
        out[n++] = 0x6e0c4400 | pair; // INS S[1], S[2]
        out[n++] = (bits == 32 ? 0x6f621400 : 0x6f611400) | pair;
        out[n++] = 0x0e013c00 | result; // UMOV B[0]
    }
    return n;
}
