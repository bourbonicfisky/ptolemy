// Host presentation for the isolated, fixed-size OpenGL demo. Main thread only.
#pragma once
#import <AppKit/AppKit.h>
#include <sys/file.h>

static uint8_t surface[HEIGHT][WIDTH][4];
static CGContextRef canvas;
static int overlayFD = -1;
static NSWindow *preview;
static NSImageView *view;

static BOOL prepareDisplay(BOOL windowed) {
    const char *fd = getenv("PT_OVERLAY_FD");
    if (fd) {
        overlayFD = atoi(fd);
        if (overlayFD < 3) return NO;
    }
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    canvas = CGBitmapContextCreate(surface, WIDTH, HEIGHT, 8, WIDTH * 4, space,
                                   kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(space);
    if (!canvas) return NO;
    if (!windowed) return YES;
    [NSApplication sharedApplication];
    if (![NSScreen mainScreen]) return NO;
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    [NSApp finishLaunching];
    NSRect bounds = NSMakeRect(0, 0, WIDTH, HEIGHT);
    preview = [[NSWindow alloc] initWithContentRect:bounds
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    preview.releasedWhenClosed = NO;
    preview.title = @"Ptolemy • Snow Leopard OpenGL";
    view = [[NSImageView alloc] initWithFrame:bounds];
    view.imageScaling = NSImageScaleProportionallyUpOrDown;
    preview.contentView = view;
    [preview center];
    [preview orderFrontRegardless];
    return YES;
}

static BOOL presentFrame(OverlayOrigin origin) {
    // GL row zero is the bottom. Core Graphics images store the top row first.
    for (int y = 0; y < HEIGHT; ++y)
        memcpy(surface[y], pixels[HEIGHT-1-y], sizeof(surface[y]));
    if (overlayFD >= 0) {
        if (flock(overlayFD, LOCK_EX)) return NO;
        BOOL written = pwrite(overlayFD, &origin, sizeof(origin), 0) == sizeof(origin) &&
                       pwrite(overlayFD, surface, sizeof(surface), sizeof(origin)) == sizeof(surface);
        if (flock(overlayFD, LOCK_UN) || !written) return NO;
    }
    CGImageRef image = CGBitmapContextCreateImage(canvas);
    if (!image) return NO;
    if (view) {
        view.image = [[NSImage alloc] initWithCGImage:image size:NSMakeSize(WIDTH, HEIGHT)];
        [view displayIfNeeded];
    }
    CGImageRelease(image);
    return YES;
}

// Pump AppKit while waiting for the guest, including gaps between trials.
// No preview event is forwarded to the guest.
#include <poll.h>
static BOOL displayReady(int fd) {
    if (!preview) return YES;
    struct pollfd socket = {.fd = fd, .events = POLLIN};
    while (preview.visible || preview.miniaturized) {
        @autoreleasepool {
            NSEvent *event;
            while ((event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate distantPast]
                                     inMode:NSDefaultRunLoopMode dequeue:YES]))
                [NSApp sendEvent:event];
            [NSApp updateWindows];
            if (!preview.visible && !preview.miniaturized) return NO;
            int ready = poll(&socket, 1, 16);
            if (ready > 0) return YES;
            if (ready < 0 && errno != EINTR) return NO;
        }
    }
    return NO;
}
