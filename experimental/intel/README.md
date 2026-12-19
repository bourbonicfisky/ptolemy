# Intel Mac experiment

## Native Snow Leopard USB Ethernet preview

With the guest stopped, open **Machine → Snow Leopard Setup…** and choose
**Network**. The last selection is remembered for the current disk.
Switching to a new disk starts with networking off.

* **Off** leaves the USB Ethernet device disconnected.
* **Isolated (DHCP only)** allows DHCP and gateway address resolution only.
  The guest should receive 10.77.0.15 on its USB Ethernet interface.
* **Shared (NAT)** permits guest-initiated IPv4 connections including to the
  local network. Use it only for a guest you intend to bring online. This
  uses the existing Ptolemy user network backend. There is no port forwarding
  or automatic web gateway.

**Machine → Snow Leopard Processors** defaults to one processor. Two
processors remain experimental, with or without Ethernet. Snow Leopard
panics when a processor ignores interrupts for a quarter of a second
("pmap_flush_tlbs() timeout", "Spinlock acquisition timed out"), and it
took a virtual processor whose host thread was stuck in device work for
exactly that. The stall guard now stops the guest clock while a processor
is stuck outside translated code, and takes out a stall that both shared,
as when one works under the platform lock and the other queues for it. A
host thread descheduled in the middle of translated code is not covered.
`PT_XNU_SMP_STALL_GUARD=0` turns the guard off for comparison, and profile
builds report its holds and every stall over 20 ms at exit. After a guest kernel
panic, virtual CPU stop or viewer crash with two processors, **Restart with
1 Processor** retries the session without changing the saved CPU preference.
Changes from a temporary session are lost when it stops.

The native adapter uses the guest's AppleUSBEthernet
driver on a fifth OHCI port. No PTTOOLS installation is required. If an
existing installation prompts to add the interface, select USB Ethernet
in System Preferences → Network, configure IPv4 using DHCP and click Apply.

The native loader reads the HFS+ system partition UUID from GPT entry 2
using the same disk overlay as the guest. This lets Snow Leopard find the
system volume even when a tools or test disk changes the disk numbers.
Images without a usable UUID fall back to the original disk numbering.

For the primary diagnostic build, run these from experimental/intel with
PT_OSK_FILE set and an installed standalone disk. The tests use disposable
sessions. The first checks the actual interface address via getifaddrs.
The second additionally checks a guest TCP request and exact response using
a one-shot loopback server. The diagnostic routes 192.0.2.1 port 80 to the
fixture. No public website or DNS server is required.

```sh
"$out/ptolemy-xnu139" --check-network "$disk" "$kernel" "$mkext" "$out/guest-network"
python3 -B test-snow-network.py "$out" "$disk" "$kernel" "$mkext"
```

### Dual-core saved-session regression

Stop the guest cleanly first. To compare offline and isolated Ethernet at
1920×1080 with sharing enabled, supply the primary app, its matching boot
files, a closed saved overlay and a new results directory. Set PT_OSK_FILE
as above. The test deliberately exercises the two-processor configuration
that the launcher disables with Ethernet.

```sh
python3 -B test-snow-smp.py "$app" "$disk" "$kernel" "$mkext" "$overlay" "$results" --pairs 3
```

The harness snapshots the overlay once through a read-only SQLite connection
and gives each boot a fresh copy. Each pair reverses the previous boot order.
Per-run logs and results.jsonl record desktop readiness, disk order, USB
traffic, audio clock warnings and panic addresses. When available, nm looks
up return addresses in the x86_64 kernel. Addresses in extensions can remain
unresolved. This checks local USB traffic. Use the HTTP fixture above for
an end-to-end TCP test.

Use `--single` for the standard one-CPU control, `--isolated-first` to reverse the starting order and `--cold-shaders`
to force Metal cache misses in each process. Rebuild Optics with
`sh optics/build.sh /path/to/new/liboptics.a pci` before building the viewer
to enable dual-core refresh checks. The native asynchronous GPU builds its
fixed Metal pipelines before the guest starts on both one and two CPUs.
Guest shaders still compile on demand. On two CPUs, optional display reads
can wait until a later refresh while compilation is in progress. The
viewer checks for window closure even on those refreshes. Older archives
retain blocking refreshes. With profiling enabled, `deferred_scans` counts refresh
attempts postponed while the GPU was busy. It includes desktop probes.

To compare clock behavior, repeat the command with a fresh output directory
and `--no-warp`. The harness checks that the guest clock made no idle jumps.
Build with `PT_XNU_PROFILE=1` to include disk service, SQLite commit and USB
timing in results.jsonl. Disk times are cumulative host microseconds and
include commits within write service. The maximum idle jump and USB frame
lateness are in guest microseconds. A USB backlog means at least one frame
would remain overdue after servicing 32 frames. These counters measure
overlapping work and should not be added to the Finder time.

For the experimental storage comparison, repeat the paired test in a new
directory with `--async-commit`. Only desktop checks with a saved overlay
and the SMP platform can opt in. Snapshot save and restore are excluded.
The worker commits one transaction at a time. The controller holds the
command open and suppresses idle clock jumps until it observes the commit
result. Normal app launches continue to use synchronous writes. Compare
Finder time, USB backlogs and audio warnings alongside commit time.
`max_service_wait_us` measures host time waiting for the platform lock.

## Snow Leopard audio preview

With the VM stopped, use **Machine → Adaptive Snow Leopard Audio
(Experimental)** to try the stereo timing correction at the next boot.
The setting defaults to off and applies to Snow Leopard machines in this
launcher. It can reduce queue overflow at the cost of extra buffering
and short crossfades. After the first underrun in a stream, it refills
from two blocks instead of three and starts correcting low queue levels
earlier. Each new stream restores the startup threshold. Compare music
and speech with it on and off.

Run `PT_AUDIO_SANITIZE=1 sh test-native-audio.sh` to check split USB
packets, drift and PCM output under AddressSanitizer and UBSan.
See [host audio checks](NATIVE-OPTICS.md#checking-host-audio-during-halo)
for the muted Halo diagnostic.

## Native Snow Leopard sharing preview

Build the primary viewer with `PT_XNU_PRIMARY=1` and `PT_XNU_OPTICS` set
to the Optics static library. The app bundles the 10.6 helper as a resource.
Sharing is off by default. **Machine → Pause** stops guest execution,
releases pressed inputs and silences playback. **Resume** restores the
previous sound setting. Finish any transfer before pausing. The launcher
and Dock also offer **Pause or Resume**.

Choosing **Restart** from the guest Apple menu restarts the machine in the
same window: the guest shuts down, writes the ACPI reset register and the
viewer starts again from power-on with the same disk, session and settings.
A temporary session keeps its changes across the restart. **Machine →
Restart…** in the viewer, and **Restart** in the launcher, reset the
machine at once like a reset button, after a warning; the guest gets no
chance to save. Run a diagnostic check with `PT_XNU_CHECK_RESTART=1` to
restart from the guest once and require the same check to pass again, or a
profile build with `PT_XNU_TEST_RESET=<seconds>` for one host reset.
Profile builds have two more timed hooks. `PT_XNU_TEST_MEDIA=<image>`
inserts that image 30 seconds after start, ejects it at 60 and stops at 75
(`PT_XNU_TEST_SECONDS` changes the stop). `PT_XNU_TEST_STALL_MS=<ms>` stops
the first processor's host thread for that long about once a second, with
`PT_XNU_TEST_STALL_LOCK=1` under the platform lock: with two processors
and `PT_XNU_SMP_STALL_GUARD=0` this reproduces the guest's TLB flush panic.

The viewer’s **View** menu provides **Fit**, **Integer Scale** and
**Stretch**. Integer Scale uses whole physical pixels on Retina displays
and falls back to Fit when the frame is larger than the available pixels.
These choices change presentation only. Use Control-Command-F for full
screen and Control-Command-S to save the guest framebuffer as PNG.
**View → Sound** offers mute and 25%, 50%, 75% or 100% volume.
**Move to Other Display** works in windowed mode.

**Machine → Insert Disk Image…** gives the running machine a disk image
without a restart. A CD or DVD master (.iso, .cdr, .toast) appears as a
USB DVD drive, any other uncompressed image as a read-only USB disk. One
image is in the machine at a time; inserting another replaces it.
**Machine → Eject Disk Image** unplugs it. While Snow Leopard has the
volume mounted the viewer asks first: eject it in Snow Leopard, or choose
Remove Anyway. Compressed images must be converted first. The image is
not part of a saved session and is gone after a restart.

For games, the viewer sends relative motion to the USB mouse while the
mouse is captured. **View → Capture Mouse Automatically** (on by default)
captures it when a game hides the Snow Leopard cursor and keeps it hidden
while you move the pointer over the guest, and releases it when the cursor
returns. The cursor disappearing while you type does not capture. Use
**View → Capture Mouse** (Control-Command-G) to capture by hand. Press
Control-Option to release; after that the mouse stays free until the guest
has shown its cursor again. Pausing or switching away also releases
capture. Desktop pointing uses the absolute USB tablet by default.

1. With the guest stopped, select **Machine → Enable Snow Leopard Sharing Tools**.
2. Start Snow Leopard and open **PTTOOLS** in Finder. Choose one option.
   * **Login.command** installs the helper for the current guest user, starts
     it immediately and starts it at future logins. Use a saved session for
     this to persist. Run it again to upgrade the installed helper.
   * **Start.command** runs it for this session. Leave Terminal open.
     Control-C stops it. Stop it before switching to automatic sharing.
   * **Clear.command** unloads and removes the login helper. It leaves any
     files you have transferred on the Desktop.
3. Wait for **Sharing ready**. In the viewer’s **Sharing** menu, send Mac
   clipboard text or copy the guest clipboard to the Mac. Paste normally
   in the destination app. Each action transfers plain UTF-8 text up to
   1 MiB. Clipboard transfers always require a host action. Any guest
   process can access data you send.
4. Drop files and folders from Finder onto the viewer, or use **Send Files
   to the Machine…** from the viewer's **Sharing** menu or the launcher's
   **Machine** menu. Choose files in the viewer's sheet. A single item
   keeps its name on the guest Desktop. Multiple selections arrive in a
   new Ptolemy Drop folder. The 128 MiB total includes names and record
   headers. The maximum is 4,096 entries including the top folder, with
   32 levels below the root. Hidden children are skipped. Duplicate
   destinations, hidden selections, names with colons, symbolic links and
   .app bundles are unsupported. Only the data fork and name transfer.
   A dropped disk image arrives as a file and does not mount.

5. To copy out, choose **Sharing → Get Files from the Machine…**.
   Enter the guest path, for example `~/Desktop/Notes.txt`, then choose
   a destination folder on the Mac. Files are copied as data forks.
   Folders arrive as ZIP archives, including their contents. Keep the file
   or resulting archive under 128 MiB. Existing files are never replaced.

With the current helper running, choose **Machine → Shut Down…** to
ask Snow Leopard to quit applications and power off. Save documents when
prompted. A paused guest resumes to handle the request. If you cancel
logout after starting the helper in Terminal, run **Start.command** again.
If the helper is absent or outdated, use the guest Apple menu to shut down.
The viewer close button still offers forced power-off or discarding the
temporary session. Prefer one processor while testing shutdown. A dual
processor test hit an intermittent guest TLB timeout during logout.

The login helper uses the guest's ~/Library/LaunchAgents/org.ptolemy.SnowSharing.plist
and ~/Library/Application Support/Ptolemy/SnowSharing. Disabling sharing
in the host menu makes the helper exit on the next boot. To uninstall it,
run Clear.command in the guest before disabling sharing.

PTTOOLS is a disposable in-memory SATA volume for the helper. Transfers
use a separate, bounded register channel. They do not mount additional
volumes or require networking. The helper requests a guest idle-sleep
assertion for its lifetime. Manual sleep and resume remain unsupported.
Temporary sessions lose transferred files on shutdown.

Run `sh test-jit.sh` for transfer protocol checks. For a primary diagnostic
build and an installed standalone disk, the following test uses a volatile
session, opens Start.command via LaunchServices, checks a Unicode clipboard
round trip, creates a Desktop file and folder, checks duplicate refusal,
and exports the file and a ZIP of the folder. Set
`PT_XNU_CHECK_LARGE_DROP=1` to also transfer a 40 MiB file. Supply
the same PT_OSK_FILE used for desktop checks. Set
`PT_XNU_CHECK_SHUTDOWN=1` to require the machine to reach ACPI S5 after
the sharing tests. The check refuses saved
overlays.

```sh
"$out/ptolemy-xnu139" --check-sharing "$disk" "$kernel" "$mkext" "$out/guest-share"
```

## Native 144 accelerated 1080p and saved sessions

Open [Ptolemy Native 144](../../../VM-Tests/work/optics/Ptolemy-Native-144.app)
with the guest stopped. **Fit to Display** now includes 1920×1080.
Choose **Machine → Snow Leopard Resolution** for a fixed size at next boot.

Sessions are temporary by default. Turn on **Machine → Keep Snow Leopard
Changes** before starting to store writes in a separate file beside the
selected disk. For example, Snow.qcow2 gets Snow.qcow2.ptolemy.sqlite.
This setting applies to subsequent Snow Leopard launches. Each disk has
its own saved state. The original disk stays read-only. Turning the setting
off starts a temporary session from the original disk, leaving the saved
state untouched. Older overlay formats are separate.

Use **Shut Down** from Snow Leopard's Apple menu before closing. Forcing
the window closed can lose unsaved work. Keep the disk and its companion
files together, including any SQLite journal left after interruption.
The viewer refuses a busy overlay or a mismatch in the disk header, size
or modification time. The disk folder must be writable for saved sessions.
See [graphics and disk checks](NATIVE-OPTICS.md).

## Native 143 widescreen X1600

Open [Ptolemy Native 143](../../../VM-Tests/work/optics/Ptolemy-Native-143.app)
with the disk stopped. In **Machine → Snow Leopard Resolution**, leave
**Fit to Display** enabled or select a resolution before starting Snow Leopard.
Automatic selection follows the PowerPC window profile up to 1600×900.
1920×1080 is experimental. The viewer scales the image when you resize the
window. The guest resolution stays fixed until the next boot.

This build uses the independent ARM64 translator and Metal. It discards
guest writes on close. See [graphics validation](NATIVE-OPTICS.md).

## Native 142 primary X1600

Open [Ptolemy Native 142](../../../VM-Tests/work/optics/Ptolemy-Native-142.app)
with the test disk stopped and click **Start Snow Leopard**. This independent
viewer uses the X1600 and Metal at 1024×768. Changes disappear on close.
It uses the same disk layout and launcher as Native 140. See the
[graphics probe and translation map](NATIVE-OPTICS.md) for reproduction.

## Native 140 app

Open [Ptolemy Native 140](../../../VM-Tests/work/optics/Ptolemy-Native-140.app)
with the test disk stopped. Click **Start Snow Leopard** in the launcher.
This bundle selects Snow-Desktop-02 on first use. **Machine → Open Snow
Leopard** and dropping an installed standalone QCOW2 v3 disk use the same
native viewer. Closing the guest discards changes. Legacy saved overlays
are untouched and their installed applications are unavailable here.
The [launcher preview](../../../VM-Tests/evidence/native140/launcher.png)
uses example machines. The viewer uses the Native 139 CPU and devices,
with the same [limitations](#native-139-arm64-snow-leopard-desktop).

The default product build includes the native viewer and omits the legacy
runtime. An explicit PT_PRODUCT_SNOW_ENGINE build selects the old path at
compile time. There is no runtime fallback. To reproduce the local app
from the repository root, run

```sh
PT_PRODUCT_LABEL=Native-140 PT_PRODUCT_BUNDLE_ID=org.ptolemy.experimental.native140 sh tools/build-product.sh --test
PT_NATIVE_SNOW_ROOT="$PWD/../VM-Tests" build/Ptolemy.app/Contents/MacOS/Ptolemy --check-native-desktop
```

The layout under VM-Tests uses targets/Snow-Desktop-02.qcow2,
prior-runs/esp/mach_kernel and prior-runs/Extensions.mkext. The local app
in work/optics detects that layout by location. For a different location,
choose the disk and the folder containing mach_kernel and Extensions.mkext.
The guest files and owner-only AppleSMC file remain external. The test app
uses a separate preferences identifier and contains no private PowerPC assets.

## Native 139 ARM64 Snow Leopard desktop

[Open the native window](../../../VM-Tests/work/optics/Ptolemy-Native-139-Screen.command)
with the saved test disk stopped. A separate Terminal shows boot progress.
The screen starts with verbose kernel messages. Allow time for the console,
cursor and Finder to appear. Close the window to discard this session.
The original installation and the PPC library stay unchanged.

The [translator](jit/x86-dbt.c) runs frequently executed x86 blocks
as ARM64 machine code in both the kernel and applications. Ptolemy's own
interpreter handles cold code, privileged operations, exceptions and other
instructions without a native translation. Both paths share the same CPU
state and virtual clock. Native 139 keeps conditional fallthrough paths
in a single block and reuses validated instruction mappings within read-only
execution on the same page. Set `PT_XNU_INTERPRET=1` for a reference run.

The window and the command-line runner use the same Ptolemy x86 CPU, MMU,
interrupt controllers, timers, SMC interface, PCI devices and disk backend.
They start at the guest kernel entry and load the guest extension archive
directly. No QEMU process or boot snapshot is involved. The Apple kernel, drivers, OS installation and
local SMC data are external inputs.

### Local checks

* [Root and first spawn](../../../VM-Tests/work/optics/Ptolemy-Native-139.command)
  exits early after mounting disk0s2, entering user space, taking a Unix
  system call and requesting a process launch. The AppKit variant also
  checks for nonblack pixels. This check ignores PT_OSK_FILE.
* [Desktop check](../../../VM-Tests/work/optics/Ptolemy-Native-139-Desktop-Check.command)
  boots the local xnu-1456.1.25 x86_64 test system. It checks the guest
  process list for loginwindow, WindowServer, Finder, Dock and SystemUIServer.
  It also requires three successive samples with a light menu bar containing
  dark pixels and a varied color image below. This heuristic is specific to
  the test system. It cannot prove interactivity. USB configuration is
  reported separately. The AppKit variant runs in a hidden window.
* [Measurements and checks](CPU-RESULTS.md#native-139-snow-leopard-desktop)
  describe the development runs and their limitations.

### Building and running

Use a stopped, standalone QCOW2 v3 installation on GPT partition 2.
Supply an uncompressed Snow Leopard x86_64 mach_kernel with symbols
and the matching Extensions.mkext. Build both arm64 programs on macOS
from this directory.

```sh
sh build-native-snow.sh /tmp/ptolemy-native
sh test-xnu.sh
sh test-xnu.sh --compare-root "$disk" "$kernel" "$mkext"
/tmp/ptolemy-native/ptolemy-xnu139 --check-root "$disk" "$kernel" "$mkext"
export PT_OSK_FILE="$HOME/Library/Application Support/Ptolemy/AppleSMC.txt"
/tmp/ptolemy-native/ptolemy-xnu139 --check-desktop "$disk" "$kernel" "$mkext"
/tmp/ptolemy-native/ptolemy-screen139 --disk "$disk" "$kernel" "$mkext"
```

The optional `--compare-root` test builds a diagnostic runner with a fixed
RTC starting value. It compares both runs through the first spawn, including
the trace, tick count, faults, interrupts and checksum of guest RAM. It
uses no SMC file. The normal build samples the host clock at startup.

Use an existing owner-only regular file for the local SMC data, outside the
project. No value is bundled. The guest's RAM and disk writes are temporary.
The disk backend rejects backing chains and keeps a bounded 256 MiB write
layer in memory. Do not install software expecting it to survive closing
the window.

This test has one translated CPU, 1 GiB guest RAM, and a 1024×768 software
framebuffer. The board shares the PPC OHCI controller, keyboard, mouse and
absolute tablet implementations. The AppKit view sends HID reports and
releases held inputs on focus loss. Networking, sound, clipboard, file
transfer, dynamic resolutions and accelerated graphics are outside this
build. The CLI has a step budget. The visible window runs until closed,
a detected guest panic or an unsupported operation. Terminal reports the
stop reason. A desktop boot establishes no performance result for games.

## Native 138 ARM64 Snow Leopard desktop

The [previous viewer](../../../VM-Tests/work/optics/Ptolemy-Native-138-Screen.command)
and its [measurements](CPU-RESULTS.md#native-138-snow-leopard-desktop) remain
available for comparison.

## Native 137 ARM64 Snow Leopard desktop

The first [translated viewer](../../../VM-Tests/work/optics/Ptolemy-Native-137-Screen.command)
and its [measurements](CPU-RESULTS.md#native-137-snow-leopard-desktop) remain
available for comparison.

## Native 136 independent Snow Leopard desktop

The earlier [interpreter viewer](../../../VM-Tests/work/optics/Ptolemy-Native-136-Screen.command)
and its [measurements](CPU-RESULTS.md#native-136-snow-leopard-desktop) remain
available for comparison.

## Native 135 Snow Leopard kernel test

[Run the local test](../../../VM-Tests/work/optics/Ptolemy-Native-135.command)
or build it here with `sh test-xnu.sh`. The test takes an uncompressed
Snow Leopard x86_64 kernel and its matching Extensions.mkext. Supply
both paths for a different local media directory.

```sh
sh test-xnu.sh /path/to/mach_kernel /path/to/Extensions.mkext
```

The independent [boot loader](jit/xnu-image.c) enters XNU in 32-bit
protected mode. The [system interpreter](jit/x86-system.c) runs the
kernel's own mode transition, memory management, scheduler, interrupt
handlers and kernel extension code. It uses one emulated processor and
64 MiB of fresh RAM. No QEMU, UTM, EFI executable, saved VM or AppleSMC
value is used. There is no graphical display or root disk in this target.

The [checkpoint](jit/xnu-run.c) requires symbols from the local Darwin
10.0.0 build. It checks the console banner, page-fault retry, scheduler,
timer and extension execution. Omit `--check` on the compiled runner to
continue until the first unsupported operation, panic or step limit.
[Results and limits](CPU-RESULTS.md#native-135-snow-leopard-kernel).

## Existing desktop build

The [Intel-134 Snow Leopard test](../../../VM-Tests/work/optics/TEST-134.md)
uses the standalone translator’s [ARM64 scalar emitter](jit/pt-scalar.h)
inside the private QEMU engine. See the [verified scope and timings](CPU-RESULTS.md#intel-134-snow-leopard-scalar-sse2).

## Native x86 engine

The development target is a Ptolemy CPU that executes x86 guest code
on Apple Silicon. Keep the existing QEMU build available for booting
Snow Leopard and checking results against an independent implementation.
The standalone hardware test runs without QEMU or UTM.

```sh
sh test-jit.sh --native
```

The [x86 walker](jit/x86-mmu.c) resolves a guest instruction fetch.
The [translator](jit/translate.c) emits an ARM64 copy loop. The
[hardware test](jit/hvf-pages.c) runs it on one Hypervisor.framework
vCPU. The first data access fills a 4 KiB ARM mapping on demand.
Repeated aligned accesses then use ARM loads and stores directly.
See [native paging results](CPU-RESULTS.md#native-x86-demand-paging).

Carry three practices forward from [Epicycle](../../epicycle/README.md).

* Keep guest registers live across linked blocks. Record enough state at
  each possible fault to recover the exact x86 instruction and flags.
* Resolve translations on a miss. Invalidate derived mappings and code
  when the address space, table entries or executable bytes change.
* Compare short runs against a reference before timing them. Include
  faults, branches, modified code and interrupt boundaries in the checks.

The [integer interpreter](jit/x86-interp.c) can take over a simple MOV
when translated code traps on an unaligned address. The test reconstructs
the x86 instruction pointer, integer registers and flags, runs that one
instruction, then resumes the translated loop. A split store must pass
both permission checks before either half can change. See the
[handoff results](CPU-RESULTS.md#native-x86-interpreter-handoff).

The hardware test now [links a pair of translated blocks](CPU-RESULTS.md#native-x86-direct-links).
An ARM branch skips the second block's register reloads. If a MOV
faults at the start of that block, the test recovers the first block's
arithmetic flags even after the original inputs have been overwritten.
The [link cache](jit/hvf-link.c) rechecks executable bytes, both
physical pages and the address space at dispatch. An exit to the
interpreter carries the link generation. Changing the code while
stopped makes the saved ARM return address unusable, even if the
original bytes are later translated again. See the
[retranslation tests](CPU-RESULTS.md#native-link-invalidation).

The [hardware write watch](jit/hvf-watch.c) protects a linked pair's
physical code and page tables during execution. The test traps stores
through writable aliases, steps each store once and rechecks the pair.
An unrelated write can resume at the following ARM instruction. See
[write tracking results](CPU-RESULTS.md#native-write-tracking).

The [shared write watch](CPU-RESULTS.md#native-shared-write-protection)
now covers up to 16 regions. One vCPU can complete an aligned MOV
through an existing dirty mapping and retire the affected translations
while keeping other regions protected.

### Ptolemy Native 132

The standalone [native window](jit/native-window.m) displays the output of
an x86-64 SSE2 program translated to ARM64. It runs on Apple Silicon using
Hypervisor.framework. No guest installation, disk, network, or QEMU is
needed. This is a CPU experiment with one vCPU. Snow Leopard and Halo
continue to use the existing app.

Build with Apple Clang, NASM and xxd from this directory. Choose a new output path.

```sh
sh build-native.sh "$PWD/Ptolemy Native.app"
"$PWD/Ptolemy Native.app/Contents/MacOS/PtolemyNative" --test
```

Open the app and drag to pan. Scroll, pinch or double-click to zoom around
the pointer. Press R to reset. Compare 1024 × 640 with 1920 × 1080. While
moving, the app draws a small preview. After input settles, the selected
resolution should return and the time should replace the Preview label.
The reported milliseconds cover translated execution only. The host
colors the escape counts and displays the image.

See [benchmarks and limitations](CPU-RESULTS.md#native-sse2-renderer).
The next engine work is to support mapped guest data and precise exits
from scalar SSE2 regions. The CPU cannot yet boot Snow Leopard or deliver
its exceptions.

## PowerPC behavior as the reference

Use the [PowerPC app](../../docs/architecture.md#the-macs-side) as the
user-visible reference. Compare the same action on both guests. The
CPU implementation, guest helper protocol and host display plumbing
can differ. These checks describe the target behavior. Record a gap
when a fallback is still visible to the user.

| Action | What to compare with PPC |
| --- | --- |
| Start, change display mode and quit | One guest window, correct orientation, scaling and cursor hotspot, clean shutdown with the saved desktop intact |
| Move, click, drag and scroll | Cursor motion over a stationary frame, click position after scaling, button release outside the window, both scroll axes and game capture |
| Paste and drop | Pasteboard contents including line breaks, a file arriving as a file, and an optical image appearing in the tray. Record simulated typing or temporary volumes separately. |
| Run a game | Actual in-game resolution, scene and quality settings, time below 30 FPS, long frame gaps, audio discontinuities and matching visual effects |

Use [Epicycle](../../epicycle/README.md#design-notes) as the first
implementation reference for block-local register reuse, short NEON
sequences and page-aware branch dispatch. For the x86 implementation,
check fault and interrupt boundaries, address-space changes, partial
register writes and floating-point state against the unaccelerated guest.
See the [vector experiment](CPU-RESULTS.md#intel-118-vector-registers-and-shuffles)
and [game measurements](GAME-BENCHMARKS.md). A synthetic loop measures
the operation it exercises. Report whole-guest results independently.

## Initial boot probe

The first milestone is a repeatable x86 guest boot test on Apple silicon.
Run from this directory with Python 3 and NASM installed. Keep the checkout
on a non-boot volume or set PT_VM_ROOT to an existing directory on one.
The probes refuse to create VM state on the macOS startup volume.

- With standalone QEMU on PATH, run `python3 probe.py`.
- With UTM in Applications, run `sh test-utm.sh`. This compiles a temporary
  adapter using the Mac command line tools and UTM's installed QEMU 10.0.2
  framework. Other framework versions may have different entry points.
  Set UTM_APP to an absolute path for a different install location.

SeaBIOS loads a 512-byte boot sector from a temporary raw image on a Q35
machine with 2 GiB of RAM. QEMU TCG supplies the Core 2 Duo CPU model.
The probe checks CPUID for two logical CPUs per package, SSE3, SSSE3 and
long mode. The Snow Leopard target excludes SSE4.1, SSE4.2 and AVX.
The probe rejects a CPU that advertises any of those three features.
The same boot sector must reject a single-core configuration.
This checks advertised capabilities only. It does not start the second
processor or enter long mode. No existing VM disks or networking are used.

The UTM adapter also checks a disconnected Intel 82545EM, absolute
USB tablet selection and QMP input commands in a diskless EFI guest.
It runs host checks for display mode selection and preview geometry.
The standalone CPU probe remains independent of these checks.

## EFI and Snow Leopard diagnostics

See [EFI-TEST.md](EFI-TEST.md) for the graphics and HFS+ probe and the
read-only installer test. Both 10.6 Server and retail reach 64-bit Darwin
under TCG. The probe checks scheduler progress, root filesystem mount
and launchd startup, plus the framebuffer passed to Darwin. With a compatible
SMC configuration, both editions reached their graphical installer windows.
Retail also reached Setup Assistant from its installed virtual disk.
Set PT_WINDOW=1 for a local preview with tablet and keyboard input.
Run `sh boot-snow.sh` without arguments for the installer drop window.
See [file drops and clipboard setup](EFI-TEST.md#installer-drops-and-file-exchange).
PT_RESOLUTION selects the EFI framebuffer up to 1920x1080.
PT_NETWORK=isolated enables Intel Ethernet with private DHCP. The
default is no NIC. PT_VIDEO=ramfb enables a verified shared framebuffer
at 1024x768 and tries Metal for host presentation. Guest drawing remains
software-rendered. See [EFI-TEST.md](EFI-TEST.md) for the isolated echo test,
outbound NAT and GPU verification. Double-click `Test-Metal-NAT.command`
on an Apple silicon Mac with UTM and Xcode to require the hardware tests
and save a log in a new external VM test directory. It does not open an
installed disk. This checks host Metal and a local NAT challenge. Guest
Internet access and Quartz Extreme require separate guest tests.

The retail installer ran a visible
OpenGL 2.1 cube through Apple Software Renderer. Run `sh test-guest-gl.sh`
to check a new guest driver for Quartz Extreme and accelerated pixel formats.

Installation targets are
opt-in through PT_NEW_DISK_GIB or PT_TARGET. Boot a previously installed
PT_TARGET with `sh boot-snow.sh --installed` after the installer exits.

The [Intel Optics probe](optics/README.md) drives the existing Radeon
command processor from a disposable x86 boot program. It tests shared
memory, 2D fills, blend state and shader execution independently of the
OpenGL demo. A separate QEMU build also runs the commands through a
PCI device with interrupt delivery, DMA and full scanout verification.
Snow Leopard keeps the standard display by default. The optional
[RV530 installer experiment](optics/README.md#snow-leopard-driver-target)
can start the ATI controller, accelerator and framebuffer services. The
primary ATI display now reaches WindowServer draw submissions. The
reference executor completed 12 draws and 13 blits in a retail installer
boot before an unsupported R500 program stopped the command stream.
Guest hardware OpenGL, Quartz Extreme and Core Image remain unverified.

The [web proxy and graphics bridge tests](EFI-TEST.md#public-web-access-through-the-host)
cover public GET requests through a host proxy and a cube that sends OpenGL
quads to the host. With a disposable NAT installer, run
`python3 -B test-guest-http.py` to verify a CFNetwork download against
the host's SHA-256 digest. Add `--native` to test guest DNS and HTTPS
without this proxy. For a persistent guest proxy setting, start the VM
with `PT_NETWORK=nat PT_WEB_HOSTS=chatgpt.com PT_WEB_PORT=51525` and
set the guest HTTP proxy to 10.0.2.2 on port 51525. This only supports
public HTTP GETs to listed hosts. Use `python3 test-gl-bridge.py --reference --guest --library`
for the standalone cube with an optional per-process library. Use
`--compare` for [paired draw measurements](EFI-TEST.md#measuring-guest-pixel-submission)
or `--verify` for guest RGB readback. The library trims blank columns in
eight-row bands by default. Use `--compare --bands` to measure this
against the previous single rectangle. To benchmark gradient compression,
run `python3 test-gl-bridge.py --reference --shapes --compare-runs`. Run
`python3 test-gl-bridge.py --reference --parity` to compare three smooth
triangle scenes against Snow Leopard's local renderer.
Use `python3 test-gl-bridge.py --reference --benchmark --shapes` for a
[240-frame comparison](EFI-TEST.md#fixed-work-opengl-comparison) without
the animation's intentional waits. Omit `--shapes` for the cube.
Use `--offscreen` or `--host-display` to keep rendered images on the host
and skip guest pixel submission. See [host presentation](EFI-TEST.md#host-presentation-and-offscreen-throughput)
for the readback limitations and measurements. The opt-in
[desktop overlay](EFI-TEST.md#desktop-overlay-for-the-opengl-demo) places
the host image at the guest-reported window position, even when only
part of the demo is visible. Metal hardware execution,
visible host presentation and Quartz Extreme remain outstanding.

The Intel experiment runs separately from the PowerPC launcher. No Apple
installer files or firmware binaries are included.

## x86-64 to ARM64 translator experiment

Run `sh test-jit.sh` on Apple silicon with native Python 3, NASM, Clang
and UTM installed. If both Homebrew architectures are installed, put
`/opt/homebrew/bin` ahead of `/usr/local/bin` on PATH. The harness uses
the same non-boot workspace check as the installer tests. It creates its
own disposable boot sector and never opens an existing VM disk.

The JIT runs only on Apple silicon macOS. The default local build uses
`-arch arm64 -mcpu=native` and prints the CPU target selected by Clang.
Run `PT_JIT_CPU=apple-m1 sh test-jit.sh` for a baseline build on newer
hardware. This tests the baseline compiler target on the current Mac.
Actual per-generation timings require separate machines.

The compiler target affects the C translator and harness. The emitted
instructions are selected by the translator itself and currently use a
shared M1-compatible path with NEON, FlagM and paired GPR loads/stores.
Eight LDP/STP instructions transfer the eight guest registers in and out of
the generated block. Keep guest CPUID fixed across host generations.

`jit/translate.c` decodes actual x86 machine code and emits AArch64
instructions. `jit/run.c` executes the resulting function via MAP_JIT.
The standalone tests use a separate QEMU reference process. The private
Snow Leopard installer can also use the [shared NEON emitter](jit/pt-neon.h)
directly inside QEMU translation blocks with
[PT_SNOW_JIT=1](optics/README.md#arm64-vector-translation).
QEMU still manages the system, memory and block cache. The standalone
counted-loop and whole-function execution engines remain separate.

The counted-loop input is at most 128 bytes and ends with one counted loop. Optional
blocks before the loop may end with forward short JMP or Jcc. Each body accepts
register forms of ADD, SUB, XOR, AND, OR, MOV, CMP and TEST
on RAX, RCX, RDX, RBX, RSI, RDI, R8 and R9 and their low 32-bit counterparts.
The loop counter is read-only until SUB RCX,1, DEC RCX or DEC RSI
followed by a short JNZ to the loop header. Both DEC forms require a
terminal RET. The runner bounds the counter to 1–100,000,000 and keys
the cache by counter register as well as code. It rejects a cached
prefix that could now overwrite a newly selected counter.

The translator also accepts 64-bit register CMOVB and CMOVA and
multi-byte 0F 1F /0 alignment NOPs. A 64-bit IMUL with a memory source
is supported immediately before DEC in a leaf. ARM SMULH and MUL produce
the signed 128-bit product. Comparing the upper half with the sign
extension of the lower half gives the carry flag that DEC preserves.
This restriction prevents a branch from consuming undefined IMUL flags.

The decoder accepts all 16 short conditional jumps to later instruction
boundaries in the same block, including its terminator. A backward pass
determines whether either successor needs flags. ARM NZCV carries the
signed comparison state. CFINV on Apple silicon normalizes carry to the
inverse of x86 CF where needed. Parity uses the low byte of the last
result. The harness rejects reads of undefined flags. Registers
and the memory window are live at exit.

The first SSE2 operations on XMM0 through XMM2 are packed integer ADD
and SUB at 8, 16, 32 and 64 bits per lane, PXOR, PAND and POR.
The shared emitter also handles low and high integer unpacks at all
four lane widths and rounded unsigned byte and word averages. SSSE3
PSHUFB uses NEON TBL with each index masked by 0x8f. This preserves
high-bit zeroing while ignoring bits 4 through 6. The test covers all
256 possible control bytes. SSE4.1 and later are outside this target.

### Translation cache and direct links

Each native runner owns a single-threaded 64-slot cache in one MAP_JIT
mapping. A slot records its guest byte offset, source bytes and length.
Each dispatch validates the entire chain before entering generated code.
Changing a block or evicting it unlinks all incoming branches before its
slot can be reused. Call `cache_invalidate` for explicit byte-range
invalidation. Empty ranges have no effect. Data writes to the separate
RAM array cannot overwrite code.

The final JNZ displacement identifies the loop header. The dispatcher
validates both arms of each forward branch in guest address order. A join
splits the fallthrough path at the next known target. Each prefix consumes
at least two bytes, so at most 61 blocks fit. A local conditional hop picks
one of two direct ARM64 branches. Invalidating a destination removes every
incoming link. The last graph can be reused after an exact byte comparison.

Registers and the supported flags cross these links in ARM registers,
including W11 for parity. XMM values pass through the state array.
A flag consumer requires a producer on every incoming path. On loop
reentry the decrement produces fresh flags. The final loop is the only
back edge. Indirect jumps and arbitrary cycles remain unsupported.

`jit/test_cache.c` tests changes to guest bytes, invalid replacements,
partial invalidation, relinking, slot reuse and fault offsets. It times a
three-block program over 101 trials. Cold timing starts after invalidation
and includes lookup, translation, publication, linking and execution.
Warm timing uses the median of 101 batches of 1,000 dispatches divided by
1,000. Each dispatch resets the fixture, checks the source bytes, runs the
chain and verifies the result. Both reuse the same mapping. The difference
measures translation reuse for this short program.

### Guest memory window

The harness maps guest bytes 0x6000 through 0x60ff to a 256-byte array
initialized to 0 through 255 before every run. The translator accepts
32-bit and 64-bit MOV loads and stores and ADD, SUB, XOR, AND or OR
with a memory source.
The address uses a supported base GPR, an
optional scaled index (1, 2, 4 or 8) and a signed 8-bit or 32-bit
displacement. It allows unaligned transfers. RIP-relative and absolute
addresses, narrower operands and vector memory operations are unsupported.

The generated code subtracts 0x6000 from the effective address and checks
the unsigned offset against 256 minus the transfer width. This checks both
bounds before accessing host memory. It saves and restores NZCV if a later
branch needs those flags. Invalid transfers stop the runner with status 3
and the instruction byte offset. The harness discards the failed run.
This does not model x86 page faults, paging or MMIO.

This is a subset of the Core 2 instruction set. Full RFLAGS,
floating point, 32-bit execution mode and OS support are still missing.
Using 32-bit operands in long mode tests zero extension only.

### Verification

From this directory run both compiler targets on a Mac with UTM and NASM.

```sh
PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin sh test-jit.sh
PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin PT_JIT_CPU=apple-m1 sh test-jit.sh
```

The script exits on the first failure. Check the final comparison counts,
the per-guest continuation checks and the cache assertions separately.
The Python reference and QEMU cases overlap. Do not sum them as independent
tests. Each invocation also compares 541 cooperative continuations against
QEMU-only controls. Both builds run on the same physical Mac.

For an extended run with 8,192 calls per guest and 250,000 randomized
worker requests, use the same command with these environment variables.

```sh
PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin PT_JIT_PASSES=512 PT_JIT_REQUESTS=250000 sh test-jit.sh
```

`PT_JIT_PASSES` selects 1–4,096 repetitions of a 16-call schedule.
The default is 16 passes, or 256 calls per guest. `PT_JIT_REQUESTS`
selects 1–1,000,000 requests through one resident worker, default 2,048.
The model streams one request at a time to keep memory use bounded.
Set `PT_JIT_BATCH_GROUPS=64` to compare 16,384 callbacks at each batch
width. Valid values are 1–512 groups of 256 callbacks, default 4 groups.
The workloads are independent. The cooperative guest tests include
serial I/O. To run just the cache checks and the in-process comparison,
use the following command.

```sh
PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin PT_JIT_TIMED_CALLS=4000000 sh test-jit.sh --in-process
```

`PT_JIT_TIMED_CALLS` accepts 1–16,777,216 invocations and defaults to
1,000,000. Use a multiple of 64 for equal totals in both loop layouts.
The shared loop rounds down to complete groups with a minimum of one.

### CPU workload comparison

Run the isolated CPU suite on Apple silicon with UTM and NASM. The test
runner uses the same disposable non-boot storage as the differential suite.

```sh
PT_CPU_ROUNDS=10 sh test-jit.sh --cpu
```

Each round rotates the workload order. Alternate rounds reverse engine
and layout order. Each engine discards a warmup and reports five samples.
The default is one round, with 1–10 allowed. See [CPU results](CPU-RESULTS.md)
for a measured example and the limits of this comparison.

The five kernels in `jit/cpu.asm` run as x86-64 on both engines. The
direct layout repeats the routine from each engine's harness. The grouped
layout moves repetition into identical guest code, calling the routine
32 times per outer invocation (twice for CRC to stay inside the branch
budget). Both layouts do the same amount of useful work. Each replay
checks all 400 bytes of exposed state against QEMU. Python models and a
known ChaCha quarter-round vector check the arithmetic. The two longest
scalar reference values are precomputed with `model` in `jit/cpu.py`.

The whole-function translator now accepts register ADD and AND plus
immediate register ROL, ROR, SHL and SHR for 32- and 64-bit operands with
nonzero masked counts. Shifts and rotates require an immediately following
supported operation that replaces the arithmetic flags. Other forms
still fall back.

### How to read the measurements

NASM assembles each loop once. The runner translates the resulting bytes
and a bare-metal guest includes the same bytes verbatim in long mode.
The harness compares all six final registers against a Python reference
for 64 reproducible programs, including eight also run in QEMU. It checks
22 invalid inputs and 49 out-of-window accesses. QEMU comparisons cover
92 flag and branch cases, 41 vector cases, 35 memory cases, 15 linked cases and each of
seven benchmarks at 1, 31 and 20 million iterations. The guest returns
six GPRs, three XMM registers and all 256 memory bytes for comparison.

For the QEMU comparisons only the long runs are timed. Each process warms up once and reports
five samples. Translation, VM startup and final result transfer are
excluded. The native runner times a warm dispatch including cache lookup. QEMU time is measured
on the host between debug port markers, including register reloads,
RAM initialization between samples, port I/O and host scheduling noise.
The specialized translator keeps guest registers in ARM registers and
skips unused flags. The indexed loop cycles through 32 aligned slots.
The fixed-address loop updates an unaligned 64-bit value and an aligned
32-bit value. Both fit in L1 cache. TCG also handles full system execution.
These ratios apply only to these loops.

Three runs at commit 5189ab8 on an Apple silicon Mac Studio with UTM QEMU 10.0.2 gave
the following medians of the three per-run medians, in milliseconds.

| Loop | ARM64 JIT | QEMU TCG |
| --- | ---: | ---: |
| Indexed memory | 13.32 | 85.58 |
| Fixed-address memory | 14.66 | 133.27 |
| Packed integer shuffle and arithmetic | 80.52 | 428.72 |
| Conditional branches | 13.25 | 55.59 |
| Dependent arithmetic | 53.81 | 54.29 |
| Independent arithmetic chains | 19.10 | 31.94 |
| Mixed 32/64-bit operations | 45.98 | 67.36 |

### Cooperative routine handoff

`test-jit.sh` boots a three-sector guest for each single routine. The guest
sends its own code and a 392-byte frame over COM1 by default. The frame contains
RFLAGS, eight GPRs, four XMM registers and the 256-byte memory window.
A persistent JIT worker runs a private copy. The host compares all 256
returned RAM bytes with the input. When they match, the guest receives
`R` and only the 136 bytes of flags and registers. A memory change
requires `N` and the entire frame. The guest echoes the command and
always sends its full continuation frame. On success the guest restores
the returned state, skips the original routine and executes a continuation
in QEMU. On rejection or a bounds fault the guest executes the original
routine with its untouched input. The harness compares all four entry
and continuation frames with a second boot running entirely under QEMU.

The letters in each result identify the route per invocation.
C means translation, H means cached execution, Q forces a QEMU control,
U indicates unsupported code and F indicates a bounds fault. The guest
resets the loop counter for each call and carries the other results forward. The counted-loop worker
reconstructs the arithmetic flags of the final decrement from one to
zero. DEC preserves the previous carry, while SUB clears it.

The harness also compiles `jit/mix.c` and `jit/fold.c` for x86-64 macOS 10.6 with Clang
and runs the original Mach-O text bytes. It checks the expected encoding
before use. The first two arguments are intentionally unused. The guest
handles the CALL/RET boundary and the translator recognizes a terminal
RET only for this bounded leaf form. There is no general stack emulation.
A Python calculation independently checks the returned value after the
guest continuation and the arithmetic flags for two step sizes. The fold
cases use a pointer in R8 to sum or XOR 32 words from guest RAM. Each
function is compiled for Core 2 with size optimization. Code generation
changes may require reviewing the fixture against newer Clang output.

### Ordinary C arguments

`jit/reduce.c` uses the standard first three x86-64 macOS argument
registers RDI (array), RSI (count) and RDX (seed). Nine variants cover
seeded and zero-seeded sums, subtraction, XOR, AND, OR, unsigned min and
max, and multiplication. The suite checks registers, XMM state, RFLAGS
and memory against QEMU. A separate native test checks 49 signed
products against 128-bit arithmetic and changes counters under cache reuse.

Each variant runs at `-Oz` and scalar `-O2` with loop unrolling and both
vectorizers disabled for the latter. These cases traverse 32 words in
reverse. Python independently checks the rotated return value and final
arithmetic flags.

### Optimized leaf functions

All nine variants also run at default `-O2` for Core 2. The fixture pins
the original text by SHA-256. The AND variant needs a constant outside
the text section. The fixture resolves one checked SIGNED1 relocation
and includes the aligned 16-byte literal in the guest and cache image.
This is specific to the tested object layout. Review changed compiler
output before updating the hashes.

The separate `--function` worker accepts up to 192 bytes. It decodes the
whole image, validates short branch targets against instruction boundaries
and emits a shared return path. Single-function requests use guest PC zero
in the separate function cache. The worker tracks arithmetic flags across branches
and lowers supported packed operations and shuffles to NEON. Memory reads
stay within the same 256-byte window. A guard rejects the 4096th visit
to a backward branch instruction. No guest registers are written back on
a fault or rejection. The guest handles the outer call and return.

The arithmetic suite compares 5,064 ADD, CMP, NEG and DEC cases against
Python at 32 and 64 bits. It checks the result and all six arithmetic flags,
including carry preservation across DEC.

Each single-function optimized guest runs lengths 32, 7, 31 and 1 in order. The second
call stays in QEMU. The other three cover the main loop, a remainder
and the small-input path. Separate direct worker tests check all 32
lengths against Python for each variant, verify unchanged RAM and
require a bounds fault at length 33. An extra guest runs a cached sum
with length 33, falls back to QEMU for that call and reuses the cached
translation for length 1. Its full four-call trace must match QEMU.

### Multiple functions in one guest

A seven-sector guest runs 31 calls across five addresses in one boot.
The schedule selects the destination PC, source image, length and element
count. The guest copies the selected code into RAM and reports its PC and
bytes over COM1. The host checks both against the schedule. A single
`--dispatch` worker receives a one-byte length, little-endian 64-bit PC,
392-byte frame and code for each native attempt. The guest calls the same
address directly on fallback. A separate QEMU-only boot supplies all 31
entry and continuation frames. Python checks each returned value as well.

Four function slots share the executable arena with the counted-loop cache.
A hit requires an exact match on mode, PC, length and all bytes including literals.
Changing an image retires the old translation at that PC even when the new
code is unsupported. A successful new translation replaces the least recently
used entry when full. The fixture covers all nine optimized reductions, a
same-length replacement, duplicate code at distinct PCs, an out-of-window
read and seed changes using BSWAP RDX, BSWAP EDX and an unsupported
ROL RDX,1. BSWAP emits ARM64 REV and preserves arithmetic flags. The
32-bit form clears the high half. Tests compare 256 full frames and
reject 256 requests targeting unmodeled registers. The unsupported
call runs in QEMU and the restored function must compile again.

`jit/test_dispatch.py` models 4,096 requests independently with a Python
ordered dictionary. It checks the route and every returned byte, including
for addresses with identical low halves. Native tests cover overlapping
range invalidation, the final byte of the address space and wrapping images.

### Local calls and returns

The opt-in `--stack` worker extends the addressed request format with
RBP after RDI. Both ends use a 400-byte frame and 144-byte register
section in this mode, `--linked` and `--linked-resident`. Other workers
retain their existing layouts.
Stack mode accepts
direct near CALL rel32, indirect CALL and JMP within one 192-byte image, RET and 64-bit register
PUSH/POP for the original eight GPRs plus RBP. Each call consumes one unit of the
same execution budget as a backward branch. The decoder checks target
boundaries. Returns select only known continuations using direct ARM64
branches. The guest stack holds full x86 return addresses.

The guest sets RSP to 0x6100 before the outer call. The fixture mirrors
its return address at 0x60f8, leaving 15 eight-byte slots from 0x6080
through 0x60f7 for local returns and saved data. A bit per slot distinguishes
the two. Popping a return address as data, returning through a pushed value
or exceeding the window faults the request. The worker commits its private
state only on balanced exit. RSP arithmetic is limited to supported frame
adjustments. The single-image worker falls back for external calls.

For indirect CALL (FF /2) and JMP (FF /4), the worker reads a full guest
address from a register or checked memory before changing RSP. A shared
dispatcher compares the guest offset against decoded instruction starts
and branches directly to matching ARM64 code. Unmatched targets fall back
to QEMU with the original frame. Indirect jumps also consume branch fuel.

`jit/callback.c` tests register, pointer-slot, indexed, tail and spilled callbacks
with and without frame pointers. The guest changes targets between cache
hits and tries a QEMU-only target before returning to local code.
The indexed test also reads the first slot outside the worker window.
QEMU can read that slot and resume the guest. The Python stack oracle
checks 6,144 indirect calls and jumps across all eight supported base and
index registers, four scales and three displacement sizes. Each encoding
uses two valid targets, a mid-instruction target and an invalid load.
Cache tests cover 95 indirect call sites, truncated encodings, malformed
destinations, stack-relative operands and rollback after faults.

`jit/caller.c` exercises nested local functions sharing a callee at `-Oz`
and `-O2`. The harness verifies the object bytes, symbols and Mach-O
branch relocations before resolving them. It checks registers and saved
stack words against Python and the complete frames against QEMU. Recursive
calls exercise overflow, QEMU fallback and reuse of the same cached code.
`jit/test_stack.py` checks 512 cold and cached frames at eight nesting
depths, including return addresses above 4 GiB.

`jit/array_caller.c` calls a separate sum function, byte-swaps its result
and adds seven. The size-optimized build uses the scalar sum. The default
`-O2` build calls the vectorized sum, including its scalar remainder loop.
Both use the first 128 bytes of the RAM window for the input array and the
upper half for the stack. QEMU and Python check lengths 16, 4, 13 and 1.
The guest makes one handoff for the entire caller and callee.

### Calls between separately translated functions

The opt-in `--linked` worker accepts up to four nonoverlapping images of
1–192 bytes each. Each request starts with a little-endian 64-bit entry PC
and a one-byte count. Each record contains a 64-bit guest PC, a one-byte
length and those code bytes. The 400-byte stack frame follows the last
record. All images must translate before execution. A missing destination
or unsupported replacement sends the entire invocation back to QEMU.

Each image has its own cache slot. Direct rel32 calls, indirect calls and
indirect tail jumps can cross images at a registered entry. A rel32 call
known to leave the image skips the local indirect target scan. The generated
ARM64 dispatcher compares full guest addresses and branches directly to
the body, preserving live registers, stack tags, flags and the shared
execution budget. A separate return dispatcher accepts only decoded CALL
continuations. A changed image, eviction, range invalidation or change in
visible slots forces a rebuild before execution. A cached image omitted
from the request is unreachable.

The QEMU fixture splits pinned Clang callers at reviewed entry points.
It compares nested calls, callbacks and same-address code replacement
with QEMU-only runs. The latter changes a callee, substitutes a valid
guest ROL that requires fallback, then restores and reuses native code.
Worker tests cover both rel32 limits, 380 continuation sites across four
images and 15 malformed requests.

### Resident linked functions

`--linked-resident` uses the linked request format. A nonzero image
count publishes a complete directory. A zero count reuses the active
directory with just the 64-bit PC and 400-byte frame following the usual
wire layout (PC, count, frame). Reuse skips byte comparisons. The caller
must republish when code or visibility changes. A rejected replacement,
eviction or overlapping invalidation disables reuse until the next
successful registration. Unknown entries fall back. The original
`--linked` worker still requires code on every request.

The cooperative fixture copies from immutable source images. It sends
a one-byte length and code over COM1, using length zero when the guest
PC, source offset and length match the prior turn. The harness tracks
published guest code separately from the worker directory because a
QEMU-only turn can change the code. It checks the resulting frames against
a QEMU-only boot. Only code traffic shrinks here. The guest still sends
the full input frame and continuation. A separate Python model checks
2,048 requests with changing targets, missing entries, rejected code
and memory faults.

The warm CALL timing compares the same 18 guest bytes as one image,
two revalidated images and two resident images. It reports median
nanoseconds per invocation across 31 samples of 10,000 calls in rotating
order. It includes lookup and private state copies. It excludes initial
translation, serial traffic and QEMU. The test checks equal final states
and verifies that no path retranslates or relinks during timing.

### Long runs and selective frame transfer

`jit/soak.py` boots the same schedule three times. The first run uses
only QEMU. The second uses the resident worker with complete input and
continuation frames. The third enables selective transfer over COM1.
Each boot retains the guest registers and RAM across schedule wraps.
Each native run retains its worker and cache. The previous rotated return
value feeds the next invocation. The schedule changes a callee on a
QEMU-only turn, tries a target beyond the directory, reads beyond the
worker RAM window and replaces valid code with a QEMU-only instruction.

All three runs must agree on every 400-byte input and continuation.
Starting with the first input, a Python model checks the arithmetic
flags, registers, saved stack words and unchanged bytes in each result.
It also predicts the entire next input. A mismatch reports its turn,
phase, byte offset and differing eight-byte word. Both worker runs must
follow the expected compile, cache hit, control and fallback routes.
The 541 shorter continuation checks are separate.

The compact guest sends a 64-bit little-endian mask followed by changed
eight-byte words in ascending order. Bits 0–49 cover flags, registers,
vectors and RAM. The first input and every 64th call thereafter send
all words. The reference is always the last frame sent by the guest.
The host may send a `D` reply relative to the current entry frame if it
is shorter than the normal reply. Neither applying a reply nor falling
back changes the reference until the guest sends its continuation.

`jit/test_frame_delta.py` exercises all 50 positions, empty updates,
random changes and full refreshes against an independent encoder.
The test guest returns both the compact representation and its actual
frame bytes. The frame stays data throughout this test.

The wire counts include both serial directions, headers and code.
The worker pipe still carries full state. The printed elapsed times
include QEMU startup, serial I/O and Python coordination. They measure
this test harness only.

### Bounded batches and partial completion

The cooperative guest can explicitly request 1–64 invocations of the same
entry. Each invocation consumes the preceding return state unchanged.
Use this mode only when no guest instructions, code changes, I/O or
interrupt checks are needed between invocations. The fixture provides
the boundary. The emulator does not discover eligible loops in a running OS.

The `--linked-batch` request is the resident linked format with a one-byte
invocation limit immediately after the little-endian entry PC. The next
byte is still the image count. Zero images reuse the active directory.
A response starts with the normal status byte and a completed count.
A nonzero completed count always carries the 400-byte frame, even on
an unsupported target (`U`) or memory fault (`F`). A zero count carries
no frame. The caller must consume both fields before interpreting the reply.

The cache validates the entry once. Each invocation has a fresh branch
budget and stack sentinel. The worker keeps arithmetic flags in native
form and saves a checkpoint before each call. A failed call restores its
checkpoint, including stack writes. The guest applies the last completed
frame and runs the remaining invocations in QEMU starting at the same
entry. This restarts the failed invocation from its beginning. A completed
invocation is never replayed. The mechanism depends on all writes being
confined to the private state and memory window.

`jit/test_batch.py` tests all 64 lengths and each possible stopping
position for a failed load and a missing target. `jit/test_cache.c`
compares 16,384 batches with individual calls whose branches depend
on the previous carry flag. The warm timing uses 21 samples of 16,384
invocations at each width, rotating the order and excluding I/O.

`jit/batch.py` runs pinned Clang callers at `-Oz` and `-O2` in three
linked images. It checks nested return addresses, saved registers,
arithmetic flags and RAM against Python and QEMU. A separate callback
fixture changes code and injects late faults and unsupported jumps.
It verifies the exact completed state before QEMU runs the remainder.
A seeded schedule varies batch sizes and code versions for 120 batches
per group, up to 1,920 batches. This changes the starting callback index
between requests and tests recovery after different amounts of work.

The throughput fixture keeps the x86 code, inputs and total number of
calls fixed. It compares widths 1, 4, 16 and 64 against QEMU at the same
width and against the matching input and result of the single-call trace.
The reported COM1 totals count both directions. Elapsed time includes
guest startup and serial synchronization. Compare each worker with its
same-width control before drawing conclusions about host CPU speed.

### Selecting an entry after each return

`linked_chain` calls a host selector before each of up to 64 invocations.
The selector sees the committed register and RAM state, arithmetic flags
and completed count. It can yield or invalidate code. Only entries in
the current directory may run, and each lookup follows the selector.
A failed call leaves the last committed state available for fallback.

The `--linked-chain` test worker uses the batch wire format. Its PC
anchors the image. Bit 3 of RAX selects the caller at offset 0 or 64.
Both callers perform an indirect call and leave distinct return PCs
on the stack. The guest makes the same choice on fallback, preserving
flags and resuming at the first unfinished call. The test compares
partial returns with a separate single-call QEMU trace, changes a shared
callee and tests both late memory faults and guest-only targets. This
policy is specific to the cooperative fixture. Ordinary guest code
still runs entirely under QEMU.

### Returning to native execution after one fallback

The optional NASM `RETRY` fixture runs only the first unfinished call
in QEMU and resubmits any remaining calls from the same immutable row.
Each handoff therefore makes progress even when the worker completes
zero calls. The guest retains the outstanding count separately from
guest registers and republishes the code only when needed.

`check_retry` compares this policy with completing the whole remainder
in QEMU. A separate QEMU run reports every single return for comparison
with worker inputs, completed prefixes and guest continuations. In the
448-call schedule, native coverage increased from 120 to 376 calls.
Handoffs increased from 24 to 92 and COM1 traffic from 4,836 to 11,300
bytes. This exercises recovery at the cost of more serial round trips.
The fixture leaves the original whole-remainder policy available.

The retry fixture can also double its local window up to a configured
cap of 1, 2, 4 or 8. A new row or any native progress resets the window.
`AFTER` sets how many consecutive empty replies precede the first
doubling. Each run is clamped to the remaining calls. All policies use
the same guest layout so the outer return address stays comparable.

For sustained misses the eight-call cap cut 164 handoffs to 52. In a
separate 80-call trace where support resumes mid-window, native coverage
fell from 58 to 52 calls. Waiting for four empty replies retained all
58 and still cut the sustained case to 62 handoffs. These thresholds
are test cases. No guest-independent optimum is assumed.

### Resident request replay

Run the retry tests separately with five boots per policy to rotate the
launch order and print medians. `PT_JIT_RETRY_ROUNDS` accepts 1–25, with
one pass by default. The full suite also includes these tests.

```sh
PT_JIT_RETRY_ROUNDS=5 sh test-jit.sh --retry
```

The live measurement includes worker and QEMU startup, guest execution,
Python and serial transfers. Each policy runs against a separate QEMU
control that returns every call. The test verifies both the last native
return and the state after the guest completes its local window.

`jit/replay.py` groups the recorded inputs by immutable code version.
`--replay` accepts one linked directory with its 64-bit anchor followed
by a little-endian 16-bit row count (1–256). Each row has a one-byte
limit (1–64) and a 400-byte input frame. One warm pass installs code.
Five timed samples repeat the trace with at least 65,536 attempted calls
per sample. Output includes a 32-bit repetition count, five 64-bit
nanosecond durations, and the status, completion count and full frame
for every row. Zero progress must preserve the entire input. A compiled
entry becomes a cache hit on replay.

Reported replay time sums the per-version median times normalized to
one trace. It includes state copies, entry selection, translated work
and failed attempts. It excludes QEMU fallback, guest scheduling,
directory changes, serial transfers and Python. Results measure native
request costs only. Subtracting them from live time cannot isolate
the cost of a single context switch.

### Warm handoffs with serial or shared frames

Run the steady-state fixture separately with six boots per combination
to rotate every policy and transport through each launch position.

```sh
PT_JIT_STEADY_SAMPLES=9 PT_JIT_STEADY_ROUNDS=6 sh test-jit.sh --steady
```

Each boot uses a new worker and one immutable directory. Discard the
first 64 calls, then take 3–64 windows of 64 calls each (default 5).
The fixture supports 1–10 rounds (default 1). Inputs persist between
windows. Each policy sees the same call sequence, checked against a
separate QEMU-only guest reporting every return. The three workloads
have isolated misses, groups of four misses, or only misses. The last
one measures unsuccessful attempts to enter native execution.

Elapsed time runs from receipt of one complete window to receipt of
the next. It includes QEMU execution, Python, synchronization, worker
requests and frame transfers. The worker measurement covers writing
the request through reading its reply, including pipe latency. Both
exclude startup and shutdown. Each summary includes the median and
interquartile range, followed by the individual samples. Compare
equal native counts when interpreting timings. Immediate backoff can
skip supported calls.

Serial mode uses the existing delta protocol. Mapped mode creates a
disposable 64 MiB QEMU RAM file inside the non-boot test directory.
The host maps only the first 32 KiB. The guest publishes the 400-byte
input at `0x5f70` and waits for the host command. The host replaces
that frame only for a completed native prefix. Before acknowledging
the command the guest saves the continuation at `0x7000`, separate
from the next input. COM1 still carries synchronization, entry PC,
width, code publication and the completion count. Reported wire bytes
count COM1 traffic only. The guest and worker cooperate explicitly.
This mode never maps an installed VM.

The suite rejects mismatched transports, limits and code, checks
temporary-file cleanup on errors and compares both transports across
a 336-call sequence with live code changes and fallback recovery.

### In-process execution and timing

`linked_slice` lets a single-threaded native caller run a resident entry
with a total invocation limit and a polling interval of 1–64 calls.
It installs any supplied directory before the first poll. A nonzero
poll result yields at a balanced call boundary. The completed count
tells the caller how many invocations to subtract on resume. Each new
interval looks up the entry again, so invalidation during a poll stops
execution until the caller supplies a valid directory. A fault restores
the last completed call even if several intervals have elapsed.

This interface assumes repeated invocations with no intervening guest
work. It does not deliver hardware interrupts or observe writes to code
automatically. The caller owns code invalidation and the choice of safe
execution boundaries. The tests exercise every polling interval, a
directory replacement during a pause and 130 load fault positions.

`jit/in_process.py` builds the callback table and four pinned Clang
workloads. They cover nested calls and a 13-word sum at `-Oz` and `-O2`.
The optimized sum includes a vector loop and a scalar remainder. The
last result feeds the next iteration. All 400 bytes of the final frame
must match a separate Core 2 QEMU boot, including flags, vector state,
saved return PCs and the RAM window. Short runs check 1, 63, 64 and 65
calls before the longer measurement.

The native runner reads the directory and initial frame once, warms up,
then measures five runs with the macOS monotonic clock. It rejects any
retranslation, relinking, state divergence or premature exit. It reports
the samples and final frame only after timing ends. Python and COM1 are
outside the native execution loop. The QEMU guest runs independently,
with host timestamps on debug-port markers between samples. Its times
include the guest loop, state reset and marker overhead. No guest disk
or serial transfer occurs inside the repeated call loop.

The first comparison varies the native polling interval between one
and 64. No poll callback is installed in the timed test. The second
comparison gives both engines the same x86 loop around 64 calls, including
a saved counter, direct call, decrement and conditional branch. This
amortizes differences between the outer harnesses. Both report median
nanoseconds per inner invocation. These fixtures measure supported CPU
operations in private memory. Snow Leopard still runs under QEMU.

### Stack locals

Stack mode accepts positive multiples of eight up to 120 bytes for
`SUB RSP,imm8` and `ADD RSP,imm8`. Aligned 32-bit and 64-bit accesses
use RSP alone or a signed byte displacement. The stack tags prevent
an access or release from crossing a saved return PC. Negative offsets
can use the part of the x86-64 red zone within the same bounded window.

`jit/locals.c` keeps three values on the stack across a nested call.
`jit/redzone.c` uses adjacent 32-bit locations below RSP. The suite
compares both fixtures with QEMU and checks 1,440 combinations of
allocation size, offset and width against an independent Python model.

`jit/byref.c` passes a local variable to another function by address.
Copying RSP to a modeled register produces a guest address. A 64-bit
store through a plain base register in stack mode must point exactly
at an aligned, allocated data slot in the current frame. Tests try each byte
address in the window, a pointer after release and a pointer to the outer return PC.
The callee reads its argument through the existing checked RAM path.

### Frame pointers

The stack worker supports the standard PUSH RBP and MOV RBP,RSP
prologue, signed byte offsets for RBP-based loads, stores and LEA,
and POP RBP. Both LEAVE and MOV RSP,RBP followed by POP RBP can
discard allocated locals. The restored stack pointer must identify an
aligned data slot in the current frame. Frame access checks the full guest address, alignment and
nearest return PC. A direct RBP reference may use the bounded red zone.
Stores through a copied pointer require allocated space.

`jit/frame_cases.py` pins nine Clang objects built with
`-fno-omit-frame-pointer` and predicts the saved RBP chain and return
addresses independently of QEMU. Tests cover nested calls, stack locals,
by-reference arguments, array reductions and red-zone spills. The direct
worker suite checks 1,176 RBP cases, including unaligned accesses, signed
displacement limits and high addresses sharing the same low bits.
Another 180 cases cover all 15 stack depths with LEAVE and both register
encodings of MOV RSP,RBP. QEMU tests check that arithmetic flags survive
frame teardown. Invalid restores must leave the original state intact.

### Result-driven calls

Two more boots give the guest four resident function addresses and a
starting seed. After each call the guest rotates the return value left by
seven, uses it as the next seed, and writes the original value into one
of 32 array positions. Bits of the seed select the next function, element
count and write position. The seeds differ by one bit. Both start with
the same function and must choose different second calls.

The fixed-image guest registers its four functions once per boot. The
host checks the directory and code against the build before forwarding
them to the `--resident` worker. Registration starts with a one-byte
entry count. Each record holds a little-endian 64-bit PC, one-byte
length and exact code. Overlapping and wrapping ranges are rejected.
Requests then carry only the PC and input frame. Unknown addresses
fall back to QEMU. This mode assumes immutable code until reset.
The mixed guest continues to send current bytes on every call.

Python predicts both 32-call paths independently. It checks each address,
seed, element count, input array and return value. The guest receives no
call schedule. Every entry and continuation frame is also compared with a
QEMU-only boot, including calls following a fallback.

The harness counts serial payload bytes in both directions, including
registration, acknowledgements and verification frames. It calculates the
full-transfer baseline from the same calls and fallback decisions.

| Starting seed | Full code and RAM | Registration and compact replies | Reduction |
|---|---:|---:|---:|
| `0x163456789abcdef0` | 40,882 | 29,844 | 27.0% |
| `0x143456789abcdef0` | 40,110 | 29,572 | 26.3% |

This requires explicit cooperation from the test guest. The COM1 round
trip is for checking correctness. It does not intercept Snow Leopard,
replace TCG inside UTM or measure an integrated engine's speed.
