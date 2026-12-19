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
    [self sharingNotice:@"In PTTOOLS, open Login.command once for automatic sharing, Start.command for this session, or Clear.command to remove automatic sharing. Paste normally after sending text. Drop files or folders under 128 MiB total onto the window. Multiple items arrive together in a new Desktop folder. Hidden children are skipped."];
}
- (BOOL)writeExport:(NSData *)payload to:(NSURL *)target error:(NSError **)error
{
    if (!payload.length) return NO;
    NSData *body=[payload subdataWithRange:NSMakeRange(1,payload.length-1)];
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
    alert.informativeText=@"Enter a guest file or folder path. Folders arrive as ZIP archives. The transfer must be under 128 MiB.";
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
    if (sharingBusy || !sb_begin(kind,data.bytes,(unsigned)data.length)) {
        [self sharingNotice:@"Another transfer is still in progress."];
        return NO;
    }
    sharingBusy=YES;
    NSInteger change=kind==SB_GET ? NSPasteboard.generalPasteboard.changeCount : 0;
    NSTimeInterval deadline=NSProcessInfo.processInfo.systemUptime+((kind==SB_TREE || kind==SB_EXPORT) ? 300 : 60);
    self.window.subtitle=kind==SB_SHUTDOWN ? @"Requesting shutdown…" : @"Transferring…";
    [NSTimer scheduledTimerWithTimeInterval:0.1 repeats:YES block:^(NSTimer *timer) {
        void *raw; unsigned size;
        int result=sb_finish(&raw,&size);
        if (!result && NSProcessInfo.processInfo.systemUptime<deadline) {
            if (kind==SB_TREE) {
                unsigned progress=sb_progress();
                self.window.subtitle=progress<100 ? [NSString stringWithFormat:@"Sending files… %u%%",progress] :
                    @"Saving to guest Desktop…";
            }
            return;
        }
        [timer invalidate];
        self->sharingBusy=NO;
        self.window.subtitle=@"";
        if (kind==SB_SHUTDOWN) {
            if (!result) sb_cancel();
            if (result<=0) [self sharingNotice:@"Shutdown wasn’t confirmed. Use the guest Apple menu. If you installed older tools, run Login.command in PTTOOLS again."];
        } else if (!result) {
            sb_cancel();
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
        NSData *payload=packDrop(urls);
        dispatch_async(dispatch_get_main_queue(), ^{
            self->sharingBusy=NO;
            self.window.subtitle=@"";
            if (!payload) [self sharingNotice:@"Choose readable files or folders under 128 MiB total. Links, apps, hidden selections and names with colons are unsupported."];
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
    panel.message=@"Send files or folders under 128 MiB total to the Snow Leopard Desktop.";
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
    [menu addItemWithTitle:@"How to Start Sharing…" action:@selector(sharingHelp:) keyEquivalent:@""].target=self;
    NSApp.mainMenu=bar;
    __block int previous=-1;
    [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer *timer) {
        if (!self.window) { [timer invalidate]; return; }
        if (guestPaused) { previous=-1; return; }
        int state=sb_status();
        if (self->sharingBusy || state==previous) return;
        previous=state;
        self.window.subtitle=state==2 ? @"Sharing ready" :
            state==1 ? @"Sharing ready • Idle sleep prevention unavailable" :
                       @"Open PTTOOLS → Login.command or Start.command in Snow Leopard";
    }];
}
