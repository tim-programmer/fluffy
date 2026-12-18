#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Runs the comparison programs on a nice!nano's nRF52840 and keeps the results in
# hw/captures, for the tests to replay on Fluffy. See run.sh.
# usage: capture.sh [name...]   names: itblock, timing, seed1 to seed10; default all
set -eu
here=$(cd "$(dirname "$0")" && pwd)
captures="$here/../captures"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
results_size() {
  arm-none-eabi-nm "$1" | awk '$3 == "__results" { b = strtonum("0x" $1) }
    $3 == "__results_end" { e = strtonum("0x" $1) } END { print e - b }'
}
capture() {  # name program [options]
  name=$1
  program=$2
  shift 2
  "$here/build.sh" "$program" "$work/p.elf" "$work/p.uf2" "$@"
  "$here/run.sh" "$work/p.uf2" "$captures/nrf52840-$name.bin" "$(results_size "$work/p.elf")"
}
[ $# -eq 0 ] && set -- itblock timing seed1 seed2 seed3 seed4 seed5 seed6 seed7 seed8 seed9 seed10
for name in "$@"; do
  case $name in
    seed*) capture "$name" compare "-DSEED=${name#seed}" ;;
    *) capture "$name" "$name" ;;
  esac
done
