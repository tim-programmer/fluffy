#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Usage: build.sh output.elf [riscv32-elf-gcc] [cpu|intc|plic|clint|systimer|uart|atomic|priv|clock|line|lpline|timing|mix|lp|lpwake|lpuart|lptimes|lptiming|lpmixed|lplock]
# Builds the CPU, interrupt, CLINT, system timer, UART, atomics, privilege, clock, second UART (on UART0 or the LP UART), timing or benchmark probe for RV32IMC, which
# both the ESP32-C6 and Fluffy's hart run.
# lp, lpwake, lpuart, lptimes, lptiming, lpmixed and lplock are pairs of programs, for RV32IMAC: one for the HP CPU and one for the LP core.
set -eu
here=$(dirname "$0")
compiler=${2:-${RISCV_GCC:-riscv32-esp-elf-gcc}}
march=rv32imc_zicsr
case ${3:-cpu} in
  cpu) sources="$here/probe.c" ;;
  intc) sources="$here/intc.S $here/intc.c" ;;
  plic) sources="-DSELECT_PLIC $here/intc.S $here/intc.c" ;;
  clint) sources="$here/intc.S $here/clint.c" ;;
  systimer) sources="$here/intc.S $here/systimer.c" ;;
  uart) sources="$here/intc.S $here/uart.c" ;;
  atomic) sources="$here/atomic.c" ;;
  priv) sources="$here/priv.S $here/priv.c" ;;
  clock) sources="$here/clock.c" ;;
  line) sources="$here/line.c" ;;
  lpline) sources="-DLP_UART $here/line.c" ;;
  timing) sources=$(mktemp --suffix=.c); trap 'rm -f "$sources"' EXIT
    python3 "$here/timing.py" write "$sources" ;;
  mix) sources="$here/mix.c" ;;
  lp|lpwake|lpuart|lptimes|lptiming|lpmixed|lplock)  # Two programs. The LP core's is linked by itself, and the other includes its bytes.
    march=rv32imac_zicsr
    parts=$(mktemp -d); trap 'rm -rf "$parts"' EXIT
    core=$3
    if [ "$3" = lpmixed ]; then core=lptiming; fi  # More sequences for the same program.
    if [ "$3" = lptimes ]; then core=lpuart; fi    # It only has to start and sleep.
    "$compiler" -march=$march -mabi=ilp32 -O2 -ffreestanding -fno-builtin -nostdlib \
        -nostartfiles -mno-relax -fwrapv -Wl,--no-warn-rwx-segments -Wall -Wextra \
        -T "$here/lp.ld" "$here/lp_start.S" "$here/${core}_core.c" -o "$parts/lp_core.elf"
    "${compiler%gcc}objcopy" -O binary "$parts/lp_core.elf" "$parts/lp_core.bin"
    half="$here/$3.c"
    if [ "$core" = lptiming ]; then
      half="$parts/$3.c"
      python3 "$here/lptiming.py" write "${3#lp}" "$half"
    fi
    sources="-I$here -I$parts -Wa,-I$parts $half" ;;
  *) echo "unknown probe ${3}" >&2; exit 2 ;;
esac
"$compiler" -march=$march -mabi=ilp32 -O2 -ffreestanding -fno-builtin -nostdlib \
    -nostartfiles -mno-relax -fwrapv -Wl,--no-warn-rwx-segments -Wall -Wextra -T "$here/ram.ld" \
    "$here/start.S" $sources -o "$1"
