// Robot/io/stm_loader/stm_loader.c — see stm_loader.h.

#include "stm_loader.h"

#include <string.h>

enum {
    PH_SYNC, PH_SYNC2, PH_ERASE_CMD, PH_ERASE_ARG,
    PH_W_CMD, PH_W_ADDR, PH_W_DATA,
    PH_GO_CMD, PH_GO_ADDR,
    PH_DONE
};

static uint8_t xor8(const uint8_t *p, size_t n) {
    uint8_t c = 0;
    while (n--) { c ^= *p++; }
    return c;
}

void stm_loader_init(stm_loader_t *s, const stm_seg_t *seg, uint8_t nseg) {
    s->seg = seg;
    s->nseg = nseg;
    s->phase = PH_SYNC;
    s->idx = 0;
    s->off = 0;
    s->sent = 0;
    s->noerase = false;
    s->go = false;
    s->go_addr = 0;
}

void stm_loader_init_noerase(stm_loader_t *s, const stm_seg_t *seg, uint8_t nseg) {
    stm_loader_init(s, seg, nseg);
    s->noerase = true;
}

void stm_loader_init_ram_go(stm_loader_t *s, const stm_seg_t *seg, uint8_t nseg, uint32_t go_addr) {
    stm_loader_init_noerase(s, seg, nseg);
    s->go = true;
    s->go_addr = go_addr;
}

uint32_t stm_loader_total(const stm_loader_t *s) {
    uint32_t t = 0;
    for (uint8_t i = 0; i < s->nseg; i++) { t += s->seg[i].len; }
    return t;
}

static uint32_t chunk_len(const stm_loader_t *s) {
    uint32_t left = s->seg[s->idx].len - s->off;
    return left > 256U ? 256U : left;
}

static bool is_option_seg(const stm_loader_t *s) {
    uint32_t a = s->seg[s->idx].addr;
    return a >= 0x1FFF0000U && a < 0x20000000U; // system memory / option bytes, not flash or RAM
}

static bool is_last_chunk(const stm_loader_t *s) {
    return (uint8_t)(s->idx + 1U) == s->nseg && s->off + chunk_len(s) >= s->seg[s->idx].len;
}

bool stm_loader_next(stm_loader_t *s, uint8_t *buf, uint16_t *len, uint32_t *wait_ms) {
    switch (s->phase) {
    case PH_SYNC:
        buf[0] = 0x7FU;
        *len = 1U;
        *wait_ms = STM_WAIT_SYNC_MS;
        s->phase = PH_SYNC2;
        return true;
    case PH_SYNC2: // optional second 0x7F (STM_SYNC_TWICE): NACKed if the first synced, a retry if it did not
#if STM_SYNC_TWICE
        buf[0] = 0x7FU;
        *len = 1U;
        *wait_ms = STM_WAIT_SYNC_MS;
        s->phase = s->noerase ? (s->nseg ? PH_W_CMD : PH_DONE) : PH_ERASE_CMD;
        return true;
#else
        s->phase = s->noerase ? (s->nseg ? PH_W_CMD : PH_DONE) : PH_ERASE_CMD;
        return stm_loader_next(s, buf, len, wait_ms);
#endif
    case PH_ERASE_CMD:
        buf[0] = 0x44U; buf[1] = 0xBBU;
        *len = 2U;
        *wait_ms = STM_WAIT_CMD_MS;
        s->phase = PH_ERASE_ARG;
        return true;
    case PH_ERASE_ARG: // extended erase, 0xFFFF = mass erase, then its checksum
        buf[0] = 0xFFU; buf[1] = 0xFFU; buf[2] = 0x00U;
        *len = 3U;
        *wait_ms = STM_WAIT_ERASE_MS;
        s->phase = s->nseg ? PH_W_CMD : PH_DONE;
        return true;
    case PH_W_CMD:
        buf[0] = 0x31U; buf[1] = 0xCEU;
        *len = 2U;
        *wait_ms = is_option_seg(s) ? STM_WAIT_OPT_MS : STM_WAIT_CMD_MS;
        s->phase = PH_W_ADDR;
        return true;
    case PH_W_ADDR: {
        uint32_t a = s->seg[s->idx].addr + s->off;
        buf[0] = (uint8_t)(a >> 24); buf[1] = (uint8_t)(a >> 16);
        buf[2] = (uint8_t)(a >> 8);  buf[3] = (uint8_t)a;
        buf[4] = xor8(buf, 4);
        *len = 5U;
        *wait_ms = is_option_seg(s) ? STM_WAIT_OPT_MS : STM_WAIT_CMD_MS;
        s->phase = PH_W_DATA;
        return true;
    }
    case PH_W_DATA: {
        uint32_t n = chunk_len(s);
        uint32_t padded = (n + 3U) & ~3U; // Write Memory takes a multiple of 4
        buf[0] = (uint8_t)(padded - 1U);
        memcpy(&buf[1], s->seg[s->idx].data + s->off, n);
        memset(&buf[1 + n], 0xFF, padded - n);
        buf[1 + padded] = xor8(buf, 1U + padded);
        *len = (uint16_t)(2U + padded);
        *wait_ms = (is_last_chunk(s) && !s->go) ? STM_WAIT_RESET_MS : STM_WAIT_PROG_MS;
        s->sent += n;
        s->off += n;
        if (s->off >= s->seg[s->idx].len) {
            s->idx++;
            s->off = 0;
        }
        s->phase = (s->idx < s->nseg) ? PH_W_CMD : (s->go ? PH_GO_CMD : PH_DONE);
        return true;
    }
    case PH_GO_CMD:
        buf[0] = 0x21U; buf[1] = 0xDEU;
        *len = 2U;
        *wait_ms = STM_WAIT_CMD_MS;
        s->phase = PH_GO_ADDR;
        return true;
    case PH_GO_ADDR:
        buf[0] = (uint8_t)(s->go_addr >> 24); buf[1] = (uint8_t)(s->go_addr >> 16);
        buf[2] = (uint8_t)(s->go_addr >> 8);  buf[3] = (uint8_t)s->go_addr;
        buf[4] = xor8(buf, 4);
        *len = 5U;
        *wait_ms = STM_WAIT_GO_MS;
        s->phase = PH_DONE;
        return true;
    default:
        return false;
    }
}

void stm_loader_g4_option_block(uint8_t out[STM_OPTION_LEN_G4], bool boot_from_flash) {
    // value / complement pairs as the G431 loader returns them from 0x1FFF7800 (read on the bench).
    static const uint8_t factory[STM_OPTION_LEN_G4] = {
        0xAA, 0xF8, 0xEF, 0xFF, 0x55, 0x07, 0x10, 0x00, // OPTR, ~OPTR
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, // PCROP1ASR
        0x00, 0xC0, 0xFF, 0x7F, 0xFF, 0x3F, 0x00, 0x80, // PCROP1AER
        0xFF, 0xFF, 0xC0, 0xFF, 0x00, 0x00, 0x3F, 0x00, // WRP1AR
        0xFF, 0xFF, 0xC0, 0xFF, 0x00, 0x00, 0x3F, 0x00, // WRP1BR
        0x80, 0xFF, 0xFE, 0xFF, 0x7F, 0x00, 0x01, 0x00, // PCROP1BSR
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    };
    memcpy(out, factory, STM_OPTION_LEN_G4);
    uint32_t optr = (uint32_t)out[0] | ((uint32_t)out[1] << 8) | ((uint32_t)out[2] << 16) | ((uint32_t)out[3] << 24);
    optr &= ~(1UL << 26);                   // nSWBOOT0 = 0: the nBOOT0 bit chooses the boot source
    if (boot_from_flash) { optr |= (1UL << 27); } else { optr &= ~(1UL << 27); }
    uint32_t inv = ~optr;
    for (int i = 0; i < 4; i++) {
        out[i] = (uint8_t)(optr >> (8 * i));
        out[4 + i] = (uint8_t)(inv >> (8 * i));
    }
}
