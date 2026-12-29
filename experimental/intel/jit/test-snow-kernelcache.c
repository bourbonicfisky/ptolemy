// SPDX-License-Identifier: GPL-2.0-or-later
// usage: test-snow-kernelcache                      the unpacker alone
//        test-snow-kernelcache make folder          write kernel, good, other
//        test-snow-kernelcache volume image kernel expected|-
#include "snow-kernelcache.h"
#include <assert.h>
#include <fcntl.h>
#include <unistd.h>

static void le32(uint8_t *p, uint32_t v) { for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(v>>8*i); }
static void be32(uint8_t *p, uint32_t v) { for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(v>>(24-8*i)); }

// A thin x86_64 image with nothing but an identifier, then text that repeats.
enum { IMAGE=20000, FAT=4096 };
static void image(uint8_t *p, uint8_t id)
{
    memset(p,0,IMAGE);
    le32(p,0xfeedfacf); le32(p+4,0x01000007); le32(p+12,2);
    le32(p+16,2); le32(p+20,32);
    le32(p+32,0x2a); le32(p+36,8);    // something else first
    le32(p+40,0x1b); le32(p+44,24);
    memset(p+48,id,16);
    for (unsigned i=64;i<IMAGE;i++) p[i]=(uint8_t)(i%97<60 ? i%97 : i*7);
}

// A plain greedy encoder for the format in the header's comment.
static size_t pack(uint8_t *out, const uint8_t *in, size_t n)
{
    size_t w=0, at=0;
    while (at<n) {
        size_t flag=w++;
        out[flag]=0;
        for (unsigned bit=0;bit<8 && at<n;bit++) {
            size_t best=0, from=0;
            for (size_t back=1;back<=at && back<=4000;back++) {
                size_t k=0;
                while (k<18 && at+k<n && in[at-back+k]==in[at+k]) k++;
                if (k>best) { best=k; from=at-back; }
                if (k==18) break;
            }
            if (best>=3) {
                unsigned slot=(unsigned)((from+4096-18)%4096);
                out[w++]=(uint8_t)slot;
                out[w++]=(uint8_t)((slot>>4&0xf0) | (best-3));
                at+=best;
            } else {
                out[flag]|=(uint8_t)(1u<<bit);
                out[w++]=in[at++];
            }
        }
    }
    return w;
}
static size_t cache(uint8_t *out, const uint8_t *in)
{
    memset(out,0,SNOW_KC_HEADER);
    memcpy(out,"complzss",8);
    size_t packed=pack(out+SNOW_KC_HEADER,in,IMAGE);
    be32(out+8,snow_kc_adler(in,IMAGE)); be32(out+12,IMAGE); be32(out+16,(uint32_t)packed);
    return SNOW_KC_HEADER+packed;
}

static bool file_read(void *ctx, uint64_t offset, void *buf, size_t n)
{
    return pread(*(int *)ctx,buf,n,(off_t)offset)==(ssize_t)n;
}
static uint8_t *slurp(const char *path, size_t *n)
{
    FILE *f=fopen(path,"rb");
    assert(f && !fseek(f,0,SEEK_END));
    *n=(size_t)ftell(f);
    rewind(f);
    uint8_t *p=malloc(*n+1);
    assert(p && fread(p,1,*n,f)==*n);
    fclose(f);
    return p;
}
static void spill(const char *folder, const char *name, const uint8_t *p, size_t n)
{
    char path[1024];
    snprintf(path,sizeof path,"%s/%s",folder,name);
    FILE *f=fopen(path,"wb");
    assert(f && fwrite(p,1,n,f)==n && !fclose(f));
}

static uint8_t kernel[FAT+IMAGE], other[IMAGE], file[SNOW_KC_HEADER+2*IMAGE];
int main(int argc, char **argv)
{
    // The kernel on a volume is universal: its x86_64 part comes second.
    be32(kernel,0xcafebabe); be32(kernel+4,2);
    be32(kernel+8,7); be32(kernel+16,2048); be32(kernel+20,16);
    be32(kernel+28,0x01000007); be32(kernel+36,FAT); be32(kernel+40,IMAGE);
    image(kernel+FAT,0x5a);
    image(other,0x5b);
    if (argc==3 && !strcmp(argv[1],"make")) {
        spill(argv[2],"kernel",kernel,sizeof kernel);
        spill(argv[2],"plain",kernel+FAT,IMAGE);
        spill(argv[2],"good",file,cache(file,kernel+FAT));
        spill(argv[2],"other",file,cache(file,other));
        return 0;
    }
    if (argc==5 && !strcmp(argv[1],"volume")) {
        int fd=open(argv[2],O_RDONLY);
        off_t end=lseek(fd,0,SEEK_END);
        SnowHfs h;
        assert(fd>=0 && snow_hfs_open(&h,file_read,&fd,(uint64_t)end));
        size_t n=0, k, e;
        uint8_t *own=slurp(argv[3],&k), *got=snow_kernelcache(&h,own,k,&n);
        if (!strcmp(argv[4],"-")) assert(!got);
        else {
            uint8_t *want=slurp(argv[4],&e);
            assert(got && n==e && !memcmp(got,want,n));
            free(want);
        }
        free(got); free(own);
        return 0;
    }
    uint8_t uuid[16], again[16];
    size_t n=0, bytes=cache(file,kernel+FAT);
    assert(snow_kc_uuid(kernel,sizeof kernel,uuid) && snow_kc_uuid(kernel+FAT,IMAGE,again) && !memcmp(uuid,again,16));
    assert(uuid[0]==0x5a && !snow_kc_uuid(kernel,FAT,again) && !snow_kc_uuid(kernel,4,again) && !snow_kc_uuid(kernel,0,again));
    assert(bytes<SNOW_KC_HEADER+IMAGE); // matches were used
    uint8_t *got=snow_kc_unpack(file,bytes,uuid,&n);
    assert(got && n==IMAGE && !memcmp(got,kernel+FAT,n));
    free(got);
    // Another kernel's cache, a flipped bit, a short file, false sizes.
    memset(again,0x5b,16);
    assert(!snow_kc_unpack(file,bytes,again,&n) && !snow_kc_unpack(file,bytes-1,uuid,&n) && !snow_kc_unpack(file,100,uuid,&n));
    file[bytes/2]^=4;
    assert(!snow_kc_unpack(file,bytes,uuid,&n));
    file[bytes/2]^=4;
    be32(file+12,IMAGE-1); assert(!snow_kc_unpack(file,bytes,uuid,&n));
    be32(file+12,IMAGE+1); assert(!snow_kc_unpack(file,bytes,uuid,&n));
    be32(file+12,UINT32_MAX); assert(!snow_kc_unpack(file,bytes,uuid,&n));
    be32(file+12,IMAGE); be32(file+16,UINT32_MAX); assert(!snow_kc_unpack(file,bytes,uuid,&n));
    // Noise never leaves the buffers (run with the sanitizers).
    uint64_t seed=0x9e3779b97f4a7c15ull;
    for (unsigned i=0;i<20000;i++) {
        size_t in=seed%700, room=(seed>>20)%900;
        uint8_t *a=malloc(in+1), *b=malloc(room+1);
        for (size_t j=0;j<in;j++) { seed^=seed<<13; seed^=seed>>7; seed^=seed<<17; a[j]=(uint8_t)seed; }
        assert(snow_kc_lzss(b,room,a,in)<=room);
        snow_kc_uuid(a,in,again);
        free(a); free(b);
        seed^=seed<<13; seed^=seed>>7; seed^=seed<<17;
    }
    puts("PASS kernel cache: unpacked, refused when damaged, short or another kernel's");
    return 0;
}
