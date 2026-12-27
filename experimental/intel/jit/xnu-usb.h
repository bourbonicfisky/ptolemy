// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "x86-ahci.h"
#ifdef PT_XNU_AUDIO
#include "xnu-audio.h"
#endif
#include "../../../include/ohci.h"

#ifdef PT_XNU_OPTICS
#include "xnu-optics.h"
#endif

#ifdef PT_SNOW_NET
#include "snow-net.h"
#endif
#ifdef PT_SNOW_MEDIA
#include "snow-media.h"
#endif
#ifdef PT_SNOW_CAMERA
#include "../../../include/camera_macos.h"
enum { SNOW_CAMERA_PORT = 6 };
#endif

// The same controller, HID descriptors and host queues as the PowerPC board.
// All transfers and interrupt assertions are owned by the CPU thread.
typedef struct {
    SnowAHCI sata; // PCI bus is the first member of both objects.
    X86Bus downstream;
#ifdef PT_XNU_OPTICS
    SnowGPU gpu;
#endif
    PtOhci ohci;
    PtRamHooks usb_hooks;
#ifdef PT_SNOW_NET
    SnowNet net;
#endif
#ifdef PT_SNOW_MEDIA
    SnowMedia media;
#endif
#ifdef PT_SNOW_CAMERA
    PtUsbUvc camera;
    bool camera_on;
#endif
#ifdef PT_XNU_AUDIO
    SnowAudio audio;
#endif
    PtHid hid[3];
    uint32_t pci[64];
    uint64_t next_frame;
    unsigned probes, accesses;
    bool asserted;
} SnowBoard;

static inline void snow_usb_irq(void *ctx, int high)
{
    SnowBoard *b=ctx;
    b->asserted=high;
    if (high && !(b->pci[1]&1024)) __atomic_fetch_or(&b->sata.bus.levels,1u<<18,__ATOMIC_RELEASE);
    else __atomic_fetch_and(&b->sata.bus.levels,~(1u<<18),__ATOMIC_RELEASE);
}

static inline bool snow_config(X86Bus *bus, uint32_t a, unsigned n, uint64_t *v, bool store)
{
    SnowBoard *b=(SnowBoard *)bus;
#ifdef PT_XNU_OPTICS
#ifdef PT_XNU_PRIMARY
    if ((a>>8)==2*8) {
        if (n!=1 && n!=2 && n!=4) return false;
        if (!store) *v=UINT32_MAX>>(32-8*n);
        return true;
    }
#endif
    if ((a>>8)==3*8 && b->gpu.card) return snow_gpu_config(&b->gpu,a,n,v,store);
#endif
    if ((a>>8)!=4*8) return b->downstream.config(bus,a,n,v,store);
    if ((n!=1 && n!=2 && n!=4) || (a&(n-1))) return false;
    ++b->probes;
    unsigned i=(a&255)/4, shift=8*(a&3);
    uint32_t mask=UINT32_MAX>>(32-n*8);
    if (store) {
        uint32_t bits=(i==1 ? 0x406 : i==4 ? 0xfffff000 : i==3 ? 65535 : i==15 ? 255 : 0)&(mask<<shift);
        b->pci[i]=(b->pci[i]&~bits)|((*v<<shift)&bits);
        b->ohci.bus_master=!!(b->pci[1]&4);
        snow_usb_irq(b,b->asserted);
    } else *v=(b->pci[i]>>shift)&mask;
    return true;
}

static inline bool snow_mmio(X86Bus *bus, X86Memory *mem, uint64_t pa, unsigned n, uint64_t *v, bool store)
{
    SnowBoard *b=(SnowBoard *)bus;
#ifdef PT_XNU_OPTICS
    if (b->gpu.card && snow_gpu_access(&b->gpu,pa,n,v,store)) return true;
#endif
    if ((pa&~UINT64_C(4095))!=b->pci[4] || !(b->pci[1]&2))
        return b->downstream.mmio(bus,mem,pa,n,v,store);
    if (n!=4 || (pa&3)) return false;
    b->accesses++;
    if (store) pt_ohci_write(&b->ohci,pa&4095,*v);
    else *v=pt_ohci_read(&b->ohci,pa&4095);
    return true;
}

#ifdef PT_XNU_PRIMARY
static inline bool snow_video(X86Bus *bus,uint64_t pa,void *data,unsigned n,bool store)
{
    SnowGPU *g=&((SnowBoard *)bus)->gpu;
    uint64_t fb=g->pci[4]&~15u;
    if (!g->card || !(g->pci[1]&2) || !fb || fb>=0xf8000000 ||
        !n || n>4096 || pa-fb>2*g->vram_bytes-n) return false;
    g->pixels++;
    if (pt_radeon_vram(g->card,pa-fb,data,n,store)) return false;
    if (store) snow_cursor_note_vram(g,pa-fb,n);
    return true;
}
#endif

static inline int snow_usb_before(void *ctx, uint32_t at, size_t n, int write)
{
    SnowBoard *b=ctx;
    if (!x86_dma_range(b->ohci.ram.size,at,n)) return EINVAL;
    if (write && b->sata.ram_written) b->sata.ram_written(b->sata.ram_written_ctx,at,n);
    return 0;
}

static inline void snow_usb_init(SnowBoard *b, X86Memory *mem)
{
    b->downstream=b->sata.bus;
#ifdef PT_XNU_PRIMARY
    b->sata.bus.video=snow_video;
#endif
    b->sata.bus.config=snow_config;
    b->sata.bus.mmio=snow_mmio;
    b->pci[0]=0x00351033;
    b->pci[1]=2;
    b->pci[2]=0x0c031000;
    b->pci[4]=0xf8100000;
    b->pci[15]=0x112;
    for (unsigned i=0;i<3;i++) pt_hid_init(&b->hid[i],i);
    // Default Snow Leopard USB pointer endpoints to 1 ms polling (1000 Hz)
    // unless explicitly overridden, matching the PowerPC launcher.
    setenv("PT_POINTER_V2","1",0);
    // OHCI addresses are 32-bit. RAM remapped above 4 GiB is unreachable.
    b->usb_hooks=(PtRamHooks){snow_usb_before,b};
    PtRam ram={.bytes=mem->ram,.size=mem->size<X86_DEVICE_BASE ? mem->size : X86_DEVICE_BASE,
               .hooks=&b->usb_hooks};
    pt_ohci_init(&b->ohci,ram,b->hid,b->hid+1,b->hid+2,snow_usb_irq,b);
#ifdef PT_XNU_AUDIO
    pt_pcm_init(&b->audio.pcm,2048);
    PtUsbDevice speaker={&b->audio,snow_audio_reset,snow_audio_address,snow_audio_packet};
    pt_ohci_storage(&b->ohci,&speaker);
#endif
#ifdef PT_SNOW_MEDIA
    snow_media_init(&b->media,&b->ohci);
#endif
#ifdef PT_SNOW_CAMERA
    // PT_CAMERA=1: the Mac's camera as a USB Video Class camera, the same
    // device as on the PowerPC board (src/usb_uvc.c), on a port of its own.
    // PT_CAMERA=2: the device's test pattern, with no host camera.
    const char *camera=getenv("PT_CAMERA");
    b->camera_on=camera && atoi(camera)>0;
    if (b->camera_on) {
        pt_usb_uvc_init(&b->camera);
        if (atoi(camera)!=2) b->camera.source=pt_camera_macos_source();
        pt_ohci_ports(&b->ohci,SNOW_CAMERA_PORT+1);
        PtUsbDevice device=pt_usb_uvc_device(&b->camera);
        pt_ohci_plug(&b->ohci,SNOW_CAMERA_PORT,&device);
    }
#endif
    b->ohci.bus_master=0;
    b->next_frame=2000000;
}

static inline bool snow_usb_tick(SnowBoard *b, uint64_t ticks)
{
#ifdef PT_XNU_OPTICS
    if (b->gpu.card) {
#ifdef PT_XNU_PRIMARY
        SnowGPU *g=&b->gpu;
        if (g->enabled && g->mask && snow_blank_count(xnu_panel,ticks/2)!=snow_blank_count(xnu_panel,g->guest_ns)) {
            g->blank=true;
            g->blank_seen=false;
            snow_gpu_irq_sync(g);
            SNOW_GPU_TRACE(g,'B',0);
        }
        // After the comparison above, which used one rate for both times.
        if (snow_beam_lock(&snow_beam,xnu_panel,ticks/2,atomic_load_explicit(&snow_beam_frame_ps,memory_order_relaxed)))
            SNOW_GPU_TRACE(g,'L',(unsigned)(snow_beam.rate/1000000));
#endif
        b->gpu.guest_ns=ticks/2;
        pt_radeon_service(b->gpu.card,b->gpu.guest_ns);
#ifdef PT_XNU_PRIMARY
        if (g->cur_dirty) snow_cursor_sync(g);
#endif
    }
#endif
    bool dma=false;
#ifdef PT_SNOW_MEDIA
    snow_media_tick(&b->media,ticks);
#endif
    // Guest time is 2 GHz. Bound catch-up after a long MWAIT.
    for (unsigned count=0;count<32 && b->next_frame<=ticks;count++) {
        if (!pt_ohci_needs_clock(&b->ohci)) {
            b->next_frame=ticks+2000000;
            return dma;
        }
        b->next_frame+=2000000;
        pt_ohci_frame(&b->ohci);
        dma=true;
#ifdef PT_SNOW_CAMERA
        if (b->camera_on) pt_usb_uvc_tick(&b->camera);
#endif
#ifdef PT_XNU_AUDIO
        if (!b->audio.host && b->audio.alt) pt_pcm_drain(&b->audio.pcm);
#endif
    }
    return dma;
}

static inline void snow_usb_destroy(SnowBoard *b)
{
#ifdef PT_SNOW_NET
    snow_net_close(&b->net);
#endif
#ifdef PT_SNOW_MEDIA
    snow_media_destroy(&b->media);
#endif
#ifdef PT_SNOW_CAMERA
    if (b->camera_on) {
        printf("USB camera config=%u committed=%d frames=%llu\n",b->camera.configuration,b->camera.committed,
               (unsigned long long)b->camera.frames);
        pt_usb_uvc_close(&b->camera);
    }
#endif
#ifdef PT_XNU_AUDIO
    SnowAudio *a=&b->audio;
    if (a->host) {
        pt_audio_close(a->host);
        if (a->adaptive)
            printf("Adaptive audio expanded=%llu compressed=%llu buffered=%u\n",
                   (unsigned long long)a->expanded,(unsigned long long)a->compressed,a->buffered);
        printf("Host audio rendered=%llu dropped=%llu underruns=%llu\n",
               (unsigned long long)atomic_load(&a->pcm.frames),
               (unsigned long long)atomic_load(&a->pcm.dropped),
               (unsigned long long)atomic_load(&a->pcm.underruns));
    }
    printf("USB audio config=%u starts=%u packets=%u frames=%u nonzero=%u\n",
        a->config,a->starts,a->packets,a->samples,a->audible);
#endif
    for (unsigned i=0;i<3;i++) pt_hid_destroy(&b->hid[i]);
}
