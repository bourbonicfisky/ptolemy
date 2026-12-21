// SPDX-License-Identifier: GPL-2.0-or-later
// usage: test-snow-hfs image [path expected-file]...
// Reads each path from the image's first HFS+ volume and compares it with
// the host's copy. With no pairs it prints what it found.
#include "snow-hfs.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/disk.h>
#include <sys/ioctl.h>
#include <unistd.h>

static bool file_read(void *ctx, uint64_t offset, void *buf, size_t n)
{
    // Raw devices want whole sectors.
    int fd=*(int *)ctx;
    uint64_t first=offset&~UINT64_C(4095), end=(offset+n+4095)&~UINT64_C(4095);
    uint8_t *block=malloc(end-first);
    bool ok=block && pread(fd,block,end-first,(off_t)first)==(ssize_t)(end-first);
    if (ok) memcpy(buf,block+(offset-first),n);
    free(block);
    return ok;
}

int main(int argc, char **argv)
{
    assert(argc>=2 && argc%2==0);
    int fd=open(argv[1],O_RDONLY);
    struct stat st;
    assert(fd>=0 && !fstat(fd,&st));
    uint64_t bytes=(uint64_t)st.st_size;
    if (!S_ISREG(st.st_mode)) {
        uint32_t size=0;
        uint64_t count=0;
        assert(!ioctl(fd,DKIOCGETBLOCKSIZE,&size) && !ioctl(fd,DKIOCGETBLOCKCOUNT,&count));
        bytes=size*count;
    }
    SnowHfs h;
    assert(snow_hfs_open(&h,file_read,&fd,bytes));
    uint8_t guid[16];
    assert(snow_hfs_root_guid(&h,guid)==h.gpt);
    if (h.gpt) {
        // A startup volume need not be disk0s2. Match the identifier
        // in the exact partition entry from which the kernel was read.
        uint8_t header[512],entry[128];
        assert(file_read(&fd,512,header,sizeof header));
        uint64_t table;
        uint32_t stride;
        memcpy(&table,header+72,8);
        memcpy(&stride,header+84,4);
        assert(file_read(&fd,table*512+(uint64_t)(h.partition-1)*stride,entry,sizeof entry));
        const unsigned order[]={3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
        for (unsigned i=0;i<16;i++) assert(guid[i]==entry[16+order[i]]);
        SnowHfs absent=h;
        memset(absent.guid,0,sizeof absent.guid);
        assert(!snow_hfs_root_guid(&absent,guid));
    }
    printf("volume at %llu, %llu bytes, partition %u (%s, %llu bytes), block %u, catalog node %u\n",
           (unsigned long long)h.base,(unsigned long long)h.bytes,h.partition,h.gpt ? "GPT" : h.partition ? "APM" : "none",
           (unsigned long long)h.partition_bytes,h.block,h.catalog_node);
    int status;
    size_t n;
    for (int i=2;i<argc;i+=2) {
        uint8_t *data=snow_hfs_file(&h,argv[i],(size_t)1<<30,&n,&status);
        if (!strcmp(argv[i+1],"-missing")) { assert(!data && status==SNOW_HFS_MISSING); continue; }
        if (!strcmp(argv[i+1],"-compressed")) { assert(!data && status==SNOW_HFS_COMPRESSED); continue; }
        if (!strcmp(argv[i+1],"-fragmented")) {
            // More than eight extents: the rest came from the overflow file.
            unsigned before=snow_hfs_overflows;
            free(snow_hfs_file(&h,argv[i],(size_t)1<<30,&n,&status));
            assert(status==SNOW_HFS_OK && snow_hfs_overflows>before);
            continue;
        }
        if (!strcmp(argv[i+1],"-size")) { printf("%s: status %d, %zu bytes\n",argv[i],status,n); free(data); continue; }
        FILE *f=fopen(argv[i+1],"rb");
        assert(f && data && status==SNOW_HFS_OK);
        uint8_t *want=malloc(n+1);
        assert(want && fread(want,1,n+1,f)==n && !memcmp(want,data,n));
        fclose(f); free(want); free(data);
    }
    assert(!snow_hfs_file(&h,"/",16,&n,&status) && !snow_hfs_file(&h,"",16,&n,&status));
    if (argc>2) puts("PASS HFS+ reader: partition maps, catalog descent by path without case, fragmented forks, limits");
    return 0;
}
