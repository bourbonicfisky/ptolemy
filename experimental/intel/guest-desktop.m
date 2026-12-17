// SPDX-License-Identifier: GPL-2.0-or-later
// Guest-side AppKit transaction latency.
// Frame coalescing means these timings are not a display refresh measurement.
#import <Cocoa/Cocoa.h>
#include <mach/mach_time.h>
#include <stdio.h>

int main(void) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSApp finishLaunching];
    mach_timebase_info_data_t tb;
    if (mach_timebase_info(&tb) != KERN_SUCCESS) return 1;
    NSWindow *windows[2];
    for (int i = 0; i < 2; i++) {
        windows[i] = [[NSWindow alloc] initWithContentRect:NSMakeRect(160+120*i, 220, 360, 216)
            styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
        [windows[i] setTitle:@"Ptolemy desktop test"];
        [windows[i] setBackgroundColor:i ? [NSColor blueColor] : [NSColor orangeColor]];
        [windows[i] orderFrontRegardless];
        [windows[i] display];
        if (![windows[i] isVisible]) return 1;
    }
    printf("AppKit ms per move + resize + redraw (24 per batch)\n");
    NSWindow *front = windows[1];
    for (int batch = -1; batch < 5; ++batch) {
        NSAutoreleasePool *inner = [[NSAutoreleasePool alloc] init];
        uint64_t start = mach_absolute_time();
        for (int j = 0; j < 24; j++) {
            int x = j < 12 ? j : 24-j;
            NSRect r = NSMakeRect(192 + 16*x, 200 + 4*x, 320 + 8*x, 244 + 2*x);
            [front setFrame:r display:YES];
            [front flushWindow];
            if (!NSEqualRects([front frame], r)) return 1;
        }
        double ms = (mach_absolute_time()-start)*(double)tb.numer/tb.denom/1e6/24;
        if (batch >= 0) {
            printf("%.3f ", ms);
            fflush(stdout);
        }
        [inner drain];
    }
    [front orderOut:nil];
    [windows[0] orderOut:nil];
    puts("PASS");
    [pool drain];
    return 0;
}
