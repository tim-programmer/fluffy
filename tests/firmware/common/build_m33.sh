#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Builds a Cortex-M33 image, with the FPU, to run from RAM in Secure state: on QEMU's
# mps2-an505 (layout an505), or on an MCXN947 loaded by LinkServer (layout mcxn947), and on
# Fluffy's boards for both. start_ram.S takes the place of the C library's start file, since
# a debugger's reset leaves the boot ROM's state.
# usage: build_m33.sh <an505|mcxn947> <output.elf> <source> [compiler options...]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
gcc=${ARM_GCC:-arm-none-eabi-gcc}
layout=$1
out=$2
source=$3
shift 3
flags="-mcpu=cortex-m33 -mfloat-abi=hard -mfpu=fpv5-sp-d16"
crt=""
for file in crti.o crtbegin.o crtend.o crtn.o; do
  # shellcheck disable=SC2086
  crt="$crt $($gcc $flags -print-file-name=$file)"
done
# shellcheck disable=SC2086
$gcc $flags -O2 -g -Wall -Werror -masm-syntax-unified --specs=rdimon.specs -nostartfiles \
  -T "$here/$layout.ld" -Wl,--no-warn-rwx-segments -I"$here/.." "$@" -o "$out" \
  "$here/startup.S" "$here/start_ram.S" "$source" $crt
