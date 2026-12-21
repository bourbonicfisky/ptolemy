// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <sys/stat.h>
#include <errno.h>
#include "snow-bridge.h"

typedef struct {
    const uint8_t *p;
    uint64_t remaining;
    unsigned items;
    unsigned buffered,id;
    bool (*fill)(unsigned,unsigned,const uint8_t **);
} SnowTree;
static bool take(SnowTree *tree,void *dst,unsigned n)
{
    if (n>tree->remaining) return false;
    while (n) {
        if (!tree->buffered) {
            unsigned count=MIN(tree->remaining,SB_CHUNK);
            if (!tree->fill || !tree->fill(tree->id,count,&tree->p)) return false;
            tree->buffered=count;
        }
        unsigned part=MIN(n,tree->buffered);
        memcpy(dst,tree->p,part);
        tree->p+=part;
        tree->buffered-=part;
        tree->remaining-=part;
        dst=(uint8_t *)dst+part;
        n-=part;
    }
    return true;
}
static bool readLength(SnowTree *tree,uint32_t *value)
{
    return take(tree,value,4);
}
static NSString *unpackNode(SnowTree *tree,NSString *parent,uint32_t length,unsigned depth)
{
    if (depth>SB_DEPTH || ++tree->items>SB_ITEMS) return nil;
    uint64_t left=length;
    bool exec=length==SB_EXEC;
    if (length==SB_END ||
        (length==SB_WIDE && (!take(tree,&left,8) || left<=SB_MAX || left>SB_TREE_MAX)) ||
        (exec && (!take(tree,&left,8) || left>SB_TREE_MAX))) return nil;
    char name[256];
    unsigned i=0;
    for (;;) {
        if (i==sizeof name || !take(tree,&name[i],1) || name[i]=='/' || name[i]==':') return nil;
        if (!name[i]) break;
        ++i;
    }
    if (!i || name[0]=='.') return nil;
    NSString *leaf=[NSString stringWithUTF8String:name];
    if (!leaf) return nil;
    NSString *path=[parent stringByAppendingPathComponent:leaf];
    const char *file=path.fileSystemRepresentation;
    if (!file) return nil;
    if (length==SB_DIR) {
        if (mkdir(file,0700)) return nil;
        uint32_t child;
        while (readLength(tree,&child)) {
            if (child==SB_END) return leaf;
            if (!unpackNode(tree,path,child,depth+1)) return nil;
        }
        return nil;
    }
    if (left>tree->remaining) return nil;
    int fd=open(file,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,exec ? 0700 : 0600);
    if (fd<0) return nil;
    while (left) {
        if (!tree->buffered) {
            unsigned count=MIN(tree->remaining,SB_CHUNK);
            if (!tree->fill || !tree->fill(tree->id,count,&tree->p)) break;
            tree->buffered=count;
        }
        ssize_t n=write(fd,tree->p,MIN(left,tree->buffered));
        if (n<0 && errno==EINTR) continue;
        if (n<=0) break;
        tree->p+=n;
        tree->buffered-=(unsigned)n;
        tree->remaining-=(unsigned)n;
        left-=(unsigned)n;
    }
    return close(fd)==0 && !left ? leaf : nil;
}
static bool unpackTree(SnowTree tree,NSString *desktop)
{
    uint64_t size=tree.remaining;
    uint32_t root;
    if (!desktop || size>SB_TREE_MAX || !readLength(&tree,&root)) return false;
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
static inline bool unpackDrop(const uint8_t *data,unsigned size,NSString *desktop)
{
    return unpackTree((SnowTree){.p=data,.remaining=size,.buffered=size},desktop);
}
