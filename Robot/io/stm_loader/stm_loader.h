// Robot/io/stm_loader/stm_loader.h — host side of the STM32 ROM bootloader (ST AN3155, USART).
//
// Board independent and non-blocking: stm_loader_next() produces the next transmission and
// how long to wait afterwards; the caller sends it and calls again when that time is up.
//
// "Blind" mode (what this implements): replies are never read. The analog limb bus cannot
// carry the ROM loader's reply back to the controller (its TX idles high, which the
// current-sink receive path inverts; limb_board/bench_bringup/BRINGUP_PLAN.md), so every
// step is paced by a conservative wait instead of waiting for the ACK. Whether the whole
// image arrived is judged afterwards by the node booting it (its boot stub checks the app's
// CRC32 before jumping). If anything is lost the option-byte commit at the end is garbage and
// the chip stays in the loader, which is the safe failure.
//
// Sequence: 0x7F autobaud, mass erase (0x44, 0xFFFF), Write Memory (0x31) of every segment in
// <=256 byte pieces. The caller passes the option-byte block as the last segment: that write
// is the commit (the loader resets itself afterwards and boots the new boot selection).
#ifndef STM_LOADER_H
#define STM_LOADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STM_LOADER_BUF 260U // bigger than the largest transmission (cmd 2, addr 5, N-1 + 256 + xor 258)

// Waits, milliseconds. Override at compile time if a part needs more.
#ifndef STM_SYNC_TWICE
#define STM_SYNC_TWICE 0 // 1: send 0x7F twice
#endif
#ifndef STM_WAIT_SYNC_MS
#define STM_WAIT_SYNC_MS 20U   // autobaud measured, ACK sent
#endif
#ifndef STM_WAIT_CMD_MS
#define STM_WAIT_CMD_MS 3U     // command ACKed, ready for the address / next phase
#endif
#ifndef STM_WAIT_OPT_MS
#define STM_WAIT_OPT_MS 100U   // command/address gaps for the option-byte write (the loader validates and unlocks first)
#endif
#ifndef STM_WAIT_ERASE_MS
#define STM_WAIT_ERASE_MS 4000U // mass erase of the whole flash
#endif
#ifndef STM_WAIT_PROG_MS
#define STM_WAIT_PROG_MS 20U   // after a 256 byte block: flash programming, then the ACK
#endif
#ifndef STM_WAIT_GO_MS
#define STM_WAIT_GO_MS 100U    // after Go: the RAM program starts and sets up its UART
#endif
#ifndef STM_WAIT_RESET_MS
#define STM_WAIT_RESET_MS 2000U // after the option write: loader resets itself, app boots
#endif

typedef struct {
    uint32_t addr;       // destination (flash, or the option-byte area)
    const uint8_t *data;
    uint32_t len;
} stm_seg_t;

typedef struct {
    const stm_seg_t *seg;
    uint8_t nseg;
    uint8_t phase;
    uint8_t idx;     // current segment
    uint32_t off;    // offset into it
    uint32_t sent;   // data bytes transmitted so far
    bool noerase;    // commit-only runs: sync, then straight to the writes
    bool go;         // after the last segment, send Go to go_addr
    uint32_t go_addr;
} stm_loader_t;

void stm_loader_init(stm_loader_t *s, const stm_seg_t *seg, uint8_t nseg);
// Same, but no mass erase: re-send only the given segments (e.g. just the option-byte commit) to a
// node whose loader already holds a good image.
void stm_loader_init_noerase(stm_loader_t *s, const stm_seg_t *seg, uint8_t nseg);

// Stage 1 of the two-stage loader: no erase, write the segments (a program for RAM), then Go to
// go_addr (the ROM reads SP from go_addr and PC from go_addr + 4). The RAM program takes over the UART.
void stm_loader_init_ram_go(stm_loader_t *s, const stm_seg_t *seg, uint8_t nseg, uint32_t go_addr);

// Next transmission: bytes into buf (at least STM_LOADER_BUF), their count in *len, the wait
// after they have left the wire in *wait_ms. false when the sequence is finished (nothing to send).
bool stm_loader_next(stm_loader_t *s, uint8_t *buf, uint16_t *len, uint32_t *wait_ms);

// Total data bytes in all segments (progress denominator).
uint32_t stm_loader_total(const stm_loader_t *s);

// G431 option-byte block (0x1FFF7800, 64 bytes, value/complement pairs) for a factory-default
// chip with nSWBOOT0=0 and nBOOT0=1: boot source comes from the option bit, main flash. Everything
// except OPTR is the factory default read from a G431KB (RDP 0xAA, no write/read protection).
#define STM_OPTION_ADDR_G4 0x1FFF7800U
#define STM_OPTION_LEN_G4 64U
void stm_loader_g4_option_block(uint8_t out[STM_OPTION_LEN_G4], bool boot_from_flash);

#endif // STM_LOADER_H
