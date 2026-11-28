/* memmap_activerobot.ld — ActiveRobot's RP2040 linker script.
 *
 * The FLASH-side layout (boot2 / vector table / .text / .rodata / exidx /
 * binary_info, and the data_cpy_table consumed by crt0.S's reset handler)
 * is pico-sdk's own pico_crt0/rp2040/memmap_default.ld, copied verbatim --
 * that part is bootrom-contract-sensitive and already correct.
 *
 * The RAM side is rewritten: upstream puts the core-0 stack in the SCRATCH_Y
 * bank (a separate 4K block at 0x20041000), disjoint from .bss/.heap. That's
 * fine for pico-sdk's own purposes but doesn't fit Robot/diagnostics/canary's
 * contract (_sstack/_estack/_Min_Stack_Size describe a single watched region
 * "bottom of free RAM .. top of stack", see canary.h). Here the stack lives
 * at the top of the single 256K RAM bank instead, directly above a small
 * fixed heap, so _sstack/_estack bound exactly the memory the canary fills
 * and watches. SCRATCH_X/SCRATCH_Y are unused (no core1, no flash-XIP-safe
 * code this pass) and folded away.
 */

MEMORY
{
    FLASH(rx) : ORIGIN = 0x10000000, LENGTH = 16M
    RAM(rwx)  : ORIGIN = 0x20000000, LENGTH = 256k
}

ENTRY(_entry_point)

/* The actual stack/heap budgets are the PICO_STACK_SIZE/PICO_HEAP_SIZE C
 * macros baked into crt0.S's ".space StackSize"/".space HeapSize" spacers
 * (see platformio.ini's -DPICO_STACK_SIZE=0x2000) — this script measures
 * the real reserved size via SIZEOF() below rather than duplicating the
 * number, so the two can never disagree. */

SECTIONS
{
    .flash_begin : {
        __flash_binary_start = .;
    } > FLASH

    .boot2 : {
        __boot2_start__ = .;
        KEEP (*(.boot2))
        __boot2_end__ = .;
    } > FLASH

    ASSERT(__boot2_end__ - __boot2_start__ == 256,
        "ERROR: Pico second stage bootloader must be 256 bytes in size")

    .text : {
        __logical_binary_start = .;
        KEEP (*(.vectors))
        KEEP (*(.binary_info_header))
        __binary_info_header_end = .;
        KEEP (*(.embedded_block))
        __embedded_block_end = .;
        KEEP (*(.reset))
        *(.init)
        *(EXCLUDE_FILE(*libgcc.a: *libc.a:*lib_a-mem*.o *libm.a:) .text*)
        *(.fini)
        *crtbegin.o(.ctors)
        *crtbegin?.o(.ctors)
        *(EXCLUDE_FILE(*crtend?.o *crtend.o) .ctors)
        *(SORT(.ctors.*))
        *(.ctors)
        *crtbegin.o(.dtors)
        *crtbegin?.o(.dtors)
        *(EXCLUDE_FILE(*crtend?.o *crtend.o) .dtors)
        *(SORT(.dtors.*))
        *(.dtors)

        . = ALIGN(4);
        PROVIDE_HIDDEN (__preinit_array_start = .);
        KEEP(*(SORT(.preinit_array.*)))
        KEEP(*(.preinit_array))
        PROVIDE_HIDDEN (__preinit_array_end = .);

        . = ALIGN(4);
        PROVIDE_HIDDEN (__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN (__init_array_end = .);

        . = ALIGN(4);
        PROVIDE_HIDDEN (__fini_array_start = .);
        *(SORT(.fini_array.*))
        *(.fini_array)
        PROVIDE_HIDDEN (__fini_array_end = .);

        *(.eh_frame*)
        . = ALIGN(4);
    } > FLASH

    .rodata : {
        *(EXCLUDE_FILE(*libgcc.a: *libc.a:*lib_a-mem*.o *libm.a:) .rodata*)
        . = ALIGN(4);
        *(SORT_BY_ALIGNMENT(SORT_BY_NAME(.flashdata*)))
        . = ALIGN(4);
    } > FLASH

    .ARM.extab : {
        *(.ARM.extab* .gnu.linkonce.armextab.*)
    } > FLASH

    __exidx_start = .;
    .ARM.exidx : {
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
    } > FLASH
    __exidx_end = .;

    . = ALIGN(4);
    __binary_info_start = .;
    .binary_info : {
        KEEP(*(.binary_info.keep.*))
        *(.binary_info.*)
    } > FLASH
    __binary_info_end = .;
    . = ALIGN(4);

    .ram_vector_table (NOLOAD): {
        *(.ram_vector_table)
    } > RAM

    .uninitialized_data (NOLOAD): {
        . = ALIGN(4);
        *(.uninitialized_data*)
    } > RAM

    .data : {
        __data_start__ = .;
        *(vtable)
        *(.time_critical*)
        *(.text*)
        . = ALIGN(4);
        *(.rodata*)
        . = ALIGN(4);
        *(.data*)
        . = ALIGN(4);
        *(.after_data.*)
        . = ALIGN(4);
        PROVIDE_HIDDEN (__mutex_array_start = .);
        KEEP(*(SORT(.mutex_array.*)))
        KEEP(*(.mutex_array))
        PROVIDE_HIDDEN (__mutex_array_end = .);
        . = ALIGN(4);
        *(.jcr)
        . = ALIGN(4);
    } > RAM AT> FLASH

    .tdata : {
        . = ALIGN(4);
        *(.tdata .tdata.* .gnu.linkonce.td.*)
        __tdata_end = .;
    } > RAM AT> FLASH
    PROVIDE(__data_end__ = .);

    __etext = LOADADDR(.data);

    .tbss (NOLOAD) : {
        . = ALIGN(4);
        __bss_start__ = .;
        __tls_base = .;
        *(.tbss .tbss.* .gnu.linkonce.tb.*)
        *(.tcommon)
        __tls_end = .;
    } > RAM

    .bss (NOLOAD) : {
        . = ALIGN(4);
        __tbss_end = .;
        *(SORT_BY_ALIGNMENT(SORT_BY_NAME(.bss*)))
        *(COMMON)
        . = ALIGN(4);
        __bss_end__ = .;
    } > RAM

    /* Fixed, small, unused by Robot/TimbreOS (no malloc — DICT_STATIC_ONLY),
     * reserved only because libgcc/newlib startup glue expects it to exist. */
    .heap (NOLOAD): {
        . = ALIGN(4);
        __end__ = .;
        end = __end__;
        KEEP(*(.heap*))
        . = ALIGN(4);
        __HeapLimit = .;
    } > RAM

    /* flash.c's XIP-safe helpers run from here while flash is busy. Empty in
     * this pass (fs_hw_flash isn't wired yet — see board CLAUDE.md), folded
     * into main RAM instead of pico-sdk's separate SCRATCH_X/Y banks since
     * nothing else (no core1) needs those banks reserved. */
    .scratch_x (NOLOAD): {
        __scratch_x_start__ = .;
        *(.scratch_x.*)
        . = ALIGN(4);
        __scratch_x_end__ = .;
    } > RAM
    __scratch_x_source__ = __scratch_x_start__; /* nothing to copy: load == run */

    .scratch_y (NOLOAD): {
        __scratch_y_start__ = .;
        *(.scratch_y.*)
        . = ALIGN(4);
        __scratch_y_end__ = .;
    } > RAM
    __scratch_y_source__ = __scratch_y_start__;

    /* .stack_dummy only exists so crt0.S's ".space StackSize" spacer has
     * somewhere to be linked (NOLOAD, costs no flash bytes) and so
     * SIZEOF(.stack_dummy) below reliably equals the StackSize macro ActiveRobot
     * was built with. The linker places it wherever the next free address in
     * RAM happens to be (right after .heap here) — that placement is NOT the
     * real stack. The *real* stack is the region computed just below,
     * anchored at the actual top of RAM, because that is where crt0.S's
     * vector table points the CPU's initial SP (word 0: __StackTop) and
     * where it will actually grow downward into. _sstack/_estack bound that
     * real region, which Robot/diagnostics/canary fills and watches. */
    .stack_dummy (NOLOAD): {
        . = ALIGN(8);
        KEEP(*(.stack*))
    } > RAM

    /* pico_standard_binary_info and crt0.S's embedded_end_block reference
     * __flash_binary_end — pico-sdk's own memmap_default.ld defines this
     * via a trailing .flash_end output section; kept verbatim. */
    .flash_end : {
        KEEP(*(.embedded_end_block*))
        PROVIDE(__flash_binary_end = .);
    } > FLASH

    /* The upper 15M of this 16M chip is Robot/storage/fs's partition (see
     * Board/fs_hw_flash.c's FS_PARTITION_OFFSET, the one other place this
     * 1M boundary is written down -- keep both in sync by hand, there's
     * no shared header between a linker script and C). This catches
     * firmware growth silently encroaching on that partition before it
     * ever gets far enough to actually corrupt it. */
    ASSERT(__flash_binary_end <= ORIGIN(FLASH) + 1M, "firmware has grown past the 1M reserved for it -- move the fs partition boundary (Board/fs_hw_flash.c) and this ASSERT together")

    __StackTop    = ORIGIN(RAM) + LENGTH(RAM);
    __StackBottom = __StackTop - SIZEOF(.stack_dummy);
    PROVIDE(__stack = __StackTop);

    /* no core1 stack is launched this pass; keep the symbol crt0.S/platform.c
     * reference, pointing at the (unused) top of the main stack region */
    __StackOneBottom = __StackBottom;
    __StackOneTop    = __StackTop;

    _sstack         = __StackBottom;             /* bottom of the watched stack region */
    _estack         = __StackTop;                /* top of RAM / initial SP */
    _Min_Stack_Size = SIZEOF(.stack_dummy);

    /* pico-sdk's newlib_interface.c's _sbrk() caps heap growth at
     * __StackLimit. In upstream's own layout the stack lives in a disjoint
     * SCRATCH_Y bank, so that cap is literally top-of-RAM; here the real
     * stack IS within RAM (see the .stack_dummy comment above), so the
     * safe cap is __StackBottom, not the top. DICT_STATIC_ONLY means
     * Robot/TimbreOS never actually calls malloc/sbrk, so this is a
     * guard rail, not a load-bearing value. */
    __StackLimit = __StackBottom;

    ASSERT(__StackBottom >= __HeapLimit, "region RAM overflowed (heap + bss run into the stack)")

    PROVIDE (__heap_start = __end__);
    PROVIDE (__heap_end = __HeapLimit);
    PROVIDE (_end = __end__);
    PROVIDE (__llvm_libc_heap_limit = __HeapLimit);

    ASSERT(__binary_info_header_end - __logical_binary_start <= 256, "Binary info must be in first 256 bytes of the binary")
}
