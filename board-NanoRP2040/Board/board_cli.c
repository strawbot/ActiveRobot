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

    print("\nstack:   ");
    stack_render(stack_check());
    printCr();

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
