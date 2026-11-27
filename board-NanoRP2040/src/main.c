// main.c — Nano RP2040 Connect entry point.
//
// RP2040's C-runtime boot is pico-sdk's own crt0.S + runtime_init(): by the
// time main() is reached, .data/.bss are set up, every peripheral is out of
// reset, and XOSC/PLL/clk_sys/clk_usb/clk_peri are already configured (see
// Board/clocks.c's file header). That is a different split of
// responsibility than board-NanoR4/src/hal_entry.c, where the board's own
// hal_entry() does all of that by hand before TimbreOS starts — here it has
// already happened, so main() only has TimbreOS/Robot bring-up left to do.
// The sequencing below otherwise mirrors hal_entry.c's order: canary before
// any deep call chain, transport up before the first print, build banner
// and CLI banner next, then hand off to the scheduler for good.
//
// Scope for this bring-up pass (see board CLAUDE.md for what's deliberately
// not here yet): boot banner, CLI over USB CDC, and show-sys/show-time
// (Robot/diagnostics/canary + TimbreOS/clocks.c) working end to end.

#include "tea.h"
#include "cli.h"
#include "clocks.h"
#include "canary.h"
#include "usb_init.h"

#include "hardware/gpio.h"

// The RP2040 has two cores, but TimbreOS is single-core. The second core is used as a long-action runner: any action that might block the scheduler for more than a few milliseconds is sent to core 1 via multicore_fifo_push_blocking() and run there. The main core (core 0) continues to run the scheduler and handle interrupts, so the system remains responsive. This is especially important for USB, which requires timely handling of interrupts to maintain communication with the host. The core1_entry() function is the entry point for core 1, which continuously waits for actions to be pushed to it and executes them. This design allows the system to offload potentially blocking tasks to the second core, keeping the main core free for real-time operations and maintaining overall system responsiveness.
#include "pico/platform.h"
#include "multicore.h"

void core1_entry(void) {
    while (1)
        ((action_fn_t)multicore_fifo_pop_blocking())();
}

// init_cli is defined in TimbreOS/cli.c but not declared in cli.h — follow
// the convention used by every other board port.
void init_cli(void);

// Three quick LED pulses on GPIO6 (PICO_DEFAULT_LED_PIN) — a pure busy-loop
// sanity check, no TimbreOS/scheduler/interrupts involved at all, run
// before anything else. Same purpose as board-NanoR4/src/hal_entry.c's
// blink(): if this doesn't show after a reset, the firmware isn't reaching
// main() at all (boot2/vector table/runtime_init), not a scheduler bug.
static void boot_sanity_blink(void) {
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, true);
    for (int i = 0; i < 3; i++) {
        gpio_put(PICO_DEFAULT_LED_PIN, 1);
        for (volatile uint32_t w = 0; w < 400000; w++) {}
        gpio_put(PICO_DEFAULT_LED_PIN, 0);
        for (volatile uint32_t w = 0; w < 400000; w++) {}
    }
}

int main(void) {
    boot_sanity_blink();

    stack_canary_init();   // fill the stack region with 0xDEADBEEF before any deep calls

    // init_tea() calls init_clocks() internally (TimbreOS/tea.c), which
    // arms the delta-alarm IRQ, starts the heartbeat LED, and seeds the
    // software UTC clock (see Board/clocks.c) — so init_clocks() is not
    // called again here.
    init_tea();

    // USB comes up before the first print: CDC only claims the CLI's
    // output once a host opens the port (see Board/cli_transport_cdc.c),
    // so nothing is lost by printing before that happens, but usb_action
    // needs to already be in the scheduler queue pumping tud_task() so
    // enumeration can proceed as soon as a host is plugged in.
    usb_transport_init();

    print_build_banner();
    init_cli();   // prints its own banner

    multicore_launch_core1(core1_entry); // long action runner

    while (1) {
        run();
        micro_sleep();   // __wfi via project_defs.h's micro_sleep() — wake on any interrupt
    }
}
