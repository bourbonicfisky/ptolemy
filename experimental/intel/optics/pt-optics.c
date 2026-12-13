// SPDX-License-Identifier: GPL-2.0-or-later
// QEMU 10.0.2, trusted x86 test image only. No option ROM or VGA legacy decode.
#include "qemu/osdep.h"
#include "qemu/module.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/pci/pci_device.h"
#include "hw/qdev-properties.h"
#include "migration/vmstate.h"
#include "ui/console.h"
#include "pci-core.h"

#define TYPE_PT_OPTICS "pt-optics"
OBJECT_DECLARE_SIMPLE_TYPE(PtOptics, PT_OPTICS)

struct PtOptics {
    PCIDevice parent_obj;
    PtRadeon *card;
    MemoryRegion regs, vram;
    QemuConsole *console;
    uint8_t *pixels;
    uint8_t dma[PT_DMA_BYTES];
    bool fault, metal;
};

static void pt_irq(void *opaque, int level)
{
    PtOptics *s = opaque;
    pci_set_irq(&s->parent_obj, level);
}

static void pt_written(void *opaque, uint64_t at, size_t n)
{
    PtOptics *s = opaque;
    if (at > sizeof(s->dma) || n > sizeof(s->dma) - at ||
        pci_dma_write(&s->parent_obj, at, s->dma + at, n) != MEMTX_OK) {
        s->fault = true;
    }
}

static uint64_t reg_read(void *opaque, hwaddr addr, unsigned size)
{
    PtOptics *s = opaque;
    uint32_t data = 0;
    pt_optics_config(s->card, s->parent_obj.config);
    if (s->fault || pt_radeon_mmio(s->card, addr, (uint8_t *)&data, size, 0)) {
        return UINT32_MAX;
    }
    return data;
}

static void reg_write(void *opaque, hwaddr addr, uint64_t data, unsigned size)
{
    PtOptics *s = opaque;
    PCIDevice *pci = &s->parent_obj;
    if (s->fault) {
        return;
    }
    // This probe submits synchronously. Snapshot low memory through the
    // PCI address space only on ring submission, never via a host RAM alias.
    if ((addr & ~3ULL) == 0x714) {
        if (!(pci_get_word(pci->config + PCI_COMMAND) & PCI_COMMAND_MASTER)) {
            return;
        }
        if (pci_dma_read(pci, 0, s->dma, sizeof(s->dma)) != MEMTX_OK) {
            s->fault = true;
            return;
        }
    }
    if (pt_radeon_mmio(s->card, addr, (uint8_t *)&data, size, 1) ||
        ((addr & ~3ULL) == 0x714 && !pt_optics_drain(s->card))) {
        s->fault = true;
    }
}

static uint64_t vram_read(void *opaque, hwaddr addr, unsigned size)
{
    PtOptics *s = opaque;
    uint64_t data = 0;
    return pt_radeon_vram(s->card, addr, (uint8_t *)&data, size, 0) ? UINT64_MAX : data;
}

static void vram_write(void *opaque, hwaddr addr, uint64_t data, unsigned size)
{
    PtOptics *s = opaque;
    pt_radeon_vram(s->card, addr, (uint8_t *)&data, size, 1);
}

static const MemoryRegionOps pt_regs = {
    .read = reg_read, .write = reg_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};
static const MemoryRegionOps pt_vram = {
    .read = vram_read, .write = vram_write, .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
};

static void pt_display(void *opaque)
{
    PtOptics *s = opaque;
    DisplaySurface *surface = qemu_console_surface(s->console);
    if (surface_width(surface) != PT_WIDTH || surface_height(surface) != PT_HEIGHT ||
        surface_bits_per_pixel(surface) != 32 || !pt_optics_scan(s->card, s->pixels)) {
        return;
    }
    for (int y = 0; y < PT_HEIGHT; y++) {
        memcpy((uint8_t *)surface_data(surface) + y * surface_stride(surface),
               s->pixels + y * PT_WIDTH * 4, PT_WIDTH * 4);
    }
    dpy_gfx_update_full(s->console);
}

static const GraphicHwOps pt_graphics = { .gfx_update = pt_display };

static void pt_reset(DeviceState *dev)
{
    PtOptics *s = PT_OPTICS(dev);
    memset(s->dma, 0, sizeof(s->dma));
    s->fault = pt_radeon_reset(s->card) != 0;
    pci_set_irq(&s->parent_obj, 0);
}

static void pt_realize(PCIDevice *pci, Error **errp)
{
    PtOptics *s = PT_OPTICS(pci);
    if (s->metal && !pt_optics_has_metal()) {
        error_setg(errp, "Optics requires a visible Metal device");
        return;
    }
    s->card = pt_optics_new(s->metal, s->dma, s, pt_irq, pt_written);
    if (!s->card) {
        error_setg(errp, "Optics initialization failed");
        return;
    }
    pci_config_set_interrupt_pin(pci->config, 1);
    memory_region_init_io(&s->vram, OBJECT(s), &pt_vram, s, "pt-optics.vram", 128 * MiB);
    memory_region_init_io(&s->regs, OBJECT(s), &pt_regs, s, "pt-optics.mmio", 64 * KiB);
    pci_register_bar(pci, 0, PCI_BASE_ADDRESS_MEM_PREFETCH, &s->vram);
    pci_register_bar(pci, 2, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->regs);
    s->pixels = g_malloc0(PT_WIDTH * PT_HEIGHT * 4);
    s->console = graphic_console_init(DEVICE(pci), 0, &pt_graphics, s);
    qemu_console_resize(s->console, PT_WIDTH, PT_HEIGHT);
}

static void pt_exit(PCIDevice *pci)
{
    PtOptics *s = PT_OPTICS(pci);
    graphic_console_close(s->console);
    g_free(s->pixels);
    pt_radeon_close(s->card);
}

static const VMStateDescription pt_vmstate = {
    .name = TYPE_PT_OPTICS, .unmigratable = 1,
};

static const Property pt_properties[] = {
    DEFINE_PROP_BOOL("metal", PtOptics, metal, false),
};

static void pt_class_init(ObjectClass *klass, void *data)
{
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(klass);
    DeviceClass *dc = DEVICE_CLASS(klass);
    pc->realize = pt_realize;
    pc->exit = pt_exit;
    pc->vendor_id = 0x1002;
    pc->device_id = 0x4e44;
    pc->class_id = PCI_CLASS_DISPLAY_OTHER;
    dc->vmsd = &pt_vmstate;
    device_class_set_props(dc, pt_properties);
    dc->hotpluggable = false;
    device_class_set_legacy_reset(dc, pt_reset);
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
}

static const TypeInfo pt_info = {
    .name = TYPE_PT_OPTICS, .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(PtOptics), .class_init = pt_class_init,
    .interfaces = (InterfaceInfo[]) { { INTERFACE_CONVENTIONAL_PCI_DEVICE }, { } },
};

static void pt_register(void)
{
    type_register_static(&pt_info);
}
type_init(pt_register)
