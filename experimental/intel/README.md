# Intel Mac experiment

The first milestone is a repeatable x86 guest boot test on Apple silicon.
Run from this directory with Python 3 and NASM installed.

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

## Next milestones

1. Boot an x86 EFI test application and verify graphics output and disk access.
2. Compare the platform and firmware requirements for Snow Leopard with
   [Virtual Intel Mac](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon).
   Establish a TCG baseline before evaluating Hybrid Hypervisor.
3. Test a user-supplied Snow Leopard installer with a basic framebuffer.
4. Investigate reusing Optics for the Radeon X1600 and Apple's ATI driver.

The experiment runs separately from the PowerPC launcher. It does not yet
boot macOS, emulate an X1600 or use Hybrid Hypervisor.
