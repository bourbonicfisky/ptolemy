# Ptolemy Intel Mac handoff

## Native 140 app

[Open the launcher](../VM-Tests/work/optics/Ptolemy-Native-140.app)
and choose **Start Snow Leopard**. The installed disk launches through the
bundled native viewer with temporary changes. The old QEMU overlay stays
separate. [Build and media setup](experimental/intel/README.md#native-140-app)
and [bundle inventory](../VM-Tests/evidence/native140/bundle.txt).

## Native 139 ARM64 Snow Leopard desktop

[Launch Native 139](../VM-Tests/work/optics/Ptolemy-Native-139-Screen.command)
with Snow-Desktop-02 stopped. The disk stays read-only and closing the window
discards changes. The signed viewer reached Finder in 135 seconds. See
[setup and limits](experimental/intel/README.md#native-139-arm64-snow-leopard-desktop)
and [comparison results](experimental/intel/CPU-RESULTS.md#native-139-snow-leopard-desktop).

## Native 138 ARM64 Snow Leopard desktop

[Launch the signed viewer](../VM-Tests/work/optics/Ptolemy-Native-138-Screen.command)
with Snow-Desktop-02 stopped. The disk remains read-only and closing the
window discards guest changes. The [desktop check](../VM-Tests/work/optics/Ptolemy-Native-138-Desktop-Check.command)
runs without a window. The viewer reached Finder in 161 seconds and
translated 98.34% of guest steps. See [setup and limits](experimental/intel/README.md#native-138-arm64-snow-leopard-desktop)
and [results](experimental/intel/CPU-RESULTS.md#native-138-snow-leopard-desktop).

## Native 137 ARM64 Snow Leopard desktop

[Launch the translated viewer](../VM-Tests/work/optics/Ptolemy-Native-137-Screen.command)
with Snow-Desktop-02 stopped. The VM cold boots from the saved disk and
discards writes when closed. A [headless check](../VM-Tests/work/optics/Ptolemy-Native-137-Desktop-Check.command)
is available separately. The independent Ptolemy CPU now compiles hot kernel
and application code to ARM64. The interpreter remains the precise path for
other instructions. See [setup](experimental/intel/README.md#native-137-arm64-snow-leopard-desktop)
and [measurements](experimental/intel/CPU-RESULTS.md#native-137-snow-leopard-desktop).
The signed viewer took 197 seconds to reach the desktop on this Mac.
This is the standalone diagnostic build with a software framebuffer.

## Native 136 independent Snow Leopard desktop

[Open the native window](../VM-Tests/work/optics/Ptolemy-Native-136-Screen.command)
with Snow-Desktop-02 stopped. Closing this window discards the session.
The [desktop check](../VM-Tests/work/optics/Ptolemy-Native-136-Desktop-Check.command)
runs without a window. It checks the process list and rendered screen.
See [setup and limits](experimental/intel/README.md#native-136-independent-snow-leopard-desktop)
and [test results](experimental/intel/CPU-RESULTS.md#native-136-snow-leopard-desktop).
These programs use the independent Ptolemy CPU and devices throughout.
The saved disk and the Intel-134 app remain available separately.

## Native 135 independent kernel boot

[Run the checkpoint](../VM-Tests/work/optics/Ptolemy-Native-135.command)
or use [test-xnu.sh](experimental/intel/test-xnu.sh) from source.
[Current results](experimental/intel/CPU-RESULTS.md#native-135-snow-leopard-kernel)
cover direct execution of the local Darwin kernel and loadable extensions.
This engine stops on missing support. Keep guest code and instruction
state in Ptolemy throughout boot. The desktop build below remains available
for interactive testing while native devices and user mode are developed.

## Snow Leopard desktop test

[Try Intel-134](../VM-Tests/work/optics/TEST-134.md) with Snow-Desktop-02.
The [two offline boots](../VM-Tests/evidence/snow134/README.md) used a copy
of the saved overlay. The [shared SSE2 emitter](experimental/intel/CPU-RESULTS.md#intel-134-snow-leopard-scalar-sse2)
handles eligible scalar doubles inside the private QEMU machine.
Keep Intel-124 for comparison. The next game check should alternate
the same Intel-134 binary with PT_SNOW_INLINE_SD off and on, without
audit overhead. The independent native engine remains a separate target.

## Native x86 engine

Prioritize [Ptolemy's own translator](experimental/intel/README.md#native-x86-engine).
Use QEMU for comparison and the existing Snow Leopard app. Run
`sh test-jit.sh --native` in experimental/intel for the standalone
[paging tests](experimental/intel/CPU-RESULTS.md#native-x86-demand-paging).
The [interpreter handoff](experimental/intel/CPU-RESULTS.md#native-x86-interpreter-handoff)
now recovers RIP, integer registers and flags for simple MOV exits in
a counted loop. All 64 mixed-alignment copies matched the interpreter.
The [native direct link](experimental/intel/CPU-RESULTS.md#native-x86-direct-links)
passed 1,600 cases and 3,680 recovered register frames, plus an aligned
write protection retry. Keeping eight registers live took 1.727 ns per
synthetic pair versus 3.100 ns with a save and reload.
[Linked pairs now revalidate](experimental/intel/CPU-RESULTS.md#native-link-invalidation)
at host dispatch and interpreter handoff. Native lookup took 14.36 ns
versus 508.31 ns to edit and retranslate a single-page pair.
[Hardware write tracking](experimental/intel/CPU-RESULTS.md#native-write-tracking)
now catches code and page-table edits through writable aliases. One
vCPU ran 65,536 calls from the remapped code in a single entry.
The native guarded check took 1.08 ns versus 10.86 ns for a full check.
Combining adjacent ranges brought setup and teardown to 702.50 ns.

[Native 132](experimental/intel/CPU-RESULTS.md#native-sse2-renderer)
now shares a watch across regions and runs a translated SSE2 renderer.
The [standalone app](../VM-Tests/work/optics/Ptolemy%20Native%20132.app)
is ready for an interactive check. Verify cursor-centered zoom, dragging
and the return to full resolution after input at 1080p. The automated
offscreen test covered zoom, reset and the resolution change. The 12
paired 256 × 160 hash runs measured 1.4442 ms versus 9.6919 ms for
qemu-jit124. Do not extrapolate to a game. Next, replace the scalar
region's fixed input and output windows with mapped data operands and
reconstruct XMM and integer state on a fault. Keep one vCPU until
external writers can be coordinated.
The earlier Halo tests remain useful as a performance baseline.

## Halo reverse-order retest

[Round 126](../VM-Tests/evidence/timed126game/README.md) used the
unchanged private builds in reverse order. Intel-125 reached 34.78 FPS
and Intel-124 reached 32.48 FPS under similar median background load.
Both pairs favored the first run. Keep 124 as the reference. Test
qemu-fast125 with PT_SNOW_STRINGS off/on in alternating order next.
The new reports include host CPU load and clock activity across image
boundaries when those traces are available. Both guests shut down
cleanly and the disposable copy was removed.

## Build 125 memory operations

Keep [124](../VM-Tests/work/optics/TEST-124.md) for play. The
[125 comparison](../VM-Tests/evidence/timed125game/README.md)
lost 34.33 to 28.35 FPS with much higher background CPU use. Both
runs completed and the disposable VM copy was removed. Use
`qemu-fast125` for the final engine. `qemu-jit125` was an earlier
discarded full-barrier trial. PT_SNOW_STRINGS=1 selects the new path.
The [CPU notes](experimental/intel/CPU-RESULTS.md) cover reverse
and unaligned throughput and precise restart of an x86 store in the
isolated hardware probe. Snow's software MMU remains active.

## Build 124 graphics, vector chains and page mapping

[Private app and test steps](../VM-Tests/work/optics/TEST-124.md).
[One uncapped 800×600 comparison](../VM-Tests/evidence/timed124game/README.md)
gave 33.86 FPS on 123 and 38.50 FPS on 124. Both shut down normally.
Background load differed. Keep the feature flags scoped to the test
build. Compare CPU-only changes against graphics-only changes with
reversed order next. The long pauses are still present.

Add PT_SNOW_NATIVE=1 to 123's engine build. For the private app use
PT_PRODUCT_SNOW_EXPERIMENTAL=1 with PT_PRODUCT_SNOW_ENGINE.
[CPU notes](experimental/intel/CPU-RESULTS.md) cover instruction selection,
vector reuse and the separate 4 KiB HVF probe. Snow retains its existing
software MMU.

## Build 123 scalar SSE and Halo profile

The installed Snow-Desktop-02 save now has a [Ptolemy profile](../VM-Tests/evidence/haloVerify/README.md)
with No VSync at 800×600 and high particles. Run Time Demo is off.
One four-CPU startup hit a spinlock timeout. The two-CPU configuration
boot and the four-CPU verification boot from a byte-checked copy
both shut down cleanly. Keep the pre-change backup.

Use [119](../VM-Tests/work/optics/TEST-119.md) as the control for
[123](../VM-Tests/work/optics/TEST-123.md). Build 123 adds
PT_SNOW_SCALAR=1 to the 119 core. The [720p timedemo](../VM-Tests/evidence/timed123game/README.md)
averaged 33.90 vs 37.69 FPS. Both reported No VSync. Repeat with
matched host load before promoting 123. The disposable copies were
removed. The benchmark profile uses particles off.

## Build 122 division and clock profiling

Keep [Intel-119](../VM-Tests/work/optics/TEST-119.md) for regular testing.
The separate [Intel-122](../VM-Tests/work/optics/TEST-122.md) adds DIV32
to 119 using PT_SNOW_CORE=1 and PT_SNOW_DIV32=1. Leave PT_SNOW_DIV off.
[Matched Halo runs](../VM-Tests/evidence/timed122game/README.md) scored
36.02 vs 35.57 FPS at 720p. The new profile separated polling during
pauses from steady rendering. The next CPU target is indexed memory
and scalar SSE work around 0x317823 in the 32-bit executable. Use a
generic loop with loads, scalar arithmetic and stores. Keep game
addresses out of the engine. The four offline boots shut down cleanly
and the disposable copy was removed. Host audio was silent.

## Build 121 REP retry spacing

Keep [Intel-119](../VM-Tests/work/optics/TEST-119.md) as the recommended
build. [Intel-121](../VM-Tests/work/optics/TEST-121.md) uses
PT_SNOW_CORE=1 and PT_SNOW_MEMORY=1, with profiling off. The
[720p tests](../VM-Tests/evidence/timed121game/README.md) recorded
22.32 vs 24.05 FPS with large differences in host load and slightly
longer scene pauses on 121. The isolated fallback loops gained
1.27–1.29×. The separate profile identified recurring busy pages
0x70000 and 0xca000 in user space 3. Map those pages to guest modules
before choosing another CPU shortcut. All four offline boots shut
down cleanly. The temporary save was removed. Audio stayed silent.

## Build 120 guest profiling and four-way lookup

Use [Intel-119](../VM-Tests/work/optics/TEST-119.md) for regular Snow
Leopard testing. [Intel-120 results](../VM-Tests/evidence/timed120ways/README.md)
show fewer physical translation table lookups but no game speedup.
The normal 119 and 120 engines scored 36.70 and 35.62 FPS at 720p.
The separate 120 app excludes profiling. Build with PT_SNOW_CORE=1
and PT_SNOW_WAYS=1 for the cache trial. For diagnostic builds and runs,
see [guest sampling](experimental/intel/CPU-RESULTS.md#guest-sampling).
All five boots shut down cleanly and the disposable copy was removed.
## Build 119 CPU and input tests

[Test Intel-119](../VM-Tests/work/optics/TEST-119.md) for held Shift,
fast motion, vertical trackpad response, window proportions after game
mode changes and Finder file paste. The guest helper is still required
for sharing. The silent runs validate the benchmark with USB connected.
Check playback by ear separately.

[Four 720p Halo runs](../VM-Tests/evidence/timed119game/README.md)
gave 36.07 FPS for 119 and 35.23 for 117 with comparable stalls. The
new CPU experiment uses PT_SNOW_CORE=1 at build time. Keep 117 as
the default CPU pending further testing. See the [CPU measurements](experimental/intel/CPU-RESULTS.md#intel-119-x86-registers-control-flow-and-cache-reuse).
The disposable save was removed after clean shutdown.

## Build 118 PPC-style vector register reuse

Use [Intel-117](../VM-Tests/work/optics/TEST-117.md) for regular play.
[The experiment](../VM-Tests/evidence/timed118game/README.md) improved
isolated vector loops but trailed in Halo (31.91 vs 33.53 FPS).
For a fresh experimental build set PT_SNOW_SHUFFLE=1 when running
optics/build-pci.sh and when running test-snow-jit.py separately.
The default uses the previous path. See the [comparison criteria](experimental/intel/README.md#powerpc-behavior-as-the-reference)
and [CPU measurements](experimental/intel/CPU-RESULTS.md#intel-118-vector-registers-and-shuffles).

## Build 117 packed SSE and Halo

[Intel-117](../VM-Tests/work/optics/TEST-117.md) retains the USB fix.
The [matched 720p tests](../VM-Tests/evidence/timed117game/README.md)
scored 35.59 FPS for the 115 CPU with fixed USB, 35.48 for Intel-116
and 36.97 for Intel-117. Repeat in reverse order to check variation.
The three scene pauses persist. The white effect tracks a texture-free
guest blend pass. Compare its duration with PPC before altering rendering.
See [CPU results](experimental/intel/CPU-RESULTS.md) for the packed SSE test.

## Build 116 USB audio and Halo

Use [Intel-116](../VM-Tests/work/optics/TEST-116.md) for audio testing.
It corrects OHCI page ordering and frame interrupts. The instrumented
run accepted all 133,000 counted packets across two frame-counter wraps
with 16 short callbacks. The [silent tests](../VM-Tests/evidence/timed116game/README.md)
scored 34.97 FPS on Intel-116 and 36.45 on Intel-115 at 720p.
Local cache flushes improved in isolation. The three main scene stalls
persist. Keep Intel-115 as a control and isolate CPU changes with the
same corrected USB controller in both builds. Compare the bright opening
sequence against a reference before changing the renderer.

## Build 115 Halo dispatch

[Intel-115](../VM-Tests/work/optics/TEST-115.md) shortens the jump-cache
hit path. See the [CPU tests](experimental/intel/CPU-RESULTS.md) and
[paired capture](../VM-Tests/evidence/timed115game/README.md). The 720p
demo scored 28.90 FPS against 25.77 on Intel-110, with 66 versus 116
visible update gaps over 100 ms. Intel-110 scored 34.77 in the prior
round. Keep it as a control. Repeat in alternating order with Intel-114
to isolate dispatch and use stall-triggered CPU samples for scene changes.

## Build 114 Halo scene loading

Keep [Intel-110](../VM-Tests/work/optics/TEST-110.md) as the Halo control.
[Intel-114](../VM-Tests/work/optics/TEST-114.md) accelerates forward flat
32-bit REP copies and fills. The [traced pair](../VM-Tests/evidence/timed114game/README.md)
scored 34.77 FPS on Intel-110 and 33.41 FPS on Intel-114 at 720p. The
longer gaps coincided with reads and intervals without new draws. Inspect
the cost of indirect branch lookups and profile guest work near transitions.
Use PT_GAME_DISK=1 only for developer captures.

## Build 113 Halo performance

[Intel-113](../VM-Tests/work/optics/TEST-113.md) shortened Metal exports.
The [matched runs](../VM-Tests/evidence/timed113game/README.md) showed
34.62 FPS versus 35.15 for Intel-110 at 1280×720. Keep Intel-110 as the
control. Snow Leopard listed 1920×1080 but Halo selected 720p. Profile
the repeated pauses around 35, 80 and 106 seconds separately from the
steady gameplay sections. The benchmark used a disposable copy of the
save and left the user's Halo profile alone.

## Build 110 Halo performance

Use [Intel-110](../VM-Tests/work/optics/TEST-110.md) with four cores.
The [timedemos](../VM-Tests/evidence/timed108game/README.md) used a
1920×1080 accelerated desktop. Halo selected 1280×720 even when launched
with a 1080p request. Check Timedemo.txt before comparing against PPC.
The packaged engine matches the Intel-108 benchmark binary. The Intel-109
math experiment with the smaller cache was slower in this run.

## Build 106 game and optical testing

Use [Intel-106](../VM-Tests/work/optics/TEST-106.md) and the
[validation report](../VM-Tests/evidence/timed106game/README.md).
Halo measured 35.74 and 35.83 FPS at 800×600. The read-only optical
tray mounted both network images. UT2004 needs guest Rosetta. Doom 3
reached the key prompt with the original disc and reported RV530
texture routing at word 21 during the intro. Investigate that shader
before treating Doom 3 as a rendering reference. The temporary save
was removed after clean shutdown.

## Build 104 game validation

Use [the Intel-104 test guide](../VM-Tests/work/optics/TEST-104.md) and
[Halo results](../VM-Tests/evidence/timed104a/README.md). The signed app
contains the same engine used for both passes. The temporary save copy
was removed after guest shutdown. Use a fresh offline copy for automated
tests. Intel-104 restores previously rejected RV530 draws. Compare
first-launch and repeat stalls separately. Next games awaiting installation
are Quake III Arena and Doom 3. See [benchmark settings](experimental/intel/GAME-BENCHMARKS.md).

## Build 87 installed platform

Use VM-Tests/work/optics/TEST-87.md and the matched signed app and
qemu-jit87. See experimental/intel/EFI-TEST.md for the reserved SMBIOS
copy, path-derived guest ID and serial, and ACPI model. The final strict87
offline snapshot exited cleanly with disk size and mtime unchanged.
See strict87power.png, strict87gpu.png and strict87reports.png under
VM-Tests/evidence. The desktop and Metal checks passed with 7930 draws
and zero refusals or faults. AppleSMBIOS registered, MacPro3,1 is consistent
and UUID error 35 disappeared. The optional --platform check fails because
configd still crashes at startup. No guest services were disabled.
The earlier reserved87 harness exited 127 after a mid-run script edit.
Use strict87 for validation of the final version.

## Build 86 Intel test candidate

VM-Tests/work/optics/TEST-86.md describes the signed launcher and qemu-jit86.
Build 85 scheduling changes were dropped. See CPU-RESULTS.md for timing
limits. The full suite passed, and strict86 verified guest-gpu with 8929
draws and zero refusals or faults. The snapshot closed with unchanged
disk size and mtime. See VM-Tests/evidence/strict86trace.png for configd
thread 4 in the PowerManagement plug-in during startup. Compare the guest
power source properties against a baseline before changing power management.

## Build 84 comparison, December 13

See VM-Tests/work/optics/TEST-84.md for the signed Intel launcher and
qemu-jit84. Keep 81 as the baseline. Build 83 was an intermediate prototype.
The packed-only change passed the full suite and guest checks, with mixed
timings in experimental/intel/CPU-RESULTS.md. Evidence prefixes are base83
(build 81), strict83 and strict84. The final ring had 7432 draws, zero
refusals and zero faults. All snapshots ended and disk size and mtime
were unchanged. Next compare alternating boots and investigate ReportCrash.

Last tested December 13, 2026 on an Apple silicon Mac Studio. The aim is to boot Snow Leopard from original installer media under x86 emulation. Keep the experiment isolated from the upstream PowerPC launcher.

## Checkout and safety

The checkout at /Volumes/e7400/Ptolemy/ptolemy has full Git history again. Its local experimental/intel-mac commits 8e1437b, 115c744, 4de7ea3, 15ad829, a97686d, 5189ab8, 79afe3f, 4d7c7ca, fd7dc8f, b2ce7b1, 076f805, a823659, 2b28009, d05e672, e305d09, 526d9d1, 6f6e9f7, c7f7bbf, 7c87332, 135d0ea, afc8a20, 89b720f, 6b5b620, 981650c, e26ce42, 94ed556, 5b4bc98, 4fea238, 201deb8, 859ad61, f7d217f, b2fa70d, 54c98cf, 6c5a45b, 3a056b9, 2aa6154, ae9f548, b22d3f6, 52c6297, cc3ba66, b0abf7b, aa0c4e6, a3da744, 4cd7612, 46ea908, a327b61, a1d4e38, 8d78d5c, e97b892, a57e883, 73e1b37, aca3abd, 0f44853, 2bbaf1c, e38703c, db69f1d, 0c35a91, 1569b05, 0cbb7cf, 1742863, d9bac6f, dcc4dd0, cb07340, d377f3a, e5a4a3e, b14c84d, 7420056, 09ac582 and 86a53a6 follow published commit 239fd28. Keep handoff.md untracked.

## Strict desktop on build 81

Use VM-Tests/work/optics/Ptolemy-81.app and qemu-jit81 from the same
directory with VM-Tests/targets/Snow-Desktop-01.qcow2, a non-startup
workspace, local AppleSMC file and Experimental CPU + X1600 Metal.
This locally signed Intel test bundle omits private PPC resources.
The host suite and product self-tests passed. The script-driven
strict81 and repeat81 snapshots verified the menu bar, Dock, Terminal, guest-gpu
and guest-apps. See VM-Tests/evidence/strict81apps.png and
experimental/intel/optics/README.md. The headless tests use the
same private engine with a separate read-only PTGPU diagnostic disc.

All 16 previously rejected shaders decode in replay. The new texture
path also fixes the additional alpha mask refusal in diag80. Keep
standard video as a fallback. Validate new apps in a disposable layer.

## CPU profiles and strict rendering through build 79

The four host sample windows are summarized in experimental/intel/CPU-RESULTS.md.
Profile text is in VM-Tests/work/desktop76/profile77-*.txt, with stage images
in VM-Tests/evidence/profile77-*.png. The sampled run was stopped after LU
profiling. Do not use it as an elapsed-time or boot result.

The strict79 log and PNG show a working Dock, missing menu bar and a
refused US program. The process list alone can give a false impression of
a working desktop. Build 81 supersedes that result. The private
qemu-jit79b includes the additional compute-stage derivative rejection
tested after the strict79 boot. Standalone replay of the complete
desk76trace log now lowers 10 of 16 distinct previously refused fragment
programs. The six still rejected account for 8 of 3,672 submissions in
that diagnostic log. This is translation coverage only. A single refusal
stops strict rendering. Inputs are VM-Tests/work/desktop76/complete-* in
descending order of frequency, with the scratch replay77.c harness nearby.
The strict79trace diagnostic reproduced the stall at 351 draws. Its
first rejected program (strict79-first) matches complete-12 byte for
byte. It starts with 15 arithmetic instructions, then five texture reads
using units 1 and 0 and four final arithmetic instructions. Build 81 handles the independent texture scales and channel routing.

## Configured desktop and launcher 76

Use VM-Tests/work/optics/Ptolemy-76.app, Machine → Open Snow Leopard
(Intel), VM-Tests/targets/Snow-Desktop-01.qcow2, Experimental CPU +
standard video and VM-Tests/work/optics/qemu-jit75. Supply the local
SMC configuration and select a non-startup workspace. Leave Ethernet
and audio off for timing. The launcher filters inherited PT_ options
and discards writes to installed disks. The private PPC resources are
omitted from this signed test bundle.

The separate retail 10A432 desktop copy completed first-run setup,
automatically logs in as Ptolemy Test and was shut down before snapshot
testing. The original Snow-Test-01 source remains separate. Keep both
offline. No account secrets belong in this repository.

Strict X1600 rendering on the configured disk failed after login.
Diagnostic rendering reached Finder and Terminal with visible menu bar
corruption. Do not infer desktop readiness from the earlier Welcome
screen. See experimental/intel/CPU-RESULTS.md and optics/README.md for
the standard-video application tests. The offline Geekbench 2.4.3 trial
reached the end on both settings. No score was submitted.

## Strict installed graphics and build 75

Earlier local test artifacts are VM-Tests/work/optics/Ptolemy-75.app
and VM-Tests/work/optics/qemu-jit75. The signed test launcher includes
the Intel scripts, with private PowerPC resources omitted. The Machine
menu launches strict X1600 rendering in an installed snapshot. Select the
new private emulator. Keep the source QCOW2 offline when starting.

The installed75 trace reached Setup Assistant with 1,024 draws, 395 blits,
zero refusals and zero translation faults. See VM-Tests/evidence/installed75.png.
The new RV530 lowering covers dependent reads, channel routing and dot products.
Sparse PVS inputs are packed for the 16-attribute renderer. The suite passed
62 unit tests and the PCI, Metal and launcher checks. The AppKit desktop
benchmark showed no clear JIT advantage. See CPU-RESULTS.md and
SNOW-DESKTOP-SAMPLES.csv. The guest still requires setup before Finder
benchmarks. USB playback uses a 48 kHz mixer with a 2.5 ms timer.
The solo75 trace passed audio checks. The concurrent run logged two clock jumps.
Check the boot trace with optics/check-boot.py --metal --audio and inspect
the guest clock warnings before making audio quality claims.

## Installed snapshot and build 71

The local test launcher and emulator are in /Volumes/e7400/Ptolemy/VM-Tests/work/optics
as Ptolemy-71.app and qemu-jit71. The product bundle was built without private
PowerPC firmware, engine or guest tools. Machine → Open Snow Leopard (Intel)…
uses a disposable installed snapshot or a read-only DVD. Select the private
binary for experimental graphics. No login or setup was completed.

Use PT_SNOW_JIT=1 and PT_SNOW_IDLE=1 for the private emulator. Keep PT_SNOW_DIV
off until a guest workload shows a benefit. CPU-RESULTS.md records the measurements.
Installed strict rendering rejects a dependent texture shader. The opt-in
PT_RV_DEGRADED=1 snapshot reached Setup Assistant with many skipped operations.
See installed69.log for the GPU69 instruction trace, installed70.ppm for the
Welcome screen and core71on.log for strict installer Metal and network results.
The source disk's size and modification time were unchanged. Audio registered
but reported guest clock jumps. The Intel suite passed including 61 unit tests,
and the signed local launcher passed its product self-test.

## XMM sign masks and text indexing

December 13, 2026. Current PT_OPTICS_QEMU=/Volumes/e7400/Ptolemy/VM-Tests/work/optics/qemu-jit65 with PT_SNOW_JIT=1 and PT_SNOW_IDLE=1. The 26-operation build adds PMOVMSKB, MOVMSKPS and MOVMSKPD. The earlier jit64 experiment misassigned the mask constraint to existing two-input vector operations and aborted in both modes. Discarded those runs. The arithmetic-plus-mask regression reproduces the issue on jit64 and passes on jit65. See VM-Tests/work/optics/jit65-suite.log and jit65-cpu.log, VM-Tests/evidence/lines65off.png, lines65on.png and gpu65.png. Guest text indexing showed 1.43× throughput with all offsets verified. See experimental/intel/CPU-RESULTS.md.

## Profile-guided XMM expansion

December 13, 2026. Current PT_OPTICS_QEMU=/Volumes/e7400/Ptolemy/VM-Tests/work/optics/qemu-jit62. Use the same PT_SNOW_JIT=1 and PT_SNOW_IDLE=1 options. This build supports 23 XMM operations. The profile60 diagnostic recorded power-of-two execution counts with the old JIT. The timing boots used a clean build without those counters. See VM-Tests/evidence/blend62.png and control63.png for matched guest-blend runs, gpu62.png for subsequent guest-gpu checks, and experimental/intel/CPU-RESULTS.md for the measured 1.56× CPU blending result. The earlier blend61 run used a different binary and is excluded. The full Intel suite is in VM-Tests/work/optics/jit62-suite.log.

## ARM64 vector integration

December 13, 2026. Use PT_OPTICS_QEMU=/Volumes/e7400/Ptolemy/VM-Tests/work/optics/qemu-jit59 with PT_SNOW_JIT=1 and the previous X1600 Metal installer settings. PT_SNOW_IDLE=1 works independently. The private QEMU backend now shares jit/pt-neon.h with the standalone translator for 11 legacy XMM instructions. Six unpack variants appeared in the retail installer log. VM-Tests/evidence/jit59gpu.png shows the passing guest GPU probe. See jit59.log for translation coverage and VM-Tests/work/optics/jit59-{check,standalone,suite}.log for differential, standalone and strict Intel checks. The 2.19× result in CPU-RESULTS.md applies to a specific vector loop only. QEMU still manages guest execution.

## Intel window file exchange

December 13, 2026. See experimental/intel/EFI-TEST.md under Interactive preview. Launch sh boot-snow.sh without arguments for the installer drop window. PT_WINDOW=1 enables live file, folder, ZIP and image drops. PT_CLIPBOARD=1 adds a separate private Ethernet link and helper disc. Run /Volumes/PTCLIP/pt-clip in the guest graphical Terminal. Leave PT_NETWORK unset with the private Metal build.

VM-Tests/evidence/exchange57.log and exchange58.log used the read-only retail installer, private qemu-cpu55 and synthetic host events. The first read a plain file from hot-plug USB. The second used the real display line protocol with a test driver. It mounted the packaged ZIP, read proof.txt, started the helper with automatic interface setup, pasted hello-snow and returned the selected ZIP volume read OK text. See exchange58.png and the TEST NOTICE lines. A compressed DMG attached via QMP. The preview test uses an isolated named Mac pasteboard. Physical Finder gestures and installed guests remain untested.

## Snow Leopard CPU idle

December 13, 2026. Use PT_OPTICS_QEMU=/Volumes/e7400/Ptolemy/VM-Tests/work/optics/qemu-cpu55 and PT_SNOW_IDLE=1 with the primary X1600 Metal installer settings. PT_CPU_SAMPLE=1 optionally logs QEMU CPU time. See experimental/intel/CPU-RESULTS.md and optics/README.md. The MWAIT change requires multi-threaded TCG and uses a 1 ms timeout to recheck memory. Keep it opt-in.

VM-Tests/evidence/cpu54.log and cpu55.log compare default and optimized boots. Average CPU over the matched minute fell from 199.7% to 32.4%, with a late increase to about 100% in cpu55. The separate interactive cpu56 run passed guest-gpu after keyboard and mouse input. Use cpu56guest.png for the actual RV530 display. The default PPM captures show the firmware console. Strict Metal test-utm.sh with PT_SNOW_IDLE=1 passed including 48 Python tests and three MWAIT configurations. See VM-Tests/work/optics/cpu55suite.log.

## RV530 sanity and optimization pass

December 13, 2026. Use PT_OPTICS_QEMU=/Volumes/e7400/Ptolemy/VM-Tests/work/optics/qemu-rv530opt53 with the installer settings below. Strict test-utm.sh passed with Metal required and 47 Python tests. See VM-Tests/work/optics/rv530opt53suite.log. The synthetic PCI guest appends a second fence to the same physical ring page to verify cache invalidation. The RV530 state test passed ASan/UBSan. R100, R200, cross-fade and draw decode checks passed.

VM-Tests/evidence/rv530guest53.png and rv530guest53-repeat.png show three passes of guest-gpu in a fresh retail installer. The first probe interval added 39 draws, 30 passes and 6277000 GPU ns including the GUI. See rv530gui53.log. Through 1381 ring reports the optimized build sampled 542 Metal reports instead of the prior policy's 1367. The PCIe cache now clears only touched slots for up to 256 distinct pages. A local cache microbenchmark is in VM-Tests/work/optics/cache53.log. The overflow path uses the full clear and had a small overhead. No application frame-rate estimate from this test.

## Guest GPU milestone on 10.6 retail

December 13, 2026. Working tree after ddf742d on experimental/intel-mac. Use PT_OPTICS_QEMU=/Volumes/e7400/Ptolemy/VM-Tests/work/optics/qemu-rv530gpu52. PT_RV_BOOT=1 PT_RV_METAL=1 PT_TRACE_X1600=1 PT_RAM_MB=2048 PT_GPU_DISC=1. Read-only installer, no installed disk. The host suite passed with PT_REQUIRE_METAL=1, 46 Python tests and four PCIe denial cases repeated after reset. See VM-Tests/work/optics/rv530gpu52suite.log. Isolated shader tests passed ASan and UBSan.

In installer Terminal /Volumes/PTGPU/guest-gpu passed twice in gui51 and again after a cold boot in gui52. Evidence in VM-Tests/evidence/rv530guest51-repeat.png, rv530guest52.png, rv530gui52.log. Quartz Extreme=1, ATI Radeon X1600 OpenGL Engine 2.0 ATI-1.6.0, exact RGBA for 1024 red GL pixels and 1024 cyan Core Image CIColorInvert pixels. Between the prompt before Return and the completed probe the Metal counters rose from 759 to 798 draws, 393 to 423 passes, 115 to 126 batches, 53134208 to 59753999 GPU ns. Includes Terminal and WindowServer. No refused draws, faults or unsupported work in these samples. Guest host UUID warning 35 was nonfatal. This is one filter in accelerated CGL. Per-filter dispatch, arbitrary apps and an installed desktop remain unverified.

The menu uses a nine-tap filter (gui43 failed, gui45 rendered it). PVS at slots 1022/1023 needs relocation and generation tracking. Address-only nonzero PCIe entries are used for readback with page checks off. The default CI color spaces gave green 253 at pixel zero in gui49. Use Generic RGB Linear throughout the strict test to avoid profile conversion. Keep exact comparisons. The frontend.c trace was already in the working tree. Earlier sections are historical.

## Primary RV530 installer on Metal

December 13, 2026. After ddf742d the baseline CPU and Metal scans were blank except for a gray rectangle and cursor. See VM-Tests/evidence/rv530inspect39.log for the CPU vertex trace. Each corner of WindowServer's framebuffer copy used UV (0,0). GB_ENABLE 0x10001 selects point-generated S,T even with a second bypass vector. The new PCI sprite test fails on qemu-rv530us36 and passes both boots on CPU and Metal with VM-Tests/work/optics/qemu-rv530metal41. Use this binary as PT_OPTICS_QEMU. The strict test-utm.sh suite passed with PT_REQUIRE_METAL=1 including 45 Python cases and the new --x1600 --metal pixel checks. See work/optics/rv530metal41suite.log.

PT_RV_BOOT=1 PT_RV_METAL=1 PT_GPU_DISC=1 PT_TRACE_X1600=1 PT_RAM_MB=2048. The read-only retail installer passed optics/check-boot.py --metal on VM-Tests/evidence/rv530metal41.log, 75 Metal draws, 41 passes, 10 batches, 7931957 GPU ns and zero unsupported, refused or faults at the last sampled ring drain. The trace is bounded. See rv530metal41.ppm and rv530chooser42.png. This proves host Metal rendering of the primary installer. The gui42 harness stopped on a partial JSON read after the chooser, so publish input with an atomic rename.

## Primary RV530 draws on 10.6

December 13, 2026. 09ac582 fixes the 27 MHz clock defaults that prevented the 65 MHz mode and removes the R300 scissor bias on X1600. 86a53a6 translates indexed solid output and unscaled texture programs and routes R500 interpolators and vertex constants. See VM-Tests/evidence/rv530us33.log and VM-Tests/work/optics/rv33.reg on the external disk. The retail installer on the primary ATI framebuffer completed 12 draws, 13 blits and 104 writebacks with zero faults, then rejected the next shader. PT_OPTICS_QEMU=/Volumes/e7400/Ptolemy/VM-Tests/intel-ywen80h5/qemu-system-x86_64 is this build before the diagnostic fflush change. The suite passed 44 Python cases, iPXE NAT, PCI tests and pixel checks for the new textured triangle. Isolated vector port, shader evaluation and MSL generation tests passed under ASan and UBSan. Six Metal checks skipped in the agent session (exit 77). The strict guest milestone still requires guest-gpu and real Metal device evidence. Earlier notes below are historical.

## Host Metal verified on Apple M5 Max

December 13, 2026, 11:06 local. Greg ran the strict test-utm.sh suite from Terminal against 7420056 and intel-hgxvri3j. See /Volumes/e7400/Ptolemy/metal-results.log. All six Metal checks ran without skips. Two real GPU draws, three passes, two batches and zero unsupported operations in the Optics test. The PCI tests passed both boots on both profiles, including 786432 pixels on the X1600 primary profile. Overlay, display scaling, depth, readback, wire transport, 42 Python tests and iPXE NAT passed. This supersedes the sandbox Metal skips for host validation. The PCI test uses synthetic R300 commands. Snow Leopard WindowServer startup, R500 rendering, accelerated guest CGL, Quartz Extreme and Core Image remain open.

## Snow Leopard RV530 driver bring-up

7420056 local on experimental/intel-mac. Full guest acceleration remains open. Use the private executable /Volumes/e7400/Ptolemy/VM-Tests/intel-hgxvri3j/qemu-system-x86_64 as PT_OPTICS_QEMU. Read experimental/intel/optics/README.md. All installer tests use only the read-only retail 10.6 DVD with disposable external storage. PT_TRACE_X1600=1 PT_RAM_MB=2048 PT_GPU_DISC=1 keeps VGA and adds the diagnostics disc. PT_RV_BOOT=1 assigns the primary display to ATI. No installed disk edits. PT_RV_METAL=1 must fail if no device is visible.

Final CPU reference and NAT results in VM-Tests/work/optics/rv18suite.log. 42 tests passed, six positive PCI test boots including scanout and four permission denial tests passed. Six Metal checks skipped, strict suite exited 77. Host sandbox has no visible Metal device. The secondary diagnostic reached the installer. VM-Tests/evidence/rv530secondary18.log recorded 157 packets, 16 writebacks, no translation faults and no accelerated draws. rv530guest-gpu17.png and rv530-ioreg17.png come from the preceding secondary build. The ATI driver registers R500 GL and 2D contexts but the main VGA display uses Apple Software Renderer, QE=0 and no accelerated CGL format. The strict probe failed before Core Image.

rv530probe18.log showed AppleDisplay and 447 packets with 44 writebacks at the last trace sample and no faults or draws. The displayed counters are bounded and include repeated WindowServer starts. The primary boot fails optics/check-boot.py --primary. An earlier read-only guest crash report identified EXC_I386_DIV in CoreGraphics bestBackingSize +498, CGXBackingStoreCreate, CGXNewWindow, CGXCreateMenuBarWindow. The backing store reports zero bpp and menu width zero even with EFI and Darwin reporting 1024x768x32. Single-head, DVI, class-code property and PCI VGA class experiments did not fix it. The DVI attempt exposed an LVDS power wait, now handled. Keep the primary display experimental. Next trace active CGX display enumeration and IOFB mode descriptions before CGXNewWindow, then obtain actual guest R500 drawing commands. Do not infer R500 shader support from R300 geometry. Verify the strict guest probe and correlate host Metal activity on hardware.

The PTE control bit 0x20 matters. The driver sets 0x47 and uses write-marked pages for indirect buffer reads. Forcing permissions caused failures in probe16 and swapping bits broke RPTR in probe17. The final version honors CHK_RW_VALID_EN, rejects empty mappings and initializes little-endian apertures before the first page table write. Keep the permission denial tests enabled.

## Intel Optics PCI integration

b14c84d local. Clean private QEMU 10.0.2 build at /Volumes/e7400/Ptolemy/VM-Tests/intel-nrig329n/qemu-system-x86_64. Set PT_OPTICS_QEMU to that absolute path for test-utm.sh. See experimental/intel/optics/README.md for build instructions. Cached verified archive and pci-suite.log in VM-Tests/work/optics. No UTM or installed guest edits.

Both CPU boots passed with two actual guest IRQs each, disabled bus mastering control, DMA completion and 307200 matching RGB pixels each. Negative controls for disabled IRQs, blend and fill width failed as intended. 37 Python tests and UTM NAT iPXE HTTP challenge passed. Strict suite returned 77 because no Metal device was visible. This is a trusted R300 guest only, 64 KiB low DMA snapshot, fixed scanout. Next characterize X1600 init, memory and display requirements. Do not substitute the PCI ID or claim QE.

## Intel Optics pivot

e5a4a3e local. See experimental/intel/optics/README.md. Driver match audit of retail DVD Extensions found X1600 1002:71c5 with ATI1600Controller, ATIRadeonX1000, GA and GL x86_64+i386. No exact R300 accelerator match. Keep R300 identity in the boot-sector test. Do not claim X1600 compatibility. No installed VM changed. The next dependency is a real PCI device integration with Optics, followed by X1600 initialization and command support. Stock UTM framework does not export pci_register_bar, memory_region_init_io or type_register_static.

The standalone Q35 x86 guest used a RAM mailbox and Optics PCI GART to submit 34 packets with 1 fill, 2 triangles (including alpha blend), 1 writeback and no refusals. All 307200 CPU reference pixels matched, three sanitized runs passed, incorrect alpha caused expected guest exit 35. Production Optics renderer built and linked with C++23 but device check returned 77. Test-Metal-NAT.command now includes both Optics backends. 37 Python tests passed. See VM-Tests/work/optics/{driver-report.txt,suite.log,sanitized.log}. No test process left running.

## Networking and host GPU checkpoint

cb07340 and d377f3a local. Retail DVD, no target or backup, en0 initially inactive, temporary 10.0.2.15 and default route. Native getaddrinfo failed with 8 even after setting the dynamic DNS entry to 10.0.2.3. Host resolver also failed. TLS stage never started. Public GET via vm_proxy returned HTTP 200 with 4616 bytes. See VM-Tests/evidence/snow-dns-proxy.png. The proxy was run alongside the existing diagnostic VM. Production kernel-probe.py now manages its lifetime with PT_NETWORK=nat PT_WEB_HOSTS=chatgpt.com and optionally PT_WEB_PORT=51525. Set the guest HTTP proxy separately. No direct guest HTTPS claim. CPU halted and driver power-off logged in VM-Tests/work/graphics.GuNrYF/goal-dvd.log. Manual shutdown ended timed observation early. No test listener or VM remaining.

Test-Metal-NAT.command in experimental/intel ran 37 Python tests and native checks, including NAT. Strict exit 77, all three GPU paths unavailable. Log VM-Tests/intel-shfr152i/metal-nat.log. Re-run from a GPU-visible desktop. Swift builds, CPU four-corner calibration and replay of shots3/4 passed. New PT_METAL=1 PT_METAL_OVERLAY=1 preview flags use optional Metal compute compositing with the PT_GL_OVERLAY directory. Omit --reference on the bridge to test Metal rendering. Runtime shaders uncompiled here, no visible GPU and xcrun metal reports missing Metal Toolchain. Quartz Extreme still needs an accelerated guest driver and supporting virtual hardware. SVGA_CAP_3D still absent.

## Guest window placement and native web probe

Local commits 1742863, d9bac6f and dcc4dd0. Read-only retail DVD runs 10 and 11 shut down manually with CPU halted and drivers powered off before the monitor deadline. No target or backup attached. NAT en0 came up via temporary static IPv4 from EFI-TEST.md. No VM or test listener left running. All work on e7400.

See experimental/intel/EFI-TEST.md. PT_GL_OVERLAY requires its own private directory. Rebuild both bridge sides together. Only overlay uses 872-byte batches and an 8-byte signed origin before the top-down surface. 596 and 613 frames on the reference host. Checked 14 paired QMP/host captures in headless Swift including 12 with visible key. Clipped window works with one corner visible. Captures under VM-Tests/evidence/snow-overlay-{origin,clipped}.png. Still a single demo with raw blue key in guest, possible drag lag and color collisions. No guest readback in this mode. Metal unavailable, visible AppKit and QE still outstanding.

python3 -B test-guest-http.py with NAT installer Terminal fetched 4616 bytes via guest CFNetwork and a one-shot proxy. SHA-256 matched, injected incorrect hash rejected, final rerun matched. See VM-Tests/evidence/snow-cfnetwork-checks.png. No direct guest TLS or DNS claim. 35 Python tests, NAT, native and ASan/UBSan wire checks passed. VM-Tests/work/graphics.GuNrYF contains dvd11.log, cf-suite.log, origin*.log and shots3/4. Next hardware check on a GPU-visible Mac is PT_REQUIRE_METAL=1 PT_TEST_NAT=1 sh test-utm.sh in experimental/intel.

## Host presentation

0cbb7cf local. Retail installer only, NAT via DHCP, CPU halted and drivers powered down on manual shutdown before monitor deadline in dvd9.log. No installed or backup disk attached. 33 Python tests, native, NAT and ASan/UBSan wire tests passed. Visible --host-display returned 77 because there is no screen in this session. Metal unavailable. Run python3 test-gl-bridge.py --reference --host-display --shapes on a GUI-visible Mac, then omit --reference to try Metal. Only the host receives the rendered geometry. No guest GL readback or QE in this mode. Leave --host-display and --offscreen off for normal guest pixel return.

GL-OFFSCREEN.csv records 240-frame runs per process. Offscreen host CPU images averaged 175.47 frames per guest second on gradients and 172.62 on cube. Local rendering averaged 54.71 and 32.11. Each host trial acknowledged 960 bytes, with zero guest pixels submitted by the bridge. No visible display rate measured. Both offscreen and guest readback passed parity. See VM-Tests/gl-scenes-if_ms6im and VM-Tests/work/graphics.GuNrYF/display-*.log.

## Fixed-work benchmarks

1569b05 local. Run python3 test-gl-bridge.py --reference --benchmark --shapes or omit --shapes for cube. 240 frames with fixed angles, no 25 ms event wait. See GL-FIXED.csv. Local vs CPU bridge averaged 54.82 vs 33.82 frames per guest second on gradients and 32.07 vs 32.78 for cube. Both texture upload + framebuffer blit prototypes passed pixel parity but were slower than banded glDrawPixels. See GL-BLIT.csv and EFI-TEST.md. Prototype removed from production. Next consider a host-only display path for this demo, preserving local readback as an explicit separate mode. Metal still unavailable and QE unsupported.

Read-only retail installer, NAT via DHCP, no target or backup. Manual shutdown halted CPU and powered off drivers before boot monitor timer completed. See VM-Tests/work/graphics.GuNrYF/dvd8.log, blit-*.log, bench-*.log. 32 Python tests, native and NAT passed, both Metal probes skipped. No VM or server left running from this test.

## Mixed RGBA encoding

0c35a91 local. Disposable retail installer only with DHCP 10.0.2.15 and NAT. CPU halted and drivers powered off in dvd7.log after manual shutdown before timed observation completed. No installed disk attached. See GL-ENCODING.csv, EFI-TEST.md, VM-Tests/evidence/snow-mixed-parity.png and VM-Tests/work/graphics.GuNrYF/{mixed-parity,mixed-shapes,mixed-cube,codec-final}.log. New host and guest must be built together. --reference --parity --verify matched 518400 pixels to one level and all eight --compare-runs guest counts matched host batches. 47% lower gradient bytes per frame and 6.8% more frames, cube effectively unchanged. 30 tests plus native and NAT passed, wire and codec sanitizer checks passed. Metal unavailable, no QE. Next address remaining ~19 ms guest software draws or run parity and display in a GPU-visible Mac session.

## Banded pixel submission

db69f1d local. See GL-BANDS.csv and EFI-TEST.md. 29 Python tests and NAT passed. Eight matched runs, 26.9% more frames on gradients and 5.4% more on the cube with bands enabled. Default verified all three scenes within one RGB level. Prior read-only DVD run lost its session, no open handles found on its files and no clean shutdown recorded. DNS 10.0.2.3 present but chatgpt.com lookup failed. Logs in VM-Tests/work/graphics.GuNrYF/band-*.log and dvd6.log.

## Smooth triangle parity

e38703c local. Retail 10.6 DVD only, standard VGA, NAT, 2 GiB. Guest shut down cleanly, CPU halted. No installed or backup disk attached. Run python3 test-gl-bridge.py --reference --parity in experimental/intel with installer Terminal ready. Three gradient scenes matched within one RGB level across all 518400 pixels, with all three batches rendered on the host. Automated streaming on fd 3 avoids full /var/tmp. The earlier timed capture ran 447 frames local versus 270 bridged with verification. Guest GL draw averaged 33.64 ms. Next investigate avoiding software glDrawPixels and test --parity without --reference on a GPU-visible host. Metal unavailable and Quartz Extreme still unsupported. PT_TEST_NAT=1 sh test-utm.sh passed 27 Python tests and native checks with Metal skipped. Guest public GET via proxy HTTP 200, 4616 bytes. Both host and guest direct DNS failed. See VM-Tests/work/graphics.GuNrYF/{dvd5,shapes,parity-suite}.log, local.rgba, remote.rgba and VM-Tests/evidence/snow-{octahedron,fan,strip,shapes-results,parity,web-retest}.png.

## Guest pixel draw optimization

2bbaf1c local. See experimental/intel/GL-SAMPLES.csv and EFI-TEST.md. Retail installer 2 GiB standard VGA, CPU reference. Full draws 163/164 versus bounded 340/342 versus local 353/354 in 20 guest seconds including waits. Full guest draw 89.44 ms falling to 26.14 ms. BGRA experiment did not help. --verify checked the guest GL back buffer against decoded host RGB with one level tolerance, zero pixel mismatches and zero GL errors. --compare runs full/bounded/bounded/full. Host still renders full frame and returns packed pixels. No Metal device visible. No guest system driver. Next investigate avoiding glDrawPixels software submission cost and broaden coverage beyond fixed quads. No target attached. Guest CPU halted. The scratch live monitor had a broken pipe after shutdown and was then updated to use the repo's existing monitor_closed handling.

See VM-Tests/work/graphics.GuNrYF/{dvd4,compare,bgra,verify,timing-tests}.log and guest-samples.txt plus VM-Tests/evidence/snow-back-buffer.png. 24 Python tests and NAT passed. ASan/UBSan bounds and wire checks passed.

## Per-process library and packed frames

Local commits aca3abd and 0f44853. Run python3 test-gl-bridge.py --reference --guest --library in experimental/intel. See EFI-TEST.md. Original software cube executable SHA256 14a1bf4a2a570adfb22ca95b7b7d19ba9921668639c9340c07509ddd5dc0df78 from work/graphics.GuNrYF/window, unchanged. Scoped library returned 160 frames (879016 bytes). Host unavailable fallback 349 guest frames. Interrupted after 10 good replies and 3 bytes of frame 11, 339 total frames with local replay. Final launcher 159 frames and 879124 bytes. Still slower than guest software. Only the single-context demo and four GL entry points are supported. No change to Quartz Extreme. Next isolate vertex traffic, return path and guest glDrawPixels timing before tuning. Validate both GPU tests on a host with visible Metal.

Read-only retail installer reached GUI and powered down. No target or backup attached. Scratch live monitor had the shutdown BrokenPipeError again. Fixed in repo after run with real closed subprocess pipe regression. PT_TEST_NAT=1 sh test-utm.sh passed 24 Python tests plus codec, wire and NAT. Both Metal checks skipped. See VM-Tests/evidence/snow-library-{cube,counts,fallback,final,results}.png and VM-Tests/work/graphics.GuNrYF/{dvd3,library-final}.log.

## Public web and host quad renderer

73e1b37 is local. Read-only retail installer with 2 GiB standard VGA, PT_NETWORK=nat and the prior SMC setup. No target or backup attached. En0 had no route on this run. Applied the temporary static IPv4 settings documented in experimental/intel/EFI-TEST.md. Guest received HTTP 200 for chatgpt.com/robots.txt, 4616 bytes through guest-web.py using managed host HTTPS. No general DNS fix or direct guest TLS. Exact host list, public data only.

OpenGL cube compiled with PT_GL_HOST sent 141 batches through NAT and the CPU reference returned 141 RGBA frames in 20 seconds. Guest displayed the cube. Only this instrumented demo works. Quartz Extreme still 0, accelerated formats 0. Both Metal tests exit 77 with no GPU visible. No standalone Metal toolchain available through xcrun either. Host code compiled, shader awaits runtime validation. Next run PT_REQUIRE_METAL=1 PT_TEST_NAT=1 sh test-utm.sh and python3 test-gl-bridge.py --guest on a GPU-visible Mac. A system graphics driver is separate work.

22 Python tests, NAT and reference graphics tests passed. VM-Tests/evidence/snow-web.png, snow-host-gl.png, snow-host-results.png. Logs in VM-Tests/work/graphics.GuNrYF/bridge-final.log and bridge-suite.log. The temporary live monitor logged BrokenPipeError after guest shutdown, CPU halted and drivers powered off in dvd2.log. No VM or server left running.

## NAT, OpenGL and acceleration checkpoint

a57e883 is local. Read-only retail DVD with standard VGA, 2 GiB, compatible SMC through stdin and PT_NETWORK=nat reached installer GUI. No target or backup attached. Opened Utilities > Terminal. Bash /dev/tcp fetched two x86-64 executables through 10.0.2.2 to /var/tmp. Apple Software Renderer OpenGL 2.1 verified triangle readback and a visible cube, 350 buffer submissions over 20 seconds with deliberate event waits. Quartz Extreme 0, accelerated formats 0. Guest resolver 10.0.2.3 present, public name resolution failed on both host and guest. Guest shut down with shutdown -h now, so the separate timed boot observation correctly reported early exit. See VM-Tests/evidence/snow-opengl-cube.png and snow-opengl-results.png. No guest disk changed.

PT_TEST_NAT=1 sh test-utm.sh passed with Metal skipped. PT_REQUIRE_METAL=1 exited 77 due to no device. Software Core Graphics reference passed. UTM 10.0.2 vmware-svga capabilities 0xe3 lack SVGA_CAP_3D. The legacy VMware Tools package has VMwareGfx IOFramebuffer, no matching OpenGL accelerator bundle found. Do not assume a framebuffer driver will enable QE. Next validate on a GPU-visible host and investigate a 3D virtual device with matching 10.6 guest acceleration driver. Use sh test-guest-gl.sh and EFI-TEST.md to retest. See VM-Tests/work/graphics.GuNrYF/nat-gpu-suite.log, test-strict.log, dvd.log.

## Networking and shared display checkpoint

e97b892 is local. See experimental/intel/EFI-TEST.md. Retail ramfb 1024x768 and Server standard VGA 1600x900 each mounted the read-only DVD, started launchd, completed DHCP, used 10.0.2.15 in ARP and replied to the private peer at 10.0.2.99 with a matching ICMP payload and checksum. Server ramfb also passed pixel comparison, DHCP and echo. PT_NETWORK=isolated PT_NET_TEST=1 PT_OBSERVE_SECONDS=180 recommended for regression. PT_NETWORK=nat was inspected with CPUs stopped only. Default networking stays off. No port forwarding, no internet test, no installed or backup disk used. No SMC configuration this run. DSMOS completion and actual desktop interaction remain unverified here.

PT_VIDEO=ramfb selects 2 GiB file-backed RAM on the external test volume and 1024x768. The 786432-pixel QMP comparison passed on both DVDs. Swift read the live guest surface. PT_WINDOW=1 tries host Metal for ramfb and AppKit fallback. For standard widescreen use PT_METAL=1 PT_WINDOW=1. sh test-utm.sh passed including 19 Python tests and Swift BGRX validation. PT_REQUIRE_METAL=1 sh test-utm.sh exited 77 because no Metal device is visible in this session. QEMU egl-headless failed eglChooseConfig. No measured GPU acceleration. VM hardware here still comes from UTM QEMU. The host Metal path cannot provide guest Quartz Extreme or guest OpenGL acceleration. Next validate Metal readback and actual presentation on a Mac session with GPU access. Investigate a Snow Leopard-compatible guest graphics driver and matching virtual device separately.

Logs under VM-Tests/work/graphics.GuNrYF include echo.log, echo-server.log, final-server.log, verified.log and strict.log. Private test peer uses a socketpair and keeps no packet captures.

## Hardware compatibility checkpoint

a1d4e38 and 8d78d5c add seven GOP modes, aspect-correct preview, explicit absolute tablet selection, right-click, vertical scroll, Home/End/Page keys and an optional offline Intel 82545EM. PT_RESOLUTION defaults to 1024x768. Unset PT_INSTALLED_EFI for custom resolutions. PT_OFFLINE_NIC=1 leaves -nic none in place and adds only an unconnected card without a PXE ROM. Default is no card.

Read-only DVD tests reached Darwin launchd on retail 1920x1080 and Server 1280x800 and 1600x900. The final Server run showed second CPU, AHCI, OHCI, keyboard, tablet and AppleIntel8254XEthernet, a MAC and en0 link indication despite no backend. No network traffic verified. No SMC configuration used, DSMOS completion and GUI interaction unverified. No installed or backup disk attached. EFI pixel and HFS+ tests passed across all seven modes. sh test-utm.sh and 14 Python tests passed. See VM-Tests/work/hw-final-server.log, hw-server-800.log, hw-retail-1080-norom.log and gop*.log.

Next check actual installer UI at widescreen resolution with the existing compatible SMC setup, including tablet calibration and scrolling. Continue storage and audio compatibility checks on disposable guests. Intel devices still come from QEMU.

## Native translator checkpoint

46ea908 and a327b61 add register arithmetic and bounded shifts/rotates with overwritten flags, plus PT_CPU_ROUNDS=10 sh test-jit.sh --cpu. See experimental/intel/CPU-RESULTS.md and CPU-SAMPLES.csv for 1,000 timing samples on the M4. Direct median ratios 1.09–2.56x, grouped 1.14–3.54x. Direct Xorshift lost three rounds. Small hot-cache kernels only. The JIT cannot run the macOS Geekbench executable. No installed guest changes.

Native full suite passed 202 QEMU comparisons, 250000 modeled requests and 1159 shift/rotate cases. Baseline target CPU check and ASan/UBSan checks passed. Logs in VM-Tests/work/cpu-{suite,baseline,sanitize,isolated-10}.log. Retain both layouts and compare results before timing optimizations.

### Previous shared frame checkpoint

a3da744 and 4cd7612 add warm 64-call measurements and shared frame exchange with a disposable QEMU memory-backend-file. COM1 still carries control, code and limits. Only the cooperative assembly guest participates. No installed VM changes. Both builds on M4 passed 250000 modeled requests and 202 QEMU differential comparisons. The 336-call live code replacement case matched all 60 handoffs. ASan/UBSan steady checks passed. Logs in VM-Tests/work/steady-{full-native,full-apple-m1,sanitized,rotated}.log.

PT_JIT_STEADY_SAMPLES=9 PT_JIT_STEADY_ROUNDS=6 sh test-jit.sh --steady rotated all 6 policy/transport combinations. 54 timed windows each after warmup. Delayed retry serial vs mapped medians per 64 calls were 46.570 vs 2.034 ms for isolated misses (56 native), 36.888 vs 6.550 ms for clustered misses (32 native), 3.480 vs 2.891 ms for sustained misses (0 native). Serial timings vary widely. Immediate retry cap 8 lost three native calls on the clustered trace and was slower mapped for sustained misses. These numbers measure fixture transport, not VM speed.

Next, reduce the remaining COM1 synchronization cost. Test a bounded mailbox with sequence checks, explicit timeouts and clean guest exit. Keep original serial and mapped paths as independent controls. Keep Snow Leopard on QEMU.

### Previous adaptive retry checkpoint

b0abf7b and aa0c4e6 add adaptive fallback windows, captured resident replay and PT_JIT_RETRY_ROUNDS=5 sh test-jit.sh --retry. All fixture-only. No installed VM changes. Both native and apple-m1 targets on M4 passed 250000 modeled requests and 202 differential comparisons. Retry checks passed ASan/UBSan. See VM-Tests/work/replay-full-*.log, replay-sanitized.log and replay-isolated.log.

Five rotating runs on the 256-call sustained case kept 98 native returns. Fixed retry used 164 handoffs, 13456 bytes, 191.77 ms live, 4304 ns replay. Cap 8 used 52 handoffs, 5216 bytes, 117.40 ms, 2365 ns replay. Waiting for four empty replies before doubling used 62 handoffs, 5956 bytes, 151.02 ms, 2529 ns replay. The 80-call edge case dropped from 58 native calls to 52 under immediate doubling. Delayed doubling kept 58. On the 448-call mixed workload live timing was noisy and fixed retry won the isolated run. No universal switch. Replay groups immutable directories, excludes QEMU and does not estimate whole-system speed.


### Previous chain checkpoint

52c6297 and cc3ba66 add linked_chain, --linked-chain and optional RETRY. The cooperative guest and worker use bit 3 of RAX to select a caller. Code changes, yields, faults, missing targets and fallback tested. Both builds passed 250,000 modeled requests and 202 differential QEMU comparisons on M4. After adding retry, reran cache, worker and batch tests on both targets and with ASan/UBSan. See VM-Tests/work/chain-full-*.log and retry-*.log. The 7,736-call mixed fixture and 224-frame single-call trace passed, including 12 partial returns.

Retry runs one unfinished call in QEMU and offers the rest back to native. On 448 calls it raised native coverage from 120 to 376 and increased handoffs from 24 to 92. Native build elapsed time including boot and serial I/O rose from 0.160s to 0.361s in one sample. Keep this opt-in. No installed guest changes.


### Previous slice checkpoint

ae9f548 and b22d3f6 add linked_slice and an in-process timing harness. The host polls every 1–64 calls and can yield, invalidate or replace code, and resume from completed work. Tests cover 130 fault positions and six early exits. ASan and UBSan passed. Both apple-m1 and native builds ran on the M4 with 250000 modeled requests and 202 QEMU state comparisons each. Logs in /Volumes/e7400/Ptolemy/VM-Tests/work/slice-verified-{apple-m1,native}.log and slice-asan.log.

With PT_JIT_TIMED_CALLS=4000000 sh test-jit.sh --in-process, the shared x86 loop runs 64 calls per iteration on both engines. Median M4 native vs QEMU TCG ns per inner call from the full suite were table 5.00 vs 16.17, Oz 8.25 vs 31.11, sum-Oz 16.30 vs 59.18, O2 7.78 vs 31.02, sum-O2 10.00 vs 51.75. All 400 state bytes matched. These are isolated private-memory routines. QEMU timing includes marker overhead. No installed VM performance claim.


### Previous batch checkpoint

6c5a45b, 3a056b9 and 2aa6154 add --linked-batch for 1–64 repeated invocations with identical entry PC and no intervening guest work. The worker validates the directory once, retains native flags and restores the checkpoint before a failed call. It returns the completed count and last committed state. The guest executes the remainder from that entry in QEMU. This is cooperative, with no automatic detection, interrupt handling or integration into the installed Snow Leopard VM.

Run PT_JIT_BATCH_GROUPS=64 PT_JIT_REQUESTS=250000 sh test-jit.sh in experimental/intel with Homebrew on PATH and external VM storage. Both targets on the same M4 passed 250,000 modeled requests, 16,384 carry-dependent native batch comparisons, all 64 stop positions, 541 continuations and 202 differential checks. Logs in VM-Tests/work/batch-final-{native,apple-m1}.log. Mixed schedules were tested separately on both targets in mixed-{native,apple-m1}.log. Each matched QEMU for 57,920 invocations across 1,920 batches including 726 partial and 357 zero completions. Both Clang optimization levels passed 1,488 nested invocations each. ASan and UBSan passed cache, stack, flag, dispatch and batch tests in batch-asan.log.

Native 16,384-callback run (batch-optimized.log) used 1,933,328 bytes with one callback per handoff vs 27,024 bytes with 64. The batched run took 1.633 seconds including boot vs 0.162 seconds QEMU-only at the same width. Times vary with host load. Median warm CPU-only ns per call over nine runs (batch-timing.log) were 10.04, 8.48, 8.11 and 7.80 at widths 1, 4, 16 and 64.


### Previous sustained execution checkpoint

f7d217f, b2fa70d and 54c98cf add streamed resident stress tests, long-lived QEMU handoffs and an independent full-frame model. The stack guest uses an 8-byte bitmap and changed words on COM1, refreshing every 64 calls. Its shadow tracks only frames sent by the guest. The JIT pipe still uses full frames. The cooperative fixture is isolated from the installed VM.

From experimental/intel run PT_JIT_PASSES=512 PT_JIT_REQUESTS=250000 sh test-jit.sh with Homebrew on PATH. Repeat with PT_JIT_CPU=apple-m1. Defaults are 16 passes of 16 calls and 2,048 worker requests. The maximums are 4,096 passes and 1,000,000 streamed requests.

Both targets on this M4 passed 250,000 modeled worker requests, 541 cooperative continuations, 148 frame transfers, 256 long-run calls and 202 differential checks (VM-Tests/work/extended-{native,apple-m1}.log). ASan/UBSan passed 250,000 requests (stream-sanitized.log). A separate native million-request run passed with 148,093 compiled, 445,374 cached, 86,706 expected faults and 319,827 expected rejections (stream-million.log).

Both 8,192-call runs (soak-native.log and soak-apple-m1.log) passed and used 8,794,624 COM1 bytes with ordinary replies vs 1,087,016 compact. Native timings were 155.76 s full, 21.75 s compact, 4.67 s QEMU only. M1-target timings were 241.78 s full, 28.66 s compact and 5.28 s QEMU only. These were separate runs on the same hardware with varying host load. Serial handoff is still slower than QEMU alone for these tiny calls. These are harness results, not Snow Leopard timings. The expanded Python oracle also passed 512 calls on each build (soak-oracle-{native,apple-m1}.log) and 16,384 on native comparing compact vs QEMU-only (soak-verify.log). The 16,384 run omitted the slower full worker leg.


### Previous resident checkpoint

201deb8 and 859ad61 skip local target scans for external direct calls and add --linked-resident. Publish the full directory when code or visibility changes, otherwise pass PC, zero count and the stack frame. A failed replacement disables reuse. The cooperative guest compares immutable source offsets, lengths and guest PCs. The host tracks updates through QEMU-only turns. This is still a CPU test harness, with Snow Leopard running under QEMU.

Both native and apple-m1 on this M4 passed 541 continuations (125 compiled, 253 cached, 103 controls, 60 fallbacks) and 202 differential comparisons. See VM-Tests/work/reuse-{native,apple-m1}.log. The 11 resident fixtures used 608 bytes of serial code traffic including tags vs 2,430 before, excluding state. The additional 2,048 modeled resident calls passed separately on both targets and ASan/UBSan (143 faults and 672 rejections expected). See reuse-model-{native,apple-m1}.log. Sanitizers also passed the stack, cache, flags and 100,000 decoder inputs.

Native medians across nine runs of the 18-byte CALL test were 16.7 ns single, 21.0 ns split and 13.5 ns resident. See reuse-timing.log. These exclude transport and QEMU.

### Previous linked function checkpoint

4fea238 adds --linked with up to four independent 192-byte images per request. Calls and tail jumps can reach other registered entries. Returns can only reach known call continuations. The worker checks all bytes on each invocation, rebuilds the ARM64 dispatchers when slot contents or visibility change, and shares stack tags and fuel across images. Guest fixtures still supply entry points and code. No Snow Leopard runtime integration yet.

Both native and apple-m1 on this M4 passed 480 QEMU continuations (111 compiled, 230 cached, 92 controls, 47 fallbacks), 202 differential checks, 380 return sites, 15 malformed linked requests and 6,144 indexed accesses. See VM-Tests/work/linked-final-{native,apple-m1}.log for the final handoff runs and linked-{native,apple-m1}.log for differential runs. ASan/UBSan passed the native cache, flags, stack and dispatch checks and 100,000 linked decoder inputs. The native warm 18-byte CALL microbenchmark measured 18.1 ns single and 23.1 ns split (measure-native.log), excluding serial and QEMU.


### Previous indirect call checkpoint

94ed556 and 5b4bc98 add indirect CALL and JMP through registers and checked memory in --stack mode. Full guest PCs resolve only to decoded instruction starts in the current 192-byte image. Ten Core 2 callback variants exercise target changes, external fallback and cache reuse. Indexed table reads outside the window fault and retry under QEMU.

Both native and apple-m1 builds on the same M4 passed 411 cooperative continuations (95 compiled, 203 cached, 79 controls, 34 fallbacks) and 202 QEMU differential comparisons. See VM-Tests/work/table-{native,apple-m1}.log. The extended stack suite ran separately on both targets with 6,144 indexed cases in table-stack-{native,apple-m1}.log. ASan and UBSan passed cache, stack, flags, dispatch and 100,000 stack decoder inputs without executing random bytes.


### Previous frame pointer checkpoint

981650c and e26ce42 add guest frame pointers, signed byte RBP offsets, LEA, LEAVE and explicit MOV RSP,RBP / POP RBP. Stack mode sends a 400-byte frame with RBP after RDI. Other workers still use 392 bytes. Copied pointer stores can target aligned live data slots in the current frame. Negative frame-relative displacements can access the bounded red zone. The return PC and outer frames remain protected. Nine pinned Core 2 objects in jit/frame_cases.py exercise -fno-omit-frame-pointer with saved frame chains checked against Python and QEMU.

Both native and apple-m1 builds on this Mac Studio passed 359 continuations (85 compiled, 183 cached, 69 controls, 22 fallbacks), 202 differential comparisons, 1,176 frame-pointer access cases and 180 frame teardown cases. See VM-Tests/work/frame-native.log and frame-apple-m1.log. The 180 cases ran separately for native after the suite started. ASan/UBSan passed cache, stack, arithmetic and dispatch checks and 100,000 decoder inputs without executing random code.


### Previous local variable checkpoint

89b720f adds bounded SUB/ADD RSP by multiples of eight up to 120 bytes, aligned 32/64-bit local loads and stores and a checked red zone. 6b5b620 adds MOV from RSP and a checked store through a base register naming the current top data slot. The byref fixture passes the guest address to a second C function. All stack mode changes remain private until a balanced return.

Both native and apple-m1 builds on this Mac Studio passed 315 continuations (74 compiled, 161 cached, 58 controls, 22 fallbacks), 202 differential comparisons, 512 generated stack frames and 1,440 local access cases each. See VM-Tests/work/byref-native.log and byref-apple-m1.log. Tests check every possible byte address for the indirect store, stale pointers and saved return PCs. ASan/UBSan passed cache, stack, dispatch and arithmetic tests plus 100,000 decoder inputs without executing random code.

### Previous stack checkpoint

135d0ea adds --stack mode with direct local CALL rel32, RET and register PUSH/POP. Entry RSP is fixed at 0x60f8. The guest mirrors the outer return slot before the handoff. X5 tracks the private RAM offset and X6 tags 15 local stack slots as saved data or return PCs. A failed run discards its private state. Branches return only to decoded continuations. afc8a20 verifies a compiled caller around both the scalar and vectorized sums in one handoff. Both caller fixtures resolve checked Mach-O branch relocations and compare the stack with QEMU and Python.

Both native and apple-m1 builds on this Mac Studio passed 295 continuations (69 compiled, 151 cached, 53 controls, 22 fallbacks), 202 differential comparisons and 512 generated stack frames each. See VM-Tests/work/caller-native.log and caller-apple-m1.log. The sixteenth nested push falls back, and the recursive test reuses the cached image after the fault. ASan/UBSan passed cache, stack, dispatch and arithmetic tests and 100,000 decoder inputs without executing random code.

### Previous result-driven handoff checkpoint

526d9d1 adds two result-driven 32-call guest runs. The guest selects the next address and array length from the rotated return value, passes it in RDX, and writes the raw result back into its array. One changed seed bit redirects the second call. Python predicts every PC, input and output independently. Full entry and continuation frames match QEMU-only boots.

6f6e9f7 translates 32/64-bit BSWAP to ARM64 REV and keeps ROL RDX,1 as an unsupported control in the 31-call mixed fixture. c7f7bbf registers fixed images once per boot with --resident. The mutable fixture still uses --dispatch with current bytes on every request. Both use the four-slot PC and image cache from e305d09. 7c87332 sends only flags and registers when RAM matches. The guest always returns a full verification frame. The two dynamic traces used 29,844 and 29,572 COM1 payload bytes, 27.0% and 26.3% below calculated full transfers.

Both native and apple-m1 builds on the same Mac Studio passed 267 continuations (63 compiled, 140 cached, 46 controls, 18 fallbacks), 202 QEMU differential cases, 5,064 arithmetic checks, 256 BSWAP frames plus 256 rejections, 4,096 modeled dispatches, 6 resident lookups, 12 malformed inputs, 288 optimized results and 9 expected bounds faults. See VM-Tests/work/compact-native.log and compact-apple-m1.log. Cache, dispatch and flag tests also passed under ASan/UBSan.

### Earlier cooperative handoff checkpoint

a823659 includes the first cooperative guest swaps. fd7dc8f links conditional exits and tracks flags across blocks. b2ce7b1 added COM1 handoffs. 076f805 handles the bounded DEC/JNZ/RET Clang leaf form and verifies carry. The latest commit adds memory-source ADD/XOR and compiled array reductions. See experimental/intel/README.md for the two test-jit.sh commands. Both compiler targets ran on one Mac. The 64-slot cache is single-threaded. Its cached graph is reusable only after matching all guest bytes.

Both runs passed 202 QEMU comparisons and 60 cooperative continuations apiece. Each includes 13 fresh translations, 25 cache hits, 15 forced controls and 7 fallbacks. The 64 Python reference cases partly overlap those comparisons. Cache ASan/UBSan checks passed. Logs are in VM-Tests/work/final-native.log and final-apple-m1.log. A temporary build deliberately substituted XOR for ADD and failed the fold sum comparison as expected (negative.log).

The two-sector guest is an instrumented fixture. It sends six GPRs, RFLAGS, three XMMs, 256 bytes of RAM and its routine over COM1 to a persistent worker. It executes the original routine if the worker rejects it or faults. No production TCG interception or Snow Leopard acceleration is present. Only the bounded leaf ABI is handled. Keep the installer and installed guest separate. A practical next step is to capture real Core 2 compiler traces outside the fixed fixture and measure how many complete blocks can be translated. General register and flag state, exception delivery and guest memory translation are still prerequisites for transparent fallback.

### Previous memory milestone

5189ab8 adds 32/64-bit MOV loads and stores, including scaled index and signed displacement, within 0x6000..0x60ff. 79afe3f pairs ARM64 register transfers and selects native Apple silicon only. Run PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin sh test-jit.sh from experimental/intel. Use PT_JIT_CPU=apple-m1 for the baseline build. Apple Clang reported apple-m4 native and apple-a14 for apple-m1. Both builds passed on this one Mac, each with 137 QEMU comparisons, 64 Python reference programs, 20 rejected inputs and 25 expected bounds faults. See VM-Tests/work/cpu-native.log, cpu-apple-m1.log and mem3.log through mem5.log. The latter three are the memory checkpoint benchmark. Microbenchmarks exclude translation time and cannot predict OS performance.

Keep the Snow Leopard guest profile at Core 2 Duo through SSSE3. The JIT covers a subset, including forward short Jcc, CMP, TEST, packed SSE2 and SSSE3 PSHUFB. Bounds faults discard the run. No precise x86 exceptions, paging, MMIO, floating point, full RFLAGS or 32-bit mode yet. Snow Leopard still runs separately under QEMU.

## Current result

With the public OSX-KVM OpenCore-Boot.sh AppleSMC configuration provided as data through stdin, retail (4096 MiB) and Server (2048 MiB) both reached the graphical installer welcome page after selecting English with Return. Server (4096 MiB) reached its language chooser. Evidence lives in /Volumes/e7400/Ptolemy/VM-Tests/evidence. ReportCrash appeared even on successful boots. Do not infer fontd failure from that process alone.

The Intel launchers put per-run workspaces under /Volumes/e7400/Ptolemy/VM-Tests by default. Keep test VM disks, firmware and captures on a non-boot volume. PT_VM_ROOT can select an existing alternative. Boot volume paths are rejected. Prior scratch was moved from system temp to VM-Tests/prior-runs. Historical one-off scripts there still contain obsolete paths. Use the current launchers. Do not run archived scripts against their old temp paths.

PT_WINDOW=1 starts a local Swift preview with pointing and navigation controls. For the GUI use PT_OSK_FILE with a compatible local file outside the repo. The local VM-Tests/work/public-test.sh helper used for the comparison fetched a public script as text, extracted only the matching field and piped it into the launcher. It did not execute downloaded code. It is outside Git. Guest media stayed read-only. Keep physical disks detached. See the target validation below.

Target attachment is opt-in. The DVD is read-only, networking disabled, and the EFI variables and firmware copies are disposable. Do not commit installer files or firmware images.

## Writable target checkpoint

Retail with 4 GiB successfully partitioned /Volumes/e7400/Ptolemy/VM-Tests/targets/Snow-Test-01.qcow2 (32 GiB virtual) in the guest. The GUID partition table has an EFI System Partition followed by a journaled HFS+ volume named Untitled 1. First Aid reported OK. Host qemu-img check found no errors. The primary GPT header and partition array checksums matched. The Server 2 GiB trial used a separate blank 32 GiB image in VM-Tests/snow-target-rvzvo7tv. Do not attach the same image to concurrent guests.

The first retail reboot moved the temporary EFI driver to FS1. The startup script now tries FS0 then FS1 before remapping. The repeat detected the existing volume and booted the DVD at disk1s3. Review VM-Tests/evidence/disk04.log and disk05.log. Disk Utility screenshots are Snow-Disk-GUID.png and Snow-Disk-Verified.png.

The user authorized accepting the retail license. Default installation succeeded on Untitled 1. Evidence includes Snow-Installed.png, install01.log, check-installed.log and Snow-Setup-Assistant.png. The guest automatically restarted. qemu-img check passed. Snow-Installed-backup.qcow2 in targets was verified with cmp before first boot. Preserve that offline backup.

The first DVD-free attempt failed because the 128 MiB HFS+ catalog exceeded the 64 MiB cap. After raising the cap, installed02 mounted disk0s2, started launchd and reached the country selector in Setup Assistant. No account created. Boot-Snow.command in VM-Tests launches the installed disk. It uses the system Python and work/installed.efi from that successful boot, plus the public AppleSMC template if PT_OSK_FILE is unset. Do not launch twice. Shut down the guest before relaunching. Rebuild the cached EFI driver if the sources change. Local /usr/local/bin/lld-link and /usr/local/bin/python3 are Intel binaries.

For an interactive session set PT_TARGET to the full Snow-Test-01.qcow2 path, set PT_WINDOW=1, provide compatible SMC configuration through PT_OSK_FILE and omit PT_OBSERVE_SECONDS. The one-off public-test.sh sets a deadline and must not be used to perform installation. Use PT_NEW_DISK_GIB only to create a separate blank disk.

## Reproduce

Run from the Mac with UTM in /Applications, its QEMU 10.0.2 frameworks, clang, lld-link, NASM and Python 3 with lzma.

```sh
cd /Volumes/e7400/Ptolemy/ptolemy/experimental/intel
D='/Volumes/Superdrive/Virtual Machines/Installers'
SERVER="$D/OSX Server 10.6/OSX Server 10.6.dmg"
RETAIL="$D/Mac OS X 10.6 Snow Leopard.dmg"
sh test-utm.sh
sh test-efi.sh "$SERVER"
sh boot-snow.sh "$SERVER"
sh boot-snow.sh "$RETAIL"
```

## Working components

- The CPU probe verifies Core 2 Duo features and rejects a single CPU. The EFI probe checks graphics pixel readback and the HFS+ header.
- `relocate.py` verifies the exact UTM firmware hash and rebases PEI, DXE and LockBox by 32 MiB in a temporary copy. S3 is disabled. Stock firmware blocks low allocations. Use `PT_STOCK_OVMF=1` to reproduce that failure.
- `hfs.c` maps the read-only DVD, handles fragmented data via the overflow tree and presents the x64 slice of Apple's universal EFI loader. `console.c` supplies ConsoleControl. `clock.h` supplies a 250.025 MHz FSB for the virtual CPU's 4x multiplier.
- Server 10.6 build 10A433 and retail both reached 64-bit Darwin 10.0.0, EFI runtime initialization and RTCLOCK. The loader warns that it found no root UUID. Do not treat kernel startup as proof the installer works.

## Local userspace milestone

- At 4 GiB the scheduler advanced while IOKit was sleeping in a nested allocation during mkext XML parsing. QEMU translated both 0xffffff8001550000 and 0xffffff800a4ca000 to physical 0x86000. Reserving that single page in the guest EFI driver let ACPI start on both 2 and 4 GiB. The exact reason for the alias remains open.
- A 4 ppm TSC offset fixed scheduler calibration but still triggered a commpage panic at ffff1780. The new 100 ppm offset exceeds SLOW_TSC_THRESHOLD (1000067800 Hz).
- MWAIT (0f 01 c9) at AppleIntelCPUPowerManagement + 55717 faulted with ECX=1. One core also failed. Disabling MONITOR caused an invalid opcode. idlehalt=0 worked, at a cost in host CPU usage.
- The QMP probe now waits up to 30 seconds for a cold greeting and observes for 90 seconds after RTCLOCK. It requires advancing scheduler ticks, IOCatalogue, rootvnode, BSD root and launchd. PT_RAM_MB=2048 tests the smaller configuration. PT_OBSERVE_SECONDS=3 is a short negative control.
- Server at 2 and 4 GiB and retail at 4 GiB reached disk0s3 and launchd. The 2 GiB Server and 4 GiB retail runs passed the new 90-second probe. The 4 GiB Server run used the preceding probe with a 120-second window and confirmed both markers in its serial log. The DVD is accessible via AppleAHCI and ATAPI despite the loader UUID warning.

## Server driver-cache verification

On the 4 GiB Server run, the 5,182,461 bytes at guest physical address `0x773000` matched the x86_64 slice at byte offset 6,108,497 of an independent 7-Zip extraction of `System/Library/Caches/com.apple.kext.caches/Startup/Extensions.mkext`. SHA-256 was `2a939205382237920362ceb0a254a5562125226acf5dd5c9d386767cecace5c9`. This checks the entire compressed archive slice in guest RAM. It does not validate subsequent decompression or kernel allocations.

## Earlier display milestone

OVMF offered GOP on two handles but neither was ConsoleOutHandle. Installing the existing interface there gave Darwin an 800x600 framebuffer. Mode selection now requests 1024x768. The x86_64 PE_state symbol is 0xffffff8000698b80. Its 64-bit fields at offsets 8 through 40 showed base 0xc0000000, stride 4096, width 1024, height 768 and depth 32. Both Server (2 GiB) and retail (4 GiB) passed the revised 90-second QMP check and produced PPM files. The EFI GOP pixel and HFS+ header tests passed too.

For a later capture, use a fresh output filename.

```sh
PT_OBSERVE_SECONDS=180 PT_POINTER_TEST=1 PT_SCREENSHOT="$PWD/snow.ppm" sh boot-snow.sh "$SERVER"
```

The longer 4 GiB Server display run reached AppleDisplay, kPEEnableScreen and a gray screen with a mouse cursor. The last serial milestone was Waiting for DSMOS. No installer window confirmed. The follow-up below distinguishes the SMC and no-SMC cases.

Logs in /Volumes/e7400/Ptolemy/VM-Tests/prior-runs include bigg.ser and bigg.ppm (longer display run), retail-display.log and server-display.log (90 seconds), extended.log (240-second control started before the display fix). Kernel addresses apply to x86_64 XNU 1456.1.25 only. Verify them with nm on other builds.

## Earlier guest input and service startup

The launcher now attaches pci-ohci, usb-kbd and usb-tablet. QMP absolute motion reached both guests. PT_POINTER_TEST=1 sends one event without a click. The live _allproc snapshot uses 0xffffff80006955b0 and the name field at offset 0x2bc from _proc_name. It samples allowlisted names every 15 seconds. The language chooser LCA and WindowServer both started, but the gray screen persisted. A process name alone cannot prove a working dialog.

- Without SMC, both installers showed Waiting for DSMOS with fontd present in late snapshots.
- QEMU's isa-applesmc already creates the ACPI SMC node. Skip the temporary SSDT experiment, which duplicates that device. With just the built-in device and no key, AppleSMC attached, DSMOS arrived, and ReportCrash appeared while fontd was absent. The x86_64 fontd __TEXT segment carries SG_PROTECTED_VERSION_1. A crash report would be needed to identify the crashed process with certainty.
- PT_OSK_FILE optionally accepts a user-supplied local file. This early control used only synthetic input. See the current result above. Do not put the value in the repo, log or command line. Test with the same media and compare fontd, ReportCrash, DSMOS and the final image. Run python3 -B -m unittest test_kernel_probe for host-only checks.
- Temporary test prefixes under /Volumes/e7400/Ptolemy/VM-Tests/prior-runs are usb (Server), retailusb (retail), native (Server bare QEMU SMC), mouse (relative input control), smc (redundant SSDT) and check-input (integrated probe). These logs are local diagnostics only.

## Future x86 engine

The current Intel prototype uses UTM QEMU TCG for CPU translation and Q35 devices. Production Ptolemy uses Epicycle for PowerPC and its own G4 hardware models. No Intel translation runs in Epicycle. Keep a working QEMU configuration and an offline copy of the guest as a reference.

1. Record the guest build, CPUID, RAM, vCPU count, firmware and disk layout. Measure repeated cold boots to launchd and Setup Assistant separately from preview capture overhead.
2. Start with deterministic, standalone x86 instruction tests. Compare register state, defined flag bits, memory writes, fault address and restart PC against QEMU. Cover 32-bit and 64-bit execution. Test page crossings, self-modifying code and concurrent memory ordering before performance work.
3. Use the same tests for an ARM64 translator. Benchmark block dispatch, memory accesses and exception paths on the Mac Studio. Review Epicycle's block cache and invalidation design for reuse. The x86 decoder, page tables, privilege transitions, APIC and exception delivery need their own implementation.
4. Keep the guest-visible hardware stable. QEMU provides the chipset as well as the CPU today. A new translator needs an explicit device interface or separate device models. Verify EFI, Darwin, disk I/O and the GUI in order using independent copies of the same image. Avoid claiming speedups until repeatable whole-system runs exist.

## ARM64 host verification

installed03 ran a disposable copy of the verified backup with PATH=/usr/bin:/bin:/usr/sbin:/sbin and PT_INSTALLED_EFI pointing to work/installed.efi. ARM64 system Python and QEMU ran without invoking the Intel linker. The 120-second headless test passed launchd and disk0s2 checks and the final screenshot Snow-ARM64.png shows Setup Assistant. The disposable copy was removed. The original installed02 preview was left running at Welcome. The host logged AppKit service connection errors so confirm actual window visibility before assuming input is available. Boot-Snow.command now uses the same system PATH and cached driver for the next launch. Rebuilding EFI from scratch on this Mac still requires an ARM64 replacement for the Intel linker to eliminate Rosetta at build time.
