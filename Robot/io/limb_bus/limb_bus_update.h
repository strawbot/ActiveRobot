// Robot/io/limb_bus/limb_bus_update.h — self-describing app header, shared
// by the application (embeds it), the board-local boot-check stub
// (validates it), and the post-build patch script (fills it in).
// See limb_board/SMA_Limb_Bus_Firmware_Update.md for the full design.
//
// Board-agnostic by construction: no vendor headers, just the struct
// layout and the two fixed offsets every board's linker script must
// honor so the stub -- linked completely separately from the app -- can
// find this without any symbol-table knowledge of the app it's checking.

#ifndef ROBOT_IO_LIMB_BUS_UPDATE_H
#define ROBOT_IO_LIMB_BUS_UPDATE_H

#include <stdint.h>

// Every board's linker script reserves exactly this many bytes for the
// vector table (comfortably more than any Cortex-M4 target in this
// project needs: STM32F4/G4 top out around 102 vectors, 408 bytes) and
// places .app_header immediately after, so the header lands at this same
// fixed offset from the app region's base on every board without either
// side needing the other's symbol table.
#define LIMB_APP_VECTOR_TABLE_RESERVE 0x200U
#define LIMB_APP_HEADER_OFFSET        LIMB_APP_VECTOR_TABLE_RESERVE

#define LIMB_APP_HEADER_MAGIC 0x4C494D42U // 'LIMB'

// CRC32 variant used for whole-image integrity everywhere in this design
// (the header below, and the pending-commit record in
// limb_board/SMA_Limb_Bus_Firmware_Update.md §4): standard CRC-32/
// ISO-HDLC -- poly 0xEDB88320 (reflected), init 0xFFFFFFFF, xorout
// 0xFFFFFFFF. The same one zlib/PKZIP/Ethernet use, picked specifically
// so the host-side post-build patch script can call Python's
// zlib.crc32() directly instead of needing a from-scratch implementation
// to match a bespoke polynomial.

// Patched into the linked .bin after the fact by a post-build script
// (the same "generate after the real build artifact exists" shape as
// TimbreOS/gen_build_timestamp.py, except this one runs on the final
// .bin, not a pre-build source file -- see the design doc). crc32 is
// computed over [0, size) with this field itself read as zero.
typedef struct {
    uint32_t magic;
    uint32_t size;
    uint32_t crc32;
    uint32_t reserved;
} limb_app_header_t;

// The pending-commit record written to UPDATE_META by the update receiver
// (limb_bus_update_receiver.c) once a staged image's whole-image CRC32
// checks out, and cleared by the board-local boot-check stub once it has
// copied that image down and re-verified it. Same four-word shape as
// limb_app_header_t (board-Nucleo446/boot_check/main.c's hdr_t reuses one
// C struct for both, keyed only by which magic is stored) -- kept as a
// distinct name here because the two mean different things at this layer:
// one describes "the app that's running", the other "a copy waiting to be
// applied".
#define LIMB_UPDATE_META_MAGIC 0x4C4D4554U // 'LMET'
typedef limb_app_header_t limb_update_meta_t;

#endif // ROBOT_IO_LIMB_BUS_UPDATE_H
