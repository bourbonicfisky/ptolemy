// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "xnu-usb.h"
#include "xnu-image.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    SNOW_SNAP_VERSION = 1,
    SNOW_SNAP_OPTICS  = 1u << 0,
    SNOW_SNAP_PRIMARY = 1u << 1,
    SNOW_SNAP_AUDIO   = 1u << 2
};

typedef struct {
    char magic[8];
    uint32_t version, flags;
    uint64_t ram_size, cr3, disk_size;
    uint32_t fb_width, fb_height;
    uint64_t steps, user_steps;
} SnowSnapHeader;

typedef struct {
    uint32_t bus_levels;
    X86RTC rtc;
    uint32_t ahci_config[64], ahci_port[32], ahci_ghc, ahci_is, ahci_video[64];
    uint32_t usb_pci[64];
    uint64_t usb_next_frame;
    bool usb_asserted;
    uint32_t ohci_reg[24], ohci_ports[5], ohci_done;
    unsigned ohci_reset_ticks[5], ohci_done_delay, ohci_nports;
    int ohci_default_port, ohci_bus_master, ohci_quiet, ohci_waiting;
    struct {
        int as_mouse;
        int32_t x, y;
        uint8_t address, configuration, protocol, idle, halt;
        uint8_t control[256], setup[8];
        unsigned length, position, phase;
        uint16_t last_frame;
    } hid[3];
    struct {
        uint8_t address, pending, config, alt, reply[128];
        unsigned length, pos;
    } audio;
    struct {
        uint8_t name[4], response[6], command, status, error, notifications;
        unsigned received, position, length, requests;
    } smc;
    struct {
        uint32_t pci[64], mc[256], tx[256], mc_index, tx_index;
        uint64_t guest_ns;
        bool asserted, enabled, blank, mask;
        uint32_t scan_width, scan_height, scan_pitch;
    } gpu;
} SnowSnapDevices;

static inline bool snow_snap_page_nonzero(const uint8_t *p)
{
    for (size_t i = 0; i < 4096; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        if (w) return true;
    }
    return false;
}

static inline uint32_t snow_snap_flags(void)
{
    uint32_t f = 0;
#ifdef PT_XNU_OPTICS
    f |= SNOW_SNAP_OPTICS;
#endif
#ifdef PT_XNU_PRIMARY
    f |= SNOW_SNAP_PRIMARY;
#endif
#ifdef PT_XNU_AUDIO
    f |= SNOW_SNAP_AUDIO;
#endif
    return f;
}

static inline bool snow_snapshot_save(const char *path, X86Memory *mem, X86System *cpu,
                                      SnowBoard *machine, X86SMC *smc, const char *disk_path,
                                      uint64_t steps, uint64_t user_steps)
{
    if (!path || !*path || !mem || !mem->ram || !cpu || !machine) return false;
    uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    struct stat dst = {0};
    if (disk_path && stat(disk_path, &dst) != 0) return false;

    x86_x87_sync(cpu);
#ifdef PT_XNU_OPTICS
    if (machine->gpu.card && machine->gpu.async_cp)
        pt_optics_drain_at(machine->gpu.card, machine->gpu.guest_ns);
#endif

    char tmp[1024];
    int n = snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof tmp) return false;
    FILE *f = fopen(tmp, "wb");
    if (!f) { perror(tmp); return false; }
    char *io_buf = malloc(1u << 20);
    if (io_buf) setvbuf(f, io_buf, _IOFBF, 1u << 20);

    SnowSnapHeader hdr = {
        .magic = {'P','T','S','N','A','P','0','1'},
        .version = SNOW_SNAP_VERSION,
        .flags = snow_snap_flags(),
        .ram_size = mem->size,
        .cr3 = mem->cr3,
        .disk_size = (uint64_t)dst.st_size,
        .fb_width = XNU_FB_WIDTH,
        .fb_height = XNU_FB_HEIGHT,
        .steps = steps,
        .user_steps = user_steps
    };
    X86System cpu_copy = *cpu;
    cpu_copy.bus = NULL;
    cpu_copy.smc = NULL;
    cpu_copy.idle_hold = NULL;
    cpu_copy.idle_hold_ctx = NULL;
    cpu_copy.idle_quantum = 0;
    cpu_copy.st_fp64_mask = 0;
    memset(cpu_copy.st_fp64, 0, sizeof cpu_copy.st_fp64);
#ifdef PT_XNU_PROFILE
    cpu_copy.profile_opcode = NULL;
#endif

    SnowSnapDevices *dev = calloc(1, sizeof *dev);
    if (!dev) { fclose(f); free(io_buf); unlink(tmp); return false; }
    dev->bus_levels = __atomic_load_n(&machine->sata.bus.levels, __ATOMIC_ACQUIRE);
    dev->rtc = machine->sata.bus.rtc;
    memcpy(dev->ahci_config, machine->sata.config, sizeof dev->ahci_config);
    memcpy(dev->ahci_port, machine->sata.port, sizeof dev->ahci_port);
    dev->ahci_ghc = machine->sata.ghc;
    dev->ahci_is = machine->sata.is;
    memcpy(dev->ahci_video, machine->sata.video, sizeof dev->ahci_video);
    memcpy(dev->usb_pci, machine->pci, sizeof dev->usb_pci);
    dev->usb_next_frame = machine->next_frame;
    dev->usb_asserted = machine->asserted;
    memcpy(dev->ohci_reg, machine->ohci.reg, sizeof dev->ohci_reg);
    memcpy(dev->ohci_ports, machine->ohci.ports, sizeof dev->ohci_ports);
    dev->ohci_done = machine->ohci.done;
    memcpy(dev->ohci_reset_ticks, machine->ohci.reset_ticks, sizeof dev->ohci_reset_ticks);
    dev->ohci_done_delay = machine->ohci.done_delay;
    dev->ohci_nports = machine->ohci.nports;
    dev->ohci_default_port = machine->ohci.default_port;
    dev->ohci_bus_master = machine->ohci.bus_master;
    dev->ohci_quiet = machine->ohci.quiet;
    dev->ohci_waiting = machine->ohci.waiting;
    for (unsigned i = 0; i < 3; i++) {
        dev->hid[i].as_mouse = machine->hid[i].as_mouse;
        dev->hid[i].x = machine->hid[i].x;
        dev->hid[i].y = machine->hid[i].y;
        dev->hid[i].address = machine->hid[i].address;
        dev->hid[i].configuration = machine->hid[i].configuration;
        dev->hid[i].protocol = machine->hid[i].protocol;
        dev->hid[i].idle = machine->hid[i].idle;
        dev->hid[i].halt = machine->hid[i].halt;
        memcpy(dev->hid[i].control, machine->hid[i].control, sizeof dev->hid[i].control);
        memcpy(dev->hid[i].setup, machine->hid[i].setup, sizeof dev->hid[i].setup);
        dev->hid[i].length = machine->hid[i].length;
        dev->hid[i].position = machine->hid[i].position;
        dev->hid[i].phase = machine->hid[i].phase;
        dev->hid[i].last_frame = machine->hid[i].last_frame;
    }
#ifdef PT_XNU_AUDIO
    dev->audio.address = machine->audio.address;
    dev->audio.pending = machine->audio.pending;
    dev->audio.config = machine->audio.config;
    dev->audio.alt = machine->audio.alt;
    memcpy(dev->audio.reply, machine->audio.reply, sizeof dev->audio.reply);
    dev->audio.length = machine->audio.length;
    dev->audio.pos = machine->audio.pos;
#endif
    if (smc) {
        memcpy(dev->smc.name, smc->name, sizeof dev->smc.name);
        memcpy(dev->smc.response, smc->response, sizeof dev->smc.response);
        dev->smc.command = smc->command;
        dev->smc.status = smc->status;
        dev->smc.error = smc->error;
        dev->smc.notifications = smc->notifications;
        dev->smc.received = smc->received;
        dev->smc.position = smc->position;
        dev->smc.length = smc->length;
        dev->smc.requests = smc->requests;
    }
#ifdef PT_XNU_OPTICS
    memcpy(dev->gpu.pci, machine->gpu.pci, sizeof dev->gpu.pci);
    memcpy(dev->gpu.mc, machine->gpu.mc, sizeof dev->gpu.mc);
    memcpy(dev->gpu.tx, machine->gpu.tx, sizeof dev->gpu.tx);
    dev->gpu.mc_index = machine->gpu.mc_index;
    dev->gpu.tx_index = machine->gpu.tx_index;
    dev->gpu.guest_ns = machine->gpu.guest_ns;
    dev->gpu.asserted = machine->gpu.asserted;
#ifdef PT_XNU_PRIMARY
    dev->gpu.enabled = machine->gpu.enabled;
    dev->gpu.blank = machine->gpu.blank;
    dev->gpu.mask = machine->gpu.mask;
    dev->gpu.scan_width = machine->gpu.scan_width;
    dev->gpu.scan_height = machine->gpu.scan_height;
    dev->gpu.scan_pitch = machine->gpu.scan_pitch;
#endif
#endif

    bool ok = fwrite(&hdr, sizeof hdr, 1, f) == 1 &&
              fwrite(&cpu_copy, sizeof cpu_copy, 1, f) == 1 &&
              fwrite(dev, sizeof *dev, 1, f) == 1;
    free(dev);
#ifdef PT_XNU_OPTICS
    if (ok && machine->gpu.card)
        ok = pt_radeon_snapshot_save(machine->gpu.card, f) == 0;
#endif
    uint32_t ram_pages = (uint32_t)(mem->size / 4096), saved_pages = 0;
    for (uint32_t p = 0; ok && p < ram_pages; p++) {
        const uint8_t *src = mem->ram + (size_t)p * 4096;
        if (!x86_is_ram(mem, (uint64_t)p * 4096)) continue; // never touch the pages under the device window
        if (!snow_snap_page_nonzero(src)) continue;
        ok = fwrite(&p, sizeof p, 1, f) == 1 && fwrite(src, 4096, 1, f) == 1;
        saved_pages++;
    }
    uint32_t sentinel = UINT32_MAX;
    const char end_magic[8] = {'P','T','S','N','E','N','D','1'};
    if (ok) ok = fwrite(&sentinel, sizeof sentinel, 1, f) == 1 && fwrite(end_magic, 8, 1, f) == 1;
    long total_bytes = ok ? ftell(f) : -1;
    if (fclose(f) != 0) ok = false;
    free(io_buf);
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    uint64_t elapsed_ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1000000;
    printf("Snapshot saved: %s (%.1f MiB, %u/%u RAM pages, %" PRIu64 " ms)\n",
           path, total_bytes > 0 ? (double)total_bytes / (1024.0 * 1024.0) : 0.0,
           saved_pages, ram_pages, elapsed_ms);
    return true;
}

static inline bool snow_snapshot_load(const char *path, X86Memory *mem, X86System *cpu,
                                      SnowBoard *machine, X86SMC *smc, const char *disk_path,
                                      uint64_t *steps_out, uint64_t *user_steps_out)
{
    if (!path || !*path || !mem || !mem->ram || !cpu || !machine) return false;
    uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    struct stat dst = {0};
    if (disk_path && stat(disk_path, &dst) != 0) return false;

    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return false; }
    char *io_buf = malloc(1u << 20);
    if (io_buf) setvbuf(f, io_buf, _IOFBF, 1u << 20);

    SnowSnapHeader hdr;
    X86System cpu_saved;
    SnowSnapDevices *dev = calloc(1, sizeof *dev);
    bool ok = dev &&
              fread(&hdr, sizeof hdr, 1, f) == 1 &&
              memcmp(hdr.magic, "PTSNAP01", 8) == 0 &&
              hdr.version == SNOW_SNAP_VERSION &&
              hdr.flags == snow_snap_flags() &&
              hdr.ram_size == mem->size &&
              hdr.disk_size == (uint64_t)dst.st_size &&
              hdr.fb_width == XNU_FB_WIDTH &&
              hdr.fb_height == XNU_FB_HEIGHT &&
              fread(&cpu_saved, sizeof cpu_saved, 1, f) == 1 &&
              fread(dev, sizeof *dev, 1, f) == 1;
#ifdef PT_XNU_OPTICS
    if (ok && machine->gpu.card)
        ok = pt_radeon_snapshot_load(machine->gpu.card, f) == 0;
#endif
    if (ok) {
        xnu_clear_ram(mem);
        uint32_t ram_pages = (uint32_t)(mem->size / 4096);
        for (;;) {
            uint32_t p = 0;
            if (fread(&p, sizeof p, 1, f) != 1) { ok = false; break; }
            if (p == UINT32_MAX) break;
            if (p >= ram_pages || !x86_is_ram(mem, (uint64_t)p * 4096) ||
                fread(mem->ram + (size_t)p * 4096, 4096, 1, f) != 1) {
                ok = false; break;
            }
        }
    }
    char end_magic[8] = {0};
    if (ok) ok = fread(end_magic, 8, 1, f) == 1 && memcmp(end_magic, "PTSNEND1", 8) == 0;
    fclose(f);
    free(io_buf);
    if (!ok) {
        free(dev);
        fprintf(stderr, "Invalid or incompatible snapshot: %s\n", path);
        return false;
    }

    // Restore CPU preserving live host pointers and fast_x87 preference.
    X86Bus *live_bus = cpu->bus;
    X86SMC *live_smc = cpu->smc;
    bool live_fast_x87 = cpu->fast_x87;
    bool (*live_hold)(void *) = cpu->idle_hold;
    void *live_hold_ctx = cpu->idle_hold_ctx;
#ifdef PT_XNU_PROFILE
    unsigned *live_prof = cpu->profile_opcode;
#endif
    *cpu = cpu_saved;
    cpu->bus = live_bus;
    cpu->smc = live_smc;
    cpu->fast_x87 = live_fast_x87;
    cpu->idle_hold = live_hold;
    cpu->idle_hold_ctx = live_hold_ctx;
    cpu->idle_quantum = 0;
    cpu->st_fp64_mask = 0;
#ifdef PT_XNU_PROFILE
    cpu->profile_opcode = live_prof;
#endif
    mem->cr3 = hdr.cr3;

    // Restore bus / RTC (resync host wall-clock epoch).
    __atomic_store_n(&machine->sata.bus.levels, dev->bus_levels, __ATOMIC_RELEASE);
    machine->sata.bus.rtc = dev->rtc;
#ifndef PT_COMPARE_ROOT
    machine->sata.bus.rtc.epoch = (int64_t)time(NULL);
#endif
    memcpy(machine->sata.config, dev->ahci_config, sizeof dev->ahci_config);
    memcpy(machine->sata.port, dev->ahci_port, sizeof dev->ahci_port);
    machine->sata.ghc = dev->ahci_ghc;
    machine->sata.is = dev->ahci_is;
    memcpy(machine->sata.video, dev->ahci_video, sizeof dev->ahci_video);

    // Restore USB / OHCI / HID / Audio preserving live callbacks and locks.
    memcpy(machine->pci, dev->usb_pci, sizeof dev->usb_pci);
    machine->next_frame = dev->usb_next_frame;
    machine->asserted = dev->usb_asserted;
    memcpy(machine->ohci.reg, dev->ohci_reg, sizeof dev->ohci_reg);
    memcpy(machine->ohci.ports, dev->ohci_ports, sizeof dev->ohci_ports);
    machine->ohci.done = dev->ohci_done;
    memcpy(machine->ohci.reset_ticks, dev->ohci_reset_ticks, sizeof dev->ohci_reset_ticks);
    machine->ohci.done_delay = dev->ohci_done_delay;
    machine->ohci.nports = dev->ohci_nports;
    machine->ohci.default_port = dev->ohci_default_port;
    machine->ohci.bus_master = dev->ohci_bus_master;
    machine->ohci.quiet = dev->ohci_quiet;
    machine->ohci.waiting = dev->ohci_waiting;
    for (unsigned i = 0; i < 3; i++) {
        pthread_mutex_lock(&machine->hid[i].lock);
        machine->hid[i].head = machine->hid[i].count = machine->hid[i].overflows = 0;
        memset(machine->hid[i].down, 0, sizeof machine->hid[i].down);
        machine->hid[i].buttons = 0;
        machine->hid[i].as_mouse = dev->hid[i].as_mouse;
        machine->hid[i].x = dev->hid[i].x;
        machine->hid[i].y = dev->hid[i].y;
        machine->hid[i].address = dev->hid[i].address;
        machine->hid[i].configuration = dev->hid[i].configuration;
        machine->hid[i].protocol = dev->hid[i].protocol;
        machine->hid[i].idle = dev->hid[i].idle;
        machine->hid[i].halt = dev->hid[i].halt;
        memcpy(machine->hid[i].control, dev->hid[i].control, sizeof dev->hid[i].control);
        memcpy(machine->hid[i].setup, dev->hid[i].setup, sizeof dev->hid[i].setup);
        machine->hid[i].length = dev->hid[i].length;
        machine->hid[i].position = dev->hid[i].position;
        machine->hid[i].phase = dev->hid[i].phase;
        machine->hid[i].last_frame = dev->hid[i].last_frame;
        pthread_mutex_unlock(&machine->hid[i].lock);
    }
#ifdef PT_XNU_AUDIO
    machine->audio.address = dev->audio.address;
    machine->audio.pending = dev->audio.pending;
    machine->audio.config = dev->audio.config;
    machine->audio.alt = dev->audio.alt;
    memcpy(machine->audio.reply, dev->audio.reply, sizeof dev->audio.reply);
    machine->audio.length = dev->audio.length;
    machine->audio.pos = dev->audio.pos;
    atomic_store(&machine->audio.pcm.stopped, !machine->audio.alt);
#endif
    if (smc) {
        memcpy(smc->name, dev->smc.name, sizeof dev->smc.name);
        memcpy(smc->response, dev->smc.response, sizeof dev->smc.response);
        smc->command = dev->smc.command;
        smc->status = dev->smc.status == 5 ? 0 : dev->smc.status;
        smc->error = dev->smc.error;
        smc->notifications = dev->smc.notifications;
        smc->received = dev->smc.received;
        smc->position = dev->smc.position;
        smc->length = dev->smc.length;
        smc->requests = dev->smc.requests;
        smc->data = NULL;
    }
#ifdef PT_XNU_OPTICS
    memcpy(machine->gpu.pci, dev->gpu.pci, sizeof dev->gpu.pci);
    memcpy(machine->gpu.mc, dev->gpu.mc, sizeof dev->gpu.mc);
    memcpy(machine->gpu.tx, dev->gpu.tx, sizeof dev->gpu.tx);
    machine->gpu.mc_index = dev->gpu.mc_index;
    machine->gpu.tx_index = dev->gpu.tx_index;
    machine->gpu.guest_ns = dev->gpu.guest_ns;
    machine->gpu.asserted = dev->gpu.asserted;
#ifdef PT_XNU_PRIMARY
    machine->gpu.enabled = dev->gpu.enabled;
    machine->gpu.blank = dev->gpu.blank;
    machine->gpu.mask = dev->gpu.mask;
    machine->gpu.scan_width = dev->gpu.scan_width;
    machine->gpu.scan_height = dev->gpu.scan_height;
    machine->gpu.scan_pitch = dev->gpu.scan_pitch;
#endif
    if (machine->gpu.card) {
        pt_optics_config(machine->gpu.card, (uint8_t *)machine->gpu.pci);
        snow_gpu_irq_sync(&machine->gpu);
    }
#endif
    free(dev);
    if (steps_out) *steps_out = hdr.steps;
    if (user_steps_out) *user_steps_out = hdr.user_steps;
    uint64_t elapsed_ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1000000;
    printf("Snapshot loaded: %s in %" PRIu64 " ms (RIP=%#" PRIx64 " CR3=%#" PRIx64 ")\n",
           path, elapsed_ms, cpu->frame.rip, mem->cr3);
    return true;
}
