# Intel EFI smoke test

Run from experimental/intel on Apple silicon with UTM 10.0.2 QEMU frameworks,
Clang, lld-link and Python 3. UTM_APP can override /Applications/UTM.app.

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

## Booting Apple's loader from HFS+

```sh
sh boot-snow.sh "/path/to/OSX Server 10.6.dmg"
```

Use trusted media only. This diagnostic runs code from the disc in a
networkless guest without a writable target disk. It prints the EFI memory
map, file-open trace and kernel serial log. The default is 4096 MiB, two emulated Core 2 Duo CPUs
and a 90-second deadline to reach RTCLOCK. The probe then samples CPU 0's
kernel address space over a local QMP pipe for 12 seconds. Change the interval
with PT_OBSERVE_SECONDS (3 through 600). PT_RAM_MB overrides guest RAM.

A pass requires a matching kernel banner, a nonzero context switch time,
an advancing scheduler tick and an allocated IOCatalogue. The root vnode
is reported separately. Kernel symbol addresses apply only to the supplied
64-bit XNU 1456.1.25 release. Resolve symbols again before trying another build.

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
  After map -r, FS0 is the virtual SATA DVD. The driver provides console
  mode tracking and exposes the x64 PE slice of boot.efi on read.
- The HFS+ adapter supports ASCII paths and data fork overflow extents.
  It limits the catalog to 64 MiB and the overflow tree to 32 MiB. The
  overflow tree itself must fit in its inline extents. There is no directory
  enumeration or symlink resolution. The DVD has no separate partition
  handle and the loader reports no root UUID.
- The Data Hub advertises a 250,001,000 Hz FSB for the four-times
  multiplier. This 4 ppm offset keeps the time conversion in range. At
  exactly 1 GHz the conversion factor is 0x100000000 and XNU uses only
  its low 32 bits. Its context switch calibration then returns zero.

## Observed results

Both Server 10A433 and retail 10.6 reached the scheduler and allocated
the I/O Kit catalogue. The root vnode remained null. A 2 GiB run panicked
during driver archive parsing. The 4 GiB runs had advancing scheduler ticks
but did not reach the installer. The kernel reported no video and used
serial output.
