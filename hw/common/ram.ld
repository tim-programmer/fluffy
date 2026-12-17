/* SPDX-License-Identifier: Apache-2.0 */
/* Everything in RAM, at addresses both the RP2040 and the generic board have. */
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
  .text : { *(.text.start) *(.text*) *(.rodata*) *(.snippets)
    . = ALIGN(4); __probes = .; *(.probes) __probes_end = .; } > RAM
  .data : { *(.data*) } > RAM
  .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM
  .probes.text 0x20008000 : { *(.probes.text) } > RAM
  .arena (NOLOAD) : {
    *(.arena.data) . = ALIGN(0x1000);
    *(.arena.stack) . = ALIGN(0x1000);
    *(.arena.code) . = ALIGN(0x1000);
    *(.arena.shared)
  } > ARENA
  .results (NOLOAD) : { *(.results) . = ALIGN(0x1000); *(.detail) } > RESULTS
}
