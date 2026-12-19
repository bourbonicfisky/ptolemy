// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <sys/stat.h>
#include <errno.h>
#include "snow-bridge.h"

typedef struct {
    const uint8_t *p;
    unsigned remaining,items;
} SnowTree;
static bool readLength(SnowTree *tree,uint32_t *value)
{
    if (tree->remaining<4) return false;
    memcpy(value,tree->p,4);
    tree->p+=4;
    tree->remaining-=4;
    return true;
}
static NSString *unpackNode(SnowTree *tree,NSString *parent,uint32_t length,unsigned depth)
{
    if (depth>SB_DEPTH || ++tree->items>SB_ITEMS) return nil;
    const uint8_t *start=tree->p, *end=memchr(start,0,tree->remaining);
    if (!end || end==start || *start=='.' || end-start>255 ||
        memchr(start,'/',end-start) || memchr(start,':',end-start)) return nil;
    NSString *leaf=[NSString stringWithUTF8String:(const char *)start];
    if (!leaf) return nil;
    NSString *path=[parent stringByAppendingPathComponent:leaf];
    const char *file=path.fileSystemRepresentation;
    if (!file) return nil;
    tree->p=end+1;
    tree->remaining-=(unsigned)(end-start)+1;
    if (length==SB_DIR) {
        if (mkdir(file,0700)) return nil;
        uint32_t child;
        while (readLength(tree,&child)) {
            if (child==SB_END) return leaf;
            if (!unpackNode(tree,path,child,depth+1)) return nil;
        }
        return nil;
    }
    if (length>tree->remaining) return nil;
    int fd=open(file,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);
    if (fd<0) return nil;
    while (length) {
        ssize_t n=write(fd,tree->p,length);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) break;
        tree->p+=n;
        tree->remaining-=(unsigned)n;
        length-=(unsigned)n;
    }
    return close(fd)==0 && !length ? leaf : nil;
}
static bool unpackDrop(const uint8_t *data,unsigned size,NSString *desktop)
{
    SnowTree tree={data,size,0};
    uint32_t root;
    if (!desktop || size>SB_MAX || !readLength(&tree,&root)) return false;
    NSString *tmp=[desktop stringByAppendingPathComponent:
        [@".ptolemy-" stringByAppendingString:[[NSProcessInfo processInfo] globallyUniqueString]]];
    if (!tmp.fileSystemRepresentation || mkdir(tmp.fileSystemRepresentation,0700)) return false;
    NSString *name=unpackNode(&tree,tmp,root,0);
    NSFileManager *fm=[NSFileManager defaultManager];
    // NSFileManager refuses existing destinations. Publish only a complete tree.
    BOOL ok=name && !tree.remaining && [fm moveItemAtPath:[tmp stringByAppendingPathComponent:name]
        toPath:[desktop stringByAppendingPathComponent:name] error:NULL];
    [fm removeItemAtPath:tmp error:NULL];
    return ok;
}
