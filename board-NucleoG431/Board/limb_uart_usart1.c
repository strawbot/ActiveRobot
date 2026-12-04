// Board/limb_uart_usart1.c — USART1 (PA9 TX / PA10 RX, header pins D1/D0)
// as the limb-bus node UART on the NUCLEO-G431KB.
//
// Same shape as the node's other hardware port, adapted to the G4's
// peripherals: RX is DMA-driven (DMA1 channel 1, request USART1_RX through
// DMAMUX) into a circular ring, with the count-or-timeout pair telling
// software to look:
//   - COUNT: DMA half-transfer / transfer-complete (1024 B / 2048 B).
//   - TIMEOUT: USART IDLE -- the line has been quiet for one character
//     time, which catches a lone PING, an ack, or a chunk's tail, and keeps
//     a missing byte from stalling progress behind a count that never
//     arrives.
// Both only *kick* a deferred consumer (limb_usart1_rx_action); the
// consumer is the only code that moves dma_rx_head, and it feeds
// limb_bus_feed_rx() straight from the ring -- no second queue between
// them (see limb_board/SMA_Limb_Bus_Firmware_Update.md §9.12 for what
// went wrong with one).
//
// TX is interrupt-driven from a small byte queue: this node only ever sends
// <=7 B short frames and <=10 B MAINT_FW_ACK replies.
//
// The ring lives in SRAM1 (the first 16 KB of RAM), forced by the
// .dma_buf section in STM32G431KB_APP.ld, so DMA never touches the CCM
// alias at the top of the 32 KB.
//
// Wiring in Core/stm32g4xx_it.c:
//   DMA1_Channel1_IRQHandler -> limb_usart1_dma_irq()
//   USART1_IRQHandler        -> limb_usart1_irq()  (IDLE + ORE + TXE + TC)

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "stm32g4xx_ll_bus.h"
#include "stm32g4xx_ll_dma.h"
#include "stm32g4xx_ll_dmamux.h"
#include "stm32g4xx_ll_usart.h"

#include "tea.h"
#include "byteq.h"
#include "printers.h"
#include "cli.h"

#include "limb_bus.h"
#include "limb_bus_node.h"
#include "limb_uart_usart1.h"

// Both ends of the link must agree. 1000000 is the project's current bench
// default (4x the architecture's 250000) -- see board-NanoR4/Board/
// limb_uart.c for what does and doesn't back that number.
#ifndef LIMB_UART_BAUD
#define LIMB_UART_BAUD 1000000U
#endif

// make LIMB_ANALOG=1: the node on the real current-sink / divider bus (bring-up Stage 2).
// PA9 drives an NPN sink, so a HIGH pin means current ON. Idle must be no current and a 0
// bit current on, so TX is inverted (CR2.TXINV: idle low, 0 bit high). The controller's
// comparator turns current back into a normal active-low line, so only this end inverts.
// Also drops PA10's pull-up (Core/board_init.c). Build both ends at 250000 for it
// (make LIMB_ANALOG=1 LIMB_UART_BAUD=250000): the analog stage cannot pass 1 Mbaud edges.
#ifndef LIMB_ANALOG
#define LIMB_ANALOG 0
#endif
// TX inversion follows LIMB_ANALOG unless set separately: make LIMB_ANALOG=1 LIMB_TXINV=0 keeps
// the divider-fed RX (no pull-up) but sends plain UART levels, for a direct PA9 -> controller
// D12 wire while the analog receive stage is out of service.
#ifndef LIMB_TXINV
#define LIMB_TXINV LIMB_ANALOG
#endif
#define USART1_PCLK2_HZ 170000000UL

#define LIMB_DMA DMA1
#define LIMB_DMA_CH LL_DMA_CHANNEL_1

// ── TX queue ──────────────────────────────────────────────────────────
static BQUEUE(32, limb_txq);

// ── RX: DMA circular ring ─────────────────────────────────────────────
// 2048: two max-size MAINT_FW_CHUNK frames (LIMB_MAINT_FRAME_MAX, ~1037 B)
// fit between consumer passes without the DMA lapping unread data.
#define LIMB_DMA_RX_SIZE 2048U

static uint8_t dma_rx_buf[LIMB_DMA_RX_SIZE] __attribute__((section(".dma_buf"), aligned(4)));
static uint32_t dma_rx_head = 0; // next byte to consume; touched only by rx_action

// Diagnostics for `limb-status`.
static volatile uint32_t tx_total;      // bytes handed to the USART transmitter
static volatile uint32_t rx_total;      // bytes handed to limb_bus_feed_rx
static volatile uint32_t rx_ore;        // USART overrun errors

// CNDTR counts down from LIMB_DMA_RX_SIZE to 1, then reloads: this is where
// the DMA will write the *next* byte.
static inline uint32_t dma_rx_write_pos(void) {
    return LIMB_DMA_RX_SIZE - LL_DMA_GetDataLength(LIMB_DMA, LIMB_DMA_CH);
}

typedef enum {
    RX_IDLE = 0,
    RX_QUEUED,
    RX_RUNNING,
    RX_REQUEUE,
} rx_state_t;

static volatile rx_state_t rx_state = RX_IDLE;
static void limb_usart1_rx_action(void);

// ISR context (DMA HT/TC or USART IDLE): don't copy anything, just make
// sure exactly one consumer pass is pending or will be re-run.
static void limb_usart1_rx_kick(void) {
    switch (rx_state) {
    case RX_IDLE:
        rx_state = RX_QUEUED;
        later(limb_usart1_rx_action);
        break;
    case RX_RUNNING:
        rx_state = RX_REQUEUE;
        break;
    default:
        break;
    }
}

static limb_bus_t g_bus; // the node's one bus (USART1)

static void limb_usart1_rx_action(void) {
    safe( rx_state = RX_RUNNING; )

    for (;;) {
        uint32_t wpos = dma_rx_write_pos();
        if (wpos == dma_rx_head) break; // caught up with the DMA

        // Consume up to the DMA's position, or to the end of the ring if
        // it has wrapped past us -- then loop to pick up the wrapped part.
        uint32_t end = (wpos > dma_rx_head) ? wpos : LIMB_DMA_RX_SIZE;
        while (dma_rx_head < end) {
            limb_bus_feed_rx(&g_bus, dma_rx_buf[dma_rx_head++]);
            rx_total++;
        }
        if (dma_rx_head >= LIMB_DMA_RX_SIZE) dma_rx_head = 0;
    }

    safe(
        if (rx_state == RX_REQUEUE) {
            rx_state = RX_QUEUED;
            later(limb_usart1_rx_action);
        } else {
            rx_state = RX_IDLE;
        }
    )
}

static void limb_usart1_send(const uint8_t *buf, size_t len) {
    for (size_t i = 0; i < len; i++) {
        pushbq(buf[i], limb_txq);
    }
    if (qbq(limb_txq)) {
        LL_USART_EnableIT_TXE_TXFNF(USART1);
    }
}

static const limb_bus_hw_t hw = { .send = limb_usart1_send };

void limb_usart1_init(void) {
    LL_APB2_GRP1_EnableClock(LL_APB2_GRP1_PERIPH_USART1);
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1 | LL_AHB1_GRP1_PERIPH_DMAMUX1);

    LL_USART_Disable(USART1);
    LL_USART_SetTransferDirection(USART1, LL_USART_DIRECTION_TX_RX);
    LL_USART_ConfigCharacter(USART1, LL_USART_DATAWIDTH_8B, LL_USART_PARITY_NONE, LL_USART_STOPBITS_1);
    LL_USART_SetBaudRate(USART1, USART1_PCLK2_HZ, LL_USART_PRESCALER_DIV1,
                         LL_USART_OVERSAMPLING_16, LIMB_UART_BAUD);
    LL_USART_DisableFIFO(USART1);
    LL_USART_ConfigAsyncMode(USART1);
#if LIMB_TXINV
    LL_USART_SetTXPinLevel(USART1, LL_USART_TXPIN_LEVEL_INVERTED); // only writable with UE = 0
#endif

    // DMA: USART1->RDR to dma_rx_buf, byte-wide, circular.
    LL_DMA_DisableChannel(LIMB_DMA, LIMB_DMA_CH);
    while (LL_DMA_IsEnabledChannel(LIMB_DMA, LIMB_DMA_CH)) { }
    LL_DMA_ClearFlag_GI1(LIMB_DMA);

    LL_DMA_SetPeriphRequest(LIMB_DMA, LIMB_DMA_CH, LL_DMAMUX_REQ_USART1_RX);
    LL_DMA_ConfigTransfer(LIMB_DMA, LIMB_DMA_CH,
                          LL_DMA_DIRECTION_PERIPH_TO_MEMORY | LL_DMA_MODE_CIRCULAR |
                          LL_DMA_PERIPH_NOINCREMENT | LL_DMA_MEMORY_INCREMENT |
                          LL_DMA_PDATAALIGN_BYTE | LL_DMA_MDATAALIGN_BYTE |
                          LL_DMA_PRIORITY_VERYHIGH);
    LL_DMA_SetPeriphAddress(LIMB_DMA, LIMB_DMA_CH, (uint32_t)&USART1->RDR);
    LL_DMA_SetMemoryAddress(LIMB_DMA, LIMB_DMA_CH, (uint32_t)dma_rx_buf);
    LL_DMA_SetDataLength(LIMB_DMA, LIMB_DMA_CH, LIMB_DMA_RX_SIZE);
    dma_rx_head = 0;

    LL_DMA_EnableIT_HT(LIMB_DMA, LIMB_DMA_CH);
    LL_DMA_EnableIT_TC(LIMB_DMA, LIMB_DMA_CH);
    NVIC_SetPriority(DMA1_Channel1_IRQn, 0);
    NVIC_EnableIRQ(DMA1_Channel1_IRQn);

    LL_DMA_EnableChannel(LIMB_DMA, LIMB_DMA_CH);
    LL_USART_EnableDMAReq_RX(USART1);

    LL_USART_ClearFlag_IDLE(USART1);
    LL_USART_EnableIT_IDLE(USART1);
    NVIC_SetPriority(USART1_IRQn, 0);
    NVIC_EnableIRQ(USART1_IRQn);

    LL_USART_Enable(USART1);
    while (!LL_USART_IsActiveFlag_TEACK(USART1) || !LL_USART_IsActiveFlag_REACK(USART1)) { }

    limb_bus_init(&g_bus, &hw, true);
    limb_bus_node_init(&g_bus);
}

// Call from DMA1_Channel1_IRQHandler: the COUNT signal.
void limb_usart1_dma_irq(void) {
    if (LL_DMA_IsActiveFlag_HT1(LIMB_DMA)) {
        LL_DMA_ClearFlag_HT1(LIMB_DMA);
        limb_usart1_rx_kick();
    }
    if (LL_DMA_IsActiveFlag_TC1(LIMB_DMA)) {
        LL_DMA_ClearFlag_TC1(LIMB_DMA);
        limb_usart1_rx_kick();
    }
}

void limb_usart1_irq(void) {
    if (LL_USART_IsActiveFlag_ORE(USART1)) {
        LL_USART_ClearFlag_ORE(USART1);
        rx_ore++;
    }
    // IDLE: the TIMEOUT signal. Unlike the F4 USARTs, the G4 clears it by
    // writing ICR -- no status/data read sequence.
    if (LL_USART_IsActiveFlag_IDLE(USART1)) {
        LL_USART_ClearFlag_IDLE(USART1);
        limb_usart1_rx_kick();
    }
    if (LL_USART_IsActiveFlag_TXE_TXFNF(USART1) && LL_USART_IsEnabledIT_TXE_TXFNF(USART1)) {
        if (qbq(limb_txq)) {
            LL_USART_TransmitData8(USART1, pullbq(limb_txq));
            tx_total++;
        } else {
            LL_USART_DisableIT_TXE_TXFNF(USART1);
        }
    }
}

// CLI word: ( -- ) USART1 / DMA ring counters, for bring-up of the real bus.
void limb_usart1_status(void) {
    print("limb USART1: baud="); printDec(LIMB_UART_BAUD);
    print(" txinv="); printDec(LIMB_TXINV);
    print(" tx_total="); printDec(tx_total);
    print(" rx_total="); printDec(rx_total);
    print(" ore="); printDec(rx_ore);
    print(" ring_wpos="); printDec(dma_rx_write_pos());
    print(" head="); printDec(dma_rx_head);
    printCr();
}

// CLI word: ( -- ) bring-up check of this board's whole UART path with no
// controller and no wiring. USART1 goes into single-wire half-duplex mode
// for a moment, where the receiver hears the transmitter on the same pin.
//   1. A PING request is sent: TX -> RX -> DMA ring -> IDLE kick ->
//      limb_bus_feed_rx -> node dispatch; the node's reply loops back the
//      same way (and fails to parse, being a reply). frames_ok >= 1 is
//      success.
//   2. 3000 filler bytes go out polled, 1000 per scheduler step (~10 ms
//      blocking each, well under the ring's 20 ms at 1 Mbaud, with the
//      consumer free to run between steps): more than the 2048 B ring, so
//      the half/full/wrap interrupts and the consumer's wrap handling all
//      run. Success is rx_total exactly 3000, no overruns, and head ==
//      ring_wpos. (A single 3000-byte burst that blocked the scheduler for
//      30 ms would lap the ring unread -- the same hazard a flash page
//      erase poses to a real transfer.)
#define LOOPBACK_FILLER 3000U
#define LOOPBACK_STEP   1000U

static uint32_t filler_left;

static void loopback_restore(void) {
    LL_USART_Disable(USART1);
    LL_USART_DisableHalfDuplex(USART1);
#if LIMB_TXINV
    LL_USART_SetRXPinLevel(USART1, LL_USART_RXPIN_LEVEL_STANDARD);
#endif
    LL_USART_Enable(USART1);
}

static void loopback_report2(void) {
    print("limb-loopback filler: rx_total="); printDec(rx_total);
    print(" ore="); printDec(rx_ore);
    print(" ring_wpos="); printDec(dma_rx_write_pos());
    print(" head="); printDec(dma_rx_head); printCr();
    loopback_restore();
}

static void loopback_filler_step(void) {
    uint32_t n = filler_left < LOOPBACK_STEP ? filler_left : LOOPBACK_STEP;
    for (uint32_t i = 0; i < n; i++) {
        while (!LL_USART_IsActiveFlag_TXE_TXFNF(USART1)) { }
        LL_USART_TransmitData8(USART1, 0xA5);
    }
    while (!LL_USART_IsActiveFlag_TC(USART1)) { }
    filler_left -= n;
    if (filler_left) later(loopback_filler_step);
    else after(msec(20), loopback_report2);
}

static void loopback_report1(void) {
    print("limb-loopback ping: rx_total="); printDec(rx_total); printCr();
    limb_bus_debug_status();

    rx_total = 0;
    filler_left = LOOPBACK_FILLER;
    later(loopback_filler_step);
}

void limb_usart1_loopback(void) {
    LL_USART_Disable(USART1);
    LL_USART_EnableHalfDuplex(USART1);
#if LIMB_TXINV
    // TX is inverted, and in half duplex the receiver hears the same pin: invert it too.
    LL_USART_SetRXPinLevel(USART1, LL_USART_RXPIN_LEVEL_INVERTED);
#endif
    LL_USART_Enable(USART1);
    while (!LL_USART_IsActiveFlag_TEACK(USART1) || !LL_USART_IsActiveFlag_REACK(USART1)) { }
    rx_total = 0;
    limb_bus_send_ping(&g_bus);
    after(msec(50), loopback_report1);
}

// limb-tx ( byte count -- ): bench diagnostic. Sends `byte` `count` times straight into the
// transmit register (blocking, up to 255 bytes), so the far end's receiver can be checked against
// a known pattern: 0x55 has no long runs, 0x00 is a nine-bit low.
void limb_usart1_tx_pattern(void) {
    uint32_t count = (uint32_t)ret();
    uint8_t b = (uint8_t)ret();
    if (count > 255U) count = 255U;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t guard = 2000000U;
        while (!LL_USART_IsActiveFlag_TXE(USART1) && guard) { guard--; }
        LL_USART_TransmitData8(USART1, b);
        tx_total++;
    }
}

// limb-baud ( n -- ): bench diagnostic. Change USART1's baud at run time (the controller must be
// switched to the same rate), to find the bus's maximum rate without rebuilding either end.
void limb_usart1_set_baud(void) {
    uint32_t b = (uint32_t)ret();
    LL_USART_Disable(USART1);
    LL_USART_SetBaudRate(USART1, USART1_PCLK2_HZ, LL_USART_PRESCALER_DIV1, LL_USART_OVERSAMPLING_16, b);
    LL_USART_Enable(USART1);
}
