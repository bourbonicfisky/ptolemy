// SPDX-License-Identifier: GPL-2.0-or-later
// Build without contraction on both architectures. Guest timings in ms.
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef float float4 __attribute__((vector_size(16)));
enum { N = 1024 };
static float4 a[N], b[N];
static mach_timebase_info_data_t tb;

static double elapsed(uint64_t start) {
    return (mach_absolute_time() - start) * (double)tb.numer / tb.denom / 1e6;
}

static __attribute__((noinline)) uint32_t mandelbrot(void) {
    __asm__ volatile("" ::: "memory");
    uint32_t hash = 2166136261u;
    for (int j = 0; j < 160; j++) {
        double cy = j * (1.0 / 80) - 1.0;
        for (int i = 0; i < 256; i++) {
            double cx = i * (3.0 / 256) - 2.0;
            double x = cx, y = cy;
            unsigned n = 1;
            while (n < 64) {
                double xx = x*x, yy = y*y;
                if (xx + yy > 4.0) break;
                y = (x+x)*y + cy;
                x = (xx - yy) + cx;
                n++;
            }
            hash = (hash ^ n) * 16777619u;
        }
    }
    return hash;
}

static __attribute__((noinline)) uint32_t dot(void) {
    __asm__ volatile("" ::: "memory");
    float4 sum = {0, 0, 0, 0};
    for (unsigned k = 0; k < 1024; k++)
        for (unsigned i = 0; i < N; i++)
            sum += a[i] * b[(i+k) & (N-1)];
    uint32_t bits[4], hash = 2166136261u;
    memcpy(bits, &sum, sizeof(bits));
    for (unsigned i = 0; i < 4; i++)
        hash = (hash ^ bits[i]) * 16777619u;
    return hash;
}

int main(void) {
    if (mach_timebase_info(&tb) != KERN_SUCCESS) return 1;
    for (unsigned i = 0; i < N; i++)
        for (unsigned j = 0; j < 4; j++) {
            a[i][j] = (1 + (i*13 + j*7) % 193) / 197.0f;
            b[i][j] = (1 + (i*11 + j*3) % 251) / 257.0f;
        }
    puts("Mandelbrot double / dot packed float, guest ms");
    for (int trial = -1; trial < 5; trial++) {
        __asm__ volatile("" ::: "memory");
        uint64_t start = mach_absolute_time();
        uint32_t m = mandelbrot();
        double ms = elapsed(start);
        start = mach_absolute_time();
        uint32_t d = dot();
        double ds = elapsed(start);
        if (trial < 0) printf("checksums %08x %08x\n", m, d);
        if (m != 0x0d8cfcb1u || d != 0x9c885de6u) {
            puts("FAIL");
            return 1;
        }
        if (trial >= 0) printf("%.3f / %.3f\n", ms, ds);
    }
    puts("PASS");
    return 0;
}
