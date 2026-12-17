# Fluffy: Design

This document says how Fluffy is meant to be built and why. It should rarely
change. What actually got built is tracked in [AS-BUILT.md](AS-BUILT.md), and the
order of work is in [MILESTONES.md](MILESTONES.md).

## 1. Purpose

Fluffy emulates Arm Cortex-M0+, Cortex-M4 and Cortex-M33 systems so that firmware
can be tested on the bench and in CI, using the same unmodified ELF image.

Goals, in priority order when they conflict:

1. **Correct**: architecturally visible results match the Arm architecture.
2. **Cycle-accurate**: cycle counts match silicon, as defined in section 5.
3. **Fast**: as much host performance as the first two allow.
4. **Extensible**: vendor registers, peripherals and core behaviour can be added
   without changing the core library.

Non-goals: Cortex-A/R, analogue or power modelling, gate-level accuracy, and
complete models of commercial MCUs in this repository.

## 2. Supported cores

| | Cortex-M0+ | Cortex-M4 | Cortex-M33 |
|---|---|---|---|
| Architecture | Armv6-M | Armv7E-M | Armv8-M Mainline |
| MPU | optional, v6 | optional, v7 | optional, v8, per security state |
| DSP | no | yes | optional |
| FPU | no | optional, single precision | optional, single precision |
| TrustZone, SAU, IDAU | no | no | optional |
| Stack limit registers | no | no | yes |
| Coprocessor interface | no | no | optional |
| Custom instructions (CDE) | no | no | optional |
| Multiplier | 1 or 32 cycles | fixed | fixed |

Every option is set **per core instance**. Cores in one system may differ. The
MCXN947 needs this: its primary M33 has TrustZone, MPU, FPU and DSP, while its
secondary M33 has none of them.

## 3. Sources and licensing

Implementation is based only on public information:

- Armv6-M, Armv7-M and Armv8-M Architecture Reference Manuals
  (DDI 0419, DDI 0403, DDI 0553)
- Cortex-M0+, M4 and M33 Technical Reference Manuals and published errata
- Public vendor datasheets and reference manuals
- Measurements on real hardware

Arm's manuals and pseudocode are copyrighted. Contributors write original code and
cite the section they followed. Pseudocode and manual text are never pasted in.
Code is not copied from emulators with incompatible licences. QEMU is used only
as an external program to compare against.

Fluffy is licensed under Apache-2.0.

## 4. Structure

C++20, built with CMake. GCC and Clang on Linux x86-64 are the primary targets.

```
src/core/     CPU state, decoder, instruction semantics, exceptions, NVIC, SysTick,
              MPU, SAU, FPU, timing models. No OS calls.
src/system/   Bus fabric, memories, scheduler, multi-core, peripheral API
src/board/    Generic board, board description files, vendor models
src/host/     ELF loading, semihosting, GDB server, traces, reports
src/cli/      The `fluffy` command
tests/        Unit, firmware and differential tests
bench/        Host performance benchmarks
hw/           Timing probes and capture scripts for real boards
```

Dependencies point downwards only: `core` knows nothing of `system`, and neither
knows about `host`.

Rules:

- No global mutable state. Any number of systems can run in one process.
- No exceptions or heap allocation while instructions are executing.
- No undefined behaviour reachable from guest code, whatever the firmware does.
- The same image, configuration and inputs always give the same result. Host time
  never leaks into guest state unless real-time pacing is requested.

## 5. Accuracy and performance

These two goals pull against each other, so the trade-off is explicit.

### 5.1 What "cycle-accurate" means

Cycle counts match silicon for code and data in zero-wait-state memory. Flash wait
states, caches, prefetch buffers and bus arbitration belong to the vendor's chip,
so they come from the board model and are only as good as that model.

Every timing rule carries a status in AS-BUILT.md:

- **Published**: from an Arm manual or erratum
- **Measured**: confirmed on a named chip and core revision
- **Estimated**: neither of these yet

Where a manual and silicon disagree, silicon wins and the difference is recorded.
No public per-instruction cycle table for the M33 has been found, so its timing
depends on measurement.

### 5.2 Execution modes

| Mode | Time model | Intended use |
|---|---|---|
| `cycle` (default) | Cycle-accurate | Timing tests, bench comparison |
| `fast` | One cycle per instruction | Large functional CI suites |

Both modes use the same decoder and instruction semantics. The timing model is a
compile-time policy, so `fast` pays nothing for the timing code.

### 5.3 How it stays fast

- **Predecoded blocks.** Each instruction is decoded once into a compact record
  holding its handler, operands and static timing. Writes to executable memory and
  changes to the memory map invalidate affected blocks.
- **Event horizon.** The scheduler tells a core how many cycles may pass before
  anything outside it can matter, such as a timer expiry or another core's access.
  The core runs freely until then and ticks nothing in between. Timers and
  peripherals compute state on demand.
- **Detail only where visible.** Stepping by bus cycle is used only when the result
  could depend on it: contended memory, or an interrupt arriving inside a
  multi-cycle instruction.
- **Direct memory access.** RAM and flash accesses use cached host pointers along
  with their permissions and wait states. Only peripherals take the slow path.
- **Specialisation.** Core type and options are template parameters where that
  removes checks from the hot path.

A shortcut is valid only if its results are identical to the plain bus-cycle path.
That plain path is kept as a reference, and tests compare the two.

A JIT is not planned for 1.0. It would complicate exact timing, and block
predecoding comes first. The block format is kept suitable for adding one to `fast`
mode later. Performance is tracked by benchmarks from the first milestone that
executes code, and regressions are treated as bugs.

## 6. CPU core

- **State**: general registers, banked stack pointers, special registers and FPU
  registers, with Secure and Non-secure banking on the M33.
- **Decoder**: generated at compile time from one instruction table. Each entry
  lists encoding, required architecture features and handler. Encodings not
  available on the configured core fault as the architecture requires.
- **Unpredictable behaviour**: a fixed, documented choice, matched to silicon where
  measured. An optional strict mode reports it, as firmware should not rely on it.
- **Exceptions**: NVIC, priorities, tail-chaining, late arrival, lazy FPU stacking,
  lockup and fault escalation. Multi-cycle instructions are abandoned, resumed or
  restarted as the core specifies.
- **Floating point**: results and flags must be bit-exact. Host floating point is
  used only where proven identical, otherwise a software implementation is used.

## 7. Multi-core

Any system can contain several cores of any supported type. The M33 is the main
requirement, and the RP2040 provides a dual M0+ reference.

- Each core has its own registers, NVIC, SysTick, MPU, SAU and options.
- Cores have their own views of the memory map, so private and aliased regions work.
- The fabric models which ports reach which memories and how conflicts are arbitrated.
- Local and global exclusive monitors, `SEV`/`WFE` event signalling, inter-core
  interrupts, and holding or releasing a secondary core from reset are supported.
- Cores run interleaved on one host thread in a deterministic order. In `cycle`
  mode, interactions occur in exact cycle order. In `fast` mode, cores take turns in
  configurable, fixed-size slices.

CI suites gain host parallelism by running separate systems side by side, which
keeps each run repeatable.

## 8. Vendor extensions

Vendor behaviour attaches at defined points. Adding it must never require editing
`src/core`.

| Extension point | Example |
|---|---|
| Peripheral | UART, timer, GPIO, mailbox |
| Bus fabric | Striped RAM, flash accelerator, wait states, aliases |
| Core integration | Interrupt wiring, IDAU map, reset values, `VTOR` at reset |
| Implementation-defined registers | Vendor control registers in the system space |
| Coprocessor or custom instruction | NXP PowerQuad, CDE instructions |
| Single-cycle I/O port (M0+) | RP2040 SIO |

### 8.1 Writing a peripheral

A peripheral declares its registers as data: offset, width, reset value, access
type per field (read-only, write-one-to-clear, read-to-clear and so on) and security
attributes. The library handles ordinary reads and writes. Code is written only for
registers with side effects, as `on_read` and `on_write` handlers.

A peripheral receives a small context for raising interrupts, scheduling a callback
at a future cycle, acting as a bus master, connecting signals to other devices, and
logging. It never polls, so idle devices cost nothing.

### 8.2 Boards and registers from SVD

- A board is a text description listing cores, memories, peripherals and wiring.
  Changing a memory size or adding an existing peripheral needs no compilation.
- A tool turns CMSIS-SVD files into register declarations, so a vendor block starts
  as a complete stub and behaviour is added where needed. SVD files keep their own
  licences and are not committed unless that licence allows it.
- Accesses to unmodelled registers are configurable: fault, warn, or behave as
  plain storage.
- Vendor models can be linked in, or loaded as shared libraries through a versioned
  C interface, described next.

### 8.3 C interface

Vendor models and host programs in other languages use a C interface. It has the same
shape as Unicorn's, so that device models written in that style move over with a few lines
of glue. It has its own names and header. Unicorn is licensed under GPL v2, so nothing is
copied from it, and running Unicorn programs unchanged is not a goal.

The simple level is enough for most devices:

| Operation | Meaning |
|---|---|
| Map memory | Allocated by Fluffy, or owned by the host, with read, write and execute permissions |
| Map callbacks | A read function and a write function, each given an offset, a size and user data |
| Unmap and protect | Allowed during a run, from a callback |
| Add and remove hooks | Memory accesses, unmapped or forbidden accesses, instructions, and exceptions |
| Registers and memory | Read and write, without side effects or passing time |
| Start and stop | With limits in cycles, instructions and host time |

The full level adds what a pair of callbacks cannot express: interrupt lines, scheduled
events, faults, wait states, and the core, privilege and security of each access. The simple
level is built on the full one. In C++ the two are `CallbackDevice` and `Peripheral`.

Rules:

- Every structure passed in starts with its size, so that fields can be added later.
- Callbacks see the system at the exact cycle of the access, in both execution modes.
- A hook disables the fast memory path only for the addresses it covers. With no hooks, the
  cost is nil.
- Changing the map discards any cached pointers into it.
- No C++ exception crosses the interface. Every function returns an error code.

## 9. Firmware testing

The bench and CI use the same command and the same board files.

- **Results**: semihosting exit codes, or a declared pass/fail symbol or UART
  pattern, with limits in guest cycles and host time. JUnit XML output.
- **Inputs**: scripted UART and GPIO activity at exact cycles.
- **Fault injection**: bus errors, forced interrupts, bit flips, resets.
- **Analysis**: instruction trace, profile, and code coverage without instrumenting
  the firmware.
- **Debugging**: GDB remote protocol with each core shown as a thread, breakpoints,
  watchpoints and register access.
- **Bench**: UARTs exposed as host terminals, and optional real-time pacing.

## 10. Verification

1. **Unit tests** for each instruction, including flags, edge values and faults.
2. **Firmware tests** built with the Arm GNU toolchain.
3. **Differential tests** comparing random instruction streams with QEMU and with
   real boards.
4. **Path equivalence**: optimised execution against the reference path.
5. **Timing probes**: short sequences run on silicon and on Fluffy, with counts
   compared exactly.
6. **Fuzzing** of the decoder, ELF loader, board files and GDB server, with address
   and undefined-behaviour sanitizers.

CI needs no hardware. Captures from boards are committed with the chip, core
revision, clock setup and toolchain used, and CI replays them.

### 10.1 Reference hardware

| Core | Board | Notes |
|---|---|---|
| M0+ | Raspberry Pi Pico (RP2040) | Dual core, single-cycle multiplier, 8 MPU regions |
| M4 | To be chosen | Needs an FPU, the `DWT` cycle counter and SWD access |
| M33 | FRDM-MCXN947 | Dual core, primary core r0p4, `DWT` cycle counter |

Probes run from RAM. This gives zero-wait-state timing and leaves whatever is in the
board's flash untouched. The M0+ has no `DWT` cycle counter, so its probes use
SysTick.
