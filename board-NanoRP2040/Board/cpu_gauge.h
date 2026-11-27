// cpu_gauge.h — per-core CPU usage gauge, using each Cortex-M0+ core's own
// PRIVATE SysTick (not shared via SIO -- core0 and core1 each have their
// own SysTick hardware, both mapped to the same address, so code calling
// these functions always reads/writes whichever core it's actually
// running on). See cpu_gauge.c for the free-running-counter this is built
// from, and why the two cores are instrumented at different points.

#ifndef BOARD_CPU_GAUGE_H_
#define BOARD_CPU_GAUGE_H_

#include <stdint.h>

// Configures THIS core's own SysTick as a free-running 24-bit counter and
// zeroes its gauge. Call once per core, before that core's main loop
// starts (core0 from main(), core1 from core1_entry()) -- never from
// code that might run on either core.
void cpu_gauge_init(void);

// Brackets one measured span of time -- call cpu_gauge_span_begin() right
// before it starts, then EITHER cpu_gauge_busy_end() or cpu_gauge_idle_end()
// right after it ends, depending on which this core tracks (see below).
void cpu_gauge_span_begin(void);

// core1's model: its loop (core1_entry, main.c) genuinely blocks waiting
// on the inter-core FIFO between dispatched actions, so each ACTION is
// wrapped as a busy span and accumulated directly -- anything not inside
// a span is idle (the FIFO wait) by construction.
void cpu_gauge_busy_end(void);

// core0's model: TimbreOS's run() never actually returns in steady state
// -- usb_action (Board/usb_init.c) re-adds itself to the action queue
// every time it runs, so run()'s drain loop keeps looping forever inside
// one call, and main()'s own micro_sleep()/idle point after run() is
// never reached. core0 is therefore always clocked at 100% duty; there is
// no sleep fraction to report for it. The one thing that DOES recur on
// every pass and stands in for "nothing else needed doing" is
// usb_action's tud_task() poll, so THAT is wrapped as an idle span
// instead, and reported as core0's POLL OVERHEAD, not as a duty cycle or
// "efficiency": a core that's always sleeping (nothing to do) and a core
// that's always doing real work would BOTH show 0% here, correctly --
// this number only ever says how much of core0's on-time went to
// tud_task() specifically, nothing about whether the rest was useful or
// about power. Calling the complement "efficiency" was tried and
// rejected: it can't distinguish those two cases (an always-sleeping,
// work-free core would wrongly read "100% efficient"), so this reports
// the overhead fraction directly instead of its complement.
void cpu_gauge_idle_end(void);

// Reads AND resets both cores' windows since the last call (first call:
// since cpu_gauge_init()) -- same "report the window since last call,
// then reset it" convention as pdm_mic.c's mic-level. Safe to call from
// either core; core1's counters are updated by core1 while this reads/
// resets them from whichever core calls it (usually core0, from
// show-sys) with no locking -- a rare torn read could skew one window's
// number slightly, not worth a lock for a cosmetic gauge.
//
// The two outputs are NOT the same kind of percentage. *out_core0_poll_
// overhead_pct is core0's tud_task()-poll fraction (see
// cpu_gauge_idle_end) -- low is good, but 0% doesn't mean "idle", it
// means "no polling overhead found in this window," since core0 never
// actually idles. The real lever for restructuring is here: a
// consistently high number means core0 is burning more of its always-on
// cycles on busywork than useful work (e.g. the open question of whether
// usb_action's self-requeue, hence run() never returning, could instead
// let core0 genuinely sleep when there's nothing to do -- not attempted
// here). *out_core1_duty_pct IS a true busy/idle duty cycle: core1
// genuinely WFEs between dispatched actions, so this is the
// power-relevant sense of "CPU usage" for that core -- 0% here really
// does mean "did nothing, slept the whole window."
void cpu_gauge_read(uint32_t *out_core0_poll_overhead_pct, uint32_t *out_core1_duty_pct);

#endif
