// Core/board_init.h — see board_init.c.
#ifndef CORE_BOARD_INIT_H
#define CORE_BOARD_INIT_H

void board_clock_init(void);  // 170 MHz SYSCLK, flash wait states and caches
void board_gpio_init(void);   // LD2, USART1/USART2 pin muxing
void board_timers_init(void); // TIM2 tick + TIM3 delta alarm, 10 kHz

#endif // CORE_BOARD_INIT_H
