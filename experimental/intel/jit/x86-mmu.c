// SPDX-License-Identifier: GPL-2.0-or-later
#include "x86-mmu.h"
#include "snow-efi-layout.h"
#include <string.h>

#ifdef __aarch64__
#define PT_NO_SIMD __attribute__((target("+nofp,+nosimd")))
#else
#define PT_NO_SIMD
#endif

enum {
    PRESENT = 1, RW = 2, USER = 4, PWT = 8, PCD = 16, ACCESSED = 32,
    DIRTY = 64, LARGE = 128, LARGE_PAT = 4096,
    PF_PROTECTION = 1, PF_WRITE = 2, PF_USER = 4, PF_RESERVED = 8, PF_EXEC = 16
};
#define NX (UINT64_C(1) << 63)
#define PHYSICAL_MASK ((UINT64_C(1) << 36) - 1)
#define ENTRY_ADDRESS UINT64_C(0x000ffffffffff000)

static PT_NO_SIMD X86Walk fault(unsigned error)
{
    return (X86Walk){ .status = X86_PAGE_FAULT, .error = error };
}

// Reference walk for ordinary RAM. Publish A/D bits only after resolving
// the whole access. Faults and unsupported memory types leave RAM alone.
// The caller must serialize table edits and invalidate derived mappings.
typedef struct {
    uint8_t *slots[4];
    unsigned count;
} Path;

typedef enum { RAM, DEVICE, FIRMWARE } Mapping;

static PT_NO_SIMD X86Walk resolve(X86Memory *mem, uint64_t linear, X86Access access, bool user,
                       Path *path, Mapping mapping)
{
    const X86Walk fallback = { .status = X86_FALLBACK };
    uint64_t top = linear >> 47;
    if (top != 0 && top != 0x1ffff)
        return (X86Walk){ .status = X86_NONCANONICAL };
    if (!mem || !mem->ram || (mem->size & 4095) || (unsigned)access > X86_FETCH ||
        (mem->cr3 & ~(PHYSICAL_MASK & ENTRY_ADDRESS)))
        return fallback;

    unsigned error = (user ? PF_USER : 0) | (access == X86_WRITE ? PF_WRITE : 0) |
                     (access == X86_FETCH ? PF_EXEC : 0);
    uint64_t table = mem->cr3;
    path->count = 0;
    bool allowed = true, writable = true, execute = true;
    for (unsigned shift = 39; ; shift -= 9) {
        if (!x86_is_ram(mem, table))
            return fallback;
        unsigned index = (linear >> shift) & 511;
        uint8_t *slot = mem->ram + table + index * 8;
        path->slots[path->count++] = slot;
        uint64_t entry = __atomic_load_n((const uint64_t *)slot, __ATOMIC_ACQUIRE);
        if (!(entry & PRESENT))
            return fault(error);
        if ((entry & ENTRY_ADDRESS & ~PHYSICAL_MASK) ||
            (shift == 39 && (entry & LARGE)) ||
            (shift == 21 && (entry & LARGE) && (entry & 0x1fe000)))
            return fault(error | PF_PROTECTION | PF_RESERVED);
        // Leave special caching and 1 GiB pages to a more general path.
        bool allow_cache_bits = shift == 12 && access != X86_FETCH && x86_is_video(mem, entry & ENTRY_ADDRESS);
#ifdef PT_SNOW_EFI
        // Snow Leopard maps EFI runtime pages uncached. They
        // are backed by RAM, including the executable service entries.
        if (shift == 12 && !user && (entry & ENTRY_ADDRESS) >= X86_EFI_DATA &&
            (entry & ENTRY_ADDRESS) < X86_EFI_END) allow_cache_bits=true;
#endif
#ifdef PT_XNU_PRIMARY
        // X1000 maps command buffers with write-combining/cache-disable
        // attributes. Synchronous DMA sees committed stores immediately.
        if (shift==12 && access!=X86_FETCH && x86_has_video(mem) &&
            (entry&ENTRY_ADDRESS)>=0x100000 &&
            (x86_is_ram(mem,entry&ENTRY_ADDRESS) || mapping==DEVICE)) allow_cache_bits=true;
#endif
        if ((!allow_cache_bits && (entry & (PWT | PCD)) && !(mapping != RAM && shift == 12)) || (shift == 30 && (entry & LARGE)))
            return fallback;
        allowed &= !!(entry & USER);
        writable &= !!(entry & RW);
        execute &= !(entry & NX);
        table = entry & ENTRY_ADDRESS;
        if (shift > 12 && !(entry & LARGE))
            continue;
        if (!allow_cache_bits && (entry & (shift == 12 ? LARGE : LARGE_PAT))) // leaf PAT
            return fallback;
        if ((user && !allowed) || (access == X86_WRITE && !writable) ||
            (access == X86_FETCH && !execute))
            return fault(error | PF_PROTECTION);
        uint64_t pa = table | (linear & ((UINT64_C(1) << shift) - 1));
        if ((mapping == DEVICE) == x86_is_ram(mem, pa) || (mapping == FIRMWARE && pa >= 0x100000))
            return fallback;

        return (X86Walk){ .status = X86_MAPPED, .physical = pa, .page_shift = shift,
                          .writable = writable, .dirty = access == X86_WRITE || (*slot & DIRTY) };
    }
}

static PT_NO_SIMD void commit(const Path *path, X86Access access)
{
    // Byte updates also work for recursive tables with repeated slots.
    // Atomic fetch-or avoids lost A/D updates under concurrent SMP page walks.
    for (unsigned i = 0; i < path->count; ++i) {
        if (!(__atomic_load_n(path->slots[i], __ATOMIC_RELAXED) & ACCESSED))
            __atomic_fetch_or(path->slots[i], ACCESSED, __ATOMIC_ACQ_REL);
    }
    if (access == X86_WRITE) {
        uint8_t *leaf = path->slots[path->count - 1];
        if (!(__atomic_load_n(leaf, __ATOMIC_RELAXED) & DIRTY))
            __atomic_fetch_or(leaf, DIRTY, __ATOMIC_ACQ_REL);
    }
}

X86Walk x86_walk(X86Memory *mem, uint64_t linear, X86Access access, bool user)
{
    return x86_walk_traced(mem, linear, access, user, NULL);
}

static PT_NO_SIMD X86Walk walk_ram(X86Memory *mem, uint64_t linear, X86Access access, bool user, X86Path *trace, bool update)
{
    Path path;
    X86Walk w = resolve(mem, linear, access, user, &path, RAM);
    if (trace)
        trace->count = 0;
    if (w.status == X86_MAPPED) {
        if (update) {
            commit(&path, access);
        } else {
            for (unsigned i = 0; i < path.count; ++i)
                if (!(*path.slots[i] & ACCESSED))
                    return (X86Walk){ .status = X86_FALLBACK };
            if (access == X86_WRITE && !(*path.slots[path.count - 1] & DIRTY))
                return (X86Walk){ .status = X86_FALLBACK };
        }
        if (trace) {
            trace->count = path.count;
            for (unsigned i = 0; i < path.count; ++i)
                trace->slots[i] = (uint64_t)(path.slots[i] - mem->ram);
        }
    }
    return w;
}

X86Walk x86_walk_traced(X86Memory *mem, uint64_t linear, X86Access access, bool user, X86Path *trace)
{
    return walk_ram(mem, linear, access, user, trace, true);
}

PT_NO_SIMD X86Walk x86_walk_ready(X86Memory *mem, uint64_t linear, X86Access access, bool user, X86Path *trace)
{
    return walk_ram(mem, linear, access, user, trace, false);
}

PT_NO_SIMD bool x86_ready_group(const X86Memory *mem, uint32_t linear,
                               const X86Path *path, X86ReadyGroup *out)
{
    // The 16 pages share all three ancestors and the same tracked PT.
    // Recheck the links and permissions once. A changed link or large
    // mapping needs the normal walker and its independent path tracking.
    out->ready=out->writable_dirty=0;
    if (path->count!=4) return false;
    const uint64_t required=PRESENT|USER|ACCESSED;
    const uint64_t mask=required|PWT|PCD|LARGE|(ENTRY_ADDRESS&~PHYSICAL_MASK);
    uint64_t table=mem->cr3;
    bool writable=true;
    for (unsigned j=0;j<3;j++) {
        unsigned index=((uint64_t)linear>>(39-9*j))&511;
        uint64_t offset=table+8*index;
        if (offset!=path->slots[j] || !x86_is_ram(mem,table)) return false;
        uint64_t entry=__atomic_load_n((const uint64_t *)(mem->ram+offset),__ATOMIC_ACQUIRE);
        if ((entry&mask)!=required) return false;
        writable &= !!(entry&RW);
        table=entry&ENTRY_ADDRESS;
    }
    unsigned leaf=(linear>>12)&511;
    if (table+8*leaf!=path->slots[3] || !x86_is_ram(mem,table)) return false;
    const uint64_t *entries=(const uint64_t *)(mem->ram+table)+(leaf&~15u);
    for (unsigned i=0;i<16;i++) {
        uint64_t entry=__atomic_load_n(entries+i,__ATOMIC_ACQUIRE);
        // Skip special cache attributes (including leaf PAT), devices,
        // and pages needing an accessed-bit update. Never set A/D here.
        uint64_t pa=entry&ENTRY_ADDRESS;
        if ((entry&mask)!=required || !x86_is_ram(mem,pa)) continue;
        out->physical[i]=pa;
        out->ready|=1u<<i;
        if (writable && (entry&(RW|DIRTY))==(RW|DIRTY)) out->writable_dirty|=1u<<i;
    }
    return true;
}

bool x86_ready_store(X86Memory *mem, uint64_t linear, uint64_t physical, unsigned bytes)
{
    if ((bytes != 4 && bytes != 8) || (linear & (bytes - 1)))
        return false;
    X86Walk w = x86_walk_ready(mem, linear, X86_WRITE, true, NULL);
    return w.status == X86_MAPPED && w.physical == physical;
}

X86Operand x86_operand(X86Memory *mem, uint64_t linear, unsigned bytes, X86Access access, bool user)
{
    if (!bytes || bytes > 512 || linear > UINT64_MAX - (bytes - 1) ||
        (access != X86_READ && access != X86_WRITE))
        return (X86Operand){ .status = X86_FALLBACK };
    unsigned left = 4096 - (linear & 4095);
    X86Operand op = { .status = X86_MAPPED, .first_bytes = bytes < left ? bytes : left };
    Path paths[2];
    unsigned count = bytes > left ? 2 : 1;
    for (unsigned i = 0; i < count; ++i) {
        uint64_t address = linear + i * left;
        X86Walk w = resolve(mem, address, access, user, &paths[i], RAM);
        if (w.status != X86_MAPPED)
            return (X86Operand){ .status = w.status, .error = w.error, .fault_address = address };
        op.physical[i] = w.physical;
    }
    for (unsigned i = 0; i < count; ++i)
        commit(&paths[i], access);
    return op;
}

#ifdef PT_XNU_PRIMARY
X86Walk x86_video_walk(X86Memory *mem,uint64_t va,X86Access access,bool user)
{
    Path path;
    X86Walk w=resolve(mem,va,access,user,&path,DEVICE);
    if (w.status==X86_MAPPED) commit(&path,access);
    return w;
}

X86Walk x86_video_walk_traced(X86Memory *mem,uint64_t va,X86Access access,bool user,X86Path *trace)
{
    Path path;
    X86Walk w=resolve(mem,va,access,user,&path,DEVICE);
    if (trace) trace->count=0;
    if (w.status==X86_MAPPED) {
        commit(&path,access);
        if (trace) {
            trace->count=path.count;
            for (unsigned i=0;i<path.count;++i)
                trace->slots[i]=(uint64_t)(path.slots[i]-mem->ram);
        }
    }
    return w;
}
#endif

X86Walk x86_device_walk(X86Memory *mem, uint64_t linear, X86Access access)
{
    if ((linear & 3) || access == X86_FETCH)
        return (X86Walk){ .status = X86_FALLBACK };
    Path path;
    X86Walk w = resolve(mem, linear, access, false, &path, DEVICE);
    if (w.status == X86_MAPPED)
        commit(&path, access);
    return w;
}

// Read-only, single-page legacy firmware probes by a kernel driver.
// Do not relax the cache policy of the normal walker or host JIT.
X86Walk x86_firmware_read(X86Memory *mem, uint64_t linear)
{
    Path path;
    X86Walk w = resolve(mem, linear, X86_READ, false, &path, FIRMWARE);
    if (w.status == X86_MAPPED) commit(&path, X86_READ);
    return w;
}

// The one firmware table an OS writes: the FACS, where it leaves its waking
// vector before suspend to RAM. Same uncached single-page mapping.
X86Walk x86_firmware_write(X86Memory *mem, uint64_t linear)
{
    Path path;
    X86Walk w = resolve(mem, linear, X86_WRITE, false, &path, FIRMWARE);
    if (w.status == X86_MAPPED) commit(&path, X86_WRITE);
    return w;
}

bool x86_peek(X86Memory *mem, uint64_t linear, void *out, unsigned bytes, bool user)
{
    if (!bytes || linear > UINT64_MAX - (bytes-1)) return false;
    uint8_t *dst = out;
    while (bytes) {
        Path path;
        X86Walk w = resolve(mem,linear,X86_READ,user,&path,RAM);
        if (w.status != X86_MAPPED) return false;
        unsigned n = 4096 - (linear & 4095);
        if (n > bytes) n = bytes;
        memcpy(dst,mem->ram+w.physical,n);
        linear += n;
        dst += n;
        bytes -= n;
    }
    return true;
}
