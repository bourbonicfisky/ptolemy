// Optional, per-user Snow Leopard login item. Only run from the guest tools disc.
#import <Cocoa/Cocoa.h>
#import <CoreServices/CoreServices.h>
#include <unistd.h>

static void message(NSString *title, NSString *detail) {
    NSAlert *alert = [[[NSAlert alloc] init] autorelease];
    [alert setMessageText:title];
    [alert setInformativeText:detail];
    [alert addButtonWithTitle:@"OK"];
    [NSApp activateIgnoringOtherApps:YES];
    [alert runModal];
}

static void install(void) {
    NSString *disc = [[[NSBundle mainBundle] bundlePath] stringByDeletingLastPathComponent];
    if (geteuid() == 0 || ![disc isEqualToString:@"/Volumes/PTCLIP"] ||
        floor(NSAppKitVersionNumber) != 1038) {
        message(@"Open this in Snow Leopard", @"Use the PTCLIP disc from your regular Snow Leopard account.");
        return;
    }
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *folder = [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"];
    NSString *app = @"Ptolemy Clipboard.app";
    NSString *target = [folder stringByAppendingPathComponent:app];
    NSError *error = nil;
    if (![fm createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:&error]) {
        message(@"Could not create Applications", [error localizedDescription]);
        return;
    }
    NSString *source = [disc stringByAppendingPathComponent:app];
    if (![fm fileExistsAtPath:target]) {
        if (![fm copyItemAtPath:source toPath:target error:&error]) {
            message(@"Could not install Ptolemy Clipboard", [error localizedDescription]);
            return;
        }
    } else if (![fm contentsEqualAtPath:source andPath:target]) {
        message(@"Ptolemy Clipboard already exists", @"Move the older copy out of your Applications folder before installing this version.");
        return;
    }
    LSSharedFileListRef list = LSSharedFileListCreate(NULL, kLSSharedFileListSessionLoginItems, NULL);
    NSURL *url = [NSURL fileURLWithPath:target];
    BOOL added = NO;
    if (list) {
        CFArrayRef items = LSSharedFileListCopySnapshot(list, NULL);
        for (id item in (NSArray *)items) {
            CFURLRef existing = NULL;
            if (!LSSharedFileListItemResolve((LSSharedFileListItemRef)item,
                    kLSSharedFileListNoUserInteraction | kLSSharedFileListDoNotMountVolumes,
                    &existing, NULL) && existing) {
                added = [[(NSURL *)existing path] isEqualToString:target];
                CFRelease(existing);
                if (added) break;
            }
        }
        if (items) CFRelease(items);
        if (!added) {
            LSSharedFileListItemRef entry = LSSharedFileListInsertItemURL(list, kLSSharedFileListItemLast,
                NULL, NULL, (CFURLRef)url, NULL, NULL);
            if (entry) { added = YES; CFRelease(entry); }
        }
        CFRelease(list);
    }
    if (!added) {
        message(@"Could not add the login item", @"Add Ptolemy Clipboard from your Applications folder in Accounts → Login Items.");
        return;
    }
    [[NSWorkspace sharedWorkspace] openFile:target];
    message(@"Sharing enabled at login", @"Ptolemy Clipboard is in your Applications folder. Remove it from Accounts → Login Items to stop automatic startup.");
}

int main(void) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSApp finishLaunching];
    install();
    [pool drain];
    return 0;
}
