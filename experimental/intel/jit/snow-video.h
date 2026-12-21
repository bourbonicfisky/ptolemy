// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "snow-video-abi.h"
#include "pt_agent.h"
#include "pt_video.h"
#include <stdlib.h>
#include <stdio.h>

// Only copy ordinary user pages, one translation at a time. A missing
// mapping returns PTA_FAULT so the component can fault it in and retry.
typedef struct {
    X86Memory *mem;
    X86System *cpu;
    uint32_t address, stride;
} SnowVideoTarget;

static int snow_video_copy(SnowVideoTarget *t,uint32_t va,void *buf,uint32_t n,bool output)
{
    if (!va || (uint64_t)va+n>UINT64_C(1)<<32) return PTA_INVALID;
    uint8_t *bytes=buf;
    while (n) {
        unsigned count=4096-(va&4095);
        if (count>n) count=n;
        X86Walk walk=x86_walk(t->mem,va,output ? X86_WRITE : X86_READ,true);
        if (walk.status!=X86_MAPPED || !x86_dma_range(t->mem->size,walk.physical,count)) return PTA_FAULT;
        if (output) {
            memcpy(t->mem->ram+walk.physical,bytes,count);
            snoop(t->cpu,walk.physical,count);
        } else memcpy(bytes,t->mem->ram+walk.physical,count);
        bytes+=count;
        va+=count;
        n-=count;
    }
    return PTA_OK;
}

static int snow_video_picture(void *context,const uint8_t *src,uint32_t stride,uint32_t w,uint32_t h)
{
    SnowVideoTarget *t=context;
    uint64_t end=t->address+(uint64_t)(h-1)*t->stride+2*w;
    if (t->stride<2*w || end>(UINT64_C(1)<<32)) return PTA_DENIED;
    for (uint32_t y=0;y<h;y++) {
        int e=snow_video_copy(t,t->address+y*t->stride,(void *)(src+(size_t)y*stride),2*w,true);
        if (e) return e;
    }
    return PTA_OK;
}

static int snow_video_call(X86System *s,X86Memory *mem,uint32_t op,uint32_t va,uint32_t result[3])
{
    if (op==PTA_VIDEO_PROBE) {
        result[0]=PTV_VERSION;
        result[1]=pt_video_enabled();
        return PTA_OK;
    }
    SnowVideoTarget t={.mem=mem,.cpu=s};
    SnowVideoRequest r;
    int rc=snow_video_copy(&t,va,&r,sizeof r,false);
    if (rc) return rc;
    switch (op) {
    case PTA_VIDEO_OPEN:
    case PTA_VIDEO_DECODE: {
        if (!r.n || r.n>(op==PTA_VIDEO_OPEN ? 65536 : PTV_MAX_FRAME)) return PTA_INVALID;
        void *bytes=malloc(r.n);
        if (!bytes) return PTA_BUSY;
        rc=snow_video_copy(&t,r.ptr,bytes,r.n,false);
        if (!rc) rc=op==PTA_VIDEO_OPEN ? pt_video_open(bytes,r.n,r.frame>>16,r.frame&65535,result)
                                        : pt_video_decode(r.session,r.frame,bytes,r.n);
        free(bytes);
        return rc;
    }
    case PTA_VIDEO_FETCH:
        t.address=r.ptr;
        t.stride=r.n;
        rc=pt_video_fetch(r.session,r.frame,snow_video_picture,&t);
        if (!rc && r.frame==1) fprintf(stderr,"video: Snow Leopard received first picture, stride %u\n",r.n);
        return rc;
    case PTA_VIDEO_CLOSE: return pt_video_close(r.session);
    case PTA_VIDEO_DROP: return pt_video_drop(r.session,r.frame);
    default: return PTA_INVALID;
    }
}
