// nina_spi.c — Nano RP2040 Connect NINA-W102 Wi-Fi/BT module driver.
//
// ── Pinout (confirmed from Arduino's own sources, not guessed) ─────────────
//
// The pico-sdk board header this port uses
// (pico-sdk/boards/include/boards/arduino_nano_rp2040_connect.h) only
// documents the *exposed* SPI0/I2C0 header pins — it says nothing about the
// NINA module, which is wired to separate, dedicated GPIOs entirely. The
// real wiring comes from Arduino's own ArduinoCore-mbed variant for this
// board (not vendored into this repo — fetched to confirm, cross-checked
// against two independent files that both have to agree for any of this to
// work):
//
//   variants/NANO_RP2040_CONNECT/pins_arduino.h   (SPIWIFI_SS/_ACK/_RESET,
//                                                   NINA_GPIO0, as Arduino
//                                                   pin numbers; SPIWIFI==SPI1)
//   variants/NANO_RP2040_CONNECT/variant.cpp      (g_APinDescription[]: maps
//                                                   each Arduino pin number
//                                                   to its real RP2040 GPIO,
//                                                   e.g. D26 -> p9 -> GPIO9)
//
// Resolving Arduino pin numbers to RP2040 GPIOs via variant.cpp's table:
//
//   signal                  Arduino pin   RP2040 GPIO
//   SPI1 SCK                D29           GPIO14
//   SPI1 MOSI (COPI)        D28           GPIO11
//   SPI1 MISO (CIPO)        D25           GPIO8
//   SPIWIFI_SS  (chip sel)  D26           GPIO9
//   SPIWIFI_ACK (handshake) D27           GPIO10
//   SPIWIFI_RESET (RESETN)  D24           GPIO3
//   NINA_GPIO0              D20           GPIO2
//
// None of these overlap board-NanoRP2040's current usage (LED on GPIO6,
// hardware Timer, USB) or the pico-sdk default-header pins (SPI0 on
// GPIO4/6/7, I2C0 on GPIO12/13) — confirmed free, nothing to share or
// contend with this pass.
//
// ── Protocol ─────────────────────────────────────────────────────────────
//
// The NINA module's firmware speaks the same SPI command/response protocol
// implemented by Arduino's Arduino_SpiNINA library (the low-level transport
// WiFiNINA/ArduinoBLE both sit on top of — WiFiNINA's library.properties
// lists `depends=Arduino_SpiNINA`; its own src/utility/wifi_drv.cpp pulls in
// `spi_drv.h` from there). Read from upstream source, not inferred:
//
//   arduino-libraries/Arduino_SpiNINA  src/spi_drv.cpp, src/spi_drv.h,
//                                      src/spi_types.h   (framing + handshake)
//   arduino-libraries/WiFiNINA         src/utility/wifi_spi.h   (command IDs)
//                                      src/utility/wifi_drv.cpp (command use)
//
// Frame shape (spi_drv.cpp's own comment, reproduced exactly):
//   | START_CMD | C/R+CMD | N.PARAM | PARAM LEN | PARAM | .. | END_CMD |
//   |   8 bit   |  8 bit  |  8 bit  |   8 bit   | nbytes | .. |  8 bit |
// A reply sets the top bit of the CMD byte (REPLY_FLAG). ERR_CMD can appear
// in place of START_CMD to abort a transfer early (not handled specially
// here yet — see nina_wait_start() below).
//
// Handshake: SPIWIFI_ACK is a genuine bidirectional ready line, not just a
// busy flag — LOW means "module idle, not mid-transaction", HIGH means
// "module has latched the chip-select and is ready to shift this phase's
// bytes". Both the command phase and the reply phase go through their own
// select/wait-ACK-high/transfer/deselect/wait-ACK-low cycle (see
// Arduino_SpiNINA's WAIT_FOR_SLAVE_SELECT() macro and spiSlaveSelect()).
//
// Reset sequence (SpiDrv::begin()): NINA_GPIO0 is an ESP32 boot-mode strap —
// driven HIGH for the whole reset pulse so the module boots its normal
// flash firmware rather than its UART bootloader, then driven LOW and
// switched to an input afterward, becoming a (separate, informational)
// "data ready" poll line, not reused here. The 750ms post-reset delay is
// the module's own measured boot time in the upstream driver — not a
// guess, kept as-is since there's no cheaper way to know the module is
// actually up.
//
// 8 MHz / MSB-first / SPI_MODE0 (CPOL=0, CPHA=0) matches spiSlaveSelect()'s
// SPISettings(8000000, MSBFIRST, SPI_MODE0).
//
// ── Scope of this pass ───────────────────────────────────────────────────
//
// Reset/handshake + firmware-version readback + Wi-Fi scan only. No
// station/AP connect, no TCP/UDP sockets, no lwIP netif, no BLE — see board
// CLAUDE.md's "Deliberately not ported yet" list for what's left and why.

#include <string.h>

#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "hardware/timer.h"

#include "nina_spi.h"

#define NINA_SCK_PIN    14
#define NINA_MOSI_PIN   11
#define NINA_MISO_PIN   8
#define NINA_SS_PIN     9
#define NINA_ACK_PIN    10
#define NINA_RESETN_PIN 3
#define NINA_GPIO0_PIN  2

#define NINA_SPI        spi1
#define NINA_SPI_HZ     8000000u

#define NINA_START_CMD   0xE0
#define NINA_END_CMD     0xEE
#define NINA_ERR_CMD     0xEF
#define NINA_REPLY_FLAG  0x80
#define NINA_DUMMY       0xFF

#define NINA_CMD_GET_FW_VERSION    0x37
#define NINA_CMD_START_SCAN_NETWORKS 0x36
#define NINA_CMD_SCAN_NETWORKS     0x27

// Upstream's own 5ms/1000-"char" timeouts (spi_drv.cpp's spiSlaveSelect(),
// wifi_spi.h's TIMEOUT_CHAR) are about bounding a dead module, not tuning
// performance, so matching the shape (a bounded poll) matters more than
// matching the exact numbers.
#define NINA_SELECT_TIMEOUT_US   5000
#define NINA_READY_TIMEOUT_US    5000
#define NINA_CHAR_TIMEOUT_LOOPS  10000

static bool nina_initialized = false;

static uint8_t nina_transfer(uint8_t data) {
    uint8_t rx;
    spi_write_read_blocking(NINA_SPI, &data, &rx, 1);
    return rx;
}

static void nina_select(void) {
    gpio_put(NINA_SS_PIN, 0);
    uint32_t start = time_us_32();
    while (gpio_get(NINA_ACK_PIN) != 1) {
        if ((time_us_32() - start) > NINA_SELECT_TIMEOUT_US) break;
    }
}

static void nina_deselect(void) {
    gpio_put(NINA_SS_PIN, 1);
}

// Blocks until the module reports idle (ACK low), or NINA_READY_TIMEOUT_US
// elapses. Upstream's own waitForSlaveReady() has no timeout here — but
// that is only safe because Arduino's WiFiNINA always calls this after a
// synchronous SpiDrv::begin() reset that's known to have succeeded. This
// driver's nina_init() has no such guarantee (no hardware present, or a
// module that never pulls ACK low after reset), and TimbreOS's own
// invariant is stricter still: no command may block the scheduler forever
// (top-level CLAUDE.md System Model). Confirmed live: nina-scan run with no
// prior successful handshake hung here indefinitely and took the board down
// with it. Returns false on timeout so every caller can report a clean
// failure instead.
static bool nina_wait_ready(void) {
    uint32_t start = time_us_32();
    while (gpio_get(NINA_ACK_PIN) != 0) {
        if ((time_us_32() - start) > NINA_READY_TIMEOUT_US) return false;
    }
    return true;
}

// Reads bytes until one equals waitChar, or NINA_CHAR_TIMEOUT_LOOPS bytes
// have gone by. Returns false (and lets the caller abort the transaction)
// on timeout or on an ERR_CMD byte appearing instead.
static bool nina_wait_for_byte(uint8_t want) {
    for (int i = 0; i < NINA_CHAR_TIMEOUT_LOOPS; i++) {
        uint8_t c = nina_transfer(NINA_DUMMY);
        if (c == NINA_ERR_CMD) return false;
        if (c == want) return true;
    }
    return false;
}

// Drives RESETN low, before anything else touches this module's pins --
// left untouched at boot (gpio_init() is never called on RESETN until
// nina_init() runs), it floats, and this module can power up and run on
// its own, sharing SPI1's pins and drawing current/RF for no reason while
// the voice-command pipeline (which doesn't use NINA at all) is running on
// both cores. Safe to call before nina_init(): that function starts its
// own reset pulse by driving RESETN low again (already low, a no-op)
// before releasing it high to actually boot the module, so nothing here
// conflicts with nina-fw/nina-scan working later if they're ever used.
void nina_hold_in_reset(void) {
    gpio_init(NINA_RESETN_PIN);
    gpio_set_dir(NINA_RESETN_PIN, true);
    gpio_put(NINA_RESETN_PIN, 0);
}

void nina_init(void) {
    if (nina_initialized) return;

    gpio_init(NINA_SS_PIN);
    gpio_set_dir(NINA_SS_PIN, true);
    gpio_init(NINA_ACK_PIN);
    gpio_set_dir(NINA_ACK_PIN, false);
    gpio_init(NINA_RESETN_PIN);
    gpio_set_dir(NINA_RESETN_PIN, true);
    gpio_init(NINA_GPIO0_PIN);
    gpio_set_dir(NINA_GPIO0_PIN, true);

    gpio_put(NINA_GPIO0_PIN, 1);   // boot-mode strap: HIGH = boot normal flash firmware
    gpio_put(NINA_SS_PIN, 1);
    gpio_put(NINA_RESETN_PIN, 0);
    busy_wait_ms(10);
    gpio_put(NINA_RESETN_PIN, 1);
    busy_wait_ms(750);             // module's own measured boot time (see file header)

    gpio_put(NINA_GPIO0_PIN, 0);
    gpio_set_dir(NINA_GPIO0_PIN, false);   // now a (unused here) data-ready poll line

    spi_init(NINA_SPI, NINA_SPI_HZ);
    gpio_set_function(NINA_SCK_PIN, GPIO_FUNC_SPI);
    gpio_set_function(NINA_MOSI_PIN, GPIO_FUNC_SPI);
    gpio_set_function(NINA_MISO_PIN, GPIO_FUNC_SPI);

    nina_initialized = true;
}

// Sends a zero-parameter command frame: START_CMD, cmd, numParam=0, END_CMD
// (matches SpiDrv::sendCmd() when numParam==0). Returns false, without
// touching chip-select, if the module never reports ready.
static bool nina_send_cmd0(uint8_t cmd) {
    if (!nina_wait_ready()) return false;
    nina_select();
    nina_transfer(NINA_START_CMD);
    nina_transfer(cmd);
    nina_transfer(0);
    nina_transfer(NINA_END_CMD);
    nina_deselect();
    return true;
}

// Reads back a single-parameter reply for `cmd` (the shape every command
// used in this pass replies with): START_CMD, cmd|REPLY_FLAG, numParam(==1),
// paramLen, paramLen data bytes, END_CMD. Copies up to cap bytes into out;
// *len gets the module's reported length (which may exceed cap — truncated,
// never overrun).
static bool nina_read_reply_1param(uint8_t cmd, uint8_t *out, uint8_t cap,
                                    uint8_t *len) {
    bool ok = false;
    if (!nina_wait_ready()) return false;
    nina_select();
    do {
        if (!nina_wait_for_byte(NINA_START_CMD)) break;
        if (nina_transfer(NINA_DUMMY) != (uint8_t)(cmd | NINA_REPLY_FLAG)) break;
        if (nina_transfer(NINA_DUMMY) != 1) break;   // numParam
        uint8_t plen = nina_transfer(NINA_DUMMY);
        for (uint8_t i = 0; i < plen; i++) {
            uint8_t b = nina_transfer(NINA_DUMMY);
            if (i < cap) out[i] = b;
        }
        *len = plen;
        ok = (nina_transfer(NINA_DUMMY) == NINA_END_CMD);
    } while (0);
    nina_deselect();
    return ok;
}

bool nina_get_fw_version(char out[NINA_FW_VERSION_MAXLEN]) {
    nina_init();

    if (!nina_send_cmd0(NINA_CMD_GET_FW_VERSION)) return false;

    uint8_t len = 0;
    uint8_t buf[NINA_FW_VERSION_MAXLEN] = {0};
    if (!nina_read_reply_1param(NINA_CMD_GET_FW_VERSION, buf,
                                 sizeof(buf) - 1, &len)) {
        return false;
    }
    if (len > sizeof(buf) - 1) len = sizeof(buf) - 1;
    memcpy(out, buf, len);
    out[len] = '\0';
    return true;
}

bool nina_start_scan(void) {
    nina_init();

    if (!nina_send_cmd0(NINA_CMD_START_SCAN_NETWORKS)) return false;

    uint8_t len = 0;
    uint8_t status = 0;
    if (!nina_read_reply_1param(NINA_CMD_START_SCAN_NETWORKS, &status, 1,
                                 &len)) {
        return false;
    }
    // WiFiDrv::startScanNetworks() treats any non-WL_FAILURE(-1/0xFF) byte
    // as success; mirrored here without pulling in wl_definitions.h's full
    // status enum, which this pass otherwise has no use for.
    return status != 0xFF;
}

bool nina_get_scan_results(char ssids[][NINA_SSID_MAXLEN], uint8_t max,
                            uint8_t *count) {
    nina_init();

    if (!nina_send_cmd0(NINA_CMD_SCAN_NETWORKS)) return false;

    bool ok = false;
    if (!nina_wait_ready()) return false;
    nina_select();
    do {
        if (!nina_wait_for_byte(NINA_START_CMD)) break;
        if (nina_transfer(NINA_DUMMY) !=
            (uint8_t)(NINA_CMD_SCAN_NETWORKS | NINA_REPLY_FLAG))
            break;

        uint8_t num_param = nina_transfer(NINA_DUMMY);
        uint8_t n = num_param;
        if (n > max) n = max;

        for (uint8_t i = 0; i < num_param; i++) {
            uint8_t plen = nina_transfer(NINA_DUMMY);
            for (uint8_t j = 0; j < plen; j++) {
                uint8_t b = nina_transfer(NINA_DUMMY);
                if (i < n && j < NINA_SSID_MAXLEN - 1) ssids[i][j] = (char)b;
            }
            if (i < n) {
                uint8_t cap = plen < NINA_SSID_MAXLEN - 1 ? plen
                                                           : NINA_SSID_MAXLEN - 1;
                ssids[i][cap] = '\0';
            }
        }
        *count = n;
        ok = (nina_transfer(NINA_DUMMY) == NINA_END_CMD);
    } while (0);
    nina_deselect();
    return ok;
}
