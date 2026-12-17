# Fluffy: As Built

What exists today, and where it differs from [DESIGN.md](DESIGN.md). Update this with
every change that affects behaviour, structure, accuracy or known gaps.

Last updated: 2026-12-18

## Status

| Milestone | State |
|---|---|
| M0 Foundations | In progress: CI has not run yet |
| M1 to M12 | Not started |

## What exists

- CMake build with GCC, Clang and sanitizer presets.
- `fluffy_core` library holding per-core configuration and its validation.
- `fluffy` command supporting `--version` and `--help`.
- Unit tests using GoogleTest.
- GitHub Actions workflow.

No instructions can be executed yet.

## Differences from the design

None.

## Decisions

| Date | Decision | Reason |
|---|---|---|
| 2026-12-18 | C++20, not C++23 | Works with compilers on current CI images |
| 2026-12-18 | `cycle` and `fast` modes share one set of semantics | Meets both accuracy and performance goals |
| 2026-12-18 | Board probes run from RAM | Zero wait states, and flash is left alone |

## Timing status

No timing rules exist yet. Once they do, each is listed here by core and instruction
class as published, measured or estimated.

## Reference hardware observations

### FRDM-MCXN947

Read over SWD with OpenOCD through the on-board MCU-Link, without halting or flashing.
Primary core, access port 0:

| Register | Value | Meaning |
|---|---|---|
| `CPUID` | `0x410FD214` | Cortex-M33 r0p4 |
| `ID_PFR1` | `0x00000210` | Security extension present |
| `ID_ISAR3` | `0x01111131` | DSP instructions present |
| `MVFR0` | `0x10110021` | Single-precision FPU |
| `MPU_TYPE` | `0x00000800` | 8 regions |
| `SAU_TYPE` | `0x00000008` | 8 regions |
| `DWT_CTRL` | `0x40000001` | 4 comparators, cycle counter present |

The secondary core, access port 1, did not answer register reads, probably because it
had not been released from reset. NXP's datasheet lists no optional features for it,
and Arm's Keil device page shows one core without MPU, FPU, TrustZone or DSP. To be
confirmed on the chip.

The installed OpenOCD 0.12.0 has no MCXN947 target file. A generic memory access
target was enough for these reads. NXP's LinkServer is installed on the development
machine at `/opt/linkserver/LinkServer` and is the first choice for loading and
running probes on this board.

### Raspberry Pi Pico

RP2040 revision B1, connected by USB in bootloader mode. Its flash contains a program
named `pcl_bench_rp2040`, which must not be overwritten. From the datasheet, section
2.4.1.2: 26 interrupts, 8 MPU regions, `VTOR`, single-cycle multiplier and
single-cycle I/O port.

### Tenstar Pro Micro nRF52840

Candidate M4 reference board. Over USB it identifies as an Adafruit Feather nRF52840
Express (`239a:8029`), which comes from its firmware and does not prove what the
hardware is. The ID registers, core revision and bootloader have not been read yet.

The board has no built-in debugger. Do not use `nrfjprog --recover` or a mass erase:
either would wipe the bootloader.

## Known gaps

- The M4 board is not yet verified, and has no debugger attached.
- QEMU is not installed on the development machine.
- The licence of any third-party test suite must be checked before use.
