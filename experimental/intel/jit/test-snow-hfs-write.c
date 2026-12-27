// SPDX-License-Identifier: GPL-2.0-or-later
// usage: test-snow-hfs-write image write round files
//        test-snow-hfs-write folder verify rounds files
//        test-snow-hfs-write image tools expected-result helper-version
//        test-snow-hfs-write image unclean 0 0
// write: adds the sharing helper's two files and `files` more to the raw
// image's HFS+ volume, as round `round`, and replaces the helper's contents.
// verify: compares the mounted volume with what the rounds wrote.
#include "snow-tools-disk.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static bool file_read(void *ctx, uint64_t offset, void *buf, size_t n) { return pread(*(int *)ctx,buf,n,(off_t)offset)==(ssize_t)n; }
static bool file_write(void *ctx, uint64_t offset, const void *buf, size_t n) { return pwrite(*(int *)ctx,buf,n,(off_t)offset)==(ssize_t)n; }

static bool group_begin(void *ctx) { (void)ctx; return true; }
static bool group_end(void *ctx, bool keep) { (void)ctx; return keep; }
static uint32_t rnd(uint32_t *s) { *s=*s*1664525u+1013904223u; return *s>>8; }
// Names of varying length that sort all over the folder, in mixed case.
static void stress_name(char *out, unsigned round, unsigned i)
{
    uint32_t s=round*7919u+i*104729u+1;
    unsigned pad=rnd(&s)%40;
    int n=snprintf(out,64,"%c%c%u-%u",'A'+(int)(rnd(&s)%26),'a'+(int)(rnd(&s)%26),round,i);
    for (unsigned k=0;k<pad;k++) out[n++]=(char)("xY_ -9"[k%6]);
    strcpy(out+n,".txt");
}
static size_t contents(uint8_t *out, unsigned round, unsigned i, size_t limit)
{
    uint32_t s=round*31u+i*17u+5;
    size_t n=i%5==0 ? 0 : 1+rnd(&s)%limit;
    for (size_t k=0;k<n;k++) out[k]=(uint8_t)rnd(&s);
    return n;
}

int main(int argc, char **argv)
{
    assert(argc>=5);
    unsigned round=(unsigned)atoi(argv[3]), files=(unsigned)atoi(argv[4]);
    static uint8_t helper[70000], plist[600], data[64][30000];
    char name[300];
    if (!strcmp(argv[2],"verify")) {
        static uint8_t got[70001];
        char path[1400];
        struct stat st;
        for (unsigned r=1;r<=round;r++)
            for (unsigned i=0;i<files;i++) {
                stress_name(name,r,i);
                snprintf(path,sizeof path,"%s/Stress/%s",argv[1],name);
                size_t n=contents(helper,r,i,sizeof data[0]);
                int fd=open(path,O_RDONLY);
                if (fd<0) { printf("missing %s\n",path); return 1; }
                assert(!fstat(fd,&st) && (st.st_mode&07777)==0644 && S_ISREG(st.st_mode));
                assert(read(fd,got,sizeof got)==(ssize_t)n && !memcmp(got,helper,n));
                close(fd);
            }
        size_t n=contents(helper,round,9999,sizeof helper);
        snprintf(path,sizeof path,"%s/Library/Application Support/Ptolemy/SnowSharing",argv[1]);
        int fd=open(path,O_RDONLY);
        assert(fd>=0 && !fstat(fd,&st) && (st.st_mode&07777)==0755);
        assert(read(fd,got,sizeof got)==(ssize_t)n && !memcmp(got,helper,n));
        close(fd);
        snprintf(path,sizeof path,"%s/Library/LaunchAgents/org.ptolemy.SnowSharing.plist",argv[1]);
        assert(!stat(path,&st) && (st.st_mode&07777)==0644);
        assert(files ? st.st_size==(off_t)contents(plist,1,8888,sizeof plist) : st.st_size==(off_t)sizeof snow_tools_plist-1);
        snprintf(path,sizeof path,"%s/Library/Application Support/Ptolemy",argv[1]);
        assert(!stat(path,&st) && S_ISDIR(st.st_mode) && (st.st_mode&07777)==0755);
        printf("PASS HFS+ writer: %u files in %u rounds read back by this Mac\n",round*files+2,round);
        return 0;
    }
    int fd=open(argv[1],O_RDWR);
    struct stat st;
    assert(fd>=0 && !fstat(fd,&st));
    SnowHfs h;
    SnowHfsEdit e;
    assert(snow_hfs_open(&h,file_read,&fd,(uint64_t)st.st_size));
    if (!strcmp(argv[2],"unclean")) {
        // As a volume that is mounted, or was when the power went.
        uint8_t vh[512];
        assert(file_read(&fd,h.base+1024,vh,sizeof vh));
        snow_hfs_put32(vh+4,snow_hfs32(vh+4)&~0x100u);
        assert(file_write(&fd,h.base+1024,vh,sizeof vh));
        return 0;
    }
    if (!strcmp(argv[2],"tools")) {
        // round: the result expected; files: which helper bytes
        const char *why="";
        size_t n=contents(helper,files,9999,sizeof helper);
        int got=snow_tools_place(&h,helper,n,file_write,group_begin,group_end,&fd,&why);
        if (got!=(int)round) { printf("tools: %d, expected %u (%s)\n",got,round,why); return 1; }
        if (!got) printf("PASS helper left off the volume: %s\n",why);
        return 0;
    }
    bool open_ok=snow_hfs_edit_open(&e,&h);
    if (!open_ok || e.refusal) { printf("refused: %s\n",e.refusal ? e.refusal : "?"); return 1; }
    uint32_t support=snow_hfs_resolve(&e,2,"/Library/Application Support"), agents=snow_hfs_resolve(&e,2,"/Library/LaunchAgents");
    uint32_t stress=snow_hfs_make_folder(&e,2,"Stress");
    assert(support && agents && stress && !snow_hfs_resolve(&e,2,"/Library/Nothing"));
    uint32_t folder=snow_hfs_make_folder(&e,support,"Ptolemy");
    assert(folder && snow_hfs_make_folder(&e,support,"ptolemy")==folder);
    size_t n=contents(helper,round,9999,sizeof helper);
    assert(snow_hfs_put_file(&e,folder,"SnowSharing",helper,n,0755));
    n=contents(plist,1,8888,sizeof plist);
    assert(snow_hfs_put_file(&e,agents,"org.ptolemy.SnowSharing.plist",plist,n,0644));
    // SNOW_HFS_DATA bounds the files of one commit.
    assert(files<=64);
    unsigned done=0;
    while (done<files) {
        for (unsigned k=0;k<SNOW_HFS_DATA-2 && done<files;k++,done++) {
            stress_name(name,round,done);
            n=contents(data[done],round,done,sizeof data[0]);
            if (!snow_hfs_put_file(&e,stress,name,data[done],n,0644)) { printf("refused: %s\n",e.refusal ? e.refusal : "?"); return 1; }
        }
        if (!snow_hfs_edit_commit(&e,file_write,&fd)) { printf("refused: %s\n",e.refusal ? e.refusal : "?"); return 1; }
        snow_hfs_edit_close(&e);
        assert(snow_hfs_open(&h,file_read,&fd,(uint64_t)st.st_size) && snow_hfs_edit_open(&e,&h));
        stress=snow_hfs_resolve(&e,2,"/Stress");
        assert(stress);
    }
    snow_hfs_edit_close(&e);
    assert(!fsync(fd));
    return 0;
}
