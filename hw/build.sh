#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Builds one of the programs in hw: compare, timing, dual or fetch.
# usage: build.sh <compare|timing|dual|fetch> <output.elf> [extra compiler options]
set -eu
here=$(dirname "$0")
program=$1
out=$2
shift 2
"${ARM_GCC:-arm-none-eabi-gcc}" -mcpu=cortex-m0plus -O2 -Wall -Wextra -Werror \
  -Wa,--fatal-warnings -masm-syntax-unified -ffreestanding -nostdlib --param=min-pagesize=0 "$@" \
  -T "$here/common/ram.ld" -Wl,--no-warn-rwx-segments -o "$out" "$here/$program"/*.[cS] -lgcc
