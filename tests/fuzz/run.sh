#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Usage: tests/fuzz/run.sh build/fuzz 600 [decoder elf board gdb]
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
build=$1
seconds=$2
shift 2
case $seconds in ''|*[!0-9]*) exit 2;; esac
[ "$seconds" -gt 0 ] || exit 2
if [ "$#" = 0 ]; then set -- decoder elf board gdb; fi
pids=
for name do
  dir=$build/tests/fuzz/$name
  mkdir -p "$dir/corpus"
  case $name in
    decoder) max=4; printf '\000\360\000\370' >"$dir/corpus/bl";;
    elf) max=16384
      arm-none-eabi-gcc -mcpu=cortex-m0plus -nostdlib -Wl,-Ttext=0,-e,reset \
        "$root/tests/firmware/minimal.S" -o "$dir/corpus/minimal";;
    board) max=8192; cp "$root"/boards/*.toml "$root/hw/mcxn947/board.toml" "$dir/corpus/";;
    gdb) max=4096
      printf '$?#3f$g#67' >"$dir/corpus/frames"
      printf 'qXfer:features:read:target.xml:0,fff' >"$dir/corpus/features"
      printf 'm20000000,4' >"$dir/corpus/ram"
      printf 'vCont;s:1' >"$dir/corpus/step"
      printf 'P20=02000000' >"$dir/corpus/riscv-pc"
      printf 'p341' >"$dir/corpus/riscv-csr"
      printf '$Z0,4,2#b2$P20=04000000#51$c#63' >"$dir/corpus/riscv-break";;
    *) echo "unknown target: $name" >&2; exit 2;;
  esac
  "$build/tests/fuzz/fuzz_$name" -max_total_time="$seconds" -max_len="$max" \
    -timeout=15 -print_final_stats=1 -artifact_prefix="$dir/" "$dir/corpus" >"$dir/run.log" 2>&1 &
  pids="$pids $!"
done
result=0
for pid in $pids; do wait "$pid" || result=1; done
for name do
  echo "$name"
  tail -n 6 "$build/tests/fuzz/$name/run.log"
done
exit "$result"
