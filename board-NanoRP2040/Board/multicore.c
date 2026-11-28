// multicore.c — see multicore.h for why this is a hand-written subset of
// pico-sdk's pico_multicore module rather than a vendored copy.

#include "hardware/structs/sio.h"
#include "hardware/structs/scb.h"
#include "RP2040.h" // __SEV()/__WFE() CMSIS intrinsics -- same bare include project_defs.h already uses
#include "multicore.h"

// 8KB -- matches core0's own PICO_STACK_SIZE (platformio.ini). Raised
// from the original 2KB placeholder once Robot/storage/fs's flash
// operations, dispatched to core1 via Board/fs_hw_flash.c, measured at
// up to ~1KB of real usage -- too close to the old budget for comfort.
// The canary below (added at the same time) is what actually confirmed
// that, rather than guessing; this hand-written launcher still skips the
// stack-guard installation pico-sdk's own core1_wrapper() would normally
// do (see multicore.h's header for why that's an accepted tradeoff), so
// the canary is the only thing standing between a future heavier
// workload and a silent overflow.
#define CORE1_STACK_WORDS 2048
static uint32_t core1_stack[CORE1_STACK_WORDS];

#define CORE1_STACK_CANARY_WORD 0xDEADBEEFu

// High-water mark, in bytes, of how much of core1_stack has ever been
// touched -- scans down from the top (same direction the stack actually
// grows) for the first non-canary word. 0 means "launched, but core1
// hasn't run anything stack-hungry yet or hasn't been checked since
// launch"; CORE1_STACK_WORDS*4 (the full size) with no margin left means
// an overflow likely already corrupted whatever's allocated right after
// this array -- treat that reading as a red flag, not just a number.
uint32_t multicore_core1_stack_hwm_bytes(void) {
    for (int i = 0; i < CORE1_STACK_WORDS; i++) {
        if (core1_stack[i] != CORE1_STACK_CANARY_WORD) {
            return (uint32_t)(CORE1_STACK_WORDS - i) * 4u;
        }
    }
    return 0;
}

void multicore_fifo_push_blocking(uint32_t data) {
    while (!(sio_hw->fifo_st & SIO_FIFO_ST_RDY_BITS)) { }
    sio_hw->fifo_wr = data;
    __SEV(); // wake the other core if it's WFE-waiting in pop_blocking
}

uint32_t multicore_fifo_pop_blocking(void) {
    while (!(sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS)) { __WFE(); }
    return sio_hw->fifo_rd;
}

// Core1 starts executing from the boot ROM after reset, which itself
// waits on the inter-core FIFO for the launch handshake below. Once that
// handshake completes, the boot ROM sets core1's SP to the value we sent
// and jumps to the trampoline address we sent -- this trampoline is what
// actually runs at that point. It just pops the real entry point off the
// two words multicore_launch_core1() placed at the bottom of core1's new
// stack and jumps to it directly, skipping pico-sdk's own
// core1_wrapper() (which exists to install a stack guard and run
// per-core C++/newlib initializers -- this board's firmware is plain C
// with no such initializers to run).
static void __attribute__((naked)) core1_trampoline(void) {
    __asm volatile ("pop {r0, pc}"); // r0 unused filler, pc = the real entry point
}

void multicore_launch_core1(void (*entry)(void)) {
    for (int i = 0; i < CORE1_STACK_WORDS; i++) core1_stack[i] = CORE1_STACK_CANARY_WORD;

    uint32_t *sp = core1_stack + CORE1_STACK_WORDS;
    sp -= 2;
    sp[0] = (uint32_t)entry; // popped into r0 by core1_trampoline -- unused
    sp[1] = (uint32_t)entry; // popped into pc -- where core1_trampoline actually jumps

    // RP2040 boot ROM's documented core1 launch sequence: push
    // 0, 0, 1, vector_table, sp, trampoline over the FIFO one value at a
    // time, draining the read FIFO and signalling an event before the
    // first 0 (in case core1 is already waiting on it from a previous
    // boot ROM state), and waiting for each pushed value to be echoed
    // back exactly before sending the next. This handshake is fixed in
    // the boot ROM on core1's side -- not something this code can
    // simplify away, unlike everything else pico_multicore normally adds
    // on top of it.
    uint32_t vector_table = scb_hw->vtor;
    uint32_t cmd_sequence[6] = { 0, 0, 1, vector_table, (uint32_t)sp, (uint32_t)core1_trampoline };
    uint32_t seq = 0;
    while (seq < 6) {
        uint32_t cmd = cmd_sequence[seq];
        if (cmd == 0) {
            while (sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS) { (void)sio_hw->fifo_rd; }
            __SEV();
        }
        multicore_fifo_push_blocking(cmd);
        uint32_t response = multicore_fifo_pop_blocking();
        seq = (cmd == response) ? seq + 1 : 0;
    }
}
