# Snow Leopard game benchmarks

Use one offline boot per capture. Keep the same game version, level,
graphics settings, guest resolution, build, audio and CPU configuration.
Use the same host for PPC and Intel comparisons. Record cold and warm
runs separately. Retain screenshots before drawing speed conclusions.

## Test scenes

| Game | Test | Initial mode |
| --- | --- | --- |
| Halo Universal | Select **Run Time Demo** in the launcher. Use Pixel + Vertex Shaders, FSAA off, medium lens flare, high model detail and USB audio. | 800×600 |
| Quake III Arena | Enable timedemo in the console with `timedemo 1`, then `demo four` with matching game data. Use high quality, trilinear filtering, 32-bit color, maximum texture detail and geometry, sound off. | 1024×768 |
| Doom 3 | Enter `timedemo demo1` in the console. Record the renderer path and graphics preset. | 1024×768 |

For uncapped Halo comparisons, first launch with **Run Time Demo** clear.
In the active player profile, choose **Settings → Video Setup → Framerate
→ No VSync**. Confirm the video test and choose **OK** again on the
profile screen to save. Fresh profiles can start at **30 FPS**. Quit
and reopen Halo to check the saved value before timing. Keep the same
resolution and particle settings for both runs.

Enable **Run Time Demo** on the benchmark copy and read the newest entry
in `~/Documents/Halo/Timedemo.txt` inside Snow Leopard. For the others,
save the console results. Run the game natively on the guest architecture
when measuring x86 performance. A PowerPC binary under Rosetta adds a
second translation layer. Use the same FSAA setting before comparing
against the PPC results in the project README.

## Capture a separate validation run

The development launcher can record the first switch to a selected
full-screen mode and stop on the next mode change. Use a different
desktop resolution. Only the guest raster is captured. The output may
contain anything visible in that mode, including other guest windows.

From this directory use a test copy with the game already installed.
Set PT_TARGET, PT_OSK_FILE and PT_OPTICS_QEMU to the local base image,
existing owner-only test file and private engine. Set PT_VM_ROOT to a
non-startup workspace containing the matching **copy** of the save folder.
The example writes to that copy. The original base is opened read-only.

```sh
export PT_TARGET PT_OSK_FILE PT_OPTICS_QEMU PT_VM_ROOT
PT_WINDOW=1 PT_SNAPSHOT=1 PT_SAVE_CHANGES=1 PT_NETWORK=none PT_AUDIO=1 \
PT_DIRECT_POINTER=1 PT_FRAME_NOTIFY=1 PT_SHARED_SCANOUT=1 PT_NATIVE_CURSOR=1 \
PT_TRACE_X1600=1 PT_RV_BOOT=1 PT_RV_METAL=1 PT_RV_DEGRADED=1 \
PT_SNOW_IDLE=1 PT_SNOW_JIT=1 PT_SNOW_QUIET=1 PT_RAM_MB=4096 PT_CPUS=4 \
PT_RESOLUTION=1600x900 PT_GAME_MODE=800x600 sh boot-snow.sh --installed
```

Launch the game and start the demo in the guest. Quit to the desktop
afterward. Use **Apple → Shut Down** to end the session. The launcher
prints the path to the game capture directory. For a plain timing run
omit PT_GAME_MODE. The recorder is compiled only for validation builds.

## Generate a report

Use the game text file or the relevant console lines on the host.
The parser accepts `halo`, `quake3` or `doom3` and reads the latest score.

```sh
python3 -B game_report.py halo Timedemo.txt --capture /path/to/game.capture > result.json
python3 -B -m unittest test_game_report
```

Omit `--capture` for timing alone. The engine reports game FPS. The host
reports gaps between changed rasters, including loading and pauses, in
the full-screen interval. A repeated image is skipped. The recorder
samples a PNG about every five seconds for up to ten minutes. The
renderer refreshes cumulative counters every 256 draws or when it sees a
new reason. Counts near the interval boundaries are approximate. Rejected
draw percentage cannot measure texture coverage. Check comparable scenes
for missing objects, flat surfaces, and incorrect shading.

Pass `--optics-log` with the matching OPTICS_RATE log to include write-back
costs and, when available, renderer timing. The renderer summary skips
the first rate interval because it can include desktop work. Rate output
can stop before the last scene. Compare its seconds and draw count with
the full capture before interpreting the costs. Command processing and
GPU work can overlap, so adding these times overstates the frame cost.

## Halo Universal results, December 14, 2026

Apple M5 Max, four virtual CPUs, 4 GiB RAM, USB audio, Metal, offline.
The 4,700-frame timedemo ran at 800×600, high texture detail, VSync and
FSAA off, Pixel + Vertex Shaders. The guest returned to 1600×900.

| Build and pass | Seconds | Average FPS | Time below 30 FPS | Rejected draws |
| --- | ---: | ---: | ---: | ---: |
| Intel-103 validation | 140.23 | 33.52 | 41% | 71.32% |
| Intel-104 validation | 161.62 | 29.08 | 52% | 0% |
| Intel-104 same boot, second launch | 140.21 | 33.52 | 45% | No separate capture |

The Intel-104 validation pass executed approximately 1,446,656 draws.
The bridge, trees and canyon surfaces showed detail missing in Intel-103.
The counters cannot verify the contents or shading of every texture.
Some frames were very bright. No frame-matched native reference was available.

The first Intel-104 run spent 20.617 seconds on 32 frames below 5 FPS.
The second spent 3.993 seconds on nine. The report preserves these
figures under `below_5fps` when the guest includes them. The repeat
reused the same process and skipped the first run's raster capture.
This comparison cannot isolate shader compilation or capture overhead.

## Intel-105 and Intel-106 follow-up

Using the same graphics settings and an offline copy of the newer save,
the first Halo launches measured the following. Each repeat relaunched
the game in the same guest without a second raster capture.

| Build | First FPS | Repeat FPS | First time below 5 FPS | First time below 30 FPS | Host gaps over 100 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Intel-104 | 29.08 | 33.52 | 20.617 s | 52% | 54 |
| Intel-105 | 27.81 | 32.92 | 6.644 s | 65% | 33 |
| Intel-106 | 35.74 | 35.83 | 5.491 s | 38% | 25 |

Intel-105 retained Metal libraries and prepared recent pipelines at
startup. Intel-106 also streamlined RV530 command processing. Its first
run recorded approximately 1,449,984 executed draws with zero rejections.
The second run spent 37% of the time below 30 FPS. The changes in host
load and cache history prevent assigning the entire difference to a
single change.

Doom 3 launched its Intel binary with Doom_3.cdr in the virtual optical
drive and reached the CD-key prompt. The intro hit an unsupported RV530
texture route. The local Quake III executables and UT2004 installer are
PowerPC builds. Rosetta was absent from the guest. There are no timedemo
results yet for those games.

## Halo with a 1920×1080 desktop and a 1280×720 game

These are separate offline boots of a private copy of the same
Snow Leopard save. Each Halo Universal timedemo ran 4,700 frames.
All used 4 GiB, USB audio, Pixel + Vertex Shaders, FSAA off, medium
lens flare, high model detail and No VSync. Halo reported high texture
quality with specular, shadows and decals enabled and particles off.

| Engine | Cores | Seconds | Average FPS | Mean frame | Time below 30 FPS | Time below 5 FPS | Rejected draws |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline with 1080p desktop | 4 | 188.13 | 24.98 | 40.03 ms | 70% | 8.522 s | No separate capture |
| Intel-110 engine | 4 | 161.99 | 29.01 | 34.47 ms | 59% | 7.152 s | 0 |
| Alternate SSE helpers, original cache | 4 | 180.80 | 26.00 | 38.47 ms | 69% | 7.189 s | 0 |
| Intel-110 engine | 1 | 200.22 | 23.47 | 42.60 ms | 76% | 8.881 s | 0 |

Intel-110 packages the engine measured in the Intel-108 trial.
It expands the per-CPU translation jump cache from 4,096 to 32,768
entries. It also chooses the RGBA or BGRA export path once per buffer.
The alternate SSE experiment kept the new export code and used the
original cache size. These trials changed more than one variable.
The baseline followed profile setup, the first two runs included short
CPU profiles, and host load and cache state varied between runs.
Use the results as individual observations.

The accelerated desktop reached 1920×1080. Halo offered 1280×720 as
its highest widescreen mode in this profile. A 1920×1080 launch request
still produced a 1280×720 entry in Timedemo.txt. The game settings and
resolution differ from the older 800×600 benchmark. The host frame
measurements include load screens. Some samples looked washed out, so
draw acceptance alone cannot establish texture or lighting accuracy.

## Intel-113 matched Halo trials

Each row used a separate offline boot of the same private copy, four
cores, 4 GiB, USB audio and a 1920×1080 desktop. Halo rendered 4,700
frames at **1280×720**. The same saved profile used high textures,
specular, shadows and decals, particles off and No VSync. All three runs
included full-screen capture, OPTICS_RATE logging and a short CPU sample.

| Engine in run order | FPS | Seconds | Time below 30 FPS | Time below 5 FPS | Host gaps over 100 ms | Copy + conversion + export |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Intel-112 experiment | 34.94 | 134.51 | 41% | 6.330 s | 26 | 0.32 ms |
| Intel-110 control | 35.15 | 133.73 | 41% | 5.745 s | 29 | 0.39 ms |
| Intel-113 | 34.62 | 135.78 | 40% | 6.014 s | 24 | 0.31 ms |

Intel-112 tested absolute translation addresses and direct Metal readback.
Intel-113 restored PC-relative translation, inlined the translation flag
lookup and reused staging memory with direct readback. The final column
is the median cost per write-back across logged groups of 32. The 0.08 ms
saving is small compared with Halo's 28.89 ms mean frame. An earlier
Intel-110 run after profile setup measured 35.74 FPS with different
capture conditions. These single trials show no clear gameplay gain.

Intel-110 and Intel-113 both had a 51 ms 95th percentile and an 81 ms
99th percentile between changed host rasters. These intervals include
loading. Inspect the repeated pauses near 35, 80 and 106 seconds in
Intel-113 before attributing them to the renderer. All three captures
recorded zero rejected draws. Some scenes still look washed out.

Snow Leopard listed 1920×1080 in its display modes. Halo's video options
and timedemo result are the checks for the actual game resolution.
To repeat on an already configured copy, use the validation command above
with PT_RESOLUTION=1920x1080, PT_GAME_MODE=1280x720 and OPTICS_RATE=1.
Save both output streams locally and pass the log to game_report.py
with --optics-log. Use one timedemo per boot so the first capture and
last timedemo refer to the same run.

## Intel-114 scene loading and 32-bit copies

Intel-110 remains the comparison build. Intel-114 builds on Intel-113
and adds a [32-bit memory-copy optimization](CPU-RESULTS.md). One run
per build cannot isolate its effect. The faster instruction tests did
not produce a higher Halo score in this pair.

Both runs used separate offline boots of a disposable save with the same
Halo Universal profile. Four cores, 4 GiB, USB audio, 1920×1080 desktop,
1280×720 game, Pixel + Vertex Shaders, FSAA off, medium lens flare,
high model and texture detail, No VSync, specular, shadows and decals
enabled, particles off. Each had four short CPU samples and identical
disk and graphics tracing. The 4,700-frame game timing excludes startup.

| Engine | FPS | Mean frame | Time below 30 FPS | Time below 5 FPS | Host gaps over 100 ms | Host p95 gap |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Intel-110 | 34.77 | 28.76 ms | 41% | 6.167 s | 26 | 63 ms |
| Intel-114 | 33.41 | 29.93 ms | 46% | 6.384 s | 26 | 64 ms |

The host observed these pauses between changed images after startup.

| Engine | Start | Gap | Read volume | Cumulative read time |
| --- | ---: | ---: | ---: | ---: |
| Intel-110 | 35.865 s | 1566 ms | 43.50 MiB | 13.92 ms |
| Intel-114 | 36.998 s | 1275 ms | 42.83 MiB | 14.90 ms |
| Intel-110 | 82.389 s | 703 ms | 35.02 MiB | 6.15 ms |
| Intel-114 | 84.186 s | 708 ms | 34.93 MiB | 5.80 ms |
| Intel-110 | 110.178 s | 706 ms | 44.25 MiB | 6.88 ms |
| Intel-114 | 112.277 s | 707 ms | 44.25 MiB | 7.04 ms |

Each window includes complete polling intervals extending at least
300 ms before and after the gap. Polling starts on detection of the
first capture frame and can lag by about 250 ms. Read times are summed
QEMU device counters. They exclude guest CPU work and can overlap.
The renderer logged intervals without draws and no individual draw of
15 ms or longer during either capture. Neither run recorded rejected
draws. Some frames still look washed out.

The samples repeatedly show helper_lookup_tb_ptr, which finds translated
code at indirect jumps. They cover fixed times, so some miss a transition.
The next measurement should separate cache hits from full lookups during
steady gameplay and collect CPU samples triggered by long draw gaps.

For developer builds, add PT_GAME_DISK=1 and OPTICS_HITCH=1 to the
Intel-113 validation procedure. The optional disk.tsv contains elapsed
milliseconds, then read and write counters (bytes, operations and total
nanoseconds for each), then flush count and total flush nanoseconds.
The report includes disk_windows for bracketed gaps of 500 ms or longer.

## Intel-115 indirect jumps and Halo

Intel-115 reduces register saves when an indirect jump finds cached
code. A separate diagnostic run on Intel-114 measured a 96.49% hit rate
across the guest. The cached jump loops ran 20–23% faster in isolation.
Neither timed run below included the diagnostic counters.

Both builds ran the same 4,700-frame Halo Universal demo with the
Intel-114 test settings above. Each used a new offline boot of the same
disposable save, a 1920×1080 desktop and a 1280×720 game with No VSync,
high textures and particles off. Both collected four five-second CPU
samples and the same graphics and disk traces.

| Engine | FPS | Mean frame | Time below 30 FPS | Time below 5 FPS | Host gaps over 100 ms | Host p95 gap |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Intel-110 | 25.77 | 38.80 ms | 73% | 7.717 s | 116 | 83 ms |
| Intel-115 | 28.90 | 34.61 ms | 58% | 7.016 s | 66 | 66 ms |

This pair favored Intel-115 by 12.1%. Intel-110 scored 34.77 FPS in
the previous pair. The variation between sessions exceeds this gain,
and Intel-115 includes several changes since Intel-110. Keep Intel-110
as a control. Alternate Intel-114 and Intel-115 over multiple boots to
isolate the jump change.

The three later pauses lasted 1064, 747 and 747 ms on Intel-115.
Reads in the surrounding windows totaled 12.27, 6.18 and 9.12 ms.
Both render logs recorded long gaps between draws and no individual
draw of 15 ms or longer. The four CPU samples repeatedly show indirect
jump lookup and scalar multiplication, but missed the longest pauses.
Capture CPU activity at the start of a stall to investigate further.

The rate counters covered only about 420,000 of 1.37 million draws in
each capture. Intel-115 recorded 6.08 s of command processing and 2.62 s
of GPU work in 47.71 s, compared with 7.18 s and 1.77 s in 61.17 s on
Intel-110. Median write-back cost was 1.09 and 1.15 ms respectively.
Both captures recorded zero rejected draws. Some scenes still look
washed out. Texture and shading correctness remain unverified.

## Intel-116 USB playback and CPU stalls

The first instrumented run started one-second CPU samples when the
capture stopped changing for 180 ms. Three stalls started at 34.132,
79.303 and 104.888 seconds and lasted 1579, 1289 and 1205 ms. Disk
reads in the surrounding windows took 13.69, 8.65 and 11.79 ms.
Samples caught indirect jumps, memory copies and translation lookups.
The sampling tool can itself lengthen a pause. Exclude these diagnostic
runs from game speed comparisons.

### Sound

The private diagnostic engines counted packets delivered to the USB
audio device and buffers requested by CoreAudio at 48 kHz. Each group
of 94 callbacks represents 48,128 stereo frames, about one second.
An empty group means every callback had insufficient data. A short
callback skips 512 output frames. The counters exclude partial groups.

| Diagnostic build | Median time for 1,000 packets | Complete packet groups | Empty callback groups | Short callbacks outside empty groups |
| --- | ---: | ---: | ---: | ---: |
| Original controller | 1,024 ms | 59 | 72 of 133 | 190 |
| Page-order fix only | 1,000 ms | 20 | 107 of 128 | 44 |
| Page order and frame interrupt | 1,000 ms | 133 | 0 of 133 | 16 |

The first two runs stopped delivering audio at different elapsed times
because the controller clock starts before Halo. The third traversed
two complete wraps with all 133,000 counted packets accepted. Of 12,502
callbacks, 16 still ran short, including at startup and scene changes.
These are transport measurements. They cannot detect every distortion
already present in the samples the game supplies.

### Rendering

The diagnostic engine sampled every 80th published frame early in the
demo. All requested samplers were present in 2,024 draws targeting
1280×720 across six sampled frames. The renderer flagged tiled textures
in 1,827 draws. This flag alone cannot establish a layout error.
The independent RV530 desktop filter matched its CPU reference on Metal
at two texture sizes. In all three diagnostic captures, some images
between 15 and 26 seconds had mean channel values above 0.94 on a 0–1
scale. Compare the same scene against a reference before adjusting color,
texture layout or blend factors.

### Silent performance runs

Intel-116 ran first, then Intel-115. Both used the same disposable save,
four vCPUs, 4 GiB, a 1920×1080 desktop and the same 1280×720 Halo profile
as Intel-115 above. For these two runs the host discarded audio using
the silent backend while keeping USB audio attached. Both recorded
graphics and disk counters without CPU sampling or the audio probes.
The app uses CoreAudio for normal playback.

| Engine | FPS | Mean frame | Time below 30 FPS | Gaps over 100 ms | Three scene gaps in ms |
| --- | ---: | ---: | ---: | ---: | --- |
| Intel-115 | 36.45 | 27.44 ms | 38% | 23 | 1038, 680, 727 |
| Intel-116 | 34.97 | 28.59 ms | 44% | 27 | 1020, 712, 697 |

Both completed 4,700 frames, with 1,368,320 counted draws and zero
refusals per full-screen capture. Intel-116 trailed by 4.1% in this pair.
The isolated remapping improvement did not carry through to a higher
game score. The scene pauses totaled 2.445 s and 2.429 s respectively.
One run per build cannot separate host variation, the change to USB
delivery and the CPU changes. Keep Intel-115 as a performance reference.

## Intel-117 packed arithmetic and Halo

All three runs used the corrected USB controller, a USB audio device with
silent host output, four vCPUs, 4 GB of guest RAM and a 1920×1080 desktop.
The same disposable save and profile were used in sequence. Halo reported
1280×720, No Vsync, high textures, specular, shadows and decals on, and
particles off. The launcher used Pixel + Vertex Shaders and FSAA off.
The control combines the Intel-115 CPU with the Intel-116 USB fixes.

| 4,700 frames | FPS | Time below 30 FPS | Time below 5 FPS | Display gaps over 100 ms | 99th percentile gap |
| --- | ---: | ---: | ---: | ---: | ---: |
| Control | 35.59 | 40% | 5.627 s | 25 | 81 ms |
| Intel-116 | 35.48 | 40% | 5.501 s | 24 | 82 ms |
| Intel-117 | 36.97 | 37% | 5.587 s | 20 | 68 ms |

Intel-117 finished 4.2% ahead of Intel-116 in this comparison. Each
engine ran once in fixed order. Run-to-run variation and cache warmth
could affect that margin. The gap statistics cover changed screen images
throughout full-screen mode, including startup. Halo supplies the FPS
and time percentages. All captures recorded zero refused draws.

The three main mid-demo pauses totaled 2.456, 2.512 and 2.466 seconds
respectively. In Intel-117 they lasted 1059, 703 and 704 ms. The
surrounding disk reads took 6.8, 5.8 and 7.1 ms of host I/O time.
The packed arithmetic change left these pauses essentially unchanged.

### White frames

A separate diagnostic build sampled RGB on an 80×45 grid in the
Metal target before guest pixel packing. It also forced readbacks after
small draws in six selected intervals. Exclude this run from timing.
At draw 96,795 the mean sample value rose from 72 to 255 in one draw.
At draws 150,823, 152,799 and 154,667 the same pass raised 77, 76 and 75
to 255. Each used four vertices, no texture, shader ID 58 in this trace,
white constant 0, an RGB write mask and blend state 0x80051051
(source one, destination one minus source alpha). On a fading frame the
constant was 0.655 and the result averaged 189. The following textured
overlays left the white samples white.

This localizes the whiteout to a guest-issued overlay before export.
The trace does not establish the intended duration or verify every
texture. Compare the same sequence on a reference machine before
changing any blend behavior. Intel-117 ships without the extra readbacks.

## Intel-118 ARM64 vector translation

Keep Intel-117 as the recommended Halo build. The Intel-118 trial
translated five more legacy SSE instructions directly and reused
translation temporaries within each block. The three isolated loops
sped up by 1.99× to 2.94×. The VM logged all five translations, but
the logs only report their first translation, not execution frequency.

| 4,700-frame demo | FPS | Time below 30 FPS | Time below 5 FPS | Visible gaps over 100 ms | 95th percentile gap |
| --- | ---: | ---: | ---: | ---: | ---: |
| Intel-118, first | 31.91 | 52% | 6.671 s | 26 | 64 ms |
| Intel-117, second | 33.53 | 45% | 5.950 s | 26 | 50 ms |

Each engine booted separately on the same disposable save with four
vCPUs, 4 GB RAM, Metal, silent USB output and a 1920×1080 desktop.
Halo reported 1280×720, No Vsync, high textures, specular, shadows and
decals on, particles off. Neither run refused a draw. The three main
scene pauses totaled 2.576 seconds on Intel-118 and 2.507 on Intel-117.
The gap statistics include the entire full-screen interval.

Intel-118 trailed by 4.8% in this pair. Intel-117 varied from 36.97 in
the previous comparison to 33.53 here. One pair cannot isolate the
effect of the change from host variation or run order. The experimental
patch stays opt-in. A useful next comparison would separate stable
register temporaries from shuffle lowering and count dynamic use in
hot blocks before repeating the demo in alternating order.

## Intel-119 control flow and cache reuse

Intel-119 finished ahead in both run orders at 1280×720. The gain fell
from 4.2% in the first pair to 0.6% in the second. Across 9,400 timed
frames per engine, Intel-119 took 260.64 seconds (36.07 FPS) and
Intel-117 took 266.82 seconds (35.23 FPS). That is a 2.4% gain in this
sample. Keep the new CPU changes opt-in. Two runs per engine leave
considerable uncertainty about the size of the improvement.

| Run order | FPS | Time below 30 FPS | Time below 5 FPS | Visible gaps over 100 ms | 95th percentile gap |
| --- | ---: | ---: | ---: | ---: | ---: |
| Intel-117 first | 34.97 | 40% | 5.680 s | 25 | 51 ms |
| Intel-119 first | 36.43 | 39% | 6.040 s | 23 | 50 ms |
| Intel-119 repeat | 35.71 | 39% | 5.366 s | 23 | 50 ms |
| Intel-117 repeat | 35.49 | 40% | 5.683 s | 23 | 50 ms |

Each run started from a separate boot of the same disposable save.
Four vCPUs, 4 GB RAM, Metal, silent USB audio and a 1920×1080 desktop
were common to all runs. Halo used Pixel + Vertex Shaders, FSAA off,
medium lens flare, high model detail, No Vsync, high texture quality,
specular, shadows and decals on, particles off. All four 4,700-frame
runs reported zero rejected draws. These counters cannot establish
visual equivalence or audio quality.

Visible gap statistics cover the entire full-screen interval. The
three recurring scene pauses after startup totaled 5.011 seconds across
both Intel-117 runs and 4.928 across both Intel-119 runs. Halo's own
time below 5 FPS was nearly unchanged at 11.363 and 11.406 seconds.
The next performance target is the guest work between draws during
those scene changes. The runs do not establish 1080p game performance.

## Intel-120 guest CPU profiling and cache experiment

The same three scene changes account for about 2.5 seconds of pauses in
the Snow Leopard demo. Code generation alone explains little of that
time. In the instrumented 119 engine the main code generator recorded
41 ms summed across all four CPU threads during those pauses. The three
immediately preceding windows of the same lengths recorded 6 ms.

Each run used a fresh boot of the same disposable save, 4 GB RAM, four
vCPUs, Metal, silent USB audio and a 1920×1080 desktop. Halo reported
1280×720, No Vsync, high textures, specular, shadows and decals enabled,
particles off. All 4,700 frames completed in each demo.

### Diagnostic runs

The report pairs each gap of at least 500 ms starting after 8 seconds
with the preceding interval of equal length. For the scene comparison
select the gaps starting near 24%, 56% and 74% of the full-screen
capture. One additional 547 ms gap at 88.862 s on 119 had just 0.3 MiB
of REP work and 249 ms of combined vCPU time. It is retained in the raw
report and excluded from the matched three scenes.

| Engine and window | Length | vCPU time | Table lookups | Blocks generated | Translation time | REP copy and fill |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 119 before | 2,517 ms | 3,016 ms | 811,002 | 526 | 6 ms | 3.2 MiB |
| 119 pauses | 2,517 ms | 3,060 ms | 1,916,392 | 5,333 | 41 ms | 181.7 MiB |
| 120 before | 2,428 ms | 2,976 ms | 367,857 | 413 | 5 ms | 3.0 MiB |
| 120 pauses | 2,428 ms | 3,072 ms | 1,623,006 | 2,995 | 22 ms | 193.2 MiB |

Four-way lookup cut the total number of physical translation table
lookups across the sampled full-screen interval from 56.1 million to
38.2 million. The 119 pauses lasted 1,030, 719 and 768 ms. The 120
pauses lasted 1,045, 666 and 717 ms. Combined vCPU time over the entire
capture rose from 167.5 to 173.3 seconds. Sampling introduces extra
thread wakeups, and both instrumented engines count slow lookups.
Use the separate runs below for game speed.

The same user code pages at 0xca000 and 0x70000 recur in all three
119 transitions. Their presence and the jump in REP bytes make guest
loading and memory processing worth investigating. The profiler does
not time the copies directly or identify the function names. Avoid
inferring CPU utilization from raw kernel sample counts because sleeping
CPU threads can report their idle PC on every wake.

For a new diagnostic capture, set PT_GUEST_PROFILE=1 when building
and launching the test engine. Set PT_SNOW_CORE=1 when building both
engines and add PT_SNOW_WAYS=1 when building 120. Use the normal game
capture procedure. When cpu.tsv is present, game_report.py adds
guest_windows to the full-screen validation report. Use a clean engine
built without PT_GUEST_PROFILE for timing comparisons.

### Regular engines

Keep Intel-119 for testing. Four-way lookup remains opt-in. The
non-profiled 120 app engine trailed by 2.9% in this single pair.
There was no improvement in the combined duration of the three
scene changes. All runs used the benchmark display and separate boots.

| Engine | FPS | Time below 30 FPS | Time below 5 FPS | Visible gaps over 100 ms | Three pauses |
| --- | ---: | ---: | ---: | ---: | ---: |
| Intel-119 | 36.70 | 37% | 5.802 s | 22 | 2.457 s |
| Intel-120 | 35.62 | 39% | 5.834 s | 25 | 2.512 s |

The 95th percentile interval between changed rasters was 50 ms for
both. No draws were rejected. Disk read time reported in the three
surrounding windows summed to about 20 ms for each engine. No individual
draw crossed the 15 ms logging threshold. The extra probes reduced
lookup counts in the instrumented run, but the regular run offers
no evidence of a game speedup. Host variation and run order could
account for the difference. Next measure the cost of the recurring
guest routines and distinguish REP copies, fills and fallback loops.

## Intel-121 REP retry spacing

Tests used a disposable copy of the installed Snow Leopard system,
4 GB RAM, four vCPUs, Metal, USB audio with silent host output, no
network and a 1920×1080 desktop. Each engine booted separately.
Halo ran the 4,700-frame timedemo at 1280×720 with No VSync, high
textures, specular, shadows and decals enabled and particles off.

### Where the retries happen

The Intel-119 diagnostic build timed the REP helper calls. The
three stalls began at 48.348, 114.223 and 147.491 seconds in that
capture. Each comparison window immediately precedes its stall and
has the same duration. Times below sum elapsed helper time across all
four vCPUs and include timer overhead. Calls that process some bytes
and then stop are counted as successful.

| Window | Duration | Batched MiB | Copy ms | Fill ms | Zero-byte calls | Zero-byte ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Three preceding windows | 2.879 s | 3.34 | 0.32 | 0.40 | 26,446 | 0.52 |
| First pause | 1.323 s | 96.04 | 7.76 | 3.89 | 3,483,220 | 67.29 |
| Second pause | 0.812 s | 40.26 | 2.83 | 1.42 | 1,635,584 | 31.71 |
| Third pause | 0.744 s | 53.97 | 4.49 | 1.38 | 436,524 | 7.36 |
| Three pauses | 2.879 s | 190.27 | 15.08 | 6.69 | 5,555,328 | 106.36 |

The successful batches were relatively cheap. This motivated reducing
retry frequency while leaving the actual memory operations unchanged.
The timers exclude ordinary emulation after a failed attempt. They
cannot predict the wall time that would be saved by removing attempts.

Filtering for intervals with at least 80% CPU occupancy and a running
guest at the endpoint leaves 651 samples across the pauses. Two pages
in user address space 3 recur in all three, with 57 hits at 0x70000
and 53 at 0xca000. These are local identifiers for this capture.
To investigate the remaining stalls, map those pages to guest modules
and compare their instruction mix during ordinary play and transitions.

### Unprofiled Halo results

Keep Intel-119 for regular use. Intel-121 is an optional test build.
The isolated unaligned and reverse 32-bit loops gained 1.27–1.29×
in throughput. This single pair does not establish a Halo speedup.
Host load varied substantially. Near 180 seconds, other processes
used about 919% CPU during 119 and 340% during 121, where 100%
represents one logical CPU. Those are spot checks. The previous
119 run scored 36.70 FPS at the same game settings.

| Engine | FPS | Below 30 FPS by time | Below 5 FPS | Changed raster gaps over 100 ms | Three scene pauses |
| --- | ---: | ---: | ---: | ---: | ---: |
| Intel-119 | 22.32 | 82% | 7.936 s | 57 | 2.878 s |
| Intel-121 | 24.05 | 74% | 7.863 s | 79 | 3.004 s |

The 95th percentile interval between changed rasters was 81 ms on
both. Neither engine rejected a draw. The gap counts include the
entire full-screen capture, while the engine FPS covers the timedemo.
For the three transitions, match the same large reads in sequence
(about 42, 35 and 44 MiB) on both runs. Their start times were
41.924, 101.701 and 152.155 seconds on 119 and 50.545, 122.956 and
161.995 on 121. Other long gaps at startup or exit remain in the
full capture. Repeat in alternating order under steady load before
considering a default change. Audio quality was untested.

## Intel-122 clock reads and division

The offline test used a disposable copy of the installed Snow Leopard
save with four vCPUs, 4 GB RAM, Metal and a silent USB audio backend.
The desktop was 1920×1080. Halo Universal used 1280×720, No VSync, high
textures, specular, shadows and decals on, particles off. The diagnostic
and two regular engines used separate boots of the same copy.

### Timing work during scene changes

The original 119 engine with diagnostic counters recorded the following
user-mode activity. Each comparison window immediately precedes the
corresponding pause and has the same duration. The clock readings and
DIV counts cover all guest user processes. Wide DIV is a subset of DIV.

| Window | Duration | RDTSC | DIV32 | Wide DIV32 |
| --- | ---: | ---: | ---: | ---: |
| Three preceding windows | 2.686 s | 121,763 | 327,439 | 119,830 |
| Pause at 33.118 s | 1.177 s | 1,897,770 | 3,807,641 | 1,897,394 |
| Pause at 78.154 s | 0.735 s | 1,646,161 | 3,294,377 | 1,645,852 |
| Pause at 103.635 s | 0.774 s | 1,639,559 | 3,283,396 | 1,639,312 |
| Three pauses | 2.686 s | 5,183,490 | 10,385,414 | 5,182,558 |

The roughly two divisions per clock read and the sampled application
code are consistent with repeated timing checks. A loop can check the
clock more often while waiting the same amount of time. Using the
isolated two-stage savings of about 3.1 ns per iteration and 5.18 million
iterations would give only about 16 ms of CPU savings if the work
matched the benchmark. The estimate describes CPU work. A thread waiting
on a deadline can spend that entire interval polling. The new engine
still executes every clock read and polling iteration.

### Normal rendering

The report also selects the longest continuous run of changing rasters
after eight seconds with no gap over 100 ms. It requires at least five
seconds and 95% sample coverage on each vCPU. This selection favors
smoother scenes. Use the paired gap windows to study stalls separately.

In this diagnostic run the selected interval began at 105.158 s
and lasted 24.158 s. It recorded 705,635 user DIV32 helper calls,
including 81,654 with nonzero EDX, and 100,905 user clock reads.
The 0x317000 application page appeared in 139 of 4,503 busy endpoints.
Reanalyzing the older 120 and 121 baseline traces also placed that
page among the eight most sampled busy pages, with 132 of 4,392 and
71 of 4,398 endpoints respectively. Around 0x317823 the executable
contains indexed memory operations and scalar MOVSS, SUBSS and ADDSS.
Measure those operations together before changing SIMD code. Endpoint
counts do not determine how much time an instruction consumes.

### Unprofiled Halo results

Keep Intel-119 for regular testing. The normal 122 engine was 1.25%
slower in this single pair. The difference is small enough to warrant
caution. Both completed all 4,700 frames with zero rejected draws.
Host activity outside the emulator was similar. The median of 27
aggregate CPU checks per run was 41.8% for 119 and 42.0% for 122,
where 100% is one logical CPU. The earlier high-load session is
excluded. The diagnostic run is excluded from the FPS comparison.

| Engine | FPS | Time below 30 FPS | Time below 5 FPS | Gaps over 100 ms | Three scene pauses |
| --- | ---: | ---: | ---: | ---: | ---: |
| Intel-119 | 36.02 | 37% | 5.845 s | 23 | 2.546 s |
| Intel-122 | 35.57 | 37% | 5.626 s | 23 | 2.531 s |

Median, 95th and 99th percentile changed-raster intervals were
32, 51 and 82 ms on both. The three scene pauses lasted 1123, 722
and 701 ms on 119 and 1043, 721 and 767 ms on 122. The 15 ms total
difference cannot be attributed to the division change from one
pair. Audio quality and interactive controls were outside this test.

## Intel-123 scalar single precision

Keep Intel-119 as the control. Intel-123 adds the opt-in signed-zero
path for scalar single-precision arithmetic. The next comparison
should reverse engine order and repeat under similar host load.

| Build | FPS | Time below 30 FPS | Time below 5 FPS | Gaps above 100 ms | Three scene pauses |
| --- | ---: | ---: | ---: | ---: | ---: |
| Intel-119 | 33.90 | 48% | 6.078 s | 25 | 2.380 s |
| Intel-123 | 37.69 | 36% | 5.706 s | 22 | 2.433 s |

Both completed 4,700 frames with zero rejected draws. The median,
95th and 99th percentile changed-raster intervals were 32, 50 and
82 ms on 119 and 31, 49 and 67 ms on 123. The three pauses overlapped
disk reads of roughly 42, 35 and 44 MiB. Their durations were 1018,
680 and 682 ms on 119 and 1022, 725 and 686 ms on 123.

Both guest logs show **Framerate throttle= No Vsync**, 1280×720,
high textures, particles off, specular, shadows and decals on.
The desktop used 1920×1080, four virtual CPUs, 4 GiB and USB audio
with silent host output. Both tests used the same offline benchmark
copy, independent of the saved Ptolemy player profile.

The 11.2% difference in average FPS is preliminary. The baseline
CPU sampler stopped at 62.5 seconds when it read a partial line.
Other host processes used a median 252.6% across 13 baseline samples
and 153.6% across 26 candidate samples, where 100% is one logical CPU.
The baseline guest went to sleep after completing the timedemo.
Its score was recovered from Timedemo.txt on the next boot, before
starting the candidate. The candidate shut down normally.

## Intel-124 Halo timedemo

Intel-124 finished 16.73 seconds sooner in this pair. The run averaged
13.7% more FPS. Neither build maintained 60 FPS. The long scene changes
remain visible.

| Measurement | Intel-123 | Intel-124 |
| --- | ---: | ---: |
| 4,700 frames | 138.79 s | 122.06 s |
| Halo average | 33.86 FPS | 38.50 FPS |
| Time below 30 FPS | 42% | 34% |
| Time below 5 FPS | 5.535 s | 5.098 s |
| Median changed-image interval | 32 ms | 18 ms |
| 95th / 99th percentile interval | 50 / 80 ms | 50 / 67 ms |
| Intervals over 100 ms | 25 | 24 |
| Changed images in capture | 4,601 | 4,439 |
| Draws in sampled counter delta | 1,450,496 | 1,448,960 |
| Rejected draws | 0 | 0 |
| Full-size write-back groups of 32 | 144 | 62 |

One run each, Intel-124 first, then Intel-123, on the same offline test
copy. Both used 800×600, No VSync, high textures, particles off, specular,
shadows and decals on, on a 1920×1080 Snow Leopard desktop with four vCPUs
and 4 GiB. USB audio stayed connected with silent host output. The guest
shut down cleanly between runs and afterward. The original save was left
in place. The disposable copy was removed.

Background CPU usage was higher during the control (median 124.7% across
30 samples vs 98.9% across 25, where 100% is one logical CPU). QEMU
used a median 128.35% vs 139.4%. Run order, load and cache state can
affect the size of the difference. Repeat in reverse order and separate
the CPU and graphics changes before promoting them.

**What the graphics counters show**

The Radeon write pointer can post one submission to QEMU's main loop.
Subsequent dependent accesses force completion. At the last sample
98,304 submissions included 7,465 inline flushes across the boot and
game. The rest ran on the scheduled callback. No reported submission
faults. This keeps DMA and interrupt handling under QEMU's lock.

The Metal export uses Optics' texture lease and writes BGRA into the
shared display slot. Between two 800×600 counter samples, 4,096 exports
used Metal and 2,578 attempts took the fallback. Attempts can include
identical images. The host display still copies the slot. Fewer full-size
write-back groups were logged, though median time per remaining write-back
rose from 0.860 to 0.905 ms. The 800-pixel framebuffer has an 832-pixel
pitch, which the report now recognizes.

Halo's FPS measures engine throughput. The display recorder samples
changed images, can miss frames and includes transitions. It recorded
fewer distinct images with Intel-124. The three large scene reads
(about 43, 35 and 44 MiB) coincided with 2.544 s of gaps on Intel-123
and 2.475 s on Intel-124. Host reads accounted for only a small fraction
of those windows. Draw counters alone cannot verify texture accuracy.

## Intel-125 memory operations and scene pauses

Keep Intel-124 for play. Intel-125 speeds up isolated REP loops, but
lost this timedemo comparison. The two runs had very different host
loads. This pair cannot isolate the change's effect on FPS.

| Measurement | Intel-124 | Intel-125 |
| --- | ---: | ---: |
| Halo average | 34.33 FPS | 28.35 FPS |
| 4,700 frames | 136.92 s | 165.80 s |
| Time below 30 FPS | 43% | 61% |
| Time below 5 FPS | 6.036 s | 7.071 s |
| Median / p95 / p99 changed-image interval | 33 / 51 / 82 ms | 34 / 66 / 97 ms |
| Intervals over 100 ms | 24 | 36 |
| Rejected draws | 0 | 0 |
| Three scene gaps | 2.590 s | 2.649 s |
| Median emulator CPU | 142.8% | 146.9% |
| Median other host CPU | 182.1% | 384.0% |

The host totals are sampled every five seconds (29 and 35 samples
respectively, 100% per logical CPU). Intel-124 ran first. The two
engines booted separately on the same offline copy. Both used four
vCPUs, 4 GiB, Metal, silent USB audio, a 1920×1080 desktop, and Halo
at 800×600, No VSync, high textures, particles off, shadows, decals
and specular on. Both guests shut down cleanly and the test copy
was removed. The hardware translation probe runs separately.

The gaps around the 42, 35 and 44 MiB reads lasted 1118, 729 and 743 ms
on Intel-124 and 1111, 760 and 778 ms on Intel-125. Host disk counters
recorded 23.7 and 32.3 ms of reads in the surrounding sampling windows.
Those counters cannot explain seconds of elapsed time. No single draw
crossed the slow-draw threshold. The three gaps grew by only 59 ms
while the full demo took 28.88 seconds longer. The scanout captures
include transitions outside the engine's measured interval.

For a cleaner follow-up, use the same Intel-125 binary with
PT_SNOW_STRINGS toggled, alternate order and compare under similar
background CPU load. Profile the recurring guest timing loops during
scene changes separately from frame rendering.

## Reverse-order Halo retest of Intel-125 and Intel-124

Intel-125 finished 7.1% ahead in this pair. The [previous pair](../../../VM-Tests/evidence/timed125game/README.md)
went the other way. Keep [Intel-124](../../../VM-Tests/work/optics/TEST-124.md) as
the reference build pending repeated tests of the same binary with
`PT_SNOW_STRINGS` on and off under comparable load.

| Measurement in run order | Intel-125 | Intel-124 |
| --- | ---: | ---: |
| Halo average | 34.78 FPS | 32.48 FPS |
| 4,700 frames | 135.15 s | 144.71 s |
| Time below 30 FPS | 40% | 45% |
| Time below 5 FPS | 5.647 s | 6.156 s |
| Changed-image intervals, median / p95 / p99 | 33 / 50 / 83 ms | 33 / 51 / 82 ms |
| Intervals above 100 ms | 29 | 29 |
| Rejected draws | 0 | 0 |
| Three main scene gaps | 2.564 s | 2.563 s |
| Median emulator CPU | 143.6% | 147.4% |
| Median other CPU | 180.8% | 188.4% |
| CPU samples | 29 | 31 |

Both runs used 800×600, No VSync, high textures, particles off,
specular, shadows and decals on, a 1920×1080 desktop, four vCPUs,
4 GiB, Metal and silent USB audio. The two engines booted separately
on one disposable offline copy. Both guests shut down cleanly and
the test copy was removed. Display and CPU samples cover the entire
fullscreen session, including transitions outside Halo's timer.

Each logical CPU counts as 100%. The earlier Intel-125 run returned
28.35 FPS with median other CPU at 384%. Other work reached at least
300% in 34 of 35 samples then, versus 3 of 29 on this rerun and 3 of
31 on Intel-124. Samples are about five seconds apart. The totals
cannot attribute load to any application. Both pairs favored the
first run, so run order remains a possible influence.

Scene gaps accompanying roughly 42, 35 and 44 MiB reads measured
1072, 728 and 764 ms on Intel-125 and 1120, 697 and 746 ms on Intel-124.
The separate 18 MiB transition took 617 and 584 ms respectively.
The elapsed time between the first and second main gaps fell from
42.438 to 40.137 s with 1,100 changed images on each build. Between
the second and third it fell from 26.239 to 25.116 s with 949 images
each. The three main pauses explain essentially none of the 9.56 s
difference in total demo time.

### Clock activity during scene changes

A separate 1280×720 trace from the instrumented Intel-119 engine in
round 122 shows a burst starting 10–12 ms before each of the three
gaps. The bursts lasted 321.402, 318.358 and 317.371 ms. They overlapped
924.193 ms of the 2.686 s in those gaps. No such burst appeared in the
24.158 s continuous rendering window.

The detector uses per-vCPU intervals with at least one million guest
user clock reads per second, two DIV32 per read and one wide DIV32
per read within 1%. Intervals are merged across vCPUs and image
boundaries. The narrower counts that exclude boundary samples put
4,931,210 of 5,183,490 reads inside bursts. Overlap with a sample
containing a copy only establishes that both activities occurred in
that interval. The regular duration suggests polling a deadline.
These counters cover all guest processes and cannot establish cause
or recoverable time. Guest clock behavior is unchanged.

See the [round 126 evidence](../../../VM-Tests/evidence/timed126game/README.md)
and [CPU benchmark](CPU-RESULTS.md#isolated-clock-and-division-loops).
