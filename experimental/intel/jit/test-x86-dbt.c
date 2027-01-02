// SPDX-License-Identifier: GPL-2.0-or-later
// Differential execution on real AArch64, without an OS image.
#include "x86-dbt.h"
#include "x86-flags.h"
#include <assert.h>
#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef PT_X86_HVF
#include <sys/mman.h>
#endif

static uint64_t pages[16][512], mirror[16][512];
static X86Memory mem, ref;
static X86DBT *jit;
static uint8_t watch[65536];
static unsigned cases;
static uint64_t seed=UINT64_C(0x63bf424b8f1d7de9);

static uint64_t random64(void)
{
    seed^=seed<<13;
    seed^=seed>>7;
    seed^=seed<<17;
    return seed;
}

static X86System cpu(void)
{
    X86System s={.frame={.rip=0x4000,.rflags=2},.cr0=0x80010011,.cr4=544,
                 .code64=true,.efer=0xd00,.segment={0,8,16}};
    for (unsigned i=0;i<16;i++) {
        s.frame.gpr[i]=random64();
        for (unsigned j=0;j<16;j++) s.xmm[i][j]=random64();
    }
    s.frame.gpr[4]=0x9000;
    s.frame.rflags|=random64()&0x8d5;
    return s;
}

static void setup(void)
{
    memset(pages,0,sizeof pages);
    for (unsigned j=0;j<3;j++) pages[j][0]=(j+1)*4096+0x67;
    for (unsigned j=0;j<16;j++) pages[3][j]=j*4096+0x67;
    mem=(X86Memory){.ram=(uint8_t *)pages,.size=sizeof pages};
    ref=(X86Memory){.ram=(uint8_t *)mirror,.size=sizeof mirror};
}

static void install(const uint8_t *code, size_t bytes)
{
    memset(pages[4],0xcc,128);
    memcpy(pages[4],code,bytes);
}

// First execute the reference on a separate copy. This also warms the
// validated RAM translation cache. Require the JIT to retire every step.
static void compare_budget(X86System s, unsigned count, unsigned budget)
{
    X86System expected=s;
    memcpy(mirror,pages,sizeof pages);
    for (unsigned j=0;j<count;j++)
        assert(x86_system_step(&ref,&expected).status==STEP_OK);
    unsigned ran=0;
    for (unsigned heat=0;heat<3 && !ran;heat++) ran=x86_dbt_run(jit,&mem,&s,budget,watch);
#ifdef PT_XNU_PROFILE
    memset(expected.precise_ae,0,8*sizeof *expected.precise_ae);
    // Compare the fence counters across the two execution paths before
    // checking architectural state. Neither path records the other's hits.
    for (unsigned i=0;i<3;i++) {
        assert(s.translated_fences[i]==expected.precise_ae[8+i]);
        s.translated_fences[i]=expected.precise_ae[8+i]=0;
    }
#endif
    if (ran!=count || memcmp(&s,&expected,sizeof s) || memcmp(mirror,pages,sizeof pages)) {
        fprintf(stderr,"case %u retired %u/%u rip=%llx expected=%llx bytes",cases,ran,count,
                s.frame.rip,expected.frame.rip);
        for (int j=0;j<32;j++) fprintf(stderr," %02x",mem.ram[0x4000+j]);
        abort();
    }
    cases++;
}

static void compare(X86System s, unsigned count)
{
    compare_budget(s,count,count);
}

#define RUN(cpu, n, ...) do { const uint8_t code_[]={__VA_ARGS__}; \
    install(code_,sizeof code_); compare(cpu,n); } while (0)

static void high_register_runs(void)
{
    for (unsigned j=0;j<256;j++) {
        X86System s=cpu();
        // R11 is defined, then used as both base and index. R9 is
        // copied out before the 32-bit XOR clears the high half of R11.
        RUN(s,5, 0x4d,0x89,0xeb, 0x4f,0x8d,0x0c,0x5b, 0x4d,0x01,0xd9,
                 0x4c,0x89,0xc8, 0x45,0x31,0xcb);
        // Both inputs live on entry, followed by a spill before a store.
        RUN(s,5, 0x4d,0x29,0xc1, 0x4d,0x01,0xc8, 0x49,0x0f,0xc9,
                 0x4d,0x09,0xc1, 0x4c,0x89,0x0c,0x24);
    }
}

static void arithmetic(void)
{
    static const unsigned ops[]={0,1,4,5,6,7};
    for (unsigned j=0;j<4096;j++) {
        X86System s=cpu();
        unsigned cc=j&15, op=ops[random64()%6];
        uint8_t a=random64(), b=random64();
        uint8_t code[64];
        unsigned len=0;
        for (unsigned t=0;t<4;t++) {
            unsigned n=random64()%4;
            if (n==1) code[len++]=0x66;
            code[len++]=(n==3 ? 0x48 : 0x40)|(random64()&7);
            code[len++]=(op<<3)|(random64()&2)|(n!=0);
            code[len++]=0xc0|(random64()&63);
        }
        code[len++]=0x48;
        code[len++]=0xff;
        code[len++]=0xc0|(a&15);
        code[len++]=0x70|cc;
        code[len++]=b;
        install(code,len);
        compare(s,6);
        RUN(s,4,0x49,0x83,(0xc0|(op<<3)|1),a,0x4d,0x0f,0x40+cc,0xd1,
            0x41,0x0f,0x90+cc,0xc5,0x0f,0x80+cc,b,0,0,0);
        RUN(s,3,0x48,0xc1,0xe0,a,0xc1,0xe9,b,0x49,0xc1,0xfa,1);
        RUN(s,2,0x48,0xc1,0xc0,a,0xc1,0xca,b);
        RUN(s,3,0x39,0xf2,0x49,0xd3,0xc3,0xd3,0xc9);
        RUN(s,2,0x49,0x69,0xd3,a,b,0,0x80,0x6b,0xc0,b);
        RUN(s,2,0x49,0x0f,0xaf,0xc3,0x0f,0xaf,0xd2);
    }
}

static void hot_ops(void)
{
    for (unsigned j=0;j<256;j++) {
        X86System s=cpu();
        s.frame.gpr[1]=j;
        s.frame.gpr[3]=0x6000;
        s.gs_base=0x5000;
        // Zero and masked counts must preserve both high bits and flags.
        RUN(s,2,0x29,0xf2,0xd3,0xe0);
        RUN(s,2,0x48,0x01,0xd6,0x49,0xd3,0xe9);
        RUN(s,1,0x48,0xd3,0xf9);
        RUN(s,2,0x0f,0xb6,0xc4+(j&3),0x0f,0xbe,0xd4+(j&3));
        RUN(s,3,0x48,0x98,0xf7,0xd2,0x49,0xf7,0xd4);
        RUN(s,2,0x66,0x98,0x98);
        RUN(s,1,0x48,0x01,0x03);
        RUN(s,1,0x83,0x6b,8,j);
        RUN(s,1,0x65,0xff,0x04,0x25,0x30,0,0,0);
        RUN(s,1,0xfe,0x0b);
        RUN(s,1,0x48,0x0f,0x40+(j&15),0x03);
        RUN(s,1,0x74+(j&1),0x10);
    }
    X86System s=cpu();
    s.frame.gpr[3]=0x6000;
    pages[6][0]=0x4444;
    RUN(s,1,0xff,0x13); // call [rbx]
    RUN(s,1,0xff,0xd4); // call rsp uses the original stack pointer
    RUN(s,1,0xff,0x23);
    RUN(s,1,0xff,0xe3);
    s.code64=false;
    s.segment[1]=27;
    RUN(s,1,0xff,0x13);
    RUN(s,1,0xff,0xd3);
}

static void retry_hot_ops(void)
{
    X86System s=cpu();
    s.frame.gpr[3]=0x6000;
    pages[6][0]=0x4444;
    RUN(s,1,0xff,0x13);
    pages[6][0]=UINT64_C(1)<<48;
    X86System before=s;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    assert(!memcmp(&s,&before,sizeof s));
    pages[6][0]=0x4444;
    pages[3][8]&=~2u;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    assert(!memcmp(&s,&before,sizeof s));
    pages[3][8]|=2;
    RUN(s,2,0x31,0xc0,0xff,0x23);
    pages[6][0]=UINT64_C(1)<<48;
    assert(x86_dbt_run(jit,&mem,&s,2,watch)==1);
    assert(s.frame.rip==0x4002 && s.frame.gpr[0]==0 && (s.frame.rflags&ZF));
    s=before;
    RUN(s,1,0xff,0x03);
    pages[3][6]&=~2u;
    uint64_t value=pages[6][0];
    assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    assert(pages[6][0]==value && !memcmp(&s,&before,sizeof s));
    pages[3][6]|=2;
}

static void memory(void)
{
    X86System s=cpu();
    s.frame.gpr[3]=0x6000;
    s.frame.gpr[1]=3;
    s.gs_base=0x1000;
    pages[6][1]=0x8fef0180a3aa4fed;
    RUN(s,5,0x48,0x8d,0x44,0x8b,0xfc,0x0f,0xbe,0x00,0x48,0x63,0x53,8,
        0x65,0x48,0x8b,0x73,0,0x66,0x89,0x43,8);
    RUN(s,3,0x48,0x8b,0x43,8,0x48,0x3b,0x43,8,0x74,0x0a);
    RUN(s,1,0x48,0xc7,0x05,0xf5,0x1f,0,0,0xff,0xff,0xff,0xff);
    RUN(s,1,0x55);
    RUN(s,1,0xe8,0x15,0,0,0);
    s.frame.gpr[4]-=8;
    RUN(s,1,0xc3);
    RUN(s,2,0x5e,0x5f);
    s.frame.gpr[5]=0x8000;
    RUN(s,1,0xc9);
    s.code64=false;
    s.segment[1]=27;
    RUN(s,4,0x41,0x4a,0x8b,0x03,0x89,0x43,0x10);
    RUN(s,1,0x68,0xff,0xee,0xaa,0xbb);
    s.frame.gpr[4]-=4;
    RUN(s,1,0xc2,4,0);
}

static void vectors(void)
{
    X86System s=cpu();
    s.frame.gpr[0]=0x6000;
    const uint8_t ops[]={0x63,0x67,0x6b,0xea,0xee,0xf5,0xe5,0xe4,0xd5,0xe8,0xe9,0xec,0xed,0xd8,0xd9,0xdc,0xdd,0x14,0x15,0x60,0x61,0x62,0x68,0x69,0x6a,0x6c,0x6d,0xfc,0xfd,0xfe,0xd4,0xf8,0xf9,0xfa,0xfb,0x74,0x75,0x76,
                         0x54,0x55,0x56,0x57,0xef,0xdb,0xdf,0xeb};
    for (unsigned j=0;j<sizeof ops;j++)
        RUN(s,2,0x66,0x45,0x0f,ops[j],0xd1,0x66,0x44,0x0f,0x7f,0x10);
    RUN(s,2,0xf3,0x90,0x48,0x6b,0x10,0xff);
    for (unsigned j=0;j<256;j++)
        RUN(s,1,0x66,0x0f,0x70,0xc9,j);
    for (unsigned n=0;n<256;n++) {
        for (unsigned op=0x71;op<=0x73;op++) {
            RUN(s,1,0x66,0x0f,op,0xd1,n);
            RUN(s,1,0x66,0x0f,op,0xf1,n);
            if (op!=0x73) RUN(s,1,0x66,0x0f,op,0xe1,n);
        }
        RUN(s,1,0x66,0x0f,0x73,0xd9,n);
        RUN(s,1,0x66,0x0f,0x73,0xf9,n);
        RUN(s,1,0x66,0x0f,0xc5,0xc9,n);
        RUN(s,1,0x66,0x0f,0xc4,0xc9,n);
        X86System mask=cpu();
        RUN(mask,1,0x66,0x0f,0xd7,0xc9);
    }
    RUN(s,1,0x66,0x0f,0xc4,0x08,3);
    RUN(s,1,0x66,0x0f,0xd6,0xc1);
    RUN(s,1,0x66,0x0f,0xd6,0x08);
    RUN(s,1,0xf3,0x0f,0x7e,0xc1);
    RUN(s,1,0xf3,0x0f,0x7e,0x08);
    for (unsigned op=0x6e;op<=0x7e;op+=16) {
        RUN(s,1,0x66,0x0f,op,0xca);
        RUN(s,1,0x66,0x48,0x0f,op,0xca);
        RUN(s,1,0x66,0x0f,op,0x08);
        RUN(s,1,0x66,0x48,0x0f,op,0x08);
    }
    RUN(s,1,0x66,0x0f,0x70,0x10,0x1b);
    RUN(s,1,0xf3,0x90);
    RUN(s,2,0x0f,0xc9,0x49,0x0f,0xcf);
    RUN(s,2,0x0f,0x14,0x08,0x0f,0x15,0xd1);
    RUN(s,1,0x66,0x0f,0xe7,0x10);
    RUN(s,1,0x0f,0x2b,0x08);
    RUN(s,3,0xf3,0x0f,0x6f,0x48,3,0x0f,0x57,0xd1,0x0f,0x11,0x50,1);
    s.cr0|=8;
    assert(!x86_dbt_run(jit,&mem,&s,3,watch));
    s.cr0&=~8u;
    s.frame.gpr[0]++;
    install((uint8_t[]){0x66,0x0f,0x6f,0x00},4);
    for (int j=0;j<4;j++) assert(!x86_dbt_run(jit,&mem,&s,1,watch));
}

static void string_comparisons(void)
{
    setup();
    for (unsigned wide=0;wide<=1;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[6]=0x6000;
        s.frame.gpr[7]=0x7000;
        s.frame.gpr[0]=UINT64_C(0xabababababababab);
        s.frame.gpr[1]=32;
        memset(pages[6],0xab,256);
        memset(pages[7],0xab,256);
        mem.ram[0x7010]=0xcd;
        RUN(s,17,0xf3,0xa6);
        RUN(s,9,0xf3,0x66,0xaf);
        RUN(s,5,0xf3,0xa7);
        if (wide) RUN(s,3,0xf3,0x48,0xaf);
        s.frame.gpr[0]=0xcd;
        RUN(s,17,0xf2,0xae);
        RUN(s,8,0xf2,0xae);
        s.frame.gpr[1]=0;
        RUN(s,1,0xf3,0xa6);
        RUN(s,1,0xf2,0xae);
    }
}

static void strings(void)
{
    X86System s=cpu();
    s.frame.gpr[1]=128;
    s.frame.gpr[6]=0x6000;
    s.frame.gpr[7]=0x6010;
    RUN(s,128,0xf3,0x48,0xab);
    RUN(s,128,0xf3,0x48,0xa5);
    RUN(s,73,0xf3,0xa4);
    RUN(s,128,0xf3,0x66,0xab);
    s.frame.gpr[7]=0x6ff8;
    RUN(s,2,0xf3,0xab);
    s.frame.gpr[7]=0x6080;
    s.deadline=9;
    assert(x86_dbt_run(jit,&mem,&s,128,watch)==9 && s.frame.gpr[1]==119);
    assert(!x86_dbt_run(jit,&mem,&s,128,watch));
    s.deadline=0;
    s.frame.rflags|=DF;
    assert(!x86_dbt_run(jit,&mem,&s,128,watch));
}

// Also present unstructured instruction bytes. Run the reference only
// on instructions the translator actually accepted and completed.
static void decoder(void)
{
    unsigned accepted=0;
    for (unsigned j=0;j<32768;j++) {
        X86System s=cpu();
        s.code64=!!(j&1);
        s.segment[1]=27;
        X86System expected=s;
        uint8_t code[15];
        for (unsigned k=0;k<15;k++) code[k]=random64();
        if (j&2) code[0]=0x0f;
        install(code,sizeof code);
        memcpy(mirror,pages,sizeof pages);
        unsigned ran=0;
        for (unsigned k=0;k<3 && !ran;k++) ran=x86_dbt_run(jit,&mem,&s,1,watch);
        if (!ran) continue;
        assert(ran==1);
        assert(x86_system_step(&ref,&expected).status==STEP_OK);
        if (memcmp(&s,&expected,sizeof s)) {
            fprintf(stderr,"decoder case %u (%u-bit):",j,s.code64 ? 64 : 32);
            for (unsigned k=0;k<15;k++) fprintf(stderr," %02x",code[k]);
            for (unsigned k=0;k<sizeof s;k++)
                if (((uint8_t *)&s)[k]!=((uint8_t *)&expected)[k])
                    fprintf(stderr," offset %u %02x/%02x",k,((uint8_t *)&s)[k],((uint8_t *)&expected)[k]);
            abort();
        }
        assert(!memcmp(mirror,pages,sizeof pages));
        ++accepted;
    }
    assert(accepted>1000);
    cases+=accepted;
}

static void protection(void)
{
    X86System s=cpu();
    s.frame.gpr[3]=0x6000;
    RUN(s,1,0x48,0x89,0x03);
    // A cached write must revalidate permissions at every level, even if
    // the physical address and remaining three entries have not changed.
    for (unsigned level=0;level<4;level++) {
        uint64_t *slot=&pages[level][level==3 ? 6 : 0];
        assert(x86_block_ram(&mem,&s,0x6000,8,true)==mem.ram+0x6000);
        *slot^=2;
        assert(!x86_block_ram(&mem,&s,0x6000,8,true));
        *slot^=2;
    }
    pages[3][6]&=~2u;
    s.frame.gpr[0]++;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    assert(!memcmp(mirror[6],pages[6],4096));
    pages[3][6]=0x6067;
    RUN(s,1,0x48,0x8b,0x03);
    s.frame.gpr[3]=0x6fff;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    s.frame.gpr[3]=0x6000;
    pages[3][6]=0x7067;
    pages[7][0]=0xabcdef;
    X86System remapped=s;
    assert(x86_dbt_run(jit,&mem,&remapped,1,watch)==1);
    assert(remapped.frame.gpr[0]==0xabcdef && remapped.frame.rip==0x4003);
    compare(s,1);
    pages[3][6]=0x6067;
    pages[9][0]=0x4100;
    RUN(s,1,0xc3);
    pages[9][0]=UINT64_C(1)<<48;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    assert(s.frame.gpr[4]==0x9000 && s.frame.rip==0x4000);
    // The destination aliases the page table and then the instruction.
    // Even warm TLB entries cannot authorize an unchecked string loop.
    s.frame.gpr[1]=64;
    s.frame.gpr[7]=0x3000;
    RUN(s,1,0x48,0x89,0x47,0x78);
    install((uint8_t[]){0xf3,0x48,0xab},3);
    for (int j=0;j<4;j++) assert(!x86_dbt_run(jit,&mem,&s,64,watch));
    s.frame.gpr[7]=0x4000;
    RUN(s,1,0x48,0x89,0x47,0x78);
    install((uint8_t[]){0xf3,0x48,0xab},3);
    for (int j=0;j<4;j++) assert(!x86_dbt_run(jit,&mem,&s,64,watch));
}

static void branches(void)
{
    // Each path has a different retirement count. The fallthrough reads
    // RAM, so taking either branch must bypass that operation completely.
    for (unsigned cc=0;cc<16;cc++) {
        uint8_t code[]={0x70+cc,0x30,0x31,0xc0,0x74,0x20,0x48,0x8b,0x03};
        install(code,sizeof code);
        for (unsigned f=0;f<32;f++) {
            X86System s=cpu();
            s.frame.rflags=2 | (f&1 ? OF : 0) | (f&2 ? CF : 0) |
                (f&4 ? ZF : 0) | (f&8 ? SF : 0) | (f&16 ? PF : 0);
            s.frame.gpr[3]=0x20000;
            compare_budget(s,condition(cc,s.frame.rflags) ? 1 : 3,4);
        }
    }
    X86System s=cpu();
    s.frame.gpr[3]=0x6000;
    RUN(s,4,0x31,0xc0,0x75,0x10,0x8b,0x13,0x89,0x43,8);
    s.frame.gpr[3]=0x20000;
    assert(x86_dbt_run(jit,&mem,&s,4,watch)==2);
    assert(s.frame.rip==0x4004 && s.frame.gpr[0]==0 && (s.frame.rflags&ZF));
    // A fusion that would cross a deadline must preserve the first op’s flags.
    s=cpu();
    s.deadline=3;
    compare_budget(s,1,4);
    assert(x86_dbt_run(jit,&mem,&s,4,watch)==1);
    assert(s.frame.rip==0x4002 && (s.frame.rflags&ZF) && s.ticks==1);
    s=cpu();
    install((uint8_t[]){0x31,0xc8,0x31,0xc0,0x90},5);
    compare_budget(s,1,1);
    mem.ram[0x4001]=0xd0;
    compare_budget(s,1,1);
    compare_budget(s,3,3);
}

static void page_reuse(void)
{
    // Warm both the store and its successor on the old mapping. The store
    // retargets this very code page. The previous successor must not run.
    setup();
    X86System s=cpu();
    s.frame.gpr[0]=0x5067;
    s.frame.gpr[3]=0x3020;
    install((uint8_t[]){0x48,0x89,0x03,0x31,0xc0},5);
    memset(pages[5],0xcc,16);
    s.frame.rip=0x4003;
    compare(s,1);
    s.frame.rip=0x4000;
    compare(s,1);
    pages[3][4]=0x4067;
    assert(x86_dbt_run(jit,&mem,&s,2,watch)==1);
    assert(s.frame.rip==0x4003 && s.frame.gpr[0]==0x5067);
    assert(pages[3][4]==0x5067);
    setup();
    // Validate every byte in short, odd-length blocks at the page end.
    for (unsigned size=1;size<=16;size++) {
        s=cpu();
        s.frame.rip=0x5000-size;
        uint8_t *code=mem.ram+s.frame.rip;
        memset(code,0x90,size);
        compare(s,size);
        for (unsigned i=0;i<size;i++) {
            code[i]=0xcc;
            assert(!x86_dbt_run(jit,&mem,&s,size,watch));
            code[i]=0x90;
            compare(s,size);
        }
    }
}

static void exchange_and_shift(void)
{
    setup();
    for (int wide=0;wide<=1;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.rflags|=0x30000;
        RUN(s,1,0x9c);
        s.frame.rflags&=~UINT64_C(0x30000);
        s.frame.gpr[3]=0x6000;
        for (unsigned j=0;j<64;j++) {
            // Alternate success/failure with nonzero upper halves and
            // alias the accumulator with the source in some cases.
            pages[6][0]=random64();
            s.frame.gpr[0]=pages[6][0]^(j&1);
            s.frame.gpr[1]=random64();
            RUN(s,1,0xf0,0x0f,0xb1,0x0b);
            pages[6][0]=s.frame.gpr[0]^(j&1);
            RUN(s,1,0x66,0x0f,0xb1,0x0b);
            pages[6][0]=s.frame.gpr[0]^(j&1);
            RUN(s,1,0xf0,0x0f,0xb0,0x03);
            if (wide) {
                pages[6][0]=s.frame.gpr[0]^(j&1);
                RUN(s,1,0xf0,0x4c,0x0f,0xb1,0x0b);
                RUN(s,1,0x48,0x0f,0xc1,0x0b);
                RUN(s,1,0x48,0xc1,0x3b,1+j%63);
            }
            RUN(s,1,0x0f,0xc0,0x0b);
            RUN(s,1,0xf0,0x66,0x0f,0xc1,0x0b);
            RUN(s,1,0xf0,0x0f,0xc1,0x0b);
            RUN(s,1,0xc1,0x03,1+j%31);
            RUN(s,1,0xc1,0x0b,1+j%31);
            RUN(s,1,0xc1,0x23,1+j%31);
            RUN(s,1,0xd1,0x2b);
            s.frame.gpr[0]=j<3 ? j : random64();
            s.frame.gpr[2]=j<3 ? UINT64_MAX : random64();
            RUN(s,1,0xf7,0xe2);
            RUN(s,1,0xf7,0xe8);
            RUN(s,1,0xf7,0x23);
            RUN(s,1,0xf7,0x2b);
            RUN(s,1,0xf7,0x13);
            RUN(s,1,0xf7,0x1b);
            RUN(s,1,0xf6,0xd9);
            RUN(s,1,0x66,0xf7,0xdb);
            if (wide) {
                RUN(s,1,0x48,0xf7,0xe0);
                RUN(s,1,0x48,0xf7,0xea);
                RUN(s,1,0x48,0xf7,0x23);
                RUN(s,1,0x48,0xf7,0x2b);
                RUN(s,1,0x48,0xf7,0x1b);
            }
        }
        RUN(s,1,0xf0,0x0f,0xb1,0x0b);
        // Even a failed compare requires write access. Retry before any
        // change to flags or accumulator on a revoked or split mapping.
        s.frame.gpr[0]=~pages[6][0];
        pages[3][6]&=~UINT64_C(2);
        X86System before=s;
        assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        assert(!memcmp(&s,&before,sizeof s));
        pages[3][6]|=2;
        s.frame.gpr[3]=0x6ffe;
        before=s;
        assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        assert(!memcmp(&s,&before,sizeof s));
        // These encodings must not become unrestricted native operations.
        const uint8_t rejected[][4]={
            {0xf0,0x90},             // LOCK NOP
            {0xf0,0x0f,0xb1,0xc1},   // LOCK on a register
            {0x66,0x9c},             // unsupported 16-bit PUSHF
        };
        s.frame.gpr[3]=0x6000;
        for (unsigned j=0;j<sizeof rejected/sizeof rejected[0];j++) {
            install(rejected[j],sizeof rejected[j]);
            for (int heat=0;heat<4;heat++)
                assert(!x86_dbt_run(jit,&mem,&s,8,watch));
        }
    }
}

static void cross_page_code(void)
{
    setup();
    X86System s=cpu();
    s.frame.rip=0x4ffe;
    mem.ram[0x4ffe]=0xb8;
    mem.ram[0x4fff]=1;
    pages[3][5]=0x7067;
    pages[7][0]=0x123456;
    compare(s,1);
    pages[7][0]=0xabcdef;
    compare(s,1);
    pages[3][5]=0x8067;
    pages[8][0]=0x123;
    compare(s,1);
    pages[3][5]|=UINT64_C(1)<<63;
    X86System before=s;
    for (unsigned j=0;j<4;j++) assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    assert(!memcmp(&s,&before,sizeof s));
    pages[3][5]=0x8047;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    assert(pages[3][5]==0x8047);
    pages[3][5]=0x8067;
    compare(s,1);
}

static void control_writes(void)
{
    setup();
    X86System s=cpu();
    s.gs_base=0x4000;
    s.segment[5]=0x33;
    s.frame.gpr[0]=0x10000;
    RUN(s,1,0x8e,0xe8);
    s.frame.gpr[0]=0x33;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch) && s.gs_base==0x4000);
    s.frame.gpr[0]=s.cr0|8;
    RUN(s,1,0x0f,0x22,0xc0);
    s.frame.gpr[0]=32;
    RUN(s,1,0x0f,0x22,0xe0);
    s.frame.gpr[0]=4095;
    install((uint8_t[]){0x0f,0x22,0xd8,0x90},4);
    assert(!x86_dbt_run(jit,&mem,&s,4,watch) && !mem.cr3);
    s.frame.gpr[0]=0x8000;
    compare_budget(s,1,4);
    assert(mem.cr3==0x8000 && ref.cr3==mem.cr3);
    setup();
}

static void packed_conversions(void)
{
    setup();
    X86System s=cpu();
    s.mxcsr=0x1f80;
    for (unsigned j=0;j<256;j++) {
        s.frame.gpr[1]=j;
        s.frame.gpr[3]=0x6000;
        RUN(s,1,0x66,0x0f,0xad,0x13);
        RUN(s,1,0x66,0x0f,0xa5,0xd1);
        RUN(s,1,0x0f,0xad,0xd0);
        RUN(s,1,0x48,0x0f,0xa5,0xd0);
        RUN(s,1,0x0f,0xa5,0x13);
        RUN(s,1,0x48,0x0f,0xad,0x13);
        double v[]={j-127.5,-2.75};
        memcpy(s.xmm[1],v,16);
        memcpy(pages[6],v,16);
        memcpy(s.xmm[0],v,16);
        RUN(s,1,0xf2,0x0f,0x70,0xc1,j);
        RUN(s,1,0xf3,0x0f,0x70,3,j);
        RUN(s,1,0xf2,0x0f,0x12,0xc1);
        RUN(s,1,0x0f,0x5b,0xc1);
        RUN(s,1,0x66,0x0f,0x7c,3);
        RUN(s,1,0xf2,0x0f,0x7c,0xc1);
        RUN(s,1,0xf2,0x0f,0xe6,0xc1);
        RUN(s,1,0x66,0x0f,0xe6,3);
        RUN(s,1,0xf3,0x0f,0xe6,0xc1);
        if (j&1) memset(s.xmm[1],255,16);
        RUN(s,1,0x66,0x0f,0xc2,0xc1,j);
        RUN(s,1,0x0f,0xc2,0xc1,j);
        RUN(s,1,0x0f,0xc2,3,j);
    }
    s.frame.gpr[3]=0x6ff8;
    pages[3][7]=0;
    RUN(s,1,0xf3,0x0f,0xe6,3);
    RUN(s,1,0xf2,0x0f,0x12,3);
    double bad[]={0x1p31,1};
    memcpy(s.xmm[1],bad,16);
    X86System before=s;
    install((uint8_t[]){0x66,0x0f,0xe6,0xc1},4);
    for (unsigned j=0;j<4;j++) assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    assert(!memcmp(&s,&before,sizeof s));
    setup();
}

static void protected_bootstrap(void)
{
    setup();
    X86System s=cpu();
    s.code64=false;
    s.cr0=17;
    s.cr4=s.efer=0;
    s.frame.gpr[1]=0xc0000080;
    s.frame.gpr[2]=0;
    s.frame.gpr[0]=0x100;
    RUN(s,1,0x0f,0x30);
    RUN(s,1,0x0f,0x32);
    RUN(s,1,0x0f,0x20,0xc0);
    s.frame.gpr[0]=32;
    RUN(s,1,0x0f,0x22,0xe0);
    s.frame.gpr[3]=0x6000;
    pages[6][0]=UINT64_C(0x7000007f);
    RUN(s,1,0x0f,0x01,0x13);
    RUN(s,1,0x0f,0x01,0x1b);
    s.gdt=0x7000;
    s.gdt_limit=127;
    pages[7][2]=UINT64_C(0x00c092000000ffff);
    s.frame.gpr[0]=16;
    RUN(s,1,0x8e,0xd0);
    s.shadow=true;
    RUN(s,1,0x8e,0xd8);
    s.shadow=false;
    s.cr4=32;
    s.efer=256;
    s.frame.gpr[0]=0x80010011;
    RUN(s,1,0x0f,0x22,0xc0);
    s.cr0=s.frame.gpr[0];
    s.efer|=1024;
    pages[7][1]=UINT64_C(0x00af9b000000ffff);
    pages[9][0]=UINT64_C(0x800004020);
    RUN(s,1,0xcb);
    s.code64=true;
    RUN(s,1,0x0f,0xa2);
    RUN(s,1,0x0f,0x09);
    pages[7][3]=UINT64_C(0x0000890000000067);
    s.frame.gpr[0]=24;
    RUN(s,1,0x0f,0x00,0xd8);
    s.frame.gpr[0]=0;
    RUN(s,1,0x0f,0x00,0xd0);
    s.frame.gpr[1]=s.frame.gpr[2]=0;
    s.frame.gpr[0]=0x6000;
    RUN(s,1,0x0f,0x01,0xc8);
    s.monitor_armed=true;
    s.frame.rflags|=512;
    s.svr=256;
    s.deadline=1000;
    s.lvt[0]=0x40;
    RUN(s,1,0x0f,0x01,0xc9);
    setup();
}

static void state_transitions(void)
{
    setup();
    X86System s=cpu();
    s.gdt=0x7000;
    s.gdt_limit=127;
    pages[7][2]=UINT64_C(0x00c092000000ffff);
    pages[7][3]=UINT64_C(0x00affa000000ffff);
    pages[7][4]=UINT64_C(0x00cff2000000ffff);
    pages[7][5]=UINT64_C(0x00cffa000000ffff);
    pages[7][6]=UINT64_C(0x00cff2123456ffff);
    // 32-bit user context restore. The descriptor table is supervisor-only.
    X86System u=s;
    u.segment[1]=27;
    u.code64=false;
    u.frame.gpr[1]=0x6000;
    pages[3][7]&=~4ull;
    pages[6][5]=35;
    RUN(u,1,0x8e,0x51,0x28);
    assert(x86_dbt_run(jit,&mem,&u,1,watch)==1 && u.segment[2]==35 && u.shadow);
    u.frame.rip=0x4000;
    pages[6][5]=16;
    X86System prior_user=u;
    assert(!x86_block_segment(&u,&mem,0x6028,2,true) && !memcmp(&prior_user,&u,sizeof u));
    assert(!x86_block_segment(&u,&mem,0,2,false));
    assert(!x86_block_segment(&u,&mem,19,3,false));
    assert(!x86_block_segment(&u,&mem,35,1,false));
    pages[3][7]|=4;
    s.frame.gpr[3]=0x6000;
    pages[6][0]=51;
    RUN(s,1,0x8e,0x2b);
    assert(x86_dbt_run(jit,&mem,&s,1,watch)==1 && s.gs_base==0x123456);
    s.frame.rip=0x4000;
    // GS via the first non-null LDT entry. Check the actual base, since
    // both engines intentionally share descriptor interpretation.
    s.ldt=56;
    pages[7][7]=UINT64_C(0x000082006000000f);
    pages[7][8]=0;
    pages[6][1]=UINT64_C(0x00cff2654321ffff);
    s.frame.gpr[0]=15;
    RUN(s,1,0x8e,0xe8);
    assert(x86_dbt_run(jit,&mem,&s,1,watch)==1 && s.gs_base==0x654321 && s.segment[5]==15);
    s.frame.rip=0x4000;
    s.frame.gpr[0]=23;
    X86System invalid=s;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch) && !memcmp(&invalid,&s,sizeof s));
    RUN(s,1,0x8c,0xe8);
    RUN(s,1,0x8c,0x2b);
    s.frame.gpr[0]=16;
    RUN(s,1,0x8e,0xd0);
    pages[6][0]=0;
    RUN(s,1,0x8e,0x03);
    RUN(s,1,0x8e,0x1b);
    RUN(s,1,0x8e,0x23);
    s.frame.gpr[1]=0xc0000101;
    s.frame.gpr[0]=0x123456;
    s.frame.gpr[2]=0;
    RUN(s,1,0x0f,0x30);
    RUN(s,1,0x0f,0x32);
    s.frame.gpr[1]=0x1b;
    RUN(s,1,0x0f,0x32);
    s.frame.gpr[1]=0xdeadbeef;
    invalid=s;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch) && !memcmp(&invalid,&s,sizeof s));
    s.frame.gpr[1]=0x1b;
    s.sysenter[0]=8;
    s.sysenter[1]=0x9000;
    s.sysenter[2]=0xffffff8000100000;
    RUN(s,1,0x0f,0x35);
    s.shadow=true;
    s.pending=0x40;
    s.frame.rflags|=512;
    RUN(s,1,0x0f,0x35);
    s.shadow=false;
    s.pending=0;
    for (unsigned j=0;j<3;j++) {
        // Each IRET frame crosses a page boundary.
        uint64_t frame[]={0x4012,j==0 ? 8 : j==1 ? 27 : 43,0x246,0x8500,j ? 35 : 16};
        s.frame.gpr[4]=0x8fe8;
        memcpy(mem.ram+0x8fe8,frame,sizeof frame);
        RUN(s,1,0x48,0xcf);
    }
    X86System before=s;
    pages[3][9]&=~UINT64_C(1);
    assert(!x86_dbt_run(jit,&mem,&s,1,watch) && !memcmp(&before,&s,sizeof s));
    pages[3][9]|=1;
    pages[9][0]=UINT64_C(1)<<32;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch) && !memcmp(&before,&s,sizeof s));
    s.segment[1]=43;
    s.code64=false;
    RUN(s,1,0x0f,0x34);
    setup();
}

static void fx_transfers(void)
{
    setup();
    X86System s=cpu();
    s.fpu_initialized=true;
    s.fcw=0x37f;
    s.mxcsr=0x1fa0;
    s.ftw=0x53;
    s.fsw=5<<11;
    memset(s.st,0x5a,sizeof s.st);
    for (unsigned j=0;j<8;j++) s.st[j][0]=j;
    s.frame.gpr[3]=0x6f00;
    memset(mem.ram+0x6f00,0xcc,512);
    RUN(s,1,0x48,0x0f,0xae,3);
    for (unsigned j=0;j<8;j++) assert(mem.ram[0x6f20+16*j]==((5+j)&7));
    memset(s.st,0,sizeof s.st);
    assert(mem.ram[0x6f04]==0x53 && mem.ram[0x6f00+416]==0xcc);
    memset(s.xmm,0,sizeof s.xmm);
    RUN(s,1,0x48,0x0f,0xae,0x0b);
    X86System restored=s;
    assert(x86_dbt_run(jit,&mem,&restored,1,watch)==1);
    for (unsigned j=0;j<8;j++) assert(restored.st[j][0]==j);
    X86System before=s;
    mem.ram[0x6f00+27]=1;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch) && !memcmp(&before,&s,sizeof s));
    s.frame.gpr[3]++;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    for (unsigned wide=0;wide<=1;wide++) {
        s.segment[1]=wide ? 8 : 27;
        s.code64=wide;
        s.frame.gpr[3]=0x6ffe;
        RUN(s,1,0x0f,0xae,0x1b);
        RUN(s,1,0x0f,0xae,0x13);
        s.cr0|=8;
        assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        RUN(s,1,0x0f,0xae,0x3b);
        s.cr0&=~UINT64_C(8);
        RUN(s,1,0x99);
        RUN(s,1,0x66,0x99);
        if (wide) RUN(s,1,0x48,0x99);
    }
    setup();
}

static void syscall_transitions(void)
{
    setup();
    X86System s=cpu();
    s.segment[1]=0x2b;
    s.efer|=1;
    s.lstar=0xffffff8000123456;
    s.star=UINT64_C(0x001b000800000000);
    s.sfmask=0x700;
    s.frame.rflags|=0x10200;
    install((uint8_t[]){0x0f,0x05},2);
    compare_budget(s,1,8);
    s.lstar=UINT64_C(1)<<48;
    assert(!x86_dbt_run(jit,&mem,&s,8,watch) && s.segment[1]==0x2b);
    s.frame.gpr[1]=0x4000;
    s.frame.gpr[11]=0x246;
    install((uint8_t[]){0x48,0x0f,0x07},3);
    assert(!x86_dbt_run(jit,&mem,&s,8,watch));
    s.segment[1]=8;
    compare_budget(s,1,8);
    s.frame.gpr[11]|=0x100;
    assert(!x86_dbt_run(jit,&mem,&s,8,watch) && s.segment[1]==8);
}

static void descriptor_and_shadow(void)
{
    setup();
    for (unsigned wide=0;wide<2;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=27;
        s.gdt=0x123456789abcdef0;
        s.idt=0xfedcba9876543210;
        s.gdt_limit=0xabcd;
        s.idt_limit=0x4321;
        s.frame.gpr[3]=0x6043;
        RUN(s,1,0x0f,0x01,0x03);
        RUN(s,1,0x0f,0x01,0x0b);
        s.frame.gpr[3]=0x6ffc;
        assert(!x86_dbt_run(jit,&mem,&s,8,watch));
        s.frame.gpr[3]=0x6043;
        s.segment[1]=8;
        assert(!x86_dbt_run(jit,&mem,&s,8,watch));
    }
    X86System s=cpu();
    s.shadow=true;
    s.frame.rflags|=512;
    s.pending=0x40;
    install((uint8_t[]){0xeb,0xfe},2);
    compare_budget(s,1,8);
    assert(x86_dbt_run(jit,&mem,&s,8,watch)==1 && !s.shadow);
    assert(!x86_dbt_run(jit,&mem,&s,8,watch));
    s.shadow=true;
    s.frame.gpr[3]=0x10000;
    install((uint8_t[]){0x89,3},2);
    assert(!x86_dbt_run(jit,&mem,&s,8,watch) && s.shadow);
}

static void device_moves(void)
{
    setup();
    X86System s=cpu();
    s.frame.gpr[3]=0x6020;
    pages[3][6]=0xfee00067;
    install((uint8_t[]){0x8b,3,0x90},3);
    compare_budget(s,1,2);
    assert(s.apic_reads==0);
    assert(x86_dbt_run(jit,&mem,&s,2,watch)==1);
    assert(s.apic_reads==1 && s.frame.rip==0x4002);
    s.frame.rip=0x4000;
    s.segment[1]=27;
    assert(!x86_dbt_run(jit,&mem,&s,2,watch));
    assert(s.apic_reads==1);
    s.segment[1]=8;
    s.frame.gpr[3]++;
    assert(!x86_dbt_run(jit,&mem,&s,2,watch));
    assert(s.apic_reads==1);

    install((uint8_t[]){0x89,3,0x90},3);
    s.frame.gpr[3]=0x6380;
    s.frame.gpr[0]=UINT64_C(0xdeadbeef00000042);
    s.ticks=123;
    compare_budget(s,1,2);
    assert(x86_dbt_run(jit,&mem,&s,2,watch)==1);
    assert(s.timer_initial==0x42 && s.timer_start==123 && s.frame.rip==0x4002);
    assert(s.frame.gpr[0]==UINT64_C(0xdeadbeef00000042));
    s.frame.rip=0x4000;
    s.segment[1]=27;
    s.frame.gpr[0]=17;
    assert(!x86_dbt_run(jit,&mem,&s,2,watch) && s.timer_initial==0x42);
}

static void retry_one(X86System s,const uint8_t *code,unsigned len)
{
    install(code,len);
    memcpy(mirror,pages,sizeof pages);
    X86System expected=s;
    assert(x86_system_step(&ref,&expected).status==STEP_OK);
    assert(x86_dbt_dispatch(jit,&mem,&s,1,watch)==1);
    if (memcmp(&s,&expected,sizeof s) || memcmp(mirror,pages,sizeof pages)) {
        fprintf(stderr,"retry %02x %02x %02x mxcsr=%x/%x ram=%d\n",code[0],code[1],code[2],s.mxcsr,expected.mxcsr,memcmp(mirror,pages,sizeof pages));
        for (size_t z=0;z<sizeof s;z++) if (((uint8_t *)&s)[z]!=((uint8_t *)&expected)[z]) fprintf(stderr,"%zu %x vs %x\n",z,((uint8_t *)&s)[z],((uint8_t *)&expected)[z]);
        abort();
    }
    cases++;
}
#define RETRY_ONE(s,...) do { const uint8_t op_[]={__VA_ARGS__}; retry_one(s,op_,sizeof op_); } while (0)

static void fault_delivery(void)
{
    setup();
    X86System s=cpu();
    s.idt=0x5000;
    s.idt_limit=4095;
    for (unsigned vector=0;vector<256;vector++)
        pages[5][vector*2]=UINT64_C(0x00008e0000084100);
    s.frame.gpr[3]=0x6000;
    s.mxcsr=0x1f80;
    s.fpu_initialized=true;
    s.fcw=0x37f;
    pages[3][6]=0;
    // Missing vs read-only RMW pages have distinct fault codes and
    // leave RIP at the start of the instruction in the exception frame.
    RETRY_ONE(s,0x83,3,1);
    assert(pages[8][506]==0 && pages[8][507]==0x4000);
    pages[3][6]=0x6065;
    RETRY_ONE(s,0x83,3,1);
    assert(pages[8][506]==3);
    pages[3][6]=0;
    RETRY_ONE(s,0xf2,0x0f,0x59,3);
    s.ftw=1;
    RETRY_ONE(s,0xd8,3);
    RETRY_ONE(s,0xdf,0x2b);
    s.frame.gpr[1]=4;
    s.frame.gpr[7]=0x6000;
    RETRY_ONE(s,0xf3,0xab);
    s.shadow=true;
    RETRY_ONE(s,0xcd,0xff);
    s.shadow=false;
    s.pending=0x40;
    s.frame.rflags|=512;
    RETRY_ONE(s,0x90);
    s.pending=0;
    s.cr0|=8;
    RETRY_ONE(s,0x0f,0x59,3);
    // TS alone permits FWAIT. MP enables lazy context restoration (#NM).
    RUN(s,1,0x9b);
    s.cr0|=2;
    RETRY_ONE(s,0x9b);
    assert(pages[8][507]==0x4000);
    pages[5][16*2]=UINT64_C(0x00008e0000084200);
    s.cr0|=32;
    s.fsw=128;
    assert(x86_wait_vector(&s)==7);
    RETRY_ONE(s,0x9b);
    s.cr0&=~UINT64_C(8);
    assert(x86_wait_vector(&s)==16);
    RETRY_ONE(s,0x9b);
    assert(pages[8][507]==0x4000);
    s.fsw=0;
    s.cr0|=4;
    RUN(s,1,0x9b);

    // Reproduce the 32-bit FWAIT / FNSTSW AX boundary with a kernel TSS.
    s.cr0=(s.cr0&~UINT64_C(4))|10;
    s.code64=false;
    s.segment[1]=27;
    s.segment[2]=35;
    s.gdt=0x7000;
    s.gdt_limit=127;
    s.tr=40;
    pages[7][1]=UINT64_C(0x00af9b000000ffff);
    pages[7][5]=UINT64_C(0x00008b0060000067);
    pages[3][6]=0x6067;
    pages[6][0]=UINT64_C(0x9000)<<32;
    RETRY_ONE(s,0x9b,0xdf,0xe0);
    assert(pages[8][507]==0x4000 && pages[8][508]==27);
    assert(x86_dbt_dispatch(jit,&mem,&s,1,watch)==1 && s.frame.rip==0x4100 && s.code64);
    setup();
}

static void guarded_paths(void)
{
    for (unsigned wide=0;wide<2;wide++) {
        setup();
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[3]=0x6ffa;
        s.fcw=0x37f;
        s.fpu_initialized=true;
        s.mxcsr=0x1f80;
        pages[3][7]=0x9027;
        memset(s.xmm[1],0x69,16);
        RETRY_ONE(s,0xf3,0x0f,0x7f,0x0b);
        assert((pages[3][7]&64) && mem.ram[0x6fff]==0x69 && mem.ram[0x9009]==0x69);
        RETRY_ONE(s,0xf3,0x0f,0x6f,3);
        pages[3][7]&=~UINT64_C(2);
        install((uint8_t[]){0xf3,0x0f,0x7f,3},4);
        memcpy(mirror,pages,sizeof pages);
        X86System before=s;
        assert(!x86_dbt_dispatch(jit,&mem,&s,1,watch));
        assert(!memcmp(&s,&before,sizeof s) && !memcmp(mirror,pages,sizeof pages));
        pages[3][7]=0x7067;
        s.frame.gpr[3]=0x6000;
        RUN(s,1,0xff,0x33);
        RUN(s,1,0x92);
        RUN(s,1,0x66,0x69,0xc0,0xff,0xff);
        RUN(s,1,0xf6,0xe4);
        RUN(s,1,0xf6,0xeb);
        RUN(s,1,0x66,0xf7,0xe3);
        RUN(s,1,0x66,0xf7,0x2b);
        RUN(s,1,0xf0,0x0f,0xc7,0x0b);
        if (wide) {
            RUN(s,1,0x48,0x0f,0xc7,0x0b);
            RUN(s,1,0xe6,0x21);
            RUN(s,1,0xe4,0x21);
        }
        // 32-bit shifts by a count that is zero after masking
        s.frame.gpr[1]=0x12340020;
        s.frame.gpr[0]=wide ? 0x1122334455667788ull : 0x55667788;
        for (unsigned modrm=0xc0;modrm<=0xf8;modrm+=8) {
            if (modrm==0xf0 || modrm==0xd0 || modrm==0xd8) continue; // RCL and RCR are stepped
            RUN(s,1,0xd3,modrm);
            RUN(s,1,0xc1,modrm,32);
        }
        RUN(s,1,0x0f,0xa5,0xd0);
        RUN(s,1,0x0f,0xad,0xd0);
        s.frame.gpr[1]=5;
        RUN(s,1,0xd3,0x23);
        s.frame.gpr[1]=0;
        pages[3][6]&=~UINT64_C(2);
        RUN(s,1,0xd3,0x23);
        RUN(s,1,0xc1,0x23,0);
        pages[3][6]|=2;
        s.frame.gpr[6]=0x6000;
        s.frame.gpr[7]=0x7000;
        RUN(s,1,0xa5);
        RUN(s,1,0xaa);
        RUN(s,1,0xab);
        RUN(s,1,0xfd);
        pages[3][6]&=~UINT64_C(96);
        RETRY_ONE(s,0xc7,3,0x44,0x33,0x22,0x11);
        assert((pages[3][6]&96)==96);
        for (unsigned j=0;j<16;j++) {
            s.mxcsr=0x1f80 | ((j&3)<<13) | ((j&4)<<4) | ((j&8)<<12);
            uint32_t v[]={1,0x80000003,0x40000001,0x7f7fffff};
            memcpy(s.xmm[0],v,16);
            memcpy(s.xmm[1],v,16);
            memcpy(pages[6],v,16);
            RETRY_ONE(s,0x0f,0x59,0xc1);
            RETRY_ONE(s,0x0f,0x58,3);
            RETRY_ONE(s,0xf3,0x0f,0x2d,0xc1);
            RETRY_ONE(s,0xf2,0x0f,0x2c,3);
            RETRY_ONE(s,0x0f,0x5b,0xc1);
            RETRY_ONE(s,0x66,0x0f,0x5b,3);
            RETRY_ONE(s,0x0f,0x5f,0xc1);
            RETRY_ONE(s,0x0f,0x5d,3);
            RETRY_ONE(s,0x66,0x0f,0xda,3);
            RETRY_ONE(s,0x66,0x0f,0xde,0xc1);
            RETRY_ONE(s,0x66,0x0f,0xe0,3);
            RETRY_ONE(s,0x66,0x0f,0xf4,3);
            RETRY_ONE(s,0x66,0x0f,0x66,3);
            RETRY_ONE(s,0x0f,0x52,3);
            RETRY_ONE(s,0xf3,0x0f,0x53,3);
        }
        s.mxcsr=0x1f80;
        for (unsigned j=0;j<8;j++) {
            s.fsw=j<<11;
            s.ftw=0;
            RUN(s,4,0xd9,0xe8,0xd9,0xe8,0xd8,0xc1,0xde,0xc9);
            RUN(s,4,0xd9,0xeb,0xd9,0xfe,0xd9,0xfc,0x9b);
            RUN(s,3,0xd9,0xe8,0xd9,0xe8,0xde,0xf9);
            RUN(s,1,0xdf,0xe0);
            RUN(s,1,0xd9,0x3b);
            RUN(s,1,0xd9,0x2b);
            RUN(s,1,0xdf,3);
            RUN(s,1,0xdf,0x2b);
            s.ftw=1<<j;
            memset(s.st[j],0,10);
            s.st[j][7]=128;
            s.st[j][8]=255;
            s.st[j][9]=63;
            pages[6][0]=0x40000000;
            RUN(s,1,0xd8,3);
            RUN(s,1,0xd8,0x0b);
            RUN(s,1,0xda,3);
            RUN(s,1,0xde,3);
        }
    }
    setup();
}

static void stack_transfers(void)
{
    setup();
    for (unsigned wide=0;wide<2;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[3]=0x6000;
        s.fcw=0x37f;
        s.fpu_initialized=true;
        for (unsigned j=0;j<32;j++) {
            pages[6][0]=random64();
            pages[6][1]=random64();
            s.fsw=(j&7)<<11;
            RUN(s,5,0xd9,0xe8,0xd9,0xee,0xd9,0xc9,0xd9,0xc1,0xdd,0xda);
            RUN(s,5,0xd9,0xe8,0xd9,0xe0,0xd9,0xee,0xdb,0xe9,0xdf,0xf1);
            RUN(s,5,0xd9,0xee,0xd9,0xe8,0xda,0xc1,0xdb,0xd9,0xd9,0xe1);
            RUN(s,2,0xd9,3,0xd9,0x5b,16);
            RUN(s,2,0xdd,3,0xdd,0x5b,16);
            s.fcw=0x37f|((j&3)<<10);
            RUN(s,2,0xdd,3,0xdb,0x53,16);
            RUN(s,2,0xdd,3,0xdb,0x5b,16);
            RUN(s,2,0xdd,3,0xdb,0x4b,16);
            RUN(s,2,0xdd,3,0xdd,0x4b,16);
            RUN(s,2,0xdd,3,0xdf,0x7b,16);
            RUN(s,2,0xdd,3,0xdf,0x5b,16);
            s.fcw=0x37f;
            RUN(s,2,0xdb,3,0xdd,0x53,16);
            RUN(s,2,0xdb,0x2b,0xdb,0x7b,16);
            RUN(s,2,0xdb,3,0xd9,0x5b,16);
        }
        s.ftw=255;
        X86System before=s;
        assert(!x86_dbt_run(jit,&mem,&s,2,watch));
        assert(!memcmp(&s,&before,sizeof s));
        s.ftw=0;
        s.cr0|=8;
        before=s;
        assert(!x86_dbt_run(jit,&mem,&s,2,watch));
        assert(!memcmp(&s,&before,sizeof s));
    }
}

// Independent known answers for the conversion used by both CPU paths.
static void integer_store_boundaries(void)
{
    setup();
    X86System s=cpu();
    s.fpu_initialized=true;
    s.frame.gpr[3]=0x6000;
    const struct { double x; int32_t result[4]; } vectors[]={
        { 0.5,{0,0,1,0}}, {-0.5,{0,-1,0,0}},
        { 1.5,{2,1,2,1}}, {-1.5,{-2,-2,-1,-1}},
        { 2.5,{2,2,3,2}}, {-2.5,{-2,-3,-2,-2}},
        { 2147483647.75,{INT32_MIN,INT32_MAX,INT32_MIN,INT32_MAX}},
        {-2147483648.,{INT32_MIN,INT32_MIN,INT32_MIN,INT32_MIN}}
    };
    for (unsigned j=0;j<sizeof vectors/sizeof *vectors;j++) {
        memcpy(pages[6],&vectors[j].x,8);
        for (unsigned r=0;r<4;r++) {
            s.fcw=0x37f|(r<<10);
            RUN(s,2,0xdd,3,0xdb,0x5b,16);
            assert((int32_t)pages[6][2]==vectors[j].result[r]);
            RUN(s,2,0xdd,3,0xdb,0x4b,16);
            assert((int32_t)pages[6][2]==vectors[j].result[3]);
        }
    }
    // An unmasked invalid conversion must not pop or touch its destination.
    s.fcw=0x37e;
    s.ftw=1;
    s.st[0][7]=0x80;
    s.st[0][8]=0x1e;
    s.st[0][9]=0x40; // +2^31
    X86System before=s;
    pages[6][2]=UINT64_MAX;
    install((uint8_t[]){0xdb,0x5b,16},3);
    for (unsigned j=0;j<4;j++) assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    assert(!memcmp(&s,&before,sizeof s) && pages[6][2]==UINT64_MAX);
}

static void round_vectors(void)
{
    setup();
    X86System s=cpu();
    s.frame.gpr[3]=0x6000;
    for (unsigned j=0;j<64;j++) {
        s.mxcsr=0x1f80|((j>>4)<<13);
        float f[]={-0.5f,0.75f,-1.5f,2.5f};
        double d[]={-2.5,1.5};
        memcpy(s.xmm[1],f,16);
        memcpy(pages[6],d,16);
        RUN(s,1,0x66,0x0f,0x3a,8,0xc1,j);
        RUN(s,1,0x66,0x0f,0x3a,9,3,j);
        RUN(s,1,0x66,0x0f,0x3a,10,0xc1,j);
        RUN(s,1,0x66,0x0f,0x3a,11,3,j);
        for (unsigned k=0;k<16;k++) s.xmm[1][k]=random64();
        RUN(s,1,0x66,0x0f,0x3a,8,0xc9,j);
        RUN(s,1,0x66,0x0f,0x3a,9,0xc1,j);
        const uint32_t special[]={0x80000000,0xff800000,0x7f800001,1};
        memcpy(s.xmm[1],special,16);
        s.mxcsr|=64;
        RUN(s,1,0x66,0x0f,0x3a,8,0xc1,j);
    }
}

static void variable_shifts(void)
{
    setup();
    X86System s=cpu();
    s.frame.gpr[3]=0x6000;
    s.cr0|=8;
    RUN(s,1,0x0f,0x06);
    s.cr0&=~UINT64_C(8);
    const unsigned ops[]={0xd1,0xd2,0xd3,0xe1,0xe2,0xf1,0xf2,0xf3};
    for (unsigned j=0;j<256;j++) {
        RUN(s,1,0x66,0x0f,0x3a,15,0xc1,j);
        RUN(s,1,0x66,0x0f,0x3a,15,3,j);
        uint64_t count=j<128 ? j : j==255 ? UINT64_MAX : UINT64_C(1)<<40 | (j&127);
        memcpy(s.xmm[1],&count,8);
        pages[6][0]=count;
        for (unsigned k=0;k<8;k++) {
            RUN(s,1,0x66,0x0f,ops[k],0xc1);
            RUN(s,1,0x66,0x0f,ops[k],3);
        }
    }
}

static void float_conversions(void)
{
    setup();
    X86System s=cpu();
    s.mxcsr=0x1f84;
    s.frame.gpr[3]=0x6000;
    for (unsigned j=0;j<16;j++) {
        float v[]={1.5f,2.5f,0x1p-149f,2147483520.f};
        for (unsigned k=0;k<4;k++) if (j&(1u<<k)) v[k]=-v[k];
        memcpy(s.xmm[1],v,16);
        memcpy(pages[6],v,16);
        RUN(s,1,0x0f,0x50,0xc1);
        RUN(s,1,0x66,0x0f,0x50,0xc1);
        RUN(s,1,0x66,0x0f,0x5b,0xc1);
        RUN(s,1,0xf3,0x0f,0x5b,3);
        RUN(s,1,0xf3,0x0f,0x2c,0xc1);
        RUN(s,1,0xf3,0x48,0x0f,0x2d,3);
        double d=j&1 ? -3.75 : 2.5;
        memcpy(s.xmm[1],&d,8);
        RUN(s,1,0xf2,0x48,0x0f,0x2c,0xc1);
        RUN(s,1,0xf2,0x0f,0x2d,0xc1);
    }
    memset(s.xmm[1],255,16);
    X86System before=s;
    assert(!x86_dbt_run(jit,&mem,&s,1,watch) && !memcmp(&s,&before,sizeof s));
    install((uint8_t[]){0x66,0x0f,0x5b,0xc1},4);
    assert(!x86_dbt_run(jit,&mem,&s,1,watch) && !memcmp(&s,&before,sizeof s));
}

static void fp_branch_flags(void)
{
    setup();
    // CMP and Jcc straddle an SSE instruction that can itself retry.
    // Exercise both branch directions and signed/unsigned comparisons.
    for (unsigned j=0;j<64;j++) {
        X86System s=cpu();
        s.mxcsr=0x1f80;
        if (j&1) s.frame.gpr[1]=s.frame.gpr[0];
        static const uint8_t branches[]={0x74,0x75,0x72,0x73,0x7c,0x7d,0x7e,0x7f};
        uint8_t branch=branches[(j>>1)&7];
        memcpy(s.xmm[0],(float[]){-1,0,2,-3},16);
        memcpy(s.xmm[1],(float[]){2,1,0,4},16);
        RUN(s,3,0x39,0xc8, 0xf3,0x0f,0x58,0xc1, branch,5);
        RUN(s,4,0x39,0xc8, 0x0f,0x58,0xc1, 0x0f,0x28,0xc8, branch,5);
        memcpy(s.xmm[0],(double[]){-1,2},16);
        memcpy(s.xmm[1],(double[]){2,-3},16);
        RUN(s,3,0x39,0xc8, 0xf2,0x0f,0x59,0xc1, branch,5);
        RUN(s,3,0x39,0xc8, 0x66,0x0f,0x59,0xc1, branch,5);
    }
    // The comparison must survive even when arithmetic exits to the
    // interpreter. Only the CMP should retire, including on a bad high lane.
    X86System s=cpu();
    s.mxcsr=0x1f80;
    memset(s.xmm[0],0,16);
    memset(s.xmm[1],0xff,16);
    const uint8_t scalar[]={0x39,0xc8,0xf3,0x0f,0x58,0xc1,0x75,5};
    install(scalar,sizeof scalar);
    compare_budget(s,1,3);
    for (unsigned wide=0;wide<2;wide++) {
        unsigned width=wide ? 8 : 4;
        const uint8_t ps[]={0x39,0xc8,0x0f,0x58,0xc1,0x75,5};
        const uint8_t pd[]={0x39,0xc8,0x66,0x0f,0x58,0xc1,0x75,5};
        install(wide ? pd : ps,wide ? sizeof pd : sizeof ps);
        uint64_t inf=wide ? UINT64_C(0x7ff0000000000000) : 0x7f800000;
        for (unsigned off=0;off<16;off+=width) {
            memset(s.xmm[1],0,16);
            memcpy(s.xmm[1]+off,&inf,width);
            compare_budget(s,1,3);
        }
    }
}

static void packed_retries(void)
{
    setup();
    for (unsigned wide=0;wide<2;wide++) {
        unsigned width=wide ? 8 : 4;
        uint64_t max=wide ? UINT64_C(0x7fefffffffffffff) : 0x7f7fffff;
        uint64_t sign=UINT64_C(1)<<(8*width-1);
        X86System s=cpu();
        s.mxcsr=0x1f80;
        for (unsigned j=0;j<16;j+=width) {
            memcpy(s.xmm[15]+j,&max,width);
            memcpy(s.xmm[9]+j,&max,width);
        }
        // Accept the largest finite exponents even when the result overflows.
        if (wide) {
            RUN(s,1,0x66,0x45,0x0f,0x59,0xff);
            RUN(s,1,0x66,0x45,0x0f,0x5e,0xf9);
        } else {
            RUN(s,1,0x45,0x0f,0x59,0xff);
            RUN(s,1,0x45,0x0f,0x5e,0xf9);
        }
        // One bad lane must leave all XMM registers and MXCSR intact.
        // Check the interpreter result as well as the exact retry state.
        uint64_t inf=max+1, nan=inf+1;
        const struct { unsigned op; uint64_t dst,src; } bad[]={
            {0x59,max,inf}, {0x59,sign|inf,max},
            {0x59,max,nan}, {0x59,sign|nan,max},
            {0x5e,max,inf}, {0x5e,nan,max}, {0x5e,0,sign}, {0x5e,sign,0}
        };
        for (unsigned off=0;off<16;off+=width) {
            for (unsigned j=0;j<sizeof bad/sizeof *bad;j++) {
                X86System t=s;
                memcpy(t.xmm[15]+off,&bad[j].dst,width);
                memcpy(t.xmm[9]+off,&bad[j].src,width);
                const uint8_t code[]={0x66,0x45,0x0f,bad[j].op,0xf9};
                unsigned skip=wide ? 0 : 1;
                retry_one(t,code+skip,sizeof code-skip);
                X86System before=t;
                assert(!x86_dbt_run(jit,&mem,&t,1,watch));
                assert(!memcmp(&t,&before,sizeof t));
            }
        }
    }
}

static void packed_math(void)
{
    setup();
    X86System s=cpu();
    s.mxcsr=0x1f80;
    s.frame.gpr[3]=0x6000;
    const float x[]={1,2,0x1p-149f,0x1.fffffep127f},y[]={3,0,0.5f,4};
    const double a[]={1,0x1p-1074},b[]={3,0.5};
    for (unsigned j=0;j<256;j++) {
        RUN(s,1,0x0f,0xc6,0xc1,j);
        RUN(s,1,0x66,0x0f,0xc6,0xc1,j);
    }
    for (unsigned j=0;j<4;j++) {
        float f=j&1 ? -0.f : 1.f, g=j&2 ? 0.f : 2.f;
        memcpy(s.xmm[0],&f,4);
        memcpy(s.xmm[1],&g,4);
        RUN(s,1,0xf3,0x0f,0x5d,0xc1);
        RUN(s,1,0xf3,0x0f,0x5f,0xc1);
        double d=f,h=g;
        memcpy(s.xmm[0],&d,8);
        memcpy(pages[6],&h,8);
        RUN(s,1,0xf2,0x0f,0x5d,3);
        RUN(s,1,0xf2,0x0f,0x5f,3);
    }
    const unsigned ops[]={0x51,0x58,0x59,0x5c,0x5e};
    for (unsigned j=0;j<5;j++) {
        unsigned op=ops[j];
        memcpy(s.xmm[0],x,16);
        memcpy(s.xmm[1],y,16);
        memcpy(pages[6],y,16);
        RUN(s,1,0x0f,op,0xc1);
        RUN(s,1,0x0f,op,0x03);
        memcpy(s.xmm[0],a,16);
        memcpy(s.xmm[1],b,16);
        memcpy(pages[6],b,16);
        RUN(s,1,0x66,0x0f,op,0xc1);
        RUN(s,1,0x66,0x0f,op,0x03);
        memcpy((uint8_t*)pages[6]+8,&(uint64_t){UINT64_C(0x7ff8000000000001)},8);
        X86System before=s;
        assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        assert(!memcmp(&s,&before,sizeof s));
    }
    for (unsigned pre=0xf2;pre<=0xf3;pre++) {
        for (unsigned j=0;j<4;j++) {
            uint64_t vals[]={0,UINT64_C(0x3ff000003f800000),UINT64_C(0xbfe00000bf800000),UINT64_C(0x7ff800007fc01234)};
            memcpy(s.xmm[1],vals+j,8);
            for (unsigned m=0;m<8;m++)
                RUN(s,1,pre,0x0f,0xc2,0xc1,m);
            if (j<3) RUN(s,1,pre,0x0f,0x5a,0xc1);
            if (j<2) RUN(s,1,pre,0x0f,0x51,0xc1);
        }
    }
}

// The first load and store miss their respective slice TLBs. The next
// pair must use a different nonzero offset on the same translated pages.
static void indexed_transfers(void)
{
    for (unsigned wide=0;wide<2;wide++) {
        setup();
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[3]=0x6021;
        s.frame.gpr[6]=0x7035;
        for (unsigned j=0;j<4;j++) pages[6][4+j]=random64();
        RUN(s,4,0x8b,3,0x89,6,0x8b,0x4b,4,0x89,0x4e,4);
        RUN(s,4,0x0f,0xb6,3,0x88,6,0x0f,0xb7,0x4b,7,0x66,0x89,0x4e,9);
        if (wide) RUN(s,4,0x48,0x8b,3,0x48,0x89,6,0x48,0x8b,0x4b,8,0x48,0x89,0x4e,8);
    }
}

static void address_widths(void)
{
    setup();
    X86System s=cpu();
    s.frame.gpr[3]=UINT64_C(0x12345678fffffff0);
    s.frame.gpr[1]=UINT64_C(0xabcdef0100000004);
    s.frame.gpr[9]=s.frame.gpr[1];
    s.frame.gpr[11]=s.frame.gpr[3];
    // LEA with a 64-bit destination exposes any missing zero-extension.
    RUN(s,1,0x67,0x48,0x8d,0x03);
    RUN(s,1,0x67,0x48,0x8d,0x43,0x20);
    RUN(s,1,0x67,0x48,0x8d,0x43,0xe0);
    RUN(s,1,0x67,0x48,0x8d,0x83,0,0,0,0x80);
    RUN(s,1,0x67,0x48,0x8d,0x04,0x25,0,0,0,0x80);
    for (unsigned scale=0;scale<4;scale++) {
        unsigned sib=(scale<<6)|0x0b;
        RUN(s,1,0x48,0x8d,0x04,sib);
        RUN(s,1,0x67,0x48,0x8d,0x04,sib);
        RUN(s,1,0x67,0x4b,0x8d,0x04,sib);
        RUN(s,1,0x67,0x4b,0x8d,0x44,sib,0xf0);
        // Destination overlaps the index or base, including 32-bit wrap.
        RUN(s,1,0x8d,0x4c,sib,0x20);
        RUN(s,1,0x48,0x8d,0x9c,sib,0,0,0,0x80);
        RUN(s,1,0x67,0x48,0x8d,0x4c,sib,0xf0);
    }
    s.code64=false;
    s.segment[1]=27;
    s.gs_base=0x6000;
    pages[6][0]=0x11223344;
    RUN(s,1,0x65,0x8b,0x04,0x8b); // GS:[ebx+ecx*4] wraps to GS:[0]
    RUN(s,1,0x89,0x83,0x10,0x60,0,0);
}

static void narrow_and_flags(void)
{
    setup();
    X86System s=cpu();
    // Signed and unsigned overflow boundaries, including multiplication
    // by -1 at the signed minimum. Preserve non-product flags from ADD.
    const uint16_t factors[]={0,1,2,0x7f,0x80,0xff,0x7fff,0x8000,0xffff};
    for (unsigned a=0;a<sizeof factors/sizeof *factors;a++) {
        for (unsigned b=0;b<sizeof factors/sizeof *factors;b++) {
            X86System p=s;
            p.frame.gpr[0]=(p.frame.gpr[0]&~UINT64_C(0xffff))|factors[a];
            p.frame.gpr[2]=(p.frame.gpr[2]&~UINT64_C(0xffff))|factors[b];
            RUN(p,2,0x01,0xc9,0xf6,0xe2);
            RUN(p,2,0x01,0xc9,0xf6,0xea);
            RUN(p,2,0x01,0xc9,0x66,0xf7,0xe2);
            RUN(p,2,0x01,0xc9,0x66,0xf7,0xea);
        }
    }
    s.frame.gpr[3]=0x6001;
    for (unsigned op=0;op<8;op++) {
        if (op==2 || op==3 || op==6) continue;
        for (unsigned n=1;n<16;n++) {
            s.frame.gpr[0]=random64();
            pages[6][0]=random64();
            RUN(s,1,0x66,0xc1,0xc0+(op<<3),n);
            RUN(s,1,0x66,0xc1,3+(op<<3),n);
            if (n<8) {
                RUN(s,1,0xc0,0xc0+(op<<3),n);
                RUN(s,1,0xc0,3+(op<<3),n);
            }
        }
    }
    for (unsigned op=0x12;op<=0x17;op++) {
        if (op==0x14 || op==0x15) continue;
        RUN(s,1,0x66,0x0f,op,0x0b);
        RUN(s,1,0x0f,op,0x0b);
        if (!(op&1)) RUN(s,1,0x0f,op,0xc1);
    }
    s.frame.gpr[3]=0x6040;
    s.frame.gpr[1]=-5;
    for (unsigned op=0xa3;op<=0xbb;op+=8) {
        RUN(s,1,0x0f,op,0xc8);
        RUN(s,1,0x66,0x0f,op,0x0b);
        RUN(s,1,0x0f,op,0x0b);
        RUN(s,1,0x48,0x0f,op,0x0b);
        if (op!=0xa3) RUN(s,1,0xf0,0x0f,op,0x0b);
    }
    RUN(s,1,0xf0,0x0f,0xba,0x2b,33);
    RUN(s,1,0xf0,0x83,0x03,1);
    RUN(s,1,0xf0,0x48,0xff,0x03);
    for (unsigned j=0;j<16;j++) RUN(s,1,0x0f,0x90+j,0x03);
    for (unsigned j=0;j<6;j++) {
        RUN(s,1,0x8c,3+(j<<3));
        RUN(s,1,0x8c,0xc0+(j<<3));
    }
    RUN(s,1,0x87,0xc1);
    RUN(s,1,0x86,0x0b);
    RUN(s,1,0x48,0x87,0x0b);
    RUN(s,1,0x66,0x87,0x0b);
    RUN(s,1,0x0f,0x20,0xc0);
    RUN(s,1,0x0f,0x20,0xd1);
    RUN(s,1,0x0f,0x20,0xd9);
    RUN(s,1,0x0f,0x20,0xe1);
    s.kernel_gs_base=0x6000;
    RUN(s,1,0x0f,0x01,0xf8);
    for (unsigned j=4;j<8;j++) {
        RUN(s,1,0x0f,0x94,0xc0+j);
        RUN(s,1,0xf6,0xc0+j,0x7f);
        RUN(s,1,0x80,0xc0+j,0xff);
        RUN(s,1,0xc0,0xe0+j,3);
        RUN(s,1,0x88,0xc4+(j<<3));
        RUN(s,1,0x0f,0xb6,0xc0+j);
        RUN(s,1,0x40,0x0f,0xb6,0xc0+j);
    }
    s.frame.rflags|=512|DF;
    RUN(s,2,0xfa,0xfc);
    RUN(s,1,0xfb);
    s.frame.rflags&=~UINT64_C(512);
    RUN(s,1,0xfb);
    s.pending=0x80;
    pages[9][0]=0x202;
    install((uint8_t[]){0x9d,0x90},2);
    compare_budget(s,1,2);
    for (unsigned bit=0;bit<3;bit++) {
        pages[9][0]=(uint64_t[]){0x100,0x4000,0x40000}[bit];
        X86System before=s;
        assert(!x86_dbt_run(jit,&mem,&s,2,watch));
        assert(!memcmp(&s,&before,sizeof s));
    }
    pages[9][0]=0x202;
    s.segment[1]=27;
    compare_budget(s,1,2);
    pages[9][0]=0x3203;
    compare_budget(s,1,2);
    s.code64=false;
    compare_budget(s,1,2);
}

static void integer_vectors(void)
{
    setup();
    const uint64_t values[]={0,1,2,0x8000,0x1000001,0x7fffffff,0x80000000,
        UINT32_MAX,UINT64_MAX,UINT64_C(1)<<63,(UINT64_C(1)<<53)+1,INT64_MAX};
    for (unsigned wide=0;wide<2;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[3]=0x6003;
        for (unsigned j=0;j<sizeof values/sizeof *values;j++) {
            s.frame.gpr[1]=values[j];
            memcpy(mem.ram+0x6003,&values[j],8);
            s.mxcsr=0x1f81;
            for (unsigned op=0xbc;op<=0xbd;op++) {
                RUN(s,1,0x0f,op,0xc1);
                RUN(s,1,0x0f,op,0xc9);
                RUN(s,1,0x0f,op,0x03);
                RUN(s,1,0x66,0x0f,op,0xc1);
                RUN(s,1,0xf3,0x0f,op,0xc1);
                RUN(s,1,0xf3,0x0f,op,0x03);
                if (wide) RUN(s,1,0x48,0x0f,op,0xc1);
                if (wide) RUN(s,1,0xf3,0x48,0x0f,op,0xc1);
            }
            for (unsigned pre=0xf2;pre<=0xf3;pre++) {
                RUN(s,1,pre,0x0f,0x2a,0xc1);
                RUN(s,1,pre,0x0f,0x2a,0x03);
                if (wide) {
                    RUN(s,1,pre,0x48,0x0f,0x2a,0xc1);
                    RUN(s,1,pre,0x48,0x0f,0x2a,0x03);
                }
            }
        }
        s.mxcsr=0x3f80;
        install((uint8_t[]){0xf3,0x0f,0x2a,0xc1},4);
        X86System before=s;
        for (unsigned n=0;n<4;n++) assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        assert(!memcmp(&before,&s,sizeof s));
    }
}

// Rounded halves worked out by hand, not taken from the interpreter.
static void word_averages(void)
{
    setup();
    X86System s=cpu();
    static const uint16_t a[]={0,1,0xffff,0xffff,1,0x7fff,0x8000,0x1234}, b[]={1,1,0xffff,0,2,0x8000,0x8001,0x1235},
        want[]={1,1,0xffff,0x8000,2,0x8000,0x8001,0x1235};
    memcpy(s.xmm[0],a,16);
    memcpy(s.xmm[1],b,16);
    install((uint8_t[]){0x66,0x0f,0xe3,0xc1},4);
    unsigned ran=0;
    for (unsigned heat=0;heat<3 && !ran;heat++) ran=x86_dbt_run(jit,&mem,&s,1,watch);
    assert(ran==1 && !memcmp(s.xmm[0],want,16));
}

static void graphics_vectors(void)
{
    static const uint8_t ops[]={0x00,0x01,0x02,0x04,0x29,0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f,0x40};
    setup();
    for (unsigned wide=0;wide<2;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[3]=0x6000;
        for (unsigned n=0;n<24;n++) {
            for (unsigned x=0;x<8;x++) for (unsigned j=0;j<2;j++) {
                uint64_t v=random64();
                if (n&1) v&=UINT64_C(0x8f0f8f0f8f0f8f0f); // table indices
                if (n%8==2) v=x&1 ? UINT64_C(0x807f80807fff8080) : UINT64_MAX; // the ends of the ranges
                memcpy((uint8_t *)s.xmm[x]+8*j,&v,8);
            }
            uint64_t v[2]={random64(),random64()&UINT64_C(0x8f0f8f0f8f0f8f0f)};
            memcpy(mem.ram+0x6000,v,16);
            for (unsigned j=0;j<sizeof ops;j++) {
                RUN(s,1,0x66,0x0f,0x38,ops[j],0xc1);
                RUN(s,1,0x66,0x0f,0x38,ops[j],0xd2);
                RUN(s,1,0x66,0x0f,0x38,ops[j],0x1b);
                if (wide) RUN(s,1,0x66,0x45,0x0f,0x38,ops[j],0xc1);
            }
            for (unsigned op=0xe0;op<=0xe3;op+=3) { // PAVGB, PAVGW
                RUN(s,1,0x66,0x0f,op,0xc1);
                RUN(s,1,0x66,0x0f,op,0xd2);
                RUN(s,1,0x66,0x0f,op,0x1b);
                if (wide) RUN(s,1,0x66,0x45,0x0f,op,0xc1);
            }
            for (unsigned op=0x12;op<=0x16;op+=4) {
                RUN(s,1,0xf3,0x0f,op,0xc1);
                RUN(s,1,0xf3,0x0f,op,0xd2);
                RUN(s,1,0xf3,0x0f,op,0x1b);
            }
            static const uint8_t moves[]={0x15,0x16,0x17,0x22};
            for (unsigned j=0;j<sizeof moves;j++) for (unsigned lane=0;lane<9;lane+=1+n%3) {
                RUN(s,1,0x66,0x0f,0x3a,moves[j],0xc1,lane);
                RUN(s,1,0x66,0x0f,0x3a,moves[j],0xd6,lane);
                RUN(s,1,0x66,0x0f,0x3a,moves[j],0x13,lane);
                if (!wide) continue;
                RUN(s,1,0x66,0x48,0x0f,0x3a,moves[j],0xc1,lane);
                RUN(s,1,0x66,0x4d,0x0f,0x3a,moves[j],0xd6,lane);
                RUN(s,1,0x66,0x48,0x0f,0x3a,moves[j],0x13,lane);
            }
            s.frame.gpr[0]=random64();
            s.frame.gpr[1]=random64();
            s.frame.gpr[1]=(s.frame.gpr[1]&~UINT64_C(255)) | n*3;
            if (!wide) { s.frame.gpr[0]=(uint32_t)s.frame.gpr[0]; s.frame.gpr[1]=(uint32_t)s.frame.gpr[1]; }
            for (unsigned field=0;field<2;field++) {
                RUN(s,1,0x66,0xd3,0xc0+8*field);
                RUN(s,1,0x66,0xd3,0x03+8*field);
                RUN(s,1,0xd2,0xc0+8*field);
                RUN(s,1,0xd2,0xc4+8*field);
                RUN(s,1,0xd2,0x03+8*field);
            }
        }
    }
}

// Two-operand MMX instructions, by the opcode after 0F.
static const uint8_t mmx_two[]={
    0x60,0x61,0x62,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6f,0x74,0x75,0x76,
    0xd1,0xd2,0xd3,0xd4,0xd5,0xd8,0xd9,0xda,0xdb,0xdc,0xdd,0xde,0xdf,0xe0,0xe1,0xe2,
    0xe3,0xe4,0xe5,0xe8,0xe9,0xea,0xeb,0xec,0xed,0xee,0xef,0xf1,0xf2,0xf3,0xf4,0xf5,
    0xf6,0xf8,0xf9,0xfa,0xfb,0xfc,0xfd,0xfe};

static uint64_t mmx_value(unsigned n)
{
    static const uint64_t edge[]={0,1,15,16,31,32,63,64,65,UINT64_MAX,UINT64_C(0x8000800080008000),
        UINT64_C(0x7fff7fff7fff7fff),UINT64_C(0x8000000080000000),UINT64_C(0x7f7f80807fff8001),
        UINT64_C(0x0000010000000000),UINT64_C(0x00ff0100ff00fffe)};
    return n%3 ? random64() : edge[random64()%(sizeof edge/sizeof *edge)];
}

static void mmx_state(X86System *s, unsigned n)
{
    for (unsigned k=0;k<8;k++) {
        uint64_t v=mmx_value(n+k);
        memcpy(s->st[k],&v,8);
        s->st[k][8]=(uint8_t)random64();
        s->st[k][9]=(uint8_t)random64();
    }
    s->ftw=(uint8_t)random64();
    s->fsw=(uint16_t)(random64()&0x7f00);
    s->fpu_initialized=true;
    s->fcw=0x37f;
    s->mxcsr=0x1f80;
    for (unsigned k=0;k<16;k++) for (unsigned j=0;j<4;j++) {
        float f=(float)(int32_t)random64()/(float)(1u<<(random64()%31));
        memcpy(s->xmm[k]+4*j,&f,4);
    }
}

// cmp ecx,7; movq mm0,mm1; paddw mm0,mm2; emms; psrld mm3,mm0; cvtps2pi mm3,xmm1;
// emms; jnz over: pxor mm4,mm4; over: movq mm5,mm1; ud2. Both ways to the last
// MMX instruction find the registers empty, only one through another.
static const uint8_t mmx_branch[]={0x83,0xf9,0x07, 0x0f,0x6f,0xc1, 0x0f,0xfd,0xc2, 0x0f,0x77,
    0x0f,0xd2,0xd8, 0x0f,0x2d,0xd9, 0x0f,0x77, 0x75,0x03, 0x0f,0xef,0xe4, 0x0f,0x6f,0xe9, 0x0f,0x0b};

static void mmx_vectors(void)
{
    setup();
    for (unsigned n=0;n<48;n++) for (unsigned wide=0;wide<2;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        if (!wide) for (unsigned k=0;k<8;k++) s.frame.gpr[k]=(uint32_t)s.frame.gpr[k];
        s.frame.gpr[3]=0x6000+(n%5)*3; // also unaligned
        mmx_state(&s,n);
        for (unsigned j=0;j<8;j++) { uint64_t v=mmx_value(n+j); memcpy(mem.ram+0x6000+8*j,&v,8); }
        for (unsigned j=0;j<sizeof mmx_two;j++) {
            RUN(s,1,0x0f,mmx_two[j],0xc1);
            RUN(s,1,0x0f,mmx_two[j],0xd2);
            RUN(s,1,0x0f,mmx_two[j],0x3b);
            if (wide) RUN(s,1,0x4d,0x0f,mmx_two[j],0xc1); // REX does not reach MMX registers
        }
        for (unsigned op=0x71;op<=0x73;op++) for (unsigned kind=2;kind<=6;kind+=2) {
            if (op==0x73 && kind==4) continue;
            static const uint8_t counts[]={0,1,7,15,16,24,31,32,63,64,255};
            for (unsigned j=0;j<sizeof counts;j++) RUN(s,1,0x0f,op,0xc0|kind<<3|(n&7),counts[j]);
        }
        unsigned imm=(unsigned)random64()&255;
        RUN(s,1,0x0f,0x70,0xd1,imm);
        RUN(s,1,0x0f,0x70,0xc0,imm);
        RUN(s,1,0x0f,0x70,0x13,imm);
        RUN(s,1,0x0f,0xc4,0xd0,imm);
        RUN(s,1,0x0f,0xc4,0x13,imm);
        RUN(s,1,0x0f,0xc5,0xc2,imm);
        RUN(s,1,0x0f,0xd7,0xca);
        RUN(s,1,0x0f,0x6e,0xc8);
        RUN(s,1,0x0f,0x6e,0x0b);
        RUN(s,1,0x0f,0x7e,0xc8);
        RUN(s,1,0x0f,0x7e,0x0b);
        RUN(s,1,0x0f,0x7f,0xc8);
        RUN(s,1,0x0f,0x7f,0x0b);
        RUN(s,1,0x0f,0xe7,0x0b);
        RUN(s,1,0x0f,0x77);
        RUN(s,1,0x0f,0x2a,0xca);
        for (unsigned op=0x2c;op<=0x2d;op++) RUN(s,1,0x0f,op,0xca);
        for (unsigned j=0;j<2;j++) {
            float f=(float)(int32_t)random64()/65536.f;
            memcpy(mem.ram+0x6020+4*j,&f,4);
        }
        s.frame.gpr[3]=0x6020;
        RUN(s,1,0x0f,0x2a,0x0b);
        for (unsigned op=0x2c;op<=0x2d;op++) RUN(s,1,0x0f,op,0x0b);
        if (wide) {
            RUN(s,1,0x48,0x0f,0x6e,0xc8);
            RUN(s,1,0x49,0x0f,0x6e,0xc9);
            RUN(s,1,0x48,0x0f,0x6e,0x0b);
            RUN(s,1,0x48,0x0f,0x7e,0xc8);
            RUN(s,1,0x41,0x0f,0x7e,0xc9);
            RUN(s,1,0x48,0x0f,0x7e,0x0b);
            RUN(s,1,0x44,0x0f,0x2a,0xca);
            RUN(s,1,0x41,0x0f,0x2d,0xca);
            RUN(s,1,0x44,0x0f,0xc5,0xca,imm);
            RUN(s,1,0x44,0x0f,0xd7,0xca);
            RUN(s,1,0x41,0x0f,0xc4,0xd1,imm);
        }
        // A comparison before MMX still decides a branch after it, and the
        // x87 state is as after single steps when EMMS comes in between.
        s.frame.gpr[1]=n&1 ? 7 : 6;
        install(mmx_branch,sizeof mmx_branch);
        compare_budget(s,n&1 ? 10 : 9,64);
    }
    // Out of range, and not a number: the interpreter's, with the invalid flag.
    X86System s=cpu();
    mmx_state(&s,1);
    static const uint32_t odd[]={0x4f000000,0xcf000001,0x7fc00000,0x7f800000,0xff800000};
    for (unsigned j=0;j<sizeof odd/sizeof *odd;j++) for (unsigned lane=0;lane<2;lane++) {
        X86System one=s;
        memcpy(one.xmm[2]+4*lane,&odd[j],4);
        install((uint8_t[]){0x0f,0x2d,0xca},3);
        X86System before=one;
        for (unsigned n=0;n<3;n++) assert(!x86_dbt_run(jit,&mem,&one,1,watch));
        assert(!memcmp(&before,&one,sizeof one));
        assert(x86_dbt_precise_step(jit,&mem,&one).status==STEP_OK);
        uint32_t got;
        memcpy(&got,one.st[1]+4*lane,4);
        assert(got==0x80000000u && (one.mxcsr&1));
    }
    // Lazy FPU switching and the translator's own x87 form: not translated,
    // and nothing changed.
    for (unsigned j=0;j<3;j++) {
        X86System one=s;
        if (j<2) one.cr0|=j ? 4 : 8;
        else { one.fast_x87=true; one.st_fp64_mask=4; one.st_fp64[2]=1.5; }
        install((uint8_t[]){0x0f,0xfd,0xca},3);
        X86System before=one;
        for (unsigned n=0;n<3;n++) assert(!x86_dbt_run(jit,&mem,&one,1,watch));
        assert(!memcmp(&before,&one,sizeof one));
        if (j<2) continue;
        assert(x86_dbt_precise_step(jit,&mem,&one).status==STEP_OK);
        assert(!one.st_fp64_mask && one.ftw==0xff && one.st[1][9]==0xff);
    }
}

static void division_other_widths(void)
{
    setup();
    X86System s=cpu();
    s.frame.gpr[3]=0x6000;
    for (unsigned i=0;i<96;i++) {
        uint64_t d=random64()|1;
        s.frame.gpr[1]=pages[6][0]=d;
        s.frame.gpr[0]=random64();
        s.frame.gpr[2]=random64()%d;
        RUN(s,1,0x48,0xf7,0xf1);
        RUN(s,1,0x48,0xf7,0x33);
        s.frame.gpr[2]=(int64_t)s.frame.gpr[0]<0 ? UINT64_MAX : 0;
        RUN(s,1,0x48,0xf7,0xf9);
        s.frame.gpr[2]=random64()%((uint16_t)d);
        RUN(s,1,0x66,0xf7,0xf1);
        s.frame.gpr[0]&=~UINT64_C(0xff00);
        RUN(s,1,0xf6,0xf1);
    }
    s.frame.gpr[2]=UINT64_C(1)<<63;
    s.frame.gpr[0]=0;
    s.frame.gpr[1]=UINT64_MAX;
    install((uint8_t[]){0x48,0xf7,0xf9},3);
    X86System before=s;
    for (int n=0;n<4;n++) assert(!x86_dbt_run(jit,&mem,&s,1,watch));
    assert(!memcmp(&before,&s,sizeof s));
}

static void division32(void)
{
    setup();
    for (unsigned wide=0;wide<2;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[3]=0x6003;
        for (unsigned j=0;j<256;j++) {
            uint32_t divisor=(uint32_t)random64()|3;
            s.frame.gpr[0]=random64();
            s.frame.gpr[1]=divisor;
            s.frame.gpr[2]=random64()%divisor;
            memcpy(mem.ram+0x6003,&divisor,4);
            RUN(s,1,0xf7,0xf1);
            RUN(s,1,0xf7,0x33);
            s.frame.gpr[2]=(int32_t)s.frame.gpr[0]<0 ? UINT64_MAX : 0;
            if (divisor==UINT32_MAX && (uint32_t)s.frame.gpr[0]==0x80000000) continue;
            RUN(s,1,0xf7,0xf9);
            RUN(s,1,0xf7,0x3b);
        }
        s.frame.gpr[0]=41;
        s.frame.gpr[2]=0;
        RUN(s,1,0xf7,0xf0);
        s.frame.gpr[2]=UINT32_MAX;
        s.frame.gpr[0]=UINT32_MAX-40;
        RUN(s,1,0xf7,0xfa);
        // The last ADD would normally make the XOR flags dead. An IDIV
        // error must expose the XOR flags and leave EDX:EAX untouched.
        s.frame.gpr[0]=17;
        s.frame.gpr[2]=0;
        s.frame.gpr[1]=3;
        RUN(s,3,0x31,0xf6,0xf7,0xf9,0x01,0xc8);
        s.frame.gpr[1]=0;
        X86System expected=s,actual=s;
        assert(x86_system_step(&mem,&expected).status==STEP_OK);
        assert(x86_dbt_run(jit,&mem,&actual,3,watch)==1);
        assert(!memcmp(&actual,&expected,sizeof actual));

        // A memory divisor can fail at either the load or quotient guard.
        memcpy(mem.ram+0x6003,&(uint32_t){3},4);
        RUN(s,1,0xf7,0x3b);
        memcpy(mem.ram+0x6003,&(uint32_t){0},4);
        actual=s;
        assert(!x86_dbt_run(jit,&mem,&actual,1,watch));
        assert(!memcmp(&actual,&s,sizeof actual));
        s.frame.gpr[3]=0x6fff;
        actual=s;
        assert(!x86_dbt_run(jit,&mem,&actual,1,watch));
        assert(!memcmp(&actual,&s,sizeof actual));

        // Division errors retry at the original RIP before either GPR changes.
        for (unsigned op=0xf1;op<=0xf9;op+=8) {
            install((uint8_t[]){0xf7,op},2);
            for (unsigned j=0;j<3;j++) {
                s.frame.gpr[0]=0;
                s.frame.gpr[2]=j==2 ? 0x80000000 : 1;
                s.frame.gpr[1]=j==2 ? UINT32_MAX : j;
                X86System before=s;
                if (op==0xf1 && j==2) continue;
                for (unsigned n=0;n<4;n++) assert(!x86_dbt_run(jit,&mem,&s,1,watch));
                assert(!memcmp(&s,&before,sizeof s));
            }
        }
    }
}

static void absolute_moves(void)
{
    setup();
    pages[6][0]=UINT64_C(0x8badf00d12345678);
    for (unsigned wide=0;wide<=1;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.gs_base=0x1000;
        for (unsigned op=0xa0;op<=0xa3;op++) {
            if (wide) {
                RUN(s,1,op,1,0x60,0,0,0,0,0,0);
                RUN(s,1,0x66,op,1,0x60,0,0,0,0,0,0);
                RUN(s,1,0x48,op,1,0x60,0,0,0,0,0,0);
                RUN(s,1,0x65,0x67,0x48,op,1,0x50,0,0);
            } else {
                RUN(s,1,op,1,0x60,0,0);
                RUN(s,1,0x65,0x66,op,1,0x50,0,0);
            }
        }
        // A split operand exits at the MOV, preserving the accumulator.
        if (wide) install((uint8_t[]){0xa1,0xfe,0x6f,0,0,0,0,0,0},9);
        else install((uint8_t[]){0xa1,0xfe,0x6f,0,0},5);
        X86System before=s;
        for (unsigned n=0;n<4;n++) assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        assert(!memcmp(&s,&before,sizeof s));
    }
}

static void comparison_guards(void)
{
    setup();
    for (unsigned wide=0;wide<2;wide++) for (unsigned op=0x2e;op<=0x2f;op++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.mxcsr=0x1f80;
        s.frame.gpr[3]=0x6003;
        const float a=-1.0f,b=1.0f;
        memcpy(s.xmm[0],&a,4);
        memcpy(s.xmm[1],&b,4);
        memcpy(mem.ram+0x6003,&b,4);
        // Compare then consume carry and zero without returning to dispatch.
        RUN(s,3,0x0f,op,0xc1,0x0f,0x92,0xc0,0x0f,0x94,0xc1);
        RUN(s,2,0x0f,op,0xc1,0x72,2);
        RUN(s,1,0x0f,op,0x03);
        X86System before=s;
        for (unsigned j=0;j<2;j++) {
            uint32_t nan=j ? 0x7fc00001 : 0x7f800001;
            memcpy(mem.ram+0x6003,&nan,4);
            uint64_t saved,observed;
            __asm__ volatile("mrs %0,fpsr" : "=r"(saved));
            __asm__ volatile("msr fpsr,%0" :: "r"(UINT64_C(4)));
            unsigned ran=x86_dbt_run(jit,&mem,&s,1,watch);
            __asm__ volatile("mrs %0,fpsr" : "=r"(observed));
            __asm__ volatile("msr fpsr,%0" :: "r"(saved));
            assert(!ran && observed==4 && !memcmp(&s,&before,sizeof s));
        }
        memcpy(mem.ram+0x6003,&b,4);
        s.frame.gpr[3]=0x6ffd;
        before=s;
        assert(!x86_dbt_run(jit,&mem,&s,1,watch) && !memcmp(&s,&before,sizeof s));
        s.frame.gpr[3]=0x6003;
        s.mxcsr=0x1f00;
        before=s;
        assert(!x86_dbt_run(jit,&mem,&s,1,watch) && !memcmp(&s,&before,sizeof s));
        s.mxcsr=0x1f80;
        const double d=1.0;
        memcpy(s.xmm[0],&d,8);
        memcpy(s.xmm[1],&d,8);
        RUN(s,2,0x66,0x0f,op,0xc1,0x74,2);
        uint64_t nan64=UINT64_C(0x7ff8000000000001);
        memcpy(s.xmm[0],&nan64,8);
        before=s;
        assert(!x86_dbt_run(jit,&mem,&s,2,watch) && !memcmp(&s,&before,sizeof s));
    }
}

static void scalar_chains(void)
{
    setup();
    for (unsigned single=0;single<2;single++) {
        unsigned p=single ? 0xf3 : 0xf2;
        X86System s=cpu();
        s.mxcsr=0x1f80;
        for (unsigned j=0;j<16;j++) {
            double d=(double)(j+1)/3;
            float f=(float)d;
            if (single) memcpy(s.xmm[j],&f,4);
            else memcpy(s.xmm[j],&d,8);
        }
        // Read a previous temporary twice, overwrite an earlier destination,
        // and consume a high XMM register. Upper lanes start with random bits.
        RUN(s,5,p,0x0f,0x59,0xc1, p,0x0f,0x58,0xd0, p,0x0f,0x5c,0xc2,
                p,0x0f,0x59,0xc0, p,0x45,0x0f,0x58,0xd1);
        RUN(s,3,p,0x45,0x0f,0x59,0xd1, p,0x45,0x0f,0x5e,0xd2, p,0x41,0x0f,0x58,0xc2);
        RUN(s,3,single ? 0xf2 : 0xf3,0x0f,0x5a,0xda,
                p,0x0f,0x59,0xdb, p,0x0f,0x58,0xcb);
        // The branch enters at the second arithmetic instruction.
        s.frame.rflags|=ZF;
        uint8_t branch[]={0x74,4, p,0x0f,0x58,0xc1, p,0x0f,0x59,0xc2, p,0x0f,0x5c,0xc1};
        install(branch,sizeof branch);
        compare_budget(s,3,4); // four instructions in the block, three executed
        // A NaN at any position must retire exactly the prefix, including
        // its floating point status, even after a preceding flag change.
        uint8_t code[2+9*4]={0x31,0xc0};
        for (unsigned j=0;j<9;j++) {
            uint8_t op[]={p,0x0f,j&1 ? 0x59 : 0x58,0xc1+(j%7)};
            memcpy(code+2+j*4,op,4);
        }
        install(code,sizeof code);
        compare(s,10);
        for (unsigned j=0;j<7;j++) {
            X86System bad=s;
            uint64_t nan=single ? 0x7fc12345 : UINT64_C(0x7ff8000000012345);
            memcpy(bad.xmm[1+j],&nan,single ? 4 : 8);
            compare_budget(bad,1+j,10);
        }
        // Invalid 0/0 in the middle followed by another dependent operation.
        uint8_t invalid[]={p,0x0f,0x5c,0xc0, p,0x0f,0x5e,0xc0, p,0x0f,0x58,0xc1};
        install(invalid,sizeof invalid);
        compare_budget(s,1,3);
        // An unrelated finite operation cannot mask an earlier NaN.
        uint8_t split[]={p,0x0f,0x5c,0xc0, p,0x0f,0x5e,0xc0, p,0x0f,0x58,0xd1};
        install(split,sizeof split);
        compare_budget(s,1,3);
        // A change of precision reads the merged XMM, including preserved bits.
        memcpy(s.xmm[0],&(double){1.25},8);
        memcpy(s.xmm[1],&(double){0.5},8);
        RUN(s,3,p,0x0f,0x58,0xc1, p,0x0f,0x59,0xc1,
                single ? 0xf2 : 0xf3,0x0f,0x58,0xc1);
        s.code64=false;
        s.segment[1]=27;
        RUN(s,3,p,0x0f,0x58,0xc1, p,0x0f,0x59,0xc1, p,0x0f,0x5c,0xd0);
    }
}

static void scalar_arithmetic(void)
{
    setup();
    const float values[]={0.0f,-0.0f,1.0f,-1.0f,3.0f,0x1p-149f,0x1p-126f,0x1.fffffep127f};
    const double doubles[]={0.0,-0.0,1.0,-1.0,3.0,0x1p-1074,0x1p-1022,0x1.fffffffffffffp1023};
    const uint8_t operations[]={0x58,0x59,0x5c,0x5e};
    for (unsigned wide=0;wide<=1;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[3]=0x6003;
        s.mxcsr=0x1f82;
        for (unsigned j=0;j<8;j++) for (unsigned k=0;k<8;k++) {
            for (unsigned op=0x2e;op<=0x2f;op++) {
                memcpy(s.xmm[0],values+j,4);
                memcpy(s.xmm[1],values+k,4);
                memcpy(mem.ram+0x6003,values+k,4);
                RUN(s,1,0x0f,op,0xc1);
                RUN(s,1,0x0f,op,0x03);
                memcpy(s.xmm[0],doubles+j,8);
                memcpy(s.xmm[1],doubles+k,8);
                memcpy(mem.ram+0x6003,doubles+k,8);
                RUN(s,1,0x66,0x0f,op,0xc1);
                RUN(s,1,0x66,0x0f,op,0x03);
            }
            for (unsigned m=0;m<4;m++) {
                unsigned op=operations[m];
                if (op==0x5e && j<2 && k<2) continue;
                memcpy(s.xmm[0],values+j,4);
                memcpy(s.xmm[1],values+k,4);
                memcpy(mem.ram+0x6003,values+k,4);
                RUN(s,1,0xf3,0x0f,op,0xc1);
                RUN(s,1,0xf3,0x0f,op,0x03);
                memcpy(s.xmm[0],doubles+j,8);
                memcpy(s.xmm[1],doubles+k,8);
                memcpy(mem.ram+0x6003,doubles+k,8);
                RUN(s,1,0xf2,0x0f,op,0xc1);
                RUN(s,1,0xf2,0x0f,op,0x03);
            }
        }
        // A memory operand can miss before arithmetic, or raise an
        // unordered result after the load. Neither may commit anything.
        memcpy(s.xmm[0],values+2,4);
        memcpy(mem.ram+0x6003,values+3,4);
        RUN(s,1,0xf3,0x0f,0x58,0x03);
        uint32_t quiet=0x7fc12345;
        memcpy(mem.ram+0x6003,&quiet,4);
        X86System before=s;
        assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        assert(!memcmp(&before,&s,sizeof s));
        s.frame.gpr[3]=0x6ffd;
        before=s;
        assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        assert(!memcmp(&before,&s,sizeof s));
        s.frame.gpr[3]=0x6003;

        // Guest divide-by-zero must set guest status without absorbing or
        // erasing a sticky overflow in the host's floating point state.
        memcpy(s.xmm[1],values,4);
        RUN(s,1,0xf3,0x0f,0x5e,0xc1);
        uint64_t saved,seen;
        __asm__ volatile("mrs %0,fpsr" : "=r"(saved));
        __asm__ volatile("msr fpsr,%0" :: "r"(UINT64_C(4)));
        assert(x86_dbt_run(jit,&mem,&s,1,watch)==1);
        __asm__ volatile("mrs %0,fpsr" : "=r"(seen));
        __asm__ volatile("msr fpsr,%0" :: "r"(saved));
        assert(seen==4 && s.mxcsr==0x1f86);
        s.frame.rip=0x4000;
        s.ticks=0;
        // Non-default host rounding also takes the precise path.
        __asm__ volatile("mrs %0,fpcr" : "=r"(saved));
        __asm__ volatile("msr fpcr,%0" :: "r"(UINT64_C(1)<<22) : "memory");
        unsigned retired=x86_dbt_run(jit,&mem,&s,1,watch);
        __asm__ volatile("msr fpcr,%0" :: "r"(saved) : "memory");
        assert(!retired);
        // A retry after a flag-producing instruction must keep those flags.
        memcpy(s.xmm[0],values+2,4);
        memcpy(s.xmm[1],values+4,4);
        RUN(s,3,0x31,0xc0,0xf3,0x0f,0x59,0xc1,0x01,0xc8);
        uint32_t nan=0x7f800001;
        memcpy(s.xmm[1],&nan,4);
        X86System original=s;
        assert(x86_dbt_run(jit,&mem,&s,3,watch)==1);
        assert(s.frame.rip==0x4002 && (s.frame.rflags&ZF));
        assert(!memcmp(s.xmm,original.xmm,sizeof s.xmm) && s.mxcsr==original.mxcsr);
        for (unsigned mode=0;mode<4;mode++) {
            s=original;
            s.mxcsr|=(unsigned[]){0x40,0x8000,0x2000,0x4000}[mode];
            // Flushing modes run natively (in one mode or the other on a
            // core without FEAT_AFP). Other rounding modes never do.
            if (mode>=2) assert(!x86_dbt_run(jit,&mem,&s,3,watch));
        }
    }
}

static uint64_t flush_seed=0x9e3779b97f4a7c15ull;
static uint64_t flush_random(void)
{
    flush_seed^=flush_seed<<13; flush_seed^=flush_seed>>7; flush_seed^=flush_seed<<17;
    return flush_seed;
}

// Mostly values around the subnormal border, so that sums and products of
// two of them fall on both sides of it.
static uint64_t flush_value(bool wide)
{
    uint64_t r=flush_random(), sign=r&1;
    unsigned kind=(r>>1)&7;
    if (wide) {
        uint64_t f=flush_random()&((UINT64_C(1)<<52)-1);
        uint64_t e=kind<3 ? 0 : kind<5 ? 1+(r>>8)%3 : kind==5 ? 500+(r>>8)%24 : 1000+(r>>8)%48;
        if (kind==0) f>>=(r>>16)%52;
        return sign<<63 | e<<52 | f;
    }
    uint64_t f=flush_random()&0x7fffff, e=kind<3 ? 0 : kind<5 ? 1+(r>>8)%3 : kind==5 ? 60+(r>>8)%8 : 120+(r>>8)%16;
    if (kind==0) f>>=(r>>16)%23;
    return sign<<31 | e<<23 | f;
}

// Fill three XMM registers and 32 bytes of memory, then run the program that
// Core Audio's filters are made of, under each flushing mode.
static const uint8_t flush_code[]={
    0xf2,0x0f,0x59,0xc1,             // mulsd xmm0,xmm1
    0xf2,0x0f,0x58,0x03,             // addsd xmm0,[ebx]
    0xf2,0x0f,0x5a,0xd0,             // cvtsd2ss xmm2,xmm0
    0xf3,0x0f,0x59,0x53,0x10,        // mulss xmm2,[ebx+16]
    0xf3,0x0f,0x5a,0xda,             // cvtss2sd xmm3,xmm2
    0xf2,0x0f,0x5c,0xd9,             // subsd xmm3,xmm1
    0x0f,0x59,0x63,0x10,             // mulps xmm4,[ebx+16]
    0x0f,0x58,0xec,                  // addps xmm5,xmm4
    0x66,0x0f,0x59,0x33,             // mulpd xmm6,[ebx]
    0x66,0x0f,0x5c,0xfe,             // subpd xmm7,xmm6
    0xf3,0x0f,0x5d,0x53,0x14,        // minss xmm2,[ebx+20]
    0xf2,0x0f,0x5f,0x5b,0x08,        // maxsd xmm3,[ebx+8]
    0x0f,0x5d,0xec,                  // minps xmm5,xmm4
    0x66,0x0f,0x5f,0xfe,             // maxpd xmm7,xmm6
    0x0f,0xc2,0xe5,0x01,             // cmpltps xmm4,xmm5
    0xf2,0x0f,0xc2,0xf3,0x00,        // cmpeqsd xmm6,xmm3
    0xf3,0x0f,0x2c,0xc2,             // cvttss2si eax,xmm2
    0x66,0x0f,0x2f,0xd9,             // comisd xmm3,xmm1
    0xcc};
enum { FLUSH_STEPS=18 };

static void flush_state(X86System *s, uint8_t *data)
{
    for (unsigned x=0;x<8;x++) {
        bool wide=x!=2 && x!=4 && x!=5;
        for (unsigned i=0;i<16;i+=wide ? 8 : 4) {
            uint64_t v=flush_value(wide);
            memcpy(s->xmm[x]+i,&v,wide ? 8 : 4);
        }
    }
    for (unsigned i=0;i<16;i+=8) { uint64_t v=flush_value(true); memcpy(data+i,&v,8); }
    for (unsigned i=16;i<32;i+=4) { uint32_t v=(uint32_t)flush_value(false); memcpy(data+i,&v,4); }
}

// MIN and MAX of a subnormal operand: zero with denormals-are-zero, itself
// with flush-to-zero alone. As an x86 processor answers.
static void flush_select(void)
{
    setup();
    static const uint8_t code[]={
        0xf3,0x0f,0x5d,0xc1,        // minss xmm0,xmm1
        0xf2,0x0f,0x5d,0xd3,        // minsd xmm2,xmm3
        0x0f,0x5d,0xe1,             // minps xmm4,xmm1
        0x66,0x0f,0x5d,0xeb,        // minpd xmm5,xmm3
        0xcc};
    for (unsigned n=0;n<8;n++) {
        unsigned mode=(unsigned[]){0,0x40,0x8000,0x8040}[n&3];
        X86System s=cpu();
        s.mxcsr=0x1f80 | mode;
        for (unsigned i=0;i<16;i+=4) {
            uint32_t small=0x75, one=0x3f800000;
            memcpy(s.xmm[0]+i,&small,4); memcpy(s.xmm[4]+i,&small,4); memcpy(s.xmm[1]+i,&one,4);
        }
        for (unsigned i=0;i<16;i+=8) {
            uint64_t small=0x75, one=UINT64_C(0x3ff0000000000000);
            memcpy(s.xmm[2]+i,&small,8); memcpy(s.xmm[5]+i,&small,8); memcpy(s.xmm[3]+i,&one,8);
        }
        memcpy(pages[4],code,sizeof code);
        for (unsigned done=0;done<4;) {
            unsigned ran=n<4 ? x86_dbt_run(jit,&mem,&s,4-done,NULL) : 0;
            if (!ran) { assert(x86_system_step(&mem,&s).status==STEP_OK); ran=1; }
            done+=ran;
        }
        uint32_t f; uint64_t d;
        const unsigned want=mode&0x40 ? 0 : 0x75;
        memcpy(&f,s.xmm[0],4); assert(f==want);
        memcpy(&d,s.xmm[2],8); assert(d==want);
        for (unsigned i=0;i<16;i+=4) { memcpy(&f,s.xmm[4]+i,4); assert(f==want); }
        for (unsigned i=0;i<16;i+=8) { memcpy(&d,s.xmm[5]+i,8); assert(d==want); }
    }
}

static void flush_modes(void)
{
    flush_select();
    setup();
    unsigned native=0;
    for (unsigned n=0;n<20000;n++) {
        X86System s=cpu(), want;
        s.code64=n&1;
        s.segment[1]=n&1 ? 43 : 27;
        s.frame.gpr[3]=0x6000;
        s.mxcsr=0x1f80 | (unsigned[]){0,0x40,0x8000,0x8040}[(n>>1)&3];
        flush_state(&s,(uint8_t *)pages[6]);
        memcpy(pages[4],flush_code,sizeof flush_code);
        want=s;
        x86_dbt_flush(jit);
        for (unsigned j=0;j<FLUSH_STEPS;j++) assert(x86_system_step(&mem,&want).status==STEP_OK);
        for (unsigned done=0;done<FLUSH_STEPS;) {
            unsigned ran=x86_dbt_run(jit,&mem,&s,FLUSH_STEPS-done,NULL);
            native+=ran;
            if (!ran) { assert(x86_system_step(&mem,&s).status==STEP_OK); ran=1; }
            done+=ran;
        }
        if (memcmp(s.xmm,want.xmm,sizeof s.xmm) || s.mxcsr!=want.mxcsr || s.frame.gpr[0]!=want.frame.gpr[0] ||
            s.frame.rflags!=want.frame.rflags) {
            fprintf(stderr,"flush mode case %u: mxcsr %x want %x\n",n,s.mxcsr,want.mxcsr);
            for (unsigned x=0;x<8;x++) fprintf(stderr," xmm%u %016llx%016llx want %016llx%016llx\n",x,
                ((unsigned long long *)s.xmm[x])[1],((unsigned long long *)s.xmm[x])[0],
                ((unsigned long long *)want.xmm[x])[1],((unsigned long long *)want.xmm[x])[0]);
            assert(0);
        }
        uint64_t fpcr;
        __asm__ volatile("mrs %0,fpcr" : "=r"(fpcr));
        assert(!fpcr);
    }
    printf("PASS flushing modes: %u of %u instructions ran translated\n",native,20000*FLUSH_STEPS);
    // No NaN or infinity is generated: with FEAT_AFP nothing falls back.
}

static void carry_chains(void)
{
    setup();
    const uint64_t edges[]={0,1,0x7f,0x80,0xff,0x7fff,0x8000,0xffff,
        0x7fffffff,0x80000000,0xffffffff,INT64_MAX,UINT64_C(1)<<63,UINT64_MAX};
    for (unsigned wide=0;wide<2;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[3]=0x6000;
        for (unsigned j=0;j<sizeof edges/sizeof *edges;j++)
        for (unsigned k=0;k<sizeof edges/sizeof *edges;k++)
        for (unsigned carry=0;carry<2;carry++) {
            s.frame.rflags=(s.frame.rflags&~UINT64_C(1))|carry;
            s.frame.gpr[0]=edges[j];
            s.frame.gpr[1]=pages[6][0]=edges[k];
            RUN(s,1,0x10,0xc8);
            RUN(s,1,0x18,0xc8);
            RUN(s,1,0x66,0x13,0x03);
            RUN(s,1,0x66,0x1b,0x03);
            RUN(s,1,0x11,0xc8);
            RUN(s,1,0x19,0xc8);
            RUN(s,1,0x83,0xd0,0xff);
            RUN(s,1,0x83,0xd8,0xff);
            RUN(s,3,0x01,0xc8,0x13,0xc1,0x1b,0xc9);
            RUN(s,1,0x11,0x03);
            if (wide) {
                RUN(s,1,0x48,0x13,0xc1);
                RUN(s,1,0x48,0x1b,0xc1);
                RUN(s,1,0x48,0x19,0x03);
            }
        }
    }
}

static void scalar_moves_and_time(void)
{
    setup();
    for (int wide=0;wide<=1;wide++) {
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.mxcsr=0x1f80;
        s.frame.gpr[3]=0x6003;
        memset(pages[6],0xa5,4096);
        for (int prefix=0xf2;prefix<=0xf3;prefix++) {
            RUN(s,1,prefix,0x0f,0x10,0xc1);
            RUN(s,1,prefix,0x0f,0x11,0xc1);
            RUN(s,1,prefix,0x0f,0x10,0x0b);
            RUN(s,1,prefix,0x0f,0x11,0x0b);
            if (wide) RUN(s,2,prefix,0x44,0x0f,0x10,0x0b,prefix,0x45,0x0f,0x11,0xca);
        }
        RUN(s,1,0xf3,0x0f,0x10,0x0b);
        s.mxcsr=0;
        assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        s.mxcsr=0x1f80;
        s.frame.gpr[3]=0x6ffd;
        assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        s.frame.gpr[3]=0x6000;
        s.ticks=UINT64_C(0x1fffffffe);
        RUN(s,5,0x0f,0xae,0xe8,0x0f,0xae,0xf0,0x0f,0xae,0xf8,0x90,0x0f,0x31);
        // Other 0F AE forms are not fences, including these two with
        // identical reg fields but a memory ModRM.
        for (unsigned modrm=0x2b;modrm<=0x33;modrm+=8) {
            install((uint8_t[]){0x0f,0xae,modrm},3);
            for (int heat=0;heat<4;heat++)
                assert(!x86_dbt_run(jit,&mem,&s,1,watch));
        }
        RUN(s,2,0x0f,0x31,0x0f,0x31);
        s.ticks=UINT64_MAX-1;
        RUN(s,3,0x0f,0x31,0x90,0x0f,0x31);
        s.ticks=0;
        RUN(s,3,0x8b,0x03,0x0f,0x31,0x0f,0x31);
        install((uint8_t[]){0x0f,0x31,0xeb,0xfc},4);
        compare(s,100);
        for (unsigned j=1;j<32;j++) {
            RUN(s,1,0x66,0x0f,0xac,0xf8,j);
            RUN(s,1,0x66,0x0f,0xa4,0x13,j);
            RUN(s,1,0x0f,0xac,0xc8,j);
            RUN(s,1,0x0f,0xa4,0xd1,j);
            RUN(s,1,0x0f,0xac,0x0b,j);
            if (wide) {
                RUN(s,1,0x48,0x0f,0xac,0xc8,j+32);
                RUN(s,1,0x48,0x0f,0xa4,0x13,j+32);
            }
        }
    }
}

static void changed_pages(void)
{
    for (unsigned wide=0;wide<2;wide++) {
        setup();
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        for (unsigned level=0;level<4;level++) {
            uint64_t *slot=&pages[level][level==3 ? 6 : 0];
            uint64_t old=*slot;
            assert(x86_block_ram(&mem,&s,0x6010,8,true)==mem.ram+0x6010);
            // Redirecting a table must replace its cached path too.
            if (level<3) memcpy(pages[10],pages[level+1],4096);
            *slot=level==3 ? 0x7067 : 0xa067;
            uint8_t *target=mem.ram+(level==3 ? 0x7010 : 0x6010);
            assert(x86_block_ram(&mem,&s,0x6010,8,true)==target);
            uint64_t *leaf=level==2 ? &pages[10][6] : &pages[3][6];
            for (unsigned bit=1;bit<=64;bit*=2) {
                if (bit==8 || bit==16 || (bit==4 && wide)) continue;
                *leaf^=bit;
                memcpy(mirror,pages,sizeof pages);
                assert(!x86_block_ram(&mem,&s,0x6010,8,true));
                assert(!memcmp(mirror,pages,sizeof pages));
                *leaf^=bit;
                assert(x86_block_ram(&mem,&s,0x6010,8,true)==target);
                cases++;
            }
            *slot=old;
        }
    }
    setup();
}

static void displaced_pages(void)
{
    setup();
    X86System s=cpu();
    s.code64=false;
    s.segment[1]=27;
    s.frame.gpr[3]=0x6000;
    s.frame.gpr[6]=0x106000;
    pages[3][262]=0x7067;
    pages[6][0]=17;
    pages[7][0]=23;
    // Two virtual pages one MiB apart occupy the same data slot.
    RUN(s,300,0x8b,3,0x8b,0x0e,0xeb,0xfa);
    RUN(s,1,0x89,0x0e);
    assert(x86_block_ram(&mem,&s,0x6000,4,true)==mem.ram+0x6000);
    assert(x86_block_ram(&mem,&s,0x106000,4,true)==mem.ram+0x7000);
    // Leave page 262 resident. A miss on page 6 may never set accessed
    // or dirty, even if the corresponding entry aliases executable RAM.
    for (unsigned level=0;level<4;level++) {
        uint64_t *entry=&pages[level][level==3 ? 6 : 0];
        *entry&=~UINT64_C(32);
        memcpy(mirror,pages,sizeof pages);
        assert(!x86_block_ram(&mem,&s,0x6000,4,false));
        assert(!x86_block_ram(&mem,&s,0x6000,4,true));
        assert(!memcmp(mirror,pages,sizeof pages));
        *entry|=32;
    }
    for (unsigned bit=1;bit<=64;bit*=2) {
        if (bit!=1 && bit!=2 && bit!=4 && bit!=64) continue;
        pages[3][6]=0x6067^bit;
        memcpy(mirror,pages,sizeof pages);
        assert(!x86_block_ram(&mem,&s,0x6000,4,true));
        assert(!memcmp(mirror,pages,sizeof pages));
        assert(x86_block_ram(&mem,&s,0x106000,4,true)==mem.ram+0x7000);
    }
    pages[3][6]=0x8067;
    assert(x86_block_ram(&mem,&s,0x6000,4,true)==mem.ram+0x8000);
    pages[3][6]=0x8065;
    assert(!x86_block_ram(&mem,&s,0x6000,4,true));
}

static void checksum_reads(void)
{
    setup();
    for (unsigned j=0;j<8;j++) mem.ram[0x6ffc+j]=0xf0+j;
    // Include runs ending at a page boundary and straddling it.
    for (unsigned j=0;j<=4;j++) {
        X86System s=cpu();
        s.frame.gpr[3]=0x6ffb+j;
        RUN(s,8,0x0f,0xb6,0x43,1,0x48,0x8d,0x14,2,
                0x0f,0xb6,0x43,2,0x48,0x8d,0x14,2,
                0x0f,0xb6,0x43,3,0x48,0x8d,0x14,2,
                0x0f,0xb6,0x43,4,0x48,0x8d,0x14,2);
    }
    X86System s=cpu();
    s.frame.gpr[3]=0x6ffc;
    // LEA changing the base must terminate a run.
    RUN(s,4,0x0f,0xb6,0x03,0x48,0x8d,0x5b,1,
            0x0f,0xb6,0x4b,1,0x0f,0xb6,0x53,2);
    // A missing page must leave the first two results visible.
    pages[3][7]=0;
    s.frame.gpr[3]=0x6ffe;
    install((uint8_t[]){0x0f,0xb6,3,0x0f,0xb6,0x4b,1,0x0f,0xb6,0x53,2},11);
    compare_budget(s,2,3);
    setup();
}

static void slice_reuse(void)
{
    setup();
    X86System s=cpu();
    s.frame.gpr[3]=0x6000;
    pages[6][0]=0xabcdef;
    // A cached read must not cross a page, bypass alignment, or outlive a slice.
    install((uint8_t[]){0x8b,0x03,0x8b,0x4b,4,0xeb,0xf9},7);
    compare_budget(s,300,301);
    s.frame.gpr[3]=0x6ffa;
    assert(x86_dbt_run(jit,&mem,&s,3,watch)==1 && s.frame.rip==0x4002);
    s=cpu();
    s.frame.gpr[3]=0x6000;
    install((uint8_t[]){0x8b,0x03,0x0f,0x28,0x43,0x10},6);
    compare(s,2);
    s.frame.gpr[3]++;
    assert(x86_dbt_run(jit,&mem,&s,2,watch)==1 && s.frame.rip==0x4002);
    s.frame.rip=0x4000;
    pages[3][6]&=~UINT64_C(1);
    assert(!x86_dbt_run(jit,&mem,&s,2,watch));
    setup();

    // Populate both halves separately. A taken jump must still stop before
    // the next timer deadline or a watched instruction on re-entry.
    s=cpu();
    install((uint8_t[]){0x89,0xc8,0xeb,0,0x89,0xd1,0xeb,0xf8},8);
    compare(s,2);
    s.frame.rip=0x4004;
    compare(s,2);
    s.frame.rip=0x4000;
    compare(s,400);
    s.deadline=s.ticks+13;
    assert(x86_dbt_run(jit,&mem,&s,400,watch)==12 && s.frame.rip==0x4000);

    // The branch retires only two instructions until its last iteration,
    // when it falls through to a store. Cover Halo's 32-bit code mode too.
    for (int wide=0;wide<=1;wide++) {
        s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[1]=10;
        s.frame.gpr[3]=0x6000;
        install((uint8_t[]){0xff,0xc9,0x75,0xfc,0x89,0x03},6);
        compare(s,21);
    }

    // A write through a different linear mapping rewrites the very next
    // instruction. The fetch mapping survives, but its cached bytes cannot.
    setup();
    s=cpu();
    pages[3][8]=0x4067;
    s.frame.gpr[3]=0x8003;
    install((uint8_t[]){0xc6,0x03,0xcc,0x90},4);
    s.frame.rip=0x4003;
    compare(s,1);
    s.frame.rip=0x4000;
    compare(s,1);
    mem.ram[0x4003]=0x90;
    assert(x86_dbt_run(jit,&mem,&s,2,watch)==1 && s.frame.rip==0x4003);
    assert(mem.ram[0x4003]==0xcc);

    // First read caches the old data mapping. A store through an alias of
    // the leaf table remaps that data page before the following read.
    setup();
    s=cpu();
    pages[3][8]=0x3067;
    s.frame.gpr[3]=0x6000;
    s.frame.gpr[6]=0x8030;
    s.frame.gpr[2]=0x7067;
    install((uint8_t[]){0x8b,0x03,0x48,0x89,0x16,0x8b,0x0b},7);
    s.frame.rip=0x4005;
    compare(s,1);
    s.frame.rip=0x4000;
    compare(s,2);
    pages[3][6]=0x6067;
    pages[6][0]=11;
    pages[7][0]=19;
    assert(x86_dbt_run(jit,&mem,&s,3,watch)==3 && s.frame.rip==0x4007);
    assert(pages[3][6]==0x7067 && s.frame.gpr[0]==11 && s.frame.gpr[1]==19);

    // Occupy slot zero first. Page six must be read from the borrowed
    // slot, and that slot must also be invalidated by the remapping store.
    setup();
    s=cpu();
    pages[3][8]=0x3067;
    pages[3][10]=0xa067;
    pages[10][0]=31;
    pages[6][0]=11;
    pages[7][0]=19;
    s.frame.gpr[3]=0x6000;
    s.frame.gpr[6]=0x8030;
    s.frame.gpr[7]=0xa000;
    s.frame.gpr[2]=0x7067;
    install((uint8_t[]){0x8b,0x2f,0x8b,0x03,0x8b,0x23,0x48,0x89,0x16,0x8b,0x0b},11);
    s.frame.rip=0x4009;
    compare(s,1);
    s.frame.rip=0x4000;
    compare(s,4);
    pages[3][6]=0x6067;
    assert(x86_dbt_run(jit,&mem,&s,5,watch)==5 && s.frame.rip==0x400b);
    assert(s.frame.gpr[5]==31 && s.frame.gpr[0]==11 && s.frame.gpr[4]==11);
    assert(pages[3][6]==0x7067 && s.frame.gpr[1]==19);

    // A read following a stable store must see the newly written bytes.
    // Repeat with a self-remapping store which must discard the host page.
    for (unsigned remap=0;remap<2;remap++) {
        setup();
        s=cpu();
        if (remap) pages[3][6]=0x3067;
        pages[7][6]=0x1357;
        s.frame.gpr[3]=0x6030;
        s.frame.gpr[2]=0x7067;
        install((uint8_t[]){0x48,0x89,0x13,0x8b,0x03},5);
        s.frame.rip=0x4003;
        compare(s,1);
        s.frame.rip=0x4000;
        compare(s,1);
        if (remap) pages[3][6]=0x3067;
        assert(x86_dbt_run(jit,&mem,&s,2,watch)==2 && s.frame.rip==0x4005);
        assert(s.frame.gpr[0]==(remap ? 0x1357 : 0x7067));
    }
    setup();
}

static void retire_watch(void)
{
    setup();
    X86System s=cpu();
    install((uint8_t[]){0x90,0x90,0x90,0x90,0xeb,0xfa},6);
    // Two symbols share the low bits of the first stop. Warming a block
    // and retiring its first stop must not bypass the following one.
    watch[0x4002]=2;
    watch[0x4004]=1;
    for (unsigned left=2;left;left--) {
        s.frame.rip=0x4000;
        assert(x86_dbt_run(jit,&mem,&s,8,watch)==2 && s.frame.rip==0x4002);
        watch[0x4002]--;
    }
    s.frame.rip=0x4000;
    assert(x86_dbt_run(jit,&mem,&s,8,watch)==4 && s.frame.rip==0x4004);
    watch[0x4004]=0;
    s.frame.rip=0x4000;
    assert(x86_dbt_run(jit,&mem,&s,10,watch)==10 && s.frame.rip==0x4000);
}

// Exercise every long cache-key length, including unaligned tails. Each
// block ends exactly at the page boundary. A changed immediate in the
// middle must invalidate the entry even if later MOVs overwrite its result.
static void long_block_reuse(void)
{
    setup();
    for (unsigned n=17;n<=128;n++) {
        X86System s=cpu();
        s.frame.rip=0x5000-n;
        uint8_t *code=mem.ram+s.frame.rip;
        memset(code,0x90,n);
        for (unsigned j=0;j<n/5;j++) code[5*j]=0xb8; // mov eax, imm32
        unsigned count=n/5+n%5;
        compare(s,count);
        compare(s,count);
        uint64_t before=x86_dbt_stats(jit).invalidated;
        code[5*(n/10)+1]^=1;
        compare(s,count);
        assert(x86_dbt_stats(jit).invalidated>before);
    }
}

static void block_reuse(void)
{
    for (unsigned wide=0;wide<=1;wide++) {
        setup();
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[3]=0x6000;
        s.frame.gpr[6]=0x7000;
        pages[6][0]=0x123456789abcdef;
        pages[6][1]=0x111222333;
        // Three stores followed by a branch back to the first load.
        RUN(s,700,0x8b,3,0x89,6,0x8b,0x43,4,0x89,0x46,4,
            0x8b,0x43,8,0x89,0x46,8,0xeb,0xee);
        // 0x4042 and 0x4843 collide in the recent cache. Chain a
        // direct jump to the upper half of the jump cache, then an
        // indirect jump within that half and a return to the lower half.
        s.frame.rip=0x4042;
        s.frame.gpr[0]=0x4850;
        s.frame.gpr[1]=0x4042;
        memcpy(mem.ram+0x4042,(uint8_t[]){0xe9,0xfc,0x07,0,0},5);
        memcpy(mem.ram+0x4843,(uint8_t[]){0xff,0xe0},2);
        memcpy(mem.ram+0x4850,(uint8_t[]){0xff,0xe1},2);
        uint64_t entries=x86_dbt_stats(jit).blocks;
        compare(s,400);
        // A bad cache offset still computes the right result via slow
        // dispatch. Check the chain really stays in generated code.
        assert(x86_dbt_stats(jit).blocks-entries<10);
        s.deadline=s.ticks+19;
        compare_budget(s,19,400);
        s.deadline=0;
        // A later block patches the first through a physical alias.
        // A cached jump at the old target would incorrectly keep looping.
        pages[3][8]=0x4067;
        s.frame.gpr[3]=0x8080;
        s.frame.rip=0x4080;
        memcpy(mem.ram+0x4080,(uint8_t[]){0xeb,0,0xeb,0,0xc6,3,0xcc,0xeb,0xf7},9);
        memcpy(mirror,pages,sizeof pages);
        X86System expected=s;
        for (unsigned i=0;i<4;i++) assert(x86_system_step(&ref,&expected).status==STEP_OK);
        assert(x86_dbt_run(jit,&mem,&s,20,watch)==4);
        assert(!memcmp(&s,&expected,sizeof s) && !memcmp(mirror,pages,sizeof pages));
        cases++;
    }
    setup();
}

static void store_loops(void)
{
    for (unsigned wide=0;wide<2;wide++) {
        setup();
        X86System s=cpu();
        s.code64=wide;
        s.segment[1]=wide ? 8 : 27;
        s.frame.gpr[3]=0x6000;
        s.frame.gpr[0]=0x12345678;
        // Repeated writes, including the last aligned word of the page.
        RUN(s,64,0x89,3,0xeb,0xfc);
        s.frame.gpr[3]=0x6ffc;
        RUN(s,64,0x89,3,0xeb,0xfc);
        // A store replaces its own opcode via an alias. The jump back
        // must observe MOV ecx, eax instead of replaying the old store.
        pages[3][6]=0x4067;
        s.frame.gpr[0]=0xfcebc189;
        s.frame.gpr[3]=0x6000;
        install((uint8_t[]){0x89,3,0xeb,0xfc},4);
        X86System modified=s;
        memcpy(mirror,pages,sizeof pages);
        X86System baseline=s;
        for (unsigned i=0;i<3;i++) assert(x86_system_step(&ref,&baseline).status==STEP_OK);
        // Modified blocks cool down before recompilation.
        assert(x86_dbt_run(jit,&mem,&modified,3,watch)==2);
        assert(x86_dbt_dispatch(jit,&mem,&modified,1,watch)==1);
        assert(modified.frame.gpr[1]==0xfcebc189 && modified.frame.rip==0x4002);
        assert(!memcmp(&modified,&baseline,sizeof baseline) && !memcmp(pages,mirror,sizeof pages));
        cases++;
        // The first store rewrites its own PTE. A second write through
        // the same VA must not touch the old frame, even in this slice.
        pages[3][6]=0x3067;
        s.frame.gpr[3]=0x6030;
        s.frame.gpr[0]=0x7067;
        s.frame.gpr[1]=0xabcdef;
        install((uint8_t[]){0x89,3,0x89,0x0b},4);
        memcpy(mirror,pages,sizeof pages);
        baseline=s;
        assert(x86_system_step(&ref,&baseline).status==STEP_OK);
        bool stable=true;
        assert(x86_block_store(&mem,&s,0x6030,4,&stable)==mem.ram+0x3030 && !stable);
        unsigned ran=0;
        for (unsigned heat=0;heat<3 && !ran;heat++) ran=x86_dbt_run(jit,&mem,&s,2,watch);
        assert(ran==1 || ran==2);
        assert(pages[3][6]==0x7067);
        if (ran==1) assert(x86_dbt_dispatch(jit,&mem,&s,1,watch)==1);
        assert(pages[3][6]==0x7067 && pages[7][6]==0xabcdef);
        cases++;
    }
    setup();
}

static void guards(void)
{
    X86System s=cpu();
    s.frame.gpr[3]=0x6000-s.frame.gpr[1];
    RUN(s,2,0x48,0x01,0xcb,0x48,0x8b,0x03);
    compare_budget(s,1,1);
    s.frame.gpr[3]=0x10000-s.frame.gpr[1];
    X86System expected=s;
    assert(!x86_system_step(&ref,&expected).status);
    assert(x86_dbt_run(jit,&mem,&s,8,watch)==1);
    assert(!memcmp(&s,&expected,sizeof s));
    assert(x86_system_step(&mem,&s).status==STEP_PAGE_FAULT);
    s=cpu();
    RUN(s,2,0x90,0x90);
    s.shadow=true;
    compare_budget(s,1,8);
    s.shadow=false;
    s.monitor_armed=true;
    assert(!x86_dbt_run(jit,&mem,&s,8,watch));
    s.monitor_armed=false;
    s.hpet_enabled=true;
    s.hpet_mode[0]=4;
    s.hpet_match[0]=1;
    s.ticks=199;
    compare_budget(s,1,8);
    s.hpet_enabled=false;
    s.pending=0x40;
    s.frame.rflags|=512;
    assert(!x86_dbt_run(jit,&mem,&s,8,watch));
    s.frame.rflags&=~512u;
    assert(x86_dbt_run(jit,&mem,&s,2,watch)==2);
    s=cpu();
    pages[3][4]|=UINT64_C(1)<<63;
    assert(!x86_dbt_run(jit,&mem,&s,8,watch));
    pages[3][4]=0x5067;
    memset(pages[5],0xcc,16);
    assert(!x86_dbt_run(jit,&mem,&s,8,watch));
    pages[3][4]=0x4067;
    pages[3][6]=0x4067;
    s.frame.gpr[3]=0x6000;
    RUN(s,1,0xc6,0x03,0xcc);
    s.frame.rip=0x4000;
    assert(!x86_dbt_run(jit,&mem,&s,8,watch));
    s.frame.rip=0x4fff;
    mem.ram[0x4fff]=0x48;
    for (int j=0;j<4;j++) assert(!x86_dbt_run(jit,&mem,&s,8,watch));
    s.frame.rip=0x4000;
    RUN(s,4,0x90,0x90,0x90,0x90,0x90);
    assert(x86_dbt_run(jit,&mem,&s,8,watch)==4 && s.frame.rip==0x4004);
}

#ifdef PT_DBT_TEST_ROLLOVER
// A deliberately tiny arena forces rollover during normal, single-op and
// recovery compilation. No instruction here requires the interpreter.
static void rollover(void)
{
    X86System s=cpu();
    s.mxcsr=0x3f80; // non-default rounding forces the guarded SIMD path
    memset(s.xmm,0,sizeof s.xmm);
    const uint8_t seq[]={0xf3,0x0f,0x59,0xc1,0x55,0x5d,0x90,0x90};
    // Vary the instruction order so rollover lands on different entries.
    for (unsigned i=0;i<4096;i+=sizeof seq) {
        unsigned start=(i/8%7)<3 ? 4 : 0;
        for (unsigned j=0;j<8;j++) mem.ram[0x4000+i+j]=seq[(start+j)%8];
    }
    memcpy(mirror,pages,sizeof pages);
    X86System expected=s;
    for (unsigned i=0;i<512*5;i++) {
        assert(x86_system_step(&ref,&expected).status==STEP_OK);
        assert(x86_dbt_dispatch(jit,&mem,&s,1,watch)==1);
        assert(!memcmp(&s,&expected,sizeof s));
    }
    assert(!memcmp(mirror,pages,sizeof pages));
    X86DBTStats stats=x86_dbt_stats(jit);
    assert(stats.flushes>1 && stats.recovered>=512);
    printf("PASS %llu arena rollovers, %llu translated steps, %llu recoveries\n",
           (unsigned long long)stats.flushes,(unsigned long long)stats.instructions,
           (unsigned long long)stats.recovered);
}
#endif

static void compare_fast_x87(X86System s, unsigned count, bool exact_run)
{
    s.fast_x87=true;
    X86System expected=s;
    memcpy(mirror,pages,sizeof pages);
    for (unsigned j=0;j<count;j++)
        assert(x86_system_step(&ref,&expected).status==STEP_OK);
    unsigned ran=0;
    if (exact_run) {
        for (unsigned heat=0;heat<3 && !ran;heat++) ran=x86_dbt_run(jit,&mem,&s,count,watch);
        if (ran!=count) {
            fprintf(stderr,"fast_x87 partial ran=%u/%u rip=%llx expected=%llx\n",ran,count,s.frame.rip,expected.frame.rip);
            abort();
        }
    } else {
        while (ran<count) {
            unsigned step=x86_dbt_dispatch(jit,&mem,&s,count-ran,watch);
            if (!step) {
                assert(x86_system_step(&mem,&s).status==STEP_OK);
                step=1;
            }
            ran+=step;
        }
    }
    x86_x87_sync(&s);
    assert(s.st_fp64_mask==0);
#ifdef PT_XNU_PROFILE
    memset(s.precise_ae,0,sizeof s.precise_ae);
    memset(expected.precise_ae,0,sizeof expected.precise_ae);
#endif
    memset(s.st_fp64,0,sizeof s.st_fp64);
    memset(expected.st_fp64,0,sizeof expected.st_fp64);
    for (unsigned i=0;i<8;i++) if (!(expected.ftw&(1u<<i))) {
        memset(s.st[i],0,10);
        memset(expected.st[i],0,10);
    }
    if (memcmp(&s,&expected,sizeof s) || memcmp(mirror,pages,sizeof pages)) {
        fprintf(stderr,"fast_x87 mismatch rip=%llx expected=%llx fsw=%04x/%04x ftw=%02x/%02x s_diff=%d ram_diff=%d\n",
                s.frame.rip,expected.frame.rip,s.fsw,expected.fsw,s.ftw,expected.ftw,
                memcmp(&s,&expected,sizeof s)!=0,memcmp(mirror,pages,sizeof pages)!=0);
        abort();
    }
    cases++;
}

static void fast_x87_paths(void)
{
    setup();
    for (unsigned wide=0;wide<2;wide++) {
        X86System base=cpu();
        base.code64=wide;
        base.segment[1]=wide ? 8 : 27;
        base.fpu_initialized=true;
        base.fcw=0x037f;
        base.fsw=0;
        base.ftw=0;
        base.frame.gpr[3]=0x6000;
        // Exact dyadic float/double/int inputs so FP64 == 80-bit bit-for-bit.
        float f_a=1.5f, f_b=-2.25f, f_c=4.0f, f_d=0.5f;
        double d_a=3.75, d_b=-0.25, d_c=16.0, d_half=2.5, d_3half=3.5, d_neg=-2.5;
        int32_t i_a=-42;
        memcpy(mem.ram+0x6000,&f_a,4);
        memcpy(mem.ram+0x6004,&f_b,4);
        memcpy(mem.ram+0x6008,&f_c,4);
        memcpy(mem.ram+0x600c,&f_d,4);
        memcpy(mem.ram+0x6010,&d_a,8);
        memcpy(mem.ram+0x6018,&d_b,8);
        memcpy(mem.ram+0x6020,&d_c,8);
        memcpy(mem.ram+0x6028,&i_a,4);
        memcpy(mem.ram+0x6030,&d_half,8);
        memcpy(mem.ram+0x6038,&d_3half,8);
        memcpy(mem.ram+0x6040,&d_neg,8);

        // 1. FLD m32/m64, FILD m32, FLD1, FLDZ, FLD st(i), FADD/FMUL/FSUB/FSUBR/FDIV/FDIVR (mem & reg & pop),
        //    FXCH, FCHS, FABS, FSQRT, FSTP m32/m64/st(i)
        {
            uint8_t code[]={
                0xd9,0x03,             // fld dword [rbx]         (1.5)
                0xd8,0x43,0x04,        // fadd dword [rbx+4]      (-0.75)
                0xd8,0x4b,0x08,        // fmul dword [rbx+8]      (-3.0)
                0xd8,0x63,0x0c,        // fsub dword [rbx+12]     (-3.5)
                0xd8,0x6b,0x00,        // fsubr dword [rbx]       (5.0)
                0xd8,0x73,0x08,        // fdiv dword [rbx+8]      (1.25)
                0xd8,0x7b,0x08,        // fdivr dword [rbx+8]     (3.2? wait 4/1.25 = 3.2 -> use 0.5: use exact!)
                0xd9,0xe0,             // fchs
                0xd9,0xe1,             // fabs
                0xd9,0x1b,             // fstp dword [rbx]
            };
            // Replace fdivr [rbx+8] with fdiv dword [rbx+12] (1.25 / 0.5 = 2.5 exact!)
            code[18]=0x73; code[19]=0x0c;
            install(code,sizeof code);
            compare_fast_x87(base,10,true);
            // Restore f_a
            memcpy(mem.ram+0x6000,&f_a,4);
        }
        // 2. Double memory + reg-reg arith + FDIVR/FDIVP/FDIVRP + FSQRT + FXCH + FLD1/FLDZ/FLD st(1) + FSTP st(i)
        {
            uint8_t code[]={
                0xdd,0x43,0x20,        // fld qword [rbx+0x20]    (16.0)
                0xd9,0xfa,             // fsqrt                   (4.0)
                0xd9,0xe8,             // fld1                    (1.0, 4.0)
                0xd9,0xee,             // fldz                    (0.0, 1.0, 4.0)
                0xd9,0xc2,             // fld st(2)               (4.0, 0.0, 1.0, 4.0)
                0xd9,0xc9,             // fxch st(1)              (0.0, 4.0, 1.0, 4.0)
                0xde,0xc1,             // faddp st(1),st(0)       (4.0, 1.0, 4.0)
                0xdc,0xf1,             // fdivr st(1),st(0)       st(1)=4.0/1.0=4.0 -> (4.0, 4.0, 4.0)
                0xd8,0xf9,             // fdivr st(0),st(1)       st(0)=4.0/4.0=1.0
                0xde,0xf9,             // fdivp st(1),st(0)       st(1)=4.0/1.0=4.0, pop -> (4.0, 4.0)
                0xdc,0x43,0x10,        // fadd qword [rbx+0x10]   (7.75, 4.0)
                0xdc,0x6b,0x18,        // fsubr qword [rbx+0x18]  (-0.25 - 7.75 = -8.0, 4.0)
                0xde,0xf1,             // fdivrp st(1),st(0)      st(1)=-8.0/4.0=-2.0, pop -> (-2.0)
                0xdd,0x53,0x50,        // fst qword [rbx+0x50]
                0xdd,0xd8,             // fstp st(0)              (pop)
            };
            install(code,sizeof code);
            compare_fast_x87(base,15,true);
        }
        // 3. FILD m32 + FIST / FISTP / FISTTP m16/m32 (round-to-even + truncate)
        {
            uint8_t code[]={
                0xdb,0x43,0x28,        // fild dword [rbx+0x28]   (-42.0)
                0xdb,0x53,0x58,        // fist dword [rbx+0x58]   (-42)
                0xdf,0x5b,0x5c,        // fistp word [rbx+0x5c]   (-42)
                0xdd,0x43,0x30,        // fld qword [rbx+0x30]    (2.5)
                0xdb,0x5b,0x60,        // fistp dword [rbx+0x60]  (2, even)
                0xdd,0x43,0x38,        // fld qword [rbx+0x38]    (3.5)
                0xdb,0x5b,0x64,        // fistp dword [rbx+0x64]  (4, even)
                0xdd,0x43,0x40,        // fld qword [rbx+0x40]    (-2.5)
                0xdb,0x4b,0x68,        // fisttp dword [rbx+0x68] (-2, trunc)
                0xdd,0x43,0x38,        // fld qword [rbx+0x38]    (3.5)
                0xdf,0x4b,0x6c,        // fisttp word [rbx+0x6c]  (3, trunc)
            };
            install(code,sizeof code);
            compare_fast_x87(base,11,true);
        }
        // 4. FCOMI / FCOMIP / FUCOMI / FUCOMIP (<, ==, >)
        {
            uint8_t code[]={
                0xd9,0xe8,             // fld1
                0xd9,0xee,             // fldz                    (0.0, 1.0)
                0xdb,0xf1,             // fcomi st(0),st(1)       (< -> CF=1)
                0xdf,0xe9,             // fucomip st(0),st(1)     (< -> CF=1, pop)
                0xd9,0xe8,             // fld1                    (1.0, 1.0)
                0xdb,0xe9,             // fucomi st(0),st(1)      (== -> ZF=1)
                0xdf,0xf1,             // fcomip st(0),st(1)      (== -> ZF=1, pop)
                0xd9,0xee,             // fldz
                0xd9,0xc9,             // fxch st(1)              (1.0, 0.0)
                0xdf,0xf1,             // fcomip st(0),st(1)      (> -> 0, pop)
                0xdd,0xd8,             // fstp st(0)
            };
            install(code,sizeof code);
            compare_fast_x87(base,11,true);
        }
        // 4b. Compares with a quiet NaN (unordered) or an infinity stay in the
        //     translated block: a game passing a NaN to libm each frame must not
        //     cost a precise step per compare.
        {
            const uint32_t special[]={0x7fffffffu,0x7f800000u};
            memcpy(mem.ram+0x60b0,special,8);
            uint8_t code[]={
                0xd9,0x83,0xb0,0,0,0,  // fld dword [rbx+0xb0]    (NaN)
                0xdb,0xe8,             // fucomi st(0),st(0)      (unordered -> ZF=PF=CF=1)
                0xd9,0xe8,             // fld1                    (1.0, NaN)
                0xdb,0xe9,             // fucomi st(0),st(1)      (unordered)
                0xdf,0xe9,             // fucomip st(0),st(1)     (unordered, pop)
                0xdd,0xd8,             // fstp st(0)
                0xd9,0x83,0xb4,0,0,0,  // fld dword [rbx+0xb4]    (+inf)
                0xd9,0xe8,             // fld1                    (1.0, inf)
                0xdb,0xf1,             // fcomi st(0),st(1)       (< -> CF=1)
                0xd9,0xc9,             // fxch st(1)              (inf, 1.0)
                0xdb,0xf1,             // fcomi st(0),st(1)       (> -> 0)
                0xdf,0xf1,             // fcomip st(0),st(1)      (> -> 0, pop)
                0xdd,0xd8,             // fstp st(0)
            };
            install(code,sizeof code);
            compare_fast_x87(base,13,true);
        }
        // 5. Fallback safety: TBYTE 80-bit precision preserved, FDIV by 0, FSQRT(-1),
        //    FISTP overflow, FCOMI NaN, non-default FCW, FXSAVE/FXRSTOR!
        {
            // 80-bit value with low significand bit set (1.0 + 2^-63, cannot fit in FP64!)
            uint8_t tbyte[10]={1,0,0,0,0,0,0,0x80,0xff,0x3f};
            memcpy(mem.ram+0x6080,tbyte,10);
            uint8_t code[]={
                0xdb,0x6b,0x80&0xff,   // fld tbyte [rbx-0x80] -> use disp32 below!
            };
            (void)code;
            uint8_t tcode[]={
                0xdb,0xab,0x80,0,0,0,  // fld tbyte [rbx+0x80]
                0xd9,0xee,             // fldz
                0xde,0xc1,             // faddp st(1),st(0)       (falls back to 80-bit, keeps bit 0!)
                0xdb,0xbb,0x90,0,0,0,  // fstp tbyte [rbx+0x90]
            };
            install(tcode,sizeof tcode);
            compare_fast_x87(base,4,false);
            assert(!memcmp(mem.ram+0x6080,mem.ram+0x6090,10));
        }
        {
            // FISTP overflow (2147483647.5 -> INT32_MIN + IE flag) falls back cleanly to exact 80-bit
            double big=2147483647.5;
            memcpy(mem.ram+0x60a0,&big,8);
            uint8_t code[]={
                0xdd,0x83,0xa0,0,0,0,  // fld qword [rbx+0xa0]    (2147483647.5)
                0xdb,0x9b,0xa8,0,0,0,  // fistp dword [rbx+0xa8]  (overflow -> INT32_MIN + IE)
            };
            install(code,sizeof code);
            compare_fast_x87(base,2,false);
            // FDIV by 0 (1/0): infinity, or a clean stop at FDIVP when the
            // program has unmasked the exception
            uint8_t div0[]={
                0xd9,0xe8,             // fld1
                0xd9,0xee,             // fldz
                0xde,0xf9,             // fdivp st(1),st(0)       (1/0 -> fallback)
            };
            install(div0,sizeof div0);
            compare_fast_x87(base,3,false);
            X86System s0=base;
            s0.fcw&=(uint16_t)~4;
            s0.fast_x87=true;
            unsigned r0=0;
            for (unsigned heat=0;heat<3 && !r0;heat++) r0=x86_dbt_run(jit,&mem,&s0,3,watch);
            x86_x87_sync(&s0);
            assert(r0==2 && s0.frame.rip==0x4004 && s0.ftw==0xc0 && s0.st_fp64_mask==0);
            // FSQRT(-1.0) falls back inline to exact 80-bit x87_special and matches interpreter!
            uint8_t sqneg[]={
                0xd9,0xe8,             // fld1
                0xd9,0xe0,             // fchs
                0xd9,0xfa,             // fsqrt
            };
            install(sqneg,sizeof sqneg);
            compare_fast_x87(base,3,true);
        }
        {
            // All 4 x87 RC modes (RD=0x077f, RU=0x0b7f, RZ=0x0f7f) run inline in FISTP with zero fallback!
            uint8_t code[]={
                0xdd,0x43,0x30,        // fld qword [rbx+0x30]    (2.5)
                0xdb,0x5b,0x60,        // fistp dword [rbx+0x60]
                0xdd,0x43,0x40,        // fld qword [rbx+0x40]    (-2.5)
                0xdb,0x5b,0x64,        // fistp dword [rbx+0x64]
            };
            install(code,sizeof code);
            const uint16_t fcws[]={0x077f, 0x0b7f, 0x0f7f};
            for (unsigned k=0;k<3;k++) {
                X86System rm=base;
                rm.fcw=fcws[k];
                compare_fast_x87(rm,4,true);
            }
            // Unmasked exception in FCW (0x037e) falls back cleanly to exact 80-bit
            X86System um=base;
            um.fcw=0x037e;
            compare_fast_x87(um,4,false);
        }
        if (wide) {
            // FXSAVE + FXRSTOR round-trip after fast_x87 pushes
            uint8_t code[]={
                0xd9,0x03,             // fld dword [rbx]         (1.5)
                0xdd,0x43,0x10,        // fld qword [rbx+0x10]    (3.75)
                0x0f,0xae,0x83,0x00,0x02,0x00,0x00, // fxsave [rbx+0x200]
                0xdd,0xd8,             // fstp st(0)
                0xdd,0xd8,             // fstp st(0)
                0x0f,0xae,0x8b,0x00,0x02,0x00,0x00, // fxrstor [rbx+0x200]
                0xde,0xc1,             // faddp st(1),st(0)       (5.25)
                0xdd,0x5b,0x70,        // fstp qword [rbx+0x70]
            };
            install(code,sizeof code);
            compare_fast_x87(base,8,false);
        }
    }
}

#ifdef PT_X86_HVF
static unsigned hvf_precise; // steps the last hvf_compare left to the interpreter
static void hvf_compare(X86DBT *hjit, X86Memory *hm, X86Memory *rm,
                        X86System base, unsigned steps, bool expect_pf)
{
    X86System got=base, want=base;
    got.fast_x87=true;
    want.fast_x87=false;
    memcpy(rm->ram,hm->ram,hm->size);
    rm->cr3=hm->cr3;
    unsigned done=0;
    hvf_precise=0;
    while (done<steps) {
        unsigned n=x86_dbt_dispatch(hjit,hm,&got,steps-done,NULL);
        if (!n) {
            hvf_precise++;
            // As the machine does it: what the step did not touch stays.
            X86Step st=x86_dbt_precise_step(hjit,hm,&got);
            if (expect_pf && st.status==STEP_PAGE_FAULT) break;
            assert(st.status==STEP_OK);
            n=1;
        }
        done+=n;
    }
    for (unsigned j=0;j<done;j++) {
        X86Step st=x86_system_step(rm,&want);
        assert(st.status==STEP_OK);
    }
    if (expect_pf) {
        X86Step st=x86_system_step(rm,&want);
        assert(st.status==STEP_PAGE_FAULT);
    }
    x86_x87_sync(&got);
    want.fast_x87=true;
    assert(got.frame.rip==want.frame.rip);
    assert(got.frame.rflags==want.frame.rflags);
    // SMP ticks follow the host clock during each independent run.
    if (!base.smp) assert(got.ticks==want.ticks);
    assert(got.mxcsr==want.mxcsr);
    assert(got.fsw==want.fsw && got.ftw==want.ftw);
    assert(!memcmp(got.frame.gpr,want.frame.gpr,sizeof got.frame.gpr));
    assert(!memcmp(got.xmm,want.xmm,sizeof got.xmm));
    for (unsigned k=0;k<8;k++)
        if (got.ftw&(1u<<k)) assert(!memcmp(got.st[k],want.st[k],10));
    assert(!memcmp(hm->ram,rm->ram,hm->size));
    cases++;
}

// PAVGW as games' mipmap loops use it, never through the interpreter.
static void hvf_averages(X86DBT *hjit, X86Memory *hm, X86Memory *rm, X86System base,
                         uint8_t *code_ram, uint8_t *data_ram)
{
    for (unsigned n=0;n<32;n++) {
        X86System s=base;
        for (unsigned j=0;j<8;j++) { uint64_t v=random64(); memcpy(data_ram+8*j,&v,8); }
        for (unsigned j=0;j<16;j++) s.xmm[j/8][j%8]=random64();
        memcpy(code_ram,(uint8_t[]){0x66,0x0f,0xe3,0xc1, 0x66,0x0f,0xe3,0x0b, 0x66,0x0f,0xe3,0xc8, 0xcc},13);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,hm,rm,s,3,false);
        assert(!hvf_precise);
    }
}

// Under the hypervisor: the colour conversion of a 2007 game, then random
// sequences with x87 code and branches between the MMX instructions.
static void hvf_mmx(X86DBT *hjit, X86Memory *hm, X86Memory *rm, X86System base,
                    uint8_t *code_ram, uint8_t *data_ram)
{
    {
        X86System s=base;
        mmx_state(&s,1);
        s.ftw=0;
        s.fsw=0;
        s.frame.gpr[1]=6;
        s.frame.gpr[0]=0;
        for (unsigned j=0;j<8;j++) { uint64_t v=random64(); memcpy(data_ram+8*j,&v,8); }
        memcpy(s.xmm[7],(float[]){0.5f,0.25f,0.75f,1.f},16);
        const uint8_t code[]={
            0x0f,0x6e,0x04,0x83,       // loop: movd mm0,[ebx+eax*4]
            0x0f,0x60,0xc0,            // punpcklbw mm0,mm0
            0x0f,0x6f,0xc8,            // movq mm1,mm0
            0x0f,0x61,0xc0,            // punpcklwd mm0,mm0
            0x0f,0x69,0xc9,            // punpckhwd mm1,mm1
            0x0f,0x72,0xe0,0x18,       // psrad mm0,24
            0x0f,0x72,0xd1,0x18,       // psrld mm1,24
            0x0f,0x2a,0xc1,            // cvtpi2ps xmm0,mm1
            0x0f,0x16,0xc0,            // movlhps xmm0,xmm0
            0x0f,0x2a,0xc0,            // cvtpi2ps xmm0,mm0
            0x0f,0x59,0xc7,            // mulps xmm0,xmm7
            0x0f,0x2d,0xd0,            // cvtps2pi mm2,xmm0
            0x0f,0x12,0xc0,            // movhlps xmm0,xmm0
            0x0f,0x2d,0xd8,            // cvtps2pi mm3,xmm0
            0x0f,0x6b,0xd3,            // packssdw mm2,mm3
            0x0f,0x67,0xd2,            // packuswb mm2,mm2
            0x0f,0x7e,0x54,0x83,0x20,  // movd [ebx+eax*4+32],mm2
            0x83,0xc0,0x01,            // add eax,1
            0x83,0xe9,0x01,            // sub ecx,1
            0x75,0xc0,                 // jnz loop
            0x0f,0x77,                 // emms
            0xd9,0xe8,                 // fld1
            0xcc
        };
        memcpy(code_ram,code,sizeof code);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,hm,rm,s,6*20+2,false);
        assert(!hvf_precise);
    }
    for (unsigned n=0;n<4;n++) {
        X86System s=base;
        mmx_state(&s,n);
        s.fsw=0;
        s.frame.gpr[1]=n&1 ? 7 : 6;
        // A jump and more instructions after it: the first block must have
        // the budget for all of its instructions, the skipped one too.
        unsigned at=sizeof mmx_branch-2;
        memcpy(code_ram,mmx_branch,at);
        code_ram[at]=0xeb;
        code_ram[at+1]=0;
        memset(code_ram+at+2,0x90,32);
        code_ram[at+34]=0xcc;
        x86_dbt_flush(hjit);
        hvf_compare(hjit,hm,rm,s,(n&1 ? 10 : 9)+1+10,false);
        assert(!hvf_precise);
        // cmp ecx,7; cvtps2pi mm3,xmm1; jnz over: movd edx,mm3; over: jmp
        memcpy(code_ram,(uint8_t[]){0x83,0xf9,0x07, 0x0f,0x2d,0xd9, 0x75,0x03, 0x0f,0x7e,0xda, 0xeb,0x00},13);
        memset(code_ram+13,0x90,32);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,hm,rm,s,(n&1 ? 4 : 3)+1+10,false);
        assert(!hvf_precise);
        // x87 values left in the registers MMX then writes and reads:
        // movd mm1,ecx; emms; fld1; fld1; movd mm7,ecx; movq [ebx],mm6; paddb mm6,mm7
        const uint8_t mixed[]={0x0f,0x6e,0xc9, 0x0f,0x77, 0xd9,0xe8, 0xd9,0xe8,
            0x0f,0x6e,0xf9, 0x0f,0x7f,0x33, 0x0f,0xfc,0xf7, 0xcc};
        memcpy(code_ram,mixed,sizeof mixed);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,hm,rm,s,7,false);
        assert(hvf_precise==1);
    }
    for (unsigned n=0;n<600;n++) {
        X86System s=base;
        mmx_state(&s,n);
        s.ftw=0;
        s.fsw=0;
        s.frame.gpr[1]=(uint32_t)random64();
        for (unsigned j=0;j<8;j++) { uint64_t v=mmx_value(n+j); memcpy(data_ram+8*j,&v,8); }
        uint8_t code[256];
        unsigned at=0, count=0;
        bool dirty=false; // the x87 stack may hold something
        while (at<150) {
            unsigned pick=(unsigned)(random64()%16), m=0xc0|((unsigned)random64()&63);
            unsigned op=mmx_two[random64()%sizeof mmx_two], disp=(unsigned)(random64()%56);
            if (pick<7) { code[at++]=0x0f; code[at++]=(uint8_t)op; code[at++]=(uint8_t)m; dirty=true; }
            else if (pick<9) { code[at++]=0x0f; code[at++]=(uint8_t)op; code[at++]=(uint8_t)(0x43|(m&0x38)); code[at++]=(uint8_t)disp; dirty=true; }
            else if (pick==9) { code[at++]=0x0f; code[at++]=0x7f; code[at++]=(uint8_t)(0x43|(m&0x38)); code[at++]=(uint8_t)disp; dirty=true; }
            else if (pick==10) { code[at++]=0x0f; code[at++]=0x7e; code[at++]=(uint8_t)(0xc1|(m&0x38)); dirty=true; } // to ecx
            else if (pick==11) { code[at++]=0x0f; code[at++]=0x6e; code[at++]=(uint8_t)(0xc1|(m&0x38)); dirty=true; }
            else if (pick==12) { code[at++]=0x81; code[at++]=0xf9; for (unsigned j=0;j<4;j++) code[at++]=(uint8_t)random64(); } // cmp ecx,imm32
            else if (pick==13) { // jcc over one MMX instruction
                code[at++]=(uint8_t)(0x70|(random64()&15)); code[at++]=3;
                code[at++]=0x0f; code[at++]=0xef; code[at++]=(uint8_t)m;
                dirty=true;
            } else if (pick==14) { code[at++]=0x0f; code[at++]=0x77; dirty=false; }
            else if (!dirty) { // fld1; fadd st,st; fstp qword [ebx+disp]; movd mm7,ecx
                // The fast x87 path leaves a popped register's content undefined.
                memcpy(code+at,(uint8_t[]){0xd9,0xe8,0xd8,0xc0,0xdd,0x5b,(uint8_t)(disp&56),0x0f,0x6e,0xf9},10);
                at+=10;
                dirty=true;
            }
        }
        code[at++]=0x0f; code[at++]=0x77;
        memset(code+at,0x90,64);
        memcpy(code_ram,code,at+64);
        x86_dbt_flush(hjit);
        X86System probe=s;
        memcpy(rm->ram,hm->ram,hm->size);
        rm->cr3=hm->cr3;
        uint64_t end=s.frame.rip+at;
        while (probe.frame.rip<end) { assert(x86_system_step(rm,&probe).status==STEP_OK); count++; }
        hvf_compare(hjit,hm,rm,s,count,false);
        // At most one step after each x87 sequence converts the registers.
        assert(hvf_precise<=count/7+1);
    }
}

// MXCSR rounding toward zero, down and up, with every flushing mode: the
// arithmetic and conversions a game's vertex loop is made of must run
// translated, and x87 code in between keeps its own rounding.
static void hvf_rounding(X86DBT *hjit, X86Memory *hm, X86Memory *rm, X86System base,
                         uint8_t *code_ram, uint8_t *data_ram)
{
    static const uint8_t convert[]={
        0x0f,0x2d,0xcc,                  // cvtps2pi mm1,xmm4
        0x0f,0x2c,0xd5,                  // cvttps2pi mm2,xmm5
        0x0f,0x2a,0xcb,                  // cvtpi2ps xmm1,mm3
        0xf3,0x0f,0x2d,0xc4,             // cvtss2si eax,xmm4
        0xf2,0x0f,0x2d,0xd6,             // cvtsd2si edx,xmm6
        0xf3,0x0f,0x2c,0xfc,             // cvttss2si edi,xmm4
        0x66,0x0f,0x5b,0xd4,             // cvtps2dq xmm2,xmm4
        0xf2,0x0f,0xe6,0xde,             // cvtpd2dq xmm3,xmm6
        0xf2,0x0f,0x5a,0xfe,             // cvtsd2ss xmm7,xmm6
        0x66,0x0f,0x5a,0xee,             // cvtpd2ps xmm5,xmm6
        0xf3,0x0f,0x2a,0xe1,             // cvtsi2ss xmm4,ecx
        0x0f,0x5b,0x03,                  // cvtdq2ps xmm0,[ebx]
        0x0f,0x53,0xd1,                  // rcpps xmm2,xmm1
        0x0f,0x52,0xd8,                  // rsqrtps xmm3,xmm0
        0xcc};
    static const uint8_t divide[]={
        0x0f,0x5e,0xe5,                  // divps xmm4,xmm5
        0x0f,0x51,0xfc,                  // sqrtps xmm7,xmm4
        0xf2,0x0f,0x5e,0xc1,             // divsd xmm0,xmm1
        0xf2,0x0f,0x51,0xd8,             // sqrtsd xmm3,xmm0
        0x0f,0x5c,0xe4,                  // subps xmm4,xmm4
        0xcc};
    unsigned slow[3]={0};
    for (unsigned n=0;n<12000;n++) {
        X86System s=base;
        unsigned part=n/4000;
        if (!(n%4000)) {
            const uint8_t *code=(const uint8_t *[]){flush_code,convert,divide}[part];
            memcpy(code_ram,code,(size_t[]){sizeof flush_code,sizeof convert,sizeof divide}[part]);
            x86_dbt_flush(hjit);
        }
        flush_state(&s,data_ram);
        if (part==1) {
            mmx_state(&s,n);
            s.fsw=0;
            s.frame.gpr[1]=(uint32_t)random64();
            for (unsigned i=0;i<4;i++) {
                data_ram[4*i+3]&=0x7f; // a root of it is taken
                // Halves, values near them, and some out of range.
                float f=(float)((int64_t)(random64()%4001)-2000)/2;
                if (random64()&1) f+=(float)((int64_t)(random64()%2001)-1000)/4096;
                if (!(random64()&31)) f*=1e8f;
                memcpy(s.xmm[4]+4*i,&f,4);
                f=-f*0.75f;
                memcpy(s.xmm[5]+4*i,&f,4);
                double d=f/3;
                memcpy(s.xmm[6]+8*(i&1),&d,8);
            }
        } else if (part==2) {
            for (unsigned x=0;x<8;x++) for (unsigned i=0;i<16;i++) if ((x<2 ? i&7 : i&3)==(x<2 ? 7 : 3)) s.xmm[x][i]&=0x7f;
            for (unsigned i=0;i<4;i++) { float f=1+(float)(random64()%100000)/7; memcpy(s.xmm[5]+4*i,&f,4); }
            double d=1+(double)(random64()%100000)/7;
            memcpy(s.xmm[1],&d,8);
        }
        s.mxcsr=0x1f80 | (n&3)<<13 | (unsigned[]){0,0x40,0x8000,0x8040}[(n>>2)&3];
        uint64_t before=x86_dbt_stats(hjit).recovered;
        hvf_compare(hjit,hm,rm,s,(unsigned[]){FLUSH_STEPS,14,5}[part],false);
        slow[part]+=(unsigned)(x86_dbt_stats(hjit).recovered-before)+hvf_precise;
    }
    // Only conversions out of range leave the translation, as they do when
    // rounding to nearest.
    printf("HVF rounding modes: %u of %u, %u of %u and %u of %u instructions one at a time\n",
           slow[0],4000*FLUSH_STEPS,slow[1],4000*14,slow[2],4000*5);
    assert(slow[0]<40 && slow[1]<4000*14/20 && !slow[2]);

    // x87 arithmetic between two SSE operations, entered in one mode, then
    // another: the same code, x87 always rounding to nearest.
    static const uint8_t mixed[]={
        0xf3,0x0f,0x58,0x03,             // addss xmm0,[ebx]
        0xd9,0x03,                       // fld dword [ebx]
        0xd8,0x73,0x04,                  // fdiv dword [ebx+4]
        0xd9,0x5b,0x08,                  // fstp dword [ebx+8]
        0xf3,0x0f,0x59,0x43,0x08,        // mulss xmm0,[ebx+8]
        0x90,
        0xcc};
    memcpy(code_ram,mixed,sizeof mixed);
    x86_dbt_flush(hjit);
    for (unsigned n=0;n<4000;n++) {
        X86System s=base;
        s.fast_x87=true;
        s.fcw=0x37f;
        s.fsw=0;
        s.ftw=0;
        s.mxcsr=0x1f80 | (n&3)<<13;
        float f[3];
        for (unsigned i=0;i<3;i++) f[i]=1+(float)(random64()%1000003)/97;
        memcpy(data_ram,f,8);
        memcpy(s.xmm[0],f+2,4);
        for (unsigned done=0;done<6;) {
            unsigned ran=x86_dbt_dispatch(hjit,hm,&s,6-done,NULL);
            if (!ran) { assert(x86_dbt_precise_step(hjit,hm,&s).status==STEP_OK); ran=1; }
            done+=ran;
        }
        volatile float a=f[0], b=f[1], x=f[2], q=(float)((double)a/(double)b), stored, sum;
        fesetround((int[]){FE_TONEAREST,FE_DOWNWARD,FE_UPWARD,FE_TOWARDZERO}[n&3]);
        x=x+a;
        x=x*q;
        fesetround(FE_TONEAREST);
        memcpy((void *)&stored,data_ram+8,4);
        memcpy((void *)&sum,s.xmm[0],4);
        assert(stored==q && sum==x);
    }
    puts("PASS HVF rounding modes, and x87 code between them");
}

// FDIV and FDIVR from memory where the fast path gives up: a zero divisor, an
// infinity, a NaN. The step that takes over must divide as well.
static void hvf_x87_divide(X86DBT *hjit, X86Memory *hm, X86Memory *rm, X86System base,
                           uint8_t *code_ram, uint8_t *data_ram)
{
    static const uint32_t values[]={0x3f800000,0x40800000,0,0x80000000,0x7f800000,0x7fc00000,0x3f000000,0xc0000000};
    for (unsigned form=0;form<8;form++) {
        // fld dword/qword [ebx]; fsub/fsubr/fdiv/fdivr dword/qword [ebx+8]; fstp dword [ebx+16]
        bool wide=form&4;
        memcpy(code_ram,(uint8_t[]){wide ? 0xdd : 0xd9,0x03, wide ? 0xdc : 0xd8,0x63+8*(form&3),0x08, 0xd9,0x5b,0x10, 0xcc},9);
        x86_dbt_flush(hjit);
        for (unsigned n=0;n<128;n++) {
            X86System s=base;
            s.fcw=0x37f;
            s.fsw=0;
            s.ftw=0;
            s.mxcsr=n&64 ? 0x7f80 : 0x1f80;
            for (unsigned i=0;i<2;i++) {
                float f;
                memcpy(&f,&values[(i ? n>>3 : n)&7],4);
                double d=f;
                memcpy(data_ram+8*i,wide ? (void *)&d : (void *)&f,wide ? 8 : 4);
            }
            hvf_compare(hjit,hm,rm,s,3,false);
        }
    }
    puts("PASS x87 subtraction and division from memory, past the fast path too");
}

static void hvf_compat32_paths(void)
{
    const size_t ram_size=256u*1024u; // 64 pages, 16 KiB aligned
    uint8_t *hram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    uint8_t *rram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    assert(hram!=MAP_FAILED && rram!=MAP_FAILED);
    X86Memory hm={.ram=hram,.size=ram_size,.cr3=0};
    X86Memory rm={.ram=rram,.size=ram_size,.cr3=0};
    // Build 4-level page tables at pages 0..3 (CR3=0):
    //   VA 0x4000 -> PA 0x4000 (code, user RW)
    //   VA 0x6000..0x9000 -> PA 0x6000..0x9000 (data/stack, user RW, clean -> tests RO->RW dirty!)
    //   VA 0xa000 -> unmapped (#PF test!)
    uint64_t *pml4=(uint64_t *)(hram+0x0000);
    uint64_t *pdpt=(uint64_t *)(hram+0x1000);
    uint64_t *pd=(uint64_t *)(hram+0x2000);
    uint64_t *pt=(uint64_t *)(hram+0x3000);
    pml4[0]=0x1007; pdpt[0]=0x2007; pd[0]=0x3007;
    pt[4]=0x4067; // code page (A|D|U|W|P)
    pt[5]=0x5067; // code page 2
    pt[6]=0x6007; // data page (clean: A=0, D=0! tests demand-paging + RO->RW upgrade)
    pt[7]=0x7067; // data page 2 (dirty)
    pt[8]=0x8067; // stack page
    pt[9]=0x9067; // stack page 2
    // Second CR3 at pages 16..19 (0x10000..0x13000): maps VA 0x6000 -> PA 0x14000!
    uint64_t *pml4_b=(uint64_t *)(hram+0x10000);
    uint64_t *pdpt_b=(uint64_t *)(hram+0x11000);
    uint64_t *pd_b=(uint64_t *)(hram+0x12000);
    uint64_t *pt_b=(uint64_t *)(hram+0x13000);
    pml4_b[0]=0x11007; pdpt_b[0]=0x12007; pd_b[0]=0x13007;
    pt_b[4]=0x4067; pt_b[6]=0x14067; pt_b[7]=0x7067; pt_b[8]=0x8067; pt_b[9]=0x9067;

    X86DBT *hjit=x86_dbt_create();
    assert(hjit);
    x86_dbt_set_coherent(hjit,true);

    X86System base=cpu();
    base.code64=false;
    base.segment[1]=27; // user ring 3 compat32
    base.segment[2]=35;
    base.mxcsr=0x1f80;
    base.fpu_initialized=true;
    base.fcw=0x037f;
    base.fsw=0; base.ftw=0;
    base.frame.rip=0x4000;
    base.frame.gpr[4]=0x9800; // ESP
    base.frame.gpr[5]=0x9800; // EBP
    base.frame.gpr[3]=0x6000; // EBX
    base.frame.gpr[6]=0x6000; // ESI
    base.frame.gpr[7]=0x7000; // EDI

    // Test 1: ALU + memory + clean->dirty RO->RW store + CALL/RET + PUSH [mem] + CALL [mem] + loop
    {
        uint32_t init_vals[8]={10,20,30,40,0x4030,0x12345678,0xdeadbeef,7};
        memcpy(hram+0x6000,init_vals,sizeof init_vals);
        uint8_t code[]={
            0x8b,0x03,             // 0x4000: mov eax,[ebx]          (read clean page 6 -> RO!)
            0x03,0x43,0x04,        // 0x4002: add eax,[ebx+4]        (30)
            0x89,0x43,0x08,        // 0x4005: mov [ebx+8],eax        (write clean page 6 -> RO->RW upgrade!)
            0xff,0x73,0x14,        // 0x4008: push dword [ebx+0x14]  (PUSH_MEMORY)
            0x5a,                  // 0x400b: pop edx
            0xff,0x53,0x10,        // 0x400c: call dword [ebx+0x10]  (INDIRECT CALL -> 0x4030)
            0x01,0xc8,             // 0x400f: add eax,ecx
            0x0f,0xb1,0x53,0x08,   // 0x4011: cmpxchg [ebx+8],edx
            0x0f,0xc1,0x43,0x0c,   // 0x4015: xadd [ebx+0xc],eax
            0x89,0x07,             // 0x4019: mov [edi],eax
            0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,
            // 0x4030:
            0x55,                  // push ebp
            0x89,0xe5,             // mov ebp,esp
            0xb9,0x05,0x00,0x00,0x00, // mov ecx,5
            0x01,0xc8,             // loop: add eax,ecx
            0x49,                  // dec ecx
            0x75,0xfb,             // jnz loop
            0xc9,                  // leave
            0xc3,                  // ret
        };
        memcpy(hram+0x4000,code,sizeof code);
        hvf_compare(hjit,&hm,&rm,base,30,false);
    }

    // The 32-bit HVF emitter has its own loop back-edge. Exercise both
    // taken and fall-through edges with live flags across scalar and packed adds.
    {
        X86System s=base;
        s.frame.gpr[0]=0;
        memcpy(s.xmm[0],(float[]){1,2,3,4},16);
        memcpy(s.xmm[1],(float[]){2,-3,4,-5},16);
        const uint8_t code[]={
            0x40,                       // inc eax
            0x83,0xf8,0x05,             // cmp eax,5
            0x0f,0x58,0xc1,             // addps xmm0,xmm1
            0xf3,0x0f,0x58,0xc8,        // addss xmm1,xmm0
            0x75,0xf3,                  // jne loop
            0xcc
        };
        memcpy(hram+0x4000,code,sizeof code);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s,25,false);
    }

    // Scaled LEA must read both old inputs and preserve the preceding CMP.
    {
        X86System s=base;
        s.frame.gpr[0]=0xfffffff0u;
        s.frame.gpr[1]=4;
        const uint8_t code[]={
            0x83,0xf9,0x04,          // cmp ecx,4
            0x8d,0x4c,0x88,0x08,     // lea ecx,[eax+ecx*4+8]
            0x8d,0x04,0x40,          // lea eax,[eax+eax*2]
            0x8d,0x50,0xc4,          // lea edx,[eax-60]
            0x0f,0x94,0xc3,          // sete bl
            0xcc
        };
        memcpy(hram+0x4000,code,sizeof code);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s,5,false);
    }

    hvf_mmx(hjit,&hm,&rm,base,hram+0x4000,hram+0x6000);
    hvf_averages(hjit,&hm,&rm,base,hram+0x4000,hram+0x6000);
    // A page fault in an MMX load or store comes before any change.
    for (unsigned store=0;store<2;store++) {
        X86System s=base;
        mmx_state(&s,2);
        s.frame.gpr[1]=0xa000;
        const uint8_t code[]={0x0f,0x77, 0xd9,0xe8, 0xdd,0xd8, 0x0f,store ? 0x7f : 0x6f,0x01, 0xcc};
        memcpy(hram+0x4000,code,sizeof code);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s,3,true);
        const uint8_t plain[]={0x0f,0xfd,0xc1, 0x0f,store ? 0x7e : 0x6e,0x01, 0xcc};
        memcpy(hram+0x4000,plain,sizeof plain);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s,1,true);
    }

    // Test 2: SSE + fast_x87 (exact + irrational FSQRT verifying MXCSR preservation) + RDTSC fallback
    {
        float fvals[4]={1.5f, 2.25f, -3.5f, 4.0f};
        double dval=7.5; // 1.5 + 7.5 = 9.0 -> sqrt = 3.0 exact!
        memcpy(hram+0x6000,fvals,sizeof fvals);
        memcpy(hram+0x6020,&dval,sizeof dval);
        uint8_t code[]={
            0x0f,0x28,0x03,        // movaps xmm0,[ebx]
            0x0f,0x58,0x03,        // addps xmm0,[ebx]
            0x0f,0x29,0x07,        // movaps [edi],xmm0
            0xd9,0x03,             // fld dword [ebx]      (1.5)
            0xdc,0x43,0x20,        // fadd qword [ebx+0x20] (9.0)
            0xd9,0xfa,             // fsqrt                (3.0)
            0xdd,0x5f,0x10,        // fstp qword [edi+0x10]
            0xd9,0x43,0x04,        // fld dword [ebx+4]    (2.25)
            0xdb,0x5f,0x20,        // fistp dword [edi+0x20]
            0xd9,0x03,             // fld dword [ebx]      (1.5 -> irrational sqrt! tests FPSR preservation!)
            0xd9,0xfa,             // fsqrt
            0xdd,0xd8,             // fstp st(0)
            0x0f,0x31,             // rdtsc (non-HVF fallback -> must return to HVF!)
            0x89,0x47,0x28,        // mov [edi+0x28],eax
            0xcc,                  // stop block decode
        };
        memcpy(hram+0x4000,code,sizeof code);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,base,14,false);
    }

    {
        const uint8_t code[]={
            0x8f,0x07,                 // pop [edi]
            0x8f,0x44,0x24,0x10,       // pop [esp+16]
            0x50, 0x8f,0x47,0x04,      // push eax; pop [edi+4]
            0xcc
        };
        memcpy(hram+0x4000,code,sizeof code);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,base,4,false);
    }

    // A thread without the FPU (CR0.TS), in a loop that jumps over its only
    // vector instruction: it runs at full speed, and the same code with the
    // FPU takes the other path.
    {
        const uint8_t code[]={
            0x83,0xf8,0x05,            // cmp eax,5
            0x74,0x03,                 // je +3
            0x0f,0x28,0xc8,            // movaps xmm1,xmm0
            0x49, 0x75,0xf5,           // dec ecx; jnz back
            0xeb,0xfe
        };
        memcpy(hram+0x4000,code,sizeof code);
        x86_dbt_flush(hjit);
        X86System off=base, on=base;
        off.cr0|=8;
        off.frame.gpr[0]=5;
        off.frame.gpr[1]=on.frame.gpr[1]=100;
        on.frame.gpr[0]=6;
        uint64_t before[11], after[11], opcodes[8];
        x86_dbt_hvf_stops(hjit,opcodes,0,before);
        for (unsigned j=0;j<3;j++) {
            hvf_compare(hjit,&hm,&rm,off,300,false);
            hvf_compare(hjit,&hm,&rm,on,300,false);
        }
        x86_dbt_hvf_stops(hjit,opcodes,0,after);
        assert(after[2]==before[2]); // never sent away for want of the FPU
    }

    // Packed doubles from both RAM and live XMM registers. The final
    // divide retries on +0/-0 in lane one, then execution resumes.
    {
        const double inputs[]={3.5,2, 4,-1, 5,2, 3,-0.0};
        memcpy(hram+0x6000,inputs,sizeof inputs);
        const uint8_t code[]={
            0x66,0x0f,0x10,0x3b,      // movupd xmm7,[ebx]
            0x66,0x0f,0x59,0x7b,16,   // mulpd xmm7,[ebx+16]
            0x66,0x0f,0x10,0x53,32,   // movupd xmm2,[ebx+32]
            0x66,0x0f,0x58,0xfa,      // addpd xmm7,xmm2
            0x66,0x0f,0x5e,0x7b,48,   // divpd xmm7,[ebx+48]
            0x66,0x0f,0x11,0x3f,      // movupd [edi],xmm7
            0xcc
        };
        memcpy(hram+0x4000,code,sizeof code);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,base,6,false);
    }

    // Test 3: Split cross-page read & write + #PF on unmapped page 0xa000 (exact RIP/GPRs/RFLAGS!)
    {
        uint32_t split_v=0x11223344;
        memcpy(hram+0x6ffe,&split_v,4);
        X86System sp=base;
        sp.frame.gpr[3]=0x6ffe;
        sp.frame.gpr[6]=0xa000; // unmapped!
        uint8_t code[]={
            0x8b,0x03,             // mov eax,[ebx] (crosses 0x6ffe..0x7001!)
            0x05,0x01,0x00,0x00,0x00, // add eax,1
            0x89,0x03,             // mov [ebx],eax (split store!)
            0x8b,0x16,             // mov edx,[esi] (#PF at 0xa000!)
            0xcc,                  // stop block decode
        };
        memcpy(hram+0x4000,code,sizeof code);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,sp,4,true);
    }

    // Test 4: Self-modifying code (ROLE_CODE write abort -> host sens_active -> HVF recompile!)
    {
        X86System smc=base;
        smc.frame.gpr[3]=0x4010;
        // 0x4000: mov dword [ebx], 0x90000000+... (patches 0x4010 from mov eax,1 to mov eax,2!)
        uint8_t code[]={
            0xc7,0x03,0xb8,0x02,0x00,0x00, // 0x4000: mov dword [ebx], 0x000002b8
            0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,
            0xb8,0x01,0x00,0x00,0x00,      // 0x4010: mov eax,1 (patched to mov eax,2!)
            0x89,0x07,                     // 0x4015: mov [edi],eax
            0xcc,                          // stop block decode
        };
        memcpy(hram+0x4000,code,sizeof code);
        x86_dbt_flush(hjit);
        // First warm 0x4010 in HVF cache so page 4 has ROLE_CODE!
        smc.frame.rip=0x4010;
        hvf_compare(hjit,&hm,&rm,smc,2,false);
        // Now execute from 0x4000 to overwrite 0x4010 and execute the new code!
        smc.frame.rip=0x4000;
        hvf_compare(hjit,&hm,&rm,smc,13,false);
    }

    // Test 5: CR3 switch (same VA 0x6000 maps to PA 0x6000 in CR3=0 vs PA 0x14000 in CR3=0x10000!)
    {
        *(uint32_t *)(hram+0x6000)=0xaaaaaaaa;
        *(uint32_t *)(hram+0x14000)=0xbbbbbbbb;
        uint8_t code[]={
            0x8b,0x03, // mov eax,[ebx]
            0x89,0x07, // mov [edi],eax
            0xcc,      // stop block decode
        };
        memcpy(hram+0x4000,code,sizeof code);
        x86_dbt_flush(hjit);
        hm.cr3=0;
        hvf_compare(hjit,&hm,&rm,base,2,false);
        hm.cr3=0x10000;
        hvf_compare(hjit,&hm,&rm,base,2,false);
        hm.cr3=0;
        hvf_compare(hjit,&hm,&rm,base,2,false);
    }

    // CR3 A uses page 3 as a leaf table. CR3 B maps that physical page
    // as data. Repeated user stores should eventually run in hardware.
    {
        const uint8_t code[]={
            0x89,0x03, // mov [ebx],eax
            0x40,      // inc eax
            0x49,      // dec ecx
            0x75,0xfa, // jne loop
            0xcc
        };
        X86System s=base;
        memcpy(hram+0x4000,code,sizeof code);
        pt_b[6]=0x3067;
        s.frame.gpr[3]=0x6800;
        s.frame.gpr[1]=8192;
        s.frame.gpr[0]=0;
        hm.cr3=0;
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s,4,false);
        hm.cr3=0x10000;
        uint64_t before=0, after=0;
        assert(x86_dbt_hvf_stats(hjit,NULL,NULL,NULL,&before,NULL));
        hvf_compare(hjit,&hm,&rm,s,4*8192,false);
        assert(x86_dbt_hvf_stats(hjit,NULL,NULL,NULL,&after,NULL));
        assert(*(uint32_t *)(hram+0x3800)==8191);
        assert(after>before && after-before<2048);
        // Change A's translation through B. Returning to A must use
        // the new mapping, even if the old one was cached before the loop.
        s.frame.gpr[3]=0x6030;
        s.frame.gpr[0]=0x9067;
        s.frame.gpr[1]=1;
        hvf_compare(hjit,&hm,&rm,s,4,false);
        assert(pt[6]==0x9067);
        hm.cr3=0;
        s.frame.gpr[3]=0x6800;
        s.frame.gpr[0]=0xabcdef;
        hvf_compare(hjit,&hm,&rm,s,4,false);
        assert(*(uint32_t *)(hram+0x9800)==0xabcdef);
        // In contrast, an alias of the active code page table must
        // keep intercepting stores even after the cache was rebuilt.
        pt[6]=0x3067;
        x86_dbt_flush(hjit);
        s.frame.gpr[0]=0;
        s.frame.gpr[1]=2048;
        assert(x86_dbt_hvf_stats(hjit,NULL,NULL,NULL,&before,NULL));
        hvf_compare(hjit,&hm,&rm,s,4*2048,false);
        assert(x86_dbt_hvf_stats(hjit,NULL,NULL,NULL,&after,NULL));
        assert(after-before>=2048);
        pt[6]=0x6067;
        pt_b[6]=0x14067;
        x86_dbt_flush(hjit);
    }

    // Test 6: REP MOVSD + REP STOSD + FISTP qword + mid-REP #PF + return to HVF
    {
        for (unsigned k=0;k<16;k++) ((uint32_t *)(hram+0x6000))[k]=0x1000+k;
        X86System rep=base;
        rep.frame.gpr[0]=0x55aa1234; // EAX for STOSD
        rep.frame.gpr[1]=16;         // ECX=16
        uint8_t code[]={
            0xf3,0xa5,             // rep movsd (16 dwords from 0x6000 -> 0x7000, inline in HVF!)
            0xb9,0x08,0x00,0x00,0x00, // mov ecx,8
            0xf3,0xab,             // rep stosd (8 dwords at 0x7040, inline in HVF!)
            0xd9,0x43,0x04,        // fld dword [ebx+4] (2.25 -> wait, reload from 0x6000)
            0xdf,0x7f,0x00,        // fistp qword [edi] (64-bit FISTP!)
            0x8b,0x47,0xfc,        // mov eax,[edi-4]
            0xcc,                  // stop block decode
        };
        float fv=42.0f;
        int64_t i64=-1234567;
        double d_div=2.5, d_num=9.25; // 9.25 fprem 2.5 = 1.75 (q=3) exact!
        memcpy(hram+0x6040,&fv,4);
        memcpy(hram+0x6048,&i64,8);
        memcpy(hram+0x6050,&d_div,8);
        memcpy(hram+0x6058,&d_num,8);
        code[11]=0x40; // fld dword [ebx+0x40] (42.0 -> fistp qword = 42!)
        memcpy(hram+0x4000,code,sizeof code);
        hm.cr3=0;
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,rep,28,false);

        // Test 7: FILD m64 + FPREM + REPE CMPSB
        uint8_t code7[]={
            0xdf,0x6b,0x48,        // fild qword [ebx+0x48] (-1234567)
            0xdd,0x5b,0x60,        // fstp qword [ebx+0x60]
            0xdd,0x43,0x50,        // fld qword [ebx+0x50]  (2.5 -> st1)
            0xdd,0x43,0x58,        // fld qword [ebx+0x58]  (9.25 -> st0)
            0xd9,0xf8,             // fprem                 (1.75, q=3 -> C0=0,C3=1,C1=1)
            0xdd,0x5b,0x68,        // fstp qword [ebx+0x68]
            0xdd,0xd8,             // fstp st(0)
            0xf3,0xa6,             // repe cmpsb (7 iterations: "hello " match, 'w'!='x')
            0xcc,
        };
        memcpy(hram+0x6100,"hello world!",12);
        memcpy(hram+0x7100,"hello xorld!",12);
        X86System r7=base;
        r7.frame.gpr[1]=12;
        r7.frame.gpr[6]=0x6100;
        r7.frame.gpr[7]=0x7100;
        memcpy(hram+0x4000,code7,sizeof code7);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,r7,14,false);

        // Test 8: FWAIT + BRK #2 x87 transcendentals (FPATAN, FYL2X) + REPNE SCASB
        uint8_t code8[]={
            0x9b,                  // fwait
            0xdd,0x43,0x50,        // fld qword [ebx+0x50]  (2.5 -> st1 = y)
            0xdd,0x43,0x58,        // fld qword [ebx+0x58]  (9.25 -> st0 = x)
            0xd9,0xf3,             // fpatan                (atan2(2.5, 9.25))
            0xdd,0x5b,0x70,        // fstp qword [ebx+0x70]
            0xdd,0x43,0x50,        // fld qword [ebx+0x50]  (2.5 -> st1 = y)
            0xdd,0x43,0x58,        // fld qword [ebx+0x58]  (9.25 -> st0 = x)
            0xd9,0xf1,             // fyl2x                 (2.5 * log2(9.25))
            0xdd,0x5b,0x78,        // fstp qword [ebx+0x78]
            0xf2,0xae,             // repne scasb           (find 'w' in "hello world!")
            0xcc,
        };
        X86System r8=base;
        r8.frame.gpr[0]='w';
        r8.frame.gpr[1]=12;
        r8.frame.gpr[7]=0x6100;
        memcpy(hram+0x4000,code8,sizeof code8);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,r8,16,false);

        // Test 9: RSQRTPS/RCPPS/RSQRTSS/RCPSS (normal + subnormal), FLDCW/FNSTCW, STMXCSR/LDMXCSR, SEG_READ
        float f4[4]={4.0f, -2.0f, 1e-40f, 0.25f};
        memcpy(hram+0x6080,f4,16);
        uint16_t cw_new=0x037fu;
        memcpy(hram+0x6090,&cw_new,2);
        uint8_t code9[]={
            0x0f,0x53,0x83,0x80,0x00,0x00,0x00, // rcpps xmm0,[ebx+0x80]
            0x0f,0x11,0x83,0xa0,0x00,0x00,0x00, // movups [ebx+0xa0],xmm0
            0x0f,0x52,0x8b,0x80,0x00,0x00,0x00, // rsqrtps xmm1,[ebx+0x80]
            0x0f,0x11,0x8b,0xb0,0x00,0x00,0x00, // movups [ebx+0xb0],xmm1
            0xf3,0x0f,0x53,0xc0,                // rcpss xmm0,xmm0
            0xf3,0x0f,0x52,0xc9,                // rsqrtss xmm1,xmm1
            0xd9,0xbb,0x92,0x00,0x00,0x00,      // fnstcw [ebx+0x92]
            0xd9,0xab,0x90,0x00,0x00,0x00,      // fldcw [ebx+0x90]
            0x0f,0xae,0x9b,0x94,0x00,0x00,0x00, // stmxcsr [ebx+0x94]
            0x0f,0xae,0x93,0x94,0x00,0x00,0x00, // ldmxcsr [ebx+0x94]
            0x8c,0xd8,                          // mov eax,ds
            0xcc,
        };
        memcpy(hram+0x4000,code9,sizeof code9);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,base,11,false);
    }

    // Subnormal flushing under the hypervisor, and back: the slot's FPCR
    // must follow MXCSR.
    memcpy(hram+0x4000,flush_code,sizeof flush_code);
    x86_dbt_flush(hjit);
    for (unsigned n=0;n<20000;n++) {
        X86System s=base;
        s.mxcsr=0x1f80 | (unsigned[]){0,0x40,0x8000,0x8040}[n&3];
        flush_state(&s,hram+0x6000);
        hvf_compare(hjit,&hm,&rm,s,FLUSH_STEPS,false);
    }

    hvf_x87_divide(hjit,&hm,&rm,base,hram+0x4000,hram+0x6000);
    hvf_rounding(hjit,&hm,&rm,base,hram+0x4000,hram+0x6000);

    // An indirect jump ends the block: address spaces with other MXCSR modes
    // may share it, but not where MIN and MAX need another translation.
    {
        const uint8_t select[]={
            0xf3,0x0f,0x5d,0x53,0x14,        // minss xmm2,[ebx+20]
            0x66,0x0f,0x5f,0xfe,             // maxpd xmm7,xmm6
            0xff,0xe1};                      // jmp ecx
        memcpy(hram+0x4000,select,sizeof select);
        x86_dbt_flush(hjit);
        for (unsigned n=0;n<400;n++) {
            X86System s=base;
            s.frame.gpr[1]=0x4000;
            s.mxcsr=0x1f80 | (unsigned[]){0,0x40,0x8000,0x8040}[n&3];
            flush_state(&s,hram+0x6000);
            hvf_compare(hjit,&hm,&rm,s,6,false);
        }
    }

    // Exercise narrow products inside HVF with lazy flags, aliased
    // operands, and both a byte and a word read through the shadow MMU.
    {
        const uint8_t products[]={
            0x01,0xc9,             // add ecx,ecx
            0xf6,0xe2,             // mul dl
            0xf6,0xec,             // imul ah
            0xf6,0x23,             // mul byte [ebx]
            0x66,0xf7,0xea,        // imul dx
            0x66,0xf7,0x23,        // mul word [ebx]
            0xcc};
        memcpy(hram+0x4000,products,sizeof products);
        x86_dbt_flush(hjit);
        for (unsigned n=1;n<=6;n++) hvf_compare(hjit,&hm,&rm,base,n,false);
    }
    // A prefetched neighbor must trap on its first store while clean.
    // An untouched neighbor must still set A on demand. A missing one
    // must fault at the exact instruction following the successful ones.
    {
        const uint8_t code[]={
            0x8b,0x03,                     // mov eax,[ebx]
            0x89,0x83,0,0x10,0,0,        // mov [ebx+4096],eax
            0x8b,0x8b,0,0x20,0,0,        // mov ecx,[ebx+8192]
            0x8b,0x93,0,0x30,0,0,0xcc};  // mov edx,[ebx+12288]
        memcpy(hram+0x4000,code,sizeof code);
        X86System s=base;
        s.frame.gpr[3]=0xc000;
        pt[12]=0x18067; pt[13]=0x1b027; pt[14]=0x1a007; pt[15]=0;
        memset(hram+0x18000,0x9a,4);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s,4,true);
        assert(pt[13]==0x1b067 && pt[14]==0x1a027);
    }
    // The block is longer than the requested slice. A warm dispatch must
    // retire the exact linear prefix without a round trip per instruction.
    {
        memset(hram+0x4000,0x40,24); // INC EAX in compat mode
        hram[0x4018]=0xcc;
        x86_dbt_flush(hjit);
        for (unsigned i=0;i<4;i++) hvf_compare(hjit,&hm,&rm,base,13,false);
        X86System got=base;
        got.fast_x87=true;
        assert(x86_dbt_dispatch(hjit,&hm,&got,13,NULL)==13);
        assert(got.frame.rip==0x400d && got.ticks==base.ticks+13);
        assert(got.frame.gpr[0]==(uint32_t)(base.frame.gpr[0]+13));
    }
    // Register-resident lazy flags, TRAMP_CF, RO->RW RMW fault ordering,
    // fast ROL/ROR (const & variable, dead & live flags), CDQ, narrow TEST+JCC,
    // LDUR/STUR negative offsets & underflow, 4..5 GiB alias, indexed hvf_addr,
    // STUR-based PUSH/CALL/INDIRECT, and HVF SSE memory-operand math.
    {
        // 10a: TRAMP_CF + INC/DEC [mem] on clean (D=0) page + ROL/ROR + CDQ
        const uint8_t code10[]={
            0x01,0xd0,             // add eax,edx (sets CF=1)
            0xff,0x03,             // inc dword [ebx] (RO->RW fault + TRAMP_CF preserves CF=1)
            0x11,0xc9,             // adc ecx,ecx (consumes preserved CF=1)
            0xc1,0xc0,0x05,        // rol eax,5 (dead flags)
            0xc1,0xca,0x0d,        // ror edx,13 (dead flags)
            0xd3,0xc0,             // rol eax,cl (variable)
            0xd3,0xca,             // ror edx,cl (variable)
            0x99,                  // cdq
            0x29,0xc0,             // sub eax,eax (CF=0)
            0x01,0xd0,             // add eax,edx (live flags before rol)
            0xc1,0xc0,0x01,        // rol eax,1 (live flags before memory load)
            0xff,0x4b,0x04,        // dec dword [ebx+4] (TRAMP_CF preserves CF from rol)
            0x19,0xf7,             // sbb edi,esi
            0xcc
        };
        memcpy(hram+0x4000,code10,sizeof code10);
        X86System s=base;
        s.frame.gpr[0]=0xffffffffu;
        s.frame.gpr[1]=7;
        s.frame.gpr[2]=0x80000005u;
        s.frame.gpr[3]=0xc000;
        s.frame.gpr[6]=3;
        s.frame.gpr[7]=10;
        pt[12]=0x18027; // D=0 clean page -> forces RO->RW fault on inc dword [ebx]
        *(uint32_t *)(hram+0x18000)=0x7fffffffu;
        *(uint32_t *)(hram+0x18004)=1;
        x86_dbt_flush(hjit);
        for (unsigned n=1;n<=13;n++) {
            pt[12]=0x18027;
            *(uint32_t *)(hram+0x18000)=0x7fffffffu;
            *(uint32_t *)(hram+0x18004)=1;
            x86_dbt_flush(hjit);
            hvf_compare(hjit,&hm,&rm,s,n,false);
        }
        pt[12]=0x18067;

        // 10b: LDUR/STUR negative frame, indexed [esi+eax*4+0x400], narrow MOV/EXTEND,
        // narrow TEST+JZ, PUSH/CALL/INDIRECT/LEAVE/RET, and SSE memory-operand math.
        const uint8_t code11[]={
            0x8b,0x45,0xf4,                    // mov eax,[ebp-12]
            0x03,0x84,0x86,0x00,0x04,0x00,0x00,// add eax,[esi+eax*4+0x400]
            0x8a,0x45,0xf8,                    // mov al,[ebp-8]
            0x66,0x8b,0x55,0xfa,               // mov dx,[ebp-6]
            0x0f,0xbe,0x4d,0xf8,               // movsx ecx,byte [ebp-8]
            0x0f,0xbf,0x7d,0xfa,               // movsx edi,word [ebp-6]
            0xf6,0xc2,0x0c,                    // test dl,0xc
            0x74,0x02,                         // jz +2
            0x01,0xc8,                         // add eax,ecx
            0xf6,0xc4,0x01,                    // test ah,1
            0x75,0x02,                         // jnz +2
            0x31,0xd0,                         // xor eax,edx
            0xf2,0x0f,0x10,0x45,0xe0,          // movsd xmm0,[ebp-0x20]
            0xf2,0x0f,0x59,0x45,0xe8,          // mulsd xmm0,[ebp-0x18]
            0xf2,0x0f,0x58,0x43,0x10,          // addsd xmm0,[ebx+0x10]
            0xf2,0x0f,0x11,0x45,0xd8,          // movsd [ebp-0x28],xmm0
            0x0f,0x10,0x4b,0x20,               // movups xmm1,[ebx+0x20]
            0x0f,0x59,0x4d,0xc0,               // mulps xmm1,[ebp-0x40]
            0x0f,0x58,0x4b,0x30,               // addps xmm1,[ebx+0x30]
            0x0f,0x11,0x4d,0xb0,               // movups [ebp-0x50],xmm1
            0x54,                              // push esp
            0x5a,                              // pop edx
            0xff,0x53,0x04,                    // call [ebx+4] -> 0x4060
            0xcc
        };
        const uint8_t callee11[]={
            0x55,                              // push ebp
            0x89,0xe5,                         // mov ebp,esp
            0x53,                              // push ebx
            0x5b,                              // pop ebx
            0xc9,                              // leave
            0xc3                               // ret
        };
        memset(hram+0x4000,0xcc,128);
        memcpy(hram+0x4000,code11,sizeof code11);
        memcpy(hram+0x4060,callee11,sizeof callee11);
        X86System s11=base;
        s11.frame.gpr[4]=0x8800; // ESP (separate stack page from EBP frame data)
        s11.frame.gpr[5]=0x7800; // EBP
        s11.frame.gpr[3]=0x6000; // EBX
        s11.frame.gpr[6]=0x6000; // ESI
        *(uint32_t *)(hram+0x7800-12)=2;
        *(uint32_t *)(hram+0x6000+2*4+0x400)=0x12340100u;
        *(int8_t *)(hram+0x7800-8)=-42;
        *(int16_t *)(hram+0x7800-6)=-1024;
        *(uint32_t *)(hram+0x6004)=0x4060u;
        double d1=1.5, d2=2.25, d3=-0.75;
        memcpy(hram+0x7800-0x20,&d1,8);
        memcpy(hram+0x7800-0x18,&d2,8);
        memcpy(hram+0x6010,&d3,8);
        float vf1[4]={1.0f,-2.0f,3.5f,4.25f}, vf2[4]={0.5f,1.5f,-1.0f,2.0f}, vf3[4]={0.25f,0.75f,1.25f,-0.5f};
        memcpy(hram+0x6020,vf1,16);
        memcpy(hram+0x7800-0x40,vf2,16);
        memcpy(hram+0x6030,vf3,16);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s11,27,false);
        // Repeat with untaken narrow TEST branches (dl=0x04, ah=0x00 -> 29 steps).
        *(uint32_t *)(hram+0x6000+2*4+0x400)=0x12340000u;
        *(int16_t *)(hram+0x7800-6)=0x0004;
        hvf_compare(hjit,&hm,&rm,s11,29,false);

        // 10c: Negative LDUR underflow (< 0 -> EPD1=1 fault to SW DBT) and
        // 4..5 GiB 32-bit wraparound alias (0xfffffff8 + 0x10 -> 0x00000008).
        const uint8_t code12[]={
            0x8b,0x43,0xe0, // mov eax,[ebx-0x20]
            0xcc
        };
        memcpy(hram+0x4000,code12,sizeof code12);
        X86System s12=base;
        s12.frame.gpr[3]=0x10u; // 0x10 - 0x20 wraps to 0xfffffff0 (#PF unmapped)
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s12,1,true);

        const uint8_t code13[]={
            0x8b,0x43,0x10, // mov eax,[ebx+0x10] (0xfffffff8 + 0x10 -> 0x00000008 via l1[4] alias)
            0x89,0x4b,0x14, // mov [ebx+0x14],ecx (0xfffffff8 + 0x14 -> 0x0000000c via l1[4] alias)
            0xcc
        };
        memcpy(hram+0x4000,code13,sizeof code13);
        pt[0]=0x19067; // map VA 0x00000000..0x00000fff -> PA 0x19000 RW
        *(uint32_t *)(hram+0x19008)=0xdeadbeefu;
        *(uint32_t *)(hram+0x1900c)=0;
        X86System s13=base;
        s13.frame.gpr[3]=0xfffffff8u;
        s13.frame.gpr[1]=0x55aa1234u;
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s13,2,false);
        assert(*(uint32_t *)(hram+0x1900c)==0x55aa1234u);
        pt[0]=0;
        x86_dbt_flush(hjit);

        // 10d: HVF FLDPI / FLDLN2 in-place BRK #2 + comisd + sete/setb + xmm_z64/z32
        const uint8_t code14[]={
            0xd9,0xeb,                         // fldpi (in-place BRK #2)
            0xd9,0xed,                         // fldln2 (in-place BRK #2)
            0xde,0xc9,                         // fmulp st(1),st(0)
            0xdd,0x5b,0x40,                    // fstp qword [ebx+0x40]
            0xf2,0x0f,0x10,0x43,0x40,          // movsd xmm0,[ebx+0x40] (sets xmm_z64)
            0xf2,0x0f,0x58,0xc0,               // addsd xmm0,xmm0 (uses fmov via xmm_z64)
            0x66,0x0f,0x57,0xc9,               // xorpd xmm1,xmm1 (sets xmm_z64|xmm_z32)
            0x66,0x0f,0x2f,0xc1,               // comisd xmm0,xmm1
            0x0f,0x94,0xc0,                    // sete al (FP_COMPARE+SET flag skip)
            0x66,0x0f,0x2f,0xc8,               // comisd xmm1,xmm0
            0x0f,0x92,0xc2,                    // setb dl (FP_COMPARE+SET flag skip)
            0xf3,0x0f,0x10,0x53,0x20,          // movss xmm2,[ebx+0x20] (sets xmm_z32)
            0xf3,0x0f,0x59,0xd2,               // mulss xmm2,xmm2 (uses fmov via xmm_z32)
            0xf2,0x0f,0x58,0xd9,               // addsd xmm3,xmm1 (xmm3 has random upper bits -> must preserve!)
            0xcc
        };
        memcpy(hram+0x4000,code14,sizeof code14);
        X86System s14=base;
        s14.frame.gpr[3]=0x6000;
        uint64_t x3[2]={0x3ff0000000000000ull, 0xdeadbeefcafebabeull};
        memcpy(s14.xmm[3],x3,16); // non-zero upper 64 bits MUST be preserved!
        float f_one=3.5f;
        memcpy(hram+0x6020,&f_one,4);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s14,14,false);
    }
    uint64_t hsteps=0, hentries=0, hfilled=0, hexits=0, hflushes=0;
    assert(x86_dbt_hvf_stats(hjit,&hsteps,&hentries,&hfilled,&hexits,&hflushes));
    printf("PASS HVF compat32 differential suite (steps=%llu entries=%llu filled=%llu abort_exits=%llu)\n",
           (unsigned long long)hsteps,(unsigned long long)hentries,
           (unsigned long long)hfilled,(unsigned long long)hexits);
    assert(hsteps>40 && hentries>0 && hfilled>0 && hexits>0);

    // Run scalar SIMD memory operands with nonzero high lanes, including
    // unaligned accesses, a page split and a fault that must preserve XMM0.
    X86SMP smp;
    const char *use_smp=getenv("PT_XNU_SMP_HVF");
    if (use_smp && atoi(use_smp)) {
        assert(x86_smp_init(&smp,2,ram_size));
        base.smp=&smp;
    }
    {
        const uint8_t code[]={
            0x39,0xc8,                  // cmp eax,ecx
            0xf2,0x0f,0x10,0x03,       // movsd xmm0,[ebx]
            0xf2,0x0f,0x11,0x07,       // movsd [edi],xmm0
            0xf3,0x0f,0x10,0x4b,8,     // movss xmm1,[ebx+8]
            0xf3,0x0f,0x11,0x4f,8,     // movss [edi+8],xmm1
            0x0f,0x92,0xc2,            // setb dl
            0xf2,0x0f,0x58,0x43,16,    // addsd xmm0,[ebx+16]
            0xf3,0x0f,0x59,0x4b,24,    // mulss xmm1,[ebx+24]
            0xf2,0x0f,0x2c,0x43,16,    // cvttsd2si eax,[ebx+16]
            0xcc};
        memcpy(hram+0x4000,code,sizeof code);
        pt[6]=0x6067; pt[7]=0x7067; pt[8]=0x8067; pt[9]=0x9067;
        memset(base.xmm,0xff,sizeof base.xmm);
        for (unsigned n=0;n<16;n++) {
            unsigned src=0x6ff0+n;
            base.frame.gpr[3]=src;
            base.frame.gpr[7]=0x8ff0+n;
            memcpy(hram+src,&(double){-0.0},8);
            memcpy(hram+src+8,&(float){1.5f},4);
            memcpy(hram+src+16,&(double){3.0},8);
            memcpy(hram+src+24,&(float){2.0f},4);
            x86_dbt_flush(hjit);
            hvf_compare(hjit,&hm,&rm,base,9,false);
        }
        base.frame.gpr[3]=0x9ffc;
        pt[10]=0;
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,base,9,true);
    }
    x86_dbt_destroy(hjit);
    if (base.smp) x86_smp_destroy(&smp);
    munmap(hram,ram_size);
    munmap(rram,ram_size);
}

static void hvf_user64_paths(void)
{
    size_t ram_size=256*4096;
    uint8_t *hram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    uint8_t *rram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    assert(hram!=MAP_FAILED && rram!=MAP_FAILED);
    X86Memory hm={.ram=hram,.size=ram_size,.cr3=0};
    X86Memory rm={.ram=rram,.size=ram_size,.cr3=0};
    // 4-level x86-64 page tables spanning realistic macOS 64-bit user addresses:
    //   code  = 0x0000000100004000 (PML4[0], PDPT[4], PD[0], PT[4..5] -> PA 0x10000..0x11000)
    //   data  = 0x00007fff80006000 (PML4[255], PDPT[510], PD[0], PT[6..7] -> PA 0x12000..0x13000)
    //   stack = 0x00007fff5fbff000 (PML4[255], PDPT[509], PD[477], PT[511] -> PA 0x14000)
    uint64_t *pml4=(uint64_t *)(hram+0x0000);
    uint64_t *pdpt_lo=(uint64_t *)(hram+0x1000);
    uint64_t *pd_code=(uint64_t *)(hram+0x2000);
    uint64_t *pt_code=(uint64_t *)(hram+0x3000);
    uint64_t *pdpt_hi=(uint64_t *)(hram+0x4000);
    uint64_t *pd_data=(uint64_t *)(hram+0x5000);
    uint64_t *pt_data=(uint64_t *)(hram+0x6000);
    uint64_t *pd_stk=(uint64_t *)(hram+0x7000);
    uint64_t *pt_stk=(uint64_t *)(hram+0x8000);
    pml4[0]=0x1007;   pdpt_lo[4]=0x2007;   pd_code[0]=0x3007;
    pt_code[4]=0x10067; pt_code[5]=0x11067;
    pml4[255]=0x4007; pdpt_hi[510]=0x5007; pd_data[0]=0x6007;
    pt_data[6]=0x12007; // clean A=0,D=0 -> demand paging + RO->RW upgrade
    pt_data[7]=0x13067; // gs_base TLS page
    pdpt_hi[509]=0x7007; pd_stk[253]=0x8007;
    pt_stk[511]=0x14067;

    X86DBT *hjit=x86_dbt_create();
    assert(hjit);
    x86_dbt_set_coherent(hjit,true);

    const uint64_t CODE_VA=UINT64_C(0x0000000100004000);
    const uint64_t DATA_VA=UINT64_C(0x00007fff80006000);
    const uint64_t TLS_VA =UINT64_C(0x00007fff80007000);
    const uint64_t STK_VA =UINT64_C(0x00007fff5fbff800);

    X86System base=cpu();
    base.code64=true;
    base.segment[1]=0x2b; // ring 3 64-bit CS
    base.segment[2]=0x23;
    base.mxcsr=0x1f80;
    base.fpu_initialized=true;
    base.fcw=0x037f;
    base.gs_base=TLS_VA;
    base.frame.rip=CODE_VA;
    base.frame.gpr[4]=STK_VA;  // RSP
    base.frame.gpr[5]=STK_VA;  // RBP
    base.frame.gpr[3]=DATA_VA; // RBX
    base.frame.gpr[7]=DATA_VA+0x80; // RDI

    hvf_mmx(hjit,&hm,&rm,base,hram+0x10000,hram+0x12000);
    hvf_averages(hjit,&hm,&rm,base,hram+0x10000,hram+0x12000);
    x86_dbt_flush(hjit); // the tests below replace the code from outside

    // Test 1: High 47-bit user VAs, R8..R15, XMM8..XMM15, 64-bit CALL/RET/LEAVE/PUSH/POP/MOVSXD,
    // RIP-relative load/store, gs: 64-bit load, 64-bit mem ALU/CMP/RMW/IMUL/CMOV, comisd+sete/cmovb, RO->RW upgrade
    {
        uint64_t init_q[8]={0x1122334455667788ull, 0x00000000fffffff0ull, CODE_VA+0x60, 0x100, 7, 13, 0, 0};
        memcpy(hram+0x12000,init_q,sizeof init_q);
        double dvals[4]={3.5, -2.25, 10.0, 4.0};
        memcpy(hram+0x12080,dvals,sizeof dvals);
        uint64_t tls_val=0xcafebabedeadbeefull;
        memcpy(hram+0x13010,&tls_val,8);
        uint64_t rip_val=0x0102030405060708ull;
        memcpy(hram+0x10100,&rip_val,8);
        uint8_t code[0x90];
        memset(code,0x90,sizeof code);
        const uint8_t part1[]={
            0x4c,0x8b,0x03,                    // mov r8,[rbx] (clean page -> RO)
            0x4c,0x63,0x4b,0x08,               // movsxd r9,dword [rbx+8] (sign-extends 0xfffffff0 -> -16)
            0x49,0x01,0xc8,                    // add r8,rcx
            0x4c,0x89,0x43,0x30,               // mov [rbx+0x30],r8 (RO->RW upgrade!)
            0x41,0x50,                         // push r8
            0x41,0x5a,                         // pop r10
            0xff,0x73,0x18,                    // push qword [rbx+0x18] (PUSH_MEMORY 64-bit)
            0x58,                              // pop rax
            0x48,0x03,0x43,0x20,               // add rax,[rbx+0x20]
            0x48,0x01,0x43,0x28,               // add [rbx+0x28],rax (64-bit RMW)
            0x48,0x0f,0xaf,0x43,0x20,          // imul rax,[rbx+0x20]
            0x65,0x48,0x8b,0x14,0x25,0x10,0x00,0x00,0x00, // mov rdx,gs:[0x10] (64-bit gs_base)
            0x48,0x8b,0x35,0xc7,0x00,0x00,0x00,// mov rsi,[rip+0xc7] (-> CODE_VA+0x100)
            0xf2,0x44,0x0f,0x10,0x07,          // movsd xmm8,[rdi] (3.5)
            0xf2,0x44,0x0f,0x10,0x4f,0x08,     // movsd xmm9,[rdi+8] (-2.25)
            0xf2,0x45,0x0f,0x58,0xc1,          // addsd xmm8,xmm9 (1.25)
            0xf2,0x44,0x0f,0x11,0x47,0x20,     // movsd [rdi+0x20],xmm8
            0x66,0x45,0x0f,0x2f,0xc1,          // comisd xmm8,xmm9
            0x0f,0x94,0xc1,                    // sete cl
            0x48,0x0f,0x47,0x43,0x18,          // cmova rax,[rbx+0x18]
            0xff,0x53,0x10,                    // call qword [rbx+0x10] (-> CODE_VA+0x60)
            0xcc
        };
        // Fix exact RIP-relative displacement for `mov rsi,[rip+disp]` at offset 44 (len 7 -> next=51, target=0x100)
        memcpy(code,part1,sizeof part1);
        int32_t rip_disp=0x100-51;
        memcpy(code+44+3,&rip_disp,4);
        const uint8_t callee[]={
            0x55,                              // push rbp
            0x48,0x89,0xe5,                    // mov rbp,rsp
            0x48,0x83,0xc0,0x05,               // add rax,5
            0xc9,                              // leave
            0xc3                               // ret
        };
        memcpy(code+0x60,callee,sizeof callee);
        memcpy(hram+0x10000,code,sizeof code);
        X86System s1=base;
        s1.frame.gpr[1]=42;
        uint64_t x12[2]={0x3ff8000000000000ull, 0x1122334455667788ull};
        memcpy(s1.xmm[12],x12,16); // verify XMM12 preserved across HVF entry/exit!
        hvf_compare(hjit,&hm,&rm,s1,26,false);
    }

    // Test 2: Security guard — attempting to read HVF_ENG_VA (bit 63 == 1) must trap cleanly (#GP),
    // never touching TTBR1_EL1 engine memory!
    {
        const uint8_t code[]={
            0x48,0x83,0xc0,0x01,               // add rax,1
            0x48,0x8b,0x07,                    // mov rax,[rdi] (rdi = 0xfffffff200000000 -> #GP!)
            0xcc
        };
        memcpy(hram+0x10000,code,sizeof code);
        X86System s2=base;
        s2.frame.gpr[0]=10;
        s2.frame.gpr[7]=UINT64_C(0xfffffff200000000);
        x86_dbt_flush(hjit);
        X86System got=s2, want=s2;
        memcpy(rram,hram,ram_size);
        unsigned n=x86_dbt_dispatch(hjit,&hm,&got,2,NULL);
        assert(n==1 && got.frame.rip==CODE_VA+4 && got.frame.gpr[0]==11);
        assert(x86_dbt_dispatch(hjit,&hm,&got,1,NULL)==0);
        X86Step gst=x86_system_step(&hm,&got);
        assert(x86_system_step(&rm,&want).status==STEP_OK);
        X86Step wst=x86_system_step(&rm,&want);
        assert(gst.status!=STEP_OK && gst.status==wst.status && gst.error==wst.error);
        assert(got.frame.rip==want.frame.rip && got.frame.rflags==want.frame.rflags);
        assert(!memcmp(got.frame.gpr,want.frame.gpr,sizeof got.frame.gpr));
        cases++;
    }

    // Test 3: Non-canonical 64-bit RET target must trap before mutating RSP, and CLI must trap #GP
    {
        uint64_t bad_ret=UINT64_C(0x0000800000000000);
        memcpy(hram+0x14800,&bad_ret,8);
        const uint8_t code[]={
            0x48,0x83,0xc0,0x03,               // add rax,3
            0xc3                               // ret -> non-canonical #GP before RSP+=8!
        };
        memcpy(hram+0x10000,code,sizeof code);
        X86System s3=base;
        s3.frame.gpr[0]=5;
        x86_dbt_flush(hjit);
        X86System got=s3, want=s3;
        memcpy(rram,hram,ram_size);
        unsigned n=x86_dbt_dispatch(hjit,&hm,&got,2,NULL);
        assert(n==1 && got.frame.rip==CODE_VA+4 && got.frame.gpr[0]==8 && got.frame.gpr[4]==STK_VA);
        assert(x86_dbt_dispatch(hjit,&hm,&got,1,NULL)==0);
        X86Step gst=x86_system_step(&hm,&got);
        assert(x86_system_step(&rm,&want).status==STEP_OK);
        X86Step wst=x86_system_step(&rm,&want);
        assert(gst.status!=STEP_OK && gst.status==wst.status && got.frame.gpr[4]==want.frame.gpr[4]);
        cases++;

        const uint8_t code_cli[]={ 0x48,0x83,0xc0,0x01, 0xfa, 0xcc }; // add rax,1; cli
        memcpy(hram+0x10000,code_cli,sizeof code_cli);
        x86_dbt_flush(hjit);
        got=s3; want=s3;
        memcpy(rram,hram,ram_size);
        n=x86_dbt_dispatch(hjit,&hm,&got,2,NULL);
        assert(n==1 && got.frame.rip==CODE_VA+4 && got.frame.gpr[0]==6);
        assert(x86_dbt_dispatch(hjit,&hm,&got,1,NULL)==0);
        gst=x86_system_step(&hm,&got);
        assert(x86_system_step(&rm,&want).status==STEP_OK);
        wst=x86_system_step(&rm,&want);
        assert(gst.status!=STEP_OK && gst.status==wst.status);
        cases++;
    }

    // Test 4: Mid-block Data Abort on unmapped high VA must preserve R8..R15, XMM8..XMM15, and lazy flags
    {
        const uint8_t code[]={
            0x49,0x83,0xc0,0x07,               // add r8,7 (lazy flags!)
            0xf2,0x45,0x0f,0x58,0xe5,          // addsd xmm12,xmm13
            0x48,0x8b,0x06,                    // mov rax,[rsi] (unmapped high VA -> Data Abort!)
            0xcc
        };
        memcpy(hram+0x10000,code,sizeof code);
        X86System s4=base;
        s4.frame.gpr[8]=100;
        s4.frame.gpr[6]=DATA_VA+0x3000; // unmapped!
        double d1=1.5, d2=2.25;
        memcpy(s4.xmm[12],&d1,8);
        memcpy(s4.xmm[13],&d2,8);
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s4,3,true);
    }

    // Test 5: 64-bit HVF inline DIV/IDIV (64/64 fast path + 128-bit fallback) and 64-bit REP STOSQ/MOVSQ/CMPSQ
    {
        const uint8_t code[]={
            0x49,0xf7,0xf0,                    // div r8 (unsigned 64/64: RDX=0)
            0x48,0x99,                         // cqo
            0x49,0xf7,0xf9,                    // idiv r9 (signed 64/64 negative dividend)
            0x48,0xf7,0x73,0x20,               // div qword [rbx+0x20] (128-bit RDX!=0 -> fallback!)
            0xf3,0x48,0xab,                    // rep stosq (fill 4 qwords at [rdi])
            0xf3,0x48,0xa5,                    // rep movsq (copy 4 qwords [rsi]->[rdi])
            0xf3,0x48,0xa7,                    // repe cmpsq (compare 4 qwords, match then diff)
            0xcc
        };
        memcpy(hram+0x10000,code,sizeof code);
        uint64_t div_m=1000000007ull;
        memcpy(hram+0x12020,&div_m,8);
        uint64_t src_q[4]={0x1111, 0x2222, 0x3333, 0x4444};
        memcpy(hram+0x12100,src_q,sizeof src_q);
        X86System s5=base;
        s5.frame.gpr[0]=UINT64_C(0x123456789abcdef0); // RAX
        s5.frame.gpr[2]=0;                            // RDX=0
        s5.frame.gpr[8]=97;                           // R8
        s5.frame.gpr[9]=(uint64_t)(int64_t)-13;       // R9
        s5.frame.gpr[1]=4;                            // RCX=4
        s5.frame.gpr[6]=DATA_VA+0x100;                // RSI
        s5.frame.gpr[7]=DATA_VA+0x180;                // RDI
        x86_dbt_flush(hjit);
        // Step through DIV, CQO, IDIV, then set RDX=1 to test 128-bit fallback, then REP STOSQ/MOVSQ/CMPSQ
        hvf_compare(hjit,&hm,&rm,s5,3,false);
        X86System s5b=base;
        s5b.frame.rip=CODE_VA+8; // div qword [rbx+0x20]
        s5b.frame.gpr[0]=0x1000; s5b.frame.gpr[2]=5; // RDX=5 (128-bit!)
        hvf_compare(hjit,&hm,&rm,s5b,1,false);
        X86System s5c=base;
        s5c.frame.rip=CODE_VA+12; // rep stosq
        s5c.frame.gpr[0]=0x55aa55aa55aa55aaull;
        s5c.frame.gpr[1]=4;
        s5c.frame.gpr[7]=DATA_VA+0x200;
        hvf_compare(hjit,&hm,&rm,s5c,4,false);
        X86System s5d=base;
        s5d.frame.rip=CODE_VA+15; // rep movsq
        s5d.frame.gpr[1]=4;
        s5d.frame.gpr[6]=DATA_VA+0x100;
        s5d.frame.gpr[7]=DATA_VA+0x280;
        hvf_compare(hjit,&hm,&rm,s5d,4,false);
        X86System s5e=base;
        s5e.frame.rip=CODE_VA+18; // repe cmpsq
        s5e.frame.gpr[1]=4;
        s5e.frame.gpr[6]=DATA_VA+0x100;
        s5e.frame.gpr[7]=DATA_VA+0x280;
        hvf_compare(hjit,&hm,&rm,s5e,4,false);
    }
    // Test 6: inline 80-bit FLD/FSTP/FLD st(i)/FSTP st(i)/FCHS/FABS, FLDL2T..FLDLN2, FRNDINT, FSCALE, FYL2X on 80-bit
    {
        // Four 80-bit test values:
        // [0x300]: 1.0 + 2^-63 (mant=0x8000000000000001, exp=0x3fff -> rounds down to 1.0)
        // [0x310]: tie-to-even (mant=0x8000000000000400, exp=0x3fff -> rounds to even 1.0)
        // [0x320]: tie-to-odd  (mant=0x8000000000000c00, exp=0x3fff -> rounds up to 1.0 + 2^-51)
        // [0x330]: mantissa carry-out (mant=0xffffffffffffffff, exp=0x3fff -> rounds to 2.0)
        uint8_t t0[10]={0x01,0,0,0,0,0,0,0x80,0xff,0x3f};
        uint8_t t1[10]={0x00,0x04,0,0,0,0,0,0x80,0xff,0x3f};
        uint8_t t2[10]={0x00,0x0c,0,0,0,0,0,0x80,0xff,0x3f};
        uint8_t t3[10]={0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x3f};
        double d_two=2.0, d_frac=2.5;
        memcpy(hram+0x12300,t0,10);
        memcpy(hram+0x12310,t1,10);
        memcpy(hram+0x12320,t2,10);
        memcpy(hram+0x12330,t3,10);
        memcpy(hram+0x12340,&d_two,8);
        memcpy(hram+0x12348,&d_frac,8);
        uint8_t code[]={
            0xdb,0xab,0x00,0x03,0x00,0x00, // fld tbyte [rbx+0x300]
            0xd9,0xc0,                     // fld st(0) (80-bit dup!)
            0xd9,0xe0,                     // fchs (80-bit)
            0xd9,0xe1,                     // fabs (80-bit)
            0xdb,0xbb,0x60,0x03,0x00,0x00, // fstp tbyte [rbx+0x360] (exact 80-bit!)
            0xdd,0x9b,0x70,0x03,0x00,0x00, // fstp qword [rbx+0x370] (80-bit -> fp64)
            0xdb,0xab,0x10,0x03,0x00,0x00, // fld tbyte [rbx+0x310] (tie-to-even)
            0xdd,0x9b,0x78,0x03,0x00,0x00, // fstp qword [rbx+0x378]
            0xdb,0xab,0x20,0x03,0x00,0x00, // fld tbyte [rbx+0x320] (tie-to-odd)
            0xdd,0x9b,0x80,0x03,0x00,0x00, // fstp qword [rbx+0x380]
            0xdb,0xab,0x30,0x03,0x00,0x00, // fld tbyte [rbx+0x330] (carry-out -> 2.0)
            0xdd,0x9b,0x88,0x03,0x00,0x00, // fstp qword [rbx+0x388]
            0xd9,0xeb,                     // fldpi (inline 80-bit)
            0xd9,0xc0,                     // fld st(0)
            0xdd,0xd9,                     // fstp st(1) (80-bit!)
            0xdd,0x9b,0x90,0x03,0x00,0x00, // fstp qword [rbx+0x390]
            0xd9,0xed,                     // fldln2 (80-bit)
            0xdd,0x83,0x40,0x03,0x00,0x00, // fld qword [rbx+0x340] (2.0)
            0xd9,0xf1,                     // fyl2x (ln2 * log2(2.0) = ln2)
            0xdd,0x9b,0x98,0x03,0x00,0x00, // fstp qword [rbx+0x398]
            0xdd,0x83,0x48,0x03,0x00,0x00, // fld qword [rbx+0x348] (2.5)
            0xd9,0xfc,                     // frndint (2.0)
            0xd9,0xe8,                     // fld1
            0xd9,0xfd,                     // fscale (1.0 * 2^2 = 4.0)
            0xdd,0x9b,0xa0,0x03,0x00,0x00, // fstp qword [rbx+0x3a0]
            0xdd,0xd8,                     // fstp st(0)
            0xcc                           // sentinel so block ends at 26 insns
        };
        memcpy(hram+0x10000,code,sizeof code);
        X86System s6=base;
        s6.fpu_initialized=true;
        s6.fcw=0x037f;
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s6,26,false);
        assert(!memcmp(hram+0x12300,hram+0x12360,10)); // bit-exact 80-bit preserved!
    }
    // Test 6b: TRAMP_X87_LD80 inline 80-bit -> FP64 arithmetic & FISTTP/FISTP + overflow fallback
    {
        // [0x3b0]: 3.5   (mant=0xe000000000000000, exp=0x4000)
        // [0x3c0]: -1.25 (mant=0xa000000000000000, exp=0xbfff)
        // [0x3d0]: 2^1100 (exp=0x444b, overflows double -> TRAMP_X87_LD80 returns 0 -> fallback!)
        uint8_t v3_5[10] ={0,0,0,0,0,0,0,0xe0,0x00,0x40};
        uint8_t vm125[10]={0,0,0,0,0,0,0,0xa0,0xff,0xbf};
        uint8_t vhuge[10]={0,0,0,0,0,0,0,0x80,0x4b,0x44};
        memcpy(hram+0x123b0,v3_5,10);
        memcpy(hram+0x123c0,vm125,10);
        memcpy(hram+0x123d0,vhuge,10);
        uint8_t code[]={
            0xdb,0xab,0xb0,0x03,0x00,0x00, // fld tbyte [rbx+0x3b0] (3.5, 80-bit!)
            0xdb,0xab,0xc0,0x03,0x00,0x00, // fld tbyte [rbx+0x3c0] (-1.25, 80-bit!)
            0xde,0xc1,                     // faddp st(1),st(0) (2.25 via TRAMP_X87_LD80!)
            0xdb,0xab,0xb0,0x03,0x00,0x00, // fld tbyte [rbx+0x3b0] (3.5, 80-bit!)
            0xd8,0xc9,                     // fmul st(0),st(1)  (7.875)
            0xde,0xe1,                     // fsubrp st(1),st(0) (5.625)
            0xdb,0x8b,0xe0,0x03,0x00,0x00, // fisttp dword [rbx+0x3e0] (5)
            0xdb,0xab,0xb0,0x03,0x00,0x00, // fld tbyte [rbx+0x3b0] (3.5, 80-bit!)
            0xdb,0x9b,0xe4,0x03,0x00,0x00, // fistp dword [rbx+0x3e4] (4, tie-to-even)
            0xdb,0xab,0xd0,0x03,0x00,0x00, // fld tbyte [rbx+0x3d0] (2^1100 -> overflow fallback!)
            0xd9,0xe8,                     // fld1
            0xde,0xc1,                     // faddp st(1),st(0) (fallback preserves 80-bit 2^1100!)
            0xdb,0xbb,0xf0,0x03,0x00,0x00, // fstp tbyte [rbx+0x3f0]
            0xcc
        };
        memcpy(hram+0x10000,code,sizeof code);
        X86System s6b=base;
        s6b.fpu_initialized=true;
        s6b.fcw=0x037f;
        x86_dbt_flush(hjit);
        hvf_compare(hjit,&hm,&rm,s6b,13,false);
        assert(*(int32_t *)(hram+0x123e0)==5);
        assert(*(int32_t *)(hram+0x123e4)==4);
        assert(!memcmp(hram+0x123d0,hram+0x123f0,10));
    }
    // Test 7: 64-bit HVF 32-bit variable shifts with zero count must preserve upper 32 bits
    // and memory INC/DEC with live CF must not leave stale e->nzcv=3.
    {
        const uint8_t code[]={
            0xd3,0xe0,                         // shl eax,cl  (flags dead -> !preserve; a zero count still clears RAX[63:32])
            0xd3,0xea,                         // shr edx,cl
            0xd3,0xfe,                         // sar esi,cl
            0xd3,0xc7,                         // rol edi,cl
            0xd3,0xcf,                         // ror edi,cl
            0x48,0x83,0xc3,0x00,               // add rbx,0   (kills flags of preceding shifts)
            0xff,0x03,                         // inc dword [rbx] (inc_keep_cf, followed by dec/je)
            0xff,0x4b,0x04,                    // dec dword [rbx+4]
            0x74,0x01,                         // je +1 (jumps past 0xcc to 0x90; b->count=9)
            0xcc,
            0x90,
            0xcc
        };
        memcpy(hram+0x10000,code,sizeof code);
        uint32_t m0=0xffffffffu, m1=1u;
        memcpy(hram+0x12000,&m0,4);
        memcpy(hram+0x12004,&m1,4);
        uint64_t before_steps=0, after_steps=0;
        assert(x86_dbt_hvf_stats(hjit,&before_steps,NULL,NULL,NULL,NULL));
        uint32_t counts[3]={0u, 32u, 3u};
        for (unsigned ci=0;ci<3;ci++) {
            X86System s7=base;
            s7.frame.gpr[0]=UINT64_C(0xdeadbeef12345678);
            s7.frame.gpr[1]=counts[ci];
            s7.frame.gpr[2]=UINT64_C(0xcafebabe87654321);
            s7.frame.gpr[6]=UINT64_C(0xfeedface80000001);
            s7.frame.gpr[7]=UINT64_C(0x0123456789abcdef);
            s7.frame.rflags|=1u; // CF=1
            x86_dbt_flush(hjit);
            hvf_compare(hjit,&hm,&rm,s7,9,false);
        }
        assert(x86_dbt_hvf_stats(hjit,&after_steps,NULL,NULL,NULL,NULL));
        assert(after_steps>=before_steps+27);
    }

    uint64_t hsteps=0, hentries=0, hfilled=0, hexits=0, hflushes=0;
    assert(x86_dbt_hvf_stats(hjit,&hsteps,&hentries,&hfilled,&hexits,&hflushes));
    printf("PASS HVF user64 differential suite (steps=%llu entries=%llu filled=%llu abort_exits=%llu)\n",
           (unsigned long long)hsteps,(unsigned long long)hentries,
           (unsigned long long)hfilled,(unsigned long long)hexits);
    assert(hsteps>=80 && hentries>0 && hfilled>0 && hexits>0);

    x86_dbt_destroy(hjit);
    munmap(hram,ram_size);
    munmap(rram,ram_size);
}

// Programs that patch their code and move it between addresses, through
// other mappings of the same pages and tables, in several address spaces.
static void hvf_changing_code(unsigned spaces)
{
    enum { SPACES=5, FRAMES=8, PAGES=4, TURNS=20, TABLES=0x10000, CODE=0x80000,
           LAST=0x90000, MAIN=0x91000, DATA=0x92000, SPARE=0x93000, VALUES=0x98000, ENTRY=64 };
    const uint64_t VA=0x400000, WINDOW=VA+0x10000, TABLE_WINDOW=VA+0x20000;
    const uint64_t VALUE_VA=0x600000, VALUE_WINDOW=VA+0x28000; // data has a table of its own
    size_t ram_size=256*4096;
    uint8_t *hram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    uint8_t *rram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    assert(hram!=MAP_FAILED && rram!=MAP_FAILED);
    X86Memory hm={.ram=hram,.size=ram_size};
    X86Memory rm={.ram=rram,.size=ram_size};
    for (unsigned i=0;i<SPACES;i++) {
        uint64_t *t=(uint64_t *)(hram+TABLES+i*0x5000), at=TABLES+i*0x5000;
        t[0]=(at+0x1000) | 0x27;
        t[512]=(at+0x2000) | 0x27;
        t[1024+2]=(at+0x3000) | 0x27;
        for (unsigned j=0;j<PAGES;j++) t[1536+j]=(CODE+((i+j)%FRAMES)*0x1000) | 0x25;
        t[1536+4]=LAST | 0x25;
        t[1536+5]=MAIN | 0x25;
        t[1536+6]=DATA | 0x67;
        t[1536+7]=SPARE | 0x67;
        t[1024+3]=(at+0x4000) | 0x27;
        for (unsigned j=0;j<3;j++) t[2048+j]=(VALUES+((i+j)%4)*0x1000) | 0x67;
        for (unsigned j=0;j<FRAMES;j++) t[1536+16+j]=(CODE+j*0x1000) | 0x67;
        for (unsigned j=0;j<SPACES;j++) t[1536+32+j]=(TABLES+j*0x5000+0x3000) | 0x67;
        for (unsigned j=0;j<SPACES;j++) t[1536+40+j]=(TABLES+j*0x5000+0x4000) | 0x67;
    }
    // Each page is a chain of blocks: direct jumps, a conditional one, one
    // through a register, and an instruction that ends in the next page.
    for (unsigned k=0;k<FRAMES;k++) {
        uint8_t *f=hram+CODE+k*0x1000;
        const uint8_t a[]={0x48,0x05,1,0,0,0, 0xe9,0x31,0,0,0};
        const uint8_t b[]={0x48,0x35,2,0,0,0, 0x0f,0x85,0x34,0,0,0, 0xeb,0x32};
        const uint8_t c[]={0x48,0xc1,0xc0,5, 0x48,0x8d,0x1d,0x35,0,0,0, 0xff,0xe3};
        const uint8_t d[]={0x48,0x05,3,0,0,0, 0xe9,0x33,0x0f,0,0};
        memcpy(f+4,a,sizeof a); memcpy(f+0x40,b,sizeof b);
        memcpy(f+0x80,c,sizeof c); memcpy(f+0xc0,d,sizeof d);
        f[0]=f[6]=f[0x42]=f[0xc2]=(uint8_t)(k+4);
        f[0xffe]=0x48; f[0xfff]=0x05;
    }
    const uint8_t last[]={9,0,0,0, 0xe9,0x07,0x10,0,0}; // jmp main+0x10
    memcpy(hram+LAST,last,sizeof last);
    const uint8_t enter[]={0xe9,0xff,0xaf,0xff,0xff}; // jmp page 0, +4
    const uint8_t change[]={
        0x4c,0x8b,0x06, 0x4c,0x8b,0x4e,0x08, 0x45,0x89,0x08,                  // mov [r8],r9d
        0x4c,0x8b,0x46,0x10, 0x4c,0x8b,0x56,0x18, 0x4c,0x8b,0x4e,0x20,
        0x4d,0x89,0x10, 0x4d,0x89,0x08,                                       // mov [r8],r10; mov [r8],r9
        0x49,0x03,0x04,0x24, 0x49,0x03,0x84,0x24,0,0x10,0,0,                  // add rax,[r12]; add rax,[r12+4096]
        0x49,0x89,0x45,0, 0x50, 0x41,0x8f,0x45,8,                             // mov [r13],rax; push rax; pop [r13+8]
        0x50, 0x8f,0x44,0x24,0xf0,                                            // push rax; pop [rsp-16]
        0x51, 0x56, 0x48,0x8b,0x7e,0x28, 0x48,0x8b,0x4e,0x38, 0x48,0x8b,0x76,0x30,
        0xf3,0xa4, 0x5e, 0x59,                                                // rep movsb, as the entry says
        0x48,0x83,0xc6,0x40, 0xff,0xc9, 0x0f,0x85,0,0,0,0, 0xeb,0xfe };
    memcpy(hram+MAIN,enter,sizeof enter);
    memcpy(hram+MAIN+0x10,change,sizeof change);
    int32_t back=-(int32_t)(0x10+sizeof change-2);
    memcpy(hram+MAIN+0x10+sizeof change-6,&back,4);

    X86DBT *hjit=x86_dbt_create();
    assert(hjit);
    x86_dbt_set_coherent(hjit,true);
    X86System base=cpu();
    base.code64=true;
    base.segment[1]=0x2b;
    base.segment[2]=0x23;
    base.mxcsr=0x1f80;
    base.fpu_initialized=true;
    base.fcw=0x037f;
    unsigned random=11;
#define NEXT(n) ((random=random*1103515245u+12345u,(random>>16)%(n)))
    static const uint16_t places[]={0,6,0x42,0xc2};
    for (unsigned n=0;n<500;n++) {
        unsigned bytes=0;
        for (unsigned j=0;j<TURNS;j++) {
            uint64_t e[8]={VA+0x7000,j,VA+0x7100,0,j,VA+0x7200,VA+0x7300,0};
            unsigned kind=NEXT(8);
            if (kind<3) { // few values, so that old code often comes back
                e[0]=WINDOW+NEXT(FRAMES)*0x1000;
                e[0]+=places[NEXT(4)];
                e[1]=1+NEXT(3);
            }
            if (kind>=2 && kind<5) {
                e[2]=TABLE_WINDOW+NEXT(spaces)*0x1000;
                e[2]+=8*NEXT(PAGES);
                e[4]=(CODE+NEXT(FRAMES)*0x1000) | 0x25;
                e[3]=NEXT(2) ? 0 : e[4];
            }
            if (kind>=5) { // data pages, the third one writable
                unsigned page=NEXT(3);
                e[2]=VALUE_WINDOW+NEXT(spaces)*0x1000;
                e[2]+=8*page;
                e[4]=VALUES+NEXT(4)*0x1000;
                e[4]|=page<2 && NEXT(2) ? 0x25 : 0x67;
                e[3]=NEXT(2) ? 0 : e[4];
            }
            unsigned bulk=NEXT(6);
            if (bulk==0) { // part of one page of code onto another
                unsigned at=8*NEXT(28);
                e[5]=WINDOW+NEXT(FRAMES)*0x1000;
                e[5]+=at;
                e[6]=WINDOW+NEXT(FRAMES)*0x1000;
                e[6]+=at;
                e[7]=1+NEXT(64);
            } else if (bulk==1) { // entries of one space's table onto another's
                uint64_t window=NEXT(2) ? VALUE_WINDOW : TABLE_WINDOW;
                e[5]=window+NEXT(spaces)*0x1000;
                e[6]=window+NEXT(spaces)*0x1000;
                e[7]=window==VALUE_WINDOW ? 24 : 32;
            }
            bytes+=(unsigned)e[7];
            memcpy(hram+DATA+j*ENTRY,e,sizeof e);
        }
        if (!NEXT(3)) { // a disk writes: one function, a mapping of data, or a whole page
            unsigned kind=NEXT(3), k=NEXT(FRAMES);
            uint64_t pa=CODE+k*0x1000;
            if (kind==0) {
                pa+=places[NEXT(4)];
                hram[pa]=(uint8_t)(1+NEXT(3));
                x86_dbt_ram_written(hjit,pa,1);
            } else if (kind==1) {
                pa=TABLES+NEXT(spaces)*0x5000+0x4000;
                pa+=8*NEXT(2);
                uint64_t entry=(VALUES+NEXT(4)*0x1000) | 0x67;
                memcpy(hram+pa,&entry,8);
                x86_dbt_ram_written(hjit,pa,8);
            } else {
                memcpy(hram+pa,hram+CODE+NEXT(FRAMES)*0x1000,4096);
                x86_dbt_ram_written(hjit,pa,4096);
            }
        }
        hm.cr3=TABLES+NEXT(spaces)*0x5000;
        base.frame.rip=VA+0x5000;
        base.frame.gpr[0]=n;
        base.frame.gpr[1]=TURNS;
        base.frame.gpr[4]=VA+0x6ff0;
        base.frame.gpr[6]=VA+0x6000;
        base.frame.gpr[12]=VALUE_VA;
        base.frame.gpr[13]=VALUE_VA+0x2000;
        hvf_compare(hjit,&hm,&rm,base,1440+bytes+NEXT(40),false);
    }
#undef NEXT
    uint64_t v[16];
    x86_dbt_page_stats(hjit,v);
    printf("PASS HVF code changed in place, %u address spaces (%llu changes, %llu cleared all; %llu blocks closed, %llu opened, %llu recompiled, %llu untracked pages)\n",
           spaces,(unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],
           (unsigned long long)v[3],(unsigned long long)v[6],(unsigned long long)v[5]);
    assert(x86_dbt_longest_chain(hjit)<=6);
    if (spaces==1) assert(v[0]>1000 && v[1]<v[0]/10 && v[2]>1000 && v[3]>100 && v[6]>100 && v[7]>1000 && v[8]>500 && v[9]>100);
    x86_dbt_destroy(hjit);
    munmap(hram,ram_size);
    munmap(rram,ram_size);
}

// Forty processes (more than the engine keeps) with one page of code in
// common and, where its direct jumps lead, a different page in each of three
// kinds at the same address: blocks are used again across address spaces, their
// jumps must not be.
// A program makes a function again and again at one address, as a compiler for
// scripts does, and calls it from code that never changes. However often that
// was, the call must not go through what the function used to be.
static void hvf_remade_code(void)
{
    enum { TURNS=3000, TABLES=0x10000, CODE=0x20000, MAIN=0x21000, STACK=0x22000 };
    const uint64_t VA=0x400000;
    size_t ram_size=64*4096;
    uint8_t *hram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    uint8_t *rram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    assert(hram!=MAP_FAILED && rram!=MAP_FAILED);
    X86Memory hm={.ram=hram,.size=ram_size,.cr3=TABLES};
    X86Memory rm={.ram=rram,.size=ram_size};
    uint64_t *t=(uint64_t *)(hram+TABLES);
    t[0]=(TABLES+0x1000) | 0x27;
    t[512]=(TABLES+0x2000) | 0x27;
    t[1024+2]=(TABLES+0x3000) | 0x27;
    t[1536+0]=CODE | 0x25;
    t[1536+1]=MAIN | 0x25;
    t[1536+2]=STACK | 0x67;
    t[1536+3]=CODE | 0x67;
    const uint8_t function[]={0x05,0,0,0,0, 0xc3};      // add eax,imm; ret
    const uint8_t program[]={0x89,0x4b,0x01,            // mov [rbx+1],ecx
        0xe8,0xf8,0xef,0xff,0xff, 0x41,0xff,0xd1,       // call the function; call r9
        0xff,0xc9, 0x75,0xf1, 0xeb,0xfe};               // dec ecx; jnz start; jmp here
    memcpy(hram+CODE,function,sizeof function);
    memcpy(hram+MAIN,program,sizeof program);
    X86DBT *hjit=x86_dbt_create();
    assert(hjit);
    x86_dbt_set_coherent(hjit,true);
    X86System base=cpu();
    base.code64=true;
    base.segment[1]=0x2b;
    base.segment[2]=0x23;
    base.mxcsr=0x1f80;
    base.fpu_initialized=true;
    base.fcw=0x037f;
    base.frame.rip=VA+0x1000;
    base.frame.gpr[1]=TURNS;
    base.frame.gpr[3]=VA+0x3000;
    base.frame.gpr[4]=VA+0x2800;
    base.frame.gpr[9]=VA;
    hvf_compare(hjit,&hm,&rm,base,TURNS*9+4,false);
    uint64_t v[16];
    x86_dbt_page_stats(hjit,v);
    unsigned chain=x86_dbt_longest_chain(hjit);
    printf("PASS HVF function made %u times at one address (%llu translations, at most %u jumps to the last)\n",TURNS,
           (unsigned long long)v[6],chain);
    assert(v[6]>TURNS/2 && chain<=4);
    x86_dbt_destroy(hjit);
    munmap(hram,ram_size);
    munmap(rram,ram_size);
}

static void hvf_shared_code(void)
{
    enum { SPACES=40, KINDS=3, TABLES=0x40000, SHARED=0x80000, OWN=0x81000, STACK=0x90000 };
    const uint64_t VA=0x400000;
    size_t ram_size=256*4096;
    uint8_t *hram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    uint8_t *rram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    assert(hram!=MAP_FAILED && rram!=MAP_FAILED);
    X86Memory hm={.ram=hram,.size=ram_size};
    X86Memory rm={.ram=rram,.size=ram_size};
    for (unsigned k=0;k<KINDS;k++) {
        uint64_t *t=(uint64_t *)(hram+TABLES+k*0x3000); // PDPT, PD, PT
        t[0]=(TABLES+k*0x3000+0x1000) | 0x27;
        t[512+2]=(TABLES+k*0x3000+0x2000) | 0x27;
        t[1024+0]=SHARED | 0x25;
        t[1024+1]=(OWN+k*0x1000) | 0x25;
        t[1024+2]=STACK | 0x67;
        // own: add rax,<16,256,4096>; dec ecx; jnz shared; shared+0x40 when done
        uint8_t own[]={0x48,0x05,0,0,0,0, 0xff,0xc9, 0x0f,0x85,0,0,0,0, 0xe9,0,0,0,0};
        uint32_t add=16u<<(4*k), back=(uint32_t)-(0x1000+14), done=(uint32_t)(0x40-(0x1000+19));
        memcpy(own+2,&add,4); memcpy(own+10,&back,4); memcpy(own+15,&done,4);
        memcpy(hram+OWN+k*0x1000,own,sizeof own);
    }
    // shared: inc rax; jmp own.  shared+0x40: add rdx,rax; mov ecx,3; jmp shared
    const uint8_t first[]={0x48,0xff,0xc0, 0xe9,0xf8,0x0f,0,0};
    const uint8_t second[]={0x48,0x01,0xc2, 0xb9,3,0,0,0, 0xeb,0xb6};
    memcpy(hram+SHARED,first,sizeof first);
    memcpy(hram+SHARED+0x40,second,sizeof second);
    for (unsigned i=0;i<SPACES;i++) *(uint64_t *)(hram+i*0x1000)=(TABLES+i%KINDS*0x3000) | 0x27;

    X86DBT *hjit=x86_dbt_create();
    assert(hjit);
    x86_dbt_set_coherent(hjit,true);
    X86System base=cpu();
    base.code64=true;
    base.segment[1]=0x2b;
    base.segment[2]=0x23;
    base.mxcsr=0x1f80;
    base.fpu_initialized=true;
    base.fcw=0x037f;
    base.frame.gpr[4]=VA+0x2800;
    base.frame.rip=VA;
    base.frame.gpr[0]=base.frame.gpr[2]=0;
    unsigned random=7;
    for (unsigned n=0;n<600;n++) {
        random=random*1103515245u+12345u;
        unsigned i=(random>>16)%SPACES;
        if (n%7==6) { // the process changes kind: its page tables are written behind the engine
            *(uint64_t *)(hram+i*0x1000)=(TABLES+(random>>8)%KINDS*0x3000) | 0x27;
            x86_dbt_flush(hjit);
        }
        hm.cr3=i*0x1000;
        base.frame.gpr[1]=1+n%5;
        hvf_compare(hjit,&hm,&rm,base,40+n%7,false);
    }
    uint64_t v[16];
    x86_dbt_page_stats(hjit,v);
    assert(x86_dbt_rebound(hjit)>100 && v[14]>100);
    printf("PASS HVF code shared by %u address spaces (%llu blocks used again, %llu linked ahead)\n",SPACES,
           (unsigned long long)x86_dbt_rebound(hjit),(unsigned long long)v[14]);
    x86_dbt_destroy(hjit);
    munmap(hram,ram_size);
    munmap(rram,ram_size);
}
#endif

// --- Targeted invalidation after a precise step (x86_dbt_precise_step) ---

static void step_run(X86DBT *j, X86Memory *m, X86System *s, unsigned count)
{
    for (unsigned ran=0;ran<count;) {
        unsigned n=x86_dbt_dispatch(j,m,s,count-ran,NULL);
        if (!n) {
            assert(x86_dbt_precise_step(j,m,s).status==STEP_OK);
            n=1;
        }
        ran+=n;
    }
}

static void step_reference(X86System *s, unsigned count)
{
    for (unsigned j=0;j<count;j++) assert(x86_system_step(&ref,s).status==STEP_OK);
}

static void step_same(const X86System *s, const X86System *expected, const char *what)
{
    if (memcmp(s,expected,sizeof *s) || memcmp(mirror,pages,sizeof pages)) {
        fprintf(stderr,"precise step: %s rip=%llx expected=%llx eax=%llx/%llx cpu=%d ram=%d\n",what,
                s->frame.rip,expected->frame.rip,s->frame.gpr[0],expected->frame.gpr[0],
                memcmp(s,expected,sizeof *s)!=0,memcmp(mirror,pages,sizeof pages)!=0);
        abort();
    }
    cases++;
}

static X86System step_user(bool wide)
{
    X86System s=cpu();
    s.code64=wide;
    s.segment[1]=wide ? 0x2b : 27;
    s.mxcsr=0x1f80;
    s.fcw=0x37f;
    s.fpu_initialized=true;
    return s;
}

static void integer_memory_runs(void)
{
    // R13+R10*2 points at the input. Exercise resident and spilled targets,
    // both kinds of extension, mixed SSE/integer moves and immediate stores.
    uint8_t code[]={
        0x47,0x8b,0x5c,0x55,0x28,        // mov r11d,[input+40]
        0x47,0x8b,0x4c,0x55,0x2c,        // mov r9d,[input+44]
        0x43,0x8b,0x74,0x55,0x30,        // mov esi,[input+48]
        0x4f,0x63,0x64,0x55,0x34,        // movsxd r12,[input+52]
        0x47,0x0f,0xbf,0x74,0x55,0x38,   // movsx r14d,word [input+56]
        0x43,0x0f,0xb6,0x44,0x55,0x3a,   // movzx eax,byte [input+58]
        0xf2,0x43,0x0f,0x10,0x4c,0x55,0x40, // movsd xmm1,[input+64]
        0x44,0x89,0x1f, 0x44,0x89,0x4f,4, 0x89,0x77,8,
        0x4c,0x89,0x67,16, 0x66,0x44,0x89,0x77,24, 0x88,0x47,26,
        0xc6,0x47,27,0, 0xc7,0x47,28,1,2,3,4,
        0xf2,0x0f,0x11,0x4f,32,
        0xeb,0};
    code[sizeof code-1]=(uint8_t)(0-sizeof code);
    const unsigned offsets[]={0,1,0xfe8,0xffc};
    for (unsigned shared=0;shared<2;shared++)
    for (unsigned n=0;n<sizeof offsets/sizeof *offsets;n++) {
        setup();
        install(code,sizeof code);
        pages[3][7]=0xb067;
        pages[3][9]=0xc067;
        for (unsigned k=0;k<512;k++) pages[6][k]=pages[11][k]=random64()|0x8080808080808080ull;
        X86SMP smp;
        assert(x86_smp_init(&smp,2,sizeof pages));
        X86DBT *j=x86_dbt_create();
        assert(j);
        x86_dbt_set_coherent(j,true);
        X86System got=step_user(true);
        got.frame.gpr[13]=0x6000+offsets[n]-48;
        got.frame.gpr[10]=4;
        got.frame.gpr[7]=0x8000+offsets[n];
        got.frame.gpr[9]=got.frame.gpr[11]=got.frame.gpr[14]=UINT64_MAX;
        X86System want=got;
        if (shared) got.smp=&smp;
        memcpy(mirror,pages,sizeof pages);
        step_run(j,&mem,&got,17*8);
        step_reference(&want,17*8);
        assert(got.frame.rip==0x4000 && got.frame.rip==want.frame.rip);
        // SMP samples elapsed host time. Only single-core ticks count instructions.
        if (!shared) assert(got.ticks==want.ticks);
        if (!offsets[n]) assert(x86_dbt_stats(j).instructions>=17);
        assert(got.frame.rflags==want.frame.rflags);
        assert(!memcmp(got.frame.gpr,want.frame.gpr,sizeof got.frame.gpr));
        assert(!memcmp(got.xmm,want.xmm,sizeof got.xmm));
        assert(!memcmp(mirror,pages,sizeof pages));
        cases++;
        x86_dbt_destroy(j);
        x86_smp_destroy(&smp);
    }

    // A fault on the third access must leave the first two committed.
    // Retry from the third guest instruction, including on a warm TLB.
    for (unsigned store=0;store<2;store++) {
        setup();
        uint8_t op=store ? 0x89 : 0x8b;
        const uint8_t triplet[]={0x45,op,0x5d,0x28, 0x45,op,0x4d,0x2c, 0x41,op,0x75,0x30};
        install(triplet,sizeof triplet);
        pages[3][7]=store ? 0x7065 : 0;
        pages[6][511]=random64();
        X86SMP smp;
        assert(x86_smp_init(&smp,2,sizeof pages));
        X86DBT *j=x86_dbt_create();
        assert(j);
        for (unsigned repeat=0;repeat<3;repeat++) {
            X86System got=step_user(true);
            got.frame.gpr[13]=0x7000-0x30;
            X86System want=got;
            got.smp=&smp;
            memcpy(mirror,pages,sizeof pages);
            step_reference(&want,2);
            unsigned ran=0;
            for (unsigned heat=0;heat<3 && !ran;heat++) ran=x86_dbt_run(j,&mem,&got,3,NULL);
            assert(ran==2 && got.frame.rip==0x4008);
            assert(!memcmp(got.frame.gpr,want.frame.gpr,sizeof got.frame.gpr));
            assert(!memcmp(mirror,pages,sizeof pages));
            cases++;
        }
        x86_dbt_destroy(j);
        x86_smp_destroy(&smp);
    }
}

static void ordered_mixed_access(void)
{
    // Alternate aligned and unaligned accesses, including at the edge of
    // a non-contiguous page. Carry must survive every load and store.
    uint8_t code[]={
        0x39,0xc8,                      // cmp eax,ecx
        0x66,0x8b,0x03, 0x66,0x89,0x07, // word
        0x8b,0x53,2, 0x89,0x57,2,       // dword
        0x48,0x8b,0x73,6, 0x48,0x89,0x77,6, // qword
        0x0f,0x10,0x43,14, 0x0f,0x11,0x47,14, // movups
        0x0f,0x92,0xc1,                 // setb cl
        0xeb,0};
    code[sizeof code-1]=(uint8_t)(0-sizeof code);
    X86SMP smp;
    assert(x86_smp_init(&smp,2,sizeof pages));
    X86DBT *j=x86_dbt_create();
    assert(j);
    x86_dbt_set_coherent(j,true);
    for (unsigned n=0;n<64;n++) {
        setup();
        install(code,sizeof code);
        pages[3][7]=0xb067;
        pages[3][9]=0xc067;
        for (unsigned t=0;t<512;t++) pages[6][t]=random64(),pages[11][t]=random64();
        X86System got=step_user(true);
        got.frame.gpr[3]=0x6000+(n<32 ? n : 4096-64+n);
        got.frame.gpr[7]=0x8000+(4095-n);
        X86System want=got;
        got.smp=&smp;
        memcpy(mirror,pages,sizeof pages);
        step_run(j,&mem,&got,11*4);
        step_reference(&want,11*4);
        assert(got.frame.rip==0x4000 && got.frame.rip==want.frame.rip);
        assert(got.frame.rflags==want.frame.rflags);
        assert(!memcmp(got.frame.gpr,want.frame.gpr,sizeof got.frame.gpr));
        assert(!memcmp(got.xmm,want.xmm,sizeof got.xmm));
        assert(!memcmp(mirror,pages,sizeof pages));
        cases++;
    }
    x86_dbt_destroy(j);
    x86_smp_destroy(&smp);
}

static void ordered_scalar_runs(void)
{
    // MOVSD / MOVSS through an extended base. Include descending offsets,
    // misalignment and a run spanning non-contiguous guest pages.
    const uint8_t code[]={
        0xf2,0x41,0x0f,0x10,0x48,8,    // movsd xmm1,[r8+8]
        0xf3,0x41,0x0f,0x10,0x00,      // movss xmm0,[r8]
        0xf2,0x41,0x0f,0x10,0x50,16,   // movsd xmm2,[r8+16]
        0xf3,0x0f,0x11,0x07,           // movss [rdi],xmm0
        0xf2,0x0f,0x11,0x4f,8,         // movsd [rdi+8],xmm1
        0xf2,0x0f,0x11,0x57,16,        // movsd [rdi+16],xmm2
        0xeb,0xdf};                     // jmp start
    const unsigned offsets[]={0,1,0xff0,0xffc};
    for (unsigned n=0;n<sizeof offsets/sizeof *offsets;n++) {
        setup();
        install(code,sizeof code);
        pages[3][7]=0xb067;
        pages[3][9]=0xc067;
        for (unsigned j=0;j<512;j++) {
            pages[6][j]=random64();
            pages[11][j]=random64();
        }
        X86SMP smp;
        assert(x86_smp_init(&smp,2,sizeof pages));
        X86DBT *j=x86_dbt_create();
        assert(j);
        x86_dbt_set_coherent(j,true);
        X86System got=step_user(true);
        got.frame.gpr[8]=0x6000+offsets[n];
        got.frame.gpr[7]=0x8000+offsets[n];
        X86System want=got;
        got.smp=&smp;
        memcpy(mirror,pages,sizeof pages);
        step_run(j,&mem,&got,7*8);
        step_reference(&want,7*8);
        assert(got.frame.rip==0x4000 && got.frame.rip==want.frame.rip);
        assert(got.frame.rflags==want.frame.rflags);
        assert(!memcmp(got.xmm,want.xmm,sizeof got.xmm));
        assert(!memcmp(mirror,pages,sizeof pages));
        cases++;
        x86_dbt_destroy(j);
        x86_smp_destroy(&smp);
    }
}

// MOV dword [target],imm32 at `at`: absolute in 32-bit code, RIP-relative in 64-bit.
static void step_store(uint64_t at, uint32_t target, uint32_t value, bool wide)
{
    uint8_t *c=mem.ram+at;
    uint32_t disp=wide ? target-(uint32_t)(at+10) : target;
    c[0]=0xc7; c[1]=0x05;
    memcpy(c+2,&disp,4);
    memcpy(c+6,&value,4);
}

static void step_expect(X86DBT *j, uint64_t whole, uint64_t targeted)
{
    uint64_t st[3];
    x86_dbt_step_stats(j,st);
    if (st[0]!=whole || st[1]!=targeted) {
        fprintf(stderr,"precise step: whole=%llu targeted=%llu, expected %llu and %llu\n",
                (unsigned long long)st[0],(unsigned long long)st[1],(unsigned long long)whole,(unsigned long long)targeted);
        abort();
    }
}

static void precise_step_paths(void)
{
    for (unsigned wide=0;wide<2;wide++) {
        // 1. Self-modifying code: the interpreted store rewrites the immediate
        //    of an instruction in a block that is already translated and hot.
        {
            setup();
            X86DBT *j=x86_dbt_create();
            assert(j);
            x86_dbt_set_coherent(j,true);
            memset(pages[4],0xcc,256);
            memcpy(mem.ram+0x4000,(uint8_t[]){0xb8,0x11,0x11,0x11,0x11,0x01,0xc3,0xeb,0xf7},9);
            step_store(0x4040,0x4001,0x22222222u,wide);
            memcpy(mem.ram+0x404a,(uint8_t[]){0xeb,0xb4},2);
            X86System s=step_user(wide), expected=s;
            memcpy(mirror,pages,sizeof pages);
            step_run(j,&mem,&s,9);
            step_reference(&expected,9);
            step_same(&s,&expected,"hot loop");
            s.frame.rip=expected.frame.rip=0x4040;
            assert(x86_dbt_precise_step(j,&mem,&s).status==STEP_OK);
            step_reference(&expected,1);
            step_run(j,&mem,&s,6);
            step_reference(&expected,6);
            assert((uint32_t)expected.frame.gpr[0]==0x22222222u);
            step_same(&s,&expected,"self-modifying code");
            step_expect(j,0,1);

            // The same store repeated many times must not rebuild the cache:
            // each one costs at most the block it rewrites.
            uint64_t before=x86_dbt_stats(j).compiled;
            for (unsigned k=0;k<64;k++) {
                s.frame.rip=expected.frame.rip=0x4040;
                assert(x86_dbt_precise_step(j,&mem,&s).status==STEP_OK);
                step_reference(&expected,1);
                step_run(j,&mem,&s,4);
                step_reference(&expected,4);
            }
            step_same(&s,&expected,"repeated store");
            step_expect(j,0,65);
            assert(x86_dbt_stats(j).compiled-before<=64*4);

            // A store to a page that holds no code or table invalidates nothing.
            before=x86_dbt_stats(j).compiled;
            step_store(0x4040,0x6100,0x33333333u,wide);
            memcpy(mirror,pages,sizeof pages);
            x86_dbt_flush(j);
            s.frame.rip=expected.frame.rip=0x4000;
            step_run(j,&mem,&s,6);
            step_reference(&expected,6);
            uint64_t warm=x86_dbt_stats(j).compiled;
            for (unsigned k=0;k<64;k++) {
                s.frame.rip=expected.frame.rip=0x4040;
                assert(x86_dbt_precise_step(j,&mem,&s).status==STEP_OK);
                step_reference(&expected,1);
                step_run(j,&mem,&s,4);
                step_reference(&expected,4);
            }
            step_same(&s,&expected,"data store");
            // Only the jump after the store is new: the hot loop was never rebuilt.
            assert(x86_dbt_stats(j).compiled-warm<=2);
            (void)before;
            x86_dbt_destroy(j);
        }
        // 2. Page-table change, data: the interpreted store repoints a leaf the
        //    translator's read and write TLBs already cache.
        {
            setup();
            X86DBT *j=x86_dbt_create();
            assert(j);
            x86_dbt_set_coherent(j,true);
            memset(pages[4],0xcc,256);
            uint8_t *c=mem.ram+0x4000;
            uint32_t load=wide ? 0x6010-0x4006 : 0x6010, save=wide ? 0x6014-0x400c : 0x6014;
            c[0]=0x8b; c[1]=0x05; memcpy(c+2,&load,4);     // mov eax,[0x6010]
            c[6]=0x89; c[7]=0x05; memcpy(c+8,&save,4);     // mov [0x6014],eax
            c[12]=0xeb; c[13]=0xf2;                        // jmp 0x4000
            step_store(0x4040,0x3030,0x7067,wide);         // leaf 6 -> physical 0x7000
            memcpy(mem.ram+0x404a,(uint8_t[]){0xeb,0xb4},2);
            pages[6][2]=UINT64_C(0x00000000aaaa5555);
            pages[7][2]=UINT64_C(0x00000000bbbb6666);
            X86System s=step_user(wide), expected=s;
            memcpy(mirror,pages,sizeof pages);
            step_run(j,&mem,&s,9);
            step_reference(&expected,9);
            step_same(&s,&expected,"data loop");
            s.frame.rip=expected.frame.rip=0x4040;
            assert(x86_dbt_precise_step(j,&mem,&s).status==STEP_OK);
            step_reference(&expected,1);
            step_run(j,&mem,&s,7);
            step_reference(&expected,7);
            assert((uint32_t)expected.frame.gpr[0]==0xbbbb6666u && pages[7][2]==UINT64_C(0xbbbb6666bbbb6666));
            step_same(&s,&expected,"data page-table change");
            step_expect(j,0,1);
            x86_dbt_destroy(j);
        }
        // 3. Page-table change, code: the leaf under translated code moves to a
        //    frame holding different instructions.
        {
            setup();
            X86DBT *j=x86_dbt_create();
            assert(j);
            x86_dbt_set_coherent(j,true);
            memset(pages[4],0xcc,256);
            memcpy(mem.ram+0x4000,(uint8_t[]){0xe9,0xfb,0x0f,0,0},5);           // jmp 0x5000
            memcpy(mem.ram+0x4010,(uint8_t[]){0x01,0xc3,0xeb,0xec},4);          // add ebx,eax; jmp 0x4000
            memcpy(mem.ram+0x5000,(uint8_t[]){0xb8,1,0,0,0,0xe9,0x06,0xf0,0xff,0xff},10); // mov eax,1; jmp 0x4010
            memcpy(mem.ram+0x8000,(uint8_t[]){0xb8,2,0,0,0,0xe9,0x06,0xf0,0xff,0xff},10); // mov eax,2; jmp 0x4010
            step_store(0x4040,0x3028,0x8067,wide);          // leaf 5 -> physical 0x8000
            memcpy(mem.ram+0x404a,(uint8_t[]){0xeb,0xb4},2);
            X86System s=step_user(wide), expected=s;
            memcpy(mirror,pages,sizeof pages);
            step_run(j,&mem,&s,15);
            step_reference(&expected,15);
            step_same(&s,&expected,"code loop");
            s.frame.rip=expected.frame.rip=0x4040;
            assert(x86_dbt_precise_step(j,&mem,&s).status==STEP_OK);
            step_reference(&expected,1);
            step_run(j,&mem,&s,8);
            step_reference(&expected,8);
            assert((uint32_t)expected.frame.gpr[0]==2);
            step_same(&s,&expected,"code page-table change");
            step_expect(j,0,1);
            x86_dbt_destroy(j);
        }
    }
    // 4. Cross-core: vCPU 0 interprets a store into code that only vCPU 1 has
    //    translated. vCPU 1 must run the new bytes.
    for (unsigned wide=0;wide<2;wide++) {
        setup();
        X86SMP smp;
        assert(x86_smp_init(&smp,2,sizeof pages));
        X86DBT *j0=x86_dbt_create(), *j1=x86_dbt_create();
        assert(j0 && j1);
        x86_dbt_set_coherent(j0,true);
        x86_dbt_set_coherent(j1,true);
        memset(pages[4],0xcc,256);
        memcpy(mem.ram+0x4000,(uint8_t[]){0xb8,0x11,0x11,0x11,0x11,0x01,0xc3,0xeb,0xf7},9);
        step_store(0x4040,0x4001,0x22222222u,wide);
        memcpy(mem.ram+0x404a,(uint8_t[]){0xeb,0xfe},2);    // vCPU 0 parks here
        X86System s0=step_user(wide), s1=step_user(wide);
        s0.smp=s1.smp=&smp;
        s0.apic_id=0;
        s1.apic_id=1;
        X86Memory m0=mem, m1=mem;
        step_run(j1,&m1,&s1,9);
        assert((uint32_t)s1.frame.gpr[0]==0x11111111u);
        s0.frame.rip=0x4040;
        assert(x86_dbt_precise_step(j0,&m0,&s0).status==STEP_OK && s0.frame.rip==0x404a);
        step_expect(j0,0,1);
        step_run(j1,&m1,&s1,3);
        if ((uint32_t)s1.frame.gpr[0]!=0x22222222u) {
            fprintf(stderr,"precise step: peer ran stale code, eax=%llx\n",s1.frame.gpr[0]);
            abort();
        }
        // And the peer's own interpreted store reaches vCPU 0's translations.
        step_run(j0,&m0,&s0,4);
        s0.frame.rip=0x4000;
        step_run(j0,&m0,&s0,6);
        assert((uint32_t)s0.frame.gpr[0]==0x22222222u);
        step_store(0x4040,0x4001,0x44444444u,wide);
        x86_dbt_ram_written(j0,0x4000,4096);
        x86_dbt_ram_written(j1,0x4000,4096);
        s1.frame.rip=0x4040;
        assert(x86_dbt_precise_step(j1,&m1,&s1).status==STEP_OK);
        s0.frame.rip=0x4000;
        step_run(j0,&m0,&s0,3);
        assert((uint32_t)s0.frame.gpr[0]==0x44444444u);
        // A mark in the shared table goes when what it stood for does, by a
        // store to the page (as soon as its owner runs, here elsewhere) or a
        // flush, and comes back with the next use.
        memcpy(mem.ram+0x5000,(uint8_t[]){0xeb,0xfe},2);
        s1.frame.rip=0x5000;
        step_run(j1,&m1,&s1,2);
        assert(!(smp.code_pages[4]&0x02) && (smp.code_pages[4]&0x01));
        s1.frame.rip=0x4000;
        step_run(j1,&m1,&s1,3);
        assert((uint32_t)s1.frame.gpr[0]==0x44444444u && (smp.code_pages[4]&0x02));
        x86_dbt_flush(j1);
        assert(!(smp.code_pages[4]&0x22) && (smp.code_pages[4]&0x01));
        s1.frame.rip=0x4000;
        step_run(j1,&m1,&s1,3);
        assert(smp.code_pages[4]&0x02);
        // Nor is a store missed that comes after that.
        step_store(0x4040,0x4001,0x55555555u,wide);
        x86_dbt_ram_written(j0,0x4000,4096);
        s0.frame.rip=0x4040;
        assert(x86_dbt_precise_step(j0,&m0,&s0).status==STEP_OK);
        s1.frame.rip=0x4000;
        step_run(j1,&m1,&s1,3);
        assert((uint32_t)s1.frame.gpr[0]==0x55555555u);
        // Or one that crosses into the page: a single step of its own.
        memcpy(mem.ram+0x5000,(uint8_t[]){0xb8,0x11,0x11,0x11,0x11,0xeb,0xf9},7);
        x86_dbt_ram_written(j0,0x5000,4096);
        x86_dbt_ram_written(j1,0x5000,4096);
        s1.frame.rip=0x5000;
        step_run(j1,&m1,&s1,4);
        assert((uint32_t)s1.frame.gpr[0]==0x11111111u);
        step_store(0x4040,0x4fff,0x6666b8f4u,wide);     // hlt; mov eax,0x11116666
        x86_dbt_ram_written(j0,0x4000,4096);
        s0.frame.rip=0x4040;
        assert(x86_dbt_dispatch(j0,&m0,&s0,1,NULL)==1 && s0.frame.rip==0x404a);
        s1.frame.rip=0x5000;
        step_run(j1,&m1,&s1,2);
        if ((uint32_t)s1.frame.gpr[0]!=0x11116666u) {
            fprintf(stderr,"store across pages: peer ran stale code, eax=%llx\n",s1.frame.gpr[0]);
            abort();
        }
        cases+=2;
        x86_dbt_destroy(j0);
        x86_dbt_destroy(j1);
        x86_smp_destroy(&smp);
    }
    // An idle vCPU waits for a store to the line it monitors. A peer that had
    // the page writable before must still be seen storing there: unnoticed,
    // the sleeper lost a millisecond at every handover between processors.
    for (unsigned wide=0;wide<2;wide++) {
        setup();
        X86SMP smp;
        assert(x86_smp_init(&smp,2,sizeof pages));
        X86DBT *j=x86_dbt_create();
        assert(j);
        x86_dbt_set_coherent(j,true);
        memset(pages[4],0xcc,256);
        uint32_t save=wide ? 0x6014-0x4006 : 0x6014;
        uint8_t *c=mem.ram+0x4000;
        c[0]=0x89; c[1]=0x05; memcpy(c+2,&save,4);     // mov [0x6014],eax
        c[6]=0xeb; c[7]=0xf8;                          // jmp 0x4000
        X86System peer=step_user(wide), idle=step_user(true);
        peer.smp=idle.smp=&smp;
        peer.apic_id=1;
        idle.segment[1]&=~3; // MONITOR is the kernel's
        X86Memory mine=mem, theirs=mem;
        step_run(j,&theirs,&peer,200);
        for (unsigned round=0;round<3;round++) {
            // The same page, other lines of it, and a line nobody stores to.
            idle.frame.gpr[0]=round==1 ? 0x6080 : 0x6000;
            idle.frame.gpr[1]=idle.frame.gpr[2]=0;
            assert(x86_block_monitor(&idle,&mine,0xc8,false));
            assert(smp.vcpu[0].monitor_armed);
            step_run(j,&theirs,&peer,200);
            assert(smp.vcpu[0].monitor_armed==(round==1));
            step_run(j,&theirs,&peer,200);
        }
        cases+=3;
        x86_dbt_destroy(j);
        x86_smp_destroy(&smp);
    }
    // 5. Exceptions. An interpreted store that faults enters the kernel; of
    //    the translations, only those from the page its frame went to are
    //    dropped, here code; the write log does not leak into later
    //    steps; and a translated block that faults after a targeted
    //    invalidation still recovers the precise state.
    {
        setup();
        X86DBT *j=x86_dbt_create();
        assert(j);
        x86_dbt_set_coherent(j,true);
        X86System s=step_user(false);
        s.idt=0x5000;
        s.idt_limit=4095;
        for (unsigned vector=0;vector<256;vector++)
            pages[5][vector*2]=UINT64_C(0x00008e0000084100);
        s.segment[2]=35;
        s.gdt=0x7000;
        s.gdt_limit=127;
        s.tr=40;
        pages[7][1]=UINT64_C(0x00af9b000000ffff);
        pages[7][5]=UINT64_C(0x00008b0060000067);
        pages[6][0]=UINT64_C(0x9000)<<32;
        memset(pages[4],0xcc,512);
        memcpy(mem.ram+0x4000,(uint8_t[]){0xb8,0x11,0x11,0x11,0x11,0x01,0xc3,0xeb,0xf7},9);
        memcpy(mem.ram+0x4100,(uint8_t[]){0x90,0x90,0xeb,0xfe},4);
        step_store(0x4040,0xa000,1,false);                  // unmapped: #PF
        step_store(0x4060,0x4001,0x22222222u,false);        // patches the loop
        memcpy(mem.ram+0x406a,(uint8_t[]){0xeb,0x14},2);    // jmp 0x4080
        // 0x4080: mov eax,[0x4001]; mov [0xa010],eax (faults); the block is new after the patch.
        memcpy(mem.ram+0x4080,(uint8_t[]){0xa1,0x01,0x40,0,0,0xa3,0x10,0xa0,0,0},10);
        pages[3][10]=0;
        // Where the frame will hold RIP: mov al,1; jmp. Afterwards: inc eax, twice.
        memcpy(mem.ram+0x8fd8,(uint8_t[]){0xb0,1,0xeb,0xfc},4);
        X86System expected=s, user=s;
        memcpy(mirror,pages,sizeof pages);
        step_run(j,&mem,&s,9);
        step_reference(&expected,9);
        s.frame.rip=expected.frame.rip=0x8fd8;
        step_run(j,&mem,&s,8);
        step_reference(&expected,8);
        assert((expected.frame.gpr[0]&255)==1);
        s.frame.rip=expected.frame.rip=0x4040;
        assert(x86_dbt_precise_step(j,&mem,&s).status==STEP_OK);
        step_reference(&expected,1);
        assert(expected.code64 && expected.frame.rip==0x4100 && !(expected.segment[1]&3));
        step_same(&s,&expected,"faulting store");
        step_expect(j,0,1);
        step_run(j,&mem,&s,2);
        step_reference(&expected,2);
        step_same(&s,&expected,"handler");
        s=expected=user;
        s.frame.gpr[0]=expected.frame.gpr[0]=0x100;
        s.frame.rip=expected.frame.rip=0x8fd8;
        step_run(j,&mem,&s,2);
        step_reference(&expected,2);
        assert(expected.frame.gpr[0]==0x102);
        step_same(&s,&expected,"code under the frame");
        // Back in user mode: targeted again, then a fault inside a translated block.
        s=expected=user;
        s.frame.rip=expected.frame.rip=0x4000;
        step_run(j,&mem,&s,9);
        step_reference(&expected,9);
        s.frame.rip=expected.frame.rip=0x4060;
        assert(x86_dbt_precise_step(j,&mem,&s).status==STEP_OK);
        step_reference(&expected,1);
        step_expect(j,0,2);
        step_run(j,&mem,&s,3);                              // jmp, mov eax, faulting store
        step_reference(&expected,3);
        assert(expected.frame.rip==0x4100 && (uint32_t)expected.frame.gpr[0]==0x22222222u);
        step_same(&s,&expected,"fault after targeted invalidation");
        // A kernel-mode step is never targeted.
        uint64_t st[3];
        x86_dbt_step_stats(j,st);
        assert(x86_dbt_precise_step(j,&mem,&s).status==STEP_OK);
        step_reference(&expected,1);
        step_same(&s,&expected,"kernel step");
        step_expect(j,st[0]+1,st[1]);
        x86_dbt_destroy(j);
    }
    setup();
}

typedef struct {
    X86SMP *smp;
    uint8_t *ram;
    size_t ram_size;
    X86System cpu;
    X86Memory mem;
    uint64_t stop_rip;
    bool wait_sipi;
} SMPTestArg;

static void *smp_vcpu_thread(void *opaque)
{
    SMPTestArg *a=opaque;
    X86DBT *dbt=x86_dbt_create();
    assert(dbt);
    if (a->wait_sipi) {
        X86SMPVCPU *v=&a->smp->vcpu[a->cpu.apic_id];
        while (__atomic_load_n(&v->ap_state,__ATOMIC_ACQUIRE)!=X86_AP_START_SIPI) {
            if (__atomic_load_n(&a->smp->stop,__ATOMIC_ACQUIRE)) goto done;
            x86_smp_wait(a->smp,a->cpu.apic_id,0,false);
        }
        uint32_t vec=__atomic_load_n(&v->sipi_vector,__ATOMIC_ACQUIRE);
        __atomic_store_n(&v->ap_state,X86_AP_RUNNING,__ATOMIC_RELEASE);
        a->cpu.real_mode=true;
        a->cpu.code64=false;
        a->cpu.cr0=0x60000010u;
        a->cpu.cr4=0;
        a->cpu.efer=0;
        a->cpu.segment[1]=(uint16_t)(vec<<8);
        a->cpu.cs_base=(uint64_t)vec<<12;
        a->cpu.frame.rip=0;
        a->cpu.frame.rflags=2;
    }
    while (!__atomic_load_n(&a->smp->stop,__ATOMIC_ACQUIRE)) {
        if (a->stop_rip && a->cpu.code64 && a->cpu.frame.rip==a->stop_rip) break;
        unsigned n=x86_dbt_dispatch(dbt,&a->mem,&a->cpu,256,NULL);
        if (!n) {
            X86Step st=x86_system_step(&a->mem,&a->cpu);
            if (st.status!=STEP_OK) {
                fprintf(stderr,"SMP step fail cpu=%u status=%u rip=%#llx addr=%#llx rm=%u c64=%u cr0=%#llx\n",
                        a->cpu.apic_id,(unsigned)st.status,(unsigned long long)a->cpu.frame.rip,
                        (unsigned long long)st.address,a->cpu.real_mode,a->cpu.code64,(unsigned long long)a->cpu.cr0);
                assert(st.status==STEP_OK);
            }
            x86_dbt_flush(dbt);
        }
    }
done:
    x86_dbt_destroy(dbt);
    return NULL;
}

static void smp_dual_vcpu_paths(void)
{
    const size_t ram_size=2u<<20;
    uint8_t *sram=calloc(1,ram_size);
    assert(sram);
    X86SMP smp;
    assert(x86_smp_init(&smp,2,ram_size));

    // Identity-map 0..2 MiB (2 MiB PDE at 0x13000) + LAPIC 0xfee00000 (4K PTE at 0x15000).
    // PML4=0x1000, PDPT=0x12000, PD0=0x13000 (2M RAM), PD3=0x14000 -> PT_LAPIC=0x15000.
    uint64_t *pml4=(uint64_t *)(sram+0x1000);
    uint64_t *pdpt=(uint64_t *)(sram+0x12000);
    uint64_t *pd0=(uint64_t *)(sram+0x13000);
    uint64_t *pd3=(uint64_t *)(sram+0x14000);
    uint64_t *pt_lapic=(uint64_t *)(sram+0x15000);
    pml4[0]=0x12000u|0x27u;
    pdpt[0]=0x13000u|0x27u;
    pdpt[3]=0x14000u|0x27u;
    pd0[0]=0x0000u|0xe7u; // 2 MiB identity RAM (P|RW|U|A|D|PS)
    pd3[(0xfee00000u>>21)&511u]=0x15000u|0x27u;
    pt_lapic[(0xfee00000u>>12)&511u]=0xfee00000u|0x73u; // P|RW|PWT|PCD|A|D

    // GDT at 0x1800: 0x08=64-bit code, 0x10=data, 0x50=32-bit code (XNU layout), 0x80=32-bit data
    uint64_t *gdt=(uint64_t *)(sram+0x1800);
    gdt[0x08/8]=0x00af9a000000ffffull; // 64-bit ring 0 code (L=1,D=0)
    gdt[0x10/8]=0x00cf92000000ffffull; // ring 0 data
    gdt[0x50/8]=0x00cf9a000000ffffull; // 32-bit flat ring 0 code (L=0,D=1)
    gdt[0x80/8]=0x00cf92000000ffffull; // 32-bit flat ring 0 data

    // Test 1: Exact XNU 16-bit Real Mode -> 32-bit Protected -> 64-bit Long Mode via INIT+SIPI!
    // Place AP trampoline at physical 0x2000 (SIPI vector 2).
    // 0x2000: cli; cs addr32 data32 lgdt [0x40]; mov eax,cr0; inc ax; mov cr0,eax; data32 ljmp 0x50:0x201a
    // 0x201a (32-bit): mov eax,0x80; mov ds/es/ss,eax; mov eax,0x20 (PAE); mov cr4,eax;
    //   mov eax,0x1000; mov cr3,eax; mov ecx,0xc0000080; mov eax,0x100; xor edx,edx; wrmsr;
    //   mov eax,0x80010001; mov cr0,eax; ljmp 0x08:0x2060
    uint8_t rm_boot[]={
        0xfa,                               // cli
        0x2e,0x67,0x66,0x0f,0x01,0x15,0x40,0x00,0x00,0x00, // cs addr32 data32 lgdt [0x40]
        0x0f,0x20,0xc0,                     // mov eax,cr0
        0x40,                               // inc ax (sets PE=1)
        0x0f,0x22,0xc0,                     // mov cr0,eax
        0x66,0xea,0x1a,0x20,0x00,0x00,0x50,0x00, // data32 ljmp 0x50:0x201a
        // 0x201a (32-bit flat protected mode):
        0xb8,0x80,0x00,0x00,0x00,           // mov eax,0x80
        0x8e,0xd8,0x8e,0xc0,0x8e,0xd0,      // mov ds/es/ss,eax
        0xb8,0x20,0x00,0x00,0x00,           // mov eax,0x20 (CR4.PAE)
        0x0f,0x22,0xe0,                     // mov cr4,eax
        0xb8,0x00,0x10,0x00,0x00,           // mov eax,0x1000 (CR3)
        0x0f,0x22,0xd8,                     // mov cr3,eax
        0xb9,0x80,0x00,0x00,0xc0,           // mov ecx,0xc0000080 (EFER)
        0xb8,0x00,0x01,0x00,0x00,           // mov eax,0x100 (LME)
        0x31,0xd2,                          // xor edx,edx
        0x0f,0x30,                          // wrmsr
        0xb8,0x01,0x00,0x01,0x80,           // mov eax,0x80010001 (PG|WP|PE)
        0x0f,0x22,0xc0,                     // mov cr0,eax
        0xea,0x60,0x20,0x00,0x00,0x08,0x00, // ljmp 0x08:0x2060 (64-bit!)
    };
    assert(sizeof rm_boot<=0x60);
    // GDTR at 0x2040: Wait — rm_boot is >0x40 bytes so place GDTR at 0x2050 and patch disp!
    rm_boot[7]=0x58; // GDTR at 0x2058
    memcpy(sram+0x2000,rm_boot,sizeof rm_boot);
    uint16_t gdtr_lim=0x87;
    uint32_t gdtr_base=0x1800;
    memcpy(sram+0x2058,&gdtr_lim,2);
    memcpy(sram+0x205a,&gdtr_base,4);
    // 0x2060 (64-bit AP1 entry): read CPUID leaf 1 EBX>>24 -> [0x8000], RDMSR 0x1b -> [0x8008],
    // store sentinel 0xCAFEBABE -> [0x8010], then loop at 0x2090!
    uint8_t ap64[]={
        0xb8,0x01,0x00,0x00,0x00,           // mov eax,1
        0x0f,0xa2,                          // cpuid
        0xc1,0xeb,0x18,                     // shr ebx,24
        0x89,0x1c,0x25,0x00,0x80,0x00,0x00, // mov [0x8000],ebx
        0xb9,0x1b,0x00,0x00,0x00,           // mov ecx,0x1b
        0x0f,0x32,                          // rdmsr
        0x89,0x04,0x25,0x08,0x80,0x00,0x00, // mov [0x8008],eax
        0xc7,0x04,0x25,0x10,0x80,0x00,0x00,0xbe,0xba,0xfe,0xca, // mov dword [0x8010],0xcafebabe
        0xeb,0xfe,                          // jmp $ (stop_rip)
    };
    memcpy(sram+0x2060,ap64,sizeof ap64);
    uint64_t ap1_stop=0x2060+sizeof(ap64)-2;

    // BSP code at 0x4000: send INIT then SIPI(vec=2) to AP1 via LAPIC 0xfee00310 / 0xfee00300,
    // wait until [0x8010] == 0xcafebabe, then stop!
    uint8_t bsp_init[]={
        0xbf,0x00,0x00,0xe0,0xfe,           // mov edi,0xfee00000
        0xc7,0x87,0x10,0x03,0x00,0x00,0x00,0x00,0x00,0x01, // mov dword [rdi+0x310], 1<<24
        0xc7,0x87,0x00,0x03,0x00,0x00,0x00,0x45,0x00,0x00, // mov dword [rdi+0x300], 0x4500 (INIT assert)
        0xc7,0x87,0x10,0x03,0x00,0x00,0x00,0x00,0x00,0x01, // mov dword [rdi+0x310], 1<<24
        0xc7,0x87,0x00,0x03,0x00,0x00,0x02,0x46,0x00,0x00, // mov dword [rdi+0x300], 0x4602 (SIPI vec=2)
        // poll:
        0x8b,0x04,0x25,0x10,0x80,0x00,0x00, // mov eax,[0x8010]
        0x3d,0xbe,0xba,0xfe,0xca,           // cmp eax,0xcafebabe
        0x75,0xf2,                          // jne poll
        0xeb,0xfe,                          // jmp $ (stop_rip)
    };
    memcpy(sram+0x4000,bsp_init,sizeof bsp_init);

    SMPTestArg t0={.smp=&smp,.ram=sram,.ram_size=ram_size,.stop_rip=0x4000+sizeof(bsp_init)-2,.wait_sipi=false};
    SMPTestArg t1={.smp=&smp,.ram=sram,.ram_size=ram_size,.stop_rip=ap1_stop,.wait_sipi=true};
    t0.mem=(X86Memory){.ram=sram,.size=ram_size,.cr3=0x1000};
    t1.mem=(X86Memory){.ram=sram,.size=ram_size,.cr3=0};
    t0.cpu=(X86System){.frame={.rip=0x4000,.gpr={[4]=0x9000},.rflags=2},.cr0=0x80010033,.cr4=0x220,.efer=0xd01,.gdt=0x1800,.gdt_limit=0x87,.segment={0,0x08,0x10},.code64=true,.mxcsr=0x1f80,.svr=0x1ff,.dfr=UINT32_MAX,.apic_id=0,.smp=&smp};
    t1.cpu=(X86System){.mxcsr=0x1f80,.svr=0x1ff,.dfr=UINT32_MAX,.apic_id=1,.smp=&smp};

    pthread_t th1;
    assert(pthread_create(&th1,NULL,smp_vcpu_thread,&t1)==0);
    smp_vcpu_thread(&t0);
    pthread_join(th1,NULL);
    uint32_t ap_id=0, ap_msr=0, ap_magic=0;
    memcpy(&ap_id,sram+0x8000,4);
    memcpy(&ap_msr,sram+0x8008,4);
    memcpy(&ap_magic,sram+0x8010,4);
    assert(ap_id==1 && ap_msr==0xfee00800u && ap_magic==0xcafebabeu && t1.cpu.code64 && (t1.cpu.cr0&0x80000001u)==0x80000001u);

    // Test 2: Concurrent LOCK INC + LOCK XADD + LOCK CMPXCHG + XCHG spinlock (50,000 iters/vCPU)
    // Shared memory at 0x9000: [0]=lock_inc(8), [8]=lock_xadd(4), [16]=cas_cnt(8), [24]=spinlock(4), [32]=protected(8)
    memset(sram+0x9000,0,64);
    uint8_t atomic_stress[]={
        0xb9,0x50,0xc3,0x00,0x00,           // mov ecx,50000
        0xbb,0x00,0x90,0x00,0x00,           // mov ebx,0x9000
        // loop (off 10):
        0xf0,0x48,0xff,0x03,                // lock inc qword [rbx]
        0xba,0x01,0x00,0x00,0x00,           // mov edx,1
        0xf0,0x0f,0xc1,0x53,0x08,           // lock xadd [rbx+8],edx
        // cas_loop (off 24):
        0x48,0x8b,0x43,0x10,                // mov rax,[rbx+16]
        0x48,0x8d,0x50,0x01,                // lea rdx,[rax+1]
        0xf0,0x48,0x0f,0xb1,0x53,0x10,      // lock cmpxchg [rbx+16],rdx
        0x75,0xf0,                          // jne cas_loop (-16)
        // spin_acq (off 40):
        0xba,0x01,0x00,0x00,0x00,           // mov edx,1
        0x87,0x53,0x18,                     // xchg [rbx+24],edx (implicit LOCK!)
        0x85,0xd2,                          // test edx,edx
        0x75,0xf4,                          // jne spin_acq (-12)
        0x48,0x8b,0x43,0x20,                // mov rax,[rbx+32] (non-atomic inside lock!)
        0x48,0x83,0xc0,0x01,                // add rax,1
        0x48,0x89,0x43,0x20,                // mov [rbx+32],rax
        0xc7,0x43,0x18,0x00,0x00,0x00,0x00, // mov dword [rbx+24],0 (TSO release unlock!)
        0xff,0xc9,                          // dec ecx
        0x75,0xbf,                          // jne loop (-65 -> off 10)
        0xeb,0xfe,                          // jmp $ (stop_rip)
    };
    memcpy(sram+0x5000,atomic_stress,sizeof atomic_stress);
    t0.wait_sipi=t1.wait_sipi=false;
    t0.stop_rip=t1.stop_rip=0x5000+sizeof(atomic_stress)-2;
    t0.cpu.frame.rip=t1.cpu.frame.rip=0x5000;
    t0.mem.cr3=t1.mem.cr3=0x1000;
    assert(pthread_create(&th1,NULL,smp_vcpu_thread,&t1)==0);
    smp_vcpu_thread(&t0);
    pthread_join(th1,NULL);
    uint64_t c_inc=0, c_cas=0, c_prot=0;
    uint32_t c_xadd=0;
    memcpy(&c_inc,sram+0x9000,8);
    memcpy(&c_xadd,sram+0x9008,4);
    memcpy(&c_cas,sram+0x9010,8);
    memcpy(&c_prot,sram+0x9020,8);
    assert(c_inc==100000 && c_xadd==100000 && c_cas==100000 && c_prot==100000);

    // Test 3: TSO Message-Passing Litmus Test (50,000 iterations, ZERO fences — ordered by STLR/LDAPR!)
    // [0x9100]=data, [0x9108]=flag, [0x9110]=errors
    memset(sram+0x9100,0,32);
    uint8_t mp_writer[]={
        0xbb,0x00,0x91,0x00,0x00,           // mov ebx,0x9100
        0xb8,0x01,0x00,0x00,0x00,           // mov eax,1
        // loop (off 10):
        0x89,0x03,                          // mov [rbx],eax (data = i)
        0x89,0x43,0x08,                     // mov [rbx+8],eax (flag = i)
        // wait_ack (off 15):
        0x39,0x43,0x18,                     // cmp [rbx+24],eax (ack == i?)
        0x75,0xfb,                          // jne wait_ack
        0xff,0xc0,                          // inc eax
        0x3d,0x51,0xc3,0x00,0x00,           // cmp eax,50001
        0x75,0xed,                          // jne loop (-19)
        0xeb,0xfe,                          // jmp $
    };
    uint8_t mp_reader[]={
        0xbb,0x00,0x91,0x00,0x00,           // mov ebx,0x9100
        0xb8,0x01,0x00,0x00,0x00,           // mov eax,1
        // wait_flag (off 10):
        0x39,0x43,0x08,                     // cmp [rbx+8],eax (flag == i?)
        0x75,0xfb,                          // jne wait_flag
        0x8b,0x13,                          // mov edx,[rbx] (read data)
        0x39,0xc2,                          // cmp edx,eax
        0x74,0x03,                          // je ok
        0xff,0x43,0x10,                     // inc dword [rbx+16] (error!)
        // ok:
        0x89,0x43,0x18,                     // mov [rbx+24],eax (ack = i)
        0xff,0xc0,                          // inc eax
        0x3d,0x51,0xc3,0x00,0x00,           // cmp eax,50001
        0x75,0xe6,                          // jne wait_flag (-26 -> off 10)
        0xeb,0xfe,                          // jmp $
    };
    memcpy(sram+0x6000,mp_writer,sizeof mp_writer);
    memcpy(sram+0x6100,mp_reader,sizeof mp_reader);
    t0.cpu.frame.rip=0x6000; t0.stop_rip=0x6000+sizeof(mp_writer)-2;
    t1.cpu.frame.rip=0x6100; t1.stop_rip=0x6100+sizeof(mp_reader)-2;
    assert(pthread_create(&th1,NULL,smp_vcpu_thread,&t1)==0);
    smp_vcpu_thread(&t0);
    pthread_join(th1,NULL);
    uint32_t mp_err=99, mp_ack=0;
    memcpy(&mp_err,sram+0x9110,4);
    memcpy(&mp_ack,sram+0x9118,4);
    assert(mp_err==0 && mp_ack==50000);

    // Test 4: Bidirectional Fixed IPI + HLT wakeup (100 round-trips!)
    // IDT at 0x1900, vectors 0x40 -> 0x7000 (AP1 handler), 0x41 -> 0x7100 (BSP handler)
    uint8_t *idt=sram+0x1900;
    uint64_t h40=0x7000, h41=0x7100;
    uint64_t d40_lo=(h40&0xffffu)|(0x08ull<<16)|(0x8e00ull<<32)|((h40&0xffff0000ull)<<32);
    uint64_t d41_lo=(h41&0xffffu)|(0x08ull<<16)|(0x8e00ull<<32)|((h41&0xffff0000ull)<<32);
    memcpy(idt+0x40*16,&d40_lo,8);
    memcpy(idt+0x41*16,&d41_lo,8);
    memset(sram+0x9200,0,32); // [0]=ap_cnt, [8]=bsp_cnt
    // AP1 handler at 0x7000: inc [0x9200]; EOI; send IPI 0x41 to BSP(0); iretq
    uint8_t ipi_ap_isr[]={
        0x50,                               // push rax
        0xff,0x04,0x25,0x00,0x92,0x00,0x00, // inc dword [0x9200]
        0xb8,0x00,0x00,0xe0,0xfe,           // mov eax,0xfee00000
        0xc7,0x80,0xb0,0x00,0x00,0x00,0x00,0x00,0x00,0x00, // EOI
        0xc7,0x80,0x10,0x03,0x00,0x00,0x00,0x00,0x00,0x00, // dest=0
        0xc7,0x80,0x00,0x03,0x00,0x00,0x41,0x40,0x00,0x00, // IPI vec=0x41
        0x58,                               // pop rax
        0x48,0xcf,                          // iretq
    };
    // BSP handler at 0x7100: inc [0x9208]; EOI; iretq
    uint8_t ipi_bsp_isr[]={
        0x50,
        0xff,0x04,0x25,0x08,0x92,0x00,0x00, // inc dword [0x9208]
        0xb8,0x00,0x00,0xe0,0xfe,
        0xc7,0x80,0xb0,0x00,0x00,0x00,0x00,0x00,0x00,0x00, // EOI
        0x58,
        0x48,0xcf,
    };
    memcpy(sram+0x7000,ipi_ap_isr,sizeof ipi_ap_isr);
    memcpy(sram+0x7100,ipi_bsp_isr,sizeof ipi_bsp_isr);
    // AP1 main at 0x7200: sti; loop: hlt; cmp [0x9200],100; jb loop; cli; jmp $
    uint8_t ipi_ap_main[]={
        0xfb,                               // sti
        0xf4,                               // hlt
        0x83,0x3c,0x25,0x00,0x92,0x00,0x00,100, // cmp dword [0x9200],100
        0x72,0xf5,                          // jb hlt
        0xfa,                               // cli
        0xeb,0xfe,                          // jmp $
    };
    // BSP main at 0x7300: sti; ecx=0; loop: send IPI 0x40 to AP1; inc ecx; wait: cmp [0x9208],ecx; jne wait; cmp ecx,100; jb loop; cli; jmp $
    uint8_t ipi_bsp_main[]={
        0xfb,                               // sti
        0x31,0xc9,                          // xor ecx,ecx
        0xbf,0x00,0x00,0xe0,0xfe,           // mov edi,0xfee00000
        // loop (off 8):
        0xc7,0x87,0x10,0x03,0x00,0x00,0x00,0x00,0x00,0x01, // dest=1
        0xc7,0x87,0x00,0x03,0x00,0x00,0x40,0x40,0x00,0x00, // IPI vec=0x40
        0xff,0xc1,                          // inc ecx
        // wait (off 30):
        0x39,0x0c,0x25,0x08,0x92,0x00,0x00, // cmp [0x9208],ecx
        0x75,0xf7,                          // jne wait
        0x83,0xf9,100,                      // cmp ecx,100
        0x72,0xdc,                          // jb loop (-36 -> off 8)
        0xfa,                               // cli
        0xeb,0xfe,                          // jmp $
    };
    memcpy(sram+0x7200,ipi_ap_main,sizeof ipi_ap_main);
    memcpy(sram+0x7300,ipi_bsp_main,sizeof ipi_bsp_main);
    t0.cpu.idt=t1.cpu.idt=0x1900;
    t0.cpu.idt_limit=t1.cpu.idt_limit=0x4ff;
    t0.cpu.frame.gpr[4]=0xa000;
    t1.cpu.frame.gpr[4]=0xb000;
    t0.cpu.frame.rip=0x7300; t0.stop_rip=0x7300+sizeof(ipi_bsp_main)-2;
    t1.cpu.frame.rip=0x7200; t1.stop_rip=0x7200+sizeof(ipi_ap_main)-2;
    assert(pthread_create(&th1,NULL,smp_vcpu_thread,&t1)==0);
    smp_vcpu_thread(&t0);
    pthread_join(th1,NULL);
    uint32_t ap_ipis=0, bsp_ipis=0;
    memcpy(&ap_ipis,sram+0x9200,4);
    memcpy(&bsp_ipis,sram+0x9208,4);
    assert(ap_ipis==100 && bsp_ipis==100);

    printf("PASS SMP dual-vCPU suite (INIT/SIPI real-mode->64-bit, 100k LOCK/XCHG atomics, 50k TSO MP litmus, 100 IPI+HLT round-trips)\n");
    x86_smp_destroy(&smp);
    free(sram);
}

#ifdef PT_X86_HVF
typedef struct {
    X86DBT *dbt;
    X86System cpu;
    X86Memory mem;
    uint64_t end;
    bool late;
} SMPCodeArg;

static void *smp_code_thread(void *opaque)
{
    SMPCodeArg *a=opaque;
    uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    while (a->cpu.frame.rip!=a->end) {
        if (!x86_dbt_dispatch(a->dbt,&a->mem,&a->cpu,4096,NULL)) {
            X86Step st=x86_dbt_precise_step(a->dbt,&a->mem,&a->cpu);
            assert(st.status==STEP_OK);
        }
        if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start>UINT64_C(60000000000)) { a->late=true; break; }
    }
    return NULL;
}

// Two processors take turns changing one instruction of a chain of functions
// that both call, before and after the change. The one that waits keeps
// counting on the pages the functions are on. Each starts the chain on a page
// of its own, which the other one writes to. The program checks each sum.
// With remap, each page has two versions, and half of the changes are to the
// page table that selects one.
static void smp_changing_code(bool remap)
{
    enum { FRAMES=6, OWN=FRAMES, ALL=FRAMES+2, TURNS=6000, TABLES=0x10000, MAIN=0x20000, SYNC=0x21000, STACK=0x22000,
           CODE=0x30000, LISTS=0x100000, ENTRY=48 };
    const uint64_t VA=0x400000, MAIN_VA=VA+0x10000, SYNC_VA=VA+0x11000, STACK_VA=VA+0x12000,
                   WINDOW=VA+0x20000, LIST_VA=0x600000;
    const size_t ram_size=2u<<20;
    uint8_t *ram=mmap(NULL,ram_size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    assert(ram!=MAP_FAILED);
    uint64_t *t=(uint64_t *)(ram+TABLES);
    t[0]=(TABLES+0x1000) | 0x27;
    t[512]=(TABLES+0x2000) | 0x27;
    t[1024+2]=(TABLES+0x3000) | 0x27;
    t[1024+3]=(TABLES+0x4000) | 0x27;
    for (unsigned k=0;k<ALL;k++) t[1536+k]=(CODE+k*0x1000) | 0x25;
    for (unsigned k=0;k<2*ALL;k++) t[1536+32+k]=(CODE+k*0x1000) | 0x67;
    t[1536+48]=(TABLES+0x3000) | 0x67;
    t[1536+16]=MAIN | 0x25;
    t[1536+17]=SYNC | 0x67;
    t[1536+18]=STACK | 0x67;
    for (unsigned k=0;k<256;k++) t[2048+k]=(LISTS+k*0x1000) | 0x67;
    uint32_t versions[2][ALL][2];
    unsigned shown[ALL]={0};
    uint64_t sum=0;
    for (unsigned at=0;at<2*ALL;at++) {
        unsigned version=at/ALL, k=at%ALL;
        uint32_t (*values)[2]=versions[version];
        // add rax,imm; jmp +0x40.  +0x40: add rax,imm; jmp the next page, or return
        const uint8_t a[]={0x48,0x05,0,0,0,0, 0xe9,0x35,0,0,0};
        const uint8_t b[]={0x48,0x05,0,0,0,0, 0xe9,0xb5,0x0f,0,0};
        uint8_t *f=ram+CODE+at*0x1000;
        memcpy(f,a,sizeof a); memcpy(f+0x40,b,sizeof b);
        if (k==FRAMES-1) f[0x46]=0xc3;
        if (k>=OWN) { // jmp page 0
            int32_t to=-(int32_t)(k*0x1000+0x4b);
            memcpy(f+0x47,&to,4);
        }
        for (unsigned j=0;j<2;j++) {
            values[k][j]=1+at*2+j;
            if (at<OWN) sum+=values[k][j];
            memcpy(f+2+j*0x40,&values[k][j],4);
        }
    }
    static const uint8_t program[]={
        0x4c,0x8b,0x46,0x10,                        // mov r8,[rsi+16]
        0x49,0xff,0x00, 0x49,0xff,0xc5,             // inc qword [r8]; inc r13
        0x3b,0x3b, 0x75,0xf6,                       // cmp edi,[rbx]; jne the inc
        0x53, 0x31,0xc0, 0x0f,0xa2, 0x5b,           // push rbx; xor eax,eax; cpuid; pop rbx
        0x31,0xc0, 0xff,0x54,0x24,0x08,             // xor eax,eax; call [rsp+8]
        0x48,0x2b,0x46,0x18, 0x49,0x09,0xc6,        // sub rax,[rsi+24]; or r14,rax
        0x4c,0x8b,0x0e, 0x44,0x8b,0x56,0x08,        // mov r9,[rsi]; mov r10d,[rsi+8]
        0x45,0x89,0x11, 0xeb,0x00,                  // mov [r9],r10d; jmp next
        0x31,0xc0, 0xff,0x54,0x24,0x08,             // xor eax,eax; call [rsp+8]
        0x48,0x2b,0x46,0x20, 0x49,0x09,0xc6,        // sub rax,[rsi+32]; or r14,rax
        0x8d,0x57,0x01, 0x89,0x13,                  // lea edx,[rdi+1]; mov [rbx],edx
        0x83,0xc7,0x02, 0x48,0x83,0xc6,ENTRY,       // add edi,2; add rsi,48
        0x41,0xff,0xcf, 0x75,0xb5, 0xeb,0xfe};      // dec r15d; jne start; jmp here
    memcpy(ram+MAIN,program,sizeof program);
    unsigned random=getenv("SEED") ? (unsigned)atoi(getenv("SEED")) : 11;
#define NEXT(n) ((random=random*1103515245u+12345u,(random>>16)%(n)))
    unsigned used=1+NEXT(FRAMES); // few pages collide more often
    for (unsigned n=0;n<2*TURNS;n++) {
        unsigned cpu=n&1, k=NEXT(3) ? NEXT(used) : OWN+NEXT(2), j=NEXT(2);
        unsigned version=remap ? NEXT(2) : 0;
        uint32_t (*values)[2]=versions[version];
        uint64_t e[6]={WINDOW+(version*ALL+k)*0x1000+2+j*0x40,1+NEXT(1000),WINDOW+0x800+cpu*64,0,0,0};
#define FIRST (versions[shown[OWN+cpu]][OWN+cpu][0]+versions[shown[OWN+cpu]][OWN+cpu][1])
        e[2]+=(NEXT(2) ? NEXT(used) : OWN+!cpu)*0x1000;
        e[3]=sum+FIRST;
        if (remap && NEXT(2)) {
            const uint32_t *from=versions[shown[k]][k], *to=versions[shown[k]^=1][k];
            if (k<OWN) sum+=(uint64_t)to[0]+to[1]-from[0]-from[1];
            e[0]=VA+0x30000+k*8;
            e[1]=(CODE+(shown[k]*ALL+k)*0x1000) | 0x25;
        } else {
            if (k<OWN && version==shown[k]) sum+=e[1]-values[k][j];
            values[k][j]=(uint32_t)e[1];
        }
        e[4]=sum+FIRST;
#undef FIRST
        memcpy(ram+LISTS+cpu*0x80000+(n>>1)*ENTRY,e,sizeof e);
    }
#undef NEXT
    const char *old=getenv("PT_XNU_SMP_HVF");
    char saved[16]="";
    if (old) snprintf(saved,sizeof saved,"%s",old);
    setenv("PT_XNU_SMP_HVF","1",1);
    X86SMP smp;
    assert(x86_smp_init(&smp,2,ram_size));
    SMPCodeArg a[2]={0};
    pthread_t threads[2];
    uint64_t t0=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    for (unsigned i=0;i<2;i++) {
        a[i].dbt=x86_dbt_create();
        assert(a[i].dbt);
        x86_dbt_set_coherent(a[i].dbt,true);
        a[i].mem=(X86Memory){.ram=ram,.size=ram_size,.cr3=TABLES};
        a[i].cpu=cpu();
        a[i].cpu.code64=true;
        a[i].cpu.segment[1]=0x2b;
        a[i].cpu.segment[2]=0x23;
        a[i].cpu.mxcsr=0x1f80;
        a[i].cpu.svr=0x1ff;
        a[i].cpu.apic_id=i;
        a[i].cpu.smp=&smp;
        a[i].cpu.frame.rip=MAIN_VA;
        a[i].cpu.frame.gpr[3]=SYNC_VA;
        a[i].cpu.frame.gpr[4]=STACK_VA+0x400+i*0x400;
        a[i].cpu.frame.gpr[6]=LIST_VA+i*0x80000;
        a[i].cpu.frame.gpr[7]=i;
        a[i].cpu.frame.gpr[13]=a[i].cpu.frame.gpr[14]=0;
        a[i].cpu.frame.gpr[15]=TURNS;
        uint64_t first=VA+(OWN+i)*0x1000;
        memcpy(ram+STACK+0x400+i*0x400+8,&first,8);
        a[i].end=MAIN_VA+sizeof program-2;
    }
    for (unsigned i=0;i<2;i++) assert(!pthread_create(&threads[i],NULL,smp_code_thread,&a[i]));
    uint64_t reclaims=0, entries=0, st[11], mapped=0, tables=0;
    for (unsigned i=0;i<2;i++) {
        pthread_join(threads[i],NULL);
        if (x86_dbt_hvf_smp_stats(a[i].dbt,st)) { reclaims+=st[9]; entries+=st[1]; }
        else assert(!"the hypervisor path did not run");
        uint64_t v[16];
        x86_dbt_page_stats(a[i].dbt,v);
        mapped+=v[12];
        tables+=v[13];
    }
    for (unsigned i=0;i<2;i++) {
        uint64_t counted=0;
        for (unsigned k=0;k<ALL;k++) counted+=*(uint64_t *)(ram+CODE+k*0x1000+0x800+i*64);
        if (a[i].late || a[i].cpu.frame.gpr[14] || counted!=a[i].cpu.frame.gpr[13])
            fprintf(stderr,"cpu %u: late %d, wrong sums %#llx, counted %llu of %llu, turn %u, left %llu\n",i,a[i].late,
                    (unsigned long long)a[i].cpu.frame.gpr[14],(unsigned long long)counted,
                    (unsigned long long)a[i].cpu.frame.gpr[13],*(uint32_t *)(ram+SYNC),
                    (unsigned long long)a[i].cpu.frame.gpr[15]);
        assert(!a[i].late && !a[i].cpu.frame.gpr[14] && counted==a[i].cpu.frame.gpr[13]);
    }
    printf("PASS HVF code changed%s by either of two processors (%u changes, %u pages; %llu single mappings, %llu whole tables, %llu entries, %llu pages given back, %.0f ms)\n",
           remap ? " or remapped" : "",2*TURNS,used,(unsigned long long)mapped,(unsigned long long)tables,(unsigned long long)entries,(unsigned long long)reclaims,
           (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-t0)/1e6);
    for (unsigned i=0;i<2;i++) x86_dbt_destroy(a[i].dbt);
    x86_smp_destroy(&smp);
    if (saved[0]) setenv("PT_XNU_SMP_HVF",saved,1); else unsetenv("PT_XNU_SMP_HVF");
    munmap(ram,ram_size);
    cases++;
}
#endif

int main(void)
{
    setup();
    jit=x86_dbt_create();
    assert(jit);
#ifdef PT_DBT_TEST_ROLLOVER
    rollover();
    x86_dbt_destroy(jit);
    return 0;
#endif
    high_register_runs();
    arithmetic();
    memory();
    vectors();
    strings();
    string_comparisons();
    // Isolate single-instruction random decoder tests from block length.
    x86_dbt_destroy(jit);
    jit=x86_dbt_create();
    assert(jit);
    memset(watch,1,sizeof watch);
    decoder();
    x86_dbt_destroy(jit);
    jit=x86_dbt_create();
    assert(jit);
    memset(watch,0,sizeof watch);
    hot_ops();
    retry_hot_ops();
    protection();
    branches();
    page_reuse();
    changed_pages();
    displaced_pages();
    checksum_reads();
    slice_reuse();
    exchange_and_shift();
    scalar_moves_and_time();
    flush_modes();
    carry_chains();
    cross_page_code();
    device_moves();
    control_writes();
    syscall_transitions();
    packed_conversions();
    protected_bootstrap();
    state_transitions();
    fx_transfers();
    descriptor_and_shadow();
    fault_delivery();
    guarded_paths();
    stack_transfers();
    fast_x87_paths();
    round_vectors();
    integer_store_boundaries();
    variable_shifts();
    float_conversions();
    packed_math();
    fp_branch_flags();
    packed_retries();
    narrow_and_flags();
    integer_vectors();
    division_other_widths();
    word_averages();
    graphics_vectors();
    mmx_vectors();
    division32();
    absolute_moves();
    comparison_guards();
    scalar_arithmetic();
    address_widths();
    indexed_transfers();
    scalar_chains();
    setup();
    // Permanent trace point outside the first pair of instructions.
    x86_dbt_destroy(jit);
    jit=x86_dbt_create();
    assert(jit);
    retire_watch();
    x86_dbt_destroy(jit);
    jit=x86_dbt_create();
    assert(jit);
    long_block_reuse();
    block_reuse();
    watch[0x4004]=1;
    store_loops();
    guards();
    setup();
    X86System loop=cpu();
    loop.frame.rip=0x4004;
    install((uint8_t[]){0,0,0,0,0x90,0xeb,0xfd},7);
    compare_budget(loop,2,40);
    assert(x86_dbt_stats(jit).invalidated);
    x86_dbt_destroy(jit);
#ifdef PT_X86_HVF
    hvf_compat32_paths();
    hvf_user64_paths();
    hvf_shared_code();
    hvf_remade_code();
    hvf_changing_code(1);
    hvf_changing_code(2);
    hvf_changing_code(5);
    smp_changing_code(false); smp_changing_code(true);
#endif
    ordered_scalar_runs();
    ordered_mixed_access();
    integer_memory_runs();
    smp_dual_vcpu_paths();
    precise_step_paths();
    printf("PASS %u ARM64 differential cases and dispatch guards\n",cases);
}
