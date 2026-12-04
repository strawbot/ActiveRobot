// Host test: run stm_loader's byte stream through a small model of the ROM loader's parser
// (AN3155) and check what lands in "flash" and in the option area.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "stm_loader.h"

static uint8_t flash[128 * 1024];
static uint8_t optarea[64];
static int erased, synced, commits;

enum { S_IDLE, S_ERASE_ARG, S_W_ADDR, S_W_N, S_W_DATA };

int main(void) {
    static uint8_t stub[1216], app[40936 + 1], opt[STM_OPTION_LEN_G4];
    for (unsigned i = 0; i < sizeof stub; i++) { stub[i] = (uint8_t)(i * 7 + 1); }
    for (unsigned i = 0; i < sizeof app; i++) { app[i] = (uint8_t)(i * 13 + 5); }
    stm_loader_g4_option_block(opt, true);
    // OPTR: 0xFBEFF8AA = nSWBOOT0 clear, nBOOT0 set; complement follows
    assert(opt[0] == 0xAA && opt[1] == 0xF8 && opt[2] == 0xEF && opt[3] == 0xFB);
    assert(opt[4] == 0x55 && opt[5] == 0x07 && opt[6] == 0x10 && opt[7] == 0x04);
    stm_seg_t seg[3] = {
        { 0x08000000U, stub, sizeof stub },
        { 0x08001800U, app, sizeof app },   // odd length: must be padded to a multiple of 4
        { STM_OPTION_ADDR_G4, opt, sizeof opt },
    };
    stm_loader_t L;
    stm_loader_init(&L, seg, 3);
    memset(flash, 0xFF, sizeof flash);

    uint8_t buf[STM_LOADER_BUF];
    uint16_t n;
    uint32_t w, total_wait = 0;
    int st = S_IDLE;
    uint32_t addr = 0, cnt = 0, got = 0;
    uint8_t x = 0, data[260];
    int steps = 0;
    while (stm_loader_next(&L, buf, &n, &w)) {
        assert(n <= STM_LOADER_BUF);
        steps++;
        total_wait += w;
        for (uint16_t i = 0; i < n; i++) {
            uint8_t b = buf[i];
            switch (st) {
            case S_IDLE:
                if (b == 0x7F) { synced = 1; }
                else if (b == 0x44) { assert(buf[i + 1] == 0xBB); i++; st = S_ERASE_ARG; got = 0; }
                else if (b == 0x31) { assert(buf[i + 1] == 0xCE); i++; st = S_W_ADDR; got = 0; x = 0; }
                else { assert(!"unexpected byte"); }
                break;
            case S_ERASE_ARG:
                data[got++] = b;
                if (got == 3) { assert(data[0] == 0xFF && data[1] == 0xFF && data[2] == 0x00); erased = 1; st = S_IDLE; }
                break;
            case S_W_ADDR:
                data[got++] = b;
                if (got == 5) {
                    assert((data[0] ^ data[1] ^ data[2] ^ data[3]) == data[4]);
                    addr = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) | ((uint32_t)data[2] << 8) | data[3];
                    st = S_W_N;
                }
                break;
            case S_W_N:
                cnt = (uint32_t)b + 1U; x = b; got = 0; st = S_W_DATA;
                assert(cnt % 4 == 0);
                break;
            case S_W_DATA:
                if (got < cnt) { data[got++] = b; x ^= b; }
                else {
                    assert(b == x);
                    if (addr >= 0x08000000U && addr < 0x08020000U) { memcpy(&flash[addr - 0x08000000U], data, cnt); }
                    else if (addr == STM_OPTION_ADDR_G4) { memcpy(optarea, data, cnt); commits++; }
                    else { assert(!"bad address"); }
                    st = S_IDLE;
                }
                break;
            }
        }
        assert(st == S_IDLE || n > 0);
    }
    assert(st == S_IDLE && synced && erased && commits == 1);
    assert(memcmp(&flash[0], stub, sizeof stub) == 0);
    assert(memcmp(&flash[0x1800], app, sizeof app) == 0);
    assert(flash[0x1800 + sizeof app] == 0xFF);
    assert(memcmp(optarea, opt, sizeof opt) == 0);
    assert(L.sent == stm_loader_total(&L));
    // commit-only run: sync + write, no erase
    {
        stm_seg_t one[1] = { { STM_OPTION_ADDR_G4, opt, sizeof opt } };
        stm_loader_t M; stm_loader_init_noerase(&M, one, 1);
        int cmds = 0; uint8_t b2[STM_LOADER_BUF]; uint16_t n2; uint32_t w2;
        while (stm_loader_next(&M, b2, &n2, &w2)) { assert(b2[0] != 0x44); cmds++; }
        assert(cmds == 4 + STM_SYNC_TWICE); // sync, [sync], cmd, addr, data
    }
    // stage 1 of the two-stage loader: sync, write the RAM program, Go (21 DE, address, xor)
    {
        static uint8_t ram[1308];
        stm_seg_t one[1] = { { 0x20004000U, ram, sizeof ram } };
        stm_loader_t M; stm_loader_init_ram_go(&M, one, 1, 0x20004000U);
        uint8_t b2[STM_LOADER_BUF]; uint16_t n2; uint32_t w2, wl = 0;
        uint8_t last2[2][8]; uint16_t ln[2] = {0, 0};
        while (stm_loader_next(&M, b2, &n2, &w2)) {
            assert(b2[0] != 0x44);
            memcpy(last2[0], last2[1], 8); ln[0] = ln[1];
            ln[1] = n2 < 8 ? n2 : 8; memcpy(last2[1], b2, ln[1]);
            wl = w2;
        }
        assert(ln[0] == 2 && last2[0][0] == 0x21 && last2[0][1] == 0xDE);
        assert(ln[1] == 5 && last2[1][0] == 0x20 && last2[1][1] == 0x00 && last2[1][2] == 0x40 && last2[1][3] == 0x00 && last2[1][4] == 0x60);
        assert(wl == STM_WAIT_GO_MS);
        assert(M.sent == sizeof ram);
    }
    printf("stm_loader test OK: %d transmissions, total waits %u ms, %u data bytes\n", steps, (unsigned)total_wait, (unsigned)L.sent);
    return 0;
}
