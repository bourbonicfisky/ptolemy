/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Radeon 9700 (R300) device frontend for the stand: the include/radeon.h contract. CPU/I/O-owner only (with
 * config.cp_thread the entry points lock against the CP thread themselves).
 * Internal header for the host adapter and the trace replay test. */
#ifndef OPTICS_FRONTEND_H
#define OPTICS_FRONTEND_H
#include "radeon.h"
#include "diagnostics.h"
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

/* Host storage for one immutable scanout snapshot. The macOS adapter backs it with a shared MTLBuffer whose
 * contents pointer is `bytes`; `handle` is what PtRadeonFrame.metal_buffer carries. NULL hooks use malloc. */
typedef struct {
    void *(*create)(void *opaque, size_t bytes, uint8_t **contents);
    void (*destroy)(void *opaque, void *handle);
    void *opaque;
} OpticsFrameStorage;
void optics_frontend_set_frame_storage(const OpticsFrameStorage *);
int optics_macos_has_metal(void);

/* Counters of everything the frontend refused or did not model, by class. Never a silent success. */
typedef struct {
    uint64_t draws, packets, type0_words, ib_launches, blits, blit_bytes, draws_refused, packets_refused, blits_refused,
            translate_faults, unknown_writes, writebacks, frames;
    uint32_t last_refused_opcode, last_refused_gmc, last_fault_address;
    uint64_t approx_mip, approx_border, approx_aniso, approx_tiled, approx_signed, approx_yuv, approx_wide,
            approx_fixed; /* draws executed with OPTICS_APPROX_* state */
    /* OPTICS_DIAG=1 (frontend.c): reads of a surface by who wrote it last (0 nobody seen, 1 a draw, 2 the 2D engine,
     * 3 host data, 4 the CPU in a SURFACE region), of those naming another tiling, and tiled reads of GART */
    uint64_t diag_reads[5], diag_differs[5], diag_gart_tiled;
    uint64_t fence_waits, completions_deferred, materialize_failures, native_frames, copied_frames, reused_frames, rbbm_reads,
            guard_faults, guard_emulated, guard_groups, direct_switches;
    uint64_t cpu_vram_accesses, cpu_vram_bytes; /* trapped CPU aperture accesses (OPTICS_HITCH) */
    /* How the guest ends its frames and what it waits for (OPTICS_RATE prints these per second): changes of
     * CRTC_OFFSET (page flips), 2D copies of 64x64 pixels or more into the picture on screen (the largest one's
     * size), changes of the 3D colour target, WAIT_UNTIL writes (their bits together), vertical blank interrupts
     * acknowledged, and reads of the registers a driver polls for the blank. */
    uint64_t flips, screen_copies, target_changes, wait_untils, vblank_acks, vblank_reads;
    uint32_t screen_copy_width, screen_copy_height, wait_until_bits;
    int failed; /* GPU/export failure: the CP stopped; only a device reset clears it */
} OpticsFrontendStats;
void optics_frontend_stats(const PtRadeon *, OpticsFrontendStats *);
/* Called at the frame that ends a stall (a gap of 100 ms or more while frames stream), on the publishing thread. */
extern void (*optics_frontend_stall_hook)(uint64_t gap_ns);
/* Fixed ABI diagnostics, sampled on the CPU owner. A missing device reports DISABLED. */
void optics_frontend_status(PtRadeon *, OpticsStatus *);
#include "executor.h"
#include "io.h"
/* Fast VRAM, the CPU view of VRAM (cpu_guard.c installs the HVF fault route; tests run without it, trapped). */
typedef int (*OpticsCpuFault)(void *device, uint64_t offset, uint64_t far, int write, uint64_t pc,
                              uint32_t instruction);
void optics_frontend_set_cpu_fault(OpticsCpuFault);
/* fast VRAM: stage-2 fault on the CPU view; 1 = opened, 2 = was open already (both: re-run), -1 = fatal */
int optics_frontend_cpu_grant(PtRadeon *, uint64_t offset, int write);
/* Test hook: every device write-back into guest RAM (physical address, LE dword value), in program order. */
typedef void (*OpticsWritebackHook)(void *, uint64_t pa, uint32_t value);
void optics_frontend_set_writeback_hook(OpticsWritebackHook, void *);
/* Export a completed native snapshot without transferring VRAM ownership.
 * 1 written, 2 unchanged, -1 pending, 0 use the ordinary pixel path. */
int optics_frontend_export(PtRadeon *, unsigned, unsigned, void *,
                           int (*)(void *, void *, unsigned, unsigned));
/* Test hook: copy of the scanout active rows (the bytes a FRAME record hashes). Returns bytes written. */
size_t optics_frontend_scanout(PtRadeon *, uint8_t *out, size_t capacity, uint32_t *width, uint32_t *height,
                               uint32_t *bpp, uint32_t *line);
/* Test hook: 1 when the CP holds no unexecuted packet (none waits on a completion fence) and is not running. */
int optics_frontend_idle(PtRadeon *);
/* Advisory only. Never wait behind a packet for an optional display refresh. */
int optics_frontend_scan_ready(PtRadeon *, int allow_queued);
/* Another device's DMA to guest RAM [at, at+bytes) passes the GPU's ownership first: 0, EAGAIN (retry later), EIO. */
int optics_frontend_ram_before(PtRadeon *, uint64_t at, size_t bytes, int write);
/* Scanout byte lane XOR a CPU would see through aperture 0 (0, 1 or 3): converts native rows to the CPU view. */
unsigned optics_frontend_cpu_view_xor(const PtRadeon *);
/* Snapshot save/load of drained Optics Radeon register, ring, R300 shader and sparse VRAM state. */
int pt_radeon_snapshot_save(PtRadeon *, FILE *);
int pt_radeon_snapshot_load(PtRadeon *, FILE *);
#endif
