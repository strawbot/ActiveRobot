# Limb-bus bench bring-up plan

Implements `SMA_Limb_Bus_Protocol.md` §10. Substitute node = a Nucleo-F446RE
(STM32F446RE) standing in for the real `sma_node` MCU (STM32G431, per the
sibling MCU-selection note) for protocol-level bring-up only — it does not
touch or reopen that MCU decision. Controller = the real NanoR4 board, per
§10's recommendation to bring up its own per-port shunt/comparator directly
rather than substitute it.

## Hardware finding: the "existing comparator" doesn't exist yet

Protocol §3 says to route "the existing per-port comparator output (§15.3)"
through the 74HC138 decoder into D12. But architecture §15.3, as actually
specced for the NanoR4 board, has no comparator: it's a 50 mΩ shunt +
INA181A1 current-sense **amplifier**, Kelvin-sensed, feeding the Nano's ADC
directly on A0–A5 (no mux). That's an analog voltage proportional to
current, not a digital logic level — it can't drive a UART RX pin or a
decoder input as-is.

(History: architecture §3, now superseded, did call for a comparator on the
shunt for a dedicated back-channel. §9.1 removed it once muscle current
alone proved sufficient for wake-ack/discovery via the ADC. §15.3 was
written after that removal, so it never regained a comparator. Protocol §3
quotes the pre-removal design.)

**Consequence:** a real digital comparator stage has to be added on the
controller side — it is not just a wiring task. This is bench-bringup item
2 below, and is called out again in "open items" at the end.

## Bench inventory assumed

- 1x Nucleo-F446RE (user-confirmed; see pin table), the substitute node
  for stages 1–3 — wired and ready for Stage 1 testing. Stage 4 (discovery
  against a second node) needs a second node-side board — not yet on hand,
  flagged as a materials gap, not a blocker for stages 1–3.
- NanoR4 board (the real controller) — bench-labeled **board 007**
  (USB serial `ActiveRobot0072`, UART `B3`) — with its limb-port
  shunt/comparator and 74HC138 decoder hardware as specced in architecture
  §15.1/§15.3.
- Oscilloscope, logic analyzer, bench power supply, breadboard + basic
  discrete parts (transistors, resistors) — all confirmed on hand.

## Substitute node pin mapping — Nucleo-F446RE

Standard Nucleo-64 Arduino-header mapping (UM1724); USART1 chosen for the
limb link specifically so it's independent of the board's own ST-LINK VCP.

| Function | MCU pin | Arduino label | Notes |
|---|---|---|---|
| Limb-link UART TX | PA9 | D8 | USART1_TX (AF7). Drives the current-sink transistor base. Also used as a plain GPIO output for the ~10 µs wake-ack pulse *before* USART1 is clocked up (§1: the wake-ack has to happen before the UART peripheral's clock has settled) — same physical pin, GPIO mode first, remapped to AF7 once the peripheral is live. |
| Limb-link UART RX | PA10 | D2 | USART1_RX (AF7). Receives the downstream frame. |
| Debug console | PA2 / PA3 | D1 / D0 | USART2, routed to the ST-LINK virtual COM port by the board's default solder bridges. Free for printf-style bring-up logging without disturbing the link UART. |
| Status LED | PA5 | D13 (LD2, onboard) | Toggle on: wake-ack sent / frame received / CRC good-bad, per bring-up test mode. |
| Manual trigger | PC13 (B1, onboard) | — | Optional: force a wake-ack + canned PING reply on button press, for stage 2/3 bench testing without a controller driving the downstream side yet. |

Current-sink stage (node side, one transistor + one resistor per protocol
§3): an NPN sink's base tied straight to PA9 would be backwards against the
spec's "idle = no current" — UART idle (mark) is electrically high, and a
plain NPN would sink current *at idle*, not on the 0-bits. Two options,
try in this order:

1. Check RM0390 (STM32F446 reference manual) USART_CR2 for `TXINV` (TX
   signal inversion). If present, set it: idle becomes electrically low,
   so NPN-off-at-idle / NPN-on-during-0-bits falls out for free, matching
   protocol §3's "one transistor, one resistor" literally.
2. If `TXINV` isn't available on this part, add one small inverting
   transistor stage ahead of the sink (two transistors total) — note this
   as a deviation from §3's parts count in the hand-off notes.

## Controller side — NanoR4 (real hardware, no substitution)

Pins are already fixed by architecture §15.4 — nothing to choose, only to
wire and bring up:

| Function | NanoR4 pin |
|---|---|
| Limb UART (SCI9) | D11 TX, D12 RX |
| Port select (74HC138) | D5, D3, D4 |
| Port power (74HC595) | D6, D7, D8, D9 |
| Port current sense (INA181A1, no mux) | A0–A5 (one per port) |

**New stage to add** (closes the gap above): one comparator per port under
test — for bench bring-up, just the one port being wired to the substitute
node is enough; multi-port muxing is a later layout concern, not a bring-up
blocker. Comparator inputs: the port's INA181A1 output (or the shunt
directly, for a bench-only first pass) vs. a threshold set by a trimpot
divider, sized partway between the ~0 mA idle floor and the ~10–20 mA pulse
level (e.g. 5 mA-equivalent). Output: push-pull or open-drain digital
logic level. For the single-port bench rig, wire this straight into D12 to
validate the link before building the real multi-port mux (74HC4051 or
similar) that the 74HC138 — a demultiplexer, not a mux — can't itself do in
the RX direction; that mux is schematic work for whoever lays out the real
board, not part of this bring-up.

## Bring-up sequence

### Stage 1 — UART loopback (substitute node only)

Wire PA9 (D8) to PA10 (D2) directly (3.3V, no analog stage yet). Bring up
USART1 at the architecture's downstream rate (250 kbaud, §2/§15.1) and
confirm TX bytes come back on RX unchanged. Validates clock config, pin
AF mapping, and baud setting before any analog hardware is in the loop.

**Pass:** byte-for-byte loopback at 250 kbaud, framing errors = 0 over a
few thousand bytes (logic analyzer or just counting RX ISR mismatches).

### Stage 2 — current-pulse link, scope-verified (substitute node + breadboard)

**Baud: proven at 1 Mbaud, now dropping to 250 kbaud.** The direct 3.3 V wire
(Nano D11/D12 ↔ NUCLEO-G431KB PA9/PA10, no analog stage) ran at 1 Mbaud with
DMA RX: pings, the §8.5 firmware transfer (4/16/36 KiB, no timeouts or
resends) and `maint_bad=0`, `ore=0` on the node. That is the digital-path
ceiling (`LIMB_UART_BAUD`, default 1000000). Stage 2 must run at **250 kbaud**
(the architecture rate): the INA181A1's 350 kHz bandwidth and the LM393's
~1.3 µs response cannot pass 1 Mbaud edges. Build both ends for it and keep
the default 1 Mbaud build for the direct-wire case:

- **Node (G431):** `make LIMB_ANALOG=1 LIMB_UART_BAUD=250000 flash-app` in
  `board-NucleoG431/`. `LIMB_ANALOG=1` inverts USART1 TX (`TXINV`: idle low, 0-bit high,
  because Q1 conducts on a high pin) and turns off PA10's internal pull-up (with the
  122k/22k tap it would lift a low bus to ≈1.05 V, above VIL). `limb-status` prints
  `baud=… txinv=…`. `limb-loopback` still works in this build (it inverts RX too).
  Plain `make` / `make flash-app` give the 1 Mbaud direct-wire build back.
- **Controller (Nano):** `PLATFORMIO_BUILD_FLAGS="-DLIMB_UART_BAUD=250000U" pio run -e nano_r4_limb -t upload`
  (flash the right Nano; see the multi-Nano notes). `limb-status` prints the baud.

Transfer time scales roughly 4× slower (G431 flash at ~77 KiB/s is then no
longer the limit; the wire is).

**Bench circuit (as built, verified against the schematic 2026-11-04):**
R1 1 Ω bench shunt (20 V/A through the INA181A1), R10 5.6 kΩ + R2 1 kΩ
10-turn trimpot from 3.3 V (threshold 0–0.5 V, set ≈ 100 mV; later R10 was reduced, value not
recorded, to reach 0.6 V for the INA180A3 runs, since 3.3 V × 1 k / 6.6 k tops out at 0.5 V), R9 100 kΩ
hysteresis (~6 mV), R6 1 kΩ pull-up to 3.3 V, node R5 1.3 kΩ ½ W sink
(≈15 mA at 20 V) with Q1 2N3904, R7 1 kΩ, R8 100 kΩ. Comparator polarity:
current on pulls D12 low, so the node needs `USART1 TXINV` (idle low, 0-bit
high) — not yet implemented.

**Controller port stage (bench):** BS250 P-FET high side keyed by D11 (gate
network from the Vhi side of R1, 10 V zener, 2N7000/BS170 level shifter) plus
a switchable bleed (R_b 4.7 kΩ + N-FET, on in "Coms" mode, off for "Muscle"; gate on Nano D10 / P112, the architecture's spare pin)
that discharges the bus on the falling edge. The bleed adds a DC baseline on
R1 (≈55–90 mV), so set the comparator threshold ≈170 mV with the bleed on.
The Nano drives D10 from `Board/limb_bleed.c` (env:nano_r4_limb): it boots in
Muscle (low, bleed off); `1 limb-mode` selects Coms, `0 limb-mode` Muscle,
`limb-mode?` prints it. Nothing switches it automatically yet. P112 used to be
the ADC scope marker; the Nano no longer starts that (muscle sensing moved to the
limb processors), so the pin is free.

**Bus capacitance and the baud limit: deliberately not measured on the
breadboard.** Breadboard wiring adds its own capacitance, and only the
critical parts are breadboarded. The real limit (bleed vs. hard low-side pull,
per-node TVS/diode capacitance along the chain) is measured at PCB bring-up.
Lowering the baud rate is the standing fallback if the edges are too slow.

**Bench result (2026-11-07, bus at 20 V, 4.7 kΩ bleed on):** controller → node works at
**62.5 kbaud** (3/3 PINGs received and parsed by the node, no bad frames) and does **not**
at 250 kbaud on this breadboard: the node received only damaged bytes, and almost nothing
with the bleed off, so the falling bus edge is too slow for 4 µs bits. This is breadboard
capacitance plus the bleed's time constant, not the firmware; the real limit is for PCB
bring-up. Node → controller through the sink / INA181A1 / LM393 stage had not registered
when this was written (INA and LM393 parts were damaged by rework; replacement boards on order).
Connection checks that drive one board's pin as a GPIO and read the other
(Nano D11/D10/D12, node PA9/PA10/PA1) are in the session scratchpad, `conncheck.py`.

**With the reply path bypassed** (node PA9 wired straight to Nano D12, Q1/R7 lifted; node built
`make LIMB_ANALOG=1 LIMB_TXINV=0 LIMB_UART_BAUD=62500`, Nano `-DLIMB_UART_BAUD=62500U`): the
controller → node analog bus path plus a plain 3.3 V reply gives 3/3 `limb-ping ok`, and the §8.5
firmware transfer passes at 62.5 kbaud: 4 KiB in 1.3 s (3 timeouts recovered), 16 KiB in 3.7 s
(5 timeouts recovered), 36 KiB in 6.4 s (no timeouts), ~5 KiB/s, node `maint_bad=1`, `ore=0`. So the
Nano and G431 firmware, the bus drive path (D11 → Q3 → Q2 → bus → 122k/22k) and the transfer
protocol are good at this rate; what remains is the node's Q1 sink and the INA181A1/LM393 receive
stage on the controller. After a transfer test the node's `UPDATE_META` is pending: reflash it
(`make … flash-app` erases it) before any reset.

**Full analog round trip (2026-11-10, replacement INA181A1/LM393 in, bus at 20 V, Coms bleed on,
node `LIMB_ANALOG=1` with TXINV on):** the reply through Q1 → R1 → INA181A1 → LM393 → Nano D12 now
works: 100/100 `limb-ping ok` at 62.5 kbaud, and 50/50 at 100 kbaud. 125 kbaud fails (the node
receives nothing) and 250 kbaud receives only damaged bytes, so on this breadboard the forward
(bus-drive) edge limits the link at roughly 100 kbaud. The §8.5 transfer passes through the analog
bus at 62.5 kbaud: 4 KiB in 1.7 s (3 timeouts), 36 KiB in 17.9 s (34 timeouts, 1 fast resend), no
failures, `maint_bad=0`. Slower than the direct reply wire (36 KiB in 6.4 s), cause not yet traced.

Three things made the reply path fail and are worth knowing for the PCB:

1. **Comparator threshold.** The INA181A1 (gain 20, 1 Ω) reads ~0.10 V at idle (the bleed's ~4.3 mA)
   and ~0.41 V with the sink on (~15 mA). A 0.17 V threshold left only ~70 mV of margin, drift made
   D12 stick low, and request-edge current spikes tripped it. 0.27 V (about the midpoint) cleared both.
2. **Node TXINV.** With TXINV=0 the idle UART line is high, which holds Q1 on (~16 mA of standing
   current). The analog build needs TXINV=1 (idle low = sink off).
3. **Nano logic level.** The Nano R4's RA4M1 runs at 5 V. A 3.3 V-pulled-up LM393 output (3.2 V high) is
   below its input-high level, so D12 read as low or flaky and the SCI saw nothing. Pulling the LM393
   up to the Nano's 5 V made it work. On a 3.3 V controller (for example an RP2040) the 3.3 V pull-up is right.

The Nano UART also now switches its receiver off while transmitting and on at TX-complete
(`LIMB_HALF_DUPLEX`, default on in `board-NanoR4/Board/limb_uart.c`), and has optional
`-DLIMB_RX_NOISEFILTER` and `-DLIMB_RX_LOWLEVEL` switches; neither was what fixed the link, and
`-DLIMB_RX_LOWLEVEL` produced a break-event flood, so leave it off.

**Gated bleed (2026-11-10):** `limb-mode 2` on the Nano turns the bleed on only while the controller
transmits (`limb_bleed_tx_begin/_end` around each send) and off for the node's reply. Result: 100/100
pings at 62.5 kbaud with zero receive errors (mode 1, bleed always on, had logged some framing errors),
and the 4 KiB / 36 KiB transfers pass with the same timing as before. It removes the bleed's ~4 mA from
the reply's sense baseline, so the baseline drops to ~0 and the threshold can sit between ~0 and the pulse
level instead of between 0.10 V and 0.41 V. Next step on the bench: re-set the threshold for the new
baseline, then swap in the INA180A2 (gain 50) for about 2.5x the margin. The transfer timeouts
(3 per 4 KiB, 34 per 36 KiB) are identical in modes 1 and 2, which suggests the sender's chunk pacing
rather than random link noise; not yet traced (the direct-wire runs had 0-5 timeouts).

**INA180A2 (gain 50) with gated bleed, threshold 0.4 V (2026-11-10):** 200/200 pings at 62.5 kbaud with zero
receive errors at both a 0.2 V and a 0.4 V threshold, and 200/200 at **100 kbaud** with the 4 KiB (0.8 s) and
36 KiB (8.3 s) §8.5 transfers passing with no timeouts. 125 and 150 kbaud still fail (the node receives nothing,
or only damaged bytes), so on this breadboard the forward bus-drive edge limits the link at roughly 100-110
kbaud; the reply path is no longer the limit. Boards are left at 100 kbaud: node
`make LIMB_ANALOG=1 LIMB_UART_BAUD=100000 flash-app`, Nano `-DLIMB_UART_BAUD=100000U -DLIMB_RX_NOISEFILTER`,
`2 limb-mode` after every Nano reset (it boots in Muscle). The static `conncheck.py` reply-path checks hold the
bleed on, so at gain 50 (0.21 V idle) they read D12 low; that is the check, not the link. Open: the 60 Hz ripple
on the INA output (it vanishes when a hand shields the probe board, so it is mostly probe pickup; check with
a short ground lead, and on battery, before trusting it as bus noise).

**INA180A3 (gain 100) + 2.2 kohm sink (R5), threshold 0.5 V (2026-11-11):** sink ~9 mA, reply ~0.93 V, idle
(bleed gated off) ~0.08 V. With the bleed on, the INA reads ~0.46 V whenever the bus is high (4.3 mA x 100), just
under the 0.5 V threshold; at TX-complete the bleed turns off and that step glitched the comparator just as the
receiver came on (72 break events in 200 pings, still 200/200 pings ok). Fix: `LIMB_RX_SETTLE_US` (default 40 us)
between bleed-off and receiver-on in `board-NanoR4/Board/limb_uart.c`. After it: 200/200 pings at 100 kbaud with
0 framing/break errors; 4 KiB in 0.78 s, 36 KiB in 8.7 s (2 timeouts, `maint_bad=2`, recovered). Suggested
threshold ~0.6 V to sit clear of the 0.46 V bleed step (reply side margin ~0.33 V). Measured at 0.6 V, 100 kbaud: 899/900 pings
(one miss alongside one SCI receive overrun in the first 300; none in the next 600). The overrun source is not traced. R5 at 2.2 kohm dissipates
~0.18 W when on: use a 1/4 W or larger part. The 60 Hz ripple was a nearby wall wart.

**One-wire front end, as on the PCB (2026-12-05, bus at 20 V, INA180A3 + LMV331, R107 pull-up):** UART_IO
(D11 TX and D12 RX tied) drives Q101; D10 is TRANSMIT_IN (Q104 + R104 4.7 kΩ bleed, Q103 latch). Nano side:
`env:nano_r4_limb1w` (`-DLIMB_ONE_WIRE`): D11 is Hi-Z between frames (R107 holds idle high and limb power
latched) and D10 stays high for the whole transmission, not per byte; `limb-txsample` sends 8 x 0x55 for the scope.
- *Reply path* (node `limb-tx`, 255 bytes): all 255 received, 0 framing/break errors.
- *Forward path* was dead until R102 (Q102 gate pull-up to VIND) was fitted. R102 sets the falling-edge delay of
  the bus (rising edge has none): UART_IO fall to bus 10 V crossing was 4.5 us with R102 missing, 4.05 us at 100 kΩ,
  **2.4 us at 10 kΩ**. A 10 us low bit reaches the bus 5.5 / 6 / 7.8 us wide, and the node's PA10 start bit
  (`pa10-cap`) 5 us wide at 100 kΩ, below what its USART locks onto at 100 kbaud.
- *Result at R102 = 10 kΩ:* pings answered 100/100 at 62.5 kbaud, 99/100 and 10/10 at 100 kbaud, 99/100 at
  125 kbaud, 0/100 at 160 kbaud and above (so 250 kbaud is not reachable with this stage on the breadboard).
  With R102 = 100 kΩ only 62.5 kbaud and below worked.
- **PCB note:** the schematic has R102 = 100 kΩ; a value-only change to 10 kΩ is what the bench needs for
  100 kbaud (Q102 stays fully on at 20 V: about −9 V Vgs with the zener, still −6 V at 4.7 kΩ; lower than 10 kΩ untested).
- The Nano R4 is a 5 V board: its D12 idles at 5 V because the breadboard's R107 pull-up goes to 5 V, not the
  schematic's +3V3. Move R107 to 3V3 before connecting a 3.3 V controller (RP2040 pins are not 5 V tolerant).
- *RP2040 controller on the same front end (2026-12-05, R107 on 3V3, R102 = 10 kΩ, 100 kbaud):* the PIO half-duplex
  UART (`board-NanoRP2040/Board/limb_pio_uart.c`, `env:strawbot_bench`, UART_IO = GPIO15, TRANSMIT_IN = GPIO16)
  pinged the G431 node 200/200: 1200 reply bytes received, exactly 6 per reply, 0 framing errors, 0 FIFO overruns,
  0 ring drops, node `frames_bad=0`. The PIO receiver has no post-transmit settle delay and did not need one here.

Build the current-sink stage (above) on the breadboard. Drive PA9 with a
raw GPIO pulse train standing in for inverted OOK (idle high / pulse low)
before trusting the full USART framing. Put a scope across a visible
bench-only sense resistor (tens of ohms — large enough that 10–20 mA gives
a clearly visible pulse without an amplifier; the real 50 mΩ shunt needs
the INA181A1 to be visible at all, which only exists on the real NanoR4
board, not this breadboard stage) in series with the current path.

**Pass:** pulses appear only during intended "0" bits/start bit, idle
period shows ~0 mA, pulse amplitude and width match the 10–20 mA / UART
bit-time expectation from protocol §3. Also sweep the bench supply across
a range (not just ~20 V) while doing this and note what breaks first — see
"Voltage dependencies" below; this is the cheapest stage to gather that
data in.

#### Per-limb comparator threshold DAC (AD5593R) — planned

Instead of a trimpot per limb, the six comparator + inputs (0.6 V on the bench now) come from an
AD5593R used only as a DAC bank. The six INA180 outputs stay on six Nano analog inputs; the chip
adds no ADC use, so it can later be swapped for any 6-channel I2C DAC.

- **Pins:** Nano A4 = P101 = SDA, Nano A5 = P100 = SCL (IIC1, 400 kHz). They are the only two
  Nano pins used. A0–A3, A6 and A7 stay free for analog inputs, and D4/D5 (P103/P102, AN019/AN020)
  can take VIN_S or another sense signal. On the bench P101 is currently the VIN tap
  (`vin_sense.c`), so `vin@` is meaningless once `ad-init` has run.
- **Chip:** VDD from the Nano 3.3 V pin (its I2C inputs switch at 0.7 × VDD, so a 5 V supply
  would not see a 3.3 V controller), A0 low = address 0x10, 4.7 kΩ pull-ups to 3.3 V on SDA/SCL
  unless the breakout has them. Internal 2.5 V reference, 0–2.5 V range, 0.61 mV per code.
  I/O0–I/O5 = limb 0–5 thresholds, I/O6/I/O7 unused.
- **Power-up:** the outputs are high impedance until `ad-init` configures them, so the comparator +
  input floats and the comparator output is undefined until then. Run `ad-init`, then
  `ad-set ( ch mv -- )` for every limb before enabling the bus.
- **Firmware:** `Robot/io/ad5593r` (`ad5593r_init_dacs(6)`), `Board/ad5593r_cli.c`, I2C driver
  `Board/i2c1.c` (restored from history). Words: `ad-scan` (expect 0x10), `ad-init`, `ad-set`,
  `ad-show`. Built into `nano_r4_limb`; not yet run on hardware.
- **Check:** `ad-scan` finds 0x10; `600 0 ad-set` (channel 0 to 600 mV) puts 0.600 V on I/O0, and
  that is the comparator + input once the trimpot is out.

#### G431 ROM bootloader: fresh-chip programming (2026-12-03)

Goal: a node straight from the PCB house, with empty flash, can be programmed over its USART1 link.

**Boot selection (AN2606 §52, "Pattern 15", G431 only; no empty-flash auto-entry):**

| nSWBOOT0 | nBOOT0 | PB8 (BOOT0 pin) at reset | Boots |
|---|---|---|---|
| 1 (factory default) | – | high | system bootloader |
| 1 | – | low | main flash (empty flash: core locks up, no bootloader) |
| 0 | 0 | ignored | system bootloader |
| 0 | 1 | ignored | main flash |

Bench confirmation (G431KB Nucleo): nSWBOOT0=0/nBOOT0=1 with an empty flash locked up (DHCSR S_LOCKUP) and
no GPIO configured. After `-ob nSWBOOT0=1`, mass erase and a reset with PB8 held high (1 kΩ to 3.3 V on SB6/SB7),
the bootloader runs: USART pins in alternate function, no lockup. Via the ST-LINK VCP (USART2, 115200 8E1):
0x7F -> 0x79, GET -> protocol v3.1 with commands 00 01 02 11 21 31 44 63 73 82 92 (Get, Get Version,
Get ID, Read Memory, Go, Write Memory, Extended Erase, Write Protect/Unprotect, Readout Protect/Unprotect;
no legacy Erase 0x43), GET_ID -> 0x0468. Bootloader V13.4 (0xD4).

**Interfaces it listens on at once** (the first to see 0x7F / an address / sync wins): USART1 PA10 (RX) / PA9 (TX),
USART2 PA3/PA2, USART3 PC11/PC10, I2C2 (PC4/PA8) and I2C3 (PC8/PC9) at 0x54, SPI1/SPI2 slave, USB DFU.
USART: 8E1, hardware auto-baud from the 0x7F byte (no software jitter on G4).

**Leaving the bootloader:** Go (0x21) jumps to the application without a reset, but the bootloader's peripheral
setup is not undone (the app must reinitialize clocks, GPIO, USART). A reset returns to the bootloader if the
selection above still says so. Entering the loader from the app: either clear nBOOT0 (nSWBOOT0=0) or jump to
system memory at 0x1FFF0000 after disabling peripheral clocks, the PLL and interrupts and clearing pending
interrupts (AN2606 §4.1). The ROM loader changes no option bytes by itself; Write Memory to the option-byte area
can, and so can the app (unlock FLASH_OPTKEYR, write FLASH_OPTR, OPTSTRT, OBL_LAUNCH).

**Limb-board consequences:**
- A fresh chip needs PB8 high at reset once (pad or jumper to 3.3 V); with PB8 left to float low the empty chip does nothing.
- With nSWBOOT0 left at 1, PB8 must have a pull-down so the app boots; the same pad then doubles as the recovery entry.
- With nSWBOOT0=0/nBOOT0=1 programmed once, PB8 is free and the app boots, but a bad app can only be recovered over SWD.
- Updates in the field do not need either: the app can jump to system memory on a bus command.

**Option-byte write through the loader (bench, 2026-12-03):** `STM32_Programmer_CLI -c port=<VCP> br=115200 P=EVEN -ob nSWBOOT0=0`
(AN3155 Write Memory to 0x1FFF7800) programmed the option area, then the chip stopped answering: the G431 loader
does reset itself and reload the options after such a write (AN3155 lists this only for some families), so the
host's read-back timed out. Over SWD afterwards: nSWBOOT0=0, nBOOT0=1, empty flash, DHCSR 0x01090000 (S_LOCKUP).
Consequences: (1) an app/controller can flip nBOOT0 by Write Memory (or the app by FLASH_OPTR + OBL_LAUNCH) and get a
clean reset into the new boot selection; (2) the host must treat "no reply after the option write" as success and
re-sync (0x7F) afterwards, not as an error; (3) a loader image whose last step writes nBOOT0=1 gets a reset into
the new application with no extra command. Restoring the fresh-chip state: `-ob nSWBOOT0=1` over SWD, hard reset
with PB8 high; the loader then answered 0x7F/GET/GET_ID again.

**Proven on the bench (2026-12-03), host client `g431_loader/` (stml.py = AN3155 client, cycle.py = one cycle):**
- Factory state (nSWBOOT0=1, flash erased, PB8 high; SWD used only to set this) -> loader over USART2/VCP at 115200 8E1:
  sync, GET_ID, mass erase (0x44 0xFFFF), write boot stub (0x08000000) + app (0x08001800), read back and compare,
  UPDATE_META blank, then option write nSWBOOT0=0/nBOOT0=1 (raw layout: OPTR then ~OPTR, whole 0x40 block) ->
  loader resets itself -> stub -> app answers the CLI, and an app `reboot` returns to the app. 9.2 s per load.
  12 of 12 cycles passed with no SWD after the factory step (the ST-LINK hung on every ~6th SWD session; a USB replug
  clears it - a probe problem, not a loader failure).
- Re-entry without SWD or PB8: the app word `loader` (board-NucleoG431/Board/g431_glue.c) clears nSWBOOT0 and nBOOT0
  in FLASH_OPTR and fires OBL_LAUNCH. 20 of 20 cycles of app -> `loader` -> erase/write/verify -> option write -> app
  running passed, SWD never touched.
- Not yet proven: the same client run by the Nano over the analog bus (paced blind writes), recovery from a broken app
  (needs SWD or PB8 with nSWBOOT0=1), and a limb board (PB8 pull-down/BOOT0 pad).

**Over the analog bus, blind (2026-12-03): works at a slow loader baud.** Portable client `Robot/io/stm_loader/` (state
machine: `stm_loader_next()` gives the next transmission and the wait after it; host test `test/stm_loader_test.c`
models the ROM parser), Nano glue `board-NanoR4/Board/limb_loader.c` (`ldr-go`, `ldr-commit`, `ldr-status`, bench
`ldr-sync`, `ldr-ramtest`, `ldr-baud`; image embedded by `Scripts/gen_node_image.py`), SCI9 reopened 8E1 with the
receiver off (`limb_uart_loader_begin/send/end`). Replies are never read.
- The ROM loader's autobaud (0x7F) **fails at 50 kbaud and above over the analog bus and works at 38400, 19200 and
  9600** (bench: USART1_BRR stays 0 with ABRE set and RDR=0x1FB when it fails; BRR=0x1D4E etc. and TDR=0x79 when it
  syncs). Cause: the forward path shortens every low pulse by about 4 us (node PA10 edge capture with the app's
  `pa10-cap`: 100 kbaud 0x7F frame arrives as falls at 0/80 us, rises at 6/86 us instead of 10/90; 50 kbaud: low 16 us
  instead of 20). The app's DMA receiver tolerates that at 100 kbaud (margin ~1 us), the loader's detector does not.
  The loader keeps the baud it measured, so the whole session runs at 19200 (default `LIMB_LOADER_BAUD`): 42 KB takes
  about 35 s including waits.
- An earlier note of mine that "the whole image arrived intact" at 100 kbaud was wrong: the flash simply still held the
  same image from the Python cycles, and the commit never landed (nBOOT0 stayed 0, node stayed in the loader). Always
  check from a blank flash (SWD mass erase, read back blank) and judge by the node booting after the commit.
- Margins: option-byte write command/address gaps 100 ms (STM_WAIT_OPT_MS), 20 ms after each 256-byte block, 4 s after
  the mass erase, 2 s after the commit; 100 ms line-idle settle after reopening SCI9 before the first byte.
- Loader write limits found on the way: RAM below 0x20004000 NACKs Write Memory (0x20004000-0x20005800 accepts).

- **Repeat result (2026-12-03/04): 13 of 13 bus loads passed** (`bus2.py`): 10 via the app's `loader` word with no SWD at
  all, 3 from SWD-erased flash verified blank. Each took about 36 s and ended with the node app running (10/10 pings,
  uptime in range) and nBOOT0=1. SWD was used only for the factory step.
- **Setting TXINV through the loader is not possible:** the G431 ROM loader NACKs both Read Memory and Write Memory at
  a peripheral address (tried USART1 CR2, 0x40013804); it only takes RAM above 0x20004000, flash and the option-byte
  area. TXINV also may only be written with UE=0. The remaining routes to receive replies: a two-stage load (blind
  write of a small RAM stub, `Go` into it, the stub is our own loader with the right TX polarity, real ACKs and a
  faster baud), or the XOR/D10 polarity select stacked for the next PCB run.

- **Bus baud sweep (2026-12-04, extra load on the G431 RX/TX pins removed), app protocol, `limb-baud` run-time word on
  both ends, node rebooted before each rate:** 50000, 75000 and 100000 pass 30/30 and 300/300; 90000 and 105000-150000
  fail (0/30). The result is not monotonic (90000 fails, 100000 passes), which points at the Nano SCI9's baud
  divisor error at some rates rather than a smooth analog limit; the top is still about 100 kbaud. Switching rates on
  the fly without resetting the node leaves one end stuck and gives history-dependent results, so always reboot the
  node between rates. Decision: 100 kbaud for the RAM mini-loader; 75 kbaud is the rate with the most margin that
  also passed clean.

- **Two-stage loader (2026-12-04): works, with replies.** Stage 1 is the blind ROM-loader session at 19200 (sync, Write
  Memory of the 1308-byte RAM mini-loader to 0x20004000, `Go`); stage 2 is the mini-loader's own protocol at the bus
  baud (100 kbaud, 8N1, TX inverted like the app) with CRC-16 framed, acknowledged, retried requests: PING, ERASE
  (pages), WRITE (256 B, retry-safe), CRC32 of each image checked against the controller's copy, BOOT (sets
  nSWBOOT0=0/nBOOT0=1 and resets). Source: `board-NucleoG431/ramload/` (stub), `Robot/io/stm_loader/` (`stm_loader`
  stage 1 incl. Go, `ramload_host` stage 2, `ramload_proto.h`; host tests in `test/`), Nano `Board/limb_loader.c`
  word `ldr2-go`. One load takes about 8 s (the blind path took 36 s), mostly the 43 KB at 100 kbaud, and a corrupted
  or lost frame is retried instead of silently producing a bad image.
- **Two-stage repeat result (2026-12-04): 13 of 13 passed** (`g431_loader/bus3.py`, `runbus3.sh`): 10 via the app's
  `loader` word (no SWD) and 3 from SWD-erased, verified-blank flash. Each load took 8.0-8.2 s, every image CRC32-checked
  by the node, 43172/43172 bytes, node app answering 10/10 pings afterwards. Only 2-3 retries per load, the same count
  every time, so probably the first PINGs sent before the stub's UART is up rather than bus loss (not yet separated).
- **Gotcha found while bringing the stub up: the ROM loader leaves HSITRIM at 80 (HSI16 about 5% fast).** A stub that
  just switches to HSI16 and sets BRR for 115200 really runs at ~121 kbaud: the ST-LINK VCP then saw nothing at 115200
  and a valid 'R' only when read at 117-125 kbaud. The stub writes HSITRIM back to the default 64 before configuring
  the UART. Any RAM code run after a ROM `Go` should do the same (or run from the PLL it sets up itself).
- **Debug technique that worked:** write progress markers and the UART/GPIO/RCC registers to RAM at 0x20005000 from the
  stub and read them with `STM32_Programmer_CLI mode=UR -r32 0x20005000 N` (RAM survives the reset-attach; the
  HOTPLUG attach fails after a ROM `Go`).

- **RP2040 as loader host (2026-12-05): `ldr2-go` works from the Strawbot controller's PIO UART.** 3 of 3 loads
  (node put in its ROM loader with the `loader` word, no SWD), each 9.1 s, 43268/43268 bytes, 2 retries, node
  answering `limb-ping` afterwards. Words: `ldr-bus`, `ldr2-go`, `ldr-go`, `ldr-commit`, `ldr-status` (board-NanoRP2040
  `Board/limb_loader.c`, glue to `Robot/io/stm_loader/node_loader`; images from `Robot/io/stm_loader/gen_node_image.py`).
  **Gotcha:** in loader mode the node's PA9 idles high, its sink holds UART_IO *low* at idle, and the PIO receiver read
  that as a start bit forever (framing error, then a wait-for-high that never ends), so the transmit poll never ran
  and the first loader byte never left. Fix: in 8E1 (replies not read) the PIO's input is forced high with
  `gpio_set_inover(io, GPIO_OVERRIDE_HIGH)`, so the receiver never starts.

- **Faster bus (2026-12-05): R102 = 4.7 kΩ, R104 (bleed) = 2.2 kΩ, then transmit pre-emphasis in the RP2040 PIO.** RP2040
  controller, node rebooted between rates, `limb-pio-baud` + node `limb-baud`:
  - With the two resistor changes alone the forward path was clean to **250 kbaud** (30/30, 200/200 pings), marginal
    at 300k (21-28/30) and dead from 350k. UART_IO pad drive 4 mA vs 12 mA made no difference (`limb-pio-drive`).
  - Scope (300 kbaud, 3.3 us bit): the bus starts to fall about 0.9 us after UART_IO falls and crosses 10 V at about
    1.5 us, then settles near 1 V; a rise follows UART_IO in about 0.1 us. A low pulse reaches the node about 1.4 us
    short. The node times its samples from the (late) start-bit fall while the rises are not late, so its sample point
    sits about 0.4 bit late: it fails once that residual skew passes roughly 0.41 bit.
  - **Pre-emphasis:** the PIO transmitter holds each rising edge back `adv` cycles inside its 8-cycle bit slot (so falls
    are `adv` cycles early relative to rises; no timing drift). `adv` = round(skew x 8 x baud), 0..3, from
    `LIMB_TX_SKEW_NS` (env `strawbot_frontend`: 1400) or the run-time word `limb-pio-skew ( ns -- )`. The OSR word is
    now built per byte by the CPU (data [+ parity] + stop; per-bus buffer sized for a maintenance chunk).
  - Result with 1400 ns: **clean to 550 kbaud** (30/30; 500k 500/500, 550k 300/300, 0 bad frames), 575k 6/30, 600k and
    up 0/30 (the node hears about 10% of the pings, so it is the forward path). The cap fits the residual-skew rule:
    3 cycles is 0.375 bit, and 1.4 us minus that over one bit crosses 0.41 bit at about 560 kbaud. More hold-back
    (up to about 5 cycles) would need a tighter slot and might reach about 700 kbaud; 1 Mbaud would need the falls
    advanced by more than a bit and the bus swing (about 0.6 us slew) does not fit in 1 us.
  - Simulator: `board-NanoRP2040/Scripts/limb_pio_sim.py` compares every edge of the transmit waveform, cycle for
    cycle, for adv 0-3 in 8N1 and 8E1. The two-stage loader still passes (2/2) with the new program.
  - The UART_IO high level sags from about 3.3 V to 2.7 V roughly 1 us after each rise, probably the comparator
    (still live on the breadboard) pulling against the driven pin; the PCB can park it with its threshold control.

- **Factory bring-up at 500 kbaud (2026-12-05, experiment): a full node update takes 5.2 s instead of 9.1 s.** RP2040
  controller on the breadboard front end (R102 4.7 kΩ, bleed 2.2 kΩ, pre-emphasis 1400 ns), node in its ROM loader
  (`loader` word), `ldr2-go` with stage 2 at 500 kbaud: stage 1 1.3 s (ROM loader, fixed at 19200) + stage 2 3.9 s
  (43268 bytes, every image CRC32-checked, 2 retries, node booted the app) vs 1.3 s + 7.8 s at 100 kbaud. The speedup is
  only 2x for a 5x faster link: the wire time is about 0.9 s of the 3.9 s, the rest is per-frame acknowledgement and
  flash erase/program time (split not measured). How it was run: RAM mini-loader built for the rate
  (`make STUB_BAUD=500000 OUT=ramload_500k` in `board-NucleoG431/ramload`), `Board/node_image.h` made with it,
  `500000 ldr-bus-baud` on the controller (bench word), node app left at its 100 kbaud build (so the 500 kbaud ping
  after the load timed out and the 100 kbaud one passed). Not done: a node app built for 500 kbaud.
  **Why it matters beyond loading:** this is the first data point for the information-exchange protocol. The link is
  now 5x faster than the 100 kbaud the frame formats (`limb_bus.h`: 7-byte frames, 4-byte payloads) were sized for. If
  more can be sent in less time, the protocol can carry different information (more state per cycle, bulk streams,
  bigger maintenance chunks) rather than the same frames faster; the per-frame overhead and the acknowledgement
  round trip, not the baud, are what the 2x loader result says to look at first.

- **Schematic parts + PIO pre-emphasis (2026-12-05): R102 = 100k, R104 = 4.7k back on the breadboard, so the PCB could go as drawn.**
  Scope (62.5 kbaud, bus 20 V): UART_IO fall to bus-10V crossing 4.0-4.1 us, rise 0.1-0.2 us, so about 3.9 us of skew; the
  UART_IO high level stays at 3.3 V (no sag: the 4.7k bleed gives ~0.43 V at the INA, below the comparator threshold, so
  the 2.7 V sag seen with the 2.2k bleed was the comparator). Map of 30 pings at hold-back d = 0..3 PIO cycles
  (`sweep9`: `limb-pio-skew` set to exactly d cycles; node rebooted per baud):

  | baud | d=0 | d=1 | d=2 | d=3 |
  |---|---|---|---|---|
  | 62.5k | 30 | 30 | 30 | 30 |
  | 100k | 12 | 30 | 30 | 30 |
  | 125k | 0 | 30 | 30 | 30 |
  | 150k | 0 | 0 | 30 | 30 |
  | 175k | 0 | 0 | 0 | 30 |
  | 200k, 250k | 0 | 0 | 0 | 0 |

  Confirmed with `LIMB_TX_SKEW_NS` = 3900 (d = 3 from about 110 kbaud up): 100k 200/200, 150k 200/200, **175k 300/300**.
  So the PIO alone takes the as-drawn parts from 62.5k to **175 kbaud clean** (2.8x); 200k fails because 3 cycles
  (0.375 bit) leaves 0.40 bit of residual skew, the same limit as before. With R102 = 4.7k and R104 = 2.2k it is
  550 kbaud (3.1x more) for two value changes plus an R104 footprint rated for ~180 mW.

- **Duty feedback vs the sweep map (2026-12-05, R102 100k / R104 4.7k):** node `pa10-cap` on a 0x55 burst from the RP2040
  (`limb-pio-tx55`), 3 captures per setting, median low/high widths in us (the word prints whole us, so +-1 us), compared
  with the pass counts above. Received low width / nominal bit (pass count of 30 in brackets):

  | baud | d=0 | d=1 | d=2 | d=3 |
  |---|---|---|---|---|
  | 62.5k | 0.75 (30) | 0.88 (30) | 1.00 (30) | 1.12 (30) |
  | 100k | 0.60 (12) | 0.80 (30) | 0.90 (30) | 1.00 (30) |
  | 125k | 0.50 (0) | 0.62 (30) | 0.75 (30) | 0.88 (30) |
  | 150k | 0.45 (0) | 0.60 (0) | 0.60 (30) | 0.75 (30) |
  | 175k | 0.35 (0) | 0.53 (0) | 0.53 (0) | 0.70 (30) |
  | 200k | 0.20 (0) | 0.40 (0) | 0.60 (0) | 0.60 (0) |
  | 250k | no edges (0) | 0.00 (0) | 0.25 (0) | 0.25 (0) |

  Every passing setting has a received low pulse of 0.60 or more of a bit, every failing one 0.60 or less, so the link
  works when the node still sees a low pulse of roughly 0.62 bit or more (a residual skew of about 0.38 bit). The
  measured skew is about 4 us at every baud, matching the scope. The mapping is sharp enough to use as feedback; the
  ties at 0.60 (150k d=1 fails, d=2 passes; 200k d=2/3 fail) are the whole-us resolution of `pa10-cap`, which would need a
  finer timestamp (0.1 us) for a real tuner. Over-compensation was only tested to 1.12 (62.5k d=3, passes).

  **Controller-side measurement, `limb-sense` (2026-12-05, SENSE_OUT on A0/GPIO26).** The RP2040 samples the INA output
  at 500 kS/s by DMA while bus 0 sends eight 0x55 bytes, and reports the mean low pulse as a percent of a bit (about 39
  low and 39 high pulses a capture, three captures agree within 1-2 points). Same settings as the node table:

  | baud | d=0 | d=1 | d=2 | d=3 |
  |---|---|---|---|---|
  | 100k | 58 | 71 | 84 | 95 |
  | 125k | 47 | 61 | - | - |
  | 175k | 35 | 35 | 46 | 59 |

  Node side said 60/80/90/100 at 100k and 50/62 at 125k (d=0/1), so the two views agree to within the node's whole-us
  rounding and the sense path's 2 us sample, with the controller reading a few points low at 100k (threshold placement).
  The 0.62-bit pass line shows up on the controller side too (125k d=1 reads 61%). Limit: one sample is 2 us, so it is
  useful only to about 150 kbaud (175k already shows d=1 = d=0; 250k finds 2 pulses; at 500k the INA output barely swings
  with the sample rate). Beyond that it needs a faster ADC burst (the ADC is the limit, 500 kS/s) or sub-sampled
  repetition of the burst. The word is `limb-sense` in `Board/limb_sense.c`; the average over the burst is not locked to
  the ADC clock, which is what gives the fractional-sample resolution.

- **16 PIO cycles per bit (2026-12-05, R102 100k / R104 4.7k as drawn).** The program in `Board/limb_pio_uart.c` now runs
  16 cycles per bit with a rising-edge hold-back of 0..11 cycles (was 8 cycles, 0..3). Simulator exact for adv 0..11,
  8N1 and 8E1. Node pings out of 30, hold-back d cycles (ns) at each baud:

  | baud | result |
  |---|---|
  | 175k | d=6 (2.15 us) 30, d=8 30, d=11 30 |
  | 250k | d=8 (2.0 us) 0, d=11 (2.76 us) 30 |
  | 300k | d=10 (2.1 us) 0, d=11 (2.3 us) 0 |
  | 350k | d=11 (2.0 us) 0 |
  | 400k | d=11 (1.7 us) 0 |

  The as-drawn parts now reach 250 kbaud (were 175k): the hold-back needed is about 2.7 us of the roughly 4 us skew,
  leaving under 0.38 bit. 300k would need the same 2.7 us but 11 cycles is only 2.3 us there, so the ceiling is now the
  11-cycle limit of a 16-cycle slot. Beyond it needs a longer hold-back range (32 cycles a bit, or a different edge
  scheme) or the R102/R104 values. The program grew to 29 instructions: on a 6-bus build pio0 holds the limb program
  plus the PDM mic (2); the mic-scope-mirror word (2 more) would no longer fit there.

- **32 PIO cycles per bit (2026-12-05, same as-drawn parts).** The 16-cycle slot's 11-cycle limit was the ceiling, so
  the slot is now 32 cycles with a hold-back of 0..26 (0.8 bit; more would eat the high pulse). The start bit goes
  through the normal slot (OSR word = start + data [+ parity] + stop), the receiver samples start + 8 data bits from
  mid-start-bit, and the slot's instruction words come from `Board/limb_pio_slot.h` (shared with the simulator, which
  is exact for adv 0..26, 8N1 and 8E1). Program back to 28 instructions. Node pings out of 30:

  | baud | result |
  |---|---|
  | 250k | d=20 (2.5 us) 30, d=24 30, d=26 30 |
  | 275k | d=22 (2.5 us) 14, d=26 (3.0 us) 30 |
  | 300k | d=24 (2.5 us) 0, d=26 (2.7 us) 30 |
  | 325k | d=26 (2.5 us) 0 |
  | 350k | d=26 (2.3 us) 0 |

  Ceiling with the as-drawn parts is now about 300 kbaud, up from 250k (16 cycles) and 175k (8 cycles). It is the 0.8-bit
  hold-back limit against the ~4 us skew: the link needs the held-back time to be about 2.7 us or more, which is 0.8 bit
  at 300k and more than a bit above 325k, so no finer or longer slot gets past ~310k. Beyond that needs the R102/R104
  parts (550k) or a front end that does not skew.

- **Faster comms: what is available for the next spin or turn (noted 2026-12-05).** Measured on the breadboard, all with
  the current two-wire power-and-data bus:
  1. As drawn (R102 100k, R104 4.7k) + PIO hold-back: 175 kbaud clean (user decides the PCB order from this).
  2. R102 4.7k + R104 2.2k (value-only; R104 footprint for ~180 mW) + PIO hold-back: 550 kbaud clean.
  3. On the PCB the micro should park the comparator threshold while it transmits (the 2.2k bleed puts ~0.9 V at the INA,
     above the ~0.6 V threshold); the breadboard cannot, which is the UART_IO sag.
  4. Software knobs already in the controller: baud (`limb-pio-baud`), hold-back from skew (`limb-pio-skew`), UART_IO pad
     drive (`limb-pio-drive`, no effect seen), stage-2 loader baud (`ldr-bus-baud`).
  5. Ideas not built: a wider hold-back range (4-5 cycles, or 16 PIO cycles per bit) would move the as-drawn ceiling toward
     250k and the tuned one toward 700k; the node's receive threshold (PCB comparator) and the controller's receive
     sample point are further adjustable parameters.
- **Faster comms, broader options (discussion, not evaluated on the bench).** The limit here comes from switching the
  power rail to carry data (low bits dip the supply), so the speed is set by a ~20 V swing through a series P-FET and the
  bus capacitance. Industry carries data over the same two wires without cutting power by superimposing a small signal
  on the DC through coupling inductors and capacitors (PoDL):
  - IEEE 802.3cg 10BASE-T1L: 10 Mb/s single pair, point-to-point with PoDL, long reach; PHY ADIN1100 (RMII/MII), MAC-PHY
    ADIN1110 (SPI); ADI SPoE reference designs pair it with the LTC4296-1 PSE.
  - 10BASE-T1S: 10 Mb/s multidrop mixing segment (e.g. Microchip LAN8670); PoDL on multidrop is being standardized in
    IEEE P802.3da (draft D2.0, October 2024: check the approved text before relying on it).
  - Automotive sensor buses: DSI3 and PSI5 are the same architecture as ours (voltage modulation down, current modulation
    up, power on the same two wires) and run at a few hundred kbit/s (PSI5 up to 189 kbit/s), which is about where this
    bus lands.
  - Costs to weigh: a coupling inductor in the power path rated for the limb current (sized for amps, not signal), a MAC
    and stack on a small node (Ethernet) versus a UART-class link, and the PHY's cost per node. The G431 node has an
    FDCAN peripheral, so CAN FD (several Mbit/s, differential) with an LC bias-T is another route worth costing.
- **Adaptive link parameters (design direction).** The link has several settable parameters whose best values depend on
  part tolerances and the individual limb (baud, TX hold-back, pad drive, RX sample point, comparator threshold). Approach:
  a safe default for every case; per-link optimisation by measuring (the sweep matrix above is the data shape: a feasible
  region with a ridge, where the needed hold-back grows with baud); keep the margin (centre of the passing band, not the
  edge); re-adapt when the error rate rises (a limb lost or changed: the controller walks differently). A rate/parameter
  change must be a two-phase commit with a safe-default fallback on timeout, since changing one end alone leaves the
  link stuck (seen in the baud sweeps).

**Over the analog bus (older note, kept for the reply path):** the ROM loader's TX (PA9) is not inverted, and the node's Q1 sink inverts
the line. In loader mode PA9 idles high, which turns Q1 on (about 9 mA standing) and puts D12 low at idle with
active-high data, which the Nano's SCI cannot receive (SCMR.SINV inverts only the data bits, not the start/stop
levels). The forward path (Nano D11 to PA10, non-inverted, 8E1 at 100 kbaud) is compatible. Options: write without
reading ACKs (paced, with a bus-level check afterwards), invert D12 in hardware for loader mode, or read the reply
with a timer capture instead of the SCI.

**Superseded (2026-12-04):** the two-stage RAM loader above gives acknowledged loading over the bus with the current hardware, so the XOR/D10 polarity select below and the Q4-gate-from-LM339-inverter change that was meant to free D10 for it are no longer wanted (user decision). Kept for the record.

**Deferred to the next PCB run (not in the current spin):** a 74LVC1G86 XOR between the comparator output and D12,
with D10 as the polarity select (low = app, high = loader). It costs no pin once Q4's gate comes from a spare LM339
inverter on D11 instead of D10 (the same change is wanted anyway). The loader's 8E1 reply then arrives with correct
start/stop levels. The current PCB run keeps the current architecture; in-bus programming on this spin uses paced
blind writes (or SWD/PB8 for first programming).

### Stage 3 — full frame + CRC round trip

Two steps, cheapest first:

1. **Protocol-only checkpoint — DONE (2026-11-02):** ran this against the
   real NanoR4 (board 007) instead of a second Nucleo, as a disposable
   Arduino-framework firmware (`limb_board/bench_bringup/
   limb_controller_bench/`) sending a canned PING directly into the
   node's USART1_RX at 3.3 V logic, skipping the limb-voltage (nominally 20 V) physical layer
   entirely. **Passed**: NanoR4 `ok=86 fail=16 got=6` (all fails were
   before the node firmware was up, zero since), node `seen=93 good=81`.
   Validates frame parsing (§2), CRC-8/SMBUS (§2, check value `0xF4` for
   `"123456789"`), and PING dispatch (§4) in isolation from the analog
   work above. Board 007 is running this disposable firmware, not its
   real TimbreOS build — reflash that back before any other use of the
   board.
2. **Real controller:** wire the node into the actual NanoR4 limb port
   (downstream voltage divider per architecture §2, 120 kΩ/22 kΩ into the
   node's UART RX) and the Stage 2 current-sink stage's output through the
   new comparator (above) into D12. Drive a real PING from the NanoR4's
   firmware, confirm the node parses it, replies, and the controller's CRC
   check and dispatch match.

**Pass:** NanoR4 sends PING, node's reply frame passes CRC on the
controller side, health byte reads OK; repeat for CALIBRATE and SET with a
dummy load standing in for a muscle, confirming the accepted/clamped/
refused status byte matches what was commanded (e.g. command >4.0 ms
on-time and confirm "clamped" comes back per protocol §4.3).

### Stage 4 — discovery against a second node

Needs a second node-side board (materials gap, noted above). Daisy a pass-
FET stage (or a second breadboarded current-sink/UART-RX node) behind the
first and run the §5 discovery loop: wake-ack seen → PING → position
increments → no wake-ack stops the chain. Confirms the per-shoulder
discovery algorithm end-to-end, not just a single node's frame handling.

**Pass:** discovery on the test shoulder returns exactly 2 positions with
correct PING results, and removing the second node's power makes discovery
correctly stop at 1.

## Voltage dependencies (bus voltage is not yet fixed)

Per the sibling protocol-design session: the bus idle-high level is called
**limb voltage** (SMA_Limb_Bus_Protocol.md), nominally **20 V**. That is the
factored default used throughout this plan (it replaces the old 20–21 V
ambiguity), a current bench value, not a settled constant — final limb
voltage trades off against time-slot count (higher voltage → shorter
on-time per muscle → more slots fit a 20 ms frame → fewer nodes needed, or
the reverse) and will be tuned at the bench. Everything below is wired or
sized against *today's* nominal 20 V; this table is what to re-check before
treating any of it as final, and what to actually measure while stages 2/3
are on the bench anyway.

| Item | Why it's voltage-dependent | What to do |
|---|---|---|
| Comparator threshold (trimpot divider, new stage above) | If the current-sink is a plain resistor, pulse amplitude is I ≈ V_bus / R_sink — it scales with bus voltage. A trip point tuned for "10–20 mA at 20 V" will misread presence at a different bench voltage. **Most urgent** — this is being actively wired. | Prefer a current-regulated sink (not a plain resistor) if parts allow, so pulse amplitude stays ~constant across the sweep. Otherwise treat the pot as "re-tune per voltage," not a one-time setting, and say so on the breadboard/BOM note. |
| Downstream divider into UART RX (120 kΩ/22 kΩ, architecture §2) | Fixed ratio (÷6.45, i.e. ×0.155): at nominal 20 V → ~3.10 V into the RX pin (the bench's 122 kΩ/22 kΩ gives ~3.06 V), leaving only ~0.2 V (~6%) of headroom under 3.3 V. Below ~13 V the divided output drops under a typical 3.3 V-logic V_IH (~2.0 V; the G431's 0.7·VDD is 2.31 V, so ~15 V there) and framing degrades; above ~21.3 V it exceeds 3.3 V and risks the pin's absolute-max rating (not 5 V-tolerant unless confirmed otherwise). | Safe window with this ratio is roughly **13–21 V limb voltage**, with nominal 20 V near the top of it (an overvoltage trim of more than ~1 V on the supply is the thing to avoid). If the voltage tuning lands outside that, the divider ratio needs to change, not just the pot. |
| Hold-up capacitor sizing | Stored energy is ½CV², sized against the nominal 20 V limb voltage (anything sized at 21 V holds ~9% more energy, ½CV², than at 20 V, so redo it at 20 V). Lower limb voltage can starve node logic during the quiet window even though the ratio looks fine on paper. | No specific C value in this plan yet — flag for whoever sizes it, and re-check by experiment if bench testing goes meaningfully below nominal 20 V. |
| Pulse-ceiling clamp (4.0 ms, `FIRMWARE_NOTES.md`) | Thermal/energy-derived at a specific operating voltage. Not a bench-bringup fix. | Note only: this constant needs re-deriving once a real operating voltage is chosen, not before. |
| Gate-clamp zener on the P-FET chain-isolation switch (~12 V, architecture) | Already conducting at nominal 20 V (the clamp is above its ~12 V knee, so it limits Vgs for any limb voltage above that). What grows with limb voltage is its bias current, (V − Vz)/R_series, and so its dissipation, so the risk is a sweep going *up* from 20 V; downward sweeps are safe until limb voltage nears the zener voltage, where Vgs (drive) starts to fall. | Check bias current and zener power first if the bench sweep goes above 20 V; not a concern for downward sweeps. |

**Fine as-is:** the capacitor-coupled gate timeout RC network runs off the
3.3 V logic rail, not the bus — no voltage-range dependency, no change
needed.

**Practical ask folded into Stage 2/3:** while bringing up the current-pulse
and frame round-trip stages, sweep the bench supply across a reasonable
range (not just nominal 20 V) and record what breaks first (comparator misread,
RX divider out of range, logic brownout) — that's the actual data that
answers "what's the acceptable bus-voltage range," not a number picked in
advance. Record constants-tuned-at-which-voltage here as that data comes in,
so whoever settles the final operating voltage knows exactly what to
re-check.

## Protocol §9 open items — what this resolves vs. what stays open

| §9 item | Status after this bring-up |
|---|---|
| Upstream link is a schematic change, not yet laid out | **Partially resolved.** Stages 1–3 pin down the node-side current-sink circuit and prove out a controller-side comparator addition on one port. The real multi-port RX mux (replacing the 138's demux-only direction) is still not drawn — stays open for schematic capture. |
| Achievable upstream baud rate is unmeasured | **Resolved by Stage 2/3 measurement** — record the actual achieved baud and settling time against the comparator's real response, not assumed from HART's 1200 baud floor. |
| Break/wake/message timing constants (50 µs settle, ~1 ms reply deadline) | **Partially resolved.** Stage 3's real round-trip on real hardware either confirms these or gives measured replacements. Full confidence needs the real `sma_node` MCU, not just the substitute — stays open in that sense. |
| CRC8 choice | **Unaffected** — this is a design choice, not a hardware unknown; bring-up just confirms the implementation matches the `0xF4` check value. |
| Maintenance-mode byte-level framing (§8) | **Stays open** — out of scope for this bus/link bring-up (no CLI tunneling or firmware-update testing here). |
| Maintenance session idle-timeout value | **Stays open** — same reason. |
| Hosting TimbreOS + CLI on a node at all | **Stays open** — this bring-up's node firmware is deliberately minimal/bare, not a TimbreOS port; out of scope here. |

Also newly flagged by this bring-up (not in the original §9 list): the
**controller-side comparator does not exist in the current architecture
doc** (see "Hardware finding" above) — needs its own line in whatever
tracks open schematic work for `sma_node`/NanoR4.
