/* SPDX-License-Identifier: Apache-2.0 */
/* A program loaded into the MCXN947's RAM by a debugger, through its Secure alias at
   0x30000000, as the primary core starts in Secure state. The first 32 KB are left for
   tests, which share them with QEMU's AN505 (an505.ld) so that addresses match. Fluffy's
   hw/mcxn947/board.toml has the same memory. */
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
