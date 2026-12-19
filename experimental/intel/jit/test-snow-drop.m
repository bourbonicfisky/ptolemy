// SPDX-License-Identifier: GPL-2.0-or-later
#import <Foundation/Foundation.h>
#include <assert.h>
#include "snow-pack.h"
#include "snow-unpack.h"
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
        NSData *packet=packDrop(@[url]);
        assert(packet && !unpackDrop(packet.bytes,(unsigned)packet.length-1,desktop));
        assert([fm contentsOfDirectoryAtPath:desktop error:NULL].count==0);
        assert(unpackDrop(packet.bytes,(unsigned)packet.length,desktop));
        assert(!unpackDrop(packet.bytes,(unsigned)packet.length,desktop));
        assert([data isEqual:[NSData dataWithContentsOfFile:[desktop stringByAppendingPathComponent:@"café/folder/file"]]]);
        NSData *multi=packDrop(@[url,[NSURL fileURLWithPath:file]]);
        assert(multi && unpackDrop(multi.bytes,(unsigned)multi.length,desktop));
        assert([fm contentsOfDirectoryAtPath:desktop error:NULL].count==2);
        NSString *link=[src stringByAppendingPathComponent:@"alias"];
        assert(!symlink(file.fileSystemRepresentation,link.fileSystemRepresentation));
        assert(!packDrop(@[url]));
        const uint8_t escape[]={0,0,0,0,'.','.','/','x',0};
        assert(!unpackDrop(escape,sizeof escape,desktop));
        assert([fm removeItemAtPath:root error:NULL]);
        puts("PASS nested, multiple, Unicode, binary, truncated, duplicate, traversal and symlink drops");
    }
}
