// Robot/io/limb_bus/limb_bus.h — limb-bus controller-side frame protocol.
//
// Board-agnostic: the board supplies one hook (raw byte send) to
// limb_bus_init() and feeds received bytes one at a time through
// limb_bus_feed_rx() as its own UART ISR/queue delivers them — no vendor
// headers, no pin maps, see Robot/CLAUDE.md.
//
// One limb_bus_t is one bus (one UART line, one far end): everything below takes the
// bus as its first argument. A node has one bus, a controller as many as it has limb
// buses (Strawbot: up to six); the board allocates the structs statically. Frame layout, CRC-8/SMBUS and
// command set are per SMA_Limb_Bus_Protocol.md SS2/SS4; ported from
// limb_board/bench_bringup/sma_node_substitute/src/limb_frame.c, which
// verified the CRC against the protocol's own check value.
//
// This is the controller side only: it sends requests (PING so far) and
// validates replies. It does not implement discovery, token-mode timing,
// or multi-node addressing — those are still open per BRINGUP_PLAN.md.

#ifndef ROBOT_IO_LIMB_BUS_H
#define ROBOT_IO_LIMB_BUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ttypes.h"

#define LIMB_BUS_PAYLOAD_MAX 4U
#define LIMB_BUS_FRAME_MAX   7U // TYPE + FRAME_CNT + up to 4 payload + CRC8

#define LIMB_TYPE_PING      0x01U
#define LIMB_TYPE_CALIBRATE 0x02U
#define LIMB_TYPE_SET       0x03U

typedef struct {
    uint8_t type;
    uint8_t frame_cnt;
    uint8_t payload[LIMB_BUS_PAYLOAD_MAX];
    uint8_t payload_len;
} limb_bus_frame_t;

// ── Maintenance-mode frames (MAINT_FW_BEGIN/CHUNK/END, SMA_Limb_Bus_
// Protocol.md §8.4) ─────────────────────────────────────────────────────
//
// A second, variable-length frame format, deliberately separate from the
// fixed TYPE+FRAME_CNT+payload(<=4)+CRC8 format above: a firmware chunk
// is far larger than anything PING/CALIBRATE/SET ever carries, and
// widening the frame-level assembler's one shared buffer/state machine
// to the chunk size for every frame would cost RAM and a CRC8-vs-CRC16
// branch on every single PING too. This was the open "maintenance-mode
// byte-level framing" item in SMA_Limb_Bus_Protocol.md §9 -- resolved
// here. Both formats are distinguished purely by TYPE: 0x01-0x03 (above)
// means the fixed short frame follows; 0x10-0x1F means this one does.
// They share one physical byte stream and one limb_bus_feed_rx() entry
// point, same wire, same UART, just two frame shapes on it.
//
// Wire layout: TYPE(1) + LEN_LO(1) + LEN_HI(1) + payload(LEN bytes,
// LEN <= LIMB_MAINT_PAYLOAD_MAX) + CRC16_LO(1) + CRC16_HI(1), all
// little-endian. CRC16 is CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF,
// not reflected) over TYPE+LEN_LO+LEN_HI+payload -- the same variant
// SMA_Limb_Bus_Protocol.md §8.4 already names for MAINT_FW_CHUNK's
// transport integrity; reused uniformly across all four MAINT_FW_* types
// here rather than inventing a second transport check just for
// BEGIN/END, which are both small and no less worth protecting in
// transit. This is purely a transport-layer check -- it catches a
// mangled byte on the wire. The check that actually decides whether a
// device boots or bricks is the whole-image CRC32 in
// limb_bus_update_receiver.c's limb_bus_update_end(), unrelated to this
// one.
//
// MAINT_FW_BEGIN payload (16 bytes): module_type(u32) + fw_version(u32)
//   + total_size(u32) + whole_image_crc32(u32), all little-endian.
// MAINT_FW_CHUNK payload (8 + up to LIMB_MAINT_CHUNK_MAX bytes):
//   session_token(u32) + offset(u32) + up to LIMB_MAINT_CHUNK_MAX bytes
//   of data, all little-endian.
// MAINT_FW_END payload (4 bytes): session_token(u32), little-endian.
// MAINT_FW_ACK payload (protocol §8.5): status(1, 0 = ok) +
//   session_token(u32) + offset(u32) -- 9 bytes, always, in reply to
//   BEGIN/CHUNK/END. token echoes the request's (the new session's token
//   on a successful BEGIN, 0 on a refused one); offset echoes a CHUNK's
//   offset (0 for BEGIN/END), so an ACK always says which chunk it is for.
//   A successful BEGIN ack appends the node's limits: window(1) +
//   chunk_us(2) + chunk_max(2) = 14 bytes. Use limb_bus_parse_fw_ack().
// MAINT_FW_STATUS: empty request, no session needed. Its reply
//   (MAINT_FW_STATUS_REPLY) carries the node's limits and a bitmap of the
//   chunks it holds -- see limb_bus_parse_fw_status().
//
// The session token exists to reject a *stale* CHUNK/END -- one left
// over from an attempt the controller itself abandoned (crashed,
// rebooted, or just gave up and restarted) -- from being misapplied to
// whatever session is current now. A fresh BEGIN always wins regardless
// of token (see limb_bus_update_begin()'s own doc comment): restarting
// the whole sequence after a reboot is already a correct, sufficient
// recovery with no separate abort/reset message needed. What the token
// guards against is the other direction: a delayed/duplicated frame
// from the *old* session arriving after a *new* one has already begun.
// 1024, not 128: a deliberate experiment per the Zmodem-sized-frames
// question -- see limb_board/SMA_Limb_Bus_Firmware_Update.md §9.6 for
// the measured effect of this change (fewer, bigger chunks -- same
// per-chunk fixed overhead paid fewer times) and §9.7/9.8 for the next
// levers tried after it (RX queue depth, pipelining).
#define LIMB_MAINT_CHUNK_MAX   1024U
#define LIMB_MAINT_PAYLOAD_MAX 1032U // CHUNK's token(4) + offset(4) + LIMB_MAINT_CHUNK_MAX
// TYPE + LEN_LO + LEN_HI + payload + CRC16_LO + CRC16_HI
#define LIMB_MAINT_FRAME_MAX   (3U + LIMB_MAINT_PAYLOAD_MAX + 2U)

#define LIMB_TYPE_MAINT_FW_BEGIN 0x10U
#define LIMB_TYPE_MAINT_FW_CHUNK 0x11U
#define LIMB_TYPE_MAINT_FW_END   0x12U
#define LIMB_TYPE_MAINT_FW_STATUS       0x13U
#define LIMB_TYPE_MAINT_FW_ACK          0x18U
#define LIMB_TYPE_MAINT_FW_STATUS_REPLY 0x19U

// MAINT_FW_ACK status codes (protocol §8.5). 0 = ok; anything else failed.
#define LIMB_FW_OK             0U
#define LIMB_FW_ERR_REFUSED    1U // BEGIN: module type, size, or erase
#define LIMB_FW_ERR_NO_SESSION 2U // no session, stale token, or idled out
#define LIMB_FW_ERR_RANGE      3U // chunk offset/length outside the image
#define LIMB_FW_ERR_WRITE      4U // flash write failed
#define LIMB_FW_ERR_INCOMPLETE 5U // END: chunks missing (session stays open)
#define LIMB_FW_ERR_CRC        6U // END: whole-image CRC32 mismatch (session stays open)
#define LIMB_FW_ERR_COMMIT     7U // END: pending-commit record failed

// Most chunks a session can track (the receiver's bitmap size): 256 x
// LIMB_MAINT_CHUNK_MAX = 256 KiB, more than any node slot here.
#define LIMB_FW_MAX_CHUNKS 256U

// LIMB_TYPE_IS_MAINT — true for any TYPE byte that starts a long
// (LEN+CRC16) frame rather than a short (FRAME_CNT+CRC8) one. 0x10-0x1F
// is reserved for this whole family, not just the four types defined so
// far (MAINT_OPEN/CLOSE and CLI tunneling, protocol §8.2/§8.3, are
// unbuilt but belong in the same range when they land).
#define LIMB_TYPE_IS_MAINT(t) ((t) >= 0x10U && (t) <= 0x1FU)

typedef struct {
    uint8_t type;
    uint8_t payload[LIMB_MAINT_PAYLOAD_MAX];
    uint16_t payload_len;
} limb_bus_maint_frame_t;

// Board-supplied hook. Fire-and-forget: the hardware/ISR drives completion,
// this driver does not wait for it.
//
// send() may be called once more while a previous send() is still in
// flight (maintenance frames alternate between two buffers for exactly
// this reason -- see limb_bus_send_maint_frame()): the board must hold
// that second buffer and start it itself, from its own TX-complete
// interrupt, the moment the first finishes -- no idle gap, no trip
// through the scheduler. Both buffers stay valid until their own
// completion. A third call before the first completes is a caller bug.
// (Short bus-mode frames, limb_bus_send_frame(), still use one buffer:
// they are never queued back to back.)
typedef struct {
    void (*send)(const uint8_t *buf, size_t len);
} limb_bus_hw_t;

// One bus: its hardware hook, receive assembler, last frames, events, transmit buffers and
// counters. Treat the members as private except the three events (when()/never() on them)
// and the *_event fields' use below; use the functions for everything else.
//
// Sizes: rx_buf, last_maint_frame and the two tx_maint_buf are each about 1 KB (the maintenance
// frames carry firmware chunks), so a bus costs about 4.3 KB of RAM.
#define LIMB_BUS_RX_BUF_SIZE (3U + LIMB_MAINT_PAYLOAD_MAX + 2U)
typedef struct limb_bus {
    const limb_bus_hw_t *hw;
    bool is_node; // parsing requests (node) or replies (controller, the default)
    // fires once a good short / maintenance frame has landed; last_frame / last_maint_frame are valid in the handler
    Event frame_event;
    Event maint_frame_event;
    // fires once per frame handed to hw->send when its last byte has left the wire (the board does
    // later(*bus->tx_complete_event)); optional: a board that never fires it only gets stop-and-wait
    Event tx_complete_event;
    limb_bus_frame_t last_frame;
    limb_bus_maint_frame_t last_maint_frame;
    uint8_t rx_buf[LIMB_BUS_RX_BUF_SIZE];
    uint16_t rx_have;
    bool rx_in_sync;
    uint8_t tx_buf[LIMB_BUS_FRAME_MAX];
    uint8_t tx_maint_buf[2][LIMB_MAINT_FRAME_MAX];
    uint8_t tx_maint_idx;
    uint8_t next_frame_cnt;
    uint32_t frames_ok, frames_bad, maint_ok, maint_bad;
    uint8_t last_bad_buf[LIMB_BUS_FRAME_MAX];
    uint8_t last_bad_len, last_bad_got, last_bad_want;
} limb_bus_t;

// limb_bus_init — set up one bus: empty receive assembler, all events at no_action, hw as the
// send hook (or NULL: receive only). The bus is also entered in the CLI table (limb_bus_cli_*).
// node role: pass true on a limb node, false (a controller) otherwise -- a request and its
// reply carry different payload lengths for the same TYPE byte (protocol SS4), so the receive
// assembler needs to know which side of the link it is parsing.
void limb_bus_init(limb_bus_t *b, const limb_bus_hw_t *hw, bool is_node);

// The bus whose event handler is running (set just before frame_event / maint_frame_event
// fire, from limb_bus_feed_rx). For handlers shared between buses.
limb_bus_t *limb_bus_current(void);

// limb_bus_feed_rx — call once per byte as the board's UART delivers it
// (e.g. from a `later()`-scheduled RX-drain action, not from the ISR
// itself). Assembles and CRC-validates a frame internally; fires
// limb_bus_frame_event or limb_bus_maint_frame_event once a good one
// lands, depending on which of the two frame shapes the TYPE byte
// selected (see LIMB_TYPE_IS_MAINT above).
void limb_bus_feed_rx(limb_bus_t *b, uint8_t byte);

// b->frame_event fires (no arguments) when limb_bus_last_frame(b) holds a freshly
// validated frame. Only one handler at a time, per tea.h's when()/never().

// limb_bus_last_frame — the most recently validated frame. Valid only
// when called from (or after) a b->frame_event handler.
const limb_bus_frame_t *limb_bus_last_frame(const limb_bus_t *b);

// b->maint_frame_event fires (no arguments) when limb_bus_last_maint_frame(b) holds a freshly
// validated maintenance-mode frame. Separate from frame_event
// since the two frame shapes are unrelated traffic; only one handler at
// a time each, per tea.h's when()/never().

// limb_bus_last_maint_frame — the most recently validated maintenance
// frame. Valid only when called from (or after) a b->maint_frame_event handler.
const limb_bus_maint_frame_t *limb_bus_last_maint_frame(const limb_bus_t *b);

// limb_bus_send_maint_frame — build (LEN+CRC16 included) and send one
// maintenance-mode frame. len must be <= LIMB_MAINT_PAYLOAD_MAX.
void limb_bus_send_maint_frame(limb_bus_t *b, uint8_t type, const uint8_t *payload, uint16_t len);

// Controller-side senders for the three MAINT_FW_* requests -- thin
// payload-encoding wrappers over limb_bus_send_maint_frame(), same
// relationship limb_bus_send_ping() has to limb_bus_send_frame().
// session_token on Chunk/End must be the value the node's MAINT_FW_ACK
// reply to Begin carried (see limb_bus.h's frame-family comment above);
// board-NanoR4/Board/limb_fw_test.c is the first real caller.
void limb_bus_send_fw_begin(limb_bus_t *b, uint32_t module_type, uint32_t fw_version,
                             uint32_t total_size, uint32_t whole_image_crc32);
void limb_bus_send_fw_chunk(limb_bus_t *b, uint32_t session_token, uint32_t offset, const uint8_t *data, uint16_t len);
void limb_bus_send_fw_end(limb_bus_t *b, uint32_t session_token);
void limb_bus_send_fw_status(limb_bus_t *b);

// Decoded MAINT_FW_ACK. window/chunk_us/chunk_max are valid only when
// has_limits (a successful BEGIN's ack).
typedef struct {
    uint8_t status;
    uint32_t token;
    uint32_t offset;
    bool has_limits;
    uint8_t window;
    uint16_t chunk_us;
    uint16_t chunk_max;
} limb_fw_ack_t;

// Decoded MAINT_FW_STATUS_REPLY. bitmap points into the frame (valid only
// inside the frame event handler); bit i, LSB-first, = chunk i held.
typedef struct {
    bool session_open;
    uint32_t token;
    uint8_t window;
    uint16_t chunk_us;
    uint16_t chunk_max;
    uint16_t nchunks;
    const uint8_t *bitmap;
} limb_fw_status_t;

// Both return false if the frame is not that type or is malformed.
bool limb_bus_parse_fw_ack(const limb_bus_maint_frame_t *f, limb_fw_ack_t *out);
bool limb_bus_parse_fw_status(const limb_bus_maint_frame_t *f, limb_fw_status_t *out);

// b->tx_complete_event fires once per frame handed to send() when its last byte has left the
// wire -- "a TX buffer just became free". Optional: the board fires it
// (via later(), never from the ISR) if it wants a pipelined sender (see
// limb_bus_update_sender.h); a board that never fires it only gets
// stop-and-wait. Defaults to no action.

// limb_bus_send_frame — build (CRC included) and send one frame of the
// given type. Used directly by a node role to send a reply; the
// controller role's limb_bus_send_ping() is a thin wrapper over this for
// the one request type it sends.
void limb_bus_send_frame(limb_bus_t *b, uint8_t type, uint8_t frame_cnt, const uint8_t *payload, uint8_t plen);

// limb_bus_send_ping — build and send a PING frame (frame_cnt
// auto-increments). Returns the frame_cnt used, to match against the
// reply.
uint8_t limb_bus_send_ping(limb_bus_t *b);

// CLI words act on the selected bus: the first one initialised, until limb_bus_cli_select
// ( n -- ) picks the n-th (0 = first initialised).
// limb_bus_cli_ping: ( -- ) sends a PING and prints the outcome once the reply lands, or
// "timeout" after 100 ms. One ping in flight at a time.
void limb_bus_cli_ping(void);
void limb_bus_cli_select(void);

// limb_bus_debug_status — CLI word: print frames_ok/frames_bad CRC
// counters, the last validated frame's type/frame_cnt, and (once
// frames_bad > 0) the last rejected frame's raw bytes and the CRC byte it
// got vs wanted -- for short frames, plus the equivalent maint_ok/
// maint_bad CRC16 counters for maintenance-mode frames. Independent of
// the ping/timeout machinery -- works for either role. Prints the selected bus.
void limb_bus_debug_status(void);

// Number of buses initialised, and the n-th of them (NULL past the end).
uint8_t limb_bus_count(void);
limb_bus_t *limb_bus_get(uint8_t n);

#endif // ROBOT_IO_LIMB_BUS_H
