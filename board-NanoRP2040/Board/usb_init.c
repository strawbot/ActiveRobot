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

#include "tea.h"
#include "tusb.h"
#include "usb_init.h"

static void usb_action(void) {
    tud_task();
    later(usb_action);
}

void usb_transport_init(void) {
    tusb_init();
    later(usb_action);
    namedAction(usb_action);
}
