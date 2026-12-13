// Optional visible OpenGL smoke test for a 10.6 GUI session.
#define GL_SILENCE_DEPRECATION
#import <Cocoa/Cocoa.h>
#import <OpenGL/gl.h>
#include <dlfcn.h>

#ifdef PT_GL_HOST
#include "gl-client.h"
#endif

#ifdef PT_SHAPES
#include <math.h>
#include "guest-shapes.h"
#else
static void cube(void) {
    static const GLfloat points[8][3] = {
        {-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1},
        {-1,-1, 1}, {1,-1, 1}, {1,1, 1}, {-1,1, 1}
    };
    static const int faces[6][4] = {
        {0,1,2,3}, {4,5,6,7}, {0,1,5,4}, {2,3,7,6}, {0,4,7,3}, {1,2,6,5}
    };
    static const GLubyte colors[6][3] = {
        {70,90,230}, {53,156,247}, {156,85,238}, {64,233,221}, {246,95,108}, {255,172,66}
    };
    glBegin(GL_QUADS);
    for (int i = 0; i < 6; ++i) {
        glColor3ubv(colors[i]);
        for (int j = 0; j < 4; ++j) glVertex3fv(points[faces[i][j]]);
    }
    glEnd();
}

#endif

int main(void) {
#ifdef PT_SHAPES
    unsigned previous = 3;
    BOOL fixedScenes = getenv("PT_SCENES") || getenv("PT_CAPTURE");
    FILE *capture = getenv("PT_CAPTURE") ? fdopen(3, "wb") : NULL;
    if (getenv("PT_CAPTURE") && !capture) { perror("capture"); return 1; }
#endif
#ifdef PT_GL_HOST
    if (!openHost(PT_GL_HOST)) { perror("connect"); return 1; }
#endif
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSApp finishLaunching];
    NSRect rect = NSMakeRect(0, 0, 480, 360);
    NSWindow *window = [[NSWindow alloc] initWithContentRect:rect
        styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    NSOpenGLPixelFormatAttribute attrs[] = {NSOpenGLPFADoubleBuffer,
        NSOpenGLPFAColorSize, 24, NSOpenGLPFADepthSize, 16, 0};
    NSOpenGLView *view = [[NSOpenGLView alloc] initWithFrame:rect
        pixelFormat:[[[NSOpenGLPixelFormat alloc] initWithAttributes:attrs] autorelease]];
    if (!view || ![view openGLContext]) { puts("No window context"); return 1; }
    [window setContentView:view];
    [window center];
    [window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    NSOpenGLContext *context = [view openGLContext];
    [context makeCurrentContext];
    [context update];
    const GLubyte *renderer = glGetString(GL_RENDERER);
    if (!renderer) return 1;
#ifdef PT_GL_HOST
    [window setTitle:@"Ptolemy  |  Host-rendered OpenGL quads"];
#else
    [window setTitle:[NSString stringWithFormat:@"Ptolemy  |  OpenGL  |  %s", renderer]];
#endif
#ifdef PT_SHAPES
    [window setTitle:@"Ptolemy  |  Smooth triangles"];
#endif
    if (getenv("PT_HOST_DISPLAY") && !strcmp(getenv("PT_HOST_DISPLAY"), "1"))
        [window setTitle:@"Ptolemy  |  Rendering on host"];
    void (*setOrigin)(int32_t, int32_t) = NULL;
    if (getenv("PT_OVERLAY") && !strcmp(getenv("PT_OVERLAY"), "1")) {
        setOrigin = dlsym(RTLD_DEFAULT, "ptOverlayOrigin");
        if (!setOrigin) { fputs("Missing overlay bridge\n", stderr); return 1; }
    }
    glViewport(0, 0, 480, 360);
    glEnable(GL_DEPTH_TEST);
    glClearColor(.035, .055, .12, 1);
    glMatrixMode(GL_PROJECTION);
    glOrtho(-3, 3, -2.25, 2.25, -5, 5);
    glMatrixMode(GL_MODELVIEW);
    // Fixed-work comparison: identical angles and no deliberate event wait.
    const char *option = getenv("PT_BENCH");
    BOOL benchmark = option && !strcmp(option, "1");
    enum { samples = 240, perScene = samples / 3 };
    NSDate *start = [NSDate date];
    unsigned frames = 0;
    do {
        NSAutoreleasePool *frame = [[NSAutoreleasePool alloc] init];
        NSEvent *event = [NSApp nextEventMatchingMask:NSAnyEventMask
            untilDate:benchmark ? [NSDate distantPast] : [NSDate dateWithTimeIntervalSinceNow:0.025]
            inMode:NSDefaultRunLoopMode dequeue:YES];
        if (event) [NSApp sendEvent:event];
        if (setOrigin) {
            // Single 1x display. The demo view fills its window content.
            NSRect content = [window contentRectForFrameRect:[window frame]];
            setOrigin(NSMinX(content), NSMaxY([[NSScreen mainScreen] frame]) - NSMaxY(content));
        }
        [context makeCurrentContext];
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glLoadIdentity();
#ifdef PT_SHAPES
        double seconds = -[start timeIntervalSinceNow];
        unsigned scene = fixedScenes ? frames : benchmark ? frames / perScene :
                         seconds < 7 ? 0 : seconds < 14 ? 1 : 2;
        BOOL first = previous != scene;
        float angle = first ? 0 : (seconds - scene * 7) * 45;
        if (benchmark) angle = (frames % perScene) * (360.f / perScene);
        if (scene == 0) {
            glRotatef(20, 1, 0, 0);
            glRotatef(25 + angle, 0, 1, 0);
        } else {
            glRotatef(angle, 0, 0, 1);
        }
        shape(scene);
        if (first && capture) {
            static GLubyte pixels[360][480][4];
            glReadPixels(0, 0, 480, 360, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            if (fwrite(pixels, 1, sizeof(pixels), capture) != sizeof(pixels)) return 1;
        }
        previous = scene;
#else
        glRotatef(25, 1, 0, 0);
        float angle = benchmark ? frames * (360.f / samples) : -45 * [start timeIntervalSinceNow];
        glRotatef(30 + angle, 0, 1, 0);
        cube();
#endif
        [context flushBuffer];
        if (glGetError()) { puts("Window draw failed"); return 1; }
        ++frames;
        [frame drain];
#ifdef PT_SHAPES
        if (fixedScenes && frames == 3) break;
#endif
    } while (benchmark ? frames < samples : [start timeIntervalSinceNow] > -20);
    if (benchmark) {
        glFinish();
        fprintf(stderr, "Benchmark %u frames in %.6f seconds\n", frames, -[start timeIntervalSinceNow]);
    }
#ifdef PT_GL_HOST
    close(host);
    printf("Received %u frames from the host\n", frames);
#else
    printf("Presented %u frames using %s\n", frames, renderer);
#endif
#ifdef PT_SHAPES
    if (capture && fclose(capture)) return 1;
#endif
    [window orderOut:nil];
    [view release];
    [window release];
    [pool drain];
    return 0;
}
