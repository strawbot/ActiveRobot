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

---

## 1. Relationship to the current open hardware decision

The architecture doc leaves open "what feeds the limb UART's receive pin
(D12), since node replies are read as current today" (§15, open decisions).
In other words: the controller→node (downstream) UART link is settled
hardware; a byte-serial node→controller (upstream) UART link is **not**
settled — today the only confirmed upstream channel is the current-sense
back-channel (§3, §9.1), read as pulses on the controller's own shunt, and
the explicit "answer yes/no with one or two probe pulses" idiom already used
for firmware-version check in §14.1 step 4.

This spec is written to work fully on that confirmed channel alone (Tier 0
below). It also defines a richer reply payload (Tier 1) for if/when a true
upstream byte channel is resolved (the dedicated current-sink reply slot of
§3, or whatever D12 ends up wired to). Tier 1 is explicitly provisional until
that hardware decision lands — treat it as a format reservation, not a
claim that it works today.

## 2. Downstream frame format

Applies to the message a node receives in its token-mode slot (§13.1 step
3), after break, sync byte, wake, and the ~50 µs settle wait.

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

## 3. Upstream (node → controller) encoding

### Tier 0 — current-pulse vocabulary (always available)

Reuses the existing probe-pulse idiom (§9.1, §14.1) rather than inventing a
new channel. A node replies by driving zero, one, or two short (~10 µs)
current pulses on muscle A within its reply window (the same bounded window
already budgeted into the ~0.23 ms per-node overhead of §13.4):

| Pulses seen | Meaning |
|---|---|
| 0 (within the reply window, after a wake-ack was seen) | fault: node woke but produced no response to the command |
| 1 | ACK / healthy |
| 2, spaced ~200 µs apart | NAK / node reports a fault condition of its own (e.g. failed app CRC, running from bootloader, or a muscle it just probed read outside expected range) |

This is exactly the vocabulary §14.1 step 4 already uses for the firmware
version check ("yes or no with one or two probe pulses"); this spec just
names it and reuses it for every command, not only that one case.

### Tier 1 — byte-serial reply (provisional, pending the D12 decision)

If a true upstream byte channel exists, a node may follow its Tier 0 pulse
reply with a byte-serial reply frame, same shape as §2 (TYPE echoed,
FRAME_CNT echoed, a TYPE-specific payload, CRC8). §4 gives the Tier 1
payload for each command where one is useful. Until the upstream channel is
resolved, assume Tier 1 is absent and design body-side logic against Tier 0
alone.

## 4. Command set

| TYPE | Name | Downstream payload | Tier-0 reply | Tier-1 reply payload (provisional) |
|---|---|---|---|---|
| 0x01 | PING | none (0 bytes) | 1 pulse (OK) / 2 pulses (fault) / none (unresponsive) | health byte + fault-flags byte + fw-version byte |
| 0x02 | CALIBRATE | 1 byte: target (0=A, 1=B, 2=both) | 1 pulse (probe pulse issued) / 2 pulses (refused — e.g. already faulted) | n/a — see §4.2 |
| 0x03 | SET | 4 bytes: on-time A (2B), on-time B (2B) | 1 pulse (accepted) / 2 pulses (rejected, e.g. exceeds pulse ceiling before clamping) | n/a |

Values 0x00 and 0xFF are deliberately unused (0x00 so an all-zero stuck line
can never be read as a valid TYPE; 0xFF reserved for a future broadcast-slot
type per §13.1 step 6, keeping it out of this per-node TYPE space). 0x04-0xFE
are reserved for firmware-update and future layer-1 commands.

### 4.1 PING / status

Answers "is a definite answer about this node's state, found without
waiting for a tunable timeout." The three-way result the brief asks for
falls directly out of the existing token-mode mechanics, at no extra cost:

- **Not-here:** no wake-ack pulse appears in the bounded wake window (§13.1
  step 2, ~50 µs). This window is a fixed bus-layer time constant already
  budgeted into every frame, not an application-chosen timeout — the
  controller isn't guessing how long to wait, it's reading a window whose
  length token mode already fixes for every other reason.
- **Present / working:** wake-ack seen, PING delivered, Tier-0 ACK (1 pulse)
  returned inside the reply window (same fixed-length window, §3).
- **Present / broken or faulty:** wake-ack seen (so something is
  electrically there and capable of powering up) but either no pulse
  response at all, or a 2-pulse NAK. Both sub-cases are "broken/faulty" for
  body-side purposes; Tier 1's fault-flags byte (if available) distinguishes
  them further.

All three outcomes resolve inside the same fixed per-node slot time
(wake window + message + reply window) that §13.4 already accounts for —
PING adds no new timing budget, it just defines what "no answer" at each
stage means.

A node answers NAK (2 pulses) to PING if its own self-check fails: failed
app CRC at boot (running from bootloader, §9.3), a muscle reading persistently
out of expected resistance range, or a latched overcurrent/short condition.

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
resistance; CALIBRATE's Tier-0 reply (1 pulse / 2 pulses) only confirms the
node accepted the command and actually issued the pulse(s).

Naming note: this is unrelated to `Robot/storage/calib` (the body-side
persisted-value store for the existing shift-register board). Same English
word, different layer — this CALIBRATE is a wire command to a per-segment
node; `calib.c` is body-side CLI/storage. No code shares a name across the
two; flagging only so a future reader doesn't assume a connection.

### 4.3 SET

The token-mode muscle-activation message of §13.1/13.4, formalized:

```
byte 0: on-time A, low byte
byte 1: on-time A, high byte (bit 7 = boost-request flag; bits 0-6 = high 7 bits of a 15-bit tick count)
byte 2: on-time B, low byte
byte 3: on-time B, high byte (bit 7 = boost-request flag; bits 0-6 = high 7 bits)
```

On-time is in 1 µs ticks (§6), 15 bits, giving a 0–32.767 ms range before any
clamp — deliberately wider than the enforced ceiling so the field never
needs re-widening later. The boost flag asks the node to treat this pulse as
a boost pulse under FIRMWARE_NOTES.md's boost rules (apply only on a
transition to high duty, cap consecutive boosted frames) rather than the
controller having to track boost state itself; the node still owns
enforcing the cap.

Node-side clamp, unconditional and independent of what's commanded: **never
exceed 4.0 ms** (FIRMWARE_NOTES.md, "pulse ceiling"), itself backstopped by
the capacitor-coupled gate's hardware timeout (~4–6.5 ms, architecture §9.2)
so a corrupted command still can't cook a wire even if both the CRC and the
firmware clamp somehow failed. A commanded on-time above 4.0 ms is clamped,
not rejected — SET's 2-pulse NAK reply is for cases the node refuses
outright (e.g. it's latched a fault and won't drive the muscle at all), not
for ordinary clamping, which happens silently every frame if ever
commanded.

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
        record (s, position) -> PING result (§4.1) and, if Tier 1 is
            available, its fault-flags/fw-version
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
  node additionally clears any latched boost state and any CALIBRATE-in-
  progress state, as a conservative backstop on top of the per-frame
  muscle-off, on the theory that three consecutive misses looks more like a
  dead link than one noisy frame. This is a strictly stronger condition than
  the per-frame rule (it can only ever trigger after three single-frame
  failures), so the two rules don't conflict.

## 7. Handoff to the topology/parameter-file layer

Discovery (§5) produces, per shoulder, an ordered list of records:

```
{ shoulder, position, ping_result (present_working | present_faulty | not_here),
  fault_flags (Tier 1, if available), fw_version (Tier 1, if available) }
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
  interval is unpicked — see §9.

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

- `MAINT_FW_BEGIN(address, module_type, fw_version, total_size, whole_image_crc16)`
  — the node checks `module_type` against its own compiled-in type and
  refuses (session stays closed) if it doesn't match. Defined once here
  rather than twice because the broadcast variant below needs the same
  check.
- `MAINT_FW_CHUNK(address, seq, data[≤N bytes], crc16)` — one flash-page-
  sized chunk, written as it arrives; the node ACKs or NAKs each chunk by
  `seq` so the controller (really: the host, with the body relaying) can
  retry just that chunk rather than the whole image. The body holds at most
  one chunk in flight at a time — it never assembles or caches the image.
- `MAINT_FW_END(address)` — triggers the whole-image CRC check and reboot
  into the new application that §9.3/§14.2 already specify (the bootloader
  stays in control until that check passes). No new rule here; this just
  names the message that triggers behavior already designed.
- **Broadcast variant** (§14.4's "broadcast download", formalized): the same
  three messages sent to a broadcast address instead of one node's address.
  Every node compares the `module_type`/`fw_version` in `MAINT_FW_BEGIN`
  against its own and only a matching node continues to engage with the
  `CHUNK`/`END` traffic that follows; a non-matching node ignores the rest
  of that session. A token pass afterward (an ordinary §4.1 PING, run as
  part of the next discovery/health pass) confirms each node's new version,
  same as §14.4 already describes.

Chunk and whole-image integrity use CRC-16, not the CRC8 of §2: these
payloads are far larger than a muscle-activation frame, and a corrupted
firmware image is a much worse outcome than a dropped muscle pulse (which
just gets corrected next frame — §13.2's "faults are short-lived" does not
apply to a bricked node). CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) is a
reasonable, equally simple choice; no evidence either way yet that a
stronger check is warranted, same caveat §9 carries for CRC8.

## 9. Open items (tracked, not resolved here)

- **Tier 1's physical channel** (§1, §3): whether/how D12 ends up wired for
  a real upstream byte stream. Until resolved, build and test against Tier
  0 only.
- **Break/wake/message timing constants** (50 µs settle, ~1 ms reply
  deadline, etc.) are carried over from the architecture doc's own "should
  be confirmed on real nodes" caveat (§15, open decisions) — this spec
  reuses those numbers but does not re-derive or validate them.
- **CRC8 choice** is this spec's own addition (the architecture doc never
  picked a width/polynomial); revisit only if real-world frame error rates
  on actual hardware turn out to need more than 8 bits of protection — no
  evidence either way yet.
- **Maintenance-mode byte-level framing** (§8) is intentionally specified
  only at the message level here (`MAINT_*` names and arguments), unlike
  §2–4's exact byte layouts. The actual opcode values, a length field (now
  genuinely needed, unlike token mode's fixed-length frames), and how
  `MAINT_*` messages nest inside bus mode's own addressed-message envelope
  (§14.3) are a small, mostly mechanical follow-up once this shape is
  agreed, not done here.
- **Maintenance session idle-timeout value** (§8.2) is picked as "a few
  seconds" with no measurement behind it — needs real tuning once a session
  can actually be tried on hardware, against both human typing pauses and
  how long a dropped host connection should be tolerated.
- **Hosting TimbreOS + CLI on a node at all** is assumed plausible here on a
  rough size comparison to board-NanoR4's build (minus lwIP/HTTP, which a
  node has no use for) against either MCU candidate's flash/RAM — not
  checked against real linker-map numbers for a minimal kernel+CLI+printers
  build. Worth confirming before this section is relied on.
