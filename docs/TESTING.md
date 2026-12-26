# Firmware tests

Use the same suite and board on a developer machine and in CI. The example needs
the Arm GNU toolchain. It runs entirely on Fluffy.

```sh
cmake --preset gcc
cmake --build --preset gcc --target fluffy firmware_bench_test
cd build/gcc/tests
../fluffy test suite.toml --junit results.xml
```

CTest runs this command as `firmware_suite`. The [example](../examples/firmware-tests)
uses one ELF for seven cases. It checks a serial handshake, a switch, an interrupt
waking a sleeping core, a RAM bit flip, a bus fault, RAM retention across reset and
a nonzero exit. The input pins select the scenario at boot.

## RV32 suites

Suites run on boards with an RV32 hart too. The [RV32 example](../examples/firmware-tests-riscv)
has the same seven kinds of case for a generic hart, with its startup code in `start.S`. The
firmware tests build it with any RISC-V GCC that CMake finds, and CTest runs it as
`riscv_suite`. By hand, from the example's directory:

```sh
riscv64-unknown-elf-gcc -march=rv32imc_zicsr -mabi=ilp32 -Os -g -ffreestanding -nostdlib \
  -nostartfiles -Wl,-N -Wl,-Ttext=0x80000000 -Wl,--defsym,stack_top=0x80100000 \
  start.S firmware.c -o riscv_bench_test.elf
fluffy test suite.toml
```

`riscv_esp32c6_suite` runs [another suite](../tests/firmware/riscv/esp32c6_suite.toml) on
[boards/esp32c6.toml](../boards/esp32c6.toml), with interrupts from its UART0 and through its
interrupt matrix.

A failure on an RV32 hart says where the hart was and what its last trap was, such as
`guest cycle limit (generic at pc 0x80000172, last trap cause 2 at 0x80000166 value
0x00000000)`. A trap that the firmware handles is not a failure.

## Cortex-M7 reference tests

With Arm GCC and QEMU installed, build the complete preset and run
`ctest --preset gcc -R 'Stm32h723|compare_m7_'`. The AN500 comparisons use
twenty seeds, including ten with FPv5 double precision. The STM32H723 tests
use saved hardware measurements and require no attached device.

For strict comparisons with the [WeAct board](../hw/stm32h723/README.md),
run `hw/stm32h723/check.sh --serial SERIAL`. Use `--local` for offline replay.
These checks require arm-none-eabi-gdb and libusb development files. The
timing runs buffer results in DTCM. The additional shared-AXI contention
experiments are tracked separately in [AS-BUILT](AS-BUILT.md#hardware-comparison).

## Writing a suite

Suite files use the same TOML subset as [boards](BOARDS.md). Board and ELF paths
are relative to the suite file. Report paths are relative to the working directory.
Each test starts with a new board at cycle zero. Test names must be unique.

```toml
name = "Serial"
board = "board.toml"
firmware = "bench_test.elf"
max-cycles = 100000
timeout-ms = 5000

[[test]]
name = "accept"
pass-uart = "OK\n"
fail-uart = "FAIL"
events = [{ at = 20000, action = "uart", text = "y" }]

[[test]]
name = "reject"
pass-uart = "FAIL"
fail-uart = "OK\n"
events = [{ at = 20000, action = "uart", text = "n" }]
```

Omit `board` to use the generic single-core M0+ board. The suite name defaults to
the filename stem. Each test may override `firmware`, `max-cycles` and `timeout-ms`.
The defaults are 100 million guest cycles and 10 seconds of host execution time.
Both limits must be positive. Host time includes pacing and trace generation during
execution. Fluffy checks the clock between runs of at most 16,384 guest cycles.
It cannot interrupt a blocked host callback.

Choose one pass condition per test.

| Key | Meaning |
|---|---|
| `exit` | Match the full unsigned semihosting exit code. Defaults to zero. |
| `pass-symbol` | Stop before a core executes the named ELF code symbol. Keep the ELF symbol table. |
| `pass-uart` | Stop on a literal substring of transmitted bytes. Set `uart` to select a device, default `uart0`. |

With `fail-on-stale-data = true` a test also fails if firmware on a Cortex-M7 does not maintain its caches around
DMA or code that it writes. See [stale data](AS-BUILT.md#stale-data). Without it that only gives warnings in the test's output.

Optional `fail-symbol` and `fail-uart` stop the test on failure. The first condition
reached wins, with failure first on a simultaneous match. An exit before a required
UART or symbol match fails. A timeout, lockup or sleep with nothing to wake the
system also fails. Subsequent cases still run. The command returns 0 for success,
1 for failed cases, 2 for invalid command syntax and 125 for a suite or report error.

## Inputs and faults

Each entry in `events` has an absolute guest cycle `at` and an `action`. Cycle zero
sets initial conditions after ELF loading. Later events run before the cores at
that cycle, in file order for ties. The cycle limit is exclusive.

| Action | Fields and effects |
|---|---|
| `uart` | Queue `text` on `device` (default `uart0`). Reception takes ten bit times per byte once enabled. |
| `gpio` | Drive the input register of `device` (default `gpio0`) with `value`. Optional `mask` selects the bits to change. |
| `irq` | Pend external interrupt `irq` on `core` (default 0). NVIC enables, priorities and masks still apply. For RV32, see below. |
| `flip` | XOR the byte at memory `address` with `mask` (1 through 255). Uses the first core's memory map. |
| `bus-error` | Deny reads, writes and fetches for all cores at the mapped `address` for `size` bytes (default 4). Both must be word aligned. This changes the map for the rest of the test, including across resets. Other aliases keep their permissions. |
| `reset` | Reset cores and peripherals, retaining memory and future events. Firmware startup may clear RAM. |

On an RV32 board `irq` is a bit of `mip`, 0 to 31, such as 11 for the external interrupt. With an
ESP32-C6's interrupt matrix it is one of the matrix's sources, 0 to 76, instead. `level = true`
raises it, and it stays high, also across resets, until an event with `level = false`. On a board
with the matrix, `level` can be left out for a pulse of one cycle, which an edge-triggered line
latches and a level-triggered line can miss. An interrupt that the board file gives to a
peripheral is an error, as the peripheral drives it.

## Reports

```sh
../fluffy test suite.toml --junit results.xml --trace trace.csv \
  --coverage coverage.csv --profile profile.csv
```

All reports are optional. JUnit includes elapsed host seconds, failures and up to
64 KiB of combined UART and semihosting output per case. Binary output outside
printable ASCII is shown as hex escapes, except tabs and newlines.

CSV files identify the test and core. The trace records the PC and core cycle at
instruction dispatch before pipeline overlap. A restarted instruction can appear
again. On an RV32 hart each instruction appears once, also if it traps. Coverage counts visits to each executed PC. The profile groups instruction
counts by sized ELF function, with `<unknown>` for unattributed addresses. Stripped
images still support trace and address coverage. These reports require no changes
to firmware. A long trace can consume substantial disk space.

## Interactive bench

From the same build directory, start the UART example with a paced clock.

```sh
../fluffy run --board board.toml --terminal uart0 --hz 1000000 bench_test.elf
```

Open the printed pseudo-terminal path in a serial terminal, for example
`picocom /dev/pts/5` with the actual path. Send `y` to receive `OK`. Output also
goes to standard output. The terminal is raw and bidirectional. Read it regularly
to avoid filling the host buffer. Live input depends on host timing. Use scripted
events for reproducible runs.

`--hz` on `run` or `test` sets a target in guest cycles per host second. Fluffy waits
when ahead and runs without sleeping when behind. The guest clock never skips
cycles to catch up. `run --timeout-ms N` returns 124 on host timeout, as does
`--max-cycles` on its guest limit. Pacing, host timeouts and the terminal cannot be
combined with `--gdb`.

## Local randomized tests

Use Clang with libFuzzer, Ninja, CMake and arm-none-eabi-gcc. From the repository root run

```sh
cmake --preset fuzz
cmake --build --preset fuzz --parallel 6
tests/fuzz/run.sh build/fuzz 600
```

The runner starts the decoder, ELF loader, board reader and in-memory GDB session in
parallel. The limit is 600 seconds **per target**. Each writes a separate
`build/fuzz/tests/fuzz/<name>/run.log` and retains its corpus for the next run.
The command fails if any child fails. Check for four completion summaries.
To repeat just one target, append its name, for example `board`. Save the
previous log first. The release check uses ASan and UBSan with recovery off.
The board reader only parses configuration, the ELF loader does not execute its
input and the debugger uses an in-process transport without a listening socket.
