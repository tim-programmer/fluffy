# SPDX-License-Identifier: Apache-2.0
# Run from the repository root with the stm32h723 ELF and a dedicated OpenOCD.
target remote localhost:3333
monitor reset halt
if ((*(unsigned int *)0xe000ed00 >> 4) & 0xfff) != 0xc27
  echo Expected Cortex-M7\n
  quit 1
end
if (*(unsigned int *)0xe000ed14 & 0x30000) != 0
  echo Reset must leave both caches disabled\n
  quit 1
end
if (unsigned int)&image_base != 0x24000000
  echo Expected the AXI SRAM image\n
  quit 1
end
# This probe consists of one section. Restrict the transfer to its RAM window.
restore build/gcc/tests/stm32h723.elf 0 0x24000000 0x24020000
compare-sections .text
set *(unsigned int *)0xe000edfc = 0x01000000
set *(unsigned int *)0xe0001fb0 = 0xc5acce55
set $sp = *(unsigned int *)0x24000000
set $pc = *(unsigned int *)0x24000004 & ~1
source hw/stm32h723/results.gdb
