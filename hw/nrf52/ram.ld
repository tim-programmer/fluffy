/* SPDX-License-Identifier: Apache-2.0 */
/* A program run from RAM, at addresses the nRF52840 and hw/nrf52/board.toml share. The
   flash loader copies it to 0x20000000 and calls _start. Results are left at 0x20020000. */
MEMORY
{
  RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 64K
  ARENA (rwx) : ORIGIN = 0x20010000, LENGTH = 64K
  RESULTS (rw) : ORIGIN = 0x20020000, LENGTH = 96K
}
ENTRY(_start)
__stack = ORIGIN(RAM) + LENGTH(RAM);
SECTIONS
{
  .text : { *(.text.start) *(.text*) *(.rodata*) . = ALIGN(4);
    __probes = .; KEEP(*(.probes)) __probes_end = .; } > RAM
  .data : { *(.data*) . = ALIGN(4); } > RAM
  /* Timing probes run from the same RAM through the Code RAM alias at 0x00800000, so that
     instructions are fetched as from flash, by the I-Code bus. */
  .probes.text 0x00808000 : AT(0x20008000) { *(.probes.text) }
  .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > RAM
  .arena (NOLOAD) : { *(.arena*) } > ARENA
  .results (NOLOAD) : { __results = .; *(.results) . = ALIGN(4); __results_end = .; } > RESULTS
}
