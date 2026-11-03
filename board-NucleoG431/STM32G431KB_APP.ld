/* Linker script for the limb-bus node application on the NUCLEO-G431KB
 * (STM32G431KBU6: 128 KB flash in 2 KB pages, 32 KB RAM).
 *
 * Flash is split into the four regions of limb_board/
 * SMA_Limb_Bus_Firmware_Update.md §1, on 2 KB page boundaries:
 *
 *   0x08000000   4 KB  BOOT_CHECK   pages 0-1    -- never touched by an update
 *   0x08001000   2 KB  UPDATE_META  page  2      -- never touched by an update
 *   0x08001800  60 KB  APP_LOWER    pages 3-32   -- this build links here
 *   0x08010800  60 KB  APP_UPPER    pages 33-62  -- update staging
 *   0x0801F800   2 KB  (spare)      page  63
 *
 * The two app slots are equal (the design requires it) and the app must fit
 * in one: LENGTH below is that limit, and the linker fails the build if the
 * image grows past it. The spare top page is unallocated; the sma_node
 * calibration-parameter region (reference/analog_current_controller_v1_*.md,
 * 2-4 pages at the top of flash) would take it, and more would come out of
 * the two slots.
 *
 * Keep in step with boot_check/main.c, Board/limb_update_flash.c and
 * VECT_TAB_OFFSET in the Makefile (0x1800 bytes from 0x08000000).
 *
 * RAM: SRAM1 (16 KB) + SRAM2 (6 KB) are contiguous from 0x20000000; the
 * 10 KB CCM SRAM is aliased right after them, so all 32 KB is one region.
 * The DMA ring is pinned to the start of RAM (SRAM1) by .dma_buf below.
 */

ENTRY(Reset_Handler)

_estack = ORIGIN(RAM) + LENGTH(RAM);

_Min_Heap_Size = 0x0;
_Min_Stack_Size = 0x800;

MEMORY
{
  RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 32K
  FLASH (rx)  : ORIGIN = 0x08001800, LENGTH = 60K
}

SECTIONS
{
  /* Padded to LIMB_APP_VECTOR_TABLE_RESERVE (limb_bus_update.h) so
   * .limb_app_header lands at the fixed offset the boot stub expects. */
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
    . = 0x200;
  } >FLASH

  /* limb_bus_update.h's limb_app_header_t -- patched post-build, see
   * limb_bus_update_header.c and the Makefile. */
  .limb_app_header :
  {
    . = ALIGN(4);
    KEEP(*(.limb_app_header))
    . = ALIGN(4);
  } >FLASH

  .text :
  {
    . = ALIGN(4);
    *(.text)
    *(.text*)
    *(.glue_7)
    *(.glue_7t)
    *(.eh_frame)

    KEEP (*(.init))
    KEEP (*(.fini))

    . = ALIGN(4);
    _etext = .;
  } >FLASH

  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
  } >FLASH

  .ARM.extab (READONLY) :
  {
    . = ALIGN(4);
    *(.ARM.extab* .gnu.linkonce.armextab.*)
    . = ALIGN(4);
  } >FLASH

  .ARM (READONLY) :
  {
    . = ALIGN(4);
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
    . = ALIGN(4);
  } >FLASH

  .preinit_array (READONLY) :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP (*(.preinit_array*))
    PROVIDE_HIDDEN (__preinit_array_end = .);
    . = ALIGN(4);
  } >FLASH

  .init_array (READONLY) :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__init_array_start = .);
    KEEP (*(SORT(.init_array.*)))
    KEEP (*(.init_array*))
    PROVIDE_HIDDEN (__init_array_end = .);
    . = ALIGN(4);
  } >FLASH

  .fini_array (READONLY) :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__fini_array_start = .);
    KEEP (*(SORT(.fini_array.*)))
    KEEP (*(.fini_array*))
    PROVIDE_HIDDEN (__fini_array_end = .);
    . = ALIGN(4);
  } >FLASH

  /* DMA buffers first: the start of RAM is SRAM1. */
  .dma_buf (NOLOAD) :
  {
    . = ALIGN(4);
    *(.dma_buf)
    . = ALIGN(4);
  } >RAM

  _sidata = LOADADDR(.data);

  .data :
  {
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    *(.RamFunc)
    *(.RamFunc*)
    . = ALIGN(4);
    _edata = .;
  } >RAM AT> FLASH

  . = ALIGN(4);
  .bss :
  {
    _sbss = .;
    __bss_start__ = _sbss;
    *(.bss)
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
    __bss_end__ = _ebss;
  } >RAM

  /* Checks that enough RAM is left for the stack; _sstack is where
   * Robot/diagnostics/canary writes its canary words. */
  ._user_heap_stack :
  {
    . = ALIGN(8);
    PROVIDE ( end = . );
    PROVIDE ( _end = . );
    . = . + _Min_Heap_Size;
    _sstack = .;
    . = . + _Min_Stack_Size;
    . = ALIGN(8);
  } >RAM

  /DISCARD/ :
  {
    libc.a ( * )
    libm.a ( * )
    libgcc.a ( * )
  }

  .ARM.attributes 0 : { *(.ARM.attributes) }
}
