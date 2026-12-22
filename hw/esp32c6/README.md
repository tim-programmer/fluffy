# ESP32-C6 HP CPU probes

Eight RAM images for the ESP32-C6's high-performance RISC-V CPU: a CPU probe, described
first, and probes of [atomic instructions](#atomics), [user mode, the PMP and triggers](#privilege),
the [interrupt controller](#interrupts), the [CLINT](#clint), the [system timer](#system-timer),
[UART0](#uart0) and the [clocks](#clocks). Each runs on the chip over its built-in
USB-Serial/JTAG, and on Fluffy's RV32 hart in a test that compares the two. The CPU probe's
is `Esp32C6.ProbeMatchesTheChip`. Both sides run the same ELF, kept as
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

Not yet measured: cycle timing.

## Atomics

`atomic.c` is the atomics probe. `Esp32C6.AtomicsProbeMatchesTheChip` runs
[esp32c6-atomic.elf](../captures/esp32c6-atomic.elf) and compares all 378 pairs with
[esp32c6-atomic.txt](../captures/esp32c6-atomic.txt), which two captures in a row gave. Build and
capture it as above, with `atomic` as `build.sh`'s last argument. On revision v0.1:

- The nine AMOs work as the standard says, in SRAM and also on the registers tried, of the
  system timer, INTPRI and the CLINT.
- `SC.W` succeeds only at the address of the last `LR.W`, and only if it starts within 68 bytes
  after it: 16 full-size instructions between them, or 32 compressed ones.
- Any load, store or atomic access in between ends the reservation, wherever it is. So do `FENCE`, `FENCE.I`, a
  trap, a jump or taken branch back, and an `SC.W` that fails. CSR instructions, multiplication, division
  and branches forward do not.
- A misaligned address traps with `mcause` 6, a misaligned store, also for `LR.W`.
- `LR.W` with a second source register, which is reserved, runs as `LR.W`.

Nothing here writes memory from outside the CPU during a reservation.

## Privilege

`priv.S` and `priv.c` probe user mode, the PMP, user interrupts, triggers and the performance
counter's events. `Esp32C6.PrivilegeProbeMatchesTheChip` runs
[esp32c6-priv.elf](../captures/esp32c6-priv.elf) and compares it with
[esp32c6-priv.txt](../captures/esp32c6-priv.txt), 916 pairs that three captures in a row gave. Build and
capture it with `priv`. The test lists the 13 that Fluffy does not match, and why. On revision v0.1:

**PMP.** 16 entries, as the standard says, with a grain of four bytes. User mode is refused where
no entry matches. AMOs need both read and write, and fault as stores. Write without read is
allowed. A misaligned access that crosses a word is checked word by word, with the second word's
`mtval` four more than the address, and the second word of a store needs *read* permission, not
write.

**User mode.** `WFI` is illegal while `mstatus.TW` is set, as it is from reset. Writing `mstatus.MPP`
keeps its low bit in both. After reset user mode cannot reach the system timer, INTPRI, the matrix
or LP SRAM: reads give zero and writes do nothing, with no fault. It can reach the CLINT, the block at
`0x20001000` and the ROM.

**User interrupts.** `ustatus`, `uie`, `utvec`, `uepc`, `ucause`, `utval` (always zero) and `uip`
exist, but not `uscratch`. A line that `mideleg` delegates and `uie` enables interrupts user mode
only, if `ustatus.UIE` is set, and goes to `utvec` plus four times the line. `mie` has no part in
it. `URET` returns.

**Triggers.** Four, of type 2, for an address or a range, on loads, stores and execution, in either
mode. In machine mode they work only while `tcontrol.MTE` is set, which a trap clears and `MRET`
restores from `MPTE`. The exception is a breakpoint, before the instruction acts. `mtval` has the
access's address, or the instruction for execution, and `tdata1` bit 20 is set.

**`mpccr` events**, by bit of `mpcer`: 0 cycles, 1 instructions, 2 waits for a load's result, 4 idle
cycles, 5 loads, 6 stores, 7 jumps, 8 branches, 9 branches taken, 10 compressed instructions, 12
mispredicted branches. The rest counted nothing here. A misaligned access counts once for each word.
Jumps and compressed instructions miss the first instruction after the counter is turned on.

## Interrupts

`intc.S` and `intc.c` are the interrupt probe. `Esp32C6.InterruptProbeMatchesTheChip` runs
[esp32c6-intc.elf](../captures/esp32c6-intc.elf) and compares all 855 pairs with
[esp32c6-intc.txt](../captures/esp32c6-intc.txt), which four captures in a row gave. With `G`
as above:

```sh
hw/esp32c6/build.sh hw/captures/esp32c6-intc.elf $G/riscv32-esp-elf-gcc intc
RISCV_GCC=$G/riscv32-esp-elf-gcc hw/esp32c6/capture.sh hw/captures/esp32c6-intc.elf \
    hw/captures/esp32c6-intc.txt
```

The sources are the four software interrupts in INTPRI, sources 22 to 25. On revision v0.1:

**Matrix**, at `0x60010000`. Each source's register, at 4 times its number, names its line in
five bits. Line 0 means none. The status registers at `0x134`, `0x138` and `0x13C` show the
sources' own levels.

**INTPRI**, at `0x600C5000`, decides what reaches the CPU.

| Offset | Register | Behaviour |
|---|---|---|
| `0x00` | ENABLE | 32 bits, the only enables that matter |
| `0x04` | TYPE | 1 for edge |
| `0x08` | EIP_STATUS | Read-only: the lines enabled, active and with a priority of at least the threshold |
| `0x0C` + 4n | PRI | Four bits. Priority 0 is taken when the threshold is 0 |
| `0x8C` | THRESH | Eight bits |
| `0x90` + 4n | Software interrupt n | Bit 0 |
| `0xA8` | CLEAR | 32 bits, read-write. Drops claimed edges, below |

- The CPU takes the highest priority first, then the lowest line. `mcause` is `0x80000000` plus
  the line. A level interrupt is taken again until its source falls.
- Lines 0, 3, 4 and 7 never become pending, whatever `mideleg` says. They are the CPU's own
  software and timer interrupts, from its [CLINT](#clint).
- Line 8 becomes pending in INTPRI, but `mideleg` resets with bit 8 set, which hides it from
  `mip` and machine mode. With `mideleg` zero it works like the rest.
- `mip` shows only lines that `mie` enables.
- `WFI` with interrupts off goes on when a line is pending.

**Edges.** A rising edge of a line is latched if the line is enabled then. Disabling the line or
raising the threshold hides the latch without losing it. Routing a source that is already high to
the line is an edge, but enabling the line while it is high is not. If a level line is active when
it becomes an edge line, it stays latched. Making it a level line again drops the latch.

A latched edge is dropped by disabling the line and setting its bit in INTPRI's CLEAR, in either
order. Raising the threshold instead does not work. While the line is enabled, its edge is dropped only
if the line is **claimed**:

- The CPU taking the interrupt claims the line. A new edge before the claim is used cancels it.
- Any read or write of CLAIM claims the line that it shows. A new edge does not cancel that.
- Writing a claimed line's bit to INTPRI's CLEAR drops the edge and ends the claim. So a pulse of
  CLEAR works in the handler, or after it returns.
- Writing a line's number to CLAIM does the same, if the line was already claimed before that
  write.
- Level lines do not stay claimed.

**The block at `0x20001000`**, which ESP-IDF 6.1 programs as the PLIC. None of its settings affects
delivery.

| Offset | Register | Behaviour |
|---|---|---|
| `0x00`, `0x04`, `0x08` | ENABLE, TYPE, CLEAR | Hold bits `0xFFFFFF66`, all but lines 0, 3, 4 and 7 |
| `0x0C` | EIP_STATUS | INTPRI's, less the lines `mideleg` delegates |
| `0x10` + 4n | PRI | Four bits. Those of lines 0, 3, 4 and 7 are fixed at 1, 3, 0 and 2, the CLINT's priorities |
| `0x90` | THRESH | Four bits |
| `0x94` | CLAIM | The line the CPU would take next by INTPRI's priorities, or 0. It ignores the threshold but not `mie` |

At a reset halt, source 43 (UART0) is on line 5 and the rest of the matrix and INTPRI is zero.
OpenOCD read these. The manual gives 0 for every source, and UART0 is already set for 115200
baud, so the ROM has probably run before the halt. Not measured: how long the CPU takes to enter
a handler, and user-mode interrupts.

The [reference manual](https://www.espressif.com/sites/default/files/documentation/esp32-c6_technical_reference_manual_en.pdf),
version 1.2, sections 1.6, 1.7 and 10, agrees with what was measured of INTPRI, claims and CLEAR.
It does not mention the block at `0x20001000`. It
gives a latency of 4 cycles from an interrupt to the CPU, not modelled. The [chip errata](https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32c6/index.html),
version 1.3, lists nothing on interrupts for v0.0 to v0.2. It does say that a misaligned load followed
by a store can raise a load access fault when the PMP or PMA permissions of the two differ
(CPU-863). Fluffy does not reproduce that.

## CLINT

`clint.c`, built with `clint`, is compared by `Esp32C6.ClintProbeMatchesTheChip`: 682 pairs, the
same in three captures. The CLINT is at `0x20001800`, and holds the CPU's own interrupts. They
reach it without the matrix or INTPRI.

| Offset | Register | Behaviour |
|---|---|---|
| `0x000`, `0x400` | MSIP, USIP | Bit 0 raises line 3, or line 0 |
| `0x004`, `0x404` | MTIMECTL, UTIMECTL | Bit 0 runs the counter, bit 1 enables the interrupt, bit 2 is pending, bit 3 is overflow. Bits 4 and 5 hold what is written. Bit 0 of UTIMECTL shows MTIMECTL's and cannot be written |
| `0x008`, `0x408` | MTIME, UTIME | One 64-bit counter. UTIME cannot be written |
| `0x010`, `0x410` | MTIMECMP, UTIMECMP | 64 bits. All ones at a reset halt, though the manual says 0 |

- The counter counts CPU cycles, during `WFI` too. It can be written while it runs.
- Line 7, or line 4 for user mode, is pending while the counter **runs** and is past the compare
  value and the interrupt is enabled. Stopping the counter withdraws it, which the manual does
  not say. Whether an equal count is enough was not measured. The model follows the manual,
  which says that it must exceed the value.
- Overflow sets bit 3 of both control registers, whether or not their interrupts are enabled. It
  raises no interrupt. Writing 0 to the bit clears it in that register only, and writing 1 leaves
  it as it was. So a write that means to change another bit must write 1 here to keep the flag.
- `mip` shows the four lines that `mie` enables and `mideleg` does not delegate. INTPRI's and the
  other block's EIP_STATUS, CLAIM, types, thresholds and priorities have no part in them.
- The CPU takes every line from the matrix first, even at priority 0. Then it takes 3, 7, 0 and 4.
- Interrupt 0 goes to the base of the vector table, where exceptions go, so a handler there must
  look at `mcause`.
- At a reset halt `mideleg` delegates lines 0 and 4 to user mode, so machine mode does not take them.

The words after each set's registers read `0xDEADBEEF`. The probe leaves them out, and Fluffy
reads 0 there. Not measured: writes of less than a word, and interrupts taken in user mode.

## System timer

`systimer.c`, built with `systimer`, is compared by `Esp32C6.SystemTimerProbeMatchesTheChip`: 275
pairs, the same in five captures. The timer is at `0x6000A000`, and its alarms are sources 57 to 59.

- Counter 0 runs from reset, and counter 1 does not. Both count at 16 MHz, one tick for five CPU
  cycles at a reset halt, when the CPU runs at 80 MHz. They have 52 bits.
- A write of bit 30 to a counter's OP register copies the count to its VALUE registers and sets
  bit 29, which stays set. Writes do not clear it.
- LOAD registers take effect through UNIT_LOAD, and targets and periods through COMP_LOAD.
- An alarm acts on its counter's ticks, so it does nothing while that is stopped. It fires at
  the first tick where it is on and the count is at or past the target, even if the target had
  passed before it was turned on.
- It fires again only after being turned off and on, or after the count has gone below the target.
  Clearing the interrupt, or loading another target that has also passed, does not rearm it.
- In period mode, the first target is the count when the counter ticks with the mode newly on, plus
  the loaded period. COMP_LOAD does not restart it: a new period counts from the next target.
  Changing the mode off and on while the counter is stopped goes unnoticed.
- Each time it fires it adds one period to the target. If that is still in the past, the alarm
  stops until it is rearmed. This happens if it is off for more than a period.
- REAL_TARGET shows the target in use, or 0 while the alarm is off.
- INT_RAW is cleared by INT_CLR only. The sources are level, INT_RAW and INT_ENA.
- The matrix does not yet show a source when its status is read straight after INT_ENA is written.
  Fluffy shows it at once.

## UART0

`uart.c`, built with `uart`, is compared by `Esp32C6.UartProbeMatchesTheChip`: 172
pairs, the same in five captures. It loops the transmitter back to the receiver inside the chip, so it needs no wiring.
The UART is at `0x60000000`, source 43.

- Its clock is 40 MHz at a reset halt. A bit takes CLKDIV clocks, with a fraction in sixteenths.
- CONF0's FIFO resets wait for a write to REG_UPDATE. The model treats CLKDIV and TOUT_CONF,
  which Espressif's headers also mark as synchronised, in the same way. CONF1 acts at once.
- Each FIFO holds 132 bytes. Bytes written to a full transmit FIFO are lost. Reading an empty
  receive FIFO gives 0.
- **Receive overflow** puts later bytes out of place. The FIFO is a ring of 128 behind four bytes
  that have left it. A byte that finds it full still replaces the oldest in the ring and moves the
  write position on, though the count stays at 132. After 140 unread bytes, a read gives 1 to 4, 133
  to 140, then 13 to 132, and every byte after those comes out eight late until the FIFO is reset.
- RXFIFO_FULL is set while the count is at least its threshold, and TXFIFO_EMPTY while the count
  waiting is at most its threshold. INT_CLR has no lasting effect until that changes.
- TX_DONE is set when the last byte has been sent.
- RXFIFO_TOUT is set after the given number of bit times with no new byte, if any is unread. It is
  set again after INT_CLR until the FIFO is empty.

Not measured: parity, stop bits and shorter characters, breaks, flow control, RS-485, wake-up,
input from the pins, and whether loopback also drives the transmit pin.

## Clocks

`clock.c`, built with `clock`, is compared by `Esp32C6.ClockProbeMatchesTheChip`: 139 pairs, the same
in three captures. It measures the clock and reset registers, PCR at `0x60096000`, timing the
CPU with `mpccr` and UART0 with loopback, both against the system timer. Fluffy matches all but two
pairs, which read a device whose bus clock is off.

**The CPU.** SYSCLK_CONF (`0x110`) bits 16 and 17 choose its source.

| Source | CPU clock |
|---|---|
| 1, the PLL, as at a reset halt | CPU_FREQ_CONF (`0x118`) bits 8 to 15: 0 gives 160 MHz, 1 80 MHz, 3 40 MHz. 2 gives 160 MHz too. Bit 16 makes it 120 MHz whatever they say |
| 0, the 40 MHz crystal | Divided by bits 0 to 7 plus one: 1, 2 or 4. A divider above the bus's, in AHB_FREQ_CONF (`0x11C`) bits 0 to 7, has no effect |

- The system timer counts at 16 MHz, and UART0 keeps its rate, whatever the CPU does.

**UART0's clock.** UART0_SCLK_CONF (`0x04`) bits 20 and 21 choose its source: 3 for the crystal, 1
for 80 MHz, 0 for none. It is divided by bits 12 to 19 plus one, plus a fraction: bits 0 to 5
over bits 6 to 11. A fraction of more than 1 counts as 1, and a denominator of 0 as 64. With no
source, or with bit 22 clear, nothing is sent and REG_UPDATE stays set.

**Bus clocks and resets.** Bit 0 of a device's CONF register is its bus clock and bit 1 its reset:
UART0 at `0x00`, the system timer at `0x54` and the interrupt matrix at `0x90`.

- With its bus clock off, a device ignores writes. A read gives whatever the bus last carried.
  Fluffy gives 0.
- In reset, registers read 0 and ignore writes.
- After it the matrix routes every source to line 0, and the timer has its reset values. UART0 has
  the values in Espressif's headers, not those the ROM leaves at a reset halt.
- Clearing bit 22 of `0x58` stops the system timer's counters, but not its registers.

Not measured: source 2, the internal oscillator, which Fluffy takes to be 20 MHz, source 3 for the
CPU, the speed of the buses, and the registers of other devices, which are not modelled.
