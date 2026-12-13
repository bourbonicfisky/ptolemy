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

enum Mode { HANDOFF, FUNCTION, DISPATCH, RESIDENT, STACK, LINKED, LINKED_RESIDENT, LINKED_BATCH, LINKED_CHAIN };

// Test policy shared with batch.asm. The directory remains the authority
// for runnable PCs, even when the return value selects a missing entry.
static int select_caller(void *context, unsigned done, const State *s,
                         uint64_t flags, uint64_t *pc) {
    (void)done;
    (void)flags;
    *pc = *(const uint64_t *)context + (((s->gpr[0] >> 3) & 1) << 6);
    return 0;
}

// Resident records contain only a PC and input frame. A partial PC is an
// error even at EOF. Unknown PCs have no runnable image and fall back.
static int worker(Cache *cache, enum Mode mode) {
    int batch = mode == LINKED_BATCH || mode == LINKED_CHAIN;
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
                if (limit < 1 || limit > MAX_BATCH)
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
        unsigned done;
        if (mode == LINKED_CHAIN) {
            fault = linked_chain(cache, images, count, pc, limit, select_caller, &pc,
                                 &done, &state, &flags);
        } else if (batch) {
            fault = linked_batch(cache, images, count, pc, limit, &done, &state, &flags);
        } else {
            if (linked)
                fault = count ? linked_run(cache, images, count, pc, &state, &flags) :
                                linked_resume(cache, pc, &state, &flags);
            else if (mode == STACK)
                fault = stack_run_at(cache, pc, code, len, &state, &flags);
            else if (mode == HANDOFF)
                fault = cache_run(cache, code, len, &state);
            else
                fault = function_run_at(cache, pc, code, len, &state, &flags);
            done = !fault;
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

// Read the complete fixture before starting the timer. One cold run installs
// the directory. No worker protocol or guest I/O occurs inside a sample.
static int in_process(Cache *cache) {
    Image images[FUNCTION_SLOTS];
    uint32_t calls;
    uint64_t pc, initial_flags;
    State initial = {0}, expected = {0};
    uint64_t expected_flags = 0, samples[5];
    if (fread(&calls, sizeof calls, 1, stdin) != 1 || !calls || calls > 16777216 ||
        fread(&pc, sizeof pc, 1, stdin) != 1)
        return 2;
    int quantum = getchar();
    int count = read_directory(images, getchar());
    if (quantum < 1 || quantum > MAX_BATCH || !count ||
        fread(&initial_flags, 8, 1, stdin) != 1 || !read_registers(&initial, 1, 1) ||
        fread(initial.ram, 1, RAM_SIZE, stdin) != RAM_SIZE || getchar() != EOF || ferror(stdin))
        return 2;
    for (unsigned trial = 0; trial <= 5; trial++) {
        State state = initial;
        uint64_t flags = initial_flags;
        unsigned done;
        Stats before = cache_stats(cache);
        uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        int status = linked_slice(cache, images, trial ? 0 : count, pc, calls, quantum,
                                  NULL, NULL, &done, &state, &flags);
        uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
        if (status || done != calls) {
            fprintf(stderr, "in-process exit %d after %u calls\n", status, done);
            return 3;
        }
        if (!trial) {
            expected = state;
            expected_flags = flags;
        } else {
            Stats after = cache_stats(cache);
            if (before.translations != after.translations || before.links != after.links ||
                flags != expected_flags || memcmp(&state, &expected, sizeof state))
                return 4;
            samples[trial-1] = elapsed;
        }
    }
    return fwrite(samples, sizeof samples, 1, stdout) != 1 ||
           fwrite(&expected_flags, 8, 1, stdout) != 1 || !write_state(&expected, 1, 1);
}

// Replay captured request frames for one immutable directory. Keep the
// warm results for comparison outside the timed loop. No guest execution,
// protocol parsing, translation or directory changes belong in a sample.
typedef struct {
    State state;
    uint64_t flags;
    unsigned done;
    int status;
} ReplayFrame;

static int replay(Cache *cache) {
    enum { MAX_ROWS = 256, SAMPLES = 5 };
    static ReplayFrame input[MAX_ROWS], warm[MAX_ROWS], output[MAX_ROWS];
    Image images[FUNCTION_SLOTS];
    unsigned limits[MAX_ROWS];
    uint64_t pc, samples[SAMPLES];
    uint16_t rows;
    if (fread(&pc, 8, 1, stdin) != 1)
        return 2;
    int count = read_directory(images, getchar());
    if (!count || fread(&rows, 2, 1, stdin) != 1 || !rows || rows > MAX_ROWS)
        return 2;
    for (unsigned i = 0; i < rows; i++) {
        int limit = getchar();
        State *s = &input[i].state;
        if (limit < 1 || limit > MAX_BATCH || fread(&input[i].flags, 8, 1, stdin) != 1 ||
            !read_registers(s, 1, 1) || fread(s->ram, 1, RAM_SIZE, stdin) != RAM_SIZE)
            return 2;
        limits[i] = (unsigned)limit;
    }
    if (getchar() != EOF || ferror(stdin))
        return 2;

    uint32_t repeats = 1;
    for (unsigned trial = 0; trial <= SAMPLES; trial++) {
        Stats before = cache_stats(cache);
        uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        for (unsigned r = 0; r < repeats; r++) {
            for (unsigned i = 0; i < rows; i++) {
                ReplayFrame *out = &output[i];
                *out = input[i];
                out->status = linked_chain(cache, images, !trial && !i ? count : 0,
                                           pc, limits[i], select_caller, &pc,
                                           &out->done, &out->state, &out->flags);
            }
        }
        uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
        Stats after = cache_stats(cache);
        if (!trial) {
            if (!after.links)
                return 3;
            unsigned attempts = 0;
            for (unsigned i = 0; i < rows; i++)
                attempts += output[i].done + (output[i].status != 0);
            if (!attempts)
                return 3;
            repeats = 1 + 65536 / attempts;
            memcpy(warm, output, rows * sizeof *warm);
        } else {
            if (before.translations != after.translations || before.links != after.links ||
                memcmp(warm, output, rows * sizeof *warm))
                return 4;
            samples[trial-1] = elapsed;
        }
    }
    if (fwrite(&repeats, 4, 1, stdout) != 1 || fwrite(samples, sizeof samples, 1, stdout) != 1)
        return 1;
    for (unsigned i = 0; i < rows; i++) {
        int status = warm[i].status;
        if (putchar(status < 0 ? 'U' : status ? 'F' : 'H') == EOF ||
            putchar(warm[i].done) == EOF || fwrite(&warm[i].flags, 8, 1, stdout) != 1 ||
            !write_state(&warm[i].state, 1, 1))
            return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    enum Mode mode = HANDOFF;
    int timed = 0, replaying = 0;
    if (argc == 2) {
        if (!strcmp(argv[1], "--in-process"))
            timed = 1;
        else if (!strcmp(argv[1], "--replay"))
            replaying = 1;
        else if (!strcmp(argv[1], "--function"))
            mode = FUNCTION;
        else if (!strcmp(argv[1], "--dispatch"))
            mode = DISPATCH;
        else if (!strcmp(argv[1], "--linked-chain"))
            mode = LINKED_CHAIN;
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
    int status = replaying ? replay(cache) : timed ? in_process(cache) :
                 argc == 2 ? worker(cache, mode) : benchmark(cache);
    cache_destroy(cache);
    return status;
}
