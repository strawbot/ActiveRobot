// Board/limb_update_flash.c — raw flash erase/program/read for APP_UPPER and
// UPDATE_META on the STM32G431 (128 KB, single bank, 2 KB pages, 64-bit
// double-word programming), satisfying limb_bus_update_hw_t.
//
// Same register-level approach as boot_check/main.c, duplicated rather than
// shared: the stub is deliberately standalone (links against nothing outside
// its own directory) while this file runs under TimbreOS.
//
// What differs from a sector-erase/word-program part like the F4:
//   - Programming is by 64-bit double word, 8-byte aligned, and a double
//     word may be programmed only once between erases (ECC covers all 64
//     bits). So hw_write_range() reads each double word first: already equal
//     to what was asked → skipped (a retried chunk is harmless), erased →
//     programmed, anything else → refused.
//   - Erase is per 2 KB page (~22 ms each); there are no 16..128 KB sectors,
//     so APP_UPPER/UPDATE_META erase exactly what they cover.
//   - The caches must be reset after erase/program, or a read-back can see
//     the 0xFF it cached before the write.
//
// Known limitation, same as the F4 port: erase/program are synchronous and
// block the scheduler (and, on a single-bank part, stall every flash fetch,
// including ISRs, for the duration). The DMA ring keeps receiving meanwhile.
//
// Also here: limb_update_flash_selftest(), the `limb-selftest` CLI word,
// which drives the whole receiver (Begin/Chunk/End) from a synthetic image
// without needing the UART or a controller, and times it.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "stm32g4xx.h"

#include "tea.h"
#include "printers.h"

#include "limb_bus_update.h"
#include "limb_bus_update_receiver.h"
#include "limb_update_flash.h"

// See STM32G431KB_APP.ld's header comment for the authoritative map.
#define PAGE_SIZE        2048U
#define UPDATE_META_BASE 0x08001000U
#define UPDATE_META_PAGE 2U
#define APP_LOWER_BASE   0x08001800U
#define APP_SLOT_SIZE    (60U * 1024U)
#define APP_UPPER_BASE   0x08010800U

// Placeholder, same value the F446 node uses: no project-wide module-type
// enum exists yet (SMA_Limb_Bus_Protocol.md §8.4).
#define LIMB_MODULE_TYPE_BENCH 0x01U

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
static void flash_wait(void) { while (FLASH->SR & FLASH_SR_BSY) { } }

// Returns true if the last operation finished without any error flag.
static bool flash_finish(void) {
    flash_wait();
    uint32_t sr = FLASH->SR;
    FLASH->SR = sr & (FLASH_SR_ERRORS | FLASH_SR_EOP); // write-1-to-clear
    return (sr & FLASH_SR_ERRORS) == 0U;
}

// Reset both caches; each must be disabled while its reset bit is pulsed.
static void flash_flush_caches(void) {
    uint32_t acr = FLASH->ACR;
    FLASH->ACR = acr & ~(FLASH_ACR_ICEN | FLASH_ACR_DCEN);
    FLASH->ACR |= FLASH_ACR_ICRST | FLASH_ACR_DCRST;
    FLASH->ACR &= ~(FLASH_ACR_ICRST | FLASH_ACR_DCRST);
    FLASH->ACR = acr;
}

static bool flash_erase_page(uint32_t page) {
    flash_wait();
    FLASH->SR = FLASH->SR & (FLASH_SR_ERRORS | FLASH_SR_EOP);
    FLASH->CR = (FLASH->CR & ~FLASH_CR_PNB) | (page << FLASH_CR_PNB_Pos) | FLASH_CR_PER;
    FLASH->CR |= FLASH_CR_STRT;
    bool ok = flash_finish();
    FLASH->CR &= ~FLASH_CR_PER;
    return ok;
}

// Erase every page overlapping [addr, addr+len). addr must be page aligned
// (everything here is).
static bool flash_erase_abs_range(uint32_t addr, uint32_t len) {
    uint32_t first = (addr - FLASH_BASE) / PAGE_SIZE;
    uint32_t last  = (addr + len - 1U - FLASH_BASE) / PAGE_SIZE;
    for (uint32_t p = first; p <= last; p++) {
        if (!flash_erase_page(p)) return false;
    }
    return true;
}

// Program one 8-byte-aligned double word: two consecutive 32-bit writes.
static bool flash_program_dword(uint32_t addr, uint32_t lo, uint32_t hi) {
    const volatile uint32_t *cur = (const volatile uint32_t *)addr;
    if (cur[0] == lo && cur[1] == hi) return true;          // already there (retry)
    if (cur[0] != 0xFFFFFFFFU || cur[1] != 0xFFFFFFFFU) return false; // dirty

    flash_wait();
    FLASH->SR = FLASH->SR & (FLASH_SR_ERRORS | FLASH_SR_EOP);
    FLASH->CR |= FLASH_CR_PG;
    *(volatile uint32_t *)addr = lo;
    *(volatile uint32_t *)(addr + 4U) = hi;
    bool ok = flash_finish();
    FLASH->CR &= ~FLASH_CR_PG;
    return ok;
}

// Program len bytes at addr (8-byte aligned). A trailing 4 bytes are padded
// with 0xFF to fill the last double word.
static bool flash_program_bytes(uint32_t addr, const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; i += 8U) {
        uint32_t lo, hi = 0xFFFFFFFFU;
        memcpy(&lo, data + i, 4U);
        if (len - i >= 8U) memcpy(&hi, data + i + 4U, 4U);
        if (!flash_program_dword(addr + i, lo, hi)) return false;
    }
    return true;
}

static bool hw_erase_range(uint32_t offset, uint32_t len) {
    if (len == 0 || offset > APP_SLOT_SIZE || len > APP_SLOT_SIZE - offset) return false;
    flash_unlock();
    bool ok = flash_erase_abs_range(APP_UPPER_BASE + offset, len);
    flash_lock();
    flash_flush_caches();
    return ok;
}

static bool hw_write_range(uint32_t offset, const uint8_t *data, uint32_t len) {
    if (offset > APP_SLOT_SIZE || len > APP_SLOT_SIZE - offset) return false;
    // Double-word programming: offsets must be 8-byte aligned; length 4-byte
    // aligned (a final 4-byte tail is padded). The host sizes chunks to
    // flash boundaries already; this is the finer print.
    if ((offset % 8U) != 0U || (len % 4U) != 0U) return false;
    flash_unlock();
    bool ok = flash_program_bytes(APP_UPPER_BASE + offset, data, len);
    flash_lock();
    flash_flush_caches();
    return ok;
}

static bool hw_read_range(uint32_t offset, uint8_t *out, uint32_t len) {
    if (offset > APP_SLOT_SIZE || len > APP_SLOT_SIZE - offset) return false;
    memcpy(out, (const void *)(APP_UPPER_BASE + offset), len);
    return true;
}

static bool hw_read_meta(limb_update_meta_t *out) {
    memcpy(out, (const void *)UPDATE_META_BASE, sizeof(*out));
    return true;
}

static bool hw_erase_meta(void) {
    flash_unlock();
    bool ok = flash_erase_page(UPDATE_META_PAGE);
    flash_lock();
    flash_flush_caches();
    return ok;
}

static bool hw_write_meta_raw(const limb_update_meta_t *rec) {
    flash_unlock();
    bool ok = flash_program_bytes(UPDATE_META_BASE, (const uint8_t *)rec, sizeof(*rec));
    flash_lock();
    flash_flush_caches();
    return ok;
}

static const limb_bus_update_hw_t hw = {
    .erase_range = hw_erase_range,
    .write_range = hw_write_range,
    .read_range = hw_read_range,
    .read_meta = hw_read_meta,
    .erase_meta = hw_erase_meta,
    .write_meta_raw = hw_write_meta_raw,
    // Limits advertised to the sender (protocol §8.5). Programming 1 KiB
    // takes ~11 ms here (measured, §9.15) -- slower than the wire's 10.4 ms
    // at 1 Mbaud -- so a chunk's worth of work is ~11.5 ms with overhead.
    // Window 2: while one chunk programs (the consumer is blocked), the next
    // arrives into the 2 KiB DMA ring (1.06 KiB, fits); a third would not.
    .window = 2,
    .chunk_us = 11500,
};

void limb_update_flash_init(void) {
    limb_bus_update_receiver_bind_hw(&hw);
    limb_bus_update_receiver_init(APP_SLOT_SIZE, LIMB_MODULE_TYPE_BENCH);
}

// ── limb-selftest ─────────────────────────────────────────────────────────
//
// Drives limb_bus_update_begin/chunk/end with a synthetic 8 KiB image
// (deterministic bytes), in 1 KiB chunks like the real bus, and times each
// phase from the DWT cycle counter. Then checks the staged flash against the
// source and clears UPDATE_META again.
//
// The clean-up matters: END writes the pending-commit record, and with it
// present the boot stub would copy this synthetic image over the running
// app on the next reset. The test ends by erasing UPDATE_META itself.

#define TEST_IMAGE_SIZE 8192U
#define TEST_CHUNK      1024U

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(crc & 1U)));
    }
    return crc;
}

static uint32_t us_since(uint32_t t0) { return (uint32_t)SYS_TO_US((uint32_t)(sysTicks() - t0)); }

static void selftest_fail(const char *what) {
    print("limb-selftest FAIL: "); print(what); printCr();
}

void limb_update_flash_selftest(void) {
    static uint8_t image[TEST_IMAGE_SIZE];
    static uint8_t back[TEST_CHUNK];

    for (uint32_t i = 0; i < TEST_IMAGE_SIZE; i++) image[i] = (uint8_t)((i * 7U) ^ (i >> 8));
    // The whole-image CRC32 reads the header's crc32 field (offset 0x200+8)
    // as zero (limb_bus_update.h), so a synthetic image must have it zero.
    memset(image + LIMB_APP_HEADER_OFFSET + 8U, 0, 4U);
    uint32_t crc = ~crc32_update(0xFFFFFFFFU, image, TEST_IMAGE_SIZE);

    uint32_t token;
    uint32_t t0 = sysTicks();
    if (!limb_bus_update_begin(LIMB_MODULE_TYPE_BENCH, 1, TEST_IMAGE_SIZE, crc, &token)) {
        selftest_fail("begin refused"); return;
    }
    uint32_t t_begin = us_since(t0);

    uint32_t t_chunks = 0, t_worst = 0;
    for (uint32_t off = 0; off < TEST_IMAGE_SIZE; off += TEST_CHUNK) {
        t0 = sysTicks();
        if (!limb_bus_update_chunk(token, off, image + off, TEST_CHUNK)) {
            selftest_fail("chunk refused"); return;
        }
        uint32_t t = us_since(t0);
        t_chunks += t;
        if (t > t_worst) t_worst = t;
    }

    // A retried chunk (the controller never saw the ack) lands on already-
    // programmed double words: it must be accepted and leave them intact.
    if (!limb_bus_update_chunk(token, 0, image, TEST_CHUNK)) {
        selftest_fail("retry of chunk 0 refused"); return;
    }

    t0 = sysTicks();
    bool end_ok = limb_bus_update_end(token);
    uint32_t t_end = us_since(t0);

    // Whatever END said, leave UPDATE_META clean before anything else.
    hw_erase_meta();
    if (!end_ok) { selftest_fail("end: CRC check failed"); return; }

    for (uint32_t off = 0; off < TEST_IMAGE_SIZE; off += TEST_CHUNK) {
        hw_read_range(off, back, TEST_CHUNK);
        if (memcmp(back, image + off, TEST_CHUNK) != 0) { selftest_fail("read-back mismatch"); return; }
    }

    print("limb-selftest PASS -- 8 KiB staged and verified\n");
    print("  begin (erase "); printDec(APP_SLOT_SIZE / 1024U); print(" KiB): "); printDec(t_begin / 1000U); print(" ms\n");
    print("  8 chunks (program): "); printDec(t_chunks / 1000U); print(" ms total, ");
    printDec(t_worst / 1000U); print(" ms worst; ");
    printDec(t_chunks / 8U); print(" us per KiB\n");
    print("  end (crc32 + meta): "); printDec(t_end / 1000U); print(" ms\n");
    print("  UPDATE_META cleared\n");
}
