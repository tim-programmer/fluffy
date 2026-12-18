/* SPDX-License-Identifier: Apache-2.0 */
/* The Secure image of tests/firmware/freertos with TZ. See secure_main.c. Code and gateways
   run at RAM's Non-secure alias, which the SAU leaves Secure except where it says otherwise;
   everything is loaded through the Secure alias, 0x10000000 higher. */
MEMORY
{
  CODE (rx) : ORIGIN = 0x20008000, LENGTH = 0x17000
  NSC (rx) : ORIGIN = 0x2001F000, LENGTH = 0x1000
  NS (rw) : ORIGIN = 0x30020000, LENGTH = 0x30000
  DATA (rw) : ORIGIN = 0x30050000, LENGTH = 0x10000
}
ENTRY(secure_reset)
__stack = ORIGIN(DATA) + LENGTH(DATA);
SECTIONS
{
  .text : AT(0x30008000) { KEEP(*(.vectors)) *(.text*) *(.rodata*) } > CODE
  .gnu.sgstubs : AT(0x3001F000) { *(.gnu.sgstubs*) } > NSC
  .data : { *(.data*) } > DATA
  .bss (NOLOAD) : { . = ALIGN(4); __bss_start__ = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end__ = .; } > DATA
  .ns_image : { KEEP(*(.ns_image)) } > NS
}
