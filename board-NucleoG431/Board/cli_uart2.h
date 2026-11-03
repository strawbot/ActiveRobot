// Board/cli_uart2.h — USART2 (ST-LINK virtual COM port) as the CLI transport.
// See cli_uart2.c.

#ifndef BOARD_CLI_UART2_H
#define BOARD_CLI_UART2_H

// Call once from main(), after board_gpio_init() and init_tea()/init_cli().
void cli_uart2_init(void);

// EmitEvent target; also called by cli_uart2.c itself.
void cli_uart2_emit(void);

// Call from USART2_IRQHandler.
void cli_uart2_irq(void);

#endif // BOARD_CLI_UART2_H
