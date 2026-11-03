# NucleoG431/ — Binding rules for Claude

This folder is the NUCLEO-G431KB board project (STM32G431KB, LL headers only,
plain Makefile). Authoritative project-wide rules live at the top-level
`CLAUDE.md` and at `Robot/CLAUDE.md`. Read those first; the rules below are the
G431-specific reinforcements.

## Sibling-ignorance

NucleoG431 must not reach into any other board folder. Do not include from,
reference paths inside, or copy-paste out of the other `board-*` folders. If
another board has a feature the G431 also wants, factor it into `Robot/` and
compose it here — never cross-link. (The CLI-transport, `output()`, and
flash-hook code here was written fresh for the G4; it resembles the F446's
because the contracts it satisfies are the same, not because it was copied.)

## Compose from Robot, don't duplicate it

Shared features live in `Robot/` and `TimbreOS/`. This board adds the sources it
uses to its `Makefile`, calls `feature_init()` from `Core/main.c`, and supplies
hardware shims here (`Board/`). Unlike the CubeIDE boards there is no CubeMX
project: pins, clocks and peripherals are configured in `Core/board_init.c` and
the `Board/` drivers, through `Drivers/STM32G4xx_HAL_Driver/Inc/*.h` (LL,
header-only) and CMSIS.

## What belongs in NucleoG431/

- `Core/` (startup, vectors, clock/GPIO/timer init, `main`), `Drivers/` (vendored
  CMSIS + LL headers), linker scripts, the `Makefile`.
- `Board/`: UART/DMA drivers, the flash hooks, board-specific CLI words.
- `boot_check/`: the standalone boot stub (links against nothing else).

## What does NOT belong here

- Board-agnostic protocol code or diagnostics — those belong in `Robot/`.
- Anything another board would need to copy to use.

## Flash and RAM maps

`STM32G431KB_APP.ld`'s header comment is the authoritative flash map; keep it in
step with `boot_check/main.c`, `Board/limb_update_flash.c` and the
`VECT_TAB_OFFSET` in the `Makefile`. See `PROJECT_MAP.md`.

## Flashing — which ST-LINK

There are usually two Nucleos on the bench. The `Makefile` selects this board's
ST-LINK by serial number (`STLINK_SERIAL`); never flash without it, or you may
overwrite the other board's running test. Always erase `UPDATE_META` (page 2)
before any flash or reset — the Makefile does — or the boot stub will copy
whatever is staged in `APP_UPPER` over the app.
