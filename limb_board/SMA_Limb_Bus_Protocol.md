# SMA limb bus — application protocol

Formalizes a wire-level frame format, CRC, and the ping/calibrate/set command
set on top of **token mode** as described in `SMA_Limb_Bus_Architecture`
§13–14. That document sketches the architecture in prose; this one pins down
the bytes. Read §13 (token mode) and §14 (layered protocol) first — this is
Layer 1 ("Muscle activation") of that layering, extended with PING and
CALIBRATE, plus a formal statement of the per-shoulder discovery algorithm
that §15.2 describes only in prose.

**Status:** design-only, matching the architecture doc's own status. Nothing
here is built or tested against real nodes. Does not revisit, and should not
be read as superseding, any decision already made in the architecture doc:
the physical layer (§2–3), the choice of token mode over bus mode (§13.6),
the capacitor-coupled gate timeout (§9.2), or firmware update mechanics
(§14.2/14.4). Those stand as written.

**Not covered here:** bus mode's addressed-message framing (§14.3-14.4)
itself — §8 below builds a feature on top of it without redesigning it. The
topology/parameter-file mechanism that discovery results feed into is also
out of scope; §7 below just states the handoff shape.

**Limb voltage:** this spec's name for the bus's idle-high level —
architecture §2's "20–21 V" figure is a bench-tunable setting, not a fixed
physical constant (the bench is where that tuning happens, per voltage-
resilience discussion), so every mention of it here says "limb voltage"
rather than citing a number, with one exception: **nominally 20 V** is the
factored-out default value wherever a concrete number is actually needed.
Anything load-bearing elsewhere (divider ratios, clamp margins, cap
sizing — none of which live in this doc) is tracked against this same
term in whichever doc owns that calculation, not re-derived here.

---

## Terminology: muscle mode and comms mode

Two mutually exclusive node states, orthogonal to the token-mode/bus-mode
axis — either of those can run in either state, at different times:

- **Muscle mode:** the node may be actively driving a muscle gate. Most of
  a node's power window (architecture §13.4) is spent here.
- **Comms mode:** no muscle activity takes place at all. Ordinary message
  exchange — PING/CALIBRATE/SET, maintenance mode (§8) — happens here,
  never during muscle mode.

A node is in exactly one of the two at any moment; they never overlap.
This is what makes §6's VIN-loss handling work without false-tripping on
ordinary traffic: a SET (or any other message) is only ever sent to a node
that's currently in comms mode, so by construction no comms traffic — no
break, no 0 V data bit — happens while a given node is in muscle mode.
An edge-detector armed only during muscle mode therefore never sees a
legitimate protocol low at all; the only thing that can make bus voltage
drop while it's armed is a real fault.

Comms mode has two forms, both built on the existing per-node downstream
pass switch (architecture §9's fault-isolation design) rather than a new
mechanism:

- **comms-single:** this node's own downstream pass switch opens,
  isolating everything past it so the controller is 1:1 with just this
  node. This is what an ordinary token-mode slot already is, given a
  name; maintenance mode (§8) is comms-single held open across more than
  one frame.
- **comms-broadcast:** every node's downstream pass switch stays closed —
  the whole chain stays connected and every node listens to the same
  traffic at once. This is what §8.4's firmware-update broadcast variant
  already is, given a name.

The transition into comms mode is an ordinary bus-voltage edge, not a
separate signal: §2's break already marks frame start, and the sync byte
that follows it is sent as a normal UART byte — its own start bit *is*
the thing a node synchronizes on, not some additional "sync pulse" layered
on top of UART framing. A node in muscle mode watches for that same kind
of edge (high-to-low); seeing it ends muscle mode under normal operation,
and seeing it unexpectedly is exactly §6's VIN-loss case — one mechanism,
two readings depending on whether the transition was scheduled.

---

## 1. The upstream link: UART over current pulses

The previous version of this spec left the node→controller (upstream) byte
channel as an open hardware question — the architecture doc flags "what
feeds the limb UART's receive pin (D12), since node replies are read as
current today" (§15, open decisions). This resolves it rather than waiting
on it: use a real UART peripheral on both ends, and make the physical
medium (current modulation instead of voltage) a small piece of analog
glue around that peripheral, invisible to firmware above it.

UART, not I²C, for this link specifically: I²C's protocol model wants two
independent lines (clock plus data); after the downstream voltage line,
the only degree of freedom left for the node to signal with is current on
the shared return — a single channel. UART only needs one line because it
self-clocks off the start bit, the same trick the downstream link already
uses (break + sync byte for autobaud, §2), so it maps onto a single channel
the way I²C doesn't, and it keeps both directions built the same way.

This does **not** change the wake-ack. A node's very first signal after
power returns is still the raw ~10 µs current pulse of §13.1 step 2/§9.1,
sent before its UART peripheral's clock has even settled — that pulse
answers "did this node's power and oscillator come up at all," a question
that has to be answered before any byte-framed exchange is possible, and
adding a real upstream UART doesn't change that. What changes is everything
*after* settle: replies to PING/CALIBRATE/SET (§4) are now real UART
frames (§2's same byte shape), not a count of pulses.

Hardware realization (§3) is two small pieces: a current-sink stage on the
node, driven directly by its UART TX pin instead of by bit-banged software
timing; and, on the controller, routing the existing per-port comparator
output (§15.3) through the existing port-select decoder (§15.1) into the
Nano R4's real UART RX pin. Nothing above the UART peripheral on either end
needs to know this isn't a plain wire.

## 2. Frame format

Applies to the message a node receives in its token-mode slot (§13.1 step
3), after break, sync byte, wake, and the ~50 µs settle wait. The same byte
shape is used for the reply direction too (§3): TYPE (echoed) ‖ FRAME_CNT
(echoed) ‖ a command-specific PAYLOAD ‖ CRC8, sent back over the upstream
UART link instead of counted as pulses.

**Where the RX divider taps, for anyone wiring this:** the node's
120 kΩ/22 kΩ downstream divider (architecture §2) sits on the raw bus, in
parallel with the Schottky diode's input — *not* downstream of the diode,
on the hold-up-cap node. This isn't just to avoid loading the cap (though
it does: that load comes from the bus, which the controller's driver
sources easily, instead of from the cap's limited charge during a 0 V
bit, when the diode has it isolated from recharging anyway). It's
required for the divider to work at all: the diode/cap exists specifically
to smooth over the break and data-bit lows, so a tap behind it never sees
those transitions — a UART receiver fed from that node would be blind to
every byte sent. Two separate nodes, two separate jobs: raw-bus tap for
signal, post-diode tap for power.

```
byte 0       byte 1          bytes 2..N-2        byte N-1
+--------+   +------------+  +-----------------+  +--------+
|  TYPE  |   | FRAME_CNT  |  |     PAYLOAD     |  |  CRC8  |
+--------+   +------------+  +-----------------+  +--------+
```

- **TYPE** (1 byte): command opcode, §4.
- **FRAME_CNT** (1 byte): the controller's 20 ms frame counter, mod 256,
  incremented once per frame (not per node). This is the "frame counter"
  §5 already names as part of the header; formalized here as a single byte
  carried in every per-node message rather than a separate broadcast field,
  since token mode has no shared header all nodes see at once. A node uses
  it only to detect a skipped frame (§6) — it does not need to track its
  absolute value.
- **PAYLOAD**: fixed length per TYPE (table in §4). No length byte — token
  mode already has "almost no parsing" (§13.2) as a design goal, and a
  length field is redundant when TYPE determines it.
- **CRC8**: computed over TYPE‖FRAME_CNT‖PAYLOAD.

CRC: CRC-8/SMBUS — polynomial `x^8 + x^2 + x + 1` (0x07), init `0x00`, no
input/output reflection, no final XOR. Check value for the standard test
string `"123456789"` is `0xF4`. Chosen for implementation simplicity (fits
comfortably in either MCU candidate's flash with room to spare, and is a
single lookup table or a short bit loop) given how short these frames are —
at most ~7 bytes, so an 8-bit check is proportionate; this is not a channel
where long burst errors over a noisy multi-hop link are expected, since each
message crosses exactly one UART hop on a short PCB-to-PCB run.

A node that cannot compute a CRC8 match drops the message: muscles stay at
their pre-frame state for muscle-activation purposes is not an option here,
because §13.5 already says "no valid message, no pass" — a CRC failure
means the node treats the message as not having arrived at all: both
muscles off, pass switch left open, for that frame. See §6.

## 3. Upstream realization: current-sink TX, comparator RX

**Node side.** The node's UART TX pin drives a small current-sink stage
(one transistor, one resistor — the same part class the architecture doc
specced in §3 and removed once muscle current alone proved sufficient for
wake-ack, §9.1) instead of a voltage line; the node must never drive bus
voltage itself, since the controller's push-pull driver owns that. Polarity
is inverted from the naive reading: **idle (mark / "1") = no current, "0" =
a current pulse.** That keeps idle background current low — the same
property the architecture doc's current-sense back-channel already wants
("the only background current is the nodes' logic, a few mA total," §3) —
and it falls out of plain on-off keying for free once inverted this way:
the start bit (always 0) announces the byte with a pulse, the stop bit(s)
(1) go quiet again, with no special-casing needed in firmware.

**Controller side.** The per-port current shunt and comparator already
exist (§15.3) — a comparator's output is already a clean digital
logic-level signal by construction, so no new analog design is needed
there, only new wiring: route the currently-selected port's comparator
output through the same 74HC138 decoder that already does per-port
selection for the downstream direction (§15.1), into the Nano R4's real
UART RX pin (D12). One decoder, used symmetrically for both directions
instead of only the forward one.

**Duplex.** Stays half-duplex by schedule, not simultaneous — a node's
reply follows its message within the same slot, as token mode already
structures it (§13.1). The two physical quantities (voltage, current) are
independent enough that true simultaneous operation isn't ruled out in
principle, but sensing a 10–20 mA blip while the main driver is
simultaneously slewing the bus between limb voltage and 0 V risks
swamping the comparator in switching transients for no real benefit,
since nothing in this protocol needs a node to talk while being talked
to.

**What this retires:** the Tier 0 / Tier 1 split from the previous version
of this doc. There is one upstream channel, used uniformly for every reply
in §4 and for maintenance mode's CLI/firmware traffic (§8) — no more
provisional payload, no more open D12 question.

## 4. Command set

| TYPE | Name | Downstream payload | Reply payload (upstream UART frame, §3) |
|---|---|---|---|
| 0x01 | PING | none (0 bytes) | health byte + fault-flags byte + fw-version byte |
| 0x02 | CALIBRATE | 1 byte: target (0=A, 1=B, 2=both) | status byte (accepted / refused) + fault-flags byte — see §4.2 |
| 0x03 | SET | 2 bytes: activation level A (1B), activation level B (1B) | status byte (accepted / clamped / refused) |

Values 0x00 and 0xFF are deliberately unused (0x00 so an all-zero stuck line
can never be read as a valid TYPE; 0xFF reserved for a future broadcast-slot
type per §13.1 step 6, keeping it out of this per-node TYPE space). 0x04-0xFE
are reserved for firmware-update and future layer-1 commands.

**Status byte values, pinned here** (named only, until now — the G431
bring-up implementation needed real numbers and picked the obvious ones,
formalized here so later implementations match rather than inventing
their own): **0x00 = accepted**, always, on both CALIBRATE and SET.
CALIBRATE's other outcome is **0x01 = refused**. SET's three-way status
keeps "refused" at **0x02** rather than reusing CALIBRATE's 0x01, with
**0x01 = clamped** in between — accepted/clamped/refused is listed in
that order everywhere else in this doc, so the codes follow the same
order rather than introducing a different one. CALIBRATE has no
"clamped" outcome to reserve a slot for, so its 0x01 and SET's 0x01
mean different things on different commands; this is fine since a reply
is always read in the context of which command's slot it answers.

### 4.1 PING / status

Answers "is a definite answer about this node's state, found without
waiting for a tunable timeout." The three-way result the brief asks for
falls directly out of the existing token-mode mechanics, at no extra cost:

- **Not-here:** no wake-ack pulse appears in the bounded wake window (§13.1
  step 2, ~50 µs). This window is a fixed bus-layer time constant already
  budgeted into every frame, not an application-chosen timeout — the
  controller isn't guessing how long to wait, it's reading a window whose
  length token mode already fixes for every other reason.
- **Present / working:** wake-ack seen, PING delivered, a CRC-good reply
  frame (§3) comes back inside the reply window with health = OK.
- **Present / broken or faulty:** wake-ack seen (so something is
  electrically there and capable of powering up) but either no reply frame
  arrives, the reply fails CRC, or health ≠ OK. All three sub-cases are
  "broken/faulty" for body-side purposes; the fault-flags byte distinguishes
  them further whenever it's populated.

All three outcomes resolve inside the same fixed per-node slot time
(wake window + message + reply window) that §13.4 already accounts for —
PING adds no new timing budget, it just defines what "no answer" at each
stage means.

A node reports a fault health code in its PING reply if its own self-check
fails: failed app CRC at boot (running from bootloader, §9.3), a muscle
reading persistently out of expected resistance range, or a latched
overcurrent/short condition.

### 4.2 CALIBRATE

Re-probes one or both muscles outside the normal activation path — for
after rewiring on the bench, or after swapping a wire. Payload selects
muscle A, B, or both.

Important asymmetry: the *measurement* is not something the node reports
back. Muscle current is sensed at the controller's own per-port shunt
(§9.1, §15.3), not on the node. CALIBRATE's job is only to get the node to
emit a known, isolated probe pulse (the existing 10 µs idiom, §9.1) on the
requested muscle(s) at a moment the controller can attribute unambiguously
to that node and that muscle — which token mode already guarantees, since
only one node is powered and only one muscle pulses at a time. The
controller reads the resulting current/voltage itself and derives
resistance; CALIBRATE's reply only confirms the node accepted the command
and actually issued the pulse(s) — it never carries a resistance value
itself.

**Likely stale, not yet reconciled:** the paragraph above puts current
sensing on the controller. §4.3's rewrite (2026-11-12) confirms each
node now has its own closed loop with its own local current-sense
feedback (`sma_node`'s reference schematic, node A's 0.5Ω source-sense
resistor) — "self-calibrated" in that confirmation reads as the node
deriving its own resistance/calibration data locally, not the controller
deriving it from a controller-side shunt reading tied to one addressable
pulse. Whether CALIBRATE still exists as a body-issued command at all
under that model (vs. the node calibrating on its own, with CALIBRATE
reduced to "re-run it now" or removed entirely), and what its reply would
mean if so, isn't resolved here — flagged in §10's open items rather than
guessed at.

Naming note: this is unrelated to `Robot/storage/calib` (the body-side
persisted-value store for the existing shift-register board). Same English
word, different layer — this CALIBRATE is a wire command to a per-segment
node; `calib.c` is body-side CLI/storage. No code shares a name across the
two; flagging only so a future reader doesn't assume a connection.

### 4.3 SET

**Supersedes the previous version of this section**, which specified a
raw on-time (a pulse duration) per muscle. That assumed an open-loop node:
the body commands exact timing, the node just obeys it. Per the confirmed
control model (`sma_node/reference/analog_current_controller_v1_2026-10-28.md`,
"Control model confirmed: control loops are limb-resident," 2026-11-12,
user clarification), that's not how a node actually drives a muscle — each
channel is a real local closed loop (setpoint DAC → integrator error amp →
PWM comparator against a carrier → gate), continuously regulating toward
whatever target it's given for as long as it's given, with its own
current-sense feedback compensating for resistance/temperature drift in
real time. There is no body-commanded duration to formalize; the body
commands a *level*, and the node's own loop (and self-calibration data,
§4.2) takes care of everything downstream of that:

```
byte 0: activation level A (0-255, linear)
byte 1: activation level B (0-255, linear)
```

0 = no drive (the loop's target is zero, same fail-safe meaning "muscles
off" already has everywhere else in this spec); 255 = full activation.
Linear 0-255 rather than a direct 0-100 percent scale for the same reason
any other byte-wide duty/level field in embedded firmware is: it's the
natural width for "a level, no particular unit," wastes nothing, and a
controller that wants to think in percent just rounds (36% → 92) — no
special-casing needed on either end. "Self-calibrated" (the sma_node
note's term) means this byte is **not** a raw voltage or duty cycle
either: each node's own calibration data (resistance characterized by
`CALIBRATE`, §4.2) is what turns "92" into the right local setpoint for
*that* wire, so the same commanded level means roughly the same physical
effect across nodes/wires without the body needing to know each one's
actual resistance.

**What this retires:** the on-time tick count, the 15-bit field width, the
boost-request flag and FIRMWARE_NOTES.md's boost rules (apply extra drive
on a transition to high duty — an open-loop compensation for exactly the
resistance/temperature drift the real closed loop now handles in
hardware, so there's nothing left for a firmware-tracked boost heuristic
to do), and the 4.0 ms node-side pulse clamp (there's no commanded
duration to clamp). **Not retired, and worth a separate look (§10's open
items):** the capacitor-coupled gate's hardware timeout (architecture
§9.2) was sized as a backstop against a single stuck-on *pulse*; whether
that same number/mechanism still makes sense as a backstop against a
*continuously regulated* drive is an architecture-level question this
doc doesn't resolve.

"Clamped" keeps its meaning but gets a new cause: not a duration clamp,
but the node refusing to honor the *derived* setpoint a commanded level
would imply for this wire's actual calibration data, if that would push
past a safety ceiling (e.g. a low-resistance wire where "92" would mean
more current than this specific wire should see) — clamped to whatever
the safe setpoint is instead, same as before, reported rather than
swallowed. "Refused" is unchanged: a node that's latched a fault and
won't drive at all.

## 5. Addressing and per-shoulder discovery

A **shoulder** is one of the controller's physical limb ports (§15: up to
six on the NanoR4 controller board; the count is a property of whichever
controller board is in use, not of this protocol). Nodes on a shoulder are
daisy-chained in series behind that shoulder's pass FETs, exactly as in
§4/§13.

**Logical address** of a node = the pair `(shoulder, position)`, where
`position` is 1-based and assigned purely by discovery order — "the address
equals physical position" (§4) is kept exactly; nothing here invents a
separate address space. A node never needs to be told its own logical
address for token-mode traffic (PING/CALIBRATE/SET all go to "whoever is
listening right now," per §13.2's "almost no parsing"); the pair exists
for the *controller's* bookkeeping and for whatever consumes discovery
results (§7).

Discovery, run independently per shoulder, each shoulder's run entirely
unaffected by any other shoulder's result:

```
for each shoulder s (0 .. N_shoulders-1):
    position = 1
    loop:
        break; wait for wake-ack on s, within the bounded wake window
        if no wake-ack:
            if position == 1: shoulder s has no limb attached
            else: shoulder s has (position - 1) nodes
            stop probing shoulder s                     # segments are in
                                                          # series: nothing
                                                          # downstream could
                                                          # answer either
            continue to next shoulder
        send PING to the node that just woke
        record (s, position) -> PING result, fault-flags, and fw-version
            (all from the one reply frame, §3)
        position += 1
        # node's pass switch closes on its own once its slot ends (§13.1
        # step 4) — no explicit CLOSE_PASS command in token mode
```

A node answering PING with a fault (broken/faulty, §4.1) still counts as
present for the purposes of continuing to probe that shoulder — only the
*absence* of a wake-ack stops the chain, because that is the only outcome
that means "nothing physically there to relay the bus onward." A faulty-but-
present node still closes its pass switch at the end of its slot and powers
the next segment, so the chain is intact even though that segment is
reported unhealthy. (Whether the body's gait/control layer then chooses to
drive around a known-faulty segment is downstream of this protocol and out
of scope here, same as the sparse-muscle-set gait adaptation named as future
work.)

This is the same procedure §15.2 already describes in prose ("each wake
acknowledgment counts one segment, until a pass gets no answer"); this
section just gives it the PING command to run at each position instead of a
bare wake-ack, so discovery also collects health/fault data per node rather
than only a count.

## 6. Fail-safe counters

Two distinct, independently-triggered rules — formalizing without
replacing either source:

- **Per-frame (§13.5, unchanged):** if a node's message doesn't arrive
  within ~1 ms of waking, or fails CRC8, that node's muscles go off and its
  pass switch stays open *for that frame only*. The next frame's break
  resets every node, so this is self-healing within one 20 ms cycle and
  needs no counter.
- **Sustained (FIRMWARE_NOTES.md §6, "~3 frames"):** a node keeps a
  `bad_frame_count`, incremented each frame it hits the per-frame condition
  above (no valid/CRC-good message, using FRAME_CNT to also catch a frame it
  was silently skipped for — e.g. its shoulder's chain broke upstream of it
  that frame), reset to 0 on any good frame. At `bad_frame_count == 3`, the
  node additionally clears any CALIBRATE-in-progress state (the boost
  state this used to also clear no longer exists, §4.3), as a conservative
  backstop on top of the per-frame
  muscle-off, on the theory that three consecutive misses looks more like a
  dead link than one noisy frame. This is a strictly stronger condition than
  the per-frame rule (it can only ever trigger after three single-frame
  failures), so the two rules don't conflict.

### VIN-loss detection and listen mode

A third, independent fail-safe, new here: a node detecting loss of its own
incoming bus supply (VIN, downstream of its Schottky diode/hold-up cap,
§2). Unlike the two rules above, this isn't about a missed or bad
*message* — architecture §2 already establishes that the bus sits at
limb voltage ("idle/1") continuously except for the frame-start break and
the brief
0 V data bits within the quiet window, both far shorter than the hold-up
cap is sized to ride through. So a sustained VIN loss — long enough that
it isn't just another data bit — means something genuinely broke: a wire
or connector fault, a short pulling the bus down, or (under the
pass-switch fault-isolation design, §9) an upstream node's pass switch
opening. It is not a routine per-frame event the way the per-frame rule's
"no message this frame" can be.

**Supersedes the previous paragraph here** (which said to watch the
hold-up-cap node specifically, to dodge false-tripping on ordinary
traffic lows): the terminology section above makes that unnecessary. The
detector only needs to be **armed while the node is in muscle mode**, and
muscle mode and comms mode never overlap for a given node — no break, no
0 V data bit, no SET/CALIBRATE/PING traffic of any kind reaches a node
while it's in muscle mode, by construction. So a detector armed only then
can watch the same raw bus-voltage node the RX divider already taps; it
never sees a legitimate protocol low to false-trigger on, because none
occur while it's armed. The only thing that can pull that line down while
armed is a real fault. This also answers "how immediate" cleanly: the
detector fires on the edge itself, not after any cap-discharge delay, so
it genuinely is the instant-of-fault response the original ask wanted —
and firing sooner preserves more of the hold-up cap's remaining charge,
not less.

**Detection is edge-triggered and one-shot** ("one and done"): it isn't a
continuously-sampled level, it's a single latching transition — the same
latched()/rearm() shape already used for other hardware fail-safes here,
just newly gated by an arm/disarm tied to muscle-mode entry/exit rather
than always-on.

**Still hardware-only (a comparator, not a firmware-polled ADC reading)**,
for the same reason the capacitor-coupled gate timeout (§4.3, architecture
§9.2) is hardware-only: at the moment this fires, the MCU's own 3.3 V
logic rail may be sagging too, so firmware cannot be trusted to still be
running fast enough, or at all, to react in time. The comparator output
should cut muscle gate drive immediately and directly (e.g. into the PWM
timer's break input) — a sibling hardware backstop to the capacitor-coupled
gate timeout, not a replacement for it; both are independent, firmware-free
safety paths that happen to share the same "kill the gate drive" target.

Once logic power is sufficient for firmware to run again, VIN-loss is
treated as a hard reset of the node's drive state — **"listen mode"**:
the node discards whatever activation level it last held (its closed
loop's target drops to zero), clears any CALIBRATE-in-progress state (the
same clear-list as this section's existing `bad_frame_count == 3`
backstop, minus the boost state that no longer exists, §4.3 — the end
state is the same, a node that can't trust what it was told before), and
does **not**
resume driving on its own once VIN returns. It waits for a fresh command:
both SET and **CALIBRATE** are refused (the existing "refused" status
each already has) until the hardware confirms VIN is genuinely back —
CALIBRATE still issues a probe pulse, so it's a drive operation for this
rule's purposes exactly like SET, with no exception.
This is what makes the event useful as a sync point: a node coming back
from VIN-loss is, for drive purposes, equivalent to a freshly-discovered
node, regardless of what mode (token, bus, maintenance, or any future
mode layered on top) was active when power was lost — the contract is the
same in all of them, so a future mode inherits it for free instead of
needing its own power-loss story.

A VIN-loss event sets a new fault-flag bit in PING's existing
fault-flags byte (§4.1) — genuinely diagnostic (it points at a wiring or
connector fault, not a dropped frame), unlike the per-frame/sustained
counters above. **The bit clears only once it has been carried in a
successful PING reply** — not on the next successful SET or any other
message. SET is what the controller sends almost every frame, so clearing
on SET would make the bit nearly invisible; clearing on PING instead
guarantees the controller's next discovery/health pass actually observes
it at least once before it disappears. Exact threshold/debounce values
and the bit's position are bench-bringup work, not fixed here.

## 7. Handoff to the topology/parameter-file layer

Discovery (§5) produces, per shoulder, an ordered list of records:

```
{ shoulder, position, ping_result (present_working | present_faulty | not_here),
  fault_flags, fw_version }
```

terminated by the first `not_here` on that shoulder. This is the whole
output this protocol produces. Where that list is compared against, merged
into, or used to pre-seed a declared topology/parameter file (the
`Robot/storage/calib`-via-`fs_run`-style mechanism discussed as the likely
vehicle) — including file format, how a sparse/partial result maps onto
`robot_model.h`'s fixed presets, or how a pre-seeded file lets the body skip
live discovery — is explicitly not designed here. That's the next layer's
job; this protocol only needs to hand it a clean, position-addressed list.

## 8. Maintenance mode (Layer 3 bus-mode feature)

Covers two capabilities raised as extensions beyond the original brief:
remote firmware update without ever storing a full image on the body, and
an interactive CLI session with one node's own firmware, both reached from
a host through the body. Both turn out to be the same mechanism — an
addressed, open-ended byte-stream session with exactly one node — so they
share one definition here instead of being two separate modes.

### 8.1 Why this can't be a token-mode command

PING/CALIBRATE/SET all complete within one node's fixed, bounded slot in a
20 ms frame (§13.4) — that boundedness is what makes the per-frame fail-safe
(§6) and the capacitor-coupled gate timeout (§9.2) sufficient for safety. A
firmware stream or an interactive CLI exchange is open-ended: it can run for
seconds, is paced by a human's typing or a host's upload rate, and has no
natural per-frame boundary. Forcing it into a token-mode slot means either
blocking the whole chain behind one node indefinitely, or inventing a second
timing discipline inside what's supposed to be a single fixed-latency slot.
Neither is worth it when the architecture doc already has a mode shaped for
exactly this kind of traffic — bus mode (§14.3) — and already reserves a
"Layer 3: Bus features" slot in its own layering table (§14) for "further
features as they are needed." Maintenance mode is that layer-3 feature, not
a fourth mode alongside token/bus/muscle-activation.

Concretely, a shoulder must already be running bus mode, not token mode,
before a maintenance session can open on it:

- **Continuous power** (pass switches held closed in bus mode) removes the
  hold-up-capacitor concern entirely. Token mode's per-node C1 only has to
  survive one frame's worth of starvation (≤17 ms, §13.3); an interactive
  session can run far longer than that, but a node held open under
  continuous-power bus mode has no starvation to survive in the first place.
- **Addressed messages** (§14.3) mean a session opened with one node is
  invisible to its siblings on the same shoulder — they see the traffic on
  the shared wire but drop it as not theirs, same as any other bus-mode
  message. Other nodes on that shoulder can keep receiving ordinary
  addressed SET commands and keep actuating normally while one neighbor is
  mid-session, since bus mode already allows overlapping muscle activation
  (§14.4) — a maintenance session on node K doesn't have to mean the rest of
  the limb goes idle.

The cost is scoped, not new: putting a shoulder into bus mode at all already
gives up token mode's structural guarantees (bounded peak bus current,
built-in fail-safe behavior, "almost no parsing") for as long as it stays
there — that tradeoff is accepted in §13.6's own comparison, not introduced
here. Maintenance mode just gives a concrete reason to pay it, scoped to one
shoulder for as long as a session is open on it.

### 8.2 Entry, addressing, and safety while a session is open

- A maintenance session targets exactly one logical address (§5's
  `(shoulder, position)` pair, as assigned during that shoulder's bus-mode
  enumeration) — never a broadcast, except the firmware-update broadcast
  variant in §8.4.
- `MAINT_OPEN(address)`: the controller's request to open a session. The
  targeted node ACKs and, on entry, forces both of its own muscles off and
  holds them off for the session's duration — a node never runs SET
  commands and a maintenance session at the same time. This is the one hard
  rule the rest of §8 leans on: the project's own cooperative-multitasking
  model (CLAUDE.md) means a long-running maintenance command can starve
  other tasks on that node if it doesn't yield promptly, and a muscle PWM
  loop is not something to find out was starved after the fact. Parking the
  muscles for the session removes the failure mode instead of trying to
  bound it.
- `MAINT_CLOSE(address)`: ends the session; the node un-parks and resumes
  normal bus-mode SET handling.
- **Idle timeout:** if no maintenance traffic (§8.3 or §8.4) addressed to a
  node arrives for some bounded interval — long enough for a human to pause
  mid-session, short enough that a dropped host connection doesn't leave a
  node parked indefinitely — the node closes the session itself, as if it
  had received `MAINT_CLOSE`, and resumes normal operation. This is
  maintenance mode's own fail-safe, separate from §6's per-frame counters,
  because maintenance mode doesn't run on a 20 ms cadence at all. The exact
  interval is unpicked — see §10.

### 8.3 CLI tunneling

`MAINT_CLI_OPEN(address)` / `MAINT_CLI_DATA(address, len, bytes)` /
`MAINT_CLI_CLOSE(address)`. `MAINT_CLI_DATA` carries raw bytes in either
direction — host keystrokes downstream, the node's own CLI output upstream
— with no interpretation by the body at all. The body does not run its own
command dispatch on this traffic; it is a pure relay between whichever
transport the host is already using (console, telnet — the project's
existing CLI-transport abstraction, which the recent "cli transports: only
the active transport drains emitq" work already generalizes) and the
addressed frames on the limb bus. From the host's side this should look
like picking a new transport target ("node `(shoulder, position)`'s CLI")
exactly as telnet or the console already are transport choices; the body
never parses the bytes, so whatever TimbreOS/CLI build runs on that node is
fully in charge of its own command set, independent of whatever the body's
own CLI supports.

This is what makes the body-hosted OS and a node-hosted OS genuinely
separate systems joined by a dumb pipe, rather than the body needing to know
anything about node firmware internals. It's also why CLI tunneling and
firmware update are defined as the same mechanism (§8's opening paragraph):
both are "stop running SET traffic on this node, open an addressed byte pipe
to it, run it until done or idle-timeout." A future third use of the same
mechanism — streaming telemetry logs off a node, say — would slot in the
same way, without a fourth mode.

### 8.4 Firmware update, as pass-through

The body should not store node firmware images (per the earlier discussion:
pass-through scales with image size and needs no image-versioning
subsystem on the body, at the cost of needing a host attached to push an
update — acceptable, since nothing here claims a human could or should
trigger a reflash with no host present at all). §14.2 already streams an
image to one token-held node without needing an address; this formalizes
the same idea as explicit, chunked, addressed maintenance-mode messages,
and keeps the body a relay rather than a store:

- `MAINT_FW_BEGIN(address, module_type, fw_version, total_size, whole_image_crc32)`
  — the node checks `module_type` against its own compiled-in type and
  refuses (session stays closed) if it doesn't match. Defined once here
  rather than twice because the broadcast variant below needs the same
  check.
- `MAINT_FW_CHUNK(address, seq, data[≤N bytes], crc16)` — one flash-page-
  sized chunk, written as it arrives; the node ACKs or NAKs each chunk by
  chunk (as built: by its `offset`, which every ACK echoes -- see §8.5) so
  the controller (really: the host, with the body relaying) can retry just
  that chunk rather than the whole image. The body never assembles or
  caches the image; how many chunks may be outstanding is the *node's*
  call, advertised to the sender (§8.5), not a fixed one-at-a-time rule.
- `MAINT_FW_END(address)` — triggers the whole-image CRC32 check against
  `whole_image_crc32`. On success the node records a pending-commit marker
  and reboots; a minimal self-check/copy-down stub (never a full
  persistent bootloader — see `SMA_Limb_Bus_Firmware_Update.md`, which
  supersedes §9.3/§14.2's bootloader-stays-in-control model) does the
  actual flash copy and re-validates before starting the new application.
  No new rule here beyond that pointer; this just names the message that
  triggers it.
- **Broadcast variant** (§14.4's "broadcast download", formalized): the same
  three messages sent to a broadcast address instead of one node's address.
  Every node compares the `module_type`/`fw_version` in `MAINT_FW_BEGIN`
  against its own and only a matching node continues to engage with the
  `CHUNK`/`END` traffic that follows; a non-matching node ignores the rest
  of that session. A token pass afterward (an ordinary §4.1 PING, run as
  part of the next discovery/health pass) confirms each node's new version,
  same as §14.4 already describes.

  **Matching nodes do not ACK/NAK individual `CHUNK`s in broadcast mode**,
  unlike the addressed case above — every matching node replying to the
  same chunk at once would collide on the shared upstream link, which has
  no arbitration. The host sends chunks on a fixed cadence instead, with
  no in-session retry; a chunk a given node missed or failed CRC on just
  means that node's image ends up incomplete or its final CRC32 check
  fails, so it never sets its pending-commit marker and stays on its old
  firmware. This is exactly what the post-broadcast PING pass is for: it
  is the *only* per-node confirmation that exists for a broadcast session,
  not an optional extra. Any node whose reported `fw_version` didn't
  advance is a straggler — re-flash it individually (the addressed path
  above, which does have per-chunk retry) rather than retrying the
  broadcast, since broadcast has no way to retry for one node without
  resending to all of them.

Chunk integrity uses CRC-16 (CRC-16/CCITT-FALSE, poly 0x1021, init
0xFFFF), not the CRC8 of §2 — these payloads are far larger than a
muscle-activation frame, so a stronger per-chunk check than CRC8 earns its
keep, and 16 bits is transport-only (a bad chunk is retried via its `seq`
before it ever reaches image-level validation). Whole-image integrity —
the one check that actually decides whether a device boots or bricks —
uses **CRC32**, not CRC-16: the cost of a false "valid" on a multi-KB
image is total device loss, and 32 vs. 16 bits costs nothing meaningful
on either candidate MCU. See `SMA_Limb_Bus_Firmware_Update.md` for where
this CRC32 is actually checked (the app's own header, and the
pending-commit record the boot-check stub verifies before and after
copying).

### 8.5 Reliable transfer: receiver-paced window, offset-echo ACKs, repair

**Why this exists.** The first G431 transfer test (2026-11-03) streamed 16
KiB with no ack gating and failed: the node's flash programs at ~11
ms/KiB but the wire delivers 1 KiB in 10.4 ms at 1 Mbaud, the receive ring
(2 KiB, ~20 ms) was lapped, and one lost region of the stream spoiled the
frames behind it (762 bad frames, 8 of 16 acks, END timed out). The fix is
not a sender tuned to one board; it is a protocol in which the party that
knows its own limits states them, and every loss is recoverable cheaply.

**Principles.**

1. *The receiver states its limits; the sender never probes for them.* A
   node tells the sender how many chunks it can have outstanding and how
   fast it can sustain them. A node that says nothing gets stop-and-wait.
2. *Everything is addressed by offset and idempotent.* A chunk can be
   resent any number of times, in any order; the node ends up with the
   same bytes. No restart of the whole transfer is ever needed to recover
   a chunk.
3. *Loss is silence.* A frame that fails CRC16 is dropped without a reply,
   so the sender detects loss only by timeout. NAK is reserved for
   frames the node understood and refused (bad token, bad range, write
   failure).
4. *Backoff then ramp.* After a loss the sender drops to a window of 1 and
   doubles it each clean window until it is back at the advertised value.
5. *Broadcast stays ack-free* (§8.4) but its cadence comes from what each
   node advertised, and repair is addressed and targeted.

**ACK (`MAINT_FW_ACK`, 0x18), node → controller, replaces the 1-byte form.**
Always at least 9 bytes, little-endian:

    status(1) + session_token(4) + offset(4)

`session_token` echoes the token the request carried (0 for a refused
BEGIN); `offset` echoes the CHUNK's offset (0 for BEGIN/END). A successful
BEGIN ACK appends the node's limits, 14 bytes in all:

    window(1) + chunk_us(2) + chunk_max(2)

- `window` -- how many CHUNK frames the sender may have sent and not yet
  seen ACKed (≥ 1).
- `chunk_us` -- the shortest interval between the *starts* of consecutive
  full-size chunks the node sustains with no loss (flash-program time plus
  overhead, as measured on the node). 0xFFFF means "unknown, assume 65
  ms."
- `chunk_max` -- the largest CHUNK data size it accepts (1024 today).

Status codes (0 = ok, anything else = failed): 1 refused (BEGIN: module
type, size or erase), 2 no session / stale token / idled out, 3 offset or
length out of range, 4 write failed, 5 incomplete (END, chunks missing),
6 CRC mismatch (END, whole image), 7 commit record failed.

**`MAINT_FW_STATUS` (0x13) / `MAINT_FW_STATUS_REPLY` (0x19).** The request
has an empty payload and needs no session. The reply:

    state(1) + session_token(4) + window(1) + chunk_us(2) + chunk_max(2)
      + nchunks(2) + received_bitmap(ceil(nchunks/8))

`state` 0 = no session open (nchunks 0, no bitmap), 1 = session open.
Chunk *i* covers `[i*chunk_max, min((i+1)*chunk_max, total_size))`; bit
*i* (LSB-first within each byte) is set once that chunk has been written
completely. The bitmap is RAM-cheap (a 224 KiB slot is 28 bytes) and is
the node's own account of what it is missing.

**Node rules (normative).**

- A CHUNK write is idempotent; a retried chunk is harmless.
- END with any chunk missing replies status 5 *without* computing the
  CRC; END with a CRC mismatch replies status 6. **Neither closes the
  session** -- the session stays open (idle timer re-armed) so the sender
  can repair and send END again. Only a successful END, a new BEGIN, or the
  idle timeout ends it.
- *Frame assembly resynchronises.* When a frame fails its CRC (or declares
  an impossible length), the assembler discards **one byte**, not the
  frame, and rescans the bytes it has already buffered for the next
  valid frame. Without this, a single lost region swallows the good frames
  that follow it. Damaged regions are counted once, not once per rescan
  position.

**Sender algorithm (addressed).**

1. BEGIN → learn `window`, `chunk_us`, token.
2. Keep up to `w` chunks outstanding (`w` starts at the advertised
   `window`). Never hand the driver more frames than its TX queue holds.
3. An ACK marks its offset done. Duplicate or late ACKs are ignored.
4. *Fast resend.* The wire and the node are both in order, so an ACK for a
   chunk sent *after* an unacked one proves the earlier chunk (or its ACK)
   was lost: resend it at once instead of holding a window slot until the
   timeout. A lost ACK only costs one harmless duplicate write.
5. No progress for the chunk timeout (nothing later was acked to expose
   the loss, e.g. the last chunk) → resend from the lowest unacked chunk.
   After any loss, `w = 1`; double `w` after each clean window, up to the
   advertised value. Give up after several consecutive timeouts with no
   progress. A lost BEGIN, END or STATUS (request or reply) is resent a
   couple of times before giving up; all three are safe to repeat.
6. When every chunk is acked, send END. On status 5 or 6: send STATUS,
   adopt the node's bitmap as truth, resend only the holes, send END
   again; give up after a few rounds. (Status 6 with a complete bitmap
   cannot be repaired by resending -- programmed flash cannot be
   overwritten -- so it fails; only a fresh BEGIN helps.) An END whose ACK
   is lost leaves the sender unable to tell "committed" from "refused" once
   the node has reset; the post-update PING version check is what settles
   that, as in §8.4.

The reference implementation is `Robot/io/limb_bus/limb_bus_update_sender.c`
(board-agnostic; the board supplies a TX-complete event so it never
overruns a two-frame TX queue), exercised against the real receiver code
in `Robot/io/limb_bus/test/limb_bus_sim_test.c` -- a host simulation with a
modelled 1 Mbaud wire, the node's 2 KiB DMA ring and slow flash, and
injected loss.

**Broadcast (builds on §8.4).**

1. *Before:* addressed STATUS to each node; broadcast cadence =
   max(wire time per chunk, largest `chunk_us`).
2. Broadcast BEGIN, CHUNKs at that cadence with no ACKs, END.
3. *After:* addressed STATUS to each node. State 0, or a bitmap with
   holes, or a version that did not advance → that node is repaired
   individually: only its missing chunks are resent addressed (with its
   own ACKs and window), then END. A node that missed BEGIN gets a full
   addressed update. The broadcast is never repeated for one node.

Open (needs the addressing envelope of §14.3, so not built yet): in a
broadcast, every node must accept one session token. Today each node
chooses its own, so a broadcast BEGIN needs a controller-supplied session
id that nodes adopt. Nothing in §8.5's addressed flow depends on this.

## 9. Broadcast muscle-activation schedule (Layer 3 bus-mode feature)

**Stale as of 2026-11-12, not yet reworked:** everything below was
designed against SET's old on-time (pulse-duration) payload, before
§4.3's control-model revision. A SCHED_SET entry was an (off, on) tick
pair per muscle because "on" used to mean a fixed-duration pulse at
implicit full drive — under the confirmed closed-loop model, "on" has to
mean *hold this activation level*, which means each muscle's schedule
needs a level field alongside the two time fields, not just the pair
below. The staggering idea (preload schedules during a broadcast, execute
off a shared t=0) is unaffected and still the right mechanism; only the
per-muscle field layout needs redoing. Left as-is below rather than
guessed at a second time in one pass — rework this section together with
§4.3's level field once that settles, not before.

The architecture doc's own layering table names "overlapping muscle
activation" as a bus-mode capability (§14.4, already leaned on by §8.1 to
justify running a maintenance session on one node while its neighbors keep
actuating normally) without giving it byte-level framing. This section is
that framing — a second bus-mode feature alongside maintenance mode (§8),
built the same way: define a new command on top of bus mode's existing
addressed-message framing (§14.3) without redesigning that framing itself.

**Topology this leans on.** A shoulder (§5) is already its own isolated
chain, powered and addressed independently of every other shoulder — that
much is true today, on the bench NanoR4 controller, where every shoulder's
comparator is still time-multiplexed onto the single Nano R4 UART through
the §3 decoder. The production controller (sibling `sma_mcu_select` work)
instead gives each shoulder its own dedicated UART+ADC peripheral, which
changes nothing about this protocol — "whichever controller board is in
use" already covers it (§5) — but does mean a whole-robot broadcast is
simply every shoulder running its own comms-broadcast independently, with
the controller starting each shoulder's session close enough in wall-clock
time for a cross-shoulder staggering plan to hold. There is no single
shared bus domain spanning shoulders to design for; each shoulder's
schedule only has to be self-consistent against its own SCHED_EXECUTE
(below), run independently of every other shoulder's.

**The idea.** Bus mode's addressed SET today still means "drive now" —
nothing stops the controller sending it like that, but every node would
then start drawing current the instant its own message arrives, which is
exactly the staggering problem this section exists to avoid. Instead:
during one shoulder's comms-broadcast window, address one such command to
each node (each muscle), carrying not an immediate on-time but a **delay,
then** an on-time — "wait this long from t=0, then drive for this long."
Once every node on the shoulder has its own schedule loaded, the
controller sends one more broadcast frame, SCHED_EXECUTE (below); every
node's receipt of that one frame is its own t=0, and each then runs its
preloaded schedule independently from there, with no further bus traffic
needed until the next comms period. The controller gets whole-shoulder
(or, run shoulder-by-shoulder, whole-robot) current staggering it only
had to plan once, not babysit in flight.

**SCHED_SET.** Reuses §2's fixed-short frame shape (TYPE ‖ FRAME_CNT ‖
PAYLOAD ‖ CRC8) exactly, carved out of §4's 0x04-0xFE reserved range the
same way MAINT_FW_* claimed 0x10-0x1F (§10): **TYPE 0x20.** Unlike §4's
token-mode commands, position-in-slot no longer implies identity once a
shoulder is in bus mode, so this frame's payload opens with an explicit
address instead of relying on one:

```
byte 0:   ADDRESS — the node's position (§5) on this shoulder
byte 1-2: off-time A  (same 15-bit-tick + bit7 encoding as §4.3's on-time
                        fields; bit7 reserved, must be 0 — boost only
                        applies to driving)
byte 3-4: on-time A   (§4.3 encoding, including the boost-request bit)
byte 5-6: off-time B  (as off-time A)
byte 7-8: on-time B   (as on-time A)
```

Always both muscles together, matching SET's own convention (§4.3) rather
than CALIBRATE's per-muscle selector (§4.2) — one less field, and a
controller wanting only one muscle to move just sends on-time = 0 for the
other.

**SCHED_EXECUTE and the VIN-loss detector.** Earlier drafting of this
section called the shared t=0 "the ordinary comms→muscle edge" from the
Terminology section — a bare bus-voltage transition, no payload. That
turns out to be the wrong mechanism, caught during G431 bring-up: the
Terminology section's edge-watching is the same hardware path §6's
VIN-loss detector uses, and that detector is only ever asked to classify
edges seen *while already armed* (muscle mode) or to recognize one
specific edge as the expected end of muscle mode it's told in advance to
expect (`limb_vin_loss_expect_comms()`). A bare, unframed edge marking
the *start* of muscle mode is a third kind of edge that detector was never
built to see — it is reached only via `arm()`, which protocol §6 already
only calls synchronously, from firmware, right after a node accepts a
drive command (SET/CALIBRATE) in the ordinary comms-single flow. Making
muscle-mode entry an edge the hardware has to recognize *before* arming
would need a new, separate classification step for no real benefit.

So: **t=0 is SCHED_EXECUTE, an ordinary framed broadcast message, not a
bare edge.** TYPE 0x21 (next in the range this section claimed above),
§2's fixed-short frame shape, zero-byte payload, no address — every node
still listening on the shoulder receives and CRC-checks it exactly like
any other bus-mode traffic, because that is all it is: traffic, received
while still in comms mode, the VIN-loss detector correctly off the whole
time (§6, `disarm()`'s existing job during any comms period, broadcast
included). Only *after* a node has validated SCHED_EXECUTE does it do, in
firmware, exactly what it already does for an ordinary SET: call `arm()`
and start counting down its own stored schedule. No new primitive is
needed on the detector side — SCHED_EXECUTE is simply a second kind of
drive-command trigger alongside SET/CALIBRATE, one that a node acts on by
starting its own delay-then-drive timer instead of driving immediately.
The shared-t=0 property this whole section needs comes from every node
seeing the same frame at (as near as the wire allows) the same instant,
not from the detector hardware being involved at all before `arm()` is
called.

A node with nothing scheduled this cycle (no SCHED_SET addressed to it
since the last SCHED_EXECUTE, or one received with on-time = 0 for both
muscles) still receives and validates SCHED_EXECUTE like everyone else —
it just has nothing to arm for, so `arm()`/count-down is a no-op for it.
No "only wake if scheduled" filtering is needed; every node already has
to listen to every broadcast byte regardless (§8.1, "whole chain stays
connected"), same as firmware-update CHUNKs.

**Why a fixed two-field (off, on) pair per muscle is the whole design, not
a shorthand for something richer:** an off/on pair is the minimum needed to
say anything at all about *when* a node should drive, and it is also the
natural ceiling given this frame's fixed-length payload (§2's own "no
length byte" rule, unchanged here). Walking the degenerate cases confirms
nothing smaller or in-between is being left on the table:

- **Zero pulses** (no activity this cycle) doesn't need its own encoding —
  on-time = 0 already means "don't drive" today (§4.3), so it falls out of
  the two-field format for free.
- **One lone time value** is indistinguishable from zero: an off-time with
  no following on-time never drives anything either way, so it isn't a
  third distinct case — it's the same case as above, reached by a
  different route. (A future command could repurpose "exactly one time
  field present" to mean something unrelated to timing entirely, precisely
  because it has no timing meaning to lose; not needed now.)
- **A trailing third value** (off, on, off) is equally redundant — nothing
  the node does differs from the two-value case, since the node already
  returns to idle on its own once the on-time elapses (§4.3's clamp and
  the capacitor-coupled gate timeout both already guarantee drive ends on
  their own). A third field would just restate "then stay off," which is
  already the default.
- **A second (off, on) pair** — two separate pulses per muscle inside one
  schedule — is the first case that would actually do something new. Real
  future idea, not designed now: it needs its own TYPE (a fixed two-pulse
  SCHED_SET2, say, keeping with the no-length-byte rule rather than making
  this payload variable-length) and nothing in the current bring-up plan
  needs it yet.

**Reply.** SCHED_SET gets an ordinary per-message reply (accepted /
clamped / refused, as SET's §4.3) rather than suppressing it the way
§8.4's firmware-broadcast CHUNKs suppress ACKs. Those two cases look
similar — both ride on top of comms-broadcast — but differ in exactly the
property that matters: a firmware CHUNK is matched by every listening
node, so letting all of them reply at once collides on the shared
upstream link; a SCHED_SET is addressed to exactly one node, so only that
one node ever replies, same as any other addressed bus-mode message
(§8.1) — there is no collision to suppress. SCHED_EXECUTE gets no reply at
all, by contrast — it carries no address for anyone to reply *as*, so
every node that got one suppresses any reply unconditionally, the same
outcome as §8.4's CHUNKs but for a simpler reason (nothing to be addressed
back from, rather than an addressed collision being deliberately avoided).

## 10. Open items (tracked, not resolved here)

- **CALIBRATE's current-sensing-ownership text (§4.2) likely contradicts
  the confirmed closed-loop control model** and needs a real answer, not
  a guess: does CALIBRATE still exist as a body-issued command once each
  node self-calibrates locally, and if so what does its reply mean now
  that the controller isn't the one deriving resistance from a shunt
  reading? Flagged where it lives (§4.2), not resolved there.
- **SCHED_SET/SCHED_EXECUTE (§9) need reworking to carry an activation
  level per muscle, not just timing** — designed against SET's retired
  on-time payload; the staggering mechanism itself is still sound, only
  the per-muscle field layout is stale. See §9's own flag.
- **The capacitor-coupled gate hardware timeout (architecture §9.2) was
  sized as a single-pulse backstop; §4.3 retired the single pulse it was
  backstopping.** Whether that number/mechanism still makes sense against
  a continuously-regulated closed-loop drive is an architecture-level
  question, out of this doc's scope to resolve (per this doc's own
  "does not revisit the architecture doc" rule) but worth raising with
  whoever owns §9.2.
- **FIRMWARE_NOTES.md's boost rules (`sma_node`) are retired by §4.3** but
  that file lives in `sma_node`'s own tree, not edited here — flagged to
  that session rather than touched directly.
- **Upstream link is a schematic change, not yet laid out:** the node-side
  current-sink TX stage and the controller-side comparator→decoder→D12
  wiring (§3) are both real additions to hardware that hasn't been drawn
  yet. Flagged for whoever does `sma_node` and controller schematic
  capture.
- **Achievable upstream baud rate is unmeasured:** bounded by the
  comparator/current-path's real settling time on actual hardware, which
  nobody has characterized yet. HART's 1200 baud is a believable floor
  given the architecture doc's own PSI5/HART precedent (§3); the ceiling is
  unknown. Because this is now a UART peripheral's baud setting rather than
  bit-banged timing, tuning it later needs a different number, not a
  protocol change.
- **Break/wake/message timing constants** (50 µs settle, ~1 ms reply
  deadline, etc.) are carried over from the architecture doc's own "should
  be confirmed on real nodes" caveat (§15, open decisions) — this spec
  reuses those numbers but does not re-derive or validate them.
- **CRC8 choice** is this spec's own addition (the architecture doc never
  picked a width/polynomial); revisit only if real-world frame error rates
  on actual hardware turn out to need more than 8 bits of protection — no
  evidence either way yet.
- **Maintenance-mode byte-level framing — resolved for `MAINT_FW_*`,
  still open for the rest of §8:** `Robot/io/limb_bus/limb_bus.h` now
  defines the actual wire format for `MAINT_FW_BEGIN`/`CHUNK`/`END` (and
  the node's `MAINT_FW_ACK` reply): a second, variable-length frame shape
  — `TYPE(1) + LEN_LO(1) + LEN_HI(1) + payload(<=132 bytes) + CRC16_LO(1)
  + CRC16_HI(1)`, little-endian throughout — distinguished from §2–4's
  fixed short frames purely by `TYPE` (0x10-0x1F is reserved for this
  whole family). See that header's own comment for the exact payload
  layout of each type and the reasoning (why a second frame shape at all,
  why CRC16 is reused uniformly across BEGIN/CHUNK/END rather than only
  for CHUNK). Still **not** resolved: `MAINT_OPEN`/`MAINT_CLOSE`/
  `MAINT_CLI_*` have no byte-level framing yet (only `MAINT_FW_*` does),
  and none of this says how any `MAINT_*` frame nests inside bus mode's
  own addressed-message envelope (§14.3) — today's bench rig is a single
  direct-wired node with no addressing at all, same gap §0 of
  `SMA_Limb_Bus_Firmware_Update.md` already flags for token-mode
  chaining.
- **SCHED_SET's addressed envelope has the same gap as `MAINT_*`'s:** §9
  assumes it rides on bus mode's addressed-message framing (§14.3) without
  pinning down what that framing actually looks like on the wire, same
  open question as the bullet above — not resolved for either feature yet.
- **SCHED_SET's off/on tick width is unpicked, and is not assumed to be
  the same number as SET's fixed 1 µs tick** even though §9 reuses SET's
  bit layout — a schedule spanning many nodes (and, across shoulders, many
  limbs) may want a coarser tick than a single immediate on-time does.
  Bench-tuning item, same category as the baud rate and timing-constant
  bullets above.
- **Cross-shoulder broadcast skew is unmeasured, but probably not the
  dominant error source:** §9's whole-robot case depends on the controller
  starting every shoulder's comms-broadcast close enough together for the
  staggering plan to hold. Sibling `sma_mcu_select` work notes that the
  MCU candidates under consideration (TM4C123GH6PM, RA6) share one clock
  tree across all 6 UART peripherals, so starting all 6 transmits via
  back-to-back register writes or DMA should cost tens of ns to ~1 µs of
  skew — likely negligible against ms-scale on/off windows. Not measured
  against anything real yet, and depends on whichever MCU is actually
  picked, but this is a reasoned estimate, not a blind unknown.
- **Per-node SCHED_EXECUTE-to-`arm()` jitter is the more likely dominant
  unknown, and it's a per-node characterization question, not an
  MCU-selection one:** §9's t=0 is each node's own firmware validating
  SCHED_EXECUTE and calling `arm()`, not the raw wire edge itself —
  bounded by CRC check and dispatch time, same code path on every node,
  but not characterized on real hardware. Matters only for how tight a
  stagger plan can be; doesn't affect
  correctness.
- **Maintenance session idle-timeout value** (§8.2) is picked as "a few
  seconds" with no measurement behind it — needs real tuning once a session
  can actually be tried on hardware, against both human typing pauses and
  how long a dropped host connection should be tolerated.
- **Hosting TimbreOS + CLI on a node at all** is assumed plausible here on a
  rough size comparison to board-NanoR4's build (minus lwIP/HTTP, which a
  node has no use for) against either MCU candidate's flash/RAM — not
  checked against real linker-map numbers for a minimal kernel+CLI+printers
  build. Worth confirming before this section is relied on.

## 11. Bench bring-up

The final node MCU (STM32G431 or MSPM0G3507, per the sibling `sma_node` MCU
selection) doesn't need to be on hand to start validating this protocol.
Everything in §2–§7 — frame parsing, CRC, command dispatch, discovery —
only needs a UART peripheral and some GPIO, so any STM32 dev board with a
spare UART can stand in for the node side for firmware-level testing. This
substitution is purely a bench convenience; it doesn't reopen or depend on
the MCU decision made for the real `sma_node` board, since nothing tested
this way exercises the current-mode analog control peripherals that
decision was actually about.

What a substitute board can't skip is the analog front end in §3 — the
current-sink TX stage (node side) and the shunt-plus-comparator RX stage
(controller side) are circuits, not firmware, and have to exist on a
breadboard regardless of which MCU drives them. The controller side of that
is mostly already real: the NanoR4 is the actual target controller board,
so its own per-port shunt/comparator (§15.3) and port-select decoder
(§15.1) are the right thing to bring up directly rather than substitute.
The node side's current-sink stage is the smaller, cheaper piece to
breadboard fresh alongside whichever STM32 substitute is used for this
first pass.

## 12. Future extension (not needed now): multi-level signalling

Idea, not a plan — flagged for later, not something the current bring-up
work should chase. §1/§3 use binary OOK on the upstream current link: one
comparator, one threshold, one bit per symbol. The same current-sense path
could instead carry multiple discrete current levels per symbol — e.g. two
comparators at two thresholds classify the pulse into one of four levels,
carrying 2 bits per symbol instead of 1, roughly doubling the effective
upstream bitrate without changing the symbol rate. This is the same idea as
PAM-4 line coding used in high-speed SerDes links.

Cost of going this route, which is why it's deferred rather than designed
now:

- The node's current-sink stage would need to source several distinct,
  well-controlled current levels (e.g. a small resistor-selectable sink
  bank or a crude DAC) instead of just on/off — materially more analog
  complexity than §3's one-transistor-one-resistor sink.
- Each extra level eats into noise margin: four levels packed into the same
  current range the bench work is already characterizing (§11's voltage
  sweep) leaves thinner margin per level than today's single on/off
  threshold, right as that same bring-up work is finding how much margin
  the link actually has across the voltage range. Multi-level signalling
  should not be attempted before that margin is well understood at the
  simpler binary encoding.
- The controller side needs one comparator (or an ADC read) per added
  level, so the "existing comparator" gap §11 already identified compounds
  instead of being a one-time fix.

Worth a second look once the binary link is solid and higher upstream
bitrate is actually a bottleneck — not before.
