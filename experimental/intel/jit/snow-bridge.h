// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>
#include <stdbool.h>
enum { SB_MAGIC=0x50544230, SB_POLL=0, SB_READ, SB_SIZE, SB_WRITE, SB_DONE, SB_FAIL };
enum { SB_SEND=1, SB_GET, SB_FILE, SB_TREE, SB_SHUTDOWN, SB_EXPORT };
enum { SB_PATH_MAX=4096, SB_TEXT_MAX=1024*1024, SB_MAX=128*1024*1024, SB_DEPTH=32, SB_ITEMS=4096 };
// A tree contains one root. Each record starts with a little-endian file
// length or directory marker, then a NUL-terminated UTF-8 leaf and contents.
// A directory ends with a standalone SB_END.
#define SB_DIR UINT32_MAX
#define SB_END (UINT32_MAX-1u)
typedef struct { uint32_t a,b,c,d; } SBRegs;
void sb_enable(void);
SBRegs sb_call(SBRegs r);
bool sb_begin(unsigned kind,const void *data,unsigned size);
// 0 pending, -1 failed, 1 completed. Caller owns received bytes.
int sb_finish(void **bytes,unsigned *size);
void sb_cancel(void);
// 0 offline, 1 online, 2 online with a guest idle-sleep assertion.
int sb_status(void);
unsigned sb_progress(void);
