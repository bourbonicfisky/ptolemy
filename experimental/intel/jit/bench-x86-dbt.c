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

static void measure64(const char *name, const uint8_t *code, size_t size, unsigned length, X86SMP *smp)
{
    X86Memory mem={.ram=(uint8_t *)pages,.size=sizeof pages};
    X86System s={.frame={.rip=0x4000,.rflags=2},.cr0=0x80010011,.cr4=544,
                 .code64=true,.efer=0xd00,.segment={0,8,16},.mxcsr=0x1f80};
    X86DBT *jit=x86_dbt_create();
    assert(jit);
    memset(pages[4],0xcc,4096);
    memcpy(pages[4],code,size);
    s.frame.gpr[3]=0x6000;
    s.frame.gpr[6]=0x7000;
    s.frame.gpr[7]=0x7000;
    s.frame.gpr[13]=0x6000;
    const double operands[]={0.75,0.5,0.25};
    for (unsigned j=0;j<3;j++) memcpy(s.xmm[j],&operands[j],8);
    memcpy(s.xmm[8],&(float){0.5f},4);
    for(unsigned i=0;i<length;i++) assert(x86_system_step(&mem,&s).status==STEP_OK);
    assert(s.frame.rip==0x4000);
    s.smp=smp;
    // Keep each dispatch below the SMP slice limit, including longer loops.
    unsigned batch=10000;
    while (batch>1 && x86_block_budget(&s,length*batch)<length*batch) batch/=2;
    assert(10000000%batch==0);
    unsigned budget=length*batch, rounds=10000000/batch;
    for(unsigned i=0;i<16;i++) {
        x86_dbt_run(jit,&mem,&s,budget,watch);
        s.frame.rip=0x4000;
    }
    uint64_t before=x86_dbt_stats(jit).instructions;
    uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    for(unsigned i=0;i<rounds;i++) {
        unsigned ran=x86_dbt_run(jit,&mem,&s,budget,watch);
        assert(ran==budget && s.frame.rip==0x4000);
    }
    printf("%s %.3f ns/iteration\n",name,(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start)/1e7);
    account(name,jit,before,(uint64_t)budget*rounds);
    x86_dbt_destroy(jit);
}

static void measure(const char *name, const uint8_t *code, size_t size, unsigned length)
{
    measure64(name,code,size,length,NULL);
}

// Stream over 64 points, computing a weighted squared distance to a
// fixed point. Interleave indexed memory, scalar SSE2 and integer work
// so the test also exercises dependencies beyond short copy loops.
static void distances(X86SMP *smp)
{
    uint8_t code[]={
        0xf2,0x0f,0x10,0x04,0x0b,       // movsd xmm0,[rbx+rcx]
        0xf2,0x41,0x0f,0x5c,0x45,24,    // subsd xmm0,[r13+24]
        0xf2,0x0f,0x59,0xc0,            // mulsd xmm0,xmm0
        0xf2,0x0f,0x10,0x4c,0x0b,8,     // movsd xmm1,[rbx+rcx+8]
        0xf2,0x41,0x0f,0x5c,0x4d,32,
        0xf2,0x0f,0x59,0xc9,
        0xf2,0x0f,0x58,0xc1,            // addsd xmm0,xmm1
        0xf2,0x0f,0x10,0x54,0x0b,16,    // movsd xmm2,[rbx+rcx+16]
        0xf2,0x41,0x0f,0x5c,0x55,40,
        0xf2,0x0f,0x59,0xd2,
        0xf2,0x0f,0x58,0xc2,
        0xf2,0x0f,0x59,0x44,0x0b,48,    // mulsd xmm0,[rbx+rcx+48]
        0xf2,0x0f,0x11,0x04,0x0f,       // movsd [rdi+rcx],xmm0
        0x83,0xc1,64,                   // add ecx,64
        0x81,0xe1,0xff,15,0,0,          // and ecx,4095
        0xeb,0};
    code[sizeof code-1]=(uint8_t)(0-sizeof code);
    for (unsigned k=0;k<64;k++) {
        const double point[]={k,2,3,4,6,1,0.5};
        memcpy(&pages[6][8*k],point,sizeof point);
        pages[7][8*k]=0;
    }
    measure64("distanceSMP",code,sizeof code,16,smp);
    for (unsigned k=0;k<64;k++) {
        double dx=(double)k-4, expected=0.5*(dx*dx+20);
        assert(!memcmp(&pages[7][8*k],&expected,sizeof expected));
    }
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
    // Three doubles through the SMP memory path. One worker isolates the
    // cost of ordered guest access from contention with a second worker.
    X86SMP smp;
    assert(x86_smp_init(&smp,2,sizeof pages));
    const uint8_t xyz[]={
        0xf2,0x0f,0x10,0x03, 0xf2,0x0f,0x10,0x4b,8, 0xf2,0x0f,0x10,0x53,16,
        0xf2,0x0f,0x11,0x06, 0xf2,0x0f,0x11,0x4e,8, 0xf2,0x0f,0x11,0x56,16,
        0xeb,0xe2};
    for (unsigned j=0;j<3;j++) pages[6][j]=j+1;
    measure64("xyzSMP",xyz,sizeof xyz,7,&smp);
    assert(!memcmp(pages[6],pages[7],24));
    // Dependent scalar SSE2 arithmetic, including a single-to-double
    // conversion and square followed by accumulation into another XMM.
    const uint8_t recurrence[]={0xf2,0x0f,0x59,0xc1,0xf2,0x0f,0x58,0xc2,0xeb,0xf6};
    const uint8_t square[]={0xf3,0x45,0x0f,0x5a,0xd8,0xf2,0x45,0x0f,0x59,0xdb,
                            0xf2,0x41,0x0f,0x58,0xc3,0xeb,0xef};
    measure64("math64",recurrence,sizeof recurrence,3,&smp);
    measure64("square64",square,sizeof square,4,&smp);
    // Two component-wise products and a sum, with distinct lanes to
    // catch stale registers or swapped inputs in the generated code.
    uint8_t dotPS[]={
        15,16,3, 15,16,0x4b,16, 15,16,0x53,32, 15,16,0x5b,48,
        15,0x59,0xc1, 15,0x59,0xd3, 15,0x58,0xc2, 15,17,7, 0xeb,0};
    uint8_t dotPD[]={
        0x66,15,16,3, 0x66,15,16,0x4b,16, 0x66,15,16,0x53,32, 0x66,15,16,0x5b,48,
        0x66,15,0x59,0xc1, 0x66,15,0x59,0xd3, 0x66,15,0x58,0xc2, 0x66,15,17,7, 0xeb,0};
    dotPS[sizeof dotPS-1]=(uint8_t)(0-sizeof dotPS);
    dotPD[sizeof dotPD-1]=(uint8_t)(0-sizeof dotPD);
    memcpy(pages[6],(float[]){1,2,3,4, 5,6,7,8, -1,2,-3,4, 2,3,4,5},64);
    measure64("dotPS",dotPS,sizeof dotPS,9,&smp);
    assert(!memcmp(pages[7],(float[]){3,18,9,52},16));
    memcpy(pages[6],(double[]){1,2, 5,6, -1,2, 2,3},64);
    measure64("dotPD",dotPD,sizeof dotPD,9,&smp);
    assert(!memcmp(pages[7],(double[]){3,18},16));
    // Cinebench R11.5 loads three adjacent fields into R11D, R9D and ESI.
    // Repeat with matching stores to exercise both sides of the copy.
    const uint8_t fields[]={0x45,0x8b,0x5d,0x28,0x45,0x8b,0x4d,0x2c,0x41,0x8b,0x75,0x30,
                            0xeb,0xf2};
    const uint8_t copy[]={0x45,0x8b,0x5d,0x28,0x45,0x8b,0x4d,0x2c,0x41,0x8b,0x75,0x30,
                          0x44,0x89,0x1f,0x44,0x89,0x4f,4,0x89,0x77,8,0xeb,0xe8};
    pages[6][5]=0xfedcba9876543210ull;
    pages[6][6]=0x89abcdef;
    measure64("fieldsSMP",fields,sizeof fields,4,&smp);
    measure64("copySMP",copy,sizeof copy,7,&smp);
    assert(!memcmp(&pages[6][5],pages[7],12));
    // R11=R13, R9=3*R11, R9+=R11, RAX=R9, R11D^=R9D.
    const uint8_t regs[]={0x4d,0x89,0xeb, 0x4f,0x8d,0x0c,0x5b, 0x4d,0x01,0xd9,
                          0x4c,0x89,0xc8, 0x45,0x31,0xcb, 0xeb,0xee};
    measure64("regsSMP",regs,sizeof regs,6,&smp);
    // Alternate source and destination so each access gets its own check.
    uint8_t ordered[]={0x48,0x8b,0x43,0, 0x48,0x89,0x46,0,
                       0x0f,0x10,0x43,8, 0x0f,0x11,0x46,8, 0xeb,0xee};
    for (unsigned i=0;i<25;i++) ((uint8_t *)pages[6])[i]=(uint8_t)(i+1);
    memset(pages[7],0,25);
    measure64("alignedSMP",ordered,sizeof ordered,5,&smp);
    assert(!memcmp(pages[6],pages[7],24));
    assert(((uint8_t *)pages[7])[24]==0);
    for (unsigned i=3;i<16;i+=4) ordered[i]++;
    memset(pages[7],0,25);
    measure64("oddSMP",ordered,sizeof ordered,5,&smp);
    assert(((uint8_t *)pages[7])[0]==0);
    assert(!memcmp((uint8_t *)pages[6]+1,(uint8_t *)pages[7]+1,24));
    distances(&smp);
    x86_smp_destroy(&smp);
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
    const uint8_t lea[]={
        0x8d,0x04,0x40,          // lea eax,[eax+eax*2]
        0x8d,0x54,0x10,0x08,     // lea edx,[eax+edx+8]
        0x8d,0x42,0xc4,          // lea eax,[edx-60]
        0xeb,0xf4
    };
    measure32("lea32",lea,sizeof lea,4);
    pages[3][262]=0x7067;
    const uint8_t conflict[]={0x8b,3,0x8b,0x8b,0,0,0x10,0,0xeb,0xf6};
    measure32("conflict32",conflict,sizeof conflict,3);
    measure32("timer32",timer,sizeof timer,5);
    // ADD/ADC/SBB carry chain and a finite scalar multiply/add recurrence.
    const uint8_t carry[]={0x01,0xd0,0x83,0xd1,0,0x19,0xd2,0xeb,0xf7};
    const uint8_t math[]={0xf3,0x0f,0x59,0xc1,0xf3,0x0f,0x58,0xc2,0xeb,0xf6};
    measure32("carry32",carry,sizeof carry,4);
    const uint8_t mul8[]={0xf6,0xe2,0xeb,0xfc}; // mul dl
    measure32("mul8",mul8,sizeof mul8,2);
    measure32("math32",math,sizeof math,3);
    // Loop-carried sums with a comparison between the product and the
    // add. EDX=1 and ECX=0, so JNE must always return to the loop head.
    // The low lane adds 0.5 * 0.25 per iteration, exactly representable.
    const uint8_t sumPS[]={0x0f,0x28,0xd9, 0x0f,0x59,0xda, 0x39,0xca,
                           0x0f,0x58,0xc3, 0x75,0xf3};
    const uint8_t sumSS[]={0x0f,0x28,0xd9, 0xf3,0x0f,0x59,0xda, 0x39,0xca,
                           0xf3,0x0f,0x58,0xc3, 0x75,0xf1};
    measure32("sumPS32",sumPS,sizeof sumPS,5);
    measure32("sumSS32",sumSS,sizeof sumSS,5);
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
