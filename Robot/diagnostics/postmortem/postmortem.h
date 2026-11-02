// postmortem.h — a small black-box recorder for hangs that leave no trace
//
// Part of the Robot/ shared layer.  When a board stops dead (no LED, no
// console) and has to be reset by hand, this answers "what was it doing and
// when did it stop" afterwards.  The record lives in storage that survives a
// reset; the board supplies that storage through postmortem_bind_hw().
//
// What it keeps (all updated while the board is healthy, at almost no cost):
//
//   * a thread-level beat: an after() action, once a second, that bumps a counter
//   * an interrupt-level beat, once a second, which copies that counter and
//     notes when it last changed
//
// If the interrupt beat stops, the whole system stopped (interrupts masked, a
// fault, a spin in an interrupt).  If it keeps going but the main-loop counter
// stands still, an action is stuck with interrupts enabled.  The time of the
// last beat says when.
//
// And one thing it keeps when it can: postmortem_failure() records why
// BLACK_HOLE()/system_failure() was reached (the reason code, the caller, the
// interrupt number it ran in and the action that was running).
//
// Usage:
//   postmortem_bind_hw(&ops);   // board storage, before init
//   postmortem_init();          // after init_tea(): saves the previous run's
//                               // record, starts a fresh one and the thread beat
//   postmortem_isr_beat();      // from an interrupt-level action, ~1 s
//   show_postmortem();          // CLI word: print the previous record

#ifndef ROBOT_DIAGNOSTICS_POSTMORTEM_H
#define ROBOT_DIAGNOSTICS_POSTMORTEM_H

#include <stdint.h>
#include "ttypes.h"

#define POSTMORTEM_WORDS 10   // 32-bit words of reset-surviving storage the board provides

typedef struct {
    uint32_t (*load) (unsigned word);                 // read word 0..POSTMORTEM_WORDS-1
    void     (*store)(unsigned word, uint32_t value);
    uint32_t (*reset_flags)(void);                    // why the CPU last reset (raw, board-defined); NULL if unknown
} postmortem_hw_t;

void postmortem_bind_hw(const postmortem_hw_t *ops);
void postmortem_init(void);
void postmortem_isr_beat(void);

// For system_failure(): record why, and where it was called from.  `ipsr` is
// the interrupt number being served (0 = thread level).  Safe in any context.
void postmortem_failure(Long reason, uint32_t caller, uint32_t ipsr);

void show_postmortem(void);

#endif
