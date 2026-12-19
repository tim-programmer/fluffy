# Fluffy 1.0 performance

## Release comparison with experimental M7 included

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
improved by 6.3%, 4.7% and 3.0% against 249ea48. The small differences from
M11 on M4 and on the cycle-by-cycle dual workload warrant an idle-host
recheck before drawing conclusions about sustained throughput.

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
