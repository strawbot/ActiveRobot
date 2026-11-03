# SMA limb bus — node firmware update, without a separate bootloader

Design doc, not yet implemented. Companion to `SMA_Limb_Bus_Protocol.md`
(§8.4, "Firmware update, as pass-through") and a deliberate revision of
`SMA_Limb_Bus_Architecture.pdf` §9.3/§14's bootloader design — see §0
below for why, and what of that original design still holds.

Scope: this is about **node** firmware (the limb app, currently
prototyped on `board-Nucleo446` per the 2026-11-02 bring-up update, bound
for the real `sma_node` MCU). The controller (NanoR4) already has its own
update path — the Arduino Nano R4's factory DFU bootloader, which
`board-NanoR4/memory_regions_custom.ld` already works around (user code at
0x4000+, first 16 KB reserved). Nothing here touches that.

## 0. Why this departs from the architecture doc's bootloader

`SMA_Limb_Bus_Architecture.pdf` §9.3/§14 specifies a **permanent,
feature-rich bootloader**: write-protected flash that owns all of
"Layer 0" — break/wake/ack, pass-switch control, discovery, enumeration
— *and* firmware update, with the application only ever handling layers
1-3. That design was sized for the original 8-pin-MCU node candidates
(ATtiny202-class, CH32V003-class per §8) that `sma_node`'s architecture
once assumed, where carving out a persistent bootloader even on an 8-16 KB
part was the whole point: it guarantees token-mode core behavior survives
a bad application flash.

The project has since moved the node bring-up onto a full TimbreOS port
(`board-Nucleo446`, per the 2026-11-02 bring-up session) rather than a
bespoke tiny-MCU bootloader+app split. On that platform:

- Layer 0's actual duties (discovery, enumeration, pass-switch control)
  don't exist in firmware yet at all — token/bus-mode framing is still
  unbuilt (`SMA_Limb_Bus_Protocol.md` only has single-node PING/
  CALIBRATE/SET working so far). There is no running Layer-0 behavior for
  a bootloader to "own" today.
- A full persistent bootloader duplicating TEA-scheduler-level protocol
  handling, separate from and parallel to the application's own, is a
  second copy of real logic to maintain — exactly the kind of weight the
  user wants to avoid ("we should avoid a separate boot loader").

**What's kept from §9.3's design, because it's still the right call:**
the core safety property — *flash cannot be left in a state where power-up
runs nothing valid* — and the rule that whatever runs first must be able
to avoid cutting off everything downstream of it on the chain. What's
dropped: making that first-run code a full, persistent, feature-complete
bootloader. In its place: a minimal, few-hundred-line **self-check +
copy-down stub** that does exactly one job (validate, copy if needed, then
jump into the real application) and otherwise gets out of the way. It is
still permanent, write-protected flash that the application can never
touch — same as §9.3's bootloader in that respect — just far smaller and
with no protocol logic of its own.

**Flagged, not resolved here:** once token-mode chaining (pass-FET
control, the chain-of-trust in §13 of the architecture doc) is actually
implemented, a node sitting at the stub with no valid application present
will not be able to take its turn and pass the token on, which per §9.3
"cuts off everything downstream." Today there is no chain to cut off
(bench bring-up is a single node, direct-wired). This has to be revisited
before token mode ships — see §7 below.

## 1. Flash layout

Four regions, in ascending address order. Region *sizes* are board-
specific (erase-granularity differs — STM32F4 sectors are non-uniform
16/16/16/16/64/128/128/128 KB; STM32G4, the likely real `sma_node` part,
uses uniform 2 KB pages, which make an even split trivial). The *shape*
is the same everywhere:

| Region | Contents | Who writes it | Erased by an update? |
|---|---|---|---|
| `BOOT_CHECK` | Vector table + the self-check/copy-down stub | Never, after initial programming | Never |
| `UPDATE_META` | One fixed-size pending-commit record | App (write), stub (clear) | Only its own small record |
| `APP_LOWER` | The active, currently-running application | Stub, copying from `APP_UPPER` | On every applied update |
| `APP_UPPER` | Staging: the incoming image, chunk by chunk | App's update receiver | On every new update attempt |

`APP_LOWER` and `APP_UPPER` are the same size — call it `APP_SLOT_SIZE`.
The real app must fit in `APP_SLOT_SIZE`, i.e. **at most half of
(total flash − `BOOT_CHECK` − `UPDATE_META`)**. The user's read is that a
real limb app comfortably fits under half of a G431's ~128 KB — call that
confirmed for now, revisit once there's a real linker-map number (this
echoes an identical open item already flagged in
`SMA_Limb_Bus_Protocol.md` §9's last bullet, about whether hosting
TimbreOS+CLI on a node fits its budget at all).

Worked example, `board-Nucleo446` (STM32F446, 512 KB, sector-granularity
erase): `BOOT_CHECK` = sector 0 (16 KB), `UPDATE_META` = sector 1 (16 KB),
`APP_LOWER`/`APP_UPPER` split the remaining 480 KB across sectors 2-7 —
exact split TBD against the real app's linked size once this is built,
since the sector sizes aren't uniform (a clean half is not automatically
sector-aligned here the way it would be on G4's uniform 2 KB pages).  This
board has over 10× the target G431 budget, so it's not the board to prove
the size constraint is real against — it's just where the mechanism gets
built and exercised first, per the user's instruction.

## 2. The app's self-describing header

Right after its vector table, the application reserves a small fixed
header, at a fixed offset known to both the app's own linker script and
the stub:

```c
typedef struct {
    uint32_t magic;       // fixed constant, e.g. 0x4C494D42 ('LIMB')
    uint32_t size;         // byte length of the image, header included
    uint32_t crc32;         // CRC32 over [0, size), with this field itself
                             //   read as zero during the calculation
    uint32_t reserved;      // pad to 16 bytes; future: version, module_type
} app_header_t;
```

`crc32` can't include itself without the usual chicken-and-egg trick, so
the field is zeroed for the purposes of the calculation (the stub does
the same when re-computing it to verify). This gets **patched into the
built binary after linking**, by a small Python post-build step — the
same pattern this project already uses for `build_timestamp.c`
(`TimbreOS/gen_build_timestamp.py`), except this one runs *after* the
link (it needs the final `.bin`, not a pre-build generated source file):
read the linked `.bin`, compute size and CRC32 with the header's own CRC
field zeroed, seek to the header offset, patch the three values in, done.
Equivalent to the post-build "patch a CRC into the image" step most
STM32 IAP/bootloader reference designs use.

`module_type` is in `SMA_Limb_Bus_Protocol.md` §8.4's `MAINT_FW_BEGIN`
already (the controller's own anti-cross-flash check — don't let a
shoulder node receive an elbow node's image). It belongs in this header
too eventually, once there's more than one module type in flight; the
`reserved` field above is where it goes. Not needed for the single-node
bench bring-up today.

## 3. The update-receiver (ordinary app code, runs in `APP_LOWER`)

This is Robot-layer, board-agnostic code — same layering as
`Robot/io/limb_bus/limb_bus_node.c`'s PING/CALIBRATE/SET dispatch, and a
natural sibling to it. It needs one board-supplied hook struct, same
`*_bind_hw()` shape as the rest of `Robot/io/limb_bus`:

```c
typedef struct {
    bool (*erase_range)(uint32_t flash_addr, uint32_t len);   // APP_UPPER only
    bool (*write_range)(uint32_t flash_addr, const uint8_t *data, uint32_t len);
    bool (*write_meta)(const update_meta_t *rec);              // erase+write UPDATE_META
} limb_bus_update_hw_t;
```

Flow (frame-level detail deferred to §5 — this is the logic once bytes
arrive, independent of how they're wrapped on the wire):

1. **Begin**: given a declared `total_size` and `whole_image_crc32`,
   confirm `total_size ≤ APP_SLOT_SIZE`, erase enough of `APP_UPPER` to
   hold it, reset a running offset to 0.
2. **Chunk**: write each chunk to `APP_UPPER` at its declared offset.
   Flash writes are page/word-aligned on both candidate families — the
   receiver buffers a partial chunk if a page boundary doesn't line up
   with chunk boundaries, same as any flash-IAP receiver.
3. **End**: CRC32 the written region of `APP_UPPER` against the declared
   `whole_image_crc32` from Begin. On mismatch: report failure, leave
   `APP_LOWER` and the current boot untouched — nothing has happened yet
   that can brick anything. On match: call `write_meta()` with a
   `{magic, size, crc32}` pending-commit record, ack the controller, then
   **reset**. No copy-down happens here, on purpose — see §4.

This step only ever writes to `APP_UPPER` and `UPDATE_META`, never to
`APP_LOWER` or `BOOT_CHECK`. The currently-running application — the code
executing this very receiver — is never the region being erased, so
**none of this needs to run from RAM**. (That constraint is real, just not
here — see §6 for where it actually bites.)

## 4. The self-check/copy-down stub (`BOOT_CHECK`, runs first on every reset)

Minimal, no TEA scheduler, no CLI — just enough C to validate, maybe copy,
and jump. Pseudocode:

```c
void stub_main(void) {
    update_meta_t meta;
    if (read_meta(&meta) && meta.magic == META_MAGIC) {
        if (crc32_zeroed(APP_UPPER, meta.size) == meta.crc32) {
            erase(APP_LOWER, sectors_for(meta.size));
            copy(APP_UPPER, APP_LOWER, meta.size);
            if (crc32_zeroed(APP_LOWER, meta.size) == meta.crc32) {
                erase_meta();                 // clear the pending record
                boot(APP_LOWER);              // does not return
            }
            // copy itself failed (write error, not a validity failure) --
            // leave the pending record in place; try again next reset.
        } else {
            // staged image doesn't match what was recorded -- discard and
            // fall through to the normal boot-check below.
            erase_meta();
        }
    }

    app_header_t *hdr = (app_header_t *)(APP_LOWER_BASE + VECTOR_TABLE_SIZE);
    if (hdr->magic == APP_MAGIC && crc32_zeroed(APP_LOWER, hdr->size) == hdr->crc32) {
        boot(APP_LOWER);
    }

    fault_indication();   // see §4.1 -- the "way out" with no recovery path yet
}
```

`boot(APP_LOWER)` is the standard Cortex-M "jump to app" trampoline: set
`SCB->VTOR` to `APP_LOWER`'s base, load the initial SP from offset 0 of
its vector table, branch to the reset handler at offset 4. It does not
return.

**Power-loss safety is the whole point of the two-step commit.** If power
is lost mid-copy, the pending record is still there (it's only cleared
*after* `APP_LOWER` re-validates), so the stub retries the copy from
`APP_UPPER` on the next boot instead of running a half-written
`APP_LOWER`. If power is lost mid-*download* (before `End` ever wrote the
pending record), `APP_LOWER` was never touched — the device reboots
straight back into the application it had before the update started,
which can simply be told to try the download again.

### 4.1 The "way out" when nothing validates

Right now, if both `APP_LOWER` and any pending `APP_UPPER` fail
validation, the stub has nowhere to go — `fault_indication()` above is a
stand-in (blink a GPIO, hang) for "this device needs a wired reflash,"
which is an acceptable v1 answer given SWD/DFU access is already how
every board in this project gets its first flash. A proper recovery
listener (sit on the UART and accept a fresh image with no application
running at all) is a real future need but adds meaningfully to the
stub's size and is explicitly **not** part of this pass — matches the
user's own prioritization of getting the common path solid first.

## 5. Wire protocol — reuse, with one semantic change

`SMA_Limb_Bus_Protocol.md` §8.4 already specifies `MAINT_FW_BEGIN` /
`MAINT_FW_CHUNK` / `MAINT_FW_END` at the message level, inside a
maintenance-mode session. Nothing about the byte-level framing needs to
change for this design — only the sentence describing what happens after
`MAINT_FW_END`:

> Old (§8.4, carried from the architecture doc's bootloader model):
> "triggers the whole-image CRC check and reboot into the new application
> that §9.3/§14.2 already specify (**the bootloader stays in control
> until that check passes**)."
>
> New: triggers the whole-image CRC check (§3's "End" step above); on
> success, writes the pending-commit record and resets. The copy-down and
> final validation happen in the stub (§4), not in any persistently-
> running update-mode code in the application.

**Decided:** widen §8.4's whole-image integrity check from CRC-16/
CCITT-FALSE to **CRC32** — this doc's header (§2) and pending-commit
record (§4) both use CRC32 throughout, since that's the one check that
actually guards against bricking, and CRC32 is the normal choice for
firmware-image integrity precisely because the cost of a false "valid" on
a multi-KB image is total device loss. Per-chunk `MAINT_FW_CHUNK`
integrity stays CRC16 (it's transport-only — a bad chunk is caught long
before it ever reaches the header/meta validation that matters for
bricking). `SMA_Limb_Bus_Protocol.md` §8.4 is updated to match.

Byte-level opcode values, the length field, and how `MAINT_*` nests
inside bus mode's addressed-message envelope are still open per
§9's own "Maintenance-mode byte-level framing" item — unaffected by
anything in this doc, and not resolved here either.

## 6. What's deferred: in-app replacement for apps over half of flash

Per the user's instruction, this is a fallback, not built in this pass —
recorded here so the seam is in the right place when it's needed.

If the real app ever can't fit in `APP_SLOT_SIZE` (no room for two full
copies), the two-region staged-copy design in §1-4 doesn't work as-is.
The fallback: stream the new image into whatever *does* fit as scratch
(not a full second copy — maybe just a few sectors' worth, streamed and
re-used), and have the **copy-down step run from RAM** instead of from
`BOOT_CHECK`'s flash — because without a full `APP_UPPER`, the copy has
to erase-and-rewrite `APP_LOWER` in place, sector by sector, and *some*
of those sectors contain the code doing the copying. The classic
"erase the flash out from under the currently-executing instruction
stream" hazard the user flagged at the very start of this conversation,
which the §1-4 design above avoids entirely by never erasing the region
it runs from.

This is the "isolate the parts that need to be in RAM" step the user
named as the next phase after the app-update path lands. Concretely, when
it's time: the handful of functions that erase/write `APP_LOWER`'s own
sectors need to be built as position-independent (or linked at a fixed
RAM address), `memcpy`'d into RAM at commit time, and invoked through a
function pointer into that RAM copy — with interrupts off for the
duration, since nothing can service an ISR whose handler lives in the
flash sector currently mid-erase either. Not designed further here; §1-4
should be solid and proven first, exactly as instructed.

## 7. Robot/ vs board layering

Matches the pattern already established by `Robot/io/limb_bus` /
`Robot/io/limb_bus_node.c` and `Robot/CLAUDE.md`'s init+register+bind_hw
shape:

- **`Robot/` (new, board-agnostic):** the update-receiver (§3), the
  header/meta record formats (§2, §4's `update_meta_t`), CRC32, and the
  logic for what a Begin/Chunk/End sequence does — everything above that
  doesn't touch a specific flash register. Takes `limb_bus_update_hw_t`
  per §3.
- **Per board:** the linker script carving out the four regions (§1),
  the raw flash erase/write primitives satisfying `limb_bus_update_hw_t`,
  and the `BOOT_CHECK` stub itself (§4) — it runs before TimbreOS/Robot
  init even starts, needs direct register-level flash access, and (per
  `Robot/CLAUDE.md`) must never include vendor headers from `Robot/`, so
  it's inherently board-local even though its *algorithm* is the same
  shape everywhere. A thin, portable reference implementation of the
  stub's logic (independent of any particular flash peripheral API) is
  worth writing once and dropping into each board folder with that
  board's own three or four flash-register calls substituted in, the
  same way `Board/limb_uart.c` (NanoR4) and
  `Board/limb_uart_usart1.c` (Nucleo446) are two board-local
  implementations of the same shape rather than one shared file.

## 8. Build-order plan (per the user's instruction)

1. **Now:** §1-5 on `board-Nucleo446` — generous flash margin, nothing
   here needs RAM-residency, and it proves the mechanism (header patch
   script, receiver, stub, two-step commit, power-loss-safe retry) before
   the size constraint is ever real. A fault injected mid-update
   (physically power-cycling mid-`MAINT_FW_CHUNK` or mid-copy) is the
   actual acceptance test for this phase, not just a clean-path run.
2. **Later, only if needed:** confirm the real `sma_node` app's linked
   size against `APP_SLOT_SIZE` on the real target flash budget. If it
   fits (user's expectation), §1-5 ports over with no new design. If it
   doesn't, §6 — isolate the RAM-resident copy routine — is the next
   piece of work, not before.
3. **Separately, before token mode ships:** resolve §0's flagged chain-
   integrity gap (a node parked at the stub with no valid app can't take
   its turn in the daisy chain yet).

## 9. Measured transfer timing (bench)

Real numbers from the live end-to-end rig (NanoR4 controller ->
board-Nucleo446 node, real SCI9/USART1 UART at 250000 baud, `limb-fw-
test`'s CLI output, timed on-device via `get_ticks()` -- not a shell-
side stopwatch, which would just measure serial-console latency instead
of the actual transfer):

```
BEGIN(req+erase+ack)              =  989 ms
8x CHUNK(req+write+ack), 128 B ea =   59 ms
END(req+CRC32-readback+write_meta+ack) = 194 ms
TOTAL (1024-byte test image)      = 1243 ms
```

**This is the synthetic 1024-byte bench test image from
`board-NanoR4/Board/limb_fw_test.c`, not a real application image.**
No real `sma_node` app exists yet to measure (§8's own "later, only if
needed" item); treat everything below as shaped by this one data point,
not a validated model.

**Where the time actually goes, not just the total:**

- **`BEGIN` is ~80% of the total, and it's a one-time cost, not a
  per-byte one.** It's dominated by erasing enough of `APP_UPPER` to
  hold the image -- for this tiny image, one 128 KB sector (sector 6).
  A bigger image doesn't make this slower in proportion to its size; it
  only gets slower in discrete steps, each time it needs one more
  sector erased. This is the opposite of where intuition points (a
  bigger image "should" take proportionally longer) -- most of a real
  update's fixed cost is paid before a single data byte moves.
- **The 8 `CHUNK`s together cost 59 ms -- the part that actually scales
  with image size.** That's ~7.4 ms per 128-byte chunk round-trip
  (request + flash word-program + ack), implying a sustained
  **transfer-phase throughput of ~17.4 KB/s** -- about 69% of the raw
  250000-baud link's ~25 KB/s byte rate (8N1: 10 bits/byte). This is
  the number to scale from for a bigger image, not the blended total.
- **`END`'s 194 ms is larger than the chunk-phase rate alone would
  predict** for reading back and CRC32'ing the same ~1 KB. The likely
  reason, not re-measured in isolation here: `limb_bus_update_end()`'s
  `write_meta()` erases `UPDATE_META` (one 16 KB sector) before writing
  the pending-commit record, and an STM32F4 16 KB sector erase is
  plausibly in that range on its own -- but this is inferred from the
  code path, not confirmed by a separate measurement, so treat it as
  the likely explanation, not a proven one.
- **Blended end-to-end throughput for this attempt: 1024 B / 1.243 s ≈
  824 B/s, ~3.3% of the raw link rate.** This number is real but
  misleading to extrapolate from directly -- it's dragged down by
  `BEGIN`'s fixed erase cost, which doesn't repeat per byte.

**Extrapolating to a real image (illustrative only, size unknown):**
using the transfer-phase rate (~17.4 KB/s) for the part that scales,
plus one `BEGIN` erase per sector actually touched, plus one `END`
pass whose cost scales with image size for the CRC32 readback (rate not
independently measured -- assume roughly chunk-phase-like for a rough
bound): a hypothetical 32 KB image (comfortably under the 224 KB
`APP_SLOT_SIZE`, and the user's own "under half of a G431's ~128 KB"
expectation) would need one 128 KB sector erase (~989 ms, same as
measured -- erasing a sector doesn't get slower because less of it is
used) plus roughly 32768/1024 x 59 ms ≈ 1.9 s of chunk transfer, so
**very roughly 3-4 seconds **, dominated by transfer time rather than
erase once the image is more than a few KB. This is a rough bound from
one small-image data point, not a measurement -- revisit once a real
`sma_node` image size exists.

**If `BEGIN`'s erase is excluded from "the download":** it can't move to
*after* the transfer validates and resets -- `APP_UPPER` has to be erased
before a single `CHUNK` byte can land in it, not after. What *can* move is
erasing lazily (per sector, right before the first chunk that writes into
it) instead of erasing the whole declared `total_size` up front in one
`BEGIN` call -- for a multi-sector image that overlaps erase time with
transfer time instead of paying all of it before `BEGIN` even acks. Not
built; `limb_bus_update_begin()` erases `[0, total_size)` in one call
today. With that reframing, excluding only `BEGIN`'s erase from this
measurement leaves 59 ms (chunks) + 194 ms (`END`, which still includes
its own smaller `UPDATE_META` erase) = **253 ms**; excluding all erasing
entirely (the pure byte-moving part) leaves **59 ms**.

**Scope of this number:** today's bench rig is a single node, direct-
wired, addressed implicitly (there's no bus addressing built yet --
§0's own flagged gap). This measures **one node's update time**, not a
whole limb or body. The broadcast variant (protocol §8.4's "same three
messages sent to a broadcast address") is **not** "this number times
node count" -- broadcast sends each `BEGIN`/`CHUNK`/`END` once to every
node simultaneously, so in principle many nodes update in parallel, not
sequentially. But broadcast's ACK/retry semantics don't exist yet
either (every node would need to reply to the same chunk, which the
current one-reply-at-a-time model doesn't support) -- so there's no
real timing model for the broadcast case yet, only the single-node one
measured here.
