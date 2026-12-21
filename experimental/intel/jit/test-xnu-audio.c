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

// Simulate a 10 ms output callback while the virtual clock runs at
// 80%, 100% or 120% speed. The input is a 441 Hz antiphase stereo tone.
static void drift_test(unsigned packets)
{
    pt_pcm_init(&a.pcm,2048);
    request(9,1,0,0);
    a.adaptive=true;
    a.expanded=a.compressed=a.samples=a.buffered=0;
    request(0x10b,1,1,0);
    uint8_t buf[180];
    unsigned n=0,phase=0,played=0;
    for (unsigned t=0;t<400;t++) {
        for (unsigned k=0;k<packets;k++) {
            unsigned frames=44+(++n%10==0);
            for (unsigned j=0;j<frames;j++) {
                int sample=((int)(phase++%100)-50)*512;
                pt_write_le(buf+j*4,2,sample);
                pt_write_le(buf+j*4+2,2,-sample);
            }
            assert(snow_audio_packet(&a,1,PT_USB_OUT,buf,frames*4,n)==(int)frames*4);
        }
        float out[882];
        pt_pcm_render(&a.pcm,out,441);
        for (unsigned j=0;j<882;j+=2) {
            assert(out[j]==-out[j+1] && out[j]>=-1 && out[j]<=1);
            if (atomic_load(&a.pcm.primed))
                assert(out[j]==((int)(played++%100)-50)/64.f);
        }
    }
    request(0x10b,0,1,0);
    assert(!a.buffered && a.samples==phase && played>170000);
    assert(!atomic_load(&a.pcm.dropped) && !atomic_load(&a.pcm.underruns));
    assert((a.expanded!=0)==(packets<10) && (a.compressed!=0)==(packets>10));
    assert(a.samples+a.expanded==atomic_load(&a.pcm.frames)+pt_pcm_queued(&a.pcm)+a.compressed);
}

// Silence during an active refill is distinct from a partial callback
// and from callbacks while the guest endpoint is stopped.
static void priming_test(void)
{
    float out[16];
    PtPcm *p=&a.pcm;
    pt_pcm_init(p,8);
    pt_pcm_render(p,out,8);
    assert(!atomic_load(&p->priming_frames));
    atomic_store(&p->stopped,0);
    for (int i=0;i<7;i++) assert(pt_pcm_push(p,1,-1));
    pt_pcm_render(p,out,8);
    assert(atomic_load(&p->priming_frames)==8 && pt_pcm_queued(p)==7);
    assert(pt_pcm_push(p,1,-1));
    pt_pcm_render(p,out,8);
    assert(atomic_load(&p->frames)==8 && !atomic_load(&p->underruns));
    assert(pt_pcm_push(p,1,-1));
    pt_pcm_render(p,out,8);
    pt_pcm_render(p,out,8);
    assert(atomic_load(&p->underruns)==1 && atomic_load(&p->missing_frames)==7);
    assert(atomic_load(&p->priming_frames)==16);
    atomic_store(&p->stopped,1);
    pt_pcm_render(p,out,8);
    assert(atomic_load(&p->priming_frames)==16);
}

static void refill_test(void)
{
    pt_pcm_init(&a.pcm,2048);
    request(9,1,0,0);
    a.adaptive=true;
    a.buffered=a.expanded=a.compressed=0;
    request(0x10b,1,1,0);
    float out[1024];
    // No correction at startup. Three full blocks prime the FIFO.
    memset(a.block,0,sizeof a.block);
    for (unsigned i=0;i<3;i++) {
        a.buffered=SNOW_AUDIO_BLOCK;
        snow_audio_flush(&a);
    }
    assert(!a.expanded && !a.compressed && atomic_load(&a.pcm.latency)==2048);
    for (unsigned i=0;i<5;i++) pt_pcm_render(&a.pcm,out,512);
    assert(atomic_load(&a.pcm.underruns)==1 && !atomic_load(&a.pcm.primed));
    for (unsigned i=0;i<2;i++) {
        a.buffered=SNOW_AUDIO_BLOCK;
        snow_audio_flush(&a);
        pt_pcm_render(&a.pcm,out,512);
        assert(atomic_load(&a.pcm.primed)==i);
    }
    assert(a.expanded && !a.compressed && atomic_load(&a.pcm.priming_frames)==512);
    request(0x10b,0,1,0);
    pt_pcm_drain(&a.pcm);
    request(0x10b,1,1,0);
    assert(atomic_load(&a.pcm.latency)==2048);
    uint64_t before=a.expanded;
    a.buffered=SNOW_AUDIO_BLOCK;
    snow_audio_flush(&a);
    assert(a.expanded==before);
    request(0x10b,0,1,0);
}

static void restart_test(void)
{
    pt_pcm_init(&a.pcm,2048);
    a.adaptive=true;
    request(9,1,0,0);
    float out[2*SNOW_AUDIO_BLOCK];
    for (unsigned pass=0;pass<3;pass++) {
        request(0x10b,1,1,0);
        unsigned blocks=pass==1 ? 2 : 3;
        assert(atomic_load(&a.pcm.latency)==(pass==1 ? 2*SNOW_AUDIO_BLOCK : 2048));
        for (unsigned i=0;i<blocks;i++) {
            for (unsigned j=0;j<SNOW_AUDIO_BLOCK;j++) {
                a.block[j][0]=0.25f;
                a.block[j][1]=-0.25f;
            }
            a.buffered=SNOW_AUDIO_BLOCK;
            snow_audio_flush(&a);
            pt_pcm_render(&a.pcm,out,SNOW_AUDIO_BLOCK);
            assert(atomic_load(&a.pcm.primed)==(i+1==blocks));
        }
        request(0x10b,0,1,0);
        for (unsigned i=1;i<blocks;i++) pt_pcm_render(&a.pcm,out,SNOW_AUDIO_BLOCK);
        assert(!pt_pcm_queued(&a.pcm) && out[0]==0.25f && out[1]==-0.25f);
        pt_pcm_render(&a.pcm,out,SNOW_AUDIO_BLOCK);
        assert(!atomic_load(&a.pcm.underruns) && !atomic_load(&a.pcm.dropped));
        if (pass==1) request(9,1,0,0); // USB reconfiguration requires a cold prime.
    }
}

// Alternate slow translated frames and fast ones, with the same
// time-based 44.1 kHz sink throughout. No adaptation or silence insertion.
static void playback_clock_test(void)
{
    SnowPlaybackClock clock={0};
    uint64_t now=1000000,ticks=0,next_usb=2000000,next_callback=now+10000000;
    pt_pcm_init(&a.pcm,2048);
    a.host=(PtAudioHost *)&a; // presence flag only, no real output device
    request(9,1,0,0);
    request(0x10b,1,1,0);
    assert(atomic_load(&a.pcm.latency)==SNOW_AUDIO_START);
    assert(!snow_playback_delay(&clock,&a,&ticks,now));
    for (unsigned i=0;i<40000;i++) {
        unsigned elapsed=(i/4000)%2 ? 60000 : 300000;
        // A blocking write outlasts the clock's catch-up allowance.
        // The queue should refill before the next one.
        if (i%8000==2500) elapsed+=27000000;
        now+=elapsed;
        ticks+=200000;
        uint64_t nap=snow_playback_delay(&clock,&a,&ticks,now);
        assert(nap<=2000000);
        now+=nap;
        while (next_usb<=ticks) {
            unsigned n=44+(next_usb%20000000==0);
            next_usb+=2000000;
            for (unsigned j=0;j<n;j++) assert(pt_pcm_push(&a.pcm,.125f,-.125f));
        }
        while (now>=next_callback) {
            float out[882];
            next_callback+=10000000;
            pt_pcm_render(&a.pcm,out,441);
            if (i>500) assert(out[880]==.125f && out[881]==-.125f);
        }
    }
    assert(!atomic_load(&a.pcm.dropped) && !atomic_load(&a.pcm.underruns));
    uint64_t old=ticks;
    assert(!snow_playback_delay(&clock,&a,&ticks,now+=500000000) && ticks==old);
    assert(!snow_playback_delay(&clock,&a,&ticks,now+=50000000) && ticks==old+1000000);
    old=ticks;
    request(0x10b,0,1,0);
    pt_pcm_drain(&a.pcm);
    request(0x10b,1,1,0);
    assert(atomic_load(&a.pcm.latency)==SNOW_AUDIO_START);
    assert(!snow_playback_delay(&clock,&a,&ticks,now+1000000) && ticks==old && !clock.debt);
    float out[2*SNOW_AUDIO_START];
    for (unsigned i=0;i<SNOW_AUDIO_START;i++) assert(pt_pcm_push(&a.pcm,0,0));
    pt_pcm_render(&a.pcm,out,SNOW_AUDIO_START);
    now+=1100000;
    assert(!snow_playback_delay(&clock,&a,&ticks,now) && ticks==old+208000);
    assert(atomic_load(&a.pcm.latency)==SNOW_AUDIO_REFILL);
    for (unsigned i=0;i<3300;i++) assert(pt_pcm_push(&a.pcm,0,0));
    assert(!snow_playback_delay(&clock,&a,&ticks,now+100000) && ticks==old+400000);
    pt_pcm_render(&a.pcm,out,SNOW_AUDIO_START);
    pt_pcm_render(&a.pcm,out,SNOW_AUDIO_START);
    assert(atomic_load(&a.pcm.underruns)==1 && !atomic_load(&a.pcm.primed));
    for (unsigned i=0;i<SNOW_AUDIO_REFILL;i++) assert(pt_pcm_push(&a.pcm,.25f,-.25f));
    pt_pcm_render(&a.pcm,out,441);
    assert(out[880]==.25f && out[881]==-.25f);
    a.host=NULL;
    snow_audio_reset(&a);
    puts("PASS active playback clock, mixed CPU rates, bounded stalls, pause, restart and refill");
}

int main(void)
{
    playback_clock_test();
    priming_test();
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
    drift_test(8);
    drift_test(10);
    drift_test(12);
    refill_test();
    restart_test();
    puts("PASS adaptive stereo playback, clock drift, sample accounting and partial stop");
    puts("PASS USB audio enumeration, split DMA, frame wrap, stereo PCM, bounds and stop");
}
