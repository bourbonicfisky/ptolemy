/* SPDX-License-Identifier: GPL-2.0-or-later
 * Register facts: AMD R3xx reference, Mesa r300_reg.h and Linux radeon_reg.h.
 * Register shadow and shader upload frontend. Not a complete PCI/2D/VAP/RS device. */
#include "r300_state.h"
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
        if ((v & ~0x7ffu) || (v & 0x7ffu) >= 1536)
            return OPTICS_STATE_RANGE;
        s->upload = v * 4;
        s->upload_valid = 1;
    } else if (a == 0x2208 || a == 0x2204) { /* VAP_PVS_VECTOR_DATA_REG_128 and VAP_PVS_VECTOR_DATA_REG: both fill the
        * next dword at the index; Panther's ATIRadeon9700 uploads its programs and constants through 0x2204 (u515: without
        * it its window-composition draws ran on zero constants, w = 0, NaN positions, the windows garbled) */
        if (!s->upload_valid)
            return OPTICS_STATE_UNKNOWN;
        if (s->upload >= PVS_WORDS)
            return OPTICS_STATE_RANGE;
        if (s->upload < 512 * 4)
            s->pvs_generation = ++generations;
        s->pvs[s->upload++] = v;
    }
    if (a >= 0x4600 && a < 0x4ac0)
        s->us_generation = ++generations;
    if (a == 0x22d0 || a == 0x22d8 || a == 0x22dc)
        s->pvs_generation = ++generations;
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
        if (!(w % 6))
            s->written[w / 6] = 0;
        s->code[w / 6][w % 6] = v;
        s->written[w / 6]++;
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

/* Lower straight-line single-target MAD with a zero addend and an
 * optional 2D LD or projected lookup to the shared shader decoder. */
static OpticsStateResult r500_program(const OpticsR300State *s, OpticsR300Program *out) {
    uint32_t addr = s->reg[0x4630 / 4];
    unsigned first = addr & 65535, end = addr >> 16;
    if (end >= 512 || first > end || end - first > 1 || s->reg[0x4638 / 4])
        return OPTICS_STATE_UNSUPPORTED;
    if (s->written[first] != 6 || s->written[end] != 6)
        return OPTICS_STATE_UNKNOWN;
    const uint32_t *alu = s->code[end];
    /* RGB and alpha each have independent address and selector banks.
     * Support identity RGB/alpha or literal one per multiplicand. */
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
        if ((rgb >> 2) == 0x1b6)
            ri |= 21 << (7 * i);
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
        if (a == 0x2208) {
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
        if (s->r500)
            return r500_program(s, out);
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
        if (last < first || last >= 256)
            return OPTICS_STATE_RANGE;
        out->flow = s->reg[0x22dc / 4];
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
