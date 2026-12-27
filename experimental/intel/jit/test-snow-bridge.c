// SPDX-License-Identifier: GPL-2.0-or-later
#include "snow-bridge.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SBRegs request(unsigned op,unsigned id,unsigned c,unsigned d)
{
    return sb_call((SBRegs){SB_MAGIC+op,id,c,d});
}
static bool copy_chunk(void *ctx,uint64_t addr,uint8_t *bytes,unsigned count,bool toGuest)
{
    if (addr!=UINT64_C(0x100001234) || !ctx) return false;
    assert(count && count<=SB_CHUNK);
    if (toGuest) memcpy(ctx,bytes,count);
    else memcpy(bytes,ctx,count);
    return true;
}
// Exercise both directions of the helper's bulk clipboard path, including
// an empty baseline, a trailing partial chunk and the exact text limit.
static void clipboard_round_trip(unsigned length)
{
    unsigned n;
    void *bytes;
    uint8_t *original=malloc(length ? length : 1), *guest=malloc(length ? length : 1);
    assert(original && guest);
    for (unsigned i=0;i<length;i++) original[i]=(uint8_t)('A'+i%26);
    assert(sb_begin(SB_SEND,original,length));
    unsigned id=request(SB_POLL,SB_TREE64,1,SB_CHUNK).b;
    for (unsigned i=0;i<length;i+=SB_CHUNK) {
        unsigned count=length-i<SB_CHUNK ? length-i : SB_CHUNK;
        assert(sb_bulk((SBRegs){SB_MAGIC+SB_BULK_READ,id,0x1234,1},copy_chunk,guest+i).c==count);
    }
    assert(request(SB_DONE,id,0,0).a && sb_finish(&bytes,&n)==1);
    assert(!memcmp(guest,original,length));
    assert(sb_begin(SB_GET,NULL,0));
    id=request(SB_POLL,SB_TREE64,1,SB_CHUNK).b;
    assert(request(SB_SIZE,id,length,0).a);
    for (unsigned i=0;i<length;i+=SB_CHUNK) {
        unsigned count=length-i<SB_CHUNK ? length-i : SB_CHUNK;
        assert(sb_bulk((SBRegs){SB_MAGIC+SB_BULK_WRITE,id,0x1234,1},copy_chunk,guest+i).c==count);
    }
    assert(request(SB_DONE,id,0,0).a && sb_finish(&bytes,&n)==1);
    assert(n==length && !memcmp(bytes,original,n));
    free(bytes);
    free(guest);
    free(original);
}
int main(void)
{
    unsigned n;
    void *bytes;
    assert(!request(SB_POLL,0,0,0).a);
    sb_enable();
    clipboard_round_trip(0);
    clipboard_round_trip(SB_CHUNK+3);
    clipboard_round_trip(SB_TEXT_MAX);
    puts("PASS bulk clipboard round trips, empty through 1 MiB");
    assert(!request(SB_POLL,0,0,0).d);
    assert(!sb_begin(SB_SEND,"",SB_TEXT_MAX+1));
    assert(!sb_begin(SB_FILE,"",SB_MAX+1));
    assert(!sb_begin(SB_GET,"a",1));
    assert(sb_begin(SB_SEND,"123456789",9));
    unsigned id=request(SB_POLL,0,0,0).b;
    assert(id && !sb_begin(SB_GET,NULL,0));
    assert(!request(SB_DONE,id,0,0).a);
    assert(!request(SB_WRITE,id,1,2).a);
    assert(!request(SB_READ,id+1,0,0).a);
    SBRegs part=request(SB_READ,id,0,0);
    assert(part.c==0x34333231 && part.d==0x38373635);
    part=request(SB_READ,id,0,0);
    assert(part.c=='9' && !part.d);
    assert(!request(SB_READ,id,0,0).a);
    assert(request(SB_DONE,id,0,0).a==SB_MAGIC);
    assert(!request(SB_FAIL,id,0,0).a);
    assert(sb_finish(&bytes,&n)==1 && !bytes && !n);
    assert(sb_begin(SB_GET,NULL,0));
    id=request(SB_POLL,0,0,0).b;
    assert(!request(SB_SIZE,id,SB_TEXT_MAX+1,0).a);
    assert(!request(SB_DONE,id,0,0).a);
    assert(request(SB_SIZE,id,3,0).a);
    assert(!request(SB_SIZE,id,1,0).a);
    assert(!request(SB_READ,id,0,0).a);
    assert(request(SB_WRITE,id,0x64636261,0).a);
    assert(!request(SB_WRITE,id,0,0).a);
    assert(request(SB_DONE,id,0,0).a);
    assert(sb_finish(&bytes,&n)==1 && n==3 && !memcmp(bytes,"abc",3));
    free(bytes);
    assert(sb_begin(SB_FILE,"x",2));
    id=request(SB_POLL,0,0,0).b;
    sb_cancel();
    assert(sb_begin(SB_FILE,"y",2));
    assert(!request(SB_READ,id,0,0).a);
    assert(request(SB_FAIL,request(SB_POLL,0,0,0).b,0,0).a);
    assert(sb_finish(&bytes,&n)==-1 && !bytes && !n);
    assert(!sb_begin(SB_EXPORT,NULL,0));
    assert(!sb_begin(SB_EXPORT,"x",SB_PATH_MAX+1));
    assert(sb_begin(SB_EXPORT,"~/x",3));
    id=request(SB_POLL,0,0,0).b;
    assert(!request(SB_SIZE,id,5,0).a && !request(SB_WRITE,id,1,2).a);
    assert(request(SB_READ,id,0,0).c==0x782f7e);
    assert(!request(SB_DONE,id,0,0).a && !request(SB_SIZE,id,SB_MAX+1,0).a);
    assert(request(SB_SIZE,id,5,0).a);
    assert(!request(SB_READ,id,0,0).a && !request(SB_SIZE,id,5,0).a);
    assert(!request(SB_DONE,id,0,0).a && request(SB_WRITE,id,0x00ff0041,0x42).a);
    assert(request(SB_DONE,id,0,0).a);
    assert(sb_finish(&bytes,&n)==1 && n==5 && !memcmp(bytes,"A\0\377\0B",5));
    free(bytes);
    puts("PASS guest file export bounds, direction switch, binary reply and early completion refusal");
    assert(!sb_begin(SB_SHUTDOWN,"x",1));
    assert(sb_begin(SB_SHUTDOWN,NULL,0));
    SBRegs stop=request(SB_POLL,0,0,0);
    assert(stop.d==SB_SHUTDOWN && !stop.c);
    assert(!request(SB_READ,stop.b,0,0).a && !request(SB_WRITE,stop.b,0,0).a);
    assert(request(SB_DONE,stop.b,0,0).a);
    assert(!request(SB_POLL,0,0,0).d && sb_finish(&bytes,&n)==1 && !bytes && !n);
    assert(!sb_updated() && !sb_modes());
    SBRegs caps=request(SB_CAPS,0,0,0);
    assert(caps.c==SB_CHUNK && caps.d==SB_VERSION_TAG);
    request(SB_POLL,SB_TREE64,SB_VERSION_TAG|(9<<8)|1,SB_CHUNK|3);
    assert(sb_system()==9 && sb_status()==2 && sb_wide() && sb_modes()==3);
    request(SB_POLL,SB_TREE64,SB_VERSION_TAG|(1<<8),SB_CHUNK);
    assert(sb_system()==1 && sb_status()==1);
    request(SB_POLL,SB_TREE64,1,SB_CHUNK);
    assert(!sb_system() && sb_status()==2);
    request(SB_POLL,0,1,SB_CHUNK|4);
    assert(sb_updated() && sb_modes()==4);
    unsigned mode=(1280u<<16)|720;
    assert(!sb_begin(SB_DISPLAY,&mode,3) && sb_begin(SB_DISPLAY,&mode,4));
    sb_cancel();
    assert(!sb_begin(SB_RESTART,"x",1) && sb_begin(SB_RESTART,NULL,0));
    sb_cancel();
    uint8_t tree[SB_CHUNK+3]={42}, chunk[SB_CHUNK];
    tree[SB_CHUNK+2]=99;
    assert(sb_tree(tree,sizeof tree));
    id=request(SB_POLL,0,1,SB_CHUNK).b;
    SBRegs read={SB_MAGIC+SB_BULK_READ,id,0x1234,1};
    assert(!sb_bulk(read,copy_chunk,NULL).a && !sb_progress());
    assert(!sb_bulk((SBRegs){SB_MAGIC+SB_BULK_WRITE,id,0x1234,1},copy_chunk,chunk).a);
    assert(sb_bulk(read,copy_chunk,chunk).c==SB_CHUNK && chunk[0]==42);
    assert(!request(SB_DONE,id,0,0).a);
    assert(sb_bulk(read,copy_chunk,chunk).c==3 && chunk[2]==99);
    assert(request(SB_DONE,id,0,0).a && sb_finish(&bytes,&n)==1);
    // Large drops must never wrap on a legacy poll or a 32-bit read.
    uint64_t wideSize=(UINT64_C(1)<<32)+67;
    assert(!sb_wide() && !sb_tree(tree,wideSize));
    request(SB_POLL,SB_TREE64,1,SB_CHUNK);
    assert(sb_wide() && !sb_tree(tree,SB_TREE_MAX+1));
    assert(sb_tree(tree,wideSize));
    SBRegs wide=request(SB_POLL,SB_TREE64,1,SB_CHUNK);
    assert(wide.c==67 && wide.d==(SB_TREE64|(1u<<8)));
    assert(!request(SB_READ,wide.b,0,0).a && !request(SB_DONE,wide.b,0,0).a);
    assert(!request(SB_POLL,0,1,SB_CHUNK).b);
    sb_cancel();
    assert(sb_begin(SB_GET,NULL,0));
    id=request(SB_POLL,0,0,0).b;
    assert(!sb_updated() && !sb_modes() && request(SB_SIZE,id,3,0).a);
    assert(!sb_bulk(read,copy_chunk,chunk).a);
    assert(sb_bulk((SBRegs){SB_MAGIC+SB_BULK_WRITE,id,0x1234,1},copy_chunk,chunk).c==3);
    assert(request(SB_DONE,id,0,0).a && sb_finish(&bytes,&n)==1 && n==3 && !memcmp(bytes,chunk,3));
    free(bytes);
    puts("PASS sharing helper negotiation, borrowed tree, bulk retry, short tail and reverse copy");
    // The helper's own replacement. Nothing is known to compare: current.
    request(SB_CAPS,0,0,0);
    request(SB_POLL,SB_TREE64,1,SB_CHUNK);
    assert(sb_helper()==2 && !sb_upgrade());
    static uint8_t image[SB_CHUNK+5];
    for (unsigned i=0;i<sizeof image;i++) image[i]=(uint8_t)(i*7);
    sb_offer(image,sizeof image,false);
    // An older helper never says what it is, and is never sent anything.
    assert(sb_helper()==1 && !sb_upgrade() && !request(SB_POLL,SB_TREE64,1,SB_CHUNK).d);
    request(SB_CAPS,SB_HELPER_TAG,sb_crc(image,sizeof image),0);
    assert(sb_helper()==2 && !sb_upgrade() && !request(SB_POLL,SB_TREE64,1,SB_CHUNK).d);
    // A mode report is not a restart; a restart forgets the last helper.
    request(SB_CAPS,1024,768,1);
    assert(sb_helper()==2);
    request(SB_CAPS,0,0,0);
    assert(sb_helper()==1);
    request(SB_CAPS,SB_HELPER_TAG,1,0);
    assert(sb_helper()==3 && !request(SB_POLL,SB_TREE64,1,SB_CHUNK).d); // only on request
    assert(sb_upgrade());
    assert(!request(SB_POLL,0,0,0).d); // not on the probe a starting helper sends
    SBRegs update=request(SB_POLL,SB_TREE64,1,SB_CHUNK);
    assert(update.d==SB_UPDATE && update.c==sizeof image && sb_helper()==4);
    // The viewer can neither take the job's result nor cancel or displace it.
    assert(!sb_begin(SB_GET,NULL,0) && !sb_finish(&bytes,&n));
    sb_cancel();
    static uint8_t got[sizeof image];
    read.b=update.b;
    assert(sb_bulk(read,copy_chunk,got).c==SB_CHUNK && !request(SB_DONE,update.b,0,0).a);
    assert(sb_bulk(read,copy_chunk,got+SB_CHUNK).c==5 && !memcmp(got,image,sizeof image));
    assert(request(SB_DONE,update.b,0,0).a && !sb_finish(&bytes,&n) && sb_helper()==3);
    assert(sb_begin(SB_GET,NULL,0)); // the bridge is free again
    sb_cancel();
    // The helper starts again as the bundled one.
    request(SB_CAPS,0,0,0);
    request(SB_CAPS,SB_HELPER_TAG,sb_crc(image,sizeof image),0);
    assert(sb_helper()==2 && !request(SB_POLL,SB_TREE64,1,SB_CHUNK).d);
    // Automatic: offered at once, twice at most when it does not take.
    sb_offer(image,sizeof image,true);
    request(SB_CAPS,SB_HELPER_TAG,2,0);
    for (unsigned i=0;i<2;i++) {
        update=request(SB_POLL,SB_TREE64,1,SB_CHUNK);
        assert(update.d==SB_UPDATE && request(SB_FAIL,update.b,0,0).a);
    }
    assert(!request(SB_POLL,SB_TREE64,1,SB_CHUNK).d && sb_helper()==1 && !sb_upgrade()); // the keyboard's turn
    assert(sb_crc("123456789",9)==0xcbf43926u);
    // The Finder selection comes back as text, and features go with the tag.
    request(SB_CAPS,0,0,0);
    assert(!sb_features());
    request(SB_CAPS,SB_HELPER_TAG,sb_crc(image,sizeof image),SB_F_TREE|SB_F_PICK);
    assert(sb_features()==(SB_F_TREE|SB_F_PICK) && !sb_begin(SB_PICK,"x",1) && sb_begin(SB_PICK,NULL,0));
    update=request(SB_POLL,SB_TREE64,1,SB_CHUNK);
    assert(update.d==SB_PICK && !update.c && !request(SB_READ,update.b,0,0).a);
    assert(request(SB_SIZE,update.b,2,0).a && request(SB_WRITE,update.b,0x0a2f,0).a && request(SB_DONE,update.b,0,0).a);
    assert(sb_finish(&bytes,&n)==1 && n==2 && !memcmp(bytes,"/\n",2));
    free(bytes);
    puts("PASS helper replacement: older helpers untouched, on request, automatic, twice at most, hidden from the viewer");
    puts("PASS sharing bounds, direction, incomplete, stale, cancelled and duplicate operations");
}
