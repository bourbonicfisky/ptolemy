// SPDX-License-Identifier: GPL-2.0-or-later
// Optional native cache in the host user's private Darwin cache directory.
// Trust boundary is the host account. Never take a cache path or key from
// the guest, VM package, shared disk, or environment.
#pragma once
#include <CommonCrypto/CommonHMAC.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>

typedef struct {
    uint8_t uuid[16];
    uint32_t version, size;
} HCIdentity;

static bool hc_identity(HCIdentity *id)
{
    const struct mach_header_64 *m=(const void *)_dyld_get_image_header(0);
    if (!m || m->magic!=MH_MAGIC_64) return false;
    const struct load_command *cmd=(const void *)(m+1);
    for (unsigned i=0;i<m->ncmds;i++) {
        if (cmd->cmd==LC_UUID) {
            memcpy(id->uuid,((const struct uuid_command *)cmd)->uuid,16);
            id->version=1;
            id->size=HC_SETS*sizeof(HVFTemplate);
            return true;
        }
        cmd=(const void *)((const char *)cmd+cmd->cmdsize);
    }
    return false;
}

static bool hc_private(int fd, bool dir, size_t size)
{
    struct stat st;
    return fd>=0 && fstat(fd,&st)==0 && st.st_uid==geteuid() && !(st.st_mode&077) &&
        (dir ? S_ISDIR(st.st_mode) :
         (S_ISREG(st.st_mode) && st.st_nlink==1 && st.st_size==(off_t)size));
}

static bool hc_io(int fd, void *buf, size_t size, bool save)
{
    uint8_t *p=buf;
    while (size) {
        ssize_t n=save ? write(fd,p,size) : read(fd,p,size);
        if (n<=0) return false;
        size-=(size_t)n;
        p+=n;
    }
    return true;
}

static bool hc_transfer(int dir, const HCIdentity *id, const uint8_t key[32], bool save)
{
    const char *file="templates";
    char tmp[48];
    snprintf(tmp,sizeof tmp,"new-%08x-%08x",arc4random(),arc4random());
    int fd=save ? openat(dir,tmp,O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC,0600)
                : openat(dir,file,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if (fd<0) return false;
    uint8_t tag[32], expected[32];
    bool ok=save || (hc_private(fd,false,id->size+sizeof tag) &&
                     hc_io(fd,hc.table,id->size,false) && hc_io(fd,expected,sizeof expected,false));
    if (ok) {
        CCHmacContext ctx;
        CCHmacInit(&ctx,kCCHmacAlgSHA256,key,32);
        CCHmacUpdate(&ctx,id,sizeof *id);
        CCHmacUpdate(&ctx,hc.table,id->size);
        CCHmacFinal(&ctx,tag);
        if (save) ok=hc_io(fd,hc.table,id->size,true) && hc_io(fd,tag,sizeof tag,true);
        else ok=timingsafe_bcmp(tag,expected,sizeof tag)==0;
    }
    if (close(fd)) ok=false;
    if (save) {
        ok=ok && renameat(dir,tmp,dir,file)==0;
        if (!ok) unlinkat(dir,tmp,0);
    } else if (!ok) {
        memset(hc.table,0,id->size);
    } else {
        for (unsigned i=0;i<HC_SETS;i++) hc.table[i].owner=255;
    }
    return ok;
}

static void hc_store(bool save)
{
    HCIdentity id;
    char path[PATH_MAX];
    size_t n=confstr(_CS_DARWIN_USER_CACHE_DIR,path,sizeof path);
    if (!n || n>sizeof path || !hc_identity(&id)) return;
    const int flags=O_DIRECTORY|O_RDONLY|O_NOFOLLOW|O_CLOEXEC;
    int root=open(path,flags);
    if (root<0) return;
    const char *name="org.ptolemy.hvf-v1";
    mkdirat(root,name,0700);
    int dir=openat(root,name,flags);
    close(root);
    if (dir<0) return;
    if (hc_private(dir,true,0)) {
        uint8_t key[32];
        int fd=openat(dir,"key",O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);
        bool ready=false;
        if (fd>=0) {
            ready=hc_private(fd,false,sizeof key) && hc_io(fd,key,sizeof key,false);
            close(fd);
        } else if (save) {
            fd=openat(dir,"key",O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC,0600);
            if (fd>=0) {
                arc4random_buf(key,sizeof key);
                ready=hc_io(fd,key,sizeof key,true);
                close(fd);
            }
        }
        bool ok=ready && hc_transfer(dir,&id,key,save);
        for (unsigned i=0;i<sizeof key;i++) ((volatile uint8_t *)key)[i]=0;
        if (hc.trace) fprintf(stderr,"HVF cache %s %s\n",save?"save":"load",ok?"ok":"miss");
    }
    close(dir);
}
