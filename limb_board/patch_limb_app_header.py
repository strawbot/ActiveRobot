#!/usr/bin/env python3
"""Patch a linked limb-app .bin's header (Robot/io/limb_bus/limb_bus_update.h)
with its real magic/size/crc32, after the fact -- the same "operate on the
final build artifact, not a pre-build source file" shape as
TimbreOS/gen_build_timestamp.py, except this one runs post-build because
the CRC can't be known before the image is fully linked.

See limb_board/SMA_Limb_Bus_Firmware_Update.md §2. CRC32 is the standard
CRC-32/ISO-HDLC variant (same as zlib.crc32 / Python's binascii.crc32),
computed over the whole image with the header's own crc32 field read as
zero -- which is already true in a freshly linked .bin (the placeholder
in limb_bus_update_header.c is all zeros), so no explicit zeroing step is
needed here; this just computes over the file as it stands and writes the
three header words in afterward.

Usage:
    patch_limb_app_header.py <in.bin> <out.bin> [--offset 0x200]
"""
import argparse
import struct
import zlib

MAGIC = 0x4C494D42  # 'LIMB', see limb_bus_update.h


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("infile", help="linked, unpatched .bin (objcopy -O binary output)")
    ap.add_argument("outfile", help="where to write the patched .bin")
    ap.add_argument("--offset", type=lambda s: int(s, 0), default=0x200,
                     help="header offset from the image's own base (default 0x200, "
                          "must match LIMB_APP_HEADER_OFFSET)")
    args = ap.parse_args()

    with open(args.infile, "rb") as f:
        data = bytearray(f.read())

    size = len(data)
    off = args.offset
    if off + 16 > size:
        raise SystemExit(f"image ({size} bytes) too small to hold the header at offset {off:#x}")

    # magic and size must be at their final values *before* the CRC is
    # computed -- the stub recomputes this same CRC over the flashed
    # image exactly as it reads it, magic and size included, with only
    # the crc32 field itself read as zero. Patching magic/size first and
    # leaving the (already-zero, from the placeholder header) crc32 field
    # alone for this computation keeps what's hashed identical to what
    # ends up stored.
    struct.pack_into("<II", data, off, MAGIC, size)
    crc = zlib.crc32(bytes(data)) & 0xFFFFFFFF

    struct.pack_into("<I", data, off + 8, crc)
    # reserved (offset+12) stays zero.

    with open(args.outfile, "wb") as f:
        f.write(data)

    print(f"patched {args.outfile}: size={size} ({size/1024:.1f} KiB) crc32=0x{crc:08x} "
          f"magic=0x{MAGIC:08x} @ offset {off:#x}")


if __name__ == "__main__":
    main()
