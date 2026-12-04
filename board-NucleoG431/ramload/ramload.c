// board-NucleoG431/ramload/ramload.c — RAM mini-loader for the STM32G431 (stage 2 of the bus loader).
//
// Written into SRAM2 at 0x20004000 by the ROM bootloader (Write Memory) and started with Go. Runs
// from RAM with nothing else: no startup code, no libc, interrupts off. Protocol: Robot/io/stm_loader/ramload_proto.h.
//
// Build-time options (-D): STUB_USART 1 (PA9/PA10, the limb bus) or 2 (PA2/PA3, the Nucleo's ST-LINK VCP),
// STUB_BAUD, STUB_TXINV (1 = the node app's analog-bus polarity: PA9 idles low).

#include <stdint.h>

#include "stm32g431xx.h"
#include "../../Robot/io/stm_loader/ramload_proto.h"

#ifndef STUB_USART
#define STUB_USART 1
#endif
#ifndef STUB_BAUD
#define STUB_BAUD 100000U
#endif
#ifndef STUB_TXINV
#define STUB_TXINV 1
#endif

#if STUB_USART == 1
#define UART USART1
#define UART_TXPIN 9U
#define UART_RXPIN 10U
#elif STUB_USART == 2
#define UART USART2
#define UART_TXPIN 2U
#define UART_RXPIN 3U
#else
#error STUB_USART
#endif

#define FCLK 16000000UL // HSI16
#define IDLE_LOOPS 120000U // inter-byte timeout while inside a frame (~20-30 ms)

#ifdef STUB_MARK
#define MARK(n) (*(volatile uint32_t *)0x20005000UL = 0xC0DE0000UL | (n))
#else
#define MARK(n) ((void)0)
#endif

static uint8_t g_buf[RL_MAX_PAYLOAD + 8U];

void Reset_Handler(void) __attribute__((noreturn, used));

// SP, then the reset vector: what the ROM loader's Go reads from the start address.
__attribute__((section(".isr_vector"), used)) static const uint32_t vectors[2] = {
    0x20005800UL, (uint32_t)&Reset_Handler,
};

static void uart_init(void) {
    RCC->CR |= RCC_CR_HSION;
    while (!(RCC->CR & RCC_CR_HSIRDY)) {}
    RCC->ICSCR = (RCC->ICSCR & ~(0x7FUL << 24)) | (64UL << 24); // the ROM loader leaves HSITRIM at 80 (HSI ~5% fast); back to the default
    MARK(2);
    RCC->CFGR = 1U; // SW = HSI16, every prescaler /1
    while (((RCC->CFGR >> 2) & 3U) != 1U) {}
    MARK(3);
    FLASH->ACR = 0U; // no wait states at 16 MHz, caches and prefetch off (we read flash right after writing it)

    RCC->AHB2ENR |= RCC_AHB2ENR_GPIOAEN;
#if STUB_USART == 1
    RCC->APB2ENR |= RCC_APB2ENR_USART1EN;
    RCC->APB2RSTR |= RCC_APB2RSTR_USART1RST;
    RCC->APB2RSTR &= ~RCC_APB2RSTR_USART1RST;
#else
    RCC->APB1ENR1 |= RCC_APB1ENR1_USART2EN;
    RCC->APB1RSTR1 |= RCC_APB1RSTR1_USART2RST;
    RCC->APB1RSTR1 &= ~RCC_APB1RSTR1_USART2RST;
#endif
    RCC->CCIPR &= ~0xFU; // USART1/2 kernel clock = PCLK

    // both pins: alternate function 7
    GPIOA->MODER = (GPIOA->MODER & ~((3UL << (2 * UART_TXPIN)) | (3UL << (2 * UART_RXPIN)))) |
                   (2UL << (2 * UART_TXPIN)) | (2UL << (2 * UART_RXPIN));
    GPIOA->OSPEEDR |= (3UL << (2 * UART_TXPIN));
    GPIOA->OTYPER &= ~(1UL << UART_TXPIN);
#if STUB_USART == 1
    GPIOA->AFR[1] = (GPIOA->AFR[1] & ~((0xFUL << 4) | (0xFUL << 8))) | (7UL << 4) | (7UL << 8);
    GPIOA->PUPDR &= ~((3UL << (2 * UART_TXPIN)) | (3UL << (2 * UART_RXPIN))); // bus: no pull on PA10
#else
    GPIOA->AFR[0] = (GPIOA->AFR[0] & ~((0xFUL << 8) | (0xFUL << 12))) | (7UL << 8) | (7UL << 12);
    GPIOA->PUPDR = (GPIOA->PUPDR & ~(3UL << (2 * UART_RXPIN))) | (1UL << (2 * UART_RXPIN));
#endif

    UART->CR1 = 0U;
    UART->CR2 = STUB_TXINV ? USART_CR2_TXINV : 0U;
    UART->CR3 = USART_CR3_ONEBIT; // sample each bit once, mid-bit: more tolerant of the bus's pulse shrink
    UART->BRR = (FCLK + STUB_BAUD / 2U) / STUB_BAUD;
    UART->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
    MARK(4);
}

static void tx(uint8_t b) {
    while (!(UART->ISR & USART_ISR_TXE)) {}
    UART->TDR = b;
}

static void tx_done(void) {
    while (!(UART->ISR & USART_ISR_TC)) {}
}

static void rx_clear_errors(void) {
    UART->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF;
}

// Next byte; wait forever if idle_forever, else give up after IDLE_LOOPS. 1 = got one.
static int rx(uint8_t *b, int idle_forever) {
    uint32_t n = IDLE_LOOPS;
    for (;;) {
        uint32_t isr = UART->ISR;
        if (isr & (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE)) { rx_clear_errors(); }
        if (isr & USART_ISR_RXNE) {
            *b = (uint8_t)UART->RDR;
            return 1;
        }
        if (!idle_forever && --n == 0U) { return 0; }
    }
}

static uint32_t rd32(const uint8_t *p) { return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

// ── flash ─────────────────────────────────────────────────────────────────
#define FL_ERRORS 0xC3FAUL // OPERR PROGERR WRPERR PGAERR SIZERR PGSERR MISERR FASTERR RDERR OPTVERR

static void fl_unlock(void) {
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123UL;
        FLASH->KEYR = 0xCDEF89ABUL;
    }
}

static int fl_wait(void) {
    while (FLASH->SR & FLASH_SR_BSY) {}
    uint32_t e = FLASH->SR & FL_ERRORS;
    FLASH->SR = e | FLASH_SR_EOP;
    return e != 0U;
}

static int fl_erase_page(uint32_t page) {
    fl_wait();
    FLASH->CR = FLASH_CR_PER | (page << FLASH_CR_PNB_Pos);
    FLASH->CR |= FLASH_CR_STRT;
    int bad = fl_wait();
    FLASH->CR = 0U;
    return bad;
}

static int fl_prog_dword(uint32_t addr, uint32_t w0, uint32_t w1) {
    fl_wait();
    FLASH->CR = FLASH_CR_PG;
    *(volatile uint32_t *)addr = w0;
    *(volatile uint32_t *)(addr + 4U) = w1;
    int bad = fl_wait();
    FLASH->CR = 0U;
    return bad;
}

static int in_flash(uint32_t addr, uint32_t len) {
    return addr >= RL_FLASH_BASE && addr < RL_FLASH_END && len <= RL_FLASH_END - addr;
}

// ── commands ──────────────────────────────────────────────────────────────
static uint8_t g_rep[8];
static uint8_t g_rep_len;
static int g_after; // 0 none, 1 boot, 2 reset

static uint8_t do_cmd(uint8_t cmd, const uint8_t *p, uint16_t len) {
    g_rep_len = 0;
    switch (cmd) {
    case RL_PING:
        g_rep[0] = RL_VERSION; g_rep[1] = 0x68; g_rep[2] = 0x04; g_rep_len = 3;
        return RL_OK;
    case RL_ERASE: {
        if (len != 5U) { return RL_ERR_ARG; }
        uint32_t a = rd32(p), n = p[4];
        if ((a & 0x7FFU) || n == 0U || !in_flash(a, n * 2048U)) { return RL_ERR_RANGE; }
        fl_unlock();
        for (uint32_t i = 0; i < n; i++) {
            if (fl_erase_page(((a - RL_FLASH_BASE) >> 11) + i)) { return RL_ERR_FLASH; }
        }
        return RL_OK;
    }
    case RL_WRITE: {
        if (len < 12U || ((len - 4U) & 7U)) { return RL_ERR_ARG; }
        uint32_t a = rd32(p), n = len - 4U;
        if ((a & 7U) || !in_flash(a, n)) { return RL_ERR_RANGE; }
        fl_unlock();
        for (uint32_t i = 0; i < n; i += 8U) {
            uint32_t w0 = rd32(&p[4U + i]), w1 = rd32(&p[8U + i]);
            volatile uint32_t *f = (volatile uint32_t *)(a + i);
            if (f[0] == w0 && f[1] == w1) { continue; } // already there (a resent block)
            if (fl_prog_dword(a + i, w0, w1)) { return RL_ERR_FLASH; }
            if (f[0] != w0 || f[1] != w1) { return RL_ERR_FLASH; }
        }
        return RL_OK;
    }
    case RL_CRC32: {
        if (len != 8U) { return RL_ERR_ARG; }
        uint32_t a = rd32(p), n = rd32(&p[4]);
        if (!in_flash(a, n)) { return RL_ERR_RANGE; }
        uint32_t c = rl_crc32_update(0xFFFFFFFFUL, (const uint8_t *)a, n) ^ 0xFFFFFFFFUL;
        g_rep[0] = (uint8_t)c; g_rep[1] = (uint8_t)(c >> 8); g_rep[2] = (uint8_t)(c >> 16); g_rep[3] = (uint8_t)(c >> 24);
        g_rep_len = 4;
        return RL_OK;
    }
    case RL_BOOT: {
        fl_unlock();
        if (FLASH->CR & FLASH_CR_OPTLOCK) {
            FLASH->OPTKEYR = 0x08192A3BUL;
            FLASH->OPTKEYR = 0x4C5D6E7FUL;
        }
        FLASH->OPTR = (FLASH->OPTR & ~FLASH_OPTR_nSWBOOT0) | FLASH_OPTR_nBOOT0;
        FLASH->CR |= FLASH_CR_OPTSTRT;
        if (fl_wait()) { return RL_ERR_FLASH; }
        g_after = 1;
        return RL_OK;
    }
    case RL_RESET:
        g_after = 2;
        return RL_OK;
    default:
        return RL_ERR_CMD;
    }
}

static void reply(uint8_t cmd, uint8_t status) {
    uint8_t hdr[3] = { cmd, status, g_rep_len };
    uint16_t crc = rl_crc16(0xFFFFU, hdr, 3U);
    crc = rl_crc16(crc, g_rep, g_rep_len);
    tx(RL_SYNC_REP);
    for (int i = 0; i < 3; i++) { tx(hdr[i]); }
    for (uint32_t i = 0; i < g_rep_len; i++) { tx(g_rep[i]); }
    tx((uint8_t)crc);
    tx((uint8_t)(crc >> 8));
    tx_done();
}

void Reset_Handler(void) {
    MARK(1);
    __asm volatile("cpsid i");
#ifdef STUB_MIN
    for (;;) {}
#endif
    uart_init();
#ifdef STUB_BEACON
    MARK(5);
    for (;;) {
        tx('R'); MARK(6);
#ifdef STUB_MARK
        volatile uint32_t *d = (volatile uint32_t *)0x20005008UL;
        d[0] = UART->CR1; d[1] = UART->CR2; d[2] = UART->CR3; d[3] = UART->BRR; d[4] = UART->ISR;
        d[5] = GPIOA->MODER; d[6] = GPIOA->AFR[0]; d[7] = RCC->CFGR; d[8] = RCC->APB1ENR1; d[9] = RCC->CCIPR;
        d[11] = RCC->ICSCR; d[12] = RCC->CR; d[10]++;
#endif
        for (volatile uint32_t i = 0; i < 200000U; i++) {}
    }
#endif
    for (;;) {
        uint8_t b, cmd, lo, hi;
        if (!rx(&b, 1) || b != RL_SYNC_REQ) { continue; }
        if (!rx(&cmd, 0) || !rx(&lo, 0) || !rx(&hi, 0)) { continue; }
        uint16_t len = (uint16_t)(lo | ((uint16_t)hi << 8));
        if (len > RL_MAX_PAYLOAD) { continue; }
        int ok = 1;
        for (uint16_t i = 0; i < len && ok; i++) { ok = rx(&g_buf[i], 0); }
        uint8_t c0, c1;
        if (!ok || !rx(&c0, 0) || !rx(&c1, 0)) { continue; }
        uint8_t h[3] = { cmd, lo, hi };
        uint16_t crc = rl_crc16(0xFFFFU, h, 3U);
        crc = rl_crc16(crc, g_buf, len);
        if (crc != (uint16_t)(c0 | ((uint16_t)c1 << 8))) { continue; }
        uint8_t st = do_cmd(cmd, g_buf, len);
        reply(cmd, st);
        if (g_after == 1) { FLASH->CR |= FLASH_CR_OBL_LAUNCH; }
        if (g_after == 2) { NVIC_SystemReset(); }
    }
}
