// SPDX-License-Identifier: GPL-2.0-or-later
#include "xnu-image.h"
#include "snow-idle.h"
#include "snow-efi-layout.h"
#include <assert.h>
#include <math.h>
#include <sys/mman.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t pages[32][512];
static X86Memory mem;
static X86System s;

static void setup(const uint8_t *code, size_t n)
{
    memset(pages, 0, sizeof(pages));
    for (unsigned i = 0; i < 3; i++) pages[i][0] = (i+1)*4096 + 3;
    for (unsigned i = 0; i < 32; i++) pages[3][i] = i*4096 + 3;
    mem = (X86Memory){ .ram = (uint8_t *)pages, .size = sizeof(pages) };
    memcpy(pages[4], code, n);
    s = (X86System){ .frame = { .rip = 0x4000, .rflags = 2, .gpr = {[4]=0x9000} },
                     .cr0 = 0x80010011, .cr4 = 32, .efer = 0xd00,
                     .segment = {0,8,16}, .code64 = true };
}

static void advance(unsigned count)
{
    while (count--) assert(x86_system_step(&mem, &s).status == STEP_OK);
}

static void double_shift_words(void)
{
    // 32-bit Snow Leopard process: SHRD AX,DI,8 then MOVZX EAX,AX.
    const uint8_t bytes[]={0x66,0x0f,0xac,0xf8,0x08,0x0f,0xb7,0xc0};
    setup(bytes,sizeof bytes);
    s.code64=false;
    s.frame.gpr[0]=0xdec012ab;
    s.frame.gpr[7]=0x457f;
    advance(1);
    assert(s.frame.rip==0x4005 && s.frame.gpr[0]==0xdec07f12 && s.frame.gpr[7]==0x457f);
    assert((s.frame.rflags&0xc5)==5);
    advance(1);
    assert(s.frame.gpr[0]==0x7f12);
    const uint8_t left[]={0x66,0x0f,0xa5,0xd0};
    for (unsigned count=0;count<=16;count++) {
        setup(left,sizeof left);
        s.frame.gpr[0]=0x123456788001ull;
        s.frame.gpr[1]=count+32;
        s.frame.gpr[2]=0x7654;
        s.frame.rflags=0x8d7;
        advance(1);
        assert(s.frame.gpr[0]==(0x123456780000ull | ((0x80017654u<<count)>>16)));
        if (!count) assert(s.frame.rflags==0x8d7);
        if (count==1) assert((s.frame.rflags&0x801)==0x801);
    }
}

static void transition(void)
{
    static const uint8_t code[] = {
        0xb8,32,0,0,0, 0x0f,0x22,0xe0, // CR4.PAE
        0xb9,0x80,0,0,0xc0, 0xb8,0,9,0,0, 0x0f,0x30, // EFER
        0xb8,0x11,0,1,0x80, 0x0f,0x22,0xc0, // CR0.PG + WP
        0x6a,8, 0x68,0x40,0x40,0,0, 0xcb
    };
    setup(code, sizeof(code));
    s.cr4 = s.efer = s.segment[1] = 0;
    s.cr0 = 0x11;
    s.code64 = false;
    s.gdt = 0x6000;
    s.gdt_limit = 15;
    pages[6][1] = UINT64_C(0x00af9a000000ffff);
    advance(7);
    assert(!s.code64 && s.efer == 0xd00);
    advance(3);
    assert(s.code64 && s.segment[1] == 8 && s.frame.rip == 0x4040);
    assert(s.frame.gpr[4] == 0x9000 && (pages[6][1] & (1ull << 40)));
}

static void operands(void)
{
    static const uint8_t code[] = {
        0xc7,5,0xf6,0x0f,0,0, 9,0,0,0, // mov dword [rip+4086],9
        0xf0,0x0f,0xc1,0x04,0x8b, // lock xadd [rbx+4*rcx],eax
        0x0f,0xc8, 0x48,0xf7,0xf9 // bswap eax, idiv rcx
    };
    setup(code, sizeof(code));
    s.frame.gpr[0] = 4;
    s.frame.gpr[3] = 0x4ffc;
    s.frame.gpr[1] = 1;
    advance(1);
    assert(pages[5][0] == 9);
    pages[3][5] &= ~2ull;
    X86Step step = x86_system_step(&mem, &s);
    assert(step.status == STEP_PAGE_FAULT && step.error == 3 && step.address == 0x5000);
    assert(s.frame.rip == 0x400a && s.frame.gpr[0] == 4 && pages[5][0] == 9);
    pages[3][5] |= 2;
    advance(2);
    assert(pages[5][0] == 13 && s.frame.gpr[0] == 0x09000000);
    s.frame.gpr[0] = 0;
    s.frame.gpr[1] = UINT64_MAX;
    s.frame.gpr[2] = 1ull << 63;
    assert(x86_system_step(&mem, &s).status == STEP_UNSUPPORTED);
}

// POP to memory: the kernel's context restore uses pop 0x40(%rcx).
// Every page a step resolves for writing appears in the step's write log.
static void write_log(void)
{
    static const uint8_t code[] = {
        0x48,0x89,0x01,       // mov [rcx],rax
        0x50,                 // push rax
        0x48,0x8b,0x01,       // mov rax,[rcx]
        0x48,0x89,0x02,       // mov [rdx],rax   (crosses a page)
        0x89,0x03,0x90,       // mov [rbx],eax; nop
        0x48,0x89,0x01,       // mov [rcx],rax   (log not armed)
    };
    static const struct { unsigned count; uint64_t pfn[2]; } want[] = {
        {1,{5,0}}, {1,{8,0}}, {0,{0,0}}, {2,{5,6}}, {1,{7,0}}, {0,{0,0}},
    };
    setup(code, sizeof(code));
    s.frame.gpr[1] = 0x5000;
    s.frame.gpr[2] = 0x5ffc;
    s.frame.gpr[3] = 0x7000;
    s.frame.gpr[4] = 0x9000;
    const uint64_t *pfn;
    unsigned count;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        x86_step_writes_begin();
        advance(1);
        assert(x86_step_writes_end(&pfn, &count) && count == want[i].count);
        for (unsigned k = 0; k < count; k++) assert(pfn[k] == want[i].pfn[k]);
    }
    advance(1);
    assert(!x86_step_writes_end(&pfn, &count) && count == 0);
}

static void pop_memory(void)
{
    static const uint8_t code[] = { 0x8f,0x41,0x40, 0x8f,0x00, 0x8f,0xc3 }; // pop [rcx+0x40]; pop [rax]; pop rbx
    setup(code, sizeof(code));
    pages[9][0] = 0x1122334455667788ull;
    pages[9][1] = 0x99aabbccddeeff00ull;
    pages[9][2] = 0x0123456789abcdefull;
    s.frame.gpr[1] = 0x5000;
    s.frame.gpr[0] = 0x6000;
    advance(1);
    assert(pages[5][8] == 0x1122334455667788ull && s.frame.gpr[4] == 0x9008 && s.frame.rip == 0x4003);
    pages[3][6] &= ~2ull; // a read-only destination: fault with the stack pointer unchanged
    X86Step step = x86_system_step(&mem, &s);
    assert(step.status == STEP_PAGE_FAULT && step.address == 0x6000 && s.frame.gpr[4] == 0x9008 && s.frame.rip == 0x4003);
    pages[3][6] |= 2;
    advance(1);
    assert(pages[6][0] == 0x99aabbccddeeff00ull && s.frame.gpr[4] == 0x9010 && s.frame.rip == 0x4005);
    step = x86_system_step(&mem, &s);
    assert(step.status == STEP_OK && s.frame.gpr[3] == 0x0123456789abcdefull && s.frame.gpr[4] == 0x9018);
    static const uint8_t stack[] = { 0x8f,0x84,0x24,0x10,0,0,0, 0x66,0xff,0x73,2 }; // pop [rsp+0x10]; push word [rbx+2]
    setup(stack, sizeof(stack));
    pages[9][0] = 0x1122334455667788ull;
    s.frame.gpr[3] = 0x9018;
    advance(1);
    assert(pages[9][3] == 0x1122334455667788ull && s.frame.gpr[4] == 0x9008); // addressed from the new stack pointer
    advance(1);
    assert(s.frame.gpr[4] == 0x9006 && ((uint16_t *)pages[9])[3] == 0x5566);
}

static void gate(unsigned vector)
{
    s.idt = 0x6000;
    s.idt_limit = 4095;
    pages[6][vector*2] = UINT64_C(0x00008e0000087000);
}

static void restart(void)
{
    static const uint8_t code[] = {0xf3,0xa4}; // rep movsb
    static const uint8_t handler[] = {0x48,0x83,0xc4,8, 0x48,0xcf};
    setup(code, sizeof(code));
    memcpy(pages[7], handler, sizeof(handler));
    gate(14);
    pages[3][11] = 0;
    pages[5][0] = 0xcdab;
    s.frame.gpr[1] = 2;
    s.frame.gpr[6] = 0x5000;
    s.frame.gpr[7] = 0xafff;
    advance(1);
    assert(mem.ram[0xafff] == 0xab && s.frame.rip == 0x4000);
    advance(1);
    assert(s.page_faults == 1 && s.cr2 == 0xb000 && s.frame.rip == 0x7000);
    assert(s.frame.gpr[6] == 0x5001 && s.frame.gpr[1] == 1);
    assert(pages[8][506] == 2 && pages[8][507] == 0x4000);
    pages[3][11] = 0xb003;
    advance(2);
    assert(s.frame.rip == 0x4000 && s.frame.gpr[4] == 0x9000);
    advance(1);
    assert(s.frame.rip == 0x4002 && !s.frame.gpr[1] && mem.ram[0xb000] == 0xcd);
}

static bool narrow_access(X86Bus *bus, X86Memory *m, uint64_t pa, unsigned n,
                          uint64_t *v, bool store)
{
    assert(m==&mem && pa==0xf8200009 && n==1);
    if (store) {
        assert((*v&255)==0x5a);
        bus->rtc.index[0]=1;
    } else {
        assert(bus->rtc.index[0]==1);
        *v=0x42;
    }
    return true;
}

static void narrow_pci(void)
{
    static const uint8_t code[]={0x88,0x16,0x8a,0x06}; // mov [rsi],dl; mov al,[rsi]
    X86Bus bus={.mmio=narrow_access};
    setup(code,sizeof code);
    s.bus=&bus;
    pages[3][10]=0xf820001b;
    s.frame.gpr[6]=0xa009;
    s.frame.gpr[2]=0x5a;
    advance(2);
    assert(s.frame.gpr[0]==0x42 && (pages[3][10]&64));
    setup(code,sizeof code);
    bus.rtc.index[0]=0;
    s.bus=&bus;
    pages[3][10]=0xf8200019;
    s.frame.gpr[6]=0xa009;
    assert(x86_system_step(&mem,&s).status!=STEP_OK && !bus.rtc.index[0]);
}

static void timer(void)
{
    static const uint8_t code[] = {0xfb,0x90,0x90}; // sti; nop; nop
    static const uint8_t handler[] = {0x89,0x03, 0x48,0xcf}; // EOI; iretq
    setup(code, sizeof(code));
    memcpy(pages[7], handler, sizeof(handler));
    gate(0xde);
    pages[3][10] = 0xfee0001b;
    assert(x86_walk(&mem, 0xa020, X86_READ, false).status == X86_FALLBACK);
    assert(x86_device_walk(&mem, 0xa020, X86_READ).physical == 0xfee00020);
    assert(x86_device_walk(&mem, 0xa021, X86_READ).status == X86_FALLBACK);
    assert(x86_device_walk(&mem, 0x4000, X86_WRITE).status == X86_FALLBACK);
    assert(x86_device_walk(&mem, 0xa020, X86_FETCH).status == X86_FALLBACK);
    s.frame.gpr[3] = 0xa0b0;
    s.svr = 0x1ff;
    s.lvt[0] = 0xde;
    s.deadline = 1;
    advance(2);
    assert(!s.interrupts && s.pending == 0xde && s.frame.rip == 0x4002);
    advance(1);
    assert(s.interrupts == 1 && s.in_service == 0xde && !(s.frame.rflags & 512));
    assert(s.frame.rip == 0x7000 && pages[8][507] == 0x4002);
    advance(2);
    assert(s.frame.rip == 0x4002 && s.frame.gpr[4] == 0x9000);
    assert(!s.in_service && !s.pending && (s.frame.rflags & 512));
}

static void high_precision_timer(void)
{
    static const uint8_t code[] = {
        0x48,0x8b,3,                    // capabilities
        0x48,0x89,0x83,8,1,0,0,        // comparator 0
        0x89,0x8b,0,1,0,0,             // enable timer and route to IRQ 11
        0x89,0x53,16,                  // start main counter
        0xfb,0xf4                       // sti; hlt
    };
    setup(code, sizeof(code));
    pages[3][10] = 0xfed00013;
    s.frame.gpr[3] = 0xa000;
    s.frame.gpr[1] = (11 << 9) | 4;
    s.frame.gpr[2] = 1;
    s.svr = 0x1ff;
    s.routes[22] = 0x50;
    gate(0x50);
    advance(1);
    assert(s.frame.gpr[0] == ((UINT64_C(100000000) << 32) | PT_HPET_ID));
    s.frame.gpr[0] = 5;
    advance(3);
    assert(s.hpet_accesses == 4 && s.hpet_match[0] == 5);
    assert(s.hpet_enabled && s.hpet_epoch == 3);
    advance(2);
    assert(s.ticks == 1003 && s.frame.rip == 0x4000 + sizeof(code));
    advance(1);
    assert(s.interrupts == 1 && s.in_service == 0x50 && s.hpet_fired[0]);
    assert(s.frame.rip == 0x7000);

    // Legacy replacement redirects timer zero to IRQ 0.
    setup(code, sizeof(code));
    pages[3][10] = 0xfed00013;
    s.frame.gpr[3] = 0xa000;
    s.frame.gpr[1] = (11 << 9) | 6;
    s.frame.gpr[2] = 3;
    s.svr = 0x1ff;
    s.routes[4] = 0x8051; // IRQ 0 maps to GSI 2
    gate(0x51);
    advance(1);
    s.frame.gpr[0] = 7;
    advance(6);
    assert(s.hpet_legacy && s.hpet_status == 1 && s.in_service == 0x51);
    const uint8_t ack[] = {0x89,0x53,0x20};
    memcpy(pages[7], ack, sizeof(ack));
    advance(1);
    assert(!s.hpet_status);
}

static void idle_clock(void)
{
    // Count deadlines under 5 ms polling jitter and after a long pause.
    uint64_t due=0;
    unsigned frames=0;
    for (uint64_t now=0;now<1000000000;now+=5000000) {
        if (now<due) continue;
        due=snow_next_present(due,now);
        assert(due>now);
        frames++;
    }
    assert(frames==60 && due==60ull*16666667);
    assert(snow_next_present(due,3000000000ull)==3016666667ull);
    puts("PASS rolling 60 Hz viewer deadlines and pause recovery");
    SnowIdleClock pace={0};
    assert(!snow_idle_delay(&pace,0,10000000));
    assert(snow_idle_delay(&pace,2000000,10100000)==900000);
    // A late scheduler wake is deducted from the next wait.
    assert(snow_idle_delay(&pace,4000000,11200000)==800000);
    assert(!snow_idle_delay(&pace,6000000,23000000)); // 10 ms behind
    assert(!snow_idle_delay(&pace,8000000,23000000)); // one frame of slack
    assert(snow_idle_delay(&pace,10000000,23000000)==900000);
    for (uint64_t i=0;i<178;i++)
        assert(snow_idle_delay(&pace,12000000+2000000*i,24000000+950000*i)==850000);
    assert(snow_idle_delay(&pace,368000000,193000000)==1000000);
    assert(!snow_idle_delay(&pace,370000000,500000000)); // host pause
    assert(snow_idle_delay(&pace,372000000,500000000)==1000000);
    assert(!snow_idle_delay(&pace,450000000,501000000)); // active burst
    assert(!snow_idle_delay(&pace,0,502000000)); // reset
    assert(snow_idle_delay(&pace,5000000,502000000)==1000000);
    puts("PASS single-CPU idle pacing, late wake, stall and reset");
}

static void idle_wait(void)
{
    static const uint8_t code[] = {
        0x0f,1,0xc8, 0x89,3, 0x0f,1,0xc9, // monitor; alias store; mwait
        0x0f,1,0xc8, 0x0f,1,0xc9, 0xfb,0x90 // masked wait; sti; nop
    };
    setup(code, sizeof(code));
    gate(0xde);
    pages[3][10] = 0x5003;
    s.frame.gpr[0] = 0x5008;
    s.frame.gpr[3] = 0xa030;
    s.svr = 0x1ff;
    s.lvt[0] = 0xde;
    s.deadline = 1000;
    advance(1);
    assert(s.monitor_armed && s.monitored_line == 0x5000);
    advance(2);
    assert(!s.monitor_armed && !s.idle_waits && s.ticks == 3);
    advance(1);
    assert(x86_system_step(&mem, &s).status == STEP_UNSUPPORTED);
    assert(s.monitor_armed && s.ticks == 4);
    s.frame.gpr[1] = 1;
    advance(1);
    assert(s.idle_waits == 1 && s.ticks == 1000 && !s.monitor_armed);
    advance(2);
    assert(!s.interrupts && s.pending == 0xde);
    advance(1);
    assert(s.interrupts == 1 && s.frame.rip == 0x7000);

    static const uint8_t halt[] = {0xfb,0xf4};
    setup(halt, sizeof(halt));
    gate(0xde);
    s.svr = 0x1ff;
    s.lvt[0] = 0xde;
    s.deadline = 500;
    s.idle_quantum = 100; // HLT cannot return early
    advance(3);
    assert(s.ticks == 501 && s.interrupts == 1 && pages[8][507] == 0x4002);

    // A masked MWAIT returns to device service before a distant timer.
    setup(code+8, sizeof(code)-8);
    s.frame.gpr[0]=0x5008;
    s.frame.gpr[1]=0;
    s.svr=0x1ff;
    s.lvt[0]=0xde;
    s.deadline=20000000;
    s.idle_quantum=2000000;
    advance(1);
    s.frame.gpr[1]=1;
    advance(1);
    assert(s.idle_waits==1 && s.ticks==2000001 && !s.pending);
}

static void platform(void)
{
    static const uint8_t code[] = {
        0x66,0xef, 0x66,0xed, 0xed, // PM enable write + read, read timer
        0x89,3, 0x8b,0x43,16, // IOREGSEL, IOWIN
        0x89,3, 0x89,0x4b,16, 0x8b,0x43,16
    };
    setup(code, sizeof(code));
    s.frame.gpr[2] = 0x402;
    s.frame.gpr[0] = 0x123;
    advance(1);
    s.frame.gpr[0] = 0;
    advance(1);
    assert(s.frame.gpr[0] == 0x123);
    s.frame.gpr[2] = 0x408;
    s.ticks = 2000000000;
    advance(1);
    assert(s.frame.gpr[0] == 3579545);
    pages[3][10] = 0xfec00013;
    s.frame.gpr[3] = 0xa000;
    s.frame.gpr[0] = 1;
    advance(2);
    assert(s.frame.gpr[0] == 0x170011);
    s.frame.gpr[0] = 16;
    s.frame.gpr[1] = 0x10042;
    advance(3);
    assert(s.frame.gpr[0] == 0x10042);
}

static void virtual_cpu(void)
{
    static const uint8_t code[] = {0x0f,0xa2, 0x0f,0xa2, 0xf3,0x90, 0xfe,0xc1};
    setup(code, sizeof(code));
    s.frame.gpr[0] = 1;
    advance(1);
    assert(s.frame.gpr[1] & (1u << 31));
    s.frame.gpr[0] = 0x40000000;
    advance(1);
    assert(s.frame.gpr[0] == 0x40000000 && s.frame.gpr[3] == 0x6c6f7450);
    s.frame.rflags |= 1;
    s.frame.gpr[1] = 0x11ff;
    advance(2);
    assert(s.frame.gpr[1] == 0x1100 && (s.frame.rflags & 65) == 65);
}

static void boundaries(void)
{
    static const uint8_t code[] = {0xcd,0xff};
    setup(code, sizeof(code));
    gate(255);
    advance(1);
    assert(s.frame.rip == 0x7000 && pages[8][507] == 0x4002);
    assert(!s.interrupts && !s.in_service);

    setup(code, sizeof(code));
    s.frame.rip = 0x4fff;
    mem.ram[0x4fff] = 0xb8;
    pages[3][5] = 0;
    X86Step fault = x86_system_step(&mem, &s);
    assert(fault.status == STEP_PAGE_FAULT && fault.address == 0x5000);
    assert(s.frame.rip == 0x4fff && !s.frame.gpr[0]);
    pages[3][5] = 0xc003;
    pages[12][0] = 0x1234;
    advance(1);
    assert(s.frame.gpr[0] == 0x1234 && s.frame.rip == 0x5004);
    pages[3][5] |= 16;
    assert(x86_walk(&mem, 0x5000, X86_READ, false).status == X86_FALLBACK);
    assert(x86_firmware_read(&mem, 0x5000).physical == 0xc000);
    pages[3][5] = 0xfee00013;
    assert(x86_firmware_read(&mem, 0x5000).status == X86_FALLBACK);
}

static void put(uint8_t *buf, uint64_t value, size_t n)
{
    memcpy(buf, &value, n);
}

static void check_cpu_aml(const uint8_t *ram, unsigned cpus)
{
    uint32_t dsdt, hpet, length;
    memcpy(&dsdt,ram+0xe0400+40,4);
    memcpy(&hpet,ram+0xe0100+44,4);
    assert(dsdt==0xe0600 && hpet==0xe0900 && !memcmp(ram+hpet,"HPET",4));
    memcpy(&length,ram+dsdt+4,4);
    assert(length>=36+cpus*56 && length<=hpet-dsdt);
    unsigned sum=0;
    for (unsigned i=0;i<length;i++) sum+=ram[dsdt+i];
    assert(!(sum&255));
    const uint8_t *p=ram+dsdt+36;
    for (unsigned c=0;c<cpus;c++,p+=56) {
        assert(p[0]==0x10 && p[1]==55 && !memcmp(p+2,"\\_PR_",5));
        assert(p[7]==0x5b && p[8]==0x83 && p[9]==47);
        assert(!memcmp(p+10,"CPU",3) && p[13]=='0'+c && p[14]==c);
        assert(p[20]==8 && !memcmp(p+21,"_CST",4));
        assert(p[25]==0x12 && p[26]==30 && p[27]==2 && p[28]==1);
        assert(p[29]==0x12 && p[30]==26 && p[31]==4);
        assert(p[32]==0x11 && p[33]==20 && p[35]==17);
        assert(p[36]==0x82 && p[37]==12 && p[39]==0x7f && p[51]==0x79 && p[53]==1);
    }
    assert(!memcmp(p+3,"_SB_",4));
}

#ifdef PT_SNOW_EFI
// Exercise the actual x86-64 service image and EFI calling convention.
// AppleEFINVRAM can answer a guest nvram read entirely from its own cache.
static uint64_t efi_call(X86Memory *m, unsigned slot, uint64_t a, uint64_t b,
                         uint64_t c, uint64_t d, uint64_t e)
{
    X86System cpu={.frame={.rflags=2,.gpr={[1]=a,[2]=b,[4]=0x8fc8,[8]=c,[9]=d}},
                   .cr0=0x80010011,.cr4=32,.efer=0xd00,.segment={0,8,16},.code64=true};
    memcpy(&cpu.frame.rip,m->ram+X86_EFI_DATA+128+24+slot*8,8);
    put(m->ram+0x8fc8,0x5000,8); // return address, then 32 bytes of shadow space
    put(m->ram+0x8ff0,e,8);
    for (unsigned step=0;step<20000;step++) {
        if (cpu.frame.rip==0x5000) {
            assert(cpu.frame.gpr[4]==0x8fd0);
            return cpu.frame.gpr[0];
        }
        assert(x86_system_step(m,&cpu).status==STEP_OK);
    }
    assert(0 && "EFI service failed to return");
    return 0;
}

static void exercise_efi(uint8_t *ram)
{
    // Map low test buffers and the kernel's high alias of the EFI pages.
    X86Memory m={.ram=ram,.size=0x100000};
    memset(ram,0,0xa000);
    put(ram,0x1003,8);
    put(ram+511*8,0x1003,8);
    put(ram+4096,0x2003,8);
    put(ram+8192,0x3003,8);
    for (unsigned i=0;i<X86_EFI_END/4096;i++) {
        unsigned flags=i<X86_EFI_DATA/4096 ? 3 : i==X86_EFI_CODE/4096 ? 0x11 : 0x13;
        put(ram+0x3000+8*i,4096*i+flags,8);
    }
    enum { NAME=0x9000, GUID=0x9100, ATTR=0x9200, SIZE=0x9300, DATA=0x9400 };
    ram[NAME]='T'; ram[GUID]=42; ram[DATA]=123;
    assert(efi_call(&m,8,NAME,GUID,7,1,DATA)==0);
    ram[NAME]=ram[GUID]=ram[DATA]=0;
    ram[SIZE]=64;
    assert(efi_call(&m,7,SIZE,NAME,GUID,0,0)==0);
    assert(ram[NAME]=='T' && ram[GUID]==42 && ram[SIZE]==4);
    assert(efi_call(&m,6,NAME,GUID,ATTR,SIZE,DATA)==0);
    assert(ram[ATTR]==7 && ram[SIZE]==1 && ram[DATA]==123);
    assert(efi_call(&m,8,NAME,GUID,0,0,0)==0);
    assert(efi_call(&m,6,NAME,GUID,ATTR,SIZE,DATA)==UINT64_C(0x800000000000000e));
    puts("PASS x86-64 EFI SetVariable, GetNextVariableName, GetVariable and deletion");
}

static void check_runtime(const uint8_t *ram, const uint8_t *guid)
{
    const uint8_t *args=ram+XNU_ARGS,*st=ram+X86_EFI_DATA,*rt=st+128;
    uint32_t addr,len;
    memcpy(&addr,args+0x444,4);
    assert(addr==X86_EFI_DATA && args[0x448]==64);
    assert(!memcmp(st,"IBI SYST",8) && !memcmp(rt,"RUNTSERV",8));
    uint64_t ptr;
    memcpy(&ptr,st+88,8);
    assert(ptr==XNU_BASE+X86_EFI_DATA+128);
    for (unsigned i=0;i<11;i++) {
        memcpy(&ptr,rt+24+i*8,8);
        assert(ptr>=XNU_BASE+X86_EFI_CODE && ptr<XNU_BASE+X86_EFI_END);
    }
    memcpy(&addr,args+0x404,4);
    memcpy(&len,args+0x408,4);
    uint64_t end=0;
    for (unsigned i=0;i<len;i+=40) {
        const uint8_t *e=ram+addr+i;
        uint64_t pa,pages;
        memcpy(&pa,e+8,8);
        memcpy(&pages,e+24,8);
        assert(end==pa && pages);
        end=pa+(pages<<12);
        if (pa==X86_EFI_DATA) assert(e[0]==6 && e[39]==128 && end==X86_EFI_CODE);
        if (pa==X86_EFI_CODE) assert(e[0]==5 && e[39]==128 && end==X86_EFI_END);
    }
    memcpy(&addr,args+0x42c,4);
    memcpy(&len,args+0x430,4);
    assert(addr+len<=X86_EFI_DATA && ram[addr+4]==2);
    bool found=false;
    for (unsigned i=0;i+52<=len;i++)
        if (!memcmp(ram+addr+i,"system-id",10) && !memcmp(ram+addr+i+36,guid,16)) found=true;
    assert(found);
    puts("PASS native EFI data/code pages, runtime entry points and stable system-id");
}
#endif

static void images(void)
{
    uint8_t fat[32 + 320] = {0xca,0xfe,0xba,0xbe, 0,0,0,1, 1,0,0,7};
    fat[19] = 32;
    fat[22] = 1;
    fat[23] = 64;
    uint8_t *image = fat + 32, *seg = image + 32, *thread = seg + 72;
    put(image, 0xfeedfacf, 4);
    put(image+4, 0x01000007, 4);
    image[12] = image[16] = 2;
    put(image+20, 256, 4);
    seg[0] = 0x19;
    seg[4] = 72;
    put(seg+24, XNU_BASE+0x200000, 8);
    put(seg+32, 4096, 8);
    put(seg+40, 288, 8);
    seg[48] = 1;
    seg[60] = 5;
    thread[0] = 5;
    thread[4] = 184;
    thread[8] = 4;
    thread[12] = 42;
    put(thread+144, XNU_BASE+0x200000, 8);
    image[288] = 0x90;
    X86Memory m = { .size = XNU_RAM, .ram = malloc(XNU_RAM) };
    assert(xnu_load(fat, sizeof(fat), NULL, 0, &m, &s, NULL));
    assert(s.frame.rip == 0x200000 && s.frame.gpr[0] == XNU_ARGS && !s.code64);
    assert(m.ram[0x200000] == 0x90 && !m.ram[0x200001]);
    check_cpu_aml(m.ram,1);
    assert(!memcmp(m.ram+0xe0000, "RSD PTR ", 8));
    for (unsigned i = 0; i < 10; ++i) {
        if (i == 5 || i == 7 || i == 8) continue; // FACS and DSDT continuation.
        uint8_t *table = m.ram + 0xe0000 + i*256;
        uint32_t length = 36;
        if (i) memcpy(&length, table+4, 4);
        assert(length >= 36 && length <= 256);
        unsigned sum = 0;
        for (unsigned j = 0; j < length; j++) sum += table[j];
        assert(!(sum & 255));
    }
    // SMBIOS: both checksums, and records that fill the table exactly.
    {
        const uint8_t *e=m.ram+0xf0000, *t;
        unsigned sum=0, inner=0, records=0;
        for (unsigned j=0;j<31;j++) { sum+=e[j]; if (j>=16) inner+=e[j]; }
        assert(!memcmp(e,"_SM_",4) && !memcmp(e+16,"_DMI_",5) && !(sum&255) && !(inner&255));
        uint32_t at;
        memcpy(&at,e+24,4);
        t=m.ram+at;
        const uint8_t *end=t+(e[22]|e[23]<<8);
        bool model=false;
        unsigned slots=0, mib=0;
        while (t<end) {
            // The memory modules, without which About This Mac crashes.
            if (t[0]==16) slots=t[13];
            if (t[0]==17) {
                assert(t[1]==27 && t[4]==2 && slots && t[16] && t[17] && t[23] && t[24] && t[26] && (t[21]|t[22]<<8)==667);
                slots--;
                mib+=t[12]|t[13]<<8;
            }
            const uint8_t *q=t+t[1];
            assert(t[1]>=4 && t[1]<=e[8] && t[2]==records);
            while (q[0] || q[1]) { model|=t[0]==1 && !strcmp((const char *)q,"PTOLEMY0,1"); q++; }
            if (t[0]==127) assert(q+2==end);
            t=q+2;
            records++;
        }
        assert(t==end && records==e[28] && model && !slots && mib==XNU_RAM>>20);
    }
    assert(!xnu_load(fat, sizeof(fat)-1, NULL, 0, &m, &s, NULL));
    assert(!xnu_load(image, 320, fat, sizeof(fat), &m, &s, NULL));
    assert(xnu_load(image, 320, NULL, 0, &m, &s, NULL));
    const uint8_t root_id[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    assert(xnu_load_root(image,320,NULL,0,&m,&s,NULL,root_id));
    uint32_t tree_at,tree_len;
    memcpy(&tree_at,m.ram+XNU_ARGS+0x42c,4);
    memcpy(&tree_len,m.ram+XNU_ARGS+0x430,4);
    assert(tree_len<4096 && tree_at+tree_len<=m.size);
    static const char match[]="<string>00010203-0405-0607-0809-0A0B0C0D0E0F</string>";
    bool found=false;
    for (unsigned j=0;j+sizeof match<=tree_len;j++)
        if (!memcmp(m.ram+tree_at+j,match,sizeof match-1)) found=true;
    assert(found && !strcmp((const char *)m.ram+XNU_ARGS+4,"-v"));
    if (getenv("PT_TEST_DESKTOP")) {
        X86Memory full={.size=XNU_DESKTOP_RAM,.ram=malloc(XNU_DESKTOP_RAM)};
        assert(xnu_load(image,320,NULL,0,&full,&s,NULL));
        assert(!strcmp((const char *)full.ram+XNU_ARGS+4,"-v rd=disk0s2"));
#if defined(PT_NATIVE_PROBE) || defined(PT_SNOW_BRIDGE)
        xnu_probe_media=true;
        assert(xnu_load(image,320,NULL,0,&full,&s,NULL));
        assert(!strcmp((const char *)full.ram+XNU_ARGS+4,"-v rd=disk1s2"));
        assert(xnu_load_root(image,320,NULL,0,&full,&s,NULL,root_id));
        assert(!strcmp((const char *)full.ram+XNU_ARGS+4,"-v"));
        xnu_probe_media=false;
#endif
        // 2 and 4 GiB: memory continues after the display copy up to the
        // device window, and a 4 GiB machine has its second half from 4 GiB.
        for (unsigned gb=2;gb<=4;gb+=2) {
            X86Memory big={.size=xnu_ram_bytes(gb)};
            big.ram=mmap(NULL,big.size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
            assert(big.ram!=MAP_FAILED && xnu_ram_valid(big.size) && xnu_ram_guest(big.size)==(uint64_t)gb<<30);
            if (gb==4)
                assert(!mprotect(big.ram+X86_DEVICE_BASE,X86_DEVICE_END-X86_DEVICE_BASE,PROT_NONE));
            big.ram[X86_DEVICE_BASE-1]=big.ram[big.size-1]=0x55;
            assert(xnu_load(image,320,NULL,0,&big,&s,NULL));
            assert(!big.ram[X86_DEVICE_BASE-1] && !big.ram[big.size-1]);
            uint32_t at,bytes;
            memcpy(&at,big.ram+XNU_ARGS+0x404,4);
            memcpy(&bytes,big.ram+XNU_ARGS+0x408,4);
            assert(bytes==40*(gb==4 ? 7u : 6u));
            uint64_t start,pages,usable=0;
            for (unsigned i=0;i<bytes/40;i++) {
                uint32_t type;
                memcpy(&type,big.ram+at+40*i,4);
                memcpy(&start,big.ram+at+40*i+8,8);
                memcpy(&pages,big.ram+at+40*i+24,8);
                if (type!=7) continue;
                usable+=pages<<12;
                for (uint64_t pa=start;pa<start+(pages<<12);pa+=pages<<11)
                    assert(x86_is_ram(&big,pa) && !x86_is_video(&big,pa));
                assert(x86_is_ram(&big,start+(pages<<12)-1));
            }
            // Everything but page zero, the boot tables up to 1 MiB and the display copy.
            assert(usable==((uint64_t)gb<<30)-X86_VIDEO_SIZE-0x100000+XNU_ARGS-0x1000);
            assert(start==(gb==4 ? X86_DEVICE_END : (uint64_t)XNU_DESKTOP_RAM));
            assert(!x86_is_ram(&big,X86_DEVICE_BASE) && !x86_is_ram(&big,X86_DEVICE_END-1) && !x86_is_ram(&big,big.size));
            assert(x86_is_ram(&big,X86_DEVICE_END)==(gb==4) && x86_is_video(&big,X86_VIDEO_BASE));
            munmap(big.ram,big.size);
        }
        assert(!xnu_ram_valid((size_t)3<<30) && xnu_ram_bytes(1)==XNU_DESKTOP_RAM);
        puts("PASS 2 and 4 GiB memory maps: display copy and device window excluded, second half from 4 GiB");
        uint32_t base;
        memcpy(&base,full.ram+XNU_ARGS+0x414,4);
        assert(base==X86_VIDEO_BASE && full.ram[XNU_ARGS+0x428]==32);
        xnu_smp_ncpus=2;
        assert(xnu_load_root(image,320,NULL,0,&full,&s,NULL,root_id));
        xnu_smp_ncpus=1;
#ifdef PT_SNOW_EFI
        check_runtime(full.ram,root_id);
        exercise_efi(full.ram);
#endif
        uint8_t sample[64]={0};
        X86SMC smc={.local=sample};
        assert(xnu_attach_smc(&full,&s,&smc) && s.smc==&smc);
        assert(!xnu_attach_smc(&full,&s,&smc));
        check_cpu_aml(full.ram,2);
        puts("PASS per-CPU ACPI C1 descriptors, DSDT checksum and HPET after SMC attachment");
        free(full.ram);
    }
    thread[144] = 1; // entry in zero fill
    assert(!xnu_load(image, 320, NULL, 0, &m, &s, NULL));
    thread[144] = 0;
    put(seg+40, UINT64_MAX, 8);
    assert(!xnu_load(image, 320, NULL, 0, &m, &s, NULL));
    free(m.ram);
}

static void userspace(void)
{
    static const uint8_t code[] = {0x48,0xcf}; // IRETQ
    setup(code, sizeof(code));
    s.gdt = 0x6000;
    s.gdt_limit = 63;
    pages[6][1] = UINT64_C(0x00af9b000000ffff);
    pages[6][4] = UINT64_C(0x00cff3000000ffff);
    pages[6][5] = UINT64_C(0x00affb000000ffff);
    pages[6][6] = UINT64_C(0x00008b0070000067);
    s.tr = 48;
    uint64_t rsp0 = 0xc010; // #PF frame crosses the page boundary
    memcpy((char *)pages[7]+4, &rsp0, 8);
    uint64_t frame[] = {0x5000,43,0x202,0xb000,35};
    memcpy(pages[9], frame, sizeof(frame));
    for (int i=0; i<3; i++) pages[i][0] |= 4;
    pages[3][5] |= 4;
    static const uint8_t user[] = {0x0f,0x05,0xfa,0x48,0x8b,0x03};
    memcpy(pages[5], user, sizeof(user));
    s.star = (27ull << 48) | (8ull << 32);
    s.lstar = 0x4002;
    s.efer |= 1;
    s.sfmask = 512;
    memcpy((char *)pages[4]+2, "\x48\x0f\x07", 3);
    advance(1);
    assert(s.segment[1]==43 && s.segment[2]==35 && s.frame.rip==0x5000);
    advance(1);
    assert(s.segment[1]==8 && s.frame.rip==0x4002 && s.frame.gpr[1]==0x5002);
    assert(s.frame.gpr[11]==0x202 && s.frame.rflags==2);
    advance(1);
    assert(s.segment[1]==43 && s.frame.rip==0x5002 && s.frame.rflags==0x202);
    assert(x86_system_step(&mem,&s).status==STEP_UNSUPPORTED);
    assert(s.frame.rflags==0x202);
    s.frame.rip++;
    s.frame.gpr[3] = 0x6000;
    s.idt = 0xd000;
    s.idt_limit = 4095;
    pages[13][28] = UINT64_C(0x00008e0000084000);
    advance(1);
    assert(s.cr2==0x6000 && s.page_faults==1 && s.frame.gpr[4]==rsp0-48);
    assert(s.segment[1]==8 && s.segment[2]==0 && s.frame.rip==0x4000);
    assert(pages[11][508]==5 && pages[11][510]==43 && pages[12][0]==0xb000);
    s.frame.gpr[4]+=8;
    advance(1);
    assert(s.segment[1]==43 && s.frame.rip==0x5003 && s.frame.gpr[4]==0xb000);
    s.frame.rip=0x4000;
    advance(1);
    assert(s.cr2==0x4000 && s.page_faults==2 && pages[11][508]==21);
}

// A program that makes a mistake gets the processor's exception, and the
// machine goes on: undefined and privileged instructions, a breakpoint, a
// division by zero, an address that is none. TZCNT is an old BSF.
static void user_mistakes(void)
{
    static const struct { uint8_t code[5]; unsigned vector; bool error, after; } cases[] = {
        {{0x0f,0x0b},6,false,false},           // ud2
        {{0x0f,0xff},6,false,false},           // ud0
        {{0xc4,0xe2,0x78,0xf2,0xc1},6,false,false}, // andn: no BMI
        {{0xcc},3,false,true},                 // int3
        {{0xf7,0xf1},0,false,false},           // div ecx
        {{0xf7,0xf9},0,false,false},           // idiv ecx
        {{0xf6,0xf1},0,false,false},           // div cl
        {{0xf4},13,true,false},                // hlt
        {{0xfa},13,true,false},                // cli
        {{0x48,0x8b,0x03},13,true,false},      // mov rax,[rbx]
    };
    for (unsigned smp=0;smp<2;smp++) for (unsigned i=0;i<sizeof cases/sizeof *cases;i++) {
        setup((const uint8_t *)"",1);
        s.gdt=0x6000; s.gdt_limit=63;
        pages[6][1]=UINT64_C(0x00af9b000000ffff);
        pages[6][6]=UINT64_C(0x00008b0070000067);
        s.tr=48;
        uint64_t rsp0=0xc000;
        memcpy((char *)pages[7]+4,&rsp0,8);
        for (int n=0;n<3;n++) pages[n][0]|=4;
        pages[3][5]|=4;
        memcpy(pages[5],cases[i].code,5);
        s.idt=0xd000; s.idt_limit=4095;
        pages[13][cases[i].vector*2]=UINT64_C(0x0000ee0000084000);
        s.segment[1]=43; s.segment[2]=35;
        s.frame.rip=0x5000; s.frame.gpr[4]=0xb000;
        s.frame.gpr[3]=UINT64_C(0x8000000000000000);
        static X86SMP both;
        if (smp) {
            memset(&both,0,sizeof both);
            assert(x86_smp_init(&both,2,sizeof pages));
            s.smp=&both;
        }
        advance(1);
        unsigned top=512-(cases[i].error ? 6 : 5);
        assert(s.segment[1]==8 && s.frame.rip==0x4000 && s.frame.gpr[4]==0xb000+top*8);
        if (cases[i].error) assert(pages[11][top]==0);
        assert(pages[11][507]==(cases[i].after ? 0x5001 : 0x5000) && pages[11][508]==43 && pages[11][510]==0xb000);
        assert(s.page_faults==0 && s.cr2==0);
        s.smp=NULL;
        if (smp) x86_smp_destroy(&both);
    }
    static const uint8_t scan[]={0xf3,0x0f,0xbc,0xc1, 0xf3,0x0f,0xbd,0xd1};
    setup(scan,sizeof scan);
    s.frame.gpr[1]=0x00800100;
    advance(2);
    assert(s.frame.gpr[0]==8 && s.frame.gpr[2]==23 && s.frame.rip==0x4008);
}

// Instructions compilers rarely emit. The results are a processor's.
static void uncommon_instructions(void)
{
    struct { uint8_t code[8]; uint64_t ax,cx,flags; uint64_t ax_after,cx_after,flags_after; bool legacy; } t[]={
        {{0xd0,0xd0},0x81,0,3, 0x03,0,0x803,false},          // rcl al,1
        {{0xc1,0xd8,4},0x12345678,0,3, 0x11234567,0,3,false},   // rcr eax,4
        {{0xd3,0xd8},UINT64_C(0x1122334455667788),32,2, 0x55667788,32,2,false}, // rcr eax,cl by zero
        {{0xd3,0xe0},UINT64_C(0x1122334455667788),32,2, 0x55667788,32,2,false}, // shl eax,cl by zero
        {{0xd2,0xe0},0x1ff,8,2, 0x100,8,0x47,false},            // shl al,8
        {{0xd2,0xf8},0x180,9,2, 0x1ff,9,0x87,false},            // sar al,9
        {{0x9f},0x1234,0,0x8d7, 0xd734,0,0x8d7,false},          // lahf
        {{0x9e},0xd700,0,0x802, 0xd700,0,0x8d7,false},          // sahf
        {{0xf5},0,0,3, 0,0,2,false},{{0xf8},0,0,3, 0,0,2,false},{{0xf9},0,0,2, 0,0,3,false},
        {{0x0f,0xc1,0xc8},5,7,2, 12,5,6,false},                 // xadd eax,ecx
        {{0x0f,0xb1,0xc9},7,7,2, 7,7,0x46,false},               // cmpxchg ecx,ecx
        {{0xe2,0},0,1,2, 0,0,2,false},{{0xe3,0},0,0,2, 0,0,2,false},
        {{0x0f,0xbb,0xc8},8,3,2, 0,3,3,false},                  // btc eax,ecx
        {{0x27},0x9a,0,2, 0x00,0,0x57,true},                    // daa
        {{0x2f},0x1b,0,0x12, 0x15,0,0x12,true},                 // das
        {{0x37},0x000b,0,2, 0x0101,0,0x13,true},                // aaa
        {{0xd4,10},0x0025,0,2, 0x0307,0,2,true},                // aam
        {{0xd5,10},0x0307,0,2, 0x0025,0,2,true},                // aad
    };
    for (unsigned i=0;i<sizeof t/sizeof *t;i++) {
        setup(t[i].code,8);
        if (t[i].legacy) { s.code64=false; s.segment[1]=27; for (int n=0;n<3;n++) pages[n][0]|=4; for (int n=4;n<16;n++) pages[3][n]|=4; }
        s.frame.gpr[0]=t[i].ax; s.frame.gpr[1]=t[i].cx; s.frame.rflags=t[i].flags;
        advance(1);
        uint64_t mask=i<6 ? 0x8c7 : 0xcd7;
        if (i==4 || i==5 || i==1) mask=0xc7;
        if (s.frame.gpr[0]!=t[i].ax_after || s.frame.gpr[1]!=t[i].cx_after || ((s.frame.rflags^t[i].flags_after)&mask))
            printf("uncommon %u: %#llx %#llx %#llx\n",i,(unsigned long long)s.frame.gpr[0],(unsigned long long)s.frame.gpr[1],(unsigned long long)s.frame.rflags);
        assert(s.frame.gpr[0]==t[i].ax_after && s.frame.gpr[1]==t[i].cx_after && !((s.frame.rflags^t[i].flags_after)&mask));
    }
    // rep lodsb; xlatb; enter 16,1; push ax; pop dx; lock not [rbx]; lock neg [rbx]
    static const uint8_t memory[]={0xf3,0xac, 0xd7, 0xc8,16,0,1, 0x66,0x50, 0x66,0x5a, 0xf0,0xf7,0x13, 0xf0,0xf7,0x1b};
    setup(memory,sizeof memory);
    memcpy(pages[5],"\x07\x08\x03",3);
    s.frame.gpr[1]=3; s.frame.gpr[6]=0x5000; s.frame.gpr[3]=0x5000; s.frame.gpr[5]=0x1234;
    advance(3);
    assert((s.frame.gpr[0]&255)==3 && s.frame.gpr[6]==0x5003 && !s.frame.gpr[1] && s.frame.rip==0x4002);
    advance(1);
    assert((s.frame.gpr[0]&255)==0);
    advance(1);
    assert(s.frame.gpr[5]==0x8ff8 && s.frame.gpr[4]==0x8ff0-16 && pages[8][511]==0x1234 && pages[8][510]==0x8ff8);
    s.frame.gpr[0]=0xabcd;
    advance(2);
    assert(s.frame.gpr[2]==0xabcd && s.frame.gpr[4]==0x8ff0-16);
    advance(2);
    assert((uint32_t)pages[5][0]==0x00030808);

    // x87: 1/0, 3/2, fcomp, fxam, fsincos, the state saved and restored
    static const uint8_t fp[]={
        0xd9,0xe8, 0xd9,0xee, 0xd8,0xf9, 0xde,0xf9, // fld1; fldz; fdivr st,st(1); fdivp: inf, then 1/inf
        0xd9,0xe5, 0xdd,0x7b,0x20, 0xdb,0xe2, 0xd9,0xe8, 0xd8,0xd9, 0xdd,0x7b,0x22, // fxam; fnstsw; fnclex; fld1; fcomp st(1); fnstsw
        0xd9,0xfb, 0xdd,0x33, 0xdd,0x23, 0xd9,0xf4 // fsincos; fnsave; frstor; fxtract
    };
    setup(fp,sizeof fp);
    s.fpu_initialized=true; s.fcw=0x37f; s.cr4|=512;
    s.frame.gpr[3]=0x5000;
    advance(3);
    assert(s.st[6][8]==0xff && s.st[6][9]==0x7f && (s.fsw&4)); // infinity, zero divide
    advance(1);
    assert(s.ftw==0x80 && !memcmp(s.st[7],"\0\0\0\0\0\0\0\0\0",10));
    advance(2);
    assert((((uint16_t *)pages[5])[16]&0x4700)==0x4000); // a zero
    advance(4);
    assert(!(s.fsw&0x4500) && !(s.fsw&0x7f) && s.ftw==0x80);  // 1 > 0
    advance(1);
    assert(s.ftw==0xc0 && s.st[6][9]==0x3f && s.st[6][8]==0xff);
    advance(1);
    assert(!s.ftw && ((uint16_t *)pages[5])[4]==0x4fff);
    advance(1);
    assert(s.ftw==0xc0 && ((s.fsw>>11)&7)==6 && s.st[6][9]==0x3f);
    advance(1);
    assert(s.ftw==0xe0 && s.st[5][9]==0x3f && s.st[5][8]==0xff && !s.st[6][9]); // 1.0 = 1.0 * 2^0

    static const uint8_t mmx[]={0x0f,0x38,0x00,0xc1, 0xf2,0x0f,0xd6,0xd1, 0x66,0x0f,0x2a,0xd9, 0x0f,0xf7,0xc2};
    setup(mmx,sizeof mmx);
    s.fpu_initialized=true; s.cr4|=512;
    memcpy(s.st[0],"\x10\x11\x12\x13\x14\x15\x16\x17",8);
    memcpy(s.st[1],"\x07\x80\x05\x04\x03\x02\x01\x00",8);
    memset(s.xmm[1],0x80,8);
    s.frame.gpr[7]=0x5003;
    advance(1); // pshufb mm0,mm1
    assert(!memcmp(s.st[0],"\x17\x00\x15\x14\x13\x12\x11\x10",8));
    advance(1); // movdq2q mm2,xmm1
    assert(!memcmp(s.st[2],s.xmm[1],8));
    advance(1); // cvtpi2pd xmm3,mm1
    double two[2];
    memcpy(two,s.xmm[3],16);
    assert(two[0]==(double)0x04058007 && two[1]==(double)0x00010203);
    advance(1); // maskmovq mm0,mm2
    assert(!memcmp((uint8_t *)pages[5]+3,s.st[0],8));
}

static void calendar(void)
{
    static const uint8_t code[] = {
        0xe6,0x70, 0xe4,0x71, 0xe6,0x72, 0xe6,0x73, 0xe4,0x73,
        0x66,0x69,0xc0,0xfb,0, 0x66,0x6b,0xc0,0xff
    };
    setup(code, sizeof(code));
    X86Bus bus = { .rtc = { .epoch = 946684800 } };
    s.bus = &bus;
    s.frame.gpr[0] = 0x80 | 0x32;
    advance(2);
    assert(s.frame.gpr[0]==0x20);
    s.frame.gpr[0]=12;
    advance(1);
    s.frame.gpr[0]=1;
    advance(1);
    s.frame.gpr[0]=0;
    advance(1);
    assert(s.frame.gpr[0]==1 && bus.rtc.cmos[140]==1);
    advance(1);
    assert(s.frame.gpr[0]==251 && !(s.frame.rflags&0x801));
    advance(1);
    assert(s.frame.gpr[0]==(uint16_t)-251);
}

static void saturated_words(void)
{
    // Exact PSUBSW / PADDSW pair first encountered during ATI startup.
    static const uint8_t code[]={0x66,0x0f,0xe9,0xcc,0x66,0x0f,0xed,0xd4};
    const int16_t input[]={32767,-32768,32766,-32767,1,-1,0,0};
    const int16_t operand[]={-1,1,2,-2,32767,-32768,0,3};
    const int16_t sub[]={32767,-32768,32764,-32765,-32766,32767,0,-3};
    const int16_t add[]={32766,-32767,32767,-32768,32767,-32768,0,3};
    setup(code,sizeof code);
    s.cr4|=512;
    memcpy(s.xmm[1],input,16);
    memcpy(s.xmm[2],input,16);
    memcpy(s.xmm[4],operand,16);
    advance(2);
    assert(!memcmp(s.xmm[1],sub,16) && !memcmp(s.xmm[2],add,16));
    assert(s.frame.rflags==2);
}

static void user_vectors(void)
{
    static const uint8_t flush[]={0x0f,0xae,0x38,0x0f,0xae,0x38};
    setup(flush,sizeof flush);
    s.cr0 |= 8;
    s.frame.gpr[0]=0x5fff;
    pages[5][511]=123;
    advance(1);
    assert(pages[5][511]==123 && s.frame.rip==0x4003);
    s.frame.gpr[0]=0x6000;
    pages[3][6]=0;
    X86Step miss=x86_system_step(&mem,&s);
    assert(miss.status==STEP_PAGE_FAULT && miss.address==0x6000 && s.frame.rip==0x4003);

    static const uint8_t code[] = {
        0xf3,0x0f,0x6f,0x07,     // movdqu xmm0,[rdi]
        0x66,0x0f,0xef,0xc9,     // pxor xmm1,xmm1
        0x66,0x0f,0x74,0xc8,     // pcmpeqb xmm1,xmm0
        0x66,0x0f,0xd7,0xc1,     // pmovmskb eax,xmm1
        0xf3,0x0f,0x7f,0x0f,     // movdqu [rdi],xmm1
        0x0f,0xae,0x03,           // fxsave [rbx]
        0x66,0x0f,0xef,0xc0,
        0x0f,0xae,0x0b,           // fxrstor [rbx]
        0xf2,0x48,0x0f,0x2a,0xc0,
        0xf2,0x0f,0x59,0xc0,
        0xf2,0x48,0x0f,0x2c,0xc0
    };
    setup(code,sizeof(code));
    s.cr4 |= 512;
    s.mxcsr = 0x1f80;
    s.fcw = 0x37f;
    s.fpu_initialized = true;
    s.frame.gpr[7] = 0x5ff8;
    s.frame.gpr[3] = 0x7f00;
    pages[5][511] = 0xffffffffffffffffull;
    advance(4);
    assert(s.frame.gpr[0]==0xff00);
    pages[3][6] &= ~2ull;
    X86Step fault = x86_system_step(&mem,&s);
    assert(fault.status==STEP_PAGE_FAULT && fault.address==0x6000);
    assert(pages[5][511]==UINT64_MAX && pages[6][0]==0);
    pages[3][6] |= 2;
    advance(1);
    assert(pages[5][511]==0 && pages[6][0]==UINT64_MAX);
    advance(2);
    assert(s.xmm[0][0]==0);
    advance(1);
    assert(s.xmm[0][0]==255 && s.xmm[0][8]==0);
    advance(3);
    assert(s.frame.gpr[0]==0xff00ull*0xff00);
}

static void compositor_instructions(void)
{
    static const uint8_t code[]={
        0x66,0x0f,0x6b,0xc1,     // packssdw xmm0,xmm1
        0x66,0x0f,0xc5,0xc0,2,   // pextrw eax,xmm0,2
        0x66,0x0f,0xf5,0xc0,     // pmaddwd xmm0,xmm0
        0xf2,0x0f,0x7c,0xd3,     // haddps xmm2,xmm3
        0x0f,0x53,0xe2,          // rcpps xmm4,xmm2
        0x66,0x0f,0xf4,0xed,     // pmuludq xmm5,xmm5
        0xf2,0x0f,0x12,0xf5,     // movddup xmm6,xmm5
        0xf2,0x0f,0x70,0xf6,0xb1,// pshuflw xmm6,xmm6,0xb1
        0x66,0x0f,0xd2,0xf7,     // psrld xmm6,xmm7
        0x0f,0x5b,0xc9           // cvtdq2ps xmm1,xmm1
    };
    setup(code,sizeof(code));
    s.cr4|=512;
    s.mxcsr=0xbfe1;
    int32_t a[]={-32769,-32768,32768,32767}, b[]={3,-4,16777217,0};
    float f[]={3,5,7,9},g[]={1,3,2,0};
    uint32_t u[]={3,0,0xffffffff,0};
    memcpy(s.xmm[0],a,16); memcpy(s.xmm[1],b,16);
    memcpy(s.xmm[2],f,16); memcpy(s.xmm[3],g,16);
    memcpy(s.xmm[5],u,16); s.xmm[7][0]=1;
    advance(10);
    assert(s.frame.gpr[0]==32767);
    int32_t product[]={INT32_MIN,2*32767*32767,25,32767*32767};
    float reciprocal[]={0.125f,0.0625f,0.25f,0.5f}, down=16777216.0f;
    uint64_t square[]={9,0xfffffffe00000001ull}, result[]={9<<15,4};
    assert(!memcmp(s.xmm[0],product,16) && !memcmp(s.xmm[1]+8,&down,4));
    assert(!memcmp(s.xmm[4],reciprocal,16) && !memcmp(s.xmm[5],square,16));
    assert(!memcmp(s.xmm[6],result,16));
}

static void graphics_instructions(void)
{
    static const uint8_t math[]={
        0xf6,0xe9,                         // imul cl
        0xf3,0x0f,0x5b,0xc8,              // cvttps2dq xmm1,xmm0
        0x66,0x0f,0xfe,0xca,              // paddd xmm1,xmm2
        0x66,0x0f,0x62,0xca,              // punpckldq xmm1,xmm2
        0x66,0x0f,0x73,0xd1,1,            // psrlq xmm1,1
        0x66,0x0f,0x66,0xca,              // pcmpgtd xmm1,xmm2
        0x0f,0x50,0xd1,                   // movmskps edx,xmm1
        0x66,0x0f,0xc2,0xdb,0,            // cmpeqpd xmm3,xmm3
        0x66,0x0f,0x50,0xcb,              // movmskpd ecx,xmm3
        0x0f,0x18,0x0b                     // prefetcht0 [rbx]
    };
    setup(math,sizeof(math));
    s.cr4|=512;
    s.mxcsr=0x1f80;
    s.frame.gpr[0]=0xaaaa0003;
    s.frame.gpr[1]=0xfe;
    s.frame.gpr[3]=0x10000000; // Unmapped
    float f[]={7.9f,-8.6f,0x1p32f,0.25f};
    int32_t packed[]={2,4,6,8};
    memcpy(s.xmm[0],f,16);
    memcpy(s.xmm[2],packed,16);
    advance(2);
    assert(s.frame.gpr[0]==0xaaaafffa && !(s.frame.rflags & 0x801));
    int32_t convert[]={7,-8,INT32_MIN,0};
    assert(!memcmp(s.xmm[1],convert,16) && (s.mxcsr&1));
    advance(3);
    uint32_t shift[]={4,1,0x7ffffffe,2};
    assert(!memcmp(s.xmm[1],shift,16));
    advance(5);
    assert(s.frame.gpr[2]==5 && s.frame.gpr[1]==3);
}

static void directed_rounding(void)
{
    static const uint8_t code[]={0xf2,0x0f,0x58,0xc1,0xf2,0x0f,0x58,0xd1};
    setup(code,sizeof(code));
    s.cr4|=512;
    s.mxcsr=0x5f80;
    double x=1.,y=0x1p-53;
    memcpy(s.xmm[0],&x,8);
    memcpy(s.xmm[1],&y,8);
    memcpy(s.xmm[2],&x,8);
    advance(1);
    double up;
    memcpy(&up,s.xmm[0],8);
    assert(up==0x1.0000000000001p0 && (s.mxcsr&32));
    s.mxcsr=0x1f80;
    advance(1);
    assert(!memcmp(&x,s.xmm[2],8));
}

static void sse41_round(void)
{
    static const uint8_t code[]={
        0x66,0x0f,0x3a,0x0a,0xc0,1, // ROUNDSS in Halo
        0x66,0x0f,0x3a,0x08,0xc1,8, // ROUNDPS nearest, suppress PE
        0x66,0x0f,0x3a,0x09,0xca,4, // ROUNDPD via MXCSR
        0x66,0x0f,0x3a,0x0b,0x13,3  // ROUNDSD [ebx], truncate
    };
    setup(code,sizeof(code));
    s.code64=false;
    s.cr4|=512;
    s.mxcsr=0x5f80;
    float a[]={-1.25f,2.5f,3.5f,-0.125f};
    double b[]={-1.75,2.125};
    memcpy(s.xmm[0],a,16);
    memcpy(s.xmm[1],a,16);
    memcpy(s.xmm[2],b,16);
    advance(1);
    a[0]=-2;
    assert(!memcmp(s.xmm[0],a,16) && (s.mxcsr&32));
    s.mxcsr&=~32;
    advance(1);
    float c[]={-1,2,4,-0.0f};
    assert(!memcmp(s.xmm[0],c,16) && !(s.mxcsr&32));
    advance(1);
    double e[]={-1,3};
    assert(!memcmp(s.xmm[1],e,16) && (s.mxcsr&32));
    s.frame.gpr[3]=0x5ff8;
    memcpy(&pages[5][511],b,8);
    pages[3][6]=0;
    advance(1);
    b[0]=-1;
    assert(!memcmp(s.xmm[2],b,16));
    setup(code,sizeof(code));
    s.cr4|=512;
    s.mxcsr=0x1f80;
    uint32_t nan=0x7f800123;
    memcpy(s.xmm[0],&nan,4);
    advance(1);
    memcpy(&nan,s.xmm[0],4);
    assert(nan==0x7fc00123 && (s.mxcsr&1));
}

// SSSE3 and SSE4.1, as CPUID offers them: one instruction of each kind.
static void sse41_integer(void)
{
    static const uint8_t code[]={
        0x66,0x0f,0x3a,0x17,0xe0,1,        // EXTRACTPS eax, xmm4, 1
        0x66,0x48,0x0f,0x3a,0x16,0xc9,1,   // PEXTRQ rcx, xmm1, 1
        0x66,0x0f,0x3a,0x22,0xd0,3,        // PINSRD xmm2, eax, 3
        0x66,0x0f,0x3a,0x21,0xc1,0x98,     // INSERTPS xmm0, xmm1: lane 2 to lane 1, clear lane 3
        0x66,0x0f,0x38,0x00,0xc1,          // PSHUFB xmm0, xmm1
        0x66,0x0f,0x38,0x40,0xd3,          // PMULLD xmm2, xmm3
        0x66,0x0f,0x38,0x31,0xee,          // PMOVZXBD xmm5, xmm6
        0x66,0x0f,0x38,0x23,0xee,          // PMOVSXWD xmm5, xmm6
        0x66,0x0f,0x38,0x14,0xd3,          // BLENDVPS xmm2, xmm3 by xmm0
        0x66,0x0f,0x38,0x17,0xc9,          // PTEST xmm1, xmm1
        0x66,0x0f,0x38,0x2b,0xd3,          // PACKUSDW xmm2, xmm3
        0x66,0x0f,0x3a,0x40,0xc1,0x71,     // DPPS xmm0, xmm1: three lanes into lane 0
        0x66,0x0f,0x3a,0x0e,0xc1,0xaa,     // PBLENDW xmm0, xmm1: odd words
        0x66,0x0f,0x38,0x39,0xd3,          // PMINSD xmm2, xmm3
        0x66,0x0f,0x38,0x3f,0xd3,          // PMAXUD xmm2, xmm3
        0x66,0x0f,0x38,0x0b,0xd3,          // PMULHRSW xmm2, xmm3
        0x66,0x0f,0x38,0x1e,0xd3,          // PABSD xmm2, xmm3
        0x66,0x0f,0xf6,0xd3                // PSADBW xmm2, xmm3 (SSE2)
    };
    setup(code,sizeof(code));
    s.cr4|=512;
    s.mxcsr=0x1f80;
    uint32_t four[]={0x11111111,0x22222222,0x33333333,0x44444444};
    memcpy(s.xmm[4],four,16);
    s.frame.gpr[0]=~UINT64_C(0);
    advance(1);
    assert(s.frame.gpr[0]==0x22222222);
    uint64_t two[]={0x0123456789abcdef,0xfedcba9876543210};
    memcpy(s.xmm[1],two,16);
    advance(1);
    assert(s.frame.gpr[1]==0xfedcba9876543210);
    memset(s.xmm[2],0,16);
    advance(1);
    uint32_t inserted[]={0,0,0,0x22222222};
    assert(!memcmp(s.xmm[2],inserted,16));
    memcpy(s.xmm[0],four,16);
    uint32_t other[]={1,2,3,4};
    memcpy(s.xmm[1],other,16);
    advance(1);
    uint32_t placed[]={0x11111111,3,0x33333333,0};
    assert(!memcmp(s.xmm[0],placed,16));
    uint8_t bytes[16],order[16],shuffled[16];
    for (int i=0;i<16;i++) { bytes[i]=(uint8_t)(0xa0+i); order[i]=(uint8_t)(i&1 ? 0x80 : 15-i); shuffled[i]=i&1 ? 0 : (uint8_t)(0xa0+15-i); }
    memcpy(s.xmm[0],bytes,16);
    memcpy(s.xmm[1],order,16);
    advance(1);
    assert(!memcmp(s.xmm[0],shuffled,16));
    int32_t x[]={3,-5,65536,0x7fffffff}, y[]={7,6,65536,2}, product[]={21,-30,0,-2};
    memcpy(s.xmm[2],x,16);
    memcpy(s.xmm[3],y,16);
    advance(1);
    assert(!memcmp(s.xmm[2],product,16));
    uint8_t narrow[16]={0x01,0xff,0x80,0x7f,0x00,0x90,0xff,0xff};
    memcpy(s.xmm[6],narrow,16);
    advance(1);
    uint32_t zero_extended[]={0x01,0xff,0x80,0x7f};
    assert(!memcmp(s.xmm[5],zero_extended,16));
    advance(1);
    uint32_t sign_extended[]={0xffffff01,0x00007f80,0xffff9000,0xffffffff};
    assert(!memcmp(s.xmm[5],sign_extended,16));
    uint32_t choose[]={0x80000000,0x7fffffff,0xffffffff,0}, chosen[]={7,-5,65536,0x7fffffff};
    memcpy(s.xmm[0],choose,16);
    memcpy(s.xmm[2],x,16);
    advance(1);
    assert(!memcmp(s.xmm[2],chosen,16));
    memset(s.xmm[1],0,16);
    s.frame.rflags=2|0x8d5;
    advance(1);
    assert((s.frame.rflags&0x8d5)==0x41); // nothing set: ZF and CF
    int32_t wide[]={-1,70000,65535,12}, more[]={0,1,0x10000,-70000};
    uint16_t packed[]={0,65535,65535,12,0,1,65535,0};
    memcpy(s.xmm[2],wide,16);
    memcpy(s.xmm[3],more,16);
    advance(1);
    assert(!memcmp(s.xmm[2],packed,16));
    float u[]={1,2,3,4}, v[]={5,6,7,8}, dot[]={38,0,0,0};
    memcpy(s.xmm[0],u,16);
    memcpy(s.xmm[1],v,16);
    advance(1);
    assert(!memcmp(s.xmm[0],dot,16));
    uint16_t even[]={0,1,2,3,4,5,6,7}, odd[]={10,11,12,13,14,15,16,17}, mixed[]={0,11,2,13,4,15,6,17};
    memcpy(s.xmm[0],even,16);
    memcpy(s.xmm[1],odd,16);
    advance(1);
    assert(!memcmp(s.xmm[0],mixed,16));
    int32_t p[]={-1,5,-9,0}, q[]={1,-5,-10,0}, least[]={-1,-5,-10,0};
    uint32_t most[]={0xffffffff,0xfffffffb,0xfffffff6,0};
    memcpy(s.xmm[2],p,16);
    memcpy(s.xmm[3],q,16);
    advance(1);
    assert(!memcmp(s.xmm[2],least,16));
    advance(1);
    assert(!memcmp(s.xmm[2],most,16));
    int16_t h[]={0x4000,-0x4000,0x7fff,-0x8000,1,3,100,0}, k[]={0x4000,0x4000,0x7fff,-0x8000,0x4000,0x4000,-0x2000,5};
    int16_t rounded[]={0x2000,-0x2000,0x7ffe,-0x8000,1,2,-25,0};
    memcpy(s.xmm[2],h,16);
    memcpy(s.xmm[3],k,16);
    advance(1);
    assert(!memcmp(s.xmm[2],rounded,16));
    memcpy(s.xmm[3],q,16);
    advance(1);
    uint32_t magnitude[]={1,5,10,0};
    assert(!memcmp(s.xmm[2],magnitude,16));
    uint8_t left[16]={1,2,3,4,5,6,7,8,255,0,255,0,255,0,255,0}, right[16]={8,7,6,5,4,3,2,1,0,255,0,255,0,255,0,255};
    uint64_t sums[]={32,2040};
    memcpy(s.xmm[2],left,16);
    memcpy(s.xmm[3],right,16);
    advance(1);
    assert(!memcmp(s.xmm[2],sums,16));
}

// MMX registers live in the x87 registers: using one fills the stack's
// tags, EMMS empties them.
static void mmx(void)
{
    static const uint8_t code[]={
        0x0f,0x6e,0xc0,        // MOVD mm0, eax
        0x0f,0x6f,0xc8,        // MOVQ mm1, mm0
        0x0f,0xfc,0xc8,        // PADDB mm1, mm0
        0x0f,0x73,0xf1,4,      // PSLLQ mm1, 4
        0x0f,0x7e,0xc9,        // MOVD ecx, mm1
        0x0f,0xe5,0xc8,        // PMULHW mm1, mm0
        0x0f,0x70,0xd0,0x1b,   // PSHUFW mm2, mm0, reversed
        0x0f,0x77              // EMMS
    };
    setup(code,sizeof(code));
    s.frame.gpr[0]=0x01020380;
    s.frame.gpr[1]=~UINT64_C(0);
    s.ftw=0;
    advance(5);
    assert(s.frame.gpr[1]==0x20406000 && s.ftw==0xff && !(s.fsw&0x3800));
    assert(s.st[0][8]==0xff && s.st[0][9]==0xff);
    advance(1);
    uint16_t high[4];
    memcpy(high,s.st[1],8);
    assert(high[0]==(uint16_t)((0x6000*0x0380)>>16) && high[1]==(uint16_t)((0x2040*0x0102)>>16) && !high[2]);
    advance(1);
    uint16_t turned[]={0,0,0x0102,0x0380};
    assert(!memcmp(s.st[2],turned,8));
    advance(1);
    assert(!s.ftw);
}

static void single_stores(void)
{
    static const uint8_t code[]={
        0xdb,0xe3,0xd9,0xe8,0xd9,0x13,0xd9,0x9b,0x26,0xfc,0x66,0x0c
    };
    setup(code,sizeof(code));
    s.code64=false;
    s.frame.gpr[3]=0x5000;
    advance(3);
    assert(pages[5][0]==0x3f800000 && s.ftw==128);
    s.frame.gpr[3]=(uint32_t)(0x5004u-0x0c66fc26u);
    pages[3][5]&=~2ull;
    uint16_t prior=s.fsw;
    assert(x86_system_step(&mem,&s).status==STEP_PAGE_FAULT);
    assert(s.ftw==128 && s.fsw==prior && s.frame.rip==0x4006);
    pages[3][5]|=2;
    advance(1);
    assert(!s.ftw && pages[5][0]==0x3f8000003f800000ull);

    static const struct { uint64_t mant; uint16_t exp,rc; uint32_t expected; } cases[]={
        {0x8000008000000000ull,16383,0,0x3f800000}, // tie
        {0x8000008000000001ull,16383,0,0x3f800001}, // sticky bit
        {0x8000008000000001ull,16383,3,0x3f800000},
        {0x8000000000000001ull,0xbfff,1,0xbf800001},
        {0x8000000000000000ull,16383-150,0,0},
        {0x8000000000000000ull,16383-150,2,1},
        {0x8000000000000000ull,16383+128,0,0x7f800000},
        {0x8000000000000000ull,16383+128,3,0x7f7fffff},
        {0,0x8000,0,0x80000000},
        {0xc000000000000000ull,32767,0,0x7fc00000}
    };
    for (unsigned i=0;i<sizeof cases/sizeof *cases;i++) {
        setup(code,sizeof(code));
        advance(2);
        s.frame.gpr[3]=0x5000;
        s.fcw|=cases[i].rc<<10;
        memcpy(s.st[7],&cases[i].mant,8);
        memcpy(s.st[7]+8,&cases[i].exp,2);
        advance(1);
        assert(pages[5][0]==cases[i].expected);
    }
}

static void extended_math(void)
{
    static const uint8_t code[]={
        0xdb,0xe3,0xd9,0xe8,0xdd,0x03,0xd9,0xf1, // init, 1 * log2(8)
        0xd9,0xe0,0xd9,0xe1,0xd8,0x43,8,         // abs(-3) + 0.75
        0xd9,0xc0,0xdb,0x4b,12,0xdb,0x5b,16,     // truncate, round
        0xd9,0xeb,0xd8,0xc8,0xdb,0x4b,20,        // truncate pi^2
        0xd9,0xee,0xd9,0xe8,0xdf,0xe9,0xdd,0xd8  // compare, pop both
    };
    setup(code,sizeof(code));
    s.frame.gpr[3]=0x5000;
    double a=8.;
    float b=0.75f;
    memcpy(pages[5],&a,8);
    memcpy(pages[5]+1,&b,4);
    advance(17);
    assert(pages[5][1]>>32==3 && pages[5][2]==(UINT64_C(9)<<32)+4);
    assert(!s.ftw && !(s.frame.rflags&0x45));

    static const uint8_t integer[]={
        0xdb,0xe3,0xd9,0xe8,0xda,0x03,0xde,0x4b,4,0xdb,0x5b,8
    };
    setup(integer,sizeof(integer));
    s.frame.gpr[3]=0x5000;
    pages[5][0]=(UINT64_C(7)<<32)|(uint32_t)-4;
    advance(5);
    assert((int32_t)pages[5][1]==-21 && !s.ftw);
}

static void packed_math(void)
{
    static const uint8_t code[]={
        0x0f,0xc6,0xc1,0x1b,  // shufps xmm0,xmm1,0x1b
        0x0f,0x59,0xc1,       // mulps xmm0,xmm1
        0x66,0x0f,0x58,0xd2   // addpd xmm2,xmm2
    };
    setup(code,sizeof(code));
    s.cr4 |= 512;
    s.mxcsr=0x1f80;
    float x[]={1,2,3,4}, y[]={5,6,7,8}, product[]={20,18,42,40};
    double z[]={1.25,-2}, sum[]={2.5,-4};
    memcpy(s.xmm[0],x,16);
    memcpy(s.xmm[1],y,16);
    memcpy(s.xmm[2],z,16);
    advance(3);
    assert(!memcmp(s.xmm[0],product,16) && !memcmp(s.xmm[2],sum,16));
}

static void rounding_modes(void)
{
    static const uint8_t code[] = {
        0x0f,0xae,0x13,           // ldmxcsr [rbx]
        0xf3,0x0f,0x2d,0xc1,      // cvtss2si eax,xmm1
        0xf2,0x48,0x0f,0x2d,0xd2, // cvtsd2si rdx,xmm2
        0xf3,0x0f,0x2c,0xf1       // cvttss2si esi,xmm1
    };
    for (unsigned i=0;i<4;i++) {
        setup(code,sizeof(code));
        s.cr4 |= 512;
        s.frame.gpr[3]=0x5000;
        pages[5][0]=0x1f80|(i<<13);
        float f=-3.5f;
        double d=2.5;
        memcpy(s.xmm[1],&f,4);
        memcpy(s.xmm[2],&d,8);
        advance(4);
        assert(s.frame.gpr[0]==(uint32_t)(i<2 ? -4 : -3));
        assert(s.frame.gpr[2]==(i==2 ? 3u : 2u));
        assert(s.frame.gpr[6]==(uint32_t)-3 && (s.mxcsr&32));
    }
}

static void floating_point(void)
{
    static const uint8_t code[] = {
        0xdb,0xe3, 0xdd,0x03, 0xdd,0x43,8, 0xd9,0xf8, 0xdd,0xd9,
        0xdb,0x7b,16, 0xdb,0x6b,16, 0xdd,0x5b,32,
        0xdf,0x6b,40, 0xdf,0x6b,48, 0xde,0xc9, 0xdd,0x4b,56
    };
    setup(code,sizeof(code));
    s.frame.gpr[3]=0x5000;
    double operands[]={2.0,9.25};
    memcpy(pages[5],operands,sizeof(operands));
    pages[5][5]=7;
    pages[5][6]=(uint64_t)-6;
    advance(8);
    double v;
    memcpy(&v,pages[5]+4,8);
    assert(v==1.25 && s.ftw==0);
    advance(4);
    assert(pages[5][7]==(uint64_t)-42 && s.ftw==0);
}

// FPREM outside ordinary operands: 0 mod 0 is a masked invalid operation
// (default NaN, IE set), and a finite value mod infinity is itself.
static void remainder_edges(void)
{
    static const uint8_t code[] = {
        0xdb,0xe3, 0xdd,0x03, 0xdd,0x43,8, 0xd9,0xf8, 0xdd,0x5b,16, 0xdd,0xd8,
        0xdd,0x43,24, 0xdd,0x43,32, 0xd9,0xf8, 0xdd,0x5b,40
    };
    setup(code,sizeof(code));
    s.frame.gpr[3]=0x5000;
    double operands[]={0.0,0.0,0.0,INFINITY,5.5};
    memcpy(pages[5],operands,sizeof(operands));
    advance(4);
    assert((s.fsw&0x4701)==1); // IE, reduction complete
    advance(2);
    double v;
    memcpy(&v,pages[5]+2,8);
    assert(isnan(v) && s.ftw==0);
    advance(4);
    memcpy(&v,pages[5]+5,8);
    assert(v==5.5 && !(s.fsw&0x4700));
    // FPREM1 against the C library's IEEE remainder, quotient bits included.
    static const double pairs[][2]={{9.25,2.0},{7.0,2.0},{5.0,2.0},{3.5,2.0},{1.5,2.0},{1.0,2.0},{0.75,2.0},{-7.5,2.0},
        {1e10,3.0},{6.0,4.0},{10.0,4.0},{0.3,0.1},{-1.9,2.0},{1.0,3.0},{2.0,3.0}};
    static const uint8_t nearest[] = {0xdb,0xe3, 0xdd,0x03, 0xdd,0x43,8, 0xd9,0xf5, 0xdd,0x5b,16};
    for (unsigned i=0;i<sizeof pairs/sizeof *pairs;i++) {
        setup(nearest,sizeof(nearest));
        s.frame.gpr[3]=0x5000;
        double pair[]={pairs[i][1],pairs[i][0]};
        memcpy(pages[5],pair,sizeof pair);
        advance(4);
        int q;
        double want=remquo(pairs[i][0],pairs[i][1],&q);
        unsigned bits=(unsigned)abs(q)&7, got=((s.fsw>>6)&4)|((s.fsw>>13)&2)|((s.fsw>>9)&1);
        advance(1);
        memcpy(&v,pages[5]+2,8);
        assert(v==want && got==bits && !(s.fsw&0x400));
    }
}

static void short_exchange(void)
{
    static const uint8_t code[]={0x90,0x66,0x92,0x49,0x90,0x92};
    setup(code,sizeof code);
    s.frame.gpr[0]=0x1111222233334444ull;
    s.frame.gpr[2]=0xaaaabbbbccccddddull;
    s.frame.gpr[8]=0x5555666677778888ull;
    advance(2);
    assert(s.frame.gpr[0]==0x111122223333ddddull && s.frame.gpr[2]==0xaaaabbbbcccc4444ull);
    advance(1);
    assert(s.frame.gpr[8]==0x111122223333ddddull && s.frame.gpr[0]==0x5555666677778888ull);
    advance(1);
    assert(s.frame.gpr[0]==0xcccc4444 && s.frame.gpr[2]==0x77778888 && s.frame.rflags==2);
    setup(code+5,1);
    s.code64=false;
    s.frame.gpr[0]=41;
    s.frame.gpr[2]=73;
    advance(1);
    assert(s.frame.gpr[0]==73 && s.frame.gpr[2]==41 && s.frame.rip==0x4001);
}

static void compatibility(void)
{
    static const uint8_t code[]={0x48,0xcf,0xfb,0x0f,0x35};
    setup(code,sizeof(code));
    s.gdt=0x6000;
    s.gdt_limit=0x27;
    pages[6][3]=UINT64_C(0x00cffa000000ffff);
    pages[6][4]=UINT64_C(0x00cff2000000ffff);
    uint64_t frame[]={0x5000,27,0x202,0x8000,35};
    memcpy(pages[9],frame,sizeof(frame));
    for (unsigned i=0;i<3;i++) pages[i][0]|=4;
    pages[3][5]|=4;
    pages[3][7]|=4;
    s.sysenter[0]=8;
    s.sysenter[1]=0xd000;
    s.sysenter[2]=0x4002;
    s.frame.gpr[1]=0x8000;
    s.frame.gpr[2]=0x5002;
    memcpy(pages[5],"\x0f\x34\x40\x48\xf3\xa6\x0f\xc7\x0f",9);
    advance(1);
    assert(!s.code64 && s.segment[1]==27);
    advance(1);
    assert(s.code64 && s.frame.gpr[4]==0xd000 && s.segment[1]==8);
    advance(2);
    assert(!s.code64 && s.frame.rip==0x5002 && s.frame.gpr[4]==0x8000);
    advance(2);
    s.frame.gpr[1]=4;
    s.frame.gpr[6]=0x7000;
    s.frame.gpr[7]=0x7010;
    pages[7][0]=0x30000;
    advance(3);
    assert(s.frame.gpr[1]==1 && !(s.frame.rflags&64));
    s.frame.gpr[7]=0x7010;
    s.frame.gpr[3]=42;
    s.frame.gpr[2]=0;
    advance(1);
    assert(pages[7][2]==(1ull<<32)+42 && (s.frame.rflags&64));
}

static void mapping_changes(void)
{
    static const uint8_t code[]={0x8b,0x03,0x89,0x03};
    setup(code,sizeof(code));
    s.frame.gpr[3]=0x5000;
    pages[5][0]=1234;
    pages[6][0]=4567;
    uint32_t peek=0;
    assert(x86_peek(&mem,0x5000,&peek,4,false) && peek==1234);
    assert(pages[3][5]==0x5003 && !x86_peek(&mem,0x5000,&peek,4,true));
    advance(2);
    assert(s.frame.gpr[0]==1234 && (pages[3][5]&64));
    pages[3][5]=0x6001;
    s.frame.rip=0x4000;
    advance(1);
    assert(s.frame.gpr[0]==4567);
    assert(x86_system_step(&mem,&s).status==STEP_PAGE_FAULT);
    pages[3][4]|=1ull<<63;
    X86Step result=x86_system_step(&mem,&s);
    assert(result.status==STEP_PAGE_FAULT && result.error==17);
}

static void controller(void)
{
    uint8_t test[64];
    for (unsigned i=0;i<64;++i) test[i]=i;
    X86SMC smc={.local=test};
    uint64_t value=0x10;
    smc_port(&smc,0x304,true,&value);
    for (unsigned i=0;i<4;++i) {
        value="OSK1"[i];
        smc_port(&smc,0x300,true,&value);
    }
    value=255;
    smc_port(&smc,0x300,true,&value);
    for (unsigned i=0;i<32;++i) {
        assert(smc.status==5);
        smc_port(&smc,0x300,false,&value);
        assert(value==32+i);
    }
    assert(!smc.status && smc.requests==1);
    smc_port(&smc,0x300,false,&value);
    assert(!value);
    const uint8_t transfer[]={0x11,'N','T','O','K',1,1,0x10,'N','T','O','K',1};
    for (unsigned i=0;i<sizeof(transfer);i++) {
        value=transfer[i];
        smc_port(&smc,i==0 || i==7 ? 0x304 : 0x300,true,&value);
    }
    smc_port(&smc,0x300,false,&value);
    assert(value==1 && smc.requests==3 && !smc.error && !smc.status);
}

static void interrupt_hint(void)
{
    X86SMP smp;
    assert(x86_smp_init(&smp,2,4096));
    X86SMPVCPU *v=&smp.vcpu[1];
    X86System cpu={.smp=&smp,.apic_id=1,.code64=true,.cr0=0x80000001,.frame={.rflags=514}};
    // Deterministic interleaving: the sender runs after the recipient's
    // empty scan but before it clears the stale wake hint.
    x86_smp_wake(&smp,1);
    assert(!x86_smp_highest_bit(v->irr));
    x86_smp_raise_irq(&smp,1,0xde);
    assert(x86_smp_recheck_irq(v)==0xde && v->pending_any);
    cpu.tpr=0xd0;
    assert(x86_block_budget(&cpu,32)==32 && v->pending_any);
    cpu.tpr=0;
    assert(!x86_block_budget(&cpu,32));
    v->irr[0xde>>5]=0;
    assert(x86_block_budget(&cpu,32)==32 && !v->pending_any);
    x86_smp_raise_nmi(&smp,1);
    assert(x86_smp_recheck_irq(v)==2 && v->pending_any);
    v->nmi_pending=0;
    v->code_flush_req=1;
    assert(!x86_smp_recheck_irq(v) && v->pending_any);
    x86_smp_destroy(&smp);
    puts("PASS racing IPI, masked vector, NMI and code flush wake hints");
}

static void clock_conversion(void)
{
    const uint64_t frequencies[]={24000000,1000000000,19200000};
    const uint64_t limit=UINT64_MAX/250;
    const uint64_t inputs[]={0,1,2,3,23999999,24000000,24000001,
                             limit-2,limit-1,limit,limit+1,limit+2,UINT64_MAX};
    for (unsigned i=0;i<sizeof frequencies/sizeof *frequencies;i++) {
        for (unsigned j=0;j<sizeof inputs/sizeof *inputs;j++) {
            uint64_t reference=(uint64_t)((__uint128_t)inputs[j]*2000000000ull/frequencies[i]);
            assert(x86_smp_elapsed_ticks(inputs[j],frequencies[i])==reference);
        }
    }
    puts("PASS SMP counter conversion, rounding and overflow boundaries");
}

static void idle_deadlines(void)
{
    X86SMP smp;
    assert(x86_smp_init(&smp,2,4096));
    if (!getenv("PT_XNU_SMP_WARP")) {
        assert(!smp.warp);
        uint64_t start=x86_smp_now_ticks(&smp);
        x86_smp_wait(&smp,0,start+2000000000ull,false);
        assert(!smp.tsc_offset && !smp.warps);
    }
    smp.warp=true;
    smp.vcpu[1].ap_state=X86_AP_RUNNING;
    X86SMPVCPU *peer=&smp.vcpu[1];
    uint64_t now=x86_smp_now_ticks(&smp), near=now+2000000000ull, far=near+20000000000ull;
    // CPU 0 checks just after CPU 1 announces idle, before CPU 1 tries a warp.
    x86_smp_publish_wait(peer,near);
    smp.disk_wait=1;
    assert(!x86_smp_try_warp(&smp,0,far) && !smp.tsc_offset);
    smp.disk_wait=0;
    assert(x86_smp_try_warp(&smp,0,far));
    assert(x86_smp_now_ticks(&smp)>=near && smp.tsc_offset<=near-now);
#ifdef PT_XNU_PROFILE
    assert(smp.max_warp_ticks==smp.tsc_offset);
#endif
    x86_smp_end_wait(&smp,peer);
    assert(!peer->halted && !peer->wait_deadline);
    assert(!x86_smp_try_warp(&smp,0,far));
    x86_smp_publish_wait(peer,0);
    smp.device_next_ticks=near+2000000000ull;
    assert(x86_smp_try_warp(&smp,0,far));
    assert(x86_smp_now_ticks(&smp)>=smp.device_next_ticks && smp.tsc_offset<=smp.device_next_ticks-now);
    x86_smp_end_wait(&smp,peer);
    smp.warp=false;
    smp.device_next_ticks=0;
    now=x86_smp_now_ticks(&smp);
    uint64_t before=smp.tsc_offset;
    smp.boot_warp_until=now+2000000000ull;
    assert(!x86_smp_try_warp(&smp,0,far)); // peer running
    x86_smp_publish_wait(peer,0);
    assert(x86_smp_try_warp(&smp,0,far));
    assert(smp.tsc_offset>before && smp.tsc_offset-before<=2000000000ull);
    assert(!x86_smp_try_warp(&smp,0,far) && !x86_smp_can_warp(&smp));
    smp.boot_warp_until=far;
    before=smp.tsc_offset;
    x86_smp_finish_boot_warp(&smp);
    assert(!x86_smp_can_warp(&smp));
    assert(!x86_smp_try_warp(&smp,0,far) && smp.tsc_offset==before);
    x86_smp_end_wait(&smp,peer);
    x86_smp_destroy(&smp);
    puts("PASS SMP idle timer publication, wake and USB deadline");
}

int main(void)
{
    double_shift_words();
    clock_conversion();
    interrupt_hint();
    idle_deadlines();
    calendar();
    userspace();
    user_mistakes();
    uncommon_instructions();
    static const uint8_t power[]={0x66,0xef};
    setup(power,sizeof power);
    s.frame.gpr[2]=0x404;
    s.frame.gpr[0]=0x2c01;
    uint64_t before=s.frame.rip;
    X86Step sleep=x86_system_step(&mem,&s);
    // A sleep state the machine does not advertise: the write completes
    // and asks the machine's owner to resume the CPU at the waking vector.
    assert(!sleep.status && s.frame.rip==before+2 && s.pm_control==0 && x86_sleep_requests==1 && s.sleep_request);
    s.sleep_request=false;
    static const uint8_t status[]={0x66,0xed,0x66,0xef,0x66,0xed}; // IN AX,DX; OUT DX,AX; IN AX,DX
    setup(status,sizeof status);
    s.frame.gpr[2]=0x400;
    s.frame.gpr[0]=0;
    advance(1);
    assert((s.frame.gpr[0]&0xffff)==0x8000); // WAK_STS after the refused sleep
    advance(2);
    assert((s.frame.gpr[0]&0xffff)==0);      // cleared by writing it back
    setup(power,sizeof power);
    s.frame.gpr[2]=0x404;
    s.frame.gpr[0]=0x3401;
    advance(1);
    assert(s.pm_control==0x3401);
    X86SMP power_smp;
    assert(x86_smp_init(&power_smp,2,sizeof pages));
    setup(power,sizeof power);
    s.smp=&power_smp;
    s.apic_id=1;
    s.frame.gpr[2]=0x404;
    s.frame.gpr[0]=0x1401; // S5 type without SLP_EN
    advance(1);
    assert(!power_smp.power_off);
    s.frame.rip=before;
    s.frame.gpr[0]=0x3401;
    advance(1);
    assert(power_smp.pm_control==0x3401 && power_smp.power_off);
    s.smp=NULL;
    x86_smp_destroy(&power_smp);
    puts("PASS platform power off from second CPU");
    // Reset control and the keyboard controller's reset pulse, one or two CPUs.
    static const uint8_t reset_out[]={0xee,0xee,0xec,0xee};
    setup(reset_out,sizeof reset_out);
    s.frame.gpr[2]=0xcf9;
    s.frame.gpr[0]=2; // reset type selected, not triggered
    advance(1);
    assert(!s.reset_request);
    s.frame.gpr[0]=6;
    advance(1);
    assert(s.reset_request);
    s.reset_request=false;
    s.frame.gpr[2]=0x64;
    advance(1);
    assert(!(s.frame.gpr[0]&255) && !s.reset_request); // idle status
    X86SMP reset_smp;
    assert(x86_smp_init(&reset_smp,2,sizeof pages));
    s.smp=&reset_smp;
    s.apic_id=1;
    s.frame.gpr[0]=0xfe;
    advance(1);
    assert(s.reset_request && reset_smp.reset);
    s.smp=NULL;
    s.reset_request=false;
    x86_smp_destroy(&reset_smp);
    puts("PASS platform reset by port 0xcf9 and by keyboard controller command 0xfe");
    short_exchange();
    compatibility();
    mapping_changes();
    controller();
    saturated_words();
    user_vectors();
    compositor_instructions();
    graphics_instructions();
    directed_rounding();
    sse41_round();
    sse41_integer();
    mmx();
    single_stores();
    extended_math();
    packed_math();
    rounding_modes();
    floating_point();
    remainder_edges();
    transition();
    operands();
    pop_memory();
    write_log();
    restart();
    narrow_pci();
    timer();
    boundaries();
    virtual_cpu();
    platform();
    idle_clock();
    idle_wait();
    high_precision_timer();
    images();
    puts("PASS XNU loading, ring transitions, syscall, SYSENTER, MMU, x87, SIMD, interrupt retry, clock and SMC");
}
