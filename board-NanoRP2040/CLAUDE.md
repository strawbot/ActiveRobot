# board-NanoRP2040/ — Binding rules for Claude

This folder is the Arduino Nano RP2040 Connect board project (RP2040,
bare-metal, PlatformIO). Authoritative project-wide rules live at the
top-level `CLAUDE.md` and at `Robot/CLAUDE.md`. Read those first; the rules
below are the NanoRP2040-specific reinforcements.

## Sibling-ignorance

NanoRP2040 must not reach into any other board folder. Do not include files
from, reference paths inside, or copy-paste code out of `board-NanoR4/`,
`board-NucleoG431/`, `board-Nucleo446/`, `board-PNucleo/`, `board-Tiva/`, or
`board-Discovery/`. If another board has a feature NanoRP2040 also wants,
the answer is to factor that feature up into `Robot/` and then compose it
here — never cross-link. (board-NanoR4's `src/hal_entry.c` and
`Board/clocks.c`/`Board/cli_transport_cdc.c` were read as reference during
this port — nothing was copied from its own board-specific files except
`cli_transport_cdc.c`, which is genuinely MCU-agnostic TinyUSB glue, same as
`Robot/cli/cli_transport.c` describes.)

## Why no Arduino, no Mbed, no framework at all

PlatformIO's official `raspberrypi` platform only offers one framework for
`board = nanorp2040connect`: ArduinoCore-mbed — which runs on Mbed OS, an
actual RTOS. That conflicts directly with TimbreOS's own "no RTOS,
cooperative multitasking" assumption (top-level CLAUDE.md's System Model).
The bare-metal alternative most people reach for instead (earlephilhower's
`arduino-pico` core) is a community PlatformIO platform fetched from a
GitHub URL, not something this session could install automatically.

So this board instead vendors the parts of the **official** Raspberry Pi
`pico-sdk` it actually needs as flat source, under `pico-sdk/`, and
compiles them directly — the same pattern board-NanoR4 uses for Renesas
FSP's `ra/`/`ra_gen/`/`ra_cfg/` tree, just with the RP2040's own vendor SDK
instead. `platformio.ini` leaves `framework =` unset, exactly as
board-NanoR4 does. TimbreOS's own `run()`/`micro_sleep()` loop in
`src/main.c` is the only thing in charge of the CPU after boot — pico-sdk's
`crt0.S`/`runtime_init()` only run once, before `main()`, to bring up
clocks/resets/the vector table (see `Board/clocks.c`'s file header), the
same job board-NanoR4's `hal_entry()` does by hand for RA4M1.

## What belongs in NanoRP2040/

- `pico-sdk/` — the vendored subset of the official pico-sdk (mirrors each
  module's own `include/` layout). Treat it like board-NanoR4's `ra/` tree:
  read from, link against, but don't hand-edit upstream-shaped files unless
  there's a documented reason (see `Board/memmap_activerobot.ld`'s header
  for the one deliberate departure from pico-sdk's own linker script).
- `Board/` — RP2040-specific drivers and CLI words (anything that includes
  `hardware/*.h`, `pico/*.h`, or touches RP2040 registers directly).
- `Board/memmap_activerobot.ld` — the board's linker script.
- `Scripts/` — prebuild codegen (build timestamp, CLI wordlist, boot2).
- The NanoRP2040 `main()` (`src/main.c`) that wires Robot features together.

## What does NOT belong in NanoRP2040/

- Board-agnostic protocol code or diagnostics that would work unchanged on
  another board. Those belong in `Robot/`.
- Anything that another board would need to copy to use.

## When adding a feature

If the feature could plausibly run on another board with only hardware
glue swapped out, factor it into `Robot/` first, then adopt it here. Do not
implement it as a NanoRP2040-local module that later has to be generalized.

## Deliberately not ported yet (this pass's scope)

This pass's goal was a real bring-up (boot banner, CLI over USB, show-sys/
show-time), not feature parity with board-NanoR4. Left for follow-up work,
with the reason it's not here:

- **Muscle-wire analog bench rig** (board-NanoR4's `Board/analog_test.c`:
  DAC8, DAC12, the ACMPLP comparator array, the on-chip OPAMP) — *the
  peripherals don't exist on RP2040.* It has no DAC, no analog comparator,
  and no on-chip op-amp. A real equivalent would need a different circuit
  and approach entirely (e.g. PIO-driven PWM + an external comparator/DAC,
  or offloading current-sense to the limb processors as the fleet is
  already moving toward — see `Robot/io/limb_bus`). Not attempted here.
- **muscle_sr / limb_uart / USB-NCM-web** — out of scope for this pass per
  the porting task; none of `Robot/limbs/muscle`, `Robot/io/sr595`,
  `Robot/io/limb_bus`, or the CDC-NCM web page are wired into
  `platformio.ini`'s `build_src_filter` yet. Wiring limb_uart in particular
  would want its own look at which UART/pins are free, since this board's
  UART0 (GPIO0/1) and I2C0/SPI0 defaults are shared with the NINA-W102
  Wi-Fi module's own wiring on this specific board (see below).
- **postmortem** (`Robot/diagnostics/postmortem`) — RP2040's watchdog has
  only 8 scratch registers (`WATCHDOG->SCRATCH[0..7]`); `postmortem.h`
  wants `POSTMORTEM_WORDS` (10) of reset-surviving storage. Needs either a
  smaller record or a different backing store (a reserved flash sector),
  not a straight port of board-NanoR4's VBTBKR-backed shim. `show-postmortem`
  therefore doesn't exist on this board yet, and `system_failure()`
  (`Board/mocks.c`) just halts instead of recording anything.
- **fs_hw_flash / calib** — no on-board file store or saved-calibration
  loading wired up. `hardware_flash`/`pico_flash` *are* vendored under
  `pico-sdk/` (ready for this), but `Robot/storage/fs` isn't in the build
  yet. Nothing in this pass's scope needs it (no wirecal, no muscle, no
  calib file).
- **NINA-W102 Wi-Fi/BT module** — reset/handshake, firmware-version
  readback, and a Wi-Fi scan are now working (`Board/nina_spi.c/.h`,
  CLI words `nina-fw`/`nina-scan`), verified on real hardware (firmware
  "1.4.8", scan returned real nearby SSIDs). Still not a Robot/ feature —
  this is SPI1 + board-specific pin wiring, stays board-local per
  Robot/CLAUDE.md. Not yet done, left as explicit follow-up:
  - Station/AP connect, TCP/UDP sockets, DNS — the rest of the WiFiNINA
    command set (`Robot/io/limb_bus`-style GPIO/handshake framing is all
    there; this is "wire up more commands", not new protocol work).
  - An lwIP netif wrapping those socket commands, so `Robot/net/http`/
    `telnet` could sit on top unmodified (the actual point of this work,
    and a substantial lift of its own — more like writing a netif against
    a remote TCP/IP offload engine than a normal MAC/PHY driver).
  - Bluetooth: confirmed (from ArduinoBLE's own source,
    `HCINinaSpiTransport.cpp`) to tunnel over this *same* SPI1 link, as a
    different opcode range (`BLE_BEGIN`/`BLE_END`/`BLE_AVAILABLE`/`BLE_PEEK`/
    `BLE_READ`/`BLE_WRITE`, 0x4A-0x4F) wrapped in the identical
    START_CMD/cmd/numParam/.../END_CMD framing `nina_spi.c` already speaks —
    not a separate interface or firmware mode. Reachable as a real
    follow-up once there's a reason to (BLE remote control), not attempted
    this pass.
- **Hardware RTC** — `Board/clocks.c`'s `tick_get_utc()` is a software
  seconds-since-build clock seeded from `build_timestamp[]`, not backed by
  RP2040's on-chip AON RTC (unwired) or an external battery-backed one.

`board_id.c`/`.h` (the "ask the chip for its own identity" module every
board has) is ported: `board_serial()` hashes RP2040's attached flash's
factory-unique 64-bit RUID (`flash_get_unique_id`) into "ActiveRobot" + 3
hex digits, same scheme as `board-NanoR4/Board/board_id.c`. It is both the
USB serial number (`Board/usb_descriptors.c`) and the `whoami` CLI word's
output, verified on real hardware (serial `ActiveRobotF10`, matching on
both). It must be called once before any interrupt is enabled — reading the
RUID briefly takes flash out of XIP mode, which an ISR executing from flash
during that window would fault on — so `init_clocks()` calls it first thing,
before arming `TIMER_IRQ_0`, and every later caller gets the cached result.
