# sma_node substitute firmware

Bench bring-up firmware for a Nucleo-F446RE standing in for the real
`sma_node` MCU. See `../BRINGUP_PLAN.md` for the wiring and procedure this
firmware is used with, and `SMA_Limb_Bus_Protocol.md` §10.

Three build environments, one per bring-up stage:

```bash
pio run -e stage1_loopback -t upload   # PA9/D8 -> PA10/D2 wired directly
pio run -e stage2_pulse    -t upload   # raw current-sink pulse test, scope
pio run -e stage3_node     -t upload   # full frame parse/CRC/dispatch
```

`nucleo_f446re` (the default env) builds stage 3.

Debug output goes out the board's own ST-LINK virtual COM port at 115200
baud (`pio device monitor`). The limb link itself runs at 250 kbaud on
USART1 (PA9/D8 TX, PA10/D2 RX), per architecture §2/§15.1.

`src/limb_frame.c` implements CRC-8/SMBUS and the frame layout from
protocol §2/§4 independent of any STM32 HAL calls — verified against the
protocol's own check value (`crc8("123456789") == 0xF4`).

Not implemented here (intentionally, out of scope for link bring-up): the
production fail-safe counters (§6), maintenance mode (§8), and anything
past PING/CALIBRATE/SET dispatch.
