// Board/g431_glue.c — the small hooks TimbreOS and Robot expect a board to
// supply, plus the board's own CLI words (show-sys, reboot, show-cli).

#include <stdbool.h>
#include <stdint.h>

#include "tea.h"
#include "cli.h"
#include "byteq.h"
#include "timeout.h"
#include "printers.h"
#include "clocks.h"
#include "canary.h"

void system_failure(Long reason) { (void)reason; while (true); }

// A word that is always visible in help/word listings (no filtering).
bool visible_word(char *s) { (void)s; return true; }

// OUTPUT_BLOCKED / OUTPUT_FLUSH (project_defs.h): called when emitq is full.
// Keep the scheduler running so the transmitter can drain it; if nothing
// moves for a second, throw one character away rather than hang.
void output() {
    Timeout box;
    setTimeout(secs(1), &box);
    while (fullbq(emitq))
        if (checkTimeout(&box))
            pullbq(emitq);
        else
            action_slice();
}

static Long dropped_chars = 0;

void show_cli() { print("\nDropped chars: "), printDec(dropped_chars); }

void show_sys(void) {
    print(CLI_TITLE);
    print_build_banner(); printCr();

    print("SYSCLK:  "); printDec(SystemCoreClock / 1000000); print(" MHz"); printCr();
    print("uptime:  "); print_uptime(); printCr();
    show_timer();
    printCr();

    print("stack:   ");
    stack_render(stack_check());
    printCr();
}

void do_reboot(void) {
    print("rebooting..."); printCr();
    NVIC_SystemReset();
}

// `loader`: re-enter the STM32 ROM bootloader (AN2606 pattern 15) with no SWD and no PB8 jumper.
// With nSWBOOT0=0 the nBOOT0 option bit chooses the boot source (1 = main flash, 0 = system
// loader). Clear nBOOT0 (and make sure nSWBOOT0 is 0 so the bit is honoured), start the option
// programming and relaunch: the chip resets straight into the loader. The loader client sets
// nBOOT0 back to 1 as the last step of a download, which resets into the new application.
void do_loader(void) {
    print("entering ROM loader..."); printCr();
    while (FLASH->SR & FLASH_SR_BSY) {}
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123U;
        FLASH->KEYR = 0xCDEF89ABU;
    }
    if (FLASH->CR & FLASH_CR_OPTLOCK) {
        FLASH->OPTKEYR = 0x08192A3BU;
        FLASH->OPTKEYR = 0x4C5D6E7FU;
    }
    FLASH->OPTR &= ~(FLASH_OPTR_nSWBOOT0 | FLASH_OPTR_nBOOT0);
    FLASH->CR |= FLASH_CR_OPTSTRT;
    while (FLASH->SR & FLASH_SR_BSY) {}
    FLASH->CR |= FLASH_CR_OBL_LAUNCH;      // reloads the option bytes and resets
    while (true) {}
}

// `pa10-cap`: bench diagnostic. Waits up to ~2 s for a falling edge on PA10 (USART1 RX, still
// readable through GPIOA->IDR in alternate-function mode), then logs the next edges with DWT
// cycle-counter timestamps and prints them (microseconds since the first edge, new level).
// Blocks the CLI for the capture; not for use during bus traffic.
void pa10_cap(void) {
    enum { MAXE = 48 };
    static uint32_t tt[MAXE];
    static uint8_t lv[MAXE];
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    uint32_t cps = SystemCoreClock / 1000000U; // cycles per microsecond
    uint32_t prev = (GPIOA->IDR >> 10) & 1U;
    uint32_t t_arm = DWT->CYCCNT;
    uint32_t n = 0, t_last = 0;
    // wait for the first edge
    while (n == 0) {
        uint32_t cur = (GPIOA->IDR >> 10) & 1U;
        if (cur != prev) {
            tt[0] = DWT->CYCCNT; lv[0] = (uint8_t)cur; n = 1; t_last = tt[0]; prev = cur;
        } else if ((DWT->CYCCNT - t_arm) > SystemCoreClock * 2U) {
            print("pa10-cap: no edge in 2 s (idle level "); printDec0(prev); print(")"); printCr();
            return;
        }
    }
    // keep logging until the line has been quiet for 150 ms (or the buffer is full)
    while (n < MAXE && (DWT->CYCCNT - t_last) < 150000U * cps) {
        uint32_t cur = (GPIOA->IDR >> 10) & 1U;
        if (cur != prev) {
            tt[n] = DWT->CYCCNT; lv[n] = (uint8_t)cur; n++; t_last = tt[n - 1]; prev = cur;
        }
    }
    print("pa10-cap: first edge to "); printDec0(lv[0]); print(", edges (us:level):");
    for (uint32_t i = 0; i < n; i++) {
        print(" "); printDec0((tt[i] - tt[0]) / cps); print(":"); printDec0(lv[i]);
    }
    printCr();
}
