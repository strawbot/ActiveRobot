// Host test: drive ramload_host through a model of the RAM mini-loader (stub side of ramload_proto.h),
// with lost and corrupted frames in both directions, and check what lands in "flash".
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ramload_host.h"

static uint8_t flash[128 * 1024];
static int boot_set;

// stub model: feed request bytes, collect reply bytes
static uint8_t in[RL_MAX_PAYLOAD + 8];
static unsigned inn;
static uint8_t out[32];
static unsigned outn;

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static void stub_reply(uint8_t cmd, uint8_t st, const uint8_t *pl, uint8_t n) {
    uint8_t h[3] = { cmd, st, n };
    uint16_t c = rl_crc16(0xFFFF, h, 3);
    c = rl_crc16(c, pl, n);
    outn = 0;
    out[outn++] = 0x5A; memcpy(&out[outn], h, 3); outn += 3;
    memcpy(&out[outn], pl, n); outn += n;
    out[outn++] = (uint8_t)c; out[outn++] = (uint8_t)(c >> 8);
}

static void stub_frame(void) {
    uint8_t cmd = in[1];
    uint16_t len = in[2] | (in[3] << 8);
    const uint8_t *p = &in[4];
    uint8_t pl[8];
    switch (cmd) {
    case RL_PING: pl[0] = 1; pl[1] = 0x68; pl[2] = 4; stub_reply(cmd, 0, pl, 3); break;
    case RL_ERASE: {
        uint32_t a = rd32(p), n = p[4];
        assert(len == 5 && !(a & 0x7FF) && a >= 0x08000000 && a + n * 2048 <= 0x08020000);
        memset(&flash[a - 0x08000000], 0xFF, n * 2048);
        stub_reply(cmd, 0, pl, 0);
        break;
    }
    case RL_WRITE: {
        uint32_t a = rd32(p), n = len - 4;
        assert(len >= 12 && !((len - 4) & 7) && !(a & 7));
        for (uint32_t i = 0; i < n; i++) {
            uint8_t *f = &flash[a - 0x08000000 + i];
            if (*f != 0xFF && *f != p[4 + i]) { stub_reply(cmd, RL_ERR_FLASH, pl, 0); return; } // can't program over data
            *f = p[4 + i];
        }
        stub_reply(cmd, 0, pl, 0);
        break;
    }
    case RL_CRC32: {
        uint32_t a = rd32(p), n = rd32(p + 4);
        uint32_t c = rl_crc32_update(0xFFFFFFFF, &flash[a - 0x08000000], n) ^ 0xFFFFFFFF;
        for (int i = 0; i < 4; i++) { pl[i] = (uint8_t)(c >> (8 * i)); }
        stub_reply(cmd, 0, pl, 4);
        break;
    }
    case RL_BOOT: boot_set = 1; stub_reply(cmd, 0, pl, 0); break;
    default: assert(0);
    }
}

static void stub_rx(uint8_t b) {
    if (inn == 0 && b != 0xA5) { return; }
    in[inn++] = b;
    if (inn >= 4) {
        unsigned len = in[2] | (in[3] << 8);
        if (len > RL_MAX_PAYLOAD) { inn = 0; return; }
        if (inn == 6 + len) {
            uint16_t c = rl_crc16(0xFFFF, &in[1], 3 + len);
            if (c == (uint16_t)(in[4 + len] | (in[5 + len] << 8))) { stub_frame(); }
            inn = 0;
        }
    }
}

static int run(int loss_pct, unsigned seed, int expect_ok) {
    static uint8_t stub[1216], app[40936 + 1];
    for (unsigned i = 0; i < sizeof stub; i++) { stub[i] = (uint8_t)(i * 7 + 1); }
    for (unsigned i = 0; i < sizeof app; i++) { app[i] = (uint8_t)(i * 13 + 5); }
    rlh_seg_t seg[2] = { { 0x08000000, stub, sizeof stub }, { 0x08001800, app, sizeof app } };
    memset(flash, 0xAB, sizeof flash); // dirty flash: only an erase makes it programmable
    boot_set = 0; inn = 0;
    srand(seed);
    rlh_t h;
    rlh_init(&h, seg, 2);
    uint8_t buf[RLH_REQ_BUF];
    uint16_t n;
    uint32_t to;
    int r = RLH_STEP;
    unsigned sends = 0;
    while (r != RLH_DONE && r != RLH_FAIL) {
        rlh_request(&h, buf, &n, &to);
        sends++;
        assert(n <= sizeof buf);
        outn = 0;
        for (uint16_t i = 0; i < n; i++) {
            uint8_t b = buf[i];
            if (loss_pct && rand() % 100000 < loss_pct) { continue; }      // dropped byte
            if (loss_pct && rand() % 100000 < loss_pct) { b ^= 0x10; }     // flipped bit
            stub_rx(b);
        }
        r = RLH_PENDING;
        if (outn) {
            uint8_t o[32]; unsigned on = outn;
            memcpy(o, out, on);
            for (unsigned i = 0; i < on && r == RLH_PENDING; i++) {
                uint8_t b = o[i];
                if (loss_pct && rand() % 100000 < loss_pct) { continue; }
                if (loss_pct && rand() % 100000 < loss_pct) { b ^= 0x04; }
                r = rlh_rx(&h, b);
            }
        }
        if (r == RLH_PENDING) {
            inn = 0; // the stub's inter-byte timeout drops a half-received frame
            r = rlh_timeout(&h);
            if (r == RLH_PENDING) { r = RLH_STEP; } // resend
        }
    }
    int ok = (r == RLH_DONE) && boot_set;
    if (ok) {
        assert(!memcmp(&flash[0], stub, sizeof stub));
        assert(!memcmp(&flash[0x1800], app, sizeof app));
        assert(flash[0x1000] == 0xFF && flash[0x17FF] == 0xFF); // UPDATE_META page erased
        assert(rlh_written(&h) == rlh_total(&h));
    }
    printf("loss %d ppm/byte seed %u: %s, %u requests, %u retries%s\n", loss_pct, seed, ok ? "ok" : "FAILED", sends,
           (unsigned)h.retries_total, ok ? "" : " (gave up)");
    if (!ok) printf("   state %d cmd %d status %02x idx %d off %u\n", h.state, h.fail_cmd, h.fail_status, h.idx, (unsigned)h.off);
    return ok == expect_ok ? 0 : 1;
}

int main(void) {
    int bad = 0;
    bad += run(0, 1, 1);
    for (unsigned s = 1; s <= 20; s++) { bad += run(20, s, 1); }  // 20 ppm lost + 20 ppm flipped per byte: ~1 frame in 10 is bad
    for (unsigned s = 1; s <= 10; s++) { bad += run(60, s, 1); }
    printf(bad ? "FAIL\n" : "PASS\n");
    return bad;
}
