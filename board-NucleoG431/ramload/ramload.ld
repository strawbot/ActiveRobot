/* RAM mini-loader: code and stack in SRAM2 (0x20004000, the ROM loader's Write Memory accepts it),
   data in SRAM1 (free once the ROM loader has jumped here). */
ENTRY(Reset_Handler)
MEMORY
{
  CODE (rx)  : ORIGIN = 0x20004000, LENGTH = 5K
  DATA (rwx) : ORIGIN = 0x20000000, LENGTH = 8K
}
SECTIONS
{
  .text :
  {
    KEEP(*(.isr_vector))
    *(.text*)
    *(.rodata*)
    . = ALIGN(4);
  } >CODE
  .bss (NOLOAD) : { *(.bss*) *(COMMON) } >DATA
  /DISCARD/ : { *(.ARM.*) *(.comment) *(.note*) }
}
