/* SPDX-License-Identifier: Apache-2.0 */
/* The Non-secure image of tests/firmware/freertos with TZ, at RAM's Non-secure alias. The
   Secure image carries it, as a binary. See secure_main.c. */
MEMORY
{
  RAM (rwx) : ORIGIN = 0x20020000, LENGTH = 0x30000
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
    . = ALIGN(4);
    __preinit_array_start = .; KEEP(*(.preinit_array)) __preinit_array_end = .;
    __init_array_start = .; KEEP(*(SORT(.init_array.*))) KEEP(*(.init_array)) __init_array_end = .;
    __fini_array_start = .; KEEP(*(.fini_array)) __fini_array_end = .;
  } > RAM
  .ARM.exidx : { *(.ARM.exidx*) } > RAM
  .data : { . = ALIGN(4); __data_start = .; *(.data*) . = ALIGN(4); __data_end = .; } > RAM
  __data_load = LOADADDR(.data);
  .bss (NOLOAD) : { . = ALIGN(4); __bss_start__ = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end__ = .; } > RAM
  end = .;
  __end__ = .;
}
