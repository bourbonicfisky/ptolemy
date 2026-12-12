# Intel Mac experiment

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
long mode. The same boot sector must reject a single-core configuration.
This checks advertised capabilities only. It does not start the second
processor or enter long mode. No existing VM disks or networking are used.

## EFI and Snow Leopard diagnostics

See [EFI-TEST.md](EFI-TEST.md) for the graphics and HFS+ probe and the
read-only installer test. Both 10.6 Server and retail reach 64-bit Darwin
under TCG. The probe checks scheduler progress, root filesystem mount
and launchd startup, plus the framebuffer passed to Darwin. With a compatible
SMC configuration, both editions reached their graphical installer windows.
Retail also reached Setup Assistant from its installed virtual disk.
Set PT_WINDOW=1 for a local preview with basic input. Installation targets are
opt-in through PT_NEW_DISK_GIB or PT_TARGET. Boot a previously installed
PT_TARGET with `sh boot-snow.sh --installed` after the installer exits.

The Intel experiment runs separately from the PowerPC launcher. No Apple
installer files or firmware binaries are included.
