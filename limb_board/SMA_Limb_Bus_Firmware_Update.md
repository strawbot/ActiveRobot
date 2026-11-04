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

Worked example, `board-NucleoG431` (STM32G431KB on a NUCLEO-G431KB — the
real `sma_node` part and package, 128 KB, single bank, 2 KB page erase):
`BOOT_CHECK` = pages 0-1 (4 KB), `UPDATE_META` = page 2, `APP_LOWER` and
`APP_UPPER` = **60 KB each** (pages 3-32 and 33-62), page 63 spare. Here
the size constraint is real: see §9.15 for what the TimbreOS node app
actually links to against that 60 KB.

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

### 9.1 First measurement, and the optimization it immediately motivated

Real numbers from the live end-to-end rig (NanoR4 controller ->
board-Nucleo446 node, real SCI9/USART1 UART at 250000 baud, `limb-fw-
test`'s CLI output, timed on-device via `get_ticks()` -- not a shell-
side stopwatch, which would just measure serial-console latency instead
of the actual transfer), as first built:

```
BEGIN(req+erase+ack)              =  989 ms
8x CHUNK(req+write+ack), 128 B ea =   59 ms
END(req+CRC32-readback+write_meta+ack) = 194 ms
TOTAL (1024-byte test image)      = 1243 ms
```

`BEGIN` was ~80% of the total, and a *one-time* cost, not a per-byte
one: it erased enough of `APP_UPPER` to hold the image (one 128 KB
sector for this tiny image) synchronously, inline, while the controller
sat waiting on the ack -- i.e. while the body was actively occupying the
shared bus talking to this one node. That's the wrong place to pay an
erase that has nothing to do with the data actually moving.

**Fixed below, per the user's own design direction:** a limb board is
responsible, on its own time, for keeping its flash ready for whatever
update eventually arrives -- not making the body wait on an erase while
it has the bus. The boot sequence this implements:

```
validate app      (the board-local boot-check stub, §4 -- unchanged)
start app         (main() runs, calls limb_bus_update_receiver_init())
if flash is dirty, set a task to clear it   (NEW -- this section)
```

Concretely: `limb_bus_update_receiver_init()` now reads back the whole
`APP_UPPER` region (plain reads -- free in flash-wear terms, unlike
erase/program cycles) and only if any byte isn't `0xFF` (i.e. dirty --
true the first time, and true again right after a real transfer has
just written into it) does it schedule `prepare_upper()` via `later()`:
a background task, running once on the node's own idle time shortly
after boot, that erases the *entire* `APP_UPPER` region (not just
whatever size a future image will turn out to need -- that isn't known
yet) and marks it ready. If it's already clean -- the common steady-
state case, since nothing writes to `APP_UPPER` between update
attempts -- nothing is scheduled and nothing is erased at all, avoiding
burning one of flash's finite erase/program cycles for no reason.

`limb_bus_update_begin()` then checks that readiness flag: if
`APP_UPPER` is already prepared, it skips its own erase entirely and
acks almost immediately; if not (first boot before the background task
has run yet, or a retry right after an abandoned attempt -- see the
flag's own doc comment in `limb_bus_update_receiver.c` for the one gap
not closed in this pass), it falls back to the original synchronous
erase.

**Re-measured after the fix, same 1024-byte test image, same rig:**

```
BEGIN(req+erase+ack)              =    2 ms   (was 989 ms)
8x CHUNK(req+write+ack), 128 B ea =   59 ms   (unchanged)
END(req+CRC32-readback+write_meta+ack) = 194 ms   (unchanged)
TOTAL                              =  256 ms   (was 1243 ms)
```

Confirmed via SWD immediately after a fresh flash+boot (before any
`MAINT_FW_BEGIN` had ever been sent): `APP_UPPER`'s first words already
read back as `0xFFFFFFFF` -- the background task had already run,
unprompted, on the node's own time. **"The body talking to the limb"**
for this attempt dropped from 1243 ms to 256 ms -- an almost 5x
reduction -- entirely by moving one synchronous call to a different
point in time, not by moving any byte faster.

### 9.2 Where the time goes now

`END`'s `UPDATE_META` erase got the same treatment `BEGIN`'s `APP_UPPER`
erase did in §9.1: `limb_bus_update_end()` now skips its own erase when
a background task (`prepare_meta()`, scheduled the same way
`prepare_upper()` is -- a dirty-check at boot via `read_meta()`, then
`later()` only if needed) has already found `UPDATE_META` clean.
**Re-measured after that fix, same rig, same 1024-byte image:**

```
BEGIN(req+erase+ack)              =    2 ms   (unchanged from §9.1)
8x CHUNK(req+write+ack), 128 B ea =   59 ms   (unchanged)
END(req+CRC32-readback+write_meta+ack) =    4 ms   (was 194 ms)
TOTAL                              =   66 ms   (was 256 ms, 1243 ms originally)
```

Confirms §9.1's inference: `END`'s extra cost really was `UPDATE_META`'s
own erase, not the CRC32 readback or the ack round-trip -- both of
which, it turns out, cost on the order of single-digit milliseconds.
Re-verified `limb-fw-redpath` and `limb-fw-timeout` (§7's companion
red-path tests) both still pass with this change in place.

In the steady state (the common case -- see `g_meta_ready`'s own doc
comment in `limb_bus_update_receiver.c` on why `UPDATE_META` is usually
*already* clean by the time an app boots: the boot-check stub itself
clears it in every one of its own branches), `BEGIN`'s and `END`'s only
remaining per-attempt costs are a handful of flash word-programs and a
CRC32 readback -- both genuinely proportional to image size, not fixed
overhead. **The 8 `CHUNK`s' 59 ms is unchanged and is now ~89% of the
total** -- the part that scales with image size: ~7.4 ms per 128-byte
round-trip, ~17.4 KB/s, ~69% of the raw 250000-baud link's ~25 KB/s byte
rate (8N1). With both erases off the critical path, this is close to
as fast as this mechanism gets without moving fewer bytes or raising
the baud rate -- which is exactly the condition under which the
compression question in §9.3 is worth asking at all.

**Hardware CRC, checked rather than assumed:** the STM32F446's CMSIS
header (`Drivers/CMSIS/Device/ST/STM32F4xx/Include/stm32f446xx.h`)
shows the basic/legacy F4 CRC peripheral -- `DR`/`IDR`/`CR` only, no
`REV_IN`/`REV_OUT`/`POLYSIZE` bits later ST parts have. It's hardwired
to CRC-32/MPEG-2 (poly `0x04C11DB7`, unreflected, no final XOR), not the
CRC-32/ISO-HDLC variant this project uses (chosen specifically to match
Python's `zlib.crc32()` on the host side, per `limb_bus_update.h`'s own
comment) -- so it isn't a drop-in accelerator for `staged_image_crc32()`
without either switching the whole project's CRC32 variant (losing the
host-side convenience that was the reason for picking ISO-HDLC) or
running two different CRC32s for no benefit. Moot regardless, now that
the readback cost is confirmed to be single-digit milliseconds for a
1 KB image, not the bottleneck -- though this could change for a much
larger real image, worth re-checking once one exists. No FSP CRC driver
for the RA4M1 (NanoR4) was found vendored in this project to check that
side; the question doesn't apply to it anyway, since the controller
side never runs the whole-image CRC32 check.

### 9.3 Compression -- a real question now that both erases are gone

With `BEGIN` and `END` both reduced to single-digit milliseconds (§9.1,
§9.2), the remaining time is almost entirely `CHUNK` transfer -- real
signal about where bytes-on-the-wire actually cost time, instead of
being lost in the noise of what was originally an erase-dominated
measurement. That's the condition under which compressing the image
before sending it would show up as a real, measurable win. Not
analyzed or built here, but recording the shape of the tradeoff and the
design constraints raised in this session, for whoever picks it up:

- **Where compression would happen:** either on the fly (the node
  decompresses each chunk as it arrives, before writing to flash) or
  entirely ahead of time, as part of the release/build process -- the
  same "operate on the final build artifact" shape
  `patch_limb_app_header.py` already uses, just compressing instead of
  (or in addition to) patching the header. Build-time compression is
  simpler: the node never runs a decompressor while chunks are still
  arriving, only once, during copy-down (see below) -- and it means
  `MAINT_FW_BEGIN`'s `total_size` is already the *compressed* size, so
  nothing about the wire protocol's Begin/Chunk/End shape needs to
  change, only what bytes are inside the chunks.
- **What compression changes about §1's "half of flash" threshold:**
  §1 sized `APP_SLOT_SIZE` against the *uncompressed* app, on the
  assumption that `APP_UPPER` has to hold a full second copy of
  whatever `APP_LOWER` holds. If the image is compressed in flight,
  `APP_UPPER` only has to hold the *compressed* bytes -- so the real
  constraint moves from "does the uncompressed app fit in half of
  flash" to "does the *compressed* app fit in half of flash." An app
  that would have needed §6's deferred RAM-resident in-app-replacement
  fallback in its uncompressed form might not need it at all once
  compressed -- genuinely moving, not just softening, the threshold
  §6 was written against. Still depends on real `sma_node` image size
  and compressibility, neither known yet (§8's own open item).
- **Decompression happens during copy-down, not during the wire
  transfer:** the boot-check stub, copying `APP_UPPER` -> `APP_LOWER`
  once a pending commit is validated (§4), is where the compressed
  bytes actually expand into the final, bootable, uncompressed image --
  either streaming (decompress one small window at a time directly into
  `APP_LOWER` as the copy proceeds, no full second buffer needed) or via
  an intermediate buffer, depending on the codec and how much RAM the
  stub can spare (it's deliberately tiny today, §4). This is also where
  the whole-image CRC32 check in §2/§4 has to move to if the integrity
  check is meant to guarantee the *decompressed* image boots correctly:
  checking a CRC32 of the compressed bytes only proves the transfer
  wasn't corrupted, not that decompression produces a valid image --
  two different guarantees, and conflating them would be a real
  regression from today's design. A real design question, not resolved
  by picking a codec.
- **Worth it only above a real threshold, not any nonzero savings:**
  compression adds a decompressor to the stub's size/complexity budget
  (§4 is deliberately minimal) and a build-time step to the release
  process, for a return that's only worth paying for above roughly a
  20% size reduction -- below that, the added complexity plausibly
  costs more (in stub size, build-pipeline complexity, and one more
  thing that can be subtly wrong) than the transfer time it saves, given
  `CHUNK`'s already-respectable ~17.4 KB/s. Whether a real `sma_node`
  image clears that bar depends on what it's compiled from -- neither
  its size nor its compressibility are known yet.

### 9.4 Extrapolating to a real image (illustrative only, size unknown)

> **Superseded by §9.11**, which has measured full-size transfers (127 KiB
> in 1.33 s at 1M, 5.28 s at 250000); the estimate below is kept as the
> record of what was predicted first.

**This is still the synthetic 1024-byte bench test image from
`board-NanoR4/Board/limb_fw_test.c`, not a real application image.** No
real `sma_node` app exists yet to measure (§8's own "later, only if
needed" item); everything below is shaped by this one data point, not a
validated model.

Using the transfer-phase rate (~17.4 KB/s) for the part that scales
with size, and with both `BEGIN`'s and `END`'s erases now off the
critical path in the steady state (§9.1, §9.2): a hypothetical 32 KB
image (comfortably under the 224 KB `APP_SLOT_SIZE`, and the user's own
"under half of a G431's ~128 KB" expectation) would need roughly
32768/1024 x 59 ms ≈ 1.9 s of chunk transfer, plus whatever `END`'s
CRC32 readback costs at 32x the data (not independently measured at
that size, but §9.2 confirmed it's single-digit milliseconds for 1 KB,
so even a generous multiple of that is small next to 1.9 s). **Very
roughly 2 seconds, almost entirely `CHUNK` transfer** -- both erases
that dominated the original 1243 ms measurement are gone from this
estimate entirely, not just moved out of the live window.

### 9.5 Scope of this number: per-node, and what "ready" buys the whole form

Today's bench rig is a single node, direct-wired, addressed implicitly
(there's no bus addressing built yet -- §0's own flagged gap). This
measures **one node's update time**, not a whole limb or body. Two
things follow from §9.1's "ready on its own time" design that matter at
the whole-form scale, per the user's own framing:

- **Limb segments on one shared bus update in serial** (today's single-
  node case, measured above) -- they share the wire, so one body-to-
  limb conversation at a time.
- **Separate limbs, each on their own bus, can update in parallel** --
  nothing about this mechanism serializes across buses the body isn't
  sharing.
- **Having every node already "ready" (flash pre-erased, per §9.1)
  before a form-wide update campaign starts is what makes that
  parallelism actually fast**, not just theoretically possible: if every
  node still had to pay its own ~1 second erase the moment its `BEGIN`
  arrived, the serial segments on each bus would each eat that cost in
  turn, and the parallel limbs would all be bottlenecked on their own
  individual erases anyway. With every node's flash already prepared
  on its own idle time beforehand, a form-wide update's total time
  collapses toward "slowest limb's serial chain of segment transfer
  times," not "slowest limb's serial chain of (erase + transfer)
  times." This is the concrete payoff of §9.1's change at the scale
  that actually matters for the user's stated goal (fastest update
  times for a whole form), not just for the one-node number measured
  above.

The broadcast variant (protocol §8.4's "same three messages sent to a
broadcast address") is **not** simply "this number times node count"
either way -- broadcast sends each `BEGIN`/`CHUNK`/`END` once to every
node simultaneously, so in principle many nodes update in parallel on
the *same* bus, not just across separate buses. But broadcast's ACK/
retry semantics don't exist yet (every node would need to reply to the
same chunk, which the current one-reply-at-a-time model doesn't
support) -- so there's no real timing model for the broadcast case yet,
only the single-node, single-bus one measured here.

### 9.6 Bigger chunks, measured ("what gain from Zmodem-sized frames?")

Raised `LIMB_MAINT_CHUNK_MAX` from 128 to 1024 bytes (`limb_bus.h`) --
Zmodem-sized, per the question that prompted this -- and re-measured on
a 4096-byte test image (4 chunks at the new size, chosen to keep a
clean comparison against §9.1's chunk *count*, not just a different
image entirely):

```
BEGIN(req+erase+ack)                    =    1 ms
4x CHUNK(req+write+ack), 1024 B ea      =  207 ms
END(req+CRC32-readback+write_meta+ack)  =    8 ms
TOTAL                                    =  226 ms
```

Two real measurements (128 B and 1024 B chunks) are enough to fit a
proper per-chunk cost model instead of guessing from one: `T(S) = A +
B*S`, where `A` is a fixed per-chunk cost (ack dispatch, scheduling) and
`B` is a combined per-byte cost. Solving against the two data points
(7.4 ms at S=128 from §9.1-9.2, 51.75 ms at S=1024 above):

```
A ≈ 1.0 ms/chunk
B ≈ 0.0495 ms/byte  (≈ 20.2 KB/s)
```

`B` is the real finding here: it's *higher* than the raw link's pure
transmission rate (0.04 ms/byte, 25 KB/s) by about 25%. The gap is
almost certainly flash word-programming time -- `hw_write_range()`
programs 32-bit words in a loop, and that cost scales with chunk size
too, not just with frame count. §9.1's original model (fit from one
data point plus the *assumed* link rate) didn't know this and
over-stated the expected gain; two real points correct it.

Consequence: **bigger chunks only buy back the `A` term**, which was
already small (14% of a 128 B chunk's cost, under 2% of a 1024 B
chunk's). Going from 128 B to 1024 B chunks saves roughly `(P/128 -
P/1024) * A` -- for the 1024-byte image in §9.1, ~7ms (59ms -> ~52ms,
~12%, not the ~23% a single-data-point model guessed); for a 32 KB
image, ~19ms out of ~1.89s (~1%). **Past a few hundred bytes, chunk
size stops mattering much** -- `B`, not `A`, is now the floor, and
chunk size doesn't touch `B` at all.

Prerequisite fix made alongside this, not optional: both boards' RX
byte-queues (`limb_uart.c`/`limb_uart_usart1.c`) were `BQUEUE(32,
limb_rxq)` -- sized for the original 7-byte bus-mode frames, with a
stale comment to match, and `byteq.c`'s `pushbq()` has no overflow
check at all (it silently wraps and corrupts on overflow). 141-byte
maintenance frames already exceeded that and apparently never hit it in
practice (the trickle-in-one-byte-at-a-time-plus-`later()`-drain
pattern keeps the real backlog far below 32 even then) -- but pushing
chunk size toward 1000+ bytes meant trusting that margin further with
no actual guarantee behind it. Widened both to 256 as headroom, not a
proof the backlog can never exceed that either.

### 9.7 The real next lever: don't wait for each chunk's ack

§9.6's `B` (~0.0495 ms/byte) is bytes-on-the-wire plus flash-program
time -- but *waiting for an ack before sending the next chunk* adds a
third cost the per-byte model doesn't capture: the full round trip of
the node receiving, flash-writing, and transmitting its ack back,
before the controller's own ack-dispatch logic lets the next `CHUNK`
go out. None of that has to be in the critical path -- the controller
only actually needs to know the *previous chunk's own bytes* have
finished transmitting before it's safe to reuse the send buffer
(`Robot/io/limb_bus/limb_bus.c`'s `tx_maint_buf`, and the FSP driver on
NanoR4 holds a pointer into it rather than copying, per
`limb_uart.c`'s own long-standing comment on why a stack buffer there
would be unsafe) -- nothing about *acks* needs to gate sending.

Added `limb_uart_tx_complete_event` (`board-NanoR4/Board/limb_uart.c`),
fired on `UART_EVENT_TX_COMPLETE`, and a new CLI word,
`limb-fw-pipeline`, that streams every `CHUNK` gated only on that event
-- not on `MAINT_FW_ACK` -- while still counting whatever acks arrive
asynchronously (a diagnostic, not a gate), and still waits for `END`'s
own ack as the one pass/fail gate that matters, exactly as the real
protocol already requires. **This is a bench-only exploration, not a
proposed protocol change**: it deliberately trusts the wire during the
burst, where the real `MAINT_FW_CHUNK` ack/retry design (protocol §8.4)
exists specifically to not have to. See the file's own header comment.

**Measured, same 4096-byte image, 4 chunks at 1024 B, reset between
runs so both start from the same pre-erased state:**

```
                         wait-for-ack (§9.6)   pipelined (gated on TX-complete)
BEGIN                           1 ms                   1 ms
4x CHUNK                      207 ms                 174 ms
END                             8 ms                   8 ms
TOTAL                         226 ms                 185 ms
```

~16% faster on the `CHUNK` phase, ~18% overall. Confirmed via SWD
readback (same discipline as every other measurement in this doc, not
just trusting the printed `PASS`) that `UPDATE_META` and `APP_UPPER`'s
header and first 16 bytes matched the sent image exactly -- **despite
only 3 of the 4 chunks' acks having arrived by the time `END` was
sent**, printed by the test itself as a diagnostic. Nothing was lost;
the controller genuinely moved ahead of the node's replies and the data
still landed correctly, on this short, clean, direct-wired bench link.

**Why ~43.5 ms/chunk (174/4), not less:** that's within a few percent
of pure transmission time for a 1037-byte wire frame at the raw
250000-baud rate (1037/25000 = 41.5 ms) -- i.e. pipelining removed
essentially *all* of the node's response-path latency from the
critical path, leaving mostly just "how long it takes this MCU to push
these bytes out of its own UART." **That is the real next limit**: not
the ack round-trip (gone), not chunk-count overhead (already small per
§9.6), but the raw bit rate of the link itself. The only ways past it
from here are a higher baud rate, or less overhead per byte sent
(already only ~1.25% at 1024 B chunks -- not much left to gain there).

**Caveat on raising the baud rate, flagged rather than tried:**
`SMA_Limb_Bus_Protocol.md` §9 already lists "achievable upstream baud
rate is unmeasured" as an open item, bounded by the real current-sink/
comparator signal path's settling time -- not yet built. This bench
rig's direct GPIO-to-GPIO wiring at 250000 baud says nothing about what
that real analog path can sustain; a bench-measured higher baud on
*this* wiring would not transfer to the real hardware's eventual signal
path, and testing it here risks a false sense of margin. Raising the
baud rate is the next lever, but it has to be characterized on the real
signal path, not this bench's direct wires, before it means anything.

### 9.8 Where this leaves the floor

Stacking every change in this session in order -- background-prepared
flash (§9.1-9.2), 1024-byte chunks (§9.6), and pipelined sending
(§9.7) -- against the original, fully-naive 128-byte-chunk-with-erase-
and-wait baseline: **1243 ms -> 185 ms for the same scale of transfer**
(the 1024-byte image's original number against the 4096-byte image's
final one is a 4x-bigger payload in *less* time than the original
1-byte-fourth-the-size transfer took). None of these changes moved a
single byte faster on the wire; they only stopped paying costs that
didn't need to be in the critical path at all. What's left -- pipelined
`CHUNK`'s ~43.5 ms per 1024 B -- is now genuinely bytes-on-the-wire
limited, within a few percent of this bench's 250000-baud link's
theoretical maximum. The next real limit is the baud rate itself, and
answering "how much higher can it go" needs the real signal path
characterized, which is still open work, not a bench software change.

### 9.9 Broadcast timing, now that §9.5's gap is resolved

`SMA_Limb_Bus_Protocol.md` §8.4 (commit `72916c6`) resolved the gap §9.5
flagged: matching nodes do **not** ACK/NAK `CHUNK` in broadcast mode at
all (simultaneous replies from every matching node would collide on the
shared, unarbitrated upstream link) -- the host sends chunks on a fixed
cadence with no in-session retry, and the post-broadcast PING pass is
the only per-node correctness check that exists. A straggler gets
re-flashed individually, never re-broadcast.

That rule turns out to make broadcast's timing *simpler* to model than
the addressed case, not harder, because it's structurally the same
thing §9.7's `limb-fw-pipeline` experiment already measured: no
per-chunk ack in the critical path, bytes sent at a steady cadence. The
difference is *why* there's no ack -- §9.7 chose to ignore acks that
would have arrived; broadcast mode has no acks to ignore in the first
place, by design, for a different reason (collision avoidance, not
speed) -- but the resulting wire timing is the same shape.

**Broadcast's per-chunk cadence floor is therefore §9.7's measured
~43.5 ms per 1024 B** (pure transmission time, since that's what
pipelining showed the floor to be once ack-waiting is removed): a safe
fixed cadence just needs to be at least that, since §9.6's model showed
flash-program time (~9 ms of the ~43.5 ms) finishes well inside one
transmission window regardless -- a node is never still writing the
previous chunk by the time the next one's bytes arrive, addressed or
broadcast, with or without an ack to wait for.

> **Correction (2026-11-03, see §9.16 and Protocol §8.5):** that holds only
> while flash programming is faster than the wire. On the STM32G431 at 1
> Mbaud it is not (~11 ms/KiB programming vs. 10.4 ms/KiB on the wire), and
> an unacked stream lapped the node's receive ring. A broadcast cadence
> must come from what each node advertises (`chunk_us`), not from a
> constant measured on one board.

**The one genuinely different thing about broadcast's timing, and the
actual point of it:** this cadence is paid **once per chunk, for every
matching node simultaneously** -- not once per node. Updating 1 node or
10 nodes on the same bus via broadcast costs the *same* transfer time;
it is not "per-node time x node count" the way serial addressed updates
on one bus necessarily are (§9.5). For `N` segments sharing a bus, each
needing `C` chunks:

```
broadcast transfer time  ≈ BEGIN + C x ~43.5ms + END        (independent of N)
addressed, serial         ≈ N x (BEGIN + C x ~43.5-51.75ms + END)
```

**Plus the verification pass, which *is* per-node:** `N` individual
PING round trips afterward (§4.1, token/bus-mode addressing is still
per-node -- no broadcast PING exists), to confirm each node's
`fw_version` actually advanced. This session didn't independently
time a single PING round trip (only confirmed it completes inside its
existing 100ms CLI timeout, `limb_bus_cli_ping()`'s
`after(msec(100), ping_timeout)`) -- §9.6's dispatch-overhead term `A`
(~1.0 ms, fit from `CHUNK`'s ack-processing cost) is a plausible
order-of-magnitude stand-in for a PING's own round trip, given similar
mechanics, but isn't a direct measurement of it and shouldn't be
quoted as one. Worth a real `get_ticks()`-timed measurement of
`limb_bus_cli_ping()` before this broadcast estimate is trusted as more
than a shape.

**So, for a full broadcast update of `N` segments on one bus:**

```
total ≈ [BEGIN + C x ~43.5ms + END]  +  N x [PING round trip, ~1-2ms order-of-magnitude, not yet measured]
         \_______ once, all N nodes together _______/     \___ per node, sequential _____/
```

For any realistic segment count (a handful per limb, not hundreds), the
one-time broadcast transfer term dominates completely -- the
verification pass adds single-digit milliseconds times `N`, not
anything that changes the scale of the result. Broadcasting a real
image to every segment on a limb should cost about what updating *one*
of them costs today, plus a cheap confirmation pass -- which is the
whole reason §14.4's broadcast variant exists in the architecture at
all, now with a number behind it instead of just the mechanism.

> **Update for §9.9's numbers (§9.11, §9.14):** the ~43.5 ms-per-chunk
> cadence above is the 250000 figure. At the 1M default the measured wire
> floor is ~10.4 ms per 1024 B chunk. In broadcast mode there are no acks
> to tell the host the nodes have kept up, so its fixed cadence has to
> cover the slower of the wire and a node's own work -- and at 1M the
> node's flash programming (~9 ms/KiB, inferred, §9.14) is within ~15% of
> the wire time, i.e. a broadcast cadence at the wire floor leaves
> almost no margin. Worth measuring before a fixed broadcast cadence is
> chosen.

### 9.10 Raising the baud rate -- tried, reverted, and why

> **Update:** the verdict below ("not a safe, isolated knob") held for the
> node's old byte-at-a-time RX. With the node's RX on DMA (§9.13) 500000
> and 1000000 both pass every transfer test; only 2000000 still fails.
> The original text is kept as the record of what was found first.

§9.7 named the raw baud rate as the real next limit once pipelining
closed the gap to it. Tried raising it on the bench rig: doubled
(500000) and quadrupled (1000000) `LIMB_UART_BAUD` on both boards
(`board-NanoR4/Board/limb_uart.c`, `board-Nucleo446/Board/
limb_uart_usart1.c` -- both ends must agree).

**1000000 (4x): completely non-functional.** Zero bytes received on
either side, even for a plain `limb-ping`.

**500000 (2x): worse than it looks.** A plain `limb-ping` worked fine.
`limb-fw-pipeline`'s sustained chunk burst did not -- and critically, it
didn't just drop a frame and recover: **the link went completely dead,
recoverable only by a full device reset**, not by retrying. That's a
materially different (and worse) failure mode than "some bytes got
corrupted."

Traced one real, independent bug this surfaced: `limb_uart_usart1.c`'s
IRQ handler never checked or cleared the USART overrun (ORE) flag.
Fixed (now clears it) -- a genuine latent gap worth keeping regardless
of baud rate, since nothing before this ever stressed the link hard
enough at 250000 to trigger it in ~a hundred prior test runs this
session. **The fix alone did not make 500000 reliable** -- the burst
still wedged the link the same way. That points at something deeper:
`Robot/io/limb_bus/limb_bus.c`'s maintenance-frame assembler has no
timeout or resync if a bit error corrupts a frame's `LEN` field into
another *plausible* value (within `LIMB_MAINT_PAYLOAD_MAX`, just
wrong) -- it would then sit in `RX_MAINT_PAYLOAD` waiting for however
many bytes that corrupted length claims, indefinitely, if that many
real bytes never arrive. Not root-caused further than that in this
pass; flagged as the real next thing to fix before any higher baud rate
-- or honestly, before trusting 250000 under worse conditions than this
clean bench wire -- can be trusted either.

**Reverted both boards to 250000** (the architecture-specified rate)
and re-ran the full test suite (`limb-ping`, `limb-fw-pipeline`,
`limb-fw-redpath`, `limb-fw-timeout`) to confirm a clean return to the
known-good baseline -- all pass, same numbers as §9.7's measurement.

This is exactly the caution §9.7 already raised, now with a concrete
example behind it rather than just a hypothetical: a bench-measured
baud ceiling on direct GPIO wiring doesn't even survive *this* bench
reliably past 2x, let alone say anything about the real current-sink/
comparator signal path. Raising the baud rate is not a safe, isolated
knob to turn until the frame-assembler resync gap above is closed --
this found a real protocol-robustness debt, not just a wiring limit.

### 9.11 Image size vs. update time -- measured

Everything here is **measured on the bench**, not modeled, except where
a cell says otherwise. (An earlier version of this table was modeled
from small-image rates; the measured numbers below replace it, and
correct one real modeling error -- see "What the model got wrong".)

**Method.** `limb-fw-size ( kb -- )` (`board-NanoR4/Board/limb_fw_test.c`)
streams the first *kb* KiB of the NanoR4's **own compiled firmware** --
a real image, ~131 KiB in total, no synthetic data and no RAM image
buffer -- to the node: 1024 B chunks, pipelined and two deep (§9.14),
node RX on DMA (§9.13). Each run starts from a freshly reset node, so
`APP_UPPER` and `UPDATE_META` are already background-erased (the steady
state, §9.1-9.2); `UPDATE_META` is cleared over SWD before every reset.
Time is the controller's own `get_ticks()` from sending `BEGIN` to
receiving `END`'s ack; the ~130 ms the controller spends computing the
image's CRC32 beforehand is *not* in it. **Integrity:** the controller
CRC32s its flash source, the node independently CRC32s the staged
copy in its own flash, and `END` only acks if they match -- so a PASS
means every byte of the full image arrived; `UPDATE_META`'s size/CRC
were also read back over SWD after each run.

**At 1,000,000 baud (the default, §9.14):**

| Image | Chunks | `BEGIN` | `CHUNK` | `END` | **Total** | Overall |
|---|---|---|---|---|---|---|
| 4 KiB | 4 | 1 ms | 44 ms | 7 ms | **53 ms** | 75 KiB/s |
| 8 KiB | 8 | 1 ms | 86 ms | 4 ms | **92 ms** | 86 KiB/s |
| 32 KiB | 32 | 1 ms | 335 ms | 1 ms | **338 ms** | 94 KiB/s |
| 80 KiB | 80 | 1 ms | 833 ms | 7 ms | **842 ms** | 95 KiB/s |
| **127 KiB** (130,048 B) | 127 | 1 ms | 1321 ms | 8 ms | **1331 ms** | 95 KiB/s |
| 127 KiB, repeat run | 127 | 1 ms | 1321 ms | 9 ms | **1332 ms** | 95 KiB/s |

**At 250,000 baud (the architecture's rate):**

| Image | Chunks | `BEGIN` | `CHUNK` | `END` | **Total** | Overall |
|---|---|---|---|---|---|---|
| 80 KiB | 80 | 2 ms | 3322 ms | 6 ms | **3331 ms** | 24 KiB/s |
| **127 KiB** (130,048 B) | 127 | 2 ms | 5272 ms | 8 ms | **5283 ms** | 24 KiB/s |

(4 KiB at 250000 was 185 ms in §9.7, measured before the TX double-buffer
existed.)

**What the numbers say.**

- **A real 127 KiB image updates in 1.33 s at 1M, 5.28 s at 250000** --
  one node, one bus, flash already prepared. Rate is the only difference:
  4.0x faster at 4x the baud.
- **The link is wire-limited.** 127 chunks in 1321 ms is 10.40 ms per
  chunk; one 1037-byte frame is 10.37 ms of raw wire time at 1M. The
  overall 95 KiB/s is within ~1% of the payload ceiling (97.7 KiB/s line
  rate x 1024/1037 framing = 96.4 KiB/s). Small images pay a fixed
  ~2-3 ms of start-up and tail, which is why 4 KiB shows 75 KiB/s and
  large ones converge on 95. Same at 250000: 24 KiB/s vs a 24.1 KiB/s
  ceiling.
- **The node keeps up.** 126 of 127 chunk acks had already arrived when
  `END` was sent, so the node's flash programming is not yet behind the
  wire at 1M -- but see §9.14 on how little headroom that is.
- **What the model got wrong.** The previous table predicted `END` at
  ~172 ms for 127 KiB, extrapolated from two small points. **Measured: 8-9
  ms** -- a ~20x overestimate; the CRC32 readback of the whole staged
  image is cheap, and `END`'s time at small sizes is mostly waiting for
  the node to finish the chunk backlog and acking. Its `CHUNK`-phase
  model was close (predicted 5.5 s at 250000 vs 5.27 measured) because
  that part really is wire time.

**Compression, with measured sizes.** 127 KiB and 80 KiB are the
uncompressed and compressed size of a real firmware `.bin` (a simple
compression pass took it ~37% smaller, past §9.3's 20% bar). **To be
clear about what was timed:** the 80 KiB row sent 80 KiB of the same
firmware bytes, *not* a compressed image -- transfer time depends only on
byte count, so it is the time a compressed image of that size would take
on the wire. On that basis compression saves **0.49 s at 1M (1.33 -> 0.84
s) and 1.95 s at 250000 (5.28 -> 3.33 s)**, tracking the 37% size
reduction almost exactly because `CHUNK` transfer is now essentially the
whole cost. **Not included, and still unbuilt:** the decompression itself
(§9.3: it happens in the boot-check stub during copy-down, not on the
wire), whose time is a cost on the node's reboot rather than on the bus --
unknown until a decompressor exists.

127 KiB (130,048 B) is 1024 bytes under one 128 KiB flash sector, so it
is still a single-sector `APP_UPPER` case on this board, and both
real-size images fit `APP_LOWER_SIZE` (224 KiB) comfortably. These
sizes stand in for the real `sma_node` image, which doesn't exist yet
(§8); scope is one node on one bus, as in §9.5.

### 9.12 DMA RX on board-Nucleo446 -- first attempt (reverted; diagnosis was wrong, see §9.13)

> **Correction (§9.13 has the full story):** the "working theory" below --
> that this was the frame-assembler resync gap -- was **wrong as the
> cause**. The actual bug was in my own port: an undersized second
> buffer (a 256-byte `limb_rxq` between the DMA ring and the assembler,
> into which each HT interrupt drained ~1000 bytes through `byteq.c`'s
> no-overflow-check `pushbq()`). It was found by being asked whether the
> code double-buffers. The assembler's lack of a resync is still a real
> gap (it is why the link wedges until reset after *any* corrupted
> frame), but it was the amplifier here, not the trigger. The SWD
> observations below are accurate; the inference drawn from them is not.

§9.10's overrun finding pointed at the obvious hardware fix: the node's
USART1 RX was byte-at-a-time interrupt-driven (one RXNE interrupt per
byte, no FIFO on this part), so every byte cost a full interrupt and
gave an overrun less time to not happen as baud rate rose. This
project already has a proven template for the fix in the same file
tree -- `Board/cli_transport_usart2.c`'s DMA2/DMA1-circular-buffer-plus-
HT/TC-count-plus-IDLE-timeout pattern, exactly the two-signal design
(a count when it's known, a timeout as the catch-all so nothing waits
on a count that isn't coming) -- and confirmed via the `.ioc` and
generated `Core/Src/usart.c`/`dma.c` that USART1_RX already has DMA2
Stream2 (channel 4) pre-wired from this pin pair's original PPP
configuration, just never started.

Ported the pattern (circular DMA2 Stream2 into a 2048 B ring buffer,
HT at 1024 B, TC at 2048 B/wrap, IDLE as the timeout fallback, all
feeding the same `limb_rxq`/`limb_usart1_rx_action()` consumer
unchanged) -- built clean, and a plain `limb-ping` worked immediately.
**A real `MAINT_FW_CHUNK`-sized transfer did not.** `limb-fw-test` and
`limb-fw-pipeline` both failed, and -- same symptom as §9.10's baud
experiment -- the link needed a full reset to recover afterward, not
just a retry.

Debugged as far as SWD visibility allows without a console on this
node (`Board/cli_transport_usart2.c` is RS232, not USB, on this
board -- see earlier updates in limb_board/bench_bringup/
sma_bench_bringup.md): read the actual symbol addresses out of the
built `.elf` (`arm-none-eabi-nm`) and inspected them live.
**DMA2 Stream2's own registers were correctly configured** -- `CR`
showed `EN`/`CIRC`/`MINC`/`HTIE`/`TCIE` all set and `CHSEL`=4, `PAR`
pointed at `USART1->DR`, `M0AR` matched the ring buffer's real address,
`FCR` confirmed direct (not FIFO) mode -- and `dma_rx_head` matched the
DMA's own live write position exactly, so the software-side bookkeeping
wasn't desynced from the hardware either. But `Robot/io/limb_bus/
limb_bus.c`'s own maintenance-frame counters told a different story:
`g_limb_bus_maint_ok`/`_bad` showed 2 frames failing their CRC16 check
for every 1 that passed.

**Working theory at the time -- superseded, see the correction above:** this is likely the same gap
§9.10 already flagged, now triggered more easily rather than a new
defect in the DMA wiring itself. The assembler has no timeout of its
own -- if a chunk transfer's ack never arrives (the controller's own
`pl_timeout`/200 ms ack-wait fires and the test just reports failure
and returns, without telling the node anything), the *node's* receiver
can be left legitimately still waiting for more payload bytes of a
frame that will never complete. A subsequent test's fresh `BEGIN`
bytes then arrive into that stale, still-open frame -- not as a new
message, but as more of the *old* one's expected-but-never-validated
payload, failing CRC16 (matching the 2-bad-for-1-good count observed)
and consuming the bytes that should have started a fresh, correctly
recognized `BEGIN`. Bigger chunks (1024 B, §9.6) make this more likely
to actually bite than the original 128 B chunks ever did, simply
because there's more never-arriving payload for a stalled transfer to
be waiting on.

**Reverted** (`git checkout` on the three touched files -- no DMA code
shipped) rather than keep debugging blind. Confirmed via the full test
suite (`limb-ping`, `limb-fw-pipeline`, `limb-fw-redpath`) that
reverting restores the exact known-good baseline (185 ms, same as
§9.7) with no further changes needed.

**This reinforces §9.10's conclusion, now with a second independent
example:** the maintenance-frame assembler's lack of a resync/timeout
is the actual prerequisite before adding more hardware-offload
machinery (DMA here, a higher baud rate in §9.10) on top of it -- both
attempts hit the *same* underlying gap, by two different paths, and
both left the link in the *same* "needs a full reset" state rather than
degrading gracefully. Closing that gap first (fed on protocol work, not
wiring) should be the next thing done before retrying either DMA or a
higher baud rate -- not a parallel option to try instead of it.

### 9.13 DMA RX, done right -- three questions, and what it bought

Three pointed questions after §9.12 (*are you double buffering? is the
host streaming or one buffer at a time? is the ack timeout too short?*)
each turned out to matter. Answered from the code:

**1. Double buffering -- yes on the node, and the second stage was the
bug.** Node RX was DMA ring (2048 B) -> `limb_rxq` (256 B) -> assembler.
`limb_usart1_dma_drain()` copied each HT batch (~1000 B) into a 256 B
queue with no overflow check, corrupting every chunk-sized frame (a
chunk crosses the 1024 B HT boundary mid-frame) -- which also explains
§9.12's 2-bad-CRC16-per-1-good counters, and the wedge that followed
(a corrupted length field leaves the assembler waiting for bytes that
never come). **Fix:** no second stage. `limb_usart1_rx_action()` feeds
`limb_bus_feed_rx()` straight out of the ring; the ISRs (DMA HT/TC =
the *count* signal, USART IDLE = the *timeout* signal) only *kick* that
consumer, and only the consumer moves `dma_rx_head`, so there is no
ISR/consumer race on it either. On the controller side TX is
**single-buffered**: one static `tx_maint_buf` (plus a second static
copy in `limb_bus_send_fw_chunk()` -- a copy chain, not double
buffering). Pipelined mode stays safe by gating each send on
TX-complete, which leaves an idle gap between chunks (see below).

**2. Streaming vs. one at a time.** `limb-fw-test`: strictly one chunk
in flight, wait for its ack. `limb-fw-pipeline`: streams -- the next
chunk goes as soon as the previous one's bytes have physically left,
acks counted but not waited on -- but still one buffer at the driver
level.

**3. Timeouts.** A chunk's ack wait is 200 ms against ~52 ms real
round trip at 250000 baud: fine. **`END`'s was too short:** 200 ms,
but when the node falls back to the synchronous 16 KB `UPDATE_META`
erase (pre-erase only re-arms at boot, so any second-or-later transfer
without a reboot), the ack legitimately arrives later -- measured
**205 ms**, 5 ms over, so a transfer that had fully succeeded (data
SWD-verified) was reported as `FAIL -- timeout`. Raised to 1000 ms in
`limb_fw_test.c`. `BEGIN`'s 3000 ms covers the slow-path 128 KB sector
erase, measured 1.0-1.94 s here (inside the part's datasheet range),
so it has roughly 1 s of margin, not a lot.

**What DMA RX bought -- same 4 KB image, 4 x 1024 B chunks, pipelined,
both ends set to the same baud, data SWD-verified on every passing row,
`limb-fw-test`/`-pipeline`/`-redpath`/`-timeout` all passing:**

| Baud | CHUNK phase | TOTAL | Result |
|---|---|---|---|
| 250000 (spec) | 174 ms | 185 ms | pass |
| 500000 | 91 ms | 101 ms | pass |
| 1000000 | 50 ms | 59 ms | pass |
| 2000000 | -- | -- | **fail**: pings pass, the first 21-byte `BEGIN` doesn't land, link wedges until reset |

Before DMA RX, 500000 wedged the link under the same burst and 1000000
received nothing (§9.10). **1000000 (4x the spec rate) is the highest
rate proven end-to-end**; the repo default stays at the spec 250000
because this is a direct-wired breadboard bench, not the real
current-sink/comparator path (still uncharacterized,
`SMA_Limb_Bus_Protocol.md` §9). Moving both `LIMB_UART_BAUD` constants
to 1000000 is a one-line change per board.

> **Update (§9.14):** the default is now **1000000**, not the 250000
> this section says it stays at; the reasoning below about what a
> breadboard result does and doesn't prove still applies.

The 2000000 failure is **not isolated**: it could be the wiring (500 ns
bit time on jumper wires), NanoR4's RX/TX (still interrupt-per-byte
through FSP, only small acks come back, but ~5 us per byte is tight), or
the node. Not enough visibility to say which.

**Next limit, now visible:** at 1000000, 12.5 ms per 1024 B chunk against
10.4 ms of raw wire time -- the ~2 ms idle gap per chunk (TX-complete ->
`later()` -> next send) is now ~17% of the chunk time, where at 250000
it was ~5%. Double-buffering the controller's TX (queue the next frame
before the last finishes) would close it. Modeled at 1000000, a real 127
KB image is ~1.8 s and its 80 KB compressed form ~1.1 s (vs. ~5.7 s /
~3.6 s at 250000, §9.11) -- modeled from the 12.5 ms/KB measured rate
plus the `END` estimate, not measured at those sizes, and bench-only.

**Still open, and still the thing that turns any transient into an
outage:** the maintenance-frame assembler has no timeout/resync, so one
corrupted or lost byte wedges the link until reset (seen again at
2000000). Worth fixing before relying on any rate above spec.

**Operational hazard learned the hard way during this work:** flashing
the node over SWD while `UPDATE_META` is pending makes the boot-check
stub copy the staged *synthetic test image* over the app on reset --
the node then runs garbage (PC wild, `APP_LOWER`'s header showing the
test image's size/CRC). It cost one bogus "500000 fails even for ping"
result before the registers gave it away. The stub did exactly its
job (an accidental end-to-end proof that copy-down works); the fix is
procedural: clear `UPDATE_META` (`flash erase_sector 0 1 1`) before
every reflash, which every flash in this section did after that.

### 9.14 Double-buffered TX, and 1M as the default

Two changes, both asked for together: the default baud rate is now
**1000000** on both boards, and the controller's TX is **double
buffered**.

**The default.** `LIMB_UART_BAUD` is 1000000 in `board-NanoR4/Board/
limb_uart.c` and `board-Nucleo446/Board/limb_uart_usart1.c` (both ends
must match). It is 4x the architecture's 250000 (SS2/SS15.1). What
backs it: with the node's RX on DMA the whole transfer suite passes at
1M (§9.13). What doesn't: this is a direct GPIO-to-GPIO breadboard
bench, not the real current-sink/comparator signal path, which is still
uncharacterized (`SMA_Limb_Bus_Protocol.md` §9) -- a rate that works
here is not evidence about that path, so this should be revisited
before it ships on real hardware. The code comments on both constants
say so.

**The gap it closes.** At 1M the pipelined sender (§9.7) ran 12.5 ms per
1024 B chunk against 10.4 ms of raw wire time: ~2 ms of idle line
between chunks, because the next send waited for TX-complete to travel
interrupt -> `later()` -> scheduler -> send. That's ~5% of a chunk at
250000 but ~17% at 1M.

**The change** (three layers, one contract):

- `Robot/io/limb_bus/limb_bus.c`: maintenance frames alternate between
  **two** static TX buffers, so the frame being built is never the one
  the previous call just handed off.
- `limb_bus_hw_t`'s `send()` contract (`limb_bus.h`) now says: it may be
  called once more while a previous send is in flight; the board holds
  that second buffer and starts it itself from its TX-complete interrupt.
  A third call before the first completes is a caller bug.
- `board-NanoR4/Board/limb_uart.c`: one frame in flight plus one pending
  slot. The TX-complete interrupt starts the pending frame directly --
  checked in FSP's `r_sci_uart.c` rather than assumed: `R_SCI_UART_Write()`
  only refuses while `tx_src_bytes != 0`, which is already 0 when TEI
  fires, and `TE` stays enabled, so chaining from the callback is
  allowed -- leaving only ISR entry plus `Write()` setup between frames.
  A send with both slots busy is dropped and counted (`tx_drop`, and
  `tx_err` for a failed `Write()`), shown by `limb-status`; both read 0
  through every run below.
- `limb_fw_test.c`'s pipelined sender keeps two chunks queued, and each
  TX-complete event refills the buffer that just freed. (The Nucleo's
  node-side TX is a byte queue and never sends chunks, so it already
  satisfies the contract.)

**Measured, same 4 KiB / 4-chunk test at 1M:** `CHUNK` 50 -> **44 ms**,
total 59 -> **53 ms**, 12.5 -> 11 ms per chunk. At full size the gap is
gone entirely: 127 chunks at **10.40 ms** each against 10.37 ms of wire
time (§9.11). `limb-fw-test`, `-redpath`, `-timeout`, `-pipeline` and
both host-side test programs all pass with the change. Cost: NanoR4 RAM
86.3% -> 89.6% (the second ~1 KiB buffer).

**Limits of this change.** Depth is exactly two. Short bus-mode frames
(`limb_bus_send_frame()`) still use one buffer -- they're never queued
back to back. Nothing is checked at the Robot layer that a board honors
the contract.

**What limits it now.** At 1M the wire is the limit and the sender no
longer leaves any of it idle, so only a higher baud rate (2M failed on
this bench, §9.13) or fewer bytes (compression, §9.3) would speed up the
transfer itself. One thing to watch if the rate ever does rise: the node
programs flash at roughly 9 ms per KiB -- an *inferred* figure from the
per-byte cost fit in §9.6, not measured separately at this rate --
against 10.4 ms of wire time per KiB at 1M, so it keeps pace (126/127
acks arrived before `END`) but with only ~15% headroom. Past ~110 KiB/s
the node's flash programming, not the link, would become the limit.

### 9.15 Port to the real part: board-NucleoG431

The node moved to an STM32G431KB on a NUCLEO-G431KB (`board-NucleoG431/`;
built with its own Makefile, no CubeMX; `make flash` programs the boot stub
and app over the board's own ST-LINK). Same Robot code — `limb_bus*`,
`limb_bus_update_receiver`, TimbreOS — with G4 versions of the four board
files (clock tree, USART1+DMA, flash hooks, boot stub). Flash map in §1's
worked example; `STM32G431KB_APP.ld` is authoritative.

**Does the node fit?** The open question from §1 and `SMA_Limb_Bus_
Protocol.md` §9 — whether TimbreOS plus the CLI fits a node's budget at
all — now has a number. The full node app (TimbreOS scheduler + CLI +
limb bus + update receiver + diagnostics, **no float support** — a node's
CLI has no use for it, and dropping it took 11.7 KB out) links to **36.4 KB
of the 60 KB slot (59%)** at `-Os`, and **26.0 KB of 32 KB RAM (79%)**,
2 KB of it stack; most of the RAM is TimbreOS's tables, already cut down
from the F446's (`project_defs.h`) — float support was flash only. It fits
with real headroom in flash, less in RAM: RAM is the budget to watch. Any
parameter region (`sma_node/reference/analog_current_controller_v1_*.md`)
has the one spare page (2 KB) for free; beyond that, every extra 4 KB of it
costs each slot 2 KB (the slots must stay equal).

**G4 flash differs from the F4 in three ways that mattered**
(`Board/limb_update_flash.c`): programming is by 8-byte double word, once
per erase (so a retried chunk is detected by comparing and skipped rather
than reprogrammed); erase is per 2 KB page; and the instruction/data caches
are on at reset and must be reset after any erase/program or a read-back can
return the pre-write bytes.

**Verified on the board** (all with the app running from APP_LOWER):
- `limb-selftest` — Begin / 8 x 1 KiB Chunk / chunk retry / End through the
  real receiver with a synthetic 8 KiB image, no UART: flash read-back
  matches, whole-image CRC32 passes, UPDATE_META cleared afterward.
- Boot stub, accept path: a different valid image staged in APP_UPPER with a
  pending record was validated, copied over APP_LOWER, re-verified
  (47,572 bytes identical over SWD), the record cleared, and the new image
  booted (its build banner appeared).
- Boot stub, reject path: the same image with one byte flipped and a record
  that still matched its header — stub rejected it, cleared the record,
  booted the old image untouched.
- UART path at 1,000,000 baud with no controller: `limb-loopback` (USART1
  single-wire mode) runs a PING through TX -> RX -> DMA ring -> IDLE ->
  `limb_bus_feed_rx` -> node dispatch (`frames_ok=1`), then pushes 3000
  bytes through the 2048 B ring: `rx_total` exactly 3000, no overruns,
  half/full/wrap interrupts and consumer wrap handling all correct.

**Not yet verified: a real controller-to-G431 transfer** (needs the wires
from the NanoR4 to PA9/PA10; the bench was being soldered at the time).

**Measured, and a problem to expect.** Erasing a page takes **22 ms**
(60 KB slot: ~0.66 s, background, only when dirty); programming takes
**10.96 ms per KiB** (`limb-selftest`, 8 chunks, measured around each
`limb_bus_update_chunk()`). The F446 programmed at ~9 ms/KiB, so the node
kept pace with 1M's 10.37 ms/KiB of wire time (§9.14). The G431 does not:
it is ~6% *slower* than the wire before any frame-assembly cost, and a
single-bank flash stalls every fetch — ISRs included — while it programs.
The DMA keeps filling the 2048 B ring regardless, but the pipelined sender
(§9.8) does not wait for acks, so the backlog grows by roughly 60-90 B per
chunk and the ring should lap — silently losing bytes, caught only by END's
CRC — somewhere in the first half of a 47-chunk image. **That is a
prediction from these numbers, not a measurement**; it needs the wired
transfer to confirm. Ways out, none built: run updates at 500,000 baud
(20.8 ms of wire per chunk vs ~11 ms of programming, ~1.0 s for 47 KiB);
or have the sender wait for each chunk's ack, which the node sends after
programming (~21 ms per chunk, also ~1.0 s); or try the part's fast
(row) programming mode, which was not looked at. Either of the first two
costs about the same ~1 s, against the ~0.5 s the wire alone would take.

**Pins and wiring.** Limb bus: USART1 on PA9 (TX, header D1) and PA10 (RX,
D0), 3.3 V logic, common ground — same pins as the F446 bench node, so the
NanoR4's existing TX/RX jumpers move over unchanged. CLI: the ST-LINK
virtual COM port, USART2 on PA2/PA3 (a first attempt used PA15 for RX from
memory of other Nucleo-32 boards; on this one it is PA3 — confirmed by
getting no input on PA15 and a working CLI on PA3). LED LD2 is PB8.

### 9.16 Receiver-paced transfer: the G431 overrun, fixed in the protocol

**The failure (2026-11-03).** §9.15 predicted that an ack-less 1 Mbaud stream
would outrun the G431's flash (~11 ms/KiB programming vs 10.4 ms/KiB on the
wire). The first real transfer confirmed it: a 16 KiB `limb-fw-size` lapped
the 2 KiB DMA ring (`frames_bad` 762, `maint_bad` 57 on the node, 8 of 16
acks, END timed out) even though the UART itself reported `ore=0` and every
byte arrived. Two protocol weaknesses turned a ring lap into a dead transfer:
the frame assembler discarded a whole frame on a CRC failure (so one lost
region swallowed the good frames behind it), and nothing let the node say how
fast it could be fed.

**The fix is in the protocol, not in one board** (Protocol §8.5):

- the node advertises `window` and `chunk_us` in its BEGIN ack and STATUS reply
  (G431: window 2, 11.5 ms; a board that says nothing gets stop-and-wait);
- every ack echoes the chunk offset, so a window larger than 1 is unambiguous;
- the assembler drops one byte, not the frame, on a CRC failure and rescans;
- a failed END keeps the session open; `MAINT_FW_STATUS` returns the node's
  received-chunk bitmap so only the holes are resent;
- the sender (`Robot/io/limb_bus/limb_bus_update_sender.c`) resends at once when
  a later chunk is acked first (loss), falls back to timeouts otherwise, and
  after any loss goes to window 1 and doubles back up.

**Measured, host simulation** (`Robot/io/limb_bus/test`, real code, 1 Mbaud wire,
2 KiB ring, 11 ms/KiB program, 22 ms/page erase, 36 KiB image): clean 407 ms;
one lost or corrupted chunk or ack 428 ms (+21 ms, no timeout needed); last
chunk or last ack lost 717 ms (one 300 ms timeout); a node that overstates its
window (8) still ends with the identical image after a fast resend; a spurious
ack leaves a hole that END reports and STATUS repairs; a silent node fails with
`NO_ANSWER` after about 1.8 s; the assembler delivers the good frames behind a
truncated frame and behind garbage.

**Measured, hardware** (NanoR4 -> NUCLEO-G431KB, 1 Mbaud, node window 2):

| image | slot state | time | note |
|---|---|---|---|
| 4 KiB synthetic | pre-erased | 129-134 ms | 0 timeouts/resends/repairs |
| 16 KiB | dirty (BEGIN erases) | 420 ms | same transfer that failed before |
| 36 KiB | dirty (BEGIN erases) | 887 ms | ~400 ms of that is the 18-page erase |
| 36 KiB | pre-erased | **463 ms (77 KiB/s)** | programming-bound: 36 x ~11.5 ms |

The node's counters after the runs show `maint_bad=0` and `ore=0`. Not yet
exercised on hardware: injected loss (the host simulation covers it), the
broadcast flow, and the F446 node (it advertises no limits yet, so it gets
window 1 until its board sets `window`/`chunk_us`).
