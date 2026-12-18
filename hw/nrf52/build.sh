#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Builds a program for the nRF52840: the RAM program as an ELF, which Fluffy's tests run, and
# a UF2 image of the flash loader carrying it, which run.sh puts on the board.
# usage: build.sh <compare|...> <output.elf> <output.uf2> [extra compiler options]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
program=$1
elf=$2
uf2=$3
shift 3
gcc=${ARM_GCC:-arm-none-eabi-gcc}
flags="-mcpu=cortex-m4 -mfloat-abi=hard -mfpu=fpv4-sp-d16 -O2 -Wall -Werror -ffreestanding
  -nostdlib -masm-syntax-unified"
case $program in
  compare) sources="$here/../../tests/firmware/compare_v7m.c"
    extra="-DHW_RESULTS -DREAL_M4 -DBUFFERS=0x20010000 -I$here/../../tests/firmware" ;;
  *) sources="$here/$program"/*.[cS]; extra="" ;;
esac
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# shellcheck disable=SC2086
$gcc $flags $extra "$@" -T "$here/ram.ld" -Wl,--no-warn-rwx-segments -o "$elf" \
  "$here/start.S" $sources -lgcc
arm-none-eabi-objcopy -O binary -j .text -j .data -j .probes.text "$elf" "$work/payload.bin"
offset=$(arm-none-eabi-nm "$elf" | awk '$3 == "loader_return" { print "0x" $1 }')
# shellcheck disable=SC2086
$gcc $flags -T "$here/flash.ld" -Wl,--no-warn-rwx-segments -o "$work/loader.elf" \
  -DPAYLOAD="\"$work/payload.bin\"" -DLOADER_RETURN_OFFSET="($offset - 0x20000000)" \
  "$here/loader.c" "$here/payload.S"
arm-none-eabi-objcopy -O binary "$work/loader.elf" "$work/loader.bin"
python3 -I "$here/uf2.py" pack "$work/loader.bin" 0x26000 "$uf2"
