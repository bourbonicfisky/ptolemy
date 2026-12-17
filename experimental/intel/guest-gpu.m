// SPDX-License-Identifier: GPL-2.0-or-later
// Strict 10.6 check. Run in a GUI session without GL interposition.
#define GL_SILENCE_DEPRECATION
#import <Cocoa/Cocoa.h>
#import <CoreImage/CoreImage.h>
#import <OpenGL/gl.h>
#import <OpenGL/glext.h>
#include <dlfcn.h>

#ifdef PT_NATIVE_PROBE
// Numeric milestones only. No strings or guest pointers cross the boundary.
static void milestone(unsigned step) {
    unsigned ax=0x50544750;
    __asm__ volatile("cpuid" : "+a"(ax), "+c"(step) : : "rbx","rdx","memory");
}
#else
#define milestone(step) ((void)0)
#endif

static int solid(unsigned red, unsigned green, unsigned blue) {
    unsigned char pixels[32*32*4];
    glReadPixels(0, 0, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        printf("FAIL OpenGL readback error 0x%x\n", error);
        return 0;
    }
    for (int i = 0; i < sizeof pixels; i += 4)
        if (pixels[i] != red || pixels[i+1] != green || pixels[i+2] != blue || pixels[i+3] != 255) {
            printf("FAIL pixel %d,%d RGBA %u %u %u %u\n", (i / 4) % 32, i / 128,
                   pixels[i], pixels[i+1], pixels[i+2], pixels[i+3]);
            return 0;
        }
    return 1;
}

static int draw(CGLContextObj ctx, CGLPixelFormatObj fmt) {
    GLuint fbo, color;
    glGenFramebuffersEXT(1, &fbo);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glGenRenderbuffersEXT(1, &color);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 32, 32);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
                                 GL_RENDERBUFFER_EXT, color);
    if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) != GL_FRAMEBUFFER_COMPLETE_EXT)
        return 0;
    glViewport(0, 0, 32, 32);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(1, 0, 0);
    glRectf(-1, -1, 1, 1);
    if (!solid(255, 0, 0)) return 0;
    milestone(4);
    puts("PASS accelerated OpenGL rectangle");
    // Core Image lived inside QuartzCore on 10.6. Resolve its classes there.
    void *qc = dlopen("/System/Library/Frameworks/QuartzCore.framework/QuartzCore", RTLD_NOW);
    NSString **working = qc ? dlsym(qc, "kCIContextWorkingColorSpace") : NULL;
    if (!working || !*working) return 0;
    // Use one RGB space from input through output. A display profile
    // conversion would change the code values being checked here.
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceGenericRGBLinear);
    if (!rgb) return 0;
    NSDictionary *options = [NSDictionary dictionaryWithObject:(id)rgb forKey:*working];
    CIContext *ci = [NSClassFromString(@"CIContext") contextWithCGLContext:ctx
                          pixelFormat:fmt colorSpace:rgb options:options];
    const CGFloat components[] = {1, 0, 0, 1};
    CGColorRef inputColor = CGColorCreate(rgb, components);
    CGColorSpaceRelease(rgb);
    if (!inputColor) return 0;
    CIColor *red = [NSClassFromString(@"CIColor") colorWithCGColor:inputColor];
    CGColorRelease(inputColor);
    CIImage *input = [NSClassFromString(@"CIImage") imageWithColor:red];
    CIFilter *invert = [NSClassFromString(@"CIFilter") filterWithName:@"CIColorInvert"];
    if (!ci || !input || !invert) return 0;
    [invert setValue:input forKey:@"inputImage"];
    CIImage *output = [invert valueForKey:@"outputImage"];
    if (!output) return 0;
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 32, 0, 32, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    [ci drawImage:output atPoint:CGPointZero fromRect:CGRectMake(0, 0, 32, 32)];
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    if (!solid(0, 255, 255)) return 0;
    milestone(5);
    puts("PASS Core Image CIColorInvert in accelerated CGL context");
    return 1;
}

int main(void) {
    milestone(1);
    setbuf(stdout, NULL);
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    void *cg = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_NOW);
    unsigned (*mainDisplay)(void) = cg ? dlsym(cg, "CGMainDisplayID") : NULL;
    unsigned (*usesGL)(unsigned) = cg ? dlsym(cg, "CGDisplayUsesOpenGLAcceleration") : NULL;
    unsigned (*mask)(unsigned) = cg ? dlsym(cg, "CGDisplayIDToOpenGLDisplayMask") : NULL;
    unsigned display = mainDisplay ? mainDisplay() : 0;
    if (!display || !usesGL || !mask || !mask(display)) {
        puts("FAIL main display unavailable");
        return 1;
    }
    unsigned qe = usesGL(display);
    milestone(qe ? 2 : 8);
    printf("Quartz Extreme=%u display=%u\n", qe, display);
    CGLPixelFormatAttribute attrs[] = {kCGLPFAAccelerated, kCGLPFANoRecovery,
        kCGLPFADisplayMask, (CGLPixelFormatAttribute)mask(display), 0};
    CGLPixelFormatObj fmt = NULL;
    CGLContextObj ctx = NULL;
    GLint count = 0, accelerated = 0, screen = 0;
    int ok = !CGLChoosePixelFormat(attrs, &fmt, &count) && count && fmt &&
        !CGLCreateContext(fmt, NULL, &ctx) && ctx && !CGLSetCurrentContext(ctx) &&
        !CGLGetVirtualScreen(ctx, &screen) &&
        !CGLDescribePixelFormat(fmt, screen, kCGLPFAAccelerated, &accelerated) && accelerated;
    if (ok) {
        milestone(3);
        printf("OpenGL renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
        ok = draw(ctx, fmt);
    } else puts("FAIL accelerated CGL unavailable");
    [pool drain];
    CGLSetCurrentContext(NULL);
    if (ctx) CGLDestroyContext(ctx);
    if (fmt) CGLDestroyPixelFormat(fmt);
    puts(qe && ok ? "PASS guest GPU" : "FAIL guest GPU");
    milestone(qe && ok ? 6 : 7);
    return !(qe && ok);
}
