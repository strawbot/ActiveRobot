// Robot/io/limb_bus/limb_bus_update_sender.h — controller-side firmware
// sender, the other half of limb_bus_update_receiver (protocol §8.5).
//
// Board-agnostic: it drives limb_bus.h's send functions and listens on
// limb_bus_maint_frame_event, so it takes the image as a plain pointer and
// reports through a callback. It owns limb_bus_maint_frame_event and
// limb_bus_tx_complete_event (both single-slot, tea.h when()/never()) for
// as long as a transfer runs.
//
// What it does, and why it is not tuned to any board:
//   - BEGIN, then keep up to the node's advertised `window` chunks
//     outstanding. The node says how many it can take; nothing is probed.
//   - Every ACK names its chunk (offset echo), so any window size is
//     unambiguous and duplicate/late ACKs are harmless.
//   - Loss is silence. An ack for a chunk sent after an unacked one proves
//     the earlier chunk lost (wire and node are in order): resend it at
//     once. No progress for CHUNK_TIMEOUT_MS -> resend from the lowest
//     unacked chunk. Either way, window 1, then double per clean window back
//     up to the advertised value.
//   - After every chunk is acked, END. If the node reports missing chunks
//     or a CRC mismatch, ask STATUS, adopt the node's bitmap, resend only
//     the holes, END again.
//
// The board must fire limb_bus_tx_complete_event (via later()) once per
// frame that finishes transmitting: the sender never hands the driver more
// frames than its TX queue holds (two). A board that never fires it hangs
// at the first timeout-recovery, not silently corrupts anything.

#ifndef ROBOT_IO_LIMB_BUS_UPDATE_SENDER_H
#define ROBOT_IO_LIMB_BUS_UPDATE_SENDER_H

#include <stdbool.h>
#include <stdint.h>
#include "limb_bus.h"

// result.fail
#define LIMB_SEND_OK             0U
#define LIMB_SEND_BEGIN_REFUSED  1U // node refused BEGIN (see last_status)
#define LIMB_SEND_NO_ANSWER      2U // too many timeouts in a row with no progress
#define LIMB_SEND_NODE_ERROR     3U // node refused a chunk (see last_status)
#define LIMB_SEND_END_FAILED     4U // END still failing after the repair rounds

typedef struct {
    bool ok;
    uint8_t fail;          // LIMB_SEND_*
    uint8_t last_status;   // last non-OK LIMB_FW_ERR_* the node sent
    uint32_t total_ms;
    uint32_t chunks_total; // chunks in the image
    uint32_t chunks_sent;  // chunk frames handed to the driver, resends included
    uint32_t timeouts;     // chunk-ack timeouts
    uint32_t fast_resends; // chunks resent at once because a later chunk was acked first
    uint32_t repairs;      // STATUS/repair rounds after END failed
    uint8_t window;        // what the node advertised
    uint16_t chunk_us;     // ... and its sustainable chunk interval
} limb_update_send_result_t;

// limb_bus_update_send — start a transfer over bus b of image[0..size) whose
// whole-image CRC32 (header crc field read as zero, see the receiver) is
// whole_image_crc32. `image` must stay valid until done() runs. done() is
// called once, from the action queue, with ok/fail set. Returns false (and
// never calls done) if a transfer is already running (on any bus: one at a time).
bool limb_bus_update_send(limb_bus_t *b, uint32_t module_type, uint32_t fw_version,
                          const uint8_t *image, uint32_t size, uint32_t whole_image_crc32,
                          void (*done)(const limb_update_send_result_t *result));

bool limb_bus_update_send_busy(void);

#endif // ROBOT_IO_LIMB_BUS_UPDATE_SENDER_H
