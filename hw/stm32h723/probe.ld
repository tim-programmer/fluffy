/* SPDX-License-Identifier: Apache-2.0 */
ENTRY(reset)
SECTIONS
{
  .text image_base : { KEEP(*(.vectors)) *(.text) *(.text.*) *(.rodata*) }
  ASSERT(SIZEOF(.text) <= 0x20000, "probe exceeds fixed AXI SRAM")
}
