/* SPDX-License-Identifier: Apache-2.0 */
ENTRY(reset)
image_base = 0x24008000;
SECTIONS {
  /* Unwind tables, which some newlib builds carry, would land on .data's load address. */
  /DISCARD/ : { *(.ARM.exidx*) *(.eh_frame*) }
  .text image_base : {
    KEEP(*(.vectors))
    *probe.o(.text* .rodata*)
    *runner.o(.text*)
    . = ALIGN(4);
  }
  .itcm 0x8000 : AT(ADDR(.text) + SIZEOF(.text)) {
    *(.text* .rodata*)
    . = ALIGN(4);
  }
  .data 0x20002000 : AT(LOADADDR(.itcm) + SIZEOF(.itcm)) {
    *(.data*)
    . = ALIGN(4);
  }
  .bss (NOLOAD) : {
    *(.bss* COMMON)
    . = ALIGN(4);
  }
  code_load = LOADADDR(.itcm);
  code_start = ADDR(.itcm);
  code_end = ADDR(.itcm) + SIZEOF(.itcm);
  data_load = LOADADDR(.data);
  data_start = ADDR(.data);
  data_end = ADDR(.data) + SIZEOF(.data);
  bss_end = ADDR(.bss) + SIZEOF(.bss);
  ASSERT(data_load + SIZEOF(.data) <= 0x24009000, "DFU result buffer overlap")
  ASSERT(code_end <= 0x10000, "ITCM overflow")
  ASSERT(bss_end <= 0x2001c000, "DTCM stack overlap")
}
