// nina_cli.c — CLI words exercising the NINA-W102 driver (nina_spi.c).
//
// Exploratory bring-up words, not wired into init_clocks()/main(): nina_init()
// blocks for ~760ms on its first call (see nina_spi.c), which is fine from an
// explicit CLI word but not something any main-line startup path should pay
// unconditionally.

#include <stdbool.h>
#include <stdint.h>

#include "hardware/timer.h"

#include "printers.h"
#include "nina_spi.h"
#include "nina_cli.h"

void nina_fw_cli(void) {
    char version[NINA_FW_VERSION_MAXLEN];
    if (!nina_get_fw_version(version)) {
        print("nina: no response (check wiring/module present)"); printCr();
        return;
    }
    print("nina firmware: "); print(version); printCr();
}

void nina_scan_cli(void) {
    if (!nina_start_scan()) {
        print("nina: scan request failed"); printCr();
        return;
    }

    // The module needs time to actually scan; poll a few times rather than
    // treating the first "0 networks" reply as final (it also means "scan
    // still running" — see nina_get_scan_results()'s header comment).
    char ssids[NINA_SCAN_MAXNUM][NINA_SSID_MAXLEN];
    uint8_t count = 0;
    bool ok = false;
    for (int attempt = 0; attempt < 10; attempt++) {
        ok = nina_get_scan_results(ssids, NINA_SCAN_MAXNUM, &count);
        if (ok && count > 0) break;
        busy_wait_ms(200);
    }

    if (!ok) {
        print("nina: scan read failed"); printCr();
        return;
    }
    if (count == 0) {
        print("nina: no networks found"); printCr();
        return;
    }
    for (uint8_t i = 0; i < count; i++) {
        print("  "); print(ssids[i]); printCr();
    }
}
