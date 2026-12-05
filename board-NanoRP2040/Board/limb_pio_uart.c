// Board/limb_pio_uart.c — RP2040 PIO half-duplex UART for Robot/io/limb_bus. See limb_pio_uart.h.
//
// One state machine per bus runs ONE program that is both the receiver and the transmitter, so the
// turnaround between "my frame has left" and "listening for the reply" costs no CPU latency:
//
//   idle:  TRANSMIT_IN low, UART_IO an input. Poll 3 instructions in a loop: TX FIFO non-empty ->
//          transmit; UART_IO low (a start bit) -> receive one byte.
//   rx:    16 PIO cycles per bit (clock = 16 x baud). A start bit is seen 0-2 cycles after its edge, so
//          the first data bit is sampled 23-25 cycles after it (target 24 = 1.5 bits). The stop bit
//          is checked; a good byte is pushed (right-shifted, so it lands in bits 31:24); a bad one
//          sets sticky PIO flag 4+sm and waits for the line to go idle.
//   tx:    TRANSMIT_IN high and UART_IO driven (it already holds high, so the line does not move),
//          then per byte: start bit, then the OSR's bits LSB first. The OSR word is built by the CPU:
//          8 data bits + stop (8N1, 9 bits) or 8 data + parity + stop (8E1, 10 bits). While the TX FIFO
//          has more it carries on without leaving TX; when it is empty it releases UART_IO, drops
//          TRANSMIT_IN and raises PIO flag `sm` -- the "frame has left the wire" event.
//          Pre-emphasis: the analog front end delays a falling bus edge by about 1.4 us more than a
//          rising one, which shortens every low pulse. Each bit slot is 16 cycles, and a rising edge
//          (previous bit 0, this bit 1) is held back `adv` cycles inside its slot, so relative to the
//          rises the falls are `adv` cycles early. `adv` (0..11) is rewritten in the loaded program
//          from LIMB_TX_SKEW_NS and the baud (tx_adv_apply); 0 = plain UART timing.
//
// Pin use of the one state machine: TRANSMIT_IN is its side-set; UART_IO is its out, set, in and jmp
// pin. Transmit data comes from DMA as 16-bit words (see tx_start), receive is drained by the PIO
// interrupt into a ring that one later() action hands to limb_bus_feed_rx().
//
// Half-duplex means the receiver is off while transmitting, so a bus never hears its own frames.
// Idle (and the stop bit) leave UART_IO high, which keeps limb power latched on per the front end;
// this driver never drives the line low except as data.

#include "limb_pio_uart.h"

#if LIMB_PIO_BUSES > 0

#include <stddef.h>

#include "tea.h"
#include "printers.h"
#include "cli.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/clocks.h"
#include "limb_pio_pins.h"

#define RX_RING 256U // per bus; power of two. Replies are tiny, a drain empties it every action.
#define EXP_MAX LIMB_MAINT_FRAME_MAX // the largest frame (limb maintenance chunk); the OSR words it expands to are per bus

#ifndef LIMB_TX_SKEW_NS
#define LIMB_TX_SKEW_NS 0U // how much later than a rise the front end shows a fall, ns; 0 = no pre-emphasis (see tx_adv_apply)
#endif

#define PIO_CLK_PER_BIT 16U
#define TX_ADV_MAX 11U // the most a 16-cycle slot can hold a rising edge back (see the program)

typedef struct {
    limb_bus_t bus;
    limb_bus_hw_t hw;
    PIO pio;
    uint sm;
    uint io, dir;
    int dma;
    uint32_t baud;
    bool even;                 // 8E1 (9-bit OSR words) instead of 8N1
    volatile bool busy;        // a frame is on the wire (DMA running or draining the FIFO)
    const uint8_t *pend;       // a second frame, queued behind the one in flight
    size_t pend_len;
    void (*rx_hook)(uint8_t);
    Event tx_event;            // fires once per frame that has left the wire (the node loader's, apart from the bus's own credit event)
    volatile uint16_t rx_in, rx_out;
    uint8_t rx[RX_RING];
    uint16_t exp[EXP_MAX];     // the frame being sent, as OSR words (data + parity + stop)
    uint32_t rx_total, rx_drop, tx_frames, tx_drop;
    bool up;
} lb_t;

static lb_t g[LIMB_PIO_BUSES];
static uint32_t g_skew_ns = LIMB_TX_SKEW_NS;
static unsigned g_adv; // rising-edge hold-back in PIO cycles, as last applied
static int g_off[2] = { -1, -1 }; // program offset per PIO block, once loaded
static volatile bool g_drain_queued;

#define PROG_LEN 29U
#define RX_WRAP_TOP 11U
#define TX_START 12U
#define TX_HOLD 17U // the three instructions tx_adv_apply rewrites: TX_HOLD (jmp), TX_HOLD+3 (nop), TX_HOLD+4 (mov pins,y)

static void drain(void);

// ── the program ──────────────────────────────────────────────────────────────────────────────────
static int load_program(PIO pio) {
    int idx = pio == pio0 ? 0 : 1;
    if (g_off[idx] >= 0) { return g_off[idx]; }
#define SS(v) pio_encode_sideset(1, (v))
#define DL(n) pio_encode_delay(n)
    uint16_t ins[PROG_LEN] = {
        /* 0  idle    */ (uint16_t)(pio_encode_mov(pio_y, pio_status) | SS(0)),         // y = all ones if TX FIFO empty
        /* 1          */ (uint16_t)(pio_encode_jmp_not_y(TX_START) | SS(0)),            // FIFO has data: transmit
        /* 2          */ (uint16_t)(pio_encode_jmp_pin(0) | SS(0)),                     // line high: keep polling
        /* 3  rx      */ (uint16_t)(pio_encode_set(pio_x, 7) | DL(15) | SS(0)),         // start bit seen; to mid bit 0 (with the nop)
        /* 4          */ (uint16_t)(pio_encode_nop() | DL(5) | SS(0)),
        /* 5  rx_bit  */ (uint16_t)(pio_encode_in(pio_pins, 1) | SS(0)),
        /* 6          */ (uint16_t)(pio_encode_jmp_x_dec(5) | DL(14) | SS(0)),          // 8 bits, 16 cycles each
        /* 7          */ (uint16_t)(pio_encode_jmp_pin(11) | SS(0)),                    // stop bit high?
        /* 8          */ (uint16_t)(pio_encode_irq_set(true, 4) | SS(0)),               // framing error: sticky flag 4+sm
        /* 9          */ (uint16_t)(pio_encode_wait_pin(true, 0) | SS(0)),              // ... wait for idle
        /* 10         */ (uint16_t)(pio_encode_jmp(0) | SS(0)),
        /* 11 rx_good */ (uint16_t)(pio_encode_push(false, true) | SS(0)),              // wraps to 0
        /* 12 tx      */ (uint16_t)(pio_encode_set(pio_pindirs, 1) | SS(1)),            // drive UART_IO, TRANSMIT_IN high
        /* 13 tx_byte */ (uint16_t)(pio_encode_pull(false, true) | SS(1)),
        /* 14         */ (uint16_t)(pio_encode_set(pio_x, 0) | DL(1) | SS(1)),          // x = previous bit (the start bit, 0); 2 cycles
        /* 15         */ (uint16_t)(pio_encode_set(pio_pins, 0) | DL(13) | SS(1)),      // start bit: low from cycle 2 of its slot, as every edge below
        /* 16 tx_bit  */ (uint16_t)(pio_encode_out(pio_y, 1) | SS(1)),                  // y = this bit
        /* 17 hold    */ (uint16_t)(pio_encode_jmp(TX_HOLD + 1U) | SS(1)),              // adv=0: straight on. adv>0: jmp !x, 20 (previous bit 0: hold)
        /* 18 now     */ (uint16_t)(pio_encode_mov(pio_pins, pio_y) | DL(10) | SS(1)),  // previous bit 1: the bit appears at cycle 2
        /* 19         */ (uint16_t)(pio_encode_jmp(TX_HOLD + 5U) | SS(1)),
        /* 20 late    */ (uint16_t)(pio_encode_nop() | DL(0) | SS(1)),                  // previous bit 0: hold the line low (adv-1 more cycles)
        /* 21         */ (uint16_t)(pio_encode_mov(pio_pins, pio_y) | DL(10) | SS(1)),  // the bit appears at cycle 2+adv
        /* 22 tail    */ (uint16_t)(pio_encode_mov(pio_x, pio_y) | SS(1)),              // previous bit = this bit
        /* 23         */ (uint16_t)(pio_encode_jmp_not_osre(16) | SS(1)),               // 9 (or 10) bits per byte, 16 cycles each
        /* 24         */ (uint16_t)(pio_encode_mov(pio_y, pio_status) | SS(1)),
        /* 25         */ (uint16_t)(pio_encode_jmp_not_y(13) | SS(1)),                  // more queued: next byte
        /* 26         */ (uint16_t)(pio_encode_set(pio_pindirs, 0) | SS(0)),            // release, TRANSMIT_IN low
        /* 27         */ (uint16_t)(pio_encode_irq_set(true, 0) | SS(0)),               // flag `sm`: frame has left
        /* 28         */ (uint16_t)(pio_encode_jmp(0) | SS(0)),
    };
#undef SS
#undef DL
    struct pio_program prog = { .instructions = ins, .length = PROG_LEN, .origin = -1 };
    int off = pio_add_program(pio, &prog);
    if (off >= 0) { g_off[idx] = off; }
    return off;
}

// The rising-edge hold-back, in PIO cycles (16 per bit), for a front end whose falling edge is `skew` later
// than its rising one: round(skew x 16 x baud), at most TX_ADV_MAX (what a bit slot has room for; see the program).
// Rewrites three instructions in every loaded copy of the program. The copy is shared by all buses of a PIO
// block, so the last set_format's baud wins; the bus baud is one rate, and the loader session runs alone.
static void tx_adv_apply(uint32_t baud) {
    uint64_t cyc = ((uint64_t)g_skew_ns * PIO_CLK_PER_BIT * baud + 500000000ULL) / 1000000000ULL;
    unsigned d = cyc > TX_ADV_MAX ? TX_ADV_MAX : (unsigned)cyc;
    g_adv = d;
#define SS(v) pio_encode_sideset(1, (v))
#define DL(n) pio_encode_delay(n)
    for (int k = 0; k < 2; k++) {
        if (g_off[k] < 0) { continue; }
        PIO pio = k == 0 ? pio0 : pio1;
        uint o = (uint)g_off[k];
        unsigned kn = d > 0U ? d - 1U : 0U; // late path: nop for 1+kn cycles, then the bit after 1+(10-kn) more
        pio->instr_mem[o + TX_HOLD] = d == 0U ? (pio_encode_jmp(o + TX_HOLD + 1U) | SS(1))
                                              : (pio_encode_jmp_not_x(o + TX_HOLD + 3U) | SS(1));
        pio->instr_mem[o + TX_HOLD + 3U] = pio_encode_nop() | DL(kn) | SS(1);
        pio->instr_mem[o + TX_HOLD + 4U] = pio_encode_mov(pio_pins, pio_y) | DL(10U - kn) | SS(1);
    }
#undef SS
#undef DL
}

static void sm_setup(lb_t *p) {
    PIO pio = p->pio;
    uint sm = p->sm;
    uint off = (uint)g_off[pio == pio0 ? 0 : 1];
    pio_sm_set_enabled(pio, sm, false);
    tx_adv_apply(p->baud);
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, off, off + RX_WRAP_TOP);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, p->dir);
    sm_config_set_out_pins(&c, p->io, 1);
    sm_config_set_set_pins(&c, p->io, 1);
    sm_config_set_in_pins(&c, p->io);
    sm_config_set_jmp_pin(&c, p->io);
    sm_config_set_mov_status(&c, STATUS_TX_LESSTHAN, 1);
    sm_config_set_out_shift(&c, true, false, p->even ? 10U : 9U); // data [+ parity] + stop
    sm_config_set_in_shift(&c, true, false, 8);
    sm_config_set_clkdiv(&c, (float)clock_get_hz(clk_sys) / (float)(PIO_CLK_PER_BIT * p->baud));
    pio_sm_init(pio, sm, off, &c);
    // 8E1 is the ROM loader's format and its replies are not read. The node's loader idles PA9 high,
    // which turns the node's sink on and holds UART_IO LOW at idle: to the receiver that is a start bit
    // forever, a framing error, then a wait-for-high that never ends, and the transmit poll never runs.
    // So in 8E1 the PIO's view of the pin is forced high and the receiver never starts.
    gpio_set_inover(p->io, p->even ? GPIO_OVERRIDE_HIGH : GPIO_OVERRIDE_NORMAL);
    pio_sm_set_consecutive_pindirs(pio, sm, p->io, 1, false);
    pio_sm_set_consecutive_pindirs(pio, sm, p->dir, 1, true);
    pio_sm_exec(pio, sm, pio_encode_set(pio_pins, 1)); // UART_IO's output latch high, for when it is driven
    pio_sm_set_pins_with_mask(pio, sm, 0, 1u << p->dir); // TRANSMIT_IN low
    pio->irq = (1u << sm) | (1u << (4U + sm)); // clear this SM's flags
    pio->fdebug = 1u << sm; // clear its RXSTALL
    pio_sm_set_enabled(pio, sm, true);
}

// ── transmit ────────────────────────────────────────────────────────────────────────────────────
static void tx_start(lb_t *p, const uint8_t *buf, size_t len) {
    dma_channel_config c = dma_channel_get_default_config((uint)p->dma);
    channel_config_set_write_increment(&c, false);
    channel_config_set_read_increment(&c, true);
    channel_config_set_dreq(&c, pio_get_dreq(p->pio, p->sm, true));
    channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
    if (len > EXP_MAX) { len = EXP_MAX; p->tx_drop++; }
    for (size_t i = 0; i < len; i++) { // one OSR word per byte: the PIO sends start, then these bits, LSB first
        uint8_t d = buf[i];
        if (p->even) {
            uint8_t par = d;
            par ^= (uint8_t)(par >> 4);
            par ^= (uint8_t)(par >> 2);
            par ^= (uint8_t)(par >> 1);
            p->exp[i] = (uint16_t)(d | ((par & 1U) << 8) | (1U << 9)); // even parity: the bit that makes the ones even; stop
        } else {
            p->exp[i] = (uint16_t)(d | (1U << 8)); // stop
        }
    }
    p->tx_frames++;
    dma_channel_configure((uint)p->dma, &c, &p->pio->txf[p->sm], p->exp, (uint)len, true);
}

static void bus_send(lb_t *p, const uint8_t *buf, size_t len) {
    bool start = false;
    safe(
        if (!p->busy) {
            p->busy = true;
            start = true;
        } else if (p->pend == NULL) {
            p->pend = buf;
            p->pend_len = len;
        } else {
            p->tx_drop++;
        }
    )
    if (start) { tx_start(p, buf, len); }
}

// One trampoline per possible bus: limb_bus_hw_t.send carries no bus argument.
#define TRAMPOLINE(n) static void send_##n(const uint8_t *b, size_t l) { if (n < LIMB_PIO_BUSES) { bus_send(&g[(n) < LIMB_PIO_BUSES ? (n) : 0], b, l); } }
TRAMPOLINE(0) TRAMPOLINE(1) TRAMPOLINE(2) TRAMPOLINE(3) TRAMPOLINE(4) TRAMPOLINE(5)
static void (*const g_sends[6])(const uint8_t *, size_t) = { send_0, send_1, send_2, send_3, send_4, send_5 };

// ── interrupts: receive drain and frame-has-left ─────────────────────────────────────────────────
static void limb_pio_service(PIO pio) {
    for (unsigned i = 0; i < LIMB_PIO_BUSES; i++) {
        lb_t *p = &g[i];
        if (!p->up || p->pio != pio) { continue; }
        uint sm = p->sm;
        bool got = false;
        while (!pio_sm_is_rx_fifo_empty(pio, sm)) {
            uint8_t b = (uint8_t)(pio->rxf[sm] >> 24);
            p->rx_total++;
            if (!p->even) { // 8E1 is the ROM loader's format: its replies are not read
                uint16_t n = (uint16_t)(p->rx_in + 1U);
                if ((uint16_t)(n - p->rx_out) > RX_RING) {
                    p->rx_drop++;
                } else {
                    p->rx[p->rx_in & (RX_RING - 1U)] = b;
                    p->rx_in = p->rx_in + 1U;
                    got = true;
                }
            }
        }
        if (got && !g_drain_queued) {
            g_drain_queued = true;
            later(drain);
        }
        if (pio_interrupt_get(pio, sm)) { // the frame has left the wire
            pio_interrupt_clear(pio, sm);
            if (p->pend != NULL) {
                const uint8_t *b = p->pend;
                size_t n = p->pend_len;
                p->pend = NULL;
                tx_start(p, b, n); // stays busy
            } else {
                p->busy = false;
            }
            later(*p->bus.tx_complete_event); // the Robot sender's TX credit (limb_bus.h)
            later(*p->tx_event);
        }
    }
}
static void pio0_isr(void) { limb_pio_service(pio0); }
static void pio1_isr(void) { limb_pio_service(pio1); }

static void drain(void) {
    g_drain_queued = false; // before the scan, so a byte landing mid-scan queues another pass
    for (unsigned i = 0; i < LIMB_PIO_BUSES; i++) {
        lb_t *p = &g[i];
        while (p->rx_out != p->rx_in) {
            uint8_t b = p->rx[p->rx_out & (RX_RING - 1U)];
            p->rx_out = p->rx_out + 1U;
            if (p->rx_hook != NULL) { p->rx_hook(b); } else { limb_bus_feed_rx(&p->bus, b); }
        }
    }
}

// ── setup ───────────────────────────────────────────────────────────────────────────────────────
static bool claim(lb_t *p) {
    PIO order[2] = { pio1, pio0 }; // pio0 keeps room for the PDM mic's state machines
    for (int k = 0; k < 2; k++) {
        int sm = pio_claim_unused_sm(order[k], false);
        if (sm >= 0 && load_program(order[k]) >= 0) {
            p->pio = order[k];
            p->sm = (uint)sm;
            return true;
        }
        if (sm >= 0) { pio_sm_unclaim(order[k], (uint)sm); }
    }
    return false;
}

void limb_pio_uart_init(void) {
    static const uint8_t pins[][2] = {
#define X(a, b) { (a), (b) },
        LIMB_PIO_PIN_TABLE
#undef X
    };
    _Static_assert(sizeof pins / sizeof pins[0] >= LIMB_PIO_BUSES, "limb_pio_pins.h has fewer pin pairs than LIMB_PIO_BUSES");
    _Static_assert(LIMB_PIO_BUSES <= 6, "limb_pio_uart.c has six send trampolines");
    for (unsigned i = 0; i < LIMB_PIO_BUSES; i++) {
        lb_t *p = &g[i];
        if (p->up) { continue; }
        p->io = pins[i][0];
        p->dir = pins[i][1];
        p->baud = LIMB_UART_BAUD;
        p->even = false;
        if (!claim(p)) {
            print("limb-pio: no free state machine for bus ");
            printDec0(i);
            printCr();
            continue;
        }
        p->dma = dma_claim_unused_channel(false);
        if (p->dma < 0) {
            pio_sm_unclaim(p->pio, p->sm);
            print("limb-pio: no free DMA channel for bus ");
            printDec0(i);
            printCr();
            continue;
        }
        sm_setup(p);
        pio_gpio_init(p->pio, p->io);
        pio_gpio_init(p->pio, p->dir);
#ifdef LIMB_PIO_PULLUP
        gpio_pull_up(p->io); // bench only: no front end on the pin
#else
        gpio_disable_pulls(p->io); // the front end's comparator output + R107 hold the idle level
#endif
        p->hw.send = g_sends[i];
        never(p->tx_event); // later() of an unset event is fatal (tea.h)
        limb_bus_init(&p->bus, &p->hw, false);
        pio_set_irq0_source_enabled(p->pio, (pio_interrupt_source_t)(pis_sm0_rx_fifo_not_empty + p->sm), true);
        pio_set_irq0_source_enabled(p->pio, (pio_interrupt_source_t)(pis_interrupt0 + p->sm), true);
        p->up = true;
    }
    if (g_off[0] >= 0) {
        irq_set_exclusive_handler(PIO0_IRQ_0, pio0_isr);
        irq_set_enabled(PIO0_IRQ_0, true);
    }
    if (g_off[1] >= 0) {
        irq_set_exclusive_handler(PIO1_IRQ_0, pio1_isr);
        irq_set_enabled(PIO1_IRQ_0, true);
    }
}

limb_bus_t *limb_pio_uart_bus(unsigned n) {
    return (n < LIMB_PIO_BUSES && g[n].up) ? &g[n].bus : NULL;
}

void limb_pio_uart_send(unsigned n, const uint8_t *buf, size_t len) {
    if (n < LIMB_PIO_BUSES && g[n].up) { bus_send(&g[n], buf, len); }
}

bool limb_pio_uart_busy(unsigned n) {
    return n < LIMB_PIO_BUSES && g[n].up && (g[n].busy || g[n].pend != NULL);
}

uint32_t limb_pio_uart_baud(unsigned n) {
    return (n < LIMB_PIO_BUSES && g[n].up) ? g[n].baud : 0U;
}

vector *limb_pio_uart_tx_event(unsigned n) {
    return n < LIMB_PIO_BUSES ? g[n].tx_event : NULL;
}

void limb_pio_uart_set_format(unsigned n, uint32_t baud, bool even_parity) {
    if (n >= LIMB_PIO_BUSES || !g[n].up || baud == 0U) { return; }
    lb_t *p = &g[n];
    safe(
        dma_channel_abort((uint)p->dma);
        p->pend = NULL;
        p->busy = false;
        p->rx_out = p->rx_in;
        p->baud = baud;
        p->even = even_parity;
        sm_setup(p);
    )
}

void limb_pio_uart_set_rx_hook(unsigned n, void (*hook)(uint8_t)) {
    if (n < LIMB_PIO_BUSES) { g[n].rx_hook = hook; }
}

void limb_pio_uart_cli_status(void) {
    for (unsigned i = 0; i < LIMB_PIO_BUSES; i++) {
        lb_t *p = &g[i];
        print("limb-pio ");
        printDec0(i);
        if (!p->up) { print(": not started"); printCr(); continue; }
        print(": GPIO io=");
        printDec0(p->io);
        print(" dir=");
        printDec0(p->dir);
        print(" pio");
        printDec0(p->pio == pio0 ? 0U : 1U);
        print(" sm");
        printDec0(p->sm);
        print(" ");
        printDec0(p->baud);
        print(p->even ? " 8E1" : " 8N1");
        print(p->busy ? " TX" : " idle");
        print(" adv=");
        printDec0(g_adv);
        print(" rx=");
        printDec0(p->rx_total);
        print(" ringdrop=");
        printDec0(p->rx_drop);
        print(" tx=");
        printDec0(p->tx_frames);
        print(" txdrop=");
        printDec0(p->tx_drop);
        print(" fifo-overrun=");
        printDec0((p->pio->fdebug >> p->sm) & 1U);
        print(" framing-err=");
        printDec0((p->pio->irq >> (4U + p->sm)) & 1U);
        printCr();
        p->pio->fdebug = 1u << p->sm; // sticky flags: report since the last status
        p->pio->irq = 1u << (4U + p->sm);
    }
}

// CLI word limb-pio-baud ( n -- ): bench. Every bus to n baud, 8N1 (restarts their state machines).
// The node must be set to the same rate (its own limb-baud word) and rebooted between rates.
void limb_pio_uart_cli_baud(void) {
    uint32_t b = (uint32_t)ret();
    if (b < 1000U || b > 2000000U) { print("limb-pio-baud: 1000..2000000\n"); return; }
    for (unsigned i = 0; i < LIMB_PIO_BUSES; i++) { limb_pio_uart_set_format(i, b, false); }
}

// CLI word limb-pio-skew ( ns -- ): bench. The front end's fall-vs-rise delay to pre-compensate, in ns (0 = off);
// takes effect at the current baud immediately. At 16 PIO cycles per bit the hold-back is 0..11 cycles.
void limb_pio_uart_cli_skew(void) {
    g_skew_ns = (uint32_t)ret();
    uint32_t baud = 0U;
    for (unsigned i = 0; i < LIMB_PIO_BUSES && baud == 0U; i++) { if (g[i].up) { baud = g[i].baud; } }
    if (baud != 0U) { tx_adv_apply(baud); }
    print("limb-pio-skew: ");
    printDec0(g_skew_ns);
    print(" ns = ");
    printDec0(g_adv);
    print(" cycles held back at ");
    printDec0(baud);
    print(" baud\n");
}

// CLI word limb-pio-drive ( n -- ): bench. UART_IO pad drive strength on every bus: 0=2 mA, 1=4 mA (reset default), 2=8 mA, 3=12 mA.
void limb_pio_uart_cli_drive(void) {
    uint32_t n = (uint32_t)ret();
    if (n > 3U) { print("limb-pio-drive: 0..3 (2/4/8/12 mA)\n"); return; }
    for (unsigned i = 0; i < LIMB_PIO_BUSES; i++) {
        if (g[i].up) { gpio_set_drive_strength(g[i].io, (enum gpio_drive_strength)n); }
    }
}

// CLI word limb-pio-tx55: bench, for a scope. Eight 0x55 bytes (a clean 1-0-1-0 pattern, 20 edges) on bus 0.
void limb_pio_uart_cli_tx55(void) {
    static const uint8_t pat[8] = { 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55 };
    limb_pio_uart_send(0, pat, sizeof pat);
}

// ── bench test: bus 0 and bus 1 UART_IO jumpered together ───────────────────────────────────────
// limb-pio-test: for each baud, bus 0 -> bus 1 then bus 1 -> bus 0, send two back-to-back 64-byte
// frames (the second rides the pend path) and check the other bus received all 128 bytes, in order.
#if LIMB_PIO_BUSES >= 2
#define T_LEN 64U
static const uint32_t t_bauds[] = { 100000U, 250000U, 1000000U };
#define T_CASES (2U * (sizeof t_bauds / sizeof t_bauds[0]))
static uint8_t t_a[T_LEN], t_b[T_LEN];
static uint16_t t_cnt, t_bad, t_first;
static unsigned t_case;
static bool t_run;

static uint8_t t_expect(uint16_t i) { return i < T_LEN ? t_a[i] : t_b[i - T_LEN]; }

static void t_hook(uint8_t b) {
    if (t_cnt >= 2U * T_LEN || b != t_expect(t_cnt)) {
        if (t_bad == 0U) { t_first = t_cnt; }
        t_bad++;
    }
    t_cnt++;
}

static void t_end_case(void);

static void t_send(void) {
    g[t_case & 1U].hw.send(t_a, T_LEN);
    g[t_case & 1U].hw.send(t_b, T_LEN); // queued behind the first
    after(msec(40), t_end_case);
}

static void t_start_case(void) {
    unsigned tx = t_case & 1U, rx = 1U - tx;
    uint32_t baud = t_bauds[t_case >> 1];
    limb_pio_uart_set_format(0, baud, false);
    limb_pio_uart_set_format(1, baud, false);
    limb_pio_uart_set_rx_hook(tx, NULL);
    limb_pio_uart_set_rx_hook(rx, t_hook);
    t_cnt = 0;
    t_bad = 0;
    for (unsigned i = 0; i < 2; i++) { // clear the sticky error flags
        g[i].pio->irq = 1u << (4U + g[i].sm);
        g[i].pio->fdebug = 1u << g[i].sm;
    }
    after(msec(5), t_send); // let both state machines settle in idle
}

static void t_end_case(void) {
    unsigned tx = t_case & 1U, rx = 1U - tx;
    lb_t *r = &g[rx];
    print("limb-pio-test ");
    printDec0(tx);
    print("->");
    printDec0(rx);
    print(" ");
    printDec0(g[tx].baud);
    print(": got ");
    printDec0(t_cnt);
    print("/");
    printDec0(2U * T_LEN);
    print(" bad=");
    printDec0(t_bad);
    if (t_bad != 0U) { print(" first@"); printDec0(t_first); }
    print(" framing-err=");
    printDec0((r->pio->irq >> (4U + r->sm)) & 1U);
    print(" fifo-overrun=");
    printDec0((r->pio->fdebug >> r->sm) & 1U);
    print(g[tx].busy ? " tx-STUCK" : " tx-done");
    print((t_cnt == 2U * T_LEN && t_bad == 0U) ? "  PASS" : "  FAIL");
    printCr();
    if (++t_case < T_CASES) {
        t_start_case();
        return;
    }
    for (unsigned i = 0; i < 2; i++) {
        limb_pio_uart_set_rx_hook(i, NULL);
        limb_pio_uart_set_format(i, LIMB_UART_BAUD, false);
    }
    t_run = false;
    print("limb-pio-test: done\n");
}

void limb_pio_uart_cli_test(void) {
    if (!g[0].up || !g[1].up) { print("limb-pio-test: needs buses 0 and 1\n"); return; }
    if (t_run) { print("limb-pio-test: running\n"); return; }
    for (unsigned i = 0; i < T_LEN; i++) {
        t_a[i] = (uint8_t)(i < 4U ? (uint8_t[]){ 0x00, 0xFF, 0x55, 0xAA }[i] : (i * 37U + 11U));
        t_b[i] = (uint8_t)(~t_a[(i + 7U) % T_LEN] ^ i);
    }
    t_run = true;
    t_case = 0;
    print("limb-pio-test: jumper UART_IO of bus 0 to bus 1; 8N1\n");
    t_start_case();
}
#else
void limb_pio_uart_cli_test(void) { print("limb-pio-test: needs LIMB_PIO_BUSES >= 2\n"); }
#endif

#else // LIMB_PIO_BUSES == 0: this build has no limb buses; the words still resolve

void limb_pio_uart_init(void) {}
limb_bus_t *limb_pio_uart_bus(unsigned n) { (void)n; return NULL; }
void limb_pio_uart_set_format(unsigned n, uint32_t baud, bool even_parity) { (void)n; (void)baud; (void)even_parity; }
void limb_pio_uart_set_rx_hook(unsigned n, void (*hook)(uint8_t)) { (void)n; (void)hook; }
void limb_pio_uart_send(unsigned n, const uint8_t *buf, size_t len) { (void)n; (void)buf; (void)len; }
bool limb_pio_uart_busy(unsigned n) { (void)n; return false; }
uint32_t limb_pio_uart_baud(unsigned n) { (void)n; return 0U; }
vector *limb_pio_uart_tx_event(unsigned n) { (void)n; return NULL; }
void limb_pio_uart_cli_status(void) {}
void limb_pio_uart_cli_test(void) {}
void limb_pio_uart_cli_baud(void) {}
void limb_pio_uart_cli_tx55(void) {}
void limb_pio_uart_cli_drive(void) {}
void limb_pio_uart_cli_skew(void) {}

#endif
