// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "xnu-image.h"
#include <stdio.h>
#include <string.h>

#ifdef PT_NATIVE_PROBE
static uint32_t halo_pid;
static bool halo_crash_seen;
#endif

// Optional, read-only observation for xnu-1456.1.25 x86_64. A spawn
// request alone cannot tell whether the guest loaded the process.
// Require this kernel's symbol layout and a bounded kernel-only list.
// The desktop check also requires a rendered menu bar and color pixels.
static inline bool xnu_desktop_processes(X86Memory *mem, uint64_t head,
                                         uint64_t proc_name, uint64_t proc_pid)
{
    if (head!=UINT64_C(0xffffff80006955b0) || proc_name!=UINT64_C(0xffffff800024a703) ||
        proc_pid!=UINT64_C(0xffffff80002498fe)) return false;
    static const char *const targets[]={"loginwindow","WindowServer","Finder","Dock","SystemUIServer"};
#ifdef PT_NATIVE_PROBE
    uint32_t game=0;
    bool crash=false;
#endif
    static uint32_t prev[5];
    uint32_t pids[5]={0};
    uint64_t proc;
    if (!x86_peek(mem,head,&proc,8,false)) return false;
    for (unsigned n=0;proc;n++) {
        if (n>=1024 || proc<XNU_BASE || proc>UINT64_MAX-0x300 || (proc&7)) return false;
        char name[17]={0};
        if (!x86_peek(mem,proc+0x2bc,name,16,false)) return false;
#ifdef PT_NATIVE_PROBE
        if (!strcmp(name,"Halo") && !x86_peek(mem,proc+0x10,&game,4,false)) return false;
        if (!strcmp(name,"ReportCrash")) crash=true;
#endif
        for (unsigned j=0;j<5;j++) {
            if (!strcmp(name,targets[j]) && !x86_peek(mem,proc+0x10,&pids[j],4,false)) return false;
        }
        if (!x86_peek(mem,proc,&proc,8,false)) return false;
    }
    for (unsigned j=0;j<5;j++) {
        if (prev[j]==pids[j]) continue;
        if (pids[j]) printf("Guest process %s pid=%u\n",targets[j],pids[j]);
        else printf("Guest process %s left the process list\n",targets[j]);
        prev[j]=pids[j];
    }
#ifdef PT_NATIVE_PROBE
    halo_pid=game;
    halo_crash_seen=crash;
#endif
    return pids[0] && pids[1] && pids[2] && pids[3] && pids[4];
}

// Reject blank screens, the monochrome console, cursor-only updates
// and the flat blue login transition. Sample the native 32-bit screen.
static inline bool xnu_color_screen(const uint8_t *frame)
{
    unsigned bright=0, ink=0, colors=0;
    uint8_t bins[4096]={0};
    for (unsigned y=0;y<XNU_FB_HEIGHT;y+=2) {
        for (unsigned x=0;x<XNU_FB_WIDTH;x+=2) {
            const uint8_t *p=frame+4*(y*XNU_FB_WIDTH+x);
            if (y<20) {
                bright+=p[0]>155 && p[1]>155 && p[2]>155;
                ink+=p[0]<100 && p[1]<100 && p[2]<100;
            } else {
                unsigned j=((p[0]&240)<<4)|(p[1]&240)|(p[2]>>4);
                if (!bins[j]) { colors++; bins[j]=1; }
            }
        }
    }
#ifdef PT_NATIVE_PROBE
    static unsigned count;
    if (!(count++ % 8)) printf("Desktop sample bright=%u ink=%u colors=%u\n",bright,ink,colors);
#endif
    return bright>2560 && ink>35 && colors>200;
}
