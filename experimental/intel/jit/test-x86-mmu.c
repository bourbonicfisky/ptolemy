// SPDX-License-Identifier: GPL-2.0-or-later
#include "x86-mmu.h"
#include "snow-efi-layout.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

enum { PAGE = 4096 };
static uint64_t ram[1024][512];
static X86Memory mem = { (uint8_t *)ram, sizeof(ram), PAGE };
static const uint64_t nx = UINT64_C(1) << 63;
// Deliberately distinct PML4, PDPT, PD and PT indices.
static const uint64_t va = (UINT64_C(1) << 39) | (UINT64_C(2) << 30) |
                           (3 << 21) | (4 << 12) | 0x789;

static void setup(void)
{
    for (unsigned level = 1; level <= 4; level++)
        ram[level][level] = (level + 1) * PAGE | 7;
}

static void denied(X86Access access, bool user, unsigned error)
{
    X86Walk w = x86_walk(&mem, va, access, user);
    assert(w.status == X86_PAGE_FAULT && w.error == error);
    for (unsigned i = 1; i <= 4; i++)
        assert(!(ram[i][i] & 0x60));
}

static void ready_groups(void)
{
    setup();
    X86Path path;
    X86ReadyGroup group;
    uint32_t base=(uint32_t)va&~0x1fffffu;
    ram[1][0]=ram[1][1];
    assert(x86_walk_traced(&mem,(uint32_t)va,X86_READ,true,&path).status==X86_MAPPED);
    // Never reuse tracking for a changed ancestor or a large mapping.
    ram[3][3]=0x7027;
    assert(!x86_ready_group(&mem,(uint32_t)va,&path,&group));
    ram[3][3]=0x2000a7;
    assert(!x86_ready_group(&mem,(uint32_t)va,&path,&group));
    ram[3][3]=0x4027;
    ram[4][0]=X86_DEVICE_BASE|0x67;
    ram[4][1]=(UINT64_C(1)<<36)|0x67;
    ram[4][2]=mem.size|0x67;
    assert(x86_ready_group(&mem,(uint32_t)va,&path,&group));
    assert(!(group.ready&7));
    // Cover both ends of a PT. Each group has a real demand read,
    // surrounded by all combinations of low leaf bits across the sweep.
    uint64_t *parents[]={&ram[1][0],&ram[2][2],&ram[3][3]};
    for (unsigned level=0;level<4;level++) {
        if (level<3) *parents[level]&=~2ull;
        for (unsigned start=0;start<512;start+=16) {
            uint32_t address=base+(start<<12);
            for (unsigned j=0;j<16;j++)
                ram[4][start+j]=((uint64_t)(50+j)<<12)|((start+j)&255)|nx;
            unsigned demand=start<256 ? 15 : 0;
            ram[4][start+demand]=0x31067;
            uint32_t fault_va=address+demand*PAGE;
            assert(x86_walk_ready(&mem,fault_va,X86_READ,true,&path).status==X86_MAPPED);
            uint64_t before[16];
            memcpy(before,&ram[4][start],sizeof before);
            assert(x86_ready_group(&mem,fault_va,&path,&group));
            for (unsigned j=0;j<16;j++) {
                X86Walk w=x86_walk_ready(&mem,address+j*PAGE,X86_READ,true,NULL);
                assert(!!(group.ready&(1u<<j))==(w.status==X86_MAPPED));
                if (w.status==X86_MAPPED) assert(w.physical==group.physical[j]);
                assert(!!(group.writable_dirty&(1u<<j))==(w.status==X86_MAPPED && w.writable && w.dirty));
            }
            assert(!memcmp(before,&ram[4][start],sizeof before));
        }
        if (level<3) *parents[level]|=2;
    }
    memset(ram,0,sizeof ram);
}

int main(void)
{
    ready_groups();
#ifdef PT_SNOW_EFI
    setup();
    ram[4][4]=X86_EFI_DATA|0x13;
    assert(x86_walk(&mem,va,X86_WRITE,false).status==X86_MAPPED);
    assert(x86_walk(&mem,va,X86_READ,true).status!=X86_MAPPED);
    ram[4][4]=X86_EFI_CODE|0x11;
    assert(x86_walk(&mem,va,X86_FETCH,false).status==X86_MAPPED);
    assert(x86_walk(&mem,va,X86_WRITE,false).status==X86_PAGE_FAULT);
    ram[4][4]|=nx;
    assert(x86_walk(&mem,va,X86_FETCH,false).status==X86_PAGE_FAULT);
    ram[4][4]=X86_EFI_END|0x13;
    assert(x86_walk(&mem,va,X86_WRITE,false).status==X86_FALLBACK);
    puts("PASS uncached EFI mappings respect page permissions and firmware boundaries");
#endif
    setup();
    X86Path trace = {.count=4};
    assert(x86_walk_ready(&mem,va,X86_READ,true,&trace).status==X86_FALLBACK);
    assert(!trace.count);
    for (unsigned i=1;i<=4;i++) assert(!(ram[i][i]&0x60));
    X86Walk w = x86_walk_traced(&mem, va, X86_READ, true, &trace);
    assert(trace.count == 4);
    for (unsigned i = 0; i < trace.count; ++i)
        assert(trace.slots[i] == (i + 1) * (PAGE + 8));
    assert(w.status == X86_MAPPED && w.page_shift == 12 && w.physical == 0x5789);
    assert(w.writable && !w.dirty);
    assert(x86_walk_ready(&mem,va,X86_READ,true,&trace).physical==0x5789);
    assert(trace.count==4);
    assert(x86_walk_ready(&mem,va,X86_WRITE,true,&trace).status==X86_FALLBACK);
    assert(!trace.count);
    for (unsigned i = 1; i <= 4; i++)
        assert((ram[i][i] & 0x60) == 0x20);
    w = x86_walk(&mem, va, X86_WRITE, true);
    assert(w.status == X86_MAPPED && w.dirty && (ram[4][4] & 0x40));
    assert(x86_walk(&mem, va, X86_READ, true).dirty);
    for (unsigned i = 1; i <= 4; i++) {
        setup();
        ram[i][i] &= ~1ull;
        denied(X86_READ, true, 4);
        denied(X86_WRITE, false, 2);
        denied(X86_FETCH, true, 20);
        setup();
        ram[i][i] &= ~2ull;
        denied(X86_WRITE, true, 7);
        denied(X86_WRITE, false, 3);
        assert(!x86_walk(&mem, va, X86_READ, true).writable);
        setup();
        ram[i][i] &= ~4ull;
        denied(X86_READ, true, 5);
        assert(x86_walk(&mem, va, X86_READ, false).status == X86_MAPPED);
        setup();
        ram[i][i] |= nx;
        denied(X86_FETCH, true, 21);
        assert(x86_walk(&mem, va, X86_READ, true).status == X86_MAPPED);
        setup();
        ram[i][i] |= UINT64_C(1) << 36;
        denied(X86_WRITE, true, 15);
        setup();
        ram[i][i] |= 0x10;
        assert(x86_walk(&mem, va, X86_READ, true).status == X86_FALLBACK);
        setup();
        ram[i][i] = sizeof(ram) | 7;
        assert(x86_walk(&mem, va, X86_WRITE, true).status == X86_FALLBACK);
    }
    setup();
    ram[1][1] |= 128;
    denied(X86_READ, true, 13);
    setup();
    ram[3][3] = 0x200087;
    w = x86_walk_traced(&mem, va, X86_WRITE, true, &trace);
    assert(trace.count == 3 && trace.slots[2] == 3 * (PAGE + 8));
    assert(w.status == X86_MAPPED && w.page_shift == 21 && w.physical == 0x204789);
    assert((ram[3][3] & 0x60) == 0x60 && !(ram[4][4] & 0x60));
    w=x86_walk_ready(&mem,va,X86_WRITE,true,&trace);
    assert(w.status==X86_MAPPED && w.physical==0x204789 && trace.count==3);
    ram[3][3]&=~UINT64_C(64);
    assert(x86_walk_ready(&mem,va,X86_WRITE,true,&trace).status==X86_FALLBACK);
    assert(!trace.count && !(ram[3][3]&64));
    ram[2][2]&=~UINT64_C(4);
    assert(x86_walk_ready(&mem,va,X86_READ,true,&trace).status==X86_PAGE_FAULT);
    assert(!trace.count);
    setup();
    ram[3][3] = 0x202087;
    denied(X86_READ, true, 13);
    setup();
    assert(x86_walk(&mem, UINT64_C(1) << 47, X86_READ, true).status == X86_NONCANONICAL);
    assert(x86_walk(&mem, UINT64_C(0xffff000000000000), X86_FETCH, false).status == X86_NONCANONICAL);
    ram[1][511] = ram[1][1];
    w = x86_walk(&mem, va | UINT64_C(0xffffff8000000000), X86_FETCH, false);
    assert(w.status == X86_MAPPED && w.physical == 0x5789);
    // The same virtual address resolves differently under a second root.
    mem.cr3 = 6 * PAGE;
    assert(x86_walk_traced(&mem, va, X86_READ, true, &trace).status == X86_PAGE_FAULT);
    assert(!trace.count);
    for (unsigned i = 1; i <= 4; ++i)
        ram[i+5][i] = (i+6) * PAGE | 7;
    w = x86_walk(&mem, va, X86_FETCH, true);
    assert(w.status == X86_MAPPED && w.physical == 0xa789);
    mem.cr3 = sizeof(ram);
    assert(x86_walk(&mem, va, X86_FETCH, true).status == X86_FALLBACK);
    // A machine with RAM on both sides of the device window. The host
    // block is sparse: only the table pages are ever touched.
    X86Memory big = { .size = (size_t)6 << 30, .cr3 = PAGE };
    big.ram = mmap(NULL, big.size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    assert(big.ram != MAP_FAILED);
    uint64_t (*t)[512] = (void *)big.ram;
    for (unsigned level = 1; level <= 3; level++)
        t[level][level] = (level + 1) * PAGE | 7;
    const uint64_t high = UINT64_C(0x140000000), window = UINT64_C(0xf8000000);
    t[4][4] = high | 7;                      // RAM from 4 GiB
    w = x86_walk(&big, va, X86_WRITE, false);
    assert(w.status == X86_MAPPED && w.physical == (high | 0x789));
    assert(x86_device_walk(&big, va & ~UINT64_C(3), X86_READ).status == X86_FALLBACK);
    t[4][4] = window | 7;                    // a device register
    assert(x86_walk(&big, va, X86_READ, false).status == X86_FALLBACK);
    w = x86_device_walk(&big, va & ~UINT64_C(3), X86_READ);
    assert(w.status == X86_MAPPED && w.physical == (window | 0x788));
    t[3][3] = window | 7;                    // tables never live in the window
    assert(x86_walk(&big, va, X86_READ, false).status == X86_FALLBACK);
    t[3][3] = UINT64_C(0x180000000) | 7;     // or past the end
    assert(x86_walk(&big, va, X86_READ, false).status == X86_FALLBACK);
    munmap(big.ram, big.size);
    puts("PASS x86 four-level walk: 4K/2M, permissions, A/D, #PF, canonical addresses, CR3, bounded RAM, device window below 4 GiB");
}
