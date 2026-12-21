// SPDX-License-Identifier: GPL-2.0-or-later
// Exercise the native menu targets offscreen, with a private pasteboard and no VM or audio device.
#define PT_XNU_PRIMARY 1
#define PT_SNOW_BRIDGE 1
#define main snow_viewer_main
#include "xnu-window.m"
#undef main
#include <assert.h>
static float gain;
static bool paused;
const PtPanelMode *xnu_panel;
bool xnu_select_panel(const char *mode) { (void)mode; return false; }
int pt_xnu_run(int argc,char **argv) { (void)argc; (void)argv; abort(); }
void pt_xnu_pause(bool pause) { paused=pause; }
static bool resets;
void pt_xnu_reset(void) { resets=true; }
void pt_audio_set_gain(float g) { gain=g; }
static bool installing;
bool pt_xnu_desktop(void) { return true; }
int pt_xnu_install_tools(void) { return 0; }
bool pt_xnu_typing(void) { return installing; }
static NSEvent *modifier(unsigned code, NSEventModifierFlags flags)
{
    return [NSEvent keyEventWithType:NSEventTypeFlagsChanged location:NSZeroPoint modifierFlags:flags
        timestamp:0 windowNumber:0 context:nil characters:@"" charactersIgnoringModifiers:@""
        isARepeat:NO keyCode:code];
}
static NSEvent *pointerEvent(NSEventType type, CGFloat y)
{
    return [NSEvent mouseEventWithType:type location:NSMakePoint(200,y) modifierFlags:0
        timestamp:0 windowNumber:0 context:nil eventNumber:1 clickCount:1 pressure:1];
}
@interface ClipboardView : GuestView
@property(nonatomic,strong) NSPasteboard *fixture;
@end
@implementation ClipboardView
- (NSPasteboard *)sharingPasteboard { return _fixture; }
- (BOOL)autoClipboardEnabled { return self.enabled; }
@end

static SBRegs pollClipboard(void)
{
    return sb_call((SBRegs){SB_MAGIC+SB_POLL,0,1,0});
}
static void replyClipboard(unsigned kind,const char *text)
{
    SBRegs job=pollClipboard();
    assert(job.d==kind && strlen(text)<=8);
    if (kind==SB_GET) {
        uint32_t words[2]={0};
        memcpy(words,text,strlen(text));
        assert(sb_call((SBRegs){SB_MAGIC+SB_SIZE,job.b,(unsigned)strlen(text),0}).a);
        assert(sb_call((SBRegs){SB_MAGIC+SB_WRITE,job.b,words[0],words[1]}).a);
    } else {
        SBRegs bytes=sb_call((SBRegs){SB_MAGIC+SB_READ,job.b,0,0});
        uint32_t words[]={bytes.c,bytes.d};
        assert(bytes.a && job.c==strlen(text) && !memcmp(words,text,job.c));
    }
    assert(sb_call((SBRegs){SB_MAGIC+SB_DONE,job.b,0,0}).a);
}
static void finishClipboard(GuestView *v)
{
    for (int i=0;i<100 && v.transferActive && !pollClipboard().d;i++)
        [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    assert(!v.transferActive || pollClipboard().d);
}
static void checkClipboard(void)
{
    ClipboardView *v=[ClipboardView new];
    NSPasteboard *pb=v.fixture=[NSPasteboard pasteboardWithUniqueName];
    v.enabled=YES;
    sb_enable();
    pollClipboard();
    [pb clearContents];
    assert([pb setString:@"Mac" forType:NSPasteboardTypeString]);
    [v syncClipboard:YES];
    replyClipboard(SB_SEND,"Mac");
    finishClipboard(v);
    [v syncClipboard:NO];
    replyClipboard(SB_GET,"guest");
    finishClipboard(v);
    assert([[pb stringForType:NSPasteboardTypeString] isEqual:@"guest"]);
    // A newer focus event supersedes a guest read, even with the same change count.
    [v syncClipboard:YES];
    [v syncClipboard:NO];
    [v syncClipboard:YES];
    replyClipboard(SB_GET,"stale");
    finishClipboard(v);
    assert([[pb stringForType:NSPasteboardTypeString] isEqual:@"guest"]);
    assert(!v.transferActive);
    // The new Mac copy should reach the guest when a read is still in flight.
    [v syncClipboard:NO];
    [pb clearContents];
    assert([pb setString:@"New" forType:NSPasteboardTypeString]);
    [v syncClipboard:YES];
    replyClipboard(SB_GET,"older");
    finishClipboard(v);
    replyClipboard(SB_SEND,"New");
    finishClipboard(v);
    assert([[pb stringForType:NSPasteboardTypeString] isEqual:@"New"]);
    [v syncClipboard:NO];
    v.enabled=NO;
    replyClipboard(SB_GET,"late");
    finishClipboard(v);
    assert([[pb stringForType:NSPasteboardTypeString] isEqual:@"New"]);
    v.enabled=YES;
    [pb clearContents];
    NSData *file=[NSData dataWithBytes:"data" length:4];
    NSString *format=@"org.ptolemy.test.nontext";
    assert([pb setData:file forType:format]);
    [v syncClipboard:YES];
    replyClipboard(SB_GET,"before");
    finishClipboard(v);
    [v syncClipboard:NO];
    replyClipboard(SB_GET,"before");
    finishClipboard(v);
    assert([[pb dataForType:format] isEqual:file]);
    [v syncClipboard:YES];
    [v syncClipboard:NO];
    replyClipboard(SB_GET,"after");
    finishClipboard(v);
    assert([[pb stringForType:NSPasteboardTypeString] isEqual:@"after"]);
    [v syncClipboard:YES];
    [pb clearContents];
    assert([pb setString:@"newer" forType:NSPasteboardTypeString]);
    [v syncClipboard:NO];
    assert(!v.transferActive && [[pb stringForType:NSPasteboardTypeString] isEqual:@"newer"]);
    [pb releaseGlobally];
    puts("PASS non-text clipboard survives an unchanged guest and accepts a fresh guest copy");
    puts("PASS private clipboard round trip, superseded reads, queued focus and disabling sync");
}
int main(void)
{
    @autoreleasepool {
        [NSApplication.sharedApplication setActivationPolicy:NSApplicationActivationPolicyProhibited];
        setenv("PT_SNOW_TOOLS","fixture",1);
        checkClipboard();
        ConsoleDelegate *controller=[ConsoleDelegate new];
        view=[[GuestView alloc] initWithFrame:NSMakeRect(0,0,900,700)];
        view.image=[[NSImage alloc] initWithSize:NSMakeSize(800,600)];
        [controller installWindowMenu];
        NSMenu *machine=[NSApp.mainMenu itemWithTitle:@"Machine"].submenu;
        NSMenu *display=[NSApp.mainMenu itemWithTitle:@"View"].submenu;
        NSMenu *audio=[display itemWithTitle:@"Sound"].submenu;
        assert([machine itemWithTitle:@"Shut Down…"] && audio.numberOfItems==5);
        assert([machine itemWithTitle:@"Restart…"] && [machine itemWithTitle:@"Force Restart…"] &&
               [machine itemWithTitle:@"Force Power Off…"]);
        NSMenu *modes=[display itemWithTitle:@"Desktop Resolution"].submenu;
        assert(modes && snow_nearest_mode(0,1280,720)==-1);
        unsigned mask=(1u<<2)|(1u<<9);
        assert(snow_nearest_mode(mask,1279,720)==2 && snow_nearest_mode(mask,1599,900)==9);
        sb_call((SBRegs){SB_MAGIC+SB_POLL,0,1,SB_CHUNK|mask});
        assert([view validateMenuItem:[modes itemWithTag:2]] && ![view validateMenuItem:[modes itemWithTag:3]]);
        [view setDesktopMode:[modes itemWithTag:2]];
        SBRegs job=pollClipboard();
        assert(job.d==SB_DISPLAY && job.c==4);
        assert(sb_call((SBRegs){SB_MAGIC+SB_READ,job.b,0,0}).c==((1280u<<16)|720));
        assert(sb_call((SBRegs){SB_MAGIC+SB_DONE,job.b,0,0}).a);
        finishClipboard(view);
        [controller performWindowCommand:@"quit-shutdown"];
        job=pollClipboard();
        assert(job.d==SB_SHUTDOWN && !resets && !atomic_load(&closing));
        assert(sb_call((SBRegs){SB_MAGIC+SB_DONE,job.b,0,0}).a);
        finishClipboard(view);
        puts("PASS live mode selection, guest capability filtering and graceful quit request");
        [controller sound:[audio itemWithTitle:@"Volume 25%"]];
        assert(gain==0.25f);
        [controller windowAction:[machine itemWithTitle:@"Pause"]];
        assert(paused && !gain && [machine itemWithTitle:@"Resume"]);
        [controller performWindowCommand:@"mute"];
        [controller performWindowCommand:@"pause"];
        assert(!paused && !gain);
        [controller performWindowCommand:@"mute"];
        assert(gain==0.25f);
        [controller scaling:[display itemWithTitle:@"Stretch"]];
        assert(NSEqualRects(view.imageRect,view.bounds));
        [controller scaling:[display itemWithTitle:@"Fit"]];
        assert(NSHeight(view.imageRect)==675 && NSMinY(view.imageRect)==12.5);
        [controller scaling:[display itemWithTitle:@"Integer Scale"]];
        assert(view.scaleMode==XNU_INTEGER);
        XnuViewport v=xnu_viewport(XNU_INTEGER,1250,950,800,600,2);
        assert(v.width==1200 && v.height==900);
        v=xnu_viewport(XNU_INTEGER,300,200,800,600,2);
        assert(v.height==200 && v.width<300);
        NSMenuItem *capture=[display itemWithTitle:@"Capture Mouse"];
        assert(capture.target==view && [capture.keyEquivalent isEqual:@"g"]);
        [view toggleCapture:capture]; // No active window, must refuse.
        assert(!view.captured);
        assert([display itemWithTitle:@"Capture Mouse Automatically"].target==view && view.captureItem==capture);
        pt_xnu_cursor(false);
        [view autoCaptureTick]; // Offscreen and inactive: never eligible.
        assert(!view.captured);
        pt_xnu_cursor(true);
        const uint64_t ms=1000000;
        XnuAutoCapture a={0};
        xnu_auto_cursor(&a,false,1000*ms); // typing hides the cursor
        assert(!xnu_auto_decide(&a,false,false,true,5000*ms));
        for (unsigned i=0;i<20;i++) xnu_auto_moved(&a,5000*ms+i*ms); // a quick flick before the guest reacts
        assert(!xnu_auto_decide(&a,false,false,true,5030*ms));
        xnu_auto_cursor(&a,true,5040*ms); // and the guest shows it again
        assert(!xnu_auto_decide(&a,false,false,true,9000*ms));
        xnu_auto_cursor(&a,false,10000*ms); // a game hides it and keeps it hidden
        for (unsigned i=0;i<20;i++) xnu_auto_moved(&a,10100*ms+i*10*ms);
        assert(!xnu_auto_decide(&a,false,false,true,10450*ms)); // too soon after it was hidden
        assert(!xnu_auto_decide(&a,false,false,false,10800*ms)); // pointer elsewhere
        assert(xnu_auto_decide(&a,false,false,true,10800*ms)==XNU_AUTO_CAPTURE);
        assert(!xnu_auto_decide(&a,true,true,true,20000*ms));
        xnu_auto_released(&a); // Control-Option while the game still hides it
        assert(!xnu_auto_decide(&a,false,false,true,30000*ms));
        xnu_auto_cursor(&a,true,31000*ms);
        assert(!xnu_auto_decide(&a,true,true,true,31100*ms)); // a brief flash is not a release
        assert(xnu_auto_decide(&a,true,true,true,31250*ms)==XNU_AUTO_RELEASE);
        assert(!xnu_auto_decide(&a,true,false,true,40000*ms)); // a capture the user asked for stays
        xnu_auto_cursor(&a,false,41000*ms);
        for (unsigned i=0;i<8;i++) xnu_auto_moved(&a,41100*ms+i*100*ms);
        assert(xnu_auto_decide(&a,false,false,true,42000*ms)==XNU_AUTO_CAPTURE); // declined ended with the cursor's return
        puts("PASS automatic capture: typing and quick motion ignored, sustained hidden motion captures, return releases");
        // Whole multiples and reductions are left to plain scaling.
        assert(!snow_upscale_wanted(1024,768,2048,1536) && !snow_upscale_wanted(1024,768,1024,768) &&
               !snow_upscale_wanted(1024,768,800,600) && !snow_upscale_wanted(0,0,10,10) &&
               snow_upscale_wanted(1024,768,1600,1200) && snow_upscale_wanted(1600,900,3024,1701));
        SnowUpscaler *fx=[SnowUpscaler new];
        NSMutableData *white=[NSMutableData dataWithLength:320*240*4];
        memset(white.mutableBytes,0xff,white.length);
        IOSurfaceRef first=[fx scale:white width:320 height:240 outputWidth:500 outputHeight:375];
        if (first) {
            assert(IOSurfaceGetWidth(first)==500 && IOSurfaceGetHeight(first)==375);
            IOSurfaceLock(first,kIOSurfaceLockReadOnly,NULL);
            const uint8_t *row=(const uint8_t *)IOSurfaceGetBaseAddress(first)+187*IOSurfaceGetBytesPerRow(first)+250*4;
            assert(row[0]>=0xf0 && row[1]>=0xf0 && row[2]>=0xf0); // a white guest stays white
            IOSurfaceUnlock(first,kIOSurfaceLockReadOnly,NULL);
            IOSurfaceRef second=[fx scale:white width:320 height:240 outputWidth:500 outputHeight:375];
            assert(second && second!=first); // the layer always gets a different surface
            assert([fx scale:white width:320 height:240 outputWidth:700 outputHeight:525]); // a resized window
            puts("PASS MetalFX upscaling: fractional sizes only, white stays white, alternating surfaces, resize");
        } else puts("SKIP MetalFX upscaling: no scaler on this Mac");
        PtHid devices[3];
        for (unsigned i=0;i<3;i++) pt_hid_init(devices+i,i);
        pt_xnu_input(devices);
        [view relativeX:0.75 y:-0.75];
        [view relativeX:0.75 y:-1.5];
        PtHid *mouse=devices+PT_HID_MOUSE;
        assert(mouse->count==1 && mouse->events[mouse->head].x==1 && mouse->events[mouse->head].y==-2);
        assert(!devices[PT_HID_TABLET].count);
        [view releaseGuestInput];
        [view relativeX:0.5 y:-0.75];
        assert(!mouse->events[mouse->head].x && !mouse->events[mouse->head].y);
        PtHid *keyboard=devices+PT_HID_KEYBOARD,*tablet=devices+PT_HID_TABLET;
        const unsigned codes[][2]={{0x3b,0x3e},{0x38,0x3c},{0x3a,0x3d},{0x37,0x36}};
        const NSEventModifierFlags flags[]={NSEventModifierFlagControl,NSEventModifierFlagShift,
                                            NSEventModifierFlagOption,NSEventModifierFlagCommand};
        // Clear any physical modifiers held by the host running this test.
        [view flagsChanged:modifier(codes[0][0],0)];
        for (unsigned i=0;i<4;i++) {
            [view flagsChanged:modifier(codes[i][0],flags[i])];
            [view flagsChanged:modifier(codes[i][1],flags[i])];
            assert(keyboard->down[224+i] && keyboard->down[228+i]);
            [view flagsChanged:modifier(codes[i][0],flags[i])];
            assert(!keyboard->down[224+i] && keyboard->down[228+i]);
            [view flagsChanged:modifier(codes[i][1],0)];
            assert(!keyboard->down[224+i] && !keyboard->down[228+i]);
            // If the first up event was lost, the last one clears both sides.
            [view flagsChanged:modifier(codes[i][1],flags[i])];
            [view flagsChanged:modifier(codes[i][0],flags[i])];
            [view flagsChanged:modifier(codes[i][0],0)];
            assert(!keyboard->down[224+i] && !keyboard->down[228+i]);
        }
        puts("PASS overlapping left and right Control, Shift, Option and Command releases");
        view.scaleMode=XNU_FIT;
        assert(NSMinY(view.imageRect)>1);
        installing=true;
        [view mouseDown:pointerEvent(NSEventTypeLeftMouseDown,350)];
        [view sendUsage:4 pressed:YES];
        assert(!tablet->buttons && !keyboard->down[4]);
        installing=false;
        [view mouseDown:pointerEvent(NSEventTypeLeftMouseDown,1)];
        assert(!tablet->buttons);
        [view mouseDragged:pointerEvent(NSEventTypeLeftMouseDragged,350)];
        [view mouseUp:pointerEvent(NSEventTypeLeftMouseUp,350)];
        assert(!tablet->buttons);
        [view rightMouseDown:pointerEvent(NSEventTypeRightMouseDown,350)];
        assert(tablet->buttons==2);
        [view rightMouseDragged:pointerEvent(NSEventTypeRightMouseDragged,1)];
        assert(tablet->buttons==2);
        [view rightMouseUp:pointerEvent(NSEventTypeRightMouseUp,1)];
        assert(!tablet->buttons);
        [view otherMouseDown:pointerEvent(NSEventTypeOtherMouseDown,350)];
        assert(tablet->buttons==4);
        [view otherMouseUp:pointerEvent(NSEventTypeOtherMouseUp,350)];
        assert(!tablet->buttons);
        puts("PASS ignore clicks in margins and finish guest drags beyond the viewport");
        pt_xnu_input(NULL);
        for (unsigned i=0;i<3;i++) pt_hid_destroy(devices+i);
        NSURL *file=[NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString]];
        NSData *packet=[NSData dataWithBytes:"\0a\0b" length:4];
        assert([view writeExport:packet to:file error:NULL]);
        assert(![view writeExport:[NSData dataWithBytes:"\0x" length:2] to:file error:NULL]);
        assert([[NSData dataWithContentsOfURL:file] isEqual:[NSData dataWithBytes:"a\0b" length:3]]);
        assert([NSFileManager.defaultManager removeItemAtURL:file error:NULL]);
        puts("PASS binary export to host and refusal to overwrite existing file");
        puts("PASS relative mouse routing, fractional motion, release and inactive capture refusal");
        puts("PASS Snow Leopard menus, mute and pause volume restoration, fit, stretch and Retina integer scale");
    }
}
