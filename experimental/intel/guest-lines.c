// Snow Leopard SSE2 text indexing. Only synthetic data, no file I/O.
#include <emmintrin.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>

enum { Bytes = 1024*1024, Samples = 7, Scans = 32 };
static unsigned char text[Bytes] __attribute__((aligned(16)));
static unsigned offsets[Bytes];

__attribute__((noinline)) static unsigned index_lines(void) {
    unsigned n = 0;
    const __m128i newline = _mm_set1_epi8('\n');
    for (unsigned i = 0; i < Bytes; i += 16) {
        __m128i bytes = _mm_load_si128((const __m128i *)(text+i));
        unsigned mask = _mm_movemask_epi8(_mm_cmpeq_epi8(bytes, newline));
        while (mask) {
            offsets[n++] = i + __builtin_ctz(mask);
            mask &= mask-1;
        }
    }
    __asm__ volatile("" ::: "memory");
    return n;
}

int main(void) {
    mach_timebase_info_data_t tb;
    if (mach_timebase_info(&tb) != KERN_SUCCESS) return 1;
    uint32_t seed = 106;
    unsigned next = 0;
    for (unsigned i = 0; i < Bytes; ++i) {
        seed = 1664525u*seed + 1013904223u;
        if (i == next) {
            text[i] = '\n';
            next += 1 + (seed >> 25);
        } else {
            text[i] = 'a' + (seed >> 24)%26;
        }
    }
    unsigned count = index_lines(), n = 0;
    for (unsigned i = 0; i < Bytes; ++i) {
        if (text[i] == '\n' && (n >= count || offsets[n++] != i)) {
            printf("FAIL: line break at %u\n", i);
            return 1;
        }
    }
    if (n != count) return 1;
    printf("PASS: %u line breaks in 1 MiB. Guest ms per scan\n", count);
    for (unsigned j = 0; j < Samples; ++j) {
        uint64_t start = mach_absolute_time();
        for (unsigned k = 0; k < Scans; ++k)
            if (index_lines() != count) return 1;
        uint64_t delta = mach_absolute_time() - start;
        printf("%.3f ", (double)delta*tb.numer/tb.denom/1e6/Scans);
        fflush(stdout);
    }
    puts("");
    return 0;
}
