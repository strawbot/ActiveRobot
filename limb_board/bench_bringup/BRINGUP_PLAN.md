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

### Stage 3 — full frame + CRC round trip

Two steps, cheapest first:

1. **Protocol-only checkpoint — DONE (2026-11-02):** ran this against the
   real NanoR4 (board 007) instead of a second Nucleo, as a disposable
   Arduino-framework firmware (`limb_board/bench_bringup/
   limb_controller_bench/`) sending a canned PING directly into the
   node's USART1_RX at 3.3 V logic, skipping the 21 V physical layer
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

Per the sibling protocol-design session: the 20–21 V figure used elsewhere
in this plan is a current bench value, not a settled constant — final bus
voltage trades off against time-slot count (higher voltage → shorter
on-time per muscle → more slots fit a 20 ms frame → fewer nodes needed, or
the reverse) and will be tuned at the bench. Everything below is wired or
sized against *today's* ~20 V figure; this table is what to re-check before
treating any of it as final, and what to actually measure while stages 2/3
are on the bench anyway.

| Item | Why it's voltage-dependent | What to do |
|---|---|---|
| Comparator threshold (trimpot divider, new stage above) | If the current-sink is a plain resistor, pulse amplitude is I ≈ V_bus / R_sink — it scales with bus voltage. A trip point tuned for "10–20 mA at 20 V" will misread presence at a different bench voltage. **Most urgent** — this is being actively wired. | Prefer a current-regulated sink (not a plain resistor) if parts allow, so pulse amplitude stays ~constant across the sweep. Otherwise treat the pot as "re-tune per voltage," not a one-time setting, and say so on the breadboard/BOM note. |
| Downstream divider into UART RX (120 kΩ/22 kΩ, architecture §2) | Fixed ratio (÷6.45, i.e. ×0.155): at 20 V → ~3.10 V into the RX pin. Below ~13 V the divided output drops under a typical 3.3 V-logic V_IH (~2.0 V) and framing degrades; above ~21.3 V it exceeds 3.3 V and risks the pin's absolute-max rating (not 5 V-tolerant unless confirmed otherwise). | Safe window with this ratio is roughly **13–21 V bus**. If the voltage tuning lands outside that, the divider ratio needs to change, not just the pot. |
| Hold-up capacitor sizing | Stored energy is ½CV², sized against ~20–21 V. Lower bus voltage can starve node logic during the quiet window even though the ratio looks fine on paper. | No specific C value in this plan yet — flag for whoever sizes it, and re-check by experiment if bench testing goes meaningfully below ~20 V. |
| Pulse-ceiling clamp (4.0 ms, `FIRMWARE_NOTES.md`) | Thermal/energy-derived at a specific operating voltage. Not a bench-bringup fix. | Note only: this constant needs re-deriving once a real operating voltage is chosen, not before. |
| Gate-clamp zener on the P-FET chain-isolation switch (~12 V, architecture) | Only at risk if voltage sweeps go *up* from 21 V, not down. | Check this first if the bench sweep goes above 21 V; not a concern for downward sweeps. |

**Fine as-is:** the capacitor-coupled gate timeout RC network runs off the
3.3 V logic rail, not the bus — no voltage-range dependency, no change
needed.

**Practical ask folded into Stage 2/3:** while bringing up the current-pulse
and frame round-trip stages, sweep the bench supply across a reasonable
range (not just 20 V) and record what breaks first (comparator misread,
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
