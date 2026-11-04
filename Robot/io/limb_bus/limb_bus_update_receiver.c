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

#include "limb_bus.h" // LIMB_FW_* status codes, LIMB_FW_MAX_CHUNKS, LIMB_MAINT_CHUNK_MAX
#include "tea.h" // after()/stop_te() for the idle timeout, later() for the background prepare -- see the header

static limb_bus_update_hw_t g_hw;
static uint32_t g_app_slot_size;
static uint32_t g_own_module_type;

static bool g_in_progress;
static uint8_t g_error; // LIMB_FW_ERR_* of the last Begin/Chunk/End; LIMB_FW_OK on success
static uint32_t g_total_size;
// Chunk i = [i*LIMB_MAINT_CHUNK_MAX, min(+LIMB_MAINT_CHUNK_MAX, total)).
// Bit i is set once that whole chunk has been written -- the node's own
// account of what it holds, reported by STATUS and checked by END.
static uint8_t g_got[LIMB_FW_MAX_CHUNKS / 8U];
static uint16_t g_nchunks;
static uint32_t g_whole_image_crc32;
static uint32_t g_session_token;

// Whether APP_UPPER is already fully erased and sitting ready for
// whatever Begin arrives next -- see prepare_upper() below. Cleared the
// moment a Begin actually starts using it.
static bool g_upper_ready;

// Same idea as g_upper_ready, for UPDATE_META -- see prepare_meta()
// below. In the normal lifecycle this is almost always already true by
// the time an app boots: the boot-check stub itself clears UPDATE_META
// as part of every one of its own branches (successful copy-down,
// stale-staged-image discard, no-valid-staged-image discard -- see
// board-Nucleo446/boot_check/main.c), so the only way this app ever
// finds it dirty at boot is an abnormal case the stub's own logic
// didn't already resolve. Still checked, not assumed, for the same
// reason is_upper_dirty() checks rather than assumes.
static bool g_meta_ready;

#define READBACK_CHUNK 64U // also used by staged_image_crc32() below

// is_upper_dirty — a plain read-back, not a flash register query:
// erased NOR flash reads as all-0xFF, so "every byte in APP_UPPER is
// 0xFF" is "already erased" without needing any extra state persisted
// across a reset. Checked at boot before ever scheduling prepare_upper()
// -- an unconditional erase on every single boot would needlessly burn
// one of flash's finite erase/program cycles (NOR endurance is finite,
// commonly in the 10e4-10e5 range) each time, for no benefit when
// nothing actually wrote to APP_UPPER since the last time it was clean.
// A full-region read costs nothing in wear (only erase/program cycles
// count against endurance) and is fast (plain memory-mapped reads, no
// erase/program timing) relative to the ~1 second erase it's deciding
// whether to pay.
static bool is_upper_dirty(void) {
    static uint8_t buf[READBACK_CHUNK];
    for (uint32_t off = 0; off < g_app_slot_size; off += READBACK_CHUNK) {
        uint32_t n = g_app_slot_size - off;
        if (n > READBACK_CHUNK) n = READBACK_CHUNK;
        if (!g_hw.read_range(off, buf, n)) return true; // can't tell -- assume dirty, stay safe
        for (uint32_t i = 0; i < n; i++) {
            if (buf[i] != 0xFFU) return true;
        }
    }
    return false;
}

// is_meta_dirty — UPDATE_META erased reads back as every field at its
// all-1s sentinel; anything else means a leftover record is sitting
// there that must be erased before a fresh one can be programmed.
static bool is_meta_dirty(void) {
    limb_update_meta_t rec;
    if (!g_hw.read_meta(&rec)) return true; // can't tell -- assume dirty, stay safe
    return !(rec.magic == 0xFFFFFFFFU && rec.size == 0xFFFFFFFFU &&
              rec.crc32 == 0xFFFFFFFFU && rec.reserved == 0xFFFFFFFFU);
}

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

// prepare_upper — erase the whole physical APP_UPPER region (not just
// whatever size a future Begin will eventually declare -- that isn't
// known yet) so the node is sitting ready for "any updates forthcoming"
// before one ever arrives. Scheduled via later() from
// limb_bus_update_receiver_init(), i.e. it runs once, shortly after
// boot, on the node's own time -- not during a live maintenance
// session, and not blocking whatever else is still coming up at boot.
// This is what lets limb_bus_update_begin() below skip its own erase
// (the ~1 second cost measured in limb_board/
// SMA_Limb_Bus_Firmware_Update.md §9) entirely in the common case,
// which is the whole point: minimize how long "the body is talking to
// the limb" for, per that doc's §9 follow-up.
//
// Deliberately narrow for this pass: only re-armed by a fresh boot
// (every boot calls limb_bus_update_receiver_init() again, including
// the one right after a successful update's copy-down -- exactly when
// APP_UPPER's old contents have just been consumed and are safe to
// erase). An attempt abandoned mid-transfer (idle timeout, a module-
// type mismatch, anything short of a full successful End) leaves
// g_upper_ready false until the next boot; a Begin retried right after
// such an abandonment still pays the synchronous erase. Closing that
// gap too -- re-running prepare_upper() after an abandoned session, not
// just after a boot -- is a reasonable follow-up, not done here.
static void prepare_upper(void) {
    if (g_hw.erase_range(0, g_app_slot_size)) {
        g_upper_ready = true;
    }
    // On failure, leave g_upper_ready false -- Begin() falls back to
    // its own erase (the slow path) rather than ever trusting a bad one.
}

// prepare_meta — same idea as prepare_upper(), for UPDATE_META: erase it
// in the background, on the node's own time, so limb_bus_update_end()
// below can skip its own erase in the common case. See that function's
// header-comment note on measured effect (§9 of the design doc).
static void prepare_meta(void) {
    if (g_hw.erase_meta()) {
        g_meta_ready = true;
    }
}

void limb_bus_update_receiver_bind_hw(const limb_bus_update_hw_t *hw) {
    g_hw = *hw;
}

void limb_bus_update_receiver_init(uint32_t app_slot_size, uint32_t own_module_type) {
    g_app_slot_size = app_slot_size;
    g_own_module_type = own_module_type;
    g_in_progress = false;
    g_session_token = LIMB_UPDATE_SESSION_NONE;

    // Boot sequence this implements, for both regions this module ever
    // writes to: the app is already running by the time this call
    // happens (the board-local stub validated it and jumped here
    // first) -- so what's left is "if it's dirty, set a task to clear
    // it." If it's already clean (the common case for both: nothing has
    // written to APP_UPPER since the last Begin consumed it, and the
    // stub itself already clears UPDATE_META in every one of its own
    // branches), skip scheduling anything at all rather than pay for an
    // erase that was never going to happen anyway.
    if (is_upper_dirty()) {
        g_upper_ready = false;
        later(prepare_upper);
    } else {
        g_upper_ready = true;
    }

    if (is_meta_dirty()) {
        g_meta_ready = false;
        later(prepare_meta);
    } else {
        g_meta_ready = true;
    }
}

bool limb_bus_update_begin(uint32_t module_type, uint32_t fw_version,
                            uint32_t total_size, uint32_t whole_image_crc32,
                            uint32_t *out_token) {
    (void)fw_version; // see header -- not acted on at this layer
    g_in_progress = false;
    g_error = LIMB_FW_ERR_REFUSED;
    stop_te(idle_timeout); // a Begin always wins -- see the header's note

    if (module_type != g_own_module_type) return false;
    if (total_size == 0 || total_size > g_app_slot_size) return false;
    if (total_size <= LIMB_APP_HEADER_OFFSET + 16U) return false; // must hold a full header
    if (total_size > LIMB_FW_MAX_CHUNKS * LIMB_MAINT_CHUNK_MAX) return false; // bitmap can't track it

    if (g_upper_ready) {
        g_upper_ready = false; // about to write into it
    } else if (!g_hw.erase_range(0, total_size)) {
        return false;
    }

    for (uint16_t i = 0; i < sizeof(g_got); i++) g_got[i] = 0;
    g_nchunks = (uint16_t)((total_size + LIMB_MAINT_CHUNK_MAX - 1U) / LIMB_MAINT_CHUNK_MAX);
    g_total_size = total_size;
    g_whole_image_crc32 = whole_image_crc32;
    g_session_token++; // never 0 -- LIMB_UPDATE_SESSION_NONE stays reserved
    if (g_session_token == LIMB_UPDATE_SESSION_NONE) g_session_token++; // wrap-around, once in 4 billion Begins
    g_in_progress = true;
    g_error = LIMB_FW_OK;
    rearm_idle_timer();
    *out_token = g_session_token;
    return true;
}

bool limb_bus_update_chunk(uint32_t token, uint32_t offset, const uint8_t *data, uint32_t len) {
    if (!g_in_progress || token != g_session_token) { g_error = LIMB_FW_ERR_NO_SESSION; return false; }
    if (offset > g_total_size || len > g_total_size - offset) { g_error = LIMB_FW_ERR_RANGE; return false; }

    if (!g_hw.write_range(offset, data, len)) { g_error = LIMB_FW_ERR_WRITE; return false; }

    // Mark the chunk held only if this write was exactly one whole chunk
    // on the chunk grid -- the geometry a sender following §8.5 uses.
    if (offset % LIMB_MAINT_CHUNK_MAX == 0U) {
        uint32_t want = g_total_size - offset;
        if (want > LIMB_MAINT_CHUNK_MAX) want = LIMB_MAINT_CHUNK_MAX;
        if (len == want) {
            uint32_t i = offset / LIMB_MAINT_CHUNK_MAX;
            g_got[i / 8U] |= (uint8_t)(1U << (i % 8U));
        }
    }
    g_error = LIMB_FW_OK;
    rearm_idle_timer();
    return true;
}

uint8_t limb_bus_update_error(void) {
    return g_error;
}

void limb_bus_update_status(limb_bus_update_status_t *out) {
    out->session_open = g_in_progress;
    out->token = g_in_progress ? g_session_token : LIMB_UPDATE_SESSION_NONE;
    out->window = g_hw.window ? g_hw.window : 1U;
    out->chunk_us = g_hw.chunk_us ? g_hw.chunk_us : 0xFFFFU;
    out->chunk_max = LIMB_MAINT_CHUNK_MAX;
    out->nchunks = g_in_progress ? g_nchunks : 0U;
    out->bitmap = g_got;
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
    if (!g_in_progress || token != g_session_token) { g_error = LIMB_FW_ERR_NO_SESSION; return false; }

    // Missing chunks or a bad image leave the session open (and keep the
    // idle timer running) so the sender can repair and try END again.
    for (uint16_t i = 0; i < g_nchunks; i++) {
        if (!(g_got[i / 8U] & (1U << (i % 8U)))) { g_error = LIMB_FW_ERR_INCOMPLETE; rearm_idle_timer(); return false; }
    }
    uint32_t crc;
    if (!staged_image_crc32(&crc) || crc != g_whole_image_crc32) {
        g_error = LIMB_FW_ERR_CRC;
        rearm_idle_timer();
        return false;
    }
    g_in_progress = false;
    stop_te(idle_timeout); // this session is resolved

    limb_update_meta_t rec = {
        .magic = LIMB_UPDATE_META_MAGIC,
        .size = g_total_size,
        .crc32 = g_whole_image_crc32,
        .reserved = 0,
    };

    if (g_meta_ready) {
        g_meta_ready = false; // about to write into it
    } else if (!g_hw.erase_meta()) {
        g_error = LIMB_FW_ERR_COMMIT;
        return false;
    }
    if (!g_hw.write_meta_raw(&rec)) { g_error = LIMB_FW_ERR_COMMIT; return false; }
    g_error = LIMB_FW_OK;
    return true;
}
