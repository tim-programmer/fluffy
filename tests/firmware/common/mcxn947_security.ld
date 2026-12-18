/* SPDX-License-Identifier: Apache-2.0 */
/* mcxn947.ld, plus Non-secure code and data (.ns_text and .ns_data) linked at 0x20048000, the
   Non-secure alias of RAM past the Secure program, and loaded through the Secure alias, as
   LinkServer will not load at a Non-secure address. Secure code keeps to 0x30008000 to
   0x30047FFF. */
MEMORY
{
  RAM (rwx) : ORIGIN = 0x30008000, LENGTH = 0x40000
  NS (rwx) : ORIGIN = 0x20048000, LENGTH = 0x18000
  NS_LOAD (rwx) : ORIGIN = 0x30048000, LENGTH = 0x18000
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
  .ns : { KEEP(*(.ns_data)) *(.ns_text*) } > NS AT > NS_LOAD
}
