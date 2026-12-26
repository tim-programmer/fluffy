#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Usage: build-mixed.sh output.elf [arm-none-eabi-gcc] [phases|cached|cached-phases|cached-half]
# With `cached`, code, data and stack are in AXI SRAM and both caches are on.
# `cached-half` has the AXI bus at half the core clock too.
set -eu
here=$(dirname "$0")
out="$1.objects"
compiler=${2:-arm-none-eabi-gcc}
mkdir -p "$out"
flags="-mcpu=cortex-m7 -mthumb -mfloat-abi=hard -mfpu=fpv5-d16 -O2"
profile=
place=
case "${3:-}" in
  *phases) profile=-DMIXED_PHASES ;;
  *half) profile=-DMIXED_HALF_BUS ;;
esac
case "${3:-}" in
  cached*)
    profile="$profile -DMIXED_CACHED"
    place="-Wl,--defsym=code_base=0x24010000 -Wl,--defsym=data_base=0x24018000" ;;
esac
"$compiler" $flags -c -DPROBE_DFU -DPROBE_BATCH "$here/probe.S" -o "$out/probe.o"
"$compiler" $flags $profile -c "$here/mixed.S" -o "$out/runner.o"
"$compiler" $flags $profile -fwrapv -DMIXED_CAPTURE -c "$here/../../bench/firmware/mixed.c" -o "$out/mixed.o"
"$compiler" $flags -nostartfiles $place -T "$here/mixed.ld" "$out/probe.o" "$out/runner.o" \
      "$out/mixed.o" -lc -o "$1"
