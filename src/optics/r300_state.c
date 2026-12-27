/* SPDX-License-Identifier: GPL-2.0-or-later
 * Register facts: AMD R3xx reference, Mesa r300_reg.h and Linux radeon_reg.h.
 * Register shadow and shader upload frontend. Not a complete PCI/2D/VAP/RS device. */
#include "r300_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum {
    REG_WORDS = 0x8000 / 4,
    PVS_WORDS = 1536 * 4
};
struct OpticsR300State {
    uint32_t reg[REG_WORDS], pvs[PVS_WORDS], upload;
    uint8_t upload_valid, r500, constant_port, bad_index;
    uint32_t vector_word, code[512][6], constants[256 * 4];
    uint8_t written[512];
    uint64_t us_generation, pvs_generation;
};
static _Atomic uint64_t
        generations; /* one sequence for every state: a state allocated where a freed one was repeats none of its values */
OpticsR300State *optics_r300_state_create(int zero) {
    (void)zero;
    OpticsR300State *s = calloc(1, sizeof *s);
    if (s)
        optics_r300_state_reset(s);
    return s;
}
void optics_r300_state_destroy(OpticsR300State *s) {
    free(s);
}
void optics_r300_state_reset(OpticsR300State *s) {
    if (!s)
        return;
    memset(s, 0, sizeof *s);
    s->us_generation = ++generations;
    s->pvs_generation = ++generations;
    s->upload_valid = 1;
}
static int external(uint32_t a) {
    /* Only these shader-storage writes have implemented pure semantics here.
     * Other registers require explicit coordinator dispatch; an unknown port
     * must never become a successful no-op merely because it lies in 3D space. */
    return !(a == 0x2200 || a == 0x2204 || a == 0x2208 || a == 0x22d0 || a == 0x22d8 || a == 0x22dc || a == 0x4600 || a == 0x4604 ||
             a == 0x4608 || (a >= 0x4610 && a <= 0x461c) || (a >= 0x4620 && a < 0x46a0) ||
             (a >= 0x46c0 && a < 0x4ac0) || (a >= 0x4c00 && a < 0x4e00));
}
/* Records a 3D register write in the R300 state (registers that change GPU behaviour are passed on to the caller). */
OpticsStateResult optics_r300_write(OpticsR300State *s, uint32_t a, uint32_t v) {
    if (!s || (a & 3) || a >= 0x8000)
        return OPTICS_STATE_RANGE;
    if (external(a))
        return OPTICS_STATE_EXTERNAL;
    if (a == 0x2200) {
        if (v >= PVS_WORDS / 4) {
            s->upload_valid = 0;
            return OPTICS_STATE_RANGE;
        }
        s->upload = v * 4;
        s->upload_valid = 1;
    } else if (a == 0x2208 || a == 0x2204) { /* VAP_PVS_VECTOR_DATA_REG_128 and VAP_PVS_VECTOR_DATA_REG: both fill the
        * next dword at the index; Panther's ATIRadeon9700 uploads its programs and constants through 0x2204 (u515: without
        * it its window-composition draws ran on zero constants, w = 0, NaN positions, the windows garbled) */
        if (!s->upload_valid)
            return OPTICS_STATE_UNKNOWN;
        if (s->upload >= PVS_WORDS)
            return OPTICS_STATE_RANGE;
        if (s->upload < (s->r500 ? 1024 : 512) * 4 && s->pvs[s->upload] != v)
            s->pvs_generation = ++generations;
        s->pvs[s->upload++] = v;
    }
    if (s->reg[a / 4] != v) {
        if (a >= 0x4600 && a < 0x4ac0)
            s->us_generation = ++generations;
        if (a == 0x22d0 || a == 0x22d8 || a == 0x22dc)
            s->pvs_generation = ++generations;
    }
    s->reg[a / 4] = v;
    return OPTICS_STATE_OK;
}
/* The same register range holds R300 texture instructions. Only the
 * RV530 frontend dispatches here. Never wrap an out-of-range upload. */
OpticsStateResult optics_r500_write(OpticsR300State *s, uint32_t a, uint32_t v) {
    if (!s)
        return OPTICS_STATE_RANGE;
    if (!s->r500) {
        s->r500 = 1;
        s->us_generation = ++generations;
    }
    if (a == 0x4250) {
        s->constant_port = (v >> 16) & 1;
        s->bad_index = (v & ~(s->constant_port ? 0x100ffu : 0x1ffu)) != 0;
        s->vector_word = (v & 511) * (s->constant_port ? 4 : 6);
        return s->bad_index ? OPTICS_STATE_RANGE : OPTICS_STATE_OK;
    }
    if (a != 0x4254)
        return optics_r300_write(s, a, v);
    unsigned w = s->vector_word;
    if (s->bad_index || w >= (s->constant_port ? 256 * 4 : 512 * 6))
        return OPTICS_STATE_RANGE;
    if (s->constant_port)
        s->constants[w] = v;
    else {
        unsigned slot = w / 6, lane = w % 6;
        s->code[slot][lane] = v;
        s->written[slot] = lane + 1;
        /* Invalidate when an instruction becomes incomplete and when it
         * can be decoded again. Intermediate words are never executable. */
        if (!lane || lane == 5)
            s->us_generation = ++generations;
    }
    s->vector_word++;
    return OPTICS_STATE_OK;
}
uint32_t optics_r500_constant(const OpticsR300State *s, unsigned word) {
    return s && word < 256 * 4 ? s->constants[word] : 0;
}

/* R500 source addresses use eight index bits, constant and relative.
 * Reserve temporary and constant 31 for unscaled texture coordinates. */
static int r500_source(uint32_t address) {
    return (address & 0x200) || (address & 255) >= 31 ? -1 :
           (int)((address & 31) | ((address & 256) >> 3));
}

/* WindowServer's separable filter alternates coordinate arithmetic,
 * unscaled LD groups and weighted sums. Each shared US node runs TEX
 * before ALU. Finish the preceding node with one normalization per
 * sample, keeping the original pixel coordinates live for later taps.
 * Reserve temps 16..31 for those copies and C31 for inverse dimensions. */
static OpticsStateResult r500_filter(const OpticsR300State *s, unsigned first, unsigned end, OpticsR300Program *out) {
    uint32_t alu[64][4], tex[16], node[4] = {0};
    unsigned na = 0, nt = 0, nodes = 0, start = 0, base = 0;
    unsigned pending = 0;
    for (unsigned i = first; i <= end; ++i) {
        const uint32_t *p = s->code[i];
        if (s->written[i] != 6)
            return OPTICS_STATE_UNKNOWN;
        if ((p[0] & 3) == 3) {
            if (!na || nt == 16 || na == 64 || i == end || (p[0] & ~0x404u) != 0x7803 ||
                (p[1] & ~0x02000000u) != 0x0c400000 || (p[2] & ~0x000f000fu) != 0xe4000400 ||
                p[3] || p[4] || p[5])
                return OPTICS_STATE_UNSUPPORTED;
            unsigned src = p[2] & 15, dst = (p[2] >> 16) & 15, tmp = 16 + nt;
            /* All input coordinates are copied before this TEX group. */
            if (pending & (1u << src))
                return OPTICS_STATE_UNSUPPORTED;
            pending |= 1u << dst;
            alu[na][0] = src | (63 << 6) | (tmp << 18) | (3 << 23);
            alu[na][1] = 0;
            alu[na][2] = (4 << 7) | (20 << 14);
            alu[na++][3] = 16 << 14;
            tex[nt++] = (1 << 15) | (dst << 6) | tmp;
            if ((s->code[i + 1][0] & 3) != 3) {
                if (nodes == 3)
                    return OPTICS_STATE_UNSUPPORTED;
                node[nodes] |= start | ((na - start - 1) << 6);
                start = na;
                node[++nodes] = (base << 12) | ((nt - base - 1) << 17);
                base = nt;
                pending = 0;
            }
            continue;
        }
        unsigned mask = (p[0] >> 11) & 15, rd = (p[5] >> 4) & 255, ad = (p[4] >> 4) & 255;
        if (na == 64 || rd >= 16 || ad >= 16 || (p[4] & 0xfc00000f) || (p[5] & 15) ||
            (i == end ? p[0] != 0x78101 || rd || ad : (p[0] & ~0x7804u) || !mask))
            return OPTICS_STATE_UNSUPPORTED;
        uint32_t ra = i == end ? 7 << 26 : (rd << 18) | ((mask & 7) << 23);
        uint32_t aa = i == end ? 1 << 24 : (ad << 18) | ((mask >> 3) << 23);
        int a = r500_source(p[1]), b = r500_source(p[1] >> 10), c = r500_source(p[1] >> 20);
        if (a < 0 || b < 0 || c < 0 || (a >= 16 && a < 32) || (b >= 16 && b < 32) ||
            (c >= 16 && c < 32) || p[2] >> 30)
            return OPTICS_STATE_UNSUPPORTED;
        unsigned add = (p[5] >> 12) & 8191;
        uint32_t ri;
        unsigned increment = 0;
        if (p[3] != 0x2220 && (i == end || (mask & 7) != 3))
            return OPTICS_STATE_UNSUPPORTED;
        if (p[3] == 0xdb2420 && add == 0x421 && !(p[1] >> 30)) {
            ri = (21 << 7) | (4 << 14); /* A.xy + B.xy */
        } else if ((add == 0x498 || add == 0x4d0) &&
                   ((p[3] == 0xdb0423 && (p[1] >> 30) == 2) || (p[3] == 0xdb0420 && !(p[1] >> 30)))) {
            /* A or presub A+B plus literal (1,0,0) or (0,1,0). */
            ri = (21 << 7) | ((p[3] == 0xdb0423 ? 4 : 20) << 14);
            increment = add == 0x498 ? 1 : 2;
        } else if (p[3] == 0x2220 && (add == 0x490 || add == 0x222) && !(p[1] >> 30)) {
            ri = (5 << 7) | ((add == 0x490 ? 20 : 8) << 14); /* A.rgb * B.xxx + C.rgb */
        } else
            return OPTICS_STATE_UNSUPPORTED;
        uint32_t ai = 16 << 14;
        if ((mask & 8) || i == end) {
            int x = r500_source(p[2]), y = r500_source(p[2] >> 10);
            unsigned args = p[4] >> 12, acc = p[5] >> 25;
            if (x < 0 || y < 0 || (x >= 16 && x < 32) || (y >= 16 && y < 32) ||
                (args != 0x8c && args != 0x10c) || (acc != 16 && acc != 13))
                return OPTICS_STATE_UNSUPPORTED;
            aa |= x | (y << 6);
            ai = 9 | ((args == 0x8c ? 3 : 6) << 7) | ((acc == 16 ? 16 : 10) << 14);
        }
        alu[na][0] = ra | a | (b << 6) | (c << 12);
        alu[na][1] = aa;
        alu[na][2] = ri;
        alu[na++][3] = ai;
        if (increment) {
            if (na == 64)
                return OPTICS_STATE_UNSUPPORTED;
            alu[na][0] = rd | (rd << 18) | (increment << 23);
            alu[na][1] = 0;
            alu[na][2] = (21 << 7) | (21 << 14);
            alu[na++][3] = 16 << 14;
        }
    }
    if (!nt || na <= start)
        return OPTICS_STATE_UNSUPPORTED;
    node[nodes] |= start | ((na - start - 1) << 6) | (1 << 22);
    uint32_t *w = out->words;
    w[0] = nodes;
    w[1] = 31;
    w[2] = ((na - 1) << 6) | ((nt - 1) << 18);
    memcpy(w + 6 - nodes, node, (nodes + 1) * sizeof *node);
    memcpy(w + 7, tex, nt * sizeof *tex);
    for (unsigned j = 0; j < 4; ++j)
        for (unsigned i = 0; i < na; ++i)
            w[7 + nt + j * na + i] = alu[i][j];
    out->count = 7 + nt + 4 * na;
    return OPTICS_STATE_OK;
}

#include "r500_lower.h"

/* The instructions first..end for the decoder (PT_R2_R500_US), as they are but for the jump address of a flow
 * control instruction (type 2; US_FC_ADDR 24:16, a code address while US_CODE_OFFSET is 0, which the callers
 * require): it becomes the number of the instruction in this image, so that a program is the same program
 * wherever the driver puts it. An address before the program has no such number and is refused here. */
static OpticsStateResult r500_direct(const OpticsR300State *s, unsigned first, unsigned end, OpticsR300Program *out) {
    memset(out, 0, sizeof *out);
    out->words[0] = PT_R2_R500_US;
    out->count = 3 + 6 * (end - first + 1);
    memcpy(out->words + 3, s->code + first, (out->count - 3) * sizeof(uint32_t));
    for (unsigned i = 0; i <= end - first; i++) {
        uint32_t *v = out->words + 3 + 6 * i;
        if ((v[0] & 3) != 2)
            continue;
        unsigned address = v[3] >> 16 & 511;
        if (address < first)
            return OPTICS_STATE_UNSUPPORTED;
        v[3] = (v[3] & ~(511u << 16)) | (address - first) << 16;
    }
    return OPTICS_STATE_OK;
}

/* Lower straight-line single-target MAD with a zero addend and an
 * optional 2D LD or projected lookup to the shared shader decoder. */
static OpticsStateResult r500_known(const OpticsR300State *s, OpticsR300Program *out) {
    uint32_t addr = s->reg[0x4630 / 4];
    unsigned first = addr & 65535, end = addr >> 16;
    if (end >= 512 || first > end || s->reg[0x4638 / 4])
        return OPTICS_STATE_UNSUPPORTED;
    /* A projected lookup can route sampled alpha to a single channel.
     * Keep its raw operands even for a single TEX + OUT pair. */
    int projected = (s->code[first][0] & 3) == 3 &&
                    (s->code[first][1] & ~0x06030000u) == 0x00c00000u;
    // A full pixel-coordinate load followed by MAD with a live addend
    // cannot use the compact multiply-only lowering below.
    int single_mad = end == first + 1 && (s->code[first][0] & ~4u) == 0x7803 &&
                     (s->code[first][1] & ~0x06000000u) == 0x08400000 &&
                     (s->code[end][0] & ~0x180004u) == 0x78101 &&
                     !(s->code[end][4] & 15) && !(s->code[end][5] & 15) &&
                     s->code[end][5] != 0x20490000;
    if (end - first > 1 || (end > first && projected) || single_mad) {
        OpticsStateResult result = OPTICS_STATE_UNSUPPORTED;
        if (!projected && !single_mad)
            result = (s->code[first][0] & 3) == 3 ? r500_multi(s, first, end, out)
                                                  : r500_filter(s, first, end, out);
        if (result != OPTICS_STATE_UNSUPPORTED || end - first >= 128)
            return result;
        /* Preserve the original operands when the older banks cannot
         * express a multi-tap program. Validate routing at decode. */
        unsigned reads = 0;
        for (unsigned i = first; i <= end; i++) {
            if (s->written[i] != 6)
                return OPTICS_STATE_UNKNOWN;
            if ((s->code[i][0] & 3) == 3) {
                unsigned mask = (s->code[i][0] >> 11) & 15;
                unsigned unit = (s->code[i][1] >> 16) & 15;
                int unscaled = (s->code[i][1] >> 27) & 1;
                if (!mask || (unscaled && mask != 15 && !((mask == 7 || mask == 8) && unit)))
                    return result;
                reads++;
            }
        }
        if (reads < 2 && !projected && !single_mad)
            return result;
        return r500_direct(s, first, end, out);
    }
    if (s->written[first] != 6 || s->written[end] != 6)
        return OPTICS_STATE_UNKNOWN;
    const uint32_t *alu = s->code[end];
    /* RGB and alpha each have independent address and selector banks.
     * Support identity RGB/alpha or literal RGB zero/one per multiplicand. */
    if ((alu[0] & ~0x180004u) != 0x78101 || alu[3] >> 26 || (alu[4] & 0xfc000fff) ||
        alu[5] != 0x20490000)
        return OPTICS_STATE_UNSUPPORTED;
    uint32_t ra = 7 << 26, aa = 1 << 24;
    uint32_t ri = (20 << 14) | ((alu[0] & (1 << 19)) << 11);
    uint32_t ai = (16 << 14) | ((alu[0] & (1 << 20)) << 10);
    unsigned rgb_used = 0, alpha_used = 0;
    for (unsigned i = 0; i < 2; i++) {
        unsigned rgb = (alu[3] >> (13 * i)) & 8191;
        unsigned alpha = (alu[4] >> (12 + 7 * i)) & 127;
        if ((rgb >> 2) == 0x1b6 || (rgb >> 2) == 0x124)
            ri |= ((rgb >> 2) == 0x124 ? 20 : 21) << (7 * i);
        else {
            int r = r500_source(alu[1] >> (10 * (rgb & 3)));
            if ((rgb >> 2) != 0x88 || (rgb & 3) == 3 || r < 0)
                return OPTICS_STATE_UNSUPPORTED;
            if (r < 32)
                rgb_used |= 1u << r;
            ra |= (unsigned)r << (6 * i);
            ri |= (4 * i) << (7 * i);
        }
        if ((alpha >> 2) == 6)
            ai |= 17 << (7 * i);
        else {
            int a = r500_source(alu[2] >> (10 * (alpha & 3)));
            if ((alpha >> 2) != 3 || (alpha & 3) == 3 || a < 0)
                return OPTICS_STATE_UNSUPPORTED;
            if (a < 32)
                alpha_used |= 1u << a;
            aa |= (unsigned)a << (6 * i);
            ai |= (9 + i) << (7 * i);
        }
    }
    uint32_t *w = out->words;
    unsigned n = 1;
    w[6] = 1u << 22; /* final node writes colour */
    if (first != end) {
        const uint32_t *tex = s->code[first];
        unsigned src = tex[2] & 127, dst = tex[2] >> 16 & 127;
        unsigned op = (tex[1] >> 22) & 7, mask = (tex[0] >> 11) & 15;
        /* The shared TEX writes all channels. Reject partial writes if
         * the following MAD observes any preserved component. */
        int unscaled = (tex[1] >> 27) & 1;
        uint32_t routing = tex[2] & ~0x007f007fu;
        if ((tex[0] & ~0x7804u) != 3 || (tex[1] & ~0x0fc00000u) ||
            (op != 1 && op != 3) || tex[3] || tex[4] || tex[5] ||
            (routing != 0xe400e400u && !(op == 1 && routing == 0xe4000400u)) ||
            src >= 31 || dst >= 31 || !mask ||
            ((rgb_used >> dst & 1) && (mask & 7) != 7) ||
            ((alpha_used >> dst & 1) && !(mask & 8)))
            return OPTICS_STATE_UNSUPPORTED;
        if (!unscaled) {
            w[0] = 8; /* first node has a texture lookup */
            w[7] = (op << 15) | (dst << 6) | src;
        } else {
            n = 2;
            w[0] = 1; /* ALU then TEX + ALU */
            w[1] = 31;
            w[2] = 1 << 6;
            w[6] |= 1;
            w[7] = (op << 15) | (dst << 6) | 31;
            w[8] = src | (63 << 6) | (31 << 18) | (7 << 23);
            w[10] = src | (31 << 18) | (1 << 23);
            w[12] = (4 << 7) | (20 << 14);
            w[14] = 9 | (17 << 7) | (16 << 14);
        }
    }
    w[7 + n] = ra;
    w[7 + 2 * n] = aa;
    w[7 + 3 * n] = ri;
    w[7 + 4 * n] = ai;
    out->count = 8 + 4 * n;
    return OPTICS_STATE_OK;
}
/* The program in the registers. The shapes r500_known recognizes keep their lowering to R300 banks; every other
 * program goes to the decoder as it is (PT_R2_R500_US and its instructions), which accepts what it can express
 * (depth output, an output target, IF/ELSE/ENDIF on the ALU result) and refuses the rest: loops, subroutine
 * calls, predication, a lookup, derivative or depth output inside a conditional (shader_decode.c). The X1000 driver
 * compiles ARB fragment programs, GLSL and Core Image's kernels to such programs; before, a draw with one that
 * was not a known shape was refused (the graphics suite, guest-gfx.m: 14 of its 44 tests). */
static OpticsStateResult r500_program(const OpticsR300State *s, OpticsR300Program *out) {
    OpticsStateResult result = r500_known(s, out);
    if (result != OPTICS_STATE_UNSUPPORTED)
        return result;
    uint32_t addr = s->reg[0x4630 / 4];
    unsigned first = addr & 65535, end = addr >> 16;
    if (end >= 512 || first > end || end - first >= 128 || s->reg[0x4638 / 4])
        return result;
    for (unsigned i = first; i <= end; i++)
        if (s->written[i] != 6)
            return OPTICS_STATE_UNKNOWN;
    return r500_direct(s, first, end, out);
}
/* Applies a type-3 3D packet to the R300 state: register writes, vertex and index buffers, draws and the state
 * effects they have. */
OpticsStateResult optics_r300_packet(OpticsR300State *s, const PtR2Pm4Packet *p, OpticsStateEffect *effect) {
    if (effect)
        *effect = OPTICS_EFFECT_NONE;
    if (!s || !p || !effect)
        return OPTICS_STATE_RANGE;
    if (p->type == 2)
        return OPTICS_STATE_OK;
    if (p->type == 3) {
        switch (p->opcode) {
        case 0x10:
            return OPTICS_STATE_OK;
        case 0x26:
            *effect = OPTICS_EFFECT_BARRIER;
            break;
        case 0x28:
        case 0x29:
        case 0x2a:
        case 0x34:
        case 0x35:
        case 0x36:
            *effect = OPTICS_EFFECT_DRAW;
            break;
        case 0x2f:
            *effect = OPTICS_EFFECT_VERTEX_ARRAYS;
            break;
        case 0x33:
            *effect = OPTICS_EFFECT_INDEX_BUFFER;
            break; /* NOT an indirect command buffer. */
        case 0x32:
        case 0x37:
        case 0x38:
        case 0x91:
        case 0x92:
        case 0x94:
        case 0x9b:
            *effect = OPTICS_EFFECT_2D;
            break;
        default:
            return OPTICS_STATE_UNSUPPORTED;
        }
        return OPTICS_STATE_EXTERNAL;
    }
    if (p->type > 1)
        return OPTICS_STATE_UNSUPPORTED;
    uint32_t upload = s->upload;
    int valid = s->upload_valid;
    for (uint32_t i = 0; i < p->words; i++) {
        uint32_t a, v;
        if (!pt_r2_pm4_write(p, i, &a, &v))
            return OPTICS_STATE_RANGE;
        if (external(a)) {
            *effect = a == 0x1720 ? OPTICS_EFFECT_BARRIER : OPTICS_EFFECT_CONTROL;
            return OPTICS_STATE_EXTERNAL;
        }
        if (a == 0x2200) {
            if ((v & ~0x7ffu) || (v & 0x7ffu) >= 1536)
                return OPTICS_STATE_RANGE;
            upload = v * 4;
            valid = 1;
        }
        if (a == 0x2208 || a == 0x2204) {
            if (!valid)
                return OPTICS_STATE_UNKNOWN;
            if (upload++ >= PVS_WORDS)
                return OPTICS_STATE_RANGE;
        }
    }
    for (uint32_t i = 0; i < p->words; i++) {
        uint32_t a, v;
        pt_r2_pm4_write(p, i, &a, &v);
        if (optics_r300_write(s, a, v) != OPTICS_STATE_OK)
            return OPTICS_STATE_RANGE;
    }
    return OPTICS_STATE_OK;
}
/* RV530 can bind sixteen sparse streams anywhere in a 32-slot register
 * file. Pack both the streams and PVS source words with the same rank.
 * Include unbound inputs so their default values never alias a stream. */
int optics_r500_pack_inputs(OpticsR300Program *p, uint32_t *slots) {
    if (!p || !slots || p->count < 2 || p->count > PT_R2_SHADER_WORDS || (p->count - 2) % 4)
        return 0;
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned i = 2; i < p->count; i += 4) {
            for (unsigned j = 1; j <= 3; ++j) {
                uint32_t *word = &p->words[i+j];
                unsigned src = *word >> 5 & 255;
                if ((*word & 3) != 1 || src >= 32)
                    continue;
                uint32_t bit = 1u << src;
                if (!pass)
                    *slots |= bit;
                else
                    *word = (*word & ~(255u << 5)) | (__builtin_popcount(*slots & (bit - 1)) << 5);
            }
        }
        if (__builtin_popcount(*slots) > 16)
            return 0;
    }
    return 1;
}

static OpticsStateResult append_reg(const OpticsR300State *s, OpticsR300Program *out, uint32_t a) {
    if (out->count >= PT_R2_SHADER_WORDS)
        return OPTICS_STATE_RANGE;
    out->words[out->count++] = s->reg[a / 4];
    return OPTICS_STATE_OK;
}
/* Collects the current vertex (PVS) or pixel (US) program words and constants from the register state. */
OpticsStateResult optics_r300_program(const OpticsR300State *s, PtR2ShaderStage stage, OpticsR300Program *out) {
    if (!s || !out)
        return OPTICS_STATE_RANGE;
    memset(out, 0, sizeof *out);
    if (stage == PT_R2_SHADER_US) {
        if (s->r500) {
            OpticsStateResult result = r500_program(s, out);
            if (result == OPTICS_STATE_UNSUPPORTED && getenv("OPTICS_TRACE_R500_REJECT")) {
                // Only active code words, never guest data or shader constants.
                static _Thread_local unsigned shown;
                if (shown < 8) {
                    ++shown;
                    uint32_t addr = s->reg[0x4630 / 4];
                    unsigned first = addr & 65535, end = addr >> 16;
                    fprintf(stderr, "R500 rejected range %u..%u offset=%08x\n", first, end, s->reg[0x4638 / 4]);
                    for (unsigned i = first; i <= end && i < 512 && i - first < 128; i++) {
                        const uint32_t *w = s->code[i];
                        fprintf(stderr, "R500 [%u] %u words %08x %08x %08x %08x %08x %08x\n",
                                i, s->written[i], w[0], w[1], w[2], w[3], w[4], w[5]);
                    }
                }
            }
            return result;
        }
        if (s->reg[0x4600 / 4] == PT_R2_R500_US)
            return OPTICS_STATE_UNSUPPORTED;
        uint32_t co = s->reg[0x4608 / 4];
        OpticsStateResult r;
        unsigned first = co & 63, count = ((co >> 6) & 63) + 1, tex = (co >> 13) & 31, nt = ((co >> 18) & 31) + 1;
        if (first + count > 64 || tex + nt > 32)
            return OPTICS_STATE_RANGE;
        const uint32_t header[] = {0x4600, 0x4604, 0x4608, 0x4610, 0x4614, 0x4618, 0x461c};
        for (unsigned i = 0; i < 7; i++)
            if ((r = append_reg(s, out, header[i])) != OPTICS_STATE_OK)
                return r;
        for (unsigned i = 0; i < nt; i++)
            if ((r = append_reg(s, out, 0x4620 + 4 * (tex + i))) != OPTICS_STATE_OK)
                return r;
        for (unsigned b = 0; b < 4; b++)
            for (unsigned i = 0; i < count; i++)
                if ((r = append_reg(s, out, 0x46c0 + b * 0x100 + 4 * (first + i))) != OPTICS_STATE_OK)
                    return r;
        /* Do not forward the private derivative tag from native R300 programs. */
        for (unsigned i = 0; i < count; i++) {
            uint32_t *ri = &out->words[7 + nt + 2 * count + i];
            if (((*ri >> 23) & 15) >= 11)
                *ri &= 0x7fffffffu;
        }
        return OPTICS_STATE_OK;
    }
    if (stage == PT_R2_SHADER_PVS) {
        OpticsStateResult r = append_reg(s, out, 0x22d0);
        if (r != OPTICS_STATE_OK)
            return r;
        r = append_reg(s, out, 0x22d8);
        if (r != OPTICS_STATE_OK)
            return r;
        unsigned first = out->words[0] & 1023, last = (out->words[0] >> 20) & 1023;
        if (last < first || last - first >= 256)
            return OPTICS_STATE_RANGE;
        out->flow = s->reg[0x22dc / 4];
        if (last >= 256) {
            /* X1600 places the GL passthrough at slots 1022 and 1023.
             * Relocate straight-line programs into the shared decoder's
             * 256-slot window. Never truncate absolute flow targets. */
            unsigned pos = (out->words[0] >> 10) & 1023, tail = out->words[1];
            if (!s->r500 || out->flow || (out->words[0] >> 30) ||
                pos < first || pos > last || tail < first || tail > last)
                return OPTICS_STATE_RANGE;
            out->words[0] = ((pos - first) << 10) | ((last - first) << 20);
            out->words[1] = tail - first;
        }
        for (unsigned i = first * 4; i < (last + 1) * 4; i++)
            out->words[out->count++] = s->pvs[i];
        return OPTICS_STATE_OK;
    }
    return OPTICS_STATE_UNSUPPORTED;
}
int optics_r300_memory_window(uint32_t location, uint64_t *base, uint64_t *length) {
    if (!base || !length)
        return 0;
    uint64_t start = (uint64_t)(location & 65535) << 16, end = ((uint64_t)(location >> 16) + 1) << 16;
    if (end <= start)
        return 0;
    *base = start;
    *length = end - start;
    return 1;
}
uint64_t optics_r300_generation(const OpticsR300State *s, PtR2ShaderStage stage) {
    return !s ? 0 : stage == PT_R2_SHADER_US ? s->us_generation : s->pvs_generation;
}
/* One PVS memory vector (instruction or constant slot). */
OpticsStateResult optics_r300_pvs_vector(const OpticsR300State *s, unsigned vector, uint32_t out[4]) {
    if (!s || !out || vector >= PVS_WORDS / 4)
        return OPTICS_STATE_RANGE;
    for (unsigned c = 0; c < 4; c++)
        out[c] = s->pvs[vector * 4 + c];
    return OPTICS_STATE_OK;
}
int optics_r300_snapshot_save(const OpticsR300State *s, FILE *f) {
    if (!s || !f)
        return -1;
    return fwrite(s, sizeof *s, 1, f) == 1 ? 0 : -1;
}
int optics_r300_snapshot_load(OpticsR300State *s, FILE *f) {
    if (!s || !f)
        return -1;
    if (fread(s, sizeof *s, 1, f) != 1)
        return -1;
    s->us_generation = ++generations;
    s->pvs_generation = ++generations;
    return 0;
}
