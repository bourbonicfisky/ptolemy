// The cooperative guest adds RSI, RDI and XMM3 to the benchmark registers.
#include <inttypes.h>
#include <stdio.h>
#include <time.h>
#include <string.h>

#include "jit.h"

static int read_registers(State *s, int handoff) {
    size_t vectors = handoff ? sizeof s->xmm : 3 * sizeof s->xmm[0];
    return fread(s->gpr, 8, 4, stdin) == 4 && fread(s->gpr + 8, 8, 2, stdin) == 2 &&
           (!handoff || fread(s->gpr + 6, 8, 2, stdin) == 2) &&
           fread(s->xmm, 1, vectors, stdin) == vectors;
}

static int write_state(const State *s, int handoff) {
    size_t vectors = handoff ? sizeof s->xmm : 3 * sizeof s->xmm[0];
    return fwrite(s->gpr, 8, 4, stdout) == 4 && fwrite(s->gpr + 8, 8, 2, stdout) == 2 &&
           (!handoff || fwrite(s->gpr + 6, 8, 2, stdout) == 2) &&
           fwrite(s->xmm, 1, vectors, stdout) == vectors &&
           fwrite(s->ram, 1, RAM_SIZE, stdout) == RAM_SIZE;
}

// One input frame per request. A failed translation or a memory fault
// returns a status only. All speculative guest writes stay in this copy.
static int worker(Cache *cache, int function, int dispatch) {
    int len;
    while ((len = getchar()) != EOF) {
        uint64_t flags, pc = 0;
        State state = {0};
        uint8_t code[MAX_FUNCTION];
        if (!len || len > (function ? MAX_FUNCTION : MAX_CODE) ||
            (dispatch && fread(&pc, 8, 1, stdin) != 1) || fread(&flags, 8, 1, stdin) != 1 ||
            !read_registers(&state, 1) || fread(state.ram, 1, RAM_SIZE, stdin) != RAM_SIZE ||
            fread(code, 1, len, stdin) != (size_t)len)
            return 2;
        Stats before = cache_stats(cache);
        int fault = function ? function_run_at(cache, pc, code, len, &state, &flags) :
                               cache_run(cache, code, len, &state);
        if (fault) {
            putchar(fault < 0 ? 'U' : 'F');
        } else {
            putchar(cache_stats(cache).translations == before.translations ? 'H' : 'C');
            // The counter ends at zero. DEC preserves CF, SUB clears it.
            if (!function)
                flags = (flags & ~UINT64_C(0x8d5)) | 0x44 | state.carry;
            if (fwrite(&flags, 8, 1, stdout) != 1 || !write_state(&state, 1))
                return 1;
        }
        if (fflush(stdout) || ferror(stdout))
            return 1;
    }
    return ferror(stdin) != 0;
}

static int benchmark(Cache *cache) {
    State initial = {0}, state;
    uint8_t code[MAX_CODE + 1];
    if (!read_registers(&initial, 0))
        return 2;
    for (unsigned i = 0; i < RAM_SIZE; i++)
        initial.ram[i] = (uint8_t)i;
    size_t len = fread(code, 1, sizeof code, stdin);
    if (ferror(stdin))
        return 2;
    for (int i = 0; i < 6; i++) {
        state = initial;
        uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        int fault = cache_run(cache, code, len, &state);
        uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
        if (fault) {
            if (fault < 0)
                return 2;
            fprintf(stderr, "Guest memory fault at byte %d\n", fault - 1);
            return 3;
        }
        if (i)
            printf("%" PRIu64 "\n", elapsed);
    }
    return !write_state(&state, 0);
}

int main(int argc, char **argv) {
    int dispatch = argc == 2 && !strcmp(argv[1], "--dispatch");
    int function = dispatch || (argc == 2 && !strcmp(argv[1], "--function"));
    if (!function && argc != 1 && (argc != 2 || strcmp(argv[1], "--handoff")))
        return 2;
    Cache *cache = cache_create();
    if (!cache) {
        perror("cache_create");
        return 1;
    }
    int status = argc == 2 ? worker(cache, function, dispatch) : benchmark(cache);
    cache_destroy(cache);
    return status;
}
