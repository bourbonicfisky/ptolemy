// Snow Leopard CPU test. Premultiplied RGBA source-over, no graphics APIs.
#include <emmintrin.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

enum { Pixels = 1024*768, Frames = 12, Samples = 5 };
static uint8_t src[4*Pixels] __attribute__((aligned(16)));
static uint8_t dst[4*Pixels] __attribute__((aligned(16)));
static uint8_t out[4*Pixels] __attribute__((aligned(16)));

static inline __m128i over(__m128i s, __m128i d) {
    __m128i a = _mm_shufflelo_epi16(s, 255);
    a = _mm_shufflehi_epi16(a, 255);
    a = _mm_sub_epi16(_mm_set1_epi16(255), a);
    // Round d * (255 - alpha) / 255 exactly over the byte range.
    __m128i p = _mm_add_epi16(_mm_mullo_epi16(d, a), _mm_set1_epi16(128));
    return _mm_add_epi16(s, _mm_mulhi_epu16(p, _mm_set1_epi16(257)));
}

__attribute__((noinline)) static void blend(void) {
    const __m128i zero = _mm_setzero_si128();
    for (int i = 0; i < 4*Pixels; i += 16) {
        __m128i s = _mm_load_si128((const __m128i *)(src+i));
        __m128i d = _mm_load_si128((const __m128i *)(dst+i));
        __m128i lo = over(_mm_unpacklo_epi8(s, zero), _mm_unpacklo_epi8(d, zero));
        __m128i hi = over(_mm_unpackhi_epi8(s, zero), _mm_unpackhi_epi8(d, zero));
        _mm_store_si128((__m128i *)(out+i), _mm_packus_epi16(lo, hi));
    }
    __asm__ volatile("" ::: "memory");
}

int main(void) {
    mach_timebase_info_data_t timebase;
    if (mach_timebase_info(&timebase) != KERN_SUCCESS) return 1;
    uint32_t seed = 106;
    for (int i = 0; i < Pixels; ++i) {
        unsigned alpha = i & 255;
        for (int c = 0; c < 4; ++c) {
            seed = seed*1664525u + 1013904223u;
            src[4*i+c] = c == 3 ? alpha : ((seed >> 24)*alpha + 127)/255;
            dst[4*i+c] = c == 3 ? 255 : (seed >> 16) & 255;
        }
    }
    blend();
    for (int i = 0; i < 4*Pixels; ++i) {
        int expected = src[i] + (dst[i]*(255-src[i|3]) + 127)/255;
        if (out[i] != expected) {
            printf("FAIL: byte %d got %d expected %d\n", i, out[i], expected);
            return 1;
        }
    }
    printf("PASS: %d RGBA pixels. Guest ms per frame\n", Pixels);
    for (int j = 0; j < Samples; ++j) {
        uint64_t begin = mach_absolute_time();
        for (int n = 0; n < Frames; ++n) blend();
        uint64_t delta = mach_absolute_time()-begin;
        printf("%.3f ", (double)delta*timebase.numer/timebase.denom/1e6/Frames);
        fflush(stdout);
    }
    puts("");
    return 0;
}
