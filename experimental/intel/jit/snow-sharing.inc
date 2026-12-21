// SPDX-License-Identifier: GPL-2.0-or-later
// Included in GuestView. All pasteboard operations run on the AppKit thread.
- (BOOL)transferActive { return sharingBusy; }
- (void)sharingNotice:(NSString *)message
{
    NSAlert *alert=[NSAlert new];
    alert.messageText=@"Snow Leopard Sharing";
    alert.informativeText=message;
    [alert beginSheetModalForWindow:self.window completionHandler:nil];
}
- (void)sharingHelp:(id)sender
{
    [self sharingNotice:@"Sharing tools install automatically after login. To repair them, open Login.command on PTTOOLS. With the tools running, copied text follows you between the Mac and Snow Leopard. Drop files or folders onto the window. Keep the total under 16 GiB in saved sessions or 2 GiB in temporary sessions. Multiple items arrive together in a new Desktop folder. Hidden children are skipped."];
}
// Type the installer into the guest. Only the user can tell whether Finder
// is in front there, so ask.
- (void)installTools:(id)sender
{
    if (guestPaused || sharingBusy || self.window.attachedSheet) { NSBeep(); return; }
    if (sb_status() && sb_wide()) { [self sharingNotice:@"The sharing tools are already up to date and running in Snow Leopard."]; return; }
    NSAlert *alert=[NSAlert new];
    alert.messageText=@"Install the sharing tools in Snow Leopard?";
    alert.informativeText=@"Ptolemy uses the guest keyboard to open Login.command on PTTOOLS in Finder. Log in first, bring the Finder to the front in Snow Leopard, and leave the keyboard alone until “Sharing ready” appears.";
    [alert addButtonWithTitle:@"Install"];
    [alert addButtonWithTitle:@"Cancel"];
    [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response!=NSAlertFirstButtonReturn) return;
        int e=pt_xnu_install_tools();
        if (e) [self sharingNotice:e==EAGAIN ? @"Snow Leopard has not finished starting. Try again when the desktop is ready." :
            @"Ptolemy is already typing in Snow Leopard."];
        else self.window.subtitle=@"Installing sharing tools…";
    }];
}
// Copied text follows the user, as on the PowerPC machines: to the guest
// when its window becomes the key window, back when it stops being that.
// Quiet: a failure here never interrupts the user.
- (void)toggleClipboard:(NSMenuItem *)sender
{
    BOOL on=![NSUserDefaults.standardUserDefaults boolForKey:@"SnowAutoClipboard"];
    [NSUserDefaults.standardUserDefaults setBool:on forKey:@"SnowAutoClipboard"];
    sender.state=on ? NSControlStateValueOn : NSControlStateValueOff;
    clipboardGeneration++;
    clipboardAligned=clipboardPending=NO;
    clipboardBaseline=nil;
    if (on && self.window.keyWindow) [self syncClipboard:YES];
}
- (NSPasteboard *)sharingPasteboard { return NSPasteboard.generalPasteboard; }
- (BOOL)autoClipboardEnabled
{
    return getenv("PT_SNOW_TOOLS") && [NSUserDefaults.standardUserDefaults boolForKey:@"SnowAutoClipboard"];
}
// Only apply a guest reply to the focus interval and Mac clipboard it
// was requested for. If a transfer is busy, keep the latest focus event.
- (void)flushClipboard
{
    if (!clipboardPending || sharingBusy) return;
    clipboardPending=NO;
    if (guestPaused || ![self autoClipboardEnabled] || !sb_status()) return;
    NSPasteboard *pb=[self sharingPasteboard];
    NSInteger change=clipboardRequested;
    if (pb.changeCount!=change) return;
    BOOL entering=clipboardFocused;
    NSUInteger generation=clipboardGeneration;
    NSData *text=nil;
    if (entering) {
        if (clipboardAligned && change==clipboardChange) return;
        clipboardAligned=NO;
        text=[[pb stringForType:NSPasteboardTypeString] dataUsingEncoding:NSUTF8StringEncoding];
        if (pb.changeCount!=change) return;
        // A file, an image or oversized text cannot go to the guest. Take
        // a baseline so an unchanged guest clipboard cannot erase it on exit.
        if (!text.length || text.length>SB_TEXT_MAX) text=nil;
    } else if (!clipboardAligned || change!=clipboardChange) return;
    if (!sb_begin(text ? SB_SEND : SB_GET,text.bytes,(unsigned)text.length)) return;
    sharingBusy=YES;
    NSTimeInterval deadline=NSProcessInfo.processInfo.systemUptime+10;
    [NSTimer scheduledTimerWithTimeInterval:0.1 repeats:YES block:^(NSTimer *timer) {
        void *raw; unsigned size;
        int result=sb_finish(&raw,&size);
        if (!result && NSProcessInfo.processInfo.systemUptime<deadline) return;
        [timer invalidate];
        self->sharingBusy=NO;
        if (!result) sb_cancel();
        if (result>0 && [self autoClipboardEnabled] && !guestPaused &&
            generation==self->clipboardGeneration && pb.changeCount==change) {
            NSString *guest=text ? nil : [[NSString alloc] initWithBytes:raw length:size encoding:NSUTF8StringEncoding];
            if (entering) {
                self->clipboardAligned=text || guest;
                self->clipboardChange=change;
                self->clipboardBaseline=guest;
            } else if (guest.length && ![guest isEqualToString:self->clipboardBaseline] &&
                       ![guest isEqualToString:[pb stringForType:NSPasteboardTypeString]] &&
                       pb.changeCount==change) {
                [pb clearContents];
                self->clipboardAligned=[pb setString:guest forType:NSPasteboardTypeString];
                self->clipboardChange=pb.changeCount;
                self->clipboardBaseline=nil;
            }
        }
        free(raw);
        [self flushClipboard];
    }];
}
- (void)syncClipboard:(BOOL)toGuest
{
    clipboardGeneration++;
    clipboardFocused=toGuest;
    clipboardPending=NO;
    if (![self autoClipboardEnabled] || guestPaused || !sb_status()) return;
    clipboardRequested=[self sharingPasteboard].changeCount;
    clipboardPending=YES;
    [self flushClipboard];
}
- (BOOL)writeExport:(NSData *)payload to:(NSURL *)target error:(NSError **)error
{
    if (!payload.length) return NO;
    // Retain payload through the write, without a second multi-GB allocation.
    NSData *body=[[NSData alloc] initWithBytesNoCopy:(uint8_t *)payload.bytes+1 length:payload.length-1
        deallocator:^(void *p,NSUInteger n) { (void)p; (void)n; (void)payload.length; }];
    return [body writeToURL:target options:NSDataWritingWithoutOverwriting error:error];
}
- (void)saveExport:(NSData *)payload request:(NSData *)request
{
    NSString *path=[[NSString alloc] initWithData:request encoding:NSUTF8StringEncoding];
    NSString *leaf=path.lastPathComponent;
    if (!payload.length || !leaf.length || [leaf hasPrefix:@"."] ||
        [leaf containsString:@"/"] || [leaf containsString:@":"] || *(const uint8_t *)payload.bytes>1) {
        [self sharingNotice:@"Invalid export. Nothing was saved."];
        return;
    }
    if (*(const uint8_t *)payload.bytes) leaf=[leaf stringByAppendingString:@".zip"];
    NSOpenPanel *panel=NSOpenPanel.openPanel;
    panel.canChooseFiles=NO;
    panel.canChooseDirectories=YES;
    panel.canCreateDirectories=YES;
    panel.prompt=@"Save Here";
    panel.message=[NSString stringWithFormat:@"Choose a folder for %@. Existing files will be left untouched.",leaf];
    sharingBusy=YES;
    [panel beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response!=NSModalResponseOK || !panel.URL) { self->sharingBusy=NO; return; }
        NSURL *target=[panel.URL URLByAppendingPathComponent:leaf];
        self.window.subtitle=@"Saving to Mac…";
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY,0), ^{
            NSError *error=nil;
            BOOL saved=[self writeExport:payload to:target error:&error];
            dispatch_async(dispatch_get_main_queue(), ^{
                self->sharingBusy=NO;
                self.window.subtitle=saved ? @"Saved to Mac" : @"";
                if (!saved) [self sharingNotice:error.localizedDescription ?: @"Couldn’t save this item."];
            });
        });
    }];
}
- (void)exportFile:(id)sender
{
    if (guestPaused || sharingBusy || self.window.attachedSheet) { NSBeep(); return; }
    if (!sb_status()) { [self sharingHelp:nil]; return; }
    NSAlert *alert=[NSAlert new];
    alert.messageText=@"Get Files from Snow Leopard";
    alert.informativeText=@"Enter a guest file or folder path. Folders arrive as ZIP archives. The transfer must be under 2 GiB.";
    NSTextField *field=[[NSTextField alloc] initWithFrame:NSMakeRect(0,0,420,24)];
    field.stringValue=@"~/Desktop/";
    alert.accessoryView=field;
    alert.window.initialFirstResponder=field;
    [alert addButtonWithTitle:@"Get Item"];
    [alert addButtonWithTitle:@"Cancel"];
    [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response!=NSAlertFirstButtonReturn) return;
        NSString *path=field.stringValue;
        NSData *data=[path dataUsingEncoding:NSUTF8StringEncoding];
        if (!data.length || data.length>SB_PATH_MAX || !([path hasPrefix:@"~/"] || [path hasPrefix:@"/"]) ||
            [path.lastPathComponent hasPrefix:@"."] || [path.lastPathComponent containsString:@":"] ||
            [path.lastPathComponent isEqual:@"/"]) {
            [self sharingNotice:@"Enter a path such as ~/Desktop/Notes.txt."];
            return;
        }
        [self sendPayload:data kind:SB_EXPORT];
    }];
}
- (BOOL)sendPayload:(NSData *)data kind:(unsigned)kind
{
    if (guestPaused) { NSBeep(); return NO; }
    if (!sb_status()) {
        [self sharingHelp:nil];
        return NO;
    }
    if ((kind==SB_TREE && data.length>SB_MAX && !sb_wide()) ||
        ((kind==SB_DISPLAY || kind==SB_RESTART || (kind==SB_TREE && data.length>=(128u<<20))) && !sb_updated())) {
        [self sharingNotice:@"Update Sharing Tools by opening Login.command on PTTOOLS in Snow Leopard."];
        return NO;
    }
    if (sharingBusy || (kind==SB_TREE ? !sb_tree(data.bytes,data.length) :
                        !sb_begin(kind,data.bytes,(unsigned)data.length))) {
        [self sharingNotice:@"Another transfer is still in progress."];
        return NO;
    }
    sharingBusy=YES;
    if (kind==SB_TREE) outgoingTree=data;
    NSInteger change=kind==SB_GET ? NSPasteboard.generalPasteboard.changeCount : 0;
    BOOL files=kind==SB_TREE || kind==SB_EXPORT;
    __block unsigned previous=0;
    __block NSTimeInterval deadline=NSProcessInfo.processInfo.systemUptime+(files ? 300 : 60);
    self.window.subtitle=kind==SB_SHUTDOWN ? @"Requesting shutdown…" :
        kind==SB_RESTART ? @"Requesting restart…" : kind==SB_DISPLAY ? @"Resizing desktop…" : @"Transferring…";
    [NSTimer scheduledTimerWithTimeInterval:0.1 repeats:YES block:^(NSTimer *timer) {
        void *raw; unsigned size;
        int result=sb_finish(&raw,&size);
        if (!result && NSProcessInfo.processInfo.systemUptime<deadline) {
            if (files) {
                unsigned progress=sb_progress();
                if (progress!=previous) deadline=NSProcessInfo.processInfo.systemUptime+300;
                previous=progress;
                self.window.subtitle=kind==SB_EXPORT ? [NSString stringWithFormat:@"Receiving files… %u%%",progress] :
                    progress<100 ? [NSString stringWithFormat:@"Sending files… %u%%",progress] : @"Saving to guest Desktop…";
            }
            return;
        }
        [timer invalidate];
        self->sharingBusy=NO;
        self.window.subtitle=@"";
        if (!result) sb_cancel();
        self->outgoingTree=nil;
        if (kind==SB_DISPLAY) {
            if (result<=0) self.window.subtitle=@"Mode unavailable • Scaling the current desktop";
        } else if (kind==SB_SHUTDOWN || kind==SB_RESTART) {
            if (result<=0) [self sharingNotice:@"The guest didn’t confirm the request. Use its Apple menu or update the tools with Login.command on PTTOOLS."];
        } else if (!result) {
            [self sharingNotice:@"Transfer timed out. In Snow Leopard, open PTTOOLS, double-click Start.command and try again."];
        } else if (kind==SB_EXPORT) {
            if (result<0) [self sharingNotice:@"Check the guest path and transfer size. For older tools, run Login.command in PTTOOLS again."];
            else {
                NSData *payload=[NSData dataWithBytesNoCopy:raw length:size freeWhenDone:YES];
                raw=NULL;
                [self saveExport:payload request:data];
            }
        } else if (result<0) {
            [self sharingNotice:kind>=SB_FILE ? @"Couldn’t copy to the guest Desktop. Check for a duplicate name or full guest disk. If upgrading, run Login.command again." : @"Couldn’t transfer plain text. Copy some text and try again."];
        } else if (kind==SB_GET) {
            NSString *text=[[NSString alloc] initWithBytes:raw length:size encoding:NSUTF8StringEncoding];
            NSPasteboard *pb=NSPasteboard.generalPasteboard;
            if (!text || pb.changeCount!=change) {
                [self sharingNotice:@"Invalid text or the Mac clipboard changed. Nothing was replaced."];
            } else {
                [pb clearContents];
                if ([pb setString:text forType:NSPasteboardTypeString]) self.window.subtitle=@"Copied to Mac clipboard";
                else [self sharingNotice:@"Couldn’t write the Mac clipboard."];
            }
        } else self.window.subtitle=kind>=SB_FILE ? @"Copied to guest Desktop" : @"Ready to paste in Snow Leopard";
        free(raw);
    }];
    return YES;
}
- (void)sendText:(id)sender
{
    NSData *text=[[NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString] dataUsingEncoding:NSUTF8StringEncoding];
    if (!text || text.length>SB_TEXT_MAX) {
        [self sharingNotice:@"Copy plain text up to 1 MiB on the Mac first."];
        return;
    }
    [self sendPayload:text kind:SB_SEND];
}
- (void)getText:(id)sender { [self sendPayload:nil kind:SB_GET]; }
- (NSArray<NSURL *> *)dropURLs:(id<NSDraggingInfo>)info
{
    return [info.draggingPasteboard readObjectsForClasses:@[NSURL.class]
        options:@{NSPasteboardURLReadingFileURLsOnlyKey:@YES}];
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info
{
    return !guestPaused && !sharingBusy && [self dropURLs:info].count ? NSDragOperationCopy : NSDragOperationNone;
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info { return [self draggingEntered:info]; }
- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)info { return [self draggingEntered:info]!=NSDragOperationNone; }
- (BOOL)sendFileURLs:(NSArray<NSURL *> *)urls
{
    if (guestPaused || !urls.count || sharingBusy || !getenv("PT_SNOW_TOOLS")) return NO;
    if (!sb_status()) { [self sharingHelp:nil]; return NO; }
    sharingBusy=YES;
    self.window.subtitle=@"Preparing files…";
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        BOOL saved=getenv("PT_XNU_OVERLAY")!=NULL;
        NSData *payload=packDrop(urls,saved ? SB_TREE_MAX : SB_MAX);
        dispatch_async(dispatch_get_main_queue(), ^{
            self->sharingBusy=NO;
            self.window.subtitle=@"";
            if (!payload && !saved) [self sharingNotice:@"Choose readable files or folders under 2 GiB total. Use a saved session for DVD-sized transfers."];
            else if (!payload) [self sharingNotice:@"Check free space on your Mac and choose readable files or folders under 16 GiB total. Links, apps, hidden selections and names with colons are unsupported."];
            else [self sendPayload:payload kind:SB_TREE];
        });
    });
    return YES;
}
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info
{
    return [self sendFileURLs:[self dropURLs:info]];
}
- (void)chooseFiles:(id)sender
{
    if (guestPaused) { NSBeep(); return; }
    if (self.window.attachedSheet || !getenv("PT_SNOW_TOOLS")) return;
    if (sharingBusy) { [self sharingNotice:@"Another transfer is still in progress."]; return; }
    if (!sb_status()) { [self sharingHelp:nil]; return; }
    // Pick files locally. Launcher notifications never grant access to paths.
    NSOpenPanel *panel=NSOpenPanel.openPanel;
    panel.allowsMultipleSelection=YES;
    panel.canChooseDirectories=YES;
    panel.canChooseFiles=YES;
    panel.resolvesAliases=NO;
    panel.prompt=@"Send";
    panel.message=getenv("PT_XNU_OVERLAY") ? @"Send files or folders under 16 GiB total to the Snow Leopard Desktop." :
        @"Send files or folders under 2 GiB total. Use a saved session for larger transfers.";
    [panel beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response==NSModalResponseOK && self.window && ![self sendFileURLs:panel.URLs] && self->sharingBusy)
            [self sharingNotice:@"Another transfer is still in progress."];
    }];
}
- (void)installSharing
{
    [self registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
    NSMenu *bar=[NSMenu new];
    NSMenuItem *app=[bar addItemWithTitle:@"Ptolemy" action:nil keyEquivalent:@""];
    app.submenu=[NSMenu new];
    [app.submenu addItemWithTitle:@"Quit Ptolemy Viewer" action:@selector(terminate:) keyEquivalent:@""];
    NSMenuItem *sharing=[bar addItemWithTitle:@"Sharing" action:nil keyEquivalent:@""];
    NSMenu *menu=[[NSMenu alloc] initWithTitle:@"Sharing"];
    sharing.submenu=menu;
    [menu addItemWithTitle:@"Send Files to the Machine…" action:@selector(chooseFiles:) keyEquivalent:@""].target=self;
    [menu addItemWithTitle:@"Get Files from the Machine…" action:@selector(exportFile:) keyEquivalent:@""].target=self;
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:@"Send Mac Clipboard to Snow Leopard" action:@selector(sendText:) keyEquivalent:@""].target=self;
    [menu addItemWithTitle:@"Copy Snow Leopard Clipboard to Mac" action:@selector(getText:) keyEquivalent:@""].target=self;
    [NSUserDefaults.standardUserDefaults registerDefaults:@{@"SnowAutoClipboard":@YES}];
    NSMenuItem *clipboard=[menu addItemWithTitle:@"Share Clipboard Automatically" action:@selector(toggleClipboard:) keyEquivalent:@""];
    clipboard.target=self;
    clipboard.state=[NSUserDefaults.standardUserDefaults boolForKey:@"SnowAutoClipboard"] ? NSControlStateValueOn : NSControlStateValueOff;
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:@"Install Sharing Tools in Snow Leopard…" action:@selector(installTools:) keyEquivalent:@""].target=self;
    [menu addItemWithTitle:@"How to Start Sharing…" action:@selector(sharingHelp:) keyEquivalent:@""].target=self;
    NSApp.mainMenu=bar;
    __block int previous=-1;
    [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer *timer) {
        if (!self.window) { [timer invalidate]; return; }
        if (guestPaused) { previous=-1; return; }
        int state=sb_status();
        if (state && !sb_wide()) state=3;
        if (!state && !pt_xnu_desktop()) state=4;
        if (!state && pt_xnu_typing()) state=5;
        [self flushClipboard];
        if (self->sharingBusy || state==previous) return;
        previous=state;
        self.window.subtitle=state==3 ? @"Update available • Sharing → Install Sharing Tools in Snow Leopard" :
            state==2 ? @"Sharing ready" :
            state==1 ? @"Sharing ready • Idle sleep prevention unavailable" :
            state==4 ? @"Waiting for desktop…" :
            state==5 ? @"Installing sharing tools…" :
                       @"Sharing tools not running • Sharing → Install Sharing Tools in Snow Leopard";
        if (!state || state>3) {
            self->clipboardAligned=NO;
            self->clipboardBaseline=nil;
        } else if (self.window.keyWindow) [self syncClipboard:YES];
    }];
}
