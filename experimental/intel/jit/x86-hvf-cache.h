// SPDX-License-Identifier: GPL-2.0-or-later
// Unlinked compat32 blocks. Only the owning vCPU touches its executable
// arena, jump tables, pending edges and abort metadata.
#pragma once
#include <stdio.h>
#include <os/lock.h>

enum { HC_SETS=131072, HC_WORDS=80, HC_BYTES=48, HC_INS=16, HC_EDGES=3, HC_PATCHES=8 };
typedef struct {
    uint32_t pc, flags;
    uint8_t mode, owner, length, count, words, patches, edges;
    uint8_t offsets[HC_INS], bytes[HC_BYTES];
    uint16_t arm[HC_INS+1];
    struct { uint32_t pc; uint16_t pos; uint8_t direct; } edge[HC_EDGES];
    struct { uint16_t pos; uint8_t target, link; } patch[HC_PATCHES];
    uint32_t code[HC_WORDS];
} HVFTemplate;

static struct {
    os_unfair_lock locks[256];
    HVFTemplate *table;
    bool trace, persistent;
} hc;

#include "x86-hvf-store.h"

static void hc_start(void)
{
    const char *opt=getenv("PT_XNU_HVF_CACHE");
    if (!opt || !atoi(opt)) return;
    hc.trace=getenv("PT_XNU_HVF_CACHE_TRACE")!=NULL;
    hc.persistent=atoi(opt)==2;
    hc.table=calloc(HC_SETS,sizeof(HVFTemplate));
    if (hc.table && hc.persistent) hc_store(false);
}

static void hc_stop(void)
{
    if (hc.table && hc.persistent) hc_store(true);
    free(hc.table);
    hc.table=NULL;
}

static unsigned hc_index(uint32_t pc)
{
    return (unsigned)((pc*UINT64_C(0x9e3779b97f4a7c15))>>47);
}

static bool hc_reuse(X86HVF *h, HVFSlot *sl, HVFBlock *b, unsigned mode,
                     const uint8_t *code, unsigned room, Emit *e)
{
    unsigned idx=hc_index(b->pc);
    os_unfair_lock *lock=&hc.locks[idx&255];
    os_unfair_lock_lock(lock);
    const HVFTemplate *t=&hc.table[idx];
    if (!t->count || t->pc!=b->pc || t->mode!=mode || t->length>room ||
        memcmp(code,t->bytes,t->length)) {
        os_unfair_lock_unlock(lock);
        return false;
    }
    // A compact branch emitted for a known target has no slow stub.
    // If that target isn't local yet we need a fresh translation.
    for (unsigned i=0;i<t->edges;i++) {
        uint32_t target=t->edge[i].pc;
        void *entry=l2_jc_lookup(sl->l2,target);
        if (!entry && t->edge[i].direct) {
            os_unfair_lock_unlock(lock);
            return false;
        }
        e->edges[i]=(DirectEdge){.target_pc=target,.pos=t->edge[i].pos,
            .resolved=entry!=NULL,.target_word=entry ?
            (uint32_t)(((uintptr_t)entry-HVF_ENG_VA-HVF_O_CODE)/4u) : 0};
    }
    for (unsigned i=0;i<t->patches;i++)
        e->patches[i]=(TrampPatch){.pos=t->patch[i].pos,.target=t->patch[i].target,.link=t->patch[i].link};
    e->edge_count=t->edges;
    e->patch_count=t->patches;
    e->len=t->words;
    memcpy(e->words,t->code,4*t->words);
    b->flags=t->flags;
    b->count=t->count;
    b->len=t->length;
    memcpy(b->data->bytes,t->bytes,t->length);
    memcpy(b->data->offsets,t->offsets,t->count);
    memcpy(b->data->arm_off,t->arm,2*(t->count+1));
    if (t->owner==255) h->disk_hits++;
    else if (t->owner==h->index) h->local_hits++;
    else h->peer_hits++;
    os_unfair_lock_unlock(lock);
    return true;
}

static void hc_insert(X86HVF *h, HVFBlock *b, unsigned mode, const uint8_t *code,
                      unsigned count, unsigned length, const Emit *e)
{
    if (count>HC_INS || length>HC_BYTES || e->len>HC_WORDS ||
        e->edge_count>HC_EDGES || e->patch_count>HC_PATCHES) return;
    unsigned idx=hc_index(b->pc);
    os_unfair_lock *lock=&hc.locks[idx&255];
    os_unfair_lock_lock(lock);
    HVFTemplate *t=&hc.table[idx];
    memset(t,0,sizeof *t);
    t->pc=b->pc;
    t->flags=b->flags;
    t->mode=mode;
    t->owner=h->index;
    t->count=count;
    t->length=length;
    t->words=e->len;
    t->edges=e->edge_count;
    t->patches=e->patch_count;
    memcpy(t->bytes,code,length);
    memcpy(t->offsets,b->data->offsets,count);
    memcpy(t->arm,b->data->arm_off,2*(count+1));
    memcpy(t->code,e->words,4*e->len);
    for (unsigned i=0;i<e->edge_count;i++) {
        t->edge[i].pc=e->edges[i].target_pc;
        t->edge[i].pos=e->edges[i].pos;
        t->edge[i].direct=e->edges[i].resolved;
    }
    for (unsigned i=0;i<e->patch_count;i++) {
        t->patch[i].pos=e->patches[i].pos;
        t->patch[i].target=e->patches[i].target;
        t->patch[i].link=e->patches[i].link;
    }
    os_unfair_lock_unlock(lock);
}
