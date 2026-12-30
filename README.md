<p align="center"><img src="assets/github-social-1280x640.jpg" alt="Ptolemy" width="640"></p>

# Ptolemy

[docs/open_letter.md](docs/open_letter.md): An Open Letter on the Use of AI in the Project

Ptolemy is a PowerPC Mac emulator for Apple silicon. It runs Mac OS 9.2.2 and Mac OS X from 10.2 Jaguar to 10.5 Leopard
for PowerPC, unmodified, in a window or full screen. 10.0 and 10.1 start too, for the curious. The systems keep their
own kernel or nanokernel, drivers, Finder and applications. Their PowerPC code is translated to ARM64 and runs on the
Mac's CPU cores under Hypervisor.framework. Their own graphics drivers drive an emulated ATI Radeon 9700, Radeon 9000
or 3dfx Voodoo 5 5500, and that card's 2D and 3D work runs on the Mac's GPU through Metal.

**1.0.** A hobby project, made for fun by a human and several frontier models. Most applications and games have
never been tried; reports are welcome.
[Download](#download) · [What it does](#what-it-does) · [How it works](#how-it-works) · [Changes since beta 6](#changes-since-beta-6)

<p align="center"><img src="assets/screenshots/ptolemy-window.png" alt="Ptolemy's window with its machines" width="720"></p>

## What it does

If you miss your Power Mac G4 or PowerBook G4, Ptolemy gives you one back, in a window on your Mac.

- **Your own system, installed as it was.** Make an image of your Mac OS 9.2.2 CD or your Mac OS X CDs or DVD and drop
  it onto Ptolemy's window. Choose the disk size, and the installer runs as it did then. Ptolemy does not include or
  download Apple software.
- **Mac OS 9 on its own.** Mac OS 9.2.2 starts by itself, not as Classic inside Mac OS X. It has sound, the network,
  and 3D on the Radeon 9000 (RAVE and ATI's OpenGL). Optionally, a Voodoo 5 sits beside the Radeon for Glide games.

  **If you miss the OS X Dock in OS 9, try [Ptolemy Dock](https://github.com/dadanobel/ptolemy-dock).**
- **Faster than any real G4.** On a MacBook Air with the M4, Geekbench 2 scores 6638 in Tiger on one emulated
  G4 and 7481 in Leopard on two. The fastest real G4, a Power Mac G4 with two 1.42 GHz processors, averages
  about 1220.
- **3D on the Mac's GPU.** Quartz Extreme and Core Image work, and so do games. In Mac OS X: Halo, Doom 3, Quake 3,
  Unreal Tournament 2004. In Mac OS 9: Unreal, Unreal Tournament, Tomb Raider, Carmageddon 2, F/A-18 Korea.
- **At home on today's Mac.** You get:
  - the clipboard both ways, Mac OS 9 included;
  - files dropped onto the window;
  - disk images inserted as USB disks;
  - sound and the network;
  - the Mac's camera in Photo Booth;
  - a web gateway that lets the old Safari open today's HTTPS sites.
- **Several machines.** Each machine has its own settings:
  - its own disk: a sparse bundle, which takes only the space it uses;
  - a processor: G3 750, G4 7400, G4 7455, G4 7447A, or a Dual G4 in Leopard;
  - a graphics card and 512 MB to 2 GB of memory;
  - a **CPU Speed** slider, from a G3 at 233 MHz up to your Mac's own speed, for old games that run too fast.
- **In your language.** Ptolemy's interface is available in English, German, Spanish, Brazilian Portuguese, Russian,
  Japanese and Simplified Chinese.

<p align="center">
  <img src="assets/screenshots/unreal-tournament-mac-os-9.jpg" alt="Unreal Tournament in Mac OS 9 on the Radeon 9000" width="30%">
  <img src="assets/screenshots/halo-tiger.jpg" alt="Halo in Mac OS X Tiger" width="36%">
  <img src="assets/screenshots/doom3-leopard.jpg" alt="Doom 3 in Mac OS X Leopard" width="30%">
</p>
<p align="center"><sub>Unreal Tournament in Mac OS 9 · Halo in Tiger · Doom 3 in Leopard</sub></p>

### Systems

| System | Machine | Graphics | Ptolemy Tools | Status |
|---|---|---|---|---|
| Mac OS 9.2.2 | Power Mac G4 (Sawtooth), G3 or G4 | Radeon 9000; Voodoo 5 5500 beside it or alone | Tools Classic | Supported |
| Mac OS X 10.5 Leopard | PowerBook G4, one or two G4 | Radeon 9700 | Yes | Supported, best tested |
| Mac OS X 10.4 Tiger | PowerBook G4, G3 or G4 | Radeon 9700 (9000 optional) | Yes | Supported, best tested |
| Mac OS X 10.3 Panther | PowerBook G4, G3 or G4 | Radeon 9700 | Yes | Supported |
| Mac OS X 10.2 Jaguar | PowerBook G4, G3 or G4 | Radeon 9000 | Yes | Supported |
| Mac OS X 10.1 Puma, 10.0 Cheetah | PowerBook G4, G3 or G4 7400 | Radeon 7500, the first Radeon | No | For the curious |

<p align="center"><img src="assets/readme/beta6-mac-os-9.jpg" alt="Mac OS 9: Radeon 9000 for the desktop, RAVE and OpenGL; Voodoo 5 5500 for Glide" width="640"></p>

### Experimental: Snow Leopard on an Intel Mac

Built with `PT_XNU_PRIMARY=1`, Ptolemy also starts Mac OS X 10.6 Snow Leopard for Intel, unmodified, on an emulated
Intel Mac: x86 code translated to ARM64, one or two processors, a Radeon X1600 drawn with Metal, USB Ethernet, sound,
the camera, the clipboard, files both ways, live disk images, sleep and restart. It installs from a retail disc image
and has its own machines in the launcher. It is not part of the 1.0 download. What works, what does not and how to
build it: [experimental/intel/README.md](experimental/intel/README.md).

## Download

`Ptolemy-1.0.zip` is on the [Releases](https://github.com/dadanobel/ptolemy/releases) page. You need:

- a Mac with Apple silicon and macOS 15 Sequoia or later;
- an image of your own install disc:
  - Mac OS 9.2.2 (a retail CD or the 2013 Universal edition);
  - Mac OS X 10.2 or 10.3: CD 1, Ptolemy asks for the next ones;
  - Mac OS X 10.4 or 10.5: the DVD.

Unzip Ptolemy and move Ptolemy.app to Applications. Ptolemy is signed ad hoc, not notarized, so macOS refuses it the
first time. Open System Settings → Privacy & Security and click Open Anyway next to the message about Ptolemy, or run:

```sh
xattr -dr com.apple.quarantine /Applications/Ptolemy.app
```

Then choose your disc image in Ptolemy, or drop it onto the window, set the disk size and start. The installer runs
in the window. When it restarts, Ptolemy puts Ptolemy Tools on the new disk and starts the new system from it. To
update Tiger to 10.4.11, drop Apple's Mac OS X 10.4.11 Combo Update (PPC) onto the window.

**An image of your disc.** With the disc in a drive (Apple's USB SuperDrive will do), open Disk Utility and choose
File → New Image → Image from the disc. Save it as "DVD/CD master" without encryption. Ptolemy takes that `.cdr`, as
well as `.dmg`, `.iso` and `.toast` images. If an image is incomplete or holds no Mac OS, Ptolemy says so.

**Full screen.** Use View → Full Screen; Ctrl+Cmd+F leaves it. In full screen the system's own menu bar works at the
top edge; hold Option there for the Mac's menu bar. While a machine runs, Ptolemy's Machine menu shows, pauses,
restarts and shuts it down, inserts disk images and moves files.

## What has been tried

<p align="center"><img src="assets/screenshots/leopard-dual-g4-cinebench.jpg" alt="Cinebench R10 in Leopard on Dual G4" width="640"></p>

On a 13.6-inch MacBook Air with the M4 (10-core CPU and GPU, 24 GB), macOS 27. Numbers are the best runs of the
release they are marked with; everything not listed is untested.

| Software | Result |
|---|---|
| Tiger 10.4, Leopard 10.5 | Install from the DVD; Tiger updates to 10.4.11; Finder and Dock with Quartz Extreme |
| Jaguar 10.2, Panther 10.3 | Install from their CDs; run with Ptolemy Tools |
| Geekbench 2 (1.0, 1024 × 768) | Tiger, one G4: 6638. Leopard, Dual G4: 7481 |
| Xbench 1.3 (1.0, 1024 × 768) | Tiger: CPU 163.9, Floating Point Basic 108.7, AltiVec Basic 1541.3, vecLib FFT 76.0, Quartz 381.3. Leopard, Dual G4: CPU 161.3, Quartz 465.7 |
| Cinebench R10 (beta 6) | Tiger: CPU 3166, OpenGL about 5700. Leopard: CPU 3182, OpenGL 5520; Dual G4: x CPU 5807 (1.82×) |
| Halo (1.0) | Tiger, 1472 × 924, 2× FSAA, drawn at twice the size with MetalFX, a LAN game on Blood Gulch: 55.5 fps |
| Doom 3 1.3.1 (1.0) | `timedemo demo1`, 1024 × 768, Leopard: 73.6 fps |
| Quake 3 Arena 1.32 (beta 6) | Tiger, 1024 × 768, high quality: 455 fps on one G4, 785 on Dual G4 with `r_smp 1` |
| Unreal Tournament 2004 (beta 5) | Leopard, ONS-Torlan, 1024 × 768: 74 fps |
| QuickTime Player | 1080p H.264 at 30 fps, no frames dropped (Ptolemy Video) |
| Photo Booth, Office 2004, SimCity 4, Cro-Mag Rally, Fallout 2 | Run |
| Mac OS 9.2.2 | Installs from the CD; Finder, sound, network, Ptolemy Tools Classic |
| Unreal Tournament (Mac OS 9, 1.0) | DM-Morpheus, 1024 × 768: 59.0 fps with Glide on the Voodoo 5 (one chip), 52.6 fps with RAVE on the Radeon 9000 (32-bit, 8 bots) |
| Unreal, Carmageddon 2, F/A-18 Korea (Mac OS 9) | Glide on the Voodoo 5; Carmageddon 2 also with RAVE on the Radeon 9000 |
| Tomb Raider: The Last Revelation, Terminus, Quake 3 (Mac OS 9) | ATI's OpenGL on the Radeon 9000; Quake 3 also with 3dfx's OpenGL on the Voodoo 5 |
| Apple Hardware Test | Passes processor, floating point, AltiVec, caches and memory |

For scale: reviews of 2002–2003 measured a Radeon 9700 Pro in the fastest Windows PCs of the day at about 240–300 fps
in Quake 3 at 1024 × 768 and maximum quality.

## How it works

Ptolemy is an emulator. Apple silicon cannot run PowerPC code, and every part of the Mac the systems see is modelled
in software. Its speed comes from where that work runs.

| Part | What it is | Where |
|---|---|---|
| **Epicycle** | The processor. It translates PowerPC G3/G4 code to ARM64, a block at a time, and runs it in a Hypervisor.framework vCPU; AltiVec runs on NEON. | `epicycle/` |
| **Optics** | The ATI Radeon 9700 (R300) and Radeon 9000 (R200), down to the registers and the command ring; their 3D becomes Metal shaders. | `src/optics/` |
| **Voodoo 5** | 3dfx's VSA-100 with its command FIFO, 2D engine and triangle setup; triangles are drawn on Metal. | `src/vsa100*.c` |
| **The Macs** | A PowerBook G4 for Mac OS X, a Power Mac G4 for Mac OS 9: UniNorth and AGP, KeyLargo with its interrupt controller and power manager, ATA disk and ATAPI CD/DVD, USB, Ethernet, Screamer sound, NVRAM. | `src/`, `include/` |
| **Firmware** | A fork of [OpenBIOS](https://github.com/openbios/openbios) (Open Firmware). | `firmware/openbios/` |
| **Ptolemy Tools** | Inside Mac OS X 10.2–10.5 and Mac OS 9: display modes, cursor and gamma; the clipboard and files; an orderly restart and shut down; H.264 for QuickTime on the Mac's decoder. They talk to Ptolemy through private calls. | `guest/` |
| **Ptolemy.app** | The launcher: installs systems from your images and keeps your machines and their settings. | `product/` |

<p align="center"><img src="assets/readme/beta6-epicycle.jpg" alt="Epicycle: PowerPC to ARM64, block by block" width="640"></p>

**The processor.** Epicycle compiles PowerPC code to ARM64 directly, without an intermediate representation:
- PowerPC registers stay in ARM64 registers within a block, and blocks are linked by direct branches;
- floating point keeps the PowerPC's rounding and FPSCR rules;
- AltiVec registers live in NEON registers.

The code runs inside a Hypervisor.framework vCPU. The Mac's MMU does the PowerPC's address translation, so a guest
load or store is one ARM64 load or store and a byte swap. An interpreter handles rare instructions and corner cases.

Leopard can run on two G4s. Each runs on its own Mac core, and while both run the PowerPC's barriers become ARM
barriers. See [epicycle/README.md](epicycle/README.md).

<p align="center"><img src="assets/readme/beta6-optics.jpg" alt="Optics: PM4 commands to GPU state to Metal, for the Radeon 9000 and the Radeon 9700" width="640"></p>

**The graphics.** Optics works at the level of the card's registers and command ring, so ATI's own drivers run as on
the real card. That covers Quartz Extreme, OpenGL and RAVE in Mac OS X and Mac OS 9.
- Every draw becomes one Metal draw.
- The card's programs, and the Radeon 9000's fixed-function stages, become Metal shaders, kept for the next start.
- Textures are decoded on the GPU.
- 3D can be drawn at 1.5 or 2 times its size and scaled with MetalFX.
- The Voodoo 5's triangles are drawn by a shader built from the same C as its reference path, so both give the same
  bits.

<p align="center"><img src="assets/readme/beta6-metal.jpg" alt="Metal: the guest's 3D on the Mac's GPU, for the Radeon and the Voodoo 5" width="640"></p>

The engine links Apple's frameworks only: no host OpenGL, no Vulkan layer. See [docs/metal.md](docs/metal.md) and
[docs/graphics.md](docs/graphics.md).

**How it differs from QEMU.** QEMU is a general-purpose emulator; Ptolemy is built around the G4 Macs and one kind of
host:
- QEMU translates through its portable code generator in an ordinary process, with a software TLB for every guest
  memory access.
- QEMU's Mac board has a plain frame buffer: no Quartz Extreme, and OpenGL falls back to software.
- Published Geekbench 2 results for Tiger in [QEMU 7.0 on an M1 Mac mini](https://browser.geekbench.com/geekbench2/2730728)
  and [UTM 3.2.4 on an M1 Pro MacBook Pro](https://browser.geekbench.com/geekbench2/2730718) are 731 and 774.

QEMU, on the other hand, runs on almost any computer and starts many more systems. Every part of Ptolemy's machine is
its own code, written from documentation and from what the systems do. The exceptions are the firmware (OpenBIOS) and
two driver sets the app carries for Mac OS 9: the Voodoo 5's drivers and ROM, which are 3dfx's own from its Macintosh
CD, and ATI's drivers for the Radeon 9000 (Graphics Accelerator 5.6.5, the set an eMac shipped with). See
[THIRD-PARTY.md](THIRD-PARTY.md).

**How it is tested.**
- `sh build.sh --test` checks the translator against its own interpreter, runs bare-metal PowerPC programs for the MMU
  and exceptions, tests every device model and runs the graphics card's threads under ThreadSanitizer.
- FFmpeg's checkasm and x264's and dav1d's AltiVec tests pass bit for bit.
- Antiochus compares 438 OpenGL cases with Apple's software renderer inside Tiger and Leopard.
- Each release is measured against the last one with Geekbench 2 and Xbench.

## Documentation

- [docs/architecture.md](docs/architecture.md): how the pieces fit together
- [docs/systems.md](docs/systems.md): what each system needed from the emulated Mac, and what went wrong on the way
- [docs/graphics.md](docs/graphics.md): what the Radeon and Voodoo 5 models cover and what they do not cover yet
- [docs/metal.md](docs/metal.md): how Ptolemy uses Metal
- [docs/building.md](docs/building.md): building the engine, the ROM, Ptolemy Tools and Ptolemy.app
- [epicycle/README.md](epicycle/README.md): the CPU engine and its tests
- [experimental/intel/README.md](experimental/intel/README.md): the experimental Intel Mac for Snow Leopard
- [THIRD-PARTY.md](THIRD-PARTY.md): the third-party code, and the 3dfx and ATI drivers in the app

## Good to know

- **Mac OS 9 install media.** Use an Apple CD image or the 2013 Universal edition (MacOS9Lives); Chinese and Japanese
  CDs install too. Only one image we tried, an English 9.2.2 Universal edition of 2002 (macos-922-uni.zip), stopped
  in its installer with a read error in five tries of eight; the cause is not found yet.
- **Mac OS 9 disks** are at most 128 GB, the limit of the ATA driver on its CDs. Mac OS X disks go up to 2047 GB.
- **Old installers in Mac OS 9.** Some installers of the 1990s, Zork Nemesis's among them, put their Sound Manager 3.1
  in place of Mac OS 9.2.2's own (3.7.1); newer games then quit with "SoundLib--SoundConverterSetInfo could not be
  found". Copy Mac OS 9.2.2's Sound Manager back into System Folder › Extensions, for instance from the System Folder
  that Classic uses, and restart.
- **Small icons in Mac OS 9.** On the Radeon 9000 a few of them, some in the Apple menu, are drawn on a white box.
- **RAVE on the Radeon 9000 in Mac OS 9.** ATI's RAVE draws no fog.
- **Quake 3 in Mac OS 9** can quit with "an error of type 3" when its video mode changes in the game, with or without
  the Voodoo 5. Quit and restart Quake 3 after changing the mode.
- **Classic** in Tiger needs a Mac OS 9.2.2 System Folder that you bring in a disk image or an archive. Files dropped
  one by one lose their resource forks.
- **Video memory.** Tiger starts with 128 MB (with 256 a fresh Tiger could panic); Leopard with 256.
- **Sleep.** Mac OS X cannot sleep in Ptolemy. In Tiger set Energy Saver to never sleep; in Leopard, Ptolemy Tools
  keep the system awake.
- **Files** dropped onto the window lose their resource forks, type and creator. Insert a disk image to keep them.
- **Mac OS X 10.0 and 10.1** are there so that every PowerPC Mac OS X can start, not for work:
  - they have no Quartz Extreme and no Ptolemy Tools;
  - their drivers know only the Radeon 7500 and the first Radeon;
  - the mouse is captured in the window.
- **Dual G4** is Leopard only: Tiger wakes every processor 100 times a second.
- **Voodoo 5 beside the Radeon.** Icons can move to the Voodoo's second "monitor", where the pointer may misbehave. For
  full stability, use one card or the other.
- **Voodoo 5 SLI and anti-aliasing** run at half the speed of one chip or less: about 14–27 frames a second in Unreal
  Tournament's menu, against 55–60 with one chip. Single Chip Only, which new machines start with, gives full speed:
  on the Mac's GPU one chip is not the limit, so two cannot be faster. 1.1 will work on SLI for the sake of
  anti-aliasing, but do not expect it to overtake one chip.
- **Not available:** a G5 (planned for 1.1), Mac OS 8, CD audio, game controllers, sound input, incoming network
  connections.

## Building

You need the Xcode command line tools and Python 3.

```sh
sh build.sh --test        # the engine (build/ptolemy-engine) and its tests
```

The firmware ROM, Ptolemy Tools and the app have their own steps: see [docs/building.md](docs/building.md).

## Special thanks

- adespoton, startergo, tux-linux
- [OpenBIOS](https://github.com/openbios/openbios), [macos-powerpc](https://github.com/macos-powerpc), Mesa

## Changes since beta 6

- **Your language.** Ptolemy's interface comes in seven languages. Choose one in Ptolemy › Language; by default it
  follows the Mac.
- **CPU Speed.** Each machine's Settings has a slider that slows its processor to a real G3 or G4 clock rate. It also
  has two steps on the way to your Mac's full speed. Useful for games that run too fast.
- **Mac OS 9.**
  - The installer no longer stops at "About 4 minutes" (#36).
  - Chinese and Japanese CDs install.
  - Newer ATI drivers (Graphics Accelerator 5.6.5) go in with the system.
  - 256 colours draw correctly.
  - The pointer moves smoothly.
  - Memory goes up to 1.5 GB, the system's limit.
  - An OS X-like Dock is offered once after the install.
- **Windows.**
  - A window keeps the system's proportions when you resize it (#25).
  - A window and full screen each offer the other's display mode (#17).
  - The Dock shows the machine's name (#46) and its system's emblem (#29).
- **Colour.** With Mac OS X's own display profile the picture is no longer washed out (#19).
- **Network.** It can be off for a machine (#39). The web gateway for old browsers is a machine setting (#27).
- **Disk images.** Ptolemy says why it refuses an image: incomplete, no Mac OS on it, or a Mac OS it does not run.
- **Graphics.**
  - On the Radeon 9000, Quake 3's decals no longer flicker and its HUD is whole.
  - In Unreal Tournament 2004 on Leopard, the weapon and the enemies no longer vanish in some places.
  - On the Voodoo 5, 3dfx MacTools' SLI and 2× and 4× anti-aliasing no longer stop Mac OS 9, and they are drawn on
    the Mac's GPU. Quake 3's decals in 32-bit colour no longer break into pieces.
- **Processor.** Single-precision floating point is faster: Xbench's Floating Point Basic gains 12–14% over beta 6.
  A rare stale branch with two processors is fixed.
- **Mac OS X 10.0 and 10.1.**
  - Cheetah no longer panics after its welcome movie, and the movie plays in its colours.
  - Puma's movie draws.
  - The sound and clocks of both run at the right speed.
- **Reliability.**
  - A machine's disk is flushed when it closes.
  - A machine runs in one engine at a time.
  - Damaged disk images are refused safely, where one could make Ptolemy crash or write outside a partition.
  - Ptolemy Tools 1.0.
- **Machines without a system.** File › New Machine Without a System… makes a machine with a blank disk, for
  experiments with other PowerPC systems. Like a Mac, it starts from its CD or disk, and without a system shows a
  folder with a question mark over Open Firmware's prompt. Unsupported.
- **Drag and drop.** Automatic mouse capture waits until no button is down, so a drawing stroke is not cut (#40). A
  machine's folder is a package in the Finder (#31).

## License

GPL-2.0-or-later; see [LICENSE](LICENSE). Mac OS X, Metal, Halo, Doom 3 and the other names here are trademarks of
their owners. Ptolemy is not affiliated with Apple or with any of them.
