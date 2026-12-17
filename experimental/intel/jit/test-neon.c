// Validate every imm8 and physical destination overlap against byte semantics.
#include "pt-neon.h"
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

typedef uint8_t Bytes __attribute__((vector_size(16)));
typedef Bytes (*Operation)(Bytes, Bytes);

static Bytes reference(unsigned op, unsigned imm, Bytes a, Bytes b) {
    Bytes result = {0};
    for (unsigned i = 0; i < 16; ++i) {
        unsigned lane = (imm >> (2 * ((i / 2) % 4))) & 3;
        switch (op) {
        case PT_SHUFPS:
            result[i] = (i < 8 ? a : b)[4*((imm >> (2*(i/4))) & 3) + i%4];
            break;
        case PT_PSHUFD:
            result[i] = a[4*((imm >> (2*(i/4))) & 3) + i%4];
            break;
        case PT_PSHUFLW:
            result[i] = i < 8 ? a[2*lane + i%2] : a[i];
            break;
        case PT_PSHUFHW:
            result[i] = i < 8 ? a[i] : a[8 + 2*lane + i%2];
            break;
        case PT_SHUFPD:
            result[i] = i < 8 ? a[8*(imm&1) + i] : b[8*((imm>>1)&1) + i%8];
            break;
        case PT_PALIGNR:
            if (i+imm < 32) result[i] = i+imm < 16 ? b[i+imm] : a[i+imm-16];
            break;
        case PT_PSRLDQ:
            if (i+imm < 16) result[i] = a[i+imm];
            break;
        case PT_PSLLDQ:
            if (i >= imm) result[i] = a[i-imm];
            break;
        }
    }
    return result;
}

int main(void) {
    size_t length = getpagesize();
    uint32_t *buf = mmap(NULL, length, PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (buf == MAP_FAILED) return 1;
    Bytes a, b;
    for (unsigned i = 0; i < 16; ++i) {
        a[i] = 1+i;
        b[i] = 129+i;
    }
    unsigned checks = 0;
    for (unsigned op = PT_SHUFPD; op <= PT_PSLLDQ; ++op) {
        for (unsigned imm = 0; imm < 256; ++imm) {
            Bytes expected = reference(op, imm, a, b);
            for (unsigned dst = 0; dst < 3; ++dst) {
                pthread_jit_write_protect_np(0);
                unsigned n = pt_neon_xmm(buf, (op << 16) | imm, dst, 0, 1, 31);
                if (!n || n > 6) return 1;
                if (dst) buf[n++] = pt_neon_copy(0, dst);
                buf[n++] = 0xd65f03c0; // RET
                pthread_jit_write_protect_np(1);
                sys_icache_invalidate(buf, n * sizeof(*buf));
                Bytes actual = ((Operation)buf)(a, b);
                for (unsigned i = 0; i < 16; ++i) {
                    if (actual[i] != expected[i]) {
                        fprintf(stderr, "op %u imm %u dst %u byte %u mismatch\n", op, imm, dst, i);
                        return 1;
                    }
                }
                checks++;
            }
        }
    }
    // Exercise every sign-bit pattern with nonzero payload bits.
    typedef unsigned (*Extract)(Bytes);
    unsigned masks = 0;
    const unsigned widths[] = {8, 32, 64};
    for (unsigned k = 0; k < 3; ++k) {
        unsigned width = widths[k], lanes = 128/width;
        pthread_jit_write_protect_np(0);
        unsigned n = pt_neon_movmask(buf, width, 0, 0, 31);
        if (!n || n > 6) return 1;
        buf[n++] = 0xd65f03c0;
        pthread_jit_write_protect_np(1);
        sys_icache_invalidate(buf, n * sizeof(*buf));
        for (unsigned mask = 0; mask < (1u << lanes); ++mask) {
            Bytes input;
            for (unsigned i = 0; i < 16; ++i) input[i] = 255;
            for (unsigned i = 0; i < lanes; ++i)
                if (!(mask & (1u << i))) input[(i+1)*(width/8)-1] = 127;
            if (((Extract)buf)(input) != mask) {
                fprintf(stderr, "MOVMSK width %u mask %#x mismatch\n", width, mask);
                return 1;
            }
            masks++;
        }
    }
    printf("PASS: %u sign masks for byte, single and double lanes\n", masks);
    munmap(buf, length);
    printf("PASS: %u NEON shuffle, align and shift cases\n", checks);
}
