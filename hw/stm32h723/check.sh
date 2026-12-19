#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Run all six strict comparisons sequentially. Each one shares build/dfu.
set -eu
cd "$(dirname "$0")/../.."
case "$#:${1:-}" in
  1:--local) ;;
  2:--serial) ;;
  *) echo "usage: $0 --local | --serial SERIAL" >&2; exit 2 ;;
esac
out=build/dfu/check
mkdir -p "$out"
capture=hw/stm32h723/capture.py
if [ "$1" = --serial ]; then
  "$capture" "$@" --state > "$out/state.csv"
  diff -u hw/captures/stm32h723-state.csv "$out/state.csv"
fi
for name in integer context batch split itcm frames; do
  echo "Checking $name"
  case "$name" in
    integer|context) "$capture" "$@" --compare "--$name" > "$out/$name.csv" ;;
    batch) "$capture" "$@" --compare --dtcm > "$out/batch_dtcm.csv" ;;
    *) "$capture" "$@" --compare --dtcm "--$name" > "$out/${name}_dtcm.csv" ;;
  esac
done
