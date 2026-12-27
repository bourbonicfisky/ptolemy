// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdbool.h>
#include "../../../include/ohci.h"
#include "../../../include/net_user.h"
#ifdef PT_SNOW_WEB
#include "../../../include/web.h"
#endif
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
    uint8_t multicast[8];
    bool remote_wakeup;
    unsigned len,pos,txlen,rxlen,rxpos,controls,tx,rx,errors;
    uint8_t in[16384],out[PT_NET_FRAME+4];
    bool notify,isolated,trace;
    uint16_t link_frame;
    unsigned polls;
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
    memset(s->multicast,0,sizeof s->multicast);
    s->remote_wakeup=false;
    s->control=0;
    // AppleUSBEthernet 2.1.39 power-cycles the adapter if any PHY
    // vendor register from 0x14 to 0x17 reads zero at link-up.
    // Model a powered PHY with nonzero defaults for those four words.
    const uint16_t phy[32]={0x3100,0x782d,0x003b,0x1861,0x05e1,0x45e1,1,
                            [0x14]=1,[0x15]=1,[0x16]=1,[0x17]=1};
    memcpy(s->phy,phy,sizeof phy);
}
static unsigned snow_net_address(void *ctx) { return ((SnowNet *)ctx)->address; }

static int snow_net_setup(SnowNet *s,const uint8_t *p)
{
    static const uint8_t dev[]={18,1,0,2,0xff,0xff,0,64,0xac,5,2,0x14,0,2,0,1,0,1};
    static const uint8_t cfg[]={
        // Without remote wake (bmAttributes bit 5), AppleUSBEthernet
        // 2.1.39 repeatedly reflashes and re-enumerates the adapter.
        9,2,39,0,1,1,0,0xa0,50, 9,4,0,0,3,0xff,0xff,0,0,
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
    case 9: if (v>1 || n) return PT_USB_STALL; s->config=v; s->remote_wakeup=false; s->notify=true; break;
    case 0x8008: data=s->config; break;
    case 0x8000: data=s->remote_wakeup ? 2 : 0; break;
    case 1: case 3: // CLEAR_FEATURE / SET_FEATURE DEVICE_REMOTE_WAKEUP
        if (v!=1 || i || n || !s->config) return PT_USB_STALL;
        s->remote_wakeup=req==3;
        break;
    case 0x8100: case 0x8200: case 0x201: case 0x10b: case 0x810a: break;
    case 0x4006: case 0x400a: case 0x4012: case 0x401d:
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
    // AppleUSBEthernet 2.1.39 reads back the multicast hash after writing it.
    case 0xc015: case 0x4016:
        if (n!=sizeof s->multicast) return PT_USB_STALL;
        if (req==0xc015) memcpy(s->reply,s->multicast,n);
        else s->command=0x16;
        return 8;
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
    SnowNet *s=ctx;
    if (n>64) return PT_USB_STALL;
    if (!ep) {
        if (pid==PT_USB_SETUP) return n==8 ? snow_net_setup(s,b) : PT_USB_STALL;
        if (!n) { if (pid==PT_USB_IN) s->address=s->pending; return 0; }
        if (pid==PT_USB_OUT) {
            if (s->command==0x16) {
                if (n!=sizeof s->multicast) return PT_USB_STALL;
                memcpy(s->multicast,b,n);
                s->command=0;
            } else if (s->command==8 && n==2) {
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
        // The driver can forget its initial link indication during PHY
        // reset. Repeat the status at most once per 128 USB frames.
        if (n<8 || (!s->notify && (uint16_t)(frame-s->link_frame)<128)) return PT_USB_NAK;
        s->notify=false;
        s->link_frame=frame;
        memset(b,0,8); b[0]=0xa1; b[2]=1;
        return 8;
    }
    if (ep==2 && pid==PT_USB_IN) {
        if (s->trace) s->polls++;
        if (!s->rxlen) {
            // AX88772 RX_CTL bits 9:8 select a 2/4/8/16 KiB receive buffer.
            // Pack queued frames in one USB transfer. Align the next header
            // to a word and always leave space for a short final packet.
            unsigned capacity=2048u<<((s->control>>8)&3);
            s->rxpos=0;
            do {
                unsigned at=s->rxlen;
                if (at && at+4+PT_NET_FRAME>=capacity) break;
                // Reserve the header and a word for short termination even
                // in the smallest (2 KiB) mode. NAT frames are <=1514 bytes.
                unsigned limit=capacity-at-6;
                if (limit>PT_NET_FRAME) limit=PT_NET_FRAME;
                uint8_t *f=s->in+at+4;
                int got=s->io.receive(s->io.opaque,f,limit);
                if (got<=0 || (unsigned)got>limit) break;
                if (s->trace && got>=42 && f[12]==8 && f[13]==6)
                    fprintf(stderr,"net ARP rx op=%u len=%d\n",(unsigned)pt_read_be(f+20,2),got);
                if (s->trace && got>=54 && f[12]==8 && !f[13] && f[23]==6) {
                    fprintf(stderr,"net %llu rx %u>%u flags=%02x seq=%u ack=%u len=%d polls=%u\n",
                            (unsigned long long)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000)%1000000,(f[34]<<8)|f[35],(f[36]<<8)|f[37],f[47],
                            (unsigned)pt_read_be(f+38,4),(unsigned)pt_read_be(f+42,4),got-54,s->polls);
                }
                // NAT supplies Ethernet frames without wire padding or FCS.
                // After tracing, include padding in the adapter length for
                // short frames such as ARP replies and TCP acknowledgements.
                if (got<60) {
                    memset(f+got,0,60-got);
                    got=60;
                }
                // The header excludes the alignment byte, even on the last frame.
                pt_write_le(s->in+at,2,got); pt_write_le(s->in+at+2,2,~got);
                s->rxlen=at+4+got;
                if (s->rxlen&1) s->in[s->rxlen++]=0;
                s->rx++;
            } while (s->rxlen<capacity);
            if (!s->rxlen) return PT_USB_NAK;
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
            if (s->trace && len>=42 && f[12]==8 && f[13]==6)
                fprintf(stderr,"net ARP tx op=%u len=%u\n",(unsigned)pt_read_be(f+20,2),len);
            if (s->trace && len>=54 && f[12]==8 && !f[13] && f[23]==6)
                fprintf(stderr,"net %llu tx %u>%u flags=%02x seq=%u ack=%u win=%u len=%u%s\n",
                        (unsigned long long)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000)%1000000,(f[34]<<8)|f[35],(f[36]<<8)|f[37],f[47],
                        (unsigned)pt_read_be(f+38,4),(unsigned)pt_read_be(f+42,4),(f[48]<<8)|f[49],len-54,!s->isolated || local ? "" : " (not sent: isolated)");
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

// While the machine sleeps: has a frame arrived for an adapter the driver
// armed for remote wake? The frame waits in the receive buffer, framed as
// in snow_net_packet; the reset on the way up may still drop it, as a real
// adapter's does, and the sender repeats it.
static bool snow_net_wake(SnowNet *s)
{
    if (!s->remote_wakeup || !s->io.receive) return false;
    if (s->rxlen) return true;
    uint8_t *f=s->in+4;
    int got=s->io.receive(s->io.opaque,f,PT_NET_FRAME);
    if (got<=0 || got>PT_NET_FRAME) return false;
    if (got<60) { memset(f+got,0,60-got); got=60; }
    pt_write_le(s->in,2,got); pt_write_le(s->in+2,2,~got);
    s->rxpos=0;
    s->rxlen=4+(unsigned)got;
    if (s->rxlen&1) s->in[s->rxlen++]=0;
    s->rx++;
    return true;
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
#ifdef PT_SNOW_WEB
    // Shared networking: the guest's http:// requests go to the Mac's web
    // gateway, which fetches over modern HTTPS and rewrites pages for old
    // browsers, as for the PowerPC machines (src/web_macos.m). PT_WEB=0
    // sends port 80 straight out instead.
    const char *web=getenv("PT_WEB");
    if (!s->isolated && !(web && !strcmp(web,"0")) && !getenv("PT_SNOW_TEST_PORT")) { // the network check's own fixture is on port 80
        uint16_t port=pt_web_start();
        pt_user_net_web(s->backend,port);
        fprintf(stderr,"network: web gateway for old browsers %s\n",port ? "on" : "unavailable");
    }
#endif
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
