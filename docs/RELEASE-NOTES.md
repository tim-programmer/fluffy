# Release notes

## 1.1.0

New:

- **RISC-V.** RV32I harts with a choice of extensions, from board files, `fluffy run`, `fluffy test`, GDB and the C interface.
  [boards/esp32c6.toml](../boards/esp32c6.toml) models the ESP32-C6's main and low-power CPUs with their interrupts, timers, clocks and UARTs, checked against the chip.
- **Dynamic translation.** On x86-64, Cortex-M0+, M4, M33 and RV32 code is translated to the host's own. The mixed benchmark runs 10 to 14 times as fast as in
  1.0.0, with the same cycles. It is on by default. See [the user guide](USER-GUIDE.md) for how to leave it out.
- **Cortex-M7 timing** from a pipeline model measured on an STM32H723, with its caches, 16 MPU regions, flash wait states and a bus at half the core's clock. M7 support is still experimental.
- **Stale data on the Cortex-M7.** Fluffy [reports](AS-BUILT.md#stale-data) firmware that does not maintain the caches around DMA, or around code that it writes. `fail-on-stale-data` makes it a test failure.
- **STM32 peripherals:** the DMA controller of the F2, F4, F7 and H7, and the H7's request multiplexer and USART. See [boards](BOARDS.md).
- **C interface version 5:** RV32 harts, a host timer, slow device registers, stale-data reports, DMA by the host, and writes to system registers. The
  [user guide](USER-GUIDE.md#embed-fluffy-or-build-an-extension) lists the functions.

Changed:

- The Cortex-M7 takes other cycle counts than in 1.0.0, closer to the chip's. The mixed benchmark went from 163 to 116 million. Update any limits that you set from the old ones. It runs about 8% slower on the host.
- When every core sleeps, the clock now stops at the cycle at which the last one went to sleep, and not before.

Programs and model libraries built for 1.0.0 work without being compiled again. The library is still `libfluffy.so.1`, and the model interface is still version 2.

[Known gaps](AS-BUILT.md#known-gaps) lists what is not modelled or not exact.

## 1.0.0

The first release, on 2026-12-20: Cortex-M0+, M4 and M33 with timing checked against real chips, several cores, TrustZone, board files, vendor models, GDB, firmware suites and the C interface. It has
experimental Cortex-M7 support.
