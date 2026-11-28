// Board/fs_hw_flash.c — see fs_hw_flash.h. Binds Robot/storage/fs to the
// upper 15M of this chip's QSPI flash; Robot/ knows nothing about RP2040,
// hardware_flash, or the Core0/Core1 split below.
//
// Unlike board-NanoR4's RA4M1 (single core, byte-addressable data flash,
// no concurrency hazard at all), this chip is dual-core and NOR, so this
// shim has two things NanoR4's doesn't:
//
// 1. Cross-core safety. Core0 and Core1 both execute continuously from
//    the SAME physical flash (TimbreOS's scheduler on Core0, the action
//    dispatch loop on Core1), and hardware_flash's flash_range_erase/
//    program are only safe for the CALLING core to use while flash-
//    resident -- they say nothing about the other one. Robot/storage/fs
//    calls erase_sector()/write() synchronously from wherever fs_* is
//    called (Core0, via a CLI word), so THIS shim -- not Robot/ -- is
//    what dispatches the actual flash_range_erase/program call to Core1
//    and parks Core0 via Board/flash_lockout.c for exactly its duration,
//    then returns the result synchronously, same contract fs_hw_t
//    promises. Core0 busy-waits for that (acceptable: it's parked by the
//    lockout for most of the wait anyway, and fs_* calls are already
//    synchronous, bounded, bench/boot-time operations, not something on
//    a real-time path).
//
// 2. Page-granular programming. Robot/storage/fs's write() contract
//    allows ANY (offset, length), down to a couple of bytes at a time
//    (see fs.c's directory/log commits) -- true on RA4M1's byte-
//    addressable data flash, not on this chip's NOR, where
//    flash_range_program only accepts whole, page-aligned
//    (FLASH_PAGE_SIZE, 256B) writes. hw_write() below covers an arbitrary
//    request with however many whole pages it spans, read-modify-write:
//    read the page's current content via XIP (safe -- Core0 reading
//    flash while nothing is erasing/programming it is an ordinary read,
//    no lockout needed), overlay the requested bytes, program the whole
//    page back. Safe under NOR's one-way (1->0) bit semantics ONLY
//    because Robot/storage/fs's own design (fs.h: "an append-only data
//    log... compacted on demand") never asks to rewrite already-
//    programmed bytes to different values outside of an erase_sector()
//    call first -- the untouched bytes in a read-modify-write page
//    reprogram to the same value they already hold, a no-op at the bit
//    level, not an attempt to set any bit back to 1.

#include <string.h>
#include "fs_hw_flash.h"
#include "fs.h"
#include "multicore.h"
#include "flash_lockout.h"
#include "hardware/flash.h"
#include "hardware/regs/addressmap.h"

#define FS_PARTITION_OFFSET (1u * 1024 * 1024)   // see memmap_activerobot.ld's ASSERT
#define FS_PARTITION_SIZE   (15u * 1024 * 1024)
#define FS_SECTOR_SIZE      FLASH_SECTOR_SIZE     // 4096
#define FS_LOCKOUT_TIMEOUT_MS 50                  // Core0's IRQ handler acks in microseconds

// Core0 -> Core1 request, and the result Core1 leaves for Core0 to
// collect -- plain shared state, not the inter-core FIFO's reply
// direction (Board/flash_lockout.c already claims that for the lockout
// handshake itself). Core0 is always the one who set these just before
// dispatching and the only one who reads op_done/op_ok, so there's
// nothing to race: by construction only one request is ever in flight.
static bool op_is_erase;
static uint32_t op_flash_offs;
static uint32_t op_len;
static uint8_t op_page_buf[FLASH_PAGE_SIZE]; // program source; unused for erase
static volatile bool op_done;
static volatile bool op_ok;

// Runs on Core1. The only place flash_range_erase/program are ever
// called from in this file -- flash_lockout's fixed roles require it.
static void core1_do_flash_op(void) {
    bool locked = flash_lockout_start(FS_LOCKOUT_TIMEOUT_MS);
    if (locked) {
        if (op_is_erase) flash_range_erase(op_flash_offs, op_len);
        else flash_range_program(op_flash_offs, op_page_buf, op_len);
        flash_lockout_end();
    }
    op_ok = locked;
    op_done = true;
}

// Runs on Core0 (wherever fs_* is called from). Busy-waits for Core1 --
// acceptable here; see this file's header for why.
static bool dispatch_to_core1(void) {
    op_done = false;
    multicore_fifo_push_blocking((uint32_t)core1_do_flash_op);
    while (!op_done) { }
    return op_ok;
}

static bool hw_erase_sector(uint32_t sector) {
    op_is_erase = true;
    op_flash_offs = FS_PARTITION_OFFSET + sector * FS_SECTOR_SIZE;
    op_len = FS_SECTOR_SIZE;
    return dispatch_to_core1();
}

static bool hw_write(uint32_t offset, const uint8_t *data, uint32_t len) {
    while (len > 0) {
        uint32_t page_off = offset & ~(uint32_t)(FLASH_PAGE_SIZE - 1);
        uint32_t in_page = offset - page_off;
        uint32_t chunk = FLASH_PAGE_SIZE - in_page;
        if (chunk > len) chunk = len;

        memcpy(op_page_buf, (const void *)(uintptr_t)(XIP_BASE + FS_PARTITION_OFFSET + page_off), FLASH_PAGE_SIZE);
        memcpy(op_page_buf + in_page, data, chunk);

        op_is_erase = false;
        op_flash_offs = FS_PARTITION_OFFSET + page_off;
        op_len = FLASH_PAGE_SIZE;
        if (!dispatch_to_core1()) return false;

        offset += chunk;
        data += chunk;
        len -= chunk;
    }
    return true;
}

// Reads go straight through the XIP memory map -- safe concurrently with
// whatever Core1 is doing, since a plain read isn't a write/erase.
static bool hw_read(uint32_t offset, uint8_t *data, uint32_t len) {
    memcpy(data, (const void *)(uintptr_t)(XIP_BASE + FS_PARTITION_OFFSET + offset), len);
    return true;
}

static const fs_hw_t g_fs_hw = {
    .sector_size = FS_SECTOR_SIZE,
    .sector_count = FS_PARTITION_SIZE / FS_SECTOR_SIZE,
    .erase_sector = hw_erase_sector,
    .write = hw_write,
    .read = hw_read,
};

void fs_hw_flash_init(void) {
    fs_bind_hw(&g_fs_hw);
}
