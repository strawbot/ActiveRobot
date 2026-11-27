// nina_spi.h — board-local driver for the Nano RP2040 Connect's onboard
// NINA-W102 Wi-Fi/BT module.
//
// This is NOT a Robot/ feature (Robot/CLAUDE.md: no vendor/SPI/network-medium
// code in Robot/, and this module is tied to one specific board's internal
// wiring). It speaks the same SPI command/response protocol as Arduino's
// WiFiNINA + Arduino_SpiNINA libraries (verified against their upstream
// source, not guessed — see nina_spi.c's file header for the pin/protocol
// citations). First-pass scope: reset the module, read back its firmware
// version, and run a Wi-Fi scan. No station/AP connect, no sockets, no lwIP
// netif yet — see board CLAUDE.md for the explicit follow-up list.

#ifndef NINA_SPI_H_
#define NINA_SPI_H_

#include <stdbool.h>
#include <stdint.h>

#define NINA_FW_VERSION_MAXLEN 6   // "a.b.c" + NUL, matches WL_FW_VER_LENGTH
#define NINA_SCAN_MAXNUM       10  // matches WL_NETWORKS_LIST_MAXNUM
#define NINA_SSID_MAXLEN       33  // matches WL_SSID_MAX_LENGTH + NUL

// Holds the module in reset (RESETN low) -- cheap (two GPIO register
// writes, no delay), meant to be called once at boot before anything else
// runs, to keep an unused NINA module quiet. See nina_spi.c for why this
// doesn't conflict with nina_init() being called later if NINA is used.
void nina_hold_in_reset(void);

// Resets the NINA module and brings up SPI1. Safe to call more than once
// (a no-op after the first successful call) — see nina_spi.c for why the
// first call is a ~760ms blocking stall and must never run from init_clocks()
// or any other main-line startup path, only from an explicit CLI word.
void nina_init(void);

// Reads the module's firmware version string (e.g. "1.4.8") into out.
// Returns false (out left untouched) on a protocol/handshake error.
bool nina_get_fw_version(char out[NINA_FW_VERSION_MAXLEN]);

// Starts an async Wi-Fi scan on the module. Returns false if the module
// rejected the request (e.g. already scanning).
bool nina_start_scan(void);

// Polls for scan results. On success, fills ssids[0..*count-1] (each
// NUL-terminated, truncated to NINA_SSID_MAXLEN-1 bytes) and returns true.
// The module needs time after nina_start_scan() to finish scanning —
// WL_SCAN_COMPLETED is reported back as 0 networks, same as "not done yet",
// so callers should retry a few times rather than treat 0 as final.
bool nina_get_scan_results(char ssids[][NINA_SSID_MAXLEN], uint8_t max,
                            uint8_t *count);

#endif
