full_robot_panel -- gerbers + drill for PCBWay

Board: 188.3 x 84.6mm, 2-layer, 0.6mm thickness. 1 limb_controller body
board + a 4x3 grid of 12 sma_node_lite limb boards, panelized with a 12mm
tooling rail (fiducials + tooling holes to PCBWay's own spec).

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

IMPORTANT -- order note for PCBWay:
  The lines on full_robot_panel-User_Comments.gbr (KiCad's Cmts.User /
  User.Comments layer) are V-score cuts, not silkscreen or drawing marks.
  There are 5 lines: 3 running the full panel width, 2 running the full
  height, dividing the internal 4x3 limb-board grid into 12 individual
  boards. This is not a layer PCBWay auto-recognizes as V-score the way
  Edge.Cuts is auto-recognized as the outline -- flag it explicitly in
  the order remarks when uploading, e.g.:

    "Please V-score along the lines on the included User Comments
    layer (full_robot_panel-User_Comments.gbr) -- 5 lines dividing
    the internal 12-board grid into individual boards. All other
    board-to-board seams (frame, body-board-to-limb-block) are
    mousebite tabs, already in the drill data. Please depanelize
    fully before shipping (both the V-scored seams and the
    mousebite/frame seams) -- board is thin (0.6mm), would rather
    not snap the tabs by hand. If full depaneling isn't covered by
    your free/standard service for the mousebite seams, please
    quote that separately before proceeding."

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
