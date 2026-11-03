// Robot/io/limb_bus/limb_bus_update_header.c — reserves the app header's
// flash slot. See limb_bus_update.h. Values here are placeholders; the
// real magic/size/crc32 are patched into the linked .bin after the build
// by the post-build script (there is no way to know the image's own CRC
// before it's fully linked).
//
// Every board's linker script must place the ".limb_app_header" section
// immediately after a vector table reserved to exactly
// LIMB_APP_VECTOR_TABLE_RESERVE bytes, so this struct lands at
// LIMB_APP_HEADER_OFFSET from the app region's base.

#include "limb_bus_update.h"

__attribute__((section(".limb_app_header"), used))
const limb_app_header_t g_limb_app_header = {
    .magic = 0, // patched post-build
    .size = 0,
    .crc32 = 0,
    .reserved = 0,
};
