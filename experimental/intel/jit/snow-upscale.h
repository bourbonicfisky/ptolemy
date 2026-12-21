// SPDX-License-Identifier: GPL-2.0-or-later
// MetalFX spatial upscaling for the viewer, as the PowerPC window does it
// (PTStandPresenter in src/stand_window_macos.m): only when the guest is
// shown larger than it is and not at a whole multiple, where plain pixel
// repetition is already exact. The result is an IOSurface a layer shows
// directly; nothing is read back.
#pragma once
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <IOSurface/IOSurface.h>
#import <QuartzCore/QuartzCore.h>

// Whether a guest of w x h shown at ow x oh pixels gains from the scaler.
static inline bool snow_upscale_wanted(unsigned w,unsigned h,unsigned ow,unsigned oh)
{
    if (!w || !h || ow<=w || oh<=h || ow>16384 || oh>16384) return false;
    return ow%w || oh%h || ow/w!=oh/h;
}

@interface SnowUpscaler : NSObject
// BGRX pixels of the guest, top row first. The surface stays valid until
// the call after next; NULL when Metal or MetalFX cannot do it.
- (IOSurfaceRef)scale:(NSData *)frame width:(unsigned)w height:(unsigned)h
          outputWidth:(unsigned)ow outputHeight:(unsigned)oh;
@end

@implementation SnowUpscaler {
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLFXSpatialScaler> scaler;
    id<MTLTexture> input, output[2];
    IOSurfaceRef surface[2];
    unsigned inW,inH,outW,outH,turn;
    BOOL failed;
}
- (void)dealloc
{
    for (int i=0;i<2;i++) if (surface[i]) CFRelease(surface[i]);
}
- (BOOL)prepare:(unsigned)w :(unsigned)h :(unsigned)ow :(unsigned)oh
{
    if (failed) return NO;
    if (scaler && w==inW && h==inH && ow==outW && oh==outH) return YES;
    if (!device) {
        device=MTLCreateSystemDefaultDevice();
        queue=[device newCommandQueue];
    }
    scaler=nil; input=nil;
    for (int i=0;i<2;i++) {
        output[i]=nil;
        if (surface[i]) { CFRelease(surface[i]); surface[i]=NULL; }
    }
    if (!queue || ![MTLFXSpatialScalerDescriptor supportsDevice:device]) { failed=YES; return NO; }
    MTLFXSpatialScalerDescriptor *d=[MTLFXSpatialScalerDescriptor new];
    d.inputWidth=w; d.inputHeight=h; d.outputWidth=ow; d.outputHeight=oh;
    d.colorTextureFormat=MTLPixelFormatBGRA8Unorm;
    d.outputTextureFormat=MTLPixelFormatBGRA8Unorm;
    d.colorProcessingMode=MTLFXSpatialScalerColorProcessingModePerceptual;
    scaler=[d newSpatialScalerWithDevice:device];
    MTLTextureDescriptor *in=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                width:w height:h mipmapped:NO];
    in.usage=scaler.colorTextureUsage|MTLTextureUsageShaderRead;
    input=[device newTextureWithDescriptor:in];
    MTLTextureDescriptor *out=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                 width:ow height:oh mipmapped:NO];
    out.usage=scaler.outputTextureUsage;
    out.storageMode=MTLStorageModeShared;
    NSDictionary *properties=@{(id)kIOSurfaceWidth:@(ow),(id)kIOSurfaceHeight:@(oh),(id)kIOSurfaceBytesPerElement:@4,
                               (id)kIOSurfacePixelFormat:@((uint32_t)'BGRA')};
    for (int i=0;i<2 && scaler && input;i++) {
        surface[i]=IOSurfaceCreate((__bridge CFDictionaryRef)properties);
        if (surface[i]) output[i]=[device newTextureWithDescriptor:out iosurface:surface[i] plane:0];
    }
    if (!scaler || !input || !output[0] || !output[1]) { scaler=nil; failed=YES; return NO; }
    inW=w; inH=h; outW=ow; outH=oh;
    return YES;
}
- (IOSurfaceRef)scale:(NSData *)frame width:(unsigned)w height:(unsigned)h
          outputWidth:(unsigned)ow outputHeight:(unsigned)oh
{
    if (frame.length<(NSUInteger)w*h*4 || ![self prepare:w :h :ow :oh]) return NULL;
    [input replaceRegion:MTLRegionMake2D(0,0,w,h) mipmapLevel:0 withBytes:frame.bytes bytesPerRow:4*w];
    turn^=1;
    scaler.colorTexture=input;
    scaler.outputTexture=output[turn];
    id<MTLCommandBuffer> commands=[queue commandBuffer];
    [scaler encodeToCommandBuffer:commands];
    [commands commit];
    [commands waitUntilCompleted];
    return commands.status==MTLCommandBufferStatusCompleted ? surface[turn] : NULL;
}
@end
