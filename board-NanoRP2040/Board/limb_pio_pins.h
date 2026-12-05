// Board/limb_pio_pins.h — GPIO pin pairs for the limb buses (UART_IO, TRANSMIT_IN), one X() per bus.
//
// PLACEHOLDER MAP. The Strawbot controller PCB is not laid out yet, so these are free GPIOs on the
// Nano RP2040 Connect chosen for bench work (D-pin in the comment). Override the whole table from
// platformio.ini with -DLIMB_PIO_PIN_TABLE='X(a,b) X(c,d) ...' once the PCB fixes the real pins.
// Any two distinct GPIOs per bus work (the PIO side-sets one and drives/reads the other); they do
// not have to be adjacent. Avoid GPIO22/23 (PDM mic), 24 (IMU IRQ), 2 (NINA boot strap).
//
#ifndef BOARD_LIMB_PIO_PINS_H
#define BOARD_LIMB_PIO_PINS_H

//        bus   UART_IO        TRANSMIT_IN
#ifndef LIMB_PIO_PIN_TABLE
#define LIMB_PIO_PIN_TABLE \
    X(15, 16) /* 0: D3,  D4  */ \
    X(17, 18) /* 1: D5,  D6  */ \
    X(19, 20) /* 2: D7,  D8  */ \
    X(21, 25) /* 3: D9,  D2  */ \
    X(5,  7)  /* 4: D10, D11 */ \
    X(4,  1)  /* 5: D12, D0  */
#endif

#endif // BOARD_LIMB_PIO_PINS_H
