// SPDX-License-Identifier: GPL-2.0-or-later
// Freestanding x86-64 guest code. All storage lives in the VM's EFI data
// pages. AppleEFIRuntime serializes calls. The host retains nonvolatile
// entries on orderly teardown. Keep entry points free of relocations.
#include <stdint.h>
#include <stddef.h>
#include "snow-efi-layout.h"

typedef uint16_t Char;
typedef SnowEFIGuid Guid;
typedef SnowEFIVariable Variable;
enum { SLOTS=SNOW_EFI_SLOTS };
_Static_assert(sizeof(Variable)*SLOTS <= X86_EFI_CODE-X86_EFI_VARS, "EFI variable space");
#ifdef PT_EFI_TEST
#define SERVICE
static Variable vars[SLOTS];
#else
#define SERVICE __attribute__((ms_abi))
#define vars ((Variable *)(X86_EFI_BASE+X86_EFI_VARS))
#endif

#define EFI_ERROR(n) ((UINT64_C(1)<<63)|(n))
#define INVALID EFI_ERROR(2)
#define TOO_SMALL EFI_ERROR(5)
#define FULL EFI_ERROR(9)
#define MISSING EFI_ERROR(14)

static inline __attribute__((always_inline))
unsigned match(const Char *name, const Guid *guid)
{
    for (unsigned i=0;i<SLOTS;i++) {
        const Variable *v=&vars[i];
        if (!v->size || v->guid.lo!=guid->lo || v->guid.hi!=guid->hi) continue;
        for (unsigned j=0;j<256 && name[j]==v->name[j];j++)
            if (!name[j]) return i;
    }
    return SLOTS;
}

SERVICE uint64_t efi_get(const Char *name,const Guid *guid,uint32_t *attr,size_t *size,uint8_t *data)
{
    if (!name || !guid || !size) return INVALID;
    unsigned i=match(name,guid);
    if (i==SLOTS) return MISSING;
    const Variable *v=&vars[i];
    if (v->size>sizeof v->data) return INVALID;
    size_t capacity=*size;
    *size=v->size;
    if (attr) *attr=v->attr;
    if (capacity<v->size) return TOO_SMALL;
    if (!data) return INVALID;
    for (unsigned j=0;j<v->size;j++) data[j]=v->data[j];
    return 0;
}

SERVICE uint64_t efi_next(size_t *size,Char *name,Guid *guid)
{
    if (!name || !guid || !size || *size<sizeof(Char)) return INVALID;
    unsigned i=0;
    if (*name) {
        size_t n=0;
        while (n<*size/sizeof(Char) && name[n]) n++;
        if (n==*size/sizeof(Char)) return INVALID;
        i=match(name,guid)+1;
    }
    while (i<SLOTS && !vars[i].size) i++;
    if (i>=SLOTS) return MISSING;
    const Variable *v=&vars[i];
    unsigned count=1;
    while (count<=256 && v->name[count-1]) count++;
    if (count>256) return INVALID;
    size_t capacity=*size;
    *size=count*sizeof(Char);
    if (capacity<*size) return TOO_SMALL;
    *guid=v->guid;
    for (unsigned j=0;j<count;j++) name[j]=v->name[j];
    return 0;
}

SERVICE uint64_t efi_set(const Char *name,const Guid *guid,uint32_t attr,size_t size,const uint8_t *data)
{
    if (!name || !*name || !guid || (size && !data)) return INVALID;
    unsigned i=match(name,guid);
    if (!size || !(attr&6)) {
        if (i==SLOTS) return MISSING;
        vars[i].size=0;
        return 0;
    }
    if ((attr&~7u) || !(attr&2)) return INVALID;
    unsigned n=0;
    while (n<256 && name[n]) n++;
    if (n==256 || size>sizeof(vars[0].data)) return FULL;
    if (i==SLOTS) {
        for (i=0;i<SLOTS && vars[i].size;i++) {}
        if (i==SLOTS) return FULL;
    }
    Variable *v=&vars[i];
    v->guid=*guid;
    v->attr=attr;
    for (unsigned j=0;j<=n;j++) v->name[j]=name[j];
    for (unsigned j=0;j<size;j++) v->data[j]=data[j];
    v->size=(uint32_t)size;
    return 0;
}

#ifndef PT_EFI_TEST
SERVICE uint64_t efi_unsupported(void) { return EFI_ERROR(3); }
SERVICE void efi_reset(uint32_t type)
{
    if (type==2) __asm__ volatile("outw %%ax,%%dx" :: "a"(0x3400),"d"(0x404));
    else __asm__ volatile("outb %%al,%%dx" :: "a"(6),"d"(0xcf9));
}
#endif
