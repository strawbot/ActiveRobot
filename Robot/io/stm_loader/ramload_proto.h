// Robot/io/stm_loader/ramload_proto.h — wire protocol between the controller and the RAM mini-loader
// that stage 1 (the STM32 ROM loader, blind) puts into the node's RAM and starts with Go.
//
// Why a second stage: the ROM loader cannot be heard over the analog bus (its TX polarity is wrong
// for the current-sink reply path, and it cannot be changed from outside: the ROM NACKs peripheral
// addresses). The mini-loader runs the node's USART1 with the app's polarity, so replies come back,
// and gives CRC-checked, retryable, verified flash programming.
//
// Request  : A5 | cmd | len_lo len_hi | payload[len] | crc16_lo crc16_hi    (crc over cmd..payload)
// Reply    : 5A | cmd | status | plen | payload[plen] | crc16_lo crc16_hi   (crc over cmd..payload)
// Both are CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF). Little-endian fields.
// A bad request (CRC, length, timeout inside a frame) is dropped silently; the controller times out and resends.
#ifndef RAMLOAD_PROTO_H
#define RAMLOAD_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define RL_SYNC_REQ 0xA5U
#define RL_SYNC_REP 0x5AU
#define RL_MAX_PAYLOAD 264U // WRITE: 4 address bytes + up to 256 data bytes (+ headroom)
#define RL_WRITE_MAX 256U

enum {
    RL_PING = 1,  // -> payload: version, device id (2 bytes LE)
    RL_ERASE = 2, // addr(4) npages(1): erase npages 2 KB pages starting at page-aligned addr
    RL_WRITE = 3, // addr(4) data(8k bytes): program 64-bit units; identical existing data is accepted (retry-safe)
    RL_CRC32 = 4, // addr(4) len(4) -> crc32 (zlib) of flash, 4 bytes
    RL_BOOT = 5,  // set nSWBOOT0=0 / nBOOT0=1 (boot the main flash), reply, then reset into it
    RL_RESET = 6, // reply, then system reset
};

enum { RL_OK = 0, RL_ERR_ARG = 1, RL_ERR_FLASH = 2, RL_ERR_RANGE = 3, RL_ERR_CMD = 4 };

#define RL_VERSION 1U
#define RL_FLASH_BASE 0x08000000UL
#define RL_FLASH_END 0x08020000UL // 128 KB (G431KB)

static inline uint16_t rl_crc16(uint16_t crc, const uint8_t *p, size_t n) {
    while (n--) {
        crc ^= (uint16_t)((uint16_t)*p++ << 8);
        for (int i = 0; i < 8; i++) {
            crc = (crc & 0x8000U) ? (uint16_t)((crc << 1) ^ 0x1021U) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

// CRC-32 (zlib / ISO-HDLC); start with 0xFFFFFFFF, finish by inverting.
static inline uint32_t rl_crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
    while (n--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++) {
            crc = (crc & 1U) ? ((crc >> 1) ^ 0xEDB88320UL) : (crc >> 1);
        }
    }
    return crc;
}

#endif // RAMLOAD_PROTO_H
