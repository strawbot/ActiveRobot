// flash_lockout.h — the one piece multicore.h's header deliberately left
// out: making it safe for core1 to erase/program flash while core0 keeps
// running from it. See flash_lockout.c for the full protocol. Needed
// because hardware_flash's flash_range_erase/flash_range_program are only
// safe for the CALLING core to use while flash-resident (they handle
// their own core's XIP re-entry) -- they say nothing about the OTHER
// core, which must not fetch any instruction from flash for the whole
// duration or it will fetch garbage/stall indefinitely.
//
// Fixed roles, unlike pico-sdk's generic pico_multicore lockout API:
// core0 is always the victim (TimbreOS's scheduler runs from flash),
// core1 is always the locker -- the only place flash_range_erase/program
// are ever actually called from; Board/fs_hw_flash.c (Robot/storage/fs's
// hardware bind) dispatches to core1 and parks itself on core0 waiting,
// even though fs_* calls themselves are made from core0. See
// flash_lockout.c's header for what the fixed roles buy: no mutex
// needed, since only one lockout is ever in flight.

#ifndef BOARD_FLASH_LOCKOUT_H_
#define BOARD_FLASH_LOCKOUT_H_

#include <stdbool.h>
#include <stdint.h>

// Call once, on core0, AFTER multicore_launch_core1() -- never before.
// Installs the FIFO IRQ handler flash_lockout_start() depends on, on the
// same FIFO direction the core1 boot-ROM launch handshake itself polls;
// enabling it before that handshake finishes steals its replies and
// hangs the board at boot (found on real hardware, not a guess -- see
// flash_lockout.c). Never call from core1.
void flash_lockout_victim_init(void);

// Call from core1 only, immediately before a run of
// flash_range_erase()/flash_range_program() calls. Blocks until core0 is
// confirmed parked out of flash (normally microseconds) or timeout_ms
// elapses. Returns false on timeout -- the caller MUST NOT touch flash in
// that case, core0 may still be executing from it.
bool flash_lockout_start(uint32_t timeout_ms);

// Call from core1 only, right after the last flash_range_erase/program
// call of this run -- wakes core0 and restores core1's interrupts. Only
// valid after a flash_lockout_start() that returned true.
void flash_lockout_end(void);

#endif
