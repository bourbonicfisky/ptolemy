// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "x86-system.h"

// Private to one serialized CPU. No guest register or native entry escapes.
typedef struct X86DBT X86DBT;
typedef struct {
#ifdef PT_XNU_PROFILE
    uint64_t compile_ns;
    uint64_t hvf_groups, hvf_neighbor_walks, hvf_neighbors;
#endif
    uint64_t events, exceptions, recovered;
    uint64_t compiled, invalidated, flushes, blocks, exits, instructions, user, compat;
} X86DBTStats;

#ifdef PT_XNU_PROFILE
typedef enum {
    DBT_GUARD, DBT_FETCH, DBT_COLD, DBT_DECODE, DBT_LIMIT,
    DBT_SIMD, DBT_STRING, DBT_EXIT, DBT_REASONS
} X86DBTReason;
X86DBTReason x86_dbt_reason(const X86DBT *);
#endif

X86DBT *x86_dbt_create(void);
void x86_dbt_destroy(X86DBT *);
void x86_dbt_set_coherent(X86DBT *, bool coherent);
void x86_dbt_set_watch_regions(X86DBT *, bool enabled);
void x86_dbt_flush(X86DBT *);
void x86_dbt_ram_written(X86DBT *, uint64_t pa, size_t len);
// One instruction through the interpreter, then the invalidation it needs.
// A user-mode instruction that stays in user mode with the same address
// space and control registers can only have changed the pages it wrote:
// those are invalidated like a device write. Anything else, or a doubt,
// discards every translation as before. PT_XNU_STEP_FLUSH=1 always does.
X86Step x86_dbt_precise_step(X86DBT *, X86Memory *, X86System *);
// out[0] steps followed by a whole flush, out[1] by targeted invalidation,
// out[2] pages those passed to x86_dbt_ram_written.
void x86_dbt_step_stats(const X86DBT *, uint64_t out[3]);
X86DBTStats x86_dbt_stats(const X86DBT *);
bool x86_dbt_hvf_smp_stats(const X86DBT *, uint64_t out[11]);
void x86_dbt_xflush_stats(const X86DBT *, uint64_t out[12]);
void x86_dbt_hvf_limit_hist(const X86DBT *, uint64_t out[65]);
void x86_dbt_compile_stats(const X86DBT *, uint64_t out[16]);
uint64_t x86_dbt_rebound(const X86DBT *c); // stale blocks used again without compiling
// Writes to pages of code, those that cleared the address space, blocks
// closed, opened again, dropped while closed, pages no longer tracked, and
// blocks compiled again because their bytes changed; and changes of one
// mapping that left an address space's others alone; pages dropped whole after
// a bulk write; jumps that met an old copy of a block;
// and, with two processors, how often pages the other one marked left this
// one's mappings alone, and how often they did not.
void x86_dbt_page_stats(const X86DBT *c, uint64_t out[16]);
void x86_dbt_narrow_stats(const X86DBT *c, uint64_t out[4]);
unsigned x86_dbt_longest_chain(const X86DBT *c);
void x86_dbt_flush_sites(const X86DBT *, uint64_t out[16]);
unsigned x86_dbt_hvf_stops(const X86DBT *, uint64_t *out, unsigned max, uint64_t totals[11]);
bool x86_dbt_hvf_stats(const X86DBT *, uint64_t *steps, uint64_t *entries,
                       uint64_t *filled, uint64_t *exits, uint64_t *flushes);
// The caller handles the entry PC. Stop before subsequent watched PCs or
// external deadlines. Between calls watch slots may be retired, but adding
// a stop requires a fresh cache because a block can span that address.
// Zero means execute exactly one step through the precise CPU path.
unsigned x86_dbt_run(X86DBT *, X86Memory *, X86System *, unsigned budget,
                     const uint8_t watch[65536]);

// Retry a rejected block with an independently compiled single instruction.
// Both paths respect the same event and privilege checks.
unsigned x86_dbt_dispatch(X86DBT *,X86Memory *,X86System *,unsigned budget,
                          const uint8_t watch[65536]);

#ifdef PT_X86_HVF
// Guarded direct VRAM stage-2 mapping for Optics fast CPU view.
void x86_hvf_vram_map(uint8_t *host, uint64_t ipa, size_t size);
int x86_hvf_vram_protect(uint64_t off, uint64_t n, unsigned prot);
void x86_hvf_vram_guard(int (*fault)(void *, uint64_t, uint64_t, int, uint64_t, uint32_t), void *device,
                        void (*note_write)(void *, uint64_t, uint64_t), void *note_ctx);
#endif
