/* Bench bring-up firmware for the limb-bus substitute node (Nucleo-F446RE).
 * See limb_board/bench_bringup/BRINGUP_PLAN.md and
 * limb_board/SMA_Limb_Bus_Protocol.md §10.
 *
 * Deliberately minimal: validates frame parsing, CRC-8/SMBUS and
 * PING/CALIBRATE/SET dispatch only. Does NOT implement the production
 * fail-safe counters of protocol §6 (bad_frame_count, the ~1 ms reply
 * deadline) -- those belong in the real sma_node firmware, not this bench
 * rig. Not a TimbreOS port.
 *
 * Build one of four stages via -D BRINGUP_STAGE=1|2|3|4 (see platformio.ini):
 *   1 = UART loopback      (PA9/D8 wired straight to PA10/D2)
 *   2 = current-pulse test (raw GPIO pulse train on PA9, for scope bring-up
 *       of the breadboarded current-sink stage, no UART involved)
 *   3 = node mode           (wake-ack pulse, then receive/dispatch/reply)
 *   4 = edge-count margin test (plain GPIO toggle/count on PA9/PA10,
 *       bypassing UART framing entirely -- see stage4_edge_test() below)
 */

#include "stm32f4xx_hal.h"
#include "limb_frame.h"

#ifndef BRINGUP_STAGE
#define BRINGUP_STAGE 3
#endif

/* This project has no stm32f4xx_it.c, so without this the startup file's
 * weak default (an infinite loop) handles SysTick -- HAL_Init() enables
 * that interrupt unconditionally, so the whole firmware would hang on the
 * first tick, 1 ms after boot. */
void SysTick_Handler(void) {
    HAL_IncTick();
}

#define LIMB_UART_BAUD 250000u /* architecture §2/§15.1 */

static UART_HandleTypeDef huart1;
static UART_HandleTypeDef huart2; /* debug console, ST-LINK VCP */

/* ---- clock: HSI 16 MHz direct, no PLL (simplicity over speed; this
 * firmware has no throughput need past a 250 kbaud UART) ---- */
static void SystemClock_Config(void) {
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};

    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    osc.HSIState = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    osc.PLL.PLLState = RCC_PLL_NONE;
    HAL_RCC_OscConfig(&osc);

    clk.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK |
                    RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV1;
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_0);
}

/* ---- microsecond delay via the M4 cycle counter -- HAL_Delay()'s 1 ms
 * SysTick granularity can't produce the ~10 us wake-ack pulse. ---- */
static void dwt_init(void) {
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static void delay_us(uint32_t us) {
    uint32_t start = DWT->CYCCNT;
    uint32_t ticks = (SystemCoreClock / 1000000u) * us;
    while ((DWT->CYCCNT - start) < ticks) {
    }
}

/* ---- GPIO ---- */
#define LED_PORT GPIOA
#define LED_PIN GPIO_PIN_5
#define BTN_PORT GPIOC
#define BTN_PIN GPIO_PIN_13
#define LINK_TX_PORT GPIOA
#define LINK_TX_PIN GPIO_PIN_9
#define LINK_RX_PORT GPIOA
#define LINK_RX_PIN GPIO_PIN_10

static void gpio_init_common(void) {
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();

    GPIO_InitTypeDef gi = {0};

    gi.Pin = LED_PIN;
    gi.Mode = GPIO_MODE_OUTPUT_PP;
    gi.Pull = GPIO_NOPULL;
    gi.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(LED_PORT, &gi);
    HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_RESET);

    gi.Pin = BTN_PIN;
    gi.Mode = GPIO_MODE_INPUT;
    gi.Pull = GPIO_NOPULL; /* Nucleo B1 has its own pull-up, idle high */
    HAL_GPIO_Init(BTN_PORT, &gi);
}

/* Drives PA9 as a plain GPIO output for the wake-ack / stage-2 pulse:
 * idle = high (mark, "no current" once wired through the current-sink
 * transistor), pulse = low (protocol §3's inverted OOK). */
static void link_tx_as_gpio(void) {
    GPIO_InitTypeDef gi = {0};
    gi.Pin = LINK_TX_PIN;
    gi.Mode = GPIO_MODE_OUTPUT_PP;
    gi.Pull = GPIO_NOPULL;
    gi.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(LINK_TX_PORT, &gi);
    HAL_GPIO_WritePin(LINK_TX_PORT, LINK_TX_PIN, GPIO_PIN_SET); /* idle */
}

static void wake_ack_pulse(void) {
    HAL_GPIO_WritePin(LINK_TX_PORT, LINK_TX_PIN, GPIO_PIN_RESET);
    delay_us(10);
    HAL_GPIO_WritePin(LINK_TX_PORT, LINK_TX_PIN, GPIO_PIN_SET);
}

/* ---- UART1 (limb link, AF7 on PA9/PA10) ---- */
static void link_uart_init(void) {
    GPIO_InitTypeDef gi = {0};
    __HAL_RCC_USART1_CLK_ENABLE();

    gi.Pin = LINK_TX_PIN | LINK_RX_PIN;
    gi.Mode = GPIO_MODE_AF_PP;
    gi.Pull = GPIO_PULLUP;
    gi.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gi.Alternate = GPIO_AF7_USART1;
    HAL_GPIO_Init(LINK_TX_PORT, &gi);

    huart1.Instance = USART1;
    huart1.Init.BaudRate = LIMB_UART_BAUD;
    huart1.Init.WordLength = UART_WORDLENGTH_8B;
    huart1.Init.StopBits = UART_STOPBITS_1;
    huart1.Init.Parity = UART_PARITY_NONE;
    huart1.Init.Mode = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling = UART_OVERSAMPLING_16;
    HAL_UART_Init(&huart1);
}

/* ---- UART2 (debug console -> ST-LINK VCP, PA2/PA3) ---- */
static void console_uart_init(void) {
    GPIO_InitTypeDef gi = {0};
    __HAL_RCC_USART2_CLK_ENABLE();

    gi.Pin = GPIO_PIN_2 | GPIO_PIN_3;
    gi.Mode = GPIO_MODE_AF_PP;
    gi.Pull = GPIO_PULLUP;
    gi.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gi.Alternate = GPIO_AF7_USART2;
    HAL_GPIO_Init(GPIOA, &gi);

    huart2.Instance = USART2;
    huart2.Init.BaudRate = 115200;
    huart2.Init.WordLength = UART_WORDLENGTH_8B;
    huart2.Init.StopBits = UART_STOPBITS_1;
    huart2.Init.Parity = UART_PARITY_NONE;
    huart2.Init.Mode = UART_MODE_TX_RX;
    huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart2.Init.OverSampling = UART_OVERSAMPLING_16;
    HAL_UART_Init(&huart2);
}

/* Avoid pulling in <string.h> just for one call's length. */
static size_t strlen_(const char *s) {
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static void console_put_u32(uint32_t v) {
    char buf[11];
    int i = (int)sizeof(buf);
    buf[--i] = '\0';
    if (v == 0) {
        buf[--i] = '0';
    } else {
        while (v > 0) {
            buf[--i] = (char)('0' + (v % 10));
            v /= 10;
        }
    }
    HAL_UART_Transmit(&huart2, (const uint8_t *)&buf[i], (uint16_t)(sizeof(buf) - 1 - (size_t)i), 100);
}

static void console_puts(const char *s) {
    HAL_UART_Transmit(&huart2, (const uint8_t *)s, (uint16_t)strlen_(s), 100);
}

/* ================= Stage 1: UART loopback ================= */
static void stage1_loopback(void) {
    console_puts("stage1: UART loopback (wire D8->D2)\r\n");
    static const uint8_t pattern[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    uint8_t rx[8];
    uint32_t ok = 0, fail = 0;
    uint32_t last_print = HAL_GetTick();

    for (;;) {
        /* One byte at a time, not a bulk Transmit() then Receive(): on a
         * real wire loopback the RX side receives each byte as it's sent,
         * concurrently with the blocking Transmit() call above it. A bulk
         * Receive() afterward starts polling only once all 8 bytes have
         * already landed and overwritten DR (1-byte deep) seven times
         * over, so it only ever sees the last byte and times out waiting
         * for the rest. */
        int match = 1;
        for (size_t i = 0; i < sizeof(pattern); i++) {
            HAL_UART_Transmit(&huart1, &pattern[i], 1, 50);
            if (HAL_UART_Receive(&huart1, &rx[i], 1, 50) != HAL_OK) {
                match = 0;
                break;
            }
        }
        if (match) {
            for (size_t i = 0; i < sizeof(pattern); i++) {
                if (rx[i] != pattern[i]) {
                    match = 0;
                    break;
                }
            }
        }
        if (match) {
            ok++;
        } else {
            fail++;
        }
        if (HAL_GetTick() - last_print >= 1000) {
            last_print = HAL_GetTick();
            console_puts("ok=");
            console_put_u32(ok);
            console_puts(" fail=");
            console_put_u32(fail);
            console_puts("\r\n");
        }
        HAL_GPIO_TogglePin(LED_PORT, LED_PIN);
        HAL_Delay(fail > 0 ? 50 : 200); /* fast blink on any mismatch so far */
    }
}

/* ================= Stage 2: current-pulse test ================= */
static void stage2_pulse_test(void) {
    link_tx_as_gpio();
    for (;;) {
        wake_ack_pulse();
        HAL_GPIO_TogglePin(LED_PORT, LED_PIN);
        HAL_Delay(1); /* ~1 ms idle between pulses, comfortably scope-able */
    }
}

/* ================= Stage 3: node mode ================= */
static int recv_byte(uint8_t *b, uint32_t timeout_ms) {
    return HAL_UART_Receive(&huart1, b, 1, timeout_ms) == HAL_OK;
}

static void build_reply(const limb_frame_t *req, limb_frame_t *rep) {
    rep->type = req->type;
    rep->frame_cnt = req->frame_cnt;
    switch (req->type) {
        case LIMB_TYPE_PING:
            rep->payload_len = 3;
            rep->payload[0] = 0x00; /* health: OK */
            rep->payload[1] = 0x00; /* fault flags: none */
            rep->payload[2] = 0x01; /* fw version: bring-up v1 */
            break;
        case LIMB_TYPE_CALIBRATE:
            rep->payload_len = 2;
            rep->payload[0] = 0x00; /* status: accepted */
            rep->payload[1] = 0x00; /* fault flags: none */
            /* Bring-up firmware does not drive a real probe pulse per
             * muscle yet -- no muscle hardware on this breadboard. */
            break;
        case LIMB_TYPE_SET: {
            uint16_t on_a = (uint16_t)(req->payload[0] | ((req->payload[1] & 0x7Fu) << 8));
            uint16_t on_b = (uint16_t)(req->payload[2] | ((req->payload[3] & 0x7Fu) << 8));
            int clamped = (on_a > 4000u) || (on_b > 4000u); /* 4.0 ms ceiling, FIRMWARE_NOTES.md */
            rep->payload_len = 1;
            rep->payload[0] = clamped ? 0x01 : 0x00; /* clamped : accepted */
            break;
        }
        default:
            rep->payload_len = 0;
            break;
    }
}

static void stage3_node(void) {
    console_puts("stage3: node mode\r\n");
    uint8_t buf[LIMB_FRAME_MAX];
    uint32_t seen = 0; /* recv_byte() got at least a TYPE byte */
    uint32_t good = 0; /* full frame parsed, CRC OK, reply sent */
    uint32_t last_print = HAL_GetTick();

    /* Real node power-up isn't modeled on this bench rig -- the wake
     * window (architecture §13.1 step 2) is a one-shot announce here, not
     * a continuous re-announce. This used to run every idle pass through
     * the loop below (every ~10 ms): link_tx_as_gpio()/link_uart_init()
     * each do several GPIO register writes (MODER/OTYPER/PUPDR/AFR) on
     * PA9, which is also the controller's RX line -- that churn was
     * injecting a steady stream of edges the controller's UART picked up
     * as spurious start bits, swamping the real reply with self-inflicted
     * noise. One announce at entry is enough; after that USART1 stays in
     * AF mode permanently. */
    link_tx_as_gpio();
    wake_ack_pulse();
    link_uart_init(); /* switches PA9/PA10 to USART1 AF7 for the rest of this function */

    for (;;) {
        if (!recv_byte(&buf[0], 5)) {
            if (HAL_GetTick() - last_print >= 1000) {
                last_print = HAL_GetTick();
                console_puts("seen=");
                console_put_u32(seen);
                console_puts(" good=");
                console_put_u32(good);
                console_puts("\r\n");
            }
            HAL_Delay(5);
            continue; /* no message this round -- try the next wake window */
        }
        seen++;
        uint8_t type = buf[0];
        uint8_t plen = limb_payload_len_for_type(type);
        size_t remaining = 1u + plen + 1u; /* frame_cnt, payload, crc */
        size_t got = 1;
        HAL_StatusTypeDef st = HAL_UART_Receive(&huart1, &buf[1], (uint16_t)remaining, 5);
        got += (st == HAL_OK) ? remaining : 0;

        limb_frame_t req, rep;
        if (got == 2u + plen + 1u && limb_frame_parse(buf, got, &req)) {
            good++;
            build_reply(&req, &rep);
            uint8_t out[LIMB_FRAME_MAX];
            size_t n = limb_frame_build(&rep, out);
            HAL_UART_Transmit(&huart1, out, (uint16_t)n, 20);
            HAL_GPIO_TogglePin(LED_PORT, LED_PIN); /* good frame indicator */
        }
        if (HAL_GetTick() - last_print >= 1000) {
            last_print = HAL_GetTick();
            console_puts("seen=");
            console_put_u32(seen);
            console_puts(" good=");
            console_put_u32(good);
            console_puts("\r\n");
        }
        HAL_Delay(5);
    }
}

/* ================= Stage 4: edge-count margin test =================
 * Bypasses UART framing entirely: PA9 (D8, link TX) is a free-running GPIO
 * output, toggled a fixed number of times at a chosen rate; PA10 (D2, link
 * RX) is a GPIO input with an EXTI interrupt that just counts every edge.
 * Comparing the far side's edge count against what was actually sent, at
 * increasing rates, finds the wire's real bandwidth margin independent of
 * any UART timing assumption. Mirrors the NanoR4 controller's own
 * board-NanoR4/Board/edge_test.c (D11/D12 via ICU IRQ3) so either board can
 * drive or count in either direction.
 *
 * Line-based text commands over the debug console (USART2):
 *   tx <count> <half_us>  -- toggle PA9 `count` times, `half_us` between
 *                            each transition; prints "tx done count=N"
 *   rxarm                 -- arm PA10's EXTI interrupt, counter reset to 0
 *   rxclr                 -- reset the counter to 0 without disarming
 *   rxget                 -- print "edges=N"
 */
#define EDGE_RX_PORT GPIOA
#define EDGE_RX_PIN GPIO_PIN_10

static volatile uint32_t edge_count;

void HAL_GPIO_EXTI_Callback(uint16_t pin) {
    if (pin == EDGE_RX_PIN) {
        edge_count++;
    }
}

void EXTI15_10_IRQHandler(void) {
    HAL_GPIO_EXTI_IRQHandler(EDGE_RX_PIN);
}

static int console_readline(char *buf, size_t max) {
    size_t n = 0;
    for (;;) {
        uint8_t c;
        if (HAL_UART_Receive(&huart2, &c, 1, HAL_MAX_DELAY) != HAL_OK) {
            continue;
        }
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            buf[n] = '\0';
            return (int)n;
        }
        if (n + 1 < max) {
            buf[n++] = (char)c;
        }
    }
}

static uint32_t parse_u32(const char **p) {
    while (**p == ' ') {
        (*p)++;
    }
    uint32_t v = 0;
    while (**p >= '0' && **p <= '9') {
        v = v * 10 + (uint32_t)(**p - '0');
        (*p)++;
    }
    return v;
}

static void edge_tx_burst(uint32_t count, uint32_t half_us) {
    GPIO_PinState lv = GPIO_PIN_RESET;
    for (uint32_t i = 0; i < count; i++) {
        lv = (lv == GPIO_PIN_RESET) ? GPIO_PIN_SET : GPIO_PIN_RESET;
        HAL_GPIO_WritePin(LINK_TX_PORT, LINK_TX_PIN, lv);
        delay_us(half_us);
    }
    console_puts("tx done count=");
    console_put_u32(count);
    console_puts("\r\n");
}

static void edge_rx_arm(void) {
    GPIO_InitTypeDef gi = {0};
    gi.Pin = EDGE_RX_PIN;
    gi.Mode = GPIO_MODE_IT_RISING_FALLING;
    gi.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(EDGE_RX_PORT, &gi);
    edge_count = 0;
    HAL_NVIC_SetPriority(EXTI15_10_IRQn, 5, 0);
    HAL_NVIC_EnableIRQ(EXTI15_10_IRQn);
    console_puts("armed\r\n");
}

static void stage4_edge_test(void) {
    console_puts("stage4: edge-count margin test\r\n");
    link_tx_as_gpio(); /* PA9 idle-high GPIO output, no UART involved */

    char line[32];
    for (;;) {
        console_readline(line, sizeof(line));
        const char *p = line;
        if (line[0] == 't' && line[1] == 'x') {
            p += 2;
            uint32_t count = parse_u32(&p);
            uint32_t half_us = parse_u32(&p);
            edge_tx_burst(count, half_us);
        } else if (line[0] == 'r' && line[1] == 'x' && line[2] == 'a') {
            edge_rx_arm();
        } else if (line[0] == 'r' && line[1] == 'x' && line[2] == 'c') {
            __disable_irq();
            edge_count = 0;
            __enable_irq();
            console_puts("cleared\r\n");
        } else if (line[0] == 'r' && line[1] == 'x' && line[2] == 'g') {
            __disable_irq();
            uint32_t v = edge_count;
            __enable_irq();
            console_puts("edges=");
            console_put_u32(v);
            console_puts("\r\n");
        } else {
            console_puts("?\r\n");
        }
    }
}

int main(void) {
    HAL_Init();
    SystemClock_Config();
    dwt_init();
    gpio_init_common();
    console_uart_init();

#if BRINGUP_STAGE == 1
    link_uart_init();
    stage1_loopback();
#elif BRINGUP_STAGE == 2
    stage2_pulse_test();
#elif BRINGUP_STAGE == 4
    stage4_edge_test();
#else
    stage3_node();
#endif

    for (;;) {
    }
}
