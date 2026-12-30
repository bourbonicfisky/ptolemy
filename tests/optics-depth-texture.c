/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A depth buffer sampled as a texture (shadow maps) in the product Metal executor, as Snow Leopard's X1600 driver does it:
 * an older colour surface still GPU-owned in the same VRAM, depth drawn over it, then ZB_DEPTHOFFSET as TX_OFFSET with
 * format Y8X24 (24-bit Z, ZB_FORMAT 2) or X16 (16-bit Z, ZB_FORMAT 0). Then the colour formats with components wider than a
 * byte (COLORFORMAT, OUT_FMT): what a draw exports, and that an import keeps it. */
#include "optics-metal.h"
#include "pixel.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
enum {
    C0 = 0x100000,
    C1 = 0x200000,
    Z = 0x300000,
    W0 = 0x400000,
    N = 64
};
static void draw(void *x, PtRadeon *d) {
    const char *why = NULL;
    int rc = m->draw(x, d, &dr, &why);
    if (rc != OPTICS_EXEC_DONE) {
        fprintf(stderr, "draw: %d %s\n", rc, why ? why : "");
        assert(0);
    }
}
int main(void) {
    static uint32_t constant[] = {0,
                                  0,
                                  0,
                                  0,
                                  0,
                                  0,
                                  0x400000,
                                  0,
                                  (7u << 26) | 32u,
                                  (1u << 24) | 32u,
                                  (21u << 7) | (20u << 14),
                                  9u | (17u << 7) | (16u << 14)}; /* colour = constant 0 */
    static uint32_t sample[] = {8,
                                0,
                                0,
                                0,
                                0,
                                0,
                                0x400000,
                                (1u << 15) | (1u << 6),
                                (7u << 26) | 1u,
                                (1u << 24) | 1u,
                                (21u << 7) | (20u << 14),
                                9u | (17u << 7) | (16u << 14)}; /* colour = unit 0 (optics-dxt) */
    static uint8_t ram[1 << 20], out[N * N * 4];
    PtRadeonConfig c = {.ram = {ram, sizeof ram, NULL}};
    PtRadeon *d;
    assert(!pt_radeon_create(&d, &c));
    uint8_t pitch[4] = {N, 0, 3, 0}; /* ZB_DEPTHPITCH, tiled: GPU-only storage */
    assert(!pt_radeon_mmio(d, 0x4f24, pitch, 4, 1));
    triangle(N, constant, 0x5e5f);
    void *x = m->create(d);
    assert(x);
    int bad = 0;
    for (unsigned k = 0; k < 2; k++) {
        uint32_t z = Z + 0x40000 * k;
        triangle(N, constant, 0x5e60 + 2 * k);
        dr.fi.texture_mask = dr.texture_mask = 0;
        dr.color_mask = 15;
        dr.us_constant[0][0] = dr.us_constant[0][3] = 1;
        dr.cb_offset = z; /* the older colour surface: same place, same size */
        draw(x, d);
        dr.cb_offset = C1;
        dr.zb_offset = z;
        dr.depth_enable = dr.depth_write = 1;
        dr.depth_compare = 7; /* ALWAYS */
        dr.depth_clear_format = k ? 0 : 2;
        vert[0][0][2] = 0; /* depth x / N: the triangle's x is 0, 2N, 0 */
        vert[1][0][2] = 1;
        vert[2][0][2] = 0;
        for (int v = 0; v < 3; v++)
            vert[v][0][2] *= 0.9f;
        draw(x, d);
        triangle(N, sample, 0x5e61 + 2 * k);
        dr.fi.texture_mask = dr.texture_mask = 1;
        dr.depth_enable = dr.depth_write = 0;
        dr.color_mask = 15;
        dr.cb_offset = C0 + 0x10000 * k;
        const float pos[3][2] = {{0, 0}, {2, 0}, {0, 2}};
        for (int v = 0; v < 3; v++) {
            vert[v][1][0] = pos[v][0];
            vert[v][1][1] = pos[v][1];
        }
        OpticsTexture *t = &dr.texture[0];
        *t = (OpticsTexture){.offset = z, .width = N, .height = N, .pitch = N, .levels = 1, .sampler = 0x12};
        t->format = k ? 0x1 : 0x26;
        t->layout = k ? OPTICS_PIXEL_R8 : OPTICS_PIXEL_RGBA8;
        t->bpp = k ? 2 : 4;
        t->floating = k ? 0 : 7;
        for (int q = 0; q < 4; q++)
            t->select[q] = q == 3 ? 5 : 0; /* X, X, X, 1 */
        draw(x, d);
        finish(x, d, dr.cb_offset, out, sizeof out);
        for (unsigned i = 0; i < N; i++) {
            const uint8_t *p = out + (N / 4 * N + i) * 4;
            int want = (int)lrintf((i + 0.5f) / (2 * N) * 0.9f * 255);
            if (abs(p[0] - want) > 1 || p[0] != p[1] || p[1] != p[2]) {
                if (bad++ < 8)
                    fprintf(stderr, "%u-bit depth at x %u: sampled %u %u %u, want %d\n", k ? 16 : 24, i, p[2], p[1],
                            p[0], want);
            }
        }
    }
    /* Red 1, green 0.2 (51 of 255), into each wide format, selects 0x39 (C0 = R, C1 = G, C2 = B, C3 = A). */
    static const struct {
        uint8_t format, out, bpp;
        uint32_t want[4]; /* little-endian words of the pixel */
    } wide[] = {{13, 3, 2, {0xffff}},
                {6, 4, 4, {0x3333ffff}},
                {13, 16, 2, {0x3c00}},
                {6, 17, 4, {0x32663c00}},
                {6, 19, 4, {0x3f800000}},
                {10, 20, 8, {0x3f800000, 0x3e4ccccd}},
                {7, 21, 16, {0x3f800000, 0x3e4ccccd, 0, 0x3f800000}}};
    for (unsigned k = 0; k < sizeof wide / sizeof *wide; k++) {
        static uint8_t raw[N * N * 16];
        triangle(N, constant, 0x5e70);
        dr.fi.texture_mask = dr.texture_mask = 0;
        dr.color_mask = 15;
        dr.us_constant[0][0] = dr.us_constant[0][3] = 1;
        dr.us_constant[0][1] = 0.2f;
        dr.cb_offset = W0 + 0x20000 * k;
        dr.cb_format = wide[k].format;
        dr.cb_out = wide[k].out;
        dr.cb_bpp = wide[k].bpp;
        dr.cb_select = 0x39;
        for (unsigned pass = 0; pass < 2; pass++) { /* 0: the whole target; 1: imported again, a corner drawn */
            if (pass) {
                assert(!m->materialize(x, d, dr.cb_offset, dr.cb_offset + N * N * wide[k].bpp, 1));
                dr.us_constant[0][0] = 0;
                dr.scissor[0] = dr.scissor[1] = N / 2;
            }
            draw(x, d);
            finish(x, d, dr.cb_offset, raw, N * N * wide[k].bpp);
            if (memcmp(raw + 5 * wide[k].bpp, wide[k].want, wide[k].bpp)) {
                uint32_t g[4] = {0};
                memcpy(g, raw + 5 * wide[k].bpp, wide[k].bpp);
                fprintf(stderr, "format %u/%u pass %u: %08x %08x %08x %08x\n", wide[k].format, wide[k].out, pass, g[0],
                        g[1], g[2], g[3]);
                bad++;
            }
        }
        dr.scissor[0] = dr.scissor[1] = 0;
    }
    m->destroy(x, d);
    pt_radeon_close(d);
    if (bad)
        return 1;
    puts("PASS: depth buffers sampled as textures over reused VRAM (24 and 16 bits), wide colour formats");
    return 0;
}
