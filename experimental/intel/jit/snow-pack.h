// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "snow-bridge.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/mman.h>
#include <stdio.h>

// Snapshot selections in a private, unlinked file. Keep a bounded buffer
// while packing, then lend a read-only mapping to the bulk bridge.
typedef struct { int fd; uint64_t length,limit; __unsafe_unretained NSProgress *operation; uint8_t buffer[SB_CHUNK]; } SnowPack;
static BOOL packWrite(SnowPack *out,const void *src,size_t n)
{
    if (out->operation.cancelled || n>out->limit-out->length) return NO;
    while (n) {
        ssize_t part=write(out->fd,src,n);
        if (part<0 && errno==EINTR) continue;
        if (part<=0) return NO;
        src=(const uint8_t *)src+part;
        out->length+=part;
        n-=part;
    }
    return YES;
}

// Emit leaf names and nesting markers only. Resolve descendants relative to
// the already-open directory, never traversing a symlink in the dropped tree.
static BOOL packHeader(SnowPack *out,NSString *leaf,uint64_t size,BOOL exec)
{
    NSData *name=[leaf dataUsingEncoding:NSUTF8StringEncoding];
    if (!name.length || name.length>255 || [leaf hasPrefix:@"."] ||
        [leaf containsString:@":"] || [leaf containsString:@"/"]) return NO;
    uint32_t tag=size==UINT64_MAX ? SB_DIR : exec ? SB_EXEC : size>SB_MAX ? SB_WIDE : (uint32_t)size;
    return packWrite(out,&tag,4) && ((tag!=SB_WIDE && tag!=SB_EXEC) || packWrite(out,&size,8)) &&
           packWrite(out,name.bytes,name.length) && packWrite(out,"",1);
}
static BOOL packEnd(SnowPack *out)
{
    uint32_t end=SB_END;
    return packWrite(out,&end,4);
}
static BOOL packNode(SnowPack *out,int parent,const char *path,NSString *leaf,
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
        if (S_ISREG(st.st_mode) && st.st_size>=0 &&
            packHeader(out,leaf,st.st_size,(st.st_mode&0111)!=0) && (uint64_t)st.st_size<=out->limit-out->length) {
            off_t left=st.st_size;
            while (left) {
                ssize_t n=read(fd,out->buffer,MIN(left,SB_CHUNK));
                if (n<0 && errno==EINTR) continue;
                if (n<=0 || !packWrite(out,out->buffer,n)) break;
                left-=n;
            }
            struct stat after;
            ok=!left && !fstat(fd,&after) && after.st_size==st.st_size;
        } else if (S_ISDIR(st.st_mode) && packHeader(out,leaf,UINT64_MAX,NO)) {
            DIR *dir=fdopendir(fd);
            if (dir) {
                for (;;) {
                    if (out->operation.cancelled) break;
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
static BOOL packSelections(SnowPack *out,NSArray<NSURL *> *urls)
{
    if (!urls.count || urls.count>SB_ITEMS) return NO;
    unsigned count=0;
    // Reserve every original leaf before numbering colliding selections.
    // Snow Leopard normally uses a case-insensitive HFS+ Desktop.
    NSMutableSet<NSString *> *reserved=[NSMutableSet set];
    NSMutableDictionary<NSString *,NSNumber *> *nextNumber=[NSMutableDictionary dictionary];
    if (urls.count>1) {
        for (NSURL *url in urls) {
            NSString *leaf=url.lastPathComponent;
            if (!url.isFileURL || !leaf.length || [leaf hasPrefix:@"."]) return NO;
            [reserved addObject:leaf.lowercaseString.precomposedStringWithCanonicalMapping];
        }
        count=1;
        NSString *name=[@"Ptolemy Drop " stringByAppendingString:[NSUUID.UUID.UUIDString substringToIndex:8]];
        if (!packHeader(out,name,UINT64_MAX,NO)) return NO;
    }
    for (NSURL *url in urls) {
        NSString *leaf=url.lastPathComponent;
        if (urls.count>1) {
            NSString *key=leaf.lowercaseString.precomposedStringWithCanonicalMapping;
            unsigned next=nextNumber[key].unsignedIntValue;
            if (next) {
                NSString *stem=leaf.stringByDeletingPathExtension;
                NSString *ext=leaf.pathExtension;
                NSString *candidate;
                do {
                    leaf=[stem stringByAppendingFormat:@" %u",next++];
                    if (ext.length) leaf=[leaf stringByAppendingPathExtension:ext];
                    candidate=leaf.lowercaseString.precomposedStringWithCanonicalMapping;
                } while ([reserved containsObject:candidate]);
                [reserved addObject:candidate];
            }
            nextNumber[key]=@(next ? next : 2);
        }
        if (!url.isFileURL || !packNode(out,AT_FDCWD,url.fileSystemRepresentation,
                leaf,urls.count>1,&count)) return NO;
    }
    if (urls.count>1 && !packEnd(out)) return NO;
    return YES;
}
static NSData *packDropOperation(NSArray<NSURL *> *urls,uint64_t limit,NSProgress *operation)
{
    FILE *file=tmpfile();
    if (!file) return nil;
    SnowPack out={.fd=fileno(file),.operation=operation,.limit=MIN(limit,SB_TREE_MAX)};
    void *bytes=MAP_FAILED;
    if (fcntl(out.fd,F_SETFD,FD_CLOEXEC)==0 && packSelections(&out,urls))
        bytes=mmap(NULL,out.length,PROT_READ,MAP_PRIVATE,out.fd,0);
    fclose(file);
    if (bytes==MAP_FAILED) return nil;
    return [[NSData alloc] initWithBytesNoCopy:bytes length:out.length deallocator:^(void *p,NSUInteger n) {
        munmap(p,n);
    }];
}

static inline NSData *packDrop(NSArray<NSURL *> *urls,uint64_t limit)
{
    return packDropOperation(urls,limit,nil);
}
