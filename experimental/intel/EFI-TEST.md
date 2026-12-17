# Intel EFI smoke test

## Installed Snow Leopard platform identity

With the build 87 private emulator and the bundled EFI sources, both
experimental CPU modes use PTLMY and MacPro as the ACPI OEM identifiers.
The matching QEMU patch encodes revision 0x00030001 for that pair.
The loader publishes FSBFrequency, system-id and Model via the Data Hub.
A synthetic UUID and PT-prefixed serial derive from the resolved disk
path. A rename or move changes them. No sidecar or guest disk write is
required. The installed EFI override skips this setup. Installer media
and the default UTM path keep the original firmware settings.

The legacy entry point on the test firmware fell inside a runtime data
range reclassified as conventional memory at handoff. The driver checks
the SMBIOS 2 entry and DMI checksums, copies both the entry and table to
reserved pages below 4 GiB and recalculates both checksums. Missing or
invalid firmware entries are left alone.

Use `python3 optics/check-boot.py --desktop --metal --platform LOG` on
a traced desktop run. The optional platform check requires the Data Hub
records, AppleSMBIOS registration and no sampled ReportCrash process.
Confirm in the guest with `sysctl hw.model`, `pmset -g ps` and
`ioreg -rd1 -c IOPlatformExpertDevice`. Inspect /Library/Logs/CrashReporter
for new reports because short-lived processes may escape sampling.

Run from experimental/intel on Apple silicon with UTM 10.0.2 QEMU frameworks,
Clang, lld-link and Python 3.9 or later. UTM_APP can override /Applications/UTM.app.

```sh
sh test-efi.sh "/path/to/OSX Server 10.6.dmg"
```

The script creates a temporary FAT drive with a freestanding x86-64 EFI
application and a disposable copy of the UTM firmware variables. QEMU
uses TCG, Q35, Core 2 Duo, two cores and 2 GiB RAM with networking disabled.
The supplied DMG or raw ISO/CDR is attached as a read-only SATA DVD.

A pass requires a GOP pixel fill and readback plus a read of the HFS+
signature and version at volume offset 1024. Supported layouts are a
bare HFS+ volume and an Apple partition map with 2048-byte blocks and
an Apple_HFS entry in the first 32 slots. The test does not mount HFS+,
validate the full image, launch Apple code or install an OS.

## VM storage

All Intel launchers default to a VM-Tests directory beside the checkout.
To select a different destination, set PT_VM_ROOT to an existing directory
on a non-boot volume. The launchers resolve aliases and reject the startup
and Data volumes before creating the guest. A missing destination fails
without falling back to the system temporary directory.

Each run uses a unique temporary workspace for firmware copies, variable
storage, boot files, serial output and preview frames. The shell removes
it on exit. Place PT_SCREENSHOT and any shell log redirection on a non-boot
volume too. macOS manages its own swap and system caches separately.

## Booting Apple's loader from HFS+

```sh
sh boot-snow.sh "/path/to/OSX Server 10.6.dmg"
```

Use trusted media only. This diagnostic runs code from the disc in a
guest. By default networking is disabled and no installation target is attached. It prints the EFI memory
map, file-open trace and kernel serial log. The default is 4096 MiB, two emulated Core 2 Duo CPUs
and a 90-second deadline to reach RTCLOCK. The probe then samples CPU 0's
kernel address space over a local QMP pipe for 90 seconds. Change the interval
with PT_OBSERVE_SECONDS (3 through 600). PT_RAM_MB overrides guest RAM.
Set PT_SCREENSHOT to a new file path to save the final guest display in PPM
format. The probe refuses to overwrite an existing capture.

```sh
PT_OBSERVE_SECONDS=180 PT_POINTER_TEST=1 PT_SCREENSHOT="$PWD/snow.ppm" sh boot-snow.sh "/path/to/OSX Server 10.6.dmg"
```

A pass requires a matching kernel banner, a nonzero context switch time,
an advancing scheduler tick, an allocated IOCatalogue, a nonzero root
vnode, a BSD root device, the launchd startup banner and a 32-bit framebuffer
with valid dimensions and row stride in PE_state. A short observation can
expire before the virtual DVD appears. The probe does not test WindowServer
or the installer UI. Kernel symbol addresses apply only to the tested
64-bit XNU 1456.1.25 release. Resolve symbols again before trying another build.

## Display modes and offline hardware checks

Set `PT_RESOLUTION` on either `test-efi.sh` or `boot-snow.sh`. The
default remains 1024x768. The other choices are 1280x720, 1280x800,
1280x1024, 1440x900, 1600x900 and 1920x1080. The EFI test requires
the exact requested mode and checks the bottom-right pixel. The boot
driver falls back to 1024x768 if possible and reports the actual Darwin
framebuffer. Unset `PT_INSTALLED_EFI` when requesting a resolution so
the driver is rebuilt. These are the standard video modes.
The bundled Metal desktop supports 1024x768, 1280x800, 1600x900 and 1920x1080.
Intel-98 uses the PPC screen profile to select the largest tested mode
that fits the available Mac window or full-screen area. **Custom** starts
full screen at the selected resolution. The launcher saves the display
profile and custom mode per disk. Control-Command-F toggles full screen.
Resizing scales the current guest image. Changing the guest mode still
requires a restart.

```sh
PT_RESOLUTION=1920x1080 sh test-efi.sh "/path/to/installer.dmg"
PT_RESOLUTION=1280x800 PT_OFFLINE_NIC=1 PT_POINTER_TEST=1 PT_OBSERVE_SECONDS=100 sh boot-snow.sh "/path/to/installer.dmg"
```

`PT_OFFLINE_NIC=1` adds an Intel 82545EM (8086:100f) without a peer.
The missing-peer warning is expected. The guest has no network backend.
The adapter ROM is disabled to avoid an unnecessary firmware PXE wait.
The default remains no NIC. Look for the Darwin startup markers and
the driver log. A driver start message alone cannot verify network I/O.

On UTM QEMU 10.0.2, the read-only retail DVD reached launchd at
1920x1080 with 4 GiB and Server reached it at 1280x800 with 2 GiB.
Both logged second-CPU startup and AppleIntel8254XEthernet startup.
The seven EFI mode checks covered both media across the tests.
These checks did not exercise an installed disk, accelerated graphics
or network traffic.

## Intel Ethernet

`PT_NETWORK` defaults to `none`. Choose `offline` for the legacy disconnected
card, `isolated` for QEMU's restricted IPv4 user network and private DHCP,
or `nat` to allow outbound connections including access to the local network.
No mode configures a bridge or forwards a host port. Keep old guests isolated
unless you specifically need outbound access. See the NAT test below for the scope of verification.

```sh
PT_NETWORK=isolated PT_NET_TEST=1 PT_OBSERVE_SECONDS=180 sh boot-snow.sh "/path/to/installer.dmg"
```

In the launcher, **Network** defaults to **Off**. **Isolated (no Internet)**
gives the guest a private IPv4 lease. **Shared Internet & LAN (NAT)** lets
the guest make outbound connections, including to the local network.
A successful connection does not guarantee that 10.6 Safari can load a
modern HTTPS site.

The optional test requires a finite observation period and isolated mode.
A local socket pair connects a private Ethernet peer to a QEMU hub. It
matches DHCP Discover, Offer, Request and ACK by MAC and transaction ID,
checks the guest uses the assigned address in ARP, then sends an ICMP
echo request from 10.0.2.99. Passing requires a reply from the guest with
the same random payload and a valid ICMP checksum. No packet capture is saved.
This checks the guest IP stack through the emulated 82545EM. It does not
exercise DNS, TCP, TLS or the public internet.

### Diagnosing DNS in 10.6

On the retail 10A432 test desktop with shared Ethernet, `dig +short
example.com` returned addresses and an HTTP connection by IP worked,
but `curl -I http://example.com` failed to resolve the host. The guest
logged a configd crash early in boot. Reconnecting Ethernet after Finder
started did not restore system lookups. Restarting the guest resolver
restored HTTP 200 and Safari loaded the page. The crash's relationship to
the DNS failure is still under investigation.

If affected, run this in **Snow Leopard Terminal** after login.

```sh
sudo killall mDNSResponder
```

Then try `http://example.com` in Safari. This is a per-boot workaround.

### NAT regression and guest OpenGL

```sh
PT_TEST_NAT=1 sh test-utm.sh
```

The optional diskless iPXE test enables the same NAT backend and 82545EM
as the launcher. It fetches an HTTP script from a temporary loopback
listener through 10.0.2.2, then requests a new random URL supplied only
in the response. This verifies TCP in both directions without public DNS
or an external server. No guest disk or host port forwarding is involved.

To test a real Snow Leopard GUI session, boot the read-only retail DVD
without PT_TARGET or PT_NEW_DISK_GIB. Use the existing local SMC setup.
An outbound-enabled guest can reach host services and the LAN.

```sh
PT_NETWORK=nat PT_WINDOW=1 PT_RAM_MB=2048 PT_OSK_FILE="/path/to/local-file" sh boot-snow.sh "/path/to/installer.dmg"
```

After selecting a language, open Utilities → Terminal in the installer.
On the host, run `sh test-guest-gl.sh`. It builds two x86-64 executables
with a Snow Leopard entry point, opens one temporary loopback socket per
executable and prints the corresponding guest commands. Run each printed
command in the guest Terminal. The installer has a writable RAM volume at
/var/tmp. The sender only serves the compiled probes. Each connection has
a four-minute acceptance deadline. To build without listening, use
`sh build-guest-gl.sh`. The printed directory contains both executables.

* guest-gl queries CGDisplayUsesOpenGLAcceleration and accelerated CGL
  pixel formats. It also draws an offscreen triangle and checks a red
  interior pixel and a blue background pixel. A rendering pass alone
  makes no assertion about hardware acceleration.
* guest-window displays a rotating, depth-tested cube for 20 seconds.
  Its title identifies the renderer. The frame counter records buffer
  submissions and includes intentional event waits. It is not a benchmark.

The retail 10.6 installer with standard VGA received both binaries over
NAT. Apple Software Renderer reported OpenGL 2.1. The triangle passed
and the cube was visible. Quartz Extreme returned 0 and CGL reported
zero accelerated pixel formats. A separate diskless check of UTM QEMU
10.0.2's vmware-svga register 17 returned 0x000000e3, without the
SVGA_CAP_3D bit (0x4000). Neither display provides guest 3D acceleration.
The guest reported 10.0.2.3 as its resolver. A public hostname failed
to resolve in both the guest and host test environment. See the proxy experiment below for a separate public web test.

### Public web access through the host

When host networking requires a managed proxy, the guest's normal DNS
path may fail. Run the following on the host for a disposable NAT guest.

```sh
python3 guest-web.py chatgpt.com
```

Alternatively, set `PT_NETWORK=nat PT_WEB_HOSTS=chatgpt.com` on
`boot-snow.sh` to start the same loopback service with the VM and close
it when the launcher exits. Use comma-separated lowercase names for
multiple hosts. Set `PT_WEB_PORT` to a free port from 1024 through 65535
to reuse a guest proxy setting across boots. By default the launcher
selects a free port. Without PT_WEB_HOSTS no proxy starts.

Set the guest's HTTP proxy to the printed 10.0.2.2 address and port.
Use an explicit HTTP URL such as `http://chatgpt.com/robots.txt`. The
host retrieves that path using HTTPS and its configured network policy.
The localhost service accepts GET only, for exact named domains, up to
4 MiB per response. It omits guest cookies and authorization headers and
rejects redirects, CONNECT, custom ports and non-200 responses. The
guest hop is cleartext. Use only for public content, never credentials
or private data. Stop the service with Ctrl-C or use --once.

The retail installer has Bash and no curl. Replace PORT with the printed
number in this guest Terminal check.

```sh
exec 3<>/dev/tcp/10.0.2.2/PORT
echo GET http://chatgpt.com/robots.txt HTTP/1.0 >&3
echo >&3
head -14 <&3
exec 3>&-
```

On the test DVD en0 was initially inactive and had no route. In this
single-guest QEMU default NAT subnet only, the following temporary
settings brought it up. Skip these if DHCP has already supplied a route.

```sh
ifconfig en0 inet 10.0.2.15 netmask 255.255.255.0 up
route add default 10.0.2.2
```

The guest received HTTP 200 and the public robots file (4616 bytes).
For a native application test, run `python3 -B test-guest-http.py` on the
host and enter the printed command in the disposable installer Terminal.
This starts its own single-request proxy and serves an x86-64 probe for
three minutes or until downloaded. The probe configures only its CFNetwork
stream. It leaves the system proxy settings alone. It uses the 10.6
CoreServices path for CFNetwork and checks the response body against a
SHA-256 header generated by the host. Look for `PASS` in the guest.
The host cannot see the guest's comparison result.

The retail installer received HTTP 200 and matched all 4616 bytes from
the public robots file. A deliberately incorrect digest failed the check.
This tests transfer integrity only. The header travels over the same
cleartext connection as the body.

Use `python3 -B test-guest-http.py --native` to test the default guest
resolver and then CFNetwork HTTPS with normal trust checks and no
Ptolemy proxy. Read the result in the guest. Delivery alone only proves
a connection to the host. On the managed test host, both host and guest
failed to resolve chatgpt.com. Setting the disposable guest's DNS entry
to 10.0.2.3 via scutil did not change the result. The HTTPS stage was
therefore untested. General browser connectivity remains unverified.

### OpenGL quad translation experiment

From the host run `python3 test-gl-bridge.py` to test the Metal triangle
pipeline without a guest. Exit 77 means there is no visible device.
The default requires Metal. Add `--reference` for the CPU rasterizer.
Add `--guest` with either renderer to serve a single instrumented cube
executable to a running disposable NAT guest. Run the printed command
in the guest installer Terminal. The default host accepts one connection
with a five-minute time limit.
The comparison mode accepts four connections with a nine-minute limit.

The compiled demo redirects glBegin(GL_QUADS), glColor3ubv, glVertex3fv
and glEnd. It reads the guest's model-view and orthographic projection
matrices, splits six flat-colored quads into twelve triangles and sends
normalized coordinates to a loopback renderer. The Metal shader maps
OpenGL depth to [0,1] and flips Y for bottom-up glDrawPixels readback.
The CPU reference and Metal use the same fixed 480x360 RGBA protocol.
A full frame travels back to the guest per draw. The guest submits only
the projected rectangle to glDrawPixels after the sample clears its buffer.
The full-frame copy still has a cost. It supports only this compiled demo,
with no changes to system OpenGL, WindowServer or third-party apps.

In the retail installer the CPU reference returned 141 frames in the
20-second demo. The guest displayed the cube. A subsequent independent
probe still reported Quartz Extreme 0 and no accelerated pixel formats.
The Metal backend requires a GPU-visible host for shader compilation,
depth testing and live validation. The preview renderer is separate.
`PT_REQUIRE_METAL=1 sh test-utm.sh` requires both GPU tests to pass.

### Separate guest OpenGL library

Run the following from the host once the disposable installer is ready.
The command prints a single line to run in the installer Terminal.

```sh
python3 test-gl-bridge.py --reference --guest --library
```

Omit `--reference` for the Metal backend on a GPU-visible Mac. The
launcher builds a normal x86-64 cube without the bridge define. It
delivers that executable and a separate dylib to /var/tmp. Only the
sample invocation loads the library. Keep it scoped to this one test
process. It does not modify the guest's frameworks or WindowServer.

The library handles glBegin, glEnd, glColor3ubv, glColor3f, glVertex3fv,
glVertex2f and glVertex3f. It keeps vertices for local replay. Each frame
assumes a single GL context, one opaque draw (up to twelve triangles
from quads, triangle lists, fans or strips), the demo's clear color, orthographic
projection and a 480x360 viewport. Applications with other GL state,
textures or additional entry points are outside this experiment. The
cube window title reports the local GL context. Check the guest library's
received frame count against the host count to verify offloading.

Only library mode uses length-prefixed RGBA packets. A 691200-byte
payload is raw pixel data. Otherwise each little-endian 32-bit tag
contains a nonzero pixel count in bits 0–30. With bit 31 clear, one
RGBA value repeats for that count. With bit 31 set, the count specifies
how many consecutive RGBA pixels follow. The encoder groups short runs
of one or two pixels into literal blocks. Build the guest library and
host together because older decoders reject literal tags.

The receiver rejects malformed or oversized packets. With no host,
the demo uses local GL. A partial reply causes local replay of the
interrupted draw and disables offloading for the rest of the process.

Retail DVD results using the CPU reference, with the demo's event waits
enabled and a 20-second guest clock interval per run:

| Run | Guest frames | Host frames | Response bytes |
| --- | ---: | ---: | ---: |
| Original executable and separate library | 160 | 160 | 879016 |
| Host unavailable | 349 | 0 | 0 |
| Interrupted during frame 11 | 339 | 10 | 56528 plus partial reply |
| Packaged launcher with library | 159 | 159 | 879124 |

The first run used the same executable from the prior local GL test.
The compressed responses saved 99.2% compared with shipping 160 full
frames. This ratio depends on the scene. The host path was slower than
local rendering. These results do not establish GPU acceleration.

### Measuring guest pixel submission

Run the following separately, after opening Terminal in the installer.

```sh
python3 test-gl-bridge.py --reference --guest --library --compare
python3 test-gl-bridge.py --reference --guest --library --verify
```

The first command prints a guest loop that alternates the order of two
pairs. PT_GL_FULL=1 submits the whole 480x360 image. The default projects
the vertices into window coordinates, rounds outward, pads by one pixel
and clamps to the viewport. GL_UNPACK_ROW_LENGTH preserves the original
stride when drawing from the first pixel in the rectangle. The sample
clears the framebuffer to the same background as the host before every
draw. This optimization depends on that behavior.

The second command compares the first GL back buffer to the full decoded
host image. It checks all 172800 RGB pixels, tolerates a one-unit rounding
difference per channel and ignores alpha. Run it separately because
reading pixels forces synchronization. The retail installer verification
reported zero out-of-tolerance pixels and zero GL errors. A separate
bounded test of BGRA with reversed packed integers gave 341 and 342
frames versus 341 and 340 for RGBA, so the bridge retains RGBA.

See [GL-SAMPLES.csv](GL-SAMPLES.csv) for the four retail installer runs
on the CPU reference renderer. Each run uses the same 20-second guest
clock interval and the same intentional event waits.

| Pixel submission | Frames per run | Mean pixels per frame | Mean guest draw time |
| --- | --- | ---: | ---: |
| Full | 163, 164 | 172800 | 89.44 ms |
| Projected rectangle | 340, 342 | 48210 | 26.14 ms |
| Local OpenGL control | 353, 354 | — | — |

Geometry covers the matrix and vertex work. Exchange includes network
transit, host rendering, encoding and the response. Host render and reply
durations are measured separately on the host and overlap that interval.
Decode expands pixel runs. Draw measures guest GL submission and state
restoration, excluding the buffer swap. Timings use each system's own
mach clock. These are workload measurements, not display refresh rates.

## Direct display and Metal

```sh
PT_VIDEO=ramfb sh test-efi.sh "/path/to/installer.dmg"
PT_VIDEO=ramfb PT_WINDOW=1 PT_NETWORK=isolated sh boot-snow.sh "/path/to/installer.dmg"
PT_REQUIRE_METAL=1 sh test-utm.sh
```

`PT_VIDEO=ramfb` uses 2048 MiB of file-backed guest RAM in the temporary
non-boot workspace and requires 1024x768. Allow at least 2 GiB free and
use a private volume because this file contains all guest memory until
cleanup. The probe briefly pauses the VM to compare the 32-bit BGRX
framebuffer in low RAM against a QMP reference. Once every pixel matches,
the Swift window samples that region directly at a target of 30 Hz.
The guest may write during a frame read, so tearing is possible.
The default `std` display retains widescreen modes and QMP snapshots.

The direct preview attempts host Metal scaling and presentation. Set
`PT_METAL=0` for AppKit or `PT_METAL=1` to try Metal with the standard VGA
preview. A failed offscreen texture readback or missing device selects
AppKit. The test suite skips unavailable devices unless `PT_REQUIRE_METAL=1`
is set. The Core Graphics reference and Metal test scale four distinct
BGRX corners with zero padding into a 16×8 BGRA image. A vertical inversion
triggers a second readback with the correction applied. Any remaining
mismatch disables GPU presentation.
It does not test a visible window. Guest drawing is still software-based.
Snow Leopard has no accelerated graphics driver for this framebuffer.
Quartz Extreme, guest Core Image acceleration and guest OpenGL acceleration
remain unsupported.

## Interactive preview

With swiftc installed, use a local Mac window for the disposable guest.

```sh
PT_WINDOW=1 PT_OSK_FILE="/path/to/local-file" sh boot-snow.sh "/path/to/installer.dmg"
```

The default preview uses local QMP frame captures. No network listener is opened.
The preview fits the guest aspect ratio inside the window and uses the
same rectangle for tablet coordinates. Letterbox margins ignore new
clicks. QMP selects the absolute tablet when the PS/2 mouse is current.
The preview forwards mouse motion, left and right clicks, vertical
scrolling, Home, End, Page Up, Page Down, arrow keys and ANSI
typing keys including Shift and Backspace. Command-C, Command-X, Command-V and Command-E are handled by the preview.
Other Command, Control and Option shortcuts stay on the host. Wait for the language chooser before pressing Return. Without a writable
target the window closes after 600 seconds of observation by default.

### Installer drops and file exchange

Run `sh boot-snow.sh` without an argument to open the Intel installer
chooser. Drop one trusted DMG, ISO, CDR or Toast image, or click
**Choose Installer**. This enables PT_WINDOW automatically and keeps
the same SMC, firmware, storage and graphics options as the command line.
The separate PowerPC machine library is unchanged.

### Desktop drops and disk images

In Intel-101 leave **Share text and receive files** checked. In Snow Leopard,
open **Enable Sharing at Login** on PTCLIP once in a saved session. This
copies **Ptolemy Clipboard** to the guest user’s ~/Applications, starts
it and adds it to that account’s Login Items. Remove it in the guest
under **System Preferences → Accounts → Login Items** to stop automatic
startup. To run it for one boot, open **Ptolemy Clipboard** on PTCLIP
directly. The launcher waits up to 90 seconds for the helper on a drop
and shows instructions and progress in the window title.

Drop files on the guest display to copy them to the guest Desktop.
In Intel-119 you can also copy files in Finder, press Command-V in the
guest window, review the selection and confirm the Desktop copy.
A single disk image still offers insertion. A path copied as plain
text stays text.
ZIP files stay intact. Each folder becomes a .tar archive, matching PPC.
Transfers use a private adapter and work offline. Each file must be
smaller than 4 GiB. The helper checks SHA-256 before publishing the
completed file and adds a number to duplicate names. The transfer
copies data only. Use a disk image to retain resource forks.

For one DMG, ISO, CDR, Toast, IMG or RAW file choose **Insert** for
read-only media. **Copy File** is available for images under 4 GiB.
Insertion works without the helper. Intel-105 gives installed snapshots
a SATA DVD tray for ISO, CDR and Toast images with whole 2048-byte
sectors. Other images and additional volumes use USB storage.
Eject the DVD in Finder to reuse the tray. To disconnect the most recent
volume immediately, eject it in Finder and then press Command-E.
Up to six inserted disks may remain connected.

Keep network shares connected and images unchanged until ejected. If
the share reports unsupported byte-range locking, insertion retries once
with file locking disabled for that read-only image. Lock conflicts,
permission failures and writable VM disks never use this fallback.

### Full-screen games

The bundled accelerated engine in Intel-100 and later accepts the additional
32-bit framebuffer layout used during a Snow Leopard full-screen
OpenGL transition. Intel-102 also handles 800×600 with a padded row
of 832 pixels and restores the desktop size when the game exits.

In an accelerated Intel-102 guest, wait for the game to change
resolution. Move the pointer over the game and press Control-Command-G
to capture relative mouse movement. Control-Command-Escape releases
the pointer. Losing focus or changing guest resolution releases it too.
In Intel-119, hold Shift while moving with W, then release Shift without
releasing W. Movement should continue until W comes up. Check that
switching windows releases both keys. Fast pointer movements now use
the full signed 16-bit pipe range. The display follows the current
guest aspect ratio during a window resize.
With the pointer free, Control-Command-Escape opens the guest Force
Quit dialog. Closing a disposable VM still discards its changes.

For Halo Universal, use Pixel + Vertex Shaders and let the intro run.
Navigate the menu with the arrow keys and keypad Enter. Control-Return
also sends keypad Enter. With USB audio disabled Halo can stop at the
Audio MIDI Setup warning. An early exit during a QuickTime intro crashed
one test run. Intel-104 restores surface detail missing in Intel-103.
The 800×600 timedemo returned to the 1600×900 desktop. A successful
timedemo does not establish full campaign or texture accuracy.

See [Game benchmarks](GAME-BENCHMARKS.md) for the Halo, Quake III and
Doom 3 timedemo settings and optional full-screen capture procedure.

### USB sound

Intel-99 enables USB audio playback by default for installed disks with
the bundled engine. Accelerated graphics and Optimized CPU modes offer
**Ptolemy USB Audio** in the guest at 44,100 Hz, 2-channel 16-bit.
Use Applications → Utilities → Audio MIDI Setup in Snow Leopard to
check the default output. Allow a few seconds for the device list to load.
The regular command-line launch needs PT_AUDIO=1 to enable sound.

### Text clipboard

For installed disks the bundled Intel-101 build enables **Share text and
receive files** by default and remembers audio and sharing choices per
disk. Start the helper as described under [Desktop drops and disk images](#desktop-drops-and-disk-images).

Command-V sends Mac text in one paste.
Command-C or Command-X shares selected guest text with the Mac. The
limit is 1 MiB of UTF-8 text per transfer. Only share with trusted guests.

Guest Copy or Cut keeps subsequent Paste inside the guest until you copy
on the Mac again. Command-Shift-V always uses the guest clipboard.
With sharing off, Command-C, X and V stay inside the guest. Control-Command-V
explicitly types one line of up to 256 printable US keyboard characters.
A click, keypress or loss of focus cancels typing.

For a command-line test use

```sh
PT_CLIPBOARD=1 PT_WINDOW=1 PT_OSK_FILE="/path/to/local-file" sh boot-snow.sh
```

In an installer Terminal you can run `/Volumes/PTCLIP/pt-clip` directly.
Clipboard sharing attaches a helper disc and an extra Intel Ethernet adapter.
The adapter at 02:50:54:43:4c:02 uses a private socket pair with no external
network or host listener. It offers DHCP at 192.0.2.2/30 without a
gateway. The installer Terminal runs as root and the helper can bring
up this specific interface there. For installed users, enable DHCP on
that adapter if the helper reports a missing address. PT_NETWORK still
controls the regular adapter independently.

### Shutting down

When PT_WINDOW=1 and a writable target is attached, there is no observation
cutoff after RTCLOCK unless PT_OBSERVE_SECONDS is explicitly set. The window
asks for confirmation before powering off. Use guest shutdown to finish
disk writes. The launcher exits on a guest restart. It does not boot the
installed system automatically.

## Optional installation target

Set PT_NEW_DISK_GIB to create a blank, persistent QCOW2 disk on the VM
volume. The size is the virtual capacity in GiB. The file grows as data
is written. The launcher prints its path and preserves it when the guest
exits. The creation helper uses UTM's qemu-img framework.

```sh
PT_WINDOW=1 PT_NEW_DISK_GIB=32 PT_OSK_FILE="/path/to/local-file" sh boot-snow.sh "/path/to/installer.dmg"
```

To reopen a test disk, use PT_TARGET with its full path instead of
PT_NEW_DISK_GIB. This attaches the image **writable** on the second
SATA port. Only use a dedicated test image. The launcher rejects devices,
symlinks, backing chains, external data files and images on the startup
volume. The DVD remains read-only. With the target present the DVD may
become disk1s3. Identify devices by capacity and model before formatting.
Passing an installer path always boots the DVD. Use a window for installation
work. Headless tests still stop at their deadline.

## Open Snow Leopard in Ptolemy

Choose **Machine → Open Snow Leopard…** and select the original installed
QCOW2 or a retail installer image. Choose an external workspace and your
local AppleSMC file if prompted. The installer preview is temporary.

For installed disks Intel-101 defaults to **Keep changes between boots**
and remembers the choice per disk. The original stays read-only. A folder
such as `Snow-Desktop-02.ptolemy-save` in the workspace holds changes.
The launcher normally uses the disk’s parent folder. Hover over the session
menu to see the save path. Always select the original QCOW2 to resume.

Use **Apple → Shut Down** in Snow Leopard before closing Ptolemy or
backing up both the original disk and its save together. Powering off
during writes risks damage. Keep the original in place and unchanged.
The save depends on it. **Temporary • start from original** leaves the
save untouched and discards that session’s changes on exit.

USB playback and isolated Ethernet are optional. The experimental X1600
option uses a private emulator executable selected by the user or supplied
in PT_OPTICS_QEMU. It enables Metal, MWAIT and the JIT. Build 75 uses strict rendering
on installed snapshots. Earlier private binaries may stall at the first
unsupported Setup Assistant draw.
See [the installed graphics test](optics/README.md#installed-snow-leopard-test)
for limitations. UTM firmware, Python 3.9+, Swift, Clang and lld-link
are required locally. The bundle includes no AppleSMC key or guest media.

## Boot an installed disk

The command below writes directly to the guest disk. Set `PT_SNAPSHOT=1`
to discard changes at exit. Set both `PT_SNAPSHOT=1 PT_SAVE_CHANGES=1`
to keep changes separately under the workspace root with a read-only
original. Use the same workspace root and original path to resume.
Use `PT_AUDIO=1` for USB playback on a CoreAudio build. Networking
and playback default off on the command line.

After a clean guest restart, wait for QEMU to exit. Keep a backup of the
offline image. To boot without the DVD, use an existing target only.

```sh
PT_WINDOW=1 PT_TARGET="/path/to/Snow.qcow2" PT_OSK_FILE="/path/to/local-file" sh boot-snow.sh --installed
```

This mode expects the GUID layout created by Disk Utility with an EFI
partition and one journaled HFS+ partition. The EFI adapter reads the
512-byte logical partition while the guest retains write access to the
virtual disk. Do not attach the same image to multiple VMs.

By default the helper rebuilds its EFI driver every time. To avoid a
runtime dependency on lld-link, set PT_INSTALLED_EFI to a trusted copy
of esp/pt.efi from the printed workspace of an active --installed boot.
Rebuild after changing the EFI sources. The driver runs in the x86 guest.
Use native ARM64 Python, Clang, Swift and QEMU on the host.

Run the host regression test for partial reads and fragmented forks on
512-byte and 2048-byte media with the following commands.

```sh
clang -Wall -Werror -fshort-wchar -O2 test_hfs.c -o ./test-hfs && ./test-hfs
rm -f ./test-hfs
```


## Input and startup diagnostics

The guest has an OHCI controller, USB keyboard and absolute pointing device.
PT_POINTER_TEST=1 sends one motion event once the tablet and USB HID driver appear and QMP selects an absolute device.
It does not click. A capture taken before the display switch may still show
text. Compare the final cursor location with the top left starting position.

After BSD root, the probe samples selected process names about every 15
seconds. The live list can change during the read. Seeing WindowServer and
LCA (the language chooser) establishes that those processes started. A
visible, responsive language dialog requires separate verification. The
kernel-specific offsets for this sample are _allproc and the proc name
field read by _proc_name.

The default guest omits AppleSMC. If you already have an OSK file for
your VM, set PT_OSK_FILE to its local path outside the checkout. The
reader accepts 64 printable ASCII bytes excluding double quotes and
backslashes, with an optional LF or CRLF. It sends the configuration to
QEMU through an anonymous pipe. No key is included. The test checks
format only. A DSMOS arrival message does not verify the supplied value.

Run host-only tests from this directory with
`python3 -B -m unittest test_kernel_probe`.

## Firmware and guest changes

- relocate.py checks the SHA-256 of the installed UTM x86-64 firmware and
  creates a disposable image. It shifts the PEI and DXE volumes and LockBox
  by 32 MiB, rebases the in-place PEI modules and repacks the compressed
  firmware volume. This is specific to the tested binary and S3-disabled
  Q35 guest. Other firmware builds are rejected. Set PT_STOCK_OVMF=1 for
  an unmodified control run. Never use the temporary firmware on hardware.
- The new EFI map has contiguous free pages from 0x100000 to 0x2805fff.
  Stock OVMF reserves pages at 0x806000 and 0x820000 that overlap the
  driver cache and runtime requests in Snow Leopard.
- The temporary FAT disk contains only the EFI driver and startup script.
  The launcher looks for pt.efi on FS0 then FS1 because the target EFI
  partition can take FS0. After map -r, FS0 is the SATA DVD on the tested
  DVD configurations. Installed mode uses FS1 after remapping.
  The driver provides console
  mode tracking and exposes the x64 PE slice of boot.efi on read.
- The driver attaches OVMF's Graphics Output Protocol to ConsoleOutHandle
  when it is missing there. It selects the configured direct BGR mode and
  checks the reported dimensions, stride and framebuffer capacity.
- The HFS+ adapter supports ASCII paths and data fork overflow extents.
  It limits the catalog to 128 MiB and the overflow tree to 32 MiB. The
  overflow tree itself must fit in its inline extents. There is no directory
  enumeration or symlink resolution. The DVD has no separate partition
  handle and the loader reports no root UUID.
- In this firmware layout, two different kernel allocations shared guest
  physical page 0x86. The EFI driver reserves that single page at 0x86000
  before starting the loader. This workaround is specific to this VM.
- The Data Hub advertises a 250,025,000 Hz FSB with a 4x multiplier.
  Exactly 1 GHz overflows the low 32 bits of the ticks-to-ns conversion.
  The 100 ppm offset also clears the 1,000,067,800 Hz threshold for the
  fast commpage clock routine.
- idlehalt=0 avoids an MWAIT general protection fault in the power management
  driver under stock TCG. This can keep the host CPUs busy during the probe.
  The [private X1600 installer](optics/README.md#read-only-retail-installer)
  supports an experimental PT_SNOW_IDLE=1 override with a rebuilt emulator.
  io=0x4 logs driver starts.

## Observed results

Server 10A433 (2 and 4 GiB) and retail 10.6 (4 GiB) mounted disk0s3
and started launchd. Server used AppleAHCI and the ATAPI DVD driver,
then initialized RAM disks. The missing root UUID did not prevent automatic
root discovery.

The 90-second probe verified a 1024x768 framebuffer with a 4096-byte stride
and 32-bit depth on Server (2 GiB) and retail (4 GiB). Both registered USB
input. Allow several minutes for the display switch.

With the AppleSMC configuration from the public
[OSX-KVM example](https://github.com/kholia/OSX-KVM/blob/master/OpenCore-Boot.sh),
retail (4 GiB) and Server (2 GiB) reached the language chooser. Selecting
English with Return opened Install Mac OS X and Install Mac OS X Server,
respectively. Server (4 GiB) also displayed the language chooser. No OS
installation was attempted. The launcher does not download configuration
or bundle a key.

Without AppleSMC, the screen remained gray and serial output showed
"Waiting for DSMOS...". A control run with QEMU's default invalid key
showed "DSMOS has arrived" but did not reach the chooser. ReportCrash
appeared in both successful and unsuccessful runs. Its presence alone
does not identify a failing component.


A separate retail test used Disk Utility to partition a new 32 GiB
QCOW2 disk with GUID and Mac OS Extended (Journaled). First Aid verified
the volume. A second boot using PT_TARGET found the saved GUID partition
and HFS+ volume and mounted the installer DVD as disk1s3.

The retail default installation reported success and requested a restart.
An offline qemu-img check passed. The installed catalog occupied 128 MiB,
exceeding the original 64 MiB limit. With the increased limit, --installed
loaded boot.efi, mach_kernel and Extensions.mkext from the HFS+ partition,
mounted disk0s2 and reached the Setup Assistant country selector with 4 GiB
RAM and compatible AppleSMC configuration. No desktop login was tested.
Server has only been tested through the installer UI.


### Trimming clear pixels per band

Run the following host commands separately with the retail installer
Terminal open. Each prints its own guest command.

```sh
python3 test-gl-bridge.py --reference --parity --bands
python3 test-gl-bridge.py --reference --guest --library --shapes --compare --bands
python3 test-gl-bridge.py --reference --guest --library --compare --bands
```

By default the library splits the projected draw rectangle into eight-row bands.
For each band it scans inward from the left and right until it finds
non-background pixels. It skips blank bands and joins adjacent bands
with identical horizontal bounds. All draws share one pixel-store setup
and use the original row stride. This assumes a freshly cleared guest
back buffer with the demo's background color. The wire format, depth
test and host rasterization are unchanged.

Set `PT_GL_BANDS=0` in the guest for one rectangle. `PT_GL_FULL=1`
overrides both modes. The comparison with `--bands` runs a single rectangle, bands, bands, then a single
rectangle. Each process animates for 20 guest seconds with the same
event waits. The guest streams timing reports over the delivery socket
after downloading both files. The host checks that presented frames,
received frames and rendered batches agree for each run. Draw time
includes the scan and GL calls. Use the separate parity check for
readback to avoid adding synchronization to timing runs.

The [eight CPU reference samples](GL-BANDS.csv) used the retail installer
on a 2 GiB VM. Both runs per mode had matching guest and host counts.

| Workload | Rectangle frames | Band frames | Mean draw ms, rectangle | Mean draw ms, bands |
| --- | --- | --- | ---: | ---: |
| Smooth scenes | 272, 274 | 346, 347 | 33.59 | 18.46 |
| Cube | 340, 342 | 360, 359 | 26.06 | 23.18 |

The average frame count increased 26.9% and 5.4% respectively. The
three fixed scenes also matched local OpenGL within one RGB level at
every pixel. These measurements compare guest submission strategies
with the same CPU renderer. The guest still performs a software copy.

### Smooth triangle parity

Boot a disposable NAT guest and open the installer Terminal as above.
Run one host command at a time and enter the printed command in the guest.

```sh
python3 test-gl-bridge.py --reference --parity
python3 test-gl-bridge.py --reference --guest --library --shapes --verify
```

The first command runs the same executable twice, first locally and then
with the bridge. Each run streams three 480×360 RGBA back buffers through
descriptor 3 over NAT. This avoids filling the DVD's small RAM disk.
The check requires three distinct gradients, exactly three host batches
and at most one level of difference per RGB channel at every pixel.
Alpha is unspecified. Omit --reference to exercise Metal on a GPU-visible
host. The startup test checks depth and the vertical orientation of a
gradient before serving any requests.

The retail DVD with Apple Software Renderer and the CPU reference passed
all 518,400 pixels across the octahedron, star fan and strip. The largest
channel difference was one. The host sent 641,460 bytes for three batches.

The second command animates the scenes for 20 guest seconds and checks
the first returned frame against the guest back buffer. An exploratory
run including three captures per process presented 447 local frames and
270 bridged frames. Guest pixel submission averaged 33.64 ms compared
with 0.20 ms of host CPU rendering. These are single samples with event
waits and extra verification on the bridged side. They establish neither
a speedup nor Metal or Quartz Extreme support.

### Measuring mixed RGBA encoding

Run each command separately and use its printed command in the disposable
installer Terminal. The host chooses the encoding on each connection.
Both paths use the same banded guest draws and decoder.

```sh
python3 test-gl-bridge.py --reference --shapes --compare-runs
python3 test-gl-bridge.py --reference --compare-runs
```

The [eight CPU reference samples](GL-ENCODING.csv) use runs only, mixed,
mixed, runs only. Each lasts 20 guest seconds with event waits. Bytes
per frame divide total response bytes by total frames for each pair.

| Workload | Encoding | Frames | Bytes per frame | Mean guest decode |
| --- | --- | --- | ---: | ---: |
| Smooth scenes | Runs | 337, 340 | 209054 | 1.89 ms |
| Smooth scenes | Mixed | 361, 362 | 110792 | 0.31 ms |
| Cube | Runs | 351, 352 | 5514 | 0.29 ms |
| Cube | Mixed | 353, 352 | 5526 | 0.30 ms |

Mixed encoding reduced gradient traffic per frame by 47.0% and raised
the mean gradient frame count by 6.8%. The cube results were effectively
unchanged. Guest and host counts agreed in every run. The separate
`--reference --parity --verify` check passed with a maximum RGB delta of
one across all three scenes. These samples measure the CPU reference
bridge. GPU execution remains unverified.

### Guest texture upload experiment

The [texture tests](GL-BLIT.csv) used Apple Software Renderer on the
retail DVD. Both prototypes updated an RGBA8 texture with glTexSubImage2D
and used glBlitFramebufferEXT with nearest filtering to copy it into the
guest back buffer. Both passed the three-scene RGB comparison and first
frame readback. Each experiment used two 20-second runs per mode with
the existing event waits, in control, prototype, prototype, control order.

| Upload strategy | Mean control frames | Mean texture frames | Mean control draw | Mean texture draw |
| --- | ---: | ---: | ---: | ---: |
| Single projected rectangle | 364 | 271 | 18.97 ms | 37.76 ms |
| Same bands as control | 365 | 201 | 19.11 ms | 62.76 ms |

The first variant submitted roughly twice the control's pixels. The
second variant matched its area closely but added many separate texture
updates and copies. Both were slower, so the library keeps banded
glDrawPixels. The CSV records the discarded prototypes for reference.

### Fixed-work OpenGL comparison

Run each command separately and enter its printed command on the guest.

```sh
python3 test-gl-bridge.py --reference --benchmark --shapes
python3 test-gl-bridge.py --reference --benchmark
```

Each process presents 240 frames from the same executable. The shape
workload rotates each scene for 80 frames. The cube makes one revolution.
The guest polls for events without the 25 ms wait, times the draw loop
through a final glFinish and reports guest elapsed time. The order is
local, bridge, bridge, local. The host checks both bridge counts against
the guest reports. All rates use guest seconds and include buffer swaps
and first-frame connection costs. They do not measure host display refresh.

The [fixed-work samples](GL-FIXED.csv) used the 2 GiB retail DVD guest
and the CPU reference renderer. Each workload transferred exactly the
same number of bytes in both bridged runs.

| Workload | Local frames per guest second | Bridged frames per guest second |
| --- | ---: | ---: |
| Smooth scenes | 54.59, 55.05 | 33.82, 33.82 |
| Cube | 31.97, 32.18 | 32.98, 32.59 |

Local rendering was faster for the smooth scenes. The small difference
on the cube needs more samples before drawing conclusions. These tests
measure the full round trip, including guest presentation. They do not
establish a GPU speedup or system-wide acceleration.

### Host presentation and offscreen throughput

Use the same disposable NAT installer setup as the fixed-work test.
Run one command at a time and enter the printed command in the guest.

```sh
python3 test-gl-bridge.py --reference --offscreen --parity --save-scenes
python3 test-gl-bridge.py --reference --offscreen --benchmark --shapes
python3 test-gl-bridge.py --reference --offscreen --benchmark
python3 test-gl-bridge.py --reference --host-display --shapes
```

The first command saves three verified PPM images in a new directory
on the VM test volume. Omit --save-scenes to discard them. Host images
use top-down RGBA. The comparison reverses row order to match glReadPixels.
The final command requests a separate AppKit window. A missing screen
returns 77. Omit --reference to request Metal rasterization on a host
with a visible Metal device. Both renderers use a CPU-accessible image.

In these opt-in modes, the library sends one 864-byte triangle batch and
waits for a little-endian 32-bit acknowledgement with bit 31 set and
the remaining bits equal to the one-based frame number. The host creates
a Core Graphics image first. The acknowledgement does not guarantee a
physical display refresh. The guest still clears and swaps its window,
but the rendered geometry is only on the host. Guest screenshots and
glReadPixels cannot recover it. Leave both flags off to return pixels
to the guest. The separate preview does not forward input or integrate
with WindowServer. This experiment provides no guest Quartz Extreme.

The [offscreen measurements](GL-OFFSCREEN.csv) used Apple Software
Renderer locally and CPU reference rasterization on the host. Each
trial ran 240 fixed frames. Rates are frames per guest second.

| Workload | Local guest | Offscreen host | Host reply per trial |
| --- | --- | --- | ---: |
| Smooth scenes | 55.20, 54.23 | 174.06, 176.88 | 960 bytes |
| Cube | 32.04, 32.18 | 169.13, 176.12 | 960 bytes |

These are different output paths. Only local runs displayed the result
inside Snow Leopard. The three host test images matched all 518400 RGB
pixels within one level per channel. Guest readback passed separately.
The test session had no AppKit screen or Metal device, so visible host
presentation and GPU throughput remain unverified.

### Desktop overlay for the OpenGL demo

The opt-in preview combines the guest desktop with one host-rendered
480×360 demo window before scaling. The guest sends the top-left
content position as two signed little-endian 32-bit integers after each
864-byte geometry batch. This assumes one 1× guest screen. After host
acknowledgment the library clears the guest drawable to a blue key.
The Swift preview replaces keyed pixels within the clipped window bounds.
A darkened key approximates a foreground window's black shadow. Raw
guest screenshots still contain the blue key.

In the Intel experiment directory, create a private directory on the
external VM volume and note its absolute path.

```sh
export PT_GL_OVERLAY="$(python3 vm_storage.py)"
echo "$PT_GL_OVERLAY"
PT_NETWORK=nat PT_WINDOW=1 PT_RAM_MB=2048 PT_OSK_FILE="/path/to/local-file" sh boot-snow.sh "/path/to/installer.dmg"
```

In a second terminal in the same working directory, use the printed path
for the same VM. Open the guest installer Terminal and run the guest
command printed by the bridge.

```sh
export PT_GL_OVERLAY="/absolute/path/printed/above"
python3 test-gl-bridge.py --reference --overlay --shapes
```

For the experimental GPU path set `PT_METAL=1 PT_METAL_OVERLAY=1`
on the preview launcher. Omit `--reference` on the bridge for Metal
triangle drawing. The two flags control host presentation and keyed
composition respectively. Composition uses a shared Metal buffer and
waits for the compute pass before the preview draws the image. A failed
compute pass falls back to CPU composition. This is still a host overlay.

Run `PT_REQUIRE_METAL=1 PT_TEST_NAT=1 sh test-utm.sh` to require hardware.
The suite checks the display, then compares GPU output with byte-exact
expected images for clipping, occlusion and shadows. It also exercises
the triangle bridge protocol on Metal, including packed pixel returns and
overlay publication. Missing hardware returns 77. A shader build error or
incorrect pixels fail the test. These GPU checks have not yet run on a
visible device.

The bridge exclusively creates gl.rgba in that directory and removes
it when the launcher exits normally. The host and preview lock this
single slot (eight origin bytes followed by top-down RGBA) during writes and reads. The preview samples
the latest available frame at the desktop refresh cadence. Acknowledged
frames can outnumber preview updates. A second publisher must use its
own directory. Without --overlay, normal pixel return remains available.

Key-colored foreground pixels and translucent windows can give incorrect
results. Desktop capture and frame delivery are asynchronous, so a drag
can briefly expose the key. This demo does not accelerate WindowServer,
enable Quartz Extreme or provide OpenGL readback to guest applications.

On the retail installer the CPU reference acknowledged 596 and 613
batches in two runs (2384 and 2452 response bytes). The headless Swift
compositor matched a separate pixel calculation on 14 paired captures,
including two before the key appeared. At (272, 135), Terminal covered
97089 pixels and shaded 15511. The demo moved to (420, 229) in the
first run. In the second, at (639, 501), only the top-left corner was
on screen. All 102770 fully keyed pixels were replaced. Synthetic tests
also cover a visible interior with all four corners obscured, complete
occlusion, invalid coordinates and short frames. Live AppKit presentation
and Metal execution remain unverified.
