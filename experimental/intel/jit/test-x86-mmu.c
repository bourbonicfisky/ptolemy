// SPDX-License-Identifier: GPL-2.0-or-later
#include "x86-mmu.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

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

int main(void)
{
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
    puts("PASS x86 four-level walk: 4K/2M, permissions, A/D, #PF, canonical addresses, CR3, bounded RAM");
}
