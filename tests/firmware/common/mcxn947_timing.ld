/* SPDX-License-Identifier: Apache-2.0 */
/* mcxn947.ld, plus the sections of hw/nrf52/timing's probes. The probes run from RAMX through
   its Secure alias at 0x14000000, so that they are fetched through the code bus, as from
   flash. LinkServer will not load there, so they are loaded with the program and copied
   (timing.c, built with COPY_PROBES). */
MEMORY
{
  RAM (rwx) : ORIGIN = 0x30008000, LENGTH = 0x38000
}
ENTRY(reset)
__stack = ORIGIN(RAM) + LENGTH(RAM);
SECTIONS
{
  .text : {
    __vectors = .;
    KEEP(*(.vectors))
    *(.text*)
    KEEP(*(.init)) KEEP(*(.fini))
    *(.rodata*)
    /* Older toolchains add this; here it cannot land where the probes load. */
    KEEP(*(.eh_frame*))
    . = ALIGN(4);
    __probes = .; KEEP(*(.probes)) __probes_end = .;
    . = ALIGN(4);
    __preinit_array_start = .; KEEP(*(.preinit_array)) __preinit_array_end = .;
    __init_array_start = .; KEEP(*(SORT(.init_array.*))) KEEP(*(.init_array)) __init_array_end = .;
    __fini_array_start = .; KEEP(*(.fini_array)) __fini_array_end = .;
  } > RAM
  . = ALIGN(16);
  .probes.text 0x14000000 : AT(LOADADDR(.text) + SIZEOF(.text) + 16) {
    __probes_text_start = .; *(.probes.text) . = ALIGN(4); __probes_text_end = .;
  }
  __probes_text_load = LOADADDR(.probes.text);
  . = LOADADDR(.probes.text) + SIZEOF(.probes.text);
  .ARM.exidx . : { *(.ARM.exidx*) } > RAM
  .data : { . = ALIGN(4); __data_start = .; *(.data*) . = ALIGN(4); __data_end = .; } > RAM
  __data_load = LOADADDR(.data);
  .bss (NOLOAD) : { . = ALIGN(4); __bss_start__ = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end__ = .; } > RAM
  .arena (NOLOAD) : { . = ALIGN(64); *(.arena*) } > RAM
  .results (NOLOAD) : { . = ALIGN(4); *(.results) } > RAM
  end = .;
  __end__ = .;
}
