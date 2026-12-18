#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Runs tests/firmware/compare_v7m.c on QEMU's model of a Cortex-M4 board, and keeps what it
# prints in tests/captures, for the compare_v7m tests to check Fluffy against.
# usage: capture.sh [seed...]   (default: 1 to 10)
# QEMU is qemu-system-arm on the path unless QEMU names another.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
gcc=${ARM_GCC:-arm-none-eabi-gcc}
qemu=${QEMU:-qemu-system-arm}
flags="-mcpu=cortex-m4 -mfloat-abi=soft"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
crt=""
for file in rdimon-crt0.o crti.o crtbegin.o crtend.o crtn.o; do
  crt="$crt $($gcc $flags -print-file-name=$file)"
done
mkdir -p "$here/captures"
for seed in ${*:-1 2 3 4 5 6 7 8 9 10}; do
  # shellcheck disable=SC2086
  $gcc $flags -O2 -g -Wall -Werror --specs=rdimon.specs -nostartfiles \
    -T "$here/firmware/common/generic.ld" -Wl,--no-warn-rwx-segments -DSEED="$seed" \
    -o "$work/compare.elf" "$here/firmware/common/startup.S" "$here/firmware/compare_v7m.c" $crt
  "$qemu" -M mps2-an386 -nographic -monitor none -serial none \
    -semihosting-config enable=on,target=native -kernel "$work/compare.elf" \
    > "$here/captures/qemu-m4-seed$seed.txt"
  echo "seed $seed: $(tail -n 1 "$here/captures/qemu-m4-seed$seed.txt")"
done
"$qemu" --version | head -n 1
