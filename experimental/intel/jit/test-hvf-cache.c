// SPDX-License-Identifier: GPL-2.0-or-later
// Exercise the real emitter without exposing its private cache API.
#include "x86-dbt.c"
#include <assert.h>

int main(void)
{
    assert(setenv("PT_XNU_HVF_CACHE","1",1)==0);
    hc_start();
    X86DBT *c=calloc(1,sizeof *c);
    X86HVF *h=calloc(1,sizeof *h);
    assert(c && h && hc.table);
    HVFSlot sl={.valid_tag=5,.cr4=512,.l1=calloc(1,sizeof(FastL1JC)),.l2=calloc(1,sizeof(FastL2JC))};
    h->code=calloc(10*MAX_WORDS,4);
    h->tail_low=10*MAX_WORDS;
    h->alloc_cap=10;
    h->alloc_order=calloc(10,sizeof(HVFAllocEntry));
    assert(sl.l1 && sl.l2 && h->code && h->alloc_order);
    l1_jc_init(sl.l1);
    l2_jc_init(sl.l2);
    HVFBlockData data={0};
    HVFBlock b={.pc=0x1000,.data=&data};
    uint8_t bytes[MAX_BYTES]={0xb8,1,0,0,0,0xeb,0x19}; // mov eax,1; jmp 0x1020
    jc_insert(sl.l1,sl.l2,0x1020,(void *)(HVF_ENG_VA+HVF_O_CODE+4*17));
    compile_hvf(c,h,&sl,&b,bytes,sizeof bytes);
    HVFTemplate *t=&hc.table[hc_index(b.pc)];
    assert(t->count==2 && t->edges==1 && t->edge[0].direct);
    compile_hvf(c,h,&sl,&b,bytes,sizeof bytes);
    assert(h->local_hits==1);
    h->index=1;
    jc_insert(sl.l1,sl.l2,0x1020,(void *)(HVF_ENG_VA+HVF_O_CODE+4*23));
    h->tramp[TRAMP_BUDGET]=13;
    compile_hvf(c,h,&sl,&b,bytes,sizeof bytes);
    assert(h->peer_hits==1);
    unsigned pos=data.arena_word+t->edge[0].pos;
    assert(h->code[pos]==(0x14000000u|((23u-pos)&0x3ffffffu)));
    for (unsigned j=0;j<t->patches;j++) {
        pos=data.arena_word+t->patch[j].pos;
        assert((h->code[pos]&0x3ffffffu)==((h->tramp[t->patch[j].target]-pos)&0x3ffffffu));
    }
    Emit e={0};
    assert(!hc_reuse(h,&sl,&b,1,bytes,sizeof bytes,&e));
    assert(!hc_reuse(h,&sl,&b,0,bytes,6,&e));
    bytes[1]++;
    assert(!hc_reuse(h,&sl,&b,0,bytes,sizeof bytes,&e));
    bytes[1]--;
    l2_jc_flush(sl.l2);
    assert(!hc_reuse(h,&sl,&b,0,bytes,sizeof bytes,&e));
    compile_hvf(c,h,&sl,&b,bytes,sizeof bytes);
    assert(!t->edge[0].direct);

    char tmp[]="/tmp/pt-hvf-XXXXXX";
    assert(mkdtemp(tmp));
    int dir=open(tmp,O_DIRECTORY|O_RDONLY);
    HCIdentity id;
    uint8_t key[32];
    arc4random_buf(key,sizeof key);
    assert(dir>=0 && hc_identity(&id));
    assert(hc_transfer(dir,&id,key,true));
    memset(hc.table,0,id.size);
    assert(hc_transfer(dir,&id,key,false));
    assert(hc_reuse(h,&sl,&b,0,bytes,sizeof bytes,&e) && h->disk_hits==1);
    id.uuid[0]^=1;
    assert(!hc_transfer(dir,&id,key,false) && !t->count);
    id.uuid[0]^=1;
    int fd=openat(dir,"templates",O_WRONLY);
    assert(fd>=0 && pwrite(fd,"X",1,0)==1);
    close(fd);
    assert(!hc_transfer(dir,&id,key,false) && !t->count);
    assert(unlinkat(dir,"templates",0)==0);
    close(dir);
    assert(!rmdir(tmp));
    hc_stop();
    free(sl.l1); free(sl.l2); free(h->code); free(h->alloc_order); free(h); free(c);
    puts("PASS HVF local, peer, relocation, invalidation and persistent cache checks");
}
