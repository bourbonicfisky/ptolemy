/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "r300_state.h"
#include "draw.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* A fragment program no draw may use: refused where the registers are read, or handed on as it is and refused by
 * the decoder. */
static int us_refused(const OpticsR300State *s, OpticsR300Program *p) {
    OpticsStateResult state = optics_r300_program(s, PT_R2_SHADER_US, p);
    if (state != OPTICS_STATE_OK)
        return state == OPTICS_STATE_UNSUPPORTED;
    static PtR2ShaderIR ir;
    PtR2ShaderError error;
    return p->words[0] == PT_R2_R500_US &&
           pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE, p->words, p->count, 0, &ir, &error) ==
               PT_R2_SHADER_UNSUPPORTED;
}

static bool sample(void *seen, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    assert(!unit && op == 1 && uv[0] == 0.25f && uv[1] == 0.75f);
    *(int *)seen += 1;
    rgba[0] = 0.25f;
    rgba[1] = 0.5f;
    rgba[2] = 0.75f;
    rgba[3] = 0;
    return true;
}

static bool mask_sample(void *seen, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    assert(!unit && op == 3 && uv[0] == .5f && uv[1] == 1.5f && uv[3] == 2);
    *(int *)seen += 1;
    rgba[0] = rgba[1] = rgba[2] = 0;
    rgba[3] = .25f;
    return true;
}

static bool alpha_sample(void *seen, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    sample(seen, unit, op, uv, rgba);
    rgba[3] = .75f;
    return true;
}

static void single_mad(OpticsR300State *s) {
    // Snow Leopard Finder. Sample + (-sample * C1.x), including alpha.
    const uint32_t code[] = {0x7807, 0xe400000, 0xe4000400, 0, 0, 0,
                             0x78105, 0x10040400, 0x10040000, 0x2a20, 0xac000, 0x18220000};
    assert(optics_r500_write(s, 0x4630, 0x10000) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 12; ++i)
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
    OpticsR300Program p;
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    pt_r2_shader_us_canonical(p.words, p.count);
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 1, 4, 256, 1, {0}};
    PtR2ShaderIO io = {.input = {{64, 96, 0, 1}},
                       .constant = {[1] = {.25f, .5f, .75f, 1}, [255] = {1.f / 256, 1.f / 128, 1, 1}}};
    int seen = 0;
    assert(pt_r2_shader_run(&ir, &iface, &io, alpha_sample, &seen, &error) == PT_R2_SHADER_OK);
    assert(seen == 1 && io.output[0][0] == .1875f && io.output[0][1] == .375f &&
           io.output[0][2] == .5625f && io.output[0][3] == .5625f);
    char msl[65536];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
}

static void projected_mask(OpticsR300State *s) {
    /* Vertex colour in temp 0, unscaled projective coordinates in temp 1.
     * The lookup replaces only temp 1 alpha. OUT multiplies the alphas. */
    const uint32_t code[] = {0x4007, 0xec00000, 0xe401e401, 0, 0, 0,
                             0x78105, 0x10040000, 0x10000400, 0xdb0220, 0x68c000, 0x20490000};
    assert(optics_r500_write(s, 0x4630, 0x10000) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 12; ++i)
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
    OpticsR300Program p;
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    pt_r2_shader_us_canonical(p.words, p.count);
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 2, 4, 32, 1, {0}};
    PtR2ShaderIO io = {.input = {{.25f, .5f, .75f, .5f}, {128, 192, 0, 2}},
                       .constant = {[31] = {1.f / 256, 1.f / 128, 1, 1}}};
    int seen = 0;
    assert(pt_r2_shader_run(&ir, &iface, &io, mask_sample, &seen, &error) == PT_R2_SHADER_OK);
    assert(seen == 1 && io.output[0][0] == .25f && io.output[0][1] == .5f &&
           io.output[0][2] == .75f && io.output[0][3] == .125f);
    char msl[65536];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    /* Changing the mask to RGB would consume the previous alpha. */
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 6; ++i)
        assert(optics_r500_write(s, 0x4254, i ? code[i] : 0x3807) == OPTICS_STATE_OK);
    assert(us_refused(s, &p));
    /* Finder alpha-only lookup, with literal zero RGB. */
    const uint32_t alpha[] = {0x4007, 0x6400000, 0xe4000400, 0, 0, 0,
                              0x78105, 0x10040100, 0x10040000, 0xdb0490, 0xc0c000, 0x20490000};
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 12; ++i)
        assert(optics_r500_write(s, 0x4254, alpha[i]) == OPTICS_STATE_OK);
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    pt_r2_shader_us_canonical(p.words, p.count);
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    io.input[0][0] = .25f;
    io.input[0][1] = .75f;
    seen = 0;
    assert(pt_r2_shader_run(&ir, &iface, &io, alpha_sample, &seen, &error) == PT_R2_SHADER_OK);
    assert(seen == 1 && io.output[0][0] == 0 && io.output[0][1] == 0 &&
           io.output[0][2] == 0 && io.output[0][3] == .75f);
}

/* System Preferences uses a projected rectangle mask in two forms.
 * T1 supplies the coordinates. The alpha destination aliases either
 * the coordinates or the incoming colour, whose RGB must survive. */
static void quartz_glyphs(OpticsR300State *s) {
    for (unsigned dst = 0; dst <= 1; ++dst) {
        const uint32_t code[] = {
            0x4007, 0xec00000, 0xe400e401 | dst << 16, 0, 0, 0,
            0x1f8105, 0x10040000, dst ? 0x10000001 : 0x10040000,
            0x6d8220, dst ? 0x60d000 : 0xc0c000, 0x20490000
        };
        optics_r300_state_reset(s);
        assert(optics_r500_write(s, 0x4630, 0x10000) == OPTICS_STATE_OK);
        assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
        for (unsigned i = 0; i < 12; ++i)
            assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
        OpticsR300Program p;
        assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
        PtR2ShaderIR ir;
        PtR2ShaderError error;
        assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                                   p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
        PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 2, 4, 256, 1, {0}};
        PtR2ShaderIO io = {.input = {{.25f, .5f, .75f, .5f}, {128, 192, 0, 2}},
                           .constant = {[255] = {1.f / 256, 1.f / 128, 1, 1}}};
        int seen = 0;
        assert(pt_r2_shader_run(&ir, &iface, &io, mask_sample, &seen, &error) == PT_R2_SHADER_OK);
        assert(seen == 1 && io.output[0][0] == .0625f && io.output[0][1] == .125f &&
               io.output[0][2] == .1875f && io.output[0][3] == (dst ? .125f : .25f));
    }
    puts("PASS projected Quartz glyph coverage, both alpha destinations");
}

static bool window_sample(void *seen, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    assert(!unit && op == 3 && uv[0] == .5f && uv[1] == 1.5f && uv[2] == 128 && uv[3] == 2);
    ++*(int *)seen;
    rgba[0] = .25f;
    rgba[1] = .5f;
    rgba[2] = .75f;
    rgba[3] = .125f;
    return true;
}

/* WindowServer on 10.6.8 samples a rectangle with XYXW. The opaque
 * program supplies literal one for alpha, the other uses sampled W. */
static void quartz_windows(OpticsR300State *s) {
    for (unsigned opaque = 0; opaque < 2; ++opaque) {
        const uint32_t code[] = {
            opaque ? 0x3807 : 0x7807, 0x0ec00000, 0xe400c400, 0, 0, 0,
            0x78105, 0x10040000, opaque ? 0x10040100 : 0x10040000,
            0xdb0220, opaque ? 0xc18000 : 0xc0c000, 0x20490000
        };
        optics_r300_state_reset(s);
        assert(optics_r500_write(s, 0x4630, 0x10000) == OPTICS_STATE_OK);
        assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
        for (unsigned i = 0; i < 12; ++i)
            assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
        OpticsR300Program p;
        assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
        PtR2ShaderIR ir;
        PtR2ShaderError error;
        assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                                   p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
        PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 1, 4, 256, 1, {0}};
        PtR2ShaderIO io = {.input = {{128, 192, 17, 2}},
                           .constant = {[255] = {1.f / 256, 1.f / 128, 1, 1}}};
        int seen = 0;
        assert(pt_r2_shader_run(&ir, &iface, &io, window_sample, &seen, &error) == PT_R2_SHADER_OK);
        assert(seen == 1 && io.output[0][0] == .25f && io.output[0][1] == .5f &&
               io.output[0][2] == .75f && io.output[0][3] == (opaque ? 1.f : .125f));
        char msl[65536];
        size_t needed;
        assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    }
    puts("PASS 10.6.8 Quartz projected windows, opaque and translucent");
}

static bool filter_sample(void *seen, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    int tap = (*(int *)seen)++;
    assert(tap < 9 && !unit && op == 1);
    assert(uv[0] == (4 + tap) / 16.f && uv[1] == .25f);
    rgba[0] = uv[0];
    rgba[1] = .5f;
    rgba[2] = 0;
    rgba[3] = .25f;
    return true;
}

static void filter(OpticsR300State *s) {
    /* Horizontal WindowServer filter. Two groups of LDs, with a
     * coordinate still live across the first eight samples. */
    static const uint32_t code[][6] = {
        {0x1800, 0x10040400, 0x10040100, 0xdb2420, 0x810000, 0x20421010},
        {0x1800, 0x90000101, 0x10040100, 0xdb0423, 0x810000, 0x20498000},
        {0x1800, 0x10040800, 0x10040100, 0xdb2420, 0x810000, 0x20421020},
        {0x1800, 0x90000102, 0x10040100, 0xdb0423, 0x810000, 0x20498030},
        {0x1800, 0x10040803, 0x10040100, 0xdb2420, 0x810000, 0x20421040},
        {0x1800, 0x90000d02, 0x10040100, 0xdb0423, 0x810000, 0x20498050},
        {0x1800, 0x10040805, 0x10040100, 0xdb2420, 0x810000, 0x20421060},
        {0x1800, 0x90001502, 0x10040100, 0xdb0423, 0x810000, 0x20498070},
        {0x7c03, 0xc400000, 0xe4010401, 0x0, 0x0, 0x0},
        {0x7803, 0xc400000, 0xe4000400, 0x0, 0x0, 0x0},
        {0x7803, 0xc400000, 0xe4020402, 0x0, 0x0, 0x0},
        {0x7803, 0xc400000, 0xe4030403, 0x0, 0x0, 0x0},
        {0x7803, 0xc400000, 0xe4040404, 0x0, 0x0, 0x0},
        {0x7803, 0xc400000, 0xe4050405, 0x0, 0x0, 0x0},
        {0x7803, 0xc400000, 0xe4060406, 0x0, 0x0, 0x0},
        {0x7807, 0xe400000, 0xe4080407, 0x0, 0x0, 0x0},
        {0x5804, 0x10041407, 0x10040001, 0xdb0420, 0x8c010, 0x20498070},
        {0x7800, 0x10641401, 0x10000400, 0x2220, 0x10c000, 0x1a490010},
        {0x3800, 0x141800, 0x10040100, 0x2220, 0x810000, 0x20222000},
        {0x7800, 0x41c02, 0x10000002, 0x2220, 0x8c000, 0x1a222000},
        {0x7800, 0x42003, 0x10000003, 0x2220, 0x8c000, 0x1a222000},
        {0x7c07, 0xe400000, 0xe4010407, 0x0, 0x0, 0x0},
        {0x7800, 0x43404, 0x10000004, 0x2220, 0x8c000, 0x1a222000},
        {0x7800, 0x43805, 0x10000005, 0x2220, 0x8c000, 0x1a222000},
        {0x7800, 0x43c06, 0x10000006, 0x2220, 0x8c000, 0x1a222000},
        {0x7800, 0x44008, 0x10000008, 0x2220, 0x8c000, 0x1a222000},
        {0x7804, 0x44801, 0x10000001, 0x2220, 0x8c000, 0x1a222000},
        {0x78101, 0x10044c00, 0x10040000, 0x2220, 0x8c000, 0x20490000},
    };
    optics_r300_state_reset(s);
    assert(optics_r500_write(s, 0x4630, 27 << 16) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 28; i++)
        for (unsigned j = 0; j < 6; j++)
            assert(optics_r500_write(s, 0x4254, code[i][j]) == OPTICS_STATE_OK);
    OpticsR300Program p;
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    pt_r2_shader_us_canonical(p.words, p.count);
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 1, 4, 32, 1, {0}};
    PtR2ShaderIO io = {.input = {{8, 4, 0, 1}},
                       .constant = {[1] = {-4}, [2] = {1}, [31] = {1.f / 16, 1.f / 16, 1, 1}}};
    for (unsigned i = 5; i <= 18; ++i)
        io.constant[i][0] = 1.f / 16;
    io.constant[19][0] = 1;
    int seen = 0;
    assert(pt_r2_shader_run(&ir, &iface, &io, filter_sample, &seen, &error) == PT_R2_SHADER_OK);
    assert(seen == 9 && io.output[0][0] == 9.f / 32 && io.output[0][1] == 9.f / 32 &&
           io.output[0][2] == 0 && io.output[0][3] == 9.f / 64);
    char msl[65536];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    assert(optics_r500_write(s, 0x4250, 8) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4254, 0x3803) == OPTICS_STATE_OK);
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_UNKNOWN);
    for (unsigned j = 1; j < 6; ++j)
        assert(optics_r500_write(s, 0x4254, code[8][j]) == OPTICS_STATE_OK);
    assert(us_refused(s, &p));
}

static void high_pvs(OpticsR300State *s) {
    /* GL's immediate XYZW + RGBA passthrough ends at the last code slot. */
    const uint32_t code[] = {0xf00202, 0xd10001, 0x16da001, 0x16da001,
                             0xf02202, 0xd10021, 0x16da021, 0x16da021};
    optics_r300_state_reset(s);
    assert(optics_r500_write(s, 0x22d0, 0x3ffffbfe) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x22d8, 1023) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x2200, 1022) == OPTICS_STATE_OK);
    uint64_t gen = optics_r300_generation(s, PT_R2_SHADER_PVS);
    for (unsigned i = 0; i < 8; ++i)
        assert(optics_r500_write(s, 0x2208, code[i]) == OPTICS_STATE_OK);
    assert(gen != optics_r300_generation(s, PT_R2_SHADER_PVS));
    OpticsR300Program p;
    assert(optics_r300_program(s, PT_R2_SHADER_PVS, &p) == OPTICS_STATE_OK);
    assert(p.count == 10 && p.words[0] == (1 << 20) && p.words[1] == 1);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    assert(pt_r2_shader_decode(PT_R2_SHADER_PVS, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    assert(ir.outputs == 3);
    /* Sparse RV530 streams may reach slot 31, despite only sixteen
     * attributes being active. Keep an unbound input distinct. */
    OpticsR300Program packed = p;
    packed.words[7] = (packed.words[7] & ~(255u << 5)) | (31u << 5);
    uint32_t slots = 1u | (1u << 31);
    assert(optics_r500_pack_inputs(&packed, &slots));
    assert(slots == (3u | (1u << 31)));
    assert((packed.words[7] >> 5 & 255) == 2);
    assert((packed.words[8] >> 5 & 255) == 1);
    assert(pt_r2_shader_decode(PT_R2_SHADER_PVS, PT_R2_SHADER_FP32_SEPARATE,
                               packed.words, packed.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    slots = 0x1ffff;
    assert(!optics_r500_pack_inputs(&packed, &slots));
    gen = optics_r300_generation(s, PT_R2_SHADER_PVS);
    assert(optics_r500_write(s, 0x2200, 1022) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 8; ++i)
        assert(optics_r500_write(s, 0x2208, code[i]) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x22d0, 0x3ffffbfe) == OPTICS_STATE_OK);
    assert(gen == optics_r300_generation(s, PT_R2_SHADER_PVS));
    assert(optics_r500_write(s, 0x2200, 1022) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x2200, 1536) == OPTICS_STATE_RANGE);
    assert(optics_r500_write(s, 0x2204, 0) == OPTICS_STATE_UNKNOWN);
    assert(optics_r500_write(s, 0x2208, 0) == OPTICS_STATE_UNKNOWN);
    assert(gen == optics_r300_generation(s, PT_R2_SHADER_PVS));
    assert(optics_r500_write(s, 0x22dc, 1) == OPTICS_STATE_OK);
    assert(optics_r300_program(s, PT_R2_SHADER_PVS, &p) == OPTICS_STATE_RANGE);
    assert(optics_r500_write(s, 0x22dc, 0) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x22d0, 0x3ffff800) == OPTICS_STATE_OK);
    assert(optics_r300_program(s, PT_R2_SHADER_PVS, &p) == OPTICS_STATE_RANGE);
}

/* WindowServer's colour transforms and five-tap program, captured on
 * 10A433. Exercise the shared evaluator and Metal source generator. */
static const uint32_t lut[] = {
    0x00003807, 0x0a400000, 0xe4000400, 0x00000000, 0x00000000, 0x00000000,
    0x00005804, 0x10040000, 0x10025088, 0x000f04c8, 0x00c0d020, 0x20490010,
    0x00001800, 0x10040000, 0x10040088, 0x000f04c0, 0x00810000, 0x20490030,
    0x00001800, 0x10040000, 0x10040088, 0x000f04c4, 0x00810000, 0x20490000,
    0x00002403, 0x00410000, 0xe4000401, 0x00000000, 0x00000000, 0x00000000,
    0x00000803, 0x00410000, 0xe4010403, 0x00000000, 0x00000000, 0x00000000,
    0x00001007, 0x02410000, 0xe4010400, 0x00000000, 0x00000000, 0x00000000,
    0x00002004, 0x10040000, 0x10040100, 0x00db0290, 0x00810000, 0x20490010,
    0x00000800, 0x10040801, 0x10040100, 0x00442220, 0x00810000, 0x20490021,
    0x00004800, 0x10040c01, 0x10040002, 0x00442220, 0x00c0c000, 0x20490001,
    0x00004800, 0x10041001, 0x10040002, 0x00442220, 0x00c0c010, 0x20490011,
    0x00001403, 0x04410000, 0xe4000c00, 0x00000000, 0x00000000, 0x00000000,
    0x00002003, 0x04410000, 0xe4000c01, 0x00000000, 0x00000000, 0x00000000,
    0x00000807, 0x06410000, 0xe4000c02, 0x00000000, 0x00000000, 0x00000000,
    0x00078105, 0x10040000, 0x10040100, 0x00db0220, 0x00c18000, 0x20490000,
};
static const uint32_t cube[] = {
    0x00003807, 0x0a400000, 0xe4000400, 0x00000000, 0x00000000, 0x00000000,
    0x00003804, 0x10040800, 0x10040088, 0x00002220, 0x00810000, 0x2036c000,
    0x00003c07, 0x06410000, 0xc6002400, 0x00000000, 0x00000000, 0x00000000,
    0x00078105, 0x10040000, 0x10040100, 0x00db0220, 0x00c18000, 0x20490000,
};
static const uint32_t taps[] = {
    0x00002803, 0x0c400000, 0xc6020402, 0x00000000, 0x00000000, 0x00000000,
    0x00002803, 0x0c400000, 0xe4030403, 0x00000000, 0x00000000, 0x00000000,
    0x00002803, 0x0c400000, 0xc6040404, 0x00000000, 0x00000000, 0x00000000,
    0x00002803, 0x0c400000, 0xe4050405, 0x00000000, 0x00000000, 0x00000000,
    0x00005007, 0x0e400000, 0xe4020400, 0x00000000, 0x00000000, 0x00000000,
    0x00005804, 0x10000800, 0x10040002, 0x00970420, 0x00c25020, 0x18490000,
    0x00007800, 0x10040000, 0x10040100, 0x00920020, 0x00c18060, 0x20490009,
    0x00006800, 0x00000c02, 0x10040101, 0x00db2280, 0x00d2c000, 0x0c889020,
    0x00005800, 0x40100101, 0x10040100, 0x009204d8, 0x00110036, 0x16423008,
    0x00006800, 0x00101404, 0x10040000, 0x00db2280, 0x00510006, 0x18889010,
    0x00004800, 0x00100800, 0x10000c02, 0x00018480, 0x00006020, 0x1a485060,
    0x00006800, 0x00000c02, 0x00000402, 0x0050030c, 0x0030d010, 0x1c089020,
    0x00043a01, 0x10001401, 0x10040002, 0x0040036c, 0x00c18000, 0x20049010,
    0x00003000, 0x50000801, 0x10040001, 0x00426360, 0x00810000, 0x20230060,
    0x00008001, 0x10040c06, 0x10040c06, 0x00442220, 0x0068c001, 0x20490002,
    0x00010001, 0x10041006, 0x10041006, 0x00442220, 0x0068c001, 0x20490002,
    0x00020101, 0x10041406, 0x10041406, 0x00442220, 0x0068c001, 0x20490002,
};

static bool lut_sample(void *state, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    int i = (*(int *)state)++;
    assert(op == 1 && unit == (i != 0));
    if (!i) {
        assert(uv[0] == .25f && uv[1] == .75f);
        rgba[0] = .125f;
        rgba[1] = .25f;
        rgba[2] = .5f;
    } else {
        static const float x[] = {0, .5f, .125f, .25f, .25f, .5f, .125f};
        assert(i <= 6 && uv[0] == x[i]);
        assert(uv[1] == (i < 4 ? 1.f : 3.f) / 64);
        rgba[0] = rgba[1] = rgba[2] = uv[0];
    }
    rgba[3] = 1;
    return true;
}

static bool upper_sample(void *state, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    float lower[4] = {uv[0], uv[1] - (unit ? 4.f/64 : 0), uv[2], uv[3]};
    return lut_sample(state, unit, op, lower, rgba);
}

static bool cube_sample(void *state, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    int i = (*(int *)state)++;
    assert(op == 1 && unit == i && i <= 1);
    if (i)
        assert(uv[0] == .25f + 1.f/64 && uv[1] == .5f + 1.f/64 && uv[2] == .75f + 1.f/64);
    rgba[0] = .25f;
    rgba[1] = .5f;
    rgba[2] = .75f;
    rgba[3] = 0;
    return true;
}

static bool five_samples(void *state, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    int i = (*(int *)state)++;
    assert(!unit && op == 1 && i < 5);
    assert(uv[0] == (i == 4 ? 0 : i + 2) / 8.f && uv[1] == .5f);
    rgba[0] = uv[0];
    rgba[1] = .25f;
    rgba[2] = .75f;
    rgba[3] = .5f;
    return true;
}

/* Snow Leopard menu gradient, with quad derivatives in the RGB lanes. */
static const uint32_t menu_gradient[] = {
    0x00000800, 0x10040001, 0x10040100, 0x00840420, 0x00810000, 0x20490021,
    0x00005800, 0x10000801, 0x10040100, 0x019b0420, 0x00101013, 0x2049002b,
    0x00005800, 0x10040001, 0x10040001, 0x019b0420, 0x0084c02b, 0x2049001c,
    0x00005800, 0x10000402, 0x10000801, 0x00db3420, 0x006ac010, 0x31421010,
    0x00001800, 0x10040001, 0x10040100, 0x00802420, 0x00810000, 0x20490015,
    0x00004000, 0x10040001, 0x10040100, 0x00920490, 0x00200023, 0x20490000,
    0x00006000, 0x10040100, 0x10000402, 0x00b60300, 0x0080c01a, 0x20301010,
    0x00104000, 0x10040001, 0x10040001, 0x00920490, 0x00608010, 0x20490000,
    0x00078105, 0x10040000, 0x10000001, 0x006d8220, 0x0060d000, 0x20490000
};

/* First strict refusal after the retail Finder login. */
static const uint32_t derivatives[] = {
    0x00007807, 0x06400000, 0xe4010401, 0x00000000, 0x00000000, 0x00000000,
    0x00005804, 0x10040002, 0x10000400, 0x019b0420, 0x0068c000, 0x2049003b,
    0x00001800, 0x10040002, 0x10040100, 0x019b0420, 0x00810000, 0x2049004c,
    0x00001800, 0x10001003, 0x10040100, 0x00db3420, 0x00810000, 0x21421030,
    0x00001800, 0x10040403, 0x10040100, 0x00802420, 0x00810000, 0x20490035,
    0x00005800, 0x10000c02, 0x10040100, 0x00db1c20, 0x0080104a, 0x204d8020,
    0x00001800, 0x10000803, 0x10040100, 0x00968420, 0x00810000, 0x20421020,
    0x00001000, 0x10040003, 0x10040100, 0x00920490, 0x0080404a, 0x2049004a,
    0x00081800, 0x10000804, 0x10040004, 0x00858421, 0x00810000, 0x20490020,
    0x00007800, 0x00200400, 0x10040100, 0x00442220, 0x00302010, 0x20490000,
    0x00078101, 0x10040000, 0x10000001, 0x0044036c, 0x0068c000, 0x20490000,
};

/* Project a sampled coordinate through two rows with DP4(x, y, 0, 1).
 * Double the first result with the RV530 RGB output modifier. */
static const uint32_t xy_dot[] = {
    0x7807, 0x06400000, 0xe4000400, 0, 0, 0,
    0x0804, 0x10000101, 0x10040101, 0x04440421, 0x00619081, 0x20490082,
    0x1000, 0x10000102, 0x10040102, 0x00440421, 0x00619081, 0x20490082,
    0x78101, 0x10040008, 0x10040008, 0x00db0220, 0x00c0c000, 0x20490000,
};

static void multi(OpticsR300State *s, const uint32_t *code, unsigned n) {
    optics_r300_state_reset(s);
    assert(optics_r500_write(s, 0x4630, (n - 1) << 16) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 6*n; ++i)
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
    OpticsR300Program p;
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    pt_r2_shader_us_canonical(p.words, p.count);
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 6, 4, 32, ir.textures, {0}};
    if (code == cube)
        iface.texture_dimension[1] = 1;
    static char msl[524288];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    if (code == xy_dot) {
        PtR2ShaderIO io = {.input = {{.25f, .75f}},
                           .constant = {[1] = {1, 0, 4, .125f}, [2] = {0, 1, 2, .25f}}};
        int seen = 0;
        assert(pt_r2_shader_run(&ir, &iface, &io, sample, &seen, &error) == PT_R2_SHADER_OK);
        assert(seen == 1 && io.output[0][0] == .75f && io.output[0][1] == .75f);
    } else if (code == derivatives || code == menu_gradient) {
        assert(pt_r2_shader_needs_quad(&ir));
        assert(strstr(msl, "dfdx(") && strstr(msl, "dfdy("));
        PtR2ShaderIO io = {0};
        int seen = 0;
        assert(pt_r2_shader_run(&ir, &iface, &io, sample, &seen, &error) == PT_R2_SHADER_UNSUPPORTED);
        assert(!seen);
        assert(pt_r2_shader_msl(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_UNSUPPORTED);
        assert(!needed && !msl[0]);
        if (code == menu_gradient) return;
        unsigned na = ((p.words[2] >> 6) & 63) + 1;
        unsigned nt = ((p.words[2] >> 18) & 31) + 1;
        for (unsigned i = 0; i < na; i++)
            p.words[7 + nt + 2*na + i] &= 0x7fffffffu;
        assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                                   p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_UNSUPPORTED);
    } else if (code == taps) {
        int seen = 0;
        /* Select the homogeneous component with three different scales. */
        PtR2ShaderIO io = {.constant = {[3] = {0, 0, 0, .25f}, [4] = {0, 0, 0, .5f},
                                       [5] = {0, 0, 0, .75f}, [31] = {.125f, .125f, 1, 1}}};
        for (int j = 0; j < 6; j++) {
            io.input[j][0] = j;
            io.input[j][1] = 4;
        }
        assert(pt_r2_shader_run(&ir, &iface, &io, five_samples, &seen, &error) == PT_R2_SHADER_OK);
        assert(seen == 5 && io.output[0][0] == .25f && io.output[0][1] == .5f &&
               io.output[0][2] == .75f && io.output[0][3] == 1);
    } else {
        int seen = 0;
        PtR2ShaderIO io = {.input = {{64, 96}}, .constant = {
            [2] = {1}, [3] = {0, 1}, [4] = {0, 0, 1}, [31] = {1.f/256, 1.f/128, 1, 1}}};
        assert(pt_r2_shader_run(&ir, &iface, &io, code == cube ? cube_sample : code == lut ? lut_sample : upper_sample,
                                &seen, &error) == PT_R2_SHADER_OK);
        assert(io.output[0][3] == 1);
        if (code == cube)
            assert(seen == 2 && io.output[0][0] == .75f && io.output[0][1] == .5f && io.output[0][2] == .25f);
        else
            assert(seen == 7 && io.output[0][0] == .125f && io.output[0][1] == .25f && io.output[0][2] == .5f);
    }
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 6; ++i)
        assert(optics_r500_write(s, 0x4254, i == 2 ? code[i] | 15 : code[i]) == OPTICS_STATE_OK);
    /* A coordinate register the bank translation has no room for: the program goes on as it is. */
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK && p.words[0] == PT_R2_R500_US);
    PtR2ShaderStatus as_is = pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE, p.words, p.count, 0,
                                                 &ir, &error);
    assert(as_is == PT_R2_SHADER_OK || as_is == PT_R2_SHADER_UNSUPPORTED);
}

/* First rejected fragment program from the strict79trace desktop. */
static const uint32_t desktop_filter[] = {
    0x00004000, 0x10140000, 0x10040100, 0x00920490, 0x00080000, 0x04490000,
    0x00004000, 0x10040100, 0x10040000, 0x00920490, 0x0080c017, 0x20490000,
    0x00000800, 0x10040100, 0x10000400, 0x00db200c, 0x00810000, 0x2080d000,
    0x00004000, 0x10040000, 0xd0040000, 0x00920490, 0x00c0f000, 0x00490000,
    0x00000800, 0x90300106, 0x10340100, 0x00444423, 0x0071b011, 0x20490012,
    0x00001000, 0x90400106, 0x10440100, 0x00444423, 0x0071b011, 0x20490012,
    0x00000800, 0x90300105, 0x10340100, 0x00444423, 0x0071b021, 0x20490022,
    0x00001000, 0x90400105, 0x10440100, 0x00444423, 0x0071b021, 0x20490022,
    0x00000800, 0x90300107, 0x10340100, 0x00444423, 0x0071b031, 0x20490032,
    0x00001000, 0x90400107, 0x10440100, 0x00444423, 0x0071b031, 0x20490032,
    0x00000800, 0x90300102, 0x10340100, 0x00444423, 0x0071b041, 0x20490042,
    0x00001000, 0x90400102, 0x10440100, 0x00444423, 0x0071b041, 0x20490042,
    0x00004000, 0x10040100, 0x1003e000, 0x00920490, 0x0068c010, 0x20490000,
    0x00000800, 0x10040108, 0x10000508, 0x004404ad, 0x00619001, 0x20490002,
    0x00001000, 0x10040109, 0x10000509, 0x004404ad, 0x00619001, 0x20490002,
    0x00007c03, 0x0c410000, 0xe4000400, 0x00000000, 0x00000000, 0x00000000,
    0x00007803, 0x0c400000, 0xe4010401, 0x00000000, 0x00000000, 0x00000000,
    0x00007803, 0x0c400000, 0xe4020402, 0x00000000, 0x00000000, 0x00000000,
    0x00007803, 0x0c400000, 0xe4030403, 0x00000000, 0x00000000, 0x00000000,
    0x00007807, 0x0e400000, 0xe4040404, 0x00000000, 0x00000000, 0x00000000,
    0x00007804, 0x10000400, 0x10040001, 0x00442124, 0x00604010, 0x20490010,
    0x00007800, 0x00100800, 0x10000402, 0x00442248, 0x00608010, 0x1a222010,
    0x00007800, 0x00100c00, 0x10000403, 0x01442000, 0x01600010, 0x1a222000,
    0x00078101, 0x10000004, 0x00101000, 0x0144036c, 0x0168c000, 0x1c221000,
};

static bool desktop_sample(void *state, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    int i = (*(int *)state)++;
    assert(i < 5 && op == 1 && unit == (i == 0));
    /* Unit 1 uses 4x8 pixel coordinates, unit 0 uses 8x16. */
    assert(uv[0] == (i ? .25f : .5f) && uv[1] == (i ? .125f : .25f));
    const float weights[] = {0, .5f, .5f, 0};
    for (int c = 0; c < 4; c++)
        rgba[c] = unit ? weights[c] : .25f * (c + 1);
    return true;
}

static void desktop_program(OpticsR300State *s, const char *fixture) {
    optics_r300_state_reset(s);
    assert(optics_r500_write(s, 0x4630, 23 << 16) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < sizeof desktop_filter / sizeof *desktop_filter; i++)
        assert(optics_r500_write(s, 0x4254, desktop_filter[i]) == OPTICS_STATE_OK);
    OpticsR300Program p;
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    pt_r2_shader_us_canonical(p.words, p.count);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 1, 4, 256, 3, {0}};
    PtR2ShaderIO io = {.constant = {
        [3] = {0, 0, 0, 2}, [4] = {0, 0, 0, 2},
        [8] = {0, 2, 0, 1}, [9] = {0, 2, 0, 1},
        [254] = {.25f, .125f, 1, 1}, [255] = {.125f, .0625f, 1, 1}}};
    int seen = 0;
    assert(pt_r2_shader_run(&ir, &iface, &io, desktop_sample, &seen, &error) == PT_R2_SHADER_OK);
    assert(seen == 5);
    for (int c = 0; c < 4; c++)
        assert(io.output[0][c] == .25f * (c + 1));
    static char msl[256 * 1024];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    assert(strstr(msl, "pt_k[254]") && strstr(msl, "pt_k[255]"));
    if (fixture) {
        assert(pt_r2_shader_msl(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
        FILE *file = fopen(fixture, "wb");
        assert(file && fwrite(&io, sizeof io, 1, file) == 1);
        assert(fputs(msl, file) >= 0 && fclose(file) == 0);
    }
    /* A truncated program, scratch register alias, or dependent read in
     * the same texture group cannot be treated as this straight-line path. */
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count - 1, 0, &ir, &error) == PT_R2_SHADER_LENGTH);
    uint32_t original = p.words[4];
    p.words[4] = (original & ~1023u) | 0x1fe;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_UNSUPPORTED);
    p.words[4] = original;
    p.words[3 + 16 * 6 + 2] &= ~255u;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_UNSUPPORTED);
    p.words[3 + 16 * 6 + 2] |= 1;
    p.words[3 + 15 * 6 + 1] |= 3 << 16;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_UNSUPPORTED);
}

static bool paired_sample(void *state, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    int i = (*(int *)state)++;
    assert(i < 2 && unit == (i == 0) && op == 1);
    assert(uv[0] == (unit ? .5f : .25f) && uv[1] == (unit ? .25f : .125f));
    rgba[0] = .25f;
    rgba[1] = .5f;
    rgba[2] = .75f;
    rgba[3] = unit ? .75f : .5f;
    return true;
}

static void paired_mask(OpticsR300State *s) {
    /* Unit 1 writes only T0.w. Unit 0 still needs the original T0.xy. */
    const uint32_t code[] = {
        0x4003, 0x0c410000, 0xe4000401, 0, 0, 0,
        0x7807, 0x0e400000, 0xe4010400, 0, 0, 0,
        0x78105, 0x10040001, 0x10000400, 0x006d8220, 0x0060d000, 0x20490000,
    };
    optics_r300_state_reset(s);
    assert(optics_r500_write(s, 0x4630, 2 << 16) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < sizeof code / sizeof *code; i++)
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
    OpticsR300Program p;
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 2, 4, 256, 3, {0}};
    PtR2ShaderIO io = {.input = {{2, 2}, {2, 2}},
                       .constant = {[254] = {.25f, .125f, 1, 1}, [255] = {.125f, .0625f, 1, 1}}};
    int seen = 0;
    assert(pt_r2_shader_run(&ir, &iface, &io, paired_sample, &seen, &error) == PT_R2_SHADER_OK);
    /* Both output halves multiply by the sampled .75 alpha. */
    assert(seen == 2 && io.output[0][0] == .1875f && io.output[0][1] == .375f &&
           io.output[0][2] == .5625f && io.output[0][3] == .375f);
}

static bool normalized_sample(void *state, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    unsigned index = (*(unsigned *)state)++;
    assert(unit == index && unit < 4 && op == 1);
    assert(uv[0] == .125f * (unit + 1) && uv[1] == .75f);
    rgba[0] = .25f;
    rgba[1] = .5f;
    rgba[2] = .75f;
    rgba[3] = unit ? .5f : .75f;
    return true;
}

static void normalized_reads(OpticsR300State *s) {
    /* Preserve T0.xy until the second read. Unit 1 replaces T1.rgb
     * while preserving the incoming alpha. No reciprocal sizes set. */
    const uint32_t code[] = {
        0x4003, 0x04400000, 0xe4000401, 0, 0, 0,
        0x3803, 0x04410000, 0xe4010400, 0, 0, 0,
        0x7803, 0x04420000, 0xe4020402, 0, 0, 0,
        0x7807, 0x06430000, 0xe4030403, 0, 0, 0,
        0x78105, 0x10040001, 0x10000400, 0x006d8220, 0x0060d000, 0x20490000,
    };
    optics_r300_state_reset(s);
    assert(optics_r500_write(s, 0x4630, 4 << 16) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < sizeof code / sizeof *code; i++)
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
    OpticsR300Program p;
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    assert(p.words[0] == PT_R2_R500_US);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 4, 4, 32, 15, {0}};
    PtR2ShaderIO io = {.input = {{.25f, .75f}, {.125f, .75f, 0, .5f}, {.375f, .75f}, {.5f, .75f}}};
    unsigned seen = 0;
    assert(pt_r2_shader_run(&ir, &iface, &io, normalized_sample, &seen, &error) == PT_R2_SHADER_OK);
    assert(seen == 4 && io.output[0][0] == .1875f && io.output[0][3] == .375f);
    char msl[65536];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    /* Unit 3 has no reserved reciprocal. A read after an XY write in
     * the same group must also be refused. */
    p.words[3 + 3*6 + 1] |= 1u << 27;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_UNSUPPORTED);
    p.words[3 + 3*6 + 1] &= ~(1u << 27);
    p.words[3] = 0x7803;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_UNSUPPORTED);
}

static bool many_sample(void *state, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    unsigned index = (*(unsigned *)state)++;
    assert(unit == 15 - index && op == 1 && uv[0] == .0625f * index);
    for (int c = 0; c < 4; c++)
        rgba[c] = unit == 9 ? .5f : .25f;
    return true;
}

/* All sixteen texture units: a game's water and skin read more than four. */
static void many_units(OpticsR300State *s) {
    uint32_t code[17 * 6] = {0};
    for (unsigned i = 0; i < 16; i++) {
        uint32_t *v = code + 6 * i;
        v[0] = i == 15 ? 0x7807 : 0x7803;
        v[1] = 0x04400000u | (15 - i) << 16 | (i == 15 ? 1u << 25 : 0);
        v[2] = 0xe400e400u | i << 16 | i;
    }
    /* T6, read from unit 9, times one. */
    const uint32_t out[6] = {0x78105, 0x10040006, 0x10040006, 0x00db0220, 0x00c0c000, 0x20490000};
    memcpy(code + 16 * 6, out, sizeof out);
    optics_r300_state_reset(s);
    assert(optics_r500_write(s, 0x4630, 16 << 16) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < sizeof code / sizeof *code; i++)
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
    OpticsR300Program p;
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE, p.words, p.count, 0, &ir, &error) ==
           PT_R2_SHADER_OK);
    assert(ir.textures == 0xffff);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 16, 4, 32, 0xffff, {0}};
    PtR2ShaderIO io = {0};
    for (unsigned i = 0; i < 16; i++)
        io.input[i][0] = .0625f * i;
    unsigned seen = 0;
    assert(pt_r2_shader_run(&ir, &iface, &io, many_sample, &seen, &error) == PT_R2_SHADER_OK);
    assert(seen == 16);
    for (int c = 0; c < 4; c++)
        assert(io.output[0][c] == .5f);
    static char msl[256 * 1024];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    assert(strstr(msl, "tx15, sp15"));
    puts("PASS RV530 lookups on sixteen texture units");
}

static bool kill_sample(void *state, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    (void)uv;
    assert(!unit && op == 1);
    (*(unsigned *)state)++;
    rgba[0] = rgba[1] = rgba[2] = rgba[3] = -1;
    return true;
}

/* A kill reads its register as it was before its texture group, though an earlier lookup of the group writes it
 * (BioShock's characters, whose ninth interpolator is tested this way). */
static void kill_before_group(OpticsR300State *s) {
    for (unsigned routed = 0; routed < 2; routed++) {
        const uint32_t code[] = {
                0x7803, 0x04400000, 0xe4080400, 0, 0, 0, /* T8 = unit 0 at T0 */
                0x4007, 0x02800000, routed ? 0xe400ff08 : 0xe400e408, 0, 0, 0, /* KIL T8 (or T8.wwww) */
                0x78105, 0x10040008, 0x10040008, 0x00db0220, 0x00c0c000, 0x20490000,
        };
        optics_r300_state_reset(s);
        assert(optics_r500_write(s, 0x4630, 2 << 16) == OPTICS_STATE_OK);
        assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
        for (unsigned i = 0; i < sizeof code / sizeof *code; i++)
            assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
        OpticsR300Program p;
        assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
        PtR2ShaderIR ir;
        PtR2ShaderError error;
        assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE, p.words, p.count, 0, &ir, &error) ==
               PT_R2_SHADER_OK);
        PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 9, 4, 32, 1, {0}};
        for (unsigned c = 0; c < 5; c++) { /* each component of the input negative in turn, then none */
            PtR2ShaderIO io = {0};
            for (unsigned k = 0; k < 4; k++)
                io.input[8][k] = k == c ? -.5f : .5f;
            unsigned seen = 0;
            assert(pt_r2_shader_run(&ir, &iface, &io, kill_sample, &seen, &error) == PT_R2_SHADER_OK);
            bool gone = routed ? c == 3 : c < 4;
            assert(!!io.killed == gone && (gone || (seen == 1 && io.output[0][0] == -1)));
        }
    }
    puts("PASS RV530 kill on a register its own texture group writes");
}

static bool routed_sample(void *state, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    unsigned index = (*(unsigned *)state)++;
    if (index == 0)
        assert(unit == 2 && op == 3 && uv[0] == .75f && uv[3] == 2);
    else
        assert(index == 1 && unit == 3 && op == 1 && uv[0] == .125f && uv[1] == .25f);
    rgba[0] = 0;
    rgba[1] = .5f;
    rgba[2] = .75f;
    rgba[3] = .375f;
    return true;
}

static void routed_reads(OpticsR300State *s) {
    /* Project T1. Copy sampled W to T0.z and Y to T0.w. A second
     * sampler in the group reads the untouched T0.xy. Scale RGB by
     * two and alpha by one half before writing the output. */
    const uint32_t code[] = {
        0x6003, 0x04c20000, 0x7400e401, 0, 0, 0,
        0x7807, 0x06430000, 0xe4020400, 0, 0, 0,
        0x78105, 0x10040000, 0x10040000, 0x04db0220, 0x10c0c000, 0x20490000,
    };
    optics_r300_state_reset(s);
    assert(optics_r500_write(s, 0x4630, 2 << 16) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    OpticsR300Program p;
    for (unsigned i = 0; i < 18; i++)
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 2, 4, 32, 12, {0}};
    PtR2ShaderIO io = {.input = {{.125f, .25f, 0, 0}, {.75f, .5f, 0, 2}}};
    unsigned seen = 0;
    assert(pt_r2_shader_run(&ir, &iface, &io, routed_sample, &seen, &error) == PT_R2_SHADER_OK);
    assert(seen == 2 && io.output[0][0] == .25f && io.output[0][1] == .5f &&
           io.output[0][2] == .75f && io.output[0][3] == .25f);
    char msl[65536];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    /* Multiply T0 by one at each legal output scale. Check both banks
     * independently, including the transition from x8 to /2. */
    static const float scale[] = {1, 2, 4, 8, .5f, .25f, .125f};
    for (unsigned i = 0; i < 7; ++i) {
        p.words[18] = (code[15] & 0x03ffffff) | (i << 26);
        p.words[19] = (code[16] & 0x03ffffff) | ((6-i) << 26);
        assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                                   p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
        seen = 0;
        assert(pt_r2_shader_run(&ir, &iface, &io, routed_sample, &seen, &error) == PT_R2_SHADER_OK);
        assert(seen == 2 && io.output[0][2] == .375f * scale[i] && io.output[0][3] == .5f * scale[6-i]);
    }
    /* Dot T0 against one. DP4 includes W, DP2ADD uses a zero addend.
     * Both halves must get the same scalar before output scaling. */
    p.words[18] = code[15] & 0x03ffffff;
    p.words[19] = (code[16] & 0x03ffffff) | 1;
    for (unsigned op = 1; op <= 3; ++op) {
        p.words[20] = code[17] | op;
        assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                                   p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
        seen = 0;
        assert(pt_r2_shader_run(&ir, &iface, &io, routed_sample, &seen, &error) == PT_R2_SHADER_OK);
        float expected = op == 1 ? .75f : op == 2 ? 1.25f : .375f;
        for (unsigned k = 0; k < 4; ++k)
            assert(io.output[0][k] == expected);
    }
    memcpy(p.words + 18, code + 15, 3 * sizeof *code);
    /* A cube read needs the pending Z, and reserved output scaling must fail. A projected read whose
     * coordinate is not the register as it is (here Q = X) gets it put together in T31 first. */
    for (unsigned i = 0; i < 3; ++i) {
        unsigned at = (unsigned[]){11, 18, 5}[i];
        uint32_t saved = p.words[at];
        p.words[at] = (uint32_t[]){0xe4022400, 0x1cdb0220, 0x74000401}[i];
        PtR2ShaderStatus status = pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                                                      p.words, p.count, 0, &ir, &error);
        assert(status == (i == 2 ? PT_R2_SHADER_OK : PT_R2_SHADER_UNSUPPORTED));
        p.words[at] = saved;
    }
    uint64_t gen = optics_r300_generation(s, PT_R2_SHADER_US);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 5; ++i) {
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
        assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_UNKNOWN);
    }
    assert(gen != optics_r300_generation(s, PT_R2_SHADER_US));
    gen = optics_r300_generation(s, PT_R2_SHADER_US);
    assert(optics_r500_write(s, 0x4254, code[5]) == OPTICS_STATE_OK);
    assert(gen != optics_r300_generation(s, PT_R2_SHADER_US));
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
}

static void vertex_mux(void) {
    const uint32_t xyzw = 1u << 16 | 2u << 19 | 3u << 22;
    uint32_t code[] = {0, 0, 0x00f00217, xyzw | 1, xyzw | 33, xyzw | 65};
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 3, 1, 0, 0, {0}};
    PtR2ShaderIO io = {.input = {{0, -0.f, -1, 2}, {1, 2, 3, 4}, {5, 6, 7, 8}}};
    assert(pt_r2_shader_decode(PT_R2_SHADER_PVS, PT_R2_SHADER_FP32_SEPARATE,
                               code, 6, 0, &ir, &error) == PT_R2_SHADER_OK);
    assert(pt_r2_shader_run(&ir, &iface, &io, NULL, NULL, &error) == PT_R2_SHADER_OK);
    assert(io.output[0][0] == 1 && io.output[0][1] == 2 && io.output[0][2] == 7 && io.output[0][3] == 8);
    char msl[65536];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    assert(strstr(msl, "select(pt_in(C), pt_in(B), pt_in(A) == 0.0f)"));
    code[2] |= 1u << 28;
    assert(pt_r2_shader_decode(PT_R2_SHADER_PVS, PT_R2_SHADER_FP32_SEPARATE,
                               code, 6, 0, &ir, &error) == PT_R2_SHADER_ENCODING);
}

/* Long direct RV530 programs (68+ instructions) with constants above C28
 * (as emitted by 10.6.8 Quartz/Core Image) must decode, run, and emit MSL. */
static void long_high_constants(OpticsR300State *s) {
    optics_r300_state_reset(s);
    assert(optics_r500_write(s, 0x4630, 67u << 16) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 0) == OPTICS_STATE_OK);
    /* 67 ALU steps accumulating C32 into T0, then final output. */
    const uint32_t load_c32[6] = {0x7800, 0x10040120, 0x10040120, 0x00db0220, 0x0060c000, 0x20490000};
    const uint32_t nop_alu[6]  = {0x0000, 0x10040000, 0x10040000, 0x00db0220, 0x0060c000, 0x20490000};
    const uint32_t out_t0[6]   = {0x78101, 0x10040000, 0x10040000, 0x00db0220, 0x0060c000, 0x20490000};
    for (unsigned i = 0; i < 68; ++i) {
        const uint32_t *w = i == 0 ? load_c32 : i == 67 ? out_t0 : nop_alu;
        for (unsigned j = 0; j < 6; ++j)
            assert(optics_r500_write(s, 0x4254, w[j]) == OPTICS_STATE_OK);
    }
    OpticsR300Program p;
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 1, 4, 256, 0, {0}};
    PtR2ShaderIO io = {.constant = {[32] = {.25f, .5f, .75f, 1.f}}};
    assert(pt_r2_shader_run(&ir, &iface, &io, NULL, NULL, &error) == PT_R2_SHADER_OK);
    assert(io.output[0][0] == .25f && io.output[0][1] == .5f && io.output[0][2] == .75f && io.output[0][3] == 1.f);
    static char msl[256 * 1024];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    assert(strstr(msl, "pt_k[32]"));
    puts("PASS 68-instruction RV530 program with high constants (C32)");
}

/* Depth output, output targets and IF/ELSE/ENDIF in direct RV530 programs. Register numbers: temporaries as they
 * are, constant n as 0x100 | n. */
enum { K = 0x100 };
/* dst = src (MAD src * 1 + 0, RGB and alpha). control: US_CMN_INST without the type; rgb and alpha are or-ed into
 * US_ALU_RGB_INST and US_ALU_ALPHA_INST (TARGET 30:29, ALU_WMASK and W_OMASK 31). */
static void put_move(uint32_t *w, uint32_t control, unsigned src, unsigned dst, uint32_t rgb, uint32_t alpha) {
    const uint32_t v[6] = {control, src | K << 10 | K << 20, src | K << 10 | K << 20,
                           0x00db0220 | rgb, 0x00c0c000 | dst << 4 | alpha, 0x20490000 | dst << 4};
    memcpy(w, v, sizeof v);
}
enum { WRITE = 0x7800, OUT = 0x78001, LAST = 0x100 };
/* US_FC_INST and the jump address of a type 2 instruction (ALU_WAIT set, as Mesa's r500 emitter does). */
static void put_flow(uint32_t *w, uint32_t inst, unsigned address) {
    const uint32_t v[6] = {0x402, 0, inst, address << 16, 0, 0};
    memcpy(w, v, sizeof v);
}
enum {
    FC_IF = 0x0f << 8 | 2 << 24,          /* jump when the ALU result is false, B_OP0 INCR; to after ENDIF */
    FC_IF_ELSE = FC_IF | 2 << 26,         /* B_OP1 INCR; to after ELSE */
    FC_ELSE = 1 << 4 | 1 << 16 | 1 << 26, /* B_ELSE, pop 1, B_OP1 DECR; to after ENDIF */
    FC_ENDIF = 1 << 5 | 1 << 16 | 1 << 24 /* JUMP_ANY, pop 1, B_OP0 DECR */
};
static PtR2ShaderError load_error; /* why the decoder refused the last program */
static PtR2ShaderStatus load(OpticsR300State *s, const uint32_t *code, unsigned count, unsigned first,
                             PtR2ShaderIR *ir) {
    optics_r300_state_reset(s);
    memset(&load_error, 0, sizeof load_error);
    assert(optics_r500_write(s, 0x4630, (first + count - 1) << 16 | first) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, first) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 6 * count; ++i)
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
    OpticsR300Program p;
    OpticsStateResult state = optics_r300_program(s, PT_R2_SHADER_US, &p);
    if (state != OPTICS_STATE_OK) {
        assert(state == OPTICS_STATE_UNSUPPORTED);
        return PT_R2_SHADER_UNSUPPORTED;
    }
    assert(p.words[0] == PT_R2_R500_US);
    return pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE, p.words, p.count, 0, ir, &load_error);
}
/* The compute form of the program with the CPU's result before it, for the Metal check (test-msl.swift). */
static void write_fixture(const char *directory, const char *name, const PtR2ShaderIR *ir,
                          const PtR2ShaderInterface *iface, const PtR2ShaderIO *io) {
    static char msl[256 * 1024], path[1024];
    size_t needed;
    PtR2ShaderError error;
    if (!directory)
        return;
    assert(pt_r2_shader_msl(ir, iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    snprintf(path, sizeof path, "%s/%s.fixture", directory, name);
    FILE *file = fopen(path, "wb");
    assert(file && fwrite(io, sizeof *io, 1, file) == 1 && fputs(msl, file) >= 0 && fclose(file) == 0);
}

static void depth_output(OpticsR300State *s, const char *fixtures) {
    static PtR2ShaderIR ir;
    PtR2ShaderError error;
    uint32_t code[12];
    /* One output instruction: colour from T0, and its alpha result as depth (W_OMASK). */
    put_move(code, OUT | LAST, 0, 0, 0, 1u << 31);
    assert(load(s, code, 1, 0, &ir) == PT_R2_SHADER_OK);
    assert(ir.writes_depth && ir.outputs == 1 && ir.step_count == 1 && ir.step[0].u.us.depth_mask);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 1, 4, 256, 0, {0}};
    static PtR2ShaderIO io;
    memset(&io, 0, sizeof io);
    memcpy(io.input[0], (float[4]){.25f, .5f, .75f, .625f}, sizeof io.input[0]);
    io.depth = -1;
    assert(pt_r2_shader_run(&ir, &iface, &io, NULL, NULL, &error) == PT_R2_SHADER_OK);
    assert(io.depth == .625f && io.output[0][0] == .25f && io.output[0][3] == .625f);
    static char msl[65536];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    assert(strstr(msl, "io.depth = ar;"));
    write_fixture(fixtures, "depth", &ir, &iface, &io);
    /* Depth alone, the colour masks off: T1's alpha computed first, then the output. */
    put_move(code, WRITE, K | 3, 1, 0, 0);
    put_move(code + 6, 1 | LAST, 1, 0, 0, 1u << 31);
    assert(load(s, code, 2, 0, &ir) == PT_R2_SHADER_OK && ir.writes_depth && !ir.outputs);
    memcpy(io.constant[3], (float[4]){0, 0, 0, .375f}, sizeof io.constant[3]);
    assert(pt_r2_shader_run(&ir, &iface, &io, NULL, NULL, &error) == PT_R2_SHADER_OK && io.depth == .375f);
    /* Refused: W_OMASK on an instruction that is not an output, and with a destination register. */
    put_move(code, WRITE, K | 3, 1, 0, 1u << 31);
    assert(load(s, code, 2, 0, &ir) == PT_R2_SHADER_UNSUPPORTED);
    put_move(code, WRITE, K | 3, 1, 0, 0);
    put_move(code + 6, 1 | LAST, 1, 1, 0, 1u << 31);
    assert(load(s, code, 2, 0, &ir) == PT_R2_SHADER_UNSUPPORTED);
    puts("PASS RV530 depth output (W_OMASK)");
}

static void output_targets(OpticsR300State *s, const char *fixtures) {
    static PtR2ShaderIR ir;
    PtR2ShaderError error;
    uint32_t code[18];
    /* T0 to target 1, T1's colour to target 3 with its alpha to target 2, then T1 to target 0. */
    put_move(code, OUT, 0, 0, 1u << 29, 1u << 29);
    put_move(code + 6, OUT, 1, 0, 3u << 29, 2u << 29);
    put_move(code + 12, OUT | LAST, 1, 0, 0, 0);
    assert(load(s, code, 3, 0, &ir) == PT_R2_SHADER_OK);
    assert(ir.outputs == 15 && ir.step[0].u.us.rgb_output == 1 && ir.step[1].u.us.rgb_output == 3 &&
           ir.step[1].u.us.alpha_output == 2 && ir.step[2].u.us.alpha_output == 0);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 2, 4, 256, 0, {0}};
    static PtR2ShaderIO io;
    memset(&io, 0, sizeof io);
    memcpy(io.input[0], (float[4]){.25f, .5f, .75f, .125f}, sizeof io.input[0]);
    memcpy(io.input[1], (float[4]){.375f, .625f, .875f, .0625f}, sizeof io.input[1]);
    assert(pt_r2_shader_run(&ir, &iface, &io, NULL, NULL, &error) == PT_R2_SHADER_OK);
    assert(!memcmp(io.output[1], io.input[0], sizeof io.input[0]) &&
           !memcmp(io.output[0], io.input[1], sizeof io.input[1]) &&
           io.output[3][0] == .375f && io.output[3][2] == .875f && io.output[3][3] == 1 &&
           io.output[2][0] == 0 && io.output[2][3] == .0625f);
    static char msl[65536];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    assert(strstr(msl, "io.output[1].x = rr.x;") && strstr(msl, "io.output[3].z = rr.z;") &&
           strstr(msl, "io.output[2].w = ar;") && strstr(msl, "io.output[0].w = ar;"));
    write_fixture(fixtures, "targets", &ir, &iface, &io);
    /* An interface with one output has no room for the others. */
    iface.output_count = 1;
    assert(pt_r2_shader_run(&ir, &iface, &io, NULL, NULL, &error) == PT_R2_SHADER_INTERFACE);
    /* A target on an instruction that is not an output is the predicate's comparison: refused. */
    put_move(code, WRITE, 0, 2, 1u << 29, 0);
    assert(load(s, code, 3, 0, &ir) == PT_R2_SHADER_UNSUPPORTED);
    put_move(code, WRITE, 0, 2, 0, 3u << 29);
    assert(load(s, code, 3, 0, &ir) == PT_R2_SHADER_UNSUPPORTED);
    puts("PASS RV530 output targets (TARGET of output instructions)");
}

/* if (T0.x < 0) T2 = C1; else T2 = C2; out T2 - at code address `first`. */
static unsigned if_else(uint32_t *code, unsigned first, uint32_t compare) {
    put_move(code, WRITE | compare, 0, 3, 1u << 31, 0);
    put_flow(code + 6, FC_IF_ELSE, first + 4);
    put_move(code + 12, WRITE, K | 1, 2, 0, 0);
    put_flow(code + 18, FC_ELSE, first + 6);
    put_move(code + 24, WRITE, K | 2, 2, 0, 0);
    put_flow(code + 30, FC_ENDIF, first + 6);
    put_move(code + 36, OUT | LAST, 2, 0, 0, 0);
    return 7;
}
static bool never_sampled(void *context, unsigned unit, unsigned op, const float uv[4], float rgba[4]) {
    (void)context, (void)unit, (void)op, (void)uv, (void)rgba;
    return false;
}
static void flow_control(OpticsR300State *s, const char *fixtures) {
    static PtR2ShaderIR ir;
    PtR2ShaderError error;
    uint32_t code[6 * 16];
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 2, 4, 256, 0, {0}};
    static PtR2ShaderIO io;
    static char msl[65536], name[32];
    size_t needed;
    memset(&io, 0, sizeof io);
    memcpy(io.constant[1], (float[4]){.25f, .5f, .75f, 1}, sizeof io.constant[1]);
    memcpy(io.constant[2], (float[4]){.125f, .375f, .625f, .875f}, sizeof io.constant[2]);
    memcpy(io.constant[3], (float[4]){1, 2, 3, 4}, sizeof io.constant[3]);
    /* The four comparisons of the red result with zero (ALU_RESULT_OP 24:23), at a start address that is not 0. */
    for (unsigned op = 0; op < 4; op++)
        for (int x = -1; x <= 1; x++) {
            unsigned count = if_else(code, 37, op << 23);
            assert(load(s, code, count, 37, &ir) == PT_R2_SHADER_OK);
            /* the IF's jump address 41 came as instruction 4 of the image */
            assert(!ir.words[2] && ir.words[3 + 6 + 3] == 4u << 16 && ir.step_count == 7 &&
                   ir.step[1].kind == PT_R2_STEP_FLOW &&
                   ir.step[1].u.flow.op == PT_R2_FLOW_IF && ir.step[3].u.flow.op == PT_R2_FLOW_ELSE &&
                   ir.step[5].u.flow.op == PT_R2_FLOW_ENDIF && ir.step[0].u.us.result_write &&
                   ir.step[0].u.us.result_op == op && !ir.step[0].u.us.result_alpha);
            io.input[0][0] = (float)x;
            assert(pt_r2_shader_run(&ir, &iface, &io, NULL, NULL, &error) == PT_R2_SHADER_OK);
            bool taken = op == 0 ? x == 0 : op == 1 ? x < 0 : op == 2 ? x >= 0 : x != 0;
            assert(!memcmp(io.output[0], io.constant[taken ? 1 : 2], sizeof io.output[0]));
            snprintf(name, sizeof name, "if-else-%u-%d", op, x + 1);
            write_fixture(fixtures, name, &ir, &iface, &io);
        }
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    assert(strstr(msl, "bool pt_result = false;") && strstr(msl, "pt_result = rr.x != 0.0f;") &&
           strstr(msl, "if (pt_result) {") && strstr(msl, "} else {"));
    /* The alpha result, JUMP_FUNC 0xf0 (the branch runs when the result is false), no ELSE, one IF in another,
     * and a TEXKILL in a branch:
     *   T2 = C2; if (!(T0.w >= 0)) { T2 = C1; if (!(T1.w >= 0)) { T2 = C3; kill(T0) } } out T2 */
    put_move(code, WRITE, K | 2, 2, 0, 0);
    put_move(code + 6, WRITE | 1 << 21 | 2 << 23, 0, 3, 1u << 31, 0);
    put_flow(code + 12, FC_IF ^ 0xff << 8, 10);
    put_move(code + 18, WRITE, K | 1, 2, 0, 0);
    put_move(code + 24, 1 << 21 | 2 << 23, 1, 0, 1u << 31, 0);
    put_flow(code + 30, FC_IF ^ 0xff << 8, 9);
    put_move(code + 36, WRITE, K | 3, 2, 0, 0);
    const uint32_t kill[6] = {0x7803, 2 << 22, 0xe400e400, 0, 0, 0};
    memcpy(code + 42, kill, sizeof kill);
    put_flow(code + 48, FC_ENDIF, 9);
    put_flow(code + 54, FC_ENDIF, 10);
    put_move(code + 60, OUT | LAST, 2, 0, 0, 0);
    assert(load(s, code, 11, 0, &ir) == PT_R2_SHADER_OK);
    assert(ir.step[2].u.flow.op == PT_R2_FLOW_IF_NOT && ir.step[1].u.us.result_alpha && !ir.textures);
    for (unsigned k = 0; k < 4; k++) {
        /* outer branch when k & 1, inner when k & 2; the inner one kills (T0.w < 0) */
        memcpy(io.input[0], (float[4]){1, 1, 1, k & 1 ? -1.f : 1.f}, sizeof io.input[0]);
        memcpy(io.input[1], (float[4]){1, 1, 1, k & 2 ? -1.f : 1.f}, sizeof io.input[1]);
        assert(pt_r2_shader_run(&ir, &iface, &io, never_sampled, NULL, &error) == PT_R2_SHADER_OK);
        assert(io.killed == (k == 3));
        if (!io.killed)
            assert(!memcmp(io.output[0], io.constant[k & 1 ? 1 : 2], sizeof io.output[0]));
        snprintf(name, sizeof name, "nested-%u", k);
        write_fixture(fixtures, name, &ir, &iface, &io);
    }
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    assert(strstr(msl, "if (!pt_result) {") && strstr(msl, "pt_result = ar >= 0.0f;") && !strstr(msl, "else"));
    /* What stays refused, and for which reason. Each case changes one word of the IF/ELSE program at address 0,
     * or puts a whole instruction in the place of one (a move, a lookup). */
    enum { MOVE = 1, LOOKUP, DEPTH };
    static const char other[] = "flow control other than", nesting[] = "outside its conditional",
                      control[] = "ALU operand or control";
    static const struct {
        unsigned word;
        uint32_t clear, set;
        const char *reason, *what;
        unsigned whole;
    } refused[] = {
            {6 + 2, 7, 1, other, "LOOP", 0},
            {6 + 2, 7, 3, other, "REP", 0},
            {18 + 2, 7, 5, other, "BREAKLOOP", 0},
            {6 + 2, 0, 2 << 6, other, "address stack push", 0},
            {6 + 2, 0xff << 8, 0x33 << 8, other, "jump function reading the boolean constant", 0},
            {6 + 2, 0xff << 8, 0xff << 8, other, "unconditional jump as IF", 0},
            {6 + 2, 3 << 24, 0, other, "IF without the counter increment", 0},
            {18 + 3, 511 << 16, 7 << 16, other, "ELSE to an address past the program", 0},
            {6 + 3, 511 << 16, 0, "nesting or jump address", "backward jump", 0},
            {6 + 3, 511 << 16, 5 << 16, nesting, "IF into the ELSE branch", 0},
            {30 + 2, 0xffffffffu, FC_ELSE, nesting, "second ELSE", 0},
            {6 + 2, 3 << 26, 0, nesting, "ELSE not announced by its IF", 0},
            {18, 0, 0, nesting, "announced ELSE missing", MOVE},
            {30, 0, 0, "conditional left open", "ENDIF missing", MOVE},
            {0, 0, 1 << 3, control, "RGB predicate select", 0},
            {12, 0, 5 << 25, control, "alpha predicate select", 0},
            {12, 0, 1 << 6, control, "predicate inverted", 0},
            {12, 0, 1 << 7, control, "WRITE_INACTIVE", 0},
            {0, 0, 1 << 19, control, "ALU result of a clamped channel", 0},
            {3, 0, 1 << 26, control, "ALU result of a scaled channel", 0},
            {12, 0, 1 << 23, control, "ALU result comparison without ALU_WMASK", 0},
            {12 + 5, 15, 11, "derivative inside a conditional", "DDX in a branch", 0},
            {12, 0, 0, "texture lookup inside a conditional", "TEX in a branch", LOOKUP},
            {12, 0, 0, "depth output inside a conditional", "W_OMASK in a branch", DEPTH},
    };
    for (unsigned k = 0; k < sizeof refused / sizeof *refused; k++) {
        unsigned count = if_else(code, 0, 1 << 23);
        assert(load(s, code, count, 0, &ir) == PT_R2_SHADER_OK);
        code[refused[k].word] = (code[refused[k].word] & ~refused[k].clear) | refused[k].set;
        if (refused[k].whole == MOVE)
            put_move(code + refused[k].word, WRITE, K | 3, 2, 0, 0);
        if (refused[k].whole == DEPTH) /* an output of T0 with its alpha as depth */
            put_move(code + refused[k].word, OUT, 0, 0, 0, 1u << 31);
        if (refused[k].whole == LOOKUP) { /* TEX unit 0, T0 to T2 */
            const uint32_t tex[6] = {0x7803, 1 << 22, 0xe402e400, 0, 0, 0};
            memcpy(code + refused[k].word, tex, sizeof tex);
        }
        if (load(s, code, count, 0, &ir) != PT_R2_SHADER_UNSUPPORTED || !strstr(load_error.reason, refused[k].reason)) {
            printf("FAIL %s: status or reason \"%s\"\n", refused[k].what, load_error.reason);
            assert(0);
        }
    }
    /* The same lookup and derivative outside the conditional are taken. */
    unsigned count = if_else(code + 6, 1, 1 << 23);
    const uint32_t tex[6] = {0x7803, 1 << 22, 0xe401e400, 0, 0, 0};
    memcpy(code, tex, sizeof tex);
    assert(load(s, code, count + 1, 0, &ir) == PT_R2_SHADER_OK && ir.textures == 1);
    /* One program at two code addresses is one word image; a jump to an address before the program, or the
     * program read as if it lay elsewhere (its addresses then point past it), is refused. */
    static PtR2ShaderIR moved;
    count = if_else(code, 37, 1 << 23);
    assert(load(s, code, count, 37, &ir) == PT_R2_SHADER_OK);
    count = if_else(code, 400, 1 << 23);
    assert(load(s, code, count, 400, &moved) == PT_R2_SHADER_OK && !memcmp(&ir, &moved, sizeof ir));
    assert(load(s, code, count, 405, &moved) == PT_R2_SHADER_UNSUPPORTED && !load_error.reason[0]);
    assert(load(s, code, count, 401, &moved) == PT_R2_SHADER_UNSUPPORTED && load_error.reason[0]);
    assert(load(s, code, count, 399, &moved) == PT_R2_SHADER_UNSUPPORTED && load_error.reason[0]);
    printf("PASS RV530 IF/ELSE/ENDIF on the ALU result; %zu other forms refused\n", sizeof refused / sizeof *refused);
}

int main(int argc, char **argv) {
    OpticsTexture wide = {0};
    optics_texture_dimensions(&wide, 63 | (23 << 11), 1u << 15, 1);
    assert(wide.width == 2112 && wide.height == 24 && wide.pitch == 2112);
    optics_texture_dimensions(&wide, 0x80000000u | 1919 | (23 << 11), (1u << 16) | 2047, 1);
    assert(wide.width == 1920 && wide.height == 2072 && wide.pitch == 2048);
    optics_texture_dimensions(&wide, 0x3fffff, 0x18000, 1);
    assert(wide.width == 4096 && wide.height == 4096);
    optics_texture_dimensions(&wide, 0x3fffff, 0x18000, 0);
    assert(wide.width == 2048 && wide.height == 2048);
    puts("PASS R500 extended texture width, height and independent pitch");
    vertex_mux();
    /* Unscaled lookup and opaque output observed on the retail installer. */
    const uint32_t code[] = {0x3807, 0xe400000, 0xe4000400, 0, 0, 0,
                             0x78105, 0x10040000, 0x10040100, 0xdb0220, 0xc18000, 0x20490000};
    OpticsR300State *s = optics_r300_state_create(1);
    OpticsR300Program p;
    assert(s && optics_r500_write(s, 0x4630, 511u << 16 | 510) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4250, 510) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 12; ++i) {
        assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_UNKNOWN);
        assert(optics_r500_write(s, 0x4254, code[i]) == OPTICS_STATE_OK);
    }
    assert(optics_r500_write(s, 0x4254, 0) == OPTICS_STATE_RANGE);
    uint64_t gen = optics_r300_generation(s, PT_R2_SHADER_US);
    assert(optics_r500_write(s, 0x4250, 0x100ff) == OPTICS_STATE_OK);
    for (unsigned i = 0; i < 4; ++i)
        assert(optics_r500_write(s, 0x4254, 100 + i) == OPTICS_STATE_OK);
    assert(optics_r500_write(s, 0x4254, 0) == OPTICS_STATE_RANGE);
    assert(optics_r500_constant(s, 1023) == 103 && gen == optics_r300_generation(s, PT_R2_SHADER_US));
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_OK);
    PtR2ShaderIR ir;
    PtR2ShaderError error;
    pt_r2_shader_us_canonical(p.words, p.count);
    assert(pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE,
                               p.words, p.count, 0, &ir, &error) == PT_R2_SHADER_OK);
    PtR2ShaderInterface iface = {PT_R2_SHADER_ABI, 1, 4, 32, 1, {0}};
    PtR2ShaderIO io = {.input = {{64, 96}}, .constant = {[31] = {1.f / 256, 1.f / 128, 1, 1}}};
    int seen = 0;
    assert(pt_r2_shader_run(&ir, &iface, &io, sample, &seen, &error) == PT_R2_SHADER_OK);
    assert(seen == 1 && io.output[0][0] == .25f && io.output[0][1] == .5f &&
           io.output[0][2] == .75f && io.output[0][3] == 1);
    char msl[65536];
    size_t needed;
    assert(pt_r2_shader_msl_body(&ir, &iface, msl, sizeof msl, &needed, &error) == PT_R2_SHADER_OK);
    assert(optics_r500_write(s, 0x4250, 511) == OPTICS_STATE_OK);
    for (unsigned i = 6; i < 12; ++i)
        assert(optics_r500_write(s, 0x4254, code[i] ^ (i == 11)) == OPTICS_STATE_OK);
    assert(gen != optics_r300_generation(s, PT_R2_SHADER_US));
    assert(us_refused(s, &p));
    optics_r300_state_reset(s);
    assert(!optics_r500_constant(s, 1023));
    assert(optics_r500_write(s, 0x4250, 512) == OPTICS_STATE_RANGE);
    assert(optics_r500_write(s, 0x4254, 0) == OPTICS_STATE_RANGE);
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_UNKNOWN);
    single_mad(s);
    projected_mask(s);
    quartz_glyphs(s);
    quartz_windows(s);
    filter(s);
    high_pvs(s);
    multi(s, lut, 15);
    uint32_t upper[sizeof lut / sizeof *lut];
    memcpy(upper, lut, sizeof lut);
    upper[8] = 0x1002789a;
    upper[14] = upper[20] = 0x1004009a;
    multi(s, upper, 15);
    multi(s, cube, 4);
    multi(s, taps, 17);
    paired_mask(s);
    normalized_reads(s);
    many_units(s);
    kill_before_group(s);
    routed_reads(s);
    desktop_program(s, argc >= 2 ? argv[1] : NULL);
    multi(s, derivatives, 11);
    multi(s, menu_gradient, 9);
    multi(s, xy_dot, 4);
    long_high_constants(s);
    /* A second argument: a directory that receives the new programs as Metal fixtures (test-msl.swift). */
    const char *fixtures = argc == 3 ? argv[2] : NULL;
    depth_output(s, fixtures);
    output_targets(s, fixtures);
    flow_control(s, fixtures);
    optics_r300_state_destroy(s);
    puts("PASS: RV530 vector ports, bounds, reset, texture coordinates, RGBA and MSL generation");
}
