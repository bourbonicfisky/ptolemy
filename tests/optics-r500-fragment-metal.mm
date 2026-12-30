/* SPDX-License-Identifier: GPL-2.0-or-later
 * RV530 fragment programs as the decoder takes them (PT_R2_R500_US), in the product's Metal fragment stage:
 * depth output (W_OMASK) and IF/ELSE/ENDIF on the ALU result. OPTICS_INTERNAL = argv[1] ("1", "1.5" or "2").
 * Then a measurement, no rule: a texture of 8-pixel squares drawn one texel to a pixel into a target with depth,
 * and how many pixels the guest reads back that are not the texture's (see the end of main). */
#include "renderer.h"
#include "foundation/internal_scale.h"
extern "C" {
#include "draw.h"
}
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>
typedef std::vector<uint8_t> Bytes;
enum {
    W = 64,
    H = 64,
    K = 0x100,
    WRITE = 0x7800,
    OUT = 0x78001,
    LAST = 0x100
};
static PtR2Renderer *r;
static void finish() {
    NSError *e = nil;
    PtR2Ticket t = [r commit:&e];
    assert(t.sequence);
    for (unsigned n = 0; n < 5000; n++) {
        PtR2Completion c;
        while ([r poll:&c]) {
            assert(c.success);
            if (c.ticket.sequence == t.sequence)
                return;
        }
        usleep(1000);
    }
    assert(!"the GPU batch did not complete");
}
static Bytes pixels(PtR2Target *t) {
    NSError *e = nil;
    __attribute__((objc_precise_lifetime)) PtR2Readback *rb = [r readback:t resolveControl:1 error:&e];
    assert(rb);
    finish();
    NSData *data = [r copyReadback:rb error:&e];
    assert(data && data.length == (size_t)W * H * 4);
    return Bytes((const uint8_t *)data.bytes, (const uint8_t *)data.bytes + data.length);
}
/* dst = src (MAD src * 1 + 0); rgb and alpha are or-ed into US_ALU_RGB_INST and US_ALU_ALPHA_INST. */
static void put_move(uint32_t *w, uint32_t control, unsigned src, unsigned dst, uint32_t rgb, uint32_t alpha) {
    const uint32_t v[6] = {control,          src | K << 10 | K << 20,       src | K << 10 | K << 20,
                           0x00db0220 | rgb, 0x00c0c000 | dst << 4 | alpha, 0x20490000 | dst << 4};
    memcpy(w, v, sizeof v);
}
static void put_flow(uint32_t *w, uint32_t inst, unsigned address) {
    const uint32_t v[6] = {0x402, 0, inst, address << 16, 0, 0};
    memcpy(w, v, sizeof v);
}
static PtR2ShaderIR pvs;
/* The image's program (count instructions after the three header words) prepared for one varying into T0. */
static PtR2Program *prepare(const uint32_t *image, unsigned count, PtR2ShaderIR *us) {
    PtR2ShaderError er = {};
    NSError *e = nil;
    if (pt_r2_shader_decode(PT_R2_SHADER_US, PT_R2_SHADER_FP32_SEPARATE, image, 3 + 6 * count, 0, us, &er) !=
        PT_R2_SHADER_OK) {
        fprintf(stderr, "decode: %s\n", er.reason);
        assert(0);
    }
    PtR2ShaderInterface vi = {}, fi = {};
    vi.abi = fi.abi = PT_R2_SHADER_ABI;
    vi.input_count = vi.output_count = 2;
    vi.constant_count = 1;
    fi.input_count = 1;
    fi.output_count = 4;
    fi.constant_count = 256;
    fi.texture_mask = us->textures;
    PtR2Route route = {};
    route.colorMask = 15;
    route.varyingCount = 1;
    route.pvsOutput[0] = 1;
    route.sampleCount = 1;
    route.stride = 32;
    route.attribute[0] = (PtR2Attribute){0, 4, 0};
    route.attribute[1] = (PtR2Attribute){16, 4, 0};
    PtR2Program *p = [r preparePVS:&pvs vertexInterface:&vi fragment:us interface:&fi route:route error:&e];
    if (!p)
        fprintf(stderr, "prepare: %s\n", e.localizedDescription.UTF8String);
    assert(p);
    return p;
}
/* One triangle over the whole target at depth 0.5. The varying is (u, v, 0, 1) with u and v from 0 to 1 over the
 * target, v down the rows as they are read back. */
static void draw(PtR2Program *p, PtR2Target *t, const float *fc, NSArray *textures, BOOL linear, bool depth) {
    PtR2Raster raster = {};
    raster.width = W;
    raster.height = H;
    raster.zfar = 1;
    raster.scissorWidth = W;
    raster.scissorHeight = H;
    raster.depthCompare = 7;
    raster.depthWrite = depth;
    const float v[3][8] = {{-1, 1, 0.5f, 1, 0, 0, 0, 1}, {3, 1, 0.5f, 1, 2, 0, 0, 1}, {-1, -3, 0.5f, 1, 0, 2, 0, 1}};
    const uint32_t ix[3] = {0, 1, 2};
    static float vc[1024];
    NSError *e = nil;
    BOOL ok = [r draw:p
                       target:t
                     vertices:v
                        count:3
                      indices:ix
                        count:3
              vertexConstants:vc
            fragmentConstants:fc
                     textures:textures
                       linear:linear
                       raster:raster
                        error:&e];
    if (!ok)
        fprintf(stderr, "draw: %s\n", e.localizedDescription.UTF8String);
    assert(ok);
}
int main(int argc, char **argv) {
    @autoreleasepool {
        const char *arg = argc > 1 ? argv[1] : "1";
        setenv("OPTICS_INTERNAL", arg, 1);
        unsigned k = pt_r2_scale_parse(arg);
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        assert(device);
        NSError *e = nil;
        r = [[PtR2Renderer alloc] initWithDevice:device limits:pt_r2_default_limits(device) error:&e];
        assert(r && optics_draw_passthrough(2, &pvs));
        static PtR2ShaderIR us;
        static float fc[1024];
        uint32_t image[3 + 6 * 8] = {PT_R2_R500_US, 0, 0};
        uint32_t *code = image + 3;
        PtR2Target *t = [r targetWidth:W height:H samples:(PtR2MsaaInput) {} error:&e];
        PtR2Depth *z = [r depthWidth:W height:H error:&e];
        assert(t && z && [r clear:t color:MTLClearColorMake(0, 0, 0, 1) depth:1 error:&e] &&
               [r target:t depth:z error:&e] && t.scale == k);

        /* 1. Depth output: the colour is C1, the depth C2's alpha (0.25), not the triangle's 0.5. */
        put_move(code, WRITE, K | 2, 2, 0, 0);
        put_move(code + 6, OUT, K | 1, 0, 0, 0);
        put_move(code + 12, 1 | LAST, 2, 0, 0, 1u << 31);
        PtR2Program *p = prepare(image, 3, &us);
        assert(us.writes_depth);
        const float c1[4] = {1, 0, 0, 1}, c2[4] = {0, 1, 0, 0.25f};
        memcpy(fc + 4, c1, sizeof c1);
        memcpy(fc + 8, c2, sizeof c2);
        draw(p, t, fc, @[], NO, true);
        Bytes got = pixels(t);
        const uint8_t red[4] = {255, 0, 0, 255}, green[4] = {0, 255, 0, 255};
        for (size_t i = 0; i < got.size(); i += 4)
            assert(!memcmp(&got[i], red, 4));
        {
            PtR2Readback *rb = [r readbackDepth:z y:0 height:H error:&e];
            assert(rb);
            finish();
            NSData *d24 = [r copyDepthReadback:rb format:2 error:&e];
            assert(d24 && d24.length == (size_t)W * H * 4);
            for (unsigned i = 0; i < W * H; i++) {
                float v;
                uint8_t s;
                assert(optics_depth_unpack(2, (const uint8_t *)d24.bytes + (size_t)i * 4, &v, &s));
                assert(fabsf(v - 0.25f) < 1e-6f);
            }
        }
        /* The depth it wrote is what the next draw is tested against: LESS at 0.5 fails everywhere. */
        {
            static PtR2ShaderIR plain;
            put_move(code, WRITE, K | 2, 2, 0, 0);
            put_move(code + 6, OUT | LAST, 2, 0, 0, 0);
            PtR2Program *q = prepare(image, 2, &plain);
            PtR2Raster raster = {};
            raster.width = W;
            raster.height = H;
            raster.zfar = 1;
            raster.scissorWidth = W;
            raster.scissorHeight = H;
            raster.depthCompare = 1;
            const float v[3][8] = {
                    {-1, 1, 0.5f, 1, 0, 0, 0, 1}, {3, 1, 0.5f, 1, 2, 0, 0, 1}, {-1, -3, 0.5f, 1, 0, 2, 0, 1}};
            const uint32_t ix[3] = {0, 1, 2};
            static float vc[1024];
            assert([r draw:q
                               target:t
                             vertices:v
                                count:3
                              indices:ix
                                count:3
                      vertexConstants:vc
                    fragmentConstants:fc
                             textures:@[]
                               linear:NO
                               raster:raster
                                error:&e]);
            got = pixels(t);
            for (size_t i = 0; i < got.size(); i += 4)
                assert(!memcmp(&got[i], red, 4));
        }

        /* 2. IF/ELSE/ENDIF per fragment: if (u - 0.5 < 0) C1 else C2. C3 = (-0.5, 0, 0, 0); the comparison is on a
         *    value the presubtract makes: T0 + C3 (SRCP_OP 2, A1 + A0 with A0 = C3, A1 = T0; RGB_SEL_A = SRCP). */
        const float c3[4] = {-0.5f, 0, 0, 0}, c2a[4] = {0, 1, 0, 1};
        memcpy(fc + 8, c2a, sizeof c2a);
        memcpy(fc + 12, c3, sizeof c3);
        put_move(code, WRITE | 1 << 23, 0, 3, 1u << 31, 0);
        code[1] = (K | 3) | 0 << 10 | K << 20 | 2u << 30; /* A0 = C3, A1 = T0, presubtract A1 + A0 */
        code[3] = (0x00db0220 & ~3u) | 3 | 1u << 31; /* argument A from the presubtract */
        put_flow(code + 6, 0x0f << 8 | 2 << 24 | 2 << 26, 4);
        put_move(code + 12, WRITE, K | 1, 2, 0, 0);
        put_flow(code + 18, 1 << 4 | 1 << 16 | 1 << 26, 6);
        put_move(code + 24, WRITE, K | 2, 2, 0, 0);
        put_flow(code + 30, 1 << 5 | 1 << 16 | 1 << 24, 6);
        put_move(code + 36, OUT | LAST, 2, 0, 0, 0);
        p = prepare(image, 7, &us);
        assert(us.step_count == 7 && us.step[1].kind == PT_R2_STEP_FLOW);
        draw(p, t, fc, @[], NO, false);
        got = pixels(t);
        for (unsigned y = 0; y < H; y++)
            for (unsigned x = 0; x < W; x++) /* u is (x + 0.5) / W at a pixel's centre: the halves meet at W / 2 */
                if (x != W / 2 - 1 && x != W / 2) /* at x1.5 the two pixels at the edge share a texel */
                    assert(!memcmp(&got[((size_t)y * W + x) * 4], x < W / 2 ? red : green, 4));
        if (k != 3)
            for (unsigned y = 0; y < H; y++)
                assert(!memcmp(&got[((size_t)y * W + W / 2 - 1) * 4], red, 4) &&
                       !memcmp(&got[((size_t)y * W + W / 2) * 4], green, 4));

        /* 3. A measurement for the graphics suite's Core Image tests at the internal resolution (the suite's squares:
         *    8 pixels, colours 0.9 0.2 0.1 and 0.1 0.3 0.8). The texture is drawn one texel to a pixel into the
         *    target with depth and read back. Printed: how many of the 4096 pixels differ from the texture by more
         *    than 6 in a channel, and the largest difference, with nearest and with linear filtering. */
        Bytes squares((size_t)W * H * 4);
        for (unsigned y = 0; y < H; y++)
            for (unsigned x = 0; x < W; x++) {
                const uint8_t a[4] = {230, 51, 26, 255}, b[4] = {26, 77, 204, 255};
                memcpy(&squares[((size_t)y * W + x) * 4], ((x >> 3) ^ (y >> 3)) & 1 ? b : a, 4);
            }
        OpticsPixelLayout l = {OPTICS_PIXEL_RGBA8, {0, 1, 2, 3}};
        PtR2Texture *tex = [r textureWidth:W height:H bytes:squares.data() rowBytes:W * 4 layout:l error:&e];
        assert(tex);
        const uint32_t lookup[6] = {0x7803, 1 << 22, 0xe401e400, 0, 0, 0}; /* TEX unit 0, T0 to T1 */
        memcpy(code, lookup, sizeof lookup);
        put_move(code + 6, OUT | LAST, 1, 0, 0, 0);
        p = prepare(image, 2, &us);
        unsigned out[2], worst[2];
        for (unsigned linear = 0; linear < 2; linear++) {
            draw(p, t, fc, @[ tex ], linear != 0, false);
            got = pixels(t);
            out[linear] = worst[linear] = 0;
            for (unsigned i = 0; i < W * H; i++) {
                unsigned d = 0;
                for (unsigned c = 0; c < 4; c++)
                    d = std::max(d, (unsigned)abs((int)got[i * 4 + c] - (int)squares[i * 4 + c]));
                worst[linear] = std::max(worst[linear], d);
                out[linear] += d > 6;
            }
        }
        if (k == PT_R2_SCALE_ONE)
            assert(!worst[0] && !worst[1]); /* at the guest's own resolution the texture comes back as it is */
        [r close];
        r = nil;
        printf("optics-r500-fragment-metal x%g: ok (depth output, IF/ELSE/ENDIF); squares drawn 1:1 differ in %u of "
               "%u pixels (worst %u) nearest, %u (worst %u) linear\n",
               k * 0.5, out[0], W * H, worst[0], out[1], worst[1]);
    }
    return 0;
}
