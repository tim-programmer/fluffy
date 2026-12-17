# Fluffy: As Built

What exists today, and where it differs from [DESIGN.md](DESIGN.md). Update this with
every change that affects behaviour, structure, accuracy or known gaps.

Last updated: 2026-12-18

## Status

| Milestone | State |
|---|---|
| M0 Foundations | Done locally. CI has not run: nothing has been pushed yet |
| M1 System skeleton | Done locally. CI has not run |
| M2 Cortex-M0+ behaviour | Done locally. CI has not run |
| M3 Cortex-M0+ timing | Done locally. CI has not run |
| M4 to M12 | Not started |

## What exists

- CMake build with GCC, Clang and sanitizer presets.
- `fluffy_core` library holding per-core configuration and its validation.
- `fluffy run`, which exits with the firmware's exit code.
- `src/core/bus.hpp`: the contract between a bus master, such as a CPU, and the system.
- `fluffy_system` library: deterministic scheduler, event queue, per-master memory
  maps, arbitration, memory, interrupt signals, the declarative peripheral API, and
  `CallbackDevice` for devices made of a read and a write function.
- `Cpu` in `fluffy_core`: the Cortex-M0+ with NVIC, SysTick, MPU, single-cycle I/O port,
  faults and sleep modes. `fluffy run` has the MPU but no I/O port.
- `fluffy_board` library: a generic board with a UART, at MPS2 addresses.
- `fluffy_host` library: ELF loader and semihosting. Firmware can print and exit, but
  cannot open host files.
- `hw/compare`: random instruction comparison against an RP2040. `hw/timing`: 489 timing
  probes. Both run from RAM through `hw/capture.sh`, and the tests replay their captures.
- `bench`: a build target that measures speed.
- Unit tests using GoogleTest. Firmware tests need the Arm toolchain. `tests/sample_timer.hpp` is an example vendor peripheral.
- GitHub Actions workflow.

### How a cycle works

Within each cycle, events run first, then masters run privately, then bus requests are
granted. A signal raised in one cycle is seen by masters in the next. A master may run
ahead until the next event, or to the cycle after any other master's next step, because
nothing can reach it sooner.

A request granted in cycle `t` completes in `t + 1` plus wait states, and the device is
busy until then. The highest priority wins a contended device, and equal priorities
take turns. Losers compete again when the device is free.

## Differences from the design

None intended. These parts of the design are not built yet, although they belong to
the same area of code:

- Instruction fetches from plain memory take no extra time and never contend for it. This
  matches the RP2040 running from RAM on one core, but not slow flash or shared memory.
  `Cpu::Direct::None` fetches over the bus instead, which costs extra cycles.
- `cycle` and `fast` modes. There is one mode.
- Decoding is cached per instruction within 1 KB pages, not as linked blocks.
- SysTick has no external reference clock. `CLKSOURCE` always reads as one.
- Vendor registers in the private peripheral space.
- Reporting of unpredictable behaviour. Most such encodings are treated as undefined.
- The NVIC holds 32 interrupts, which is enough for the M0+ only.
- Striped memory, exclusive monitors and peripherals acting as bus masters.
- Choosing what happens on access to an unmodelled register. It always faults.
- The event queue can allocate if more events are pending than ever before.

## Decisions

| Date | Decision | Reason |
|---|---|---|
| 2026-12-18 | C++20, not C++23 | Works with compilers on current CI images |
| 2026-12-18 | `cycle` and `fast` modes share one set of semantics | Meets both accuracy and performance goals |
| 2026-12-18 | Masters return requests instead of calling the bus | Lets requests from the same cycle be arbitrated fairly |
| 2026-12-18 | C interface shaped like Unicorn's, with its own names | Existing device models are easy to move over, with no licence conflict |
| 2026-12-18 | Board probes run from RAM | Zero wait states, and flash is left alone |

## Timing status

Each rule is listed here as published, measured or estimated.

| Area | Rule | Status |
|---|---|---|
| Bus | An access to unmapped memory takes 2 cycles | Measured on the RP2040 |
| Cortex-M0+ | Instructions, from RAM with no wait states | Measured |
| Cortex-M0+ | Faults, including MPU, bus, alignment and stacking faults | Measured |
| Cortex-M0+ | SysTick, and interrupts raised by SysTick or by software | Measured |
| Cortex-M0+ | Late arrival, preemption, tail-chaining and abandoned returns | Measured |
| Cortex-M0+ | `WFI`, `WFE` and `SLEEPONEXIT` | Measured |
| Cortex-M0+ | Single-cycle I/O port | Measured |
| Cortex-M0+ | Interrupts from devices: 15 cycles to the handler's first instruction | Published |
| Cortex-M0+ | The slow multiplier (32 cycles) | Published. Interrupts wait for it: estimated |
| Cortex-M0+ | NMI, faults while restoring registers, and three or more exceptions at once | Estimated |
| Cortex-M0+ | Interrupts during accesses with wait states | Estimated |

### How Cortex-M0+ interrupts are timed

- A pending exception is ready 2 cycles after SysTick reaches zero, or 3 after a store or an
  input raises it. The core then acts at once. Instructions that cannot finish in time are
  abandoned and run again after the handler, so latency does not depend on the code.
- Entry stores 8 words, chooses the vector, then refills. A more urgent exception can take
  over until the vector has been fetched.
- A return can be abandoned for a tail-chain until the registers have been restored.
- With `SLEEPONEXIT` the core sleeps with the registers still stacked.
- Writes to SysTick take effect a cycle after other system registers.

The constants are at the top of `src/core/cpu.cpp`.

## Verification against hardware

`hw/compare` runs random sequences on an RP2040 and on Fluffy, hashing all registers,
flags, fault addresses, memory and cycle counts. Each sequence ends in an `SVC`, a fault or
a SysTick interrupt in a random cycle. Eight seeds agree exactly, which is 131,072
sequences. Seeds 1 to 3 are replayed by the tests.

`hw/timing` runs directed probes. All 489 agree exactly, and all are replayed by the tests.

Both replays use `Cpu::Direct::Code` and `CodeAndData`, which must give the same results.
Changing either program means capturing again with `hw/capture.sh`. A program that hangs is
stopped by the watchdog, which returns the board to its USB bootloader.

Found this way:

- When an `SVC` escalates to HardFault, the stacked address is that of the next instruction.
- A handler can change `CONTROL.nPRIV`, but not `CONTROL.SPSEL`.
- A fault while stacking does not stop the entry. HardFault runs first, and the original
  exception stays pending.

Not compared with hardware: the RP2040's second core, device interrupts, and `SEVONPEND`.

## Performance

`cmake --build --preset gcc --target bench` runs about 150 million instructions per second
on the development machine. Link-time optimisation accounts for about 40% of that.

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
named `pcl_bench_rp2040`, which must not be overwritten. `CPUID` reads `0x410CC601`
(r0p1), `CCR` `0x208` and `MPU_TYPE` `0x800`. Results left in RAM survive a return to the
bootloader, so tests need no debugger. From the datasheet, section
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
