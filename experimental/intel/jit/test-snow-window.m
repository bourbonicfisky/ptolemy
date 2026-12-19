// SPDX-License-Identifier: GPL-2.0-or-later
// Exercise the native menu targets offscreen, with no VM, pasteboard or audio device.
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
int main(void)
{
    @autoreleasepool {
        [NSApplication.sharedApplication setActivationPolicy:NSApplicationActivationPolicyProhibited];
        setenv("PT_SNOW_TOOLS","fixture",1);
        ConsoleDelegate *controller=[ConsoleDelegate new];
        view=[[GuestView alloc] initWithFrame:NSMakeRect(0,0,900,700)];
        view.image=[[NSImage alloc] initWithSize:NSMakeSize(800,600)];
        [controller installWindowMenu];
        NSMenu *machine=[NSApp.mainMenu itemWithTitle:@"Machine"].submenu;
        NSMenu *display=[NSApp.mainMenu itemWithTitle:@"View"].submenu;
        NSMenu *audio=[display itemWithTitle:@"Sound"].submenu;
        assert([machine itemWithTitle:@"Shut Down…"] && audio.numberOfItems==5);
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
