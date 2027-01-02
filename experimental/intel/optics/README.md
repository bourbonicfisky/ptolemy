# Optics on the Intel test machine

The two-sector x86 BIOS probe exercises Ptolemy's existing Radeon 9700
command processor from a Q35 VM. It needs no Apple media. Run
`sh test-utm.sh` from the Intel directory. The suite builds a CPU
reference executable and a separate executable linked to the production
Optics Metal renderer. The latter returns 77 when Metal is unavailable.
Use `PT_REQUIRE_METAL=1` to propagate that result.

## Installed Snow Leopard test

Use an offline standalone QCOW2 on a non-startup volume. The source stays
read-only. Closing the guest discards all changes, including Setup Assistant
progress. With PT_OPTICS_QEMU and PT_OSK_FILE configured, run

```sh
PT_WINDOW=1 PT_SNAPSHOT=1 PT_TARGET="/path/to/Snow.qcow2" \
PT_TRACE_X1600=1 PT_RV_BOOT=1 PT_RV_METAL=1 \
PT_SNOW_IDLE=1 PT_SNOW_JIT=1 PT_AUDIO=1 PT_NETWORK=isolated \
sh boot-snow.sh --installed
```

Build 75 reached the Welcome country selector with strict rendering enabled.
The installed 10A433 trace recorded 1,024 Metal draws, 395 blits, zero
refusals and zero translation faults. The earlier build skipped 671
operations in the same scene. Build 91 re-enabled PT_RV_DEGRADED=1 for bundled
installed snapshots after an unsupported shader stopped all Finder
updates in strict mode. Installers and diagnostic runs remain strict.
Skipped draws are still defects and the strict validation must report them.

The [RV530 translator](../../../src/optics/r500_lower.h) groups dependent
texture reads into US nodes, preserves partially written channels, and
handles lookup tables, dot products and sparse vertex inputs. Its limits
include three groups of eight samples at most, sixteen total reads, and
64 ALU operations after lowering. The [tests](test-r500.c) exercise three
WindowServer programs, intermediate lookup coordinates, transformed colors,
sparse register packing, malformed inputs and Metal source generation.
See the build 81 results below for the configured desktop.

With PT_AUDIO=1 the Intel-99 private engine presents Ptolemy USB Audio
as 44,100 Hz, 16-bit stereo. Each USB millisecond carries 44 or 45 frames.
The mixer runs every 2.5 ms and resamples to the current Mac stereo
output rate. The private CoreAudio driver reads the Mac format and
buffer size without changing either. Choose a stereo output before
launch. Restart after switching to a device with a different sample rate.
The standalone upstream engine still uses 48 kHz USB audio.
Use `python3 -B optics/check-boot.py --metal --audio "$LOG"` to require
driver and stream registration and reject logged clock jumps, clipping
errors and overruns. The concurrent installed test had two guest clock
warnings. The solo repeat passed both checks, with 1,032 draws, 398 blits
and no timing errors logged. This diagnostic cannot certify audible quality
or A/V alignment.

PT_SNOW_JIT enables forward REP MOVS/STOS batching in 64-bit mode.
PT_SNOW_DIV=1 separately enables experimental unsigned DIV for 32 and
64 bits. The normal helper handles zero divisors and nonzero high halves.
With PT_GPU_DISC=1 run `/Volumes/PTGPU/guest-core` in Terminal.
Run `/Volumes/PTGPU/guest-launch` from the read-only retail installer.
It times the system Disk Utility executable until its startup log message
and waits for the app to quit. This avoids Launch Services in the installer.
Window visibility and responsiveness can occur at different times.

### Snow Leopard 10.6.8 startup

On the native primary display, the ATI driver checks AVIVO DC_LUT_RW_INDEX
(0x6488) after writing each color. Leaving the index at its last programmed
value makes WindowServer and the driver's interrupt work loop poll until
timeout. A symptom is a long blue or black screen after the system disk
is already mounted, sometimes with a responsive cursor.

For a regression check, boot a copy of a 10.6.8 disk at 1920×1080 with two
processors and 128 MiB of VRAM. Time to a populated Finder window and check
the final `Optics probes` register count. The failing boot made about
85 million register accesses. A corrected boot made under 300,000 before
the test stopped at the desktop. The count includes other device traffic
and depends on when the test ends. Run `test-native-optics.sh` to check
index advance, wrap and reset on every supported panel size.

## Strict desktop rendering on build 81

The configured retail 10.6 disk reached Finder, the menu bar, the Dock
and Terminal with X1600 Metal enabled and degraded rendering disabled.
Use the installed snapshot command above with PT_GPU_DISC=1, PT_NETWORK=none
and audio disabled to reproduce the offline check. Run `/Volumes/PTGPU/guest-gpu`
and `/Volumes/PTGPU/guest-apps` in the logged-in guest. Check the host log
after exit with `python3 optics/check-boot.py --desktop --metal LOG`.

The first run reported Quartz Extreme enabled, ATI Radeon X1600 OpenGL
Engine 2.0 ATI-1.6.0, and passing OpenGL rectangle and Core Image
CIColorInvert readbacks. Finder listing and five TextEdit launches
also passed. The host recorded timed Metal activity. The last sampled
ring report showed 6,690 draws, 918 blits, zero refusals and zero faults.
A second cold boot passed the same checks with 6,714 draws, 999 blits,
zero refusals and zero faults in the last report. Counters are periodic
samples. This covers the tested applications
and filter only. Use standard video if another shader stalls the display.

The [decoder](../../../src/optics/foundation/shader_decode.c) handles
unscaled multi-tap RV530 programs that exceed the older bank translator's
capabilities. It preserves channel selection, paired alpha sources and
inline constants. The direct path accepts up to 64 straight-line
instructions, uses T30 and T31 for intermediate results and reserves
C31, C30 and C29 for inverse dimensions on texture units 0, 1 and 2.
The [Metal regression](test-desktop.swift) compares a captured 24-instruction
filter with the CPU evaluator using two differently sized textures.
The separate alpha mask test checks that an alpha-only write leaves
the next texture's XY coordinates intact.

## Earlier strict desktop rendering on build 79

The logged-in retail 10.6 desktop reached the wallpaper and Dock. The
menu bar was still absent when the ring stopped at 372 draws, 144 blits,
one rejected US program and zero faults. The desktop check correctly
failed. Draw counts vary with launch order and are diagnostic only.
Build 81 resolves this captured refusal.

The translator now supports horizontal and vertical derivatives in Metal
fragment shaders. CPU and compute tests reject these before execution
because they lack neighboring fragments. The RV530 lookup paths support
two alternative pairs of row centers, normalized coordinates on unit
zero, masked identity moves, RGB zero and XY0W dot products. The vertex
conditional mux selects B where A equals zero and C elsewhere, per
component. The generated Metal kernel and reference evaluator both
produced (1, 2, 7, 8) for the mixed-sign test. See
[AMD R5xx acceleration, sections 7.5.4 and 8](https://r500.idk.st/doc/R5xx_Acceleration_v1.5.pdf)
and [the Mesa RV530 opcode mapping](https://fossies.org/linux/mesa/src/gallium/drivers/r300/compiler/r500_fragprog_emit.c).

## Finder and TextEdit measurements

After completing setup on a separate writable test disk, shut it down
and boot the configured disk with standard video for CPU comparisons.
Use the private emulator with PT_OPTICS_QEMU and PT_OSK_FILE configured.

```sh
PT_WINDOW=1 PT_SNAPSHOT=1 PT_TARGET="/path/to/Snow.qcow2" \
PT_CPU_ONLY=1 PT_RAM_MB=2048 PT_SNOW_IDLE=1 PT_SNOW_JIT=1 \
PT_GPU_DISC=1 PT_NETWORK=none sh boot-snow.sh --installed
```

In the logged-in guest, leave TextEdit closed and run
`/Volumes/PTGPU/guest-apps` from Terminal. The probe rejects root sessions.
It times five batches of five Finder requests for the names of items in
Applications after a warmup. It also starts TextEdit, requests a blank
document if needed, checks the window count and quits between launches.
Leave TextEdit alone until the probe finishes. The first launch and four
repeats are reported in guest milliseconds. This measures Apple event
responses, which can precede a fully painted window.

Compare sequential boots of the same snapshot with PT_SNOW_JIT set to
0 and 1. Keep the same disk, RAM, CPU count, display and idle settings.
A run without a final PASS is incomplete.

### Optional Geekbench 2 trial

Set PT_GEEKBENCH_ZIP to the absolute path of the unmodified Mac ZIP
from [Primate Labs](https://www.geekbench.com/legacy/) alongside
PT_GPU_DISC=1. The archive stays on the read-only diagnostic disc.
For the 10.6 retail guest use version 2.4.3. In guest Terminal run

```sh
ditto -x -k /Volumes/PTGPU/gb.zip /tmp/gb
open /tmp/gb/Geekbench.app
```

Choose Later and run Intel (32-bit). Keep networking off. The tryout
requires an online submission to view a score. A workload's elapsed time
is not a Geekbench score.

The same offline check works with Geekbench 3 on 10.6.8. Select Intel
(32-bit) and check that the progress sheet reaches “Uploading results”.
The trial will time out there on an isolated network. A virtual CPU stop
during a workload is a failure. The native CPU tests exercise 16-bit
SHRD/SHLD and the user-mode segment reloads used by 32-bit context
restores. Both trial editions require registration for 64-bit runs.

## PCI device on a private QEMU build

The UTM framework lacks the registration hooks needed to add a device.
From experimental/intel, build a separate x86_64 TCG executable with
Apple command line tools, Python 3.12, Ninja, pkg-config, GLib, pixman, libslirp,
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
is set. The standard network tests use the UTM adapter.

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
2 GiB of low RAM. The launcher defaults to four cores and 4 GiB total.
Q35 maps the additional RAM above the PCI hole. The device has no
option ROM or migration support.

The bundled X1600 launcher uses PT_SHARED_SCANOUT=1 for a single
XRGB frame shared with the display helper. Intel-108 accepts 1024×768,
1280×800, 1600×900 and 1920×1080. Set PT_RESOLUTION before boot. Intel-98 picks
the largest tested mode that fits the chosen Mac display profile.
The command line still
defaults to 1024×768. Firmware and the device use the same preferred
timing in rv-modes.h. The frame length must match before scanout and
the cursor plane follows the last desktop pixel. The producer waits
for the consumer to release that frame before publishing again. Input
wakes the monitor loop independently of the frame timer. Only successive
motion events can be merged across a burst of mouse input.

The matching bundled engine also accepts PT_DIRECT_POINTER=1 with
PT_SHARED_SCANOUT=1. A private pipe carries four native UInt16 values
per sample on the little-endian Mac host (x, y, action, reserved zero).
Actions 0 through 6 are motion, left press/release, right press/release
and wheel up/down. The Swift writer and emulator both collapse consecutive
moves. The monitor still selects the absolute USB tablet. Other builds
retain the monitor input path. Command-W opens the host power-off prompt.

Build 95 requests a 1 ms interval for the full-speed USB tablet on OHCI.
The private engine patch leaves the mouse, keyboard and high-speed tablet
descriptors unchanged. In separate instrumented boots the median time from
the emulator reading a button transition to filling the USB report was
3.75 ms at the old interval and 1.10 ms at the new one (64 reports each).
On the first click in those boots the first observed GPU command submission
came 563 and 558 ms after input respectively. This includes any activity
from other processes. It cannot identify which part of macOS was waiting.

For quiet installed snapshots the launcher also advances the firmware
countdown. A private serial pipe sends one space only while the OVMF shell
shows the 5 or 4 second startup.nsh prompt. If the prompt differs or the
first ten seconds elapse, the shell follows its usual countdown. Verbose
diagnostics and DVD installs retain the file-only serial log.

With PT_NATIVE_CURSOR=1 the bundled engine appends a 64×64 premultiplied
BGRA cursor plane to the shared frame. The first four native 32-bit words
of the header are the ownership state, the packed width and height (width
in the upper 16 bits, zero for no plane), and the signed left and top
coordinates. One publication covers both planes. The preview copies the
cursor before releasing the producer even if the desktop did not change.
AppKit supplies local movement and the view releases held buttons on focus
loss. The original frame length still selects a composited cursor for old
clients. QMP screenshots always include the guest hardware cursor.

With PT_FRAME_NOTIFY=1 the producer signals a private nonblocking pipe
after publishing the shared frame. The display reads it on the main queue.
A button or wheel transition requests an 8 ms scanout period for 100 ms.
Motion alone leaves the usual 16 ms period unchanged. A 100 ms timer
checks for missed notifications, window closure, and clipboard work.
The older delivery mode polls at 60 Hz.

PT_SNOW_QUIET=1 applies to the bundled installed desktop. It keeps serial
diagnostics, removes verbose console boot, and displays a startup indicator
until the first nonblack frame. The launcher sends a per-session show
request to the running window for the sidebar action.

Run the display helper with --pointer-test to check cursor publication,
unchanged frames, focus release, letterboxing and wheel direction without
opening a window. When testing display changes, check the live window in addition to
--metal-test. The latter reads a texture before AppKit composition.
Verify the menu bar is at the top, click the Apple menu, and select
About This Mac. The Dock must remain at the bottom in the test image.
Use an offline disposable snapshot for this check.

### Apple menu response time

Build 94 wakes the display reader when the device publishes a frame.
It also checks for new guest pixels every 8 ms for 100 ms after a button
or wheel event, then resumes the usual 16 ms interval. The comparison
below measures both changes together.

Four offline boots used polling (93), notifications (94) twice, then
polling (94). All 128 expected transitions were observed. Excluding the
first open and close of each boot leaves 30 samples per cell in the table.

| Median time to guest pixels | Polling | Notifications |
| --- | ---: | ---: |
| Open Apple menu | 100.0 ms | 87.7 ms |
| Dismiss Apple menu | 133.3 ms | 121.9 ms |

The first opening took 567–617 ms across all four runs. The menu bar
appeared 35.1–35.7 seconds after the display reader started. These
[raw samples](../SNOW-MENU-SAMPLES.csv) cover the guest response to
scripted clicks. They exclude AppKit event routing and presentation on
the Mac display.

Two subsequent build 95 boots used the faster tablet and early firmware
start. The menu bar appeared at 32.83 and 30.93 seconds, compared with
35.18 and 35.14 seconds for the two notification runs on build 94.
The [stationary click samples](../SNOW-INPUT-SAMPLES.csv) gave build 95
repeat medians of 84.2 ms to open and 117.1 ms to dismiss. All 64
transitions registered. The first openings took 572 and 606 ms.
These small differences in click times overlap run-to-run variation.
The two builds ran in separate batches, with two boots per build.

Build 96 shortens the vCPU waits during input and startup. See the
[boot, input and host CPU measurements](../CPU-RESULTS.md#build-96-guest-wakeups).

From experimental/intel, set PT_OPTICS_QEMU to the build 97 engine
and PT_OSK_FILE to the local test file. Use the disposable 10.6 desktop
with automatic login, stock wallpaper and menu bar. Add
PT_INTERACTION_MOTION=1 and PT_RESOLUTION=1600x900 to exercise widescreen
cursor sweeps. Both widescreen sizes passed 32 transitions each on the
test desktop. A 1920×1080 experiment produced an almost transparent
menu bar and failed the interaction check, so it is excluded.
This source-only test compiles a separate display reader. It never opens
a host window. All clicks go to the guest tablet in the snapshot.

```sh
PT_WINDOW=1 PT_SNAPSHOT=1 PT_TARGET="/path/to/Snow.qcow2" \
PT_TRACE_X1600=1 PT_RV_BOOT=1 PT_RV_METAL=1 PT_RV_DEGRADED=1 \
PT_SNOW_IDLE=1 PT_SNOW_JIT=1 PT_NETWORK=none PT_SNOW_QUIET=1 \
PT_SHARED_SCANOUT=1 PT_DIRECT_POINTER=1 PT_NATIVE_CURSOR=1 \
PT_FRAME_NOTIFY=1 PT_INTERACTION_TEST=1 PT_CPU_SAMPLE=1 PT_OBSERVE_SECONDS=65 \
PT_RAM_MB=4096 PT_CPUS=4 sh boot-snow.sh --installed
```

Repeat with PT_FRAME_NOTIFY=0 for polling. The test waits five seconds
after detecting the menu bar, then clicks the Apple icon 32 times.
Each INTERACTION time runs from submitting mouse-down to observing the
expected guest pixels. Mouse-up is scheduled after 65 ms. The elapsed
time includes any guest animation up to the threshold. The test fails
if any transition takes over four seconds or the sequence is incomplete.
Save the combined output and run
`python3 -B optics/check-boot.py --metal --interaction stationary LOG`.
This checks graphics and desktop startup, verifies all click transitions
and reports first and repeat timings. Hardware display and user perception
are outside this test.

Add PT_INTERACTION_MOTION=1 for a separate test of the window's coordinate
mapping and short clicks. Before each opening the probe moves from the
desktop to the Apple icon over 360 ms and clicks without pausing. It
requests a 20 ms hold for both opening and dismissal. Each sweep must
produce at least six intermediate cursor positions and end with the arrow
at the icon. Keep these timings separate from the stationary test.
Build 95 passed all 16 sweeps with 20–22 distinct intermediate positions
per sweep and all 32 expected menu transitions. Validate these runs with
`--interaction motion` in place of `--interaction stationary`. This exercises the Swift
coordinate mapper, tablet transport and guest cursor plane. It does not
generate Mac window events or measure the visible native cursor.

### Device tests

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

### ARM64 vector translation

Build the private QEMU on Apple silicon with `sh optics/build-pci.sh`
from `experimental/intel`. Use that build for PT_OPTICS_QEMU. With
the usual installer media and PT_OSK_FILE configured, run

```sh
PT_SNOW_JIT=1 PT_SNOW_IDLE=1 PT_TRACE_X1600=1 PT_RV_BOOT=1 PT_RV_METAL=1 \
    PT_GPU_DISC=1 PT_WINDOW=1 sh boot-snow.sh "$INSTALLER"
```

PT_SNOW_JIT enables the `pt-snow-jit` CPU property independently of
PT_SNOW_IDLE. Both default off and require the disposable X1600 path.
QEMU decodes legacy XMM instructions and handles guest memory and
faults. The new TCG vector operation passes allocated host registers to
Ptolemy's ARM64 emitter for 26 legacy XMM operations.

- Eight high and low PUNPCK variants, PAVGB, PAVGW and PSHUFB
- SHUFPD, PSHUFD, PSHUFLW, PSHUFHW, PALIGNR, PSRLDQ and PSLLDQ
- PMADDWD, PMULHW, PMULHUW, PACKSSDW and PACKUSWB
- PMOVMSKB, MOVMSKPS and MOVMSKPD

On AArch64, the same switch also enables separate helpers for legacy
SSE and SSE2 ADD, SUB and MUL in scalar SS and SD and packed PS and PD forms. These use host
floating point only for nearest-even with sticky inexact already set.
All operands must fall inside the normal exponent ranges documented in
[pt-sse-fp.h](../jit/pt-sse-fp.h). One exceptional lane sends the whole
operation to the original QEMU helper before any result is stored.
The UCOMISD helper also uses a native comparison for bounded normal
operands. It falls back for exceptional inputs and signed zeros.
Fast-math builds skip these optimizations.

Run `python3 -B compare-mandelbrot.py BASELINE CANDIDATE --pairs 20`
from experimental/intel with two private emulator paths. The harness
reverses boot order each pair, checks every pass against the guest-fp
hash, and records five warm host intervals in nanoseconds per boot.
It uses a separate SSE2 assembly implementation on one vCPU without
Snow Leopard. Compare those numbers only within this harness.

Run `python3 -B test-snow-jit.py "$PT_OPTICS_QEMU" --fp-only --rounds 4`
from experimental/intel for differential checks and warm loop timings.
With PT_GPU_DISC=1, run `/Volumes/PTGPU/guest-fp` in Snow Leopard's
Terminal for the checksummed application kernels. Compare the medians
of five timed passes after the warmup. A checksum failure invalidates
the timing run.

The backend uses its reserved V31 as scratch to preserve inputs when
registers overlap. MMX, VEX and other opcodes retain their existing
translations. The standalone JIT suite checks all 256 immediate values
for each of the seven shuffle, alignment and shift operations with three
destination register assignments. It also checks all 65,556 possible
sign masks for byte, single-precision and double-precision lanes. The
mask instructions use a scalar destination and a vector source. The
emulator regression test combines packed addition, XOR and mask extraction
and checks both CPU modes against an independent byte calculation.

A `pt-jit translated` log line records the first translation of each
selected opcode per process. This reports translation coverage only.
Run `python3 -B test-snow-jit.py "$PT_OPTICS_QEMU"` for an on/off
comparison of guest results, or add `--rounds 4` to time the vector loop.
See [CPU results](../CPU-RESULTS.md#integrated-arm64-vector-translation).

### Read-only retail installer

Use the normal installer prerequisites and OSK input. Store logs on the
external VM volume. The diagnostic configuration rejects writable targets,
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
can sleep until a vCPU kick or a requested 1 ms timeout. With direct
input and frame notifications, build 96 requests 90 µs during the first
30 seconds of quiet startup and for 160 ms after clicks, scrolls or
drag movements. Hover alone does not extend that window. The timeout
allows the guest to recheck memory because TCG lacks MONITOR store
tracking. Host scheduling can delay wakeups. Leave the option off for
stock QEMU. The build runs `test-snow-idle.py` to check fault behavior.

PT_CPU_SAMPLE independently logs elapsed seconds, cumulative QEMU CPU
time, recent CPU percent and resident KiB about every five seconds.
For average CPU percent, divide the change in CPU seconds by the change
in elapsed seconds and multiply by 100. One fully busy host core is 100%.

The secondary configuration retains standard VGA. PT_RV_BOOT redirects
the EFI framebuffer to slot 3 and supplies the selected panel EDID.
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

### Guest CPU text indexing check

With PT_GPU_DISC=1, run `/Volumes/PTGPU/guest-lines` in the guest
Terminal. This builds a newline index for 1 MiB of deterministic ASCII
text in memory. The SSE2 loop compares 16 bytes at a time and extracts
the match mask with PMOVMSKB. It verifies all line offsets against a
scalar pass before timing seven groups of 32 scans. For an on/off test,
keep the same emulator binary and change only PT_SNOW_JIT between boots.
The guest clock excludes input generation, verification and disk I/O.

### Guest CPU blending check

With PT_GPU_DISC=1, run `/Volumes/PTGPU/guest-blend` in Snow Leopard
Terminal. It compares every byte of a 1024×768 premultiplied RGBA blend
against a scalar reference before reporting five guest-clock times.
Each sample averages 12 frames. To compare CPU paths, keep the same
emulator and guest options and switch only PT_SNOW_JIT between boots.
This CPU-only loop excludes display, GPU and window compositing costs.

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
with the installed desktop covered separately above.


### Intel-100 full-screen display regression

A 1600×900 Snow Leopard OpenGL capture changed GRPH_CONTROL from
0x00100002 to 0x00300002 while pitch, address and pixel width stayed
constant. The old flip check stopped presenting every frame even
after the context released the display. The private X1600 adapter accepts
both values and the firmware value 2. The existing pitch, format and
VRAM bounds checks still reject unknown layouts.

Run `test-optics-pci.py --primary` against the engine to compare
all 786,432 pixels on boot and reset for both layouts. For a desktop
check, set PT_GPU_DISC=1 on an installed snapshot and run
`/Volumes/PTGPU/guest-fullscreen` from Snow Leopard Terminal. Expect a
red-orange screen for about three seconds followed by the desktop,
30/30 pixel checks and zero GL and display release errors. This probe
does not exercise a game's shaders.

Intel-102 also tests a switch to 800×600 with an 832-pixel row pitch.
The PCI test compares all 480,000 visible pixels before and after reset.
Halo Universal switches from the 1600×900 desktop to this mode. The
Control-Command-G capture shortcut uses a separate relative USB mouse
for the game. Switching modes releases capture.

In Intel-103, the RV530 decoder also accepts normalized 2D reads in
straight-line multi-texture programs on units 0 through 3. Only pixel
coordinates use reciprocal sizes in constants 31 through 29. The
normalized_reads test in test-r500.c exercises four samplers, masked
writes, input coordinates and Metal code generation. It checks that
the decoder still refuses a pixel-coordinate read on unit 3 and a read
of XY overwritten in the same group. This leaves other texture routes
and dependent reads unresolved.

The decoder has since been extended to all sixteen units, and the draw
builder to twelve interpolated inputs instead of eight. A TEXKILL may test a
register that an earlier lookup of its group writes: it reads the value
from before the group. BioShock needs all three. A float render target
sampled in its own format is now a view of the Metal texture, as the 8-bit
formats were. Float targets still hold 8 bits a channel in Metal, so
values above one clamp and dark gradients show steps.

Intel-104 expands straight-line RV530 programs to include projected
lookups, XYZ coordinates, destination swizzles and partial writes.
The decoder stages a sample in T30 when it must merge channels.
It tracks individual pending channels so writing ZW preserves a later
XY lookup in the same group. Overlapping reads still fail. T31 remains
reserved for conversion from pixel coordinates. The fast bank path
skips programs with samplers above unit 1 and the raw decoder handles
those programs. A six-word upload invalidates the cached program on
the first and last word. Incomplete instructions cannot execute.

The routed_reads test checks the sample coordinates, component routing,
RGB and alpha scales, DP3, DP4, DP2ADD, incomplete uploads and unsupported
encodings. It also exercises Metal source generation. See the
[game benchmarks](../GAME-BENCHMARKS.md) for end-to-end results.

### RV530 shader warm-up and register uploads

Intel-105 retains up to 768 Metal libraries from the existing program
store and stages up to 256 recent render pipelines. The startup pass
revalidates saved shader words and routes. Only an exact match of both
programs, interfaces and route consumes a staged pipeline. Failed or
absent entries follow the usual draw path. Background compilation stays
bounded to four requests. Set `OPTICS_PROGRAM_CACHE=0` before launch to
disable the store. With `OPTICS_DRAW_LOG` enabled the emulator logs
pipeline reuse at powers of two.

Intel-106 handles RV530 type-0 packets in the 0x2200–0x22dc and
0x4000–0x4dfc ranges directly. All writes still update the register
mirror and the indexed shader state. Packets crossing a range boundary,
other devices, register logging, tracing and diagnostics keep the
individual write path. The packet test compares the two paths across
both ranges, including a partial program, repeated writes, port overflow
and a packet crossing into the color target registers. From the Intel
directory, with an absolute path to a new test executable, run

```sh
sh optics/build.sh "$out" packets
"$out"
```

### Intel-110 game performance

The private x86 engine uses a 15-bit per-vCPU translation jump cache.
At 16 bytes per entry this adds 448 KiB per vCPU compared with the
12-bit cache. The existing PC, segment, translation flag and validity
checks still apply. QEMU derives the page invalidation range from the
same bit count. The larger cache also costs more to clear on a full
flush.

The shared Metal executor selects the common RGBA8 and BGRA8 write-back
paths once per export, including dirty row ranges and RAM targets.
The other formats use the existing scalar packer. The Metal colour
test checks RGBA, explicit BGRA and the default BGRA layout, including
the bytes outside the drawn area. In a separate 80-iteration host test
the 1920×1080 BGRA loop alone took 0.14 ms per export compared with
3.42 ms for the original per-pixel loop. See the [game benchmarks](../GAME-BENCHMARKS.md)
for guest timings.

### Intel-113 frame timing

The x86 engine keeps PC-relative translation and the 15-bit jump cache.
The lookup helper can inline the current translation flags. Its checks for
single stepping, one-instruction blocks and disabled chaining still apply.
The JIT test rewrites a displacement through a second mapping and checks
the result through both virtual addresses, including a page-crossing LEA.

The Metal executor retains the completed readback while it packs guest
pixels directly from the shared buffer. It uses the Metal row stride for
padded rows and packs only the rows requested. The existing copy API still
returns tightly packed data. VRAM exports can reuse one allocation up to
16 MiB per executor. Each export takes ownership of its buffer until the
I/O callback returns. The scale tests check pending reads and compare the
completed view to a tight copy at an odd width.

To profile an offline validation run, set `OPTICS_RATE=1` and save the
launcher output locally. Pass `--optics-log <log>` to `game_report.py halo`
alongside the timedemo text. The report uses the last matching full-screen
interval and the target dimensions on each log line. Each line averages
32 write-backs, which can include other surfaces. The median of these
averages estimates export cost. Use Halo's reported FPS for game speed.

### Intel-116 USB playback

The private OHCI controller now handles an isochronous transfer that
begins on a higher physical page and ends on a lower one. The USB
descriptor orders the two pages. Within one page, reversed offsets
still fail. This restored the median cadence of 1,000 received packets
from 1,024 ms to 1,000 ms in the Halo test.

The controller also raises FrameNumberOverflow after successfully
writing the shared frame number on both transitions of bit 15, as
specified in [OpenHCI section 7.1.4](https://www.cs.usfca.edu/~cruse/cs698f11/hcir1_0a.pdf#page=128).
This lets the guest keep scheduling audio across the 16-bit wrap.
The device remains 44.1 kHz stereo, 16-bit. The host output format,
buffer settings and user volume are unchanged.

Run `python3 -B optics/test-snow-audio.py "$tree"` on a patched QEMU
source tree. The fixture checks 176- and 180-byte packets in both page
orders, same-page ordering, two full frame-counter cycles and failed
writeback. In a live test, start playback before a wrap and let it run
for at least 132 seconds. Listen for repeated clicks and loss of output
after a minute. See the [Halo results](../GAME-BENCHMARKS.md).
