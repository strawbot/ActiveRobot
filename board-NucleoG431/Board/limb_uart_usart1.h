// Board/limb_uart_usart1.h — USART1 (PA9/PA10) as the limb-bus node UART on
// the NUCLEO-G431KB. See limb_uart_usart1.c.

#ifndef BOARD_LIMB_UART_USART1_H
#define BOARD_LIMB_UART_USART1_H

// limb_usart1_init — configure USART1 at LIMB_UART_BAUD, start the DMA ring,
// bind it to Robot/io/limb_bus and start the node role. Call once from
// main(), after board_gpio_init() and init_tea().
void limb_usart1_init(void);

// limb_usart1_irq — call from USART1_IRQHandler.
void limb_usart1_irq(void);

// limb_usart1_dma_irq — call from DMA1_Channel1_IRQHandler. RX is
// DMA-driven; this is the COUNT half, limb_usart1_irq()'s IDLE the TIMEOUT.
void limb_usart1_dma_irq(void);

// limb_usart1_status — CLI word: print the byte/overrun counters.
void limb_usart1_status(void);

// limb-baud ( n -- ): run-time baud change, bench diagnostic.
void limb_usart1_set_baud(void);

// limb_usart1_loopback — CLI word: send a PING through the whole UART/DMA
// path in single-wire loopback and report what came back. No wiring needed.
void limb_usart1_loopback(void);

// limb_usart1_tx_pattern -- CLI word limb-tx ( byte count -- ): send a byte repeatedly (bench diagnostic).
void limb_usart1_tx_pattern(void);

#endif // BOARD_LIMB_UART_USART1_H
