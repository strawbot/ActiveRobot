#!/usr/bin/env python3
import pcbnew
from kikit.panelize import Panel, fromMm, BasicGridPosition

SCRATCH = '/private/tmp/claude-503/-Users-robchapm-TimbreWorks-Projext-ActiveRobot/f8dd1c94-aa4c-40ac-a1ec-13f250b8e4c6/scratchpad'
SMA = '/Users/robchapm/TimbreWorks/Projext/ActiveRobot/limb_board/sma_node_lite/sma_node_lite.kicad_pcb'
OUT = f'{SCRATCH}/limb_subpanel_12.kicad_pcb'
# Single row of 12, each board rotated 90 degrees, instead of a 4x3 grid.
# PCBWay's DFM review rejected the old 4x3 layout's 3 row-divider V-cuts: a
# V-score blade runs the full combined-panel width in one pass, and those
# lines only spanned this limb subpanel, not the body board appended beside
# it (no matching seam there for the blade to run into). A 1x12 row has only
# vertical internal seams, each of which already needs to span only the
# panel's full HEIGHT -- same as the (already-fine) column cuts in the old
# layout -- so every internal cut here is the kind PCBWay can actually score.
ROWS, COLS = 1, 12
ROTATION = pcbnew.EDA_ANGLE(90, pcbnew.DEGREES_T)

panel = Panel(OUT)
src = pcbnew.LoadBoard(SMA)
panel.inheritCopperLayers(src)
panel.inheritDesignSettings(src)
panel.inheritProperties(src)
panel.inheritTitleBlock(src)

sourceArea = Panel.locateBoard(SMA)

placer = BasicGridPosition(horSpace=0, verSpace=0)
substrates = panel.makeGrid(
    boardfile=SMA, sourceArea=sourceArea, rows=ROWS, cols=COLS,
    destination=pcbnew.VECTOR2I(0, 0), placer=placer, rotation=ROTATION,
    # Prefix refs per copy (KiKit's own default pattern) so all 12 limb
    # boards don't share literal reference text with each other or with
    # the body board -- that collision was flooding PCBWay's BOM review
    # with "duplicated designator" flags. This used to be left as
    # '{orig}' because sma_node_lite.kicad_dru's courtyard-scoped relief
    # rules were keyed on bare "U2"/"U3"; full_robot_panel.kicad_dru has
    # now been updated to match the prefixed names instead (see its
    # Board_N-* rules), so that tradeoff no longer applies.
    refRenamePattern='Board_{n}-{orig}')
print("placed", len(substrates), "limb board copies")

panel.buildPartitionLineFromBB([])

# buildFullTabs() merges the touching board rectangles into one continuous
# substrate (needed for a single clean outline) -- its *returned* cut lines
# are discarded: for a handful of the row-divider seams they come out a
# hair off-axis (~0.1mm over the board width), a KiKit geometry-extraction
# quirk at zero-gap seams, not a real feature of the boards. The row/column
# boundaries are plain grid arithmetic, so compute them directly instead.
panel.buildFullTabs(cutoutDepth=fromMm(1), patchCorners=True)

minx, miny, maxx, maxy = substrates[0].bounds()
boardW, boardH = maxx - minx, maxy - miny

rowYs = [miny + r * boardH for r in range(1, ROWS)]
colXs = [minx + c * boardW for c in range(1, COLS)]
print("row V-cuts at mm:", [y / 1e6 for y in rowYs])
print("col V-cuts at mm:", [x / 1e6 for x in colXs])

for y in rowYs:
    panel.addVCutH(round(y))
for x in colXs:
    panel.addVCutV(round(x))

if panel.hasErrors():
    for pos, msg in panel.errors:
        print("ERROR:", pos, msg)
    raise SystemExit("panel build reported errors, aborting")

panel.save()
print("saved:", OUT)
