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

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v) {
    put_le16(p, (uint16_t)(v & 0xFFFFU));
    put_le16(p + 2, (uint16_t)(v >> 16));
}

// MAINT_FW_ACK, protocol §8.5: status + the request's token + the chunk
// offset it answers (0 for BEGIN/END), 9 bytes; a successful BEGIN adds the
// node's limits (14 bytes). Always a reply, so a sender can tell "refused"
// (an ACK with a status) from "lost" (silence).
static limb_bus_t *g_bus; // the node's one bus (limb_bus_node_init)

static void send_fw_ack(uint8_t status, uint32_t token, uint32_t offset, bool with_limits) {
    uint8_t payload[14];
    payload[0] = status;
    put_le32(&payload[1], token);
    put_le32(&payload[5], offset);
    uint16_t len = 9U;
    if (with_limits) {
        limb_bus_update_status_t st;
        limb_bus_update_status(&st);
        payload[9] = st.window;
        put_le16(&payload[10], st.chunk_us);
        put_le16(&payload[12], st.chunk_max);
        len = 14U;
    }
    limb_bus_send_maint_frame(g_bus, LIMB_TYPE_MAINT_FW_ACK, payload, len);
}

static void send_fw_status_reply(void) {
    static uint8_t payload[12U + LIMB_FW_MAX_CHUNKS / 8U];
    limb_bus_update_status_t st;
    limb_bus_update_status(&st);
    payload[0] = st.session_open ? 1U : 0U;
    put_le32(&payload[1], st.token);
    payload[5] = st.window;
    put_le16(&payload[6], st.chunk_us);
    put_le16(&payload[8], st.chunk_max);
    put_le16(&payload[10], st.nchunks);
    uint16_t nbytes = (uint16_t)((st.nchunks + 7U) / 8U);
    for (uint16_t i = 0; i < nbytes; i++) payload[12U + i] = st.bitmap[i];
    limb_bus_send_maint_frame(g_bus, LIMB_TYPE_MAINT_FW_STATUS_REPLY, payload, (uint16_t)(12U + nbytes));
}

static void maint_dispatch(void) {
    const limb_bus_maint_frame_t *f = limb_bus_last_maint_frame(g_bus);

    switch (f->type) {
    case LIMB_TYPE_MAINT_FW_BEGIN: {
        if (f->payload_len != 16U) {
            send_fw_ack(LIMB_FW_ERR_REFUSED, 0, 0, false);
            return;
        }
        uint32_t module_type = le32(&f->payload[0]);
        uint32_t fw_version = le32(&f->payload[4]);
        uint32_t total_size = le32(&f->payload[8]);
        uint32_t whole_image_crc32 = le32(&f->payload[12]);
        uint32_t token = 0;
        bool ok = limb_bus_update_begin(module_type, fw_version, total_size, whole_image_crc32, &token);
        if (ok) send_fw_ack(LIMB_FW_OK, token, 0, true);
        else send_fw_ack(limb_bus_update_error(), 0, 0, false);
        break;
    }

    case LIMB_TYPE_MAINT_FW_CHUNK: {
        if (f->payload_len < 8U) {
            send_fw_ack(LIMB_FW_ERR_RANGE, 0, 0, false);
            return;
        }
        uint32_t token = le32(&f->payload[0]);
        uint32_t offset = le32(&f->payload[4]);
        bool ok = limb_bus_update_chunk(token, offset, &f->payload[8], (uint32_t)(f->payload_len - 8U));
        send_fw_ack(ok ? LIMB_FW_OK : limb_bus_update_error(), token, offset, false);
        break;
    }

    case LIMB_TYPE_MAINT_FW_END: {
        if (f->payload_len != 4U) {
            send_fw_ack(LIMB_FW_ERR_REFUSED, 0, 0, false);
            return;
        }
        uint32_t token = le32(&f->payload[0]);
        bool ok = limb_bus_update_end(token);
        send_fw_ack(ok ? LIMB_FW_OK : limb_bus_update_error(), token, 0, false);
        // On success, the design doc's §4 model is: ack, then reset, so
        // the boot-check stub can do the actual copy-down. Left to the
        // board/caller, not here -- see limb_bus_update_receiver.h's own
        // note on why a vendor reset primitive doesn't belong in Robot/.
        break;
    }

    case LIMB_TYPE_MAINT_FW_STATUS:
        send_fw_status_reply();
        break;

    default:
        break; // unrecognized maintenance type -- no reply
    }
}

static void node_dispatch(void) {
    const limb_bus_frame_t *req = limb_bus_last_frame(g_bus);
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

    limb_bus_send_frame(g_bus, req->type, req->frame_cnt, payload, plen);
}

void limb_bus_node_init(limb_bus_t *b) {
    g_bus = b;
    b->is_node = true;
    when(b->frame_event, node_dispatch);
    when(b->maint_frame_event, maint_dispatch);
}
