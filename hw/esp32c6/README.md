# ESP32-C6 HP CPU probe

A RAM image for the ESP32-C6's high-performance RISC-V CPU, run on the chip over
its built-in USB-Serial/JTAG, and on Fluffy's RV32 hart by
`Esp32C6.ProbeMatchesTheChip`. Both run the same ELF, kept as
[esp32c6-probe.elf](../captures/esp32c6-probe.elf) with its signature in
[esp32c6-probe.txt](../captures/esp32c6-probe.txt). The signature holds code
addresses, such as `mepc`, so an image built by another compiler gives a
different one. Capture again after changing the probe.

## Running it on the chip

Connect the board's USB port, the one wired to the chip itself rather than to
a USB-to-serial bridge. It appears as `303a:1001 Espressif USB JTAG/serial debug
unit`. Install ESP-IDF's tools, which provide `riscv32-esp-elf-gcc` and
Espressif's OpenOCD, then from the repository root:

```sh
G=$(ls -d ~/.espressif/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin | tail -1)
hw/esp32c6/build.sh hw/captures/esp32c6-probe.elf $G/riscv32-esp-elf-gcc
RISCV_GCC=$G/riscv32-esp-elf-gcc hw/esp32c6/capture.sh hw/captures/esp32c6-probe.elf \
    hw/captures/esp32c6-probe.txt
```

`capture.sh` resets the CPU and halts it at the ROM's first instruction, at
`0x40000000`, before the ROM or the second-stage bootloader runs. The PMP is
then off and `mtvec` is 1. It turns off `ebreakm`, so that `EBREAK` traps to the
firmware instead of halting for OpenOCD. It loads the image at `0x40800000` in
HP SRAM, checks it, and starts it at `_start`. After half a second it halts the
CPU, checks it is spinning at `done`, and reads the signature at `0x4080E000`.
Only RAM is written. The flash is untouched, and a normal reset runs the
installed application again. Three captures in a row gave identical signatures.

## What the probe checks

`probe.c` writes pairs of a tag and a value; its header lists the tags.

- Every machine-mode CSR it names: whether reading it traps, its value, and
  what reads back after writing all ones and then zero, restoring it at once.
  Counters, the PMP and trigger registers are only read.
- RV32I and M register operations over every pair of 16 edge-case operands,
  hashed per operation, and the immediate and compressed forms the compiler
  chooses.
- Loads and stores of each size and sign.
- Traps: `ECALL`, `EBREAK`, `C.EBREAK`, the defined illegal compressed
  instruction, a reserved `SLLI`, misaligned loads and stores, accesses and
  jumps to address 0, and `MRET`. Each records `mcause`, `mepc`, `mtval`,
  `mstatus` on entry, the value loaded or stored, and the number of traps.

The trap handler in `start.S` either skips the instruction that trapped, two
or four bytes as its low bits say, or goes on at an address the probe gives.
Any other trap ends the run with the trap's details in the signature.

## Results on revision v0.1

These are what the hart's `Esp32C6Hp` profile reproduces:

- `misa` is `0x40903105`: RV32 I, M, A, C, user mode, and non-standard extensions.
  `mvendorid` is `0x612`, `marchid` `0x80000002` and `mimpid` 2.
- There is no `mcycle`, `minstret`, `cycle`, `time`, `instret`, `mcounteren`,
  `mcountinhibit`, `mhpmevent3`, `mhpmcounter3`, `menvcfg`, `mstatush`,
  `mconfigptr`, `sstatus` or `satp`. Reading any of them is an illegal
  instruction. Espressif's counter is `mpccr` (`0x7E2`), with events in `mpcer`
  (`0x7E0`, 17 bits) and its mode in `mpcmr` (`0x7E1`, reset 3).
- `mstatus` resets to `0x00201800`: MPP is machine mode and TW is set. Writable
  bits are UIE, MIE, UPIE, MPIE, MPP and TW. `MRET` leaves MPP at user mode.
- `mtvec` is always vectored: its mode reads 1, and its base is a multiple of 256.
- `medeleg` reads zero and ignores writes, but `mideleg` exists, resets to
  `0x111` and keeps all 32 bits. The chip has no supervisor mode.
- `mie` keeps all 32 bits. `mip` ignores writes.
- `mcause` keeps the interrupt bit and five bits of cause. `mepc` keeps bit 1.
- `mtval` holds the instruction for illegal instructions, and also for `ECALL`
  (`0x00000073`) and `EBREAK` (`0x00100073` or `0x9002`), where the standard
  leaves it zero or the address.
- Misaligned loads and stores of every size complete, with no trap.
- Address 0 reads as zero and ignores writes, with no access fault. Jumping
  there fetches zeros, which is `C.ILLEGAL`, so the trap is an illegal
  instruction at `mepc` 0, not an instruction access fault.
- `dcsr` traps outside debug mode.
- `tdata1` reads `0x23E00000`.

Not yet measured: cycle timing, interrupts, the interrupt matrix, the system
timer, UART0, atomic instructions, the PMP and user mode beyond `MRET`.
