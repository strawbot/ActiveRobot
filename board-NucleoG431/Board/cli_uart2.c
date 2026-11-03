// Board/cli_uart2.c — USART2 (PA2/PA3, the ST-LINK virtual COM port) as
// the TimbreOS CLI transport, 115200 8N1.
//
// Deliberately plain: RX is one interrupt per byte, TX one interrupt per
// byte. At 115200 that is ~11 KB/s, nowhere near enough to want DMA, and the
// DMA/IDLE machinery is reserved for the limb bus (limb_uart_usart1.c).
//
// RX: the USART2 interrupt drops each byte into cliq; cli_rx_action() (a
// scheduler action, not the ISR) feeds the CLI. TX: output() (project_defs.h)
// fills emitq; EmitEvent kicks the TXE interrupt, which drains it.
//
// Wiring: USART2_IRQHandler -> cli_uart2_irq() in Core/stm32g4xx_it.c.

#include <stdbool.h>
#include <stdint.h>

#include "stm32g4xx_ll_bus.h"
#include "stm32g4xx_ll_usart.h"

#include "tea.h"
#include "cli.h"
#include "byteq.h"
#include "printers.h"

#include "cli_uart2.h"

#define CLI_BAUD 115200U
#define USART2_PCLK1_HZ 170000000UL

static BQUEUE(64, cliq);

static void cli_rx_action(void) {
    when(EmitEvent, cli_uart2_emit);
    autoEchoOff();

    while (qbq(cliq)) keyIn(pullbq(cliq));
    safe( if (qbq(cliq)) later(cli_rx_action); )
}

void cli_uart2_emit(void) {
    if (qbq(emitq)) LL_USART_EnableIT_TXE_TXFNF(USART2);
}

void cli_uart2_init(void) {
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_USART2);

    LL_USART_Disable(USART2);
    LL_USART_SetTransferDirection(USART2, LL_USART_DIRECTION_TX_RX);
    LL_USART_ConfigCharacter(USART2, LL_USART_DATAWIDTH_8B, LL_USART_PARITY_NONE, LL_USART_STOPBITS_1);
    LL_USART_SetBaudRate(USART2, USART2_PCLK1_HZ, LL_USART_PRESCALER_DIV1,
                         LL_USART_OVERSAMPLING_16, CLI_BAUD);
    LL_USART_DisableFIFO(USART2);
    LL_USART_ConfigAsyncMode(USART2);
    LL_USART_EnableIT_RXNE_RXFNE(USART2);
    LL_USART_Enable(USART2);
    while (!LL_USART_IsActiveFlag_TEACK(USART2) || !LL_USART_IsActiveFlag_REACK(USART2)) { }

    NVIC_SetPriority(USART2_IRQn, 0);
    NVIC_EnableIRQ(USART2_IRQn);

    when(EmitEvent, cli_uart2_emit);
    autoEchoOff();
}

void cli_uart2_irq(void) {
    if (LL_USART_IsActiveFlag_ORE(USART2)) {
        LL_USART_ClearFlag_ORE(USART2);
    }
    if (LL_USART_IsActiveFlag_RXNE_RXFNE(USART2)) {
        bool was_empty = (qbq(cliq) == 0);
        uint8_t b = LL_USART_ReceiveData8(USART2); // reading RDR clears RXNE
        if (!fullbq(cliq)) pushbq(b, cliq);
        if (was_empty) later(cli_rx_action);
    }
    if (LL_USART_IsActiveFlag_TXE_TXFNF(USART2) && LL_USART_IsEnabledIT_TXE_TXFNF(USART2)) {
        if (qbq(emitq)) LL_USART_TransmitData8(USART2, pullbq(emitq));
        else LL_USART_DisableIT_TXE_TXFNF(USART2);
    }
}
