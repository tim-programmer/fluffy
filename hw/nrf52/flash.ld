/* SPDX-License-Identifier: Apache-2.0 */
/* The application area of the nRF52840 with the S140 SoftDevice and the UF2 bootloader. */
MEMORY
{
  FLASH (rx) : ORIGIN = 0x26000, LENGTH = 0xA8000 - 0x26000
  RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 256K
}
ENTRY(reset)
SECTIONS
{
  .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) . = ALIGN(4); } > FLASH
  .data : { *(.data*) } > RAM AT > FLASH
  .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM
}
