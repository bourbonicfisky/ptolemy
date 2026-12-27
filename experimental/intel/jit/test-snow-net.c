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
    unsigned len=ctx ? *(unsigned *)ctx : 60;
    assert(max>=60);
    if (received) return 0;
    memcpy(p,wire+4,len);
    received++;
    return (int)len;
}
static int control_request(SnowNet *s,unsigned req,unsigned value,unsigned n)
{
    uint8_t b[]={req>>8,req,value,value>>8,0,0,n,0};
    return snow_net_packet(s,0,PT_USB_SETUP,b,8,0);
}
static unsigned device_status(SnowNet *s)
{
    uint8_t b[2];
    assert(control_request(s,0x8000,0,2)==8);
    assert(snow_net_packet(s,0,PT_USB_IN,b,2,0)==2);
    return pt_read_le(b,2);
}
static void test_wakeup(SnowNet *s)
{
    uint8_t cfg[9];
    assert(control_request(s,0x8006,0x200,9)==8);
    assert(snow_net_packet(s,0,PT_USB_IN,cfg,9,0)==9);
    assert(cfg[7]&0x20); // 10.6.8 otherwise tries to reflash the adapter
    assert(control_request(s,3,1,0)==PT_USB_STALL);
    assert(control_request(s,9,1,0)==8 && device_status(s)==0);
    uint8_t link[8];
    assert(snow_net_packet(s,1,PT_USB_IN,link,8,65500)==8 && (link[2]&1));
    assert(snow_net_packet(s,1,PT_USB_IN,link,8,91)==PT_USB_NAK);
    assert(snow_net_packet(s,1,PT_USB_IN,link,8,92)==8 && (link[2]&1));
    for (unsigned reg=0x14;reg<=0x17;reg++) {
        uint8_t request[]={0xc0,7,16,0,reg,0,2,0},value[2];
        assert(snow_net_packet(s,0,PT_USB_SETUP,request,8,0)==8);
        assert(snow_net_packet(s,0,PT_USB_IN,value,2,0)==2 && pt_read_le(value,2));
    }
    uint8_t hash[8]={0xa5,0,1,0,0,0,0,0x80},readback[8];
    assert(control_request(s,0x4016,0,9)==PT_USB_STALL);
    assert(control_request(s,0x4016,0,8)==8);
    assert(snow_net_packet(s,0,PT_USB_OUT,hash,8,0)==8);
    assert(control_request(s,0xc015,0,8)==8);
    assert(snow_net_packet(s,0,PT_USB_IN,readback,8,0)==8 && !memcmp(readback,hash,8));
    assert(control_request(s,3,2,0)==PT_USB_STALL);
    assert(control_request(s,3,1,0)==8 && device_status(s)==2);
    assert(control_request(s,1,1,0)==8 && device_status(s)==0);
    assert(control_request(s,3,1,0)==8);
    snow_net_reset(s);
    assert(device_status(s)==0);
    puts("PASS USB Ethernet 10.6.8 configuration, remote wake, PHY, link notifications, filter and reset");
}
static int receive_burst(void *ctx,uint8_t *p,unsigned max)
{
    unsigned *index=ctx;
    if (*index>=13) return 0;
    unsigned len=*index==0 ? 61 : 1514;
    assert(max>=len);
    memset(p,++*index,len);
    return (int)len;
}
static void test_burst(SnowNet *s)
{
    unsigned fetched=0,seen=0;
    s->io.opaque=&fetched;
    s->io.receive=receive_burst;
    s->control=0x39a; // Snow Leopard selects a 16 KiB transfer
    uint8_t data[16384];
    for (int pass=0;pass<2;pass++) {
        unsigned size=0;
        for (;;) {
            assert(size+64<=sizeof data);
            int n=snow_net_packet(s,2,PT_USB_IN,data+size,64,0);
            assert(n>=0 && n<=64);
            size+=n;
            if (n<64) break;
        }
        for (unsigned at=0;at<size;) {
            assert(at+4<=size);
            unsigned len=pt_read_le(data+at,2);
            assert((len^pt_read_le(data+at+2,2))==65535);
            assert(len==(seen ? 1514 : 61) && at+4+len<=size);
            ++seen;
            for (unsigned j=0;j<len;j++) assert(data[at+4+j]==seen);
            at+=4+len;
            if (at&1) { assert(at<size && data[at]==0); at++; }
        }
        assert(seen==fetched && (pass ? seen==13 : seen>1 && seen<13));
    }
    assert(snow_net_packet(s,2,PT_USB_IN,data,64,0)==PT_USB_NAK);
    // A lone odd-length frame must include its pad, too.
    s->control=0;
    fetched=0;
    assert(snow_net_packet(s,2,PT_USB_IN,data,64,0)==64);
    assert(snow_net_packet(s,2,PT_USB_IN,data+64,64,0)==2);
    assert(fetched==1 && pt_read_le(data,2)==61 && data[64]==1 && data[65]==0);
    puts("PASS USB Ethernet batch alignment, order, transfer bounds and short tail");
}
int main(void)
{
    SnowNet s={0};
    PtOhci hub={0};
    assert(snow_net_open(&s,&hub,NULL) && !s.backend);
    assert(!snow_net_open(&s,&hub,"unknown"));
    assert(snow_net_open(&s,&hub,"isolated") && hub.nports==5);
    test_wakeup(&s);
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
    // A short NAT frame needs both zero padding and USB termination.
    for (unsigned len=42;len<=54;len+=12) {
        received=0;
        s.io.opaque=&len;
        memset(s.in,0xab,sizeof s.in);
        assert(snow_net_packet(&s,2,PT_USB_IN,packet,64,0)==64);
        assert(!memcmp(packet,wire,4+len));
        for (unsigned k=4+len;k<64;k++) assert(packet[k]==0);
        assert(snow_net_packet(&s,2,PT_USB_IN,packet,64,0)==0);
    }
    // Asleep: a frame wakes only an adapter armed for remote wake, and is
    // then the first one the driver reads.
    unsigned wakeLen=42;
    s.io.opaque=&wakeLen;
    received=0;
    assert(control_request(&s,1,1,0)==8 && !snow_net_wake(&s) && !received);
    assert(control_request(&s,3,1,0)==8 && snow_net_wake(&s) && received==1 && snow_net_wake(&s) && received==1);
    assert(snow_net_packet(&s,2,PT_USB_IN,packet,64,0)==64 && !memcmp(packet,wire,4+42));
    assert(snow_net_packet(&s,2,PT_USB_IN,packet,64,0)==0 && !snow_net_wake(&s));
    assert(control_request(&s,1,1,0)==8);
    puts("PASS USB Ethernet wakes a sleeping machine only when armed, and keeps the frame");
    s.io.opaque=NULL;
    wire[2]^=1;
    assert(snow_net_packet(&s,3,PT_USB_OUT,wire,64,0)==PT_USB_STALL && s.errors==1);
    test_burst(&s);
    snow_net_close(&s);
    puts("PASS USB Ethernet isolation, outbound selection, backpressure, framing, short packet and reset");
}
