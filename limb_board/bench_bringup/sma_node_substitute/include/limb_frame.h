#ifndef LIMB_FRAME_H
#define LIMB_FRAME_H

#include <stdint.h>
#include <stddef.h>

/* SMA_Limb_Bus_Protocol.md §2/§4. Fixed-length frames, no length byte --
 * length is implied by TYPE. */

#define LIMB_TYPE_PING      0x01u
#define LIMB_TYPE_CALIBRATE 0x02u
#define LIMB_TYPE_SET       0x03u

#define LIMB_PAYLOAD_MAX 4u /* SET's downstream payload is the largest: 4 bytes */
#define LIMB_FRAME_MAX (2u + LIMB_PAYLOAD_MAX + 1u) /* TYPE, FRAME_CNT, payload, CRC8 */

typedef struct {
    uint8_t type;
    uint8_t frame_cnt;
    uint8_t payload[LIMB_PAYLOAD_MAX];
    uint8_t payload_len;
} limb_frame_t;

/* CRC-8/SMBUS: poly 0x07, init 0x00, no reflection, no final XOR.
 * Check value for "123456789" is 0xF4 (protocol §2). */
uint8_t limb_crc8(const uint8_t *data, size_t len);

/* Downstream payload length for a given TYPE, or 0 if TYPE is unknown.
 * PING has a genuine 0-byte payload, so 0 is also a valid answer for it --
 * callers that need to tell "unknown type" apart from "PING" check type
 * first. */
uint8_t limb_payload_len_for_type(uint8_t type);

/* Parses exactly one frame out of buf (buf_len bytes: TYPE, FRAME_CNT,
 * payload, CRC8 -- no header before TYPE and nothing after CRC8, since the
 * token-mode slot framing around this is bus-layer, not this layer's job).
 * Returns 1 and fills *out on a structurally valid, CRC-good frame of a
 * known TYPE; returns 0 otherwise (protocol §2: a CRC mismatch means the
 * message did not arrive, full stop -- the caller must not act on *out in
 * that case). */
int limb_frame_parse(const uint8_t *buf, size_t buf_len, limb_frame_t *out);

/* Serializes *in into buf (buf must hold LIMB_FRAME_MAX bytes). Returns the
 * number of bytes written, including the trailing CRC8. */
size_t limb_frame_build(const limb_frame_t *in, uint8_t *buf);

#endif
