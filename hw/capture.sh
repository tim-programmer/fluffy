#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Runs a program from RAM on an RP2040 in its USB bootloader, and saves the results. Flash
# is not touched, and the board returns to its bootloader afterwards.
# usage: capture.sh <compare|timing|dual|fetch> <output.bin> [extra compiler options]
set -eu
here=$(dirname "$0")
program=$1
out=$2
shift 2
elf=$(mktemp --suffix=.elf)
trap 'rm -f "$elf"' EXIT
case "$program $*" in
  *DETAIL*) end=0x20038000 ;;
  compare*|dual*) end=0x2002010C ;;
  *) end=0x2002C008 ;;  # 512 probes.
esac
"$here/build.sh" "$program" "$elf" "$@"
rm -f "$out"
picotool load -x "$elf" > /dev/null
for _ in $(seq 90); do
  sleep 1
  if picotool save -r 0x20020000 $end "$out" > /dev/null 2>&1; then
    # The program writes the magic number last.
    [ "$(head -c 4 "$out" | tr -d '\000')" = "FULF" ] && echo "saved $out" && exit 0
    echo "the program did not finish" >&2
    exit 1
  fi
done
echo "the board did not come back" >&2
exit 1
