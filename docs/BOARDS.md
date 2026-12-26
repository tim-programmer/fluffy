# Boards, SVD files and vendor models

A board is described in a text file, so that its cores, memories and peripherals can
change without building Fluffy again. Vendor peripherals start from their SVD file, and get
behaviour from a model library that Fluffy loads.

```sh
build/gcc/fluffy run --board boards/generic.toml firmware.elf
```

[boards/generic.toml](../boards/generic.toml) describes the board `fluffy run` uses without
`--board`. [examples/vendor-timer](../examples/vendor-timer) adds a vendor peripheral to it.

## Board files

Board files use [TOML](https://toml.io), except for floating-point numbers and dates.
Integers may be hexadecimal (`0x4000_0000`), octal or binary, with `_` between digits.
Dotted keys are limited to 64 components. Unknown keys are errors, which are reported with their line number.

```toml
name = "my board"
unmapped = "fault"     # Or "warn": unmapped accesses read zero and print a warning.
unmodelled = "fault"   # Default for peripherals: "fault", "warn" or "storage".

[core]
type = "cortex-m0plus" # Or "cortex-m4", "cortex-m7" or "cortex-m33".
count = 1              # 1 to 8. Only core 0 runs until a core-control peripheral starts the others.
mpu = true
irqs = 32
vector-table = 0x0000_0000

[[memory]]
name = "flash"
base = 0x0000_0000
size = 0x10_0000
writable = false       # Firmware cannot write it; the loader and debugger can.
fill = 0xFF            # Value of every byte at start.
wait-states = 1
access = "rx"          # Permissions: letters from "rwx". Other accesses fault.

[[memory]]
name = "ram"
base = 0x2000_0000
size = 0x4_0000
banks = 4              # Striped by word address, each bank with its own arbiter.

[[peripheral]]
name = "uart0"
type = "uart"
base = 0x4000_4000
irqs = [0, 1]          # Interrupt lines for the peripheral's outputs, in order.
cores = [0]            # Cores whose interrupt lines they drive. Default [0].
```

Cores of different kinds are `[[core]]` tables instead of `[core]`, each with its own keys
and `count`. Cores are numbered in the order of the tables, and core 0 is the first
table's first. The MCXN947's two Cortex-M33s differ this way:

```toml
[[core]]
type = "cortex-m33"
fpu = true
trustzone = true

[[core]]
type = "cortex-m33"    # CPU1: no MPU, FPU, DSP extension or Security extension.
```

A `[[memory]]` may also have `aliases`, a list of further addresses where the same memory
appears, as the nRF52840's RAM does at `0x0080_0000` for instruction fetches.

The other `[core]` keys are `fpu` (the Cortex-M4's FPv4-SP; the M0+ has none), `dsp`, `trustzone`, `slow-multiplier`, `unprivileged`,
`vtor`, `io-port-base` and `io-port-size`, and for the Cortex-M4 `priority-bits` (3 to 8,
default 4) and `bitband` (default false), which adds the bit-band aliases at `0x22000000`
and `0x42000000`. The M4 and M7 always have `dsp`. Memories and peripherals may not overlap, and
names must be unique. Only those that no core sees both of may share addresses: see
[Several cores](#several-cores).

The experimental Cortex-M7 accepts up to 240 external interrupts, with
3 to 8 priority bits (default 4), an optional Armv7-M MPU with `mpu-regions` of 8, the default, or 16, and an optional
FPv5-D16 FPU with single and double precision. Bit-banding and TrustZone are unavailable.
`instruction-cache` and `data-cache` give the sizes of its caches in bytes: 4, 8, 16, 32 or 64 KB, or 0, the default, for none.
Firmware can then find them, turn them on and maintain them. They change the cycles of code and data in AXI SRAM, at `0x24000000`, and in flash, only. The
program never gets stale data, but Fluffy [reports](AS-BUILT.md#stale-data) firmware that could get it on the chip. `flash-wait-states`, 0 to 15, times what the core reads from flash at `0x08000000`, as
[measured](AS-BUILT.md#flash-wait-states) on an STM32H723. Without it, as by default, flash takes no time of its own. Do not give that memory `wait-states` as well.
`bus-divider = 2` is for firmware that runs the core at twice the clock of the AXI bus, as an STM32H723 has to above 275 MHz. The default is 1. Fluffy does not find this out from the clock registers. It is less exact
than 1, see [other clocks](AS-BUILT.md#other-clocks). See [the Cortex-M7's caches](AS-BUILT.md#cortex-m7-caches).
The [STM32H723 probe](../hw/stm32h723/README.md) uses a RAM-only board.

A Cortex-M33 may also have `coprocessors`, the numbers from 0 to 7 its coprocessor interface
has, and `custom-instructions`, the numbers whose instructions are custom instructions
(CDE) instead. `CPACR` and `NSACR` keep the bits of these alone. A number with nothing
attached to it is present but not modelled: its instructions are UNDEFINSTR UsageFaults.

With `trustzone`, `[[idau]]` tables describe the implementation-defined attribution unit,
which marks memory as `secure`, `non-secure`, `non-secure-callable` or `exempt`. A `region`
number makes `TT` report it. Memory no region covers is left to the SAU, as if the IDAU
marked it Non-secure. `0xE0000000` to `0xEFFFFFFF` is always exempt.

```toml
[[idau]]
base = 0x1000_0000
size = 0x1000_0000
security = "secure"
region = 1
```

[hw/mcxn947/board.toml](../hw/mcxn947/board.toml) has the MCXN947's. The IDAU belongs to the
cores with `trustzone`.

### RV32 harts

A `[core]` with `type = "riscv32"` gives the board an RV32 hart, in place of
Arm cores. It has 32 interrupt lines, bits of `mip`, which peripherals' `irqs` drive. On a
board with an `esp32c6-intmtx`, core 0's are that matrix's sources instead, 0 to 76.
Core-control peripherals and Arm keys are errors.

```toml
[core]
type = "riscv32"
profile = "generic"    # Or "esp32-c6-hp" or "esp32-c6-lp", the ESP32-C6's two CPUs, whose extensions are fixed.
extensions = ["m", "c", "zicsr", "zifencei"]  # Generic only: "m", "a", "c", "xfluffy". Default m and c.
boot = "reset-pc"      # Or "elf-entry" (the default): start at the ELF's entry address.
reset-pc = 0x8000_0000 # Only with boot = "reset-pc".
```

`zicsr` and `zifencei` may be listed, but are always there. `xfluffy` is a sample of a vendor
extension, with one instruction that rotates: see `src/core/riscv/vendor.hpp`. A generic hart runs in machine
mode only, and traps on misaligned accesses. [boards/riscv32.toml](../boards/riscv32.toml) is
a generic hart with RAM and a UART, and [boards/esp32c6.toml](../boards/esp32c6.toml) the
ESP32-C6's two CPUs, SRAM, interrupt controller, CLINT, system timer, UART0 and clock registers, with
what controls its low-power core and that core's UART. `fluffy run --board` loads a RISC-V ELF on either. Firmware can print
and exit through RISC-V semihosting. `--gdb` works with a RISC-V GDB. The C interface opens
either file, but loads no ELF, so with `boot = "elf-entry"` the caller gives the entry address to
`fluffy_set_reset_pc`. [Suites](TESTING.md#rv32-suites) and `--terminal` work on either too.

A board can have up to 8 harts, from `count` or from `[[core]]` tables, but not together with Arm
cores. `mhartid` is the core's number. Unlike Arm cores, they all start at once, except those with
`held`. Two keys are for harts after the first:

```toml
[[core]]
type = "riscv32"
profile = "esp32-c6-hp"

[[core]]
type = "riscv32"
extensions = ["m", "a", "c"]
boot = "reset-pc"      # With "elf-entry", it would start where the first does.
reset-pc = 0x5000_0000
clock-divider = 4      # Each of its cycles takes four of the first hart's. Default 1.
held = true            # Kept in reset until something releases it. Default false.
```

A held hart is released by a peripheral, as `esp32c6-pmu` does for the ESP32-C6's low-power core, or by a
host, with `fluffy_core_set_reset`.

A hart's `mhartid` is its place in the list, from 0, but `esp32-c6-lp` always has 1, as on the chip. On a board
with more than one hart, `LR.W` keeps the others from the memory, or its bank, until `SC.W`.

### Several cores

Memories and peripherals are in every core's map, at the same speed for all, unless they have
these keys:

```toml
[[memory]]
name = "lp-ram"
base = 0x5000_0000
size = 0x4000
core-wait-states = [6, 0]  # For each core, in place of wait-states. In that core's own cycles.
                           # The memory is busy for others for no longer than wait-states.

[[memory]]
name = "private"
base = 0x1000_0000
size = 0x1000
visible-to = [1]           # The cores that have it in their map. Default all.
```

For a peripheral, `core-wait-states` is for reads and `core-write-wait-states` for writes, which are
as reads if the peripheral has neither that nor `write-wait-states`. Its `cores` are still those whose
interrupt lines it drives, whether or not they see its registers.

### Peripheral types

| Type | What it is | Keys of its own |
|---|---|---|
| `uart` | CMSDK UART. Outputs: receive, transmit | |
| `gpio` | 32 read-only inputs at offset 0 and 32 read-write outputs at offset 4. Both reset to zero. [Test events](TESTING.md) drive the inputs. | |
| `core-control` | Starts, stops and interrupts cores. See `src/board/core_control.hpp` | `irqs` must hold one line, raised on whichever core is signalled |
| `mcxn-cpu-control` | The part of NXP's MCXN94x SYSCON that starts the second core: `CPUCTRL`, `CPBOOT` and `CPUSTAT`. See `src/board/mcxn_cpu_control.hpp` | Needs a board with two cores |
| `esp32c6-intmtx` | The ESP32-C6's interrupt matrix. See `src/board/esp32c6_interrupts.hpp` for this and the next two | Needs an `esp32-c6-hp` hart and an `esp32c6-intpri` |
| `esp32c6-intpri` | Its interrupt controller, INTPRI. Outputs: the four software interrupts, sources 22 to 25 | Needs an `esp32c6-intmtx` |
| `esp32c6-plic` | The block at `0x20001000` that ESP-IDF calls the PLIC | Needs the other two |
| `esp32c6-clint` | The ESP32-C6 CPU's own software and timer interrupts. They reach the hart directly, so it takes no `irqs`. See `src/board/esp32c6_clint.hpp` | Needs an `esp32c6-intmtx` and an `esp32c6-intpri` |
| `esp32c6-systimer` | The ESP32-C6's system timer. Outputs: its three alarms, sources 57 to 59. See `src/board/esp32c6_systimer.hpp` | |
| `esp32c6-uart` | The ESP32-C6's UART0. Output: its interrupt, source 43. See `src/board/esp32c6_uart.hpp` | |
| `esp32c6-pcr` | The ESP32-C6's clock and reset registers, PCR. They act on the board's `esp32c6-systimer`, `esp32c6-uart` and `esp32c6-intmtx`, if it has them, and on the CPU's speed. See `src/board/esp32c6_clocks.hpp` | |
| `esp32c6-pmu` | The part of the ESP32-C6's PMU that wakes its low-power core, puts it to sleep, and passes interrupts between the CPUs. Output: source 13. See `src/board/esp32c6_lp.hpp` for this and the next seven | The second hart must have the profile `esp32-c6-lp` and a `clock-divider` |
| `esp32c6-lpperi` | Which device interrupts the low-power core, and the LP UART's reset and wake-up | As above |
| `esp32c6-lp-clkrst` | The choice of the clocks of the low-power core, the LP UART and the LP timer | |
| `esp32c6-lp-timer` | The LP timer. Output: source 15 | |
| `esp32c6-lp-aon` | LP SRAM's mode for the main CPU, and which pads LP_IO has | |
| `esp32c6-lp-io` | The pads of GPIO0 to 7. Only GPIO4 acts, as the LP UART's receiver | |
| `esp32c6-lp-tee` | The low-power core's security mode | |
| `esp32c6-lp-apm0`, `esp32c6-lp-apm` | The access permission controllers. Only whether their filters let the low-power core start is modelled | |
| `esp32c6-lp-uart` | The LP UART. Output: source 16. It hears nothing from outside until firmware makes GPIO4 an input, in `esp32c6-lp-aon` and `esp32c6-lp-io` | |
| `stm32-dma` | DMA1 or DMA2 of an STM32F2, F4, F7 or H7. Outputs: its eight streams. It sees what the first core does, except a Cortex-M7's ITCM and DTCM. See [the DMA controller](AS-BUILT.md#the-stm32s-dma-controller) and [a board](../hw/stm32h723/board-dma.toml) | Requests of peripherals need an `stm32h7-dmamux` |
| `stm32h7-dmamux` | An STM32H7's DMAMUX1, which brings peripherals' requests to its DMA controllers | One for a board |
| `stm32h7-usart` | An STM32H7's USART or UART. Output: its interrupt. See [the USART](AS-BUILT.md#the-stm32h7s-usart) | `dma-requests` are to receive and to transmit, such as `[41, 42]` for USART1. `clock-cycles`, 1 to 1024 and by default 1, is how many core cycles its kernel clock takes |
| `registers` | Plain storage, for a block nothing reads back specially | |
| `svd` | The registers of one SVD peripheral, with no behaviour | `svd`, `peripheral` |
| `model` | A model library, see below | `library`, `options`, and optionally `svd`, `peripheral` |

Every peripheral also takes `size` (default `0x1000`), `wait-states`, `write-wait-states` (the same
unless given), `aliases` (further
addresses where the same registers appear, such as a Secure alias), and `unmodelled`,
which decides what accesses to addresses with no register do:

| Policy | Effect |
|---|---|
| `fault` | A bus fault, as for unmapped memory |
| `warn` | Reads return zero and writes are ignored, with a warning naming the peripheral and offset |
| `storage` | Plain memory, so that firmware reads back what it wrote |

Memories and peripherals may have `privileged-only = true`: unprivileged accesses then read zero and
write nothing, with no fault, as in the ESP32-C6's user mode. Such memory runs more slowly, as
every access goes over the bus.

Programs that build boards in C++ can add types of their own through
`Board::Options::types`. Their entries may hold any keys, which the factory reads from
`PeripheralSpec::table`.

## SVD files

`fluffy svd` reads CMSIS-SVD files:

```sh
fluffy svd device.svd                       # Lists the peripherals.
fluffy svd device.svd TIMER0 -o timer0.h    # Writes a C header for a model.
```

The reader handles inherited register properties, `derivedFrom` on peripherals, clusters,
registers and fields, `dim` arrays of registers and clusters, the three ways of giving a
field's bits, field access, `oneToClear`, `oneToSet` and `readAction` `clear`. Registers
in clusters are named `CLUSTER.REGISTER`. It skips, with a comment in the header,
registers that are 64 bits wide, misaligned, outside the address block, alternates of
another register, or overlapping an earlier one.

SVD files keep their own licences. Do not commit a vendor's SVD file to this repository
unless its licence allows it.

## Vendor models

A model is a shared library written against [include/fluffy/model.h](../include/fluffy/model.h),
in C or anything that can export a C function. It exports `fluffy_model_create`, which adds
the peripheral's registers, from a header `fluffy svd` wrote or from the board file's
`svd` key, and attaches what they do: read and write handlers, events at later cycles, and
interrupt outputs. Fluffy calls it at the exact cycle of each access or event.

```toml
[[peripheral]]
name = "ticker"
type = "model"
library = "libticker.so"   # Relative to the board file.
options = "anything"       # Passed to the model as a string.
base = 0x4002_0000
size = 0x100
irqs = [3]
```

[examples/vendor-timer](../examples/vendor-timer) is a complete example built outside
Fluffy's source: an SVD file, a model of about 100 lines of C, a board file, and firmware that
uses the peripheral. Its CMake file builds it on its own, or as part of Fluffy's tests.

The interface is versioned. Every structure starts with its size. The model checks
the supplied host version and size and returns `FLUFFY_MODEL_ERROR_VERSION` if the
host lacks required features.

### Coprocessors

From version 2, a model can be a coprocessor of the cores it is wired to (`cores`), or a
set of custom instructions, with `add_coprocessor`. The board file's `[core]` must list the
number. The model's handler gets each instruction once the core has checked `CPACR` and
`NSACR`, with its fields and operands, and returns the result, the cycles it holds the
core for, and whether it accepts the instruction. Refused ones are UNDEFINSTR UsageFaults.

[examples/vendor-coprocessor](../examples/vendor-coprocessor) is a sample: a coprocessor
with eight registers and two operations, and custom instructions on core and floating-point
registers, in about 200 lines of C. From C++, a `Coprocessor` (`src/core/coprocessor.hpp`)
can be attached to a core directly with `Cpu::attach`, and from a program using the C
interface, a function can be attached with `fluffy_coprocessor_attach`. Both interfaces share
the types in `include/fluffy/coprocessor.h`.
