// Robot/io/stm_loader/ramload_host.c — see ramload_host.h.
#include "ramload_host.h"

#include <string.h>

#define FLASH_BASE RL_FLASH_BASE
#define PAGE 2048UL

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

void rlh_init(rlh_t *h, const rlh_seg_t *seg, uint8_t nseg) {
    memset(h, 0, sizeof *h);
    h->seg = seg;
    h->nseg = nseg;
    h->state = RLH_S_PING;
    uint32_t end = FLASH_BASE;
    for (uint8_t i = 0; i < nseg; i++) {
        uint32_t e = seg[i].addr + seg[i].len;
        if (e > end) { end = e; }
    }
    h->npages = (end - FLASH_BASE + PAGE - 1U) / PAGE;
}

uint32_t rlh_total(const rlh_t *h) {
    uint32_t t = 0;
    for (uint8_t i = 0; i < h->nseg; i++) { t += h->seg[i].len; }
    return t;
}

uint32_t rlh_written(const rlh_t *h) {
    uint32_t t = 0;
    for (uint8_t i = 0; i < h->nseg; i++) {
        if (h->state < RLH_S_WRITE) { break; }
        if (h->state > RLH_S_WRITE || i < h->idx) { t += h->seg[i].len; }
        else if (i == h->idx) { t += h->off; }
    }
    return t;
}

static uint16_t frame(uint8_t *buf, uint8_t cmd, const uint8_t *pl, uint16_t n) {
    buf[0] = RL_SYNC_REQ; buf[1] = cmd; buf[2] = (uint8_t)n; buf[3] = (uint8_t)(n >> 8);
    if (n) { memcpy(&buf[4], pl, n); }
    uint16_t crc = rl_crc16(0xFFFFU, &buf[1], 3U + n);
    buf[4 + n] = (uint8_t)crc; buf[5 + n] = (uint8_t)(crc >> 8);
    return (uint16_t)(6U + n);
}

static uint32_t chunk(const rlh_t *h) {
    uint32_t left = h->seg[h->idx].len - h->off;
    return left > RL_WRITE_MAX ? RL_WRITE_MAX : left;
}

void rlh_request(rlh_t *h, uint8_t *buf, uint16_t *len, uint32_t *timeout_ms) {
    uint8_t pl[4U + RL_WRITE_MAX];
    h->rxn = 0;
    switch (h->state) {
    case RLH_S_PING:
        h->last_cmd = RL_PING;
        *len = frame(buf, RL_PING, NULL, 0);
        *timeout_ms = 150U;
        break;
    case RLH_S_ERASE: {
        uint32_t n = h->npages - h->page;
        if (n > RLH_ERASE_PAGES) { n = RLH_ERASE_PAGES; }
        put32(pl, FLASH_BASE + h->page * PAGE);
        pl[4] = (uint8_t)n;
        h->last_cmd = RL_ERASE;
        *len = frame(buf, RL_ERASE, pl, 5U);
        *timeout_ms = 600U; // 8 pages at ~25 ms each, margin
        break;
    }
    case RLH_S_WRITE: {
        uint32_t n = chunk(h), padded = (n + 7U) & ~7UL;
        put32(pl, h->seg[h->idx].addr + h->off);
        memcpy(&pl[4], h->seg[h->idx].data + h->off, n);
        memset(&pl[4U + n], 0xFF, padded - n);
        h->last_cmd = RL_WRITE;
        *len = frame(buf, RL_WRITE, pl, (uint16_t)(4U + padded));
        *timeout_ms = 150U; // 32 double words at ~100 us each, margin
        break;
    }
    case RLH_S_CRC:
        put32(pl, h->seg[h->idx].addr);
        put32(&pl[4], h->seg[h->idx].len);
        h->last_cmd = RL_CRC32;
        *len = frame(buf, RL_CRC32, pl, 8U);
        *timeout_ms = 300U; // ~60 KB at 16 MHz, bitwise crc
        break;
    default: // BOOT
        h->last_cmd = RL_BOOT;
        *len = frame(buf, RL_BOOT, NULL, 0);
        *timeout_ms = 300U;
        break;
    }
}

// A request completed with a valid reply: advance. Returns RLH_STEP / RLH_DONE.
static int advance(rlh_t *h) {
    h->tries = 0;
    switch (h->state) {
    case RLH_S_PING:
        h->state = h->npages ? RLH_S_ERASE : RLH_S_WRITE;
        break;
    case RLH_S_ERASE:
        h->page += (h->npages - h->page > RLH_ERASE_PAGES) ? RLH_ERASE_PAGES : (h->npages - h->page);
        if (h->page >= h->npages) { h->state = h->nseg ? RLH_S_WRITE : RLH_S_BOOT; h->idx = 0; h->off = 0; }
        break;
    case RLH_S_WRITE:
        h->off += chunk(h);
        if (h->off >= h->seg[h->idx].len) {
            h->idx++; h->off = 0;
            if (h->idx >= h->nseg) { h->state = RLH_S_CRC; h->idx = 0; }
        }
        break;
    case RLH_S_CRC:
        if (++h->idx >= h->nseg) { h->state = RLH_S_BOOT; }
        break;
    default: // BOOT acknowledged
        h->boot_acked = true;
        h->state = RLH_S_DONE;
        return RLH_DONE;
    }
    return RLH_STEP;
}

static int fail(rlh_t *h, uint8_t status) {
    h->fail_cmd = h->last_cmd;
    h->fail_status = status;
    h->state = RLH_S_FAIL;
    return RLH_FAIL;
}

// Count one retry; RLH_PENDING to resend, else gave up. BOOT without a reply is taken as done: the node
// resets as soon as it has replied, and a lost reply is indistinguishable from a lost request, so the caller
// judges by whether the app answers afterwards.
int rlh_timeout(rlh_t *h) {
    if (h->state >= RLH_S_DONE) { return h->state == RLH_S_DONE ? RLH_DONE : RLH_FAIL; }
    h->retries_total++;
    if (++h->tries < RLH_RETRIES) { return RLH_PENDING; }
    if (h->state == RLH_S_BOOT) { h->state = RLH_S_DONE; return RLH_DONE; }
    return fail(h, 0xFFU);
}

static int reply_ok(rlh_t *h) {
    const uint8_t *r = h->rx;
    if (r[1] != h->last_cmd) { return RLH_PENDING; } // stale reply from an earlier retry: ignore
    if (r[2] != RL_OK) { return fail(h, r[2]); }
    if (h->state == RLH_S_CRC) {
        uint32_t want = rl_crc32_update(0xFFFFFFFFUL, h->seg[h->idx].data, h->seg[h->idx].len) ^ 0xFFFFFFFFUL;
        uint32_t got = (uint32_t)r[4] | ((uint32_t)r[5] << 8) | ((uint32_t)r[6] << 16) | ((uint32_t)r[7] << 24);
        if (r[3] != 4U || got != want) { return fail(h, 0xFEU); } // flash does not hold what was sent
    }
    return advance(h);
}

int rlh_rx(rlh_t *h, uint8_t b) {
    if (h->state >= RLH_S_DONE) { return h->state == RLH_S_DONE ? RLH_DONE : RLH_FAIL; }
    if (h->rxn == 0U) {
        if (b == RL_SYNC_REP) { h->rx[h->rxn++] = b; }
        return RLH_PENDING;
    }
    h->rx[h->rxn++] = b;
    if (h->rxn < 4U) { return RLH_PENDING; }
    uint32_t need = 6U + h->rx[3];
    if (need > sizeof h->rx) { h->rxn = 0; return RLH_PENDING; }
    if (h->rxn < need) { return RLH_PENDING; }
    uint16_t crc = rl_crc16(0xFFFFU, &h->rx[1], 3U + h->rx[3]);
    uint16_t got = (uint16_t)(h->rx[need - 2U] | ((uint16_t)h->rx[need - 1U] << 8));
    int r = RLH_PENDING;
    if (crc == got) { r = reply_ok(h); }
    h->rxn = 0;
    return r;
}
