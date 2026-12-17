# Fluffy

A cycle-accurate emulator for Arm Cortex-M0+, Cortex-M4 and Cortex-M33 systems,
including multi-core ones. It is built for testing firmware on the bench and in CI.

**Status:** early development. Fluffy runs Cortex-M0+ firmware on a generic board, with
cycle timing measured against an RP2040. See [AS-BUILT.md](docs/AS-BUILT.md) for what exists today.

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

Other presets: `clang`, and `sanitize` for address and undefined-behaviour checks.

Firmware tests also need the Arm GNU toolchain, and are skipped without it.

## Running firmware

```sh
build/gcc/fluffy run --max-cycles 100000000 firmware.elf
```

Flash is at `0x00000000` and RAM at `0x20000000`, 4 MB each, with a UART at `0x40004000`.
Output can use the UART or semihosting. The command exits with the firmware's exit code, or
124 if it reaches the cycle limit. `tests/firmware` has examples.

## Documents

- [Design](docs/DESIGN.md): how it is designed, and why
- [Milestones](docs/MILESTONES.md): the order of work
- [As built](docs/AS-BUILT.md): current state, decisions and measurements

## Licence

[Apache-2.0](LICENSE.md). Arm and Cortex are trademarks of Arm Limited. This project is
not affiliated with or endorsed by Arm.
