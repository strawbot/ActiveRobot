#include "limb_frame.h"

uint8_t limb_crc8(const uint8_t *data, size_t len) {
    uint8_t crc = 0x00u;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80u) ? (uint8_t)((crc << 1) ^ 0x07u) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

uint8_t limb_payload_len_for_type(uint8_t type) {
    switch (type) {
        case LIMB_TYPE_PING:      return 0u;
        case LIMB_TYPE_CALIBRATE: return 1u;
        case LIMB_TYPE_SET:       return 4u;
        default:                  return 0u;
    }
}

int limb_frame_parse(const uint8_t *buf, size_t buf_len, limb_frame_t *out) {
    if (buf_len < 2) {
        return 0;
    }
    uint8_t type = buf[0];
    if (type == 0x00u || type == 0xFFu) {
        return 0; /* protocol §4: deliberately unused TYPE values */
    }
    uint8_t plen;
    switch (type) {
        case LIMB_TYPE_PING:      plen = 0u; break;
        case LIMB_TYPE_CALIBRATE: plen = 1u; break;
        case LIMB_TYPE_SET:       plen = 4u; break;
        default:
            return 0; /* 0x04-0xFE: reserved, not handled by this bring-up firmware */
    }

    size_t frame_len = 2u + plen + 1u; /* TYPE, FRAME_CNT, payload, CRC8 */
    if (buf_len < frame_len) {
        return 0;
    }

    uint8_t crc = limb_crc8(buf, frame_len - 1u);
    if (crc != buf[frame_len - 1u]) {
        return 0;
    }

    out->type = type;
    out->frame_cnt = buf[1];
    out->payload_len = plen;
    for (uint8_t i = 0; i < plen; i++) {
        out->payload[i] = buf[2 + i];
    }
    return 1;
}

size_t limb_frame_build(const limb_frame_t *in, uint8_t *buf) {
    buf[0] = in->type;
    buf[1] = in->frame_cnt;
    for (uint8_t i = 0; i < in->payload_len; i++) {
        buf[2 + i] = in->payload[i];
    }
    size_t crc_len = 2u + in->payload_len;
    buf[crc_len] = limb_crc8(buf, crc_len);
    return crc_len + 1u;
}
