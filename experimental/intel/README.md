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

## x86-64 to ARM64 translator experiment

Run `sh test-jit.sh` on Apple silicon with native Python 3, NASM, Clang
and UTM installed. If both Homebrew architectures are installed, put
`/opt/homebrew/bin` ahead of `/usr/local/bin` on PATH. The harness uses
the same non-boot workspace check as the installer tests. It creates its
own disposable boot sector and never opens an existing VM disk.

`jit/translate.c` decodes actual x86 machine code and emits AArch64
instructions. `jit/run.c` executes the resulting function via MAP_JIT.
QEMU is a separate reference process. The Snow Leopard launcher still
uses QEMU for all guest execution.

The input is a single loop of at most 128 bytes. The body accepts
register forms of ADD, SUB, XOR, AND, OR and MOV (r/m destination)
on RAX, RCX, RDX, RBX, R8 and R9 and their low 32-bit counterparts.
RCX is read-only except for the required final SUB RCX,1 followed by
a short JNZ to the beginning. The runner bounds RCX to 1–100,000,000.
Only the six registers are live at exit. The final SUB overwrites all
arithmetic flags and only ZF is consumed by the branch. There is no
general RFLAGS state, guest memory, exception handling or OS support.

### How to read the measurements

NASM assembles each loop once. The runner translates the resulting bytes
and a bare-metal guest includes the same bytes verbatim in long mode.
The harness compares all six final registers against a Python reference
for 64 reproducible programs, including eight also run in QEMU. It checks
seven invalid inputs and compares each benchmark with QEMU at 1, 31
and 20 million iterations.

Only the long runs are timed. Each process warms up once and reports
five samples. Translation, VM startup and final result transfer are
excluded. The native runner times a function call. QEMU time is measured
on the host between debug port markers, including register reloads,
port I/O and host scheduling noise. The specialized translator can keep
all state in registers and skip unused flags. TCG also handles full
system execution. These ratios apply only to these loops.

Three runs on an Apple silicon Mac Studio with UTM QEMU 10.0.2 gave
the following medians of the three per-run medians, in milliseconds.

| Loop | ARM64 JIT | QEMU TCG |
| --- | ---: | ---: |
| Dependent arithmetic | 53.44 | 53.80 |
| Independent arithmetic chains | 19.10 | 33.00 |
| Mixed 32/64-bit operations | 45.83 | 66.05 |
