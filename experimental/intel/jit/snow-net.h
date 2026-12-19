// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdbool.h>
#include "../../../include/ohci.h"
#include "../../../include/net_user.h"
#include "../../../include/usb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Full-speed AX88772A. Endpoint 1 reports link, 2 receives, 3 transmits.
// The CPU owns USB packets. The NAT worker only sees complete copied frames.
typedef struct {
    PtUserNet *backend;
    PtNetIo io;
    uint8_t mac[6], address, pending, config, command, reg, reply[64];
    uint16_t phy[32], medium, control;
    unsigned len,pos,txlen,rxlen,rxpos,controls,tx,rx,errors;
    uint8_t in[PT_NET_FRAME+4],out[PT_NET_FRAME+4];
    bool notify,isolated,trace;
#ifdef PT_NATIVE_PROBE
    bool fixture;
#endif
} SnowNet;

static void snow_net_reset(void *ctx)
{
    SnowNet *s=ctx;
    s->address=s->pending=s->config=s->command=0;
    s->len=s->pos=s->txlen=s->rxlen=s->rxpos=0;
    s->notify=true;
    s->medium=0x336;
    s->control=0;
    const uint16_t phy[]={0x3100,0x782d,0x003b,0x1861,0x05e1,0x45e1,1};
    memcpy(s->phy,phy,sizeof phy);
}
static unsigned snow_net_address(void *ctx) { return ((SnowNet *)ctx)->address; }

static int snow_net_setup(SnowNet *s,const uint8_t *p)
{
    static const uint8_t dev[]={18,1,0,2,0xff,0xff,0,64,0xac,5,2,0x14,0,2,0,1,0,1};
    static const uint8_t cfg[]={
        9,2,39,0,1,1,0,0x80,50, 9,4,0,0,3,0xff,0xff,0,0,
        7,5,0x81,3,8,0,16, 7,5,0x82,2,64,0,0, 7,5,3,2,64,0,0
    };
    static const uint8_t lang[]={4,3,9,4};
    static const uint8_t name[]={18,3,'E',0,'t',0,'h',0,'e',0,'r',0,'n',0,'e',0,'t',0};
    unsigned v=pt_read_le(p+2,2),i=pt_read_le(p+4,2),n=pt_read_le(p+6,2);
    unsigned req=p[0]*256+p[1];
    s->controls++;
    if (s->trace && s->controls<=150) fprintf(stderr,"Ethernet setup %04x v=%04x i=%04x n=%u\n",req,v,i,n);
    s->pending=s->address;
    s->command=0;
    s->pos=0;
    s->len=n<sizeof s->reply ? n : sizeof s->reply;
    memset(s->reply,0,sizeof s->reply);
    unsigned data=0;
    switch (req) {
    case 0x8006: {
        const uint8_t *d=v==0x100 ? dev : v==0x200 ? cfg : v==0x300 ? lang : v==0x301 ? name : NULL;
        if (!d) return PT_USB_STALL;
        unsigned size=d==cfg ? sizeof cfg : d[0];
        if (s->len>size) s->len=size;
        memcpy(s->reply,d,s->len);
        return 8;
    }
    case 5: if (v>127 || n) return PT_USB_STALL; s->pending=v; break;
    case 9: if (v>1 || n) return PT_USB_STALL; s->config=v; s->notify=true; break;
    case 0x8008: data=s->config; break;
    case 0x8000: case 0x8100: case 0x8200: case 0x201: case 0x10b: case 0x810a: break;
    case 0x4006: case 0x400a: case 0x4012: case 0x4016: case 0x401d:
    case 0x401f: case 0x4020: case 0x4022: break;
    case 0xc007: data=s->phy[i&31]; break;
    case 0x4008: if (n!=2) return PT_USB_STALL; s->command=8; s->reg=i&31; break;
    case 0xc009: data=1; break;
    case 0xc00b:
        if (v>=4 && v<=6) data=pt_read_le(s->mac+(v-4)*2,2);
        break;
    case 0xc00f: data=s->control; break;
    case 0x4010: s->control=v; break;
    case 0xc011: data=0x120c15; break;
    case 0xc013: memcpy(s->reply,s->mac,6); return 8;
    case 0x4014: break;
    case 0xc019: data=0x1003; break;
    case 0xc01a: data=s->medium; break;
    case 0x401b: s->medium=v; break;
    case 0xc01c: case 0xc01e: break;
    case 0xc021: data=0x10; break;
    default: return PT_USB_STALL;
    }
    pt_write_le(s->reply,4,data);
    return 8;
}

static int snow_net_packet(void *ctx,unsigned ep,unsigned pid,uint8_t *b,unsigned n,uint16_t frame)
{
    (void)frame;
    SnowNet *s=ctx;
    if (n>64) return PT_USB_STALL;
    if (!ep) {
        if (pid==PT_USB_SETUP) return n==8 ? snow_net_setup(s,b) : PT_USB_STALL;
        if (!n) { if (pid==PT_USB_IN) s->address=s->pending; return 0; }
        if (pid==PT_USB_OUT) {
            if (s->command==8 && n==2) {
                unsigned value=pt_read_le(b,2);
                if (s->reg==0) value&=~0x8200u;
                s->phy[s->reg]=value;
            }
            return (int)n;
        }
        if (n>s->len-s->pos) n=s->len-s->pos;
        memcpy(b,s->reply+s->pos,n); s->pos+=n;
        return (int)n;
    }
    if (!s->config) return PT_USB_STALL;
    if (ep==1 && pid==PT_USB_IN) {
        if (!s->notify || n<8) return PT_USB_NAK;
        s->notify=false;
        memset(b,0,8); b[0]=0xa1; b[2]=1;
        return 8;
    }
    if (ep==2 && pid==PT_USB_IN) {
        if (!s->rxlen) {
            int got=s->io.receive(s->io.opaque,s->in+4,PT_NET_FRAME);
            if (got<=0 || got>PT_NET_FRAME) return PT_USB_NAK;
            pt_write_le(s->in,2,got); pt_write_le(s->in+2,2,~got);
            s->rxlen=4+got; s->rxpos=0; s->rx++;
        }
        if (n>s->rxlen-s->rxpos) n=s->rxlen-s->rxpos;
        memcpy(b,s->in+s->rxpos,n); s->rxpos+=n;
        if (s->rxpos==s->rxlen && n<64) s->rxlen=0;
        return (int)n;
    }
    if (ep!=3 || pid!=PT_USB_OUT) return PT_USB_STALL;
    if (s->txlen+n>sizeof s->out) { s->txlen=0; s->errors++; return PT_USB_STALL; }
    memcpy(s->out+s->txlen,b,n);
    unsigned used=s->txlen+n;
    if (used>=4) {
        unsigned len=pt_read_le(s->out,2);
        if (len>PT_NET_FRAME || (len^pt_read_le(s->out+2,2))!=65535) {
            s->txlen=0; s->errors++; return PT_USB_STALL;
        }
        if (used>=len+4) {
            uint8_t *f=s->out+4;
            // Isolated mode feeds only ARP and fixed-header DHCP to the router.
            bool local=(len>=14 && f[12]==8 && f[13]==6) ||
                (len>=42 && f[12]==8 && !f[13] && f[14]==0x45 && f[23]==17 &&
                 !f[34] && f[35]==68 && !f[36] && f[37]==67);
#ifdef PT_NATIVE_PROBE
            // Only the diagnostic runner can use a loopback test fixture.
            // Match IPv4 without options so the port offset is unambiguous.
            if (s->fixture && len>=54 && f[12]==8 && !f[13] && f[14]==0x45 && f[23]==6 &&
                !memcmp(f+30,"\xc0\x00\x02\x01",4) && !f[36] && f[37]==80) local=true;
#endif
            if (len>=14 && (!s->isolated || local)) {
                int rc=s->io.send(s->io.opaque,f,len);
                if (rc==EAGAIN) return PT_USB_NAK;
                if (rc) s->errors++; else s->tx++;
            }
            used=0;
        }
    }
    s->txlen=used;
    return (int)n;
}

static bool snow_net_open(SnowNet *s,PtOhci *o,const char *mode)
{
    if (!mode) return true;
    s->isolated=!strcmp(mode,"isolated");
    if (!s->isolated && strcmp(mode,"nat")) return false;
    s->trace=getenv("PT_NET_TRACE")!=NULL;
    int err=0;
    s->backend=pt_user_net_open(NULL,NULL,s->mac,&err);
    if (!s->backend) { fprintf(stderr,"Cannot start Ethernet (%d)\n",err); return false; }
    s->io=pt_user_net_io(s->backend);
    snow_net_reset(s);
    PtUsbDevice nic={s,snow_net_reset,snow_net_address,snow_net_packet};
    pt_ohci_camera(o,&nic);
    return true;
}
static void snow_net_close(SnowNet *s)
{
    if (!s->backend) return;
    printf("USB Ethernet config=%u controls=%u rxctl=%x tx=%u rx=%u errors=%u\n",
        s->config,s->controls,s->control,s->tx,s->rx,s->errors);
    pt_user_net_close(s->backend);
}
