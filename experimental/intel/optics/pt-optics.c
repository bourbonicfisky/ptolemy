// SPDX-License-Identifier: GPL-2.0-or-later
// QEMU 10.0.2, trusted x86 test image only. No option ROM or VGA legacy decode.
#include "qemu/osdep.h"
#include "qemu/pt-snow-timing.h"
#include "qemu/module.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pcie.h"
#include "hw/qdev-properties.h"
#include "migration/vmstate.h"
#include "ui/console.h"
#include "ui/input.h"
#include "qemu/main-loop.h"
#include "pci-core.h"
#include "hw/boards.h"
#include "exec/address-spaces.h"
#include <sys/mman.h>

#include "rv-modes.h"
#define PT_FRAME_BYTES(m) (4096 + (m)->width * (m)->height * 4)
#define PT_CURSOR_BYTES (64 * 64 * 4)


#define TYPE_PT_OPTICS "pt-optics-base"
OBJECT_DECLARE_SIMPLE_TYPE(PtOptics, PT_OPTICS)

enum { RV_PAGES = 131072, RV_PAGE = 4096, RV_READ = 8, RV_WRITE = 4, RV_CHECK_RW = 0x20 };
struct PtOptics {
    PCIDevice parent_obj;
    PtRadeon *card;
    QEMUBH *submit;
    bool pending;
    uint32_t wptr;
    uint64_t posted, inline_flush, submit_ns;
    MemoryRegion regs, vram;
    QemuConsole *console;
    int32_t frame_fd, pointer_fd, notify_fd;
    int64_t interactive_until;
    unsigned held_buttons;
    uint32_t *frame;
    size_t frame_bytes;
    void *scan;
    uint64_t exports, fallbacks;
    unsigned retries;
    const PtPanelMode *panel;
    QEMUTimer *frame_timer;
    MemoryRegion *guest_ram;
    uint8_t *pixels;
    uint8_t *dma;
    uint32_t *cached;
    uint32_t touched[256];
    unsigned touched_count;
    uint32_t pcie[256], mc[256], pcie_index, mc_index;
    bool fault, metal, trace_x1600;
    unsigned traces, ring_reports, width, height;
    uint64_t reported_draws;
    uint8_t reads[16384];
    QEMUTimer *blank_timer;
    bool core_irq, blank, blank_mask, enabled;
};

/* Each submission needs a fresh snapshot even when the PTE is
 * unchanged. Most submissions use only a few of the 131072 pages.
 * On overflow use the full clear, including pages beyond the list. */
static void pt_invalidate_pages(PtOptics *s)
{
    if (s->touched_count > ARRAY_SIZE(s->touched)) {
        memset(s->cached, 0, RV_PAGES * sizeof(*s->cached));
    } else {
        for (unsigned i = 0; i < s->touched_count; ++i)
            s->cached[s->touched[i]] = 0;
    }
    s->touched_count = 0;
}

static void pt_irq(void *opaque, int level)
{
    PtOptics *s = opaque;
    s->core_irq = level;
    pci_set_irq(&s->parent_obj, level || (s->blank && s->blank_mask));
}

/* RV530 stores 4 KiB PTEs in VRAM. Snapshot only pages actually touched
 * by this synchronous submission. Never treat a PCI address as a host pointer.
 * Resolve Q35 low and remapped high RAM. Reject holes, ROM and peer MMIO. */
static int pt_page(void *opaque, const uint8_t *vram, size_t bytes, uint64_t gpu,
                   int write, uint64_t *offset)
{
    PtOptics *s = opaque;
    uint32_t *r = s->pcie;
    uint64_t start = ((uint64_t)r[0x15] << 32) | r[0x14];
    uint64_t end = ((uint64_t)r[0x17] << 32) | r[0x16];
    if (!(r[0x10] & 1) || gpu < start || gpu >= end) {
        return 0;
    }
    uint64_t page = (gpu - start) >> 12;
    uint32_t base = s->mc[4] << 16;
    uint64_t at = (uint64_t)r[0x13] - base + page * 4;
    PCIDevice *pci = &s->parent_obj;
    if (bytes < 4 || page >= RV_PAGES || (start & 4095) || (end & 4095) || r[0x13] < base ||
        at > bytes - 4 || !(pci_get_word(pci->config + PCI_COMMAND) & PCI_COMMAND_MASTER)) {
        return -1;
    }
    uint32_t entry = ldl_le_p(vram + at);
    uint64_t pa = (uint64_t)(entry & ~15u) << 8;
    /* Snow Leopard clears TX_GART_CNTL.CHK_RW_VALID_EN (0x47).
     * In this mode a mapped page need not carry access bits. Never
     * accept an empty slot, a flagless null page or out-of-range DMA. */
    hwaddr length = RV_PAGE, translated;
    MemoryRegion *target = address_space_translate(&address_space_memory, pa,
        &translated, &length, write, MEMTXATTRS_UNSPECIFIED);
    if ((!pa && !(entry & (RV_READ | RV_WRITE))) ||
        !s->guest_ram || target != s->guest_ram || length < RV_PAGE ||
        (pa >= 0xa0000 && pa < 0x100000)) {
        if (s->trace_x1600)
            fprintf(stderr, "pt-x1600 invalid mapping gpu=%08" PRIx64 " flags=%x empty=%d write=%d\n",
                    gpu, entry & 15, !entry, write);
        return -1;
    }
    if (!(r[0x10] & RV_CHECK_RW)) {
        entry |= RV_READ | RV_WRITE;
    }
    if (!(entry & (write ? RV_WRITE : RV_READ))) {
        return -1;
    }
    *offset = PT_DMA_BYTES + page * RV_PAGE;
    if (s->cached[page] != entry) {
        if (!(entry & RV_READ)) {
            memset(s->dma + *offset, 0, RV_PAGE);
        } else if (pci_dma_read(pci, pa, s->dma + *offset, RV_PAGE) != MEMTX_OK) {
            return -1;
        }
        if (!s->cached[page] && s->touched_count <= ARRAY_SIZE(s->touched)) {
            if (s->touched_count < ARRAY_SIZE(s->touched))
                s->touched[s->touched_count] = page;
            s->touched_count++;
        }
        s->cached[page] = entry;
    }
    return 1;
}

static void pt_written(void *opaque, uint64_t at, size_t n)
{
    PtOptics *s = opaque;
    uint64_t pa = at;
    if (at >= PT_DMA_BYTES) {
        uint64_t page = (at - PT_DMA_BYTES) >> 12;
        if (!s->cached || page >= RV_PAGES || n > RV_PAGE - (at & 4095) ||
            !(s->cached[page] & RV_WRITE)) {
            s->fault = true;
            return;
        }
        pa = ((uint64_t)(s->cached[page] & ~15u) << 8) | (at & 4095);
    } else if (n > PT_DMA_BYTES - at) {
        s->fault = true;
        return;
    }
    if (pci_dma_write(&s->parent_obj, pa, s->dma + at, n) != MEMTX_OK) {
        s->fault = true;
    }
}

static uint32_t *indexed(PtOptics *s, hwaddr addr)
{
    if (!s->trace_x1600) {
        return NULL;
    }
    switch (addr & ~3ULL) {
    case 0x30: return &s->pcie_index;
    case 0x34: return &s->pcie[s->pcie_index & 255];
    case 0x70: return &s->mc_index;
    case 0x74: return &s->mc[s->mc_index & 255];
    default: return NULL;
    }
}

/* Diagnostic personality only. Cap logging even on a polling driver. */
static void trace_access(PtOptics *s, char op, hwaddr addr, unsigned size, uint32_t value)
{
    if (!s->trace_x1600 || (op == 'R' && s->reads[addr >> 2] >= 32)) {
        return;
    }
    if (op == 'R') {
        s->reads[addr >> 2]++;
    }
    if (s->traces < 8192) {
        fprintf(stderr, "pt-x1600 %u %c %04x %u %08x\n",
                s->traces++, op, (unsigned)addr, size, value);
    }
}

static bool frame_matches(const PtPanelMode *m, size_t bytes)
{
    return m && (bytes == PT_FRAME_BYTES(m) || bytes == PT_FRAME_BYTES(m) + PT_CURSOR_BYTES);
}

static bool valid_frame_size(size_t bytes)
{
    for (unsigned i = 0; i < ARRAY_SIZE(pt_panels); i++) {
        if (frame_matches(&pt_panels[i], bytes)) {
            return true;
        }
    }
    return false;
}

/* Use the same raster as the EFI panel. Guest virtual time freezes on QMP stop. */
static void rv_schedule(PtOptics *s)
{
    timer_del(s->blank_timer);
    if (s->enabled && s->blank_mask) {
        uint64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        const PtPanelMode *m = s->panel;
        unsigned period = m->htotal * m->vtotal;
        unsigned blank = m->htotal * (m->vtotal - m->vfront);
        unsigned phase = muldiv64(now, m->khz, 1000000) % period;
        unsigned delta = phase < blank ? blank - phase : period - phase + blank;
        timer_mod(s->blank_timer, now + (delta * 1000000ULL + m->khz - 1) / m->khz);
    }
}

static void rv_blank(void *opaque)
{
    PtOptics *s = opaque;
    s->blank = true;
    pt_irq(s, s->core_irq);
    rv_schedule(s);
}

static bool rv_raster(const PtPanelMode *m, hwaddr addr, unsigned size, uint32_t *value)
{
    uint64_t ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t clocks = muldiv64(ns, m->khz, 1000000);
    unsigned line = (clocks / m->htotal) % m->vtotal;
    uint32_t position = (clocks % m->htotal) << 16 | line;
    uint32_t data;
    switch (addr & ~3ULL) {
    case 0x609c: data = line >= m->vtotal - m->vfront || line < m->vtotal - m->vfront - m->height; break;
    case 0x60a0:
    case 0x60ac: data = position; break;
    case 0x60a4: data = clocks / (m->htotal * m->vtotal); break;
    default: return false;
    }
    *value = extract32(data, (addr & 3) * 8, size * 8);
    return true;
}

static uint32_t rv_reg(PtOptics *s, uint32_t reg);

/* One posted write at a time. The main loop runs this bottom half
 * under the same BQL as PCI MMIO. In particular, DMA, IRQ delivery and
 * GART page snapshots never escape onto an unregistered thread.
 * A following device access may overtake the wakeup, never the work. */
static void pt_submit(void *opaque)
{
    PtOptics *s = opaque;
    if (!s->pending) {
        return;
    }
    s->pending = false;
    int64_t start = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    if (pt_radeon_mmio(s->card, 0x714, (uint8_t *)&s->wptr, 4, 1) ||
        !pt_optics_drain(s->card)) {
        s->fault = true;
    }
    s->submit_ns += qemu_clock_get_ns(QEMU_CLOCK_REALTIME) - start;
    if (s->ring_reports < 4096 || s->fault) {
        pt_optics_report(s->card, &s->reported_draws, ++s->ring_reports % 32 == 0 || s->fault);
    }
    if (!(s->posted % 4096) || s->fault) {
        fprintf(stderr, "pt-posted total=%" PRIu64 " inline=%" PRIu64 " work_ns=%" PRIu64 " fault=%d\n",
                s->posted, s->inline_flush, s->submit_ns, s->fault);
    }
}

static void pt_sync(PtOptics *s)
{
    if (s->pending) {
        s->inline_flush++;
        pt_submit(s);
    }
}

static void pt_config_write(PCIDevice *pci, uint32_t addr, uint32_t value, int len)
{
    pt_sync(PT_OPTICS(pci));
    pci_default_write_config(pci, addr, value, len);
}

static uint64_t reg_read(void *opaque, hwaddr addr, unsigned size)
{
    PtOptics *s = opaque;
    pt_sync(s);
    uint32_t data = 0;
    pt_optics_config(s->card, s->parent_obj.config);
    uint32_t *reg = indexed(s, addr);
    if (s->trace_x1600 && (addr & ~3ULL) == 0x7af4) {
        /* The virtual LVDS panel needs no physical power sequencing delay.
         * Report completion for both transitions and reflect the target,
         * digital power, sync and backlight when the sequencer is on. */
        uint32_t control = rv_reg(s, 0x7af0);
        data = (control & 0x11) == 0x11 ? 0x1f : 0x10;
        data = extract32(data, (addr & 3) * 8, size * 8);
        trace_access(s, 'R', addr, size, data);
        return data;
    }
    if (s->enabled && rv_raster(s->panel, addr, size, &data)) {
        trace_access(s, 'R', addr, size, data);
        return data;
    }
    if (reg) {
        data = extract32(*reg, (addr & 3) * 8, size * 8);
    } else if (s->fault || pt_radeon_mmio(s->card, addr, (uint8_t *)&data, size, 0)) {
        return UINT32_MAX;
    }
    if (s->trace_x1600 && s->blank) {
        if (addr == 0x7edc) {
            data |= 1 << 4;
        } else if (addr == 0x6534 || addr == 0x44) {
            data |= 1;
        }
    }
    trace_access(s, 'R', addr, size, data);
    return data;
}

static void rv_mode(PtOptics *s)
{
    uint32_t base = pci_get_long(s->parent_obj.config + PCI_BASE_ADDRESS_0) & ~15u;
    uint32_t at = 0, pitch = 0, format = 0;
    pt_radeon_mmio(s->card, 0x6110, (uint8_t *)&at, 4, 0);
    pt_radeon_mmio(s->card, 0x6120, (uint8_t *)&pitch, 4, 0);
    pt_radeon_mmio(s->card, 0x6104, (uint8_t *)&format, 4, 0);
    const PtPanelMode *m = pt_panel(pitch);
    if (!m || format != 2 || (s->frame && !frame_matches(m, s->frame_bytes))) {
        return;
    }
    if (!base || at < base || at - base > 64 * MiB - m->width * m->height * 4) {
        return;
    }
    s->panel = m;
    s->width = m->width;
    s->height = m->height;
    s->mc[4] = ((base + 64 * MiB - 1) & 0xffff0000) | (base >> 16);
    uint32_t regs[][2] = {
        {0x148, s->mc[4]}, {0x200, (m->width / 8 - 1) << 16}, {0x208, (m->height - 1) << 16},
        {0x22c, m->width / 8}, {0x224, at - base},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(regs); ++i) {
        pt_radeon_mmio(s->card, regs[i][0], (uint8_t *)&regs[i][1], 4, 1);
    }
    qemu_console_resize(s->console, s->width, s->height);
}

static void reg_write(void *opaque, hwaddr addr, uint64_t data, unsigned size)
{
    PtOptics *s = opaque;
    pt_sync(s);
    PCIDevice *pci = &s->parent_obj;
    trace_access(s, 'W', addr, size, data);
    if (s->fault) {
        return;
    }
    if (s->trace_x1600 && addr == 0x6534) {
        if (data & 16) {
            s->blank = false;
            pt_irq(s, s->core_irq);
        }
        return;
    }
    if (s->trace_x1600 && addr == 0x6540) {
        s->blank_mask = data & 1;
        pt_irq(s, s->core_irq);
        rv_schedule(s);
    }
    uint32_t *reg = indexed(s, addr);
    if (reg) {
        *reg = deposit32(*reg, (addr & 3) * 8, size * 8, data);
        if (reg == &s->pcie[0x10] && (*reg & 0x100)) {
            pt_invalidate_pages(s);
        }
        if (reg == &s->mc[4] || reg == &s->mc[5]) {
            pt_radeon_mmio(s->card, reg == &s->mc[4] ? 0x148 : 0x14c, (uint8_t *)reg, 4, 1);
        }
        return;
    }
    // The R300 probe snapshots low memory. RV530 fetches mapped pages
    // on demand and invalidates its copy on each ring submission.
    if ((addr & ~3ULL) == 0x714) {
        if (!(pci_get_word(pci->config + PCI_COMMAND) & PCI_COMMAND_MASTER)) {
            return;
        }
        if (s->cached) {
            pt_invalidate_pages(s);
        }
        if (!s->cached && pci_dma_read(pci, 0, s->dma, PT_DMA_BYTES) != MEMTX_OK) {
            s->fault = true;
            return;
        }
    }
    if (s->submit && addr == 0x714 && size == 4) {
        s->wptr = data;
        s->pending = true;
        s->posted++;
        qemu_bh_schedule(s->submit);
        return;
    }
    if (pt_radeon_mmio(s->card, addr, (uint8_t *)&data, size, 1) ||
        ((addr & ~3ULL) == 0x714 && !pt_optics_drain(s->card))) {
        s->fault = true;
    } else if (s->trace_x1600 && addr == 0x6080) {
        if ((data & 1) && !s->panel) {
            rv_mode(s);
        }
        s->enabled = (data & 1) && s->panel != NULL;
        rv_schedule(s);
    }
    /* Mode programming can exhaust the register trace before the
     * first GL context starts. Bound ring diagnostics independently. */
    if (s->trace_x1600 && addr == 0x714 && (s->ring_reports < 4096 || s->fault)) {
        s->ring_reports++;
        pt_optics_report(s->card, &s->reported_draws, s->ring_reports % 32 == 0 || s->fault);
    }
}

static uint64_t vram_read(void *opaque, hwaddr addr, unsigned size)
{
    PtOptics *s = opaque;
    pt_sync(s);
    uint64_t data = 0;
    return pt_radeon_vram(s->card, addr, (uint8_t *)&data, size, 0) ? UINT64_MAX : data;
}

static void vram_write(void *opaque, hwaddr addr, uint64_t data, unsigned size)
{
    PtOptics *s = opaque;
    pt_sync(s);
    pt_radeon_vram(s->card, addr, (uint8_t *)&data, size, 1);
}

static const MemoryRegionOps pt_regs = {
    .read = reg_read, .write = reg_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};
static const MemoryRegionOps pt_vram = {
    .read = vram_read, .write = vram_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
};

static uint32_t rv_reg(PtOptics *s, uint32_t reg)
{
    uint32_t value = 0;
    pt_radeon_mmio(s->card, reg, (uint8_t *)&value, 4, 0);
    return value;
}

/* ATI relocates the firmware surface after rebasing MC_FB_LOCATION. Optics
 * stores its matching tiled CPU and GPU views in linear order. */
static bool rv_flip(PtOptics *s)
{
    uint32_t address = rv_reg(s, 0x6110), base = s->mc[4] << 16;
    uint32_t format = rv_reg(s, 0x6104);
    /* The EFI panel supplies timing and the shared buffer capacity. Games
     * can switch just the active surface. Snow uses 832 pixels per row
     * for 800 visible pixels, and may flip between linear/tiled XRGB. */
    uint32_t w = rv_reg(s, 0x6134), h = rv_reg(s, 0x6138);
    uint32_t pitch = rv_reg(s, 0x6120);
    if (!w && !h) {
        w = s->panel->width;
        h = s->panel->height;
    }
    if (!w || !h || w > s->panel->width || h > s->panel->height ||
        (w & 7) || (pitch & 7) || pitch < w || pitch > ROUND_UP(w, 64) ||
        address < base || address - base > 64 * MiB - pitch * h * 4 ||
        (format != 2 && format != 0x00100002 && format != 0x00300002)) {
        return false;
    }
    if (s->width != w || s->height != h || rv_reg(s, 0x22c) != pitch / 8) {
        uint32_t regs[][2] = {
            {0x200, (w / 8 - 1) << 16}, {0x208, (h - 1) << 16}, {0x22c, pitch / 8},
        };
        for (unsigned i = 0; i < ARRAY_SIZE(regs); ++i) {
            pt_radeon_mmio(s->card, regs[i][0], (uint8_t *)&regs[i][1], 4, 1);
        }
        s->width = w;
        s->height = h;
        qemu_console_resize(s->console, w, h);
    }
    uint32_t offset = address - base;
    if (rv_reg(s, 0x224) != offset) {
        pt_radeon_mmio(s->card, 0x224, (uint8_t *)&offset, 4, 1);
    }
    return true;
}

/* Snow uses a 64-pixel-stride premultiplied BGRA hardware cursor.
 * Keep the plane separate on the interactive path. Diagnostic screenshots
 * and older displays still get a composite at the guest position. */
static void rv_cursor(PtOptics *s, uint8_t *desktop)
{
    uint32_t mode = rv_reg(s, 0x6400);
    if ((mode & 0x301) != 0x301) {
        return;
    }
    uint32_t size = rv_reg(s, 0x6410), pos = rv_reg(s, 0x6414);
    uint32_t hot = rv_reg(s, 0x6418), address = rv_reg(s, 0x6408);
    unsigned w = (size >> 16) + 1, h = (size & 65535) + 1;
    uint32_t base = s->mc[4] << 16;
    int left = ((pos >> 16) & 8191) - ((hot >> 16) & 63);
    int top = (pos & 8191) - (hot & 63);
    if (w > 64 || h > 64 || address < base || address - base > 64 * MiB - PT_CURSOR_BYTES ||
        left >= (int)s->width || top >= (int)s->height || left + (int)w <= 0 || top + (int)h <= 0) {
        return;
    }
    /* One VRAM ownership check instead of taking the device lock per pixel. */
    uint8_t scratch[PT_CURSOR_BYTES];
    uint8_t *pixels = desktop ? scratch : (uint8_t *)s->frame + PT_FRAME_BYTES(s->panel);
    if (pt_radeon_vram(s->card, address - base, pixels, 64 * h * 4, 0)) {
        return;
    }
    if (!desktop) {
        s->frame[1] = (w << 16) | h;
        s->frame[2] = left;
        s->frame[3] = top;
        return;
    }
    for (unsigned y = 0; y < h; y++) {
        unsigned py = top + y;
        if (py >= s->height) {
            continue;
        }
        for (unsigned x = 0; x < w; x++) {
            unsigned px = left + x;
            if (px >= s->width) {
                continue;
            }
            const uint8_t *cursor = pixels + (64 * y + x) * 4;
            uint8_t *pixel = desktop + (py * s->width + px) * 4;
            for (unsigned c = 0; c < 3; c++) {
                unsigned v = cursor[c] + (pixel[c] * (255 - cursor[3]) + 127) / 255;
                pixel[c] = MIN(v, 255u);
            }
        }
    }
}

static void pt_display(void *opaque)
{
    PtOptics *s = opaque;
    pt_sync(s);
    if (s->enabled && !rv_flip(s)) {
        return;
    }
    DisplaySurface *surface = qemu_console_surface(s->console);
    if (surface_width(surface) != s->width || surface_height(surface) != s->height ||
        surface_bits_per_pixel(surface) != 32 || !pt_optics_scan(s->card, s->pixels, s->width, s->height)) {
        return;
    }
    if (s->enabled) {
        rv_cursor(s, s->pixels);
    }
    for (unsigned y = 0; y < s->height; y++) {
        memcpy((uint8_t *)surface_data(surface) + y * surface_stride(surface),
               s->pixels + y * s->width * 4, s->width * 4);
    }
    dpy_gfx_update_full(s->console);
}

/* Private host pipe, one atomic eight-byte write per pointer sample.
 * The USB tablet consumes absolute coordinates in the same range as QMP.
 * Only discard superseded motion, never a button or wheel transition. */
static void pt_pointer(void *opaque)
{
    PtOptics *s = opaque;
    uint16_t samples[64][4];
    ssize_t n = read(s->pointer_fd, samples, sizeof(samples));
    if (n <= 0) {
        if (!n || (errno != EAGAIN && errno != EINTR)) {
            qemu_set_fd_handler(s->pointer_fd, NULL, NULL, NULL);
        }
        return;
    }
    if (!qemu_input_is_absolute(NULL)) {
        return;
    }
    for (int i = 0; i < n / 8; i++) {
        unsigned x = samples[i][0], y = samples[i][1], op = samples[i][2];
        /* Captured movement is signed and additive. Never discard it as a
         * superseded tablet position. Buttons still go to the tablet. */
        if (op == 7 && !samples[i][3]) {
            qemu_input_queue_rel(NULL, INPUT_AXIS_X, (int16_t)x);
            qemu_input_queue_rel(NULL, INPUT_AXIS_Y, (int16_t)y);
            qemu_input_event_sync();
            continue;
        }
        if (x > 32767 || y > 32767 || op > 6 || samples[i][3] ||
            (!op && i + 1 < n / 8 && !samples[i + 1][2])) {
            continue;
        }
        if (op >= 1 && op <= 4) {
            unsigned bit = op <= 2 ? 1 : 2;
            if (op & 1) {
                s->held_buttons |= bit;
            } else {
                s->held_buttons &= ~bit;
            }
        }
        /* Keep dragging responsive even when the pointer travels for
         * longer than the initial press. Hover alone leaves CPUs idle. */
        if ((op || s->held_buttons) && s->notify_fd >= 0 && s->frame_timer) {
            pt_snow_responsive_for(PT_SNOW_INPUT_US);
        }
        /* A short burst after a transition cuts the wait for Finder's
         * next redraw without doubling idle or hover scanout cost. */
        if (op && s->notify_fd >= 0 && s->frame_timer) {
            int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
            s->interactive_until = now + 100;
            timer_mod_anticipate(s->frame_timer, now + 8);
        }
        qemu_input_queue_abs(NULL, INPUT_AXIS_X, x, 0, 32767);
        qemu_input_queue_abs(NULL, INPUT_AXIS_Y, y, 0, 32767);
        if (op >= 5) {
            InputButton b = op == 5 ? INPUT_BUTTON_WHEEL_UP : INPUT_BUTTON_WHEEL_DOWN;
            qemu_input_queue_btn(NULL, b, true);
            qemu_input_event_sync();
            qemu_input_queue_btn(NULL, b, false);
        } else if (op) {
            qemu_input_queue_btn(NULL, op <= 2 ? INPUT_BUTTON_LEFT : INPUT_BUTTON_RIGHT, op & 1);
        }
        qemu_input_event_sync();
    }
}

/* One bounded XRGB frame. Only the producer writes while state is 0.
 * The display copies the image before releasing it, including during resize. */
static void pt_present(void *opaque)
{
    PtOptics *s = opaque;
    pt_sync(s);
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
    timer_mod(s->frame_timer, now + (now < s->interactive_until ? 8 : 16));
    if (qatomic_load_acquire(s->frame) || !frame_matches(s->panel, s->frame_bytes) ||
        (s->enabled && !rv_flip(s))) {
        return;
    }
    int exported = 0;
    if (s->scan && s->enabled) {
        exported = optics_frontend_export(s->card, s->width, s->height, s->scan, pt_scan_write);
        if (exported < 0 && s->retries++ < 4) {
            timer_mod(s->frame_timer, now + 1);
            return;
        }
        s->retries = 0;
        if (exported == 1) {
            if (!(s->exports++ % 256))
                fprintf(stderr, "pt-scan GPU=%" PRIu64 " CPU=%" PRIu64 " %ux%u\n",
                        s->exports, s->fallbacks, s->width, s->height);
        } else {
            s->fallbacks++;
        }
    }
    if (exported != 1 && !pt_optics_scan(s->card, (uint8_t *)s->frame + 4096, s->width, s->height)) {
        return;
    }
    /* Active rows are packed. The cursor plane remains at the end of
     * the fixed allocation, independent of the guest display mode. */
    s->frame[4] = s->width;
    s->frame[5] = s->height;
    s->frame[1] = 0;
    if (s->enabled) {
        rv_cursor(s, s->frame_bytes > PT_FRAME_BYTES(s->panel) ? NULL : (uint8_t *)s->frame + 4096);
    }
    qatomic_store_release(s->frame, 1);
    /* Never block the device on AppKit. A full pipe already has a wakeup
     * pending. The display also checks the slot on a slow watchdog. */
    if (s->notify_fd >= 0) {
        ssize_t sent;
        do {
            sent = write(s->notify_fd, "F", 1);
        } while (sent < 0 && errno == EINTR);
        if (sent < 0 && errno != EAGAIN) {
            close(s->notify_fd);
            s->notify_fd = -1;
        }
    }
}

static const GraphicHwOps pt_graphics = { .gfx_update = pt_display };

static void pt_reset(DeviceState *dev)
{
    PtOptics *s = PT_OPTICS(dev);
    pt_sync(s);
    s->core_irq = s->blank_mask = s->blank = s->enabled = false;
    s->held_buttons = 0;
    timer_del(s->blank_timer);
    s->traces = s->ring_reports = 0;
    s->reported_draws = 0;
    memset(s->reads, 0, sizeof(s->reads));
    s->panel = NULL;
    s->width = PT_WIDTH;
    s->height = PT_HEIGHT;
    qemu_console_resize(s->console, s->width, s->height);
    s->pcie_index = s->mc_index = 0;
    memset(s->mc, 0, sizeof(s->mc));
    memset(s->pcie, 0, sizeof(s->pcie));
    pt_invalidate_pages(s);
    memset(s->dma, 0, PT_DMA_BYTES);
    s->fault = pt_radeon_reset(s->card) != 0;
    if (s->trace_x1600 && !s->fault) {
        /* No PowerPC firmware here. ATI can populate VRAM page tables
         * before the first mode set, even on a secondary display. */
        uint32_t linear = 0;
        s->fault = pt_radeon_mmio(s->card, 0xb00, (uint8_t *)&linear, 4, 1) != 0;
    }
    pci_set_irq(&s->parent_obj, 0);
}

static void pt_realize(PCIDevice *pci, Error **errp)
{
    PtOptics *s = PT_OPTICS(pci);
    if (s->metal && !pt_optics_has_metal()) {
        error_setg(errp, "Optics requires a visible Metal device");
        return;
    }
    s->guest_ram = MACHINE(qdev_get_machine())->ram;
    s->trace_x1600 = pci_is_express(pci);
    if (s->trace_x1600 && pcie_endpoint_cap_v1_init(pci, 0x80) < 0) {
        error_setg(errp, "Cannot initialize X1600 PCIe capability");
        return;
    }
    size_t bytes = PT_DMA_BYTES;
    if (s->trace_x1600) {
        bytes += RV_PAGES * RV_PAGE;
        s->cached = g_new0(uint32_t, RV_PAGES);
    }
    s->dma = g_malloc0(bytes);
    s->card = pt_optics_new(s->metal, s->dma, bytes, s->cached ? pt_page : NULL,
                            s, pt_irq, pt_written);
    if (!s->card) {
        g_free(s->cached);
        g_free(s->dma);
        if (s->trace_x1600) {
            pcie_cap_v1_exit(pci);
        }
        error_setg(errp, "Optics initialization failed");
        return;
    }
    if (s->trace_x1600) {
        fprintf(stderr, "pt-x1600 diagnostic PCI personality enabled\n");
    }
    if (s->frame_fd >= 0) {
        struct stat st;
        if (fstat(s->frame_fd, &st) || !S_ISREG(st.st_mode) ||
            !valid_frame_size(st.st_size) ||
            (s->frame = mmap(NULL, st.st_size, PROT_READ | PROT_WRITE,
                             MAP_SHARED, s->frame_fd, 0)) == MAP_FAILED) {
            error_setg(errp, "Cannot map Snow Leopard display buffer");
            pt_radeon_close(s->card);
            g_free(s->cached);
            g_free(s->dma);
            if (s->trace_x1600) {
                pcie_cap_v1_exit(pci);
            }
            return;
        }
        s->frame_bytes = st.st_size;
        if (s->trace_x1600 && s->metal && !g_strcmp0(g_getenv("PT_SNOW_GPU_SCAN"), "1")) {
            s->scan = pt_scan_open(s->frame, s->frame_bytes - PT_CURSOR_BYTES);
            fprintf(stderr, "pt-scan shared Metal export %s\n", s->scan ? "available" : "unavailable");
        }
        s->frame_timer = timer_new_ms(QEMU_CLOCK_REALTIME, pt_present, s);
        timer_mod(s->frame_timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + 16);
    }
    if (s->trace_x1600 && s->metal && !g_strcmp0(g_getenv("PT_SNOW_POSTED"), "1")) {
        s->submit = qemu_bh_new(pt_submit, s);
    }
    s->blank_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, rv_blank, s);
    pci_config_set_interrupt_pin(pci->config, 1);
    memory_region_init_io(&s->vram, OBJECT(s), &pt_vram, s, "pt-optics.vram", 128 * MiB);
    memory_region_init_io(&s->regs, OBJECT(s), &pt_regs, s, "pt-optics.mmio", 64 * KiB);
    pci_register_bar(pci, 0, PCI_BASE_ADDRESS_MEM_PREFETCH, &s->vram);
    pci_register_bar(pci, 2, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->regs);
    size_t max_pixels = PT_WIDTH * PT_HEIGHT;
    for (unsigned i = 0; i < ARRAY_SIZE(pt_panels); i++) {
        max_pixels = MAX(max_pixels, pt_panels[i].width * pt_panels[i].height);
    }
    s->pixels = g_malloc0_n(max_pixels, 4);
    s->console = graphic_console_init(DEVICE(pci), 0, &pt_graphics, s);
    qemu_console_resize(s->console, PT_WIDTH, PT_HEIGHT);
    if (s->pointer_fd >= 0) {
        if (s->notify_fd >= 0 && s->frame_timer &&
            g_strcmp0(g_getenv("PT_SNOW_QUIET"), "1") == 0) {
            pt_snow_responsive_for(PT_SNOW_STARTUP_US);
        }
        qemu_set_fd_handler(s->pointer_fd, pt_pointer, NULL, s);
    }
}

static void pt_exit(PCIDevice *pci)
{
    PtOptics *s = PT_OPTICS(pci);
    if (s->submit) {
        pt_sync(s);
        qemu_bh_delete(s->submit);
        s->submit = NULL;
    }
    if (s->trace_x1600) {
        pcie_cap_v1_exit(pci);
    }
    if (s->pointer_fd >= 0) {
        qemu_set_fd_handler(s->pointer_fd, NULL, NULL, NULL);
        close(s->pointer_fd);
    }
    if (s->notify_fd >= 0) {
        close(s->notify_fd);
    }
    if (s->frame_timer) {
        timer_free(s->frame_timer);
        pt_scan_close(s->scan);
        munmap(s->frame, s->frame_bytes);
    }
    timer_free(s->blank_timer);
    graphic_console_close(s->console);
    g_free(s->pixels);
    pt_radeon_close(s->card);
    g_free(s->cached);
    g_free(s->dma);
}

static const VMStateDescription pt_vmstate = {
    .name = TYPE_PT_OPTICS, .unmigratable = 1,
};

static const Property pt_properties[] = {
    DEFINE_PROP_INT32("notify-fd", PtOptics, notify_fd, -1),
    DEFINE_PROP_INT32("pointer-fd", PtOptics, pointer_fd, -1),
    DEFINE_PROP_INT32("frame-fd", PtOptics, frame_fd, -1),
    DEFINE_PROP_BOOL("metal", PtOptics, metal, false),
};

static void pt_class_init(ObjectClass *klass, void *data)
{
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(klass);
    DeviceClass *dc = DEVICE_CLASS(klass);
    pc->realize = pt_realize;
    pc->exit = pt_exit;
    pc->vendor_id = 0x1002;
    pc->device_id = 0x4e44;
    pc->class_id = PCI_CLASS_DISPLAY_OTHER;
    dc->vmsd = &pt_vmstate;
    device_class_set_props(dc, pt_properties);
    dc->hotpluggable = false;
    device_class_set_legacy_reset(dc, pt_reset);
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
}

static void x1600_class_init(ObjectClass *klass, void *data)
{
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(klass);
    pc->device_id = 0x71c5;
    pc->config_write = pt_config_write;
}

static const TypeInfo pt_types[] = {
    {
        .name = TYPE_PT_OPTICS, .parent = TYPE_PCI_DEVICE, .abstract = true,
        .instance_size = sizeof(PtOptics), .class_init = pt_class_init,
    }, {
        .name = "pt-optics", .parent = TYPE_PT_OPTICS,
        .interfaces = (InterfaceInfo[]) { { INTERFACE_CONVENTIONAL_PCI_DEVICE }, { } },
    }, {
        .name = "pt-optics-x1600-trace", .parent = TYPE_PT_OPTICS,
        .class_init = x1600_class_init,
        .interfaces = (InterfaceInfo[]) { { INTERFACE_PCIE_DEVICE }, { } },
    },
};
DEFINE_TYPES(pt_types)
