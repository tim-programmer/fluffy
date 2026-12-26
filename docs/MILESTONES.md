# Fluffy: Milestones

Each milestone is finished when its exit criteria pass in CI, or on the named board
where hardware is required. This document should rarely change. Progress is tracked
in [AS-BUILT.md](AS-BUILT.md).

## Every milestone

- Tests pass on GCC and Clang, with address and undefined-behaviour sanitizers.
- Both execution modes are covered, once they exist.
- Benchmarks show no unexplained slowdown.
- AS-BUILT.md is updated, including timing status and known gaps.

## M0: Foundations

Documents, licence, build, test harness and CI.

**Exit:** a clean checkout builds and passes its tests.

## M1: System skeleton

Bus, memories, scheduler with event horizon, peripheral API, ELF loader, and the
structure for multiple cores.

**Exit:** scripted bus masters, including two contending for one memory, behave
identically on every run. A sample peripheral is added without touching `src/core`.

## M2: Cortex-M0+ behaviour

Armv6-M instructions, exceptions, NVIC, SysTick, predecoded blocks, semihosting,
UART, and the first benchmarks.

**Exit:** C firmware boots and reports pass or fail through the exit code. Random
instruction tests agree with the RP2040.

## M3: Cortex-M0+ timing

Cycle timing, MPU, single-cycle I/O port, and the probe harness for real boards.

**Exit:** all probes match the RP2040 exactly. Optimised and reference paths agree.

## M4: Multi-core and debugging

Two or more cores, inter-core events, reset control, arbitration, and the GDB server.

**Exit:** a dual-core M0+ test matches the RP2040, and GDB can control both cores.

## M5: Boards and vendor models

Board description files, SVD import, loadable vendor models, unmodelled register
policies, and the C interface: memory and callback mapping, hooks, host-owned memory,
changes to the map during a run, and instruction limits.

**Exit:** a vendor peripheral outside this source tree is generated from an SVD file,
given behaviour, and used by firmware. A C program maps callbacks and adds hooks, with no
slowdown for addresses that are not hooked.

## M6: Cortex-M4 integer

Armv7E-M including DSP, configurable faults, MPU, bit-banding, exclusive access and
`DWT` cycle counter.

**Exit:** random instruction tests agree with QEMU.

## M7: Cortex-M4 FPU and timing

Single-precision FPU, lazy stacking and cycle timing.

**Exit:** floating-point results are bit-exact, and all probes match an M4 board.
*Needs: an M4 board.*

## M8: Cortex-M33 baseline

Armv8-M Mainline, v8 MPU, stack limits, DSP, FPU, and global exclusive monitor.

**Exit:** random instruction tests agree with QEMU and the MCXN947. FreeRTOS runs.

## M9: Cortex-M33 TrustZone and extensions

Security states, SAU, IDAU, secure gateways, banked registers, the coprocessor
interface and custom-instruction hooks.

**Exit:** Secure and Non-secure images call each other, and illegal accesses fault as
on the MCXN947. A sample coprocessor is added as a vendor model.

## M10: Cortex-M33 timing and multi-core

Timing derived from measurement, and systems with differing M33 cores.

**Exit:** all probes match the MCXN947 exactly, with none left as estimated. A
dual-core image using both of its differing cores runs correctly.

## M11: Firmware testing features

JUnit output, scripted inputs, fault injection, coverage, profiling, trace and
real-time pacing.

**Exit:** one example project runs the same test suite on a bench machine and in CI.

## M12: Release 1.0

Performance work, fuzzing, RTOS demonstrations, stable extension interfaces, user
guide and packages.

**Exit:** fuzzers run for an agreed period with no findings, performance is published
with its method, and no milestone criteria remain open.

## M13: Cortex-M7 support

Add the Arm Cortex-M7 as a target for firmware tests. Use the attached board with
an STM32H723 to probe instruction behaviour, exception handling and cycle timing.

**Exit:** the same Cortex-M7 test firmware runs on Fluffy and the STM32H723.
Instruction and exception results agree, and timing probes match cycle for cycle
under the documented memory and cache settings.

## M14: Cortex-M7 pipeline accuracy and emulator performance

Make the STM32H723 run of [mixed.c](../bench/firmware/mixed.c) reproducible
with code in ITCM, data in DTCM and both caches off. The initial run took
about 113 million cycles on the board and 163 million in Fluffy. Use smaller
probes to isolate dual issue, forwarding, branch prediction, fetch stalls
and contention between instruction fetches and AXI SRAM writes.

Profile and optimise the host execution loop. Measure guest cycle accuracy
separately from host throughput. Publish the workload, build settings, median
wall time, guest instructions per second and guest cycles per second. Compare
with the time implied by the board's cycle count at 500 MHz, identifying any
extrapolation.

**Exit:** the same firmware produces the same results on both systems.
Fluffy's mixed benchmark cycle count is within 0.001% of the board's, whose
repeated runs all gave the same count. All M13 timing probes are within 1 cycle of the board's,
including the shared AXI SRAM cases. The optimised build reduces median host time for
the same work against the M13 baseline on the same host, with results and
guest timing unchanged from the corrected reference path.

## M15: Extensible RISC-V emulation and ESP32-C6 support

Add a reusable RV32I core with independently selectable instruction set
extensions. Start with multiplication and division (M), atomics (A) and
compressed instructions (C). Define how extensions add instructions, control
and status registers, and timing. Keep the memory map, interrupt routing and
peripherals in board models so other RISC-V targets can reuse the core.

Start with the [ESP32-C6 high-performance CPU](https://www.espressif.com/sites/default/files/documentation/esp32-c6_datasheet_en.pdf#page=36)
(RV32IMAC). Support RISC-V ELF loading, reset, traps, interrupts, counters,
GDB and firmware test reporting. Model the ESP32-C6 memory, timer and UART
needed to run a bare-metal firmware test. Expose core and extension selection
through board files and the C interface.

**Exit:** the same test firmware runs on Fluffy and an ESP32-C6 board.
Instruction results, trap state, timer interrupts and UART output agree.
Record hardware cycle comparisons and document remaining timing gaps. A
second RV32 profile runs a matching firmware build with a different extension
set. Disabled instructions raise illegal-instruction traps. A sample vendor
extension adds an instruction without changing the base decoder.

## M16: Dynamic binary translation

Start with Cortex-M4 on Linux x86-64. Keep the interpreter as the
reference and as the fallback for unsupported operations and hosts.

1. Define a small register-based intermediate representation, emit native
   code and bound the translation cache. Invalidate it with the decode cache.
2. Translate integer operations and branches. Compare architectural
   state, guest instructions and guest cycles with the interpreter.
3. Preserve interrupt timing, scheduler deadlines, debugging, code hooks
   and visibility of code writes from every master.
4. Add eligible direct memory accesses with correct permissions, timing,
   watchpoints, bus arbitration and restart behavior.
5. Expand DSP and floating-point coverage and profile the resulting system.

**Exit:** Both engines pass the architectural and timing suites. Differential
tests agree at scheduler and interrupt boundaries, including after code
changes. Measure five alternating runs of the M4 mixed ELF on the reference
Ryzen 5 5600X, including initial translation. Target 200 guest MIPS with
identical instruction counts, cycle totals, return value and RAM digest.
Report the results for MPU-enabled, memory, DSP and floating-point workloads
separately before considering wider deployment.

Done: see [the exit measurements](PERFORMANCE.md#m16-exit). The RV32 hart's instructions are translated too, with the timing measured on the ESP32-C6. Code that
runs with the MPU on is translated, on a Cortex-M33 with the Security extension too.

See the [M16 experiment plan and speed targets](PERFORMANCE.md#m16-future-experiments-and-speed-targets) for what could come next.

## M17: The ESP32-C6's low-power core

After M15. The chip's second RV32IMAC hart, which runs from LP SRAM at up to 20 MHz while the main
CPU sleeps.

- Allow a board to have more than one hart, each with its own profile, map and clock. Done: see
  [several harts](AS-BUILT.md#several-harts).
- Probe the LP core's CSRs, reset address, traps and interrupts from the main CPU, writing RAM only. Done: see
  [the probes](../hw/esp32c6/README.md#lp-core).
- Model the core and its timing. Done: see
  [the low-power core](AS-BUILT.md#the-esp32-c6s-low-power-core).
- Model what starts, stops and wakes it, the interrupts between the two, and the LP UART and
  timer. Done: see [the low-power core](AS-BUILT.md#the-esp32-c6s-low-power-core).

**Exit:** the same pair of images gives the same results on both cores of the chip and of Fluffy,
including a wake of each by the other and a shared counter kept with atomic instructions.

## M18: Cortex-M7 caches

After M14. Firmware for these parts often turns on the instruction and data caches, and the M7's timing is
measured with both off. What a miss costs builds on M14's model of AXI SRAM.

- Find out what Fluffy does today when firmware reads the cache size registers, maintains the caches
  and turns them on. Then model those registers and operations. Done: see
  [the caches](AS-BUILT.md#cortex-m7-caches).
- Measure hits, misses, replacement, write-back, write-through and the MPU's memory attributes on
  the STM32H723, from RAM. Done for AXI SRAM, and modelled, exceptions included.
- Measure flash wait states, with code and data in the last sector of the board's flash. Done at 64 MHz, and modelled:
  see [flash wait states](AS-BUILT.md#flash-wait-states).
- Measure at a higher clock. Done: only the ratio of the core's clock to the AXI bus's matters, see
  [other clocks](AS-BUILT.md#other-clocks). A core clock of twice the bus's
  is modelled too, with `bus-divider = 2`.

**Exit:** the timing probes and the mixed benchmark, with their code and data in AXI SRAM and both
caches on, take the board's cycles within a tolerance set once the board has been measured. Firmware
that leaves the caches off keeps its cycles and its speed.

The tolerance is 0.5% for the mixed benchmark, and 2% of the cycles in total for each kind of timing probe.
Single probes can be further off.

Done, with two known gaps: the first exceptions with cold caches, and storing to the same place again and again. See
[the exit](AS-BUILT.md#exit-of-m18).

## M19: Cortex-M7 stale data

After M18.

- Report stale data, where firmware does not maintain the data cache around another bus master. It is not
  reproduced: the program still gets the right data. Done: see [stale data](AS-BUILT.md#stale-data).
- That needs a board model with DMA. Done for the STM32's DMA1 and DMA2: see
  [the DMA controller](AS-BUILT.md#the-stm32s-dma-controller).
- Transfers that a peripheral asks for. Done for the STM32H7, with [its USART](AS-BUILT.md#the-stm32h7s-usart) and for
  peripherals that a host models.
- Report what a host's own DMA does. Done, with `fluffy_note_dma`.
- Report old code in the instruction cache. Done.

**Exit:** one firmware leaves out each step of the maintenance, and also does it right. On the board the
mistakes give wrong data. In Fluffy each is reported, and nothing is where it is done right. Firmware keeps its cycles, and
with the caches off its speed. With them on it takes 7% more host instructions.

Done. Not covered: lines that the core reads ahead by itself.
