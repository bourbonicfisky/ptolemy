// SPDX-License-Identifier: GPL-2.0-or-later
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "xnu-usb.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <time.h>

static uint8_t ram[32768+1024*1024];
static X86Memory mem = { .ram=ram, .size=sizeof(ram) };
static SnowAHCI board;

static void put(uint8_t *p, uint32_t v)
{
    memcpy(p,&v,4);
}

static void reg(unsigned off, uint32_t v)
{
    uint64_t val = v;
    assert(board.bus.mmio(&board.bus,&mem,0xf8000000+off,4,&val,true));
}

static void issue(unsigned cmd, unsigned lba, unsigned buf)
{
    uint8_t *list = ram+4096, *fis = ram+12288;
    put(list,0x20005 | (cmd==0x35 ? 64 : 0));
    put(list+8,12288);
    put(fis,0x8027 | cmd<<16);
    put(fis+4,lba);
    put(fis+12,1);
    put(fis+128,buf);
    put(fis+140,255);
    put(fis+144,16384+256);
    put(fis+156,255);
    reg(0x138,1);
}

static void check_scattered_read(void)
{
    // Compare a sector-offset request spanning two pages against separate
    // reads. Split both pages across noncontiguous guest DMA buffers.
    uint8_t expected[7680];
    for (unsigned i=0;i<15;i++) {
        issue(0x25,i+1,16384);
        memcpy(expected+512*i,ram+16384,512);
    }
    const unsigned addr[]={24576,16384,26624}, size[]={510,4096,3074};
    uint8_t *list=ram+4096,*fis=ram+12288;
    put(list,0x30005);
    put(list+8,12288);
    put(fis,0x8027 | 0x25<<16);
    put(fis+4,1);
    put(fis+12,15);
    for (unsigned i=0;i<3;i++) {
        memset(ram+addr[i],0xcc,size[i]);
        put(fis+128+16*i,addr[i]);
        put(fis+140+16*i,size[i]-1);
    }
    reg(0x138,1);
    assert(!board.failures && board.port[8]==0x50);
    unsigned offset=0;
    for (unsigned i=0;i<3;i++) {
        assert(!memcmp(expected+offset,ram+addr[i],size[i]));
        offset+=size[i];
    }
}

static void page_io(unsigned cmd,unsigned lba)
{
    uint8_t *list=ram+4096,*fis=ram+12288;
    put(list,0x10005 | (cmd==0x35 ? 64 : 0));
    put(list+8,12288);
    put(fis,0x8027 | cmd<<16);
    put(fis+4,lba);
    put(fis+12,8);
    put(fis+128,16384);
    put(fis+140,4095);
    reg(0x138,1);
}

static void start(const char *path)
{
    assert(snow_attach(&board,path));
    uint64_t vendor = 0;
    assert(board.bus.config(&board.bus,0x2800,4,&vendor,false) && vendor == 0x26818086);
    uint64_t value=0;
    assert(board.bus.config(&board.bus,0x1008,4,&value,false) && (value>>8)==0x030000);
    assert(board.bus.config(&board.bus,0x1010,4,&value,false) && value==(X86_VIDEO_BASE|8));
    value=UINT32_MAX;
    assert(board.bus.config(&board.bus,0x1010,4,&value,true));
    assert(board.bus.config(&board.bus,0x1010,4,&value,false) && value==0xffc00008);
    value=X86_VIDEO_BASE;
    assert(board.bus.config(&board.bus,0x1010,4,&value,true));
    assert(board.video[4]==(X86_VIDEO_BASE|8));
    reg(4,0x80000002);
    reg(0x100,4096);
    reg(0x108,8192);
    reg(0x114,0xffffffff);
    reg(0x118,17);
}

static double now(void)
{
    struct timespec ts;
    assert(clock_gettime(CLOCK_MONOTONIC,&ts)==0);
    return ts.tv_sec+ts.tv_nsec*1e-9;
}

// Repeated 1 MiB reads through 256 scatter entries. Check both a sparse
// base with no saved rows and a fully saved extent, using identical DMA.
static void bench_range(void)
{
    char overlay[]="bench-range.XXXXXX";
    int fd=mkstemp(overlay);
    assert(fd>=0 && !close(fd));
    assert(snow_save_changes(&board,overlay));
    uint8_t *list=ram+4096,*fis=ram+12288,*buffer=ram+32768;
    put(list+8,12288);
    put(fis+12,2048);
    for (unsigned i=0;i<256;i++) {
        put(fis+128+16*i,32768+4096*i);
        put(fis+140+16*i,4095);
    }
    for (unsigned saved=0;saved<2;saved++) {
        if (saved) {
            for (unsigned i=0;i<256;i++) memset(buffer+4096*i,i,4096);
            put(list,(256<<16)|69);
            put(fis,0x8027 | 0x35<<16);
            reg(0x138,1);
            assert(!board.failures && board.written_sectors==2048);
        }
        memset(buffer,0xcc,1024*1024);
        put(list,(256<<16)|5);
        put(fis,0x8027 | 0x25<<16);
        reg(0x138,1);
        double start_time=now();
        for (unsigned j=0;j<256;j++) reg(0x138,1);
        double elapsed=now()-start_time;
        assert(!board.failures);
        for (unsigned i=0;i<1024*1024;i++)
            assert(buffer[i]==(saved ? i/4096 : i<4096 ? 0x55u : 0u));
        printf("saved=%u read_256MiB_ms=%.3f\n",saved,elapsed*1000);
    }
    assert(snow_detach(&board) && !unlink(overlay));
}

// Run in a scratch directory on the volume being measured. All operations
// use the same two-fragment ATA requests as the correctness tests.
static void bench_overlay(void)
{
    char overlay[]="bench-overlay.XXXXXX";
    int fd=mkstemp(overlay);
    assert(fd>=0 && !close(fd));
    assert(snow_save_changes(&board,overlay));
    double start_time=now();
    for (unsigned i=0;i<50000;i++) {
        issue(0x25,i%8,16384);
        assert(ram[16384]==0x55 && ram[16895]==0x55);
    }
    double reads=now()-start_time;
    memset(ram+16384,0x47,512);
    issue(0x35,0,16384);
    start_time=now();
    for (unsigned i=0;i<100;i++) issue(0x35,0,16384);
    double repeats=now()-start_time;
    start_time=now();
    for (unsigned i=0;i<100;i++) {
        memset(ram+16384,i,512);
        issue(0x35,0,16384);
    }
    double changes=now()-start_time;
    assert(!board.failures && board.written_sectors==201 && snow_detach(&board));
    assert(!unlink(overlay));
    printf("reads_ms=%.3f unchanged_ms=%.3f changed_ms=%.3f\n",
           reads*1000,repeats*1000,changes*1000);
}

#ifdef PT_AHCI_TEST
#include <dispatch/dispatch.h>
extern void snow_test_commit_hook(SnowAHCI *,int (*)(void *));
static dispatch_semaphore_t entered, resume;
static int veto(void *unused) { (void)unused; return 1; }
static int hold_commit(void *unused)
{
    (void)unused;
    dispatch_semaphore_signal(entered);
    // Bound the wait so a blocking poll fails the test instead of hanging.
    assert(!dispatch_semaphore_wait(resume,dispatch_time(DISPATCH_TIME_NOW,5*NSEC_PER_SEC)));
    return 0;
}
#endif

int main(int argc, char **argv)
{
    if (argc==5 && !strcmp(argv[1],"--interrupt-save")) {
        bool async_save=!strcmp(argv[4],"async");
        start(argv[2]);
        assert(snow_save_changes(&board,argv[3]));
        if (async_save) assert(snow_async_enable(&board,NULL));
        memset(ram+16384,async_save ? 0x96 : 0x95,512);
        issue(0x35,5,16384);
        if (async_save) assert(board.port[14]==1 && !board.written_sectors);
        snow_ahci_poll(&board,true);
        assert(!board.failures && board.written_sectors==1);
        _exit(0); // Simulate a process exit before SQLite close/checkpoint.
    }
    bool bench=argc==2 && !strcmp(argv[1],"--bench-overlay");
    bool range=argc==2 && !strcmp(argv[1],"--bench-range");
    if (argc == 2 && !bench && !range) {
        start(argv[1]);
        issue(0x25,1,16384);
        assert(!memcmp(ram+16384,"EFI PART",8));
        issue(0x25,409642,16384);
        assert(!memcmp(ram+16384,"H+",2));
        assert(snow_detach(&board));
        puts("PASS Snow Leopard partition table and HFS+ through AHCI DMA");
        return 0;
    }
    char path[] = "test-media.XXXXXX";
    int fd=mkstemp(path);
    assert(fd >= 0);
    uint8_t disk[16384]={0x51,0x46,0x49,0xfb};
    disk[7]=3; disk[23]=12; disk[30]=32; disk[39]=1;
    if (range) { disk[29]=16; disk[30]=0; }
    disk[46]=16; disk[103]=104;
    disk[4096+6]=32; disk[8192+6]=48;
    memset(disk+12288,0x55,4096);
    assert(write(fd,disk,sizeof(disk))==sizeof(disk));
    start(path);
    if (bench || range) {
        if (range) bench_range();
        else bench_overlay();
        assert(!close(fd) && !unlink(path));
        return 0;
    }
    uint8_t guid[16];
    assert(!snow_root_guid(&board,guid));
    // Populate only the temporary overlay. Disk data remains unchanged.
    memset(ram+16384,0,512);
    memcpy(ram+16384,"EFI PART",8);
    put(ram+16384+72,2);
    put(ram+16384+80,2);
    put(ram+16384+84,128);
    issue(0x35,1,16384);
    memset(ram+16384,0,512);
    uint8_t *entry=ram+16384+128;
    const uint8_t hfs[]={0,0x53,0x46,0x48,0,0,0xaa,0x11,0xaa,0x11,0,0x30,0x65,0x43,0xec,0xac};
    memcpy(entry,hfs,sizeof hfs);
    put(entry+32,4); put(entry+40,15);
    issue(0x35,2,16384);
    assert(!snow_root_guid(&board,guid)); // GUID is zero
    for (unsigned j=0;j<16;j++) entry[16+j]=j;
    issue(0x35,2,16384);
    const uint8_t expected[]={3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
    assert(snow_root_guid(&board,guid) && !memcmp(guid,expected,16));
    put(entry+40,16);
    issue(0x35,2,16384);
    assert(!snow_root_guid(&board,guid)); // extends past disk
    assert(snow_detach(&board));
    start(path);
    assert(!snow_root_guid(&board,guid));
    puts("PASS GPT root GUID, overlay, byte order and bounds");
    issue(0xec,0,16384);
    assert(!board.failures && ram[16384+200]==16 && board.bus.levels==(1u<<19));
    reg(0x110,3);
    reg(8,1);
    assert(!board.bus.levels);
    issue(0x25,4,16384);
    assert(ram[16384]==0x55 && ram[16895]==0x55);
    memset(ram+16384,0xaa,512);
    issue(0x35,4,16384);
    memset(ram+16384,0,512);
    issue(0x25,4,16384);
    assert(ram[16384]==0xaa && ram[16895]==0xaa);
    issue(0x25,10,16384);
    assert(!ram[16384] && !ram[16895]);
    assert(!board.failures && board.written_sectors==1);
    issue(0x25,16,16384);
    issue(0x25,4,sizeof(ram)-2);
    assert(board.failures==2 && board.port[8]==0x451);
    // A guest restart carries a temporary session's changes to the next attach.
    int carry=snow_changes_export(&board);
    assert(carry>=0);
    assert(snow_detach(&board));
    start(path);
    assert(snow_changes_import(&board,carry));
    issue(0x25,4,16384);
    assert(ram[16384]==0xaa && ram[16895]==0xaa);
    issue(0x25,10,16384);
    assert(!ram[16384] && !board.failures);
    assert(!snow_changes_import(&board,open("/dev/null",O_RDONLY))); // only before the first command
    assert(snow_detach(&board));
    start(path);
    char junk[]="carry.XXXXXX";
    int bad=mkstemp(junk);
    assert(bad>=0 && !unlink(junk) && write(bad,"not a carry file",16)==16 && !lseek(bad,0,SEEK_SET));
    assert(!snow_changes_import(&board,bad));
    issue(0x25,4,16384);
    assert(ram[16384]==0x55 && !board.failures);
    puts("PASS temporary changes carried across a restart, rejected when late or malformed");
    assert(snow_detach(&board));
    start(path);
    char overlay[]="changes.XXXXXX";
    int changes=mkstemp(overlay);
    assert(changes>=0);
    close(changes);
    assert(snow_save_changes(&board,overlay));
    SnowAHCI other;
    assert(snow_attach(&other,path));
    assert(!snow_save_changes(&other,overlay));
    snow_detach(&other);
    memset(ram+16384,0x72,512);
    issue(0x35,4,16384);
    assert(!board.failures);
#ifdef PT_XNU_PROFILE
    assert(board.transactions==1 && !board.unchanged);
    assert(board.commit_ns==board.max_commit_ns && board.max_commit_ns<=board.max_service_ns);
    assert(board.commit_ns<=board.write_ns && board.write_ns<=board.service_ns);
#endif
    put(ram+4096,5); // no PRDT for STANDBY IMMEDIATE
    put(ram+12288,0x8027 | (0xe6 << 16));
    reg(0x138,1);
    assert(!board.failures && board.port[8]==0x50 && board.written_sectors==1);
    put(ram+12288,0x8027 | (0xe0 << 16));
    reg(0x138,1);
    assert(!board.failures && board.port[8]==0x50 && board.written_sectors==1);
    assert(snow_detach(&board));
    start(path);
    assert(snow_save_changes(&board,overlay));
    memset(ram+16384,0,512);
    issue(0x25,4,16384);
    assert(!board.failures && ram[16384]==0x72 && ram[16895]==0x72);
    issue(0x25,5,16384);
    assert(!board.failures && ram[16384]==0x55);
    assert(snow_detach(&board));
    start(path);
    issue(0x25,4,16384);
    assert(!board.failures && ram[16384]==0x55);
    assert(snow_detach(&board));
    // Exercise migration from an existing rollback-journal save, and
    // recovery of an acknowledged command after abrupt process exit.
    sqlite3 *db=NULL;
    assert(sqlite3_open(overlay,&db)==SQLITE_OK);
    assert(sqlite3_exec(db,"PRAGMA journal_mode=DELETE",NULL,NULL,NULL)==SQLITE_OK);
    assert(sqlite3_close(db)==SQLITE_OK);
    for (int mode=0;mode<2;mode++) {
        pid_t child=fork();
        assert(child>=0);
        if (!child) {
            execlp(argv[0],argv[0],"--interrupt-save",path,overlay,mode ? "async" : "sync",(char *)NULL);
            _exit(127);
        }
        int status;
        assert(waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==0);
        char wal[sizeof overlay+4];
        snprintf(wal,sizeof wal,"%s-wal",overlay);
        struct stat st;
        assert(!stat(wal,&st) && st.st_size>32);
        start(path);
        assert(snow_save_changes(&board,overlay));
        issue(0x25,4,16384);
        assert(!board.failures && ram[16384]==0x72 && ram[16895]==0x72);
        issue(0x25,5,16384);
        assert(!board.failures && ram[16384]==0x95+mode && ram[16895]==0x95+mode);
        assert(snow_detach(&board));
        assert(access(wal,F_OK)!=0);
    }
    puts("PASS rollback save upgrade, interrupted WAL recovery and clean checkpoint");
    // Fail the second 256-byte DMA part after the first has already
    // updated the same page. Neither half may survive the ATA error.
    assert(sqlite3_open(overlay,&db)==SQLITE_OK);
    assert(sqlite3_exec(db,"CREATE TRIGGER fail_second BEFORE INSERT ON pages "
                           "WHEN substr(NEW.data,3329,1)=x'cd' "
                           "BEGIN SELECT RAISE(ABORT,'second part'); END",
                        NULL,NULL,NULL)==SQLITE_OK);
    assert(sqlite3_close(db)==SQLITE_OK);
    start(path);
    assert(snow_save_changes(&board,overlay));
    memset(ram+16384,0xab,256);
    memset(ram+16640,0xcd,256);
    issue(0x35,6,16384);
    assert(board.failures==1 && !board.written_sectors);
#ifdef PT_XNU_PROFILE
    assert(!board.transactions && !board.commit_ns);
#endif
    assert(snow_detach(&board));
    start(path);
    assert(snow_save_changes(&board,overlay));
    issue(0x25,6,16384);
    assert(!board.failures);
    for (unsigned i=0;i<512;i++) assert(ram[16384+i]==0x55);
    assert(snow_detach(&board));
    puts("PASS failed second DMA part rolled back the full ATA write");
    // Reject every row mutation. Identical fragments (including a sparse
    // base page) must still succeed without creating an overlay row.
    assert(sqlite3_open(overlay,&db)==SQLITE_OK);
    assert(sqlite3_exec(db,"CREATE TRIGGER reject_write BEFORE INSERT ON pages "
                           "BEGIN SELECT RAISE(ABORT,'unexpected change'); END",
                        NULL,NULL,NULL)==SQLITE_OK);
    assert(sqlite3_close(db)==SQLITE_OK);
    start(path);
    assert(snow_save_changes(&board,overlay));
    check_scattered_read();
    page_io(0x25,0);
    page_io(0x35,0);
    issue(0x25,4,16384);
    issue(0x35,4,16384);
    page_io(0x25,8);
    for (unsigned i=0;i<4096;i++) assert(!ram[16384+i]);
    page_io(0x35,8);
    assert(!board.failures && board.written_sectors==17);
    ram[16384+511]=1;
    issue(0x35,8,16384);
    assert(board.failures==1 && board.written_sectors==17);
    assert(snow_detach(&board));
    assert(sqlite3_open(overlay,&db)==SQLITE_OK);
    assert(sqlite3_exec(db,"DROP TRIGGER reject_write",NULL,NULL,NULL)==SQLITE_OK);
    assert(sqlite3_close(db)==SQLITE_OK);
    start(path);
    assert(snow_save_changes(&board,overlay));
    for (unsigned i=0;i<4096;i++) ram[16384+i]=(uint8_t)i;
    page_io(0x35,8);
    memset(ram+16384,0,4096);
    page_io(0x25,8);
    for (unsigned i=0;i<4096;i++) assert(ram[16384+i]==(uint8_t)i);
    // The first half matches. The second must still be persisted.
    memset(ram+16640,0xef,256);
    issue(0x35,8,16384);
    assert(!board.failures && board.written_sectors==9);
    assert(snow_detach(&board));
    start(path);
    assert(snow_save_changes(&board,overlay));
    check_scattered_read();
    page_io(0x25,8);
    for (unsigned i=0;i<4096;i++)
        assert(ram[16384+i]==(i>=256 && i<512 ? 0xef : (uint8_t)i));
    assert(!board.failures && snow_detach(&board));
    puts("PASS unchanged DMA fragments, sparse base reads and whole-page overlay writes");
    start(path);
    assert(snow_save_changes(&board,overlay));
    X86SMP clock={0};
    assert(snow_async_enable(&board,&clock));
#ifdef PT_AHCI_TEST
    snow_test_commit_hook(&board,veto);
    memset(ram+16384,0x31,512);
    put(ram+4100,0);
    issue(0x35,4,16384);
    assert(!(board.bus.levels & (1u<<19)));
    assert(clock.disk_wait && board.port[14]==1 && !board.port[4] && !board.written_sectors);
    snow_ahci_poll(&board,true);
    assert(!clock.disk_wait && !board.port[14] && board.failures==1 && board.port[8]==0x451);
    assert(board.bus.levels & (1u<<19));
    assert(ram[8192+66]==0x51 && ram[8192+67]==4);
    assert(!board.written_sectors && ram[4101]==0);
    snow_test_commit_hook(&board,NULL);
#endif
    issue(0x25,4,16384);
    assert(ram[16384]==0x72 && ram[16895]==0x72);
    memset(ram+16384,0xa1,512);
    put(ram+4100,0);
    reg(0x110,0xffffffff);
    issue(0x35,4,16384);
    assert(board.port[14]==1 && !board.written_sectors && !ram[4101]);
    memset(ram+16384,0xbb,512);
    // A subsequent command must observe the completed write.
    issue(0x25,4,16384);
    assert(!clock.disk_wait && board.written_sectors==1 && board.port[8]==0x50);
    assert(ram[16384]==0xa1 && ram[16895]==0xa1);
    memset(ram+16384,0x43,512);
    issue(0x35,4,16384);
    assert(clock.disk_wait && snow_detach(&board) && !clock.disk_wait);
    start(path);
    assert(snow_save_changes(&board,overlay));
    issue(0x25,4,16384);
    assert(ram[16384]==0x43 && ram[16895]==0x43);
    assert(snow_detach(&board));
#ifdef PT_AHCI_TEST
    // An immediate close can join a failed commit without another device
    // poll. Report the failure and leave the last durable sector intact.
    start(path);
    assert(snow_save_changes(&board,overlay));
    assert(snow_async_enable(&board,&clock));
    snow_test_commit_hook(&board,veto);
    memset(ram+16384,0xc7,512);
    issue(0x35,4,16384);
    assert(clock.disk_wait && !snow_detach(&board) && !clock.disk_wait);
    start(path);
    assert(snow_save_changes(&board,overlay));
    issue(0x25,4,16384);
    for (unsigned i=0;i<512;i++) assert(ram[16384+i]==0x43);
    assert(!board.failures && snow_detach(&board));
    puts("PASS failed pending commit at shutdown preserves the last saved sector");
    start(path);
    assert(snow_save_changes(&board,overlay));
    assert(snow_async_enable(&board,&clock));
    entered=dispatch_semaphore_create(0);
    resume=dispatch_semaphore_create(0);
    snow_test_commit_hook(&board,hold_commit);
    memset(ram+16384,0x29,512);
    issue(0x35,4,16384);
    assert(!dispatch_semaphore_wait(entered,dispatch_time(DISPATCH_TIME_NOW,5*NSEC_PER_SEC)));
    for (unsigned i=0;i<1000;i++) {
        snow_ahci_poll(&board,false);
        uint64_t ci=0;
        assert(board.bus.mmio(&board.bus,&mem,0xf8000138,4,&ci,false) && ci==1);
        assert(clock.disk_wait && !board.written_sectors && !board.port[4]);
    }
    dispatch_semaphore_signal(resume);
    snow_ahci_poll(&board,true);
    assert(!clock.disk_wait && board.written_sectors==1 && !board.port[14]);
    snow_test_commit_hook(&board,NULL);
    assert(!board.failures && snow_detach(&board));
    dispatch_release(entered);
    dispatch_release(resume);
    puts("PASS device polls and command status reads during a blocked commit");
#endif
    puts("PASS pending AHCI write, commit veto, ordered DMA and detach drain");
    // A short saved blob is corruption, never a hole in the overlay.
    assert(sqlite3_open(overlay,&db)==SQLITE_OK);
    assert(sqlite3_exec(db,"UPDATE pages SET data=zeroblob(4) WHERE id=1",
                        NULL,NULL,NULL)==SQLITE_OK && sqlite3_changes(db)==1);
    assert(sqlite3_close(db)==SQLITE_OK);
    start(path);
    assert(snow_save_changes(&board,overlay));
    put(ram+4096,0x10005);
    put(ram+4104,12288);
    put(ram+12288,0x8027 | 0x25<<16);
    put(ram+12292,0);
    put(ram+12300,16);
    put(ram+12416,16384);
    put(ram+12428,8191);
    reg(0x138,1);
    assert(board.failures==1 && board.port[8]==0x451);
    // The failed cursor must not prevent a subsequent valid DMA read.
    issue(0x25,0,16384);
    assert(board.failures==1 && board.port[8]==0x50 && ram[16384]==0x55);
    assert(snow_detach(&board));
    puts("PASS scattered saved reads, sparse base fallback and malformed row recovery");
    uint8_t marker=1;
    assert(pwrite(fd,&marker,1,99)==1);
    start(path);
    assert(!snow_save_changes(&board,overlay));
    assert(snow_detach(&board));
    assert(pwrite(fd,disk+99,1,99)==1);
    assert(unlink(overlay)==0);
    puts("PASS saved AHCI pages, exclusive lock, base isolation and identity");
    SnowBoard usb={0};
    assert(snow_attach(&usb.sata,path));
    snow_usb_init(&usb,&mem);
    X86Bus *bus=&usb.sata.bus;
    uint64_t v=0;
    assert(bus->config(bus,0x2008,4,&v,false) && (v>>8)==0xc0310);
    assert(bus->config(bus,0x2010,4,&v,false));
    unsigned bar=v;
    assert(bus->mmio(bus,&mem,bar,4,&v,false) && v==0x10);
    v=6;
    assert(bus->config(bus,0x2004,2,&v,true) && usb.ohci.bus_master);
    for (unsigned i=0;i<3;i++)
        assert(bus->mmio(bus,&mem,bar+0x54+i*4,4,&v,false) && (v&1));
    v=0x8000;
    assert(bus->mmio(bus,&mem,bar+0x50,4,&v,true));
    assert(bus->mmio(bus,&mem,bar+0x50,4,&v,false) && (v&0x8000));
    v=0x80000000;
    assert(bus->mmio(bus,&mem,bar+0x50,4,&v,true));
    assert(bus->mmio(bus,&mem,bar+0x50,4,&v,false) && !(v&0x8000));
    v=0x80;
    assert(bus->mmio(bus,&mem,bar+4,4,&v,true));
    v=0x80000004;
    assert(bus->mmio(bus,&mem,bar+16,4,&v,true));
    snow_usb_tick(&usb,2000000);
    assert(bus->levels==(1u<<18));
    v=4;
    assert(bus->mmio(bus,&mem,bar+12,4,&v,true) && !bus->levels);
    snow_usb_destroy(&usb);
    snow_detach(&usb.sata);
    uint8_t after[sizeof(disk)];
    assert(pread(fd,after,sizeof(disk),0)==sizeof(disk) && !memcmp(after,disk,sizeof(disk)));
    disk[15]=1; // backing file
    assert(pwrite(fd,disk,104,0)==104);
    assert(!snow_attach(&board,path));
    close(fd);
    unlink(path);
    puts("PASS PCI USB controller, HID ports, frame IRQ, AHCI identify, split DMA, IRQ, bounded transfers and volatile QCOW2 writes");
}
