full_robot_panel -- gerbers + drill for PCBWay

Board: 226.9 x 70.5mm, 2-layer, 0.6mm thickness. 1 limb_controller body
board (rotated 90 deg) + a single row of 12 sma_node_lite limb boards
(each also rotated 90 deg), panelized with a 12mm tooling rail (fiducials
+ tooling holes to PCBWay's own spec).

Rev note: this panel used to be a 4x3 grid of limb boards next to the
body board (188.3 x 84.6mm). PCBWay's file review rejected that layout's
V-cut lines -- see the order note below for why, and why rotating to a
single row fixes it.

Rev note 2: rebuilt again after sma_node_lite's routing was finished
(its GND copper pour, lost when it was ripped up mid-layout, was
rebuilt to match the final board outline) and after PCBWay's second
review round flagged the BOM format and a second tight-pad-pitch part
-- see the BOM and soldermask notes below. Verified via `kicad-cli pcb
drc --refill-zones`: 0 violations, 0 unconnected, at the board's native
clearance.

Rev note 3 (reference designators now panel-unique): PCBWay's BOM
quote review flagged nearly every line as "duplicated designator".
Root cause: the panel scripts (build_limb_subpanel.py, build_panel.py)
had deliberately disabled KiCad/KiKit's normal per-copy reference
renaming, so all 12 limb boards shared literal refs (C1, D1, Q1, R1,
U1, U2...) and the body board reused the same ref names again --
13 physical components could all be silkscreened "C1". Not a
placement risk (pick-and-place uses the centroid file's X/Y, not ref
text) but a real source of BOM/QC/rework ambiguity, and the direct
cause of PCBWay's flood of flags. Fixed by re-enabling per-copy
renaming: limb board copies are now Board_0-xxx .. Board_11-xxx, body
board is Body-xxx (matches the net-renaming convention already used
for nets). full_robot_panel.kicad_dru's courtyard-scoped relief rules
(for U2/U3's fine-pitch escape routing) were updated to match the new
names -- they were the reason refs were left unprefixed in the first
place; their conditions now reference the prefixed names directly.
Printed reference text was hidden panel-wide (SetVisible(False) on
every footprint's Reference field in build_panel.py) rather than
fighting text-size overlap: "Board_0-C1" measures ~9.5mm wide at this
footprint's normal silkscreen text size, many times a 0603's own
1.6mm body -- common practice on a panel this dense. BOM and centroid
now carry full, unique designator lists per consolidated row (e.g.
"Board_0-C1, Board_1-C1, ..., Board_11-C1" for one C1,C2-style row) --
verbose by design, since the point was to make every physical
component's identity unambiguous. BOM is now regenerated directly from
the live panel file (fab_output/../gen_bom_from_panel.py-style script,
not hand-patched from a stale export) -- this also fixed a stale
Package field for D2 (sma_node_lite) that said SOD-123 when the real
footprint has been SOD-323 since the U3-swap round; PCBWay's "package
mismatch" flag on D2/BAT54 was partly a reaction to that error, not
their own catalog default. Verified via `kicad-cli pcb drc
--refill-zones`: 0 violations, 0 unconnected.

Rev note 4 (fixed a second, independent duplicate-designator source):
  PCBWay's quote message flagged repeated designators again after Rev
  note 3's fix -- correctly: Rev note 3 only fixed the real component
  refs (U1, C1, R5...). It missed 3 footprints per sma_node_lite copy
  that had a *blank* Reference field in the source board itself (not a
  panel-renaming bug) -- 2 non-plated locating holes with no net, and
  1 real wire-solder tap pad on net /BUS+ (same family as J1/J2, just
  missing a name). Board_{n}-{orig} rename on an empty orig collapses
  to the literal string "Board_0-", "Board_1-", etc. -- so each of the
  12 limb-board copies had 3 identical "Board_N-" rows in the centroid
  (pick-and-place) file, 36 duplicates total, exactly what a P&P
  machine can't resolve. Fixed at the source (sma_node_lite.kicad_pcb):
  the wire-solder pad is now named J3 (kept in the centroid, dropped
  from the BOM like J1/J2, since it's a bare pad, not a stocked part);
  the two locating holes are now named REF** with
  exclude_from_pos_files + exclude_from_bom set, matching exactly how
  limb_controller's own 6 mounting holes are already handled -- so
  they no longer appear in either file at all, duplicates included.
  Verified by diffing every designator string in the regenerated
  centroid file: fully unique, 0 repeats, across all 573 rows.
  `kicad-cli pcb drc --refill-zones`: 0 violations, 0 unconnected.

Files:
  full_robot_panel-F_Cu.gtl / B_Cu.gbl       copper layers
  full_robot_panel-F_Mask.gts / B_Mask.gbs   soldermask
  full_robot_panel-F_Silkscreen.gto / B_Silkscreen.gbo
  full_robot_panel-Edge_Cuts.gm1             board outline
  full_robot_panel-User_Comments.gbr         V-SCORE lines -- see note below
  full_robot_panel-PTH.drl / NPTH.drl        drill files (plated / non-plated)
  full_robot_panel-job.gbrjob                gerber job file
  full_robot_panel_centroid.csv               Centroid / pick-and-place file (upload to "Upload Centroid file")
  full_robot_panel_BOM.csv                    Bill of materials (upload to "Upload Parts List (BOM)")

BOM note -- Part Number column (updated after PCBWay's "unable to quote
  without part numbers" reply): filled in Part Number/Manufacturer for
  every semiconductor and connector line item. Generic passives (R/C by
  value+package) are intentionally left blank -- standard CM practice,
  PCBWay sources these from their own stock by value/package, no exact
  MPN exists or is needed. Two items got real fixes, not just BOM text:
    - U2 on sma_node_lite was "STM32G431KBTx" (wildcard, not orderable).
      Confirmed with the customer: -40 to 85C grade. Now STM32G431KBT6
      everywhere (schematic, PCB, BOM).
    - U1/U2 (MCP4728) on limb_controller share one I2C bus (/SDA,/SCL)
      but MCP4728 has no address pins -- it needs two different
      factory-programmed-address parts to coexist (confirmed against
      the design notes already in the schematic: "MCP4728 have I2C
      addresses settable in internal EEPROM... ordered from the factory
      with different eeprom address settings"). U1 -> MCP4728A0-E/UN,
      U2 -> MCP4728A1-E/UN, in schematic/PCB/BOM. This BOM row is now
      two line items instead of one.
  Round 3 (PCBWay's spreadsheet review, their column M -> our column N):
  resolved every remaining "incomplete part number" and package-mismatch
  flag with an exact orderable part:
    - D2 (sma_node_lite), BAT54: our BOM said SOD-123 (stale -- see the
      ref-renaming note above), PCBWay's catalog defaulted to SOT-23,
      the real footprint is SOD-323. Now Nexperia BAT54J,115 / SOD-323.
    - D1 (limb_controller), MM3Z12V: no manufacturer sells a bare
      "MM3Z12V" -- it needs a tolerance suffix. Confirmed +-5% with the
      customer: now onsemi MM3Z12VC.
    - U1 (sma_node_lite), TLV70033 -> TLV70033DDCT (TI, SOT-23-5 order
      code). U1 (limb_controller), DMP3013SFV -> DMP3013SFV-7 (Diodes
      Inc, reel suffix). U101/U201/.../U601, INA180A3 -> INA180A3IDBVR.
      U102/U202/.../U602, LMV331 -> LMV331IDBVR (TI, SOT-23-5 order
      codes).
    - J1 (limb_controller), PWR_IN_UART header -> Molex 0022284045
      (generic 1x4 2.54mm through-hole header).
    - R5 (sma_node_lite), "0.5" 1206 current-shunt, and C1
      (limb_controller), "470u 35V" electrolytic: customer had no SMD
      source on hand (bench parts were through-hole). Suggested and
      confirmed compatible substitutes -- Stackpole CSR1206FKR500
      (0.5ohm, 1%, 1206 current-sense) and Panasonic EEE-FK1V471SL
      (470uF, 35V, 10x10.5mm can) respectively.
  One item still needs a decision before ordering:
    - The "1R" Kelvin-sense shunt resistors (R105/R205/.../R605,
      limb_controller:R_1206_Kelvin) are a custom 4-terminal land, not
      a generic 2-terminal 1206 -- PCBWay's catalog sourcing likely
      won't match this automatically; no Part Number filled in, flag
      it back to them for confirmation.
  Already decided, left generic on purpose: the 6 fuses (F101.../F601,
  "1.5A hold", 1206) are under-specified for ordering (no trip
  current/voltage/manufacturer) and the customer had no source on hand
  -- PCBWay asked to propose a matching 1206, 1.5A-hold part for
  approval rather than guessing one here.
  Also dropped from the BOM (no footprint/no purchasable part -- bare
  solder pads or mechanical features, not components): J1/J2 ("Bus
  In"/"Bus Out" wire pads) and TP1/TP2 (test points) on sma_node_lite,
  the 6 mounting holes on limb_controller, and FLG1/FLG2 (PWR_FLAG, no
  PCB footprint) previously.

Rev note 5 (bus-speed fix from the breadboard bring-up session, 2026-12-05):
  two value-only resistor changes on the body board, bench-validated on a
  breadboard copy of the front end before this order -- R102-family (gate
  pull-up to VIND, R_0402) 100k -> 4.7k, R104-family (TX bleed, R_0805)
  4.7k -> 2.2k, all 6 limb channels. Took the limb-bus forward path from
  ~62.5 kbaud to 250 kbaud clean on the bench. Same footprints, no layout
  change -- see limb_controller/reference/body_controller_modular_brain_
  2026-11-09.md for the full writeup and the still-open firmware TODO
  (parking the comparator threshold during transmit). Rebuilt the panel,
  re-applied the DRU prefix fix (unchanged from the committed version --
  this rebuild didn't touch the prefixed conditions), regenerated gerbers/
  drill/centroid/BOM. `kicad-cli pcb drc --refill-zones`: 0 violations, 0
  unconnected, both on limb_controller standalone and the full panel.

BOM format note (per PCBWay's request): originally one row per reference
  designator (162 rows). Re-exported with designators of the same part
  (same Board + Value + Package + Part Number) combined into a single
  row, e.g. "C1, C2" instead of two separate 1uF/0603 rows -- 44 rows
  now (47 after the first consolidation, -4 dropped bare-pad rows, +1
  from splitting MCP4728 into its two address variants).

BOM format note 2 (PCBWay flagged "number of designators does not match
  quantity"): the file used to carry two quantity columns, "Qty per
  board" and "Qty total in panel". The Designators column always lists
  every instance in the whole panel, so it can only ever equal the
  *total* figure -- reading it against the *per-board* one (6 limb-board
  rows show e.g. Qty per board=1 next to a 12-designator list) looks
  like a mismatch even though both numbers were individually correct.
  Removed the per-board column; there is now a single "Qty" column
  (matching PCBWay's own template field name) that always equals
  len(Designators) exactly -- verified for all 44 rows, 0 mismatches.

BOM format note 3 (PCBWay's 3rd review round -- part-number/package fixes
  and one missing part number): three BOM rows carried either a generic
  value with no real manufacturer part, or a part number that doesn't
  match this design's footprint. PCBWay's reviewer caught all three by
  naming the actual package their proposed source part uses.
  - BAT54 (Board_x-D2, SOD-323 footprint): was listed as Nexperia
    BAT54J,115, which Nexperia's own product page packages as SOD-323F,
    not SOD-323. Changed to Nexperia BAT54HGWX -- same single-diode
    Schottky part, same 30V/200mA rating, actually in SOD-323.
  - MM3Z9V1 on the body board only (Body-D101..D601, SOD-323F
    footprint): was left generic ("Any industry-standard Zener"), and
    PCBWay's proposed brand (先科/ST) for a bare MM3Z9V1 is SOD-323, not
    SOD-323F. Changed to onsemi MM3Z9V1C (SOD-323F, same 5% tolerance
    class already used for the body board's MM3Z12VC). The *limb* board's
    MM3Z9V1 (Board_x-D1, SOD-323 footprint) is a separate BOM row and was
    not touched -- PCBWay's proposed SOD-323 part for that one already
    matches, no mismatch there.
  - Fuses (Body-F101..F601, 1206, "1.5A hold"): PCBWay asked for an exact
    part number instead of a bare value -- had none on file. This fuse is
    in series with the 20V limb bus (see
    limb_board/limb_controller/reference/body_controller_modular_brain_2026-11-09.md),
    and every 1206-package, 1.5A-hold PPTC found from Littelfuse or Bourns
    tops out around 12V, too low for that rail. Specified LUTE
    1206L150/24NR (24V, 1.5A hold, 1206, LCSC C20627120) instead -- the
    only 1206/1.5A-hold part found rated above 20V. Smaller brand than
    the rest of this BOM; flagged to the customer rather than assumed.

Centroid file note:
  Includes the panel-level fiducial and tooling-hole footprints (normal
  -- PnP vision systems use these for alignment) and J3 on every limb
  board (real wire-solder tap pad, see Rev note 4). Does NOT include
  limb_controller's 6 mounting holes or sma_node_lite's 2 per-copy
  locating holes (24 total) -- both are mechanical-only and explicitly
  excluded from pos files. A1 (DNP) is correctly absent. Every
  designator in this file is now unique -- verified directly, not
  assumed.

IMPORTANT -- order note for PCBWay (V-cut, revised per their file review):
  The lines on full_robot_panel-User_Comments.gbr (KiCad's Cmts.User /
  User.Comments layer) are V-score cuts, not silkscreen or drawing marks.
  There are 11 lines, all running the full panel HEIGHT, dividing the
  internal 1x12 limb-board row into 12 individual boards. This is not a
  layer PCBWay auto-recognizes as V-score the way Edge.Cuts is
  auto-recognized as the outline -- flag it explicitly in the order
  remarks when uploading, e.g.:

    "Please V-score along the lines on the included User Comments
    layer (full_robot_panel-User_Comments.gbr) -- 11 lines dividing
    the internal 12-board row into individual boards. All other
    board-to-board seams (frame, body-board-to-limb-row) are
    mousebite tabs, already in the drill data. Please depanelize
    fully before shipping (both the V-scored seams and the
    mousebite/frame seams) -- board is thin (0.6mm), would rather
    not snap the tabs by hand. If full depaneling isn't covered by
    your free/standard service for the mousebite seams, please
    quote that separately before proceeding."

  Why the previous file's V-cuts didn't work: that layout was a 4x3 grid
  of limb boards next to the body board, so 3 of its 5 V-cut lines only
  ran the width of the limb-board block, not the full panel -- there was
  no matching seam on the body-board side for a full-panel-width blade
  pass to run into. This revision rotates every limb board 90 deg and
  lays all 12 out in a single row instead of a grid, so every internal
  cut is now a full-panel-HEIGHT line with nothing else in its path (the
  body board sits in a completely separate column), the same kind of cut
  that worked fine in the previous file's 2 column lines.

Soldermask note (from PCBWay's 1st review round, fixed in this file): they
  flagged a <0.19mm gap between adjacent pads of U3 as too tight for a
  soldermask dam between them. Rather than asking them to omit
  soldermask ink there, U3 has been swapped from 74LVC2G126GN,115
  (package SOT1116/XSON8, ~0.3mm pad pitch) to 74LVC2G126GT,115 (package
  SOT833-1/XSON8, 0.5mm pad pitch) -- same part, same pinout (confirmed
  against Nexperia's datasheet; footprint-only change, no schematic
  edit), nearly double the pad spacing. Resulting pad-to-pad gap is
  0.25mm, comfortably clear of the 0.19mm floor.

Soldermask note 2 (from PCBWay's 2nd review round, NOT fixed in this
  file -- reply needed): their screenshot's "DX=0.15,DY=0,D=0.15" marker
  is on U1/U2 (limb_controller body board, 2x), MCP4728 quad DACs in the
  stock KiCad footprint Package_SO:MSOP-10_3x3mm_P0.5mm. The 0.15mm
  pad-to-pad gap is inherent to that standard 0.5mm-pitch MSOP-10
  footprint (1.5x0.35mm pads at 0.5mm pitch -> 0.15mm gap) -- unlike U3,
  MCP4728 isn't offered in any wider-pitch package, so there's no
  footprint swap available here. Take PCBWay's offered fix instead: ask
  them to omit soldermask ink between U1's and U2's pads (routine for
  0.5mm-pitch gull-wing parts, not a functional risk).

Via-in-pad note (from PCBWay's 2nd review round): their via-in-pad warning
  covered two spots. Q4 pad 2 (AO3401A load-switch FET, net /BUS+, same spot
  on all 12 limb boards) was a real one -- moved the via just outside the
  pad in sma_node_lite.kicad_pcb instead of asking for resin fill; 0 DRC
  violations after the move. The other spot (A2 pad 4 on limb_controller,
  the Arduino Nano RP2040 Connect's castellated GND pad) is on a DNP part
  that's hand-mounted after assembly, so PCBWay never stencils paste or
  reflows it there -- no fill needed, flag this one back to them as N/A.

V-cut direction note (from PCBWay's 2nd review round): they asked to
  confirm the internal V-cuts run straight top-to-bottom (their red
  annotation), not at an angle/partial (their green annotation). Yes,
  confirmed -- all 11 internal lines are straight, full-panel-height
  verticals; see the V-cut order note above for the layout reasoning.

Also confirm on PCBWay's order form (not fixed by this file):
  - Board type: "Panel by Customer", 2 different designs in panel
  - Thickness: 0.6mm (matches the stackup baked into the gerber job file)
  - Min track/spacing: both source boards' Default netclass clearance is
    exactly 0.1mm (~3.94mil), not 4mil (0.1016mm) -- say "0.1mm" to
    PCBWay rather than "4mil" so the numbers don't need reconciling;
    `kicad-cli pcb drc` forced to the literal 0.1016mm floor now finds
    ~500 violations across the finished-routing panel, every one of
    them exactly this 1.6-micron rounding gap (actual 0.1000mm vs
    required 0.1016mm), not a real clearance problem. 0 violations at
    the board's own native (0.1mm) clearance.
  - copper weight / surface finish
  - 1x assembly of the body board region only (A1, the Arduino Nano
    RP2040 Connect, is marked DNP -- it will be hand-mounted after
    assembly, not placed by PCBWay)
