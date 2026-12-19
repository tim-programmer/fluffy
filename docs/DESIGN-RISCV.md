# RISC-V integration design

**Proposed for [M15](MILESTONES.md#m15-extensible-risc-v-emulation-and-esp32-c6-support).**
This document describes the changes to make. [AS-BUILT.md](AS-BUILT.md)
records what works today. All new names and configuration examples below
are proposals.

The first target is a bare-metal ELF running on the ESP32-C6 high-performance
CPU. A second, generic RV32IMC target must run without Espressif devices or
the atomic extension. Both use the same decoder, execution engine and host
tools. This gives us a way to test the boundary between a RISC-V instruction
set, a particular CPU implementation and the system built around it.

M15 covers one active hardware thread (hart), little-endian RV32, physical
addressing and machine-mode firmware. Start the C6 test in SRAM at a known
entry point. The low-power CPU, boot ROM, flash image boot, radio, full ESP-IDF
startup, virtual memory and RV64 are separate work. Record any privilege or
protection features missing from the first C6 model. A RAM test passing
does not establish compatibility with arbitrary production firmware.

## 1. Where the new core fits

Keep the dependency direction and execution rules in [DESIGN.md](DESIGN.md).
The existing [Master contract](../src/core/bus.hpp) already handles execution,
bus requests, reset and sleep. Implement it directly on `riscv::Hart` alongside
the existing Arm `Cpu`. Keep device addresses and host services out of both.

```text
CLI / firmware suites / GDB / C API
              |
       Board::core(i)           host operations and target identity
              |
     +--------+---------+
     |                  |
  Arm Cpu           riscv::Hart  <--- immutable ISA and CPU profile
     |                  |
     +------ Master ----+
              |
            System              time, ports, grants, events, memory
              |
       board devices            UART, timer, interrupt routing
```

| Existing code | Change |
|---|---|
| [Core configuration](../src/core/config.hpp) and [BoardSpec](../src/board/board_spec.hpp) | Introduce a tagged `CoreSpec` holding the existing Arm `CoreConfig` or a new `riscv::Config`. Use it for the first group and subsequent core entries. |
| [Board construction](../src/board/board.cpp) | Own each concrete processor, register its `Master&` with `System::add_master` in board order and keep the returned port. Connect wake, reset and direct memory by port. |
| [Board API](../src/board/board.hpp) | Add `Board::core(i)`, a non-owning, architecture-neutral view. Keep `Board::cpu(i)` as a checked Arm accessor for existing callers. |
| [System](../src/system/system.cpp) | Keep scheduling and arbitration. Extend the memory transaction contract for atomics in section 5. |
| [Host](../src/host) and [C API](../src/capi/fluffy.cpp) | Use the common view for run control and architecture-specific adapters for registers, trap reports and debugger descriptions. |

Implement the view as a tagged pair of alternatives, `Cpu*` or
`riscv::Hart*`, with named operations. It exposes architecture, port, PC,
current instruction address, retired count, halt reason, stepping, breakpoints,
watchpoints, instruction limits and trace hooks. Dispatch when installing a
hook or handling a host request. The scheduler calls the concrete master's
`advance` directly. No architecture switch belongs in the Arm instruction loop.

Keep the cores alive until after the system and its devices are destroyed.
Extract shared debug enums and direct-memory modes from `Cpu` as needed,
leaving aliases for Arm callers. Migrate existing Arm clients through the
view first and measure their throughput before adding RV32.

## 2. Configuration and extension selection

A profile supplies a base ISA, extension set, implemented privilege modes,
CSR definitions, interrupt input rules, reset defaults and instruction
timing. A board supplies memory mappings, entry policy, clocks and devices.
A CPU profile can be reused with different boards.

Proposed core fragments for [board files](BOARDS.md) follow. The first goes
in a complete ESP32-C6 board file. The second is the independent test target.

```toml
[core]
type = "riscv32"
profile = "esp32-c6-hp"
boot = "elf-entry"
```

```toml
[core]
type = "riscv32"
profile = "generic"
extensions = ["m", "c", "zicsr", "zifencei"]
boot = "reset-pc"
reset-pc = 0x80000000
```

- RV32I is implicit. For the generic profile the list is exhaustive. Omission
  selects the base ISA with the machine-mode CSR instructions needed by the
  test environment. Model CSR access and instruction-fetch synchronisation
  explicitly, even for older ISA descriptions that group them with I.
- The C6 profile fixes RV32IMAC and the system instructions supported by
  silicon. Reject conflicting overrides. Use the generic profile for experiments.
- Resolve names once in [board_spec.cpp](../src/board/board_spec.cpp) and
  share validation with C callers. Reject unknown or duplicate extensions,
  missing dependencies, conflicting encodings or CSRs, misaligned reset
  addresses, Arm-only keys and unsupported core combinations before execution.
  Include the file line or C option index in the error.
- Keep the selected profile immutable for a run. Report the effective ISA
  and versions in diagnostics and captures. A guest write to a feature CSR
  follows the selected CPU's writable-bit rules. It cannot install host code.

### Extension contract

Build a per-configuration decode table from descriptors under
`src/core/riscv/`. A descriptor declares a name and revision, dependencies,
instruction length, mask and match patterns, operand constraints, execution
operation, timing class and any CSR or reset state it owns. Keep extension
state per hart. Allocate and validate tables before the first instruction.
Reuse immutable tables only for identical configurations.

Index 32-bit instructions by major opcode and compressed instructions by
quadrant and function. Within a bucket, reject overlapping patterns when
`((match1 ^ match2) & mask1 & mask2) == 0` unless they share a decoder
that explicitly resolves the overlap. Treat aliases as one instruction.
A disabled or unclaimed encoding traps as illegal, subject to the ISA's
defined hint rules.

Standard operations use compact decoded operands and direct execution
handlers. An optional vendor descriptor can use a callback with read-only
operands, a bounded result (register or CSR change, trap or bus request),
and a cycle cost. A bus request resumes through the normal completion path.
Do not give a callback an unrestricted pointer to guest RAM or the scheduler.
No allocation, blocking host calls or exceptions during execution.

**Extension test.** Register a sample `xfluffy` instruction in the custom-0
opcode space that rotates a 32-bit operand by a masked register count. Run
the same word with the descriptor enabled and disabled. Check the result,
`x0`, trap PC, instruction count and cycles. Reject a second descriptor claiming
the encoding. Start with statically registered descriptors. A public shared
library ABI for CPU extensions can follow separately from the existing
[peripheral model ABI](../include/fluffy/model.h).

## 3. Hart execution

Follow the [RV32I specification](https://docs.riscv.org/reference/isa/unpriv/rv32.html)
for integer execution. Store 32 integer registers, PC, current privilege,
implemented CSRs, pending interrupt inputs and per-hart timing state.
Reads of `x0` always return zero. Discard its writeback only after performing all memory,
CSR and trap effects. Use unsigned arithmetic for wrapping, explicit signed
comparisons and defined results for division by zero and signed overflow.

The reference path executes one instruction through resumable phases.

1. At a boundary, handle stop requests, breakpoints and eligible interrupts.
   Save the instruction PC. Check alignment before fetching.
2. Fetch the first 16 bits with execute permission. With C enabled, an
   instruction can start at any even address. Fetch the second half of a
   32-bit instruction separately when needed, including across pages. With
   C disabled, enforce four-byte alignment and reject compressed encodings.
3. Decode using the configured table. Expand compressed forms to common
   operations while preserving original bits and length for link addresses,
   traps, tracing and stepping. Check privilege and operand legality.
4. Compute results into temporary state. Issue aligned bus requests for
   memory effects. For ordinary misaligned data accesses, implement the
   selected profile's behaviour, initially trapping on the generic profile.
   Verify C6 behaviour with probes before enabling split transfers.
5. Commit once on success, advance PC by the original length unless control
   transferred, and update retirement counters. On a synchronous exception,
   discard uncommitted results and enter the trap handler. Never replay a
   completed device write when resuming.

For example, a 32-bit instruction starting at the final halfword of a page
can fault fetching the next page. Preserve the instruction start in `mepc`,
apply the profile's `mtval` rule for the failing fetch and leave the destination
unchanged. A 16-bit instruction at the same address must never touch that page.

### Time and bus ownership

Follow `advance(now, horizon)` exactly. Requests and sleep occur in
`[now, horizon)`, yields in `(now, horizon]`, and a debug halt at `now`.
Save the phase, original PC, operands and remaining latency across a yield.
`complete` records the bus result. A normal access can resume at
`result.done`. Account for the bus cost once. A map change can arrive while
a transaction is outstanding, so retain values and addresses across calls,
never stale pointers into a memory window.

Initially use only the bus path. Add direct access and predecode after
differential tests pass. Follow the permission, hook, arbitration, page
version and horizon rules in `DirectWindow`. Validate both page versions for
a straddling instruction. Invalidate on map changes and respect `FENCE.I`
after code writes, including writes through another alias or the debugger.

Give each timing class a profile cost in core cycles, initially one
execution cycle for a simple ALU operation. Add explicit penalties for
taken branches, iterative arithmetic and trap entry as measurements become
available. Test a fixed instruction stream with zero and nonzero memory
wait states to catch double counting. Record assumed costs alongside
measured ones.

Keep scheduler time separate from architectural counters. CSR writes,
counter inhibition and wraparound affect the guest counters without moving
`System::now()`. Use simulated cycles for the board timer and schedule its
next observable change through the event queue. Host pacing never supplies
guest time.

## 4. Traps and the ESP32-C6 board

Implement trap entry and `MRET` in the hart using the
[machine-mode specification](https://docs.riscv.org/reference/isa/priv/machine.html).
Start with `mstatus`, `misa`, `mtvec`, `mscratch`, `mepc`, `mcause`, `mtval`, interrupt state,
hart ID and cycle and retirement counters including their RV32 high halves.
Define access privilege, writable fields, reset value, legalisation and
read/write side effects for each implemented CSR. Honour CSR instructions
that suppress a read or write. Absent CSRs and prohibited accesses trap.

On entry, record the faulting PC for synchronous exceptions or the next
instruction for an interrupt. Save privilege and interrupt enable state,
select the correct trap destination and leave register saving to firmware.
Test direct and vectored dispatch, nested traps, return, `ECALL`, `EBREAK`
and `WFI`. Separate wake eligibility from permission to take a trap. Check
pending inputs before sleeping and use `System::wake` for later changes.

The [ESP32-C6 datasheet](https://www.espressif.com/sites/default/files/documentation/esp32-c6_datasheet_en.pdf#page=36)
identifies the HP CPU as RV32IMAC. Use the [technical reference manual](https://www.espressif.com/sites/default/files/documentation/esp32-c6_technical_reference_manual_en.pdf)
for the chip's CPU, interrupt controller, memory, timer and UART. Record the
manual revision and chip revision with hardware captures. Resolve differences
from the generic privileged architecture in the C6 profile and board tests.

| Board component | First implementation and evidence |
|---|---|
| SRAM and reset | Map executable and data regions from the reference manual. Map aliases of the same bytes to one `Memory` device. Load a RAM ELF on both targets and enter the same startup routine. |
| Interrupt matrix and controller | Route peripheral source IDs through the programmed matrix to CPU lines. Model enables, priority, threshold, edge or level operation and acknowledgement. Verify vector address and `mcause` on hardware. |
| Timer | Implement one system timer counter and alarm, including clock conversion, status and interrupt clear. Verify a masked alarm, wake from `WFI`, handler entry and return. |
| UART0 | Implement the FIFO, status, configuration and interrupt behaviour exercised by the test. Compare transmitted bytes and injected input. |
| Unimplemented devices | Use the existing unmapped and unmodelled policies. Run acceptance tests with faults on unexpected accesses so missing devices are visible. |

Route `MadePeripheral::interrupts` through a board-specific interrupt sink.
The Arm sink calls `Cpu::set_irq` as today. The C6 sink supplies peripheral
sources to the [interrupt matrix](https://docs.espressif.com/projects/rust/esp-hal/main/esp32c6/src/esp_hal/interrupt/riscv.rs.html).
Keep source IDs, CPU lines and trap cause codes distinct. Document where
suite injection and `fluffy_irq_set` operate. Keep Arm core-control devices,
NVIC, SysTick and the private peripheral bus out of the RISC-V board.

## 5. Atomic memory operations

The [A extension](https://docs.riscv.org/reference/isa/unpriv/a-st-ext.html)
requires a shared point at which a read and its update take effect. Today
`BusRequest` describes one ordinary transfer. Add an operation field defaulting
to ordinary access, with word variants for LR, SC, swap, add, XOR, AND, OR
and signed and unsigned min/max. Preserve the acquire and release bits.
Start with in-order execution and one outstanding request per hart. Finish
earlier accesses before issuing later ones, including across `FENCE`. Revisit
ordering if buffering or speculation is introduced.

Resolve the address, permissions and device in `System`. Perform an atomic
operation under one arbitration grant at the existing device access point.
[Memory](../src/system/device.hpp) implements the read and conditional update
as one operation. Charge the configured latency through the normal grant and
completion times. Check word alignment, access rights and support for the
operation before touching a device. Reject unsupported MMIO atomics without
issuing a read that could consume FIFO data.

| Operation | Effect at the grant | Result on completion |
|---|---|---|
| LR.W | Read and reserve the aligned word for the requesting port | Loaded value |
| SC.W | Check the reservation and write only on a match. Clear the reservation on either outcome | Zero for success, one for a failed reservation |
| AMO.W | Read, compute and write the new word without an intervening access | Previous value |

Keep one reservation per port in `System`, identified by backing memory and
translated word offset. A committed write to any overlapping byte invalidates
all matching reservations, even through another alias, another port, DMA or
a debugger. Reset and remapping clear reservations. A failed access raises
the appropriate exception and leaves the destination register untouched.

Initially disable direct writable windows on reservable memory for **all**
ports when A is enabled. Route debugger writes through the same invalidation
logic. Keep the existing Arm exclusive monitor independent. Test interference
using a scripted second master, including an overlapping byte store through
an alias, a disjoint store and two competing updates to the same word.

## 6. Loading, running and debugging firmware

### ELF and reset

Extend [the ELF reader](../src/host/elf.cpp) to carry machine and flags in
`ElfImage`. Accept little-endian ELF32 executables for Arm or `EM_RISCV`
(243). Before any segment write, check the board architecture, entry policy,
address bounds and known ABI requirements. Reject incompatible floating-point
or reduced-register ABIs and an RVC flag on a hart without C. Use
[RISC-V ELF attributes](https://docs.riscv.org/reference/abi/riscv-elf-object-files.html)
when available to diagnose unsupported requirements. Missing metadata cannot
prove that every instruction is supported. Decode still enforces the ISA.
Keep Thumb bit removal in `code_symbols` specific to Arm.

Share the following startup sequence across the CLI, suites and GDB.

1. Resolve `elf-entry` from the image's entry address or `reset-pc` from the
   board. Reject an unresolved or misaligned address. With `reset-pc`, allow
   a startup stub at an address different from the ELF entry.
2. Copy file-backed `PT_LOAD` bytes to physical load addresses with
   `System::debug_write`. Report the segment and address on failure.
3. Reset the hart and devices with memory preserved. Set the PC directly to
   the resolved address and retain it for subsequent resets. Firmware sets
   up the stack and global pointer, initialises data and BSS and installs
   the trap vector. No Arm vector-table reads occur.
4. Stop before the first fetch for a debugger, or enter the usual run loop.

C clients that load their own bytes use an explicit reset PC. A board using
`elf-entry` needs a host-supplied entry before reset. Keep ELF parsing in
`fluffy_host` so the library can still be embedded without the host tools.

### CLI and firmware suites

Use a proposed `boards/esp32-c6.toml` with the existing `--board` path in
[main.cpp](../src/cli/main.cpp). Preserve Arm defaults. Read PC, stop reason,
cycle and instruction statistics through the core view, including on timeout.
Keep Arm semihosting specific to Arm. On RV32, `ECALL` and `EBREAK` trap
unless a debugger explicitly intercepts them.

[The suite runner](../src/host/suite.cpp) currently builds a particular
`Uart` and injects input through that class. Give each UART model a named
byte input and output interface. Let the CLI and suite subscribe to output
and inject bytes independently of the device's register layout. Reuse
`pass-uart`, `fail-uart` or a symbol breakpoint, cycle limits, trace,
coverage and JUnit reporting. Include the profile, PC and last trap in
failure reports. A handled firmware trap is a normal part of the test.

Keep the existing Arm suite action that pends an external IRQ. On the C6,
inject a one-cycle pulse at a matrix source. Use `fluffy_irq_set` for level
changes. Validate external IRQ numbers on Arm and matrix source IDs on the C6. Test
level-sensitive C6 interrupts with a real modelled device holding its output
until firmware clears the status.

### Debugger

Replace the fixed CPU pointer and Arm register assumptions in
[GdbSession](../src/host/gdb_session.hpp) with a core view and a target
adapter. Use `riscv:rv32` and the
[GDB RISC-V CPU feature](https://sourceware.org/gdb/current/onlinedocs/gdb.html/RISC_002dV-Features.html)
for integer registers 0 through 31 and PC at 32. Derive XML, packet order,
widths and individual register accesses from one table. Expose implemented
CSRs through a separate feature with side-effect-free debug reads.

Use logical breakpoints at exact instruction addresses. Validate alignment
against the profile, preserve instruction bytes and step one instruction of
either length. Distinguish a debugger stop from a guest breakpoint exception.
Test register round trips, immutable zero, memory writes, watchpoints, reset,
single-step across a trap and continuation after removing a breakpoint.

## 7. C API compatibility

Propose version 5 of [fluffy.h](../include/fluffy/fluffy.h). Append
`FLUFFY_RISCV32 = 4` and preserve all existing numeric values and defaults.
Keep the peripheral model ABI unchanged.

**Preserve the size of `fluffy_core_options`.** [fluffy_open](../src/capi/fluffy.cpp)
indexes `given.core_options[i]` before reading each entry's size. Enlarging
the element changes the stride for binaries built against older headers.

Append a size-guarded `const fluffy_riscv_options* riscv` to `fluffy_options`.
For one unmapped RV32 hart, require the new core type and a size-prefixed
block containing the profile name, extension name array, count and reset PC.
A null array selects profile defaults. A non-null array with zero count
selects an empty list on the generic profile. Copy names during open.
Reject combinations with Arm feature fields, the per-core array or a board
file. Board-file clients select the profile in TOML and leave the block null.
Allow an explicit C entry override for an `elf-entry` board through a
separate size-guarded field with a presence flag, since address zero is valid.

- Keep `FLUFFY_REG_PC` portable. Allocate a disjoint range for X0 through
  X31 and a separate range for CSRs indexed by CSR number. Arm register
  number 15 must never accidentally select X15.
- Share run limits, memory hooks and instruction callbacks. Report the
  original PC and instruction width. Add a trap callback carrying PC, cause,
  interrupt flag and trap value. Keep Arm fault reports unchanged.
- Return `FLUFFY_ERROR_UNSUPPORTED` for unavailable architecture operations,
  including Arm coprocessor attachment on RV32. Check both C and
  [model attachment](../src/board/model.cpp) paths.

## 8. Implementation and acceptance

Land each step with its tests. Keep the existing Arm suite green throughout.

| Step | Deliverable | Evidence |
|---|---|---|
| 1 | Core view and tagged configuration | Existing boards, debugger transcripts and C clients still work. Run a client built with the v4 header using two different core entries. Compare Arm throughput before and after. |
| 2 | RV32I, machine traps, counters, ELF and generic RAM board | Run a startup and trap fixture. Check precise fetch and data faults, counter rollover, reset, CSR access and ELF rejection before writes. |
| 3 | M, C, A and descriptor registration | Exercise arithmetic corner cases, boundary fetches, atomic interference and the vendor instruction. Run identical instruction words with each extension individually disabled. |
| 4 | CLI, suite, GDB and C selection | Compare effective configurations from TOML and C. Run remote debugging and automated pass, fail and timeout cases. |
| 5 | C6 SRAM, matrix, timer and UART | Replay the hardware fixture below. Publish observed differences and timing results. |
| 6 | Independent generic profile | Rebuild the portable fixture for RV32IMC, use a generic board driver and verify an injected A instruction traps. Demonstrate vendor registration without editing the base decoder. |

Add the hart sources to `fluffy_core` in [CMakeLists.txt](../CMakeLists.txt).
Check both shared and self-contained static library builds. In
[tests/CMakeLists.txt](../tests/CMakeLists.txt), detect an RV32-capable
bare-metal toolchain independently of Arm GCC. Check that it can link
`-march=rv32imac_zicsr_zifencei -mabi=ilp32` and the corresponding build
without A. Run host-side instruction tests without a cross compiler. Report
a missing compiler as a named local skip and require it in the RV32 CI job.
Use raw instruction words in negative tests so the ELF declares only the
features needed to reach the test.

### Hardware comparison

Put startup code, linker script, board driver and capture instructions under
`hw/esp32c6/`. Use the **same ELF** on Fluffy and the C6 HP CPU. Record its
hash, compiler and flags, chip revision, clock setup, load addresses, entry
state, debugger procedure and emulator revision alongside the capture in
[hw/captures](../hw/captures). Disable unrelated interrupt sources and
record any setup performed by the board's boot code.

Emit a deterministic signature containing integer results, trap causes,
faulting PC offsets, trap values, interrupt order and counts, timer status
after acknowledgement and a completion marker. Compare the signature and
UART bytes exactly. Keep variable cycle readings in a separate record.
Measure the same regions on both systems, including an empty measurement
pair for overhead. Publish repeated hardware ranges, simulated counts and
the difference for each region. Explain timing gaps in
[AS-BUILT.md](AS-BUILT.md) when the implementation lands. M15 requires a
recorded comparison and functional agreement. Cycle accuracy remains an
independent measurement.
