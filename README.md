# Fluffy

A cycle-accurate emulator for Arm Cortex-M0+, Cortex-M4 and Cortex-M33 and for 32-bit RISC-V
systems, including multi-core ones. It is built for testing firmware on the bench and in CI.

The [1.1 user guide](docs/USER-GUIDE.md) covers installation, FreeRTOS examples,
debugging and the C and model interfaces. See [performance](docs/PERFORMANCE.md)
for reproducible measurements and [as-built status](docs/AS-BUILT.md) for
hardware comparisons, release checks and known timing gaps. The
[release notes](docs/RELEASE-NOTES.md) say what is new.

Fluffy includes experimental [Cortex-M7 support](hw/stm32h723/README.md).
Use `--core cortex-m7` for generic firmware. With samples buffered in DTCM
and both caches off, 191 of 192 timing probes match the STM32H723, the
last to within a cycle, and a mixed benchmark takes the board's cycles to
within 0.001%. With code and data in AXI SRAM and both caches on it is
within [0.5%](docs/AS-BUILT.md#exit-of-m18).

The [ESP32-C6](boards/esp32c6.toml)'s two RISC-V CPUs run the same probe
firmware [as the chip](hw/esp32c6/README.md).

## Aims

- Run unmodified firmware images, with cycle counts checked against real chips
- M4 and M33 extensions: DSP, FPU, TrustZone, coprocessors and custom instructions
- Several cores per system, each with its own options
- Vendor registers and peripherals added without changing the core
- A faster functional mode for large test suites

## Building

Needs CMake 3.25 or newer, Ninja, GoogleTest, and a C++20 compiler.

```sh
cmake --preset gcc
cmake --build --preset gcc
ctest --preset gcc
```

Other presets: `clang`, `sanitize` for address and undefined-behaviour checks, and `interpreter` without
dynamic translation.

Firmware tests also need the Arm GNU toolchain, and are skipped without it.

## Running firmware

```sh
build/gcc/fluffy run --max-cycles 100000000 firmware.elf
```

Flash is at `0x00000000` and RAM at `0x20000000`, 4 MB each, with a UART at `0x40004000`.
Output can use the UART or semihosting. The command exits with the firmware's exit code, or
124 if it reaches the cycle limit. `tests/firmware` has examples.

`--cores 2` adds a second core, which waits until the first starts it through `CoreControl`
at `0x4001F000`. `tests/firmware/cores.c` shows how. Several cores run cycle for cycle, which
is slow; `--slice 1000` lets them take turns in slices of 1,000 cycles instead, about five
times faster and still the same on every run, but no longer exact between the cores.

`--core cortex-m4` makes the cores Cortex-M4s with the FPU. Build firmware with
`-mcpu=cortex-m4 -mfloat-abi=hard -mfpu=fpv4-sp-d16`, or `-mfloat-abi=soft` to leave the FPU
alone. Hard-float firmware must enable the FPU in `CPACR` first, as
`tests/firmware/common/startup.S` does.

For Cortex-M7 with single and double precision, build with
`-mcpu=cortex-m7 -mthumb -mfloat-abi=hard -mfpu=fpv5-d16`. The same CPACR
setup applies. Run the resulting ELF with `build/gcc/fluffy run --core cortex-m7 firmware.elf`.

```sh
build/gcc/fluffy run --gdb 3333 firmware.elf
arm-none-eabi-gdb firmware.elf -ex 'target remote localhost:3333'
```

GDB shows each core as a thread. A board with RV32 harts needs a RISC-V GDB. [AS-BUILT.md](docs/AS-BUILT.md) lists what it can do.

## Firmware suites

Run the [example suite](examples/firmware-tests) after building with the Arm GNU toolchain. There is
[one for RV32](examples/firmware-tests-riscv) too.

```sh
build/gcc/fluffy test build/gcc/tests/suite.toml --junit results.xml
```

[Testing firmware](docs/TESTING.md) covers scripted inputs, fault injection, pass and
fail conditions, trace, profiling, coverage, host terminals and real-time pacing.

## Boards and vendor peripherals

```sh
build/gcc/fluffy run --board boards/generic.toml firmware.elf
build/gcc/fluffy svd vendor.svd UART0 -o uart0.h
```

A board file lists cores, memories and peripherals. A vendor peripheral starts from its SVD
file, and a model library gives it behaviour. See [BOARDS.md](docs/BOARDS.md) and
[examples/vendor-timer](examples/vendor-timer).

## C interface

`libfluffy.so` and [include/fluffy/fluffy.h](include/fluffy/fluffy.h) let a program map
memory and device callbacks, hook instructions, accesses, problems and exceptions, change the
map during a run, and run with limits on cycles, instructions, wall-clock time or an address.
A Cortex-M33 described through it can have TrustZone with an IDAU, and coprocessors and
custom instructions that are C functions (`fluffy_coprocessor_attach`).
Version 3 adds hooks for reset requests, lockup and the cause of each fault, access hooks
and reads for the system registers, the PC of the instruction behind each access, bus errors
from device callbacks, cores that differ from one another and their options without a board
file, memory wait states, and multi-core runs in slices of cycles (`core_slice_cycles`).
Its shape follows Unicorn's, so device models written for it move over easily.
[tests/c_api_test.c](tests/c_api_test.c) uses all of it for Arm cores, and
[tests/c_api_riscv_test.c](tests/c_api_riscv_test.c) what there is for an RV32 hart, with its
registers, CSRs and a hook for its traps.

The C interface is also a static library, `fluffy::c_static`. Brought in as a subproject,
Fluffy builds only its libraries: its tests and the `fluffy` program are built only when it is
the top-level project. `FLUFFY_BUILD_MODELS=OFF` leaves out loading model libraries. It builds
on Windows with MinGW-w64, without the `fluffy` program and its GDB server.

## Documents

- [Design](docs/DESIGN.md): how it is designed, and why
- [Release notes](docs/RELEASE-NOTES.md): what each release adds and changes
- [Milestones](docs/MILESTONES.md): the order of work
- [As built](docs/AS-BUILT.md): current state, decisions and measurements
- [Boards](docs/BOARDS.md): board files, SVD files and vendor models

## Licence

[Apache-2.0](LICENSE.md). Arm and Cortex are trademarks of Arm Limited. This project is
not affiliated with or endorsed by Arm.
