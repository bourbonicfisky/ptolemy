// SPDX-License-Identifier: GPL-2.0-or-later
#define _DARWIN_C_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <pthread/qos.h>
#include <sys/mman.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>
#include "xnu-image.h"
#include "x86-dbt.h"
#include "xnu-observe.h"
#ifdef PT_SNOW_MEDIA
#include "snow-media.h"
// The running machine's media slot, for the viewer's threads.
static pthread_mutex_t xnu_media_lock=PTHREAD_MUTEX_INITIALIZER;
static SnowMedia *xnu_media;
int pt_xnu_media_insert(const char *path,bool optical)
{
    pthread_mutex_lock(&xnu_media_lock);
    int e=xnu_media ? snow_media_insert(xnu_media,path,optical) : ENXIO;
    pthread_mutex_unlock(&xnu_media_lock);
    return e;
}
int pt_xnu_media_eject(bool force)
{
    pthread_mutex_lock(&xnu_media_lock);
    int e=xnu_media ? snow_media_eject(xnu_media,force) : ENXIO;
    pthread_mutex_unlock(&xnu_media_lock);
    return e;
}
int pt_xnu_media_state(void)
{
    pthread_mutex_lock(&xnu_media_lock);
    int state=xnu_media ? snow_media_state(xnu_media) : SNOW_MEDIA_EMPTY;
    pthread_mutex_unlock(&xnu_media_lock);
    return state;
}
#endif
// Set by the viewer's Restart command (or the timed test below): the run
// ends with status 78 at the next instruction boundary.
static _Atomic bool xnu_host_reset;
#ifdef PT_XNU_WINDOW
#include "xnu-window.h"
#include "snow-pause.h"
void pt_xnu_pause(bool pause) { snow_pause_set(pause); }
void pt_xnu_reset(void) { atomic_store(&xnu_host_reset,true); snow_pause_set(false); }
#endif
#include "xnu-usb.h"
#include "xnu-snapshot.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
#include "snow-tools.h"
#endif
#ifdef PT_SNOW_BRIDGE
#include "snow-bridge.h"
#endif
#ifdef PT_NATIVE_PROBE
#include "xnu-probe.h"
#ifndef PT_SNOW_BRIDGE
#define check_sharing false
#endif
#endif

enum { PANIC, OUTPUT, BOOTSTRAP, SCHED, LAPIC, CONTEXT, ARCHIVE, KEXT_START, TRAP, VM_FAULT, TIMER, MOUNT, INIT, SYSCALL, SPAWN, EXEC, ALLPROC, PROC_NAME, PROC_PID };
static XnuSymbol symbols[] = {
    {"_panic",0}, {"_conslog_putc",0}, {"_kernel_bootstrap",0}, {"_sched_init",0},
    {"_lapic_init",0}, {"_Load_context",0},
    {"__ZN6OSKext17readMkext2ArchiveEP6OSDataPP12OSDictionaryPj",0},
    {"__ZN6OSKext5startEb",0}, {"_kernel_trap",0}, {"_vm_fault",0},
    {"_lapic_interrupt",0}, {"_vfs_mountroot",0}, {"_load_init_program",0},
    {"_unix_syscall64",0}, {"_posix_spawn",0}, {"_execve",0},
    {"_allproc",0}, {"_proc_name",0}, {"_proc_pid",0}, {"_vstart",0}, {"_i386_init",0},
    {"_PE_init_platform",0}, {"_i386_vm_init",0}, {"_pmap_bootstrap",0},
    {"_machine_startup",0}, {"_vm_mem_bootstrap",0}, {"_ipc_bootstrap",0},
    {"_thread_bootstrap",0}, {"_machine_load_context",0}, {"_thread_continue",0},
    {"_IOFindBSDRoot",0},
    {"_bsd_init",0}, {"_Debugger",0}, {"_machine_idle",0},
    {NULL,0}
};

static bool banner;

static void console(uint8_t ch)
{
    static char line[256];
    static unsigned len, lines;
    if (lines >= 64) return;
    if (ch == '\n' || ch == '\r') {
        if (len) {
            line[len] = 0;
            if (!strncmp(line, "Darwin Kernel Version 10.", sizeof("Darwin Kernel Version 10.")-1))
                banner = true;
            printf("guest | %s\n", line);
            len = 0;
            ++lines;
        }
    } else if (ch >= 32 && ch < 127 && len < sizeof(line)-1) {
        line[len++] = ch;
    }
}

// Observe Darwin 10 x86_64 syscall arguments. These are requests, and
// do not by themselves demonstrate that an image loaded successfully.
static void trace_request(X86Memory *mem, uint64_t args, unsigned index, uint64_t step)
{
    static unsigned count;
    uint64_t path;
    if (count >= 256 || !x86_peek(mem,args+index*8,&path,8,false)) return;
    char name[192];
    for (unsigned i=0; i<sizeof(name); i++) {
        if (!x86_peek(mem,path+i,name+i,1,true)) return;
        if (!name[i]) {
            if (i) printf("%9" PRIu64 "  requested %s\n", step, name);
            count++;
            return;
        }
        if (name[i] < 32 || name[i] > 126) return;
    }
}

// Diagnostics for user-mode x87 instructions that the translator hands to the
// interpreter: the first few with full x87 state, then a histogram by encoding.
static void xnu_x87_fallback(int cpu, X86Memory *mem, X86System *s, bool after)
{
    static _Thread_local uint32_t hist[8][256], total;
    static _Thread_local unsigned shown, pending;
    if (after) {
        if (pending) printf("x87-fallback cpu%d after: rip=%#" PRIx64 " fsw=%04x ftw=%02x mask=%02x cpl=%u\n",
                            cpu,s->frame.rip,s->fsw,s->ftw,s->st_fp64_mask,s->segment[1]&3);
        pending=0;
        return;
    }
    if ((s->segment[1]&3)!=3) return;
    uint8_t b[8]={0};
    unsigned n=0,k=0;
    for (;n<sizeof b;n++) if (!x86_peek(mem,s->frame.rip+n,b+n,1,true)) break;
    while (k<n && (b[k]==0x66 || b[k]==0x67 || b[k]==0x2e || b[k]==0x3e || b[k]==0x36 || b[k]==0x26 ||
                   b[k]==0x64 || b[k]==0x65 || (s->code64 && (b[k]&0xf0)==0x40))) k++;
    if (k+1>=n || b[k]<0xd8 || b[k]>0xdf) return;
    hist[b[k]-0xd8][b[k+1]]++;
    total++;
    if (shown<8) {
        shown++;
        pending=1;
        printf("x87-fallback cpu%d rip=%#" PRIx64 " c64=%u bytes=",cpu,s->frame.rip,s->code64);
        for (unsigned j=0;j<n;j++) printf("%02x",b[j]);
        printf(" fcw=%04x fsw=%04x ftw=%02x mask=%02x init=%u cr0=%#" PRIx64 " mxcsr=%#x\n",
               s->fcw,s->fsw,s->ftw,s->st_fp64_mask,s->fpu_initialized,s->cr0,(unsigned)s->mxcsr);
        for (unsigned r=0;r<8;r++) {
            printf("x87-fallback cpu%d st%u=",cpu,r);
            for (int j=9;j>=0;j--) printf("%02x",s->st[r][j]);
            uint64_t d; memcpy(&d,&s->st_fp64[r],8);
            printf(" fp64=%016" PRIx64 "%s",d,r==7 ? "\n" : "  ");
            if (r==3) printf("\n");
        }
        printf("x87-fallback cpu%d gpr",cpu);
        for (unsigned j=0;j<8;j++) printf(" %08" PRIx64,s->frame.gpr[j]);
        printf("\n");
        // Callers by frame pointer, each with the code leading to its call
        // and the first words of its frame.
        if (!s->code64 && shown<=2) {
            uint32_t bp=(uint32_t)s->frame.gpr[5];
            for (unsigned f=0;f<10;f++) {
                uint32_t next=0,ret=0;
                if (!bp || !x86_peek(mem,bp,&next,4,true) || !x86_peek(mem,bp+4,&ret,4,true)) break;
                printf("x87-fallback cpu%d frame%u ret=%08x code",cpu,f,ret);
                for (unsigned j=0;j<96;j++) {
                    uint8_t c=0;
                    if (!x86_peek(mem,ret-96+j,&c,1,true)) break;
                    printf("%s%02x",j ? "" : " ",c);
                }
                printf(" args");
                for (unsigned j=0;j<8;j++) {
                    uint32_t w=0;
                    if (!x86_peek(mem,bp+8+4*j,&w,4,true)) break;
                    printf(" %08x",w);
                }
                printf("\n");
                if (next<=bp) break;
                bp=next;
            }
            printf("x87-fallback cpu%d routine",cpu);
            for (unsigned j=0;j<160;j++) {
                uint8_t c=0;
                if (!x86_peek(mem,s->frame.rip-96+j,&c,1,true)) break;
                printf("%s%02x",j ? "" : " ",c);
            }
            printf("\n");
        }
    }
    if (total==200 || total==5000) {
        printf("x87-fallback cpu%d histogram at %u:",cpu,total);
        for (unsigned o=0;o<8;o++) for (unsigned m=0;m<256;m++)
            if (hist[o][m]) printf(" %02x%02x:%u",0xd8+o,m,hist[o][m]);
        printf("\n");
    }
}

#ifdef PT_XNU_PROFILE
// One sample per precise step, including retries and interrupt delivery.
// Record the final decoded opcode without a second guest memory access.
enum { NO_OPCODE = 5*256 };
static uint64_t samples[DBT_REASONS][4][NO_OPCODE+1];
static uint64_t retries[4][NO_OPCODE+1][RETRY_COUNT];
static void report_profile(void)
{
    static const char *const reasons[]={"guard","fetch","cold","decode","budget","simd","string","exit"};
    static const char *const prefixes[]={"","0f","660f","f20f","f30f"};
    _Static_assert(sizeof(reasons)/sizeof(*reasons)==DBT_REASONS,"missing reason");
    static const char *const why[]={"other","split","empty","root","index","changed"};
    _Static_assert(sizeof(why)/sizeof(*why)==RETRY_COUNT,"missing retry name");
    for (unsigned r=0;r<DBT_REASONS;r++)
        for (unsigned m=0;m<4;m++)
            for (unsigned op=0;op<=NO_OPCODE;op++)
                if (samples[r][m][op]) {
                    printf("precise %s %c%u ",reasons[r],m&2?'u':'k',m&1?64:32);
                    if (op==NO_OPCODE) printf("event");
                    else printf("%s%02x",prefixes[op>>8],op&255);
                    printf(" %" PRIu64 "\n",samples[r][m][op]);
                    if (r==DBT_EXIT) for (unsigned k=0;k<RETRY_COUNT;k++) {
                        if (!retries[m][op][k]) continue;
                        printf("retry %c%u ",m&2?'u':'k',m&1?64:32);
                        if (op==NO_OPCODE) printf("event");
                        else printf("%s%02x",prefixes[op>>8],op&255);
                        printf(" %s %" PRIu64 "\n",why[k],retries[m][op][k]);
                    }
                }
}
#endif

#if defined(PT_XNU_PROFILE) && defined(PT_NATIVE_PROBE)
// The diagnostic board drains Optics synchronously on the CPU owner.
// Keep samples thread-local so an unrelated publishing thread cannot
// inspect CPU state. No renderer queries or guest memory reads here.
extern void (*optics_frontend_stall_hook)(uint64_t);
typedef struct {
    uint64_t time, ticks, sectors;
    X86DBTStats cpu;
    unsigned commands, kicks, stage;
    uint64_t service_ns, write_ns, commit_ns, written;
    unsigned waits, switches, irqs, faults;
    uint64_t changed, refilled, kernel_pc;
    uint64_t user_pc, user_root;
    unsigned user_bits;
} FrameSample;
static _Thread_local FrameSample history[512];
static _Thread_local unsigned cursor;

static void report_gap(uint64_t gap)
{
    if (cursor<2) return;
    uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    FrameSample *end=&history[(cursor-1)%512], *start=end;
    unsigned count=1;
    for (unsigned i=2;i<=512 && i<=cursor;i++) {
        count=i;
        start=&history[(cursor-i)%512];
        if (now-start->time>=gap) break;
    }
#define DELTA(field) (end->field-start->field)
    fprintf(stderr,"frame-gap us=%" PRIu64 " sampled_us=%" PRIu64 " steps=%" PRIu64
            " user=%" PRIu64 " compat=%" PRIu64 " ticks=%" PRIu64 " compiled=%" PRIu64
            " flushes=%" PRIu64 " recovery=%" PRIu64 " exits=%" PRIu64
            " commands=%u sectors=%" PRIu64 " kicks=%u stage=%u"
            " disk_us=%" PRIu64 " write_us=%" PRIu64 " commit_us=%" PRIu64 " written=%" PRIu64
            " compile_us=%" PRIu64 " waits=%u cr3=%u irqs=%u faults=%u changed=%" PRIu64
            " refilled=%" PRIu64 "\n",
            gap/1000,DELTA(time)/1000,DELTA(cpu.instructions),DELTA(cpu.user),DELTA(cpu.compat),
            DELTA(ticks),DELTA(cpu.compiled),DELTA(cpu.flushes),DELTA(cpu.recovered),
            DELTA(cpu.exits),DELTA(commands),DELTA(sectors),DELTA(kicks),end->stage,
            DELTA(service_ns)/1000,DELTA(write_ns)/1000,DELTA(commit_ns)/1000,DELTA(written),
            DELTA(cpu.compile_ns)/1000,DELTA(waits),DELTA(switches),DELTA(irqs),DELTA(faults),
            DELTA(changed),DELTA(refilled));
#undef DELTA
    /* Use the existing dispatch boundaries so profiling never splits a block.
       Sample the starting PC of each complete interval, excluding user space. */
    fprintf(stderr,"kernel-gap us=%" PRIu64 " stage=%u intervals=%u pcs=",gap/1000,end->stage,count-1);
    for (unsigned i=count;i>1;i--) {
        uint64_t pc=history[(cursor-i)%512].kernel_pc;
        if (pc) fprintf(stderr," %" PRIx64,pc);
    }
    fputc('\n',stderr);
    // Attribute only the starting PC. Time and dispatches describe the
    // whole interval, which may include context switches or kernel work.
    if (end->stage<2) return;
    for (unsigned i=count;i>1;i--) {
        const FrameSample *a=&history[(cursor-i)%512], *b=&history[(cursor-i+1)%512];
        if (!a->user_bits || a->stage!=end->stage || b->cpu.instructions<=a->cpu.instructions) continue;
        fprintf(stderr,"user-gap stage=%u bits=%u root=%" PRIx64 " pc=%" PRIx64
                " interval_ns=%" PRIu64 " steps=%" PRIu64 " blocks=%" PRIu64 "\n",
                end->stage,a->user_bits,a->user_root,a->user_pc,b->time-a->time,
                b->cpu.instructions-a->cpu.instructions,b->cpu.blocks-a->cpu.blocks);
    }
}
#endif

// One line per benchmark milestone: host time since launch, primary CPU
// steps and guest clock, idle time skipped by the one-CPU clock, and for
// SMP each vCPU's steps, real idle sleep and idle polls that did not sleep.
static uint64_t xnu_t0_ns;
// PT_XNU_HANG_TRACE=<host seconds>: when the desktop has not appeared by
// then, sample where each vCPU executes at its slice boundaries for three
// seconds and print the busiest locations with the guest process running
// there. Offsets are those of xnu-1456.1.25 x86_64.
static _Atomic int xnu_finder_seen, xnu_hang_state;
static uint64_t xnu_hang_after_ns, xnu_hang_start_ns;
typedef struct { uint64_t rip; uint32_t pid, n; char name[17]; uint8_t mode; } HangSlot;
typedef struct { HangSlot slot[1024]; uint64_t samples, idle0, kext_rip, kext_g[16]; unsigned tick; bool dumped; } HangTrace;
static HangTrace xnu_hang[2];
static void *xnu_hang_card;

#ifdef PT_XNU_OPTICS
void pt_radeon_stats(PtRadeon *, FILE *);
#endif
// Who reads the GPU's registers during a hang: the vCPU of this thread.
static _Thread_local const X86System *xnu_probe_s;
static _Thread_local X86Memory *xnu_probe_mem;
static _Atomic unsigned xnu_probe_n;
static void xnu_hang_gpu_read(uint32_t a, uint32_t v)
{
    const X86System *s = xnu_probe_s;
    X86Memory *mem = xnu_probe_mem;
    unsigned n = atomic_fetch_add(&xnu_probe_n, 1);
    if (!s || !mem || (n >= 40 && n % 5000)) return;
    bool user = (s->segment[1] & 3) == 3;
    uint64_t base = user ? s->kernel_gs_base : s->gs_base, thread = 0, task = 0, proc = 0, rbp = s->frame.gpr[5];
    char name[17] = {0};
    if (base >= XNU_BASE && x86_peek(mem, base + 8, &thread, 8, false) && thread >= XNU_BASE &&
        x86_peek(mem, thread + 0x3d0, &task, 8, false) && task >= XNU_BASE &&
        x86_peek(mem, task + 0x2c0, &proc, 8, false) && proc >= XNU_BASE)
        x86_peek(mem, proc + 0x2bc, name, 16, false);
    char line[512];
    int k = snprintf(line, sizeof line, "GPUREAD #%u %04x=%08x %s %s rip=%#" PRIx64 " bt", n, a, v, name,
                     user ? (s->code64 ? "user64" : "user32") : "kernel", s->frame.rip);
    for (unsigned f = 0; f < 14 && k > 0 && (size_t)k < sizeof line - 24; f++) {
        uint64_t next = 0, ret = 0;
        unsigned w = s->code64 ? 8 : 4;
        if (!rbp || !x86_peek(mem, rbp, &next, w, false) || !x86_peek(mem, rbp + w, &ret, w, false)) break;
        k += snprintf(line + k, sizeof line - (size_t)k, " %#" PRIx64, ret);
        if (next <= rbp) break;
        rbp = next;
    }
    printf("%s\n", line);
}

static void xnu_hang_gpu(const char *when)
{
#ifdef PT_XNU_OPTICS
    if (!xnu_hang_card) return;
    printf("HANG GPU statistics %s\n", when);
    fflush(stdout);
    pt_radeon_stats((PtRadeon *)xnu_hang_card, stderr);
    fflush(stderr);
#else
    (void)when;
#endif
}

// Kernel backtrace of every guest thread (xnu-1456.1.25 x86_64 layout):
// allproc, proc->task 0x18, task->threads 0x48 (count 0x68), thread links
// 0x308, wait_event 0x20, continuation 0xe0, kernel_stack 0x100, state 0x110.
static void xnu_hang_threads(X86Memory *mem)
{
    uint64_t proc = 0, ksize = 0;
    if (!x86_peek(mem, UINT64_C(0xffffff80006955b0), &proc, 8, false) ||
        !x86_peek(mem, UINT64_C(0xffffff8000623618), &ksize, 8, false) || ksize > (1u << 20)) return;
    for (unsigned n = 0; proc >= XNU_BASE && n < 256; n++) {
        char name[17] = {0};
        uint32_t pid = 0, count = 0;
        uint64_t task = 0, thread = 0;
        x86_peek(mem, proc + 0x2bc, name, 16, false);
        x86_peek(mem, proc + 0x10, &pid, 4, false);
        if (x86_peek(mem, proc + 0x18, &task, 8, false) && task >= XNU_BASE &&
            x86_peek(mem, task + 0x68, &count, 4, false) && x86_peek(mem, task + 0x48, &thread, 8, false)) {
            for (unsigned t = 0; t < count && t < 96 && thread >= XNU_BASE; t++) {
                uint64_t event = 0, cont = 0, stack = 0, rbp = 0, rip = 0;
                uint32_t state = 0;
                x86_peek(mem, thread + 0x20, &event, 8, false);
                x86_peek(mem, thread + 0xe0, &cont, 8, false);
                x86_peek(mem, thread + 0x100, &stack, 8, false);
                x86_peek(mem, thread + 0x110, &state, 4, false);
                printf("THREAD %s pid=%u t=%u state=%#x event=%#" PRIx64 " cont=%#" PRIx64 " bt", name, pid, t,
                       state, event, cont);
                if (stack >= XNU_BASE && x86_peek(mem, stack + ksize - 0x38, &rbp, 8, false) &&
                    x86_peek(mem, stack + ksize - 0x10, &rip, 8, false)) {
                    printf(" %#" PRIx64, rip);
                    for (unsigned f = 0; f < 16 && rbp >= stack && rbp < stack + ksize - 16; f++) {
                        uint64_t next = 0, ret = 0;
                        if (!x86_peek(mem, rbp, &next, 8, false) || !x86_peek(mem, rbp + 8, &ret, 8, false)) break;
                        printf(" %#" PRIx64, ret);
                        if (next <= rbp) break;
                        rbp = next;
                    }
                }
                fputc(10, stdout);
                if (!x86_peek(mem, thread + 0x308, &thread, 8, false)) break;
            }
        }
        if (!x86_peek(mem, proc, &proc, 8, false)) break;
    }
    fflush(stdout);
}

// PT_XNU_HANG_SHOT=<file>: the guest screen as a PPM.
static void xnu_hang_shot(const X86Memory *mem)
{
#ifdef PT_XNU_PRIMARY
    const char *shot = getenv("PT_XNU_HANG_SHOT");
    FILE *f = shot ? fopen(shot, "wb") : NULL;
    if (!f) return;
    fprintf(f, "P6 %u %u 255\n", (unsigned)XNU_FB_WIDTH, (unsigned)XNU_FB_HEIGHT);
    const uint8_t *px = mem->ram + X86_VIDEO_BASE;
    for (size_t i = 0; i < (size_t)XNU_FB_WIDTH * XNU_FB_HEIGHT; i++) {
        fputc(px[4 * i + 2], f);
        fputc(px[4 * i + 1], f);
        fputc(px[4 * i], f);
    }
    fclose(f);
#else
    (void)mem;
#endif
}

static HangSlot xnu_location(X86Memory *mem, const X86System *s, uint64_t *thread_id)
{
    bool user = (s->segment[1] & 3) == 3;
    uint64_t base = user ? s->kernel_gs_base : s->gs_base, thread = 0, task = 0, proc = 0;
    HangSlot k = { .rip = s->frame.rip, .mode = (uint8_t)(s->code64 + 2 * user) };
    if (base >= XNU_BASE && x86_peek(mem, base + 8, &thread, 8, false) && thread >= XNU_BASE &&
        x86_peek(mem, thread + 0x3d0, &task, 8, false) && task >= XNU_BASE &&
        x86_peek(mem, task + 0x2c0, &proc, 8, false) && proc >= XNU_BASE) {
        if (thread_id) *thread_id=thread;
        else x86_peek(mem, proc + 0x2bc, k.name, 16, false);
        x86_peek(mem, proc + 0x10, &k.pid, 4, false);
    }
    return k;
}

#if defined(PT_XNU_PROFILE) && defined(PT_NATIVE_PROBE) && defined(PT_XNU_AUDIO)
// One producer per CPU. Publish only the window epoch, then drain samples
// after joining the AP. No file I/O or cross-CPU register inspection here.
typedef struct {
    uint64_t us, pc, thread, sectors;
    uint32_t pid;
    uint8_t mode;
} ScenePC;
enum { SCENE_LIMIT=150000 };
static struct {
    ScenePC *samples;
    unsigned count;
    uint64_t next;
} scene_cpu[2];
static _Atomic uint64_t scene_epoch;

static inline void scene_sample(unsigned cpu, X86Memory *mem, const X86System *s)
{
    if (!scene_cpu[cpu].samples || scene_cpu[cpu].count==SCENE_LIMIT) return;
    uint64_t epoch=atomic_load_explicit(&scene_epoch,memory_order_relaxed);
    if (!epoch) return;
    uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now<scene_cpu[cpu].next || now<epoch) return;
    scene_cpu[cpu].next=now+1000000;
    uint64_t thread=0, sectors=UINT64_MAX;
    HangSlot loc=xnu_location(mem,s,&thread);
    // Never wait behind a disk operation to measure its progress.
    if (s->bus && (!s->smp || os_unfair_lock_trylock(&s->smp->platform_lock))) {
        sectors=((SnowAHCI *)s->bus)->read_sectors;
        if (s->smp) os_unfair_lock_unlock(&s->smp->platform_lock);
    }
    scene_cpu[cpu].samples[scene_cpu[cpu].count++]=(ScenePC){
        (now-epoch)/1000,loc.rip,thread,sectors,loc.pid,loc.mode};
}

static void scene_finish(void)
{
    for (unsigned cpu=0;cpu<2;cpu++) {
        for (unsigned i=0;i<scene_cpu[cpu].count;i++) {
            ScenePC p=scene_cpu[cpu].samples[i];
            printf("scene-pc cpu=%u us=%" PRIu64 " pid=%u mode=%u pc=%" PRIx64
                   " thread=%" PRIx64 " sectors=%" PRIu64 "\n",
                   cpu,p.us,p.pid,p.mode,p.pc,p.thread,p.sectors);
        }
        if (scene_cpu[cpu].count==SCENE_LIMIT) printf("scene-pc truncated cpu=%u\n",cpu);
        free(scene_cpu[cpu].samples);
    }
}
#else
#define scene_sample(cpu,mem,s) ((void)0)
#endif

static void xnu_hang_sample(unsigned cpu, X86Memory *mem, const X86System *s)
{
    HangTrace *t = &xnu_hang[cpu & 1];
    if (!xnu_hang_after_ns || t->dumped) return;
    int st = atomic_load_explicit(&xnu_hang_state, memory_order_relaxed);
    if (!st) {
        if (++t->tick & 255) return;
        // PT_XNU_HANG_FORCE: dump a healthy desktop too, for comparison.
        if (atomic_load_explicit(&xnu_finder_seen, memory_order_relaxed) && !getenv("PT_XNU_HANG_FORCE")) { t->dumped = true; return; }
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (now - xnu_t0_ns < xnu_hang_after_ns) return;
        int zero = 0;
        if (atomic_compare_exchange_strong(&xnu_hang_state, &zero, 1)) xnu_hang_start_ns = now;
        return;
    }
    xnu_probe_s = s;
    xnu_probe_mem = mem;
    if (!t->samples) {
        xnu_gpu_read_probe = xnu_hang_gpu_read;
        t->idle0 = s->idle_waits;
        if (!cpu) xnu_hang_gpu("at start");
    }
    bool user = (s->segment[1] & 3) == 3;
    HangSlot k=xnu_location(mem,s,NULL);
    t->samples++;
    // A driver loop: keep the last registers seen in loaded-extension code.
    if (!user && k.rip >= UINT64_C(0xffffff7f80000000) && k.rip < XNU_BASE) {
        t->kext_rip = k.rip;
        memcpy(t->kext_g, s->frame.gpr, sizeof t->kext_g);
    }
    for (unsigned h = (unsigned)((k.rip * 0x9e3779b97f4a7c15ull) >> 54), j = 0; j < 1024; j++, h = (h + 1) & 1023) {
        HangSlot *e = &t->slot[h];
        if (e->n && (e->rip != k.rip || e->pid != k.pid)) continue;
        if (!e->n) *e = k;
        e->n++;
        break;
    }
    if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - xnu_hang_start_ns < 3000000000ull) return;
    t->dumped = true;
    printf("HANG cpu%u: %" PRIu64 " slice samples in 3 s, idle waits %u, now %s pid=%u rip=%#" PRIx64 "\n",
           cpu, t->samples, (unsigned)(s->idle_waits - t->idle0), k.name, k.pid, k.rip);
    for (unsigned r = 0; r < 24; r++) {
        HangSlot *best = NULL;
        for (unsigned j = 0; j < 1024; j++)
            if (t->slot[j].n && (!best || t->slot[j].n > best->n)) best = &t->slot[j];
        if (!best) break;
        printf("HANG cpu%u %7u %s pid=%u %s rip=%#" PRIx64 "\n", cpu, best->n, best->name[0] ? best->name : "?",
               best->pid, best->mode == 3 ? "user64" : best->mode == 2 ? "user32" : "kernel", best->rip);
        best->n = 0;
    }
    if (t->kext_rip) {
        printf("HANG cpu%u extension rip=%#" PRIx64 " g", cpu, t->kext_rip);
        for (unsigned r = 0; r < 16; r++) printf(" %" PRIx64, t->kext_g[r]);
        fputc(10, stdout);
        // Return addresses by frame pointer.
        uint64_t rbp = t->kext_g[5];
        printf("HANG cpu%u extension bt %#" PRIx64, cpu, t->kext_rip);
        for (unsigned f = 0; f < 12; f++) {
            uint64_t next = 0, ret = 0;
            if (rbp < XNU_BASE || !x86_peek(mem, rbp, &next, 8, false) || !x86_peek(mem, rbp + 8, &ret, 8, false)) break;
            printf(" %#" PRIx64, ret);
            if (next <= rbp) break;
            rbp = next;
        }
        fputc(10, stdout);
    }
    if (!cpu) {
        xnu_hang_gpu("after 3 s");
        xnu_hang_threads(mem);
        xnu_hang_shot(mem);
    }
    fflush(stdout);
}

static void xnu_hvf_report(const X86DBT *dbt, unsigned cpu)
{
    uint64_t v[11], top[16], totals[11] = {0};
    unsigned n = x86_dbt_hvf_stops(dbt, top, 16, totals);
    if (totals[0] || totals[1] || totals[2]) {
        printf("HVF cpu%u returns: untranslated=%" PRIu64 " budget=%" PRIu64 " fp_state=%" PRIu64 "; opcodes",
               cpu, totals[0], totals[1], totals[2]);
        for (unsigned j = 0; j < n; j++)
            printf(" %02x %02x:%" PRIu64, (unsigned)(top[j] & 255), (unsigned)((top[j] >> 8) & 255), top[j] >> 16);
        fputc(10, stdout);
        printf("HVF cpu%u refused writes: own=%" PRIu64 " peer_code=%" PRIu64 " peer_pt=%" PRIu64
               " monitored=%" PRIu64 "; pages", cpu, totals[3], totals[4], totals[5], totals[6]);
        for (unsigned j = 7; j < 11; j++)
            if (totals[j] >> 32) printf(" %#" PRIx64 "000:%" PRIu64, totals[j] & 0xffffffffu, totals[j] >> 32);
        fputc(10, stdout);
    }
    if (totals[0] || totals[1] || totals[2]) {
        uint64_t lh[65];
        x86_dbt_hvf_limit_hist(dbt, lh);
        printf("HVF cpu%u slice limit log2 (calls/budget stops):", cpu);
        for (unsigned j = 0; j < 32; j++)
            if (lh[j] || lh[32 + j]) printf(" %u:%" PRIu64 "/%" PRIu64, j, lh[j], lh[32 + j]);
        printf("; budget stops with nothing run=%" PRIu64 "\n", lh[64]);
        uint64_t cs[16];
        x86_dbt_compile_stats(dbt, cs);
        printf("HVF cpu%u compiles: stale_linked=%" PRIu64 " changed=%" PRIu64 " new=%" PRIu64 "; slot code clears: new_slot=%" PRIu64
               " dirty_slot=%" PRIu64 " all=%" PRIu64 "; whole flushes=%" PRIu64 "; bank flushes: entry=%" PRIu64 " mid=%" PRIu64
               " code_write=%" PRIu64 " code_pt=%" PRIu64 " data_pt=%" PRIu64 "\n", cpu, cs[1], cs[2], cs[3], cs[4], cs[5],
               cs[6], cs[7], cs[8], cs[9], cs[10], cs[11], cs[12]);
    }
    if (!x86_dbt_hvf_smp_stats(dbt, v)) return;
    uint64_t x[12];
    x86_dbt_xflush_stats(dbt, x);
    printf("SMP cpu%u peer code writes: whole_cache=%" PRIu64 " bank_requests=%" PRIu64 " applied_entry=%" PRIu64
           " applied_mid=%" PRIu64 "; pages", cpu, x[0], x[1], x[2], x[3]);
    for (unsigned j = 0; j < 4; j++)
        if (x[5 + 2 * j] >> 8)
            printf(" %#" PRIx64 "000:%" PRIu64 "(role=%" PRIx64 "%s)", x[4 + 2 * j], x[5 + 2 * j] >> 8,
                   x[5 + 2 * j] & 15, (x[5 + 2 * j] & 16) ? ",page" : "");
    fputc(10, stdout);
    printf("HVF cpu%u steps=%" PRIu64 " entries=%" PRIu64 " filled=%" PRIu64 " abort_exits=%" PRIu64
           " flushes=%" PRIu64 " tso=%" PRIu64 " peer_pt_flushes=%" PRIu64 " quiesces=%" PRIu64
           " quiesce_timeouts=%" PRIu64 " reclaims=%" PRIu64 " inline_tsc=%" PRIu64 "\n",
           cpu, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10]);
}

static const X86DBT *xnu_main_dbt;
static void xnu_milestone(const char *name, const X86System *s, uint64_t steps)
{
    if (xnu_main_dbt) {
        uint64_t cs[16], fs[16];
        x86_dbt_compile_stats(xnu_main_dbt, cs);
        x86_dbt_flush_sites(xnu_main_dbt, fs);
        printf("compile-state %s compiled=%" PRIu64 " compile_ms=%" PRIu64 " hvf_stale=%" PRIu64 " hvf_new=%" PRIu64
               " slot_clears=%" PRIu64 "/%" PRIu64 "/%" PRIu64 " whole=%" PRIu64 " bank=%" PRIu64 "/%" PRIu64 "/%" PRIu64
               "/%" PRIu64 "/%" PRIu64 " pt_line=%" PRIu64 " pt_plain=%" PRIu64 " whole-by-line", name, cs[0], cs[13] / 1000000u,
               cs[1], cs[3], cs[4], cs[5], cs[6], cs[7], cs[8], cs[9], cs[10], cs[11], cs[12], cs[14], cs[15]);
        for (unsigned k = 0; k < 16; k++)
            if (fs[k]) printf(" %u:%" PRIu64, (unsigned)(fs[k] & 0xffff), fs[k] >> 16);
        uint64_t st[3];
        x86_dbt_step_stats(xnu_main_dbt, st);
        printf(" precise-steps whole=%" PRIu64 " targeted=%" PRIu64 " pages=%" PRIu64 "\n", st[0], st[1], st[2]);
    }
    uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    printf("milestone %s host_ms=%" PRIu64 " cpu0_steps=%" PRIu64 " guest_ms=%" PRIu64
           " idle_skipped_guest_ms=%" PRIu64 " idle_waits=%u",
           name,(now-xnu_t0_ns)/1000000u,steps,s->ticks/2000000u,
           x86_idle_skipped_ticks/2000000u,s->idle_waits);
    if (s->smp) {
        printf(" warps=%" PRIu64 " warped_guest_ms=%" PRIu64,s->smp->warps,s->smp->warped_ticks/2000000u);
        for (unsigned c=0;c<s->smp->ncpu;c++) {
            const X86SMPVCPU *v=&s->smp->vcpu[c];
            printf(" cpu%u_idle_ms=%" PRIu64 " cpu%u_sleeps=%" PRIu64 " cpu%u_spins=%" PRIu64,
                   c,__atomic_load_n(&v->idle_ns,__ATOMIC_RELAXED)/1000000u,
                   c,__atomic_load_n(&v->idle_sleeps,__ATOMIC_RELAXED),
                   c,__atomic_load_n(&v->idle_spins,__ATOMIC_RELAXED));
            if (c) printf(" cpu%u_steps=%" PRIu64,c,__atomic_load_n(&v->steps,__ATOMIC_RELAXED));
        }
    }
    putchar(10);
}

static inline void smp_service_devices(X86SMP *smp, SnowBoard *board)
{
    if (!smp || !board) return;
    uint64_t now = x86_smp_now_ticks(smp);
    uint64_t prev = __atomic_load_n(&smp->last_service_ticks, __ATOMIC_RELAXED);
    if (now < prev + 1000000ull) return; // service Optics/VBLANK/OHCI every 0.5 ms
#ifdef PT_XNU_PROFILE
    uint64_t wait_start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#endif
    os_unfair_lock_lock(&smp->platform_lock);
    // A synchronous disk commit can hold this lock across many USB frames.
    // Sample again after acquiring it, even if no peer serviced the devices.
    // Use the time of service for both VBLANK and the OHCI catch-up loop.
    uint64_t acquired=x86_smp_now_ticks(smp);
#ifdef PT_XNU_PROFILE
    uint64_t waited=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-wait_start;
    if (waited>smp->max_service_wait) smp->max_service_wait=waited;
#endif
    now=acquired;
    prev = __atomic_load_n(&smp->last_service_ticks, __ATOMIC_RELAXED);
    if (now < prev + 1000000ull) {
        os_unfair_lock_unlock(&smp->platform_lock);
        return;
    }
    __atomic_store_n(&smp->last_service_ticks, now, __ATOMIC_RELAXED);
#ifdef PT_XNU_PROFILE
    if (pt_ohci_needs_clock(&board->ohci) && now>board->next_frame) {
        uint64_t late=now-board->next_frame;
        if (late>smp->max_usb_late) smp->max_usb_late=late;
        if (late>=UINT64_C(64000000)) smp->usb_backlogs++;
    }
#endif
    snow_ahci_poll(&board->sata,false);
    snow_usb_tick(board, now);
    // Bound idle warps so USB frames and isochronous audio are not skipped.
    __atomic_store_n(&smp->device_next_ticks,
                     pt_ohci_needs_clock(&board->ohci) ? board->next_frame : 0, __ATOMIC_RELEASE);
    os_unfair_lock_unlock(&smp->platform_lock);
}

static void report_panic(X86Memory *mem, X86System *s)
{
    char reason[200]={0};
    uint64_t caller=0;
    x86_peek(mem,s->frame.gpr[4],&caller,sizeof caller,false);
    for (unsigned k=0;s->frame.gpr[7]>=XNU_BASE && k<sizeof(reason)-1;k++)
        if (!x86_peek(mem,s->frame.gpr[7]+k,reason+k,1,false) ||
            reason[k]<32 || reason[k]>126) { reason[k]=0; break; }
    fprintf(stderr,"Guest panic format: %s cpu=%u caller=%#" PRIx64 " ticks=%" PRIu64 "\n",
            reason,s->apic_id,caller,s->ticks);
    uint64_t bp=s->frame.gpr[5],pair[2];
    for (unsigned i=0;i<8 && bp>=XNU_BASE && !(bp&7);i++) {
        if (!x86_peek(mem,bp,pair,sizeof pair,false) || pair[1]<XNU_BASE) break;
        fprintf(stderr,"Guest panic frame %u: %#" PRIx64 "\n",i,pair[1]);
        if (pair[0]<=bp || pair[0]-bp>65536) break;
        bp=pair[0];
    }
}

#if defined(PT_NATIVE_PROBE) && defined(PT_XNU_PROFILE) && defined(PT_XNU_AUDIO)
// Sample at the same boundaries as the Halo time window, on the device
// owner. The callback only updates the existing lock-free PCM counters.
static void audio_checkpoint(SnowAudio *a,const char *phase)
{
    if (!a->host) return;
    PtPcm *p=&a->pcm;
    printf("Audio priming %s frames=%" PRIu64 "\n",phase,atomic_load(&p->priming_frames));
    if (a->adaptive) printf("Audio adjustment %s expanded=%" PRIu64 " compressed=%" PRIu64 " buffered=%u\n",
                            phase,a->expanded,a->compressed,a->buffered);
    printf("CoreAudio %s host_us=%" PRIu64 " produced=%u nonzero=%u queued=%u"
           " rendered=%" PRIu64 " callbacks=%" PRIu64 " dropped=%" PRIu64
           " underruns=%" PRIu64 " missing=%" PRIu64 "\n",
           phase,clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000,a->samples,a->audible,
           pt_pcm_queued(p),atomic_load(&p->frames),atomic_load(&p->callbacks),
           atomic_load(&p->dropped),atomic_load(&p->underruns),atomic_load(&p->missing_frames));
}
#endif

static int run(X86Memory *mem, X86System *s, bool check, bool desktop, SnowAHCI *board, X86DBT *dbt, uint64_t *steps,
               const char *disk_path, bool resumed, uint64_t resumed_user_steps)
{
    bool seen[sizeof(symbols)/sizeof(*symbols)] = {0};
    bool kext = resumed, retry = false;
    uint64_t fault_pc = 0, user_steps = resumed ? resumed_user_steps : 0;
    // Filter trace points cheaply. Always compare the full address on a hit.
    // One-shot checkpoints can share a low address with another symbol.
    // Count them so retiring one cannot hide any remaining checkpoint.
    _Static_assert(sizeof(symbols)/sizeof(*symbols)<=UINT8_MAX,"watch counter overflow");
    uint8_t watch[65536] = {0};
    for (unsigned j = 0; symbols[j].name; j++) {
        if (check && j <= (board ? SPAWN : TIMER) && !symbols[j].address) {
            fprintf(stderr, "Missing checkpoint symbol %s\n", symbols[j].name);
            return 1;
        }
        if (resumed && j != PANIC && j != OUTPUT && !(board && (j == EXEC || j == SPAWN))) {
            seen[j] = true;
            continue;
        }
        if (symbols[j].address) watch[(uint16_t)symbols[j].address]++;
    }
    if (resumed && dbt) x86_dbt_set_watch_regions(dbt, false);
#ifdef PT_XNU_OPTICS
    if (board) xnu_hang_card = ((SnowBoard *)board)->gpu.card;
#endif
    xnu_main_dbt = dbt;
    const char *save_snap = board ? getenv("PT_XNU_SAVE_SNAPSHOT") : NULL;
    bool snap_saved = false;
    printf(resumed ? "XNU warm snapshot resume %#" PRIx64 "\n" : "XNU protected entry %#" PRIx64 "\n", s->frame.rip);
    uint64_t limit = board ? UINT64_C(25000000000) : UINT64_C(4000000000);
#ifdef PT_XNU_OPTICS
    // Allow extra driver initialization before applying the same display gate.
    if (desktop) limit=UINT64_C(32000000000);
#endif
#ifdef PT_XNU_WINDOW
    if (!desktop && !check) limit=UINT64_MAX;
#endif
#ifdef PT_XNU_PROFILE
#ifdef PT_SNOW_MEDIA
    const char *test_media=getenv("PT_XNU_TEST_MEDIA");
    int test_media_stage=0;
    if (test_media) limit=UINT64_MAX;
#endif
#ifdef PT_XNU_PROFILE
    uint64_t test_stall_ns=getenv("PT_XNU_TEST_STALL_MS") ? strtoull(getenv("PT_XNU_TEST_STALL_MS"),NULL,10)*1000000u : 0;
    // Start once the second processor is up and the desktop is loading.
    uint64_t test_stall_next=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)+UINT64_C(8000000000);
#endif
    uint64_t test_reset_ns=getenv("PT_XNU_TEST_RESET") && !getenv("PT_XNU_RESTARTS") ?
        strtoull(getenv("PT_XNU_TEST_RESET"),NULL,10)*1000000000ull : 0;
#endif
#ifdef PT_NATIVE_PROBE
    Probe probe={.shutdown=getenv("PT_XNU_CHECK_SHUTDOWN")!=NULL};
    // PT_XNU_CHECK_RESTART=1: after the guest check, restart from the guest
    // and require the same check to pass again in the restarted machine.
    probe.restart=getenv("PT_XNU_CHECK_RESTART") && !getenv("PT_XNU_RESTARTS");
    probe.halo=desktop && !board->probe_disk && getenv("PT_XNU_CHECK_HALO")!=NULL;
    probe.timedemo=probe.halo && getenv("PT_XNU_TIMEDEMO")!=NULL;
#ifdef PT_XNU_PROFILE
    bool timing=probe.timedemo && dbt && getenv("PT_XNU_FRAME_PROFILE");
#ifdef PT_XNU_AUDIO
    const char *av=getenv("PT_XNU_AV_TRACE");
    bool trace_av=probe.timedemo && av && !strcmp(av,"1");
    uint64_t next_av=0;
#endif
    const char *window=getenv("PT_XNU_HALO_SECONDS");
    if (window && probe.halo) {
        char *end;
        unsigned long seconds=strtoul(window,&end,10);
        if (!timing || *end || !seconds || seconds>300) {
            fputs("Halo measurement requires timedemo, frame profiling and 1–300 seconds\n",stderr);
            return 1;
        }
        probe.measure_seconds=(unsigned)seconds;
    }
    cursor=0;
    if (timing) optics_frontend_stall_hook=report_gap;
#endif
    if (desktop && (board->probe_disk || probe.halo)) limit=UINT64_C(64000000000);
#ifdef PT_XNU_PROFILE
    if (probe.measure_seconds) limit+=probe.measure_seconds*UINT64_C(3000000000);
#endif
    if (resumed && desktop && board && (board->probe_disk || probe.halo)) {
        if (xnu_desktop_processes(mem,symbols[ALLPROC].address,
                                  symbols[PROC_NAME].address,symbols[PROC_PID].address))
            puts("PASS Finder, Dock, WindowServer, loginwindow, SystemUIServer and color framebuffer after warm snapshot resume");
        probe.next=probe_clock(s->ticks)+2000000000ull;
        if (getenv("PT_XNU_CHECK_POINTER")) {
            probe.click=1;
            probe.deadline=probe.next+20000000000ull;
        }
    }
#endif
#if defined(PT_XNU_WINDOW) && defined(PT_XNU_PRIMARY)
    uint64_t next_present=0;
#endif
    unsigned colorful=0;
#ifdef PT_NATIVE_PROBE
    uint64_t last_probe_ticks=0;
    uint64_t launch_fail_ns=0;
#endif
    uint64_t last_desk_ticks=0;
    for (uint64_t i = 0; i < limit; ++i) {
        if (s->smp) {
            x86_smp_beat(s->smp,0,true);
#ifdef PT_XNU_PROFILE
            // PT_XNU_TEST_STALL_MS: stop this processor's host thread for that
            // long about once a second, as a slow device operation would.
            if (test_stall_ns && !(i&0xfff)) {
                uint64_t t=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                if (t>=test_stall_next) {
                    test_stall_next=t+1000000000u+test_stall_ns;
                    struct timespec nap={(time_t)(test_stall_ns/1000000000u),(long)(test_stall_ns%1000000000u)};
                    // PT_XNU_TEST_STALL_LOCK=1: under the platform lock, so
                    // that the other processor queues for it.
                    bool locked=getenv("PT_XNU_TEST_STALL_LOCK")!=NULL;
                    if (locked) os_unfair_lock_lock(&s->smp->platform_lock);
                    nanosleep(&nap,NULL);
                    if (locked) os_unfair_lock_unlock(&s->smp->platform_lock);
                }
            }
#endif
        }
#ifdef PT_XNU_WINDOW
        snow_pause_point(s->smp);
        if (board && !(i & 0xfffff)) {
#ifdef PT_XNU_PRIMARY
            // Keep expensive GPU readback below the panel refresh rate.
            uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            if (now>=next_present && !pt_xnu_frame_pending()) {
                next_present=now+16666667;
                SnowGPU *g=&((SnowBoard *)board)->gpu;
                if (s->smp) os_unfair_lock_lock(&s->smp->platform_lock);
                bool refresh=!s->smp || snow_refresh_ready(g);
                if (refresh) snow_scan(g,mem->ram+X86_VIDEO_BASE);
                if (s->smp) os_unfair_lock_unlock(&s->smp->platform_lock);
                if (refresh) pt_xnu_cursor(g->cursor_shown);
                // A zero width still checks window closure without queuing pixels.
                if (!pt_xnu_present(mem->ram+X86_VIDEO_BASE,i,refresh ? g->scan_width : 0,g->scan_height)) return 5;
            }
#else
            if (!pt_xnu_present(mem->ram+X86_VIDEO_BASE,i,XNU_FB_WIDTH,XNU_FB_HEIGHT)) return 5;
#endif
        }
#endif
        if (s->smp && board) {
            smp_service_devices(s->smp, (SnowBoard *)board);
        } else if (board && s->ticks>=((SnowBoard *)board)->next_frame) {
            snow_usb_tick((SnowBoard *)board,s->ticks);
        }
        if (s->smp && __atomic_load_n(&s->smp->stop,__ATOMIC_ACQUIRE)) return 7;
#ifdef PT_NATIVE_PROBE
        if (desktop && board->probe_disk && !user_steps && i>UINT64_C(6500000000)) {
            puts("Probe disk attached but no root mounted");
            return 3;
        }
#ifdef PT_XNU_PROFILE
        if (timing && !(i&0xfffff)) {
            unsigned stage=!probe.next ? 0 : !probe.pid ? 1 : probe.stage+2;
            history[cursor++%512]=(FrameSample){clock_gettime_nsec_np(CLOCK_UPTIME_RAW),
                s->ticks,board->read_sectors,x86_dbt_stats(dbt),board->commands,
                ((SnowBoard *)board)->gpu.kicks,stage,board->service_ns,board->write_ns,
                board->commit_ns,board->written_sectors,s->idle_waits,s->cr3_writes,
                s->interrupts,s->page_faults,x86_changed,x86_refilled,
                s->code64 && !(s->segment[1]&3) && s->frame.rip>=XNU_BASE ? s->frame.rip : 0,
                s->frame.rip,mem->cr3,(s->segment[1]&3)==3 ? (s->code64 ? 64u : 32u) : 0u};
        }
#endif
        if (probe.next && !launch_fail_ns && (!(i&0xfffff) || (s->smp && s->ticks>=last_probe_ticks+20000000ull))) {
            last_probe_ticks=s->ticks;
            if (s->smp) os_unfair_lock_lock(&s->smp->platform_lock);
            uint32_t was_pid=probe.pid;
            unsigned was_stage=probe.stage;
#ifdef PT_XNU_PROFILE
            uint64_t was_window=probe.next_ns;
#endif
            int done=probe_tick(&probe,(SnowBoard *)board,s->ticks,mem->ram+X86_VIDEO_BASE,i,dbt);
#if defined(PT_XNU_PROFILE) && defined(PT_XNU_AUDIO)
            if (probe.halo && !was_window && probe.next_ns)
                audio_checkpoint(&((SnowBoard *)board)->audio,"ready");
            // Sample guest USB input before adaptation and host consumption
            // against the same clock as the graphics probe. Never log on
            // the CoreAudio thread or sample outside the platform lock.
            if (trace_av && probe.next_ns) {
                if (!was_window || done)
                    atomic_store_explicit(&scene_epoch,done ? 0 : probe.start_ns,memory_order_relaxed);
                uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                if (now>=next_av || done) {
                    SnowBoard *b=(SnowBoard *)board;
                    SnowAudio *a=&b->audio;
                    OpticsFrontendStats gpu={0};
                    optics_frontend_stats(b->gpu.card,&gpu);
                    X86DBTStats cpu=x86_dbt_stats(dbt);
                    uint64_t peer=s->smp && s->smp->ncpu>1 ?
                        __atomic_load_n(&s->smp->vcpu[1].steps,__ATOMIC_RELAXED) : 0;
                    printf("halo-work us=%" PRIu64 " cpu0=%" PRIu64 " cpu1=%" PRIu64
                           " user0=%" PRIu64 " compat0=%" PRIu64 " compile0_us=%" PRIu64
                           " priming=%" PRIu64 " starts=%u latency=%u\n",
                           (now-probe.start_ns)/1000,i,peer,cpu.user,cpu.compat,cpu.compile_ns/1000,
                           atomic_load(&a->pcm.priming_frames),a->starts,atomic_load(&a->pcm.latency));
                    printf("halo-av us=%" PRIu64 " frames=%" PRIu64 " draws=%" PRIu64
                           " sectors=%" PRIu64 " disk_us=%" PRIu64 " input=%u nonzero=%u"
                           " rendered=%" PRIu64 " missing=%" PRIu64 " active=%u\n",
                           (now-probe.start_ns)/1000,gpu.frames-probe.frames,gpu.draws-probe.draws,
                           board->read_sectors,board->service_ns/1000,a->samples,a->audible,
                           atomic_load(&a->pcm.frames),atomic_load(&a->pcm.missing_frames),a->alt);
                    next_av=now+20000000ull;
                }
            }
            if (probe.halo && done)
                audio_checkpoint(&((SnowBoard *)board)->audio,"done");
#endif
            if (s->smp) os_unfair_lock_unlock(&s->smp->platform_lock);
            if (probe.halo) {
                if (!was_pid && probe.pid) xnu_milestone("halo-process",s,i);
                if (was_stage!=probe.stage && probe.stage==1) xnu_milestone("timedemo-selected",s,i);
                if (was_stage!=probe.stage && probe.stage==2) xnu_milestone("timedemo-confirmed",s,i);
#ifdef PT_XNU_PROFILE
                if (!was_window && probe.next_ns) xnu_milestone("halo-ready",s,i);
#endif
                if (done) xnu_milestone("halo-done",s,i);
            }
            // PT_XNU_HANG_TRACE: a game that never showed its settings sheet
            // gets the three-second sample, thread list and screenshot
            // before the run ends.
            if (done==2 && s->smp && probe.halo && xnu_hang_after_ns && !launch_fail_ns) {
                memset(xnu_hang,0,sizeof xnu_hang);
                xnu_hang_start_ns=launch_fail_ns=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                atomic_store(&xnu_hang_state,1);
                puts("HANG launch failure, sampling both CPUs");
            } else if (done) return done==1 ? 0 : 6;
        }
#endif
        unsigned writes = s->cr3_writes, waits = s->idle_waits;
        bool wide = s->code64, user = (s->segment[1]&3) == 3;
        uint64_t pc = s->frame.rip;
        unsigned hpet = s->hpet_accesses;
        unsigned faults = s->page_faults, interrupts = s->interrupts;
        if (watch[(uint16_t)pc]) for (unsigned j = 0; symbols[j].name; j++) {
            if (!symbols[j].address || pc != symbols[j].address) continue;
            if (board && !user && (j == EXEC || j == SPAWN))
                trace_request(mem,s->frame.gpr[6],j == SPAWN,i);
            if (j == OUTPUT) {
                console(s->frame.gpr[7]);
            } else if (!seen[j]) {
                seen[j] = true;
                // Console output and executable requests are recurring.
                // Only remove stops. Existing blocks may end early but
                // cannot have compiled past a newly added checkpoint.
                if (j!=PANIC && !(board && (j==EXEC || j==SPAWN)))
                    watch[(uint16_t)pc]--;
                printf("%9" PRIu64 "  %#" PRIx64 "  %s\n", i, pc, symbols[j].name);
                if (j == PANIC) {
                    report_panic(mem,s);
                    return 4;
                }
            }
        }
        unsigned commands = board ? board->commands : 0;
        unsigned native=0;
        scene_sample(0,mem,s);
        if (s->smp) xnu_hang_sample(0, mem, s);
#ifdef PT_XNU_PROFILE
        // PT_XNU_TEST_RESET=<host seconds>: one host reset, as the viewer's
        // Restart command would request, for tests without a person.
#ifdef PT_SNOW_MEDIA
        // PT_XNU_TEST_MEDIA=<image>: insert at 30 host seconds, eject (as
        // the guest allows) at 60, to exercise hot-plug without a window.
        if (test_media && !(i&0xffff)) {
            uint64_t at=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-xnu_t0_ns;
            if (test_media_stage==0 && at>=UINT64_C(30000000000)) {
                int kind=pt_block_media(test_media);
                printf("Test media insert kind=%d result=%d\n",kind,snow_media_insert(xnu_media,test_media,kind==PT_MEDIA_OPTICAL));
                test_media_stage=1;
            } else if (test_media_stage==1 && at>=UINT64_C(60000000000)) {
                int e=snow_media_eject(xnu_media,false);
                printf("Test media eject result=%d%s\n",e,e==EPERM ? " (guest holds it, forcing)" : "");
                if (e==EPERM) snow_media_eject(xnu_media,true);
                test_media_stage=2;
            } else if (test_media_stage==2 && at>=(getenv("PT_XNU_TEST_SECONDS") ? strtoull(getenv("PT_XNU_TEST_SECONDS"),NULL,10) : 75)*UINT64_C(1000000000)) {
                puts("Test media finished");
                return 0;
            }
        }
#endif
        if (test_reset_ns && !(i&0xffff) && clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-xnu_t0_ns>=test_reset_ns) {
            test_reset_ns=0;
            atomic_store(&xnu_host_reset,true);
        }
#endif
#ifdef PT_NATIVE_PROBE
        if (launch_fail_ns) {
            uint64_t waited=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-launch_fail_ns;
            if ((xnu_hang[0].dumped && (xnu_hang[1].dumped || waited>4000000000ull)) || waited>6000000000ull) {
                if (!xnu_hang[0].dumped) { xnu_hang_threads(mem); xnu_hang_shot(mem); }
                return 6;
            }
        }
#endif
        if (dbt) {
            // Preserve the viewer, USB and process sampling boundaries.
            uint64_t budget=0x100000-(i&0xfffff);
            if (budget>limit-i) budget=limit-i;
            if (board && !s->smp) {
                uint64_t next=((SnowBoard *)board)->next_frame;
                if (next<=s->ticks) budget=0;
                else if (budget>next-s->ticks) budget=next-s->ticks;
            }
            // Checkpoint reports must observe exactly the first retired
            // instruction even when a block compiles on its first visit.
            bool first_extension=!kext && seen[KEXT_START] && pc>=XNU_BASE-0x80000000 && pc<XNU_BASE;
            if (!(i&0x7ffffff) || (user && !user_steps) || first_extension ||
                (check && board && seen[SPAWN] && seen[SYSCALL] && seen[MOUNT] && seen[INIT]) ||
                (check && !board && seen[TIMER] && (kext || pc<XNU_BASE)))
                budget=1;
            native=x86_dbt_dispatch(dbt,mem,s,(unsigned)budget,user ? NULL : watch);
            if (board && board->commands!=commands && !board->ram_written) x86_dbt_flush(dbt);
        }
#ifdef PT_XNU_PROFILE
        unsigned opcode=NO_OPCODE, mode=s->code64 + 2*((s->segment[1]&3)==3);
        s->profile_opcode=&opcode;
        if (!native && dbt && getenv("PT_XNU_TRACE_MISSES")) {
            // Opt-in local diagnostics. Sample prefixes and ModRM once
            // per encoding without writing guest registers or operands.
            static uint8_t reported[DBT_REASONS][4][512][256];
            uint8_t bytes[15];
            unsigned len=0,op=0;
            for (;len<sizeof bytes;len++) {
                if (!x86_peek(mem,pc+len,bytes+len,1,user)) break;
                unsigned byte=bytes[len];
                if (byte==0x66 || byte==0x67 || byte==0x2e || byte==0x65 ||
                    byte==0xf2 || byte==0xf3 || byte==0xf0 || (s->code64 && (byte&0xf0)==0x40)) continue;
                op=byte;
                if (op==15 && len+1<sizeof bytes && x86_peek(mem,pc+len+1,bytes+len+1,1,user))
                    op=256+bytes[++len];
                len++;
                break;
            }
            unsigned mod=0;
            if (len<sizeof bytes && (op>=256 || (op>=0xd8 && op<=0xdf) || op==0xd3 || op==0xff || op==0xc1 || op==0xf7 || op==0xf6)
                && x86_peek(mem,pc+len,bytes+len,1,user)) mod=bytes[len++];
            unsigned reason=x86_dbt_reason(dbt);
            if (!reported[reason][mode][op][mod]) {
                reported[reason][mode][op][mod]=1;
                fprintf(stderr,"miss %u mode=%u ",reason,mode);
                for (unsigned j=0;j<len;j++) fprintf(stderr,"%02x",bytes[j]);
                fprintf(stderr,"\n");
            }
        }
#endif
        if (!native && dbt) xnu_x87_fallback(0,mem,s,false);
        X86Step result = native ? (X86Step){0} : dbt ? x86_dbt_precise_step(dbt, mem, s) : x86_system_step(mem, s);
        if (!native && dbt) xnu_x87_fallback(0,mem,s,true);
#ifdef PT_XNU_PROFILE
        if (!native && dbt) {
            X86DBTReason reason=x86_dbt_reason(dbt);
            samples[reason][mode][opcode]++;
            if (reason==DBT_EXIT) retries[mode][opcode][x86_retry]++;
        }
        s->profile_opcode=NULL;
#endif
        if (native) i+=native-1;
        *steps=i+1;
        if (!result.status && (s->reset_request || (s->smp && __atomic_load_n(&s->smp->reset,__ATOMIC_ACQUIRE))
            || atomic_load_explicit(&xnu_host_reset,memory_order_relaxed))) {
            bool guest=s->reset_request || (s->smp && __atomic_load_n(&s->smp->reset,__ATOMIC_ACQUIRE));
            puts(guest ? "Guest requested restart" : "Restart requested from the host");
            return 78;
        }
        if (!result.status && ((s->pm_control & 0x3c00)==0x3400 ||
            (s->smp && __atomic_load_n(&s->smp->power_off,__ATOMIC_ACQUIRE)))) {
            puts("Guest requested ACPI power off");
#ifdef PT_NATIVE_PROBE
            if (probe.submitted && board && !board->failures) {
                puts("PASS guest shutdown via PM1a S5");
                return 0;
            }
#endif
            return board && !check && !desktop ? 0 : 7;
        }
        if (board && !commands && board->commands)
            printf("%9" PRIu64 "  first SATA command\n", i);
        if (result.status) {
            printf("Page faults=%u interrupts=%u pending=%u in service=%u\n",
                   s->page_faults, s->interrupts, s->pending, s->in_service);
            printf("Stop after %" PRIu64 " steps RIP=%#" PRIx64 " status=%u address=%#" PRIx64 " error=%u\n",
                   i, pc, result.status, result.address, result.error);
            printf("CS=%#x instruction bytes",s->segment[1]);
            for (unsigned j=0; j<15; j++) {
                uint8_t byte;
                if (!x86_peek(mem,pc+j,&byte,1,user)) break;
                printf(" %02x",byte);
            }
            putchar(10);
#ifdef PT_XNU_PRIMARY
            if (board) {
                X86Walk w=x86_video_walk(mem,result.address,X86_READ,user);
                printf("Device walk status=%u physical=%#llx\n",w.status,w.physical);
            }
#endif
            if (result.status==STEP_SLEEP_UNSUPPORTED) {
                fprintf(stderr,"Unsupported ACPI sleep request at port %#llx value %#x\n",result.address,result.error);
                return 74;
            }
            if (s->smc) return 2;
            for (unsigned j = 0; j < 16; ++j)
                printf("r%u=%#" PRIx64 "%c", j, s->frame.gpr[j], j % 4 == 3 ? '\n' : ' ');
            return 2;
        }
        if (!hpet && s->hpet_accesses) printf("%9" PRIu64 "  first HPET access\n", i);
        if (!waits && s->idle_waits)
            printf("%9" PRIu64 "  first timed CPU idle, next tick=%" PRIu64 "\n", i, s->ticks);
        if (!fault_pc && s->page_faults != faults) fault_pc = pc;
        bool retired = s->page_faults == faults && s->interrupts == interrupts;
        if (native && user) user_steps+=native-1;
        if (retired && user && !user_steps++)
            printf("%9" PRIu64 "  %#" PRIx64 "  first user instruction (%u-bit)\n",
                   i, pc, wide ? 64 : 32);
        if (board && user_steps && (!(i & 0x7ffffff) || (s->smp && desktop && s->ticks>=last_desk_ticks+500000000ull))) {
            last_desk_ticks=s->ticks;
            bool running=xnu_desktop_processes(mem,symbols[ALLPROC].address,
                symbols[PROC_NAME].address,symbols[PROC_PID].address);
            if (desktop) {
#ifdef PT_XNU_PRIMARY
                SnowGPU *gpu=&((SnowBoard *)board)->gpu;
                if (s->smp) os_unfair_lock_lock(&s->smp->platform_lock);
                bool scanned=(!s->smp || snow_refresh_ready(gpu)) && snow_scan(gpu,mem->ram+X86_VIDEO_BASE);
                if (s->smp) os_unfair_lock_unlock(&s->smp->platform_lock);
                running=running && scanned &&
                        gpu->scan_width==XNU_FB_WIDTH && gpu->scan_height==XNU_FB_HEIGHT;
#endif
                colorful=running && xnu_color_screen(mem->ram+X86_VIDEO_BASE) ? colorful+1 : 0;
#ifdef PT_NATIVE_PROBE
                // With the host-time clock of the SMP platform Snow Leopard
                // sometimes finishes logging in with no application in
                // front: the desktop, the Dock and Finder's windows are
                // drawn but the menu bar never is, until the user clicks.
                // After PT_XNU_DESKTOP_NUDGE guest seconds of that (default
                // 12 on the SMP platform, otherwise never; 0 never) click
                // an empty part of the desktop, at most three times.
                static unsigned nudges;
                static uint64_t bare_since, bare_last;
                static int nudge=-1;
                if (nudge<0) nudge=getenv("PT_XNU_DESKTOP_NUDGE") ? atoi(getenv("PT_XNU_DESKTOP_NUDGE")) : s->smp ? 12 : 0;
                // A fullscreen game also hides the menu bar. Never inject
                // a desktop click after we have accepted a successful boot.
                if (!running || colorful || probe.next) bare_since=0;
                else if (!bare_since) bare_since=bare_last=s->ticks ? s->ticks : 1;
                unsigned bare=bare_since ? (unsigned)((s->ticks-bare_since)/2000000000u) : 0;
                if (nudge>0 && bare_since && s->ticks-bare_last>=(uint64_t)nudge*2000000000u && nudges<3) {
                    bare_last=s->ticks;
                    PtHid *tablet=((SnowBoard *)board)->hid+PT_HID_TABLET;
                    int x=xnu_tablet_axis(0.08), y=xnu_tablet_axis(0.45);
                    if (s->smp) os_unfair_lock_lock(&s->smp->platform_lock);
                    pt_hid_pointer(tablet,0,x,y,0);
                    pt_hid_pointer(tablet,1,x,y,0);
                    pt_hid_pointer(tablet,0,x,y,0);
                    if (s->smp) os_unfair_lock_unlock(&s->smp->platform_lock);
                    printf("Desktop without a menu bar for %u guest seconds: clicking the desktop (%u)\n",bare,++nudges);
                }
                if (probe.next) colorful=0;
#endif
                if (colorful>=3 && !board->failures &&
                    ((seen[MOUNT] && seen[INIT] && seen[SYSCALL]) || (s->smp && user_steps))) {
                    SnowBoard *b=(SnowBoard *)board;
                    printf("PASS Finder, Dock, WindowServer, loginwindow, SystemUIServer and color framebuffer after %" PRIu64 " steps\n",i+1);
                    printf("USB configured keyboard=%u mouse=%u tablet=%u\n",
                           b->hid[0].configuration,b->hid[1].configuration,b->hid[2].configuration);
                    atomic_store_explicit(&xnu_finder_seen, 1, memory_order_relaxed);
                    xnu_milestone("finder",s,i+1);
                    if (getenv("PT_XNU_HANG_FORCE")) { // a healthy desktop, for comparison with a hang
                        xnu_hang_threads(mem);
                        xnu_hang_shot(mem);
                    }
                    if (save_snap && !snap_saved) {
                        snap_saved=true;
                        if (!snow_snapshot_save(save_snap,mem,s,b,s->smc,disk_path,i+1,user_steps)) {
                            fprintf(stderr,"Failed to save warm snapshot to %s\n",save_snap);
                            return 1;
                        }
                    }
#ifdef PT_NATIVE_PROBE
                    if (board->probe_disk || probe.halo) {
                        probe.next=probe_clock(s->ticks)+(probe.halo ? 20000000000ull : 4000000000ull);
                        if (getenv("PT_XNU_CHECK_POINTER")) {
                            probe.click=1;
                            probe.deadline=probe.next+20000000000ull;
                        }
                    }
                    else
#endif
                    return 0;
                }
            }
        }
        if (board && i && !(i & 0x3fffffff)) {
            SnowBoard *b=(SnowBoard *)board;
#ifdef PT_XNU_AUDIO
            printf("Speaker address=%u config=%u stream=%u packets=%u nonzero=%u\n",
                b->audio.address,b->audio.config,b->audio.alt,b->audio.packets,b->audio.audible);
#endif
            printf("USB probes=%u command=%#x BAR=%#x accesses=%u configured keyboard=%u mouse=%u tablet=%u\n",
                   b->probes,b->pci[1],b->pci[4],b->accesses,b->hid[0].configuration,b->hid[1].configuration,b->hid[2].configuration);
        }
        if (board && i && !(i & 0xfffffff) && s->smc)
            printf("SMC requests=%u display probes=%u BAR=%#x\n",
                   s->smc->requests,board->video_probes,board->video[4]);
        if (board && i && !(i & 0xfffffff))
            printf("%9" PRIu64 "  user steps=%" PRIu64 " SATA commands=%u\n",
                   i,user_steps,board->commands);
        if (retired && fault_pc && pc == fault_pc && pc != s->frame.rip)
            retry = true;
        // The 10.6 x86_64 kext submap lies immediately below kernel text.
        if (retired && !kext && seen[KEXT_START] && pc >= XNU_BASE - 0x80000000 && pc < XNU_BASE) {
            kext = true;
            if (dbt) x86_dbt_set_watch_regions(dbt, false);
            printf("%9" PRIu64 "  %#" PRIx64 "  first extension instruction\n", i, pc);
        }
        if (check && !board && kext && retry && s->interrupts && !s->in_service && seen[TIMER] &&
            seen[ARCHIVE] && seen[TRAP] && seen[VM_FAULT] && seen[BOOTSTRAP] && seen[SCHED] &&
            seen[LAPIC] && seen[CONTEXT] && banner && s->code64 && s->apic_reads &&
            s->cr3_writes > 1 && s->idt_limit && s->gs_base) {
            printf("PASS XNU kernel checkpoint after %" PRIu64 " steps, %u page faults, "
                   "%u timer interrupts, %u CR3 writes\n", i+1, s->page_faults,
                   s->interrupts, s->cr3_writes);
            return 0;
        }
        if (check && board && user_steps && board->read_sectors &&
            ((seen[SYSCALL] && seen[SPAWN] && seen[MOUNT] && seen[INIT]) ||
             (s->smp && seen[SYSCALL] && (seen[SPAWN] || seen[INIT]))) &&
            !board->failures && banner && kext) {
            printf("PASS XNU root mount, user execution, syscall and spawn request after %" PRIu64 " steps\n", i+1);
            return 0;
        }
        if (!wide && s->code64 && !user && pc < XNU_RAM)
            printf("64-bit CS=%#x RIP=%#" PRIx64 "\n", s->segment[1], s->frame.rip);
        if (pc < XNU_RAM && s->frame.rip >= XNU_BASE && !seen[BOOTSTRAP])
            printf("High kernel entry %#" PRIx64 "\n", s->frame.rip);
        if (writes != s->cr3_writes && writes < 2)
            printf("CR3=%#" PRIx64 " write %u after %" PRIu64 " steps\n", mem->cr3, s->cr3_writes, i+1);
    }
    printf("Budget exhausted at %#" PRIx64 ", interrupts=%u idle waits=%u\n",
           s->frame.rip, s->interrupts, s->idle_waits);
    return 3;
}

static bool read_local(const char *file, uint8_t key[66])
{
    int fd=open(file,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if (fd<0) return false;
    struct stat st;
    bool ok=!fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_uid==getuid() &&
            !(st.st_mode&077) && st.st_size>=64 && st.st_size<=66 &&
            read(fd,key,st.st_size)==st.st_size;
    close(fd);
    if (!ok || (st.st_size>64 && key[st.st_size-1]!=10) || (st.st_size==66 && key[64]!=13)) return false;
    for (unsigned i=0;i<64;i++) if (key[i]<32 || key[i]>126 || key[i]==34 || key[i]==92) return false;
    return true;
}

static uint8_t *read_image(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return NULL; }
    enum { MAX = 64 << 20 };
    uint8_t *image = malloc(MAX);
    *size = image ? fread(image, 1, MAX, f) : 0;
    if (ferror(f) || !*size || *size == MAX) {
        free(image);
        image = NULL;
    }
    fclose(f);
    return image;
}

typedef struct {
    X86DBT *dbt;
    X86SMP *smp;
} DMACtx;

static void smp_dma_written(void *opaque, uint64_t pa, size_t n)
{
    DMACtx *ctx = opaque;
    if (ctx->dbt) x86_dbt_ram_written(ctx->dbt, pa, n);
    if (ctx->smp) x86_smp_notify_dma(ctx->smp, pa, n);
}

static int usb_ram_before(void *opaque, uint32_t at, size_t n, int write)
{
    if (write) smp_dma_written(opaque, at, n);
    return 0;
}

typedef struct {
    X86SMP *smp;
    uint8_t *ram;
    size_t size;
    X86Bus *bus;
    X86SMC *smc;
    bool fast_x87, translate, sleep_requested, panicked;
    uint64_t steps;
    X86DBTStats dbt_stats;
    uint64_t step_stats[3];
    unsigned interrupts, idle_waits, page_faults, cr3_writes;
} APThreadArg;

static void *ap_vcpu_main(void *opaque)
{
    APThreadArg *a = opaque;
    X86SMP *smp = a->smp;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    X86SMPVCPU *v = &smp->vcpu[1];
    X86DBT *dbt = a->translate ? x86_dbt_create() : NULL;
    if (dbt) x86_dbt_set_coherent(dbt, true);
    X86Memory mem = { .ram = a->ram, .size = a->size, .cr3 = 0 };
    X86System cpu = {0};
    static uint8_t panic_watch[65536];
    if (symbols[PANIC].address) panic_watch[(uint16_t)symbols[PANIC].address]=1;
    while (!__atomic_load_n(&smp->stop, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&v->ap_state, __ATOMIC_ACQUIRE) != X86_AP_START_SIPI) {
            if (__atomic_load_n(&smp->stop, __ATOMIC_ACQUIRE)) goto out;
#ifdef PT_XNU_WINDOW
            snow_pause_point(smp);
#endif
            x86_smp_wait(smp, 1, 0, false);
        }
        uint32_t vec = __atomic_load_n(&v->sipi_vector, __ATOMIC_ACQUIRE);
        __atomic_store_n(&v->ap_state, X86_AP_RUNNING, __ATOMIC_RELEASE);
        cpu = (X86System){
            .frame = { .rip = 0, .rflags = 2 },
            .cr0 = 0x60000010u,
            .mxcsr = 0x1f80,
            .dfr = UINT32_MAX,
            .svr = 0xff,
            .segment = { 0, (uint16_t)(vec << 8), 0, 0, 0, 0 },
            .cs_base = (uint64_t)vec << 12,
            .real_mode = true,
            .code64 = false,
            .bus = a->bus,
            .smc = a->smc,
            .fast_x87 = a->fast_x87,
            .apic_id = 1,
            .smp = smp
        };
        for (unsigned i = 0; i < 6; i++) cpu.lvt[i] = 1u << 16;
        mem.cr3 = 0;
        if (dbt) x86_dbt_flush(dbt);
        printf("SMP AP1 started via SIPI vector=0x%02x (phys 0x%x)\n", vec, vec << 12);
        while (!__atomic_load_n(&smp->stop, __ATOMIC_ACQUIRE)) {
            x86_smp_beat(smp,1,true);
#ifdef PT_XNU_WINDOW
            snow_pause_point(smp);
#endif
            if (a->bus) smp_service_devices(smp, (SnowBoard *)a->bus);
            uint32_t st_ap = __atomic_load_n(&v->ap_state, __ATOMIC_ACQUIRE);
            if (st_ap == X86_AP_WAIT_SIPI || st_ap == X86_AP_START_SIPI) break;
            scene_sample(1,&mem,&cpu);
            xnu_hang_sample(1, &mem, &cpu);
            const uint8_t *watch=NULL;
            if (symbols[PANIC].address && !(cpu.segment[1]&3)) {
                watch=panic_watch;
                if (cpu.frame.rip==symbols[PANIC].address) {
                    report_panic(&mem,&cpu);
                    a->panicked=true;
                    __atomic_store_n(&smp->stop,1u,__ATOMIC_RELEASE);
                    x86_smp_wake_all(smp);
                    break;
                }
            }
            if (dbt) {
                unsigned n = x86_dbt_dispatch(dbt, &mem, &cpu, 131072, watch);
                if (n) {
                    a->steps += n;
                    __atomic_store_n(&v->steps, a->steps, __ATOMIC_RELAXED);
                    continue;
                }
            }
            if (dbt) xnu_x87_fallback(1,&mem,&cpu,false);
            X86Step r = dbt ? x86_dbt_precise_step(dbt, &mem, &cpu) : x86_system_step(&mem, &cpu);
            if (dbt) xnu_x87_fallback(1,&mem,&cpu,true);
            // S5 is platform-wide. Do not execute code past the power-off
            // instruction while the boot CPU observes the shared latch.
            if (!r.status && ((cpu.pm_control & 0x3c00)==0x3400 || cpu.reset_request)) {
                x86_smp_wake_all(smp);
                goto out;
            }
            if (r.status) {
                a->sleep_requested = r.status==STEP_SLEEP_UNSUPPORTED;
                fprintf(stderr, "SMP AP1 stop status=%u rip=%#" PRIx64 " addr=%#" PRIx64
                        " rm=%u c64=%u cr0=%#" PRIx64 " cr4=%#" PRIx64 " efer=%#" PRIx64 "\n",
                        (unsigned)r.status, cpu.frame.rip, r.address, cpu.real_mode,
                        cpu.code64, cpu.cr0, cpu.cr4, cpu.efer);
                fprintf(stderr, "SMP AP1 CS=%#x error=%u steps=%" PRIu64 " instruction bytes",
                        cpu.segment[1], r.error, a->steps);
                for (unsigned j = 0; j < 15; j++) {
                    uint8_t byte;
                    if (!x86_peek(&mem, cpu.frame.rip + j, &byte, 1, (cpu.segment[1] & 3) == 3)) break;
                    fprintf(stderr, " %02x", byte);
                }
                fputc(10, stderr);
                for (unsigned j = 0; j < 16; ++j)
                    fprintf(stderr, "r%u=%#" PRIx64 "%c", j, cpu.frame.gpr[j], j % 4 == 3 ? '\n' : ' ');
                __atomic_store_n(&smp->stop, 1u, __ATOMIC_RELEASE);
                x86_smp_wake_all(smp);
                break;
            }
            a->steps++;
        }
    }
out:
    __atomic_store_n(&v->beat_cnt,0,__ATOMIC_SEQ_CST); // gone, not stalled
#ifdef PT_XNU_WINDOW
    snow_pause_stop();
#endif
    a->interrupts = cpu.interrupts;
    a->idle_waits = cpu.idle_waits;
    a->page_faults = cpu.page_faults;
    a->cr3_writes = cpu.cr3_writes;
    if (dbt) {
        a->dbt_stats = x86_dbt_stats(dbt);
        x86_dbt_step_stats(dbt, a->step_stats);
        xnu_hvf_report(dbt, 1);
        x86_dbt_destroy(dbt);
    }
    return NULL;
}

#ifdef PT_XNU_WINDOW
int pt_xnu_run(int argc, char **argv)
#else
int main(int argc, char **argv)
#endif
{
#if defined(PT_XNU_PRIMARY) && !defined(PT_XNU_WINDOW)
    if (!xnu_select_panel(getenv("PT_XNU_PANEL"))) return 1;
#endif
#ifdef PT_XNU_PRIMARY
    printf("Native panel %ux%u\n",XNU_FB_WIDTH,XNU_FB_HEIGHT);
#endif
    bool root = argc > 1 && !strcmp(argv[1], "--check-root");
    bool check = root || (argc > 1 && !strcmp(argv[1], "--check"));
    bool desktop = argc > 1 && !strcmp(argv[1], "--check-desktop");
#ifdef PT_NATIVE_PROBE
    const char *probe_path=NULL;
#ifdef PT_SNOW_NET
    if (argc==6 && !strcmp(argv[1],"--check-network")) {
        if (getenv("PT_XNU_OVERLAY")) return 1;
        check_network=true;
        desktop=true;
        probe_path=argv[--argc];
        xnu_probe_media=true;
    }
#endif
#ifdef PT_SNOW_BRIDGE
    if (argc==6 && !strcmp(argv[1],"--check-sharing")) {
        if (getenv("PT_XNU_OVERLAY")) return 1; // disposable session only
        sb_enable();
        check_sharing=true;
        desktop=true;
        probe_path=argv[--argc];
        xnu_probe_media=true;
        if (!sb_begin(SB_SEND,sample,sizeof sample-1)) return 1;
    }
#endif
    if (argc==6 && (!strcmp(argv[1],"--check-gpu") || !strcmp(argv[1],"--check-audio"))) {
        xnu_check_audio=!strcmp(argv[1],"--check-audio");
        desktop=true;
        probe_path=argv[--argc];
        xnu_probe_media=true;
    }
#endif
#if defined(PT_SNOW_BRIDGE) && defined(PT_XNU_WINDOW)
    const char *tools=getenv("PT_SNOW_TOOLS");
    xnu_probe_media=tools!=NULL;
    if (tools) sb_enable();
#endif
    bool disk = desktop || root || (argc > 1 && !strcmp(argv[1], "--disk"));
    int first = disk ? 3 : 1 + check;
    if (((check || disk) && argc != first + 2) || argc < first + 1 || argc > first + 2) {
        fprintf(stderr, "Usage: %s [--check | --check-root disk.qcow2 | --check-desktop disk.qcow2 | --disk disk.qcow2] mach_kernel [Extensions.mkext]\n", argv[0]);
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    size_t n = 0, bytes = 0;
    bool archive = argc == first + 2;
    uint8_t *image = read_image(argv[first], &n);
    uint8_t *drivers = archive ? read_image(argv[first+1], &bytes) : NULL;
    size_t size = disk ? XNU_DESKTOP_RAM : XNU_RAM;
    void *ram_map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    X86Memory mem = { .size = size, .ram = ram_map == MAP_FAILED ? NULL : (uint8_t *)ram_map };
    const char *smp_env = getenv("PT_XNU_SMP");
    unsigned ncpu = (smp_env && atoi(smp_env) >= 2) ? 2u : 1u;
    // Control: one vCPU on the SMP clock, locks and translator settings.
    bool smp_uni = ncpu == 1 && getenv("PT_XNU_SMP_UNIPROCESSOR") != NULL;
    xnu_smp_ncpus = ncpu;
    xnu_t0_ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (getenv("PT_XNU_HANG_TRACE")) xnu_hang_after_ns = strtoull(getenv("PT_XNU_HANG_TRACE"), NULL, 10) * 1000000000ull;
    // vCPU threads are latency sensitive. Keep them off efficiency cores.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    SnowBoard machine = {0};
    SnowAHCI *board=&machine.sata;
    const char *overlay=disk ? getenv("PT_XNU_OVERLAY") : NULL;
    int failure=0;
    uint8_t guid[16];
    const uint8_t *root_guid=NULL;
    if (disk && !snow_attach(board,argv[2])) {
        fputs("Expected standalone unencrypted QCOW2 v3 disk\n",stderr);
        failure=1;
    } else if (overlay && !snow_save_changes(board,overlay)) {
        fputs("Cannot open saved changes. Check base image, permissions and lock.\n",stderr);
        failure=73;
    } else if (disk && snow_root_guid(board,guid)) {
        root_guid=guid;
    }
    // A restarted temporary session receives its disk changes from the
    // previous process image (see the end of this function).
    const char *carry=getenv("PT_XNU_RESTART_FD");
    if (carry) {
        int fd=atoi(carry);
        unsetenv("PT_XNU_RESTART_FD");
        if (!failure && disk && !overlay && fd>2 && !snow_changes_import(board,fd)) {
            fputs("Cannot restore this session's changes after restart.\n",stderr);
            failure=75;
        } else if (!failure && disk && !overlay && fd>2) puts("Restart: temporary changes restored");
        else if (fd>2) close(fd);
    }
    X86System cpu={0};
    bool valid = !failure && (!archive || drivers) &&
        xnu_load_root(image,n,drivers,bytes,&mem,&cpu,symbols,root_guid);
    cpu.fast_x87 = !getenv("PT_XNU_EXACT_X87");
    X86SMP smp_state;
    bool smp_active = false;
    if (valid && (ncpu > 1 || smp_uni)) {
        smp_active = x86_smp_init(&smp_state, ncpu, size);
        if (smp_active) {
            // PT_XNU_SMP_STALL_GUARD=0 leaves the guest clock running while a
            // processor's host thread is stuck (for comparison only).
            const char *guard=getenv("PT_XNU_SMP_STALL_GUARD");
            if (guard && !strcmp(guard,"0")) smp_state.stall_grace_cnt=0;
            for (unsigned i = 0; i < 3; i++) smp_state.hpet_match[i] = cpu.hpet_match[i];
            smp_state.io_id = cpu.io_id;
            memcpy(smp_state.routes, cpu.routes, sizeof smp_state.routes);
            cpu.smp = &smp_state;
            cpu.apic_id = 0;
        } else {
            valid = false;
        }
    }
    free(image);
    free(drivers);
    if (!valid && !failure) fprintf(stderr, "Invalid or unsupported kernel or extension archive\n");
    if (!valid && board->disk) snow_detach(board);
    if (valid && disk) {
        const char *async_commit=getenv("PT_XNU_ASYNC_COMMIT");
        if (desktop && smp_active && overlay && async_commit && !strcmp(async_commit,"1") &&
            !getenv("PT_XNU_SAVE_SNAPSHOT") && !getenv("PT_XNU_LOAD_SNAPSHOT") &&
            snow_async_enable(board,&smp_state)) puts("AHCI asynchronous saved writes enabled");
        snow_usb_init(&machine,&mem);
#ifdef PT_SNOW_MEDIA
        pthread_mutex_lock(&xnu_media_lock);
        xnu_media=&machine.media;
        pthread_mutex_unlock(&xnu_media_lock);
#endif
#ifdef PT_SNOW_NET
        const char *net_mode=getenv("PT_SNOW_NET");
#ifdef PT_NATIVE_PROBE
        if (check_network) net_mode="isolated";
#endif
        if (!snow_net_open(&machine.net,&machine.ohci,net_mode)) {
            failure=77;
            valid=false;
        }
#ifdef PT_NATIVE_PROBE
        if (valid && check_network && getenv("PT_SNOW_TEST_PORT")) {
            long port=strtol(getenv("PT_SNOW_TEST_PORT"),NULL,10);
            if (port<1024 || port>65535) return 1;
            pt_user_net_web(machine.net.backend,(uint16_t)port);
            machine.net.fixture=true;
        }
#endif
#endif
#if defined(PT_NATIVE_PROBE) && defined(PT_XNU_PROFILE) && defined(PT_XNU_AUDIO)
        const char *monitor=getenv("PT_XNU_CHECK_COREAUDIO");
        if (desktop && monitor && !strcmp(monitor,"1")) {
            int32_t status=0;
            pt_audio_set_gain(0);
            machine.audio.host=pt_audio_open(&machine.audio.pcm,&status);
            if (!machine.audio.host) {
                fprintf(stderr,"Muted CoreAudio check unavailable (%d)\n",status);
                failure=76;
                valid=false;
            } else puts("CoreAudio check active (muted)");
        }
#endif
#if defined(PT_XNU_AUDIO) && defined(PT_XNU_WINDOW)
        if (!desktop && !check) {
            int32_t status=0;
            machine.audio.host=pt_audio_open(&machine.audio.pcm,&status);
            if (!machine.audio.host) fprintf(stderr,"Audio output unavailable (%d)\n",status);
        }
#endif
#ifdef PT_XNU_AUDIO
        const char *adjust=getenv("PT_XNU_ADAPT_AUDIO");
        machine.audio.adaptive=machine.audio.host && adjust && !strcmp(adjust,"1");
        if (machine.audio.adaptive) puts("Adaptive stereo output enabled");
#endif
        cpu.bus = &board->bus;
#if defined(PT_SNOW_BRIDGE) && defined(PT_XNU_WINDOW)
        if (tools && !(board->probe_disk=probe_volume(tools,true))) {
            fputs("Cannot load Snow Leopard sharing tools.\n",stderr);
            valid=false;
        }
#endif
#ifdef PT_NATIVE_PROBE
        if (probe_path && !(board->probe_disk=probe_volume(probe_path,check_sharing))) {
            fputs("Cannot load guest diagnostic.\n",stderr);
            valid=false;
        }
#endif
#ifdef PT_XNU_OPTICS
        const char *cp_env=getenv("OPTICS_CP_THREAD");
        bool async_cp=!cp_env || atoi(cp_env)!=0;
        if (valid && !snow_gpu_open_ex(&machine.gpu,&mem,cpu.bus,async_cp)) {
            fputs("Native Optics requires Metal.\n",stderr);
            failure=76;
            valid=false;
        }
#endif
#ifdef PT_XNU_WINDOW
        pt_xnu_input(machine.hid);
#endif
        if (valid) {
            puts(overlay ? "Read-only SATA base with persistent changes." :
                           "SATA disk open read-only. All guest changes are temporary.");
        }
    }
    uint8_t key[66]={0};
    X86SMC smc={.local=key};
    const char *local = disk && !root ? getenv("PT_OSK_FILE") : NULL;
    if (valid && desktop && !local) {
        fputs("The desktop check requires a private PT_OSK_FILE.\n",stderr);
        valid=false;
    }
    if (valid && local) {
        valid = read_local(local,key) && xnu_attach_smc(&mem,&cpu,&smc);
        if (!valid) fputs("Unable to configure the private local SMC file.\n",stderr);
    }
#ifdef PT_COMPARE_ROOT
    // The guest reads the RTC during device discovery. Fix that one input
    // for deterministic interpreter/translator comparisons on unkeyed runs.
    if (valid && root) board->bus.rtc.epoch=1797379200;
#endif
    const char *mode=getenv("PT_XNU_INTERPRET");
    bool translate=!(mode && !strcmp(mode,"1"));
    X86DBT *dbt=valid && translate ? x86_dbt_create() : NULL;
    if (valid && translate && !dbt) {
        perror("ARM64 translation cache");
        valid=false;
    }
    DMACtx dma_ctx = { .dbt = dbt, .smp = smp_active ? &smp_state : NULL };
    PtRamHooks usb_hooks={usb_ram_before,&dma_ctx};
    if (dbt) {
        x86_dbt_set_coherent(dbt,true);
        if (disk) {
            machine.ohci.ram.hooks=&usb_hooks;
            board->ram_written=smp_dma_written;
            board->ram_written_ctx=&dma_ctx;
        }
#ifdef PT_XNU_OPTICS
        if (disk && machine.gpu.card) {
            machine.gpu.ram_written=smp_dma_written;
            machine.gpu.ram_written_ctx=&dma_ctx;
        }
#endif
    }
    const char *load_snap = disk ? getenv("PT_XNU_LOAD_SNAPSHOT") : NULL;
    bool resumed = false;
    uint64_t resumed_steps = 0, resumed_user_steps = 0;
    if (valid && load_snap) {
        valid = snow_snapshot_load(load_snap, &mem, &cpu, &machine, local ? &smc : NULL, argv[2],
                                   &resumed_steps, &resumed_user_steps);
        resumed = valid;
    }
    pthread_t ap_thread;
    bool ap_started = false;
    APThreadArg ap_arg = {
        .smp = smp_active ? &smp_state : NULL,
        .ram = mem.ram, .size = mem.size,
        .bus = cpu.bus, .smc = cpu.smc,
        .fast_x87 = cpu.fast_x87, .translate = translate
    };
#if defined(PT_XNU_PROFILE) && defined(PT_NATIVE_PROBE) && defined(PT_XNU_AUDIO)
    const char *scene=getenv("PT_XNU_SCENE_PC");
    const char *av_trace=getenv("PT_XNU_AV_TRACE");
    if (valid && scene && !strcmp(scene,"1") && av_trace && !strcmp(av_trace,"1")) {
        if (smp_active) printf("Scene host counter Hz=%" PRIu64 "\n",smp_state.cnt_freq);
        for (unsigned c=0;c<2;c++) {
            scene_cpu[c].samples=calloc(SCENE_LIMIT,sizeof(ScenePC));
            if (!scene_cpu[c].samples) { fprintf(stderr,"Scene profiler allocation failed\n"); valid=false; }
        }
    }
#endif
    if (valid && smp_uni) puts("SMP platform with one vCPU (control)");
    if (valid && smp_active && ncpu > 1) {
        if (pthread_create(&ap_thread, NULL, ap_vcpu_main, &ap_arg) == 0) {
            ap_started = true;
            printf("SMP dual-vCPU enabled (2 cores, hardware ARM64 TSO)\n");
        } else {
            valid = false;
        }
    }
    uint64_t steps=0;
    if (valid) puts(dbt ? "CPU Ptolemy ARM64 block translator" : "CPU Ptolemy reference interpreter");
    int status = valid ? run(&mem, &cpu, check, desktop, disk ? board : NULL, dbt, &steps,
                             disk ? argv[2] : NULL, resumed, resumed_user_steps) : 1;
    if (valid) xnu_milestone("exit", &cpu, steps);
#ifdef PT_XNU_WINDOW
    snow_pause_stop();
#endif
    if (ap_started) {
        __atomic_store_n(&smp_state.stop, 1u, __ATOMIC_RELEASE);
        x86_smp_wake_all(&smp_state);
        pthread_join(ap_thread, NULL);
        if (ap_arg.panicked) status=4;
        if (ap_arg.sleep_requested && status==7) status=74;
        printf("SMP AP1 steps=%" PRIu64 " translated=%" PRIu64 " user=%" PRIu64 " compat=%" PRIu64
               " blocks=%" PRIu64 " compiled=%" PRIu64 " flushes=%" PRIu64 " exits=%" PRIu64
               " cr3=%u interrupts=%u page_faults=%u idle_waits=%u\n",
               ap_arg.steps, ap_arg.dbt_stats.instructions, ap_arg.dbt_stats.user, ap_arg.dbt_stats.compat,
               ap_arg.dbt_stats.blocks, ap_arg.dbt_stats.compiled, ap_arg.dbt_stats.flushes, ap_arg.dbt_stats.exits,
               ap_arg.cr3_writes, ap_arg.interrupts, ap_arg.page_faults, ap_arg.idle_waits);
        printf("SMP AP1 precise-steps whole=%" PRIu64 " targeted=%" PRIu64 " pages=%" PRIu64 "\n",
               ap_arg.step_stats[0], ap_arg.step_stats[1], ap_arg.step_stats[2]);
    }
#if defined(PT_XNU_PROFILE) && defined(PT_NATIVE_PROBE) && defined(PT_XNU_AUDIO)
    scene_finish();
#endif
#ifdef PT_XNU_OPTICS
    // Both vCPUs have stopped. Let the GPU's command thread finish, then
    // detach its RAM-write hook before the state it reaches is destroyed.
    if (disk && machine.gpu.card && machine.gpu.ram_written) {
        pt_optics_drain(machine.gpu.card);
        machine.gpu.ram_written=NULL;
    }
#endif
#ifdef PT_XNU_PROFILE
    // Both CPU threads are stopped, so the two timing domains are stable.
    if (smp_active) {
        printf("SMP stall guard holds=%" PRIu64 " held_ms=%" PRIu64 " max_ms=%" PRIu64 " gave_up=%" PRIu64 "\n",
               smp_state.holds,smp_state.held_cnt*1000/smp_state.cnt_freq,
               smp_state.max_held_cnt*1000/smp_state.cnt_freq,smp_state.hold_timeouts);
        for (unsigned c=0;c<smp_state.ncpu;c++) {
            X86SMPVCPU *v=&smp_state.vcpu[c];
            printf("SMP host stalls cpu%u over_20ms=%" PRIu64 " over_100ms=%" PRIu64 " max_ms=%" PRIu64 " total_ms=%" PRIu64 "\n",
                   c,v->gaps_20ms,v->gaps_100ms,v->max_gap_cnt*1000/smp_state.cnt_freq,v->gap_cnt*1000/smp_state.cnt_freq);
        }
        printf("SMP timing max_warp_us=%" PRIu64 " max_usb_late_us=%" PRIu64 " usb_backlogs=%" PRIu64
               " max_service_wait_us=%" PRIu64 "\n",smp_state.max_warp_ticks/2000,
               smp_state.max_usb_late/2000,smp_state.usb_backlogs,smp_state.max_service_wait/1000);
    }
#endif
    if (smp_active) x86_smp_destroy(&smp_state);
#ifdef PT_COMPARE_ROOT
    if (valid && root && !status) {
        uint64_t hash=0;
        for (size_t i=0;i<mem.size;i+=8) {
            uint64_t word;
            memcpy(&word,mem.ram+i,8);
            hash=(hash^word)*UINT64_C(0x100000001b3);
        }
        printf("RAM checksum=%" PRIx64 " ticks=%" PRIu64 " faults=%u irq=%u\n",
               hash,cpu.ticks,cpu.page_faults,cpu.interrupts);
    }
#endif
    if (dbt) {
        X86DBTStats t=x86_dbt_stats(dbt);
#ifdef PT_XNU_PROFILE
        printf("CPU DBT timing compile_us=%" PRIu64 " waits=%u cr3=%u changed=%" PRIu64 " refilled=%" PRIu64 "\n",
               t.compile_ns/1000,cpu.idle_waits,cpu.cr3_writes,x86_changed,x86_refilled);
#endif
        printf("CPU DBT recovery=%" PRIu64 " hardware_interrupts=%" PRIu64 " exceptions=%" PRIu64 "\n",
               t.recovered,t.events,t.exceptions);
        printf("ARM64 translated=%" PRIu64 "/%" PRIu64 " (%.2f%%) precise=%" PRIu64 " user=%" PRIu64
               " compat=%" PRIu64 " blocks=%" PRIu64 " compiled=%" PRIu64
               " invalidated=%" PRIu64 " exits=%" PRIu64 " flushes=%" PRIu64 "\n",
               t.instructions,steps,steps ? (double)(((__uint128_t)t.instructions*10000)/steps)/100 : 0, steps-t.instructions,
               t.user,t.compat,t.blocks,t.compiled,t.invalidated,t.exits,t.flushes);
        {
            uint64_t hs=0, he=0, hf=0, hx=0, hfl=0;
            if (x86_dbt_hvf_stats(dbt,&hs,&he,&hf,&hx,&hfl))
                printf("HVF compat32 steps=%" PRIu64 " entries=%" PRIu64 " filled=%" PRIu64
                       " abort_exits=%" PRIu64 " flushes=%" PRIu64 "\n",hs,he,hf,hx,hfl);
            xnu_hvf_report(dbt, 0);
        }
#ifdef PT_XNU_PROFILE
        report_profile();
        for (unsigned w=0;w<2;w++) for (unsigned f=0;f<8;f++)
            if (x86_f7_u32[w][f])
                printf("f7 u32 bits=%u /%u precise=%" PRIu64 "\n",16u<<w,f,x86_f7_u32[w][f]);
        static const char *const fences[]={"LFENCE","MFENCE","SFENCE"};
        for (unsigned i=0;i<3;i++)
            printf("fence %s translated=%" PRIu64 " precise=%" PRIu64 "\n",
                   fences[i],cpu.translated_fences[i],cpu.precise_ae[8+i]);
        for (unsigned i=0;i<8;i++)
            if (cpu.precise_ae[i]) printf("0fae memory /%u precise=%" PRIu64 "\n",i,cpu.precise_ae[i]);
#endif
        x86_dbt_destroy(dbt);
    }
#ifdef PT_XNU_WINDOW
    pt_xnu_input(NULL);
    if (valid && disk && status != 5) {
#ifdef PT_XNU_PRIMARY
        pt_xnu_present(mem.ram+X86_VIDEO_BASE,UINT64_MAX,machine.gpu.scan_width,machine.gpu.scan_height);
#else
        pt_xnu_present(mem.ram+X86_VIDEO_BASE,UINT64_MAX,XNU_FB_WIDTH,XNU_FB_HEIGHT);
#endif
    }
#endif
    for (size_t i=0;i<sizeof(key);i++) ((volatile uint8_t *)key)[i]=0;
    if (local) printf("SMC requests=%u\n",smc.requests);
    if (board->disk) {
#ifdef PT_XNU_PROFILE
        printf("AHCI service_us=%" PRIu64 " write_us=%" PRIu64 " commit_us=%" PRIu64 "\n",
               board->service_ns/1000,board->write_ns/1000,board->commit_ns/1000);
        printf("AHCI transactions=%u unchanged=%u max_commit_us=%" PRIu64 "\n",
               board->transactions,board->unchanged,board->max_commit_ns/1000);
        printf("AHCI max_service_us=%" PRIu64 "\n",board->max_service_ns/1000);
#endif
        printf("AHCI commands=%u failures=%u sectors read=%" PRIu64 " written=%" PRIu64
            "\n",
               board->commands, board->failures, board->read_sectors, board->written_sectors);
#ifdef PT_XNU_OPTICS
        SnowGPU *g=&machine.gpu;
        if (g->card) {
            if (g->async_cp) pt_optics_drain_at(g->card,g->guest_ns);
#ifdef PT_XNU_PRIMARY
            if (desktop) {
                uint32_t regs[]={0x6104,0x6110,0x6120,0x6134,0x6138,0x224,0x22c};
                for (unsigned j=0;j<sizeof regs/sizeof *regs;j++) {
                    uint32_t v=0;
                    pt_radeon_mmio(g->card,regs[j],(uint8_t *)&v,4,0);
                    printf("Display %x=%x\n",regs[j],v);
                }
                const char *path=getenv("PT_XNU_CAPTURE");
                if (path) {
                    const uint8_t *capture_src=NULL;
                    uint32_t capture_w=0, capture_h=0, capture_pitch=0;
#if defined(PT_NATIVE_PROBE) && defined(PT_XNU_PROFILE)
                    if (halo_returned_fullscreen && halo_saved_frame) {
                        capture_src=halo_saved_frame;
                        capture_w=halo_saved_width;
                        capture_h=halo_saved_height;
                        capture_pitch=halo_saved_pitch;
                    } else
#endif
                    if (snow_scan(g,mem.ram+X86_VIDEO_BASE)) {
                        capture_src=mem.ram+X86_VIDEO_BASE;
                        capture_w=g->scan_width;
                        capture_h=g->scan_height;
                        capture_pitch=g->scan_pitch;
                    }
                    if (capture_src) {
                        int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);
                        if (fd>=0) {
                            printf("Captured %ux%u pitch=%u\n",capture_w,capture_h,capture_pitch);
                            size_t size=(size_t)capture_w*capture_h*4;
                            if (write(fd,capture_src,size)!=(ssize_t)size)
                                perror("write frame");
                            close(fd);
                        }
                    }
                }
#if defined(PT_NATIVE_PROBE) && defined(PT_XNU_PROFILE)
                free(halo_saved_frame);
                halo_saved_frame=NULL;
#endif
            }
#endif
            uint64_t draws=0;
            pt_optics_report(g->card,&draws,1);
#if defined(PT_XNU_PRIMARY) && defined(PT_XNU_PROFILE)
            printf("Optics deferred_scans=%u\n",g->deferred_scans);
#endif
            printf("Optics probes=%u command=%#x VRAM=%#x MMIO=%#x registers=%u pixels=%u kicks=%u timeouts=%u\n",
                   g->probes,g->pci[1],g->pci[4],g->pci[6],g->registers,g->pixels,g->kicks,g->errors);
            pt_radeon_close(g->card);
        }
#endif
#ifdef PT_SNOW_MEDIA
        pthread_mutex_lock(&xnu_media_lock);
        xnu_media=NULL;
        pthread_mutex_unlock(&xnu_media_lock);
#endif
        snow_usb_destroy(&machine);
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
        free(board->probe_disk);
#endif
        if (status==78 && !failure && !overlay) {
            int fd=snow_changes_export(board);
            char number[16];
            snprintf(number,sizeof number,"%d",fd);
            if (fd<0 || setenv("PT_XNU_RESTART_FD",number,1)) {
                fputs("Cannot keep this session's changes for restart.\n",stderr);
                failure=75;
            }
        }
        if (!snow_detach(board) && !failure) failure=75;
    }
    if (mem.ram) munmap(mem.ram, mem.size);
    if (!failure && status==78) {
        // The caller replaces this process image: every device and thread
        // starts again from power-on, with the same arguments and session.
        const char *count=getenv("PT_XNU_RESTARTS");
        char number[16];
        snprintf(number,sizeof number,"%d",count ? atoi(count)+1 : 1);
        setenv("PT_XNU_RESTARTS",number,1);
        unsetenv("PT_XNU_LOAD_SNAPSHOT");
        fflush(NULL);
#ifndef PT_XNU_WINDOW
        execv(argv[0],argv);
        perror("restart");
        return 2;
#endif
    }
    return failure ? failure : status;
}
