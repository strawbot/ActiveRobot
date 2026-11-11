#!/usr/bin/env python3
"""
add_pico_sdk_includes.py — PlatformIO pre-build hook
──────────────────────────────────────────────────────
pico-sdk's real build (CMake) gives each vendored module its own
target_include_directories() — e.g. hardware_gpio/include is only added to
the include path because something links against the hardware_gpio target.
There is no CMake here, so this walks pico-sdk/ once per build and adds
`-I` for every module's include/ (and the handful of asminclude/ and CMSIS
Include/ directories boot2 and the CMSIS stub need) — equivalent in effect,
simpler than hand-listing ~30 paths in platformio.ini and keeping that list
in sync by hand whenever a module is added or removed.
"""
from pathlib import Path

Import("env")  # noqa: F821 — injected by PlatformIO/SCons

PROJECT_DIR = Path(env["PROJECT_DIR"])  # type: ignore[name-defined]
SDK = PROJECT_DIR / "pico-sdk"

paths = []
for name in ("include", "asminclude"):
    paths += [str(p) for p in SDK.rglob(name) if p.is_dir()]
paths += [str(p) for p in SDK.rglob("*/CMSIS/*/Include") if p.is_dir()]

env.Append(CPPPATH=paths)  # type: ignore[name-defined]
print("[add_pico_sdk_includes] added %d include paths from pico-sdk/" % len(paths))
