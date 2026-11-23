full_robot_panel -- gerbers + drill for PCBWay

Board: 226.9 x 70.5mm, 2-layer, 0.6mm thickness. 1 limb_controller body
board (rotated 90 deg) + a single row of 12 sma_node_lite limb boards
(each also rotated 90 deg), panelized with a 12mm tooling rail (fiducials
+ tooling holes to PCBWay's own spec).

Rev note: this panel used to be a 4x3 grid of limb boards next to the
body board (188.3 x 84.6mm). PCBWay's file review rejected that layout's
V-cut lines -- see the order note below for why, and why rotating to a
single row fixes it.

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

BOM note -- Part Number column is mostly blank:
  Only U3 (74LVC2G126GN,115, Nexperia) has a manufacturer part number
  recorded in the source schematics; sma_node_lite's other 41 line items
  and all 120 of limb_controller's were designed by Value only (e.g.
  "1uF", "10k", but also specific-enough values like "AO3400A",
  "STM32G431KBTx", "TLV70033" that are themselves de facto part numbers
  for those active parts). Generic passives (R/C by value+package) are
  usually fine for PCBWay's own catalog sourcing without an exact MPN;
  anything else, confirm with PCBWay during their file review before
  the order is placed, or fill in the Part Number column by hand first.

Centroid file note:
  Includes the fiducial and tooling-hole footprints (normal -- PnP
  vision systems use these for alignment); A1 (DNP) is correctly absent.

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

Soldermask note (from PCBWay's file review): they flagged a <0.19mm gap
  between adjacent pads of U3 (74LVC2G126GN, a 2-gate buffer in a
  fine-pitch package) as too tight for a soldermask dam between them.
  U3's pad pitch is fixed by the physical IC package, not something we
  can widen without swapping to a different part/footprint, so the
  answer to their question is: please do NOT add soldermask ink between
  U3's adjacent pads (remove the dam / let that area print as open
  copper window) rather than widening the spacing. This is standard
  practice for fine-pitch parts and does not need a new gerber file --
  just confirm it in their system when you reply.

Also confirm on PCBWay's order form (not fixed by this file):
  - Board type: "Panel by Customer", 2 different designs in panel
  - Thickness: 0.6mm (matches the stackup baked into the gerber job file)
  - Min track/spacing: 4/4mil (both source boards -- sma_node_lite and
    limb_controller -- and this combined panel are verified clear of
    the 4/4mil (0.1016mm) floor everywhere via `kicad-cli pcb drc`
    forced to that clearance; previously this panel needed the
    pricier 3/3mil tier before sma_node_lite's tight nets were
    re-routed)
  - copper weight / surface finish
  - 1x assembly of the body board region only (A1, the Arduino Nano
    RP2040 Connect, is marked DNP -- it will be hand-mounted after
    assembly, not placed by PCBWay)
