ENTRY(_start)
SECTIONS {
  .text 0x02000000 : { *(.text) }
  .itcm 0x01000000 : { *(.itcm) }
  .itcm_end 0x01007FF8 : { *(.itcm_end) }
}
