// SPDX-License-Identifier: GPL-2.0-or-later
// Snow Leopard user-session helper. No persistent preference changes.
#import <Cocoa/Cocoa.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include "jit/snow-unpack.h"
#include "optics/rv-modes.h"
extern int IOPMAssertionCreateWithName(CFStringRef,uint32_t,CFStringRef,uint32_t *);
static SBRegs call(unsigned op,unsigned id,unsigned c,unsigned d)
{
    SBRegs r={SB_MAGIC+op,id,c,d};
    __asm__ volatile("cpuid" : "+a"(r.a),"+b"(r.b),"+c"(r.c),"+d"(r.d) :: "memory");
    return r;
}
static bool saveFile(uint8_t *data,unsigned n)
{
    // A single UTF-8 leaf followed by NUL and the unmodified file contents.
    uint8_t *end=memchr(data,0,n);
    if (!end || end==data || end-data>255 || *data=='.' ||
        memchr(data,'/',end-data) || memchr(data,':',end-data)) return false;
    NSString *name=[NSString stringWithUTF8String:(char *)data];
    if (!name) return false;
    NSString *dir=[NSSearchPathForDirectoriesInDomains(NSDesktopDirectory,NSUserDomainMask,YES) lastObject];
    const char *path=[[dir stringByAppendingPathComponent:name] fileSystemRepresentation];
    if (!path) return false;
    int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);
    if (fd<0) return false;
    unsigned at=(unsigned)(end-data)+1;
    while (at<n) {
        ssize_t count=write(fd,data+at,n-at);
        if (count<=0) break;
        at+=(unsigned)count;
    }
    bool ok=close(fd)==0 && at==n;
    if (!ok) unlink(path);
    return ok;
}
// Fixed transfer window. The host never keeps this address after CPUID.
static uint8_t window[SB_CHUNK] __attribute__((aligned(4096)));
static bool bulk;
static bool chunk(unsigned op,unsigned id,unsigned count)
{
    uintptr_t ptr=(uintptr_t)window;
    for (unsigned tries=0;tries<3;tries++) {
        for (unsigned i=0;i<count;i+=4096) {
            volatile uint8_t *page=window+i;
            *page=*page;
        }
        SBRegs r=call(op,id,(unsigned)ptr,ptr>>32);
        if (r.a==SB_MAGIC) return r.c==count;
    }
    return false;
}
static bool reply(unsigned id,NSData *bytes)
{
    if (bytes.length>SB_TEXT_MAX || call(SB_SIZE,id,(unsigned)bytes.length,0).a!=SB_MAGIC) return false;
    // An empty guest pasteboard still provides a baseline for automatic sync.
    if (bulk && bytes.length>8) {
        for (unsigned i=0;i<bytes.length;i+=SB_CHUNK) {
            unsigned n=MIN(SB_CHUNK,bytes.length-i);
            memcpy(window,(const uint8_t *)bytes.bytes+i,n);
            if (!chunk(SB_BULK_WRITE,id,n)) return false;
        }
        return true;
    }
    for (unsigned i=0;i<bytes.length;i+=8) {
        uint32_t words[2]={0};
        memcpy(words,(const uint8_t *)bytes.bytes+i,MIN(8,bytes.length-i));
        if (call(SB_WRITE,id,words[0],words[1]).a!=SB_MAGIC) return false;
    }
    return true;
}

static bool fill(unsigned id,unsigned count,const uint8_t **p)
{
    *p=window;
    return chunk(SB_BULK_READ,id,count);
}
// Send a data fork or opaque ZIP. Spool compressed output to an unlinked
// file to determine its length, never buffering the whole item in RAM.
static bool exportItem(unsigned id,NSData *request)
{
    if (!request.length || memchr(request.bytes,0,request.length)) return false;
    NSString *name=[[[NSString alloc] initWithData:request encoding:NSUTF8StringEncoding] autorelease];
    if (![name hasPrefix:@"~/"] && ![name hasPrefix:@"/"]) return false;
    NSString *path=[name stringByExpandingTildeInPath];
    const char *file=path.fileSystemRepresentation;
    struct stat st;
    if (!file || lstat(file,&st)) return false;
    bool zip=S_ISDIR(st.st_mode);
    int fd;
    if (zip) {
        char tmp[]="/tmp/pt-snow-export.XXXXXX";
        fd=mkstemp(tmp);
        if (fd<0) return false;
        unlink(tmp);
        NSTask *task=[[[NSTask alloc] init] autorelease];
        task.launchPath=@"/usr/bin/ditto";
        task.arguments=[NSArray arrayWithObjects:@"-c",@"-k",@"--keepParent",path,@"-",nil];
        task.standardOutput=[[[NSFileHandle alloc] initWithFileDescriptor:fd closeOnDealloc:NO] autorelease];
        [task launch];
        [task waitUntilExit];
        if (task.terminationStatus || lseek(fd,0,SEEK_SET)) { close(fd); return false; }
    } else {
        if (!S_ISREG(st.st_mode)) return false;
        fd=open(file,O_RDONLY|O_NOFOLLOW|O_NONBLOCK);
        if (fd<0) return false;
    }
    bool ok=!fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_size>=0 && st.st_size<SB_MAX;
    unsigned left=ok ? (unsigned)st.st_size+1 : 0;
    ok=ok && call(SB_SIZE,id,left,0).a==SB_MAGIC;
    window[0]=zip;
    unsigned pos=1;
    while (ok && left) {
        unsigned n=MIN(SB_CHUNK,left);
        while (pos<n) {
            ssize_t got=read(fd,window+pos,n-pos);
            if (got<0 && errno==EINTR) continue;
            if (got<=0) { ok=false; break; }
            pos+=got;
        }
        if (!ok) break;
        if (bulk) ok=chunk(SB_BULK_WRITE,id,n);
        else for (unsigned j=0;j<n;j+=8) {
            uint32_t pair[2]={0};
            memcpy(pair,window+j,MIN(8,n-j));
            if (call(SB_WRITE,id,pair[0],pair[1]).a!=SB_MAGIC) { ok=false; break; }
        }
        pos=0;
        left-=n;
    }
    close(fd);
    return ok;
}

static unsigned desktopModes(void)
{
    CFArrayRef modes=CGDisplayCopyAllDisplayModes(CGMainDisplayID(),NULL);
    if (!modes) return 0;
    unsigned mask=0;
    for (CFIndex i=0;i<CFArrayGetCount(modes);i++) {
        CGDisplayModeRef mode=(CGDisplayModeRef)CFArrayGetValueAtIndex(modes,i);
        unsigned w=CGDisplayModeGetWidth(mode),h=CGDisplayModeGetHeight(mode);
        bool usable=CGDisplayModeIsUsableForDesktopGUI(mode);
        call(SB_CAPS,w,h,usable);
        if (!usable) continue;
        for (unsigned j=0;j<SNOW_MODE_COUNT;j++)
            if (snow_live_modes[j].width==w && snow_live_modes[j].height==h) mask|=1u<<j;
    }
    CFRelease(modes);
    return mask;
}
static bool switchDisplay(SBRegs job)
{
    if (job.c!=4) return false;
    SBRegs r=call(SB_READ,job.b,0,0);
    if (r.a!=SB_MAGIC) return false;
    unsigned width=r.c>>16,height=r.c&65535;
    CGDirectDisplayID display=CGMainDisplayID();
    CFArrayRef modes=CGDisplayCopyAllDisplayModes(display,NULL);
    if (!modes) return false;
    bool ok=false;
    for (CFIndex i=0;i<CFArrayGetCount(modes);i++) {
        CGDisplayModeRef mode=(CGDisplayModeRef)CFArrayGetValueAtIndex(modes,i);
        if (CGDisplayModeGetWidth(mode)!=width || CGDisplayModeGetHeight(mode)!=height ||
            !CGDisplayModeIsUsableForDesktopGUI(mode)) continue;
        if (CGDisplaySetDisplayMode(display,mode,NULL)==kCGErrorSuccess) {
            ok=CGDisplayPixelsWide(display)==width && CGDisplayPixelsHigh(display)==height;
            if (ok) break;
        }
    }
    CFRelease(modes);
    return ok;
}

static bool transfer(SBRegs job)
{
    if ((job.d&255)==SB_TREE64 && bulk) {
        uint64_t size=((uint64_t)(job.d>>8)<<32)|job.c;
        return size>SB_MAX && unpackTree((SnowTree){.remaining=size,.id=job.b,.fill=fill},
            [NSSearchPathForDirectoriesInDomains(NSDesktopDirectory,NSUserDomainMask,YES) lastObject]);
    }
    if (job.d==SB_DISPLAY) return switchDisplay(job);
    if (job.d==SB_TREE && bulk && job.c<=SB_MAX)
        return unpackTree((SnowTree){.remaining=job.c,.id=job.b,.fill=fill},
            [NSSearchPathForDirectoriesInDomains(NSDesktopDirectory,NSUserDomainMask,YES) lastObject]);
    if ((job.d==SB_SHUTDOWN || job.d==SB_RESTART) && !job.c) {
        // Ask the logged-in guest to quit applications normally. No host
        // text is accepted as a script or a command argument.
        NSAppleScript *script=[[[NSAppleScript alloc] initWithSource:
            job.d==SB_RESTART ? @"tell application \"System Events\" to restart" :
            @"tell application \"System Events\" to shut down"] autorelease];
        return [script executeAndReturnError:NULL]!=nil;
    }
    NSPasteboard *pb=[NSPasteboard generalPasteboard];
    if (job.d==SB_GET) {
        NSData *text=[[pb stringForType:NSStringPboardType] dataUsingEncoding:NSUTF8StringEncoding];
        return reply(job.b,text);
    }
    if (job.d==SB_EXPORT) {
        if (!job.c || job.c>SB_PATH_MAX) return false;
    } else if ((job.d!=SB_TREE && job.d!=SB_FILE && job.d!=SB_SEND) ||
        job.c>(job.d>=SB_FILE ? SB_MAX : SB_TEXT_MAX)) return false;
    NSMutableData *bytes=[NSMutableData dataWithLength:job.c];
    if (!bytes) return false;
    if (job.d==SB_SEND && bulk && job.c>8) {
        for (unsigned i=0;i<job.c;i+=SB_CHUNK) {
            unsigned n=MIN(SB_CHUNK,job.c-i);
            if (!chunk(SB_BULK_READ,job.b,n)) return false;
            memcpy((uint8_t *)bytes.mutableBytes+i,window,n);
        }
    } else for (unsigned i=0;i<job.c;i+=8) {
        SBRegs r=call(SB_READ,job.b,0,0);
        if (r.a!=SB_MAGIC) return false;
        uint32_t words[]={r.c,r.d};
        memcpy((uint8_t *)bytes.mutableBytes+i,words,MIN(8,job.c-i));
    }
    if (job.d==SB_EXPORT) return exportItem(job.b,bytes);
    if (job.d==SB_TREE) return unpackDrop(bytes.bytes,job.c,
        [NSSearchPathForDirectoriesInDomains(NSDesktopDirectory,NSUserDomainMask,YES) lastObject]);
    if (job.d==SB_FILE) return saveFile(bytes.mutableBytes,job.c);
    NSString *s=[[[NSString alloc] initWithData:bytes encoding:NSUTF8StringEncoding] autorelease];
    if (!s) return false;
    [pb declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
    return [pb setString:s forType:NSStringPboardType];
}
int main(void)
{
    if (call(SB_POLL,0,0,0).a!=SB_MAGIC) return 0;
    NSAutoreleasePool *pool=[NSAutoreleasePool new];
    NSString *lock=[NSTemporaryDirectory() stringByAppendingPathComponent:@"pt-snow-share.lock"];
    int fd=open(lock.fileSystemRepresentation,O_CREAT|O_RDWR|O_NOFOLLOW,0600);
    if (fd<0 || flock(fd,LOCK_EX|LOCK_NB)) return 1;
    SBRegs host=call(SB_CAPS,0,0,0);
    bulk=host.c==SB_CHUNK;
    unsigned version=0;
    if (host.d==SB_VERSION_TAG) {
        NSDictionary *info=[NSDictionary dictionaryWithContentsOfFile:@"/System/Library/CoreServices/SystemVersion.plist"];
        NSString *v=[info objectForKey:@"ProductVersion"];
        unsigned code=255;
        if ([v isEqualToString:@"10.6"]) code=1;
        for (unsigned i=0;i<=8;i++)
            if ([v isEqualToString:[NSString stringWithFormat:@"10.6.%u",i]]) code=i+1;
        version=SB_VERSION_TAG|(code<<8);
    }
    unsigned capabilities=bulk ? SB_CHUNK|desktopModes() : 0;
    uint32_t assertion=0;
    int err=IOPMAssertionCreateWithName(CFSTR("NoIdleSleepAssertion"),255,CFSTR("Ptolemy Sharing"),&assertion);
    fprintf(stderr,"Ptolemy Sharing active. Idle sleep prevention %s. Press Control-C to stop.\n",err?"unavailable":"active");
    [pool drain];
    for (;;) {
        SBRegs job=call(SB_POLL,SB_TREE64,version|(err==0),capabilities);
        if (job.a!=SB_MAGIC) return 1;
        if (job.d) {
            NSAutoreleasePool *iteration=[NSAutoreleasePool new];
            bool ok=transfer(job);
            call(ok ? SB_DONE : SB_FAIL,job.b,0,0);
            [iteration drain];
            // Start.command runs inside Terminal. A live foreground task
            // can make Terminal ask before quitting during logout.
            if (ok && (job.d==SB_SHUTDOWN || job.d==SB_RESTART) && isatty(STDIN_FILENO)) return 0;
        }
        // Poll only the bridge. The pasteboard is read on a host request.
        usleep(50000);
    }
}
