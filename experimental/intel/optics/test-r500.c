/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "r300_state.h"
#include <assert.h>
#include <stdio.h>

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
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_UNSUPPORTED);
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
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_UNSUPPORTED);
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

int main(void) {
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
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_UNSUPPORTED);
    optics_r300_state_reset(s);
    assert(!optics_r500_constant(s, 1023));
    assert(optics_r500_write(s, 0x4250, 512) == OPTICS_STATE_RANGE);
    assert(optics_r500_write(s, 0x4254, 0) == OPTICS_STATE_RANGE);
    assert(optics_r300_program(s, PT_R2_SHADER_US, &p) == OPTICS_STATE_UNKNOWN);
    projected_mask(s);
    filter(s);
    high_pvs(s);
    optics_r300_state_destroy(s);
    puts("PASS: RV530 vector ports, bounds, reset, texture coordinates, RGBA and MSL generation");
}
