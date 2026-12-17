#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# usage: build.sh <seed> <output.elf> [extra compiler options]
set -eu
here=$(dirname "$0")
seed=$1
out=$2
shift 2
"${ARM_GCC:-arm-none-eabi-gcc}" -mcpu=cortex-m0plus -O2 -Wall -Wextra -Werror \
  -masm-syntax-unified -ffreestanding -nostdlib --param=min-pagesize=0 -DSEED="$seed" "$@" \
  -T "$here/ram.ld" -Wl,--no-warn-rwx-segments -o "$out" "$here/compare.c" -lgcc
