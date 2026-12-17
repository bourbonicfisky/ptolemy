// SPDX-License-Identifier: GPL-2.0-or-later
// Run from Terminal in a disposable Snow Leopard desktop session.
#import <Cocoa/Cocoa.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <unistd.h>

static mach_timebase_info_data_t timebase;

static double elapsed(uint64_t start) {
    return (mach_absolute_time() - start) * (double)timebase.numer / timebase.denom / 1e6;
}

static NSAppleScript *script(NSString *source) {
    NSDictionary *error = nil;
    NSAppleScript *s = [[[NSAppleScript alloc] initWithSource:source] autorelease];
    if (![s compileAndReturnError:&error]) {
        NSLog(@"AppleScript compile failed %@", error);
        return nil;
    }
    return s;
}

static int run(NSAppleScript *s) {
    NSDictionary *error = nil;
    NSAppleEventDescriptor *value = [s executeAndReturnError:&error];
    if (!value) {
        NSLog(@"Apple event failed %@", error);
        return -1;
    }
    return [value int32Value];
}

static BOOL textEditRunning(void) {
    return [[NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.TextEdit"] count] != 0;
}

static BOOL stopEditor(NSAppleScript *quit) {
    if (run(quit) != 1) return NO;
    for (int j = 0; j < 200; ++j) {
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
        if (!textEditRunning()) return YES;
    }
    fputs("Timed out waiting for TextEdit to quit.\n", stderr);
    return NO;
}

int main(void) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    if (!getuid() || mach_timebase_info(&timebase) != KERN_SUCCESS) {
        fputs("Run from a logged-in user desktop.\n", stderr);
        return 1;
    }
    [NSApplication sharedApplication];
    NSAppleScript *list = script(@"tell application \"Finder\" to return count of "
                                  "(get name of every item of folder (path to applications folder))");
    if (!list) return 1;
    int count = run(list);
    if (count < 1) return 1;
    printf("Finder /Applications (%d items), guest ms per list\n", count);
    for (int i = 0; i < 5; i++) {
        uint64_t start = mach_absolute_time();
        for (int j = 0; j < 5; j++)
            if (run(list) != count) return 1;
        printf("%.2f ", elapsed(start) / 5);
        fflush(stdout);
    }
    puts("");
    if (textEditRunning()) {
        fputs("TextEdit already running. Quit it before testing.\n", stderr);
        return 1;
    }
    NSAppleScript *open = script(@"tell application \"TextEdit\"\n"
                                  "activate\nif (count documents) is 0 then make new document\n"
                                  "repeat 200 times\nif (count of windows) > 0 then return 1\n"
                                  "delay 0.05\nend repeat\nend tell\nreturn 0");
    NSAppleScript *quit = script(@"tell application \"TextEdit\" to quit\nreturn 1");
    if (!open || !quit) return 1;
    // Loading the scripting dictionary can itself start TextEdit on 10.6.
    if (textEditRunning() && !stopEditor(quit)) return 1;
    puts("TextEdit launch to window count, guest ms (first then 4 repeats)");
    for (int i = 0; i < 5; ++i) {
        uint64_t start = mach_absolute_time();
        if (run(open) != 1) {
            fputs("TextEdit did not report a window.\n", stderr);
            return 1;
        }
        printf("%.2f ", elapsed(start));
        fflush(stdout);
        if (!stopEditor(quit)) return 1;
    }
    puts("PASS");
    [pool drain];
    return 0;
}
