// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>
#include <stdbool.h>
enum { SB_MAGIC=0x50544230, SB_POLL=0, SB_READ, SB_SIZE, SB_WRITE, SB_DONE, SB_FAIL,
       SB_CAPS, SB_BULK_READ, SB_BULK_WRITE };
enum { SB_SEND=1, SB_GET, SB_FILE, SB_TREE, SB_SHUTDOWN, SB_EXPORT, SB_RESTART, SB_DISPLAY, SB_TREE64, SB_UPDATE, SB_PICK };
// SB_PICK: like SB_GET, the paths of the items selected in the guest's
// Finder, one to a line. Only for a helper that reports SB_F_PICK.
// A capable helper sends SB_TREE64 in the previously unused poll id.
// For a wide tree, c and the top 24 bits of d carry the framed byte count.
#define SB_TREE_MAX (UINT64_C(16)<<30)
#define SB_WIDE (UINT32_MAX-2u)
#define SB_EXEC (UINT32_MAX-3u)
// For a helper that reports SB_F_TREE: a symbolic link (leaf, NUL, 32-bit
// length, target), and after any node one of its attributes (one byte:
// 0 Finder information, 1 resource fork; a 64-bit length; the bytes).
// Such a helper also takes hidden names and names with a colon, and gives
// an item whose name is taken on the Desktop the next free number.
#define SB_LINK (UINT32_MAX-4u)
#define SB_ATTR (UINT32_MAX-5u)
enum { SB_F_TREE=1, SB_F_PICK=2, SB_LINK_MAX=1024 };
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
// A helper that can replace itself says so once it holds its lock:
// CAPS with this tag in b and the CRC-32 of its own executable in c. The
// host then stages its bundled helper as an SB_UPDATE job when the two
// differ; the helper writes it over its own file and starts it. Nothing is
// offered to a helper that never sent the tag.
#define SB_HELPER_TAG 0x50545355u
static inline uint32_t sb_crc(const void *data,unsigned long n)
{
    uint32_t c=~0u;
    for (const uint8_t *p=data; n--; p++) {
        c^=*p;
        for (int k=0;k<8;k++) c=(c>>1)^(0xedb88320u&-(c&1u));
    }
    return ~c;
}
// The bundled helper, borrowed for the life of the process. With automatic
// set an outdated helper is replaced as soon as it reports itself.
void sb_offer(const void *helper,unsigned size,bool automatic);
// 0 offline, 1 an older helper that cannot replace itself (or has failed
// to, twice), 2 current (or nothing to compare it with), 3 outdated and
// able to replace itself, 4 receiving its replacement.
int sb_helper(void);
// What the running helper said it can do (SB_F_*), in d beside its tag.
unsigned sb_features(void);
// Replace an outdated helper now. False when there is nothing to do.
bool sb_upgrade(void);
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
