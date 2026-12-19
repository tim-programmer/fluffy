#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
set -eu
cd "$(dirname "$0")/../.."
here=hw/stm32h723
out=build/dfu
mkdir -p "$out"
arm-none-eabi-gcc -mcpu=cortex-m7 -mthumb -g -nostdlib -DPROBE_DFU \
  -Wl,--defsym=image_base=0x24008000 -T "$here/probe.ld" "$here/probe.S" -o "$out/probe.elf"
arm-none-eabi-objcopy -O binary "$out/probe.elf" "$out/probe.bin"
sed 's/vector-table = 0x24000000/vector-table = 0x24008000/' "$here/board.toml" > "$out/board.toml"
# shellcheck disable=SC2046
cc -O2 -Wall -Wextra -Werror "$here/dfu.c" $(pkg-config --cflags --libs libusb-1.0) -o "$out/dfu"

extra=
if [ "${2:-}" = dtcm ]; then extra=-DPROBE_DTCM; fi
source=batch.S
case ${1:-} in
  itcm) set -- -DPROBE_ITCM ;;
  context|integer|frames|state) source=$1.S; set -- ;;
  split) set -- -DPROBE_SPLIT ;;
  "") set -- ;;
  *) echo "usage: $0 [split|context|itcm|integer|frames|state]" >&2; exit 2 ;;
esac
arm-none-eabi-gcc -mcpu=cortex-m7 -mthumb -g -nostdlib -DPROBE_DFU -DPROBE_BATCH $extra "$@" \
  -Wl,--defsym=image_base=0x24008000 -T "$here/probe.ld" "$here/probe.S" "$here/$source" -o "$out/batch.elf"
arm-none-eabi-objcopy -O binary "$out/batch.elf" "$out/batch.bin"
