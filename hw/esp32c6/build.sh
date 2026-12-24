#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Usage: build.sh output.elf [riscv32-elf-gcc] [cpu|intc|plic|clint|systimer|uart|atomic|priv|clock|line|timing|mix]
# Builds the CPU, interrupt, CLINT, system timer, UART, atomics, privilege, clock, second UART, timing or benchmark probe for RV32IMC, which
# both the ESP32-C6 and Fluffy's hart run.
set -eu
here=$(dirname "$0")
compiler=${2:-${RISCV_GCC:-riscv32-esp-elf-gcc}}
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
  timing) sources=$(mktemp --suffix=.c); trap 'rm -f "$sources"' EXIT
    python3 "$here/timing.py" write "$sources" ;;
  mix) sources="$here/mix.c" ;;
  *) echo "unknown probe ${3}" >&2; exit 2 ;;
esac
"$compiler" -march=rv32imc_zicsr -mabi=ilp32 -O2 -ffreestanding -fno-builtin -nostdlib \
    -nostartfiles -mno-relax -fwrapv -Wl,--no-warn-rwx-segments -Wall -Wextra -T "$here/ram.ld" \
    "$here/start.S" $sources -o "$1"
