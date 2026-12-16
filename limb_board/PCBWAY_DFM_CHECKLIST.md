# PCBWay submission checklist — lessons from the full_robot_panel order

Retrospective on everything PCBWay's review caught across the `full_robot_panel`
order (Dec 2026), written down so the next board/panel submission catches these
*before* PCBWay's reviewer has to, not after. Every item below was a real,
distinct round-trip on this order — see `limb_board/panel/fab_output/README.txt`
("Rev note" / "BOM format note" entries) and this project's git history for the
full detail on each.

## What actually went wrong, round by round

1. **V-cut lines on a non-standard layer, wrong panel shape.** A 4x3 grid of
   limb boards next to the body board put V-cut lines on `Cmts.User` that only
   ran the width of the limb-board block — no matching full-panel-width seam,
   so PCBWay's auto-recognition (which only trusts `Edge.Cuts`) couldn't act on
   them. Fix was a panel re-layout (single row), not just a note.
2. **Soldermask dam too tight for a fine-pitch part.** A <0.19mm gap between
   adjacent pads on one footprint (XSON-8, 0.3mm pitch) was under the fab's
   soldermask-dam floor. Fixed by swapping to a wider-pitch package variant of
   the *same part* (same pinout, confirmed against the datasheet), not by
   asking the fab to omit mask there.
3. **Duplicate reference designators, twice, from two different causes.**
   First: the panelization scripts had reference-renaming disabled entirely,
   so all 12 copies shared literal refs. Second, *after* that fix: a handful of
   footprints with a **blank original reference** (bare mechanical holes, a
   bare wire-solder pad) collapsed to an identical literal string once the
   per-copy rename pattern was applied to "nothing" — these had no reference
   to begin with, so nothing had ever named them.
4. **Our own BOM format was ambiguous, not wrong.** A custom-generated BOM
   carried two differently-scoped quantity columns ("per board" and "total in
   panel") next to a Designators list that can only ever match the *total*
   one. Every number was individually correct; the two-column layout still
   read as a mismatch.
5. **Generic/no-exact-part BOM entries silently assumed package compatibility
   that didn't hold.** Several components were left as a generic value (e.g.
   "any industry-standard Zener") to give the fab sourcing flexibility. For
   two of them, the fab's proposed real part came in a *different* package
   than our footprint (SOD-323 vs SOD-323F) — close enough to look
   interchangeable, not close enough to actually fit. One fuse had no
   candidate part named at all and also turned out to need a voltage rating
   (24V, for the 20V bus it's in series with) that most same-footprint parts
   in that current rating don't meet.
6. **(rc_car order, Dec 2026) A hand-built BOM-quote-template spreadsheet
   silently dropped two components.** `rc_car_BOM_PCBWay.xlsx` had two rows
   (R10, R12) where the Item # column was filled in but every other column —
   Designator included — was blank, so PCBWay's quote simply never priced or
   sourced those two parts. Both resistors existed in the real, live BOM
   (`rc_car_BOM.csv`); they just never made it into the hand-built xlsx. This
   is the same failure shape as item 3's blank-reference case, one level up:
   a *generation* step silently skipped rows instead of a *rename* step
   silently collapsing them. Caught only by counting rows in the fab's
   returned review against the live BOM's row count and noticing a mismatch.
7. **(found retroactively, Dec 2026, not a PCBWay catch) Via holes landing
   inside a pad's solder-paste opening, same net.** Neither KiCad's DRC nor a
   custom `.kicad_dru` rule can see this — KiCad's clearance check treats
   touching same-net copper as "connected," not a violation (confirmed
   empirically: a rule conditioned on `A.Type == 'Via' && B.Type == 'Pad'`
   produced zero hits against a synthetic same-net via-on-pad case).
   `check_via_on_pad.py` (next to this file) checks for it directly from the
   pad/via geometry instead, matched to this project's own real ground truth
   (see the "Via-in-pad note" above): it tests the via's *hole* against the
   pad's *paste* opening specifically, not bare copper, and skips DNP
   footprints and pads with no paste layer at all — exactly why PCBWay waved
   off the Body-A2 hit as N/A (that pad has no paste layer, period) while
   Q4's was real (fixed by moving the via off the pad). A first, cruder
   hole-vs-copper version of this script over-reported badly (78 hits, mostly
   vias merely brushing a neighboring pad's copper edge — normal tight
   routing, not a real concern).
   Running the corrected version against both boards actually sent to a fab:
   `sma_node_lite.kicad_pcb` has 2 distinct spots whose hole sits inside a
   paste opening (C4 pad 2 and C6 pad 2, both same-net), each showing up 12x
   in `full_robot_panel.kicad_pcb` (once per limb-board copy), plus 2 more
   specific to the body board (Q101 pad 2, Q601 pad 3); `rc_car.kicad_pcb`
   has one, at U1 pad 2 (PACK_GND). **None of these were ever flagged by
   PCBWay** (only Q4 and A2 were, and both are accounted for above) — these
   boards are not to be changed, full stop.
   But that's not the same as these spots being *confirmed safe* — checked
   Q4's actual pre-fix position via the sma_node_lite `.history` folder's own
   commit trail (and re-ran this script against that historical snapshot
   directly, not just eyeballed coordinates): Q4's hole sat 0.64mm from its
   pad's center right before the fix, moved to 0.8mm right after. C4 (0.47mm)
   and C6 (0.446mm) are *both closer to their pad's center than Q4 ever was*,
   on a *smaller* pad (0.56x0.62mm vs Q4's 1.475x0.6mm) — so there's no
   geometric line separating "the kind of overlap PCBWay flags" from "the
   kind it doesn't." The more likely explanation is PCBWay's review isn't
   exhaustive across a 12-up panel, not that C4/C6-style overlap is
   inherently fine. Treat a hit on an *existing, already-shipped* board as
   "known, unflagged by the fab, left alone by instruction" — not as proof
   the check is over-sensitive. Treat the same hit on *any new* via/pad
   placement as a real thing to fix before submission, same as Q4 was.

## Checklist — run this before the *first* submission of any future board/panel

- [ ] **Non-standard fab layers:** if anything (V-score, special markings) isn't
  on a layer the fab auto-recognizes (`Edge.Cuts` for outline), say so
  explicitly in the order notes, and confirm every such line actually spans a
  real, continuous cut path across the whole panel — not just the sub-block it
  was drawn for.
- [ ] **Fine-pitch/tight-clearance footprints:** check the tightest pad-to-pad
  gap on the board against the fab's stated soldermask-dam and clearance
  minimums *before* submitting, not after a reject. If a part has a
  wider-pitch package variant with the same pinout, prefer it going in rather
  than fixing it after a flag.
- [ ] **Reference-designator uniqueness, including edge cases:** after any
  panelization or bulk-rename pass, audit every footprint's reference for
  uniqueness directly (don't trust that a rename pattern "must have" worked).
  Specifically check for footprints with an **empty original reference**
  (mechanical-only parts, bare solder pads) — a string-substitution rename
  pattern applied to an empty string collapses silently and won't show up as
  an obviously-wrong name.
- [ ] **BOM format matches the fab's own template**, not an equivalent-but-
  different scheme of your own — same column names where the fab names one
  (e.g. `*Qty`), and never two columns that could both plausibly be read
  against the same Designators list. If in doubt, generate fewer columns, not
  more.
- [ ] **Every generic/no-exact-part BOM line gets its footprint checked against
  a real candidate part, not assumed compatible.** For each value left generic
  for sourcing flexibility: find at least one real manufacturer part that (a)
  matches the exact footprint already on the board, not just "the same named
  package family" (SOD-323 and SOD-323F are not the same footprint), and (b)
  meets every real electrical constraint the part sits under on *this* board
  (voltage/current rating against the actual net it's on, not just the
  schematic's bare value) — check this against the design notes/reference
  docs for that board, not just the component's printed value. Pin that part
  number in the BOM if a real match exists; if none exists, say so explicitly
  in the order notes rather than leaving the field blank for the fab to guess.
- [ ] **Row count of any generated/hand-built quote spreadsheet matches the
  live BOM, component for component.** Before sending any BOM-quote-template
  file (xlsx, csv, or otherwise) to a fab, count its populated component rows
  and diff its designator list against the live BOM export — don't just
  spot-check a few rows. A row with some columns filled and others blank
  (especially Designator) is a dropped component, not a formatting quirk.
- [ ] **Via-hole-in-pad check.** Run `check_via_on_pad.py` (same directory as
  this file) against the exact board/panel file being submitted, using
  KiCad's own bundled Python (not the system one — see the script's own
  header for the exact command). It flags a via hole landing inside a pad's
  *paste* opening on its own net — the thing PCBWay actually cares about —
  not mere copper-to-copper proximity. On an *existing, already-shipped*
  board, a hit there that the fab never flagged stays as-is (see item 7
  above) — but don't read that as proof it's safe; PCBWay's own review
  turned out not to be exhaustive across a 12-up panel. On *any new*
  via/pad placement, fix every hit this reports before submitting — one of
  the two real catches on this order (Q4) was exactly this, at a smaller
  overlap than several spots the fab's review happened to miss.

Updating this file with new entries after future review rounds (on this or any
other board) is expected — it's a running list, not a one-time pass.
