// SPDX-License-Identifier: GPL-2.0-or-later
// Snow Leopard user-session helper. No persistent preference changes.
#import <Cocoa/Cocoa.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include "jit/snow-unpack.h"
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
static bool reply(unsigned id,NSData *bytes)
{
    if (!bytes || bytes.length>SB_MAX || call(SB_SIZE,id,(unsigned)bytes.length,0).a!=SB_MAGIC) return false;
    for (unsigned i=0;i<bytes.length;i+=8) {
        uint32_t words[2]={0};
        memcpy(words,(const uint8_t *)bytes.bytes+i,MIN(8,bytes.length-i));
        if (call(SB_WRITE,id,words[0],words[1]).a!=SB_MAGIC) return false;
    }
    return true;
}

// Produce a data fork or an opaque ZIP. The host selects the destination
// and never extracts guest-controlled archive paths.
static bool exportItem(unsigned id,NSData *request)
{
    if (!request.length || memchr(request.bytes,0,request.length)) return false;
    NSString *name=[[[NSString alloc] initWithData:request encoding:NSUTF8StringEncoding] autorelease];
    if (![name hasPrefix:@"~/"] && ![name hasPrefix:@"/"]) return false;
    NSString *path=[name stringByExpandingTildeInPath];
    const char *file=path.fileSystemRepresentation;
    struct stat st;
    if (!file || lstat(file,&st)) return false;
    uint8_t zip=S_ISDIR(st.st_mode);
    NSMutableData *result=[NSMutableData dataWithBytes:&zip length:1];
    NSTask *task=nil;
    NSFileHandle *reader=nil;
    int fd;
    if (zip) {
        NSPipe *pipe=[NSPipe pipe];
        task=[[[NSTask alloc] init] autorelease];
        task.launchPath=@"/usr/bin/ditto";
        task.arguments=[NSArray arrayWithObjects:@"-c",@"-k",@"--keepParent",path,@"-",nil];
        task.standardOutput=pipe;
        reader=pipe.fileHandleForReading;
        fd=reader.fileDescriptor;
        [task launch];
    } else {
        if (!S_ISREG(st.st_mode) || st.st_size<0 || st.st_size>=SB_MAX) return false;
        fd=open(file,O_RDONLY|O_NOFOLLOW|O_NONBLOCK);
        if (fd<0) return false;
    }
    uint8_t buffer[32768];
    bool ok=true;
    for (;;) {
        ssize_t count=read(fd,buffer,sizeof buffer);
        if (count<0 && errno==EINTR) continue;
        if (!count) break;
        if (count<0 || result.length+(NSUInteger)count>SB_MAX) { ok=false; break; }
        [result appendBytes:buffer length:(NSUInteger)count];
    }
    if (task) {
        [reader closeFile];
        if (!ok && task.isRunning) [task terminate];
        [task waitUntilExit];
        ok=ok && !task.terminationStatus && result.length>=5 &&
            !memcmp((const uint8_t *)result.bytes+1,"PK",2);
    } else {
        close(fd);
        ok=ok && result.length==(NSUInteger)st.st_size+1;
    }
    return ok && reply(id,result);
}

static bool transfer(SBRegs job)
{
    if (job.d==SB_SHUTDOWN && !job.c) {
        // Ask the logged-in guest to quit applications normally. No host
        // text is accepted as a script or a command argument.
        NSAppleScript *script=[[[NSAppleScript alloc] initWithSource:
            @"tell application \"System Events\" to shut down"] autorelease];
        return [script executeAndReturnError:NULL]!=nil;
    }
    NSPasteboard *pb=[NSPasteboard generalPasteboard];
    if (job.d==SB_GET) {
        NSData *text=[[pb stringForType:NSStringPboardType] dataUsingEncoding:NSUTF8StringEncoding];
        return text.length<=SB_TEXT_MAX && reply(job.b,text);
    }
    if (job.d==SB_EXPORT) {
        if (!job.c || job.c>SB_PATH_MAX) return false;
    } else if ((job.d!=SB_TREE && job.d!=SB_FILE && job.d!=SB_SEND) ||
        job.c>(job.d>=SB_FILE ? SB_MAX : SB_TEXT_MAX)) return false;
    NSMutableData *bytes=[NSMutableData dataWithLength:job.c];
    if (!bytes) return false;
    for (unsigned i=0;i<job.c;i+=8) {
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
    uint32_t assertion=0;
    int err=IOPMAssertionCreateWithName(CFSTR("NoIdleSleepAssertion"),255,CFSTR("Ptolemy Sharing"),&assertion);
    fprintf(stderr,"Ptolemy Sharing active. Idle sleep prevention %s. Press Control-C to stop.\n",err?"unavailable":"active");
    [pool drain];
    for (;;) {
        SBRegs job=call(SB_POLL,0,err==0,0);
        if (job.a!=SB_MAGIC) return 1;
        if (job.d) {
            NSAutoreleasePool *iteration=[NSAutoreleasePool new];
            bool ok=transfer(job);
            call(ok ? SB_DONE : SB_FAIL,job.b,0,0);
            [iteration drain];
            // Start.command runs inside Terminal. A live foreground task
            // can make Terminal ask before quitting during logout.
            if (ok && job.d==SB_SHUTDOWN && isatty(STDIN_FILENO)) return 0;
        }
        usleep(250000);
    }
}
