// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "xnu-image.h"
#include <stdio.h>
#include <string.h>

#ifdef PT_NATIVE_PROBE
static uint32_t halo_pid;
static bool halo_crash_seen;
#endif

// Optional, read-only observation for Darwin 10 (Snow Leopard 10.6.0-10.6.8+)
// x86_64 kernels. A spawn request alone cannot tell whether the guest loaded
// the process. Discover p_pid from _proc_pid and p_comm from PID 1 ("launchd")
// on _allproc, requiring a bounded kernel-only list.
// The desktop check also requires a rendered menu bar and color pixels.
static inline bool xnu_proc_layout(X86Memory *mem, uint64_t head,
                                   uint64_t proc_name, uint64_t proc_pid,
                                   unsigned *pid_off, unsigned *comm_off)
{
    static uint64_t cached_head, cached_pid_sym;
    static unsigned cached_pid, cached_comm;
    if (!head || head<XNU_BASE || !proc_name || proc_name<XNU_BASE || !proc_pid || proc_pid<XNU_BASE)
        return false;
    if (cached_head==head && cached_pid_sym==proc_pid && cached_comm) {
        *pid_off=cached_pid;
        *comm_off=cached_comm;
        return true;
    }
    // Decode mov eax, [rdi + disp] in int proc_pid(proc_t p).
    uint8_t code[48];
    unsigned poff=0;
    if (x86_peek(mem,proc_pid,code,sizeof code,false)) {
        for (unsigned i=0;i+3<=sizeof code;i++) {
            if (code[i]==0x8b && code[i+1]==0x47 && code[i+2]>=8 && code[i+2]<=0x80 && !(code[i+2]&3)) {
                poff=code[i+2];
                break;
            }
            if (i+6<=sizeof code && code[i]==0x8b && code[i+1]==0x87) {
                uint32_t d;
                memcpy(&d,code+i+2,4);
                if (d>=8 && d<=0x80 && !(d&3)) { poff=d; break; }
            }
        }
    }
    if (!poff) return false;
    // Locate p_comm via PID 1 ("launchd") on the _allproc list.
    uint64_t proc;
    if (!x86_peek(mem,head,&proc,8,false)) return false;
    for (unsigned n=0;proc;n++) {
        if (n>=1024 || proc<XNU_BASE || proc>UINT64_MAX-0x500 || (proc&7)) return false;
        uint32_t pid=0;
        if (!x86_peek(mem,proc+poff,&pid,4,false)) return false;
        if (pid==1) {
            uint8_t buf[0x400];
            if (!x86_peek(mem,proc+0x100,buf,sizeof buf,false)) return false;
            for (unsigned off=0;off+8<=sizeof buf;off++) {
                if (!memcmp(buf+off,"launchd\0",8)) {
                    cached_head=head;
                    cached_pid_sym=proc_pid;
                    cached_pid=poff;
                    cached_comm=0x100+off;
                    printf("XNU process layout pid=%#x comm=%#x\n",cached_pid,cached_comm);
                    *pid_off=cached_pid;
                    *comm_off=cached_comm;
                    return true;
                }
            }
            return false;
        }
        if (!x86_peek(mem,proc,&proc,8,false)) return false;
    }
    return false;
}

static inline bool xnu_desktop_processes(X86Memory *mem, uint64_t head,
                                         uint64_t proc_name, uint64_t proc_pid)
{
    unsigned pid_off=0, comm_off=0;
    if (!xnu_proc_layout(mem,head,proc_name,proc_pid,&pid_off,&comm_off)) return false;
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
        if (n>=1024 || proc<XNU_BASE || proc>UINT64_MAX-0x500 || (proc&7)) return false;
        char name[17]={0};
        if (!x86_peek(mem,proc+comm_off,name,16,false)) return false;
#ifdef PT_NATIVE_PROBE
        if (!strcmp(name,"Halo") && !x86_peek(mem,proc+pid_off,&game,4,false)) return false;
        if (!strcmp(name,"ReportCrash")) crash=true;
#endif
        for (unsigned j=0;j<5;j++) {
            if (!strcmp(name,targets[j]) && !x86_peek(mem,proc+pid_off,&pids[j],4,false)) return false;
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
