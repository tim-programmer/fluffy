#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Builds tests/firmware/freertos with FreeRTOS's TrustZone port for the MCXN947, as one ELF
# file: the Secure image (secure_main.c and the port's Secure side), carrying the Non-secure
# one (main.c, the kernel and the C library) as a binary. The Secure image is linked twice,
# so that the gateways the Non-secure image calls stay where they were.
# usage: build_tz.sh <FreeRTOS-Kernel directory> <output.elf>
set -eu
here=$(cd "$(dirname "$0")" && pwd)
common=$here/../common
kernel=$1
out=$2
gcc=${ARM_GCC:-arm-none-eabi-gcc}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
flags="-mcpu=cortex-m33 -mfloat-abi=hard -mfpu=fpv5-sp-d16 -O2 -g -Wall -Werror -DTZ -I$here"
port=$kernel/portable/GCC/ARM_CM33
secure="$here/secure_main.c $port/secure/secure_context.c $port/secure/secure_context_port.c
  $port/secure/secure_heap.c $port/secure/secure_init.c"

link_secure() {  # <extra options...>
  # shellcheck disable=SC2086
  $gcc $flags -mcmse -nostdlib -ffreestanding -I"$port/secure" -T "$here/secure.ld" \
    -Wl,--no-warn-rwx-segments -Wl,--section-start=.gnu.sgstubs=0x2001F000 \
    -Wl,--cmse-implib,--out-implib="$work/gateways.o" "$@" \
    -o "$out" $secure -lgcc
}

crt=""
for file in crti.o crtbegin.o crtend.o crtn.o; do
  # shellcheck disable=SC2086
  crt="$crt $($gcc $flags -print-file-name=$file)"
done

printf '.section .ns_image, "a"\n.incbin "%s"\n' "$work/nonsecure.bin" > "$work/ns_image.S"
: > "$work/nonsecure.bin"
link_secure "$work/ns_image.S"
# shellcheck disable=SC2086
$gcc $flags -masm-syntax-unified --specs=rdimon.specs -nostartfiles -T "$here/nonsecure.ld" \
  -Wl,--no-warn-rwx-segments -I"$kernel/include" -I"$port/non_secure" -I"$port/secure" \
  -I"$common/.." -o "$work/nonsecure.elf" \
  "$common/startup.S" "$common/start_ram.S" "$here/main.c" \
  "$kernel/tasks.c" "$kernel/queue.c" "$kernel/list.c" "$kernel/timers.c" \
  "$kernel/event_groups.c" "$kernel/stream_buffer.c" "$kernel/portable/MemMang/heap_4.c" \
  "$port/non_secure/port.c" "$port/non_secure/portasm.c" "$work/gateways.o" $crt
arm-none-eabi-objcopy -O binary "$work/nonsecure.elf" "$work/nonsecure.bin"
cp "$work/gateways.o" "$work/gateways_in.o"
link_secure -Wl,--in-implib="$work/gateways_in.o" "$work/ns_image.S"
