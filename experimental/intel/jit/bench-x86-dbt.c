// SPDX-License-Identifier: GPL-2.0-or-later
// Native warm-loop cost. Times include checked dispatch but exclude compilation.
#include "x86-dbt.h"
#ifdef NDEBUG
#error This benchmark requires assertions to verify instruction retirement
#endif
#include <assert.h>
#include <stdio.h>
#include <inttypes.h>
#include <string.h>
#include <time.h>

static uint64_t pages[16][512];
static uint8_t watch[65536];
static uint64_t measured, translated;
static bool require_full;

static void account(const char *name, X86DBT *jit, uint64_t before, uint64_t steps)
{
    uint64_t native=x86_dbt_stats(jit).instructions-before;
    assert(native<=steps);
    measured+=steps;
    translated+=native;
    if (require_full && native!=steps)
        fprintf(stderr,"%s precise=%" PRIu64 "\n",name,steps-native);
}

static void measure(const char *name, const uint8_t *code, size_t size, unsigned length)
{
    X86Memory mem={.ram=(uint8_t *)pages,.size=sizeof pages};
    X86System s={.frame={.rip=0x4000,.rflags=2},.cr0=0x80010011,.cr4=544,
                 .code64=true,.efer=0xd00,.segment={0,8,16}};
    X86DBT *jit=x86_dbt_create();
    assert(jit);
    memset(pages[4],0xcc,4096);
    memcpy(pages[4],code,size);
    s.frame.gpr[3]=0x6000;
    s.frame.gpr[6]=0x7000;
    for(unsigned i=0;i<length;i++) assert(x86_system_step(&mem,&s).status==STEP_OK);
    assert(s.frame.rip==0x4000);
    unsigned budget=length*10000;
    for(unsigned i=0;i<16;i++) {
        x86_dbt_run(jit,&mem,&s,budget,watch);
        s.frame.rip=0x4000;
    }
    uint64_t before=x86_dbt_stats(jit).instructions;
    uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    for(unsigned i=0;i<1000;i++) {
        unsigned ran=x86_dbt_run(jit,&mem,&s,budget,watch);
        assert(ran==budget && s.frame.rip==0x4000);
    }
    printf("%s %.3f ns/iteration\n",name,(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start)/1e7);
    account(name,jit,before,(uint64_t)budget*1000);
    x86_dbt_destroy(jit);
}

// Exercise 32-bit sequences across translator revisions, including the
// cost of retrying unsupported instructions through the precise CPU.
static void measure32(const char *name,const uint8_t *code,size_t size,unsigned length)
{
    X86Memory mem={.ram=(uint8_t *)pages,.size=sizeof pages};
    X86System s={.frame={.rip=0x4000,.rflags=2},.cr0=0x80010011,.cr4=544,
                 .mxcsr=0x1f80,.efer=0xd00,.segment={0,27,16}};
    X86DBT *jit=x86_dbt_create();
    assert(jit);
    memset(pages[4],0xcc,4096);
    memcpy(pages[4],code,size);
    s.frame.gpr[3]=0x6000;
    s.frame.gpr[6]=0x7000;
    pages[6][0]=0x7fc01234;
    s.frame.gpr[0]=0xffffffff;
    s.frame.gpr[2]=1;
    const float operands[]={1.0f,0.5f,0.25f};
    for (unsigned j=0;j<3;j++) memcpy(s.xmm[j],&operands[j],4);
    for (unsigned pass=0;pass<2;pass++) {
        unsigned loops=pass ? 250000 : 100;
        unsigned remaining=length*loops;
        uint64_t before=x86_dbt_stats(jit).instructions;
        uint64_t end=s.ticks+remaining;
        uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        while (remaining) {
            unsigned n=x86_dbt_run(jit,&mem,&s,remaining,watch);
            if (!n) {
                assert(x86_system_step(&mem,&s).status==STEP_OK);
                n=1;
            }
            assert(n<=remaining);
            remaining-=n;
        }
        assert(s.ticks==end && s.frame.rip==0x4000);
        if (pass) printf("%s %.3f ns/iteration\n",name,
                         (clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start)/(double)loops);
        if (pass) account(name,jit,before,length*loops);
    }
    x86_dbt_destroy(jit);
}

// Keep the virtual address fixed and alternate two already-accessed leaf
// mappings between dispatches. Neither version may read the old frame.
static void remap(void)
{
    X86Memory mem={.ram=(uint8_t *)pages,.size=sizeof pages};
    X86System s={.frame={.rip=0x4000,.rflags=2},.cr0=0x80010011,.cr4=544,
                 .code64=true,.efer=0xd00,.segment={0,8,16}};
    X86DBT *jit=x86_dbt_create();
    assert(jit);
    s.frame.gpr[3]=0x6000;
    memcpy(pages[4],(uint8_t[]){0x8b,3,0xeb,0xfc},4);
    pages[6][0]=17;
    pages[7][0]=29;
    enum { iterations=50000, steps=128 };
    for (unsigned pass=0;pass<2;pass++) {
        unsigned runs=pass ? iterations : 100;
        X86DBTStats before=x86_dbt_stats(jit);
        uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        for (unsigned i=0;i<runs;i++) {
            unsigned frame=6+(i&1);
            pages[3][6]=frame*4096+0x67;
            unsigned left=steps;
            while (left) {
                unsigned n=x86_dbt_dispatch(jit,&mem,&s,left,watch);
                assert(n && n<=left);
                left-=n;
            }
            assert(s.frame.rip==0x4000 && s.frame.gpr[0]==pages[frame][0]);
        }
        if (pass) {
            uint64_t elapsed=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start;
            printf("remap64 %.3f ns/iteration recoveries=%" PRIu64 "\n",
                   elapsed/(double)runs,x86_dbt_stats(jit).recovered-before.recovered);
            account("remap64",jit,before.instructions,runs*steps);
        }
    }
    pages[3][6]=0x6067;
    x86_dbt_destroy(jit);
}

int main(int argc, char **argv)
{
    require_full=argc==2 && !strcmp(argv[1],"--require-full");
    if (argc>1 && !require_full) return 2;
    for(unsigned i=0;i<3;i++) pages[i][0]=(i+1)*4096+0x67;
    for(unsigned i=0;i<16;i++) pages[3][i]=i*4096+0x67;
    const uint8_t reg[]={0x89,0xc8,0xeb,0xfc};
    const uint8_t loads[]={0x8b,0x03,0x8b,0x4b,4,0x8b,0x53,8,0xeb,0xf6};
    const uint8_t mixed[]={0x8b,0x03,0x8b,0x0e,0xeb,0xfa};
    const uint8_t store[]={0x89,0x03,0xeb,0xfc};
    const uint8_t pair[]={0x89,0xc8,0xeb,0,0x89,0xd1,0xeb,0xf8};
    measure("register",reg,sizeof reg,2);
    measure("loads",loads,sizeof loads,4);
    measure("alternate",mixed,sizeof mixed,3);
    measure("store",store,sizeof store,2);
    measure("pair",pair,sizeof pair,4);
    // Multi-block loops with both loads and stores. Jump offsets of zero
    // force block boundaries without changing the guest data dependencies.
    const uint8_t chain[]={0x8b,3,0xeb,0,0x89,0xc1,0xeb,0,0x89,0xca,0xeb,0,0x89,0xd0,0xeb,0xf0};
    const uint8_t stream[]={0x8b,3,0x89,6,0x8b,0x43,4,0x89,0x46,4,
                            0x8b,0x43,8,0x89,0x46,8,0xeb,0xee};
    measure("chain",chain,sizeof chain,8);
    measure("stream",stream,sizeof stream,7);
    // Copy three bytes within the same page, then loop back.
    const uint8_t local[]={0x0f,0xb6,3,0x88,0x43,16,0x0f,0xb6,0x43,1,0x88,0x43,17,
                           0x0f,0xb6,0x43,2,0x88,0x43,18,0xeb,0xea};
    measure("local",local,sizeof local,7);
    const uint8_t sum[]={0x0f,0xb6,0x43,1,0x48,0x8d,0x14,2,
                         0x0f,0xb6,0x43,2,0x48,0x8d,0x14,2,
                         0x0f,0xb6,0x43,3,0x48,0x8d,0x14,2,
                         0x0f,0xb6,0x43,4,0x48,0x8d,0x14,2,0xeb,0xde};
    measure("byteSum",sum,sizeof sum,9);
    const uint8_t scalar[]={0xf3,0x0f,0x10,3,0xf3,0x0f,0x11,0xc1,0xf3,0x0f,0x11,0x0e,0xeb,0xf2};
    const uint8_t timer[]={0x0f,0xae,0xe8,0x0f,0x31,0x0f,0xae,0xe8,0x0f,0xac,0xd0,8,0xeb,0xf2};
    measure32("scalar32",scalar,sizeof scalar,4);
    assert(pages[7][0]==0x7fc01234);
    // Start with EDX=1 and chase 1 -> 2 -> 1 through [ESI+EDX*4].
    // Each new address depends on the previous load.
    pages[7][0]=UINT64_C(2)<<32;
    pages[7][1]=1;
    const uint8_t indexed[]={0x8b,0x14,0x96,0x8b,0x14,0x96,0xeb,0xf8};
    measure32("indexed32",indexed,sizeof indexed,3);
    pages[3][262]=0x7067;
    const uint8_t conflict[]={0x8b,3,0x8b,0x8b,0,0,0x10,0,0xeb,0xf6};
    measure32("conflict32",conflict,sizeof conflict,3);
    measure32("timer32",timer,sizeof timer,5);
    // ADD/ADC/SBB carry chain and a finite scalar multiply/add recurrence.
    const uint8_t carry[]={0x01,0xd0,0x83,0xd1,0,0x19,0xd2,0xeb,0xf7};
    const uint8_t math[]={0xf3,0x0f,0x59,0xc1,0xf3,0x0f,0x58,0xc2,0xeb,0xf6};
    measure32("carry32",carry,sizeof carry,4);
    measure32("math32",math,sizeof math,3);
    const uint8_t cmp[]={0x0f,0x2e,0xc1,0x0f,0x97,0xc0,0xeb,0xf8};
    measure32("compare32",cmp,sizeof cmp,3);
    const uint8_t absolute[]={0xa1,0,0x60,0,0,0xeb,0xf9};
    measure32("absolute32",absolute,sizeof absolute,2);
    const uint8_t scan[]={0x0f,0xbd,0xc3,0x0f,0xbc,0xc8,0xeb,0xf8};
    const uint8_t convert[]={0xf3,0x0f,0x2a,0xc0,0xeb,0xfa};
    // Reset EDX:EAX every iteration before dividing by EBX.
    const uint8_t divide[]={0x31,0xd2,0xb8,0x67,0x45,0x23,1,0xf7,0xfb,0xeb,0xf5};
    measure32("scan32",scan,sizeof scan,3);
    measure32("convert32",convert,sizeof convert,2);
    measure32("idiv32",divide,sizeof divide,4);
    const uint8_t udivide[]={0x31,0xd2,0xb8,0x67,0x45,0x23,1,0xf7,0xf3,0xeb,0xf5};
    measure32("div32",udivide,sizeof udivide,4);
    const uint8_t round[]={0x66,0x0f,0x3a,8,0xc1,0,0xeb,0xf8};
    const uint8_t pack[]={0x66,0x0f,0x5b,0xc1,0x66,0x0f,0x67,0xc0,0xeb,0xf6};
    const uint8_t narrow[]={0xf3,0x0f,0x5d,0xc1,0xf3,0x0f,0x2c,0xc0,0xeb,0xf6};
    measure32("round32",round,sizeof round,2);
    measure32("pack32",pack,sizeof pack,3);
    measure32("minConvert32",narrow,sizeof narrow,3);
    remap();
    if (require_full) {
        printf("Warm loops translated=%" PRIu64 "/%" PRIu64 " precise=%" PRIu64 "\n",
               translated,measured,measured-translated);
        return translated!=measured;
    }
    return 0;
}
