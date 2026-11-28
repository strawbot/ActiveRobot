// flash_lockout.c — see flash_lockout.h for the public API and why this
// exists. Hand-written subset of pico-sdk's pico_multicore lockout API
// (pico_multicore/multicore.c's multicore_lockout_* functions, read in
// full before writing this), trimmed to this project's fixed roles:
// core0 is always the victim, core1 is always the locker. That fixed
// assignment is what lets this skip pico_sync's mutex_t entirely -- the
// original supports a lockout being requested from EITHER core, which
// needs a lock to serialize two requests racing each other. Here only
// core1 ever calls flash_lockout_start(), and core1's own action-dispatch
// loop (main.c's core1_entry) already runs one action at a time, so there
// is never more than one lockout in flight to serialize against.
//
// Protocol (unchanged from pico-sdk -- it's dictated by the hardware, not
// by pico_multicore's own design): core1 sends an incrementing sentinel
// over the inter-core FIFO. core0's IRQ handler -- RAM-resident
// (__not_in_flash_func) since it runs, and parks, while core1 may be
// mid-erase, when core0 cannot fetch ANY instruction from flash,
// including the rest of its own normal code -- echoes the same sentinel
// back once its own interrupts are disabled, then WFEs in a tight loop
// until core1 changes the sentinel again. core1 waits for that echo
// before touching flash, and __SEV()s to wake core0 when done.
//
// This claims core0's RX half of the inter-core FIFO (SIO_IRQ_PROC0)
// entirely for itself: nothing else uses that direction today (multicore.c's
// own push/pop are used core0->core1 only, for action dispatch), and this
// ISR silently drains anything that doesn't match the current sentinel --
// fine as long as that stays true. If core1 ever needs to send core0
// anything else, that message needs its own channel, not this one.

#include "flash_lockout.h"
#include "RP2040.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "hardware/irq.h"
#include "hardware/timer.h"
#include "pico/platform.h"

// Non-zero start value, same reasoning as pico-sdk's own: reduces the
// chance of a stray 0 word already sitting in the FIFO at boot being
// mistaken for a real request.
static volatile uint32_t lockout_request_id = 0x73a8831eu;
static uint32_t core1_irq_save;

static void __not_in_flash_func(flash_lockout_isr)(void) {
    sio_hw->fifo_st = 0xff; // clear ROE/WOF (same write multicore_fifo_clear_irq uses)
    while (sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS) {
        uint32_t request_id = sio_hw->fifo_rd;
        if (request_id == lockout_request_id) {
            uint32_t save = save_and_disable_interrupts();
            sio_hw->fifo_wr = request_id; // ack: core1 is now waiting for exactly this
            __SEV();
            while (request_id == lockout_request_id) __WFE(); // parked: no flash fetches past this point
            restore_interrupts_from_disabled(save);
        }
    }
}

// Call this AFTER multicore_launch_core1(), never before: the boot ROM
// launch handshake (multicore.c) polls core0's RX FIFO manually for
// core1's echoed replies. Enabling this IRQ on that same FIFO direction
// any earlier steals every echoed word via the interrupt before the
// handshake's own blocking read ever sees it, so it waits forever --
// found by isolating a real boot hang down to exactly this ordering on
// real hardware, not a guess.
void flash_lockout_victim_init(void) {
    // Drain anything already sitting in this FIFO direction and clear any
    // stale pending state for this IRQ BEFORE installing/enabling the
    // handler -- this is a level-triggered IRQ (fires for as long as the
    // FIFO's VLD flag is set), so if either is left over from before this
    // function runs, enabling the IRQ fires it immediately. Harmless by
    // construction once this runs after the handshake above (nothing else
    // sends anything here until a real flash_lockout_start()), but cheap
    // and worth keeping as a guard against whatever runs here next.
    while (sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS) { (void)sio_hw->fifo_rd; }
    sio_hw->fifo_st = 0xff; // clear ROE/WOF
    irq_clear(SIO_IRQ_PROC0);

    irq_set_exclusive_handler(SIO_IRQ_PROC0, flash_lockout_isr);
    irq_set_enabled(SIO_IRQ_PROC0, true);
}

bool flash_lockout_start(uint32_t timeout_ms) {
    uint32_t request_id = ++lockout_request_id;

    core1_irq_save = save_and_disable_interrupts();
    sio_hw->fifo_wr = request_id;
    __SEV();

    uint64_t deadline = time_us_64() + (uint64_t)timeout_ms * 1000u;
    while (time_us_64() < deadline) {
        if ((sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS) && sio_hw->fifo_rd == request_id)
            return true; // core0 confirmed parked
    }
    restore_interrupts_from_disabled(core1_irq_save);
    return false;
}

void flash_lockout_end(void) {
    lockout_request_id++; // mismatches core0's parked request_id -- it wakes and resumes
    __SEV();
    restore_interrupts_from_disabled(core1_irq_save);
}
