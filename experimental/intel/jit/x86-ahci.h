// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "x86-system.h"

typedef struct SnowDisk SnowDisk;
typedef struct {
    X86Bus bus;
    SnowDisk *disk;
    uint32_t config[64], port[32], ghc, is;
    unsigned probes, accesses, commands, failures;
    uint64_t read_sectors, written_sectors;
#ifdef PT_XNU_PROFILE
    uint64_t service_ns, write_ns, commit_ns, max_commit_ns, max_service_ns;
    unsigned transactions, unchanged;
#endif
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
    uint32_t probe_port[32];
    uint8_t *probe_disk;
#endif
    uint32_t video[64], video_probes;
    void (*ram_written)(void *, uint64_t, size_t);
    void *ram_written_ctx;
} SnowAHCI;

// An attached disk is read-only with volatile changes unless a separate
// persistent overlay is opened before the first command.
bool snow_save_changes(SnowAHCI *,const char *);
#include "snow-efi-layout.h"
void snow_efi_restore(SnowAHCI *, void *);
bool snow_efi_capture(SnowAHCI *, const void *);
// Only the platform owner may start or reap a write. The worker never
// accesses guest memory. Keep clock storage alive through detach.
bool snow_async_enable(SnowAHCI *,X86SMP *);
// After snow_async_enable: give the drive a write cache. A write is then done
// once it is in the save's log. The guest's flush commands sync the log, and
// writes it does not flush are synced within about a second.
bool snow_write_cache_enable(SnowAHCI *);
void snow_ahci_poll(SnowAHCI *, bool wait);
bool snow_attach(SnowAHCI *, const char *);
bool snow_root_guid(SnowAHCI *, uint8_t guid[16]);
uint64_t snow_disk_size(SnowAHCI *);
bool snow_disk_read(SnowAHCI *, uint64_t offset, void *buf, size_t n);
bool snow_disk_edit_begin(SnowAHCI *);
bool snow_disk_write(SnowAHCI *, uint64_t offset, const void *buf, size_t n);
bool snow_disk_edit_end(SnowAHCI *, bool keep);
bool snow_detach(SnowAHCI *);
// A temporary session's changes across a guest restart. Export writes them to
// a new unlinked file and returns its descriptor, or -1. Import reads such a
// descriptor into a freshly attached disk before its first command and
// closes it. Sessions with saved changes need neither.
int snow_changes_export(SnowAHCI *);
bool snow_changes_import(SnowAHCI *,int fd);
// Suspend to RAM: the controller returns as after a controller reset.
// Returns false if a pending disk write failed during the drain.
bool snow_ahci_power_loss(SnowAHCI *);
