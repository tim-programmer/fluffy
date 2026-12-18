#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Runs tests/firmware/compare_v7m.c on QEMU's model of a Cortex-M4 board, and keeps what it
# prints in tests/captures, for the compare_v7m tests to check Fluffy against. Each seed is
# built twice: for software floating point (qemu-m4-seed<n>.txt), and for the FPU
# (qemu-m4f-seed<n>.txt), when the sequences use it too. Then for the Cortex-M33 of the
# mps2-an505 (qemu-m33-seed<n>.txt), in Secure state with the FPU, with what Armv8-M adds;
# and tests/firmware/system_v8m.c for it (qemu-m33-system.txt). With FREERTOS_KERNEL naming a
# FreeRTOS-Kernel directory, also tests/firmware/freertos (qemu-m33-freertos.txt).
# usage: capture.sh [seed...]   (default: 1 to 10)
# QEMU is qemu-system-arm on the path unless QEMU names another.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
gcc=${ARM_GCC:-arm-none-eabi-gcc}
qemu=${QEMU:-qemu-system-arm}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$here/captures"
for variant in m4 m4f; do
  case $variant in
    m4) flags="-mcpu=cortex-m4 -mfloat-abi=soft" ;;
    m4f) flags="-mcpu=cortex-m4 -mfloat-abi=hard -mfpu=fpv4-sp-d16" ;;
  esac
  crt=""
  for file in rdimon-crt0.o crti.o crtbegin.o crtend.o crtn.o; do
    crt="$crt $($gcc $flags -print-file-name=$file)"
  done
  for seed in ${*:-1 2 3 4 5 6 7 8 9 10}; do
    # shellcheck disable=SC2086
    $gcc $flags -O2 -g -Wall -Werror --specs=rdimon.specs -nostartfiles \
      -T "$here/firmware/common/generic.ld" -Wl,--no-warn-rwx-segments -DSEED="$seed" \
      -o "$work/compare.elf" "$here/firmware/common/startup.S" \
      "$here/firmware/compare_v7m.c" $crt
    "$qemu" -M mps2-an386 -nographic -monitor none -serial none \
      -semihosting-config enable=on,target=native -kernel "$work/compare.elf" \
      > "$here/captures/qemu-$variant-seed$seed.txt"
    echo "$variant seed $seed: $(tail -n 1 "$here/captures/qemu-$variant-seed$seed.txt")"
  done
done
for seed in ${*:-1 2 3 4 5 6 7 8 9 10}; do
  ARM_GCC=$gcc "$here/firmware/common/build_m33.sh" an505 "$work/compare.elf" \
    "$here/firmware/compare_v7m.c" -DSEED="$seed" -DBUFFERS=0x38100000
  "$qemu" -M mps2-an505 -nographic -monitor none -serial none \
    -semihosting-config enable=on,target=native -kernel "$work/compare.elf" \
    > "$here/captures/qemu-m33-seed$seed.txt"
  echo "m33 seed $seed: $(tail -n 1 "$here/captures/qemu-m33-seed$seed.txt")"
done
ARM_GCC=$gcc "$here/firmware/common/build_m33.sh" an505 "$work/system.elf" \
  "$here/firmware/system_v8m.c"
"$qemu" -M mps2-an505 -nographic -monitor none -serial none \
  -semihosting-config enable=on,target=native -kernel "$work/system.elf" \
  > "$here/captures/qemu-m33-system.txt"
echo "m33 system: $(tail -n 1 "$here/captures/qemu-m33-system.txt")"
if [ -n "${FREERTOS_KERNEL:-}" ]; then
  ARM_GCC=$gcc "$here/firmware/freertos/build.sh" "$FREERTOS_KERNEL" an505 "$work/freertos.elf"
  "$qemu" -M mps2-an505 -nographic -monitor none -serial none \
    -semihosting-config enable=on,target=native -kernel "$work/freertos.elf" \
    > "$here/captures/qemu-m33-freertos.txt"
  echo "m33 freertos: $(tail -n 1 "$here/captures/qemu-m33-freertos.txt")"
fi
"$qemu" --version | head -n 1
