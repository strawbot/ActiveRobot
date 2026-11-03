// Robot/io/limb_bus/limb_bus_update_receiver.c — see the header for the
// contract. CRC32 here is CRC-32/ISO-HDLC, same variant and same
// skip-the-crc-field-itself trick as limb_board/patch_limb_app_header.py
// and board-Nucleo446/boot_check/main.c's crc32_skip_field() -- this is
// the third independent implementation of that same algorithm in this
// project (host-side Python, board-local stub, here), which is the right
// amount of duplication: the stub is deliberately standalone (see its own
// file header), and this one is Robot-layer code that must not depend on
// either.

#include "limb_bus_update_receiver.h"

#include <string.h>

#include "tea.h" // after()/stop_te() for the idle timeout -- see the header

static limb_bus_update_hw_t g_hw;
static uint32_t g_app_slot_size;
static uint32_t g_own_module_type;

static bool g_in_progress;
static uint32_t g_total_size;
static uint32_t g_whole_image_crc32;
static uint32_t g_session_token;

static void idle_timeout(void) {
    // Not a safety mechanism -- see the header's note on
    // LIMB_BUS_UPDATE_IDLE_TIMEOUT_MSEC. Just stop honoring this
    // session's token; APP_LOWER/UPDATE_META are untouched either way.
    g_in_progress = false;
}

static void rearm_idle_timer(void) {
    stop_te(idle_timeout);
    after(msec(LIMB_BUS_UPDATE_IDLE_TIMEOUT_MSEC), idle_timeout);
}

void limb_bus_update_receiver_bind_hw(const limb_bus_update_hw_t *hw) {
    g_hw = *hw;
}

void limb_bus_update_receiver_init(uint32_t app_slot_size, uint32_t own_module_type) {
    g_app_slot_size = app_slot_size;
    g_own_module_type = own_module_type;
    g_in_progress = false;
    g_session_token = LIMB_UPDATE_SESSION_NONE;
}

bool limb_bus_update_begin(uint32_t module_type, uint32_t fw_version,
                            uint32_t total_size, uint32_t whole_image_crc32,
                            uint32_t *out_token) {
    (void)fw_version; // see header -- not acted on at this layer
    g_in_progress = false;
    stop_te(idle_timeout); // a Begin always wins -- see the header's note

    if (module_type != g_own_module_type) return false;
    if (total_size == 0 || total_size > g_app_slot_size) return false;
    if (total_size <= LIMB_APP_HEADER_OFFSET + 16U) return false; // must hold a full header

    if (!g_hw.erase_range(0, total_size)) return false;

    g_total_size = total_size;
    g_whole_image_crc32 = whole_image_crc32;
    g_session_token++; // never 0 -- LIMB_UPDATE_SESSION_NONE stays reserved
    if (g_session_token == LIMB_UPDATE_SESSION_NONE) g_session_token++; // wrap-around, once in 4 billion Begins
    g_in_progress = true;
    rearm_idle_timer();
    *out_token = g_session_token;
    return true;
}

bool limb_bus_update_chunk(uint32_t token, uint32_t offset, const uint8_t *data, uint32_t len) {
    if (!g_in_progress || token != g_session_token) return false;
    if (offset > g_total_size || len > g_total_size - offset) return false;

    if (!g_hw.write_range(offset, data, len)) return false;
    rearm_idle_timer();
    return true;
}

// Same bit-by-bit CRC-32/ISO-HDLC as the stub's crc32_raw() -- see the
// file header on why this is duplicated rather than shared.
static uint32_t crc32_raw(uint32_t crc, const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(crc & 1U)));
        }
    }
    return crc;
}

#define READBACK_CHUNK 64U

// CRC32 over the staged image [0, g_total_size), read back through
// g_hw.read_range in fixed-size pieces (no heap in Robot -- a static
// buffer, not a VLA sized by the image), with the header's own crc32
// field (at LIMB_APP_HEADER_OFFSET+8, 4 bytes) treated as zero -- matches
// how patch_limb_app_header.py computed whole_image_crc32 in the first
// place.
static bool staged_image_crc32(uint32_t *out_crc) {
    static uint8_t buf[READBACK_CHUNK];
    const uint32_t field_off = LIMB_APP_HEADER_OFFSET + 8U;
    const uint32_t field_end = field_off + 4U;

    uint32_t crc = 0xFFFFFFFFU;
    for (uint32_t off = 0; off < g_total_size; off += READBACK_CHUNK) {
        uint32_t n = g_total_size - off;
        if (n > READBACK_CHUNK) n = READBACK_CHUNK;
        if (!g_hw.read_range(off, buf, n)) return false;

        // Zero out whatever part of the crc32 field falls in this piece,
        // if any -- the overlap check has to come first: once off is
        // past field_end, "field_end - off" below would underflow (both
        // are uint32_t) into a huge length and hand memset() a bogus
        // size instead of just correctly finding no overlap.
        uint32_t chunk_end = off + n;
        if (field_off < chunk_end && field_end > off) {
            uint32_t ov_start = (field_off > off) ? field_off - off : 0;
            uint32_t ov_end_abs = (field_end < chunk_end) ? field_end : chunk_end;
            memset(buf + ov_start, 0, ov_end_abs - off - ov_start);
        }

        crc = crc32_raw(crc, buf, n);
    }
    *out_crc = crc ^ 0xFFFFFFFFU;
    return true;
}

bool limb_bus_update_end(uint32_t token) {
    if (!g_in_progress || token != g_session_token) return false;
    g_in_progress = false;
    stop_te(idle_timeout); // this session is resolved, one way or the other

    uint32_t crc;
    if (!staged_image_crc32(&crc)) return false;
    if (crc != g_whole_image_crc32) return false;

    limb_update_meta_t rec = {
        .magic = LIMB_UPDATE_META_MAGIC,
        .size = g_total_size,
        .crc32 = g_whole_image_crc32,
        .reserved = 0,
    };
    return g_hw.write_meta(&rec);
}
