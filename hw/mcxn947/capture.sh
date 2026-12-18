#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Runs programs from RAM on the MCXN947 of an FRDM-MCXN947 board, through NXP's LinkServer,
# and keeps what they print in hw/captures for Fluffy's hw/mcxn947/board.toml to be checked
# against. Flash is not touched. Programs are built with REAL_HW, so that they also do what
# QEMU models differently:
#   <n>      tests/firmware/compare_v7m.c with seed n, to mcxn947-seed<n>.txt
#   system   tests/firmware/system_v8m.c, to mcxn947-system.txt
#   security tests/firmware/security_v8m.c, Secure and Non-secure code, to
#            mcxn947-security.txt
#   coprocessor  tests/firmware/coprocessor_v8m.c, to mcxn947-coprocessor.txt
# usage: capture.sh [n|system|security|coprocessor...]   (default: all of them)
# LinkServer is LinkServer on the path unless LINKSERVER names another.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
tests=$here/../tests
linkserver=${LINKSERVER:-LinkServer}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for what in ${*:-system security coprocessor 1 2 3 4 5 6 7 8 9 10}; do
  if [ "$what" = coprocessor ]; then
    "$tests/firmware/common/build_m33.sh" mcxn947 "$work/program.elf" \
      "$tests/firmware/coprocessor_v8m.c" -DREAL_HW
    out=$here/captures/mcxn947-coprocessor.txt
  elif [ "$what" = security ]; then
    "$tests/firmware/common/build_m33.sh" mcxn947_security "$work/program.elf" \
      "$tests/firmware/security_v8m.c" -mcmse -DREAL_HW
    out=$here/captures/mcxn947-security.txt
  elif [ "$what" = system ]; then
    "$tests/firmware/common/build_m33.sh" mcxn947 "$work/program.elf" \
      "$tests/firmware/system_v8m.c" -DREAL_HW
    out=$here/captures/mcxn947-system.txt
  else
    "$tests/firmware/common/build_m33.sh" mcxn947 "$work/program.elf" \
      "$tests/firmware/compare_v7m.c" -DSEED="$what" -DBUFFERS=0x30050000 -DREAL_HW
    out=$here/captures/mcxn947-seed$what.txt
  fi
  "$linkserver" run --mode semihost --exit-timeout 120 MCXN947:FRDM-MCXN947 \
    "$work/program.elf" 2> "$work/log" | grep -v '^INFO' > "$out" || {
    cat "$work/log" >&2
    exit 1
  }
  echo "$what: $(tail -n 1 "$out")"
done
