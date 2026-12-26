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
if [ "${2:-}" = cached ]; then extra=-DPROBE_CACHED; fi
source=batch.S
tcm=
case ${1:-} in
  mixed|mixed-phases|mixed-cached|mixed-cached-phases|mixed-cached-half)
    profile=${1#mixed}
    profile=${profile#-}
    sh "$here/build-mixed.sh" "$out/batch.elf" arm-none-eabi-gcc "$profile"
    arm-none-eabi-objcopy -O binary "$out/batch.elf" "$out/batch.bin"
    exit 0 ;;
  flow) set -- -DPROBE_FLOW; tcm=1 ;;
  pipeline) set -- -DPROBE_PIPELINE; tcm=1 ;;
  itcm) set -- -DPROBE_ITCM ;;
  context|integer|frames|state) source=$1.S; set -- ;;
  stale|code|requests) source=$1.c; set -- -Os -ffreestanding -Wall -Wextra -Werror ;;
  split) set -- -DPROBE_SPLIT ;;
  "") set -- ;;
  *) echo "usage: $0 [flow|pipeline|mixed|mixed-phases|mixed-cached|mixed-cached-phases|mixed-cached-half|split|context|itcm|integer|frames|state|stale|code|requests]" >&2; exit 2 ;;
esac
if [ -n "$tcm" ] && [ -z "$extra" ]; then extra="-DPROBE_ITCM -DPROBE_DTCM"; fi
arm-none-eabi-gcc -mcpu=cortex-m7 -mthumb -g -nostdlib -DPROBE_DFU -DPROBE_BATCH $extra "$@" \
  -Wl,--defsym=image_base=0x24008000 -T "$here/probe.ld" "$here/probe.S" "$here/$source" -o "$out/batch.elf"
arm-none-eabi-objcopy -O binary "$out/batch.elf" "$out/batch.bin"
