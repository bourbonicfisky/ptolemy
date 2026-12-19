// SPDX-License-Identifier: GPL-2.0-or-later
#include "../../../include/ohci.h"
#include "snow-net.h"
#include <assert.h>
static unsigned sent,received;
static bool busy;
static uint8_t wire[64];
static int send_frame(void *ctx,const uint8_t *p,unsigned len)
{
    (void)ctx;
    if (busy) return EAGAIN;
    assert(len==60 && !memcmp(p,wire+4,len));
    sent++;
    return 0;
}
static int receive_frame(void *ctx,uint8_t *p,unsigned max)
{
    (void)ctx;
    assert(max>=60);
    if (received) return 0;
    memcpy(p,wire+4,60);
    received++;
    return 60;
}
int main(void)
{
    SnowNet s={0};
    PtOhci hub={0};
    assert(snow_net_open(&s,&hub,NULL) && !s.backend);
    assert(!snow_net_open(&s,&hub,"unknown"));
    assert(snow_net_open(&s,&hub,"isolated") && hub.nports==5);
    s.io=(PtNetIo){NULL,send_frame,receive_frame,NULL};
    uint8_t setup[]={0,9,1,0,0,0,0,0};
    assert(snow_net_packet(&s,0,PT_USB_SETUP,setup,8,0)==8);
    pt_write_le(wire,2,60); pt_write_le(wire+2,2,~60u);
    wire[16]=8; wire[18]=0x45; wire[27]=17;
    wire[39]=68; wire[41]=53;
    assert(snow_net_packet(&s,3,PT_USB_OUT,wire,64,0)==64 && !sent);
    wire[41]=67;
    assert(snow_net_packet(&s,3,PT_USB_OUT,wire,64,0)==64 && sent==1);
    wire[41]=53;
    s.isolated=false;
    busy=true;
    assert(snow_net_packet(&s,3,PT_USB_OUT,wire,31,0)==31);
    assert(snow_net_packet(&s,3,PT_USB_OUT,wire+31,33,0)==PT_USB_NAK);
    busy=false;
    assert(snow_net_packet(&s,3,PT_USB_OUT,wire+31,33,0)==33 && sent==2);
    uint8_t packet[64];
    assert(snow_net_packet(&s,2,PT_USB_IN,packet,64,0)==64 && !memcmp(packet,wire,64));
    assert(snow_net_packet(&s,2,PT_USB_IN,packet,64,0)==0);
    assert(snow_net_packet(&s,2,PT_USB_IN,packet,64,0)==PT_USB_NAK);
    wire[2]^=1;
    assert(snow_net_packet(&s,3,PT_USB_OUT,wire,64,0)==PT_USB_STALL && s.errors==1);
    snow_net_close(&s);
    puts("PASS USB Ethernet isolation, outbound selection, backpressure, framing, short packet and reset");
}
