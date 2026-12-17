// SPDX-License-Identifier: GPL-2.0-or-later
// Called after a faultable TCG element, with DF set and naturally aligned
// indices. Keep this cold direction out of the forward loop.
static __attribute__((noinline)) void pt_string_reverse(CPUX86State *env,
                                                        unsigned mode,
                                                        unsigned mmu)
{
    unsigned shift = mode & 3;
    bool copy = mode & 4;
    target_ulong mask = (mode & 8) ? UINT32_MAX : ~(target_ulong)0;
    target_ulong *r = env->regs;
    unsigned left = (r[R_ECX] - 1) & 65535;

    while (left >= 16) {
        /* Include the current element. Recheck both translations at
         * every page boundary, including a wrap through address zero. */
        unsigned n = MIN(left, 1 + ((r[R_EDI] & 4095) >> shift));
        void *src = NULL;
        if (copy) {
            n = MIN(n, 1 + ((r[R_ESI] & 4095) >> shift));
            src = tlb_vaddr_to_host(env, r[R_ESI], MMU_DATA_LOAD, mmu);
            if (!src) {
                return;
            }
        }
        void *dst = tlb_vaddr_to_host(env, r[R_EDI], MMU_DATA_STORE, mmu);
        if (!dst) {
            return;
        }
        /* Ordered individual elements preserve physical aliases. */
#define PT_BACKWARD(T) do { \
    T *d = dst, *s = src; \
    T fill = r[R_EAX]; \
    for (int i = 0; i < (int)n; i++) { \
        T value = copy ? qatomic_load_acquire(&s[-i]) : fill; \
        qatomic_store_release(&d[-i], value); \
    } \
} while (0)
        switch (shift) {
        case 0: PT_BACKWARD(uint8_t); break;
        case 1: PT_BACKWARD(uint16_t); break;
        case 2: PT_BACKWARD(uint32_t); break;
        case 3: PT_BACKWARD(uint64_t); break;
        }
#undef PT_BACKWARD
        if (copy) {
            r[R_ESI] = (r[R_ESI] - (n << shift)) & mask;
        }
        r[R_EDI] = (r[R_EDI] - (n << shift)) & mask;
        r[R_ECX] -= n;
        left -= n;
    }
}
