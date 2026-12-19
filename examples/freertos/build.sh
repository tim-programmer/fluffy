#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build both examples from a local FreeRTOS-Kernel V11.3.3 checkout.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$here/../..
src=$root/tests/firmware/freertos
kernel=${1:?supply the path to FreeRTOS-Kernel}
out=${2:?supply the output directory}
mkdir -p "$out"
"$src/build.sh" "$kernel" mcxn947 "$out/freertos_mcxn947.elf"
"$src/build_tz.sh" "$kernel" "$out/freertos_tz_mcxn947.elf"
cp "$root/hw/mcxn947/board.toml" "$out/mcxn947.toml"
cp "$here/suite.toml" "$out/"
