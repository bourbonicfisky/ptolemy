# Independent Snow Leopard graphics diagnostics

The default build opens a software framebuffer. PT_XNU_OPTICS adds a
PCI device at 03.0, with ATI 1002:71c5 IDs, 64 MiB VRAM, two CPU
apertures and a register BAR. It uses the same Optics frontend and Metal
executor as the PowerPC board. The diagnostic does not start QEMU, load
TCG, or require the legacy PCI wrapper. In secondary mode the firmware display remains
at 02.0. PT_XNU_PRIMARY=1 removes that display and hands the boot panel
to the X1600. The guest base stays read-only. Writes are volatile by default.

From experimental/intel on an Apple Silicon Mac with Metal access and NASM, using
the disk, kernel, mkext and private PT_OSK_FILE from the native boot:

```sh
work=$(mktemp -d)
sh test-native-optics.sh "$work"
PT_XNU_OPTICS="$work/liboptics.a" PT_XNU_PROFILE=1 \
    sh build-native-snow.sh "$work/bin"
"$work/bin/ptolemy-xnu139" --check-desktop "$disk" "$kernel" "$mkext" \
    >"$work/boot.log" 2>&1
python3 jit/profile-map.py "$work/boot.log" >"$work/map.csv"
```

Exit 77 from the device test means Metal was unavailable. Use a fresh
directory per build. Omit PT_XNU_OPTICS for the original machine, or
PT_XNU_PROFILE for a build without interpreter counters.

## Native 144 primary display

After building the archive above, run the following with a stopped test disk
that logs into Finder automatically and uses a US keyboard layout.

```sh
PT_XNU_PRIMARY=1 PT_XNU_OPTICS="$work/liboptics.a" \
    sh build-native-snow.sh "$work/primary"
PT_XNU_PANEL=1920x1080 PT_XNU_CHECK_POINTER=1 PT_XNU_CAPTURE="$work/final.bgra" "$work/primary/ptolemy-xnu139" \
    --check-gpu "$disk" "$kernel" "$mkext" "$work/primary/guest-gpu" \
    >"$work/gpu.log" 2>&1
python3 optics/check-boot.py --native-gpu "$work/gpu.log"
```

The diagnostic attaches an in-memory FAT16 volume on the second SATA
port, boots the system partition on disk1 and sends keystrokes to the
guest to open Terminal and run the probe. Only use the freshly built
probe. The test reads numeric milestones via CPUID and requires all six
in order. A desktop PASS alone is insufficient. The optional capture
writes a new panel-sized BGRA file at exit. The product viewer omits the test
disk, scripted input and CPUID reporting. To build the viewer, use the
same two build variables with sh build-native-snow.sh --product "$work/app".

The EFI boot surface starts 32 KiB into VRAM. Scanout follows the guest's
surface address and composites the cursor. The panel stays fixed until
the next boot. PT_XNU_PANEL accepts 1024x768, 1280x800, 1600x900 (the CLI
default) and 1920x1080. The launcher picks the largest verified size that
fits the available window area, or a saved manual selection. To build
the launcher from the project root with the archive created above, run

```sh
PT_XNU_PRIMARY=1 PT_XNU_OPTICS="$work/liboptics.a" PT_PRODUCT_LABEL=Native-144 \
    PT_PRODUCT_BUNDLE_ID=org.ptolemy.experimental.native144 sh tools/build-product.sh --test
```

Set PT_XNU_CHECK_POINTER=1 on the diagnostic to click the Apple menu twice
before opening Terminal. This optional test expects the default dark wallpaper
and checks for the light menu background appearing and disappearing.

### Native 144 results

At 1920×1080 the desktop rendered through a 2,112-pixel-wide intermediate
target. R500 uses bits 15 and 16 of TX_FORMAT2 for the high bits of
width and height (see the [Mesa register definitions](https://chromium.googlesource.com/chromium/deps/mesa/+/3a0db227ffe90888ad760c61a63226988c974e00/src/mesa/drivers/dri/r300/r300_reg.h#1536)).
The previous decode wrapped at 2,048. The fix calculates both dimensions
before deriving reciprocal texture sizes and pitch. The R300 path retains
the original 11-bit fields. Changing VRAM capacity and internal resolution
in separate trials did not correct the dark menu bar.

The [1080p run](../../../VM-Tests/evidence/native144/gpu22.txt) passed
the Apple menu open and close test and all six GPU milestones with
6,938 draws, 495 blits and zero refusals, faults or timeouts. The
[guest framebuffer](../../../VM-Tests/evidence/native144/1920x1080.png)
shows the corrected menu bar. [Device tests](../../../VM-Tests/evidence/native144/metal.log)
cover width and height extensions, explicit pitch and 4,096-texel limits.

The optional PT_XNU_OVERLAY path selects a private SQLite database. The
launcher omits it for automated checks and temporary sessions. An exclusive
lock protects a single writer. Each ATA write commits all scatter/gather
parts as one transaction. Reads fall through to the base on unchanged pages.
[Storage tests](../../../VM-Tests/evidence/native144/storage.txt) cover
locking, changed base detection, reopening and unchanged adjacent sectors.
A header and timestamp check cannot detect every possible base edit.

Two 1600×900 boots with the same disposable overlay reached Finder
([first boot](../../../VM-Tests/evidence/native144/save1.log),
[second boot](../../../VM-Tests/evidence/native144/save2.log)). The database
contained 4,491 changed pages after the first boot and 5,584 after the
second. SQLite quick_check returned ok both times. These tests stop at the
desktop. They do not exercise the guest Shut Down menu or game installation.

### Native 143 widescreen results

The [1280×800 run](../../../VM-Tests/evidence/native143/gpu18.txt) and
[1600×900 run](../../../VM-Tests/evidence/native143/gpu17.txt) passed the
guest API checks and the panel register checks. The runs recorded 6,915
and 7,122 draws respectively, with no command refusals or translation faults.
The [device tests](../../../VM-Tests/evidence/native143/metal.txt) cover
the first and last pixel, clipped cursor and scanout buffer boundary at
each of the four sizes. These checks are separate from full guest boots.
The first [1920×1080 product run](../../../VM-Tests/evidence/native143/product.txt)
reached the expected surface dimensions but failed the desktop pixel check.
The [1080p capture](../../../VM-Tests/evidence/native143/1920x1080.png)
shows an almost transparent menu bar. Native 143 excluded 1080p from automatic
selection. The longer test later stopped on opcode 92 in 32-bit code.
The accumulator XCHG family now passes the CPU tests. This change
does not address the earlier menu bar failure.

The [1600×900 pointer run](../../../VM-Tests/evidence/native143/gpu19.txt)
measured 1, 1,445 and 26 light pixels out of 1,600 sampled before opening
the Apple menu, while open and after closing it. It then passed all six
graphics milestones with 7,004 draws, 474 blits and zero refusals, translation
faults or device timeouts. The test uses the viewer's tablet conversion.
It does not measure physical mouse latency or host window resizing.

### Native 142 primary display results, December 15, 2026

The [native guest test](../../../VM-Tests/evidence/native142/gpu15.txt)
completed all six milestones. The [guest framebuffer](../../../VM-Tests/evidence/native142/guest-gpu.png)
shows Quartz Extreme enabled, ATI Radeon X1600 OpenGL Engine 2.0 ATI-1.6.0
and the first readback. The capture preceded the final Terminal repaint.
All 1,024 RGBA pixels matched red for OpenGL and cyan for CIColorInvert in
the accelerated CGL context. Metal completed 4,875 draws across the run.
The ring reported 503 blits, zero refusals and zero translation faults.
The desktop and probe together took 207 seconds, with 98.39% of steps
translated. This measures one filter and a simple OpenGL primitive.
It does not establish hardware execution of every internal filter stage,
full API coverage or game frame rates.

The [packaged AppKit check](../../../VM-Tests/evidence/native142/product2.txt)
independently reached the desktop with 160 draws and 36 blits.

## What the tests establish

* The synthetic PCI test programs a VRAM page table, reads the X1600
  PM4 fixture from guest RAM and verifies the fence and read pointer.
  Both default and strict 1× runs check five pixels after six Metal draws
  and a blit, including alpha blending and adjacent texture samples.
  The first default run found reversed brush bytes. The Intel X1600 fill
  now matches its little-endian aperture and both tests passed.
  It checks byte order, bus mastering, page permissions, memory bounds
  and interrupt mask and acknowledgement. The separate Metal test runs
  the RV530 desktop filter against a CPU reference with two texture sizes.
* PCI enumeration, MMIO accesses, command submissions, accepted packets
  and completed draws are distinct measurements. Check the Optics and
  pt-ring lines in the boot log. An idle ring alone proves no rendering.
* The desktop gate observes processes and the active framebuffer.
  For accelerated graphics, require the guest's main display to report
  Quartz Extreme, the accelerated OpenGL renderer and correct rectangle
  pixels, and the expected cyan Core Image CIColorInvert readback. The
  earlier results in optics/README.md used a different machine.

## Reading the translation map

Each row groups precise steps by reason and opcode family, then counts
kernel and user execution at each code width. The reader checks that
the row sum plus translated steps equals the run's step count. A repeated
string can account for multiple steps. Legacy prefixes on one-byte opcodes,
ModRM suboperations and third opcode bytes share buckets. The map measures
observed paths through boot. It cannot establish instruction-set completeness.

| Reason | Meaning |
| --- | --- |
| decode | No block emitted at a hot entry, including unsupported forms or page boundaries |
| cold | Block below the compilation threshold |
| exit | First translated instruction needed precise retry, including a memory miss |
| string | String operation could not use the bulk path |
| guard | No safe dispatch budget, including interrupt and timer boundaries |
| budget | First block exceeds the remaining slice |
| fetch | Code page unavailable to the translator |
| simd | Guest CPU state requires precise SIMD handling |

The event bucket means no opcode was decoded. All retries of one precise
step contribute one sample. The profiler reads the decoder's opcode directly
without a second fetch. It emits no operands or guest addresses in its rows.

## December 15, 2026 measurements

On the firmware display, two profiles reached the same desktop checkpoint
at 22,280,142,849 steps. Translating rotates, immediate IMUL, PAUSE, streaming
vector stores, BSWAP and unpack instructions increased translated coverage
from 98.39% to 98.82%. Subsequent changes added saturating arithmetic,
PMADDWD, high and low packed multiplies, and PSHUFD. Final coverage was
98.83%. Precise steps fell from 359,762,657 to 260,136,638. Elapsed time
went from 124.73 to 154.96 seconds with overlapping host workloads.
These runs do not establish a speedup.

| Largest remaining decode families on the firmware display | Steps |
| --- | ---: |
| CMPXCHG | 23,747,661 |
| C1 rotate and shift forms | 20,500,788 |
| PUSHF | 14,891,257 |
| F7 arithmetic group | 14,761,713 |
| CLI | 13,285,539 |
| POPF | 12,282,704 |

A further 44,602,093 precise steps came from first-instruction exits,
including 20,658,095 in the 8B MOV family. Investigate memory translation
misses separately from missing instruction forms. Preserve atomicity, fault
ordering, interrupt shadows and privilege checks in any new fast paths.

With Optics attached as a secondary device, the guest passed the same desktop check after
25,367,150,593 steps, 98.78% translated. The driver submitted nine
doorbells, 157 packets and 16 writebacks, with zero translation faults,
refusals or draws. The standalone renderer test exercised the later brush
fix. The guest run did not submit a blit. The secondary endpoint
remains available for isolated PCI tests.

## Native 145 session import and shutdown

To migrate a stopped legacy installation, supply its standalone original
disk and a **new** destination directory on a volume with enough free
space for both files. Keep the original adjacent .ptolemy-save folder in
place. The offline importer locks base.json, checks the recorded identity
and compares the backing name as bytes. It never opens a path from image
data. It accepts clean, unencrypted v3 disks with 64 KiB clusters and no
internal snapshots. Compressed clusters and incompatible features fail
the import. Only use trusted local test disks.

```sh
python3 -B native_import.py --copy-base "$disk" "$new_directory"
```

Enable **Machine → Keep Snow Leopard Changes**, then use **Machine →
Open Snow Leopard…** to select the copied .qcow2 file. Keep its
.qcow2.ptolemy.sqlite companion beside it. The disk appears after
conversion and database validation. A failed import may leave partial
files in the destination. Use a fresh directory for a retry.
Without --copy-base the importer produces changes.sqlite for CLI testing
with the original read-only disk and PT_XNU_OVERLAY.

To check graphics followed by a guest shutdown, use a disposable session
that logs into Finder. The test enters commands via the emulated keyboard.
It requires a US layout and no open dialogs.

```sh
PT_XNU_CHECK_SHUTDOWN=1 PT_XNU_OVERLAY="$work/shutdown.sqlite" \
    "$work/primary/ptolemy-xnu139" --check-gpu "$disk" "$kernel" "$mkext" \
    "$work/primary/guest-gpu" >"$work/shutdown.log" 2>&1 &&
    python3 optics/check-boot.py --native-gpu --shutdown "$work/shutdown.log"
PT_XNU_OVERLAY="$work/shutdown.sqlite" "$work/primary/ptolemy-xnu139" \
    --check-desktop "$disk" "$kernel" "$mkext"
```

The second check ends at the desktop and leaves a dirty guest filesystem.
Use a fresh scratch copy for each game test. PT_XNU_CHECK_HALO=1 with
--check-desktop sends Finder's Applications shortcut, selects Halo by
name and opens it. It samples the guest process list for the same PID.
Process survival alone establishes neither correct rendering nor FPS.
The product build excludes these scripted inputs.

### Native 145 and 146 results

The [shutdown trace](../../../VM-Tests/evidence/native145/gpu24.txt)
shows a STANDBY IMMEDIATE request on both the system and diagnostic SATA
ports. The virtual devices finish their writes before command completion,
so neither requires an additional flush or spin-down. All 8,055 commands
completed and Snow Leopard issued the S5 request. The [next boot](../../../VM-Tests/evidence/native145/reopen24.log)
reached the desktop with 3,187 successful commands on the system disk.

The [import check](../../../VM-Tests/evidence/native145/import-check.txt)
compared the separate base byte for byte, then compared all 1,227,568
output pages against the source mapping. The game process reached the
same [32-bit x87 instruction](../../../VM-Tests/evidence/native145/game25.log)
whether opened from Finder or Terminal. Native 146 handles FST and FSTP
to binary32, including single rounding from extended precision. The
[system tests](../../../VM-Tests/evidence/native145/storage26.log)
exercise the original addressing mode, failed-store retry, ties, signed
zero, subnormals, overflow and directed rounding.

The shared renderer had a second local variable named in_vram. It held
an offset on success and had no defined value for a guest RAM texture.
The new lookup uses the same Boolean for cache lookup, byte swapping and
insertion. With a texture at VRAM address zero, the [old test](../../../VM-Tests/evidence/native145/old-PT_TEST_ZERO.log)
recorded eight uploads and no reuse. The [corrected test](../../../VM-Tests/evidence/native145/PT_TEST_ZERO.log)
recorded three uploads and five reuses with matching pixel values.
The [guest RAM variant](../../../VM-Tests/evidence/native145/PT_TEST_GART.log)
reused the texture five times by content. These are deterministic
device checks, independent of game frame rate.

### Native 147

The [updated Metal run](../../../VM-Tests/evidence/native145/gpu27.txt)
completed all six graphics milestones, 9,568 draws, 903 blits and S5
shutdown with no failed commands or VRAM watch warnings. The
[packaged 1080p viewer](../../../VM-Tests/evidence/native145/product147.txt)
verified guest pixels in the AppKit view. These are separate runs.

The [second game startup stop](../../../VM-Tests/evidence/native145/game28.log)
was ROUNDSS on a 32-bit code segment. The CPU now implements ROUNDSS,
ROUNDSD, ROUNDPS and ROUNDPD with immediate and MXCSR rounding controls.
The [regression suite](../../../VM-Tests/evidence/native145/storage29.log)
covers the exact ROUNDSS encoding, upper-lane preservation, precision
suppression, signaling NaNs and an eight-byte operand at the end of a
mapped page. Unmasked exceptions outside the supported path stop execution.

The [Finder launch trace](../../../VM-Tests/evidence/native145/game29.log)
shows one refused opcode 34 draw before the Halo process appeared.
The shader decoder reported an unsupported US instruction or code range.
This is a separate desktop workload failure and the run cannot be counted
as complete graphics coverage. The process stayed alive in the observation
window. The [actual capture](../../../VM-Tests/evidence/native145/halo29.png)
shows the sound initialization dialog asking for 44 kHz, 16-bit output.
The native board has no guest audio output yet. No gameplay or timedemo
was observed. Do not derive game FPS from the host draw count.

### Native 148 audio

The fourth OHCI port exposes a playback-only USB Audio Class 1 speaker
with 44,100 Hz stereo signed 16-bit samples. The guest submits up to
45 frames per millisecond. The native viewer feeds Ptolemy's existing
PCM queue and CoreAudio output. The automated checks drain the queue
without playing sound. No microphone or USB passthrough is involved.

Run the device test from experimental/intel and the following diagnostic
with a fresh primary build and a new test overlay.

```sh
sh test-native-audio.sh
PT_XNU_OVERLAY="$work/audio.sqlite" "$work/primary/ptolemy-xnu139" \
    --check-audio "$disk" "$kernel" "$mkext" "$work/primary/guest-audio" \
    >"$work/audio.log" 2>&1
```

The [controller test](../../../VM-Tests/evidence/native148/controller.txt)
covers USB enumeration, discontiguous page buffers, a 16-bit frame
rollover, stereo sample values, invalid DMA, packet sizing and stream stop.
The [guest test](../../../VM-Tests/evidence/native148/audio31.log) requires
afplay to finish Glass.aiff successfully and deliver nonzero PCM during
the probe. The host callback was separately tested with silence. These
tests do not measure real-time smoothness during gameplay.

The [packaged viewer](../../../VM-Tests/evidence/native148/product148.txt)
reached the 1080p desktop with the speaker configured. The
[game settings capture](../../../VM-Tests/evidence/native148/halo30.png)
shows Halo past its previous audio error. The settings dialog alone
does not start an audio stream. For a disposable copy of this installation
only, PT_XNU_CHECK_HALO=1 PT_XNU_TIMEDEMO=1 with PT_XNU_PANEL=1600x900
checks the control colors before selecting Run Time Demo and clicking OK.
The bounded observation ends without collecting a timedemo score.

## Native 149–151

The R500 decoder retains the full multiply-add for the Finder fade shader.
The regression checks the half-intensity BGRA result (0x80091a2b) through
the guest command ring. [Metal tests](../../../VM-Tests/evidence/native148/metal150.txt)
also exercise a transition from each supported panel to an 800×600 image
with a stride of 832 pixels, then back. The AppKit viewer keeps the window
size and maps tablet coordinates to the visible image after a mode change.
The capture is packed BGRA, so row padding stays in guest VRAM.

The Native 150 [GPU check](../../../VM-Tests/evidence/native148/gpu38.txt)
reached Quartz Extreme, accelerated CGL, red OpenGL and cyan Core Image
readbacks, then powered down via S5. It recorded 8,583 draws, 900 blits,
zero refusals and zero faults. The [audio check](../../../VM-Tests/evidence/native148/audio39.log)
recorded 27,780 nonzero frames out of 37,529.

From this directory, verify the logs from the separate diagnostic boots.
The last command requires the corresponding raw capture from the installed
Halo fixture described above. Set PT_XNU_CAPTURE to a fresh path before
that run. Each run must use its own disposable PT_XNU_OVERLAY copy.

```sh
python3 optics/check-boot.py --native-gpu --shutdown "$gpu_log"
python3 optics/check-boot.py --native-audio "$audio_log"
python3 optics/check-boot.py --native-halo "$capture" "$game_log"
```

The launch check requires the settings sequence, nonzero audio, the
fullscreen registers, a nonblank packed image and successful Metal work.
Inspect the image separately for texture and rendering errors. The check
cannot identify a gameplay scene or establish a frame rate.

During an earlier [bounded launch](../../../VM-Tests/evidence/native148/game34.log)
the GPU command thread was idle for 753 of 760 seconds. In a section
without competing test VMs, [USB packet samples](../../../VM-Tests/evidence/native148/pacing.txt)
advanced by 2,147 one-millisecond packets in 80.86 seconds of wall time.
This is about 2.7% of real time during that section. Audio smoothness
remains an issue even with a valid PCM stream.

Native 151 compares four cached page-table entries independently on the
4 KiB path, retaining checks on every entry. The [lookup test](../../../VM-Tests/evidence/native148/lookup.txt)
alternated binaries over 40 million warm reads and writes per pass. Median
time for four pages changed from 2.82 to 2.58 ns per lookup, and for 32
pages from 2.81 to 2.58 ns. These are isolated lookup costs.
The [CPU tests](../../../VM-Tests/evidence/native148/regression151.txt)
include an individual write-permission change at each level.

The [Native 150 launch log](../../../VM-Tests/evidence/native148/game37.log)
and [raw BGRA](../../../VM-Tests/evidence/native148/halo37.bgra) passed the
launch check. The [opening scene](../../../VM-Tests/evidence/native148/halo37.png)
shows the textured ring, planet and star field. The session recorded
45,399 draws with zero refusals and faults and 44,130 nonzero audio
frames. It took 487 seconds from boot to this capture while other checks
ran. The renderer streaming counter includes desktop work and must not be
reported as a Halo benchmark.

## Native 152 dispatch and guest memory

During a serialized translator call, a read-only loop can re-enter its
own compiled block or return to the previous block on the same code page.
Each iteration observes the instruction budget, watched PCs and partial
retirement on taken branches. Event delivery and the precise interpreter
end the lifetime of all reused pointers.

Two guest data pages can reuse previously checked read translations within
that interval. A page crossing still retries on the precise CPU path. A
store clears the read translations and remembered blocks, so even an
aliased write to the next instruction forces a fresh byte comparison.
For a 4 KiB code mapping the translator retains the fetch translation only
if the write missed all four pages holding its translation entries. String
operations and code page changes require fresh checks.

Run on Apple Silicon from experimental/intel with these commands.

```sh
sh test-xnu.sh
sh test-xnu.sh --bench
sh test-xnu.sh --compare-root "$disk"
```

The [differential run](../../../VM-Tests/evidence/native152/checks.txt)
and [sanitizer run](../../../VM-Tests/evidence/native152/sanitized.txt)
passed 39,929 cases. The second uses AddressSanitizer and UBSan with the
function-type check disabled for ARM64 entries emitted at runtime.

[Loop timings](../../../VM-Tests/evidence/native152/loops.txt) are medians
of six runs per build in alternating order, in host nanoseconds per
iteration. Each run times ten million iterations per case after warmup.
Compare within a row because the instruction sequences differ.

| Loop | Native 151 | Native 152 |
| --- | ---: | ---: |
| Register move and branch | 3.10 | 1.72 |
| Two blocks | 6.99 | 4.12 |
| Three loads on one page | 10.15 | 3.72 |
| Loads on alternating pages | 7.77 | 2.78 |
| Store and branch | 10.75 | 10.26 |

The read-only root checks on [151](../../../VM-Tests/evidence/native152/rootbase.txt)
and [152](../../../VM-Tests/evidence/native152/rootsafe.txt) matched after
4,273,069,512 guest instructions, including RAM checksum 388c421171a6ff70,
1,368 faults and 463 interrupts. Elapsed times of 13.64 and 13.63 seconds
are effectively tied. The [packaged 152 viewer](../../../VM-Tests/evidence/native152/product152.txt)
also passed the 1920×1080 desktop check. No gameplay rate follows from
the loop timings or the desktop check.

The [reference interpreter](../../../VM-Tests/evidence/native152/rootref.txt)
also matched the root trace after excluding CPU identity and translator
statistics. The [GPU run](../../../VM-Tests/evidence/native152/gpu41.txt)
completed all six milestones and S5 shutdown. The
[Halo run](../../../VM-Tests/evidence/native152/game42.log) produced a
[textured 800×600 opening scene](../../../VM-Tests/evidence/native152/halo42.png)
with 44,111 nonzero audio frames, 46,215 draws and no refusals or faults.
Boot to capture took 462 seconds. Guest instruction counts and concurrent
host workloads differed from the earlier run, so these timings cannot
isolate a gameplay improvement.

## Native 153 interpreter fallback

The translator handles memory CMPXCHG and XADD with and without LOCK
on the single serialized guest CPU. An existing writable translation
is required even if CMPXCHG would fail the comparison. Split operands,
cold mappings and permission failures retry through the precise CPU.
This relies on CPU and DMA serialization and would need synchronization
before adding concurrent CPUs. The other changes cover PUSHF, nonzero
32/64-bit immediate memory shifts and rotates, NEG, memory NOT and
32/64-bit signed and unsigned implicit accumulator multiplies.

The [Native 152 profile](../../../VM-Tests/evidence/native153/before.log)
and [Native 153 profile](../../../VM-Tests/evidence/native153/after.log)
used the firmware display, PT_XNU_PROFILE=1 and the same read-only
Snow Leopard disk. Both reached Finder at instruction 23,756,537,857.

| Measurement | Native 152 | Native 153 |
| --- | ---: | ---: |
| ARM64 coverage | 98.90% | 99.15% |
| Interpreter steps | 262,220,278 | 202,898,304 |
| CMPXCHG (0F B1) decode fallbacks | 24,790,516 | 0 |
| PUSHF decode fallbacks | 15,352,898 | 0 |
| C1 decode fallbacks | 20,692,543 | 14,280,977 |
| F7 decode fallbacks | 15,888,008 | 6,075,792 |
| Elapsed seconds | 120.36 | 114.20 |

Each elapsed time is one observation. Decode counts exclude other retries,
including 1,146,319 CMPXCHG exits on 153. See the [before](../../../VM-Tests/evidence/native153/before.csv)
and [after](../../../VM-Tests/evidence/native153/after.csv) breakdowns.
The [root comparison](../../../VM-Tests/evidence/native153/compare.txt)
matched the reference interpreter at 4,273,069,512 steps and the
[signed viewer](../../../VM-Tests/evidence/native153/product153.txt)
passed the 1080p AppKit check.

To rank fallback costs by execution mode, run the following on a single
complete profile log. The ranker verifies the whole log before filtering.

```sh
python3 jit/profile-map.py --mode u32 "$log"
python3 jit/profile-map.py --mode k64 "$log"
```

The u32 filter includes every 32-bit user process, including system utilities.

The [GPU diagnostic](../../../VM-Tests/evidence/native153/gpu43.txt)
completed all six milestones and S5 shutdown with 9,101 draws, no refusals
and no faults. The [Halo launch](../../../VM-Tests/evidence/native153/game44.log)
reached the [opening scene](../../../VM-Tests/evidence/native153/halo44.png)
in 436.24 seconds with 53,499 draws, no refusals or faults and 44,118
nonzero audio frames. The earlier 152 run used a different instruction
count and host workload. Neither run measured a completed timedemo.

The [32-bit launch profile](../../../VM-Tests/evidence/native153/halo32.csv)
contains 828,527,161 precise steps versus 244,508 on the [firmware
desktop](../../../VM-Tests/evidence/native153/desktop32.csv). The largest
decode counts were 100,892,629 for the 0F AE group and 128,074,931 for
the two MOVSS encodings combined. Separate the 0F AE suboperations before
attributing those counts to any particular instruction. The two runs
differ in display hardware and elapsed guest time.

## Native 154 scalar moves and guest time

MOVSS and MOVSD copy the low 4 or 8 bytes directly. A register copy
preserves the destination's upper lanes and a memory load clears them.
The translator uses the exact operand width on memory accesses and keeps
the CPU, MXCSR and page-boundary guards. Arithmetic still follows the
precise floating-point path.

RDTSC uses the virtual clock at each block entry plus the number of
preceding instructions on the fallthrough path. This handles a loop
re-entering the same compiled code without reading the host counter.
Immediate SHRD and SHLD use ARM64 EXTR and the existing guest flag logic.

LFENCE, MFENCE and SFENCE require no extra ordering operation under the
current serialized CPU and DMA model. Revisit this assumption before
allowing concurrent access. Only the exact three register encodings use
that path. Memory forms of 0F AE still execute on the precise CPU.
PT_XNU_PROFILE=1 adds retirement counters for each fence type and reports
the memory forms separately by ModRM field. Fence totals span all modes.

- [Differential tests](../../../VM-Tests/evidence/native154/checks.txt),
  [profiling build](../../../VM-Tests/evidence/native154/profile-tests.txt)
  and [sanitizers](../../../VM-Tests/evidence/native154/sanitized.txt)
  passed 43,160 cases.
- [Root comparison](../../../VM-Tests/evidence/native154/compare.txt)
  matched the reference interpreter, including the RAM checksum.
- [Packaged viewer](../../../VM-Tests/evidence/native154/product154.txt)
  reached 1920×1080. The separate [GPU test](../../../VM-Tests/evidence/native154/gpu45.txt)
  passed Quartz Extreme, CGL, OpenGL and Core Image, then powered off via S5.
- The [firmware profile](../../../VM-Tests/evidence/native154/desktop.log)
  reached the same Finder checkpoint as Native 153, with 193,608,632
  precise steps versus 202,898,304. Elapsed time was 133.49 seconds
  versus 114.20 seconds with different concurrent workloads.

The command `sh test-xnu.sh --bench` now includes two synthetic 32-bit
loops with precise fallback enabled. The scalar loop copies an unmodified
NaN payload through memory and XMM registers. The timer loop reads a
fenced guest timestamp and shifts its halves. Each times 250,000 iterations
after warmup. Neither benchmark represents a game frame.

[Idle results](../../../VM-Tests/evidence/native154/idle.txt) are medians
of ten alternating runs per build, in ns per iteration with the VMs stopped.

| Sequence | Native 153 | Native 154 |
| --- | ---: | ---: |
| Scalar 32 | 182.49 | 12.57 |
| Timer 32 | 203.80 | 2.60 |
| Store | 9.32 | 9.80 |
| Two blocks | 3.99 | 4.07 |

The store and two-block regressions remain worth watching. The
[Halo profile](../../../VM-Tests/evidence/native154/game46.log) reached
the [opening scene](../../../VM-Tests/evidence/native154/halo46.png) at
393.98 seconds with 47,917 draws and no refusals or faults. Native 153
took 436.24 seconds with a different instruction count and host workload.
Across all modes the translator handled 162,945,441 LFENCE instructions,
189,259 MFENCE and 8,441 SFENCE. The [32-bit user profile](../../../VM-Tests/evidence/native154/halo32.csv)
recorded 482,195,506 precise steps versus 828,527,161 previously.
ADC and SBB decode fallbacks are now prominent. This test ends before
a timedemo score and does not measure real-time audio quality.

## Native 155 carry chains and scalar SSE

The ARM64 translator reads the guest carry flag before ADC and SBB,
inverting it for ARM subtraction. The original operands remain available
for overflow, auxiliary carry, and the carry-in wraparound case. The flag
liveness pass preserves results consumed by the next carry instruction.

ADDSS, SUBSS, MULSS, DIVSS and their scalar double variants now emit
ARM64 floating-point operations for masked round-to-nearest arithmetic
with gradual underflow and default host FPCR. The emitter saves and
restores FPSR, accumulates guest exceptions in MXCSR, and writes only
the destination's low lane. NaN results exit before committing. The
interpreter still handles other rounding modes, DAZ, FTZ, unmasked
exceptions and page splits. This path does not fuse multiply and add.

The [normal](../../../VM-Tests/evidence/native155/checks.txt),
[profiling](../../../VM-Tests/evidence/native155/profile-tests.txt) and
[sanitized](../../../VM-Tests/evidence/native155/sanitized.txt) tests
passed 54,572 differential cases. These include a late NaN exit after
a flag producer, independent host and guest sticky exceptions, split
loads, 32-bit compatibility mode and carry chains.

The [154 baseline](../../../VM-Tests/evidence/native155/before.log)
and [155 candidate](../../../VM-Tests/evidence/native155/after.log)
each reached Finder after 23,756,537,857 instructions on the firmware
display. Interpreter steps fell from 186,956,226 to 171,242,998.
Elapsed times were effectively tied at 110.39 and 110.36 seconds.

The command `sh test-xnu.sh --bench` includes two 32-bit loops.
The carry loop uses ADD, ADC, SBB and a jump. The floating-point loop
uses MULSS and ADDSS followed by a jump. Each measures 250,000 iterations
after warmup, including precise retries.

[Idle measurements](../../../VM-Tests/evidence/native155/idle.txt)
are medians of ten runs per build in alternating order with all test VMs
stopped. Carry went from 103.74 to 6.04 ns per loop. Scalar arithmetic
went from 156.15 to 33.51 ns. Scalar copies, timer reads, stores and
two-block loops took 5.7%, 3.7%, 3.2% and 1.7% longer respectively.

The [packaged viewer](../../../VM-Tests/evidence/native155/product155.txt)
passed 1080p. The [root boot](../../../VM-Tests/evidence/native155/compare.txt)
matched the precise CPU's RAM checksum. The [GPU probe](../../../VM-Tests/evidence/native155/gpu47.txt)
passed all six milestones and S5 shutdown. The
[Halo run](../../../VM-Tests/evidence/native155/game48.log) reached the
[opening scene](../../../VM-Tests/evidence/native155/halo48.png) at
350.76 seconds, with 54,341 draws and zero faults or refusals. This was a
bounded launch with concurrent checks. Native 154 took 393.98 seconds
with a different instruction count and host workload.

The [32-bit profile](../../../VM-Tests/evidence/native155/halo32.csv)
recorded 188,135,272 precise steps across all user processes versus
482,195,506 on 154. Opcode 8B and FF exits together account for
100,244,950 steps. These are retries of translated instructions. More
instrumentation is needed to distinguish mapping misses, page crossings
and other exit reasons.

## Native 156 data translation collisions

The profiling build now breaks down precise block exits by cause. Use
`python3 jit/profile-map.py --mode u32 --retries LOG` to rank them. The
ranker checks the breakdown against each opcode and mode before filtering.
The default report remains compatible with older logs.

A native data access that finds another virtual page in its slot under
the same root can now resolve RAM again without modifying guest memory.
This requires all accessed bits and, for a store, an already dirty leaf.
Failed probes preserve the displaced entry. Fetch, string guards, split
operands and changes to a matching cached path retain their previous
handling. Both 4 KiB and 2 MiB walks have tests for the no-update rule.

The [baseline](../../../VM-Tests/evidence/native156/game50.log) and
[revised run](../../../VM-Tests/evidence/native156/game52.log) used
disposable overlays. Across all 32-bit user processes, 8B and FF index
collisions requiring a precise step fell from 100,603,230 to 726. Total
precise steps in that mode fell from 188,652,296 to 80,163,969. The largest
remaining [decode gap](../../../VM-Tests/evidence/native156/halo52.csv)
was 0F 2E at 10,256,795 steps. Overall ARM64 coverage rose from 98.43%
to 98.88%. The [opening frame](../../../VM-Tests/evidence/native156/halo52.png)
was textured at 800×600 with nonzero guest audio and 54,552 draws, zero
refusals and zero faults. Launch times were 356.52 and 360.94 seconds
under overlapping host workloads with different guest step counts.
These captures do not establish a gameplay frame rate.

The [guest GPU check](../../../VM-Tests/evidence/native156/gpu51.txt)
confirmed Quartz Extreme, accelerated CGL, OpenGL and Core Image readbacks,
then guest shutdown. The [packaged app](../../../VM-Tests/evidence/native156/product156.txt)
displayed guest pixels in AppKit. The root boot matched the interpreter
RAM checksum. ARM64 differential and guard checks passed 55,269 cases.

Sequential profiled Finder checks took
[110.11 s on 155](../../../VM-Tests/evidence/native156/idle-base.log) and
[111.52 s on 156](../../../VM-Tests/evidence/native156/idle-candidate.log)
at the same 23,756,537,857 guest steps. The [interleaved benchmark](../../../VM-Tests/evidence/native156/idle.txt)
used the same MMU and varied the translation cache code, ten samples each.
Median conflict32 dropped from 139.47 to 23.65 ns per iteration, while
loads, alternate, store and scalar32 took 4.5–7.8% longer. A separate
[outlined refill experiment](../../../VM-Tests/evidence/native156/split.txt)
improved loads and scalar32 but regressed conflict32 and timer32 and did
not recover stores. It was left out of the app.

## Native 157 and 158 scalar comparisons and absolute moves

157 emits ARM64 FCMP for ordered COMISS, UCOMISS, COMISD and UCOMISD.
It restores host FPSR and retries unordered comparisons before changing
guest flags. Existing scalar math guards apply. 158 also handles MOV
A0–A3 with independent offset and operand sizes, including GS addressing.
The [interleaved microbenchmarks](../../../VM-Tests/evidence/native158/idle.txt)
compare 156 and 158 with ten samples per build. Median compare32 fell
from 55.75 to 6.09 ns per loop and absolute32 from 58.13 to 1.89 ns.
Timer32 regressed from 2.70 to 2.83 ns.

Across 32-bit user processes in the bounded Halo launch, precise steps
fell from 80,163,969 on 156 to [65,467,002 on 157](../../../VM-Tests/evidence/native157/halo54.csv)
and [59,808,903 on 158](../../../VM-Tests/evidence/native158/halo56.csv).
On 158 UCOMISS and A1 had 28 and 1,230 decode misses respectively.
F7 leads the remaining decode counts and needs a ModRM breakdown.
[Halo](../../../VM-Tests/evidence/native158/game56.log) reached the
[opening scene](../../../VM-Tests/evidence/native158/halo56.png) with
audio and 55,075 draws without GPU faults or refusals. Launch times
were 360.94, 374.25 and 358.71 seconds under varying host loads and
guest work. No gameplay speedup established.

The signed 158 build passed its AppKit desktop check. The
[guest graphics probe](../../../VM-Tests/evidence/native158/gpu55.txt)
passed Quartz Extreme, accelerated CGL, OpenGL and Core Image readbacks
and guest shutdown. The root RAM checksum matched the interpreter.
56,333 differential and guard cases passed under sanitizers.

## Native 159 division, scans and integer conversion

ARM64 now handles 32-bit DIV and IDIV using the full EDX:EAX dividend,
with precise retries on zero divisors and quotient overflow before either
register changes. BSF and BSR preserve the destination on zero. CVTSI2SS
and CVTSI2SD use SCVTF under the existing scalar math guards, preserving
the upper lanes and host FPSR and recording guest inexact status.

The [profiled 158 baseline](../../../VM-Tests/evidence/native159/game58.log)
and [159 run](../../../VM-Tests/evidence/native159/game60.log) used
separate copies of the same save. Overall ARM64 coverage rose from 98.96%
to 99.08%. Across 32-bit user processes, precise steps fell from 58,407,849
to 39,266,571. F7 /6 and /7 at 32-bit operand width fell from 7,826,841
and 301,777 precise steps to 860 and 380. The [remaining profile](../../../VM-Tests/evidence/native159/halo60.csv)
is headed by C1 and PMOVMSKB. Median [isolated loop times](../../../VM-Tests/evidence/native159/idle.txt)
across ten interleaved samples fell from 61.81 to 2.62 ns for div32,
59.72 to 2.68 ns for idiv32, 105.73 to 1.52 ns for scan32 and 80.51
to 17.09 ns for convert32.

The [opening scene](../../../VM-Tests/evidence/native159/halo60.png)
had guest audio and 53,883 draws with no faults or refusals. Elapsed times
were 353.29 and 342.06 seconds under varying concurrent workloads. These
are single launch observations without a completed gameplay timedemo.
The signed app passed the AppKit desktop check. The [guest GPU probe](../../../VM-Tests/evidence/native159/gpu59.txt)
passed Quartz Extreme, accelerated CGL, OpenGL and Core Image readbacks
and guest shutdown. The root checksum matched the interpreter and 58,776
differential and guard cases passed with sanitizers.

## Native 160 through 162 ARM64 coverage

The percentage measures guest steps retired through the ARM64 block
translator across the whole run, including boot and background processes.
The precise path is Ptolemy's own interpreter. The counts include events
such as interrupt delivery, so covering every decoded opcode alone cannot
bring this number to 100%. A block can also call a typed host helper for
an operation such as an x87 conversion. All these runs use the independent
Snow Leopard CPU and Optics board.

* 160 compiles on first use, delays recompilation for changed bytes and
  validates both fetch pages for a straddling instruction. It adds packed
  arithmetic, byte registers, string comparisons, guarded device MOVs,
  x87 stack operations, descriptor stores and SYSCALL/SYSRETQ. The first
  extension and spawn checkpoints now stop at the first retired instruction.
* 161 adds SIMD conversions, sign masks and scalar min/max with signed
  zero ties. Control writes end the slice before reusing a page mapping
  or an earlier check of floating-point permissions.
* 162 compiles the first instruction separately if a longer block would
  run past the next event. This retains flags that a later instruction
  in the fused block could overwrite. It also adds variable vector shifts,
  PALIGNR, SSE4.1 rounding, CLTS and x87 integer stores.

### Reproduce and check exact counts

Run from experimental/intel. The optional root comparison uses the existing
private SMC configuration and a stopped standalone test disk. Redirect
stdout to keep the profile for analysis.

```sh
sh test-xnu.sh --bench --require-full
sh test-xnu.sh --profile > kernel.log
sh test-xnu.sh --profile --compare-root "$disk" > root.log
python3 -B jit/profile-map.py --summary root.log
python3 -B jit/profile-map.py --require-full root.log
```

The last command returns 1 while any precise steps remain. The printed
percentage truncates to two decimal places. The check uses integer counts
and validates the per-opcode breakdown before filtering. The 19 [warm
loops](../../../VM-Tests/evidence/native162/bench.txt) retired all 161,250,000
measured steps in translated blocks. This excludes warmup and reference
setup. The [root comparison](../../../VM-Tests/evidence/native162/verified-root.txt)
matched at step 4,273,069,512 with RAM checksum 388c421171a6ff70, 1,368
faults and 463 interrupts. Its 31,194 precise steps included 16,008 block
exits, 7,732 decode misses, 5,363 string retries and 2,091 other steps.
The short-block change eliminated all 20,028 budget misses in the
[previous comparison](../../../VM-Tests/evidence/native161/profile-root.log).

The translated run took 16.88 seconds to the root checkpoint and the
reference interpreter took 137.92 seconds. This is a single comparison
with other checks running. The [signed app](../../../VM-Tests/evidence/native162/product162.txt)
displayed the guest desktop. The [Metal check](../../../VM-Tests/evidence/native162/gpu77.txt)
passed Quartz Extreme, accelerated CGL, a red OpenGL pixel readback, a
cyan Core Image pixel readback and S5 shutdown with 9,555 draws, zero
refusals and zero GPU faults. [CPU validation](../../../VM-Tests/evidence/native162/sanitized.txt)
covered 70,506 differential and guard cases under sanitizers. The
[Python suite](../../../VM-Tests/evidence/native162/python-unsandboxed.txt)
passed 126 tests, including local socket tests.

### Halo launch workload

The [run history](../../../VM-Tests/evidence/native162/coverage.csv) includes
intermediate experiments under 160. Runs 64 and 66 used the same translator
with first-use and delayed compilation respectively. First-use compilation
cut cold retries from 34,703,628 to 41,884. Runs used disposable copies of
the same save and a 1600×900 panel. The check stops after reaching the
800×600 fullscreen opening scene. Total elapsed time includes boot, and
concurrent verification work varied across runs. No gameplay FPS or
sustained speedup can be inferred from these samples.

Native 162 [reached the opening scene](../../../VM-Tests/evidence/native162/halo78.png)
with nonzero guest audio, 46,545 draws and zero GPU faults or refusals.
The [profile](../../../VM-Tests/evidence/native162/halo-coverage.txt)
counts 50,596,484,038 translated steps out of 50,606,374,912 (99.9804553%).
Precise steps fell from 466,304,293 in 159 to 9,890,874 in 162, including
2,267,738 across 32-bit user processes. The [full ranking](../../../VM-Tests/evidence/native162/all78.csv)
starts with segment loads, the 0F AE group and interrupt returns.
The [32-bit user ranking](../../../VM-Tests/evidence/native162/halo78.csv)
starts with opcode 99, SYSENTER and variable-count SHRD. The strict
full-coverage check still fails on both the root and Halo workloads.

## Native 163 through 165 Snow Leopard CPU transitions and SIMD

The ARM64 translator now handles the segment loads, processor state and
interrupt returns exercised by the Snow Leopard boot and Halo profiles.
The decoder emits calls to typed helpers for operations that need the MMU,
descriptor tables or a full architectural state transition. These helpers
share rules with the reference CPU without calling its instruction decoder.
They count as translated steps. This is single-CPU emulation.

* Segment moves cover register and memory sources, descriptor checks,
  GS bases from the GDT and LDT, and the MOV SS interrupt shadow.
  Protected-mode startup uses a restricted single-instruction path.
* State operations include control and model-specific registers, descriptor
  table loads, CPUID, CLTS, WBINVD, MONITOR/MWAIT, MXCSR, FXSAVE/FXRSTOR
  and CLFLUSH. The save area uses logical x87 register order relative to TOP.
* IRETQ stages changes until all five stack slots and return descriptors
  pass validation. Tests cover kernel, 64-bit user and compatibility-mode
  targets, missing pages and invalid return stacks. SYSENTER and SYSEXIT
  include a pending interrupt behind the STI shadow.
* NEON handles CMPPS/CMPPD, CVTDQ2PD, CVTPD2DQ, CVTTPD2DQ, CVTDQ2PS,
  PSHUFHW/PSHUFLW, MOVDDUP and HADDPS/HADDPD. Tests include all 256
  shuffle controls and an eight-byte operand ending at a page boundary.

The final [differential suite](../../../VM-Tests/evidence/native165/sanitized.txt)
ran 74,852 cases and dispatch checks with address and undefined behavior
sanitizers. The [warm loops](../../../VM-Tests/evidence/native165/bench.txt)
retired all 161,250,000 steps through the translator. The [root comparison](../../../VM-Tests/evidence/native165/verified-root.txt)
matched the reference at 4,273,069,512 steps with RAM checksum
`388c421171a6ff70` and 28,823 precise steps in the translated run.

To reproduce the focused check from this directory with a complete
PT_XNU_PROFILE log, run the following in a POSIX shell.

```sh
out=../../../VM-Tests/evidence/native165
set --
for op in $(cat "$out/opcodes.txt"); do
    set -- "$@" --reject-decode "$op"
done
python3 -B jit/profile-map.py "$out/game84.log" "$@" > /dev/null
```

This checks for missing decodes observed in the log. An absent opcode
does not prove that the workload exercised it. The separate
`--require-full` check still rejects any precise step, including guarded
retries and fault handling.

The [opcode comparison](../../../VM-Tests/evidence/native165/targets.csv)
shows 4,809,461 decode misses in Native 162 and zero in 165 for the
selected families during Halo launch. These families still accounted for
44,258 precise steps in 165, mostly SIMD guards. The [whole run](../../../VM-Tests/evidence/native165/coverage.csv)
retired 50,570,127,553 of 50,574,917,632 steps through ARM64 (99.9905287%).
The remaining 4,790,079 include x87 decode misses, SIMD guards and memory
exits. This compares different runs of the same launch, not identical traces.

The signed app reached Finder. The [graphics test](../../../VM-Tests/evidence/native165/gpu83.txt)
verified Quartz Extreme, OpenGL and Core Image readbacks with 9,380 draws.
The [Halo opening scene](../../../VM-Tests/evidence/native165/halo84.png)
ran at 800×600 with nonzero audio samples and 51,223 draws. Both tests
reported zero GPU faults and refusals. The launch test measures neither
sustained gameplay FPS nor audio fidelity.

## Native 166 through 172 guarded ARM64 execution

The dispatcher first tries the existing multi-instruction block. If that
retires no steps, it can compile the instruction at RIP in isolation.
The second entry has a separate code cache, validates its bytes and guest
mode, and returns to dispatch after one instruction. A failed second entry
still goes to the reference interpreter and counts against full coverage.

* **x87** — arithmetic, conditional operations, stack transfers, control
  word, constants, FWAIT, rounding and transcendental operations use decoded
  operands and shared CPU helpers. Guest registers retain their 80-bit
  representation. The existing transcendental routines use host doubles.
* **SIMD** — a guarded block can retire its leading instruction independently.
  Conversion, arithmetic and comparison helpers use the guest MXCSR.
  The fast path retains its host FPCR and guest exception checks.
  NEON handles packed byte min/max, averages, signed compares and PMULUDQ.
* **Memory** — a single-instruction retry can update accessed and dirty bits
  and discard the mappings immediately. Split stores validate both pages
  and stage the bytes until retirement. A read-modify-write checks the
  read before the write so the missing-page and protection faults occur in
  reference order. Guest video accesses go through the board callback.
* **Events** — the dispatcher polls the same timer and IRQ rules as the
  reference CPU and can enter guest exception handlers directly. The
  profile prints recovery, hardware interrupt and exception counts separately.
  These are subsets of the dispatch count. They are not extra guest steps.

Here, full coverage means zero calls to the instruction interpreter during
the measured workload. It includes native C helpers and event delivery.
It does not measure opcode-set completeness or the percentage of execution
time spent in generated machine code. The interpreter remains available for
unseen instructions, unsupported CPU states and differential testing.

Run these from the Intel directory to check the kernel, a stopped boot disk
and the warm loops. The disk path must name a standalone test image.

```sh
sh test-xnu.sh --require-full
sh test-xnu.sh --require-full --compare-root "$disk"
sh test-xnu.sh --bench --require-full
```

For an existing profile, use `python3 -B jit/profile-map.py --require-full "$log"`.
A profiled run with `PT_XNU_TRACE_MISSES=1` additionally samples instruction
encodings at interpreter entries. Validate the boot, shutdown and graphics
results separately, since coverage alone does not prove correct execution.

Native 172 checks the PM1a power-off request after both translated and
interpreted execution. Previously, a translated port write could leave the
guest waiting at shutdown until the next interpreter entry. The GPU test
with `PT_XNU_CHECK_SHUTDOWN=1` exercises this path. Verify the guest's
readbacks and S5 completion together with the CPU counters.

```sh
python3 -B optics/check-boot.py --native-gpu --shutdown "$gpu_log"
python3 -B jit/profile-map.py --require-full "$gpu_log"
python3 -B optics/check-boot.py --native-halo "$halo_capture" "$halo_log"
python3 -B jit/profile-map.py --require-full "$halo_log"
```

### Native 172 measurements

| Workload | Steps | Recovery steps | Interpreter steps |
|---|---:|---:|---:|
| [Root boot](../../../VM-Tests/evidence/native172/verified-root.txt) | 4,273,069,512 | 3,872,634 | 0 |
| [Packaged desktop](../../../VM-Tests/evidence/native172/product172.txt) | 27,917,287,425 | 39,051,856 | 0 |
| [Graphics and shutdown](../../../VM-Tests/evidence/native172/gpu95.txt) | 34,546,847,525 | 57,799,539 | 0 |
| [Guest audio](../../../VM-Tests/evidence/native172/audio97.log) | 33,288,093,696 | 50,012,252 | 0 |
| [Halo fullscreen launch](../../../VM-Tests/evidence/native172/game96.log) | 50,714,378,240 | 100,427,249 | 0 |

The reference root boot matched the translated boot's RAM checksum
(`388c421171a6ff70`), ticks, page faults and interrupts. The packaged
desktop check verified pixels in AppKit. The graphics test confirmed
Quartz Extreme, accelerated CGL, OpenGL and Core Image readbacks, and S5.
The audio test checked nonzero guest PCM. The
[Halo capture](../../../VM-Tests/evidence/native172/halo96.png) covers
the 800×600 fullscreen launch with audio. It does not establish sustained
gameplay performance, texture accuracy or audio quality.

[Strict coverage report](../../../VM-Tests/evidence/native172/strict.txt)
and [Halo run history](../../../VM-Tests/evidence/native172/coverage.csv).

## Native 173 and 174 — stores and code cache rollover

A dispatch slice can reuse one validated writable RAM page. The fast
path still checks the operand extent. A new destination replaces the
cached mapping. Four-level translations are eligible only when the
destination cannot change any of the four tables describing itself.
Instruction fetches on a new page drop the mapping. Split operands,
devices and recovery instructions keep their separate checks.

The two-block loop shortcut can survive a store outside its physical
code page. Writes to fetch tables invalidate the fetch mapping, writes
to code aliases discard the shortcut, and instructions spanning two
pages always revalidate both sides. The differential tests exercise
32-bit and 64-bit loops, writes to the end of a page, self-modifying
code through an alias and a store that remaps its own destination.

A cold interpreter entry in the Native 173 Halo test exposed another
case. The arena reset could discard the very block that triggered it,
even during single-instruction recovery. Native 174 snapshots the
pending entry and its source bytes before clearing the tables. This
also handles the case where those bytes belong to a cached parent.

`sh test-xnu.sh --require-full` now includes a small-arena run. It mixes
guarded SIMD with stack operations and varies their order. Against the
[old implementation](../../../VM-Tests/evidence/native174/old-rollover.txt)
it reached the interpreter after 55 steps. The
[fixed version](../../../VM-Tests/evidence/native174/rollover-san.txt)
matched the reference for 2,560 steps across 91 resets, including 512
guarded recoveries. The small arena is compiled only for that test.

### Performance checks

Ten runs of each version, alternating which ran first, compared Native
172 with Native 174 on the same host. The [paired results](../../../VM-Tests/evidence/native174/paired.txt)
show baseline and candidate medians in ns per iteration, then the percent
change in time. Every run checked that all 161,250,000 measured steps
translated. The store loop fell from 16.148 to 8.754 ns and scalar32
from 20.778 to 13.385 ns. The register loop rose from 1.449 to 1.556 ns
and div32 from 3.069 to 3.306 ns. These loops isolate costs and do not
predict a net gameplay gain.

Four alternating pairs of fixed root boots compared the store change
alone with Native 172. Median wall time was 19.65 s before and 19.86 s
after, with other guest tests running on the same host. All eight matched
the expected checksum, ticks, page faults and interrupts. There was no
clear boot speedup.

[Strict checks](../../../VM-Tests/evidence/native174/strict.txt) found zero
interpreter entries across 151,448,202,718 steps on the root, packaged
desktop, graphics with shutdown, audio and Halo tests. The
[Halo launch history](../../../VM-Tests/evidence/native174/coverage.csv)
includes Native 173's single missed step. Use integer counts for gating.

The [Native 174 opening scene](../../../VM-Tests/evidence/native174/halo100.png)
had 54,746 draws with no refusals or GPU faults. The host streaming
sample averaged 38.7 fps with a 954 ms longest gap, compared with 41.1 fps
and 829 ms on Native 172. These are short launch samples under varying
host load. They do not demonstrate improved frame pacing or sustained
gameplay performance.

## Native 175 — multi-block loops and frame timing

Within one dispatch, a 32-slot cache can reuse blocks on the same
validated code page. The full PC and block count must match. A fresh
page fetch or a store to the code page clears the valid mask. Writes to
fetch tables still force a new translation. Cross-page instructions
always revalidate both sides. Watchpoints, event budgets and SIMD guards
still apply on hits. No pointer survives the dispatch.

The [paired warm loops](../../../VM-Tests/evidence/native175/paired.txt)
compare Native 174 with 175 in ns per iteration. Each version ran ten
times in alternating order. Each run verified 311,250,000 translated
steps. The four-block chain fell from 23.157 to 17.149 ns and the
load/store loop from 40.539 to 31.872 ns. The two-block loop rose from
7.108 to 7.239 ns. Two root boots per version, ordered 174/175/175/174,
took 18.53/17.45/17.27/18.30 seconds. All four produced the same RAM
checksum and guest counters. This small sample covers the root checkpoint,
not full desktop startup.

For the isolated Halo launch probe, build with `PT_XNU_PROFILE=1` and
set `PT_XNU_FRAME_PROFILE=1` alongside `PT_XNU_TIMEDEMO=1`. The CPU owner
samples counters every 1,048,576 steps.
The Optics stall hook reports gaps from 100 ms to under one second that
follow a frame interval below 100 ms. Consecutive stalls and gaps of a
second or more are outside this metric.

```sh
python3 -B jit/profile-map.py --frame-gaps "$halo_log"
python3 -B jit/profile-map.py --require-full "$halo_log"
```

The CSV lists the frame gap and actual sample duration in microseconds.
Endpoints are approximate. The 512-sample history can cover less than
the full interval. Counts cover the entire guest, including background
processes. Compat counts are a subset of user steps. Sectors count disk
reads and kicks count guest submissions to the graphics ring. These
counters describe concurrent work and do not assign causality.

Stage 0 precedes desktop confirmation. Stage 1 is the desktop before
the probe finds Halo. Stage 2 begins when the process appears, stage 3
follows the checkbox click and stage 4 follows OK. The stage describes
the last sample, so a gap can straddle stages.

### Native 175 launch timing

[Strict results](../../../VM-Tests/evidence/native175/strict.txt) cover the
root comparison, packaged Finder desktop, graphics and shutdown, audio
and two launches through the [Halo opening scene](../../../VM-Tests/evidence/native175/halo106.png).
All six runs recorded zero interpreter entries.

The first run (103) began sampling only after OK and recorded one of
seven stalls. Runs 106 and 107 used the same full-launch instrumentation
with separate save copies on the same host at overlapping times.
[Native 175](../../../VM-Tests/evidence/native175/gaps106.csv) recorded
43.1 fps in the 8.8 s streaming sample and a longest qualifying gap of
890 ms. The [Native 174 translator](../../../VM-Tests/evidence/native175/gaps107.csv)
recorded 45.9 fps in 8.2 s and a 661 ms gap. Neither sample measures
sustained gameplay. The result does not establish a frame pacing gain.

In both runs, six of seven qualifying gaps ended before the OK click.
The longest in each ended at stage 2. Both showed storage activity
(117 and 70 commands respectively) without a code arena reset. The
graphics command processor was mostly idle during these gaps. A useful
next measurement is elapsed host time servicing disk requests, separated
from guest kernel execution and waits.

## Native 176 — disk service time and durable saves

The frame profile now separates synchronous host disk service
(`disk_us`) from the rest of the sample. Successful writes (`write_us`)
are a subset of disk service and SQLite commits (`commit_us`) are a
subset of writes. Do not sum them. The CSV adds sectors written and
disk service as a percentage of the actual sample. Older logs leave
unavailable timing fields blank. The whole-run AHCI counters also include
commands outside the graphics streaming intervals.

A [small-write experiment](../../../VM-Tests/evidence/native176/sql.txt)
on the VM volume compared three journal modes in rotating order.
Each trial replaced 100 scattered 4 KiB pages, committing each separately
with exclusive locking and FULL synchronization. Median write time was
821 ms with DELETE, 807 ms with PERSIST and 219 ms with WAL.

The persistent backend checks the base identity under an exclusive
lock before enabling write-ahead logging. Each ATA write still commits
as one transaction with FULL synchronization before completion.
Orderly detach switches back to DELETE mode to checkpoint changes and
return to a single SQLite file. A failed checkpoint is reported as a
save error. Volatile sessions still use the RAM overlay.

**After an interrupted session**, keep the SQLite file and any adjacent
`-wal` and `-shm` files together. Reopen the original save in place and
shut it down cleanly before copying it. SQLite handles recovery.
The [storage tests](../../../VM-Tests/evidence/native176/full-check.txt)
exercise an interrupted process, clean reopen, write failure on the
second DMA fragment, exclusion of another session, wrong-base rejection,
and byte-for-byte isolation of the base.

Two overlapping launch tests used separate copies of the same stopped
save. The [baseline](../../../VM-Tests/evidence/native176/game108.log)
served 21,877 commands in 15.72 s of disk service, including 14.59 s in
commits. The [WAL run](../../../VM-Tests/evidence/native176/game109.log)
served 21,871 in 4.96 s, including 4.03 s in commits. Both completed
without command failures. Wall time was 351.27 versus 341.60 s. The
37.7 and 39.0 fps launch samples do not establish a gameplay improvement.

The longest [baseline gap](../../../VM-Tests/evidence/native176/gaps108.csv)
was 961 ms, including 786 ms of sampled commit time. The longest
[WAL gap](../../../VM-Tests/evidence/native176/gaps109.csv) was 675 ms
before Halo process detection, with just 146 microseconds of disk work.
These occurred at different stages. The WAL launch preceded the change
to restore DELETE mode at close. The final backend reopened that test
save and restored single-file mode. The packaged desktop, GPU and audio
checks used the final backend. See the [translation checks](../../../VM-Tests/evidence/native176/strict.txt).

## Native 177 — refreshing changed data mappings

A cached data translation could still match the virtual page and CR3
while a guest page table entry had changed. Earlier builds rejected
each access until another translation displaced the old entry. The
dispatcher now walks the current tables from the root with
`x86_walk_ready` and replaces the cached mapping only if all permissions
are valid, all accessed bits are set and a write already has a dirty
leaf. A failed probe leaves memory untouched. Instruction fetch checks,
device handling and split operands retain their separate paths.

Tests redirect each level in turn and revoke access on the replacement
path. A second case changes the mapping through an alias in the middle
of a block sequence and verifies both the old and new load results.
The [kernel checkpoint](../../../VM-Tests/evidence/native177/full-check.txt)
used 4,777 single-instruction recoveries versus 40,566 previously.
The fixed root boot used 22,977 versus 3,872,634. These are translated
retries, counted separately from interpreter entries.

The frame report adds elapsed compile time including publication,
emulated idle waits, CR3 writes, interrupts, page faults and data cache
mismatches. Refills count successful revalidation of changed entries.
CR3 writes are a proxy for address-space activity. An idle wait can
advance guest ticks immediately and does not imply a host sleep.
The report computes kernel steps by subtracting user steps from the
translated total. CPU compilation time and disk service time are
sampled independently. The remaining wall time also includes host
scheduling, graphics, device emulation and other costs.

[Paired loops after the VM tests](../../../VM-Tests/evidence/native177/quiet/paired.txt)
use ten runs per version, alternating order. Remapping a page before
128 guest steps fell from 2,316.5 to 168.1 ns per iteration. The timer
and carry regressions seen [under load](../../../VM-Tests/evidence/native177/paired.txt)
did not recur. Fixed root timings under load were essentially unchanged
at 19.69/20.02/19.80/19.98 s in baseline/candidate/candidate/baseline
order. The reference boot matched the translated RAM checksum.

The [baseline launch](../../../VM-Tests/evidence/native177/game112.log)
recorded 79,800,762 recoveries and 207,278,816 block exits.
[Native 177](../../../VM-Tests/evidence/native177/game113.log) recorded
3,239,446 recoveries and 60,172,334 exits. Both reached fullscreen
with audio on disposable saves. The runs overlapped and stopped at
slightly different guest step counts. Their short streaming samples
averaged 38.4 and 43.2 fps, with longest qualifying gaps of 530 and
524 ms. This does not establish a sustained gameplay speedup.

The [new frame trace](../../../VM-Tests/evidence/native177/gaps113.csv)
shows 99.7 million kernel steps during a 475 ms gap with zero idle
waits. Disk service and compilation together accounted for roughly
4 ms of that sample. A separate 336 ms gap included 193 ms of SQLite
commits. [Strict translation checks](../../../VM-Tests/evidence/native177/strict.txt)
passed for all five workloads.

## Native 178 — conflicting read pages and kernel sampling

The dispatch slice checks the second read slot on a primary miss. If
two virtual pages share the same slot index, the second page can use
the empty slot. Both slots still expire on a store or fetch refresh.
A regression case remaps the borrowed page through a page-table alias.
[Ten paired runs](../../../VM-Tests/evidence/native178/paired.txt) reduced
the median conflict32 loop from 24.995 to 3.652 ns. Scalar32 rose 3.4%
and stream rose 1.8% under load. Root times for 177/178/178/177 were
18.63/18.48/19.10/19.55 seconds with identical checksums and counters.

With the frame profile enabled, each gap also reports kernel instruction
pointers at the beginning of complete sampled intervals. To symbolize
them, use the same kernel image as the guest.

```sh
nm -arch x86_64 -n "$kernel" > symbols.txt
python3 jit/profile-map.py --kernel-gaps symbols.txt halo.log
```

The report uses the preceding text symbol. Missing private symbols can
make that attribution approximate. The samples represent guest steps.
They can alias periodic loops and cannot measure wall time per routine.
User addresses are excluded. Neither the sample cadence nor dispatch
budgets change.

The [177 baseline](../../../VM-Tests/evidence/native178/kernel116.csv)
had 40 samples in inflate_fast and 14 in adler32 out of 67 kernel
samples in a 435 ms gap. A [different gap](../../../VM-Tests/evidence/native178/gaps116.csv)
of 472 ms included 230 ms in disk commits. In the
[178 run](../../../VM-Tests/evidence/native178/kernel117.csv), 26 and
4 of 35 kernel samples in a 227 ms gap landed in the same routines.
The two short launch samples averaged 37.7 and 49.9 fps, with different
background load and gap distributions. [Five strict checks](../../../VM-Tests/evidence/native178/strict.txt)
passed.

## Native 179 — reads following stable stores

The decompressor copies bytes from earlier output, often within the
current page. After both read slots miss, the translator can now read
through the most recent stable write mapping. The existing store guard
excludes a destination that aliases any page table in its own translation
path. A new store replaces or clears the mapping. A fetch refresh
clears it too. Tests cover reading the newly written bytes and a store
that redirects its own page to different physical memory.

[Checking the write slot first](../../../VM-Tests/evidence/native178/local/paired.txt)
slowed conflict32 by 6.2%. [Seeding a read slot on every store](../../../VM-Tests/evidence/native178/seed/paired.txt)
slowed the store test by 4.1%. [Checking it last](../../../VM-Tests/evidence/native178/late/paired.txt)
cut the three-byte same-page loop from 33.641 to 24.237 ns while
keeping conflict32 within 0.2%. The local loop measures address
translation and byte copies in isolation. It excludes the rest of
the decompression algorithm.

[Ten pairs after the VM checks](../../../VM-Tests/evidence/native179/paired.txt)
gave 31.425 versus 23.157 ns per local iteration, a 26.3% reduction.
The fixed root boots in 178/179/179/178 order took 19.38/19.14/18.72/18.97
seconds. All four had the same guest counters and RAM checksum as the
reference. The [five strict checks](../../../VM-Tests/evidence/native179/strict.txt)
recorded zero interpreter steps. That count includes translated operations
using C helpers. It only describes the executed paths.

The [Halo launch](../../../VM-Tests/evidence/native179/game120.log)
reached [800×600 fullscreen](../../../VM-Tests/evidence/native179/halo120.png)
with nonzero guest audio and no refused graphics packets or ring faults.
It averaged 48.0 fps across 375 streaming frames versus 49.9 fps on 178.
The longest qualifying gap rose from 420 to 433 ms. Different load and
guest step counts limit comparison. Neither run completed the timedemo.
The [two longest stalls](../../../VM-Tests/evidence/native179/gaps120.csv)
included 262 and 200 ms in SQLite commits. In a separate 306 ms stall,
[34 of 62 kernel samples](../../../VM-Tests/evidence/native179/kernel120.csv)
were in inflate_fast and 16 in adler32. Disk durability settings were
unchanged.

## Native 180 — disk traffic and adjacent byte loads

The read-only QCOW2 backend retains its last validated cluster mapping,
including sparse clusters. Overlay lookups still precede base reads.
A saved read copies just the requested range directly from the base or
the SQLite blob. A write compares its fragment against the current
transaction before replacing a page. This includes changes from earlier
fragments of the same command. A whole-page replacement can skip copying
the previous blob into scratch space. FULL synchronization, exclusive
locking, one transaction per ATA write and the checkpoint on detach remain
in place.

The profile counts transactions that made no SQLite changes and records
the longest individual commit. A gap can include many commits. The
[storage tests](../../../VM-Tests/evidence/native180/storage-asan.txt)
use a trigger that rejects inserts to detect redundant page writes.
They cover partial updates, sparse pages, reopen and recovery, and
rollback on the second fragment. Run the storage test binary with
`--bench-overlay` in a scratch directory on the target volume to time
50,000 reads, 100 repeated writes and 100 changed writes. Each ATA
request transfers one sector through two DMA fragments.

The ARM64 emitter recognizes runs of three or more adjacent MOVZX
byte loads into 32-bit registers with optional intervening LEAs.
It checks a single RAM span only when the same 64-bit address base
remains unchanged. It executes the loads and LEAs in guest order.
Split pages and unsuccessful translations take the original sequence,
preserving fault position and prior results. Differential cases cover
a changed base, a missing second page, and runs straddling both mapped
pages. The benchmark's byteSum loop includes four loads and four LEAs.

[Ten alternating pairs after VM shutdown](../../../VM-Tests/evidence/native180/quiet/paired.txt)
reduced byteSum from 5.938 to 3.500 ns per loop. Store rose 2.2% and
round32 rose 3.6%. Each benchmark verified 477,650,000 translated steps.
The [strict runs](../../../VM-Tests/evidence/native180/strict.txt) had
zero interpreter entries across root, packaged desktop, GPU, audio and
Halo launch. Translated helpers count toward those totals. The root
checksum matched the reference and 76,298 differential and guard cases
passed with sanitizers.

| Halo launch | Disk service | Commit time | Streaming fps | Longest qualifying gap |
| --- | ---: | ---: | ---: | ---: |
| [179](../../../VM-Tests/evidence/native180/game123.log) | 5.171 s | 4.064 s | 38.3 | 413 ms |
| [Storage only](../../../VM-Tests/evidence/native180/game124.log) | 4.895 s | 4.034 s | 35.3 | 591 ms |
| [180](../../../VM-Tests/evidence/native180/game125.log) | 5.144 s | 4.185 s | 47.1 | 502 ms |

All three runs used separate copies of the stopped save. They overlapped
other tests at different stages, and measured 8–11 seconds of streaming
before stopping at the [800×600 opening](../../../VM-Tests/evidence/native180/halo125.png).
These timings cannot establish sustained gameplay performance. Only 30
of 1,524 transactions were unchanged in 180. The longest single commit
was 22.2 ms. The [502 ms gap](../../../VM-Tests/evidence/native180/gaps125.csv)
included 215 ms in commits. The 482 ms gap had no disk activity and
[samples across multiple kernel routines](../../../VM-Tests/evidence/native180/kernel125.csv).

[Twenty trials per version](../../../VM-Tests/evidence/native180/repeat.txt)
on the VM volume measured median read time of 171.75 versus 119.76 ms,
and repeated write time of 253.48 versus 0.16 ms. The changed-write
phase following those writes regressed from 230.49 to 254.38 ms. The
baseline had just committed 100 redundant updates while the candidate
skipped them. [Running the changed writes first](../../../VM-Tests/evidence/native180/first.txt)
in 16 trials per version reduced the difference to 246.99 versus
249.94 ms. Changed writes remain a bottleneck.

### Sampling guest user code during Halo startup

For a primary diagnostic built with PT_XNU_PROFILE=1, enable
PT_XNU_FRAME_PROFILE=1 alongside PT_XNU_CHECK_HALO=1 and PT_XNU_TIMEDEMO=1.
Capture both stdout and stderr. To rank intervals by the guest page where
they started, run

```sh
python3 -B jit/profile-map.py --user-gaps "$halo_log"
```

The profiler samples at existing 1,048,576-step boundaries. It records
guest addresses and counters without reading guest instructions. Each row
groups intervals by launch stage, code width, CR3 and 4 KiB virtual page.
CR3 identifies an address space within the run and can be reused. Compare
the distribution across runs without assuming the same root or load address.
Stage 4 begins when the settings dialog is accepted and includes loading.
The stop condition still covers only the opening with audio.

Only complete intervals that begin in user mode within the ending stage
contribute to this report. The 512-entry history limits coverage of long
gaps. The interval can include scheduling, kernel work, or another process.
The time column ranks samples for investigation and cannot establish
exclusive time spent on a page. The block count measures dispatcher entries
and omits chained jumps. Use --frame-gaps separately to check actual
retired user and compatibility-mode steps and total gap duration.

### Checking host audio during Halo

Use the profiled primary diagnostic and the extended demo procedure below.
Add `PT_XNU_CHECK_COREAUDIO=1` to open the default output AudioUnit and mute
the guest in this process before starting playback. This leaves system
volume alone. Ordinary headless runs drain the PCM queue without invoking
CoreAudio. They can verify guest sample production only.

For a second run from the same starting save, add `PT_XNU_ADAPT_AUDIO=1`
to test stereo overlap and crossfade in the producer. It buffers up to
768 frames (17.4 ms at 44.1 kHz). When the queue moves outside its target
range it repeats or removes a short segment using the same alignment for
both channels. USB sample counts, device interrupts and the Mac audio
callback are unchanged. Listen separately before drawing conclusions
about sound quality.

Run `python3 -B jit/profile-map.py --audio-window "$halo_log"` for each
log. The report subtracts counters at fullscreen readiness from those
at the observation end. Counts are stereo frames except for callbacks,
underrun events and host microseconds.

For scene transitions, add `PT_XNU_AV_TRACE=1` to the profiled timedemo
with CoreAudio enabled. Run `python3 -B jit/profile-map.py --av-gaps "$halo_log"`.
The probe samples at least 20 ms apart plus a final sample. Each CSV row
covers consecutive samples with the same Optics frame number for at least
100 ms. These durations are lower bounds. A tail may include fullscreen
exit. Check the complete run separately with `--audio-window`.

`input` counts USB stereo frames before adaptation. A positive count with
zero `nonzero` means the guest supplied silence. `active_throughout=0`
means at least one sample saw the USB streaming interface disabled.
`rendered` counts frames consumed from the host queue and `missing` counts
underrun frames. Disk sectors count reads. `disk_us` is cumulative service
time for commands completed in the interval, including asynchronous writes
that can overlap CPU execution. It does not measure CPU blocking time.

New traces pair each sample with `halo-work`. The CSV reports deltas in
guest steps for each processor, CPU 0 translated user and compatibility
steps, CPU 0 compile time, priming frames and USB stream starts. CPU 1
publishes its step count at slice boundaries. The counters cannot identify
which guest process ran. Older logs without these records still work.

For guest process attribution, add `PT_XNU_SCENE_PC=1` alongside
`PT_XNU_AV_TRACE=1` and run `python3 -B jit/profile-map.py --scene-pcs "$halo_log"`.
Each CPU samples at the first dispatch boundary at least 1 ms after its
previous sample. The probe uses the same XNU process offsets as the hang
tracer and records PID, privilege and code width, and guest instruction
address. PID zero can mean a kernel task or an unavailable process.
Records are buffered separately and printed after the worker joins.
The reader rejects truncated traces (150,000 samples per CPU).

Match `gap_start_us` to `start_us` in the frame-gap CSV from `--av-gaps`.
`outside` covers the remainder of the measured window. Compare shares of
samples within the same process and mode. The sampling intervals can span
interrupts, scheduling and idle waits, so counts do not measure exclusive
CPU time. For a 32-bit application, `halo=1` and `mode=u32` can include
system libraries executing in the application's address space.

To inspect a recurring user instruction, run
`python3 -B jit/profile-map.py --scene-peers HEX_PC "$halo_log"`. Replace
`HEX_PC` with a guest address from the current run. Each row pairs a
sample at that address with the nearest sample on the other CPU within
1.5 ms. The signed time difference is peer time minus sample time.
An empty peer means there was no nearby observation. The guest thread
address identifies a thread only during its lifetime. The sector count
covers all reads on the board. It is blank when the device lock was busy.
Older traces omit both fields. Coincidence does not establish which
thread produced a particular value or which process issued a disk read.

Adaptive playback starts with three blocks on cold boot. After a stream
has played without an underrun and the output queue drains during a USB
pause, the next start needs two blocks (1,536 frames, about 35 ms).
USB reconfiguration or an underrun in the preceding stream restores cold
startup behavior. The host callback schedule affects observed latency.

* `produced` and `nonzero` measure the guest USB stream.
* `rendered` counts PCM frames read by CoreAudio before muting.
* `dropped` counts failed pushes into the full host queue.
* `missing` counts the unfilled part of callbacks that ran dry.
* `priming` counts silent frames while an active stream fills or refills.
  Stopped streams do not contribute. `gap_ms` converts the sum of
  `priming` and `missing` to milliseconds at 44.1 kHz. Neither metric
  detects silence in the guest content. Older logs omit these fields.
* `expanded` and `compressed` measure intentional timing corrections.
  Include these when comparing runs. Fewer drops alone cannot establish
  that the source material was reproduced faithfully.

### Checking hypervisor dispatch budgets

Run `python3 -B jit/profile-map.py --hvf-budgets "$halo_log"` on one
complete profiled HVF log. Each CSV row covers a virtual CPU over the
entire session, including boot. `calls_under_32` counts dispatch limits
of 1–31 instructions. A budget stop means the next block would have
exceeded the remaining instruction limit. `empty_calls` counts the
subset that executed no guest instructions, and `empty_pct` uses all
recorded calls on that CPU as its denominator. These are dispatcher
counts. They do not measure host time spent in the hypervisor or the
frame rate. Compare them with the elapsed host time from halo-ready
to halo-done and the guest's Timedemo.txt from the same run.

If a block is too long, the translator can now finish its straight-line
prefix with cached single instructions in the same dispatch. The initial
HVF attempt can still count as empty. The short-budget test in
`jit/test-x86-dbt.c` checks that a 13-instruction slice of a 24-instruction
sequence stops at exactly the requested PC and tick.

Run `sh test-xnu.sh --bench --require-full` to time two related CPU changes.
`mul8` exercises the byte multiply used in 32-bit workloads. The normal
translator and HVF now emit byte and word products directly. `xyzSMP`
copies three doubles with SMP memory ordering enabled on one worker.
Adjacent scalar SSE moves can share a page lookup while retaining separate
ordered accesses. Misalignment, a page crossing or a missing translation
takes the per-instruction path. These timings isolate the generated code.
Check actual multicore throughput separately in a guest.

### Geekbench 2 scores

The Mac OS X x86 (32-bit) Geekbench 2.4.3 trial submits results and
system information to the public Geekbench Browser. Only run it online
with permission. The legacy uploader uses plain HTTP. On a disposable
Snow Leopard copy use `PT_SNOW_NET=nat PT_WEB=0` for direct networking.
Choose Later, check Intel (32-bit) and run the benchmark. Keep the
processor count, memory and startup settings fixed between builds.

Snow Leopard Safari can fail to open the secure result page even after
a successful submission. If the address contains `/geekbench2/claim/`
followed by a number, open `https://browser.geekbench.com/geekbench2/NUMBER`
in a modern browser using just that number. Keep the claim key private.
Check the model, upload time, core count and benchmark version. Record
the overall score and all four section scores. Geekbench 2 reports
single-core and multi-core throughput for individual CPU workloads.
It has no separate single-core and multi-core overall scores.

### Offline Geekbench 3 timing

Use the headless profiling build (`PT_XNU_PRIMARY=1 PT_XNU_PROFILE=1`)
on an isolated test copy. Set `PT_SNOW_NET=isolated`, leave
`PT_SNOW_TEST_PORT` unset and set `PT_XNU_TEST_CONTROL` to a fresh
directory. Redirect the runner's standard output and standard error to
`log` inside that directory. Allow enough time for boot and the test
before any automatic stop.

In the 1920×1080 Snow Leopard guest, open the English Geekbench 3 trial,
choose Later and leave the default centered window on Intel (32-bit).
Give the script exclusive use of the control directory. It checks the
window, clicks Run Benchmarks and ends monitoring at “Uploading results”.
The VM stays offline. Stop the test copy separately.

```sh
python3 geekbench.py record "$PT_XNU_TEST_CONTROL" > run.csv
python3 geekbench.py report "$PT_XNU_TEST_CONTROL/log" > replay.csv
python3 geekbench.py compare --pair old1/log new1/log --pair old2/log new2/log > paired.csv
```

Use a fresh copy of the same save for each run, keep CPU count, RAM,
display, profiling and boot settings fixed, and alternate the order of
the two builds. The total runs from the click through the last workload.
Individual durations follow visible label changes, sampled about every
50 ms on the host clock. Low and high times bracket those observations.
UI delays and scheduling can still affect them. Both instruction counts
include guest OS activity. The trial supplies no offline Geekbench score.

The `compare` command reports median paired changes in elapsed time. Negative values
mean less time. Faster and slower count pairs with disjoint sampling
ranges. Overlap means the sampling interval alone could explain the gap.
Repeat pairs to evaluate run-to-run variation. A partial or unrecognized
sequence fails validation. After a UI or language change, verify the
label images before updating the fingerprints in `geekbench.py`.

### Packed floating-point arithmetic

The same benchmark command also runs `dotPS` and `dotPD`. Each iteration
loads four vectors, computes two products and their sum lane by lane,
then stores one vector. The loops use four single-precision lanes or two
double-precision lanes. They check the output and time a hot working set
on one worker. They do not measure a full matrix multiply or RAM bandwidth.

The ARM64 translator now checks both source vectors together before
executing packed SSE arithmetic directly on the guest registers. It
collects the high halves of the lanes, shifts out the signs and tests the
largest exponent for infinity or NaN. Division checks the full operands
for zero divided by zero, including signed zeros. All checks precede the
arithmetic so that retrying one exceptional lane leaves the destination
and guest exception flags intact. The differential tests cover finite
overflow and exceptional values in every lane at both precisions.

Some 32-bit loops compare the loop counter before the last SSE add,
then branch on the comparison. The ARM64 translator keeps the comparison
in NZCV across register-only scalar arithmetic and packed add, subtract
and multiply when a later instruction needs it. Scalar NaN checks use
a scratch lane and CBZ. Packed checks add the exponent bias in a wider
register and test the carry bit with TBNZ. Neither check overwrites NZCV,
so the loop branch can use the comparison directly. Packed division and
memory operands retain their existing checks.

Run `sh test-xnu.sh --bench --require-full` to time this ordering in
`sumPS32` and `sumSS32`. These are hot register loops using the software
dispatcher. The 32-bit hypervisor test separately checks the branch back
to the loop and the exit after five iterations.

### 32-bit user code under Hypervisor.framework

With `PT_XNU_HVF_GROUP=1`, the hypervisor can populate neighboring
translations in a 64 KiB region using the page-table path already tracked
for a successful demand access. It checks the three common ancestors
once, verifies that the path still matches, then reads the 16 leaf
entries. Changed paths and large pages use the original walker. Speculative
reads skip special cache attributes and never update accessed or dirty
bits. Clean pages stay read-only until their first write. The per-page
checks for code, page tables and peer monitors still apply.

Grouping defaults to off. In a profiled build, compare the `HVF cpuN
prefill` lines with the option disabled and enabled on the same workload.
`groups` counts batches, `neighbor_walks` counts individual lookups, and
`neighbors` counts speculative mapping attempts. Counters cover the entire
session and do not measure elapsed time.

Guest physical memory can change roles. A page that held a page table
for one process can later hold writable data for another. Individual
translation banks can disappear while the local page-table mark remains,
causing a hypervisor exit on every store. After 1,024 user write exits
on pages marked locally as page tables only, the translator requests
a full local cache flush at a dispatch boundary. This count spans pages
and resets when the local role generation changes. Rebuilding the caches
also rebuilds protection for live tables. The original faulting access
still takes the checked path, and peer and monitor checks remain in effect.

The compatibility suite in `jit/test-x86-dbt.c` switches between two
address spaces that use the same physical page for different purposes.
It checks the number of exits, remaps a data page through the alias,
and checks that writes to an active table still exit after a flush.

The HVF translator also uses direct ARM64 scalar loads and stores for
MOVSS, MOVSD and scalar arithmetic operands. Two-processor HVF execution
requires hardware TSO. The software translator retains its ordered
transfers. To exercise both changes in the CPU tests, run
`PT_XNU_SMP_HVF=1 PT_XNU_HVF_GROUP=1 sh test-xnu.sh --require-full`.

### Moving unaligned accesses out of the main instruction stream

Set `PT_XNU_COLD_UNALIGNED=1` to try this independently of the other
translator experiments. The default is off. For ordered 2-, 4-, 8- and
16-byte transfers, the aligned case falls through to the next operation.
The unaligned case branches to the end of the block, performs the same
load followed by a barrier or store preceded by a barrier, then returns
to the next operation. The alignment test and both paths preserve flags.
Recovery blocks keep the inline sequence.

Compare `sh test-xnu.sh --bench --require-full` with the variable set to
`0` and `1`. The `alignedSMP` loop copies a 64-bit word and a 128-bit
vector. The `oddSMP` loop shifts both addresses by one byte. The
`distanceSMP` loop computes weighted squared distances from 64 points
to a fixed point, mixing indexed loads, scalar SSE2 arithmetic and stores.
It checks every result after timing. These loops run on one worker with
SMP ordering enabled.

### Integer memory access on the software translator

Set `PT_XNU_INTEGER_RUNS=1` to try this optimization. It defaults to off.
The short loops improved, but a two-processor Cinebench R11.5 comparison
scored 1.43 before and 1.41 with the change.

`fieldsSMP` repeats a Cinebench R11.5 instruction sequence that reads
three consecutive 32-bit fields through R13 into R11D, R9D and ESI.
`copySMP` adds three matching stores. Both run on one worker with SMP
ordering enabled. Run them with `sh test-xnu.sh --bench --require-full`.

The translator shares the address and page check across compatible
integer and scalar SSE moves in the same direction. Shared memory still
uses one ordered access per operand. The run ends if a load overwrites
the base or index. For R8–R15, a temporary register holds the value
between guest memory and the CPU state. A 32-bit load clears the high
half directly. Partial register writes still take the individual path.
Misaligned ordered runs, page crossings and translation misses replay
the individual instructions so faults retain the original guest PC.

### Address calculations

Set `PT_XNU_DIRECT_LEA=1` to try this in either translator. It defaults
to off. The isolated arithmetic loop improved, but neither two-core
Geekbench 2 comparison showed a higher overall score.

For 32-bit and 64-bit LEA, the translator can write directly to the
destination when the base, optional index and destination already live
in ARM registers. A shifted ADD reads both inputs before applying any
displacement, so either input can also hold the result. W-register
arithmetic handles 32-bit destinations and 32-bit address wrapping.
These instructions leave the preceding comparison flags intact.

Run `sh test-xnu.sh --bench --require-full` with the option off and on
to compare `lea32`. This loop
chains a scaled index, an indexed sum with a displacement and a base
minus a constant. It measures address arithmetic without memory traffic.

### Keeping high registers in ARM registers

Set `PT_XNU_PIN_GPRS=1` on the runner to try this independently of
`PT_XNU_INTEGER_RUNS`. The default is off. The 64-bit software translator
can keep two frequently referenced R8–R15 values in x16 and x17 during
straight-line integer operations. Each run ends before a memory access,
helper, control transfer or branch target. A 32-bit write clears the
upper half before another instruction can read the register.

The synthetic `regsSMP` loop combines a move, indexed LEA, addition,
another move and a 32-bit XOR. Compare medians with the same binary
and the option disabled and enabled. This measures register reuse in
one worker and cannot predict a full application's speedup.

### Scalar SSE arithmetic

Set `PT_XNU_SCALAR_CHAINS=1` to try this optimization. It defaults to off.
The targeted loops got faster, but a two-processor Cinebench R11.5 run
scored 1.41 against 1.43 with the previous translator.

With this option the software translator keeps up to eight dependent scalar operations in
ARM64 scratch registers. Each add, subtract, multiply or divide still
rounds separately. An initial scalar precision conversion can feed the
chain. Later operations must use the same result width and read the
immediately preceding result. Memory operands, jump targets and independent
operations end the chain.

Every supported operation propagates a NaN input, so only the final result
needs a NaN check. On success, a lane insert writes each destination's
last result and preserves its upper bits. On failure the ordinary individual
translations replay from the original register state and stop at the first
unordered result. Existing MXCSR and host rounding guards still apply.

Run `PT_XNU_SCALAR_CHAINS=1 sh test-xnu.sh --bench --require-full`
and repeat without the variable to compare `math64` (a scalar
multiply and add) and `square64` (convert, square and accumulate). Both
use a single worker with SMP enabled. The times include the loop branch.
Use `jit/test-x86-dbt.c` to compare guest state with the interpreter,
including partial retirement on NaNs.

### Measuring an extended Halo demo segment

Use the native primary diagnostic built with PT_XNU_PROFILE=1. Start from
a fresh disposable copy of a stopped Halo save for each run. In addition
to the launch settings above, set PT_XNU_HALO_SECONDS to an integer from
1 to 300. Leave it unset for the original launch-only check.

```sh
PT_XNU_CHECK_HALO=1 PT_XNU_TIMEDEMO=1 PT_XNU_FRAME_PROFILE=1 \
PT_XNU_HALO_SECONDS=120 PT_XNU_PANEL=1600x900 \
PT_XNU_OVERLAY="$copy" PT_XNU_CAPTURE="$capture" \
    "$work/primary/ptolemy-xnu139" --check-desktop "$disk" "$kernel" "$mkext" \
    >"$halo_log" 2>&1
python3 -B optics/check-boot.py --native-halo "$capture" "$halo_log"
python3 -B jit/profile-map.py --require-full "$halo_log"
python3 -B jit/profile-map.py --halo-window "$halo_log" >"$work/halo.csv"
```

The window begins at the 800×600 launch gate after at least 44,100
nonzero audio frames. Use the last cumulative_fps value for the average
over the measured host time. Each row also reports elapsed microseconds,
frontend publications, draw calls, guest steps and dispatcher entries
since the preceding sample. A pause with zero publications is included.
A sample may arrive late, so use actual timestamps when comparing sections.

This measures the Optics frontend in the diagnostic. Its publication
cadence follows guest time. Halo can render between publications and
the interactive AppKit viewer samples the scanout separately. The demo
includes loading screens and transitions. The report cannot establish the
game's own timedemo score or how many distinct frames reached a host display.

New profiles pair each `halo-window` sample with a `halo-clock` sample
at the same host timestamp. The CSV adds interval deltas for virtual
ticks, flips, screen copies, targets, vblank reads and acknowledgments,
and waits. At the virtual 2 GHz clock, divide total ticks by twice the
elapsed host nanoseconds for the guest/host time ratio. Use total
publications divided by total guest seconds to check frontend pacing.
Ticks include idle jumps. Neither a flip nor a wait is necessarily one
completed game frame. Older logs retain their original eight columns.
Use `end_guest_seconds` to align runs at similar points in guest time.
The last `cumulative_guest_speed` reports guest seconds per host second
over the full window, including pauses. A zero-tick row has a blank
`frames_per_guest_second` because that rate is undefined.

## Experimental HVF translation reuse

Set `PT_XNU_HVF_CACHE=1` to keep small, unlinked 32-bit user translations
in a bounded per-VM table shared by the HVF engines. Set it to `2` to
also load and save the table across launches. The default is off.
Use `PT_XNU_HVF_CACHE_TRACE=1` to print load/save status and the origin
of hits per engine at shutdown. An engine number is its allocation order.
A disk hit counts each reuse of a loaded entry, including repeats.
Existing compiled counters count publications, which include cache hits.

On lookup the current guest PC, guest bytes, x87 mode, SMP and inline TSC
settings must match. Each CPU publishes its own copy with local branch and
trampoline addresses. Normal page tracking and invalidation still apply.
Blocks near page boundaries, blocks containing private failure pointers,
REP special cases and oversized translations use the original compiler.
Compact branches require a local target. Cache misses are safe to compile.

Disk mode stores guest instruction bytes and ARM64 code in
`org.ptolemy.hvf-v1` under the host account's Darwin cache directory
(`getconf DARWIN_USER_CACHE_DIR`). Treat this data as private. The file
is authenticated with a random local key and bound to the executable UUID
and format version. The host account is trusted and can access both files.
A different executable, missing key or damaged cache yields a cold start.
The last engine saves by atomic replacement. To clear the cache, quit the
VM and remove that cache directory. No VM disk changes are required.
