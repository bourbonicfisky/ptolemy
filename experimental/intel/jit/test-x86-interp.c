// SPDX-License-Identifier: GPL-2.0-or-later
#include "x86-interp.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { PAGE = 4096, CODE = 0x9000 };
static uint64_t ram[8][512];
static X86Memory mem = { (uint8_t *)ram, sizeof(ram), 0 };
static uint64_t *pt = ram[3];
static uint8_t *code = (uint8_t *)ram[4];

static void stopped(X86Frame *s, StepStatus status, uint64_t address, unsigned error)
{
    X86Frame before = *s;
    X86Step step = x86_step(&mem, s);
    assert(step.status == status && step.address == address && step.error == error);
    assert(!memcmp(s, &before, sizeof(before)));
}

static void split(void)
{
    // Adjacent linear pages backed by nonadjacent physical pages in reverse order.
    uint8_t *lo = (uint8_t *)ram[7], *hi = (uint8_t *)ram[5];
    for (unsigned bytes = 4; bytes <= 8; bytes += 4) {
        for (unsigned left = 1; left < bytes; ++left) {
            memset(lo, 0xcc, PAGE);
            memset(hi, 0xdd, PAGE);
            unsigned i = 0;
            if (bytes == 8)
                code[i++] = 0x48;
            code[i++] = 0x89;
            code[i++] = 0x07; // mov [rdi],eax/rax
            X86Frame s = { .rip = CODE, .rflags = 0xad7 };
            s.gpr[7] = 0x7000 - left;
            uint64_t value = s.gpr[0] = UINT64_C(0xfedcba9876543210);
            pt[6] = 7 * PAGE | 7;
            pt[7] = 0;
            stopped(&s, STEP_PAGE_FAULT, 0x7000, 6);
            pt[7] = 5 * PAGE | 5;
            stopped(&s, STEP_PAGE_FAULT, 0x7000, 7);
            assert(!(pt[6] & 0x60) && !(pt[7] & 0x60));
            assert(ram[7][511] == UINT64_C(0xcccccccccccccccc));
            assert(ram[5][0] == UINT64_C(0xdddddddddddddddd));
            pt[7] |= 2;
            assert(x86_step(&mem, &s).status == STEP_OK);
            assert(s.rip == CODE + i && s.rflags == 0xad7);
            assert((pt[6] & 0x60) == 0x60 && (pt[7] & 0x60) == 0x60);
            assert(!memcmp(lo + PAGE - left, &value, left));
            assert(!memcmp(hi, (uint8_t *)&value + left, bytes - left));
            assert(lo[PAGE - left - 1] == 0xcc && hi[bytes - left] == 0xdd);

            code[i-2] = 0x8b; // mov eax/rax,[rdi]
            s.rip = CODE;
            s.gpr[0] = UINT64_MAX;
            pt[7] = 0;
            stopped(&s, STEP_PAGE_FAULT, 0x7000, 4);
            pt[7] = 5 * PAGE | 5;
            assert(x86_step(&mem, &s).status == STEP_OK);
            assert(s.gpr[0] == (bytes == 8 ? value : (uint32_t)value));
            assert(s.rip == CODE + i && s.rflags == 0xad7 && !(pt[7] & 0x40));
        }
    }
}

static void boundaries(void)
{
    X86Frame s = { .rip = CODE + PAGE - 2, .rflags = 0x202 };
    code[PAGE-2] = 0x01;
    code[PAGE-1] = 0xc0; // add eax,eax
    s.gpr[0] = UINT32_MAX;
    assert(x86_step(&mem, &s).status == STEP_OK && s.rip == CODE + PAGE);
    assert(s.gpr[0] == 0xfffffffe && s.rflags == 0x293);
    stopped(&s, STEP_PAGE_FAULT, CODE + PAGE, 20);
    s.rip--;
    code[PAGE-1] = 0x48;
    stopped(&s, STEP_PAGE_FAULT, CODE + PAGE, 20);
    pt[10] = (UINT64_C(1) << 63) | (6 * PAGE) | 5;
    stopped(&s, STEP_PAGE_FAULT, CODE + PAGE, 21);
    pt[10] = 6 * PAGE | 5;
    memcpy(ram[6], (uint8_t[]){0x83,0xe9,0x01}, 3); // sub rcx,1
    s.gpr[1] = 0;
    assert(x86_step(&mem, &s).status == STEP_OK && s.rip == CODE + PAGE + 3);
    assert(s.gpr[1] == UINT64_MAX && s.rflags == 0x297);
    s.rip = CODE;
    code[0] = 0xff;
    stopped(&s, STEP_UNSUPPORTED, CODE, 0);
    code[0] = 0x89;
    code[1] = 0x04; // SIB not handled yet
    stopped(&s, STEP_UNSUPPORTED, CODE, 0);
    code[1] = 0x07;
    s.gpr[7] = UINT64_C(1) << 47;
    stopped(&s, STEP_NONCANONICAL, s.gpr[7], 0);
}

static void arithmetic(void)
{
    const struct { uint8_t op, rex, imm; uint64_t a, result, flags; } cases[] = {
        {0xc0, 0x40, 1, 0x7fffffff, 0x80000000, 0x894},
        {0xc0, 0x40, 1, UINT64_MAX, 0, 0x55},
        {0xe8, 0x48, 1, UINT64_C(1)<<63, INT64_MAX, 0x814},
        {0xe8, 0x48, 1, 1, 0, 0x44},
        {0xc0, 0x48, 0xff, 1, 0, 0x55},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        X86Frame s = { .rip = CODE, .rflags = 0xed7 };
        s.gpr[0] = cases[i].a;
        memcpy(code, (uint8_t[]){cases[i].rex, 0x83, cases[i].op, cases[i].imm, 0x75, 0xfa}, 6);
        assert(x86_step(&mem, &s).status == STEP_OK);
        assert(s.gpr[0] == cases[i].result && s.rflags == (0x602 | cases[i].flags));
        assert(x86_step(&mem, &s).status == STEP_OK);
        assert(s.rip == (cases[i].result ? CODE : CODE + 6));
    }
}

int main(void)
{
    for (unsigned i = 0; i < 3; ++i)
        ram[i][0] = (i + 1) * PAGE | 7;
    pt[9] = 4 * PAGE | 5;
    split();
    boundaries();
    arithmetic();
    puts("PASS x86 steps: all 32/64-bit split positions, precise faults, fetch boundaries, arithmetic flags and JNZ");
}
