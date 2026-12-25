# ESP32-C6 HP CPU probes

Eleven RAM images for the ESP32-C6's high-performance RISC-V CPU, and five for it and the
[low-power core](#lp-core) or its UART: a CPU probe, described
first, and probes of [atomic instructions](#atomics), [user mode, the PMP and triggers](#privilege),
the [interrupt controller](#interrupts), the [CLINT](#clint), the [system timer](#system-timer),
[UART0](#uart0), its [line](#uart0s-line), the [clocks](#clocks) and the CPU's
[timing](#timing-1), with a small benchmark. Each runs on the chip over its built-in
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
  (`0x7E0`, 17 bits) and its mode in `mpcmr` (`0x7E1`, reset 3). User mode reaches the same
  registers at `0x800` to `0x802`.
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

How long instructions take is under [Timing](#timing-1).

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
capture it with `priv`. The test lists the 7 that Fluffy does not match, and why. On revision v0.1:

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

## LP core

`lp.c` and `lpwake.c` are pairs of programs, one for each CPU. The HP CPU's holds the LP core's
(`lp_start.S` with `lp_core.c` or `lpwake_core.c`), copies it to LP SRAM and starts it once for each
stage, with a time limit, so a stage that hangs is recorded and the rest still run. Build and capture them with
`lp` and `lpwake`, to [esp32c6-lp.txt](../captures/esp32c6-lp.txt) and
[esp32c6-lpwake.txt](../captures/esp32c6-lpwake.txt). `Esp32C6.LpCoreProbeMatchesTheChip` and
`Esp32C6.LpWakeProbeMatchesTheChip` run both halves on both of Fluffy's cores, and say which values are not
compared and why. `Esp32C6Lp.DoesWhatTheChipDoes` runs the LP core's half of `lp` by itself. Only the
following differ from capture to capture: the LP timer's time and rate (`0x2700_0008`,
`0x2701_0000`), the LP core's rate on the RC oscillator (`0x0301`), its counters while it scans the
CSRs (`0x2200_0Bxx`, between builds), and what an earlier run left in the PMU (`0x0100` to `0x0105`). Both put back
the registers they change. On revision v0.1:

**The core** is lowRISC's Ibex, by its `marchid`, 22, with atomics added.

- `misa` is `0x40001105`: RV32 I, M, A and C. `mhartid` is 1. `mvendorid` and `mimpid` are 0.
- It has `mcycle`, `minstret` and ten more counters, whose events are fixed, and `mcountinhibit`. `FENCE.I`
  counts as a jump. It has none of Espressif's CSRs. The PMP's registers read zero and ignore writes.
- `mstatus` is `0x80` at reset. `mie` keeps `0x7FFF0888`. `mtvec` is always vectored, on 256 bytes.
- `mtval` is 0 for `ECALL` and `EBREAK`, and the instruction for an illegal one.
- Misaligned loads and stores work. A misaligned atomic traps with `mcause` 6, and `mtval` is then
  the address of the *last* access before it.
- An AMO whose `rd` is also `rs1` stores to the address that the old value holds, not to the
  one it read. One whose `rd` is also `rs2` takes the old value as its operand.
- It reaches HP SRAM, where it can also run code, and the HP CPU's devices. No address tried gave
  an access fault.
  A jump to `0x70000000`, where there is nothing, hung it.

**Starting.** It starts at `0x50000080` with its registers 0. As the
chip is at reset it does not run: `LP_TEE_M0_MODE` is 3, and the APMs' filters are on. It runs once
the mode is 0 or the filters are off. LP SRAM's fast mode for the HP CPU decides which APM refuses it, by their
status registers: LP_APM0 in that mode, and LP_APM without it. It ran at 20.0 MHz on the crystal, as at reset, and about 15.9 MHz on the RC
oscillator. The HP CPU, at its reset clock, sees the first store 660 cycles after its request.

**Sleep and wake.** A wake request stays pending until it is cleared in `PMU_LP_INT_CLR`, so
the core starts again at once if it sleeps before that. With `SLP_RESET_EN` it wakes through its
reset address. With neither that nor `SLP_STALL_EN` it goes on where it stopped, and without the
stall it runs a little longer after asking for sleep. Stall without reset came back running
garbage, and is not understood.
`PWR0` shows a sleep with the stall a few cycles before the core stops: its next store still arrives.

**Interrupts.** All of the LP core's arrive as 30, and `LPPERI_INTERRUPT_SOURCE` says from which device:
`0x20` the PMU, for the HP CPU's request, `0x08` the LP timer and `0x04` the LP UART. The LP core's request
to the HP CPU is bit 29 of `PMU_INT_RAW`, source 13 of the interrupt matrix. A trap on the LP core
sets bit 27. `WFI` goes on when an interrupt that `mie` has is pending, whatever MIE is, and
`mcycle` stops in it. An interrupt that `mie` does not have never ends it: the probe's third `WFI`
test hangs, as expected.

**Atomics between the CPUs.** 20,000 `AMOADD.W`s by each CPU on one word give 40,000, in HP and in LP
SRAM. `LR.W` on either CPU locks the whole bank of memory that holds the word: every access of the
other CPU there waits, loads and plain stores too, until `SC.W`, or until the reservation has ended or run out. HP
SRAM has four banks, which take turns a word at a time, and LP SRAM is one. So `SC.W` never failed because of
the other CPU, and no store was lost. `lplock.c`, a pair with `lplock_core.c`, measured that with 200
additions on one CPU for each of five kinds of access and eight distances on the other: 642 pairs, the same in three
[captures](../captures/esp32c6-lplock.txt). An access of the HP CPU to HP SRAM that takes 17 cycles took up to
148 in the locked bank, and 17 in the others. `SC.W` works if it starts within 68 bytes after `LR.W` on
the HP CPU, as above, and within 66 on the LP core.

### Timing

`lptiming.py` writes the LP core's timing probe, a pair with `lptiming_core.c`: 365 short sequences,
which the HP CPU copies to LP SRAM one by one and the LP core runs between two reads of `mcycle`.
Build it with `lptiming`. The capture is [esp32c6-lptiming.txt](../captures/esp32c6-lptiming.txt), and
this lists it, beside another if one is given:

```sh
python3 hw/esp32c6/lptiming.py show timing hw/captures/esp32c6-lptiming.txt
```

`lpmixed` builds the same program with 292 more sequences, mostly random mixtures of all that the rules
below cover, for [esp32c6-lpmixed.txt](../captures/esp32c6-lpmixed.txt).
`Esp32C6Lp.TakesTheCyclesOfTheChip` and its `Mixed` twin run both on Fluffy.

A run takes the same cycles each time, but for the "busy" column, where the HP CPU reads LP SRAM
at the same time, and for devices on the HP CPU's bus. On revision v0.1:

| Instruction | Cycles |
|---|---|
| Most, `CSRR`, `FENCE` and a branch not taken | 1 |
| Write of `mstatus` or `mie`, but by `CSRRC` | 2, and 1 with nothing to run. What was fetched stays |
| Jump | 2 |
| Branch taken | 2, and a fetch |
| Load, store, `LR.W`, `SC.W` | 2. An `SC.W` that fails does not use the port |
| AMO | 4 |
| `MUL` | 3 |
| `MULH`, `MULHU`, `MULHSU` | 4 |
| Division | 37, or 2 by zero |
| `WFI` with an interrupt pending | 4, and 1 with nothing to run |

A fetch is a cycle with nothing to run. Using a result at once costs nothing. The rest follows
from there being one port for instructions, loads and stores:

- The core has a prefetch buffer of three words, as Ibex has. It asks for the next word whenever there is room for it
  and for those on their way, of which there can be two. A 32-bit instruction that crosses a word needs both words.
- If a fetch and a load or store ask in the same cycle, the one that did not have the port last
  gets it. One that is already waiting goes first.
- Data comes in the cycle after the request. A write uses the memory in the cycle after its request, so a
  read asked for in that cycle comes one cycle later still, and the port takes nothing until then.
- After an access to anything slower than LP SRAM, the next one to LP SRAM takes a cycle longer, and
  holds the port for it, however much later it comes.
- A misaligned access that crosses a word is two. The second waits for the first's answer.
- A write of a halfword at an odd address, or of three bytes as part of a misaligned one, is two
  writes to the memory, one straight after the other.
- A jump gives up what is in the buffer or on its way. A fetch that is still waiting for the port is
  made all the same, before the jump's own.
- An exception takes 2 cycles and a fetch to its vector, and so does `MRET` to go back. An
  interrupt is taken between instructions, in 2 cycles and a fetch. A division is not cut short.

| Access | Data after the request, load / store | The port is free after |
|---|---|---|
| LP SRAM | 1 / 1 | 1, or as above |
| LP devices, the PMU and LP_AON among them | 3 / 3 | 3 / 3 |
| HP SRAM | 5 / 6 | 5 / 6 |
| HP devices | 7 to 9, not the same each time | not measured |

Fluffy's core follows these rules, and takes the exact cycles, instructions and waits of every
sequence but the 27 for HP devices. It also did for 978 more random sequences, measured
after the rules were chosen. The HP CPU was at its reset clock. HP SRAM's times are probably longer or
shorter at another. Not measured: code that runs from HP SRAM.

`lptimes.c` measures what the HP CPU waits for, in its own cycles, at its reset clock. The capture is
[esp32c6-lptimes.txt](../captures/esp32c6-lptimes.txt), the same twice to within 2 cycles.

| Its access | Load | Store |
|---|---:|---:|
| LP SRAM in its fast mode, as at reset | 2 | 2 |
| LP SRAM without it: LP_AON's `LPBUS`, bit 31, applied with bit 30 | 16 | 20 |
| The PMU, LP_CLKRST, the LP timer, LP_AON, LP UART, LPPERI, LP_TEE and LP_APM | 20 | 24 |
| LP_APM0, as UART0 | 6 | 8 |

While the HP CPU makes such a long access the LP core is hardly held up: the wait is on the HP CPU's way there, not at
the device. In `lp`, which has LP SRAM in the slow mode, the LP core's `mcycle` goes 54 cycles between two reads while the
HP CPU reads LP SRAM all the time, and 53 on Fluffy. It was 76 with LP SRAM busy for the whole access.

### LP UART

`lpuart.c`, a pair with `lpuart_core.c`, measures its registers, clocks, FIFOs, interrupts and how it
wakes the LP core: 584 pairs, the same in five captures. `lpline` builds [`line.c`](#uart0s-line) for it, at
the same bit rate: 880 pairs, the same in three. Both loop it back, and `lpuart` also moves
its receiver's pin, GPIO4, with the pad's own weak resistors. The captures are
[esp32c6-lpuart.txt](../captures/esp32c6-lpuart.txt) and
[esp32c6-lpline.txt](../captures/esp32c6-lpline.txt). It is at `0x600B1400`, source 16 of the
interrupt matrix and `0x04` in `LPPERI_INTERRUPT_SOURCE`. On revision v0.1:

**Like UART0.** It has the same registers. Frames, errors, breaks, both kinds of flow control and
command characters gave the same results to half a bit, and so do the thresholds, the
timeout and the FIFO resets in `lpuart.c`.

**Unlike UART0:**

- Each FIFO holds 20 bytes: a ring of 16 and four that have left it. Overflow puts bytes out of place in the same
  way. After 28 unread bytes, a read gives 1 to 4, 21 to 28, then 13 to 20.
- A byte written to a full transmit FIFO is not lost. The CPU waits until there is room, for a whole frame
  if it goes on writing.
- A frame begins about 13 of the UART's clocks after a write to an idle transmitter, whatever the divider.
- Counts and limits in STATUS, CONF1, HWFC_CONF, SWFC_CONF1 and SLEEP_CONF2 are five bits, three
  bits further up than UART0's fields begin.
- It has no RS-485 mode. Of RS485_CONF only DL0_EN and DL1_EN exist, and each still adds a bit to a frame. INT_ENA has no
  bits 15 to 17.
- LP_CLKRST's `0x28` bit 31 chooses its clock: 1 for half the crystal, 20 MHz, and 0, as at reset, for
  the LP core's fast clock, which is 20 MHz too on the crystal, and about 15.9 MHz on the RC
  oscillator. LP_CLK_CONF's divider for LP peripherals does not change it, and neither do the bits of
  CLK_CONF where other chips have a divider and a choice.
- With its transmitter's or receiver's clock off, CLK_CONF bits 24 and 25, bytes written are lost.
  REG_UPDATE still finishes.
- LPPERI's CLK_EN bit 26 does not stop its registers: they can be read and written. In
  reset, RESET_EN bit 26, they read 0 and ignore writes. After it, CLKDIV is `0x2B6`, CONF1
  `0x6060`, SWFC_CONF1 `0x6000`, SLEEP_CONF2 `0x1420F0`, CLK_CONF `0x03701000` and INT_RAW `0x42`.
- GPIO4 reads low while its input is off. The receiver takes that for a break, and puts a 0
  in the FIFO, unless loopback is turned on first.

**Waking.** With LPPERI's MEM_CTRL bit 29 set, a condition chosen by SLEEP_CONF2 sets INT_RAW bit 19 and
bit 1 of MEM_CTRL, and wakes the LP core if bit 1 of PMU's PWR1 is set. The CPUs need not be asleep
for it to be noticed.

| Mode | Wakes at |
|---|---|
| 0 | Rising edges of the pin, one more than ACTIVE_THRESHOLD, or two more the first time after loopback. Loopback and RXD_INV make none. Espressif's driver says three more |
| 1 | More bytes in the FIFO than RX_WAKE_UP_THRHD |
| 2 | A start bit, before its frame ends |
| 3 | WK_CHAR_NUM plus one characters in a row that match WK_CHAR0 on, but for those in WK_CHAR_MASK. They may come after a false start: `wawakeu` has `wakeu`. A number above 4 never matches |

- In mode 3 with the enable set, no byte reaches the FIFO until the characters have come, and they do not
  either. In the other modes bytes arrive as usual.
- The condition stays met until bit 29 is cleared. Until then INT_CLR has no lasting effect on
  INT_RAW, and an LP core that sleeps wakes again at once. Bit 1 of MEM_CTRL is cleared by writing
  bit 0, and does stay clear.
- Setting bit 29 again starts the count of edges anew. In mode 1 the bytes that are still there count.

`Esp32C6.LpUartProbeMatchesTheChip` and `Esp32C6.LpLineProbeMatchesTheChip` compare Fluffy with both captures, and
`Esp32C6.LpDevicesTakeTheTimeOfTheChip` with `lptimes`.

Not measured: its output pins, wake-up while the HP CPU sleeps, and glitch filtering.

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

**INTPRI**, at `0x600C5000`, decides what reaches the CPU, unless the block at `0x20001000` is
selected instead, [below](#the-block-at-0x20001000).

| Offset | Register | Behaviour |
|---|---|---|
| `0x00` | ENABLE | 32 bits |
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

- A write to ENABLE, PRI or THRESH that takes a line from the CPU does so at once, with no fence.
  One that gives it a line takes as long as a source does.

### The block at `0x20001000`

ESP-IDF 6.1 programs it as the PLIC. Its CONF selects whose settings decide. After a reset it is 0,
and INTPRI's do. The ROM writes 1, and then this block's ENABLE, TYPE, CLEAR, PRI and THRESH do
all that INTPRI's are said to do above, and INTPRI's only hold what is written. Neither shows what is
written to the other. INTPRI's EIP_STATUS then leaves out delegated lines too. An edge that is latched stays so when CONF
changes, if both make its line an edge line.

`intc.c` with `SELECT_PLIC`, built with `plic`, runs the same tests with 1 in CONF, and then
compares the two settings. `Esp32C6.InterruptProbeMatchesTheChipWithThePlicSelected` compares its
948 pairs, the same in two captures, which were taken through the ROM's download mode. It leaves
out the 6 that count cycles up to the handler.

| Offset | Register | Behaviour |
|---|---|---|
| `0x00`, `0x04`, `0x08` | ENABLE, TYPE, CLEAR | Hold bits `0xFFFFFF66`, all but lines 0, 3, 4 and 7 |
| `0x0C` | EIP_STATUS | INTPRI's, less the lines `mideleg` delegates |
| `0x10` + 4n | PRI | Four bits. Those of lines 0, 3, 4 and 7 are fixed at 1, 3, 0 and 2, the CLINT's priorities |
| `0x90` | THRESH | Four bits |
| `0x94` | CLAIM | The line the CPU would take next by the priorities that decide, or 0. It ignores the threshold but not `mie` |
| `0x3FC` | CONF | Bit 0 selects this block. Bit 16 holds what is written |
| `0x7FC` | CONF of user mode | The same bits. It has no effect on machine mode |

At a reset halt, source 43 (UART0) is on line 5 and the rest of the matrix and INTPRI is zero.
OpenOCD read these. The manual gives 0 for every source, and UART0 is already set for 115200
baud, so the ROM has probably run before the halt. How long the CPU takes to enter a
handler is under [Timing](#timing-1).

The [reference manual](https://www.espressif.com/sites/default/files/documentation/esp32-c6_technical_reference_manual_en.pdf),
version 1.2, sections 1.6, 1.7 and 10, agrees with what was measured of INTPRI, claims and CLEAR.
It does not mention the block at `0x20001000`. It
gives a latency of 4 cycles from an interrupt to the CPU, less than was measured. The [chip errata](https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32c6/index.html),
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

## UART0's line

`line.c`, built with `line`, is compared by `Esp32C6.LineProbeMatchesTheChip`: 893 pairs, the same in
four captures. It measures frame formats, errors, breaks, flow control, command characters and
RS-485, also in loopback. There TXD_INV inverts what the receiver hears, so the probe draws
frames that the transmitter would not send. Times are to half a bit.

**Frames.** The receiver samples the middle of each bit, and has the byte, its errors and its
interrupts half-way through the last stop bit. STOP_BIT_NUM 0 and 1 give one stop bit, 2 one and a
half and 3 two, of which the receiver checks both.

- PARITY_ERR: the byte is kept, even with ERR_WR_MASK.
- FRM_ERR: a stop bit was low. The byte is kept unless ERR_WR_MASK is set. The receiver then
  waits for the line to go high and low again.
- BRK_DET: the whole frame was low, stop bit too. It gives a byte of 0, unless ERR_WR_MASK is set,
  and no FRM_ERR. However long the line stays low, it is one break.
- GLITCH_DET: the line went low, but not until the middle of the start bit.

**Breaks.** With TXD_BRK set, each time the FIFO runs out the transmitter holds the line low for
TX_BRK_NUM bits. TX_DONE comes before it and TX_BRK_DONE after it. Then nothing is sent for
TX_IDLE_NUM bits, which end with TX_BRK_IDLE_DONE. That time does not apply between ordinary
frames. It ends when a counter of ten bits *equals* TX_IDLE_NUM, so making it shorter than what has
already passed stops the transmitter for up to 1024 bits.

**Hardware flow control.** With TX_FLOW_EN a frame starts only while CTS is low. The next
byte leaves the FIFO as the frame before it ends, even if CTS then holds it back, and resetting the
FIFO does not drop it. With RX_FLOW_EN, RTS is high while the count is at least RX_FLOW_THRHD,
and SW_RTS does nothing. In loopback CTS is RTS and DSR is DTR, after RTS_INV and DTR_INV. CTS_INV,
DSR_INV and RXD_INV do nothing there.

**Software flow control**, with SW_FLOW_CON_EN:

- XOFF from the receiver stops the transmitter after the frame it is sending, and XON or
  FORCE_XON starts it. Turning flow control off forgets the XOFF.
- The characters also go into the FIFO, unless XONOFF_DEL is set.
- More bytes than XOFF_THRESHOLD send XOFF, and fewer than XON_THRESHOLD send XON, once each until
  the other. SEND_XON and SEND_XOFF do so by hand, with flow control off too, and clear once sent.
- They go before waiting data, XOFF first. While stopped, they wait too, unless
  XON_XOFF_STILL_SEND is set. A request stays even if its bit is written as 0.

**Command characters.** AT_CMD_CHAR_DET comes POST_IDLE_NUM bits after the last of exactly CHAR_NUM
characters, with at least PRE_IDLE_NUM idle bits before the first and at most RX_GAP_TOUT between
two.

**RS-485.** DTR is high while the transmitter sends. The receiver's input stays high then, unless
RS485TX_RX_EN is set. With that set, and RS485RXBY_TX_EN clear, there is a gap of half a bit between
frames, or two and a half with RS485_RX_DLY_NUM. DL0_EN and DL1_EN each add a bit to a frame.
RS485_TX_DLY_NUM changed nothing here. RS485_CLASH is set if the receiver gets another byte than is
being sent. Parity and framing errors use the ordinary interrupts.

Not measured: IrDA, automatic baud rate detection, wake-up, DIS_RX_DAT_OVF, input from the pins,
and whether loopback also drives the transmit pin.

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

## Timing

`timing.py` writes the timing probe: 169 short sequences, each run three times between two reads of
`mpccr`, with the CPU at 80 MHz. Build and capture it with `timing`. `Esp32C6.TimingProbeIsCloseToTheChip`
compares the captured cycles. Fluffy gives the same for 144 in all three runs, and is
within 3 cycles for the rest. To list the cycles, and with a second file those of Fluffy beside them:

```sh
FLUFFY_WRITE_TIMING=/tmp/fluffy.txt build/gcc/tests/fluffy_tests --gtest_filter='*TimingProbe*'
python3 hw/esp32c6/timing.py show hw/captures/esp32c6-timing.txt /tmp/fluffy.txt
```

Every instruction takes one cycle, and these add to it:

| What | Cycles more |
|---|---|
| A branch back that is taken, or a jump, whose target is remembered | 0 |
| The same, not remembered. The last four are, and jumps that were mispredicted or indirect are not | 1 |
| A remembered one straight after another | 1 |
| A branch on that is taken, a branch back that is not, `JALR`, `RET` | 2 |
| Landing on a 32-bit instruction that crosses a word | 1 |
| Using a load's result in the next instruction | 1 |
| Using it as an address, in the next instruction, or the one after | 2, or 1 |
| Using the result of `MUL` or a CSR read as an address in the next instruction | 1 |
| `MULH`, `MULHU`, `MULHSU` | 1 |
| `DIV`, `REM` and their unsigned forms, whatever the operands | 9 |
| A load or store that crosses a word | 1 |
| `LR.W`; `SC.W`, or one that fails; an AMO | 2; 2 or 3; 5 |
| `FENCE`, `FENCE.I` | 4 |
| An exception, up to its handler; `MRET` | 4; 5 |
| `mstatus`, `ustatus`, `mideleg`, `uepc`, and the CSRs of the PMP, PMA and triggers, read or written | 3 |

An interrupt reaches the CPU 14 cycles after a write to INTPRI's software interrupt, or 7 after one to
the CLINT. It is then taken like an exception, once the instruction in progress ends.

Loads and stores wait for devices: 1 cycle for LP SRAM, the CLINT and the block at `0x20001000`, 2 for
INTPRI, and about 5 for a load and 7 for a store on the bus of the matrix, UART0, the system timer and
PCR. That bus has its own clock, so an access takes up to a cycle more or less.

`mix.c`, built with `mix`, times parts of the mixed benchmark, twice.
`Esp32C6.BenchmarkTakesAboutAsLongAsOnTheChip` compares them. The instruction counts are the same.

| Part | Chip | Fluffy |
|---|---:|---:|
| Fill text | 4,700 | 4,636 (-1.4%) |
| CRC-32 of 256 bytes | 17,947 | 17,947 |
| Fill an array | 3,227 | 3,100 (-3.9%) |
| Sort 512 numbers | 64,320 | 64,013 (-0.5%) |
| Fill two matrices | 2,039 | 1,946 (-4.6%) |
| Multiply 16 by 16 matrices | 33,343 | 31,722 (-4.9%) |

**Not modelled:**

- Code and data in the same 128 KB of HP SRAM can want it in the same cycle. That costs up to about
  one cycle in three accesses, and is most of the difference above, where the two share a bank.
- Which target makes room for a fifth. Fluffy replaces the oldest, which gives 3 to 4% too
  many cycles in a loop with five or more call sites.
- The wait states change with the CPU's clock on the chip, but not here.
- Flash and its cache, and interrupts taken during a division, which are up to 3 cycles sooner.
