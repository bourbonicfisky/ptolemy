// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Type a short script on the emulated USB keyboard, paced by guest time.
// Letters, digits, space, / . ; : - _ = $ ( ) | > both quotes and newline are
// typed as they are. '^X' is Command-X (a letter or a digit), '#X' is
// Command-Shift-X, '\033' is Escape and '~' waits one guest second. Nothing here reads guest state: the caller
// decides when a script is safe to start.
#include <string.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdbool.h>
#include "../../../include/hid.h"

typedef struct {
    _Atomic(const char *) request; // a string constant, from any thread
    const char *script;            // CPU thread only
    uint64_t next;
} SnowType;

static inline unsigned snow_type_usage(char c)
{
    if (c>='a' && c<='z') return 4u+(unsigned)(c-'a');
    if (c>='A' && c<='Z') return 4u+(unsigned)(c-'A');
    if (c>='1' && c<='9') return 30u+(unsigned)(c-'1');
    switch (c) {
    case '0': return 39;
    case '\n': return 40;
    case '\033': return 41;
    case ' ': return 44;
    case '-': case '_': return 45;
    case '=': case '+': return 46;
    case '$': return 33;
    case '(': return 38;
    case ')': return 39;
    case '|': return 49;
    case '>': return 55;
    case ';': case ':': return 51;
    case '\'': case '"': return 52;
    case '.': return 55;
    case '/': return 56;
    default: return 0;
    }
}

static inline bool snow_type_valid(const char *script)
{
    for (const char *p=script; *p; p++) {
        if (*p=='~') continue;
        if (*p=='^' || *p=='#') { ++p; if (!(*p>='A' && *p<='Z') && !(*p>='0' && *p<='9')) return false; continue; }
        if (!snow_type_usage(*p)) return false;
    }
    return true;
}

static inline bool snow_type_busy(SnowType *t)
{
    return t->script || atomic_load_explicit(&t->request,memory_order_acquire);
}

// False while another script is still being typed.
static inline bool snow_type_start(SnowType *t,const char *script)
{
    const char *none=NULL;
    return snow_type_valid(script) &&
        atomic_compare_exchange_strong_explicit(&t->request,&none,script,memory_order_acq_rel,memory_order_acquire);
}

// CPU thread. Returns true when a script has just finished.
static inline bool snow_type_tick(SnowType *t,PtHid *keyboard,uint64_t ticks)
{
    if (!t->script) {
        const char *request=atomic_load_explicit(&t->request,memory_order_acquire);
        if (!request) return false;
        t->script=request;
        t->next=ticks;
    }
    if (ticks<t->next) return false;
    char c=*t->script;
    if (!c) {
        t->script=NULL;
        atomic_store_explicit(&t->request,NULL,memory_order_release);
        return true;
    }
    t->script++;
    if (c=='~') { t->next=ticks+UINT64_C(2000000000); return false; }
    bool command=c=='^' || c=='#', shift=c=='#';
    if (command) c=*t->script++;
    else shift=(c>='A' && c<='Z') || (c && strchr("\":_$()|>+",c));
    unsigned key=snow_type_usage(c);
    if (command) pt_hid_key(keyboard,227,1);
    if (shift) pt_hid_key(keyboard,225,1);
    pt_hid_key(keyboard,key,1);
    pt_hid_key(keyboard,key,0);
    if (shift) pt_hid_key(keyboard,225,0);
    if (command) pt_hid_key(keyboard,227,0);
    t->next=ticks+UINT64_C(300000000);
    return false;
}

// Open the one item of the volume's Install folder from Finder's menus:
// a new window, Go to Folder, as Icons, Select All, Open. Typing a name or
// pressing an arrow key selects nothing after Go to Folder, which leaves the
// keyboard focus outside the file list, and Go to Folder refuses the path of
// a file. Select All does not need the focus, but in a column view it takes
// the column of the folder's siblings: every script on the volume ran. As
// icons the window holds that one folder, in a window of its own so that no
// window of the user's changes its view. Escape first closes a sheet an
// earlier attempt left open, and a sheet that reports a missing folder
// keeps the later commands away from the window. Never type shell commands
// or close the user's existing Terminal windows.
#define SNOW_TOOLS_SCRIPT "\033^N~#G~/Volumes/PTTOOLS/Install\n~~~^1~^A~^O"
