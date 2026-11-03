// board-NucleoG431/boot_check/main.c — the limb-bus self-check/copy-down
// stub for the STM32G431. See limb_board/SMA_Limb_Bus_Firmware_Update.md §4.
//
// Standalone: no HAL, no Robot, no TimbreOS. Runs on reset-default HSI
// (16 MHz, no PLL) -- it does a handful of flash reads/writes and a jump,
// nothing here needs real clock speed, and skipping any clock setup means
// there is no PLL wait loop that could hang this code forever (which would
// defeat its entire purpose). Lives permanently in the first two flash pages
// (BOOT_CHECK, 0x08000000-0x08000FFF); no update, ever, touches this region.
//
// Flash region map (STM32G431, 128 KB, uniform 2 KB pages) -- see
// STM32G431KB_APP.ld's header comment for the authoritative copy:
//   pages 0-1    0x08000000   4 KB  BOOT_CHECK   (this file)
//   page  2      0x08001000   2 KB  UPDATE_META
//   pages 3-32   0x08001800  60 KB  APP_LOWER    (active application)
//   pages 33-62  0x08010800  60 KB  APP_UPPER    (update staging)
//   page  63     0x0801F800   2 KB  spare

#include <stdint.h>

// STM32G431xx is passed via -D on the command line (Makefile); USE_HAL_DRIVER
// is deliberately NOT defined: register definitions only.
#include "stm32g4xx.h"

#define UPDATE_META_BASE 0x08001000U
#define UPDATE_META_PAGE 2U
#define APP_LOWER_BASE   0x08001800U
#define APP_SLOT_SIZE    (60U * 1024U)
#define APP_UPPER_BASE   0x08010800U
#define PAGE_SIZE        2048U

// Must match Robot/io/limb_bus/limb_bus_update.h exactly -- duplicated,
// not shared by #include, because this stub deliberately links against
// nothing outside this directory (see the design doc's §7 on why the
// stub is board-local even though its algorithm is portable).
#define LIMB_APP_HEADER_OFFSET 0x200U
#define LIMB_APP_HEADER_MAGIC  0x4C494D42U // 'LIMB'
#define LIMB_META_MAGIC        0x4C4D4554U // 'LMET'

typedef struct {
    uint32_t magic;
    uint32_t size;
    uint32_t crc32;
    uint32_t reserved;
} hdr_t;

// ── CRC32 (CRC-32/ISO-HDLC -- zlib/PKZIP/Ethernet's variant) ──────────────
static uint32_t crc32_raw(uint32_t crc, const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(crc & 1U)));
        }
    }
    return crc;
}

// CRC32 over [base, base+len) with the 4-byte field at [field_off,
// field_off+4) read as zero -- matches how the post-build patch script
// computes the value it writes into that same field.
static uint32_t crc32_skip_field(uint32_t base, uint32_t len, uint32_t field_off) {
    static const uint8_t zeros[4] = { 0, 0, 0, 0 };
    uint32_t crc = 0xFFFFFFFFU;
    crc = crc32_raw(crc, (const uint8_t *)base, field_off);
    crc = crc32_raw(crc, zeros, sizeof(zeros));
    uint32_t after = field_off + (uint32_t)sizeof(zeros);
    crc = crc32_raw(crc, (const uint8_t *)(base + after), len - after);
    return crc ^ 0xFFFFFFFFU;
}

// header_valid works on either app region (APP_LOWER or APP_UPPER) --
// same header shape, same offset, by construction.
static int header_valid(uint32_t region_base) {
    const hdr_t *h = (const hdr_t *)(region_base + LIMB_APP_HEADER_OFFSET);
    if (h->magic != LIMB_APP_HEADER_MAGIC) return 0;
    if (h->size == 0 || h->size > APP_SLOT_SIZE) return 0;
    uint32_t crc_field_off = LIMB_APP_HEADER_OFFSET + 8U; // offsetof(hdr_t, crc32)
    return crc32_skip_field(region_base, h->size, crc_field_off) == h->crc32;
}

static int meta_read(hdr_t *out) {
    const hdr_t *m = (const hdr_t *)UPDATE_META_BASE;
    if (m->magic != LIMB_META_MAGIC) return 0;
    *out = *m;
    return 1;
}

// ── Raw flash erase/program (no HAL) ──────────────────────────────────────
#define FLASH_KEY1 0x45670123U
#define FLASH_KEY2 0xCDEF89ABU

#define FLASH_SR_ERRORS (FLASH_SR_OPERR | FLASH_SR_PROGERR | FLASH_SR_WRPERR | FLASH_SR_PGAERR | \
                         FLASH_SR_SIZERR | FLASH_SR_PGSERR | FLASH_SR_MISERR | FLASH_SR_FASTERR | \
                         FLASH_SR_RDERR | FLASH_SR_OPTVERR)

static void flash_unlock(void) {
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = FLASH_KEY1;
        FLASH->KEYR = FLASH_KEY2;
    }
}

static void flash_lock(void) { FLASH->CR |= FLASH_CR_LOCK; }

static void flash_finish(void) {
    while (FLASH->SR & FLASH_SR_BSY) { }
    FLASH->SR = FLASH->SR & (FLASH_SR_ERRORS | FLASH_SR_EOP); // write-1-to-clear
}

// The caches are on at reset on the G4: reset them after anything that
// changed flash, or the verify below could read what was cached before.
static void flash_flush_caches(void) {
    uint32_t acr = FLASH->ACR;
    FLASH->ACR = acr & ~(FLASH_ACR_ICEN | FLASH_ACR_DCEN);
    FLASH->ACR |= FLASH_ACR_ICRST | FLASH_ACR_DCRST;
    FLASH->ACR &= ~(FLASH_ACR_ICRST | FLASH_ACR_DCRST);
    FLASH->ACR = acr;
}

static void flash_erase_page(uint32_t page) {
    flash_finish();
    FLASH->CR = (FLASH->CR & ~FLASH_CR_PNB) | (page << FLASH_CR_PNB_Pos) | FLASH_CR_PER;
    FLASH->CR |= FLASH_CR_STRT;
    flash_finish();
    FLASH->CR &= ~FLASH_CR_PER;
}

static void flash_erase_range(uint32_t addr, uint32_t len) {
    uint32_t first = (addr - FLASH_BASE) / PAGE_SIZE;
    uint32_t last  = (addr + len - 1U - FLASH_BASE) / PAGE_SIZE;
    for (uint32_t p = first; p <= last; p++) flash_erase_page(p);
}

// 64-bit double-word program: two consecutive 32-bit writes.
static void flash_program_dword(uint32_t addr, uint32_t lo, uint32_t hi) {
    flash_finish();
    FLASH->CR |= FLASH_CR_PG;
    *(volatile uint32_t *)addr = lo;
    *(volatile uint32_t *)(addr + 4U) = hi;
    flash_finish();
    FLASH->CR &= ~FLASH_CR_PG;
}

// len rounded up to a whole double word; the source's tail beyond the
// image is erased (0xFF), so what is copied there is harmless.
static void flash_copy(uint32_t dst, uint32_t src, uint32_t len) {
    for (uint32_t i = 0; i < len; i += 8U) {
        flash_program_dword(dst + i, *(const uint32_t *)(src + i), *(const uint32_t *)(src + i + 4U));
    }
}

static void meta_clear(void) {
    flash_unlock();
    flash_erase_page(UPDATE_META_PAGE);
    flash_lock();
    flash_flush_caches();
}

// ── Jump into the application ─────────────────────────────────────────────
static void boot_app(void) {
    SCB->VTOR = APP_LOWER_BASE;
    uint32_t sp = ((const uint32_t *)APP_LOWER_BASE)[0];
    uint32_t pc = ((const uint32_t *)APP_LOWER_BASE)[1];
    __asm volatile (
        "msr msp, %0 \n"
        "bx  %1      \n"
        :
        : "r" (sp), "r" (pc)
        :
    );
    for (;;) { }
}

// ── No valid app and no valid pending update: v1 "way out" is a visible
// fault indication, not a recovery listener (deferred, design doc §4.1).
// LD2 is PB8 on the NUCLEO-G431KB. ──────────────────────────────────────
static void fault_indication(void) {
    RCC->AHB2ENR |= RCC_AHB2ENR_GPIOBEN;
    GPIOB->MODER = (GPIOB->MODER & ~(3U << (8 * 2))) | (1U << (8 * 2)); // PB8 output
    for (;;) {
        GPIOB->ODR ^= (1U << 8);
        for (volatile uint32_t i = 0; i < 400000U; i++) { }
    }
}

void SystemInit(void) { /* reset-default HSI, no PLL -- see file header */ }

int main(void) {
    hdr_t meta;
    if (meta_read(&meta)) {
        if (header_valid(APP_UPPER_BASE)) {
            const hdr_t *uh = (const hdr_t *)(APP_UPPER_BASE + LIMB_APP_HEADER_OFFSET);
            if (uh->size == meta.size && uh->crc32 == meta.crc32) {
                flash_unlock();
                flash_erase_range(APP_LOWER_BASE, uh->size);
                flash_copy(APP_LOWER_BASE, APP_UPPER_BASE, uh->size);
                flash_lock();
                flash_flush_caches();
                if (header_valid(APP_LOWER_BASE)) {
                    meta_clear();
                    boot_app(); // does not return
                }
                // Write verify failed -- leave the pending record in
                // place so this retries on the next reset instead of
                // falling through to a possibly half-written APP_LOWER.
                fault_indication();
            } else {
                meta_clear(); // staged image no longer matches what was recorded
            }
        } else {
            meta_clear(); // no valid staged image despite a pending record
        }
    }

    if (header_valid(APP_LOWER_BASE)) {
        boot_app(); // does not return
    }

    fault_indication();
}
