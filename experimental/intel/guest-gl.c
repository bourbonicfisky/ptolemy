// Run inside the 10.6 GUI session. Host Metal cannot answer these questions.
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <dlfcn.h>
#include <stdio.h>

static int check_gl(void) {
    CGLPixelFormatAttribute attributes[] = {kCGLPFAOffScreen, kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj context = NULL;
    GLint count = 0, accelerated = 0;
    static unsigned char image[64 * 64 * 4];
    CGLError e = CGLChoosePixelFormat(attributes, &format, &count);
    if (e || !format) {
        printf("No offscreen pixel format (%d)\n", e);
        return 1;
    }
    CGLDescribePixelFormat(format, 0, kCGLPFAAccelerated, &accelerated);
    e = CGLCreateContext(format, NULL, &context);
    CGLDestroyPixelFormat(format);
    if (!e) e = CGLSetCurrentContext(context);
    if (!e) e = CGLSetOffScreen(context, 64, 64, 64 * 4, image);
    if (e) {
        printf("Offscreen context failed (%d)\n", e);
        return 1;
    }
    printf("OpenGL %s / %s / accelerated=%d\n", glGetString(GL_VERSION),
           glGetString(GL_RENDERER), accelerated);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(1, 0, 0);
    glBegin(GL_TRIANGLES);
    glVertex2f(-1, -1);
    glVertex2f(1, -1);
    glVertex2f(0, 1);
    glEnd();
    unsigned char center[4], corner[4];
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, center);
    glReadPixels(1, 62, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, corner);
    GLenum error = glGetError();
    int ok = !error && center[0] == 255 && !center[1] && !center[2] &&
             !corner[0] && !corner[1] && corner[2] == 255;
    printf("%s triangle center=%u,%u,%u corner=%u,%u,%u error=%u\n",
           ok ? "PASS" : "FAIL", center[0], center[1], center[2],
           corner[0], corner[1], corner[2], error);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    return !ok;
}

int main(void) {
    // CoreGraphics was inside ApplicationServices on Snow Leopard.
    void *cg = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_LAZY);
    if (!cg) { puts(dlerror()); return 1; }
    unsigned (*display)(void) = dlsym(cg, "CGMainDisplayID");
    unsigned (*qe)(unsigned) = dlsym(cg, "CGDisplayUsesOpenGLAcceleration");
    if (!display || !qe || !display()) { puts("No Quartz display"); return 1; }
    printf("Quartz Extreme=%u\n", qe(display()));
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, 0};
    CGLPixelFormatObj format = NULL;
    GLint count = 0;
    CGLError e = CGLChoosePixelFormat(attributes, &format, &count);
    printf("Accelerated pixel formats=%d status=%d\n", count, e);
    if (format) CGLDestroyPixelFormat(format);
    fflush(stdout);
    return check_gl();
}
