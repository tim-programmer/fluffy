#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Usage: build-mixed.sh output.elf [arm-none-eabi-gcc] [phases]
set -eu
here=$(dirname "$0")
out="$1.objects"
compiler=${2:-arm-none-eabi-gcc}
mkdir -p "$out"
flags="-mcpu=cortex-m7 -mthumb -mfloat-abi=hard -mfpu=fpv5-d16 -O2"
profile=
if [ "${3:-}" = phases ]; then profile=-DMIXED_PHASES; fi
"$compiler" $flags -c -DPROBE_DFU -DPROBE_BATCH "$here/probe.S" -o "$out/probe.o"
"$compiler" $flags $profile -c "$here/mixed.S" -o "$out/runner.o"
"$compiler" $flags $profile -fwrapv -DMIXED_CAPTURE -c "$here/../../bench/firmware/mixed.c" -o "$out/mixed.o"
"$compiler" $flags -nostartfiles -T "$here/mixed.ld" "$out/probe.o" "$out/runner.o" \
      "$out/mixed.o" -lc -o "$1"
