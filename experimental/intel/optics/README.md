# Optics on the Intel test machine

The two-sector x86 BIOS probe exercises Ptolemy's existing Radeon 9700
command processor from a Q35 VM. It needs no Apple media. Run
`sh test-utm.sh` from the Intel directory. The suite builds a CPU
reference executable and a separate executable linked to the production
Optics Metal renderer. The latter returns 77 when Metal is unavailable.
Use `PT_REQUIRE_METAL=1` to propagate that result.

## What crosses the machine boundary

The disposable VM and the Optics process share 64 MiB of low guest RAM
in the external test directory. A single-request mailbox at physical
0x5000 substitutes for PCI callbacks. The guest writes a 32-bit offset,
data and operation at +4, +8 and +12. It publishes with an atomic exchange
at +0. The host runs the corresponding Optics operation and clears the
request with release ordering. The probe waits before reusing the slot.
These fixed addresses are reserved only in this boot program. Never
use this protocol with a running OS.

* The probe reads a synthetic 1002:4e44 configuration mirror, disables
  PowerPC aperture swapping and programs the PCI GART. A page table at
  0x8000 maps GPU addresses 0x40000000 and 0x40001000 to guest RAM at
  0x9000 and 0xa000. The first page holds PM4 commands, the second
  receives a completion value. VRAM offset 0x8000 is a separate address
  space and holds the 640×480 scanout.
* The guest requests a solid fill, an opaque red triangle and a second
  triangle with 25% blue over red. The latter preserves destination
  alpha. The host drains pending commands before acknowledging the
  ring doorbell. The guest checks the scratch write, ring read pointer,
  and four VRAM samples, including 0xffbf0040 at the overlap.
* The host independently checks all 307200 pixels against integer
  geometry, plus draw, blit, refusal, translation and writeback counters.
  The reference uses tests/optics-draw-reference.c. Metal uses the
  original frontend_metal.mm and renderer.mm without a CPU fallback.

## Snow Leopard driver target

Run the following on a trusted mounted 10.6 DVD to inspect exact
controller and accelerator matches without loading any guest code.

```sh
python3 -B optics/drivers.py "/Volumes/Mac OS X Install DVD/System/Library/Extensions"
```

On the retail 10.6 DVD, ATI1600Controller matches pci1002,71c5 and
ATIRadeonX1000 includes 0x71C51002. Both kexts and the X1000 GA and
OpenGL bundles contain i386 and x86_64 slices. The DVD has no exact
accelerator match for the Optics R300 ID 1002:4e44. These findings
describe the installer extensions, not every later system update.

The X1600 is the first candidate. The current test still sends R300
commands. Changing an ID alone would leave X1600 register, memory,
display and shader behavior unimplemented. The installed UTM QEMU
framework does not export the PCI registration and memory-region hooks
needed for a direct device adapter. A guest-visible device needs a
compatible bus integration, BAR mapping, interrupt delivery, reset and
a tested initialization path for the matching driver. Keep the existing
boot display until that works. Only an accelerated CGL context and
a positive CGDisplayUsesOpenGLAcceleration result in Snow Leopard can
confirm the corresponding guest capabilities.
