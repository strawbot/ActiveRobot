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
