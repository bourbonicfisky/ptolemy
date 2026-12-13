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
long mode. The Snow Leopard target excludes SSE4.1, SSE4.2 and AVX.
The probe rejects a CPU that advertises any of those three features.
The same boot sector must reject a single-core configuration.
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
QEMU is a separate reference process. The Snow Leopard launcher still
uses QEMU for all guest execution.

The input is at most 128 bytes and ends with one counted loop. Optional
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
and SUB at 8, 16, 32 and 64 bits per lane, PXOR, PAND and POR. SSSE3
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
tests. Each invocation also compares 132 cooperative continuations against
QEMU-only controls. These use the same physical Mac for both build targets.

### How to read the measurements

NASM assembles each loop once. The runner translates the resulting bytes
and a bare-metal guest includes the same bytes verbatim in long mode.
The harness compares all six final registers against a Python reference
for 64 reproducible programs, including eight also run in QEMU. It checks
22 invalid inputs and 49 out-of-window accesses. QEMU comparisons cover
92 flag and branch cases, 31 vector cases, 35 memory cases, 15 linked cases and each of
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

`test-jit.sh` also boots a separate two-sector test guest. The guest
sends its own code and a 376-byte frame over COM1. The frame contains
RFLAGS, eight GPRs, three XMM registers and the 256-byte memory window.
A persistent JIT worker runs a private copy. On success the guest restores
the returned state, skips the original routine and executes a continuation
in QEMU. On rejection or a bounds fault the guest executes the original
routine with its untouched input. The harness compares all four entry
and continuation frames with a second boot running entirely under QEMU.

The four letters in each result identify the route per invocation.
C means translation, H means cached execution, Q forces a QEMU control,
U indicates unsupported code and F indicates a bounds fault. The guest
resets the loop counter for each call and carries the other results forward. The worker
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
max, and multiplication. Each traverses 32 unsigned 64-bit values in
reverse. Python independently computes the rotated return value and
arithmetic flags. The suite checks the returned registers, XMM state,
RFLAGS and memory against QEMU. A separate native test checks 49 signed
products against 128-bit arithmetic and changes counters under cache reuse.

Each variant runs at `-Oz` and scalar `-O2` with loop unrolling and both
vectorizers disabled. The fixture checks Clang's output before executing
the original bytes, including alignment padding. These are controlled
compiler tests. General optimized code may exceed 128 bytes or use
unsupported instructions and control flow.

This requires explicit cooperation from the test guest. The COM1 round
trip is for checking correctness. It does not intercept Snow Leopard,
replace TCG inside UTM or measure an integrated engine's speed.
