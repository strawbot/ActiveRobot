// multicore.c — see multicore.h for why this is a hand-written subset of
// pico-sdk's pico_multicore module rather than a vendored copy.

#include "hardware/structs/sio.h"
#include "hardware/structs/scb.h"
#include "RP2040.h" // __SEV()/__WFE() CMSIS intrinsics -- same bare include project_defs.h already uses
#include "multicore.h"

// 2KB -- a placeholder sized for "core1 launches and runs a trivial
// action-dispatch loop" bring-up, not a final budget. Revisit once
// core1's real workload (NN inference, LittleFS) is known; a stack
// overflow here silently corrupts whatever RAM follows it, since this
// hand-written launcher skips the stack-guard installation pico-sdk's
// own core1_wrapper() would normally do (see multicore.h's header for
// why that's an accepted tradeoff for now).
#define CORE1_STACK_WORDS 512
static uint32_t core1_stack[CORE1_STACK_WORDS];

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
