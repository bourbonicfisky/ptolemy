// SPDX-License-Identifier: GPL-2.0-or-later
#import <Metal/Metal.h>
#include <assert.h>
#include <sys/mman.h>
#include <unistd.h>
#include "pci-core.h"

int main(void)
{
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device)
            return 77;
        unsigned w = 800, h = 600, pitch = 832;
        size_t length = 4096 + w*h*4 + 16384;
        FILE *file = tmpfile();
        assert(file && ftruncate(fileno(file), length) == 0);
        unsigned char *p = mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_SHARED, fileno(file), 0);
        assert(p != MAP_FAILED);
        memset(p, 0xa5, length);
        void *scan = pt_scan_open(p, length - 16384);
        assert(scan && !pt_scan_open(p + 1, length));
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                    width:pitch height:h mipmapped:NO];
        d.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex = [device newTextureWithDescriptor:d];
        unsigned char *in = malloc(pitch*h*4);
        for (unsigned i = 0; i < pitch*h*4; ++i)
            in[i] = (i * 73 + i / 1024) & 255;
        [tex replaceRegion:MTLRegionMake2D(0,0,pitch,h) mipmapLevel:0 withBytes:in bytesPerRow:pitch*4];
        assert(!pt_scan_write(scan, (__bridge void *)tex, pitch, h));
        assert(pt_scan_write(scan, (__bridge void *)tex, w, h));
        for (unsigned y=0; y<h; ++y)
            for (unsigned x=0; x<w; ++x)
                for (unsigned c=0; c<4; ++c)
                    assert(p[4096+(y*w+x)*4+c] == in[(y*pitch+x)*4+(c==0?2:c==2?0:c)]);
        for (size_t i=0; i<length; ++i)
            if (i<4096 || i>=length-16384)
                assert(p[i]==0xa5);
        free(in);
        pt_scan_close(scan);
        munmap(p, length);
        fclose(file);
        puts("PASS: Metal shared BGRA export, padded rows, all channels, header and cursor");
    }
}
