// Robot/io/limb_bus/limb_bus_node.c — see limb_bus_node.h.

#include <stdbool.h>

#include "limb_bus_node.h"
#include "limb_bus.h"
#include "tea.h"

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
}
