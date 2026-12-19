// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "snow-bridge.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// Emit leaf names and nesting markers only. Resolve descendants relative to
// the already-open directory, never traversing a symlink in the dropped tree.
static BOOL packHeader(NSMutableData *out,NSString *leaf,uint32_t size)
{
    NSData *name=[leaf dataUsingEncoding:NSUTF8StringEncoding];
    if (!name.length || name.length>255 || [leaf hasPrefix:@"."] ||
        [leaf containsString:@":"] || [leaf containsString:@"/"] ||
        out.length+name.length+5>SB_MAX) return NO;
    [out appendBytes:&size length:4];
    [out appendData:name];
    [out appendBytes:"" length:1];
    return YES;
}
static BOOL packEnd(NSMutableData *out)
{
    uint32_t end=SB_END;
    if (out.length+4>SB_MAX) return NO;
    [out appendBytes:&end length:4];
    return YES;
}
static BOOL packNode(NSMutableData *out,int parent,const char *path,NSString *leaf,
                     unsigned depth,unsigned *count)
{
    if (depth>SB_DEPTH || ++*count>SB_ITEMS || !path || !leaf) return NO;
    struct stat st;
    if (fstatat(parent,path,&st,AT_SYMLINK_NOFOLLOW) ||
        !(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))) return NO;
    int fd=openat(parent,path,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if (fd<0) return NO;
    BOOL ok=NO;
    if (fstat(fd,&st)==0) {
        if (S_ISREG(st.st_mode) && st.st_size>=0 && st.st_size<=SB_MAX &&
            packHeader(out,leaf,(uint32_t)st.st_size) && out.length+st.st_size<=SB_MAX) {
            NSUInteger pos=out.length;
            [out increaseLengthBy:(NSUInteger)st.st_size];
            while (pos<out.length) {
                ssize_t n=read(fd,(uint8_t *)out.mutableBytes+pos,out.length-pos);
                if (n<0 && errno==EINTR) continue;
                if (n<=0) break;
                pos+=(NSUInteger)n;
            }
            ok=pos==out.length;
        } else if (S_ISDIR(st.st_mode) && ![leaf.pathExtension.lowercaseString isEqual:@"app"] &&
                   packHeader(out,leaf,SB_DIR)) {
            DIR *dir=fdopendir(fd);
            if (dir) {
                for (;;) {
                    errno=0;
                    struct dirent *entry=readdir(dir);
                    if (!entry) { ok=!errno && packEnd(out); break; }
                    if (entry->d_name[0]=='.') continue;
                    NSString *name=[NSString stringWithUTF8String:entry->d_name];
                    if (!packNode(out,fd,entry->d_name,name,depth+1,count)) break;
                }
                closedir(dir);
                return ok;
            }
        }
    }
    close(fd);
    return ok;
}
static NSData *packDrop(NSArray<NSURL *> *urls)
{
    if (!urls.count || urls.count>SB_ITEMS) return nil;
    NSMutableData *out=[NSMutableData data];
    unsigned count=0;
    if (urls.count>1) {
        count=1;
        NSString *name=[@"Ptolemy Drop " stringByAppendingString:[NSUUID.UUID.UUIDString substringToIndex:8]];
        if (!packHeader(out,name,SB_DIR)) return nil;
    }
    for (NSURL *url in urls) {
        if (!url.isFileURL || !packNode(out,AT_FDCWD,url.fileSystemRepresentation,
                url.lastPathComponent,urls.count>1,&count)) return nil;
    }
    if (urls.count>1 && !packEnd(out)) return nil;
    return out;
}
