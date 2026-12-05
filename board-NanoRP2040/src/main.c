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
#include "cpu_gauge.h"
#include "nina_spi.h"
#include "flash_lockout.h"
#include "fs_hw_flash.h"
#include "pdm_mic.h"
#include "limb_pio_uart.h"
#include "limb_loader.h"

void core1_entry(void) {
    cpu_gauge_init(); // core1's own private SysTick -- see cpu_gauge.c
    while (1) {
        action_fn_t action = (action_fn_t)multicore_fifo_pop_blocking(); // idle while waiting here
        cpu_gauge_span_begin();
        action();
        cpu_gauge_busy_end();
    }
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
    // Cheap (two register writes, no delay) and first: keep the unused
    // NINA-W102 module quiet for as much of boot as possible. See
    // nina_spi.c's nina_hold_in_reset() for why this doesn't conflict with
    // nina-fw/nina-scan working later if they're ever used.
    nina_hold_in_reset();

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

    cpu_gauge_init(); // core0's own private SysTick -- see cpu_gauge.c

    multicore_launch_core1(core1_entry); // long action runner

    // Must run AFTER core1 is launched, never before: the boot ROM launch
    // handshake above (multicore.c) polls core0's RX FIFO manually for
    // core1's echoed replies. Installing/enabling this IRQ on that same
    // FIFO direction any earlier steals every echoed word before the
    // handshake's own blocking read ever sees it, hanging the board at
    // boot -- found on real hardware, not a guess (see flash_lockout.c).
    // Installs the FIFO IRQ handler that lets core1 safely park core0 out
    // of flash while writing to the file store (Board/fs_hw_flash.c).
    flash_lockout_victim_init();

    fs_hw_flash_init(); // Robot/storage/fs, upper 15M of flash -- needs flash_lockout above

    // Starts PDM mic capture (DMA/PIO) unconditionally, so DTMF tone
    // recognition and voice-command recognition (Board/pdm_dtmf.c,
    // Board/voice_cmd.c -- both "always running, no start/stop" once this
    // has run, see pdm_mic.c's pdm_process_buffer()) are listening from
    // boot, not only after a human first types a pdm-mic/dtmf/voice CLI
    // word. Every such CLI word still calls pdm_mic_init() too (it's
    // idempotent) so they keep working if this line is ever removed.
    pdm_mic_init();

    // Limb-bus PIO UARTs (one state machine per bus): a no-op unless the env defines LIMB_PIO_BUSES
    // (env:strawbot). The mic above holds one pio0 state machine; the buses take pio1 first.
    limb_pio_uart_init();
    limb_loader_init(); // binds the node loader (ldr-go, ldr2-go, ...) to the bus UART; inert without limb buses

    // Note: run() never actually returns once usb_action has run once --
    // see cpu_gauge.h for why core0's gauge is instrumented inside
    // usb_action (Board/usb_init.c) instead of wrapping this loop.
    while (1) {
        run();
        micro_sleep();   // __wfi via project_defs.h's micro_sleep() — wake on any interrupt
    }
}
