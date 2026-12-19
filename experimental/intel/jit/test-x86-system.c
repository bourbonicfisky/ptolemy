// SPDX-License-Identifier: GPL-2.0-or-later
#include "xnu-image.h"
#include <assert.h>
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
    assert(step.status == STEP_UNSUPPORTED ||
           (step.status == STEP_OK && s.frame.gpr[3] == 0x0123456789abcdefull && s.frame.gpr[4] == 0x9018));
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
    advance(3);
    assert(s.ticks == 501 && s.interrupts == 1 && pages[8][507] == 0x4002);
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
    assert(!memcmp(m.ram+0xe0800, "HPET", 4));
    assert(!memcmp(m.ram+0xe0000, "RSD PTR ", 8));
    for (unsigned i = 0; i < 9; ++i) {
        if (i == 5 || i == 7) continue; // FACS has no checksum.
        uint8_t *table = m.ram + 0xe0000 + i*256;
        uint32_t length = 36;
        if (i) memcpy(&length, table+4, 4);
        assert(length >= 36 && length <= 256);
        unsigned sum = 0;
        for (unsigned j = 0; j < length; j++) sum += table[j];
        assert(!(sum & 255));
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
        uint32_t base;
        memcpy(&base,full.ram+XNU_ARGS+0x414,4);
        assert(base==X86_VIDEO_BASE && full.ram[XNU_ARGS+0x428]==32);
        uint8_t sample[64]={0};
        X86SMC smc={.local=sample};
        assert(xnu_attach_smc(&full,&s,&smc) && s.smc==&smc);
        assert(!xnu_attach_smc(&full,&s,&smc));
        uint32_t length;
        uint8_t *dsdt=full.ram+0xe0600;
        memcpy(&length,dsdt+4,4);
        assert(length>256 && length<=512);
        unsigned sum=0;
        for (unsigned i=0; i<length; ++i) sum+=dsdt[i];
        assert(!(sum&255));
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
    x86_smp_destroy(&smp);
    puts("PASS SMP idle timer publication, wake and USB deadline");
}

int main(void)
{
    clock_conversion();
    interrupt_hint();
    idle_deadlines();
    calendar();
    userspace();
    static const uint8_t power[]={0x66,0xef};
    setup(power,sizeof power);
    s.frame.gpr[2]=0x404;
    s.frame.gpr[0]=0x2c01;
    uint64_t before=s.frame.rip;
    X86Step sleep=x86_system_step(&mem,&s);
    assert(sleep.status==STEP_SLEEP_UNSUPPORTED && sleep.address==0x404 && sleep.error==0x2c01);
    assert(s.frame.rip==before && s.pm_control==0);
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
    single_stores();
    extended_math();
    packed_math();
    rounding_modes();
    floating_point();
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
    idle_wait();
    high_precision_timer();
    images();
    puts("PASS XNU loading, ring transitions, syscall, SYSENTER, MMU, x87, SIMD, interrupt retry, clock and SMC");
}
