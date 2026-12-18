#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Builds tests/firmware/freertos with FreeRTOS's ARM_CM33_NTZ port, running in Secure state
# alone, for QEMU's mps2-an505 (an505) or an MCXN947 (mcxn947), as build_m33.sh does.
# usage: build.sh <FreeRTOS-Kernel directory> <an505|mcxn947> <output.elf>
set -eu
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1
port=$kernel/portable/GCC/ARM_CM33_NTZ/non_secure
exec "$here/../common/build_m33.sh" "$2" "$3" "$here/main.c" -I"$here" -I"$kernel/include" \
  -I"$port" "$kernel/tasks.c" "$kernel/queue.c" "$kernel/list.c" "$kernel/timers.c" \
  "$kernel/event_groups.c" "$kernel/stream_buffer.c" "$kernel/portable/MemMang/heap_4.c" \
  "$port/port.c" "$port/portasm.c"
