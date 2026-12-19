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
int main(void)
{
    unsigned n;
    void *bytes;
    assert(!request(SB_POLL,0,0,0).a);
    sb_enable();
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
    puts("PASS sharing bounds, direction, incomplete, stale, cancelled and duplicate operations");
}
