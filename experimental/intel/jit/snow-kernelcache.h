// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// The startup volume's prelinked kernel: the kernel with this machine's
// drivers already linked in, which the guest's kextcache keeps beside
// Extensions.mkext and a Mac's firmware starts from. Without it the kernel
// unpacks the archive and links every driver again at each boot.
//
// Used only when it is certainly the one the guest would start from: made
// for the installed kernel (same LC_UUID), as new as the Extensions folder
// (kextcache stamps its caches one second past the folder's date, so an
// added or removed driver leaves them stale), and intact (Adler-32).
// Anything else means the plain kernel and the archive, as before.
#include "snow-hfs.h"
#include <stdio.h>
#include <string.h>

enum { SNOW_KC_HEADER=0x180, SNOW_KC_LIMIT=64u<<20 };

static inline uint32_t snow_kc_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}

static uint32_t snow_kc_adler(const uint8_t *p, size_t n)
{
    uint32_t a=1, b=0;
    while (n) {
        size_t run=n<5552 ? n : 5552; // no overflow before the reduction
        n-=run;
        while (run--) { a+=*p++; b+=a; }
        a%=65521; b%=65521;
    }
    return b<<16 | a;
}

// Okumura's LZSS as Apple's kernel caches use it: a 4096-byte window of
// spaces, matches of 3 to 18 bytes. Returns the bytes written.
static size_t snow_kc_lzss(uint8_t *out, size_t room, const uint8_t *in, size_t n)
{
    enum { WINDOW=4096, LONGEST=18 };
    uint8_t window[WINDOW];
    memset(window,' ',sizeof window);
    unsigned r=WINDOW-LONGEST, flags=0;
    size_t at=0, w=0;
    for (;;) {
        flags>>=1;
        if (!(flags&0x100)) {
            if (at>=n) return w;
            flags=in[at++]|0xff00u;
        }
        if (flags&1) {
            if (at>=n || w>=room) return w;
            uint8_t c=in[at++];
            out[w++]=window[r]=c;
            r=(r+1)%WINDOW;
        } else {
            if (n-at<2) return w;
            unsigned from=in[at] | (in[at+1]&0xf0u)<<4, count=(in[at+1]&15u)+3;
            at+=2;
            for (unsigned k=0;k<count;k++) {
                if (w>=room) return w;
                uint8_t c=window[(from+k)%WINDOW];
                out[w++]=window[r]=c;
                r=(r+1)%WINDOW;
            }
        }
    }
}

// LC_UUID of a thin x86_64 image, or of that slice of a universal one.
static bool snow_kc_uuid(const uint8_t *p, size_t n, uint8_t uuid[16])
{
    if (n>=8 && snow_hfs32(p)==0xcafebabe) {
        uint32_t count=snow_hfs32(p+4);
        const uint8_t *file=p;
        size_t bytes=n;
        n=0;
        for (uint32_t i=0;i<count && i<16 && bytes-8>=20*((size_t)i+1);i++) {
            const uint8_t *a=file+8+20*i;
            uint32_t offset=snow_hfs32(a+8), size=snow_hfs32(a+12);
            if (snow_hfs32(a)!=0x01000007 || offset>bytes || size>bytes-offset) continue;
            p=file+offset; n=size;
            break;
        }
    }
    if (n<32 || snow_kc_le32(p)!=0xfeedfacf || snow_kc_le32(p+4)!=0x01000007 || snow_kc_le32(p+20)>n-32) return false;
    const uint8_t *c=p+32, *end=c+snow_kc_le32(p+20);
    for (uint32_t i=0;i<snow_kc_le32(p+16) && end-c>=8;i++) {
        uint32_t size=snow_kc_le32(c+4);
        if (size<8 || size>(size_t)(end-c)) return false;
        if (snow_kc_le32(c)==0x1b && size>=24) { memcpy(uuid,c+8,16); return true; }
        c+=size;
    }
    return false;
}

// The kernel inside a compressed cache file, for the caller to free.
static uint8_t *snow_kc_unpack(const uint8_t *file, size_t bytes, const uint8_t uuid[16], size_t *n)
{
    uint8_t own[16];
    if (bytes<SNOW_KC_HEADER || memcmp(file,"complzss",8)) return NULL;
    uint32_t sum=snow_hfs32(file+8), plain=snow_hfs32(file+12), packed=snow_hfs32(file+16);
    if (!plain || plain>SNOW_KC_LIMIT || packed>bytes-SNOW_KC_HEADER) return NULL;
    uint8_t *image=malloc(plain);
    if (!image) return NULL;
    if (snow_kc_lzss(image,plain,file+SNOW_KC_HEADER,packed)!=plain || snow_kc_adler(image,plain)!=sum ||
        !snow_kc_uuid(image,plain,own) || memcmp(own,uuid,16)) {
        free(image);
        return NULL;
    }
    *n=plain;
    return image;
}

typedef struct { char name[8][32]; unsigned count; } SnowKcNames;
static bool snow_kc_name(void *ctx, const char *name)
{
    // kernelcache_x86_64.XXXXXXXX. An interrupted kextcache leaves the
    // same name with a further suffix behind.
    SnowKcNames *l=ctx;
    if (strlen(name)==27 && strspn(name+19,"0123456789abcdefABCDEF")==8) strcpy(l->name[l->count++],name);
    return l->count<8;
}

// kernel: the volume's own /mach_kernel.
static uint8_t *snow_kernelcache(SnowHfs *h, const uint8_t *kernel, size_t kernel_bytes, size_t *n)
{
    static const char folder[]="/System/Library/Caches/com.apple.kext.caches/Startup";
    SnowHfsItem startup, extensions, cache;
    SnowKcNames names={0};
    uint8_t uuid[16];
    if (!snow_kc_uuid(kernel,kernel_bytes,uuid) || !snow_hfs_item(h,folder,&startup) || !startup.folder ||
        !snow_hfs_item(h,"/System/Library/Extensions",&extensions) || !extensions.folder) return NULL;
    snow_hfs_names(h,startup.id,"kernelcache_x86_64.",snow_kc_name,&names);
    for (unsigned i=0;i<names.count;i++) {
        char path[128];
        size_t bytes;
        int status;
        snprintf(path,sizeof path,"%s/%s",folder,names.name[i]);
        if (!snow_hfs_item(h,path,&cache) || cache.folder || cache.modified!=extensions.modified+1) continue;
        uint8_t *file=snow_hfs_file(h,path,SNOW_KC_LIMIT,&bytes,&status);
        uint8_t *image=file ? snow_kc_unpack(file,bytes,uuid,n) : NULL;
        free(file);
        if (image) return image;
    }
    return NULL;
}
