// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../optics/pci-core.h"
#include "snow-cursor.h"
#ifdef PT_XNU_PRIMARY
#include "snow-beam.h"
#include "snow-ddc.h"
#endif
#include "xnu-image.h"
#if defined(PT_XNU_PRIMARY) && defined(PT_X86_HVF)
#include "x86-dbt.h"
#endif
#include <os/lock.h>
#include <string.h>
// Set while a hang is traced: every guest register read (xnu-run.c).
static void (*xnu_gpu_read_probe)(uint32_t, uint32_t);

// The opt-in primary board gives slot 03.0 the boot display. Otherwise
// keep the independent firmware display for secondary endpoint tests.
// Development trace (OPTICS_FRAME_TRACE): the display controller's events beside the card's.
extern void optics_frontend_trace_event(PtRadeon *, char, uint64_t) __attribute__((weak_import));
#define SNOW_GPU_TRACE(g,what,value) do { if (optics_frontend_trace_event) optics_frontend_trace_event((g)->card,what,value); } while (0)

typedef struct {
    PtRadeon *card;
    uint32_t pci[64], mc[256], tx[256], mc_index, tx_index;
    size_t ram_size;
    uint32_t vram_bytes;
    X86Bus *bus;
    void (*ram_written)(void *, uint64_t, size_t);
    void *ram_written_ctx;
    uint64_t guest_ns;
    os_unfair_lock irq_lock;
    bool asserted, async_cp;
#ifdef PT_XNU_PRIMARY
    bool enabled, blank, mask;
    uint8_t lut_index, lut_component;
    // The interrupt handler has read this frame's vertical blank status. The
    // line then drops until the next frame even if nothing acknowledges it:
    // after sleep the X1000 driver unmasks the interrupt before it can
    // service it, and a level nobody clears would be all one CPU does.
    bool blank_seen;
    unsigned deferred_scans, scan_retries;
    bool cursor_shown; // the hardware cursor had a visible pixel at the last scan
#ifdef PT_XNU_PROFILE
    uint32_t cursor_mode, cursor_addr, cursor_size;
#endif
    uint32_t scan_width, scan_height, scan_pitch;
    uint32_t cur_mode, cur_addr, cur_size, cur_pos, cur_hot;
    bool cur_dirty, cur_has_opaque;
    SnowCursorState cursor;
#endif
    unsigned probes, registers, pixels, kicks, errors;
} SnowGPU;

static inline int snow_page(void *opaque, const uint8_t *vram, size_t size,
                            uint64_t gpu, int write, uint64_t *offset)
{
    SnowGPU *g=opaque;
    uint32_t r10=__atomic_load_n(&g->tx[0x10],__ATOMIC_ACQUIRE);
    if (!(r10&1)) return 0;
    uint64_t start=((uint64_t)__atomic_load_n(&g->tx[0x15],__ATOMIC_RELAXED)<<32)|
                   __atomic_load_n(&g->tx[0x14],__ATOMIC_RELAXED);
    uint64_t end=((uint64_t)__atomic_load_n(&g->tx[0x17],__ATOMIC_RELAXED)<<32)|
                 __atomic_load_n(&g->tx[0x16],__ATOMIC_RELAXED);
    if (gpu<start || gpu>=end) return 0;
    uint32_t base=__atomic_load_n(&g->mc[4],__ATOMIC_RELAXED)<<16;
    uint32_t r13=__atomic_load_n(&g->tx[0x13],__ATOMIC_RELAXED);
    uint32_t pci1=__atomic_load_n(&g->pci[1],__ATOMIC_RELAXED);
    uint64_t page=(gpu-start)>>12;
    if (!(pci1&4) || ((start|end)&4095) || r13<base ||
        (r13&3) || page>=131072 || size<4) return -1;
    uint64_t at=r13-base+page*4;
    if (at>size-4) return -1;
    uint32_t entry;
    memcpy(&entry,vram+at,4);
    uint64_t pa=(uint64_t)(entry&~15u)<<8;
    if ((!pa && !(entry&12)) || !x86_dma_range(g->ram_size,pa,4096) ||
        ((r10&32) && !(entry&(write ? 4 : 8)))) return -1;
    *offset=pa;
    return 1;
}

#ifdef PT_XNU_PRIMARY
// The vertical blank interrupt follows the same beam the guest reads at
// 60A0h: it rises as the last visible line ends. A fixed 60.000 Hz beside a
// panel of 59.81 Hz (1280x800) slipped a whole frame against the beam every
// five seconds.
//
// The beam itself can follow the Mac's display (snow-beam.h): the viewer
// stores the frame time it wants, and the device service applies it.
static SnowBeam snow_beam;
// The panel's EDID and the connector it is on: 7E40h, the second the driver
// asks. Answering on 7E60h, the first, panics the guest. The same bytes are
// in the device properties, which the driver falls back to.
static const uint8_t *snow_panel_edid;
static SnowDDC snow_ddc;
#define SNOW_PANEL_DDC 0x7e40u
static _Atomic uint64_t snow_beam_frame_ps;
static inline uint64_t snow_blank_count(const PtPanelMode *m, uint64_t guest_ns)
{
    uint64_t clocks=snow_beam_clocks(&snow_beam,m,guest_ns);
    return (clocks+(uint64_t)m->vfront*m->htotal)/((uint64_t)m->htotal*m->vtotal);
}

// Guest time of the next one, for the processor's idle wait and the device service.
static inline uint64_t snow_blank_next_ns(const PtPanelMode *m, uint64_t guest_ns)
{
    uint64_t clocks=(snow_blank_count(m,guest_ns)+1)*((uint64_t)m->htotal*m->vtotal)-(uint64_t)m->vfront*m->htotal;
    return snow_beam_ns(&snow_beam,m,clocks);
}
#endif

static inline void snow_gpu_irq_sync(SnowGPU *g)
{
    os_unfair_lock_lock(&g->irq_lock);
    int high=g->asserted;
#ifdef PT_XNU_PRIMARY
    high|=g->blank && g->mask && !g->blank_seen;
#endif
    uint32_t pci1=__atomic_load_n(&g->pci[1],__ATOMIC_RELAXED);
    if (high && !(pci1&1024)) __atomic_fetch_or(&g->bus->levels,1u<<17,__ATOMIC_RELEASE);
    else __atomic_fetch_and(&g->bus->levels,~(1u<<17),__ATOMIC_RELEASE);
    os_unfair_lock_unlock(&g->irq_lock);
}

static inline void snow_gpu_irq(void *opaque, int high)
{
    SnowGPU *g=opaque;
    os_unfair_lock_lock(&g->irq_lock);
    g->asserted=high!=0;
#ifdef PT_XNU_PRIMARY
    high|=g->blank && g->mask && !g->blank_seen;
#endif
    uint32_t pci1=__atomic_load_n(&g->pci[1],__ATOMIC_RELAXED);
    if (high && !(pci1&1024)) __atomic_fetch_or(&g->bus->levels,1u<<17,__ATOMIC_RELEASE);
    else __atomic_fetch_and(&g->bus->levels,~(1u<<17),__ATOMIC_RELEASE);
    os_unfair_lock_unlock(&g->irq_lock);
}

static inline void snow_gpu_ram_written(void *opaque, uint64_t pa, size_t len)
{
    SnowGPU *g=opaque;
    if (g->ram_written) g->ram_written(g->ram_written_ctx,pa,len);
}

#if defined(PT_XNU_PRIMARY) && defined(PT_X86_HVF)
static inline void snow_cursor_note_vram_cb(void *opaque, uint64_t off, uint64_t n)
{
    SnowGPU *g=opaque;
    uint32_t base=__atomic_load_n(&g->mc[4],__ATOMIC_RELAXED)<<16;
    uint32_t addr=__atomic_load_n(&g->cur_addr,__ATOMIC_RELAXED);
    if (addr>=base && addr-base<=g->vram_bytes-16384) {
        uint64_t cur=addr-base;
        if (off<cur+16384 && off+n>cur) __atomic_store_n(&g->cur_dirty,true,__ATOMIC_RELEASE);
    }
}

static inline void snow_direct_map(void *opaque, uint8_t *ptr, size_t n, int enable)
{
    SnowGPU *g=opaque;
    if (!enable || !ptr || !n) {
        x86_hvf_vram_map(NULL,0,0);
        return;
    }
    uint64_t fb=(uint64_t)(__atomic_load_n(&g->pci[4],__ATOMIC_RELAXED)&~15u)+(enable==3 ? n : 0);
    x86_hvf_vram_map(ptr,fb,n);
}

static inline int snow_vram_protect(void *opaque, uint64_t off, uint64_t n, unsigned prot)
{
    (void)opaque;
    return x86_hvf_vram_protect(off,n,prot);
}

static inline void snow_vram_guard(void *opaque,
                                   int (*fault)(void *, uint64_t, uint64_t, int, uint64_t, uint32_t),
                                   void *device)
{
    x86_hvf_vram_guard(fault,device,fault ? snow_cursor_note_vram_cb : NULL,opaque);
}
#endif

static inline bool snow_gpu_open_ex(SnowGPU *g, X86Memory *mem, X86Bus *bus, bool async_cp)
{
    // System Profiler looks for a VGA-class primary display. Keep the
    // secondary diagnostic adapter in the other-display subclass.
#ifdef PT_XNU_PRIMARY
    const uint32_t display_class=0x03000000;
#else
    const uint32_t display_class=0x03800000;
#endif
    // PCIe endpoint, Gen1 x16 in both link capabilities and link status.
    const uint32_t link=1|(16<<4);
    *g=(SnowGPU){.pci={0x71c51002,0x100002,display_class,[4]=0x80000008,
        [6]=0xf8200000,[13]=0x80,[15]=0x111,[32]=0x10010,[35]=link,[36]=link<<16},
        .bus=bus,.ram_size=mem->size>XNU_DESKTOP_RAM ? mem->size : mem->size<X86_VIDEO_BASE ? mem->size : X86_VIDEO_BASE,
        .irq_lock=OS_UNFAIR_LOCK_INIT,.async_cp=async_cp};
    if (!pt_optics_has_metal()) return false;
#if defined(PT_XNU_PRIMARY) && defined(PT_X86_HVF)
    const PtOpticsDirect direct={snow_direct_map,snow_vram_protect,snow_vram_guard};
    g->card=pt_optics_new_direct(1,async_cp ? 1 : 0,mem->ram,g->ram_size,snow_page,g,
                                 snow_gpu_irq,snow_gpu_ram_written,&direct);
#else
    g->card=async_cp
        ? pt_optics_new_async(1,mem->ram,g->ram_size,snow_page,g,snow_gpu_irq,snow_gpu_ram_written)
        : pt_optics_new(1,mem->ram,g->ram_size,snow_page,g,snow_gpu_irq,snow_gpu_ram_written);
#endif
    if (!g->card) return false;
    pt_optics_config(g->card,(uint8_t *)g->pci);
    // The shared PPC frontend resets aperture zero to big-endian lanes.
    uint32_t surface=0;
    if (pt_radeon_mmio(g->card,0xb00,(uint8_t *)&surface,4,1)) return false;
    g->vram_bytes=pt_optics_vram_mb()<<20;
    g->mc[4]=0x8000u | ((0x80000000u+g->vram_bytes-1)&0xffff0000u);
    fprintf(stderr,"Optics VRAM %u MiB\n",g->vram_bytes>>20);
#ifdef PT_XNU_PRIMARY
    g->enabled=true;
    const PtPanelMode *m=xnu_panel;
    unsigned h=m->htotal-m->hfront, v=m->vtotal-m->vfront;
    unsigned w=m->width, y=m->height;
    uint32_t initial[][2]={
        {8,0x80},{12,35u<<5},{8,0x84},{12,29u<<5},{8,0},
        {0x6000,m->htotal-1},{0x6004,((h-w)<<16)|h},{0x6008,m->hsync<<16},
        {0x6020,m->vtotal-1},{0x6024,((v-y)<<16)|v},{0x6028,m->vsync<<16},
        {0x6584,(w<<16)|y},{0x6104,2},{0x6110,0x80008000},
        {0x6120,w},{0x6134,w},{0x6138,y},{0x6100,1},{0x6080,1},
        {0x200,(w/8-1)<<16},{0x208,(y-1)<<16},{0x22c,w/8},{0x224,0x8000}
    };
    for (unsigned i=0;i<sizeof initial/sizeof *initial;i++)
        if (pt_radeon_mmio(g->card,initial[i][0],(uint8_t *)&initial[i][1],4,1)) return false;
    g->scan_width=w;
    g->scan_height=y;
    g->scan_pitch=w;
    g->cursor.lock=OS_UNFAIR_LOCK_INIT;
#endif
    return !pt_radeon_mmio(g->card,0x148,(uint8_t *)&g->mc[4],4,1);
}

static inline bool snow_gpu_open(SnowGPU *g, X86Memory *mem, X86Bus *bus)
{
    return snow_gpu_open_ex(g,mem,bus,false);
}

static inline bool snow_gpu_config(SnowGPU *g, unsigned a, unsigned n, uint64_t *v, bool store)
{
    if ((n!=1 && n!=2 && n!=4) || (a&(n-1))) return false;
    unsigned i=(a&255)/4, shift=(a&3)*8;
    uint32_t mask=UINT32_MAX>>(32-8*n);
    g->probes++;
    if (store) {
        uint32_t bits=(i==1 ? 0x406 : i==4 ? ~(2*g->vram_bytes-1u) : i==6 ? 0xffff0000 :
                       i==3 ? 65535 : i==15 ? 255 : 0)&(mask<<shift);
        __atomic_store_n(&g->pci[i],(g->pci[i]&~bits)|((*v<<shift)&bits),__ATOMIC_RELEASE);
        snow_gpu_irq_sync(g);
        pt_optics_config(g->card,(uint8_t *)g->pci);
    } else *v=(g->pci[i]>>shift)&mask;
    return true;
}

#ifdef PT_XNU_PRIMARY
static inline bool snow_surface(SnowGPU *g,uint32_t *width,uint32_t *height,uint32_t *stride,uint32_t *offset)
{
    uint32_t addr=0,pitch=0,format=0;
    if (pt_radeon_mmio(g->card,0x6110,(uint8_t *)&addr,4,0) ||
        pt_radeon_mmio(g->card,0x6120,(uint8_t *)&pitch,4,0) ||
        pt_radeon_mmio(g->card,0x6104,(uint8_t *)&format,4,0)) return false;
    uint32_t base=g->mc[4]<<16;
    uint32_t w=0,h=0;
    if (pt_radeon_mmio(g->card,0x6134,(uint8_t *)&w,4,0) ||
        pt_radeon_mmio(g->card,0x6138,(uint8_t *)&h,4,0)) return false;
    // A game can replace the boot panel with a smaller, padded surface.
    // The scanout copy is tightly packed. Reject partially programmed modes.
    if (!w || !h || w>4096 || h>4096 || (w&7) || (pitch&7) ||
        pitch<w || pitch>0x7ff*8 || addr<base || (format&~0x300000u)!=2 ||
        (uint64_t)w*h*4>X86_VIDEO_SIZE ||
        (uint64_t)(addr-base)+(uint64_t)pitch*h*4>g->vram_bytes) return false;
    *width=w;
    *height=h;
    *stride=pitch;
    *offset=addr-base;
    return true;
}

static inline void snow_cursor_publish_pos(SnowGPU *g)
{
    unsigned fmt=(g->cur_mode>>8)&3;
    bool enabled=(g->cur_mode&1) && (fmt==2 || fmt==3);
    bool premult=fmt==2;
    int left=(int)((g->cur_pos>>16)&8191)-(int)((g->cur_hot>>16)&63);
    int top=(int)(g->cur_pos&8191)-(int)(g->cur_hot&63);
    bool shown=enabled && g->cur_has_opaque &&
               left<(int)g->scan_width && top<(int)g->scan_height;
    atomic_store_explicit(&g->cursor.pos,snow_cursor_pack(left,top,shown,premult),memory_order_release);
    g->cursor_shown=shown;
}

static inline void snow_cursor_sync(SnowGPU *g)
{
    g->cur_dirty=false;
    unsigned fmt=(g->cur_mode>>8)&3;
    bool enabled=(g->cur_mode&1) && (fmt==2 || fmt==3);
    uint32_t base=g->mc[4]<<16;
    unsigned width=(g->cur_size>>16)+1, height=(g->cur_size&65535)+1;
    uint8_t pixels[64*64*4];
    bool valid=enabled && width<=64 && height<=64 &&
               g->cur_addr>=base && g->cur_addr-base<=g->vram_bytes-16384 &&
               !pt_radeon_vram(g->card,g->cur_addr-base,pixels,256*height,0);
    bool opaque=false;
    for (unsigned i=3;valid && !opaque && i<256*height;i+=4) opaque=pixels[i]!=0;
    g->cur_has_opaque=opaque;
    if (valid) {
        os_unfair_lock_lock(&g->cursor.lock);
        g->cursor.width=width;
        g->cursor.height=height;
        memcpy(g->cursor.pixels,pixels,256*height);
        if (height<64) memset(g->cursor.pixels+256*height,0,256*(64-height));
        g->cursor.gen++;
        os_unfair_lock_unlock(&g->cursor.lock);
    }
    snow_cursor_publish_pos(g);
}

static inline void snow_cursor_note_vram(SnowGPU *g, uint64_t off, uint64_t n)
{
    uint32_t base=g->mc[4]<<16;
    if (g->cur_addr>=base && g->cur_addr-base<=g->vram_bytes-16384) {
        uint64_t cur=g->cur_addr-base;
        if (off<cur+16384 && off+n>cur) g->cur_dirty=true;
    }
}

static inline bool snow_sync_crtc(SnowGPU *g)
{
    uint32_t w,h,pitch,offset;
    if (!snow_surface(g,&w,&h,&pitch,&offset)) return false;
    if (g->scan_width!=w || g->scan_height!=h || g->scan_pitch!=pitch) {
        uint32_t horizontal=(w/8-1)<<16,vertical=(h-1)<<16,stride=pitch/8;
        if (pt_radeon_mmio(g->card,0x200,(uint8_t *)&horizontal,4,1) ||
            pt_radeon_mmio(g->card,0x208,(uint8_t *)&vertical,4,1) ||
            pt_radeon_mmio(g->card,0x22c,(uint8_t *)&stride,4,1)) return false;
        g->scan_width=w;
        g->scan_height=h;
        g->scan_pitch=pitch;
        snow_cursor_publish_pos(g);
    }
    // The card's own page flips move it too (reg_write in frontend.c).
    uint32_t shown=0;
    if (pt_radeon_mmio(g->card,0x224,(uint8_t *)&shown,4,0)) return false;
    return shown==offset || !pt_radeon_mmio(g->card,0x224,(uint8_t *)&offset,4,1);
}
#endif

static inline bool snow_gpu_access(SnowGPU *g, uint64_t pa, unsigned n, uint64_t *v, bool store)
{
    if (!(g->pci[1]&2) || (n!=1 && n!=2 && n!=4 && n!=8) || (pa&(n-1))) return false;
    uint64_t bar=g->pci[6], fb=g->pci[4]&~15u;
    if (!store) *v=0;
    if (bar && bar<0xfec00000 && pa-bar<65536 && n<=4) {
        unsigned a=pa-bar;
        g->registers++;
#ifdef PT_XNU_PRIMARY
        // AVIVO DC_LUT_RW_INDEX advances on a complete color entry.
        // The 10.6.8 ATI driver polls it after programming each entry.
        if (a==0x6488) {
            if (store) {
                g->lut_index=(uint8_t)*v;
                g->lut_component=0;
            } else *v=g->lut_index;
            return true;
        }
        if (store && n==4) {
            if (a==0x6494 || ((a==0x648c || a==0x6490) && ++g->lut_component==3)) {
                g->lut_index++;
                g->lut_component=0;
            }
            if (a==0x6080) g->enabled=*v&1;
            if (a==0x6540) g->mask=*v&1;
            if (a==0x6534 && (*v&16)) { g->blank=false; SNOW_GPU_TRACE(g,'C',0); }
            snow_gpu_irq_sync(g);
            if (a==0x6534) return true;
        }
        if (!store && n==4) {
            const PtPanelMode *m=xnu_panel;
            uint64_t clocks=snow_beam_clocks(&snow_beam,m,g->guest_ns);
            unsigned line=clocks/m->htotal%m->vtotal;
            unsigned end=m->vtotal-m->vfront;
            switch (a) {
            case 0x609c: *v=line>=end || line<end-m->height; return true;
            case 0x60a0: case 0x60ac: *v=((clocks%m->htotal)<<16)|line; return true;
            case 0x60a4: *v=clocks/(m->htotal*m->vtotal); return true;
            case 0x7af4: {
                uint32_t ctl=0;
                if (pt_radeon_mmio(g->card,0x7af0,(uint8_t *)&ctl,4,0)) return false;
                *v=(ctl&17)==17 ? 31 : 16;
                return true;
            }
            }
        }
#endif
        uint32_t *reg=NULL;
        switch (a&~3u) {
        case 0x30: reg=&g->tx_index; break;
        case 0x34: reg=&g->tx[g->tx_index&255]; break;
        case 0x70: reg=&g->mc_index; break;
        case 0x74: reg=&g->mc[g->mc_index&255]; break;
        }
        if (reg) {
            uint8_t *part=(uint8_t *)reg+(a&3);
            if (!store) memcpy(v,part,n);
            else {
                uint32_t tmp=*reg;
                memcpy((uint8_t *)&tmp+(a&3),v,n);
                __atomic_store_n(reg,tmp,__ATOMIC_RELEASE);
                if (reg==g->mc+4 || reg==g->mc+5) {
                    if (pt_radeon_mmio(g->card,reg==g->mc+4 ? 0x148 : 0x14c,(uint8_t *)&tmp,4,1)) return false;
#ifdef PT_XNU_PRIMARY
                    if (reg==g->mc+4) { snow_sync_crtc(g); g->cur_dirty=true; }
#endif
                    return true;
                }
            }
            return true;
        }
        bool kick=store && (a&~3u)==0x714;
        if (kick && !(g->pci[1]&4)) return false;
        if (pt_radeon_mmio(g->card,a,(uint8_t *)v,n,store)) return false;
#ifdef PT_XNU_PRIMARY
        // The displays' DDC wires (three ports of MASK, A, EN and Y): open
        // drain with pull-up resistors, so a wire reads high unless one side
        // pulls it low (the driver: EN set, A clear). While they read low
        // and no panel answered, the driver tried eight times, a quarter of
        // a second apart, at every start.
        uint32_t ddc=a&~15u;
        if (n==4 && ((!store && (a&15)==12) || (store && ((a&15)==4 || (a&15)==8))) &&
            (ddc==0x7e40 || ddc==0x7e50 || ddc==0x7e60)) {
            uint32_t level=0, enable=0;
            if (pt_radeon_mmio(g->card,ddc+4,(uint8_t *)&level,4,0) ||
                pt_radeon_mmio(g->card,ddc+8,(uint8_t *)&enable,4,0)) return false;
            uint32_t wires=0x101&~(enable&~level); // bit 0 SCL, bit 8 SDA
            bool panel=ddc==SNOW_PANEL_DDC && snow_panel_edid;
            if (store && panel) snow_ddc_drive(&snow_ddc,snow_panel_edid,wires&1,wires&0x100);
            if (!store) *v=panel && snow_ddc.low ? wires&~0x100u : wires;
        }
#endif
        if (xnu_gpu_read_probe && !store) xnu_gpu_read_probe(a,n==4 ? *v : 0);
#ifdef PT_XNU_PRIMARY
        if (store && n==4) {
            switch (a) {
            case 0x6104: case 0x6110: case 0x6120: case 0x6134: case 0x6138:
                snow_sync_crtc(g);
                break;
            case 0x6400:
                g->cur_mode=(uint32_t)*v;
                if (g->cur_mode&1) snow_cursor_sync(g);
                else { g->cur_dirty=true; snow_cursor_publish_pos(g); }
                break;
            case 0x6408:
                g->cur_addr=(uint32_t)*v;
                g->cur_dirty=true;
                break;
            case 0x6410:
                g->cur_size=(uint32_t)*v;
                g->cur_dirty=true;
                break;
            case 0x6414:
                g->cur_pos=(uint32_t)*v;
                snow_cursor_publish_pos(g);
                break;
            case 0x6418:
                g->cur_hot=(uint32_t)*v;
                snow_cursor_publish_pos(g);
                break;
            }
        }
        if (!store && g->blank) {
            if (a==0x7edc) *v|=16;
            if (a==0x6534 || a==0x44) *v|=1;
            if (a==0x7edc && !g->blank_seen) { g->blank_seen=true; snow_gpu_irq_sync(g); SNOW_GPU_TRACE(g,'R',0); }
        }
#endif
        if (kick) {
            g->kicks++;
            if (!g->async_cp && !pt_optics_drain_at(g->card,g->guest_ns)) { g->errors++; return false; }
        }
        return true;
    }
    if (fb && fb<0xf8000000 && pa-fb<2*g->vram_bytes) {
        g->pixels++;
        if (pt_radeon_vram(g->card,pa-fb,(uint8_t *)v,n,store)) return false;
#ifdef PT_XNU_PRIMARY
        if (store) snow_cursor_note_vram(g,pa-fb,n);
#endif
        return true;
    }
    return false;
}

#ifdef PT_XNU_PRIMARY
// AVIVO 32-bit BGRA cursor (mode 2 premultiplied, mode 3 unpremultiplied),
// 64 pixels per row, with the hot spot in display coordinates. Composite into
// the host copy only, never into guest VRAM.
static inline void snow_cursor(SnowGPU *g,uint8_t *frame,uint32_t base)
{
    uint32_t mode=0;
    bool ok=!pt_radeon_mmio(g->card,0x6400,(uint8_t *)&mode,4,0);
    unsigned fmt=(mode>>8)&3;
    bool enabled=ok && (mode&1) && (fmt==2 || fmt==3);
    bool premult=fmt==2;
    uint32_t addr=0,size=0,pos=0,hot=0;
    uint8_t pixels[64*64*4];
    unsigned width=0,height=0;
    bool valid=enabled && !pt_radeon_mmio(g->card,0x6408,(uint8_t *)&addr,4,0) &&
        !pt_radeon_mmio(g->card,0x6410,(uint8_t *)&size,4,0) &&
        !pt_radeon_mmio(g->card,0x6414,(uint8_t *)&pos,4,0) &&
        !pt_radeon_mmio(g->card,0x6418,(uint8_t *)&hot,4,0);
    if (valid) {
        width=(size>>16)+1;
        height=(size&65535)+1;
        valid=width<=64 && height<=64 && addr>=base && addr-base<=g->vram_bytes-16384 &&
            !pt_radeon_vram(g->card,addr-base,pixels,256*height,0);
    }
    // A hidden cursor is a disabled plane or an image with no opaque pixel.
    // The viewer captures the mouse while a game keeps the cursor hidden.
    bool shown=false;
    for (unsigned i=3;valid && !shown && i<256*height;i+=4) shown=pixels[i]!=0;
    int left=(int)((pos>>16)&8191)-(int)((hot>>16)&63);
    int top=(int)(pos&8191)-(int)(hot&63);
    // Parked beyond the visible mode also hides it.
    if (left>=(int)g->scan_width || top>=(int)g->scan_height) shown=false;
#ifdef PT_XNU_PROFILE
    if (shown!=g->cursor_shown || mode!=g->cursor_mode || addr!=g->cursor_addr || size!=g->cursor_size)
        printf("Guest cursor %s mode=%#x addr=%#x size=%#x pos=%#x hot=%#x scan=%ux%u at guest_ms=%llu\n",shown ? "shown" : "hidden",
               mode,addr,size,pos,hot,g->scan_width,g->scan_height,(unsigned long long)(g->guest_ns/1000000u));
    g->cursor_mode=mode; g->cursor_addr=addr; g->cursor_size=size;
#endif
    g->cursor_shown=shown;
    if (!shown) return;
    for (unsigned y=0;y<height;y++) for (unsigned x=0;x<width;x++) {
        unsigned px=left+x,py=top+y;
        if (px>=g->scan_width || py>=g->scan_height) continue;
        const uint8_t *src=pixels+4*(64*y+x);
        unsigned a=src[3];
        if (!a && !premult) continue;
        uint8_t *dst=frame+4*(g->scan_width*py+px);
        for (unsigned c=0;c<3;c++) {
            unsigned blended=premult ? src[c]+(dst[c]*(255-a)+127)/255
                                     : (src[c]*a+dst[c]*(255-a)+127)/255;
            dst[c]=blended>255 ? 255 : blended;
        }
    }
}

// Older prebuilt Optics archives only have the blocking scan path.
extern int optics_frontend_scan_ready(PtRadeon *, int) __attribute__((weak_import));
static inline bool snow_refresh_ready(SnowGPU *g)
{
    // Keep the last complete frame during shader compilation. After three
    // missed refreshes allow a normal drain on a continuously active ring.
    if (g->async_cp && optics_frontend_scan_ready &&
        !optics_frontend_scan_ready(g->card,g->scan_retries>=3)) {
        g->deferred_scans++;
        // Shader waits do not count toward the active-ring fallback.
        // Otherwise the next queued draw could immediately block on a
        // second cold shader while the platform lock is still held.
        if (!optics_frontend_scan_ready(g->card,1)) g->scan_retries=0;
        else if (g->scan_retries<3) g->scan_retries++;
        return false;
    }
    g->scan_retries=0;
    return true;
}

static inline bool snow_scan(SnowGPU *g,uint8_t *frame)
{
    if (!snow_sync_crtc(g)) return false;
    if (g->async_cp) pt_optics_drain_at(g->card,g->guest_ns);
    if (!pt_optics_scan(g->card,frame,g->scan_width,g->scan_height)) return false;
    snow_cursor(g,frame,g->mc[4]<<16);
    return true;
}
#endif
