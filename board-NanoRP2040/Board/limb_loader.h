// Board/limb_loader.h — binds Robot/io/stm_loader/node_loader (the limb-node image loader) to the
// PIO limb UART (limb_pio_uart.c) and to the generated node images (Board/node_image.h).
#ifndef BOARD_LIMB_LOADER_H
#define BOARD_LIMB_LOADER_H

// Bind the loader's UART and images. Call once from main, after limb_pio_uart_init(). Inert (the ldr
// words resolve and report no UART) in a build with no limb buses.
void limb_loader_init(void);

// CLI word ldr-bus ( n -- ): which limb bus the ldr-* words load through (default 0).
void limb_loader_cli_bus(void);

// CLI word ldr-bus-baud ( n -- ): bench, stage 2's rate (the bus is left at it after stage 1). The RAM mini-loader
// image must be built for the same rate (board-NucleoG431/ramload: make STUB_BAUD=n).
void limb_loader_cli_bus_baud(void);

#endif // BOARD_LIMB_LOADER_H
