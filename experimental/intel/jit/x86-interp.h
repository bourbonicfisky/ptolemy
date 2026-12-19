// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "x86-mmu.h"

// Long-mode integer state. Register numbers follow the x86 encoding.
typedef struct {
    uint64_t gpr[16], rip, rflags;
} X86Frame;

typedef enum { STEP_OK, STEP_PAGE_FAULT, STEP_NONCANONICAL, STEP_UNSUPPORTED, STEP_REDISPATCH, STEP_SLEEP_UNSUPPORTED } StepStatus;
typedef struct {
    StepStatus status;
    uint64_t address;
    unsigned error;
} X86Step;

// A stopped user-mode CPU, ordinary little-endian RAM and no alignment check.
// On a failed step the architectural frame and destination stay unchanged.
X86Step x86_step(X86Memory *, X86Frame *);

// Arithmetic flags at a counted loop's back edge after SUB RCX,1.
uint64_t x86_count_flags(uint64_t previous_flags, uint64_t remaining);
