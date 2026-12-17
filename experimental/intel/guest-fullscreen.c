// Exercise display capture, a full-screen GL surface and return to Finder on 10.6.
#define GL_SILENCE_DEPRECATION
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    CGDirectDisplayID display = CGMainDisplayID();
    CGLPixelFormatAttribute attrs[] = {
        kCGLPFAFullScreen, kCGLPFADoubleBuffer, kCGLPFAAccelerated,
        kCGLPFADisplayMask, (CGLPixelFormatAttribute)CGDisplayIDToOpenGLDisplayMask(display),
        kCGLPFAColorSize, 24, kCGLPFADepthSize, 24, 0
    };
    CGLPixelFormatObj fmt = NULL;
    CGLContextObj context = NULL;
    GLint count;
    CGLError error = CGLChoosePixelFormat(attrs, &fmt, &count);
    if (error || !fmt) { printf("No full-screen pixel format (%d)\n", error); return 1; }
    error = CGLCreateContext(fmt, NULL, &context);
    CGLDestroyPixelFormat(fmt);
    if (error || !context) return 2;
    if (CGDisplayCapture(display) != kCGErrorSuccess) return 3;
    error = CGLSetCurrentContext(context);
    if (!error) error = CGLSetFullScreen(context);
    int ok = 0;
    if (!error) {
        printf("Renderer %s\n", glGetString(GL_RENDERER));
        for (int i = 0; i < 30; ++i) {
            unsigned char pixel[4] = {0};
            glClearColor(0.85f, 0.20f, 0.10f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            if (pixel[0] > 200 && pixel[1] < 70 && pixel[2] < 40 && glGetError() == GL_NO_ERROR) ++ok;
            error = CGLFlushDrawable(context);
            if (error) break;
            usleep(100000);
        }
    }
    CGLClearDrawable(context);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    CGError release = CGDisplayRelease(display);
    printf("Full-screen readback %d/30 GL %d release %d\n", ok, error, release);
    return error || release || ok != 30;
}
