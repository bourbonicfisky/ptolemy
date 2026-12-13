# Ptolemy CPU comparison

## Snow Leopard installer under TCG

December 13, 2026 · Apple silicon Mac Studio · private QEMU 10.0.2 ·
two Core 2 Duo vCPUs · 2 GiB · primary X1600 with Metal · retail 10.6

One read-only boot per configuration. Both reached 48 draws between
106 and 112 seconds after QEMU launch. WindowServer, LCA and fontd
were present. No user input was supplied during the measured interval.

| Configuration | Elapsed interval (s) | QEMU CPU consumed (s) | Average host CPU |
|---|---:|---:|---:|
| Default idlehalt=0 | 116.76–177.15 | 120.62 | 199.7% |
| PT_SNOW_IDLE=1 | 116.59–177.10 | 19.58 | 32.4% |

[Sampled CPU times](SNOW-IDLE-SAMPLES.csv) show an 84% reduction in
average CPU over this minute, with 100% representing one
logical host core. The optimized run averaged 19.4% through second 167,
then rose to about one core for the remaining ten seconds. The cause of
the increase is unknown. This measures host CPU use while waiting for
input. Application throughput and sustained idle behavior remain untested.
See the [installer instructions](optics/README.md#read-only-retail-installer)
for sampling and wakeup limitations.

A separate optimized boot accepted keyboard and tablet input after
idling at the language chooser. In Terminal, two runs of `guest-gpu` reported Quartz
Extreme enabled and the ATI Radeon X1600 OpenGL 2.0 renderer. Both the
OpenGL rectangle and Core Image CIColorInvert pixel checks passed.

## Standalone JIT microbenchmarks

December 12, 2026 · Apple silicon Mac Studio · Apple M4 compiler target · UTM QEMU 10.0.2 · one Core 2 Duo TCG vCPU

Each time is the median of 50 warm samples in milliseconds. The ratio is QEMU time divided by JIT time. Above 1× favors the JIT. A round win means the median of five samples was lower for the JIT.

### Direct calls

| Kernel | JIT ms | QEMU ms | Ratio | JIT rounds won |
|---|---:|---:|---:|---:|
| Xorshift64 | 30.916 | 33.840 | 1.09× | 7/10 |
| ChaCha quarter-round | 23.107 | 42.305 | 1.83× | 10/10 |
| CRC-32 | 15.916 | 18.495 | 1.16× | 10/10 |
| 64-bit dot product | 16.004 | 40.895 | 2.56× | 10/10 |
| SSE2 running checksum | 12.220 | 30.415 | 2.49× | 10/10 |

### Shared x86 repetition loop

| Kernel | JIT ms | QEMU ms | Ratio | JIT rounds won |
|---|---:|---:|---:|---:|
| Xorshift64 | 29.715 | 35.372 | 1.19× | 10/10 |
| ChaCha quarter-round | 22.620 | 42.911 | 1.90× | 10/10 |
| CRC-32 | 16.043 | 18.336 | 1.14× | 10/10 |
| 64-bit dot product | 12.838 | 39.427 | 3.07× | 10/10 |
| SSE2 running checksum | 8.282 | 29.348 | 3.54× | 10/10 |

### What was measured

The same x86-64 kernels ran under the ARM64 JIT and a bare-metal QEMU guest. Both engines warmed up before timing. Each round used new processes, rotated workload order and alternated which engine ran first. The direct layout uses separate outer harnesses. The grouped layout executes an identical loop with 32 guest calls per group, or two for CRC-32. Repeating inside the guest changes the cost of dispatch and calls.

Each sample computes 16,384,000 Xorshift64 values, 8,192,000 ChaCha quarter-rounds, 1,600,000 bytes of bitwise CRC-32, 8,000,000 integer products, or 128,000,000 bytes of four-lane running sums and sums of sums. Data kernels revisit the same 128-byte block. These are hot-cache arithmetic tests. The ChaCha kernel exercises a single round primitive.

The harness checks all 400 exposed state bytes and verifies the arithmetic separately. Timing excludes VM boot, compilation, and final output. QEMU timing includes debug-port markers and guest state reset. The JIT uses an in-process host clock. The test does not exercise macOS, system calls, general guest memory, multiple cores, or application compatibility. No Geekbench score or overall VM speedup can be inferred.

Run `PT_CPU_ROUNDS=10 sh test-jit.sh --cpu` in `experimental/intel`. [Raw samples in nanoseconds](CPU-SAMPLES.csv) · [x86 routines](jit/cpu.asm) · [Harness](jit/cpu.py)
