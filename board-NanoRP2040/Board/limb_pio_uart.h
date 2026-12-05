// Board/limb_pio_uart.h — RP2040 PIO half-duplex UART for Robot/io/limb_bus (Strawbot controller).
//
// One PIO state machine per limb bus. Each bus has two GPIOs (see limb_pio_pins.h):
//   UART_IO     — the single bidirectional data line (non-inverted: idle high, start bit low)
//   TRANSMIT_IN — direction: high = the micro drives UART_IO, low = UART_IO is an input
// The state machine owns both pins: TRANSMIT_IN is its side-set, UART_IO its out/set/in/jmp pin.
// Transmit is DMA from the caller's buffer; receive is interrupt-fed into a ring that a later()
// action drains into limb_bus_feed_rx(). No bus is claimed unless LIMB_PIO_BUSES > 0, so the RC-car
// build pays no RAM and no PIO state machines for any of this.

#ifndef BOARD_LIMB_PIO_UART_H
#define BOARD_LIMB_PIO_UART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "limb_bus.h"

#ifndef LIMB_PIO_BUSES
#define LIMB_PIO_BUSES 0 // number of limb buses this build drives (0 = none; Strawbot: 4 or 6)
#endif

#ifndef LIMB_UART_BAUD
#define LIMB_UART_BAUD 100000U // bus baud, 8N1 (100000 behind the analog stage; direct wire has run at 1 Mbaud)
#endif

// Claim a state machine, a DMA channel and the two pins for every bus in limb_pio_pins.h, register
// each with limb_bus (so limb-bus/limb-ping select it) and start it receiving. Call once from main.
void limb_pio_uart_init(void);

// Bus n (0 .. LIMB_PIO_BUSES-1), or NULL if there is no such bus.
limb_bus_t *limb_pio_uart_bus(unsigned n);

// Frame format for bus n: baud, and 8E1 (even parity, the STM32 ROM loader's format) or 8N1.
// Restarts the bus's state machine (anything in flight is lost). The receiver is ignored in 8E1.
void limb_pio_uart_set_format(unsigned n, uint32_t baud, bool even_parity);

// Raw receive hook for bus n (called from an action, not an interrupt) instead of limb_bus;
// NULL restores limb_bus. For the RAM-loader session.
void limb_pio_uart_set_rx_hook(unsigned n, void (*hook)(uint8_t));

// Queue a frame on bus n directly (what limb_bus's send hook does), for the node loader, which sends
// bytes that are not limb_bus frames. The buffer is copied when the frame starts: it must stay valid until
// then (at most until the frame ahead of it has left the wire).
void limb_pio_uart_send(unsigned n, const uint8_t *buf, size_t len);

// True while bus n has a frame on the wire or queued behind it.
bool limb_pio_uart_busy(unsigned n);

// Bus n's current baud (0 if there is no such bus).
uint32_t limb_pio_uart_baud(unsigned n);

// Event bus n fires (later()) once per frame that has left the wire. Separate from limb_bus's own
// tx_complete_event, which the Robot sender when()s: tea.h events are single-slot, so a second user
// (the node loader) needs its own. NULL if there is no such bus.
vector *limb_pio_uart_tx_event(unsigned n);

// CLI word limb-pio-status: per-bus baud, format, byte/frame counters and the PIO's error flags.
void limb_pio_uart_cli_status(void);

// CLI word limb-pio-test: bench loopback with UART_IO of bus 0 jumpered to bus 1 (8N1 at 100k, 250k,
// 1M, both directions, back-to-back frames). Prints one PASS/FAIL line per case.
void limb_pio_uart_cli_test(void);

// CLI word limb-pio-baud ( n -- ): bench, set every bus to n baud (8N1). Pair it with the node's limb-baud.
void limb_pio_uart_cli_baud(void);

// CLI word limb-pio-tx55: bench, send eight 0x55 bytes on bus 0 (a regular edge pattern for a scope).
void limb_pio_uart_cli_tx55(void);

// CLI word limb-pio-drive ( n -- ): bench, UART_IO pad drive strength 0..3 = 2/4/8/12 mA.
void limb_pio_uart_cli_drive(void);

// CLI word limb-pio-skew ( ns -- ): bench, pre-compensate a front end whose falling edge is ns later than its rising
// one by holding rising edges back in the transmitter (0 = off). Compile-time default: LIMB_TX_SKEW_NS.
void limb_pio_uart_cli_skew(void);

#endif // BOARD_LIMB_PIO_UART_H
