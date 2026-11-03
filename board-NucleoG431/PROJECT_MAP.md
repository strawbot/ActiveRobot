# NucleoG431 Project Map

Purpose: fast orientation for new sessions. The limb-bus node on the part the real `sma_node` uses.
Design and measurements: `../limb_board/SMA_Limb_Bus_Firmware_Update.md` §1 (flash map) and §9.15.

## Hardware

| Item | Detail |
|------|--------|
| Board | NUCLEO-G431KB (MB1430), STM32G431KBU6 (UFQFPN32), 128 KB flash, 32 KB RAM |
| ST-LINK | V3, serial `003100403335511935383531`; USB VCP is `/dev/cu.usbmodem134203` on the dev Mac |
| SYSCLK | 170 MHz (HSI16 /4 *85 /2, range 1 boost, 8 flash wait states); AHB = APB1 = APB2 |
| CLI | USART2 on PA2 (TX) / PA3 (RX) = ST-LINK VCP, 115200 8N1 |
| Limb bus | USART1 on PA9 (TX, D1) / PA10 (RX, D0), 1,000,000 baud, RX via DMA1 ch1 into a 2 KiB ring (SRAM1) + USART IDLE |
| LED | LD2 = PB8 (TimbreOS heartbeat; boot-stub fault blink) |
| Timers | TIM2 (32-bit) free-running tick, TIM3 (16-bit) one-shot delta alarm; both 10 kHz = `ONE_SECOND` |

## Flash map (`STM32G431KB_APP.ld`)

| Region | Address | Size | Pages |
|--------|---------|------|-------|
| BOOT_CHECK (stub) | 0x08000000 | 4 KB | 0-1 |
| UPDATE_META | 0x08001000 | 2 KB | 2 |
| APP_LOWER (app links here) | 0x08001800 | 60 KB | 3-32 |
| APP_UPPER (staging) | 0x08010800 | 60 KB | 33-62 |
| spare | 0x0801F800 | 2 KB | 63 |

Current build: ~36 KB of 60 KB flash, ~26 KB of 32 KB RAM.

## Build / flash

```bash
make              # app: build/NucleoG431.elf, build/NucleoG431_patched.bin (header filled in)
make flash        # clears UPDATE_META, programs the stub + patched app (this board's ST-LINK only)
make flash-app    # clears UPDATE_META, programs the app only
```

Toolchain is CubeIDE's bundled gcc (homebrew's lacks newlib headers). `make` regenerates the CLI word
tables (`Board/g431words.txt` -> `wordlist.c`/`help.c`) and the build timestamp.

## CLI words (type at the VCP)

`show-sys`, `show-time`, `reboot`, `show-cli`, `limb-debug` (frame CRC counters), `limb-status` (USART1/DMA
counters), `limb-loopback` (PING + 3000 filler bytes through USART1's TX->RX->DMA path, no wiring),
`limb-selftest` (8 KiB synthetic update through the receiver, no UART; prints erase/program times),
`te`, `pa`, `mstats`, `0stats` (scheduler: time events, action queue, per-action timing), plus the TimbreOS words.
No float support (`FLOAT_SUPPORT` undefined; `floatwords.txt` not included).

## Pitfalls found

- PA3, not PA15, is the VCP RX on this board.
- Always erase UPDATE_META before flashing/resetting (see CLAUDE.md).
- Flash programming runs 10.96 ms/KiB — slower than 1 Mbaud wire time. See §9.15 before a full-rate transfer.
