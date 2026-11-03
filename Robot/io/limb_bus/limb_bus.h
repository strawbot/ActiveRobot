// Robot/io/limb_bus/limb_bus.h — limb-bus controller-side frame protocol.
//
// Board-agnostic: the board supplies one hook (raw byte send) through
// limb_bus_bind_hw() and feeds received bytes one at a time through
// limb_bus_feed_rx() as its own UART ISR/queue delivers them — no vendor
// headers, no pin maps, see Robot/CLAUDE.md. Frame layout, CRC-8/SMBUS and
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

// Board-supplied hook. Fire-and-forget: the hardware/ISR drives completion,
// this driver does not wait for it.
typedef struct {
    void (*send)(const uint8_t *buf, size_t len);
} limb_bus_hw_t;

// limb_bus_bind_hw — call once, before limb_bus_init().
void limb_bus_bind_hw(const limb_bus_hw_t *hw);

// limb_bus_init — reset the receive assembler.
void limb_bus_init(void);

// limb_bus_set_node_role — a request and its reply carry different
// payload lengths for the same TYPE byte (protocol SS4), so the receive
// assembler needs to know which side of the link it's parsing. Call once
// before feeding any bytes: limb_bus_node_init() does this for the node
// role; the controller role (the default, false) never needs to call it.
void limb_bus_set_node_role(bool is_node);

// limb_bus_feed_rx — call once per byte as the board's UART delivers it
// (e.g. from a `later()`-scheduled RX-drain action, not from the ISR
// itself). Assembles and CRC-validates a frame internally; fires
// limb_bus_frame_event once a good one lands.
void limb_bus_feed_rx(uint8_t byte);

// Fires (no arguments) when limb_bus_last_frame() holds a freshly
// validated frame. Only one handler at a time, per tea.h's when()/never().
extern Event limb_bus_frame_event;

// limb_bus_last_frame — the most recently validated frame. Valid only
// when called from (or after) a limb_bus_frame_event handler.
const limb_bus_frame_t *limb_bus_last_frame(void);

// limb_bus_send_frame — build (CRC included) and send one frame of the
// given type. Used directly by a node role to send a reply; the
// controller role's limb_bus_send_ping() is a thin wrapper over this for
// the one request type it sends.
void limb_bus_send_frame(uint8_t type, uint8_t frame_cnt, const uint8_t *payload, uint8_t plen);

// limb_bus_send_ping — build and send a PING frame (frame_cnt
// auto-increments). Returns the frame_cnt used, to match against the
// reply.
uint8_t limb_bus_send_ping(void);

// CLI word: ( -- ) sends a PING and prints the outcome once the reply
// lands, or "timeout" after 100 ms.
void limb_bus_cli_ping(void);

// limb_bus_debug_status — CLI word: print frames_ok/frames_bad CRC
// counters, the last validated frame's type/frame_cnt, and (once
// frames_bad > 0) the last rejected frame's raw bytes and the CRC byte it
// got vs wanted. Independent of the ping/timeout machinery -- works for
// either role.
void limb_bus_debug_status(void);

#endif // ROBOT_IO_LIMB_BUS_H
