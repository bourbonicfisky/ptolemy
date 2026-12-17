// SPDX-License-Identifier: GPL-2.0-or-later
#import <AppKit/AppKit.h>
#include <stdatomic.h>
#include "xnu-window.h"
#include "xnu-pointer.h"

#include "../../../src/input_keymap.inc"

// PtHid handles report coalescing and the per-device queue. This lock only
// protects the lifetime of the board across a close or a CPU stop.
static pthread_mutex_t inputLock=PTHREAD_MUTEX_INITIALIZER;
static PtHid *inputs;

void pt_xnu_input(PtHid *hid)
{
    pthread_mutex_lock(&inputLock);
    inputs=hid;
    pthread_mutex_unlock(&inputLock);
}

static void release_input(void)
{
    pthread_mutex_lock(&inputLock);
    if (inputs) for (int i=0;i<3;i++) pt_hid_release(inputs+i);
    pthread_mutex_unlock(&inputLock);
}

@interface GuestView : NSImageView
@end

@implementation GuestView {
    uint8_t buttons;
    double wheelX,wheelY;
}
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { return YES; }
- (void)releaseGuestInput
{
    buttons=0;
    wheelX=wheelY=0;
    release_input();
}
- (void)sendKey:(NSEvent *)event pressed:(BOOL)pressed
{
    if (event.keyCode>=256 || !mac_to_usb[event.keyCode]) return;
    pthread_mutex_lock(&inputLock);
    if (inputs) pt_hid_key(inputs,mac_to_usb[event.keyCode],pressed);
    pthread_mutex_unlock(&inputLock);
}
- (void)keyDown:(NSEvent *)event { if (!event.isARepeat) [self sendKey:event pressed:YES]; }
- (void)keyUp:(NSEvent *)event { [self sendKey:event pressed:NO]; }
- (void)flagsChanged:(NSEvent *)event
{
    if (event.keyCode>=256) return;
    unsigned usage=mac_to_usb[event.keyCode];
    if (usage==57) {
        [self sendKey:event pressed:YES];
        [self sendKey:event pressed:NO];
    } else if (usage>=224 && usage<=231) {
        static const NSEventModifierFlags masks[]={
            NSEventModifierFlagControl,NSEventModifierFlagShift,
            NSEventModifierFlagOption,NSEventModifierFlagCommand};
        [self sendKey:event pressed:!!(event.modifierFlags & masks[usage&3])];
    }
}
- (void)point:(NSEvent *)event
{
    NSPoint p=[self convertPoint:event.locationInWindow fromView:nil];
    NSRect bounds=self.bounds;
    NSSize imageSize=self.image.size;
    if (!imageSize.width || !imageSize.height) return;
    double scale=fmin(bounds.size.width/imageSize.width,bounds.size.height/imageSize.height);
    if (scale<=0) return;
    double x=(p.x-NSMidX(bounds))/(scale*imageSize.width)+0.5;
    double y=(p.y-NSMidY(bounds))/(scale*imageSize.height)+0.5;
    if (!self.isFlipped) y=1-y;
    int32_t ax=xnu_tablet_axis(x), ay=xnu_tablet_axis(y);
    pthread_mutex_lock(&inputLock);
    if (inputs) pt_hid_pointer(inputs+PT_HID_TABLET,buttons,ax,ay,0);
    pthread_mutex_unlock(&inputLock);
}
- (void)mouseMoved:(NSEvent *)event { if (self.window.isKeyWindow) [self point:event]; }
- (void)mouseDragged:(NSEvent *)event { [self point:event]; }
- (void)rightMouseDragged:(NSEvent *)event { [self point:event]; }
- (void)otherMouseDragged:(NSEvent *)event { [self point:event]; }
- (void)mouseDown:(NSEvent *)event { buttons|=1; [self point:event]; }
- (void)mouseUp:(NSEvent *)event { buttons&=~1; [self point:event]; }
- (void)rightMouseDown:(NSEvent *)event { buttons|=2; [self point:event]; }
- (void)rightMouseUp:(NSEvent *)event { buttons&=~2; [self point:event]; }
- (void)otherMouseDown:(NSEvent *)event { buttons|=4; [self point:event]; }
- (void)otherMouseUp:(NSEvent *)event { buttons&=~4; [self point:event]; }
- (void)scrollWheel:(NSEvent *)event
{
    double factor=event.hasPreciseScrollingDeltas ? 0.1 : 1;
    wheelX+=factor*event.scrollingDeltaX;
    wheelY+=factor*event.scrollingDeltaY;
    int x=trunc(wheelX), y=trunc(wheelY);
    wheelX-=x; wheelY-=y;
    pthread_mutex_lock(&inputLock);
    if (inputs && (x||y)) pt_hid_scroll(inputs+PT_HID_MOUSE,y,x);
    pthread_mutex_unlock(&inputLock);
}
@end

// All device access and framebuffer copies happen on the CPU thread.
// AppKit owns an immutable snapshot and never reads live guest RAM.
static atomic_bool closing, queued;
static bool hasPixels;
static NSWindow *screen;
static GuestView *view;

bool pt_xnu_present(const uint8_t *pixels, uint64_t steps, unsigned width, unsigned height)
{
    if (atomic_load(&closing)) return false;
    if (!width || !height) return true;
    if (atomic_exchange(&queued,true) && steps != UINT64_MAX) return true;
    @autoreleasepool {
        static NSData *last;
        static uint64_t lastTitle;
        const size_t bytes = width * height * 4;
        static unsigned lastWidth,lastHeight;
        bool resized=lastWidth!=width || lastHeight!=height;
        bool changed = resized || !last || memcmp(last.bytes,pixels,bytes);
        lastWidth=width;
        lastHeight=height;
        bool title = steps!=UINT64_MAX && (resized || !last || steps-lastTitle >= (1u<<24));
        if (!changed && !title && steps!=UINT64_MAX) {
            atomic_store(&queued,false);
            return true;
        }
        if (title) lastTitle=steps;
        if (changed) last = [NSData dataWithBytes:pixels length:bytes];
        NSData *frame = last;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!atomic_load(&closing)) {
                if (title)
                    screen.title = [NSString stringWithFormat:@"Ptolemy • Snow Leopard • %u×%u • %.0f M steps",
                                    (unsigned)width,(unsigned)height,
                                    steps/1000000.0];
                if (changed) {
                    if (!hasPixels) {
                        const uint8_t *rgbx=frame.bytes;
                        for (size_t i=0; i<frame.length; i+=4) {
                            if (rgbx[i] || rgbx[i+1] || rgbx[i+2]) { hasPixels=true; break; }
                        }
                    }
                    CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
                    CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)frame);
                    CGImageRef image = CGImageCreate(width,height,8,32,4*width,
                        rgb,kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst,provider,
                        NULL,false,kCGRenderingIntentDefault);
                    view.image = [[NSImage alloc] initWithCGImage:image
                        size:NSMakeSize(width,height)];
                    CGImageRelease(image);
                    CGDataProviderRelease(provider);
                    CGColorSpaceRelease(rgb);
                }
            }
            atomic_store(&queued,false);
        });
    }
    return true;
}

@interface ConsoleDelegate : NSObject <NSWindowDelegate>
@end
@implementation ConsoleDelegate
- (BOOL)windowShouldClose:(NSWindow *)sender
{
    if (!getenv("PT_XNU_OVERLAY") || atomic_load(&closing)) return YES;
    NSAlert *warning=[NSAlert new];
    warning.messageText=@"Power off Snow Leopard?";
    warning.informativeText=@"Powering off now can lose unsaved work. To shut down normally, choose Shut Down from the guest Apple menu.";
    [warning addButtonWithTitle:@"Cancel"];
    [warning addButtonWithTitle:@"Power Off"];
    return [warning runModal]==NSAlertSecondButtonReturn;
}
- (void)windowDidResignKey:(NSNotification *)notification
{
    [view releaseGuestInput];
}
- (void)windowWillClose:(NSNotification *)notification
{
    atomic_store(&closing,true);
    [NSApp stop:nil];
    // A programmatic close from a dispatch block may leave run waiting for an event.
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
        location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0
        context:nil subtype:0 data1:0 data2:0] atStart:YES];
}
@end

int main(int argc, char **argv)
{
    if (argc != 5 || (strcmp(argv[1],"--disk") && strcmp(argv[1],"--check-root") && strcmp(argv[1],"--check-desktop"))) {
        fprintf(stderr,"Usage: %s --disk|--check-root|--check-desktop disk.qcow2 mach_kernel Extensions.mkext\n",argv[0]);
        return 1;
    }
    bool check=strcmp(argv[1],"--disk")!=0;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:check ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular];
#ifdef PT_XNU_PRIMARY
        if (!xnu_select_panel(getenv("PT_XNU_PANEL"))) return 1;
#endif
        NSRect rect = NSMakeRect(0,0,XNU_FB_WIDTH,XNU_FB_HEIGHT);
        screen = [[NSWindow alloc] initWithContentRect:rect
            styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                      NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
            backing:NSBackingStoreBuffered defer:NO];
        screen.title = @"Ptolemy • Snow Leopard";
        screen.backgroundColor = NSColor.blackColor;
        screen.releasedWhenClosed = NO;
        screen.contentAspectRatio = rect.size;
#ifdef PT_XNU_PRIMARY
        // Keep the title bar accessible even with a manual mode larger
        // than the host display. The guest keeps its native pixel grid.
        NSRect visible = screen.screen.visibleFrame;
        CGFloat title = NSHeight(screen.frame) - NSHeight(rect);
        CGFloat fit = fmin(NSWidth(visible)/NSWidth(rect),(NSHeight(visible)-title)/NSHeight(rect));
        if (fit>0 && fit<1) {
            rect.size = NSMakeSize(floor(NSWidth(rect)*fit),floor(NSHeight(rect)*fit));
            [screen setContentSize:rect.size];
        }
#endif
        view = [[GuestView alloc] initWithFrame:rect];
        view.imageScaling = NSImageScaleProportionallyUpOrDown;
        screen.contentView = view;
        screen.acceptsMouseMovedEvents=YES;
        [screen makeFirstResponder:view];
        __attribute__((objc_precise_lifetime)) ConsoleDelegate *delegate = [ConsoleDelegate new];
        screen.delegate = delegate;
        [screen center];
        if (!check) {
            [screen makeKeyAndOrderFront:nil];
            [app activateIgnoringOtherApps:YES];
        }
        dispatch_group_t worker = dispatch_group_create();
        __block int status = 0;
        dispatch_group_async(worker,dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
            status = pt_xnu_run(argc,argv);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (check) {
                    if (!hasPixels || !view.image || view.image.size.width!=XNU_FB_WIDTH ||
                        view.image.size.height!=XNU_FB_HEIGHT) status=6;
                    if (!status) puts("PASS guest pixels in the AppKit framebuffer view");
                    [screen close];
                    return;
                }
                if (!status || status==73) {
                    [screen close];
                    return;
                }
                if (!atomic_load(&closing)) screen.title =
                    [NSString stringWithFormat:@"Ptolemy • Stopped (status %d) • See Terminal",status];
            });
        });
        [app run];
        atomic_store(&closing,true);
        dispatch_group_wait(worker,DISPATCH_TIME_FOREVER);
        return status == 5 && !check ? 0 : status;
    }
}
