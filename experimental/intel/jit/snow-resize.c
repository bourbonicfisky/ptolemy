// SPDX-License-Identifier: GPL-2.0-or-later
// Offline only. The launcher provides a private staging directory, a *copy*
// of any SQLite changes, and an empty sparsebundle. hdiutil owns HFS+ growth.
#define _DARWIN_C_SOURCE
#include "x86-ahci.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { BAND=8<<20, CLUSTER=65536, ENTRIES=CLUSTER/8 };
static uint8_t band[BAND], zero[BAND];
typedef struct {
    uint64_t disk,volume,start;
    uint8_t guid[16];
    SnowEFIVars vars;
} Snapshot;

static void require(bool ok,const char *reason)
{
    if (!ok) { fprintf(stderr,"%s\n",reason); exit(1); }
}
static uint64_t le64(const uint8_t *p)
{
    uint64_t x;
    memcpy(&x,p,8);
    return x;
}
static uint32_t big32(const uint8_t *p)
{
    uint32_t x;
    memcpy(&x,p,4);
    return __builtin_bswap32(x);
}

// Only accept the standard retail layout, with a single HFS+ root after EFI.
static Snapshot inspect(SnowAHCI *disk)
{
    static const uint8_t efi[]={0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,
                                0xba,0x4b,0,0xa0,0xc9,0x3e,0xc9,0x3b};
    Snapshot s={.disk=snow_disk_size(disk)};
    uint8_t gpt[34*512],vh[512],backup[512];
    uint8_t *h=gpt+512,*entries=h+512,*root=entries+128;
    require(snow_root_guid(disk,s.guid) && snow_disk_read(disk,0,gpt,sizeof gpt) &&
            le64(h+24)==1 && le64(h+32)==s.disk/512-1 && le64(h+72)==2 &&
            le64(h+80)==(UINT64_C(128)<<32|128) && !memcmp(entries,efi,16) &&
            !memcmp(root+128,zero,126*128) &&
            snow_disk_read(disk,s.disk-512,backup,sizeof backup) &&
            !memcmp(backup,"EFI PART",8) && le64(backup+24)==s.disk/512-1 &&
            le64(backup+32)==1 && !memcmp(h+56,backup+56,16),
            "Choose a GUID disk with only EFI and a Snow Leopard HFS+ partition.");
    s.start=le64(root+32);
    uint64_t last=le64(root+40);
    require(s.start>le64(entries+40) && last<s.disk/512-33 &&
            snow_disk_read(disk,s.start*512+1024,vh,sizeof vh) && !memcmp(vh,"H+",2),
            "The boot partition must be an unencrypted HFS+ volume.");
    s.volume=(uint64_t)big32(vh+40)*big32(vh+44);
    require(s.volume && s.volume<=(last+1-s.start)*512,"Invalid HFS+ volume length.");
    snow_efi_restore(disk,&s.vars);
    return s;
}
static int create(const char *path)
{
    int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);
    require(fd>=0,"Cannot create a new file in the resize folder.");
    return fd;
}
static void put(int fd,const void *data,size_t n,uint64_t offset)
{
    require(pwrite(fd,data,n,offset)==(ssize_t)n,"Cannot write the larger copy. Check free space.");
}
static void band_path(char path[64],uint64_t offset)
{
    snprintf(path,64,"stage.sparsebundle/bands/%llx",(unsigned long long)(offset/BAND));
}
static void unpack(const char *src,uint64_t bytes)
{
    SnowAHCI disk;
    require(snow_attach(&disk,src) && snow_disk_size(&disk)==bytes,"Cannot open this QCOW2 disk.");
    if (!access("changes.sqlite",F_OK))
        require(snow_save_changes(&disk,"changes.sqlite"),"Cannot open the saved changes for this disk.");
    else require(errno==ENOENT,"Cannot inspect saved changes.");
    Snapshot s=inspect(&disk);
    for (uint64_t off=0;off<bytes;off+=BAND) {
        size_t n=bytes-off<BAND ? bytes-off : BAND;
        require(snow_disk_read(&disk,off,band,n),"Cannot read a block from the source disk.");
        if (!memcmp(band,zero,n)) continue;
        char path[64];
        band_path(path,off);
        int fd=create(path);
        put(fd,band,n,0);
        require(!close(fd),"Cannot finish writing the temporary disk.");
    }
    require(snow_detach(&disk),"Cannot close the saved changes.");
    int fd=create("snapshot");
    put(fd,&s,sizeof s,0);
    require(!close(fd),"Cannot save disk metadata.");
}

// Write a self-contained QCOW2 v3. Physical clusters are allocated in order
// without holes, so every used cluster has refcount one. Never open a
// user-provided backing file or write to an existing target.
static void header32(uint8_t *p,uint32_t n)
{
    n=__builtin_bswap32(n); memcpy(p,&n,4);
}
static void header64(uint8_t *p,uint64_t n)
{
    n=__builtin_bswap64(n); memcpy(p,&n,8);
}
static uint64_t descriptor(uint64_t index)
{
    return __builtin_bswap64((UINT64_C(1)<<63)|index*CLUSTER);
}
static void pack(const char *dst,uint64_t bytes)
{
    Snapshot old;
    int meta=open("snapshot",O_RDONLY|O_NOFOLLOW);
    require(meta>=0 && read(meta,&old,sizeof old)==sizeof old && old.disk<bytes,
            "Only growth is supported.");
    close(meta);
    int fd=create(dst);
    uint64_t count=(bytes+CLUSTER-1)/CLUSTER, tables=(count+ENTRIES-1)/ENTRIES;
    // Reserve enough refcount blocks even for a fully allocated disk.
    uint64_t per=CLUSTER/2, refs=(count+tables+3+ENTRIES+per-1)/per;
    require(tables<=ENTRIES && refs<=ENTRIES,"Disk too large.");
    static uint64_t l1[ENTRIES],l2[ENTRIES],ref[ENTRIES];
    static uint16_t block[CLUSTER/2];
    static uint8_t header[CLUSTER];
    uint64_t next=3+refs, l2index=0, current=UINT64_MAX;
    for (uint64_t off=0;off<bytes;off+=BAND) {
        char path[64];
        band_path(path,off);
        int in=open(path,O_RDONLY|O_NOFOLLOW);
        if (in<0 && errno==ENOENT) continue;
        struct stat st;
        require(in>=0 && !fstat(in,&st) && S_ISREG(st.st_mode) && st.st_size<=BAND &&
                read(in,band,st.st_size)==st.st_size,"Cannot read the resized disk.");
        close(in);
        memset(band+st.st_size,0,BAND-st.st_size);
        for (unsigned at=0;at<st.st_size && off+at<bytes;at+=CLUSTER) {
            if (!memcmp(band+at,zero,CLUSTER)) continue;
            uint64_t i=(off+at)/CLUSTER;
            if (current!=i/ENTRIES) {
                if (l2index) put(fd,l2,CLUSTER,l2index*CLUSTER);
                memset(l2,0,sizeof l2);
                current=i/ENTRIES;
                l2index=next++;
                l1[current]=descriptor(l2index);
            }
            l2[i%ENTRIES]=descriptor(next);
            put(fd,band+at,CLUSTER,next++*CLUSTER);
        }
    }
    if (l2index) put(fd,l2,CLUSTER,l2index*CLUSTER);
    for (uint64_t i=0;i<refs;i++) {
        ref[i]=__builtin_bswap64((3+i)*CLUSTER);
        for (unsigned j=0;j<per;j++) block[j]=i*per+j<next ? 0x100 : 0;
        put(fd,block,CLUSTER,(3+i)*CLUSTER);
    }
    header32(header,0x514649fb); header32(header+4,3);
    header32(header+20,16); header64(header+24,bytes);
    header32(header+36,tables); header64(header+40,CLUSTER);
    header64(header+48,2*CLUSTER); header32(header+56,1);
    header32(header+96,4); header32(header+100,104);
    put(fd,ref,CLUSTER,2*CLUSTER);
    put(fd,l1,CLUSTER,CLUSTER);
    put(fd,header,CLUSTER,0);
    require(!fsync(fd) && !close(fd),"Cannot finish writing the larger disk.");

    SnowAHCI disk;
    require(snow_attach(&disk,dst),"Cannot open the larger disk.");
    Snapshot now=inspect(&disk);
    require(now.disk==bytes && now.start==old.start && !memcmp(now.guid,old.guid,16) &&
            now.volume>old.volume && now.disk-now.volume<=old.disk-old.volume+(1ull<<20),
            "The HFS+ volume did not grow correctly or the partition ID changed.");
    if (memcmp(&old.vars,zero,sizeof old.vars)) {
        char *path=NULL;
        require(asprintf(&path,"%s.ptolemy.sqlite",dst)>0,"Cannot build the saved changes path.");
        int overlay=create(path);
        close(overlay);
        require(snow_save_changes(&disk,path) && snow_efi_capture(&disk,&old.vars),
                "Cannot preserve the firmware variables.");
        free(path);
    }
    require(snow_detach(&disk),"Cannot save the new firmware settings.");
}

int main(int argc,char **argv)
{
    require(argc==5 && !chdir(argv[4]),"Expected operation, absolute disk path, byte count and staging directory.");
    char *end;
    uint64_t bytes=strtoull(argv[3],&end,10);
    require(!*end && bytes>=1ull<<20 && bytes<=1ull<<40 && !(bytes%512),"Invalid disk size.");
    if (!strcmp(argv[1],"export")) unpack(argv[2],bytes);
    else if (!strcmp(argv[1],"import")) pack(argv[2],bytes);
    else require(false,"Unknown resize operation.");
    return 0;
}
