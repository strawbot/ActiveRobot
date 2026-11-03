// Robot/io/limb_bus/limb_bus.c — see limb_bus.h for the API contract.
//
// CRC-8/SMBUS (poly 0x07, init 0x00, no reflection) over TYPE, FRAME_CNT
// and PAYLOAD — same algorithm already verified against the protocol's
// own check value (crc8("123456789") == 0xF4) in the bench substitute
// node's limb_frame.c. Receive assembly is byte-at-a-time (fed from the
// board's UART RX queue) rather than bulk, since nothing in this project
// may block waiting for a fixed-size buffer to fill.

#include <stdbool.h>

#include "limb_bus.h"
#include "tea.h"
#include "cli.h"
#include "printers.h"

static const limb_bus_hw_t *hw;

static uint8_t crc8(const uint8_t *data, size_t len) {
    uint8_t crc = 0x00U;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80U) ? (uint8_t)((crc << 1) ^ 0x07U) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

// CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, not reflected) -- the
// maintenance-frame transport check, see limb_bus.h's header comment on
// the MAINT_FW_* frame family.
static uint16_t crc16(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x8000U) ? (uint16_t)((crc << 1) ^ 0x1021U) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

// A frame's payload length depends on TYPE *and* direction: a request
// (controller -> node) and its reply (node -> controller) carry different
// payload sizes for the same TYPE byte (protocol SS4). The receive
// assembler has to know which one it's parsing -- limb_bus_node_init()
// flips this for the node role; the controller role (limb_bus_cli_ping())
// is the default, since that's this file's original and still only
// built-in caller.
static bool g_is_node_role;

void limb_bus_set_node_role(bool is_node) {
    g_is_node_role = is_node;
}

static uint8_t payload_len_for_type(uint8_t type) {
    if (g_is_node_role) {
        // Parsing requests: payload sizes per protocol SS4's request table.
        switch (type) {
            case LIMB_TYPE_PING:      return 0U;
            case LIMB_TYPE_CALIBRATE: return 1U;
            case LIMB_TYPE_SET:       return 4U;
            default:                  return 0U;
        }
    }
    // Parsing replies: payload sizes per protocol SS4's reply table,
    // matching Robot/io/limb_bus/limb_bus_node.c's build side exactly.
    switch (type) {
        case LIMB_TYPE_PING:      return 3U;
        case LIMB_TYPE_CALIBRATE: return 2U;
        case LIMB_TYPE_SET:       return 1U;
        default:                  return 0U;
    }
}

// ── receive assembly ────────────────────────────────────────────
// RX_TYPE is shared by both frame shapes -- it's the one byte that
// decides which state path follows (LIMB_TYPE_IS_MAINT). RX_FRAME_CNT.
// .RX_CRC are the short (bus-mode) frame's states, unchanged from
// before this file grew maintenance frames; RX_MAINT_* are the new,
// variable-length maintenance-frame states.
typedef enum {
    RX_TYPE, RX_FRAME_CNT, RX_PAYLOAD, RX_CRC,
    RX_MAINT_LEN_LO, RX_MAINT_LEN_HI, RX_MAINT_PAYLOAD,
    RX_MAINT_CRC_LO, RX_MAINT_CRC_HI,
} rx_state_t;
static rx_state_t rx_state;
static uint8_t rx_buf[LIMB_BUS_FRAME_MAX];
static uint8_t rx_len;  // bytes accumulated so far in rx_buf (TYPE..payload)
static uint8_t rx_plen; // payload length for the frame in progress

// rx_maint_buf holds TYPE+LEN_LO+LEN_HI+payload (everything crc16()
// covers) as it arrives; rx_maint_len is the declared payload length
// from LEN_LO/LEN_HI, rx_maint_got the payload bytes received so far.
static uint8_t rx_maint_buf[3U + LIMB_MAINT_PAYLOAD_MAX];
static uint16_t rx_maint_len;
static uint16_t rx_maint_got;
static uint8_t rx_maint_crc_lo;

Event limb_bus_frame_event;
static limb_bus_frame_t last_frame;

Event limb_bus_maint_frame_event;
static limb_bus_maint_frame_t last_maint_frame;

static void rx_reset(void) {
    rx_state = RX_TYPE;
    rx_len = 0;
}

// Frame-level diagnostic counters -- see limb_bus_debug_status().
static uint32_t g_limb_bus_frames_ok, g_limb_bus_frames_bad;
static uint8_t g_last_bad_buf[LIMB_BUS_FRAME_MAX];
static uint8_t g_last_bad_len, g_last_bad_got, g_last_bad_want;

static uint32_t g_limb_bus_maint_ok, g_limb_bus_maint_bad;

void limb_bus_bind_hw(const limb_bus_hw_t *ops) {
    hw = ops;
}

void limb_bus_init(void) {
    rx_reset();
}

void limb_bus_feed_rx(uint8_t byte) {
    switch (rx_state) {
    case RX_TYPE:
        if (byte == 0x00U || byte == 0xFFU) {
            return; // protocol SS4: deliberately unused TYPE values
        }
        if (LIMB_TYPE_IS_MAINT(byte)) {
            rx_maint_buf[0] = byte;
            rx_state = RX_MAINT_LEN_LO;
            break;
        }
        rx_plen = payload_len_for_type(byte);
        rx_buf[0] = byte;
        rx_len = 1U;
        rx_state = RX_FRAME_CNT;
        break;

    case RX_FRAME_CNT:
        rx_buf[rx_len++] = byte;
        rx_state = (rx_plen > 0U) ? RX_PAYLOAD : RX_CRC;
        break;

    case RX_PAYLOAD:
        rx_buf[rx_len++] = byte;
        if (rx_len == (uint8_t)(2U + rx_plen)) {
            rx_state = RX_CRC;
        }
        break;

    case RX_CRC: {
        uint8_t want = crc8(rx_buf, (size_t)(2U + rx_plen));
        if (want == byte) {
            last_frame.type = rx_buf[0];
            last_frame.frame_cnt = rx_buf[1];
            last_frame.payload_len = rx_plen;
            for (uint8_t i = 0; i < rx_plen; i++) {
                last_frame.payload[i] = rx_buf[2U + i];
            }
            g_limb_bus_frames_ok++;
            (*limb_bus_frame_event)();
        } else {
            g_limb_bus_frames_bad++;
            g_last_bad_len = (uint8_t)(2U + rx_plen);
            for (uint8_t i = 0; i < g_last_bad_len && i < sizeof(g_last_bad_buf); i++) {
                g_last_bad_buf[i] = rx_buf[i];
            }
            g_last_bad_got = byte;
            g_last_bad_want = want;
        }
        rx_reset();
        break;
    }

    case RX_MAINT_LEN_LO:
        rx_maint_buf[1] = byte;
        rx_state = RX_MAINT_LEN_HI;
        break;

    case RX_MAINT_LEN_HI:
        rx_maint_buf[2] = byte;
        rx_maint_len = (uint16_t)(rx_maint_buf[1] | ((uint16_t)byte << 8));
        rx_maint_got = 0;
        if (rx_maint_len > LIMB_MAINT_PAYLOAD_MAX) {
            // Can't possibly be a well-formed frame -- resync on TYPE
            // rather than walking off the end of rx_maint_buf.
            g_limb_bus_maint_bad++;
            rx_reset();
            break;
        }
        rx_state = (rx_maint_len > 0U) ? RX_MAINT_PAYLOAD : RX_MAINT_CRC_LO;
        break;

    case RX_MAINT_PAYLOAD:
        rx_maint_buf[3U + rx_maint_got++] = byte;
        if (rx_maint_got == rx_maint_len) {
            rx_state = RX_MAINT_CRC_LO;
        }
        break;

    case RX_MAINT_CRC_LO:
        rx_maint_crc_lo = byte;
        rx_state = RX_MAINT_CRC_HI;
        break;

    case RX_MAINT_CRC_HI: {
        size_t hdr_len = 3U + (size_t)rx_maint_len;
        uint16_t want = crc16(rx_maint_buf, hdr_len);
        uint16_t got = (uint16_t)(rx_maint_crc_lo | ((uint16_t)byte << 8));
        if (want == got) {
            last_maint_frame.type = rx_maint_buf[0];
            last_maint_frame.payload_len = rx_maint_len;
            for (uint16_t i = 0; i < rx_maint_len; i++) {
                last_maint_frame.payload[i] = rx_maint_buf[3U + i];
            }
            g_limb_bus_maint_ok++;
            (*limb_bus_maint_frame_event)();
        } else {
            g_limb_bus_maint_bad++;
        }
        rx_reset();
        break;
    }
    }
}

void limb_bus_debug_status(void) {
    print("limb_bus: frames_ok="); printDec0(g_limb_bus_frames_ok);
    print(" frames_bad="); printDec0(g_limb_bus_frames_bad);
    print(" last type="); printDec0(last_frame.type);
    print(" fc="); printDec0(last_frame.frame_cnt);
    printCr();
    if (g_limb_bus_frames_bad) {
        print("limb_bus: last bad buf=[");
        for (uint8_t i = 0; i < g_last_bad_len; i++) {
            if (i) print(" ");
            printDec0(g_last_bad_buf[i]);
        }
        print("] got="); printDec0(g_last_bad_got);
        print(" want="); printDec0(g_last_bad_want);
        printCr();
    }
    print("limb_bus: maint_ok="); printDec0(g_limb_bus_maint_ok);
    print(" maint_bad="); printDec0(g_limb_bus_maint_bad);
    print(" last maint type="); printDec0(last_maint_frame.type);
    printCr();
}

const limb_bus_frame_t *limb_bus_last_frame(void) {
    return &last_frame;
}

const limb_bus_maint_frame_t *limb_bus_last_maint_frame(void) {
    return &last_maint_frame;
}

// ── send ────────────────────────────────────────────────────────
// Static, not a local: the board's send() hook (R_SCI_UART_Write on Nano)
// only writes the first byte synchronously and retains a POINTER to this
// buffer for its TX-empty interrupt to fetch the rest from later -- a
// stack-local buffer here would be dangling by the time that ISR runs,
// silently corrupting every byte after the first. One frame in flight at
// a time (per limb_bus.h) is all this protocol ever needs.
static uint8_t tx_buf[LIMB_BUS_FRAME_MAX];

void limb_bus_send_frame(uint8_t type, uint8_t frame_cnt, const uint8_t *payload, uint8_t plen) {
    tx_buf[0] = type;
    tx_buf[1] = frame_cnt;
    for (uint8_t i = 0; i < plen; i++) {
        tx_buf[2U + i] = payload[i];
    }
    size_t crc_len = 2U + plen;
    tx_buf[crc_len] = crc8(tx_buf, crc_len);
    if (hw && hw->send) {
        hw->send(tx_buf, crc_len + 1U);
    }
}

// Static for the same reason as tx_buf above -- the board's send() hook
// may only retain a pointer for its TX-empty interrupt to drain from
// later.
//
// Two of them, alternating: the board is allowed to be sending one
// maintenance frame while holding a second one queued behind it (see
// limb_bus_hw_t's contract in limb_bus.h), so the frame being built now
// must not be the buffer the previous call just handed off. That is
// what lets back-to-back chunks leave with no idle gap on the wire --
// the second is already waiting when the first finishes, instead of
// being built only after a "TX done" notice has made its way through
// the scheduler (~2 ms per chunk, measured, limb_board/
// SMA_Limb_Bus_Firmware_Update.md §9.14). Depth is exactly two: a third
// call before the first completes would overwrite a buffer still queued.
static uint8_t tx_maint_buf[2][3U + LIMB_MAINT_PAYLOAD_MAX + 2U];
static uint8_t tx_maint_idx;

void limb_bus_send_maint_frame(uint8_t type, const uint8_t *payload, uint16_t len) {
    if (len > LIMB_MAINT_PAYLOAD_MAX) {
        return;
    }
    uint8_t *tb = tx_maint_buf[tx_maint_idx];
    tx_maint_idx ^= 1U;
    tb[0] = type;
    tb[1] = (uint8_t)(len & 0xFFU);
    tb[2] = (uint8_t)(len >> 8);
    for (uint16_t i = 0; i < len; i++) {
        tb[3U + i] = payload[i];
    }
    size_t hdr_len = 3U + (size_t)len;
    uint16_t crc = crc16(tb, hdr_len);
    tb[hdr_len] = (uint8_t)(crc & 0xFFU);
    tb[hdr_len + 1U] = (uint8_t)(crc >> 8);
    if (hw && hw->send) {
        hw->send(tb, hdr_len + 2U);
    }
}

// Little-endian encode -- matches limb_bus.h's MAINT_FW_* payload layout.
static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

void limb_bus_send_fw_begin(uint32_t module_type, uint32_t fw_version,
                             uint32_t total_size, uint32_t whole_image_crc32) {
    uint8_t payload[16];
    put_le32(&payload[0], module_type);
    put_le32(&payload[4], fw_version);
    put_le32(&payload[8], total_size);
    put_le32(&payload[12], whole_image_crc32);
    limb_bus_send_maint_frame(LIMB_TYPE_MAINT_FW_BEGIN, payload, sizeof(payload));
}

void limb_bus_send_fw_chunk(uint32_t session_token, uint32_t offset, const uint8_t *data, uint16_t len) {
    static uint8_t payload[8U + LIMB_MAINT_CHUNK_MAX];
    if (len > LIMB_MAINT_CHUNK_MAX) {
        return;
    }
    put_le32(&payload[0], session_token);
    put_le32(&payload[4], offset);
    for (uint16_t i = 0; i < len; i++) {
        payload[8U + i] = data[i];
    }
    limb_bus_send_maint_frame(LIMB_TYPE_MAINT_FW_CHUNK, payload, (uint16_t)(8U + len));
}

void limb_bus_send_fw_end(uint32_t session_token) {
    uint8_t payload[4];
    put_le32(&payload[0], session_token);
    limb_bus_send_maint_frame(LIMB_TYPE_MAINT_FW_END, payload, sizeof(payload));
}

static uint8_t next_frame_cnt;

uint8_t limb_bus_send_ping(void) {
    uint8_t fc = next_frame_cnt++;
    limb_bus_send_frame(LIMB_TYPE_PING, fc, (const uint8_t *)0, 0U);
    return fc;
}

// ── CLI word ────────────────────────────────────────────────────
static uint8_t ping_sent_cnt;
static bool ping_pending;

static void ping_timeout(void) {
    if (!ping_pending) {
        return;
    }
    ping_pending = false;
    never(limb_bus_frame_event);
    print("limb-ping: timeout\n");
}

static void ping_reply(void) {
    if (!ping_pending) {
        return;
    }
    const limb_bus_frame_t *f = limb_bus_last_frame();
    if (f->type != LIMB_TYPE_PING || f->frame_cnt != ping_sent_cnt) {
        return; // not the reply we're waiting for -- keep waiting
    }
    ping_pending = false;
    stop_te(ping_timeout);
    never(limb_bus_frame_event);
    print("limb-ping: ok health=");
    printDec0(f->payload[0]);
    print(" fault=");
    printDec0(f->payload[1]);
    print(" fw=");
    printDec0(f->payload[2]);
    printCr();
}

void limb_bus_cli_ping(void) {
    ping_sent_cnt = limb_bus_send_ping();
    ping_pending = true;
    when(limb_bus_frame_event, ping_reply);
    after(msec(100), ping_timeout);
}
