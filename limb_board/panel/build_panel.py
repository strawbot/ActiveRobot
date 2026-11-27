#!/usr/bin/env python3
# Run build_limb_subpanel.py first to (re)generate LIMB_SUBPANEL below -- it
# builds the 4x3 grid of sma_node_lite copies with V-scored internal seams.
import json
import pcbnew
from kikit.panelize import Panel, Origin, fromMm

SCRATCH = '/private/tmp/claude-503/-Users-robchapm-TimbreWorks-Projext-ActiveRobot/f8dd1c94-aa4c-40ac-a1ec-13f250b8e4c6/scratchpad'
LIMB_SUBPANEL = f'{SCRATCH}/limb_subpanel_12.kicad_pcb'
SMA_SOURCE_PRO = '/Users/robchapm/TimbreWorks/Projext/ActiveRobot/limb_board/sma_node_lite/sma_node_lite.kicad_pro'
BODY_BOARD = '/Users/robchapm/TimbreWorks/Projext/ActiveRobot/limb_board/limb_controller/limb_controller.kicad_pcb'
BODY_SOURCE_PRO = '/Users/robchapm/TimbreWorks/Projext/ActiveRobot/limb_board/limb_controller/limb_controller.kicad_pro'
OUT = '/Users/robchapm/TimbreWorks/Projext/ActiveRobot/limb_board/panel/full_robot_panel.kicad_pcb'

panel = Panel(OUT)
panel.inheritCopperLayers(pcbnew.LoadBoard(LIMB_SUBPANEL))
panel.inheritDesignSettings(pcbnew.LoadBoard(BODY_BOARD))
panel.inheritProperties(pcbnew.LoadBoard(BODY_BOARD))
panel.inheritTitleBlock(pcbnew.LoadBoard(BODY_BOARD))

EDGE_MARGIN = fromMm(0.5)  # guard against edge-hugging copper getting clipped from sourceArea
# The limb subpanel's internal V-cuts (for the 4x3 grid) are drawn by KiKit
# with endProlongation=3mm and a label further out at textOffset+
# textProlongation=6mm past the board edge (VCutSettings defaults). A plain
# 0.5mm margin clips that geometry out of appendBoard's sourceArea, silently
# dropping the V-score lines from the combined panel -- use a wider margin
# just for the limb subpanel so the cut lines and their labels survive.
LIMB_EDGE_MARGIN = fromMm(6.5)
limb_area = Panel.locateBoard(LIMB_SUBPANEL).GetInflated(LIMB_EDGE_MARGIN)
body_area = Panel.locateBoard(BODY_BOARD).GetInflated(EDGE_MARGIN)

print("limb subpanel bbox (mm):", limb_area.GetWidth()/1e6, "x", limb_area.GetHeight()/1e6)
print("body board bbox (mm):", body_area.GetWidth()/1e6, "x", body_area.GetHeight()/1e6)

gap = fromMm(3)  # gap between the limb subpanel block and the body board

# Place limb subpanel's top-left corner at (0,0); appendBoard uses Origin to
# decide which point of the source maps to `destination`.
limb_dest = pcbnew.VECTOR2I(limb_area.GetWidth() // 2, limb_area.GetHeight() // 2)
limb_substrates = panel.appendBoard(
    LIMB_SUBPANEL, limb_dest, sourceArea=limb_area, origin=Origin.Center,
    netRenamer=lambda i, orig: orig, refRenamer=lambda i, orig: orig)

# Body board rotated 90 degrees to match the now-rotated, single-row limb
# subpanel's height (41.1mm vs. 36.5mm -- close enough to sit side by side
# without much wasted frame area; see build_limb_subpanel.py for why the
# limb subpanel is now a 1x12 row of rotated boards instead of a 4x3 grid).
# body_area is the *unrotated* source bbox (41.1 x 56.6mm); appendBoard
# rotates about the board's own center, so after rotation its footprint is
# 56.6 x 41.1mm -- swap the dimensions used for placement math accordingly.
BODY_ROTATION = pcbnew.EDA_ANGLE(90, pcbnew.DEGREES_T)
body_w_rotated, body_h_rotated = body_area.GetHeight(), body_area.GetWidth()

# Body board goes to the right of the limb subpanel, top-aligned, with `gap` between them.
body_dest = pcbnew.VECTOR2I(
    limb_area.GetWidth() + gap + body_w_rotated // 2,
    body_h_rotated // 2)
body_substrates = panel.appendBoard(
    BODY_BOARD, body_dest, sourceArea=body_area, origin=Origin.Center,
    rotationAngle=BODY_ROTATION,
    netRenamer=lambda i, orig: f'Body-{orig}', refRenamer=lambda i, orig: f'Body-{orig}')

print("appended limb subpanel + body board")

bb = panel.boardsBBox()
print("combined boards bbox:", bb)

# Frame around everything with a gap, then bridge the limb-subpanel/body-board
# seam and the frame itself with mousebites. Widened to 12mm (from 5mm) so the
# rail has room for both fiducials and tooling holes without the two colliding,
# at PCBWay's own minimum edge clearance for fiducials (see below).
frameLines = panel.makeFrame(widthH=fromMm(12), widthV=fromMm(12),
                              hspace=fromMm(2), vspace=fromMm(2))

panel.buildTabAnnotationsSpacing(fromMm(15), fromMm(3), fromMm(3), [])
tabCuts = panel.buildTabsFromAnnotations(fillet=0)

# Assembly-house registration features, added per KiKit's canonical build order
# (frame -> tooling -> fiducials -> cuts). 3 of each (top-left/top-right/
# bottom-left), leaving bottom-right clear, mirroring KiKit's own "3hole"/
# "3fid" presets. Sized/placed to PCBWay's published design rules (1-3mm
# fiducial diameter, fiducial edge >=5mm from the panel edge, 2mm NPTH tooling
# holes): fiducial copper edge sits 6mm in, tooling holes 8.5-10.5mm in, so
# neither overlaps the other or breaches the outer cut line / inner mousebite
# line within the 12mm rail.
panel.addCornerTooling(3, fromMm(9.5), fromMm(9.5), fromMm(2))
panel.addCornerFiducials(3, fromMm(6.5), fromMm(6.5), fromMm(1), fromMm(2))

allCuts = list(tabCuts) + list(frameLines[0]) + list(frameLines[1])
panel.makeMouseBites(allCuts, diameter=fromMm(0.5), spacing=fromMm(1), offset=fromMm(0.2))

# KiKit 1.8.1 refuses to merge project (.kicad_pro) design settings/net
# classes when a panel combines more than one distinct source board file --
# a known limitation, not something fixable via arguments. Skip that merge,
# but reconcile the parts that matter for DRC by hand below: `kicad-cli pcb
# drc` DOES read net_settings.classes and design_settings.rules.min_clearance
# from the panel's own .kicad_pro, and a fresh Panel() starts that file from
# KiCad's blank-project defaults (Default clearance 0.2mm, min_clearance
# 0.15mm) -- stricter than either source board, which produces ~500 bogus
# clearance violations against sma_node_lite's intentionally-tight (0.1mm
# Default-class) routing. Skipping this reconciliation is what broke the
# panel the last time it was rebuilt from scratch.
panel.transferProjectSettings = lambda: None

# Reference designators are now panel-unique (Board_N-xxx / Body-xxx, see
# the appendBoard calls above) to stop PCBWay's BOM review from flagging
# every line as a "duplicated designator". That makes the printed ref text
# much longer -- e.g. "Board_0-C1" measures ~9.5mm wide at this footprint's
# normal text size, many times the component's own 1.6mm body on a 0603.
# Hiding reference-designator silkscreen text panel-wide avoids that
# overlap outright rather than fighting text-size tradeoffs per footprint
# class; the BOM and centroid files carry the authoritative (and now
# unique) designators, which is what assembly/placement actually uses.
for fp in panel.board.GetFootprints():
    fp.Reference().SetVisible(False)

panel.save(refillAllZones=True)

with open(SMA_SOURCE_PRO) as f:
    sma_classes = json.load(f)['net_settings']['classes']
with open(BODY_SOURCE_PRO) as f:
    body_classes = json.load(f)['net_settings']['classes']

merged_classes = {c['name']: c for c in body_classes}
for c in sma_classes:
    existing = merged_classes.get(c['name'])
    if existing is None or c['clearance'] < existing['clearance']:
        merged_classes[c['name']] = c

PRO = OUT.replace('.kicad_pcb', '.kicad_pro')
with open(PRO) as f:
    pro = json.load(f)
pro['net_settings']['classes'] = list(merged_classes.values())
pro['board']['design_settings']['rules']['min_clearance'] = 0.0
with open(PRO, 'w') as f:
    json.dump(pro, f, indent=2)
print("reconciled net classes + min_clearance in:", PRO)

print("saved:", OUT)
