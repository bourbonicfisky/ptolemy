// SPDX-License-Identifier: GPL-2.0-or-later
#include "xnu-audio.h"
#include "../../../include/ohci.h"
#include <assert.h>

static SnowAudio a;
static uint8_t ram[16384];

static void request(unsigned type, unsigned value, unsigned index, unsigned length)
{
    uint8_t setup[8]={type>>8,type,value,value>>8,index,index>>8,length,length>>8};
    assert(snow_audio_packet(&a,0,PT_USB_SETUP,setup,8,0)==8);
}

static void put(unsigned at,uint32_t v) { pt_write_le(ram+at,4,v); }

int main(void)
{
    PtOhci o;
    pt_pcm_init(&a.pcm,1);
    pt_ohci_init(&o,(PtRam){.bytes=ram,.size=sizeof ram},NULL,NULL,NULL,NULL,NULL);
    PtUsbDevice dev={&a,snow_audio_reset,snow_audio_address,snow_audio_packet};
    pt_ohci_storage(&o,&dev);
    pt_ohci_write(&o,0x60,16);
    for (unsigned i=0;i<10;i++) pt_ohci_frame(&o);
    uint8_t buf[180]={0};
    request(5,4,0,0);
    assert(a.address==0);
    assert(!snow_audio_packet(&a,0,PT_USB_IN,NULL,0,0) && a.address==4);
    request(0x8006,0x200,0,255);
    assert(snow_audio_packet(&a,0,PT_USB_IN,buf,64,0)==64);
    assert(snow_audio_packet(&a,0,PT_USB_IN,buf+64,64,0)==36);
    assert(!memcmp(buf,snow_audio_config,100));
    assert(snow_audio_packet(&a,1,PT_USB_OUT,buf,176,0)==PT_USB_STALL);
    request(9,1,0,0);
    request(0x10b,1,1,0);
    assert(snow_audio_packet(&a,1,PT_USB_OUT,buf,179,0)==PT_USB_STALL);
    pt_ohci_write(&o,4,0x8c);
    o.reg[15]=65534;
    for (unsigned i=0;i<32;i++) put(4*i,0x100);
    put(0x100,4 | 1<<7 | 1<<11 | 1<<15 | 180<<16);
    put(0x104,0x220);
    put(0x108,0x200);
    // Frame 65535 straddles two discontiguous pages. Frame zero has 45 samples.
    put(0x200,0xf100ffff);
    put(0x204,0x1000);
    put(0x208,0x220);
    put(0x20c,0x3161);
    put(0x210,0xf0aeeffe);
    pt_write_le(ram+0x1ffe,2,0x8000);
    pt_write_le(ram+0x3000,2,0x4000);
    pt_ohci_frame(&o);
    assert(a.samples==44 && a.audible==1 && !o.done && !pt_read_le(ram+0x210,2));
    pt_ohci_frame(&o);
    assert(a.samples==89 && a.packets==2 && pt_read_le(ram+0x84,4)==0x200);
    assert(!pt_read_le(ram+0x212,2) && pt_read_le(ram+0x108,4)==0x220);
    float audio[178];
    pt_pcm_render(&a.pcm,audio,89);
    assert(audio[0]==-1 && audio[1]==0.5 && !pt_pcm_queued(&a.pcm));
    for (unsigned i=2;i<178;i++) assert(audio[i]==0);
    // Reject an out-of-range buffer without reading it or committing a sample.
    put(0x108,0x200);
    put(0x200,0xf0000001);
    put(0x204,0x4000);
    put(0x20c,0x40af);
    put(0x210,0xe000);
    pt_ohci_frame(&o);
    assert((o.reg[3]&16) && a.samples==89);
    // Ten adaptive USB packets carry exactly 441 stereo samples.
    for (unsigned i=0;i<10;i++) {
        unsigned bytes=i==9 ? 180 : 176;
        assert(snow_audio_packet(&a,1,PT_USB_OUT,buf,bytes,i)==(int)bytes);
    }
    assert(pt_pcm_queued(&a.pcm)==441);
    request(0x10b,0,1,0);
    assert(!a.alt && atomic_load(&a.pcm.stopped));
    puts("PASS USB audio enumeration, split DMA, frame wrap, stereo PCM, bounds and stop");
}
