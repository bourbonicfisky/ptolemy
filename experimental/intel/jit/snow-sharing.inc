// SPDX-License-Identifier: GPL-2.0-or-later
// Included in GuestView. All pasteboard operations run on the AppKit thread.
- (BOOL)transferActive { return (sharingBusy && activeTransferIsUser) || dropQueue.count || updateDownload; }
- (void)cancelAutoClipboard
{
    pasteDeadline=0;
    clipboardSending=clipboardPending=NO;
    clipboardGeneration++;
    if (autoClipboardTimer) {
        [autoClipboardTimer invalidate];
        autoClipboardTimer=nil;
        sb_cancel();
        sharingBusy=NO;
        activeTransferIsUser=NO;
    }
}
- (void)sharingNotice:(NSString *)message
{
    NSAlert *alert=[NSAlert new];
    alert.messageText=PTL(@"Snow Leopard Sharing");
    alert.informativeText=message;
    [alert beginSheetModalForWindow:self.window completionHandler:nil];
}
- (void)sharingHelp:(id)sender
{
    [self sharingNotice:PTL(@"Sharing tools install automatically after login. To repair them, open Login.command on PTTOOLS. With the tools running, copied text follows you between the Mac and Snow Leopard. Drop files or folders onto the window. Keep the total under 16 GiB in saved sessions or 2 GiB in temporary sessions. Multiple items arrive together in a new Desktop folder. Hidden children are skipped.")];
}
// Type the installer into the guest. Only the user can tell whether Finder
// is in front there, so ask.
- (void)installTools:(id)sender
{
    if (guestPaused || [self transferActive] || self.window.attachedSheet) { NSBeep(); return; }
    int helper=sb_helper();
    if (helper==2 && sb_wide() && sb_system()) { [self sharingNotice:PTL(@"The sharing tools are already up to date and running in Snow Leopard.")]; return; }
    // A helper that can replace itself needs no keyboard and no Finder.
    if (helper>=3) {
        if (helper==3 && !sb_upgrade()) NSBeep();
        else self.window.subtitle=PTL(@"Installing sharing tools…");
        return;
    }
    NSAlert *alert=[NSAlert new];
    alert.messageText=PTL(@"Install the sharing tools in Snow Leopard?");
    alert.informativeText=PTL(@"Ptolemy uses the guest keyboard to open Login.command on PTTOOLS in Finder. Log in first, bring the Finder to the front in Snow Leopard, and leave the keyboard alone until “Sharing ready” appears.");
    [alert addButtonWithTitle:PTL(@"Install")];
    [alert addButtonWithTitle:PTL(@"Cancel")];
    [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response!=NSAlertFirstButtonReturn) return;
        int e=pt_xnu_install_tools();
        if (e) [self sharingNotice:e==EAGAIN ? PTL(@"Snow Leopard has not finished starting. Try again when the desktop is ready.") :
            PTL(@"Ptolemy is already typing in Snow Leopard.")];
        else self.window.subtitle=PTL(@"Installing sharing tools…");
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
    [self cancelAutoClipboard];
    clipboardAligned=NO;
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
    clipboardSending=text!=nil;
    activeTransferIsUser=NO;
    NSTimeInterval deadline=NSProcessInfo.processInfo.systemUptime+10;
    autoClipboardTimer=[NSTimer scheduledTimerWithTimeInterval:0.02 repeats:YES block:^(NSTimer *timer) {
        void *raw; unsigned size;
        int result=sb_finish(&raw,&size);
        if (!result && NSProcessInfo.processInfo.systemUptime<deadline) return;
        [timer invalidate];
        self->autoClipboardTimer=nil;
        self->clipboardSending=NO;
        NSTimeInterval paste=self->pasteDeadline;
        self->pasteDeadline=0;
        self->sharingBusy=NO;
        self->activeTransferIsUser=NO;
        if (!result) sb_cancel();
        if (result>0 && [self autoClipboardEnabled] && !guestPaused &&
            pb.changeCount==change && (entering || generation==self->clipboardGeneration)) {
            NSString *guest=text ? nil : [[NSString alloc] initWithBytes:raw length:size encoding:NSUTF8StringEncoding];
            if (entering) {
                // A fast switch away can queue an exit before this acknowledgement.
                // Record the baseline, but only the current focus can trigger a paste.
                self->clipboardAligned=text || guest;
                self->clipboardChange=change;
                self->clipboardBaseline=guest;
                if (text && paste && paste>=NSProcessInfo.processInfo.systemUptime &&
                    generation==self->clipboardGeneration && self->clipboardFocused && !pt_xnu_typing())
                    [self deliverClipboardPaste];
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
    if (![self autoClipboardEnabled] || guestPaused || !sb_status()) {
        [self cancelAutoClipboard];
        return;
    }
    NSInteger change=[self sharingPasteboard].changeCount;
    // Key-window and pointer entry often arrive together. Do not supersede
    // a send already in progress for the same pasteboard revision.
    if (toGuest && clipboardFocused && change==clipboardRequested &&
        (clipboardPending || autoClipboardTimer || (clipboardAligned && change==clipboardChange))) return;
    pasteDeadline=0;
    clipboardGeneration++;
    clipboardFocused=toGuest;
    clipboardRequested=change;
    clipboardPending=YES;
    [self flushClipboard];
}
// A fast Command-V can beat the helper's poll. Wait only for a text send,
// never block the AppKit thread or hold a shortcut across a focus change.
- (BOOL)deferClipboardPaste
{
    if (guestPaused || ![self autoClipboardEnabled] || !sb_status()) return NO;
    if (autoClipboardTimer && (clipboardPending || !clipboardFocused ||
        clipboardRequested!=[self sharingPasteboard].changeCount)) [self cancelAutoClipboard];
    [self syncClipboard:YES];
    if (!clipboardSending) return NO;
    pasteDeadline=NSProcessInfo.processInfo.systemUptime+1;
    return YES;
}
- (void)deliverClipboardPaste
{
    // Command may have been released before the acknowledgement. Preserve
    // either held Command key and never reinterpret this as another shortcut.
    if (modifiers[0] || modifiers[1] || modifiers[2] || modifiers[4] || modifiers[5] || modifiers[6]) return;
    BOOL command=modifiers[3] || modifiers[7];
    if (!command) [self sendUsage:227 pressed:YES];
    [self sendUsage:0x19 pressed:YES];
    [self sendUsage:0x19 pressed:NO];
    if (!command) [self sendUsage:227 pressed:NO];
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
        [self sharingNotice:PTL(@"Invalid export. Nothing was saved.")];
        return;
    }
    if (*(const uint8_t *)payload.bytes) leaf=[leaf stringByAppendingString:@".zip"];
    NSOpenPanel *panel=NSOpenPanel.openPanel;
    panel.canChooseFiles=NO;
    panel.canChooseDirectories=YES;
    panel.canCreateDirectories=YES;
    panel.prompt=PTL(@"Save Here");
    panel.message=[NSString stringWithFormat:PTL(@"Choose a folder for %@. Existing files will be left untouched."),leaf];
    sharingBusy=YES;
    activeTransferIsUser=YES;
    [panel beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response!=NSModalResponseOK || !panel.URL) { self->sharingBusy=NO; self->activeTransferIsUser=NO; [self startNextDrop]; return; }
        NSURL *target=[panel.URL URLByAppendingPathComponent:leaf];
        self.window.subtitle=PTL(@"Saving to Mac…");
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY,0), ^{
            NSError *error=nil;
            BOOL saved=[self writeExport:payload to:target error:&error];
            dispatch_async(dispatch_get_main_queue(), ^{
                self->sharingBusy=NO;
                self->activeTransferIsUser=NO;
                self.window.subtitle=saved ? PTL(@"Saved to Mac") : @"";
                if (!saved) [self sharingNotice:error.localizedDescription ?: PTL(@"Couldn’t save this item.")];
                [self startNextDrop];
            });
        });
    }];
}
// With a helper that can say, start from what is selected in the guest's
// Finder: select there, choose the command here, press Return.
- (void)exportFile:(id)sender
{
    if (guestPaused || [self transferActive] || self.window.attachedSheet) { NSBeep(); return; }
    if (!sb_status()) { [self sharingHelp:nil]; return; }
    if (!(sb_features()&SB_F_PICK)) { [self exportPrompt:nil]; return; }
    [self cancelAutoClipboard];
    if (sharingBusy || !sb_begin(SB_PICK,NULL,0)) { [self exportPrompt:nil]; return; }
    sharingBusy=YES;
    activeTransferIsUser=NO;
    NSTimeInterval deadline=NSProcessInfo.processInfo.systemUptime+3;
    [NSTimer scheduledTimerWithTimeInterval:0.05 repeats:YES block:^(NSTimer *timer) {
        void *raw; unsigned size;
        int result=sb_finish(&raw,&size);
        if (!result && NSProcessInfo.processInfo.systemUptime<deadline) return;
        [timer invalidate];
        if (!result) sb_cancel();
        self->sharingBusy=NO;
        NSString *all=result>0 && size ? [[NSString alloc] initWithBytes:raw length:size encoding:NSUTF8StringEncoding] : nil;
        free(raw);
        NSString *first=[all componentsSeparatedByString:@"\n"].firstObject;
        while (first.length>1 && [first hasSuffix:@"/"]) first=[first substringToIndex:first.length-1];
        if (!self.window || self.window.attachedSheet || guestPaused) return;
        [self exportPrompt:first.length>1 && [first hasPrefix:@"/"] ? first : nil];
    }];
}
- (void)exportPrompt:(NSString *)selected
{
    NSAlert *alert=[NSAlert new];
    alert.messageText=PTL(@"Get Files from Snow Leopard");
    alert.informativeText=PTL(@"Enter a guest file or folder path. Folders arrive as ZIP archives. The transfer must be under 2 GiB.");
    NSTextField *field=[[NSTextField alloc] initWithFrame:NSMakeRect(0,0,420,24)];
    field.stringValue=selected ?: @"~/Desktop/";
    alert.accessoryView=field;
    alert.window.initialFirstResponder=field;
    [alert addButtonWithTitle:PTL(@"Get Item")];
    [alert addButtonWithTitle:PTL(@"Cancel")];
    [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response!=NSAlertFirstButtonReturn) return;
        NSString *path=field.stringValue;
        NSData *data=[path dataUsingEncoding:NSUTF8StringEncoding];
        if (!data.length || data.length>SB_PATH_MAX || !([path hasPrefix:@"~/"] || [path hasPrefix:@"/"]) ||
            [path.lastPathComponent hasPrefix:@"."] || [path.lastPathComponent containsString:@":"] ||
            [path.lastPathComponent isEqual:@"/"]) {
            [self sharingNotice:PTL(@"Enter a path such as ~/Desktop/Notes.txt.")];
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
        [self sharingNotice:PTL(@"Update Sharing Tools by opening Login.command on PTTOOLS in Snow Leopard.")];
        return NO;
    }
    [self cancelAutoClipboard];
    if (sharingBusy || (kind==SB_TREE ? !sb_tree(data.bytes,data.length) :
                        !sb_begin(kind,data.bytes,(unsigned)data.length))) {
        [self sharingNotice:PTL(@"Another transfer is still in progress.")];
        return NO;
    }
    sharingBusy=YES;
    activeTransferIsUser=(kind==SB_TREE || kind==SB_EXPORT);
    if (kind==SB_TREE) outgoingTree=data;
    NSInteger change=kind==SB_GET ? NSPasteboard.generalPasteboard.changeCount : 0;
    BOOL files=kind==SB_TREE || kind==SB_EXPORT;
    __block unsigned previous=0;
    __block NSTimeInterval deadline=NSProcessInfo.processInfo.systemUptime+(files ? 300 : 60);
    self.window.subtitle=kind==SB_SHUTDOWN ? PTL(@"Requesting shutdown…") :
        kind==SB_RESTART ? PTL(@"Requesting restart…") : kind==SB_DISPLAY ? PTL(@"Resizing desktop…") : PTL(@"Transferring…");
    NSTimer *timerForJob=[NSTimer scheduledTimerWithTimeInterval:0.1 repeats:YES block:^(NSTimer *timer) {
        void *raw; unsigned size;
        int result=sb_finish(&raw,&size);
        if (!result && NSProcessInfo.processInfo.systemUptime<deadline) {
            if (files) {
                unsigned progress=sb_progress();
                if (progress!=previous) deadline=NSProcessInfo.processInfo.systemUptime+300;
                previous=progress;
                self.window.subtitle=kind==SB_EXPORT ? [NSString stringWithFormat:PTL(@"Receiving files… %u%%"),progress] :
                    progress<100 ? [NSString stringWithFormat:PTL(@"Sending files… %u%%"),progress] : PTL(@"Saving to guest Desktop…");
            }
            return;
        }
        [timer invalidate];
        self->sharingBusy=NO;
        self->activeTransferIsUser=NO;
        self.window.subtitle=@"";
        if (!result) sb_cancel();
        if (files) self->fileTimer=nil;
        self->outgoingTree=nil;
        if (kind==SB_DISPLAY) {
            if (result<=0) self.window.subtitle=PTL(@"Mode unavailable • Scaling the current desktop");
        } else if (kind==SB_SHUTDOWN || kind==SB_RESTART) {
            if (result<=0) [self chord:@[@102]];
        } else if (!result) {
            [self sharingNotice:PTL(@"Transfer timed out. In Snow Leopard, open PTTOOLS, double-click Start.command and try again.")];
        } else if (kind==SB_EXPORT) {
            if (result<0) [self sharingNotice:PTL(@"Check the guest path and transfer size. For older tools, run Login.command in PTTOOLS again.")];
            else {
                NSData *payload=[NSData dataWithBytesNoCopy:raw length:size freeWhenDone:YES];
                raw=NULL;
                [self saveExport:payload request:data];
            }
        } else if (result<0) {
            [self sharingNotice:kind>=SB_FILE ? PTL(@"Couldn’t copy to the guest Desktop. Check for a duplicate name or full guest disk. If upgrading, run Login.command again.") : PTL(@"Couldn’t transfer plain text. Copy some text and try again.")];
        } else if (kind==SB_GET) {
            NSString *text=[[NSString alloc] initWithBytes:raw length:size encoding:NSUTF8StringEncoding];
            NSPasteboard *pb=NSPasteboard.generalPasteboard;
            if (!text.length || pb.changeCount!=change) {
                [self sharingNotice:PTL(@"Invalid text or the Mac clipboard changed. Nothing was replaced.")];
            } else {
                [pb clearContents];
                if ([pb setString:text forType:NSPasteboardTypeString]) self.window.subtitle=PTL(@"Copied to Mac clipboard");
                else [self sharingNotice:PTL(@"Couldn’t write the Mac clipboard.")];
            }
        } else self.window.subtitle=kind>=SB_FILE ? PTL(@"Copied to guest Desktop") : PTL(@"Ready to paste in Snow Leopard");
        free(raw);
        [self startNextDrop];
        [self flushClipboard];
    }];
    if (files) fileTimer=timerForJob;
    return YES;
}
- (void)sendText:(id)sender
{
    NSData *text=[[NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString] dataUsingEncoding:NSUTF8StringEncoding];
    if (!text || text.length>SB_TEXT_MAX) {
        [self sharingNotice:PTL(@"Copy plain text up to 1 MiB on the Mac first.")];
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
- (BOOL)isDiskDrop:(NSArray<NSURL *> *)urls
{
    return self.insertImage && urls.count==1 && urls.firstObject.isFileURL &&
        [@[@"dmg",@"img",@"iso",@"toast",@"cdr",@"sparseimage",@"sparsebundle"]
            containsObject:urls.firstObject.pathExtension.lowercaseString];
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info
{
    if (guestPaused || atomic_load(&closing)) return NSDragOperationNone;
    NSArray *urls=[self dropURLs:info];
    return urls.count && (getenv("PT_SNOW_TOOLS") || [self isDiskDrop:urls]) ? NSDragOperationCopy : NSDragOperationNone;
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info { return [self draggingEntered:info]; }
- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)info { return [self draggingEntered:info]!=NSDragOperationNone; }
- (void)cancelTransfers:(id)sender
{
    [dropQueue removeAllObjects];
    [updateDownload cancel];
    updateDownload=nil;
    if (packing || fileTimer) {
        [packing cancel];
        packing=nil;
        if (fileTimer) {
            [fileTimer invalidate];
            fileTimer=nil;
            sb_cancel();
            outgoingTree=nil;
        }
        sharingBusy=activeTransferIsUser=NO;
    }
    self.window.subtitle=PTL(@"Transfer cancelled");
    [self flushClipboard];
}
- (void)startNextDrop
{
    if (!dropQueue.count || guestPaused || atomic_load(&closing) || self.window.attachedSheet) return;
    if (sharingBusy && !autoClipboardTimer) return;
    [self cancelAutoClipboard];
    NSArray *urls=dropQueue.firstObject;
    [dropQueue removeObjectAtIndex:0];
    NSProgress *operation=[NSProgress progressWithTotalUnitCount:-1];
    packing=operation;
    sharingBusy=activeTransferIsUser=YES;
    self.window.subtitle=PTL(@"Preparing files…");
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        BOOL saved=getenv("PT_XNU_OVERLAY")!=NULL;
        NSData *payload=packDropOperation(urls,saved ? SB_TREE_MAX : SB_MAX,operation,sb_features());
        dispatch_async(dispatch_get_main_queue(), ^{
            // A cancelled worker must never clear the next transfer's state.
            if (self->packing!=operation) return;
            self->packing=nil;
            self->sharingBusy=self->activeTransferIsUser=NO;
            self.window.subtitle=@"";
            if (atomic_load(&closing)) return;
            if (!payload && !saved) [self sharingNotice:PTL(@"Choose readable files or folders under 2 GiB total. Use a saved session for DVD-sized transfers.")];
            else if (!payload) [self sharingNotice:PTL(@"Check free space on your Mac and choose readable files or folders under 16 GiB total. Links, hidden selections and names with colons are unsupported.")];
            else [self sendPayload:payload kind:SB_TREE];
        });
    });
}
- (BOOL)sendFileURLs:(NSArray<NSURL *> *)urls
{
    if (guestPaused || !urls.count || atomic_load(&closing) || !getenv("PT_SNOW_TOOLS")) return NO;
    if (!sb_status() && ![self transferActive]) { [self sharingHelp:nil]; return NO; }
    if (!dropQueue) dropQueue=[NSMutableArray array];
    [dropQueue addObject:[urls copy]];
    [self startNextDrop];
    return YES;
}
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info
{
    NSArray<NSURL *> *urls=[self dropURLs:info];
    if (![self isDiskDrop:urls]) return [self sendFileURLs:urls];
    if (self.window.attachedSheet || guestPaused) return NO;
    NSString *path=urls.firstObject.path;
    if (!getenv("PT_SNOW_TOOLS") || !sb_status()) { self.insertImage(path); return YES; }
    NSAlert *a=[NSAlert new];
    a.messageText=[NSString stringWithFormat:PTL(@"Insert “%@” as a disk?"),path.lastPathComponent];
    a.informativeText=PTL(@"Insert a read-only disk or copy the image file to the Snow Leopard desktop.");
    [a addButtonWithTitle:PTL(@"Insert")];
    [a addButtonWithTitle:PTL(@"Copy File")];
    [a addButtonWithTitle:PTL(@"Cancel")];
    [a beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response==NSAlertFirstButtonReturn) self.insertImage(path);
        else if (response==NSAlertSecondButtonReturn) [self sendFileURLs:urls];
    }];
    return YES;
}
- (void)chooseFiles:(id)sender
{
    if (guestPaused) { NSBeep(); return; }
    if (self.window.attachedSheet || !getenv("PT_SNOW_TOOLS")) return;
    if (!sb_status()) { [self sharingHelp:nil]; return; }
    // Pick files locally. Launcher notifications never grant access to paths.
    NSOpenPanel *panel=NSOpenPanel.openPanel;
    panel.allowsMultipleSelection=YES;
    panel.canChooseDirectories=YES;
    panel.canChooseFiles=YES;
    panel.resolvesAliases=NO;
    panel.prompt=PTL(@"Send");
    panel.message=getenv("PT_XNU_OVERLAY") ? PTL(@"Send files or folders under 16 GiB total to the Snow Leopard Desktop.") :
        PTL(@"Send files or folders under 2 GiB total. Use a saved session for larger transfers.");
    [panel beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response==NSModalResponseOK && self.window && ![self sendFileURLs:panel.URLs] && self->sharingBusy)
            [self sharingNotice:PTL(@"Another transfer is still in progress.")];
    }];
}
// Only the fixed Apple download from support.apple.com/106449 is offered.
// No guest-provided URL, file name, destination or installation command.
- (void)downloadUpdate:(id)sender
{
    if (updateDownload || guestPaused || self.window.attachedSheet) return;
    offeredUpdate=YES;
    if (!sb_status()) { [self sharingHelp:nil]; return; }
    if (sb_system()==9) { [self sharingNotice:PTL(@"Snow Leopard 10.6.8 is already installed.")]; return; }
    NSAlert *alert=[NSAlert new];
    alert.messageText=PTL(@"Download the Snow Leopard 10.6.8 Combo Update?");
    alert.informativeText=PTL(@"For 10.6 through 10.6.7. Your Mac will download 1.09 GB from Apple to Downloads and copy the disk image to the guest desktop. Open it there to install the update.");
    [alert addButtonWithTitle:PTL(@"Download")];
    [alert addButtonWithTitle:PTL(@"Later")];
    if (!sender) [alert addButtonWithTitle:PTL(@"Do Not Ask Again")];
    [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
        if (response==NSAlertThirdButtonReturn)
            [NSUserDefaults.standardUserDefaults setBool:YES forKey:@"SnowDeclined1068"];
        if (response!=NSAlertFirstButtonReturn || atomic_load(&closing)) return;
        NSURL *apple=[NSURL URLWithString:@"https://updates.cdn-apple.com/2019/cert/041-98151-20191017-dd149ff4-aa3a-4b37-8737-f3741b94d9f9/MacOSXUpdCombo10.6.8.dmg"];
        NSURLSession *session=[NSURLSession sessionWithConfiguration:NSURLSessionConfiguration.ephemeralSessionConfiguration
            delegate:nil delegateQueue:NSOperationQueue.mainQueue];
        __block __weak NSURLSessionDownloadTask *token;
        self->updateDownload=[session downloadTaskWithURL:apple completionHandler:^(NSURL *file,NSURLResponse *reply,NSError *error) {
            if (!token || self->updateDownload!=token || atomic_load(&closing)) return;
            self->updateDownload=nil;
            self.window.subtitle=@"";
            NSFileManager *fm=NSFileManager.defaultManager;
            NSURL *dir=[fm URLsForDirectory:NSDownloadsDirectory inDomains:NSUserDomainMask].firstObject;
            NSURL *target=[dir URLByAppendingPathComponent:apple.lastPathComponent];
            NSNumber *size=nil;
            if (!file || error || ![reply isKindOfClass:NSHTTPURLResponse.class] ||
                ((NSHTTPURLResponse *)reply).statusCode!=200 || ![reply.URL isEqual:apple] ||
                ![file getResourceValue:&size forKey:NSURLFileSizeKey error:NULL] || size.longLongValue!=1087734040LL ||
                !target || ![fm moveItemAtURL:file toURL:target error:&error]) {
                [self sharingNotice:error.localizedDescription ?: PTL(@"Couldn’t verify the Apple download. No image was sent.")];
                return;
            }
            if (![self sendFileURLs:@[target]]) self.window.subtitle=PTL(@"Update saved to Downloads");
        }];
        token=self->updateDownload;
        [self->updateDownload resume];
        [session finishTasksAndInvalidate];
    }];
}
- (void)installSharing
{
    [self registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
    NSMenu *bar=[NSMenu new];
    NSMenuItem *app=[bar addItemWithTitle:@"Ptolemy" action:nil keyEquivalent:@""];
    app.submenu=[NSMenu new];
    [app.submenu addItemWithTitle:PTL(@"Quit Ptolemy Viewer") action:@selector(terminate:) keyEquivalent:@""];
    NSMenuItem *sharing=[bar addItemWithTitle:PTL(@"Sharing") action:nil keyEquivalent:@""];
    NSMenu *menu=[[NSMenu alloc] initWithTitle:PTL(@"Sharing")];
    sharing.submenu=menu;
    [menu addItemWithTitle:PTL(@"Send Files to the Machine…") action:@selector(chooseFiles:) keyEquivalent:@""].target=self;
    [menu addItemWithTitle:PTL(@"Get Files from the Machine…") action:@selector(exportFile:) keyEquivalent:@""].target=self;
    [menu addItemWithTitle:PTL(@"Cancel All Transfers") action:@selector(cancelTransfers:) keyEquivalent:@""].target=self;
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:PTL(@"Send Mac Clipboard to Snow Leopard") action:@selector(sendText:) keyEquivalent:@""].target=self;
    [menu addItemWithTitle:PTL(@"Copy Snow Leopard Clipboard to Mac") action:@selector(getText:) keyEquivalent:@""].target=self;
    [NSUserDefaults.standardUserDefaults registerDefaults:@{@"SnowAutoClipboard":@YES}];
    NSMenuItem *clipboard=[menu addItemWithTitle:PTL(@"Share Clipboard Automatically") action:@selector(toggleClipboard:) keyEquivalent:@""];
    clipboard.target=self;
    clipboard.state=[NSUserDefaults.standardUserDefaults boolForKey:@"SnowAutoClipboard"] ? NSControlStateValueOn : NSControlStateValueOff;
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:PTL(@"Snow Leopard 10.6.8 Update…") action:@selector(downloadUpdate:) keyEquivalent:@""].target=self;
    [menu addItemWithTitle:PTL(@"Install Sharing Tools in Snow Leopard…") action:@selector(installTools:) keyEquivalent:@""].target=self;
    [menu addItemWithTitle:PTL(@"How to Start Sharing…") action:@selector(sharingHelp:) keyEquivalent:@""].target=self;
    NSApp.mainMenu=bar;
    __block int previous=-1;
    [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer *timer) {
        if (!self.window) { [timer invalidate]; return; }
        if (guestPaused) { previous=-1; return; }
        [self startNextDrop];
        int state=sb_status();
        int helper=sb_helper();
        if (state && helper==4) state=5;
        else if (state && (!sb_wide() || !sb_system() || helper==1 || helper==3)) state=3;
        if (self->updateDownload && !self->sharingBusy) {
            self.window.subtitle=[NSString stringWithFormat:PTL(@"Downloading 10.6.8… %u%%"),
                (unsigned)(self->updateDownload.countOfBytesReceived*100/1087734040LL)];
        }
        const char *net=getenv("PT_SNOW_NET");
        if (!self->offeredUpdate && net && !strcmp(net,"nat") && getenv("PT_XNU_OVERLAY") &&
            state && sb_system()>=1 && sb_system()<=8 && pt_xnu_desktop() && !pt_xnu_typing() &&
            !self->sharingBusy && self.window.keyWindow && !self.window.attachedSheet && !self.captured &&
            ![NSUserDefaults.standardUserDefaults boolForKey:@"SnowDeclined1068"])
            [self downloadUpdate:nil];
        if (!state && !pt_xnu_desktop()) state=4;
        if (!state && pt_xnu_typing()) state=5;
        [self flushClipboard];
        if (self->sharingBusy || self->updateDownload || state==previous) return;
        previous=state;
        self.window.subtitle=state==3 ? PTL(@"Update available • Sharing → Install Sharing Tools in Snow Leopard") :
            state==2 ? PTL(@"Sharing ready") :
            state==1 ? PTL(@"Sharing ready • Idle sleep prevention unavailable") :
            state==4 ? PTL(@"Waiting for desktop…") :
            state==5 ? PTL(@"Installing sharing tools…") :
                       PTL(@"Sharing tools not running • Sharing → Install Sharing Tools in Snow Leopard");
        if (!state || state>3) {
            self->clipboardAligned=NO;
            self->clipboardBaseline=nil;
        } else if (self.window.keyWindow) [self syncClipboard:YES];
    }];
}
