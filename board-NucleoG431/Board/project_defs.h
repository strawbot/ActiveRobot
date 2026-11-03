// Board/project_defs.h — TimbreOS configuration for the NUCLEO-G431KB.
//
// The G431KB is the exact package (STM32G431KBU6, UFQFPN32) the real
// sma_node uses, so this board is the closest stand-in for it: 128 KB flash,
// 32 KB RAM. Sizes below are cut down from board-Nucleo446's to fit the RAM.

#ifndef PROJECT_DEFS_H_
#define PROJECT_DEFS_H_

#include "ttypes.h"
#include "stm32g431xx.h"
#include "cmsis_gcc.h"
#include "core_cm4.h"
#include "stm32g4xx_ll_tim.h"
#include "stm32g4xx_ll_gpio.h"

#define CLI_TITLE "ActiveRobot G431\n"

#define DCELLS 20  // number of data stack cells
#define RCELLS 20  // number of return stack cells
#define LINE_LENGTH 200 // number of characters allowed in tib
#define EMITQ_SIZE 256
#define KEYQ_SIZE 128
#define PAD_SIZE 20
#define PROMPTSTRING "ar: "
#define CUSHION LINE_LENGTH // how much space to maintain for HERE
#define HERE_SPACE 1500 // small here space
#define OUTPUT_BLOCKED output() // deal with by running machines
#define OUTPUT_FLUSH output()

void output_flush();
void output();

// interrupt support -- every interrupt shares one preempt level
// (NVIC priority grouping 0), so none of these differ yet.
#define INT_MAX_PRIO    0
#define INT_HI_PRIO     1
#define INT_LO_PRIO     2
#define INT_MIN_PRIO    3
#define in_interrupt()	(__get_IPSR() != 0)

// System clock: 170 MHz (HSI16 -> PLL), AHB = APB1 = APB2 = SYSCLK.
#define CLOCK_MHZ 170u
#define ONE_SECOND (10000)	// 100 us tick
#define TE_SECOND ONE_SECOND    // for Delta timer
#define get_utc() 0  // no RTC on this board; utc in seconds

// ── Clocks hardware wiring (consumed by TimbreOS/clocks.c) ────────────────
// STM32G431 has one 32-bit timer: TIM2 is the free-running tick counter;
// TIM3 (16-bit, so one alarm is at most 6.5 s) is the one-shot delta alarm.
// Prescalers (170 MHz / 17000 = 10 kHz) are set in Core/board_init.c.
#define CLOCK_DELTA_TIM   TIM3
#define CLOCK_TICK_TIM    TIM2
#define CLOCK_LED_ON()    LL_GPIO_SetOutputPin(GPIOB, LL_GPIO_PIN_8)  // LD2
#define CLOCK_LED_OFF()   LL_GPIO_ResetOutputPin(GPIOB, LL_GPIO_PIN_8)
#define CLOCK_HW_INIT() do { \
    LL_TIM_SetOnePulseMode(TIM3, LL_TIM_ONEPULSEMODE_SINGLE); \
    LL_TIM_EnableIT_UPDATE(TIM3); \
    LL_TIM_EnableCounter(TIM2); \
} while (0)

// Hi res time measurements
// 170 MHz clock ticks; wraps after 25 seconds; 5.9 ns resolution
#define sysTicks()  (Long)(DWT->CYCCNT)

#define SYS_TO_NS(n) ((unsigned long long)(n)*1000/CLOCK_MHZ)
#define SYS_TO_US(n) ((n)/CLOCK_MHZ)
#define SYS_TO_MS(n) ((unsigned long long)(n)/(CLOCK_MHZ*1000))
#define US_TO_SYS(n)	 ((n)*CLOCK_MHZ)

#define IN_INTERRUPT() 	(SCB->ICSR & SCB_ICSR_VECTACTIVE_Msk)

#define ENTER_REGION()                                          \
	{                                                           \
		uint32_t primask_bit = __get_PRIMASK();					\
		__disable_irq();

#define LEAVE_REGION()                                          \
		  __set_PRIMASK(primask_bit);                           \
	}

#define ENTER_SAFE_REGION() ENTER_REGION()
#define LEAVE_SAFE_REGION() LEAVE_REGION()

// Record event parameters
#define NUM_ACTIONS 40
#define NUM_TE 40

#define N_EVENTS 100

// define space for action stats
#define TEA_TABLE HASH8

#define DEFAULT_SLEEP_MODE 1

#endif
