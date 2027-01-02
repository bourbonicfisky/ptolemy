/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Encodings: AMD R3xx 3D Register Reference, US section; AMD R5xx
 * Acceleration 1.5, section 7.5 (R300 straight-line PVS subset). */
#include "shader_ir.h"
#include <stdio.h>
#include <string.h>

#define IR_TAG 0x52325331u
static PtR2ShaderStatus fail(PtR2ShaderError *e, PtR2ShaderStatus s, const uint32_t *w, size_t n, size_t at,
                             const char *why) {
    if (e) {
        memset(e, 0, sizeof(*e));
        e->status = s;
        e->word = (uint32_t)at;
        for (size_t k = 0; k < 4 && at < n && k < n - at; ++k)
            e->raw[e->raw_count++] = w[at + k];
        snprintf(e->reason, sizeof(e->reason), "%s", why);
    }
    return s;
}
static PtR2ShaderOperand ref(unsigned type, unsigned bank, unsigned index) {
    PtR2ShaderOperand r = {0};
    r.type = (uint8_t)type;
    r.bank = (uint8_t)bank;
    r.index = (uint8_t)index;
    for (unsigned k = 0; k < 4; ++k)
        r.swizzle[k] = (uint8_t)k;
    return r;
}
/* Decodes one R300 pixel-shader (US) source selector with its modifier into an IR operand (temporaries, constants,
 * inputs, presubtract). */
static PtR2ShaderOperand us_select(unsigned sel, unsigned mod, bool rgb) {
    PtR2ShaderOperand r = ref(rgb ? PT_R2_F32X3 : PT_R2_F32, PT_R2_ZERO, 0);
    unsigned comp = 0;
    if (rgb) {
        if (sel < 12) {
            r.bank = PT_R2_CS;
            r.index = sel / 4;
            comp = sel % 4;
        } else if (sel < 15) {
            r.bank = PT_R2_AS;
            r.index = sel - 12;
            comp = 4;
        } else if (sel < 19) {
            r.bank = PT_R2_PRESUB_RGB;
            comp = sel - 15;
        } else if (sel == 19) {
            r.bank = PT_R2_PRESUB_ALPHA;
            comp = 4;
        } else if (sel <= 22)
            r.bank = (uint8_t)(PT_R2_ZERO + sel - 20);
        else if (sel < 29) {
            r.bank = PT_R2_CS;
            r.index = (sel - 23) % 3;
            for (unsigned k = 0; k < 3; ++k)
                r.swizzle[k] = (uint8_t)((k + (sel < 26 ? 1 : 2)) % 3);
            comp = 5;
        } else {
            r.bank = PT_R2_CS;
            r.index = sel - 29;
            comp = 6;
        }
        if (comp > 0 && comp < 4)
            for (unsigned k = 0; k < 3; ++k)
                r.swizzle[k] = (uint8_t)(comp - 1);
        if (comp == 4)
            for (unsigned k = 0; k < 3; ++k)
                r.swizzle[k] = 3;
        /* WZY's W comes from the alpha source bank with the same index. */
        if (comp == 6) {
            r.swizzle[0] = 6;
            r.swizzle[1] = 2;
            r.swizzle[2] = 1;
        }
    } else {
        if (sel < 9) {
            r.bank = PT_R2_CS;
            r.index = sel / 3;
            r.swizzle[0] = sel % 3;
        } else if (sel < 12) {
            r.bank = PT_R2_AS;
            r.index = sel - 9;
            r.swizzle[0] = 3;
        } else if (sel < 15) {
            r.bank = PT_R2_PRESUB_RGB;
            r.swizzle[0] = sel - 12;
        } else if (sel == 15) {
            r.bank = PT_R2_PRESUB_ALPHA;
            r.swizzle[0] = 3;
        } else
            r.bank = (uint8_t)(PT_R2_ZERO + sel - 16);
    }
    r.absolute = (uint8_t)((mod >> 1) & 1);
    r.negate = (mod & 1) ? (uint8_t)((1u << r.type) - 1) : 0;
    return r;
}
/* R5xx straight-line texture programs. Keep the RGB and alpha
 * address banks separate, including when RGB swizzles select alpha. */
static bool rv_source(unsigned address, PtR2ShaderOperand *r) {
    address &= 1023;
    if (address < 30)
        *r = ref(4, PT_R2_TEMP, address);
    else if (address >= 256 && address < 256 + 253)
        *r = ref(4, PT_R2_CONSTANT, address - 256);
    else if (address >= 136 && address < 256)
        *r = ref(4, PT_R2_R500_INLINE, address - 128);
    else
        return false;
    return true;
}

static bool rv_arg(unsigned bits, unsigned lanes, PtR2ShaderOperand *r) {
    unsigned slot = bits & 3, mod = bits >> (2 + 3 * lanes);
    *r = ref(lanes, slot == 3 ? PT_R2_PRESUB_RGB : PT_R2_CS, slot == 3 ? 0 : slot);
    r->absolute = mod >> 1 & 1;
    r->negate = (mod & 1) ? (1u << lanes) - 1 : 0;
    /* IR selectors 6 and 7 mean paired alpha and literal half. */
    static const uint8_t selector[] = {0, 1, 2, 6, 4, 7, 5};
    for (unsigned k = 0; k < lanes; k++) {
        unsigned x = bits >> (2 + 3 * k) & 7;
        if (x == 7)
            return false;
        r->swizzle[k] = selector[x];
    }
    return true;
}

/* One ALU or OUT instruction. US_CMN_INST (v[0]): type 1:0, TEX_SEM_WAIT 2, LAST 8, NOP 9, write masks 14:11,
 * output masks 18:15, clamps 20:19, and with ALU_WMASK the ALU result's channel 21 and comparison 24:23.
 * US_ALU_RGB_INST (v[3]) and US_ALU_ALPHA_INST (v[4]): output modifier 28:26, TARGET 30:29, and in bit 31
 * ALU_WMASK (RGB) and W_OMASK (alpha: the alpha result is the fragment's depth).
 * Refused: predication (v[0] 7:3, 22, 27:25), which a TARGET on an instruction that is not an output also
 * belongs to (there it chooses the predicate's comparison); an ALU result taken from a clamped or scaled channel
 * (whether the comparison sees the value before or after is not established). */
static bool rv_alu(PtR2ShaderUS *u, const uint32_t *v, const uint8_t *rgb, const uint8_t *alpha) {
    unsigned rop = v[5] & 15, aop = v[4] & 15;
    unsigned rd = v[5] >> 4 & 255, ad = v[4] >> 4 & 255;
    unsigned mask = v[0] >> 11 & 15, out = v[0] >> 15 & 15;
    unsigned rm = v[3] >> 26 & 7, am = v[4] >> 26 & 7;
    unsigned rt = v[3] >> 29 & 3, at = v[4] >> 29 & 3;
    bool result = v[3] >> 31, depth = v[4] >> 31, output = v[0] & 1, result_alpha = v[0] >> 21 & 1;
    if ((v[0] & ~(0x1ffb05u | (result ? 0x01a00000u : 0u))) || rd >= 30 || ad >= 30 || rm >= 7 || am >= 7 ||
        ((out || rt || at || depth) && !output) || ((out & 7) && rd) || ((out & 8) && ad) || (depth && ad) ||
        (result && (result_alpha ? am || (v[0] >> 20 & 1) : rm || (v[0] >> 19 & 1))) || rop >= 13 || aop >= 12 ||
        rgb[rop] == 255 || alpha[aop] == 255 || (aop == 1 && (rop < 1 || rop > 3)))
        return false;
    unsigned r[] = {v[3], v[3] >> 13, v[5] >> 12};
    unsigned a[] = {v[4] >> 12, v[4] >> 19, v[5] >> 25};
    for (unsigned j = 0; j < 3; j++)
        if (!rv_source(v[1] >> (10 * j), &u->rgb_source[j]) || !rv_source(v[2] >> (10 * j), &u->alpha_source[j]) ||
            !rv_arg(r[j], 3, &u->rgb_arg[j]) || !rv_arg(a[j], 1, &u->alpha_arg[j]))
            return false;
    u->rgb_scale = (int8_t)(rm < 4 ? (int)rm : 3 - (int)rm);
    u->alpha_scale = (int8_t)(am < 4 ? (int)am : 3 - (int)am);
    u->rgb_op = rgb[rop];
    u->alpha_op = alpha[aop];
    u->rgb_presub = v[1] >> 30;
    u->alpha_presub = v[2] >> 30;
    u->rgb_clamp = v[0] >> 19 & 1;
    u->alpha_clamp = v[0] >> 20 & 1;
    u->rgb_temp = rd;
    u->alpha_temp = ad;
    u->rgb_mask = mask & 7;
    u->alpha_mask = mask >> 3;
    u->rgb_output_mask = out & 7;
    u->alpha_output_mask = out >> 3;
    /* A target the instruction does not write stays 0, so one program has one IR. */
    u->rgb_output = out & 7 ? rt : 0;
    u->alpha_output = out & 8 ? at : 0;
    u->depth_mask = depth;
    u->result_write = result;
    u->result_alpha = result && result_alpha;
    u->result_op = result ? v[0] >> 23 & 3 : 0;
    return true;
}

/* One flow control instruction (type 2): US_FC_INST in v[2], US_FC_ADDR in v[3]. Only the conditional forward
 * jumps that make IF, ELSE and ENDIF are taken, in the form whose outcome for a pixel does not depend on the
 * other pixels the hardware runs with it:
 *   IF     JUMP_FUNC 0x0f (jump when the ALU result is false) or 0xf0 (when true), B_OP0 INCR, B_OP1 NONE and
 *          the address after its ENDIF, or B_OP1 INCR and the address after its ELSE;
 *   ELSE   B_ELSE, JUMP_FUNC 0, B_OP0 NONE, B_OP1 DECR, the address after its ENDIF;
 *   ENDIF  JUMP_FUNC 0, B_OP0 DECR, B_OP1 NONE (it never jumps).
 * JUMP_FUNC is indexed by the ALU result (bit 2), the predicate and a boolean constant: the four values above
 * are the ones that read neither of the last two. Refused: LOOP, REP, BREAK and CONTINUE (FC_OP 1 to 7), the
 * address stack (A_OP), backward jumps, any other jump function or counter operation.
 * Returns the PtR2ShaderFlow, 0 when refused; *target is the jump address, an instruction of this image. */
static unsigned rv_flow(const uint32_t *v, unsigned *target) {
    uint32_t inst = v[2], addr = v[3];
    unsigned func = inst >> 8 & 255, stay = inst >> 24 & 3, jump = inst >> 26 & 3;
    bool els = inst >> 4 & 1, any = inst >> 5 & 1;
    if ((v[0] & ~0x404u) != 2 || v[1] || v[4] || v[5] || (inst & 0xe0e000cfu) || (addr & 0x7e00e0e0u))
        return 0;
    *target = addr >> 16 & 511;
    if (!els && !any && (func == 0x0f || func == 0xf0) && stay == 2 && (jump == 0 || jump == 2))
        return func == 0x0f ? PT_R2_FLOW_IF : PT_R2_FLOW_IF_NOT;
    if (els && !any && !func && stay == 0 && jump == 1)
        return PT_R2_FLOW_ELSE;
    if (!els && !func && stay == 1 && jump == 0)
        return PT_R2_FLOW_ENDIF;
    return 0;
}

/* Use T31 for normalized coordinates and T30 for partial samples.
 * The shared interpreter and Metal backend see ordinary multiply steps. */
static void rv_mul(PtR2ShaderStep *step, unsigned at, unsigned src, unsigned dst, unsigned mask,
                   PtR2ShaderOperand scale) {
    step->kind = PT_R2_STEP_US;
    step->word = at;
    PtR2ShaderUS *u = &step->u.us;
    for (unsigned j = 0; j < 3; j++) {
        u->alpha_source[j] = u->rgb_source[j] = ref(4, PT_R2_ZERO, 0);
        u->rgb_arg[j] = ref(3, PT_R2_CS, j);
        u->alpha_arg[j] = ref(1, PT_R2_ZERO, 0);
    }
    u->rgb_source[0] = ref(4, PT_R2_TEMP, src);
    u->rgb_source[1] = scale;
    u->rgb_op = PT_R2_OP_MUL;
    u->rgb_mask = mask & 7;
    u->rgb_temp = dst;
    if (mask & 8) {
        u->alpha_temp = dst;
        u->alpha_mask = 1;
        u->alpha_op = PT_R2_OP_MUL;
        u->alpha_source[0] = ref(4, PT_R2_TEMP, src);
        u->alpha_arg[0] = ref(1, PT_R2_AS, 0);
        u->alpha_arg[0].swizzle[0] = 3;
        u->alpha_arg[1] = ref(1, PT_R2_ONE, 0);
    }
}

/* T31 = the coordinate put together from src by a source swizzle. */
static void rv_route(PtR2ShaderStep *move, unsigned at, unsigned src, unsigned route) {
    rv_mul(move, at, src, 31, 15, ref(4, PT_R2_ONE, 0));
    for (unsigned k = 0; k < 3; ++k)
        move->u.us.rgb_arg[0].swizzle[k] = (route >> (2 * k)) & 3;
    move->u.us.alpha_arg[0].swizzle[0] = route >> 6;
}
/* TEXKILL: the fragment goes when a component of the coordinate is negative. Nothing is sampled. */
static void rv_kill(PtR2ShaderStep *step, unsigned at, unsigned src) {
    step->word = at;
    step->kind = PT_R2_STEP_TEX;
    step->u.tex.op = 2;
    step->u.tex.src = src;
    step->u.tex.dst = step->u.tex.unit = 0;
}
static PtR2ShaderStatus decode_rv(PtR2ShaderIR *p, PtR2ShaderError *e, const uint8_t *rgb, const uint8_t *alpha) {
    const uint32_t *w = p->words;
    unsigned n = p->word_count;
    if (n < 9 || n > 3 + 128 * 6 || (n - 3) % 6 || w[1] || w[2])
        return fail(e, PT_R2_SHADER_LENGTH, w, n, 0, "RV530 program header/length");
    _Static_assert(128 * 3 <= PT_R2_SHADER_STEPS, "RV530 expansion exceeds IR");
    uint8_t pending[30] = {0};
    unsigned reads = 0, group = 0; /* group: the first step of the running texture group */
    /* The open conditionals: the instruction index each one's next ELSE or ENDIF must precede (the IF's or the
     * ELSE's jump address), whether its IF announced an ELSE and whether that has come. */
    struct {
        uint16_t target;
        bool has_else, in_else;
    } nest[32];
    unsigned depth = 0;
    for (unsigned at = 3; at < n; at += 6) {
        const uint32_t *v = w + at;
        if ((v[0] & 3) == 2) {
            unsigned index = (at - 3) / 6, count = (n - 3) / 6, target = 0, op = rv_flow(v, &target);
            /* The last instruction is an output, so an address after an ENDIF is inside the program. */
            if (!op || at + 6 == n || target >= count)
                return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "RV530 flow control other than IF/ELSE/ENDIF");
            if (op == PT_R2_FLOW_IF || op == PT_R2_FLOW_IF_NOT) {
                if (depth == 32 || target <= index + 1)
                    return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "RV530 conditional nesting or jump address");
                nest[depth].target = (uint16_t)target;
                nest[depth].has_else = (v[2] >> 26 & 3) == 2;
                nest[depth++].in_else = false;
            } else if (!depth || nest[depth - 1].target != index + 1 ||
                       (op == PT_R2_FLOW_ELSE
                                ? nest[depth - 1].in_else || !nest[depth - 1].has_else || target <= index + 1
                                : nest[depth - 1].in_else != nest[depth - 1].has_else))
                return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "RV530 ELSE/ENDIF outside its conditional");
            else if (op == PT_R2_FLOW_ELSE) {
                nest[depth - 1].target = (uint16_t)target;
                nest[depth - 1].in_else = true;
            } else
                depth--;
            PtR2ShaderStep *step = &p->step[p->step_count++];
            step->kind = PT_R2_STEP_FLOW;
            step->word = at;
            step->u.flow.op = (uint8_t)op;
            memset(pending, 0, sizeof pending);
            group = p->step_count;
            continue;
        }
        if ((v[0] & 3) != 3) {
            PtR2ShaderStep *step = &p->step[p->step_count++];
            step->kind = PT_R2_STEP_US;
            step->word = at;
            if (!!(v[0] & 256) != (at + 6 == n) || !rv_alu(&step->u.us, v, rgb, alpha))
                return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "RV530 ALU operand or control");
            /* Screen derivatives of a value only some pixels of a quad compute are not defined in Metal. */
            if (depth && (step->u.us.rgb_op == PT_R2_OP_DDX || step->u.us.rgb_op == PT_R2_OP_DDY))
                return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "RV530 derivative inside a conditional");
            /* A fragment whose branch does not write depth would need the rasterizer's, which the body has not. */
            if (depth && step->u.us.depth_mask)
                return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "RV530 depth output inside a conditional");
            if (step->u.us.rgb_output_mask)
                p->outputs |= 1u << step->u.us.rgb_output;
            if (step->u.us.alpha_output_mask)
                p->outputs |= 1u << step->u.us.alpha_output;
            p->writes_depth |= step->u.us.depth_mask;
            memset(pending, 0, sizeof pending);
            group = p->step_count;
            continue;
        }
        unsigned src = v[2] & 255, dst = v[2] >> 16 & 255, unit = v[1] >> 16 & 15;
        unsigned mask = v[0] >> 11 & 15;
        bool unscaled = (v[1] >> 27) & 1;
        unsigned op = (v[1] >> 22) & 7, route = (v[2] >> 8) & 255, swizzle = v[2] >> 24;
        /* Packed XY, XYZ (cube or volume) and XYZW (projective).
         * Only overlapping components in a texture group are a hazard. */
        unsigned lanes = route == 4 ? 3 : route == 0x24 ? 7 : route == 0xe4 ? 15 : 0;
        /* Any other source swizzle, and every lookup that reads Q (projected, biased) or kills unless its
         * coordinate comes as it is: the coordinate is put together in T31 first. */
        bool kill = op == 2, routed = !lanes || ((op == 3 || op == 4 || kill) && route != 0xe4);
        if (routed)
            for (unsigned k = lanes = 0; k < 4; k++)
                lanes |= 1u << ((route >> (2 * k)) & 3);
        /* Quartz uses XYZW for glyphs and, on 10.6.8, XYXW for
         * projected window surfaces. Fold the latter swizzle into the
         * scale step so T31 holds (X/width, Y/height, X, W). */
        bool xyxw = unscaled && op == 3 && route == 0xc4;
        bool projected =
                xyxw ? (mask == 7 || mask == 8 || mask == 15) : op == 3 && route == 0xe4 && (mask == 8 || mask == 15);
        if (at + 6 == n || (v[0] & ~0x7c04u) != 3 || (!mask && !kill) || (v[1] & ~0x0fcf0000u) || op < 1 || op > 4 ||
            (unscaled && ((routed && !xyxw) || kill || unit > 2 || swizzle != 0xe4 ||
                          (!projected && (lanes != 3 || (mask != 15 && !((mask == 7 || mask == 8) && unit)))))) ||
            src >= 30 || dst >= 30 || (!kill && pending[src] & lanes) || v[3] || v[4] || v[5])
            return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "RV530 texture routing");
        /* A lookup takes its level of detail from the neighbouring pixels, which the hardware runs in step and
         * Metal does not inside a branch. TEXKILL samples nothing. */
        if (depth && !kill)
            return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "RV530 texture lookup inside a conditional");
        /* A group's lookups read the registers as they were before it. A kill may test a register an earlier lookup of its
         * group writes (BioShock's characters: the ninth interpolator, its register used again): it goes first. */
        if (kill && pending[src] & lanes) {
            unsigned added = routed ? 2 : 1;
            memmove(&p->step[group + added], &p->step[group], (p->step_count - group) * sizeof *p->step);
            memset(&p->step[group], 0, added * sizeof *p->step);
            p->step_count += added;
            if (routed)
                rv_route(&p->step[group], at, src, route);
            rv_kill(&p->step[group + added - 1], at, routed ? 31 : src);
            continue;
        }
        if (routed && !xyxw)
            rv_route(&p->step[p->step_count++], at, src, route);
        if (kill) {
            rv_kill(&p->step[p->step_count++], at, routed ? 31 : src);
            continue;
        }
        pending[dst] |= mask;
        reads++;
        /* Normalized 2D reads already have UVs. Only pixel coordinates
         * need the reciprocal size constants reserved for units 0..2. */
        if (unscaled) {
            PtR2ShaderStep *scale = &p->step[p->step_count++];
            rv_mul(scale, at, src, 31, projected ? 15 : 3, ref(4, PT_R2_CONSTANT, 255 - unit));
            if (xyxw)
                scale->u.us.rgb_arg[0].swizzle[2] = 0;
        }
        PtR2ShaderStep *step = &p->step[p->step_count++];
        step->word = at;
        step->kind = PT_R2_STEP_TEX;
        step->u.tex.op = op;
        step->u.tex.src = unscaled || routed ? 31 : src;
        bool merge = mask != 15 || swizzle != 0xe4;
        step->u.tex.dst = merge ? 30 : dst;
        step->u.tex.unit = unit;
        p->textures |= 1u << unit;
        if (merge) {
            PtR2ShaderStep *move = &p->step[p->step_count++];
            rv_mul(move, at, 30, dst, mask, ref(4, PT_R2_ONE, 0));
            for (unsigned k = 0; k < 3; ++k)
                move->u.us.rgb_arg[0].swizzle[k] = (swizzle >> (2 * k)) & 3;
            if (mask & 8)
                move->u.us.alpha_arg[0].swizzle[0] = swizzle >> 6;
        }
    }
    (void)reads; /* a program may compute its colour without a texture */
    if (depth)
        return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, 0, "RV530 conditional left open");
    if (!p->outputs && !p->writes_depth)
        return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, 0, "RV530 program without a colour or depth output");
    return PT_R2_SHADER_OK;
}
/* Decodes the R300 pixel shader (US) words into IR: header, texture and ALU instructions, with every reserved or
 * unsupported encoding refused. */
static PtR2ShaderStatus decode_us(PtR2ShaderIR *p, PtR2ShaderError *e) {
    const uint32_t *w = p->words;
    size_t n = p->word_count;
    static const uint8_t rgb_op[13] = {PT_R2_OP_MAD, PT_R2_OP_DP3, PT_R2_OP_DP4, PT_R2_OP_D2A, PT_R2_OP_MIN,
                                       PT_R2_OP_MAX, 255,          PT_R2_OP_CND, PT_R2_OP_CMP, PT_R2_OP_FRC,
                                       PT_R2_OP_SOP, PT_R2_OP_DDX, PT_R2_OP_DDY};
    static const uint8_t alpha_op[12] = {PT_R2_OP_MAD,  PT_R2_OP_DP3,  PT_R2_OP_MIN, PT_R2_OP_MAX,
                                         255,           PT_R2_OP_CND,  PT_R2_OP_CMP, PT_R2_OP_FRC,
                                         PT_R2_OP_EXP2, PT_R2_OP_LOG2, PT_R2_OP_RCP, PT_R2_OP_RSQ};
    if (w[0] == PT_R2_R500_US)
        return decode_rv(p, e, rgb_op, alpha_op);
    if (n < 7)
        return fail(e, PT_R2_SHADER_LENGTH, w, n, 0, "US header is seven words");
    unsigned co = w[2], a0 = co & 63, na = ((co >> 6) & 63) + 1;
    unsigned t0 = (co >> 13) & 31, nt = ((co >> 18) & 31) + 1;
    if ((w[0] & ~11u) || (co & ~0x007fefffu))
        return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, 0, "non-R300 US configuration/offset bits");
    if (a0 + na > 64 || t0 + nt > 32 || n != 7 + nt + 4 * na)
        return fail(e, PT_R2_SHADER_LENGTH, w, n, 2, "US active bank range/length mismatch");
    if (w[1] > 31)
        return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, 1, "US pixel stack above 32 registers");
    unsigned nodes = (w[0] & 3) + 1;
    for (unsigned node = 4 - nodes; node < 4; ++node) {
        uint32_t v = w[3 + node];
        unsigned as = v & 63, ac = ((v >> 6) & 63) + 1;
        unsigned ts = (v >> 12) & 31, tc = ((v >> 17) & 31) + 1;
        if (node == 4 - nodes && !(w[0] & 8))
            tc = 0;
        if ((v & 0xff000000u) || as + ac > na || (tc && ts + tc > nt))
            return fail(e, PT_R2_SHADER_ENCODING, w, n, 3 + node, "US node exceeds captured banks");
        for (unsigned k = ts; tc && k < ts + tc; ++k) {
            size_t at = 7 + k;
            uint32_t t = w[at];
            unsigned op = (t >> 15) & 7;
            if ((t & ~0x0003ffdfu) || op > 4)
                return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "US texture encoding/opcode");
            if (!op)
                continue;
            PtR2ShaderStep *s = &p->step[p->step_count++];
            s->kind = PT_R2_STEP_TEX;
            s->word = (uint32_t)at;
            s->u.tex.op = (uint8_t)op;
            s->u.tex.src = t & 31;
            s->u.tex.dst = (t >> 6) & 31;
            s->u.tex.unit = (t >> 11) & 15;
            if (op != 2)
                p->textures |= 1u << s->u.tex.unit;
        }
        for (unsigned k = as; k < as + ac; ++k) {
            size_t at = 7 + nt + k;
            uint32_t ra = w[at], aa = w[at + na], ri = w[at + 2 * na], ai = w[at + 3 * na];
            unsigned rop = (ri >> 23) & 15, aop = (ai >> 23) & 15;
            /* Not checked: US_ALU_RGB_ADDR bit 31, which AMD's R3xx register guide does not define, and US_ALU_ALPHA_ADDR
             * STAT_WE (31:28), a performance statistic. Panther's window server sets them (u530: 354 draws refused). */
            if (rop >= 13 || (rop >= 11 && !(ri >> 31)) || aop >= 12 || rgb_op[rop] == 255 || alpha_op[aop] == 255 ||
                ((ri >> 27) & 7) == 7 || ((ai >> 27) & 7) == 7)
                return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "US ALU opcode/modifier/address encoding");
            PtR2ShaderStep *s = &p->step[p->step_count++];
            s->kind = PT_R2_STEP_US;
            s->word = (uint32_t)at;
            PtR2ShaderUS *u = &s->u.us;
            u->rgb_op = rgb_op[rop];
            u->alpha_op = alpha_op[aop];
            u->rgb_presub = (ri >> 21) & 3;
            u->alpha_presub = (ai >> 21) & 3;
            unsigned rm = (ri >> 27) & 7, am = (ai >> 27) & 7;
            u->rgb_scale = (int8_t)(rm < 4 ? (int)rm : 3 - (int)rm);
            u->alpha_scale = (int8_t)(am < 4 ? (int)am : 3 - (int)am);
            u->rgb_clamp = (ri >> 30) & 1;
            u->alpha_clamp = (ai >> 30) & 1;
            for (unsigned j = 0; j < 3; ++j) {
                unsigned r = (ra >> (6 * j)) & 63, a = (aa >> (6 * j)) & 63;
                u->rgb_source[j] = ref(4, r & 32 ? PT_R2_CONSTANT : PT_R2_TEMP, r & 31);
                u->alpha_source[j] = ref(4, a & 32 ? PT_R2_CONSTANT : PT_R2_TEMP, a & 31);
                unsigned sel = (ai >> (7 * j)) & 31;
                if (sel > 18)
                    return fail(e, PT_R2_SHADER_ENCODING, w, n, at + 3 * na, "reserved US alpha selector");
                u->rgb_arg[j] = us_select((ri >> (7 * j)) & 31, (ri >> (7 * j + 5)) & 3, true);
                u->alpha_arg[j] = us_select(sel, (ai >> (7 * j + 5)) & 3, false);
            }
            u->rgb_temp = (ra >> 18) & 31;
            u->rgb_mask = (ra >> 23) & 7;
            u->rgb_output = (ra >> 29) & 3;
            u->rgb_output_mask = (ra >> 26) & 7;
            u->alpha_temp = (aa >> 18) & 31;
            u->alpha_mask = (aa >> 23) & 1;
            u->alpha_output = (aa >> 25) & 3;
            u->alpha_output_mask = (aa >> 24) & 1;
            u->depth_mask = (aa >> 27) & 1;
            if (u->rgb_output_mask)
                p->outputs |= 1u << u->rgb_output;
            if (u->alpha_output_mask)
                p->outputs |= 1u << u->alpha_output;
            p->writes_depth |= u->depth_mask;
        }
    }
    return PT_R2_SHADER_OK;
}
/* The US words with what decode_us does not read set to zero: the address words of the nodes not used, the first
 * node's texture range when US_CONFIG gives it no lookups, and the texture and ALU instructions outside every node's
 * range. Tiger's driver leaves other programs' instructions there, and one program then came as many word images
 * (Leopard's desktop: 76 stored programs, 44 different ones). Words that fail decode_us's range checks stay as they are. */
void pt_r2_shader_us_canonical(uint32_t *w, size_t n) {
    if (n < 7 || w[0] == PT_R2_R500_US)
        return;
    unsigned na = ((w[2] >> 6) & 63) + 1, nt = ((w[2] >> 18) & 31) + 1, nodes = (w[0] & 3) + 1;
    if (n != 7 + nt + 4 * (size_t)na)
        return;
    uint64_t alu = 0;
    uint32_t tex = 0;
    for (unsigned node = 4 - nodes; node < 4; ++node) {
        uint32_t v = w[3 + node];
        unsigned as = v & 63, ac = ((v >> 6) & 63) + 1, ts = (v >> 12) & 31, tc = ((v >> 17) & 31) + 1;
        if (node == 4 - nodes && !(w[0] & 8))
            tc = 0;
        if (as + ac > na || (tc && ts + tc > nt))
            return;
        for (unsigned k = as; k < as + ac; ++k)
            alu |= UINT64_C(1) << k;
        for (unsigned k = ts; tc && k < ts + tc; ++k)
            tex |= 1u << k;
    }
    for (unsigned node = 0; node < 4 - nodes; ++node)
        w[3 + node] = 0;
    if (!(w[0] & 8))
        w[3 + 4 - nodes] &= ~(0x3ffu << 12);
    for (unsigned k = 0; k < nt; ++k)
        if (!(tex >> k & 1))
            w[7 + k] = 0;
    for (unsigned k = 0; k < na; ++k)
        if (!(alu >> k & 1))
            for (unsigned b = 0; b < 4; ++b)
                w[7 + nt + b * na + k] = 0;
}
/* Math engine opcodes. Only the IEEE variants share US operation semantics; DX/FF have their own zero rules. */
static uint8_t math_op(unsigned op) {
    switch (op) {
    case 0:
        return PT_R2_OP_NOP;
    /* EXP_BASE2_DX and LOG_BASE2_DX (1, 2) are four-component (the ARB EXP/LOG forms: Tiger's and Leopard's drivers send
     * ARB LOG as 2 - u195 #137); EXP_BASE2_FULL_DX and LOG_BASE2_FULL_DX (11, 12) one value replicated. EXP_BASEE_FF (3; its
     * operand in the third source, as Tiger's fog programs place it), POWER_FUNC_FF (5; base in the first source, exponent
     * in the third), its clamped forms CLAMP_B and CLAMP_B1 (13, 14; Approximation: unclamped) and CLAMP_01 (15), SIN and
     * COS (16, 17). Halo's PVS programs use them. */
    case 1:
        return PT_R2_OP_EXP_DX;
    case 2:
        return PT_R2_OP_LOG_DX;
    case 12:
        return PT_R2_OP_LOG2;
    case 3:
        return PT_R2_OP_EXPE;
    case 5:
    case 13:
    case 14:
        return PT_R2_OP_POW;
    case 15:
        return PT_R2_OP_POW01;
    case 16:
        return PT_R2_OP_SIN;
    case 17:
        return PT_R2_OP_COS;
    case 4:
        return PT_R2_OP_LIT;
    case 6:
        return PT_R2_OP_RCP_DX;
    case 7:
        return PT_R2_OP_RCP_FF;
    case 8:
        return PT_R2_OP_RSQ_DX;
    case 9:
        return PT_R2_OP_RSQ_FF;
    case 10:
        return PT_R2_OP_MUL;
    case 11:
        return PT_R2_OP_EXP2;
    case 18:
        return PT_R2_OP_LOG2;
    case 19:
        return PT_R2_OP_RCP;
    case 20:
        return PT_R2_OP_RSQ;
    default:
        return 255;
    }
}
/* REG_TYPE 1:0 (temporary, input, constant, alternate temporary), ABS 3, OFFSET 12:5. ADDR_MODE is bit 31 (high) and
 * bit 4 (low): 0 absolute, 1 relative to the A0 component ADDR_SEL 30:29 (R5xx Acceleration 7.5); relative is accepted
 * for constants only, the loop-index mode not at all. */
static bool pvs_source(uint32_t x, unsigned type, PtR2ShaderOperand *r) {
    static const uint8_t bank[4] = {PT_R2_TEMP, PT_R2_INPUT, PT_R2_CONSTANT, PT_R2_ALT_TEMP};
    static const unsigned limit[4] = {128, 32, 256, 20};
    unsigned b = x & 3, idx = (x >> 5) & 255, relative = (x >> 4) & 1;
    if ((x & 0x80000000u) || (relative ? b != 2 : (x & 0x60000000u) != 0) || idx >= limit[b])
        return false;
    *r = ref(type, bank[b], idx);
    r->absolute = (x >> 3) & 1;
    if (relative)
        r->relative = (uint8_t)(1 + ((x >> 29) & 3));
    return true;
}
/* Decodes the R300 vertex program (PVS) words into IR: math ops, sources, destinations and flow, refusing
 * unsupported encodings. */
static PtR2ShaderStatus decode_pvs(PtR2ShaderIR *p, PtR2ShaderError *e) {
    const uint32_t *w = p->words;
    size_t n = p->word_count;
    if (n < 2)
        return fail(e, PT_R2_SHADER_LENGTH, w, n, 0, "PVS header is two words");
    unsigned first = w[0] & 1023, last = (w[0] >> 20) & 1023;
    if (last < first || last >= 256 || n != 2 + 4 * (last - first + 1))
        return fail(e, PT_R2_SHADER_LENGTH, w, n, 0, "PVS instruction range/length mismatch");
    if ((w[0] >> 30) || (w[1] & ~1023u))
        return fail(e, PT_R2_SHADER_ENCODING, w, n, 0, "reserved PVS code-control bits");
    static const uint8_t vector_op[15] = {PT_R2_OP_NOP, PT_R2_OP_DP4,   PT_R2_OP_MUL, PT_R2_OP_ADD, PT_R2_OP_MAD,
                                          PT_R2_OP_DST, PT_R2_OP_FRC,   PT_R2_OP_MAX, PT_R2_OP_MIN, PT_R2_OP_SGE,
                                          PT_R2_OP_SLT, PT_R2_OP_M2ADD, 255,          PT_R2_OP_ARL, PT_R2_OP_ARR};
    for (size_t at = 2; at < n; at += 4) {
        uint32_t d = w[at];
        unsigned op = d & 63, dst = (d >> 8) & 15;
        bool math = (d & 64) != 0, dual = (d >> 28) & 1, macro = (d & 128) != 0;
        /* Destination types: temporary 0, A0 1 (FLT2FIX only), output 2, output with X replicated 3, alternate temporary
         * 4. A dual-math step pairs a vector op with the math op in its third source word; its vector half cannot write
         * ATRM. A vector FLT2FIX may write A0 while the scalar half writes ATRM.
         * A macro step is MAD (0) or M2ADD (1) with three distinct temporaries, which the hardware splits into two
         * clocks. */
        if ((d & 0xec001000u) || dst > 4 || (dual && (math || macro || dst == 4)) || (macro && (math || op > 1)))
            return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "PVS macro/predication/relative destination/type");
        uint8_t typed_op = macro      ? (op ? PT_R2_OP_M2ADD : PT_R2_OP_MAD)
                           : math     ? math_op(op)
                           : op == 23 ? PT_R2_OP_MUX_EQ
                           : op < 15  ? vector_op[op]
                                      : 255;
        if (typed_op == 255)
            return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "PVS opcode not implemented in P1a");
        if ((dst == 1) != (typed_op == PT_R2_OP_ARL || typed_op == PT_R2_OP_ARR) || (dst == 1 && ((d >> 13) & 127)))
            return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at, "PVS FLT2FIX other than into A0, or A0 from another op");
        if (dual && (typed_op == PT_R2_OP_MAD || typed_op == PT_R2_OP_M2ADD || typed_op == PT_R2_OP_MUX_EQ))
            return fail(e, PT_R2_SHADER_ENCODING, w, n, at, "PVS dual-math vector op with three sources");
        PtR2ShaderStep *s = &p->step[p->step_count++];
        s->kind = PT_R2_STEP_PVS;
        s->word = (uint32_t)at;
        PtR2ShaderPVS *v = &s->u.pvs;
        v->op = typed_op;
        v->dst_bank = dst == 0 ? PT_R2_TEMP : dst == 4 ? PT_R2_ALT_TEMP : dst == 1 ? PT_R2_ADDR : PT_R2_OUTPUT;
        v->dst = (d >> 13) & 127;
        v->mask = (d >> 20) & 15;
        v->replicate_x = dst == 3;
        v->clamp = (d >> (math ? 25 : 24)) & 1;
        if (v->dst >= (dst == 4 ? 20 : dst != 0 ? 32 : 128))
            return fail(e, PT_R2_SHADER_ENCODING, w, n, at, "PVS output index exceeds OVM/ATRM");
        if ((dst == 2 || dst == 3) && v->mask)
            p->outputs |= 1u << v->dst;
        /* Operands the op does not read (the driver fills them with copies of others, observed: DP4/ADD naming input 18,
         * input 68) are zero: neither decoded nor counted by the interface check or the input/constant counts. The power
         * functions read the base in the first source and the exponent in the third ("IN_B.W is from IN_C.W", R5xx 7.5),
         * not the second: there the driver leaves the exponent's constant index as an input with SPARE_0, beyond the VAP
         * inputs once lights push it past 15 (UT2004's lit models in Leopard: inputs 16 to 33, the draws refused). */
        unsigned used = typed_op == PT_R2_OP_NOP ? 0
                        : typed_op == PT_R2_OP_MAD || typed_op == PT_R2_OP_M2ADD || typed_op == PT_R2_OP_LIT ||
                                        typed_op == PT_R2_OP_POW || typed_op == PT_R2_OP_POW01 ||
                                        typed_op == PT_R2_OP_MUX_EQ
                                ? 3
                        : typed_op == PT_R2_OP_FRC || typed_op == PT_R2_OP_ARL || typed_op == PT_R2_OP_ARR ||
                                        (math && typed_op != PT_R2_OP_MUL)
                                ? 1
                                : 2;
        for (unsigned j = 0; j < (dual ? 2u : 3u); ++j) {
            uint32_t x = w[at + 1 + (j == 0 && !dual && typed_op == PT_R2_OP_EXPE ? 2 : j)];
            if (j >= used || (j == 1 && (typed_op == PT_R2_OP_POW || typed_op == PT_R2_OP_POW01))) {
                v->arg[j] = ref(math ? PT_R2_F32 : PT_R2_F32X4, PT_R2_ZERO, 0);
                continue;
            }
            PtR2ShaderOperand *r = &v->arg[j];
            if (!pvs_source(x, math ? PT_R2_F32 : PT_R2_F32X4, r))
                return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at + 1 + j,
                            "PVS relative source or out-of-range register");
            for (unsigned k = 0; k < 4; ++k) {
                unsigned sw = (x >> (13 + 3 * k)) & 7;
                if (sw > 5)
                    return fail(e, PT_R2_SHADER_ENCODING, w, n, at + 1 + j, "reserved PVS swizzle");
                r->swizzle[k] = (uint8_t)sw;
            }
            if (math) {
                r->swizzle[0] = r->swizzle[3];
                r->negate = (x >> 28) & 1;
            } else
                r->negate = (x >> 25) & 15;
        }
        if (dual) {
            /* The dual math word: source 12:0 as above, SWIZZLE_X 15:13, SWIZZLE_Y 18:16, ATRM destination 20:19,
             * opcode 24:21 with its MSB in bit 2, NEGATE_X 25, NEGATE_Y 26, write lane 28:27. */
            uint32_t x = w[at + 3];
            unsigned sx = (x >> 13) & 7, sy = (x >> 16) & 7;
            v->dual_op = math_op(((x >> 21) & 15) | ((x >> 2) & 1) << 4);
            /* A dual step writes one lane: EXP/LOG DX there stay the replicated full value (as before; unverified) */
            v->dual_op = v->dual_op == PT_R2_OP_EXP_DX ? PT_R2_OP_EXP2
                         : v->dual_op == PT_R2_OP_LOG_DX ? PT_R2_OP_LOG2
                                                         : v->dual_op;
            if (v->dual_op == 255 || v->dual_op == PT_R2_OP_LIT || v->dual_op == PT_R2_OP_POW ||
                v->dual_op == PT_R2_OP_POW01 || !pvs_source(x, PT_R2_F32X4, &v->arg[2]) || v->arg[2].relative ||
                sx > 5 || sy > 5)
                return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, at + 3, "PVS dual math opcode/source not implemented");
            v->arg[2].swizzle[0] = (uint8_t)sx;
            for (unsigned k = 1; k < 4; ++k)
                v->arg[2].swizzle[k] = (uint8_t)sy;
            v->arg[2].negate = (x >> 25) & 3;
            v->dual_dst = (x >> 19) & 3;
            v->dual_lane = (x >> 27) & 3;
            v->dual_clamp = (d >> 25) & 1;
        }
    }
    return PT_R2_SHADER_OK;
}
PtR2ShaderStatus pt_r2_shader_decode(PtR2ShaderStage stage, PtR2ShaderPrecision precision, const uint32_t *w, size_t n,
                                     uint32_t flow, PtR2ShaderIR *p, PtR2ShaderError *e) {
    if (e)
        memset(e, 0, sizeof(*e));
    if (!p || !w || !n || n > PT_R2_SHADER_WORDS)
        return fail(e, PT_R2_SHADER_ARGUMENT, NULL, 0, 0, "null input or word-count bound");
    memset(p, 0, sizeof(*p));
    if ((precision != PT_R2_SHADER_FP32_SEPARATE && precision != PT_R2_SHADER_FP32_FTZ0) ||
        (stage != PT_R2_SHADER_US && stage != PT_R2_SHADER_PVS))
        return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, 0, "unknown stage or precision profile");
    if (flow)
        return fail(e, PT_R2_SHADER_UNSUPPORTED, w, n, 0, "PVS flow control is not straight-line");
    p->stage = stage;
    p->precision = precision;
    p->word_count = (uint32_t)n;
    memcpy(p->words, w, n * sizeof(*w));
    PtR2ShaderStatus s = stage == PT_R2_SHADER_US ? decode_us(p, e) : decode_pvs(p, e);
    if (s == PT_R2_SHADER_OK)
        p->tag = IR_TAG;
    return s;
}
PtR2ShaderStatus pt_r2_shader_validate(const PtR2ShaderIR *p, const PtR2ShaderInterface *i, PtR2ShaderError *e) {
    if (!p || !i || p->tag != IR_TAG || p->word_count > PT_R2_SHADER_WORDS || p->step_count > PT_R2_SHADER_STEPS)
        return fail(e, PT_R2_SHADER_IR, NULL, 0, 0, "invalid IR header");
    /* Re-decoding is bounded and also validates every typed operand, mask,
     * tag and inactive byte. This keeps hand-crafted/corrupted IR from
     * bypassing the raw-word trust boundary in interpreter or emitter. */
    PtR2ShaderIR expected;
    PtR2ShaderStatus s = pt_r2_shader_decode((PtR2ShaderStage)p->stage, (PtR2ShaderPrecision)p->precision, p->words,
                                             p->word_count, 0, &expected, e);
    if (s != PT_R2_SHADER_OK)
        return s;
    if (memcmp(p, &expected, sizeof(*p)))
        return fail(e, PT_R2_SHADER_IR, p->words, p->word_count, 0, "IR differs from canonical decoded program");
    return pt_r2_shader_check_interface(p, i, e);
}
/* Checks a decoded program against its interface (inputs, outputs, textures) before it is compiled for Metal. */
PtR2ShaderStatus pt_r2_shader_check_interface(const PtR2ShaderIR *p, const PtR2ShaderInterface *i, PtR2ShaderError *e) {
    if (!p || !i || p->tag != IR_TAG || p->step_count > PT_R2_SHADER_STEPS)
        return fail(e, PT_R2_SHADER_IR, NULL, 0, 0, "invalid IR header");
    if (i->abi != PT_R2_SHADER_ABI || i->input_count > 32 || !i->output_count || i->output_count > 32 ||
        i->constant_count > 256 || (i->texture_mask & ~65535u) || (p->textures & ~i->texture_mask) ||
        (i->output_count < 32 && (p->outputs >> i->output_count)))
        return fail(e, PT_R2_SHADER_INTERFACE, p->words, p->word_count, 0, "interface ABI/count/binding mismatch");
    for (unsigned u = 0; u < 16; ++u)
        if ((i->texture_mask & (1u << u)) && i->texture_dimension[u] > 2)
            return fail(e, PT_R2_SHADER_INTERFACE, p->words, p->word_count, 0, "unsupported texture dimension");
    for (unsigned k = 0; k < p->step_count; ++k) {
        const PtR2ShaderStep *st = &p->step[k];
        unsigned count = st->kind == PT_R2_STEP_PVS ? 3 : st->kind == PT_R2_STEP_US ? 6 : 0;
        for (unsigned a = 0; a < count; ++a) {
            /* rgb_source/alpha_source are distinct arrays: do not walk
             * off an array object even though the structs are adjacent. */
            const PtR2ShaderOperand *r = st->kind == PT_R2_STEP_PVS ? &st->u.pvs.arg[a]
                                         : a < 3                    ? &st->u.us.rgb_source[a]
                                                                    : &st->u.us.alpha_source[a - 3];
            if ((r->bank == PT_R2_CONSTANT && r->index >= i->constant_count) ||
                (r->bank == PT_R2_INPUT && r->index >= i->input_count))
                return fail(e, PT_R2_SHADER_INTERFACE, p->words, p->word_count, st->word,
                            "source register absent from interface");
        }
    }
    if (e)
        memset(e, 0, sizeof(*e));
    return PT_R2_SHADER_OK;
}
PtR2ShaderStatus pt_r2_shader_key(const PtR2ShaderIR *p, const PtR2ShaderInterface *i, void *data, size_t cap,
                                  size_t *needed, PtR2ShaderError *e) {
    PtR2ShaderStatus s = pt_r2_shader_validate(p, i, e);
    if (s != PT_R2_SHADER_OK)
        return s;
    size_t n = 4 * (9 + 16 + p->word_count);
    if (needed)
        *needed = n;
    if (!data || cap < n)
        return fail(e, PT_R2_SHADER_BUFFER, NULL, 0, 0, "cache-key buffer too small");
    uint8_t *b = data;
    size_t at = 0;
    uint32_t head[9] = {IR_TAG,         p->stage,        p->precision,      p->word_count,  i->abi,
                        i->input_count, i->output_count, i->constant_count, i->texture_mask};
    for (size_t k = 0; k < 9 + 16 + p->word_count; ++k) {
        uint32_t v = k < 9    ? head[k]
                     : k < 25 ? ((i->texture_mask & (1u << (k - 9))) ? i->texture_dimension[k - 9] : 0)
                              : p->words[k - 25];
        for (unsigned j = 0; j < 4; ++j)
            b[at++] = (uint8_t)(v >> (8 * j));
    }
    return PT_R2_SHADER_OK;
}
