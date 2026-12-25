/* SPDX-License-Identifier: Apache-2.0 */
/* The LP core's half of a pair of images for the ESP32-C6. It runs from the start of LP SRAM, where
   the HP CPU's half, which holds it, copies it. What the two share is at 0x50002000: see lp.h. */
ENTRY(lp_reset)
MEMORY { lp_sram (rwx) : ORIGIN = 0x50000000, LENGTH = 8K }
SECTIONS {
  .lp : {
    KEEP(*(.text.vectors))
    *(.text .text.* .rodata .rodata.* .srodata .srodata.* .data .data.* .sdata .sdata.*
      .bss .bss.* .sbss .sbss.* COMMON)
    . = ALIGN(4);
  } > lp_sram
  /DISCARD/ : { *(.eh_frame*) }
}
