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

## M13: nRF52840 register model

A full model of the nRF52840's on-chip peripheral registers, built from Nordic's SVD
file with Fluffy's SVD import and checked against the product specification
(`~/Documents/IC data/Nordic/nRF52840_PS_v1.11.pdf`). It tests how well Fluffy supports
a whole vendor device, and serves as the reference example of adding one.

**Exit:** a worked example shows a complete device's registers integrated through the
SVD import, and firmware for the nRF52840 that uses them runs on Fluffy.
