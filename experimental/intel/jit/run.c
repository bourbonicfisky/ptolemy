// Native macOS microbenchmark. Input is six GPRs, three XMMs and code.
#include <inttypes.h>
#include <stdio.h>
#include <time.h>

#include "jit.h"

int main(void) {
    State initial = {0}, state;
    uint8_t code[MAX_CODE + 1];
    if (fread(initial.gpr, 8, 4, stdin) != 4 || fread(initial.gpr + 8, 8, 2, stdin) != 2 ||
        fread(initial.xmm, 8, 6, stdin) != 6 || !initial.gpr[1] || initial.gpr[1] > 100000000)
        return 2;
    for (unsigned i = 0; i < RAM_SIZE; i++)
        initial.ram[i] = (uint8_t)i;
    size_t len = fread(code, 1, sizeof code, stdin);
    if (ferror(stdin))
        return 2;
    Cache *cache = cache_create();
    if (!cache) {
        perror("cache_create");
        return 1;
    }
    for (int i = 0; i < 6; i++) {
        state = initial;
        uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        int fault = cache_run(cache, code, len, &state);
        uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
        if (fault) {
            cache_destroy(cache);
            if (fault < 0)
                return 2;
            fprintf(stderr, "Guest memory fault at byte %d\n", fault - 1);
            return 3;
        }
        if (i)
            printf("%" PRIu64 "\n", elapsed);
    }
    fwrite(state.gpr, 8, 4, stdout);
    fwrite(state.gpr + 8, 8, 2, stdout);
    fwrite(state.xmm, 8, 6, stdout);
    fwrite(state.ram, 1, RAM_SIZE, stdout);
    cache_destroy(cache);
    return 0;
}
