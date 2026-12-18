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
#   fpstate      tests/firmware/fpstate_v8m.c, the floating-point state and TrustZone, to
#                mcxn947-fpstate.txt
#   dual         tests/firmware/dual_mcxn947.c, which starts the second core, to
#                mcxn947-dual.txt
#   timing       the timing probes of hw/nrf52/timing and hw/mcxn947/timing, run from RAMX,
#                to mcxn947-timing.txt
#   freertos     tests/firmware/freertos in Secure state, to mcxn947-freertos.txt
#   freertos-tz  the same with the kernel in Non-secure state, to mcxn947-freertos-tz.txt
# usage: capture.sh [n|system|security|fpstate|coprocessor|dual|timing|freertos|freertos-tz...]
# security and fpstate print addresses and stack contents that depend on the compiler, so
# the image itself is kept beside their output, as mcxn947-<name>.elf, for the tests to run.
# The default is all of them, the FreeRTOS ones only if FREERTOS_KERNEL names a
# FreeRTOS-Kernel directory.
# LinkServer is LinkServer on the path unless LINKSERVER names another.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
tests=$here/../tests
linkserver=${LINKSERVER:-LinkServer}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# The timing probes copy themselves to RAMX, which LinkServer does not load.
timing_flags="-DPRINT_RESULTS -DCOPY_PROBES -DMAX_PROBES=1024 -DNO_PENDSV_ENTRY"
all="system security fpstate coprocessor dual timing 1 2 3 4 5 6 7 8 9 10"
[ -n "${FREERTOS_KERNEL:-}" ] && all="$all freertos freertos-tz"
for what in ${*:-$all}; do
  if [ "$what" = freertos ]; then
    "$tests/firmware/freertos/build.sh" "$FREERTOS_KERNEL" mcxn947 "$work/program.elf"
    out=$here/captures/mcxn947-freertos.txt
  elif [ "$what" = freertos-tz ]; then
    "$tests/firmware/freertos/build_tz.sh" "$FREERTOS_KERNEL" "$work/program.elf"
    out=$here/captures/mcxn947-freertos-tz.txt
  elif [ "$what" = dual ]; then
    "$tests/firmware/common/build_m33.sh" mcxn947 "$work/program.elf" \
      "$tests/firmware/dual_mcxn947.c" "$tests/firmware/core1_v8m.S"
    out=$here/captures/mcxn947-dual.txt
  elif [ "$what" = timing ]; then
    timing=$here/nrf52/timing
    "$tests/firmware/common/build_m33.sh" mcxn947_timing "$work/program.elf" \
      "$timing/timing.c" "$timing/probes.S" "$timing/call.S" "$timing/exceptions.S" \
      "$here/mcxn947/timing/probes33.S" $timing_flags
    out=$here/captures/mcxn947-timing.txt
  elif [ "$what" = coprocessor ]; then
    "$tests/firmware/common/build_m33.sh" mcxn947 "$work/program.elf" \
      "$tests/firmware/coprocessor_v8m.c" -DREAL_HW
    out=$here/captures/mcxn947-coprocessor.txt
  elif [ "$what" = fpstate ]; then
    "$tests/firmware/common/build_m33.sh" mcxn947_security "$work/program.elf" \
      "$tests/firmware/fpstate_v8m.c"
    out=$here/captures/mcxn947-fpstate.txt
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
  case $what in
    # Without debug information, which holds this machine's paths. What is loaded is the same.
    security | fpstate)
      "${ARM_STRIP:-arm-none-eabi-strip}" --strip-debug -o "${out%.txt}.elf" "$work/program.elf"
      ;;
  esac
  echo "$what: $(tail -n 1 "$out")"
done
