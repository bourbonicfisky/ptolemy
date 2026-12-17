// SPDX-License-Identifier: GPL-2.0-or-later
#import <Cocoa/Cocoa.h>
#include "native-frame.h"

// The x86 store stream contains one escape count per pixel. Only the
// palette and presentation are host work.
static NSBitmapImageRep *colorize(const uint32_t *counts, Dimensions d)
{
    const uint8_t colors[][3] = {
        {5, 9, 28}, {12, 23, 65}, {29, 48, 122}, {46, 100, 179},
        {56, 177, 205}, {156, 237, 229}, {255, 239, 193}, {255, 165, 87},
        {234, 81, 72}, {152, 54, 108}, {69, 38, 112}, {20, 22, 61}
    };
    uint32_t palette[65];
    for (unsigned i = 0; i <= 64; ++i) {
        double t = fmod(3.7 * log(1.0 + i*i/9.0), 12);
        unsigned a = t, b = (a + 1) % 12;
        uint32_t pixel = 0xff000000;
        for (unsigned j = 0; j < 3; ++j)
            pixel |= (uint32_t)round(colors[a][j]*(1-(t-a)) + colors[b][j]*(t-a)) << (8*j);
        palette[i] = i == 64 ? 0xff160c09 : pixel;
    }
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
        pixelsWide:d.width pixelsHigh:d.height bitsPerSample:8 samplesPerPixel:4
        hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace
        bitmapFormat:0 bytesPerRow:4*d.width bitsPerPixel:32];
    uint32_t *out = (uint32_t *)rep.bitmapData;
    if (!out)
        return nil;
    for (unsigned i = 0; i < d.width*d.height; ++i) {
        if (counts[i] < 1 || counts[i] > 64)
            return nil;
        out[i] = palette[counts[i]];
    }
    return rep;
}

@interface Plot : NSView
@property(nonatomic, strong) NSImage *image;
@property(nonatomic) Viewport view;
@property(nonatomic) unsigned mode;
@property(nonatomic, copy) void (^changed)(void);
@end

@implementation Plot
- (BOOL)isFlipped { return YES; }
- (NSRect)plotRect {
    Dimensions d = dimensions[self.mode];
    NSRect r = self.bounds;
    double scale = MIN(NSWidth(r)/d.width, NSHeight(r)/d.height);
    return NSMakeRect((NSWidth(r)-d.width*scale)/2, (NSHeight(r)-d.height*scale)/2,
                      d.width*scale, d.height*scale);
}
- (void)drawRect:(NSRect)dirty {
    [[NSColor colorWithWhite:0.04 alpha:1] setFill];
    NSRectFill(dirty);
    [self.image drawInRect:self.plotRect fromRect:NSZeroRect operation:NSCompositingOperationCopy
                  fraction:1 respectFlipped:YES hints:@{NSImageHintInterpolation:@(NSImageInterpolationNone)}];
}
- (void)resetCursorRects { [self addCursorRect:self.plotRect cursor:NSCursor.openHandCursor]; }
- (double)span { return self.mode == LARGE ? 32.0/9.0 : 3.0; }
- (void)zoomAt:(NSPoint)p by:(double)factor {
    NSRect r = self.plotRect;
    if (!NSPointInRect(p, r))
        return;
    Viewport v = self.view;
    double zoom = fmin(1e10, fmax(0.25, v.zoom*factor));
    double delta = 1/v.zoom - 1/zoom;
    v.x += (p.x-NSMidX(r)) * delta * self.span / NSWidth(r);
    v.y += (p.y-NSMidY(r)) * delta * 2.0 / NSHeight(r);
    v.zoom = zoom;
    self.view = v;
    self.changed();
}
- (void)scrollWheel:(NSEvent *)e {
    double step = e.hasPreciseScrollingDeltas ? 0.007 : 0.16;
    [self zoomAt:[self convertPoint:e.locationInWindow fromView:nil] by:exp(step*e.scrollingDeltaY)];
}
- (void)magnifyWithEvent:(NSEvent *)e {
    [self zoomAt:[self convertPoint:e.locationInWindow fromView:nil] by:1+e.magnification];
}
- (void)mouseDown:(NSEvent *)e {
    if (e.clickCount == 2)
        [self zoomAt:[self convertPoint:e.locationInWindow fromView:nil] by:2];
    [NSCursor.closedHandCursor set];
}
- (void)mouseDragged:(NSEvent *)e {
    NSRect r = self.plotRect;
    Viewport v = self.view;
    v.x -= e.deltaX * self.span / (v.zoom * NSWidth(r));
    v.y -= e.deltaY * 2.0 / (v.zoom * NSHeight(r));
    self.view = v;
    self.changed();
}
- (void)mouseUp:(NSEvent *)e { [NSCursor.openHandCursor set]; }
@end

@interface NativeApp : NSObject <NSApplicationDelegate>
@end

@implementation NativeApp {
    NSWindow *_window;
    Plot *_plot;
    NSTextField *_status;
    NSSegmentedControl *_sizes;
    NSCondition *_queue;
    Viewport _next;
    unsigned _mode;
    BOOL _pending, _stop, _finished, _quick;
    NSTimer *_settle;
    NSString *_preview;
    int _testStep;
}

- (void)enqueue:(BOOL)quick {
    [_queue lock];
    _quick = quick;
    _next = _plot.view;
    _mode = _plot.mode;
    _pending = YES;
    [_queue signal];
    [_queue unlock];
}
- (void)schedule {
    [_settle invalidate];
    _settle = nil;
    [self enqueue:NO];
}
- (void)interaction {
    if (_plot.mode == SMALL) {
        [self schedule];
        return;
    }
    [_settle invalidate];
    [self enqueue:YES];
    _settle = [NSTimer scheduledTimerWithTimeInterval:0.085 repeats:NO block:^(__unused NSTimer *timer) {
        [self schedule];
    }];
}
- (void)reset:(id)sender {
    _plot.view = HOME_VIEW;
    [self schedule];
}
- (void)resolution:(NSSegmentedControl *)control {
    _plot.mode = (unsigned)control.selectedSegment + SMALL;
    [_window invalidateCursorRectsForView:_plot];
    [self schedule];
}

- (void)failed {
    if (_preview)
        exit(1);
    NSAlert *alert = [NSAlert new];
    alert.messageText = @"The native x86 test stopped";
    alert.informativeText = @"Ptolemy could not start the hypervisor or verify the translated frame. No virtual machine disk was opened.";
    [alert runModal];
    [NSApp terminate:nil];
}

// The worker keeps the HVF vCPU on its creating thread. A drag supersedes
// pending renders, so the UI never queues every intermediate position.
- (void)renderLoop {
    @autoreleasepool {
        NativeFrame *engine = frame_open();
        FrameResult check;
        BOOL good = frame_render(engine, REFERENCE, HOME_VIEW, &check) && check.hash == 0x0d8cfcb1;
        while (good) @autoreleasepool {
            [_queue lock];
            while (!_stop && !_pending)
                [_queue wait];
            BOOL stop = _stop, quick = _quick;
            Viewport v = _next;
            unsigned mode = _mode;
            _pending = NO;
            [_queue unlock];
            if (stop)
                break;
            FrameResult r;
            good = quick ? frame_preview(engine, mode, v, &r) : frame_render(engine, mode, v, &r);
            NSBitmapImageRep *rep = good ? colorize(r.pixels, dimensions[quick ? SMALL : mode]) : nil;
            if (!rep) {
                good = NO;
                break;
            }
            double ms = r.ms;
            uint32_t hash = r.hash;
            dispatch_async(dispatch_get_main_queue(), ^{
                if (self->_plot.mode != mode || (!quick && self->_settle))
                    return;
                NSImage *image = [[NSImage alloc] initWithSize:rep.size];
                [image addRepresentation:rep];
                self->_plot.image = image;
                self->_plot.needsDisplay = YES;
                self->_status.stringValue = quick ?
                    [NSString stringWithFormat:@"Preview    %.2f×", v.zoom] :
                    [NSString stringWithFormat:@"%.2f ms    %.2f×", ms, v.zoom];
                if (self->_preview && !quick)
                    [self checkUI:hash];
            });
        }
        frame_close(engine);
        [_queue lock];
        _finished = YES;
        [_queue signal];
        [_queue unlock];
        if (!good)
            dispatch_async(dispatch_get_main_queue(), ^{ [self failed]; });
    }
}

- (void)checkUI:(uint32_t)hash {
    switch (_testStep++) {
    case 0: {
        if (hash != 0x54e7e468)
            exit(1);
        NSView *content = _window.contentView;
        NSBitmapImageRep *rep = [content bitmapImageRepForCachingDisplayInRect:content.bounds];
        [content cacheDisplayInRect:content.bounds toBitmapImageRep:rep];
        if (![[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}]
            writeToFile:_preview atomically:YES])
            exit(1);
        [_plot zoomAt:NSMakePoint(NSMidX(_plot.bounds), NSMidY(_plot.bounds)) by:2];
        break;
    }
    case 1:
        if (_plot.view.zoom != 2 || hash == 0x54e7e468)
            exit(1);
        [self reset:nil];
        break;
    case 2:
        if (hash != 0x54e7e468)
            exit(1);
        _sizes.selectedSegment = 2;
        [self resolution:_sizes];
        break;
    default:
        if (hash != 0x675cc3e9)
            exit(1);
        puts("PASS native window, zoom, reset, resolution and frame checksums");
        [NSApp terminate:nil];
    }
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
    NSArray *args = NSProcessInfo.processInfo.arguments;
    if (args.count == 3 && [args[1] isEqual:@"--ui-test"])
        _preview = args[2];
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,1024,700)
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                  NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    _window.title = @"Ptolemy Native  •  x86-64 / SSE2";
    _window.contentMinSize = NSMakeSize(850,440);
    _window.releasedWhenClosed = NO;
    _window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    NSView *content = _window.contentView;
    _plot = [[Plot alloc] initWithFrame:NSMakeRect(0,60,1024,640)];
    _plot.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _plot.mode = MEDIUM;
    _plot.view = HOME_VIEW;
    __weak NativeApp *owner = self;
    _plot.changed = ^{ [owner interaction]; };
    [content addSubview:_plot];

    _sizes = [NSSegmentedControl segmentedControlWithLabels:@[@"256 × 160", @"1024 × 640", @"1920 × 1080"]
        trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(resolution:)];
    _sizes.frame = NSMakeRect(16,15,310,29);
    _sizes.selectedSegment = 1;
    [content addSubview:_sizes];
    NSButton *reset = [NSButton buttonWithTitle:@"Reset" target:self action:@selector(reset:)];
    reset.frame = NSMakeRect(332,14,80,30);
    reset.keyEquivalent = @"r";
    reset.keyEquivalentModifierMask = 0;
    [content addSubview:reset];
    NSTextField *hint = [NSTextField labelWithString:@"Drag to pan   ·   Scroll or pinch to zoom"];
    hint.textColor = NSColor.secondaryLabelColor;
    hint.frame = NSMakeRect(432,20,300,20);
    hint.autoresizingMask = NSViewWidthSizable;
    hint.lineBreakMode = NSLineBreakByTruncatingTail;
    [content addSubview:hint];
    _status = [NSTextField labelWithString:@"Starting…"];
    _status.frame = NSMakeRect(746,20,258,20);
    _status.autoresizingMask = NSViewMinXMargin;
    _status.font = [NSFont monospacedDigitSystemFontOfSize:13 weight:NSFontWeightMedium];
    _status.alignment = NSTextAlignmentRight;
    _status.toolTip = @"Last translated frame time, excluding color and display, and current magnification";
    [content addSubview:_status];
    _queue = [NSCondition new];
    [self schedule];
    [NSThread detachNewThreadSelector:@selector(renderLoop) toTarget:self withObject:nil];
    [_window center];
    if (!_preview) {
        [_window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    }
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender { return YES; }
- (void)applicationWillTerminate:(NSNotification *)note {
    [_settle invalidate];
    [_queue lock];
    _stop = YES;
    [_queue signal];
    while (!_finished)
        [_queue wait];
    [_queue unlock];
}
@end

int main(int argc, const char **argv)
{
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1], "--benchmark"))
            return frame_benchmark();
        if (argc == 2 && !strcmp(argv[1], "--test"))
            return frame_test();
        NSApplication *app = NSApplication.sharedApplication;
        [app setActivationPolicy:argc == 3 ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular];
        NativeApp *delegate = [NativeApp new];
        app.delegate = delegate;
        NSMenu *menu = [NSMenu new];
        NSMenuItem *item = [NSMenuItem new];
        [menu addItem:item];
        item.submenu = [NSMenu new];
        [item.submenu addItemWithTitle:@"Quit Ptolemy Native" action:@selector(terminate:) keyEquivalent:@"q"];
        app.mainMenu = menu;
        [app run];
        return 0;
    }
}
