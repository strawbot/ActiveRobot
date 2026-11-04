// Robot/io/limb_bus/limb_bus_update_receiver.h — the Begin/Chunk/End logic
// behind MAINT_FW_BEGIN/CHUNK/END (SMA_Limb_Bus_Protocol.md §8.4), per
// limb_board/SMA_Limb_Bus_Firmware_Update.md §3.
//
// Board-agnostic: this is pure sequencing/validation logic over a hook
// struct the board supplies. It never touches a flash register directly,
// never includes a vendor header, and only ever writes APP_UPPER and
// UPDATE_META -- never APP_LOWER or BOOT_CHECK (see Robot/CLAUDE.md and
// the design doc §3's own note on why that means this never needs to run
// from RAM).
//
// What this does NOT cover yet (see SMA_Limb_Bus_Protocol.md §9's
// "Maintenance-mode byte-level framing" open item): how MAINT_FW_BEGIN/
// CHUNK/END's arguments actually arrive as bytes on the wire. This module
// takes them as already-parsed function arguments; whatever assembles
// maintenance-mode frames (distinct from limb_bus.c's small fixed-size
// bus-mode frames -- a chunk is far larger than LIMB_BUS_PAYLOAD_MAX) is
// a separate, not-yet-built piece. Deliberately decoupled so that piece
// can be designed/built on its own without reopening this one.

#ifndef ROBOT_IO_LIMB_BUS_UPDATE_RECEIVER_H
#define ROBOT_IO_LIMB_BUS_UPDATE_RECEIVER_H

#include <stdbool.h>
#include <stdint.h>

#include "limb_bus_update.h"

// Board-supplied hooks, all operating on offsets relative to APP_UPPER's
// own base (this module never sees or needs the absolute flash address --
// see Robot/CLAUDE.md on never embedding board linker addresses here).
//
// read_range is not in the design doc's original sketch (§3) -- added
// because the whole-image CRC32 check in limb_bus_update_end() must run
// over the final staged image as flash actually holds it, in one pass,
// *after* all chunks have landed. Accumulating the CRC incrementally as
// chunks arrive instead would break the moment any chunk is retried
// (MAINT_FW_CHUNK's own per-chunk NAK/retry, per the protocol doc) since
// CRC32 isn't something you can simply "undo" a double-hashed chunk from.
// UPDATE_META's hooks are split the same way APP_UPPER's always were
// (erase_range/write_range, not one combined call) rather than one
// "erase-then-write" write_meta -- so the same background-prepare
// treatment §9 of the design doc gave APP_UPPER (keep it pre-erased on
// the node's own idle time, skip the live erase during an active
// session) applies here too: erase_meta() runs from the background
// prepare task when UPDATE_META is dirty; write_meta_raw() only
// programs, assuming the caller (this module) already knows it's
// erased, either from that background task or a just-performed
// erase_meta() call.
typedef struct {
    bool (*erase_range)(uint32_t offset, uint32_t len);
    bool (*write_range)(uint32_t offset, const uint8_t *data, uint32_t len);
    bool (*read_range)(uint32_t offset, uint8_t *out, uint32_t len);
    bool (*read_meta)(limb_update_meta_t *out);
    bool (*erase_meta)(void);
    bool (*write_meta_raw)(const limb_update_meta_t *rec);

    // What this node tells the sender about its own limits, in the BEGIN
    // ack and the STATUS reply (protocol §8.5). The board knows its ring
    // size and flash speed; this layer does not. Zero = not set, which
    // reads as the safe values: window 1, chunk_us "unknown".
    //   window   -- CHUNKs the sender may have outstanding (unacked).
    //   chunk_us -- shortest start-to-start interval for full-size chunks
    //               the node sustains with no loss (programming + overhead).
    uint8_t window;
    uint16_t chunk_us;
} limb_bus_update_hw_t;

// limb_bus_update_receiver_bind_hw — call once, before any Begin.
void limb_bus_update_receiver_bind_hw(const limb_bus_update_hw_t *hw);

// limb_bus_update_receiver_init — app_slot_size is APP_UPPER's size (must
// match APP_LOWER's, per the design doc §1); own_module_type is this
// board's compiled-in module type (SMA_Limb_Bus_Protocol.md §8.4), used
// to refuse a Begin for an image meant for a different kind of node.
void limb_bus_update_receiver_init(uint32_t app_slot_size, uint32_t own_module_type);

// limb_bus_update_begin — MAINT_FW_BEGIN's logic. fw_version is accepted
// and currently unused at this layer (no anti-downgrade rule is specified
// yet; it exists on the wire mainly so a *broadcast* Begin lets each node
// decide whether to engage with the CHUNK/END traffic that follows --
// that decision is bus-addressing-level, not this module's job).
// Returns false (and leaves everything untouched, *out_token unwritten)
// on a module_type mismatch or an oversized total_size; otherwise erases
// enough of APP_UPPER to hold total_size and writes a fresh session
// token to *out_token (never 0 -- see LIMB_UPDATE_SESSION_NONE below).
//
// Unconditionally resets any session already in progress, successful or
// not: a Begin always wins. This is what makes "the controller rebooted
// mid-transfer, so just restart from Begin" a correct, sufficient
// recovery with no separate abort/reset message needed -- the real gap
// this session-token mechanism (plus the idle timeout below) closes is
// the other direction: a *stale* Chunk/End left over from an abandoned
// attempt mistakenly landing inside whatever session is current *now*.
// Every Chunk/End must carry the token this call handed out, and a
// mismatch is rejected without touching any state.
bool limb_bus_update_begin(uint32_t module_type, uint32_t fw_version,
                            uint32_t total_size, uint32_t whole_image_crc32,
                            uint32_t *out_token);

// No real session's token is ever this value (limb_bus_update_begin()
// starts counting at 1) -- usable as a caller-side sentinel for "no
// Begin has succeeded yet."
#define LIMB_UPDATE_SESSION_NONE 0U

// limb_bus_update_chunk — MAINT_FW_CHUNK's logic, once its own CRC16 has
// already been checked by whatever assembles the wire frame (that check
// is transport-only and does not belong at this layer). token must match
// the current session's (see limb_bus_update_begin()); offset/len must
// fall inside the total_size declared to Begin. Returns false on a stale
// token, a bounds violation, or a write failure; the caller handles the
// wire-level ACK/NAK and per-chunk retry. Rearms the idle timeout (see
// the header's own note on it) on success.
bool limb_bus_update_chunk(uint32_t token, uint32_t offset, const uint8_t *data, uint32_t len);

// limb_bus_update_error — why the most recent Begin/Chunk/End returned
// false, as a LIMB_FW_ERR_* code (limb_bus.h); LIMB_FW_OK after a success.
// A separate call, not a changed return type, so the bool callers (the
// boards' selftests) are untouched.
uint8_t limb_bus_update_error(void);

// Snapshot for MAINT_FW_STATUS: the node's limits and which chunks it
// holds. bitmap points at the receiver's own table (valid until the next
// Begin/Chunk); bit i, LSB-first = chunk i of chunk_max bytes written.
typedef struct {
    bool session_open;
    uint32_t token;
    uint8_t window;
    uint16_t chunk_us;
    uint16_t chunk_max;
    uint16_t nchunks;
    const uint8_t *bitmap;
} limb_bus_update_status_t;
void limb_bus_update_status(limb_bus_update_status_t *out);

// limb_bus_update_end — MAINT_FW_END's logic. token must match the
// current session's. Re-reads the staged image and checks its
// whole-image CRC32 against what Begin declared. On success, writes the
// UPDATE_META pending-commit record (skipping its own erase when the
// background prepare task already found it clean, same as Begin does
// for APP_UPPER) and returns true -- the caller
// resets the device afterward (this module has no business calling a
// vendor reset primitive) once it has sent whatever ACK the wire
// protocol defines. On a stale token, missing chunks or a CRC mismatch,
// returns false and touches nothing else: APP_LOWER was never written, so
// the device is exactly as bootable as it was before this update attempt
// started. A missing-chunk or CRC failure leaves the session OPEN so the
// sender can repair the holes and send END again (protocol §8.5); only a
// success, a new Begin, or the idle timeout ends it.
bool limb_bus_update_end(uint32_t token);

// limb_bus_update_idle_timeout_msec — how long a session can sit with no
// Chunk/End activity before limb_bus_update_begin()/_chunk() having been
// called is no longer enough to keep it alive; the next Chunk/End (even
// with the right token) is then rejected as if no session were open, and
// the only way back in is a fresh Begin. Not a safety mechanism on its
// own -- a stuck session never touches APP_LOWER regardless of how long
// it sits -- just bounds how late a legitimately-late frame can still be
// honored, per SMA_Limb_Bus_Protocol.md §8.2's general (elsewhere
// unimplemented) maintenance-session idle-timeout concept. Exposed so a
// test can pick a deliberately short value instead of waiting out
// whatever this module ships with.
#ifndef LIMB_BUS_UPDATE_IDLE_TIMEOUT_MSEC
#define LIMB_BUS_UPDATE_IDLE_TIMEOUT_MSEC 2000U
#endif

#endif // ROBOT_IO_LIMB_BUS_UPDATE_RECEIVER_H
