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
    optics_r300_state_destroy(s);
    puts("PASS: RV530 vector ports, bounds, reset, texture coordinates, RGBA and MSL generation");
}
