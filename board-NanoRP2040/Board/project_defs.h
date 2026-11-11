#ifndef PROJECT_DEFS_H_
#define PROJECT_DEFS_H_

#include "ttypes.h"
#include "RP2040.h"
#include "cmsis_gcc.h"
#include "core_cm0plus.h"
#include "hardware/structs/timer.h"

// bigger buffer for accepting long hexscii sequences
#define CLI_PARAMETERS

#define CLI_TITLE "ActiveRobot NanoRP2040\n"

#define DCELLS 20  // number of data stack cells
#define RCELLS 20  // number of return stack cells
#define LINE_LENGTH 400 // number of characters allowed in tib
#define EMITQ_SIZE 400
#define KEYQ_SIZE 400
#define PAD_SIZE 20
#define PROMPTSTRING "ar: "
#define CUSHION LINE_LENGTH // how much space to maintain for HERE
#define HERE_SPACE 1000 // small here space
#define OUTPUT_BLOCKED output() // deal with by running machines
#define OUTPUT_FLUSH output()
#define FLOAT_SUPPORT true
#define NAN (__builtin_nanf(""))

void output_flush();
void output();

// interrupt support
// max for PPS timing; hi for time events; lo for uarts; min for dma rings
#define INT_MAX_PRIO    0
#define INT_HI_PRIO     1
#define INT_LO_PRIO     2
#define INT_MIN_PRIO    3
#define in_interrupt()	(__get_IPSR() != 0)

// ── UTC and time event clocks ───────────────────────────────────────────────
//
// RP2040 has no DWT/cycle counter on its Cortex-M0+ cores (that's an M3/M4/M7
// feature), so there is no equivalent of RA4M1's 48 MHz DWT->CYCCNT for
// sysTicks(). Instead this uses the RP2040 hardware Timer's free-running
// microsecond counter (TIMERAWL) for both get_ticks() and sysTicks() — one
// hardware counter serves both roles, at 1 MHz / ~1 us resolution (far
// coarser than a cycle counter, but TimbreOS's own profiling only needs a
// monotonic counter, not cycle-exact timing, for this board).
//
// All hardware clock functions (get_ticks/set_delta_alarm/delta_alarm/
// init_clocks/blink_leds) live in Board/clocks.c, using the Timer
// peripheral's ALARM0/TIMER_IRQ_0 for the scheduler's one-shot delta alarm.
#define CLOCK_MHZ 125u   // clk_sys, set by pico-sdk's runtime_init_clocks() (crt0.S -> runtime_init())
#define ONE_SECOND (1000000UL)   // TIMERAWL ticks at 1 MHz regardless of clk_sys
#define TE_SECOND ONE_SECOND
Long tick_get_utc(void);
#define get_utc() tick_get_utc()

#define CLOCK_HAS_BLINK   // Board/clocks.c provides blink_leds() via gpio_put()
#define CLOCK_HAS_INIT    // Board/clocks.c provides init_clocks() (arms the delta-alarm IRQ; XOSC/PLL/clk_sys bring-up already happened in runtime_init(), before main())
#define CLOCK_HAS_TICKS   // Board/clocks.c provides get_ticks() via TIMER->TIMERAWL
#define CLOCK_HAS_DELTA   // Board/clocks.c provides set_delta_alarm()/delta_alarm() via TIMER ALARM0/TIMER_IRQ_0

// Hi res time measurements — same TIMERAWL counter as get_ticks(); see note above.
#define sysTicks()  (Long)(timer_hw->timerawl)

#define SYS_TO_NS(n) ((unsigned long long)(n)*1000)
#define SYS_TO_US(n) (n)
#define SYS_TO_MS(n) ((unsigned long long)(n)/1000)
#define US_TO_SYS(n) (n)

#define IN_INTERRUPT() (__get_IPSR() != 0)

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
#define NUM_ACTIONS 80
#define NUM_TE 80

#define N_EVENTS 50
#define FIRST_EVENT (const char *)secs(5)

// every dictionary here is a static HASHDICT: leave out the heap-allocated kind
#define DICT_STATIC_ONLY

// define space for action stats
#define TEA_TABLE HASH7   // 127 slots, 63 usable: distinct actions run; a full table restarts its stats

// user flow control
void user_monitor();
bool user_stop();
void user_return();

#define DEFAULT_SLEEP_MODE 1

#endif
