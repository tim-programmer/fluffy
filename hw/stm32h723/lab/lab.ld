ENTRY(reset)
SECTIONS {
  .text 0x24008000 : { KEEP(*(.vectors)) *(.text) . = ALIGN(8); }
  .itcm 0x1000 : AT(ADDR(.text)+SIZEOF(.text)) { *(.itcm) . = ALIGN(4); table = .; *(.table) table_end = .; }
  code_load = LOADADDR(.itcm); code_start = ADDR(.itcm); code_end = ADDR(.itcm)+SIZEOF(.itcm);
  ASSERT(code_load + SIZEOF(.itcm) <= 0x24018000, "image")
  ASSERT(code_end <= 0x10000, "itcm")
}
