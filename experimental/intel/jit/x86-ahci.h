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
#ifdef PT_NATIVE_PROBE
#ifdef PT_XNU_PROFILE
    uint64_t service_ns, write_ns, commit_ns, max_commit_ns;
    unsigned transactions, unchanged;
#endif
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
bool snow_attach(SnowAHCI *, const char *);
bool snow_detach(SnowAHCI *);
