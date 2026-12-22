#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Usage: capture.sh probe.elf output.txt
# Runs a RAM image on an ESP32-C6 through its built-in USB-Serial/JTAG and writes its
# signature, one "tag value" pair per line. Only RAM is written: the flash is untouched, and
# a normal reset runs the installed application again.
set -eu
elf=$(realpath "$1")
out=$2
openocd=${OPENOCD:-$(ls -d "$HOME"/.espressif/tools/openocd-esp32/*/openocd-esp32 | tail -1)/bin/openocd}
scripts=$(dirname "$openocd")/../share/openocd/scripts
nm=${RISCV_NM:-$(dirname "$(command -v "${RISCV_GCC:-riscv32-esp-elf-gcc}" 2>/dev/null || echo .)")/riscv32-esp-elf-nm}
[ -x "$nm" ] || nm=$(ls "$HOME"/.espressif/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-nm | tail -1)
symbol() { "$nm" "$elf" | awk -v name="$1" '$3 == name { print "0x" $1 }'; }
entry=$(symbol _start)
done_pc=$(symbol done)
signature=$(symbol signature)
tcl=$(mktemp)
trap 'rm -f "$tcl"' EXIT
cat > "$tcl" <<TCL
init
reset halt
riscv set_ebreakm off
riscv set_ebreaku off
load_image $elf
verify_image $elf
resume $entry
sleep 500
halt
set pc [lindex [get_reg pc] 1]
if {\$pc != $done_pc} { echo "FLUFFY-ERROR: stopped at \$pc, not done" ; shutdown error }
set count [read_memory $signature 32 1]
if {\$count == 0 || \$count > 2000} { echo "FLUFFY-ERROR: bad count \$count" ; shutdown error }
set words [read_memory [expr {$signature + 4}] 32 [expr {2 * \$count}]]
foreach {tag value} \$words { echo [format "FLUFFY 0x%08X 0x%08X" \$tag \$value] }
shutdown
TCL
log=$(mktemp)
if ! "$openocd" -s "$scripts" -f board/esp32c6-builtin.cfg -f "$tcl" >"$log" 2>&1; then
  grep -E "FLUFFY-ERROR|Error" "$log" >&2 || tail -20 "$log" >&2
  rm -f "$log"
  exit 1
fi
{
  echo "# ESP32-C6 $(grep -o 'Chip revision v[0-9.]*' "$log" | head -1 | cut -d' ' -f3), $(grep -o 'Open On-Chip Debugger [^ ]*' "$log" | head -1 | cut -d' ' -f4)"
  echo "# $(basename "$elf") sha256 $(sha256sum "$elf" | cut -d' ' -f1)"
  echo "# Loaded at reset halt over USB-Serial/JTAG, entered at $entry, signature at $signature"
  grep "^FLUFFY " "$log" | cut -d' ' -f2-
} > "$out"
rm -f "$log"
echo "$(grep -c "^0x" "$out") pairs in $out"
