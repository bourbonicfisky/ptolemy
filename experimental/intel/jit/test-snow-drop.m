// SPDX-License-Identifier: GPL-2.0-or-later
#import <Foundation/Foundation.h>
#include <assert.h>
#include "snow-pack.h"
#include "snow-unpack.h"
static uint8_t chunk[SB_CHUNK];
static bool copyChunk(void *ctx,uint64_t address,uint8_t *bytes,unsigned n,bool read)
{
    (void)ctx;
    assert(!address && read && n<=sizeof chunk);
    memcpy(chunk,bytes,n);
    return true;
}
static bool fillChunk(unsigned id,unsigned n,const uint8_t **p)
{
    *p=chunk;
    return sb_bulk((SBRegs){SB_MAGIC+SB_BULK_READ,id,0,0},copyChunk,NULL).c==n;
}
static void dvdDrop(NSString *root,NSString *desktop)
{
    NSString *src=[root stringByAppendingPathComponent:@"DVD.bin"];
    const off_t size=4700000000LL;
    int fd=open(src.fileSystemRepresentation,O_CREAT|O_EXCL|O_RDWR,0600);
    assert(fd>=0 && !ftruncate(fd,size));
    off_t offsets[]={0,(1LL<<31)-2,(1LL<<32)-2,size-4};
    for (int i=0;i<4;i++) assert(pwrite(fd,"Disc",4,offsets[i])==4);
    assert(!packDrop(@[[NSURL fileURLWithPath:src]],SB_MAX));
    NSData *packet=packDrop(@[[NSURL fileURLWithPath:src]],SB_TREE_MAX);
    assert(packet.length==size+20 && *(const uint32_t *)packet.bytes==SB_WIDE);
    const char *fixture=getenv("PT_TEST_DROP_FIXTURE");
    if (fixture) assert([packet writeToFile:[NSString stringWithUTF8String:fixture]
        options:NSDataWritingWithoutOverwriting error:NULL]);
    sb_enable();
    sb_call((SBRegs){SB_MAGIC+SB_POLL,0,1,SB_CHUNK});
    assert(!sb_tree(packet.bytes,packet.length));
    SBRegs poll={SB_MAGIC+SB_POLL,SB_TREE64,1,SB_CHUNK};
    sb_call(poll);
    assert(sb_wide() && sb_tree(packet.bytes,packet.length));
    SBRegs job=sb_call(poll);
    uint64_t length=((uint64_t)(job.d>>8)<<32)|job.c;
    assert((job.d&255)==SB_TREE64 && length==packet.length);
    assert(unpackTree((SnowTree){.remaining=length,.id=job.b,.fill=fillChunk},desktop));
    assert(sb_progress()==100 && sb_call((SBRegs){SB_MAGIC+SB_DONE,job.b,0,0}).a);
    void *raw; unsigned count;
    assert(sb_finish(&raw,&count)==1 && !raw && !count);
    int dst=open([desktop stringByAppendingPathComponent:@"DVD.bin"].fileSystemRepresentation,O_RDONLY);
    assert(dst>=0 && lseek(dst,0,SEEK_END)==size);
    uint8_t other[SB_CHUNK];
    for (off_t pos=0;pos<size;) {
        ssize_t n=MIN(size-pos,SB_CHUNK);
        assert(pread(fd,chunk,n,pos)==n && pread(dst,other,n,pos)==n && !memcmp(chunk,other,n));
        pos+=n;
    }
    close(dst);
    close(fd);
    puts("PASS 4,700,000,000-byte DVD drop, byte-for-byte across 2 and 4 GiB");
}
int main(void)
{
    @autoreleasepool {
        NSFileManager *fm=[NSFileManager defaultManager];
        NSString *root=[NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
        NSString *desktop=[root stringByAppendingPathComponent:@"Desktop"];
        NSString *src=[root stringByAppendingPathComponent:@"café"];
        NSString *nested=[src stringByAppendingPathComponent:@"folder"];
        assert([fm createDirectoryAtPath:nested withIntermediateDirectories:YES attributes:nil error:NULL]);
        assert([fm createDirectoryAtPath:desktop withIntermediateDirectories:NO attributes:nil error:NULL]);
        NSString *file=[nested stringByAppendingPathComponent:@"file"];
        NSData *data=[NSData dataWithBytes:"a\0b" length:3];
        assert([data writeToFile:file atomically:YES]);
        assert([[NSData data] writeToFile:[src stringByAppendingPathComponent:@"empty"] atomically:YES]);
        NSURL *url=[NSURL fileURLWithPath:src];
        NSData *packet=packDrop(@[url],SB_TREE_MAX);
        assert(packet && !unpackDrop(packet.bytes,(unsigned)packet.length-1,desktop));
        assert([fm contentsOfDirectoryAtPath:desktop error:NULL].count==0);
        assert(unpackDrop(packet.bytes,(unsigned)packet.length,desktop));
        assert(!unpackDrop(packet.bytes,(unsigned)packet.length,desktop));
        assert([data isEqual:[NSData dataWithContentsOfFile:[desktop stringByAppendingPathComponent:@"café/folder/file"]]]);
        NSData *multi=packDrop(@[url,[NSURL fileURLWithPath:file]],SB_TREE_MAX);
        assert(multi && unpackDrop(multi.bytes,(unsigned)multi.length,desktop));
        assert([fm contentsOfDirectoryAtPath:desktop error:NULL].count==2);
        // Selecting the same leaf from two different Finder folders
        // should keep both data forks without replacing a third selection.
        NSString *one=[src stringByAppendingPathComponent:@"Note.txt"];
        NSString *two=[nested stringByAppendingPathComponent:@"Note.txt"];
        NSString *original=[nested stringByAppendingPathComponent:@"Note 2.txt"];
        NSData *other=[NSData dataWithBytes:"xyz" length:3];
        assert([data writeToFile:one atomically:YES] && [other writeToFile:two atomically:YES]);
        assert([[NSData data] writeToFile:original atomically:YES]);
        NSData *same=packDrop(@[[NSURL fileURLWithPath:one],[NSURL fileURLWithPath:two],
                                [NSURL fileURLWithPath:original]],SB_TREE_MAX);
        assert(same && unpackDrop(same.bytes,(unsigned)same.length,desktop));
        NSString *group=[desktop stringByAppendingPathComponent:
            [NSString stringWithUTF8String:(const char *)same.bytes+4]];
        assert([data isEqual:[NSData dataWithContentsOfFile:[group stringByAppendingPathComponent:@"Note.txt"]]]);
        assert([other isEqual:[NSData dataWithContentsOfFile:[group stringByAppendingPathComponent:@"Note 3.txt"]]]);
        assert([[NSData data] isEqual:[NSData dataWithContentsOfFile:[group stringByAppendingPathComponent:@"Note 2.txt"]]]);
        puts("PASS same-name Finder selections retain both files and reserve original names");
        NSString *link=[src stringByAppendingPathComponent:@"alias"];
        assert(!symlink(file.fileSystemRepresentation,link.fileSystemRepresentation));
        assert(!packDrop(@[url],SB_TREE_MAX));
        const uint8_t escape[]={0,0,0,0,'.','.','/','x',0};
        assert(!unpackDrop(escape,sizeof escape,desktop));
        // Wide sizes must be canonical, bounded and fully present.
        uint8_t bad[14]={0};
        uint32_t marker=SB_WIDE;
        memcpy(bad,&marker,4);
        bad[12]='x';
        uint64_t lengths[]={0,SB_MAX,(uint64_t)SB_MAX+1,SB_TREE_MAX+1,UINT64_MAX};
        for (unsigned i=0;i<sizeof lengths/sizeof *lengths;i++) {
            memcpy(bad+4,&lengths[i],8);
            assert(!unpackDrop(bad,sizeof bad,desktop));
        }
        assert(!unpackDrop(bad,11,desktop));
        assert(!packDrop(@[[NSURL fileURLWithPath:file]],11));
        // .app bundles and executable mode bits transfer cleanly while keeping regular files non-executable.
        NSString *app=[root stringByAppendingPathComponent:@"Sample.app"];
        NSString *macos=[app stringByAppendingPathComponent:@"Contents/MacOS"];
        assert([fm createDirectoryAtPath:macos withIntermediateDirectories:YES attributes:nil error:NULL]);
        NSString *bin=[macos stringByAppendingPathComponent:@"Sample"];
        assert([data writeToFile:bin atomically:YES] && !chmod(bin.fileSystemRepresentation,0755));
        NSData *appPkt=packDrop(@[[NSURL fileURLWithPath:app]],SB_TREE_MAX);
        assert(appPkt && unpackDrop(appPkt.bytes,(unsigned)appPkt.length,desktop));
        struct stat bst;
        assert(!stat([desktop stringByAppendingPathComponent:@"Sample.app/Contents/MacOS/Sample"].fileSystemRepresentation,&bst) && (bst.st_mode&0100));
        assert(!stat([desktop stringByAppendingPathComponent:@"café/folder/file"].fileSystemRepresentation,&bst) && !(bst.st_mode&0111));
        if (getenv("PT_TEST_DVD")) dvdDrop(root,desktop);
        assert([fm removeItemAtPath:root error:NULL]);
        puts("PASS nested, multiple, Unicode, binary, truncated, duplicate, traversal and symlink drops");
    }
}
