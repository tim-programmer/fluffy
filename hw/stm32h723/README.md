# STM32H723 Cortex-M7 probe

## Repeated measurements over USB

Use the [WeAct MiniSTM32H723](https://github.com/WeActStudio/WeActStudio.MiniSTM32H723)
USB data connector. Install the Arm GNU compiler, binutils and arm-none-eabi-gdb,
libusb-1.0 development headers, pkg-config, a host C compiler, Python 3 and
dfu-util. From the repository root, build the emulator and run the strict
comparisons offline or against one connected board.

```sh
cmake --preset gcc
cmake --build --preset gcc --target fluffy
hw/stm32h723/check.sh --local
dfu-util -l
hw/stm32h723/check.sh --serial SERIAL
```

Replace SERIAL with the identifier in the listing. If the board is outside DFU,
hold BOOT0, press and release reset, then release BOOT0 after half a second.
Do this once per session. Keep BOOT0 released while running probes. The firmware
jumps directly to the H723 ROM loader at 0x1FF09800 following
[ST's bootloader guidance](https://community.st.com/stm32-mcus-60/how-to-jump-to-system-bootloader-from-application-code-on-stm32-microcontrollers-71/index6.html).
The helper verifies the RAM image before execution and requires a new completion
marker after USB reconnects. Flash and option bytes stay untouched. Reset normally
to run the installed application.

`check.sh` runs six strict comparisons in sequence and saves CSV output under
`build/dfu/check`. Each comparison checks five sweeps of 48 results. A board
run also checks the [ROM handoff](../captures/stm32h723-state.csv). The runner
uses the same build files for all profiles, so run only one at a time.

| Option for capture.py | Measurements |
|---|---|
| `--state` | Hardware only. RCC, TCM and floating-point registers, stack and exception return |
| `--integer` | DSP, division, control flow, unaligned and exclusive accesses |
| `--context` | Double precision, nested exceptions, tail-chaining and floating-point state preservation |
| No profile option | Arithmetic, memory and SVC timing in AXI SRAM |
| `--split` | Separate timestamps for SVC entry and return |
| `--itcm` | Main timing code copied to ITCM at 0x00008000, with vectors and handler in AXI SRAM |
| `--frames` | Basic, deferred and eager exception entry and return at eight offsets |
| `--pipeline` | ITCM integer issue, forwarding, DTCM loads and branch prediction |
| `--flow` | Loop alignment and DTCM load, store and stack bursts |
| `--mixed` | Whole integer benchmark with code in ITCM and data in DTCM |
| `--mixed-phases` | Separate mixed image with DWT totals for each benchmark phase |

### Timing configuration

Use `--dtcm` on the four timing profiles for the core comparison. It buffers
sample writes at 0x20002000 and copies the results to AXI SRAM after timing.
Without it, the original probes write to 0x24009040 during the run, sharing
the AXI path with code and vectors. The [as-built results](../../docs/AS-BUILT.md#hardware-comparison)
list the remaining timing differences. Both configurations use a DTCM stack,
a vector table at 0x24008000 and disabled instruction and data caches.

The [H723 memory map](https://www.st.com/resource/en/reference_manual/dm00603761.pdf#page=141)
provides at least 64 KiB of ITCM. The captured
[RCC registers](https://raw.githubusercontent.com/STMicroelectronics/cmsis-device-h7/master/Include/stm32h723xx.h)
select the undivided [64 MHz HSI](https://www.st.com/resource/en/application_note/an5419-getting-started-with-stm32h723733-stm32h725735-and-stm32h730-mcu-hardware-development-stmicroelectronics.pdf#page=24).
The bootloader sets CONTROL.FPCA. The original SVC therefore reserves a
floating-point frame even though the timing body uses integer instructions.
The replay sets CONTROL to 4 before starting the DFU image.

### Individual runs

```sh
hw/stm32h723/capture.py --serial SERIAL --state > state.csv
hw/stm32h723/capture.py --serial SERIAL --context --compare > context.csv
hw/stm32h723/capture.py --serial SERIAL --frames --dtcm --compare > frames.csv
hw/stm32h723/capture.py --local --split --dtcm --compare > split.csv
hw/stm32h723/capture.py --local --split --compare > shared-axi.csv
```

`--compare` exits 1 on any difference. The final example currently reports
four shared-AXI timing differences. Raw board data goes to
`build/dfu/PROFILE-hardware.bin`, with a `_dtcm` suffix on the profile when
requested. Use `--dump FILE` with the same options to decode it again.
After a complete test build, `ctest --preset gcc -R Stm32h723 -V` replays
the images offline and lists the outstanding shared-AXI values.

### Pipeline and mixed benchmark (M14)

The pipeline and flow profiles buffer their five sweeps in DTCM. Both are
experimental timing measurements. The strict comparisons currently report
differences, while CTest requires all previously verified probes to match.

```sh
hw/stm32h723/capture.py --serial SERIAL --pipeline > pipeline.csv
hw/stm32h723/capture.py --serial SERIAL --flow > flow.csv
hw/stm32h723/capture.py --local --pipeline --compare
hw/stm32h723/capture.py --local --flow --compare
hw/stm32h723/capture.py --serial SERIAL --mixed --repeat 5 > mixed.csv
hw/stm32h723/capture.py --local --mixed --compare
hw/stm32h723/capture.py --serial SERIAL --mixed-phases --repeat 5 > mixed-phases.csv
hw/stm32h723/capture.py --local --mixed-phases --compare
```

The mixed image uses `bench/firmware/mixed.c`, linked with instructions and
read-only data at 0x8000 in ITCM and writable data and BSS at 0x20002000 in
DTCM. The AXI SRAM startup copies both sections and clears BSS. The stack
starts at 0x20020000. The runner checks the captured CCR on every run
to confirm that both caches are disabled. The compiler uses `-O2`,
`-fwrapv`, `-mfloat-abi=hard` and `-mfpu=fpv5-d16`. Wrapping the signed
matrix accumulators makes their results independent of signed overflow
optimisations. The result contains a DWT delta around the benchmark,
its exit code, and its checksum. Each independent board run returns to DFU.

The [five reference runs](../captures/stm32h723-mixed.csv) agree at
114,446,418 cycles, exit code zero and checksum 0x75076540. The CSV includes
the SHA-256 of the RAM image. Use the same Arm compiler to reproduce that
image. The local mixed comparison checks the digest and results against
the capture and exits 1 if the simulated cycles fall outside the measured
range. A live `--serial SERIAL --mixed --compare` compares against the newly
measured board range. `--repeat` applies to the two mixed profiles.

The phase image adds DWT reads and accumulates four deltas per iteration.
Its code layout differs from the regular mixed image. The comparison
checks the total and each phase against the
[independent captures](../captures/stm32h723-mixed-phases.csv).

For host throughput without a debugger, build the test preset and run
`build/gcc/tests/fluffy_h723 hw/stm32h723/board.toml build/gcc/tests/stm32h723_mixed.elf`.
The driver checks the result and stops at `batch_done`. See the
[performance measurements](../../docs/PERFORMANCE.md#m14-cortex-m7-throughput)
for the cross-version comparison.

`build-dfu.sh mixed-cached` and `mixed-cached-phases` build the same benchmark with its code, data and stack in AXI SRAM and
both caches on. It was measured with `dfu.c` directly, as `capture.py` does not know it. The [three runs](../captures/stm32h723-mixed-cached.csv)
are of the image beside them, which the test `stm32h723_mixed_cached` runs in Fluffy.
`mixed-cached-half` has the AXI bus at half the core clock too, and [its runs](../captures/stm32h723-mixed-cached-half-bus.csv) go with `board-half-bus.toml`.

`--cached` runs the batch, or the probes of `--split`, `--frames`, `--pipeline` or `--flow`, with code, data and stack in AXI SRAM and both caches on.
The caches are off and cleaned before the image returns to DFU. The captures end in `_cached.csv`. Their first sweep has empty caches, and `--compare` is strict, so it
reports [the known differences](../../docs/AS-BUILT.md#the-recorded-probes-with-the-caches-on).

### Stale data, DMA and the USART

```sh
hw/stm32h723/build-dfu.sh stale
hw/stm32h723/stale.py SERIAL stale > stale.csv
```

There are three programs, which `code` and `requests` name in both commands. Each leaves out each step of the caches' maintenance, and then does it right:

- [stale.c](stale.c) for data around DMA1. It also has DMA1 do what the reference manual leaves open, and times it.
- [code.c](code.c) for code that the core or DMA1 writes.
- [requests.c](requests.c) for what USART1 sends and receives by DMA1. It also asks what those do by themselves. USART1 sends to itself through PB14, open-drain with the
  chip's pull-up. On the WeAct board that only goes to header P1: connect nothing there.

Three runs of each on 2026-12-27 gave the same: [stale](../captures/stm32h723-stale.csv), [code](../captures/stm32h723-code.csv) and [requests](../captures/stm32h723-requests.csv).
`board-dma.toml` is the board for them in Fluffy. See [stale data](../../docs/AS-BUILT.md#stale-data).

### Extend the batch

Edit batch.S or split.inc. The sample arguments are a unique label, repeat
count, quoted assembly body and optional offset in halfwords. The two reads
around each body use r0 for CYCCNT, r1 for the start and r3 for the end.
Keep r8, r9 and lr intact. The first read starts on a 32-byte boundary unless
an offset is supplied. Keep the image within 4096 bytes and the result within
48 rows. The 1024-byte result area holds a 64-byte header and 240 cycle counts. Update the
capture and replay test together if the set or ordering of probes changes.

## Debugger probe

The generic and STM32H723 targets assemble the same source at different
addresses. Use **stm32h723.elf** for both sides of the SWD comparison.

```sh
cmake --preset gcc
cmake --build --preset gcc --target fluffy firmware_stm32h723 firmware_generic_m7
ctest --preset gcc -R 'stm32h723|generic_m7'
hw/stm32h723/fluffy.sh
```

The last command runs GDB against Fluffy on localhost port 3334. Set PORT to
use another free port. The probe checks the part field of CPUID, a dual
multiply-add, unsigned division, SVC entry, return to Thread mode and restoration
of a register changed by the handler. It checks that DWT counts advance.
It has no baked-in latency expectations.

### Hardware run with SWD

Use a dedicated STM32H723 test board. The commands reset and halt the CPU,
overwrite the probe area of AXI SRAM and use the top of DTCM for the stack.
The script transfers just the RAM image. It does not program flash.
With an ST-Link connected, run OpenOCD in one terminal.

```sh
openocd -f interface/stlink.cfg -f target/stm32h7x.cfg
```

Run from the repository root in another terminal.

```sh
arm-none-eabi-gdb -nx -batch build/gcc/tests/stm32h723.elf -x hw/stm32h723/ram.gdb
```

The debugger checks the M7 part and cache enables after reset and sets a
hardware breakpoint before semihosting. Reset the board after the session
to boot its installed firmware.

Code and vectors occupy the fixed AXI SRAM window starting at 0x24000000.
The initial stack pointer is 0x20020000, just above 128 KiB of DTCM.
See ST's [RM0468 memory map](https://www.st.com/resource/en/reference_manual/dm00603761.pdf#page=133).
Both caches must be off. Record the board revision, actual CPUID and clock
configuration alongside any capture. The board file models ITCM, DTCM and AXI SRAM. The generic M7 uses eight priority bits for QEMU AN500 comparisons.
The STM32H723 profile uses four.

Compare the result lines from the two GDB sessions. The part number should be
0xC27, SMUAD 23, UDIV 17, SVC_IPSR 11 and restored_r2 16. CPUID revision
bits can differ. The three raw DWT deltas measure adjacent counter reads,
16 dependent additions, and SVC including its handler and exception return.
They include the counter read overhead. Keep raw results when comparing runs.
See the [measured differences](../../docs/AS-BUILT.md#cortex-m7-bring-up).

## Original single probe with a hardware reset

The original single probe uses a system reset to re-enter DFU. It
requires libusb-1.0 development headers, pkg-config and USB permissions.
Build from the repository root. Use a dedicated board and keep power on
and BOOT0 asserted through the entire run, including the automatic reset.
The installed application may start after reset if BOOT0 is low.

```sh
hw/stm32h723/build-dfu.sh
hw/stm32h723/fluffy.sh build/gcc dfu
dfu-util -l
```

With only the target DFU device connected, substitute its serial from
the listing. Wait for USB re-enumeration between the two commands.

```sh
build/dfu/dfu SERIAL run
build/dfu/dfu SERIAL read
```

The helper uses ST's [AN3156](https://www.st.com/resource/en/application_note/cd00264379-getting-started-with-stm32f0-series-and-cortexm0-microcontrollers-stmicroelectronics.pdf)
address pointer and data transfers. The device can support SRAM transfers
even when only flash and option bytes appear in its USB descriptors.
The helper restricts transfers to the probe at 0x24008000 and its results
at 0x24009000, above the ROM workspace documented in
[AN2606](https://www.st.com/resource/en/application_note/cd00167594-stm32-microcontroller-system-memory-boot-mode-stmicroelectronics.pdf#page=314).
It has no flash programming, erase or option-byte commands.

The helper clears the old result, verifies the downloaded code, then asks
the bootloader to leave DFU at the RAM vector table. USB disconnection at
this point is expected. Only a completed result confirms execution. The
probe records the registers and CCR before requesting a system reset.
Power loss or application startup can overwrite the results. A missing
completion marker is not a timing measurement. The DFU image has a separate
startup sequence, so compare it with the same DFU ELF in Fluffy.

The [reference capture](../captures/stm32h723-dfu.txt) was obtained three
times with the same 551-byte RAM image. Its SHA-256 was
`6a35be20ec603d0eaf475a112e7c61b6f5b314a8ec308cc630bfdc6fb8de8d4c`.
Rebuild the gcc test preset and run `ctest --preset gcc -R Stm32h723Dfu`
to replay the functional check without a board. Restore normal BOOT0 selection
and reset to start the installed firmware.
