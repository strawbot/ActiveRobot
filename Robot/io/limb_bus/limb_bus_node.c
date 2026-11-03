// Robot/io/limb_bus/limb_bus_node.c — see limb_bus_node.h.

#include <stdbool.h>
#include <stdint.h>

#include "limb_bus_node.h"
#include "limb_bus.h"
#include "limb_bus_update_receiver.h"
#include "tea.h"

// Little-endian decode -- matches limb_bus.h's MAINT_FW_* payload layout.
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void send_fw_ack(bool ok) {
    uint8_t status = ok ? 0x00U : 0x01U;
    limb_bus_send_maint_frame(LIMB_TYPE_MAINT_FW_ACK, &status, 1U);
}

// Begin's ack is 5 bytes on success (status + the session token every
// following Chunk/End must echo -- see limb_bus.h) and 1 byte on
// failure (no session exists to hand out a token for).
static void send_fw_begin_ack(bool ok, uint32_t token) {
    uint8_t payload[5];
    payload[0] = ok ? 0x00U : 0x01U;
    if (!ok) {
        limb_bus_send_maint_frame(LIMB_TYPE_MAINT_FW_ACK, payload, 1U);
        return;
    }
    payload[1] = (uint8_t)(token & 0xFFU);
    payload[2] = (uint8_t)((token >> 8) & 0xFFU);
    payload[3] = (uint8_t)((token >> 16) & 0xFFU);
    payload[4] = (uint8_t)((token >> 24) & 0xFFU);
    limb_bus_send_maint_frame(LIMB_TYPE_MAINT_FW_ACK, payload, sizeof(payload));
}

static void maint_dispatch(void) {
    const limb_bus_maint_frame_t *f = limb_bus_last_maint_frame();

    switch (f->type) {
    case LIMB_TYPE_MAINT_FW_BEGIN: {
        if (f->payload_len != 16U) {
            send_fw_begin_ack(false, 0);
            return;
        }
        uint32_t module_type = le32(&f->payload[0]);
        uint32_t fw_version = le32(&f->payload[4]);
        uint32_t total_size = le32(&f->payload[8]);
        uint32_t whole_image_crc32 = le32(&f->payload[12]);
        uint32_t token = 0;
        bool ok = limb_bus_update_begin(module_type, fw_version, total_size, whole_image_crc32, &token);
        send_fw_begin_ack(ok, token);
        break;
    }

    case LIMB_TYPE_MAINT_FW_CHUNK: {
        if (f->payload_len < 8U) {
            send_fw_ack(false);
            return;
        }
        uint32_t token = le32(&f->payload[0]);
        uint32_t offset = le32(&f->payload[4]);
        bool ok = limb_bus_update_chunk(token, offset, &f->payload[8], (uint32_t)(f->payload_len - 8U));
        send_fw_ack(ok);
        break;
    }

    case LIMB_TYPE_MAINT_FW_END: {
        if (f->payload_len != 4U) {
            send_fw_ack(false);
            return;
        }
        uint32_t token = le32(&f->payload[0]);
        bool ok = limb_bus_update_end(token);
        send_fw_ack(ok);
        // On success, the design doc's §4 model is: ack, then reset, so
        // the boot-check stub can do the actual copy-down. Left to the
        // board/caller, not here -- see limb_bus_update_receiver.h's own
        // note on why a vendor reset primitive doesn't belong in Robot/.
        break;
    }

    default:
        break; // unrecognized maintenance type -- no reply
    }
}

static void node_dispatch(void) {
    const limb_bus_frame_t *req = limb_bus_last_frame();
    uint8_t payload[LIMB_BUS_PAYLOAD_MAX];
    uint8_t plen;

    switch (req->type) {
    case LIMB_TYPE_PING:
        plen = 3;
        payload[0] = 0x00; // health: OK
        payload[1] = 0x00; // fault flags: none
        payload[2] = 0x01; // fw version: bring-up v1
        break;

    case LIMB_TYPE_CALIBRATE:
        plen = 2;
        payload[0] = 0x00; // status: accepted
        payload[1] = 0x00; // fault flags: none
        break;

    case LIMB_TYPE_SET: {
        uint16_t on_a = (uint16_t)(req->payload[0] | ((req->payload[1] & 0x7FU) << 8));
        uint16_t on_b = (uint16_t)(req->payload[2] | ((req->payload[3] & 0x7FU) << 8));
        bool clamped = (on_a > 4000U) || (on_b > 4000U); // 4.0 ms ceiling, protocol SS4
        plen = 1;
        payload[0] = clamped ? 0x01U : 0x00U;
        break;
    }

    default:
        return; // unrecognized request type -- no reply
    }

    limb_bus_send_frame(req->type, req->frame_cnt, payload, plen);
}

void limb_bus_node_init(void) {
    limb_bus_set_node_role(true);
    when(limb_bus_frame_event, node_dispatch);
    when(limb_bus_maint_frame_event, maint_dispatch);
}
