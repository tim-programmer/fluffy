#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Usage: fluffy.sh [build/gcc] [dfu|batch]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
build=${1:-build/gcc}
elf=$build/tests/stm32h723.elf
board=$here/board.toml
script=$here/results.gdb
if [ "${2:-}" = batch ]; then
  elf=build/dfu/batch.elf
  board=build/dfu/board.toml
  script=$here/batch.gdb
elif [ "${2:-}" = dfu ]; then
  elf=build/dfu/probe.elf
  board=build/dfu/board.toml
fi
if [ "${2:-}" = dfu ] || [ "${2:-}" = batch ]; then
  # The H723 ROM leaves CONTROL.FPCA set on entry to the RAM image.
  set -- -ex 'set $control = 4'
else
  set --
fi
port=${PORT:-3334}
"$build/fluffy" run --board "$board" --gdb "$port" --max-cycles "${MAX_CYCLES:-100000}" "$elf" &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
arm-none-eabi-gdb -nx -batch "$elf" -ex "target remote localhost:$port" "$@" -x "$script"
