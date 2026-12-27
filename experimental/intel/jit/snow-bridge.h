// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>
#include <stdbool.h>
enum { SB_MAGIC=0x50544230, SB_POLL=0, SB_READ, SB_SIZE, SB_WRITE, SB_DONE, SB_FAIL,
       SB_CAPS, SB_BULK_READ, SB_BULK_WRITE };
enum { SB_SEND=1, SB_GET, SB_FILE, SB_TREE, SB_SHUTDOWN, SB_EXPORT, SB_RESTART, SB_DISPLAY, SB_TREE64 };
// A capable helper sends SB_TREE64 in the previously unused poll id.
// For a wide tree, c and the top 24 bits of d carry the framed byte count.
#define SB_TREE_MAX (UINT64_C(16)<<30)
#define SB_WIDE (UINT32_MAX-2u)
#define SB_EXEC (UINT32_MAX-3u)
enum { SB_PATH_MAX=4096, SB_TEXT_MAX=1024*1024, SB_MAX=0x7fffffff, SB_CHUNK=65536, SB_DEPTH=32, SB_ITEMS=4096 };
// A tree contains one root. Each record starts with a little-endian file
// length or directory marker, then a NUL-terminated UTF-8 leaf and contents.
// A directory ends with a standalone SB_END.
#define SB_DIR UINT32_MAX
#define SB_END (UINT32_MAX-1u)
typedef struct { uint32_t a,b,c,d; } SBRegs;
typedef bool (*SBMove)(void *,uint64_t,uint8_t *,unsigned,bool);
SBRegs sb_bulk(SBRegs,SBMove,void *);
// New hosts accept the 10.6 patch level in POLL.c alongside the sleep flag.
// Zero is a legacy helper, 1..9 mean 10.6.0..8, 255 is unrecognized.
#define SB_VERSION_TAG 0x50540000u
unsigned sb_system(void);
bool sb_updated(void);
unsigned sb_modes(void);
// Borrow only an immutable tree. Its owner must retain it until finish or cancel.
bool sb_tree(const void *,uint64_t);
bool sb_wide(void);
void sb_enable(void);
SBRegs sb_call(SBRegs r);
bool sb_begin(unsigned kind,const void *data,unsigned size);
// 0 pending, -1 failed, 1 completed. Caller owns received bytes.
int sb_finish(void **bytes,unsigned *size);
void sb_cancel(void);
// 0 offline, 1 online, 2 online with a guest idle-sleep assertion.
int sb_status(void);
unsigned sb_progress(void);
