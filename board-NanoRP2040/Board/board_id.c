// board_id.c — which board is this? See board_id.h.
//
// board_serial() must run before any interrupt is enabled (see init_clocks(),
// which calls it first thing): it reads the RUID over the same QSPI bus as
// flash, which means flash is briefly taken out of XIP mode, and an ISR that
// executes from flash during that window would fault. Once this runs once,
// the result is cached, so later callers (e.g. the USB string-descriptor
// callback, which runs well after interrupts are on) never retouch flash.

#include <stdint.h>
#include <string.h>

#include "hardware/flash.h"

#include "printers.h"
#include "board_id.h"
#include "clocks.h"

// Serial number = "ActiveRobot" + 3 hex digits hashed (FNV-1a) from the
// RP2040's attached flash's factory-unique 64-bit RUID (flash_get_unique_id,
// see its own doc comment for why this also identifies the board 1:1). Same
// scheme as board-NanoR4's board_id.c, for the same reason: a fixed string
// serial makes several boards identical to the host (same VID/PID/serial —
// macOS then shows only one of them), and the full 64-bit ID is too long for
// macOS to use building the CDC node name (falls back to a location-based
// name instead of /dev/cu.usbmodem<serial><n>).
#define USB_SERIAL_UNIQ_DIGITS  3   // ~4000 boards before a collision matters on one bench

const char *board_serial(void) {
    static char serial[sizeof("ActiveRobot") + USB_SERIAL_UNIQ_DIGITS];
    if (serial[0] == '\0') {
        uint8_t uid[FLASH_UNIQUE_ID_SIZE_BYTES];
        flash_get_unique_id(uid);
        uint32_t h = 2166136261u;                       // FNV-1a
        for (unsigned i = 0; i < sizeof(uid); i++) {
            h = (h ^ uid[i]) * 16777619u;
        }
        memcpy(serial, "ActiveRobot", sizeof("ActiveRobot") - 1);
        h ^= h >> 12 ^ h >> 24;                         // fold so low bits carry the whole hash
        for (unsigned i = 0; i < USB_SERIAL_UNIQ_DIGITS; i++) {
            serial[sizeof("ActiveRobot") - 1 + i] = "0123456789ABCDEF"[(h >> (4 * (USB_SERIAL_UNIQ_DIGITS - 1 - i))) & 0xF];
        }
    }
    return serial;
}

#define WHOAMI_SECONDS 10

void whoami(void) {
    print(board_serial());
    print("  LED flashing fast for "); printDec(WHOAMI_SECONDS); print("s"); printCr();
    blink_identify(WHOAMI_SECONDS);
}
