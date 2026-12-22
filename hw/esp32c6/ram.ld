/* SPDX-License-Identifier: Apache-2.0 */
/* A RAM image for the ESP32-C6 HP CPU, loaded over JTAG after a reset halt.
   It uses the first 64 KiB of HP SRAM, which the ROM has not touched yet. */
ENTRY(_start)
MEMORY { sram (rwx) : ORIGIN = 0x40800000, LENGTH = 56K }
SECTIONS {
  .text : { KEEP(*(.text.start)) *(.text .text.*) *(.rodata .rodata.* .srodata .srodata.*) } > sram
  .data : { *(.data .data.* .sdata .sdata.*) } > sram
  .bss (NOLOAD) : {
    . = ALIGN(4);
    bss_start = .;
    *(.bss .bss.* .sbss .sbss.* COMMON)
    . = ALIGN(4);
    bss_end = .;
  } > sram
  /DISCARD/ : { *(.eh_frame*) }
  stack_top = ORIGIN(sram) + LENGTH(sram);
  /* Pairs of words, tag then value, after a count of pairs. */
  signature = 0x4080E000;
  signature_end = 0x40810000;
}
