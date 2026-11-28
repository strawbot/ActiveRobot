// usb_init.c — TinyUSB task pump for Nano RP2040 Connect
//
// Hardware: RP2040's own USB device peripheral (USBCTRL), driven by this
// repo's vendored tinyusb/ (same tree board-NanoR4 uses), via its
// portable/raspberrypi/rp2040 device driver. dcd_init() (called from
// tud_init()) registers the USBCTRL_IRQ handler itself (hardware_irq's
// shared-IRQ support) — unlike RA4M1, there is no board-side vector table
// entry to wire by hand.
//
// Unlike board-NanoR4, there is no bootloader-handoff USB quirk to work
// around: entering/leaving the RP2040 ROM UF2 bootloader is a full chip
// reset either way, not a live hand-off with the peripheral still attached.
//
// TEA integration (same pattern as every other TinyUSB board in this repo):
// usb_action self-reschedules via later(usb_action) so tud_task() is
// serviced on every scheduler pass without blocking.
// Ideally, tud_task would only be scheduled when there is USB activity,
// but the RP2040's USB peripheral does not provide a way to query whether 
// there is pending activity; to be confirmed

#include "tea.h"
#include "tusb.h"
#include "usb_init.h"
#include "cpu_gauge.h"

// usb_action's self-requeue (below) means run() never actually returns to
// main()'s own idle point in steady state -- tud_task() here, polled every
// single pass with nothing else necessarily pending, IS core0's recurring
// idle point instead. See cpu_gauge.h for why core0 and core1 are
// instrumented differently.
static void usb_action(void) {
    cpu_gauge_span_begin();
    tud_task();
    cpu_gauge_idle_end();
    later(usb_action);
}

// Board-agnostic CDC transport bridge (Board/cli_transport_cdc.c) --
// forward-declared here, same as every other file that later()s them,
// rather than via a shared header (see that file's own comment on why
// they're non-static). Named here too so they show up as readable names
// rather than raw addresses in mstats, same as usb_action below.
void cdc_rx_action(void);
void cdc_emit_action(void);

void usb_transport_init(void) {
    tusb_init();
    later(usb_action);
    namedAction(usb_action);
    namedAction(cdc_rx_action);
    namedAction(cdc_emit_action);
}
