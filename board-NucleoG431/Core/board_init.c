// Core/board_init.c — clock tree, GPIO and timers for the NUCLEO-G431KB.
//
// Register-level through the LL headers only; no HAL, no CubeMX. The
// peripheral drivers (cli_uart2.c, limb_uart_usart1.c) configure their own
// USART/DMA; this file owns what they share: SYSCLK, pin muxing, and the
// two TimbreOS timers.
//
// Pins used (NUCLEO-G431KB, UM2397):
//   PB8   LD2 green LED
//   PA2   USART2_TX  \  ST-LINK virtual COM port: the CLI (AF7). These two
//   PA3   USART2_RX  /  are also header pins A7 / A2 -- unusable for anything
//                       else unless the board's VCP solder bridges are cut.
//   PA9   USART1_TX   (D1)  limb bus
//   PA10  USART1_RX   (D0)  limb bus

#include "stm32g4xx_ll_bus.h"
#include "stm32g4xx_ll_cortex.h"
#include "stm32g4xx_ll_gpio.h"
#include "stm32g4xx_ll_pwr.h"
#include "stm32g4xx_ll_rcc.h"
#include "stm32g4xx_ll_system.h"
#include "stm32g4xx_ll_tim.h"

#include "board_init.h"

#define SYSCLK_HZ 170000000UL

// HSI16 / 4 * 85 / 2 = 170 MHz. Range 1 boost mode (the reset default,
// asserted anyway) needs 8 flash wait states at this speed. RM0440's switch
// sequence: SYSCLK moves to the PLL with HCLK halved, then HCLK goes full
// speed, so the AHB never sees a step bigger than 2x.
void board_clock_init(void) {
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_PWR);
    LL_PWR_EnableRange1BoostMode();

    LL_FLASH_SetLatency(LL_FLASH_LATENCY_8);
    while (LL_FLASH_GetLatency() != LL_FLASH_LATENCY_8) { }

    LL_RCC_HSI_Enable();
    while (!LL_RCC_HSI_IsReady()) { }

    LL_RCC_PLL_ConfigDomain_SYS(LL_RCC_PLLSOURCE_HSI, LL_RCC_PLLM_DIV_4, 85, LL_RCC_PLLR_DIV_2);
    LL_RCC_PLL_EnableDomain_SYS();
    LL_RCC_PLL_Enable();
    while (!LL_RCC_PLL_IsReady()) { }

    LL_RCC_SetAHBPrescaler(LL_RCC_SYSCLK_DIV_2);
    LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_PLL);
    while (LL_RCC_GetSysClkSource() != LL_RCC_SYS_CLKSOURCE_STATUS_PLL) { }
    for (volatile int i = 0; i < 100; i++) { } // > 1 us at 85 MHz
    LL_RCC_SetAHBPrescaler(LL_RCC_SYSCLK_DIV_1);

    LL_RCC_SetAPB1Prescaler(LL_RCC_APB1_DIV_1);
    LL_RCC_SetAPB2Prescaler(LL_RCC_APB2_DIV_1);

    // Instruction/data cache and prefetch: without them 8 wait states
    // starve the core. limb_update_flash.c resets the caches after every
    // erase/program so a read-back never sees pre-write data.
    LL_FLASH_EnablePrefetch();
    LL_FLASH_EnableInstCache();
    LL_FLASH_EnableDataCache();

    SystemCoreClock = SYSCLK_HZ;
}

void board_gpio_init(void) {
    LL_AHB2_GRP1_EnableClock(LL_AHB2_GRP1_PERIPH_GPIOA | LL_AHB2_GRP1_PERIPH_GPIOB);

    LL_GPIO_SetPinMode(GPIOB, LL_GPIO_PIN_8, LL_GPIO_MODE_OUTPUT);
    LL_GPIO_ResetOutputPin(GPIOB, LL_GPIO_PIN_8);

    // USART2 -> ST-LINK VCP
    LL_GPIO_SetPinMode(GPIOA, LL_GPIO_PIN_2, LL_GPIO_MODE_ALTERNATE);
    LL_GPIO_SetAFPin_0_7(GPIOA, LL_GPIO_PIN_2, LL_GPIO_AF_7);
    LL_GPIO_SetPinSpeed(GPIOA, LL_GPIO_PIN_2, LL_GPIO_SPEED_FREQ_HIGH);
    LL_GPIO_SetPinMode(GPIOA, LL_GPIO_PIN_3, LL_GPIO_MODE_ALTERNATE);
    LL_GPIO_SetAFPin_0_7(GPIOA, LL_GPIO_PIN_3, LL_GPIO_AF_7);
    LL_GPIO_SetPinPull(GPIOA, LL_GPIO_PIN_3, LL_GPIO_PULL_UP);

    // USART1 -> limb bus. RX pulled up so a disconnected bus idles high
    // instead of floating into framing errors.
    LL_GPIO_SetPinMode(GPIOA, LL_GPIO_PIN_9, LL_GPIO_MODE_ALTERNATE);
    LL_GPIO_SetAFPin_8_15(GPIOA, LL_GPIO_PIN_9, LL_GPIO_AF_7);
    LL_GPIO_SetPinSpeed(GPIOA, LL_GPIO_PIN_9, LL_GPIO_SPEED_FREQ_VERY_HIGH);
    LL_GPIO_SetPinMode(GPIOA, LL_GPIO_PIN_10, LL_GPIO_MODE_ALTERNATE);
    LL_GPIO_SetAFPin_8_15(GPIOA, LL_GPIO_PIN_10, LL_GPIO_AF_7);
#if LIMB_ANALOG
    // Analog bus (make LIMB_ANALOG=1): the 122k/22k divider from the bus feeds PA10, and the
    // internal ~40k pull-up would lift a low bus to about 1.05 V, above VIL (0.3 x VDD).
    LL_GPIO_SetPinPull(GPIOA, LL_GPIO_PIN_10, LL_GPIO_PULL_NO);
#else
    LL_GPIO_SetPinPull(GPIOA, LL_GPIO_PIN_10, LL_GPIO_PULL_UP);
#endif
}

// 170 MHz / 17000 = 10 kHz = ONE_SECOND (project_defs.h). Both timers just
// count; TimbreOS/clocks.c's CLOCK_HW_INIT() starts TIM2 and arms TIM3.
void board_timers_init(void) {
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_TIM2 | LL_APB1_GRP1_PERIPH_TIM3);

    LL_TIM_SetPrescaler(TIM2, 16999);
    LL_TIM_SetAutoReload(TIM2, 0xFFFFFFFFU);
    LL_TIM_GenerateEvent_UPDATE(TIM2); // load the prescaler

    LL_TIM_SetPrescaler(TIM3, 16999);
    LL_TIM_SetAutoReload(TIM3, 0xFFFFU);
    LL_TIM_GenerateEvent_UPDATE(TIM3);
    LL_TIM_ClearFlag_UPDATE(TIM3);    // that forced update is not an alarm

    NVIC_SetPriority(TIM3_IRQn, 0);
    NVIC_EnableIRQ(TIM3_IRQn);
}
