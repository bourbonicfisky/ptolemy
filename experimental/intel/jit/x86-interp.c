// SPDX-License-Identifier: GPL-2.0-or-later
#include "x86-interp.h"
#include <string.h>

#include "x86-flags.h"

uint64_t x86_count_flags(uint64_t previous_flags, uint64_t remaining)
{
    return arithmetic_flags(previous_flags, remaining + 1, 1, remaining, 8, true);
}

static X86Step failure(X86WalkStatus status, uint64_t address, unsigned error)
{
    return (X86Step){ .status = status == X86_PAGE_FAULT ? STEP_PAGE_FAULT :
                               status == X86_NONCANONICAL ? STEP_NONCANONICAL : STEP_UNSUPPORTED,
                      .address = address, .error = error };
}

static X86Step move_data(X86Memory *mem, uint64_t address, uint64_t *reg, unsigned bytes, bool store)
{
    X86Operand op = x86_operand(mem, address, bytes, store ? X86_WRITE : X86_READ, true);
    if (op.status != X86_MAPPED)
        return failure(op.status, op.fault_address, op.error);
    uint64_t value = store ? *reg : 0;
    unsigned done = 0;
    for (unsigned i = 0; done < bytes; ++i) {
        unsigned n = i ? bytes - done : op.first_bytes;
        uint8_t *ram = mem->ram + op.physical[i], *part = (uint8_t *)&value + done;
        if (store)
            memcpy(ram, part, n);
        else
            memcpy(part, ram, n);
        done += n;
    }
    if (!store)
        *reg = value; // 32-bit MOV clears the high half
    return (X86Step){ .status = STEP_OK };
}

// Fetch exactly the bytes this instruction needs. A valid instruction
// ending at a page boundary must not fault on the next page.
static X86Step fetch(X86Memory *mem, uint64_t *pc, uint8_t *byte)
{
    X86Walk w = x86_walk(mem, *pc, X86_FETCH, true);
    if (w.status != X86_MAPPED)
        return failure(w.status, *pc, w.error);
    *byte = mem->ram[w.physical];
    ++*pc;
    return (X86Step){ .status = STEP_OK };
}

X86Step x86_step(X86Memory *mem, X86Frame *s)
{
    const X86Step unsupported = { .status = STEP_UNSUPPORTED, .address = s->rip };
    uint64_t pc = s->rip;
    uint8_t rex = 0, op, modrm, imm;
    X86Step step = fetch(mem, &pc, &op);
    if (step.status != STEP_OK)
        return step;
    if ((op & 0xf0) == 0x40) {
        rex = op;
        step = fetch(mem, &pc, &op);
        if (step.status != STEP_OK)
            return step;
    }
    if ((op & 0xf0) == 0x70) {
        step = fetch(mem, &pc, &imm);
        if (step.status != STEP_OK)
            return step;
        if (condition(op, s->rflags)) {
            pc += (int8_t)imm;
            if ((pc >> 47) != 0 && (pc >> 47) != 0x1ffff)
                return (X86Step){ .status = STEP_NONCANONICAL, .address = pc };
        }
        s->rip = pc;
        return step;
    }
    if (op != 0x89 && op != 0x8b && op != 0x01 && op != 0x29 && op != 0x83)
        return unsupported;
    step = fetch(mem, &pc, &modrm);
    if (step.status != STEP_OK)
        return step;
    unsigned rm = (modrm & 7) | ((rex & 1) << 3);
    unsigned field = (modrm >> 3) & 7;
    unsigned reg = field | ((rex & 4) << 1);
    bool wide = rex & 8;
    if (op == 0x89 || op == 0x8b) {
        // Only [base]. Leave SIB, RIP-relative and displacement forms
        // uncommitted until the reference decoder supports them.
        if ((modrm >> 6) || (rm & 7) == 4 || (rm & 7) == 5)
            return unsupported;
        step = move_data(mem, s->gpr[rm], &s->gpr[reg], wide ? 8 : 4, op == 0x89);
        if (step.status != STEP_OK)
            return step;
    } else {
        if (modrm < 0xc0)
            return unsupported;
        uint64_t a = s->gpr[rm], b = s->gpr[reg];
        if (op == 0x83) {
            if (field != 0 && field != 5)
                return unsupported;
            step = fetch(mem, &pc, &imm);
            if (step.status != STEP_OK)
                return step;
            b = (int8_t)imm;
        }
        bool sub = op == 0x29 || (op == 0x83 && field == 5);
        uint64_t result = sub ? a - b : a + b;
        if (!wide)
            result = (uint32_t)result;
        s->rflags = arithmetic_flags(s->rflags, a, b, result, wide ? 8 : 4, sub);
        s->gpr[rm] = result;
    }
    s->rip = pc;
    return step;
}
