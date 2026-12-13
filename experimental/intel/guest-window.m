// Optional visible OpenGL smoke test for a 10.6 GUI session.
#define GL_SILENCE_DEPRECATION
#import <Cocoa/Cocoa.h>
#import <OpenGL/gl.h>

#ifdef PT_GL_HOST
#include "gl-client.h"
#endif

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

int main(void) {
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
    glViewport(0, 0, 480, 360);
    glEnable(GL_DEPTH_TEST);
    glClearColor(.035, .055, .12, 1);
    glMatrixMode(GL_PROJECTION);
    glOrtho(-3, 3, -2.25, 2.25, -5, 5);
    glMatrixMode(GL_MODELVIEW);
    NSDate *start = [NSDate date];
    unsigned frames = 0;
    do {
        NSAutoreleasePool *frame = [[NSAutoreleasePool alloc] init];
        NSEvent *event = [NSApp nextEventMatchingMask:NSAnyEventMask
            untilDate:[NSDate dateWithTimeIntervalSinceNow:0.025]
            inMode:NSDefaultRunLoopMode dequeue:YES];
        if (event) [NSApp sendEvent:event];
        [context makeCurrentContext];
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glLoadIdentity();
        glRotatef(25, 1, 0, 0);
        glRotatef(30 - 45 * [start timeIntervalSinceNow], 0, 1, 0);
        cube();
        [context flushBuffer];
        if (glGetError()) { puts("Window draw failed"); return 1; }
        ++frames;
        [frame drain];
    } while ([start timeIntervalSinceNow] > -20);
#ifdef PT_GL_HOST
    close(host);
    printf("Received %u frames from the host\n", frames);
#else
    printf("Presented %u frames using %s\n", frames, renderer);
#endif
    [window orderOut:nil];
    [view release];
    [window release];
    [pool drain];
    return 0;
}
