#ifndef USB_INIT_H
#define USB_INIT_H

// Call once from main() after init_tea() and the heartbeat/delta-alarm setup
// in init_clocks(). Initialises TinyUSB (device mode, CDC only this pass —
// see Board/tusb_config.h) and registers usb_action in the tea.c queue.
void usb_transport_init(void);

#endif // USB_INIT_H
