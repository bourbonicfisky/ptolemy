// SPDX-License-Identifier: GPL-2.0-or-later
#include "native-frame.h"
#include "hvf-sse.h"
#include "hvf-watch.h"
#include "kernels.h"
#include <Hypervisor/Hypervisor.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { UNIT = HVF_GRANULE, TEXT = 0x400000, RAM = 0x500000, PARAM = 0x600000,
       PIXELS = 0x800000, MAX_PIXELS = 1920 * 1080, OUTPUT = (MAX_PIXELS * 4 + UNIT-1) & -UNIT };
const Dimensions dimensions[FRAME_COUNT] = {{256,160},{256,160},{1024,640},{1920,1080}};
static const struct { const unsigned char *p; size_t size; } images[] = {
    {ref, sizeof(ref)}, {small, sizeof(small)}, {medium, sizeof(medium)}, {large, sizeof(large)}
};

struct NativeFrame {
    hv_vcpu_t cpu;
    hv_vcpu_exit_t *event;
    bool vm, vcpu;
    X86Memory guest;
    HVFLink links[FRAME_COUNT];
    HVFWatch watch;
    uint32_t *text, *pixels;
    double *params;
};

static bool protect(void *ctx, uint64_t offset, size_t size, bool write)
{
    (void)ctx;
    return hv_vm_protect(RAM + offset, size, HV_MEMORY_READ |
                         (write ? HV_MEMORY_WRITE : 0)) == HV_SUCCESS;
}

void frame_close(NativeFrame *f)
{
    if (!f)
        return;
    if (f->vcpu)
        hv_vcpu_destroy(f->cpu);
    if (f->vm)
        hv_vm_destroy();
    free(f->pixels);
    free(f->params);
    free(f->guest.ram);
    free(f->text);
    free(f);
}

static void *map_region(size_t size, uint64_t ipa, hv_memory_flags_t flags)
{
    void *ptr;
    if (posix_memalign(&ptr, UNIT, size))
        return NULL;
    memset(ptr, 0, size);
    if (hv_vm_map(ptr, ipa, size, flags) != HV_SUCCESS) {
        free(ptr);
        return NULL;
    }
    return ptr;
}

NativeFrame *frame_open(void)
{
    NativeFrame *f = calloc(1, sizeof(*f));
    if (!f || hv_vm_create(NULL) != HV_SUCCESS)
        goto fail;
    f->vm = true;
    f->text = map_region(UNIT, TEXT, HV_MEMORY_READ | HV_MEMORY_EXEC);
    f->params = map_region(UNIT, PARAM, HV_MEMORY_READ);
    f->pixels = map_region(OUTPUT, PIXELS, HV_MEMORY_READ | HV_MEMORY_WRITE);
    f->guest = (X86Memory){map_region(2*UNIT, RAM, HV_MEMORY_READ | HV_MEMORY_WRITE), 2*UNIT, UNIT};
    if (!f->text || !f->params || !f->pixels || !f->guest.ram)
        goto fail;
    // Four user RX x86 pages and one four-level table hierarchy.
    uint8_t *ram = f->guest.ram;
    for (unsigned i = UNIT; i < UNIT + 3 * 4096; i += 4096)
        *(uint64_t *)(ram + i) = (i + 4096) | 7;
    uint64_t *pt = (uint64_t *)(ram + UNIT + 3 * 4096);
    HVFLink *links[FRAME_COUNT];
    for (unsigned i = 0; i < FRAME_COUNT; ++i) {
        uint32_t fields[3]; // x86 entry, length, RIP-relative literal pool
        if (images[i].size < sizeof(fields))
            goto fail;
        size_t end = images[i].size - sizeof(fields);
        memcpy(fields, images[i].p + end, sizeof(fields));
        if (fields[0] > end || fields[1] > end - fields[0] || fields[1] > HVF_REGION_BYTES ||
            fields[2] > end - fields[0] || end - fields[0] - fields[2] != 40)
            goto fail;
        pt[8+i] = (4096*i) | 5;
        memcpy(ram + 4096*i, images[i].p + fields[0], fields[1]);
        links[i] = &f->links[i];
        *links[i] = (HVFLink){ .entry = TEXT + i*4096, .rip = 0x8000 + i*4096,
            .length = fields[1], .split = fields[2], .compile = translate_hvf_scalar,
            .code = f->text + 1024*i, .capacity = 1024 };
    }
    if (!hvf_watch_group(&f->watch, links, FRAME_COUNT, &f->guest, protect, NULL) ||
        hv_vcpu_create(&f->cpu, &f->event, NULL) != HV_SUCCESS)
        goto fail;
    f->vcpu = true;
    if (hv_vcpu_set_trap_debug_exceptions(f->cpu, true) != HV_SUCCESS ||
        hv_vcpu_set_sys_reg(f->cpu, HV_SYS_REG_CPACR_EL1, 3u << 20) != HV_SUCCESS ||
        hv_vcpu_set_reg(f->cpu, HV_REG_FPCR, 0) != HV_SUCCESS)
        goto fail;
    return f;
fail:
    frame_close(f);
    return NULL;
}

static bool execute(NativeFrame *f, unsigned index, uint64_t budget, size_t bytes,
                    unsigned expected, FrameResult *r)
{
    if (!hvf_watch_current(&f->watch, &f->links[index], &f->guest) ||
        !budget || bytes < 4 || bytes > OUTPUT)
        return false;
    hv_vcpu_t cpu = f->cpu;
    if (hv_vcpu_set_reg(cpu, HV_REG_X0, PIXELS) != HV_SUCCESS ||
        hv_vcpu_set_reg(cpu, HV_REG_X13, PARAM) != HV_SUCCESS ||
        hv_vcpu_set_reg(cpu, HV_REG_X14, bytes - 3) != HV_SUCCESS ||
        hv_vcpu_set_reg(cpu, HV_REG_X16, budget) != HV_SUCCESS ||
        hv_vcpu_set_reg(cpu, HV_REG_PC, f->links[index].entry) != HV_SUCCESS ||
        hv_vcpu_set_reg(cpu, HV_REG_CPSR, 0x3c5) != HV_SUCCESS)
        return false;
    uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    do {
        if (hv_vcpu_run(cpu) != HV_SUCCESS)
            return false;
    } while (f->event->reason == HV_EXIT_REASON_CANCELED);
    r->ms = (clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start) / 1e6;
    uint64_t hash;
    if (f->event->reason != HV_EXIT_REASON_EXCEPTION ||
        f->event->exception.syndrome >> 26 != 0x3c ||
        (f->event->exception.syndrome & 65535) != expected ||
        hv_vcpu_get_reg(cpu, HV_REG_X1, &hash) != HV_SUCCESS) {
        fprintf(stderr, "Unexpected exit %d, syndrome %llx\n", f->event->reason,
                (unsigned long long)f->event->exception.syndrome);
        return false;
    }
    r->hash = (uint32_t)hash;
    r->pixels = index == REFERENCE ? NULL : f->pixels;
    return true;
}

static bool render(NativeFrame *f, unsigned index, unsigned aspect, Viewport v, FrameResult *r)
{
    if (!f || !r || index >= FRAME_COUNT || v.zoom < 0.25 || v.zoom > 1e10 ||
        !isfinite(v.zoom) || !isfinite(v.x) || !isfinite(v.y))
        return false;
    Dimensions d = dimensions[index];
    uint64_t count = d.width * d.height;
    double w = 3.0 / v.zoom, h = 2.0 / v.zoom;
    if (aspect == LARGE)
        w = h * d.width / d.height;
    // Per-entry snapshot of the kernel's read-only RIP-relative inputs.
    double inputs[] = {h / d.height, w / d.width, h*0.5 - v.y, w*0.5 - v.x, 4.0};
    memcpy(f->params, inputs, sizeof(inputs));
    return execute(f, index, count * 66 + 1, count * 4, 0, r);
}

bool frame_render(NativeFrame *f, unsigned index, Viewport v, FrameResult *r)
{
    return render(f, index, index, v, r);
}

bool frame_preview(NativeFrame *f, unsigned index, Viewport v, FrameResult *r)
{
    return render(f, SMALL, index, v, r);
}

int frame_benchmark(void)
{
    NativeFrame *f = frame_open();
    if (!f)
        return 1;
    const HVFLink *l = &f->links[REFERENCE];
    for (unsigned i = 0; i < l->length; ++i)
        printf("%02x", l->source.bytes[i]);
    putchar('\n');
    int status = 0;
    for (unsigned i = 0; i < 6; ++i) {
        FrameResult r;
        if (!frame_render(f, REFERENCE, HOME_VIEW, &r) || r.hash != 0x0d8cfcb1) {
            status = 1;
            break;
        }
        if (i)
            printf("%08x %.0f\n", r.hash, r.ms * 1e6);
    }
    frame_close(f);
    return status;
}

static bool compare(NativeFrame *f, unsigned index, Viewport v)
{
    FrameResult r;
    if (!frame_render(f, index, v, &r))
        return false;
    Dimensions d = dimensions[index];
    uint32_t hash = 2166136261u;
    for (unsigned row = 0; row < d.height; ++row) {
        double cy = row * f->params[0] - f->params[2];
        for (unsigned col = 0; col < d.width; ++col) {
            double cx = col * f->params[1] - f->params[3], x = cx, y = cy;
            unsigned n = 1;
            for (; n < 64; ++n) {
                double xx = x*x, yy = y*y;
                if (xx+yy > 4)
                    break;
                y = (x+x)*y + cy;
                x = (xx-yy) + cx;
            }
            if (r.pixels && r.pixels[row*d.width+col] != n)
                return false;
            hash = (hash ^ n) * 16777619u;
        }
    }
    return hash == r.hash;
}

int frame_test(void)
{
    NativeFrame *f = frame_open();
    if (!f) {
        fprintf(stderr, "Unable to initialize the native engine\n");
        return 1;
    }
    int status = 1;
    FrameResult r;
    if (!frame_render(f, REFERENCE, HOME_VIEW, &r) || r.hash != 0x0d8cfcb1 ||
        !execute(f, SMALL, 1, OUTPUT, 1, &r) || !execute(f, SMALL, 5000, 4, 2, &r))
        goto done;
    for (unsigned i = 0; i < FRAME_COUNT; ++i) {
        if (!compare(f, i, HOME_VIEW) || !compare(f, i, (Viewport){-0.74,0.13,125}) ||
            !hvf_watch_current(&f->watch, &f->links[i], &f->guest))
            goto done;
        double times[11];
        for (unsigned j = 0; j < 11; ++j) {
            if (!frame_render(f, i, HOME_VIEW, &r))
                goto done;
            unsigned k = j;
            while (k && times[k-1] > r.ms) {
                times[k] = times[k-1];
                --k;
            }
            times[k] = r.ms;
        }
        printf("Native %ux%u %s %08x median %.4f ms (%zu ARM words)\n",
                dimensions[i].width, dimensions[i].height, i ? "raster" : "hash",
                r.hash, times[5], f->links[i].words);
    }
    puts("PASS translated x86 scalar SSE2, reference pixels, bounded stores and back edges");
    status = 0;
done:
    frame_close(f);
    return status;
}
