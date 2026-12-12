// Native macOS microbenchmark. Input is six GPRs, three XMMs and code.
#include <inttypes.h>
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#include "jit.h"

int main(void) {
    State initial = {0}, state;
    uint8_t code[MAX_CODE + 1];
    uint32_t words[MAX_WORDS];
    if (fread(initial.gpr, 8, 4, stdin) != 4 || fread(initial.gpr + 8, 8, 2, stdin) != 2 ||
        fread(initial.xmm, 8, 6, stdin) != 6 || !initial.gpr[1] || initial.gpr[1] > 100000000)
        return 2;
    for (unsigned i = 0; i < RAM_SIZE; i++)
        initial.ram[i] = (uint8_t)i;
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
    unsigned (*run)(State *) = mem;
    for (int i = 0; i < 6; i++) {
        state = initial;
        uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        unsigned fault = run(&state);
        uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
        if (fault) {
            fprintf(stderr, "Guest memory fault at byte %u\n", fault - 1);
            munmap(mem, size);
            return 3;
        }
        if (i)
            printf("%" PRIu64 "\n", elapsed);
    }
    fwrite(state.gpr, 8, 4, stdout);
    fwrite(state.gpr + 8, 8, 2, stdout);
    fwrite(state.xmm, 8, 6, stdout);
    fwrite(state.ram, 1, RAM_SIZE, stdout);
    return munmap(mem, size) != 0;
}
