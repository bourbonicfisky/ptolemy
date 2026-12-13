// The cooperative guest adds RSI, RDI and XMM3 to the benchmark registers.
#include <inttypes.h>
#include <stdio.h>
#include <time.h>
#include <string.h>

#include "jit.h"

static int read_registers(State *s, int handoff, int stack) {
    size_t vectors = handoff ? sizeof s->xmm : 3 * sizeof s->xmm[0];
    return fread(s->gpr, 8, 4, stdin) == 4 && fread(s->gpr + 8, 8, 2, stdin) == 2 &&
           (!handoff || fread(s->gpr + 6, 8, 2, stdin) == 2) &&
           (!stack || fread(s->gpr + 5, 8, 1, stdin) == 1) &&
           fread(s->xmm, 1, vectors, stdin) == vectors;
}

static int write_state(const State *s, int handoff, int stack) {
    size_t vectors = handoff ? sizeof s->xmm : 3 * sizeof s->xmm[0];
    return fwrite(s->gpr, 8, 4, stdout) == 4 && fwrite(s->gpr + 8, 8, 2, stdout) == 2 &&
           (!handoff || fwrite(s->gpr + 6, 8, 2, stdout) == 2) &&
           (!stack || fwrite(s->gpr + 5, 8, 1, stdout) == 1) &&
           fwrite(s->xmm, 1, vectors, stdout) == vectors &&
           fwrite(s->ram, 1, RAM_SIZE, stdout) == RAM_SIZE;
}

static int read_directory(Image *images, int count) {
    if (count < 1 || count > FUNCTION_SLOTS)
        return 0;
    for (int i = 0; i < count; i++) {
        Image *image = &images[i];
        if (fread(&image->pc, 8, 1, stdin) != 1)
            return 0;
        int len = getchar();
        if (len < 1 || len > MAX_FUNCTION || (uint64_t)(len-1) > UINT64_MAX - image->pc)
            return 0;
        image->len = (unsigned)len;
        for (int j = 0; j < i; j++) {
            uint64_t other = images[j].pc;
            if (image->pc >= other ? image->pc - other < images[j].len :
                                     other - image->pc < image->len)
                return 0;
        }
        if (fread(image->code, 1, image->len, stdin) != image->len)
            return 0;
    }
    return count;
}

enum Mode { HANDOFF, FUNCTION, DISPATCH, RESIDENT, STACK, LINKED, LINKED_RESIDENT, LINKED_BATCH };

// Resident records contain only a PC and input frame. A partial PC is an
// error even at EOF. Unknown PCs have no runnable image and fall back.
static int worker(Cache *cache, enum Mode mode) {
    int batch = mode == LINKED_BATCH;
    int linked = mode == LINKED || mode == LINKED_RESIDENT || batch;
    int stack = mode == STACK || linked;
    Image images[FUNCTION_SLOTS];
    int count = mode == RESIDENT ? read_directory(images, getchar()) : 0;
    if (mode == RESIDENT && !count)
        return 2;
    for (;;) {
        uint64_t flags, pc = 0;
        State state = {0};
        uint8_t bytes[MAX_FUNCTION];
        const uint8_t *code = bytes;
        int len = 0, limit = 1;
        if (mode == RESIDENT || linked) {
            size_t received = fread(&pc, 1, 8, stdin);
            if (!received)
                break;
            if (received != 8)
                return 2;
            if (batch) {
                limit = getchar();
                if (limit < 1 || limit > 64)
                    return 2;
            }
            if (linked) {
                count = getchar();
                // Only the opt-in resident protocol permits a zero count.
                if ((count || mode == LINKED) && !read_directory(images, count))
                    return 2;
            }
            for (int i = 0; mode == RESIDENT && i < count; i++) {
                if (images[i].pc == pc) {
                    len = images[i].len;
                    code = images[i].code;
                    break;
                }
            }
        } else {
            len = getchar();
            if (len == EOF)
                break;
            if (!len || len > (mode == HANDOFF ? MAX_CODE : MAX_FUNCTION) ||
                ((mode == DISPATCH || mode == STACK) && fread(&pc, 8, 1, stdin) != 1))
                return 2;
        }
        if (fread(&flags, 8, 1, stdin) != 1 || !read_registers(&state, 1, stack) ||
            fread(state.ram, 1, RAM_SIZE, stdin) != RAM_SIZE ||
            (mode != RESIDENT && !linked && fread(bytes, 1, len, stdin) != (size_t)len))
            return 2;
        Stats before = cache_stats(cache);
        int fault;
        if (linked)
            fault = count ? linked_run(cache, images, count, pc, &state, &flags) :
                            linked_resume(cache, pc, &state, &flags);
        else if (mode == STACK)
            fault = stack_run_at(cache, pc, code, len, &state, &flags);
        else if (mode == HANDOFF)
            fault = cache_run(cache, code, len, &state);
        else
            fault = function_run_at(cache, pc, code, len, &state, &flags);
        // Each linked call commits on balanced return. A failed call
        // leaves the preceding completed state and flags intact.
        int done = !fault;
        while (!fault && done < limit) {
            fault = linked_resume(cache, pc, &state, &flags);
            done += !fault;
        }
        int status = fault ? (fault < 0 ? 'U' : 'F') :
                     (cache_stats(cache).translations == before.translations ? 'H' : 'C');
        putchar(status);
        if (batch)
            putchar(done);
        if (done) {
            // The counter ends at zero. DEC preserves CF, SUB clears it.
            if (mode == HANDOFF)
                flags = (flags & ~UINT64_C(0x8d5)) | 0x44 | state.carry;
            if (fwrite(&flags, 8, 1, stdout) != 1 || !write_state(&state, 1, stack))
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
    if (!read_registers(&initial, 0, 0))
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
    return !write_state(&state, 0, 0);
}

int main(int argc, char **argv) {
    enum Mode mode = HANDOFF;
    if (argc == 2) {
        if (!strcmp(argv[1], "--function"))
            mode = FUNCTION;
        else if (!strcmp(argv[1], "--dispatch"))
            mode = DISPATCH;
        else if (!strcmp(argv[1], "--linked-batch"))
            mode = LINKED_BATCH;
        else if (!strcmp(argv[1], "--linked-resident"))
            mode = LINKED_RESIDENT;
        else if (!strcmp(argv[1], "--linked"))
            mode = LINKED;
        else if (!strcmp(argv[1], "--stack"))
            mode = STACK;
        else if (!strcmp(argv[1], "--resident"))
            mode = RESIDENT;
        else if (strcmp(argv[1], "--handoff"))
            return 2;
    } else if (argc != 1) {
        return 2;
    }
    Cache *cache = cache_create();
    if (!cache) {
        perror("cache_create");
        return 1;
    }
    int status = argc == 2 ? worker(cache, mode) : benchmark(cache);
    cache_destroy(cache);
    return status;
}
