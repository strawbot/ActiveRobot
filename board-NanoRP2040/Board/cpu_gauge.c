// cpu_gauge.c — see cpu_gauge.h for the public API and why core0/core1 are
// instrumented at different points (run() never returning on core0 vs.
// core1's loop genuinely blocking between actions).
//
// Each RP2040 core has its own private Cortex-M0+ SysTick peripheral,
// mapped to the same address on both -- so SysTick_Config() and the
// SysTick register reads below always act on whichever core is currently
// executing, with no core-number plumbing needed there. What DOES need a
// core number is the gauge storage itself (one shared RAM array both
// cores write into), and sio_hw->cpuid (SIO, not SysTick) is the
// RP2040-specific "which core am I" register pico-sdk itself uses for
// this -- see multicore.c's file header for the other place this project
// already reads core-private vs. shared state near a core boundary.
//
// SysTick_Config(ticks) (CMSIS, core_cm0plus.h) sets LOAD=ticks-1,
// CLKSOURCE=processor clock, TICKINT+ENABLE on, VAL=0 (which leaves the
// counter running from LOAD on its next decrement, not from 0 -- it's a
// down-counter). GAUGE_RELOAD_TICKS = 0x1000000 (2^24) gives the full
// 24-bit range SysTick's LOAD register has room for, wrapping (and firing
// isr_systick) roughly every 134ms at a 125MHz clk_sys.
//
// isr_systick overrides the weak default in pico_crt0/crt0.S by exact
// symbol name -- see that file's decl_isr_bkpt macro. Deliberately named
// that way rather than relying on cmsis/rename_exceptions.h's
// isr_systick->SysTick_Handler #define being pulled in by whatever
// happens to be included first.
//
// gauge_now_ticks() combines the ISR-maintained wrap count with the live
// SysTick->VAL -- correct only when called on the core whose slot it's
// reading (VAL is always THIS core's own register, wraps can be either
// core's). Same-core use (cpu_gauge_span_begin/busy_end/idle_end, always
// self) is exact. cpu_gauge_read's cross-core case -- core0 reading
// core1's window -- can't combine core0's VAL with core1's wraps, so it
// falls back to wraps alone there (gauge_elapsed_coarse): +/- one 134ms
// period on the window boundary, negligible against a window of seconds.

#include "cpu_gauge.h"
#include "RP2040.h"
#include "hardware/structs/sio.h"

#define GAUGE_RELOAD_TICKS 0x1000000u // 2^24, SysTick's full 24-bit range

typedef struct {
    volatile uint64_t wraps;
    volatile uint64_t busy_ticks; // core1's model
    volatile uint64_t idle_ticks; // core0's model
    uint64_t window_start_ticks;
    uint64_t span_start_ticks;
} gauge_core_t;

static gauge_core_t gauge[2];

void isr_systick(void) {
    gauge[sio_hw->cpuid].wraps++;
}

static uint64_t gauge_now_ticks(int core) {
    uint32_t val = SysTick->VAL; // this core's own down-counter, 0..GAUGE_RELOAD_TICKS-1
    uint64_t wraps = gauge[core].wraps;
    return wraps * (uint64_t)GAUGE_RELOAD_TICKS + (GAUGE_RELOAD_TICKS - 1 - val);
}

// Coarse (134ms-granular) elapsed count, safe to read for ANY core from
// ANY core -- only touches that core's own ISR-maintained wrap count, no
// VAL involved. Used for the cross-core half of cpu_gauge_read.
static uint64_t gauge_elapsed_coarse(int core) {
    return gauge[core].wraps * (uint64_t)GAUGE_RELOAD_TICKS;
}

void cpu_gauge_init(void) {
    int core = (int)sio_hw->cpuid;
    gauge[core].wraps = 0;
    gauge[core].busy_ticks = 0;
    gauge[core].idle_ticks = 0;
    gauge[core].window_start_ticks = 0;
    SysTick_Config(GAUGE_RELOAD_TICKS);
}

void cpu_gauge_span_begin(void) {
    int core = (int)sio_hw->cpuid;
    gauge[core].span_start_ticks = gauge_now_ticks(core);
}

void cpu_gauge_busy_end(void) {
    int core = (int)sio_hw->cpuid;
    gauge[core].busy_ticks += gauge_now_ticks(core) - gauge[core].span_start_ticks;
}

void cpu_gauge_idle_end(void) {
    int core = (int)sio_hw->cpuid;
    gauge[core].idle_ticks += gauge_now_ticks(core) - gauge[core].span_start_ticks;
}

void cpu_gauge_read(uint32_t *out_core0_poll_overhead_pct, uint32_t *out_core1_duty_pct) {
    // core0: self-read, exact. Reported directly as the idle (tud_task
    // poll) fraction, not its complement -- see cpu_gauge.h for why
    // "efficiency" (the complement) is the wrong frame: it can't tell a
    // core that's always sleeping (genuinely nothing to do, 0% overhead
    // AND 0% real work) apart from one that's always doing real work (0%
    // overhead, 100% real work) -- both would read as "0% overhead" here,
    // correctly, with no implied claim about which one it is.
    uint64_t now0 = gauge_now_ticks(0);
    uint64_t elapsed0 = now0 - gauge[0].window_start_ticks;
    uint64_t idle0 = gauge[0].idle_ticks;
    *out_core0_poll_overhead_pct = (elapsed0 == 0) ? 0 : (uint32_t)(((idle0 > elapsed0 ? elapsed0 : idle0) * 100u) / elapsed0);
    gauge[0].idle_ticks = 0;
    gauge[0].window_start_ticks = now0;

    // core1: cross-core read, coarse elapsed (see file header). busy is
    // accumulated directly (busy-tracked model).
    uint64_t now1 = gauge_elapsed_coarse(1);
    uint64_t elapsed1 = now1 - gauge[1].window_start_ticks;
    uint64_t busy1 = gauge[1].busy_ticks;
    *out_core1_duty_pct = (elapsed1 == 0) ? 0 : (uint32_t)(((busy1 > elapsed1 ? elapsed1 : busy1) * 100u) / elapsed1);
    gauge[1].busy_ticks = 0;
    gauge[1].window_start_ticks = now1;
}
