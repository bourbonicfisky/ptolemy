// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../../../include/audio.h"
#include "../../../include/usb.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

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

typedef struct {
    PtPcm pcm;
    PtAudioHost *host;
    unsigned packets, samples, audible, starts;
    uint8_t address, pending, config, alt, reply[128];
    unsigned length, pos;
} SnowAudio;

static void snow_audio_reset(void *opaque)
{
    SnowAudio *a=opaque;
    a->address=a->pending=a->config=a->alt=a->length=a->pos=0;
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
        a->config=value;
        a->alt=0;
        atomic_store(&a->pcm.stopped,1);
        break;
    case 0x10b:
        if (!a->config || index>1 || value>index || limit) return PT_USB_STALL;
        if (index) {
            if (value && !a->alt) a->starts++;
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
    (void)frame;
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
    for (unsigned i=0;i<n;i+=4) {
        int16_t l=pt_read_le(b+i,2),r=pt_read_le(b+i+2,2);
        if (l || r) a->audible++;
        pt_pcm_push(&a->pcm,l/32768.f,r/32768.f);
    }
    return (int)n;
}
