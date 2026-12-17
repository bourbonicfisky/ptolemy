# Ptolemy CPU comparison

## Build 96 guest wakeups

The private Snow Leopard engine now requests a 90 µs interruptible wait
for MWAIT during the first 30 seconds of quiet desktop startup and for
160 ms after a button transition, wheel event or drag sample. Outside
those windows it requests the previous 1 ms timeout. The timeout is a
request to the host scheduler. Interrupts can wake the vCPU earlier.

Two offline boots per build used four virtual cores, 4 GiB, the installed
10.6 desktop snapshot and Metal at 1024×768. Each boot produced all 16
open/close pairs. The [stationary click samples](SNOW-INPUT-SAMPLES.csv)
measure mouse-down to detection in guest pixels. The repeat medians pool
15 pairs per boot after excluding the first pair.

| Observation | Intel-95 | Intel-96 |
| --- | ---: | ---: |
| Display reader start to menu bar, seconds | 32.83, 30.93 | 26.67, 26.53 |
| First Apple menu opening, ms | 571.77, 605.63 | 313.43, 315.98 |
| Repeat opening median, ms | 84.25 | 61.15 |
| Repeat dismissal median, ms | 117.14 | 100.21 |
| Emulator CPU seconds at about 66.6 s | 73.28, 72.42 | 77.69, 77.51 |

Across the full observation, the emulator consumed about 6.5% more CPU
time on average. This includes startup. It does not measure sustained
idle power. The builds ran in separate batches on the same Mac. These
are small samples of one task and exclude the Mac window and monitor.
ReportCrash remained visible in startup samples.

In a separate moving-pointer run on build 96, all 16 sweeps ended at
the Apple icon with 20–21 distinct intermediate horizontal positions.
All 32 short clicks registered. Median repeat opening and dismissal
times were 42.44 and 91.75 ms. The motion test uses a shorter button
hold and ran alongside other tests, so its times are excluded above.

In a separate instrumented baseline, 548 ms elapsed from the first
button press in the device to the next observed GPU command submission.
The vCPUs generated 15,855 translated blocks during that interval and
spent a combined 68.6 ms in block generation. There were no full code
cache flushes. These times can overlap and include other guest activity.
Raising thread priority alone gave a 590 ms first opening in one run.
Skipping idle waits briefly gave 455 ms but consumed 90.35 CPU seconds
over a 66.57 second run. The selected implementation retains the guest
halt condition and its interrupt wakeups.

## Build 87 platform smoke test

On the final strict87 installed snapshot, all [five timed passes](SNOW-FP-SAMPLES.csv)
matched the reference hashes. Median guest times were 11.065 ms for
Mandelbrot and 7.473 ms for the packed dot product. This was one desktop
boot to verify the platform changes. No CPU speedup is inferred.
The graphics probes passed. The guest still wrote a configd crash report.

## Build 86 scalar and packed arithmetic

The [paired harness](compare-mandelbrot.py) alternated boot order for
[20 pairs](SNOW-MANDELBROT-PAIRS.csv) of single-vCPU bare-metal runs.
Build 86 finished faster in 15 pairs. Median of five warm host intervals
per boot, then median across boots, was 13.237 ms on 81 and 12.925 ms
on 86. Both builds produced the same checksum. Timing clusters varied
between boots even without an OS. The scheduling experiment in 85 won
13 of 24 pairs against its default settings and was dropped.

In the separate offline desktop test, the same settings as 81 and 84
gave these [five-pass medians](SNOW-FP-SAMPLES.csv) in guest milliseconds.

| Invocation in one boot | Mandelbrot | Packed dot |
|---|---:|---:|
| 1 | 9.757 | 7.244 |
| 2 | 11.258 | 7.404 |
| 3 | 10.789 | 6.892 |

All checksums matched. The earlier 81 desktop medians were 14.790 and
13.656 ms. Build 86 improves both observations but trails 84 on packed
dot. Each desktop build has just one independent boot. The bare-metal
kernel uses separate assembly and host timing. Neither test establishes
a speedup across applications or against upstream QEMU.

The build 86 desktop passed guest-gpu with the host UUID warning still
present. A startup configd crash report shows thread 4 in CFGetTypeID
called from PowerSourcesHaveChanged in the PowerManagement plug-in.
Older configd reports also exist on the disk. The cause is unresolved.

## Snow Leopard floating-point comparison, builds 81 through 84

Each build booted once from the offline 10A432 desktop snapshot with 2 GiB,
two vCPUs, JIT, MWAIT and strict X1600 Metal. Each [guest-fp](guest-fp.c)
invocation warmed up once and recorded five passes in guest milliseconds.
The table compares first-invocation medians. The [samples](SNOW-FP-SAMPLES.csv)
include two more invocations within the same boot for each prototype.
Every pass matched the native reference hashes 0d8cfcb1 and 9c885de6
with contraction disabled.

| Build | Added ARM arithmetic | Mandelbrot double | Packed float dot |
|---|---|---:|---:|
| 81 | Baseline | 14.790 | 13.656 |
| 83 | Scalar and packed | 17.718 | 6.784 |
| 84 | Packed only | 20.618 | 6.090 |

Build 84 completed the dot product 2.24× as fast as 81. Mandelbrot took
39% longer despite retaining the original scalar helpers. Repeat medians
were 22.899 and 22.133 ms for Mandelbrot, 6.131 and 6.957 ms for dot.
The cause remains open. The build order was fixed and samples within
one boot share background load. Keep 81 as the baseline pending
alternating independent boots. No overall QEMU or Geekbench comparison
can be inferred from these two kernels.

All three boots passed guest-gpu and host Metal checks. The guest printed
host UUID error 35 and ReportCrash appeared transiently during startup
on all three. The process list does not identify a cause.

## Strict X1600 Metal desktop on build 81

Two separate offline boots of the configured retail snapshot used
qemu-jit81, 2 GiB RAM, two vCPUs, JIT and MWAIT. The [application
probe](guest-apps.m) followed the graphics checks in both boots.
The values below are guest milliseconds from the [raw samples](SNOW-METAL-APPS-SAMPLES.csv).

| Boot | Median Finder list | First TextEdit launch | Median of 4 relaunches |
|---|---:|---:|---:|
| 1 | 44.84 | 1398.41 | 974.64 |
| 2 | 44.15 | 1605.27 | 1019.38 |

The script measures window availability. The earlier standard-video
runs used a different emulator build and warmup sequence. A matched
comparison would need both modes on this build with identical warmup.
Both sessions logged a host UUID warning (error 35) and finished the
guest graphics and application probes.

## Logged-in Snow Leopard with launcher 76's CPU configuration

The desktop reported 10.6 build 10A432 in Geekbench. The tests used
headless disposable snapshots of one configured retail disk, two vCPUs,
2 GiB, standard video, MWAIT enabled and networking disabled. Both used
the same private qemu-jit75 executable. The comparison isolates
PT_SNOW_JIT, with the emulator's normal translation still active in
both cases. It does not measure a difference against upstream QEMU.

### Finder and TextEdit

Four sequential boots ran the [application probe](guest-apps.m), with
the second pair in reverse order. Each Finder batch averages five lists
of the same 24 items in Applications. TextEdit timing ends at the first
positive window count. Loading its AppleScript dictionary can warm the
app before the first timed launch. All four runs printed PASS, along with
a host UUID warning (error 35). All numbers are guest milliseconds.

| Boot | JIT | Median Finder list | First TextEdit launch | Median of 4 relaunches |
|---|---|---:|---:|---:|
| 1 | off | 45.42 | 3287.55 | 2626.14 |
| 2 | on | 45.54 | 2582.49 | 1498.67 |
| 3 | on | 43.19 | 2744.85 | 2475.51 |
| 4 | off | 43.60 | 2357.85 | 2390.23 |

Finder varied more between pairs than between settings within a pair.
TextEdit sped up partway through boot 2. The smaller difference in
the reverse pair favored the baseline. The [samples](SNOW-APPS-SAMPLES.csv)
do not establish a consistent desktop speedup.

### Geekbench 2.4.3

The Intel 32-bit tryout ran once per setting, after Finder and TextEdit.
The last Stream Triad frame and the first upload attempt bracket the
end of the workload. The offline guest could not submit results.
These are elapsed times shown by the app, with roughly two seconds
between captures. The three-second difference is too small to claim
a reproducible gain. No Geekbench scores were available.

| JIT | Last Stream Triad | Upload attempt |
|---|---:|---:|
| Off | 6m 20s | 6m 21s |
| On | 6m 16s | 6m 18s |

See the [guest instructions](optics/README.md#optional-geekbench-2-trial).
The Mac archive SHA-256 was
`4e041b1bd6b3720688bb96cf6a77aca8e85a42e5ef14a8434caecb3b30948c6a`.

### Host CPU samples during Geekbench 2

A separate offline run with qemu-jit75 and PT_SNOW_JIT=1 used macOS
`sample PID 6 2` on the emulator process. The guest progress window
identified each workload just before sampling. The run stopped after
the fourth profile. The [top ten QEMU symbols per window](SNOW-GEEKBENCH-PROFILE.csv)
are leaf counts across threads, excluding anonymous translated code
and system libraries. These counts identify candidates for optimization.
They cannot be read as percentages of execution time.

| Guest elapsed | Workload at start | Most sampled emulator functions |
|---|---|---|
| 1m 34s | Mandelbrot | float64_mul (610), float64_add (486), helper_mulsd (351) |
| 1m 59s | Dot Product | float32_mul (425), float32_add (363), helper_lookup_tb_ptr (308) |
| 2m 34s | Dot Product | float32_add (607), float32_mul (566), helper_lookup_tb_ptr (301) |
| 3m 19s | LU Decomposition | helper_lookup_tb_ptr (243), float64_mul (132), float64_sub (125) |

A first CPU experiment should measure the cost of scalar SSE helper
calls with normal finite doubles. Compare results and guest MXCSR flags
against the existing path for all rounding modes, NaNs, infinities,
subnormals and signed zero before enabling any shortcut. Dot Product
also exercised packed single-precision instructions.

## AppKit window operations on build 74

The [desktop probe](guest-desktop.m) creates two overlapping windows and
moves, resizes and redraws the front one. It checks each resulting frame.
The retail installer provides WindowServer and AppKit without a configured
user. This measures guest API latency. Compositing can combine multiple
updates, so these results do not measure display frame rate.

| Same build, 2 vCPUs, 2 GiB, Metal and MWAIT | Median ms per update | Invocation medians, ms |
|---|---:|---|
| JIT off | 42.082 | 43.258, 43.487, 16.681 |
| JIT on | 41.913 | 42.248, 41.988, 16.627 |

Each invocation ran one warmup batch and five timed batches of 24 updates.
Both VMs ran concurrently with an installed system test. Both sped up
in the last invocation. The 0.4% difference in the [overall medians](SNOW-DESKTOP-SAMPLES.csv)
is small compared with that variation. Both installer traces passed strict
Metal verification. Run `/Volumes/PTGPU/guest-desktop` in Terminal with
PT_GPU_DISC=1 to repeat. Finder and third-party benchmarks require a
configured desktop and compatible applications.

## Disk Utility on build 71

On the retail Snow Leopard installer, [guest-launch](guest-launch.c)
measured **776.0 ms with PT_SNOW_JIT=0** and **772.7 ms with PT_SNOW_JIT=1**
from spawning Disk Utility to receiving its own startup log message.
Screenshots confirmed both windows opened. This measures neither first
paint nor time to respond to input. Each mode ran once, with overlapping
VM sessions on the same host. A difference of 3.3 ms (0.4%) provides no
convincing evidence of faster application startup.

Both VMs used the same private QEMU 10.0.2 build, 2 GiB RAM, two vCPUs,
MWAIT, X1600 Metal and the default division path. The installed test disk
still opens at Setup Assistant. Finder, Xbench and Geekbench have no
measurements yet.

## Matched build 71 retest

Two retail installer VMs ran the same private QEMU 10.0.2 binary with
MWAIT, 2 GiB RAM, two vCPUs and Metal. Only PT_SNOW_JIT differed.
The guest checked both buffers and its division accumulator on every pass.
The [seven measured samples](SNOW-CORE-SAMPLES.csv) followed one warmup.

| Work | JIT off, median | JIT on, median | Throughput ratio |
|---|---:|---:|---:|
| REP MOVSB, 1 MiB | 4.111 ms | 0.401 ms | 10.25× |
| REP STOSB, 1 MiB | 2.446 ms | 0.285 ms | 8.58× |
| DIVQ loop, 1 million | 3.870 ms | 5.343 ms | 0.72× |

PT_SNOW_DIV was **off in both VMs**. The division loop varied substantially
even with the same translation, limiting what the earlier DIV comparison
can tell us. The guest runs overlapped on the host. These are instruction
throughput measurements under scheduling noise, not overall VM speedups.

## Snow Leopard memory and division

December 13, 2026. The [guest probe](guest-core.c) ran in the retail
installer Terminal on two vCPUs with 2 GiB, Metal and MWAIT. Each
[series](SNOW-CORE-SAMPLES.csv) has one warmup followed by seven measured
samples. Times below are guest clock medians. Both runs checked the entire
destination and the final quotient/remainder accumulator.

| Work | Stock TCG (67) | REP and DIV enabled (69) | Throughput ratio |
|---|---:|---:|---:|
| REP MOVSB, 1 MiB | 5.285 ms | 0.413 ms | 12.80× |
| REP STOSB, 1 MiB | 2.207 ms | 0.290 ms | 7.61× |
| DIVQ loop, 1 million | 4.882 ms | 5.422 ms | 0.90× |

These short runs used different revisions of the private QEMU build
and overlapped other VM activity. The guest uses explicit instructions.
Library memcpy, whole-system speed and application launch speed can differ.
The initial optimization missed cold pages. Rechecking after a regular
iteration lets QEMU populate the TLB before batching the rest of a page.
The standalone integer loops improved 1.29× (32-bit) and 1.05× (64-bit)
on build 69, but the guest DIVQ loop regressed. Build 71 therefore keeps
unsigned division behind its own switch, off by default.

## Snow Leopard text indexing

December 13, 2026 · retail 10.6 installer · private QEMU 10.0.2 ·
two Core 2 Duo vCPUs · 2 GiB · X1600 Metal · PT_SNOW_IDLE=1

| Same 26-operation binary | Median ms per 1 MiB scan | Three invocation medians (ms) |
|---|---:|---|
| Default TCG | 0.599 | 0.605, 0.636, 0.579 |
| PT_SNOW_JIT=1 | 0.418 | 0.420, 0.418, 0.412 |

The [line indexer](guest-lines.c) took **30.2% less time** per scan
(1.43× throughput). The compiled SSE2 loop uses PCMPEQB and PMOVMSKB
to find newlines, then records each offset. Every invocation checked all
16,238 line breaks against a scalar pass. The new build handles PMOVMSKB,
MOVMSKPS and MOVMSKPD directly in ARM64 code.

Each mode used one boot and three invocations with seven samples each.
A sample averages 32 scans using guest mach_absolute_time. The table uses
the median of all 21 samples per mode. The two VMs overlapped on the
host and the timed scans ran separately, control first. Scheduling and
guest clock variation can affect short timings. This compares the entire
JIT switch on synthetic in-memory data. It excludes file access and
does not isolate the effect of one instruction or measure app launch time.

[Guest samples](SNOW-LINES-SAMPLES.csv) ·
[Reproduction steps](optics/README.md#guest-cpu-text-indexing-check)

## Snow Leopard CPU image blending

December 13, 2026 · retail 10.6 installer · private QEMU 10.0.2 ·
two Core 2 Duo vCPUs · 2 GiB · X1600 Metal · PT_SNOW_IDLE=1

| Same emulator, separate guest boots | Median guest ms per 1024×768 frame |
|---|---:|
| Default TCG | 5.046 |
| PT_SNOW_JIT=1 | 3.240 |

The optimized CPU loop took **35.8% less time** per frame (1.56×
throughput). Each guest ran [guest-blend](guest-blend.c) three times.
Each invocation validated all 3,145,728 output bytes against a scalar
reference, then measured five groups of 12 frames using guest
`mach_absolute_time`. The table uses all 15 samples per mode. The boots
overlapped on the same host, with the two timed tests run separately.
These are guest-clock measurements of premultiplied RGBA source-over
with resident inputs. The test excludes presentation and GPU processing.
It does not measure Finder responsiveness or overall VM speed.

A profiling build of the earlier 11-operation JIT counted helper calls
at powers of two through the language chooser. Lower bounds included
16,777,216 PMADDWD calls, 8,388,608 each for PSRLDQ and PSHUFD, and
4,194,304 PMULHW calls. The timed binary omitted those counters.
The 23-operation build logged 18 distinct native translations through
the blend and GPU checks. OpenGL, Quartz Extreme and Core Image passed.

[Guest samples](SNOW-BLEND-SAMPLES.csv) ·
[Reproduction steps](optics/README.md#guest-cpu-blending-check)

## Integrated ARM64 vector translation

December 13, 2026 · Apple silicon · private QEMU 10.0.2 · one Core 2 Duo vCPU · initial 11-operation build

| Bare-metal x86-64 loop | Default TCG | PT_SNOW_JIT=1 | Ratio |
|---|---:|---:|---:|
| Byte shuffle, high unpack, average and add | 21.47 ms | 9.81 ms | 2.19× |

Each sample runs 500,000 iterations of three consecutive groups of
PADDB, PSHUFB, PUNPCKHBW and PAVGB. Both modes use the same binary,
firmware and input. The test checks six general registers, three XMM
registers and 256 memory bytes at exit. Medians use five warm samples
per process across four rounds with alternating execution order.
The timing excludes boot. This loop deliberately concentrates the
affected instructions. It cannot predict application or OS speedups.

Run `python3 -B test-snow-jit.py "$PT_OPTICS_QEMU" --rounds 4` in
`experimental/intel`. [Raw times](SNOW-JIT-SAMPLES.csv) ·
[Integration notes](optics/README.md#arm64-vector-translation)

A separate retail Snow Leopard installer boot with both PT_SNOW_JIT
and PT_SNOW_IDLE enabled logged first translations of PUNPCKLBW,
PUNPCKHBW, PUNPCKLWD, PUNPCKHWD, PUNPCKLDQ and PUNPCKHDQ.
The guest reported Quartz Extreme enabled and passed the accelerated
OpenGL and Core Image pixel checks. No application timing was collected.

## Snow Leopard installer under TCG

December 13, 2026 · Apple silicon Mac Studio · private QEMU 10.0.2 ·
two Core 2 Duo vCPUs · 2 GiB · primary X1600 with Metal · retail 10.6

One read-only boot per configuration. Both reached 48 draws between
106 and 112 seconds after QEMU launch. WindowServer, LCA and fontd
were present. No user input was supplied during the measured interval.

| Configuration | Elapsed interval (s) | QEMU CPU consumed (s) | Average host CPU |
|---|---:|---:|---:|
| Default idlehalt=0 | 116.76–177.15 | 120.62 | 199.7% |
| PT_SNOW_IDLE=1 | 116.59–177.10 | 19.58 | 32.4% |

[Sampled CPU times](SNOW-IDLE-SAMPLES.csv) show an 84% reduction in
average CPU over this minute, with 100% representing one
logical host core. The optimized run averaged 19.4% through second 167,
then rose to about one core for the remaining ten seconds. The cause of
the increase is unknown. This measures host CPU use while waiting for
input. Application throughput and sustained idle behavior remain untested.
See the [installer instructions](optics/README.md#read-only-retail-installer)
for sampling and wakeup limitations.

A separate optimized boot accepted keyboard and tablet input after
idling at the language chooser. In Terminal, two runs of `guest-gpu` reported Quartz
Extreme enabled and the ATI Radeon X1600 OpenGL 2.0 renderer. Both the
OpenGL rectangle and Core Image CIColorInvert pixel checks passed.

## Standalone JIT microbenchmarks

December 12, 2026 · Apple silicon Mac Studio · Apple M4 compiler target · UTM QEMU 10.0.2 · one Core 2 Duo TCG vCPU

Each time is the median of 50 warm samples in milliseconds. The ratio is QEMU time divided by JIT time. Above 1× favors the JIT. A round win means the median of five samples was lower for the JIT.

### Direct calls

| Kernel | JIT ms | QEMU ms | Ratio | JIT rounds won |
|---|---:|---:|---:|---:|
| Xorshift64 | 30.916 | 33.840 | 1.09× | 7/10 |
| ChaCha quarter-round | 23.107 | 42.305 | 1.83× | 10/10 |
| CRC-32 | 15.916 | 18.495 | 1.16× | 10/10 |
| 64-bit dot product | 16.004 | 40.895 | 2.56× | 10/10 |
| SSE2 running checksum | 12.220 | 30.415 | 2.49× | 10/10 |

### Shared x86 repetition loop

| Kernel | JIT ms | QEMU ms | Ratio | JIT rounds won |
|---|---:|---:|---:|---:|
| Xorshift64 | 29.715 | 35.372 | 1.19× | 10/10 |
| ChaCha quarter-round | 22.620 | 42.911 | 1.90× | 10/10 |
| CRC-32 | 16.043 | 18.336 | 1.14× | 10/10 |
| 64-bit dot product | 12.838 | 39.427 | 3.07× | 10/10 |
| SSE2 running checksum | 8.282 | 29.348 | 3.54× | 10/10 |

### What was measured

The same x86-64 kernels ran under the ARM64 JIT and a bare-metal QEMU guest. Both engines warmed up before timing. Each round used new processes, rotated workload order and alternated which engine ran first. The direct layout uses separate outer harnesses. The grouped layout executes an identical loop with 32 guest calls per group, or two for CRC-32. Repeating inside the guest changes the cost of dispatch and calls.

Each sample computes 16,384,000 Xorshift64 values, 8,192,000 ChaCha quarter-rounds, 1,600,000 bytes of bitwise CRC-32, 8,000,000 integer products, or 128,000,000 bytes of four-lane running sums and sums of sums. Data kernels revisit the same 128-byte block. These are hot-cache arithmetic tests. The ChaCha kernel exercises a single round primitive.

The harness checks all 400 exposed state bytes and verifies the arithmetic separately. Timing excludes VM boot, compilation, and final output. QEMU timing includes debug-port markers and guest state reset. The JIT uses an in-process host clock. The test does not exercise macOS, system calls, general guest memory, multiple cores, or application compatibility. No Geekbench score or overall VM speedup can be inferred.

Run `PT_CPU_ROUNDS=10 sh test-jit.sh --cpu` in `experimental/intel`. [Raw samples in nanoseconds](CPU-SAMPLES.csv) · [x86 routines](jit/cpu.asm) · [Harness](jit/cpu.py)

### Intel-114 flat 32-bit string operations

The Snow JIT can batch forward REP MOVS and STOS in flat 32-bit addressing
as well as 64-bit addressing. Each chunk ends at a guest page boundary or
earlier. The helper wraps active indices to the address width before the
next lookup. Segment overrides, instrumented and single-step execution,
reverse copies and unaligned operands still use the existing translator.
The helper preserves the order of individual elements even for overlap.

| 16 MiB workload | Stock translation | Snow JIT | Ratio |
| --- | ---: | ---: | ---: |
| a32 REP MOVSD | 15.216 ms | 1.274 ms | 11.95× |
| a32 REP STOSD | 8.191 ms | 1.067 ms | 7.68× |

These medians come from three alternating rounds in the same x86 system
emulator with the optimization disabled and enabled. Each timed sample
revisits a 16 KiB range 1,024 times on one virtual CPU. Run
`python3 -B test-snow-jit.py "$PT_OPTICS_QEMU" --rounds 3` with PT_VM_ROOT
set to the test workspace. The ratios describe these hot-cache instruction
loops only. See [Halo runs](GAME-BENCHMARKS.md) for application results.

### Intel-115 indirect jumps

The Intel-114 diagnostic engine counted about 2.735 billion indirect
lookups across four vCPUs during one full-screen Halo run. Of those,
96.49% found a matching jump-cache entry, 2.19% found another address,
1.08% found an empty slot and 0.24% had a different translation context.
These are approximate rates from complete groups of 8,388,608 lookups
per vCPU reported during the mode switch interval. The probe inspected
the slot before the regular lookup. A concurrent invalidation can change
the slot between reads. Exclude this instrumented run from FPS results.

Intel-115 keeps the cache-hit path in a leaf function on the M5 Max.
A miss, active breakpoint list or execution logging uses the full lookup.
The fast path still checks the virtual PC, code segment, guest flags and
translation flags, which include invalidation. Inspect the generated
helper_lookup_tb_ptr with otool when changing compilers or build flags.

| Two million indirect jumps per loop | Intel-114 ns/iteration | Intel-115 ns/iteration | Throughput ratio |
| --- | ---: | ---: | ---: |
| One target | 3.928 | 3.272 | 1.20× |
| Two aliases in distinct slots | 4.117 | 3.355 | 1.23× |
| Two aliases competing for one slot | 18.222 | 17.801 | 1.02× |

Run `python3 -B test-snow-dispatch.py "$BASELINE" "$CANDIDATE" --rounds 8`
with PT_VM_ROOT set to the test workspace. Each case alternates engine
order over eight rounds and compares guest output. The table uses
medians of 40 warm samples per engine, taken with the Snow Leopard VM
shut down. These times include guest instructions around the jump.
They measure the loop on one vCPU and cannot predict overall game FPS.

### Intel-116 address-space switches

Sampling the offline Halo demo after 180 ms without a changed raster
caught the three long scene transitions. The second sample included
full jump-cache clears from all four vCPUs during local TLB flushes.
Intel-116 marks each group of eight cache entries on insertion, both for
new translations and hash-table refills. Only the owning vCPU accesses
this 512-byte bitmap and uses it to skip empty groups on a local flush.
Page and remote invalidations retain the original atomic clears. They
may leave extra groups marked for the next local flush.

The new remap case alternates one virtual address between two executable
physical pages using CR3 reloads. Each loop checks the sum of 256 calls
and the last return value. The first build sped this up but regressed
cached jumps. Aligning the lookup helper to 128 bytes brought the two
hit cases back within 0.4% of the control on this host.

| Warm loop, median ns per iteration | Intel-115 | Intel-116 |
| --- | ---: | ---: |
| One target | 2.879 | 2.888 |
| Two aliases in distinct slots | 2.868 | 2.857 |
| Two aliases competing for one slot | 15.758 | 16.285 |
| Remap, flush and call | 8073.975 | 723.145 |

Use the Intel-115 command above with the two respective engine paths.
Eight alternating rounds with the VM off supplied 40 warm samples per
engine per case. The 11.2× improvement applies to repeated remapping
with a sparse cache. Forced collisions took 3.3% longer. Recheck both
after compiler changes.

## Intel-117 packed SSE

The AArch64 build checks the eight input lanes of ADDPS, SUBPS and MULPS
together. A signed zero can use the native path alongside bounded normals
or another zero. The existing nearest-even and sticky-inexact requirements
still apply. A single subnormal, NaN, infinity or out-of-range exponent
sends the entire instruction back to TCG before the destination changes.
Scalar operations retain their existing checks. A trial with a similar
guard for packed doubles slowed dense inputs, so doubles retain early
exits and the original bounds.

Run `python3 -B test-snow-packed.py "$BASELINE" "$CANDIDATE" --rounds 8`
with PT_VM_ROOT set to the VM workspace. The test checks the translated
opcodes and compares final state to TCG. Each loop repeats four triplets
of add, multiply and subtract 200,000 times with inexact already set.
Sparse inputs alternate the normal values with negative zero. Times are
medians across 40 warm samples per engine, alternating order between
rounds with Snow Leopard shut down.

| Packed case | Intel-116 ms | Intel-117 ms | Throughput ratio |
| --- | ---: | ---: | ---: |
| Single, dense | 4.065 | 2.670 | 1.52× |
| Single, sparse | 13.219 | 3.685 | 3.59× |
| Double, dense | 2.974 | 2.996 | 0.99× |
| Double, sparse | 8.097 | 8.741 | 0.93× |

The sparse double control took 8% longer in this set. Recheck variation
and code layout before attributing a small difference to the arithmetic.
For flags, aliases, cancellation, both zero signs and mixed exceptional
lanes, use `test-snow-jit.py "$CANDIDATE" --fp-only`.

Swapping the engine arguments for a second eight-round set gave 0.95×
dense and 5.00× sparse single-precision throughput for Intel-117 relative
to Intel-116. A final set of 24 alternating rounds (120 warm samples per
engine) gave 1.25× dense and 3.89× sparse. The two double controls also
varied widely, from 0.99× to 1.65× dense and 0.86× to 1.18× sparse.
Only the single-precision loop containing zeros shows a consistent gain.
Do not extrapolate the microbenchmark ratios to whole games.

## Intel-118 vector registers and shuffles

[Epicycle](../../epicycle/README.md#design-notes) caches registers
within a PPC block and emits NEON for AltiVec operations. The Snow
Leopard engine now assigns stable translation temporaries to the 16
legacy XMM registers. Two more are reserved for scratch inputs. Every
architectural load and store is still expressed in TCG. Its optimizer
can forward a register value when it can prove the copy survives.
The temporary names end at the block boundary. A partial write or
helper call can invalidate a copy. No host register is pinned across
faults, interrupts or guest address-space changes.

Apple describes [JIT and ahead-of-time translation for x86_64 applications](https://support.apple.com/guide/security/rosetta-2-on-a-mac-with-apple-silicon-secebb113be1/web).
[Dougall Johnson's analysis](https://dougallj.wordpress.com/2022/11/09/why-is-rosetta-2-fast/)
suggests keeping the translated sequences short and retaining precise
guest state. Here the guest includes the OS, drivers and 32-bit code.
Intel-118 keeps runtime translation and existing code invalidation.
It uses one NEON ZIP for legacy UNPCKLPS, UNPCKHPS, UNPCKLPD and
UNPCKHPD. SHUFPS maps common patterns to DUP, ZIP, UZP or EXT. Other
patterns compose lane inserts. VEX decoding stays on its existing path.

Run `python3 -B test-snow-packed.py "$BASELINE" "$CANDIDATE" --shuffle --rounds 12`
with PT_VM_ROOT on the test volume. Each loop has 12 instructions per
iteration and 200,000 iterations. Both engines must match the guest
result with acceleration disabled. The candidate must report translation
of every requested operation. Medians below use 60 warm samples per
engine per loop with alternating order and the Snow Leopard VM off.

| Loop | Intel-117 ms | Intel-118 ms | Throughput ratio |
| --- | ---: | ---: | ---: |
| Broadcast | 1.907 | 0.725 | 2.63× |
| Transpose | 3.550 | 1.208 | 2.94× |
| Mixed shuffles | 3.517 | 1.767 | 1.99× |

An early build reusing two scratch temporaries scored 0.77× on transpose.
Stable temporaries improved it to 2.91×. Replacing a chain of inserts for
the reversed two-source shuffle with EXT and REV64 improved the mixed
case. Absolute baseline timings varied between runs. Measure the guest
separately before drawing conclusions about frame rate.

## Intel-119 x86 registers, control flow and cache reuse

Build with `PT_SNOW_CORE=1 sh optics/build-pci.sh "$ARCHIVE"` on the
private VM volume. Use the pinned QEMU 10.0.2 archive. Leave
`PT_SNOW_SHUFFLE` unset. Without either switch the builder retains
Intel-117. The 119 engine has four changes.

1. Twelve private scalar and packed add, subtract and multiply helpers
   modify their vector outputs and floating-point state. TCG can keep
   integer globals in callee-saved ARM64 registers across these calls.
   The helpers remain side-effecting. Comparisons that change the guest
   integer flags keep their original declarations.
2. A translation may follow one short forward jump or direct call within
   the page in flat 32-bit or 64-bit code. A matching return can link
   directly after loading the real stack target and updating the stack
   pointer. Modified returns use the indirect exit. Stepping, breakpoints,
   instruction counting and execution logging retain normal boundaries.
3. For supported lazy ALU states, parity needs only the low byte. INC
   and DEC overflow tests compare the result at the operand width.
   Carry and other pending flags remain available to later instructions.
4. Each vCPU can look in an adjacent jump-cache slot on a miss. A second
   translation can occupy the free neighbor without enlarging the cache.
   Both slots share a page bucket and local flush group. Individual block
   retirement checks both slots. This change is engine-wide.

The reuse lifetime is one VM process. Saving raw translated blocks across
boots would also save host addresses, helper references and direct links.
A persistent design would need relocatable code, a translator and CPU
feature fingerprint, guest code-page validation at mapping time and
fresh links after loading. Measure translation cost at startup before
adding that complexity. The collision test measures lookup cost only.

### Reproduction

Set PT_VM_ROOT on the VM volume. BASE and NEW point to the 117 and 119
executables. Use the same firmware directory for both.

```sh
python3 -B test-snow-core.py "$NEW" --baseline "$BASE" --rounds 6
python3 -B test-snow-dispatch.py "$BASE" "$NEW" --rounds 8
python3 -B test-snow-jit.py "$NEW"
```

Median warm loop time in ns per iteration, with alternating engine order.
The first three rows use 30 samples each and the remaining rows use 40.
The loops include harness instructions. Each result measures the combined
engine, so an individual row cannot isolate one patch.

| Guest loop | Intel-117 | Intel-119 | Throughput ratio |
| --- | ---: | ---: | ---: |
| Integer work across SSE arithmetic | 56.493 | 54.843 | 1.03× |
| Short call and return | 5.878 | 4.684 | 1.25× |
| Conditional flags | 14.019 | 12.898 | 1.09× |
| One indirect target | 2.832 | 2.909 | 0.97× |
| Distinct targets | 2.916 | 2.883 | 1.01× |
| Colliding targets | 16.055 | 3.179 | 5.05× |
| Changed physical mapping | 756.916 | 750.406 | 1.01× |

The correctness cases cover redirected 32-bit and 64-bit returns,
stack adjustment, skipped invalid instructions, signed overflow and
carry preservation at four widths. The invalidation test also modifies
code through colliding aliases, including an instruction split over a
page boundary. See [Halo results](GAME-BENCHMARKS.md#intel-119-control-flow-and-cache-reuse).

## Intel-120 four-way lookup experiment

Build Intel-119 with `PT_SNOW_CORE=1`. To add the four-way experiment,
set `PT_SNOW_WAYS=1` as well when running optics/build-pci.sh. These
switches select engine patches at build time.

Keep the fast two jump-cache probes in the existing dispatch helper.
After they miss, check two adjacent entries before looking up the
physical code page. All four slots share one local flush group and page
bucket. An empty slot wins, otherwise a rotating index selects a victim.
This costs 8 KiB per vCPU. No translated pointer moves between slots.
Invalidation checks every slot, and PC-relative translations retain
the existing full flush. Test coverage includes rewriting a function
through the fourth alias and calling it again through all four.

Run `python3 -B test-snow-dispatch.py "$BASE" "$NEW" --rounds 8` on
the uninstrumented Intel-119 and Intel-120 engines. Each row reports the
median of 40 warm samples per engine. The four-target case uses four
virtual addresses for the same guest code with 32 MiB spacing.

| Loop | Intel-119 ns | Intel-120 ns | Throughput ratio |
| --- | ---: | ---: | ---: |
| Single | 2.873 | 2.907 | 0.99× |
| Distinct | 2.874 | 2.877 | 1.00× |
| Two colliding targets | 3.199 | 3.077 | 1.04× |
| Four colliding targets | 14.073 | 4.605 | 3.06× |
| Remapping | 760.092 | 750.244 | 1.01× |

### Guest sampling

Set `PT_GUEST_PROFILE=1` at build time and again during a game capture
to collect cpu.tsv. Reserve that engine for diagnosis. The extra
counters run even with sampling disabled. Use a fresh capture folder
and a dedicated test VM with one host thread per vCPU. The sampler
starts after detecting a nonempty scanout.tsv and stops at end.log or
ten minutes. Each callback reads the state of its own virtual CPU.
The raw trace includes guest instruction and address-space identifiers.
Keep it private. The report assigns local numbers to user address spaces.

The wall timer requests samples about every 3–5 ms. The display and CPU
start times can differ by one poll plus scheduling delay. The trace
records callback lag and cumulative host thread CPU time. Interrupts
and block exits bias the sampled PCs. Kernel idle loops can dominate
sample counts while consuming little CPU time. The translation timer
measures elapsed time in the main loop's code generator. It excludes
other ways of entering the translator. REP bytes count successful
batches of MOVS and STOS, including both copies and fills. Misses count
fallbacks to the physical translation table. They include compulsory
lookups. Compare with the preceding window of equal duration. Neither
byte nor lookup counts establish the time spent doing that work.

## Intel-121 REP retry spacing

The private Intel-119 CPU engine attempts a RAM batch after an ordinary
MOVS or STOS iteration. When the batch cannot proceed, 119 can retry
after every element. The Intel-121 translator keeps a count threshold
local to that REP loop. After a probe, the count must drop by 16 before
the next probe. Successful batches usually meet that condition at once.
On failure the original translated loop handles the intervening elements.
The batch routine, access widths, ordering, first and final iterations,
interrupt limit and fault behavior are unchanged. The threshold is
initialized before the zero-count branch so even a constant zero count
translates without an undefined temporary. It never crosses a TB exit.

Build with `PT_SNOW_CORE=1 PT_SNOW_MEMORY=1` and leave the four-way,
shuffle and profile options off. Run with `PT_SNOW_JIT=1`. Compare using
`python3 -B test-snow-core.py CANDIDATE --baseline BASELINE --memory --rounds 4`.
Both engines use the Snow JIT for timings. Each case also checks the
reported guest state against ordinary TCG. The JIT suite separately
checks destination bytes, overlap through a second virtual mapping,
retry boundaries, page splits, direction, 32-bit wrap and zero counts.

Each row gives median ns per 16 KiB iteration over 20 warm samples
per engine. The four rounds alternate order and each sample executes
1,024 iterations. These measure repeated accesses to the same buffers.

| Case | Intel-119 | Intel-121 | Throughput ratio |
| --- | ---: | ---: | ---: |
| MOVSB | 5515 | 5492 | 1.00× |
| STOSB | 4390 | 4289 | 1.02× |
| MOVSD | 1381 | 1402 | 0.99× |
| STOSD | 1118 | 1141 | 0.98× |
| MOVSQ | 703 | 713 | 0.99× |
| STOSQ | 616 | 593 | 1.04× |
| Unaligned MOVSD | 22182 | 17288 | 1.28× |
| Unaligned STOSD | 14471 | 11195 | 1.29× |
| Reverse MOVSD | 23763 | 18766 | 1.27× |
| Reverse STOSD | 13705 | 10652 | 1.29× |

### Reading the extended profile

The optional profiler records successful copies and fills separately
from calls that do no work. A partial batch counts as successful.
Each timer includes clock overhead and possible host descheduling.
Summing elapsed microseconds across vCPUs can count simultaneous work.
The timers exclude the translated fallback iterations between calls.
Narrow bytes use elements under eight bytes. Pair bytes are the subset
with matching source and destination offsets modulo eight, plus narrow
fills. These are alignment counts only and do not establish that wider
accesses would be safe. The parser still accepts the original 12 columns.

The busy PC and page lists filter out halted samples and intervals with
less than 80% host thread CPU occupancy. Keep the regular lists for
comparison. Each hit identifies only the endpoint of a sampled interval.
The [Halo comparison](GAME-BENCHMARKS.md#intel-121-rep-retry-spacing)
uses separate unprofiled engines for the performance decision.

## Intel-122 full-width dividends in 32-bit code

The Intel-121 trace repeatedly sampled the 32-bit application at
0xcae64 and 0x2ad95d during the three long transitions. These addresses
fall in the installed Halo i386 executable's text section. Matching
the CALL destinations to its Mach-O indirect symbol table showed a
call to mach_absolute_time in the second routine. The first uses
that routine and calls the compiler's signed 64-bit division library
routine __divdi3. A separate hotspot at 0x70fc7 polls a byte in a
short loop. No game addresses, instructions or patches are used by
the emulator. No guest clock, delay, synchronization or audio behavior
was changed.

The optional Intel-119 diagnostic engine now counts user-mode RDTSC
reads and unsigned 32-bit DIV helper calls with nonzero divisors. The
wide count is the subset with nonzero EDX. The counters cover every
guest process and can include overflow attempts. They exclude inlined
divisions. Use PT_SNOW_CORE=1 and PT_GUEST_PROFILE=1 with both DIV
experiments disabled for diagnosis. Keep the profiler out of timed
builds. The report reader also accepts both older trace layouts.

### Translation

Build with PT_SNOW_CORE=1 and PT_SNOW_DIV32=1. Use PT_SNOW_JIT=1
at launch. Leave PT_SNOW_DIV off. The 64-bit DIVQ experiment is
independent. The base engine is Intel-119 without four-way lookup,
REP retry spacing or extra vector shuffles.

For an unsigned numerator H × 2³² + L and a divisor D, the quotient
fits in 32 bits exactly when H < D. That comparison also excludes
zero divisors. Form the full numerator in one 64-bit temporary,
divide it by the zero-extended divisor and keep the remainder
N − Q × D. Both results fit in 32 bits. Reading all operands before
writing EAX or EDX handles register aliases. Cases failing the check
go through the existing exception path. A test IDT handler verifies
the saved fault address on divide by zero and quotient overflow.

Run `python3 -B test-snow-core.py CANDIDATE --baseline BASELINE --division --rounds 8`.
Each of the two trials alternated engine order and measured the
median of 40 warm samples per engine, with one million iterations
per sample. The low loop sets EDX to zero. The wide loop sets EDX
to 999 with a divisor of 1000. The two-stage loop carries the first
remainder into the second division.

| Loop | Trial 1 ns, 119 → 122 | Trial 2 ns, 119 → 122 |
| --- | ---: | ---: |
| Low | 2.202 → 2.713 | 2.146 → 2.157 |
| Wide | 5.200 → 3.732 | 5.148 → 3.687 |
| Two-stage | 8.119 → 5.014 | 8.087 → 4.969 |

Wide throughput improved about 1.39× and two-stage throughput about
1.62×. The low case ranged from slower to essentially even. A second
implementation using explicit shifts and ORs took 4.384 ns wide and
5.463 ns two-stage, so Intel-122 uses the original concatenation.
See the [game measurements](GAME-BENCHMARKS.md#intel-122-clock-reads-and-division)
for the limits of these results.

## Intel-123 scalar single precision

Build with PT_SNOW_CORE=1 and PT_SNOW_SCALAR=1 on Intel-119. Leave
PT_SNOW_DIV32 off. The scalar ADDSS, SUBSS and MULSS helpers now
accept either sign of zero under the packed single-precision bounds.
Raw bit classification avoids a floating-point comparison on signaling
NaNs. The rounding and sticky flag checks still apply. Test with
`python3 -B test-snow-jit.py CANDIDATE --fp-only` and
`python3 -B test-snow-core.py CANDIDATE --scalar --baseline BASELINE --rounds 8`.

| Loop | Intel-119 ns | Intel-123 ns | Throughput ratio |
| --- | ---: | ---: | ---: |
| Moves | 12.134 | 11.986 | 1.012× |
| Indexed | 13.106 | 12.959 | 1.011× |
| Memory operand | 20.420 | 19.945 | 1.024× |
| Cancellation | 17.994 | 14.475 | 1.243× |

These are medians over 40 warm samples per engine with alternating
order. The cancellation loop repeatedly produces zero. A separate
six-round trial with only MOVSS load/store changes gave ratios of
0.998×, 1.051×, 0.974× and 0.986× respectively. Adding those changes
to the scalar optimization gave 0.999×, 1.014×, 1.012× and 1.245×.
Intel-123 keeps only the scalar change. These loops measure CPU work
and cannot predict game FPS.

## Intel-124 vector chains and memory experiment

Build the private engine with `PT_SNOW_CORE=1 PT_SNOW_SCALAR=1 PT_SNOW_NATIVE=1`.
Use `PT_PRODUCT_SNOW_EXPERIMENTAL=1` with `PT_PRODUCT_SNOW_ENGINE` for
the separate test app. The installed shared Metal desktop enables
PT_SNOW_NEON, PT_SNOW_CHAIN, PT_SNOW_POSTED and PT_SNOW_GPU_SCAN.
The installer and standard video retain their previous paths.

The ARM64 backend emits instructions for legacy MOVSS register merges,
selected SHUFPS patterns, PACKSSWB and PMULUDQ. TCG still decodes the
x86 instructions, checks exceptions and allocates registers. The chain
tracks up to 16 XMM values in vector temporaries across adjacent eligible
register operations. Each instruction stores its architectural result.
Memory, helpers, control flow and intervening operations end reuse.
This avoids redundant loads while leaving recovery at each instruction
boundary intact. It does not reserve a physical NEON register permanently.

Use `PT_SNOW_NEON=1 PT_SNOW_CHAIN=1 python3 -B test-snow-core.py CANDIDATE --vector --baseline BASELINE --rounds 4`
with Intel-123 as the baseline. Toggle the two flags independently.
Each loop repeats three groups of three instructions per iteration.
The table gives median throughput ratios from alternating order runs,
five warm samples per round, 500,000 iterations each.

| Loop | New instructions only | Reuse only | Both | Paired ns with both |
| --- | ---: | ---: | ---: | ---: |
| Lane merge | 0.788× | 0.984× | 1.179× | 6.497 → 5.513 |
| Packed integer | 0.955× | 1.009× | 2.188× | 16.237 → 7.421 |
| Unpack and shuffle | 0.996× | 1.576× | 1.572× | 16.469 → 10.476 |

The isolated instruction changes slowed two loops on their own. Reuse
makes a substantial difference when a result immediately feeds the next
operation. These measurements do not establish a speedup for a whole game.

### 4 KiB shadow mappings on Apple Silicon

The standalone [probe](jit/hvf-pages.c) uses the same ARM stage-one
granule and TLB invalidation sequence as Epicycle's HVF path. Run on
an Apple Silicon Mac from this directory with a temporary output path.

```sh
work=$(mktemp -d)
clang -O2 -Wall -Wextra -Werror -framework Hypervisor jit/hvf-pages.c -o "$work/hvf-pages"
codesign -s - --entitlements ../../epicycle/hv.entitlements "$work/hvf-pages"
"$work/hvf-pages"
```

One stopped vCPU, three synthetic 16 KiB regions, no guest disk. The
test passed a writable alias, a read-only alias with the expected fault
address and syndrome, an unmapped page and a break-before-make remap
inside a host page. The neighboring mapping retained its contents.
Only simple present user PTEs within synthetic RAM are accepted. The
probe runs ARM loads and stores and measures no performance. Snow still
uses software translation. Before integrating, check page-table writes,
CR3 changes, accessed and dirty bits, inter-CPU invalidation, fault
recovery, MMIO fallback and x86 ordering against a software oracle.

## Intel-125 REP direction and hardware fault recovery

Use the Intel-124 engine build flags and add `PT_SNOW_STRINGS=1`
at runtime (included in the private experimental launcher). On each
eligible MOVS/STOS iteration the generated code now skips the helper
when either active index is unaligned. The stride cannot change the
alignment. The normal faultable x86 translator handles such operations.
The helper batches naturally aligned reverse copies and fills, stopping
at either page boundary and the original interrupt limit. Each element
keeps acquire/release ordering. It checks both translations again after
a page boundary, including a wrap through zero.

Run `PT_SNOW_NEON=1 PT_SNOW_CHAIN=1 PT_SNOW_STRINGS=1 python3 -B test-snow-core.py CANDIDATE --memory --baseline CONTROL --rounds 3`.
Each sample covers 1,024 iterations of 16 KiB. Results below are median
nanoseconds per 16 KiB in alternating order against Intel-124.

| Operation | Intel-124 | Intel-125 | Throughput |
| --- | ---: | ---: | ---: |
| Aligned forward MOVSD | 1194.7 | 1193.3 | 1.001× |
| Aligned forward STOSD | 987.7 | 991.4 | 0.996× |
| Unaligned forward MOVSD | 18910.0 | 14762.3 | 1.281× |
| Unaligned forward STOSD | 11999.9 | 8153.6 | 1.472× |
| Aligned reverse MOVSD | 18672.9 | 1229.3 | 15.190× |
| Aligned reverse STOSD | 11541.2 | 1024.7 | 11.263× |

A full barrier per word regressed all four targeted loops. Separate
load and store barriers still regressed unaligned traffic. A shared
direction check inside the per-element loop cost about a quarter of
ordinary forward throughput. The final version isolates the reverse
path. Differential tests include aliased RAM one byte or one word apart,
split words, 32-bit address wrap, reverse propagation, direction changes
and the 65,536-element interrupt boundary.

### Translated copy under Hypervisor.framework

The hardware test now feeds a bounded x86-64 loop into Ptolemy's
standalone [translator](jit/translate.c). Enable the test entry point
only in the [probe](jit/hvf-pages.c). From this directory run

```sh
work=$(mktemp -d)
clang -O2 -Wall -Wextra -Werror -DPT_HVF_TEST -framework Hypervisor \
    jit/hvf-pages.c jit/hvf-link.c jit/hvf-watch.c jit/translate.c jit/x86-mmu.c jit/x86-interp.c -o "$work/hvf-pages"
codesign -s - --entitlements ../../epicycle/hv.entitlements "$work/hvf-pages"
"$work/hvf-pages"
```

ARM loads and stores address a three-page synthetic data window with
an unmapped guard before the register state. A side table maps a faulting
ARM instruction to the source x86 byte offset. The 1,024-word loop faults
on the store at x86 offset 2 after 512 words. The host changes a committed
word and the just-loaded input, maps the missing page, invalidates the
TLB and resumes at the ARM store with saved flags. Sentinels confirm
that neither the previous writes nor the completed load replayed.
Further checks reject stores aimed at state, trap a split word before
either half changes and identify a revoked load at x86 offset zero.

This test uses one hardware vCPU and synthetic RAM. No Snow page tables
or game data are mapped. It does not implement x86 page walks, MMIO,
dirty tracking, multiprocessor shootdowns or automatic fallback for
unaligned operations. It contributes no FPS to the app.

## Isolated clock and division loops

Run from this directory with the private engines in the optics workspace.

```sh
o=../../../VM-Tests/work/optics
PT_SNOW_STRINGS=1 PT_SNOW_NEON=1 PT_SNOW_CHAIN=1 \
  python3 -B test-snow-core.py "$o/qemu-fast125" --baseline "$o/qemu-jit124" --clock --rounds 4
```

| Median ns per iteration | Intel-124 | Intel-125 |
| --- | ---: | ---: |
| RDTSC and monotonicity check | 22.319 | 22.805 |
| Same with two DIV32 and quotient assembly | 28.868 | 30.136 |

Each of four alternating rounds supplies five warm samples of 500,000
iterations per engine and loop. The check uses the final pass from each
boot and verifies the backward-read counter, last timestamp or its
quotient and remainder after division by one million, loop completion,
XMM state and test RAM. This is a synthetic single-vCPU privileged
loop. It measures the extra work of splitting the clock value and
reassembling the quotient alongside the divisions. A deadline-driven
guest can execute more iterations in the same time, so these costs
cannot predict an FPS gain. [Raw results](../../../VM-Tests/evidence/clock126/bench.txt).

## Native x86 demand paging

Run `sh test-jit.sh --native` on Apple Silicon. The native target and
`PT_JIT_CPU=apple-m1` both passed on the same host. The separate
[walker tests](jit/test-x86-mmu.c) also passed with AddressSanitizer
and UndefinedBehaviorSanitizer. No guest disk, firmware or QEMU process
is involved. The standard Intel Python suite passed 112 tests.

The [walker](jit/x86-mmu.c) models four-level long-mode paging with a
36-bit physical address, write protection and execute disable enabled.
It combines user, write and execute permissions across levels. It accepts
4 KiB and 2 MiB leaves and tracks accessed and dirty bits on successful
walks. See [Intel SDM volume 3A, sections 4.7 and 4.8](https://kib.kiev.ua/x86docs/Intel/SDMs/253668-051.pdf#page=123)
for the page-fault error bits and accessed and dirty flags. Faulting
walks leave all entries untouched in this implementation. Special cache
attributes, 1 GiB mappings and physical accesses outside RAM return an
explicit fallback status. There is no MMIO implementation here.

The [HVF fixture](jit/hvf-pages.c) uses a single immutable x86 code
page, three data pages and two roots. The x86 tables stay outside
the hardware vCPU's physical map. The translated data window has a
guard before the saved registers. Its ARM mappings are never executable.

| Check | Observed |
| --- | --- |
| First copy | Two mappings filled, then missing user store at x86 byte 2 after 512 words, error 6 |
| Read-only repair | Error 7 on the same store, no write or dirty bit |
| Writable repair | One refill, first 512 words and the interrupted load were preserved |
| Second 4 KiB copy | 1,024 loads and 1,024 stores, zero mapping refills |
| First store to a clean writable page | One permission fault and dirty-bit promotion |
| Switch roots and return | Old write access revoked, reads used the correct backing in both roots |

The test flushes all three shadow entries on a root change with the
only vCPU stopped. It checks the code page before reusing the block.
It does not monitor guest table writes, synchronize multiple vCPUs,
implement x86 memory ordering or handle a general guest exception.
The test measures correctness and refill counts. The shipping path
and Halo frame rate are unchanged by this experiment.

## Native x86 interpreter handoff

Run `sh test-jit.sh --native` from this directory. Both the local
compiler target and `PT_JIT_CPU=apple-m1` passed on one Apple Silicon
host. The interpreter tests also passed with AddressSanitizer and
UndefinedBehaviorSanitizer. The existing JIT cache tests and 112 Intel
Python tests passed separately.

The [reference interpreter](jit/x86-interp.c) handles a small long-mode
user subset. It supports 32-bit and 64-bit MOV between registers and
memory addressed by a single base register, register ADD and SUB with
a register or signed byte immediate, and short conditional jumps. It fetches bytes
as needed through the x86 walker. Unsupported encodings stop at the
original RIP. The [operand resolver](jit/x86-mmu.c) checks both pages
before updating the data mappings' accessed and dirty bits or copying
bytes. The [software tests](jit/test-x86-interp.c) cover all ten split
positions across both widths with noncontiguous physical backing.

The [hardware test](jit/hvf-pages.c) traps unaligned accesses in the
translated copy loop. The translator marks only simple MOV sites in a
straight-line MOV/NOP prefix where the continuation needs no host flags.
The live guest registers come from the vCPU, and the remaining integer
registers come from the entry frame. The first iteration uses entry
RFLAGS. Subsequent iterations reconstruct the arithmetic flags of
`SUB RCX,1` from the remaining count. The host bounds check has already
overwritten ARM condition flags at the fault.

* A stride of six produced a misaligned load and split store in the
  middle iteration. Both recovered frames matched the interpreter. A
  missing page and then a read-only mapping returned errors 6 and 7 at
  address 0x8000 with RIP still at 0x9002. After permission repair,
  changing the source and an earlier destination exposed any replay.
  All 16 final GPRs and all 12 KiB of data matched the interpreted run.
* Four strides and 16 source/destination alignment combinations each
  copied nine words. Across those 64 cases, 864 unaligned operations
  used the interpreter and 288 aligned operations ran directly. The
  three warm data mappings needed zero refills. Every case matched the
  reference registers and memory.

These are correctness checks. Every interpreted access still exits the
hardware vCPU. The fixture assumes immutable code, one stopped CPU,
ordinary RAM and a known loop. It does not implement general exception
delivery, Windows or Mac application execution, or guest kernel boot.

## Native x86 direct links

Run `sh test-jit.sh --native` or `PT_JIT_CPU=apple-m1 sh test-jit.sh --native`.
Both targets ran on the same Apple Silicon Mac. The Python suite passed
112 tests, the existing JIT cache checks passed, and the software walker
and interpreter passed with address and undefined behavior sanitizers.

The [translator](jit/translate.c) compiles a straight register block
and a counted loop separately. It requires a register ADD or SUB in
the first block and validates the split and loop back edge before
publishing a branch past the second block's four paired loads. Eight
guest integer registers stay live. W11 retains the low result for
parity, W16 retains the operand XOR for auxiliary carry, and X17 saves
NZCV with ARM carry inverted relative to x86 carry. These values allow
recovery at an initial MOV even if the address check changed NZCV or
a load replaced an arithmetic operand. Later iterations instead use
the flags of the loop counter subtraction.

The [hardware fixture](jit/hvf-pages.c) compared 1,600 cases against
the integer interpreter. All 16 short conditional jumps went both
ways. The 3,680 recovered frames matched at the load and store exits.
Final general registers and 12 KiB of data also matched. A separate
aligned write to a read-only mapping returned a user protection fault
at 0x8004. Both original arithmetic operands had changed. The retry
preserved the earlier load, set the dirty bit and took the carry branch.

### Warm pair timing

The control saves eight integer registers in four paired stores and
reloads them in the successor. Both variants branch directly, retain
the same flag bookkeeping and run on warm, aligned mappings. A small
ARM loop calls the pair 500,000 times per vCPU entry and checks the
accumulated result on return. Discard the first pair of samples, then
alternate order for 11 measured pairs and take each median.

| Compiler target on this Mac | Save and reload | Keep registers live | Ratio |
| --- | ---: | ---: | ---: |
| Native | 3.100 ns/call | 1.727 ns/call | 1.795× |
| Apple M1 baseline | 3.059 ns/call | 1.722 ns/call | 1.777× |

These timings include the call loop and exclude compilation. They
measure one synthetic pair on a single vCPU with immutable code. Both
variants run entirely inside the native experiment. No QEMU comparison,
Snow Leopard boot or game benchmark was part of this measurement.

## Native link invalidation

Run `sh test-jit.sh --native` from this directory. The [cache](jit/hvf-link.c)
owns one fixed ARM output slot per linked pair. At dispatch it walks the
x86 executable mappings and checks the page-table root, physical backing
and exact source bytes. The source may span two noncontiguous pages.
Unrelated bytes on either page do not force retranslation. If either
block changes, the whole pair is replaced. Old ARM instructions become
breakpoint traps and the old fault map is cleared before publishing the
replacement. Writable executable mappings and unsupported translations
stop dispatch.

The [hardware tests](jit/hvf-pages.c) ran the edited pair after changing
the predecessor, writing the successor through an alias, remapping each
page and switching between two roots. Results matched the interpreter.
The tests also jumped to a retired entry after execute permission loss,
a missing page, writable code and an invalid opcode. All four stopped at
the retirement trap.

An interrupted MOV carries the slot and generation of its ARM return PC.
The interpreter checks them before and after the step. A change before
execution requests dispatch at the original RIP. A store that changes
its own pair advances RIP once and requests dispatch there. The fixture
finished the latter case in the interpreter and verified the next native
invocation ran the edited arithmetic. An unrelated neighboring pair kept
its generation.

The [host tests](jit/test-hvf-link.c) cover all 11 page splits of a
12-byte pair, an exact page end, permission loss, retired generations
and a too-small output slot. They passed with AddressSanitizer and
UndefinedBehaviorSanitizer. Both compiler targets also passed the
1,600 linked cases and 3,680 frame comparisons on one Mac. The JIT
cache suite and 112 Intel Python tests passed.

| Compiler target | Unchanged lookup | Edit and rebuild | Warm pair execution |
| --- | ---: | ---: | ---: |
| Native | 14.36 ns | 508.31 ns | 1.874 ns |
| Apple M1 baseline | 10.90 ns | 407.96 ns | 1.910 ns |

Host timings are medians of 11 batches of 20,000 single-page lookups.
The edit case alternates ADD and SUB on every lookup. Warm execution
uses the earlier in-vCPU loop, with one check before the batch. The
lookup cost is separate from the execution figure. These small tests
do not measure whole-guest or Halo performance.

Validation at host dispatch and interpreter boundaries alone misses
changes during a continuously running chain. The next test exercises
that case with guest writes.

## Native write tracking

Run `sh test-jit.sh --native` in this directory. The [write watch](jit/hvf-watch.c)
records the physical code and table pages from the same walks that
validate a pair, including on cache hits. Each 16 KiB stage-2 granule
is protected once. Adjacent granules share a Hypervisor.framework
permission change, but retain separate code and table flags.

The [hardware test](jit/hvf-pages.c) used one vCPU and 64 KiB of synthetic
guest RAM. One full check established the watch for 1,024 dispatches
with zero write traps. Each dispatch checked the link, generation,
RAM and CR3. Three deliberately targeted stores then trapped before
changing memory. The host recovered the faulting PC and registers,
dropped protection, and used the existing full checks around one
interpreter step. The test compared the post-store frame, final
registers and RAM against an independent interpreter run.

* A nearby write preserved the generation and resumed the ARM suffix.
* A writable alias changed ADD to SUB. The stale pair was retired and
  the new pair produced 9 from 10 and 1.
* A page-table store redirected execution to a different physical page.
  The test cleared the shadow data mappings and protected the new code.
  A single vCPU entry then ran 65,536 SUB calls with the old code page
  serving as writable data. A final full check confirmed the mapping.

| Compiler target on this Mac | Full check | Guarded check | Separate setup and teardown | Combined setup and teardown |
| --- | ---: | ---: | ---: | ---: |
| Native | 10.86 ns | 1.08 ns | 1,485.84 ns | 702.50 ns |
| Apple M1 baseline | 11.79 ns | 1.21 ns | 1,572.09 ns | 784.58 ns |

These are medians of 11 rotated samples after warmup. Each timed sample
measures 20,000 host checks or 100 protection cycles. A cycle includes
a full validation and both permission transitions for two adjacent
granules. The native estimate for recovering that cost is
`702.50 / (10.86 - 1.08)`, about 72 clean host checks per cycle.
This excludes vCPU entry, fault handling and guest work. A loop already
running entirely inside the vCPU incurs no host check per iteration.

The host tests exercised split code, a moved leaf table with unchanged
code, shared granules, stale generations and rollback after protection
failures. The walker and link tests passed AddressSanitizer and
UndefinedBehaviorSanitizer. Both compiler targets passed the hardware
suite. The cache suite and all 112 Intel Python tests passed.

Only the active pair is guarded. Every guest physical page has one
stage-2 backing. Host writes, DMA and other vCPUs would need explicit
coordination. The test handles known MOV exits and uses synthetic
mappings. The shipping Snow Leopard path and Halo timings are unchanged
by this experiment. Next, share watches across pairs, check selective
invalidation against full validation, and measure workloads that write
to unrelated data in protected granules.

## Native shared write protection

The [watch](jit/hvf-watch.c) now protects up to 16 translations in one
operation. The walker records exact physical table slots, including on
cache hits. For aligned 4-byte and 8-byte stores to ordinary RAM, the host
checks the guest write permission, physical destination, accessed bits and
dirty bit before copying any bytes. Other cases need the slow path.
Writes that change only bytes outside executable ranges and their table
entries leave the published code available. A change to a watched table
slot conservatively retires every dependent translation, including when
a different walk might reach identical bytes.

Run `sh test-jit.sh --native`. A hardware test issued 256 neighboring
stores on a protected page. One further store changed a sibling pair
through a writable alias. Fifteen pairs remained executable. Only the
edited pair needed recompilation. The host tests compared 6,144 decisions
with full validation, including split pages, duplicate virtual mappings,
partial edits and a leaf remap. All agreed, with 1,408 retirements.

| Compiler target | 16 separate watches | One shared watch |
| --- | ---: | ---: |
| Native | 12,468.75 ns | 1,089.84 ns |
| Apple M1 baseline | 12,079.44 ns | 1,078.12 ns |

Each number includes setup and teardown of all 16 pairs on a shared
code page. Medians cover 11 alternating samples of 32 batches after
warmup on one Mac. The timing excludes guest execution. Code generation
and tracked guest writes still require the vCPU to be stopped. The
experiment does not coordinate independent writers or DMA.

## Native SSE2 renderer

[Build and controls](README.md#ptolemy-native-132). The app translates
four embedded regions from [mandelbrot.asm](jit/mandelbrot.asm), checks
the 256 × 160 reference digest before presenting the first frame and
shares one write watch across all four. One region computes only the
hash. The other three include an x86 pixel store. The native UI receives
iteration counts, applies a palette and scales the bitmap.

The [scalar translator](jit/hvf-sse.c) keeps integer and floating-point
values in ARM registers across nested branches. It folds a register
move and scalar operation into a three-register operation when no branch
enters the second instruction. It hoists five read-only double constants
out of the loops and rounds each arithmetic operation separately. Every
back edge consumes a budget. Every output store checks bounds. This ABI
assumes trusted, self-contained kernels, observable low XMM lanes only,
nearest-even rounding, and no guest exception delivery. Constants and
the output buffer have dedicated mappings. General applications need
mapped operands, full live state and x86 floating-point exception semantics.

### Reproduction

Run the private emulator comparison from this directory. The script
assembles a separate one-MiB bare-metal test image without using a Snow disk.
The comparison requires NASM, the UTM firmware directory and a private
engine with the Snow JIT and idle switches.

```sh
app="../../../VM-Tests/work/optics/Ptolemy Native 132.app"
"$app/Contents/MacOS/PtolemyNative" --test
python3 -B compare-native.py "$app" ../../../VM-Tests/work/optics/qemu-jit124 --pairs 12
```

[Raw samples](NATIVE-132-SAMPLES.csv) cover 12 pairs in alternating order.
Both paths executed the same 159 x86 instruction bytes and returned
`0d8cfcb1`. Each pass discards a warmup and takes the median of five
measurements. The median of the 12 pass medians was **1.4442 ms native
versus 9.6919 ms for qemu-jit124**, a 6.71× ratio. Native won all 12
pairs. Two earlier six-pair runs gave 9.41× and 6.59×. QEMU timings
varied substantially. The native timer surrounds the vCPU run and the
QEMU timer uses host receipt of guest port markers. Both exclude setup
and both measure only the hash kernel. This comparison cannot predict
Snow Leopard responsiveness, graphics performance or Halo frame rates.

### Frame verification

The test compares every pixel with a separately compiled C reference at
the initial view and at 125× zoom. It also checks a short output buffer
and an exhausted budget. The native build produced the following medians
of 11 full-resolution renders at the initial view.

| Guest pixel grid | Hash | Translated execution |
| --- | --- | ---: |
| 256 × 160 | 0d8cfcb1 | 1.4727 ms |
| 1024 × 640 | 54e7e468 | 22.5131 ms |
| 1920 × 1080 | 675cc3e9 | 60.9025 ms |

These figures exclude palette conversion, AppKit and display time.
During interaction the app uses a 256 × 160 preview with the selected
view's coordinate span, then requests full resolution after 85 ms of
quiet. The offscreen window test exercised zoom, reset and switching to
1080p. Physical pointer feel and visible frame pacing need a desktop test.

## Intel-134 Snow Leopard scalar SSE2

The [native SSE2 emitter](jit/pt-scalar.h) now generates the same ARM64
FADD, FSUB and FMUL instructions for the standalone renderer and an
installed Snow Leopard VM. The [private patch](optics/snow-region.patch)
keeps the existing QEMU decoder, MMU, device model and translation cache.
This is a hybrid boot. The standalone engine still needs privileged x86
execution and machine integration.

The [guard](jit/pt-region.h) runs after operand decoding and faultable
loads. It only accepts legacy ADDSD, SUBSD and MULSD with nearest-even
rounding, sticky inexact, and normal exponents from −510 through 510.
Other inputs use the original helper. The first candidate rewrote a full
XMM and slowed the scalar loops. Intel-134 stores just the result double
and leaves single precision on the earlier optimized helper. The Intel-125
reverse string experiment stays off in the app.

Use the Intel-124 build flags and set `PT_SNOW_INLINE_SD=1` alongside
`PT_SNOW_JIT=1`. The experimental launcher selects this combination on
the shared installed Metal desktop. The optional `PT_SNOW_AUDIT=1`
[reference check](jit/pt-region-audit.h) is for offline test copies.
A mismatch aborts that test process. The launcher leaves auditing off.

```sh
PT_SNOW_NEON=1 PT_SNOW_CHAIN=1 PT_SNOW_INLINE_SD=1 PT_SNOW_AUDIT=1 \
    python3 -B test-snow-jit.py "$o/qemu-jit134"
python3 -B test-snow-jit.py "$o/qemu-jit134" --inline-sd --rounds 8
```

Two runs with the packaged engine alternated eight pairs each. The
300,000-iteration dependent loop took 6.267 and 6.476 ms with the previous
helper and 2.231 and 2.242 ms inline. Both outputs matched stock TCG.
This measures twelve scalar arithmetic instructions per iteration.
Game FPS and desktop latency still need separate measurements.

Both [Snow Leopard boots](../../../VM-Tests/evidence/snow134/README.md)
reached Finder and shut down cleanly. The audited run checked at least
4,194,304 results across four vCPU threads. The second run used the
normal settings for the CPU. See the [test steps](../../../VM-Tests/work/optics/TEST-134.md).

## Native 135 Snow Leopard kernel

The [standalone runner](jit/xnu-run.c) links only libSystem on arm64.
The test reads the local universal mach_kernel and Extensions.mkext,
selects the x86_64 slices and supplies boot arguments, a device tree,
a memory map and ACPI tables directly. It bypasses boot.efi. XNU
decompresses and links the extension code itself. The runner observes
symbol addresses and console characters without redirecting guest calls.

The [packaged test](../../../VM-Tests/evidence/native135/check.txt)
reached the following points on Darwin 10.0.0 RELEASE_X86_64.

| Guest event | Steps before entry |
| --- | ---: |
| 64-bit vstart | 32 |
| Kernel context load | 6,177,472 |
| Read mkext archive | 7,820,977 |
| First observed vm_fault | 154,884,623 |
| Local timer interrupt handler | 409,386,481 |
| First instruction in the extension address range | 432,688,876 |

The checkpoint passed after 432,688,877 steps with 314 page faults,
three timer interrupts and 417 writes to CR3. Steps count single
instructions, individual REP elements and interrupt or fault entries.
The virtual clock uses deterministic ticks. These numbers do not
predict interactive performance or game frame rates.

The [synthetic suite](jit/test-x86-system.c) covers protected-mode
handoff, addressing, cross-page fetch, restartable stores, trap frames,
APIC, ACPI timer reads, virtual CPU identification and malformed images.
Run `sh test-jit.sh --native` for the broader CPU regressions.
The [local logs](../../../VM-Tests/evidence/native135/tests.txt)
also include both Apple Silicon compilation targets and the Python suite.

The interpreter implements a ring-zero bootstrap subset with a single
CPU, a flat GDT model, four-level paging, same-privilege interrupt gates,
a local timer, an IOAPIC and an HPET with one-shot comparators. Its FPU state
supports initialization only. The existing ARM64 translator is separate.
The runtime has no guest disk, PCI devices, window, user-mode execution or
accelerated graphics. Keep the desktop app available until those exist.

### Continuing past the checkpoint

In the [extended cold run](../../../VM-Tests/evidence/native135/trace.txt),
AppleACPICPU recognized processor zero. XNU entered `bsd_init` at
step 1,435,085,022. Guest output reported successful MAC framework
initialization, IOAPIC vectors 64 through 87 and the ACPI S0 state.
The CPU exposes a hypervisor identification leaf so the guest selects
its virtual power-management path. The firmware tables describe one
processor, the two interrupt controllers and the PM timer.

The monitor tracks the physical cache line, including writes through
other virtual aliases. With one CPU and no DMA, a timed MWAIT can
advance to the next timer deadline. A masked interrupt may wake
the processor when requested. Delivery still waits for IF and the
instruction following STI. The [unit tests](jit/test-x86-system.c)
cover an alias store, masked wake, interrupt delivery and STI/HLT.

The first HPET model exposed the counter and comparators. The Apple
driver [rejected that model](../../../VM-Tests/evidence/native135/before-legacy-hpet.txt)
because it needs legacy replacement mode. Native 135 advertises this
capability and routes the first two timers to IRQs 0 and 8 in that mode. The MADT remaps IRQ 0
to IOAPIC input 2. The DSDT lists the three IRQ resources individually.
The guest accesses the timer block at step 1,472,702,710. The synthetic
tests verify one-shot expiration, IOAPIC delivery, legacy IRQ selection
and interrupt status acknowledgement. The HPET model omits periodic
mode and front-side bus delivery. PCI configuration reads report empty
slots. There is no backing storage attached to the guest.

After the interrupt override, XNU entered machine idle at step
3,070,849,235. The power-management driver reported initialization
complete. The extended run reached its four-billion-step limit at
`0xffffff80002c0a01` after 25,681 interrupts and 25,526 timed waits.
It exited with the budget status (3). No panic or unsupported instruction
was observed through that limit. This does not establish a root mount.
The next integration target is a storage controller and a read-only
test disk, followed by root discovery and user-mode execution.

## Native 136 Snow Leopard desktop

The [independent window](../../../VM-Tests/work/optics/Ptolemy-Native-136-Screen.command)
uses a single Ptolemy system interpreter. There is no TCG handoff at kernel
entry, a page fault, a syscall, a graphics call or a missing instruction.
An unsupported operation stops the CPU. The standalone runner links only
libSystem. AppKit and CoreGraphics present a copy of the guest's linear
framebuffer in the windowed program.

### What ran

The test used the local Darwin 10.0.0 x86_64 kernel and matching mkext,
Snow-Desktop-02 and the private local SMC file. AHCI reads the standalone
QCOW2 through an O_RDONLY descriptor. Guest writes go into a bounded RAM
overlay. The early [root check](../../../VM-Tests/evidence/native136/check.txt)
reached the launchctl spawn request after 4,272,735,512 steps, 93 AHCI
commands and 7,663 sectors read. A step can be a single REP iteration or an
interrupt entry. Step counts are neither clock cycles nor benchmark scores.

The [first development run](../../../VM-Tests/evidence/native136/gui.txt)
and [another boot with EFI display properties](../../../VM-Tests/evidence/native136/efi.txt)
both reached a visible desktop. These used an in-memory development harness
that paused on unsupported instructions, loaded rebuilt Ptolemy CPU code
and retried the same guest PC. This facility is absent from the delivered
programs. The extra EFI properties were unnecessary. The two images below
are direct captures of the 1024×768 guest framebuffer.

[Graphical startup](../../../VM-Tests/evidence/native136/gui.png)
and [verbose startup](../../../VM-Tests/evidence/native136/efi.png)
show the wallpaper, menu bar and Dock. The bounded collector samples
_allproc on the matching kernel to distinguish a spawn request from a
process on the guest process list. An earlier [signed run](../../../VM-Tests/evidence/native136/processes.txt)
showed all five processes before stopping on PMULUDQ. That was insufficient
to claim a visible desktop. Subsequent work included packed arithmetic,
shuffles, comparisons and conversion with guest rounding modes. Some x87
transcendental operations use host double precision. Full x86 FP exception
and special case behavior remains incomplete.

### Timing and tests

A matched 80 million step kernel replay on a smaller unkeyed test boot
took 4.18–4.24 seconds before the scalar fast path and 2.35–2.56 seconds
afterward. CPU state, CR3 and all 256 MiB of guest RAM matched at the end.
This measures one kernel workload. The interpreter remains slow and these
results say nothing about Halo frame rates.

[CPU and device sanitizer runs](../../../VM-Tests/evidence/native136/sanitizers.txt)
include the shared OHCI test, PCI interrupt delivery, split SATA transfers,
volatile writes and a read through the real partition table. The
[regression log](../../../VM-Tests/evidence/native136/regression.txt)
also covers the pre-existing translators. Those translators are separate
from the native Snow Leopard runner.

### Independent desktop verification

The signed [command-line cold boot](../../../VM-Tests/evidence/native136/desktop-final.txt)
passed in 12 minutes 59 seconds on the development host with other tests
running. It used one executable from start to finish. At 22,280,142,849
steps the required processes and color screen were present. The USB
keyboard, mouse and absolute tablet each reported configuration 1.
The disk handled 4,000 commands with zero failures. The ACPI power plug-in
reported a missing _CST and the OHCI driver warned about sleep support.
An IOHID client also logged a mapping privilege warning. These did not
block desktop startup. Sleep and wake have not been validated.

The [hidden input test](../../../VM-Tests/evidence/native136/hidden-input.txt)
ran in a single process with no CPU changes during boot. Its test harness
sent mouse down/up and Escape down/up to the AppKit view. The screen changes
are visible [before input](../../../VM-Tests/evidence/native136/input-0.png),
[with the Apple menu open](../../../VM-Tests/evidence/native136/input-5.png)
and [after Escape](../../../VM-Tests/evidence/native136/input-12.png).
The multiple PASS messages are samples from one boot.

A separate [development run with USB](../../../VM-Tests/evidence/native136/finder.txt)
tested the [File menu](../../../VM-Tests/evidence/native136/file-menu.png),
[New Finder Window](../../../VM-Tests/evidence/native136/finder-highlight.png),
[folder contents](../../../VM-Tests/evidence/native136/finder.png) and
[dragging the window](../../../VM-Tests/evidence/native136/dragged.png).
It used the in-memory development harness. The first attempt required
implementing the x87 memory-integer add used during window creation.
The signed delivery build includes this change and compensates for the
guest mapping the middle 85% of the tablet range to the screen. A
[resized AppKit test](../../../VM-Tests/evidence/native136/input-view.txt)
checked the corrected coordinates and key release on focus loss.
The developer event injector and reload harness are absent from delivery.

The [final signed viewer](../../../VM-Tests/evidence/native136/screen-final.txt)
passed its own hidden cold boot in 12 minutes 28.79 seconds, including
the final tablet mapping and x87 instruction support. It exited normally
after 22,280,142,849 steps, with all five processes, a color screen,
three configured USB input devices, 4,001 AHCI commands and zero disk
errors. This last check had no test input or runtime CPU updates.

## Native 137 Snow Leopard desktop

The [signed viewer](../../../VM-Tests/work/optics/Ptolemy-Native-137-Screen.command)
and CLI now use the [ARM64 block translator](jit/x86-dbt.c) by default.
The CPU and devices are local to the process. The CLI links only libSystem.
The AppKit viewer presents the same linear framebuffer as Native 136.
[Delivery hashes](../../../VM-Tests/evidence/native137/sha256.txt) identify the tested builds.

### Timings on the development Mac

| Cold boot checkpoint | Reference | ARM64 translation | Speedup | Steps translated |
| --- | ---: | ---: | ---: | ---: |
| Fixed RTC through first spawn | 132.60 s | 22.09 s | 6.00× | 99.29% |
| Signed viewer through Finder and color display | 748.79 s | 197.23 s | 3.80× | 96.76% |

The [paired root check](../../../VM-Tests/evidence/native137/compare.txt)
ran both paths sequentially in the same test executable using the same
read-only disk and initial calendar value. Their traces and full guest RAM
checksums matched at 4,272,999,805 steps, 11,910,412,398 ticks, 1,368 page
faults and 463 interrupts. Both read 7,663 sectors through 93 AHCI commands.
To reproduce, run `sh test-xnu.sh --compare-root "$disk" "$kernel" "$mkext"`.
The [normal root launcher](../../../VM-Tests/evidence/native137/launch.txt)
uses the real startup clock, which can change the instruction count.

The [Native 137 viewer](../../../VM-Tests/evidence/native137/screen.txt)
and the [previous Native 136 viewer](../../../VM-Tests/evidence/native136/screen-final.txt)
both passed at 22,280,142,849 steps. These are separate runs on this machine.
The earlier timing includes the previous MMU cache implementation. Background
work and the RTC varied. Neither measurement predicts game performance.
The test requires Finder, Dock, loginwindow, WindowServer, SystemUIServer
and three consecutive color desktop samples. The viewer also verified pixels
in AppKit. Keyboard, mouse and tablet all configured. There were 4,000 AHCI
commands and zero failures in Native 137. Writes went to the RAM overlay.

### What the translator covers

Of 22.28 billion desktop steps, emitted code ran 21,558,658,334, including
5,613,599,849 in user mode and 6,584,047 in 32-bit compatibility mode.
Steps count each REP element separately and include interrupt entries.
This percentage measures dynamic execution on this boot. Opcode coverage
and time spent in native code are different metrics. Cold code, MMIO, system
operations, x87, floating-point SSE and remaining unsupported translations
use the same Ptolemy CPU's single-step path. A missing CPU implementation
still stops the guest.

The decoder limits each block to one page, 20 instructions and 80 bytes.
It translates on the third visit. Generated code implements integer
arithmetic, addressing, loads, stores, stack operations, conditional moves,
branches and selected packed SSE operations with NEON. Forward REP MOVS
and STOS can run multiple elements with explicit page and event limits.
The emitter writes through the thread-local macOS JIT protection API and
synchronizes the instruction cache before publishing an entry. The 128 MiB
code arena recycled five times during this desktop check.

Dispatch checks fetch permissions and the original guest bytes at each
entry. The data path validates cached page-table entries and exits before
a memory instruction on a miss, split access or device mapping. Ordinary
stores end the block. String loops reject destinations aliasing the code
or any participating page table. Timer, interrupt, trace, USB and presentation
boundaries constrain how far execution can advance.

The [differential suite](jit/test-x86-dbt.c) compared 21,622 cases with
the single-step CPU, including randomized decoder inputs, flags, branches,
memory, strings, stack and vector operations. It also tested code edits,
permission changes, instruction fetch boundaries, fault restart and event
limits. [Two compiler targets and 112 Python tests](../../../VM-Tests/evidence/native137/regression.txt)
passed on this Mac. A [sanitizer build](../../../VM-Tests/evidence/native137/sanitize.txt)
checked the host C code with AddressSanitizer and UndefinedBehaviorSanitizer,
excluding the function type check for generated entries. The
[kernel checkpoint](../../../VM-Tests/evidence/native137/kernel.txt) passed
at 432,688,877 steps with 314 faults and three timer interrupts.

### Input after boot

A separate [hidden test run](../../../VM-Tests/evidence/native137/input.txt)
sent mouse down/up and Escape down/up directly to the AppKit guest view.
The [initial desktop](../../../VM-Tests/evidence/native137/input-0.png),
[open Apple menu](../../../VM-Tests/evidence/native137/input-5.png) and
[desktop after Escape](../../../VM-Tests/evidence/native137/input-14.png)
show the guest responding to both USB devices. This checks event delivery
without measuring interactive latency. The event injector and screenshot
capture were confined to the test executable.

## Native 138 Snow Leopard desktop

[Native 138](../../../VM-Tests/work/optics/Ptolemy-Native-138-Screen.command)
specializes the 16 x86 condition codes in ARM64 for jumps, conditional moves
and SETcc. The translator can also execute indirect calls and jumps, variable
shifts, high-byte extensions, accumulator sign extension, register NOT and
selected arithmetic updates to memory.

Indirect targets are guest addresses. Dispatch rechecks execute permission
and code bytes. Calls validate both the target and the guest stack before
writing the return address. Read-modify-write operations use a validated
dirty, writable RAM mapping and end the block. LOCK operations, split accesses
and MMIO retain their existing single-step paths. A zero masked shift count
preserves flags and the entire destination register.

The [kernel check](../../../VM-Tests/evidence/native138/kernel.txt) passed at
432,688,877 steps with 99.35% translated. The [expanded CPU tests](../../../VM-Tests/evidence/native138/regression.txt)
passed 24,624 differential cases on each of two compiler targets on this Mac,
including invalid targets, protected stacks and memory permissions. All 112
Python tests passed. The [sanitizer run](../../../VM-Tests/evidence/native138/sanitize.txt)
used the same configuration as Native 137. [Signed build hashes](../../../VM-Tests/evidence/native138/sha256.txt)
and the [installed CLI smoke test](../../../VM-Tests/evidence/native138/launch.txt)
are preserved.

In [four interleaved root boots](../../../VM-Tests/evidence/native138/root-pairs.txt),
the signed CLIs ran in order 137, 138, 138, 137. Times were 21.10, 19.03,
19.07 and 21.18 seconds. Native 138 averaged 19.05 seconds versus 21.14
seconds for Native 137, a 9.9% reduction. Other boot tests were active.

The [hidden signed viewer](../../../VM-Tests/evidence/native138/screen.txt)
passed at 22,280,142,849 steps in 161.29 seconds. The previous recorded
Native 137 time was 197.23 seconds. Native coverage rose from 96.76%
to 98.34%. The guest configured all three HID devices. AppKit received
pixels and AHCI completed 3,920 commands with zero failures. These are
single desktop runs with varying background loads. This run did not time
input response or measure graphics performance.

The [fixed-clock comparison](../../../VM-Tests/evidence/native138/compare.txt)
matched the interpreter trace and RAM checksum after 4,272,999,805 steps,
1,368 faults and 463 interrupts. Translation covered 99.71% of this run.
The translated path took 19.86 seconds and the interpreter took 133.33.

## Native 139 Snow Leopard desktop

[Native 139](../../../VM-Tests/work/optics/Ptolemy-Native-139-Screen.command)
keeps conditional fallthrough paths inside a translated block. Each taken
branch returns its guest target and exact retirement count. The dispatcher
still checks original instruction bytes on entry, using fixed-size compares
for spans up to 16 bytes. Overlapping loads stay within the validated span.

A profile of Native 138 through first spawn showed that about 82% of block
successors were on the same guest page. The CPU now reuses that page's
fetch mapping until a possible write, a page change or a return to the outer
loop. That relies on the single CPU owning all device activity during the
slice and on data helpers exiting before any page walk that can change bits.
Calls, ordinary stores and string stores all invalidate reuse.

The [test suite](../../../VM-Tests/evidence/native139/regression.txt)
passed 26,724 CPU comparisons on both compiler targets and 112 Python tests.
New cases cover all 16 branch conditions and 32 flag combinations, deadlines,
faults after branches, page-table changes by a guest store and edits to every
byte in short blocks at a page boundary. A separate
[sanitizer run](../../../VM-Tests/evidence/native139/sanitize.txt) passed.
The [installed CLI](../../../VM-Tests/evidence/native139/launch.txt) also
completed its root check. [Signed build hashes](../../../VM-Tests/evidence/native139/sha256.txt)
identify the tested executables.

The [fixed-clock check](../../../VM-Tests/evidence/native139/compare.txt)
matched the reference trace and RAM checksum through 4,272,999,805 steps.
Translation took 13.40 seconds and the interpreter took 132.23 seconds.
Block dispatches fell from 1.578 billion in Native 138 to 1.169 billion.
[Interleaved launcher timings](../../../VM-Tests/evidence/native139/root-pairs.txt)
averaged 19.17 seconds on 138 and 13.50 seconds on 139 for first spawn.

The [signed hidden viewer](../../../VM-Tests/evidence/native139/screen.txt)
reached Finder with AppKit pixels and all three USB devices configured in
134.89 seconds. Native 138 took 161.29 seconds in its recorded run. Both
passed at 22,280,142,849 steps. Native 139 translated 98.36% and completed
3,921 AHCI commands with zero failures. These are single desktop samples
with other tests running. Input responsiveness and game FPS were unmeasured.

## Native 140 launcher integration

The [signed app](../../../VM-Tests/work/optics/Ptolemy-Native-140.app)
launched its bundled viewer via the same process builder used by the sidebar.
The [hidden desktop check](../../../VM-Tests/evidence/native140/screen.txt)
passed in 131.01 seconds with Finder, Dock, WindowServer, loginwindow,
SystemUIServer, AppKit pixels, three USB devices and 3,944 AHCI commands
without errors. ARM64 coverage was 98.34%. The [bundle inventory](../../../VM-Tests/evidence/native140/bundle.txt)
and [self-test results](../../../VM-Tests/evidence/native140/self.txt)
cover packaging and media routing. The visible launcher was checked with
offscreen snapshots. This test did not click through an interactive session.
