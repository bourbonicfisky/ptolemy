// SPDX-License-Identifier: GPL-2.0-or-later
// Keep the Optics and QEMU type namespaces in separate translation units.
#include "frontend.h"
#include "pci-core.h"
#include <stdio.h>
#include <inttypes.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

unsigned pt_optics_vram_mb(void)
{
    const char *v=getenv("PT_XNU_VRAM");
    return v && !strcmp(v,"64") ? 64 : v && !strcmp(v,"128") ? 128 : 256;
}
#include <unistd.h>

int optics_draw_reference(void *, PtRadeon *, const OpticsDraw *, const char **);

int pt_optics_has_metal(void)
{
    return optics_macos_has_metal();
}

int pt_optics_drain(PtRadeon *card)
{
    return pt_optics_drain_at(card, UINT64_MAX);
}

int pt_optics_drain_at(PtRadeon *card, uint64_t guest_ns)
{
    // Wait for CP ring and Metal materialization to retire.
    for (unsigned i = 0; i < 50000; i++) {
        if (optics_frontend_idle(card)) return 1;
        pt_radeon_service(card, guest_ns == UINT64_MAX ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : guest_ns);
        usleep(100);
    }
    return 0;
}

static int pci_vram_fault(void *device, uint64_t offset, uint64_t far, int write, uint64_t pc, uint32_t in)
{
    (void)far; (void)pc; (void)in;
    int r = optics_frontend_cpu_grant(device, offset, write);
    return r < 0 ? -1 : 1;
}

static PtRadeon *optics_create(int metal, int async_cp, uint8_t *ram, size_t bytes, PtPage page, void *opaque,
                               void (*irq)(void *, int), void (*written)(void *, uint64_t, size_t),
                               const PtOpticsDirect *direct)
{
    PtRadeonConfig config = {
        .pcie_page = page, .ram = {ram, bytes, NULL}, .width = PT_WIDTH, .height = PT_HEIGHT, .vram_mb = pt_optics_vram_mb(),
        .irq = irq, .irq_opaque = opaque, .ram_written = written, .map_opaque = opaque,
        .cp_thread = async_cp, .reuse_static_scanout = metal && direct, .publish_on_drain = metal && async_cp
    };
    if (direct && direct->direct_map && direct->vram_protect && direct->vram_guard) {
        config.direct_map = direct->direct_map;
        config.vram_protect = direct->vram_protect;
        config.vram_guard = direct->vram_guard;
        optics_frontend_set_cpu_fault(pci_vram_fault);
    }
    static const OpticsExecutor reference = {.draw = optics_draw_reference};
    // Avoid building fixed Metal pipelines while a vCPU holds the platform
    // lock on the first draw. Guest shaders are still compiled on demand.
    OpticsExecutor executor = metal ? *optics_metal_executor() : reference;
    if (metal && async_cp)
        executor.create = optics_metal_create_prepared;
    optics_frontend_set_executor(&executor);
    PtRadeon *card = NULL;
    return pt_radeon_create(&card, &config) ? NULL : card;
}

PtRadeon *pt_optics_new(int metal, uint8_t *ram, size_t bytes, PtPage page, void *opaque, void (*irq)(void *, int),
                        void (*written)(void *, uint64_t, size_t))
{
    return optics_create(metal, 0, ram, bytes, page, opaque, irq, written, NULL);
}

PtRadeon *pt_optics_new_async(int metal, uint8_t *ram, size_t bytes, PtPage page, void *opaque, void (*irq)(void *, int),
                              void (*written)(void *, uint64_t, size_t))
{
    return optics_create(metal, 1, ram, bytes, page, opaque, irq, written, NULL);
}

PtRadeon *pt_optics_new_direct(int metal, int async_cp, uint8_t *ram, size_t bytes, PtPage page, void *opaque,
                               void (*irq)(void *, int), void (*written)(void *, uint64_t, size_t),
                               const PtOpticsDirect *direct)
{
    return optics_create(metal, async_cp, ram, bytes, page, opaque, irq, written, direct);
}

void pt_optics_config(PtRadeon *card, const uint8_t *pci)
{
    pt_radeon_config(card, pci, NULL);
}

int pt_optics_scan(PtRadeon *card, uint8_t *out, unsigned width, unsigned height)
{
    uint32_t w, h, bpp, line;
    size_t size = width * height * 4;
    // The frontend copies only visible bytes from each padded VRAM row.
    return optics_frontend_scanout(card, out, size, &w, &h, &bpp, &line) == size &&
           w == width && h == height && bpp == 32 && line >= width * 4;
}

static int optics_frame(PtRadeon *card, const PtOpticsFrame *after, PtOpticsFrame *out)
{
    if (!card || !out) return 0;
    PtRadeonFrame rf;
    if (after ? !pt_radeon_frame_acquire_after(card, (PtGpuTicket){after->epoch, after->seq}, &rf)
              : !pt_radeon_frame_acquire(card, &rf)) return 0;
    *out = (PtOpticsFrame){
        .metal_texture = rf.metal_texture,
        .metal_buffer = rf.metal_buffer,
        .pixels = rf.pixels,
        .width = rf.width,
        .height = rf.height,
        .bpp = rf.bpp,
        .line = rf.line,
        .epoch = rf.ticket.epoch,
        .seq = rf.ticket.seq,
        .slot = rf.slot,
    };
    return 1;
}

int pt_optics_frame_acquire(PtRadeon *card, PtOpticsFrame *out)
{
    return optics_frame(card, NULL, out);
}

int pt_optics_frame_acquire_after(PtRadeon *card, const PtOpticsFrame *after, PtOpticsFrame *out)
{
    return optics_frame(card, after, out);
}

int pt_optics_frame_retain(PtRadeon *card, const PtOpticsFrame *in)
{
    if (!card || !in) return 0;
    PtRadeonFrame rf = {
        .ticket = {in->epoch, in->seq},
        .slot = in->slot,
    };
    return pt_radeon_frame_retain(card, &rf);
}

void pt_optics_frame_release(PtRadeon *card, const PtOpticsFrame *in)
{
    if (!card || !in) return;
    PtRadeonFrame rf = {
        .ticket = {in->epoch, in->seq},
        .slot = in->slot,
    };
    pt_radeon_frame_release(card, &rf);
}

void pt_optics_report(PtRadeon *card, uint64_t *reported_draws, int force)
{
    OpticsFrontendStats s;
    optics_frontend_stats(card, &s);
    fprintf(stderr, "pt-ring packets=%" PRIu64 " writes=%" PRIu64 " draws=%" PRIu64
            " blits=%" PRIu64 " refused=%" PRIu64 " faults=%" PRIu64
            " last=%08x opcode=%x failed=%d\n",
            s.packets, s.writebacks, s.draws, s.blits,
            s.packets_refused + s.draws_refused + s.blits_refused,
            s.translate_faults, s.last_fault_address, s.last_refused_opcode, s.failed);
    // Only the Metal executor exposes renderer counters. Sample after
    // the ring drain so a queued draw alone cannot establish GPU work.
    // Avoid a renderer query and JSON serialization for every fence.
    // Periodic samples still pick up delayed GPU completion times.
    if (s.draws && (force || s.failed || s.draws != *reported_draws)) {
        *reported_draws = s.draws;
        OpticsStatus status;
        char json[2048];
        optics_frontend_status(card, &status);
        if ((status.features & OPTICS_ENGINE) && optics_status_json(&status, json, sizeof json))
            fprintf(stderr, "pt-metal %s\n", json);
    }
}
