// Core/main.c — NUCLEO-G431KB limb-bus node.
//
// TimbreOS + Robot/io/limb_bus's node role on the G431: USART1 (D1/D0) is
// the limb bus, USART2 (the ST-LINK virtual COM port) is the CLI, and the
// update receiver stages incoming images into APP_UPPER for the boot stub
// (boot_check/) to apply. Flash map: STM32G431KB_APP.ld.

#include "stm32g4xx.h"

#include "tea.h"
#include "clocks.h"
#include "canary.h"

#include "board_init.h"
#include "cli_uart2.h"
#include "limb_uart_usart1.h"
#include "limb_update_flash.h"

void init_tea();
void init_cli();
void run();

int main(void) {
    NVIC_SetPriorityGrouping(7); // no preemption between interrupts
    stack_canary_init();         // fill the stack with 0xDEADBEEF before any deep calls

    board_clock_init();
    board_gpio_init();
    board_timers_init();

    init_tea();
    init_cli();
    cli_uart2_init();
    print_build_banner();

    limb_usart1_init();
    limb_update_flash_init();

    while (1) {
        run();
    }
}
