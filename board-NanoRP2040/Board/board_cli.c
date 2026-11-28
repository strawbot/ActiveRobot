// board_cli.c — Nano RP2040 Connect CLI command backends.
//
// show_sys is this board's "show-time"/"show-canary" equivalent the task
// asked for: build banner, live clk_sys/clk_usb, uptime (print_uptime(),
// board-agnostic, TimbreOS/clocks.c), and the stack canary
// (stack_render(stack_check()), Robot/diagnostics/canary) all in one place,
// same as every other board's show-sys.

#include <stdbool.h>
#include <stdint.h>

#include "tea.h"
#include "cli.h"
#include "printers.h"
#include "byteq.h"
#include "timeout.h"
#include "clocks.h"
#include "project_defs.h"
#include "board_cli.h"
#include "canary.h"
#include "cpu_gauge.h"
#include "multicore.h"

#include "hardware/clocks.h"
#include "RP2040.h"
#include "pico/bootrom.h"

void show_sys(void) {
    print(CLI_TITLE);
    print_build_banner(); printCr();

    print("clk_sys: "); printDec(clock_get_hz(clk_sys) / 1000000u); print(" MHz"); printCr();
    print("clk_usb: "); printDec(clock_get_hz(clk_usb) / 1000000u); print(" MHz"); printCr();
    print("clk_peri:"); printDec(clock_get_hz(clk_peri) / 1000000u); print(" MHz"); printCr();
    print("uptime:  "); print_uptime(); printCr();
    show_timer();

    // Per-core gauge since the last show-sys call (see cpu_gauge.h) -- the
    // two numbers are NOT the same kind of percentage. core0 never
    // reaches micro_sleep() in steady state (usb_action's self-requeue
    // keeps run() from ever returning), so it is always clocked at 100%
    // duty with no sleep fraction to report; core0_poll_overhead_pct is
    // just its tud_task()-polling fraction, not an "efficiency" (that
    // framing was tried and rejected -- see cpu_gauge.h for why it's
    // wrong). core1 genuinely WFEs between dispatched actions, so
    // core1_duty_pct IS a true busy/idle duty cycle, the power-relevant
    // sense of "CPU usage."
    uint32_t core0_poll_overhead_pct, core1_duty_pct;
    cpu_gauge_read(&core0_poll_overhead_pct, &core1_duty_pct);
    printCr();
    print("cpu:     core0 ALWAYS ON (no sleep), poll overhead="); printDec(core0_poll_overhead_pct); print("%");
    printCr();
    print("         core1 duty="); printDec(core1_duty_pct); print("% (sleeps the rest)");
    printCr();

    print("\nstack:   ");
    stack_render(stack_check());
    printCr();
    print("core1 stack hwm: "); printDec(multicore_core1_stack_hwm_bytes());
    print(" B"); printCr();

    // No postmortem record on this board yet (see board CLAUDE.md), but
    // the watchdog's own scratch register still tells us this much for
    // free: whether the last reset was it firing (Board/clocks.c's
    // pat_dog()/watchdog_enable()) rather than a power cycle or manual
    // reset/update/reboot.
    print("reset:   ");
    print(watchdog_caused_last_reset() ? "watchdog" : "normal");
    printCr();
}

void do_reboot(void) {
    print("rebooting..."); printCr();
    NVIC_SystemReset();
}

// Pumps the scheduler until emitq (and so the CDC TX FIFO behind it) is
// empty, or 200ms pass. output() (mocks.c) only waits for *room* to push
// more (fullbq, the printers.h backpressure contract) — not what "flush
// everything out before resetting" needs, so this is its own small loop.
static void drain_before_reset(void) {
    Timeout box;
    setTimeout(msec(200), &box);
    while (qbq(emitq) && !checkTimeout(&box)) action_slice();
}

// `update` — this board's system-updater word (see Robot-wide convention:
// every board binds the same `update` CLI word to whatever its own
// hardware actually does — DFU entry, UF2 bootloader, etc). On RP2040
// that's a full reset into the on-chip boot ROM's UF2/mass-storage
// bootloader (reset_usb_boot(), pico/bootrom.h) — there is no USB DFU
// Runtime interface on this board at all.
void uf2_cli(void) {
    print("entering update mode (UF2 bootloader)..."); printCr();
    drain_before_reset();
    reset_usb_boot(0, 0);   // noreturn
}

// ── word filter ───────────────────────────────────────────────────────────
bool visible_word(char *s) { (void)s; return true; }
