# Fluffy: As Built

What exists today, and where it differs from [DESIGN.md](DESIGN.md). Update this with
every change that affects behaviour, structure, accuracy or known gaps.

Last updated: 2026-12-26

## Status

| Milestone | State |
|---|---|
| M0 Foundations | Done. CI passes on GitHub |
| M1 System skeleton | Done |
| M2 Cortex-M0+ behaviour | Done |
| M3 Cortex-M0+ timing | Done. CI passed with GCC, Clang and the sanitizers |
| M4 Multi-core and GDB | Done. CI passed. One rare timing difference remains: see Known gaps |
| M5 Boards, SVD and the C interface | Done. Both exit tests pass |
| M6 Cortex-M4 integer | Done. Random sequences agree with QEMU |
| M7 Cortex-M4 FPU and timing | Done. Random sequences agree with an nRF52840 bit for bit, and all 242 timing probes agree cycle for cycle |
| M8 Cortex-M33 baseline | Done. Random sequences, the system test and FreeRTOS agree with the MCXN947 and with QEMU |
| M9 TrustZone and extensions | Done. Secure and Non-secure code call each other, illegal accesses fault, and the floating-point state is saved and cleared across the states, as on the MCXN947, line for line. FreeRTOS's TrustZone port runs as on the chip. The coprocessor interface and custom instructions run a sample coprocessor added as a vendor model, or a C function through the C interface |
| M10 Cortex-M33 timing and multi-core | Done. All 846 probe results match the MCXN947 capture. The dual-core image starts CPU1 through both RAM aliases and prints the same output as the board |
| M11 Firmware testing | Done. All seven cases in `examples/firmware-tests` passed locally and in [CI](https://github.com/tim-programmer/fluffy/actions/runs/50443953109). See [TESTING.md](TESTING.md) |
| M12 Release 1.0 | [v1.0.0](https://github.com/tim-programmer/fluffy/tree/v1.0.0) includes experimental M7. All six [release CI jobs](https://github.com/tim-programmer/fluffy/actions/runs/50551065338) passed. See [release checks](#release-checks) |
| M13 Cortex-M7 support | [STM32H723](../hw/stm32h723/README.md) matches 96/96 functional and 190/192 timing cases with samples buffered in DTCM, and 179/192 with them in shared AXI SRAM. The others differ by 1 cycle. |
| M14 Cortex-M7 pipeline accuracy and emulator performance | Done. A pipeline model measured on the STM32H723 takes the board's cycles for the mixed benchmark to within 0.001%. The benchmark takes 9.8% less host time than with M13. Every recorded probe is within 1 cycle of the board. See [pipeline work](#cortex-m7-pipeline-work) and [throughput measurements](PERFORMANCE.md#m14-cortex-m7-throughput). |
| M15 RISC-V and the ESP32-C6 | Done. An RV32IMAC hart, with machine traps and the C6's CSRs, runs the [C6 probe](../hw/esp32c6/README.md) on [boards/esp32c6.toml](../boards/esp32c6.toml) and writes the same 248 results as the chip. So does the [interrupt probe](../hw/esp32c6/README.md#interrupts), with 855 on the C6's interrupt matrix and controller, and those of its [CLINT](../hw/esp32c6/README.md#clint), [system timer](../hw/esp32c6/README.md#system-timer) [UART0](../hw/esp32c6/README.md#uart0) and its [line](../hw/esp32c6/README.md#uart0s-line), [atomics](../hw/esp32c6/README.md#atomics), [privilege](../hw/esp32c6/README.md#privilege) and [clocks](../hw/esp32c6/README.md#clocks). Its cycles are [close to the chip's](../hw/esp32c6/README.md#timing-1). One firmware runs on the C6's hart, on a generic one without atomics and on one with a sample vendor extension. Board files, `fluffy run`, semihosting, GDB, the C interface and suites support it. See [RV32 hart](#rv32-hart-and-the-esp32-c6) |
| M16 Dynamic binary translation | Done, and [measured](PERFORMANCE.md#m16-exit). It is on by default since 2026-12-27, and `FLUFFY_DBT=OFF` leaves it out. The x86-64 backend, for Linux and for Windows with MinGW-w64, runs blocks of M0+, M4, M33 and RV32 register operations, branches, and SRAM loads and stores. See [dynamic translation](#cortex-m4-dynamic-translation) and [RV32 translation](#rv32-translation). |
| M17 The ESP32-C6's low-power core | Done. [boards/esp32c6.toml](../boards/esp32c6.toml) has both CPUs, and the same pairs of images run on both of the chip's and of Fluffy's. In the [exit test](#exit-test-of-m17) each CPU wakes the other, and a counter that both add to with atomic instructions loses nothing. See [the low-power core](#the-esp32-c6s-low-power-core) |
| M18 Cortex-M7 caches | Done, with [two known gaps](#exit-of-m18). The caches' registers, operations and timing in AXI SRAM are there, exceptions included. With code, data and stack in AXI SRAM and both caches on, the mixed benchmark takes 0.09% more cycles than the board, and 220 of 240 timing probes repeat exactly once the caches are filled. Flash is timed too, for wait states that the board file gives, as measured at 64 MHz. The board's cycles are the same at 84 MHz, but not once the core runs at twice the clock of its bus, as it does above 85 to 275 MHz depending on the voltage. `bus-divider` in the board file times that, and the benchmark is as close with it. See [the caches](#cortex-m7-caches) |
| M19 Cortex-M7 stale data | Done. Fluffy reports firmware that does not maintain the caches around DMA, or around code that it writes. The mistakes give wrong data or run old code on the STM32H723, each is found, and nothing is where it is done right. There are models of the STM32's DMA controller, and of the STM32H7's request multiplexer and USART. See [stale data](#stale-data) |

## Cortex-M4 dynamic translation

The `FLUFFY_DBT` CMake setting builds the translator into the CLI and
libraries on Linux x86-64, and into the libraries on x86-64 Windows built
with MinGW-w64. It is on by default there, and off on any other host, which
has the interpreter alone. A build directory from before 2026-12-27 keeps
the setting it has. The `interpreter` preset is a build without it. On Windows
generated code keeps the System V argument registers: the one call
into it is declared `sysv_abi`, which GCC and Clang provide and MSVC
does not. The M0+
uses the same engine for its 16-bit instructions, with its own timing:
each instruction takes its own cycles, a load or store two, and nothing
overlaps the instruction after it, so a link between two blocks adds no
cycles. Its blocks load and store through any direct window below
0xe0000000, since it has no bit-band alias and times every region
alike: a Kinetis has RAM from 0x1ffff000. The M4's stay below
0x22000000, where its bit-band alias is, and the M33's below 0x40000000,
where its Secure SRAM may be. The M33 uses it too, with or without the Security extension,
for the same instructions as the M4. A block follows
the M33's timing: a wait for a late result, what may overlap a load or
store of one or several words, and what a 16-bit instruction issued alone
saves the `NOP`, `IT` or 16-bit branch after it. Where the first two
instructions' cycles depend on how the block is entered, it is timed for
one way and `Block::m33_entry` says which: a block that starts with a
branch, for instance, for a branch that led to it. When it is entered
another way, `Page::entered` finds or makes a block for exactly that one,
of the four that differ. `DSB`, `DMB` and `ISB` take two cycles in a
block, and on the M4 one, one and three. It then needs two more to spare, since an interrupt comes
before one that it would find unfinished. A block that changes SP
runs only if the lowest value it gives SP is not below the stack limit;
otherwise the interpreter finds the instruction that faults. A link
between M33 blocks carries the same rules. With the
Security extension, a block may read and write only what the current
state may: the CPU checks a first block's accesses, and gives linked
blocks only the stretch of SRAM around the first access that has one
attribution. No core's interpreter changes. The M7 continues to use its interpreter. See
[performance and build instructions](PERFORMANCE.md#cortex-m4-dynamic-translation).

`fluffy_set_timer` gives a host a callback at a cycle of a run, which
goes on after it: for the host's own models' next event, which an access
to one of their registers may move. `System::run` keeps it beside its
event queue, takes it into each horizon, and calls it before anything
else in its cycle, so the guest sees what it would if a run had ended
there and another begun. It may be set from an MMIO callback because
those run between two of a core's `advance` calls. It does not keep a
run going once every core is asleep.

`fluffy_mmio_wait` makes an access to a host's register take longer, by the
wait states that every device's answer has. A host whose firmware waits for
a busy flag in a loop can answer each read of it late, and so run fewer
turns of the loop, with every timer still counting.

A core's own registers that Fluffy has no model of, in the private space,
read as zero and ignore writes, as before, unless a host takes them with
`fluffy_on_unmodelled_system_register`: the trace blocks' and any others
that firmware writes and reads back. `fluffy_sysreg_write` writes one of
those that it has, from outside, as a privileged store of a word would.
An exception's return with an invalid EXC_RETURN gives that value as its
fault's address.

`fluffy_get_stats` gives the instructions that ran as translated blocks,
on all cores, in `translated_instructions`: 0 in a build without
`FLUFFY_DBT`. A caller built with the shorter `fluffy_stats` gets the
fields it has. `fluffy_dbt_profile_print` prints a `FLUFFY_DBT_PROFILE`
build's counters to stderr before the process ends, and does nothing in
any other build. `fluffy_cycles` gives the count of cycles alone, for a
host that asks the time at each access.

On the eighth visit to a halfword address in the fast M4 path, the CPU
tries to translate a run of one to sixteen already decoded instructions
within the current 1 KiB code page. The front end in `src/core/dbt.cpp`
lowers a subset of moves, arithmetic, compares, logical operations,
bitfield extraction, data processing with a register shifted by an
immediate, the narrow flag-setting shifts by an immediate, TST and the
wide logical operations with an immediate that leaves carry alone, RSB
and MVN of an immediate, MOVW, MOVT, CLZ, the extensions of a rotated
register, MUL, MLA, the
signed halfword multiplies (`SMULxy`, `SMLAxy`) and the dual ones
(`SMUAD`, `SMUSD`, `SMLAD`, `SMLSD` and their X forms), which can set Q,
and `SMULL`, `UMULL`, `SMLAL`, `UMLAL` and `SMLALxy`,
to register operations. A shift by a register, `RRX`, `MVN` and `ORN` of a
shifted one, divides, the other long multiplies, `BFI` and extensions that
add stay in the interpreter. A B
or a conditional branch on any of the 14 conditions, 16-bit or 32-bit, can
finish a block. The emitter in `src/core/dbt_x64.cpp` produces a native
function that updates the register file and returns flags and a branch
decision. All branch targets stay in guest space. The CPU passes in the
flags at entry and copies them back afterwards. The emitter reuses
the previous result in EAX where possible and writes N and Z, C, and V
only where a later reader could see them: a conditional operation, the
final branch or the CPU after the block. They can come from different
instructions. A conditional branch tests the final flags, whether the
block set them or they arrived from earlier code.

With the MPU on, a block runs only if the MPU lets the CPU execute the
whole of its page. It goes to other pages only if that holds for the
whole memory that they are in; otherwise the CPU looks for the next
block, and asks again. `Mpu::span` finds the addresses around one that
have the same permission, and keeps the last few. The CPU checks a first
block's loads and stores with it, and gives linked blocks only the part
of SRAM that may be both read and written, so generated code is the
same as with the MPU off. Whatever this refuses, the interpreter runs,
and takes the fault. On a core with the Security extension, both limits
apply.

An IT instruction joins a block with every instruction it governs, or
not at all. On the M33 none may read a result that comes late, since it
waits for that only if its condition holds. The governed instructions must be register operations. One that
writes a register computes its result, then keeps the register's
old value if its condition fails. A comparison is jumped over. Each takes
its cycle either way as on the core. Narrow instructions inside the block
leave the flags alone, but for comparisons.

Within each block, the emitter assigns repeated input values and
intermediate results to R8D through R11D. A slot becomes available
after its last read. The emitter skips stores of overwritten values
unless a later read needs the value and no slot is available. In that
case the guest register file serves as spill storage. All final values
are written back by block exit. Allocation adds no per-core state.

Each CPU has a budget of 65,536 live translations. A decode page packs
its blocks, and the code that links them, into mappings of 16 KiB
(`dbt::CodeMemory`), each writable while code is added to it or changed
and read-only executable otherwise. The cache releases a page's mappings
on decode-page replacement or refresh. When the budget is spent, the
next change of page releases every page's blocks, and what runs from
then on is translated again. Unavailable executable mappings and
unsupported starts fall back to interpretation; if the host refuses to
make a mapping executable again once blocks are in it, the process
stops. A failed start is retried only after page
refresh. A block refused eight times running because one of its accesses
is not in memory that a block may use, a device's register mostly, is
split: blocks made from then on end before that instruction, and one
that starts with it is given up in the same way. Cold code, code hooks, breakpoints and undecoded slots terminate
translation. The interpreter handles other IT blocks, tracing, stepping,
instruction limits, timed fetches, the other DSP
instructions, floating point other than what is described below, and
exceptions.

A block can hold up to eight loads and stores, anywhere in it.
They can be bytes, halfwords or words, with sign extension, an immediate
offset, a shifted register index, or immediate writeback before or after
the access. Each address is checked before the block runs, so it must
be known then: the block follows each register as a register at entry
plus a constant, or a constant, through immediate moves, register
moves, immediate adds and subtracts, and writeback. An access whose
base or index is anything else starts a new block. SP can be the base
of an immediate offset. PC, privilege overrides and writeback to the
loaded or stored register are excluded.

`PUSH`, `POP`, `STM` and `LDM`, their 32-bit forms with up to nine
registers, `LDRD` and `STRD` are each one access of several words,
checked as one, in one page and one bank. An interrupt
in the last cycle of a `POP` or `LDM` undoes it, so a block that ends in
one runs only with a cycle more to spare. `BX`, `BLX` and `POP {pc}`, or
an `LDM` of PC, end a block. It leaves the address in `dbt::Results`, and
the CPU goes on through `branch_exchange`, so that an exception's return
and an even address are the interpreter's. A block may be of one
instruction.

On the M4 some blocks need to know one thing about how they are entered
(`Block::m4_needs`). A branch alone in its block needs whether the
instruction before took more than a cycle, during which its target was
fetched. An IT that starts a block needs whether it folds into that
instruction, and one that comes second whether the first overlapped it.
Such a block is timed for one answer, and the CPU finds or makes another
for the other, as on the M33. Only a link that knows the answer leads to
one, never `dbt::Dispatch`, below.

A literal load becomes a constant, read from the page when the block
is made: a write to the page discards its blocks. The literal must be
in the block's own page. The CPU checks before a block that the code's
memory could be read at once, and a link to one with literals tests what
it found. A load
through a pointer that came from a literal has a constant address. `BL`
ends a block as `B` does, after setting LR, and on the M4 `LDR PC,[SP],#4`
does as `POP {PC}` does, a cycle quicker. `CBZ` and `CBNZ` end a
block as `B<cond>` does, on the register and not the flags. Taken they are
3 cycles on the M4, with a target that is never fetched early, and 2 on
the M33.

At entry the CPU resolves every address using the current registers.
Only aligned transfers in direct data windows below 0x22000000, or on the
M33 0x40000000, with appropriate permissions, a free bank at
their data phase and zero wait states, can run natively. Each may be in
another window, so a block can load from code memory and store to SRAM. A Cortex-M4 or M33
block whose first load or store is pipelined with the one before the
block starts a cycle early, as `m4_pipelines` has it. Watchpoints and
failed checks use the interpreter for the whole block. The emitter receives checked pointers for this
invocation only. The CPU records each bus grant and increments each
written page's version. Only a block's last instruction may store to the
code page being run, through any alias, and that forces a fresh fetch.
Earlier stores to it use the interpreter.

Once one block has followed another on the same page, generated code can
go from the first to the second without returning to the CPU. Code added
to the first block checks what the CPU would: that the second block's
cycles fit before the interrupt and scheduler horizon with a margin for
the recognition delay, and that its loads and stores are aligned, inside
the SRAM window and not to the page being run. If a check fails the
first block returns as before and the CPU decides. The cycles the M4
pipeline adds or removes between two blocks are fixed when the link is
made: a load or store straight after another block's overlaps it as two
in a block do. A link is not made where they depend on run-time state,
as for a wide instruction at an unaligned target of a two-instruction
block. At the end of a chain the
CPU adds the totals the blocks kept and treats the last block as if it
had run alone. Links never leave a page, so they go when its blocks do.
The profiling build makes no links.

On the M0+ and M4 generated code also goes on after a return or a call
through a register, and to another page. It looks the address up in
`dbt::Dispatch`, a table of 4,096 blocks that the CPU fills as it enters
them. An entry leads to code of the block's own (`dbt::enter`) that
makes the checks of a link, and that the page's code still has the
version it was translated from and is in the window that the chain
started in; if one fails, the block before returns as it would have.
A block's stores change their pages' versions before it runs, so that a
chain sees code changed within it. A page's blocks leave the table when
the page is replaced, and all of them when hooks, breakpoints or the map
change. On the M4 a link to another page is made only where the cycles
between do not depend on the code there, which may be replaced, and no
entry is a 32-bit instruction at an unaligned address, which takes a
cycle more after a branch.

A Cortex-M4 or M33 block can hold single-precision VMUL, VNMUL, VADD,
VSUB, VDIV, VSQRT, VMLA, VMLS, VNMLA, VNMLS, the fused VFMA, VFMS, VFNMA
and VFNMS if the host has FMA3, VCMP and VCMPE, VCVT and VCVTR between a
number and a 32-bit integer, VMOV of a register, a constant or a core
register, VABS, VNEG, VMRS, VLDR and VSTR of one or two
words, and VLDM and VSTM of up to eight. On the M33 also VSEL, VMAXNM and
VMINNM. An IT block can hold VMOV between S registers. Double precision,
VCVT with fraction bits or of half precision, VRINT, VCVT with a rounding
mode of its own, VMOV of two core registers and VMSR
are the interpreter's, and so is all floating point on the M7. A
block runs only where the interpreter's checks would do nothing: the FPU
is enabled, its context belongs to the running code and security state
with nothing left to save, FPSCR selects round to nearest without
flush-to-zero or default NaN, and the FPU has finished what it was given.

The block keeps up to 14 S registers in XMM2 to XMM15 and writes back
those it changes at its end. The host computes with SSE under its
default rounding. The first block of a chain with arithmetic sets the
control word, and the CPU restores its own afterwards. Generated code
looks at each result: a NaN, an infinity, a subnormal or the smallest
normal number, or a product or quotient of zero with neither operand
zero, undoes the block, because there the host's result or flags can
differ from the core's. So does a comparison with a NaN, or a number too
large for the integer it is converted to. The block restores the core registers and flags that it changed.
If it followed another, the link's own code takes it off the totals and
the chain ends with the block before; otherwise the CPU interprets it.
So that nothing else has to be undone, arithmetic does not follow a
store in a block. The only cumulative flag left is inexact, which the CPU
adds to FPSCR. VCMP's N, Z, C and V are kept in `dbt::Results`, where VMRS
finds them, and go to FPSCR at the end. VMRS to a core register adds the
inexact flag of the blocks before, so it follows no arithmetic in its own.

`dbt::FpStep` times these instructions as `m4_fp_issue` and `m4_fp_done`
do, for an FPU that has finished at entry. On the M33 the core hands most
of them over a cycle before what they read is ready. In an IT block a VMOV
takes the same time run or skipped only if the FPU and its registers are
ready when it comes, so otherwise the IT block stays out. A block's `FpState` is when
the FPU, FPSCR's flags and each S register are ready afterwards. Where a
block ends before that, a link on the same page runs the steps of the
next one from that state and adds the cycles that it waits. There is no
link if that would change how long either of the next block's last two
instructions takes, which what follows can depend on, or how that block
leaves the FPU. There is none to another page either, nor through
`dbt::Dispatch`: the CPU goes on from there once the FPU has finished.

The regular M4 pipeline model applies first-instruction alignment and
overlap. The CPU enters native code only with enough time before the next
interrupt and scheduler horizon for the whole run plus a possible branch
refill. The translator fixes each block's cycles when it makes it, using
the interpreter's rules: a load or store takes an address and a data
cycle, its address cycle overlaps the data cycle of one before it, and
any other instruction runs in a store's data cycle. An IT instruction
takes no cycle after a store or after a 16-bit instruction that took one
cycle. The CPU records the final instruction and its timing for subsequent
IT folding and branch refill logic. Native code cannot call a device or
change interrupt state. After a block, the CPU runs a following block on
the same page directly, repeating the instruction loop's checks between
them. Additional transfer sizes and addressing modes, jumps between
native blocks and other host architectures remain open.

## RV32 hart and the ESP32-C6

`riscv::Hart` (`src/core/riscv`) is a `Master`, like the Arm `Cpu`, built from a
`riscv::Config`: a profile, the extensions beyond RV32I and a reset address. It
fetches 16 bits at a time when C is enabled, so a 32-bit instruction can straddle any
boundary, and 32 bits otherwise. Compressed instructions are expanded to their 32-bit forms,
keeping the original bits for `mtval`. It has M, A and C, the CSR instructions, machine-mode
traps, `MRET`, `WFI`, vectored and direct `mtvec`, interrupts on `mip` lines and, on the C6,
user mode. On a generic hart every instruction takes one cycle for each bus access, its fetches
included. The C6's has the timing measured on the chip.

`Hart::advance` can run every instruction over the bus, and is the reference. From plain memory
`Hart::run_direct` (`direct.cpp`) does the same work without the bus, with the same results in
the same cycles, under the rules of `DirectWindow`. It keeps pages of decoded instructions
(`decode.hpp`), one `Op` for each halfword, and a copy of the bytes that they came from. When the
memory's version changes, it compares the two and drops only the instructions whose bytes
changed, so data beside code costs little. A store by the hart to the page it is running drops
the instructions it touches.
A CSR instruction that only reads runs here too, so a wait on the cycle counter is not slow. Other
`SYSTEM` instructions, atomics, whatever may trap, and instructions that go on past a page are
left to the bus path, as is everything while tracing, stepping or watching data. A callback can stop the
system or bring its next event closer, so the fetch after one always goes over the bus.
`tests/riscv_direct_test.cpp` runs random programs both ways, on one hart and on two, and
compares registers, traps, memory and the cycles of device accesses.

The `Generic` profile is machine mode only, with `mcycle`, `minstret` and their high halves,
read-only zeros for the other counters, and traps for misaligned accesses. The
`Esp32C6Hp` profile follows what the chip showed, listed in
[hw/esp32c6](../hw/esp32c6/README.md#results-on-revision-v01): its CSRs and their writable
bits, misaligned accesses that complete, and instruction bits in `mtval` for `ECALL` and
`EBREAK`. Its PMP, triggers, user-mode interrupts and most of `mpccr`'s events follow the
[privilege probe](../hw/esp32c6/README.md#privilege). In user mode, or while a trigger is armed or an
event counted, every instruction runs over the bus, which is about ten times slower. A locked PMP
entry, which binds machine mode too, only limits what is reached directly: whole pages of 1 KiB
under one entry, for what it allows. The registers of the PMAs, and user mode's for GPIO at `0x803`,
only hold what is written.

An atomic instruction is one request, `BusRequest::atomic`, which `System` carries out as a read
and a write under one grant, so nothing can come between them. It takes as long as two accesses.
The hart gives up an `LR.W` reservation at any other access, fence, trap or jump back, and after 68
bytes, as the [C6 does](../hw/esp32c6/README.md#atomics) and the standard allows. On a board with several
harts, `LR.W` also locks the memory or its bank (`BusRequest::locks`): the others' accesses wait until the hart's
next access to data, or until it gives the reservation up and calls `System::unlock()`. That is what the C6
does between its two CPUs, so there an `SC.W` in reach always succeeds. For a master that does not lock, `System`
notices writes by others from the version of the page of memory, which every write changes, however it is
made. So a write elsewhere in the same 1 KiB by another master also makes its `SC.W` fail.

`privileged-only` in a board file makes unprivileged accesses to a memory or peripheral read as
zero and write nothing. The C6's board uses it for LP SRAM and the peripherals. Such memory is
reached over the bus only.

The C6's interrupt matrix, its INTPRI controller and the block at `0x20001000` are board
devices (`src/board/esp32c6_interrupts.hpp`) that share their state. Peripherals' `irqs` drive
matrix sources. INTPRI drives the hart's `mip` lines with those that are enabled, active and at
or above the threshold, and `Hart::Hooks::take_interrupt` lets it choose which the hart takes:
the highest priority, then the lowest number. They follow the
[interrupt probe](../hw/esp32c6/README.md#interrupts), whose 855 results
`Esp32C6.InterruptProbeMatchesTheChip` compares. Lines that `mideleg` delegates never interrupt
machine mode. A change reaches the hart 14 cycles later, as measured, but a write to the settings
other than CLEAR that takes a line away does so at once. The block's CONF selects its settings
instead of INTPRI's, as the chip's ROM does, and
`Esp32C6.InterruptProbeMatchesTheChipWithThePlicSelected` compares that.

Lines 0, 3, 4 and 7 come from the CPU's CLINT (`esp32c6_clint.hpp`), which drives the hart
directly, after 7 cycles. INTPRI's model still chooses among pending lines, and puts these after all others. The
CLINT's one event comes at its counter's next compare value or overflow.

The system timer (`esp32c6_systimer.hpp`) and UART0 (`esp32c6_uart.hpp`) follow their own probes
in the same way. UART0 sends to the board's `uart_output`, except in loopback, and
`receive` gives it input. Timer alarms are events, so a running counter costs nothing. In loopback
UART0 sends and samples each bit, so that errors and breaks come from the line itself. Otherwise a
frame is one event, bytes from the host never have errors, and only software flow control can stop
the transmitter: the host cannot see RTS, and CTS is low.

The clock registers (`esp32c6_clocks.hpp`) follow the [clock probe](../hw/esp32c6/README.md#clocks).
The system counts CPU cycles, so `Clock` keeps the time that the devices use, in periods of the
480 MHz PLL, and moves their events when the CPU's clock changes. A run's cycle counts are
therefore not a measure of time once firmware changes that clock. Without the `esp32c6-pcr`
peripheral, the clocks stay as a reset halt leaves them: the CPU at 80 MHz, the timer at 16 MHz and
the UART at 40 MHz. The registers of devices that Fluffy does not have are missing, and warn.

The C6's hart has a pipeline (`src/core/riscv/timing.hpp`). `Timing` holds what each kind of
instruction costs beyond one cycle, and `Pipeline` what earlier instructions leave behind: results
that come late, the four remembered jump targets, and landing on a split instruction. Both the bus path and
the direct path use it, and `tests/riscv_direct_test.cpp` compares them. Its fetches are marked
`ahead`, since the chip has a separate bus for them: they take only wait states and leave the
memory free. [Timing](../hw/esp32c6/README.md#timing-1) has the costs and the comparison with the chip:
0 to 5% too few cycles in pieces of real code.

A vendor extension (`src/core/riscv/vendor.hpp`) is a table of instructions in the four opcodes that
the standard leaves to vendors, each a mask, a match, a cycle cost and a function of two registers
that gives a third. `Config::vendor` lists those a hart has. The hart looks there for what its own
decoder does not know, on the bus path, and rejects two with the same encoding when it is built.
The sample `xfluffy` rotates a register. An extension cannot yet reach memory or CSRs, and only C++
hosts can add one of their own.

`tests/firmware/riscv/portable.c` is one program built for the ESP32-C6, for a generic hart without
atomics and for one with `xfluffy`. Each checks that what its hart lacks traps.

`parse_elf` takes the machine to expect, Arm unless told otherwise, and rejects RISC-V files
that need a floating-point or RV32E ABI.

A board file's `[core]` or `[[core]]` tables with `type = "riscv32"` give the board harts, in place of
Arm cores, with peripheral interrupts on their `mip` lines. `Board::hart(n)` gives one, and
`Board::cpu()` throws on such a board. See [several harts](#several-harts). `fluffy run --board` parses the ELF for the board's
architecture, checks its C flag against the hart, and starts at the ELF's entry when the
board says `boot = "elf-entry"`. Semihosting takes RISC-V's sequence of `slli x0, x0, 0x1f`,
`EBREAK` and `srai x0, x0, 7` in machine mode, through `Hart::Hooks::ebreak`. The RV32
firmware tests build `tests/firmware/riscv` with any RISC-V GCC that CMake finds; CI uses
Ubuntu's `gcc-riscv64-unknown-elf`.

`CoreView` (`src/core/core_view.hpp`) is a pointer to a core of either architecture, with the
operations that hosts and debuggers share: halting, stepping, breakpoints, watchpoints, limits
and code hooks. `Board::core()` gives one. The hart has these operations under the same names
as `Cpu`, and they do not change its timing. A hart is often stopped while it fetches, when
nothing of the instruction has happened. Registers can still be written then, and a new PC
discards the fetch.

`GdbSession` controls cores through that view, and `GdbRegisters` holds what GDB sees of each
architecture: the target description and the registers' numbers, sizes and order. For RV32 they
are `x0` to `x31` and `pc`, which travel in `g` packets, and the CSRs the hart has, read and
written one at a time. Reading a CSR changes nothing.

Suites run on RV32 boards. `install_firmware` (`src/host/firmware.cpp`) loads an ELF and connects
semihosting for either architecture, for both `fluffy run` and `fluffy test`. Both UART models
are a `SerialPort` (`src/board/serial_port.hpp`), through which suites and `--terminal` send and
receive bytes, so both work with the C6's UART0. The hart reports each instruction as it begins to
execute, for traces, coverage and profiles.

In the C interface, version 5 adds `FLUFFY_RISCV32`, whose profile, extensions and reset address
are in `fluffy_options.riscv`. `x0` to `x31` and the CSRs have numbers of their own,
`FLUFFY_REG_X0` and `FLUFFY_REG_CSR`, so an Arm register number never names one of them.
`fluffy_hook_trap` reports exceptions and interrupts, and `fluffy_set_reset_pc` starts the hart
at an ELF's entry. `fluffy_irq_set` drives a `mip` line, or a source of the C6's matrix. What
only Arm cores have returns `FLUFFY_ERROR_UNSUPPORTED`. An instruction limit counts instructions
that trap, so a trap handler that cannot be fetched does not run for ever.

`fluffy_stack_bounds` and `fluffy_hook_stack` are for a device that watches the stack: the hook is
called after the first instruction that leaves `sp` outside the bounds. A block has how far it
moves `sp` down and up from where it begins, so it holds no instruction that sets `sp` to anything
but `sp` and a constant. One that would leave the bounds is not run, linked or not, and with bounds
set the interpreter leaves each instruction that writes `sp` to the bus, so the hook comes at the
instruction and the cycle that it does without direct memory.

### Several harts

The system's time is the first hart's cycles. A hart with a clock of its own is behind a
`ClockedMaster` (`src/system/clocked_master.hpp`), a `Master` that gives the hart its own cycle numbers
and turns its actions into the system's. A hart on the system's clock has none, so boards without a
second clock run the same code as before.

- Both clocks are periods in one unit of any size, counted from a known time, so their ratio is
  exact and nothing drifts. `set_periods()` changes either during a run, and the hart's cycle under way
  ends when it would have. `System::retime()` then moves its next step.
  `pause()` stops the hart's clock, and `resume()` goes on where it was.
- A hart's cycle belongs to the first of the system's cycles that begins with it or after it. If the
  system is the slower one, several can belong to one.
- A device's wait states count as the hart's own cycles. A request that had to wait for another master
  is as one made in the hart's first cycle after that.
- The device or its bank stays busy for as many of the system's cycles as the device's own wait states, not for as
  long as the hart's own take. What one hart waits beyond those is on its way there, as
  [measured](../hw/esp32c6/README.md#timing), and holds up nobody else. How harts on different clocks hold each other up is thus approximate.
- Such a hart has no direct memory, so it runs each instruction over the bus and nothing translates it.
- `Action::wait()` is a yield that may go past the horizon, as nothing before then can change it.

`System::map()` takes wait states that one master's accesses have beyond the device's own, or fewer. They
apply to direct memory too, unless they are more, or reads and writes differ, which leaves that region to the bus.
`Board::core_now()` gives a core's own cycle for its counters. What hosts see, such as the cycle of a
trap, is in the system's.

`tests/clocked_master_test.cpp` runs random programs with interrupts on a hart alone, at eight ratios of
the clocks and with changes on the way, against the same hart on the system's clock. Each instruction is
in the same one of its cycles. With four harts on different clocks, where runs end changes nothing.

### The ESP32-C6's low-power core

The `esp32-c6-lp` profile is lowRISC's Ibex with atomics, as [measured](../hw/esp32c6/README.md#lp-core). It
decodes, executes and traps with the same code as any hart, but `src/core/riscv/lp_core.cpp` times it, cycle by
cycle: a prefetch buffer of three words, up to two fetches on their way, and one port that instructions and data share.
None of its accesses are direct, and nothing translates it.

- Each cycle first decides what the port is asked for, then takes the bus's answer. If the bus grants
  the request later, the cycles until then are run once that is known, since the prefetch buffer goes on meanwhile.
- An instruction acts in its first cycle, or once its data is there, and holds the stage for as long as the
  chip's does. So a breakpoint, hook or interrupt always finds it between two instructions.
- What goes wrong on the chip follows from doing it the same way: an AMO writes `rd` before it reads `rs1` and
  `rs2` again for its store.
- Its counters, `mcycle` to `mhpmcounter12`, count what the chip's do.

`tests/riscv_lp_test.cpp` runs the LP core's halves of three probes and compares them with the chip: 630 timed
sequences, and over 500 CSRs, traps and atomics. It also runs random programs on both CPUs that add to shared words. No addition is lost, and
the HP CPU's direct path, the bus and short runs all give the same cycles.

`src/board/esp32c6_lp.cpp` has what controls it. `LpPower` is the core's sleep: asleep, waking, awake or about to stop.
The PMU's registers, the LP timer and the LP UART each set a wake-up source in it, whose enables are the PMU's. It holds and
releases the hart's port, if the sleep resets it, or stops its clock. When it starts from reset it asks LP_TEE's mode and the
APM in the way whether it may: if not, it is awake but does nothing, as on the chip. The LP UART is the class of UART0 with
smaller FIFOs, other field positions and a wake-up condition.

Both CPUs' halves of `lp`, `lpwake`, `lpuart` and `lpline` run on it, and 2,700 of their values are the chip's.

#### Exit test of M17

`Esp32C6.LpWakeProbeMatchesTheChip` runs the `lpwake` pair, one ELF with a program for each CPU, and compares what
it writes with the [chip's capture](../hw/captures/esp32c6-lpwake.txt). For what the milestone asks, all values must be the same:

- **The HP CPU wakes the LP core** (tags `0x2402` and `0x2403`). The core has asked for sleep and is held in reset, its
  counter still, until the HP CPU asks for it through the PMU. Then it starts again, and has started twice.
- **The LP core wakes the HP CPU** (`0x2300`). The HP CPU waits in `WFI` with its interrupts masked, and goes on
  when the LP core's interrupt arrives through the PMU and the interrupt matrix. This is a wake from `WFI`: deeper
  sleep of the HP CPU is not modelled.
- **A shared counter** (`0x2600` and `0x2601`). Each CPU adds 1 to a word 20,000 times with `AMOADD.W`, at the same time,
  and it ends at 40,000, in HP SRAM and in LP SRAM. The same words also survive `LR.W` and `SC.W` on the LP core against
  `AMOADD.W` on the HP CPU.

Three more runs on the chip, on 2026-12-26, gave the same values for these. The test passes with the interpreter and with
[translation](#rv32-translation), which is for the HP CPU only. The test itself says which of the probe's other values are
left out or have a tolerance, and why.

### RV32 translation

With `FLUFFY_DBT` the RV32 hart runs blocks of host code from `Hart::run_direct`, made by the
[emitter that the Arm cores use](#cortex-m4-dynamic-translation). `riscv::NativePage`
(`src/core/riscv/translate.hpp`) turns up to 16 instructions of a page into operations on the
eighth visit to an address: all of RV32I but `FENCE` and the `SYSTEM` instructions, and M and C.
RV32 has no flags, so it has operations of its own that compare registers. A block ends after a
jump or branch, and before a load or store whose address depends on something the block computes
beyond adding constants. Without C, a jump or branch to an address that is not a multiple of 4
ends a block before it, since it traps if taken, and so does every `JALR`.

As on the Arm cores, the hart checks a first block's addresses, permissions and time before it runs, and
generated code checks the same before it goes on to a linked block, or through `dbt::Dispatch` to a
block on another page or after an indirect jump. Whatever is refused, the interpreter runs.
A store to the page being run is refused too, so that it can take effect at the very next
instruction. A page whose blocks have been dropped 32 times is left to the interpreter.

A block's cycles are fixed when it is made. On a hart with a pipeline they are those of an entry
with no result still to come, and `Translated::pending` holds the results that are late at its
end. A link on the same page adds what those cost the next block, and is not made if they would change what
is late after that one. A link to another page is made only if nothing is late.
Whether the chip remembers a jump's target depends on the jumps before it, so such a link compares
the jump with the four remembered, which `dbt::Results` has during a chain. For one that is not
there it replaces the oldest and adds the cycle that this costs. If that cycle would change how long
the next block waits for a late result, the link leaves the jump to the hart. A jump straight after
a remembered one costs more, so no remembered jump leads by a link to a block that is only a jump or
a branch back.

`RiscvLoops` in `tests/riscv_direct_test.cpp` compares random looping programs with the bus path
at random stops, some of which change their own code, and requires that most instructions ran
translated. [Performance](PERFORMANCE.md#rv32-translation) has the speeds.

## Cortex-M7 bring-up

The experimental `cortex-m7` target is available in the CLI, TOML and the
C interface (`FLUFFY_CORTEX_M7`, feature level 4). M7 selects Armv7E-M
with the v7 MPU, DSP and optional FPv5-D16 without enabling Armv8-M.
Its default CPUID is 0x411FC271, subject to board override. The generic
profile uses eight priority bits like QEMU AN500. The H723 probe uses four.

All twenty seeds of the M7 comparison match QEMU mps2-an500, 81,920 sequences
in total. Each compares integer and floating-point state, exception results
and memory. The generator uses an explicit UDF.W in place of the M4 test's
invalid double-precision add, which the M7 can execute. Seeds 11 to 20 add
double arithmetic, comparisons and conversions with randomly aliased S and D
registers. The arithmetic uses integer significands with a 128-bit intermediate
for fused operations. A further 200,000 host comparisons exercise all four
FPSCR rounding modes and the cumulative arithmetic exception flags.

Three consecutive [USB DFU runs](../hw/stm32h723/README.md#original-single-probe-with-a-hardware-reset)
on the STM32H723 gave the same [capture](../hw/captures/stm32h723-dfu.txt).
The H723 board file overrides the generic CPUID with the observed 0x411FC272
(r1p2). The RAM image runs from 0x24008000 with its stack in DTCM. Both
caches were disabled (CCR 0x00040200). BOOT0 stayed asserted through
each software reset. The first firmware revision could lose its last result
word at reset. The verified version writes a second copy farther along in
RAM, reads back the first and waits before requesting reset.

`Firmware.Stm32h723Dfu` runs the same image offline through SYSRESETREQ
and compares SMUAD (23), UDIV (17), SVC IPSR (11), restored r2 (16) and the
configured CPUID with the capture. It checks all three DWT deltas against the capture.
The following deltas include counter reads, with the ROM bootloader's clock
configuration on silicon. The [register capture](../hw/captures/stm32h723-state.csv)
shows RCC_CR 0x4025, RCC_CFGR 0 and RCC_D1CFGR 0, consistent with the
undivided internal 64 MHz oscillator. The frequency was not measured externally.

| Probe | STM32H723 cycles | Fluffy cycles |
|---|---:|---:|
| Adjacent counter reads | 1 | 1 |
| 16 dependent additions | 15 | 15 |
| SVC including handler and return | 48 | 48 |

### Hardware comparison

The [batch runner](../hw/stm32h723/README.md#repeated-measurements-over-usb)
loads the same RAM image on the board and in Fluffy. It returns to the USB
bootloader without requiring BOOT0 again. A row must match in all five sweeps.

The ROM leaves CONTROL.FPCA set. The first SVC uses EXC_RETURN 0xFFFFFFE9
and reserves 104 bytes of DTCM, with FPCCR.LSPACT set inside the handler.
The GDB and CTest replays set CONTROL to 4 to reproduce this handoff. The
frame probe explicitly selects each save mode. The handler and vectors stay
in AXI SRAM, the stack starts at 0x20020000, and both caches are off.

| Functional image | Matching words | Coverage |
|---|---:|---|
| [Integer](../hw/captures/stm32h723-integer.csv) | 48/48 | Division, DSP, flags, branches, unaligned and exclusive memory operations |
| [Context](../hw/captures/stm32h723-context.csv) | 48/48 | MVFR, FPv5-D16, FPSCR, nested SysTick, tail-chained PendSV, deferred and eager FP saves |

The core timing configuration records results at 0x20002000 in DTCM and
copies them to AXI SRAM only after all measurements. Directly recording each
sample at 0x24009040 in AXI SRAM adds contention. Both configurations have
their own captures and offline replay tests.

| Timing image | DTCM results | AXI results | Remaining AXI differences |
|---|---:|---:|---|
| [Main](../hw/captures/stm32h723-batch_dtcm.csv) | 48/48 | [43/48](../hw/captures/stm32h723-batch.csv) | Wide ADD, NOP and SVC |
| [Split SVC](../hw/captures/stm32h723-split_dtcm.csv) | 48/48 | [45/48](../hw/captures/stm32h723-split.csv) | Entry and return |
| [ITCM code](../hw/captures/stm32h723-itcm_dtcm.csv) | 48/48 | [43/48](../hw/captures/stm32h723-itcm.csv) | Single and consecutive SVC |
| [FP frames](../hw/captures/stm32h723-frames_dtcm.csv) | 48/48 | [37/48](../hw/captures/stm32h723-frames.csv) | Basic, deferred and eager frames |

The split handler measures the following cycles, including the DWT reads.
Each pair is stable across all eight instruction offsets with DTCM results.

| Frame | Entry | Return |
|---|---:|---:|
| Basic | 27 | 19 |
| Extended with deferred save | 27 | 18 |
| Extended with eager save | 28 | 22 |

The M7 model tracks selected paired instructions, register forwarding,
multiply dependencies, load overlap and the effect of preceding NOPs on
issue slots. The fetch model estimates the available instruction bytes after
stores. These probes have their vectors and handler in AXI SRAM, and
[Cortex-M7 exceptions](#cortex-m7-exceptions) has the times with them elsewhere.
Direct DTCM transfers of an eager frame charge eight pairs for S0 to S15.
Indirect bus transfers still serialize each word. Many other instruction
latencies, including FP arithmetic, inherit M4 estimates.

M13's cycle agreement holds for the documented DTCM recording configuration.
The shared-AXI tests pin the model's unresolved values so a further regression
fails CTest. The strict comparison still reports every difference. General
AXI arbitration remains unverified, and [flash](#flash-wait-states) was measured later. The same probes with
the caches on are [below](#the-recorded-probes-with-the-caches-on). The H723 profile models RAM and the core, without vendor peripherals.

### Cortex-M7 exceptions

What entry and return take was measured on the STM32H723 for some 1,170 combinations of where
the vectors, the handler, the stack and the code are, what runs before and after, and how the
handler returns. The cycles are from a read of `DWT_CYCCNT` just before to one just after:

| | Cycles |
|---|---:|
| `SVC` to its handler, all in TCM | 19 |
| Vector table in AXI SRAM | 4 more |
| Handler in AXI SRAM | 4 more |
| Entry with floating-point state saved at once, wherever they are | 27 or 28 |
| A store that pends PendSV or an interrupt, to its handler | 3 less than `SVC` |
| From one handler to the next, both in TCM | 13, and the same 4 for each |
| `BX LR` to ITCM, with a basic frame in DTCM | 14 |
| `BX LR` to AXI SRAM, with a basic frame in DTCM | 19 |

- After the store that pends an interrupt, instructions go on for about 4 cycles more than on the
  Cortex-M4, while entry itself is shorter. A divide that is not over by then is given up, and
  starts again after the handler.
- An exception return with `POP` or `LDR PC` starts as its last word arrives, and loads two
  words in a cycle.
- A return cannot read the frame until it has been written, which only a handler of a few
  instructions in TCM notices.
- With the stack in AXI SRAM entry is no slower, as the store buffer takes a basic frame as it
  would a `PUSH` of eight registers. The return takes PC and xPSR from there if they are still in it,
  17 cycles to ITCM. If they are not, the frame is read: 5 cycles more if it starts in the first half
  of a line of 32 bytes, 10 in the second, and as long as what is being written makes it wait. So what
  the handler stores decides how long its return takes. A store buffer that is full as a handler in
  ITCM returns is emptied first.
- The vector and the first line of a handler in AXI SRAM, and the line that a return goes to, wait for
  a write that has started there. The first line read after a store takes a cycle more. So a store
  some 130 cycles before an exception, which is when it is written, can cost its entry 1 to 4 cycles.
- A frame in DTCM needs a place in the store buffer like any store there. If four doublewords wait for
  AXI SRAM it makes the oldest line go, and the first read then waits for that. With SP at the very end
  of DTCM, as many programs start, three are enough: see `STRD` below. With code in AXI SRAM,
  the line after the one that was running has been read by the time the frame is written.

`M7Cycles.ExceptionEntryAndReturn`, `M7Cycles.InterruptsLetInstructionsFinish`,
`M7Cycles.FramesInTheStoreBuffer`, `M7Cycles.ExceptionsMeetWrites` and `M7Cycles.FramesNeedRoom` hold
the board's numbers. Most combinations are exact. Of entries and returns with code in ITCM while a line of one or four
doublewords is written (`h3.py`), 1,201 of 1,248 are, where it was 821. With two or three
doublewords (`h4.py`) it is 719 of 780, where it was 438. Up to 16 `SVC`s in a row that each store
their results as the timing probes do (`h5.py`) are exact in 680 of 748, where it was 395. It was 744
before the line after an `SVC` was read ahead of the frame, which made `h3.py` with code in AXI SRAM
exact in 1,154 where it was 1,042: one of the 16 is now a cycle early, and those after it with it. Of 600
entries and returns after random stores, loads and reads of the counter, with code in AXI SRAM, which
were measured once the rules were chosen (`holdx.py`), 459 are exact and 561 within a cycle. Those that
are not:

- Handlers with their stack in AXI SRAM that push and pop. Most are within a cycle or two now, where
  they were up to 24 too quick. With seven to nine registers they can still be up to 15 cycles off.
- A `DSB` in such a handler: 1 to 3 cycles, and up to 12 with a frame that starts a line. A store
  to the frame itself a few cycles before the return: 15.
- A frame with floating-point state saved at once goes to AXI SRAM without the store buffer.
- An `ISB` straight after the store that pends an interrupt, without the `DSB` that belongs between
  them: 3 or 4 cycles too slow. An interrupt let in by `CPSIE`: 2 or 3.
- A `PUSH` and `POP` running as the interrupt comes: 4 cycles on the way in and out.
- Vectors, handler and frame all in AXI SRAM: up to 4, as they meet there.
- A `VSQRT` that is still running as an `SVC` comes, which the board waits for: 13.

Waking from `WFI`, a more urgent interrupt that comes during entry, one that comes during a return,
and SysTick reaching zero use these rules but were not measured on this core.

### Cortex-M7 pipeline work

`src/core/m7_pipeline.hpp` models the Cortex-M7's pipeline for all its
code. Every rule and number in it was measured on an STM32H723 (r1p2)
with its caches off, by the scripts in
[hw/stm32h723/lab](../hw/stm32h723/lab/README.md). The core decodes and
runs an instruction as before, and the pipeline says in which cycle it
issued:

- Two instructions issue at once, in order, if their classes, operands
  and memories allow it. Each result has a latency, and each operand a
  time at which it is read.
- The branch target cache has four sets of 16 ways, replaced in order. A
  wrong prediction costs 4 cycles, or 6 if it was found out late. An entry is there 7
  cycles after its branch. If the branch runs again before that it gets a second one, which
  takes a place too and is the one found from then on. The exception is a second time that is
  not taken and was fetched 4 cycles after the first, as soon as it could be: a loop within a
  doubleword that runs twice keeps to its first entry.
- DTCM is written through two store buffers, one for each word of a
  doubleword. A load of what is still in them starts again, a cycle later
  for each earlier store that the same buffer still holds, however many words
  each stored. If it was to issue
  with the store itself it loses one more, unless three or more wait, and
  comes back alone. While a byte or halfword is written it tries again every
  other cycle.
- ITCM has one port. A load from it takes the place of a fetch, and two
  that clash follow each other.
- AXI SRAM gives code in lines of 32 bytes, a doubleword a cycle, with 5
  cycles between one line's last and the next one's first. The next line
  is asked for when there is room for it, which goes by the bytes and by
  the instructions that wait, so a stream of 16-bit instructions gets one
  in 8 or 9 cycles. There is room once the last instruction that begins in
  the first doubleword of the line before is among the next four to issue. The
  two instructions after a divide leave the queue with it, so the next line can
  come while they wait for the result. After a divide that waited for
  another divide they do not. The second doubleword of a line also waits until the
  second of the line before is nearly through the queue, so it is a cycle
  late if the first 16 bytes of that line hold seven instructions or more. If a write
  delays the line, that cycle comes on top.
  All 256 ways to fill a line with `NOP` and `NOP.W` take the board's cycles.
  When a loop within a line ends,
  the line is still there: a branch to another line waits only for the
  doubleword that the branch ends in, not for the rest of the line.
- A load from AXI SRAM takes 5 cycles more than one from DTCM and blocks
  what follows, and the first after a store takes one more. When code comes from
  there too, a load waits for the line that is being read if its last bytes come
  less than 3 cycles later, or 4 if the line came when nothing was left to issue.
  One that issues up to 4 cycles after them is read before the next line, whose first
  bytes then come 10 cycles after them, and not 5. A second load does not hold that
  line up again: it waits until a cycle after its first bytes. A line is read when
  AXI SRAM is free, even if there is no room for it yet. A load of several
  registers takes 5 or 6 more for each further line of 32 bytes it goes on in,
  by whether it starts at an even word, but none for a line that comes from the store buffer.
- A load of what the store buffer still holds, up to four doublewords, takes it from
  there, 2 cycles after it was stored at the earliest. When a line has to go, its
  doublewords leave in the order they were stored, one by one. A load of one that has
  left waits until the line is written.
- Stores to AXI SRAM wait, those to one line together. A timer that starts
  with the first of them ticks every 64 cycles, and a line is written on
  the second tick after its first store. Four doublewords can wait. A store
  that finds no room, even one to DTCM, makes the oldest line go, a cycle later for each
  doubleword it has and at least 4 cycles after the last store to it,
  and for two cycles each store takes a place of its own. `STRD`, `PUSH` and `STM` store a
  doubleword a cycle, and make a line go when they take the fourth place, not
  when they need a fifth. A store can join
  any line that still waits. One to a line that was made to go follows it at once
  until 2 cycles after that line is written, which is when a load could read it. A store to
  DTCM asks for its place as soon as it could issue and its address is there, even if it then
  waits for its data or cannot issue as the second of two, but only one asks in a cycle.
  What memory a store goes to is first taken from its base register. If that is outside DTCM, as
  when it points to its end, an `STRD`, `STM` or `PUSH` to DTCM asks like one to AXI SRAM, so it makes
  a line go when three doublewords wait. A line that the timer sends sooner goes
  then. The memory is busy
  for a cycle for each doubleword, or two if only part of it was stored.
- `VLDR` and `VSTR` go through the same pipeline as `LDR` and `STR`, and `VLDM`, `VSTM`,
  `VPUSH` and `VPOP` as the multiples of core registers. What an instruction calculates
  can be stored 2 cycles before another could use it. The times of FP arithmetic
  are still estimates from the Cortex-M4.
- A conditional branch or an `IT` block issues at least 2 cycles after a `MULS`,
  even if another instruction has set the flags since. `ADC`, `SBC` and `RRX` do
  not issue with an instruction that sets C. 16-bit instructions in an `IT` block,
  other than comparisons, set no flags.
- A 16-bit `MOVS` from a register gives its result early, as `MOV.W` does.
- `MRS`, `MSR`, `CPS`, `DSB` and `DMB` wait for what is before them and
  take 4 cycles by themselves.

Code in other memories was not measured. Its register instructions use the
same pipeline, but its loads and stores take the time that the bus gives
them. Wherever a run of the emulator stops and starts again, the cycles
are the same, which `M7Cycles.InSlices` tests.

An instruction that has to wait for the rest of the system, such as a system register access that a
hook sees, a write to AIRCR or a `SEV`, issues once and goes on from there, so neither the wait nor a
hook changes the cycles. `SystemHook.DoesNotChangeCortexM7Timing` tests it. One difference is left: a
run that stops at every cycle can enter a handler a cycle later, with or without a hook.

The mixed firmware has a RAM-only DFU image with ITCM code, DTCM data and
stack, and a checksum. Five board runs each took 114,446,418 cycles. The
model takes 114,447,391, which is 0.00085% more, within the 0.001% that
M14 allows. The reference capture identifies the image by its SHA-256.
Of the [image that times each phase](../hw/captures/stm32h723-mixed-phases.csv),
generating values is exact and the others are within 0.003%.

Probes that match the board in all five sweeps, of 48:

| Probes | Results and stack in AXI SRAM | In DTCM |
|---|---:|---:|
| Batch | 46 | 48 |
| Split entry and return | 46 | 46 |
| Exception frames | 43 | 48 |
| Code in ITCM | 44 | 48 |
| Context, integer | 48, 48 | |
| Pipeline, flow | | 47, 46 |

M14 allows 1 cycle, and all that differ do so by no more than that. The last to be was the second
pass of `loop2`, which was off by 5: a wrong prediction that the board does not make. `entry_off6` was off by 4 while copies of it were exact in the
lab: only the probe's own stack is at the very end of DTCM (`e1.py`). The CTest replays hold every probe to the board's value, or to its known difference, and fail on
any other. Also not
modelled: a return with `LDR PC`, wrong by up to 7 cycles,
and the time of loads from memories other than TCM and AXI SRAM.

Code that is read from AXI SRAM while a store is written there waits for it, and
how the two meet is not exact yet. A doubleword that is stored only in part costs more: AXI SRAM has
error correction for each 64 bits, so it is read, changed and written (ST's
AN5342). When the stores themselves were timed, with code in ITCM and up to two
lines waiting, the model wrote nearly every line in the board's cycle. One case
with three lines differed, and one with a store within a few cycles of a line
that had just gone.

300 random orders of 3 to 14 stores to one, two or three lines
were off by 418 cycles and 118 were exact. They were measured after the
rules for joining a line that waits and for following one that goes, which took them
from 631 and 98 to 467 and 121. The rules for transfers of several registers did the rest.
Three lines or stores in consecutive instructions are often off by 1 to 3 cycles.

Loads and stores of several registers in AXI SRAM were measured alone, in pairs, in
patterns and in handlers. Alone, at each place in a line, 600 of 608 are exact and the
others a cycle off. 300 random sequences of `PUSH`, `POP`, `LDR`, `LDRD`, `STR`, `STRD` and
`NOP`, measured after the rules were chosen (`hold.py`):

| Code | Exact | Within 1 cycle | Off by, in all | Largest |
|---|---:|---:|---:|---:|
| In ITCM | 173 | 235 | 395 | 21 |
| In ITCM, before the rules | 31 | 130 | 1,134 | 21 |
| In AXI SRAM | 64 | 147 | 752 | 25 |
| In AXI SRAM, before the rules | 54 | 114 | 1,323 | 25 |

The rules for how loads meet lines of code came later, and were judged by 300 new
sequences in AXI SRAM: 87 are exact and 172 within a cycle, off by 692 cycles in
all, and 21 at most. Without those rules it is 77, 144, 797 and 20.

How soon a line goes that a store makes go was measured by what it costs the code around it
(`c5.py` to `c7.py`), which made `nop16` and `nop32` of the batch exact. On random sequences
measured after that, it changes little: 88 of 300 are exact in AXI SRAM and 189 in ITCM,
where it was 86 and 188, and with an exception (`holdx.py`) 479 of 600 as before, and 525
where it was 524. Transfers in AXI SRAM as patterns of stores (`m6.py`) got worse, 168 of 603
instead of 180.

Single loads and pairs of them at each place in a line, among `NOP`s (`c1.py`), are exact in
934 of 1,344 cases and off by 662 cycles in all, where it was 543 and 2,355. After
streams that issue in other ways (`c2.py`) it is 666 of 768 and 197 cycles, where it was
525 and 822. These two sets were used to find the rules. `M7Cycles.AxiCodeAndLoads` holds
numbers from another placement, measured afterwards, of which 70 of 72 are exact.
One set got worse, pairs of transfers (`m2.py`) from AXI SRAM: off by 725 cycles instead of 697.

What is left is mostly in long runs of `PUSH`, and in code that shares AXI SRAM with
its data. After a store, a load among lines of code is still off by a cycle or two for most.

After 16-bit instructions in ITCM, or an instruction that waited for a divide, a
run of 32-bit ones can lose a cycle, once, that the model does not. It depends on
where the run starts: one that starts 4 bytes into a doubleword lost none. The
queue there holds four doublewords (Arm's DDI 0489F), and the model counts 12
instructions instead. A rule like that for AXI SRAM, with room for another
doubleword once the fourth before it is among the next four instructions to issue,
explains most of these runs: 770 patterns of 16-bit and 32-bit code were off by 80
cycles instead of 230. It is not in the model, as it did not help other code. 300
new random mixes were off by 49 cycles with and without it, and 300 with a loop and
a forward branch by 342 instead of 332, before the rules for flags.

Most of what the model was off by in loops was a branch just after a `MULS`. 300 new
random loops, with more kinds of instructions, are off by 140 cycles since the rules
for flags, and 255 are exact. Before them it was 358 and 205. Of what is left in ITCM,
the board is up to 3 cycles slower in the first passes of a loop of 32-bit
instructions, and a branch after an `IT` block with a 16-bit `MUL` can take a cycle
more. Fetching at most a cycle ahead over a taken branch explains about half of the
former, but made random loops worse, so it is not in the model.

240 random sequences of stores to AXI SRAM and to DTCM, half of those with a base at its end, and an
`SVC`, half with the stack there, were measured after the rules for that were chosen (`holde.py`). Of
their 480 entries and returns 390 are exact with code in ITCM and 327 with it in AXI SRAM, off by 137
and 272 cycles in all. Before it was 384 and 320, off by 174 and 313. Not modelled yet (`e2.py`): two
single stores with a base at the end of DTCM make a line go too, and a store just after a load from AXI
SRAM asks for its place while that load still waits.

300 random mixes of code in AXI SRAM, 200 of them with divides, measured after the
rule for when there is room for the next line, are off by 88 cycles and 223 are
exact. Before that rule it was 136 and 200. After three divides that wait for each
other a line can still be 4 cycles off.

300 random mixes with stores to AXI SRAM, measured after the rules were chosen,
ran once more with the stores in DTCM. What AXI SRAM adds is 828 cycles on the
board in all. The model is off by 244 of them, and 167 mixes are exact. Before
it had these rules it added nothing. The mixes themselves are less exact, off by
323 cycles even with DTCM, and 133 of them are exact.

300 random mixes of word loads and stores to the same few words of DTCM, also
measured after the rules for loading what was just stored, are off by 38 cycles
in all, and 286 are exact. Before it was 271 cycles and 174 mixes. With bytes and
halfwords too, 253 of 300 are exact and the others are off by 126 cycles, against
188 and 231 before. With the code in AXI SRAM, a load of the word just stored, or
of another, was put at 18 places in a line, after one to three stores: 316 of 324
are exact and the others are a cycle off. `pair6` is 1 cycle long since the rule for a line's second
doubleword.

Of 400 random short loops, some in or after another, measured from the first time they run
after the rules for that were chosen (`holdb.py`), 391 are exact the first time and 366 the second,
off by 44 and 162 cycles in all. Before it was 344 and 336, off by 376 and 562. Not modelled: if a
branch has two entries, their places in the set decide which is found, and for about one in 16 it is
the other (`b2.py`). The model does not know where in the set the board starts, as its ROM has run
before. That, and loops with four instructions between the flags and the branch (`b1.py`), can make
the second time a loop runs up to 11 cycles off.

Loops that lie across two doublewords up to
2, and the first pass through code after the branch target cache is cleared
up to 28.

When the next line is asked for is a rule that fits, not one that is known.
Of 300 random mixes of 12 instructions, measured after the rule was chosen,
196 take exactly the board's cycles. The rule before it got 102. Most of the
others are off by a cycle or two, and the worst by 9.

None of the errata that apply to this core (r1p2) explains a difference in
time: not ST's ES0491 rev 9, nor Arm's SDEN-1068427 version 8. One is not
modelled, 1315869: a load just after a `STREX` can return an older store to
the same address, one that came between the `LDREX` and the `STREX`.

The model is too slow to run for each instruction. `m7::Pipeline` packs its
state, relative to the current cycle and without what no longer matters, and
remembers which state each step led to. Addresses and the branch target cache
are kept apart, as they change each time round a loop. Where too little
repeats, the model runs by itself. The cycles are the same either way, which
`M7Pipeline.RemembersExactly` tests with random loops. See
[throughput measurements](PERFORMANCE.md#m14-cortex-m7-throughput).

### Cortex-M7 caches

A board file can give the M7 caches, as the STM32H723's does with 32 KB each. Until M18, a write that turned them on
was dropped, and the registers that describe them read as zero.

- `CLIDR`, `CTR`, `CCSIDR` and `CSSELR` read what the TRM (DDI 0489F, tables 3-1, 3-5 and 3-7) gives for the sizes.
  Without caches, `CLIDR` and `CCSIDR` are zero, and `CCR.IC` and `CCR.DC` cannot be set.
- `CCR.BP`, bit 18, always reads as one on an M7, as on the STM32H723.
- `CACR` keeps `SIWT`, `ECCDIS` and `FORCEWT`, and is zero at reset, as on the STM32H723. `SIWT` and `FORCEWT` decide what is
  cached and written back.
- The operations that clean and invalidate only change what is in the caches in time. No data is kept there: every master sees what was written at once, so there is never stale data.
  Firmware that forgets to maintain the data cache works here and can fail on the chip. So does one that
  invalidates lines it has written, which loses them on the chip. Both are reported: see [stale data](#stale-data).
- A cache that is on changes the cycles of code and data in AXI SRAM, and in flash if the board file gives its wait states, and of no other memory: see [below](#the-caches-in-time).

`tests/firmware/cache_m7.c` finds, turns on, maintains and turns off both caches as vendors' start-up code does.
The lab's `k1.py` ran three times on the STM32H723 on 2026-12-26, from ITCM, and gave [this capture](../hw/captures/stm32h723-caches.csv).
The cache registers above read the same on the board. `k2.py` and `k3.py` then measured the caches in time, for code and data in AXI SRAM. Each of their
three runs gave the same ([data](../hw/captures/stm32h723-dcache.csv), [instructions](../hw/captures/stm32h723-icache.csv)):

- **Hits** cost what TCM does. Code that is in the instruction cache took ITCM's cycles in all 44 blocks but one, which was 3 slower
  the second time and exact the third. Loads that hit took DTCM's in the five blocks that have them.
- **A load that misses** takes 7 cycles by this measure, as every load does with the cache off. It gets its own doubleword first, and the others of the
  line follow one a cycle, in order and round to the start. A miss in another line takes 6 more, whether or not the first line is complete.
- **A line of code that misses** takes 11 cycles, against 8 with the cache off.
- **Stores** issue as with the cache off. One word in each of many lines costs 6 cycles a line from the seventh on. A load from a line that a store
  missed waits for the whole line if it comes 6 cycles after the store or later: until 15 cycles after for that line, and 18 for another.
- **Lines written whole** in a row, as by `memset`, are not in the cache afterwards, not even the first, and take about what they do with the cache off.
- **Lines pushed out** cost nothing if they are clean. If they are dirty the first two misses in a row cost no more, and each after that 10 cycles instead of 6.
- **Which line goes** from a full set differs between runs, so the replacement is not simply the oldest or the least used.
- **Attributes**, set by the MPU: shared memory is not cached. Write-through and write-back without write-allocate do not
  put a line in the cache when a store misses. A `DSB` after a store that hits takes 23 cycles with write-through, 15 with write-back, and 16 with the cache off.
  A load just after a store to Device memory takes 17 cycles.
- `DCCMVAC` leaves a line in the cache. `DCIMVAC` and `DCCIMVAC` drop it.

`k4.py` to `k6.py` then measured [stores that hit](../hw/captures/stm32h723-cache-stores.csv), as those do not take DTCM's cycles:

- The store buffer has places for four doublewords. A whole one gives up its place 6 cycles after it was stored. One that was stored in part has to be read first,
  and takes 9. It does not go by itself, but waits for the rest: for as long as that takes, a `DSB` after it takes 4 cycles more, and `STM` of eight registers
  after two of them 3 more. Once all four places are taken, those of the two oldest that are not whole go.
- A load waits until 2 cycles after a store to the same doubleword, even to the other word of it, unless the two issue together.

#### The caches in time

`src/core/m7_cache.hpp` has what is in the caches (`Tags`) and what an access waits for (`DataCache`, `StoreBuffer`), outside the pipeline's remembered states. The pipeline gets
an access that hits at an address of its own, and otherwise a cycle before which it cannot issue and how much later it then is. It does know whether a line of code is in
the cache, as that is part of how it fetches. The oldest line of a set makes room for a new one.

The caches are only looked at in the core's careful run loop, which a cache that is on selects. The other loop hands over to it when firmware turns one on.
With the caches off, the mixed benchmark keeps its 114,447,391 cycles and takes no more host instructions than before M18.

With code, data and stack in AXI SRAM and both caches on, the mixed benchmark took the board 114,843,715 cycles in two of [three runs](../hw/captures/stm32h723-mixed-cached.csv) and 11 more in the other.
Fluffy takes 114,943,964, 0.09% more. The test `stm32h723_mixed_cached` allows 0.5%. By phase, sorting takes 0.21% more and the others differ by less than 0.2%.

`k7.py` makes random sequences of 12 to 60 instructions. Of 240 that were measured after the rules had been chosen (seeds 990017 and 990018), the runs that found
everything in the caches took 0.3% more cycles in total than on the board. 47% of them were exact and 84% within 2 cycles, and the errors added up to 4.6% of the cycles. The first runs, with nothing in the caches,
took 0.7% fewer in total, but their errors added up to 8%: a sequence that runs once can be off by 20 cycles or more.

##### Exceptions with the caches on

`k8.py` to `k12.py` measured [entry and return](../hw/captures/stm32h723-cache-exceptions.csv) with the vectors, the handler, the stack and the code in AXI SRAM or tightly coupled memory:

- The vector and the handler both come through the instruction cache. If they hit they cost what they do in tightly coupled memory, and entry is a cycle shorter
  if both are cached and the frame is a basic one, or none, as in a tail-chain. Each line that misses costs 4 cycles, and both 4 more. If the frame's lines then have to be filled as well,
  that takes 3 more for one and 9 for two.
- A frame in the data cache is written and read back as in DTCM, but it waits up to 4 cycles for room in the store buffer, and `POP {PC}` returns 2 cycles sooner.
  With room for floating-point state entry hides that wait. A frame whose floating-point registers are stored at once takes 35 cycles to enter, against 27 in DTCM.
- A return to code in the instruction cache takes a cycle more than to ITCM after a basic frame, and one less after a frame with room for floating-point state.
  A frame that is no longer in the cache costs 6 cycles for one line and 8 for two, or 10 if the code misses too.
- An interrupt gives up a `DSB` that waits for the store buffer, which runs again after the return.

`k10.py` makes them at random. For 160 that were measured after the rules had been chosen (seed 660003), from ITCM and from AXI SRAM, all runs but the first had
entries within 2 cycles for 98% and returns for 93%, with errors that add up to 1.4% and 3.5% of the cycles. The first runs, with empty caches, are worse: from AXI SRAM entries
take 7% too few in total, and single entries and returns can be off by some 20 cycles.

These also gave two rules that hold with the caches off. An `MRS` or the like that starts a handler waits until a cycle before the frame is written.
An `SVC` whose frame has no room for floating-point state can be returned from a cycle sooner than one that has.

##### The recorded probes with the caches on

`capture.py --cached` runs the five sets of 48 probes with their code, data and stack in AXI SRAM and both caches on, five times each. The first finds the caches empty.
Two runs of each on the board gave the same.

| Set | Exact in the other four | First, furthest off |
|---|---|---|
| [Batch](../hw/captures/stm32h723-batch_cached.csv) | 47 of 48 | 5 cycles |
| [Split](../hw/captures/stm32h723-split_cached.csv) | 48 of 48 | 1 |
| [Frames](../hw/captures/stm32h723-frames_cached.csv) | 48 of 48 | 1 |
| [Pipeline](../hw/captures/stm32h723-pipeline_cached.csv) | 44 of 48 | 5 |
| [Flow](../hw/captures/stm32h723-flow_cached.csv) | 33 of 48 | 5 |

The tolerance is 6 cycles for the first sweep, and none for the others except for 20 probes whose cycles the tests pin. Twelve of those store or push a few words to the same place
again and again, where Fluffy takes up to 6 cycles more than the board. The rule behind that is not known.

What is not modelled:

- A `DSB` or `DMB` right after an exception return takes a cycle less than on the board (`k12.py`), with the caches on or off. If the stack is in AXI SRAM
  and the data cache is off, it takes 2 more after a frame with room for floating-point state and 15 more after a basic one, as Fluffy waits for the frame to be written.
- The first return from a handler that ends in `MRS` and `BX` can take the board some cycles more than later ones (`k11.py`).
- Only AXI SRAM, and [flash](#flash-wait-states) with wait states, are cached in time. The other SRAMs and external memory take what they do with the caches off.
- `ACTLR` does not change when lines written as a whole stay out of the cache.
- Cleaning a line takes no time by itself.

##### Flash wait states

`flash-wait-states` in the board file, 0 to 15, has the core time what it reads from flash, in the 2 MB from `0x08000000`. Without it flash takes no time of its own, as before.
The lab wrote its code and data to the last sector of the STM32H723's flash and measured them on 2026-12-26 at 64 MHz, with 2 to 7 wait states set in `FLASH_ACR`
([blocks and loads](../hw/captures/stm32h723-flash.csv), [pairs](../hw/captures/stm32h723-flash-pairs.csv), [exceptions](../hw/captures/stm32h723-flash-exceptions.csv)). With WS wait states:

- **Flash is AXI SRAM with WS - 1 more cycles for each line** of 32 bytes. Code takes 7 + WS a line, and a load 5 + WS longer than one from DTCM. What a cache has costs what it does for AXI SRAM.
- **The line read last** is still at hand, for one more read or many: a load from it takes a cycle less than from AXI SRAM, whatever the wait states. Code and data share that one line.
- **Flash and AXI SRAM are read side by side.** Code from one does not wait for loads from the other, and a load from AXI SRAM that issues together with one from flash adds 3 cycles to it.
- **A load from flash takes the place of a fetch from ITCM**, as one from ITCM does, even if it hits the data cache. It holds up that fetch by one cycle at most.
- **A vector or a handler's first line** in flash adds 3 + WS cycles to entry, or 3 for a vector in the line read last. An exception stops the lines of code that are read ahead, but
  a line that was started is read to its end before a vector or a handler can be, if either comes from flash. That added up to 7 cycles.
- **A return to code in flash** takes WS - 1 more than one to AXI SRAM, and 3 less than that if the frame is read from AXI SRAM meanwhile.

The model was judged on 80 random sequences with loads, stores, literals and branches (`f2.py`, seed 770002), measured after the rules for them had been chosen. Of the second and third runs, with 2, 4 and 7 wait states:

| Code | Caches | Exact | Within 2 cycles | Cycles in total | Sum of errors |
|---|---|---|---|---|---|
| Flash | both | 102 of 160 | 149 | 1.8 to 3.0% fewer | 3.3 to 4.5% |
| Flash | instructions | 49 to 54 | 91 to 115 | 2.3 to 4.8% fewer | 2.7 to 5.0% |
| Flash | none | 8 to 21 | 30 to 79 | 3.6% more to 5.5% fewer | 5.1 to 7.2% |
| ITCM, loads from flash | none | 88 to 90 | 146 | 0.5 to 0.7% fewer | 1.1 to 1.6% |
| ITCM, loads from flash | data | 72 to 73 | 132 to 133 | 3.7 to 4.5% fewer | 6.1 to 6.9% |

First runs, which find the caches empty, are off by up to 11.5% in sum. Exceptions were judged with 6 wait states and the `SVC` elsewhere in its line (`f4.py`, `SHIFT=3`): once
they repeat, all 456 entries with the instruction cache on are exact, and 195 of 228 with both caches off, the others within 2 cycles.

What is not modelled: `FLASH_ACR`, so firmware that changes its wait states keeps the cycles of the board file's. Programming and erasing. A core clock of twice
the bus's, see [other clocks](#other-clocks). The probes changed `FLASH_ACR` as they ran, and with 7 wait states that made code with loads from AXI SRAM slower than it is without the change.

##### Other clocks

The lab repeated its blocks and loads with other clocks on 2026-12-26 (`r1.py`, [results](../hw/captures/stm32h723-clocks.csv)). The STM32H723's core may run at twice the clock of the AXI bus,
and has to above 85 MHz at its default voltage and above 275 MHz at its highest.

- **The frequency does not matter.** With both at 84 MHz each of 344 sequences took the cycles it takes with both at 64 MHz, except one first load a cycle apart that differs from run to run too.
  With the core at 168 MHz and the bus at 84, 512 of 516 took those of 64 and 32 MHz, and the others had a first run a cycle apart.
- **The ratio does.** With the core at twice the bus's clock and both caches off, a load from AXI SRAM takes 10 cycles instead of 6, and a line of code 14 instead of 8. Each wait state of flash adds 2 cycles
  instead of 1. What hits a cache costs the same.

Those numbers fit 2 cycles of the core and then 4 of the bus for a load, or 6 for a line. Voltages above the default, and so more than 170 MHz, were not measured.

`bus-divider = 2` in the board file has the core take the cycles of such a bus. It is a setting because Fluffy does not follow what firmware writes to the clock registers. The rules come from the lab's probes at
64 and 32 MHz ([results](../hw/captures/stm32h723-half-bus.csv)), and are those for one clock with other numbers, except for these:

- **Whichever was asked for first goes first**, a load or the next line of code. At one clock the line that is being read goes first when it is nearly there. A load that is ready 12 cycles or more before the next
  line would come goes before it, and that line then comes 18 cycles after the load. Otherwise the load starts with the line's first bytes.
- **The first 128 KB of AXI SRAM are slower to fill the data cache**, up to `0x2401FFFF`. Lines that miss one after another take 12 cycles each there, and 10 in the rest, for loads and stores alike (`k13.py`).
  Without the cache there is no difference. Whether lines of code differ was not measured.
- **What starts on the bus waits for one of its cycles.** Which of the core's cycles those are differs from image to image on the board, so some sequences take a cycle more or less there than in Fluffy.
- **Lines of an exception frame go before the handler.** If the code that is interrupted is in AXI SRAM as well, each line of the frame that has to be filled makes the first entry 12 cycles longer.

The other numbers were fitted together, so one of them alone is not always something that could be measured. They are in `slow_bus` and `slow_cache` in the sources.

The mixed benchmark with its code, data and stack in AXI SRAM and both caches on took the board 114,843,884 cycles in each of [three runs](../hw/captures/stm32h723-mixed-cached-half-bus.csv) at 64 and 32 MHz.
Fluffy takes 114,943,612, 0.09% more. That was worked out before the board had run it, and the test `stm32h723_mixed_cached_half_bus` allows 0.5%. It says little about misses, as nearly everything hits.

Random sequences that no rule was fitted to say more. Errors are added up without their signs:

| Sequences | Exact | Within 2 cycles | In total | Errors |
|---|---|---|---|---|
| `k7.py`, seed 880101, all in the caches | 54% | 88% | -0.1% | 4.5% |
| the same, first runs with nothing in the caches | 8% | 26% | -1.7% | 8.6% |
| Exceptions, `k10.py`, seed 660101, repeated | 63% | 93% | +0.9% | 2.5% |
| the same, first two times | 24% | 48% | -10% | 13.5% |

So code that runs more than once is about as good as at one clock, and an exception's first entry with cold caches is the weakest: it can be 50 cycles short. The gaps that the rules for one clock leave, such as a
return whose frame was dropped from the cache, are there too and about twice as long.

##### Exit of M18

The tolerance is 0.5% for the mixed benchmark, and 2% of the cycles in total for each kind of timing probe, with code and data in AXI SRAM and both caches on.
It is about totals: how far off single ones can be is in the sections above.

| Measured | AXI bus at the core's clock | At half of it |
|---|---|---|
| Mixed benchmark | +0.09% | +0.09% |
| Random sequences, all in the caches | +0.3% | -0.1% |
| Random sequences, nothing in the caches | -0.7% | -1.7% |
| Exceptions, repeated | entries +0.1%, returns +2.0% | +0.9% |
| Exceptions, first ones | **entries -7%**, returns +1.0% | **-10%** |
| Recorded probes, repeated: batch, split, frames, pipeline | -0.1 to +0.1% | not measured |
| Recorded probes, repeated: flow | **+3.5%** | not measured |

Those in bold are outside the tolerance, and are the known gaps:

- The first exceptions, which find the caches empty, take too few cycles.
- Storing or pushing to the same place again and again takes up to 6 cycles too many. That is what puts the flow probes over.

Flash is not part of the exit. Its repeated sequences are off by up to 5.5% in total, see [flash wait states](#flash-wait-states).

The probe also showed that the board's MPU has 16 regions, as `mpu-regions` in its board file now says, and that `ITCMCR`, `DTCMCR`, `AHBPCR`, `AHBSCR`, `ACTLR`,
`ID_MMFR0` and `ID_MMFR2` are not zero, as Fluffy reads them.

### Stale data

Fluffy reports firmware on a Cortex-M7 that does not maintain its caches around DMA, or around code that it writes, while those caches are on. DMA is what a board's
[DMA controller](#the-stm32s-dma-controller) does, or what a host tells of. The program still gets the right data. What is reported can go wrong on the chip, but does not have to:

| What the firmware does | What can happen on the chip |
|---|---|
| Reads what DMA wrote after the core cached the line | The core gets the old data |
| Has DMA read what the core wrote and did not clean | DMA gets the old data |
| Writes to a cache line that DMA writes to as well, before the line is maintained | One undoes what the other wrote |
| Writes, invalidates without a clean, and reads or runs that, or has DMA read it | What was written is lost |
| Runs code that it or DMA wrote after the instruction cache had the line | The old code runs |
| Runs code that it wrote and did not clean from the data cache | The old code runs |

`fluffy run` prints a warning for each instruction and DMA stream, and at the end how many more cache lines there were. `fluffy test` has them
in the test's output, and `fail-on-stale-data` makes them a failure. In C there is `fluffy_hook_stale_data`, and in C++ `Board::on_stale`. A host that models a bus master itself
tells of what it reads and writes with `fluffy_note_dma`, or `Board::other_master`.

`src/core/m7_stale.hpp` keeps, for each byte of each line, whether the core wrote it and has not cleaned it, whether DMA has written it since the line was
cached, whether it was written and then dropped, and whether it was written since the instruction cache had the line. This is apart from the caches in time, and is for all memory that the MPU or the
default memory map has cached. A line that was cached stays so until it is maintained, as the chip does not always push out the same one. Maintenance by set and way counts once all four ways
of a set have been done. The core only looks at this while a cache is on. Then the cached mixed benchmark takes 7% more host instructions, on a board without DMA too, as a program that loads code does not need any.
With the caches off nothing changes.

Three programs make each mistake and then do it right. Each ran three times on the STM32H723 on 2026-12-27 with the same results: wrong data or old code after every mistake, and none where it was done right.
Tests run them in Fluffy, which reports each mistake and nothing else.

| Program | What it does | Results |
|---|---|---|
| [stale.c](../hw/stm32h723/stale.c) | Data and DMA from memory to memory | [stm32h723-stale.csv](../hw/captures/stm32h723-stale.csv) |
| [code.c](../hw/stm32h723/code.c) | Code that the core writes, with the data cache on and off, and that DMA writes | [stm32h723-code.csv](../hw/captures/stm32h723-code.csv) |
| [requests.c](../hw/stm32h723/requests.c) | What a USART sends and receives by DMA | [stm32h723-requests.csv](../hw/captures/stm32h723-requests.csv) |

What it does not find:

- Firmware that invalidates before a transfer but not after it. The M7 can read ahead and cache the old data again, which Fluffy does not model. The same goes for code
  that was only read ahead and never ran.
- Maintenance without the `DSB` and `ISB` that have to follow it.
- Old entries in a vector table that the instruction cache has.
- What a host does to memory and does not tell.

It can also report what does no harm, such as a copy that reads a few bytes beyond a buffer.

### The STM32's DMA controller

`stm32-dma` is the controller with eight streams that ST calls DMA1 and DMA2, in the STM32F2, F4, F7 and H7. The registers are from RM0433, the STM32H743's manual. ST's header files
give the STM32H723's the same ones. It has every width, increment, priority, FIFO threshold and burst, direct mode, the circular and double-buffer modes, the early stop, flags and interrupts.

Transfers from and to a peripheral wait for its requests. On the STM32H7 those come through `stm32h7-dmamux`, DMAMUX1: a peripheral's `dma-requests` are its inputs, numbered as in the manual.
The first DMA controller by address has channels 0 to 7, and the second 8 to 15. [The USART](#the-stm32h7s-usart) has such requests. A host drives an input for a peripheral of its own with
`fluffy_dma_request`. On a board without a multiplexer nothing asks, and a message says so.

Not modelled: a peripheral that ends the transfer (`PFCTRL`), overrun and underrun because memory is slow, the multiplexer's synchronization and request generators, and the channel
selection (`CHSEL`) of the STM32F2, F4 and F7, whose transfers are therefore from memory to memory only.

It sees what the first core sees, but not the ITCM and DTCM of a Cortex-M7, as on the H7. The programs above also asked the board what the manual leaves open:

- A stream with nothing to transfer stays enabled, and sets no flag until it is stopped.
- The low bits of an address that is not a multiple of the width do not count.
- `CIRC` works from memory to memory, though the manual does not allow it, and can be changed while the stream is enabled. With two buffers it reads as set.
- An item whose read fails is counted.
- A stream to a peripheral sets `FEIF` if there already is a request when it is enabled, as nothing has been read ahead yet. It goes on all the same.
- Writing the address of the buffer in use stops the stream with `TEIF` and `TCIF`, and the address stays.

How long it takes is only about right: a read takes 7 cycles and a write 9, or 2 after the first of a burst, one after the other. `stale.c`'s 16 transfers take the board's cycles to within 10%
and 20 cycles more, with the core and the buses at one clock. `bus-divider` does not change it.

### The STM32H7's USART

`stm32h7-usart` sends and receives characters of 7 to 9 bits, with or without the FIFOs, with interrupts, idle line and receiver timeout, and with requests for DMA. It is a serial port for `--terminal`
and tests like the other UARTs. `clock-cycles` is how many of the core's cycles one of its kernel clock takes, which has to be a whole number: Fluffy does not find it out from the clock registers.

`requests.c` has USART1 send to itself in half-duplex mode. All its registers read as on the board, but for `BUSY` at the very end of a character, and its times are within 1% and 80 cycles. The manual does not say:

- The first idle frame after the receiver is enabled sets `IDLE`, without a character before it.
- `EOBF` is set after `BLEN` + 4 characters outside smartcard mode too.

Not modelled: the synchronous, LIN, IrDA and smartcard modes, automatic baud rates, mute mode, breaks, parity, framing and noise errors, and the RTS, CTS and DE lines. A message says so once if firmware
sets such a mode.

### MPU performance

The MPU caches allowed permissions for 64 recent granules per access kind
and privilege, instead of one granule per combination. Every MPU register
write invalidates these entries. The core skips the execution priority
scan for the fault-handler exemption, using FAULTMASK and the active
HardFault and NMI bits. With the Security extension it scans only if one
of either state's is set, since Non-secure state's FAULTMASK may not
lower the priority below zero. With the
MPU enabled, fetches only need a separate check for a wide instruction's
second half when it crosses a permission granule or the first half can
use the privilege of a prefetched word.

The `mixed_mpu_m0plus`, `mixed_mpu_m4` and `mixed_mpu_m33` firmware tests enable the MPU
with read-only executable flash and writable non-executable RAM. The
[performance results](PERFORMANCE.md#cortex-m0-and-cortex-m4-mpu-profiling)
show substantial throughput gains for these workloads with unchanged
guest cycles and instruction counts. Tests also cover cached permission
invalidation and wide instructions that cross into an execute-never
region.

### Cortex-M4 interpreter performance

The common Thumb-2 ALU and single-memory operations now use the main
instruction dispatch. M4 loads and stores can use a specialized
instantiation of the Armv7-M memory execution function. The specialization
omits ARMv8-M security attribution and stack-limit checks and the M7 banked
DTCM timing logic. The MPU, bit-band aliases, memory permissions,
watchpoints, peripheral accesses and modeled bus cycles still apply.
The IT instruction evaluates whether it can fold into the preceding
instruction when it executes, using the recorded instruction kind and
cycles.

The [Cortex-M4 benchmark comparison](PERFORMANCE.md#cortex-m4-comparison-with-unicorn)
uses identical function entry points and initialized RAM on Fluffy and
Unicorn. The comparison checks the return register and RAM digests, and
requires the Fluffy builds to agree on guest instruction and cycle
counts. Separate arithmetic, memory, DSP and FP kernels supplement the
existing mixed workload. Profile-guided GCC compilation is available
as an optional local benchmark build.

## Release checks

The [user guide](USER-GUIDE.md) covers the 1.0.0 Linux packages, extension
compatibility and the two [FreeRTOS demonstrations](../examples/freertos).
Both examples run from one suite on the MCXN947 model. CTest also compares
their serial output against the hardware captures. The shared library uses
SONAME 1. The static archive includes the core, system and board implementation
as native objects. The candidate includes experimental Cortex-M7 support
at C feature level 4 and model level 2. The package CI job builds a
separate consumer against both targets after extracting the archive.

The [randomized checks](TESTING.md#local-randomized-tests) run together for
ten minutes each. An initial board case exposed a leak when a destructor
rejected an unknown key after constructing the return value. Readers now
validate keys explicitly before returning. The saved case passed on replay.
Dotted keys are bounded at 64 components. Two independent runs completed
without findings after the fix, using Clang 23.1.7 with ASan and UBSan.

| Target | Inputs in the second 601-second run |
|---|---:|
| Thumb decoder | 137,361,861 |
| ELF reader and loader | 50,870,360 |
| Board parser | 3,356,178 |
| In-memory GDB session | 1,180,957 |

On the original pre-M7 candidate, GCC and Clang each passed 234 tests locally. The sanitizer
run passed 230 of 233 with the three existing slow code-only RP2040 cases skipped. After
the two-master deadline change, 44 targeted sanitizer tests passed with the
same three skips. All four saved corpora replayed cleanly on that build.
Both installed C targets passed the external consumer test. Both demos
ran and the vendor timer built from the extracted Linux archive.

The 1.0.0 build passed the GCC and Clang suites with the M7
comparisons enabled. The direct-memory differential test now covers M33 and
M7 as well as M0+ and M4. A targeted M33 test checks the timing of narrow and
wide conditional branches whose target is the next instruction. The Linux
TGZ and ZIP archives passed checksum, shared and static consumer tests and
the M7 mixed workload. Both FreeRTOS demos ran and the timer model built
from the extracted ZIP.

See [performance and method](PERFORMANCE.md). The earlier timing comparisons
and the RP2040 exception in [known gaps](#known-gaps) still apply. The
[release workflow](../.github/workflows/ci.yml) passed all jobs on commit
`964b823` before the annotated `v1.0.0` tag was pushed. The 1.0 scope
includes experimental M7 with the AXI timing gaps that M14 has since closed to within a cycle.

### 1.1.0

Checked on 2026-12-27, before the release was committed. See the [release notes](RELEASE-NOTES.md).

- GCC and Clang each passed 778 tests, and a build without the translator 682. The sanitizers passed 775, with the three code-only RP2040 cases skipped.
- The randomized checks ran for ten minutes each without findings, with the translator in the build: 128,943,728 inputs for the decoder, 35,196,572 for the ELF reader, 2,158,623
  for board files and 504,467 for GDB sessions.
- The TGZ and ZIP archives passed their checksums, and the C and RISC-V consumers with the shared and the static library. From the ZIP, both FreeRTOS demos, the timer model, the M7 mixed
  workload and an RV32 program ran.
- The C test program of 1.0.0, not compiled again, passed with the new shared library, and 1.0.0's timer model ran in the new `fluffy`. No exported function was removed.

After 1.0.0, the scheduler was corrected to retain the cycle at which a
master sleeps until system time reaches that cycle. Returning
`FLUFFY_STOP_ASLEEP` now reports elapsed guest time correctly through
`fluffy_get_stats`, including instructions executed using direct memory
before WFI. Repeating a run while all masters remain asleep keeps the
clock at the same cycle. The regression tests cover host IRQ delivery
after 0, 100 and 1000 NOPs, multiple masters, event ordering and cycle
limits.

## What exists

- CMake build with GCC, Clang and sanitizer presets.
- `fluffy_core` library holding per-core configuration and its validation.
- `fluffy run`, which exits with the firmware's exit code. `--board` takes a board file,
  `--core` and `--cores` set the type and number of cores on the generic board, `--slice`
  runs several cores in slices of cycles (see Performance), and `--gdb` waits for GDB.
- `fluffy test` runs TOML suites with fresh boards, semihosting, symbol or UART results,
  guest and host limits, and JUnit XML. Scheduled events drive UARTs and GPIO, pend
  interrupts, flip memory bits, inject bus errors and reset the board. `--hz` paces
  either command. `fluffy run --terminal` connects one UART to a raw pseudo-terminal.
- CSV traces, address coverage and instruction profiles use a passive observer in the
  debugger-capable run loop. Ordinary code hooks yield to synchronize with the system,
  which would prevent paired issue on the M33. The CLI test checks that profiling
  preserves all 846 lines of the MCXN947 timing capture.
- `fluffy svd`, which lists an SVD file's peripherals or writes a C header of one's
  registers. See [BOARDS.md](BOARDS.md).
- `src/core/bus.hpp`: the contract between a bus master, such as a CPU, and the system.
- `fluffy_system` library: deterministic scheduler, event queue, per-master memory
  maps, arbitration, memory, interrupt signals, the declarative peripheral API, and
  `CallbackDevice` for devices made of a read and a write function.
- `Cpu` in `fluffy_core`: the Cortex-M0+ with NVIC, SysTick, MPU, single-cycle I/O port,
  faults and sleep modes. `fluffy run` has the MPU but no I/O port.
- The same `Cpu` as a Cortex-M4: Armv7E-M with the DSP extension, decoded by
  `thumb2.cpp` and run by `cpu_v7.cpp`. IT blocks, configurable faults with their status
  and address registers, BASEPRI and FAULTMASK, priority grouping, the Armv7 MPU, bit-banding,
  a local exclusive monitor, the system handler registers, STIR and the DWT cycle counter.
  An Armv6-M build of the run loop is kept separate, so the M0+ pays nothing for it.
  The generic board's M4 has 8 priority bits and bit-banding, like QEMU's `mps2-an386`.
- The Cortex-M4's FPU, FPv4-SP, in `cpu_fp.cpp`: every instruction, `CPACR`, `FPCCR`,
  `FPCAR`, `FPDSCR` and the `MVFR` registers, exception frames with floating-point state,
  saved at once or late (lazy stacking), and `EXC_RETURN` values for them. Arithmetic is
  Fluffy's own bit-exact software floating point in `fpu.cpp`, so results do not depend on
  the host. `fluffy run --core cortex-m4` and board files with `fpu = true` have it.
- The same `Cpu` as a Cortex-M33 in Secure state: Armv8-M Mainline with the DSP extension and
  FPv5-SP. It adds load-acquire and store-release (`LDA`, `STL`, `LDAEX`, `STLEX`), `TT`
  and `TTT`, `VSEL`, `VMAXNM`, `VMINNM`, `VRINT` and `VCVT` with a rounding mode given, the
  PMSAv8 MPU (`mpu.hpp`), the stack limits `MSPLIM` and `PSPLIM` with their UsageFault,
  `CONTROL.SFPA`, the Armv8-M `FPCCR` bits and the `ID_*` registers as the MCXN947 reads
  them. `fluffy run --core cortex-m33`, `boards/mps2-an505.toml` (QEMU's board) and
  `hw/mcxn947/board.toml` have it. Non-secure state and the SAU come in M9.
- `fluffy_board` library: `Board`, built from a `BoardSpec` that a board file or code
  describes; readers for board files (a TOML subset) and SVD files (a small XML reader);
  and the loader for vendor model libraries. `GenericBoard` is a built-in description: a
  UART at MPS2 addresses, and from one to eight cores. `boards/generic.toml` is the same
  board as a file. `CoreControl` at `0x4001F000` lets the cores identify, start, stop and
  interrupt each other. Its layout is Fluffy's own, described in `core_control.hpp`.
- `fluffy_host` library: ELF loader, semihosting and a GDB server. Firmware can print and
  exit, but cannot open host files.
- `hw/compare`: random instruction comparison against an RP2040. `hw/timing`: 489 timing
  probes. `hw/dual`: random code on both RP2040 cores at once. `hw/fetch`: a trace of which
  core uses which RAM bank in each cycle. All run from RAM through `hw/capture.sh`, and the
  tests replay the captures of the first three.
- `hw/nrf52`: programs run from RAM on a nice!nano's nRF52840 through its UF2 bootloader,
  with no debugger, and on Fluffy with `hw/nrf52/board.toml`. `timing` holds 242 probes,
  `itblock` directed `IT` block cases, and `compare` builds `compare_v7m.c` for the real
  chip. `capture.sh` keeps their results in `hw/captures`, and the tests replay them all.
- `tests/firmware/compare_v7m.c`: random Armv7E-M sequences, compared with QEMU and with the
  nRF52840. See Verification against QEMU. `tests/firmware/system_v7m.c` checks the M4's system registers,
  and `tests/firmware/fp_v7m.c` the FPU's.
- `hw/mcxn947`: programs run from RAM on an FRDM-MCXN947 through NXP's LinkServer, which
  relays their semihosting output. `capture.sh` keeps it in `hw/captures`, and the tests
  replay it on `hw/mcxn947/board.toml`. `tests/firmware/common/build_m33.sh` builds such
  programs, for that board or for QEMU's `mps2-an505`, with `start_ram.S` in place of the C
  library's start file. `tests/firmware/system_v8m.c` prints what the PMSAv8 MPU and the
  stack limits do, `tests/firmware/security_v8m.c` what Secure and Non-secure code do to
  each other, `tests/firmware/fpstate_v8m.c` what happens to the floating-point state
  between them, and `tests/firmware/coprocessor_v8m.c` how coprocessor instructions fault.
- `tests/firmware/freertos`: FreeRTOS V11.3.3, which CMake fetches at a fixed commit unless
  `FLUFFY_FREERTOS` is off, with tasks using queues, floating point, an interrupt, a mutex, a
  stream buffer, a software timer and delays. `build.sh` builds it with the `ARM_CM33_NTZ`
  port, in Secure state alone, for QEMU's `mps2-an505` and for the MCXN947. `build_tz.sh`
  builds it with the `ARM_CM33` port for the MCXN947: the kernel in Non-secure state, and
  three tasks calling Secure functions through `secure_main.c`'s entry points.
- The Security extension (`src/core/cpu_security.cpp`): Secure and Non-secure states, the SAU
  and an IDAU described by the board file, `SG`, `BXNS`, `BLXNS`, `FNC_RETURN`, `TT` and its
  variants, `VLSTM` and `VLLDM`, SecureFault, the banked registers and their Non-secure
  aliases at `0xE002E000`, both SysTicks, `NSACR`, `ITNS`, `AIRCR.PRIS`, `BFHFNMINS` and the
  additional state context with its integrity signature.
- The coprocessor interface and custom instructions (`src/core/cpu_coprocessor.cpp`):
  `MCR`, `MRC`, `MCRR`, `MRRC` and `CDP` and their `2` forms, and `CX1` to `CX3` and `VCX1`
  to `VCX3` with their accumulating and dual forms. A `Coprocessor` attached to a core, or a
  vendor model, does the work. See [BOARDS.md](BOARDS.md).
- `bench`: a build target that measures speed. `bench_dual` runs the same work on two cores
  at once (`bench/firmware/dual.c`), cycle for cycle and then in slices of 1,000 cycles.
- Unit tests using GoogleTest. Firmware tests need the Arm toolchain. `tests/sample_timer.hpp` is an example vendor peripheral.
- `libfluffy.so`: the C interface in `include/fluffy/fluffy.h`. It exports only C
  functions. `include/fluffy/model.h` is the interface for vendor model libraries. Version 2
  of the C interface adds coprocessors, custom instructions and an IDAU, with the coprocessor
  types in `include/fluffy/coprocessor.h`, shared with `model.h`. Version 3 adds, for a host
  that models the rest of a chip itself:
  - `fluffy_hook_reset_request`, called for `SYSRESETREQ` and lockup. While one is attached,
    Fluffy resets nothing itself, and the core runs nothing more until `fluffy_reset`.
  - `fluffy_hook_fault`, called with the cause, address and PC when a fault is raised,
    before its exception is taken, on every core type.
  - `FLUFFY_ACCESS_SYSTEM`, which lets an access hook see the system registers, such as a
    write of `VTOR`, and `fluffy_sysreg_read`, which reads them without side effects.
  - The PC of the instruction behind each access, in `fluffy_access` and `fluffy_problem`,
    and from `fluffy_reg_read` of the PC inside any callback.
  - `fluffy_mmio_fault`, which makes a device callback's access a bus error.
  - `fluffy_core_options`: cores that differ, each with its own `CPUID`, `SYST_CALIB`,
    priority bits, M0+ options and single-cycle I/O port, without a board file. Board files
    take `cpuid` and `systick-calib` too.
  - `fluffy_mem_map_ex` and `fluffy_mem_map_ptr_ex`, with wait states, and
    `fluffy_core_set_reset`, which holds or releases a core.
  - `core_slice_cycles`, which runs several cores in slices of cycles. See Performance.

  Version 5 adds RV32 harts. See [RV32 hart](#rv32-hart-and-the-esp32-c6). It also adds `fluffy_hook_stale_data`, `fluffy_note_dma` and `fluffy_dma_request`, see [stale data](#stale-data).
- `libfluffy_static.a` (`fluffy::c_static`): the same C interface as a static library. The
  tests, the benchmark and the `fluffy` program are built only when Fluffy is the top-level
  project (`FLUFFY_BUILD_TESTS`, `FLUFFY_BUILD_CLI`), and `FLUFFY_BUILD_MODELS=OFF` leaves
  out loading model libraries. On Windows they are loaded with `LoadLibrary`. A MinGW-w64
  job in CI builds the C interface and runs its C tests, without the `fluffy` program and
  its GDB server, which need POSIX sockets.
- `examples/vendor-timer`: a vendor peripheral from an SVD file and a C model, built
  outside the main source. The tests build it and run firmware that uses it.
- `examples/vendor-coprocessor`: a sample coprocessor and set of custom instructions as a
  vendor model. The tests build it and check what `coprocessor_v8m.c` prints with it.
- `System` hooks: access hooks, problem handlers for unmapped, forbidden and unmodelled
  accesses, region permissions, host-owned memory, and map changes during a run. `Cpu` has
  code hooks, an exception hook, a fault hook, a hook on system register accesses and an
  instruction limit. `Board` reports reset requests and lockup.
- GitHub Actions workflow.

### How a cycle works

Within each cycle, events run first, then masters run privately, then bus requests are
granted. A signal raised in one cycle is seen by masters in the next. A master may run
ahead until the next event, or to the cycle after any other master's next step, because
nothing can reach it sooner.

A core that makes a load or store over the bus asks `System` for it at once,
through `DirectMemory::request`, and runs on. `System::grant_now` agrees only
if `System::run` would do nothing else before that request, and works out
again how far the core may run once the device has answered. Otherwise the
core returns the request to `System::run`, as it does for every fetch. Both
ways give the same cycles and the same calls of the device: a device's
callback finds the same `now()`. RV32 harts always return the request.

A request granted in cycle `t` completes in `t + 1` plus wait states, and the device is
busy until then. The highest priority wins a contended device, and equal priorities
take turns. Losers compete again when the device is free.

A device can be split into banks, each with its own arbiter. RAM striped by word address
over four banks, as on the RP2040, is `ram_banks = 4` on the generic board.

With one master and no wait states, instruction fetches take no time of their own. With
more masters, or wait states, every fetch is a bus access and can lose arbitration.

## Differences from the design

None intended. These parts of the design are not built yet, although they belong to
the same area of code:

- `cycle` and `fast` modes. There is one mode, but several cores can take turns in slices of
  cycles (`core_slice_cycles`, `fluffy run --slice`), which is most of `fast` mode's gain for
  them. Decoding is not yet any faster.
- Decoding is cached per instruction within 1 KB pages, not as linked blocks.
- SysTick has no external reference clock. `CLKSOURCE` always reads as one.
- Vendor registers in the private peripheral space.
- Reporting of unpredictable behaviour. Most such encodings are treated as undefined. On
  Armv7-M, SP in data processing is used as written, and the PC is undefined.
- A global exclusive monitor, shared by cores, and peripherals acting as bus masters.
- The event queue can allocate if more events are pending than ever before.

For M15, built so far against [DESIGN-RISCV.md](DESIGN-RISCV.md):

- A board has either Arm cores or harts, and `fluffy run` reports the end of a board with harts by a
  separate path.
- A suite's `irq` action needs an explicit level on a generic hart. Its `mip` lines have no latch,
  so a pulse of one cycle would often be missed.
- The C interface's code hook does not give the instruction's width.
- A C client starts a hart at an ELF's entry with the function `fluffy_set_reset_pc`, not with an
  option of `fluffy_open`, as it has to open the system before it can load the ELF.
- Standard instructions are decoded by a switch, not by tables built from extension descriptors.
  Only vendor extensions are tables.
- A reservation covers a 1 KiB page for writes by others, not one word. Direct writable windows
  need no restriction for it.

## Decisions

| Date | Decision | Reason |
|---|---|---|
| 2026-12-18 | C++20, not C++23 | Works with compilers on current CI images |
| 2026-12-18 | `cycle` and `fast` modes share one set of semantics | Meets both accuracy and performance goals |
| 2026-12-18 | Masters return requests instead of calling the bus | Lets requests from the same cycle be arbitrated fairly |
| 2026-12-18 | C interface shaped like Unicorn's, with its own names | Existing device models are easy to move over, with no licence conflict |
| 2026-12-18 | Board probes run from RAM | Zero wait states, and flash is left alone |
| 2026-12-18 | GDB sees each core as a thread, and all cores stop and run together | Works with any GDB, and keeps the cores' relative timing exact |
| 2026-12-18 | Core start and core interrupts through Fluffy's own `CoreControl` | There is no standard. Vendor boards add their own, as the RP2040's SIO would be |
| 2026-12-18 | Board files are TOML, read by Fluffy's own reader of the subset needed | Readable, with comments, and no new dependency |
| 2026-12-18 | SVD files are read by Fluffy's own small XML reader | No new dependency, and only a little XML is needed |
| 2026-12-18 | The C handle is `fluffy_system` | `fluffy` alone clashes with the C++ namespace |
| 2026-12-18 | Hooks run with the system at the exact cycle, and a hook makes only the addresses it covers slow | Hooked code is marked in the decoded instruction cache, and hooked memory is left out of direct access windows |
| 2026-12-18 | Everything is built as position-independent code, with `-fno-semantic-interposition` | Needed for the shared library. The flag keeps the speed |
| 2026-12-18 | Setting a freshly reset core's PC from C skips its vector table | As Unicorn users expect. Firmware still starts from its vectors otherwise |
| 2026-12-18 | Cortex-M4 timing uses the M0+ figures, with a few changes, until M7 | M6 is about behaviour. M7 measures and models the M4's timing |
| 2026-12-18 | QEMU's `mps2-an386` is the reference for random Armv7E-M sequences | QEMU runs only as a separate program, and its outputs are kept as captures. The nRF52840 settles where QEMU and the Cortex-M4 differ |
| 2026-12-18 | Unaligned accesses go to the bus as single bytes | Simple, and right for devices. Direct memory times them as the M4 does |
| 2026-12-18 | `STREX` succeeds after any `LDREX`, whatever the address | Measured on an nRF52840. The architecture allows either. QEMU checks the address |
| 2026-12-18 | The nRF52840 of a nice!nano is the Cortex-M4 reference | It is a Cortex-M4F r0p1. Programs go through its UF2 bootloader, so no debugger is needed, and the bootloader is never touched |
| 2026-12-18 | Cortex-M4 timing is measured from RAM, through the Code RAM alias at `0x00800000` | Instructions are then fetched by the I-Code bus, as from flash, but with no wait states or cache to model |
| 2026-12-18 | Board files can map a memory at further addresses (`aliases`) | The nRF52840's RAM appears at two addresses |
| 2026-12-18 | Floating point is Fluffy's own software implementation, not the host's | Bit-exact on every host and compiler, with Arm's NaN, flush-to-zero and flag rules. Checked against the host on 800,000 random cases |
| 2026-12-18 | A new floating-point context takes all of `FPSCR` from `FPDSCR`, so its flags start clear | As QEMU does. Not yet checked on hardware |
| 2026-12-18 | A fault while saving late leaves `LSPACT` set, so the instruction starts the save again after the fault | As QEMU does, and as TI's Cortex-M4F documentation describes. Not yet checked on hardware |
| 2026-12-18 | Exception entry clears `CONTROL.FPCA`, and tail-chaining too. The frame's reserved word is not written | Armv7-M's rules. The reserved word's value is not defined |
| 2026-12-18 | GDB sees D0 to D15 and `FPSCR`, in the standard `org.gnu.gdb.arm.vfp` feature | GDB makes S0 to S31 from them, as for other Cortex-M4 targets |
| 2026-12-19 | The registers of the running security state are the core's ordinary ones, and the other state's are swapped in when the state changes | Nothing that runs in one state pays for the other |
| 2026-12-19 | The IDAU is a list of regions in the board file | Vendors' IDAUs are fixed maps. The MCXN947's was read with `TT` |
| 2026-12-19 | Where the current state may fetch and access data is kept as one range each, found again only when the address leaves it | The checks then cost one comparison. Fetches are checked only when the code page changes, as code pages are cached only if all of the page may be run |
| 2026-12-19 | The run loop is built separately for cores with the Security extension | Cores without it run no check at all. Keeping the checks in one loop slowed the M0+ by 6% |
| 2026-12-19 | Coprocessor instructions are decoded when they run, not ahead | Whether a number is a coprocessor or custom instructions is the core's configuration, and the decoded instruction cache is shared |
| 2026-12-19 | A coprocessor is one `execute` call with the whole instruction, and models reach it through `add_coprocessor` in version 2 of `model.h` | One call covers every instruction kind, and the structure can grow |
| 2026-12-19 | `VLSTM` saves the floating-point state at once, not at the first Non-secure floating-point instruction | What the program sees is the same. Only the memory written and its timing differ |
| 2026-12-19 | `VLSTM` now leaves the state to save late when `FPCCR.LSPEN` is set, through `FPCAR` and `LSPACT` as exception entry does. This replaces saving at once | Measured on the MCXN947, with the layout of an exception frame |
| 2026-12-19 | `FPCCR`'s banked bits are swapped with the other banked registers, and the state to save late is found through `FPCCR.S` | A late save may be started by either state's code |
| 2026-12-19 | FreeRTOS is fetched by CMake at a fixed commit, and only its source is used | Its tests need no copy in the repository. `FLUFFY_FREERTOS=OFF` turns them off |
| 2026-12-19 | The Cortex-M33's timing is a separate instantiation of the run loop, with a table of what each instruction kind does | The M0+ and M4 pay nothing for it, and the common M33 instruction costs one lookup |
| 2026-12-19 | Cores of different kinds are `[[core]]` tables, and `[core]` stays for cores that are alike | Existing board files keep working |
| 2026-12-19 | The MCXN94x's CPU control is a built-in peripheral type, `mcxn-cpu-control` | Fluffy's own MCXN947 board needs it. Hosts can replace it, as any built-in type |
| 2026-12-19 | Bus contention for fetches applies to Cortex-M0+ cores only | It is measured only on the RP2040, and on the M33 it made 200 single-core timing probes wrong |
| 2026-12-19 | The MCXN947 security and floating-point state tests run the images that ran on the chip, kept in `hw/captures` without debug information | They print addresses and stacks that depend on the compiler, and CI's differs from the one the captures were made with |
| 2026-12-19 | `fluffy_run` steps past `until` only if the last run stopped there at a breakpoint | Runs in slices of cycles could end at `until` and then run one instruction too many |
| 2026-12-19 | With a reset-request hook attached, Fluffy does not reset the system itself on `SYSRESETREQ` | The chip's reset controller, which the host models, decides what a reset request does |
| 2026-12-19 | `fluffy_reg_read` of the PC gives the instruction being run, not the next, while a core is part-way through one, in a callback, awaiting reset or locked up | A report names the instruction that made the access |
| 2026-12-21 | xPSR read through the C interface or the debugger has the IT state of the instruction that PC gives. An interrupt's entry records the instruction it interrupted for both | A host that saves PC and xPSR in a fault hook got the faulting instruction's address with the next instruction's IT state, a state the core was never in |
| 2026-12-19 | Cores in slices (`core_slice_cycles`) take turns at boundaries that are multiples of the slice, and their fetches never compete for the bus | The same on every run, and about as fast as one core. Exact timing between cores is what is given up |
| 2026-12-19 | The C interface is also a static library, and only a top-level build makes the tests and the `fluffy` program | A host links one static program, and brings Fluffy in by its release archive, needing no test tools |
| 2026-12-19 | Where the unit tests are built, GoogleTest is required | Found missing, they had been left out without a word |
| 2026-12-22 | The ESP32-C6 is probed from RAM over its own USB-Serial/JTAG, with Espressif's OpenOCD, after a reset halt at the ROM's first instruction | No debug probe is needed, the flash is left alone, and the CPU starts with nothing set up by the ROM |
| 2026-12-22 | The ESP32-C6 probe's ELF is kept in `hw/captures` | Its signature holds code addresses, which depend on the compiler |
| 2026-12-22 | An RV32 hart fetches 16 bits at a time when C is enabled | Exact for instructions that straddle a page or the end of memory. Speed comes from direct memory |
| 2026-12-22 | Misaligned accesses on the C6 go to the bus as single bytes | As unaligned Arm accesses do. The chip completes them, and their timing is not measured |
| 2026-12-22 | The C6's interrupt controller is a board device, and the hart asks it which line to take through one hook | Priorities belong to the chip, not to RISC-V, and other harts keep the standard order |
| 2026-12-22 | A suite may not drive an interrupt that the board gives to a peripheral on an RV32 board | Two drivers of one level would undo each other |
| 2026-12-22 | Every RV32 hart gives up a reservation as the C6 does, whatever its profile | The standard promises success only for such short sequences, so code that needs more is not portable |
| 2026-12-22 | RV32 is part of C interface version 5, not a version of its own | Version 5 has not been released: 1.0.0 has version 4 |
| 2026-12-22 | A decoded RV32 page keeps a copy of its code | Small programs have data in the same 1 KiB as code. Dropping the page at each store left a third of the mixed benchmark to the interpreter |
| 2026-12-22 | The C6's matrix, INTPRI and PLIC block are three peripheral types that a board must combine | Each has its own address and policy for unmodelled registers, but none works alone |
| 2026-12-25 | The system's time stays the first core's cycles, and a hart on another clock has an adapter | One finer unit of time for all would have changed every board's cycle numbers and cost all of them speed |
| 2026-12-25 | Wait states that depend on the core belong to its map, not to the device | A device need not know who is asking, and each core has a map of its own already |
| 2026-12-26 | `LR.W` locks the bank on every board with several harts, whatever their profiles | It is what the C6 does. The standard lets an implementation choose, and code that is right without it stays right |
| 2026-12-26 | The C6's low-power core has a timing file of its own, cycle by cycle, and shares the rest of the hart | Its fetches run beside its instructions, which the other harts' timing cannot express. It is slow, but runs at 20 MHz and mostly sleeps |
| 2026-12-26 | Flash wait states are a `[core]` key of the board file, not a register | How long a line takes depends on the core's bus and buffer, which its pipeline model has. Following `FLASH_ACR` would need a vendor's device |
| 2026-12-27 | Stale data in a Cortex-M7's data cache is reported, not reproduced | A report says where the mistake is. Reproducing it needs the cache to hold data, and cannot be exact, as the lines that the chip pushes out differ from run to run |

## Timing status

Each rule is listed here as published, measured or estimated.

| Area | Rule | Status |
|---|---|---|
| Bus | An access to unmapped memory takes 2 cycles | Measured on the RP2040 |
| Cortex-M0+ | Instructions, from RAM with no wait states | Measured |
| Cortex-M0+ | Faults, including MPU, bus, alignment and stacking faults | Measured |
| Cortex-M0+ | SysTick, and interrupts raised by SysTick or by software | Measured |
| Cortex-M0+ | Late arrival, preemption, tail-chaining and abandoned returns | Measured |
| Cortex-M0+ | `WFI`, `WFE` and `SLEEPONEXIT` | Measured |
| Cortex-M0+ | Single-cycle I/O port | Measured |
| Cortex-M0+ | Interrupts from devices: 15 cycles to the handler's first instruction | Published |
| Cortex-M0+ | The slow multiplier (32 cycles) | Published. Interrupts wait for it: estimated |
| Cortex-M0+ | NMI, faults while restoring registers, and three or more exceptions at once | Estimated |
| Cortex-M0+ | Interrupts during accesses with wait states | Estimated |
| Cortex-M0+ | Instruction fetches and their bus timing, from RAM | Measured with two cores |
| Cortex-M0+ | Instruction fetches from memory with wait states | Estimated |
| Bus | Round robin per bank, and each lost arbitration costs one cycle | Measured on the RP2040 |
| Cortex-M0+ | Another core's `SEV` ends `WFE` 5 cycles later | Measured. The split into 3 cycles of delay and 2 of waking is estimated |
| Cortex-M4 | Instructions from RAM through the Code RAM alias, as listed under Cortex-M4 timing | Measured on an nRF52840 |
| Cortex-M4 | Exception entry, return and tail-chaining, with and without floating-point state, saved at once or late | Measured on an nRF52840 |
| Cortex-M4 | Code fetched from the system bus (`0x20000000`), flash wait states and caches | Not modelled: fetches take no time |
| Cortex-M4 | Late arrival, preemption, interrupts during long instructions, sleep, SysTick and device interrupts | The M0+ figures. Estimated |
| Cortex-M33 | Instructions from RAMX through the code bus, as listed under Cortex-M33 timing | Measured on an MCXN947 |
| Cortex-M33 | Exception entry, return and tail-chaining | Measured on an MCXN947 |
| Cortex-M33 | Code fetched from the system bus, flash wait states and caches, sleep and device interrupts | Not modelled, or the M4's figures. Estimated |

### Cortex-M4 timing

As measured on an nRF52840, from RAM with no wait states:

- Most instructions take 1 cycle, multiplies and multiply-accumulates included. `MRS`, `MSR`,
  `DSB` and `DMB` take 1, and `ISB` 3.
- A single load or store takes 2 cycles, an address phase and a data phase. The next one's
  address phase is in that data phase if both use the same bus (the private peripheral bus
  or not), and its address does not come from what the first loaded, so a run of them takes
  one cycle each and one more. Any instruction that does not use memory can run in a store's
  data phase, but after a load only `NOP` can. `LDRD`, `STRD`, `LDM`, `STM`, `PUSH` and `POP`
  take 1 cycle and one per word, and do not overlap. Unaligned accesses are made of aligned
  pieces: a word at an odd address is three, other unaligned words and halfwords two.
- `B`, `B<cond>` and `BL` take 2 cycles. `CBZ` taken, `BX`, `BLX` and moves to the PC take 3,
  loads of the PC 4 or more, `POP {PC}` 1 and one per word and 3, and `TBB` and `TBH` 6. A
  branch takes a cycle more if it lands on a 32-bit instruction at an odd halfword, unless
  it was decoded early (`B`, `B<cond>`, `BL`) and the instruction before took more than a
  cycle.
- `IT` takes no time after a 16-bit instruction that took its own single cycle outside an
  `IT` block, except `MULS`. Otherwise it takes 1.
- `SDIV` and `UDIV` take 2 cycles if the dividend is zero, 3 if the divisor has more
  significant bits, and otherwise 5 and one for every 4 bits more that the dividend has.
- The FPU runs beside the core, which waits only to start another floating-point
  instruction or to use a result. `VDIV` and `VSQRT` keep the FPU busy for 14 cycles,
  multiply-accumulates for 3, and the rest for 1. Results are ready a cycle after that,
  except that moves, `VABS` and `VNEG` are ready at once, and so are `VCMP`'s flags. A
  multiply-accumulate reads its accumulator a cycle late. `VSTR` needs its value at the
  start, and `VPUSH` and `VSTM` each register as it is stored.
- Returning from an exception takes no extra cycle for `BX LR` and no idle cycles while
  restoring. Tail-chaining takes 4 cycles, and a store to the system registers is acted on a
  cycle later. Saving floating-point state late takes a cycle more than its 17 stores.

Interrupt entry already matched: the M0+ rules with the M4's frames.

### Cortex-M33 timing

As measured on an MCXN947, from RAMX at `0x14000000` through the code bus. What is not
listed is as on the Cortex-M4.

- The next instruction runs in a load's data phase too, unless it uses what was loaded at
  once, as an address or an operand. `LDM`, `STM`, `PUSH`, `POP`, `LDRD` and `STRD` take one
  cycle per word, and their last data phase overlaps the next instruction as a single
  load's does. An unaligned load takes one access per word it touches.
- A 16-bit `NOP`, or a 16-bit `B<cond>` not taken, issues with the 16-bit instruction before
  it, outside `IT` blocks, if that one issued alone: not a branch, nor the second of a pair,
  nor the instruction at a branch target at an odd halfword. `YIELD` does not pair. `IT`
  takes no time after any 16-bit instruction, and 1 after a 32-bit one.
- `MULS` takes 2 cycles. `MUL.W`, `MLA`, `MLS`, the long multiplies, `SDIV`, `UDIV`, `SEL`,
  the saturating, parallel and DSP multiply instructions, `USAD8`, `USADA8`, `PKH`,
  `SSAT16`, `USAT16`, the extends that add or work on halfword pairs write their result a
  cycle late: an instruction that uses it at once waits a cycle. Accumulators and data to
  store are read late, and do not wait.
- `SDIV` and `UDIV` take 1 cycle by zero, 2 if the dividend is zero or has fewer
  significant bits than the divisor, and otherwise 4 and one for every 4 bits more, at most
  11. A negative divisor counts the bits of its complement.
- `DSB`, `DMB` and `ISB` take 2 cycles.
- A taken 16-bit `B`, or `B<cond>` on flags not set by the instruction before, takes 1 cycle
  after a 16-bit instruction issued alone. Other branches take 2: `B.W`, `BL`, `CBZ`, `BX`,
  `BLX` and moves and adds to the PC. A 32-bit instruction at an odd halfword target adds
  1. `TBB` and `TBH` take 4, loads of the PC the access and 2, `POP {PC}` the words and 2.
- The FPU starts an instruction a cycle before its sources are ready. Instructions whose
  value the core reads, `VMOV` to core registers, `VSTR` and `VSTM`, wait for them. `VCMP`'s
  flags are ready 2 cycles after it issues. `VMOV` of two core registers takes the core 1
  cycle and the FPU 2.
- Tail-chaining takes 3 cycles. After a store to ICSR pends `PendSV`, the stacked return
  address shows two issue cycles, the first overlapping the store's data phase. A paired
  `NOP` can still finish with the last instruction. A multiple transfer or a long divide
  that cannot finish restarts after the handler.
- The handler normally reads the counter 17 cycles after the probe's initial read.
  It takes 14 when the last instruction issued alone, was 16 bits wide and ended at a
  word boundary. An immediate data load or interrupted multiple transfer or divide also
  takes 14, even with a `NOP` paired with the store. Fluffy accounts for the difference
  by omitting the entry and vector idle cycles and the refill. The probes measure the
  total latency and the stacked PC. They do not resolve individual bus cycles.

`hw/mcxn947/capture.sh timing` runs 241 shared probes from `hw/nrf52/timing` (the M4's
`pendsv_entry` is replaced on the M33) and 605 from `hw/mcxn947/timing/probes33.py`.
The `mcxn947_timing` test compares every line, including `pend_w3`, which reports whether
the handler ran before a load. The last 32 probes check both latency and the stacked PC
in bytes from the store, shifting the same sequences by a halfword to test alignment.

### How Cortex-M0+ interrupts are timed

- A pending exception is ready 2 cycles after SysTick reaches zero, or 3 after a store or an
  input raises it. The core then acts at once. Instructions that cannot finish in time are
  abandoned and run again after the handler, so latency does not depend on the code.
- Entry stores 8 words, chooses the vector, then refills. A more urgent exception can take
  over until the vector has been fetched.
- A return can be abandoned for a tail-chain until the registers have been restored.
  On every core the next handler starts no earlier than the word that has just arrived,
  however slow the stack: before, the system's clock could go back.
- With `SLEEPONEXIT` the core sleeps with the registers still stacked.
- Writes to SysTick take effect a cycle after other system registers.

The constants are at the top of `src/core/cpu.cpp`.

### How Cortex-M0+ fetches are timed

Measured with `hw/fetch` on the RP2040, by watching which RAM bank each core uses:

- An instruction in the upper half of a word fetches the next word in its first cycle. `B`,
  `BX`, `BLX`, `MOV PC`, `ADD PC` and `POP {PC}` do not, unless they are the first
  instruction after a refill, which is fetched before it is decoded.
- Branches, exception entry and return, and 32-bit `MRS`, `MSR` and barriers fetch the
  target in their last cycle.
- Exception entry is an idle cycle, eight ascending stores, the vector, another idle cycle
  and the refill. Return loads xPSR, is idle for a cycle, loads the other seven words, and is
  idle again before the refill.

## Verification against hardware

`hw/compare` runs random sequences on an RP2040 and on Fluffy, hashing all registers,
flags, fault addresses, memory and cycle counts. Each sequence ends in an `SVC`, a fault or
a SysTick interrupt in a random cycle. Eight seeds agree exactly, which is 131,072
sequences. Seeds 1 to 3 are replayed by the tests.

`hw/timing` runs directed probes. All 489 agree exactly, and all are replayed by the tests.

`hw/dual` runs random code on both cores at once, in the same RAM banks, for 64 chunks of 128
pairs. The second half adds SysTick interrupts, `SEV` and `WFE`. Of 384 chunks from six seeds,
381 agree exactly. Seeds 2 to 4 agree completely and are replayed by the tests.

Both replays use `Cpu::Direct::Code` and `CodeAndData`, which must give the same results.
Changing either program means capturing again with `hw/capture.sh`. A program that hangs is
stopped by the watchdog, which returns the board to its USB bootloader.

Found this way:

- When an `SVC` escalates to HardFault, the stacked address is that of the next instruction.
- A handler can change `CONTROL.nPRIV`, but not `CONTROL.SPSEL`.
- A fault while stacking does not stop the entry. HardFault runs first, and the original
  exception stays pending.
- An interrupt masked by PRIMASK ends `WFI`, but not `WFE`.
- When another core's event ends `WFE`, the event register stays set.
- The fetch rules above, and round robin arbitration per bank.

Not compared with hardware: device interrupts and `SEVONPEND`.

### nRF52840

`hw/nrf52` runs programs from RAM on the nRF52840 of a nice!nano, a Cortex-M4F r0p1. A
loader in flash after the SoftDevice copies the program to RAM and runs it. When the program
returns, the loader writes its results to a flash page that `CURRENT.UF2` shows, and goes
back to the bootloader. `run.sh` copies a UF2 file to the drive and reads the results back.
On Fluffy the same ELF starts from its own vectors and writes its results with
semihosting. The results must be identical.

- `compare`: `compare_v7m.c` built with `REAL_HW`, which allows what QEMU gets wrong. Ten
  seeds of 4,096 sequences agree exactly, with the FPU.
- `itblock`: 13 cases of barriers in `IT` blocks.
- `timing`: 242 probes of instruction and exception timing, read with the DWT cycle counter.

All agree exactly and are replayed by the tests. Found this way:

- Late saving needs both `LSPEN` and `ASPEN`. With `LSPEN` alone, floating-point state is
  saved at entry. QEMU saves it late.
- `STREX` succeeds after any `LDREX`: the local monitor does not check the address. QEMU
  checks.
- An `ISB` that runs inside an `IT` block ends the block, so the instructions left in it run
  unconditionally. `DSB`, `DMB` and an `ISB` that is skipped do not. QEMU follows the
  architecture.
- All of the timing rules above. The published figures were wrong for `MLA` (1 cycle, not
  2), and said nothing of overlap.

### MCXN947

`hw/mcxn947` runs programs from RAM on the primary core of an FRDM-MCXN947, a Cortex-M33
r0p4 in Secure state, through LinkServer. Its output must match Fluffy's on
`hw/mcxn947/board.toml`.

- `compare_v7m.c` built for the Cortex-M33 with `REAL_HW`: ten seeds of 4,096 sequences
  agree exactly. Sequences also use what Armv8-M adds, a random `CONTROL.SFPA`, and in a
  quarter of them `MSPLIM` just below the stack.
- `system_v8m.c`: the PMSAv8 registers, permissions, overlapping regions, execute-never,
  `PRIVDEFENA`, and every way an instruction or exception entry can meet a stack limit.

- `dual_mcxn947.c` with `core1_v8m.S`: CPU0 starts CPU1 through SYSCON from either RAM alias,
  CPU1 reports its identification and feature registers and the faults that instructions it
  lacks cause, and the two take turns on a counter.

Found this way:

- CPU1 is a Cortex-M33 r0p4 with no Security extension, MPU, FPU or DSP extension, 3 bits of
  priority and the same 160 interrupt lines as CPU0. Its `CPACR` keeps no bits. A DSP
  instruction is an UNDEFINSTR UsageFault and a floating-point one a NOCP UsageFault, each
  escalated to HardFault. It runs from both RAM aliases.
- `CPUCTRL` resets to `0x28`, clock on and held in reset, and ignores writes without the key.
  `CPUSTAT` shows CPU1 asleep in `WFI` only while it runs.
- `LDREX` and `STREX` on RAM do not keep the two cores out of each other's updates: with both
  adding to one word 100,000 times, 14 to 16% of the additions were lost. Fluffy's monitors
  also belong to their core.
- `RBAR` keeps every bit and `RLAR` clears bit 4. The aliases `RBAR_A1` to `A3` reach
  regions 1 to 3 of `RNR`'s group of four, not `RNR` plus 1 to 3.
- Device memory can be executed.
- An instruction that would take SP below its limit changes nothing: not memory, not SP,
  not the flags. `MSR` to `MSP` or `PSP` is not checked.
- When exception entry meets the limit, the core writes the frame's xPSR, then its return
  address, then stops at the first word below the limit. SP is left at the limit, and the
  UsageFault is taken before the exception that was entering, which stays pending.
- `VPUSH` sets `FPCA` before its limit check, so its fault's frame has room for
  floating-point state.
- Late saving needs only `LSPEN`, unlike the Cortex-M4. If the room left for the state is
  below the limit, `FPCCR.SPLIMVIOL` is set and the late save writes nothing.
- `FPCCR.UFRDY` is set when a UsageFault could be taken.
- A floating-point instruction sets `FPCA`, and starts a new context if `FPCA` or `SFPA` was
  clear. A save at entry or a late save clears S0 to S15 and `FPSCR`.
- An `ISB` in an `IT` block does not end it, unlike the Cortex-M4.
- `STREX` succeeds after any `LDREX`, as on the Cortex-M4.
- `CCR` resets to `0x201`. LinkServer leaves the boot ROM's masks, SysTick and vector
  catches in place, which `start_ram.S` undoes.

`security_v8m.c`, built with `-mcmse` and `mcxn947_security.ld`, runs Non-secure code from
the Non-secure alias of RAM, with an SAU region for it and a Non-secure callable region of
veneers in RAMX. It calls between the states, faults in every way it can, reads each banked
register through both aliases from both states, and takes interrupts across the states.
`coprocessor_v8m.c` runs coprocessor instructions on coprocessors that are absent or not
enabled. Found this way:

- The IDAU: `TT` gives each 256 MB a region numbered by its top four bits. The odd ones are
  Secure, except `0x10000000`; `0xE0000000` is exempt. The SAU has 8 regions.
- `BLXNS` stores the return address and a partial `RETPSR` on the Secure stack, and sets LR
  to `0xFEFFFFFF`. Non-secure code called from a Secure handler sees `IPSR` 1. `SG` from
  Non-secure code clears bit 0 of LR.
- A Non-secure load or store of Secure memory is a SecureFault with `AUVIOL` and `SFAR`. A
  Non-secure branch to Secure code that is not an `SG` in a callable region is `INVEP`, with
  the target as the stacked PC. A Secure `BX` to a Non-secure address with bit 0 clear is
  `INVTRAN`, before `INVSTATE`, with the stacked xPSR's T bit clear.
- With `BFHFNMINS` clear, a Non-secure fault that cannot be taken escalates to the Secure
  HardFault. `NSACR` refusing coprocessor 10 makes Non-secure floating point a Secure
  UsageFault, `NOCP`.
- Non-secure code reads the `0xE002E000` aliases as zero, and its writes to the SAU are
  ignored. Non-secure `SHCSR` cannot enable BusFault. Non-secure `FPCCR` hides `S`, `HFRDY`,
  `BFRDY` and `SFRDY` (see `fpstate_v8m.c` below for the rest). There are two SysTicks, with
  `CALIB` zero.
- A Non-secure interrupt taken from Secure code stacks the additional state context: the
  integrity signature `0xFEFA125B` (`0xFEFA125A` with a floating-point frame), a reserved
  word left unwritten, then R4 to R11 under the basic frame. The Non-secure handler starts
  with R0 to R12 cleared. A Secure interrupt that tail-chains to a Non-secure one stacks it
  then.
- `CPACR` and `NSACR` keep the bits of coprocessor 0 alone, which is NXP's PowerQuad.
  Every coprocessor instruction for an absent or disabled coprocessor, `LDC` and `STC`
  included, is a `NOCP` UsageFault. With coprocessor 0 enabled, `LDC` and `STC` for it are
  UNDEFINSTR UsageFaults.
- `CONTROL.SPSEL` written in Handler mode is kept and reads back, while SP stays MSP. The
  exception return then sets it from `EXC_RETURN`.
- Secure code can return from a Non-secure exception, with `EXC_RETURN.ES` clear: FreeRTOS's
  TrustZone port does, when its Non-secure `PendSV` handler branches to a Secure function
  with `EXC_RETURN` in LR. Only Non-secure code returning from a Secure exception is `INVER`.

`fpstate_v8m.c` interrupts Secure code that has a floating-point context, with Secure and
Non-secure handlers, with `FPCCR.TS`, `LSPEN` and `CLRONRET` each on and off, and runs
`VLSTM` and `VLLDM` around Secure code, Non-secure code and nothing. Found this way:

- `FPCCR`'s `ASPEN`, `LSPACT`, `USER`, `THREAD`, `MMRDY`, `UFRDY` and `SPLIMVIOL` are banked:
  each state reads and writes its own. `LSPEN` and `CLRONRET` are shared, but Non-secure code
  cannot write them while `LSPENS` or `CLRONRETS` is set. Non-secure code does not see
  `MONRDY` either, with a debugger attached.
- With `TS`, a frame from Secure state with floating-point state, for a Secure handler as for
  a Non-secure one, holds S16 to S31 after the reserved word, and they are cleared with S0
  to S15. A late save writes them too.
- With `CLRONRET`, a handler that has its own floating-point context and returns to a frame
  without one clears S0 to S15. S16 to S31 stay. A handler that never used the FPU clears
  nothing.
- `VLSTM` lays the state out as a frame does from S0: S0 to S15, `FPSCR`, a reserved word,
  then S16 to S31 only with `TS`. It clears `FPCA`. With `LSPEN` it writes nothing, but sets
  `LSPACT` and points `FPCAR` at the memory, and the first floating-point instruction of
  either state saves the state there and clears it. Without `LSPEN` it saves and clears at
  once. `VLLDM` sets `FPCA`, and loads the state back, or only clears `LSPACT` if it was
  never saved.
- A floating-point instruction in Non-secure state makes the context Non-secure state's:
  `FPCCR.S` is cleared.

FreeRTOS's tests, with the kernel in Secure state alone and with it in Non-secure state
using the TrustZone port, print the same on the chip as on Fluffy's board for it, and the
first also on QEMU and Fluffy's `mps2-an505`. Running the TrustZone build on the chip
showed:

- LinkServer does not start a program that has a segment loaded into RAMX at
  `0x14000000`. It prints nothing. The Secure code is therefore placed in RAM's Non-secure
  alias, which the IDAU leaves to the SAU, and no SAU region covers, so it is Secure.
- After LinkServer's reset, RAM from `0x30060000` could not be read or written through the
  debugger. The Secure stack is kept below it.

### ESP32-C6

`hw/esp32c6` loads a RAM image into the HP SRAM of an ESP32-C6 revision v0.1 over its
built-in USB-Serial/JTAG, with Espressif's OpenOCD, after halting the CPU at its first ROM
instruction. The image probes 39 CSRs, the RV32IM register operations over 256 operand pairs
each, loads and stores, and 18 traps. Its 248 results were the same in three captures, and
`Esp32C6.ProbeMatchesTheChip` runs the same ELF on the hart and matches all of them.

Found this way, where the C6 differs from a generic machine-mode hart: misaligned accesses
complete; address 0 reads as zero, so a jump there is an illegal instruction rather than an
access fault; `mtval` holds the instruction for `ECALL` and `EBREAK`; there are no standard
counters; `mtvec` is always vectored; and `mideleg` exists without supervisor mode.

The interrupt probe raises the software interrupts through the matrix and INTPRI: enables,
thresholds, priorities and ties, every line, edges, and the ways to clear them. It found that
INTPRI's settings decide after a reset, and those of the block ESP-IDF calls the PLIC once its CONF
is 1, as the ROM leaves it, and that an edge on an enabled line can be cleared only once it is
claimed, by the CPU taking it or an access to CLAIM. On a disabled line, CLEAR alone does it. [The probes' README](../hw/esp32c6/README.md#interrupts) has the rules.

## Verification against QEMU

`tests/firmware/compare_v7m.c` runs random Armv7E-M sequences: data processing, saturating,
parallel and DSP arithmetic, multiplies and divides, loads and stores of every form,
exclusives, `IT` blocks, branches, special registers, and instructions that fault, with
random traps and fault handlers enabled. It prints hashes of registers, memory, exception
frames and fault status. Thirty-five seeds of 4,096 sequences agree with QEMU 11.1, and
about 45% of sequences end in a fault. Seeds 1 to 10 are kept in `tests/captures`, made by
`tests/qemu/capture.sh`, and replayed by the tests. With `qemu-system-arm` installed, the
tests compare any seed without a capture with QEMU directly.

Built for hard floating point (`qemu-m4f-seed*.txt`), the sequences use the FPU as well:
arithmetic, conversions of every kind, transfers, `VMRS` and `VMSR`, and loads, stores,
pushes and pops, on awkward values (zeros, infinities, signalling and quiet NaNs, denormals).
Each starts with random registers, `FPSCR` modes and flags, `CPACR`, `FPCCR` and
`CONTROL.FPCA`, so frames saved at once or late are compared too, along with `FPCCR` and
`FPCAR`. Thirty seeds of 4,096 sequences agree, and seeds 1 to 10 are kept as captures.

Built for the Cortex-M33 (`qemu-m33-seed*.txt`), the same program runs on QEMU's
`mps2-an505` in Secure state, and Fluffy on `boards/mps2-an505.toml`. Ten seeds of 4,096
sequences agree. `system_v8m.c` agrees too (`qemu-m33-system.txt`), leaving out what QEMU
does differently from the MCXN947: it ignores an `RNR` too large, keeps `RLAR` bit 4, sets
the flags of a `SUBS` that the stack limit stops, ignores `STKOFHFNMIGN`, writes none of a
frame that meets the limit, keeps S0 to S15 after a late save, and does not set `FPCA` for
a floating-point instruction when `SFPA` is already set.

`system_v7m.c` also passes on QEMU, except for the cycle counter, which QEMU lacks.
`fp_v7m.c` passes on both, and the tests run it on QEMU when it is installed.

Found this way:

- After reset, priority grouping splits off bit 0 as subpriority. Fluffy had none.
- A new floating-point context took only the modes from `FPDSCR`, leaving old flags.
- A fault while saving late cleared `LSPACT`, so the save was not tried again.

Where QEMU differs from the Cortex-M4, so the generator avoids it unless `REAL_HW` is set:
`LSPEN` without `ASPEN`, `STREX` to another address than the `LDREX`, and `ISB` in an `IT`
block. See nRF52840 above.

Where QEMU differs from the architecture, so the generator avoids it:

- When a division by zero traps, QEMU can lose earlier writes to the destination register.
  The random sequences leave `DIV_0_TRP` off, and `system_v7m.c` checks it instead.
- QEMU checks the exclusive monitor before alignment, so an unaligned `STREX` without a
  `LDREX` fails instead of faulting. Sequences only use `STREX` straight after `LDREX`.
- QEMU sets `FPCCR` bit 10, Armv8-M's `UFRDY`, which Armv7-M lacks. The hash leaves it out.
- QEMU clears S0 to S15 and `FPSCR` once exception entry has saved them. Armv7-M leaves them
  unknown, so they are not compared then.
- QEMU checks for a new floating-point context once per block of code it translates, at its
  first floating-point instruction, so it misses one if that instruction is skipped by an
  `IT` condition. Floating-point instructions go in `IT` blocks only when `FPCA` is set.

## Performance

For current numbers use [the 1.0 measurements](PERFORMANCE.md). The 1.0
build keeps each specialised execution loop separate from `advance`
and moves page misses and decoding out of those loops. Direct memory uses
constant-width copies for byte, halfword and word accesses. EQ and NE
branches test the saved zero result directly. The M33 timing path normally
reuses the resulting PC to determine whether a branch was taken. It still
evaluates the condition for IT blocks and branches to the next instruction.

`fluffy_host_slices` (`bench/host-slices.c`) drives the C interface as
a card simulator does, in runs of a few instructions that end at
register accesses and at the host's events. See
[a host that ends its runs at register accesses](PERFORMANCE.md#a-host-that-ends-its-runs-at-register-accesses).

The CPU keeps the direct window it last used in each 256 MiB of
addresses, and for a range with no window, device registers mostly,
keeps that instead.

### Earlier measurements

`cmake --build --preset gcc --target bench` runs about 135 to 139 million instructions per
second on the development machine, down from about 145 at milestone 3. The cause is not yet
found. Hooks, board files and the M4 changed nothing measurable. The same program built for
the M4 runs at about 83 million, down from about 98 before its timing was measured: noting
each load, store and branch for the next instruction costs about 15%.
A simple loop runs at about 145 million. Link-time optimisation accounts for about 40%.

The same program on the Cortex-M33 runs at about 84 million. The stack limit checks cost
the M4 nothing measurable.

At M9, the M0+ and M4 run as fast as at M7, within 1%: the run loop for cores with the
Security extension is separate, and the data check costs one comparison. The M33 with the
Security extension runs the program at about 80 to 82 million, in Secure state.
After the floating-point state work, all three cores run as before, within noise, measured
against the previous build in turn. Frames with S16 to S31 needed a bigger transfer buffer,
which slowed the M0+ by 5% until it was moved to the end of the structure.

At M10, the M33's measured timing slows it to about 64 million: the work after each
instruction (pairs, branches, late results) costs about 25%, though the common case is one
table lookup and no branches. The M33's run loop is separate, so the M0+ runs as before. The
M4 runs at about 76 to 79 million, against 82 for M9's build measured beside it. Alignment
flags alone move it by 3%, so part of that is where the code lands; the rest is the M33's
checks in the load, store and floating-point paths the two share.

C interface version 3 first slowed the M0+ and M33 by about 9%. Measured with `perf` on a
Ryzen 5 5600X, two causes were found and fixed: a check after every instruction for code
hooks that must run again (now found from the instruction count, only where hooks are), and
`Cpu::direct` saving a register more than before (whether it serves a fetch is now a
template parameter, and a write straddling two pages is handled out of line). The M33 and M4
now run as before, at about 64 and 76 to 78 million, and the M0+ at about 128 to 131, against
134 to 139 before version 3. The rest is not in any one place: the M0+ now runs 1% fewer host
instructions than before, every function in about the same share, and no stall counter
(store forwarding, dispatch, fetch, branches, caches) has grown. What is left is how the
compiler lays the run loop out; aligning the core's hot members to a cache line changes
nothing.

The PendSV change keeps the interrupt check on the unlikely path and the new state after
the caches. With GCC, alternating the old and new builds on one host CPU, the median of
three runs of `mixed.c` went from 62.3 to 62.2 million instructions per second on the M33,
74.4 to 76.0 on the M4 and 122.7 to 132.7 on the M0+. Instruction and cycle counts stayed
the same on all three. The M0+ and M4 never execute the M33 handler timing code.

At M11 the trace callback runs only in the debugger-capable loop. The suite runner
and pacing code build with the other host tools in `fluffy_host`. Linking them directly
into the CLI instead changed the layout of the run loops under GCC link-time optimisation
and cost about 4% on the M33 and M4 in one comparison. With the host library, alternating
M10 and M11 builds on one host CPU, the median of three runs of `mixed.c` went from 62.6
to 63.9 million instructions per second on the M33, 78.2 to 76.9 on the M4 and 132.3 to
130.4 on the M0+. The ranges overlap on the M33 and M0+. The M4 difference is under
2%. Guest instruction and cycle counts agree exactly on all three.

Two busy cores, cycle for cycle, run at about 21 million instructions per second in total
(the M0+) or 26 (the M33), five times slower than one. Each core can run ahead only to the
other's next step, so they take turns about a cycle at a time.

With `core_slice_cycles`, or `fluffy run --slice`, the cores take turns in slices instead.
`bench/firmware/dual.c` runs `mixed.c`'s work on both cores of the generic board at once,
each on its own data, 402 million instructions on the M0+:

| Slice (cycles) | M0+: million instructions per second | M0+ cycles | M33: million instructions per second | M33 cycles |
|---|---|---|---|---|
| 0, cycle for cycle | 21 | 284,824,463 | 26 | 167,425,968 |
| 1 | 23 | 260,838,678 | | |
| 10 | 63 to 65 | 257,203,919 | 41 | 159,702,166 |
| 100 | 107 to 108 | 256,955,055 | 55 to 56 | 159,448,186 |
| 1,000 | 117 to 119 | 256,912,259 | 58 | 159,414,361 |
| 10,000 | 121 to 124 | 256,907,485 | 57 to 58 | 159,409,972 |
| 100,000 | 119 to 121 | 256,906,899 | 57 | 159,409,521 |

From about 1,000 cycles, two cores together run as fast as one alone. Every slice gives the
same counts on every run, and the same result as cycle for cycle. The cycle counts are lower:
by 10% on the M0+, whose fetches no longer compete for the RAM banks in any slice, and by 5%
on the M33, whose loads and stores mostly take the direct path when the cores are apart in
time, and so do not wait at the banks' arbiters.

What a core sees of another is up to a slice early or late. `tests/firmware/cores.c`, which
gives another core a loop of 200 iterations to wake from `WFE`, passes with slices up to 1,000
cycles and fails with 10,000. A slice should be well under the shortest time firmware waits
for another core.

## Debugging with GDB

`fluffy run --gdb 3333 firmware.elf` listens on the local machine only, and waits before the
first instruction. Then `target remote localhost:3333` in `arm-none-eabi-gdb`. Each core is
a thread. Breakpoints, hardware watchpoints, stepping, Ctrl-C, `monitor reset` and
`monitor cycles` work on every core. After `detach`, the firmware runs on as without GDB.
With an FPU, GDB sees the floating-point registers too: `p $s0`, `p $d1` and `p $fpscr`.
Word reads of the system registers, from `0xE0000000` to `0xE00FFFFF`, work too, such as
`x/x 0xE000ED08` for `VTOR`, and change nothing.

For a board with an RV32 hart, use a RISC-V GDB, such as Espressif's `riscv32-esp-elf-gdb`.
CSRs are registers there: `p/x $mcause`, `info registers mstatus` and `set $mscratch = 1`.
`stepi` at an instruction that traps stops at the first instruction of the handler.

Stopping does not change timing. All cores stop in the same cycle, so a core stopped by
another core's breakpoint may be part way through an instruction. Its registers can be read
but not written until it is stepped with `stepi`. After `monitor reset`, run
`maint flush register-cache`, as GDB does not know the registers have changed.

## Reference hardware observations

### FRDM-MCXN947

Read over SWD with OpenOCD through the on-board MCU-Link, without halting or flashing.
Primary core, access port 0:

| Register | Value | Meaning |
|---|---|---|
| `CPUID` | `0x410FD214` | Cortex-M33 r0p4 |
| `ID_PFR1` | `0x00000210` | Security extension present |
| `ID_ISAR3` | `0x01111131` | DSP instructions present |
| `MVFR0` | `0x10110021` | Single-precision FPU |
| `MPU_TYPE` | `0x00000800` | 8 regions |
| `SAU_TYPE` | `0x00000008` | 8 regions |
| `DWT_CTRL` | `0x40000001` | 4 comparators, cycle counter present |

Read by programs in Secure state, through LinkServer: `ID_PFR0` `0x30`, `ID_DFR0`
`0x00200000`, `ID_MMFR0` `0x00101F40`, `ID_MMFR2` `0x01000000`, `ID_ISAR0` to `ID_ISAR5`
`0x01141110 0x02212000 0x20232232 0x01111131 0x01310132 0`, `MVFR1` `0x11000011`, `MVFR2`
`0x40`, `ICTR` `4`. `CCR` resets to `0x201`, and keeps bits 1, 3, 4, 8 and 10. `FPCCR`
resets to `0xC0000004`. Priorities have 3 bits. RAM is at `0x30000000` (Secure) and
`0x20000000` (Non-secure).

`LinkServer run --mode semihost` loads a program into RAM and relays its output. Its reset
only sets SP and PC, it sets `DEMCR`'s vector catches, and it does not support
`SYS_EXIT_EXTENDED`. Occasionally a run prints nothing; running it again works.

The secondary core, access port 1, did not answer register reads, probably because it
had not been released from reset. NXP's datasheet lists no optional features for it,
and Arm's Keil device page shows one core without MPU, FPU, TrustZone or DSP. To be
confirmed on the chip.

The installed OpenOCD 0.12.0 has no MCXN947 target file. A generic memory access
target was enough for these reads. NXP's LinkServer is installed on the development
machine at `/opt/linkserver/LinkServer` and is the first choice for loading and
running probes on this board.

### Raspberry Pi Pico

RP2040 revision B1, connected by USB in bootloader mode. Its flash contains a program
named `pcl_bench_rp2040`, which must not be overwritten. `CPUID` reads `0x410CC601`
(r0p1), `CCR` `0x208` and `MPU_TYPE` `0x800`. Results left in RAM survive a return to the
bootloader, so tests need no debugger. From the datasheet, section
2.4.1.2: 26 interrupts, 8 MPU regions, `VTOR`, single-cycle multiplier and
single-cycle I/O port.

### nice!nano nRF52840

The Cortex-M4 reference board, a Pro Micro-style nice!nano. Its UF2 bootloader (Adafruit
0.6.0, Board-ID `nRF52840-nicenano`, USB `239a:00b3`) sits with Nordic's S140 SoftDevice
6.1.1, so applications start at `0x26000`. `CPUID` reads `0x410FC241` (Cortex-M4 r0p1) and
`MVFR0` `0x10110021`. RAM is at `0x20000000`, and again at `0x00800000` for instruction
fetches.

`hw/nrf52` writes only the application area and the results page (`0xA8000` to `0xAC000`),
and checks both ranges before erasing. Writing `0x57` to `GPREGRET` and resetting returns
to the bootloader. The kernel caches `CURRENT.UF2`, so `run.sh` mounts the drive afresh for
each read.

The board has no built-in debugger. Do not use `nrfjprog --recover` or a mass erase:
either would wipe the bootloader.

## Known gaps

- Coverage counts instruction addresses. The profile counts instructions per ELF function
  and groups unsized or unnamed code under `<unknown>`. There is no source-line report.
- Real-time pacing can fall behind the host. Timeouts are checked between batches of at
  most 16,384 guest cycles and cannot interrupt a blocked host callback.

- Two-core timing differs from the RP2040 in about 1 in 16,000 random pairs. The three cases
  found are all a `WFE` ended by the other core's `SEV` around a SysTick interrupt, and are
  off by 1 to 3 cycles.
- Two cores cycle for cycle run five times slower than one. In slices they run as fast as
  one, but no longer exactly: see Performance.
- GDB cannot read peripheral registers, nor can `fluffy_mem_read`. GDB and
  `fluffy_sysreg_read` read the system registers a word at a time; `fluffy_mem_read` cannot.
- Hooks on the system registers (`FLUFFY_ACCESS_SYSTEM`) make every core's access to a register
  from the first to the last that they cover wait until the system reaches its cycle.
- The M0+ runs about 5% slower than before C interface version 3, from how the run loop is
  laid out. See Performance.
- The exception hook is called at the core's cycle, which may be ahead of the system's.
- A code hook and a GDB breakpoint at the same address: the breakpoint stops, and the hook
  is not called for that instruction. `FLUFFY_RUN_UNTIL` uses a breakpoint, so the same
  applies to its address.
- Memory unmapped through the C interface stays allocated until the system is closed.
- Systems opened through the C interface are independent, and can run on different
  threads, as `c_api_instances_test.c` checks; one system must not be used by two threads at
  once.
- Model libraries load with `LoadLibrary` on Windows, but that is not tested: the MinGW-w64
  job builds and tests only the C interface.
- CI builds with GCC 13, which warns about some things that newer GCC does not, such as a
  copy in a range-based `for` loop. A build with a newer GCC passing is not enough.
- The board file's `irqs` key for a core-control peripheral holds one line for all cores.
- The sanitizer build skips the two-core replays with code-only direct memory, which take
  over eight minutes each. `Firmware.SeveralCoresByEveryMemoryPath` covers that path.
- Under the sanitizers, the three single-core RP2040 replays take about 140 seconds each,
  and can pass CTest's 300-second limit when every test runs at once.
- The Cortex-M7's caches have timing for AXI SRAM and flash. Stale data is reported, but the program still gets the right data. See [the caches](#cortex-m7-caches).
- Cortex-M4 timing is measured only from RAM through the Code RAM alias. Fetches from the
  system bus, flash wait states and caches take no time. Late arrival, preemption, sleep and
  device interrupts use the M0+ rules.
- Unaligned accesses that go over the bus rather than to direct memory are made as single
  bytes, so they take longer than on a Cortex-M4.
- The other instructions for a coprocessor that is present and enabled take one cycle and
  what the coprocessor adds. That is not measured: the MCXN947's one coprocessor, PowerQuad,
  is not modelled, and its timing would be PowerQuad's.
- Custom instructions are checked against the encodings the GNU assembler makes, not
  against a core: the MCXN947's Cortex-M33 r0p4 has none. For `VCX`, `CPACR` for the
  coprocessor is checked before the FPU's.
- The MCXN947 forces a HardFault on exception entry when software leaves `SFPA`, `FPCA` and
  `ASPEN` inconsistent, or clears `FPCCR.S` with `FPCA` set. Fluffy does not.
- Cortex-M33 timing is measured from RAMX. Fetches from flash and the system bus are
  unmeasured. In a separate alignment sweep one `PendSV` latency varied between 17 and
  18 cycles across board runs. Fluffy gives 17 for that sequence.
- The MCXN947's two cores do not compete for the bus when fetching: that contention is
  measured only on the RP2040's Cortex-M0+, so other cores' fetches take no time even with
  several masters. Their loads and stores still take turns at each memory's arbiters.
- Stopping CPU1's clock and starting it again resets it, as releasing it from reset does.
- The M4's `ID_*` feature registers read as zero.
- An exclusive monitor belongs to its core. A store by another core does not clear it.
- Bit-band aliases are reached by single loads and stores, not `LDM` and `STM`.
- The DWT has only the cycle counter. Its comparators, and the ITM, are not modelled.
- The licence of any third-party test suite must be checked before use.
- A generic RV32 hart takes one cycle for each bus access, fetches included. Only the ESP32-C6's
  timing is measured, and [some of it](../hw/esp32c6/README.md#timing-1) is not modelled.
- On the ESP32-C6, devices without a probe are not modelled, nor are their clocks, UART0's
  IrDA mode and baud rate detection, or the PMAs and access permission controllers. Of the latter, only
  whether they let the low-power core start is modelled, not their regions.
- The ESP32-C6's main CPU cannot sleep, so nothing wakes it from more than `WFI`.
- A sleep of the low-power core with neither stall nor reset goes on correctly when it wakes. On the chip it lost the
  load it was making. One with the stall alone, which leaves the chip's core running garbage, goes on correctly too.
- How long the low-power core waits for devices on the HP CPU's bus varies on the chip. Here it is always 6 cycles more.
  Where it has nothing, it reads zero and not what was last on the bus.
