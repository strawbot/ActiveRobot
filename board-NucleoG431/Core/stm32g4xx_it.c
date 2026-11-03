// Core/stm32g4xx_it.c — interrupt vectors that do something.
//
// The vector names are the ones in startup_stm32g431xx.s; any not defined
// here fall to its Default_Handler.

#include "stm32g4xx.h"

void limb_usart1_irq(void);
void limb_usart1_dma_irq(void);
void cli_uart2_irq(void);
void delta_alarm(void);

void NMI_Handler(void)        { while (1) { } }
void HardFault_Handler(void)  { while (1) { } }
void MemManage_Handler(void)  { while (1) { } }
void BusFault_Handler(void)   { while (1) { } }
void UsageFault_Handler(void) { while (1) { } }
void SVC_Handler(void)        { }
void DebugMon_Handler(void)   { }
void PendSV_Handler(void)     { }
void SysTick_Handler(void)    { }

void DMA1_Channel1_IRQHandler(void) { limb_usart1_dma_irq(); }
void USART1_IRQHandler(void)        { limb_usart1_irq(); }
void USART2_IRQHandler(void)        { cli_uart2_irq(); }
void TIM3_IRQHandler(void)          { delta_alarm(); }
