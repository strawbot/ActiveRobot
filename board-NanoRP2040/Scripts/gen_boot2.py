#!/usr/bin/env python3
"""
gen_boot2.py — PlatformIO pre-build hook
─────────────────────────────────────────
Builds the RP2040 second-stage bootloader (pico-sdk's boot2_w25q080 — the
Nano RP2040 Connect's flash chip, per pico-sdk/boards/arduino_nano_rp2040_
connect.h's PICO_BOOT_STAGE2_CHOOSE_W25Q080) and writes the padded,
checksummed result as src/boot2_padded.S, so it's picked up by the normal
build_src_filter like any other source file.

This is pico-sdk's own boot_stage2/CMakeLists.txt pico_define_boot_stage2()
macro, done by hand: compile the .S standalone against boot_stage2.ld,
objcopy to a raw .bin, then run pico-sdk's own pad_checksum tool (a short
Python script, vendored under pico-sdk/rp2040/boot_stage2/) to produce the
final 256-byte, checksummed assembly. Re-run on every build; it is cheap and
idempotent (same output every time unless boot2_w25q080.S itself changes).

Wired in via platformio.ini:
    extra_scripts = pre:Scripts/gen_boot2.py
"""
import subprocess
import sys
from pathlib import Path

Import("env")  # noqa: F821 — injected by PlatformIO/SCons

PROJECT_DIR = Path(env["PROJECT_DIR"])  # type: ignore[name-defined]
SDK = PROJECT_DIR / "pico-sdk"
BOOT2_DIR = SDK / "rp2040" / "boot_stage2"
SRC_S = BOOT2_DIR / "boot2_w25q080.S"
LD_SCRIPT = BOOT2_DIR / "boot_stage2.ld"
PAD_CHECKSUM = BOOT2_DIR / "pad_checksum"

BUILD_DIR = Path(env.subst("$BUILD_DIR"))  # type: ignore[name-defined]
BUILD_DIR.mkdir(parents=True, exist_ok=True)
OUT_ELF = BUILD_DIR / "boot2.elf"
OUT_BIN = BUILD_DIR / "boot2.bin"
OUT_S = PROJECT_DIR / "src" / "boot2_padded.S"


def fail(msg):
    sys.stderr.write("[gen_boot2] ERROR: %s\n" % msg)
    sys.exit(1)


GCC = env.subst("$CC")  # type: ignore[name-defined]
OBJCOPY = env.subst("$OBJCOPY")  # type: ignore[name-defined]
if not GCC or not Path(GCC).is_file():
    # Pre-scripts can run before PlatformIO finishes resolving $CC in some
    # versions; fall back to PATH lookup of the same binary name.
    GCC = "arm-none-eabi-gcc"
    OBJCOPY = "arm-none-eabi-objcopy"

include_dirs = []
for d in SDK.rglob("include"):
    include_dirs.append("-I" + str(d))
for d in SDK.rglob("asminclude"):
    include_dirs.append("-I" + str(d))

cflags = [
    "-mcpu=cortex-m0plus", "-mthumb",
    "-DPICO_RP2040=1", "-DPICO_ON_DEVICE=1", "-DNDEBUG",
] + include_dirs

r = subprocess.run([GCC, *cflags, "-nostdlib", "-nostartfiles",
                     "-Wl,--script=%s" % LD_SCRIPT,
                     str(SRC_S), "-o", str(OUT_ELF)])
if r.returncode != 0:
    fail("boot2 compile/link failed")

r = subprocess.run([OBJCOPY, "-Obinary", str(OUT_ELF), str(OUT_BIN)])
if r.returncode != 0:
    fail("boot2 objcopy failed")

r = subprocess.run([sys.executable, str(PAD_CHECKSUM), "-s", "0xffffffff",
                     str(OUT_BIN), str(OUT_S)])
if r.returncode != 0:
    fail("pad_checksum failed")

print("[gen_boot2] wrote %s" % OUT_S.relative_to(PROJECT_DIR))
