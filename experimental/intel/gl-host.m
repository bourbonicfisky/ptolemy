// Local connections, fixed-size triangle lists, RGBA readback.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "gl-runs.h"
#include "gl-bounds.h"
#include "gl-timing.h"
#include <arpa/inet.h>
#include <math.h>
#include <signal.h>
#include <unistd.h>

static uint8_t pixels[HEIGHT][WIDTH][4];
#include "gl-display.h"
static float depths[HEIGHT][WIDTH];
static id<MTLCommandQueue> queue;
static id<MTLRenderPipelineState> pipeline;
static id<MTLDepthStencilState> depthState;
static id<MTLTexture> target, depth;

static BOOL setupMetal(void) {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) { fprintf(stderr, "Metal device unavailable\n"); exit(77); }
    NSError *error = nil;
    NSString *source =
        @"#include <metal_stdlib>\nusing namespace metal;\n"
        "struct V { packed_float3 p; packed_float3 c; };"
        "struct O { float4 pos [[position]]; float3 color; };"
        "vertex O project(uint i [[vertex_id]], const device V* v [[buffer(0)]]) {"
        " float3 p=v[i].p; O o; o.pos=float4(p.x,-p.y,p.z*0.5+0.5,1.0);"
        " o.color=float3(v[i].c); return o; }"
        "fragment float4 shade(O o [[stage_in]]) { return float4(o.color,1.0); }";
    id<MTLLibrary> lib = [device newLibraryWithSource:source options:nil error:&error];
    if (!lib) { NSLog(@"%@", error); return NO; }
    MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
    desc.vertexFunction = [lib newFunctionWithName:@"project"];
    desc.fragmentFunction = [lib newFunctionWithName:@"shade"];
    desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    pipeline = [device newRenderPipelineStateWithDescriptor:desc error:&error];
    if (!pipeline) { NSLog(@"%@", error); return NO; }
    MTLDepthStencilDescriptor *ds = [MTLDepthStencilDescriptor new];
    ds.depthCompareFunction = MTLCompareFunctionLess;
    ds.depthWriteEnabled = YES;
    depthState = [device newDepthStencilStateWithDescriptor:ds];
    MTLTextureDescriptor *texture = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
        MTLPixelFormatRGBA8Unorm width:WIDTH height:HEIGHT mipmapped:NO];
    texture.storageMode = MTLStorageModeShared;
    texture.usage = MTLTextureUsageRenderTarget;
    target = [device newTextureWithDescriptor:texture];
    texture.storageMode = MTLStorageModePrivate;
    texture.pixelFormat = MTLPixelFormatDepth32Float;
    depth = [device newTextureWithDescriptor:texture];
    queue = [device newCommandQueue];
    return target && depth && depthState && queue;
}

static BOOL metalFrame(const Batch *batch) {
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(.035, .055, .12, 1);
    pass.depthAttachment.texture = depth;
    pass.depthAttachment.loadAction = MTLLoadActionClear;
    pass.depthAttachment.clearDepth = 1;
    id<MTLCommandBuffer> command = [queue commandBuffer];
    id<MTLRenderCommandEncoder> enc = [command renderCommandEncoderWithDescriptor:pass];
    [enc setRenderPipelineState:pipeline];
    [enc setDepthStencilState:depthState];
    [enc setVertexBytes:batch length:sizeof(*batch) atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:VERTICES];
    [enc endEncoding];
    [command commit];
    [command waitUntilCompleted];
    if (command.status != MTLCommandBufferStatusCompleted) return NO;
    [target getBytes:pixels bytesPerRow:WIDTH*4 fromRegion:MTLRegionMake2D(0,0,WIDTH,HEIGHT) mipmapLevel:0];
    return YES;
}

static void referenceFrame(Batch batch) {
    for (int y=0; y<HEIGHT; y++) for (int x=0; x<WIDTH; x++) {
        memcpy(pixels[y][x], (uint8_t[]){9,14,31,255}, 4);
        depths[y][x] = 1;
    }
    for (int i=0; i<VERTICES; ++i) {
        Vertex *v = &batch.v[i];
        v->x = (1+v->x)*WIDTH/2;
        v->y = (1+v->y)*HEIGHT/2;
    }
    for (int i=0; i<VERTICES; i+=3) {
        Vertex a=batch.v[i], b=batch.v[i+1], c=batch.v[i+2];
        BOOL flat = a.r==b.r && a.g==b.g && a.b==b.b && a.r==c.r && a.g==c.g && a.b==c.b;
        float det=(b.y-c.y)*(a.x-c.x)+(c.x-b.x)*(a.y-c.y);
        if (fabsf(det)<1e-6f) continue;
        int left=fminf(a.x,fminf(b.x,c.x)), right=ceilf(fmaxf(a.x,fmaxf(b.x,c.x)));
        int bottom=fminf(a.y,fminf(b.y,c.y)), top=ceilf(fmaxf(a.y,fmaxf(b.y,c.y)));
        for (int y=bottom; y<top; y++) for (int x=left; x<right; x++) {
            float dx=x+.5f-c.x, dy=y+.5f-c.y;
            float u=((b.y-c.y)*dx+(c.x-b.x)*dy)/det;
            float v=((c.y-a.y)*dx+(a.x-c.x)*dy)/det;
            float w=1-u-v;
            if (u<0 || v<0 || w<0) continue;
            float z=u*a.z+v*b.z+w*c.z;
            if (z >= depths[y][x]) continue;
            depths[y][x]=z;
            // Orthographic projection keeps w=1 for every vertex.
            float red = flat ? a.r : u*a.r + v*b.r + w*c.r;
            float green = flat ? a.g : u*a.g + v*b.g + w*c.g;
            float blue = flat ? a.b : u*a.b + v*b.b + w*c.b;
            memcpy(pixels[y][x], (uint8_t[]){roundf(red*255),roundf(green*255),roundf(blue*255),255},4);
        }
    }
}

static BOOL render(Batch *batch, BOOL cpu) {
    for (int i=0;i<VERTICES;i++) {
        Vertex v=batch->v[i];
        if (!(fabsf(v.x)<=1 && fabsf(v.y)<=1 && fabsf(v.z)<=1 &&
              v.r>=0 && v.g>=0 && v.b>=0 && v.r<=1 && v.g<=1 && v.b<=1)) return NO;
    }
    if (!cpu) return metalFrame(batch);
    referenceFrame(*batch);
    return YES;
}

// Verify that drawing only the projected region over the demo's clear
// color would reproduce the entire reference image, including edge pixels.
static int checkBounds(void) {
    unsigned seed = 42;
    for (int n = 0; n < 96; ++n) {
        Batch test = {0};
        float centerX = (int)(n % 3) - 1, centerY = (int)(n / 3 % 3) - 1;
        for (int i = 0; i < VERTICES; i++) {
            float x = centerX + (int)(rand_r(&seed) % 101) * .01f - .5f;
            float y = centerY + (int)(rand_r(&seed) % 101) * .01f - .5f;
            test.v[i] = (Vertex){fmaxf(-1, fminf(x, 1)), fmaxf(-1, fminf(y, 1)), 0, 1, 0, 0};
        }
        PixelRect r = boundsForBatch(&test);
        if (r.x < 0 || r.y < 0 || r.width <= 0 || r.height <= 0 ||
            r.x + r.width > WIDTH || r.y + r.height > HEIGHT ||
            r.width * r.height >= WIDTH * HEIGHT) return 1;
        referenceFrame(test);
        PixelRect bands[MAX_BANDS];
        int count = trimBands(r, pixels, bands);
        int band = 0;
        for (int y = 0; y < HEIGHT; y++) for (int x = 0; x < WIDTH; x++) {
            while (band < count && y >= bands[band].y + bands[band].height) ++band;
            if (band < count && y >= bands[band].y && x >= bands[band].x &&
                x < bands[band].x + bands[band].width) continue;
            if (memcmp(pixels[y][x], (uint8_t[]){9,14,31,255}, 4)) return 1;
        }
    }
    puts("PASS: trimmed projected bands cover all non-background pixels in 96 scenes");
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1], "--check-bounds")) return checkBounds();
        BOOL cpu = argc>1 && !strcmp(argv[1],"--reference");
        if (!cpu && !setupMetal()) return 1;
        Batch batch = {0};
        for (int i=0; i<3; i++) {
            float x = i==0 ? -.8f : i==1 ? .8f : 0, y=i==2 ? .8f : -.8f;
            batch.v[i]=(Vertex){x,y,-.5,1,0,0};
            batch.v[i+3]=(Vertex){x,y,.5,0,1,0};
        }
        if (!render(&batch,cpu) || memcmp(pixels[180][240],(uint8_t[]){255,0,0,255},4) ||
            memcmp(pixels[359][0],(uint8_t[]){9,14,31,255},4)) return 1;
        // An upside-down or flat-shaded triangle can pass the depth test.
        // Check two off-center samples against their expected barycentric RGB.
        batch.v[1].r = batch.v[2].r = 0;
        batch.v[1].g = batch.v[2].b = 1;
        if (!render(&batch,cpu)) return 1;
        for (int y=108; y<=252; y+=144) {
            float blue = (y + .5f - 36) / 288;
            float green = (1 - blue) / 2 + .5f / 384;
            float rgb[] = {1 - green - blue, green, blue};
            for (int c=0; c<3; ++c)
                if (fabsf(pixels[y][240][c] - 255 * rgb[c]) > 1) return 1;
        }
        printf("PASS: %s depth, gradient orientation and RGBA readback\n",cpu ? "CPU reference" : "Metal");
        if (argc<2 || strcmp(argv[argc-1],"--serve")) return 0;
        signal(SIGPIPE,SIG_IGN);
        BOOL compareRuns = argc >= 4 && !strcmp(argv[argc-3], "--compare-runs");
        BOOL compare = compareRuns || (argc >= 4 && !strcmp(argv[argc-3], "--compare"));
        BOOL benchmark = argc >= 4 && !strcmp(argv[argc-3], "--benchmark");
        BOOL windowed = argc >= 3 && !strcmp(argv[argc-2], "--host-display");
        BOOL display = windowed || (argc >= 3 && !strcmp(argv[argc-2], "--offscreen"));
        const char *capture = display ? getenv("PT_DISPLAY_CAPTURE") : NULL;
        if (display && !prepareDisplay(windowed)) {
            fputs("Cannot initialize host display. Try --offscreen without a screen.\n", stderr);
            return windowed ? 77 : 1;
        }
        int runs = benchmark ? 2 : compare ? 4 : 1;
        alarm(compare || benchmark ? 540 : 300);
        int server=socket(AF_INET,SOCK_STREAM,0);
        struct sockaddr_in address={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
        socklen_t len=sizeof(address);
        if (bind(server,(void *)&address,len) || listen(server,1) ||
            getsockname(server,(void *)&address,&len)) return 1;
        printf("PORT %d\n",ntohs(address.sin_port));
        fflush(stdout);
        for (int run=0; run < runs; ++run) {
            if (!displayReady(server)) return 1;
            int fd=accept(server,NULL,NULL);
            if (fd<0) return 1;
            BOOL literals = !compareRuns || run == 1 || run == 2;
            BOOL packed = argc >= 3 && !strcmp(argv[argc-2], "--packed");
            static uint8_t payload[sizeof(uint32_t) + FRAME_BYTES];
            unsigned long long sent = 0;
            uint64_t renderTicks=0, returnTicks=0;
            unsigned frames=0;
            while (displayReady(fd)) {
                if (!transfer(fd, &batch, sizeof(batch), 0)) break;
                OverlayOrigin origin = {0};
                if (overlayFD >= 0 && !transfer(fd, &origin, sizeof(origin), 0)) return 1;
                @autoreleasepool {
                    uint64_t start = mach_absolute_time();
                    if (!render(&batch,cpu)) return 1;
                    uint64_t rendered = mach_absolute_time();
                    renderTicks += rendered - start;
                    if (display) {
                        if (!presentFrame(origin)) return 1;
                        if (capture) {
                            if (frames >= 3) return 1;
                            FILE *file = fopen(capture, frames ? "ab" : "wb");
                            if (!file) return 1;
                            size_t written = fwrite(surface, 1, sizeof(surface), file);
                            if (fclose(file) || written != sizeof(surface)) return 1;
                        }
                        uint32_t ack = PT_ACK | (frames + 1);
                        if (!transfer(fd, &ack, sizeof(ack), 1)) return 1;
                        sent += sizeof(ack);
                    } else if (packed) {
                        uint32_t size = packFrame(payload + sizeof(uint32_t), (const uint8_t *)pixels, literals);
                        memcpy(payload, &size, sizeof(size));
                        if (!transfer(fd, payload, sizeof(size) + size, 1)) return 1;
                        sent += size + sizeof(size);
                    } else {
                        if (!transfer(fd,pixels,sizeof(pixels),1)) return 1;
                        sent += sizeof(pixels);
                    }
                    returnTicks += mach_absolute_time() - rendered;
                    frames++;
                }
            }
            close(fd);
            if (preview && !preview.visible && !preview.miniaturized) return 1;
            printf(display ? "Host mean ms render %.3f image and acknowledge %.3f\n" :
                   "Host mean ms render %.3f encode and send %.3f\n",
                   meanMillis(renderTicks, frames), meanMillis(returnTicks, frames));
            printf("Rendered %u guest batches, %llu response bytes\n", frames, sent);
            fflush(stdout);
            if (!frames) return 1;
        }
        if (canvas) CGContextRelease(canvas);
        close(server);
        return 0;
    }
}
