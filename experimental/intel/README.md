# Intel Mac experiment

## Snow Leopard desktop settings

Open Settings on a stopped machine. Choose **Graphics memory** (64, 128
or 256 MiB, default 64), the preferred boot display, **CPU Speed** (live-adjustable
via **Machine → CPU Speed…** or the viewer's Dock menu, using `PT_CPU_SPEED` and
`PT_CPU_STEPS`), networking and web mode. **Save** keeps those choices without
starting the machine. Drag a machine within the Snow Leopard section to reorder it.
**Remove from List** leaves its files intact. The launcher and Snow Leopard viewer
follow the seven-language interface (`en`, `de`, `es`, `ja`, `pt-BR`, `ru`, `zh-Hans`)
and use the Snow Leopard emblem (`assets/guest-snow-leopard.png`) in the sidebar and Dock.

**3D Graphics** defaults to **As the System Draws** (native resolution).
The 1.5× and 2× choices increase each dimension of eligible render targets.
For 1080p games with multisampling, use native resolution and 256 MiB
graphics memory to reduce render target pressure. Reduce the game's
sampling level if frame pacing suffers.

With automatic tools installation (`PT_SNOW_TOOLS_AUTO=1`, the launcher's
default) the viewer puts the sharing helper on the startup disk before Snow
Leopard starts, and replaces an outdated one there, so nothing is typed into
the guest. A helper a guest user installed replaces itself over the sharing
channel. Only when the disk cannot be written from outside (it was not shut
down cleanly) is the helper installed through the guest keyboard. You can
also use **Sharing → Install Sharing Tools in Snow Leopard…** (or open
**PTTOOLS → Login.command** inside the guest). Wait for **Sharing ready**.
In **View → Fit**, **Resize Desktop with Window** asks Snow Leopard to
switch to the closest available mode when resizing ends or full screen
changes. **View → Desktop Resolution** selects a mode directly. The panel
and guest driver determine which sizes are available. Without updated
tools the viewer scales the current picture.

When building `Ptolemy.app` with `PT_XNU_PRIMARY=1`, set `PT_SNOW_SDK` to
compile the optional QuickTime H.264 component (`ptvideo.zip`) from source, or
set `PT_SNOW_VIDEO=/path/to/ptvideo.zip` to bundle a prebuilt archive.

The launcher uses graphical startup by default. Set `PT_XNU_VERBOSE=1`
when launching the app to see the kernel console during startup.

## Native Snow Leopard USB Ethernet preview

With the guest stopped, open **Machine → Snow Leopard Setup…** and choose
**Network**. The last selection is remembered for the current disk.
A new machine or disk starts with **Shared (NAT)**; an existing machine
keeps its setting.

* **Off** leaves the USB Ethernet device disconnected.
* **Isolated (DHCP only)** allows DHCP and gateway address resolution only.
  The guest should receive 10.77.0.15 on its USB Ethernet interface.
* **Shared (NAT)** permits guest-initiated IPv4 connections including to the
  local network, and nothing outside can open one to the guest. Choose
  another setting for a guest that should stay offline. This
  uses the Ptolemy user network backend. **Web pages** controls how the Mac
  handles guest HTTP requests.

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
driver on a fifth OHCI port. It groups incoming frames into the receive
buffer size selected by the driver (16 KiB on 10.6.0). Each frame has a
four-byte length header and an even-byte boundary, including the last
frame in a transfer. The USB configuration advertises remote wake so
10.6.8's AppleUSBEthernet driver can start without repeatedly attempting
a firmware update. It also supplies nonzero vendor PHY registers
0x14–0x17 to avoid repeated link resets and supports multicast filter
readback. The adapter tracks the driver's remote wake setting. A machine
held asleep with `PT_XNU_SLEEP_WAIT=1` wakes when a frame arrives for an
adapter the driver armed; the user network only delivers replies to
connections the guest opened, so nothing from outside can wake it.
No PTTOOLS installation is required. If an
existing installation stays offline, open System Preferences → Network,
accept the new interface, select **USB Ethernet**, configure IPv4 using
DHCP and click **Apply**. The old Ethernet entry can remain disconnected.

Native boot uses the GPT identifier of the HFS+ volume that supplied the
kernel. A temporary restart restores disk changes before choosing that
volume. This lets Snow Leopard find it even when a tools or test disk
changes the disk numbers. Diagnostics with explicit kernel and driver
files still check GPT entry 2. Installed disks without a usable UUID
fall back to the original disk numbering.

For the primary diagnostic build, run these from experimental/intel with
PT_OSK_FILE set and an installed standalone disk. The tests use disposable
sessions. The first checks the actual interface address via getifaddrs.
The second checks 15 separate TCP connections and exact responses from a
loopback server, with a 20 ms delay before each reply so the guest can idle.
The diagnostic routes 192.0.2.1 port 80 to the
fixture. No public website or DNS server is required.

```sh
"$out/ptolemy-xnu139" --check-network "$disk" "$kernel" "$mkext" "$out/guest-network"
python3 -B test-snow-network.py "$out" "$disk" "$kernel" "$mkext"
```

### Dual-core saved-session regression

Stop the guest cleanly first. To compare offline and isolated Ethernet at
1920×1080 with sharing enabled, supply the primary app, its matching boot
files, a closed saved overlay and a new results directory. Set PT_OSK_FILE
as above. The test exercises the two-processor configuration with and
without Ethernet.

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

The harness checks that the default dual-CPU run made no idle clock jumps.
Use `--warp` with a fresh output directory to compare the old behavior.
`--no-warp` explicitly requests the default.
Build with `PT_XNU_PROFILE=1` to include disk service, SQLite commit and USB
timing in results.jsonl. Disk times are cumulative host microseconds and
include commits within write service. The maximum idle jump and USB frame
lateness are in guest microseconds. A USB backlog means at least one frame
would remain overdue after servicing 32 frames. These counters measure
overlapping work and should not be added to the Finder time.

The primary viewer uses a background disk worker for saved sessions on
the SMP platform. Set `PT_XNU_ASYNC_COMMIT=0` to compare synchronous
commits. Headless tests opt in with `PT_XNU_ASYNC_COMMIT=1` or the paired
test's `--async-commit` flag. Snapshot save and restore are excluded.
With the worker the drive has a write cache, like a real one, and reports
it to the guest. A write is complete once it is in the save's log, so it
survives the end of the program. The guest's cache flush commands, which
its journal and `fsync` depend on, sync the log before they complete, and so
do standby, sleep and suspend. Writes the guest does not flush are synced in
the background after a second or a megabyte. These syncs hand the data to
the Mac's drive in order (`F_BARRIERFSYNC`) without waiting for the drive's
own cache. If the Mac itself loses power, the save holds the guest's writes
as an unbroken sequence in their order, and can lack the last ones, even
some the guest had flushed. A failed background sync is reported by the next flush. A
guest that turns the cache off gets one synced transaction per write, and so
does `PT_XNU_WRITE_CACHE=0`. In three alternating pairs Finder started after
8.6 instead of 10.3 s on two processors, and in two pairs after 11.3 instead
of 12.5 s on one.

While the worker commits or syncs, the controller holds the command open and
suppresses idle clock jumps until it observes the result. Interrupt mask
changes and acknowledgments can proceed meanwhile. New commands, flushes and
resets still wait for the outstanding command. Compare Finder time, USB backlogs and
audio warnings alongside commit time.
`max_service_wait_us` measures host time waiting for the platform lock.

## Snow Leopard audio

Sound packets follow the host clock on one processor and on two (see
Guest time below). With `PT_XNU_SMP_UNIPROCESSOR=0` the instruction clock
follows the host at dispatch boundaries during speaker playback, in steps
of at most half a USB frame, and re-anchors after a long pause. The regular playback path on both starts
with 2,816 stereo frames (about 64 ms at 44.1 kHz). On one processor
it can resume after a gap with 1,536 frames (about 35 ms) and adjusts
guest timing by up to 4% to restore the reserve. Each new stream starts
with the full buffer target. The original samples stay intact.

The session log reports queue depth, dropped frames, underruns and
silent frames during refill. For a diagnostic comparison, set
`PT_XNU_AUDIO_CLOCK=0` when running the viewer binary to disable the
single-CPU playback clock. Headless runs with no host output are unchanged.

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

Core Audio turns on flush-to-zero and denormals-are-zero in MXCSR for its
audio thread. Translated code runs in those modes with the equivalent FPCR
bits (FEAT_AFP: `AH`, `FIZ` and `FZ`; without it, only when both or neither
are on). Before, every SSE instruction of that thread went through the
interpreter, the filters alone used half a processor, and Core Audio dropped
whole cycles whenever a game played compressed sound. Other rounding modes
still use the interpreter. `MIN` and `MAX` need two more ARM instructions
under denormals-are-zero; only programs that turn it on get them. In the
opening films of Halo on 2026-12-27
(about 40 s): 683 gaps, 16.9 s of silence before and none after on two
processors, 907 and 10.8 s before and one of 47 ms after on one.

In a profile build `PT_XNU_AUDIO_CAPTURE=<file>` writes what the guest plays
(16-bit stereo) and `<file>.packets`, one line per USB packet: first frame,
frames, stream, host microseconds. A run of exact zeros inside a sound is a
cycle Core Audio skipped. `PT_XNU_CPU_TIMELINE=<prefix>` writes what each
processor runs every millisecond (`<prefix>.0`, `.1`: host microseconds, gap,
idle waits, process, pid, mode, RIP), `PT_XNU_DUMP_PAGE=<address>:<file>` one
user page when a program is seen running in it, and
`PT_XNU_DUMP_RAM=<ms since launch>:<file>` guest memory below the PCI hole
after eight bytes of CR3, for reading the stacks of blocked threads.

Quitting Halo 2.0.4 with Command-Q while an opening film is on screen, or just
after skipping them, ends in "Halo quit unexpectedly": its main thread services
the QuickTime movie after its drawing port is gone. It happens the same way
with one processor or two, and with the H.264 component removed. Quitting from
the main menu is clean.

When the Mac goes to sleep the window parks the guest's processors, as Pause
does, and wakes them with the Mac (`pt_xnu_sleep`). Half awake, the Mac runs
programs for seconds at a time but not the graphics; the guest used to run on
through that, one processor waited 17 seconds for the graphics card and the
other one's kernel panicked with "TLB invalidation IPI timeout". A machine
that was paused by hand stays paused. The command line build does not follow
sleep: run long tests under `caffeinate -dimsu`.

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
A temporary session keeps its changes across the restart. The viewer checks
the original disk identity and the complete page count before restoring
changes. A missing or duplicate page or a replacement disk stops the restart.
**Machine → Restart…** in the viewer and **Restart** in the launcher ask
the updated guest helper to restart. Without it, choose Restart in the
guest power dialog. **Force Restart…** resets immediately after a warning
and can lose unsaved work. Run a diagnostic check with `PT_XNU_CHECK_RESTART=1` to
restart from the guest once and require the same check to pass again, or a
profile build with `PT_XNU_TEST_RESET=<seconds>` for one host reset.
Profile builds have two more timed hooks. `PT_XNU_TEST_MEDIA=<image>`
inserts that image 30 seconds after start, ejects it at 60 and stops at 75
(`PT_XNU_TEST_SECONDS` changes the stop). `PT_XNU_TEST_STALL_MS=<ms>` stops
the first processor's host thread for that long about once a second, with
`PT_XNU_TEST_STALL_LOCK=1` under the platform lock: with two processors
and `PT_XNU_SMP_STALL_GUARD=0` this reproduces the guest's TLB flush panic.
Three more drive the guest without a person, all in host seconds from the
start: `PT_XNU_TEST_KEYS=<seconds>:<usage>,<usage>;…` presses USB keyboard
usages together for 200 ms (`45:102;50:40` is the power key and then
Return: a normal shutdown), `PT_XNU_TEST_TYPE=<seconds>:<script>` types a
keyboard script (`jit/snow-type.h`), and `PT_XNU_TEST_STOP=<seconds>` ends
the run. The profile build also takes `PT_SNOW_TOOLS`, so the automatic
installation of the sharing helper can be tested without a window.

The viewer’s **View** menu provides **Fit**, **Integer Scale** and
**Stretch**. Integer Scale uses whole physical pixels on Retina displays
and falls back to Fit when the frame is larger than the available pixels.
These choices change presentation only. Use Control-Command-F for full
screen and Control-Command-S to save the guest framebuffer as PNG.
**View → Sound** offers mute and 25%, 50%, 75% or 100% volume.
**Move to Other Display** works in windowed mode.
**View → Smooth Scaling (MetalFX)**, on by default, sharpens the picture
with the Mac's spatial upscaler when Fit shows Snow Leopard larger than its
resolution and not at a whole multiple (full screen on most displays, or a
window you have enlarged). At exactly 2× and in the other two modes the
guest's own pixels are shown. The session log says when it is in use.

**Machine → Insert Disk Image…** gives the running machine a disk image
without a restart. A CD or DVD master (.iso, .cdr, .toast) appears as a
USB DVD drive, any other image as a read-only USB disk. A raw image is
used as it is. Any other kind (a compressed or sparse .dmg, a
.sparsebundle) is attached by the Mac's `hdiutil` without mounting and the
guest reads the attached device; a .zip is first unpacked into a fresh
read-only HFS+ image. This is the PowerPC machines' media code path
(`media_change` in `src/firmware.c`), in `jit/snow-media.h`. One image is
in the machine at a time. Snow Leopard can lock a mounted volume. Eject it
in the guest Finder with Command-E before replacing it. A guest eject
releases the host image once the last USB command completes.
**Machine → Recent Disk Images** lists the last eight, shared with the
launcher and the PowerPC machines. **Machine → Insert External Disk
(Experimental)…** lists the external disks connected to the Mac and gives
the chosen one to Snow Leopard read-only: the Mac unmounts it, may ask for
an administrator's password to read it, and mounts it again on eject.
**Machine → Eject Disk Image** unplugs the image or disk. For a locked
volume, the viewer offers **Remove Anyway**. This can interrupt an active
read. The viewer waits for image cleanup on shutdown and restart.
Inserted images are temporary and disappear after a restart.

**Machine → Force Quit Applications…** presses Command-Option-Escape in
Snow Leopard, which the Mac otherwise keeps for itself.

With **Shared (NAT)**, **Modern pages (WebKit)** uses the same host
renderer as the PowerPC machines. Enter an `http://` URL in the guest.
The Mac fetches the site over modern HTTPS and returns a simplified
interactive copy to the guest over HTTP. **HTTPS gateway only** skips
host rendering. **Direct connections** bypasses the gateway.
`PT_WEB=0` sends port 80 straight out, and `PT_WEB_TRACE=1` logs each
request. `https://` in the guest is still the guest's own old TLS.

This Mac's camera appears in Snow Leopard as a USB Video Class camera
(640×480 or 320×240), the device the PowerPC machines have
(`src/usb_uvc.c`); Snow Leopard's own driver uses it. The camera is on
only while a guest program has it open, and the Mac asks for permission
the first time. `PT_CAMERA=0` leaves it out; `PT_CAMERA=2` shows a moving
test pattern instead of the camera (verified end-to-end in Snow Leopard's
Photo Booth on dual-core SMP: 131 frames at 640×480 in 4.4 s).

For games, the viewer sends relative motion to the USB mouse while the
mouse is captured. **View → Capture Mouse Automatically** (on by default)
captures it when a game hides the Snow Leopard cursor and keeps it hidden
while you move the pointer over the guest, and releases it when the cursor
returns: the guest's pointer is then put back under the Mac's. The cursor
disappearing while you type does not capture. Use
**View → Capture Mouse** (Control-Command-G) to capture by hand. Press
Control-Option to release; after that the mouse stays free until the guest
has shown its cursor again. Pausing or switching away also releases
capture. Desktop pointing uses the absolute USB tablet by default. Clicks
and scrolling in the black margins are ignored. A drag that starts inside
the guest still releases when you let go outside the picture.

In full screen, hold Option and move to the top edge to reveal the Mac
menu bar. Control-Command-F leaves full screen. When you attach a display,
the viewer points you to **View → Move to Other Display**.

For large 32-bit CPU framebuffers, the Intel viewer can reuse the last
published frame when all visible pixels match. Changed frames still follow
the normal display cadence. A low frame count on an idle desktop is expected.

1. With the guest stopped, select **Machine → Enable Snow Leopard Sharing Tools**
   or tick **Sharing tools** in the machine's settings. A new machine has
   it on.
2. Start Snow Leopard and log in normally. Before the guest starts, the
   viewer looks on its startup disk for the helper: a login agent of any
   user (from **Login.command**), or the machine's own copy in
   `/Library/Application Support/Ptolemy` with its agent in
   `/Library/LaunchAgents`. If neither is there it writes the machine's copy,
   for every user, and it replaces that copy when the app bundles a different
   helper. The files go into the session's changes like any guest write, all
   or none of them. The session log says `Sharing helper placed on the
   startup disk` or `already on the startup disk`, and from then on the
   viewer only waits for the helper: it never types into the guest.
   A disk is written only after a clean shutdown (unmounted, journal empty),
   with free catalog nodes and a free run of blocks; otherwise the log says
   why it was left alone (`not placed on the startup disk: ...`) and the
   keyboard is used as before. `PT_SNOW_TOOLS_DISK=0` always leaves the disk
   alone. To remove the machine's copy, delete those two files in the guest
   as an administrator and turn sharing off for the machine.
   With the keyboard: once Finder and the Dock start, the viewer waits for
   an existing helper. If absent, it opens the installer in PTTOOLS' **Install** folder
   from Finder's menus: a new window, Go to Folder, as Icons, Select All,
   Open. It tries twice, 45 guest seconds apart. A helper installed by an
   older Ptolemy is replaced the same way, once, when the session keeps its
   changes; in a temporary session it stays as it is. From then on the
   helper reports a checksum of itself, and when that differs from the one
   in the app the viewer sends the new helper over the sharing channel and
   the helper restarts as it (`SB_UPDATE` in `jit/snow-bridge.h`). If that
   fails twice the keyboard is used instead. The session log says which
   happened. If nothing opens, double-click **Login.command** on PTTOOLS.
   During installation, key presses and clicks are reserved for the
   installer. Wait for **Sharing ready**. You can close the finished
   Terminal window. A saved session keeps the login agent across boots.
   To repair or update an older helper, bring Finder to the front and
   choose **Sharing → Install Sharing Tools in Snow Leopard…**, or open
   **PTTOOLS** in Finder and choose one option.
   * **Login.command** installs the helper for the current guest user, starts
     it immediately and starts it at future logins. Use a saved session for
     this to persist. Run it again to upgrade the installed helper.
   * **Start.command** runs it for this session. Leave Terminal open.
     Control-C stops it. Stop it before switching to automatic sharing.
   * **Clear.command** unloads and removes the login helper. It leaves any
     files you have transferred on the Desktop.
3. Wait for **Sharing ready**. Ptolemy sends changed Mac text when the
   Snow Leopard window becomes active, when the pointer re-enters the active
   window, or when you press Command-V. If the guest is still receiving the
   text, Ptolemy waits up to one second for its confirmation before sending
   the shortcut. Switching away or copying something newer cancels a pending
   paste. When you switch away, guest text comes back to the Mac. Late
   replies cannot overwrite a newer Mac copy. An unchanged guest clipboard
   leaves Mac files and images in place.
   **Sharing → Share Clipboard Automatically** turns sync off. Both manual
   clipboard commands remain available. Sharing supports plain UTF-8 text
   up to 1 MiB. Any guest process can access data you send.
   Existing helpers still work. Run **Login.command** on **PTTOOLS** once
   to update an older installed helper for faster polling and 64 KiB transfers.
4. Drop files and folders from Finder onto the viewer, or use **Send Files
   to the Machine…** from the viewer's **Sharing** menu or the launcher's
   **Machine** menu. Choose files in the viewer's sheet. A single item
   keeps its name on the guest Desktop. Multiple selections arrive in a
   new Ptolemy Drop folder. If selected items have the same name, the
   viewer numbers the extra copies, preserving any names already selected.
   With current tools and a saved session, keep the total under 16 GiB
   including names and record headers. DVD images can be copied as files.
   Allow free space on the Mac for a temporary snapshot and on the guest
   for the copy. The helper streams 64 KiB at a time and publishes the
   completed item on the Desktop. Temporary drops and older helpers are
   limited to under 2 GiB. Temporary sessions have 2.5 GiB for all changed
   disk pages combined. The maximum is 4,096 entries including the top folder, with
   32 levels below the root. Hidden children are skipped. `.app` bundles
   and regular executable files preserve their executable permission bits
   (`0700`) on unpack. With current tools, symbolic links arrive as links
   (never followed on either side), hidden files and names with a colon
   (the Finder's slash) are kept, and a file's resource fork and Finder
   information travel with it; `.DS_Store` files and other extended
   attributes stay on the Mac. An item whose name is taken on the guest
   Desktop arrives under the next free number (`Notes 2.txt`); nothing is
   replaced or merged. An older helper still refuses links, hidden
   selections, colons and taken names, and skips hidden children.
   Successive drops and sends queue in order. Choose **Sharing → Cancel All
   Transfers** to clear pending sends and stop active file preparation,
   bridge transfers or the update download. Completed copies are kept.
   When you drop a single supported disk image, choose **Insert** for a
   read-only disk or **Copy File** for a desktop copy. Without a connected
   sharing helper, the viewer tries insertion directly.

5. To copy out, select the item in Snow Leopard's Finder and choose
   **Sharing → Get Files from the Machine…**: with current tools the sheet
   starts with the path of the first selected item. Or enter a guest path,
   for example `~/Desktop/Notes.txt`. Then choose a destination folder on
   the Mac. Files are copied as data forks.
   Folders arrive as ZIP archives, including their contents. Keep the file
   or resulting archive under 2 GiB including framing. Existing files are never replaced.

**Sharing → Snow Leopard 10.6.8 Update…** offers Apple's Combo Update.
In a saved session with NAT, the viewer also offers it when the helper
reports 10.6 through 10.6.7. Choose **Download** to save the 1.09 GB image
in the Mac's Downloads folder and queue a copy to the guest desktop.
Open the image and run the installer yourself in Snow Leopard. Choosing
**Do Not Ask Again** leaves the menu command available.

Choose **Machine → Shut Down…** to shut Snow Leopard down normally. Background
automatic clipboard sync is cancelled before shutdown, restart, pause, display
resize or user file transfers so it cannot contend with them. With the helper
running it asks Snow Leopard to quit applications and power off, and falls back
to the USB keyboard power key if the helper request fails or times out. Without
the helper the viewer presses the keyboard's power key directly, as on a Mac
of that time, and Snow Leopard shows its own Restart, Sleep, Cancel, Shut
Down dialog: confirm it there. Save documents when prompted. A paused
guest resumes to handle the request. If you cancel logout after starting
the helper in Terminal, run **Start.command** again.
Closing the viewer or quitting requests a normal shutdown and waits for
Snow Leopard. A temporary session discards its changes when it stops.
Use **Machine → Force Power Off…** only if the guest cannot shut down.
It can interrupt disk writes.

The login helper uses the guest's ~/Library/LaunchAgents/org.ptolemy.SnowSharing.plist
and ~/Library/Application Support/Ptolemy/SnowSharing. Disabling sharing
in the host menu makes the helper exit on the next boot. To uninstall it,
run Clear.command in the guest before disabling sharing.

PTTOOLS is a disposable in-memory SATA volume for the helper. Transfers
use a separate, bounded register channel. They do not mount additional
volumes or require networking. The helper requests a guest idle-sleep
assertion for its lifetime.

Sleep is suspend to RAM. Before resetting the disk controller the emulator
waits for any pending save to finish. If that save fails, the session stops
with a disk error (exit 75). A newly installed Snow Leopard sleeps after ten
idle minutes, helper or not, so the machine declares S3. When XNU asks
for it the disk, USB and display interrupt state go as in a power loss
and the guest wakes at once: a sleeping guest would look like a stopped
one, its last picture still in the window. `PT_XNU_SLEEP_WAIT=1` holds it
asleep until a key or a mouse button is down, or a network frame arrives
for an adapter armed for remote wake, as a Mac. To wake it
the boot processor restarts in real mode at the waking vector XNU
left in the FACS, as firmware starts it, and XNU sets its drivers up
again; it parks the second processor before sleeping and restarts it
itself. The display controller keeps its programming: the driver does
not write the enable again. A vertical-blank interrupt now stays asserted
only until the driver reads the status register, since on waking the
driver unmasks it before it can service it. Checked with one and with two
processors, on idle sleep and on `pmset sleepnow`, twice in a session,
with the keyboard, pointer and screen working afterwards. On a retail
10.6.0 install, both CPU configurations completed 15 HTTP requests to the
isolated fixture before `pmset sleepnow` and another 15 after wake.
On the two-processor retail install, **Apple menu → Sleep** also woke
successfully. The pointer reopened the menu and Command-N opened a new
Finder window after wake.
Temporary sessions lose transferred files on shutdown.

Run `sh test-jit.sh` for transfer protocol checks. For a primary diagnostic
build and an installed standalone disk, the following test uses a volatile
session, opens Start.command via LaunchServices, checks a Unicode clipboard
round trip, creates a Desktop file and folder, checks duplicate refusal,
and exports the file and a ZIP of the folder. Set
`PT_XNU_CHECK_LARGE_DROP=1` to send and verify a 320 MiB file plus a short
final chunk, or `PT_XNU_CHECK_DISPLAY=1` with a 1600×900 panel to verify
the actual scanout at 1280×720 and back at 1600×900. Supply
the same PT_OSK_FILE used for desktop checks. Set
`PT_XNU_CHECK_SHUTDOWN=1` to require the machine to reach ACPI S5 after
the sharing tests. The check refuses saved
overlays.

```sh
"$out/ptolemy-xnu139" --check-sharing "$disk" "$kernel" "$mkext" "$out/guest-share"
```

## Installing Snow Leopard from retail media

After one-time AppleSMC setup, a machine needs only a disk. The viewer does what a
Mac's firmware does: it reads `mach_kernel` and the driver cache
(`/System/Library/Caches/com.apple.kext.caches/Startup/Extensions.mkext`)
from the HFS+ volume of the machine's disk, through its saved changes, and
starts that system. `jit/snow-hfs.h` is the reader: partition maps, the
catalog and extents trees, read-only, on the host. A folder of separate
boot files is still accepted (`--disk disk.qcow2 mach_kernel
Extensions.mkext`, or **Advanced… → Boot files** in Settings). The installer
always uses its own files.

Snow Leopard keeps a second cache beside the archive: `kernelcache_x86_64`
with a hash after it, the kernel with this machine's drivers already linked
in, which a Mac starts from. The viewer does the same
([snow-kernelcache.h](jit/snow-kernelcache.h)) when that cache was made for
the installed kernel (same `LC_UUID`), carries the date `kextcache` gives a
current one (the Extensions folder's plus one second) and passes its
checksum. Otherwise, and always with `PT_XNU_KERNELCACHE=0`, it starts the
plain kernel, which links the archive's drivers itself. The log says
`Boot files: prelinked kernel` when the cache was used.

The firmware tables include a small SMBIOS table (the model name the
guest already had, `PTOLEMY0,1`, and no serial number or board identifier). `AppleACPIPlatform` waits up to five
seconds for the `AppleSMBIOS` driver before it publishes each PCI device;
without the table that driver never starts, and three devices held up every
boot by 15 seconds. With both changes, launch to Finder on a used 10.6.8
desktop went from about 40 to about 15 seconds on 2026-12-27 (one processor
from 41 to 16). Finder starts before the picture is complete, so compare
these figures only with each other. The card answers the Radeon driver's
EDID request on the panel's connector ([snow-ddc.h](jit/snow-ddc.h)); the
driver still retries on the empty connectors, for about a second.

The SMBIOS table also lists the memory modules and the processor. With the
table but without the modules, opening About This Mac crashed loginwindow and
ended the session, and System Profiler had no Memory page.

Ptolemy uses one AppleSMC file for all Snow Leopard machines. On the first
launch that needs it, choose a local, owner-only 64-byte file. Change it
later under **Ptolemy → Choose AppleSMC File…**. The app remembers the
path, so leave the file in place. Existing installations reuse the saved
selection or recover a valid path from the old machine list. If the saved
file is missing or invalid, the launcher checks
`~/Library/Application Support/Ptolemy/AppleSMC.txt` before prompting.
A valid `PT_OSK_FILE` overrides the selection for the current process only.
Saving machine settings requires no AppleSMC file.

To install:

1. In the launcher choose **Machine → Open Snow Leopard…**, and in the
   sheet **New…** beside **Disk**: name the disk and pick 20, 40, 80 or
   160 GB. The file is an empty QCOW2 image of 256 KB; what Snow Leopard
   writes goes to the saved changes beside it, so the session is set to
   keep changes.
2. Beside **Installer** choose your Snow Leopard installer image (.dmg,
   .iso, .cdr or .toast). A compressed .dmg is attached by `hdiutil`
   without mounting and is never written to.
3. **Start**. A disk without a system starts from the installer image: its
   kernel and driver cache are loaded, the image is in a USB drive from
   power-on, and the kernel is told to take its root from that volume
   (`root-matching` in the boot tables). In the installer choose
   **Utilities → Disk Utility…**, erase the disk as Mac OS Extended
   (Journaled) with a GUID partition table, quit Disk Utility and install.
   The Installer's last step names the new system as the startup disk in
   the firmware's variables. The primary viewer still starts the kernel
   from the selected disk or installer.
4. When the installer restarts the machine, the disk has a system and
   starts from it. A new installation has no driver cache of its own yet:
   until Snow Leopard has made one, the installer image's cache is used
   with the disk's kernel, so leave the image selected for the first
   starts. **None** beside **Installer** takes the disc out afterwards.

Without the launcher: `PT_SNOW_INSTALLER=<image> PT_XNU_OVERLAY=<changes>
ptolemy-snow --disk blank.qcow2`. `PT_SNOW_INSTALLER_BOOT=1` starts from the
image although the disk has a system (once: a restart from the guest starts
the disk). The viewer exits with 69 when neither has a system and 66 when
the image has no volume it can read.

### Growing a Snow Leopard disk

Shut the machine down, select it and use **Machine → Grow Snow Leopard Disk…**.
Choose a larger size. The launcher creates a separate folder beside the
original and switches the machine to the new disk only after validation.
The old QCOW2 and its saved changes stay in place. To roll back, choose
the old disk in Setup. Changes made after switching stay on the new disk.

This supports standalone v3 QCOW2 disks with a standard GUID layout (EFI,
then one unencrypted HFS+ volume). It merges the saved changes into the new
base, expands HFS+ using macOS disk image tools and preserves the partition
UUID and saved EFI variables. The nominal target is the volume size, so the
virtual disk can be slightly larger. Allow space for a temporary image and a
second copy of allocated data. An active or unclean SQLite journal, shrinking
and nonstandard partition layouts are refused. For a test without changing
launcher settings, run `Ptolemy.app/Contents/MacOS/Ptolemy --grow-snow-copy
/path/to/stopped.qcow2 80`. It prints the new disk path on success.

### QuickTime 7 hardware H.264 decoding

For a primary build, set `PT_SNOW_SDK` to a local `MacOSX10.6.sdk` directory
before running the build. The optional i386 component requires an i386-capable
`ld-classic`. The SDK stays on the build machine. Without it the build omits
the component. The host uses the shared VideoToolbox decoder.

Enable **Machine → Enable Snow Leopard Sharing Tools** and start a saved
session. When the component is bundled, **Login.command** installs it at
`~/Library/QuickTime/Ptolemy Video.component` if absent. To install it
manually, run **Video.command** on **PTTOOLS** in Snow Leopard. Quit and
reopen 32-bit QuickTime 7 applications.
Move that component out of the folder and reopen applications to uninstall.
Applications using QuickTime X or a private codec do not use this path.

To test, run `sh test-snow-video.sh` with the SDK set and ffmpeg/ffprobe
available. Insert the resulting CHECK image into a disposable guest with
PTTOOLS attached. Run `sh /Volumes/CHECK/run` in guest Terminal. The
test selects the Ptolemy codec, checks 60 1080p frames and reports the
default QuickTime codec choice separately. Confirm the host session log
reports a hardware decoder.

### Guest time and diagnostics

Guest time is host time. A desktop started from a disk runs its one
processor on the SMP platform, as `PT_XNU_SMP_UNIPROCESSOR=1` used to
request, with 32-bit programs under the hypervisor (`PT_XNU_SMP_HVF=0`
turns that off). The older clock counted instructions as time and paced
only the idle waits: under load the guest's second lasted up to three host
seconds, and an animation timed by the guest ran that much slower and
dropped frames. `PT_XNU_SMP_UNIPROCESSOR=0` keeps that clock for
comparison. Kernel checks without a disk and snapshot save and restore
still use it. While Snow Leopard waits in MWAIT, the runner returns to
service USB at least once per millisecond of guest time. The shorter wait
for an outstanding USB disk command still takes precedence.

### Display timing

The display interrupt and the beam position the guest reads come from one
model of the panel: the interrupt rises as the last visible line ends,
at the panel's own rate (59.81 Hz for 1280x800, 60.00 Hz for 1920x1080).
An idle processor wakes for it, a busy one ends its slice at it, and
devices are serviced at once. WindowServer times its frames from this
interrupt, so lateness of a millisecond showed up as missed frames.

A composited frame reaches the window when the guest's command ring runs
dry after drawing to the visible surface, not at the next of four polls
per refresh (`OPTICS_DRAIN_PUBLISH=0` restores the polls alone). The
presenter keeps each picture on screen for a whole number of host
refreshes: four at 240 Hz, two at 120 Hz, one at 60 Hz
([snow-frame-pace.h](jit/snow-frame-pace.h)). Without this a 60 Hz
animation on a 120 Hz panel alternated between one and three refreshes
whenever a frame arrived a millisecond late. The pointer still moves at
every host refresh.

The viewer also asks the guest's panel to refresh in step with the Mac's
display: one guest frame for exactly four refreshes at 240 Hz, two at 120 Hz,
one at 60 Hz ([snow-beam.h](jit/snow-beam.h)). The panel's pixel clock is
bent by up to 1.5% for this (1280x800 runs at 59.81 Hz by itself), and the
beam the guest reads never jumps when the rate changes. Before, the guest's
frames slid past the display's refreshes and a steady animation hitched once
every second or two. `PT_SNOW_DISPLAY_LOCK=0` keeps the panel's own rate; a
headless run takes the frame time from `PT_XNU_DISPLAY_PERIOD_PS`.

The guest's cursor image is drawn where the Mac's pointer is, not where the
guest last placed it: a pointer report takes a USB poll, the guest's window
server and a refresh to come back as a cursor position, and the image
trailed the hand by that much. The offset between the image's corner and
the point that follows the mouse is learned per image whenever hand and
cursor have both come to rest ([snow-pointer-lead.h](jit/snow-pointer-lead.h)).
An image not yet learned, a captured mouse, and a program that keeps the
cursor somewhere else show the guest's own position.
`PT_SNOW_POINTER_LEAD=0` always shows the guest's position. The Mac's own
cursor is hidden (`[NSCursor hide]`) while it is over the guest: a
transparent cursor alone came back as an arrow when a game's capture ended
or the guest changed resolution. `PT_HOST_CURSOR=1` keeps it visible.
`PT_SNOW_PACE_TRACE=1` prints, every few seconds, how many refreshes the
pictures stayed on screen.

Translations of 32-bit programs under the hypervisor are discarded when
the translator evicts the bank that tracks their pages. A desktop keeps
more than the 64 banks busy, since each address space has kernel and user
banks for every floating-point state it runs with. Only a bank that the
hypervisor path ran with tracks such pages, so evicting any other now
leaves the program's translations alone. Before this, four evictions in
five threw away a program's translations for nothing, and a repeated
sheet animation spent 40 to 110 ms of its 1.7 seconds translating code
it had translated before. One bank now tracks a program's pages for all of
its floating-point states, and a bank whose loss costs no program its
translations is evicted first.

Loading a descriptor table and writing to an I/O port used to drop every
translation of every program. Nothing translated depends on the tables, so
now only `LTR`, which writes to memory, does that, and of the ports only the
data port of PCI configuration, which can move a device's memory.

Shared libraries are at the same address in every program, so a new
program can use translations made for one that has ended. Its direct jumps
are pointed at the new program's blocks first.

A write to a page of code closes the translations made from that page, by
changing the first word of each, and leaves the program's others alone. The
same goes for a page of code that is unmapped or protected. A closed
translation opens again when its bytes turn out unchanged. Before this, each
such write sent every translation of the program back through the lookup;
a browser compiling JavaScript did that hundreds of times a second. A jump
that meets an old, closed copy of a translation is sent on to the current one
for good, when only one program uses the copy. All old copies of a block lead
to one word, its door, and only that is pointed at the newest. Each used to
lead to the next. A program that keeps compiling code at one address then had
its callers go through every earlier version: in PowerFox single passes of
Octane's RegExp fell from about 2,000 to 333, once to 9, until something
cleared all translations. In 280 passes with doors the lowest was 1,419.
`hvf_remade_code` in the translator test counts the jumps.

In a new address space, or after its code was dropped, most blocks exist and
only have to be linked, but each used to cost an exit from the guest. An exit
now follows the jumps from its block and links up to 32 blocks that are ready
(`hvf_link_ahead`; it walks no page tables and translates nothing). Changes to
the code of one exit also share one wait for the instruction cache. Exits fell
by a third while PowerFox starts. On two processors a page table walked for a
second slot of the same processor no longer waits for the other processor.
In interleaved runs, later launches of PowerFox reached their first page 11%
sooner on two processors and 14% sooner on one; the page table change took
off another 4% on two.

Pages whose translations several programs share in ways that cannot be
listed still clear the whole program. When a lookup row is full, another program's copy of the same
address keeps running and its page joins those: closing it made programs that
share a library take turns translating it, about 3,000 times a second, and
one-processor Cinebench 11.5 about 6% slower. Writes by the other processor and by disks drop the pages they hit,
through one queue; more than 64 of them at once drop every program that uses
any. A bulk write (`REP STOS`,
`REP MOVS`) by the kernel to a page that held code or a page table drops what
came from that page; it used to drop every translation of every program.
`PT_XNU_PAGE_CODE=0` restores the old behavior for comparison, apart from the
bulk writes. `HVF cpuN code pages` in the exit counters shows how often each
happened, and `hvf_changing_code` in the translator test checks it against
the interpreter: programs that patch, copy and remap their own code and data
in up to five address spaces.

With two processors, each one's stores to a page that the other has code from
must be announced. After a few of them the other processor gives the page up,
and drops only what came from it. When a processor starts to use a page of
code, the other one drops its memory mappings only if it could write to that
page; it used to drop them for every new page. `peer marks` in the same line
of the exit counters shows both cases. `smp_changing_code` in the translator
test has two processors change functions that both are running, and the page
table entries that map them.

A processor that is about to store to one page table entry tells the other
one which entry and what it held. The other drops the code from that page
alone, after the store has been made. An entry that has not changed yet is
looked at again each time the other one is about to run, until the first has
left the run it was in; it may write back what was there. It used to be told
only the page, and dropped the whole program. In a PowerFox run each processor did that about
2,100 times, and now 600. This and the changes above cut translation by 8% and
entries into the hypervisor by 15% there, but did not change its Octane score.
`peer page-table entries` and `whole tables` in the same line count both.

The kernel lends a thread the vector unit when it first needs it. Until then
translations end before a vector instruction. They used to include it, and a
loop with one on a path it did not take ran in the interpreter.

A processor withdraws its mark from a page when it drops what it made from
it. The marks used to stay, so a program that got a recycled page had every
store to it refused, about a microsecond each and up to a thousand per page,
for code that was long gone: 85% of the refused stores while PowerFox starts.

Code changed by the other processor must never run in its old form. Five rules
keep that so, and stale code, which can crash a program much later, is what
breaking one looks like:

- Every store is announced, either before or after it is made. Stores
  retired one instruction at a time, among them those that cross two pages,
  used to be missing.
- Write access to a page is granted first and the marks are looked at again
  after (`grant_write`).
- Marks and lines are set before the bytes they protect are trusted. Then
  `code_settled` waits for the other processor to leave its run, if it could
  still store to the page unannounced, and compares the bytes again.
- After an announced store the page is not read again before the store has
  been made (`settle_stores`).
- A page table that code is newly found through is walked a second time.

`smp_changing_code` covers these with random timing. Run it with many seeds
(`SEED=n`) after a change here: one wrong rule failed 12 runs in 40 with one
seed and none with 119 others.

Changing one entry of a guest page table drops that page from the shadow
tables and gives the address space a new TLB tag. It used to drop every page
of the program, which then faulted back in one by one.
`PT_XNU_PAGE_MAPS=0` restores that.

Kernel code goes through a separate software cache of guest translations.
When the changed entry held a mapping of an ordinary page, only the
translations to that page leave this cache; otherwise all of the address
space's do. On one processor, a change of address space no longer empties
the caches kept for the others.

An instruction neither the translator nor the interpreter supports, a
division by zero and a protection error in a program are delivered as the
processor's exceptions 6, 0 and 13, so only that program stops. They used to
stop the machine. The log keeps the first 16 as `program exception`.

`OPTICS_FRAME_TRACE=<file>` in a profile build writes one line per display
event with host and guest microseconds: `B` interrupt raised, `R` status
read, `C` acknowledged, `K` ring kick, `E` ring drained, `S` snapshot
started, `F` frame published, `L` panel rate changed (kHz). `<file>.cpu` holds the boot processor's idle
time, step count, translation time, flush counts and the causes of
discarded translations at every device service.

Large saved disks (over 64 MiB) use indexed SQLite queries directly.
This skips the startup scan that builds a page presence filter. The base
identity check, exclusive lock and commit policy remain in effect.

Startup sleeps on timers for seconds with nothing else pending. From an
installed system the clock then advances to the next timer or USB frame at
once, on one processor as on two, unless a disk commit is pending. This ends
when the guest enables the display's vertical blank interrupt, so nothing on
the screen runs fast, and at 16 seconds of guest time at the latest. The clock
keeps the offset: about 2 to 3.5 seconds ahead on two processors, half a
second on one, until the guest sets its time from the network.
`PT_XNU_BOOT_WARP=0` turns it off. With it Finder starts after 9.4 instead of
10.7 seconds on two processors (three interleaved pairs).

An idle processor sleeps on a kernel queue with a critical timer. macOS lets
ordinary timed waits end late to save power, which made a 1 ms guest sleep
about 0.2 ms late; the critical timer is about 0.02 ms late. In four
alternating pairs of two-processor boots Finder started after 10.2 instead of
10.45 s.

For diagnostics, `PT_XNU_SMP_WARP=1` or `PT_XNU_SINGLE_WARP=1` restores
idle clock jumps on the corresponding platform. This can bring sleep and
network deadlines forward by many seconds.

Profile builds can be driven from outside for tests like this one:
`PT_XNU_TEST_CONTROL=<directory>` takes one command at a time from
`<directory>/cmd` (`shot <file>`, `click <x> <y>`, `down`/`up`/`move`,
`keys`, `type`, `stop`, `where`, `glide <x0> <y0> <x1> <y1> <ms> <button>`
for a pointer movement along a line) and echoes it to `<directory>/done`.
`where` reports the boot processor's position, flags, interrupt levels and
display interrupt state. Compare changes in `guest_ms` and `host_ms` between
two samples to measure guest clock speed after startup. With the
control directory set, `PT_SNOW_TEST_PORT=<port>` also applies: in
isolated mode the guest's TCP to 192.0.2.1:80 reaches 127.0.0.1 at that
port and nothing else leaves. `PT_NET_TRACE=1` lists the guest's TCP
segments in both directions with host milliseconds.

The primary build uses the boot partition's GPT UUID as the EFI system ID.
Snow Leopard derives its hardware UUID from this ID when AppleEFINVRAM
registers. Changing the processor count or display mode keeps that identity.
An exact disk clone shares it until the partition UUID changes. Without a
usable GPT identifier the old /options path remains and the hardware UUID
can be unavailable.

The x86-64 EFI runtime supports eight variables of up to 4 KiB each.
On clean shutdown or restart it stores nonvolatile entries with the saved
changes in the disk's SQLite file. Keep the two files together. A temporary
session carries nonvolatile entries through Restart and discards them at
power off. Volatile entries reset on every boot. An abrupt process exit
can lose changes to NVRAM. This is a direct XNU boot with runtime variable
services, without a general EFI boot manager or external EFI application loader.

The primary RV530 advertises the VGA display class and a virtual PCIe
x16 link so Graphics/Displays can list the card and attached panel.
Each processor advertises a single ACPI C1 idle state.

The USB controller reports halted bulk transfers at frame end. A short
Ethernet packet can halt a receive before the final descriptor that would
normally request the interrupt. Waiting for unrelated USB traffic to
signal that completion caused long TCP stalls even at normal clock speed.
`tests/ohci-quiet.c` checks both the halt and normal delayed completion.

## Graphics suite

`gfx-tests.h` lists 44 tests of Quartz Extreme, OpenGL and Core Image;
`guest-gfx.m` runs them inside Snow Leopard and `--check-gfx` names each
result on the host:

    sh test-gfx.sh <build directory> <disk.qcow2> <mach_kernel> <Extensions.mkext> [pictures directory]

Nothing is compared with stored pictures. Every OpenGL scene is drawn
twice in the guest, by the accelerated renderer (the Radeon the machine
presents) and by Apple's software renderer, and the two 64x64 results are
compared pixel by pixel under the tolerance the list gives; every Core
Image filter is drawn through an accelerated context and by Core Image's
software renderer; the Quartz tests put windows and an OpenGL surface on
screen and read the composited display back. A failed comparison sends
both pictures to the host (`PT_XNU_GFX_PICTURES`, or the script's last
argument). The same program runs on a real Snow Leopard Mac, where it
compares that Mac's card with the software renderer.

The suite passes 44 of 44 at the guest's own resolution, which is how
`test-gfx.sh` runs it (`OPTICS_INTERNAL=1`). At the default internal
resolution of x1.5 targets with depth are drawn larger and reduced when
read back, so edges, lines and mipmap choices differ from the reference
by design (35 of 44; `PT_GFX_INTERNAL=1.5` shows them). The ninth,
CIBloom into a target with depth, was once set apart as not that kind
because it differs over a large part of the picture. It is the same kind:

- Nothing in pixels was found that a scaled target gets in the wrong
  unit. A generated window position is divided by the factor, viewport,
  scissor, depth slope and line width are multiplied by it, a rectangle
  texture's reciprocal size is the guest's, and a target read as a
  texture is read at the guest's size.
- A picture with hard edges that the last pass of a filter reads from a
  texture, one texel to a pixel, is not reproduced by a larger target
  when the lookup is filtered. `tests/optics-r500-fragment-metal.mm`
  draws the suite's squares that way on the host: with linear filtering
  1596 of 4096 pixels differ by more than 6 at x1.5 (worst 40) and at x2
  (worst 45), with nearest filtering none, and none at x1.
- In the guest the suite's CIBloom fails in exactly the same 1792 pixels
  at x1.5 (worst 40) and at x2 (worst 44): the two rows and the two
  columns at every multiple of 8, the edges of the suite's squares, and
  nowhere else. At x2 the suite passes 38 of 44.

What the suite found and what was done:

- Apple's software renderer and Core Image compile their inner loops for
  the processor CPUID describes. SSSE3, SSE4.1 and MMX were offered and
  missing (only ROUNDxx and PALIGNR existed); the first of them stopped
  the machine. `jit/x86-system.c` now has both sets on XMM registers
  (`vector_sse4`), MMX on the x87 registers (`mmx_op`), and PSADBW, LDDQU
  and MOVNTI. MMX is also translated (`emit_mmx` in `jit/x86-dbt.c`): games of
  the time use it for colours and vertices, and one instruction at a time
  Tomb Raider: Anniversary drew 0.6 pictures a second in its first level
  (3.4 in the menu), translated 28 (108). A newly installed system needs them too: its first start
  runs PSHUFB and PSADBW in libSystem.
- The Radeon X1000 driver compiles ARB fragment programs, GLSL and Core
  Image kernels to R500 fragment programs. The device recognized a few
  shapes (the window server's, Finder's, Halo's) and refused every draw
  with another: all of ARB fragment programs, GLSL, float textures and
  Core Image in the suite, 14 tests. `src/optics/r300_state.c` now hands
  any program it does not recognize to the decoder as it is, and
  `foundation/shader_decode.c` takes programs without a texture, any
  coordinate swizzle, LODBIAS and TEXKILL.
- The decoder also takes, none of it seen from the guest yet (the suite
  has no test that makes the driver send it):
  - depth output (W_OMASK: the alpha result of an output instruction is
    the fragment's depth). The draw is refused unless FG_DEPTH_SRC says
    SHADER and US_W_FMT says W24 from the program;
  - the TARGET of an output instruction. The device has one colour
    target, so a draw whose program writes another one is still refused,
    now by `draw.c` with that reason;
  - IF, ELSE and ENDIF on the ALU result, nested, in the encoding Mesa's
    r500 driver uses: a comparison of an instruction's red or alpha
    result with zero (ALU_WMASK), and conditional forward jumps.

  The register fields of all three are Mesa's (`r300_reg.h` and its r500
  emitter) as remembered, not read again for this and not compared with
  what Apple's driver sends.
- Still refused: LOOP, REP, BREAK and CONTINUE, the address stack
  (subroutines), a jump function that reads the predicate or a boolean
  constant, a backward jump, and predication. For these the registers'
  meaning could not be established well enough to draw from them (which
  field writes the predicate bits of a fragment program is not in the
  sources used). Also refused inside a conditional: a texture lookup and
  a screen derivative, whose neighbouring pixels the hardware computes in
  step and Metal does not, and a depth output; and anywhere an ALU result
  taken from a clamped or scaled channel. More than one colour target
  stays out of the device.
- `test-native-optics.sh` runs the tests of this: `optics/test-r500.c`
  (the decoder and the CPU evaluator, 24 refused forms),
  `optics/test-r500-draw.c` (the draw builder), `optics/test-msl.swift`
  (18 of the programs compiled by Metal and compared with the CPU) and
  `tests/optics-r500-fragment-metal.mm` (depth output and IF/ELSE in the
  product's fragment stage at x1, x1.5 and x2).
- Float textures are not filtered: the X1000 family cannot, and its
  driver programs no filter. The software renderer filters them, so the
  float texture test is unfiltered and the CIAffineTransform test allows
  for it.

## Snow Leopard machines in the launcher

The launcher lists any number of Snow Leopard machines after the PowerPC
ones. Each has a name, a disk, an optional installer image, and its
own session, network, display, processor, sharing and sound settings.
**Machine → Open Snow Leopard…**, or a .qcow2 dropped on the window, adds a
machine for a disk no machine has yet and selects the existing one
otherwise. **Settings…** opens every setting of the selected machine in one
sheet, with **Save** and **Start**; the **Machine** menu's Snow Leopard
items change the same settings. **File → Duplicate** copies the disk and
its saved changes beside the original (a clone where the volume supports
it, a full copy elsewhere) and adds a machine for the copy. **Move to
Trash…** removes a Snow Leopard machine from the list only: its disk and
saved changes stay where they are. One Snow Leopard machine runs at a time.
The list lives in the launcher's preferences (`SnowMachines`); the settings
of a launcher from before the list become its first machine.

Display sizes are 1024×768, 1280×800, 1440×900, 1600×900, 1680×1050 and
1920×1080, or **Fit to Display**, which takes the largest that fits the
screen under the title bar. The graphics card is the Radeon X1600, the
card the guest's driver is for.

**Memory** in a machine's settings is 1 GB, 2 GB or 4 GB, from the next
start; `PT_XNU_RAM=2` or `4` does the same for the command-line tools, which
use 1 GB otherwise. A new machine gets 2 GB; one from before keeps what it
had. A present-day browser does not fit in 1 GB. PowerFox (64-bit) repeating
two of Octane's memory tests on two processors made Snow Leopard page to disk
at 150 to 500 commands per second, and single passes of Splay fell from about
8000 to under 300. With 2 GB nothing was paged, and the slowest of ten was
4955. Physical addresses from 2 GiB to 4 GiB
belong to the devices, as on a PC, so a 4 GB machine has its second half
from 4 GiB up (`x86_is_ram` in `jit/x86-mmu.h`), and the boot memory map
says so. The host block behind it is sparse, and the Mac only spends the
memory Snow Leopard touches. The copy of the display still sits at the
1 GiB mark and takes 8 MB from the larger sizes. A saved state belongs to
the memory size it was made with. Checked on one processor: Snow Leopard
reports 2147483648 and 4294967296 bytes, a 64-bit program fills 3 GB and a
32-bit one 1.2 GB on the 4 GB machine, with network, sharing helper and
shutdown as at 1 GB.

## Native 144 accelerated 1080p and saved sessions

Open [Ptolemy Native 144](../../../VM-Tests/work/optics/Ptolemy-Native-144.app)
with the guest stopped. **Fit to Display** now includes 1920×1080.
Choose **Machine → Snow Leopard Resolution** for a fixed size at next boot.

**Allow changes** is on by default for new machines. Ptolemy saves writes
in a separate file next to the disk. For example, Snow.qcow2 gets Snow.qcow2.ptolemy.sqlite.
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
window. This older build keeps the guest resolution fixed until the next boot.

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

Since then the app has Snow Leopard only when built with PT_XNU_PRIMARY=1
(see [NATIVE-OPTICS.md](NATIVE-OPTICS.md)). At the time the default build
included the native viewer, and the local app was made from the repository
root with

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
The disk backend rejects backing chains and keeps a bounded 2.5 GiB write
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
