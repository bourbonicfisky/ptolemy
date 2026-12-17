// SPDX-License-Identifier: GPL-2.0-or-later
// The display and emulator are separate processes. Have Metal write a
// completed Optics texture directly into the existing shared BGRA slot.
// Never publish state 1 or unmap the slot while Metal owns the write.
#import <Metal/Metal.h>
#include <unistd.h>

@interface PTScan : NSObject
@property(nonatomic, strong) id<MTLCommandQueue> queue;
@property(nonatomic, strong) id<MTLBuffer> buffer;
@property(nonatomic, strong) id<MTLComputePipelineState> pipeline;
@property(nonatomic) size_t capacity;
@end
@implementation PTScan
@end

void *pt_scan_open(void *base, size_t bytes)
{
    @autoreleasepool {
        size_t page = getpagesize();
        if (!base || (uintptr_t)base % page || bytes <= 4096 || bytes > 64u * 1024 * 1024)
            return NULL;
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        PTScan *p = [PTScan new];
        p.queue = [device newCommandQueue];
        // mmap covers whole VM pages. The kernel writes only visible pixels,
        // never the header, cursor plane or final page's padding.
        p.buffer = [device newBufferWithBytesNoCopy:base length:(bytes + page - 1) & ~(page - 1)
                                           options:MTLResourceStorageModeShared deallocator:nil];
        p.capacity = bytes - 4096;
        NSString *source = @"#include <metal_stdlib>\n"
            "using namespace metal;\n"
            "kernel void export_bgra(texture2d<float, access::read> src [[texture(0)]], "
            "device uchar4 *dst [[buffer(0)]], constant uint &width [[buffer(1)]], "
            "uint2 xy [[thread_position_in_grid]]) { "
            "dst[xy.y * width + xy.x] = uchar4(round(src.read(xy).bgra * 255.0f)); }";
        NSError *error = nil;
        id<MTLLibrary> lib = [device newLibraryWithSource:source options:nil error:&error];
        if (lib)
            p.pipeline = [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"export_bgra"]
                                                               error:&error];
        if (!p.buffer || !p.pipeline || !p.queue) {
            NSLog(@"Optics shared export unavailable: %@", error);
            return NULL;
        }
        return (__bridge_retained void *)p;
    }
}

int pt_scan_write(void *opaque, void *texture, unsigned w, unsigned h)
{
    @autoreleasepool {
        PTScan *p = (__bridge PTScan *)opaque;
        id<MTLTexture> src = (__bridge id<MTLTexture>)texture;
        if (!w || !h || (size_t)w * h > p.capacity / 4 || src.width < w || src.height < h ||
            src.pixelFormat != MTLPixelFormatRGBA8Unorm || src.device != p.queue.device)
            return 0;
        id<MTLCommandBuffer> cmd = [p.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        if (!enc)
            return 0;
        [enc setComputePipelineState:p.pipeline];
        [enc setTexture:src atIndex:0];
        [enc setBuffer:p.buffer offset:4096 atIndex:0];
        [enc setBytes:&w length:sizeof(w) atIndex:1];
        [enc dispatchThreads:MTLSizeMake(w,h,1) threadsPerThreadgroup:MTLSizeMake(16,8,1)];
        [enc endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];
        return cmd.status == MTLCommandBufferStatusCompleted;
    }
}

void pt_scan_close(void *opaque)
{
    (void)CFBridgingRelease(opaque);
}
