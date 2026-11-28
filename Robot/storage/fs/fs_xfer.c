// Robot/storage/fs/fs_xfer.c -- see fs_xfer.h for the public API, wire
// format, and why this hasn't been tried against a real client yet.

#include <string.h>
#include "fs_xfer.h"
#include "fs.h"
#include "cli.h"   // safeEmit, Byte
#include "tea.h"   // after/stop_te
#include "printers.h"

#define XFER_BLOCK 1024
#define SOH 0x01
#define STX 0x02
#define EOT 0x04
#define ACK 0x06
#define NAK 0x15
#define CAN 0x18
#define CRQ 'C' // CRC-mode start request, sent by whichever side is receiving

#define MAX_RETRIES 10
#define RESPONSE_TIMEOUT secs(10)
#define START_RETRY_TIMEOUT secs(3)
#define START_GIVEUP_TIMEOUT secs(120)

static uint16_t crc16_xmodem(const uint8_t *data, int len) {
    uint16_t crc = 0;
    for (int i = 0; i < len; i++) {
        crc = (uint16_t)(crc ^ ((uint16_t)data[i] << 8));
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

// emitByte() is NOT a raw byte primitive: it special-cases BSPACE(8) and
// DELETE(127) for terminal line-editing (collapsing either one to a
// literal backspace, unconditionally, whenever its column counter is
// nonzero) before handing off to safeEmit(), which really is raw.
// Confirmed on real hardware: using emitByte() here corrupted exactly the
// data bytes in a transferred file that happened to equal 8 or 127 --
// the header block (filename + ASCII digits) and an all-zero padding
// block both went through untouched by coincidence, masking the bug
// until a real audio data block (plenty of varied byte values) was sent.
static void xfer_emit(uint8_t b) { safeEmit((Byte)b); }

static void emit_block(uint8_t blk, const uint8_t *payload) {
    xfer_emit(STX);
    xfer_emit(blk);
    xfer_emit((uint8_t)(255 - blk));
    for (int i = 0; i < XFER_BLOCK; i++) xfer_emit(payload[i]);
    uint16_t crc = crc16_xmodem(payload, XFER_BLOCK);
    xfer_emit((uint8_t)(crc >> 8));
    xfer_emit((uint8_t)(crc & 0xFF));
}

typedef enum { XFER_IDLE, XFER_SENDING, XFER_RECEIVING } dir_t;
static dir_t g_dir = XFER_IDLE;

static void send_timeout_action(void);   // forward decl -- fail() cancels both
static void recv_c_retry_action(void);   // regardless of which direction is active

static void fail(const char *why) {
    print("fs-xfer: aborted -- "); print(why); printCr();
    if (g_dir == XFER_RECEIVING) fs_write_abort();
    g_dir = XFER_IDLE;
    stop_te(send_timeout_action);
    stop_te(recv_c_retry_action);
}

// ── send side ────────────────────────────────────────────────────────────────

typedef enum { SEND_WAIT_C, SEND_WAIT_HEADER_ACK, SEND_WAIT_BLOCK_ACK, SEND_WAIT_EOT_ACK, SEND_WAIT_FINAL_ACK } send_phase_t;
static send_phase_t g_send_phase;
static char g_send_name[FS_NAME_MAX];
static uint32_t g_send_size, g_send_offset;
static uint8_t g_send_blk;
static uint32_t g_send_chunk_len; // bytes represented by the block currently pending ACK
static uint8_t g_send_payload[XFER_BLOCK];
static uint8_t g_send_retries;

static void send_retransmit(void) { emit_block(g_send_blk, g_send_payload); }

static void send_timeout_action(void) {
    if (g_dir != XFER_SENDING) return;
    g_send_retries++;
    if (g_send_retries > MAX_RETRIES) { fail("no response from receiver"); return; }
    if (g_send_phase == SEND_WAIT_EOT_ACK) xfer_emit(EOT);
    else send_retransmit();
    after(RESPONSE_TIMEOUT, send_timeout_action);
}

static void send_build_header(void) {
    memset(g_send_payload, 0, XFER_BLOCK);
    int i = 0;
    const char *n = g_send_name;
    while (*n && i < FS_NAME_MAX - 1) g_send_payload[i++] = (uint8_t)*n++;
    g_send_payload[i++] = 0;
    // Decimal size, no leading zeros (0 itself renders as "0").
    char digits[11];
    int d = 0;
    uint32_t v = g_send_size;
    if (v == 0) digits[d++] = '0';
    while (v) { digits[d++] = (char)('0' + v % 10); v /= 10; }
    while (d) g_send_payload[i++] = (uint8_t)digits[--d];
    g_send_blk = 0;
    g_send_chunk_len = 0;
}

// Reads the next chunk of the file into g_send_payload (zero-padded),
// records how many real bytes it holds in g_send_chunk_len.
static void send_build_next_chunk(void) {
    memset(g_send_payload, 0, XFER_BLOCK);
    uint32_t remaining = g_send_size - g_send_offset;
    uint32_t want = remaining < XFER_BLOCK ? remaining : XFER_BLOCK;
    int got = fs_read(g_send_name, g_send_offset, g_send_payload, want);
    g_send_chunk_len = got > 0 ? (uint32_t)got : 0;
}

static void send_build_final(void) {
    memset(g_send_payload, 0, XFER_BLOCK); // empty name -- end of batch
    g_send_blk = 0;
}

void fs_xfer_send_start(const char *name) {
    if (g_dir != XFER_IDLE) { print("fs-xfer: already busy"); printCr(); return; }

    uint32_t size = 0;
    bool found = false;
    for (uint32_t i = 0; ; i++) {
        char entry_name[FS_NAME_MAX];
        uint32_t entry_size;
        if (!fs_entry(i, entry_name, &entry_size)) break;
        if (strncmp(entry_name, name, FS_NAME_MAX) == 0) { size = entry_size; found = true; break; }
    }
    if (!found) { print("fs-xfer: no such file"); printCr(); return; }

    strncpy(g_send_name, name, FS_NAME_MAX - 1);
    g_send_name[FS_NAME_MAX - 1] = '\0';
    g_send_size = size;
    g_send_offset = 0;
    g_send_retries = 0;
    g_dir = XFER_SENDING;
    g_send_phase = SEND_WAIT_C;

    print("fs-xfer: send armed for "); print(name);
    print(" ("); printDec(size); print(" bytes) -- start the host's Receive File (YMODEM) now");
    printCr();
    after(START_GIVEUP_TIMEOUT, send_timeout_action);
}

static void send_rx_byte(uint8_t byte) {
    if (byte == CAN) { fail("receiver cancelled"); return; }

    switch (g_send_phase) {
    case SEND_WAIT_C:
        if (byte != CRQ) return;
        stop_te(send_timeout_action);
        send_build_header();
        emit_block(g_send_blk, g_send_payload);
        g_send_phase = SEND_WAIT_HEADER_ACK;
        g_send_retries = 0;
        after(RESPONSE_TIMEOUT, send_timeout_action);
        break;

    case SEND_WAIT_HEADER_ACK:
        if (byte == NAK) { g_send_retries++; if (g_send_retries > MAX_RETRIES) fail("header rejected"); else send_retransmit(); return; }
        if (byte != ACK) return;
        stop_te(send_timeout_action);
        g_send_blk = 1;
        g_send_retries = 0;
        send_build_next_chunk();
        emit_block(g_send_blk, g_send_payload);
        g_send_phase = SEND_WAIT_BLOCK_ACK;
        after(RESPONSE_TIMEOUT, send_timeout_action);
        break;

    case SEND_WAIT_BLOCK_ACK:
        if (byte == NAK) { g_send_retries++; if (g_send_retries > MAX_RETRIES) fail("block rejected"); else send_retransmit(); return; }
        if (byte != ACK) return;
        stop_te(send_timeout_action);
        g_send_offset += g_send_chunk_len;
        g_send_retries = 0;
        if (g_send_offset >= g_send_size) {
            xfer_emit(EOT);
            g_send_phase = SEND_WAIT_EOT_ACK;
        } else {
            g_send_blk++;
            send_build_next_chunk();
            emit_block(g_send_blk, g_send_payload);
        }
        after(RESPONSE_TIMEOUT, send_timeout_action);
        break;

    case SEND_WAIT_EOT_ACK:
        if (byte == NAK) { g_send_retries++; if (g_send_retries > MAX_RETRIES) fail("EOT rejected"); else xfer_emit(EOT); return; }
        if (byte != ACK) return;
        stop_te(send_timeout_action);
        send_build_final();
        emit_block(g_send_blk, g_send_payload);
        g_send_phase = SEND_WAIT_FINAL_ACK;
        g_send_retries = 0;
        after(RESPONSE_TIMEOUT, send_timeout_action);
        break;

    case SEND_WAIT_FINAL_ACK:
        if (byte == NAK) { g_send_retries++; if (g_send_retries > MAX_RETRIES) fail("final block rejected"); else send_retransmit(); return; }
        if (byte != ACK) return;
        stop_te(send_timeout_action);
        print("fs-xfer: send complete"); printCr();
        g_dir = XFER_IDLE;
        break;
    }
}

// ── receive side ─────────────────────────────────────────────────────────────

typedef enum { RECV_EXPECT_HEADER, RECV_EXPECT_DATA, RECV_EXPECT_FINAL } recv_phase_t;
static recv_phase_t g_recv_phase;
static char g_recv_name[FS_NAME_MAX];
static uint32_t g_recv_size, g_recv_written;
static uint8_t g_recv_expected_blk;

typedef enum { BA_WAIT_MARKER, BA_BLK, BA_BLK_COMPLEMENT, BA_DATA, BA_CRC_HI, BA_CRC_LO } ba_state_t;
static ba_state_t g_ba_state = BA_WAIT_MARKER;
static int g_ba_block_size; // 128 (SOH) or 1024 (STX) for the block in progress
static uint8_t g_ba_blk, g_ba_blk_c;
static uint8_t g_ba_data[XFER_BLOCK];
static int g_ba_pos;
static uint8_t g_ba_crc_hi;

static void recv_c_retry_action(void) {
    if (g_dir != XFER_RECEIVING || g_recv_phase != RECV_EXPECT_HEADER) return;
    xfer_emit(CRQ);
    after(START_RETRY_TIMEOUT, recv_c_retry_action);
}

void fs_xfer_receive_start(const char *name) {
    if (g_dir != XFER_IDLE) { print("fs-xfer: already busy"); printCr(); return; }

    strncpy(g_recv_name, name, FS_NAME_MAX - 1);
    g_recv_name[FS_NAME_MAX - 1] = '\0';
    g_dir = XFER_RECEIVING;
    g_recv_phase = RECV_EXPECT_HEADER;
    g_ba_state = BA_WAIT_MARKER;

    print("fs-xfer: receive armed, saving as "); print(name);
    print(" -- start the host's Send File (YMODEM) now");
    printCr();
    xfer_emit(CRQ);
    after(START_RETRY_TIMEOUT, recv_c_retry_action);
}

// A CRC-valid block just landed in g_ba_data[0..g_ba_block_size).
static void recv_block_ready(void) {
    switch (g_recv_phase) {
    case RECV_EXPECT_HEADER: {
        if (g_ba_blk != 0) { xfer_emit(NAK); return; }
        if (g_ba_data[0] == 0) { xfer_emit(NAK); return; } // empty name this early is a protocol error
        // Header's own filename is informational only -- g_recv_name (the
        // CLI-supplied name) is what actually gets written. Just parse
        // the decimal size that follows the first NUL.
        int i = 0;
        while (i < g_ba_block_size && g_ba_data[i] != 0) i++;
        i++; // skip the NUL
        uint32_t size = 0;
        while (i < g_ba_block_size && g_ba_data[i] >= '0' && g_ba_data[i] <= '9') {
            size = size * 10 + (uint32_t)(g_ba_data[i] - '0');
            i++;
        }
        g_recv_size = size;
        g_recv_written = 0;
        g_recv_expected_blk = 1;
        if (!fs_write_begin(g_recv_name, g_recv_size)) { fail("fs_write_begin failed (no room?)"); return; }
        stop_te(recv_c_retry_action);
        g_recv_phase = RECV_EXPECT_DATA;
        xfer_emit(ACK);
        break;
    }
    case RECV_EXPECT_DATA: {
        if (g_ba_blk == (uint8_t)(g_recv_expected_blk - 1)) { xfer_emit(ACK); return; } // lost-ACK retransmit
        if (g_ba_blk != g_recv_expected_blk) { xfer_emit(NAK); return; }
        uint32_t remaining = g_recv_size - g_recv_written;
        uint32_t take = remaining < (uint32_t)g_ba_block_size ? remaining : (uint32_t)g_ba_block_size;
        if (!fs_write_data(g_ba_data, take)) { fail("fs_write_data failed"); return; }
        g_recv_written += take;
        g_recv_expected_blk++;
        xfer_emit(ACK);
        break;
    }
    case RECV_EXPECT_FINAL:
        if (g_ba_blk == 0 && g_ba_data[0] == 0) {
            if (!fs_write_end()) { fail("fs_write_end failed"); return; }
            print("fs-xfer: receive complete, "); printDec(g_recv_written); print(" bytes");
            printCr();
            g_dir = XFER_IDLE;
            xfer_emit(ACK);
        } else {
            xfer_emit(NAK);
        }
        break;
    }
}

static void recv_rx_byte(uint8_t byte) {
    // CAN is only meaningful as a control byte between blocks, same as
    // EOT/SOH/STX below -- checking it unconditionally would also catch
    // every data byte that happens to equal 0x18, which is a perfectly
    // ordinary byte value inside a binary file's content (found via the
    // self-test harness, not a guess: a payload byte of exactly 0x18 was
    // misread as a cancel mid-block before this fix).
    if (g_ba_state == BA_WAIT_MARKER) {
        if (byte == CAN) { fail("sender cancelled"); return; }
        if (byte == EOT) {
            if (g_recv_phase != RECV_EXPECT_DATA) return; // unexpected here
            g_recv_phase = RECV_EXPECT_FINAL;
            xfer_emit(ACK);
            return;
        }
        if (byte == SOH) { g_ba_block_size = 128; g_ba_state = BA_BLK; return; }
        if (byte == STX) { g_ba_block_size = XFER_BLOCK; g_ba_state = BA_BLK; return; }
        return; // stray byte between blocks -- ignore
    }

    switch (g_ba_state) {
    case BA_BLK: g_ba_blk = byte; g_ba_state = BA_BLK_COMPLEMENT; break;
    case BA_BLK_COMPLEMENT: g_ba_blk_c = byte; g_ba_pos = 0; g_ba_state = BA_DATA; break;
    case BA_DATA:
        g_ba_data[g_ba_pos++] = byte;
        if (g_ba_pos >= g_ba_block_size) g_ba_state = BA_CRC_HI;
        break;
    case BA_CRC_HI: g_ba_crc_hi = byte; g_ba_state = BA_CRC_LO; break;
    case BA_CRC_LO: {
        uint16_t crc_recv = (uint16_t)((g_ba_crc_hi << 8) | byte);
        uint16_t crc_calc = crc16_xmodem(g_ba_data, g_ba_block_size);
        g_ba_state = BA_WAIT_MARKER;
        if (crc_recv != crc_calc || (uint8_t)(255 - g_ba_blk) != g_ba_blk_c) {
            xfer_emit(NAK);
            return;
        }
        recv_block_ready();
        break;
    }
    default: break;
    }
}

// ── shared entry points ──────────────────────────────────────────────────────

bool fs_xfer_rx_active(void) { return g_dir != XFER_IDLE; }

void fs_xfer_rx_byte(uint8_t byte) {
    if (g_dir == XFER_SENDING) send_rx_byte(byte);
    else if (g_dir == XFER_RECEIVING) recv_rx_byte(byte);
}
