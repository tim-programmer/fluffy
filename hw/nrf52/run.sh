#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Runs a program built by build.sh on the nRF52840 of a nice!nano in its UF2 bootloader, and
# saves its results: what the RAM program left at 0x20020000, as Fluffy's run of the same
# ELF writes to standard output. Only the application area of flash is written: the
# bootloader, SoftDevice and MBR are left alone. The board returns to its bootloader.
# usage: run.sh <program.uf2> <output.bin> [size in bytes, default 16376]
set -eu
here=$(dirname "$0")
uf2=$1
out=$2
size=${3:-16376}
label=NICENANO
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

find_drive() { lsblk -rno NAME,LABEL | awk -v l="$label" '$2 == l { print "/dev/" $1; exit }'; }
mounted_at() { lsblk -no MOUNTPOINT "$1" 2>/dev/null | head -n 1; }
# Mounts the drive afresh, so that nothing is read from an old cache.
remount() {
  dev=$(find_drive)
  [ -n "$dev" ] || return 1
  [ -n "$(mounted_at "$dev")" ] && { udisksctl unmount -b "$dev" > /dev/null 2>&1 || return 1; }
  udisksctl mount -b "$dev" > /dev/null 2>&1 || return 1
  at=$(mounted_at "$dev")
  [ -n "$at" ] && [ -f "$at/INFO_UF2.TXT" ] && echo "$at"
}

at=$(remount) || { echo "no $label drive: is the board in its bootloader?" >&2; exit 1; }
grep -q "Board-ID: nRF52840-nicenano" "$at/INFO_UF2.TXT" || { echo "not a nice!nano" >&2; exit 1; }
# A new tag for this run, in word 8 of the loader's vector table: byte 32 of the first
# block's data, which starts 32 bytes into the block.
tag=$(od -An -N4 -tx4 /dev/urandom | tr -d ' ')
cp "$uf2" "$work/program.uf2"
python3 -I "$here/uf2.py" tag "$work/program.uf2" "$tag"
cp "$work/program.uf2" "$at/" && sync
udisksctl unmount -b "$(find_drive)" > /dev/null 2>&1 || true
for _ in $(seq 120); do
  sleep 2
  at=$(remount) || continue
  python3 -I "$here/uf2.py" read "$at/CURRENT.UF2" 0xA8000 $((size + 8)) "$work/raw.bin" || continue
  magic=$(od -An -N4 -tx4 "$work/raw.bin" | tr -d ' ')
  found=$(od -An -j4 -N4 -tx4 "$work/raw.bin" | tr -d ' ')
  if [ "$magic" = 464c5546 ] && [ "$found" = "$tag" ]; then
    tail -c +9 "$work/raw.bin" > "$out"
    echo "saved $out"
    exit 0
  fi
done
echo "no results from this run: the program may have hung, or the board did not come back" >&2
exit 1
