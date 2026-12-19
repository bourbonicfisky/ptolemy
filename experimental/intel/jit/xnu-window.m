// SPDX-License-Identifier: GPL-2.0-or-later
#import <AppKit/AppKit.h>
#include <stdatomic.h>
#include "xnu-window.h"
#ifdef PT_SNOW_MEDIA
#include "../../../include/block.h"
#endif
#include "xnu-pointer.h"
#include "../../../include/pointer_math.h"
#ifdef PT_XNU_PRIMARY
#include "audio.h"
#endif
#ifdef PT_SNOW_BRIDGE
#include "snow-pack.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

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

static BOOL guestPaused; // AppKit thread only
static atomic_bool guestCursorShown=true;
void pt_xnu_cursor(bool shown) { atomic_store_explicit(&guestCursorShown,shown,memory_order_relaxed); }
static NSString *const autoCaptureKey=@"SnowAutoCaptureMouse";
@interface GuestView : NSImageView
@property(nonatomic) int scaleMode;
@property(nonatomic,readonly) BOOL captured;
@property(nonatomic,weak) NSMenuItem *captureItem;
- (void)releaseGuestInput;
- (void)toggleCapture:(NSMenuItem *)sender;
- (void)toggleAutoCapture:(NSMenuItem *)sender;
- (void)autoCaptureTick;
@end

@implementation GuestView {
    uint8_t buttons;
    double wheelX,wheelY,dx,dy;
    CGPoint cursorOrigin;
    BOOL previousCoalescing, autoCaptured;
    XnuAutoCapture autoState;
#ifdef PT_SNOW_BRIDGE
    BOOL sharingBusy;
#endif
}
#ifdef PT_SNOW_BRIDGE
#include "snow-sharing.inc"
#endif
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { return YES; }
- (void)toggleCapture:(NSMenuItem *)sender
{
    if (_captured) {
        xnu_auto_released(&autoState);
        [self releaseGuestInput];
        return;
    }
    if (NSApp.currentEvent.type==NSEventTypeKeyDown && NSApp.currentEvent.isARepeat) return;
    if ([self beginCapture:YES]) autoCaptured=NO;
}
- (BOOL)captureAllowed
{
    return !guestPaused && NSApp.active && self.window.keyWindow && !self.window.attachedSheet &&
        !NSApp.modalWindow && self.image;
}
- (void)toggleAutoCapture:(NSMenuItem *)sender
{
    BOOL on=![NSUserDefaults.standardUserDefaults boolForKey:autoCaptureKey];
    [NSUserDefaults.standardUserDefaults setBool:on forKey:autoCaptureKey];
    sender.state=on ? NSControlStateValueOn : NSControlStateValueOff;
    if (!on && _captured && autoCaptured) [self releaseGuestInput];
}
// Ten times a second on the AppKit thread: follow the guest cursor.
- (void)autoCaptureTick
{
    uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    xnu_auto_cursor(&autoState,atomic_load_explicit(&guestCursorShown,memory_order_relaxed),now);
    BOOL eligible=[NSUserDefaults.standardUserDefaults boolForKey:autoCaptureKey] && [self captureAllowed] &&
        self.window.firstResponder==self &&
        NSPointInRect([self convertPoint:self.window.mouseLocationOutsideOfEventStream fromView:nil],[self imageRect]);
    switch (xnu_auto_decide(&autoState,_captured,autoCaptured,eligible,now)) {
    case XNU_AUTO_CAPTURE: if ([self beginCapture:NO]) autoCaptured=YES; break;
    case XNU_AUTO_RELEASE: [self releaseGuestInput]; break;
    default: break;
    }
}
- (BOOL)beginCapture:(BOOL)announce
{
    if (![self captureAllowed] || ![self.window makeFirstResponder:self]) return NO;
    CGEventRef sample=CGEventCreate(NULL);
    if (!sample) return NO;
    cursorOrigin=CGEventGetLocation(sample);
    CFRelease(sample);
    NSPoint center=[self.window convertPointToScreen:[self convertPoint:
        NSMakePoint(NSMidX(self.bounds),NSMidY(self.bounds)) toView:nil]];
    center.y=NSMaxY(NSScreen.screens.firstObject.frame)-center.y;
    if (CGWarpMouseCursorPosition(center)!=kCGErrorSuccess) { if (announce) NSBeep(); return NO; }
    if (CGAssociateMouseAndMouseCursorPosition(false)!=kCGErrorSuccess) {
        CGWarpMouseCursorPosition(cursorOrigin);
        if (announce) NSBeep();
        return NO;
    }
    [self releaseGuestInput];
    previousCoalescing=NSEvent.mouseCoalescingEnabled;
    NSEvent.mouseCoalescingEnabled=NO;
    _captured=YES;
    [NSCursor hide];
    self.captureItem.title=@"Release Mouse (Control-Option)";
    return YES;
}
- (void)releaseGuestInput
{
    if (_captured) {
        CGAssociateMouseAndMouseCursorPosition(true);
        NSEvent.mouseCoalescingEnabled=previousCoalescing;
        CGWarpMouseCursorPosition(cursorOrigin);
        [NSCursor unhide];
        _captured=NO;
        autoCaptured=NO;
        self.captureItem.title=@"Capture Mouse";
    }
    dx=dy=0;
    buttons=0;
    wheelX=wheelY=0;
    release_input();
}
- (void)sendKey:(NSEvent *)event pressed:(BOOL)pressed
{
    if (guestPaused) return;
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
    NSEventModifierFlags release=NSEventModifierFlagOption|NSEventModifierFlagControl;
    if (_captured && (event.modifierFlags & release)==release) {
        xnu_auto_released(&autoState);
        [self releaseGuestInput];
        return;
    }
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
- (NSRect)imageRect
{
    NSRect b=self.bounds;
    NSSize size=self.image.size;
    XnuViewport v=xnu_viewport(self.scaleMode,NSWidth(b),NSHeight(b),size.width,size.height,
                               self.window.backingScaleFactor);
    return NSMakeRect(NSMidX(b)-v.width/2,NSMidY(b)-v.height/2,v.width,v.height);
}
- (void)drawRect:(NSRect)dirty
{
    if (self.scaleMode!=XNU_INTEGER) { [super drawRect:dirty]; return; }
    [NSColor.blackColor setFill];
    NSRectFill(dirty);
    NSRect rect=[self imageRect];
    if (NSIsEmptyRect(rect)) return;
    BOOL native=NSWidth(rect)*self.window.backingScaleFactor>=self.image.size.width;
    [self.image drawInRect:rect fromRect:NSZeroRect operation:NSCompositingOperationCopy
        fraction:1 respectFlipped:YES hints:@{NSImageHintInterpolation:
            @(native ? NSImageInterpolationNone : NSImageInterpolationHigh)}];
}
- (void)relativeX:(double)x y:(double)y
{
    dx+=x; dy+=y;
    int32_t mx=pt_pointer_whole(&dx),my=pt_pointer_whole(&dy);
    pthread_mutex_lock(&inputLock);
    if (inputs) pt_hid_pointer(inputs+PT_HID_MOUSE,buttons,mx,my,0);
    pthread_mutex_unlock(&inputLock);
}
- (void)point:(NSEvent *)event
{
    if (guestPaused) return;
    if (_captured) {
        BOOL motion=event.type==NSEventTypeMouseMoved || event.type==NSEventTypeLeftMouseDragged ||
                    event.type==NSEventTypeRightMouseDragged || event.type==NSEventTypeOtherMouseDragged;
        [self relativeX:motion ? event.deltaX : 0 y:motion ? event.deltaY : 0];
        return;
    }
    NSPoint p=[self convertPoint:event.locationInWindow fromView:nil];
    NSRect rect=[self imageRect];
    if (NSIsEmptyRect(rect)) return;
    double x=(p.x-NSMinX(rect))/NSWidth(rect);
    double y=(p.y-NSMinY(rect))/NSHeight(rect);
    if (!self.isFlipped) y=1-y;
    int32_t ax=xnu_tablet_axis(x), ay=xnu_tablet_axis(y);
    if (event.type==NSEventTypeMouseMoved) xnu_auto_moved(&autoState,clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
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
    if (guestPaused) return;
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

// A pending AppKit frame would be discarded by pt_xnu_present anyway.
// Keep checking for closure even if the main queue stops servicing frames.
bool pt_xnu_frame_pending(void)
{
    return atomic_load(&queued) && !atomic_load(&closing);
}

static NSString *sessionTitle(void)
{
    return getenv("PT_XNU_OVERLAY") ? @"Saved changes" : @"Temporary session";
}

bool pt_xnu_present(const uint8_t *pixels, uint64_t steps, unsigned width, unsigned height)
{
    if (atomic_load(&closing)) return false;
    if (!width || !height) return true;
    if (atomic_exchange(&queued,true) && steps != UINT64_MAX) return true;
    @autoreleasepool {
        static NSData *last;

        const size_t bytes = width * height * 4;
        static unsigned lastWidth,lastHeight;
        bool resized=lastWidth!=width || lastHeight!=height;
        bool changed = resized || !last || memcmp(last.bytes,pixels,bytes);
        lastWidth=width;
        lastHeight=height;
        bool title = resized || !last;
        if (!changed && !title && steps!=UINT64_MAX) {
            atomic_store(&queued,false);
            return true;
        }
        if (changed) last = [NSData dataWithBytes:pixels length:bytes];
        NSData *frame = last;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!atomic_load(&closing)) {
                if (title)
                    screen.title = [NSString stringWithFormat:@"Ptolemy • Snow Leopard • %u×%u • %@",
                                    width,height,sessionTitle()];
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

@interface ConsoleDelegate : NSObject <NSWindowDelegate, NSApplicationDelegate>
@end
@implementation ConsoleDelegate {
    NSMenu *soundMenu;
    NSInteger volume;
    BOOL muted;
}
#ifdef PT_XNU_PRIMARY
- (void)windowAction:(NSMenuItem *)sender
{
    [self performWindowCommand:sender.representedObject];
}
- (void)applySound
{
    pt_audio_set_gain(guestPaused || muted ? 0 : volume/100.0f);
    for (NSMenuItem *item in soundMenu.itemArray)
        item.state=item.tag==(muted ? 0 : volume) ? NSControlStateValueOn : NSControlStateValueOff;
}
- (void)sound:(NSMenuItem *)sender
{
    if (sender.tag) { volume=sender.tag; muted=NO; }
    else muted=!muted;
    [self applySound];
}
- (void)scaling:(NSMenuItem *)sender
{
    view.scaleMode=(int)sender.tag;
    view.imageScaling=sender.tag==XNU_STRETCH ? NSImageScaleAxesIndependently : NSImageScaleProportionallyUpOrDown;
    view.needsDisplay=YES;
    for (NSMenuItem *item in sender.menu.itemArray)
        if (item.action==@selector(scaling:)) item.state=item==sender ? NSControlStateValueOn : NSControlStateValueOff;
}
- (void)installWindowMenu
{
    NSMenu *bar=NSApp.mainMenu;
    if (!bar) {
        bar=[NSMenu new];
        NSMenuItem *app=[bar addItemWithTitle:@"Ptolemy" action:nil keyEquivalent:@""];
        app.submenu=[NSMenu new];
        [app.submenu addItemWithTitle:@"Quit Ptolemy Viewer" action:@selector(terminate:) keyEquivalent:@""];
        NSApp.mainMenu=bar;
    }
    NSMenu *menu=[[NSMenu alloc] initWithTitle:@"Machine"];
    [bar addItemWithTitle:@"Machine" action:nil keyEquivalent:@""].submenu=menu;
    NSMutableArray *commands=[NSMutableArray arrayWithObject:@[@"Pause",@"pause"]];
    [commands addObject:@[@"Restart…",@"reset"]];
#ifdef PT_SNOW_MEDIA
    [commands addObjectsFromArray:@[@[@"Insert Disk Image…",@"insert"],@[@"Eject Disk Image",@"eject-cd"]]];
#endif
#ifdef PT_SNOW_BRIDGE
    if (getenv("PT_SNOW_TOOLS")) [commands addObject:@[@"Shut Down…",@"shutdown"]];
#endif
    NSMenu *display=[[NSMenu alloc] initWithTitle:@"View"];
    [bar addItemWithTitle:@"View" action:nil keyEquivalent:@""].submenu=display;
    [commands addObjectsFromArray:@[@[@"Full Screen On or Off",@"fullscreen"],@[@"Move to Other Display",@"display"],
                             @[@"Take Screenshot…",@"screenshot"]]];
    for (NSArray *entry in commands) {
        if ([entry[1] isEqual:@"fullscreen"]) menu=display;
        NSMenuItem *item=[menu addItemWithTitle:entry[0] action:@selector(windowAction:) keyEquivalent:@""];
        item.target=self;
        item.representedObject=entry[1];
        if ([entry[1] isEqual:@"fullscreen"] || [entry[1] isEqual:@"screenshot"]) {
            item.keyEquivalent=[entry[1] isEqual:@"fullscreen"] ? @"f" : @"s";
            item.keyEquivalentModifierMask=NSEventModifierFlagControl|NSEventModifierFlagCommand;
        }
    }
    NSMenuItem *capture=[display addItemWithTitle:@"Capture Mouse" action:@selector(toggleCapture:) keyEquivalent:@"g"];
    capture.target=view;
    capture.keyEquivalentModifierMask=NSEventModifierFlagControl|NSEventModifierFlagCommand;
    view.captureItem=capture;
    [NSUserDefaults.standardUserDefaults registerDefaults:@{autoCaptureKey:@YES}];
    NSMenuItem *automatic=[display addItemWithTitle:@"Capture Mouse Automatically" action:@selector(toggleAutoCapture:)
                                      keyEquivalent:@""];
    automatic.target=view;
    automatic.toolTip=@"Capture the mouse while a game hides the Snow Leopard cursor, and release it when the cursor returns.";
    automatic.state=[NSUserDefaults.standardUserDefaults boolForKey:autoCaptureKey] ? NSControlStateValueOn : NSControlStateValueOff;
    [display addItem:NSMenuItem.separatorItem];
    int mode=0;
    for (NSString *name in @[@"Fit",@"Integer Scale",@"Stretch"]) {
        NSMenuItem *item=[display addItemWithTitle:name action:@selector(scaling:) keyEquivalent:@""];
        item.target=self;
        item.tag=mode++;
        if (item.tag==XNU_FIT) item.state=NSControlStateValueOn;
    }
    soundMenu=[[NSMenu alloc] initWithTitle:@"Sound"];
    [display addItemWithTitle:@"Sound" action:nil keyEquivalent:@""].submenu=soundMenu;
    for (NSNumber *number in @[@0,@100,@75,@50,@25]) {
        NSString *name=number.intValue ? [NSString stringWithFormat:@"Volume %@%%",number] : @"Mute";
        NSMenuItem *item=[soundMenu addItemWithTitle:name action:@selector(sound:) keyEquivalent:@""];
        item.target=self;
        item.tag=number.integerValue;
    }
    volume=100;
    [self applySound];
}
- (void)launcherCommand:(NSNotification *)notification
{
    NSString *command=notification.userInfo[@"command"];
    if (![command isKindOfClass:NSString.class]) return;
    dispatch_async(dispatch_get_main_queue(), ^{ [self performWindowCommand:command]; });
}
- (void)performWindowCommand:(NSString *)command
{
    if (atomic_load(&closing)) return;
    if ([command isEqualToString:@"pause"]) {
        if (screen.attachedSheet || NSApp.modalWindow) return;
#ifdef PT_SNOW_BRIDGE
        if ([view transferActive]) { NSBeep(); return; }
#endif
        [view releaseGuestInput];
        guestPaused=!guestPaused;
        pt_xnu_pause(guestPaused);
        [self applySound];
        screen.subtitle=guestPaused ? @"Paused" : @"";
        for (NSMenuItem *item in [NSApp.mainMenu itemWithTitle:@"Machine"].submenu.itemArray)
            if ([item.representedObject isEqual:@"pause"]) item.title=guestPaused ? @"Resume" : @"Pause";
        return;
    }
    if ([command isEqualToString:@"mute"]) {
        [self sound:nil];
        return;
    }
    if (![@[@"show",@"display",@"fullscreen",@"screenshot",@"files",@"export",@"shutdown",@"reset",@"insert",@"eject-cd",@"eject-disk"] containsObject:command]) return;
    if (screen.attachedSheet || NSApp.modalWindow) return;
    if (view.captured) [view releaseGuestInput];
    if ([screen isMiniaturized]) [screen deminiaturize:nil];
    [screen makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    if ([command isEqualToString:@"reset"]) {
        // The same as the reset button of a computer: the guest gets no
        // chance to save. A normal restart is the guest's own Apple menu.
        NSAlert *alert=[NSAlert new];
        alert.messageText=@"Restart Snow Leopard now?";
        alert.informativeText=@"This resets the machine without shutting down. Unsaved work in open applications "
            @"will be lost. To restart normally, choose Restart from the guest Apple menu.";
        [alert addButtonWithTitle:@"Cancel"];
        [alert addButtonWithTitle:@"Restart"];
        if ([alert runModal]!=NSAlertSecondButtonReturn || atomic_load(&closing)) return;
        if (guestPaused) [self performWindowCommand:@"pause"];
        pt_xnu_reset();
        return;
    }
#ifdef PT_SNOW_MEDIA
    if ([command isEqualToString:@"insert"]) {
        NSOpenPanel *panel=[NSOpenPanel openPanel];
        panel.prompt=@"Insert";
        panel.message=@"Choose a disk image (.iso, .cdr, .toast, .img or an uncompressed .dmg) for Snow Leopard. "
            @"It is inserted read-only.";
        if ([panel runModal]!=NSModalResponseOK || !panel.URL || atomic_load(&closing)) return;
        const char *path=panel.URL.fileSystemRepresentation;
        int kind=pt_block_media(path);
        int e=kind==PT_MEDIA_ATTACH ? EFTYPE : pt_xnu_media_insert(path,kind==PT_MEDIA_OPTICAL);
        if (e) {
            NSAlert *alert=[NSAlert new];
            alert.messageText=[NSString stringWithFormat:@"“%@” could not be inserted.",panel.URL.lastPathComponent];
            alert.informativeText=e==EFTYPE ? @"Only uncompressed images can be inserted while Snow Leopard is running. "
                @"Convert a compressed image with Disk Utility (Images → Convert → DVD/CD master) and insert the result." :
                [NSString stringWithUTF8String:strerror(e)];
            [alert runModal];
        }
        return;
    }
    if ([command hasPrefix:@"eject-"]) {
        int e=pt_xnu_media_eject(false);
        if (e==EPERM) {
            NSAlert *alert=[NSAlert new];
            alert.messageText=@"Snow Leopard is using this disk.";
            alert.informativeText=@"Eject the disk in Snow Leopard first (drag it to the Trash or press Command-E). "
                @"Removing it now is like pulling out a drive that is in use.";
            [alert addButtonWithTitle:@"Cancel"];
            [alert addButtonWithTitle:@"Remove Anyway"];
            if ([alert runModal]==NSAlertSecondButtonReturn && !atomic_load(&closing)) pt_xnu_media_eject(true);
        } else if (e) NSBeep();
        return;
    }
#endif
#ifdef PT_SNOW_BRIDGE
    if ([command isEqualToString:@"shutdown"] && getenv("PT_SNOW_TOOLS")) {
        NSAlert *alert=[NSAlert new];
        alert.messageText=@"Shut down Snow Leopard?";
        alert.informativeText=getenv("PT_XNU_OVERLAY") ? @"Snow Leopard may ask you to save open documents." :
            @"All changes in this temporary session will be discarded.";
        [alert addButtonWithTitle:@"Cancel"];
        [alert addButtonWithTitle:@"Shut Down"];
        if ([alert runModal]!=NSAlertSecondButtonReturn || atomic_load(&closing)) return;
        if (guestPaused) [self performWindowCommand:@"pause"];
        [view sendPayload:nil kind:SB_SHUTDOWN];
        return;
    }
    if ([command isEqualToString:@"export"] && getenv("PT_SNOW_TOOLS")) { [view exportFile:nil]; return; }
    if ([command isEqualToString:@"files"]) { [view chooseFiles:nil]; return; }
#endif
    if ([command isEqualToString:@"fullscreen"]) {
        [screen toggleFullScreen:nil];
    } else if ([command isEqualToString:@"display"]) {
        NSArray<NSScreen *> *displays=NSScreen.screens;
        NSUInteger current=[displays indexOfObject:screen.screen];
        if (current==NSNotFound || displays.count<2 || (screen.styleMask&NSWindowStyleMaskFullScreen)) {
            NSBeep();
            return;
        }
        NSRect visible=displays[(current+1)%displays.count].visibleFrame;
        NSRect content=[screen contentRectForFrameRect:screen.frame];
        CGFloat title=NSHeight(screen.frame)-NSHeight(content);
        CGFloat scale=fmin(1,fmin(NSWidth(visible)/NSWidth(content),
                                  (NSHeight(visible)-title)/NSHeight(content)));
        if (scale<=0) return;
        content.size=NSMakeSize(floor(NSWidth(content)*scale),floor(NSHeight(content)*scale));
        NSRect target=[screen frameRectForContentRect:content];
        target.origin=NSMakePoint(round(NSMidX(visible)-NSWidth(target)/2),
                                  round(NSMidY(visible)-NSHeight(target)/2));
        [screen setFrame:target display:YES];
    } else if ([command isEqualToString:@"screenshot"]) {
        CGImageRef image=[view.image CGImageForProposedRect:NULL context:nil hints:nil];
        if (!image) { NSBeep(); return; }
        NSBitmapImageRep *snapshot=[[NSBitmapImageRep alloc] initWithCGImage:image];
        NSSavePanel *panel=NSSavePanel.savePanel;
        panel.nameFieldStringValue=@"Snow Leopard.png";
        [panel beginSheetModalForWindow:screen completionHandler:^(NSModalResponse response) {
            if (response!=NSModalResponseOK || atomic_load(&closing)) return;
            NSData *png=[snapshot representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            NSError *error=nil;
            if (!png) { NSBeep(); return; }
            if (![png writeToURL:panel.URL options:NSDataWritingAtomic error:&error])
                [NSApp presentError:error];
        }];
    }
}
#endif
- (BOOL)windowShouldClose:(NSWindow *)sender
{
    if (atomic_load(&closing)) return YES;
    [view releaseGuestInput];
    BOOL saved=getenv("PT_XNU_OVERLAY")!=NULL;
    NSAlert *warning=[NSAlert new];
    warning.messageText=saved ? @"Power off Snow Leopard?" : @"Discard this temporary session?";
    warning.informativeText=saved
        ? @"Powering off now can lose unsaved work. To shut down normally, choose Shut Down from the guest Apple menu."
        : @"Closing will discard everything changed in this session. Your original disk and any previously saved changes will stay intact.";
    [warning addButtonWithTitle:@"Cancel"];
    [warning addButtonWithTitle:saved ? @"Power Off" : @"Discard Changes"];
    return [warning runModal]==NSAlertSecondButtonReturn;
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app
{
    // Route Dock Quit through the same warning and let the worker finish
    // flushing the overlay before main returns.
    if (!atomic_load(&closing)) [screen performClose:nil];
    return NSTerminateCancel;
}
- (void)windowWillBeginSheet:(NSNotification *)notification
{
    if (view.captured) [view releaseGuestInput];
}
- (void)applicationWillResignActive:(NSNotification *)notification
{
    if (view.captured) [view releaseGuestInput];
}
- (void)windowDidResignKey:(NSNotification *)notification
{
    [view releaseGuestInput];
}
- (void)windowWillClose:(NSNotification *)notification
{
    [view releaseGuestInput];
    [NSDistributedNotificationCenter.defaultCenter removeObserver:self];
    atomic_store(&closing,true);
    pt_xnu_pause(false);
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
        screen.title = [@"Ptolemy • Snow Leopard • " stringByAppendingString:sessionTitle()];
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
#ifdef PT_SNOW_BRIDGE
        [view unregisterDraggedTypes];
        if (!check && getenv("PT_SNOW_TOOLS")) [view installSharing];
#endif
        screen.acceptsMouseMovedEvents=YES;
        [screen makeFirstResponder:view];
        __attribute__((objc_precise_lifetime)) ConsoleDelegate *delegate = [ConsoleDelegate new];
        screen.delegate = delegate;
        app.delegate = delegate;
        [screen center];
        if (!check) {
#ifdef PT_XNU_PRIMARY
            [delegate installWindowMenu];
            NSTimer *follow=[NSTimer timerWithTimeInterval:0.1 target:view selector:@selector(autoCaptureTick)
                                                  userInfo:nil repeats:YES];
            [NSRunLoop.mainRunLoop addTimer:follow forMode:NSRunLoopCommonModes];
            screen.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
            NSString *session=NSProcessInfo.processInfo.environment[@"PT_SNOW_WINDOW_ID"];
            if (session.length) {
                [NSDistributedNotificationCenter.defaultCenter addObserver:delegate
                    selector:@selector(launcherCommand:) name:@"org.ptolemy.snow.window" object:session];
            }
#endif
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
                // The launcher presents the error with the session log.
                // Release the failed window so it cannot look live forever.
                if (!atomic_load(&closing)) [screen close];
            });
        });
        [app run];
        atomic_store(&closing,true);
        pt_xnu_pause(false);
        dispatch_group_wait(worker,DISPATCH_TIME_FOREVER);
        if (status==78) {
            // The guest restarted: start the machine again from power-on in
            // this process, keeping the launcher's session and window id.
            execv(argv[0],argv);
            perror("restart");
            return 2;
        }
        return status == 5 && !check ? 0 : status;
    }
}
