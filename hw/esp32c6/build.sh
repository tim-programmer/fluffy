#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Usage: build.sh output.elf [riscv32-elf-gcc]
# Builds the probe for RV32IMC, which both the ESP32-C6 and Fluffy's hart run.
set -eu
here=$(dirname "$0")
compiler=${2:-${RISCV_GCC:-riscv32-esp-elf-gcc}}
"$compiler" -march=rv32imc_zicsr -mabi=ilp32 -O2 -ffreestanding -fno-builtin -nostdlib \
    -nostartfiles -mno-relax -fwrapv -Wl,--no-warn-rwx-segments -Wall -Wextra -T "$here/ram.ld" \
    "$here/start.S" "$here/probe.c" -o "$1"
