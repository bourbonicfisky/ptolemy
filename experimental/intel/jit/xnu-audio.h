// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../../../include/audio.h"
#include "../../../include/usb.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

// Full speed USB Audio Class 1, adaptive stereo sink. The only alternate
// format is 44.1 kHz signed little-endian PCM. No host capture interface.
static const uint8_t snow_audio_device[]={
    18,1,0x10,1,0,0,0,64,0x09,0x12,0x41,0x50,0,1,0,1,0,1
};
static const uint8_t snow_audio_config[]={
    9,2,100,0,2,1,0,0x80,50,
    9,4,0,0,0,1,1,0,0,
    9,0x24,1,0,1,30,0,1,1,
    12,0x24,2,1,1,1,0,2,3,0,0,0,
    9,0x24,3,2,1,3,0,1,0,
    9,4,1,0,0,1,2,0,0,
    9,4,1,1,1,1,2,0,0,
    7,0x24,1,1,1,1,0,
    11,0x24,2,1,2,2,16,1,0x44,0xac,0,
    9,5,1,9,180,0,1,0,0,
    7,0x25,1,0,0,0,0
};
_Static_assert(sizeof snow_audio_config==100,"audio configuration length");

enum {
    SNOW_AUDIO_START=2816, SNOW_AUDIO_REFILL=1536,
    SNOW_AUDIO_SHIFT=208, SNOW_AUDIO_SEARCH=80, SNOW_AUDIO_OVERLAP=192,
    SNOW_AUDIO_JOIN=SNOW_AUDIO_SHIFT+SNOW_AUDIO_SEARCH,
    SNOW_AUDIO_BLOCK=2*SNOW_AUDIO_JOIN+SNOW_AUDIO_OVERLAP
};

typedef struct {
    PtPcm pcm;
    PtAudioHost *host;
    // Producer only. Both channels always use the same splice position.
    bool adaptive, warm_restart;
    unsigned buffered;
    uint64_t expanded, compressed, stream_underruns, stream_rendered;
    float block[SNOW_AUDIO_BLOCK][2];
    unsigned packets, samples, audible, starts;
    uint8_t address, pending, config, alt, reply[128];
    unsigned length, pos;
    // PT_XNU_AUDIO_CAPTURE: the guest's own samples, and one line per
    // packet with its USB frame number and length.
    FILE *capture, *capture_packets;
} SnowAudio;

// The single-processor desktop normally counts instructions at 2 GHz.
// While the speaker is active, pace the whole platform against the Mac,
// so USB, guest DMA completions and the sound mixer agree on elapsed time.
// Only the guest CPU thread touches this state. Never wait in CoreAudio.
typedef struct {
    uint64_t ticks, host_ns;
    int64_t debt;
    unsigned stream;
} SnowPlaybackClock;

static inline uint64_t snow_playback_delay(SnowPlaybackClock *c, SnowAudio *a,
                                           uint64_t *ticks, uint64_t now_ns)
{
    // Re-anchor at each new stream or after a pause. A large idle jump
    // must not turn into a long sleep or a burst of overdue interrupts.
    unsigned stream=a->starts;
    if (!c->host_ns || c->stream!=stream || now_ns-c->host_ns>100000000 ||
        *ticks-c->ticks>20000000) {
        *c=(SnowPlaybackClock){.ticks=*ticks,.host_ns=now_ns,.stream=stream};
        return 0;
    }
    int64_t elapsed=2*(int64_t)(now_ns-c->host_ns);
    // Rebuild the reserve gradually after a disk stall. Allow a callback's
    // worth of variation before trimming, and leave adaptive splicing to
    // its own controller. No samples are inserted or discarded here.
    if (!a->adaptive && atomic_load_explicit(&a->pcm.primed,memory_order_relaxed)) {
        unsigned level=pt_pcm_queued(&a->pcm);
        // Once playing, resume sooner after a gap. Queue feedback will
        // rebuild the remaining reserve without another silent wait.
        if (atomic_load_explicit(&a->pcm.latency,memory_order_relaxed)!=SNOW_AUDIO_REFILL)
            atomic_store_explicit(&a->pcm.latency,SNOW_AUDIO_REFILL,memory_order_relaxed);
        if (level<2560) elapsed+=elapsed/25;
        if (level>3200) elapsed-=elapsed/25;
    }
    int64_t debt=c->debt+elapsed-(int64_t)(*ticks-c->ticks);
    if (debt>24000000) debt=24000000;
    if (debt< -4000000) debt= -4000000;
    // Advance at most half a USB frame per dispatch. The guest gets
    // execution between successive timer ticks even during catch-up.
    if (debt>0) {
        int64_t advance=debt<1000000 ? debt : 1000000;
        *ticks+=advance;
        debt-=advance;
    }
    c->ticks=*ticks;
    c->host_ns=now_ns;
    c->debt=debt;
    return debt< -1000000 ? (uint64_t)(-debt)/2 : 0;
}

// The single CPU guest clock counts translated instructions. Its 44.1 kHz
// packets can arrive faster or slower than the Mac consumes them. Near a
// FIFO limit, crossfade between similar windows of the same stereo signal.
// Leave USB timing, guest sample counts and the CoreAudio callback alone.
static void snow_audio_flush(SnowAudio *a)
{
    unsigned count=a->buffered;
    if (!count) return;
    a->buffered=0;
    unsigned level=pt_pcm_queued(&a->pcm);
    int direction=0;
    bool recovering=atomic_load_explicit(&a->pcm.underruns,memory_order_relaxed)!=a->stream_underruns;
    bool primed=atomic_load_explicit(&a->pcm.primed,memory_order_relaxed);
    if (count==SNOW_AUDIO_BLOCK && (primed || recovering)) {
        // Start with the normal three blocks. After starvation, resume
        // from two and build a reserve while the queue is running low.
        if (recovering && !primed)
            atomic_store_explicit(&a->pcm.latency,2*SNOW_AUDIO_BLOCK,memory_order_relaxed);
        if (level<(recovering ? 1664u : 1024u)) direction=-1;
        if (level>2432) direction=1;
    }
    int shift=0;
    enum { join=SNOW_AUDIO_JOIN, overlap=SNOW_AUDIO_OVERLAP };
    if (direction) {
        float best=1e9f;
        // A 3–6.5 ms shift. Prefer the centre on silence and periodic ties.
        int radius=recovering ? 48 : SNOW_AUDIO_SEARCH;
        for (int n=0;n<=2*radius;n++) {
            int delta=(n&1) ? (n+1)/2 : -n/2;
            int offset=direction*(SNOW_AUDIO_JOIN-radius+delta);
            float error=0;
            for (int j=join;j<join+overlap;j+=2) {
                float l=a->block[j][0]-a->block[j+offset][0];
                float r=a->block[j][1]-a->block[j+offset][1];
                error+=l*l+r*r;
            }
            if (error<best) { best=error; shift=offset; }
            if (best==0) break;
        }
        if (shift<0) a->expanded+=(unsigned)-shift;
        else a->compressed+=(unsigned)shift;
    }
    for (int i=0;i<(int)count-shift;i++) {
        int pos=i>=join+overlap ? i+shift : i;
        float l=a->block[pos][0],r=a->block[pos][1];
        if (shift && i>=join && i<join+overlap) {
            float t=(float)(i-join)/(overlap-1);
            l+=t*(a->block[i+shift][0]-l);
            r+=t*(a->block[i+shift][1]-r);
        }
        pt_pcm_push(&a->pcm,l,r);
    }
}

static void snow_audio_reset(void *opaque)
{
    SnowAudio *a=opaque;
    a->buffered=0;
    a->address=a->pending=a->config=a->alt=a->length=a->pos=0;
    a->warm_restart=false;
    atomic_store(&a->pcm.stopped,1);
}

static unsigned snow_audio_address(void *opaque)
{
    return ((SnowAudio *)opaque)->address;
}

static int snow_audio_setup(SnowAudio *a,const uint8_t *b)
{
    unsigned value=pt_read_le(b+2,2), index=pt_read_le(b+4,2), limit=pt_read_le(b+6,2);
    a->pending=a->address;
    a->pos=a->length=0;
    switch (b[0]<<8|b[1]) {
    case 0x8006: {
        static const uint8_t lang[]={4,3,9,4};
        static const uint8_t name[]={28,3,'P',0,'t',0,'o',0,'l',0,'e',0,'m',0,'y',0,' ',0,'A',0,'u',0,'d',0,'i',0,'o',0};
        const uint8_t *d;
        if (value==0x100) d=snow_audio_device;
        else if (value==0x200) d=snow_audio_config;
        else if (value==0x300) d=lang;
        else if (value==0x301) d=name;
        else return PT_USB_STALL;
        a->length=value==0x200 ? sizeof snow_audio_config : d[0];
        memcpy(a->reply,d,a->length);
        break;
    }
    case 5:
        if (value>127 || limit) return PT_USB_STALL;
        a->pending=value;
        break;
    case 9:
        if (value>1 || limit) return PT_USB_STALL;
        snow_audio_flush(a);
        a->config=value;
        a->warm_restart=false;
        a->alt=0;
        atomic_store(&a->pcm.stopped,1);
        break;
    case 0x10b:
        if (!a->config || index>1 || value>index || limit) return PT_USB_STALL;
        if (index) {
            if (value && !a->alt) {
                a->starts++;
                if (a->adaptive) {
                    a->stream_underruns=atomic_load_explicit(&a->pcm.underruns,memory_order_relaxed);
                    a->stream_rendered=atomic_load_explicit(&a->pcm.frames,memory_order_relaxed);
                    // A clean streaming pause retains the same guest clock.
                    // Resume one block earlier if the output has drained.
                    unsigned latency=a->warm_restart && !pt_pcm_queued(&a->pcm)
                        ? 2*SNOW_AUDIO_BLOCK : 2048;
                    atomic_store_explicit(&a->pcm.latency,latency,memory_order_relaxed);
                } else if (a->host) {
                    atomic_store_explicit(&a->pcm.latency,SNOW_AUDIO_START,memory_order_relaxed);
                }
            }
            if (!value && a->alt) {
                snow_audio_flush(a);
                a->warm_restart=a->adaptive &&
                    atomic_load_explicit(&a->pcm.frames,memory_order_relaxed)!=a->stream_rendered &&
                    atomic_load_explicit(&a->pcm.underruns,memory_order_relaxed)==a->stream_underruns;
            }
            a->alt=value;
            atomic_store(&a->pcm.stopped,!value);
        }
        break;
    case 0x810a:
        if (index>1) return PT_USB_STALL;
        a->reply[0]=index ? a->alt : 0;
        a->length=1;
        break;
    case 0x8008:
        a->reply[0]=a->config;
        a->length=1;
        break;
    case 0x8000: case 0x8100: case 0x8200:
        a->reply[0]=a->reply[1]=0;
        a->length=2;
        break;
    default: return PT_USB_STALL;
    }
    if (a->length>limit) a->length=limit;
    return 8;
}

static int snow_audio_packet(void *opaque,unsigned ep,unsigned pid,uint8_t *b,unsigned n,uint16_t frame)
{
    SnowAudio *a=opaque;
    if (!ep) {
        if (pid==PT_USB_SETUP && n==8) return snow_audio_setup(a,b);
        if (!n) { if (pid==PT_USB_IN) a->address=a->pending; return 0; }
        if (pid!=PT_USB_IN) return PT_USB_STALL;
        if (n>a->length-a->pos) n=a->length-a->pos;
        memcpy(b,a->reply+a->pos,n);
        a->pos+=n;
        return (int)n;
    }
    if (ep!=1 || pid!=PT_USB_OUT || !a->alt || n>180 || n%4) return PT_USB_STALL;
    a->packets++;
    a->samples+=n/4;
    if (a->capture) {
        fwrite(b,1,n,a->capture);
        fprintf(a->capture_packets,"%u %u %u %llu\n",frame,n/4,a->starts,
                (unsigned long long)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000));
        // Whole packets on disk even if the run is stopped from outside.
        fflush(a->capture);
        fflush(a->capture_packets);
    }
    for (unsigned i=0;i<n;i+=4) {
        int16_t l=pt_read_le(b+i,2),r=pt_read_le(b+i+2,2);
        if (l || r) a->audible++;
        if (a->adaptive) {
            a->block[a->buffered][0]=l/32768.f;
            a->block[a->buffered++][1]=r/32768.f;
            if (a->buffered==SNOW_AUDIO_BLOCK) snow_audio_flush(a);
        } else pt_pcm_push(&a->pcm,l/32768.f,r/32768.f);
    }
    return (int)n;
}
