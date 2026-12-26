# Fluffy 1.1 user guide

Fluffy runs Arm Cortex-M0+, Cortex-M4 and Cortex-M33 firmware and 32-bit RISC-V firmware on a host CPU.
Cortex-M7 support is experimental. The [release notes](RELEASE-NOTES.md) say what is new. Start with an ELF file built for the
memory map of the board you select.

## Install on Linux

Extract the matching archive and use its top-level directory as the prefix.
From inside that directory run

```sh
export prefix="$PWD"
export PATH="$prefix/bin:$PATH"
fluffy --version
```

For a local build from the repository, use GCC with C++20 support, CMake 3.25+
and Ninja. This build needs no target compiler or network downloads.

```sh
cmake --preset release
cmake --build --preset release --parallel 4
export prefix="$PWD/build/install"
cmake --install build/release --prefix "$prefix"
export PATH="$prefix/bin:$PATH"
(cd build/release && cpack)
```

CPack writes TGZ and ZIP archives and SHA-256 files in build/release.
Use a compatible host C++ runtime. Build from source on older Linux distributions
if the dynamic loader reports a missing GLIBCXX version. The Windows build
supports the libraries with MinGW-w64. The CLI uses POSIX
sockets.

On x86-64, Fluffy translates Cortex-M0+, M4, M33 and RV32 code to the host's own, for speed. The
results and cycles are the same as without. It needs a host that lets a program make memory
executable, and interprets where it may not. To leave the translator out, configure with
`-DFLUFFY_DBT=OFF`. Other hosts, and the Cortex-M7, always use the interpreter.

## Run the FreeRTOS demonstrations

You need arm-none-eabi-gcc with newlib and binutils, and a local copy of
FreeRTOS-Kernel V11.3.3. The kernel and compiled firmware are excluded from
the archives. A default GCC test build checks out the pinned kernel under
`build/gcc/_deps/freertos_kernel-src`. Use paths without spaces for the firmware tools.

```sh
share="$prefix/share/fluffy"
kernel="$PWD/build/gcc/_deps/freertos_kernel-src"
"$share/examples/freertos/build.sh" "$kernel" "$PWD/demo"
fluffy test demo/suite.toml --junit demo/results.xml
fluffy run --stats --board demo/mcxn947.toml demo/freertos_tz_mcxn947.elf
```

Both cases should print PASS. The first runs a Secure kernel. Tasks exchange
messages, process interrupts and preserve floating-point registers across
switches. The second runs the kernel in Non-secure state and adds three tasks
with separate Secure contexts. Check for 60 Secure calls and a final `ok`.
The emulated MCXN947 runs both cases without attached hardware.

## Run and debug your own firmware

```sh
fluffy run --core cortex-m4 --stats --max-cycles 10000000 firmware.elf
fluffy run --board my-board.toml --gdb 3333 firmware.elf
```

The first command selects the generic board, with flash at 0, RAM at
0x20000000 and a UART at 0x40004000. The default core is Cortex-M0+.
Use `--core cortex-m33` for an M33 on this map. The second command uses a
[board file](BOARDS.md) and waits for GDB. In another terminal start
`arm-none-eabi-gdb firmware.elf`, then use `target remote localhost:3333`,
`info threads`, `break main` and `continue`. Each core appears as a thread.
For a board with an RV32 hart, use a RISC-V GDB such as `riscv32-esp-elf-gdb`.

For Cortex-M7, use `--core cortex-m7` or select `cortex-m7` in the board
file. Compile FPv5-D16 code with
`-mcpu=cortex-m7 -mthumb -mfloat-abi=hard -mfpu=fpv5-d16` and enable the FPU in CPACR before using it. The
[STM32H723 measurements](AS-BUILT.md#hardware-comparison) cover code and data in
RAM and flash, with the [caches](AS-BUILT.md#cortex-m7-caches) off and on. The H723 board file omits vendor peripherals.

A firmware exit returns its exit code. Exit 124 indicates a cycle limit.
For a fault at startup check the vector table, initial stack pointer, Thumb
reset address and the ELF load addresses against the board map. Only use
trusted board files and models. Model libraries execute native host code.

For timing checks use the default cycle scheduler. With `--cores 2` the
generic board holds core 1 in reset until released by firmware. Use
`--slice 1000` when deterministic scheduling in larger windows is acceptable.
It changes inter-core timing. See [accuracy limits](AS-BUILT.md) and
[benchmarks](PERFORMANCE.md).

## Automate tests

Run `fluffy test demo/suite.toml --coverage hits.csv --profile functions.csv`.
Add `--trace instructions.csv` for one row per instruction. Allow enough disk
space for long runs. [Writing suites](TESTING.md) covers scripts, assertions,
timeouts and CI reports.

## Embed Fluffy or build an extension

Pass `-DCMAKE_PREFIX_PATH="$prefix"` to a CMake project using

```cmake
project(controller LANGUAGES C CXX)
find_package(fluffy 1 CONFIG REQUIRED)
add_executable(controller main.c)
target_link_libraries(controller PRIVATE fluffy::c)
```

Include `<fluffy/fluffy.h>`. Zero-initialize options, set their size, call
`fluffy_open`, load memory, reset, run with a limit, and call `fluffy_close`.
For a static link select `fluffy::c_static` and enable the C++ linker as above.
The target supplies FLUFFY_STATIC and the native loader dependency.

The supported 1.x extension boundary consists of the installed C headers
fluffy.h, model.h and coprocessor.h. Existing symbols, enum values, calling
conventions and structure prefixes stay compatible within that major series.
New fields go at the end. A breaking change requires a new library major.
Internal C++ classes have no ABI guarantee.

The shared library has SONAME libfluffy.so.1. The CLI version names the
release. `fluffy_version()` returns C feature level 5, which includes
`FLUFFY_CORTEX_M7` (level 4) and `fluffy_set_timer`, `fluffy_cycles`, `fluffy_sysreg_write`, `fluffy_mmio_wait` and
`fluffy_on_unmodelled_system_register` (level 5). RV32 harts are in level 5 too: `FLUFFY_RISCV32` with
`fluffy_options.riscv`, `FLUFFY_REG_X0`, `FLUFFY_REG_CSR`, `fluffy_hook_trap`,
`fluffy_stack_bounds`, `fluffy_hook_stack` and `fluffy_set_reset_pc`. So are `fluffy_hook_stale_data`, `fluffy_note_dma` and `fluffy_dma_request`. Model hosts advertise level 2. A model exports
`fluffy_model_create`, checks host version
and size before using optional callbacks and returns FLUFFY_MODEL_ERROR_VERSION
when required features are missing. See the installed examples/vendor-timer
and examples/vendor-coprocessor directories. To build the timer run

```sh
cmake -S "$share/examples/vendor-timer" -B ticker \
  -DFLUFFY_INCLUDE="$prefix/include" -DFLUFFY_PROGRAM="$prefix/bin/fluffy"
cmake --build ticker
```
