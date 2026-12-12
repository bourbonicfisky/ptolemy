// Native macOS microbenchmark. Input is six GPRs, three XMMs and code.
#include <inttypes.h>
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

size_t translate(const uint8_t *, size_t, uint32_t *, size_t);

int main(void) {
    uint64_t initial[22] = {0}, state[22];
    uint8_t code[129];
    uint32_t words[288];
    if (fread(initial, 8, 4, stdin) != 4 || fread(initial + 8, 8, 2, stdin) != 2 ||
        fread(initial + 16, 8, 6, stdin) != 6 || !initial[1] || initial[1] > 100000000)
        return 2;
    size_t len = fread(code, 1, sizeof code, stdin);
    size_t count = translate(code, len, words, sizeof words / sizeof *words);
    if (!count || ferror(stdin))
        return 2;
    size_t size = count * sizeof *words;
    void *mem = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0);
    if (mem == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    pthread_jit_write_protect_np(0);
    memcpy(mem, words, size);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(mem, size);
    void (*run)(uint64_t *) = mem;
    for (int i = 0; i < 6; i++) {
        memcpy(state, initial, sizeof state);
        uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        run(state);
        uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
        if (i)
            printf("%" PRIu64 "\n", elapsed);
    }
    fwrite(state, 8, 4, stdout);
    fwrite(state + 8, 8, 2, stdout);
    fwrite(state + 16, 8, 6, stdout);
    return munmap(mem, size) != 0;
}
