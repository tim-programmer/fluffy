# Fluffy performance

## Idle-host release verification

The comparison below was repeated on 2026-12-20 after the other local
test jobs finished. These are medians over three runs, pinned to logical CPU 3 of
the Ryzen 5 5600X. All builds used the same guest images. The package
column uses the release preset. The others use the GCC preset.

| Workload | M11 e9d496a | M13 code 249ea48 | 1.0 964b823 | 1.0 package |
|---|---:|---:|---:|---:|
| M0+ MIPS | 139.4 | 131.5 | 143.5 | 143.4 |
| M4 MIPS | 78.9 | 76.2 | 82.1 | 80.2 |
| M33 MIPS | 64.4 | 65.0 | 67.2 | 67.9 |
| Two M0+, cycle by cycle, MIPS | 21.9 | 21.4 | 22.9 | 22.8 |
| Two M0+, 1,000-cycle slices, MIPS | 135.2 | 127.5 | 139.0 | 136.2 |
| FreeRTOS trace, seconds | 1.825 | 0.973 | 0.967 | 1.006 |

The M33 slowdown seen on the original M12 candidate did not recur.
All five CPU workloads exceeded M11 throughput and the trace took 47%
less time with the GCC preset. Instruction counts, cycle counts and output
agreed across all four builds.

## Release comparison under load

Measured on 2026-12-20 using the host and toolchains below. The comparison
uses the GCC preset for all three builds. The middle column is the M13
implementation before the release optimisations. All programs ran the same
guest images. Medians use three runs with program order reversed on the
second run. Rates come from `--stats`. Times include process startup.

| Workload | M11 e9d496a | Before 249ea48 | 1.0 | 1.0 wall seconds |
|---|---:|---:|---:|---:|
| M0+ MIPS | 129.2 | 123.3 | 131.1 | 1.514 |
| M4 MIPS | 71.8 | 68.5 | 71.7 | 1.844 |
| M33 MIPS | 52.8 | 57.1 | 58.8 | 2.263 |
| Two M0+, cycle by cycle, MIPS | 19.6 | 17.9 | 19.0 | 1.062 |
| Two M0+, 1,000-cycle slices, MIPS | 97.9 | 95.0 | 105.2 | 0.196 |
| FreeRTOS trace, seconds | 1.950 | 1.042 | 1.052 | 1.052 |

These are **loaded-host measurements**. The sanitizer suite ran on other
cores with CPU 3 and its sibling excluded. The cores still shared a power
budget and caches. Compare builds within a row. The earlier idle-host
figures below are a separate experiment. The three single-core rates
improved by 6.3%, 4.7% and 3.0% against 249ea48. The idle-host check above resolves the small M4 and dual-core differences.

Profiling the M33 workload with `perf record -e cycles:u` attributed 55%
of the samples to `Cpu::advance`, including inlined execution loops. Keeping
the specialised loops separate, moving decode misses out of line, using
fixed-size direct memory copies and avoiding repeated branch condition
evaluation reduced the time for this workload. These changes were measured
together. The measurements do not isolate each individual effect.

All instruction and cycle totals and guest output matched. The seven-case
example also produced byte-identical trace, coverage and profile files
before and after the changes. The trace contained 55,807 instructions.

## Original M12 comparison before M7

Measured on 2026-12-19 on a Ryzen 5 5600X under Linux, pinned to logical
CPU 3. GCC 16.2.1 compiled the host with link-time optimization. The Arm
GNU toolchain 15.3.1 built a single set of guest images at -O2. The comparison
uses the gcc preset (-O2 with debug information) for both revisions. The
separate package column uses the release preset (-O3).

| Workload | M11 e9d496a | M12 gcc | M12 package | Guest cycles |
|---|---:|---:|---:|---:|
| Cortex-M0+ | 139.0 | 137.3 | 124.2 | 253,437,245 |
| Cortex-M4 | 78.2 | 77.3 | 75.4 | 169,717,053 |
| Cortex-M33 | 64.9 | 60.8 | 64.2 | 167,896,086 |
| Two M0+, cycle by cycle | 21.9 | 21.9 | 22.7 | 14,263,991 |
| Two M0+, 1,000-cycle slices | 133.2 | 135.7 | 126.1 | 12,868,236 |
| FreeRTOS trace, seconds | 1.815 | 1.022 | 1.006 | 14,749,469 |

The first five rows give median million guest instructions per second
from three successful runs of `fluffy run --stats`. Dual rates count both
cores together. The last row gives median wall time for the two FreeRTOS
demos in one process, including startup and CSV formatting, with output
sent to /dev/null. Real filesystems add storage costs. Test order alternates
between builds. The runner checks matching cycle and instruction totals
for each workload and matching suite results.

Trace formatting uses integer conversion into a stack buffer. It cut trace
time by 44% on the same build preset. The seven-case example produced
byte-identical trace, coverage and profile CSV files (55,807 trace rows).
Using the other master's deadline directly for a pair restored exact
dual-core throughput from 20.2 to 21.9 without changing cycle totals.

Host compiler choices matter. The M33 gcc result is 6.3% below M11.
The M33 hot loop moved in the linked executable and the compiler changed
inlining in Cpu::advance. Changing to -O3 recovers most of the difference
on M33 but reduces M0+ throughput. These measurements do not isolate the
cause of each change. Use the gcc preset when M0+ performance matters.
Neither guest timing nor guest instruction counts changed between versions.

## Reproduce

Build the gcc preset at e9d496a and 249ea48 and save the CLIs outside the
build tree as `/tmp/fluffy-m11` and `/tmp/fluffy-m13` respectively.
Then run these commands on the candidate checkout using the same machine.
Pick an available logical CPU and keep other workloads off it.

```sh
cmake --preset gcc
cmake --build --preset gcc --parallel 4
cmake --preset release
cmake --build --preset release --parallel 4
taskset -c 3 python3 bench/measure.py /tmp/fluffy-m11 /tmp/fluffy-m13 build/gcc/fluffy build/release/fluffy
taskset -c 3 python3 bench/measure.py --m7 /tmp/fluffy-m13 build/gcc/fluffy build/release/fluffy
```

The default test build needs the Arm compiler, newlib, GoogleTest and the
pinned FreeRTOS sources. Run from the repository root. The single-core
images use bench/firmware/mixed.c. The dual image runs 50 rounds of
bench/firmware/dual.c. Slicing changes when the two cores can observe
each other. Compare cycles only within the same scheduling mode.


The runner also reports wall-clock MIPS and millions of guest cycles per
second, calculated from the guest counts and median process wall time.
The optional `--m7` case uses generic RAM. It does not reproduce the
STM32H723 ITCM and DTCM layout. M11 predates M7 support.

## M14 Cortex-M7 throughput

Measured on 2026-12-20, using the Ryzen 5 5600X, Linux, GCC 16.2.1
with `-O2 -g -flto=auto`, and Arm GNU 15.3.1. The guest is the single
RAM image built by `hw/stm32h723/build-mixed.sh`, described in the
[H723 probe guide](../hw/stm32h723/README.md#pipeline-and-mixed-benchmark-m14).
The SHA-256 of its binary is
`8effe5b6903e4db7d3a5572dcdd7452f363e3caa52927a7ae3f98a8138fe0812`.
All three host runners use the identical ELF, board specification and
stop address. They verify the exit code and checksum. The timed host
interval starts after loading the image and ends at `batch_done`. It
includes guest startup and the result publication. The DWT interval
measures the benchmark body.

Five runs per version, alternating the order on the same logical CPU 3,
gave the following medians. No other local test or build jobs ran during
this comparison.

| Build | Wall seconds | Guest MIPS | Guest Mcycles/s | Benchmark DWT cycles |
|---|---:|---:|---:|---:|
| M13 (20e5ee1) | 3.346760 | 39.11 | 50.24 | 168,123,163 |
| M14 revised timing, before fetch optimization | 2.909580 | 44.98 | 40.30 | 117,225,193 |
| M14 revised timing, optimized | 2.679360 | 48.85 | 43.76 | 117,225,193 |
| STM32H723 hardware | | | | 114,446,418 |

Each host run executed 130,876,352 instructions and produced checksum
0x75076540. System time was 168,142,587 cycles for M13 and 117,244,617
for both M14 versions. With the revised timing model, the fetch metadata
optimization cut median wall time by 7.9% while preserving the guest
instruction count, DWT count and system cycle count. The optimized build
also took 19.9% less host time than M13. The guest cycle rate differs
between M13 and M14 because the timing model changed.

The board ran five independent DFU captures, all with the same DWT count
and checksum. Its clock register state was consistent with 64 MHz HSI.
At 500 MHz the captured benchmark count would imply 0.228893 seconds.
This is an extrapolation assuming the same memory and pipeline cycle
behaviour. The optimized emulator's whole-run median is approximately
11.7 times that duration. Its benchmark-body cycle prediction is still
2.43% high. See the [remaining timing differences](AS-BUILT.md#cortex-m7-pipeline-work).

After the MPU changes described below, the five-run comparison was
repeated on the same host. In this run M13 took 2.973410 seconds, the
revised timing reference took 2.564070 seconds and the final optimized
build took 2.383420 seconds (54.91 MIPS, 49.19 million guest cycles/s).
The final build reduced wall time by 19.8% against M13 and 7.0% against
the revised timing reference. Counts and checksum were unchanged from
the first comparison. Compared with the extrapolated 500 MHz time, the
final host run is about 10.4 times longer.

On 2026-12-23 the measured [pipeline model](AS-BUILT.md#cortex-m7-pipeline-work)
replaced that timing. The benchmark now takes 114,447,391 cycles, 0.00085%
more than the board's, and as many under GDB as in the benchmark driver.
Working all of it out for each instruction made the emulator slower than
M13, so it now remembers the steps that the pipeline makes from one state
to the next. The benchmark needs only a few thousand different ones. Five
alternating runs of each build on CPU 3 gave these medians:

| Build | Wall seconds | Guest MIPS | Benchmark DWT cycles |
|---|---:|---:|---:|
| M13 (20e5ee1) | 2.934 | 44.6 | 168,123,163 |
| Pipeline model (2e18afa) | 4.850 | 27.0 | 114,447,391 |
| Pipeline model, remembering its steps | 2.694 | 48.6 | 114,447,391 |

This takes 8.2% less time than M13, which meets M14's criterion. Code that
hardly repeats gains nothing: the random programs of `compare_m7_*` take
about 5% longer than with 2e18afa.

On 2026-12-24 the model got rules for when stores reach AXI SRAM, which the
mixed benchmark does not use. It runs 0.1% more host instructions, but the
default GCC build took 5.1% and 7.6% more time in two comparisons. That is where
the code ends up: with `-falign-functions=64` the new version takes 2.6% less
time than the old one, and with `-falign-loops=32` as well 2.0% less. Medians of
three alternating runs, five for the 7.6%.

On 2026-12-25, with the last of M14's rules in (cb191ec), seven alternating runs on CPU 3 gave
medians of 2.690 seconds, and 2.983 for M13. That is 9.8% less host time for the
same work, which the model now takes to be 114,447,391 cycles.

The separately instrumented mixed image reports the following accumulated
phase timings. The board column is the median of five captures. The
instrumentation alters both code layout and instruction count, so this
comparison uses a separate image throughout.

| Phase | Board cycles | Fluffy cycles | Error |
|---|---:|---:|---:|
| Generate values | 1,038,014 | 1,550,004 | +49.3% |
| Quicksort and verification | 49,680,864 | 55,297,637 | +11.3% |
| Matrix preparation and multiplication | 19,885,036 | 17,835,022 | -10.3% |
| CRC and string processing | 42,348,061 | 42,532,011 | +0.4% |

The remaining difference includes the DWT reads, accumulation stores and
loop overhead outside the timed phases. These results locate substantial
opposing errors in the model, with sorting and matrix multiplication the
largest absolute differences.

A `perf record -e cycles:u` profile of the revised model attributed 72.5%
of samples to the M7 interpreter loop, including its inlined timing and
decode cache operations. Timing metadata is now returned with a cached
instruction in the hot fetch path, avoiding a second page and slot lookup.
The earlier changes cache operand dependencies at decode and avoid the
debug stepping loop for ordinary breakpoint stops. Trials that moved the
branch refill adjustment, packed the front-end flags or skipped register
readiness checks using the pipeline drain cycle did not improve median
wall time consistently, so those changes were discarded.

### Reproduce the H723 measurement

From the repository root, build the current test preset. Build M13's
host libraries in a separate checkout at 20e5ee1 with the same preset,
using `-DFLUFFY_BUILD_TESTS=OFF`. Link the current benchmark driver
against those libraries. The example assumes that checkout is in
`/tmp/fluffy-m13`.

```sh
cmake --preset gcc
cmake --build --preset gcc --parallel 4
m13=/tmp/fluffy-m13
g++ -O2 -g -std=c++20 -flto=auto -Wall -Wextra -Werror \
  -I"$m13/src" -I"$m13/include" bench/h723.cpp -L"$m13/build/gcc" \
  -lfluffy_host -lfluffy_board -lfluffy_system -lfluffy_core -ldl \
  -o /tmp/fluffy-m13-h723
taskset -c 3 python3 bench/measure-h723.py \
  /tmp/fluffy-m13-h723 build/gcc/tests/fluffy_h723
```

Use `--same-cycles` when comparing builds of the same timing model. The
runner compares instruction count and checksum across builds, and requires
cycle counts to be stable across repeated runs of each build. It prints
each measurement followed by median wall time and guest rates.

## Cortex-M0+ and Cortex-M4 MPU profiling

The optional `MIXED_MPU` firmware variant uses two MPU regions on the
generic board: executable read-only flash and non-executable read/write
RAM. Protection is enabled before the mixed workload begins. This
exercises both instruction and data permissions and leaves their guest
timing visible in the ordinary CLI statistics.

On the same Ryzen 5 5600X and GCC preset, a profile of the original MPU
implementation showed the following proportions of host cycles.

| Function | M0+ | M4 |
|---|---:|---:|
| Instruction fetch permission check | 24.8% | 20.8% |
| MPU region lookup | 8.4% | 6.9% |
| Execution priority calculation | 7.0% | 5.4% |

For cores without the Security extension, the MPU fault-handler exemption
now checks the active NMI and HardFault bits and FAULTMASK directly.
Instruction permission checks need only inspect a wide instruction's
second half when it can cross a permission granule or the first half was
prefetched before a privilege change. The MPU retains 64 recent allowed
32-byte granules for each access kind and privilege, with all permissions
invalidated by MPU register writes. This adds 1,512 bytes to each MPU
instance. The full Security extension priority calculation continues to
apply.

The following are medians of three alternating runs with CPU 3 pinned,
using the same images for every version. The baseline incorporates the
earlier M14 fetch metadata optimization. Rates are guest instructions per
wall-clock second.

| Workload | Before, MIPS | Optimized, MIPS | Change |
|---|---:|---:|---:|
| M0+, MPU disabled | 133.90 | 130.66 | -2.4% |
| M4, MPU disabled | 77.30 | 77.61 | +0.4% |
| M33, MPU disabled | 65.50 | 66.70 | +1.8% |
| M0+, MPU enabled | 51.05 | 74.32 | +45.6% |
| M4, MPU enabled | 41.00 | 52.97 | +29.2% |
| Two M0+, cycle by cycle | 19.57 | 20.70 | +5.8% |
| Two M0+, 1,000-cycle slices | 125.88 | 123.47 | -1.9% |

The MPU-enabled M0+ run executes 198,168,904 instructions and takes
254,075,281 guest cycles. The MPU-enabled M4 run executes 131,882,676
instructions and takes 169,717,071 guest cycles. All totals, all other
workload outputs and both FreeRTOS demo cycle totals matched before and
after. The measured improvement is concentrated in MPU-enabled firmware.

An additional code-page bounds-check optimization and a separate
instruction-only permission cache were tested and discarded because
their results offered no consistent improvement across the workloads.

Build the GCC test preset and use the existing comparison script with
`--mpu` to reproduce these workloads with two or more saved CLIs.

```sh
taskset -c 3 python3 bench/measure.py --mpu /tmp/fluffy-before build/gcc/fluffy
```

## Cortex-M4 comparison with Unicorn

The comparison runs the same Armv7E-M ELF function in Fluffy's C API and
Unicorn 2.1.4, with the Cortex-M4 CPU model. Both engines start with the
same initialized data, zero-filled BSS, memory map, stack pointer and
return address. Both stop on return from the function. Memory loading,
engine creation and result verification are outside the timed interval.
The Unicorn runs include translation of the initially cold instruction
blocks. No per-instruction callbacks run in either timed interval.

The return register and SHA-256 of all ELF loadable RAM segments must
match across engines. Fluffy's guest cycle and instruction totals must
also match across its builds. We estimate Unicorn MIPS by dividing the
Fluffy instruction count in millions by Unicorn's elapsed seconds. This
avoids an instruction tracing callback that would change its throughput.
Unicorn uses QEMU's
translation-block mechanism, described in its
[FAQ](https://github.com/unicorn-engine/unicorn/blob/master/docs/FAQ.md).
The comparison measures architectural execution throughput. Fluffy also
accounts for guest pipeline and bus cycles, which the Unicorn benchmark
does not measure.

The initial workload calls `main` from `mixed_m4.elf` directly, without
the C runtime startup or semihosting. The additional `m4_kernels.elf`
image has separate entry points for ALU and branch operations, scattered
RAM loads and stores, dual multiply-accumulate DSP operations, and
single-precision floating-point arithmetic. The floating-point kernel
enables CPACR in Fluffy. For Unicorn, the host maps the CPACR page as
ordinary writable memory because the benchmark exercises its CPU engine
without a system-device model.

### Results

Measured on 2026-12-20 on the Ryzen 5 5600X, pinned to logical CPU 3.
Fluffy uses GCC 16.2.1, `-O2` and LTO. The optional PGO build uses the
same settings with GCC profile-use data. Unicorn is the 2.1.4 Linux
x86-64 Python wheel, with the reported times measured inside its native
emulation call. Each column is the median of five alternating runs.
Return values, RAM digests and Fluffy cycle totals matched. Both GCC
and Clang passed the full 287-test suite. The focused sanitizer run
passed 42 tests, and the PGO CLI and shared library passed 123 tests.

| Workload | Before MIPS | Optimized MIPS | Optimized PGO MIPS | Unicorn MIPS |
|---|---:|---:|---:|---:|
| Mixed integer | 81.08 | 95.84 | 109.56 | 357.35 |
| ALU and branches | 90.50 | 103.43 | 123.48 | 1,376.82 |
| Scattered memory | 86.99 | 110.41 | 119.62 | 246.15 |
| DSP multiply-accumulate | 95.86 | 114.60 | 136.64 | 510.78 |
| Floating point | 30.51 | 32.23 | 38.51 | 249.93 |

The mixed workload executed 131,877,722 instructions and 169,707,716
guest cycles in each Fluffy build. Its median wall time was 1.626589
seconds before optimization, 1.376016 seconds afterwards, 1.203660
seconds with PGO and 0.369048 seconds with Unicorn. The interpreter
changes improved throughput by 18.2%, and PGO increased the total gain
to 35.1%. Unicorn remained about 3.3 times faster than the PGO build
on this workload. Its largest advantage was on the tight ALU loop,
with a smaller factor on scattered memory accesses.

| Workload | Fluffy instructions | Fluffy cycles |
|---|---:|---:|
| Mixed integer | 131,877,722 | 169,707,716 |
| ALU and branches | 36,000,006 | 44,000,008 |
| Scattered memory | 40,008,203 | 48,012,304 |
| DSP multiply-accumulate | 28,000,009 | 36,000,014 |
| Floating point | 4,000,016 | 5,000,021 |

### Interpreter changes

The Cortex-M4 timing loop defers the eligibility check for folding an IT
instruction until an IT instruction is executed. It retains the previous
instruction kind, elapsed cycles and end cycle. The interpreter's main
dispatch now executes common Thumb-2 operations directly, including
bitfield extraction, multiply and accumulate, immediate comparisons,
shifted XOR and wide single-word memory operations. The other extended
instructions use the existing Armv7-M execution path. An M4-specific
load/store instantiation allows the compiler to remove checks that apply
only to Armv8-M security, stack limits and M7 DTCM banks. MPU, bit-band,
fault, watchpoint, device and bus timing handling remains in this path.

A compile-time lookup table for the M4 timing classification was also
tested. Its effect was within measurement variation, so the original
classification remains.

### Shared interpreter regression measurements

The ordinary CLI workloads were repeated three times per build on the
same host, alternating the order. These comparisons include runtime
startup and use the CLI's link layout. They therefore have slightly
different throughput from the direct shared-library measurements.

| Workload | Before | Optimized | Optimized PGO |
|---|---:|---:|---:|
| M0+ MIPS | 141.36 | 144.52 | 157.87 |
| M4 MIPS | 79.26 | 85.34 | 108.06 |
| M33 MIPS | 68.34 | 75.13 | 87.62 |
| M7 MIPS | 50.43 | 56.10 | 67.28 |
| M0+ MPU MIPS | 81.20 | 80.56 | 105.58 |
| M4 MPU MIPS | 56.46 | 58.59 | 79.92 |
| Dual M0+, exact scheduling, MIPS | 20.53 | 20.59 | 17.90 |
| Dual M0+, sliced, MIPS | 134.49 | 137.79 | 135.72 |
| FreeRTOS trace, seconds | 0.968705 | 1.065535 | 1.227808 |

Guest instruction and cycle counts and normal output matched across
the builds. The ordinary compiler settings increased throughput across
all four single-core images without the MPU. The PGO training focused on
single-core execution, and its exact dual-core scheduling and trace
throughput regressed. Both builds took longer for the trace workload
than the baseline. The PGO build is therefore an optional performance
configuration, with workload-dependent results.

### Reproduce

Build the GCC test preset, then install the optional Python dependencies
`unicorn==2.1.4` and `pyelftools` in an isolated Python environment. From
the repository root, run the following commands with the CPU number
adjusted for the host. The extra library paths are optional and can
refer to saved builds for comparison.

```sh
taskset -c 3 python3 bench/compare-unicorn.py build/gcc/libfluffy.so
for entry in m4_alu m4_memory m4_dsp; do
  taskset -c 3 python3 bench/compare-unicorn.py \
    --elf build/gcc/tests/m4_kernels.elf --entry "$entry" build/gcc/libfluffy.so
done
taskset -c 3 python3 bench/compare-unicorn.py \
  --elf build/gcc/tests/m4_kernels.elf --entry m4_fp --fpu build/gcc/libfluffy.so
```

The optional GCC profile-guided build trains the shared library and CLI
on mixed workloads for all four supported architectures, the two MPU
workloads, and the M4 kernels. It uses a new profile directory for each
build and keeps the standard build untouched. The training driver needs
the existing firmware images and `pyelftools`. Unicorn is only needed
for the comparison.

```sh
python3 bench/build-pgo.py build/pgo --jobs 4
taskset -c 3 python3 bench/compare-unicorn.py \
  build/gcc/libfluffy.so build/pgo/build/libfluffy.so
```

## Cortex-M4 cached block experiment

The baseline at `4391928` already caches decoded instructions by halfword
in 1 KiB code pages. Two experimental builds explored the cost of returning
to the top of `Cpu::run` after each instruction. Neither generated native
code. Both used the ordinary M4 interpreter when the MPU was enabled,
inside IT blocks, during tracing or stepping, and near scheduler or
interrupt deadlines.

* **Cached blocks** stored a length byte per halfword in each code page
  (512 extra bytes per populated page). On a warm entry, the interpreter
  grouped up to 16 already decoded operations within the page. Only
  selected register operations could precede the final instruction.
  A memory access, branch or IT instruction could end the group. The
  inner loop reused the existing execution and timing functions.
* **Compare and branch** looked ahead after a narrow register CMP for
  a decoded conditional branch on the same page. It handled that pair
  in one pass through the outer loop, without extra page storage.

A separate instrumented run counted 51,994,304 groups including single
instructions for the 131,877,722-instruction mixed workload. The mean
was 2.54 instructions. Of all groups, 60.6% contained one or two
instructions and none exceeded eight. The cache avoided 60.6% of outer
loop iterations, but each instruction still needed dispatch and timing.

The table uses five alternating runs of the direct ELF benchmarks on
the same host and CPU with GCC, LTO and no PGO. All rates are MIPS.

| Workload | Baseline | Cached blocks | Compare and branch | Unicorn |
|---|---:|---:|---:|---:|
| Mixed integer | 95.31 | 98.82 | 99.93 | 356.73 |
| ALU and branches | 103.18 | 106.26 | 110.69 | 1,372.41 |
| Scattered memory | 110.32 | 114.31 | 108.31 | 232.41 |
| DSP multiply-accumulate | 115.45 | 134.83 | 118.05 | 665.58 |
| Floating point | 32.14 | 31.27 | 32.13 | 246.87 |

Both prototypes matched the baseline instruction and cycle counts and
the return values and RAM digests from Unicorn. These five benchmarks
do not establish full system correctness. Neither prototype is enabled
in Fluffy.

Cached blocks gained 3.7% on mixed code and 16.8% on DSP, with a 2.7%
loss on floating point. The DSP loop fits in one group of seven
instructions ending in a conditional branch. Compare and branch gained
4.8% on mixed code and lost 1.8% on scattered memory. The next experiment
should measure how often other short instruction sequences recur and
whether sharing their dispatch and timing updates improves performance
with PGO. Increasing the block length limit alone would have no effect
on this mixed workload.

Before adopting either approach, compare with single-instruction execution
at each possible interrupt and scheduler boundary, including branch
refills and load overlap. Exercise breakpoints, hook changes, IT folding,
code writes by the CPU and other masters, page crossings, and MPU or
privilege changes. Block metadata must follow decoded-page invalidation,
and a fault or bus wait must preserve the exact restart PC and cycle.

## Cortex-M4 instruction fusion experiment

An instrumented run at `2ad6f95` counted consecutive decoded operations
in the mixed workload. Of 25,355,010 narrow conditional branches,
23,475,592 (92.6%) immediately followed one of four operation kinds.

| Preceding operation | Conditional branches |
|---|---:|
| Shifted XOR | 8,192,000 |
| Register compare | 7,711,620 |
| DSP multiply | 4,096,000 |
| Wide immediate add | 3,475,972 |

These are dynamic counts before checking eligibility. Some first
instructions leave the flags unchanged, so the branch must read the
architectural flags even when an earlier instruction produced them.

Three prototypes executed a second operation without returning to the
top of the interpreter loop. Each retained separate guest instruction
counts, PC updates and cycle charges. They required a decoded successor
on the same page, outside IT blocks, with the MPU disabled, no hook on
the first operation and time remaining before the scheduler horizon and
next interrupt. A breakpoint or hook marker on the second operation
prevented a match. Tracing and stepping used the ordinary interpreter.

* **Branch** checked the four preceding operations above for a following
  narrow conditional branch.
* **Multiple pairs** also considered narrow immediate adds and signed
  bitfield extracts as first operations, and AND and wide immediate
  compares as successors. The mixed image executed 8,192,000 SBFX/AND
  pairs and 4,096,000 ADD/CMP.W pairs.
* **Inline** moved the checks into selected instruction handlers and
  reused the main loop's timing bookkeeping for the second operation.
  This variant also considered unsigned bitfield extraction.

The table reports median MIPS for five alternating runs pinned to CPU 3.
The baseline and prototypes use the same GCC and LTO settings. The last
two Fluffy columns use the same PGO training workloads. Compare each
prototype with the baseline in its own build configuration.

| Workload | Baseline | Branch | Multiple pairs | Inline | PGO baseline | PGO branch | Unicorn |
|---|---:|---:|---:|---:|---:|---:|---:|
| Mixed integer | 83.54 | 88.67 | 85.05 | 93.58 | 97.48 | 100.34 | 324.83 |
| ALU and branches | 92.51 | 93.34 | 90.73 | 89.85 | 107.92 | 107.29 | 1,260.84 |
| Scattered memory | 97.23 | 95.53 | 89.86 | 87.85 | 107.62 | 100.57 | 220.98 |
| DSP multiply-accumulate | 97.77 | 95.56 | 95.37 | 91.30 | 119.45 | 111.92 | 603.97 |
| Floating point | 28.29 | 28.43 | 28.39 | 28.46 | 33.01 | 32.70 | 212.36 |

Inline fusion improved mixed throughput by 12.0% but slowed scattered
memory by 9.6% and DSP by 6.6%. The two latter kernels contain no
matching pairs in their steady-state loops. They still pay for checking
possible matches. Compiler code layout may also affect the results.
Host speeds varied between sessions, including for Unicorn, so the
earlier cached block measurements are unsuitable as a baseline here.

A separate PGO comparison included the inline variant. It used the
same training inputs and five alternating runs of the three builds.

| Workload | PGO baseline | PGO branch | PGO inline | Unicorn |
|---|---:|---:|---:|---:|
| Mixed integer | 101.80 | 106.35 | 110.04 | 346.72 |
| ALU and branches | 120.96 | 114.86 | 115.04 | 1,369.07 |
| Scattered memory | 111.68 | 105.76 | 107.70 | 233.63 |
| DSP multiply-accumulate | 124.75 | 119.14 | 121.94 | 660.66 |
| Floating point | 36.42 | 35.54 | 36.13 | 235.75 |

The PGO inline variant gained 8.1% on mixed code. Its ALU, memory
and DSP throughput fell by 4.9%, 3.6% and 2.3% respectively. The
floating-point difference was under 1%. These results do not justify
enabling fusion by default. A future implementation could identify
matching pairs when a code page warms up, then measure whether the
saved lookups outweigh the extra cache storage and invalidation work.

### Checks for instruction fusion

All candidates matched Fluffy's instruction and cycle totals on each
of the five workloads. Return values and RAM digests matched Unicorn.

The separate `bench/compare-m4-boundaries.py` check runs a short loop
from a fresh system at every possible cycle limit through sleep. It
raises IRQ 0 at the limit, drops the line five cycles later and runs
to WFI. It compares R0 through R15, xPSR, the stop reason, cycle count,
instruction count and bus access count at each stop. Five additional
placements add IT and move the loop across a decode page boundary.
The check also installs a code hook at either instruction of each of
six pairs after warming the cache, removes the hook, and replaces the
loop branch with a NOP.

The three ordinary prototypes and both PGO prototypes matched the
baseline at all 2,725 cycle limits and in all 12 hook cases. Both PGO
prototypes also passed 123 CLI and shared-library regression tests. These
checks cover the test loop and leave other firmware and timing
interactions to the wider regression suite.

Run the check with Python, pyelftools and GNU Arm Embedded binutils.
Pass the baseline shared library first and one or more candidate
libraries afterwards. For example, compare the standard and PGO builds
from the repository root with the following command.

```sh
python3 bench/compare-m4-boundaries.py build/gcc/libfluffy.so build/pgo/build/libfluffy.so
```

## Cortex-M4 fusion in the decode cache

The mixed profile contained 35,763,592 adjacent pairs matching the
inline prototype's rules, out of 131,877,722 instructions. This is an
upper bound of 27.1% fewer trips through the instruction loop. A pair
is eligible only after both instructions have been decoded and the
execution conditions allow both to run.

Three experimental builds at `2ad6f95` stored the second operation's
kind alongside the first instruction in the code page. Decoding an
instruction checked for a match at its own address and at the preceding
two halfword addresses. This handles both decode orders and both Thumb
widths. The link stays within one page, expires with the decoded
operations and leaves both instructions individually addressable.
The additional array costs 512 bytes per allocated 1 KiB code page,
up to 512 KiB per CPU at the 1,024-page cache limit. The experimental
layout reserves this space on all core types. Only M4 uses the links.

* **Late lookup** reads the link in eligible instruction handlers.
* **Fetch lookup** reads it alongside the decoded instruction on a cache
  hit and passes it to the handlers. Decode misses run individually.
* **Loop dispatch** reads the link at fetch and executes the second
  instruction in the main loop after the first handler returns.

Each version retains the execution-time checks for MPU enablement,
IT state, scheduler horizon and interrupt readiness. The debugger
and trace paths continue to run instructions individually.

### Ordinary builds

Each table reports median MIPS from five alternating runs pinned to
logical CPU 3. Compare within rows, since host throughput varied between
runs. The inline column uses the earlier runtime pair matching code.

| Workload | Baseline | Inline | Late lookup | Fetch lookup | Unicorn |
|---|---:|---:|---:|---:|---:|
| Mixed integer | 88.31 | 101.45 | 100.90 | 101.37 | 342.45 |
| ALU and branches | 96.99 | 92.65 | 97.93 | 98.19 | 1,284.54 |
| Scattered memory | 103.50 | 95.43 | 97.55 | 103.07 | 239.57 |
| DSP multiply-accumulate | 104.25 | 96.60 | 104.89 | 104.61 | 625.56 |
| Floating point | 29.84 | 29.84 | 30.75 | 30.40 | 232.47 |

A repeat compared fetch lookup with the simpler loop dispatch variant.

| Workload | Baseline | Fetch lookup | Loop dispatch | Unicorn |
|---|---:|---:|---:|---:|
| Mixed integer | 92.86 | 100.73 | 103.03 | 348.18 |
| ALU and branches | 92.60 | 96.68 | 95.62 | 1,299.61 |
| Scattered memory | 98.13 | 96.66 | 96.35 | 227.54 |
| DSP multiply-accumulate | 104.33 | 101.48 | 98.67 | 629.87 |
| Floating point | 31.08 | 31.60 | 31.67 | 244.29 |

Fetch lookup improved mixed throughput by 14.8% and 8.5% in the two
comparisons. It reduced the memory and DSP penalties observed with
inline matching, although in the repeat those kernels still lost
1.5% and 2.7% against the baseline. Loop dispatch gave the highest
mixed rate in the repeat and lost 5.4% on DSP. Fetch lookup was
selected for further testing.

### Profile-guided builds

| Workload | PGO baseline | PGO inline | PGO fetch lookup | Unicorn |
|---|---:|---:|---:|---:|
| Mixed integer | 99.47 | 111.53 | 112.81 | 341.82 |
| ALU and branches | 108.03 | 105.83 | 110.90 | 1,218.94 |
| Scattered memory | 109.80 | 105.29 | 108.50 | 234.94 |
| DSP multiply-accumulate | 125.85 | 115.30 | 118.78 | 621.67 |
| Floating point | 36.93 | 36.97 | 36.64 | 243.37 |

The fetch variant gained 13.4% over the PGO baseline on mixed code,
including a 1.1% gain over inline matching. It lost 5.6% against the
baseline on DSP and 1.2% on memory. With the MPU enabled, five
alternating runs of the mixed MPU image measured 75.48 MIPS on the
PGO baseline and 77.32 MIPS with fetch lookup. The samples overlapped
and fusion was disabled by the MPU, so these runs show no clear MPU
speedup. Both executed 131,877,737 instructions in 169,707,734 cycles.

All three prototypes passed the boundary and hook checks. The fetch
variant also passed the full 287-test GCC suite, the 123 PGO CLI and
shared-library tests and the boundary checks with PGO. Benchmark return
values, RAM digests and Fluffy instruction and cycle totals matched.

Fusion remains experimental. The mixed gain merits further work, but
the DSP regression and per-page memory cost make this layout unsuitable
as a default. A smaller M4-only table allocated on the first matching
pair would avoid allocating storage on other cores and on pages without
matches. Its extra indirection would need benchmarking.

## Cortex-M4 dynamic translation

M16 starts with an opt-in x86-64 backend, for Linux and for Windows
with MinGW-w64. The first implementation
translates selected register operations and branches within a single
decode page. See [AS-BUILT.md](AS-BUILT.md#cortex-m4-dynamic-translation)
for eligibility, timing and cache limits.

### Build and compare

Use a separate build directory for each configuration. The following
commands assume the GCC preset and firmware test dependencies are
available. The speed comparison uses pyelftools, and Unicorn 2.1.4
unless given `--no-unicorn`. The boundary comparison needs only Python
and `arm-none-eabi-as`.

```sh
cmake --preset gcc
cmake --build --preset gcc -j6
cmake --preset gcc -B build/dbt -DFLUFFY_DBT=ON
cmake --build build/dbt -j6
ctest --test-dir build/dbt -j6 --output-on-failure
build/dbt/fluffy run --stats --core cortex-m4 build/dbt/tests/mixed_m4.elf
python3 bench/compare-m4-boundaries.py build/gcc/libfluffy.so build/dbt/libfluffy.so
taskset -c 3 python3 bench/compare-unicorn.py build/gcc/libfluffy.so build/dbt/libfluffy.so
```

The DBT build adds a line to `--stats` for each M4 core showing the
number of guest instructions executed in native blocks and the number
of native word transfers. A program using the C interface reads the
first from `fluffy_get_stats`, as `translated_instructions`, for all
cores together. The boundary
comparison also replaces a branch with a NOP after 210 cycles without
installing hooks, so only the host write invalidates the cached code.
The test with hooks attaches them after 180 cycles to allow translations
to warm up.

### Initial register-only measurements

The direct ELF comparison uses the same GCC, LTO, pinned host CPU and
five alternating runs described above, without PGO. Both engines start
cold. Native code generation is included in the elapsed times.

| Workload | Interpreter MIPS | DBT MIPS | Change | Unicorn MIPS |
|---|---:|---:|---:|---:|
| Mixed integer | 88.55 | 107.12 | +21.0% | 340.45 |
| ALU and branches | 101.69 | 106.90 | +5.1% | 1,355.97 |
| Scattered memory | 100.37 | 126.96 | +26.5% | 235.30 |
| DSP multiply-accumulate | 108.07 | 120.96 | +11.9% | 646.60 |
| Floating point | 30.85 | 30.10 | −2.4% | 244.16 |
| Mixed with MPU | 65.95 | 62.08 | −5.9% | — |

On the mixed image, both Fluffy builds retired 131,877,722 instructions
in 169,707,716 cycles. Median host time fell from 1.489293 to 1.231110
seconds. The M16 target of 200 MIPS remains open. The memory and DSP
kernels benefit from translated register operations around the loads,
stores and multiplies. That initial build interpreted the memory accesses and DSP multiplies. Floating point and MPU-enabled execution remain areas to
profile for overhead in the fallback path. The MPU comparison runs
only in Fluffy because it requires the system MPU.

Separate CLI runs include firmware startup. The mixed workload used
native code for 72,831,314 of 131,882,661 instructions (55.2%). The
combined kernel image used it for 56,005,732 of 108,014,396 (51.9%).
The MPU image translated just 1,025 of 131,882,676 instructions, with
the fast path unavailable once the MPU was enabled.

The enabled GCC build passed all 290 tests and the Clang sanitizer
build passed 22 focused CPU and translation tests. The ordinary and
DBT shared libraries matched at 2,725 cycle limits, 12 hook sites and
the independent warm-code replacement check. Generated machine code
itself is outside compiler sanitizer instrumentation.

### Native SRAM words and register reuse

The next M16 build adds guarded word transfers to the translator and
reuses register results in the x86-64 emitter. A separate five-run
comparison of the word-transfer build before and after register reuse
and flag-store elimination measured 113.40 and 118.39 MIPS respectively
on the mixed workload.

The table compares the ordinary interpreter, the initial translator,
and the updated translator in the same five-run session. The settings
match the initial comparison. Each column includes cold startup of the
execution loop. All Fluffy instruction and cycle counts matched across
builds. The return values and RAM digests matched Unicorn on the five
workloads run on both engines.

| Workload | Interpreter MIPS | Register-only DBT | Updated DBT | Unicorn MIPS |
|---|---:|---:|---:|---:|
| Mixed integer | 93.75 | 110.73 | 122.81 | 351.13 |
| ALU and branches | 102.86 | 120.31 | 124.15 | 1,371.86 |
| Scattered memory | 107.63 | 143.08 | 275.19 | 246.22 |
| DSP multiply-accumulate | 113.55 | 123.89 | 133.67 | 664.43 |
| Floating point | 32.15 | 30.49 | 30.38 | 248.23 |
| Mixed with MPU | 67.93 | 62.08 | 67.82 | — |

Mixed throughput increased 10.9% over register-only DBT and 31.0% over
the interpreter. The scattered memory loop loads and stores the same
word with register arithmetic between them. This matches the native
transfer path particularly well and ran 11.8% faster than Unicorn in
this session. Unicorn remained 2.86 times faster on mixed code. The
floating-point workload was 5.5% slower than the interpreter, while
the MPU-enabled results were within 0.2% of the interpreter.

With firmware startup included, the mixed CLI run translated 81,594,441
of 131,882,661 instructions (61.9%), including 6,050,326 native word
transfers. The combined kernel image executed 7,999,986 native word
transfers. The MPU image executed none.

The updated GCC build passed 299 tests. Clang with address and undefined
behaviour sanitizers passed 31 focused CPU and translation tests. A new
load/add/store loop in the boundary comparison adds 472 cycle limits,
bringing the total to 3,197. The harness compares the SRAM word as well
as the registers, status flags, stop reason, counters and timing. Unit
tests cover bank contention, wait states, watchpoints, read-only faults,
unaligned accesses and a guest store that modifies an upcoming branch
through a second mapping of the same page.

### Block-local register allocation

The baseline here is the preceding SRAM translator with EAX forwarding
and redundant flag stores removed. The new emitter uses R8D through R11D
for repeated inputs and live intermediate results. It can omit a store
when the block overwrites a result before exit.

A temporary instrumented build counted register-file memory operands
in both versions of each native block, weighted by its execution count.
Reads include input preloads and arithmetic with a memory operand.
The counts exclude guest SRAM, flags, dispatch and interpreter work.
They measure generated accesses to the guest register array. They cannot
tell us how many accesses missed the host cache or reached DRAM.

| Workload | Reads before → after | Stores before → after | Total reduction |
|---|---:|---:|---:|
| Mixed integer | 77,546,110 → 53,325,563 | 56,793,398 → 46,551,433 | 25.7% |
| ALU and branches | 19,999,965 → 15,999,972 | 7,999,986 → 7,999,986 | 14.3% |
| Scattered memory | 44,004,005 → 20,004,047 | 27,999,951 → 19,999,965 | 44.4% |
| DSP multiply-accumulate | 15,999,972 → 11,999,979 | 7,999,986 → 7,999,986 | 16.7% |

Two timing comparisons used the direct ELF harness on a pinned CPU.
The first selected either emitter inside one library at translation
time to keep the surrounding interpreter identical. The second compared
independently built libraries and Unicorn. Values are median guest MIPS
from six alternating runs for the first comparison and five for the second.

| Workload | Same library before → after | Separate builds before → after | Unicorn |
|---|---:|---:|---:|
| Mixed integer | 105.53 → 109.31 | 113.59 → 113.30 | 326.32 |
| ALU and branches | 111.10 → 111.65 | 110.20 → 109.38 | 1,189.54 |
| Scattered memory | 257.85 → 262.06 | 246.75 → 254.93 | 215.99 |
| DSP multiply-accumulate | 119.91 → 120.01 | 120.05 → 111.18 | 593.42 |
| Floating point | 28.26 → 28.29 | 26.68 → 28.02 | 214.31 |

Mixed code saved 34,462,512 register-array accesses across 23,878,059
native block executions, about 1.44 per block. Mixed throughput rose
3.6% in one comparison and fell 0.3% in the other. Scattered memory
improved in both (+1.6% and +3.3%). The separate builds showed a 7.4%
DSP regression that needs a repeat on an idle host. The floating-point
kernel ran entirely interpreted and still varied by 5.0% between builds.
These runs establish fewer register accesses but leave the overall speed
benefit uncertain.

The GCC build passed 301 tests and Clang sanitizers passed 33 focused
tests. New cases exercise six simultaneously live values and compare
256 generated arithmetic blocks against scalar results. The interpreter
and both DBT versions agreed at 3,197 cycle limits, 12 hook sites and
the independent code replacement check.

### Block exit profile and all branch conditions

The `FLUFFY_DBT_PROFILE` CMake setting adds counters to a DBT build and
prints them at exit. It also writes `/tmp/perf-PID.map` so that perf can
name generated code. It is for profiling only and slows execution. A
program that embeds Fluffy and does not end by itself calls
`fluffy_dbt_profile_print` for the counters so far.

```sh
cmake --preset gcc -B build/dbt-profile -DFLUFFY_DBT=ON -DFLUFFY_DBT_PROFILE=ON
cmake --build build/dbt-profile -j6 --target fluffy
build/dbt-profile/fluffy run --stats --core cortex-m4 build/dbt/tests/mixed_m4.elf \
  2>&1 >/dev/null | python3 bench/dbt-profile.py
```

On the mixed CLI workload the register-allocating translator made 35
translations totalling 1,269 bytes. The 256-block budget was never
reached and no block was rejected at a deadline. Generated code took
0.6% of `perf record -e cycles:u` samples, with the rest in the
interpreter loop and its memory functions. Time therefore goes to
dispatch and interpretation, with code quality a minor factor.

Of the 48.9 million eligible instructions that stayed interpreted,
15.1 million were narrow conditional branches. The translator accepted
only BEQ and BNE, and only when the block set the flags. LT, LE, GT and
GE made up 10.5 million of them. A further 5.3 million blocks stopped
at such a branch. Only 34% of native blocks followed another directly.

The translator now accepts all 14 conditions and reads flags set before
the block. The table compares the two builds on the mixed CLI workload.
Host instructions come from `perf stat -e instructions:u` for the whole
process. Both builds ran 131,882,661 instructions in 169,717,053 cycles.

| Measure | BEQ and BNE only | All conditions |
|---|---:|---:|
| Guest instructions in native blocks | 81,594,441 (61.9%) | 94,535,184 (71.7%) |
| Native block executions | 23,878,425 | 27,713,187 |
| Blocks directly after a native block | 8,206,979 (34.4%) | 14,765,961 (53.3%) |
| Host instructions | 19,569,504,349 | 16,548,968,852 |

Host instructions fell 15.4%. The interpreter build needs 23,317,569,846.

The instructions still interpreted are mainly word loads (11.5 million
`LoadW` and `LoadRegW`), conditional branches that start a block alone
(6.0 million), DSP multiplies (4.1 million), shifted adds (3.6 million)
and word stores (2.5 million). DSP multiplies end 4.1 million blocks
and shifted adds 1.6 million.

The GCC DBT build passed 281 tests and the interpreter build 266 on a
host without QEMU. GCC address and undefined-behaviour sanitizers passed
34 CPU and translation tests. Clang was unavailable. The boundary check
passed 3,197 cycle limits and 12 hook and code replacement cases. A new
unit test runs each condition against all 16 flag combinations.

### Successor loop

After a native block, the CPU now looks for another block at the new PC
on the same page and runs it without returning to the top of the
instruction loop. It repeats the loop's checks that native code can
affect: pending attention, the page and its decoded slot, breakpoint and
hook markers, the interrupt recognition window and the M4 alignment
adjustment. `run_native` still checks the deadline for each block. If a
successor is rejected, the timing adjustment is undone and the ordinary
loop handles the instruction.

The CLI figures are the lowest of five `perf stat` runs of the mixed
image. The library figures are single runs of `main` through the C API.
The committed translator is `90f9a4b`. All runs gave the same guest
instruction and cycle totals.

| Build | CLI host cycles | CLI host instructions | Library host cycles | Library host instructions |
|---|---:|---:|---:|---:|
| Interpreter | 5.108B | 23.318B | 5.269B | 23.286B |
| Committed translator | 4.612B | 19.570B | 4.132B | 17.576B |
| All conditions | 3.874B | 16.549B | | |
| All conditions and successor loop | 3.720B | 15.813B | 4.045B | 16.028B |

The loop alone saves 4.0% of CLI host cycles. Both changes together save
19.3% in the CLI but only 2.1% in the shared library, where the committed
translator was already faster than in the CLI. The two link layouts
differ by more than the loop gains.

The direct ELF comparison below uses five alternating runs pinned to
CPU 3 on a lightly loaded host. Values are median MIPS.

| Workload | Interpreter | Committed translator | Both changes | Unicorn |
|---|---:|---:|---:|---:|
| Mixed integer | 87.95 | 116.92 | 117.67 | 290.96 |
| ALU and branches | 97.17 | 109.56 | 108.18 | 1,144.64 |
| Scattered memory | 79.69 | 227.80 | 228.97 | 160.97 |
| DSP multiply-accumulate | 87.11 | 98.48 | 94.80 | 367.33 |
| Floating point | 25.60 | 24.61 | 24.00 | 167.40 |

Wall-clock throughput through the library is unchanged within run-to-run
variation, including the DSP and floating-point differences. Unicorn ran
about 15% slower than in earlier sessions, so the host was not idle.
Repeat this table and the earlier DSP comparison on an idle host.

Branch mispredictions are low (7.4 million in the mixed run), so the
shared indirect call is not the cost. The remaining 37 million
interpreted instructions are mostly loads, stores, DSP multiplies and
shifted adds, which are the interpreter's slower paths. They now take
most of the host time. Translating loads and stores inside a block is
the next step. The 200 MIPS target remains open.

The GCC DBT build passed 281 tests and the interpreter build 266, GCC
sanitizers passed 34 CPU and translation tests, and the boundary check
passed 3,197 cycle limits and 12 hook and code replacement cases.

### Loads and stores inside blocks

A block can now hold up to four single loads and stores at any position:
bytes, halfwords and words, sign-extending loads, register indexes and
immediate writeback. See [AS-BUILT.md](AS-BUILT.md#cortex-m4-dynamic-translation)
for the conditions. Block timing is computed at translation from the
interpreter's overlap rules.

On the mixed CLI workload, native coverage rose from 71.7% to 84.7%
(111,693,601 of 131,882,661 instructions, with 20,060,329 native
transfers). Guest totals are unchanged at 131,882,661 instructions and
169,717,053 cycles. The kernel image also matches the interpreter at
108,014,396 instructions and 133,024,364 cycles.

| Build | CLI host cycles | CLI host instructions |
|---|---:|---:|
| Interpreter | 5.108B | 23.318B |
| Committed translator `90f9a4b` | 4.612B | 19.570B |
| All conditions and successor loop | 3.720B | 15.813B |
| With loads and stores inside blocks | 2.807B | 11.259B |

Host cycles fell 24.5% against the previous step and 39.1% against the
committed translator. Other jobs were running on the host, so wall-clock
rates varied. Three five-run comparisons of the mixed ELF through the
library on different CPUs gave 123.62, 131.90 and 161.50 MIPS, against
95.91, 96.47 and 103.32 for the committed translator and 72.46, 74.09
and 78.27 for the interpreter. Unicorn measured 226.74 to 262.41 MIPS
in those runs, well below its usual 340. An idle-host run is needed to
compare with the 200 MIPS target. Host cycles on the DSP kernel were
unchanged (1.110B against 1.119B) and rose 2.9% on the ALU kernel.

The boundary check has a new loop with each access size, sign extension,
both writebacks and adjacent loads and stores, run at two page
positions. It brings the total to 4,860 cycle limits. A profiling build
of the check ran 313,076 native blocks, 116,180 of them straight after
another, and rejected 10,611 at an interrupt or scheduler deadline, so
the limits do land on chained edges. A new unit test compares the same
loop with the traced interpreter. The GCC DBT build passed 282 tests and
the interpreter build 266. GCC sanitizers passed 35 CPU and translation
tests.

Of the 18.8 million eligible instructions still interpreted on mixed,
5.5 million are conditional branches alone after an untranslated
instruction, 4.1 million DSP multiplies, 3.6 million shifted adds and
2.7 million IT blocks and shifted moves. Translating `SMLABB`-style
multiplies and shifted adds and moves is the next step. It would let
the whole dot-product loop run as one block.

### Multiplies and shifted operands

The translator now handles ADD and MOV with an immediate-shifted
register, MUL, MLA, and the signed halfword multiplies `SMULxy` and
`SMLAxy` including the Q flag. Flag-setting shifted forms, RRX and the
other DSP multiplies stay in the interpreter. N and Z also pass between
the CPU and native code as one 64-bit field. Writing them as two words
and reading them as one stalled the host after every block.

On the mixed CLI workload native coverage rose from 84.7% to 95.3%
(125,636,514 of 131,882,661 instructions) with the same guest totals.
The dot-product loop now runs as one six-instruction block.

| Build | CLI host cycles | CLI host instructions |
|---|---:|---:|
| Interpreter | 5.108B | 23.318B |
| Committed translator `90f9a4b` | 4.612B | 19.570B |
| Loads and stores inside blocks | 2.807B | 11.259B |
| With multiplies and shifted operands | 2.236B | 8.284B |
| With the single flag field | 2.197B | 8.336B |

Host cycles are 52.4% below the committed translator and 57.0% below
the interpreter. The table below is one five-run comparison through the
library, pinned to CPU 12 while other jobs ran on the host. Values are
median MIPS.

| Workload | Interpreter | Committed translator | This build | Unicorn |
|---|---:|---:|---:|---:|
| Mixed integer | 68.71 | 97.87 | 172.60 | 237.89 |
| ALU and branches | 78.05 | 84.29 | 78.77 | 878.92 |
| Scattered memory | 72.17 | 198.51 | 238.71 | 147.12 |
| DSP multiply-accumulate | 82.97 | 88.39 | 178.15 | 388.20 |
| Floating point | 23.34 | 23.93 | 23.72 | 172.13 |

Mixed is 1.76 times the committed translator and 2.51 times the
interpreter in this session. Every engine ran about 30% below its
idle-host rate, so the 200 MIPS target needs an idle-host run to
confirm. The ALU kernel is unchanged because its loop holds `TST` with
an immediate and an IT block, which are not translated. Floating point
is still interpreted.

Dispatch now dominates. The memory kernel spends about 140 host
instructions in the CPU around each native block and about 10 in the
block itself. Roughly a third validates the block's memory accesses and
most of the rest is the lookup, deadline check and timing bookkeeping
around the call. Of the 4.9 million eligible instructions still interpreted on
mixed, 1.4 million are IT instructions, 1.4 million are the conditional
branches after them and 0.5 million are `ASRS`.

The GCC DBT build passed 283 tests and the interpreter build 266. GCC
sanitizers passed 36 CPU and translation tests. The boundary check's
memory loop now includes a shifted add and move, MLA and `SMLABT`, and
passed with the others: 5,090 cycle limits and 12 hook and code
replacement cases. A new unit test compares the multiplies and shifts
with scalar results, including Q.

### Block entry checks, IT blocks and flag-setting shifts

Two changes followed. Block entry now looks up one memory window for the
whole block and requires every access to fall inside it, instead of a
lookup and permission check per access. A block whose accesses span two
windows, or whose window extends outside 0x20000000–0x21ffffff, now uses
the interpreter.

The translator also handles IT blocks, the narrow flag-setting shifts by
an immediate, TST with an immediate and the wide AND, BIC, ORR, EOR and
MOV with an immediate that leaves carry alone. An IT block joins only
whole, and only when every governed instruction is a register operation.
Each one computes its result and a conditional move keeps the old value
if the condition fails. An IT instruction that starts a block or is its
second instruction is still interpreted.

| Build | CLI host cycles | CLI host instructions |
|---|---:|---:|
| With the single flag field | 2.197B | 8.336B |
| With one window per block | 2.174B | 8.040B |
| With IT blocks and shifts | 1.941B | 7.132B |

Native coverage on mixed rose from 95.3% to 98.7% (130,167,596 of
131,882,661 instructions) with the same guest totals. Host cycles are
57.9% below the committed translator `90f9a4b` and 62.0% below the
interpreter. The entry change was small: 3.6% fewer host instructions
and 1% fewer cycles.

The table below is one five-run comparison through the library, pinned
to CPU 12 while other jobs ran on the host. Values are median MIPS.
Floating point was not rerun.

| Workload | Interpreter | Translator `90f9a4b` | This build | Unicorn |
|---|---:|---:|---:|---:|
| Mixed integer | 73.65 | 95.71 | 195.39 | 213.45 |
| ALU and branches | 73.33 | 91.12 | 638.89 | 914.46 |
| Scattered memory | 75.28 | 211.26 | 264.34 | 163.59 |
| DSP multiply-accumulate | 89.39 | 90.02 | 177.25 | 386.42 |

Mixed is 2.04 times the first translator and 2.65 times the interpreter
in this session, on a host still running other jobs. The ALU kernel went
from 78.77 to 638.89 MIPS because its loop now runs as translated blocks.
The 200 MIPS target still needs an idle-host run to confirm.

Dispatch remains the cost: the memory kernel still spends about 130
host instructions in the CPU around each block, down from about 140. On
mixed, about 90% of host cycles are in the CPU and 10% in generated
code, over 27.3 million block runs. Most of it is the page lookup, the
deadline and interrupt checks, the access checks and the timing state
written after each block. Linking
blocks directly in generated code is the way to remove it.

The GCC DBT build passed 284 tests and the interpreter build 266. GCC
sanitizers passed 37 CPU and translation tests. The boundary check gained
a loop of IT blocks of one, two and four instructions after 16-bit and
32-bit instructions, a store and a pipelined load. It passed 7,211 cycle
limits and 12 hook and code replacement cases. A new unit test compares
IT blocks and shift flags with the traced interpreter.

### Blocks linked in generated code

A block now jumps straight to the block that follows it on the same
page. Code added to the first block when the link is made checks the
second block's cycles against a budget and its loads and stores against
the SRAM window, then adds the first block's cycles and instruction
count to running totals. The CPU settles its timing state once, at the
end of the chain. A failed check returns to the CPU as before, so the
interpreter still handles every case the checks exclude.

| Build | CLI host cycles | CLI host instructions |
|---|---:|---:|
| With IT blocks and shifts | 1.941B | 7.132B |
| With linked blocks | 0.881B | 2.738B |

Guest totals are unchanged. Host cycles on mixed are 80.9% below the
first translator `90f9a4b` and 82.8% below the interpreter. The table
below is one five-run comparison through the library, pinned to CPU 12
while other jobs ran on the host. Values are median MIPS.

| Workload | Interpreter | Translator `90f9a4b` | This build | Unicorn |
|---|---:|---:|---:|---:|
| Mixed integer | 67.57 | 94.13 | 430.95 | 239.45 |
| ALU and branches | 74.57 | 92.04 | 1404.35 | 914.29 |
| Scattered memory | 74.93 | 221.71 | 954.95 | 163.71 |
| DSP multiply-accumulate | 84.92 | 94.57 | 160.30 | 436.86 |
| Floating point | 22.29 | 23.60 | 25.11 | 175.92 |

Mixed is 4.58 times the first translator and 6.38 times the interpreter,
and above the 200 MIPS target with other jobs on the host. The DSP
kernel did not gain, and measured 177.25 in the previous table. Why its
loop does not link is not yet traced.

The GCC DBT build passed 285 tests and the interpreter build 266. GCC
sanitizers passed 38 CPU and translation tests. The boundary check
passed the same 7,211 cycle limits and 12 hook and code replacement
cases, now with its loops linked. A new unit test runs a linked loop
directly and checks the budget, the totals, page versions, and that a
link is not followed to an unaligned store, one outside the window or
one to the code being run.

### Dual multiplies and single-precision arithmetic

The DSP kernel's loop starts with `SMLAD`, which was not translated, so
every pass returned to the interpreter and no link formed. The
translator now handles `SMUAD`, `SMUSD`, `SMLAD`, `SMLSD` and their X
forms with the Q flag.

Single-precision VMUL, VADD and VSUB now run on the host's SSE unit.
The host's result and flags match the core's only for ordinary values,
so a block with floating point has no stores and no links, and the CPU
undoes it and interprets instead when the host reports an invalid
operation, a subnormal operand, overflow or underflow, or when a result
is a NaN, an infinity, subnormal or the smallest normal number. It runs
natively only with FPSCR set to round to nearest without flush-to-zero
or default NaN, and with the FPU and its registers ready, so that its
timing is fixed when it is translated. Other FP instructions, double
precision, and VMLA and VFMA stay in the interpreter.

Mixed is unchanged at 0.876B host cycles and 2.762B host instructions
on the CLI. The kernels image now runs 108,010,614 of 108,014,396
instructions natively with the same guest totals. The table below is one
five-run comparison through the library, pinned to CPU 12, on a host
less loaded than for the earlier tables. Values are median MIPS.

| Workload | Interpreter | Translator `90f9a4b` | This build | Unicorn |
|---|---:|---:|---:|---:|
| Mixed integer | 88.70 | 117.04 | 524.91 | 306.89 |
| ALU and branches | 98.33 | 115.29 | 1735.21 | 1118.23 |
| Scattered memory | 105.60 | 279.52 | 1245.40 | 211.60 |
| DSP multiply-accumulate | 116.46 | 116.14 | 1506.06 | 553.95 |
| Floating point | 28.50 | 27.39 | 156.94 | 206.13 |

The DSP kernel is 12.9 times the interpreter and floating point 5.5
times. Floating point stays below the others because each pass of its
loop enters from the CPU, which saves the registers and checks the
result, and because the VLDR, VMOV and VMRS around it are interpreted.

The GCC DBT build passed 288 tests and the interpreter build 266. GCC
sanitizers passed 41 CPU and translation tests. The boundary check's
memory loop gained `SMLADX` and `SMLSD` and it passed 7,303 cycle limits
and 12 hook and code replacement cases. New unit tests compare the dual
multiplies with scalar results, check what an FP block reports for
exact, inexact, NaN, infinite, subnormal, overflowing and underflowing
values, and compare an FP loop over such values with the traced
interpreter at every third cycle limit. The harness has no FP loop.

### Cortex-M0+

The M0+ run loop now enters the same translator. Its blocks hold 16-bit
instructions only and use the M0+ timing: one cycle for a register
operation, two for a load or store, one more for a taken branch, with no
overlap between instructions and so no adjustment on a link. The
profile of the M0+ mixed ELF then showed blocks ending at instructions
that compilers for Armv6-M use often, and these were added for both
cores: `NEGS`, `MULS` (not with the M0+ 32-cycle multiplier, which stays
interpreted), `MOVS` between low registers, and loads and stores at an
offset from SP.

Host cycles and instructions are the lowest of three CLI runs under
`perf stat` on a busy host. Both builds report 197,816,885 instructions
and 253,437,245 cycles for the guest.

| M0+ mixed ELF | Host cycles | Host instructions | CLI MIPS |
|---------------|-------------|-------------------|----------|
| Interpreter | 5.024B | 23.444B | 135.2 |
| Translator, 16-bit set as it was | 4.302B | 18.040B | |
| With `NEGS` and `MULS` | 3.103B | 12.787B | 210.9 |
| With `MOVS` and SP offsets | 2.399B | 9.417B | 277.7 |

The M4 mixed ELF is unchanged by these: 0.870B host cycles.

What then ended M0+ blocks, by the profile: a load whose base or index
register was written earlier in the block (`MOVS r2,#12; LDRSH
r5,[r4,r2]` is how Armv6-M reaches most signed loads), literal loads,
`PUSH`, `POP`, `BL` and `BX`. "Addresses made in a block, literals and
BL" below takes the first, the literals and `BL`.

Checks: a unit test runs an M0+ loop at every cycle limit against the
traced interpreter, and `compare-m4-boundaries.py` runs `m0_loop.s` at
every cycle limit, with an interrupt, at two positions, one across a
page boundary.

### Cortex-M33

The M33 has a first step: blocks of register operations, ending in a
16-bit `B` or `B<cond>` if there is one. A block's cycle count follows
the M33's timing. An instruction that reads a result the one before
writes late waits a cycle. A 16-bit `B` after a 16-bit instruction
issued alone takes one cycle and not two. A `B<cond>` there takes none
when it is not taken, and when taken one cycle, or two if the
instruction before set the flags. So a block records how many cycles
its taken branch adds, from 0 to 2, and how its last instruction issued
for the CPU to carry to the next block. At first blocks were not
linked in generated code: the CPU applied that state between them.

Not in M33 blocks at this step: loads and stores, IT blocks, `NOP`,
`MULS` and floating point. A block of two instructions entered at a branch target
on an odd halfword is interpreted, and so is everything while a fresh
PendSV is waiting, where the interpreter's entry timing is special.
Cores with the Security extension run blocks too: a block touches
neither memory nor SP, and stays in the page the state may run.

The CLI's M33 has the Security extension. Both builds report
132,759,806 instructions and 167,896,086 cycles, of which the profile
build counts 99,917,052 instructions run in blocks. Lowest of three
runs, busy host:

| M33 mixed ELF | Host cycles | Host instructions |
|---------------|-------------|-------------------|
| Interpreter | 6.661B | 30.351B |
| Register-only blocks | 5.371B | 22.379B |

Loads and stores came next, with the M33's rule for what overlaps
one: a register operation runs in the data phase of a store, and of a
load whose result it does not read. A branch straight after a load or
store is left to the interpreter. A core with the Security extension
runs such a block only when all of the SRAM window is the current
state's. Then links, whose edge adds what `m33_before` would: a cycle
for a late result read at once or a 32-bit instruction at an odd
target, a cycle less after a store or an unread load.

| M33 mixed ELF | Host cycles | Host instructions | CLI MIPS |
|---------------|-------------|-------------------|----------|
| Interpreter | 6.665B | 30.351B | 72 |
| Register-only blocks | 5.360B | 22.379B | 91 |
| With loads and stores | 3.412B | 13.632B | 110 |
| Linked | 1.705B | 6.012B | 287 |

The first two rows are from the idle-host run below, the others from
a busy host. What the M33 still interprets is led by `B<cond>` after a
load or store and by IT blocks.

Checks: the narrow-loop unit test runs on the M33 without the Security
extension, and `compare-m4-boundaries.py` runs five of the M4 loops
and the M0+ loop on an M33 with it, at every cycle limit with an
interrupt.

### Addresses made in a block, literals and BL

A block's addresses are checked before it runs, so until now a load
or store whose base or index had been written in the block ended it.
The block compiler now follows each register as a register at entry
plus a constant, or a constant, and resolves an address through that.
`MOVS r2,#12; LDRSH r5,[r4,r2]` becomes a load at `r4 + 12`, and a
pointer stepped by `ADDS r3,#2` still gives known addresses.

A literal load is a constant taken from the code page when the block
is made, timed as the load it is. That makes the pointer it loads a
constant too, so `LDR r3,=var; LDR r2,[r3]` is one block with a fixed
address. `BL` ends a block like `B`, after a move to LR. `ADD` and
`SUB` of SP by an immediate are translated on the M0+ and M4.

Lowest of five runs. All totals are unchanged.

| Mixed ELF, host cycles | Before | Addresses | Literals, BL, SP |
|------------------------|--------|-----------|------------------|
| M0+ | 2.483B | 1.840B | 1.587B |
| M4 | 0.876B | 0.879B | 0.880B |
| M33, linked | | 1.705B | 1.683B |

The M0+ CLI reports 423 MIPS, from 293. It now interprets 3.5M of its
197.8M instructions: `PUSH`, `POP`, `POP {pc}` and `STM`. The M4
interprets 1.4M of 131.9M: `BX`, `PUSH` and `POP`, and `BL` where it
would start a block. The M33 interprets 6.2M of 132.8M.

Checks: `m0_loop.s` has each new form and runs on all three cores at
every cycle limit. A review found two faults before the tests ran: a
block ending in `BL` could start it within three cycles of an
interrupt on the M4 and M33, where the interpreter takes the interrupt
first; and a literal in banked memory was checked against the wrong
bank, so literals now need single-bank code memory.

### Idle-host confirmation

With nothing else running (load average 0.05), seven runs each, median
MIPS, before the three steps above:

| Workload | Interpreter | Translator | Unicorn |
|----------|-------------|------------|---------|
| Mixed | 100.9 | 590.9 | 366.4 |
| ALU | 106.5 | 2058.8 | 1466.3 |
| Memory | 112.2 | 1414.1 | 255.7 |
| DSP | 122.3 | 1714.1 | 684.4 |
| FP | 35.1 | 212.1 | 252.9 |

The mixed workload is at nearly three times the 200 MIPS target with
identical instruction counts, cycle totals, return value and RAM
digest. Floating point is the one workload behind Unicorn.

### Windows

The translator builds with MinGW-w64 on x86-64 Windows: block memory
comes from `VirtualAlloc` and `VirtualProtect`, and the call into
generated code is declared `sysv_abi`, so the generated code is the
same as on Linux. The profile build stays Linux only.

```bat
cmake -B build\mingw -G Ninja -DCMAKE_BUILD_TYPE=Release -DFLUFFY_BUILD_CLI=OFF
cmake -B build\mingw-dbt -G Ninja -DCMAKE_BUILD_TYPE=Release -DFLUFFY_BUILD_CLI=OFF -DFLUFFY_DBT=ON
cmake --build build\mingw && cmake --build build\mingw-dbt
ctest --test-dir build\mingw-dbt
python bench\compare-m4-boundaries.py build\mingw\libfluffy.dll build\mingw-dbt\libfluffy.dll
python bench\compare-unicorn.py --no-unicorn build\mingw\libfluffy.dll build\mingw-dbt\libfluffy.dll
```

Checked with GCC 16.2 from MSYS2 on Windows, both builds with
`-Werror`: the three C interface tests pass with the translator on;
the boundary comparison passes every case it does on Linux, for the
M0+, M4 and M33, against the Windows interpreter build; and the five
workloads give the interpreter's results, memory digests, instruction
counts and cycle totals. Median of five, guest MIPS, on a host with
other work running:

| Workload | Interpreter | Translator |
|----------|-------------|------------|
| Mixed | 98.9 | 466.1 |
| ALU | 108.2 | 1943.8 |
| Memory | 113.5 | 1223.5 |
| DSP | 122.7 | 1331.6 |
| FP | 40.6 | 158.3 |

The Windows build has only the libraries and the C interface tests, so
the translator's unit tests do not run there.

### A host that ends its runs at register accesses

A card simulator that embeds Fluffy through the C interface ran its
cards at a tenth of the speeds above. Its base card, a Kinetis KM14,
runs 19.5 million instructions in a second of its own time, never
sleeps, and in that second makes 500,000 register accesses, takes
46,500 interrupts and has 250,000 events of the host's models. The
host ends each `fluffy_run` at its next event, and its register
functions call `fluffy_get_stats` for the time and `fluffy_stop`,
because a model may have moved its next event: 750,000 runs a second,
of 26 instructions on average and most of two or three. The mixed
workloads have none of this.

`bench/host-slices.c` is that pattern without the simulator, built as
`fluffy_host_slices` beside the tests: a Cortex-M0+ with flash at 0
and 16 KiB of RAM at 0x1ffff000, as the KM14 has it, whose loop loads,
stores and polls a register every 42 instructions; an interrupt every
1,031 cycles whose handler reads three registers and writes one; and
five host events to each interrupt. `--keep-running` leaves out the
`fluffy_stop` at each access, `--ram 0x20000000` moves the RAM, and
`--events`, `--period`, `--body` and `--cycles` change the rest. Its
totals do not depend on where the host ends its runs, and two tests
check them.

Least of five runs of 200 million cycles on an i7-11850H, at 8dc2453
with the two commits before this one. Every run reports 131,871,974
instructions, 3,666,342 register reads, 193,986 interrupts and RAM
digest e5e5b4ad.

| 4,830,261 runs of 27.3 instructions | Seconds | MIPS |
|-------------------------------------|---------|------|
| Interpreter | 2.674 | 49.3 |
| Interpreter, `--keep-running` | 2.440 | 54.0 |
| Translator | 6.362 | 20.7 |
| Translator, `--keep-running` | 5.930 | 22.2 |

On the same host the M0+ mixed ELF runs at 134.5 MIPS interpreted and
434.6 translated. Varying one count at a time on the interpreter put
an instruction at 9.4 ns, a register access through the callback at
about 100 ns, ending a run at an access and starting the next at 60 to
130 ns, a host event at 85 ns and an interrupt with its handler at
1.1 µs. The translator build is three times slower than the
interpreter here, and translates 6.1 million of the instructions: the
sections below take the causes in turn.

The simulator's meter is given with each step: times real time for
20 s of its cards' time, both cards emulated, one meter alone on the
host, the two cards' emulators run in turn. Here it is 0.730, with
15.87 s of CPU time for the base card and 8.25 s for the display card,
an nRF52840 that sleeps 83 % of the time and runs with its MPU on.

### The budget of translations

A CPU could hold 256 live translations, each in its own 4 KiB
mapping, and a start refused for the budget stayed failed. The
simulator's base card spent all 256 in its bootloader and start-up
code within a second of its time, and from then on the profiling
counters showed no block run: 338 million failed starts in 17 s,
104 refused for the budget, no translation.

A decode page now packs its blocks and their links into mappings of
16 KiB, so a translation costs about 70 bytes and not a mapping, and
the budget is 65,536. When it is spent the next change of page
releases every page's blocks, so that code that runs later is still
translated. The base card makes about 5,500 translations in its first
22 s, 400 KiB of code, and about 300 in each 20 s after.

No speed changes from this alone. The mixed ELFs' totals and times
are as before, and host-slices takes 6.243 s translated against 6.362 s.
In the simulator 53 % of the base card's instructions now run
translated, and its meter is 0.730 times real time as before: the
blocks with a load or store, most of them, are refused at entry, which
the next step takes.

Checks: unit tests pack code across mappings, release a page and
translate it again, and run half as many hot loops again as the budget
against the traced interpreter. A review before the tests ran found
that a host that refuses executable mappings would have stopped the
process at the first block where it used to interpret; it interprets
again.

### Cortex-M0+ memory outside the SRAM region

A block's loads and stores had to be in one window inside
0x20000000–0x21ffffff, which keeps the M4's bit-band alias and its
other regions' timing out of generated code. The M0+ has neither, and
a Kinetis has a quarter of its RAM below 0x20000000 in one region
with the rest. Its blocks now use any direct window below 0xe0000000.

Host-slices, whose RAM is at 0x1ffff000, now translates 105.2 million
of its 131.9 million instructions, from 6.1 million, and takes 2.654 s
against 6.243 s; the interpreter build takes 2.695 s. With `--ram
0x20000000` nothing changes. In the simulator 78.6 % of the base
card's instructions run translated, from 53 %, and blocks refused for
their memory fall from 101 million in 17 s to 15.8 million. Its meter
is 0.722 times real time against 0.730, within its runs' spread: the
next two steps are what this one uncovers.

Checks: the narrow-loop unit test runs from 0x1ffff000 on the M0+ too,
at every cycle limit against the traced interpreter.

### A window for each 256 MiB

The CPU kept the direct window last used in each 512 MiB, by the top
three address bits. Flash at 0 and RAM at 0x1ffff000 are in the same
512 MiB, so on a Kinetis each literal load and each load or store of a
global replaced the other's window, through the system's map each
time: `System::PortMemory::window` was 8 % of the simulator's base
card, and `Cpu::direct` 11 %. It now keeps one for each 256 MiB.

| Host-slices, seconds | Before | After |
|----------------------|--------|-------|
| Interpreter | 2.695 | 2.151 |
| Translator | 2.654 | 2.251 |

The simulator's meter is 0.821 and 0.788 times real time in two runs,
from 0.722, and its base card's CPU time 13.50 and 14.07 s from
15.91 s. This is the largest step for it. The mixed ELFs, with code
and RAM 512 MiB apart, are unchanged.

### Ranges with no window

An address with no direct window was looked up in the system's map at
every access to it: each register access asked `PortMemory::window`,
which found the region, asked its device and answered that there was
none, and nothing kept that. The answer now says how far it holds,
over the devices that offer no window and the gaps between them as far
as the memory on each side, and the CPU keeps it where it would keep a
window, though never in a window's place. It holds until the map
changes, as a window does.

Host-slices takes 2.056 s interpreted, from 2.151 s, and 2.121 s
translated, from 2.251 s. The simulator's meter is 0.814 and 0.826
times real time, from 0.821 and 0.788: the same, within its spread.

Checks: a system test asks for windows in and around two devices
between two memories. A review before the tests ran found that a
range with no window would have replaced a window in the same
256 MiB; it no longer does.

### Blocks that hold a register access

A block's addresses are checked before it runs, and a block one of
whose loads or stores is to a device's register is refused, every
time. The interpreter then runs one instruction, and the block that
starts at the next instruction holds the same access and is refused in
turn, up to the access itself: as many refusals as instructions, each
with its checks, at every poll of a register. That is why the
translator build was slower than the interpreter on host-slices.

A block refused eight times running for where an access is, not for
timing or a watchpoint, is now given up: its start is left to the
interpreter, as one that failed to translate, until the page is
refreshed.

Host-slices takes 1.738 s translated, from 2.121 s, and 1.478 s with
`--keep-running`, from 1.846 s; the interpreter build's 2.065 s is
unchanged. The simulator's base card had 15.8 million blocks refused
for their memory in 17 s and now has 25,649. Its meter is 0.814 and
0.879 times real time, from 0.814 and 0.826.

Checks: a unit test runs a loop that reads a device's register
between its loads and stores at every cycle limit against the traced
interpreter. No test sees a block given up, since the run is the same
either way: a fault put in to give up the wrong block passed the
tests, and shows only as time.

### The host's clock in fluffy_run

`fluffy_run` read the host's clock at each call, for `max_host_ns`,
whether or not the run had that limit: 1.2 % of the simulator's
samples at 750,000 runs a second. It is now read only for a run that
has it.

Host-slices takes 1.705 s translated, from 1.738 s, and 2.005 s
interpreted, from 2.065 s. The simulator's meter is 0.911 and 0.853
times real time, from 0.814 and 0.879.

### Host-slices and the simulator, first to last

| Host-slices, seconds | First | Last |
|----------------------|-------|------|
| Interpreter | 2.674 | 2.005 |
| Interpreter, `--keep-running` | 2.440 | 1.826 |
| Translator | 6.362 | 1.705 |
| Translator, `--keep-running` | 5.930 | 1.501 |

The simulator's meter went from 0.730 times real time to 0.853 and
0.911 alone on the host, and with a second meter beside it from 0.581
to 0.675. Its base card's CPU time for 20 s fell from 15.87 s to
11.67 and 12.47 s, and its display card's, interpreted with the MPU
on, stayed near 8 s. Unicorn ran the same meter at 1.069 and 1.208.

`bench/measure.py`, the first commit's programs against the last's,
median of five. Instruction and cycle totals are the same throughout.

| MIPS | Interpreter, first | last | Translator, first | last |
|------|--------------------|------|-------------------|------|
| M0+ | 134.5 | 131.8 | 434.6 | 458.8 |
| M4 | 87.9 | 86.4 | 526.4 | 563.0 |
| M33 | 68.6 | 61.8 | 267.5 | 279.2 |
| Two M0+ | 20.0 | 20.9 | 21.3 | 22.1 |
| Two M0+, sliced | 128.1 | 123.2 | 367.5 | 402.3 |
| M0+ MPU | 83.8 | 81.9 | 75.5 | 77.4 |
| M4 MPU | 61.5 | 60.7 | 58.7 | 60.5 |
| FreeRTOS trace, seconds | 1.083 | 1.122 | 1.011 | 1.064 |

The M33 interpreter's 10 % did not repeat: seven alternating runs
pinned to one CPU gave medians of 69.3 and 66.2 MIPS, with each
build's runs spread over 13 %. The window lookup is the one change on
its path.

Set aside: link-time optimisation of the static library, which a host
links and which is built without it. With it on, the simulator's meter
was 0.726 times real time against 0.722, and its display card took
14 % more CPU time when two meters ran at once.

What is left for such a host, by the simulator's profile. On its M0+
card a fifth of the instructions are interpreted and blocks are 4.7
instructions long: `PUSH`, `POP`, `POP {pc}` and `BX` end them, as in
item 2 below. On its M4 card everything is interpreted with the MPU
on, and the permission check of each instruction is 14 % of its time.
The image's own code with the MPU off ran 42.7 % translated and 8 %
faster.

### A block that starts with a pipelined load or store

A Cortex-M4 block was refused when its first instruction was a load or
store whose address phase was in the data phase of the one before the
block: with at most four loads and stores to a block, every run of
more than four ended that way. Of the simulator's M4 card's 16.6
million refusals for memory in 20 s of its time, 16.5 million were
these. Such a block now starts a cycle early, unless the access before
it was on the private peripheral bus, and the time is put back if the
block does not run.

The simulator's M4 card, with its MPU off, ran 64.6 % of its
instructions translated, from 48.5 %. Its CPU time did not change by
more than the runs' spread: 11.25 s against 11.74 s for 30 s of the
card's time, the mean of six runs each, the runs of one build 16 %
apart. The card sleeps for 83 % of its time, and its host's work at
each waking outweighs the instructions. `bench/measure.py` and
host-slices are with the next change, below.

### CBZ and CBNZ

`CBZ` and `CBNZ` ended a block untranslated. On the Cortex-M4 they now
end it as `B<cond>` does: taken, they take 3 cycles, and a 32-bit
instruction at a target that is not word aligned waits a cycle more,
since they are not decoded early. The Cortex-M33 still interprets them.

The simulator's M4 card ran 65.6 % translated, from 64.6 %, and its CPU
time did not change by more than the runs' spread: 11.39 s against
11.10 s, the mean of three.

`bench/measure.py` for the translator, the commit before these two
against this one on a quiet host, median of five; totals are the same.
None of its programs is changed by more than its runs' spread.

| MIPS | Before | After |
|------|--------|-------|
| M0+ | 334.8 | 325.7 |
| M4 | 437.8 | 428.0 |
| M33 | 217.7 | 226.4 |
| Two M0+ | 17.3 | 16.4 |
| Two M0+, sliced | 280.1 | 277.3 |
| M0+ MPU | 54.5 | 54.2 |
| M4 MPU | 40.6 | 39.7 |
| FreeRTOS trace, seconds | 1.429 | 1.381 |

Host-slices, five runs each: translated 2.300 to 2.708 s before and
2.517 to 2.614 s after, interpreted 2.787 to 3.438 s and 2.813 to
3.110 s. The host was about 45 % slower than for the tables above.

### A timer in place of ending the run

A host whose models have events ended each run at the next one, and at
every register access, since that may move it. The card simulator's M0+
card made 744,000 runs a second of its time, of 26 instructions. With
`fluffy_set_timer` its events run in the timer's callback, and an access
sets the timer again if the next event has moved: 2,600 runs a second,
of 7,400 instructions.

Its CPU cycles fell 10 %, from 56.1 to 50.2 thousand million for 30 s of
the card's time, the mean of three runs. Moving the end of the run alone,
with the callback calling `fluffy_stop`, gave 52.6. The most of what an
access costs is not the run's end but the way to the device and back,
which is as it was.

Host-slices has the mode as `--timer`: 5.23 thousand million cycles
translated against 5.95, and 6.24 against 6.98 interpreted, with one run
in place of 4,830,261 and the same totals.

Compare cycles and not seconds on a laptop. The same work took 15.5 to
23.6 s as the host's clock moved between 2 and 3 GHz, and its cycles were
within 1 %.

`bench/measure.py` with this change and the next, median of five, totals
the same:

| MIPS | Interpreter, before | after | Translator, before | after |
|------|---------------------|-------|--------------------|-------|
| M0+ | 103.5 | 107.3 | 363.7 | 390.5 |
| M4 | 64.3 | 69.1 | 394.2 | 399.4 |
| M33 | 47.4 | 47.5 | 225.0 | 237.0 |
| Two M0+ | 15.3 | 15.5 | 17.4 | 17.5 |
| Two M0+, sliced | 108.8 | 110.8 | 327.1 | 334.8 |
| M0+ MPU | 67.0 | 68.7 | 62.6 | 62.9 |
| M4 MPU | 47.8 | 49.1 | 45.0 | 47.6 |
| FreeRTOS trace, seconds | 1.312 | 1.302 | 1.348 | 1.311 |

Set aside: moving the words of a `PUSH` or `POP` at once in the
interpreter. The simulator's M0+ card then took 9 % fewer host
instructions and no fewer cycles.

### The count of cycles alone

A host asks the time at each register access, and `fluffy_get_stats`
gathers five fields over all cores and checks the size of a structure to
give it: 1.8 % of the simulator's M0+ card's samples. `fluffy_cycles`
returns the one. In that host 47.5 thousand million cycles against 49.0,
from one run of the second.

### Entries, not instructions

After the changes above the card simulator's M0+ card ran 79 % of its
instructions translated and gained little by it. A count of how each
stretch of translated code ended, over 337 million instructions, gave 40
million entries of 6.6 instructions, and 69 % of them ended at an
instruction with no block. An entry took some 110 host cycles, so each
of those cost more than what it interrupted. Three changes, as thousand
million CPU cycles for 30 s of the card's time, with the M4 card beside:

| | M0+ card | M4 card |
|---|---|---|
| Before | 47.5 | 21.6 |
| More one-cycle instructions, blocks of one, splitting | 47.4 | 20.4 |
| `PUSH`, `POP`, `STM`, `LDM`, `BX`, `BLX`, `POP {pc}` | 41.3 | 20.4 |
| On through returns, pages and literals, by `Dispatch` | 37.4 | 19.6 |
| Unicorn 2.1.4, for comparison | 40.0 | 18.4 |

The first alone gains nothing on the M0+: a block of one instruction
costs what interpreting it does. The last halves the entries, to 20
million in 371 million instructions, 93 % of them translated; what still
ends a stretch is mostly a device's register.

`mixed`, host cycles in millions for the whole program: M0+ 1,467 to
482, M4 817 to 825 and M33 1,572 to 1,577. Host-slices takes 1.45 to
1.60 s translated, from 1.81 to 1.86. The interpreter is as it was, to
within its runs' spread.

Two traps on the way. `dbt::Results` grew past the size at which GCC
clears a structure with `REP STOS`, whose start-up at every entry made
the M4 and M33 5 to 9 % slower; it now has a constructor, and what need
not be cleared is not. And whether a page's literals can be read was
worked out at each entry; what does not change of it is now kept with
the page.

Not caught by a test: with the change left out, the count of cycles that
a return from an exception by `BX` leaves for a branch straight after it
on the M4, and the rule for links to other pages on the M4. Both concern
one cycle.

### Code with the MPU on

Until now one check sent every instruction to the interpreter while the
MPU was on. Blocks now run then too, within what the MPU allows, as
[AS-BUILT.md](AS-BUILT.md#cortex-m4-dynamic-translation) describes. Five
alternating runs, pinned to one CPU of an otherwise quiet host, gave
these medians in MIPS of wall time:

| Workload | Interpreter | DBT before | DBT after |
|---|---:|---:|---:|
| M0+ MPU | 79.6 | 71.0 | 1,443.7 |
| M4 MPU | 63.5 | 60.2 | 504.9 |
| M0+ | 142.0 | 1,437.2 | 1,441.9 |
| M4 | 92.2 | 607.2 | 605.8 |

The M4 MPU image ran 130,458,203 of its 131,882,676 instructions
translated, against 1,025 before, and as many as with the MPU off. The
instructions and cycles of every image were the same in all three.

Those images have two regions. With a third of 32 bytes between the data
and the stack, as an RTOS guards a stack, linked blocks reach only one
side of it at a time. That image ran at 378 MIPS against 60, the medians
of three runs.

The first build checked for the MPU at each entry to a block, which cost
the M33 6% of its host cycles with the MPU off. The checks are now in a
separate copy of the entry code. Over ten runs of `perf stat` the M33
takes 1.8% more cycles than before (1,492 against 1,464 million) and the
M4 as many. The table is from the first build; the M4 MPU image is 2%
slower in the second.

### The Cortex-M33 with its MPU and Security extension

An M33 with the Security extension still interpreted everything while its
MPU was on, and with the MPU off a block touched memory only if all of the
SRAM window was the current state's. Firmware that divides its SRAM
between the states never has that in Non-secure state. A block's accesses
are now checked one at a time against both, and linked blocks get the
stretch around the first that both allow.

`mixed_mpu_m33.elf` has regions as the M4's image does, and runs in Secure
state. The FreeRTOS image of `examples/freertos` for the MCXN947 calls
Secure functions from Non-secure tasks. Medians of five runs, two for the
interpreter, pinned, in MIPS as `--stats` gives them:

| Workload | Interpreter | DBT before | DBT after | Translated |
|---|---:|---:|---:|---:|
| M33 MPU | 34.2 | 31.0 | 209.9 | 94.5% |
| FreeRTOS with TrustZone | 61.5 | 57.5 | 78.8 | 75.1% |
| M33 | 72.2 | 324.1 | 323.8 | |
| M4 MPU | 63.5 | 495.7 | 492.3 | |
| M4 | 91.6 | 611.1 | 615.7 | |
| M0+ | 141.9 | 1,483.1 | 1,475.1 | |

Instructions and cycles were the same in all three. Of the gain with the
MPU, 150 to 203 MIPS came from the interpreter: for each fetch it worked
out the execution priority from every active interrupt, to know whether
the MPU applies. It now does so only while an NMI, a HardFault or
FAULTMASK is active. To compare two builds, `bench/measure.py --mpu` runs
the MPU images.

### The rest of the Cortex-M33's integer code

M33 blocks ended at `PUSH`, `POP`, `LDM`, `STM`, `BX`, `BLX`, `CBZ`, `IT`,
`MULS`, `NOP` and changes of SP, and could not end in `B<cond>` straight
after a load or store. All of these are now in blocks, with the M33's own
timing, and a block that moves SP is checked against the stack limit. See
[AS-BUILT.md](AS-BUILT.md#cortex-m4-dynamic-translation).

Medians of alternating runs, pinned, in MIPS as `--stats` gives them. The
share translated is from the profiling build's count of what it interpreted:

| Workload | Interpreter | DBT before | DBT after | Translated |
|---|---:|---:|---:|---:|
| M33 | 72.2 | 325.1 | 575.3 | 98.9% |
| M33 MPU | 34.6 | 207.1 | 418.0 | 98.6% |
| FreeRTOS with TrustZone | 58.0 | 79.3 | 194.9 | 96.3% |
| M4 MPU | 63.6 | 491.5 | 488.0 | |
| M4 | 92.3 | 620.8 | 623.5 | |
| M0+ | 142.7 | 1,473.3 | 1,477.8 | |

Instructions and cycles were the same in all three. In the FreeRTOS image
three quarters of what was still interpreted was one loop's
`ADD.W r1,sp,r3,LSL #2`, for its SP operand.

The random programs for these also found an error in the M4's blocks: `IT`
straight after `POP` or `LDM` took no time, where it takes a cycle.

### Floating point on the Cortex-M4

A block with floating point returned to the CPU after each pass, and most
instructions around the arithmetic were interpreted. Loads, stores, moves
and the accumulating and fused products are now in blocks too, results
are checked in generated code, and these blocks are linked like others. See
[AS-BUILT.md](AS-BUILT.md#cortex-m4-dynamic-translation).

`bench/firmware/m4_float.c` has three loops as firmware does: a 16-tap FIR
filter, a biquad and a 4x4 matrix product, with `VLDMIA` and `VSTMIA` of
one register, as GCC writes them, and `VFMA`. Medians of three runs,
pinned, in MIPS as `--stats` gives them:

| Workload | Interpreter | DBT before | DBT after | Translated |
|---|---:|---:|---:|---:|
| FIR filter | 29.4 | 29.2 | 711.0 | 99.9% |
| Biquad | 26.6 | 23.9 | 895.0 | 99.7% |
| Matrix product | 39.5 | 40.8 | 777.8 | 99.3% |

Instructions and cycles were the same in all three. The `m4_kernels.elf`
image went from 1,286 to 1,746. The integer workloads stayed within 1.5%,
in medians of five. The host has FMA3; without it `VFMA` and the like are
interpreted. To repeat this, with the images in `build/gcc/tests`:

```sh
taskset -c 3 python3 bench/measure.py --fpu /tmp/fluffy-before build/gcc/fluffy
```

### Floating point on the Cortex-M33, and the rest of single precision

The M33 interpreted all of its floating point. Its blocks now hold what
the M4's do, with its own timing. Blocks on both also hold `VDIV`,
`VSQRT`, `VCMP`, `VMRS` to the flags, `VCVT` to and from integers, and
`VMOV` between S registers in an IT block, and on the M33 `VSEL`, `VMAXNM`
and `VMINNM`. A block that starts with a load or store straight after
another's can be linked to it, which it could not before.

`bench/firmware/m4_float.c` has a fourth loop, a controller that limits,
divides, takes a square root and converts from and to integers, and is
built for both cores. Medians of five runs, one for the interpreter,
pinned, in MIPS as `--stats` gives them:

| Workload | Interpreter | DBT before | DBT after |
|---|---:|---:|---:|
| M33 FIR filter | 26.5 | 22.6 | 715.8 |
| M33 biquad | 25.0 | 21.7 | 1,103.0 |
| M33 matrix product | 35.6 | 32.6 | 909.2 |
| M33 controller | 28.8 | 25.6 | 1,065.3 |
| M4 FIR filter | 29.6 | 709.3 | 709.9 |
| M4 biquad | 26.1 | 913.7 | 919.0 |
| M4 matrix product | 39.6 | 779.9 | 763.5 |
| M4 controller | 33.0 | 62.1 | 1,060.7 |
| FreeRTOS with TrustZone | 62.7 | 195.6 | 220.6 |
| M33 | 71.0 | 573.0 | 575.1 |
| M33 MPU | 34.9 | 422.3 | 411.7 |
| M4 | 90.5 | 622.3 | 618.5 |
| M4 MPU | 63.6 | 487.4 | 500.8 |
| M0+ | 142.6 | 1,479.4 | 1,480.7 |

Instructions and cycles were the same in all three. The M33 pays some 2%
with the MPU on, where its blocks are entered most often.

What still leaves generated code is double precision, conversions with
fraction bits, `VRINT`, `VMOV` of two core registers, `VMSR`, and any loop
whose results are NaNs, infinities or subnormals.

### The Cortex-M33's integer code, again

What the M33 still interpreted was mostly instructions that a block
existed for, but was timed for another way of being entered: after a
branch to an odd halfword, or after a 16-bit instruction that the first
one could issue with. The CPU now has a block made for each such entry.
Blocks also hold `LDM.W`, `STM.W`, `LDRD`, `STRD`, `B.W`, `B<cond>.W`,
`MOVW`, `MOVT`, `CLZ`, `RSB` and `MVN` of a constant, data processing with a
shifted register and, on the M33, `DSB`, `DMB` and `ISB`. All but the
barriers are for the M4 too. Medians of five runs, one for the
interpreter, pinned, in MIPS as `--stats` gives them:

| Workload | Interpreter | DBT before | DBT after |
|---|---:|---:|---:|
| M33 | 69.8 | 577.4 | 935.9 |
| M33 MPU | 35.0 | 411.8 | 871.5 |
| FreeRTOS with TrustZone | 62.5 | 221.4 | 249.7 |
| M4 | 92.5 | 616.6 | 723.7 |
| M4 MPU | 63.8 | 501.5 | 582.0 |
| M0+ | 143.2 | 1,471.9 | 1,473.8 |

Instructions and cycles were the same in all three. The interpreter now
runs 0.15% of the mixed workload's instructions on the M33, and 1.4% of
FreeRTOS's. `MSR` and `MRS` lead there: they change what may interrupt or
read what only the CPU holds, so they stay with it, as does an IT block
with a load, a store or a compare in it.

The random programs have two settings dense in these instructions. They
found two errors before this was committed, both in a `NOP` or branch that
issues with the instruction before it as a block starts: it leaves that
one's late result, and the check of the address that a `POP {pc}` went to,
for the instruction after.

### Cortex-M4 blocks of one instruction

An M4 block had at least two instructions, and no `IT` among its first
two, because a branch's timing and an `IT`'s depend on the instruction
before. Such a block is now timed for one case, and the CPU finds or makes
another for the other, as on the M33. Medians of five runs, one for the
interpreter, pinned, in MIPS as `--stats` gives them:

| Workload | Interpreter | DBT before | DBT after |
|---|---:|---:|---:|
| M4 | 92.0 | 724.9 | 959.0 |
| M4 MPU | 63.2 | 581.9 | 891.6 |
| M4 FIR filter | 29.4 | 708.7 | 719.4 |
| M4 biquad | 26.2 | 911.1 | 922.8 |
| M4 matrix product | 39.8 | 767.4 | 982.9 |
| M4 controller | 33.6 | 1,073.7 | 1,237.8 |
| M33 | 71.5 | 938.4 | 930.8 |
| M33 MPU | 35.1 | 874.8 | 869.5 |
| FreeRTOS with TrustZone | 62.9 | 248.7 | 249.2 |
| M0+ | 142.9 | 1,469.9 | 1,476.9 |

Instructions and cycles were the same in all three. The interpreter runs
0.11% of the M4's mixed workload, mostly `SEL` and parallel arithmetic.

### M16 exit

Measured on 2026-12-23 on the Ryzen 5 5600X, pinned to one core, with
`bench/compare-unicorn.py`: medians of five alternating runs, each from a
new CPU, so that they include translation. In MIPS:

| Workload | Interpreter | Translator | Unicorn 2.1.4 |
|---|---:|---:|---:|
| Mixed integer | 92.9 | 954.9 | 357.4 |
| ALU and branches | 105.2 | 1,726.9 | 1,365.9 |
| Scattered memory | 106.8 | 1,686.4 | 249.2 |
| DSP multiply-accumulate | 113.9 | 1,918.0 | 663.9 |
| Floating point | 31.9 | 954.7 | 217.8 |

The target was 200 for the mixed workload. Its instructions, cycles,
return value and RAM digest are the interpreter's, as are those of the
others. With the MPU on the mixed workload runs at 891.6, in the table
above. The boundary harness passes at every cycle limit, and with hooks
and code replaced. The random programs of `tests/dbt_test.cpp` agree with
the interpreter at scheduler and interrupt boundaries, with the MPU, the
FPU and the Security extension.

### What a Cortex-M33 firmware still interpreted

The mixed workload has few of the instructions that a large firmware for a
Cortex-M33 with the Security extension spent its time around. It ran 86.5%
translated, but left generated code 4.0 million times in each second of its
own time, 2.9 million of them because the next instruction was not
translated. Four groups were 47% of what the interpreter ran: `ADC` and `SBC`
of a shifted register, `LDR.W` and `STR.W` of SP and an offset, long
multiplies, and loads from code memory. Blocks now hold all four, on the M4 too.

Host cycles and instructions for each second of that firmware's time, means
of two or three runs whose cycles are within 3% of each other, on a Core
i7-11850H:

| Build | Host cycles | Host instructions |
|---|---:|---:|
| Before | 3.30B | 9.72B |
| With the shifted carry | 3.20B | 9.33B |
| With SP and an offset | 3.10B | 8.96B |
| With long multiplies | 2.96B | 8.45B |
| With loads from code memory | 2.75B | 7.86B |

That is 16.6% fewer cycles. The first version of the last step let a block
use one window only, and gained nothing: a block that loads from code
memory often stores to SRAM, as in `memcpy`, so it was refused, and split
before its first access. Each access now has its own window. One lookup
still does for those that follow each other in the same one, and the mixed
workload's host cycles stay within 1.5% of what they were on the M0+, M4 and
M33, with the MPU or without. Guest instructions and cycles are the same.

A loop that loads from code memory is still entered from the CPU each time
around, as linked blocks have one window for their loads and stores.

### Device registers without leaving the CPU

The same firmware makes about 0.7 million accesses to device registers in
each second of its own time. Each returned from the CPU to `System::run`,
which granted it and called the CPU again. Now the CPU asks for it at once
and runs on if nothing else is due: see
[How a cycle works](AS-BUILT.md#how-a-cycle-works). 98.5% of them do. A port
also remembers the region it last found, and the CPU the last answer of the
security attribution units.

Three runs of each build in turn, on the Core i7-11850H, and the means:

| Build | Host cycles | Host instructions |
|---|---:|---:|
| Before | 2.20B | 5.69B |
| After | 2.13B | 5.38B |

That is 3.3% fewer cycles. (The callbacks take less time than in the table
above, so the two do not compare.) Without the two things remembered it was
about 2%: the way through `System::run` cost only about 50 host cycles an
access. Guest instructions, cycles and the times of all calls are the same.

### What a Cortex-M4 firmware's idle loop still interpreted

A large firmware for a Cortex-M4 that never sleeps goes round its scheduler's
idle loop about 131,000 times in each second of its own time. Besides its
device registers, four kinds of instruction ended blocks there: a return with
`LDR PC,[SP],#4`, with which GCC pops PC alone, barriers,
a comparison in an IT block, and `VMRS` to a core register. Blocks now hold
all four, the last two on the M33 as well.

Host cycles and instructions for each second of that firmware's time, on the
Core i7-11850H, two runs of the first and last build and one of the others:

| Build | Host cycles | Host instructions |
|---|---:|---:|
| Before | 2.07B | 4.55B |
| With `LDR PC` | 2.01B | 4.38B |
| With barriers | 1.96B | 4.30B |
| With comparisons in IT blocks | 1.91B | 4.08B |
| With `VMRS` | 1.94B | 4.02B |

That is 6% fewer cycles. Runs of one build differ by up to 2.5%, so the last
step shows in the instructions only. A Cortex-M33 firmware's stayed within that.
Guest state is the same. What is left there is mostly
the cost of entering and leaving generated code around device registers.

The program that runs it has a hook on the vector table's address, a register that is
written once. For that every access to a system register waited for the system, which
leaves the run loop and comes back, and that firmware makes many. Now only those that a
hook covers wait: 1.74B host cycles for each second of that firmware's time against
1.90B, and 3.59B instructions against 4.03B. A Cortex-M33 firmware's fall by 2%. Guest
state is the same.

### M16 future experiments and speed targets

Reaching 200 MIPS on the mixed workload means running its 131,882,661
instructions in 0.659 seconds. The sections above record the steps taken:
the exit profile, all branch conditions, the successor loop, loads and
stores inside blocks, multiplies, IT blocks and shifts, and linked
blocks. Mixed measures 955 MIPS: see "M16 exit". What follows is not needed
for M16.

1. **Single precision.** Done on the M4 and M33: see "Floating point on
   the Cortex-M33, and the rest of single precision" for what is left.
2. **Remaining coverage, by the profile.** `PUSH`, `POP`, `STM`, `BX`
   and `POP {pc}` are done, and so are "The Cortex-M33's integer code,
   again" and "Cortex-M4 blocks of one instruction". Candidates are loads
   and stores in IT blocks, `VMSR`, `MRS` and `MSR`, `SEL` with the
   parallel arithmetic, divides and shifts by a register.
   Byte and halfword transfers and the halfword DSP multiplies are
   done. Other saturating DSP forms need Q and GE tests against the
   interpreter.
3. **More of the M33 with its MPU on.** Blocks run with both the MPU and
   the Security extension: see "The Cortex-M33 with its MPU and Security
   extension". What is left there is what the interpreter runs, whose
   fetches the MPU checks one by one: the instructions in item 2.
4. **Allocator only on evidence.** The last allocator trial was within
   noise. A page's blocks now share mappings: see "The budget of
   translations" above.

Two alternatives were considered and set aside. An LLVM ORC JIT would
compile each block in about a millisecond against microseconds now, for
blocks of five or six instructions whose cost is dispatch, not code
quality, and it is a large dependency for the static and MinGW packages.
Translating the whole flash image ahead of time keeps the same per-block
checks, needs code and data told apart and still needs a fallback for
RAM code and hooks. Revisit both if native code, not dispatch, comes to
dominate, or if a second host architecture is needed.

Host cycles and instructions from `perf stat` on the CLI are the
low-noise measure between steps, because wall time has varied by 30%
with host load. Wall time decides the target. The profiling build
(`FLUFFY_DBT_PROFILE`) counts block shapes and exits and names generated
code for `perf`; never time it.

For each experiment, change one variable and follow the build and
comparison procedure above. Include cold translation in five alternating
pinned runs on the reference Ryzen 5 5600X. Save individual times, medians,
compiler options and the baseline revision. Repeat on an idle host if the
gain is within run-to-run variation or reverses between builds. Report
mixed, ALU, memory, DSP, FP and MPU results separately. Use Unicorn for
throughput context and Fluffy's interpreter for architectural comparisons.

Keep a speed change only when the improvement repeats on its intended
workload and other regressions are understood. Require identical guest
instruction and cycle totals, return values and RAM digests. Run the
boundary harness, full suite and focused sanitizers before combining
experiments. DBT stays opt-in.

## RV32 hart: direct memory and decoded pages

The RV32 hart first ran every instruction over the bus, with a request for
each 16 bits of code, and decoded it each time. It now runs instructions
from decoded pages and reaches plain memory directly, as the Arm cores do.
See [RV32 hart](AS-BUILT.md#rv32-hart-and-the-esp32-c6).

`mixed_rv32.elf` is the `mixed` benchmark built for RV32IMC with `-O2`, on
`boards/riscv32.toml`. The median of three alternating runs on the Ryzen 5
5600X, pinned, went from 14.4 to 149.5 million instructions per second,
10.4 times as many. Both ran 150,943,227 instructions in 242,788,046 cycles.
The Arm images' instruction and cycle counts did not change. To compare two
builds, with `mixed_rv32.elf` in the images' directory:

```sh
taskset -c 3 python3 bench/measure.py --rv32 /tmp/fluffy-before build/gcc/fluffy
```

A CSR read went over the bus until 2026-12-25, with all the system does for
each access. Firmware waits in loops that read the cycle counter, so those
ran at a small part of the speed of other code. `Hart::run_direct` now runs
such reads. For real ESP32-C6 firmware with `FLUFFY_DBT`, in a program built
around Fluffy on a Core i7-11850H, in seconds for each run:

| What the firmware does | Its own time | Before | After |
| --- | --- | --- | --- |
| Starts | 3 s | 8.1, 9.2, 9.3 | 4.1, 6.7, 4.5 |
| Writes a core dump to its flash | 10.5 s | 160, 130 | 48, 42 |

Both wrote the same text and took the same time of their own. Blocks still
end at a CSR read, which the interpreter runs.

### RV32 translation

With `FLUFFY_DBT` the RV32 hart runs translated blocks. See
[AS-BUILT.md](AS-BUILT.md#rv32-translation). `mixed.c`, built for RV32IMC
as above and for the ESP32-C6 as RV32IMAC, ran five times in each build, in
alternating order, pinned to one core of the Ryzen 5 5600X. Medians, in
millions of instructions per second as `--stats` gives them:

| Board | Interpreter | Translated | Instructions | Cycles |
| --- | --- | --- | --- | --- |
| `boards/riscv32.toml` | 164.1 | 1548.2 | 150,943,227 | 242,788,046 |
| `boards/esp32c6.toml` | 120.0 | 630.1 | 150,943,227 | 177,139,460 |

Both builds of each took the same instructions and cycles. More than 99.9%
of the generic hart's instructions ran translated, and 97.4% of the C6's.
The rates of the Arm cores, with and without translation, stayed within 2%.

On the C6, 63% of the host's time still went to the hart and not to generated
code, and the plan was to let generated code keep the four remembered jumps
itself. That alone gave 2%. A count of what ended the chains of blocks
showed the cause: 2.7 million times in this run a jump or branch led to
another branch, and a block of one instruction was not allowed on a hart
with a pipeline, so the hart ran it. With such blocks allowed as well, and the
same instructions and cycles, medians of five runs were:

| Board | Before | After | Translated |
| --- | --- | --- | --- |
| `boards/esp32c6.toml` | 619.4 | 1169.0 | 99.9% |

Generated code now has 88% of the host's time.
