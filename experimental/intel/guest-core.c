// Measure explicit x86 string and integer instructions in Darwin.
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { Bytes = 1024 * 1024, Divisions = 1000000 };
static unsigned char src[Bytes], dst[Bytes];
static mach_timebase_info_data_t tb;

static double elapsed(uint64_t start) {
    return (double)(mach_absolute_time() - start) * tb.numer / tb.denom / 1e6;
}

int main(void) {
    if (mach_timebase_info(&tb) != KERN_SUCCESS) return 1;
    for (unsigned i = 0; i < Bytes; ++i) src[i] = i * 37;
    puts("Guest ms: MOVSB 1 MiB / STOSB 1 MiB / DIVQ 1M");
    for (int sample = -1; sample < 7; ++sample) {
        unsigned char *s = src, *d = dst;
        size_t n = Bytes;
        uint64_t start = mach_absolute_time();
        __asm__ volatile("rep movsb" : "+S"(s), "+D"(d), "+c"(n) :: "memory");
        double copy = elapsed(start);
        if (memcmp(src, dst, Bytes)) return 1;
        d = dst;
        n = Bytes;
        start = mach_absolute_time();
        __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(0x55) : "memory");
        double fill = elapsed(start);
        for (unsigned i = 0; i < Bytes; ++i) if (dst[i] != 0x55) return 1;
        uint64_t x = 1, rem;
        start = mach_absolute_time();
        for (unsigned i = 0; i < Divisions; ++i) {
            x += 10000000000ULL + i;
            __asm__ volatile("xor %%edx, %%edx; divq %2"
                             : "+a"(x), "=&d"(rem) : "r"(37ULL) : "cc");
            x += rem;
        }
        double divide = elapsed(start);
        if (x != 277805585ULL) return 1;
        if (sample >= 0) printf("%.3f / %.3f / %.3f\n", copy, fill, divide);
    }
    puts("PASS");
    return 0;
}
