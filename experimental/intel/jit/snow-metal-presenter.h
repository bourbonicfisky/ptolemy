// SPDX-License-Identifier: GPL-2.0-or-later
// Zero-copy Metal CAMetalLayer + CVDisplayLink presenter for Snow Leopard.
// Leases immutable Metal textures directly from liboptics (pt_optics_frame_acquire),
// composites the AVIVO hardware cursor in the fragment shader from live atomic
// register state, and runs MetalFX spatial upscaling asynchronously in the same
// command buffer (no GPU->CPU readback, no main-thread waitUntilCompleted).
#pragma once
#import <AppKit/AppKit.h>
#import <CoreVideo/CoreVideo.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <QuartzCore/QuartzCore.h>
#include <math.h>
#include <os/lock.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>
#include "../optics/pci-core.h"
#include "snow-cursor.h"
#include "snow-frame-pace.h"
#include "snow-pointer-lead.h"
#include "snow-upscale.h"
#include "xnu-pointer.h"

static NSString *const snowMetalShader =
    @"#include <metal_stdlib>\n"
     "using namespace metal;\n"
     "struct V { float4 pos [[position]]; };\n"
     "vertex V vs(uint id [[vertex_id]]) {\n"
     "    float2 p = float2((id << 1) & 2, id & 2);\n"
     "    V v;\n"
     "    v.pos = float4(p * 2 - 1, 0, 1);\n"
     "    return v;\n"
     "}\n"
     "struct P {\n"
     "    uint w, h, line, internal;\n"
     "    float2 scale, offset;\n"
     "    int2 cursor;\n"
     "    uint2 csize;\n"
     "    uint visible, premult, pad0, pad1;\n"
     "};\n"
     "// AVIVO 32-bit BGRA cursor: stride 64 pixels; mode 2 premult, mode 3 unpremult.\n"
     "float3 avivo_cursor(float3 c, float2 g, constant P &p, device const uchar4 *cur) {\n"
     "    int2 cp = int2(g) - p.cursor;\n"
     "    if (!p.visible || any(cp < int2(0)) || any(cp >= int2(p.csize))) return c;\n"
     "    uchar4 px = cur[cp.y * 64 + cp.x];\n"
     "    uint a = px.w;\n"
     "    if (!a && !p.premult) return c;\n"
     "    float3 src = float3(px.z, px.y, px.x);\n"
     "    float inv = (255.0 - float(a)) / 255.0;\n"
     "    if (p.premult) return min(src + c * inv, 255.0);\n"
     "    return (src * float(a) + c * (255.0 - float(a))) / 255.0;\n"
     "}\n"
     "float2 share(float2 g, float2 scale, thread float2 &k) {\n"
     "    float2 r = 0.5 / scale, b = g + r;\n"
     "    k = floor(b);\n"
     "    return clamp((b - k) / (2.0 * r), 0.0, 1.0);\n"
     "}\n"
     "float3 texel_bgrx(constant P &p, device const uchar *m, uint x, uint y) {\n"
     "    uint a = y * p.line + x * 4;\n"
     "    return float3(m[a + 2], m[a + 1], m[a]);\n"
     "}\n"
     "fragment float4 fs(V in [[stage_in]], constant P &p [[buffer(0)]],\n"
     "        device const uchar *m [[buffer(1)]], device const uchar4 *cur [[buffer(3)]]) {\n"
     "    float2 g = (in.pos.xy - p.offset) / p.scale, k;\n"
     "    if (g.x < 0 || g.y < 0 || g.x >= float(p.w) || g.y >= float(p.h)) return float4(0, 0, 0, 1);\n"
     "    float2 w = share(g, p.scale, k);\n"
     "    uint2 hi = uint2(min(k, float2(p.w - 1, p.h - 1))), lo = uint2(max(k - 1.0, 0.0));\n"
     "    float3 c = mix(mix(texel_bgrx(p, m, lo.x, lo.y), texel_bgrx(p, m, hi.x, lo.y), w.x),\n"
     "            mix(texel_bgrx(p, m, lo.x, hi.y), texel_bgrx(p, m, hi.x, hi.y), w.x), w.y);\n"
     "    return float4(avivo_cursor(c, g, p, cur) / 255.0, 1);\n"
     "}\n"
     "fragment float4 fst(V in [[stage_in]], constant P &p [[buffer(0)]],\n"
     "        texture2d<float, access::read> t [[texture(0)]], device const uchar4 *cur [[buffer(3)]]) {\n"
     "    float2 g = (in.pos.xy - p.offset) / p.scale, k;\n"
     "    if (g.x < 0 || g.y < 0 || g.x >= float(p.w) || g.y >= float(p.h)) return float4(0, 0, 0, 1);\n"
     "    float2 w = share(g, p.scale, k);\n"
     "    uint2 hi = uint2(min(k, float2(p.w - 1, p.h - 1))), lo = uint2(max(k - 1.0, 0.0));\n"
     "    float4 q = mix(mix(t.read(lo), t.read(uint2(hi.x, lo.y)), w.x),\n"
     "            mix(t.read(uint2(lo.x, hi.y)), t.read(hi), w.x), w.y);\n"
     "    return float4(avivo_cursor(q.rgb * 255.0, g, p, cur) / 255.0, 1);\n"
     "}\n"
     "fragment float4 fstl(V in [[stage_in]], constant P &p [[buffer(0)]],\n"
     "        texture2d<float> t [[texture(0)]], device const uchar4 *cur [[buffer(3)]]) {\n"
     "    constexpr sampler lin(filter::linear, address::clamp_to_edge);\n"
     "    float2 g = (in.pos.xy - p.offset) / p.scale, size = float2(p.w, p.h);\n"
     "    if (g.x < 0 || g.y < 0 || g.x >= size.x || g.y >= size.y) return float4(0, 0, 0, 1);\n"
     "    float m = float(p.internal) * 0.5;\n"
     "    float4 q = p.scale.x < m || p.scale.y < m\n"
     "        ? t.sample(lin, min(g * m, size * m - 0.5) / float2(t.get_width(), t.get_height()))\n"
     "        : t.read(uint2(g * m));\n"
     "    return float4(avivo_cursor(q.rgb * 255.0, g, p, cur) / 255.0, 1);\n"
     "}\n"
     "fragment float4 fsc(V in [[stage_in]], constant P &p [[buffer(0)]],\n"
     "        texture2d<float, access::read> t [[texture(0)]], device const uchar4 *cur [[buffer(3)]]) {\n"
     "    float2 o = in.pos.xy - p.offset;\n"
     "    if (o.x < 0 || o.y < 0 || o.x >= float(t.get_width()) || o.y >= float(t.get_height()))\n"
     "        return float4(0, 0, 0, 1);\n"
     "    float3 c = t.read(uint2(o)).rgb * 255.0;\n"
     "    float2 g = o / p.scale;\n"
     "    return float4(avivo_cursor(c, g, p, cur) / 255.0, 1);\n"
     "}\n";

typedef struct {
    uint32_t w, h, line, internal;
    float sx, sy, ox, oy;
    int32_t cx, cy;
    uint32_t cw, ch, visible, premult, pad0, pad1;
} SnowMetalParams;

@interface SnowMetalPresenter : NSObject
@property(nonatomic, readonly) CAMetalLayer *layer;
- (instancetype)initWithLayer:(CAMetalLayer *)layer
                     onResize:(void (^)(unsigned width, unsigned height, BOOL hasPixels))onResize;
- (void)attachCard:(PtRadeon *)card cursor:(SnowCursorState *)cursor;
- (void)detach;
- (void)updateViewport:(CGSize)drawableSize
                 scale:(CGFloat)backingScale
             scaleMode:(int)scaleMode
               upscale:(BOOL)upscale
          inLiveResize:(BOOL)inLiveResize
                active:(BOOL)active;
- (void)updateDisplayID:(CGDirectDisplayID)displayID;
- (void)refreshPeriod:(double)seconds;
// Where the Mac's pointer is over the guest, as the tablet reports it
// (xnu_tablet_axis), and whether it is hidden there with its reports going
// to the guest: the cursor image is then drawn at that place.
- (void)hostPointerX:(int32_t)x y:(int32_t)y;
- (void)hostPointerLeads:(BOOL)leads;
- (void)presentTick;
- (CGImageRef)copySnapshotImage CF_RETURNS_RETAINED;
@end

static CVReturn snow_display_link_cb(CVDisplayLinkRef link, const CVTimeStamp *now, const CVTimeStamp *out,
                                     CVOptionFlags flagsIn, CVOptionFlags *flagsOut, void *ctx);

@implementation SnowMetalPresenter {
    CAMetalLayer *_layer;
    void (^_onResize)(unsigned, unsigned, BOOL);
    id<MTLDevice> _dev;
    id<MTLCommandQueue> _queue;
    id<MTLRenderPipelineState> _pipeBuf, _pipeTex, _pipeLarge, _pipeCopy;
    id<MTLFXSpatialScaler> _fx;
    id<MTLTexture> _fxIn, _fxOut;
    NSUInteger _fxSize[4];
    BOOL _fxValid;
    id<MTLBuffer> _cursorBuf;
    id<MTLCommandBuffer> _last;
    CVDisplayLinkRef _displayLink;
    CGDirectDisplayID _displayID;

    os_unfair_lock _stateLock;
    os_unfair_lock _presentLock;
    _Atomic unsigned _inFlight;
    PtRadeon *_card;
    SnowCursorState *_cursor;
    BOOL _stopped;

    CGSize _drawableSize;
    CGFloat _backingScale;
    int _scaleMode;
    BOOL _upscale, _inLiveResize, _active;

    uint32_t _curGen, _curW, _curH;
    uint64_t _shownEpoch, _shownSeq;
    uint32_t _shownCurGen;
    SnowMetalParams _shownParams;
    CGSize _shownDrawable;
    BOOL _shownFx, _hasPresented;

    unsigned _reportedW, _reportedH;
    BOOL _reportedPixels;

    // The picture on screen stays leased, so that the pointer can be drawn
    // over it again while a newer one waits for its refresh.
    SnowFramePace _pace;
    PtOpticsFrame _held;
    BOOL _hasHeld;
    _Atomic double _refresh; // seconds per display refresh, 0 unknown
    _Atomic uint32_t _hostAt; // tablet x in the low half, y in the high
    _Atomic bool _hostLeads;
    double _refreshMean;
    SnowPointerLead _lead;
    uint32_t _curKey;
}
@synthesize layer = _layer;

- (instancetype)initWithLayer:(CAMetalLayer *)layer
                     onResize:(void (^)(unsigned, unsigned, BOOL))onResize
{
    if (!(self = [super init])) return nil;
    _layer = layer;
    _onResize = [onResize copy];
    _stateLock = OS_UNFAIR_LOCK_INIT;
    _presentLock = OS_UNFAIR_LOCK_INIT;
    _backingScale = 1;
    _dev = MTLCreateSystemDefaultDevice();
    if (!_dev) return nil;
    _queue = [_dev newCommandQueue];
    if (!_queue) return nil;
    _layer.device = _dev;
    _layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    _layer.opaque = YES;
    _layer.framebufferOnly = YES;
    _layer.displaySyncEnabled = YES;

    NSError *err = nil;
    id<MTLLibrary> lib = [_dev newLibraryWithSource:snowMetalShader options:nil error:&err];
    if (!lib) {
        NSLog(@"SnowMetalPresenter shader error: %@", err);
        return nil;
    }
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"vs"];
    d.colorAttachments[0].pixelFormat = _layer.pixelFormat;
    d.fragmentFunction = [lib newFunctionWithName:@"fs"];
    _pipeBuf = [_dev newRenderPipelineStateWithDescriptor:d error:&err];
    d.fragmentFunction = [lib newFunctionWithName:@"fst"];
    _pipeTex = [_dev newRenderPipelineStateWithDescriptor:d error:&err];
    d.fragmentFunction = [lib newFunctionWithName:@"fstl"];
    _pipeLarge = [_dev newRenderPipelineStateWithDescriptor:d error:&err];
    d.fragmentFunction = [lib newFunctionWithName:@"fsc"];
    _pipeCopy = [_dev newRenderPipelineStateWithDescriptor:d error:&err];
    if (!_pipeBuf || !_pipeTex || !_pipeLarge || !_pipeCopy) {
        NSLog(@"SnowMetalPresenter pipeline error: %@", err);
        return nil;
    }
    _cursorBuf = [_dev newBufferWithLength:64 * 64 * 4 options:MTLResourceStorageModeShared];
    memset(_cursorBuf.contents, 0, 64 * 64 * 4);
    return self;
}

- (void)dealloc
{
    [self detach];
}

- (void)attachCard:(PtRadeon *)card cursor:(SnowCursorState *)cursor
{
    os_unfair_lock_lock(&_presentLock);
    _card = card;
    _cursor = cursor;
    _stopped = NO;
    _hasPresented = NO;
    _fxValid = NO;
    _shownEpoch = 0;
    _shownSeq = 0;
    _hasHeld = NO;
    _pace = (SnowFramePace){0};
    os_unfair_lock_unlock(&_presentLock);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (!_displayLink && CVDisplayLinkCreateWithActiveCGDisplays(&_displayLink) == kCVReturnSuccess) {
        CVDisplayLinkSetOutputCallback(_displayLink, snow_display_link_cb, (__bridge void *)self);
        if (_displayID) CVDisplayLinkSetCurrentCGDisplay(_displayLink, _displayID);
        CVDisplayLinkStart(_displayLink);
    }
#pragma clang diagnostic pop
}

- (void)detach
{
    CVDisplayLinkRef link = NULL;
    os_unfair_lock_lock(&_stateLock);
    _stopped = YES;
    link = _displayLink;
    _displayLink = NULL;
    os_unfair_lock_unlock(&_stateLock);

    // CVDisplayLinkStop waits for any in-flight callback to return.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (link) {
        CVDisplayLinkStop(link);
        CVDisplayLinkRelease(link);
    }
#pragma clang diagnostic pop
    os_unfair_lock_lock(&_presentLock);
    id<MTLCommandBuffer> last = _last;
    _last = nil;
    if (_hasHeld && _card) pt_optics_frame_release(_card, &_held);
    _hasHeld = NO;
    _card = NULL;
    _cursor = NULL;
    os_unfair_lock_unlock(&_presentLock);
    if (last) [last waitUntilCompleted];
    while (atomic_load_explicit(&_inFlight, memory_order_acquire) != 0) usleep(100);
}

- (void)updateViewport:(CGSize)drawableSize
                 scale:(CGFloat)backingScale
             scaleMode:(int)scaleMode
               upscale:(BOOL)upscale
          inLiveResize:(BOOL)inLiveResize
                active:(BOOL)active
{
    os_unfair_lock_lock(&_stateLock);
    _drawableSize = drawableSize;
    _backingScale = backingScale > 0 ? backingScale : 1;
    _scaleMode = scaleMode;
    _upscale = upscale;
    _inLiveResize = inLiveResize;
    _active = active;
    os_unfair_lock_unlock(&_stateLock);
}

- (void)updateDisplayID:(CGDirectDisplayID)displayID
{
    if (!displayID) return;
    os_unfair_lock_lock(&_stateLock);
    _displayID = displayID;
    CVDisplayLinkRef link = _displayLink;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (link) CVDisplayLinkSetCurrentCGDisplay(link, displayID);
#pragma clang diagnostic pop
    os_unfair_lock_unlock(&_stateLock);
}

- (BOOL)ensureScalerW:(NSUInteger)w h:(NSUInteger)h ow:(NSUInteger)ow oh:(NSUInteger)oh
{
    if (_fxSize[0] == w && _fxSize[1] == h && _fxSize[2] == ow && _fxSize[3] == oh)
        return _fx != nil;
    _fxSize[0] = w;
    _fxSize[1] = h;
    _fxSize[2] = ow;
    _fxSize[3] = oh;
    _fx = nil;
    _fxIn = _fxOut = nil;
    _fxValid = NO;
    if (![MTLFXSpatialScalerDescriptor supportsDevice:_dev]) return NO;
    MTLFXSpatialScalerDescriptor *sd = [MTLFXSpatialScalerDescriptor new];
    sd.inputWidth = w;
    sd.inputHeight = h;
    sd.outputWidth = ow;
    sd.outputHeight = oh;
    sd.colorTextureFormat = sd.outputTextureFormat = _layer.pixelFormat;
    sd.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
    id<MTLFXSpatialScaler> fx = [sd newSpatialScalerWithDevice:_dev];
    if (!fx) return NO;
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:_layer.pixelFormat
                                                                                  width:w
                                                                                 height:h
                                                                              mipmapped:NO];
    td.storageMode = MTLStorageModePrivate;
    td.usage = fx.colorTextureUsage | MTLTextureUsageRenderTarget;
    _fxIn = [_dev newTextureWithDescriptor:td];
    td.width = ow;
    td.height = oh;
    td.usage = fx.outputTextureUsage | MTLTextureUsageShaderRead;
    _fxOut = [_dev newTextureWithDescriptor:td];
    if (_fxIn && _fxOut) _fx = fx;
    return _fx != nil;
}

- (void)hostPointerX:(int32_t)x y:(int32_t)y
{
    atomic_store_explicit(&_hostAt, (uint32_t)(x & 0xffff) | (uint32_t)(y & 0xffff) << 16, memory_order_relaxed);
}

- (void)hostPointerLeads:(BOOL)leads
{
    atomic_store_explicit(&_hostLeads, leads, memory_order_relaxed);
}

- (void)refreshPeriod:(double)seconds
{
    atomic_store_explicit(&_refresh, seconds, memory_order_relaxed);
}

- (void)presentTick
{
    if (!os_unfair_lock_trylock(&_presentLock)) return;
    @autoreleasepool {
        PtRadeon *card = _card;
        SnowCursorState *cursor = _cursor;
        os_unfair_lock_lock(&_stateLock);
        BOOL stopped = _stopped;
        CGSize ds = _drawableSize;
        int scaleMode = _scaleMode;
        BOOL upscaleOn = _upscale;
        BOOL liveResize = _inLiveResize;
        BOOL active = _active;
        os_unfair_lock_unlock(&_stateLock);

        if (stopped || !card || ds.width < 1 || ds.height < 1) {
            os_unfair_lock_unlock(&_presentLock);
            return;
        }
        // A display that refreshes several times per guest picture holds
        // each one for that many refreshes. One that refreshes once takes
        // the pictures in order instead of only the newest.
        double refresh = atomic_load_explicit(&_refresh, memory_order_relaxed);
        unsigned hold = snow_pace_hold(refresh);
        // One guest frame for every `hold` refreshes of this display: ask the
        // guest's panel to run at exactly that rate (snow-beam.h). The
        // measured period wanders by a few parts in a million from callback
        // to callback, so smooth it.
        if (refresh > 0.001) {
            if (!(_refreshMean > 0) || fabs(refresh - _refreshMean) > 0.01 * _refreshMean) _refreshMean = refresh;
            else _refreshMean += (refresh - _refreshMean) / 512;
            pt_xnu_display_period((uint64_t)(hold * _refreshMean * 1e12));
        } else {
            pt_xnu_display_period(0);
        }
        PtOpticsFrame rf = {0};
        if (hold == 1 && _hasHeld ? !pt_optics_frame_acquire_after(card, &_held, &rf) : !pt_optics_frame_acquire(card, &rf)) {
            os_unfair_lock_unlock(&_presentLock);
            return;
        }
        if (!rf.width || !rf.height) {
            pt_optics_frame_release(card, &rf);
            os_unfair_lock_unlock(&_presentLock);
            return;
        }
        if (!_hasHeld || rf.epoch != _held.epoch) _pace = (SnowFramePace){0};
        BOOL newer = !_hasHeld || rf.epoch != _held.epoch || rf.seq != _held.seq;
        BOOL take = snow_pace_show(&_pace, rf.seq, hold);
        // PT_SNOW_PACE_TRACE=1: every few seconds, how many refreshes the
        // pictures stayed on screen (1, 2, ... 8 or more).
        static int trace = -1;
        static unsigned stayed, ticks, hist[9];
        if (trace < 0) trace = getenv("PT_SNOW_PACE_TRACE") != NULL;
        if (trace) {
            stayed++;
            if (newer && take) { hist[stayed > 8 ? 8 : stayed]++; stayed = 0; }
            if (++ticks >= 1200) {
                fprintf(stderr, "presenter pace: refresh %.2f ms, hold %u, pictures by refreshes on screen:"
                        " %u %u %u %u %u %u %u %u+\n", 1e3 * atomic_load_explicit(&_refresh, memory_order_relaxed), hold,
                        hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7], hist[8]);
                memset(hist, 0, sizeof hist);
                ticks = 0;
            }
        }
        if (newer && take) {
            if (_hasHeld) pt_optics_frame_release(card, &_held);
            _held = rf;
            _hasHeld = pt_optics_frame_retain(card, &rf) != 0;
        } else if (newer) {
            // Not its refresh yet: the picture on screen again, for the pointer.
            pt_optics_frame_release(card, &rf);
            rf = _held;
            if (!pt_optics_frame_retain(card, &rf)) {
                _hasHeld = NO;
                os_unfair_lock_unlock(&_presentLock);
                return;
            }
        }

        // Track non-black pixel presence for boot spinner dismissal and --check-desktop.
        BOOL nowHasPixels = _reportedPixels;
        if (!nowHasPixels) {
            if (rf.metal_texture) {
                nowHasPixels = YES;
            } else if (rf.pixels) {
                for (uint32_t y = 0; y < rf.height && !nowHasPixels; y++) {
                    const uint8_t *row = rf.pixels + (size_t)y * rf.line;
                    for (uint32_t x = 0; x < rf.width * 4; x += 4) {
                        if (row[x] || row[x + 1] || row[x + 2]) {
                            nowHasPixels = YES;
                            break;
                        }
                    }
                }
            }
        }
        if (rf.width != _reportedW || rf.height != _reportedH || nowHasPixels != _reportedPixels) {
            _reportedW = rf.width;
            _reportedH = rf.height;
            _reportedPixels = nowHasPixels;
            if (_onResize) {
                unsigned rw = rf.width, rh = rf.height;
                BOOL hp = nowHasPixels;
                void (^cb)(unsigned, unsigned, BOOL) = _onResize;
                dispatch_async(dispatch_get_main_queue(), ^{ cb(rw, rh, hp); });
            }
        }

        // Snapshot live AVIVO hardware cursor state.
        uint64_t cpos = cursor ? atomic_load_explicit(&cursor->pos, memory_order_acquire) : 0;
        if (cursor) {
            os_unfair_lock_lock(&cursor->lock);
            if (cursor->gen != _curGen) {
                _curGen = cursor->gen;
                _curW = cursor->width;
                _curH = cursor->height;
                _cursorBuf = [_dev newBufferWithBytes:cursor->pixels
                                               length:sizeof cursor->pixels
                                              options:MTLResourceStorageModeShared];
                uint32_t key = 2166136261u ^ (_curW << 8 | _curH);
                for (unsigned i = 0; i < 256 * (_curH < 64 ? _curH : 64); i++) key = (key ^ cursor->pixels[i]) * 16777619u;
                _curKey = key;
            }
            os_unfair_lock_unlock(&cursor->lock);
        }
        BOOL guestVisible = ((cpos >> 32) & 1) != 0 && _curW > 0 && _curH > 0;
        pt_xnu_cursor(guestVisible);

        SnowMetalParams p = {0};
        double sx = ds.width / rf.width, sy = ds.height / rf.height, s = fmin(sx, sy);
        if (scaleMode == XNU_INTEGER && s >= 1) s = floor(s);
        if (scaleMode == XNU_STRETCH) {
            p.sx = (float)sx;
            p.sy = (float)sy;
        } else {
            p.sx = p.sy = (float)s;
        }
        p.ox = (float)((ds.width - rf.width * p.sx) * 0.5);
        p.oy = (float)((ds.height - rf.height * p.sy) * 0.5);
        p.w = rf.width;
        p.h = rf.height;
        p.line = rf.line;
        p.cx = (int16_t)(cpos & 0xffffu);
        p.cy = (int16_t)((cpos >> 16) & 0xffffu);
        {
            // The cursor image where the Mac's pointer is (snow-pointer-lead.h).
            static int lead = -1;
            if (lead < 0) { const char *v = getenv("PT_SNOW_POINTER_LEAD"); lead = !v || atoi(v) != 0; }
            uint32_t at = atomic_load_explicit(&_hostAt, memory_order_relaxed);
            BOOL leads = lead && guestVisible && active && atomic_load_explicit(&_hostLeads, memory_order_relaxed);
            int left, top;
            if (snow_lead_place(&_lead, clock_gettime_nsec_np(CLOCK_UPTIME_RAW), _curKey, leads,
                                snow_lead_pixel((int32_t)(at & 0xffff), rf.width),
                                snow_lead_pixel((int32_t)(at >> 16), rf.height), p.cx, p.cy, &left, &top)) {
                p.cx = (int16_t)left;
                p.cy = (int16_t)top;
            }
        }
        p.cw = _curW;
        p.ch = _curH;
        p.visible = guestVisible && active ? 1u : 0u;
        p.premult = (uint32_t)((cpos >> 33) & 1u);

        id<MTLTexture> nativeTex = (__bridge id<MTLTexture>)rf.metal_texture;
        unsigned internal = nativeTex && rf.line >= 8 ? (unsigned)(2 * nativeTex.width / (rf.line / 4)) : 2;
        if (internal < 2 || internal > 4) internal = 2;
        p.internal = internal;

        NSUInteger iw = (NSUInteger)rf.width * internal / 2;
        NSUInteger ih = (NSUInteger)rf.height * internal / 2;
        NSUInteger ow = (NSUInteger)lround((double)rf.width * p.sx);
        NSUInteger oh = (NSUInteger)lround((double)rf.height * p.sy);
        BOOL whole = internal == 2 && iw && ih && ow % iw == 0 && oh % ih == 0;
        BOOL fx = upscaleOn && scaleMode == XNU_FIT && !liveResize &&
                  p.sx >= 1 && p.sy >= 1 && (ow > iw || oh > ih) && !whole &&
                  [self ensureScalerW:iw h:ih ow:ow oh:oh];

        BOOL sameFrame = _hasPresented && rf.epoch == _shownEpoch && rf.seq == _shownSeq;
        if (sameFrame && _curGen == _shownCurGen && CGSizeEqualToSize(ds, _shownDrawable) &&
            fx == _shownFx && !memcmp(&p, &_shownParams, sizeof p)) {
            pt_optics_frame_release(card, &rf);
            os_unfair_lock_unlock(&_presentLock);
            return;
        }

        id<CAMetalDrawable> drawable = [_layer nextDrawable];
        if (!drawable) {
            pt_optics_frame_release(card, &rf);
            os_unfair_lock_unlock(&_presentLock);
            return;
        }

        id<MTLBuffer> srcBuf = nil;
        if (!nativeTex) {
            if (rf.metal_buffer) {
                srcBuf = (__bridge id<MTLBuffer>)rf.metal_buffer;
            } else if (rf.pixels) {
                size_t need = (size_t)rf.line * rf.height;
                // Fallback for malloc-backed frames. A previous command buffer
                // can still be reading its pixels, so never overwrite its buffer.
                srcBuf = [_dev newBufferWithBytes:rf.pixels length:need options:MTLResourceStorageModeShared];
            }
            if (!srcBuf) {
                pt_optics_frame_release(card, &rf);
                os_unfair_lock_unlock(&_presentLock);
                return;
            }
        }

        id<MTLCommandBuffer> cb = [_queue commandBuffer];
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].loadAction = MTLLoadActionClear;
        rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;

        if (fx) {
            // Only re-run Pass 1 + MetalFX when the guest framebuffer itself changed.
            // Cursor-only motion reuses _fxOut and redraws the sharp cursor in Pass 3.
            if (!sameFrame || !_fxValid) {
                SnowMetalParams q = p;
                q.sx = q.sy = internal * 0.5f;
                q.ox = q.oy = 0;
                q.visible = 0;
                rp.colorAttachments[0].texture = _fxIn;
                id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
                if (nativeTex) {
                    [enc setRenderPipelineState:internal > 2 ? _pipeLarge : _pipeTex];
                    [enc setFragmentBytes:&q length:sizeof q atIndex:0];
                    [enc setFragmentTexture:nativeTex atIndex:0];
                } else {
                    [enc setRenderPipelineState:_pipeBuf];
                    [enc setFragmentBytes:&q length:sizeof q atIndex:0];
                    [enc setFragmentBuffer:srcBuf offset:0 atIndex:1];
                }
                [enc setFragmentBuffer:_cursorBuf offset:0 atIndex:3];
                [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                [enc endEncoding];

                _fx.colorTexture = _fxIn;
                _fx.inputContentWidth = iw;
                _fx.inputContentHeight = ih;
                _fx.outputTexture = _fxOut;
                [_fx encodeToCommandBuffer:cb];
                _fxValid = YES;
            }
            rp.colorAttachments[0].texture = drawable.texture;
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            [enc setRenderPipelineState:_pipeCopy];
            [enc setFragmentBytes:&p length:sizeof p atIndex:0];
            [enc setFragmentTexture:_fxOut atIndex:0];
            [enc setFragmentBuffer:_cursorBuf offset:0 atIndex:3];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [enc endEncoding];
        } else {
            _fxValid = NO;
            rp.colorAttachments[0].texture = drawable.texture;
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            if (nativeTex) {
                [enc setRenderPipelineState:internal > 2 ? _pipeLarge : _pipeTex];
                [enc setFragmentBytes:&p length:sizeof p atIndex:0];
                [enc setFragmentTexture:nativeTex atIndex:0];
            } else {
                [enc setRenderPipelineState:_pipeBuf];
                [enc setFragmentBytes:&p length:sizeof p atIndex:0];
                [enc setFragmentBuffer:srcBuf offset:0 atIndex:1];
            }
            [enc setFragmentBuffer:_cursorBuf offset:0 atIndex:3];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [enc endEncoding];
        }

        _shownEpoch = rf.epoch;
        _shownSeq = rf.seq;
        _shownCurGen = _curGen;
        _shownParams = p;
        _shownDrawable = ds;
        _shownFx = fx;
        _hasPresented = YES;

        PtOpticsFrame held = rf;
        atomic_fetch_add_explicit(&_inFlight, 1, memory_order_relaxed);
        [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
            (void)done;
            pt_optics_frame_release(card, &held);
            atomic_fetch_sub_explicit(&self->_inFlight, 1, memory_order_release);
        }];
        [cb presentDrawable:drawable];
        [cb commit];
        _last = cb;
    }
    os_unfair_lock_unlock(&_presentLock);
}

- (CGImageRef)copySnapshotImage
{
    os_unfair_lock_lock(&_presentLock);
    PtRadeon *card = _card;
    SnowCursorState *cursor = _cursor;
    if (!card) {
        os_unfair_lock_unlock(&_presentLock);
        return NULL;
    }
    PtOpticsFrame rf = {0};
    if (!pt_optics_frame_acquire(card, &rf) || !rf.width || !rf.height) {
        if (rf.width) pt_optics_frame_release(card, &rf);
        os_unfair_lock_unlock(&_presentLock);
        return NULL;
    }

    uint64_t cpos = cursor ? atomic_load_explicit(&cursor->pos, memory_order_acquire) : 0;
    if (cursor) {
        os_unfair_lock_lock(&cursor->lock);
        if (cursor->gen != _curGen) {
            _curGen = cursor->gen;
            _curW = cursor->width;
            _curH = cursor->height;
            _cursorBuf = [_dev newBufferWithBytes:cursor->pixels
                                           length:sizeof cursor->pixels
                                          options:MTLResourceStorageModeShared];
        }
        os_unfair_lock_unlock(&cursor->lock);
    }

    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                  width:rf.width
                                                                                 height:rf.height
                                                                              mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> target = [_dev newTextureWithDescriptor:td];
    id<MTLTexture> nativeTex = (__bridge id<MTLTexture>)rf.metal_texture;
    id<MTLBuffer> srcBuf = nil;
    if (!nativeTex) {
        if (rf.metal_buffer) srcBuf = (__bridge id<MTLBuffer>)rf.metal_buffer;
        else if (rf.pixels)
            srcBuf = [_dev newBufferWithBytes:rf.pixels length:(size_t)rf.line * rf.height options:MTLResourceStorageModeShared];
    }
    CGImageRef image = NULL;
    if (target && (nativeTex || srcBuf)) {
        unsigned internal = nativeTex && rf.line >= 8 ? (unsigned)(2 * nativeTex.width / (rf.line / 4)) : 2;
        if (internal < 2 || internal > 4) internal = 2;
        SnowMetalParams p = {
            .w = rf.width, .h = rf.height, .line = rf.line, .internal = internal,
            .sx = 1, .sy = 1, .ox = 0, .oy = 0,
            .cx = (int16_t)(cpos & 0xffffu), .cy = (int16_t)((cpos >> 16) & 0xffffu),
            .cw = _curW, .ch = _curH,
            .visible = ((cpos >> 32) & 1) && _curW && _curH ? 1u : 0u,
            .premult = (uint32_t)((cpos >> 33) & 1u),
        };
        id<MTLCommandBuffer> cb = [_queue commandBuffer];
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = target;
        rp.colorAttachments[0].loadAction = MTLLoadActionClear;
        rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
        if (nativeTex) {
            [enc setRenderPipelineState:internal > 2 ? _pipeLarge : _pipeTex];
            [enc setFragmentBytes:&p length:sizeof p atIndex:0];
            [enc setFragmentTexture:nativeTex atIndex:0];
        } else {
            [enc setRenderPipelineState:_pipeBuf];
            [enc setFragmentBytes:&p length:sizeof p atIndex:0];
            [enc setFragmentBuffer:srcBuf offset:0 atIndex:1];
        }
        [enc setFragmentBuffer:_cursorBuf offset:0 atIndex:3];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status == MTLCommandBufferStatusCompleted) {
            size_t row = (size_t)rf.width * 4, bytes = row * rf.height;
            NSMutableData *data = [NSMutableData dataWithLength:bytes];
            if (data) {
                [target getBytes:data.mutableBytes bytesPerRow:row fromRegion:MTLRegionMake2D(0, 0, rf.width, rf.height) mipmapLevel:0];
                CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
                CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)data);
                image = CGImageCreate(rf.width, rf.height, 8, 32, row, rgb,
                                      kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst,
                                      provider, NULL, false, kCGRenderingIntentDefault);
                CGDataProviderRelease(provider);
                CGColorSpaceRelease(rgb);
            }
        }
    }
    pt_optics_frame_release(card, &rf);
    os_unfair_lock_unlock(&_presentLock);
    return image;
}
@end

static CVReturn snow_display_link_cb(CVDisplayLinkRef link, const CVTimeStamp *now, const CVTimeStamp *out,
                                     CVOptionFlags flagsIn, CVOptionFlags *flagsOut, void *ctx)
{
    (void)now;
    (void)flagsIn;
    (void)flagsOut;
    SnowMetalPresenter *presenter = (__bridge SnowMetalPresenter *)ctx;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    double period = CVDisplayLinkGetActualOutputVideoRefreshPeriod(link);
#pragma clang diagnostic pop
    if (!(period > 0) && out && out->videoTimeScale > 0) period = (double)out->videoRefreshPeriod / out->videoTimeScale;
    [presenter refreshPeriod:period];
    [presenter presentTick];
    return kCVReturnSuccess;
}
