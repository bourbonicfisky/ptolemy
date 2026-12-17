// SPDX-License-Identifier: GPL-2.0-or-later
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

static uint8_t ram[32768];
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

int main(int argc, char **argv)
{
    if (argc==4 && !strcmp(argv[1],"--interrupt-save")) {
        start(argv[2]);
        assert(snow_save_changes(&board,argv[3]));
        memset(ram+16384,0x96,512);
        issue(0x35,5,16384);
        assert(!board.failures && board.written_sectors==1);
        _exit(0); // Simulate a process exit before SQLite close/checkpoint.
    }
    bool bench=argc==2 && !strcmp(argv[1],"--bench-overlay");
    if (argc == 2 && !bench) {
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
    disk[46]=16; disk[103]=104;
    disk[4096+6]=32; disk[8192+6]=48;
    memset(disk+12288,0x55,4096);
    assert(write(fd,disk,sizeof(disk))==sizeof(disk));
    start(path);
    if (bench) {
        bench_overlay();
        assert(!close(fd) && !unlink(path));
        return 0;
    }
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
    put(ram+4096,5); // no PRDT for STANDBY IMMEDIATE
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
    pid_t child=fork();
    assert(child>=0);
    if (!child) {
        execlp(argv[0],argv[0],"--interrupt-save",path,overlay,(char *)NULL);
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
    assert(!board.failures && ram[16384]==0x96 && ram[16895]==0x96);
    assert(snow_detach(&board));
    assert(access(wal,F_OK)!=0);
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
    page_io(0x25,8);
    for (unsigned i=0;i<4096;i++)
        assert(ram[16384+i]==(i>=256 && i<512 ? 0xef : (uint8_t)i));
    assert(!board.failures && snow_detach(&board));
    puts("PASS unchanged DMA fragments, sparse base reads and whole-page overlay writes");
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
