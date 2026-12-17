/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Private x86_64-softmmu MTTCG diagnostic. Include only in cpu-exec.c.
 * The wall timer and ordinary vCPU work callbacks run under the BQL.
 * Collect state on its owner, never read guest memory or log data registers. */
#include "qemu/timer.h"

static __thread uint64_t pt_misses, pt_blocks, pt_translate_ns;
extern __thread uint64_t pt_rep_bytes, pt_copy_bytes, pt_copy_ns, pt_fill_ns;
extern __thread uint64_t pt_copy_calls, pt_fill_calls, pt_empty_calls, pt_empty_ns;
extern __thread uint64_t pt_narrow_bytes, pt_pair_bytes;

extern __thread uint64_t pt_user_rdtsc, pt_user_divl, pt_user_wide_divl;

static struct {
    QEMUTimer *timer;
    char *scanout, *end, *path;
    FILE *out;
    int64_t epoch;
    int64_t pending[64];
} pt_profile;

static void pt_profile_record(CPUState *cpu, run_on_cpu_data unused)
{
    CPUX86State *env = cpu_env(cpu);
    int i = cpu->cpu_index;
    int64_t request = pt_profile.pending[i];
    int64_t now = qemu_clock_get_us(QEMU_CLOCK_REALTIME);
    struct timespec ts;

    pt_profile.pending[i] = 0;
    if (!pt_profile.out || clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)) {
        return;
    }
    uint64_t active = ts.tv_sec * UINT64_C(1000000) + ts.tv_nsec / 1000;
    fprintf(pt_profile.out, "%" PRId64 "\t%d\t%" PRId64 "\t%" PRIu64
            "\t%d\t%d\t%" PRIx64 "\t%" PRIx64 "\t%" PRIu64
            "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64
            "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64
            "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64
            "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64
            "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\n",
            now - pt_profile.epoch, i, now - request, active,
            cpu->halted, env->hflags & HF_CPL_MASK,
            (uint64_t)env->cr[3] >> 12,
            (uint64_t)(env->segs[R_CS].base + env->eip),
            pt_misses, pt_blocks, pt_translate_ns / 1000, pt_rep_bytes,
            pt_copy_bytes, pt_copy_ns / 1000, pt_fill_ns / 1000,
            pt_copy_calls, pt_fill_calls, pt_empty_calls,
            pt_empty_ns / 1000, pt_narrow_bytes, pt_pair_bytes,
            pt_user_rdtsc, pt_user_divl, pt_user_wide_divl);
}

static void pt_profile_tick(void *unused)
{
    int64_t now = qemu_clock_get_us(QEMU_CLOCK_REALTIME);
    CPUState *cpu;
    struct stat st;

    if (!pt_profile.out) {
        if (stat(pt_profile.scanout, &st) || !st.st_size) {
            timer_mod(pt_profile.timer, now + 5000);
            return;
        }
        int fd = open(pt_profile.path, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0 || !(pt_profile.out = fdopen(fd, "w"))) {
            if (fd >= 0) {
                close(fd);
            }
            error_report("Cannot create exclusive guest CPU profile");
            return;
        }
        pt_profile.epoch = now;
        fputs("us\tcpu\tlag_us\tactive_us\thalted\tcpl\tspace\tpc\tmisses"
              "\tblocks\ttranslate_us\trep_bytes"
              "\tcopy_bytes\tcopy_us\tfill_us\tcopy_calls\tfill_calls"
              "\tempty_calls\tempty_us\tnarrow_bytes\tpair_bytes"
              "\tuser_rdtsc\tuser_divl\tuser_wide_divl\n", pt_profile.out);
    }
    if (now - pt_profile.epoch >= 600000000 || !stat(pt_profile.end, &st)) {
        fclose(pt_profile.out);
        pt_profile.out = NULL;
        return;
    }
    CPU_FOREACH(cpu) {
        unsigned i = cpu->cpu_index;
        if (i < ARRAY_SIZE(pt_profile.pending) && !pt_profile.pending[i]) {
            pt_profile.pending[i] = now;
            async_run_on_cpu(cpu, pt_profile_record, RUN_ON_CPU_NULL);
        }
    }
    /* Vary the period to avoid phase locking to audio or vertical blank. */
    timer_mod(pt_profile.timer, now + 3000 + now % 2001);
}

void pt_profile_init(void);
void pt_profile_init(void)
{
    const char *root = g_getenv("PT_GAME_OUTPUT");
    if (pt_profile.timer || !root || !g_path_is_absolute(root) ||
        g_strcmp0(g_getenv("PT_GUEST_PROFILE"), "1")) {
        return;
    }
    pt_profile.scanout = g_build_filename(root, "scanout.tsv", NULL);
    pt_profile.end = g_build_filename(root, "end.log", NULL);
    pt_profile.path = g_build_filename(root, "cpu.tsv", NULL);
    pt_profile.timer = timer_new_us(QEMU_CLOCK_REALTIME, pt_profile_tick, NULL);
    timer_mod(pt_profile.timer, qemu_clock_get_us(QEMU_CLOCK_REALTIME) + 5000);
}
