// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "xnu-pointer.h"
#ifdef PT_XNU_PROFILE
#include "../../../src/optics/frontend.h"
#endif

static bool xnu_check_audio;
static bool xnu_check_gfx;
#include "../gfx-tests.h"
#ifdef PT_SNOW_NET
static bool check_network;
#endif
#ifdef PT_SNOW_BRIDGE
static bool check_sharing;
static const char sample[]="Ptolemy — café\n第二行\n";
static const char tree[]="\xff\xff\xff\xff" "Ptolemy test\0" "\003\0\0\0" "child.bin\0a\0b" "\xfe\xff\xff\xff";
static const char drop[]="Snow sharing test.bin\0\001\0\377";
static int sharing_tick(SnowBoard *board,uint8_t *frame)
{
    static int phase;
    void *bytes; unsigned size;
    int status=sb_finish(&bytes,&size);
    if (phase>=11) {
        static unsigned attempts;
        if (status<0) { puts("FAIL desktop mode change"); return 2; }
        if (status>0) { ++phase; attempts=0; }
        if (phase==11 || phase==13) return 0;
        if (++attempts>200) { puts("FAIL desktop scanout dimensions"); return 2; }
        SnowGPU *gpu=&board->gpu;
        if (!snow_scan(gpu,frame)) return 0;
        if (attempts==1) printf("Actual scanout %ux%u\n",gpu->scan_width,gpu->scan_height);
        if (gpu->scan_width!=(phase==12 ? 1280u : XNU_FB_WIDTH) ||
            gpu->scan_height!=(phase==12 ? 720u : XNU_FB_HEIGHT)) return 0;
        printf("PASS desktop scanout %ux%u\n",gpu->scan_width,gpu->scan_height);
        if (phase==14) return 1;
        phase=13;
        uint32_t mode=(XNU_FB_WIDTH<<16)|XNU_FB_HEIGHT;
        return sb_begin(SB_DISPLAY,&mode,4) ? 0 : 2;
    }
    if (status<0 && phase==3) {
        puts("PASS duplicate refused");
        ++phase;
        return sb_begin(SB_TREE,tree,sizeof tree-1) ? 0 : 2;
    }
    if (status<0 && phase==5) {
        puts("PASS duplicate folder refused");
        ++phase;
        const char path[]="~/Desktop/Snow sharing test.bin";
        return sb_begin(SB_EXPORT,path,sizeof path-1) ? 0 : 2;
    }
    if (status>0 && phase==6) {
        bool ok=size==4 && !memcmp(bytes,"\0\001\0\377",4);
        free(bytes);
        if (!ok) return 2;
        puts("PASS guest file export exact binary round trip");
        ++phase;
        const char path[]="~/Desktop/Ptolemy test";
        return sb_begin(SB_EXPORT,path,sizeof path-1) ? 0 : 2;
    }
    if (status>0 && phase==7) {
        bool ok=size>23 && !memcmp(bytes,"\1PK\3\4",5) &&
                memmem(bytes,size,"child.bin",9);
        free(bytes);
        if (!ok) return 2;
        puts("PASS guest folder export ZIP with child.bin");
        if (!getenv("PT_XNU_CHECK_LARGE_DROP")) {
            if (!getenv("PT_XNU_CHECK_DISPLAY")) return 1;
            phase=11;
            uint32_t mode=1280u<<16|720;
            return sb_begin(SB_DISPLAY,&mode,4) ? 0 : 2;
        }
        const uint32_t length=(320u<<20)+17;
        const char name[]="Ptolemy large drop.bin";
        const unsigned total=4+sizeof name+length;
        uint8_t *packet=malloc(total);
        if (!packet) return 2;
        memcpy(packet,&length,4);
        memcpy(packet+4,name,sizeof name);
        for (unsigned i=4+sizeof name;i<total;i++) packet[i]=(uint8_t)i;
        ok=sb_begin(SB_TREE,packet,total);
        free(packet);
        ++phase;
        return ok ? 0 : 2;
    }
    if (status<0) { printf("FAIL sharing stage %d\n",phase); return 2; }
    if (!status) return 0;
    if (++phase==9) {
        puts("PASS 320 MiB guest Desktop file created");
        const char path[]="~/Desktop/Ptolemy large drop.bin";
        return sb_begin(SB_EXPORT,path,sizeof path-1) ? 0 : 2;
    }
    if (phase==10) {
        bool ok=size==(320u<<20)+18 && !*(uint8_t *)bytes;
        for (unsigned i=1;ok && i<size;i++)
            ok=((uint8_t *)bytes)[i]==(uint8_t)(i+3+sizeof "Ptolemy large drop.bin");
        free(bytes);
        if (ok) puts("PASS 320 MiB binary round trip including short final chunk");
        return ok ? 1 : 2;
    }
    if (phase==1) {
        puts(sb_status()==2 ? "PASS guest idle sleep assertion" : "Guest idle sleep assertion unavailable");
        return sb_begin(SB_GET,NULL,0) ? 0 : 2;
    }
    if (phase==2) {
        bool ok=size==sizeof sample-1 && !memcmp(sample,bytes,size);
        free(bytes);
        if (!ok) return 2;
        puts("PASS guest pasteboard round trip including Unicode and newlines");
        return sb_begin(SB_FILE,drop,sizeof drop-1) ? 0 : 2;
    }
    if (phase==5) {
        puts("PASS guest folder created");
        return sb_begin(SB_TREE,tree,sizeof tree-1) ? 0 : 2;
    }
    if (phase==3) {
        puts("PASS guest Desktop file created");
        return sb_begin(SB_FILE,drop,sizeof drop-1) ? 0 : 2;
    }
    // A current helper numbers a taken name; an older one refuses it (above).
    if (phase==4) {
        puts("PASS duplicate kept under the next number");
        return sb_begin(SB_TREE,tree,sizeof tree-1) ? 0 : 2;
    }
    if (phase==6) {
        puts("PASS duplicate folder kept under the next number");
        const char path[]="~/Desktop/Snow sharing test 2.bin";
        return sb_begin(SB_EXPORT,path,sizeof path-1) ? 0 : 2;
    }
    return 2;
}
#endif

// Drive only the emulated keyboard. Finder Go > Utilities, select Terminal,
// then launch the disposable guest probe. Space actions by guest time.
// Probe waits and timeouts follow the guest clock (2 GHz units). Keystroke
// spacing must match what the guest observes, even under load or with
// diagnostic idle jumps enabled. PT_XNU_PROBE_HOST_CLOCK=1 uses host time.
static uint64_t probe_clock(uint64_t guest_ticks)
{
    static int host=-1;
    if (host<0) host=getenv("PT_XNU_PROBE_HOST_CLOCK")!=NULL;
    return host ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW)*2u : guest_ticks;
}

typedef struct {
    uint64_t next, poll, launch_start_ns;
    unsigned at, stage, click, baseline, stable;
    bool shutdown, restart, submitted, halo, timedemo;
    uint32_t pid;
    uint64_t deadline;
#ifdef PT_XNU_PROFILE
    unsigned measure_seconds;
    uint64_t start_ns, next_ns, last_sample_ns, frames, draws, steps, blocks;
    uint64_t start_ticks, flips, copies, targets, vblank_reads, vblank_acks, waits;
    bool crash_seen;
#endif
} Probe;

// Halo plays in the size its settings hold: the fixture's 800x600, or 1280x720.
static bool probe_halo_fullscreen(const SnowBoard *b)
{
    return (b->gpu.scan_width==800 && b->gpu.scan_height==600) ||
           (b->gpu.scan_width==1280 && b->gpu.scan_height==720);
}

#ifdef PT_XNU_PROFILE
static uint8_t *halo_saved_frame;
static uint32_t halo_saved_width, halo_saved_height, halo_saved_pitch;
static bool halo_returned_fullscreen;

static bool probe_frame_nonblank(const uint8_t *frame, unsigned width)
{
    uint32_t seen[32];
    unsigned count=0;
    for (unsigned y=32;y<568 && count<32;y+=16) {
        for (unsigned x=32;x<768 && count<32;x+=16) {
            const uint8_t *px=frame+4*(width*y+x);
            uint32_t rgb=(uint32_t)px[0]|((uint32_t)px[1]<<8)|((uint32_t)px[2]<<16);
            unsigned k=0;
            while (k<count && seen[k]!=rgb) k++;
            if (k==count) seen[count++]=rgb;
        }
    }
    return count>=32;
}

static void probe_save_fullscreen(SnowBoard *b, const uint8_t *frame)
{
    if (!probe_halo_fullscreen(b)) return;
    if (!probe_frame_nonblank(frame,b->gpu.scan_width)) return;
    if (!halo_saved_frame) halo_saved_frame=malloc(1280u*720u*4u);
    if (!halo_saved_frame) return;
    memcpy(halo_saved_frame,frame,(size_t)b->gpu.scan_width*b->gpu.scan_height*4u);
    halo_saved_width=b->gpu.scan_width;
    halo_saved_height=b->gpu.scan_height;
    halo_saved_pitch=b->gpu.scan_pitch;
}

static void probe_emit_window(Probe *p, uint64_t now, uint64_t ticks,
                              const OpticsFrontendStats *gpu,
                              const X86DBTStats *cpu, uint64_t steps)
{
    uint64_t elapsed=now-p->start_ns;
    printf("halo-window us=%" PRIu64 " frames=%" PRIu64 " draws=%" PRIu64
           " steps=%" PRIu64 " blocks=%" PRIu64 "\n",
           elapsed/1000,gpu->frames-p->frames,gpu->draws-p->draws,
           steps-p->steps,cpu->blocks-p->blocks);
    // Guest ticks can jump ahead during idle. Keep host time independent.
    printf("halo-clock us=%" PRIu64 " ticks=%" PRIu64 " flips=%" PRIu64
           " copies=%" PRIu64 " targets=%" PRIu64 " reads=%" PRIu64
           " acks=%" PRIu64 " waits=%" PRIu64 "\n",
           elapsed/1000,ticks-p->start_ticks,gpu->flips-p->flips,gpu->screen_copies-p->copies,
           gpu->target_changes-p->targets,gpu->vblank_reads-p->vblank_reads,
           gpu->vblank_acks-p->vblank_acks,gpu->wait_untils-p->waits);
    p->last_sample_ns=now;
}
#endif

// With stock wallpaper, the Apple menu covers this dark patch in the
// upper left. Wait for a visible transition in each direction.
static int probe_menu(Probe *p,SnowBoard *b,uint64_t ticks,uint8_t *frame)
{
    if (!snow_scan(&b->gpu,frame)) return 2;
    unsigned light=0;
    for (unsigned y=40;y<200;y+=4) for (unsigned x=32;x<192;x+=4) {
        uint8_t *pixel=frame+4*(y*XNU_FB_WIDTH+x);
        light+=pixel[0]>160 && pixel[1]>160 && pixel[2]>160;
    }
    p->next=ticks+100000000;
    bool open=p->click==2;
    if (open ? light<950 : light>350) {
        if (ticks<p->deadline) return 0;
        printf("FAIL Apple menu transition %u bright samples=%u\n",p->click,light);
        return 2;
    }
    printf("Apple menu %s bright samples=%u\n",open ? "open" : "closed",light);
    if (p->click==3) {
        puts("PASS guest tablet Apple menu open and close");
        p->click=0;
        return 0;
    }
    PtHid *tablet=b->hid+PT_HID_TABLET;
    int x=xnu_tablet_axis(27.0/XNU_FB_WIDTH), y=xnu_tablet_axis(10.0/XNU_FB_HEIGHT);
    pt_hid_pointer(tablet,0,x,y,0);
    pt_hid_pointer(tablet,1,x,y,0);
    pt_hid_pointer(tablet,0,x,y,0);
    p->click++;
    p->deadline=ticks+20000000000ull;
    return 0;
}

// True once the settings sheet shows the controls expected for this stage.
static bool probe_controls(const Probe *p, SnowBoard *b, uint8_t *frame)
{
    if (XNU_FB_WIDTH!=1600 || XNU_FB_HEIGHT!=900) return false;
#ifdef PT_XNU_PRIMARY
    if (!snow_scan(&b->gpu,frame)) return false;
#else
    (void)b;
#endif
    const uint8_t *ok=frame+4*(615*1600+955);
    const uint8_t *box=frame+4*(411*1600+610);
    return !(ok[0]<205 || ok[0]<ok[2]+35 || (!p->stage && box[2]<215) ||
             (p->stage && box[2]>=215));
}

// The installed Universal build opens a centered settings sheet. Require
// the 1600x900 fixture and visible controls before sending guest clicks.
static int probe_timedemo(Probe *p, SnowBoard *b, uint64_t ticks, uint8_t *frame)
{
    if (p->stage==2) {
        printf("Halo observation complete, audio frames=%u nonzero=%u\n",
               b->audio.samples,b->audio.audible);
        return 1;
    }
    if (XNU_FB_WIDTH!=1600 || XNU_FB_HEIGHT!=900) return 2;
#ifdef PT_XNU_PRIMARY
    snow_scan(&b->gpu,frame);
#endif
    const uint8_t *ok=frame+4*(615*1600+955);
    const uint8_t *box=frame+4*(411*1600+610);
    if (ok[0]<205 || ok[0]<ok[2]+35 || (!p->stage && box[2]<215) ||
        (p->stage && box[2]>=215)) {
        puts("Timedemo settings controls not confirmed");
        return 2;
    }
    PtHid *tablet=b->hid+PT_HID_TABLET;
    int x=xnu_tablet_axis((p->stage ? 974.0 : 611.0)/1600);
    int y=xnu_tablet_axis((p->stage ? 615.0 : 408.0)/900);
    pt_hid_pointer(tablet,0,x,y,0);
    pt_hid_pointer(tablet,1,x,y,0);
    pt_hid_pointer(tablet,0,x,y,0);
    puts(p->stage ? "Confirmed Run Time Demo, clicking OK" : "Selecting Run Time Demo");
    p->baseline=b->audio.audible;
    p->deadline=ticks+(p->stage ? 30000000000ull : 20000000000ull);
    p->stage++;
    return 0;
}

#ifdef PT_XNU_PROFILE
// Measure all frontend publications, including intervals that the streaming
// heuristic omits. The synchronous board owns the counters on this thread.
static int probe_window(Probe *p, SnowBoard *b, uint64_t ticks, uint8_t *frame,
                        uint64_t steps, X86DBT *dbt)
{
    if (halo_crash_seen) p->crash_seen=true;
    if (!probe_halo_fullscreen(b) ||
        b->audio.audible-p->baseline<44100 || halo_pid!=p->pid) {
        if (p->next_ns && b->audio.audible-p->baseline>=44100 &&
            !p->crash_seen && ticks-p->start_ticks>=50000000000ull &&
            halo_saved_frame) {
            OpticsFrontendStats gpu={0};
            optics_frontend_stats(b->gpu.card,&gpu);
            if (gpu.frames>p->frames && gpu.draws>p->draws) {
                uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                if (now>p->last_sample_ns) {
                    X86DBTStats cpu=x86_dbt_stats(dbt);
                    probe_emit_window(p,now,ticks,&gpu,&cpu,steps);
                }
                halo_returned_fullscreen=true;
                puts("Halo returned from fullscreen after timedemo completion");
                return probe_timedemo(p,b,ticks,frame);
            }
        }
        puts("FAIL Halo measurement requires fullscreen and audio");
        return 2;
    }
    uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now<p->next_ns) return 0;
    OpticsFrontendStats gpu={0};
    optics_frontend_stats(b->gpu.card,&gpu);
    X86DBTStats cpu=x86_dbt_stats(dbt);
    if (!p->next_ns) {
        p->frames=gpu.frames;
        p->draws=gpu.draws;
        p->steps=steps;
        p->blocks=cpu.blocks;
        p->start_ns=now;
        p->start_ticks=ticks;
        p->flips=gpu.flips;
        p->copies=gpu.screen_copies;
        p->targets=gpu.target_changes;
        p->vblank_reads=gpu.vblank_reads;
        p->vblank_acks=gpu.vblank_acks;
        p->waits=gpu.wait_untils;
    }
    probe_emit_window(p,now,ticks,&gpu,&cpu,steps);
    if (gpu.frames>p->frames) probe_save_fullscreen(b,frame);
    uint64_t elapsed=now-p->start_ns;
    p->next_ns=p->start_ns+(elapsed/1000000000ull+1)*1000000000ull;
    if (elapsed<p->measure_seconds*1000000000ull) return 0;
    if (gpu.frames==p->frames || gpu.draws==p->draws) {
        puts("FAIL Halo window has no rendering activity");
        return 2;
    }
    return probe_timedemo(p,b,ticks,frame);
}
#endif

static int probe_tick(Probe *p,SnowBoard *b,uint64_t guest_ticks,uint8_t *frame,
                      uint64_t steps,X86DBT *dbt)
{
#ifndef PT_XNU_PROFILE
    (void)steps;
    (void)dbt;
#endif
    uint64_t ticks=probe_clock(guest_ticks);
    static const char start[]="U..terminalO....../volumes/ptgpu/test\n";
    // Only the emulated keyboard receives this sequence. Replace the shell
    // so Terminal has no running child to prompt about during logout.
    static const char stop[]="..exec osascript -e 'tell application \"finder\" to shut down'\n";
    static const char again[]="..exec osascript -e 'tell application \"finder\" to restart'\n";
    // Finder Go > Applications, type-select the installed game, then Open.
    static const char launch[]="A....halo..O";
    unsigned seen=p->halo ? 0 : b->sata.bus.gpu_stage;
#ifdef PT_SNOW_NET
    if (check_network) {
        if (seen&128) { puts("FAIL guest IPv4 address"); return 2; }
        if (b->net.fixture && (seen&8)) { puts("FAIL guest HTTP fixture"); return 2; }
        if ((seen&4) && (!b->net.fixture || (seen&16))) {
            if (b->net.fixture) puts("PASS guest TCP request and exact HTTP response via local fixture");
            if (!(seen&2) || !b->net.rx || !b->net.tx || b->net.errors) return 2;
            puts("PASS Snow Leopard USB Ethernet guest IPv4 10.77.0.15 and bidirectional traffic");
            return 1;
        }
        seen=0;
    }
#endif
    if (xnu_check_gfx) {
        // The guest runs guest-gfx.m; each result arrives as numbers and
        // is named here, in the order the suite lists them.
        static const char *const names[GFX_COUNT]={
#define X(id,name,tolerance,outliers) name,
            GFX_TESTS(X)
#undef X
        };
        static const char *const words[]={"FAIL","PASS","SKIP","FAIL"};
        static unsigned told;
        X86Bus *bus=&b->sata.bus;
        while (told<GFX_COUNT && (bus->gfx[told]&0x80000000)) {
            uint32_t word=bus->gfx[told];
            printf("%s gfx %s",words[word&3],names[told]);
            if (word&0x7fffff00) printf(" (worst difference %u, %u pixels out)",word>>8&255,word>>16&0x7fff);
            putchar('\n');
            told++;
        }
        // PT_XNU_GFX_PICTURES=<directory>: keep both pictures of every
        // failed comparison, the one under test on the left.
        const char *keep=getenv("PT_XNU_GFX_PICTURES");
        if (keep && !bus->gfx_pictures) bus->gfx_pictures=calloc(64*8192,4);
        if (bus->gfx_summary&0x80000000) {
            for (unsigned test=0;keep && bus->gfx_pictures && test<GFX_COUNT;test++) {
                if ((bus->gfx[test]&3)!=GFX_FAIL || !(bus->gfx[test]&0x7fffff00)) continue;
                char path[1024];
                snprintf(path,sizeof path,"%s/%02u.ppm",keep,test);
                FILE *f=fopen(path,"wb");
                if (!f) continue;
                fprintf(f,"P6\n%u %u\n255\n",2*GFX_SIDE+4,(unsigned)GFX_SIDE);
                for (unsigned y=GFX_SIDE;y--;) for (unsigned x=0;x<2*GFX_SIDE+4;x++) {
                    unsigned which=x>=GFX_SIDE+4, column=which ? x-GFX_SIDE-4 : x;
                    uint32_t pixel=column<GFX_SIDE ? bus->gfx_pictures[test*8192+which*4096+y*GFX_SIDE+column] : 0x808080;
                    fputc(pixel&255,f); fputc(pixel>>8&255,f); fputc(pixel>>16&255,f);
                }
                fclose(f);
                // And as they arrived, with alpha: RGBA, bottom row first.
                snprintf(path,sizeof path,"%s/%02u.rgba",keep,test);
                if ((f=fopen(path,"wb"))) {
                    fwrite(bus->gfx_pictures+test*8192,4,8192,f);
                    fclose(f);
                }
            }
            unsigned pass=bus->gfx_summary&255, fail=bus->gfx_summary>>8&255, skip=bus->gfx_summary>>16&255;
            bool ok=!fail && told==GFX_COUNT && pass+skip==GFX_COUNT;
            printf("%s Snow Leopard graphics suite: %u passed, %u failed, %u skipped of %u\n",
                   ok ? "PASS" : "FAIL",pass,fail,skip,(unsigned)GFX_COUNT);
            return ok ? 1 : 2;
        }
        seen=0;
    }
    if (xnu_check_audio) {
        if (seen&128) { puts("FAIL guest afplay"); return 2; }
        if ((seen&2) && !p->stage) {
            p->stage=1;
            p->baseline=b->audio.audible;
        }
        if (seen&4) {
            if (p->stage!=1 || b->audio.audible-p->baseline<100) {
                puts("FAIL missing nonzero PCM during playback");
                return 2;
            }
            puts("PASS guest afplay and nonzero USB PCM");
            return 1;
        }
        seen=0;
    }
    for (unsigned stage=p->stage+1; stage<=8; ++stage) {
        if (!(seen & (1u<<stage))) continue;
        static const char *const names[]={"idle","started","Quartz Extreme","accelerated CGL",
            "OpenGL red readback","Core Image cyan readback","guest GPU complete","failure","Quartz Extreme off"};
        printf("Guest GPU %u %s\n",stage,names[stage]);
        if (stage!=p->stage+1 || stage>6) return 2;
        p->stage=stage;
        if (stage==6) {
            if (!p->shutdown && !p->restart) return 1;
            p->at=0;
        }
    }
    const char *sequence=p->stage==6 ? (p->restart ? again : stop) : start;
#ifdef PT_SNOW_BRIDGE
    if (check_sharing) {
        sequence="U..terminalO......open /volumes/pttools/start@command\n";
        if ((p->shutdown || p->restart) && p->submitted) {
            void *reply; unsigned length;
            int status=sb_finish(&reply,&length);
            if (status<0) return 2;
            if (status>0) puts(p->restart ? "Guest accepted restart request" : "Guest accepted shutdown request");
            return 0; // Only an ACPI S5 exit passes this test.
        }
        int done=sharing_tick(b,frame);
        if (done==1 && (p->shutdown || p->restart)) {
            p->submitted=sb_begin(p->restart ? SB_RESTART : SB_SHUTDOWN,NULL,0);
            return p->submitted ? 0 : 2;
        }
        if (done) return done;
    }
#endif
    if (p->halo) {
        sequence=launch;
        if (!sequence[p->at]) {
            // Bound the wait for the process independently of guest idle warp.
            if (!p->pid && !halo_pid) {
                uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                if (!p->launch_start_ns) p->launch_start_ns=now;
                if (now-p->launch_start_ns>=30000000000ull) {
                    puts("FAIL Halo process did not appear within 30 host seconds of the open command");
                    return 2;
                }
            }
            if (!p->pid && halo_pid) {
                p->pid=halo_pid;
                p->deadline=ticks+60000000000ull; // timeout; readiness polling acts sooner
                printf("Guest process Halo pid=%u\n",p->pid);
            }
            if (p->timedemo && p->stage==2) {
                bool ready=b->audio.audible-p->baseline>=44100 &&
                           probe_halo_fullscreen(b);
#ifdef PT_XNU_PROFILE
                if (p->measure_seconds && (ready || p->next_ns || ticks>=p->deadline))
                    return probe_window(p,b,guest_ticks,frame,steps,dbt);
#endif
                if (ready) return probe_timedemo(p,b,ticks,frame);
            }
            if (p->pid && halo_pid!=p->pid) {
                puts("Halo exited during startup");
                return 2;
            }
            // Act as soon as the sheet shows the expected controls on two
            // samples 250 ms apart. The deadline remains as the timeout.
            if (p->pid && p->timedemo && p->stage<2 && ticks>=p->poll && ticks<p->deadline) {
                p->poll=ticks+500000000ull;
                if (!probe_controls(p,b,frame)) p->stable=0;
                else if (++p->stable>=2) {
                    p->stable=0;
                    return probe_timedemo(p,b,ticks,frame);
                }
            }
            if (p->pid && ticks>=p->deadline) {
                if (p->timedemo) return probe_timedemo(p,b,ticks,frame);
                puts("PASS Halo process remained present during launch observation");
                return 1;
            }
            return 0;
        }
    }
    if (ticks<p->next || !sequence[p->at]) return 0;
    if (p->click) return probe_menu(p,b,ticks,frame);
    char c=sequence[p->at++];
    p->next=ticks+(c=='.' ? 2000000000ull : 150000000ull);
    if (c=='.') return 0;
    PtHid *keyboard=b->hid;
    bool command=c=='A' || c=='U' || c=='O';
    if (command) pt_hid_key(keyboard,227,1);
    bool shift=c=='A' || c=='U' || c=='"';
    if (shift) pt_hid_key(keyboard,225,1);
    unsigned key=c=='/' ? 56 : c=='\n' ? 40 : (command ? c-'A' : c-'a')+4;
    if (c==' ') key=44;
    if (c=='@') key=55; // literal period, dots in the script are delays
    if (c=='-') key=45;
    if (c=='\'' || c=='"') key=52;
    if (c=='\n' && p->stage==6) p->submitted=true;
    pt_hid_key(keyboard,key,1);
    pt_hid_key(keyboard,key,0);
    if (shift) pt_hid_key(keyboard,225,0);
    if (command) pt_hid_key(keyboard,227,0);
    return 0;
}
