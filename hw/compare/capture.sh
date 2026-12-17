#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Runs the comparison program on an RP2040 in USB bootloader mode and saves the results.
# It runs from RAM, and flash is not changed. The board ends up back in the bootloader.
#
# usage: capture.sh <seed> <output.bin> [chunk to record in detail]
set -eu
here=$(dirname "$0")
elf=$(mktemp --suffix=.elf)
trap 'rm -f "$elf"' EXIT
end=0x2002010C
if [ $# -gt 2 ]; then
  end=0x20030000
  "$here/build.sh" "$1" "$elf" -DDETAIL="$3"
else
  "$here/build.sh" "$1" "$elf"
fi
picotool load -x "$elf" > /dev/null
for _ in $(seq 90); do
  sleep 1
  if picotool save -r 0x20020000 $end "$2" > /dev/null 2>&1; then
    # The program writes the magic number last.
    [ "$(head -c 4 "$2")" = "FULF" ] && echo "saved $2" && exit 0
    echo "the program did not finish" >&2
    exit 1
  fi
done
echo "the board did not come back" >&2
exit 1
