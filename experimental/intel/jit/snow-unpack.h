// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <sys/stat.h>
#include <errno.h>
#include <unistd.h>
#include <sys/xattr.h>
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
// One attribute of the node at path: its Finder information or, in pieces,
// its resource fork. Never through a link.
static bool unpackAttribute(SnowTree *tree,const char *path)
{
    uint8_t which;
    uint64_t left;
    if (!path || !take(tree,&which,1) || which>1 || !take(tree,&left,8) || left>tree->remaining ||
        (which ? !left || left>SB_MAX : left!=32)) return false;
    uint8_t *part=malloc(SB_CHUNK);
    if (!part) return false;
    bool ok=true;
    for (uint64_t at=0;ok && left;) {
        unsigned n=(unsigned)MIN(left,SB_CHUNK);
        ok=take(tree,part,n) && !setxattr(path,which ? XATTR_RESOURCEFORK_NAME : XATTR_FINDERINFO_NAME,
                                          part,n,(uint32_t)at,XATTR_NOFOLLOW);
        at+=n; left-=n;
    }
    free(part);
    return ok;
}
static NSString *unpackNode(SnowTree *tree,NSString *parent,uint32_t length,unsigned depth)
{
    if (depth>SB_DEPTH || ++tree->items>SB_ITEMS || length==SB_ATTR) return nil;
    uint64_t left=length;
    bool exec=length==SB_EXEC;
    if (length==SB_END ||
        (length==SB_WIDE && (!take(tree,&left,8) || left<=SB_MAX || left>SB_TREE_MAX)) ||
        (exec && (!take(tree,&left,8) || left>SB_TREE_MAX))) return nil;
    char name[256];
    unsigned i=0;
    for (;;) {
        if (i==sizeof name || !take(tree,&name[i],1) || name[i]=='/') return nil;
        if (!name[i]) break;
        ++i;
    }
    if (!i || !strcmp(name,".") || !strcmp(name,"..")) return nil;
    NSString *leaf=[NSString stringWithUTF8String:name];
    if (!leaf) return nil;
    NSString *path=[parent stringByAppendingPathComponent:leaf];
    const char *file=path.fileSystemRepresentation;
    if (!file) return nil;
    if (length==SB_LINK) {
        // A leaf: nothing is ever unpacked below or through it.
        uint32_t n;
        char target[SB_LINK_MAX+1];
        if (!take(tree,&n,4) || !n || n>SB_LINK_MAX || !take(tree,target,n) || memchr(target,0,n)) return nil;
        target[n]=0;
        return symlink(target,file) ? nil : leaf;
    }
    if (length==SB_DIR) {
        if (mkdir(file,0700)) return nil;
        uint32_t child;
        NSString *last=nil;
        while (readLength(tree,&child)) {
            if (child==SB_END) return leaf;
            if (child==SB_ATTR) {
                if (!last || !unpackAttribute(tree,[path stringByAppendingPathComponent:last].fileSystemRepresentation)) return nil;
                continue;
            }
            if (!(last=unpackNode(tree,path,child,depth+1))) return nil;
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
    NSString *made=name ? [tmp stringByAppendingPathComponent:name] : nil;
    uint32_t tag;
    while (made && tree.remaining)
        if (!readLength(&tree,&tag) || tag!=SB_ATTR || !unpackAttribute(&tree,made.fileSystemRepresentation)) made=nil;
    // Publish only a complete tree, and never over what is there: a taken
    // name gets the next free number, as in the Finder.
    BOOL ok=NO;
    for (unsigned n=1;made && !ok && n<1000;n++) {
        NSString *leaf=name;
        if (n>1) {
            NSString *ext=name.pathExtension;
            leaf=[name.stringByDeletingPathExtension stringByAppendingFormat:@" %u",n];
            if (ext.length) leaf=[leaf stringByAppendingPathExtension:ext];
        }
        const char *to=[desktop stringByAppendingPathComponent:leaf].fileSystemRepresentation;
        struct stat st;
        if (!to) break;
        if (!lstat(to,&st)) continue;
        // rename() would replace an empty folder or a file made meanwhile.
        ok=[fm moveItemAtPath:made toPath:[desktop stringByAppendingPathComponent:leaf] error:NULL];
        if (!ok && lstat(to,&st)) break;
    }
    [fm removeItemAtPath:tmp error:NULL];
    return ok;
}
static inline bool unpackDrop(const uint8_t *data,unsigned size,NSString *desktop)
{
    return unpackTree((SnowTree){.p=data,.remaining=size,.buffered=size},desktop);
}
