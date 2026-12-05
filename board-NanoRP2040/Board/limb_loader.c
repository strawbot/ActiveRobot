// Board/limb_loader.c — binds Robot/io/stm_loader/node_loader to the PIO limb UART and to the node
// images made by Robot/io/stm_loader/gen_node_image.py (Board/node_image.h, not committed).
//
// The loader's two stages need different UART formats: the ROM loader speaks 8E1 at a slow baud with
// the receiver unused (blind, paced writes); the RAM mini-loader then speaks the bus's own 8N1, with
// every received byte handed to the loader instead of limb_bus. loader_begin / loader_end switch the
// selected bus between the two; node_loader sets the rx hook itself for stage 2.

#include "limb_loader.h"
#include "limb_pio_uart.h"

#if LIMB_PIO_BUSES > 0

#include "tea.h"
#include "cli.h"
#include "printers.h"
#include "node_loader.h"

#if __has_include("node_image.h")
#include "node_image.h" // node_stub[], node_app[], node_ram[] (+ _len); not committed
static const node_loader_image_t image = {
    .stub = node_stub, .stub_len = node_stub_len,
    .app = node_app, .app_len = node_app_len,
    .ram = node_ram, .ram_len = node_ram_len,
};
#define HAVE_NODE_IMAGE 1
#endif

// 19200 is where the STM32 ROM loader's autobaud still syncs over the analog bus: every low pulse
// arrives about 2-5 us short, and the 0x7F detection fails from 50 kbaud up.
#ifndef LIMB_LOADER_BAUD
#define LIMB_LOADER_BAUD 19200U
#endif

static unsigned g_bus;
static uint32_t g_loader_baud = LIMB_LOADER_BAUD;
static uint32_t g_bus_baud = LIMB_UART_BAUD; // stage 2 and afterwards; the RAM mini-loader image must be built for the same rate

static bool loader_begin(void) {
    if (limb_pio_uart_busy(g_bus)) { return false; }
    limb_pio_uart_set_format(g_bus, g_loader_baud, true);
    return true;
}

static void loader_end(void) {
    limb_pio_uart_set_format(g_bus, g_bus_baud, false);
}

static void loader_set_baud(uint32_t baud) { g_loader_baud = baud; }

static void loader_send(const uint8_t *buf, size_t len) { limb_pio_uart_send(g_bus, buf, len); }

static void loader_set_rx_hook(void (*hook)(uint8_t)) { limb_pio_uart_set_rx_hook(g_bus, hook); }

static node_loader_hw_t hw = {
    .loader_begin = loader_begin,
    .loader_end = loader_end,
    .loader_set_baud = loader_set_baud,
    .send = loader_send,
    .set_rx_hook = loader_set_rx_hook,
};

void limb_loader_init(void) {
    hw.tx_complete = limb_pio_uart_tx_event(g_bus);
    node_loader_bind_hw(&hw);
#ifdef HAVE_NODE_IMAGE
    node_loader_bind_image(&image);
#endif
}

// ldr-bus-baud ( n -- ): bench. The rate the bus is left at after stage 1, i.e. stage 2's rate. The RAM mini-loader
// (board-NucleoG431/ramload, make STUB_BAUD=n) has its rate compiled in: it must match.
void limb_loader_cli_bus_baud(void) {
    uint32_t b = (uint32_t)ret();
    if (b < 1000U || b > 2000000U) { print("ldr-bus-baud: 1000..2000000\n"); return; }
    g_bus_baud = b;
}

void limb_loader_cli_bus(void) {
    unsigned n = (unsigned)ret();
    if (limb_pio_uart_bus(n) == NULL) { print("ldr-bus: no such bus\n"); return; }
    if (limb_pio_uart_busy(g_bus)) { print("ldr-bus: busy\n"); return; }
    g_bus = n;
    hw.tx_complete = limb_pio_uart_tx_event(g_bus);
}

#else // no limb buses in this build: the ldr words resolve and report that no loader UART is bound

void limb_loader_init(void) {}
void limb_loader_cli_bus(void) { (void)ret(); }
void limb_loader_cli_bus_baud(void) { (void)ret(); }

#endif
