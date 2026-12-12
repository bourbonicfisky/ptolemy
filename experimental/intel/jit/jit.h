#pragma once
#include <stddef.h>
#include <stdint.h>

enum { MAX_CODE = 128, RAM_SIZE = 256, MAX_WORDS = 7 * MAX_CODE + 24 };

typedef struct {
    uint64_t gpr[16];
    uint8_t xmm[3][16];
    uint8_t ram[RAM_SIZE];
} State;

size_t translate(const uint8_t *, size_t, uint32_t *, size_t);
