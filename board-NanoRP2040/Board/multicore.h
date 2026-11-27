// multicore.h — minimal core1 launch + inter-core FIFO, hand-written for
// this board rather than vendoring pico-sdk's pico_multicore module.
//
// The full SDK module (fetched and read in full before writing this)
// needs pico_sync (mutex, for its lockout/flash-safety feature),
// pico_time, pico_runtime_init, and a linker-script-defined .stack1
// section -- none of which this board has vendored, and none of which
// our actual use case (launch core1 once at boot, run cooperative
// actions pushed over the FIFO) needs yet. This keeps only what the
// RP2040 boot ROM's own core1 launch handshake requires -- that
// handshake itself is fixed in silicon, not something any amount of
// simplifying can skip -- plus the bare FIFO push/pop primitives.
//
// Deliberately NOT included (yet): multicore_reset_core1 (core1 is only
// ever launched once, at boot), the lockout/doorbell API (not needed
// until something writes to flash while core1 might be executing from
// it -- when that's real, build it properly against pico_sync rather
// than improvising, using pico_flash's flash_safe_execute as the model,
// since getting flash-write-while-executing-from-flash safety wrong can
// corrupt the firmware itself), and the timeout variants of push/pop
// (only the blocking forms are used so far).

#ifndef BOARD_MULTICORE_H_
#define BOARD_MULTICORE_H_

#include <stdint.h>

// What's pushed over the FIFO between cores: a plain action to call with
// no arguments, same shape as TimbreOS's own `vector` (TimbreOS/ttypes.h)
// -- named separately here since this header doesn't otherwise depend on
// TimbreOS at all, and the two concepts (a cooperative-scheduler action
// vs. a cross-core dispatch target) are related but not identical.
typedef void (*action_fn_t)(void);

// Launches core1 at `entry` (takes no arguments, never returns) using a
// statically-allocated stack (see multicore.c's CORE1_STACK_WORDS) --
// no linker-script support needed, unlike pico-sdk's own
// multicore_launch_core1(). Call once, from core0, after clocks/
// interrupts are set up. Undefined if called more than once.
void multicore_launch_core1(void (*entry)(void));

// Blocking push/pop on the inter-core SIO FIFOs -- two separate,
// one-directional, 32-bit-wide, 8-entry-deep hardware FIFOs (core0->
// core1 and core1->core0; see hardware/structs/sio.h). Each core calls
// push to send to the *other* core, and pop to receive from it.
void multicore_fifo_push_blocking(uint32_t data);
uint32_t multicore_fifo_pop_blocking(void);

#endif
