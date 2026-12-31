// SPDX-License-Identifier: GPL-2.0-or-later
#import <AppKit/AppKit.h>
#include "../../../include/pt_localization.h"
#include <mach-o/dyld.h>
#include <stdatomic.h>
#include "xnu-window.h"
#ifdef PT_SNOW_MEDIA
#include "../../../include/block.h"
#endif
#include "xnu-pointer.h"
#ifdef PT_XNU_PRIMARY
#include "snow-upscale.h"
#ifdef PT_XNU_OPTICS
#include "snow-metal-presenter.h"
#endif
#endif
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
static atomic_bool closing, queued;
static bool hasPixels;
static NSProgressIndicator *bootSpinner;
static NSWindow *screen;
static NSString *sessionTitle(void)
{
    return getenv("PT_XNU_OVERLAY") ? PTL(@"Saved changes") : PTL(@"Temporary session");
}
void pt_xnu_cursor(bool shown) { atomic_store_explicit(&guestCursorShown,shown,memory_order_relaxed); }
static NSString *const autoCaptureKey=@"SnowAutoCaptureMouse";
static NSString *const upscaleKey=@"SnowSmoothScaling";
static NSCursor *snow_blank_cursor(void)
{
    static NSCursor *blank;
    if (!blank)
        blank=[[NSCursor alloc] initWithImage:[NSImage imageWithSize:NSMakeSize(16,16) flipped:NO
                                                      drawingHandler:^BOOL(NSRect r) { (void)r; return YES; }]
                                      hotSpot:NSZeroPoint];
    return blank;
}
@interface GuestView : NSImageView
@property(nonatomic) int scaleMode;
#ifdef PT_SNOW_BRIDGE
@property(nonatomic,copy) void (^insertImage)(NSString *);
- (void)startNextDrop;
- (BOOL)sendFileURLs:(NSArray<NSURL *> *)urls;
#endif
@property(nonatomic,readonly) BOOL captured;
@property(nonatomic,weak) NSMenuItem *captureItem;
#ifdef PT_XNU_PRIMARY
- (void)showFrame:(NSData *)frame width:(unsigned)width height:(unsigned)height;
- (void)toggleUpscale:(NSMenuItem *)sender;
- (void)refreshUpscale;
#ifdef PT_XNU_OPTICS
@property(nonatomic,readonly) SnowMetalPresenter *metalPresenter;
- (void)installMetalPresenter;
- (void)syncMetalViewport;
#endif
#endif
- (void)resizeWindowToWidth:(unsigned)w height:(unsigned)h;
- (void)applyPendingWindowResize;
- (void)updateHostCursor;
- (void)releaseGuestInput;
- (void)releaseLostModifiers:(NSEventModifierFlags)held;
- (void)chord:(NSArray<NSNumber *> *)usages;
- (void)toggleCapture:(NSMenuItem *)sender;
- (void)toggleAutoCapture:(NSMenuItem *)sender;
- (void)autoCaptureTick;
@end

@implementation GuestView {
    uint8_t buttons;
    BOOL modifiers[8];
    NSEventModifierFlags ignoredModifiers;
    double wheelX,wheelY,dx,dy;
    CGPoint cursorOrigin;
    BOOL previousCoalescing, autoCaptured;
    BOOL dragUncoalesced, dragPrevCoalescing;
    NSTrackingArea *cursorTracking;
    XnuAutoCapture autoState;
    BOOL hostHidden; // our one [NSCursor hide] outside of a capture
    unsigned shownWidth, shownHeight;
    BOOL pendingWindowResize;
#ifdef PT_XNU_PRIMARY
    SnowUpscaler *upscaler;
    CALayer *upscaled;
    NSData *shownFrame;
#ifdef PT_XNU_OPTICS
    SnowMetalPresenter *metalPresenter;
    CAMetalLayer *metalLayer;
#endif
#endif
#ifdef PT_SNOW_BRIDGE
    BOOL sharingBusy, activeTransferIsUser, clipboardFocused, clipboardPending, clipboardAligned;
    NSTimer *autoClipboardTimer;
    BOOL clipboardSending;
    NSTimeInterval pasteDeadline;
    NSUInteger clipboardGeneration;
    NSInteger clipboardRequested, clipboardChange;
    NSString *clipboardBaseline;
    NSData *outgoingTree;
    NSMutableArray<NSArray<NSURL *> *> *dropQueue;
    NSProgress *packing;
    NSTimer *fileTimer;
    NSURLSessionDownloadTask *updateDownload;
    BOOL offeredUpdate;
    NSUInteger resizeGeneration;
#endif
}
#ifdef PT_SNOW_BRIDGE
#include "snow-sharing.inc"
#endif
#ifdef PT_XNU_PRIMARY
// View > Smooth Scaling (MetalFX): the image view keeps the guest's own
// pixels underneath; a layer over the picture shows the upscaled frame
// whenever the scaler has something to add.
- (void)toggleUpscale:(NSMenuItem *)sender
{
    BOOL on=![NSUserDefaults.standardUserDefaults boolForKey:upscaleKey];
    [NSUserDefaults.standardUserDefaults setBool:on forKey:upscaleKey];
    sender.state=on ? NSControlStateValueOn : NSControlStateValueOff;
#ifdef PT_XNU_OPTICS
    if (metalPresenter) { [self syncMetalViewport]; return; }
#endif
    [self refreshUpscale];
}
#ifdef PT_XNU_OPTICS
- (SnowMetalPresenter *)metalPresenter { return metalPresenter; }
- (void)installMetalPresenter
{
    self.wantsLayer=YES;
    metalLayer=[CAMetalLayer layer];
    metalLayer.frame=self.bounds;
    [self.layer insertSublayer:metalLayer atIndex:0];
    __weak GuestView *weakSelf=self;
    metalPresenter=[[SnowMetalPresenter alloc] initWithLayer:metalLayer onResize:^(unsigned w,unsigned h,BOOL hp) {
        GuestView *strongSelf=weakSelf;
        if (!strongSelf || atomic_load(&closing)) return;
        BOOL resized=strongSelf->shownWidth!=w || strongSelf->shownHeight!=h;
        strongSelf->shownWidth=w;
        strongSelf->shownHeight=h;
        if (resized) {
            screen.title=[NSString stringWithFormat:@"Ptolemy • Snow Leopard • %u×%u • %@",
                          w,h,sessionTitle()];
            [strongSelf resizeWindowToWidth:w height:h];
        }
        if (hp && !hasPixels) {
            hasPixels=true;
            [bootSpinner stopAnimation:nil];
            [bootSpinner removeFromSuperview];
            bootSpinner=nil;
        }
        [strongSelf syncMetalViewport];
        [strongSelf.window invalidateCursorRectsForView:strongSelf];
        [strongSelf updateHostCursor];
    }];
    [self syncMetalViewport];
}
- (void)syncMetalViewport
{
    if (!metalPresenter || !metalLayer) return;
    CGFloat scale=self.window.backingScaleFactor;
    if (scale<=0) scale=1;
    CGSize ds=CGSizeMake(fmax(1,fmin(16384,NSWidth(self.bounds)*scale)),
                         fmax(1,fmin(16384,NSHeight(self.bounds)*scale)));
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    metalLayer.frame=self.bounds;
    metalLayer.contentsScale=scale;
    metalLayer.drawableSize=ds;
    [CATransaction commit];
    BOOL active=(NSApp.active && self.window.keyWindow) || _captured;
    BOOL upscale=[NSUserDefaults.standardUserDefaults boolForKey:upscaleKey];
    [metalPresenter updateViewport:ds scale:scale scaleMode:self.scaleMode
                           upscale:upscale inLiveResize:self.inLiveResize active:active];
    NSNumber *screenNum=self.window.screen.deviceDescription[@"NSScreenNumber"];
    if (screenNum) [metalPresenter updateDisplayID:(CGDirectDisplayID)screenNum.unsignedIntValue];
}
#endif
- (void)showFrame:(NSData *)frame width:(unsigned)width height:(unsigned)height
{
    shownFrame=frame; shownWidth=width; shownHeight=height;
    [self refreshUpscale];
}
- (void)refreshUpscale
{
    NSRect rect=shownFrame ? [self imageRect] : NSZeroRect;
    CGFloat scale=self.window.backingScaleFactor;
    unsigned ow=(unsigned)lround(NSWidth(rect)*scale), oh=(unsigned)lround(NSHeight(rect)*scale);
    IOSurfaceRef surface=NULL;
    if ([NSUserDefaults.standardUserDefaults boolForKey:upscaleKey] && self.scaleMode==XNU_FIT && !self.inLiveResize &&
        snow_upscale_wanted(shownWidth,shownHeight,ow,oh)) {
        if (!upscaler) upscaler=[SnowUpscaler new];
        surface=[upscaler scale:shownFrame width:shownWidth height:shownHeight outputWidth:ow outputHeight:oh];
    }
    static unsigned loggedW=UINT_MAX, loggedH;
    if ((surface ? ow : 0)!=loggedW || (surface ? oh : 0)!=loggedH) {
        loggedW=surface ? ow : 0; loggedH=surface ? oh : 0;
        if (surface) fprintf(stderr,"MetalFX upscaling %ux%u to %ux%u\n",shownWidth,shownHeight,ow,oh);
        else fprintf(stderr,"MetalFX upscaling off at %ux%u\n",ow,oh);
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (surface) {
        if (!upscaled) {
            self.wantsLayer=YES;
            upscaled=[CALayer layer];
            upscaled.contentsGravity=kCAGravityResize;
            upscaled.magnificationFilter=kCAFilterNearest;
            upscaled.opaque=YES;
            [self.layer addSublayer:upscaled];
        }
        upscaled.frame=rect;
        upscaled.contents=(__bridge id)surface;
    }
    upscaled.hidden=!surface;
    [CATransaction commit];
}
- (void)setFrameSize:(NSSize)size
{
    [super setFrameSize:size];
#ifdef PT_XNU_OPTICS
    if (metalPresenter) [self syncMetalViewport];
#endif
    if (shownFrame) [self refreshUpscale];
}
#ifdef PT_SNOW_BRIDGE
- (BOOL)resizeDesktop
{
    return ![NSUserDefaults.standardUserDefaults boolForKey:@"SnowScaleOnly"];
}
- (void)toggleDesktopResize:(NSMenuItem *)sender
{
    BOOL enable=![self resizeDesktop];
    [NSUserDefaults.standardUserDefaults setBool:!enable forKey:@"SnowScaleOnly"];
    sender.state=enable ? NSControlStateValueOn : NSControlStateValueOff;
    if (enable) [self fitDesktop];
}
- (void)setDesktopMode:(NSMenuItem *)sender
{
    unsigned i=(unsigned)sender.tag;
    if (i>=SNOW_MODE_COUNT || !(sb_modes()&(1u<<i))) return;
    ++resizeGeneration; // An explicit choice supersedes a pending window resize.
    uint32_t mode=(snow_live_modes[i].width<<16)|snow_live_modes[i].height;
    if (shownWidth==(mode>>16) && shownHeight==(mode&65535)) {
        if (sender.menu) [self resizeWindowToWidth:shownWidth height:shownHeight];
        return;
    }
    [self sendPayload:[NSData dataWithBytes:&mode length:4] kind:SB_DISPLAY];
}
- (void)fitDesktop
{
    if (![self resizeDesktop] || self.scaleMode!=XNU_FIT || self.captured ||
        guestPaused || !sb_status() || !sb_updated() || !pt_xnu_desktop()) return;
    NSUInteger generation=++resizeGeneration;
    // Wait out focus/clipboard work and the last frame of a live resize.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,300*NSEC_PER_MSEC),dispatch_get_main_queue(),^{
        if (generation!=self->resizeGeneration || !self.window || self.inLiveResize ||
            ![self resizeDesktop] || self.captured || guestPaused ||
            !sb_status() || self.scaleMode!=XNU_FIT) return;
        if (self->sharingBusy) { [self fitDesktop]; return; }
        unsigned modes=sb_modes();
        double w=NSWidth(self.bounds),h=NSHeight(self.bounds);
        if (w<=0 || h<=0) return;
        int index=snow_nearest_mode(modes,w,h);
        if (index<0) return;
        NSMenuItem *selection=[NSMenuItem new];
        selection.tag=index;
        [self setDesktopMode:selection];
    });
}
- (BOOL)validateMenuItem:(NSMenuItem *)item
{
    if (item.action==@selector(cancelTransfers:)) return packing || fileTimer || dropQueue.count || updateDownload;
    if (item.action==@selector(downloadUpdate:)) return !updateDownload && !guestPaused;
    if (item.action==@selector(setDesktopMode:)) {
        unsigned i=(unsigned)item.tag;
        if (i>=SNOW_MODE_COUNT) return NO;
        item.state=shownWidth==snow_live_modes[i].width && shownHeight==snow_live_modes[i].height;
        return !guestPaused && !sharingBusy && sb_status() && (sb_modes()&(1u<<i));
    }
    return YES;
}
#endif
- (void)viewDidEndLiveResize
{
    pendingWindowResize=NO;
#ifdef PT_SNOW_BRIDGE
    [self fitDesktop];
#endif
    [super viewDidEndLiveResize];
#ifdef PT_XNU_OPTICS
    if (metalPresenter) [self syncMetalViewport];
#endif
    if (shownFrame) [self refreshUpscale];
}
- (void)viewDidChangeBackingProperties
{
    [super viewDidChangeBackingProperties];
#ifdef PT_XNU_OPTICS
    if (metalPresenter) [self syncMetalViewport];
#endif
    if (shownFrame) [self refreshUpscale];
}
#endif
- (void)resizeWindowToWidth:(unsigned)w height:(unsigned)h
{
    shownWidth=w;
    shownHeight=h;
    NSWindow *win=self.window;
    if (!win || !w || !h || atomic_load(&closing)) return;
    if (NSApp.activationPolicy!=NSApplicationActivationPolicyRegular) return;
    if ((win.styleMask & NSWindowStyleMaskFullScreen) || self.inLiveResize) {
        pendingWindowResize=YES;
        return;
    }
    pendingWindowResize=NO;
    NSRect visible=win.screen.visibleFrame;
    if (NSIsEmptyRect(visible)) visible=NSScreen.mainScreen.visibleFrame;
    NSRect curFrame=win.frame;
    NSRect curContent=[win contentRectForFrameRect:curFrame];
    CGFloat title=NSHeight(curFrame)-NSHeight(curContent);
    CGFloat targetW=(CGFloat)w, targetH=(CGFloat)h;
    if (!NSIsEmptyRect(visible)) {
        CGFloat maxW=NSWidth(visible), maxH=NSHeight(visible)-title;
        if (maxW>0 && maxH>0) {
            CGFloat fit=fmin(1.0,fmin(maxW/targetW,maxH/targetH));
            targetW=floor(targetW*fit);
            targetH=floor(targetH*fit);
        }
    }
#ifndef PT_SNOW_BRIDGE
    win.contentAspectRatio=NSMakeSize(w,h);
#endif
    if (fabs(NSWidth(curContent)-targetW)<1 && fabs(NSHeight(curContent)-targetH)<1) return;
    NSRect target=[win frameRectForContentRect:NSMakeRect(0,0,targetW,targetH)];
    target.origin=NSMakePoint(round(NSMidX(curFrame)-NSWidth(target)/2),
                              round(NSMidY(curFrame)-NSHeight(target)/2));
    if (!NSIsEmptyRect(visible)) {
        if (NSMaxX(target)>NSMaxX(visible)) target.origin.x=NSMaxX(visible)-NSWidth(target);
        if (NSMinX(target)<NSMinX(visible)) target.origin.x=NSMinX(visible);
        if (NSMinY(target)<NSMinY(visible)) target.origin.y=NSMinY(visible);
        if (NSMaxY(target)>NSMaxY(visible)) target.origin.y=NSMaxY(visible)-NSHeight(target);
    }
    [win setFrame:target display:YES];
}
- (void)applyPendingWindowResize
{
    if (pendingWindowResize && shownWidth && shownHeight)
        [self resizeWindowToWidth:shownWidth height:shownHeight];
}
- (void)updateTrackingAreas
{
    if (cursorTracking) [self removeTrackingArea:cursorTracking];
    cursorTracking=[[NSTrackingArea alloc] initWithRect:NSZeroRect
        options:NSTrackingMouseEnteredAndExited|NSTrackingActiveInKeyWindow|NSTrackingInVisibleRect
        owner:self userInfo:nil];
    [self addTrackingArea:cursorTracking];
    [super updateTrackingAreas];
}
- (BOOL)hostCursorBlank
{
    static int keepHost=-1;
    if (keepHost<0) {
        const char *v=getenv("PT_HOST_CURSOR");
        keepHost=v && atoi(v)!=0;
    }
    if (keepHost || _captured || guestPaused) return NO;
    return NSApp.active && self.window.keyWindow && !self.window.attachedSheet && !NSApp.modalWindow &&
           atomic_load_explicit(&guestCursorShown,memory_order_relaxed);
}
- (void)updateHostCursor
{
#ifdef PT_XNU_OPTICS
    if (_captured || !self.window) [metalPresenter hostPointerLeads:NO];
#endif
    if (!self.window && hostHidden) { hostHidden=NO; [NSCursor unhide]; }
    if (_captured || !self.window) return;
    NSCursor *blank=snow_blank_cursor();
    BOOL hide=NO, ours=NO;
    if ([self hostCursorBlank]) {
        NSPoint loc=NSEvent.mouseLocation;
        // In full screen the menu bar's own window can cover the top.
        BOOL top=[NSWindow windowNumberAtPoint:loc belowWindowWithWindowNumber:0]==self.window.windowNumber;
        BOOL inWin=(self.window.styleMask & NSWindowStyleMaskFullScreen)
            ? NSPointInRect(loc,self.window.screen.frame) : top;
        NSPoint p=[self convertPoint:self.window.mouseLocationOutsideOfEventStream fromView:nil];
        hide=(inWin && NSPointInRect(p,[self imageRect])) || buttons!=0;
        ours=hide && (top || buttons!=0) && NSRunLoop.currentRunLoop.currentMode!=NSEventTrackingRunLoopMode;
    }
#ifdef PT_XNU_OPTICS
    [metalPresenter hostPointerLeads:hide];
#endif
    // Hide it for real. A transparent cursor alone was not enough: AppKit
    // puts the arrow back when a capture ends or the cursor rectangles are
    // rebuilt for another guest resolution (a game quitting does both),
    // while currentCursor still names the transparent one. The Mac's
    // arrow then followed the guest's pointer around the desktop.
    if (ours!=hostHidden) {
        hostHidden=ours;
        if (ours) [NSCursor hide]; else [NSCursor unhide];
    }
    if (hide) {
        if (NSCursor.currentCursor!=blank) [blank set];
    } else if (NSCursor.currentCursor==blank) {
        [NSCursor.arrowCursor set];
    }
}
- (void)resetCursorRects
{
    if ([self hostCursorBlank]) {
        NSRect r=[self imageRect];
        if (!NSIsEmptyRect(r)) [self addCursorRect:r cursor:snow_blank_cursor()];
    }
}
- (void)mouseEntered:(NSEvent *)event
{
    (void)event;
    [self updateHostCursor];
#ifdef PT_SNOW_BRIDGE
    if (self.window.keyWindow && !self.window.attachedSheet && !NSApp.modalWindow)
        [self syncClipboard:YES];
#endif
}
- (void)mouseExited:(NSEvent *)event { (void)event; [self updateHostCursor]; }
- (void)setDragUncoalesced:(BOOL)on
{
    if (on) {
        if (!dragUncoalesced && !_captured) {
            dragPrevCoalescing=NSEvent.mouseCoalescingEnabled;
            NSEvent.mouseCoalescingEnabled=NO;
            dragUncoalesced=YES;
        }
    } else if (dragUncoalesced) {
        NSEvent.mouseCoalescingEnabled=dragPrevCoalescing;
        dragUncoalesced=NO;
    }
}
- (BOOL)acceptsFirstResponder { return YES; }
// Press USB keyboard usages together and let go a moment later.
- (void)chord:(NSArray<NSNumber *> *)usages
{
    if (guestPaused) { NSBeep(); return; }
    [self releaseGuestInput];
    for (int pressed=1; pressed>=0; pressed--) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,pressed ? 0 : 150*NSEC_PER_MSEC),dispatch_get_main_queue(), ^{
            pthread_mutex_lock(&inputLock);
            if (inputs) for (NSNumber *usage in usages) pt_hid_key(inputs,usage.unsignedIntValue,pressed);
            pthread_mutex_unlock(&inputLock);
        });
    }
}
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
    BOOL hasFrame=self.image!=nil;
#ifdef PT_XNU_PRIMARY
    hasFrame=hasFrame || (shownWidth && shownHeight);
#endif
    return !guestPaused && NSApp.active && self.window.keyWindow && !self.window.attachedSheet &&
        !NSApp.modalWindow && hasFrame;
}
- (void)toggleAutoCapture:(NSMenuItem *)sender
{
    BOOL on=![NSUserDefaults.standardUserDefaults boolForKey:autoCaptureKey];
    [NSUserDefaults.standardUserDefaults setBool:on forKey:autoCaptureKey];
    sender.state=on ? NSControlStateValueOn : NSControlStateValueOff;
    if (!on && _captured && autoCaptured) [self releaseGuestInput];
}
// Ten times a second on the AppKit thread: follow the guest cursor, and
// let go of modifiers no event will release.
- (void)autoCaptureTick
{
    [self releaseLostModifiers:NSEvent.modifierFlags];
    uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    xnu_auto_cursor(&autoState,atomic_load_explicit(&guestCursorShown,memory_order_relaxed),now);
    BOOL eligible=!buttons && [NSUserDefaults.standardUserDefaults boolForKey:autoCaptureKey] && [self captureAllowed] &&
        self.window.firstResponder==self &&
        NSPointInRect([self convertPoint:self.window.mouseLocationOutsideOfEventStream fromView:nil],[self imageRect]);
    switch (xnu_auto_decide(&autoState,_captured,autoCaptured,eligible,now)) {
    case XNU_AUTO_CAPTURE: if ([self beginCapture:NO]) autoCaptured=YES; break;
    case XNU_AUTO_RELEASE: [self releaseGuestInput]; break;
    default: break;
    }
    [self updateHostCursor];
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
    self.captureItem.title=PTL(@"Release Mouse (Control-Option)");
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
    [self syncMetalViewport];
#endif
    return YES;
}
- (void)releaseGuestInput
{
    BOOL moved=NO;
#ifdef PT_SNOW_BRIDGE
    pasteDeadline=0;
#endif
    [self setDragUncoalesced:NO];
    if (_captured) {
        CGAssociateMouseAndMouseCursorPosition(true);
        NSEvent.mouseCoalescingEnabled=previousCoalescing;
        CGWarpMouseCursorPosition(cursorOrigin);
        [NSCursor unhide];
        // Whatever this left as the visible cursor: set it afresh below.
        [NSCursor.arrowCursor set];
        _captured=NO;
        moved=YES;
        autoCaptured=NO;
        self.captureItem.title=PTL(@"Capture Mouse");
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
        [self syncMetalViewport];
#endif
    }
    dx=dy=0;
    buttons=0;
    memset(modifiers,0,sizeof modifiers);
    ignoredModifiers=NSEvent.modifierFlags & (NSEventModifierFlagControl|NSEventModifierFlagOption|
                                              NSEventModifierFlagShift|NSEventModifierFlagCommand);
    wheelX=wheelY=0;
    release_input();
    // The game moved the guest's pointer by relative steps. Put it back
    // under the Mac's before the next mouse event, unless the program
    // still hides it and would take the jump for a movement.
    if (moved && !guestPaused && self.window && atomic_load_explicit(&guestCursorShown,memory_order_relaxed)) {
        NSPoint at=NSMakePoint(cursorOrigin.x,NSMaxY(NSScreen.screens.firstObject.frame)-cursorOrigin.y);
        [self tabletAt:[self convertPoint:[self.window convertPointFromScreen:at] fromView:nil]];
    }
    [self updateHostCursor];
}
- (void)sendUsage:(unsigned)usage pressed:(BOOL)pressed
{
    if (guestPaused || !usage) return;
    if (pressed && pt_xnu_typing()) return;
    pthread_mutex_lock(&inputLock);
    if (inputs) pt_hid_key(inputs,usage,pressed);
    pthread_mutex_unlock(&inputLock);
}
- (void)sendKey:(NSEvent *)event pressed:(BOOL)pressed
{
    if (event.keyCode<256) [self sendUsage:mac_to_usb[event.keyCode] pressed:pressed];
}
// The Mac's own shortcuts can take the keyboard while their keys are down:
// after Shift-Command-5 the release goes to the recording controls, and Snow
// Leopard would play every window animation in slow motion, as it does while
// Shift is held. Every event tells which modifiers really are.
- (void)releaseLostModifiers:(NSEventModifierFlags)held
{
    static const NSEventModifierFlags masks[]={NSEventModifierFlagControl,NSEventModifierFlagShift,
                                               NSEventModifierFlagOption,NSEventModifierFlagCommand};
    if (guestPaused) return;
    for (unsigned group=0;group<4;group++) {
        if ((held & masks[group]) || !(modifiers[group] || modifiers[group+4])) continue;
        modifiers[group]=modifiers[group+4]=NO;
        [self sendUsage:224+group pressed:NO];
        [self sendUsage:228+group pressed:NO];
    }
}
- (void)keyDown:(NSEvent *)event
{
    if (event.isARepeat) return;
    [self releaseLostModifiers:event.modifierFlags];
#ifdef PT_SNOW_BRIDGE
    pasteDeadline=0;
    NSEventModifierFlags shortcuts=NSEventModifierFlagCommand|NSEventModifierFlagOption|
                                  NSEventModifierFlagControl|NSEventModifierFlagShift;
    if (event.keyCode==0x09 && (event.modifierFlags&shortcuts)==NSEventModifierFlagCommand &&
        !pt_xnu_typing() && [self deferClipboardPaste]) return;
#endif
    [self sendKey:event pressed:YES];
}
- (void)keyUp:(NSEvent *)event { [self sendKey:event pressed:NO]; }
- (void)flagsChanged:(NSEvent *)event
{
    ignoredModifiers&=event.modifierFlags;
    if (guestPaused || event.keyCode>=256) return;
    NSEventModifierFlags release=NSEventModifierFlagOption|NSEventModifierFlagControl;
    if (_captured && (event.modifierFlags & release)==release) {
        xnu_auto_released(&autoState);
        [self releaseGuestInput];
        ignoredModifiers|=event.modifierFlags;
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
        // As in the PowerPC viewer, flagsChanged identifies the side
        // that changed, but the aggregate bit stays set while either is down.
        unsigned index=usage-224, group=index&3;
        if (ignoredModifiers & masks[group]) return;
        if (!(event.modifierFlags & masks[group])) {
            modifiers[group]=modifiers[group+4]=NO;
            [self sendUsage:224+group pressed:NO];
            [self sendUsage:228+group pressed:NO];
        } else {
            modifiers[index]=!modifiers[index];
            [self sendUsage:usage pressed:modifiers[index]];
        }
    }
}
- (NSRect)imageRect
{
    NSRect b=self.bounds;
    NSSize size=self.image.size;
#ifdef PT_XNU_PRIMARY
    if (shownWidth && shownHeight) size=NSMakeSize(shownWidth,shownHeight);
#endif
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
- (BOOL)overGuest:(NSEvent *)event
{
    return _captured || NSPointInRect([self convertPoint:event.locationInWindow fromView:nil],[self imageRect]);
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
    if (event.type==NSEventTypeMouseMoved) xnu_auto_moved(&autoState,clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
    [self tabletAt:[self convertPoint:event.locationInWindow fromView:nil]];
}
- (void)tabletAt:(NSPoint)p
{
    NSRect rect=[self imageRect];
    if (NSIsEmptyRect(rect)) return;
    double x=(p.x-NSMinX(rect))/NSWidth(rect);
    double y=(p.y-NSMinY(rect))/NSHeight(rect);
    if (!self.isFlipped) y=1-y;
    int32_t ax=xnu_tablet_axis(x), ay=xnu_tablet_axis(y);
    pthread_mutex_lock(&inputLock);
    if (inputs) pt_hid_pointer(inputs+PT_HID_TABLET,buttons,ax,ay,0);
    pthread_mutex_unlock(&inputLock);
#ifdef PT_XNU_OPTICS
    [metalPresenter hostPointerX:ax y:ay];
#endif
}
// Hit-test a press once. A drag that started inside must finish even if
// the pointer crosses a letterbox bar or leaves the window before mouseUp.
- (void)button:(uint8_t)bit event:(NSEvent *)event pressed:(BOOL)pressed
{
    if (guestPaused) return;
    if (pressed) {
        if (![self overGuest:event]) return;
        if (pt_xnu_typing()) return;
#ifdef PT_SNOW_BRIDGE
        pasteDeadline=0;
#endif
        [self releaseLostModifiers:event.modifierFlags];
        buttons|=bit;
        [self setDragUncoalesced:YES];
    } else {
        if (!(buttons&bit)) return;
        buttons&=~bit;
        if (!buttons) [self setDragUncoalesced:NO];
    }
    [self point:event];
    [self updateHostCursor];
}
- (void)mouseMoved:(NSEvent *)event
{
    [self releaseLostModifiers:event.modifierFlags];
    [self updateHostCursor];
    if (self.window.isKeyWindow && [self overGuest:event]) [self point:event];
}
- (void)mouseDragged:(NSEvent *)event { if (buttons&1) { [self point:event]; [self updateHostCursor]; } }
- (void)rightMouseDragged:(NSEvent *)event { if (buttons&2) { [self point:event]; [self updateHostCursor]; } }
- (void)otherMouseDragged:(NSEvent *)event { if (buttons&4) { [self point:event]; [self updateHostCursor]; } }
- (void)mouseDown:(NSEvent *)event { [self button:1 event:event pressed:YES]; }
- (void)mouseUp:(NSEvent *)event { [self button:1 event:event pressed:NO]; }
- (void)rightMouseDown:(NSEvent *)event { [self button:2 event:event pressed:YES]; }
- (void)rightMouseUp:(NSEvent *)event { [self button:2 event:event pressed:NO]; }
- (void)otherMouseDown:(NSEvent *)event { [self button:4 event:event pressed:YES]; }
- (void)otherMouseUp:(NSEvent *)event { [self button:4 event:event pressed:NO]; }
- (void)scrollWheel:(NSEvent *)event
{
    if (guestPaused || ![self overGuest:event]) return;
    [self releaseLostModifiers:event.modifierFlags];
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
static GuestView *view;

bool pt_xnu_window_closed(void)
{
    return atomic_load(&closing);
}

#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
void pt_xnu_attach_gpu(PtRadeon *card, SnowCursorState *cursor)
{
    GuestView *v=view;
    if (!v || !v.metalPresenter) return;
    [v.metalPresenter attachCard:card cursor:cursor];
    dispatch_async(dispatch_get_main_queue(), ^{ [v syncMetalViewport]; });
}

void pt_xnu_detach_gpu(void)
{
    GuestView *v=view;
    if (v && v.metalPresenter) [v.metalPresenter detach];
}
#endif

// A pending AppKit frame would be discarded by pt_xnu_present anyway.
// Keep checking for closure even if the main queue stops servicing frames.
bool pt_xnu_frame_pending(void)
{
    return atomic_load(&queued) && !atomic_load(&closing);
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
                if (resized) [view resizeWindowToWidth:width height:height];
                if (changed) {
                    if (!hasPixels) {
                        const uint8_t *rgbx=frame.bytes;
                        for (size_t i=0; i<frame.length; i+=4) {
                            if (rgbx[i] || rgbx[i+1] || rgbx[i+2]) {
                                hasPixels=true;
                                [bootSpinner stopAnimation:nil];
                                [bootSpinner removeFromSuperview];
                                bootSpinner=nil;
                                break;
                            }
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
#ifdef PT_XNU_PRIMARY
                    [view showFrame:frame width:width height:height];
#endif
                }
            }
            atomic_store(&queued,false);
        });
    }
    return true;
}

#ifdef PT_SNOW_MEDIA
// Disk images given to a machine lately, newest first: in Ptolemy's own
// defaults, shared with the launcher and the PowerPC machines
// (PTRecentImages in include/guest_window_macos.h). Only images still there.
static NSUserDefaults *recentStore(void)
{
    // The viewer inside Ptolemy.app already has that domain as its own.
    static NSString *const suite=@"org.ptolemy.experimental";
    if ([NSBundle.mainBundle.bundleIdentifier isEqualToString:suite]) return NSUserDefaults.standardUserDefaults;
    return [[NSUserDefaults alloc] initWithSuiteName:suite];
}
static NSArray<NSString *> *recentImages(void)
{
    NSArray *all=[recentStore() stringArrayForKey:@"RecentDiskImages"] ?: @[];
    return [all filteredArrayUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(NSString *path,NSDictionary *bindings) {
        (void)bindings;
        return [NSFileManager.defaultManager fileExistsAtPath:path];
    }]];
}
static void rememberImage(NSString *path)
{
    NSMutableArray *list=[recentImages() mutableCopy];
    [list removeObject:path];
    [list insertObject:path atIndex:0];
    if (list.count>8) [list removeObjectsInRange:NSMakeRange(8,list.count-8)];
    [recentStore() setObject:list forKey:@"RecentDiskImages"];
}
#endif

@interface ConsoleDelegate : NSObject <NSWindowDelegate, NSApplicationDelegate, NSMenuDelegate>
@end
@implementation ConsoleDelegate {
    id menuMonitor;
    BOOL revealingMenu;
    NSUInteger displayCount;
    NSTextField *hint;
    NSMenu *soundMenu;
    NSInteger volume;
    BOOL muted;
    NSPanel *speedPanel;
    NSSlider *speedSlider;
    NSTextField *speedValue, *speedHint;
    NSArray<NSNumber *> *speedPercents;
    NSArray<NSString *> *speedNames;
}
- (void)adjustSpeed:(id)sender
{
    NSUInteger n=speedPercents.count;
    unsigned wanted=sender!=speedSlider ? (sender ? 100 : 0) :
        n ? speedPercents[(NSUInteger)(speedSlider.doubleValue+0.5)].unsignedIntValue :
            (unsigned)(speedSlider.doubleValue+0.5);
    unsigned value=pt_xnu_cpu_speed(wanted);
    NSUInteger at=0;
    while (at+1<n && speedPercents[at].unsignedIntValue<value) at++;
    speedSlider.doubleValue=n ? (double)at : value;
    speedValue.stringValue=[NSString stringWithFormat:@"%u%%",value];
    speedHint.stringValue=n ? speedNames[at] : value>=100 ? PTL(@"100% is unrestricted.") : @"";
}
- (void)showSpeed:(id)sender
{
    (void)sender;
    if (atomic_load(&closing)) return;
    if (view.captured) [view releaseGuestInput];
    if (!speedPanel) {
        speedPanel=[[NSPanel alloc] initWithContentRect:NSMakeRect(0,0,314,114)
            styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskUtilityWindow
            backing:NSBackingStoreBuffered defer:NO];
        speedPanel.title=PTL(@"CPU Speed");
        speedPanel.floatingPanel=YES;
        speedPanel.becomesKeyOnlyIfNeeded=YES;
        speedPanel.releasedWhenClosed=NO;
        speedPanel.collectionBehavior=NSWindowCollectionBehaviorFullScreenAuxiliary|
                                      NSWindowCollectionBehaviorMoveToActiveSpace;
        const char *steps=getenv("PT_CPU_STEPS");
        NSMutableArray<NSNumber *> *percents=[NSMutableArray array];
        NSMutableArray<NSString *> *names=[NSMutableArray array];
        for (NSString *s in steps ? [@(steps) componentsSeparatedByString:@"|"] : @[]) {
            NSRange colon=[s rangeOfString:@":"];
            if (colon.location==NSNotFound || s.intValue<1 || s.intValue>100) continue;
            [percents addObject:@(s.intValue)];
            [names addObject:[s substringFromIndex:colon.location+1]];
        }
        speedPercents=percents.count>1 ? percents : nil;
        speedNames=names;
        speedSlider=speedPercents ? [NSSlider sliderWithValue:0 minValue:0 maxValue:(double)(percents.count-1)
            target:self action:@selector(adjustSpeed:)] :
            [NSSlider sliderWithValue:100 minValue:1 maxValue:100 target:self action:@selector(adjustSpeed:)];
        if (speedPercents) {
            speedSlider.numberOfTickMarks=(NSInteger)percents.count;
            speedSlider.allowsTickMarkValuesOnly=YES;
        }
        speedSlider.frame=NSMakeRect(18,64,220,28);
        speedSlider.continuous=YES;
        [speedSlider setAccessibilityLabel:PTL(@"CPU Speed")];
        speedValue=[NSTextField labelWithString:@""];
        speedValue.font=[NSFont monospacedDigitSystemFontOfSize:15 weight:NSFontWeightMedium];
        speedValue.frame=NSMakeRect(244,66,56,24);
        NSButton *reset=[NSButton buttonWithTitle:PTL(@"Full Speed") target:self action:@selector(adjustSpeed:)];
        reset.frame=NSMakeRect(190,12,111,32);
        speedHint=[NSTextField labelWithString:PTL(@"100% is unrestricted.")];
        speedHint.frame=NSMakeRect(20,16,164,20);
        for (NSView *v in @[speedSlider,speedValue,reset,speedHint]) [speedPanel.contentView addSubview:v];
        [speedPanel center];
    }
    [self adjustSpeed:nil];
    [speedPanel orderFront:nil];
}
- (NSMenu *)applicationDockMenu:(NSApplication *)sender
{
    (void)sender;
    if (atomic_load(&closing)) return nil;
    NSMenu *m=[NSMenu new];
    for (NSArray *entry in @[@[guestPaused ? PTL(@"Resume") : PTL(@"Pause"),@"pause"],
                             @[PTL(@"CPU Speed…"),@"cpu-speed"],
                             @[PTL(@"Restart…"),@"reset"],
                             @[PTL(@"Shut Down…"),@"shutdown"]]) {
        NSMenuItem *item=[m addItemWithTitle:entry[0] action:@selector(windowAction:) keyEquivalent:@""];
        item.target=self;
        item.representedObject=entry[1];
    }
    return m;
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
#ifdef PT_XNU_OPTICS
    if (view.metalPresenter) [view syncMetalViewport];
    else
#endif
    [view refreshUpscale]; // the upscaled layer follows the mode
    [view.window invalidateCursorRectsForView:view];
    [view updateHostCursor];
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
        [app.submenu addItemWithTitle:PTL(@"Quit Ptolemy Viewer") action:@selector(terminate:) keyEquivalent:@""];
        NSApp.mainMenu=bar;
    }
    displayCount=NSScreen.screens.count;
    NSMenu *menu=[[NSMenu alloc] initWithTitle:PTL(@"Machine")];
    [bar addItemWithTitle:PTL(@"Machine") action:nil keyEquivalent:@""].submenu=menu;
    NSMutableArray *commands=[NSMutableArray arrayWithObject:@[PTL(@"Pause"),@"pause"]];
    [commands addObjectsFromArray:@[@[PTL(@"CPU Speed…"),@"cpu-speed"],
                                    @[PTL(@"Restart…"),@"reset"],@[PTL(@"Shut Down…"),@"shutdown"],
                                    @[PTL(@"Force Restart…"),@"hard-reset"],@[PTL(@"Force Power Off…"),@"hard-off"],
                                    @[PTL(@"Force Quit Applications…"),@"forcequit"]]];
#ifdef PT_SNOW_MEDIA
    [commands addObjectsFromArray:@[@[PTL(@"Insert Disk Image…"),@"insert"],@[PTL(@"Recent Disk Images"),@"recent"],
                                    @[PTL(@"Insert External Disk (Experimental)…"),@"insert-disk"],
                                    @[PTL(@"Eject Disk Image"),@"eject-cd"]]];
#endif
    NSMenu *display=[[NSMenu alloc] initWithTitle:PTL(@"View")];
    [bar addItemWithTitle:PTL(@"View") action:nil keyEquivalent:@""].submenu=display;
    [commands addObjectsFromArray:@[@[PTL(@"Full Screen On or Off"),@"fullscreen"],@[PTL(@"Move to Other Display"),@"display"],
                             @[PTL(@"Take Screenshot…"),@"screenshot"]]];
    for (NSArray *entry in commands) {
        if ([entry[1] isEqual:@"fullscreen"]) menu=display;
        if ([entry[1] isEqual:@"insert"]) [menu addItem:NSMenuItem.separatorItem];
        if ([entry[1] isEqual:@"recent"]) {
            NSMenu *recent=[[NSMenu alloc] initWithTitle:entry[0]];
            recent.delegate=self;
            [menu addItemWithTitle:entry[0] action:nil keyEquivalent:@""].submenu=recent;
            continue;
        }
        NSMenuItem *item=[menu addItemWithTitle:entry[0] action:@selector(windowAction:) keyEquivalent:@""];
        item.target=self;
        item.representedObject=entry[1];
        if ([entry[1] isEqual:@"fullscreen"] || [entry[1] isEqual:@"screenshot"]) {
            item.keyEquivalent=[entry[1] isEqual:@"fullscreen"] ? @"f" : @"s";
            item.keyEquivalentModifierMask=NSEventModifierFlagControl|NSEventModifierFlagCommand;
        }
    }
#ifdef PT_SNOW_BRIDGE
    if (getenv("PT_SNOW_TOOLS")) {
        NSMenu *modes=[[NSMenu alloc] initWithTitle:PTL(@"Desktop Resolution")];
        [display addItemWithTitle:modes.title action:nil keyEquivalent:@""].submenu=modes;
        NSMenuItem *fit=[modes addItemWithTitle:PTL(@"Resize Desktop with Window") action:@selector(toggleDesktopResize:) keyEquivalent:@""];
        fit.target=view;
        fit.state=[view resizeDesktop];
        [modes addItem:NSMenuItem.separatorItem];
        for (unsigned i=0;i<SNOW_MODE_COUNT;i++) {
            NSString *title=[NSString stringWithFormat:@"%u × %u",snow_live_modes[i].width,snow_live_modes[i].height];
            NSMenuItem *item=[modes addItemWithTitle:title action:@selector(setDesktopMode:) keyEquivalent:@""];
            item.target=view;
            item.tag=i;
        }
    }
#endif
    NSMenuItem *capture=[display addItemWithTitle:PTL(@"Capture Mouse") action:@selector(toggleCapture:) keyEquivalent:@"g"];
    capture.target=view;
    capture.keyEquivalentModifierMask=NSEventModifierFlagControl|NSEventModifierFlagCommand;
    view.captureItem=capture;
    [NSUserDefaults.standardUserDefaults registerDefaults:@{autoCaptureKey:@YES}];
    NSMenuItem *automatic=[display addItemWithTitle:PTL(@"Capture Mouse Automatically") action:@selector(toggleAutoCapture:)
                                      keyEquivalent:@""];
    automatic.target=view;
    automatic.toolTip=PTL(@"Capture the mouse while a game hides the Snow Leopard cursor, and release it when the cursor returns.");
    automatic.state=[NSUserDefaults.standardUserDefaults boolForKey:autoCaptureKey] ? NSControlStateValueOn : NSControlStateValueOff;
    [display addItem:NSMenuItem.separatorItem];
    int mode=0;
    for (NSString *name in @[PTL(@"Fit"),PTL(@"Integer Scale"),PTL(@"Stretch")]) {
        NSMenuItem *item=[display addItemWithTitle:name action:@selector(scaling:) keyEquivalent:@""];
        item.target=self;
        item.tag=mode++;
        if (item.tag==XNU_FIT) item.state=NSControlStateValueOn;
    }
    [NSUserDefaults.standardUserDefaults registerDefaults:@{upscaleKey:@YES}];
    NSMenuItem *smooth=[display addItemWithTitle:PTL(@"Smooth Scaling (MetalFX)") action:@selector(toggleUpscale:) keyEquivalent:@""];
    smooth.target=view;
    smooth.toolTip=PTL(@"Sharpen the picture when the window shows Snow Leopard larger than its own resolution.");
    smooth.state=[NSUserDefaults.standardUserDefaults boolForKey:upscaleKey] ? NSControlStateValueOn : NSControlStateValueOff;
    soundMenu=[[NSMenu alloc] initWithTitle:PTL(@"Sound")];
    [display addItemWithTitle:PTL(@"Sound") action:nil keyEquivalent:@""].submenu=soundMenu;
    for (NSNumber *number in @[@0,@100,@75,@50,@25]) {
        NSString *name=number.intValue ? [NSString stringWithFormat:PTL(@"Volume %d%%"),number.intValue] : PTL(@"Mute");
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
    // The launcher's Recent Disk Images: only an image the user has already
    // given to a machine is accepted from a notification.
    NSArray *paths=notification.userInfo[@"paths"];
    NSString *path=[paths isKindOfClass:NSArray.class] && paths.count==1 && [paths[0] isKindOfClass:NSString.class] ? paths[0] : nil;
    dispatch_async(dispatch_get_main_queue(), ^{
        (void)path;
#ifdef PT_SNOW_MEDIA
        if ([command isEqualToString:@"insert"] && path) {
            if ([recentImages() containsObject:path]) [self insertPath:path];
            return;
        }
#endif
        [self performWindowCommand:command];
    });
}
#ifdef PT_SNOW_MEDIA
- (void)menuNeedsUpdate:(NSMenu *)menu
{
    [menu removeAllItems];
    for (NSString *path in recentImages()) {
        NSMenuItem *item=[menu addItemWithTitle:path.lastPathComponent action:@selector(insertRecent:) keyEquivalent:@""];
        item.target=self;
        item.representedObject=path;
        item.toolTip=path;
    }
    if (!menu.numberOfItems) [menu addItemWithTitle:PTL(@"No Recent Images") action:nil keyEquivalent:@""].enabled=NO;
}
- (void)insertRecent:(NSMenuItem *)sender { [self insertPath:sender.representedObject]; }
// hdiutil, diskutil and the password prompt of a protected disk can take
// a while: off the main thread, with the result reported on it.
- (void)insertPath:(NSString *)path
{
    static BOOL inserting;
    if (inserting || atomic_load(&closing) || screen.attachedSheet || NSApp.modalWindow) { NSBeep(); return; }
    inserting=YES;
    BOOL device=[path hasPrefix:@"/dev/"];
    NSString *before=screen.subtitle;
    screen.subtitle=PTL(@"Preparing disk…");
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        int e=pt_xnu_media_insert(path.fileSystemRepresentation);
        dispatch_async(dispatch_get_main_queue(), ^{
            inserting=NO;
            if (atomic_load(&closing)) return;
            screen.subtitle=before;
            if (!e) {
                if (!device) rememberImage(path);
                return;
            }
            NSAlert *alert=[NSAlert new];
            alert.messageText=[NSString stringWithFormat:PTL(@"“%@” could not be inserted."),path.lastPathComponent];
            alert.informativeText=e==EBUSY ? (device ? PTL(@"A volume of this disk is in use on the Mac. Close the files and applications using it and try again.") :
                PTL(@"This image is already attached. Eject it on the Mac or in Snow Leopard and try again.")) :
                e==EPERM ? PTL(@"Snow Leopard is using the current disk. Eject it in Finder with Command-E before inserting another.") :
                e==EACCES ? PTL(@"The disk could not be opened for reading without an administrator’s permission.") :
                e==EFTYPE ? PTL(@"This is not a disk image Snow Leopard can read.") :
                e==EIO ? PTL(@"The Mac could not open this image. It may be damaged, encrypted or of an unknown kind.") :
                [NSString stringWithUTF8String:strerror(e)];
            [alert runModal];
        });
    });
}
// A whole external disk, read-only: listed by diskutil, chosen by the user.
- (void)chooseExternalDisk
{
    NSTask *task=[NSTask new];
    NSPipe *pipe=[NSPipe pipe];
    task.executableURL=[NSURL fileURLWithPath:@"/usr/sbin/diskutil"];
    task.arguments=@[@"list",@"-plist",@"external",@"physical"];
    task.standardOutput=pipe;
    NSDictionary *info=nil;
    if ([task launchAndReturnError:NULL]) {
        NSData *data=[pipe.fileHandleForReading readDataToEndOfFile];
        [task waitUntilExit];
        info=[NSPropertyListSerialization propertyListWithData:data options:0 format:NULL error:NULL];
    }
    NSPopUpButton *choice=[[NSPopUpButton alloc] initWithFrame:NSMakeRect(0,0,420,26) pullsDown:NO];
    NSArray *disks=[info isKindOfClass:NSDictionary.class] ? info[@"AllDisksAndPartitions"] : nil;
    for (NSDictionary *disk in [disks isKindOfClass:NSArray.class] ? disks : @[]) {
        NSString *identifier=disk[@"DeviceIdentifier"];
        if (![identifier isKindOfClass:NSString.class] || ![identifier hasPrefix:@"disk"]) continue;
        NSMutableArray *names=[NSMutableArray array];
        for (NSDictionary *part in [disk[@"Partitions"] isKindOfClass:NSArray.class] ? disk[@"Partitions"] : @[])
            if ([part[@"VolumeName"] isKindOfClass:NSString.class] && [part[@"VolumeName"] length]) [names addObject:part[@"VolumeName"]];
        if ([disk[@"VolumeName"] isKindOfClass:NSString.class] && [disk[@"VolumeName"] length]) [names addObject:disk[@"VolumeName"]];
        NSString *size=[NSByteCountFormatter stringFromByteCount:[disk[@"Size"] longLongValue] countStyle:NSByteCountFormatterCountStyleFile];
        [choice addItemWithTitle:[NSString stringWithFormat:@"%@ — %@ (%@)",names.count ? [names componentsJoinedByString:@", "] : @"Untitled",size,identifier]];
        choice.lastItem.representedObject=[@"/dev/" stringByAppendingString:identifier];
    }
    NSAlert *alert=[NSAlert new];
    if (!choice.numberOfItems) {
        alert.messageText=PTL(@"No external disk is connected.");
        alert.informativeText=PTL(@"Connect a USB, FireWire or Thunderbolt disk, or a memory card, and try again.");
        [alert runModal];
        return;
    }
    alert.messageText=PTL(@"Insert an external disk into Snow Leopard");
    alert.informativeText=PTL(@"The disk is unmounted from this Mac and given to Snow Leopard read-only. The Mac may ask for an administrator’s password to read it. It is mounted on the Mac again when you eject it.");
    alert.accessoryView=choice;
    [alert addButtonWithTitle:PTL(@"Insert")];
    [alert addButtonWithTitle:PTL(@"Cancel")];
    if ([alert runModal]!=NSAlertFirstButtonReturn || atomic_load(&closing)) return;
    [self insertPath:choice.selectedItem.representedObject];
}
#endif
- (void)hostSleeps:(NSNotification *)note { (void)note; pt_xnu_sleep(true); }
- (void)hostWoke:(NSNotification *)note { (void)note; pt_xnu_sleep(false); }
- (void)followHostSleep
{
    NSNotificationCenter *center=NSWorkspace.sharedWorkspace.notificationCenter;
    [center addObserver:self selector:@selector(hostSleeps:) name:NSWorkspaceWillSleepNotification object:nil];
    [center addObserver:self selector:@selector(hostWoke:) name:NSWorkspaceDidWakeNotification object:nil];
}
- (void)performWindowCommand:(NSString *)command
{
    if (atomic_load(&closing)) return;
    if ([command isEqualToString:@"pause"]) {
        if (screen.attachedSheet || NSApp.modalWindow) return;
#ifdef PT_SNOW_BRIDGE
        if ([view transferActive]) { NSBeep(); return; }
        [view cancelAutoClipboard];
#endif
        [view releaseGuestInput];
        guestPaused=!guestPaused;
        pt_xnu_pause(guestPaused);
        [self applySound];
        screen.subtitle=guestPaused ? PTL(@"Paused") : @"";
        for (NSMenuItem *item in [NSApp.mainMenu itemWithTitle:PTL(@"Machine")].submenu.itemArray)
            if ([item.representedObject isEqual:@"pause"]) item.title=guestPaused ? PTL(@"Resume") : PTL(@"Pause");
        return;
    }
    if ([command isEqualToString:@"mute"]) {
        [self sound:nil];
        return;
    }
    if ([command isEqualToString:@"cpu-speed"]) {
        [self showSpeed:nil];
        return;
    }
    if (![@[@"show",@"display",@"fullscreen",@"screenshot",@"files",@"export",@"shutdown",@"reset",@"hard-reset",@"hard-off",@"quit-shutdown",@"insert",@"insert-disk",
           @"eject-cd",@"eject-disk",@"forcequit",@"tools"] containsObject:command]) return;
    if (screen.attachedSheet || NSApp.modalWindow) return;
    if (view.captured) [view releaseGuestInput];
    if ([screen isMiniaturized]) [screen deminiaturize:nil];
    [screen makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    BOOL restart=[command isEqual:@"reset"];
    BOOL force=[command isEqual:@"hard-reset"] || [command isEqual:@"hard-off"];
    if (force || restart || [command isEqual:@"shutdown"] || [command isEqual:@"quit-shutdown"]) {
        if (force) {
            BOOL reset=[command isEqual:@"hard-reset"];
            NSAlert *alert=[NSAlert new];
            alert.messageText=reset ? PTL(@"Force Snow Leopard to restart?") : PTL(@"Force Snow Leopard to power off?");
            alert.informativeText=PTL(@"Open applications cannot save their work. Interrupting a disk write can damage the guest filesystem.");
            [alert addButtonWithTitle:PTL(@"Cancel")];
            [alert addButtonWithTitle:reset ? PTL(@"Force Restart") : PTL(@"Force Power Off")];
            if ([alert runModal]!=NSAlertSecondButtonReturn || atomic_load(&closing)) return;
            if (guestPaused) [self performWindowCommand:@"pause"];
            if (reset) pt_xnu_reset(); else [screen close];
            return;
        }
        BOOL helper=NO;
#ifdef PT_SNOW_BRIDGE
        if ([view transferActive]) {
            [view sharingNotice:PTL(@"Wait for the transfer to finish or choose Sharing → Cancel All Transfers, then try again.")];
            return;
        }
        [view cancelAutoClipboard];
        helper=getenv("PT_SNOW_TOOLS") && sb_status() && (!restart || sb_updated());
#endif
        if (![command isEqual:@"quit-shutdown"]) {
            NSAlert *alert=[NSAlert new];
            alert.messageText=restart ? PTL(@"Restart Snow Leopard?") : PTL(@"Shut down Snow Leopard?");
            NSString *info=!restart && !getenv("PT_XNU_OVERLAY") ?
                PTL(@"This temporary session’s changes will be discarded.") : PTL(@"Applications may ask you to save documents.");
            if (!helper) info=[info stringByAppendingString:restart ?
                PTL(@" Choose Restart in Snow Leopard’s power dialog.") : PTL(@" Choose Shut Down in Snow Leopard’s power dialog.")];
            alert.informativeText=info;
            [alert addButtonWithTitle:restart ? PTL(@"Restart") : PTL(@"Shut Down")];
            [alert addButtonWithTitle:PTL(@"Cancel")];
            if ([alert runModal]!=NSAlertFirstButtonReturn || atomic_load(&closing)) return;
        }
        if (guestPaused) [self performWindowCommand:@"pause"];
#ifdef PT_SNOW_BRIDGE
        if (helper) { [view sendPayload:nil kind:restart ? SB_RESTART : SB_SHUTDOWN]; return; }
#endif
        [view chord:@[@102]];
        return;
    }
#ifdef PT_SNOW_MEDIA
    if ([command isEqualToString:@"insert"]) {
        NSOpenPanel *panel=[NSOpenPanel openPanel];
        panel.prompt=PTL(@"Insert");
        panel.message=PTL(@"Choose a disk image (.iso, .cdr, .toast, .img, .dmg and others) or a .zip for Snow Leopard. It is inserted read-only.");
        if ([panel runModal]!=NSModalResponseOK || !panel.URL || atomic_load(&closing)) return;
        [self insertPath:panel.URL.path];
        return;
    }
    if ([command isEqualToString:@"insert-disk"]) { [self chooseExternalDisk]; return; }
    if ([command hasPrefix:@"eject-"]) {
        int e=pt_xnu_media_eject(false);
        if (e==EPERM) {
            NSAlert *alert=[NSAlert new];
            alert.messageText=PTL(@"Snow Leopard is using this disk.");
            alert.informativeText=PTL(@"Eject the disk in Snow Leopard first (drag it to the Trash or press Command-E). Removing it now is like pulling out a drive that is in use.");
            [alert addButtonWithTitle:PTL(@"Cancel")];
            [alert addButtonWithTitle:PTL(@"Remove Anyway")];
            if ([alert runModal]==NSAlertSecondButtonReturn && !atomic_load(&closing)) pt_xnu_media_eject(true);
        } else if (e) NSBeep();
        return;
    }
#endif
    if ([command isEqualToString:@"forcequit"]) {
        // Command-Option-Escape, which the Mac keeps for itself.
        [view chord:@[@227,@226,@41]];
        return;
    }
#ifdef PT_SNOW_BRIDGE
    if ([command isEqualToString:@"tools"]) { if (getenv("PT_SNOW_TOOLS")) [view installTools:nil]; return; }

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
        CGImageRef image=NULL;
        BOOL releaseImage=NO;
#ifdef PT_XNU_OPTICS
        if (view.metalPresenter) {
            image=[view.metalPresenter copySnapshotImage];
            releaseImage=image!=NULL;
        }
#endif
        if (!image) image=[view.image CGImageForProposedRect:NULL context:nil hints:nil];
        if (!image) { NSBeep(); return; }
        NSBitmapImageRep *snapshot=[[NSBitmapImageRep alloc] initWithCGImage:image];
        if (releaseImage) CGImageRelease(image);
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
#ifdef PT_XNU_PRIMARY
    [self performWindowCommand:@"shutdown"];
    return NO; // Only the guest's exit (or explicit Force Power Off) closes the window.
#else
    NSAlert *warning=[NSAlert new];
    warning.messageText=@"Power off the diagnostic session?";
    [warning addButtonWithTitle:@"Cancel"];
    [warning addButtonWithTitle:@"Power Off"];
    return [warning runModal]==NSAlertSecondButtonReturn;
#endif
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app
{
    // Route Dock Quit through the same warning and let the worker finish
    // flushing the overlay before main returns.
    if (!atomic_load(&closing)) [screen performClose:nil];
    return NSTerminateCancel;
}
- (void)showHint:(NSString *)message
{
    if (!screen.visible || screen.attachedSheet || atomic_load(&closing)) return;
    [hint removeFromSuperview];
    hint=[NSTextField labelWithString:message];
    hint.textColor=NSColor.whiteColor;
    hint.drawsBackground=YES;
    hint.backgroundColor=[NSColor colorWithWhite:0 alpha:0.8];
    hint.alignment=NSTextAlignmentCenter;
    [hint sizeToFit];
    CGFloat w=MIN(NSWidth(view.bounds),NSWidth(hint.frame)+24);
    hint.frame=NSMakeRect((NSWidth(view.bounds)-w)/2,32,w,NSHeight(hint.frame)+4);
    hint.autoresizingMask=NSViewMinXMargin|NSViewMaxXMargin|NSViewMaxYMargin;
    [view addSubview:hint];
    NSTextField *label=hint;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,4*NSEC_PER_SEC),dispatch_get_main_queue(), ^{
        [label removeFromSuperview];
    });
}
- (void)applicationDidChangeScreenParameters:(NSNotification *)notification
{
    (void)notification;
    NSArray<NSScreen *> *all=NSScreen.screens;
    if (displayCount && all.count>displayCount)
        [self showHint:[NSString stringWithFormat:PTL(@"%@ connected · View › Move to Other Display"),all.lastObject.localizedName]];
    displayCount=all.count;
}
// Keep both edges available to the guest. Option temporarily gives the
// host its auto-hiding menu and Dock, matching the PowerPC viewer.
- (NSApplicationPresentationOptions)window:(NSWindow *)window
    willUseFullScreenPresentationOptions:(NSApplicationPresentationOptions)options
{
    (void)window;
    return (options & ~(NSApplicationPresentationAutoHideDock | NSApplicationPresentationAutoHideMenuBar)) |
        NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar;
}
- (void)menuReveal:(NSEvent *)event
{
    if (!screen.keyWindow || !(screen.styleMask & NSWindowStyleMaskFullScreen)) return;
    BOOL option=(event.modifierFlags & NSEventModifierFlagOption)!=0;
    if (revealingMenu==option || (!option && (event.type!=NSEventTypeMouseMoved ||
        NSEvent.mouseLocation.y>=NSMaxY(screen.screen.frame)-40))) return;
    NSApplicationPresentationOptions hide=NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar;
    NSApplicationPresentationOptions show=NSApplicationPresentationAutoHideDock | NSApplicationPresentationAutoHideMenuBar;
    @try {
        NSApp.presentationOptions=(NSApp.presentationOptions & ~(hide | show)) | (option ? show : hide);
        revealingMenu=option;
    } @catch (NSException *error) { (void)error; revealingMenu=NO; }
}
- (void)stopMenuMonitor
{
    if (menuMonitor) [NSEvent removeMonitor:menuMonitor];
    menuMonitor=nil;
    revealingMenu=NO;
}
- (void)windowDidEnterFullScreen:(NSNotification *)notification
{
    (void)notification;
    [self stopMenuMonitor];
    __weak ConsoleDelegate *owner=self;
    menuMonitor=[NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskFlagsChanged|NSEventMaskMouseMoved
        handler:^NSEvent *(NSEvent *e) { [owner menuReveal:e]; return e; }];
    [screen makeFirstResponder:view];
    [self showHint:PTL(@"Hold ⌥ Option at the top edge for the Mac menu bar · ⌃⌘F leaves full screen")];
#if defined(PT_XNU_PRIMARY) && defined(PT_SNOW_BRIDGE)
    [view fitDesktop];
#endif
}
- (void)windowDidExitFullScreen:(NSNotification *)notification
{
    [self stopMenuMonitor];
    (void)notification;
#if defined(PT_XNU_PRIMARY) && defined(PT_SNOW_BRIDGE)
    if ([view resizeDesktop] && view.scaleMode==XNU_FIT && !view.captured &&
        !guestPaused && sb_status() && sb_updated() && pt_xnu_desktop()) {
        [view fitDesktop];
        return;
    }
#endif
    [view applyPendingWindowResize];
}
- (void)windowWillBeginSheet:(NSNotification *)notification
{
    if (view.captured) [view releaseGuestInput];
    [view updateHostCursor];
}
- (void)windowDidEndSheet:(NSNotification *)notification
{
    (void)notification;
    [view updateHostCursor];
}
- (void)applicationDidBecomeActive:(NSNotification *)notification
{
    (void)notification;
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
    [view syncMetalViewport];
#endif
    [view updateHostCursor];
}
- (void)applicationWillResignActive:(NSNotification *)notification
{
    if (view.captured) [view releaseGuestInput];
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
    [view syncMetalViewport];
#endif
    [view updateHostCursor];
}
- (void)windowDidChangeScreen:(NSNotification *)notification
{
    (void)notification;
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
    [view syncMetalViewport];
#endif
}
- (void)windowDidResignKey:(NSNotification *)notification
{
    [view releaseGuestInput];
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
    [view syncMetalViewport];
#endif
#ifdef PT_SNOW_BRIDGE
    [view syncClipboard:NO];
#endif
}
- (void)windowDidBecomeKey:(NSNotification *)notification
{
    (void)notification;
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
    [view syncMetalViewport];
#endif
    [view.window invalidateCursorRectsForView:view];
    [view updateHostCursor];
#ifdef PT_SNOW_BRIDGE
    [view syncClipboard:YES];
#endif
}
- (void)windowWillClose:(NSNotification *)notification
{
    [view releaseGuestInput];
    [NSDistributedNotificationCenter.defaultCenter removeObserver:self];
    atomic_store(&closing,true);
    [self stopMenuMonitor];
#ifdef PT_SNOW_BRIDGE
    [view cancelAutoClipboard];
    [view cancelTransfers:nil];
#endif
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
    [view.metalPresenter detach];
#endif
    pt_xnu_sleep(false);
    pt_xnu_pause(false);
    [NSApp stop:nil];
    // A programmatic close from a dispatch block may leave run waiting for an event.
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
        location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0
        context:nil subtype:0 data1:0 data2:0] atStart:YES];
}
@end

static void pt_set_dock_icon(NSApplication *app)
{
    char path[PATH_MAX];
    uint32_t size=sizeof path;
    if (_NSGetExecutablePath(path,&size)!=0) return;
    char *slash=strrchr(path,'/');
    if (!slash) return;
    slash[1]='\0';
    const char *system=getenv("PT_GUEST_SYSTEM");
    NSImage *icon=nil;
    if (system && *system) {
        NSString *slug=[[[NSString stringWithUTF8String:system] lowercaseString]
                        stringByReplacingOccurrencesOfString:@" " withString:@"-"];
        for (NSString *rel in @[[NSString stringWithFormat:@"%sguest-%@.png",path,slug],
                                [NSString stringWithFormat:@"%s../Resources/guest-%@.png",path,slug]]) {
            icon=[[NSImage alloc] initWithContentsOfFile:rel];
            if (icon) break;
        }
    }
    if (!icon) {
        NSString *fallback=[NSString stringWithFormat:@"%s../Resources/Ptolemy.icns",path];
        icon=[[NSImage alloc] initWithContentsOfFile:fallback];
    }
    if (icon) [app setApplicationIconImage:icon];
}

int main(int argc, char **argv)
{
    // Media-enabled builds can load both boot files from the disk or
    // installer. The launcher omits the pair for those machines.
    bool validCount=argc==5;
#ifdef PT_SNOW_MEDIA
    validCount=validCount || argc==3;
#endif
    if (!validCount || (strcmp(argv[1],"--disk") && strcmp(argv[1],"--check-root") && strcmp(argv[1],"--check-desktop"))) {
        fprintf(stderr,"Usage: %s --disk|--check-root|--check-desktop disk.qcow2 [mach_kernel Extensions.mkext]\n",argv[0]);
        return 1;
    }
    bool check=strcmp(argv[1],"--disk")!=0;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:check ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular];
        if (!check) pt_set_dock_icon(app);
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
#ifndef PT_SNOW_BRIDGE
        screen.contentAspectRatio = rect.size;
#endif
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
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_OPTICS)
        [view installMetalPresenter];
#endif
#ifdef PT_SNOW_BRIDGE
        if (!check && getenv("PT_XNU_VERBOSE") && !strcmp(getenv("PT_XNU_VERBOSE"),"0")) {
            bootSpinner=[[NSProgressIndicator alloc] initWithFrame:
                NSMakeRect(NSMidX(view.bounds)-16,NSMidY(view.bounds)-16,32,32)];
            bootSpinner.autoresizingMask=NSViewMinXMargin|NSViewMaxXMargin|NSViewMinYMargin|NSViewMaxYMargin;
            bootSpinner.style=NSProgressIndicatorStyleSpinning;
            bootSpinner.appearance=[NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
            [view addSubview:bootSpinner];
            [bootSpinner startAnimation:nil];
        }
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
#if defined(PT_SNOW_MEDIA) && defined(PT_SNOW_BRIDGE)
            view.insertImage=^(NSString *path) { [delegate insertPath:path]; };
            [view registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
#endif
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
            [delegate followHostSleep];
            // Behind other windows the machine still runs, and plays sound.
            static id<NSObject> awake;
            awake=[NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                                                                reason:@"Snow Leopard is running"];
            (void)awake;
            [screen makeKeyAndOrderFront:nil];
            [app activateIgnoringOtherApps:YES];
            dispatch_async(dispatch_get_main_queue(), ^{ pt_set_dock_icon(app); });
        }
        dispatch_group_t worker = dispatch_group_create();
        __block int status = 0;
        dispatch_group_async(worker,dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
            status = pt_xnu_run(argc,argv);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (check) {
                    // Keep the specific boot error if no frame was ever produced.
                    if (!status && (!hasPixels || !view.image || view.image.size.width!=XNU_FB_WIDTH ||
                                    view.image.size.height!=XNU_FB_HEIGHT)) status=6;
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
        pt_xnu_sleep(false);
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
