# Optics on the Intel test machine

The two-sector x86 BIOS probe exercises Ptolemy's existing Radeon 9700
command processor from a Q35 VM. It needs no Apple media. Run
`sh test-utm.sh` from the Intel directory. The suite builds a CPU
reference executable and a separate executable linked to the production
Optics Metal renderer. The latter returns 77 when Metal is unavailable.
Use `PT_REQUIRE_METAL=1` to propagate that result.

## PCI device on a private QEMU build

The UTM framework lacks the registration hooks needed to add a device.
From experimental/intel, build a separate x86_64 TCG executable with
Apple command line tools, Python 3.12, Ninja, pkg-config, GLib, pixman,
NASM and UTM firmware installed. The script downloads QEMU 10.0.2
(or accepts an absolute path to its tar.xz), verifies its SHA-256 and
installs distlib in a temporary venv. Compilation uses a temporary local
directory for symlinks. The executable, build log and disposable guest
disks use the external VM workspace. UTM remains unchanged.

```sh
sh optics/build-pci.sh
# Set this to the executable in the printed workspace.
export PT_OPTICS_QEMU=/path/to/workspace/qemu-system-x86_64
python3 -B test-optics-pci.py "$PT_OPTICS_QEMU"
python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --metal
PT_REQUIRE_METAL=1 PT_TEST_NAT=1 sh test-utm.sh
```

The build runs the CPU reference test automatically. The combined suite
uses the private executable only for the PCI tests when PT_OPTICS_QEMU
is set. NAT continues to run on the UTM adapter.

* The four-sector x86 program discovers 1002:4e44 and reads the
  firmware-assigned BARs through PCI configuration ports. It checks
  VRAM aliasing across both 64 MiB apertures in BAR0, subword writes,
  and the configuration mirror in the 64 KiB register window in BAR2.
* Twice per boot, the guest triggers a software interrupt, checks PCI
  status and takes INTx through the slave PIC. Its protected-mode
  handler checks the source, acknowledges the card and sends both EOIs.
* With bus mastering disabled the ring must stay idle. Once enabled,
  the guest submits the same packet stream as the mailbox probe and
  verifies DMA fence completion, ring progress and two pixel samples.
  The host compares every RGB pixel of a QMP screen dump against an
  independent geometric reference, then resets the VM and repeats.
  OPTICS_2D_CONTRACT=1 selects the fill byte order used by this guest.

Use only trusted images and one card. The R300 adapter snapshots the
first 64 KiB via PCI DMA on ring submission and writes completions back
through PCI. It assumes synchronous execution and a fixed 640×480
scanout. It has no option ROM, legacy VGA decode or migration support.
A general driver needs DMA beyond this range and display mode handling.

## Original mailbox probe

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

The private executable also registers `pt-optics-x1600-trace`. This
experimental PCIe device exposes RV530 indexed registers and a 512 MiB
aperture with 4 KiB page tables in VRAM. The adapter fetches guest pages
on demand, discards cached mappings on the next submission and writes
completions back over PCI. Use the dedicated Q35 configuration with
2 GiB of low RAM. The device has no option ROM or migration support.

Run these tests from experimental/intel with PT_OPTICS_QEMU set as above.

```sh
python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --x1600
python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --primary
python3 -B test-optics-pci.py "$PT_OPTICS_QEMU" --check-permissions
```

The first test uploads an RV530 fragment program and FP32 constants
through the indexed vector ports. It draws two overlapping triangles,
changes the constant between draws and samples two adjacent texels
using an installer fragment shader on a third triangle. The last two
triangles check a projected alpha mask with separate colour and UV
interpolators and a normalized texture lookup in vertex bypass mode.
A final point sprite copies two columns and two rows of a texture
using the WindowServer bypass stream. The generated coordinates must
override the extra scalar or all four corners sample the same texel.
The guest checks RGBA samples before switching surfaces. It also
appends a second fence in the same mapped ring page and checks that
the next submission sees the new data. Each submission invalidates
its cached PCIe pages. Up to 256 distinct pages are tracked individually.
Larger submissions fall back to clearing the entire page cache. The host
compares the full RGB scanout. The second checks panel power transitions,
1024×768 scanout, virtual raster timing, vertical blank interrupt
delivery and acknowledgement, a framebuffer flip and a clipped ARGB
cursor blended over blue. Snow Leopard programs TX_GART_CNTL to 0x47,
disabling per-page permission checks. Its OpenGL readback target has
a physical address with no access flags. The primary test exercises
this mapping for the fence. Empty slots are always invalid. The third
test checks four rejected mappings, including missing ring read or
fence write access, an empty slot with checks off and an address-only
slot with checks on. Each must fault at the expected GPU address with
no writeback.
All three repeat after reset. Add `--metal` to
exercise the Metal backend. A missing device returns 77.

### Read-only retail installer

Use the normal installer prerequisites and OSK input. Store logs on the
external VM volume. The diagnostic configuration rejects installed disks,
previously built installed EFI drivers and new disk requests.

```sh
export PT_TRACE_X1600=1 PT_RAM_MB=2048 PT_OBSERVE_SECONDS=240
export PT_GPU_DISC=1
sh boot-snow.sh "$INSTALLER" > "$LOGDIR/secondary.log" 2>&1
python3 optics/check-boot.py "$LOGDIR/secondary.log"
PT_RV_BOOT=1 sh boot-snow.sh "$INSTALLER" > "$LOGDIR/primary.log" 2>&1
python3 optics/check-boot.py --primary "$LOGDIR/primary.log"
```

For the optional CPU experiment, rebuild the private emulator with
`optics/build-pci.sh` and point PT_OPTICS_QEMU at the new binary. With
the installer exports above, run

```sh
PT_SNOW_IDLE=1 PT_CPU_SAMPLE=1 PT_RV_BOOT=1 PT_RV_METAL=1 \
    sh boot-snow.sh "$INSTALLER" > "$LOGDIR/idle.log" 2>&1
python3 optics/check-boot.py --metal "$LOGDIR/idle.log"
grep '^CPU_SAMPLE ' "$LOGDIR/idle.log"
```

PT_SNOW_IDLE removes the default `idlehalt=0` boot argument and enables
`core2duo,pt-snow-idle=on`. Under multi-threaded TCG, MWAIT with ECX=1
can sleep until a vCPU kick or a requested 1 ms timeout. The timeout
allows the guest to recheck memory because TCG lacks MONITOR store
tracking. Host scheduling can delay wakeups. Leave the option off for
stock QEMU. The build runs `test-snow-idle.py` to check fault behavior.

PT_CPU_SAMPLE independently logs elapsed seconds, cumulative QEMU CPU
time, recent CPU percent and resident KiB about every five seconds.
For average CPU percent, divide the change in CPU seconds by the change
in elapsed seconds and multiply by 100. One fully busy host core is 100%.

The secondary configuration retains standard VGA. PT_RV_BOOT redirects
the EFI framebuffer to slot 3 and supplies a preferred 1024×768 EDID.
The primary check requires an attached AppleDisplay, matching firmware
and kernel framebuffer addresses, PLL readbacks, a completed draw and WindowServer with
fontd in the last sample. ReportCrash can run during normal installation.
A Darwin mount alone says nothing about the GUI.

With standard VGA and the secondary ATI device, the retail installer
reaches the language chooser. The ATI driver submits commands and
completes writebacks. Keep the CPU aperture little-endian from reset.
Snow Leopard populates page tables before programming SURFACE_CNTL. With
the primary ATI display, initialize the shader and memory clocks before
mode selection. The previous 27 MHz defaults prevented the driver from
using the 65 MHz display mode. With 486 and 405 MHz clocks the retail
installer gets past menu bar creation and submits draws to 1024-wide
targets. RV530 uses unbiased scissor coordinates. The previous R300
offset of 1440 discarded the entire rectangle. The RV530
path translates single-target multiply and move operations, normalized
and unscaled 2D texture reads, and projected alpha masks to the shared
shader decoder. It rejects unsupported instruction ranges and partial
texture writes that would lose a live channel.

Opening the installer Utilities menu exercises a nine-tap filter.
Optics translates the coordinate arithmetic, groups of unscaled
lookups and weighted sums into consecutive US nodes. It reserves
temporaries 16 through 31 for normalized coordinates and rejects
dependent lookups within a group. The GL passthrough vertex program
uses slots 1022 and 1023. Short straight-line programs in high slots
are relocated to the decoder's 256-instruction window. The test in
test-r500.c covers high slots, installer texture programs, sample
positions, CPU results and MSL source generation.
The strict test-utm.sh suite also runs the X1600 pixel test on Metal.
Use the following commands to check the actual installer workload.

```sh
PT_RV_BOOT=1 PT_RV_METAL=1 sh boot-snow.sh "$INSTALLER" > "$LOGDIR/metal.log" 2>&1
python3 optics/check-boot.py --metal "$LOGDIR/metal.log"
```

The Metal check includes the primary checks and requires the renderer
to report draws, passes, submitted batches and positive GPU time after
a ring drain. A failed renderer or unsupported work fails the check.
The first 4096 ring reports are sampled independently of the
8192-access register trace. Metal counters are sampled when the draw
count changes, at every 32nd report after drawing starts and on failure.

### Guest rendering checks

PT_GPU_DISC adds a second read-only ISO. In the installer Terminal run
`/Volumes/PTGPU/guest-gl` for the baseline and `/Volumes/PTGPU/guest-gpu`
for the strict check. The latter requires Quartz Extreme on the main
display, an accelerated CGL pixel format with recovery disabled, a red
OpenGL rectangle and cyan output from Core Image CIColorInvert. Both
readbacks check all 1024 pixels. The Core Image input, working
space and output use Generic RGB Linear so display profile conversion
does not change the expected byte values. A software renderer cannot satisfy the
CGL requirement. To verify host GPU execution, repeat with PT_RV_METAL=1
and correlate guest results with Metal draw activity. A hardware CGL
context alone cannot prove where every filter ran.

On the retail 10.6 installer the primary Metal configuration reached
Terminal through the Utilities menu. The strict check reported Quartz
Extreme enabled, ATI Radeon X1600 OpenGL Engine 2.0 ATI-1.6.0 and
passed both readbacks on two cold boots. The Metal counters include
WindowServer and Terminal. The result covers this installer and filter,
with installed systems and broader application compatibility still open.
