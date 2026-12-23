ENTRY(reset)
SECTIONS {
  .text 0x24008000 : { KEEP(*(.vectors)) *(.text) . = ALIGN(8); }
  .itcm 0x24009000 : { *(.itcm) . = ALIGN(4); table = .; *(.table) table_end = .; }
  code_load = ADDR(.itcm); code_start = ADDR(.itcm); code_end = ADDR(.itcm)+SIZEOF(.itcm);
  ASSERT(code_end <= 0x24018000, "axi")
}
