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
typedef struct {
    bool (*erase_range)(uint32_t offset, uint32_t len);
    bool (*write_range)(uint32_t offset, const uint8_t *data, uint32_t len);
    bool (*read_range)(uint32_t offset, uint8_t *out, uint32_t len);
    bool (*write_meta)(const limb_update_meta_t *rec);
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
// Returns false (and leaves everything untouched) on a module_type
// mismatch or an oversized total_size; erases enough of APP_UPPER to hold
// total_size otherwise.
bool limb_bus_update_begin(uint32_t module_type, uint32_t fw_version,
                            uint32_t total_size, uint32_t whole_image_crc32);

// limb_bus_update_chunk — MAINT_FW_CHUNK's logic, once its own CRC16 has
// already been checked by whatever assembles the wire frame (that check
// is transport-only and does not belong at this layer). offset/len must
// fall inside the total_size declared to Begin. Returns false on a
// bounds violation or a write failure; the caller handles the wire-level
// ACK/NAK and per-chunk retry.
bool limb_bus_update_chunk(uint32_t offset, const uint8_t *data, uint32_t len);

// limb_bus_update_end — MAINT_FW_END's logic. Re-reads the staged image
// and checks its whole-image CRC32 against what Begin declared. On
// success, writes the UPDATE_META pending-commit record and returns true
// -- the caller resets the device afterward (this module has no business
// calling a vendor reset primitive) once it has sent whatever ACK the
// wire protocol defines. On mismatch, returns false and touches nothing
// else: APP_LOWER was never written, so the device is exactly as
// bootable as it was before this update attempt started.
bool limb_bus_update_end(void);

#endif // ROBOT_IO_LIMB_BUS_UPDATE_RECEIVER_H
